"""Capture exception status in parallel with the final write into the sum RAM."""
from pathlib import Path
import argparse
import shutil
from build_host import one


def prepare(src,dst):
    dst.mkdir(exist_ok=True)
    for glob in ('*.v','build.py','tang.cst','schedule.hex','exp2.hex','pack_outregs.py'):
        for path in src.glob(glob):
            shutil.copyfile(path,dst/path.name)
    p=dst/'model.v'
    s=one(p.read_text(),'    assign matrix_nonfinite = &matrix_value[30:23];','''    // Do not feed the entire write and address controller from the
    // BRAM output via the exponent reduction. Read the one-bit flag
    // on the same edge as its sum. Every result lane is freshly written.
    reg [PREFILL_LANES-1:0] sum_exception;
    reg result_exception;
    always @(posedge clk) begin
        if (scale_accumulated)
            sum_exception[scale_accumulated_lane] <= &add_value[30:23];
        result_exception <= sum_exception[scale_result_lane];
    end
    assign matrix_nonfinite = result_exception;''')
    p.write_text(s)


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    root=parser.parse_args().build.resolve()
    prepare(root/'flags',root/'retire')
