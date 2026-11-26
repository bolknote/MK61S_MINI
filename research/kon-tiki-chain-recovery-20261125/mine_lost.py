"""Mine genuine native regressions exclusively from the old training corpus."""
from collections import Counter
from concurrent.futures import ProcessPoolExecutor
import fcntl, multiprocessing as mp, time
from study import *
from mine import bank_for
from wire import Codec
from runtime import library, predict, audit

def init(rep):
    global parent, student, codec, rom
    parent, student = model_path(rep,'parent'), model_path(rep,'06')
    codec, rom = Codec(parent), library()

def check(block):
    assert rom.open_model(str(parent).encode())==1
    eligible=[]; counts=Counter(tested=len(block))
    for row in block:
        try:bank=bank_for(row)
        except (ValueError, ArithmeticError):continue
        p=predict(rom,row)
        if p['prompt']+p['output']>1024 or audit(rom,row['angle'],p['code'],bank)['passed']!=64:continue
        counts['parent_ok']+=1
        eligible.append((row,bank,p['code']))
    assert rom.open_model(str(student).encode())==1
    lost=[]
    for q,b,good in eligible:
        pred=predict(rom,q); report=audit(rom,q['angle'],pred['code'],b)
        if report['passed']==64:continue
        counts['lost']+=1
        ids,_=codec.prompt(q['task'],q['angle']); target=codec.encode(q['reference_body'])
        code,_=codec.compile(target)
        assert ids==q['input'] and target==q['target'] and code==q['reference_code']
        if len(ids)+len(target)>1024 or pred['prompt']+pred['output']>1024:continue
        if audit(rom,q['angle'],code,b)['passed']!=64:continue
        lost.append(dict(id='recovery-'+q['id'],source_id=q['id'],task=q['task'],spec=q['spec'],
            signature=signature(q['task']),family=q['family'],angle=q['angle'],store=q['store'],
            input=ids,target=target,parent_hex=good,six_hex=pred['code'],gold_hex=code,
            parent_pass=64,gold_pass=64,six_pass=report['passed'],first_bad=report['first']))
    return dict(counts=dict(counts), rows=lost)

def run(rep):
    folder=HERE/'mining'/f's{rep}';folder.mkdir(parents=True,exist_ok=True)
    if (folder/'complete.json').exists():return
    cfg=read(HERE/'design.json');p=HERE/'excluded-eval-words.gz'
    assert sha(p)==cfg['excluded_words'] and sha(SOURCE)==cfg['source']
    assert cfg['source']==read(STEP/'course'/f's{rep}'/'replay.json')['source']
    denied=set(jsonlines(p))
    replay_path=STEP/'course'/f's{rep}'/'replay-chain.jsonl.gz'
    prior_ids={q['id'].removeprefix('old-') for q in jsonlines(replay_path)}
    reserved=set(map(tuple,sum(cfg['chains']['held'].values(),[])))
    small=('id','task','spec','store','angle','family','cohort','input','target','reference_code','reference_body')
    rows=[]
    for row in jsonlines(SOURCE):
        if row['cohort']!='chain' or paths(row['spec'])&reserved:continue
        if row['id'] in prior_ids:denied.add(signature(row['task']))
        else:rows.append({k:row[k] for k in small})
    rng('kt25-training-only-order',rep).shuffle(rows)
    candidates=[]
    for row in rows:
        h=signature(row['task'])
        if h in denied:continue
        denied.add(h);candidates.append(row)
    result=[];hist=Counter();published=0
    provenance=dict(parent=sha(model_path(rep,'parent')),six=sha(model_path(rep,'06')),
        archive=cfg['source'],native=sha(PRIOR/'native.so'),implementation=sha(Path(__file__)),
        bank=sha(STEP/'mine.py'),seed=rep)
    freeze(folder/'source.json',provenance)
    def publish(final=False):
        nonlocal published
        while len(result)-published>=FIRST_SHARD or (final and published<len(result)):
            batch=result[published:published+FIRST_SHARD]
            path=folder/f'shard-{published//FIRST_SHARD:02}.gz'
            packed(path,batch);freeze(path.with_suffix('.json'),dict(sha256=sha(path),count=len(batch),
                end=published+len(batch),source=sha(folder/'source.json')))
            published+=len(batch)
        save(folder/'status.json',dict(**hist,unique_candidates=len(candidates),found=len(result),
            published=published,families=dict(Counter(q['family'] for q in result)),updated=time.time()))
    with ProcessPoolExecutor(10,mp_context=mp.get_context('fork'),initializer=init,initargs=(rep,)) as pool:
        for pos in range(0,len(candidates),80):
            cache=folder/'blocks'/f'{pos:05}.gz'
            if not cache.exists():
                chunk=candidates[pos:pos+80]
                packed(cache,pool.map(check,[chunk[i:i+4] for i in range(0,len(chunk),4)]))
            for block in jsonlines(cache):
                hist.update(block['counts']);result.extend(block['rows'][:POOL_SIZE-len(result)])
            publish()
            if len(result)==POOL_SIZE:break
    if not result:raise RuntimeError('no witnessed losses in eligible training archive')
    publish(True)
    freeze(folder/'complete.json',dict(count=len(result),shards=(len(result)+FIRST_SHARD-1)//FIRST_SHARD,
        source=sha(folder/'source.json'),candidates=len(candidates),counts=dict(hist)))

if __name__=='__main__':
    rep=int(sys.argv[1])
    with (HERE/f'mine-s{rep}.lock').open('a') as f:
        fcntl.flock(f,fcntl.LOCK_EX);run(rep)
