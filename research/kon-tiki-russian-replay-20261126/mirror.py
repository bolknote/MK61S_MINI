"""Keep portable milestones, mining receipts and scores in the project, outside .build."""
import fcntl,json,subprocess,time
from balance_settings import *
from deploy import io

PATTERNS=('protocol.json','design.json','submission.json','launch-proof.json','quantity-isolation.json','author-status.json',
          'author-complete.json','evaluation-status.json','training-complete.json','selection-lock.json','closed-results.json','split-audit.json',
          'complete.json','REPORT.md','mining/*/shard-*.gz','teachers-complete.json','course-status.json','training-source.json','mining-complete.json','mining/*/shard-*.json','mining/*/source.json','mining/*/status.json',
          'mining/*/complete.json','runs/*/first-update.json','runs/*/config.json','runs/*/status.json','runs/*/complete.json',
          'runs/*/h*/manifest.json','runs/*/h*/model.mkqb','runs/*/h*/trainable.safetensors','runs/*/h*/optimizer.pt',
          'panels/*/seal.json','panels/*/tasks.jsonl.gz','panels/*/banks.jsonl.gz','scores/*/*/summary.json','scores/*/*/predictions.jsonl.gz')
def copy():
    index=io.intro+f"patterns={PATTERNS!r}\n"+"""
paths=sorted(p for t in patterns for p in e.glob(t) if p.is_file())
print(json.dumps({str(p.relative_to(e)):hashlib.sha256(p.read_bytes()).hexdigest() for p in paths}))
"""
    remote=json.loads(io.call(index,timeout=140))
    updates=[n for n,h in remote.items() if not (HERE/n).is_file() or sha(HERE/n)!=h]
    for i in range(0,len(updates),5):io.fetch(updates[i:i+5],HERE)
    for n in updates:
        if n.endswith(('.safetensors','.pt','.mkqb','.gz')):assert sha(HERE/n)==remote[n],n

def run():
    with (HERE/'mirror.lock').open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        while True:
            try:
                copy()
                if (HERE/'complete.json').exists():return
            except (OSError,ValueError,RuntimeError,AssertionError) as exc:print(str(exc)[:400],flush=True)
            time.sleep(180)
if __name__=='__main__':
    if '--start' in sys.argv:
        with (HERE/'mirror.log').open('ab') as log:
            p=subprocess.Popen([sys.executable,'-B','-u',__file__],stdin=subprocess.DEVNULL,stdout=log,stderr=log,start_new_session=True)
            print(p.pid)
    else:run()
