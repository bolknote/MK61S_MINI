"""Direct FP32 comparison at attention tile boundaries and with memory stalls."""
import importlib.util
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory
import sys
from engine import HERE, ROOT, old


def compile_pair(source, work):
    rtl = ['attention.v','softmax.v','fp_divsqrt.v','fp32.v','fp_add.v','exp32.v']
    tool = ROOT/'deps/oss-cad-suite/bin/verilator'
    primitives = ROOT/'deps/HardFloat-1/source/HardFloat_primitives.v'
    work.mkdir(parents=True, exist_ok=True)
    oracle = work/'reference.sv'
    top = HERE/'boundary.sv'
    wrapper = top.read_text().split('module attention_boundary;')[0]
    with TemporaryDirectory(dir=ROOT) as temp:
        before = Path(temp)/'rtl'
        old.generate_into(before,'direct13')
        original = '\n'.join((before/name).read_text() for name in rtl)
        oracle.write_text((original+'\n'+wrapper.replace('module path_check','module ref_path_check')).replace('tang_', 'oracle_'))
    with (work/'build.log').open('w') as stream:
        subprocess.run([tool, '--binary', '--timing', '-Wno-fatal', '-Wno-USEBEFOREDECL',
                        '-DTANG_SIM', '--top-module', 'attention_boundary', '-j','2',
                        '--Mdir',work/'obj',top,oracle,primitives,*rtl],
                       cwd=source,stdout=stream,stderr=subprocess.STDOUT,check=True)
    return work/'obj/Vattention_boundary'


def test(variant):
    source = ROOT/variant
    work = ROOT.parent/HERE.name/'boundaries'/variant
    subprocess.run([compile_pair(source, work)], cwd=source, check=True)


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('Assertions are required')
    spec = importlib.util.spec_from_file_location('pair_tests', old.HERE/'regression.py')
    arithmetic = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(arithmetic)
    arithmetic.main(sys.argv[1], 11)
    test(sys.argv[1])
