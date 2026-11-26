"""Check structural overlap of task pairs independently of register names and operand presentation."""
import itertools
from families import LAWS, TOPICS, bind, make_policy
from common import *
from semantics import parse,registers
def minimized(trees):
    rr=sorted(set().union(*(registers(t) for t in trees)))
    def form(t,m):
        if isinstance(t,str):return m[t]
        if isinstance(t,dict):return 'const:'+str(t.get('constant','pi'))
        children=[form(q,m) for q in t[1:]]
        if t[0] in ('*','+'):children.sort()
        return t[0]+'('+','.join(children)+')'
    return min('|'.join(sorted(form(t,dict(zip(rr,perm))) for t in trees)) for perm in itertools.permutations('abcd'[:len(rr)]))
def audit_design():
    held=make_policy()['held'];previous=set()
    for f in [*sorted((PRIOR/'panels').glob('*/tasks.jsonl.gz')),PRIOR/'status-validation/tasks.jsonl.gz']:
        for q in jsonlines(f):previous.update(paths(q['tree']))
    previous.update(map(tuple,read(PRIOR/'history.json')['triples']))
    clean={s:{tuple(t) for t in v}-previous for s,v in held.items()}
    schemes={};taken=set();excluded={}
    for s,rows in LAWS.items():
        schemes[s]=set();excluded[s]=[]
        for i,r in enumerate(rows):
            key=minimized([parse(bind(f,['R0','R1','R2','R3'])) for f in r[1:3]])
            if key in taken:excluded[s].append(f'{s}-law-{i}')
            else:schemes[s].add(key)
        taken.update(schemes[s])
    for a,b in itertools.combinations(schemes,2):
        assert not schemes[a]&schemes[b],(a,b,schemes[a]&schemes[b])
        assert not set(TOPICS[a])&set(TOPICS[b])
    manifest=dict(eligible_chain_witnesses={s:sorted(v) for s,v in clean.items()},
        physical_paired_structures={s:sorted(v) for s,v in schemes.items()},excluded_paired_laws=excluded,old_observed_triples=len(previous),
        policy='At least one held-out operator triple new to all archived training and observed validation/test trees per chain contrast. Paired physical intents disjoint after register renaming and commutative operand swaps.')
    return clean,manifest
