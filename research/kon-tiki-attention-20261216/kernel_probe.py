"""Approximation and normalization ablation on actual scores before softmax.
These are frozen inputs, not an end-to-end accuracy score.
"""
import array
import json
import math
from pathlib import Path
import sys

def fit(degree):
    # Same constrained least squares as the training initializer, in fp64.
    table=[]
    for i in range(8193):
        x=i/4096-1
        table.append([x-1,2*x*x-2,4*x**3-3*x-1,8*x**4-8*x*x][:degree]+[math.exp(3*x-3)-1])
    mat=[[math.fsum(v[i]*v[j] for v in table) for j in range(degree+1)] for i in range(degree)]
    for i in range(degree):
        mat[i]=[x/mat[i][i] for x in mat[i]]
        for j in range(degree):
            if i!=j:
                mat[j]=[x-mat[j][i]*y for x,y in zip(mat[j],mat[i])]
    a,b,c,d=[v[-1] for v in mat]+[0.]*(4-degree)
    return 1-a-2*b-c,a-3*c,2*b-8*d,4*c,8*d

def rows(path):
    w=array.array("f")
    w.frombytes(path.read_bytes())
    at=0
    for t in range(524):
        for head in range(40):
            peak=w[at]
            delta=[s-peak for s in w[at+1:at+t+2]]
            assert max(delta)==0.
            yield t,head,delta
            at+=t+2
    assert at==len(w)

def approximate(delta,c):
    a,b,d,e,f=c
    return [max(0.,a+x*(b+x*(d+x*(e+x*f)))) if x>-1 else 0. for x in (1+s/3 for s in delta)]

def main(root):
    kernels={f'T{i}':fit(i) for i in (2,3,4)}
    # Fit one binary shift per (layer,head) for the division-free control.
    # No per-position data or test-row denominator is used in this branch.
    moments={name:[[0.,0.] for h in range(40)] for name in kernels}
    for _,h,delta in rows(root/'case0/scores.bin'):
        for name,c in kernels.items():
            total=sum(approximate(delta,c))
            moments[name][h][0]+=total
            moments[name][h][1]+=total*total
    gains={k:[2**round(math.log2(a/b)) for a,b in v] for k,v in moments.items()}
    stats={k:dict(total_variation=0.,max_tv=0.,fixed_gain_mae=0.,max_mass_error=0.,modes_equal=0,rows=0)
           for k in kernels}
    for t,h,delta in rows(root/'case1/scores.bin'):
        soft=list(map(math.exp,delta))
        z=sum(soft)
        i=delta.index(0.)
        for name,c in kernels.items():
            weights=approximate(delta,c)
            total=sum(weights)
            assert total>0 and math.isfinite(total)
            tv=.5*sum(abs(a/total-b/z) for a,b in zip(weights,soft))
            err=abs(total*gains[name][h]-1)
            r=stats[name]
            r['rows']+=1
            r['total_variation']+=tv
            r['max_tv']=max(r['max_tv'],tv)
            r['modes_equal']+=weights.index(max(weights))==i
            r['fixed_gain_mae']+=err
            r['max_mass_error']=max(r['max_mass_error'],err)
    for name,r in stats.items():
        for key in ('total_variation','fixed_gain_mae'):
            r[key]/=r['rows']
    print(stats)
    (root/'ablation.json').write_text(json.dumps(dict(kernels=kernels,metrics=stats,
        calibration='square_sin',test='square_sum',gains=gains),indent=2)+'\n')

if __name__=='__main__':
    main(Path(sys.argv[1]))
