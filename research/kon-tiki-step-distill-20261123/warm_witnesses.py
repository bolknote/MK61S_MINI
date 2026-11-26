"""Use idle host CPU for verified training witnesses without selecting or updating any weights."""
import time
from concurrent.futures import ProcessPoolExecutor
import multiprocessing as mp
from step_common import *
from mine import init,cached_fresh_pair
def run(rep):
    progress=WORK/f'witness-progress-s{rep}.json'
    done=set();rows=rescued=0
    with ProcessPoolExecutor(10,mp_context=mp.get_context('fork'),initializer=init,initargs=(rep,)) as pool:
        while not (WORK/'seal.json').exists():
            waiting=[p for p in sorted((WORK/'author-cache/validated/train/natural').glob('*.jsonl.gz')) if p.name not in done]
            if not waiting:time.sleep(20);continue
            for p in waiting:
                units=next(jsonlines(p))['units'];pairs=[u[i:i+2] for u in units for i in (0,2)]
                for results in pool.map(cached_fresh_pair,pairs):
                    rows+=len(results);rescued+=sum(v['step_correct'] and not v['natural_correct'] for v in results)
                done.add(p.name)
                save(progress,dict(train_rows=rows,step_rescues=rescued,packets=len(done),updated=time.time()))
if __name__=='__main__':
    import sys
    run(int(sys.argv[1]))
