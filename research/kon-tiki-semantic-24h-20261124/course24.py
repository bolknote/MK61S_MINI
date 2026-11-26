"""Compile fresh curriculum records with the production codec and check them in ROM."""
import collections
import multiprocessing as mp
import time
from settings24 import *
from design24 import LAWS, HELD, train_unit, make_policy
from runtime import audit, bank_arrays, library
from semantics import make_bank, prepare
from wire import Codec, spec_bytes
from model_pack import vocabulary

def configure():
    freeze(HERE/'protocol.json',protocol())
    freeze(HERE/'design.json',dict(shapes=list(LAWS),held_quantities=HELD,chains=make_policy(),
                                 source=sha(HERE/'design24.py'),split_before_prose=True))
    for rep in (1,2):
        receipt=read(STEP/'backup-and-export-parity.json')[f's{rep}-pairs-192000']
        base=STEP/'parents'/f's{rep}-pairs-192000'
        assert sha(base/'trainable.safetensors')==receipt['master'] and sha(base/'model.mkqb')==receipt['packet']
        assert sha(PRIOR/'models'/f's{rep}-pairs-192000.mka')==receipt['native']
    assert sha(PRIOR/'native.so')==read(PRIOR/'parent-B-int8-parity.json')['native']

def init():
    global codec,rom,pieces
    codec=Codec(PRIOR/'models/s1-pairs-192000.mka');rom=library();pieces=vocabulary()

def semantic_positions(tokens,pieces,masks=None):
    # A SPEC begins with the destination byte. The remaining bytes encode the
    # expression in prefix order. BPE can fuse a space and a hex digit.
    assert tokens[-1]==30
    digits=0;weights=[]
    for i,token in enumerate(tokens[:-1]):
        piece=pieces[token]
        assert all(c in b'0123456789ABCDEF ' for c in piece),piece
        width=sum(c!=32 for c in piece)
        choice=masks is None or masks[i].bit_count()>1
        weights.append(3 if width and digits>=2 and choice else 1)
        digits+=width
    assert digits>=4 and digits%2==0
    return weights+[1]

def encode_unit(unit,checked=False):
    if not checked:unit=prepare(unit)
    out=[]
    for i,q in enumerate(unit):
        other=unit[1-i] if len(unit)==2 else None
        xs,ys=make_bank(q,other);bank=bank_arrays(xs,ys)
        inp,pool=codec.prompt(q['task'],q['angle'])
        tokens=codec.encode(spec_bytes(q,pool));code,masks=codec.compile(tokens)
        if len(inp)+len(tokens)>1024:raise ValueError('context overflow')
        if audit(rom,q['angle'],code,bank)['passed']!=64:raise ValueError('reference fails native ROM')
        weights=semantic_positions(tokens,pieces,masks)
        out.append(dict(id=q['id'],input=inp,target=tokens,weights=weights,shape=q.get('law','free'),
                        bank_hash=q['bank_hash'],task=q['task'],pair=q['pair'],angle=q['angle'],native_hex=code))
    return out
def instance(args):
    shard,idx=args
    for attempt in range(20):
        unit=train_unit(shard,idx+100000*len(LAWS)*attempt)
        try:return encode_unit(unit)
        except (ValueError,ArithmeticError):
            continue
    raise RuntimeError(('unable to verify generated training unit',shard,idx))
def artifact(path,rows,**extra):
    packed(path,rows);freeze(path.with_suffix('.json'),dict(sha256=sha(path),count=len(rows),**extra))
def build():
    configure()
    folder=HERE/'course';folder.mkdir(exist_ok=True)
    with mp.get_context('fork').Pool(18,initializer=init) as pool:
        for shard in range(SHARDS):
            out=folder/f'expanded-{shard:02}.jsonl.gz';receipt=out.with_suffix('.json')
            if receipt.exists():
                assert sha(out)==read(receipt)['sha256'];continue
            units=list(pool.imap(instance,((shard,k) for k in range(len(LAWS)*BINDINGS)),chunksize=3))
            rows=[q for u in units for q in u];counts=collections.Counter(q['shape'] for q in rows)
            assert set(counts)==set(LAWS) and min(counts.values())>=BINDINGS
            artifact(out,rows,shapes=len(counts),units=len(units),checks_per_row=64)
            if shard==0:diagnostic()
            print('shard',shard,len(rows),flush=True)
    save(HERE/'course-complete.json',dict(shards=SHARDS,rows=sum(read(p)['count'] for p in folder.glob('expanded-*.jsonl.json'))))
def diagnostic():
    path=HERE/'diagnostic'/'tasks.jsonl.gz'
    if path.with_suffix('.json').exists():return
    # Fixed single members, sampled before any update; keep their original paired bank.
    rows=[];expected={q['id']:q for q in jsonlines(HERE/'course'/'expanded-00.jsonl.gz')}
    for idx in rng('kt24-training-probe-64').sample(range(len(LAWS)*BINDINGS),64):
        for attempt in range(20):
            u=train_unit(0,idx+100000*len(LAWS)*attempt)
            if u[0]['id'] in expected:break
        u=prepare(u);q=u[0];xs,ys=make_bank(q,u[1] if len(u)>1 else None)
        assert q['bank_hash']==expected[q['id']]['bank_hash']
        rows.append(dict(id=q['id'],task=q['task'],angle=q['angle'],reference_code=q['reference_code'],
                         bank_hash=q['bank_hash'],inputs=xs,outputs=ys))
    artifact(path,rows,role='training diagnostic only')
if __name__=='__main__':build()

