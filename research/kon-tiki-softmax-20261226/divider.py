"""Repack only a static PLL divider on an existing row20 placement, then read the bits back."""
import argparse
import json
from pathlib import Path
import subprocess

from prepare import OLD, ROOT, ROW
from build_host import sha
from image import details, verify_rtl
from clock_results import inspect_plls


def build(src, dst, feedback, *, reference_seed=13):
    assert 24 <= feedback <= 28
    template = ROOT / f'route-map-{ROW}-c16-{reference_seed}'
    verify_rtl(template, ROW)
    assert sha(src/'tang.json') == sha(template/'tang.json')
    params = inspect_plls(src, 252)
    design = json.loads((src/'tang-routed.json').read_bytes())
    cells = design['modules']['top']['cells']
    clocks = {'clk': 108, 'divided_dsp_clk': 9*feedback/4, 'separate_dsp.dot.commands.read_clk': 9*feedback}
    p = cells['separate_dsp.fast_pll']['parameters']
    assert int(p['IDIV_SEL'], 2) == 2 and int(p['FBDIV_SEL'], 2) == 27
    p['FBDIV_SEL'] = f'{feedback-1:032b}'
    report = details(src)
    # The paths and their delays did not change. Retain the original report,
    # including any failing target, alongside a separate period check.
    margins = {}
    for path in json.loads((src/'timing.json').read_bytes())['critical_paths']:
        clk = path['from'].split()[-1]
        if clk not in clocks or path['to'].split()[-1] != clk:
            continue
        period = int(1e6/clocks[clk])
        if path['to'] != path['from']:
            period //= 2
        slack = period - round(1000*sum(arc['delay'] for arc in path['path']))
        margins[clk] = min(margins.get(clk, slack), slack)
    assert margins.keys() == clocks.keys()
    if min(margins.values()) < 0 or any(report['fmax'][k]['achieved'] < f for k, f in clocks.items()):
        raise ValueError(f'Frequency above routed limit: {margins}')
    dst.mkdir()
    (dst/'design.json').write_text(json.dumps(design, separators=(',', ':')))
    tools = ROOT/'deps/prev/oss-cad-suite/bin'
    with (dst/'pack.log').open('w') as stream:
        subprocess.run([tools/'tabbypy3', ROOT/ROW/'pack_outregs.py', '-d', 'GW2A-18C',
                        '-o', 'board.fs', 'design.json'], cwd=dst, check=True,
                       stdout=stream, stderr=subprocess.STDOUT)
        code = f'''from clock_bits import *
db = chipdb.load_chipdb(files("apycula")/"GW2A-18C.msgpack.xz")
bm = chipdb.tile_bitmap(db,read_bitstream("board.fs")[0],empty=True)
print(json.dumps(dict(core=decode(db,bm,55,-1),dsp=decode(db,bm,0,1))))'''
        bits = json.loads(subprocess.check_output([tools/'tabbypy3', '-c',
            f'import sys; sys.path.insert(0,{str(OLD)!r})\n'+code], cwd=dst, stderr=stream))
    for k, fd in [('core', 12), ('dsp', feedback)]:
        assert bits[k] == dict(IDIV=3, FDIV=fd, ODIV=params[k]['odiv'],
                               SDIV=2 if k=='core' else 4, INSEL=19)
    info = dict(fpga=sha(dst/'board.fs'), netlist=sha(src/'tang.json'), source=sha(src/'tang-routed.json'),
                routed=sha(dst/'design.json'), bits=bits, original_sta=report, clocks=clocks,
                slack_ps=margins, period_ok=min(margins.values()) >= 0 and
                all(report['fmax'][k]['achieved'] >= f for k,f in clocks.items()))
    (dst/'image.json').write_text(json.dumps(info, indent=2)+'\n')
    print(info['fpga'], clocks, margins, flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('out', type=Path)
    parser.add_argument('feedback', type=int)
    args = parser.parse_args()
    build(args.source.resolve(), args.out.resolve(), args.feedback)
