"""Reproduce the measured attention11 bitstream and verify any routed edits."""
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from engine import HERE, ROOT, generate, generate_into
import pipeline_route as wiring


def build_image(spec):
    from run import sha, build, select, verify_rtl
    name = spec['variant']
    if not (ROOT/name).exists():
        generate(name)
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
    if not final.exists():
        try:
            wiring.kv_route.run(ROOT, base=initial.name, output=final.name, seed=spec['seed'],
                                variant=name, hook=str(Path(__file__).resolve()))
        except subprocess.CalledProcessError:
            # The fast clock is selected from the actual path limits.
            if not (final/'timing.json').exists():
                raise
    verify_rtl(final, name)
    assert sha(initial/'tang.json') == sha(final/'tang.json')
    assert sha(final/'tang-routed.json') == spec['final_sha256']
    if spec['edits']:
        cmd = [ROOT/'deps/prev/oss-cad-suite/bin/nextpnr-himbaechel', '--device', 'GW2AR-LV18QN88C8/I7',
               '--vopt', 'family=GW2A-18C', '--run', Path(__file__).resolve()]
        subprocess.run(cmd, check=True, cwd=final)
    for folder, feedback in ((HERE/'dsp225', 25), (HERE, 28)):
        info = select(final, name, feedback, reference_seed=spec['seed'])
        assert info == json.loads((folder/'results.json').read_bytes())['image']
        print('PASS', feedback*9, 'MHz', info['fpga'])


if not __debug__:
    raise RuntimeError('Assertions are required')
if 'ctx' in globals() or __name__ == '__main__':
    spec = json.loads((HERE/'placement.json').read_bytes())
    if 'ctx' not in globals():
        build_image(spec)
    elif len(ctx.cells):
        assert Path.cwd() == ROOT/spec['after']
        wiring.kv_route.reserve(ctx, STRENGTH_STRONG, base=spec['before'],
                                patches={k: wiring.modify(v) for k,v in spec['edits'].items()})
    else:
        wiring.check(ctx, ROOT/spec['before']/'tang-routed.json', ROOT/spec['after']/'tang-routed.json',
                     spec['edits'])
