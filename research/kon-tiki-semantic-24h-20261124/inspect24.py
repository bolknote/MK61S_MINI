"""Capture equal-exposure progress and verify the saved optimizer and actual parameters."""
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone, timedelta
import subprocess, time
from settings24 import *

VERIFY="""import hashlib,json,sys,torch
from pathlib import Path
torch.set_num_threads(1)
d=Path(sys.argv[1]);step=int(sys.argv[2])
for f in d.glob('resume-*.pt'):
    with f.open('rb') as fp:s=torch.load(fp,map_location='cpu',weights_only=False)
    if s['step']==step:break
else:raise ValueError('common saved step rotated')
h=hashlib.sha256()
for name,v in sorted(s['params'].items()):
    assert torch.isfinite(v).all()
    h.update(name.encode());h.update(v.contiguous().view(torch.uint8).numpy().tobytes())
states=s['optimizer']['state']
assert states and all(int(v['step'])==step for v in states.values())
print(json.dumps(dict(step=step,parameters=sum(v.numel() for v in s['params'].values()),weights=h.hexdigest(),stream=s['stream'],tokens_in=s['tin'],tokens_out=s['tout'],optimizer_tensors=len(states))))
"""
def read_saved(rep,arm,step):
    name=f'kt24-nov24-s{rep}-{arm.lower()}';d=HERE/'runs'/f's{rep}-{arm}'
    raw=subprocess.check_output(['sudo','-n','docker','exec',name,'python3','-B','-c',VERIFY,str(d),str(step)],timeout=70)
    return __import__('json').loads(raw)
def run():
    snapshots={};status={}
    for rep in (1,2):
        for attempt in range(3):
            dirs=[HERE/'runs'/f's{rep}-{a}' for a in ARMS];step=min(read(d/'resume.json')['step'] for d in dirs)
            with ThreadPoolExecutor(2) as pool:
                fs=[pool.submit(read_saved,rep,a,step) for a in ARMS]
                try:a,b=[f.result() for f in fs]
                except subprocess.CalledProcessError:
                    if attempt==2:raise
                    time.sleep(2);continue
            break
        assert a['parameters']==b['parameters']==1969408
        assert a['weights']!=b['weights'] and all(a[k]==b[k] for k in ('step','stream','tokens_in','tokens_out'))
        snapshots[f's{rep}']={'A':a,'B':b}
        for d in dirs:status[d.name]=read(d/'status.json')
    result=dict(checked=time.time(),time_moscow=datetime.now(timezone(timedelta(hours=3))).isoformat(timespec='seconds'),
                checkpoint_checks=snapshots,training=status,course=read(HERE/'course-complete.json'),
                parent_diagnostic={str(r):read(HERE/'scores/diagnostic'/f's{r}-parent-00/summary.json')['score'] for r in (1,2)},
                teacher=read(HERE/'teacher-status.json'),native_export=read(HERE/'export-parity.json'))
    save(HERE/'launch-proof.json',result)
    for r,v in snapshots.items():print(r,v['A']['step'],v['A']['tokens_in'],v['A']['tokens_out'],'distinct weights, identical stream, AdamW verified')
if __name__=='__main__':run()

