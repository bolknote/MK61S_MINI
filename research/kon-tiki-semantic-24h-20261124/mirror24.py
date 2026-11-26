"""Mirror this job's published checkpoints outside .build without controlling training."""
import fcntl, os, subprocess, sys, time
from settings24 import *
from deploy24 import io

INDEX=io.intro+"""
allfiles=[]
for n in ('submission','protocol','design','quantity-isolation','launch-proof','export-parity','course-complete','teacher-status','evaluation-status','author-complete','selection-lock','training-complete','closed-results','cycle-results','continuation-decision','split-audit','complete','follow-complete'):
    allfiles.append(e/(n+'.json'))
allfiles.append(e/'REPORT.md')
for pattern in ('runs/*/config.json','runs/*/status.json','runs/*/hour-checkpoints.json','runs/*/complete.json',
                'runs/*/h*/manifest.json','runs/*/h*/model.mkqb','runs/*/h*/trainable.safetensors',
                'follow/*/manifest.json','follow/*/model.mkqb','follow/*/trainable.safetensors','scores/*/*/summary.json',
                'scores/*/*/paired.json','panels/*/seal.json'):
    allfiles.extend(e.glob(pattern))
for f in e.glob('runs/*/complete.json'):
    resume=f.parent/'resume.json';meta=json.loads(resume.read_bytes())
    allfiles.extend([resume,f.parent/('resume-'+str(meta['slot'])+'.pt')])
print(json.dumps({str(p.relative_to(e)):hashlib.sha256(p.read_bytes()).hexdigest() for p in allfiles if p.is_file()}))
"""
def relay_alive():
    if (HERE/'author-complete.json').exists():return
    with (HERE/'teacher-relay.lock').open('a') as lock:
        try:fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        except BlockingIOError:return
    subprocess.run([sys.executable,'-B',str(HERE/'relay24.py'),'--start'],check=True)
def sync():
    remote=__import__('json').loads(io.call(INDEX,timeout=120));updates=[]
    for name,h in remote.items():
        p=HERE/name
        if not p.is_file() or sha(p)!=h:updates.append(name)
    for part in range(0,len(updates),12):
        io.fetch(updates[part:part+12],HERE)
    # Status can change while transferring; frozen weight artifacts must match.
    for name in updates:
        if name.endswith(('.mkqb','.safetensors','.pt')):assert sha(HERE/name)==remote[name],name
def run():
    with (HERE/'mirror.lock').open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        while True:
            try:
                relay_alive();sync()
                if (HERE/'complete.json').exists() and (not read(HERE/'continuation-decision.json')['arms'] or (HERE/'follow-complete.json').exists()):return
            except (OSError,RuntimeError,ValueError,AssertionError) as e:print('retry',str(e)[:400],flush=True)
            time.sleep(180)
if __name__=='__main__':
    if '--start' in sys.argv:
        with (HERE/'mirror.log').open('ab') as stream:
            p=subprocess.Popen([sys.executable,'-B','-u',__file__],cwd=HERE,stdin=subprocess.DEVNULL,stdout=stream,stderr=subprocess.STDOUT,start_new_session=True)
            print(p.pid)
    else:run()

