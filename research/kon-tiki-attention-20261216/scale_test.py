"""Test overlapped FP32 scaling, including isolated lanes and memory stalls."""
import argparse
from pathlib import Path
import random
import shutil
import struct
import subprocess
from build_host import HERE


def f32(value):
    return struct.unpack('<f', struct.pack('<f', value))[0]


def hex32(value):
    return f"{struct.unpack('<I', struct.pack('<f', value))[0]:08x}"


def generate(path):
    rng = random.Random(20261216)
    rows = []
    for first in range(4):
        for last in range(first, 4):
            for n in (1, 2, 4, 12, 16):
                for case in range(12):
                    lines = [f'{first} {last} {n}']
                    prior = [0.] * 4
                    for g in range(n):
                        gap = 0 if case < 5 else rng.randrange(36)
                        dots = [rng.randrange(-32768,32769) for _ in range(4)]
                        if case == 0:
                            dots = [0, -32, 32, -32768]
                        elif case == 1:
                            dots = [rng.randrange(-32,33) for _ in range(4)]
                        packed = sum((x & 0x1ffff) << (17*j) for j,x in enumerate(dots))
                        weight = struct.unpack('<e',struct.pack('<H',rng.randrange(1,0x5100)))[0]
                        acts = [f32(rng.uniform(0.5,1.0)*2**rng.randrange(-24,10)) for _ in range(4)]
                        if case == 2:
                            acts = [0., 2.**-149, 2.**-126, f32(3.**-10)]
                        for lane in range(4):
                            term = f32(f32(dots[lane]*weight)*acts[lane])
                            prior[lane] = f32(prior[lane]+term)
                        values = ' '.join(map(hex32,[weight,*acts,*prior]))
                        lines.append(f'{gap} {packed:017x} {values}')
                    rows.append('\n'.join(lines))
    path.write_text(str(len(rows))+'\n'+'\n'.join(rows)+'\n')


def run(root):
    where = root/'scale-check'
    where.mkdir(exist_ok=True)
    rtl = root/'fused'
    generate(where/'vectors.txt')
    shutil.copyfile(rtl/'exp2.hex',where/'exp2.hex')
    sources = [rtl/(name+'.v') for name in ('matrix_scale','fp32','fp_divsqrt','fp_add','exp32')]
    args=[root/'deps/oss-cad-suite/bin/verilator','--binary','--timing','-Wno-fatal',
          '-DTANG_SIM','-j','2','--top-module','scale_test',HERE/'scale_test.sv',*sources,
          root/'deps/HardFloat-1/source/HardFloat_primitives.v']
    with (where/'build.log').open('w') as stream:
        subprocess.run(args,cwd=where,stdout=stream,stderr=subprocess.STDOUT,check=True)
    with (where/'results.log').open('w') as stream:
        subprocess.run([where/'obj_dir/Vscale_test'],cwd=where,stdout=stream,stderr=subprocess.STDOUT,check=True)
    print((where/'results.log').read_text().splitlines()[0])


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    run(parser.parse_args().build.resolve())
