"""Paired change in whole-program accuracy with cluster-resampled intervals."""
from collections import defaultdict
from paths import *

def paired(rows, first, second, group):
    by_family = defaultdict(list)
    gains = losses = both = neither = 0
    for i, (q, _) in rows.items():
        if group != 'total' and q['cohort'] != group:
            continue
        a, b = first[i], second[i]
        gains += b and not a
        losses += a and not b
        both += a and b
        neither += not a and not b
        by_family[q['family']].append(int(b) - int(a))
    groups = [(len(v), sum(v)) for v in by_family.values()]
    N = both + neither + gains + losses
    generator = rng('paired-families-20261123',group)
    draws = []
    for _ in range(4000):
        n = delta = 0
        for j in range(len(groups)):
            count, net = groups[generator.randrange(len(groups))]
            n += count
            delta += net
        draws.append(100*delta/n)
    draws.sort()
    return dict(n=N,clusters=len(groups),gains=gains,losses=losses,both=both,neither=neither,
                net=gains-losses,delta_pp=round(100*(gains-losses)/N,2),
                interval_pp=[round(draws[99],2),round(draws[3899],2)])

def comparisons(rows, scores, primary, endpoints, fingerprint):
    lst = {k:{p['id']:p['correct'] for p in jsonlines(ROOT/'scores/closed'/k/'predictions.jsonl.gz')} for k in scores}
    assert all(set(v)==set(rows) for v in lst.values())
    pairs = [('parent-B',k) for k in scores if k!='parent-B']
    for section in (primary,endpoints):
        for seed in ('s1','s2'):
            one=next(n for n in section if n.startswith(seed+'-pairs'))
            two=next(n for n in section if n.startswith(seed+'-transfer'))
            pairs.append((one,two))
    out = {a+' -> '+b:{g:paired(rows,lst[a],lst[b],g) for g in ('total',*GROUPS)} for a,b in dict.fromkeys(pairs)}
    freeze(ROOT/'paired-results.json',dict(impl=fingerprint,comparison=out,draws=4000,
            unit='contrast pair for chains; story topic for other tasks, shared topics resampled together in overall interval'))

