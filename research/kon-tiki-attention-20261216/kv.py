"""Generate a private TNG6 build with contiguous, variable-length KV bursts."""
import argparse
from pathlib import Path
import shutil
from build_host import one


def instrument(tb,dram):
    tb=one(tb,'wire [4:0] read_extra;', 'wire [7:0] read_extra;')
    tb=one(tb,'    task automatic check_kv(input integer n);','''    // Independent mapping by layer, position, component and coordinate.
    // The oracle file stays in CPU (logical address) order.
    function automatic integer slot(input integer layer, j);
        slot = 'h88000 + 131072*layer + (j/1024)*1024 +
               ((j/32)%4)*256 + ((j/128)%8)*32 + j%32;
    endfunction
    integer key_waits=0, value_waits=0, kv_commands=0, kv_beats=0, inflight=0;
    always @(posedge clk) if (resetn) begin
        if (model.tile_wait_memory) begin
            if (model.attention.load_values) value_waits<=value_waits+1;
            else key_waits<=key_waits+1;
        end
        if (model.tile_request && memory.state==memory.IDLE && !mem_complete) begin
            if (inflight!=0) $fatal(1,"early new tile");
            kv_commands<=kv_commands+1;
            inflight<=int'(read_extra)+1;
        end
        if (model.tile_request && mem_complete) begin
            if (inflight<=0) $fatal(1,"late tile word");
            inflight<=inflight-1;
            kv_beats<=kv_beats+1;
        end
    end
    task automatic check_kv(input integer n);''')
    tb=tb.replace("mem['h88000+131072*layer+j]","mem[slot(layer,j)]")
    tb=one(tb,'positions,total,matrix,attention,softmax,stalls,trit_groups);','''positions,total,matrix,attention,softmax,stalls,trit_groups);
        $display("kv commands=%0d beats=%0d key_wait=%0d value_wait=%0d",kv_commands,kv_beats,key_waits,value_waits);
        if (inflight!=0) $fatal(1,"incomplete tile");''')
    if dram:
        tb=one(tb,'if (idle_gap > max_gap)', '''if (idle_gap > 692) $fatal(1,"refresh overdue");
            if (idle_gap > max_gap)''')
    return tb


def bridge(d):
    p=d/'sdram_cdc.v'
    s=one(p.read_text(), 'input wire [4:0] read_extra,', 'input wire [7:0] read_extra,')
    s=one(s,'FILL = 3, WRITE = 4;', 'FILL = 3, WRITE = 4, TILE = 5;')
    s=one(s,'reg [1:0] command_following_lines;', '''reg [4:0] command_following_lines;
    reg [7:0] tile_left;
    // Keep host address order (position, K/V, head, coordinate). In the
    // reserved KV area, transpose each block of eight positions so that
    // all eight vectors for one K/V head occupy a single 256-word row.
    // Use this mapping for every command, including scalar CRC and writes.
    wire in_kv = command_address >= 21'h88000 && command_address < 21'h1c8000;
    wire [20:0] physical = {command_address[20:10],
        in_kv ? {command_address[6:5],command_address[9:7]} : command_address[9:5],
        command_address[4:0]};''')
    s=one(s,'reg [1:0] following_lines;','reg [4:0] following_lines;')
    s=one(s,'sdram_address <= command_address;', 'sdram_address <= physical;')
    s=one(s,"{1'b0,read_extra};", "{1'b0,read_extra[4:0]};")
    s=one(s,"{1'b0,read_extra} + 1'b1;", "{1'b0,read_extra[4:0]} + 1'b1;")
    s=one(s,'command_following_lines <= further_lines;', "command_following_lines <= {3'b0,further_lines};")
    s=one(s,'// At most four aligned lines (32 words) are in flight.',
          '// At most 32 aligned lines (256 words) are in flight.')
    s=one(s,'#(.WIDTH(32), .ADDRESS_BITS(5), .STREAM_READ(1))',
          '#(.WIDTH(32), .ADDRESS_BITS(8), .STREAM_READ(1))')
    s=one(s,'.pop(state == FILL || state == WRITE)', '.pop(state == FILL || state == WRITE || state == TILE)')
    s=one(s,'''                    state <= WRITE;
                end else begin''','''                    state <= WRITE;
                end else if (|read_extra[7:5]) begin
                    // This is a read-only stream. Do not tag its last line
                    // as logically contiguous with the first in the line cache.
                    command_address <= address;
                    command_following_lines <= read_extra[7:3];
                    tile_left <= read_extra;
                    write_command <= 0;
                    command_epoch <= !command_epoch;
                    state <= TILE;
`ifdef TANG_SIM
                    if (address < 21'h88000 || address >= 21'h1c8000 ||
                        address[9:7] != 0 || address[4:0] != 0 || read_extra[4:0] != 31)
                        $fatal(1,"invalid wide KV read");
`endif
                end else begin''')
    s=one(s,'            WRITE: if (fetched_valid) begin','''            TILE: if (fetched_valid) begin
                data_out <= fetched;
                complete <= 1;
                tile_left <= tile_left - 1'b1;
                if (tile_left == 0) state <= IDLE;
            end
            WRITE: if (fetched_valid) begin''')
    p.write_text(s)
    # End the current BL8 when refresh becomes due. sdram_request holds the
    # remaining command while the controller closes the row and refreshes.
    p=d/'sdram.v'
    p.write_text(one(p.read_text(),'!writing && next_read &&','!writing && next_read && refresh_due != 0 &&'))
    p=d/'tang_top.v'
    s=one(p.read_text(),'wire [4:0] model_read_extra;', 'wire [7:0] model_read_extra;')
    p.write_text(one(s,"model_busy ? model_read_extra : 5'd0", "model_busy ? model_read_extra : 8'd0"))
    p=d/'model.v'
    s=one(p.read_text(),'output wire [4:0] memory_read_extra,','output wire [7:0] memory_read_extra,')
    s=one(s,'    wire [20:0] tile_address;', '''    wire [20:0] tile_address;
    wire [2:0] tile_extra_rows;''')
    s=one(s,'.memory_address(tile_address),','.memory_address(tile_address), .extra_rows(tile_extra_rows),')
    s=one(s,"assign memory_read_extra = (norm_fetch || tile_request) ? 5'd31 : compact_fetch ? 5'd3 : matrix_reading ? extra_weight_words : 5'd0;",
          """assign memory_read_extra = {tile_request ? tile_extra_rows : 3'b0,
        (norm_fetch || tile_request) ? 5'd31 : compact_fetch ? 5'd3 : matrix_reading ? extra_weight_words : 5'd0};""")
    p.write_text(s)
    p=d/'attention.v'
    s=one(p.read_text(),'    output wire [20:0] memory_address,','''    output wire [20:0] memory_address,
    output wire [2:0] extra_rows,''')
    s=one(s,'    assign memory_request = loading;', '''    assign extra_rows = load_last;
    assign memory_request = loading;''')
    p.write_text(s)


def value_overlap(d):
    p=d/'attention.v'
    s=one(p.read_text(),'wire value_pass = state[VALUE_DOT]', 'wire value_pass = state[VALUE_WAIT] || state[VALUE_DOT]')
    s=one(s,'''                    else state <= state_bit(SOFTMAX);''','''                    else begin
                        // Softmax uses the scores and no longer needs K.
                        // Start filling the first V bank while it runs.
                        begin_pass(1);
                        state <= state_bit(SOFTMAX);
                    end''')
    s=one(s,'''            state[SOFTMAX]: if (soft_done) state <= state_bit(VALUE_START);
            state[VALUE_START]: begin_pass(1);''','''            state[SOFTMAX]: if (soft_done) state <= state_bit(VALUE_WAIT);''')
    s=one(s,'''                    else if (key == tile_last_key) begin
                        drain <= 0;
                        state <= state_bit(VALUE_DRAIN);''','''                    else if (key == tile_last_key) begin
                        // The next key touches the same output coordinate
                        // at least 32 issues later. The MACs can retire
                        // through VALUE_WAIT and the next probability read.
                        if (!final_tile) begin
                            tile_start <= tile_start + 10'd8;
                            final_tile <= tile_start[9:3] == before_final_tile;
                            read_bank <= !read_bank;
                            state <= state_bit(VALUE_WAIT);
                        end else begin
                            drain <= 0;
                            state <= state_bit(VALUE_DRAIN);
                        end''')
    s=one(s,'''                    if (!final_tile) begin
                        tile_start <= tile_start + 10'd8;
                        final_tile <= tile_start[9:3] == before_final_tile;
                        read_bank <= !read_bank;
                        state <= state_bit(VALUE_WAIT);
                    end
                    else begin
                        done <= 1;
                        state <= state_bit(IDLE);
                    end''','''                    done <= 1;
                    state <= state_bit(IDLE);''')
    p.write_text(s)


def twin(d):
    p=d/'attention.v'
    s=one(p.read_text(), '    reg [31:0] probabilities [0:3];\n','')
    s=one(s,'wire score_read = soft_read || state[VALUE_PROB_READ];',
          'wire score_read = soft_read || state[VALUE_PROB_READ] || state[VALUE_PROB_SAVE];')
    s=one(s,'''        if (value_operands) begin
            probability_operand[0] <= probabilities[{stream[1],1'b0}];
            probability_operand[1] <= probabilities[{stream[1],1'b1}];
        end''','''        // The even and odd scores are returned one cycle apart.
        // The odd score is captured on the first issue edge, before
        // mul_start_odd consumes it. Reuse this pair for 32 coordinates.
        if (state[VALUE_PROB_SAVE]) probability_operand[0] <= source_score;
        if (value_operands && coordinate==0) probability_operand[1] <= source_score;''')
    begin=s.index('            state[VALUE_PROB_READ]:')
    end=s.index('            state[VALUE_DRAIN]:',begin)
    s=one(s,s[begin:end],'''            state[VALUE_PROB_READ]: begin
                stream[0] <= 1;
                state <= state_bit(VALUE_PROB_SAVE);
            end
            state[VALUE_PROB_SAVE]: begin
                stream[0] <= 0;
                state <= state_bit(VALUE_DOT);
            end
            state[VALUE_DOT]: begin
                coordinate <= coordinate + 1'b1;
                if (coordinate == 31) begin
                    stream[1] <= pair && !stream[1];
                    if (pair && !stream[1]) state <= state_bit(VALUE_PROB_READ);
                    else if (key != tile_last_key) begin
                        key <= key + 1'b1;
                        state <= state_bit(VALUE_PROB_READ);
                    end else if (!final_tile) begin
                        tile_start <= tile_start + 10'd8;
                        final_tile <= tile_start[9:3] == before_final_tile;
                        read_bank <= !read_bank;
                        state <= state_bit(VALUE_WAIT);
                    end else begin
                        drain <= 0;
                        state <= state_bit(VALUE_DRAIN);
                    end
                end
            end
''')
    p.write_text(s)


def divide_ahead(d):
    p=d/'softmax.v'
    s=one(p.read_text(),'    output reg done,','''    output reg done,
    input wire next_division,
    output reg values_ready,''')
    s=one(s,'wire read_div = divide == DIV_READ && reduced[div_head] && !read_exp;',
          '''// Only the last head is still dividing at the end of softmax.
    // Let V consume its first normalized element and issue one more
    // division in each gap between successive key-vector products.
    wire read_div = divide == DIV_READ && reduced[div_head] && !read_exp &&
                    (!values_ready || next_division);''')
    s=one(s,'            reduced <= 0;', '''            reduced <= 0;
            values_ready <= 0;''')
    s=one(s,'                DIV_STORE: if (store_div) begin','''                DIV_STORE: if (store_div) begin
                    if (div_head == last_head) values_ready <= 1;''')
    p.write_text(s)
    p=d/'attention.v'
    s=one(p.read_text(),'VALUE_START=21','VALUE_DIV=21')
    s=one(s,'wire value_pass = state[VALUE_WAIT]','wire value_pass = state[VALUE_DIV] || state[VALUE_WAIT]')
    s=one(s,'    tang_softmax softmax (','''    wire values_ready;
    tang_softmax softmax (
        .next_division(state[VALUE_DIV]), .values_ready(values_ready),''')
    s=one(s,'state[SOFTMAX]: if (soft_done)', 'state[SOFTMAX]: if (values_ready)')
    s=one(s,'if (value_operands && coordinate==0) probability_operand[1] <= source_score;',
          'if (state[VALUE_DIV] || (value_operands && stream[1] && coordinate==0)) probability_operand[1] <= source_score;')
    s=one(s,'''            state[VALUE_PROB_SAVE]: begin
                stream[0] <= 0;
                state <= state_bit(VALUE_DOT);
            end''','''            state[VALUE_PROB_SAVE]: begin
                stream[0] <= 0;
                state <= state_bit(stream[1] ? VALUE_DOT : VALUE_DIV);
            end
            // Read the next numerator before the stream multiplier
            // takes the shared recoders. Includes the subnormal case.
            state[VALUE_DIV]: state <= state_bit(VALUE_DOT);''')
    s=one(s,'    task load_tile;', '''`ifdef TANG_SIM
    reg [10:0] normalized_count;
    always @(posedge clk) begin
        if (!resetn || start) normalized_count <= 0;
        else if (softmax.store_div && softmax.div_head == final_stream)
            normalized_count <= normalized_count + 1'b1;
        if (resetn && state[VALUE_PROB_READ] && normalized_count <= {1'b0,tile_position})
            $fatal(1,"V overtook a normalization");
        if (resetn && state[VALUE_DRAIN] && normalized_count != {1'b0,last_position}+1)
            $fatal(1,"incomplete normalized head");
        if (resetn && soft_read && (state[VALUE_PROB_READ] || state[VALUE_PROB_SAVE]))
            $fatal(1,"score read collision");
    end
`endif
    task load_tile;''')
    p.write_text(s)
    p=d/'fp32.v'
    s=one(p.read_text(),'if (stream_scan && scalar_load) $fatal(1,"concurrent FP32 operands");',
          '''if (stream_scan && (scalar_load || scalar_scan)) $fatal(1,"concurrent FP32 operands");
        if (stream_decode && scalar_decode) $fatal(1,"concurrent FP32 recode");''')
    p.write_text(s)


def generate(root,name,overlap=True,two_scores=False,ahead=False):
    src=root/'aligned'
    d=root/name
    if not name.startswith('kv-') or d.parent!=root:
        raise ValueError(name)
    d.mkdir(exist_ok=True)
    for glob in ('*.v','build.py','tang.cst','schedule.hex','exp2.hex','pack_outregs.py'):
        for path in src.glob(glob):
            shutil.copyfile(path,d/path.name)
    bridge(d)
    if overlap:
        value_overlap(d)
    if two_scores:
        assert overlap
        twin(d)
    if ahead:
        assert two_scores
        divide_ahead(d)
    return d


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    parser.add_argument('name')
    parser.add_argument('--bus-only',action='store_true')
    parser.add_argument('--two-scores',action='store_true')
    parser.add_argument('--ahead',action='store_true')
    args=parser.parse_args()
    generate(args.build.resolve(),args.name,not args.bus_only,args.two_scores,args.ahead)
