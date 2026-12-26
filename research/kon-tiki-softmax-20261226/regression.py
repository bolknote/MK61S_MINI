"""Recheck both EXP schedules, the divider and complete softmax against separate RTL."""
from pathlib import Path
import subprocess

from prepare import OLD, ROOT, ROW, VARIANT, HERE
from build_host import one


def main():
    work = ROOT.parent / HERE.name / 'regression'
    work.mkdir(parents=True, exist_ok=True)
    tools = ROOT / 'deps/oss-cad-suite/bin'
    primitives = ROOT / 'deps/HardFloat-1/source/HardFloat_primitives.v'
    source = ROOT / ROW
    oracle = work / 'original.sv'
    original = '\n'.join((ROOT/VARIANT/name).read_text() for name in
                         ('exp32.v', 'fp_divsqrt.v', 'fp_add.v', 'fp32.v'))
    oracle.write_text(original.replace('tang_', 'oracle_'))
    rtl = ['fp32.v', 'fp_add.v', 'fp_divsqrt.v', 'exp32.v', primitives]
    for interval in (20, 27):
        test = work / f'exp-{interval}'
        subprocess.run([tools/'iverilog', '-g2012', '-s', 'arithmetic', '-DTANG_SIM',
                        f'-DTEST_INTERVAL={interval}', '-o', test, OLD/'arithmetic.sv',
                        oracle, *rtl], cwd=source, check=True)
        subprocess.run([tools/'vvp', test], cwd=source, check=True)

    # This bench owns the multiplier. Integration tests supply the actual
    # value-phase issue slots, including the case with a single position.
    prefix = ROOT / 'early'
    bench = work / 'soft.sv'
    bench.write_text(one((prefix/'bench.sv').read_text(), 'tang_softmax dut (',
                         "tang_softmax dut (.next_division(1'b1), .values_ready(),"))
    top = 'tang_softmax_self_test'
    with (work/'soft-build.log').open('w') as log:
        subprocess.run([tools/'verilator', '--binary', '--timing', '-Wno-fatal',
                        '-Wno-USEBEFOREDECL', '-DTANG_SIM', '-j', '3', '--Mdir', work/'obj',
                        '--top-module', top, bench, prefix/'golden.sv', 'softmax.v', *rtl],
                       cwd=source, stdout=log, stderr=subprocess.STDOUT, check=True)
    subprocess.run([work/'obj'/('V'+top)], cwd=source, check=True)


if __name__ == '__main__':
    main()
