"""Read back a real AdamW update and cross-check the paired exposure and witnesses."""
from study import *
from concurrent.futures import ThreadPoolExecutor
import json,subprocess,time

INSPECT = """import hashlib,io,json,sys,torch
from pathlib import Path
from safetensors.torch import load_file
torch.set_num_threads(1)
folder,initial=map(Path,sys.argv[1:]);base=load_file(str(initial),device='cpu')
for _ in range(3):
    rc=json.loads((folder/'resume.json').read_bytes())
    raw=(folder/rc['file']).read_bytes()
    if hashlib.sha256(raw).hexdigest()==rc['sha256']:break
else:raise RuntimeError('rolling checkpoint changed during read')
saved=torch.load(io.BytesIO(raw),map_location='cpu',weights_only=False)
params=saved['params'];moments=saved['optimizer']['state'];n=saved['state']['updates']
assert params.keys()==base.keys() and saved['state']['step']==rc['step'] and n>=1
assert all(torch.isfinite(v).all() for v in params.values())
assert moments and all(int(v['step'])==n and torch.isfinite(v['exp_avg']).all() and torch.isfinite(v['exp_avg_sq']).all() for v in moments.values())
changed=sum(torch.count_nonzero(v!=base[k]).item() for k,v in params.items())
count=sum(v.numel() for v in params.values())
assert count==1969408 and changed>0 and any(torch.count_nonzero(v['exp_avg']) for v in moments.values())
print(json.dumps(dict(step=rc['step'],updates=n,changed_parameters=changed,parameters=count,adamw_states=len(moments),sha256=rc['sha256'])))
"""

def inspect(pair):
    rep,arm=pair
    out=HERE/'runs'/f's{rep}-{arm}'
    raw=subprocess.check_output(['sudo','-n','docker','exec',f'kt-chain25-s{rep}-{arm}','python3','-B','-c',INSPECT,
        str(out),str(six(rep)/'trainable.safetensors')],timeout=85)
    return pair,json.loads(raw)

def proof():
    evidence={}
    with ThreadPoolExecutor(4) as pool:
        saved=dict(pool.map(inspect,[(r,a) for r in (1,2) for a in ARMS]))
    for rep in (1,2):
        out=[HERE/'runs'/f's{rep}-{a}' for a in ARMS]
        first=[read(d/'first-update.json') for d in out]
        config=[read(d/'config.json') for d in out]
        for key in ('seed','input_master','input_packet','frozen','original_kl','start','last','device'):
            assert config[0][key]==config[1][key],key
        a,b=first
        assert a['common']==b['common'] and a['baseline_batch']==b['baseline_batch']==a['batch']
        assert [i for i,(x,y) in enumerate(zip(a['batch'],b['batch'],strict=True)) if x!=y]==[12]
        assert a['replacements']==0 and b['replacements']==1 and a['step']==b['step']==marks(rep)['6']+1
        source=HERE/'mining'/f's{rep}';witness=None;rows=[]
        for p in sorted(source.glob('shard-*.json')):
            data=p.with_suffix('.gz');assert sha(data)==read(p)['sha256']
            rows.extend(jsonlines(data))
        assert len(set(q['signature'] for q in rows))==len(rows)
        assert all(q['parent_pass']==q['gold_pass']==64 and 0<=q['six_pass']<64 for q in rows)
        witness=next(q for q in rows if q['id']==b['used_slot'])
        checkpoints=[read(d/'resume.json') for d in out]
        assert all(v['step']>=a['step'] and (d/v['file']).stat().st_size>20_000_000 for d,v in zip(out,checkpoints))
        evidence[f's{rep}']=dict(gpu=config[0]['device'],six_hour_step=config[0]['start'],final_step=config[0]['last'],
            equal_initial_master=config[0]['input_master'],common_batch_hash=a['common'],changed_positions=[12],
            first_step=a['step'],verified_published=len(rows),witness={k:witness[k] for k in
            ('id','task','angle','parent_pass','six_pass','gold_pass','parent_hex','six_hex','gold_hex')},
            checkpoints=checkpoints,optimizer_check={arm:saved[rep,arm] for arm in ARMS},
            steps={arm:read(d/'status.json')['step'] for arm,d in zip(ARMS,out)})
    freeze(HERE/'launch-proof.json',dict(protocol=sha(HERE/'protocol.json'),seeds=evidence,checked=time.time()))
if __name__=='__main__':
    if not (HERE/'launch-proof.json').exists():proof()
