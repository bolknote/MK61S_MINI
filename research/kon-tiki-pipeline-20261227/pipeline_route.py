"""Apply the saved GW2A wiring edits and check pin connectivity with the chip database."""
from pathlib import Path
import json
import subprocess
import sys

HERE = Path(__file__).resolve().parent
OLD = HERE.parent/'kon-tiki-attention-20261216'
ROOT = HERE.parents[1]/'.build'/OLD.name
sys.dont_write_bytecode = True
sys.path.insert(0, str(OLD))
import kv_route
from verify_wires import routes, terminals


def modify(edit):
    def patch(roots, wires, pips):
        assert len(roots) == 1 and set(edit['delay_ps']) <= set(wires)
        assert set(edit['remove']) <= set(pips) and set(edit['add']).isdisjoint(pips)
        return [p for p in pips if p not in edit['remove']] + edit['add']
    return patch


def check(ctx, src, dst, edits):
    def cells(path):
        m = json.loads(path.read_bytes())['modules']['top']['cells']
        return {k: (v['type'], v['parameters'], v['attributes']['NEXTPNR_BEL'])
                for k, v in m.items()}

    def delay(tree, node):
        ps = 0
        while tree[node]:
            pip = tree[node]
            ps += ctx.getPipDelay(pip).maxDelay()
            node = ctx.getPipSrcWire(pip)
        return ps

    assert cells(src) == cells(dst)
    before, after = routes(src), routes(dst)
    assert before.keys() == after.keys()
    changes = {k for k in before if before[k] != after[k]}
    assert edits.keys() <= changes
    for name in sorted(changes):
        old_root, old_pins = terminals(ctx, before[name])
        new_root, new_pins = terminals(ctx, after[name])
        assert old_pins == new_pins, name
        if name not in ('$PACKER_GND', '$PACKER_VCC'):
            assert old_root == new_root and len(old_root) == 1, name
        if name in edits:
            change = edits[name]
            old = set(before[name].values())
            assert set(change['remove']) <= old
            assert set(after[name].values()) == (old-set(change['remove'])) | set(change['add'])
            for sink, expected in change['delay_ps'].items():
                assert [delay(tree[name], sink) for tree in (before, after)] == expected
    print('PASS pin connectivity, edited nets', len(edits), 'total changed', len(changes))


def rebuild(spec, build, sha, verify_rtl):
    original = build(spec['variant'], spec['seed'])
    assert original == ROOT/spec['before']
    assert sha(original/'tang-routed.json') == spec['original_sha256']
    final = ROOT/spec['after']
    if not final.exists():
        try:
            kv_route.run(ROOT, base=original.name, output=final.name, seed=spec['seed'],
                         variant=spec['variant'], hook=__file__)
        except subprocess.CalledProcessError:
            if not (final/'timing.json').exists():
                raise
    verify_rtl(final, spec['variant'])
    assert sha(original/'tang.json') == sha(final/'tang.json')
    assert sha(final/'tang-routed.json') == spec['final_sha256']
    cmd = [ROOT/'deps/prev/oss-cad-suite/bin/nextpnr-himbaechel', '--device', 'GW2AR-LV18QN88C8/I7',
           '--vopt', 'family=GW2A-18C', '--run', Path(__file__).resolve()]
    subprocess.run(cmd, check=True, cwd=final)
    return final


if 'ctx' in globals():
    # Both pre-route and verification run in the target route directory.
    specs = [json.loads((folder/'placement.json').read_bytes()) for folder in (HERE, HERE/'lean')]
    spec, = [item for item in specs if ROOT/item['after'] == Path.cwd()]
    if len(ctx.cells):
        kv_route.reserve(ctx, STRENGTH_STRONG, base=spec['before'],
                         patches={k: modify(v) for k, v in spec['edits'].items()})
    else:
        check(ctx, ROOT/spec['before']/'tang-routed.json', ROOT/spec['after']/'tang-routed.json',
              spec['edits'])
