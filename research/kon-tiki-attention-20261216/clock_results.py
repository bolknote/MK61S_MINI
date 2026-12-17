"""Audit the two cold runs, the CPU oracle and the three physical clock nets."""
import argparse
import json
import lzma
from pathlib import Path
import subprocess
from statistics import mean

import clock240
import clock_route
import flow_results as flow
import kv_readback
import kv_results
from pipeline_results import (
    CASES, FREQ, HERE, MKA, TNG6, oracle, placement, read, sha, verify, verify_mixed,
)

BASE, FAST = clock240.BASE, clock240.FAST
FREQUENCIES = {'clk':108, 'divided_dsp_clk':60, 'separate_dsp.dot.commands.read_clk':240}
ARCHIVE = 'tang-flow-108-60-240.fs.xz'


def test_case(root, i, saved):
    expected = oracle(root,i)
    assert saved['oracle']==read(root/'oracle'/f'case{i}'/'oracle.json')
    assert saved['emulator']==[expected['emulator_passed'],expected['emulator_total']]
    allowed = sum(len(d[-1]) for d in saved['oracle']['decode'])
    ref = root/'clock-reference'
    runs = []
    for where, family in ((ref,'complete-dram'),(root,'complete-dram-240')):
        run = verify(where,i,expected,family,BASE)
        run['kv'] = kv_results.bursts(where,family,BASE,i,run)
        run['work'] = flow.profile(where,family,i,allowed)
        runs.append(run)
    a,b = runs
    # The rerun must reproduce the archived baseline, including bus activity.
    assert a==saved['cold'][BASE]
    assert (a['tokens'],a['hex'])==(b['tokens'],b['hex'])
    for old,new in zip(a['counters'],b['counters'],strict=True):
        for key in ('positions','trit_groups','softmax'):
            assert old[key]==new[key], key
    for phase in ('prefill','decode'):
        for field in ('commands','beats'):
            assert a['kv'][phase][field]==b['kv'][phase][field]
        for field in ('rotations','tables','requests','words','gates'):
            assert a['work'][phase][field]==b['work'][phase][field]
    host = kv_readback.verify(root,BASE,i,dsp_mhz=240)
    assert host['crc32']==saved['host']['crc32']=={'512':expected['kv_prefill'],'524':expected['kv_decode']}
    mixed = verify_mixed(root,i,BASE,dsp_mhz=240)
    mixed['work'] = flow.profile(root,'mixed-dram-7-240',i,allowed)
    shifted = verify(root,i,expected,'integration-dram-9-240',BASE)
    assert (shifted['tokens'],shifted['hex'])==(b['tokens'],b['hex'])
    def summary(run):
        return {k:run[k] for k in ('prefill_s','decode_ms','bench_sha256','work','kv')} | {
            'prefill':run['counters'][-2], 'decode':run['counters'][-1],
            'bus_after_prefill':run['sdram_cumulative'][-2],
            'bus_after_decode':run['sdram_cumulative'][-1]}
    return dict(reference=summary(a),fast=summary(b),tokens=b['tokens'],hex=b['hex'],
                emulator=saved['emulator'], positions_sha256=saved['oracle']['positions_sha256'],
                sequence_sha256=saved['oracle']['sequence'], host=host, mixed=mixed,
                shifted_short_decode_ms=shifted['decode_ms'],
                decode_hashes=[x[3] for x in expected['decode']])


def inspect_plls(d):
    m = read(d/'tang-routed.json')['modules']['top']
    a,b = [m['cells'][k] for k in ('pll','separate_dsp.fast_pll')]
    assert a['type']==b['type']=='rPLL'
    assert a['connections']['CLKOUT']==b['connections']['CLKIN']
    out = [a['connections']['CLKOUT'],b['connections']['CLKOUTD'],b['connections']['CLKOUT']]
    assert out==[m['netnames'][n]['bits'] for n in FREQUENCIES]
    def pll(cell):
        p = cell['parameters']
        fin = int(p['FCLKIN'])
        idiv,fdiv,odiv = [int(p[k+'_SEL'],2) for k in ('IDIV','FBDIV','ODIV')]
        assert fin*(fdiv+1)%(idiv+1)==0
        freq = fin*(fdiv+1)//(idiv+1)
        return dict(input_mhz=fin, idiv=idiv+1, fbdiv=fdiv+1, odiv=odiv,
                    vco_mhz=freq*odiv, output_mhz=freq)
    core,dsp = pll(a),pll(b)
    div = int(b['parameters']['DYN_SDIV_SEL'],2)
    assert core['input_mhz']==27 and core['output_mhz']==dsp['input_mhz']==108
    assert dsp['output_mhz']==240 and div==4
    return dict(core=core,dsp=dsp,sdram_divider=div)


def check_wires(root):
    a,b = root/clock_route.BASE,root/clock_route.OUT
    for fname in ('tang.json','clocks.py','pll_sites.py','map.abc','tang.cst'):
        assert sha(a/fname)==sha(b/fname)
    before,after = [read(d/'tang-routed.json')['modules']['top'] for d in (a,b)]
    assert before['cells']==after['cells']
    cmd = [root/'deps/prev/oss-cad-suite/bin/nextpnr-himbaechel',
           '--device','GW2AR-LV18QN88C8/I7','--vopt','family=GW2A-18C','--run',HERE/'clock_route.py']
    log = subprocess.check_output(cmd,cwd=b,text=True,stderr=subprocess.STDOUT)
    changed, = [json.loads(x.removeprefix('Endpoints ')) for x in log.splitlines()
                if x.startswith('Endpoints ')]
    return dict(cells_unchanged=len(after['cells']),sinks_checked=changed,
                before_mhz=read(a/'timing.json')['fmax']['clk']['achieved'])


def image(root,route):
    d = root/route
    sta = placement(root,route,FAST,expected_clocks=FREQUENCIES.values())
    assert sta['pass']
    assert {k:round(v['constraint']) for k,v in sta['timing'].items()}==FREQUENCIES
    assert 'ERROR:' not in (d/'route.log').read_text()
    if route==clock_route.OUT:
        sta['wires'] = check_wires(root)
    # nextpnr reports Fmax in full periods. ACT/READ control has only
    # half a period from the rising bridge edge to the falling SDRAM edge.
    margins = sta.pop('slack_ps')
    sta['period_margin_ps'] = margins
    paths = read(d/'timing.json')['critical_paths']
    sta['path_slack_ps'] = {}
    for p in paths:
        clk = p['from'].split()[-1]
        if clk not in FREQUENCIES or clk!=p['to'].split()[-1]:
            continue
        factor = 1 if p['from']==p['to'] else 2
        period = round(1e6/sta['timing'][clk]['constraint'])
        delay = round(1000*sum(a['delay'] for a in p['path']))
        margin = period//factor-delay
        assert margin>=0
        sta['path_slack_ps'][clk] = min(sta['path_slack_ps'].get(clk,margin),margin)
    assert sta['path_slack_ps'].keys()==FREQUENCIES.keys()
    for f in ('tang.cst','exp2.hex','schedule.hex'):
        assert sha(d/f)==sha(root/BASE/f)
    for f in (d/'rtl').glob('*.v'):
        if f.name!='tang_top.v':
            assert sha(f)==sha(root/BASE/f.name)
    sta['pll'] = inspect_plls(d)
    tool = root/'deps/prev/oss-cad-suite/bin/tabbypy3'
    with (d/'clock-bits.log').open('w') as stream:
        sta['pll_bits'] = json.loads(subprocess.check_output(
            [tool,HERE/'clock_bits.py','tang.fs'],cwd=d,stderr=stream))
    with (d/'repeat.log').open('w') as stream:
        subprocess.run([tool,root/FAST/'pack_outregs.py','-d','GW2A-18C','-o','repeat.fs',
                        'tang-routed.json'],cwd=d,stdout=stream,stderr=subprocess.STDOUT,check=True)
    assert sha(d/'repeat.fs')==sta['image_sha256']
    payload = (d/'tang.fs').read_bytes()
    target = HERE/ARCHIVE
    if not target.exists():
        target.write_bytes(lzma.compress(payload,preset=6))
    assert lzma.decompress(target.read_bytes())==payload
    return dict(route=route,route_report=sta, archive=ARCHIVE, archive_sha256=sha(target),
                bitstream_sha256=sha(d/'tang.fs'),top_sha256=sha(d/'rtl/tang_top.v'),
                repacked_identical=True,fpga_measured=False)


def run(root,route):
    previous = read(HERE/'flow.json')
    assert previous['source_sha256']==flow.verify_sources(root)
    assert previous['candidate']['bitstream_sha256']==flow.BITSTREAM
    assert previous['model_sha256']==MKA and previous['image_sha256']==TNG6
    reference = (root/'clock-reference/complete-dram'/BASE/'check.sv').read_text()
    expected = clock240.memory_clock(clock240.bench_clocks(reference))
    expected = clock240.one(expected,'idle_gap > 692','idle_gap > 764')
    assert (root/'complete-dram-240'/BASE/'check.sv').read_text()==expected
    tests = {key:test_case(root,i,previous['tests'][key]) for i,key in enumerate(CASES)}
    averages = {}
    for name in ('reference','fast'):
        start = mean(x[name]['prefill_s'] for x in tests.values())
        token = mean(x[name]['decode_ms'] for x in tests.values())
        averages[name] = dict(prefill_s=start,decode_ms=token,total_s=start+12*token/1000)
    assert averages['reference']==previous['mean'][BASE]
    saved = {k:100*(1-averages['fast'][k]/v) for k,v in averages['reference'].items()}
    report = dict(method='Verilator pin-level SDRAM, cold 512 + 12 greedy tokens per case. '
                  'Shifted short and mixed checks excluded from cycle measurements.',
                  fabric_hz=FREQ, clocks_mhz=[108,60,240], reference_clocks_mhz=[108,54,216],
                  reference_bitstream=flow.BITSTREAM,reference_results_sha256=sha(HERE/'flow.json'),
                  model_sha256=MKA,image_sha256=TNG6, tests=tests, mean=averages, savings_pct=saved)
    print(averages,saved,flush=True)
    print('PASS 1024+24 hashes, 24 tokens, KV after 512/524, 40 CRC32, 2 HEX and emulator traces')
    if route:
        report['candidate'] = image(root,route)
        (HERE/'clock240.json').write_text(json.dumps(report,indent=2,sort_keys=True)+'\n')
        print(report['candidate']['bitstream_sha256'])


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build',type=Path)
    parser.add_argument('--route',help='Include post-route timing, repack the image and save results')
    args=parser.parse_args()
    run(args.build.resolve(),args.route)
