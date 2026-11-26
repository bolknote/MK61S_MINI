"""Create, review and freeze corpora before either training run can read them."""
import concurrent.futures as cf
import copy, functools, gzip, itertools, os, re, time
from collections import Counter
from common import *
from families import LAWS,TOPICS,make,make_policy
import authors
from semantics import make_bank, text, domain, relations
from run_retest import DS_TUNNEL,QW_TUNNEL,register_model,stop
import contextlib, subprocess

CACHE=WORK/'author-cache'
authors.CACHE=CACHE
authors.design=make
for key,port in [('ds',19556),('qwen',19557)]:
    authors.MODELS[key]=(f'http://127.0.0.1:{port}',authors.MODELS[key][1])
WR=authors.schema(dict.fromkeys(('id','facts1','facts2','a1','a2','b1','b2'),'string'))
WRITE=authors.WRITE+""" Для каждого id составь одну конкретную ситуацию со ВСЕМИ указанными входными регистрами и единицами измерения. В facts1 и facts2 опиши одни и те же факты разными естественными фразами, поменяй порядок сообщения величин. Сохрани заданную тему. В a1 и a2 напиши две формулировки первого вопроса, в b1 и b2 — второго. Просьбу о записи результата помести в каждый вопрос. Facts плюс один вопрос образуют законченное задание. Не вставляй формулу. Сделай размер каждой части фактов до 300 знаков. Уважай физические типы, при отрицательном остатке говори об отклонении со знаком."""
ERR=(ValueError,TypeError,KeyError,IndexError,SyntaxError,ArithmeticError,AttributeError)
def rebind(q,mp):
    sub=lambda s:re.sub(r'(?<![а-яА-Яa-zA-Z0-9])R[0-9A-E](?![а-яА-Яa-zA-Z0-9])',lambda m:mp.get(m[0],m[0]),s)
    def tree(t):
        if isinstance(t,str):return sub(t)
        if isinstance(t,list):return [t[0],*(tree(v) for v in t[1:])]
        return t
    q['tree']=tree(q['tree']);q['task']=sub(q['task']);q['store']=sub(q['store'])
    q['types']={sub(k):v for k,v in q['types'].items()}
    q['relations']=[[sub(t) for t in rel] for rel in q['relations']]
def draft(j,policy):
    size=4;cases=[make('train','natural',i,policy) for i in range(j*size,(j+1)*size)]
    writer=('ds','qwen')[j%2];other=({'ds','qwen'}-{writer}).pop()
    items=[dict(id=str(i),тема=u[0]['topic'],роли=u[0]['brief'],угол=u[0]['angle'],результат=u[0]['store'],
                задачи=[(v['ask'],text(v['tree'])) for v in u]) for i,u in enumerate(cases)]
    response=authors.ask(writer,WRITE,items,WR,.78)
    return writer,other,cases,response
def train_batch(j,policy):
    writer,other,cases,response=draft(j,policy);units=[];bad=Counter()
    for i,(a,b) in enumerate(cases):
        w=response.get(str(i),{});original=a['pair'];c=[]
        eligible=sorted(set(a['types'])|({a['store']}-{'X'}))
        rr=rng(original,'rebind').sample(REGS,len(eligible));mp=dict(zip(eligible,rr))
        try:
            if signature(w['facts1'])==signature(w['facts2']):raise ValueError('duplicate facts')
            for view in (1,2):
                for side,q in enumerate([a,b]):
                    v=copy.deepcopy(q);v['situation']=original;v['pair']=original+f'-v{view}';v['id']=v['pair']+'-'+str(side);v['view']=view
                    v['task']=(w[f'facts{view}'].strip()+' '+w[('a','b')[side]+str(view)].strip()).strip()
                    if view==2 and j%2==0:rebind(v,mp)
                    v['author']=authors.MODELS[writer][1];v['reviews_raw']=[];c.append(v)
            units.append(c)
        except ERR as e:bad[str(e)]+=1
    # Independent solutions never see the partner question or the alternative wording in the same request.
    for pos in range(4):
        members=[u[pos] for u in units]
        if not members:continue
        request=[{'id':str(i),'условие':v['task'],'режим':v['angle']} for i,v in enumerate(members)]
        review=authors.ask(other,authors.REVIEW,request,authors.RV,0.)
        for i,q in enumerate(members):q['reviews_raw'].append([authors.MODELS[other][1],review.get(str(i),{})])
    return {'units':units,'bad':dict(bad)}
def write_block(split,group,j,policy):
    if split=='train':return train_batch(j,policy)
    return authors.block(split,group,j,policy)
def verify(result):
    units=[];bad=Counter(result['bad'])
    for u in result['units']:
        try:
            checked=[]
            for i in range(0,len(u),2):
                pair=u[i:i+2]
                if len(pair)>1 and pair[0]['cohort'] in ('natural','role'):
                    # Preserve domains recovered by the blind reader where the facts mention all variables.
                    types=dict(pair[0]['types']);rels=list(pair[0]['relations'])
                    for q in pair:
                        if q['cohort']=='natural' and any(not re.search(r'(?<!\w)'+k+r'(?!\w)',q['task'],re.I) for k in types):
                            raise ValueError('missing shared facts')
                        for _,v in q['reviews_raw']:
                            try:dt=domain(v.get('domains',''),set(types))
                            except (KeyError,ValueError):dt={}
                            for k,t in dt.items():
                                if t in ('count','countpos','percent'):types[k]='countpos' if t=='count' and types[k]=='positive' else t
                            for rel in relations(v.get('relations',''),set(types)):
                                if rel not in rels:rels.append(rel)
                    for q in pair:q['types']=types.copy();q['relations']=rels[:]
                checked.extend(authors.verify_unit(pair))
            units.append(checked)
        except ERR as e:bad[str(e)[:96] or type(e).__name__]+=1
    return {'units':units,'bad':dict(bad)}
def sealed_data(accepted):
    meta={}
    for split in ('validation','closed','train'):
        units=[u for (s,g),blocks in accepted.items() if s==split for u in blocks]
        rng('step-order',split).shuffle(units);qs=[];bs=[]
        for u in units:
            for at in range(0,len(u),2):
                pair=u[at:at+2]
                for ix,q in enumerate(pair):
                    qs.append(q)
                    if split!='train':
                        x,y=make_bank(q,pair[1-ix] if len(pair)==2 else None)
                        bs.append(dict(id=q['id'],inputs=x,outputs=y))
        d=WORK/'panels'/split;packed(d/'tasks.jsonl.gz',qs)
        meta[split]=dict(tasks=sha(d/'tasks.jsonl.gz'),size=len(qs),families=len(set(v['family'] for v in qs)),
                         groups=dict(Counter(v['cohort'] for v in qs)))
        if bs:
            packed(d/'banks.jsonl.gz',bs);meta[split]['banks']=sha(d/'banks.jsonl.gz')
    freeze(WORK/'seal.json',dict(protocol=sha(WORK/'protocol.json'),design=sha(WORK/'design.json'),
                                 isolation=sha(WORK/'isolation-policy.json'),panels=meta))
def run():
    if (WORK/'seal.json').exists():return
    policy=make_policy()
    freeze(WORK/'protocol.json',protocol())
    freeze(WORK/'design.json',dict(policy=policy,topics=TOPICS,laws=LAWS,code=sha(WORK/'families.py')))
    from isolation import audit_design
    unseen,iso=audit_design();freeze(WORK/'isolation-policy.json',iso)
    old_fp=Path('/private/tmp/kt23-author-cache/training-fingerprints.jsonl.gz')
    if not old_fp.exists():old_fp=WORK/'indexes/training-fingerprints.jsonl.gz'
    if not old_fp.exists():old_fp=PRIOR/'training-fingerprints.jsonl.gz'
    assert sha(old_fp)==protocol()['history_words']
    protected=set(jsonlines(old_fp))
    for f in [*sorted((PRIOR/'panels').glob('*/tasks.jsonl.gz')),PRIOR/'status-validation/tasks.jsonl.gz']:
        protected.update(signature(q['task']) for q in jsonlines(f))
    goals={('train','natural'):1024}
    goals.update({(s,g):n//(2 if g in ('chain','role') else 1) for s,ns in PANELS.items() for g,n in zip(GROUPS,ns)})
    acc={k:[] for k in goals};active={};verification={};pending={k:{} for k in goals};issued=Counter();applied=Counter();bad=Counter();words=set()
    def dest(k,j):return CACHE/'validated'/k[0]/k[1]/(f'{j:05d}.jsonl.gz')
    def consume(k,x):
        bad.update(x['bad'])
        for u in x['units']:
            if len(acc[k])>=goals[k]:break
            if u[0]['law'] in iso['excluded_paired_laws'][k[0]]:
                bad['paired formula already assigned to earlier split']+=1;continue
            if k[1]=='chain' and not set.union(*(paths(q['tree']) for q in u)).intersection(unseen[k[0]]):
                bad['no previously unseen operator triple']+=1;continue
            hs={signature(q['task']) for q in u}
            if len(hs)!=len(u) or hs&words or hs&protected:bad['duplicate wording']+=1;continue
            acc[k].append(u);words.update(hs)
    for k in goals:
        while dest(k,issued[k]).is_file() and len(acc[k])<goals[k]:
            consume(k,next(jsonlines(dest(k,issued[k]))));issued[k]+=1;applied[k]+=1
    with cf.ThreadPoolExecutor(max_workers=24) as writers,cf.ProcessPoolExecutor(max_workers=4) as validators:
        while any(len(acc[k])<n for k,n in goals.items()):
            for f in list(active):
                if f.done():
                    k,j=active.pop(f)
                    try:result=f.result()
                    except (ValueError,TypeError,KeyError) as exc:
                        result={'units':[],'bad':{'invalid teacher response: '+type(exc).__name__:1}}
                    verification[validators.submit(verify,result)]=(k,j)
            for f in list(verification):
                if f.done():
                    k,j=verification.pop(f);x=f.result();packed(dest(k,j),[x]);pending[k][j]=x
            for k in goals:
                while applied[k] in pending[k]:
                    consume(k,pending[k].pop(applied[k]));applied[k]+=1
            while len(active)<24 and len(verification)<30:
                available=[k for k,n in goals.items() if len(acc[k])<n and len(acc[k])+max(0,issued[k]-applied[k])*2<n+2]
                if not available:break
                k=min(available,key=lambda k:(len(acc[k])+4*(issued[k]-applied[k]))/goals[k]**.85)
                j=issued[k];issued[k]+=1
                if dest(k,j).is_file():pending[k][j]=next(jsonlines(dest(k,j)))
                else:active[writers.submit(write_block,*k,j,policy)]=(k,j)
            save(WORK/'author-status.json',dict(accepted={'/'.join(k):len(v) for k,v in acc.items()},
                verified_awaiting_earlier_batches={'/'.join(k):sum(len(x['units']) for x in v.values()) for k,v in pending.items()},
                rejections=bad.most_common(15),updated=time.time()))
            time.sleep(1)
    sealed_data(acc)
if __name__=='__main__':
    import sys,threading
    with contextlib.ExitStack() as stack:
        for key,base in [('ds',DS_TUNNEL),('qwen',QW_TUNNEL)]:
            args=[v.replace('19546','19556').replace('19547','19557') for v in base]
            url,model=authors.MODELS[key]
            done=threading.Event()
            def maintain(args=args,done=done,url=url,model=model):
                while not done.is_set():
                    if register_model(url,model):done.wait(10);continue
                    with subprocess.Popen(args,stdin=subprocess.DEVNULL) as proc:
                        while proc.poll() is None and not done.wait(2):pass
                        if done.is_set():stop(proc)
                    done.wait(6)
            thread=threading.Thread(target=maintain,daemon=True);thread.start()
            stack.callback(thread.join,12);stack.callback(done.set)
        run()
