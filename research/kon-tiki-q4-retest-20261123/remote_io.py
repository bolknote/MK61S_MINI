import io,os,shlex,subprocess,tarfile,tempfile,time
from paths import *
SSH=['ssh','-o','BatchMode=yes','-o','ConnectTimeout=12','-o','ControlMaster=auto','-o','ControlPersist=180','-o','ControlPath=/tmp/kt23-eval-%r-%h-%p','-o','ServerAliveInterval=20','-J','ru3.gt.b-m-z.ru,172.18.141.231,85.233.64.133','-p','6000','sad@10.224.64.2']
def call(src,data=None,timeout=180):
    for attempt in range(4):
        try:
            p=subprocess.run([*SSH,'python3 -c '+shlex.quote(src)],input=data,capture_output=True,timeout=timeout)
            if not p.returncode:return p.stdout
            if p.returncode!=255:raise RuntimeError(p.stderr.decode(errors='replace')[-2500:])
            error=p.stderr.decode(errors='replace')[-800:]
        except subprocess.TimeoutExpired:error='SSH timed out'
        time.sleep(1+attempt)
    raise RuntimeError(error)
intro=f"from pathlib import Path\nimport json,sys,subprocess,tarfile,hashlib,io,os\ne=Path({str(REMOTE)!r})\n"
def upload(files):
    buf=io.BytesIO();hs={n:digest(b) for n,b in files.items()}
    with tarfile.open(fileobj=buf,mode='w:gz',compresslevel=2) as t:
        for n,b in files.items():
            x=tarfile.TarInfo(n);x.size=len(b);t.addfile(x,io.BytesIO(b))
    cmd=intro+f'h={hs!r}\n'+"""
e.mkdir(mode=0o700,exist_ok=True)
with tarfile.open(fileobj=sys.stdin.buffer,mode='r|gz') as t:
 for m in t:
  assert m.isfile() and m.name in h and '..' not in m.name.split('/') and not m.name.startswith('/')
  p=e/m.name;p.parent.mkdir(parents=True,exist_ok=True);b=t.extractfile(m).read()
  assert hashlib.sha256(b).hexdigest()==h[m.name]
  if p.is_file() and hashlib.sha256(p.read_bytes()).hexdigest()==h[m.name]:continue
  if p.is_file() and (e/'selection-lock.json').exists() and m.name.endswith('.py'):raise ValueError('sealed source: '+m.name)
  tmp=p.with_name(p.name+'.upload');tmp.write_bytes(b);tmp.replace(p)
print(len(h))
"""
    assert int(call(cmd,buf.getvalue(),240))==len(hs)
def fetch(names,dest=ROOT):
    cmd=intro+f'names={names!r}\n'+"""
with tarfile.open(fileobj=sys.stdout.buffer,mode='w|gz') as t:
 for n in names:
  p=e/n;assert p.is_file();t.add(p,arcname=n,recursive=False)
"""
    raw=call(cmd,timeout=240)
    with tarfile.open(fileobj=io.BytesIO(raw),mode='r:gz') as t:
        assert set(t.getnames())==set(names)
        for m in t:
            assert m.isfile() and m.name in names
            data=t.extractfile(m).read();p=dest/m.name;atomic(p,data)
def detached(tag,args):
    cmd=intro+f'tag={tag!r}\nargs={args!r}\n'+"""
import fcntl
with (e/(tag+'.start.lock')).open('a') as f:
 fcntl.flock(f,fcntl.LOCK_EX);pf=e/(tag+'.pid')
 if pf.exists():
  pid=int(pf.read_text());p=Path('/proc')/str(pid)
  if p.exists() and os.path.realpath(p/'cwd')==str(e) and (p/'stat').read_text().split(') ',1)[1][0]!='Z':
   print(pid);sys.exit()
 with (e/(tag+'.log')).open('ab') as log:
  proc=subprocess.Popen(args,cwd=e,stdin=subprocess.DEVNULL,stdout=log,stderr=log,start_new_session=True)
 pf.write_text(str(proc.pid));print(proc.pid)
"""
    return int(call(cmd))
def boot():
    p=ROOT.parents[1];files={f.name:f.read_bytes() for f in ROOT.glob('*.py') if f.name!='remote_io.py'}
    files['native_bridge.cpp']=(ROOT/'native_bridge.cpp').read_bytes();files['template.mka']=(p/'.build/tangnano20k/hybrid-512/model.mka').read_bytes()
    files['server-completion.json']=(p/'.build/mk61ai/kon-tiki-archive-recovery-24h-20261120/server-completion.json').read_bytes()
    bundle=subprocess.check_output(['git','archive',COMMIT,'code','tests/mk61_ai_eval.cpp','research/mk61-agent-20261106/full_isa_math.py'],cwd=p)
    with tarfile.open(fileobj=io.BytesIO(bundle),mode='r:') as t:
        for m in t:
            if m.isfile() and m.name.startswith(('code/','tests/')):files['firmware/'+m.name]=t.extractfile(m).read()
            elif m.isfile() and m.name.endswith('/full_isa_math.py'):files['full_isa_math.py']=t.extractfile(m).read()
    upload(files)
    cmd=intro+"""
sources=['mk61_ai_model.cpp','mk61_ai_linear.cpp','mk61_ai_tokenizer.cpp','mk61_ai_harness.cpp','mk61_ai_tools.cpp','mk61_ai_agent.cpp','mk61_ai_grammar.cpp','mk61_ai_spec.cpp','mk61_ai_direct.cpp','mk61emu_core.cpp']
subprocess.run(['gcc','-O3','-fPIC','-ffp-contract=off','-std=c11','-c','firmware/code/mk61_ai_kernels.c','-o','kernels.o'],cwd=e,check=True)
subprocess.run(['g++','-O3','-march=native','-ffp-contract=off','-fPIC','-shared','-Wl,-z,defs','-std=c++17','-DMK61_CORE_STANDALONE=1','-DMK61_CORE_HOT_TABLES_IN_SRAM=0','-Ifirmware','-Ifirmware/code',*['firmware/code/'+n for n in sources],'native_bridge.cpp','kernels.o','-o','native.so'],cwd=e,check=True)
for m in ('parent-B','choice','replay'):
 subprocess.run(['python3','-c','from model_pack import *; p=make('+repr(m)+');print(p.name,sha(p))'],cwd=e,check=True)
"""
    print(call(cmd,timeout=180).decode(),flush=True)
if __name__=='__main__':
    import sys
    if sys.argv[1]=='boot':boot()
    elif sys.argv[1]=='push':upload({n:(ROOT/n).read_bytes() for n in sys.argv[2:]})
    elif sys.argv[1]=='get':fetch(sys.argv[2:])
    elif sys.argv[1]=='start':print(detached(sys.argv[2],sys.argv[3:]),flush=True)
