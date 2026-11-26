"""Independent Russian supervision. Gold expressions are chosen before DeepSeek sees them."""
from balance_settings import *
from itertools import combinations
import authors
import design24 as quantity
from semantics import text
from teacher_route import configure

TOPICS='пекарня у вокзала|домашний бюджет|прокат велосипедов|пригородный автобус|счётчик воды|ремонт на кухне|поход выходного дня|касса кафе|магазин тканей|фермерский рынок|домашняя мастерская|учёт напитков|расход корма|зарядка самокатов|печать фотографий|ремонт теннисных сеток|доставка цветов|садовый кооператив|заказ продуктов|комната школьного кружка|прачечная самообслуживания|переезд в квартиру|репетиция оркестра|туристическая база'.split('|')
ORDINARY=[
    ('+', 'Две независимые части, требуется их сумма.'),
    ('-', 'Было первое количество, часть израсходовали, требуется остаток.'),
    ('*', 'Количество одинаковых покупок и цена одной, требуется стоимость.'),
    ('/', 'Полная величина и количество равных частей, требуется величина одной части.'),
    ('sum_cost','К общей плате за несколько одинаковых единиц добавляется единый сбор.'),
    ('per_unit','Из первоначального запаса вычли расход, остаток делят поровну.'),
    ('left','Из исходного бюджета вычитают полную стоимость нескольких одинаковых вещей.'),
    ('two_legs','Два последовательных отрезка пути и одно общее время, требуется средняя скорость.'),
    ('gap','Два независимых показания, требуется модуль разницы.'),
    ('three','Учти три независимых вклада в общий итог.')]
def ordinary(i,r,topic):
    a,b,c,d=r.sample(REGS,4)
    kind,brief=r.choice(ORDINARY)
    formulas={'sum_cost':['+',['*',a,b],c],'per_unit':['/',['-',a,b],c],
              'left':['-',a,['*',b,c]],'two_legs':['/',['+',a,b],c],
              'gap':['abs',['-',a,b]],'three':['+',['+',a,b],c]}
    tree=formulas.get(kind,[kind,a,b])
    from semantics import registers
    types={k:'positive' for k in sorted(registers(tree))}
    if kind in ('/','sum_cost','*'):types[b]='countpos'
    if kind=='per_unit':types[c]='countpos'
    if kind=='left':types[b]='countpos'
    store=r.choice(['X','X','X',d])
    return [dict(tree=tree,store=store,types=types,relations=[[a,'>',b]] if kind in ('-','per_unit') else [],
        topic=topic,angle=r.choice(ANGLES),side=0,brief=brief+' Придумай подходящую бытовую ситуацию, конкретные единицы и короткий вопрос своими словами. Можно сменить тему ради смысла.',ask='')]
def task(group,i):
    r=rng('nov26-teaching',group,i);topic=r.choice(TOPICS)
    if group=='ordinary':unit=ordinary(i,r,topic)
    else:
        laws=sorted(quantity.LAWS)
        while True:
            law=r.choice(laws);l,v,k=r.choice(quantity.LAWS[law])
            alt=[a for a in quantity.ASK if quantity.shape(l,v,a) in quantity.LAWS and quantity.shape(l,v,a)!=law]
            if group!='role' or alt:break
        asks=[k,r.choice(alt)] if group=='role' else [k]
        unit=quantity.quantity('train',group,5600000+i,(l,v),asks,topic)
    pair=f'KTR26-train-{group}-{i:07d}'
    for q in unit:q.update(pair=pair,id=pair+'-'+str(q['side']),cohort='known_formula',training_group=group)
    return unit

def setup():
    configure()
    authors.CACHE=HERE/'course-cache'
    authors.MODELS['ds']=('http://127.0.0.1:19586',authors.MODELS['ds'][1])
    authors.MODELS['qwen']=('http://127.0.0.1:8000',authors.MODELS['qwen'][1])

def draft(group,block):
    n=4 if group=='role' else 8
    units=[task(group,i) for i in range(n*block,n*(block+1))]
    prompts=[]
    for j,unit in enumerate(units):
        for q in unit:
            label=f"{j}-{q['side']}";q['label']=label
            prompts.append(dict(id=label,тип=group,пара=str(j) if group=='role' else '',сюжет=q['topic'],
                описание=q['brief'],вопрос=q['ask'],режим=q['angle'],результат=q['store'],
                типы=q['types'],формула_для_автора=text(q['tree'])))
    out=authors.ask('ds',authors.WRITE,prompts,authors.WR,.76)
    for u in units:
        for q in u:
            q['task']=out.get(q['label'],{}).get('task','').strip()
            q['author']=authors.MODELS['ds'][1];q['reviews_raw']=[]
    for k in range(len(units[0])):
        rows=[u[k] for u in units];rng('nov26-blind',group,block,k).shuffle(rows)
        items=[{'id':str(j),'условие':q['task'],'режим':q['angle']} for j,q in enumerate(rows)]
        ans=authors.ask('qwen',authors.REVIEW,items,authors.RV,0.)
        for j,q in enumerate(rows):q['reviews_raw']=[[authors.MODELS['qwen'][1],ans.get(str(j),{})]]
    return dict(units=units,bad={})
