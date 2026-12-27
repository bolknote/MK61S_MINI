"""Replay all CPU, firmware, KV and MK-61 checks on the archived prefill traces."""
import argparse
import json
import lzma
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
PREV = HERE.parent/'kon-tiki-quant-prefill-20261227'
sys.path.insert(0, str(PREV))
import verify as prior
from fault import verify as check_fault

base = prior.base
ARCHIVE = 'prefill.fs.xz'


def compare(traces, archive):
    old_raw = (PREV/'traces.json.xz').read_bytes()
    old = prior.compare(old_raw, (PREV/prior.ARCHIVE).read_bytes())
    assert old == base.read(PREV/'results.json')
    result = base.verify(traces, archive)
    assert result['image']['source'] == base.read(HERE/'placement.json')['final_sha256']
    assert result['clocks_mhz'] == [108, 63, 252]
    assert old['clocks_mhz'] == [108, 58.5, 234]
    assert result['answers'] == old['answers']
    before, after = [json.loads(lzma.decompress(x)) for x in (old_raw, traces)]
    assert before['prompts'] == after['prompts'] and before['emulator'] == after['emulator']
    for original, run in zip(before['runs'], after['runs'], strict=True):
        assert original['cases'].keys() == run['cases'].keys()
        for name, reference in original['cases'].items():
            actual = run['cases'][name]
            assert actual == dict(reference, counters=actual['counters'])
            assert actual['counters']['prefill']['total'] < reference['counters']['prefill']['total']
    result['prefill_cycles']['previous'] = old['prefill_cycles']['current']
    now = result['mean']['current']
    prev = result['mean']['previous'] = old['mean']['current']
    result['saved_percent'] = {k: 100*(1-now[k]/prev[k]) for k in ('prefill_s','decode_ms','total_s')}
    assert now['prefill_s'] < prev['prefill_s']
    return result


def collect(folder, label, check):
    prior.prior.probe(base.read(check))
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


def audit():
    prior.prior.probe(prior.prior.control.read_xz(HERE/'probe.json.xz'))
    report = compare((HERE/'traces.json.xz').read_bytes(), (HERE/ARCHIVE).read_bytes())
    assert report == base.read(HERE/'results.json')
    check_fault(report)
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
        prior.prior.probe(base.read(opt.probe))
    if not opt.collect:
        audit()
