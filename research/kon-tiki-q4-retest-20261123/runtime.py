import ctypes as C
from paths import *
U8=C.c_uint8
DB=C.c_double
UI=C.c_uint
class Output(C.Structure):
    _fields_=[(k,UI) for k in ('prompt','prefill','reused','output','size','version','attempts')]+[('code',U8*105),('spec',C.c_char*1025)]
def library(model=None):
    lib=C.CDLL(str(ROOT/'native.so'))
    lib.open_model.argtypes=[C.c_char_p]
    lib.predict.argtypes=[C.c_char_p,UI,C.c_bool,C.POINTER(Output)]
    lib.rom.argtypes=[C.POINTER(U8),UI,UI,UI,C.POINTER(DB),C.POINTER(DB),C.POINTER(UI),C.POINTER(DB),C.POINTER(UI)]
    assert lib.boot()==1
    if model:assert lib.open_model(str(model).encode())==1
    return lib
def predict(lib,q,cold=False):
    r=Output();assert lib.predict(q['task'].encode(),ANGLES.index(q['angle']),cold,C.byref(r))==1,q['task']
    return dict(code=bytes(r.code[:r.size]).hex(' ').upper(),spec=r.spec.decode().strip(),prompt=r.prompt,output=r.output,
                reused=r.reused,prefill=r.prefill,attempts=r.attempts,version=r.version)
def bank_arrays(inputs,outputs):
    assert len(inputs)==len(outputs) and all(len(r)==16 for r in [*inputs,*outputs])
    cls=DB*(16*len(inputs));return len(inputs),cls(*(v for r in inputs for v in r)),cls(*(v for r in outputs for v in r))
def audit(lib,angle,code,bank):
    if not code:return dict(passed=0,first=None,status='no_program')
    b=bytes.fromhex(code);n,x,y=bank;idx=UI();got=DB();mask=UI()
    k=lib.rom((U8*len(b))(*b),len(b),ANGLES.index(angle),n,x,y,C.byref(idx),C.byref(got),C.byref(mask))
    assert 0<=k<=n
    return dict(passed=k,first=None if idx.value==n else idx.value,actual=None if idx.value==n else (got.value if abs(got.value)<1e300 else None),mismatch=mask.value)
