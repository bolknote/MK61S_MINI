"""Paired release check, conditional on the closed first-program decision. Never installs weights."""
import ctypes as C,multiprocessing as mp,sys
from collections import Counter
from step_common import *
from semantics import inputs,registers,target
from runtime import audit,library,bank_arrays,DB,UI,U8
from pack import model_for
class Result(C.Structure):
    _fields_=[(k,UI) for k in ('finished','public_passed','attempts','count','final_size','state')]+[
        ('final_code',U8*105),('versions',(U8*105)*5),('sizes',U8*5)]
def load(tag):
    global ROM,LIB
    ROM=library();LIB=C.CDLL(str(WORK/'cycle.so'));LIB.cycle_open.argtypes=[C.c_char_p]
    LIB.run_cycle.argtypes=[C.c_char_p,UI,C.POINTER(U8),UI,C.POINTER(DB),C.POINTER(DB),C.POINTER(Result)]
    assert LIB.cycle_boot()==1 and LIB.cycle_open(str(model_for(tag)).encode())==1
def problem(q,hidden):
    # The two visible examples use a separate seed and disjoint input vectors.
    rr=sorted(registers(q['tree']))
    x,_=inputs(rr,q['types'],q['relations'],q['angle'],'release-public/'+q['id'],[q['tree']])
    seen=set(map(tuple,hidden['inputs']));xs=[v for v in x if tuple(v) not in seen][:2];assert len(xs)==2
    ys=[target(q,v) for v in xs]
    gold=q['reference_code'];b=bytearray.fromhex(gold);cases=bank_arrays(hidden['inputs'],hidden['outputs'])
    assert audit(ROM,q['angle'],gold,cases)['passed']==64
    alternatives=[]
    for i,k in enumerate(b):
        if 0x60<=k<=0x6e:changes=[0x60+(k-0x60+d)%15 for d in (1,4)]
        elif k in (0x10,0x11,0x12,0x13):changes=[v for v in (0x10,0x11,0x12,0x13) if v!=k]
        elif 0x40<=k<=0x4e:changes=[0x40+(k-0x40+1)%15]
        else:continue
        for v in changes:
            alt=bytearray(b);alt[i]=v;alternatives.append(alt.hex(' ').upper())
    rng('release-mutation',q['id']).shuffle(alternatives)
    for alt in alternatives:
        if audit(ROM,q['angle'],alt,cases)['passed']<64:break
    else:raise ValueError('no discriminating mutation '+q['id'])
    return gold,alt,xs,ys,cases
def episode(item):
    q,h=item;gold,bad,xs,ys,cases=problem(q,h);out=[]
    _,xx,yy=bank_arrays(xs,ys)
    for clean,initial in [(True,gold),(False,bad)]:
        b=bytes.fromhex(initial);r=Result()
        assert LIB.run_cycle(q['task'].encode(),ANGLES.index(q['angle']),(U8*len(b))(*b),len(b),xx,yy,C.byref(r))==1
        final=bytes(r.final_code[:r.final_size]).hex(' ').upper()
        correct=audit(ROM,q['angle'],final,cases)['passed']==64
        writes=[bytes(r.versions[i][:r.sizes[i]]).hex(' ').upper() for i in range(r.count)]
        accepted=bool(r.finished and r.public_passed==2)
        out.append(dict(id=q['id'],clean=clean,initial=initial,public_bank=digest(enc([xs,ys])),final=final,correct=correct,
            accepted=accepted,false_finish=accepted and not correct,repair=not clean and correct and accepted,
            corruption=clean and not correct,wrong_write=clean and any(audit(ROM,q['angle'],v,cases)['passed']!=64 for v in writes),
            writes=writes,attempts=r.attempts,state=r.state))
    return out
def run():
    decision=read(WORK/'recommendation.json');arm=decision['advance_to_full_cycle']
    if not arm:return
    final=read(WORK/'final-scores.json');step=final['common_pass'];split=WORK/'panels/closed'
    groups={g:[] for g in GROUPS}
    for q,b in zip(jsonlines(split/'tasks.jsonl.gz'),jsonlines(split/'banks.jsonl.gz'),strict=True):
        assert q['id']==b['id'];groups[q['cohort']].append((q,b))
    records=[]
    for g,v in groups.items():rng('release-cycle-panel-v1',g).shuffle(v);records.extend(v[:32])
    freeze(WORK/'cycle-panel.json',dict(ids=[q['id'] for q,b in records],n=128,public_examples=2,hidden=64,attempt_limit=4,starts=['correct','single-field mutation'],seal=sha(WORK/'seal.json')))
    results={};pairs={}
    for rep in (1,2):
        tags=(f's{rep}-pairs-192000',f's{rep}-{arm}-{step}');tables=[]
        for tag in tags:
            p=WORK/'cycles'/tag/'episodes.jsonl.gz'
            if not p.is_file():
                with mp.get_context('fork').Pool(26,initializer=load,initargs=(tag,)) as pool:
                    rows=[x for outcomes in pool.imap(episode,records,chunksize=2) for x in outcomes]
                packed(p,rows)
            rows=list(jsonlines(p));assert len(rows)==256
            results[tag]={k:sum(r[k] for r in rows) for k in ('accepted','false_finish','corruption','wrong_write','repair')}
            tables.append({r['id']:r['repair'] for r in rows if not r['clean']})
        a,b=tables;pairs[str(rep)]=dict(retained=sum(a[i] and b[i] for i in a),lost=sum(a[i] and not b[i] for i in a),new=sum(not a[i] and b[i] for i in a))
    freeze(WORK/'cycle-report.json',dict(results=results,paired_repairs=pairs,total_per_model=256,
           meaning='false_finish is an accepted firmware completion failing the independent ROM bank',weights_installed=False))
    file=WORK/'REPORT.md';summary=['','## Полный цикл на прошивке','',
        'Каждая модель получила 128 правильных и 128 ошибочных исходных программ. Два примера были открыты исполнителю, 64 отдельных набора проверял оценщик. Ложное завершение означает, что прошивка приняла решение, которое провалило скрытую проверку.','',
        '| Модель | Принятые ложные завершения | Испорчено к концу /128 | Был ошибочный WRITE /128 | Успешные исправления /128 |','|---|---:|---:|---:|---:|']
    for tag,r in results.items():summary.append(f"| {tag} | {r['false_finish']} | {r['corruption']} | {r['wrong_write']} | {r['repair']} |")
    for rep,r in pairs.items():summary+=['',f"Зерно {rep}. Сохранено {r['retained']} родительских исправлений, потеряно {r['lost']}, добавлено {r['new']}."]
    # Keep the first-program report immutable; the full-cycle report is independently hashed.
    atomic(WORK/'CYCLE_REPORT.md',('\n'.join(summary).lstrip()+'\n').encode())
if __name__=='__main__':run()
