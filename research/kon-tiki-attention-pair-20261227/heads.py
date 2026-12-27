"""One-position identity probe on the already configured Tang. No flash writes."""
import argparse
import json
from pathlib import Path
import struct
import sys
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent/'kon-tiki-252-hil-20261226'))
from trial import h, host, IMAGE, CASES
from stages import SCRATCH, VECTORS


def inspect(link):
    # With one unmasked position, softmax is exactly 1. Two query heads
    # refer to the first V row and the other two refer to the second.
    assert len(IMAGE) < SCRATCH
    offset = struct.unpack_from('<I', IMAGE, 16)[0]*4
    prefix = IMAGE[offset:offset+11*16]
    assert list(prefix[::16]) == [1,2,3,3,3,2,2,4,4,5,6]
    assert struct.unpack_from('<I', prefix, 10*16+4)[0] == 256 + 512*65536
    program = prefix + struct.pack('<4I', 5,384,VECTORS//4,128)
    program += struct.pack('<4I', 5,512,(VECTORS+2048)//4,128) + struct.pack('<4I', 10,0,0,0)
    token = CASES['square_sin']['prompt_ids'][:1]
    result = []
    link.verify(0, IMAGE)
    link.write(SCRATCH, program)
    link.verify(SCRATCH, program)

    def read(address):
        values = [link.call(host.GET, address+4*j)[0] for j in range(128)]
        link.verify(address, struct.pack('<128I', *values))
        return values

    try:
        link.write(16, struct.pack('<II', SCRATCH//4, len(program)//16))
        for _ in range(3):
            assert link.call(host.RESET)[0] == 0
            end, hashes, cycles = link.prefill(token)
            assert end >> 16 == 1
            v, actual = read(VECTORS)[64:], read(VECTORS+2048)
            expected = v[:32]*2 + v[32:]*2
            errors = [[i, f'{a:08x}', f'{b:08x}'] for i, (a, b) in enumerate(zip(expected, actual))
                      if a != b]
            counts = [sum(i//32 == head for i, _, _ in errors) for head in range(4)]
            result.append(dict(errors=errors, counts=counts, cycles=cycles, hashes=hashes,
                               expected_crc=f'{zlib.crc32(struct.pack("<128I", *expected)):08x}'))
            print('Different words by head', counts)
    finally:
        link.write(16, IMAGE[16:24])
        assert link.call(host.RESET)[0] == 0
        link.verify(0, IMAGE)
    return result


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
            results = inspect(link)
    opt.output.write_text(json.dumps(results, indent=2)+'\n')
    assert all(not run['errors'] for run in results)
