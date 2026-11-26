"""Run matched A/B batches for 24 active hours from each original pairs snapshot."""
import argparse, fcntl, math, time
from collections import defaultdict
from settings24 import *
import fit as earlier
from course24 import semantic_positions
from model_pack import vocabulary
import torch
import torch.nn.functional as F
from torch.nn.utils import parametrize

class Course:
    def __init__(self,rep,model,head,mapping):
        self.rep=rep;self.mapping=mapping;self.pieces=vocabulary()
        self.shards=[];self.expanded=[];self.teacher=[];self.teacher_active=False;self.interval=-1
        f=STEP/'course'/f's{rep}'
        for key in ('fresh','replay'):
            assert sha(f/(key+'.jsonl.gz'))==read(f/(key+'.json'))['file']
        fresh=list(jsonlines(f/'fresh.jsonl.gz'))
        self.natural=[self.prepare(q) for q in fresh]
        steps={q['id']:earlier.prepare(q,mapping,'/steps',True) for q in fresh}
        self.kl,self.coverage=earlier.teach(model,head,fresh,steps,mapping,1.25)
        assert self.coverage['used_positions']>0
        self.chains=[];self.retained=[]
        for q in jsonlines(f/'replay.jsonl.gz'):
            assert q['checks']==64
            (self.chains if q['cohort']=='chain' else self.retained).append(self.prepare(q))
        nest=SUITE/'kon-tiki-nested-12h-20261118';src=nest/'train-units.jsonl'
        assert sha(src)==read(nest/'train-config.json')['units']
        self.ordinary=[self.prepare(q[0]) for u in jsonlines(src) if u['group']=='ordinary' for q in u['primary']]
        assert len(self.ordinary)==4096
    def prepare(self,q):
        row=earlier.prepare(q,self.mapping)
        row['weights']=q.get('weights') or semantic_positions(q['target'],self.pieces)
        assert len(row['weights'])==len(row['target'])
        return row
    def load(self,p):
        while not p.with_suffix('.json').exists():time.sleep(2)
        receipt=read(p.with_suffix('.json'));assert sha(p)==receipt['sha256']
        data=list(jsonlines(p));assert len(data)==receipt['count'];return data
    def update(self,step):
        count=min(SHARDS,1+(step-1)//512)
        while len(self.shards)<count:
            part=self.load(HERE/'course'/f'expanded-{len(self.shards):02}.jsonl.gz');groups=defaultdict(list)
            for q in part:groups[q['pair']].append(self.prepare(q))
            self.expanded.extend(groups.values());self.shards.append(len(part))
        interval=step//1024
        if step>=8192 and self.interval!=interval and not self.teacher_active:
            # Publish one activation decision per shared stream interval.
            d=HERE/'coord';flag=d/f'teacher-{interval:04d}.json'
            with (d/'teacher.lock').open('a') as lock:
                fcntl.flock(lock,fcntl.LOCK_EX)
                if not flag.exists():save(flag,dict(use=(HERE/'course/teacher.jsonl.json').is_file()))
                self.teacher_active=read(flag)['use']
            self.interval=interval
        if self.teacher_active and not self.teacher:
            self.teacher=[self.prepare(q) for q in self.load(HERE/'course/teacher.jsonl.gz')]
    def batch(self,step):
        self.update(step);r=rng('kt24-stream',SEEDS[self.rep-1],step)
        n=6 if self.teacher_active else 8;out=[]
        while len(out)<n:
            unit=list(r.choice(self.expanded));r.shuffle(unit);out.extend(unit[:n-len(out)])
        if self.teacher_active:out+=r.sample(self.teacher,2)
        out+=r.sample(self.natural,2)+r.sample(self.ordinary,2)+r.sample(self.chains,2)+r.sample(self.retained,2)
        assert len(out)==16
        return out

def rate(step):
    cfg=protocol()['learning_rate']
    if step<=cfg['warmup_updates']:return cfg['peak']*step/cfg['warmup_updates']
    u=min(1.,(step-cfg['warmup_updates'])/(cfg['cosine_updates']-cfg['warmup_updates']))
    return cfg['floor']+(cfg['peak']-cfg['floor'])*.5*(1+math.cos(math.pi*u))

def synchronize(rep,arm,step,z):
    d=HERE/'coord'/f's{rep}'/f'{step:06}';p=d/(arm+'.json')
    if p.exists():assert read(p)['stream']==z['stream']
    save(p,{k:z[k] for k in ('stream','tokens_in','tokens_out','seconds','step')})
    other=d/(('A' if arm=='B' else 'B')+'.json')
    while not other.exists():time.sleep(.25)
    peer=read(other)
    for k in ('stream','tokens_in','tokens_out','step'):assert z[k]==peer[k],(step,k)
    return min(z['seconds'],peer['seconds'])

def train(rep,arm):
    out=HERE/'runs'/f's{rep}-{arm}';out.mkdir(parents=True,exist_ok=True)
    if (out/'complete.json').exists():return
    cfg=read(HERE/'protocol.json');assert cfg==__import__('json').loads(enc(protocol()))
    model,head,mapping=earlier.prepare_model(rep,4500)
    initial=out/'initial.mkqb';model.packed(initial)
    assert earlier.old.student.normalized(initial)==earlier.old.student.normalized(earlier.parent(rep)/'model.mkqb')
    frozen=earlier.old.frozen_digest(model);model.cuda().eval()
    data=Course(rep,model,head,mapping)
    params={n:p for n,p in model.named_parameters() if p.requires_grad}
    assert sum(p.numel() for p in params.values())==1969408
    config=dict(seed=SEEDS[rep-1],arm=arm,protocol=sha(HERE/'protocol.json'),design=sha(HERE/'design.json'),
                implementation=sha(Path(__file__)),parent=earlier.receipt(rep),vocabulary=frozen,trainable=1969408,
                kl=data.coverage,kl_weight=.1,temperature=1.25,device=torch.cuda.get_device_name(0))
    freeze(out/'config.json',config);config_sha=sha(out/'config.json')
    model.train();torch.manual_seed(SEEDS[rep-1]);torch.cuda.manual_seed(SEEDS[rep-1])
    opt=torch.optim.AdamW(params.values(),lr=1e-6,weight_decay=.001,foreach=False)
    step=0;active=0.;finger='0'*64;tin=tout=0;marks={};first=None
    res=out/'resume.json'
    if res.is_file():
        meta=read(res);file=out/f"resume-{meta['slot']}.pt";assert sha(file)==meta['sha256']
        st=torch.load(file,map_location='cpu',weights_only=False);assert st['config']==config_sha
        with torch.no_grad():
            for n,v in params.items():v.copy_(st['params'][n])
        opt.load_state_dict(st['optimizer']);torch.set_rng_state(st['cpu']);torch.cuda.set_rng_state(st['cuda'])
        step,active,finger,tin,tout,marks,first=(st[k] for k in ('step','active','stream','tin','tout','marks','first'))
        del st
        if step>=8192:
            data.teacher_active=any(read(p)['use'] for p in (HERE/'coord').glob('teacher-*.json') if int(p.stem.split('-')[1])<=step//1024)
    def resume():
        slot=1-read(res)['slot'] if res.exists() else 0
        p=out/f'resume-{slot}.pt';tmp=p.with_suffix('.part')
        torch.save(dict(config=config_sha,step=step,active=active,stream=finger,tin=tin,tout=tout,marks=marks,first=first,
                   optimizer=opt.state_dict(),params={n:v.detach().cpu() for n,v in params.items()},cpu=torch.get_rng_state(),cuda=torch.cuda.get_rng_state()),tmp)
        tmp.replace(p);save(res,dict(step=step,slot=slot,sha256=sha(p)))
    def snapshot(hour):
        d=out/f'h{hour:02}';d.mkdir(exist_ok=True)
        for name,write in [('model.mkqb',model.packed),('trainable.safetensors',model.save_checkpoint)]:
            p=d/name;tmp=p.with_suffix('.part');write(tmp);tmp.replace(p)
        freeze(d/'manifest.json',dict(hour=hour,step=step,seconds=round(active,3),stream=finger,tokens_in=tin,tokens_out=tout,
               packet=sha(d/'model.mkqb'),master=sha(d/'trainable.safetensors'),frozen=frozen))
    while '24' not in marks:
        step+=1;batch=data.batch(step);finger=digest(enc([finger,[r['id'] for r in batch]]))
        tin+=sum(r['prompt_len'] for r in batch);tout+=sum(len(r['target']) for r in batch)
        batch.sort(key=lambda x:len(x['tokens'][0]));available=sum(len(data.kl[r['id']][0]) for r in batch if r['id'] in data.kl)
        started=time.monotonic()
        opt.param_groups[0]['lr']=rate(step);opt.zero_grad(set_to_none=True);value=0.
        for j in range(0,len(batch),cfg['microbatch']):
            sub=batch[j:j+cfg['microbatch']];terms=[]
            with parametrize.cached():
                for r,logits in zip(sub,earlier.old.logits(model,head,sub)):
                    targets=torch.tensor(r['target'],device=logits.device)
                    ce=F.cross_entropy(logits,targets,reduction='none')
                    w=torch.tensor(r['weights'],device=logits.device,dtype=ce.dtype)
                    if arm=='A':w=torch.ones_like(w)
                    loss=(w*ce).sum()/w.sum()/len(batch)
                    if r['id'] in data.kl:loss=loss+.1*1.25**2*earlier.delta(logits,data.kl[r['id']],1.25)/available
                    terms.append(loss)
                part=torch.stack(terms).sum()
            part.backward();value+=float(part.detach())
        torch.nn.utils.clip_grad_norm_(list(params.values()),1.,error_if_nonfinite=True);opt.step();torch.cuda.synchronize()
        active+=time.monotonic()-started
        if first is None:first=time.time()
        if step==1 or step%16==0:
            z=dict(replica=rep,arm=arm,step=step,seconds=round(active,3),first=first,updated=time.time(),
                   stream=finger,tokens_in=tin,tokens_out=tout,loss=value,learning_rate=rate(step),
                   expanded_shards=len(data.shards),teacher_active=data.teacher_active,peak_mib=round(torch.cuda.max_memory_reserved()/2**20))
            save(out/'status.json',z)
            if step==1 and not (out/'first-update.json').exists():freeze(out/'first-update.json',z)
            if step==1 or step%64==0:
                both=synchronize(rep,arm,step,z);hit=[h for h in HOURS if str(h) not in marks and both>=3600*h]
                for h in hit:snapshot(h);marks[str(h)]=step
                if step==1 or step%512==0 or hit:resume()
                if hit:save(out/'hour-checkpoints.json',marks)
                if step==1 or step%512==0 or hit:print(z,flush=True)
    assert earlier.old.frozen_digest(model)==frozen
    save(out/'complete.json',dict(hours=marks,seconds=active,step=step,stream=finger,tokens_in=tin,tokens_out=tout,finished=time.time(),resume=sha(out/'resume.json')))
if __name__=='__main__':
    ap=argparse.ArgumentParser();ap.add_argument('rep',type=int,choices=[1,2]);ap.add_argument('arm',choices=ARMS)
    args=ap.parse_args();train(args.rep,args.arm)

