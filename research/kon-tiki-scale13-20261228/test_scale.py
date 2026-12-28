"""Reuse the binary32 oracle, with independent per-group scales and saturated input."""
from pathlib import Path
import shutil
import subprocess as sp
import sys
from tempfile import TemporaryDirectory

from scale13 import HERE, ROOT, one
from tags import generate_into

OLD = HERE.parent/'kon-tiki-attention-20261216'
sys.path.insert(0, str(OLD))
import scale_test


def check():
    # When the next group's inputs arrive, the last three lanes of the
    # current group still need its scale. Use synchronous RAM as in model.v.
    tb = (OLD/'scale_test.sv').read_text()
    tb = one(tb, '.complete(), .result()', '.complete(), .div_slot(), .result()')
    tb = one(tb, 'if (!f ||', 'if (f == 0 ||')
    tb = one(tb, 'reg [31:0] acts[0:3], prior[0:3];', '''reg [31:0] acts[0:15][0:3], prior[0:3];
    reg [3:0] scale_group;
    wire capture_group;
    integer elapsed=0, fastest=1000000, launched=-1, consecutive=0;''')
    tb = one(tb, '.release_group(release_group),',
             '.capture_group(capture_group), .stream_row(1\'b0), .forward_row(), .release_group(release_group),')
    tb = one(tb, '        scale_in <= acts[read_act];', '''        elapsed <= elapsed+1;
        if (capture_group) scale_group <= group_index[3:0];
        scale_in <= acts[scale_group][read_act];
        if (start) begin
            launched <= elapsed;
            if (group_index != 0 && elapsed-launched < fastest) fastest <= elapsed-launched;
            if (elapsed-launched == 13 && group_index != 0 && first_lane == 0 && last_lane == 3)
                consecutive <= consecutive+1;
        end
        if (release_group && elapsed-launched != 12) $fatal(1,"wrong scale release");''')
    tb = one(tb, 'acts[0],acts[1],acts[2],acts[3]', 'acts[g][0],acts[g][1],acts[g][2],acts[g][3]')
    tb = one(tb, '        $finish;', '''        if (fastest != 13 || consecutive == 0) $fatal(1,"missing back-to-back groups");
        $display("minimum interval=%0d full-width pairs=%0d",fastest,consecutive);
        $finish;''')
    with TemporaryDirectory() as tmp:
        folder = Path(tmp)
        rtl = folder/'rtl'
        generate_into(rtl)
        (folder/'scale.sv').write_text(tb)
        scale_test.generate(folder/'vectors.txt')
        shutil.copyfile(rtl/'exp2.hex',folder/'exp2.hex')
        sources = [rtl/(name+'.v') for name in ('matrix_scale','fp32','fp_divsqrt','fp_add','exp32')]
        cmd = [ROOT/'deps/oss-cad-suite/bin/verilator', '--binary', '--timing', '-Wno-fatal',
               '-DTANG_SIM', '-j', '2', '--top-module', 'scale_test', 'scale.sv', *sources,
               ROOT/'deps/HardFloat-1/source/HardFloat_primitives.v']
        sp.run(cmd, cwd=folder, stdout=sp.DEVNULL, check=True)
        sp.run([folder/'obj_dir/Vscale_test'], cwd=folder, check=True)


if __name__ == '__main__':
    check()
