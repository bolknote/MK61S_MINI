"""Matched fixed-update continuations from the same six-hour master."""
import fcntl, json, time
from recovery_settings import *
import fit24 as previous
from fit import prepare_model, delta, old
import torch
import torch.nn.functional as F
from torch.nn.utils import parametrize

class LostChains:
    def __init__(self, rep, data):
        self.folder = HERE/'mining'/f's{rep}'
        self.data = data
        self.parts = 0
        self.rows = []

    def sample(self, rep, step, start):
        required = min(POOL_SIZE//FIRST_SHARD, 1+(step-start-1)//4096)
        while self.parts < required:
            p = self.folder / f'shard-{self.parts:02}.gz'
            receipt = p.with_suffix('.json')
            while not receipt.is_file():
                done=self.folder/'complete.json'
                if done.is_file() and self.parts>=read(done)['shards']:break
                time.sleep(5)
            if not receipt.exists():break
            meta=read(receipt)
            assert sha(p)==meta['sha256'] and meta['source']==sha(self.folder/'source.json')
            rows=list(jsonlines(p))
            assert len(rows)==meta['count'] and all(r['parent_pass']==r['gold_pass']==64 and r['six_pass']<64 for r in rows)
            self.rows.extend(self.data.prepare(r) for r in rows)
            self.parts+=1
        assert self.rows
        return rng('kt25-lost-example',SEEDS[rep-1],step).choice(self.rows)

def update(model, head, params, opt, batch, teacher, step):
    batch=sorted(batch,key=lambda q:len(q['tokens'][0]))
    supported=sum(len(teacher[q['id']][0]) for q in batch if q['id'] in teacher)
    opt.param_groups[0]['lr']=previous.rate(step)
    opt.zero_grad(set_to_none=True)
    value=0.
    for j in range(0,len(batch),4):
        sub=batch[j:j+4]
        terms=[]
        with parametrize.cached():
            for r,logits in zip(sub,old.logits(model,head,sub),strict=True):
                gold=torch.tensor(r['target'],device=logits.device)
                ce=F.cross_entropy(logits,gold,reduction='none')
                loss=ce.sum()/len(gold)/len(batch)
                if r['id'] in teacher:
                    loss=loss+.1*1.25**2*delta(logits,teacher[r['id']],1.25)/supported
                terms.append(loss)
            part=torch.stack(terms).sum()
        part.backward()
        value+=float(part.detach())
    torch.nn.utils.clip_grad_norm_(list(params.values()),1.,error_if_nonfinite=True)
    opt.step()
    torch.cuda.synchronize()
    return value

def train(rep,arm):
    out=HERE/'runs'/f's{rep}-{arm}'
    if (out/'complete.json').exists():return
    assert read(HERE/'protocol.json')==json.loads(enc(protocol()))
    archived=six(rep)
    manifest=read(archived/'manifest.json')
    start=manifest['step'];endpoints={marks(rep)[str(h)]:h for h in HOURS}
    assert start==marks(rep)['6'] and sha(archived/'trainable.safetensors')==manifest['master']
    parent,head,mapping=prepare_model(rep,4500)
    data=previous.Course(rep,parent.cuda().eval(),head,mapping)
    del parent
    data.teacher_active=True
    model=old.create('body',archived/'trainable.safetensors').eval()
    model.packed(out/'initial.mkqb')
    assert old.student.normalized(out/'initial.mkqb')==old.student.normalized(archived/'model.mkqb')
    frozen=old.frozen_digest(model)
    assert frozen==manifest['frozen']
    model.cuda().train()
    params={n:p for n,p in model.named_parameters() if p.requires_grad}
    assert sum(p.numel() for p in params.values())==1969408
    torch.manual_seed(SEEDS[rep-1]);torch.cuda.manual_seed(SEEDS[rep-1])
    opt=torch.optim.AdamW(params.values(),lr=previous.rate(start+1),weight_decay=.001,foreach=False)
    config=dict(rep=rep,arm=arm,seed=SEEDS[rep-1],start=start,last=max(endpoints),
        protocol=sha(HERE/'protocol.json'),input_master=manifest['master'],input_packet=manifest['packet'],
        frozen=frozen,original_kl=data.coverage,implementation=sha(Path(__file__)),device=torch.cuda.get_device_name(0))
    freeze(out/'config.json',config)
    identity=sha(out/'config.json');lost=LostChains(rep,data)
    state=dict(step=start,updates=0,common='0'*64,stream='0'*64,input_tokens=0,output_tokens=0,
               replacements=0,active_seconds=0.)
    receipt=out/'resume.json'
    if receipt.is_file():
        meta=read(receipt);p=out/meta['file'];assert sha(p)==meta['sha256']
        saved=torch.load(p,map_location='cpu',weights_only=False)
        assert saved['identity']==identity
        with torch.no_grad():
            for n,v in params.items():v.copy_(saved['params'][n])
        opt.load_state_dict(saved['optimizer']);torch.set_rng_state(saved['cpu']);torch.cuda.set_rng_state(saved['gpu'])
        state=saved['state'];del saved
    def persist(hour=None):
        # Milestone optimizer states remain recoverable after rolling saves overwrite their slots.
        latest=read(receipt)['file'] if receipt.exists() else ''
        name=f'h{hour:02}/optimizer.pt' if hour else ('resume-1.pt' if latest=='resume-0.pt' else 'resume-0.pt')
        p=out/name;p.parent.mkdir(exist_ok=True)
        temporary=p.with_suffix('.part')
        torch.save(dict(identity=identity,state=state.copy(),optimizer=opt.state_dict(),
            params={n:v.detach().cpu() for n,v in params.items()},cpu=torch.get_rng_state(),gpu=torch.cuda.get_rng_state()),temporary)
        temporary.replace(p);save(receipt,dict(step=state['step'],file=name,sha256=sha(p)))
    def snapshot(h):
        folder=out/f'h{h:02}';folder.mkdir(exist_ok=True)
        for name,writer in [('model.mkqb',model.packed),('trainable.safetensors',model.save_checkpoint)]:
            p=folder/name;temp=p.with_suffix('.part');writer(temp);temp.replace(p)
        persist(h)
        freeze(folder/'manifest.json',dict(hour=h,step=state['step'],common=state['common'],
            packet=sha(folder/'model.mkqb'),master=sha(folder/'trainable.safetensors'),
            optimizer=read(receipt)['sha256'],frozen=frozen))
    # If interrupted between writing the milestone optimizer and publishing its manifest.
    if state['step'] in endpoints:
        h=endpoints[state['step']]
        if not (out/f'h{h:02}'/'manifest.json').exists():snapshot(h)
    for step in range(state['step']+1,max(endpoints)+1):
        batch=data.batch(step);original=batch[12]['id']
        assert original.startswith('old-') and len(batch)==16
        common=[r['id'] for r in batch]
        if arm=='recover':
            batch[12]=lost.sample(rep,step,start)
            state['replacements']+=1
        ids=[r['id'] for r in batch]
        assert [i for i,(x,y) in enumerate(zip(ids,common)) if x!=y]==([12] if arm=='recover' else [])
        state['common']=digest(enc([state['common'],common]))
        state['stream']=digest(enc([state['stream'],ids]))
        state['input_tokens']+=sum(q['prompt_len'] for q in batch)
        state['output_tokens']+=sum(len(q['target']) for q in batch)
        begin=time.monotonic()
        loss=update(model,head,params,opt,batch,data.kl,step)
        state['active_seconds']+=time.monotonic()-begin
        state.update(step=step,updates=step-start)
        if step==start+1 or step%64==0 or step in endpoints:
            status=dict(**state,loss=loss,lr=previous.rate(step),updated=time.time(),
                old_slot=original,used_slot=ids[12],eligible_lost=len(lost.rows),peak_mib=round(torch.cuda.max_memory_reserved()/2**20))
            if step==start+1 and not (out/'first-update.json').exists():
                freeze(out/'first-update.json',dict(**status,batch=ids,baseline_batch=common))
            save(out/'status.json',status)
            if step in endpoints:snapshot(endpoints[step])
            elif step==start+1 or step%512==0:persist()
    assert old.frozen_digest(model)==frozen
    freeze(out/'complete.json',dict(**state,config=identity,final=sha(out/'h24'/'manifest.json')))

if __name__=='__main__':
    rep,arm=int(sys.argv[1]),sys.argv[2]
    assert rep in (1,2) and arm in ARMS
    train(rep,arm)
