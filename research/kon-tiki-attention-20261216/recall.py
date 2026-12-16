"""Synthetic multi-query associative recall on disposable copies of the four students."""
from pathlib import Path
import math
import os
import sys
import time
from types import MethodType

import torch
from torch.nn import functional as F
import pilot as p

# Distinct key and value alphabets. The answer is at the query position.
# All answers are absent from the query suffix, even during training.
SIZES = (32,64,128,256)
KEYS = 512
VALUES = 256
STEPS = 512
SEED = 9562116
BATCH = (16,16,12,6)

def sample(gen,n,b):
    keys=torch.rand((b,KEYS),generator=gen).argsort(1)[:,:n]
    values=torch.randint(VALUES,(b,n),generator=gen)
    order=torch.rand((b,n),generator=gen).argsort(1)
    pairs=torch.stack((keys,values+KEYS),-1).flatten(1)
    assert pairs.shape==(b,2*n)
    return torch.cat((pairs,keys.gather(1,order)),1).cuda(),values.gather(1,order).cuda()

def run(arm,degree):
    assert os.environ.get('KT_GUARDED')=='1'
    assert torch.cuda.device_count()==1
    gpu=torch.cuda.get_device_properties(0)
    assert 'B200' in gpu.name
    torch.cuda.set_per_process_memory_fraction(4608*2**20/gpu.total_memory)
    torch.set_num_threads(2)
    torch.set_float32_matmul_precision('highest')
    d=p.HERE/f'{arm}-d{degree}-512'
    assert p.paired.sha(d/'weights.mka')==p.paired.read(d/'complete.json')['sha256']
    model,source=(p.paired.trit_net() if arm=='setun' else p.paired.dense_net()[:2])
    causal=torch.ones((1024,1024),dtype=torch.bool,device='cuda').triu(1)
    for layer in model.layers:
        if degree:
            layer.poly=torch.nn.Parameter(torch.zeros(4,degree))
        else:
            layer.poly=None
        layer.degree,layer.trit,layer.causal=degree,arm=='setun',causal
        layer.forward=MethodType(p.forward,layer)
    master=torch.load(d/'trainable.pt',map_location='cpu',weights_only=True)
    params={k:m for k,m in model.named_parameters() if m.requires_grad}
    assert set(master)==set(params)
    with torch.no_grad():
        for k,m in params.items():
            m.copy_(master[k])
    model.cuda()
    # Check that the exported 3M parameters match the checkpoint. Only the
    # temporary synthetic vocabulary is reset. No MK-61 checkpoint is modified.
    image=p.paired.export(arm,model,source,p.HERE/f'recall-zero-{arm}-d{degree}.mka')
    assert image==p.paired.read(d/'complete.json')['sha256']
    torch.manual_seed(SEED)
    gen=torch.Generator().manual_seed(SEED+1)
    inputs=torch.nn.Embedding(KEYS+VALUES,128,device='cuda')
    with torch.no_grad():
        inputs.weight.mul_(model.embedding.std())
    head=torch.nn.Linear(128,VALUES,bias=False,device='cuda')
    def compute(x,n):
        t=x.size(1)
        cos=model.rope[:t,:,0].view(1,t,1,16)
        sin=model.rope[:t,:,1].view(1,t,1,16)
        h=inputs(x)
        for layer in model.layers:
            h=layer(h,cos,sin,1.)
        return head(p.qat.activation_int8(p.qat.rms(h[:,-n:,:],model.norm,model.epsilon)))
    groups=[dict(params=list(params.values())),dict(params=[inputs.weight,head.weight])]
    opt=torch.optim.AdamW(groups,weight_decay=0,fused=True)
    start=time.monotonic()
    for step in range(1,STEPS+1):
        idx=(step-1)%4
        n=SIZES[idx]
        x,y=sample(gen,n,BATCH[idx])
        opt.zero_grad(set_to_none=True)
        out=compute(x,n)
        loss=F.cross_entropy(out.flatten(0,1),y.flatten())
        loss.backward()
        torch.nn.utils.clip_grad_norm_([*params.values(),inputs.weight,head.weight],1,error_if_nonfinite=True)
        lr=min(step/32,1.)*(.25+.75*math.cos(.5*math.pi*step/STEPS)**2)
        opt.param_groups[0]['lr']=lr*3.e-4
        opt.param_groups[1]['lr']=lr*3.e-3
        opt.step()
        if step==1 or step%64==0:
            print(arm,degree,step,float(loss.detach()),torch.cuda.max_memory_reserved()//2**20,flush=True)
    results={}
    with torch.no_grad():
        for n in SIZES:
            scores=[]
            for seed in range(3):
                test=torch.Generator().manual_seed(410211+n*100+seed)
                correct=perfect=0
                for _ in range(8):
                    x,y=sample(test,n,4)
                    ok=compute(x,n).argmax(-1)==y
                    correct+=int(ok.sum())
                    perfect+=int(ok.all(dim=1).sum())
                scores.append(dict(correct=correct,total=32*n,perfect=perfect,queries=32))
            results[str(n)]=scores
    report=dict(image=image,keys=KEYS,values=VALUES,steps=STEPS,seed=SEED,seconds=time.monotonic()-start,
                max_reserved_mib=torch.cuda.max_memory_reserved()//2**20,results=results)
    print(report,flush=True)
    p.paired.save(d/'recall.json',report)

if __name__=='__main__':
    run(sys.argv[1],int(sys.argv[2]))
