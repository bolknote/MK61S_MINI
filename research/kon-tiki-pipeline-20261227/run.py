"""Place a streaming design once and qualify a PLL setting against the routed paths."""
import argparse
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from design import HERE, ROOT, MODES, create, generate_into
import divider
from image import details, verify_rtl
import map_pipeline
from build_host import sha

WORK = ROOT.parent / HERE.name


def prepare(variant, mode):
    if not (ROOT/variant).exists():
        create(variant, mode)
    else:
        # A previous build directory must not hide a changed generator.
        with TemporaryDirectory(dir=ROOT) as temp:
            regenerated = Path(temp)/'rtl'
            generate_into(regenerated, mode)
            for pattern in ('*.v', 'tang.cst', 'schedule.hex', 'build.py', 'pack_outregs.py'):
                for src in regenerated.glob(pattern):
                    assert sha(src) == sha(ROOT/variant/src.name), src.name


def build(variant, seed):
    route = ROOT/f'route-map-{variant}-c16-{seed}'
    if not route.exists():
        try:
            map_pipeline.build(ROOT, variant, seed, 16, dsp_mhz=252)
        except subprocess.CalledProcessError:
            if not (route/'timing.json').exists():
                raise
    log = (route/'route.log').read_text()
    errors = [l for l in log.splitlines() if l.startswith('ERROR:')]
    if 'Program finished normally.' not in log or any('Max frequency' not in e for e in errors):
        raise RuntimeError('Incomplete route or non-timing errors')
    verify_rtl(route, variant)
    return route


def select(route, variant, feedback=None, *, reference_seed=13):
    fmax = details(route)['fmax']
    print(fmax, flush=True)
    if fmax['clk']['achieved'] < 108:
        raise ValueError('Core misses 108 MHz')
    if feedback is None:
        feedback = min(28, int(fmax['divided_dsp_clk']['achieved'] * 4 / 9),
                       int(fmax['separate_dsp.dot.commands.read_clk']['achieved'] / 9))
    if not 24 <= feedback <= 28:
        raise ValueError('Unsupported DSP divider')
    # The mapper always uses the same RTL and 252 MHz target. Only change
    # the fast PLL feedback, then check its packed bits and all path budgets.
    first = ROOT / f'route-map-{variant}-c16-{reference_seed}'
    verify_rtl(first, variant)
    assert sha(first/'tang.json') == sha(route/'tang.json')
    assert sha(first/'tang.cst') == sha(route/'tang.cst')
    out = WORK / (route.name + f'-{feedback*9}')
    WORK.mkdir(exist_ok=True)
    divider.ROW = variant
    if not out.exists():
        divider.build(route, out, feedback, reference_seed=reference_seed)
    info = json.loads((out/'image.json').read_bytes())
    original = json.loads((route/'tang-routed.json').read_bytes())
    pll = original['modules']['top']['cells']['separate_dsp.fast_pll']['parameters']
    assert int(pll['FBDIV_SEL'], 2) == 27
    pll['FBDIV_SEL'] = f'{feedback-1:032b}'
    assert original == json.loads((out/'design.json').read_bytes())
    assert info['source'] == sha(route/'tang-routed.json')
    assert info['routed'] == sha(out/'design.json') and info['netlist'] == sha(route/'tang.json')
    assert info['fpga'] == sha(out/'board.fs') and info['period_ok']
    assert info['original_sta'] == details(route)
    assert info['bits']['dsp']['FDIV'] == feedback
    print(out/'board.fs', info['fpga'], info['slack_ps'], flush=True)
    return info


if __name__ == '__main__':
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument('variant', nargs='?', help='A new experiment. Omit to reproduce the archived placement.')
    args.add_argument('--mode', choices=MODES, default='link')
    args.add_argument('--seed', type=int, default=13)
    args.add_argument('--feedback', type=int, choices=range(24, 29))
    options = args.parse_args()
    if options.variant:
        prepare(options.variant, options.mode)
        select(build(options.variant, options.seed), options.variant, options.feedback)
    else:
        import pipeline_route
        folder = HERE if options.mode == 'link' else HERE/'lean'
        spec = json.loads((folder/'placement.json').read_bytes())
        expected = json.loads((folder/'results.json').read_bytes())['image']
        assert spec['mode'] == options.mode
        prepare(spec['variant'], spec['mode'])
        routed = pipeline_route.rebuild(spec, build, sha, verify_rtl)
        info = select(routed, spec['variant'], expected['bits']['dsp']['FDIV'])
        assert info == expected
