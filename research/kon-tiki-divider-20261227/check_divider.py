"""Audit the A14 fault isolation, the cold 512 + 12 runs and their bitstream."""
import argparse
import importlib.util
import json
import lzma
from pathlib import Path
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
PREV = HERE.parent/'kon-tiki-attention-pair-20261227'
# The older CPU oracle also imports a module named audit.
spec = importlib.util.spec_from_file_location('attention_report', PREV/'audit.py')
attention = importlib.util.module_from_spec(spec)
spec.loader.exec_module(attention)
base = attention.baseline
ARCHIVE = 'divider.fs.xz'
NET = 'model.attention.odd_head.multiplier.registered_a[14]'


def read_xz(path):
    return json.loads(lzma.decompress(path.read_bytes()))


def check_sweep(before, after):
    # Each row has P(key 0) on heads 0/1 for positions 3 and 4.
    samples = [(-1, 0, 0)]
    for bit in reversed(range(23)):
        samples.extend([(bit, 0, bit+1), (bit, bit+1, 0)])
    errors = []
    for sample, ctrl, fixed in zip(samples, before, after, strict=True):
        for row in (ctrl, fixed):
            assert (row['bit'], row['a'], row['b']) == sample
            assert len(row['pairs']) == 2
        for pos, (old, new) in enumerate(zip(ctrl['pairs'], fixed['pairs']), 3):
            even, odd = old
            assert new == [even, even]
            if even != odd:
                errors.append((sample, pos, even, odd))
    assert errors == [((14, 0, 15), 3, '3ebf55c7', '3ebf6060'),
                      ((14, 15, 0), 4, '3e91b4ff', '3e91be36')]


def check_attention(good, bad, repaired):
    assert good == repaired
    for widths in ('4', '22', '31', '1111'):
        assert good[widths] == good['4']
        for field in ('q', 'kv'):
            assert good[widths][field] == bad[widths][field]
        if widths in ('4', '22'):
            assert bad[widths]['out'] == good['4']['out'][:2] + ['58ae8716', 'f7265e16']
        else:
            assert good[widths]['out'] == bad[widths]['out']
    assert good['flat4'] == good['flat31'] == bad['flat4'] == bad['flat31']
    assert good['prob4'] == good['prob31'] == bad['prob31']
    assert good['flat4'][2] == [['3eaaaaab']*3 + ['00000000']]*4
    diff = [(i+1, h) for i in range(4) for h in range(4)
            if good['prob4'][i][h] != bad['prob4'][i][h]]
    assert diff == [(3, 1), (3, 3), (4, 1), (4, 3)]


def check_probe(folder, live=None):
    log = read_xz(folder/'diagnosis.json.xz')
    original = read_xz(PREV/'heads.json.xz')['direct225']
    assert log['before']['fpga'] == original['bitstream_sha256']
    assert log['reference']['fpga'] == base.read(PREV/'results.json')['image']['fpga']
    assert log['after']['fpga'] == base.read(folder/'results.json')['image']['fpga']
    assert log['isolated']['fpga'] != log['after']['fpga']
    for key in ('attention', 'sweep'):
        assert log['isolated'][key] == log['after'][key]
    route = base.read(folder/'placement.json')
    assert route['mode'] == 'direct13' and route['repair'] == NET
    assert route['final_sha256'] == base.read(folder/'results.json')['image']['source']
    assert route['edits'][NET]['delay_ps'] == {'X24Y18/A6': [1202, 2682]}
    check_sweep(log['before']['sweep'], log['after']['sweep'])
    check_attention(log['reference']['attention'], log['before']['attention'], log['after']['attention'])
    if live:
        assert base.read(live) == {k: log['after'][k] for k in ('sweep', 'attention')}


def verify(raw, archive):
    # This validates all prompt IDs, token+hash pairs, KV CRCs, packed PLL
    # bits, model, stage dumps and emulator traces against the CPU oracle.
    result = attention.verify(raw, archive)
    reference = (PREV/'traces.json.xz').read_bytes()
    old = attention.verify(reference, (PREV/attention.ARCHIVE).read_bytes())
    assert old == base.read(PREV/'results.json')
    before, after = [json.loads(lzma.decompress(data)) for data in (reference, raw)]
    assert before['prompts'] == after['prompts'] and before['emulator'] == after['emulator']
    assert old['clocks_mhz'] == result['clocks_mhz'] == [108, 56.25, 225]
    for a, b in zip(before['runs'], after['runs'], strict=True):
        for name, earlier in a['cases'].items():
            current = b['cases'][name]
            assert current == dict(earlier, counters=current['counters'])
    result['prefill_cycles']['previous'] = old['prefill_cycles']['current']
    now = result['mean']['current']
    prev = result['mean']['previous'] = old['mean']['current']
    result['saved_percent'] = {k: 100*(1-now[k]/prev[k]) for k in ('prefill_s', 'decode_ms', 'total_s')}
    assert now['prefill_s'] < prev['prefill_s']
    assert result['prefill_cycles']['current']['softmax'] < result['prefill_cycles']['previous']['softmax']
    return result


def collect(folder, label, dest):
    with TemporaryDirectory() as work:
        path = Path(work)
        base.collect(folder, label, path)
        archive = (path/base.ARCHIVE).read_bytes()
        traces = (path/'traces.json.xz').read_bytes()
        result = verify(traces, archive)
    dest.mkdir(exist_ok=True)
    (dest/ARCHIVE).write_bytes(archive)
    (dest/'traces.json.xz').write_bytes(traces)
    (dest/'results.json').write_text(json.dumps(result, indent=2)+'\n')


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('Assertions are required')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--collect', nargs=2, metavar=('FOLDER', 'LABEL'))
    parser.add_argument('--probe', type=Path, help='Also compare the output of isolate.py')
    args = parser.parse_args()
    if args.collect:
        collect(Path(args.collect[0]), args.collect[1], HERE)
    check_probe(HERE, args.probe)
    report = verify((HERE/'traces.json.xz').read_bytes(), (HERE/ARCHIVE).read_bytes())
    assert report == base.read(HERE/'results.json')
    print('PASS A14, Q/K/V and probabilities, 47 paired samples')
    print('PASS', report['checks'], report['mean'], report['saved_percent'])
