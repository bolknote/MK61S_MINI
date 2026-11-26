"""Reserve structural splits independently of all candidate predictions."""
from collections import Counter
from itertools import product, combinations, permutations
from study import *
import design as chains
import design24 as quantities
from isolation import minimized
from semantics import registers

TOPICS = {
    'validation': 'сортировка гальки|плетение корзин из шпона|учёт пробного тиража|изготовление войлочных стелек|укладка пробковой подложки|лаборатория сухих красок|склейка нотных тетрадей|кружок витража|мастерская шнуров|участок столового фарфора|учёт фильтров для воды|ремонт парусных мешков|цех деревянной тары|отдел проката роликов|школьная теплица|мастерская сувенирных магнитов'.split('|'),
    'closed': 'ремонт футляров для флейт|обмен семенами цветов|участок сборки дренажа|студия мраморной бумаги|наклейка корешков на папки|учёт холста для панно|стеклодувная мастерская|поставка шпуль для швей|починка кресел для зрителей|подготовка сырных форм|участок трафаретной печати|кладовая метеостанции|покрытие лестничных ступеней|тираж картонных обложек|музей корабельных моделей|архив географических атласов|изготовление упаковки для свечей|цех льняного шпагата|раскрой основы для ковриков|выставка засушенных трав|реставрация рам для зеркал|кружок гончарной росписи|пошив сумок для инструментов|сортировка проб известняка|укладка ковролина в читальне|мастерская бумажных форм|изготовление мягких подлокотников|склад оконной фурнитуры|подготовка макетов мостов|выдача полевых планшетов|заготовка плашек для паркета|мастерская картонных кукол'.split('|')}

def previous_panels():
    files = [p for d in (PRIOR, STEP, OLD) for p in sorted(d.glob('panels/*/tasks.jsonl.gz'))]
    return files + [PRIOR/'status-validation/tasks.jsonl.gz']

def chain_shape(tree):
    rr=sorted(registers(tree))
    if len(rr)<=4:return minimized([tree])
    def form(t,m):
        if isinstance(t,str):return m[t]
        if isinstance(t,dict):return 'const:'+str(t.get('constant','pi'))
        children=[form(x,m) for x in t[1:]]
        if t[0] in ('*','+'):children.sort()
        return t[0]+'('+','.join(children)+')'
    return min(form(tree,dict(zip(rr,p))) for p in permutations('abcdefghijklmno'[:len(rr)]))

def reserve():
    freeze(HERE/'protocol.json', protocol())
    used = set(map(tuple, read(PRIOR/'history.json')['triples']))
    blocked_words = set(); old_test_paths=set();old_chains=set()
    shapes = set(quantities.LAWS)
    for pairs in quantities.HELD.values():
        shapes.update(quantities.shape(l,r,q) for l,r,a,b in pairs for q in (a,b))
    for p in previous_panels():
        for q in jsonlines(p):
            if p.parent.name != 'train':
                blocked_words.add(signature(q['task']))
                old_test_paths.update(paths(q['tree']))
                if q.get('cohort')=='chain':old_chains.add(chain_shape(q['tree']))
            else:used.update(paths(q['tree']))
            if q.get('cohort') in ('applied','role','natural'):
                shapes.add(minimized([q['tree']]))
    for recipes in quantities.LAWS.values():
        for l,r,q in recipes:
            used.update(paths(quantities.formula(l,r,q,REGS[:4])))
    for v in jsonlines(SOURCE):
        used.update(paths(v['spec']))
    triples=[t for t in product(chains.UNARY+chains.BINARY,repeat=3) if len(set(t))>=2 and t not in used]
    rng('kt25-outer-paths').shuffle(triples)
    triples.sort(key=lambda t:(t in old_test_paths,len(set(t))<3))
    held={s:[] for s in PANELS}
    for fam in ('operand','scope','order','unary'):
        for s,n in [('validation',5),('closed',9)]:
            take=[t for t in triples if chains.eligible(fam,t[::-1])][:n]
            assert len(take)==n
            held[s].extend(take)
            for t in take:triples.remove(t)
    laws={}
    for s in PANELS:
        recipes=[(l,r,a,b) for l,r in product(quantities.KINDS,repeat=2)
                 for a,b in combinations(quantities.ASK[1:],2)
                 if all(2<=quantities.operations(quantities.formula(l,r,q,REGS[:4]))<=6 for q in (a,b))]
        rng('kt25-physical-holdout',s).shuffle(recipes)
        laws[s]=[]
        for l,r,a,b in recipes:
            keys={quantities.shape(l,r,q) for q in (a,b)}
            if len(keys)!=2 or keys & shapes:continue
            laws[s].append([l,r,a,b]);shapes.update(keys)
            if len(laws[s])==16:break
        assert len(laws[s])>=6
    packed(HERE/'excluded-eval-words.gz',sorted(blocked_words))
    freeze(HERE/'design.json',dict(chains={'held':held},quantity_pairs=laws,topics=TOPICS,
        excluded_words=sha(HERE/'excluded-eval-words.gz'),excluded_chain_shapes=sorted(old_chains),
        historically_evaluated_paths={s:sum(t in old_test_paths for t in ts) for s,ts in held.items()},
        source=sha(SOURCE),protocol=sha(HERE/'protocol.json')))

if __name__=='__main__':reserve()
