"""Use synchronous BRAM and producer hold times to reduce register pressure."""
import argparse
from pathlib import Path
import shutil
from build_host import one


def memory(src,dst):
    dst.mkdir(exist_ok=True)
    for glob in ('*.v','build.py','tang.cst','schedule.hex','exp2.hex','pack_outregs.py'):
        for path in src.glob(glob):
            shutil.copyfile(path,dst/path.name)
    p=dst/'model.v'
    s=one(p.read_text(),'    reg [20:0] embedding_offsets','    (* ram_style="block" *) reg [20:0] embedding_offsets')
    # All groups, including the final one, have already written this RAM.
    # Select the result address one clock before MATRIX_ADVANCE.
    decl='    reg [LANE_BITS-1:0] scale_result_lane;'
    s=one(s,decl+'\n','')
    s=one(s,'    generate if (SYNC_SCALES)',decl+'''
    wire use_result = scale_done || state[MATRIX_NEXT_LANE];
    generate if (SYNC_SCALES)''')
    s=one(s,'read_sum <= matrix_accumulator[scale_previous_lane];',
          'read_sum <= matrix_accumulator[use_result ? scale_result_lane : scale_previous_lane];')
    s=one(s,'    wire [PREFILL_LANES*17-1:0] packed_integer_sums;', '''    // This profile requires the synchronous packed four-lane memory.
    assign matrix_value = matrix_previous_sum;
    assign matrix_nonfinite = &matrix_value[30:23];
    wire [31:0] duplicate_value;
    wire duplicate_nonfinite;
`ifdef TANG_SIM
    always @(posedge clk) if (resetn && state[MATRIX_ADVANCE]) begin
        if (matrix_value !== duplicate_value || matrix_nonfinite !== duplicate_nonfinite)
            $fatal(1,"matrix result BRAM mismatch");
    end
`endif
    wire [PREFILL_LANES*17-1:0] packed_integer_sums;''')
    s=one(s,'.result(matrix_value), .nonfinite(matrix_nonfinite)',
          '.result(duplicate_value), .nonfinite(duplicate_nonfinite)')
    p.write_text(s)
    p=dst/'softmax.v'
    s=one(p.read_text(),'    reg [31:0] denominators', '    (* ram_style="block" *) reg [31:0] denominators')
    s=one(s,'    assign div_denominator = denominators[div_head];','''    reg [31:0] divisor;
    always @(posedge clk) if (read_div) divisor <= denominators[div_head];
    assign div_denominator = divisor;
`ifdef TANG_SIM
    // Keep shadow copies in simulation to check each eliminated register.
    always @(posedge clk) if (resetn) begin
        if (div_start && divisor !== denominators[div_head]) $fatal(1,"late divisor");
        if (store_div && div_value !== quotient) $fatal(1,"lost quotient");
        if (add_sum && exp_value !== pending_exponent) $fatal(1,"lost exponential");
        if (add_subtract && maximum !== captured_maximum) $fatal(1,"lost maximum");
    end
`endif''')
    s=one(s,'assign written_score = store_exp ? exp_value : quotient;',
          'assign written_score = store_exp ? exp_value : div_value;')
    s=one(s,'assign add_b = add_sum ? pending_exponent : captured_maximum;',
          'assign add_b = add_sum ? exp_value : maximum;')
    p.write_text(s)


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    root=parser.parse_args().build.resolve()
    memory(root/'fused',root/'banks')
