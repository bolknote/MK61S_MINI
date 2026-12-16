"""Create independent synthesis and simulation sources. Preserve stock arithmetic as oracle."""
import argparse
from pathlib import Path
import shutil
from build_host import one

HERE=Path(__file__).resolve().parent
PORT=HERE.parents[1]/'ports/tangnano20k'

def early_operand(src):
    """Select the multiplier input before the register that feeds recoding."""
    s=one(src.read_text(),'    tang_fp_operand operand_a(clk, mul_start, stream_scan, stream_decode, mul_a,\n',
          '''    wire load_operand = start && step == IDLE &&
        (operation == MUL || operation == DIV || operation == SQRT);
    tang_fp_operand operand_a(clk, mul_start, stream_scan, stream_decode, mul_a,
''')
    s=one(s,'scalar_decode, raw_a, rec_a);','scalar_decode, load_operand, a, rec_a);')
    s=one(s,'scalar_decode, raw_b, rec_b);','scalar_decode, load_operand, b, rec_b);')
    s=one(s,"mul_a, 1'b0, 1'b0, 32'b0, rec_a);","mul_a, 1'b0, 1'b0, 1'b0, 32'b0, rec_a);")
    s=one(s,'input wire scalar_scan, scalar_decode,','input wire scalar_scan, scalar_decode, scalar_load,')
    s=one(s,'stream_scan ? captured[22:0] : scalar_input[22:0]',
          'stream_scan ? captured[22:0] : stream_value[22:0]')
    s=one(s,'recode(stream_decode ? stream_value : scalar_input,','recode(stream_value,')
    s=one(s,'        if (stream_scan) stream_value <= captured;',
          '''        if (stream_scan) stream_value <= captured;
        else if (scalar_load) stream_value <= scalar_input;
`ifdef TANG_SIM
        if (stream_scan && scalar_load) $fatal(1,"concurrent FP32 operands");
`endif''')
    src.write_text(s)

def prepare(out,pipe,radix,interval=25,early=False):
    out.mkdir(exist_ok=True,parents=True)
    for name in ('*.v','build.py','pack_outregs.py','schedule.hex','tang.cst'):
        for p in PORT.glob(name):
            shutil.copyfile(p,out/p.name)
    if early:
        early_operand(out/'fp32.v')
    if pipe:
        src=out/'exp32.v'
        wrapper='module tang_exp_partial_product'
        src.write_text((HERE/'exp_pipe.v').read_text()+'\n'+wrapper+src.read_text().split(wrapper)[1])
        src=out/'softmax.v'
        s=one(src.read_text(),'reg exp_running, exp_last;', '''reg [4:0] cooldown;
    wire exp_last = exp_position == prep_end;''')
        s=one(s,'!exp_running && (!exponent_pending || add_sum)','cooldown == 0')
        s=one(s,'exp_running && exp_complete','exp_complete && busy_exp')
        s=one(s,'reg exponent_pending, pending_last;','''reg exponent_pending, pending_last;
    reg busy_exp;''')
        s=one(s,'''            exp_running <= 0;
            exponent_pending''','''            exp_position <= 0;
            cooldown <= 0;
            busy_exp <= 0;
            exponent_pending''')
        s=one(s,'            case (prep)','''            if (cooldown != 0) cooldown <= cooldown - 1'b1;
            case (prep)''')
        s=one(s,'''                    exp_running <= 1;
                    exp_position <= prep_position;
                    exp_last <= prep_position == prep_end;''','''                    busy_exp <= 1;
                    cooldown <= 24;''')
        s=one(s,'''                exp_running <= 0;
                exponent_pending''','''                exp_position <= exp_last ? 0 : exp_position + 1'b1;
                if (exp_last) busy_exp <= 0;
                exponent_pending''')
        src.write_text(s)
        if interval == 27:
            # At 27 clocks, 27 mod 6 = 3. The next input never needs a
            # multiplier on the second cycle following the current issue.
            # Therefore product_high/low stay valid through the middle sum.
            src.write_text(one(s,'cooldown <= 24;', 'cooldown <= 26;'))
            src=out/'exp32.v'
            s=src.read_text()
            s=one(s,'    reg [63:0] lo;', '    wire [63:0] lo = product_low;')
            s=one(s,'    reg signed [63:0] hi;', '    wire signed [63:0] hi = product_high;')
            s=one(s,'        lo <= product_low;\n        hi <= product_high;','')
            s=one(s,"61'b1<<24 | 61'b1<<49","61'b1<<26 | 61'b1<<53")
            s=one(s,'interval of 25','interval of 27')
            s=one(s,'Residues 0,1,2 modulo 6','Residues 0 and 3 modulo 6')
            src.write_text(s)
    if radix:
        src=out/'fp_divsqrt.v'
        s=one(src.read_text(),'    assign complete = stage == RETURN;', '''    // A quotient digit pair uses parallel trials r-d, 2r-d and 2r-3d.
    // The odd final digit retains the original guard and sticky calculation.
    reg [25:0] triple;
    wire [26:0] doubled = {trial_remainder[25:0],1'b0};
    wire [26:0] low_trial = doubled - {3'b0,denominator};
    wire [26:0] high_trial = doubled - {1'b0,triple};
    wire [26:0] second_trial = take_digit ? high_trial : low_trial;
    wire take_second = !second_trial[26];
    wire [25:0] pair_remainder = take_second ? second_trial[25:0] : {remainder[24:0],1'b0};
    assign complete = stage == RETURN;''')
        s=one(s,'PREPARE: begin','''PREPARE: begin
                triple <= {2'b0,denominator} + {1'b0,denominator,1'b0};''')
        s=one(s,'DIGITS: begin','''DIGITS: if (!root && remaining > 1) begin
                digits <= {digits[22:0],take_digit,take_second};
                remaining <= remaining - 2;
                trial_remainder <= {pair_remainder,1'b0};
            end else begin''')
        src.write_text(s)
    # This file is only supplied to Verilator. Rename every arithmetic module
    # so the oracle cannot silently pick up a modified divider or exponent.
    files=['fp32','fp_add','exp32','fp_divsqrt']
    ref='\n'.join((PORT/(s+'.v')).read_text() for s in files)
    (out/'golden.sv').write_text(ref.replace('tang_', 'oracle_'))
    bench=(PORT.parents[1]/'tests/tang_softmax_self_test.v').read_text()
    bench=one(bench,'tang_fp32 reference','oracle_fp32 reference')
    bench=one(bench,'compare(511,1,0);','''compare(511,1,0);
        compare(511,0,0);
        compare(1023,0,0);
        compare(1022,1,0);''')
    bench=one(bench,'#20000000;', 'repeat (15000000) @(posedge clk);')
    (out/'bench.sv').write_text(bench)

if __name__=="__main__":
    ap=argparse.ArgumentParser()
    ap.add_argument("out",type=Path)
    ap.add_argument("--pipe",action="store_true")
    ap.add_argument("--radix",action="store_true")
    ap.add_argument("--interval",type=int,choices=[25,27],default=25)
    args=ap.parse_args()
    prepare(args.out,args.pipe,args.radix,args.interval)
