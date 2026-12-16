"""Re-route the synthesized II=27 image without changing the clock constraints."""
import argparse
from pathlib import Path
import shutil
import subprocess as sp
from build_host import HERE, sha

def route(root, seed, paired, timed, tuned, router2, early, scale, wire):
    tools=root/'deps/prev/oss-cad-suite/bin'
    early=early or scale or wire
    source=root/('early-27' if early else 'sta-27')
    if early:
        name,seed=('early-scale' if scale else 'early-retry'),3
        if wire:
            name='early-wire'
            if not (root/'early-retry'/'tang-routed.json').is_file():
                raise ValueError('Run --early first, the reference placement is required')
    elif router2:
        name='router2-27'
    elif tuned:
        name,seed=f'tuned-27-{tuned}',tuned
    elif seed:
        name=f'seed-27-{seed}'
    else:
        name='pair-27' if paired else 'timed-27' if timed else 'local-27'
    out=root/name
    out.mkdir(exist_ok=True,parents=True)
    if any((out/p).exists() for p in ['timing.json','tang.fs','tang-routed.json']):
        raise FileExistsError(f'previous result in {out}')
    for file in ('tang.json','tang.cst','clocks.py','pll_sites.py'):
        shutil.copyfile(source/file,out/file)
    command=[tools/'nextpnr-himbaechel','--json','tang.json','--write','tang-routed.json',
        '--device','GW2AR-LV18QN88C8/I7','--vopt','family=GW2A-18C','--vopt','cst=tang.cst',
        '--freq','108','--report','timing.json','--detailed-timing-report','--threads','2',
        '--placer-heap-cell-placement-timeout','24000' if early else '40000','--placer-heap-beta','0.90',
        '--placer-heap-timingweight','40' if tuned==9 else '32','--seed',str(seed or 9),
        '--pre-pack','clocks.py','--pre-place',HERE/'place_decode.py' if name=='local-27' else 'pll_sites.py']
    if paired:
        command+=['--pre-route',HERE/'swap_decode.py']
    if scale:
        command+=['--pre-route',HERE/'place_scale.py']
    if wire:
        command+=['--pre-route',HERE/'shorten.py']
    if router2:
        command+=['--router','router2']
    if timed or router2:
        command+=['--tmg-ripup']
    with (out/'route.log').open('w') as stream:
        sp.run(command,cwd=out,stdout=stream,stderr=sp.STDOUT,check=True)
    with (out/'pack.log').open('w') as stream:
        sp.run([tools/'tabbypy3',root/('early' if early else 'both27')/'pack_outregs.py','-d','GW2A-18C',
               '-o','tang.fs','tang-routed.json'],cwd=out,stdout=stream,stderr=sp.STDOUT,check=True)
    print(sha(out/'tang.fs'))

if __name__=="__main__":
    ap=argparse.ArgumentParser()
    ap.add_argument("build",type=Path)
    group=ap.add_mutually_exclusive_group()
    group.add_argument("--seed",type=int,choices=(3,23),help="alternate placement without extra constraints")
    group.add_argument("--timed",action="store_true",help="timing-driven rip-up in the router")
    group.add_argument("--router2",action="store_true",help="use router2 with timing-driven rip-up")
    group.add_argument("--early",action="store_true",help="try the early operand design with seed 3")
    group.add_argument("--scale",action="store_true",help="relocate the matrix scale control LUT, early design")
    group.add_argument("--wire",action="store_true",help="reuse the early placement with a shorter matrix control route")
    group.add_argument("--tuned",type=int,choices=(7,9),help="seed 7 or higher timing weight on seed 9")
    group.add_argument("--paired",action="store_true",help="exchange two equal DFFR/LUT pairs before routing")
    args=ap.parse_args()
    options=vars(args)
    route(options.pop('build').resolve(),**options)
