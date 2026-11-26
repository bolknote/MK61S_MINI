"""Run the one-off test locally and submit its CPU evaluation on the training server."""
import contextlib,fcntl,os,signal,subprocess,sys,time,urllib.request
from remote_io import *
from authors import CACHE,MODELS
DS_TUNNEL=['ssh','-o','BatchMode=yes','-o','ExitOnForwardFailure=yes','-o','ConnectTimeout=12',
           '-o','ServerAliveInterval=25','-o','ServerAliveCountMax=3','-NT',
           '-L','127.0.0.1:19546:172.18.141.21:8000','-J','ru3.gt.b-m-z.ru','172.18.141.21']
QW_TUNNEL=['ssh','-o','BatchMode=yes','-o','ExitOnForwardFailure=yes','-o','ConnectTimeout=12',
           '-o','ServerAliveInterval=25','-o','ServerAliveCountMax=3','-NT',
           '-L','127.0.0.1:19547:127.0.0.1:8000','-J','ru3.gt.b-m-z.ru,172.18.141.231,85.233.64.133',
           '-p','6000','sad@10.224.64.2']

def handle(sig,frame):
    raise KeyboardInterrupt()

def register_model(port, expected):
    try:
        with urllib.request.urlopen(port+'/v1/models',timeout=8) as f:
            return expected in {m['id'] for m in json.load(f)['data']}
    except (OSError,ValueError,KeyError):
        return False

def stop(process):
    if process.poll() is None:
        process.terminate()
        try:process.wait(8)
        except subprocess.TimeoutExpired:process.kill();process.wait()

def prepare():
    if (ROOT/'seal.json').exists():
        return
    commands={'ds':DS_TUNNEL,'qwen':QW_TUNNEL}
    with contextlib.ExitStack() as stack:
        processes={}
        def connect(key):
            url,model=MODELS[key]
            if register_model(url,model):
                return
            p=subprocess.Popen(commands[key],stdin=subprocess.DEVNULL)
            processes[key]=p
            stack.callback(stop,p)
            for _ in range(12):
                time.sleep(1)
                if register_model(url,model):
                    return
                if p.poll() is not None:break
            print('Waiting for SSH/API',key,flush=True)
        for k in commands:connect(k)
        with (CACHE/'author.log').open('ab') as log:
            proc=subprocess.Popen([sys.executable,'-u',str(ROOT/'authors.py')],cwd=ROOT,
                                  stdout=log,stderr=log,stdin=subprocess.DEVNULL)
            stack.callback(stop,proc)
            while proc.poll() is None:
                for k,p in list(processes.items()):
                    if p.poll() is not None:connect(k)
                time.sleep(10)
        if proc.returncode:raise RuntimeError('authors exited '+str(proc.returncode))
    assert (ROOT/'seal.json').is_file()

def retrieve_finished_evaluation():
    from collect import collect
    check=intro+"""
import time
result=e/'final-scores.json'; state=e/'eval-status.json'
for _ in range(9):
 if result.is_file() and state.is_file() and json.loads(state.read_bytes()).get('phase')=='complete':
  print('complete');break
 if state.is_file() and json.loads(state.read_bytes()).get('phase')=='error':
  print(state.read_text());break
 time.sleep(5)
else: print('running')
"""
    while True:
        try:
            state=call(check,timeout=58).decode().strip()
            if state=='complete':
                collect()
                return
            if state!='running':
                raise ValueError('Evaluation stopped: '+state)
        except (OSError,RuntimeError) as error:
            print('Retrying result transfer',str(error)[:300],flush=True)
            time.sleep(30)

def main():
    CACHE.mkdir(parents=True,exist_ok=True)
    with (CACHE/'controller.lock').open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        result=ROOT/'final-scores.json'
        state=ROOT/'eval-status.json'
        seal=ROOT/'seal.json'
        if (ROOT/'REPORT.md').is_file() and result.is_file() and state.is_file() and seal.is_file():
            status=read(state)
            final=read(result)
            if status.get('phase')=='complete' and status.get('results_sha')==sha(result) and final['seal']==sha(seal):
                expected=[ROOT/'scores/closed'/name/file for name in final['closed']
                          for file in ('predictions.jsonl.gz','summary.json')]
                if (ROOT/'paired-results.json').is_file() and all(p.is_file() for p in expected):
                    return
        prepare()
        panelpaths=['panels/'+s+'/'+n+'.jsonl.gz' for s in QUOTAS for n in ('tasks','banks')]
        source=['evaluate_remote.py','paired.py','runtime.py','model_pack.py','paths.py','authors.py',
                'semantics.py','design.py','protocol.json','native-policy.json','held-paths.json','seal.json']
        upload({x:(ROOT/x).read_bytes() for x in source+panelpaths})
        previous=call(intro+"""
p=e/'final-scores.json'
print(json.loads(p.read_text())['seal'] if p.is_file() else '')
""").decode().strip()
        if previous==sha(seal):
            retrieve_finished_evaluation()
            return
        pid=detached('evaluation',['nice','-n','5','python3','-u','evaluate_remote.py'])
        save(ROOT/'remote-submission.json',dict(pid=pid,remote=str(REMOTE),seal=sha(ROOT/'seal.json'),
                                               submitted_at=time.time()))
        print('Sealed panels and submitted native CPU job',pid,flush=True)
        retrieve_finished_evaluation()
if __name__=='__main__':
    signal.signal(signal.SIGTERM,handle)
    main()

