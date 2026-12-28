"""Launch the next softmax division while packing the previous quotient."""
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
BASE = HERE.parent/'kon-tiki-kv32-20261227'
sys.path.insert(0, str(BASE))
from shape import ROOT, one, generate_into as base

VARIANT = 'kv-flow-block-div15'


def generate_into(dst):
    base(dst)
    p = dst/'fp32.v'
    t = one(p.read_text(), '    output wire complete,\n    output reg [31:0] result,',
            '    output wire complete, div_slot,\n    output reg [31:0] result,')
    t = one(t, '    wire scalar_scan = step == CONVERT && (subnormal_a || subnormal_b);',
            '''    // A softmax numerator can arrive while the current quotient
    // is still in the digit recurrence. Reuse the normal input recoders.
    wire early = start && step == WAIT_DIV;
    reg staged, scan_early, decode_early;
    wire converting = step == CONVERT || scan_early;
    wire scalar_scan = converting && (subnormal_a || subnormal_b);''')
    t = one(t, 'step == CONVERT_SUBNORMAL || (step == CONVERT && !scalar_scan);',
            'step == CONVERT_SUBNORMAL || decode_early || (converting && !scalar_scan);')
    t = one(t, 'wire load_operand = start && step == IDLE &&',
            'wire load_operand = start && (step == IDLE || step == WAIT_DIV) &&')
    t = one(t, '''    tang_fp_divsqrt divider(
        .clk(clk), .resetn(resetn), .start(step == CALCULATE && (op == DIV || op == QDIV || op == SQRT)),''',
            '''    // The full recurrence occupies 15 clocks. At +11, let
    // softmax fetch the next numerator. At +12 capture, at +13
    // recode (+14 for subnormals). Only the packer still uses the
    // previous quotient when the next recurrence starts at +15.
    wire divider_start = (step == CALCULATE && (op == DIV || op == QDIV || op == SQRT)) ||
                         (staged && step == ROUND_PREPARE);
    reg [10:0] lead;
    assign div_slot = lead[10];
    reg returned;
    always @(posedge clk) begin
        lead <= !resetn || div_complete ? 0 : {lead[9:0],divider_start && op == DIV};
        scan_early <= resetn && early;
        decode_early <= resetn && scan_early && scalar_scan;
        if (!resetn || step == RETURN) staged <= 0;
        else if (early) staged <= 1;
        // A zero, infinity or NaN can return before the previous
        // quotient retires. The idle divider holds its raw output.
        if (!resetn || step == WAIT_DIV) returned <= 0;
        else if (div_complete) returned <= 1;
    end
`ifdef TANG_SIM
    always @(posedge clk) if (resetn) begin
        if (early && (op != DIV || operation != DIV || staged || mul_start))
            $fatal(1,"invalid speculative scalar operation");
        if (divider_start && (divider.stage != 0 || returned || scalar_decode))
            $fatal(1,"divider launch hazard");
        if (returned && scalar_raw !== {1'b0,raw_div}) $fatal(1,"early divider return lost");
    end
`endif
    tang_fp_divsqrt divider(
        .clk(clk), .resetn(resetn), .start(divider_start),''')
    t = one(t, '        if (!resetn) step <= IDLE;', '''        if (early) begin
            raw_a <= a;
            raw_b <= b;
        end
        if (!resetn) step <= IDLE;''')
    t = one(t, 'WAIT_DIV, ROUND_CLASSIFY: if (div_complete || step == ROUND_CLASSIFY)',
            'WAIT_DIV, ROUND_CLASSIFY: if (div_complete || returned || step == ROUND_CLASSIFY)')
    t = one(t, '            RETURN: step <= IDLE;', '            RETURN: step <= staged ? WAIT_DIV : IDLE;')
    p.write_text(t)

    p = dst/'model.v'
    t = one(p.read_text(), '    wire fp_complete, tile_done,', '    wire div_slot, fp_complete, tile_done,')
    t = one(t, '        .scalar_start(tile_scalar),', '        .div_slot(div_slot), .scalar_start(tile_scalar),')
    t = one(t, '                 .complete(fp_complete),', '                 .div_slot(div_slot), .complete(fp_complete),')
    p.write_text(t)

    p = dst/'attention.v'
    t = one(p.read_text(), '    output wire scalar_start,', '    input wire div_slot,\n    output wire scalar_start,')
    t = one(t, '        .div_start(scalar_start),', '        .div_slot(div_slot), .div_start(scalar_start),')
    p.write_text(t)

    p = dst/'softmax.v'
    t = one(p.read_text(), '    output wire div_start,', '    input wire div_slot,\n    output wire div_start,')
    t = one(t, '''    reg can_advance;
    always @(posedge clk) if (div_start) begin
        next_position <= div_position + 1'b1;''', '''    reg can_advance, issue_early, queued;
    // Keep write indices at retirement. Only issue within a reduced
    // head and before V takes the shared FP32 conversion hardware.
    wire fetch_early = div_slot && divide == DIV_WAIT && can_advance && !read_exp;
    always @(posedge clk) begin
        issue_early <= resetn && fetch_early;
        if (!resetn || start || store_div) queued <= 0;
        else if (issue_early) queued <= 1;
    end
    always @(posedge clk) if (store_div && queued) begin
        next_position <= next_position + 1'b1;
        can_advance <= next_position != div_end;
    end else if (divide == DIV_START) begin
        next_position <= div_position + 1'b1;''')
    t = one(t, 'wire lookahead = store_div && can_advance && !read_exp;',
            'wire lookahead = fetch_early || (store_div && !queued && can_advance && !read_exp);')
    t = one(t, 'assign div_start = divide == DIV_START;', 'assign div_start = divide == DIV_START || issue_early;')
    t = one(t, 'divide <= lookahead ? DIV_START : DIV_READ;',
            'divide <= queued ? DIV_WAIT : lookahead ? DIV_START : DIV_READ;')
    t = one(t, '        if (lookahead && (read_index == write_index || values_ready || div_head[1]))',
            '''        if (fetch_early && (queued || store_div || !reduced[div_head]))
            $fatal(1,"invalid early numerator");
        if (queued && (!can_advance || values_ready)) $fatal(1,"division crossed a head");
        if (lookahead && ((write_score && read_index == write_index) || values_ready || div_head[1]))''')
    p.write_text(t)


if __name__ == '__main__':
    generate_into(ROOT/VARIANT)
