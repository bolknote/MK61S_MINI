"""Choose continuation from validation only and resume the retained AdamW state."""
import argparse, fcntl, os, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
from settings24 import *

def trend(values):
    # Rates are weighted equally despite different group sizes.
    scalar=lambda x:x['ordinary']/PANELS['validation'][3]+x['applied']/PANELS['validation'][2]
    return scalar(values[24])>max(scalar(values[12]),scalar(values[18]))
def request_extension():
    from measure24 import score
    evidence={};arms=[]
    for arm in ARMS:
        evidence[arm]={str(rep):{h:{g:score('validation',rep,arm,h)[g] for g in ('ordinary','applied')}
                        for h in (12,18,24)} for rep in (1,2)}
        if all(trend(evidence[arm][str(rep)]) for rep in (1,2)):arms.append(arm)
    freeze(HERE/'continuation-decision.json',dict(arms=arms,validation=evidence,
           rule='On both seeds, the sum of ordinary and applied validation accuracies at 24h exceeds both 12h and 18h. No closed scores are consulted.',
           next_interval='the same update count as from 18 to 24 active hours, preserving optimizer, RNG and batch stream'))
    if arms:
        with (HERE/'follow.log').open('ab') as log:
            subprocess.Popen([sys.executable,'-B','-u',__file__,'supervise'],cwd=HERE,stdin=subprocess.DEVNULL,
                             stdout=log,stderr=subprocess.STDOUT,start_new_session=True)
def dir_for(rep,arm):return HERE/'follow'/f's{rep}-{arm}'
def continue_one(rep,arm):
    import torch
    from torch.nn.utils import parametrize
    from torch.nn import functional as F
    import fit24 as training
    earlier=training.earlier;out=dir_for(rep,arm);original=HERE/'runs'/f's{rep}-{arm}'
    base=read(original/'complete.json');end=base['step']+base['hours']['24']-base['hours']['18']
    origin=read(original/'resume.json');assert origin['step']==base['step'] and sha(original/'resume.json')==base['resume']
    receipt=out/'resume.json';meta=read(receipt) if receipt.exists() else origin
    p=(out if receipt.exists() else original)/f"resume-{meta['slot']}.pt";assert sha(p)==meta['sha256']
    model,head,mapping=earlier.prepare_model(rep,4500);model.cuda().eval()
    data=training.Course(rep,model,head,mapping);params={n:v for n,v in model.named_parameters() if v.requires_grad}
    optimizer=torch.optim.AdamW(params.values(),lr=1e-6,weight_decay=.001,foreach=False)
    state=torch.load(p,map_location='cpu',weights_only=False);assert state['config']==sha(original/'config.json')
    with torch.no_grad():
        for n,v in params.items():v.copy_(state['params'][n])
    optimizer.load_state_dict(state['optimizer']);torch.set_rng_state(state['cpu']);torch.cuda.set_rng_state(state['cuda'])
    step=state['step'];active=state['active'];finger=state['stream'];tin=state['tin'];tout=state['tout']
    first=state['first'];marks=state['marks'];del state
    assert base['step']<=step<=end
    model.train()
    data.teacher_active=any(read(p)['use'] for p in (HERE/'coord').glob('teacher-*.json') if int(p.stem.split('-')[1])<=step//1024)
    for i in range(step+1,end+1):
        batch=data.batch(i);finger=digest(enc([finger,[r['id'] for r in batch]]))
        tin+=sum(r['prompt_len'] for r in batch);tout+=sum(len(r['target']) for r in batch)
        batch.sort(key=lambda r:len(r['tokens'][0]));count=sum(len(data.kl[r['id']][0]) for r in batch if r['id'] in data.kl)
        started=time.monotonic();optimizer.param_groups[0]['lr']=training.rate(i);optimizer.zero_grad(set_to_none=True)
        for offset in range(0,len(batch),4):
            sub=batch[offset:offset+4];terms=[]
            with parametrize.cached():
                for r,z in zip(sub,earlier.old.logits(model,head,sub)):
                    y=torch.tensor(r['target'],device=z.device);ce=F.cross_entropy(z,y,reduction='none')
                    w=torch.tensor(r['weights'],device=z.device,dtype=ce.dtype)
                    if arm=='A':w=torch.ones_like(w)
                    loss=(w*ce).sum()/w.sum()/len(batch)
                    if r['id'] in data.kl:loss+=.1*1.25**2*earlier.delta(z,data.kl[r['id']],1.25)/count
                    terms.append(loss)
                part=torch.stack(terms).sum()
            part.backward()
        torch.nn.utils.clip_grad_norm_(list(params.values()),1.,error_if_nonfinite=True)
        optimizer.step();torch.cuda.synchronize();active+=time.monotonic()-started
        if i%32==0:save(out/'status.json',dict(step=i,end=end,seconds=active,updated=time.time()))
        if i%512==0 or i==end:
            slot=1-read(receipt)['slot'] if receipt.exists() else 0
            file=out/f'resume-{slot}.pt';tmp=file.with_suffix('.part')
            torch.save(dict(config=sha(original/'config.json'),step=i,active=active,stream=finger,tin=tin,tout=tout,marks=marks,first=first,
                       optimizer=optimizer.state_dict(),params={n:v.detach().cpu() for n,v in params.items()},
                       cpu=torch.get_rng_state(),cuda=torch.cuda.get_rng_state()),tmp)
            tmp.replace(file);save(receipt,dict(slot=slot,step=i,sha256=sha(file)))
    for n,method in [('model.mkqb',model.packed),('trainable.safetensors',model.save_checkpoint)]:
        p=out/n;tmp=p.with_suffix('.part');method(tmp);tmp.replace(p)
    freeze(out/'manifest.json',dict(step=end,seconds=active,stream=finger,tokens_in=tin,tokens_out=tout,source_resume=origin['sha256'],
                  master=sha(out/'trainable.safetensors'),packet=sha(out/'model.mkqb')))
def invoke(rep,arm):
    from launch24 import command
    out=dir_for(rep,arm);out.mkdir(exist_ok=True,parents=True);name,args=command(rep,arm)
    args[args.index(name)]=name+'-follow'
    p=HERE/'runs'/f's{rep}-{arm}';i=args.index(f'{p}:{p}:rw');args[i]=f'{p}:{p}:ro'
    script=HERE/'follow24.py';idx=args.index('-w')
    args[idx:idx]=['-v',f'{script}:{script}:ro','-v',f'{out}:{out}:rw']
    i=args.index(str(HERE/'fit24.py'));args[i:]=[str(script),'train',str(rep),arm]
    with (out/'train.log').open('ab',buffering=0) as log:
        while not (out/'manifest.json').exists():
            failure=subprocess.run(args,stdout=log,stderr=subprocess.STDOUT).returncode
            if failure:time.sleep(30)
def supervise():
    with (HERE/'follow.lock').open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        while not (HERE/'training-complete.json').exists():time.sleep(5)
        arms=read(HERE/'continuation-decision.json')['arms']
        with ThreadPoolExecutor(4) as pool:
            jobs=[pool.submit(invoke,rep,arm) for rep in (1,2) for arm in arms]
            for job in jobs:job.result()
        from measure24 import evaluate,tag,changes
        summary={}
        for rep in (1,2):
            for arm in arms:
                name=tag(rep,arm,30);summary[name]=dict(validation=evaluate('validation',name),vs24h=changes('validation',name,tag(rep,arm,24)))
        freeze(HERE/'follow-complete.json',dict(validation=summary,decision=sha(HERE/'continuation-decision.json')))
if __name__=='__main__':
    if sys.argv[1]=='supervise':supervise()
    elif sys.argv[1]=='train':continue_one(int(sys.argv[2]),sys.argv[3])

