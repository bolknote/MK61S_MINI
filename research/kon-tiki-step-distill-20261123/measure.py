"""Lock one common training duration on replica 1, then unblind the new comparisons."""
from collections import Counter,defaultdict
import sqlite3,multiprocessing as mp,sys,time
from step_common import *
from pack import model_for
from paired import paired
from semantics import registers
from runtime import bank_arrays
import evaluate_remote as harness

def start(split):
    cfg=read(WORK/'protocol.json');seal=read(WORK/'seal.json')
    assert seal['protocol']==sha(WORK/'protocol.json') and seal['isolation']==sha(WORK/'isolation-policy.json')
    assert sha(PRIOR/'native.so')==read(PRIOR/'parent-B-int8-parity.json')['native']==read(PRIOR/'choice-int8-parity.json')['native']
    assert cfg['q4_context']==1024 and cfg['direct_parse'] is False
    folder=WORK/'panels'/split;rs={}
    m=seal['panels'][split]
    assert sha(folder/'tasks.jsonl.gz')==m['tasks'] and sha(folder/'banks.jsonl.gz')==m['banks']
    for q,b in zip(jsonlines(folder/'tasks.jsonl.gz'),jsonlines(folder/'banks.jsonl.gz'),strict=True):
        assert q['id']==b['id'] and q['id'] not in rs and q['bank_hash']==digest(enc([b['inputs'],b['outputs']]))
        rs[q['id']]=(q,bank_arrays(b['inputs'],b['outputs']))
    assert dict(Counter(q['cohort'] for q,_ in rs.values()))==dict(zip(GROUPS,PANELS[split]))
    harness.ROOT=WORK;harness.PANELS={split:rs};harness.MODELS={};harness.make=model_for
    harness.FINGERPRINT=digest(enc([sha(WORK/'seal.json'),sha(PRIOR/'native.so'),sha(PRIOR/'runtime.py'),
        sha(PRIOR/'evaluate_remote.py'),sha(WORK/'pack.py'),sha(WORK/'measure.py')]))
    with sqlite3.connect(WORK/'rom-cache.sqlite3',timeout=60) as db:
        db.execute('PRAGMA journal_mode=WAL')
        db.execute('CREATE TABLE IF NOT EXISTS checks (impl TEXT, bank TEXT, angle TEXT, code TEXT, body TEXT, PRIMARY KEY (impl,bank,angle,code)) WITHOUT ROWID')
    return rs
def predictions(split,tag):return {r['id']:r['correct'] for r in jsonlines(WORK/'scores'/split/tag/'predictions.jsonl.gz')}
def group_details(rows,results):
    pairs=defaultdict(list);sub=defaultdict(list)
    for k,(q,_) in rows.items():
        if q['cohort'] in ('chain','role'):pairs[q['pair']].append(results[k])
        if q['cohort']=='chain':continue
        sub['given_'+str(len(q['types']))].append(results[k])
        if set(q['types'])-registers(q['tree']):sub['spare_input'].append(results[k])
    assert all(len(v)==2 for v in pairs.values())
    return dict(both=sum(all(v) for v in pairs.values()),pairs=len(pairs),subgroups={k:[sum(v),len(v)] for k,v in sub.items()})
def measure(pool,rows,s,tag):
    result=harness.evaluate(pool,s,tag)
    assert result['max_tokens']<=1024
    return dict(**result,**group_details(rows,predictions(s,tag)))
def gap(score,base,group,split):
    return 100*(score[group]-base[group])/PANELS[split][GROUPS.index(group)]
def validate():
    rows=start('validation');m='s1-pairs-192000'
    with mp.get_context('fork').Pool(28,initializer=harness.init_worker) as pool:
        base=measure(pool,rows,'validation',m);rank=[]
        for arm in ('direct','distill'):
            for step in (1,2,4):
                tag=f's1-{arm}-{step}';score=measure(pool,rows,'validation',tag)
                low=min(gap(score,base,'applied','validation'),gap(score,base,'ordinary','validation'))
                rank.append(dict(arm=arm,step=step,eligible=gap(score,base,'chain','validation')>=-3.,
                                 smaller_gain_pp=low,score=score))
    eligible=[r for r in rank if r['eligible']]
    best=max(eligible or rank,key=lambda v:(v['smaller_gain_pp'],v['score']['both'],-v['step'],v['arm']=='direct'))
    freeze(WORK/'selection-lock.json',dict(arm=best['arm'],step=best['step'],eligible=bool(eligible),
        selection=rank,parent=base,seal=sha(WORK/'seal.json'),fingerprint=harness.FINGERPRINT))
def test():
    lock=read(WORK/'selection-lock.json');rows=start('closed')
    assert lock['seal']==sha(WORK/'seal.json') and lock['fingerprint']==harness.FINGERPRINT
    scores={};comparison={};steps=lock['step']
    with mp.get_context('fork').Pool(28,initializer=harness.init_worker) as pool:
        for rep in (1,2):
            tags=[f's{rep}-{arm}-192000' for arm in ('pairs','transfer')]+[f's{rep}-{arm}-{steps}' for arm in ('direct','distill')]
            for t in tags:scores[t]=measure(pool,rows,'closed',t)
            for a,b in [(tags[0],tags[1]),(tags[0],tags[2]),(tags[0],tags[3]),(tags[2],tags[3])]:
                left=predictions('closed',a);right=predictions('closed',b)
                comparison[a+' -> '+b]={g:paired(rows,left,right,g) for g in (*GROUPS,'total')}
    decision={}
    for arm in ('direct','distill'):
        each=[]
        for rep in (1,2):
            ref=f's{rep}-pairs-192000';who=f's{rep}-{arm}-{steps}'
            change=comparison[ref+' -> '+who]
            each.append(dict(count_thresholds=all(change[k]['net']>=v for k,v in read(WORK/'protocol.json')['closed_threshold'].items()),
                interval_above_zero=all(change[k]['interval_pp'][0]>0 for k in ('ordinary','applied'))))
        decision[arm]=each
    freeze(WORK/'paired-results.json',dict(comparisons=comparison,draws=4000,grouping='chain question pair, physical story topic'))
    freeze(WORK/'final-scores.json',dict(closed=scores,decision_by_seed=decision,selected_arm=lock['arm'],eligible=lock['eligible'],
          common_pass=steps,lock=sha(WORK/'selection-lock.json'),seal=sha(WORK/'seal.json'),paired=sha(WORK/'paired-results.json'),
          deployment='separate full-cycle comparison required before changing PicoCalc weights'))
    from report import build
    build()
    from cycle_check import run
    run()
if __name__=='__main__':
    if sys.argv[1]=='validate':validate()
    elif sys.argv[1]=='test':test()
