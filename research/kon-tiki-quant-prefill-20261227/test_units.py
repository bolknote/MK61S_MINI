"""Byte-exact quantizer, FP32 and SiLU regression against the 5.38740 s engine."""
import argparse
from pathlib import Path
import struct
import subprocess as sp
from tempfile import TemporaryDirectory

from generate import HERE, ROOT, engine, one


def check_intervals():
    # A true quotient is inside [lo, hi). Both endpoints are exactly
    # representable. IEEE rounding is monotone, so encoding both endpoints
    # also covers every possible tail, including a carry on the last bit.
    # Smaller exponents cannot approach 0.5 even after rounding.
    cases = 0
    for exponent in range(-2, 7):
        half = 1 << (9-exponent)
        for prefix in range(1024, 2048):
            if prefix & 7 == 7:
                continue
            lo = (prefix + half) // (2*half)
            hi = (prefix + 1 + half) // (2*half)
            if lo != hi:
                raise ArithmeticError((exponent, prefix, lo, hi))
            cases += 1
    print('PASS quantization intervals', cases, flush=True)


def test(variant):
    check_intervals()
    rtl = ROOT/variant
    work = ROOT.parent/HERE.name/'units'/variant
    work.mkdir(parents=True, exist_ok=True)
    table = (rtl/'exp2.hex').read_bytes()
    if len(table.splitlines()) != 64:
        raise ValueError('incomplete EXP table')
    (work/'exp2.hex').write_bytes(table)
    tools = ROOT/'deps/oss-cad-suite/bin'
    hf = ROOT/'deps/HardFloat-1/source/HardFloat_primitives.v'
    names = ('fp32.v', 'fp_add.v', 'exp32.v', 'fp_divsqrt.v', 'silu.v')
    tb = HERE/'units.sv'
    oracle = work/'reference.sv'
    with TemporaryDirectory(dir=ROOT) as folder:
        old = Path(folder)/'control'
        engine.generate_into(old)
        src = '\n'.join((old/name).read_text() for name in names)
    wrapper = tb.read_text().split('module arithmetic_check;')[0]
    wrapper = one(wrapper, 'module arithmetic_path', 'module ref_arithmetic_path')
    wrapper = one(wrapper, "launch ? 3'd7 : 3'd3", "3'd3")
    oracle.write_text((src+'\n'+wrapper).replace('tang_', 'oracle_'))
    files = [oracle, *(rtl/name for name in names), hf]
    def run(*args, **kw):
        sp.run(args, cwd=work, check=True, **kw)
    testbench = work/'arithmetic.sv'
    oldbench = engine.old.OLD/'arithmetic.sv'
    testbench.write_text(one(oldbench.read_text(), 'root,a,b,done,raw);', "root,a,b,done,raw,1'b0);"))
    for ii in (11,23):
        run(tools/'iverilog', '-g2012', '-s', 'arithmetic', '-DTANG_SIM', f'-DTEST_INTERVAL={ii}',
            '-o', 'check_fp', testbench, *files)
        run(tools/'vvp', work/'check_fp')
    scale, = struct.unpack('<f',struct.pack('<I',0x3f9e0652))
    def bits(x):
        return struct.unpack('<I',struct.pack('<f',x))[0]
    (work/'half.hex').write_text(''.join(f'{bits(scale*(i+0.5)):08x}\n' for i in range(128)))
    with (work/'build.log').open('w') as log:
        run(tools/'verilator','--binary','--timing','-DTANG_SIM','-Wno-fatal','-Wno-USEBEFOREDECL',
            '--top-module','arithmetic_check','-j','2','--Mdir','obj',tb,*files,
            stdout=log,stderr=sp.STDOUT)
    run(work/'obj/Varithmetic_check')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('variant')
    test(parser.parse_args().variant)
