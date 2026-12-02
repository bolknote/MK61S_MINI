"""Run the 80-row experiment using the same board transport as the 2482 trial."""
import argparse
import importlib.util
import json
from pathlib import Path
import re

HERE = Path(__file__).resolve().parent
loader = importlib.util.spec_from_file_location('aw82device', HERE.parent/'preload2482/device.py')
d = importlib.util.module_from_spec(loader)
loader.loader.exec_module(d)
root = Path('.build/aw2483')
game = Path('.build/game-library/sd/Games/Another World')
files = {d.PROBE: root/'arm'/d.PROBE, d.RETAIL:game/'ANOTHER.APP',
         'AWPS82.BIN':game/'AWSTORM.BIN','AWPE82.BIN':game/'AWEXIT.BIN'}
spec = {'uid':d.hil.UID,'seconds':720,'series':d.ORDER,'clocks':[125000000,24000000],
        'config_name':d.CFG,'config':{v:d.digest(v.encode()) for v in 'AB'},
        'startup':'One retail smoke, then both diagnostics reserve the one rebase for frame 2483',
        'files':{n:{'sha256':d.hil.sha(p),'bytes':p.stat().st_size} for n,p in files.items()},
        'apps':{n:d.app_identity(files[n]) for n in (d.PROBE,d.RETAIL)},
        'scripts':{str(p):d.hil.sha(p) for p in (HERE/'build.py', HERE/'spare.h',Path(__file__),Path(d.__file__),Path(d.board.__file__),Path(d.hil.__file__))}}

def events(log):
    return [tuple(map(int,s.split()[2:])) for s in log.splitlines() if s.startswith('PRE F ')]

def measure(log,variant,spec):
    d.check_ack(log,spec['apps'][d.PROBE])
    lines=log.splitlines()
    for token in ('PRE FIRST 4FC268F0','PRE PATH '+str(int(variant=='B'))+' 0'):
        if token not in lines: raise ValueError(token)
    if not re.search(rf'(?m)^PRE BOOT {int(variant=="B")} 1 1 1 125000000 24000000 1 \d+$',log):
        raise ValueError('clock/pages/PIO')
    end=re.search(r'(?m)^PRE END 3 25 128000 (\d+) (\d+) 0 14824B77$',log)
    if not end or '4294967295' in end.groups(): raise ValueError('incomplete run')
    obs=events(log)
    def signature(seq): return [(n,s,k,v,h) for n,s,k,t,v,h in seq]
    layouts=[i for i in (0,1) if signature(obs)==signature(events((root/f'host-{variant}-{i}.txt').read_text()))]
    if not layouts: raise ValueError('transactions differ from both validated layouts')
    row={'variant':variant,'layout':'/'.join(map(str,layouts)),'pcm_underruns':int(end[2])-int(end[1])}
    for prev,cur in zip(obs,obs[1:]):
        if cur[0]==prev[0]+1:
            delta=(cur[3]-prev[3])%2**32
            if not 0<delta<1000000: raise ValueError('invalid CS stamp')
            row[f'to_{cur[0]}_us']=delta
    return row

d.measure=measure
cli=argparse.ArgumentParser()
cli.add_argument('action',choices=['verify','run'])
cli.add_argument('--build')
cli.add_argument('--crc')
cli.add_argument('--sha')
args=cli.parse_args()
blob=(json.dumps(spec,indent=2)+'\n').encode()
for v in 'AB':
    for i in (0,1):
        m=spec['apps'][d.PROBE]
        measure((root/f'host-{v}-{i}.txt').read_text()+f"\nAPP_RESULT=0 CRC={m['crc']} MEMORY={m['memory']}\nAPP_FLOW_RESULT=0\n",v,spec)
assert 41353 <= spec['apps'][d.PROBE]['memory'] <= spec['apps'][d.RETAIL]['memory'] == 41356
if args.action=='verify':
    (root/'manifest.json').write_bytes(blob)
    print(d.digest(blob),spec['files'][d.PROBE])
else:
    assert args.sha==d.digest(blob) and (root/'manifest.json').read_bytes()==blob
    assert all(re.fullmatch('[0-9A-F]{8}',v or '') for v in (args.build,args.crc))
    d.run(files,spec,root/('board-'+args.build),args.build,args.crc)
