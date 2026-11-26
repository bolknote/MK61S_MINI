"""Mine only training examples with native witnesses. The sealed panels never enter this process."""
from collections import Counter,defaultdict
from concurrent.futures import ProcessPoolExecutor
from functools import lru_cache
import itertools,multiprocessing as mp,os,time
from common import *
from wire import Codec,VOC,spec_bytes
from planning_step_check import step_wording
from runtime import audit,bank_arrays,library,predict
from semantics import inputs,make_bank,registers,target

def weights(rep):return PRIOR/'models'/f's{rep}-pairs-192000.mka'
def init(rep):
    global CODEC,ROM,REPLICA,WITNESS_IMPL
    REPLICA=rep
    WITNESS_IMPL=digest(enc([sha(weights(rep)),sha(WORK/'codec.so'),sha(WORK/'wire.py'),sha(WORK/'mine.py'),
        sha(PRIOR/'native.so'),sha(PRIOR/'planning_step_check.py'),sha(PRIOR/'semantics.py')]))
    CODEC=Codec(weights(rep));ROM=library(weights(rep))
@lru_cache(maxsize=256)
def trace(text,angle):
    return CODEC.trace(text,angle)
def parity(rep):
    receipt_file=WORK/f'codec-parity-s{rep}.json'
    if receipt_file.exists():
        v=read(receipt_file)
        assert v['weights']==sha(weights(rep)) and v['native']==sha(PRIOR/'native.so') and v['codec']==sha(WORK/'codec.so')
        return
    init(rep);scores=Counter();ids=[]
    archive=SUITE/'translator-grounding-38632/course-80000.jsonl'
    for row in jsonlines(archive):
        if scores[row['angle']]>=4:continue
        p,pool=CODEC.prompt(row['task'],row['angle'])
        assert p==row['input'] and pool==row['pool'],('input tokens',row['id'],p[:12],row['input'][:12],len(p),len(row['input']))
        tokens=CODEC.encode(row['reference_body'])
        assert tokens==row['target'],('gold tokens',row['id'],tokens,row['target'])
        code,_=CODEC.compile(tokens);assert code==row['reference_code']
        seq,raw=CODEC.trace(row['task'],row['angle'])
        native=predict(ROM,row)
        assert native['code']==raw,(row['id'],native['code'],raw)
        if seq:
            repcode,_=CODEC.compile(seq);assert repcode==raw and seq[-1]==30
        ids.append(row['id']);scores[row['angle']]+=1
        if len(ids)==12:break
    assert len(ids)==12
    freeze(WORK/f'codec-parity-s{rep}.json',dict(weights=sha(weights(rep)),native=sha(PRIOR/'native.so'),codec=sha(WORK/'codec.so'),ids=ids,angles=dict(scores)))
def bank_for(row):
    rr=registers(row['spec']);q=dict(tree=row['spec'],store=row['store'],angle=row['angle'])
    types={r:'real' if row['cohort']=='chain' else 'positive' for r in rr}
    xs,_=inputs(sorted(rr),types,[],q['angle'],'replay-'+row['id'],[q['tree']])
    return bank_arrays(xs,[target(q,x) for x in xs])
def replay_row(row):
    try:bank=bank_for(row)
    except (ArithmeticError,ValueError,TypeError,KeyError):return None
    if audit(ROM,row['angle'],row['reference_code'],bank)['passed']!=64:return None
    tokens,code=trace(row['task'],row['angle'])
    if not tokens or audit(ROM,row['angle'],code,bank)['passed']!=64:return None
    p,_=CODEC.prompt(row['task'],row['angle'])
    assert p==row['input'] and CODEC.compile(tokens)[0]==code
    return dict(id='old-'+row['id'],input=p,target=tokens,cohort=row['cohort'],native_code=code,checks=64)
def replay(rep,workers):
    folder=WORK/'course'/f's{rep}';mark=folder/'replay.json'
    if mark.exists():return
    paths_=[tuple(p) for ts in read(WORK/'design.json')['policy']['held'].values() for p in ts]
    source=SUITE/'translator-grounding-38632/course-80000.jsonl'
    # A bounded per-group reservoir samples the complete past training archive with equal inclusion probability.
    needed={'chain':512,'applied':160,'paired':128,'simple':96}
    streams={k:[] for k in needed};counts=Counter();r=rng('replay-pool',rep)
    for row in jsonlines(source):
        k=row['cohort']
        if k not in needed or paths(row['spec']).intersection(paths_):continue
        n=counts[k];counts[k]+=1;cap=needed[k]*9
        idx=n if n<cap else r.randrange(n+1)
        if idx<cap:
            small={x:row[x] for x in ('id','input','spec','angle','cohort','task','reference_code','store')}
            if n<cap:streams[k].append(small)
            else:streams[k][idx]=small
    selected=[]
    with ProcessPoolExecutor(workers,mp_context=mp.get_context('fork'),initializer=init,initargs=(rep,)) as pool:
        for k,goal in needed.items():
            part=folder/f'replay-{k}.jsonl.gz'
            if part.exists():out=list(jsonlines(part))
            else:
                out=[];r.shuffle(streams[k])
                for pos in range(0,len(streams[k]),128):
                    out.extend(v for v in pool.map(replay_row,streams[k][pos:pos+128],chunksize=3) if v)
                    save(folder/'replay-progress.json',dict(group=k,verified=len(out),seen=pos+128,updated=time.time()))
                    if len(out)>=goal:break
                if not out:raise ValueError(('no verified old successes',k,counts))
                out=out[:goal];packed(part,out)
            selected.extend(out)
    packed(folder/'replay.jsonl.gz',selected);freeze(mark,dict(rows=len(selected),counts=dict(Counter(q['cohort'] for q in selected)),file=sha(folder/'replay.jsonl.gz'),source=sha(source),checks=64))
def fresh_pair(pair):
    out=[]
    for q,other in (pair,pair[::-1]):
        x,y=make_bank(q,other);bank=bank_arrays(x,y)
        raw,pool=CODEC.prompt(q['task'],q['angle']);gold=CODEC.encode(spec_bytes(q,pool));code,masks=CODEC.compile(gold)
        assert audit(ROM,q['angle'],code,bank)['passed']==64
        steps=step_wording(q);prompt2,pool2=CODEC.prompt(steps,q['angle'])
        other_gold=CODEC.encode(spec_bytes(q,pool2));code2,_=CODEC.compile(other_gold)
        assert audit(ROM,q['angle'],code2,bank)['passed']==64
        actual1=predict(ROM,q)
        natural_ok=audit(ROM,q['angle'],actual1['code'],bank)['passed']==64
        seq,oracle_code=trace(steps,q['angle']);steps_ok=audit(ROM,q['angle'],oracle_code,bank)['passed']==64
        limit=0
        if steps_ok and pool==pool2:
            CODEC.prompt(q['task'],q['angle'])
            rebuilt,oracle_masks=CODEC.compile(seq)
            assert rebuilt==oracle_code and audit(ROM,q['angle'],rebuilt,bank)['passed']==64
            for g,t,m1,m2 in zip(gold,seq,masks,oracle_masks):
                if g!=t or m1!=m2:break
                limit+=1
        assert max(len(raw)+len(gold),len(prompt2)+len(other_gold))<=1024
        out.append(dict(id=q['id'],situation=q['situation'],input=raw,target=gold,step_input=prompt2,
                        step_target=other_gold,step_correct=steps_ok,natural_correct=natural_ok,
                        prefix=limit,mask=masks[:limit],pool_aligned=pool==pool2,step_hex=oracle_code,
                        native_hex=actual1['code'],reference_hex=code))
    return out
def cached_fresh_pair(pair):
    source=digest(enc(pair));key=digest(enc([source,WITNESS_IMPL]))
    path=WORK/'witness-cache'/f's{REPLICA}'/key[:2]/(key+'.jsonl.gz')
    if path.exists():
        rows=list(jsonlines(path))
        if rows[0]==dict(source=source,impl=WITNESS_IMPL) and [r['id'] for r in rows[1:]]==[q['id'] for q in pair]:
            return rows[1:]
    rows=fresh_pair(pair)
    packed(path,[dict(source=source,impl=WITNESS_IMPL),*rows])
    return rows
def fresh(rep,workers):
    folder=WORK/'course'/f's{rep}';mark=folder/'fresh.json'
    if mark.exists():return
    data=WORK/'panels/train/tasks.jsonl.gz';assert sha(data)==read(WORK/'seal.json')['panels']['train']['tasks']
    pairs=defaultdict(list)
    for q in jsonlines(data):pairs[q['pair']].append(q)
    order=[sorted(v,key=lambda q:q['side']) for _,v in sorted(pairs.items())]
    assert len(order)==2048 and all(len(p)==2 and p[0]['side']!=p[1]['side'] for p in order)
    rows=[]
    with ProcessPoolExecutor(workers,mp_context=mp.get_context('fork'),initializer=init,initargs=(rep,)) as pool:
        for start in range(0,len(order),32):
            part=folder/'parts'/f'{start:04d}.jsonl.gz'
            if not part.is_file():packed(part,itertools.chain.from_iterable(pool.map(cached_fresh_pair,order[start:start+32],chunksize=2)))
            rows.extend(jsonlines(part))
            save(folder/'fresh-progress.json',dict(rows=len(rows),rescued=sum(q['step_correct'] and not q['natural_correct'] for q in rows),updated=time.time()))
    assert len(rows)==4096
    packed(folder/'fresh.jsonl.gz',rows)
    freeze(mark,dict(rows=len(rows),file=sha(folder/'fresh.jsonl.gz'),native=sha(PRIOR/'native.so'),parent=sha(weights(rep)),
                     natural=sum(v['natural_correct'] for v in rows),steps=sum(v['step_correct'] for v in rows),
                     rescued=sum(v['step_correct'] and not v['natural_correct'] for v in rows),
                     grammar_positions=sum(sum(m.bit_count()>1 for m in q['mask']) for q in rows),
                     aligned_examples=sum(any(m.bit_count()>1 for m in q['mask']) for q in rows)))
if __name__=='__main__':
    import sys
    action=sys.argv[1];rep=int(sys.argv[2]);workers=int(sys.argv[3]) if len(sys.argv)>3 else 20
    (WORK/'course'/f's{rep}').mkdir(parents=True,exist_ok=True)
    if action=='parity':parity(rep)
    elif action in ('replay','fresh'):
        import fcntl
        with (WORK/f'{action}-s{rep}.work.lock').open('a') as lease:
            fcntl.flock(lease,fcntl.LOCK_EX)
            (replay if action=='replay' else fresh)(rep,workers)
