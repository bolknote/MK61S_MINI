"""Compare every captured run to the 5.65417 s image and the CPU oracle."""
import argparse
import json
import lzma
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
PREV = HERE.parent/'kon-tiki-divider-20261227'
sys.path.insert(0, str(PREV))
import check_divider as control

base = control.base
ARCHIVE = 'attention11.fs.xz'
PROFILES = {225: HERE/'dsp225', 252: HERE}


def compare(traces, archive, mhz):
    old_raw = (PREV/'traces.json.xz').read_bytes()
    old = control.verify(old_raw, (PREV/control.ARCHIVE).read_bytes())
    assert old == base.read(PREV/'results.json')
    # Validates packed PLL bits, periods, CPU hashes, KV, emulator results,
    # program and model CRC at each load, walking-bit and stage probes.
    result = base.verify(traces, archive)
    assert old['clocks_mhz'] == [108, 56.25, 225]
    assert result['clocks_mhz'] == [108, mhz/4, mhz]
    assert result['image']['source'] == base.read(HERE/'placement.json')['final_sha256']
    before, after = [json.loads(lzma.decompress(data)) for data in (old_raw, traces)]
    assert before['prompts'] == after['prompts'] and before['emulator'] == after['emulator']
    for orig, trial in zip(before['runs'], after['runs'], strict=True):
        assert orig['cases'].keys() == trial['cases'].keys()
        for name, earlier in orig['cases'].items():
            current = trial['cases'][name]
            assert current == dict(earlier, counters=current['counters'])
            for counter in ('attention','softmax','total'):
                assert current['counters']['prefill'][counter] < earlier['counters']['prefill'][counter]
    result['prefill_cycles']['previous'] = old['prefill_cycles']['current']
    now = result['mean']['current']
    prev = result['mean']['previous'] = old['mean']['current']
    result['saved_percent'] = {k: 100*(1-now[k]/prev[k]) for k in ('prefill_s','decode_ms','total_s')}
    assert now['prefill_s'] < prev['prefill_s']
    return result


def probe(data):
    expected = control.read_xz(PREV/'diagnosis.json.xz')['after']
    assert data == {k: expected[k] for k in ('sweep','attention')}


def collect(folder, label, check, mhz):
    probe(base.read(check))
    dest = PROFILES[mhz]
    with TemporaryDirectory() as work:
        path = Path(work)
        base.collect(folder, label, path)
        archive = (path/base.ARCHIVE).read_bytes()
        traces = (path/'traces.json.xz').read_bytes()
        result = compare(traces, archive, mhz)
    dest.mkdir(exist_ok=True)
    (dest/ARCHIVE).write_bytes(archive)
    (dest/'traces.json.xz').write_bytes(traces)
    (dest/'probe.json.xz').write_bytes(lzma.compress(check.read_bytes()))
    (dest/'results.json').write_text(json.dumps(result, indent=2)+'\n')


def audit(mhz):
    dest = PROFILES[mhz]
    probe(control.read_xz(dest/'probe.json.xz'))
    report = compare((dest/'traces.json.xz').read_bytes(), (dest/ARCHIVE).read_bytes(), mhz)
    assert report == base.read(dest/'results.json')
    print(mhz, 'PASS 47 Q sweeps, first-layer outputs and softmax probabilities')
    print('PASS', report['checks'], report['mean'], report['saved_percent'])
    return report


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('Assertions are required')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mhz', type=int, choices=PROFILES)
    parser.add_argument('--collect', nargs=3, metavar=('FOLDER','LABEL','PROBE'))
    parser.add_argument('--probe', type=Path, help='Compare a fresh isolate.py capture to the reference')
    args = parser.parse_args()
    if args.collect:
        if args.mhz is None:
            parser.error('--collect requires --mhz')
        folder,label,check = args.collect
        collect(Path(folder),label,Path(check),args.mhz)
    if args.probe:
        probe(base.read(args.probe))
    if args.mhz:
        audit(args.mhz)
    else:
        same, fast = audit(225), audit(252)
        assert same['image']['netlist'] == fast['image']['netlist']
        assert same['image']['original_sta'] == fast['image']['original_sta']
        assert fast['mean']['current']['prefill_s'] < same['mean']['current']['prefill_s']
