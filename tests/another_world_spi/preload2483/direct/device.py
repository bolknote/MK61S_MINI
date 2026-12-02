"""Measure the ten-band move on a granted PicoCalc."""
from pathlib import Path
import argparse
import importlib.util
import json
import re

here=Path(__file__).resolve().parent
loader=importlib.util.spec_from_file_location('aw82device',here.parents[1]/'preload2482/device.py')
d=importlib.util.module_from_spec(loader)
loader.loader.exec_module(d)
root=Path('.build/aw2483-direct')
game=Path('.build/game-library/sd/Games/Another World')
files={d.PROBE:root/'arm'/d.PROBE,d.RETAIL:game/'ANOTHER.APP','AWPS82.BIN':game/'AWSTORM.BIN','AWPE82.BIN':game/'AWEXIT.BIN'}
spec={'uid':d.hil.UID,'seconds':720,'series':d.ORDER,'clocks':[125000000,24000000],
      'experiment':'Both prepare before 2482; A repacks, B references the original raw PSRAM strips.',
      'config_name':d.CFG,'config':{v:d.digest(v.encode()) for v in 'AB'},
      'files':{n:{'sha256':d.hil.sha(p),'bytes':p.stat().st_size} for n,p in files.items()},
      'apps':{n:d.app_identity(files[n]) for n in (d.PROBE,d.RETAIL)},
      'scripts':{str(p):d.hil.sha(p) for p in (here/'build.py',Path(__file__),Path(d.__file__),Path(d.board.__file__),Path(d.hil.__file__))}}

def events(log):
    return [tuple(map(int,s.split()[2:])) for s in log.splitlines() if s.startswith('PRE F ')]

def signature(rows):
    return [(n,s,k,v,h) for n,s,k,t,v,h in rows]

def measure(log,variant,spec):
    d.check_ack(log,spec['apps'][d.PROBE])
    assert 'PRE FIRST 4FC268F0' in log.splitlines() and 'PRE PATH 1 0' in log.splitlines()
    assert re.search(rf'(?m)^PRE BOOT {int(variant=="B")} 1 1 1 125000000 24000000 1 \d+$',log)
    end=re.search(r'(?m)^PRE END 3 25 128000 (\d+) (\d+) 0 14824B77$',log)
    assert end and '4294967295' not in end.groups()
    snap=re.search(r'(?m)^SNAP (\d+) (\d+) (\d+) (\d+)$',log)
    assert snap and int(snap[1])==2482
    raw=re.search(r'(?m)^RAW (\d+) (\d+)$',log)
    assert raw and (int(raw[1])>0)==(variant=='B')
    obs=events(log)
    layouts=[i for i in (0,1) if signature(obs)==signature(events((root/f'host-{variant}-{i}.txt').read_text()))]
    assert len(layouts)==1
    row=dict(variant=variant,direct_reads=int(raw[1]),direct_us=int(raw[2]),layout=layouts[0],pcm_underruns=int(end[2])-int(end[1]),snapshot_us=int(snap[2]),read_us=int(snap[3]),pack_write_us=int(snap[4]))
    for prev,cur in zip(obs,obs[1:]):
        if cur[0]==prev[0]+1:
            delta=(cur[3]-prev[3])%2**32
            assert 0<delta<1000000
            row[f'to_{cur[0]}_us']=delta
    return row

d.measure=measure
cli=argparse.ArgumentParser()
cli.add_argument('action',choices=['verify','run'])
for arg in ('build','crc','sha'): cli.add_argument('--'+arg)
args=cli.parse_args()
blob=(json.dumps(spec,indent=2)+'\n').encode()
for v in 'AB':
    for i in (0,1):
        m=spec['apps'][d.PROBE]
        measure((root/f'host-{v}-{i}.txt').read_text()+f"\nAPP_RESULT=0 CRC={m['crc']} MEMORY={m['memory']}\nAPP_FLOW_RESULT=0\n",v,spec)
assert 41353<=spec['apps'][d.PROBE]['memory']<=41356
if args.action=='verify':
    (root/'manifest.json').write_bytes(blob)
    print(d.digest(blob),spec['files'][d.PROBE])
else:
    assert args.sha==d.digest(blob) and (root/'manifest.json').read_bytes()==blob
    assert all(re.fullmatch('[0-9A-F]{8}',v or '') for v in (args.build,args.crc))
    d.run(files,spec,root/('board-'+args.build),args.build,args.crc)
