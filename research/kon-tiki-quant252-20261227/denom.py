"""Exercise the same score while varying the denominator or preceding EXP."""
import argparse
from collections import Counter
import json
import math
from pathlib import Path
import struct
from heads import FIX, PROGRAM, PROMPT, OP, VECTORS, REF, IMAGE, host, h, ONE, put, install


def run(link,names,rounds):
    words=(h.D/'oracle/case0/kv.hex').read_bytes().split()
    rows=[int(x,16) for x in words[3*524*128:3*524*128+8*128]]
    assert 0<len(names)<=56 and rounds>0
    body=bytearray(PROGRAM[:64*16])
    for n,name in enumerate(names):
        data=rows.copy()
        for i in range(8):
            data[i*128+64]=ONE if i==3 else 0
        if name.startswith('bin'):
            # Use only coordinate zero to choose the previous exponent's
            # reduction bin. Q[0] and the maximum are from the captured query.
            q0=struct.unpack('>f',bytes.fromhex('3fe07541'))[0]
            target=(9.89269733428955 - int(name[3:])*math.log(2)/64)*math.sqrt(32)/q0
            data[256:288]=[0]*32
            data[256]=struct.unpack('<I',struct.pack('<f',target))[0]
        elif name.startswith('copy'):
            m=int(name[4:])*128
            assert 0<=m<7*128
            data[7*128:7*128+32]=rows[m:m+32]
        elif name.startswith('step'):
            data[7*128+31]+=int(name[4:])*65536
        else:assert name=='real'
        at=FIX+4096*n
        put(link,at,struct.pack('<1024I',*data))
        body.extend(OP(6,256+(512<<16),at//4,32+(4<<16)))
        body.extend(OP(5,512,(VECTORS+n*4096)//4,128))
    capture={name:[] for name in names}
    assert len(capture)==len(names)
    for rep in range(rounds):
        assert link.call(host.RESET)[0]==0
        end,hashes,_=link.prefill(PROMPT[:4])
        assert end>>16==4 and [f'{x:08x}' for x in hashes]==REF['prefill_hashes'][:4]
        try:
            install(link,body)
            end,_,_=link.prefill(PROMPT[4:8])
            assert end>>16==8
            for n,name in enumerate(names):
                actual=link.call(host.GET,VECTORS+4096*n+7*512)[0]
                capture[name].append(f'{actual:08x}')
        finally:
            put(link,16,IMAGE[16:24])
            assert link.call(host.RESET)[0]==0
    return capture


if __name__=='__main__':
    if not __debug__:raise RuntimeError('Assertions required')
    p=argparse.ArgumentParser()
    p.add_argument('output',type=Path)
    p.add_argument('--bins',action='store_true')
    p.add_argument('--rounds',type=int)
    a=p.parse_args()
    names=(['bin'+str(j) for j in range(80,128)] if a.bins else
           ['real']+['copy'+str(j) for j in range(7)]+['step'+str(j) for j in range(1,17)])
    rounds=a.rounds if a.rounds is not None else (4 if a.bins else 10)
    with h.lock():
        assert h.sha(IMAGE)==h.verify()['image']
        port=h.bp.port_for(h.SER)
        assert port=='/dev/cu.usbserial-'+h.SER+'1'
        with host.connect(port) as link:
            h.identify(link)
            link.verify(0,IMAGE)
            try:
                result=run(link,names,rounds)
            finally:link.verify(0,IMAGE)
    a.output.write_text(json.dumps(result,indent=2)+'\n')
    print({k:dict(Counter(v)) for k,v in result.items()})
