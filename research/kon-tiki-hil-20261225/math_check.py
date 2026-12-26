"""Use the same model/host, swapping only MK61_AI_FAST_MATH's std::exp overload."""
from prepare import *
def main():
    if 'build' in sys.argv:build(False)
    summary={}
    for k,path in PROFILES_MKA.items():
        lib=engine(path,False)
        ref=read(B/('oracle-'+k)/'oracle.json')
        assert ref['model']==sha(path.read_bytes())
        summary[k]={}
        for key,q in cases().items():
            f=trace(lib,key,q)
            t=ref['cases'][key]
            assert t['ids']==f['ids']
            at=next((i for i,(x,y)in enumerate(zip(t['hashes'],f['hashes'],strict=True)) if x!=y),None)
            n=sum(i!=j for i,j in zip(t['hashes'],f['hashes']))
            ids=next((i for i,(x,y)in enumerate(zip(t['decode'],f['decode'])) if x[2]!=y[2]),None)
            summary[k][key]=dict(fp32=f['evaluation']['hex'],fp64=t['evaluation']['hex'],training=t.get('training_hex'),
                                 different_hashes=n,first_hash_position=at,first_different_id=ids)
            print(k,key,summary[k][key],flush=True)
    save(B/'math.json',summary)
if __name__=='__main__':main()
