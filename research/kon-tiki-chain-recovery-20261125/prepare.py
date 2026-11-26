"""Reserve the panels, then mine the two independent model lineages."""
from concurrent.futures import ThreadPoolExecutor
import subprocess
from study import *
from reserve import reserve

def miner(rep):
    with (HERE/f'mining-s{rep}.log').open('ab') as log:
        subprocess.run([sys.executable,'-B','-u',str(HERE/'mine_lost.py'),str(rep)],cwd=HERE,stdout=log,stderr=log,check=True)

if __name__=='__main__':
    reserve()
    with ThreadPoolExecutor(2) as threads:
        list(threads.map(miner,(1,2)))
