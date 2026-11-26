"""Write and independently solve fresh Russian tasks; seal before model scoring."""
from collections import Counter
from concurrent.futures import ThreadPoolExecutor, ProcessPoolExecutor, wait, FIRST_COMPLETED
import multiprocessing as mp, time
from study import *
from reserve import previous_panels,chain_shape
from semantics import make_bank, registers
import authors
import design24 as quantity
import design as chain
import novelty24

authors.CACHE=HERE/'author-cache'
authors.MODELS['ds']=('http://127.0.0.1:19576',authors.MODELS['ds'][1])
authors.MODELS['qwen']=('http://127.0.0.1:8000',authors.MODELS['qwen'][1])

def task(split,group,i,policy):
    r=rng('recovery-independent-25',split,group,i)
    rr=r.sample(REGS,8); angle=r.choice(ANGLES); store=r.choice(['X','X',rr[7]])
    topic=DESIGN['topics'][split][i%len(DESIGN['topics'][split])]
    pair=f'KT25-{split}-{group}-{i:07d}'
    if group in ('applied','role'):
        l,v,a,b=RECIPES[split][i%len(RECIPES[split])]
        unit=quantity.quantity(split,group,500000+i,(l,v),[a,b] if group=='role' else [r.choice((a,b))],topic)
        for q in unit:q.update(pair=pair,id=pair+f"-{q['side']}")
        return unit
    if group=='chain':
        trees,angle,law=chain.chain(split,i,rr,r,policy)
        if any(chain_shape(t) in PREVIOUS_CHAINS for t in trees):raise ValueError('previous chain shape')
        types={v:'real' for tree in trees for v in registers(tree)}
        brief='Сформулируй вычисление для МК-61 по-русски. Однозначно укажи порядок операций и входы.'
    else:
        trees=[None];law='free'
        types={v:'positive' for v in rr[:r.choice([2,3,3,4])]}
        brief='Придумай короткий естественный вопрос для выбранного сюжета. Сам выбери смысл регистров и вычисление из одной–четырёх операций. Не давай пошаговой инструкции.'
    return [dict(id=pair+f'-{j}',pair=pair,side=j,cohort=group,tree=t,angle=angle,store=store,
                 topic=topic,family=pair if group=='chain' else topic,types=types,relations=[],brief=brief,ask='',law=law)
            for j,t in enumerate(trees)]

def verify(raw):
    result=authors.checked(raw)
    output=[]
    for unit in result['units']:
        rows=[]
        for i,q in enumerate(unit):
            x,y=make_bank(q,unit[1-i] if len(unit)==2 else None)
            rows.append([q,dict(id=q['id'],inputs=x,outputs=y)])
        output.append(rows)
    return dict(units=output,bad=result['bad'])

def load_training_words():
    p=STEP/'indexes/training-fingerprints.jsonl.gz'
    if not p.exists():p=PRIOR/'training-fingerprints.jsonl.gz'
    assert sha(p)==read(PRIOR/'history.json')['word_hashes']
    words=set(jsonlines(p))
    for f in [SOURCE,*previous_panels(),*sorted((OLD/'course').glob('expanded-*.jsonl.gz')),OLD/'course/teacher.jsonl.gz']:
        words.update(signature(q['task']) for q in jsonlines(f))
    return words

def make_panel(split,words):
    folder=HERE/'panels'/split
    if (folder/'seal.json').is_file():
        for q in jsonlines(folder/'tasks.jsonl.gz'):
            h=signature(q['task']);assert h not in words;words.add(h)
        return
    goals=dict(zip(GROUPS,PANELS[split]))
    validation_shapes=set()
    if split=='closed':
        validation_shapes={chain_shape(q['tree']) for q in jsonlines(HERE/'panels/validation/tasks.jsonl.gz')
                           if q['cohort']=='chain'}
    taken={g:[] for g in GROUPS};counts=Counter();errors=Counter();next_block=Counter();issued=Counter()
    waiting={g:{} for g in GROUPS};writing={};validating={}
    def file(g,j):return HERE/'author-cache'/'verified'/split/g/f'{j:05}.gz'
    def admit(group,out):
        errors.update(out['bad'])
        for unit in out['units']:
            if counts[group]>=goals[group]:break
            sigs={signature(q['task']) for q,_ in unit}
            if len(sigs)!=len(unit) or sigs&words:
                errors['duplicate normalized wording']+=1;continue
            if group=='chain':
                observed=set.union(*(paths(q['tree']) for q,_ in unit))
                if not observed&set(map(tuple,DESIGN['chains']['held'][split])):continue
                if any(chain_shape(q['tree']) in validation_shapes for q,_ in unit):
                    errors['chain formula already present on validation']+=1
                    continue
            taken[group].extend(unit);words.update(sigs);counts[group]+=len(unit)
    with ThreadPoolExecutor(11) as writers,ProcessPoolExecutor(4,mp_context=mp.get_context('fork')) as validators:
        while any(counts[g]<goals[g] for g in GROUPS):
            for fut in [f for f in writing if f.done()]:
                g,j=writing.pop(fut)
                try:raw=fut.result()
                except (KeyError,ValueError,TypeError,IndexError) as exc:raw=dict(units=[],bad={str(exc)[:120]:1})
                validating[validators.submit(verify,raw)]=(g,j)
            for fut in [f for f in validating if f.done()]:
                g,j=validating.pop(fut);v=fut.result();packed(file(g,j),[v]);waiting[g][j]=v
            for g in GROUPS:
                while next_block[g] in waiting[g]:
                    admit(g,waiting[g].pop(next_block[g]));next_block[g]+=1
            while len(writing)<11 and len(validating)<18:
                options=[g for g in GROUPS if counts[g]<goals[g] and issued[g]-next_block[g]<7]
                if not options:break
                g=min(options,key=lambda g:(counts[g]+4*(issued[g]-next_block[g]))/goals[g])
                j=issued[g];issued[g]+=1
                if file(g,j).is_file():waiting[g][j]=next(jsonlines(file(g,j)))
                else:writing[writers.submit(authors.block,split,g,j,DESIGN['chains'])]=(g,j)
            save(HERE/'author-status.json',dict(split=split,counts=dict(counts),rejections=errors.most_common(6),updated=time.time()))
            if writing or validating:wait([*writing,*validating],timeout=3,return_when=FIRST_COMPLETED)
    rows=sum((taken[g] for g in GROUPS),[])
    assert dict(counts)==goals and len(rows)==sum(goals.values())
    rng('kt25-present',split).shuffle(rows)
    a=folder/'tasks.jsonl.gz';b=folder/'banks.jsonl.gz'
    packed(a,[q for q,_ in rows]);packed(b,[bank for _,bank in rows])
    freeze(folder/'seal.json',dict(tasks=sha(a),banks=sha(b),size=len(rows),groups=dict(counts),
        protocol=sha(HERE/'protocol.json'),design=sha(HERE/'design.json'),quantity_check=sha(HERE/'quantity-isolation.json')))

def run():
    global DESIGN,RECIPES,PREVIOUS_CHAINS
    from teacher_route import configure
    configure()
    while not (HERE/'design.json').exists():time.sleep(4)
    DESIGN=read(HERE/'design.json')
    PREVIOUS_CHAINS=set(DESIGN['excluded_chain_shapes'])
    novelty24.HERE=HERE;novelty24.HELD=DESIGN['quantity_pairs']
    seen=set(novelty24.inventory()['excluded'])
    RECIPES={s:[(l,r,a,b) for l,r,a,b in laws if all(quantity.shape(l,r,q) not in seen for q in (a,b))]
             for s,laws in novelty24.HELD.items()}
    assert all(RECIPES.values())
    authors.design=task
    words=load_training_words()
    for split in PANELS:make_panel(split,words)
    freeze(HERE/'author-complete.json',dict(panels={s:sha(HERE/'panels'/s/'seal.json') for s in PANELS},
        sources=[authors.MODELS[k][1] for k in ('ds','qwen')],unique=True,
        reserved_quantity_pairs={s:len(v) for s,v in RECIPES.items()}))
if __name__=='__main__':run()
