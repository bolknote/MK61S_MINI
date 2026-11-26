"""Native first-program validation, blinded selection and post-training comparison."""
from collections import Counter, defaultdict
from functools import lru_cache
import fcntl, multiprocessing as mp, os, sqlite3, tempfile, time
from settings24 import *
import evaluate_remote as harness
import pack
from runtime import bank_arrays
from paired import paired

def tag(rep,arm='parent',hour=0):
    return f's{rep}-{arm}-{hour:02}'
def model_for(name):
    rs,arm,h=name.split('-');rep=int(rs[1:]);hour=int(h)
    dest=HERE/'models'/(name+'.mka');dest.parent.mkdir(exist_ok=True)
    if arm=='parent':
        src=PRIOR/'models'/f's{rep}-pairs-192000.mka'
        expected=read(STEP/'backup-and-export-parity.json')[f's{rep}-pairs-192000']['native']
        if not dest.exists():dest.symlink_to(src)
        assert sha(dest)==expected;return dest
    assert arm in ARMS and hour in (*HOURS,30)
    source=(HERE/'follow'/f's{rep}-{arm}') if hour==30 else (HERE/'runs'/f's{rep}-{arm}'/f'h{hour:02}')
    manifest=read(source/'manifest.json')
    for f,k in [('model.mkqb','packet'),('trainable.safetensors','master')]:assert sha(source/f)==manifest[k]
    receipt=dest.with_suffix('.json')
    if receipt.exists():
        old=read(receipt);assert old['packet']==manifest['packet'] and old['model']==sha(dest)
        return dest
    # Reuse the exact exporter already proven byte-identical for both parents.
    with tempfile.TemporaryDirectory(dir=HERE) as temp:
        work=Path(temp);link=work/'runs'/f's{rep}-direct'/'pass-1';link.parent.mkdir(parents=True);link.symlink_to(source)
        original=pack.WORK
        try:
            pack.WORK=work;exported=pack.model_for(f's{rep}-direct-1');atomic(dest,exported.read_bytes());freeze(receipt,read(exported.with_suffix('.json')))
        finally:pack.WORK=original
    return dest
def setup(split):
    base=HERE/('diagnostic' if split=='diagnostic' else 'panels/'+split);p=base/'tasks.jsonl.gz'
    if split=='diagnostic':
        assert sha(p)==read(p.with_suffix('.json'))['sha256']
        allrows=((r,r) for r in jsonlines(p));seal=sha(p)
    else:
        f=base/'seal.json';record=read(f);seal=sha(f)
        b=base/'banks.jsonl.gz'
        assert record['protocol']==sha(HERE/'protocol.json') and record['design']==sha(HERE/'design.json')
        assert record['tasks']==sha(p) and record['banks']==sha(b)
        allrows=zip(jsonlines(p),jsonlines(b),strict=True)
    rows={}
    for q,b in allrows:
        assert q['id']==b['id'] and q['id'] not in rows and q['bank_hash']==digest(enc([b['inputs'],b['outputs']]))
        bank=bank_arrays(b['inputs'],b['outputs']);assert bank[0]==64
        rows[q['id']]=(q,bank)
    if split=='diagnostic':assert len(rows)==64
    else:assert Counter(q['cohort'] for q,_ in rows.values())==dict(zip(GROUPS,PANELS[split]))
    native=sha(PRIOR/'native.so');assert native==read(PRIOR/'parent-B-int8-parity.json')['native']
    harness.ROOT=HERE;harness.PANELS={split:rows};harness.MODELS={};harness.make=model_for
    harness.FINGERPRINT=digest(enc([seal,native,sha(PRIOR/'runtime.py'),sha(PRIOR/'evaluate_remote.py'),sha(Path(__file__))]))
    with sqlite3.connect(HERE/'rom-cache.sqlite3',timeout=60) as db:
        db.execute('PRAGMA journal_mode=WAL')
        db.execute('CREATE TABLE IF NOT EXISTS checks (impl TEXT,bank TEXT,angle TEXT,code TEXT,body TEXT,PRIMARY KEY(impl,bank,angle,code)) WITHOUT ROWID')
    return rows
def predictions(split,name):
    return {p['id']:p['correct'] for p in jsonlines(HERE/'scores'/split/name/'predictions.jsonl.gz')}
def verify_gold(pool,split,rows):
    f=HERE/'scores'/split/'gold.json'
    if f.exists() and read(f)['impl']==harness.FINGERPRINT:return
    found=list(pool.imap_unordered(harness.gold,((split,k) for k in rows),chunksize=4))
    assert len(found)==len(rows);save(f,dict(impl=harness.FINGERPRINT,programs=len(rows),checks=len(rows)*64))
def evaluate(split,name):
    rows=setup(split);model=model_for(name)
    pred=HERE/'scores'/split/name/'predictions.jsonl.gz';result=pred.with_name('summary.json')
    if result.exists() and pred.exists():
        old=read(result)
        if old['impl']==harness.FINGERPRINT and old['weights']==sha(model) and old['predictions_sha']==sha(pred):return old['score']
    with mp.get_context('fork').Pool(18,initializer=harness.init_worker) as pool:
        verify_gold(pool,split,rows)
        if split!='diagnostic':
            score=harness.evaluate(pool,split,name)
        else:
            ids=sorted(rows);jobs=[(split,name,sha(model),i,ids[i:i+4]) for i in range(0,len(ids),4)]
            flat=sorted((q for chunk in pool.imap_unordered(harness.infer_chunk,jobs) for q in chunk),key=lambda r:r['id'])
            assert [r['id'] for r in flat]==ids
            packed(pred,flat);score=dict(total=sum(r['correct'] for r in flat),size=len(flat),max_tokens=max(r['prompt']+r['output'] for r in flat))
            save(result,dict(impl=harness.FINGERPRINT,weights=sha(model),predictions_sha=sha(pred),score=score))
    assert score['max_tokens']<=1024
    return score
def changes(split,name,baseline,full=False):
    a=predictions(split,baseline);b=predictions(split,name);rows=setup(split)
    assert set(a)==set(b)==set(rows)
    if full:return {g:paired(rows,a,b,g) for g in (*GROUPS,'total')}
    result={}
    for group in (('total',) if split=='diagnostic' else (*GROUPS,'total')):
        keys=[k for k,(q,_) in rows.items() if group=='total' or q['cohort']==group]
        result[group]=dict(gains=sum(b[k] and not a[k] for k in keys),losses=sum(a[k] and not b[k] for k in keys),
                           retained=sum(a[k] and b[k] for k in keys),n=len(keys))
    if split!='diagnostic':
        for g in ('chain','role'):
            by=defaultdict(list)
            for k,(q,_) in rows.items():
                if q['cohort']==g:by[q['pair']].append(b[k])
            assert all(len(v)==2 for v in by.values())
            result[g]['both_questions']=sum(all(v) for v in by.values())
    return result
def measure(split,rep,arm,h):
    name=tag(rep,arm,h);base=tag(rep);evaluate(split,base);evaluate(split,name)
    p=HERE/'scores'/split/name/'paired.json'
    if not p.is_file():freeze(p,changes(split,name,base))
def score(split,rep,arm='parent',h=0):
    return read(HERE/'scores'/split/tag(rep,arm,h)/'summary.json')['score']
def select():
    ranks={}
    for arm in ARMS:
        candidates=[]
        for h in HOURS:
            gains=[];chains=[];roles=0
            for rep in (1,2):
                q=score('validation',rep,arm,h);b=score('validation',rep)
                gains.extend([100*(q[g]-b[g])/PANELS['validation'][GROUPS.index(g)] for g in ('ordinary','applied')])
                chains.append(100*(q['chain']-b['chain'])/PANELS['validation'][0]);roles+=q['role']
            candidates.append(dict(hour=h,eligible=min(gains)>0 and min(chains)>=-3,
                  worst_target_gain_pp=min(gains),sum_target_gain_pp=sum(gains),min_chain_pp=min(chains),roles=roles))
        best=max(candidates,key=lambda q:(q['eligible'],q['min_chain_pp']>=-3,q['worst_target_gain_pp'],q['sum_target_gain_pp'],q['roles'],-q['hour']))
        ranks[arm]=dict(compare=best['hour'],selected=best['hour'] if best['eligible'] else 0,validation=candidates)
    freeze(HERE/'selection-lock.json',dict(arms=ranks,step_zero='corresponding pairs-192000',seal=sha(HERE/'panels/validation/seal.json'),protocol=sha(HERE/'protocol.json')))
    return ranks
def independence():
    train=set()
    historical=set(read(HERE/'quantity-isolation.json')['excluded'])
    files=[*sorted((HERE/'course').glob('expanded-*.jsonl.gz')),STEP/'panels/train/tasks.jsonl.gz']
    teacher=HERE/'course/teacher.jsonl.gz'
    if any(read(p)['use'] for p in (HERE/'coord').glob('teacher-*.json')):
        assert sha(teacher)==read(teacher.with_suffix('.json'))['sha256']
        files.append(teacher)
    for p in files:
        train.update(signature(r['task']) for r in jsonlines(p))
    old=PRIOR/'training-fingerprints.jsonl.gz';assert sha(old)==read(PRIOR/'history.json')['word_hashes']
    train.update(jsonlines(old))
    for d in (PRIOR,STEP):
        for p in d.glob('panels/*/tasks.jsonl.gz'):train.update(signature(r['task']) for r in jsonlines(p))
    counts={}
    for s in PANELS:
        qs=list(jsonlines(HERE/'panels'/s/'tasks.jsonl.gz'));words={signature(q['task']) for q in qs}
        assert all(q['law'] not in historical for q in qs if q['cohort'] in ('role','applied'))
        assert len(qs)==len(words) and not (words&train),(s,len(words&train))
        counts[s]=len(words);train.update(words)
    freeze(HERE/'split-audit.json',dict(counts=counts,duplicate_normalized_prompts=0,design=sha(HERE/'design.json')))
def closed(ranks):
    independence();totals={};pairs={};decisions={}
    for rep in (1,2):
        base=tag(rep);totals[base]=evaluate('closed',base)
        for arm in ARMS:
            h=ranks[arm]['compare'];name=tag(rep,arm,h);totals[name]=evaluate('closed',name)
            ch=changes('closed',name,base,True);pairs[base+' -> '+name]=ch
            decisions[name]=dict(validation_selected=ranks[arm]['selected']!=0,
                counts=all(ch[g]['net']>=delta for g,delta in protocol()['closed_threshold'].items()),
                positive_intervals=all(ch[g]['interval_pp'][0]>0 for g in ('ordinary','applied')))
        a=tag(rep,'A',ranks['A']['compare']);b=tag(rep,'B',ranks['B']['compare'])
        pairs[a+' -> '+b]=changes('closed',b,a,True)
    freeze(HERE/'closed-results.json',dict(scores=totals,paired=pairs,decisions=decisions,
        seal=sha(HERE/'panels/closed/seal.json'),selection=sha(HERE/'selection-lock.json')))
    return totals
def cycles(ranks):
    import cycle_check
    cycle_check.model_for=model_for
    s=HERE/'panels/closed';groups=defaultdict(list)
    for q,b in zip(jsonlines(s/'tasks.jsonl.gz'),jsonlines(s/'banks.jsonl.gz'),strict=True):
        assert q['id']==b['id'];groups[q['cohort']].append((q,b))
    cases=[]
    for g in GROUPS:rng('kt24-full-cycle',g).shuffle(groups[g]);cases.extend(groups[g][:32])
    freeze(HERE/'cycle-panel.json',dict(ids=[q['id'] for q,b in cases],public=2,hidden=64,mutations='one register or opcode',seal=sha(s/'seal.json')))
    table={};retained={}
    for rep in (1,2):
        base=None
        for name in [tag(rep),*[tag(rep,a,ranks[a]['compare']) for a in ARMS]]:
            p=HERE/'cycles'/name/'episodes.jsonl.gz'
            if not p.exists():
                with mp.get_context('fork').Pool(18,initializer=cycle_check.load,initargs=(name,)) as pool:
                    records=[r for pair in pool.imap(cycle_check.episode,cases,chunksize=2) for r in pair]
                packed(p,records)
            records=list(jsonlines(p));assert len(records)==256
            table[name]={k:sum(r[k] for r in records) for k in ('accepted','false_finish','corruption','wrong_write','repair')}
            repairs={r['id']:r['repair'] for r in records if not r['clean']}
            if base is None:base=repairs
            else:retained[name]=dict(retained=sum(base[i] and repairs[i] for i in base),new=sum(not base[i] and repairs[i] for i in base),lost=sum(base[i] and not repairs[i] for i in base))
    freeze(HERE/'cycle-results.json',dict(counts=table,repairs=retained,clean=128,damaged=128))
def run():
    with (HERE/'measure.lock').open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        while not (HERE/'diagnostic/tasks.jsonl.json').exists():time.sleep(5)
        measured=set()
        while len(measured)<2*(2+4*len(HOURS)):
            progressed=False
            for split in ('diagnostic','validation'):
                if split=='validation' and not (HERE/'panels/validation/seal.json').exists():continue
                for h in (0,*HOURS):
                    for rep in (1,2):
                        for arm in (('parent',) if not h else ARMS):
                            k=(split,rep,arm,h)
                            if k in measured:continue
                            p=HERE/'runs'/f's{rep}-{arm}'/f'h{h:02}'/'manifest.json'
                            if h and not p.exists():continue
                            measure(split,rep,arm,h);measured.add(k);progressed=True
                            save(HERE/'evaluation-status.json',dict(last=k,completed=len(measured),updated=time.time()))
            if not progressed:time.sleep(15)
        ranks=select()
        from follow24 import request_extension
        request_extension()
        while not all(p.exists() for p in (HERE/'panels/closed/seal.json',HERE/'course-complete.json',HERE/'training-complete.json')):time.sleep(15)
        closed(ranks);cycles(ranks)
        from report24 import report
        report()
        freeze(HERE/'complete.json',dict(report=sha(HERE/'REPORT.md'),closed=sha(HERE/'closed-results.json'),cycles=sha(HERE/'cycle-results.json')))
if __name__=='__main__':run()

