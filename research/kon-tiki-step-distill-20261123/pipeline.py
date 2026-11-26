"""One-off server job. Each completed stage has a durable receipt outside .build."""
from concurrent.futures import ThreadPoolExecutor
import fcntl,os,subprocess,sys,time,traceback
from step_common import *
from gpu import invoke

def status(phase,**fields):save(WORK/'state.json',dict(phase=phase,updated=time.time(),**fields))
def cmd(*argv):
    subprocess.run([sys.executable,'-u',*map(str,argv)],cwd=WORK,check=True)
def prep(rep,action,workers):
    mark=WORK/'course'/f's{rep}'/(action+'.json')
    if mark.is_file():return
    pidfile=WORK/f'{action}-s{rep}.pid'
    if pidfile.is_file():
        proc=Path('/proc')/pidfile.read_text().strip()
        while proc.exists() and not mark.is_file():
            try:args=(proc/'cmdline').read_bytes().split(b'\0')
            except FileNotFoundError:break
            if b'mine.py' not in args or action.encode() not in args:break
            time.sleep(15)
    if not mark.is_file():cmd('mine.py',action,rep,workers)
def wave(rep):
    status('training',replica=rep,arms=['direct','distill'])
    def run(arm,card):
        path=WORK/'runs'/f's{rep}-{arm}'
        if (path/'complete.json').is_file():return
        # Transient GPU occupancy is recoverable; leave the resident Qwen process alone.
        while True:
            try:invoke(card,arm,rep);return
            except RuntimeError as error:
                s=str(error).lower()
                if not any(k in s for k in ('out of memory','cudaerroroutofmemory','device is busy','no cuda gpus are available')):raise
                save(WORK/'jobs'/f'waiting-gpu-{card}.json',dict(replica=rep,arm=arm,updated=time.time(),reason='insufficient available CUDA memory'))
                time.sleep(60)
    with ThreadPoolExecutor(2) as pool:
        fs=[pool.submit(run,arm,card) for arm,card in zip(('direct','distill'),((0,1) if rep==1 else (1,0)))]
        for f in fs:f.result()
    xs=[read(WORK/'runs'/f's{rep}-{a}'/'complete.json') for a in ('direct','distill')]
    for k in ('updates','tokens','input_tokens','stream'):assert xs[0][k]==xs[1][k],(rep,k)
def main():
    with (WORK/'pipeline.work.lock').open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        if (WORK/'final-scores.json').exists():
            cmd('report.py');cmd('cycle_check.py')
            status('complete',results=sha(WORK/'final-scores.json'));return
        for rep in (1,2):cmd('mine.py','parity',rep)
        status('archive-replay-and-authoring',replicas=[1,2])
        with ThreadPoolExecutor(2) as pool:
            fs=[pool.submit(prep,rep,'replay',14) for rep in (1,2)]
            for f in fs:f.result()
        status('waiting-for-sealed-corpus')
        while not (WORK/'seal.json').is_file():time.sleep(20)
        seal=read(WORK/'seal.json');assert seal['protocol']==sha(WORK/'protocol.json') and seal['design']==sha(WORK/'design.json')
        assert seal['isolation']==sha(WORK/'isolation-policy.json')
        for split,size in [('train',4096),('validation',512),('closed',1024)]:
            assert seal['panels'][split]['size']==size
            assert sha(WORK/'panels'/split/'tasks.jsonl.gz')==seal['panels'][split]['tasks']
        status('native-training-witnesses',replica=1)
        prep(1,'fresh',30)
        with ThreadPoolExecutor(1) as pool:
            second=pool.submit(prep,2,'fresh',17)
            wave(1)
            if not (WORK/'selection-lock.json').is_file():
                status('validation-and-lock',replica=1);cmd('measure.py','validate')
            second.result()
        wave(2)
        status('closed-native-q4');cmd('measure.py','test')
        status('complete',results=sha(WORK/'final-scores.json'))
if __name__=='__main__':
    try:main()
    except Exception as e:
        status('error',error=repr(e),traceback=traceback.format_exc()[-1800:]);raise
