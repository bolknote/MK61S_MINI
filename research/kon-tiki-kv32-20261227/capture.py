"""Replay rotations, softmax and the FFN four-lane transition in SDRAM."""
from pathlib import Path
import sys
import json
import struct
import argparse

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent/'kon-tiki-quant252-20261227'))
from probe import put, store, install, IMAGE, KV, VECTORS, PROGRAM, host, h, PROMPT, get


def rotations(link):
    link.verify(0, IMAGE)
    try:
        install(link, PROGRAM[:7*16]+store(256, VECTORS)+PROGRAM[7*16:8*16]+store(256, VECTORS+2048))
        assert link.call(host.RESET)[0] == 0
        e, _, _ = link.prefill(PROMPT[:4])
        assert e>>16 == 4
        return [get(link, VECTORS+i*512, 128) for i in range(8)]
    finally:
        put(link, 16, IMAGE[16:24])
        assert link.call(host.RESET)[0] == 0
        link.verify(0, IMAGE)


def probabilities(link):
    link.verify(0, IMAGE)
    try:
        assert link.call(host.RESET)[0] == 0
        e, _, _ = link.prefill(PROMPT[:4])
        assert e>>16 == 4
        base = KV+9*0x80000+64*512
        words = [int(s, 16) for s in (h.D/'oracle/case0/kv.hex').read_bytes().split()[:1024]]
        for j in range(8):
            words[128*j+64:128*j+128] = [0x3f800000 if i == j else 0 for i in range(32)]*2
        put(link, base, struct.pack('<1024I', *words))
        att = struct.pack('<4I', 6, 256+(512<<16), base//4, 32+(4<<16))
        install(link, PROGRAM[:10*16]+store(256, VECTORS)+att+store(512, VECTORS+4096))
        e, _, _ = link.prefill(PROMPT[4:8])
        assert e>>16 == 8
        return dict(
            q=[get(link, VECTORS+i*512, 128) for i in range(4, 8)],
            p=[[get(link, VECTORS+4096+i*512+j*128, i+1) for j in range(4)]
               for i in range(4, 8)])
    finally:
        put(link, 16, IMAGE[16:24])
        assert link.call(host.RESET)[0] == 0
        link.verify(0, IMAGE)


def gate(link):
    # Keep the original program up to layer 8, including its two projections.
    # Export all three 128-word slices before and after the activation.
    silu = (8*18+16)*16
    assert PROGRAM[silu] == 8
    program = bytearray(PROGRAM[:silu])
    program.extend(store(128, VECTORS+9*6144))
    for t in range(6):
        program.extend(store(768+128*t, VECTORS+t*6144))
    program.extend(PROGRAM[silu:silu+16])
    for t in range(3):
        program.extend(store(768+128*t, VECTORS+(t+6)*6144))
    output = []
    for widths in ([4], [1, 1, 1, 1]):
        assert link.call(host.RESET)[0] == 0
        for offset in (0, 4):
            end, _, _ = link.prefill(PROMPT[offset:offset+4])
            assert end >> 16 == offset+4
        try:
            install(link, program)
            hashes = []
            pos = 8
            for width in widths:
                end, words, _ = link.prefill(PROMPT[pos:pos+width])
                pos += width
                assert end >> 16 == pos
                hashes.extend('%08x' % word for word in words)
            values = [[get(link, VECTORS+9*6144+i*512, 128),
                       get(link, VECTORS+i*512+4*117, 1)] for i in range(8, 12)]
            output.append(dict(hashes=hashes, values=values))
        finally:
            put(link, 16, IMAGE[16:24])
            assert link.call(host.RESET)[0] == 0
            link.verify(0, IMAGE)
    return output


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
            result = dict(rotations=rotations(link), probabilities=probabilities(link),
                          gate=gate(link))
    opt.output.write_text(json.dumps(result) + '\n')
