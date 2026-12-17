"""Audit the new attention schedule against the frozen aligned RTL and CPU traces."""
import argparse
import json
import lzma
from pathlib import Path
import shutil
import tempfile
import zlib

import kv
from clock_bench import refresh_limit, split_family
import kv_lanes
import kv_readback
import kv_route
from pipeline_results import (
    BITSTREAM as PREVIOUS, CASES, FREQ, HERE, MKA, TNG6, WINNER as BASELINE,
    counters, oracle, placement, read, sha, verify, verify_mixed,
)

VARIANT = 'kv-ahead'
WINNER = kv_route.OUT
ARCHIVE = 'tang-kv-108-54-216.fs.xz'
BITSTREAM = '780d4bd7be77614a13b739460c0cc8a02fd9ab2df466934fe6cc12ebc028604a'
STAGES = {'kv-bus': (False, False, False), 'kv-row': (True, False, False),
          'kv-twin': (True, True, False), VARIANT: (True, True, True)}


def verify_sources(root):
    # A previous build in the workspace must not silently substitute different RTL.
    with tempfile.TemporaryDirectory(dir=root) as tmp:
        tmp = Path(tmp)
        shutil.copytree(root/'aligned', tmp/'aligned')
        for variant, options in STAGES.items():
            fresh = kv.generate(tmp, variant, *options)
            for path in fresh.iterdir():
                assert sha(path) == sha(root/variant/path.name), (variant, path.name)
    return {f.name: sha(f) for f in sorted((root/VARIANT).glob('*.v'))}


def bursts(root, family, variant, i, result):
    d = root/family/variant
    family, dsp_mhz = split_family(family)
    limit = refresh_limit(dsp_mhz)
    tb = (d/'check.sv').read_text()
    assert 'mem[slot(layer,j)] !== expected[layer*524*128+j]' in tb
    assert 'refresh overdue' in tb and 'incomplete tile' in tb
    rows = counters((d/f'case{i}'/'check.log').read_text(), 'kv commands=')
    assert len(rows) == len(result['counters'])
    for row, bus, stage in zip(rows, result['sdram_cumulative'], result['counters'], strict=True):
        assert 0 < bus['max_gap'] <= limit
        n = stage['positions']
        # Each pair of queries goes through ten layers, two KV heads and K then V.
        # Decode uses one query instead. Each logical vector is exactly 32 words.
        last = 512 if n == 12 else n
        ends = list(range(2, last+1, 2))
        if family == 'integration-dram' and last == 512:
            ends = [2, 4, 510, 512]
        if n == 12:
            ends += list(range(513, 525))
        assert row['beats'] == 40*32*sum(ends)
        assert row['commands'] == 40*sum((x+7)//8 for x in ends)
    pre, total = rows[-2:]
    decode = {k: total[k]-v for k,v in pre.items()}
    for phase in (pre, decode):
        phase['original_32_word_commands'] = phase['beats']//32
        assert phase['value_wait'] >= 0 and phase['key_wait'] >= 0
    return dict(prefill=pre, decode=decode) if family == 'complete-dram' else dict(decode=decode)


def check_case(root, i, control):
    expected = oracle(root, i)
    baseline = verify(root, i, expected, 'complete-dram', 'aligned')
    assert baseline == control['complete-dram']['aligned']
    assert read(root/'oracle'/f'case{i}'/'oracle.json') == control['oracle']
    assert [expected['emulator_passed'], expected['emulator_total']] == control['emulator']
    host = kv_readback.verify(root, VARIANT, i)
    assert host['crc32'] == control['oracle']['kv_crc32']
    item = dict(oracle=control['oracle'], emulator=control['emulator'], host=host,
                short_decode={}, mixed={}, cold={'aligned': baseline})
    for variant in STAGES:
        short = verify(root, i, expected, 'integration-dram', variant)
        assert short['tokens'] == baseline['tokens'] and short['hex'] == baseline['hex']
        item['short_decode'][variant] = dict(
            decode_ms=short['decode_ms'], counters=short['counters'][-1],
            kv=bursts(root, 'integration-dram', variant, i, short)['decode'],
            bench_sha256=short['bench_sha256'])
        if variant != 'kv-bus':
            item['mixed'][variant] = verify_mixed(root, i, variant)

    full = verify(root, i, expected, 'complete-dram', VARIANT)
    assert full['computed_positions'] == baseline['computed_positions'] == 524
    for field in ('tokens', 'hex'):
        assert full[field] == short[field] == baseline[field]
    assert short['counters'][0] == full['counters'][0]
    assert short['sdram_cumulative'][0] == full['sdram_cumulative'][0]
    assert all(a['trit_groups'] == b['trit_groups'] for a,b in
               zip(full['counters'], baseline['counters'], strict=True))
    full['kv'] = bursts(root, 'complete-dram', VARIANT, i, full)
    item['cold'][VARIANT] = full
    item['savings_pct'] = {field: 100*(1-full[field]/baseline[field])
                           for field in ('prefill_s', 'decode_ms')}
    item['saved_cycles'] = {
        label: {k: baseline['counters'][j][k]-full['counters'][j][k]
                for k in ('cycles', 'matrix', 'attention', 'softmax', 'memory_wait')}
        for j,label in [(-2,'prefill'),(-1,'decode')]}
    return item


def package(root, previous):
    assert previous['candidate']['bitstream_sha256'] == sha(root/BASELINE/'tang.fs') == PREVIOUS
    routes = {job: placement(root, job, variant) for job,variant in (
        ('route-map-kv-row-c16-9','kv-row'), ('route-map-kv-twin-c16-9','kv-twin'),
        (kv_route.BASE,VARIANT), ('route-map-kv-ahead-c16-3',VARIANT), (WINNER,VARIANT))}
    result = routes[WINNER]
    assert result['pass'] and result['netlist_sha256'] == routes[kv_route.BASE]['netlist_sha256']
    d = root/WINNER
    for name in ('clocks.py', 'pll_sites.py', 'tang.cst', 'map.abc', 'exp2.hex', 'schedule.hex'):
        assert sha(d/name) == sha(root/kv_route.BASE/name), name
    for name in ('tang.cst', 'exp2.hex', 'schedule.hex'):
        assert sha(d/name) == sha(root/VARIANT/name)
    assert sha(root/'map-kv-ahead-c16/pack_outregs.py') == sha(root/VARIANT/'pack_outregs.py')
    assert result['image_sha256'] == sha(d/'repeat.fs') == BITSTREAM
    nets = read(d/'tang-routed.json')['modules']['top']['netnames']
    route = nets[kv_route.NET]['attributes']['ROUTING'].split(';')[1::3]
    assert set(filter(None, route)) == set(kv_route.PATH)
    assert zlib.crc32((root/'model.tng').read_bytes()) == 0x613ee11e
    image = (d/'tang.fs').read_bytes()
    packet = HERE/ARCHIVE
    if not packet.exists():
        packed = lzma.compress(image, format=lzma.FORMAT_XZ, preset=6)
        assert lzma.decompress(packed) == image
        packet.write_bytes(packed)
    assert lzma.decompress(packet.read_bytes()) == image
    return routes, dict(route=WINNER, archive=ARCHIVE, archive_sha256=sha(packet),
                        bitstream_sha256=BITSTREAM, bitstream_bytes=len(image),
                        repacked_identical=True, image_crc32='613EE11E', fpga_measured=False)


def run(root):
    previous = read(HERE/'pipeline.json')
    assert previous['fabric_hz'] == FREQ and previous['image_sha256'] == TNG6
    info = dict(model_sha256=MKA, image_sha256=TNG6, fabric_hz=FREQ, clocks_mhz=[108,54,216],
                reference_bitstream=PREVIOUS, reference_results_sha256=sha(HERE/'pipeline.json'),
                method='RTL simulation with SDRAM controller. Only cold includes all 512+12 positions. '
                       'Short decode injects CPU KV for positions 4..507. No device timings.',
                source_sha256=verify_sources(root), differential=kv_lanes.verify(root, VARIANT))
    info['tests'] = {name: check_case(root, i, previous['tests'][name])
                     for i,name in enumerate(CASES)}
    for variant in ('aligned', VARIANT):
        info.setdefault('mean', {})[variant] = {
            k: sum(t['cold'][variant][k] for t in info['tests'].values())/len(CASES)
            for k in ('prefill_s','decode_ms')}
    info['routes'], info['candidate'] = package(root, previous)
    (HERE/'kv.json').write_text(json.dumps(info, indent=2, sort_keys=True, ensure_ascii=False)+'\n')
    print(info['mean'])
    print('PASS 1024+24 hashes, 24 tokens, 40 KV CRC32, 2 HEX and emulator traces')
    print(info['candidate'])


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('Assertions required')
    parser = argparse.ArgumentParser()
    parser.add_argument('build', type=Path)
    run(parser.parse_args().build.resolve())
