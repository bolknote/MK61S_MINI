"""Reproduce the measured image, including pin checks for post-route edits."""
from pathlib import Path
import json
import sys
import subprocess
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent/'kon-tiki-pipeline-20261227'))
import pipeline_route as wiring

ROOT = wiring.ROOT


def route(spec, original):
    final = ROOT/spec['after']
    if not final.exists():
        try:
            wiring.kv_route.run(ROOT, base=original.name, output=final.name, seed=spec['seed'],
                                variant=spec['variant'], hook=str(Path(__file__).resolve()))
        except subprocess.CalledProcessError:
            if not (final/'timing.json').exists():
                raise
    if spec['edits']:
        cmd = [ROOT/'deps/prev/oss-cad-suite/bin/nextpnr-himbaechel', '--device', 'GW2AR-LV18QN88C8/I7',
               '--vopt', 'family=GW2A-18C', '--run', Path(__file__).resolve()]
        subprocess.run(cmd, check=True, cwd=final)
    return final


def main(spec, folder):
    from attention_build import generate, generate_into
    from run import sha, build, select, verify_rtl
    name = spec['variant']
    if not (ROOT/name).exists():
        generate(name, spec['mode'])
    else:
        with TemporaryDirectory(dir=ROOT) as temp:
            rtl = Path(temp)/'rtl'
            generate_into(rtl, spec['mode'])
            for pattern in ('*.v', 'tang.cst', 'schedule.hex', 'build.py', 'pack_outregs.py'):
                for src in rtl.glob(pattern):
                    assert sha(src) == sha(ROOT/name/src.name), src.name
    initial = build(name, spec['seed'])
    assert initial == ROOT/spec['before']
    assert sha(initial/'tang-routed.json') == spec['original_sha256']
    final = route(spec, initial)
    verify_rtl(final, name)
    assert sha(initial/'tang.json') == sha(final/'tang.json')
    assert sha(final/'tang-routed.json') == spec['final_sha256']
    expected = json.loads((folder/'results.json').read_bytes())['image']
    info = select(final, name, expected['bits']['dsp']['FDIV'])
    assert info == expected


if not __debug__:
    raise RuntimeError('Assertions are required')
if 'ctx' in globals():
    specs = [json.loads(p.read_bytes()) for p in HERE.rglob('placement.json')]
    spec, = [s for s in specs if Path.cwd() == ROOT/s['after']]
    if len(ctx.cells):
        wiring.kv_route.reserve(ctx, STRENGTH_STRONG, base=spec['before'],
                                patches={k: wiring.modify(v) for k, v in spec['edits'].items()})
    else:
        wiring.check(ctx, ROOT/spec['before']/'tang-routed.json', ROOT/spec['after']/'tang-routed.json',
                     spec['edits'])
elif __name__ == '__main__':
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--directory', type=Path, default=HERE)
    folder = parser.parse_args().directory
    description = folder/'placement.json'
    if not description.is_file():
        # A second PLL setting has its own image but shares the same route.
        description = folder.parent/'placement.json'
    spec = json.loads(description.read_bytes())
    main(spec, folder)
