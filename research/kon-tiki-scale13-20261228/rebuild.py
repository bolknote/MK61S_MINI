"""Reproduce the measured prefill bitstream and verify the two routing edits."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from tags import HERE, ROOT, VARIANT, generate_into
import pipeline_route as wiring


def build_image(spec, reroute):
    from run import sha, build, select, verify_rtl
    name = spec['variant']
    assert name == VARIANT
    if not (ROOT/name).exists():
        generate_into(ROOT/name)
    else:
        with TemporaryDirectory(dir=ROOT) as temp:
            rtl = Path(temp)/'rtl'
            generate_into(rtl)
            for pattern in ('*.v', 'tang.cst', 'schedule.hex', 'build.py', 'pack_outregs.py'):
                for src in rtl.glob(pattern):
                    assert sha(src) == sha(ROOT/name/src.name), src.name
    initial = build(name, spec['seed'])
    assert initial == ROOT/spec['before']
    assert sha(initial/'tang-routed.json') == spec['original_sha256']
    final = ROOT/spec['after']

    def route(dst):
        wiring.kv_route.run(ROOT, base=initial.name, output=dst.name, seed=spec['seed'],
                            variant=name, hook=__file__)
        assert sha(dst/'tang-routed.json') == spec['final_sha256']

    if not final.exists():
        route(final)
    elif reroute:
        # kv_route expects a new output directory next to the initial placement.
        with TemporaryDirectory(dir=ROOT, prefix=final.name+'-replay-') as temp:
            replay = Path(temp)
            replay.rmdir()
            route(replay)
            assert sha(replay/'tang.fs') == sha(final/'tang.fs')
            print('PASS repeated route and packed bytes')
    verify_rtl(final, name)
    assert sha(initial/'tang.json') == sha(final/'tang.json')
    assert sha(final/'tang-routed.json') == spec['final_sha256']
    if spec['edits']:
        cmd = [ROOT/'deps/prev/oss-cad-suite/bin/nextpnr-himbaechel', '--device', 'GW2AR-LV18QN88C8/I7',
               '--vopt', 'family=GW2A-18C', '--run', Path(__file__).resolve()]
        subprocess.run(cmd, check=True, cwd=final)
    report = json.loads((HERE/'results.json').read_bytes())['image']
    info = select(final, name, report['bits']['dsp']['FDIV'], reference_seed=spec['seed'])
    assert info == report and sha(final/'tang.fs') == info['fpga']
    print('PASS', name, info['fpga'])


if not __debug__:
    raise RuntimeError('Assertions are required')
if 'ctx' in globals() or __name__ == '__main__':
    spec = json.loads((HERE/'placement.json').read_bytes())
    if 'ctx' not in globals():
        cli = argparse.ArgumentParser(description=__doc__)
        cli.add_argument('--reroute', action='store_true', help='repeat final routing even with a cached result')
        build_image(spec, cli.parse_args().reroute)
    elif len(ctx.cells):
        cwd = Path.cwd()
        assert cwd.parent == ROOT and (cwd.name == spec['after'] or cwd.name.startswith(spec['after']+'-replay-'))
        wiring.kv_route.reserve(ctx, STRENGTH_STRONG, base=spec['before'],
                                patches={k: wiring.modify(v) for k,v in spec['edits'].items()})
    else:
        wiring.check(ctx, ROOT/spec['before']/'tang-routed.json', ROOT/spec['after']/'tang-routed.json',
                     spec['edits'])
