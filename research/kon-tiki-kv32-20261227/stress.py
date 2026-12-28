"""Exercise the currently loaded Tang image without changing FPGA configuration."""
from collections import Counter
import argparse
import json
from pathlib import Path
import struct
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent/'kon-tiki-252-hil-20261226'))
from trial import h, host, IMAGE, CASES


def measure(link, case):
    assert link.call(host.RESET)[0] == 0
    hashes = []
    counts = Counter()
    for pos in range(0, 512, 4):
        end, block, cycles = link.prefill(case['prompt_ids'][pos:pos+4])
        assert end >> 16 == pos+4
        values = ['%08x' % word for word in block]
        assert values == case['prefill_hashes'][pos:pos+4], (pos, values)
        hashes.extend(values)
        counters = link.profile()
        assert counters['total'] == cycles
        counts.update(counters)
    crc = ['%08x' % link.call(host.CRC, 0x220000+i*0x80000, struct.pack('<I', 512*512))[0]
           for i in range(10)]
    assert crc == case['kv_prefill']
    return dict(prefill_hashes=hashes, kv_prefill=crc, counters=dict(counts))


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
            link.verify(0, IMAGE)
            runs = []
            try:
                for i in range(6):
                    pair = {name: measure(link, CASES[name]) for name in ('square_sin', 'square_sum')}
                    print('PASS', i+1, [x['counters']['total'] for x in pair.values()], flush=True)
                    runs.append(pair)
            finally:
                assert link.call(host.RESET)[0] == 0
                link.verify(0, IMAGE)
    opt.output.write_text(json.dumps(runs)+'\n')
