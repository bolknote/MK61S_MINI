"""Run a sealed first-seed diagnostic on CPU while the main panel is authored."""
import multiprocessing as mp, sqlite3, time
import evaluate_remote as ev
from paths import *
from runtime import bank_arrays
from model_pack import make
from paired import paired

def run():
    d=ROOT/'status-validation'
    plan=read(d/'plan.json')
    seal=read(d/'freeze.json')
    assert sha(d/'plan.json')==seal['plan'] and sha(d/'tasks.jsonl.gz')==seal['tasks']
    assert sha(d/'banks.jsonl.gz')==seal['banks'] and seal['rows']==64
    assert plan['native_policy']==sha(ROOT/'native-policy.json') and plan['main_protocol']==sha(ROOT/'protocol.json')
    for n,h in plan['main_sources'].items():assert sha(ROOT/n)==h
    for name in ('parent-B','choice'):
        control=read(ROOT/(name+'-int8-parity.json'))
        assert control['passed']==48 and control['native']==sha(ROOT/'native.so') and control['model']==sha(make(name))
    rows={}
    for q,b in zip(jsonlines(d/'tasks.jsonl.gz'),jsonlines(d/'banks.jsonl.gz'),strict=True):
        assert q['id']==b['id'] and q['id'] not in rows and q['bank_hash']==digest(enc([b['inputs'],b['outputs']]))
        rows[q['id']]=(q,bank_arrays(b['inputs'],b['outputs']))
    assert len(rows)==64 and sum(q['cohort']=='ordinary' for q,_ in rows.values())==32
    ev.PANELS['status']=rows
    ev.FINGERPRINT='status-'+digest(enc([sha(d/'freeze.json'),sha(ROOT/'native.so'),sha(ROOT/'evaluate_remote.py'),sha(Path(__file__))]))
    def status(phase,**info):save(d/'progress.json',dict(phase=phase,**info,updated=time.time()))
    ev.stamp=status
    with sqlite3.connect(ROOT/'rom-cache.sqlite3') as db:
        db.execute('PRAGMA journal_mode=WAL')
        db.execute('CREATE TABLE IF NOT EXISTS checks (impl TEXT, bank TEXT, angle TEXT, code TEXT, body TEXT, PRIMARY KEY (impl,bank,angle,code)) WITHOUT ROWID')
    with mp.get_context('fork').Pool(16,initializer=ev.init_worker) as pool:
        gold=list(pool.imap_unordered(ev.gold,[('status',i) for i in rows],chunksize=1))
        assert len(gold)==64 and {i for s,i in gold}==set(rows)
        table={name:ev.evaluate(pool,'status',name) for name in plan['models']}
    outcomes={name:{r['id']:r['correct'] for r in jsonlines(ROOT/'scores/status'/name/'predictions.jsonl.gz')} for name in table}
    compare={name:{g:paired(rows,outcomes['parent-B'],outcomes[name],g) for g in ('ordinary','chain','total')} for name in table if name!='parent-B'}
    freeze(d/'results.json',dict(table=table,paired=compare,physical_cases=64*64,
                                seal=sha(d/'freeze.json'),historical_control_runs=96,
                                native=sha(ROOT/'native.so'),packets=dict(ev.MODELS)))
    status('complete',results=sha(d/'results.json'))
    print(table,flush=True)

if __name__=='__main__':run()

