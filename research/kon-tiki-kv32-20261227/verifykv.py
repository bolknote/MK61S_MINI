"""Replay all CPU, firmware, KV and MK-61 checks on the archived prefill traces."""
import argparse
import json
import lzma
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
PREV = HERE.parent/'kon-tiki-quant252-20261227'
sys.path.insert(0, str(PREV))
import verify252 as prior
from diagnostics import audit as check_diagnostics

base = prior.base
attention = prior.prior.prior
ARCHIVE = 'prefill.fs.xz'


def compare(traces, archive):
    old_raw = (PREV/'traces.json.xz').read_bytes()
    old = prior.compare(old_raw, (PREV/prior.ARCHIVE).read_bytes())
    assert old == base.read(PREV/'results.json')
    result = base.verify(traces, archive)
    placement = base.read(HERE/'placement.json')
    assert placement['variant'] == 'kv-flow-block-write32h' and placement['compact']
    assert result['image']['source'] == placement['final_sha256']
    assert result['image']['period_ok'] and result['image']['original_sta']['passed']
    assert result['clocks_mhz'] == [108, 63, 252]
    assert old['clocks_mhz'] == [108, 63, 252]
    assert result['answers'] == old['answers']
    before, after = [json.loads(lzma.decompress(x)) for x in (old_raw, traces)]
    assert before['prompts'] == after['prompts'] and before['emulator'] == after['emulator']
    for original, run in zip(before['runs'], after['runs'], strict=True):
        assert original['cases'].keys() == run['cases'].keys()
        for name, reference in original['cases'].items():
            actual = run['cases'][name]
            assert actual == dict(reference, counters=actual['counters'])
            for stage in ('prefill','decode'):
                actual_stage, original_stage = (x['counters'][stage] for x in (actual, reference))
                assert actual_stage['total'] < original_stage['total']
                assert actual_stage['sdram_wait'] < original_stage['sdram_wait']
                assert actual_stage['softmax'] == original_stage['softmax']
    result['prefill_cycles']['previous'] = old['prefill_cycles']['current']
    now = result['mean']['current']
    prev = result['mean']['previous'] = old['mean']['current']
    result['saved_percent'] = {k: 100*(1-now[k]/prev[k]) for k in ('prefill_s','decode_ms','total_s')}
    assert now['prefill_s'] < prev['prefill_s']
    return result


def collect(folder, label, check):
    attention.probe(base.read(check))
    with TemporaryDirectory() as work:
        path = Path(work)
        base.collect(folder, label, path)
        archive = (path/base.ARCHIVE).read_bytes()
        traces = (path/'traces.json.xz').read_bytes()
        result = compare(traces, archive)
    (HERE/ARCHIVE).write_bytes(archive)
    (HERE/'traces.json.xz').write_bytes(traces)
    (HERE/'probe.json.xz').write_bytes(lzma.compress(check.read_bytes()))
    (HERE/'results.json').write_text(json.dumps(result, indent=2)+'\n')


def check_stress(report):
    """Keep the back-to-back prefill test separate from the six timed requests."""
    data = json.loads(lzma.decompress((HERE/'stress.json.xz').read_bytes()))
    assert data['bitstream'] == report['image']['fpga']
    first = json.loads(lzma.decompress((HERE/'traces.json.xz').read_bytes()))['runs'][0]
    assert data['serial'] == first['serial'] and data['model_crc'] == first['crc_after']
    assert len(data['runs']) == 6
    totals = []
    for pair in data['runs']:
        assert pair.keys() == first['cases'].keys()
        for name, run in pair.items():
            ref = first['cases'][name]
            assert run['prefill_hashes'] == ref['prefill_hashes']
            assert run['kv_prefill'] == ref['kv_prefill']
            counters = run['counters']
            assert counters.keys() == ref['counters']['prefill'].keys()
            assert counters['softmax'] == ref['counters']['prefill']['softmax']
            assert 0 < counters['sdram_wait'] < report['prefill_cycles']['previous']['sdram_wait']
            assert 0 < counters['total'] < report['prefill_cycles']['previous']['total']
            totals.append(counters['total'])
    print('PASS 12 consecutive prefills, 6144 hashes, 120 KV CRCs, cycles', min(totals), max(totals))


def audit():
    attention.probe(attention.control.read_xz(HERE/'probe.json.xz'))
    report = compare((HERE/'traces.json.xz').read_bytes(), (HERE/ARCHIVE).read_bytes())
    assert report == base.read(HERE/'results.json')
    check_diagnostics()
    check_stress(report)
    print('PASS', report['checks'], report['mean'], report['saved_percent'])


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('Assertions are required')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--collect', nargs=3, metavar=('FOLDER','LABEL','PROBE'))
    parser.add_argument('--probe', type=Path)
    opt = parser.parse_args()
    if opt.collect:
        folder,label,check = opt.collect
        collect(Path(folder),label,Path(check))
    if opt.probe:
        attention.probe(base.read(opt.probe))
    if not opt.collect and not opt.probe:
        audit()
