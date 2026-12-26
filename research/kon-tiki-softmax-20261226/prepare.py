"""Generate the four-position 108/63/252 design from the measured Setun baseline."""
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
OLD = HERE.parent / 'kon-tiki-attention-20261216'
ROOT = HERE.parents[1] / '.build' / OLD.name
sys.path.insert(0, str(OLD))
from build_host import one
from clock252_route import VARIANT

SOFT = 'kv-flow-block-pair20'
ROW = 'kv-flow-block-row20'


def softmax(dst):
    p = dst / 'exp32.v'
    s = p.read_text()
    s = '''// Latency 61 clocks. Softmax issues every 20 clocks, SiLU every 27.
// The nine products are spaced six clocks apart. At II 20, adjacent
// inputs occupy residues 0, 2 and 4, leaving two edges per DSP operation.
// The fourth input arrives after all products of the oldest have issued.
''' + s[s.index('module tang_exp32'):]
    # A nonblocking assignment at the next input's capture edge still sees
    # the preceding operand. The table RAM samples late_bin on clock 49.
    s = one(s, 'if (tick[27]) late_bin', 'if (tick[29]) late_bin')
    s = one(s, 'if (tick[35]) late_remainder', 'if (tick[33]) late_remainder')
    s = one(s, 'if (tick[50]) bin_power', 'if (tick[49]) bin_power')
    # With a two-cycle issue gap the DSP output can change on the edge
    # capturing cross_product. Capture the other two partials alongside it.
    s = one(s, 'wire [63:0] lo = product_low;', 'reg [63:0] lo;')
    s = one(s, 'wire signed [63:0] hi = product_high;', 'reg signed [63:0] hi;')
    s = one(s, 'cross_product <= low_high + high_low;', '''lo <= product_low;
        hi <= product_high;
        cross_product <= low_high + high_low;''')
    s = one(s, "61'b1<<26 | 61'b1<<53 | 61'b1<<60",
            "61'b1<<19 | 61'b1<<39 | 61'b1<<59 | 61'b1<<26 | 61'b1<<53 | 61'b1<<60")
    p.write_text(s)

    p = dst / 'softmax.v'
    s = one(p.read_text(), 'cooldown <= 26;', 'cooldown <= 19;')
    s = s[:s.index('    // Only the last head')] + '''    // With two positions, finish both heads for the first position.
    // Alternate divisions (2,k), (3,k) for the second position. Once
    // both probabilities for k=0 exist, each half of a V iteration
    // supplies one slot for k+1 without competing with the multiplier.
''' + s[s.index('    wire read_div'):]
    s = one(s, '''                    if (div_position != div_end) begin
                        div_position <= div_position + 1'b1;''',
            '''                    if (div_head == 2) begin
                        div_head <= 3;
                        divide <= DIV_READ;
                    end else if (div_position != div_end) begin
                        if (div_head == 3) div_head <= 2;
                        div_position <= div_position + 1'b1;''')
    p.write_text(s)

    p = dst / 'attention.v'
    s = one(p.read_text(), 'state_bit(stream[1] ? VALUE_DOT : VALUE_DIV)', 'state_bit(VALUE_DIV)')
    s = one(s, 'state[VALUE_DIV] || (value_operands && stream[1] && coordinate==0)',
            'state[VALUE_DIV]')
    p.write_text(s)


def overlap_rows(dst):
    p = dst / 'model.v'
    s = p.read_text()
    s = one(s, '    wire begin_matrix_group = state[MATRIX_WORD] ||', '''    // After FP32 captures the last group's integer sums, issue group
    // zero of the next row while FP32 and the scratch port retire this one.
    // A masked head may jump to a non-contiguous row, so never speculate there.
    reg ahead;
    wire sequential_row = !classifier && !last_row && (compact_matrix || buffer_q4);
    always @(posedge clk)
        ahead <= resetn && begin_matrix_scale && sequential_row && {1'b0,group_number} == final_group;
    wire start_row = state[MATRIX_WORD] || ahead;
    wire begin_matrix_group = start_row ||''')
    s = one(s, '    reg buffer_q4, row_fetch, row_valid;', '    reg row_fetch, row_valid;')
    s = one(s, '    reg ahead;', '    reg ahead, buffer_q4;')
    s = one(s, 'wire row_start = state[MATRIX_WORD] && buffer_q4;', 'wire row_start = start_row && buffer_q4;')
    s = one(s, 'if (state[MATRIX_WORD]) matrix_activation_index', 'if (start_row) matrix_activation_index')
    s = one(s, 'dot_activation_index <= state[MATRIX_WORD] ?', 'dot_activation_index <= start_row ?')
    s = one(s, 'if (buffer_q4 && state[MATRIX_ADVANCE] &&',
            'if (buffer_q4 && ((state[MATRIX_ADVANCE] && !sequential_row) || ahead) &&')
    s = one(s, 'else begin row <= row+1\'b1; group_number <= 0; state <= state_bit(MATRIX_WORD); end',
            '''else begin
                        row <= row + 1'b1;
                        group_number <= 0;
                        state <= state_bit(sequential_row ? MATRIX_STREAM : MATRIX_WORD);
                    end''')
    s = one(s, '    // The last group must drain before the sequencer issues another row.',
            '    // A new sequential row may enter this buffer during writeback.')
    p.write_text(s)


def generate(variant=ROW):
    assert variant in (SOFT, ROW)
    dst = ROOT / variant
    shutil.copytree(ROOT / VARIANT, dst)
    softmax(dst)
    if variant == ROW:
        overlap_rows(dst)


if __name__ == '__main__':
    generate(sys.argv[1] if len(sys.argv) > 1 else ROW)
