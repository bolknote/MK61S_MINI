"""Re-route the transport status path at 108/60/240 MHz, keeping all register sites."""
import json
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
if 'ctx' in globals():
    sys.dont_write_bytecode = True
    sys.path.insert(0,str(HERE))
import kv_route

SEED = 9
VARIANT = 'kv-flow-block-early-240'
BASE = f'route-map-{VARIANT}-c16-{SEED}'
OUT = BASE + '-status'


def close(root):
    kv_route.run(root, base=BASE, output=OUT, seed=SEED, variant=VARIANT, hook=__file__)


def reroute(change):
    def edit(roots, wires, pips):
        assert roots == [change['src']] and change['dst'] in wires
        assert set(change['remove']) <= set(pips)
        return [p for p in pips if p not in change['remove']] + change['add']
    return edit


def check(ctx,changes):
    """Run in the final output directory with --run and the same chip database."""
    from verify_wires import routes, terminals
    before = routes(Path('..')/BASE/'tang-routed.json')
    after = routes(Path('tang-routed.json'))
    assert before.keys()==after.keys()
    for edit in changes:
        name = edit['name']
        a,b = set(before[name].values()),set(after[name].values())
        assert a-b==set(edit['remove']) and b-a==set(edit['add']),name
    changed = {}
    for n in sorted(before):
        if before[n]==after[n]:
            continue
        drivers,sinks = terminals(ctx,before[n])
        new_drivers,new_sinks = terminals(ctx,after[n])
        assert sinks==new_sinks,n
        if n not in ('$PACKER_GND','$PACKER_VCC'):
            assert drivers==new_drivers and len(drivers)==1,n
        changed[n]=len(sinks)
    print('Endpoints '+json.dumps(changed,sort_keys=True),flush=True)


if 'ctx' in globals():
    changes = json.loads((HERE/'clock_wires.json').read_text())
    if len(ctx.cells):
        kv_route.reserve(ctx, STRENGTH_STRONG, base=BASE,
                         patches={c['name']:reroute(c) for c in changes})
    else:
        check(ctx,changes)
elif __name__ == '__main__':
    close(Path(sys.argv[1]).resolve())
