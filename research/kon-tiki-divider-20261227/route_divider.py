"""Reproduce the exact route of the measured divider prefetch bitstream."""
import argparse
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent/'kon-tiki-attention-pair-20261227'))
from attention_build import ROOT, generate, generate_into
import pipeline_route as wiring


def load():
    return json.loads((HERE/'placement.json').read_bytes())


def recipe(spec, control):
    edits = dict(spec['edits'])
    if control:
        del edits[spec['repair']]
        return ROOT/spec['control'], edits, spec['control_sha256']
    return ROOT/spec['after'], edits, spec['final_sha256']


def route(spec, control):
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
    final, _, digest = recipe(spec, control)
    if not final.exists():
        try:
            wiring.kv_route.run(ROOT, base=initial.name, output=final.name, seed=spec['seed'],
                                variant=name, hook=str(Path(__file__).resolve()))
        except subprocess.CalledProcessError:
            # Placement targets 252 MHz before the final clock selection.
            if not (final/'timing.json').exists():
                raise
    verify_rtl(final, name)
    assert sha(initial/'tang.json') == sha(final/'tang.json')
    assert sha(final/'tang-routed.json') == digest
    cmd = [ROOT/'deps/prev/oss-cad-suite/bin/nextpnr-himbaechel', '--device', 'GW2AR-LV18QN88C8/I7',
           '--vopt', 'family=GW2A-18C', '--run', Path(__file__).resolve()]
    subprocess.run(cmd, check=True, cwd=final)
    info = select(final, name, 25)
    if control:
        import lzma
        probes = json.loads(lzma.decompress((HERE/'diagnosis.json.xz').read_bytes()))
        assert info['fpga'] == probes['before']['fpga']
    else:
        assert info == json.loads((HERE/'results.json').read_bytes())['image']


if not __debug__:
    raise RuntimeError('Assertions are required')
if 'ctx' in globals():
    spec = load()
    folder, edits, _ = recipe(spec, Path.cwd().name == spec['control'])
    assert Path.cwd() == folder
    if len(ctx.cells):
        wiring.kv_route.reserve(ctx, STRENGTH_STRONG, base=spec['before'],
                                patches={k: wiring.modify(v) for k, v in edits.items()})
    else:
        wiring.check(ctx, ROOT/spec['before']/'tang-routed.json', folder/'tang-routed.json', edits)
        original = ROOT/spec['control']/'tang-routed.json'
        if folder.name == spec['after'] and original.exists():
            # nextpnr regenerates the constant trees when locking the routes.
            fixed = folder/'tang-routed.json'
            net = spec['repair']
            wiring.check(ctx, original, fixed, {net: edits[net]})
            old, new = wiring.routes(original), wiring.routes(fixed)
            changes = {name for name in old if old[name] != new[name]}
            assert changes - {'$PACKER_GND', '$PACKER_VCC'} == {net}, changes
            print('PASS only one signal changed from control', net)
elif __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--control', action='store_true', help='Reproduce the rejected pre-repair image')
    route(load(), parser.parse_args().control)
