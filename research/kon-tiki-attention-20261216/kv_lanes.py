"""Generate two independent attention instances and compare FP32 bit patterns."""
import argparse
import re
import shutil
import subprocess
from pathlib import Path
from build_host import HERE, sha


def reference(root, name):
    return (root/'aligned'/name).read_text().replace('tang_attention', 'original_attention').replace(
        'tang_softmax', 'original_softmax')


def verify(root, variant):
    base = root/'lanes'/variant
    for name in ('attention.v', 'softmax.v'):
        assert reference(root, name) == (base/('old_'+name)).read_text()
    assert sha(base/'kv_lanes.sv') == sha(HERE/'kv_lanes.sv')
    assert sha(base/'exp2.hex') == sha(root/variant/'exp2.hex') == sha(root/'aligned/exp2.hex')
    for f in ('fp_add.v', 'fp_divsqrt.v', 'exp32.v'):
        assert sha(root/'aligned'/f) == sha(root/variant/f)
    log = (base/'check.log').read_text()
    assert '%Error' not in log and 'Assertion failed' not in log
    stats = {k:int(v) for k,v in re.findall(r'(\w+)=(\d+)', next(
        line for line in log.splitlines() if line.startswith('PASS runs=')))}
    trials = [(p, m & 1) for p in range(17) for m in range(4)]
    trials += [(31,1),(510,1),(511,1),(512,0),(1022,1),(1023,0)]
    assert stats['runs'] == len(trials)
    assert stats['outputs'] == sum(64*(1+pair) for _,pair in trials)
    assert stats['probabilities'] == sum(2*(p+1+pair*(p+2)) for p,pair in trials)
    assert stats['subnormal'] > 0 and stats['zeros'] > 0
    return stats


def run(root, variant):
    base = root/'lanes'/variant
    base.mkdir(exist_ok=True, parents=True)
    for name in ('attention.v', 'softmax.v'):
        (base/('old_'+name)).write_text(reference(root, name))
    shutil.copyfile(HERE/'kv_lanes.sv', base/'kv_lanes.sv')
    shutil.copyfile(root/variant/'exp2.hex', base/'exp2.hex')
    units = ('attention', 'softmax', 'fp32', 'fp_add', 'fp_divsqrt', 'exp32')
    cmd = [root/'deps/oss-cad-suite/bin/verilator', '--binary', '--timing',
           '-DTANG_SIM', '-Wno-fatal', '-Wno-USEBEFOREDECL', '-j', '2',
           '--top-module', 'lane_check', 'kv_lanes.sv', 'old_attention.v', 'old_softmax.v',
           *[root/variant/(unit+'.v') for unit in units],
           root/'deps/HardFloat-1/source/HardFloat_primitives.v']
    with (base/'build.log').open('w') as stream:
        subprocess.run(cmd, cwd=base, stdout=stream, stderr=subprocess.STDOUT, check=True)
    with (base/'check.log').open('w') as stream:
        subprocess.run([base/'obj_dir/Vlane_check'], cwd=base, stdout=stream,
                       stderr=subprocess.STDOUT, check=True)
    print(verify(root, variant))


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('build', type=Path)
    parser.add_argument('variant')
    args = parser.parse_args()
    run(args.build.resolve(), args.variant)
