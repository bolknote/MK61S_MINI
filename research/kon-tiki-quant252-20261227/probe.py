"""Compare layer results in the second four-token batch using SDRAM only."""
import argparse
import json
from pathlib import Path
import struct
import sys
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0,str(HERE.parent/'kon-tiki-252-hil-20261226'))
from trial import h, host, IMAGE, CASES
from stages import SCRATCH, VECTORS

REF = CASES['square_sin']
PROMPT = REF['prompt_ids']
PC, COUNT = struct.unpack_from('<II',IMAGE,16)
PROGRAM = IMAGE[PC*4:PC*4+COUNT*16]
OP = struct.Struct('<4I').pack
KV = 0x220000
assert COUNT == 184 and len(IMAGE) < SCRATCH < VECTORS < KV


def store(src,addr):
    assert VECTORS <= addr <= KV-4096
    return OP(5,src,addr//4,128)


def crc(link,addr,n):
    return f'{link.call(host.CRC,addr,struct.pack("<I",n))[0]:08x}'


def get(link,addr,n):
    row=[link.call(host.GET,addr+4*j)[0] for j in range(n)]
    link.verify(addr,struct.pack(f'<{n}I',*row))
    return [f'{u:08x}' for u in row]


def put(link,addr,data):
    link.write(addr,data)
    link.verify(addr,data)


def install(link,program):
    program=bytes(program)+OP(10,0,0,0)
    assert len(program)%16==0 and len(program)//16<=184
    put(link,SCRATCH,program)
    put(link,16,struct.pack('<II',SCRATCH//4,len(program)//16))


def second(link):
    code=bytearray(PROGRAM[:16])
    vectors={}
    for layer in range(8):
        for i in range(1,19):
            j=layer*18+i
            code.extend(PROGRAM[j*16:j*16+16])
            ports={10:512}
            if layer>=3:
                ports.update({7:256,11:640,12:0,13:128,17:640,18:0})
            if i in ports:
                addr=VECTORS+len(vectors)*4096
                vectors[f'{layer}.{i}']=addr
                code.extend(store(ports[i],addr))
    assert link.call(host.RESET)[0]==0
    end,hashes,_=link.prefill(PROMPT[:4])
    assert end>>16==4 and [f'{x:08x}' for x in hashes]==REF['prefill_hashes'][:4]
    install(link,code)
    end,_,_=link.prefill(PROMPT[4:8])
    assert end>>16==8
    results={}
    for key,addr in vectors.items():
        results[key]=[crc(link,addr+i*512,512) for i in range(4,8)]
    return results,vectors


def run(link,opt):
    oracle=json.loads(opt.reference.read_bytes()) if opt.reference else None
    data=[]
    for rep in range(opt.count):
        try:
            checks,vectors=second(link)
            row=dict(checks=checks)
            if oracle:
                diff=[(key,i+4) for key,a in checks.items() for i,c in enumerate(a)
                      if c!=oracle[0]['checks'][key][i]]
                print('pass',rep,'first mismatches',diff[:6],len(diff),flush=True)
                row['diff']=diff
                if diff:
                    key,i=diff[0]
                    addr=vectors[key]+i*512
                    values=get(link,addr,128)
                    row['capture']=[key,i,values]
                    if key in oracle[0].get('vectors',{}):
                        expected=oracle[0]['vectors'][key][i-4]
                        errs=[(j,a,b) for j,(a,b) in enumerate(zip(expected,values)) if a!=b]
                        print(key,i,'different words',len(errs),errs[:6],flush=True)
            elif rep==0:
                row['vectors']={}
                for key,addr in vectors.items():
                    if key.endswith('.10') and int(key.split('.')[0])>=3:
                        row['vectors'][key]=[get(link,addr+i*512,128) for i in range(4,8)]
                print('capture',len(checks),list(row['vectors']),flush=True)
            else:
                assert data[0]['checks']==checks
            data.append(row)
        finally:
            put(link,16,IMAGE[16:24])
            assert link.call(host.RESET)[0]==0
    return data


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output',type=Path)
    parser.add_argument('--reference',type=Path)
    parser.add_argument('--count',type=int,default=3)
    opt=parser.parse_args()
    with h.lock():
        assert h.sha(IMAGE)==h.verify()['image']
        port=h.bp.port_for(h.SER)
        assert port=='/dev/cu.usbserial-'+h.SER+'1'
        with host.connect(port) as link:
            h.identify(link)
            link.verify(0,IMAGE)
            try:
                result=run(link,opt)
            finally:
                link.verify(0,IMAGE)
    opt.output.write_text(json.dumps(result,indent=2)+'\n')


if __name__=='__main__':
    if not __debug__:
        raise RuntimeError('Assertions are required')
    main()
