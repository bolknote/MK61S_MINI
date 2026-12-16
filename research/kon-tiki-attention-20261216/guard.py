"""One worker per device, no services or other workers ever signalled."""
import fcntl
import json
import os
from pathlib import Path
import subprocess as sp
import sys
import time

BASE = Path(__file__).resolve().parent

def smi(kind, fields):
    rows = sp.check_output(['nvidia-smi','--query-'+kind+'='+fields,'--format=csv,noheader,nounits'],
                           timeout=5,text=True)
    return [[int(v.strip()) for v in row.split(',')] for row in rows.splitlines() if row.strip()]

def monitor(gpu, task):
    free = dict(smi('gpu','index,memory.free'))[gpu]
    if free < 8192:
        raise RuntimeError(f'insufficient headroom on GPU {gpu}: {free} MiB')
    env = dict(os.environ,CUDA_VISIBLE_DEVICES=str(gpu),OMP_NUM_THREADS='2',MKL_NUM_THREADS='2',
               PYTHONDONTWRITEBYTECODE="1",CUBLAS_WORKSPACE_CONFIG=":4096:2",KT_GUARDED='1')
    label = '-'.join(task)
    peak = samples = 0
    with (BASE/(label+'.log')).open('a') as f:
        p = sp.Popen([sys.executable,'-u',*task],env=env,stdout=f,stderr=sp.STDOUT,cwd=BASE)
        try:
            while p.poll() is None:
                used = sum(mem for pid,mem in smi('compute-apps','pid,used_memory') if pid==p.pid)
                samples += 1
                peak = max(peak,used)
                if used >= 6500:
                    raise RuntimeError(f'{p.pid}: measured {used} MiB')
                time.sleep(.5)
        finally:
            if p.poll() is None:
                p.terminate()
                p.wait(timeout=15)
            status = dict(gpu=gpu,peak_mib=peak,pid=p.pid,samples=samples,code=p.returncode)
            (BASE/(label+'.memory.json')).write_text(json.dumps(status)+'\n')
            print(label,status,flush=True)
        if p.returncode or not peak:
            raise RuntimeError(label+' failed or no VRAM reading')

if __name__=='__main__':
    gpu=int(sys.argv[1])
    assert gpu in (0,1)
    with (BASE/f'gpu{gpu}.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        recall = sys.argv[2:] == ['recall']
        for degree in (0,4):
            task=['recall.py' if recall else 'pilot.py',('q4','setun')[gpu],str(degree)]
            if not recall:
                task.append('512')
            file='recall.json' if recall else 'complete.json'
            if not (BASE/(task[1]+'-d'+task[2]+'-512')/file).exists():
                monitor(gpu,task)
