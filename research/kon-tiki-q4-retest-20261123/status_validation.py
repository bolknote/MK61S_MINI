"""Independent first-seed status validation. The two-seed selection remains blinded."""
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from design import chain,eligible,FAMS
from semantics import *
from authors import CACHE,REVIEW,RV,ask
import itertools, time

SPLIT='status'
DIR=ROOT/'status-validation'
CANDIDATES=['parent-B','s1-pairs-153600','s1-transfer-153600','s1-pairs-297100','s1-transfer-293900']
PHRASES={'abs':'возьмите модуль', 'neg':'поменяйте знак', 'square':'возведите результат в квадрат',
         'sqrt':'извлеките квадратный корень','reciprocal':'замените результат обратным числом',
         'sign':'оставьте знак числа (для нуля — нуль)','frac':'оставьте дробную часть со знаком числа',
         'int':'отбросьте дробную часть в сторону нуля','cos':'найдите косинус','sin':'найдите синус',
         'atan':'возьмите арктангенс'}

def steps(t):
    if isinstance(t,str):
        return t,[]
    op=t[0]
    if len(t)==2:
        first,ops=steps(t[1]);return first,ops+[PHRASES[op]]
    left,right=t[1:]
    reverse=isinstance(right,list)
    child,reg=(right,left) if reverse else (left,right)
    assert isinstance(reg,str)
    first,ops=steps(child)
    phrase={'+':f'прибавьте {reg}', '*':f'умножьте на {reg}',
            '-':f'вычтите полученное из {reg}' if reverse else f'вычтите {reg} из текущего значения',
            '/':f'разделите {reg} на полученное число' if reverse else f'разделите полученное число на {reg}'}[op]
    return first,ops+[phrase]

def chain_text(t,idx,store):
    first,ops=steps(t)
    start=[f'Начните с {first}. ',f'Исходное число возьмите из {first}. ',
           f'Возьмите содержимое {first}. ',f'Прочитайте значение из {first}. '][idx%4]
    body=', затем '.join(ops) if idx%3==0 else ', '.join(ops[:-1])+', а после этого '+ops[-1]
    dest='Оставьте итог на экране.' if store=='X' else f'Сохраните итог в {store}.'
    return start+body[0].upper()+body[1:]+'. '+dest

def chain_pool():
    mains={tuple(t) for v in read(ROOT/'held-paths.json')['held'].values() for t in v}
    old={tuple(t) for t in read(ROOT/'history.json')['triples']}
    unseen=[t for t in itertools.product((*UNARY,*BINARY),repeat=3) if len(set(t))==3 and t not in mains|old]
    pol={'held':{'status':sorted(unseen),'reserved_main':sorted(mains)}}
    batches=[];counts=Counter();used=set()
    for i in range(500):
        fam=FAMS[i%4]
        if counts[fam]>=8:continue
        generator=rng('status-history-loss',20261123,i)
        regs=generator.sample(REGS,7);store=generator.choice(['X','X',regs[6]])
        try:
            trees,angle,contrast=chain(SPLIT,i,regs,generator,pol)
            h=paths(trees[0]) & set(unseen)
            if not h-used:continue
            types={k:'real' for k in set.union(*(registers(t) for t in trees))}
            pair=f'KH-{i:03d}'
            unit=[dict(id=pair+f'-{j}',cohort='chain',pair=pair,side=j,family=pair,law=contrast,
                       task=chain_text(t,i,store),angle=angle,types=types,relations=[],store=store,tree=t)
                  for j,t in enumerate(trees)]
            prepare(unit)
        except (ArithmeticError,ValueError):continue
        counts[fam]+=1;used.update(h);batches.append(unit)
        if all(counts[x]>=8 for x in FAMS):break
    assert min(counts.values())>=6,counts
    return batches

def ordinary_pool():
    out=[]
    for i,line in enumerate((ROOT/'status_ordinary.txt').read_text().splitlines()):
        if not line or line.startswith('#'):continue
        fields,store,cond,formula,task=line.split('|')
        tree=parse(formula);types=domain(fields,registers(tree));pair=f'KO-{i:03d}'
        unit=[dict(id=pair,cohort='ordinary',pair=pair,side=0,family=pair,law='manual',
                   task=task,angle=ANGLES[(i-1)%3],types=types,relations=relations(cond,types),store=store,tree=tree)]
        prepare(unit);out.append(unit)
    return out

def review(batch):
    request=[{'id':q['id'],'условие':q['task'],'режим':q['angle']} for q in batch]
    answers=ask('qwen',REVIEW,request,RV,0.)
    return {idx:sol for idx,sol in answers.items() if idx in {q['id'] for q in batch}}

def build():
    if (DIR/'freeze.json').exists():return
    receipt=read(ROOT/'server-completion.json')
    assert receipt['runs']['s1-pairs']['step']==297100 and receipt['runs']['s1-transfer']['step']==293900
    plan=dict(models=CANDIDATES,rows={'chain':32,'ordinary':32},chain_pair_quotas=dict.fromkeys(FAMS,4),
              fixed_before_scores=True,selects_main_checkpoints=False,second_seed_access=False,
              native_policy=sha(ROOT/'native-policy.json'),main_protocol=sha(ROOT/'protocol.json'),
              main_sources={x:sha(ROOT/x) for x in ('design.py','semantics.py','evaluate_remote.py','paired.py')},
              ordinary_source=sha(ROOT/'status_ordinary.txt'),validation_source=sha(Path(__file__)),
              screening='first valid in source order; Qwen blind second solution and gold ROM; 64 cases, 16 observed registers')
    freeze(DIR/'plan.json',plan)
    ordinary=ordinary_pool();chains=chain_pool()
    units=chains+ordinary
    inputs=[list(q) for q in ([],[],[])]
    for u in units:
        for i,q in enumerate(u):inputs[i if len(u)==2 else 2].append(q)
    batches=[]
    for j,group in enumerate(inputs):
        rng('status-blind',j).shuffle(group)
        batches.extend(group[i:i+8] for i in range(0,len(group),8))
    answers={}
    with ThreadPoolExecutor(max_workers=4) as pool:
        for b in pool.map(review,batches):answers.update(b)
    train_hash=CACHE/'training-fingerprints.jsonl.gz'
    assert sha(train_hash)==read(ROOT/'history.json')['word_hashes']
    forbidden=set(jsonlines(train_hash));counts=Counter();bad=Counter();accepted=[]
    for u in units:
        label=u[0]['law']
        if counts[label]>=(32 if label=='manual' else 4):continue
        try:
            for q in u:
                s=answers[q['id']]
                if not s.get('ok') or s['store']!=q['store']:raise ValueError('blind intent')
                expression=s['formula'].strip()
                left,sep,right=expression.partition('=')
                if sep and left.strip().upper()==q['store']:expression=right
                elif sep:raise ValueError('blind destination')
                q['reviews']=[parse(expression)]
                q['review_expression']=expression
                if signature(q['task']) in forbidden:raise ValueError('word overlap')
            prepare(u)
            if len({signature(q['task']) for q in u})!=len(u):raise ValueError('duplicate pair')
            counts[label]+=1;accepted.append(u)
            forbidden.update(signature(q['task']) for q in u)
        except (ValueError,SyntaxError,KeyError,ArithmeticError) as exc:
            bad[str(exc)[:70]]+=1
    assert counts=={'manual':32,**dict.fromkeys(FAMS,4)},(counts,bad)
    rng('status-presentation').shuffle(accepted)
    rows=[];banks=[]
    for u in accepted:
        for j,q in enumerate(u):
            x,y=make_bank(q,u[1-j] if len(u)==2 else None)
            rows.append(q);banks.append(dict(id=q['id'],inputs=x,outputs=y))
    packed(DIR/'tasks.jsonl.gz',rows);packed(DIR/'banks.jsonl.gz',banks)
    freeze(DIR/'freeze.json',dict(plan=sha(DIR/'plan.json'),tasks=sha(DIR/'tasks.jsonl.gz'),
                                  banks=sha(DIR/'banks.jsonl.gz'),rows=len(rows),valid=counts,
                                  rejected=bad,qwen='Qwen/Qwen3.8-Flash-Next-FP8',time=time.time()))
    print('Frozen',counts,bad,flush=True)

if __name__=='__main__':build()

