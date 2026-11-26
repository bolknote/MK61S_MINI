"""Construct quantity problems from two independent observations and a question."""
import itertools
from collections import defaultdict
from functools import lru_cache
from settings24 import *
from semantics import registers
from isolation import minimized
import design as previous

KINDS=('single','add','sub','mul','div','gap','double','remainder')
ASK=('first','sum','minus','gap','ratio','share','relative','balance')
UNITS=(('масса','массы','массу','кг'),('длина','длины','длину','м'),
       ('стоимость','стоимости','стоимость','руб'),('площадь','площади','площадь','м²'))
CONTEXT={
 'train':'раскрой бязи|отправка керамики|учёт пробных образцов|работа переплётчика|комплектование заказов|обработка пробок|резка картона|изготовление лекал|склад красильни|мастерская мозаики|учёт упаковки|приёмка материалов'.split('|'),
 'validation':'фестиваль бумажных змеев|участок фрезерования|мастерская декупажа|склад садовых сеток|сборка декораций теневого театра|изготовление штор|реставрация глобуса|стенд велотрубок|пошив спасательных жилетов|изготовление сит|модельная железная дорога|замена обивки|поставка подложек для витрин|выставка оригами|обработка образцов сланца|раскрой шумозащитной ткани'.split('|'),
 'closed':'архив киноплёнки|изготовление ракеток|пошив чехлов для арф|починка ирригационных лент|столярная артель|механизм часов с боем|изготовление плетней|склад канцелярских папок|пошив воздушного рукава|учёт проб шерсти|участок сборки жалюзи|кружок макетирования|поставка керамического волокна|центральная костюмерная|музей наборного шрифта|изготовление поплавков|отбор древесных проб|склейка защитных экранов|раскрой малярного холста|школьная обсерватория|студия тканевой печати|склад пчеловодного инвентаря|учёт пломбировочных лент|мастерская театральной обуви|ремонт боулинговых дорожек|переработка агроволокна|учёт музыкальных струн|сборка рам для карт|приёмка облицовочного камня|строительство велонавеса|лаборатория сыпучих материалов|производство каменных бусин'.split('|')}
def part(k,a,b):
    return {'single':a,'add':['+',a,b],'sub':['-',a,b],'mul':['*',a,b],
            'div':['/',a,b],'gap':['abs',['-',a,b]],'double':['+',a,a],
            'remainder':['-',a,['/',a,b]]}[k]
def formula(l,r,question,rr):
    a=part(l,*rr[:2]);b=part(r,*rr[2:4])
    return dict(first=a,sum=['+',a,b],minus=['-',a,b],gap=['abs',['-',a,b]],
                ratio=['/',a,b],share=['/',a,['+',a,b]],relative=['/',['-',a,b],b],
                balance=['/',['-',a,b],['+',a,b]])[question]
@lru_cache(None)
def shape(l,r,q):
    return minimized([formula(l,r,q,REGS[:4])])
def operations(t):
    return 0 if not isinstance(t,list) else 1+sum(map(operations,t[1:]))
def lawbook():
    catalog=defaultdict(list)
    for l,r,q in itertools.product(KINDS,KINDS,ASK):
        catalog[shape(l,r,q)].append((l,r,q))
    # Hold out entire individual expression shapes for pairs of physical questions.
    # A held pair always shares facts and changes the requested relation.
    assigned=set();held={}
    for split in ('validation','closed'):
        choices=[(l,r,a,b) for l,r in itertools.product(KINDS,repeat=2)
                 for a,b in itertools.combinations(ASK[1:],2)
                 if all(2<=operations(formula(l,r,q,REGS[:4]))<=6 for q in (a,b))]
        rng('kt24-hold-law',split).shuffle(choices);held[split]=[]
        for l,r,a,b in choices:
            keys={shape(l,r,a),shape(l,r,b)}
            if len(keys)!=2 or keys&assigned:continue
            held[split].append((l,r,a,b));assigned.update(keys)
            if len(held[split])==16:break
        assert len(held[split])==16
    groups=defaultdict(list)
    for k,recipes in sorted(catalog.items()):
        if k in assigned:continue
        l,r,q=recipes[0];n=operations(formula(l,r,q,REGS[:4]))
        if 1<=n<=5:groups[n].append(k)
    chosen=[]
    for n,items in sorted(groups.items()):
        rng('kt24-train-depth',n).shuffle(items)
    # Retain shallow subproblems and distribute the rest over deeper trees.
    while len(chosen)<96:
        before=len(chosen)
        for n in sorted(groups):
            if groups[n] and len(chosen)<96:chosen.append(groups[n].pop())
        assert len(chosen)>before
    sources={k:catalog[k] for k in chosen}
    return sources,held
LAWS,HELD=lawbook()
def observations(k,a,b,unit,r):
    nom,gen,acc,s=unit
    phrases={
        'single':[f'{nom} целиком составляет {a} {s}',f'известна полная {nom} — {a} {s}'],
        'add':[f'соединили две части по {a} и {b} {s}',f'учитываются вместе два фрагмента, {a} {s} и {b} {s}'],
        'sub':[f'было {a} {s}, затем убрали часть в {b} {s}',f'из исходных {a} {s} исключили {b} {s}'],
        'mul':[f'взяли {b} одинаковых элементов по {a} {s}',f'на каждый из {b} элементов приходится {a} {s}'],
        'div':[f'выделили одну из {b} равных частей общего количества в {a} {s}',f'при равном делении {a} {s} на {b} частей взяли одну'],
        'gap':[f'величину определили как модуль расхождения двух замеров в {a} и {b} {s}',f'за {acc} приняли абсолютную разницу показаний {b} и {a} {s}'],
        'double':[f'учитываются два одинаковых элемента по {a} {s}',f'соединили две равные части по {a} {s} каждая'],
        'remainder':[f'из {a} {s} убрали одну из {b} равных долей, остальные оставили',f'было {a} {s}; после деления на {b} равных частей отделили одну и учитывают оставшееся']}
    return r.choice(phrases[k])
def words(q,unit,r):
    n,g,a,_=unit
    options={'first':[f'Определи {a} первой партии.',f'Сколько составляет {n} первой партии?'],
        'sum':[f'Какова общая {n} обеих партий?',f'Найди суммарную {a} по двум партиям.'],
        'minus':[f'На сколько {n} первой партии превышает вторую? Сохрани знак разницы.',f'Вычисли отклонение {g} первой партии от второй со знаком.'],
        'gap':[f'Каков модуль разницы между значениями {g} партий?',f'На сколько различается {n} двух партий по абсолютной величине?'],
        'ratio':[f'Чему равно отношение {g} первой партии к {g} второй?',f'Какую часть от {g} второй партии составляет первая? Ответ в долях единицы.'],
        'share':[f'Какова доля первой партии в общей величине {g}? Ответ в долях единицы.',f'Найди долю {g} первой партии в сумме по обеим, в долях единицы.'],
        'relative':[f'Найди относительное изменение {g} при переходе от второй партии к первой, за базу возьми вторую. Ответ со знаком в долях единицы.',f'Каково отклонение {g} первой партии от второй в долях {g} второй? Учитывай знак.'],
        'balance':[f'Какую долю общей {g} составляет превышение первой партии над второй? Сохрани знак.',f'Вырази разность {g} первой и второй партий в долях их суммарной {g}.']}
    return r.choice(options[q])
def quantity(split,group,index,recipe,questions,topic=None):
    r=rng('kt24-bind',split,group,index);rr=r.sample(REGS,5)
    l,v=recipe;unit=r.choice(UNITS);store=r.choice(['X','X',rr[4]]);angle=r.choice(ANGLES)
    topic=topic or r.choice(CONTEXT[split]);facts=[]
    types={};rels=[]
    for j,(k,which) in enumerate(((l,'первой'),(v,'второй'))):
        a,b=rr[2*j:2*j+2];types[a]='positive'
        if k not in ('single','double'):types[b]='countpos' if k in ('mul','div','remainder') else 'positive'
        if k=='sub':rels.append([a,'>',b])
        if k=='remainder':rels.append([b,'>','1'])
        facts.append('Для '+which+' партии '+observations(k,a,b,unit,r)+'.')
    r.shuffle(facts);base=f'Участок «{topic}». '+' '.join(facts)
    dest=r.choice(['Покажи результат на экране.','Оставь ответ в X.']) if store=='X' else r.choice([f'Сохрани ответ в {store}.',f'Запиши результат в регистр {store}.'])
    pair=f'KT24-{split}-{group}-{index:06d}';records=[]
    for side,q in enumerate(questions):
        tree=formula(l,v,q,rr)
        records.append(dict(id=pair+f'-{side}',pair=pair,side=side,cohort=group,angle=angle,topic=topic,family=topic,
            tree=tree,store=store,types=types,relations=rels,task=base+' '+words(q,unit,r)+' '+dest,
            brief=base,ask=words(q,unit,r),law=shape(l,v,q)))
    return records
def train_unit(shard,idx):
    keys=list(LAWS);key=keys[idx%len(keys)]
    idx2=shard*len(keys)*BINDINGS+idx;r=rng('kt24-recipe',idx2)
    l,v,q=r.choice(LAWS[key]);others=[k for k in ASK if shape(l,v,k) in LAWS and shape(l,v,k)!=key]
    return quantity('train','natural',idx2,(l,v),[q]+([r.choice(others)] if others else []))
def panel_design(split,group,i,policy):
    r=rng('kt24-unseen',split,group,i);rr=r.sample(REGS,8);topic=r.choice(CONTEXT[split])
    if group in ('applied','role'):
        l,v,a,b=HELD[split][i%len(HELD[split])]
        return quantity(split,group,i,(l,v),[a,b] if group=='role' else [r.choice([a,b])],topic)
    pair=f'KT24-{split}-{group}-{i:06d}';angle=r.choice(ANGLES);store=r.choice(['X','X',rr[7]])
    if group=='chain':
        trees,angle,law=previous.chain(split,i,rr,r,policy);types={v:'real' for t in trees for v in registers(t)}
        brief='Чистая математическая цепочка. Чётко передай порядок и область операций.'
    else:
        trees=[None];law='free';types={v:'positive' for v in rr[:r.choice([2,3,3,4])]}
        brief='Сам придумай простой бытовой или рабочий вопрос и определённое вычисление из одной–четырёх операций. Формулируй свободно, как обычный русскоязычный пользователь.'
    return [dict(id=pair+f'-{j}',pair=pair,side=j,cohort=group,tree=t,angle=angle,store=store,topic=topic,
                 family=pair if group=='chain' else topic,types=types,relations=[],brief=brief,ask='',law=law) for j,t in enumerate(trees)]
def make_policy():
    used=set(map(tuple,read(PRIOR/'history.json')['triples']))
    for d in (STEP,PRIOR):
        for f in (d/'panels').glob('*/tasks.jsonl.gz'):
            for q in jsonlines(f):used.update(paths(q['tree']))
    for recipes in LAWS.values():
        for l,r,q in recipes:used.update(paths(formula(l,r,q,REGS[:4])))
    triples=[t for t in itertools.product(previous.UNARY+previous.BINARY,repeat=3) if len(set(t))==3 and t not in used]
    rng('kt24-unused-paths').shuffle(triples);held={'validation':[],'closed':[]}
    for fam in ('operand','scope','order','unary'):
        for split,n in [('validation',5),('closed',9)]:
            keys=[t for t in triples if previous.eligible(fam,t[::-1])][:n];assert len(keys)==n
            held[split].extend(keys)
            for t in keys:triples.remove(t)
    return {'held':held}

