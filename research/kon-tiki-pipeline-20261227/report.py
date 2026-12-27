"""Verify the cold runs against both the CPU oracle and the previous Tang archive."""
import argparse
import json
import lzma
from pathlib import Path
from statistics import mean
import struct
import sys

HERE = Path(__file__).resolve().parent
PREV = HERE.parent/'kon-tiki-softmax-20261226'
sys.path.insert(0, str(PREV))
import check as prev
from check import base

WORK = HERE.parents[1]/'.build'
ARCHIVE = 'pipeline.fs.xz'


def read(path):
    return json.loads(path.read_bytes())


def clocks(image):
    bits = image['bits']
    assert bits['core'] == dict(IDIV=3, FDIV=12, ODIV=8, SDIV=2, INSEL=19)
    fast = bits['dsp']
    assert 24 <= fast['FDIV'] <= 28
    assert fast == dict(IDIV=3, FDIV=fast['FDIV'], ODIV=4, SDIV=4, INSEL=19)
    hz = 9*fast['FDIV']
    names = ('clk', 'divided_dsp_clk', 'separate_dsp.dot.commands.read_clk')
    rates = dict(zip(names, (108, hz/4, hz)))
    assert image['clocks'] == rates and image['period_ok']
    orig = image['original_sta']
    assert orig['fmax'].keys() == image['slack_ps'].keys() == rates.keys()
    for name in names:
        assert orig['fmax'][name]['achieved'] >= rates[name]
        assert image['slack_ps'][name] >= 0
    return list(rates.values())


def verify(raw, archive):
    data = json.loads(lzma.decompress(raw))
    runs, info = data['runs'], data['image']
    assert len(runs) == 3 and base.digest(archive) == data['archive_sha256']
    assert base.digest(lzma.decompress(archive)) == info['fpga']
    rates = clocks(info)
    previous = (PREV/'traces.json.xz').read_bytes()
    report = prev.verify(previous, (PREV/'row20.fs.xz').read_bytes())
    assert report == read(PREV/'results.json')
    old = json.loads(lzma.decompress(previous))
    assert data['prompts'] == old['prompts'] and data['emulator'] == old['emulator']
    oracle = read(base.OLD/'clock252.json')
    first = runs[0]
    assert first['dot'] == dict(count=515, errors=[]) and not first['walk']['diff']
    for mode in ('unit', 'model'):
        assert first['stages'][mode]['data'] == old['runs'][0]['stages'][mode]['data']
    assert [r['n'] for r in first['prefix']] == [4,4,1,2,3,4,1,4]
    for r in first['prefix']:
        expected = old['runs'][0]['cases']['square_sin']['prefill_hashes'][:r['n']]
        assert r['got'] == r['expected'] == expected
        assert r['layer_ok'] == [1]*10 and not r.get('kv0_diff')
    counters = []
    for i, run in enumerate(runs):
        assert run['fpga'] == info['fpga'] and run['serial'] == '2025030317'
        assert run['model'] == oracle['model_sha256'] and run['image'] == oracle['image_sha256']
        assert run['crc_after'] == '613ee11e'
        assert set(run['cases']) == set(base.CASES)
        row = {}
        for key in base.CASES:
            case = run['cases'][key]
            ref = oracle['tests'][key]
            base.validate_case(case, ref)
            inputs = data['prompts'][key] + [v[1] for v in case['decode']]
            assert base.digest(struct.pack('<524H', *inputs)) == ref['sequence_sha256']
            expected = old['runs'][i]['cases'][key]
            assert case == dict(expected, counters=case['counters'])
            row[key] = case['counters']
        for field, value in base.timing(row.values()).items():
            if field != 'tokens_s':
                assert abs(value - run[field]) < 1e-10
        counters.append(row)
    samples = [v for row in counters for v in row.values()]
    cur = base.timing(samples)
    best = report['mean']['current']
    saved = {k: 100*(1-cur[k]/best[k]) for k in ('prefill_s', 'decode_ms', 'total_s')}
    phases = ('total', 'matrix', 'attention', 'softmax', 'sdram_wait')
    cycles = {k: mean(v['prefill'][k] for v in samples) for k in phases}
    n = len(samples)
    return dict(image=info, archive_sha256=data['archive_sha256'], traces_sha256=base.digest(raw),
                clocks_mhz=rates, model_sha256=oracle['model_sha256'], image_sha256=oracle['image_sha256'],
                model_crc32=first['crc_after'], answers=report['answers'], emulator_sha256=report['emulator_sha256'],
                checks=dict(requests=n, prefill_hashes=n*512, decode_hashes=n*12, tokens=n*12,
                            kv_crc=n*20, emulator_inputs=n*64),
                counters=counters, times=[base.timing(row.values()) for row in counters],
                prefill_cycles=dict(previous=report['prefill_cycles']['current'], current=cycles),
                mean=dict(previous=best, current=cur), saved_percent=saved)


def collect(folder, label, dest):
    board = WORK/base.OLD.name/'board'
    archive = (WORK/HERE.name/(label+'-archive')/'board.fs.xz').read_bytes()
    assert lzma.decompress(archive) == (folder/'board.fs').read_bytes()
    oracle = read(board/'oracles.json')['packed']['cases']
    emulator = {k: (board/'packed'/k/'emulator.tsv').read_bytes() for k in base.CASES}
    runs = []
    for suffix in ('', '-repeat', '-archive'):
        path = WORK/base.HERE.name/(label+suffix)
        log = (path/'jtag.log').read_text()
        assert 'write to ram' in log and 'Load SRAM' in log and log.strip().endswith('DONE')
        runs.append(read(path/'trial.json'))
        for key in base.CASES:
            assert (path/(key+'-emulator.tsv')).read_bytes() == emulator[key]
            row = runs[-1]['cases'][key]
            for field in ('prefill_hashes', 'decode', 'kv_prefill', 'kv_decode', 'hex'):
                assert row[field] == oracle[key][field]
    payload = dict(image=read(folder/'image.json'), archive_sha256=base.digest(archive), runs=runs,
                   prompts={k: oracle[k]['prompt_ids'] for k in base.CASES},
                   emulator={k: v.decode() for k, v in emulator.items()})
    raw = lzma.compress(json.dumps(payload, sort_keys=True, separators=(',', ':')).encode())
    report = verify(raw, archive)
    dest.mkdir(exist_ok=True)
    (dest/ARCHIVE).write_bytes(archive)
    (dest/'traces.json.xz').write_bytes(raw)
    (dest/'results.json').write_text(json.dumps(report, indent=2)+'\n')
    return report


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--collect', nargs=2, metavar=('FOLDER', 'LABEL'))
    parser.add_argument('--directory', type=Path, default=HERE)
    args = parser.parse_args()
    root = args.directory
    if args.collect:
        collect(Path(args.collect[0]), args.collect[1], root)
    result = verify((root/'traces.json.xz').read_bytes(), (root/ARCHIVE).read_bytes())
    assert result == read(root/'results.json')
    print('PASS', result['checks'], result['mean'], result['saved_percent'])
