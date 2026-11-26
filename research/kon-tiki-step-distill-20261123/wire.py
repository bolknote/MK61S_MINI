"""Bridge fresh supervision to the production tokenizer and SPEC compiler."""
import ctypes as ct
from decimal import Decimal
from step_common import *
from runtime import U8, UI

U16=ct.c_uint16
# Sorted in firmware order, excluding the forced WRITE. Compare to the training head by token ID.
VOC=(18,19,20,21,22,23,24,25,26,27,30,35,36,37,38,39,40,223,973,1007,1218,1277,1503,1568)
UNARY=('neg','pow10','exp','log10','ln','asin','acos','atan','sin','cos','tan','sqrt','square','reciprocal','abs','sign','int','frac')
BINARY=('+','-','*','/','pow')
class Codec:
    def __init__(self,weights):
        self.lib=lib=ct.CDLL(str(WORK/'codec.so'))
        lib.codec_open.argtypes=[ct.c_char_p]
        lib.encode_prompt.argtypes=[ct.c_char_p,UI,ct.POINTER(U16)]
        lib.encode_body.argtypes=[ct.c_char_p,ct.POINTER(U16)]
        lib.literal_at.argtypes=[UI];lib.literal_at.restype=ct.c_char_p
        lib.grammar_compile.argtypes=[ct.POINTER(U16),UI,ct.POINTER(U16),UI,ct.POINTER(ct.c_uint32),ct.POINTER(U8)]
        lib.step_trace.argtypes=[ct.c_char_p,UI,ct.POINTER(U16),ct.POINTER(U8),ct.POINTER(UI)]
        assert lib.codec_boot()==1 and lib.codec_open(str(weights).encode())==1
    def prompt(self,task,angle):
        out=(U16*1024)();n=self.lib.encode_prompt(task.encode(),ANGLES.index(angle),out)
        if n<=0:raise ValueError('prompt exceeds native window')
        pool=[];i=0
        while (p:=self.lib.literal_at(i)) is not None:pool.append(p.decode());i+=1
        return list(out[:n]),pool
    def encode(self,wire):
        out=(U16*513)();n=self.lib.encode_body(wire.encode(),out)
        if n<=0:raise ValueError('SPEC body tokenizer failed')
        return list(out[:n])
    def compile(self,ids):
        masks=(ct.c_uint32*len(ids))();code=(U8*105)()
        n=self.lib.grammar_compile((U16*len(ids))(*ids),len(ids),(U16*len(VOC))(*VOC),len(VOC),masks,code)
        if n<=0:raise ValueError('invalid native SPEC or token')
        assert all(v in VOC and masks[i]&(1<<VOC.index(v)) for i,v in enumerate(ids))
        return bytes(code[:n]).hex(' ').upper(),list(masks)
    def trace(self,text,angle):
        ids=(U16*512)();code=(U8*105)();size=UI()
        n=self.lib.step_trace(text.encode(),ANGLES.index(angle),ids,code,ct.byref(size))
        if n<0:raise RuntimeError('firmware trace integrity')
        return list(ids[1:n]),bytes(code[:size.value]).hex(' ').upper()
def spec_bytes(q,pool):
    def node(t):
        if isinstance(t,str):return [int(t[1:],16)]
        if isinstance(t,dict):
            if 'pi' in t:return [17]
            vals=[Decimal(p) for p in pool];v=Decimal(t['constant'])
            if v in vals:return [16,vals.index(v)]
            if v==100:return [32+UNARY.index('square'),16,vals.index(Decimal(10))]
            raise ValueError('constant absent in prompt '+str(v))
        op,*terms=t
        return [32+UNARY.index(op) if op in UNARY else 64+BINARY.index(op)]+sum((node(v) for v in terms),[])
    return bytes(([255] if q['store']=='X' else [int(q['store'][1:],16)])+node(q['tree'])).hex(' ').upper()
