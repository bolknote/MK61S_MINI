"""Reproduce the 108/63/252 MHz layout with longer input paths on the FP32 multiplier."""
import json
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
P = HERE.parent/'kon-tiki-attention-20261216'
sys.dont_write_bytecode = True
sys.path.insert(0,str(P))
import clock252_route as old
import kv_route
from verify_wires import routes, terminals

BASE = old.OUT
OUT = BASE+'-mantissa'
FPGA = '4a0dac96aaa5a05a708b5a5d5a76564fa4493d96fd1060e03696f8657192b14a'
PATCH = json.loads((HERE/'mantissa.json').read_bytes())
assert set(PATCH) == {f'model.attention.mul_registered_b[{i}]' for i in range(18,23)}


def replace(edit):
    def apply(roots, wires, pips):
        assert len(roots)==1 and set(edit['delay_ps']) <= set(wires)
        assert set(edit['remove']) <= set(pips)
        assert set(edit['add']).isdisjoint(pips)
        return [p for p in pips if p not in edit['remove']] + edit['add']
    return apply


def check(ctx,src,dst):
    before, after = routes(src),routes(dst)
    assert before.keys()==after.keys()
    # nextpnr owns the global clock and the constant trees. Their endpoints
    # must stay identical even if they get different taps in the new layout.
    supplies = {'$PACKER_GND','$PACKER_VCC'}
    changes = {k for k in before if before[k]!=after[k]}
    assert changes == PATCH.keys() | supplies | {'clk'}, changes
    counts = {}
    for name in sorted(changes):
        source, ends = terminals(ctx,before[name])
        driver, pins = terminals(ctx,after[name])
        assert ends==pins, name
        if name not in supplies:
            assert source==driver and len(source)==1, name
        counts[name] = len(ends)
    def delay(wires, target):
        total=0
        while wires[target]:
            pip=wires[target]
            total+=ctx.getPipDelay(pip).maxDelay()
            target=ctx.getPipSrcWire(pip)
        return total
    for name,p in PATCH.items():
        a,b = before[name],after[name]
        _,ends = terminals(ctx,a)
        assert set(b.values())-set(a.values())==set(p['add'])
        assert set(a.values())-set(b.values())==set(p['remove'])
        timing = {k:[delay(a,k),delay(b,k)] for k in ends if delay(a,k)!=delay(b,k)}
        assert timing==p['delay_ps'] and len(timing)==2
        assert all(y>x for x,y in timing.values())
        print(name,timing)
    print('Endpoints '+json.dumps(counts,sort_keys=True),flush=True)


if 'ctx' in globals():
    if len(ctx.cells):
        old.place(ctx,STRENGTH_STRONG,extra_routes={n:replace(p) for n,p in PATCH.items()})
    else:
        check(ctx,Path('..')/old.OUT/'tang-routed.json',Path('tang-routed.json'))
elif __name__ == '__main__':
    import clock_results
    root = Path(sys.argv[1]).resolve()
    kv_route.run(root,base=old.BASE,output=OUT,seed=old.SEED,variant=old.VARIANT,hook=__file__)
    print(clock_results.check_wires(root, sys.modules[__name__]))
    assert clock_results.sha(root/OUT/'tang.fs')==FPGA
