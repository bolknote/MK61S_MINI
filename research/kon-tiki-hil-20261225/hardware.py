"""Cold 512+12 on the physical Tang, SRAM and SDRAM only. Requires a single FT2232 UID."""
import fcntl, hashlib, json, lzma, os, struct, subprocess, sys, time, zlib
from pathlib import Path
from contextlib import contextmanager
if not __debug__: raise RuntimeError("Run without -O")
ROOT=Path(__file__).resolve().parents[2]
R=ROOT/'research/kon-tiki-attention-20261216'
D=ROOT/'.build'/R.name
B=ROOT/'.build'/Path(__file__).resolve().parent.name
P=ROOT/'ports/tangnano20k'
sys.path[:0]=[str(ROOT/'tests/tang_trit32'),str(P),str(R)]
import board_profile as bp
import export,host
SER='2025030317'
PROFILES={216:'flow',240:'clock240',252:'clock252'}
LOADER=D/'deps/prev/oss-cad-suite/bin/openFPGALoader'
BOARD=D/'board'
def read(p):return json.loads(p.read_bytes())
def sha(b):return hashlib.sha256(b).hexdigest()
def save(p,v):
    tmp=p.with_suffix('.partial')
    tmp.write_text(json.dumps(v,indent=2,ensure_ascii=False)+'\n')
    tmp.replace(p)
def verify():
    B.mkdir(exist_ok=True,parents=True)
    for k,h in read(BOARD/'package.json')['files'].items():assert sha((BOARD/k).read_bytes())==h,k
    image=(D/'model.tng').read_bytes()
    model=(BOARD/'packed/MODEL.MKA').read_bytes()
    assert export.pack(model,compact_trit_ffn=True)[0]==image
    assert zlib.crc32(image)==0x613ee11e and zlib.crc32((BOARD/'packed/image.bin').read_bytes())==0x685e6981
    assert sha((D/'oracle/native.so').read_bytes())=='82b1a6dad4c5557c4be0542f65db5f42442aa887793964a301593805164af27d'
    records=read(BOARD/'oracles.json')['packed']
    s=dict(serial=SER,model=sha(model),image=sha(image),profiles={})
    assert records['model_sha256']==sha(model)
    for rate,key in PROFILES.items():
        doc=read(R/(key+'.json'))
        assert doc['clocks_mhz']==[108,rate//4,rate]
        bit=doc['candidate']
        sta=bit.get('route_report') or doc['routes'][bit['route']]
        raw=(R/bit['archive']).read_bytes()
        assert bit['archive_sha256']==sha(raw) and bit['repacked_identical']
        data=lzma.decompress(raw)
        assert sha(data)==bit['bitstream_sha256']==sta['image_sha256']
        assert sta['pass'] and len(sta['timing'])==3
        assert all(t['achieved']>=t['constraint'] for t in sta['timing'].values())
        assert doc['image_sha256']==s['image'] and doc['model_sha256']==s['model']
        for name,ref in records['cases'].items():
            test=doc['tests'][name];v=test.get('oracle',test)
            assert test['emulator']==[ref['emulator_passed'],ref['emulator_total']]
            assert v['hex']==ref['hex']
            hashes=[int(x,16) for x in ref['prefill_hashes']+[t[3]for t in ref['decode']]]
            assert v['positions_sha256']==sha(struct.pack('<524I',*hashes))
            assert test['host']['crc32']=={'512':ref['kv_prefill'],'524':ref['kv_decode']}
            if 'decode' in v:assert [x[:4]for x in v['decode']]==ref['decode']
            else:assert v['tokens']==[x[2] for x in ref['decode']]
        dst=B/(str(rate)+'.fs')
        if not dst.exists():dst.write_bytes(data)
        assert sha(dst.read_bytes())==sha(data)
        s['profiles'][rate]=dict(bit=sha(data),sta=sta['timing'],rtl=doc['mean']['fast' if rate!=216 else 'kv-flow-block-early'])
        print('STA + RTL + oracle PASS',rate,sha(data),flush=True)
    save(B/'verified.json',s)
    return s
@contextmanager
def lock():
    with (B/'tang.lock').open('a')as f:
        fcntl.flock(f,fcntl.LOCK_EX|fcntl.LOCK_NB)
        yield
def load(rate,seal,out):
    port=bp.port_for(SER)
    assert port=='/dev/cu.usbserial-'+SER+'1'
    fs=B/(str(rate)+'.fs')
    assert sha(fs.read_bytes())==seal['profiles'][rate]['bit']
    cmd=[str(LOADER),'-b','tangnano20k','--usb-serial-num',SER,'--write-sram',str(fs)]
    print('SRAM',rate,port,flush=True)
    with (out/'jtag.log').open('wb')as f:
        subprocess.run(cmd,stdout=f,stderr=subprocess.STDOUT,check=True,timeout=40)
    time.sleep(.65)
    assert bp.port_for(SER)==port
    return port
def identify(link):
    assert link.call(host.ID)==(0x54323031,108000000,host.SDRAM_BYTES)
    assert link.call(host.FEATURES,5)==(export.COMPACT_W3A3_PACKAGE_MAGIC,4,24)
def put(link,image):
    before=link.call(host.CRC,0,struct.pack('<I',len(image)))[0]
    print('SDRAM',hex(before),'target',hex(zlib.crc32(image)),flush=True)
    if before!=zlib.crc32(image):link.write(0,image)
    link.verify(0,image)
    print('model CRC PASS',flush=True)
def run(rate,seal,out):
    out.mkdir()
    port=load(rate,seal,out)
    result=dict(profile=rate,fpga=seal['profiles'][rate]['bit'],serial=SER,model=seal['model'],cases={})
    image=(D/'model.tng').read_bytes()
    assert sha(image)==seal['image']
    with host.connect(port) as link:
        identify(link)
        put(link,image)
        for name,ref in read(BOARD/'oracles.json')['packed']['cases'].items():
            print('cold',rate,name,flush=True)
            result['cases'][name]=bp.run(link,BOARD,name,ref,out,4)
            save(out/'progress.json',result)
        link.verify(0,image)
        assert link.call(host.RESET)[0]==0
    pre,dec=[sum(v['counters'][k]['total'] for v in result['cases'].values()) for k in ('prefill','decode')]
    result.update(prefill_s=pre/216e6,decode_ms=dec/216e3/12,total_s=(pre+dec)/216e6)
    save(out/'profile.json',result)
    print('HARDWARE PASS',rate,result['prefill_s'],result['decode_ms'],flush=True)
if __name__=='__main__':
    seal=verify()
    if sys.argv[1:]:
        assert sys.argv[1]=='board'
        with lock():
            for arg in sys.argv[2:]:
                rate=int(arg.split('-')[0]);assert rate in PROFILES and '/' not in arg
                run(rate,seal,B/arg)
