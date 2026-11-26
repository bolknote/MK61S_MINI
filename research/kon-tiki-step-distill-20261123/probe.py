"""Check the entire distillation loss on newly verified training examples without saving updated weights."""
import sys
from step_common import *
def prepare_probe():
    from mine import init,fresh_pair
    from concurrent.futures import ProcessPoolExecutor
    import multiprocessing as mp
    samples=list(jsonlines(WORK/'probe-input.jsonl.gz'))
    with ProcessPoolExecutor(3,mp_context=mp.get_context('fork'),initializer=init,initargs=(1,)) as pool:
        rows=[q for pair in pool.map(fresh_pair,samples) for q in pair]
    packed(WORK/'probe-rows.jsonl.gz',rows)
def check_gpu():
    from fit import prepare_model,prepare,teach,delta
    from fit import F,torch,parametrize,old
    model,head,mapping=prepare_model(1,850);model.cuda()
    rows=list(jsonlines(WORK/'probe-rows.jsonl.gz'));steps={q['id']:prepare(q,mapping,'/steps',True) for q in rows}
    probs,cov=teach(model,head,rows,steps,mapping,1.25)
    assert probs,('zero teacher coverage in sample',cov)
    q=next(q for q in rows if q['id'] in probs);r=prepare(q,mapping)
    with parametrize.cached():
        z=old.logits(model,head,[r])[0]
        ce=F.cross_entropy(z,torch.tensor(r['target'],device=z.device))
        kl=delta(z,probs[q['id']],1.25)/len(probs[q['id']][0])
        loss=ce+.1*1.25**2*kl
    loss.backward();assert all(torch.isfinite(p.grad).all() for p in model.parameters() if p.grad is not None)
    save(WORK/'cross-view-probe.json',dict(rows=len(rows),natural=sum(q['natural_correct'] for q in rows),
        steps=sum(q['step_correct'] for q in rows),coverage=cov,hard_ce=float(ce.detach()),kl=float(kl.detach()),
        peak_mib=round(torch.cuda.max_memory_reserved()/2**20),updated_weights_saved=False))
def run():
    import subprocess
    from gpu import command
    prepare_probe()
    argv=command(1,'smoke',1);argv[argv.index('--name')+1]='kt-step23-crossview-probe'
    argv=argv[:argv.index(str(WORK/'fit.py'))]+[str(WORK/'probe.py'),'gpu']
    subprocess.run(argv,check=True)
if __name__=='__main__':
    if sys.argv[-1]=='gpu':check_gpu()
    else:run()
