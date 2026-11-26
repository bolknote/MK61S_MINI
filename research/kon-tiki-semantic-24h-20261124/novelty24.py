"""Exclude previously supervised quantity expressions from the structural holdout."""
from functools import lru_cache
from settings24 import *
from design24 import HELD, shape, minimized
from model_pack import vocabulary

@lru_cache(maxsize=30000)
def canonical(wire):
    # The physical holdout contains four binary operations and absolute value.
    it=iter(wire)
    def node():
        b=next(it)
        if b<15:return REGS[b]
        if b==32+14:return ['abs',node()]
        if 64<=b<68:return [('+','-','*','/')[b-64],node(),node()]
        raise ValueError()
    try:t=node()
    except (StopIteration,ValueError):return None
    if next(it,None) is not None:return None
    return minimized([t])
def inventory():
    f=HERE/'quantity-isolation.json'
    if f.is_file():return read(f)
    reserved={shape(l,r,q) for laws in HELD.values() for l,r,a,b in laws for q in (a,b)}
    seen=set();pieces=vocabulary()
    def ingest(seq):
        if seq[-1]!=30:return
        try:wire=bytes.fromhex(b''.join(pieces[i] for i in seq[:-1]).decode())
        except (ValueError,UnicodeError):return
        # Rename registers before caching. Stored destination does not participate.
        mapping={};norm=[]
        for b in wire[1:]:
            if b<15:b=mapping.setdefault(b,len(mapping))
            norm.append(b)
        if 1<=len(mapping)<=4:
            k=canonical(bytes(norm))
            if k in reserved:seen.add(k)
    sources=[]
    for rep in (1,2):
        sub=STEP/'course'/f's{rep}'
        for n in ('fresh','replay'):
            p=sub/(n+'.jsonl.gz');assert sha(p)==read(sub/(n+'.json'))['file']
            sources.append(sha(p))
            for q in jsonlines(p):ingest(q['target'])
    nest=SUITE/'kon-tiki-nested-12h-20261118';p=nest/'train-units.jsonl'
    assert sha(p)==read(nest/'train-config.json')['units'];sources.append(sha(p))
    for u in jsonlines(p):
        if u['group']=='ordinary':
            for r in u['primary']:ingest(r[0]['target'])
    for p in [SUITE/'translator-grounding-38632/course-80000.jsonl',SUITE/'kon-tiki-archive-recovery-24h-20261120/course.jsonl']:
        sources.append(sha(p))
        for v in jsonlines(p):
            for q in v.get('primary',[v]):ingest(q['target'])
    eligible={s:sum(shape(l,r,a) not in seen and shape(l,r,b) not in seen for l,r,a,b in laws) for s,laws in HELD.items()}
    assert min(eligible.values())>0,eligible
    result=dict(excluded=sorted(seen),complete_novel_pairs=eligible,sources=sources)
    freeze(f,result);return result
if __name__=='__main__':
    d=inventory();print('previously seen structures',len(d['excluded']),'eligible pairs',d['complete_novel_pairs'])

