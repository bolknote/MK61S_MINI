"""Reproduce the measured prefill bitstream and verify any routed edits."""
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent/'kon-tiki-quant-prefill-20261227'))
from generate import ROOT, generate, generate_into
import pipeline_route as wiring


def check_branches(ctx, root, spec):
    # The normal critical-path listing for this device omits MULT36X36
    # input paths. Check the actual selection and fanout wires separately.
    prefix = 'model.fp.exponential.'
    branch = prefix+'resetn_LUT2_I0_I1_LUT4_F_I3[3]'
    pins = ['X20Y18/B1','X23Y18/B4','X38Y18/B1','X41Y18/B4']
    tree = wiring.routes(root/spec['after']/'tang-routed.json')
    def length(net, w):
        route = tree[net]
        total = 0
        while route[w]:
            pip = route[w]
            total += ctx.getPipDelay(pip).maxDelay()
            w = ctx.getPipSrcWire(pip)
        return total

    control = length(branch, 'X46Y15/D6')
    outputs = [length(prefix+'ll.multiply_A_9', pin) for pin in pins]
    assert control <= 1600
    assert max(outputs) < 2000
    print('PASS A[9] select and DSP fanout (ps)', control, outputs)


def build_image(spec):
    from run import sha, build, select, verify_rtl
    name = spec['variant']
    if not (ROOT/name).exists():
        generate(name, spec['compact'])
    else:
        with TemporaryDirectory(dir=ROOT) as temp:
            rtl = Path(temp)/'rtl'
            generate_into(rtl, spec['compact'])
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
    report = json.loads((HERE/'results.json').read_bytes())['image']
    info = select(final, name, report['bits']['dsp']['FDIV'], reference_seed=spec['seed'])
    assert info == report
    print('PASS', name, info['fpga'])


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
        check_branches(ctx, ROOT, spec)
