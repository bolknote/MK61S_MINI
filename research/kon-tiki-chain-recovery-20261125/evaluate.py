"""Compare first programs on fresh native panels, exposing only validation before selection."""
from collections import defaultdict
from functools import lru_cache
import json, os, tempfile, time
from study import *
import measure24 as native
import pack
from paired import paired

def tag(rep,arm,h):
    return f's{rep}-{arm}-{h:02}'

def export(name):
    seed,arm,h=name.split('-')
    rep=int(seed[1:]);dest=HERE/'models'/(name+'.mka');dest.parent.mkdir(exist_ok=True)
    if arm in ('parent','old'):
        src=model_path(rep,'parent' if arm=='parent' else h)
        if arm=='parent':expected=read(STEP/'backup-and-export-parity.json')[f's{rep}-pairs-192000']['native']
        else:expected=read(src.with_suffix('.json'))['model']
        if not dest.exists():dest.symlink_to(src)
        assert sha(dest)==expected
        return dest
    assert arm in ARMS and int(h) in HOURS
    source=HERE/'runs'/f's{rep}-{arm}'/f'h{h}'
    manifest=read(source/'manifest.json')
    assert sha(source/'model.mkqb')==manifest['packet'] and sha(source/'trainable.safetensors')==manifest['master']
    info=dest.with_suffix('.json')
    if info.is_file():
        rc=read(info);assert rc['packet']==manifest['packet'] and rc['model']==sha(dest)
        return dest
    with tempfile.TemporaryDirectory(dir=HERE) as temp:
        work=Path(temp);link=work/'runs'/f's{rep}-direct'/'pass-1';link.parent.mkdir(parents=True);link.symlink_to(source)
        original=pack.WORK
        try:
            pack.WORK=work;result=pack.model_for(f's{rep}-direct-1')
            atomic(dest,result.read_bytes());freeze(info,read(result.with_suffix('.json')))
        finally:pack.WORK=original
    return dest

@lru_cache(None)
def predicted(split,name):
    return native.predictions(split,name)

def counts(ids,base,now):
    return dict(size=len(ids),was=sum(base[i] for i in ids),now=sum(now[i] for i in ids),
                retained=sum(base[i] and now[i] for i in ids),gained=sum(not base[i] and now[i] for i in ids),
                lost=sum(base[i] and not now[i] for i in ids))

def retention(split,rep,name,rows):
    parent=predicted(split,tag(rep,'parent',0));six=predicted(split,tag(rep,'old',6));cur=predicted(split,name)
    groups={g:[i for i,(q,_) in rows.items() if q['cohort']==g] for g in GROUPS}
    assert set(parent)==set(six)==set(cur)==set(rows)
    lost=[i for i in groups['chain'] if parent[i] and not six[i]]
    gained=[i for i in groups['applied'] if six[i] and not parent[i]]
    return dict(lost_chains=len(lost),restored_chains=sum(cur[i] for i in lost),gained_applied=len(gained),
        kept_gained_applied=sum(cur[i] for i in gained),groups={g:counts(keys,six,cur) for g,keys in groups.items()})

def grade(split,h,sets):
    results={}
    for rep in (1,2):
        a=sets[tag(rep,'plain',h)];b=sets[tag(rep,'recover',h)]
        groups=b['groups'];applied=groups['applied'];other=a['groups']['applied']
        results[rep]=dict(recovered=b['restored_chains']-a['restored_chains'],
            net_chain=groups['chain']['now']-a['groups']['chain']['now'],
            net_applied_pp=100*(applied['now']-applied['was'])/applied['size'],
            retained_applied_pp=100*(applied['retained']-other['retained'])/applied['size'])
    eligible=all(q['recovered']>0 and q['net_chain']>0 and q['net_applied_pp']>=-3 and q['retained_applied_pp']>=-3 for q in results.values())
    return dict(hour=h,eligible=eligible,replicas=results,min_chain=min(q['net_chain'] for q in results.values()),
                min_recovered=min(q['recovered'] for q in results.values()),
                min_applied_retention=min(q['retained_applied_pp'] for q in results.values()))

def ranking(row):
    return (row['eligible'],row['min_chain'],row['min_recovered'],row['min_applied_retention'],-row['hour'])

def run():
    native.HERE=HERE;native.model_for=export
    while not (HERE/'panels/validation/seal.json').is_file():time.sleep(15)
    available=[tag(r,'parent',0) for r in (1,2)]+[tag(r,'old',6) for r in (1,2)]+[tag(r,'old',24) for r in (1,2)]
    remaining=[(r,a,h) for h in HOURS for r in (1,2) for a in ARMS]
    for name in available:native.evaluate('validation',name)
    while remaining:
        for r,a,h in list(remaining):
            if not (HERE/'runs'/f's{r}-{a}'/f'h{h:02}'/'manifest.json').is_file():continue
            name=tag(r,a,h);native.evaluate('validation',name)
            available.append(name);remaining.remove((r,a,h))
            save(HERE/'evaluation-status.json',dict(split='validation',last=name,remaining=len(remaining),updated=time.time()))
        if remaining:time.sleep(20)
    rows=native.setup('validation')
    val={n:retention('validation',int(n[1]),n,rows) for n in available}
    decisions=[grade('validation',h,val) for h in HOURS];best=max(decisions,key=ranking);h=best['hour']
    freeze(HERE/'selection-lock.json',dict(selected=h if best['eligible'] else 6,compare=h,validation=decisions,
            per_model=val,protocol=sha(HERE/'protocol.json'),seal=sha(HERE/'panels/validation/seal.json')))
    while not all((HERE/p).exists() for p in ('author-complete.json','training-complete.json')):time.sleep(15)
    from audit_panels import audit
    audit()
    rows=native.setup('closed');names=[]
    for r in (1,2):
        names.extend([tag(r,'parent',0),tag(r,'old',6),tag(r,'old',24)])
        names.extend(tag(r,a,i) for i in sorted({h,24}) for a in ARMS)
    scores={n:native.evaluate('closed',n) for n in names}
    details={n:retention('closed',int(n[1]),n,rows) for n in names}
    intervals={}
    for r in (1,2):
        for i in sorted({h,24}):
            for a,b in [(tag(r,'plain',i),tag(r,'recover',i)),(tag(r,'old',6),tag(r,'recover',i)),
                        (tag(r,'old',24),tag(r,'recover',i))]:
                first,last=predicted('closed',a),predicted('closed',b)
                intervals[a+' -> '+b]={g:paired(rows,first,last,g) for g in ('total',*GROUPS)}
                subset={k:v for k,v in rows.items() if v[0]['cohort']=='chain' and predicted('closed',tag(r,'parent',0))[k] and not predicted('closed',tag(r,'old',6))[k]}
                if subset:intervals[a+' -> '+b]['regressed_chains']=paired(subset,first,last,'chain')
    verdict=grade('closed',h,details)
    freeze(HERE/'closed-results.json',dict(protocol=sha(HERE/'protocol.json'),seal=sha(HERE/'panels/closed/seal.json'),
        selection=sha(HERE/'selection-lock.json'),scores=scores,retention=details,paired=intervals,
        validation_eligible=best['eligible'],closed=verdict))
    lines=['# Восстановление цепочек Kon-Tiki 3M','',
        'Первую программу проверяли в нативном Q4 при окне 1024 на 64 входах с контролем X и всех 15 регистров. Прямой разбор отключён.','',
        '| Снимок | Цепочки /320 | Прикладные /256 | Обычные /192 | Роли /256 | Всего /1024 | Вернул цепочки родителя | Сохранил новые прикладные A06 |',
        '|---|---:|---:|---:|---:|---:|---:|---:|']
    for n in names:
        v=scores[n];d=details[n]
        lines.append(f"| {n} | {v['chain']} | {v['applied']} | {v['ordinary']} | {v['role']} | {v['total']} | {d['restored_chains']}/{d['lost_chains']} | {d['kept_gained_applied']}/{d['gained_applied']} |")
    lines+=['',f"На валидации выбран срок для сравнения {h} ч. По заранее заданному критерию допуск на валидации — {best['eligible']}, на закрытом тесте — {verdict['eligible']}.",
        'Метки 12, 18 и 24 обозначают число обновлений у исторического снимка за соответствующий час. В новых продолжениях AdamW инициализирован заново.',
        'Счётчики по одним и тем же заданиям и парные 95% интервалы по семействам сохранены в closed-results.json.']
    atomic(HERE/'REPORT.md',('\n'.join(lines)+'\n').encode())
    freeze(HERE/'complete.json',dict(closed=sha(HERE/'closed-results.json'),report=sha(HERE/'REPORT.md')))
if __name__=='__main__':run()
