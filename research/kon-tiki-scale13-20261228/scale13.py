"""Stream a new group every 13 clocks while the previous FP32 scale retires."""
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
BASE = HERE.parent/'kon-tiki-attention15-20261228'
sys.path.insert(0, str(BASE))
from overlap import ROOT, one, generate_into as base

VARIANT = 'kv-flow-block-scale13'


def generate_into(dst):
    base(dst)
    p = dst/'matrix_scale.v'
    t = p.read_text()
    t = '''// Fixed four-lane TNG6 schedule. All times are offsets from start.
//   +4..7  issue weight products      +11  save the scale RAM group
//   +12    save row flags and release +13  allow a new group
//   +13..16 issue activation products +22..25 issue ordered adds
//   +31..34 retire the four lanes
// The next weight train cannot issue before +17. The last add reads
// this group's flags on the same edge that the next group replaces them.
// An idle reader can only extend this spacing.
''' + t[t.index('module tang_matrix_scale'):]
    t = one(t, '    output reg release_group, active,', '''    output wire capture_group, release_group,
    output reg active,''')
    t = one(t, '    reg issuing;', '''    reg [11:0] launches;
    always @(posedge clk) launches <= resetn ? {launches[10:0],start} : 0;
    assign capture_group = launches[10];
    assign release_group = launches[11];
    reg issuing;''')
    t = one(t, '''        release_group <= activation_start && returned_lane == last_lane;
        if (activation_start) begin''', '''        if (release_group) begin''')
    t = one(t, '    integer i;', '''`ifdef TANG_SIM
    initial if (LANES > 4 || !SYNC_INPUTS) $fatal(1,"requires synchronous scales and up to four lanes");
    always @(posedge clk) if (resetn) begin
        if (start && |launches) $fatal(1,"scale launches less than 13 clocks apart");
        if (activation_start && weight_valid) $fatal(1,"two scale products issued together");
        if (start && issuing) $fatal(1,"late integer sum");
        if (accumulated && mul_complete && activation_return && accumulated_lane == previous_lane)
            $fatal(1,"previous sum not committed");
    end
`endif
    integer i;''')
    p.write_text(t)

    p = dst/'model.v'
    t = one(p.read_text(), '    wire matrix_scaling, scale_release;', '    wire matrix_scaling, scale_release, capture_group;')
    t = one(t, '    wire [LANE_BITS+3:0] scale_address = {scale_activation_lane,group_number[3:0]};',
            '''    // A group can still read its activation scales after group_number
    // has advanced to the next group. Capture the old index before lane 0.
    reg [3:0] scale_group;
    always @(posedge clk) if (capture_group) scale_group <= group_number[3:0];
    wire [LANE_BITS+3:0] scale_address = {scale_activation_lane,scale_group};''')
    t = one(t, '        .release_group(scale_release), .active(matrix_scaling),',
            '        .capture_group(capture_group), .release_group(scale_release), .active(matrix_scaling),')
    p.write_text(t)


if __name__ == '__main__':
    generate_into(ROOT/VARIANT)
