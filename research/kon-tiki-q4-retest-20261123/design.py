import itertools
from paths import *
from semantics import UNARY,BINARY,numeric,registers,text
FAMS=('order','scope','operand','unary')
SEED=2611230917
def eligible(fam,ops):
    if fam=='order':return [i for i in range(len(ops)-1) if ops[i]!=ops[i+1] and ops[i] in UNARY and ops[i+1] in UNARY]
    if fam=='scope':return [i for i in range(len(ops)-1) if (ops[i] in UNARY)!=(ops[i+1] in UNARY)]
    if fam=='operand':return [i for i,o in enumerate(ops) if o in ('-','/')]
    return [i for i,o in enumerate(ops) if o in UNARY]
def policy():
    old=read(ROOT/'history.json');used={tuple(s) for s in old['triples']}
    triples=[x for x in itertools.product((*UNARY,*BINARY),repeat=3) if x not in used and len(set(x))==3]
    r=rng(SEED,'held-operators');r.shuffle(triples);reserved=set();part={s:[] for s in QUOTAS}
    # Give scarce operand reversals their share across all splits first.
    for f in ('operand','scope','order','unary'):
        for s,k in [('quick',6),('selection',11),('closed',20)]:
            choice=[t for t in triples if t not in reserved and eligible(f,t[::-1])][:k]
            assert len(choice)==k,(s,f,len(choice))
            reserved.update(choice);part[s].extend(choice)
    return dict(held=part,unique_training_word_hashes=old['words'],training_triples=len(used),training_files=old['counts'],seed=SEED)
TOPICS={
'quick': ['инструментальная мастерская','кольцевая трамвайная линия','автобиблиотека','выставка минералов','медная гравюра','прокат лыж','разлив масла','надувная лодка','журавлиный питомник','переправа на пароме','изготовление бумажных фонарей','участок велодорожки','сушка чая','пошив тентов','заготовка перьев','прокат коньков','водомерный пост','зал керамики','лоток для рассады','сцена кукольного театра','починка обуви','полив розария','заводская проходная','упаковка лент'],
'selection':['вагон фуникулёра','площадка для керлинга','тканый ковёр','оборудование кинопроката','труба водосброса','отливка колокола','посадка кедров','буксировка плота','радиозонд','лаборатория мозаики','штамповка значков','разметка беговой дорожки','доставка льда','прокат каяков','обжиг фарфора','подъём декораций','переплёт атласов','стеллаж фонотеки','стрельбище для биатлона','сортировка маркированных бутылок','заправка снегохода','метеобудка','изготовление гармошек','бухта шнура','полив черенков','упаковка театральных программок','ферма мидий','пункт зарядки велосипедов','окраска перил','сырохранилище','лотки с пробирками','переоборудование вагона'],
'closed':['плавучий понтон','реставрация витража','канатная люлька','рассадник папоротников','ковроткацкий станок','акустический экран','трамвайное депо','деревянная купель','гидропонный стеллаж','аквариум для медуз','рольганг типографии','кружевная кайма','ночная смена маяка','перепись пеликанов','учёт багажа в порту','свайная причальная стенка','пекарня при музее','слесарный верстак','клей для афиш','ремонт декораций планетария','плетёная корзина','кассеты для диапозитивов','привод телескопа','вентиляция тоннеля','механизм музыкальной шкатулки','склад клюшек','кольца для маркировки птиц','размотка изоляционной ленты','ледовая дорога','упаковка нотных тетрадей','приёмка бочек','сушилка для яблок','полярная экспедиция','производство речных буёв','пошив парусов','зал кукольной анимации','лаборатория красителей','сортировка пряжи','киноэкран под открытым небом','запас глины для гончара','опоры висячего моста','платформа аэростата','прокат туристических горелок','линейки для раскроя','пункт сбора стеклотары','светильники для оранжереи','монтаж выставочных рам','мастерская деревянных ложек']}
# Register bindings, two questions from the same story, formula, physical input type.
LAWS=[
 ('исходный запас A, поступление B, расход C','сколько осталось','A+B-C','сколько было перед расходом','A+B','positive positive positive','C<=A'),
 ('количество групп A, количество единиц в каждой B, ещё C отдельных единиц','сколько единиц вместе','A*B+C','сколько единиц только в группах','A*B','countpos countpos count',''),
 ('два участка длиной A и B, время всего пути C','средняя скорость','(A+B)/C','полная длина пути','A+B','positive positive positive',''),
 ('норма на единицу A, объём работ B, уже расходовано C','сколько ещё требуется на запланированный объём','A*B-C','сколько требуется на весь объём','A*B','positive countpos positive','C<A'),
 ('объём одной партии A, её цена B, бюджет C','сколько стоит единица объёма','B/A','какой объём доступен на бюджет при пропорциональной цене','C*A/B','positive positive positive',''),
 ('размер по одной стороне A, по другой B, количество одинаковых прямоугольников C','их общая площадь','A*B*C','площадь одного прямоугольника','A*B','positive positive countpos',''),
 ('две длительности A и B в одинаковых единицах, всего повторов C','общая длительность повторов обоих этапов','(A+B)*C','длительность одного полного повтора','A+B','positive positive countpos',''),
 ('путь A, доступное время B, время остановок C','необходимая скорость во время движения','A/(B-C)','сколько времени займёт движение без остановок','B-C','positive positive positive','C<B'),
 ('начальное показание A, конечное B, число равных интервалов C','изменение за один интервал','(B-A)/C','изменение за всё время','B-A','real real countpos',''),
 ('масса тары A, масса наполненной тары B, количество одинаковых мест C','масса содержимого всех мест','(B-A)*C','масса содержимого одного места','B-A','positive positive countpos','B>A'),
 ('две скорости выдачи A и B, время одновременной работы C','общая выдача за всё время','(A+B)*C','сколько за это время выдаст только первый источник','A*C','positive positive positive',''),
 ('первоначальная плановая величина A, её фактическая доля B процентов, число равных получателей C','сколько приходится на одного получателя','A*B/(100*C)','сколько приходится на всех','A*B/100','positive percent countpos',''),
 ('цена единицы A, количество B, фиксированная плата C','полная сумма с фиксированной платой','A*B+C','средняя сумма с платой в расчёте на единицу','(A*B+C)/B','positive countpos nonnegative',''),
 ('масса сырья A, масса отходов B, количество равных порций C','масса одной годной порции','(A-B)/C','полная масса годной части','A-B','positive nonnegative countpos','B<A'),
 ('два показания A и B, контрольная норма C','отклонение среднего от нормы со знаком','(A+B)/2-C','насколько показания отличаются друг от друга по модулю','abs(A-B)','real real real',''),
 ('общий объём A, скорость наполнения B, начальный остаток C','время до наполнения','(A-C)/B','какой объём осталось заполнить','A-C','positive positive nonnegative','C<A'),
 ('масса первой части A, второй B, длина всего материала C','масса на единицу длины','(A+B)/C','длина, приходящаяся на единицу массы','C/(A+B)','positive positive positive',''),
 ('выход за один оборот A, частота вращения B, длительность работы C','выход за указанное время','A*B*C','число оборотов за указанное время','B*C','positive positive positive',''),
 ('количество полных изделий A, время изготовления партии B, время новой смены C','производительность в единицах за единицу времени','A/B','расчётный выпуск за новую смену без округления','A*C/B','countpos positive positive',''),
 ('план A, фактический результат B, равные рабочие интервалы C','среднее превышение плана на интервал со знаком','(B-A)/C','фактический результат за один интервал','B/C','positive positive countpos',''),
]
def bind(expr,rr):
    return re.sub(r'\b[ABC]\b',lambda m:rr[ord(m[0])-65],expr)
def tree(base,seq):
    out=base
    for op,v,flip in seq:out=[op,out] if op in UNARY else ([op,v,out] if flip else [op,out,v])
    return out
def chain(s,i,rr,r,policy):
    f=FAMS[i%4];hold={k:{tuple(t) for t in v} for k,v in policy['held'].items()};others=set.union(*(ts for k,ts in hold.items() if k!=s))
    pool=sorted(t for t in hold[s] if eligible(f,t[::-1]))
    for _ in range(400):
        ops=list(reversed(r.choice(pool)))
        if r.random()<.33:ops.append(r.choice(UNARY+BINARY))
        j=r.choice(eligible(f,ops));seq=[(o,rr[n+1],r.randrange(2)) for n,o in enumerate(ops)]
        other=seq[:]
        if f in ('scope','order'):other[j:j+2]=reversed(other[j:j+2])
        elif f=='operand':
            o,v,flip=other[j];other[j]=(o,v,1-flip)
        elif r.random()<.55:del other[j]
        else:o,v,flip=other[j];other[j]=(r.choice([k for k in UNARY if k!=o]),v,flip)
        ts=[tree(rr[0],v) for v in (seq,other)];hs=paths(ts[0])|paths(ts[1])
        if hs&others or not hs&hold[s]:continue
        # Screen constant or algebraically identical contrasts before asking an author.
        vals=[];angle=r.choice(ANGLES);factor={'DEG':math.pi/180,'GRAD':math.pi/200,'RAD':1.}[angle]
        for k in range(40):
            x=[r.randrange(-210,211)/8 for _ in range(16)]
            try:u=[numeric(t,x,factor) for t in ts]
            except (ValueError,ArithmeticError):continue
            vals.append(u)
        if len(vals)<3 or min(len({round(v[j],6) for v in vals}) for j in (0,1))<2 or sum(not math.isclose(u,v,abs_tol=3e-5,rel_tol=1e-5) for u,v in vals)<3:continue
        return ts,angle,f
    raise ValueError('no usable chain for '+str(i))
import math
from semantics import parse
def design(s,g,i,pol):
    r=rng(SEED,s,g,i);rr=r.sample(REGS,7);pair=f'K23-{s}-{g}-{i:05d}';store=r.choice(['X','X',rr[6]])
    angle=r.choice(ANGLES);topic=r.choice(TOPICS[s])
    if g=='chain':
        ts,angle,law=chain(s,i,rr,r,pol);decl='Чистая математика. Исходные регистры допускают вещественные числа, где выражение определено.'
        ds={k:'real' for k in set().union(*(registers(t) for t in ts))};rels=[];ask=['','']
    elif g in ('role','applied'):
        row=LAWS[(i+({'quick':1,'selection':7,'closed':3}[s])+(0 if g=='role' else 9))%len(LAWS)]
        desc,qa,fa,qb,fb,ty,conditions=row;decl=bind(desc,rr);ds=dict(zip(rr[:3],ty.split()))
        rels=relations(bind(conditions,rr),list(ds));law='law'+str(LAWS.index(row))
        ts=[parse(bind(fa,rr)),parse(bind(fb,rr))];ask=[qa,qb]
        if g=='applied':
            side=r.randrange(2);ts=[ts[side]];ask=[ask[side]]
    else:
        n=r.choice([2,2,3,3,3,4]);ds={k:r.choice(['positive','positive','countpos','real']) for k in rr[:n]}
        decl='Автор сам выбирает физический смысл величин и однозначный вопрос. Одна–четыре операции. Модель не получает формулу.'
        ts=[None];ask=[''];rels=[];law='independent'
    records=[]
    for j,t in enumerate(ts):
        records.append(dict(id=pair+f'-{j}',pair=pair,side=j,cohort=g,law=law,angle=angle,topic=topic,store=store,tree=t,types=ds,relations=rels,
                            brief=decl,ask=ask[j],family=pair if g=='chain' else topic))
    return records
from semantics import relations
