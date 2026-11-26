import ast,math,sys
from functools import lru_cache
from paths import *
if not (ROOT/'full_isa_math.py').is_file():sys.path.insert(0,str(ROOT.parent/'mk61-agent-20261106'))
from full_isa_math import compile_expr
from runtime import audit,bank_arrays,library
UNARY=('abs','neg','square','sqrt','reciprocal','sign','frac','int','cos','sin','atan')
BINARY=('+','-','*','/')
TYPES={'real','positive','nonnegative','count','countpos','percent','angle'}
OPS={ast.Add:'+',ast.Sub:'-',ast.Mult:'*',ast.Div:'/'}
def parse(s):
    if len(s)>220:raise ValueError('long expression')
    def node(v):
        if isinstance(v,ast.Name):
            if v.id.upper() in REGS:return v.id.upper()
            if v.id=='pi':return {'pi':True}
        if isinstance(v,ast.Constant) and type(v.value) in (int,float) and abs(v.value)<=10000:return {'constant':str(v.value)}
        if isinstance(v,ast.Call) and isinstance(v.func,ast.Name) and v.func.id.lower() in UNARY and len(v.args)==1 and not v.keywords:
            return [v.func.id.lower(),node(v.args[0])]
        if isinstance(v,ast.UnaryOp) and isinstance(v.op,ast.USub):return ['neg',node(v.operand)]
        if isinstance(v,ast.BinOp) and type(v.op) in OPS:return [OPS[type(v.op)],node(v.left),node(v.right)]
        raise ValueError('unsupported expression')
    tree=ast.parse(s.strip().replace('−','-').replace('×','*'),mode='eval')
    if sum(1 for _ in ast.walk(tree))>75:raise ValueError('complex expression')
    return node(tree.body)
def text(t):
    if isinstance(t,str):return t
    if isinstance(t,dict):return t.get('constant','pi')
    if len(t)==2:return f'{t[0]}({text(t[1])})'
    return '('+text(t[1])+t[0]+text(t[2])+')'
def registers(t):
    if isinstance(t,dict):return set()
    if isinstance(t,str):return {t}
    return set().union(*(registers(b) for b in t[1:]))
def numeric(t,x,a):
    if isinstance(t,str):return x[int(t[1:],16)]
    if isinstance(t,dict):return math.pi if 'pi' in t else float(t['constant'])
    op=t[0];u=numeric(t[1],x,a)
    if op in BINARY:
        v=numeric(t[2],x,a)
        if op=='+':return u+v
        if op=='-':return u-v
        if op=='*':return u*v
        return u/v
    if op=='sign':return (u>0)-(u<0)
    if op=='abs':return abs(u)
    if op=='neg':return -u
    if op=='int':return math.trunc(u)
    if op=='frac':return u-math.trunc(u)
    if op=='square':return u*u
    if op=='sqrt':return math.sqrt(u)
    if op=='reciprocal':return 1/u
    if op=='atan':return math.atan(u)/a
    if op=='sin':return math.sin(u*a)
    if op=='cos':return math.cos(u*a)
    raise ValueError(op)
def target(q,case):
    a={'RAD':1.,'DEG':math.pi/180,'GRAD':math.pi/200}[q['angle']]
    y=numeric(q['tree'],case,a)
    if not math.isfinite(y) or abs(y)>5e8:raise ValueError('outside test domain')
    out=list(case);out[15]=float(y)
    if q['store']!='X':out[int(q['store'][1:],16)]=float(y)
    return out
def code(q):
    b=compile_expr(q['tree'])+([] if q['store']=='X' else [64+int(q['store'][1:],16)])+[80]
    if len(b)>105:raise ValueError('program too long')
    return bytes(b).hex(' ').upper()
def domain(st,rr):
    result={}
    for part in st.replace(';',',').split(','):
        if not part.strip():continue
        reg,k=part.strip().replace(':','=').split('=')
        reg=reg.strip().upper();k=k.strip().lower()
        if reg not in rr or k not in TYPES:raise ValueError('invalid domain')
        result[reg]=k
    if set(result)!=set(rr):raise ValueError('untyped inputs')
    return result
def relations(s,rr):
    checks=[]
    for w in s.replace(';',',').split(','):
        if not w.strip() or w.strip().lower() in ('none','нет','-'):continue
        m=re.fullmatch(r'(R[0-9A-E])\s*(>=|>|<=|<)\s*(R[0-9A-E]|\d+(?:\.\d+)?)',w.strip().upper())
        if not m or m[1] not in rr or (m[3].startswith('R') and m[3] not in rr):raise ValueError('unsupported domain relation')
        checks.append(list(m.groups()))
    return checks
def allowed(x,rels):
    for u,op,v in rels:
        l=x[int(u[1:],16)];r=x[int(v[1:],16)] if v.startswith('R') else float(v)
        if not {'>':l>r,'<':l<r,'>=':l>=r,'<=':l<=r}[op]:return False
    return True
def inputs(keys,types,rels,angle,seedno,trees):
    r=rng('physical-cases-v3',seedno);out=[];ys=[];cache=set();edge=[0,1,-1,.5,-.5,2,-2,3.25,-4.75,17,-23,90,-90,.125,-.125,7]
    for i in range(3500):
        boundary=len(out)%2==0
        x=[]
        for j in range(16):
            k=types.get(REGS[j] if j<15 else 'X','real')
            if k=='percent':v=r.choice([0,100,1,50,99,2.5,12.5]) if boundary else r.randrange(1,1000)/10
            else:
                v=r.choice(edge) if boundary else r.choice([-1,1])*r.randrange(1,335)/8
                if k in ('count','countpos'):v=int(abs(v))
                if k in ('positive','nonnegative'):v=abs(v)
                if k in ('positive','countpos') and not v:v=1
            x.append(v)
        if not allowed(x,rels):continue
        signature=tuple(x[int(v[1:],16)] for v in keys)
        if signature in cache and len(keys)>1:continue
        try:y=[target({'tree':t,'angle':angle,'store':'X'},x)[-1] for t in trees]
        except (ValueError,ArithmeticError):continue
        out.append(x);ys.append(y);cache.add(signature)
        if len(out)==64:break
    if len(out)<64:raise ValueError('too few physical cases')
    return out,ys
@lru_cache
def engine():return library()
def prepare(unit):
    keys=sorted(set.union(*(registers(q['tree']) for q in unit)))
    types=unit[0]['types'];rels=unit[0]['relations']
    trees=[q['tree'] for q in unit];banks,ys=inputs(keys,types,rels,unit[0]['angle'],unit[0]['pair'],trees)
    for j,q in enumerate(unit):
        q['reference_code']=code(q);by=[target(q,x) for x in banks]
        test=bank_arrays(banks,by);result=audit(engine(),q['angle'],q['reference_code'],test)
        if result['passed']!=64:raise ValueError('gold fails ROM')
        if len({round(v[j],7) for v in ys})<2:raise ValueError('constant answer')
        for alt in q.pop('reviews',[]):
            if any(not math.isclose(target(dict(q,tree=alt),x)[-1],y[-1],abs_tol=2e-8,rel_tol=1e-7) for x,y in zip(banks,by)):
                raise ValueError('blind solution disagrees')
        # Verify the other member of a contrast fails for real numerical reasons.
        if len(unit)==2:
            foil=dict(unit[1-j],store=q['store'])
            failures=sum(not math.isclose(y[0],y[1],abs_tol=1e-5,rel_tol=5e-6) for y in ys)
            if failures<16 or audit(engine(),q['angle'],code(foil),test)['passed']>48:raise ValueError('weak contrast')
        q['bank_hash']=digest(enc([banks,by]))
    return unit
def make_bank(q,other=None):
    us=[q] if other is None else sorted([q,other],key=lambda v:v['side'])
    keys=sorted(set.union(*(registers(v['tree']) for v in us)))
    x,_=inputs(keys,us[0]['types'],us[0]['relations'],q['angle'],us[0]['pair'],[v['tree'] for v in us])
    y=[target(q,i) for i in x]
    assert digest(enc([x,y]))==q['bank_hash'],q['id']
    return x,y
