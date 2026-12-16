"""Fixed causal teacher-forced full-vocabulary comparisons. Runs locally with no torch."""
import ctypes as C
import argparse
import gzip
import json
import hashlib
import math
import multiprocessing as mp
from pathlib import Path
import sys

HERE=Path(__file__).resolve().parent
sys.path.insert(0,str(HERE.parent/'kon-tiki-q4-retest-20261123'))
import runtime
F=C.c_float
U=C.c_uint16
VOCAB=8224
KINDS=['f32','f16','k8v32','k8v16','k8v8','k8v8q']
FIELD=[
    dict(task="Запрограммируй МК-61. Возьми синус R6 в градусах и возведи его в квадрат. Результат оставь в X.",angle="DEG",id="sin"),
    dict(task="Запрограммируй МК-61 для вычисления квадрата суммы R1 и R2. Ответ в X. После вычисления останови программу.",angle="RAD",id="sum")
]

def engine(root):
    runtime.ROOT=root/"native"
    return runtime.library(root/"models/half-06144.mka")

def inspect(pair):
    root,fmt,seq,scales=pair
    lib=engine(root)
    size=lib.configure(fmt,(F*640)(*scales) if fmt>=2 else None,0,None)
    assert size>0
    data=(F*(VOCAB*16))()
    assert lib.run_tokens((U*len(seq))(*seq),len(seq),len(seq)-16,data)==VOCAB
    counts=(C.c_uint64*2)()
    lib.key_stats(counts)
    return bytes(data),list(counts),size

def logprob(row):
    i=max(range(len(row)),key=row.__getitem__)
    peak=row[i]
    norm=peak+math.log(math.fsum(math.exp(v-peak) for v in row))
    return i,[v-norm for v in row]

def compare(pool,root,streams,scales):
    results={}
    for seq in streams:
        numbers=pool.map(inspect,[(root,fmt,seq,scales) for fmt in range(6)])
        ref=memoryview(numbers[0][0]).cast("f")
        for fmt,(raw,counters,size) in zip(KINDS,numbers):
            data=memoryview(raw).cast("f")
            metrics=results.setdefault(fmt,dict(bytes1024=size,top1=0,kl=0,n=0,clipped=0,keys=0))
            metrics['clipped']+=counters[0]
            metrics['keys']+=counters[1]
            for at in range(0,len(data),VOCAB):
                a,lp=logprob(ref[at:at+VOCAB])
                b,lq=logprob(data[at:at+VOCAB])
                kl=math.fsum(math.exp(p)*(p-q) for p,q in zip(lp,lq))
                assert math.isfinite(kl) and kl>=-1.e-10
                metrics["top1"]+=a==b
                metrics["kl"]+=kl
                metrics["n"]+=1
    for metrics in results.values():
        metrics['kl']/=metrics['n']
    return results

if __name__=="__main__":
    ap=argparse.ArgumentParser()
    ap.add_argument("build",type=Path)
    args=ap.parse_args()
    root=args.build.resolve()
    scales=json.loads((root/'models/scales.json').read_text())
    assert scales['model']==hashlib.sha256((root/'models/half-06144.mka').read_bytes()).hexdigest()
    lib=engine(root)
    assert lib.configure(0,None,0,None)==5242880
    heldout=root/'models/heldout-tasks.jsonl.gz'
    assert hashlib.sha256(heldout.read_bytes()).hexdigest()=='29f136091799be8e9c0e2b2fe110fffe3cd7ccafd9f28684897adcac83e941b7'
    with gzip.open(heldout,'rt') as f:
        tasks=FIELD+[json.loads(line) for i,line in enumerate(f) if i%48==0]
    traces=[]
    items=[]
    for q in tasks:
        r=runtime.predict(lib,q,cold=True)
        a=(U*1024)()
        n=lib.copy_tokens(a)
        assert 32<=n<=1024
        traces.append(list(a[:n]))
        items.append(dict(id=q['id'],count=n,code=r['code'],sequence=hashlib.sha256(bytes(a)[:n*2]).hexdigest()))
    assert [a['code'] for a in items[:2]]==['66 1C 22 50','61 62 10 50']
    streams={}
    for target in [512,1024]:
        # Preserve answer suffix. For shorter traces prepend earlier tokens
        # of another fixed task, for longer traces take the last target IDs.
        streams[target]=[(traces[i-2]+traces[i-1]+s)[-target:] for i,s in enumerate(traces)]
        assert all(len(s)==target for s in streams[target])
    result=dict(tasks=items,model=scales['model'],fixed={})
    with mp.get_context("spawn").Pool(6) as pool:
        for target,seqs in streams.items():
            result['fixed'][target]=compare(pool,root,seqs,scales['scales'])
            print(target,result['fixed'][target],flush=True)
    (root/'logits.json').write_text(json.dumps(result,indent=2,ensure_ascii=False)+'\n')
