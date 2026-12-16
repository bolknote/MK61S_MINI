"""Build tests/tang_trit32/board_profile.py inputs without opening any device."""
import ctypes as C
from pathlib import Path
import json
import shlex
import shutil
import subprocess as sp
import sys
import zlib

from build_host import HERE, sha
import field
import logits
import runtime

sys.path.insert(0,str(HERE.parents[1]/'ports/tangnano20k'))
import export

def verify(mka, taskfile, out):
    # This entry point receives actual generated IDs, never the CPU predictions.
    ident=taskfile.read_text().strip()
    q=next(task for task in logits.FIELD if task['id']==ident)
    runtime.ROOT=mka.parents[2]/'oracle'
    lib=runtime.library(mka)
    ids=list(map(int,sys.stdin.read().split()))
    assert len(ids)==12 and all(0<=token<8224 for token in ids)
    code=(C.c_uint8*105)()
    lib.compile_tokens.argtypes=[C.c_char_p,C.c_uint,C.POINTER(C.c_uint16),C.c_uint,C.POINTER(C.c_uint8)]
    n=lib.compile_tokens(q['task'].encode(),runtime.ANGLES.index(q['angle']),
                         (C.c_uint16*len(ids))(*ids),len(ids),code)
    if not 0<n<=105:
        raise ValueError('incomplete or invalid SPEC from device')
    hexcode=bytes(code[:n]).hex(' ').upper()
    rows,x,y=field.inputs(ident)
    with out.open("w") as stream:
        for i in range(rows):
            bank=runtime.bank_arrays([x[16*i:16*i+16]],[y[16*i:16*i+16]])
            rec=runtime.audit(lib,q['angle'],hexcode,bank)
            print(i,rec['passed'],rec.get('actual'),rec.get('mismatch'),sep='\t',file=stream)
    print(hexcode)

def dataset(root):
    base=root/'board'
    packed=base/'packed'
    packed.mkdir(exist_ok=True,parents=True)
    mka=packed/'MODEL.MKA'
    shutil.copyfile(root/'models/half-06144.mka',mka)
    assert sha(mka)=='57ee291803eba4cae785bdda9bdf13dc3b8aa7396bc613d17fa267bf3e2ad674'
    # Existing board_profile seals TNG5 first, then rebuilds and checks TNG6.
    image,_=export.pack(mka.read_bytes(),packed_trit_ffn=True)
    assert zlib.crc32(image)==0x685e6981
    (packed/'image.bin').write_bytes(image)
    compact,_=export.pack(mka.read_bytes(),compact_trit_ffn=True)
    assert compact==(root/'model.tng').read_bytes() and zlib.crc32(compact)==0x613ee11e
    verifier=base/'verify-answer'
    verifier.write_text('#!/bin/sh\nexec '+shlex.join([sys.executable,'-B',str(Path(__file__).resolve()),'verify'])+' "$@"\n')
    verifier.chmod(0o755)
    cases={}
    for i,ident in enumerate(('sin','sum')):
        name='square_'+ident
        ref=json.loads((root/f'case{i}/field.json').read_text())
        oracle=root/'oracle'/f'case{i}'
        cpu=json.loads((oracle/'oracle.json').read_text())
        assert cpu['task']==ident and cpu['sequence']==ref['sequence']
        pos=(oracle/'fixture.hex').read_text().splitlines()
        assert len(pos)==524 and [int(x[:4],16) for x in pos]==ref['inputs']+ref['suffix']
        d=packed/name
        d.mkdir(exist_ok=True)
        with (d/'decode.tsv').open('w') as stream:
            for j,(end,token,chosen,h,mask) in enumerate(cpu['decode']):
                assert end==j+513 and f'{token:04x}{h}'==pos[end-1]
                print(end,token,chosen,h,len(mask),*mask,sep='\t',file=stream)
        taskfile=base/(name+'.tsv')
        taskfile.write_text(ident+'\n')
        output=d/'emulator.tsv'
        args=[verifier,mka,taskfile,output]
        def run(ids):
            return sp.check_output(args,input=' '.join(map(str,ids)),text=True).strip()
        ids=[x[2] for x in cpu['decode']]
        program=run(ids)
        assert program==cpu['hex']==ref['code']
        passed=sum(int(x.split()[1]) for x in output.read_text().splitlines())
        assert passed==json.loads((root/'field.json').read_bytes())['f32'][ident]['passed']
        cases[name]=dict(prompt_ids=ref['inputs'],prefill_hashes=[x[4:] for x in pos[:512]],
                         decode=[x[:4] for x in cpu['decode']],kv_prefill=cpu['kv_crc32']['512'],
                         kv_decode=cpu['kv_crc32']['524'],hex=program,emulator_passed=passed,emulator_total=64)
        print(name,program,passed,'/64')
    record=dict(packed=dict(model_sha256=sha(mka),image_crc32="685e6981",cases=cases))
    (base/'oracles.json').write_text(json.dumps(record,indent=2)+'\n')
    files={str(f.relative_to(base)):sha(f) for f in sorted(base.rglob('*')) if f.is_file() and f.name!='package.json'}
    (base/'package.json').write_text(json.dumps(dict(files=files),indent=2)+'\n')

if __name__=="__main__":
    if len(sys.argv)==5 and sys.argv[1]=="verify":
        verify(*map(Path,sys.argv[2:]))
    elif len(sys.argv)==2:
        dataset(Path(sys.argv[1]).resolve())
    else:
        sys.exit("usage: acceptance.py <build>")
