"""Audit the attention bitstream and every case against CPU and the 5.9965 s runs."""
import argparse
import json
import lzma
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
PREV = HERE.parent/'kon-tiki-pipeline-20261227'
sys.path.insert(0, str(PREV))
import report as baseline

ARCHIVE = 'attention.fs.xz'


def verify(raw, archive):
    # Reuse the CPU, model, stage, prompt, emulator, KV and PLL checks.
    result = baseline.verify(raw, archive)
    reference = (PREV/'traces.json.xz').read_bytes()
    old = baseline.verify(reference, (PREV/baseline.ARCHIVE).read_bytes())
    assert old == baseline.read(PREV/'results.json')
    before = json.loads(lzma.decompress(reference))
    after = json.loads(lzma.decompress(raw))
    for k in ('prompts', 'emulator'):
        assert before[k] == after[k]
    for a, b in zip(before['runs'], after['runs'], strict=True):
        for name, case in a['cases'].items():
            check = b['cases'][name]
            assert check == dict(case, counters=check['counters'])
    result['prefill_cycles']['previous'] = old['prefill_cycles']['current']
    now = result['mean']['current']
    prev = result['mean']['previous'] = old['mean']['current']
    result['saved_percent'] = {k: 100*(1-now[k]/prev[k]) for k in ('prefill_s', 'decode_ms', 'total_s')}
    assert now['prefill_s'] < prev['prefill_s']
    return result


def collect(folder, label, dest):
    # The existing loader archives the input byte stream beside the placement.
    with TemporaryDirectory() as work:
        path = Path(work)
        baseline.collect(folder, label, path)
        archive = (path/baseline.ARCHIVE).read_bytes()
        traces = (path/'traces.json.xz').read_bytes()
        result = verify(traces, archive)
    dest.mkdir(exist_ok=True)
    (dest/ARCHIVE).write_bytes(archive)
    (dest/'traces.json.xz').write_bytes(traces)
    (dest/'results.json').write_text(json.dumps(result, indent=2)+'\n')


def audit_folder(root):
    result = verify((root/'traces.json.xz').read_bytes(), (root/ARCHIVE).read_bytes())
    assert result == baseline.read(root/'results.json')
    print('PASS', root.name, result['checks'], result['mean']['current'])
    return result


def audit_heads():
    log = json.loads(lzma.decompress((HERE/'heads.json.xz').read_bytes()))
    assert set(log['edits']) == {f'model.attention.mul_registered_b[{i}]' for i in range(18, 23)}
    for edit in log['edits'].values():
        assert len(edit['delay_ps']) == 2
        assert all(t1 >= 1650 for t0, t1 in edit['delay_ps'].values())
    assert log['pass20']['bitstream_sha256'] == baseline.read(HERE/'stream17/results.json')['image']['fpga']
    for name, passed in [('fail18', 0), ('fixed18', 3), ('pass20', 8)]:
        image = log[name]
        assert len(image['heads']) == 3
        for probe in image['heads']:
            assert probe['expected_crc'] == '0270d790'
            counts = [0]*4
            mask = 0
            for i, expected, actual in probe['errors']:
                assert 0 <= i < 128 and expected != actual
                counts[i//32] += 1
                mask |= int(expected, 16) ^ int(actual, 16)
            assert counts == probe['counts']
            assert (counts, mask) == (([0,19,0,25], 0x003c0000) if name == 'fail18' else ([0]*4, 0))
        assert [x['n'] for x in image['prefix']] == [4,4,1,2,3,4,1,4]
        assert sum(x['got'] == x['expected'] and x['layer_ok'] == [1]*10 for x in image['prefix']) == passed
    rejected = log['direct216']['prefix']
    assert rejected == log['direct225']['prefix']
    assert [row['n'] for row in rejected] == [4,4,1,2,3,4,1,4]
    for row in rejected:
        if row['n'] == 4:
            assert row['got'] == row['expected'][:2] + ['dca74808', 'f64b72de']
            assert row['expected'][2:] == ['bb2baa33', '63fd3542']
        else:
            assert row['expected'] == row['got']
    print('PASS head diagnostics')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--collect', nargs=2, metavar=('FOLDER', 'LABEL'))
    parser.add_argument('--directory', type=Path, default=HERE)
    parser.add_argument('--all', action='store_true', help='Check all timing profiles and isolated head captures')
    args = parser.parse_args()
    root = args.directory
    if not __debug__:
        raise RuntimeError('Assertions are required')
    if args.collect:
        collect(Path(args.collect[0]), args.collect[1], root)
    audit_folder(root)
    if args.all:
        for archive in sorted(root.rglob(ARCHIVE)):
            if archive.parent != root:
                audit_folder(archive.parent)
        audit_heads()
