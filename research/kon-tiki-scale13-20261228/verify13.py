"""Audit the physical Tang measurements against CPU and the 5.02965 s image."""
import argparse
import json
import lzma
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
PREV = HERE.parent/'kon-tiki-attention15-20261228'
sys.path.insert(0, str(PREV))
import verify15 as reference

base = reference.base
ARCHIVE = 'prefill.fs.xz'


def compare(traces, archive, checks):
    before = (PREV/'traces.json.xz').read_bytes()
    prior_checks = (PREV/'checks.json.xz').read_bytes()
    old = reference.verify(before, (PREV/reference.ARCHIVE).read_bytes(), prior_checks)
    assert old == base.read(PREV/'results.json')
    report = base.verify(traces, archive)
    assert report['clocks_mhz'] == old['clocks_mhz'] == [108, 63, 252]
    assert report['image']['original_sta']['passed']
    spec = base.read(HERE/'placement.json')
    assert spec['variant'] == 'kv-flow-block-tag13'
    assert report['image']['source'] == spec['final_sha256']
    assert report['answers'] == old['answers']
    control, new = map(reference.unpack, (before, traces))
    for k in ('prompts', 'emulator'):
        assert new[k] == control[k]
    samples = []
    for a, b in zip(control['runs'], new['runs'], strict=True):
        assert a['cases'].keys() == b['cases'].keys()
        for name, expected in a['cases'].items():
            actual = b['cases'][name]
            assert actual == dict(expected, counters=actual['counters'])
            p, q = (case['counters']['prefill'] for case in (expected, actual))
            assert 0 < q['matrix'] < p['matrix'] and q['softmax'] == p['softmax']
            assert 0 < q['total'] < 5*108_000_000 < p['total']
            samples.append(q['total'])
    report['prefill_cycles']['previous'] = old['prefill_cycles']['current']
    now = report['mean']['current']
    prev = report['mean']['previous'] = old['mean']['current']
    report['saved_percent'] = {k: 100*(1-now[k]/prev[k]) for k in ('prefill_s', 'decode_ms', 'total_s')}
    report['prefill_range_s'] = [f(samples)/108e6 for f in (min, max)]

    extra, prev_extra = map(reference.unpack, (checks, prior_checks))
    assert extra['fpga'] == report['image']['fpga']
    assert extra['serial'] == new['runs'][-1]['serial']
    assert extra['probe'] == prev_extra['probe']
    assert extra['capture'] == prev_extra['capture']
    first = control['runs'][0]['cases']
    assert len(extra['stress']) == 6
    stress = []
    for pair in extra['stress']:
        assert pair.keys() == first.keys()
        for name, sample in pair.items():
            for field in ('prefill_hashes', 'kv_prefill'):
                assert sample[field] == first[name][field]
            counts = sample['counters']
            assert counts.keys() == first[name]['counters']['prefill'].keys()
            assert counts['softmax'] == first[name]['counters']['prefill']['softmax']
            assert 0 < counts['total'] < 5*108_000_000
            stress.append(counts['total'])
    report['stress'] = dict(prefills=len(stress), hashes=512*len(stress), kv_crc=10*len(stress),
                            cycles=[min(stress),max(stress)], archive_sha256=base.base.digest(checks))
    return report


def collect(folder, label, stress, probe, capture):
    with TemporaryDirectory() as work:
        path = Path(work)
        base.collect(folder, label, path)
        archive = (path/base.ARCHIVE).read_bytes()
        traces = (path/'traces.json.xz').read_bytes()
        last = reference.unpack(traces)['runs'][-1]
        data = dict(fpga=last['fpga'], serial=last['serial'], stress=base.read(stress),
                    probe=base.read(probe), capture=base.read(capture))
        checks = lzma.compress(json.dumps(data, sort_keys=True, separators=(',', ':')).encode())
        report = compare(traces, archive, checks)
    (HERE/ARCHIVE).write_bytes(archive)
    (HERE/'traces.json.xz').write_bytes(traces)
    (HERE/'checks.json.xz').write_bytes(checks)
    (HERE/'results.json').write_text(json.dumps(report, indent=2)+'\n')


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('Assertions are required')
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--collect', nargs=5, metavar=('FOLDER','LABEL','STRESS','PROBE','CAPTURE'))
    args = ap.parse_args()
    if args.collect:
        folder, label, stress, probe, capture = args.collect
        collect(Path(folder), label, Path(stress), Path(probe), Path(capture))
    report = compare((HERE/'traces.json.xz').read_bytes(), (HERE/ARCHIVE).read_bytes(),
                     (HERE/'checks.json.xz').read_bytes())
    assert report == base.read(HERE/'results.json')
    print('PASS',report['checks'],report['stress'])
    print('Mean',report['mean'],report['saved_percent'])
