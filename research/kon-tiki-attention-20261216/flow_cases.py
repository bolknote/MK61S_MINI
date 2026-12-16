"""Differential test for the full model's scratch RAM at instruction boundaries."""
from pathlib import Path
import argparse
import re
import shutil
import subprocess
from build_host import HERE, one, sha

UNIT_NAMES = ('model', 'attention', 'softmax', 'silu', 'matrix_scale', 'fp32',
              'fp_add', 'fp_divsqrt', 'exp32', 'dot_cdc', 'one_trit_dot32',
              'sdram_cdc', 'trit_block_reader', 'sdram')


def bench():
    src = (HERE.parents[1]/'tests/tang_trit32/prefill_bench.sv').read_text()
    top = src[:src.index('    task automatic batch(')]
    top = one(top, 'wire [4:0] read_extra;', 'wire [7:0] read_extra;')
    top = top[:top.index('    wire dram_complete =')] + (HERE/'dram_bus.svh').read_text() + top[top.index('    tang_sdram_cdc memory'):]
    top = one(top, '.sdram_next_read()', '.sdram_next_read(dram_next)')
    top = one(top, '.sdram_data_out(mem[word_address])', '.sdram_data_out(dram_output)')
    return top + (HERE/'flow_cases.svh').read_text()


def execute(root,variant):
    d = root/'flow-cases'/variant
    d.mkdir(exist_ok=True,parents=True)
    (d/'check.sv').write_text(bench())
    rtl = root/variant
    for name in ('exp2.hex','schedule.hex'):
        shutil.copyfile(rtl/name,d/name)
    cmd = [root/'deps/oss-cad-suite/bin/verilator', '--binary', '--timing',
           '-DTANG_SIM', '-Wno-fatal', '-Wno-USEBEFOREDECL', '-j', '2',
           '--top-module', 'model_check', '-GLANES=4', '-GCOMPACT=1', 'check.sv',
           *[rtl/(u+'.v') for u in UNIT_NAMES],root/'deps/HardFloat-1/source/HardFloat_primitives.v']
    if variant != 'kv-ahead':
        cmd.insert(1, '-DFLOW_CHECK_ROPE')
    with (d/'build.log').open('w') as stream:
        subprocess.run(cmd,cwd=d,stdout=stream,stderr=subprocess.STDOUT,check=True)
    with (d/'check.log').open('w') as stream:
        subprocess.run([d/'obj_dir/Vmodel_check'],cwd=d,stdout=stream,stderr=subprocess.STDOUT,check=True)


def verify(root,variant):
    old = root/'flow-cases/kv-ahead'
    new = root/'flow-cases'/variant
    for d in (old,new):
        assert (d/'check.sv').read_text() == bench()
        log = (d/'check.log').read_text()
        assert 'PASS calls=84' in log and '%Error' not in log
        assert ('PASS rejected=6' in log) == (d == new)
        assert len(re.findall(r'^case=',log,re.M)) == 84
        assert len((d/'scratch.txt').read_text().splitlines()) == 84*4097
    a = old/'scratch.txt'
    b = new/'scratch.txt'
    if a.read_bytes()!=b.read_bytes():
        for i,(x,y) in enumerate(zip(a.read_text().splitlines(), b.read_text().splitlines(),strict=True)):
            if x!=y:
                c,w=divmod(i,4097)
                raise ValueError(f'case {c}, offset {w-1}: {x} != {y}')
    return dict(cases=84,rejected_rotary_descriptors=6,scratch_words=84*4096,
                scratch_sha256=sha(a),bench_sha256=sha(new/'check.sv'))


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    parser.add_argument('variant')
    args=parser.parse_args()
    root=args.build.resolve()
    for name in ('kv-ahead',args.variant):
        execute(root,name)
    print(verify(root,args.variant))
