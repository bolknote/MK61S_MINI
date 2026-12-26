"""Independently regenerate the five physical detours from the failing GW2A layout."""
import heapq
import json
from pathlib import Path
import re
import sys

HERE=Path(__file__).resolve().parent
sys.path.insert(0,str(HERE))
sys.dont_write_bytecode=True
from close import BASE, PATCH
from verify_wires import terminals

def edge(wires, target):
    path=[]
    while wires[target]:
        pip=wires[target]
        path.append(pip)
        target=ctx.getPipSrcWire(pip)
    return path

def cost(pip):
    return ctx.getPipDelay(pip).maxDelay()

def delay(wires, target):
    return sum(map(cost,edge(wires,target)))

def path_to(used, kept, target, floor):
    # Grow a tree backwards from an unconnected DSP input. Rejoin a pre-existing
    # trunk, avoiding all foreign wire ownership and all compute or clock tiles.
    queue=[(0,target)]
    dist={target:0}
    steps={}
    def backtrack(w):
        result=[]
        while w!=target:
            pip=steps[w]
            result.append(pip)
            w=ctx.getPipDstWire(pip)
        return result
    while queue:
        length,w=heapq.heappop(queue)
        if dist[w]!=length:continue
        if w in kept:
            if floor<=length<=floor+800:return backtrack(w)
            continue
        if length>floor+800:break
        for pip in ctx.getPipsUphill(w):
            src=ctx.getPipSrcWire(pip)
            total=length+cost(pip)
            if src in kept:
                if not re.fullmatch(r'X\d+Y\d+/[NEWSXQ]\w*',src):continue
                total+=delay(kept,src)
                if total<floor:continue
            elif src in used or not re.fullmatch(r'X\d+Y\d+/[NEWSX]\d+',src):continue
            if total>=dist.get(src,10**6):continue
            dist[src]=total
            steps[src]=pip
            heapq.heappush(queue,(total,src))
    raise RuntimeError(target)

def main(source, floor):
    m=json.loads((source/'tang-routed.json').read_bytes())
    nets=m['modules']['top']['netnames']
    used=set()
    for x in nets.values():
        used.update(x['attributes'].get('ROUTING','').split(';')[::3])
    diag={}
    for net in sorted(PATCH):
        attr=nets[net]['attributes']
        parts=attr['ROUTING'].split(';')
        assert len(set(parts[2::3]))==1
        before=dict(zip(parts[::3],parts[1::3]))
        roots,sinks=terminals(ctx,before)
        assert len(roots)==1
        target=sorted(x for x in sinks if x.startswith('X25Y18/'))
        assert len(target)==2
        keep=set(roots)
        for end in sinks-set(target):
            keep.update(ctx.getPipDstWire(p) for p in edge(before,end))
        wires={k:v for k,v in before.items() if k in keep}
        used.difference_update(set(before)-keep)
        used.update(sinks)
        for end in target:
            for p in path_to(used,wires,end,floor):
                w=ctx.getPipDstWire(p)
                assert w not in wires and (w==end or w not in used)
                used.add(w)
                wires[w]=p
        assert terminals(ctx,wires)==(roots,sinks)
        changes={w:[delay(before,w),delay(wires,w)] for w in target}
        print(net,changes,flush=True)
        diag[net]=dict(delay_ps=changes,remove=sorted(set(before.values())-set(wires.values())),
                       add=sorted(set(wires.values())-set(before.values())))
    assert diag == PATCH
    print('Route search PASS',flush=True)

if 'ctx' in globals():
    # Empirical lower bound on summed PIP estimates, not a min-delay model.
    main(Path('..') / BASE, 1650)
