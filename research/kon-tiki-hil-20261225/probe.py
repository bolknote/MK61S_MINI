"""Isolate short-prefix failures on a resident design. No flash writes."""
from hardware import *
import random
def sample(link,rate):
    identify(link)
    image=(D/'model.tng').read_bytes()
    link.verify(0,image)
    target=read(BOARD/'oracles.json')['packed']['cases']['square_sin']
    words=(D/'oracle/case0/kv.hex').read_bytes().split()
    assert len(words)==524*128*10
    kv=b''.join(struct.pack('<I',int(x,16)) for x in words)
    def expected(i,w):return zlib.crc32(kv[524*512*i:524*512*i+512*w])
    assert [f'{expected(i,524):08x}'for i in range(10)]==target['kv_decode']
    traces=[]
    for n in (4,4,1,2,3,4,1,4):
        assert link.call(host.RESET)[0]==0
        packed,h,c=link.prefill(target['prompt_ids'][:n])
        assert packed>>16==n
        got=[f'{v:08x}'for v in h]
        checks=[link.call(host.CRC,0x220000+i*0x80000,struct.pack('<I',512*n))[0]for i in range(10)]
        layer_ok=[int(z==expected(i,n)) for i,z in enumerate(checks)]
        traces.append(dict(n=n,expected=target['prefill_hashes'][:n],got=got,cycles=c,kv=checks,layer_ok=layer_ok))
        print(rate,n,got,'want',target['prefill_hashes'][:n],''.join(map(str,layer_ok)),flush=True)
    ref=random.Random(63252)
    # Scratch addresses exclusively outside model and active KV. Check both burst CRC and single GET.
    scratch={i:ref.randbytes(8192) for i in [0x180000,0x1fe000,0x740000,0x7fa000]}
    for addr,data in scratch.items():link.write(addr,data)
    def check():
        for addr,data in scratch.items():
            link.verify(addr,data)
            for x in (0,4,60,508,512,1020,1024,8188):
                assert link.call(host.GET,addr+x)[0]==struct.unpack_from('<I',data,x)[0]
    check()
    link.verify(0,image)
    check()
    assert link.call(host.RESET)[0]==0
    return dict(traces=traces,memory=32768,crc32=hex(zlib.crc32(image)))
if __name__=='__main__':
    seal=verify()
    with lock():
        rate=int(sys.argv[1]);assert rate in PROFILES
        out=B/(str(rate)+'-probe')
        out.mkdir()
        with host.connect(bp.port_for(SER))as link:
            row=sample(link,rate)
        save(out/'report.json',dict(row,rate=rate,fpga=seal['profiles'][rate]['bit']))
        print('scratch/CRC PASS',flush=True)
        if rate==252:run(240,seal,B/'240-repeat')
