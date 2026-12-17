"""Re-route bit 7 from BRAM to the DSP staging register, with the original clocks."""
from pathlib import Path
import json

BASE = 'route-map-kv-ahead-c16-9'
OUT = BASE + '-wire'
NET = 'separate_dsp.dot.command[7]'
# Same endpoints. Go south from X7 and approach D2 via N222 instead of X03.
PATH = ('X8Y9/W130/F1', 'X7Y9/S830/W131', 'X7Y17/S800/S838', 'X7Y25/S810/S808',
        'X7Y33/S810/S818', 'X7Y41/E810/S818', 'X15Y41/N220/E818', 'X15Y39/D2/N222')


def replace_command(roots, wires, pips):
    assert roots == ['X8Y9/F1']
    assert 'X15Y39/D2' in wires
    return list(PATH)


def reserve(ctx, strength, *, base=BASE, target=NET, replace=replace_command, patches=None,
            moved=None):
    module = json.loads((Path('..') / base / 'tang-routed.json').read_text())['modules']['top']
    # A matched register swap changes only the incident data wires. Clocks
    # remain on the same physical pins and are still owned by the architecture.
    moved = moved or {}
    assert moved.keys() <= module['cells'].keys()
    reroute = set()
    for cell, desc in module['cells'].items():
        site = desc['attributes']['NEXTPNR_BEL']
        if cell in moved:
            old, new = moved[cell]
            assert site == old
            site = new
            reroute.update(port.net.name for pin, port in ctx.cells[cell].ports
                           if pin != 'CLK' and port.net is not None)
        assert ctx.cells[cell].bel == site, cell
    nets = module['netnames']
    reserved = 0
    if patches is None:
        patches = {target:replace}
    assert not reroute.intersection(patches)
    for name in [*patches, *(n for n in nets if n not in patches)]:
        if name in reroute:
            continue
        parts = nets[name]['attributes'].get('ROUTING', '').split(';')
        # Reserve only normal, fully routed trees. The architecture owns the clocks.
        if len(parts) < 3 or set(parts[2::3]) != {'1'}:
            assert name not in patches
            continue
        net = ctx.getNetByAlias(name)
        roots = [wire for wire, pip in zip(parts[::3], parts[1::3]) if not pip]
        if net is None or len(roots) != 1 or not ctx.checkWireAvail(roots[0]):
            assert name not in patches
            continue
        pips = [pip for pip in parts[1::3] if pip]
        if name in patches:
            pips = patches[name](roots, parts[::3], pips)
        if any(not ctx.checkPipAvail(p) or not ctx.checkWireAvail(ctx.getPipDstWire(p)) for p in pips):
            assert name not in patches
            continue
        ctx.bindWire(roots[0], net, strength)
        seen = set(roots)
        while pips:
            pending = []
            for pip in pips:
                if ctx.getPipSrcWire(pip) in seen:
                    ctx.bindPip(pip, net, strength)
                    seen.add(ctx.getPipDstWire(pip))
                else:
                    pending.append(pip)
            assert len(pending) < len(pips), name
            pips = pending
        ctx.lockNetRouting(name)
        reserved += 1
    print('KV incremental routing, locked nets:', reserved, flush=True)


def run(root, *, base=BASE, output=OUT, seed=9, variant='kv-ahead', hook=__file__):
    import shutil
    import subprocess
    from build_host import sha
    source, out = root/base, root/output
    tools = root/'deps/prev/oss-cad-suite/bin'
    out.mkdir()
    for f in ('tang.json', 'tang.cst', 'clocks.py', 'pll_sites.py', 'exp2.hex',
              'schedule.hex', 'map.abc', 'synth.log'):
        shutil.copyfile(source/f, out/f)
    shutil.copytree(source/'rtl', out/'rtl')
    cmd = [tools/'nextpnr-himbaechel', '--json', 'tang.json', '--write', 'tang-routed.json',
           '--device', 'GW2AR-LV18QN88C8/I7', '--vopt', 'family=GW2A-18C', '--vopt', 'cst=tang.cst',
           '--freq', '108', '--report', 'timing.json', '--detailed-timing-report', '--threads', '2',
           '--placer-heap-cell-placement-timeout', '24000', '--placer-heap-beta', '0.90',
           '--placer-heap-timingweight', '32', '--seed', str(seed), '--pre-pack', 'clocks.py',
           '--pre-place', 'pll_sites.py', '--pre-route', Path(hook).resolve()]
    with (out/'route.log').open('w') as stream:
        subprocess.run(cmd, cwd=out, stdout=stream, stderr=subprocess.STDOUT, check=True)
    timing = json.loads((out/'timing.json').read_text())['fmax']
    assert all(c['achieved'] >= c['constraint'] for c in timing.values())
    assert sha(source/'tang.json') == sha(out/'tang.json')
    with (out/'pack.log').open('w') as stream:
        subprocess.run([tools/'tabbypy3', root/variant/'pack_outregs.py', '-d', 'GW2A-18C',
                        '-o', 'tang.fs', 'tang-routed.json'], cwd=out, stdout=stream,
                       stderr=subprocess.STDOUT, check=True)
    print(sha(out/'tang.fs'))


if 'ctx' in globals():
    reserve(ctx, STRENGTH_STRONG)
elif __name__ == '__main__':
    import sys
    run(Path(sys.argv[1]).resolve())
