"""Verify prompt identity, model, STA, CPU answers and every KV32 trace field."""
import argparse
import json
import lzma
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
KV32 = HERE.parent/'kon-tiki-kv32-20261227'
sys.path.insert(0, str(KV32))
import verifykv as control

base = control.base
ARCHIVE = 'prefill.fs.xz'


def unpack(raw):
    return json.loads(lzma.decompress(raw))


def verify(raw, archive, checks):
    before = (KV32/'traces.json.xz').read_bytes()
    old = control.compare(before, (KV32/control.ARCHIVE).read_bytes())
    assert old == base.read(KV32/'results.json')
    result = base.verify(raw, archive)
    assert result['clocks_mhz'] == old['clocks_mhz'] == [108, 63, 252]
    assert result['image']['original_sta']['passed']
    spec = base.read(HERE/'placement.json')
    assert spec['variant'] == 'kv-flow-block-div15'
    assert result['image']['source'] == spec['final_sha256']
    assert result['answers'] == old['answers']
    ref, new = unpack(before), unpack(raw)
    for k in ('prompts','emulator'):
        assert ref[k] == new[k]
    samples = []
    for a,b in zip(ref['runs'],new['runs'],strict=True):
        assert a['cases'].keys() == b['cases'].keys()
        for name,expected in a['cases'].items():
            measured = b['cases'][name]
            assert measured == dict(expected, counters=measured['counters'])
            for stage in ('prefill','decode'):
                p,q = (case['counters'][stage] for case in (expected, measured))
                for field in ('total','attention','softmax'):
                    assert 0 < q[field] < p[field], (name,stage,field)
            samples.append(measured['counters']['prefill']['total'])
    result['prefill_cycles']['previous'] = old['prefill_cycles']['current']
    now = result['mean']['current']
    prev = result['mean']['previous'] = old['mean']['current']
    result['saved_percent'] = {k: 100*(1-now[k]/prev[k]) for k in ('prefill_s','decode_ms','total_s')}
    result['prefill_range_s'] = [f(samples)/108e6 for f in (min,max)]

    # These are extra runs of the hot FPGA with a fresh context. Keep them
    # separate from the six timed, full prefill + decode requests.
    extra = unpack(checks)
    assert extra['fpga'] == result['image']['fpga'] and extra['serial'] == new['runs'][-1]['serial']
    assert extra['probe'] == unpack((KV32/'probe.json.xz').read_bytes())
    assert extra['capture'] == unpack((KV32/'diagnostics.json.xz').read_bytes())['fixed']
    control.attention.probe(extra['probe'])
    first = ref['runs'][0]['cases']
    assert len(extra['stress']) == 6
    stress = []
    for pair in extra['stress']:
        assert pair.keys() == first.keys()
        for name, sample in pair.items():
            for field in ('prefill_hashes','kv_prefill'):
                assert sample[field] == first[name][field]
            counts = sample['counters']
            assert counts['softmax'] == new['runs'][0]['cases'][name]['counters']['prefill']['softmax']
            assert 0 < counts['total'] < first[name]['counters']['prefill']['total']
            stress.append(counts['total'])
    result['stress'] = dict(prefills=len(stress), hashes=512*len(stress), kv_crc=10*len(stress),
                            cycles=[min(stress),max(stress)], archive_sha256=base.base.digest(checks))
    return result


def collect(folder, label, stress, probe, capture):
    with TemporaryDirectory() as work:
        path = Path(work)
        base.collect(folder, label, path)
        archive = (path/base.ARCHIVE).read_bytes()
        traces = (path/'traces.json.xz').read_bytes()
        last = unpack(traces)['runs'][-1]
        data = dict(fpga=last['fpga'], serial=last['serial'], stress=base.read(stress),
                    probe=base.read(probe), capture=base.read(capture))
        checks = lzma.compress(json.dumps(data, sort_keys=True, separators=(',',':')).encode())
        result = verify(traces, archive, checks)
    (HERE/ARCHIVE).write_bytes(archive)
    (HERE/'traces.json.xz').write_bytes(traces)
    (HERE/'checks.json.xz').write_bytes(checks)
    (HERE/'results.json').write_text(json.dumps(result, indent=2)+'\n')


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('Assertions are required')
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--collect', nargs=5, metavar=('FOLDER','LABEL','STRESS','PROBE','CAPTURE'))
    args = ap.parse_args()
    if args.collect:
        folder,label,stress,probe,capture = args.collect
        collect(Path(folder),label,Path(stress),Path(probe),Path(capture))
    report = verify((HERE/'traces.json.xz').read_bytes(), (HERE/ARCHIVE).read_bytes(),
                    (HERE/'checks.json.xz').read_bytes())
    assert report == base.read(HERE/'results.json')
    print('PASS',report['checks'],report['stress'])
    print('Mean',report['mean'],report['saved_percent'])
