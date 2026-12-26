"""Independent CPU traces, with the original v2 model, decoder and MK-61 emulator."""
from hardware import *
import ctypes as C
import gzip
import logits, runtime, field
import math
O=ROOT/'.build/kon-tiki-setun-opchoice-20261221'
PROFILES_MKA={'base':O/'evaluation/base/model.mka','contrast':O/'evaluation/contrast/model.mka',
              'inside':O/'depth/evaluation/inside/model.mka','retain':O/'depth/evaluation/retain/model.mka'}
def build(fast=True):
    # Keep the instrumented evaluator from the published 512 test. Vary only the capture offset.
    target=B/('native' if fast else 'native-expf')
    target.mkdir(exist_ok=True)
    lib=D/'oracle'
    fw=lib/'firmware';code=fw/'code'
    src=(code/'mk61_ai_model.cpp').read_text()
    assert src.count('if (position_ >= 512)')==1
    src=src.replace('if (position_ >= 512)','if (position_ >= capture_start)').replace('std::uint32_t positions[1024][27] = {};','std::uint32_t capture_start=512;\n  std::uint32_t positions[1024][27] = {};')
    (target/'instrument.cpp').write_text(src)
    modules='mk61_ai_linear mk61_ai_tokenizer mk61_ai_harness mk61_ai_tools mk61_ai_agent mk61_ai_grammar mk61_ai_spec mk61_ai_direct mk61emu_core'.split()
    flags=['-O3','-fPIC','-ffp-contract=off','-DMK61_AI_FAST_MATH='+str(int(fast))]
    subprocess.run(['cc',*flags,'-std=c11','-c',code/'mk61_ai_kernels.c','-o',target/'kernels.o'],check=True)
    subprocess.run(['c++',*flags,'-mcpu=native','-std=c++17','-shared','-DMK61_CORE_STANDALONE=1','-DMK61_CORE_HOT_TABLES_IN_SRAM=0',
        '-I'+str(fw),'-I'+str(code),target/'instrument.cpp',*[code/(name+'.cpp') for name in modules],lib/'native_bridge.cpp',target/'kernels.o','-o',target/'native.so'],check=True)
def cases():
    with gzip.open(O/'manual.gz')as fp:manual=list(map(json.loads,fp))
    ref=read(O/'reference.json')
    assert sha((O/'manual.gz').read_bytes())==ref['manual']
    assert ref['flags']['manual'][46:48]==[0,0]
    assert manual[46]['facts']==manual[47]['facts'] and manual[46]['regs']==manual[47]['regs']
    assert manual[46]['code']=='62 69 13 50' and manual[47]['code']=='62 69 12 50'
    return {**{'square_'+q['id']:q for q in logits.FIELD},'grid_ratio':manual[46],'grid_size':manual[47]}
def engine(mka,fast=True):
    runtime.ROOT=B/('native' if fast else 'native-expf')
    lib=runtime.library(mka)
    assert lib.configure(0,None,0,None)==5242880
    lib.read_kv.restype=C.c_void_p
    lib.compile_tokens.argtypes=[C.c_char_p,C.c_uint,C.POINTER(C.c_uint16),C.c_uint,C.POINTER(C.c_uint8)]
    return lib
def execute(e,q,ids):
    code=(C.c_uint8*105)()
    n=e.compile_tokens(q['task'].encode(),runtime.ANGLES.index(q['angle']),(C.c_uint16*len(ids))(*ids),len(ids),code)
    assert 0<n<=105,(q['task'],ids)
    program=bytes(code[:n]).hex(' ').upper()
    if 'id' in q:
        size,x,y=field.inputs(q['id'])
    else:
        xs=[];ys=[]
        for i in range(64):
            row=[float(2+((i*13+j*3)%41)) for j in range(16)]
            row[2]=float(i+18);row[9]=float(1+i%15)
            want=row.copy()
            want[15]=row[2]/row[9] if q['code']=='62 69 13 50'else row[2]*row[9]
            xs.append(row);ys.append(want)
        size,x,y=runtime.bank_arrays(xs,ys)
    rows=[]
    for i in range(size):
        v=runtime.audit(e,q['angle'],program,runtime.bank_arrays([x[16*i:16*i+16]],[y[16*i:16*i+16]]))
        rows.append([v['passed'],v.get('actual'),v.get('mismatch')])
    return dict(hex=program,results=rows,passed=sum(v[0]for v in rows))
def trace(lib,key,q):
    # The last prompt token drives the first generated token, so it is counted as decode.
    offset=512 if 'id' in q else len(q['x'])-1
    C.c_uint32.in_dll(lib,'capture_start').value=offset
    rows=(C.c_uint32*27*1024).in_dll(lib,'positions')
    C.memset(C.addressof(rows),0,C.sizeof(rows))
    answer=runtime.predict(lib,q,cold=True)
    ids=(C.c_uint16*1024)()
    count=lib.copy_tokens(ids)
    assert answer['version']==1 and answer['reused']==0 and count==offset+answer['output'] and answer['prompt']+3==offset,(key,answer,count,offset)
    if 'id' not in q:assert ids[:offset+1]==q['x']
    assert all(r[0] and not r[2] for r in rows[:offset])
    dec=[]
    for j in range(offset,count):
        h,p,n,*sel=rows[j]
        assert 0<n<=24 and p in sel[:n] and (j+1==count or p==ids[j+1])
        dec.append([j+1,ids[j],p,f'{h:08x}',sel[:n]])
    memory=C.string_at(lib.read_kv(),5242880)
    def crc(n):
        return [f'{zlib.crc32(memory[i:i+n*512]):08x}' for i in range(0,len(memory),524288)]
    result=execute(lib,q,[z[2] for z in dec])
    assert result['hex']==answer['code']
    return dict(task=q['task'],angle=q['angle'],prefill=offset,ids=list(ids[:offset]),hashes=[f'{r[0]:08x}'for r in rows[:offset]],decode=dec,
                kv=[crc(offset),crc(count)],evaluation=result)
def make(k,path):
    out=B/('oracle-'+k)
    out.mkdir(exist_ok=True)
    fixture=k=='control'
    raw=path.read_bytes()
    if not fixture:
        s=read(ROOT/'research'/O.name/'summary.json')
        assert sha(raw)==s['models'][k]['model']
        ans=read(path.parent/'answers.json')['answers']['manual']
    data,meta=export.pack(raw,compact_trit_ffn=True)
    assert len(data)==1481120 and struct.unpack_from('<I',data,28)[0]==zlib.crc32(raw)
    (out/'model.tng').write_bytes(data)
    lib=engine(path)
    rec=dict(model=sha(raw),image=sha(data),crc=f'{zlib.crc32(data):08x}',native=sha((B/'native/native.so').read_bytes()),cases={})
    for key,q in cases().items():
        if fixture and 'id'not in q:continue
        row=trace(lib,key,q)
        if fixture:
            ref=read(BOARD/'oracles.json')['packed']['cases'][key]
            assert row['ids']==ref['prompt_ids'] and row['hashes']==ref['prefill_hashes']
            assert [v[:4] for v in row['decode']]==ref['decode'] and row['kv']==[ref['kv_prefill'],ref['kv_decode']]
            assert row['evaluation']['hex']==ref['hex'] and row['evaluation']['passed']==ref['emulator_passed']
        if key.startswith('grid'):
            prev=ans[46 if key=='grid_ratio' else 47]
            row['training_hex']=prev[1]
            row['same_as_training']=prev[1]==row['evaluation']['hex']
            if not row['same_as_training']:print('training vs board host',k,key,prev[1],row['evaluation']['hex'])
        rec['cases'][key]=row
        print('CPU',k,key,row['prefill'],len(row['decode']),row['evaluation']['hex'],row['evaluation']['passed'],flush=True)
    save(out/'oracle.json',rec)
    print('SEALED',k,rec['crc'],rec['image'],flush=True)
if __name__=='__main__':
    if 'build' in sys.argv:build()
    make('control',BOARD/'packed/MODEL.MKA')
    for k,path in PROFILES_MKA.items():make(k,path)
