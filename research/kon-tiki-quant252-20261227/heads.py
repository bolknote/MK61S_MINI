"""Replay the second batch with identical queries and separate V fixtures."""
import argparse
import json
from pathlib import Path
import struct
from probe import (get, put, install, OP, KV, VECTORS, PROGRAM, PROMPT, REF, IMAGE,
                   host, h)

ONE=0x3f800000
# Row bursts require a physical address inside the KV window. Use unused
# rows of the last layer, far beyond the eight positions in this fixture.
FIX=KV+9*0x80000+64*512
assert FIX+12*4096 < KV+10*0x80000


def run(link,layer=3,pos=7,head=0,partial=False):
    assert 0<=layer<9 and 4<=pos<8 and 0<=head<4
    words=(h.D/'oracle/case0/kv.hex').read_bytes().split()
    rows=[int(x,16) for x in words[layer*524*128:layer*524*128+8*128]]
    att=layer*18+10
    assert PROGRAM[att*16]==6
    body=bytearray(PROGRAM[:att*16])
    def save(addr,source=512):
        body.extend(OP(5,source,addr//4,128))
    save(VECTORS,256)
    for n in range(10):
        data=rows.copy()
        for j in range(8):
            start=128*j+64
            if n==1:
                data[start:start+64]=[ONE if i==j else 0 for i in range(32)]*2
            elif n>=2 and (j>n-2 if partial else j!=n-2):
                data[start:start+64]=[0]*64
        at=FIX+4096*n
        put(link,at,struct.pack('<1024I',*data))
        body.extend(OP(6,256+(512<<16),at//4,32+(4<<16)))
        save(VECTORS+4096*(n+1))
    assert link.call(host.RESET)[0]==0
    end,hashes,_=link.prefill(PROMPT[:4])
    assert end>>16==4 and [f'{x:08x}' for x in hashes]==REF['prefill_hashes'][:4]
    try:
        install(link,body)
        end,_,_=link.prefill(PROMPT[4:8])
        assert end>>16==8
        link.verify(KV+layer*0x80000,struct.pack('<1024I',*rows))
        start=VECTORS+pos*512+head*128
        q=get(link,start,32)
        out=get(link,start+4096,32)
        p=get(link,start+8192,8)
        products=[get(link,start+4096*(3+j),32) for j in range(8)]
    finally:
        put(link,16,IMAGE[16:24])
        assert link.call(host.RESET)[0]==0
    bank=32*(head//2)
    return dict(layer=layer,pos=pos,head=head,partial=partial,q=q,out=out,p=p,products=products,
                keys=[[f'{w:08x}' for w in rows[128*j+bank:128*j+bank+32]] for j in range(8)],
                values=[[f'{w:08x}' for w in rows[128*j+64+bank:128*j+96+bank]] for j in range(8)])


def fp(x):
    return struct.unpack('<f',struct.pack('<I',int(x,16)))[0]


def bits(x):
    return struct.pack('>f',x).hex()


def inspect(r):
    sums=['00000000']*32
    failures=[]
    for i,(p,row,observed) in enumerate(zip(r['p'],r['values'],r['products'],strict=True)):
        for j,w in enumerate(row):
            prod=bits(fp(w)*fp(p))
            sums[j]=bits(fp(sums[j])+fp(prod))
            want=sums[j] if r.get('partial') else prod
            if want!=observed[j] and fp(want)!=fp(observed[j]):
                failures.append((i,j,p,w,want,observed[j]))
    return failures,[(j,a,b) for j,(a,b) in enumerate(zip(sums,r['out'])) if a!=b]


if __name__=='__main__':
    if not __debug__:
        raise RuntimeError('Assertions are required')
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output',type=Path)
    parser.add_argument('--layer',type=int,default=3)
    parser.add_argument('--position',type=int,default=7)
    parser.add_argument('--head',type=int,default=0)
    parser.add_argument('--partial',action='store_true')
    opt=parser.parse_args()
    with h.lock():
        assert h.sha(IMAGE)==h.verify()['image']
        port=h.bp.port_for(h.SER)
        assert port=='/dev/cu.usbserial-'+h.SER+'1'
        with host.connect(port) as link:
            h.identify(link)
            link.verify(0,IMAGE)
            try:
                result=run(link,opt.layer,opt.position,opt.head,opt.partial)
            finally:
                link.verify(0,IMAGE)
    opt.output.write_text(json.dumps(result,indent=2)+'\n')
    err,add=inspect(result)
    print(result['p'],len(err),err[:5],len(add),add[:6])
