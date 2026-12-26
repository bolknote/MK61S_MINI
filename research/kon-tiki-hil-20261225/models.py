"""On the measured 240 MHz design, check the exact inputs, every position, KV and all outputs."""
from prepare import *
from collections import Counter
CLOCK=108000000
def kv(link,n):
    return [f"{link.call(host.CRC,0x220000+i*0x80000,struct.pack('<I',512*n))[0]:08x}" for i in range(10)]
def run_one(link,lib,key,q,r):
    assert q['task']==r['task'] and q['angle']==r['angle']
    assert link.call(host.RESET)[0]==0
    pre,dec=Counter(),Counter()
    def add(counter,cycles):
        stat=link.profile()
        assert stat['total']==cycles
        counter.update(stat)
    hashes=[];decoded=[]
    start=time.monotonic()
    for pos in range(0,len(r['ids']),4):
        ids=r['ids'][pos:pos+4]
        end,values,cycles=link.prefill(ids)
        assert end>>16==pos+len(ids)
        got=[f'{v:08x}'for v in values]
        assert got==r['hashes'][pos:pos+len(ids)],(key,pos,got,r['hashes'][pos:pos+len(ids)])
        hashes.extend(got)
        add(pre,cycles)
    wall_pre=time.monotonic()-start
    before=kv(link,len(hashes))
    assert before==r['kv'][0],(key,before,r['kv'][0])
    start=time.monotonic()
    token=32
    for end,input_id,expected,h,mask in r['decode']:
        assert 1<=len(mask)<=24 and input_id==token
        payload=struct.pack(f'<{len(mask)}H',*mask)
        link.write(0x7fffc0,payload+bytes(-len(payload)%4))
        packed,actual,cycles=link.call(host.FORWARD,token|(1<<16)|(len(mask)<<17))
        row=[packed>>16,token,packed&65535,f'{actual:08x}']
        decoded.append(row)
        assert row==[end,input_id,expected,h],(key,row,[end,input_id,expected,h])
        token=row[2]
        add(dec,cycles)
    wall_dec=time.monotonic()-start
    after=kv(link,len(hashes)+len(decoded))
    assert after==r['kv'][1],(key,after,r['kv'][1])
    val=execute(lib,q,[j[2]for j in decoded])
    assert val==r['evaluation']
    print('MATCH',key,len(hashes),len(decoded),val['hex'],val['passed'],'/64',round(pre['total']/CLOCK,6),round(dec['total']*1e3/CLOCK/len(decoded),4),flush=True)
    return dict(hashes=hashes,decode=decoded,kv=[before,after],evaluation=val,counters=dict(prefill=pre,decode=dec),
                prefill_s=pre['total']/CLOCK,decode_ms=dec['total']*1e3/CLOCK/len(decoded),host_times=[wall_pre,wall_dec])
def replace(link,source,target):
    link.verify(0,source)
    assert len(source)==len(target)
    count=0
    for i in range(0,len(target),1024):
        part=target[i:i+1024]
        if source[i:i+1024]!=part:
            link.write(i,part)
            count+=len(part)
    link.verify(0,target)
    return count
def main():
    seal=verify()
    old=read(B/'240-repeat/profile.json')
    assert old['fpga']==seal['profiles'][240]['bit'] and old['serial']==SER
    models=['contrast','inside','retain','base']
    docs={}
    for k in models:
        d=B/('oracle-'+k)
        rec=read(d/'oracle.json');raw=PROFILES_MKA[k].read_bytes()
        assert rec['model']==sha(raw) and rec['native']==sha((B/'native/native.so').read_bytes())
        image=(d/'model.tng').read_bytes()
        assert rec['image']==sha(image) and export.pack(raw,compact_trit_ffn=True)[0]==image
        docs[k]=(rec,image)
    out=B/'board-models'
    out.mkdir()
    with lock():
        port=bp.port_for(SER)
        with host.connect(port) as link:
            identify(link)
            last=(D/'model.tng').read_bytes()
            link.verify(0,last)
            assert link.call(host.RESET)[0]==0
            for k in models:
                rec,image=docs[k]
                lib=engine(PROFILES_MKA[k])
                n=replace(link,last,image)
                last=image
                print('SDRAM PASS',k,rec['crc'],n,flush=True)
                val=dict(model=rec['model'],image=rec['image'],crc=rec['crc'],changed_bytes=n,serial=SER,fpga=old['fpga'],cases={})
                for key,q in cases().items():
                    val['cases'][key]=run_one(link,lib,key,q,rec['cases'][key])
                    save(out/(k+'-progress.json'),val)
                link.verify(0,last)
                assert link.call(host.RESET)[0]==0
                save(out/(k+'.json'),val)
    print('All checks complete. Last model',models[-1],docs[models[-1]][0]['crc'])
if __name__=='__main__':main()
