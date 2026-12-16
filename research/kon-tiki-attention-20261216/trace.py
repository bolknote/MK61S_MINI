"""Replay the 512+12 actual agent inputs and serialize paired attention rows for RTL."""
import array
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import logits
import runtime

def single(root, task, out):
    out.mkdir(exist_ok=True,parents=True)
    os.chdir(out)
    runtime.ROOT=root/"capture"
    lib=runtime.library(root/"models/half-06144.mka")
    assert lib.configure(0,None,0,None)==5242880
    data=runtime.predict(lib,task,cold=True)
    ids=(C.c_uint16*1024)()
    assert lib.copy_tokens(ids)==524
    data['sequence']=hashlib.sha256(bytes(ids)[:524*2]).hexdigest()
    data['inputs']=list(ids[:512])
    data['suffix']=list(ids[512:524])
    (out/"field.json").write_text(json.dumps(data,indent=2)+'\n')
    print(task['id'],data['code'],data['sequence'],flush=True)

def order(folder):
    # dump is position-major, then layer, then Q head. Each tile attends to
    # one KV group. Two consecutive prefill positions share its four slots.
    words=array.array('I')
    words.frombytes((folder/"scores.bin").read_bytes())
    assert len(words)==40*sum(n+2 for n in range(524))
    if sys.byteorder=='little':
        words.byteswap()
    with (folder/"paired.bin").open("wb") as stream:
        for t in [*range(0,512,2),*range(512,524)]:
            for head in range(0,40,2):
                for i in [t,t+1] if t<512 else [t]:
                    offset=20*i*(i+3)+head*(i+2)
                    words[offset:offset+2*(i+2)].tofile(stream)
    assert (folder/"paired.bin").stat().st_size==len(words)*4

if __name__=="__main__":
    root=Path(sys.argv[1]).resolve()
    if len(sys.argv)>2:
        single(root,logits.FIELD[int(sys.argv[2])],root/("case"+sys.argv[2]))
    else:
        for i in range(2):
            subprocess.run([sys.executable,'-B',__file__,root,str(i)],check=True)
            out=root/f"case{i}"
            ref=json.loads((root/'logits.json').read_text())['tasks'][i]
            task=json.loads((out/"field.json").read_text())
            assert task["sequence"]==ref['sequence'] and task['code']==ref['code']
            order(out)
