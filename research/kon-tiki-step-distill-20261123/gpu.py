"""Run in the existing offline PyTorch image; constrain memory and leave the Qwen service intact."""
import os,subprocess,sys,time
from common import *
IMAGE='sha256:a3bc7f09c1e2e72e068021feb75118c92e98c538706caa0c5d1acc0bb9252623'
def command(card,arm,rep,micro=2):
    return ['sudo','-n','docker','run','--rm','--init','--network=none','--gpus',f'device={card}',
        '--name',f'kt-step23-{arm}-{rep}-g{card}','--user',f'{os.getuid()}:{os.getgid()}',
        '-e','HF_HOME=/tmp/hf','-e','HF_HUB_OFFLINE=1','-e','TRANSFORMERS_OFFLINE=1','-e','PYTHONDONTWRITEBYTECODE=1',
        '-e','OMP_NUM_THREADS=2','-e','MKL_NUM_THREADS=2','-v',f'{BASE}:/work:ro',
        '-v',f'{BASE}:{BASE}:ro','-v',f'{PRIOR}:{PRIOR}:ro','-v',f'{WORK}:{WORK}:rw',
        '-w','/work','--entrypoint','python3',IMAGE,'-u',str(WORK/'fit.py'),arm,str(rep),'--micro',str(micro)]
def invoke(card,arm,rep):
    p=WORK/'jobs';p.mkdir(exist_ok=True);log=p/f'{arm}-s{rep}-g{card}.log'
    with log.open('ab',buffering=0) as stream:
        cp=subprocess.run(command(card,arm,rep),stdout=stream,stderr=subprocess.STDOUT)
    if cp.returncode:raise RuntimeError(f'{arm} replica {rep} GPU {card}: '+log.read_text(errors='replace')[-1600:])
    if arm=='smoke':print(log.read_text()[-600:],flush=True)
if __name__=='__main__':invoke(int(sys.argv[1]),sys.argv[2],int(sys.argv[3]))
