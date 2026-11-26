from pathlib import Path
import gzip,hashlib,json,os,random,re,unicodedata
ROOT=Path(__file__).resolve().parent
BASE=Path('/home/sad/kon-tiki-grounding-38632-b77bv1nk')
SUITE=BASE/'.build/mk61ai'
TRAIN=SUITE/'kon-tiki-archive-recovery-24h-20261120'
PARENT=SUITE/'kon-tiki-nested-12h-20261118/runs/2611181201/B/057600'
CHOICE=SUITE/'kon-tiki-quantity-roles-20261118/runs/choice/01600'
REPLAY=SUITE/'kon-tiki-own-errors-20261118/runs/replay/01200'
REMOTE=Path('/home/sad/kon-tiki-q4-retest-20261123')
COMMIT='99efdefeb77eb4bf8945001468f63cab4aa32491'
TOKENIZER='b17c2722f5a7940f144806c80e9c16412394b7006e6c1d03ba0f0f74e3a0b5e1'
QUOTAS={'quick':(40,32,32,24),'selection':(160,128,128,96),'closed':(320,256,256,192)}
GROUPS=('chain','role','applied','ordinary')
ANGLES=('DEG','RAD','GRAD')
REGS=tuple('R'+format(i,'X') for i in range(15))
def read(p): return json.loads(Path(p).read_bytes())
def enc(o): return json.dumps(o,ensure_ascii=False,sort_keys=True,separators=(',',':')).encode()
def digest(b):return hashlib.sha256(b).hexdigest()
def sha(p):return digest(Path(p).read_bytes())
def atomic(p,data):
    p=Path(p);p.parent.mkdir(parents=True,exist_ok=True)
    tmp=p.with_name(p.name+'.'+str(os.getpid())+'.tmp');tmp.write_bytes(data);tmp.replace(p)
def save(p,o):atomic(p,enc(o)+b'\n')
def freeze(p,o):
    p=Path(p)
    if p.exists(): assert read(p)==json.loads(enc(o)),str(p)
    else:save(p,o)
def jsonlines(p):
    p=Path(p)
    with (gzip.open(p,'rt') if p.suffix=='.gz' else p.open()) as f:
        for line in f:yield json.loads(line)
def packed(p,rows):
    raw=b''.join(enc(row)+b'\n' for row in rows);atomic(p,gzip.compress(raw,compresslevel=6,mtime=0))
def rng(*keys):return random.Random(int(digest(enc(keys))[:16],16))
def norm(s):
    s=unicodedata.normalize('NFKC',s).casefold().replace('ё','е')
    regs={}
    def reg(m):
        key=m[0];return regs.setdefault(key,' рег'+chr(1072+len(regs))+' ')
    s=re.sub(r'(?<![а-яa-z0-9])r[0-9a-e](?![а-яa-z0-9])',reg,s)
    s=re.sub(r'(?<![а-яa-z])\d+(?:[.,]\d+)?',' число ',s)
    return ' '.join(re.findall(r'[а-яa-z0-9]+',s))
def signature(s):return digest(norm(s).encode())
def paths(tree,above=()):
    if not isinstance(tree,list):return set()
    history=above+(tree[0],);out={history[-3:]} if len(history)>=3 else set()
    for a in tree[1:]:out.update(paths(a,history))
    return out
