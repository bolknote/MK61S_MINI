"""Hash training wordings, including physical-role variants and replay, without exporting the corpus."""
import collections,functools
from model_pack import *
from runtime import library,predict
UNARY=('neg','pow10','exp','log10','ln','asin','acos','atan','sin','cos','tan','sqrt','square','reciprocal','abs','sign','int','frac')
BINARY=('+','-','*','/','pow')
VOCAB=vocabulary()
def decoded(ids):return b''.join(VOCAB[t] for t in ids).decode()
def condition(ids):
    text=decoded(ids)
    return text.split('Задача: ',1)[1].split('\nЗаметки:',1)[0],text.split('МК-61: ',1)[1].split(';',1)[0]
def wire(ids):
    assert ids[-1]==30
    return bytes.fromhex(decoded(ids[:-1]).strip())
@functools.lru_cache(100000)
def triples(b):
    it=iter(b[1:])
    def item():
        v=next(it)
        if v<=14 or v==17:return 'leaf'
        if v==16:next(it);return 'literal'
        if 32<=v<32+len(UNARY):return [UNARY[v-32],item()]
        assert 64<=v<64+len(BINARY),v
        return [BINARY[v-64],item(),item()]
    t=item();assert next(it,None) is None;return paths(t)
def examples(node):
    if isinstance(node,dict):
        if 'input' in node and 'target' in node:yield node
        else:
            for k in ('primary','aux','views','anchors','examples'):
                if k in node:yield from examples(node[k])
    elif isinstance(node,list) and node and not isinstance(node[0],int):
        for v in node:yield from examples(v)
def run():
    words=set();used=set();counts={};plen={}
    inputs=[SUITE/'translator-grounding-38632/course-80000.jsonl',SUITE/'kon-tiki-quantity-roles-20261118/train.jsonl',
            SUITE/'kon-tiki-quantity-roles-20261118/replay.jsonl',SUITE/'kon-tiki-nested-12h-20261118/train-units.jsonl',
            TRAIN/'course.jsonl',TRAIN/'anchors.jsonl']
    for f in inputs:
        count=0
        for u in jsonlines(f):
            for r in examples(u):
                if 'task' in r:s=r['task']
                else:s,_=condition(r['input'])
                words.add(signature(s));count+=1
                for y in [r['target'],*r.get('alternatives',[]),*[r[k] for k in ('choice','B-parent') if k in r]]:
                    used.update(triples(wire(y)))
        assert count>0,f;counts[str(f.relative_to(SUITE))]=count
    packed(ROOT/'training-fingerprints.jsonl.gz',iter(sorted(words)))
    freeze(ROOT/'history.json',dict(words=len(words),triples=sorted(used),counts=counts,word_hashes=sha(ROOT/'training-fingerprints.jsonl.gz')))
    print('Historical overlap index',len(words),len(used),counts,flush=True)
def parity(name):
    key='B-parent' if name=='parent-B' else 'choice';lib=library(make(name));out=[];byangle=collections.Counter()
    for r in jsonlines(TRAIN/'anchors.jsonl'):
        if key not in r:continue
        task,angle=condition(r['input'])
        if byangle[angle]>=16:continue
        actual=predict(lib,dict(task=task,angle=angle))
        gold=wire(r[key]);assert bytes.fromhex(actual['spec'])==gold,(name,r['id'],actual,gold.hex())
        if byangle[angle]==1:
            cold=predict(lib,dict(task=task,angle=angle),True)
            assert all(cold[k]==actual[k] for k in ('code','spec','prompt','output','attempts','version'))
        byangle[angle]+=1;out.append(r['id'])
        if len(out)==48:break
    assert len(out)==48
    freeze(ROOT/(name+'-int8-parity.json'),dict(passed=len(out),ids=out,model=sha(make(name)),angles=dict(byangle),native=sha(ROOT/'native.so'),activation='INT8'))
if __name__=='__main__':
    import sys
    if len(sys.argv)==1:run()
    else:parity(sys.argv[1])
