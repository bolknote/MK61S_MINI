"""Own four resumable GPU runs, with held-out tasks outside the training mounts."""
from concurrent.futures import ThreadPoolExecutor
import fcntl, os, subprocess, time
from study import *
from gpu import IMAGE

def command(rep,arm):
    name=f'kt-chain25-s{rep}-{arm}'
    args=['sudo','-n','docker','run','--rm','--init','--network=none','--gpus',f'device={rep-1}','--name',name,
          '--user',f'{os.getuid()}:{os.getgid()}','-e','HF_HOME=/tmp/hf','-e','HF_HUB_OFFLINE=1',
          '-e','TRANSFORMERS_OFFLINE=1','-e','PYTHONDONTWRITEBYTECODE=1','-e','OMP_NUM_THREADS=2','-e','MKL_NUM_THREADS=2',
          '-v',f'{BASE}:/work:ro','-v',f'{BASE}:{BASE}:ro','-v',f'{STEP}:{STEP}:ro','-v',f'{PRIOR}:{PRIOR}:ro']
    for p in (OLD/'fit24.py',OLD/'course24.py',OLD/'design24.py',OLD/'settings24.py',OLD/'course',
              OLD/'runs'/f's{rep}-A'/'h06',*[OLD/'runs'/f's{i}-A'/'hour-checkpoints.json' for i in (1,2)],
              HERE/'recovery_settings.py',HERE/'train.py',HERE/'protocol.json',HERE/'mining'/f's{rep}'):
        args+=['-v',f'{p}:{p}:ro']
    out=HERE/'runs'/f's{rep}-{arm}';out.mkdir(parents=True,exist_ok=True)
    return name,args+['-v',f'{out}:{out}:rw','-w','/work','--entrypoint','python3',IMAGE,'-B','-u',str(HERE/'train.py'),str(rep),arm]

def worker(pair):
    rep,arm=pair
    # Warm the frozen teacher and assemble the shared course while the CPU verifies
    # chains. Recovery's first update still waits for a full verified shard.
    while not (HERE/'mining'/f's{rep}'/'source.json').is_file():time.sleep(4)
    name,cmd=command(rep,arm);out=HERE/'runs'/f's{rep}-{arm}'
    with (out/'launch.lock').open('a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX)
        attempts=0
        while not (out/'complete.json').is_file():
            attempts+=1
            alive=subprocess.run(['sudo','-n','docker','inspect','--format','{{.State.Running}}',name],capture_output=True,text=True)
            with (out/'training.log').open('ab') as log:
                call=['sudo','-n','docker','wait',name] if alive.stdout.strip()=='true' else cmd
                result=subprocess.run(call,stdout=log,stderr=log)
            if not (out/'complete.json').is_file():
                save(out/'retry.json',dict(status=result.returncode,attempt=attempts,at=time.time()))
                time.sleep(min(90,attempts*7))

def run():
    pairs=[(i,a) for i in (1,2) for a in ARMS]
    save(HERE/'submission.json',dict(submitted=time.time(),jobs=pairs,device_by_seed=[0,1],image=IMAGE,protocol=sha(HERE/'protocol.json')))
    with ThreadPoolExecutor(4) as pool:list(pool.map(worker,pairs))
    for rep in (1,2):
        a,b=[read(HERE/'runs'/f's{rep}-{arm}'/'complete.json') for arm in ARMS]
        assert a['common']==b['common'] and a['updates']==b['updates']==marks(rep)['24']-marks(rep)['6']
        assert a['stream']!=b['stream'] and a['replacements']==0 and b['replacements']==b['updates']
    freeze(HERE/'training-complete.json',{f's{rep}-{arm}':sha(HERE/'runs'/f's{rep}-{arm}'/'complete.json') for rep,arm in pairs})
if __name__=='__main__':run()
