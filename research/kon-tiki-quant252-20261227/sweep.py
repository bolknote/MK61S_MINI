"""Measure repeatability of a single query with different, known V rows."""
import argparse
from collections import Counter
import json
from pathlib import Path
import struct
from heads import (FIX, PROGRAM, PROMPT, OP, VECTORS, REF, IMAGE, host, h,
                   ONE, get, put, install)


def sweep(link,layer,pos,head,mode,iterations):
    att=layer*18+10
    assert PROGRAM[att*16]==6
    body=bytearray(PROGRAM[:att*16])
    words=(h.D/'oracle/case0/kv.hex').read_bytes().split()
    data=[int(x,16) for x in words[layer*524*128:layer*524*128+8*128]]
    for j in range(8):
        if mode=='actual':
            continue
        if mode.startswith('splice'):
            start=int(mode[6:])
            data[128*j+64+start:128*j+64+start+8]=[ONE if j==i else 0 for i in range(8)]
            continue
        if mode.startswith('one'):
            i=int(mode[3:])
            data[128*j+64+i]=ONE if j==3 else 0
            continue
        row=[ONE if i==j else 0 for i in range(32)]
        if mode=='flat':
            data[128*j:128*j+64]=[0]*64
        if mode=='reverse':
            row=row[::-1]
        if mode.isdigit():
            row=[ONE if int(mode)==j else 0]*32
        data[128*j+64:128*j+128]=row*2
    put(link,FIX,struct.pack('<1024I',*data))
    for k in range(iterations):
        body.extend(OP(6,256+(512<<16),FIX//4,32+(4<<16)))
        body.extend(OP(5,512,(VECTORS+k*4096)//4,128))
    assert link.call(host.RESET)[0]==0
    end,hashes,_=link.prefill(PROMPT[:4])
    assert end>>16==4 and [f'{x:08x}' for x in hashes]==REF['prefill_hashes'][:4]
    try:
        install(link,body)
        end,_,_=link.prefill(PROMPT[4:8])
        assert end>>16==8
        captured=[]
        for k in range(iterations):
            addr=VECTORS+k*4096+512*pos+128*head
            if mode=='reverse':addr+=24*4
            row=get(link,addr,8 if mode in ('prob','reverse','flat') else 32)
            captured.append(row[::-1] if mode=='reverse' else row)
        return captured
    finally:
        put(link,16,IMAGE[16:24])
        assert link.call(host.RESET)[0]==0


if __name__=='__main__':
    if not __debug__:raise RuntimeError('Assertions required')
    p=argparse.ArgumentParser()
    p.add_argument('output',type=Path)
    p.add_argument('--layer',type=int,default=3)
    p.add_argument('--pos',type=int,default=7)
    p.add_argument('--head',type=int,default=0)
    p.add_argument('--modes',nargs='+',default=['prob','reverse','3','actual'])
    p.add_argument('--count',type=int,default=21)
    a=p.parse_args()
    assert 0<=a.layer<9 and 4<=a.pos<8 and 0<=a.head<4
    assert 0<a.count<=min(56, (184-1-(a.layer*18+10))//2)
    for mode in a.modes:
        assert mode in ('actual','prob','reverse','flat') or mode.startswith(('splice','one')) or mode in list('01234567')
        if mode.startswith(('splice','one')):assert a.head==0
        if mode.startswith('splice'):assert 0<=int(mode[6:])<=24
        if mode.startswith('one'):assert 0<=int(mode[3:])<=31
    result={}
    with h.lock():
        assert h.sha(IMAGE)==h.verify()['image']
        port=h.bp.port_for(h.SER)
        assert port=='/dev/cu.usbserial-'+h.SER+'1'
        with host.connect(port) as link:
            h.identify(link)
            link.verify(0,IMAGE)
            try:
                for mode in a.modes:
                    values=sweep(link,a.layer,a.pos,a.head,mode,a.count)
                    result[mode]=values
                    counts=Counter(map(tuple,values))
                    print(mode,len(counts),[c for row,c in counts.items()][:10],values[0][:8],
                          [(i,list(set(col))[:5])for i,col in enumerate(zip(*values))if len(set(col))>1][:7],flush=True)
            finally:link.verify(0,IMAGE)
    a.output.write_text(json.dumps(result,indent=2)+'\n')
