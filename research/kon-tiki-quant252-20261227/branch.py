"""Rebuild the diagnostic pair offline. No JTAG, UART or attached board required."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from rebuild import ROOT, wiring
from verify_wires import terminals, routes

if not __debug__:
    raise RuntimeError('Assertions are required')

spec = json.loads((HERE/'placement.json').read_bytes())
control = json.loads((HERE/'isolate.json').read_bytes())
edits = {k:spec['edits'][k] for k in control['base_nets']}
root = ROOT/(spec['before']+'-close')
base = root/'tang-routed.json'
dst = ROOT.parent/HERE.name/'isolated'
edit = control['branch']
(name,) = edit.keys()
assert name == 'model.fp.exponential.resetn_LUT2_I0_I1_LUT4_F_I3[3]'


def change_one(ctx):
    before = routes(base)
    used = {w for k,tree in before.items() if k!=name for w in tree}
    tree = before[name]
    remove = set(edit[name]['remove'])
    assert remove <= set(tree.values())
    after = {k:v for k,v in tree.items() if v not in remove}
    for p in edit[name]['add']:
        w=ctx.getPipDstWire(p)
        assert ctx.checkPipAvail(p) and w not in after and w not in used
        after[w]=p
    assert terminals(ctx,tree)==terminals(ctx,after)
    def delay(w,t):
        v=0
        while t[w]:
            v+=ctx.getPipDelay(t[w]).maxDelay()
            w=ctx.getPipSrcWire(t[w])
        return v
    diff={w:[delay(w,tree),delay(w,after)]for w in terminals(ctx,tree)[1] if delay(w,tree)!=delay(w,after)}
    assert diff=={'X46Y15/D6':[2595,1705]}
    source=json.loads(base.read_bytes())
    attr=source['modules']['top']['netnames'][name]['attributes']
    assert set(attr['ROUTING'].split(';')[2::3])=={'6'}
    attr['ROUTING']=';'.join(f'{w};{p};6'for w,p in after.items())
    dst.mkdir(parents=True, exist_ok=True)
    target=dst/'design.json'
    target.write_text(json.dumps(source))
    assert routes(target)=={**before,name:after}
    print('One branch PASS',name,diff,hashlib.sha256(target.read_bytes()).hexdigest())
    assert hashlib.sha256(target.read_bytes()).hexdigest() == control['branch_design']


def build():
    from run import sha, select
    initial = ROOT/spec['before']
    assert sha(initial/'tang-routed.json') == spec['original_sha256'], 'Run rebuild.py first'
    if not root.exists():
        wiring.kv_route.run(ROOT, base=initial.name, output=root.name, seed=spec['seed'],
                            variant=spec['variant'], hook=str(Path(__file__).resolve()))
    assert sha(base) == control['original_route']
    original = select(root, spec['variant'], 28, reference_seed=spec['seed'])
    assert original['fpga'] == control['raw']
    tools = ROOT/'deps/prev/oss-cad-suite/bin'
    subprocess.run([tools/'nextpnr-himbaechel', '--device', 'GW2AR-LV18QN88C8/I7',
                    '--vopt','family=GW2A-18C','--run',Path(__file__).resolve()], check=True)
    subprocess.run([tools/'tabbypy3', ROOT/spec['variant']/'pack_outregs.py', '-d','GW2A-18C',
                    '-o',dst/'board.fs',dst/'design.json'], check=True)
    assert sha(dst/'board.fs') == control['isolated']
    print('PASS diagnostic pair', control['raw'], control['isolated'])


if 'ctx' in globals():
    if len(ctx.cells):
        assert Path.cwd() == root
        wiring.kv_route.reserve(ctx, STRENGTH_STRONG, base=spec['before'],
                                patches={k:wiring.modify(v) for k,v in edits.items()})
    else:
        wiring.check(ctx, ROOT/spec['before']/'tang-routed.json', base, edits)
        change_one(ctx)
elif __name__ == '__main__':
    build()
