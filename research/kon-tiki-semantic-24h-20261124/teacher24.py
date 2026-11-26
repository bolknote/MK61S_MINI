"""Author fresh Russian with the two resident teachers. Freeze each panel once."""
from collections import Counter
from concurrent.futures import ThreadPoolExecutor, ProcessPoolExecutor, wait, FIRST_COMPLETED
import fcntl, multiprocessing as mp, time
from settings24 import *
import authors
import course24 as course
from design24 import LAWS, panel_design, train_unit
from semantics import make_bank, text
from novelty24 import inventory

authors.CACHE=HERE/'teacher-cache'
authors.MODELS['ds']=('http://127.0.0.1:19566',authors.MODELS['ds'][1])
authors.MODELS['qwen']=('http://127.0.0.1:8000',authors.MODELS['qwen'][1])
authors.design=panel_design
SOURCES=tuple(authors.MODELS[k][1] for k in ('ds','qwen'))

def draft(k,j,policy):
    if k[0]!='train':return authors.block(*k,j,policy)
    cases=[train_unit(100+i//96,i%96)[0] for i in range(j*8,j*8+8)]
    describe=[dict(id=str(i),пример=q['task'],формула=text(q['tree']),результат=q['store'],
                   просьба='Сохрани физические роли и смысл. Поменяй сюжет и формулировку, сделай естественный русский вопрос. Сохрани все необходимые величины и единицы. Не упоминай формулу.') for i,q in enumerate(cases)]
    wrote=authors.ask('ds',authors.WRITE,describe,authors.WR,.83)
    requests=[dict(id=str(i),условие=wrote.get(str(i),{}).get('task',''),режим=q['angle']) for i,q in enumerate(cases)]
    checked=authors.ask('qwen',authors.REVIEW,requests,authors.RV,0.)
    units=[]
    for i,q in enumerate(cases):
        q.update(id=f'KT24-fresh-teacher-{j:05}-{i}',pair=f'KT24-fresh-teacher-{j:05}-{i}',
                 task=requests[i]['условие'],author=SOURCES[0],reviews_raw=[(SOURCES[1],checked.get(str(i),{}))])
        units.append([q])
    return dict(units=units,bad={})

def validate(k,raw):
    result=authors.checked(raw);verified=[]
    for unit in result['units']:
        try:
            if k[0]=='train':
                encoded=course.encode_unit(unit,checked=True)
                for row in encoded:row.update(author=SOURCES[0],reviewer=SOURCES[1])
                verified.append(encoded)
            else:
                rows=[]
                for i,q in enumerate(unit):
                    x,y=make_bank(q,unit[1-i] if len(unit)==2 else None)
                    rows.append([q,dict(id=q['id'],inputs=x,outputs=y)])
                verified.append(rows)
        except (ValueError,ArithmeticError) as exc:
            s=str(exc)[:100];result['bad'][s]=result['bad'].get(s,0)+1
    return dict(units=verified,bad=result['bad'])

def run():
    policy=read(HERE/'design.json')['chains'];keys=[('train','natural')]+[(s,g) for s in PANELS for g in GROUPS]
    historical=set(inventory()['excluded'])
    goals={k:(384 if k[0]=='train' else PANELS[k[0]][GROUPS.index(k[1])]//(2 if k[1] in ('role','chain') else 1)) for k in keys}
    words=set();old=STEP/'indexes/training-fingerprints.jsonl.gz'
    if not old.is_file():old=PRIOR/'training-fingerprints.jsonl.gz'
    assert sha(old)==read(PRIOR/'history.json')['word_hashes'];words.update(jsonlines(old))
    for p in [*PRIOR.glob('panels/*/tasks.jsonl.gz'),*PRIOR.glob('status-validation/tasks.jsonl.gz'),*STEP.glob('panels/*/tasks.jsonl.gz')]:
        words.update(signature(q['task']) for q in jsonlines(p))
    for f in list((HERE/'course').glob('expanded-*.jsonl.gz')):
        words.update(signature(q['task']) for q in jsonlines(f))
    done={k:[] for k in keys};issues=Counter();shapes=Counter();issued=Counter();next_id=Counter()
    waiting={k:{} for k in keys};jobs={};checking={}
    def batch_path(k,j):
        return HERE/'teacher-cache'/'verified'/k[0]/k[1]/f'{j:05}.gz'
    def admit(k,result):
        issues.update(result['bad'])
        for unit in result['units']:
            if len(done[k])>=goals[k]:break
            rows=unit if k[0]=='train' else [q for q,b in unit]
            if k[1] in ('role','applied') and any(q['law'] in historical for q in rows):
                issues['structure present in earlier supervised data']+=1
                continue
            hs={signature(r['task']) for r in rows}
            if len(hs)!=len(rows) or hs&words:continue
            if k[0]=='train':
                shape=rows[0]['shape']
                if shapes[shape]>=4:continue
                shapes[shape]+=1
            if k[1]=='chain':
                found=set.union(*(paths(q['tree']) for q in rows))
                if not found.intersection(map(tuple,policy['held'][k[0]])):continue
            done[k].append(unit);words.update(hs)
    def seal():
        if len(done[keys[0]])==goals[keys[0]]:
            p=HERE/'course/teacher.jsonl.gz'
            if not p.with_suffix('.json').exists():
                assert len(shapes)==96 and min(shapes.values())==4
                course.artifact(p,[u[0] for u in done[keys[0]]],author=SOURCES[0],reviewer=SOURCES[1],shapes=len(shapes))
        for s in PANELS:
            target=HERE/'panels'/s
            if (target/'seal.json').exists() or any(len(done[s,g])<goals[s,g] for g in GROUPS):continue
            units=[unit for g in GROUPS for unit in done[s,g]];rng('kt24-panel-order',s).shuffle(units)
            allrows=[x for u in units for x in u]
            d=target/'tasks.jsonl.gz';b=target/'banks.jsonl.gz'
            packed(d,[q for q,_ in allrows]);packed(b,[z for _,z in allrows])
            freeze(target/'seal.json',dict(tasks=sha(d),banks=sha(b),size=len(allrows),
                   groups=dict(Counter(q['cohort'] for q,b in allrows)),design=sha(HERE/'design.json'),protocol=sha(HERE/'protocol.json'),
                   excluded_historical_shapes=sha(HERE/'quantity-isolation.json')))
    # Ordered admission makes restarts and independent teacher request timing irrelevant.
    for k in keys:
        while batch_path(k,next_id[k]).is_file() and len(done[k])<goals[k]:
            j=next_id[k];admit(k,next(jsonlines(batch_path(k,j))));next_id[k]+=1;issued[k]+=1
    seal()
    with ThreadPoolExecutor(13) as writers,ProcessPoolExecutor(5,mp_context=mp.get_context('fork'),initializer=course.init) as validators:
        while any(len(done[k])<goals[k] for k in keys):
            for f in [f for f in jobs if f.done()]:
                k,j=jobs.pop(f)
                try:raw=f.result()
                except (ValueError,TypeError,KeyError,IndexError) as exc:raw={'units':[],'bad':{str(exc)[:100]:1}}
                checking[validators.submit(validate,k,raw)]=(k,j)
            for f in [f for f in checking if f.done()]:
                k,j=checking.pop(f);obj=f.result();packed(batch_path(k,j),[obj]);waiting[k][j]=obj
            for k in keys:
                while next_id[k] in waiting[k]:
                    admit(k,waiting[k].pop(next_id[k]));next_id[k]+=1
            seal()
            while len(jobs)<13 and len(checking)<25:
                options=[k for k in keys if len(done[k])<goals[k] and issued[k]-next_id[k]<8]
                if not options:break
                def priority(k):
                    factor={'train':1.,'validation':1.25,'closed':.45}[k[0]]
                    return (len(done[k])+4*(issued[k]-next_id[k])+1)/(goals[k]*factor)
                k=min(options,key=priority);j=issued[k];issued[k]+=1
                if batch_path(k,j).exists():waiting[k][j]=next(jsonlines(batch_path(k,j)))
                else:jobs[writers.submit(draft,k,j,policy)]=(k,j)
            save(HERE/'teacher-status.json',dict(admitted={'/'.join(k):len(v) for k,v in done.items()},
                 shapes=len(shapes),errors=issues.most_common(8),updated=time.time()))
            wait([*jobs,*checking],timeout=2,return_when=FIRST_COMPLETED)
    seal()
    freeze(HERE/'author-complete.json',dict(panels={s:sha(HERE/'panels'/s/'seal.json') for s in PANELS},
           teacher=sha(HERE/'course/teacher.jsonl.gz'),models=SOURCES))
if __name__=='__main__':
    with (HERE/'author.lock').open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        if not (HERE/'author-complete.json').exists():run()

