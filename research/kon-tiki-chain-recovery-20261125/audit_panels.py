"""Independently check source separation immediately before opening the new test."""
from study import *
from author import load_training_words
from reserve import chain_shape

def audit():
    known=load_training_words();seen=set();ids=set()
    design=read(HERE/'design.json');shapes={};receipts={}
    all_train=set()
    for rep in (1,2):
        d=HERE/'mining'/f's{rep}'
        for f in sorted(d.glob('shard-*.gz')):
            assert sha(f)==read(f.with_suffix('.json'))['sha256']
            for row in jsonlines(f):
                assert row['signature'] in known
                all_train.add(row['signature'])
    for split in PANELS:
        d=HERE/'panels'/split
        rc=read(d/'seal.json');p=d/'tasks.jsonl.gz';assert sha(p)==rc['tasks']
        qs=list(jsonlines(p));hs={signature(q['task']) for q in qs};ks={q['id'] for q in qs}
        assert len(hs)==len(ks)==len(qs) and not hs&(known|seen) and not ks&ids
        assert not hs&all_train
        seen.update(hs);ids.update(ks)
        chains=[q for q in qs if q['cohort']=='chain']
        shapes[split]={chain_shape(q['tree']) for q in chains}
        assert not shapes[split]&set(design['excluded_chain_shapes'])
        reserved=set(map(tuple,design['chains']['held'][split]))
        receipts[split]=dict(total=len(qs),chain_shapes=len(shapes[split]),
            chains_with_own_reserved_triple=sum(bool(paths(q['tree'])&reserved) for q in chains),
            independent_normalized_wordings=len(hs),seal=sha(d/'seal.json'))
    assert not shapes['validation']&shapes['closed']
    freeze(HERE/'split-audit.json',dict(panels=receipts,unique_mined_wordings=len(all_train),overlap=0,
        normalized_wordings_compared=len(known),shared_validation_closed_chain_shapes=0))
