"""Supervise the four read-only-input Docker jobs; only each result directory is writable."""
from concurrent.futures import ThreadPoolExecutor
import fcntl, os, subprocess, time, traceback
from settings24 import *
from gpu import IMAGE

def command(rep,arm):
    name=f'kt24-nov24-s{rep}-{arm.lower()}';card=rep-1
    args=['sudo','-n','docker','run','--rm','--init','--network=none','--gpus',f'device={card}','--name',name,
          '--user',f'{os.getuid()}:{os.getgid()}','-e','HF_HOME=/tmp/hf','-e','HF_HUB_OFFLINE=1',
          '-e','TRANSFORMERS_OFFLINE=1','-e','PYTHONDONTWRITEBYTECODE=1','-e','OMP_NUM_THREADS=2','-e','MKL_NUM_THREADS=2',
          '-v',f'{BASE}:/work:ro','-v',f'{BASE}:{BASE}:ro','-v',f'{PRIOR}:{PRIOR}:ro','-v',f'{STEP}:{STEP}:ro']
    readonly=['settings24.py','fit24.py','course24.py','design24.py','protocol.json','design.json','course']
    writable=['coord','runs/'+f's{rep}-{arm}']
    for f in writable:(HERE/f).mkdir(exist_ok=True,parents=True)
    for f in readonly+writable:
        mode='rw' if f in writable else 'ro';args+=['-v',f'{HERE/f}:{HERE/f}:{mode}']
    return name,args+['-w','/work','--entrypoint','python3',IMAGE,'-B','-u',str(HERE/'fit24.py'),str(rep),arm]
def worker(rep,arm):
    name,cmd=command(rep,arm);root=HERE/'runs'/f's{rep}-{arm}';attempt=0
    with (root/'launcher.lock').open('a') as lease:
        fcntl.flock(lease,fcntl.LOCK_EX)
        while not (root/'complete.json').is_file():
            attempt+=1;log=root/'training.log'
            active=subprocess.run(['sudo','-n','docker','inspect','--format','{{.State.Running}}',name],capture_output=True,text=True)
            with log.open('ab',buffering=0) as out:
                if active.stdout.strip()=='true':
                    result=subprocess.run(['sudo','-n','docker','wait',name],stdout=out,stderr=subprocess.STDOUT)
                else:
                    save(root/'launch.json',dict(card=rep-1,name=name,attempt=attempt,started=time.time(),image=IMAGE))
                    result=subprocess.run(cmd,stdout=out,stderr=subprocess.STDOUT)
            if not (root/'complete.json').exists():
                save(root/'retry.json',dict(attempt=attempt,returncode=result.returncode,updated=time.time(),message=log.read_bytes()[-1500:].decode(errors='replace')))
                time.sleep(min(90,5*attempt))
def run():
    with (HERE/'launch.lock').open('a') as lease:
        fcntl.flock(lease,fcntl.LOCK_EX|fcntl.LOCK_NB)
        while not (HERE/'course/expanded-00.jsonl.json').exists():time.sleep(3)
        save(HERE/'submission.json',dict(submitted=time.time(),pid=os.getpid(),hours=HOURS,seconds_per_trajectory=86400,
            directory=str(HERE),branches=[dict(seed=rep,arm=arm,card=rep-1) for rep in (1,2) for arm in ARMS]))
        with ThreadPoolExecutor(4) as pool:
            pending=[pool.submit(worker,rep,arm) for rep in (1,2) for arm in ARMS]
            for f in pending:f.result()
        for rep in (1,2):
            a,b=[read(HERE/'runs'/f's{rep}-{arm}'/'complete.json') for arm in ARMS]
            assert all(a[k]==b[k] for k in ('step','stream','hours','tokens_in','tokens_out'))
            assert min(a['seconds'],b['seconds'])>=86400
        freeze(HERE/'training-complete.json',dict(runs={p.parent.name:sha(p) for p in sorted(HERE.glob('runs/*/complete.json'))}))
if __name__=='__main__':run()

