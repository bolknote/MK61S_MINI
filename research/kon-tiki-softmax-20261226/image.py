"""Pack one routed layout and verify its RTL, three clocks and complete timing report."""
import argparse
import json
from pathlib import Path
import subprocess

from prepare import OLD, ROOT, ROW
from build_host import sha
from clock_results import frequencies, inspect_plls


def verify_rtl(directory, variant):
    rtl = ROOT / variant
    for path in (directory / 'rtl').glob('*.v'):
        assert sha(path) == sha(rtl / path.name)
    for name in ('model.v', 'softmax.v', 'exp32.v', 'attention.v'):
        assert (directory / 'rtl' / name).exists()
    synth = (directory / 'synth.log').read_text()
    assert 'Networks are equivalent' in synth and 'NOT EQUIVALENT' not in synth.upper()
    assert sha(directory/'tang.cst') == sha(rtl/'tang.cst')


def details(route):
    timing = json.loads((route/'timing.json').read_bytes())
    clocks = timing['fmax']
    assert {k:round(v['constraint']) for k,v in clocks.items()} == frequencies(252)
    margins = {}
    for path in timing['critical_paths']:
        clk = path['from'].split()[-1]
        if clk not in clocks or path['to'].split()[-1] != clk:
            continue
        period = round(1e6/clocks[clk]['constraint'])
        if path['to'] != path['from']:
            period //= 2
        slack = period - round(1000*sum(arc['delay'] for arc in path['path']))
        margins[clk] = min(margins.get(clk, slack), slack)
    assert margins.keys() == clocks.keys()
    return dict(fmax=clocks, slack_ps=margins, passed=min(margins.values()) >= 0
                and all(v['achieved'] >= v['constraint'] for v in clocks.values()))


def pack(route, synth, *, diagnostic=False, variant=ROW):
    verify_rtl(synth, variant)
    for name in ('tang.json', 'tang.cst', 'clocks.py', 'exp2.hex', 'schedule.hex'):
        assert sha(route/name) == sha(synth/name)
    info = details(route)
    info['pll'] = inspect_plls(route, 252)
    print(info, flush=True)
    errors = [l for l in (route/'route.log').read_text().splitlines() if l.startswith('ERROR:')]
    if errors and not all('Max frequency' in line for line in errors):
        raise RuntimeError(errors)
    if not diagnostic and (errors or not info['passed']):
        raise RuntimeError('Timing violation')
    tools = ROOT/'deps/prev/oss-cad-suite/bin'
    with (route/'pack-board.log').open('w') as stream:
        subprocess.run([tools/'tabbypy3', ROOT/variant/'pack_outregs.py', '-d', 'GW2A-18C',
                        '-o', 'board.fs', 'tang-routed.json'], cwd=route, check=True,
                       stdout=stream, stderr=subprocess.STDOUT)
        info['bits'] = json.loads(subprocess.check_output(
            [tools/'tabbypy3', OLD/'clock_bits.py', 'board.fs', '252'], cwd=route, stderr=stream))
    info.update(fpga=sha(route/'board.fs'), netlist=sha(route/'tang.json'),
                routed=sha(route/'tang-routed.json'))
    (route/'image.json').write_text(json.dumps(info, indent=2)+'\n')
    print(info['fpga'], flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('route', type=Path)
    parser.add_argument('--diagnostic', action='store_true')
    parser.add_argument('--synth', type=Path, default=ROOT/f'route-map-{ROW}-c16-13')
    args = parser.parse_args()
    pack(args.route.resolve(), args.synth.resolve(), diagnostic=args.diagnostic)
