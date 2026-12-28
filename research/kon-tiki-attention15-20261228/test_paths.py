"""Compare the FPGA paths directly to the measured KV32 core, without a board."""
import argparse
from pathlib import Path
import subprocess as sp
from tempfile import TemporaryDirectory
from unittest.mock import patch

from overlap import HERE, ROOT, VARIANT, base, one
import test_units

OLD = HERE.parent/'kon-tiki-attention11-20261227'
WORK = ROOT.parent/HERE.name


def units():
    # The archived wrapper uses .* for the shared FP32 ports.
    with TemporaryDirectory(dir=ROOT) as temp:
        dest = Path(temp)/HERE.name
        dest.mkdir()
        t = (test_units.HERE/'units.sv').read_text()
        (dest/'units.sv').write_text(one(t,'    reg scalar_pending;', '    wire div_slot;\n    reg scalar_pending;'))
        with patch.object(test_units, 'HERE', dest):
            test_units.test(VARIANT)


def build(tb, module):
    rtl = ['attention.v','softmax.v','fp_divsqrt.v','fp32.v','fp_add.v','exp32.v']
    tool = ROOT/'deps/oss-cad-suite/bin/verilator'
    primitives = ROOT/'deps/HardFloat-1/source/HardFloat_primitives.v'
    source = ROOT/VARIANT
    w = WORK/module
    w.mkdir(parents=True, exist_ok=True)
    top = w/'test.sv'
    oracle = w/'reference.sv'
    wrapper = ''
    text = tb.read_text()
    if module == 'attention_boundary':
        wrapper = text.split('module attention_boundary;')[0].replace('module path_check','module ref_path_check')
        text = one(text, '    tang_attention dut (.*);', '    wire div_slot;\n    tang_attention dut (.*);')
        # Preserve the extremes, then repeat with logits that leave most
        # probabilities nonzero. The fast-zero path skips digit recurrence.
        text = one(text, '            endcase', '''            endcase
            if ($test$plusargs("bounded"))
                sample = {v[31],8'd120+{5'b0,v[30:28]},v[22:0]};''')
        text = one(text, '            $display("SWEEP', '''            if ($test$plusargs("bounded") && clocks >= old_clocks)
                $fatal(1,"no gain with bounded input");
            $display("SWEEP''')
    top.write_text(text)
    with TemporaryDirectory(dir=w) as temp:
        before = Path(temp)/'rtl'
        base(before)
        original = '\n'.join((before/name).read_text() for name in rtl)
        oracle.write_text((original+'\n'+wrapper).replace('tang_', 'oracle_'))
    with (w/'build.log').open('w') as stream:
        sp.run([tool, '--binary','--timing','-Wno-fatal','-Wno-USEBEFOREDECL','-DTANG_SIM',
                '--top-module',module,'-j','2','--Mdir',w/'obj',top,oracle,primitives,*rtl],
               cwd=source,stdout=stream,stderr=sp.STDOUT,check=True)
    return w/'obj'/('V'+module)


def boundary():
    exe = build(OLD/'boundary.sv','attention_boundary')
    for args in ([], ['+sweep'], ['+sweep','+bounded']):
        sp.run([exe,*args], cwd=ROOT/VARIANT, check=True)


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('test', choices=['units','boundary','divider'])
    opt = ap.parse_args()
    if opt.test == 'units':
        units()
    elif opt.test == 'boundary':
        boundary()
    else:
        sp.run([build(HERE/'divider.sv','overlap_check')], cwd=ROOT/VARIANT, check=True)
