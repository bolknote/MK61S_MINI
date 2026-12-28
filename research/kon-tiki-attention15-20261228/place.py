"""Move a pair of matched clock-enable registers and verify the routed endpoints."""
import json
from pathlib import Path
import sys

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent/'kon-tiki-pipeline-20261227'))
from pipeline_route import ROOT, modify, routes, terminals

BYPASS = '_passthrough_lut$'


def moved(spec):
    (left, site), (right, dest) = spec['swap']
    result = {left: (site, dest), right: (dest, site)}
    for reg, pair in list(result.items()):
        result[reg+BYPASS] = tuple(x.replace('/DFF', '/LUT') for x in pair)
    return result


def apply(ctx, strength, spec):
    regs = [name for name, _ in spec['swap']]
    moves = moved(spec)
    unlocked = set()
    for reg in regs:
        ff = ctx.cells[reg]
        lut = ctx.cells[reg+BYPASS]
        assert ff.type == 'DFFE' and lut.type == 'LUT4'
        for common in ('CE', 'CLK'):
            assert ff.ports[common].net.name == ctx.cells[regs[0]].ports[common].net.name
        assert ff.ports['D'].net.name == lut.ports['F'].net.name
        assert lut.ports['I3'].net is not None
        unlocked.update(p.net.name for p in (lut.ports['I3'], lut.ports['F'], ff.ports['Q']))
    for name, (old, _) in moves.items():
        assert ctx.cells[name].bel == old, name
    sites = [old for old, _ in moves.values()]
    validity = [ctx.isBelLocationValid(site, False) for site in sites]
    for suffix in ('', BYPASS):
        for name in regs:
            ctx.unbindBel(moves[name+suffix][0])
        for name in regs:
            ctx.bindBel(moves[name+suffix][1], ctx.cells[name+suffix], strength)
    after = [ctx.isBelLocationValid(site, False) for site in sites]
    print('Swap legality by site', validity, after, flush=True)
    assert after == validity

    module = json.loads((ROOT/spec['before']/'tang-routed.json').read_bytes())['modules']['top']
    for name, cell in module['cells'].items():
        site = cell['attributes']['NEXTPNR_BEL']
        if name in moves:
            assert site == moves[name][0]
            site = moves[name][1]
        assert ctx.cells[name].bel == site, name

    # Only the data pins have moved. The physical clock and enable sinks
    # are identical, so retain the entire CE fanout, including its critical path.
    edits, nets = spec['edits'], module['netnames']
    assert unlocked.isdisjoint(edits)
    locked = 0
    for name in [*edits, *(k for k in nets if k not in edits)]:
        if name in unlocked:
            continue
        parts = nets[name]['attributes'].get('ROUTING', '').split(';')
        if len(parts) < 3 or set(parts[2::3]) != {'1'}:
            assert name not in edits
            continue
        net = ctx.getNetByAlias(name)
        roots = [w for w,p in zip(parts[::3],parts[1::3]) if not p]
        if net is None or len(roots) != 1 or not ctx.checkWireAvail(roots[0]):
            assert name not in edits
            continue
        pips = [p for p in parts[1::3] if p]
        if name in edits:
            pips = modify(edits[name])(roots, parts[::3], pips)
        if any(not ctx.checkPipAvail(p) or not ctx.checkWireAvail(ctx.getPipDstWire(p)) for p in pips):
            assert name not in edits, name
            continue
        ctx.bindWire(roots[0], net, strength)
        seen = set(roots)
        while pips:
            pending = []
            for p in pips:
                if ctx.getPipSrcWire(p) in seen:
                    ctx.bindPip(p, net, strength)
                    seen.add(ctx.getPipDstWire(p))
                else:
                    pending.append(p)
            assert len(pending) < len(pips), name
            pips = pending
        ctx.lockNetRouting(name)
        locked += 1
    print('Locked', locked, 'nets', flush=True)


def check(ctx, spec):
    original, final = (ROOT/spec[k]/'tang-routed.json' for k in ('before','after'))
    moves = moved(spec)
    pins = {}
    for name, (old, new) in moves.items():
        for port in (('I3','F') if name.endswith(BYPASS) else ('D','Q')):
            pins[ctx.getBelPinWire(old, port)] = ctx.getBelPinWire(new, port)
    assert len(pins) == 8 and set(pins.values()) == pins.keys()

    def cells(path):
        m = json.loads(path.read_bytes())['modules']['top']
        return {k: (v['type'], v['parameters'], v['connections'], v['attributes']['NEXTPNR_BEL'])
                for k, v in m['cells'].items()}

    expected = cells(original)
    for name, (old, new) in moves.items():
        typ, params, ports, site = expected[name]
        assert site == old
        expected[name] = (typ, params, ports, new)
    assert cells(final) == expected

    # Check the physical pairs on both tiles as well as logical connectivity.
    # The adjacent register shares clock and enable with the swapped register.
    by_site = {v[-1]: v[:3] for v in expected.values()}
    shared = set()
    for _, site in spec['swap']:
        tile, slot = site.split('/')
        assert slot == 'DFF4'
        for i in (4, 5):
            typ, _, pins_ff = by_site[f'{tile}/DFF{i}']
            lut, params, pins_lut = by_site[f'{tile}/LUT{i}']
            assert typ == 'DFFE' and set(pins_ff) == {'D', 'Q', 'CE', 'CLK'}
            assert lut == 'LUT4' and int(params['INIT'], 2) == 0xff00
            assert set(pins_lut) == {'I3', 'F'} and pins_lut['F'] == pins_ff['D']
            shared.add((tuple(pins_ff['CLK']), tuple(pins_ff['CE'])))
    assert len(shared) == 1
    a, b = routes(original), routes(final)
    assert a.keys() == b.keys()
    changes = {n for n in a if a[n] != b[n]}
    assert spec['edits'].keys() <= changes
    def delay(tree, w):
        total = 0
        while tree[w]:
            total += ctx.getPipDelay(tree[w]).maxDelay()
            w = ctx.getPipSrcWire(tree[w])
        return total

    for n in sorted(changes):
        old_root, old_ends = terminals(ctx, a[n])
        new_root, new_ends = terminals(ctx, b[n])
        assert new_ends == {pins.get(w,w) for w in old_ends}, n
        if n not in ('$PACKER_GND', '$PACKER_VCC'):
            assert new_root == {pins.get(w,w) for w in old_root} and len(new_root) == 1, n
        if n in spec['edits']:
            edit = spec['edits'][n]
            assert set(edit['remove']) <= set(a[n].values())
            assert set(b[n].values()) == (set(a[n].values())-set(edit['remove'])) | set(edit['add'])
            for sink, ps in edit['delay_ps'].items():
                assert [delay(t[n],sink) for t in (a,b)] == ps
    print('PASS pins, parameters and locations, nets changed',len(changes))
