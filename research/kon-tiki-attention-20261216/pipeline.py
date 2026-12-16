"""Overlap adjacent matrix groups in a private copy of the four-lane TNG6 design."""
import argparse
from decimal import Decimal, localcontext
from pathlib import Path
from build_host import HERE, one
from prepare_rtl import prepare


def overlap(out):
    p = out / 'matrix_scale.v'
    s = one(p.read_text(), '''// pipelines. A group retires before the sequencer advances to the next group,
// preserving the two rounded products and the accumulation order in each row.''', '''// pipelines. After all second products have issued, both multiplier inputs
// are free. The next group can start while this one is still accumulating.
// Only the last group retires the row. The rounded products and the serial
// order of additions within each lane are unchanged.''')
    s = one(s, 'input wire clk, resetn, start,', '''input wire clk, resetn, start, first_group, final_group,
    output reg release_group, active,''')
    s = one(s, 'reg active, issuing;', '''reg issuing;
    reg add_zero, add_final, retire_row;''')
    s = one(s, 'assign add_a = previous_sum;', '''// Each boundary is crossed by a train of at most six consecutive
    // lanes. Groups cannot overlap at the same boundary. Keep group flags
    // until the last lane passes the next boundary, including under stalls.
    assign add_a = add_zero ? 32'b0 : previous_sum;''')
    s = one(s, '        done <= 0;', '''        release_group <= activation_start && returned_lane == last_lane;
        if (activation_start) begin
            add_zero <= first_group;
            add_final <= final_group;
        end
        if (add_start) retire_row <= add_final;
        done <= 0;''')
    s = one(s, 'if (accumulated_lane == last_lane)', 'if (retire_row && accumulated_lane == last_lane)')
    s = one(s, '        end else if (start) begin', '''        end else begin
            if (start) begin''')
    s = one(s, '''            active <= 1;
            issuing <= 1;
            issue_lane <= first_lane;
        end else begin
            if (issuing) begin''', '''                active <= 1;
                issuing <= 1;
                issue_lane <= first_lane;
            end else if (issuing) begin''')
    p.write_text(s)
    p = out / 'model.v'
    s = one(p.read_text(), 'wire matrix_scaling = state[MATRIX_SCALE_WAIT];',
            'wire matrix_scaling, scale_release;')
    s = one(s, '.start(begin_matrix_scale),', '''.start(begin_matrix_scale),
        .first_group(group_number == 0), .final_group(last_group),
        .release_group(scale_release), .active(matrix_scaling),''')
    s = one(s, '.previous_sum(group_number == 0 ? 32\'b0 : matrix_previous_sum),',
            '.previous_sum(matrix_previous_sum),')
    s = one(s, 'if (scale_accumulated && !last_group)', '''// The reader may already be one group ahead. Writes for the
            // final group are harmless. Each new row starts with a zero addend.
            if (scale_accumulated)''')
    s = one(s, 'end else if (scale_accumulated && scale_accumulated_lane == scale_last_lane) begin',
            'end else if (scale_release) begin')
    p.write_text(s)


def norm(out):
    p = out / 'model.v'
    s = p.read_text()
    # Keep the declaration above the scratch process for the norm_write enable.
    s = one(s, '    reg silu_write_pending, silu_scalar_pending;',
            '    reg silu_write_pending, silu_scalar_pending;\n    wire norm_write;')
    s = one(s, 'if (state[WRITE_RAM] || silu_write_pending)',
            'if (state[WRITE_RAM] || silu_write_pending || norm_write)')
    logic = one((HERE/'norm.svh').read_text(), 'wire norm_write =', 'assign norm_write =')
    fp = '    tang_fp32 #(.SCALAR_EXP(0)) fp('
    s = one(s, fp, logic + '\n' + fp)
    for port,expr,extra in (
        ('add_start','tile_add || scale_add','norm_sum || '),
        ('add_a','matrix_scaling ? scale_add_a : add_a','norm_sum ? norm_partial : '),
        ('add_b','matrix_scaling ? scale_add_b : add_b','norm_sum ? mul_value : '),
        ('mul_start','tile_mul || scale_mul','norm_multiply || '),
        ('mul_a','matrix_scaling ? scale_mul_a : mul_a','norm_multiply ? norm_a : '),
        ('mul_b','matrix_scaling ? scale_mul_b : mul_b','norm_multiply ? norm_b : ')):
        s = one(s, f'.{port}({expr})', f'.{port}({extra}{expr})')
    s = one(s,'assign memory_request = tile_request', 'assign memory_request = norm_fetch || tile_request')
    s = one(s,'assign memory_read_extra = tile_request ?', 'assign memory_read_extra = (norm_fetch || tile_request) ?')
    s = one(s, '            next_position <= 0;', '            next_position <= 0;\n            norm_fetch <= 0;')
    s = one(s,'            if (read_matrix_memory && memory_complete) external_address <= external_address + 1\'b1;',
            '''            if ((read_matrix_memory || norm_fetch) && memory_complete)
                external_address <= external_address + 1'b1;
            if (norm_fetch && memory_complete) begin
                norm_fill_index <= norm_fill_index + 1'b1;
                if (norm_fill_index == final_element[6:0]) norm_fetch <= 0;
            end
            if (norm_store) begin
                ram_address <= norm_destination;
                write_value <= mul_value;
            end''')
    s = one(s, '2: state <= state_bit(NORM_READ);', '''2: if (!norm_shape) finish(4);
                        else begin
                            if (lane == 0 || descriptor[0][8]) begin
                                norm_fetch <= 1;
                                norm_fill_index <= 0;
                                external_address <= address;
                            end
                            state <= state_bit(NORM_READ);
                        end''')
    s = one(s, s[s.index('                state[NORM_SQUARE]: calculate'):s.index('                state[NORM_EPSILON]: calculate')],
            '''                // A new square every nine clocks matches the adder's
                // feedback latency. Always accumulate in coordinate order.
                state[NORM_SQUARE]: begin
                    i <= next_i;
                    state <= state_bit(last_element ? NORM_NEXT : NORM_ACCUMULATE);
                end
                state[NORM_ACCUMULATE]: if (norm_delay == 0) state <= state_bit(NORM_READ);
                state[NORM_NEXT]: if (norm_last_sum)
                    calculate(FDIV,add_value,width == 32 ? 32'h42000000 : 32'h43000000,NORM_EPSILON);
''')
    s = one(s,s[s.index('                state[NORM_WEIGHT]: read_ext'):s.index('                state[QUANT_MAX_READ]: read_ram')],
            '''                state[NORM_WEIGHT]: if (!norm_fetch) state <= state_bit(NORM_VALUE);
                state[NORM_VALUE]: begin
                    ram_address <= source + group_offset + i;
                    i <= next_i;
                    state <= state_bit(last_element ? NORM_STORE : NORM_PRODUCT);
                end
                state[NORM_PRODUCT]: state <= state_bit(NORM_VALUE);
                state[NORM_STORE]: if (norm_store && norm_out_index == final_element[6:0])
                    state <= state_bit(NORM_ADVANCE);
                state[NORM_ADVANCE]: if (last_row_group) state <= state_bit(ADVANCE_POSITION);
                    else begin
                        group_number <= group_number+1'b1; group_offset <= group_offset+width;
                        i <= 0; state <= state_bit(NORM_READ);
                    end

''')
    for a,b in [('state[EMBED_SCALE_VALUE], state[NORM_PRODUCT]', 'state[EMBED_SCALE_VALUE]'),
                ('state[NORM_SQUARE], state[ADD_RESULT]', 'state[ADD_RESULT]'),
                ('state[NORM_ACCUMULATE], state[NORM_INVERSE]', 'state[NORM_INVERSE]'),
                ('                state[NORM_SCALE]: b <= ext_word;\n','')]:
        s = one(s,a,b)
    p.write_text(s)


def reuse(out):
    p = out / 'model.v'
    s = p.read_text()
    at = '    wire begin_matrix_scale ='
    s = one(s,at,'''    // Q, K, V read the same normalized 128 values. Gate and up
    // also share their input, but the cached encoding there is ternary.
    // Remember only producers whose output cannot alias that source in
    // compact scratch. An intervening instruction or new batch clears it.
    reg reusable_q4, reusable_trit, reuse_input;
    wire standard_input = source == 128 && !descriptor[0][8] &&
                          configuration[0] == COMPACT_W3A3_IMAGE;
    always @(posedge clk) begin
        if (!resetn || state[IDLE]) begin
            reusable_q4 <= 0;
            reusable_trit <= 0;
            reuse_input <= 0;
        end else begin
            if (state[ADVANCE_INSTRUCTION]) begin
                reusable_q4 <= standard_input && opcode == 3 && width == 128 &&
                    ((destination == 256 && final_row == 127) ||
                     (destination == 384 && final_row == 63));
                reusable_trit <= standard_input && opcode == W3A3_MATRIX && width == 128 &&
                    destination == 768 && final_row == 383;
            end
            if (state[INSTRUCTION_WORD] && field == 3)
                reuse_input <= standard_input && ext_word[11:0] == 128 &&
                    ((opcode == 3 && reusable_q4) ||
                     (opcode == W3A3_MATRIX && reusable_trit));
        end
    end
''' + at)
    for label in ('3,9:','W3A3_MATRIX: if (trit_matrix)'):
        s = one(s, label+' state <= state_bit(QUANT_MAX_READ);',
                label+' state <= state_bit(reuse_input ? MATRIX_WORD : QUANT_MAX_READ);')
    p.write_text(s)


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('out', type=Path)
    ap.add_argument('--norm',action='store_true')
    ap.add_argument('--reuse',action='store_true')
    args = ap.parse_args()
    prepare(args.out, True, True, interval=27, early=True)
    with localcontext() as ctx:
        ctx.prec = 90
        powers = [round(Decimal(2)**(Decimal(i)/64)*(1<<55)) for i in range(64)]
    (args.out/'exp2.hex').write_text(''.join(f'{v:015x}\n' for v in powers))
    overlap(args.out)
    if args.norm:
        norm(args.out)
    if args.reuse:
        reuse(args.out)
