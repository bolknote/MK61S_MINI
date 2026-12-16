"""Collect an independent CPU golden for four-way prefill and masked decode."""
import argparse
import ctypes as C
from hashlib import sha256
import json
from pathlib import Path
import struct
import subprocess as sp
import sys
import zlib

import logits
import runtime

def hexfile(path, values, n=8):
    with path.open('w') as stream:
        for x in values:
            stream.write(f"{x:0{n}x}\n")

def crc(data):
    return f'{zlib.crc32(data):08x}'

def create(root, i):
    path=root/'models/half-06144.mka'
    model=path.read_bytes()
    image=(root/'model.tng').read_bytes()
    assert sha256(model).hexdigest()=='57ee291803eba4cae785bdda9bdf13dc3b8aa7396bc613d17fa267bf3e2ad674'
    assert sha256(image).hexdigest()=='f76f18321e61c9313e10a4332b2896db593937ad74b78051e6d2f28b7acfdbc1'
    assert struct.unpack_from('<I',image,28)[0]==zlib.crc32(model)
    ref=json.loads((root/f'case{i}/field.json').read_bytes())
    runtime.ROOT=root/'oracle'
    lib=runtime.library(path)
    assert lib.configure(0,None,0,None)==5242880
    data=runtime.predict(lib,logits.FIELD[i],cold=True)
    ids=(C.c_uint16*1024)()
    assert lib.copy_tokens(ids)==524 and data['code']==ref['code']
    assert list(ids[:524])==ref['inputs']+ref['suffix']
    assert sha256(bytes(ids)[:1048]).hexdigest()==ref['sequence']
    rows=(C.c_uint32*27*1024).in_dll(lib,"positions")
    lib.read_kv.restype=C.c_void_p
    kv=C.string_at(lib.read_kv(),5242880)
    folder=root/'oracle'/f'case{i}'
    folder.mkdir(exist_ok=True)
    hexfile(folder/'model.words',(v for v, in struct.iter_unpack('<I',image)))
    hashes=[r[0] for r in rows[:524]]
    assert all(hashes) and all(r[2]==0 for r in rows[:512])
    hexfile(folder/'fixture.hex',((token<<32)|h for token,h in zip(ids,hashes)),12)
    masks=[]
    decode=[]
    for j in range(512,524):
        h,p,n,*selected=rows[j]
        assert 0<n<=24 and p in selected[:n] and (j==523 or p==ids[j+1]),(j,p,n,ids[j+1])
        masks.extend(a|(b<<16) for a,b in zip(selected[::2],selected[1::2]))
        decode.append([j+1,ids[j],p,f'{h:08x}',selected[:n]])
    hexfile(folder/'masks.hex',masks)
    hexfile(folder/'out.hex',(r[2] for r in decode),4)
    hexfile(folder/'sizes.hex',(len(r[4]) for r in decode),2)
    def layers(n):
        for off in range(0,len(kv),1024*512):
            yield kv[off:off+n*512]
    hexfile(folder/'kv.hex',(x for layer in layers(524) for x, in struct.iter_unpack('<I',layer)))
    result=dict(task=logits.FIELD[i]['id'],hex=data['code'],sequence=ref['sequence'],
                positions_sha256=sha256(struct.pack('<524I',*hashes)).hexdigest(),decode=decode,
                kv_crc32={n:list(map(crc,layers(n))) for n in (512,524)})
    (folder/'oracle.json').write_text(json.dumps(result,indent=2)+'\n')
    print(result['task'],result['positions_sha256'],[x[2] for x in decode],result['hex'],flush=True)

if __name__=="__main__":
    ap=argparse.ArgumentParser()
    ap.add_argument("build",type=Path)
    ap.add_argument("--case",type=int,choices=[0,1])
    args=ap.parse_args()
    if args.case is not None:
        create(args.build.resolve(),args.case)
    else:
        for i in [0,1]:
            sp.run([sys.executable,'-B',__file__,args.build,'--case',str(i)],check=True)
