"""Verify the shipped FPGA image and hardware traces without a board or build tree."""
from hashlib import sha256
import json
import lzma
from pathlib import Path
from statistics import mean
import struct

if not __debug__:
    raise RuntimeError('Run without -O')

HERE = Path(__file__).resolve().parent
OLD = HERE.parent/'kon-tiki-attention-20261216'
FINAL = ('routed', 'routed-repeat', 'routed-final')
CASES = ('square_sin', 'square_sum')
HZ = 108_000_000


def digest(raw):
    return sha256(raw).hexdigest()


def timing(rows):
    pre = mean(r['prefill']['total'] for r in rows)/HZ
    dec = mean(r['decode']['total'] for r in rows)/HZ
    return dict(prefill_s=pre, decode_ms=dec*1000/12, tokens_s=12/dec, total_s=pre+dec)


def validate_case(actual, ref):
    pre, gen = actual['prefill_hashes'], actual['decode']
    assert len(pre) == 512 and len(gen) == 12
    assert [v[0] for v in gen] == list(range(513, 525))
    assert [v[1] for v in gen[1:]] == ref['tokens'][:-1]
    assert [v[2] for v in gen] == ref['tokens']
    assert [v[3] for v in gen] == ref['decode_hashes']
    hashes = [int(x, 16) for x in pre + ref['decode_hashes']]
    assert digest(struct.pack('<524I', *hashes)) == ref['positions_sha256']
    for key, n in [('kv_prefill', '512'), ('kv_decode', '524')]:
        assert actual[key] == ref['host']['crc32'][n] and len(actual[key]) == 10
    assert actual['hex'] == ref['hex']
    assert [actual['emulator_passed'], actual['emulator_total']] == ref['emulator']


def diagnostics(runs):
    ref = runs['trace240']['stages']
    result = {}
    for name in ('trace252', 'lower216', 'slow81', 'twobits', 'fivebits', 'fivebits-repeat', 'routed'):
        values = runs[name]['stages']
        row = {}
        for mode, stage in ref.items():
            for key, vector in stage['data'].items():
                actual = values[mode]['data'][key]
                assert len(vector) == len(actual) == 128
                row[mode+'_'+key] = sum(a != b for a, b in zip(vector, actual))
        assert row['model_embedding'] == 0
        if name in ('fivebits', 'fivebits-repeat', 'routed'):
            assert not any(row.values())
        result[name] = row
    walk = {n:len(runs[n]['walk']['diff']) for n in
            ('walk252', 'twobits', 'fivebits', 'fivebits-repeat', 'routed')}
    assert list(walk.values()) == [69, 1, 0, 0, 0]
    assert result['trace252']['model_normalized'] == 115
    assert result['twobits']['model_normalized'] == 80
    for name in ('original', 'fivebits-repeat', 'routed'):
        trial = runs[name]
        assert trial['dot'] == dict(count=515, errors=[])
        assert len(trial['prefix']) == 8
        assert set(row['n'] for row in trial['prefix']) == {1, 2, 3, 4}
        for row in trial['prefix']:
            assert row['expected'] == runs['control']['cases']['square_sin']['prefill_hashes'][:row['n']]
            if name == 'original':
                assert row['expected'][0] != row['got'][0] and not any(row['layer_ok'])
            else:
                assert row['expected'] == row['got'] and row['layer_ok'] == [1]*10
                assert not row.get('kv0_diff')
    return dict(wrong_fp32_words=result, wrong_walk_words=walk,
                first_walk_error=runs['walk252']['walk']['diff'][0],
                first_hash=runs['routed']['prefix'][0]['got'][0])


def verify(raw):
    data = json.loads(lzma.decompress(raw))
    bits, runs = data['candidate'], data['runs']
    old = json.loads((OLD/'clock252.json').read_bytes())
    slow = json.loads((OLD/'clock240.json').read_bytes())
    archive = (HERE/'tang-flow-108-63-252.fs.xz').read_bytes()
    assert digest(archive) == bits['archive_sha256']
    assert digest(lzma.decompress(archive)) == bits['bitstream_sha256']
    assert bits['repacked_identical'] and bits['fpga_measured']
    sta = bits['route_report']
    assert sta['pass'] and sta['image_sha256'] == bits['bitstream_sha256']
    assert sta['pll_bits'] == old['candidate']['route_report']['pll_bits']
    assert sta['netlist_sha256'] == old['candidate']['route_report']['netlist_sha256']
    assert sorted(round(c['constraint']) for c in sta['timing'].values()) == [63,108,252]
    assert all(c['achieved'] >= c['constraint'] for c in sta['timing'].values())
    assert sta['path_slack_ps'].keys() == sta['timing'].keys() and min(sta['path_slack_ps'].values()) >= 0
    for label, row in runs.items():
        assert row['model'] == old['model_sha256'] and row['image'] == old['image_sha256']
        assert row['serial'] == '2025030317' and row['crc_after'] == '613ee11e'
        if label in FINAL:
            assert row['fpga'] == bits['bitstream_sha256']
        if label in ('original', 'trace252', 'walk252'):
            assert row['fpga'] == old['candidate']['bitstream_sha256']
        if label in ('trace240', 'control'):
            assert row['fpga'] == slow['candidate']['bitstream_sha256']
    assert runs['fivebits']['fpga'] == runs['fivebits-repeat']['fpga']
    counters = {}
    for label in ('control', 'fivebits', 'fivebits-repeat', *FINAL):
        trial = runs[label]
        assert set(trial['cases']) == set(CASES)
        counters[label] = {}
        for key in CASES:
            c = trial['cases'][key]
            for report in (old, slow):
                validate_case(c, report['tests'][key])
            ref = runs['control']['cases'][key]
            for field in ('prefill_hashes', 'decode', 'kv_prefill', 'kv_decode', 'hex'):
                assert c[field] == ref[field]
            counters[label][key] = c['counters']
        for key, value in timing(counters[label].values()).items():
            if key != 'tokens_s':
                assert abs(value - trial[key]) < 1e-10
    baseline = timing(counters['control'].values())
    winner = timing([c for k in FINAL for c in counters[k].values()])
    saved = {k:100*(1-winner[k]/baseline[k]) for k in ('prefill_s', 'decode_ms', 'total_s')}
    answers = {k:{field:old['tests'][k][field] for field in
               ('tokens', 'decode_hashes', 'positions_sha256', 'hex', 'emulator')} for k in CASES}
    n = len(FINAL)*len(CASES)
    return dict(candidate=bits, traces_sha256=digest(raw), model=old['model_sha256'],
                image=old['image_sha256'], crc32='613ee11e', clocks_mhz=[108,63,252],
                diagnostic=diagnostics(runs), counters=counters, answers=answers,
                checks=dict(requests=n, hashes=n*524, tokens=n*12, kv_crc=n*20, emulator_inputs=n*64),
                mean={'control_240':baseline, 'final_252':winner},
                prefill_ms_saved_vs_7_410=(7.410-winner['prefill_s'])*1000,
                time_saved_percent_vs_control=saved)


if __name__ == '__main__':
    result = verify((HERE/'traces.json.xz').read_bytes())
    assert result == json.loads((HERE/'results.json').read_bytes())
    print('PASS', result['checks'], result['mean'])
