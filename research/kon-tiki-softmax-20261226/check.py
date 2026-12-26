"""Reproduce the 512+12 comparison from archived counters, without a build or a board."""
import json
import lzma
from pathlib import Path
from statistics import mean
import struct
import sys

HERE = Path(__file__).resolve().parent
PREVIOUS = HERE.parent / 'kon-tiki-252-hil-20261226'
sys.path.insert(0, str(PREVIOUS))
import audit as base


def verify(raw, archive):
    data = json.loads(lzma.decompress(raw))
    runs, info = data['runs'], data['image']
    assert len(runs) == 3
    assert base.digest(archive) == data['archive_sha256']
    assert base.digest(lzma.decompress(archive)) == info['fpga']
    ref = json.loads((base.OLD/'clock252.json').read_bytes())
    old_raw = (PREVIOUS/'traces.json.xz').read_bytes()
    previous = base.verify(old_raw)
    old = json.loads(lzma.decompress(old_raw))['runs']
    baseline = previous['mean']['final_252']
    bits = info['bits']
    assert bits['core'] == dict(IDIV=3, FDIV=12, ODIV=8, SDIV=2, INSEL=19)
    fast = bits['dsp']
    assert fast['ODIV'] == fast['SDIV'] == 4 and fast['INSEL'] == 19
    dsp = 27 * fast['FDIV'] / fast['IDIV']
    clocks = dict(clk=108, divided_dsp_clk=dsp/4)
    clocks['separate_dsp.dot.commands.read_clk'] = dsp
    timing = info.get('original_sta', info)
    placements = json.loads((HERE/'placements.json').read_bytes())
    assert set(placements) == {'seed13', 'seed9', 'seed17', 'seed9_fixed'}
    assert all(v['netlist_sha256'] == info['netlist'] for v in placements.values())
    assert placements['seed13']['routed_sha256'] == info['source']
    assert all(placements['seed13'][k] == v for k, v in timing.items())
    for row in placements.values():
        for name, path in row['paths'].items():
            period = round(1e6 / row['fmax'][name]['constraint'])
            budget = period // 2 if path['half_cycle'] else period
            assert row['slack_ps'][name] == budget - path['delay_ps']
    assert min(info['slack_ps'].values()) >= 0
    assert info['slack_ps'].keys() == clocks.keys() == timing['fmax'].keys()
    assert all(timing['fmax'][k]['achieved'] >= f for k, f in clocks.items())
    if 'original_sta' in info:
        assert info['period_ok'] and info['clocks'] == clocks
    else:
        assert info['passed'] and dsp == 252
    checks = runs[0]
    assert checks['dot'] == dict(count=515, errors=[]) and not checks['walk']['diff']
    for mode in ('model', 'unit'):
        assert checks['stages'][mode]['data'] == old['routed']['stages'][mode]['data']
    assert [r['n'] for r in checks['prefix']] == [4, 4, 1, 2, 3, 4, 1, 4]
    for probe in checks['prefix']:
        assert probe['got'] == probe['expected'] == old['routed']['cases']['square_sin']['prefill_hashes'][:probe['n']]
        assert probe['layer_ok'] == [1]*10 and not probe.get('kv0_diff')

    diag = data['diagnostic']
    failed = diag['trial']
    assert diag['fpga'] == failed['fpga'] and diag['routed'] == info['source']
    assert diag['bits']['core'] == bits['core'] and diag['bits']['dsp'] == dict(fast, FDIV=28)
    assert failed['dot']['count'] == 515 and len(failed['dot']['errors']) == 405
    assert not failed['walk']['diff'] and not failed.get('cases')
    assert all(failed[k] == checks[k] for k in ('serial', 'image', 'model'))
    errors = {}
    for k, vec in checks['stages']['model']['data'].items():
        bad = failed['stages']['model']['data'][k]
        assert len(bad) == len(vec) == 128
        errors[k] = sum(x != y for x, y in zip(bad, vec))
    assert errors == dict(embedding=0, normalized=0, query=128, key_value=128)
    assert len(failed['prefix']) == 8 and all(p['got'][0] != p['expected'][0] for p in failed['prefix'])

    reference = old['routed-final']
    checksums = {}
    for key in base.CASES:
        emulator = data['emulator'][key].encode()
        assert len(emulator.splitlines()) == 64
        checksums[key] = base.digest(emulator)
    counters = []
    for run in runs:
        assert run['fpga'] == info['fpga'] and run['serial'] == '2025030317'
        assert run['model'] == ref['model_sha256'] and run['image'] == ref['image_sha256']
        assert run['crc_after'] == reference['crc_after'] == '613ee11e'
        assert set(run['cases']) == set(base.CASES)
        row = {}
        for key in base.CASES:
            case = run['cases'][key]
            base.validate_case(case, ref['tests'][key])
            sequence = data['prompts'][key] + [x[1] for x in case['decode']]
            assert base.digest(struct.pack('<524H', *sequence)) == ref['tests'][key]['sequence_sha256']
            # Compare input, output and hash at every decode position as well
            # as all prefill positions. Only counters may differ.
            expected = reference['cases'][key]
            assert case == {**expected, 'counters': case['counters']}
            row[key] = case['counters']
        for key, value in base.timing(row.values()).items():
            if key != 'tokens_s':
                assert abs(value - run[key]) < 1e-10
        counters.append(row)
    all_new = [c for row in counters for c in row.values()]
    all_old = [old[n]['cases'][k]['counters'] for n in base.FINAL for k in base.CASES]
    assert base.timing(all_old) == baseline
    current = base.timing(all_new)
    gain = {k: 100*(1-current[k]/baseline[k]) for k in ('prefill_s', 'decode_ms', 'total_s')}
    def averages(group):
        return {phase: mean(v['prefill'][phase] for v in group)
                for phase in ('total', 'matrix', 'attention', 'softmax', 'sdram_wait')}
    n = len(all_new)
    return dict(image=info, archive_sha256=data['archive_sha256'], traces_sha256=base.digest(raw),
                clocks_mhz=[108, dsp/4, dsp], model_sha256=ref['model_sha256'],
                image_sha256=ref['image_sha256'], model_crc32=reference['crc_after'],
                diagnostic_252=dict(fpga=diag['fpga'], dot_errors=len(failed['dot']['errors']),
                                    wrong_words=errors, failed_prefixes=len(failed['prefix'])),
                answers=previous['answers'], checks=dict(requests=n, prefill_hashes=n*512,
                decode_hashes=n*12, tokens=n*12, kv_crc=n*20, emulator_inputs=n*64),
                emulator_sha256=checksums, counters=counters,
                prefill_cycles=dict(previous=averages(all_old), current=averages(all_new)),
                times=[base.timing(row.values()) for row in counters],
                mean=dict(previous=baseline, current=current), saved_percent=gain,
                saved_ms_vs_7_384=1000*(7.384-current['prefill_s']))


if __name__ == '__main__':
    result = verify((HERE/'traces.json.xz').read_bytes(), (HERE/'row20.fs.xz').read_bytes())
    assert result == json.loads((HERE/'results.json').read_bytes())
    print('PASS', result['checks'], result['mean'])
