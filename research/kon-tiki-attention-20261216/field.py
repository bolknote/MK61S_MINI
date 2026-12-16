"""Two real prompts, greedy HEX and 64 numerical checks on the host emulator."""
import argparse
import ctypes as C
from hashlib import sha256
import json
import math
from pathlib import Path
import zlib
import logits
import runtime

def inputs(task):
    samples=[]
    outputs=[]
    for i in range(64):
        v=[0.0]*16
        v[1]=i%13-6
        v[2]=i%11-5
        v[6]=i*3-72
        out=v.copy()
        out[15]=math.sin(math.radians(v[6]))**2 if task=="sin" else (v[1]+v[2])**2
        samples.append(v)
        outputs.append(out)
    return runtime.bank_arrays(samples,outputs)

def load(root,d):
    path=d/"weights.mka"
    config=json.loads((d/"attention.json").read_text())
    complete=json.loads((d/"complete.json").read_text())
    assert sha256(path.read_bytes()).hexdigest()==config["sha256"]==complete['sha256']
    assert sha256((d/"attention.json").read_bytes()).hexdigest()==complete['sidecar']
    assert config['radius']==6. and config['degree']==complete['degree']
    runtime.ROOT=root/"native"
    e=runtime.library(path)
    c=None
    if config['degree']:
        c=(C.c_float*200)(*(x for layer in config["horner"] for head in layer for x in head))
    assert e.configure(0,None,config["degree"],c)==5242880
    return e

def check(e):
    results={}
    for task in logits.FIELD:
        r=runtime.predict(e,task,cold=True)
        a=(logits.U*1024)()
        n=e.copy_tokens(a)
        key=task['id']
        r.update(tokens=n,crc32=f'{zlib.crc32(bytes(a)[:2*n]):08x}',
                 passed=runtime.audit(e,task['angle'],r['code'],inputs(key))['passed'])
        results[key]=r
    return results

if __name__=="__main__":
    ap=argparse.ArgumentParser()
    ap.add_argument("build",type=Path)
    root=ap.parse_args().build.resolve()
    data=root/"models"
    scales=json.loads((data/'scales.json').read_text())
    assert sha256((data/'half-06144.mka').read_bytes()).hexdigest()==scales['model']
    output={}
    for fmt,key in enumerate(logits.KINDS):
        e=logits.engine(root)
        assert e.configure(fmt,(C.c_float*640)(*scales['scales']) if fmt>=2 else None,0,None)>0
        output[key]=check(e)
    for d in sorted(data.glob("*-d?-512")):
        output[d.name]=check(load(root,d))
    assert output['f32']['sin']['passed']==64 and output['f32']['sum']['passed']<64
    for name,r in output.items():
        print(name,[(q['code'],q['passed']) for q in r.values()])
    (root/'field.json').write_text(json.dumps(output,indent=2,ensure_ascii=False)+'\n')
