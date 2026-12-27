"""Compare FP32 lanes via the first attention operation and one-bit Q sweeps."""
import argparse
import json
from pathlib import Path
import struct
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent/'kon-tiki-252-hil-20261226'))
from trial import h, host, IMAGE, CASES
from stages import SCRATCH, VECTORS

KV = 0x220000
TOKENS = CASES['square_sin']['prompt_ids'][:4]
PC = struct.unpack_from('<I', IMAGE, 16)[0]*4
OPS = IMAGE[PC:PC+11*16]
assert list(OPS[::16]) == [1, 2, 3, 3, 3, 2, 2, 4, 4, 5, 6]
assert len(IMAGE) < SCRATCH < VECTORS < KV


EMBED = 0x193000
ONE = 0x3f800000


def toggle(link, put, word, schedule):
    # Three and four share the QK multipliers. Keep both heads identical
    # and flip only one bit between adjacent queries, in both directions.
    op = struct.Struct('<4I').pack
    schedule(op(1, 256 << 16, EMBED//4, 128) + OPS[160:176] + op(5, 512, VECTORS//4, 128))
    assert EMBED+80*25 < VECTORS
    queries = [ONE] + [ONE | (1 << bit) for bit in range(23)]
    table = b''.join(struct.pack('<5I', *[0x99999999]*4, x)*4 for x in queries)
    kv = []
    for pos in range(4):
        kv += ([ONE if pos == 0 else 0]+[0]*31)*2
        kv += [ONE if i == pos else 0 for i in range(32)]*2
    result = []
    put(EMBED, table)
    put(KV, struct.pack('<512I', *kv))
    for bit in [-1, *range(22, -1, -1)]:
        for a, b in [(0, bit+1),(bit+1, 0)] if bit >= 0 else [(0, 0)]:
            assert link.call(host.RESET)[0] == 0
            end, _, _ = link.prefill([0, 0, a, b])
            assert end >> 16 == 4
            pairs = [[f'{word(VECTORS+512*lane+128*head):08x}' for head in range(2)]
                     for lane in (2, 3)]
            result.append(dict(bit=bit, a=a, b=b, pairs=pairs))
            if bit < 0 or any(x != y for x, y in pairs):
                print(bit, a, b, pairs, flush=True)
    return result


def run(link):
    def put(at, data):
        link.write(at, data)
        link.verify(at, data)

    def word(at):
        return link.call(host.GET, at)[0]

    def crc(at, size):
        return f'{link.call(host.CRC, at, struct.pack("<I", size))[0]:08x}'

    def store(index, target):
        return struct.pack('<4I', 5, index, target//4, 128)

    def schedule(program):
        body = program + struct.pack('<4I', 10, 0, 0, 0)
        put(SCRATCH, body)
        put(16, struct.pack('<II', SCRATCH//4, len(body)//16))

    def prefill(widths):
        assert link.call(host.RESET)[0] == 0
        pos = 0
        for width in widths:
            end, _, _ = link.prefill(TOKENS[pos:pos+width])
            pos += width
            assert end >> 16 == pos

    result = {}
    original = None
    link.verify(0, IMAGE)
    try:
        # Keep the actual input/query projections and rotations. Dump K/V,
        # Q and the result of the very first attention operator.
        schedule(OPS+store(256, VECTORS)+store(512, VECTORS+2048))
        for widths in ([4], [2, 2], [3, 1], [1, 1, 1, 1]):
            prefill(widths)
            key = ''.join(map(str, widths))
            result[key] = {name:[crc(addr+512*i, 512) for i in range(4)]
                           for name, addr in [('kv', KV), ('q', VECTORS), ('out', VECTORS+2048)]}
            print(key, result[key], flush=True)

        # Replace STORE_KV by host-provided exact keys and two identical
        # 32-wide identity bases. The first four output coordinates now
        # expose softmax probabilities in the original FP32 order.
        keys = [int(x, 16) for x in (h.D/'oracle/case0/kv.hex').read_bytes().split()[:512]]
        original = struct.pack('<512I', *keys)
        link.verify(KV, original)
        schedule(OPS[:9*16]+OPS[10*16:]+store(512, VECTORS))
        for uniform in (False, True):
            rows = []
            for t in range(4):
                rows += [0]*64 if uniform else keys[t*128:t*128+64]
                rows += [0x3f800000 if i == t else 0 for i in range(32)]*2
            put(KV, struct.pack('<512I', *rows))
            for widths in ([4], [3, 1]):
                prefill(widths)
                key = ('flat' if uniform else 'prob') + ''.join(map(str, widths))
                result[key] = [[
                    [f'{word(VECTORS+512*lane+128*head+4*i):08x}' for i in range(4)]
                    for head in range(4)] for lane in range(4)]
                print(key, result[key][2], flush=True)
        sweep = toggle(link, put, word, schedule)
    finally:
        put(16, IMAGE[16:24])
        if original is not None:
            put(KV, original)
        assert link.call(host.RESET)[0] == 0
        link.verify(0, IMAGE)
    return dict(attention=result, sweep=sweep)


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('Assertions are required')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    opt = parser.parse_args()
    with h.lock():
        assert h.sha(IMAGE) == h.verify()['image']
        port = h.bp.port_for(h.SER)
        assert port == '/dev/cu.usbserial-'+h.SER+'1'
        with host.connect(port) as link:
            h.identify(link)
            results = run(link)
    opt.output.write_text(json.dumps(results, indent=2)+'\n')
