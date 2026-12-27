"""Generate the overlapped attention datapath from the archived direct13 RTL."""
import argparse
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent/'kon-tiki-attention-pair-20261227'))
import attention_build as old
from attention_build import ROOT, one


def exp11(dst):
    p = dst/'exp32.v'
    t = p.read_text()
    # The multiplier slots are 2,8,...,50. Their residues modulo 11 are
    # distinct. The argument at cycle 13 now outlives the next launch.
    assert len({(2 + i*6) % 11 for i in range(9)}) == 9
    t = one(t, 'modulo 13', 'modulo 11')
    t = one(t, 'special3, special4;', 'special3, special4, special5;')
    t = one(t, 'reg [63:0] magnitude;', '''// The bin product only uses bits 63:35. Input registers keep the
    // same argument through tick 9, so latch the residue directly then.
    wire [63:0] magnitude = tiny_input ? 64'b0 : {2'b0,input_significand,38'b0} >> input_shift;
    reg [28:0] bin_magnitude;
    reg [49:0] reduction_magnitude;
    reg reduction_sign;''')
    t = one(t, 'bin_mul ? magnitude >> 35', "bin_mul ? {35'b0,bin_magnitude}")
    t = one(t, "if (tick[1]) magnitude <= tiny_input ? 64'b0 : {2'b0,input_significand,38'b0} >> input_shift;",
            'if (tick[1]) bin_magnitude <= magnitude[63:35];')
    t = one(t, 'tick[44] ? late_remainder : (tick[32] || tick[38]) ? mid_remainder',
            '(tick[38] || tick[44]) ? late_remainder : (tick[26] || tick[32]) ? mid_remainder')
    for i in range(1, 5):
        t = one(t, f'if (tick[{13*i}]) special{i}', f'if (tick[{11*i}]) special{i}')
    t = one(t, 'special4 <= special3;', '''special4 <= special3;
        if (tick[55]) special5 <= special4;''')
    t = t.replace('special4[', 'special5[')
    t = one(t, 'if (tick[13]) remainder <= sign ? product[49:0] - magnitude[49:0] : magnitude[49:0] - product[49:0];',
            '''if (tick[9]) begin
            reduction_sign <= sign;
            reduction_magnitude <= magnitude[49:0];
        end
        if (tick[13]) remainder <= reduction_sign ? product[49:0] - reduction_magnitude :
                                                     reduction_magnitude - product[49:0];''')
    for a,b,signal in ((22,20,'mid_bin'), (35,31,'next_bin'), (48,42,'late_bin'),
                       (26,24,'mid_remainder'), (39,35,'late_remainder')):
        t = one(t, f'if (tick[{a}]) {signal}', f'if (tick[{b}]) {signal}')
    t = one(t, "61'b1<<12 | 61'b1<<25 | 61'b1<<38 | 61'b1<<51",
            "61'b1<<10 | 61'b1<<21 | 61'b1<<32 | 61'b1<<43 | 61'b1<<54")
    p.write_text(t)

    p = dst/'softmax.v'
    t = one(p.read_text(), 'output reg [31:0] exp_input', 'output wire [31:0] exp_input')
    t = one(t, 'reg [4:0] cooldown;', 'reg last_subtraction;')
    t = one(t, 'wire read_exp = prep == PREP_READ;', '''// Issue the next synchronous read at the same edge as the
    // preceding EXP launch. The subtractor result already has a register.
    wire read_exp = prep == PREP_READ || (exp_start && !last_subtraction);''')
    t = one(t, 'assign exp_start = prep == PREP_READY && cooldown == 0;',
            '''assign exp_start = subtract_done;
    assign exp_input = add_value;''')
    t = one(t, '            cooldown <= 0;', '            last_subtraction <= 0;')
    t = one(t, "            if (cooldown != 0) cooldown <= cooldown - 1'b1;", '''            if (read_exp) begin
                last_subtraction <= prep_position == prep_end;
                prep_position <= prep_position + 1'b1;
            end''')
    t = t[:t.index('                PREP_WAIT: if (subtract_done)')] + '''                PREP_WAIT: if (exp_start) begin
                    busy_exp <= 1;
                    prep <= last_subtraction ? PREP_IDLE : PREP_CAPTURE;
                end
''' + t[t.index('                default: begin end'):]
    p.write_text(t)


def quotient(dst):
    p = dst/'fp_divsqrt.v'
    t = one(p.read_text(), 'output reg [40:0] raw', 'output wire [40:0] raw')
    t = one(t, '    reg [26:0] trial_remainder;\n', '')
    t = one(t, '    reg root;', '''    reg root;
    reg [26:0] trial_remainder;
    reg [40:0] result;
    // The final remainder is already registered. Keep its nonzero
    // reduction off the digit recurrence and retain the SQRT sticky bit.''')
    t = one(t, '    reg [24:0] digits;', '''    reg [24:0] digits;
    assign raw = {result[40:27],1'b0,digits,root ? result[0] : !(|result[40:38]) && |trial_remainder};''')
    t = t.replace('raw <=', 'result <=').replace('raw[', 'result[')
    t = one(t, "                denominator <= {1'b1,b[22:0]};", """                denominator <= {1'b1,b[22:0]};
                trial_remainder <= {3'b0,1'b1,a[22:0]};""")
    t = one(t, '''                shift_numerator <= a_significand < denominator;
                stage <= INITIALIZE;''', '''                shift_numerator <= !take_digit;
                // Normalized significands satisfy d/2 < a < 2d. The
                // leading quotient bit is one after normalization. Pick
                // the correct remainder from the parallel radix-4 trials.
                if (root) stage <= INITIALIZE;
                else begin
                    trial_remainder <= {2'b0,take_digit ? difference[23:0] : low_trial[23:0],1'b0};
                    digits <= 1;
                    remaining <= 24;
                    stage <= DIGITS;
                end''')
    t = t[:t.index('                if (root) begin\n                    result[36:27]')] + '''                result[36:27] <= 10'd128 + {2'b0,a_exponent[8:1]};
                trial_remainder <= {25'b0,root_input[49:48]};
                radicand <= {root_input[47:0],2'b0};
''' + t[t.index('                digits <= 0;'):]
    t = one(t, 'DIGITS: if (!root && remaining > 1) begin', '''DIGITS: if (!root) begin
                result[36:27] <= div_exponent > 11'sd511 ? 10'd511 : div_exponent[9:0];
                if (remaining == 2) begin
                    stage <= RETURN;
                end''')
    # The digit shift register also carries the result. Clear it on special exits.
    t = one(t, '                root <= sqrt;', '''                root <= sqrt;
                digits <= 0;''')
    t = one(t, "result[26:0] <= {1'b0,next_digits,sticky};", "result[0] <= sticky;")
    p.write_text(t)
    p = dst/'fp32.v'
    t = one(p.read_text(), 'op == MUL ? raw_mul : unrounded;', "op == MUL ? raw_mul : {1'b0,raw_div};")
    t = one(t, '''            WAIT_DIV: if (div_complete) begin
                unrounded <= {1'b0,raw_div}; step <= ROUND_CLASSIFY;
            end
            ROUND_CLASSIFY: begin
                if (op == MUL) unrounded <= raw_mul;''', '''            WAIT_DIV, ROUND_CLASSIFY: if (div_complete || step == ROUND_CLASSIFY) begin
                unrounded <= scalar_raw;''')
    p.write_text(t)


def key_tail(dst):
    p = dst/'attention.v'
    t = p.read_text()
    t = one(t, 'if ((dot_pass || value_pass) && write_accum)',
            'if ((dot_pass || value_pass || scale_operands) && write_accum)')
    t = one(t, 'if (drain == 20) state <= state_bit(SCORE_SCALE);',
            '''// All final products have reached the accumulator read port.
                // The last additions may still retire on the write port.
                if (drain == 12) state <= state_bit(SCORE_SCALE);''')
    t = one(t, '    reg [10:0] normalized_count;', '''    reg [10:0] normalized_count;
    always @(posedge clk) if (resetn && scale_operands) begin
        if (read_accum || mul_complete && stream == 0 && key == 0)
            $fatal(1,"score overlapped a product");
        if (add_complete && add_tags[8] == dot_index)
            $fatal(1,"score read collides with accumulator commit");
    end''')
    p.write_text(t)


def score_tail(dst):
    p = dst/'attention.v'
    t = one(p.read_text(), '    wire score_pass = state[SCORE_SCALE] || state[SCORE_DRAIN];',
            '''    // Carry a scale/product tag through RAM read and multiplier.
    // The following tile may issue dots while the last scores retire.
    reg [9:0] scale_tags;
    reg [6:0] score_row;
    wire score_pass = scale_tags[9];
    always @(posedge clk) begin
        scale_tags <= resetn ? {scale_tags[8:0],state[SCORE_SCALE]} : 0;
        if (state[SCORE_SCALE]) score_row <= tile_start[9:3];
    end''')
    t = one(t, 'wire read_accum = (dot_pass || value_pass) && mul_complete;',
            'wire read_accum = (dot_pass || value_pass) && mul_complete && !score_pass;')
    t = one(t, '{mul_tags[8][1:0],tile_start[9:3],mul_tags[8][4:2]}',
            '{mul_tags[8][1:0],score_row,mul_tags[8][4:2]}')
    t = one(t, '                        state <= state_bit(SCORE_DRAIN);',
            '''                        if (final_tile) state <= state_bit(SCORE_DRAIN);
                        else begin
                            tile_start <= tile_start + 10'd8;
                            final_tile <= tile_start[9:3] == before_final_tile;
                            read_bank <= !read_bank;
                            state <= state_bit(KEY_WAIT);
                        end''')
    i = t.index('                    if (!final_tile) begin', t.index('            state[SCORE_DRAIN]: begin'))
    j = t.index('                end\n            end\n            state[SOFTMAX]',i)
    t = t[:i] + '''                    // The last score must commit before normalization.
                    begin_pass(1);
                    state <= state_bit(SOFTMAX);
''' + t[j:]
    p.write_text(t)


def value_prefetch(dst):
    p = dst/'attention.v'
    t = one(p.read_text(), '    wire [11:0] value_probability_index = {stream,tile_position};',
            '''    // On the last multiply of this row, request the next even
    // probability. The old value remains latched through coordinate 31.
    reg [3:0] following_row;
    always @(posedge clk)
        following_row <= {key,stream[1]} + (pair ? 4'd1 : 4'd2);
    wire same_tile = (pair && !stream[1]) || key != tile_last_key;
    wire read_ahead = value_operands && (&coordinate) && same_tile;
    wire [11:0] value_probability_index = value_operands ?
        {following_row[0],1'b0,tile_start[9:3],following_row[3:1]} : {stream,tile_position};''')
    t = one(t, 'wire score_read = soft_read ||', 'wire score_read = read_ahead || soft_read ||')
    t = one(t, 'if (resetn && soft_read && (state[VALUE_PROB_READ]', '''if (resetn && read_ahead && normalized_count <= {1'b0,tile_start[9:3],following_row[3:1]})
            $fatal(1,"early V read before normalization");
        if (resetn && soft_read && (read_ahead || state[VALUE_PROB_READ]''')
    t = one(t, '''                    if (pair && !stream[1]) state <= state_bit(VALUE_PROB_READ);
                    else if (key != tile_last_key) begin
                        key <= key + 1'b1;
                        state <= state_bit(VALUE_PROB_READ);''',
            '''                    if (same_tile) begin
                        stream[0] <= 1;
                        key <= following_row[3:1];
                        state <= state_bit(VALUE_PROB_SAVE);''')
    p.write_text(t)


def generate_into(dst):
    old.generate_into(dst, 'direct13')
    exp11(dst)
    quotient(dst)
    key_tail(dst)
    score_tail(dst)
    value_prefetch(dst)


def generate(name):
    if not name.startswith('kv-flow-block-') or Path(name).name != name:
        raise ValueError(name)
    generate_into(ROOT/name)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('variant')
    generate(parser.parse_args().variant)
