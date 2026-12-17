"""Verify that the public CRC address order survives the KV transpose."""
from pathlib import Path
import argparse
import json
import re
import shutil
import subprocess
from build_host import HERE,sha


def bench(name,dsp_mhz):
    s=(HERE/name).read_text()
    if dsp_mhz==216:
        return s
    if dsp_mhz!=240:
        raise ValueError(dsp_mhz)
    from clock240 import bench_clocks,memory_clock
    return memory_clock(s) if name=='dram_bus.svh' else bench_clocks(s,readback=True)


def verify(root,v,i,*,dsp_mhz=216):
    base=root/('readback' if dsp_mhz==216 else 'readback-240')/v
    for name in ('sdram_cdc.v','sdram.v','dot_cdc.v'):
        assert sha(base/name)==sha(root/v/name)
    for name in ('dram_bus.svh','kv_readback.sv'):
        assert (base/name).read_bytes()==bench(name,dsp_mhz).encode()
    case=base/f'case{i}'
    oracle=root/'oracle'/f'case{i}'
    assert sha(case/'kv.hex')==sha(oracle/'kv.hex')
    expected=json.loads((oracle/'oracle.json').read_bytes())['kv_crc32']
    log=(case/'check.log').read_text()
    done=re.search(r'^PASS host reads and all vector widths, writes=(\d+) max_gap=(\d+)$',log,re.M)
    assert done and '%Error' not in log and 'Assertion failed' not in log
    assert int(done[1])==10*(1024*128+2) and 0<int(done[2])<=(692 if dsp_mhz==216 else 764)
    crcs=re.findall(r'^CRC (\d+) (\d+) ([0-9a-f]{8})$',log,re.M)
    assert crcs==[(str(layer),pos,expected[pos][layer]) for layer in range(10)
                  for pos in ('512','524')]
    return {'crc32':expected,'log':done[0]}


def run(root,v,*,dsp_mhz=216):
    base=root/('readback' if dsp_mhz==216 else 'readback-240')/v
    base.mkdir(exist_ok=True,parents=True)
    for name in ('sdram_cdc.v','sdram.v','dot_cdc.v'):
        shutil.copyfile(root/v/name,base/name)
    for name in ('dram_bus.svh','kv_readback.sv'):
        (base/name).write_text(bench(name,dsp_mhz))
    cmd=[root/'deps/oss-cad-suite/bin/verilator','--binary','--timing','-DTANG_SIM',
         '-Wno-fatal','-j','2','--top-module','kv_readback','kv_readback.sv',
         'sdram_cdc.v','sdram.v','dot_cdc.v']
    with (base/'build.log').open('w') as stream:
        subprocess.run(cmd,cwd=base,stdout=stream,stderr=subprocess.STDOUT,check=True)
    for i in (0,1):
        case=base/f'case{i}'
        case.mkdir(exist_ok=True)
        shutil.copyfile(root/'oracle'/case.name/'kv.hex',case/'kv.hex')
        with (case/'check.log').open('w') as stream:
            subprocess.run([base/'obj_dir/Vkv_readback'],cwd=case,check=True,
                           stdout=stream,stderr=subprocess.STDOUT)
        print(case.name,verify(root,v,i,dsp_mhz=dsp_mhz)['log'],flush=True)


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    parser.add_argument('variant')
    parser.add_argument('--dsp-mhz',type=int,choices=(216,240),default=216)
    args=parser.parse_args()
    run(args.build.resolve(),args.variant,dsp_mhz=args.dsp_mhz)
