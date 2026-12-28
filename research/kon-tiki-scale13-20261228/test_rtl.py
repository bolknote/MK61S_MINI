"""Check Verilator results for the same prompts, model bits, KV, tokens and hashes."""
import argparse
import json
import lzma
import re
import sys
from tags import HERE, ROOT, VARIANT
from scale13 import BASE
from overlap import VARIANT as CONTROL

sys.path.insert(0,str(HERE.parent/'kon-tiki-kv32-20261227'))
from verify_rtl import FULL, case

CASES = ('square_sin', 'square_sum')


def counters(text, prefix):
    return [{key: int(value) for key, value in re.findall(r'(\w+)=(\d+)', line)}
            for line in text.splitlines() if line.startswith(prefix)]


def edges():
    result = {}
    for family, marker in [('mixed-dram-7-252', 'PASS widths 1/2/3/4, rewind and poisoned KV'),
                           ('integration-dram-9-252', 'PASS first/last tile, decode and KV')]:
        for idx, name in enumerate(CASES):
            previous = ROOT/family/CONTROL/f'case{idx}'
            current = ROOT/family/VARIANT/f'case{idx}'
            a, b = [(folder/'check.log').read_text() for folder in (previous, current)]
            assert all(marker in text and '%Error' not in text for text in (a, b))
            for filename in ['fixture.hex','out.hex','masks.hex','kv.hex','sizes.hex','model.words']:
                assert (previous/filename).read_bytes() == (current/filename).read_bytes()
            assert re.findall('^decode .*', a, re.M) == re.findall('^decode .*', b, re.M)
            ref, measured = [counters(text, 'positions=') for text in (a, b)]
            bus_a, bus_b = [counters(text, 'bus reads=') for text in (a, b)]
            positions = [19] if family.startswith('mixed') else [4, 512, 12]
            assert [r['positions'] for r in measured] == positions
            for before, after, prev_bus, next_bus in zip(ref, measured, bus_a, bus_b, strict=True):
                for field in ('positions', 'softmax', 'trit_groups'):
                    assert before[field] == after[field]
                for field in ('reads', 'writes'):
                    assert prev_bus[field] == next_bus[field]
                if before['positions'] != 12:
                    assert after['cycles'] < before['cycles'] and after['matrix'] < before['matrix']
            result[family+'/'+name] = dict(previous=ref, current=measured,
                                            bus=[{k: row[k] for k in ('reads', 'writes')} for row in bus_b])
    return result


def complete():
    data = json.loads(lzma.decompress((BASE/'traces.json.xz').read_bytes()))
    result = {name: case(FULL/VARIANT/f'case{i}',data,name) for i,name in enumerate(CASES)}
    for name, row in result.items():
        assert row['prefill']['cycles'] < 540_000_000
        assert row['prefill']['softmax'] == data['runs'][0]['cases'][name]['counters']['prefill']['softmax']
    return result


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('Assertions are required')
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--edges-only', action='store_true')
    p.add_argument('--save', action='store_true', help='save the checked simulation counters')
    args = p.parse_args()
    if args.edges_only and args.save:
        p.error('--save requires the complete simulations')
    report = dict(mixed_and_edges=edges())
    print('PASS edge and mixed runs, identical SDRAM read and write counts')
    if not args.edges_only:
        report['full'] = complete()
        print('PASS both complete 512+12 simulations', report['full'])
        if args.save:
            (HERE/'simulation.json').write_text(json.dumps(report, indent=2)+'\n')
        elif (HERE/'simulation.json').exists():
            assert report == json.loads((HERE/'simulation.json').read_bytes())
