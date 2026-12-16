"""Matched MK-61 attention pilot. Run only through guard.py on the training host."""
import argparse
import json
import math
import os
from pathlib import Path
import sys
import time
from types import MethodType

import torch
from torch.nn import functional as F
from torch.utils.checkpoint import checkpoint

HERE = Path(__file__).resolve().parent
MATCH = Path(os.environ.get("KT_MATCH", Path.home()/"kon-tiki-matched-scope-20261203.GpGvqtPB"))
sys.path.insert(0, str(MATCH))
import train_match as paired

qat = paired.qat
STEPS = 512
RADIUS = 6.0
HARD = [1.] * 10
STREAM = "a48569071105ee29ce2c083f51598cfd87cf67065a71db38a34a2391f7a175ee"
DATA = "55e9dcf583a25975777700fed26a2b363c85db93ff209b8bb58f7a67192f6c68"


def initial(degree):
    # T_i(u)-1 pins P(1)=1, even after training. No panel data used here.
    u = torch.linspace(-1, 1, 8193, dtype=torch.float64)
    cols = torch.stack([torch.cos(i*u.acos())-1 for i in range(1, degree+1)], 1)
    target = torch.exp((u-1)*(RADIUS/2))-1
    return torch.linalg.lstsq(cols, target).solution.float()


def coefficients(c):
    # Convert once per head to monomials. Both the CPU and CUDA use Horner.
    a,b,e,d = F.pad(c, (0, 4-c.shape[-1])).unbind(-1)
    return torch.stack((1-a-2*b-e, a-3*e, 2*b-8*d, 4*e, 8*d), -1)


def attention(q, k, v, coeff, causal, degree, normalized=True):
    score = (q @ k.transpose(-2, -1)) * (1/math.sqrt(q.shape[-1]))
    if causal is not None:
        score = score.masked_fill(causal, -torch.inf)
    if not degree:
        return torch.softmax(score, -1) @ v
    delta = score - score.amax(-1, keepdim=True)
    u = 1 + delta.clamp(min=-RADIUS)*(2/RADIUS)
    c = coefficients(coeff).T[:,None,:,None,None]
    a = c[degree]
    for i in reversed(range(degree)):
        a = a*u + c[i]
    a = torch.where(delta > -RADIUS, a.clamp_min(0.), 0.)
    # Unnormalized branch is reserved for the synthetic ablation.
    if normalized:
        a = a/a.sum(-1, keepdim=True)
    return a @ v


def forward(self, x, cos, sin, blend):
    shape = x.shape
    y = qat.activation_int8(qat.rms(x, self.input_norm, self.epsilon))
    q = qat.rms(self.q(y, 1).view(*shape[:-1], 4, 32), self.q_norm, self.epsilon)
    k = qat.rms(self.k(y, 1).view(*shape[:-1], 2, 32), self.k_norm, self.epsilon)
    v = self.v(y, 1).view(*shape[:-1], 2, 32)
    q = qat.rotary(q, cos, sin).transpose(1, 2)
    k = qat.rotary(k, cos, sin).transpose(1, 2).repeat_interleave(2, dim=1)
    v = v.transpose(1, 2).repeat_interleave(2, dim=1)
    n = x.size(1)
    a = checkpoint(attention, q, k, v, self.poly, self.causal[:n,:n], self.degree,
                   use_reentrant=False, preserve_rng_state=False)
    x = x + self.o(qat.activation_int8(a.transpose(1, 2).reshape(shape)), 1)
    quant = paired.fit.original.ternary_input if self.trit else lambda u, b: qat.activation_int8(u)
    y = quant(qat.rms(x, self.post_norm, self.epsilon), blend)
    hidden = F.silu(self.gate(y, 1)) * self.up(y, 1)
    return x + self.down(quant(hidden, blend), 1)


def train(arm, degree, steps):
    assert os.environ.get("KT_GUARDED") == "1"
    assert torch.cuda.device_count() == 1
    gpu = torch.cuda.get_device_properties(0)
    assert 'B200' in gpu.name
    torch.cuda.set_per_process_memory_fraction(4608 * 2**20/gpu.total_memory)
    torch.manual_seed(paired.SEED)
    torch.set_num_threads(2)
    torch.set_float32_matmul_precision('highest')
    label = f"{arm}-d{degree}-{steps}"
    out = HERE/label
    out.mkdir(exist_ok=True)
    if (out/'complete.json').exists():
        raise FileExistsError(out)
    assert paired.sha(paired.PARENTS[arm]) == paired.PARENT_SHA[arm]
    assert paired.sha(paired.MASTERS[arm]) == paired.MASTER_SHA[arm]
    assert paired.sha(MATCH/'batch-indices.jsonl.gz') == STREAM
    assert paired.sha(MATCH/'training.jsonl.gz') == DATA
    data = paired.training_data(MATCH/'training.jsonl.gz')
    batches = list(paired.jsonlines(MATCH/'batch-indices.jsonl.gz'))[:steps]
    assert len(batches)==steps and all(len(b)==16 for b in batches)
    model, source = (paired.trit_net() if arm=='setun' else paired.dense_net()[:2])
    model.cuda()
    assert paired.export(arm, model, source, out/'zero.mka') == paired.PARENT_SHA[arm]
    teacher, teacher_src = paired.trit_net()
    teacher.cuda().eval()
    assert paired.export("setun",teacher,teacher_src,out/"teacher.mka")==paired.PARENT_SHA["setun"]
    teacher.requires_grad_(False)
    params = {name:p for name,p in model.named_parameters() if p.requires_grad}
    causal = torch.ones((1024,1024),dtype=torch.bool,device='cuda').triu(1)
    start_poly = initial(degree).to('cuda') if degree else None
    groups = [dict(params=[p for n,p in params.items() if not n.endswith('log_scale')]),
              dict(params=[p for n,p in params.items() if n.endswith('log_scale')])]
    rates = [2.5e-5, 2e-4]
    for layer in model.layers:
        layer.trit,layer.degree,layer.causal = (arm=='setun'),degree,causal
        layer.poly = torch.nn.Parameter(start_poly.repeat(4,1)) if degree else None
        layer.forward = MethodType(forward,layer)
    if degree:
        groups.append(dict(params=[layer.poly for layer in model.layers]))
        rates.append(8e-5)
    opt = torch.optim.AdamW(groups, fused=True, weight_decay=0)
    meta = dict(parent=paired.PARENT_SHA[arm],master=paired.MASTER_SHA[arm],
                source=DATA,stream=STREAM,steps=steps,seed=paired.SEED,degree=degree,
                gpu=os.environ["CUDA_VISIBLE_DEVICES"],script=paired.sha(Path(__file__)),
                device=gpu.name,params=sum(p.numel() for p in model.parameters() if p.requires_grad),
                examples=steps*16,torch=torch.__version__,lr=rates)
    paired.save(out/'config.json',meta)
    torch.cuda.synchronize()
    begin = time.monotonic()
    prompts = targets = 0
    for step, ids in enumerate(batches,1):
        t = int(data['length'][ids].max())
        n = int(data['size'][ids].max())
        prompts += int((data['length'][ids]-data['size'][ids]+1).sum())
        targets += int(data['size'][ids].sum())
        tokens = data['tokens'][ids,:t].cuda().long()
        pos,y,mask = (data[key][ids,:n].cuda().long() for key in ('position','labels','mask'))
        cut,foil = (data[key][ids].cuda().long() for key in ('focus','foil'))
        with torch.no_grad():
            guide = teacher(tokens[8:],pos[8:],HARD)[0]
        z = model(tokens,pos,HARD)[0]
        loss = paired.loss_terms(z,guide,y,mask,cut,foil)
        factor = min(step/48,1)*(.18+.82*(1+math.cos(math.pi*step/steps))/2)
        for group,rate in zip(opt.param_groups,rates,strict=True):
            group['lr'] = rate * factor
        opt.zero_grad(set_to_none=True)
        loss.backward()
        torch.nn.utils.clip_grad_norm_(model.parameters(),1,error_if_nonfinite=True)
        opt.step()
        if step==1 or step%32==0 or step==steps:
            torch.cuda.synchronize()
            stats = dict(step=step,seconds=time.monotonic()-begin,loss=loss.detach().item(),
                         max_reserved_mib=torch.cuda.max_memory_reserved()//2**20)
            paired.save(out/'status.json',stats)
            print(label,stats,flush=True)
    image = paired.export(arm,model,source,out/'weights.mka')
    torch.save({n:p.detach().cpu() for n,p in model.named_parameters() if p.requires_grad},out/'trainable.pt')
    # Never deploy the polynomial models as bare MKA. The sidecar is mandatory.
    spec = dict(sha256=image,degree=degree,radius=RADIUS,kernel="softmax" if not degree else "cheb")
    if degree:
        c = torch.stack([l.poly.detach().cpu() for l in model.layers])
        spec.update(cheb=c.tolist(),horner=coefficients(c).tolist(),initial=start_poly.tolist())
    paired.save(out/'attention.json',spec)
    paired.save(out/'complete.json',dict(**meta,**stats,prompt_tokens=prompts,target_tokens=targets,
                sha256=image,sidecar=paired.sha(out/'attention.json')))


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('family',choices=['setun','q4'])
    ap.add_argument('degree',choices=[0,2,3,4],type=int)
    ap.add_argument('steps',type=int,default=STEPS,nargs='?')
    args=ap.parse_args()
    train(args.family,args.degree,args.steps)
