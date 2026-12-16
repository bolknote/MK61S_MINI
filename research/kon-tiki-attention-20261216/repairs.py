"""One-shot program repair. Only the faulty HEX and requirement reach the model."""
from collections import Counter
import multiprocessing as mp
import os

import panels as p

# Equal arity. Skip macro operands and modify just one executable byte.
REPLACE={0x10:0x11,0x11:0x10,0x12:0x13,0x13:0x12,0x1c:0x1d,0x1d:0x1c,0x21:0x22,0x22:0x21}
GROUPS=('chain','ordinary','applied','role')
COUNT=48

def pick():
    rows,_=p.ev.load_panel("old_broad")
    engine=p.init('setun',0)
    totals=Counter()
    result={}
    fixtures=[]
    for i in sorted(rows,key=lambda key:p.ev.digest(key.encode())):
        row,bank=rows[i]
        g=row['cohort']
        if totals[g]==COUNT:
            continue
        code=bytearray.fromhex(row['reference_code'])
        if 255 in code:
            continue
        where=next((k for k in reversed(range(len(code))) if code[k] in REPLACE),None)
        if where is None:
            continue
        assert p.runtime.audit(engine,row['angle'],row['reference_code'],bank)['passed']==64
        code[where]=REPLACE[code[where]]
        broken=code.hex(' ').upper()
        before=p.runtime.audit(engine,row['angle'],broken,bank)['passed']
        if before==64:
            continue
        text=row['task']+' Исправь ошибку в программе HEX '+broken+'.'
        if len(text.encode())>=510:
            continue
        result[i]=dict(row,task=text),bank
        fixtures.append(dict(id=i,broken=broken,passed=before))
        totals[g]+=1
    assert totals==Counter({g:COUNT for g in GROUPS}),totals
    p.packed(p.ROOT/"repairs.jsonl.gz",fixtures)
    return result

if __name__=="__main__":
    assert os.environ.get("KT_NATIVE")=="vnni"
    p.ev.TABLE=pick()
    keys=sorted(p.ev.TABLE,key=lambda i:(p.ev.TABLE[i][0]['angle'],p.ev.TABLE[i][0]['task']))
    summaries={}
    for name in p.PARENTS_ONLY+p.ARMS:
        base={q['id']:q for q in p.jsonlines(p.ROOT/'old_broad'/(name+'-f32')/'predictions.jsonl.gz')}
        with mp.get_context('fork').Pool(24,initializer=p.init,initargs=(name,0)) as pool:
            rows=pool.map(p.ev.predict,keys,chunksize=4)
        counts=Counter(q['cohort'] for q in rows if q['correct'])
        summaries[name]=dict(correct=sum(counts.values()),groups=counts,total=len(rows),
            original=sum(base[q["id"]]["correct"] for q in rows),
            same=sum(base[q["id"]]["code"]==q["code"] for q in rows),
            max_context=max(q["prompt"]+q["output"] for q in rows))
        p.packed(p.ROOT/(name+'-repair.jsonl.gz'),rows)
        print(name,summaries[name],flush=True)
    p.save(p.ROOT/'repairs.json',summaries)
