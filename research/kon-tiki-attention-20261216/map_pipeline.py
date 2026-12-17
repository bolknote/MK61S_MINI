"""Fit the experimental four-lane TNG6 netlist without changing its RTL or PLLs."""
from pathlib import Path
import argparse
import shutil
import subprocess
import sys
from build_host import one, sha


def build(root, variant, seed, cuts=12, *, dsp_mhz=216):
    source = root/variant
    label = f'map-{variant}' if cuts==12 else f'map-{variant}-c{cuts}'
    work = root/label
    work.mkdir(exist_ok=True)
    for glob in ('*.v','tang.cst','schedule.hex','pack_outregs.py'):
        for path in source.glob(glob):
            shutil.copyfile(path,work/path.name)
    # Keep ABC9 and use more cuts per node and more area-recovery passes.
    # The script still ends in combinational equivalence checking.
    abc = '&scorr; &sweep; &dc2; &dch -f -r; &ps; &if -W 500 -C 12 -F 3 -A 4 -v; &mfs; &ps -l; &verify -y'
    if cuts==16:
        abc=one(abc,'-C 12 -F 3 -A 4','-C 16 -F 4 -A 6')
    script = (source/'build.py').read_text()
    script = one(script,"f'{synthesis} -run map_gates:')",'''f'{synthesis} -run map_gates:map_luts; '
                     'sort; read_verilog -icells -lib -specify -DTIMING=1 +/abc9_model.v; '
                     'abc9 -maxlut 4 -W 500 -script map.abc; clean; '
                     f'{synthesis} -run map_cells:')''')
    script = one(script,'"--placer-heap-cell-placement-timeout", "40000"',
                 '"--placer-heap-cell-placement-timeout", "24000"')
    (work/'build.py').write_text(script)
    out = root/f'route-{label}-{seed}'
    out.mkdir()
    (out/'map.abc').write_text(abc.replace('; ','\n')+'\n')
    tools = root/'deps/prev/oss-cad-suite/bin'
    args = [sys.executable,'-B',work/'build.py','--tools',tools,'--hardfloat',
            root/'deps/HardFloat-1','--output',out,'--clock','108','--dsp-clock',str(dsp_mhz),
            '--sdram-from-dsp','--dsp-sdram-divider','4','--prefill-lanes','4',
            '--compact-trit-ffn','--seed',str(seed)]
    subprocess.run(args,check=True)
    for path in (out/'rtl').glob('*.v'):
        assert sha(path)==sha(source/path.name)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    parser.add_argument('variant')
    parser.add_argument('--seed',type=int,default=3)
    parser.add_argument('--cuts',type=int,choices=(12,16),default=12)
    args = parser.parse_args()
    build(args.build.resolve(),args.variant,args.seed,args.cuts)
