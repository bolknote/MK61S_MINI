"""Matched Q4-aware fine-tuning on two text views of the same input."""
import argparse,hashlib,math,os,time
from step_common import *
from wire import VOC
sys.path.insert(0,str(Path('/work/.build/mk61ai/kon-tiki-archive-recovery-24h-20261120')))
import arctrain as old
import torch
import torch.nn.functional as F
from torch.nn.utils import parametrize

def prepare_model(rep,gpu_fraction):
    torch.set_num_threads(2);torch.manual_seed(RUN_SEEDS[rep-1])
    torch.backends.cuda.matmul.allow_tf32=False;torch.backends.cudnn.allow_tf32=False
    assert torch.cuda.device_count()==1
    total=torch.cuda.get_device_properties(0).total_memory
    torch.cuda.set_per_process_memory_fraction(gpu_fraction*2**20/total)
    pf=parent(rep);info=receipt(rep);assert sha(pf/'trainable.safetensors')==info['master'] and sha(pf/'model.mkqb')==info['packet']
    model=old.create('body',pf/'trainable.safetensors').eval()
    ids=old.body_ids(model.tokenizer);assert set(ids)==set(VOC),(ids,VOC)
    head=torch.tensor(ids,device='cuda')
    return model,head,{v:i for i,v in enumerate(ids)}
def prepare(row,mapping,suffix='',step=False):
    keys=('step_input','step_target') if step else ('input','target')
    return old.student.prepare_examples([dict(id=row['id']+suffix,input=row[keys[0]],target=row[keys[1]])],mapping,True)[0]
def lr(i,last,config):
    if i<=config['warmup']:return config['lr_peak']*i/config['warmup']
    u=(i-config['warmup'])/(last-config['warmup'])
    return config['lr_end']+(config['lr_peak']-config['lr_end'])*.5*(1+math.cos(math.pi*u))
@torch.no_grad()
def teach(model,head,rows,views,mapping,temperature):
    candidates=[q for q in rows if q['prefix']>0]
    masks_id=[VOC.index(t) for t in sorted(mapping,key=mapping.get)]
    saved={};places=0;covered=0
    with parametrize.cached():
        for i in range(0,len(candidates),2):
            group=candidates[i:i+2];batch=[views[q['id']] for q in group]
            for q,z in zip(group,old.logits(model,head,batch)):
                n=q['prefix'];z=z[:n];gold=torch.tensor(batch[group.index(q)]['target'][:n],device=z.device)
                allowed=torch.tensor([[bool(bits&(1<<j)) for j in masks_id] for bits in q['mask']],device=z.device)
                assert allowed.gather(1,gold[:,None]).all()
                places+=int((allowed.sum(1)>1).sum())
                masked=z.masked_fill(~allowed,-1e5);keep=(allowed.sum(1)>1)&(masked.argmax(1)==gold)
                idx=keep.nonzero().flatten()
                if len(idx):
                    lg=F.log_softmax(masked[idx]/temperature,dim=1)
                    saved[q['id']]=(idx.cpu(),allowed[idx].cpu(),lg.to('cpu',torch.float32))
                    covered+=len(idx)
    return saved,dict(verified_rows=len(candidates),with_native_and_float_agreement=len(saved),eligible_positions=places,used_positions=covered)
def delta(z,item,T):
    idx,mask,lp=(v.to(device=z.device) for v in item)
    lq=F.log_softmax(z[idx].masked_fill(~mask,-1e5)/T,dim=1)
    return (lp.exp()*(lp-lq)).sum()
def batch_at(epoch,rep,natural,corrected):
    yes=[k for k in natural if k in corrected];no=[k for k in natural if k not in corrected]
    r=rng('order',RUN_SEEDS[rep-1],epoch);r.shuffle(yes);r.shuffle(no)
    # Spread native-rescued rows over the pass; show every natural question exactly once.
    y=0;n=0;out=[]
    for pos in range(len(natural)):
        if y<len(yes) and (pos+1)*len(yes)>y*len(natural):out.append(yes[y]);y+=1
        else:out.append(no[n]);n+=1
    return out
def smoke(rep,model,head,mapping,micro):
    path=SUITE/'translator-grounding-38632/course-80000.jsonl'
    import itertools
    rows=[prepare(q,mapping) for q in itertools.islice(jsonlines(path),min(micro,2))]
    model.cuda().train();params=[p for p in model.parameters() if p.requires_grad]
    opt=torch.optim.AdamW(params,lr=1e-6,foreach=False)
    with parametrize.cached():
        terms=[F.cross_entropy(z,torch.tensor(q['target'],device=z.device)) for q,z in zip(rows,old.logits(model,head,rows))]
        loss=torch.stack(terms).mean()
    loss.backward();torch.nn.utils.clip_grad_norm_(params,1,error_if_nonfinite=True);opt.step()
    torch.cuda.synchronize()
    print(dict(rep=rep,micro=len(rows),loss=float(loss.detach()),peak_MiB=round(torch.cuda.max_memory_reserved()/2**20),device=torch.cuda.get_device_name(0)),flush=True)
def train(rep,arm,model,head,mapping,micro):
    cfg=read(WORK/'protocol.json');assert cfg==__import__('json').loads(enc(protocol()))
    root=WORK/'runs'/f's{rep}-{arm}';root.mkdir(parents=True,exist_ok=True)
    if (root/'complete.json').exists():return
    source=WORK/'course'/f's{rep}'
    for n in ['fresh','replay']:assert sha(source/(n+'.jsonl.gz'))==read(source/(n+'.json'))['file']
    rows=list(jsonlines(source/'fresh.jsonl.gz'));replay=list(jsonlines(source/'replay.jsonl.gz'))
    natural={v['id']:prepare(v,mapping) for v in rows};steps={v['id']:prepare(v,mapping,'/steps',True) for v in rows}
    assert len(natural)==4096 and all(v['step_correct'] for v in rows if v['prefix'])
    chain=[prepare(q,mapping) for q in replay if q['cohort']=='chain'];retained=[prepare(q,mapping) for q in replay if q['cohort']!='chain']
    rescued={q['id'] for q in rows if q['step_correct'] and not q['natural_correct']}
    preferred=sorted(rescued) or sorted(natural)
    last=len(rows)//8*4;epoch_size=last//4
    initial=root/'initial.mkqb';model.packed(initial);assert old.student.normalized(initial)==old.student.normalized(parent(rep)/'model.mkqb')
    frozen=old.frozen_digest(model);model.cuda().eval()
    teachmap={};coverage={}
    if arm=='distill':
        teachmap,coverage=teach(model,head,rows,steps,mapping,cfg['temperature'])
        assert coverage['used_positions']>0,'no valid cross-view decisions'
    frozen_params=sum(p.numel() for p in model.parameters() if p.requires_grad)
    assert frozen_params==1969408
    freeze(root/'config.json',dict(protocol=sha(WORK/'protocol.json'),sealed=sha(WORK/'seal.json'),fresh=sha(source/'fresh.jsonl.gz'),
        replay=sha(source/'replay.jsonl.gz'),parent=receipt(rep),seed=RUN_SEEDS[rep-1],arm=arm,coverage=coverage,trainable=frozen_params,
        batch=20,micro=micro,context=1024,epochs=[1,2,4],updates=last,vocabulary=frozen))
    model.train();params={n:p for n,p in model.named_parameters() if p.requires_grad}
    opt=torch.optim.AdamW(list(params.values()),lr=cfg['lr_peak'],weight_decay=.001,foreach=False)
    statefile=root/'resume.pt';i=0;elapsed=0;semhash='0'*64;tokens=0;input_tokens=0
    if statefile.is_file():
        st=torch.load(statefile,map_location='cpu',weights_only=False);assert st['config']==sha(root/'config.json')
        with torch.no_grad():
            for n,v in params.items():v.copy_(st['params'][n])
        opt.load_state_dict(st['opt']);torch.set_rng_state(st['rng']);torch.cuda.set_rng_state(st['crng'])
        i,elapsed,semhash,tokens,input_tokens=(st[k] for k in ('i','elapsed','stream','tokens','input_tokens'));del st
    def resume(at):
        tmp=root/'resume.writing';torch.save(dict(config=sha(root/'config.json'),i=i,elapsed=at,stream=semhash,tokens=tokens,input_tokens=input_tokens,
            rng=torch.get_rng_state(),crng=torch.cuda.get_rng_state(),params={k:v.detach().cpu() for k,v in params.items()},opt=opt.state_dict()),tmp)
        tmp.replace(statefile)
    start=time.monotonic();epoch=-1;order=[]
    while i<last:
        if elapsed+time.monotonic()-start>=cfg['max_active_seconds']:raise RuntimeError('6 hour cap before matched exposure')
        if i//epoch_size!=epoch:
            epoch=i//epoch_size;order=batch_at(epoch,rep,sorted(natural),rescued)
        j=(i%epoch_size)*8;ids=order[j:j+8];i+=1;r=rng('batch',RUN_SEEDS[rep-1],i)
        batch=[natural[k] for k in ids]+[steps[r.choice(preferred)] for _ in range(2)]+r.sample(chain,6)+r.sample(retained,4)
        semhash=hashlib.sha256((semhash+'|'+'|'.join(q['id'] for q in batch)).encode()).hexdigest()
        tokens+=sum(len(q['target']) for q in batch);input_tokens+=sum(q['prompt_len'] for q in batch)
        available=sum(len(teachmap[k][0]) for k in ids if k in teachmap)
        opt.param_groups[0]['lr']=lr(i,last,cfg);opt.zero_grad(set_to_none=True)
        batch.sort(key=lambda v:len(v['tokens'][0]));value=0.
        for off in range(0,20,micro):
            part=batch[off:off+micro]
            with parametrize.cached():
                losses=[]
                for q,z in zip(part,old.logits(model,head,part)):
                    loss=F.cross_entropy(z,torch.tensor(q['target'],device=z.device))/20.
                    if q['id'] in teachmap:
                        loss=loss+cfg['kl']*cfg['temperature']**2*delta(z,teachmap[q['id']],cfg['temperature'])/available
                    losses.append(loss)
                loss=torch.stack(losses).sum()
            loss.backward();value+=float(loss.detach())
        torch.nn.utils.clip_grad_norm_(list(params.values()),1.,error_if_nonfinite=True);opt.step()
        at=elapsed+time.monotonic()-start
        if i==1 or i%16==0:
            status=dict(update=i,updates=last,epoch=epoch+1,seconds=round(at,2),stream=semhash,tokens=tokens,input_tokens=input_tokens,
                        loss=value,peak_mib=round(torch.cuda.max_memory_reserved()/2**20),updated=time.time())
            save(root/'status.json',status)
        if i in [epoch_size,2*epoch_size,last]:
            assert old.frozen_digest(model)==frozen
            d=root/f'pass-{i//epoch_size}';d.mkdir(exist_ok=True)
            for n,write in [('model.mkqb',model.packed),('trainable.safetensors',model.save_checkpoint)]:
                tmp=d/(n+'.writing');write(tmp);tmp.replace(d/n)
            freeze(d/'manifest.json',dict(update=i,tokens=tokens,input_tokens=input_tokens,stream=semhash,
                  master=sha(d/'trainable.safetensors'),packet=sha(d/'model.mkqb')))
        if i==1 or i%64==0:resume(at)
    freeze(root/'complete.json',dict(updates=last,passes=4,tokens=tokens,input_tokens=input_tokens,stream=semhash,config=sha(root/'config.json')))
if __name__=='__main__':
    parser=argparse.ArgumentParser();parser.add_argument('arm',choices=['direct','distill','smoke']);parser.add_argument('rep',type=int,choices=[1,2])
    parser.add_argument('--micro',type=int,default=2);parser.add_argument('--memory-mib',type=int,default=850)
    a=parser.parse_args();model,head,mapping=prepare_model(a.rep,a.memory_mib)
    if a.arm=='smoke':smoke(a.rep,model,head,mapping,a.micro)
    else:train(a.rep,a.arm,model,head,mapping,a.micro)
