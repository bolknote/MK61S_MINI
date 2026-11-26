"""Mac-side durable mirror and one-way release of the frozen panels to the server."""
import fcntl,sys,time,traceback
from common import *
from sync import remote,io,push
SOURCES=('authoring.py','families.py','common.py','step_common.py','codec.cpp','wire.py','fit.py','gpu.py','mine.py',
         'pack.py','measure.py','report.py','cycle.cpp','cycle_check.py','pipeline.py','sync.py','mirror.py','probe.py','backup.py','isolation.py','prefetch.py','warm_witnesses.py','design.json','protocol.json')
def mirrored():
    script="""
files=[*e.glob('*.json'),*e.glob('runs/*/*.json'),*e.glob('runs/*/pass-*/manifest.json'),*e.glob('scores/*/*/summary.json'),
       *e.glob('course/s?/*.json'),*e.glob('jobs/waiting-*.json')]
print(json.dumps({str(p.relative_to(e)):hashlib.sha256(p.read_bytes()).hexdigest() for p in files}))
"""
    index=__import__('json').loads(remote(script))
    required=[n for n,h in index.items() if n not in ('protocol.json','design.json','seal.json') and
              (not (WORK/n).is_file() or sha(WORK/n)!=h)]
    if required:io.fetch(required,WORK)
    return read(WORK/'state.json') if (WORK/'state.json').is_file() else {}
def run():
    with (WORK/'mirror.lock').open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        push(SOURCES)
        pid=io.detached('pipeline',['nice','-n','4','python3','-u','pipeline.py'])
        save(WORK/'submission.json',dict(directory=str(REMOTE_WORK),pid=pid,protocol=sha(WORK/'protocol.json'),submitted=time.time()))
        sent=None;backup=0.
        while True:
            try:
                # Incremental backup of validated items, including partially completed authoring.
                if time.monotonic()-backup>240:
                    parts=list((WORK/'author-cache/validated').glob('*/*/*.jsonl.gz'))
                    uploaded=set(read(WORK/'backup.json').get('files',[])) if (WORK/'backup.json').exists() else set()
                    names=[str(p.relative_to(WORK)) for p in parts if str(p.relative_to(WORK)) not in uploaded]
                    if names:
                        push(names);uploaded.update(names);save(WORK/'backup.json',dict(files=sorted(uploaded),updated=time.time()))
                    backup=time.monotonic()
                if (WORK/'seal.json').is_file() and sent!=sha(WORK/'seal.json'):
                    names=[str(p.relative_to(WORK)) for p in sorted((WORK/'panels').glob('*/*.jsonl.gz'))]
                    assert len(names)==5
                    push(names+['isolation-policy.json']);push(['seal.json']);sent=sha(WORK/'seal.json')
                    save(WORK/'corpus-transfer.json',dict(seal=sent,files=names))
                state=mirrored()
                if state.get('phase')=='error':
                    fixes=WORK/'replay-retry.json'
                    if 'replay' in state.get('error','') and not fixes.exists():
                        pid=io.detached('pipeline',['nice','-n','4','python3','-u','pipeline.py'])
                        save(fixes,dict(pid=pid,updated=time.time(),reason='archive source uses applied, paired and simple'))
                    else:raise ValueError(state['error'])
                if state.get('phase')=='complete':
                    names=__import__('json').loads(remote("print(json.dumps([str(x.relative_to(e)) for x in e.glob('scores/*/*/predictions.jsonl.gz')]))"))
                    names+=__import__('json').loads(remote("print(json.dumps([str(x.relative_to(e)) for x in [e/'CYCLE_REPORT.md',*e.glob('cycles/*/episodes.jsonl.gz')] if x.is_file()]))"))
                    io.fetch(names+['REPORT.md','recommendation.json'],WORK)
                    assert sha(WORK/'final-scores.json')==state['results'] and sha(WORK/'paired-results.json')==read(WORK/'final-scores.json')['paired']
                    return
            except (OSError,RuntimeError) as error:print('Retrying transfer:',error,flush=True)
            time.sleep(40)
if __name__=='__main__':run()
