"""Blind first-SPEC evaluation using the original MK-61 bank files and emulator."""
import argparse
from collections import Counter
import ctypes as C
import itertools
import multiprocessing as mp
import os
from pathlib import Path
import sys
import time

HERE = Path(__file__).resolve().parent
MATCH = Path(os.environ.get("KT_MATCH", Path.home()/"kon-tiki-matched-scope-20261203.GpGvqtPB"))
sys.path.insert(0,str(MATCH))
import evaluate_match as ev
from study_match import PARENTS, PARENT_SHA, read, sha, save, packed, jsonlines
import runtime

NATIVE = HERE/os.environ.get("KT_NATIVE","native")
ROOT = HERE/("scores" if NATIVE.name=="native" else "scores-"+NATIVE.name)
FORMATS = ["f32","f16","k8v32","k8v16","k8v8","k8v8q"]
ARMS = [f"{family}-d{degree}-512" for degree in (0,4) for family in ('setun','q4')]
PARENTS_ONLY = ["setun","q4"]
SCALES = HERE/"scales.json"
F = C.c_float
U = C.c_uint16

def choose(name):
    if name in PARENTS:
        model = PARENTS[name]
        assert sha(model)==PARENT_SHA[name]
        return model,0,None
    d=HERE/name
    spec=read(d/"attention.json")
    meta=read(d/"complete.json")
    assert meta["sidecar"]==sha(d/"attention.json")
    assert meta['sha256']==spec['sha256']==sha(d/'weights.mka')
    degree=spec['degree']
    assert degree==int(name.split('-')[1][1]) and spec['radius']==6.0
    coeff=None
    if degree:
        coeff=(F*200)(*(c for layer in spec['horner'] for h in layer for c in h))
    return d/'weights.mka',degree,coeff

def init(name,fmt):
    runtime.ROOT=NATIVE
    model,degree,c=choose(name)
    engine=runtime.library(model)
    scales=None
    if fmt>=2:
        assert name=='setun'
        scale_data=read(SCALES)
        assert scale_data['model']==sha(model)
        scales=(F*640)(*scale_data['scales'])
    actual=engine.configure(fmt,scales,degree,c)
    assert actual==[5242880,2621440,3279360,1968640,1395200,1395200][fmt],actual
    ev.engine=engine
    return engine

def calibrate():
    if SCALES.exists():
        return
    lib=init("setun",0)
    k=(F*640)()
    lib.calibration(1,k)
    src=MATCH/'training.jsonl.gz'
    assert sha(src)==read(MATCH/'budget.json')['source']
    sequences=[]
    for group in itertools.islice(jsonlines(src),0,640,20):
        row=group[0]
        seq=row['input']+row['target'][:-1]
        assert lib.run_tokens((U*len(seq))(*seq),len(seq),len(seq),None)==8224
        sequences.append(len(seq))
    lib.calibration(0,k)
    save(SCALES,dict(model=PARENT_SHA["setun"],training=sha(src),tokens=sum(sequences),
                     rows=len(sequences),scales=list(k)))

def run(panel,name,fmt,workers,limit):
    dest=ROOT/panel/(name+"-"+FORMATS[fmt]+(f"-{limit}" if limit else ""))
    dest.mkdir(exist_ok=True,parents=True)
    tag=dest/"summary.json"
    weights,degree,_=choose(name)
    code_sha=sha(NATIVE/'native.so')
    identity=dict(kernel=code_sha,model=sha(weights),degree=degree,format=FORMATS[fmt],tasks=task_sha,
                  sidecar=sha(HERE/name/'attention.json') if name in ARMS else None,
                  scales=sha(SCALES) if fmt>=2 else None)
    if tag.exists():
        prev=read(tag)
        assert all(prev[k]==v for k,v in identity.items()) and prev['predictions']==sha(dest/'predictions.jsonl.gz')
        return
    keys=sorted(ev.TABLE,key=lambda i:(ev.TABLE[i][0]['angle'],ev.TABLE[i][0]['task'],i))
    if limit:
        keys=keys[::max(1,len(keys)//limit)][:limit]
    start=time.monotonic()
    rows=[]
    with mp.get_context('fork').Pool(workers,initializer=init,initargs=(name,fmt)) as pool:
        for i,row in enumerate(pool.imap_unordered(ev.predict,keys,chunksize=8),1):
            rows.append(row)
            if i%128==0:
                save(dest/"status.json",dict(done=i,total=len(keys),seconds=time.monotonic()-start))
    rows.sort(key=lambda r:r["id"])
    assert [r["id"] for r in rows]==sorted(keys)
    counts=Counter(r["cohort"] for r in rows if r["correct"])
    result=dict(**identity,n=len(rows),correct=sum(counts.values()),groups=counts,
                worst=max(r['prompt']+r['output'] for r in rows),seconds=round(time.monotonic()-start,3))
    if name in PARENTS and fmt==0 and panel=='new' and not limit:
        old=list(jsonlines(MATCH/f"scores/new/{name}-parent/predictions.jsonl.gz"))
        assert rows==old, "baseline differs from archived decisions"
        result["archived_predictions_equal"]=True
    if fmt or name in ARMS:
        reference=name.split('-')[0] if not fmt else name
        parent=ROOT/panel/(reference+"-f32"+(f"-{limit}" if limit else ""))/"predictions.jsonl.gz"
        a=list(jsonlines(parent))
        assert [r["id"] for r in a]==[r["id"] for r in rows]
        result.update(equal_hex=sum(x["code"]==y["code"] for x,y in zip(a,rows)),
                      equal_spec=sum(x["spec"]==y["spec"] for x,y in zip(a,rows)),
                      gains=sum(not x["correct"] and y["correct"] for x,y in zip(a,rows)),
                      losses=sum(x["correct"] and not y["correct"] for x,y in zip(a,rows)))
    packed(dest/"predictions.jsonl.gz",rows)
    result['predictions']=sha(dest/"predictions.jsonl.gz")
    save(tag,result)
    print(panel,name,FORMATS[fmt],result['correct'],len(rows),result['seconds'],flush=True)

if __name__=="__main__":
    ap=argparse.ArgumentParser()
    ap.add_argument('--panels',nargs='+',default=['new','old_scope','old_broad'])
    ap.add_argument('--workers',type=int,default=32)
    ap.add_argument('--limit',type=int,default=0)
    ap.add_argument('--skip-kv',action='store_true')
    args=ap.parse_args()
    # Check all inputs and imports in the parent, before starting the pool.
    for name in PARENTS_ONLY+ARMS:
        init(name,0)
    calibrate()
    for panel in args.panels:
        ev.TABLE,task_sha=ev.load_panel(panel)
        for name in PARENTS_ONLY+ARMS:
            run(panel,name,0,args.workers,args.limit)
        if not args.skip_kv:
            for fmt in range(1,len(FORMATS)):
                run(panel,'setun',fmt,args.workers,args.limit)
