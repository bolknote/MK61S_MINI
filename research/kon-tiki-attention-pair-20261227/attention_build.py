"""Derive the attention accelerator from the verified 512-token Tang pipeline."""
from pathlib import Path
import argparse
import sys
import shutil

HERE = Path(__file__).resolve().parent
PREV = HERE.parent/'kon-tiki-pipeline-20261227'
sys.path.insert(0, str(PREV))
from design import ROOT, OLD, one
from run import prepare

BASE = 'kv-flow-block-link27'
WORK = ROOT.parent/HERE.name
MODES = ('small13', 'stream', 'block', 'direct13')


def exp17(dst):
    p = dst/'exp32.v'
    t = p.read_text()
    t = '''// Nine multiplier launches at 2+6*i. Their residues modulo 17
// are all distinct. Allow consecutive launches, keep the same 61-cycle
// result latency and carry the range index and exceptions across inputs.
''' + t[t.index('module tang_exp32'):]
    t = one(t, 'reg [2:0] special0, special1, special2;', 'reg [2:0] special0, special1, special2, special3;')
    t = one(t, 'reg signed [14:0] bin, late_bin;', 'reg signed [14:0] bin, mid_bin, late_bin;')
    t = one(t, 'wire [49:0] term_x = tick[38]', 'wire [49:0] term_x = tick[32] || tick[38]')
    t = one(t, 'if (tick[20]) special1 <= special0;', 'if (tick[17]) special1 <= special0;')
    t = one(t, 'if (tick[40]) special2 <= special1;', '''if (tick[34]) special2 <= special1;
        if (tick[51]) special3 <= special2;''')
    t = t.replace('special2[', 'special3[')
    t = one(t, 'if (tick[29]) late_bin <= bin;', '''if (tick[25]) mid_bin <= bin;
        if (tick[40]) late_bin <= mid_bin;''')
    t = one(t, 'if (tick[33]) late_remainder', 'if (tick[29]) late_remainder')
    t = one(t, "61'b1<<19 | 61'b1<<39 | 61'b1<<59", "61'b1<<16 | 61'b1<<33 | 61'b1<<50")
    p.write_text(t)
    p = dst/'softmax.v'
    p.write_text(one(p.read_text(), 'cooldown <= 19;', 'cooldown <= 16;'))


def exp13(dst):
    p = dst/'exp32.v'
    t = p.read_text()
    t = one(t, 'residues modulo 17', 'residues modulo 13')
    t = one(t, 'special2, special3;', 'special2, special3, special4;')
    t = one(t, 'if (tick[17]) special1', 'if (tick[13]) special1')
    t = one(t, 'if (tick[34]) special2', 'if (tick[26]) special2')
    t = one(t, 'if (tick[51]) special3 <= special2;', '''if (tick[39]) special3 <= special2;
        if (tick[52]) special4 <= special3;''')
    t = t.replace('special3[', 'special4[')
    t = one(t, 'bin, mid_bin, late_bin;', 'bin, mid_bin, next_bin, late_bin;')
    t = one(t, 'if (tick[25]) mid_bin <= bin;', 'if (tick[22]) mid_bin <= bin;')
    t = one(t, 'if (tick[40]) late_bin <= mid_bin;', '''if (tick[35]) next_bin <= mid_bin;
        if (tick[48]) late_bin <= next_bin;''')
    t = one(t, 'remainder, late_remainder;', 'remainder, mid_remainder, late_remainder;')
    t = one(t, 'tick[32] || tick[38] || tick[44] ? late_remainder : remainder',
            'tick[44] ? late_remainder : (tick[32] || tick[38]) ? mid_remainder : remainder')
    t = one(t, 'if (tick[29]) late_remainder <= remainder;', '''if (tick[26]) mid_remainder <= remainder;
        if (tick[39]) late_remainder <= mid_remainder;''')
    t = one(t, "61'b1<<16 | 61'b1<<33 | 61'b1<<50", "61'b1<<12 | 61'b1<<25 | 61'b1<<38 | 61'b1<<51")
    p.write_text(t)
    p = dst/'softmax.v'
    p.write_text(one(p.read_text(), 'cooldown <= 16;', 'cooldown <= 12;'))


def reduce_max(dst, block):
    """Reuse the read port between the score and softmax phases."""
    p = dst/'attention.v'
    t = p.read_text()
    t = one(t, 'reg [31:0] maximum_key [0:3];', '''(* ram_style="%s" *) reg [31:0] maximum_key [0:3];
    reg [3:0] maximum_valid;
    %s [31:0] previous_maximum;''' % ('block' if block else 'distributed', 'reg' if block else 'wire'))
    t = one(t, 'wire [31:0] softmax_key = maximum_key[maximum_head];',
            'wire [31:0] softmax_key = previous_maximum;')
    t = one(t, '    wire [31:0] previous_maximum = maximum_key[compare_stream];\n', '')
    if block:
        # Keep at least one free edge between commit and next read even for
        # single-token decode. A two-stream scale group has two bubbles.
        t = one(t, 'state[SCORE_SCALE]: begin\n                if (stream == final_stream)',
                'state[SCORE_SCALE]: begin\n                if (&stream)')
        t = one(t, 'key_operands || scale_operands || value_operands',
                'key_operands || (scale_operands && (pair || !stream[1])) || value_operands')
        q = dst/'softmax.v'
        q.write_text(one(one(q.read_text(), '                    captured_maximum <= maximum;\n', ''),
                         'raw_score <= score;', 'captured_maximum <= maximum;\n                    raw_score <= score;'))
        port = '''    wire [1:0] max_address = store_score ? mul_tags[8][1:0] : maximum_head;
    always @(posedge clk) previous_maximum <= maximum_key[max_address];
`ifdef TANG_SIM
    always @(posedge clk) if (resetn && store_score && write_max && max_address == commit_stream)
        $fatal(1,"maximum read/write collision");
`endif'''
    else:
        port = '''    wire [1:0] max_address = compare_score ? compare_stream : maximum_head;
    assign previous_maximum = maximum_key[max_address];'''
    a = t.index('    genvar h;')
    b = t.index('    // On a scale issue', a)
    t = t[:a] + '''    // A masked first read replaces clearing four independent FP32 registers.
    // Keep the first sign on ties, including +0 and -0.
    wire write_max = commit_score && (!maximum_valid[commit_stream] ||
                           high_greater || (high_equal && low_greater));
''' + port + '''
    always @(posedge clk) begin
        if (state[IDLE] && start) maximum_valid <= 0;
        else if (write_max) maximum_valid[commit_stream] <= 1;
        if (write_max) begin
            maximum_sign[commit_stream] <= commit_sign;
            maximum_key[commit_stream] <= commit_key;
        end
    end
`ifdef TANG_SIM
    // Independent sequential reduction using the original initial value.
    reg [31:0] reference_max [0:3];
    integer mh;
    always @(posedge clk) begin
        if (state[IDLE] && start) begin
            for (mh=0; mh<4; mh=mh+1) reference_max[mh] <= NEG_MAX;
        end else if (store_score && ordered(mul_value) > ordered(reference_max[mul_tags[8][1:0]]))
            reference_max[mul_tags[8][1:0]] <= mul_value;
        if (resetn && soft_add && add_subtract &&
            (!maximum_valid[maximum_head] || softmax_maximum !== reference_max[maximum_head]))
            $fatal(1,"maximum disagrees with reference");
    end
`endif

''' + t[b:]
    p.write_text(t)


def stream_tiles(dst):
    """Feed and retire 64 coordinates per lane without serial RAM handshakes."""
    p = dst/'model.v'
    t = p.read_text()
    t = one(t, "    wire [11:0] output_coordinate = destination + {5'b0,head,i[4:0]};\n", '')
    t = one(t, '    reg streamed_write;', '''    reg streamed_write;
    // RAM request -> vector_read -> vector_word -> query RAM.
    // Result RAM -> write_value -> scratch. Hold lane until each drain.
    reg [5:0] tile_issue, tile_retire;
    reg [2:0] tile_reads;
    reg [1:0] tile_results;
    wire query_store = tile_reads[2];
    wire result_store = tile_results[1];
    always @(posedge clk) begin
        tile_reads <= resetn ? {tile_reads[1:0],state[ATT_TILE_READ]} : 0;
        tile_results <= resetn ? {tile_results[0],state[ATT_OUT_READ]} : 0;
        if (state[ATT_TILE_BEGIN]) begin
            tile_issue <= 0;
            tile_retire <= 0;
        end else begin
            if (state[ATT_TILE_READ] || state[ATT_OUT_READ]) tile_issue <= tile_issue+1'b1;
            if (query_store || tile_results[0]) tile_retire <= tile_retire+1'b1;
        end
    end''')
    t = one(t, 'streamed_write || res_write) scratch[vector_address]',
            'streamed_write || res_write || result_store) scratch[vector_address]')
    t = one(t, 'wire [6:0] tile_index = {lane != tile_first_lane,head[0],i[4:0]};',
            '''wire [6:0] tile_index = {lane != tile_first_lane,tile_issue};
`ifdef TANG_SIM
    always @(posedge clk) if (resetn) begin
        if (result_store && (streamed_write || res_write || silu_write_pending || norm_write || state[WRITE_RAM]))
            $fatal(1,"collision on scratch");
        if (state[ATT_OUT_NEXT] && (!result_store || |tile_retire))
            $fatal(1,"tile not drained");
        if (state[ATT_TILE_START] && (|tile_retire || |tile_reads))
            $fatal(1,"query not drained");
    end
`endif''')
    t = one(t, '.query_write(state[ATT_TILE_COPY]), .query_index(tile_index)',
            '.query_write(query_store), .query_index({lane != tile_first_lane,tile_retire})')
    t = one(t, 'if (norm_store) ram_address <= norm_destination;', '''if (norm_store) ram_address <= norm_destination;
            if (tile_results[0]) begin
                ram_address <= destination + {5'b0,head[1],tile_retire};
                write_value <= tile_result;
            end''')
    a = t.index('                state[ATT_TILE_READ]: read_ram')
    b = t.index('                state[RES_A]:', a)
    t = t[:a] + '''                state[ATT_TILE_READ]: begin
                    ram_address <= source + {5'b0,head[1],tile_issue};
                    if (&tile_issue) state <= state_bit(ATT_TILE_COPY);
                end
                state[ATT_TILE_COPY]: if (query_store && &tile_retire) begin
                    if (tile_pair && lane == tile_first_lane) begin
                        lane <= lane+1'b1;
                        state <= state_bit(ATT_TILE_READ);
                    end else state <= state_bit(ATT_TILE_START);
                end
                state[ATT_TILE_START]: begin
                    lane <= tile_first_lane;
                    state <= state_bit(ATT_TILE_WAIT);
                end
                state[ATT_TILE_WAIT]: if (tile_done) state <= state_bit(ATT_OUT_READ);
                state[ATT_OUT_READ]: if (&tile_issue) state <= state_bit(ATT_OUT_WRITE);
                state[ATT_OUT_WRITE]: state <= state_bit(ATT_OUT_NEXT);
                state[ATT_OUT_NEXT]: begin
                    if (tile_pair && lane == tile_first_lane) begin
                        lane <= lane+1'b1;
                        state <= state_bit(ATT_OUT_READ);
                    end else if (!head[1]) begin
                        lane <= tile_first_lane;
                        head <= 2;
                        state <= state_bit(ATT_TILE_BEGIN);
                    end else if (lane != last_lane) begin
                        lane <= lane+1'b1;
                        head <= 0;
                        state <= state_bit(ATT_TILE_BEGIN);
                    end else state <= state_bit(ADVANCE_INSTRUCTION);
                end

''' + t[b:]
    p.write_text(t)


def early_division(dst):
    """Retire directly unless EXP owns the RAM. Read k+1 while writing k."""
    p = dst/'softmax.v'
    t = p.read_text()
    t = one(t, '    assign read_score = read_exp || read_div;', '''    // A quotient is already rounded when div_complete is asserted. Keep
    // DIV_STORE as a skid slot when a returning EXP owns the write port.
    wire store_exp = exp_complete && busy_exp;
    wire return_div = divide == DIV_WAIT && div_complete;
    wire store_div = (return_div || divide == DIV_STORE) && !store_exp;
    reg [9:0] next_position;
    reg can_advance;
    always @(posedge clk) if (div_start) begin
        next_position <= div_position + 1'b1;
        // For a single position the second head already feeds V. Keep
        // that stream slotted from its first division, as for heads 2/3.
        can_advance <= !div_head[1] && div_head != last_head && div_position != div_end;
    end
    // Before V starts, streams 0 and 1 visit each position in order.
    // Reuse the registered divisor. Any EXP read takes priority. Never
    // advance across a stream boundary or during the V half-dot slots.
    wire lookahead = store_div && can_advance && !read_exp;
    assign read_score = read_exp || read_div || lookahead;''')
    t = one(t, '''{maximum_head,prep_position} : {div_head,div_position};
    wire store_exp = exp_complete && busy_exp;
    wire store_div = divide == DIV_STORE && !store_exp;''', '''{maximum_head,prep_position} :
                        {div_head,lookahead ? next_position : div_position};''')
    t = one(t, 'if (store_div && div_value !== quotient)', 'if (divide == DIV_STORE && store_div && div_value !== quotient)')
    t = one(t, 'if (div_start && divisor', '''if (lookahead && (read_index == write_index || values_ready || div_head[1]))
            $fatal(1,"invalid division lookahead");
        if (div_start && divisor''')
    t = one(t, '''            case (divide)
                DIV_READ: if (read_div) divide <= DIV_START;
                DIV_START: divide <= DIV_WAIT;
                DIV_WAIT: if (div_complete) begin
                    quotient <= div_value;
                    divide <= DIV_STORE;
                end
                DIV_STORE: if (store_div) begin''', '''            if (return_div) quotient <= div_value;
            case (divide)
                DIV_READ: if (read_div) divide <= DIV_START;
                DIV_START: divide <= DIV_WAIT;
                DIV_WAIT, DIV_STORE: if (store_div) begin''')
    t = one(t, '''                        div_position <= div_position + 1'b1;
                        divide <= DIV_READ;''', '''                        div_position <= next_position;
                        divide <= lookahead ? DIV_START : DIV_READ;''')
    t = one(t, '''                        done <= 1;
                    end
                end''', '''                        done <= 1;
                    end
                end else if (return_div) divide <= DIV_STORE;''')
    p.write_text(t)


def generate_into(dst, mode):
    if mode not in MODES:
        raise ValueError(mode)
    prepare(BASE, 'link')
    shutil.copytree(ROOT/BASE, dst)
    exp17(dst)
    if mode.endswith('13'):
        exp13(dst)
    reduce_max(dst, block=mode != 'small13')
    if mode != 'block':
        stream_tiles(dst)
    if mode == 'direct13':
        early_division(dst)


def generate(name, mode):
    if not name.startswith('kv-flow-block-') or Path(name).name != name:
        raise ValueError(name)
    generate_into(ROOT/name, mode)


if __name__ == '__main__':
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument('variant')
    args.add_argument('--mode', choices=MODES, default='small13',
                      help='small13 and stream have verified images. block and direct13 are diagnostics.')
    opts = args.parse_args()
    generate(opts.variant, opts.mode)
