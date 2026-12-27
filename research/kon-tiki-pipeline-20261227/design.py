"""Derived Tang RTL for a streaming matrix writeback and activation pipeline."""
from pathlib import Path
import argparse
import shutil
import sys

HERE = Path(__file__).resolve().parent
PREV = HERE.parent / 'kon-tiki-softmax-20261226'
sys.path.insert(0, str(PREV))
from prepare import OLD, ROOT, ROW, one, generate


def overlap(out):
    # Commit each result directly from the adder. For a sequential row the
    # scale unit remains live across the boundary, just as between groups.
    scaler = out/'matrix_scale.v'
    t = one(scaler.read_text(), '    output reg release_group, active,', '''    input wire stream_row,
    output reg forward_row,
    output reg release_group, active,''')
    t = one(t, 'reg add_zero, add_final, retire_row;', 'reg add_zero, add_final, retire_row, add_stream;')
    t = one(t, 'add_final <= final_group;', '''add_final <= final_group && !stream_row;
            add_stream <= final_group && stream_row;''')
    t = one(t, 'if (add_start) retire_row <= add_final;', '''if (add_start) begin
            retire_row <= add_final;
            forward_row <= add_stream;
        end''')
    scaler.write_text(t)

    model = out/'model.v'
    t = model.read_text()
    t = one(t, '    wire norm_write;', '''    wire norm_write;
    reg streamed_write;
    reg [LANE_BITS-1:0] streamed_lane;
    wire [LANE_BITS-1:0] scratch_lane = streamed_write ? streamed_lane : lane;''')
    t = one(t, "VECTOR_ADDR_BITS'({lane,compact_address})", "VECTOR_ADDR_BITS'({scratch_lane,compact_address})")
    t = one(t, 'if (state[WRITE_RAM] || silu_write_pending || norm_write)',
            'if (state[WRITE_RAM] || silu_write_pending || norm_write || streamed_write)')
    t = one(t, '    wire begin_matrix_scale =', '''    reg buffer_q4;
    wire sequential_row = !classifier && !last_row && (compact_matrix || buffer_q4);
    wire forward_row;
    reg [11:0] retiring_address;
    wire begin_matrix_scale =''')
    t = one(t, '''    reg ahead, buffer_q4;
    wire sequential_row = !classifier && !last_row && (compact_matrix || buffer_q4);''', '    reg ahead;')
    t = one(t, '.release_group(scale_release),', '''.stream_row(sequential_row), .forward_row(forward_row),
        .release_group(scale_release),''')
    t = one(t, '    wire hash_start = state[MATRIX_ADVANCE] && last_group && !matrix_nonfinite;', '''    wire stream_result = scale_accumulated && forward_row;
    wire stream_exception = streamed_write && (&write_value[30:23]);
    wire hash_start = streamed_write || (state[MATRIX_ADVANCE] && last_group && !matrix_nonfinite);
    // The address is stable until the next final group. At least four
    // groups separate rows on the 128/384-wide compact schedule.
    always @(posedge clk) begin
        streamed_write <= resetn && stream_result;
        if (stream_result) streamed_lane <= scale_accumulated_lane;
        if (state[MATRIX_SCALE_WAIT] && last_group && scale_release)
            retiring_address <= destination + row[11:0];
    end
`ifdef TANG_SIM
    always @(posedge clk) if (resetn) begin
        if (streamed_write && (state[WRITE_RAM] || silu_write_pending || norm_write))
            $fatal(1,"matrix write collision");
        if (stream_result && (classifier || state[MATRIX_ADVANCE] || !matrix_scaling))
            $fatal(1,"unexpected streamed result");
        if (stream_result && retiring_address !== destination + row[11:0] - 12'd1)
            $fatal(1,"matrix address at retirement");
    end
`endif''')
    t = one(t, '''            if (hash_start) begin
                hash_input <= lane_checksums[lane] ^ matrix_value;
                hash_input_lane <= lane;
            end''', '''            if (stream_result) begin
                ram_address <= retiring_address;
                write_value <= add_value;
            end
            if (hash_start) begin
                hash_input <= lane_checksums[scratch_lane] ^ (streamed_write ? write_value : matrix_value);
                hash_input_lane <= scratch_lane;
            end''')
    t = one(t, '''                    if (last_group) begin
                        if (scale_done) state <= state_bit(MATRIX_ADVANCE);''',
            '''                    if (last_group && sequential_row) begin
                        if (scale_release) begin
                            row <= row+1'b1;
                            group_number <= 0;
                            state <= state_bit(MATRIX_STREAM);
                        end
                    end else if (last_group) begin
                        if (scale_done) state <= state_bit(MATRIX_ADVANCE);''')
    t = one(t, '''                default: finish(4);
            endcase
        end
    end
endmodule''', '''                default: finish(4);
            endcase
            if (stream_exception) finish(6);
        end
    end
endmodule''')
    model.write_text(t)


def quantize(out):
    p = out/'model.v'
    t = p.read_text()
    t = one(t, 'TRIT_THRESHOLD=131;', 'TRIT_THRESHOLD=131, TRIT_READ=132, TRIT_DRAIN=133;')
    t = one(t, 'STATE_COUNT = TRIT_THRESHOLD + 1;', 'STATE_COUNT = TRIT_DRAIN + 1;')
    t = one(t, '    wire [31:0] group_max = magnitude_is_larger ? magnitude : max_value;',
            '''    // Scan a complete activation group with one scratch read per clock.
    // Alternate even/odd maxima to give the comparator two pipeline stages.
    // Three edges separate a request from vector_word. Every group seeds
    // both accumulators anew, including the first group after a rewind.
    wire scan_max = state[QUANT_MAX_READ];
    wire scan_trit = state[TRIT_READ];
    reg [4:0] scan_index, scan_tail;
    reg [3:0] max_pipe, trit_pipe;
    reg [30:0] max_odd, max_even, max_operand;
    reg take_operand;
    wire [31:0] group_max = magnitude_is_larger ? {1'b0,max_odd} : max_value;
    always @(posedge clk) begin
        scan_index <= resetn && (scan_max || scan_trit) ? scan_index + 1'b1 : 0;
        scan_tail <= resetn ? {scan_tail[3:0],(scan_max || scan_trit) && (&scan_index)} : 0;
        max_pipe <= resetn ? {max_pipe[2:0],scan_max} : 0;
        trit_pipe <= resetn ? {trit_pipe[2:0],scan_trit} : 0;
        if (scan_max && scan_index == 0) begin
            max_odd <= 0;
            max_even <= 0;
        end else begin
            if (max_pipe[2]) begin
                take_operand <= magnitude[30:0] > max_odd;
                max_operand <= magnitude[30:0];
            end
            if (max_pipe[2] || max_pipe[3]) max_even <= max_odd;
            if (max_pipe[3]) max_odd <= take_operand ? max_operand : max_even;
        end
    end
`ifdef TANG_SIM
    reg [30:0] linear_max;
    reg [63:0] checked_trits;
    always @(posedge clk) if (resetn) begin
        if (scan_max && scan_index == 0) linear_max <= 0;
        if (max_pipe[2] && magnitude[30:0] > linear_max) linear_max <= magnitude[30:0];
        if (state[QUANT_MAX_COMMIT] && group_max !== {1'b0,linear_max})
            $fatal(1,"activation maximum");
        if (trit_pipe[2])
            checked_trits <= {vector_word[31] && magnitude!=0 && magnitude>=factor,
                              magnitude!=0 && magnitude>=factor,checked_trits[63:2]};
        if (activation_write && trit_matrix && activation_write_data !== checked_trits)
            $fatal(1,"packed activation");
    end
`endif''')
    a = t.index('                state[QUANT_MAX_READ]:')
    b = t.index('                state[QUANT_SCALE]:', a)
    t = t[:a]+'''                state[QUANT_MAX_READ], state[TRIT_READ]: begin
                    ram_address <= source + group_offset + {7'b0,scan_index};
                    if (&scan_index)
                        state <= state_bit(scan_max ? QUANT_MAX_UPDATE : TRIT_DRAIN);
                end
                state[QUANT_MAX_UPDATE]: if (scan_tail[4]) begin
                    max_value <= {1'b0,max_even};
                    magnitude_is_larger <= max_odd > max_even;
                    state <= state_bit(QUANT_MAX_COMMIT);
                end
                state[QUANT_MAX_COMMIT]: begin
                    if (trit_matrix) begin
                        trit_operand <= group_max[30:0];
                        state <= state_bit(QUANT_SCALE);
                    end else calculate(FDIV,group_max,32'h42fe0000,QUANT_SCALE);
                end
''' + t[b:]
    t = one(t, '''                    factor <= {1'b0,trit_half};
                    state <= state_bit(QUANT_READ);
                end''', '''                    factor <= {1'b0,trit_half};
                    // The common group commit sees one packed word of 32 trits.
                    i <= 31;
                    state <= state_bit(TRIT_READ);
                end
                state[TRIT_DRAIN]: if (scan_tail[2]) state <= state_bit(QUANT_STORE);''')
    t = one(t, '''                state[QUANT_DIVIDE]: if (trit_matrix) begin
                    trit_nonzero <= magnitude != 0 && magnitude >= factor;
                    quant_negative <= vector_word[31];
                    state <= state_bit(QUANT_STORE);
                end else calculate''', '''                state[QUANT_DIVIDE]: calculate''')
    t = one(t, '''            if (stream_result) begin
                ram_address''', '''            if (trit_pipe[2]) begin
                trit_nonzero <= magnitude != 0 && magnitude >= factor;
                quant_negative <= vector_word[31];
            end
            if (stream_result) begin
                ram_address''')
    t = one(t, '''            if (state[QUANT_STORE]) begin
                packed_trits <= {quant_negative && trit_nonzero,trit_nonzero,packed_trits[63:2]};''',
            '''            if (trit_pipe[3])
                packed_trits <= {quant_negative && trit_nonzero,trit_nonzero,packed_trits[63:2]};
            if (state[QUANT_STORE]) begin''')
    p.write_text(t)


def residual(out):
    p = out/'model.v'
    t = p.read_text()
    t = one(t, 'TRIT_DRAIN=133;', '''TRIT_DRAIN=133,
        RES_A=134, RES_B=135, RES_GAP=136, RES_DRAIN=137;''')
    t = one(t, 'STATE_COUNT = TRIT_DRAIN + 1;', 'STATE_COUNT = RES_DRAIN + 1;')
    t = one(t, '    wire norm_write;', '''    // A compact residual uses disjoint scratch regions [0,127] and
    // [640,767]. Issue both reads then use the third slot for an older
    // write. Keep the original scalar path for other layouts.
    reg residual_shape;
    reg [14:0] res;
    reg [6:0] res_in, res_out;
    wire res_add = res[3];
    wire res_write = res[14];
    always @(posedge clk) begin
        if (state[INSTRUCTION_WORD] && field == 3)
            residual_shape <= source == 640 && destination == 0 && ext_word[11:0] == 128;
        res <= resetn ? {res[13:0],state[RES_A]} : 0;
        if (state[EXECUTE]) begin
            res_in <= 0;
            res_out <= 0;
        end else begin
            if (state[RES_B]) res_in <= res_in + 1'b1;
            if (res_write) res_out <= res_out + 1'b1;
        end
    end
`ifdef TANG_SIM
    always @(posedge clk) if (resetn) begin
        if (res[12] && !add_complete) $fatal(1,"late residual");
        if (res[13] && (state[RES_A] || state[RES_B])) $fatal(1,"residual scratch conflict");
        if (res_add && (silu_sum || rot_sum || norm_sum || tile_add || scale_add))
            $fatal(1,"residual adder conflict");
        if (res_write && ram_address != res_out) $fatal(1,"residual scratch address");
    end
`endif
    wire norm_write;''')
    t = one(t, '|| norm_write || streamed_write)', '|| norm_write || streamed_write || res_write)')
    t = one(t, '.add_start(rot_sum ||', '.add_start(res_add || rot_sum ||')
    t = one(t, '.add_a(silu_sum ? ONE :', '.add_a(res_add ? first_operand : silu_sum ? ONE :')
    t = one(t, '.add_b(silu_sum ? exp_value :', '.add_b(res_add ? vector_word : silu_sum ? exp_value :')
    t = one(t, '            if (norm_store) ram_address', '''            if (res[2]) first_operand <= vector_word;
            if (res[12]) write_value <= add_value;
            if (res[13]) ram_address <= {5'd0,res_out};
            if (norm_store) ram_address''')
    t = one(t, '7: state <= state_bit(ADD_READ);', '7: state <= state_bit(residual_shape ? RES_A : ADD_READ);')
    t = one(t, '                state[ADD_READ]: read_pair', '''                state[RES_A]: begin
                    ram_address <= {5'd0,res_in};
                    state <= state_bit(RES_B);
                end
                state[RES_B]: begin
                    ram_address <= {5'd5,res_in};
                    state <= state_bit((&res_in) ? RES_DRAIN : RES_GAP);
                end
                state[RES_GAP]: state <= state_bit(RES_A);
                state[RES_DRAIN]: if (res_write && (&res_out)) state <= state_bit(ADVANCE_POSITION);
                state[ADD_READ]: read_pair''')
    p.write_text(t)


def compact_prefetch(out):
    p = out/'model.v'
    t = one(p.read_text(), '.more_blocks(!last_row || matrix_activation_index[5:2] != final_group[3:0]),',
            '.more_blocks(!last_row || matrix_activation_index[5:3] != final_group[3:1]),')
    p.write_text(t)
    p = out/'trit_block_reader.v'
    t = p.read_text()
    a = t.index('    // The ROM output')
    b = t.index('    assign scale =',a)
    t = t[:a]+'''    // Consuming the first group frees the decoder immediately. Hold the
    // upper group separately across the memory transaction for the next pair.
    reg [63:0] upper;
    reg [11:0] upper_offset;
    reg upper_valid;
    assign available = second ? upper_valid : block_valid;
    assign weights = second ? upper : first_three_words[63:0];
    wire [11:0] offset = second ? upper_offset : scale_offsets[11:0];
''' + t[b:]
    t = one(t, '            beat <= 0;', '''            beat <= 0;
            upper_valid <= 0;''')
    t = one(t, '''            if (take && second) begin
                block_valid <= 0;''', '''            if (take && second) upper_valid <= 0;
            if (take && !second) begin
                upper <= {decoded[7:0],first_three_words[119:64]};
                upper_offset <= scale_offsets[23:12];
                upper_valid <= 1;
                block_valid <= 0;''')
    t = one(t, 'endmodule', '''`ifdef TANG_SIM
    always @(posedge clk) if (resetn) begin
        if (take && !available) $fatal(1,"trit underflow");
        if (take && !second && upper_valid) $fatal(1,"trit upper overwritten");
        if (matrix_start && (block_valid || upper_valid || fetch)) $fatal(1,"extra trit block");
    end
`endif
endmodule''')
    p.write_text(t)


def store_pairs(out, share_pack=True):
    p = out/'trit_block_reader.v'
    t = p.read_text()
    t = one(t, '    reg [119:0] first_three_words;', '''    // Four decoder returns (40,40,40,8 useful bits) make two groups.
    // Alternate pages so group two survives early fetch of the next pair.
    // Split adjacent 32-bit words across two independent synchronous RAMs.
    (* ram_style="block" *) reg [31:0] lower [0:3];
    (* ram_style="block" *) reg [31:0] higher [0:3];
    reg [31:0] lo, hi;
    reg [23:0] tail;
    reg [1:0] read_group;
    reg write_page, changing;
    always @(posedge clk) begin
        changing <= resetn && take;
        if (!resetn || matrix_start) begin
            write_page <= 0;
            read_group <= 0;
        end else begin
            if (decoded_valid && decoded_beat == 3) write_page <= !write_page;
            if (take) read_group <= read_group + 1'b1;
        end
        if (decoded_valid) tail <= decoded[39:16];
        if (decoded_valid && !decoded_beat[0])
            lower[{write_page,decoded_beat[1]}] <= decoded_beat[1] ?
                {decoded[15:0],tail[23:8]} : decoded[31:0];
        if (decoded_valid && decoded_beat[0])
            higher[{write_page,decoded_beat[1]}] <= decoded_beat[1] ?
                {decoded[7:0],tail} : {decoded[23:0],tail[23:16]};
        lo <= lower[read_group];
        hi <= higher[read_group];
    end
`ifdef TANG_SIM
    always @(posedge clk) if (resetn && take) begin
        if (second != read_group[0]) $fatal(1,"group order");
        if (decoded_valid && read_group[1] == write_page) $fatal(1,"trit page collision");
    end
`endif''')
    t = one(t, '    reg [63:0] upper;\n', '')
    t = one(t, 'assign available = second ? upper_valid : block_valid;',
            'assign available = !changing && (second ? upper_valid : block_valid);')
    t = one(t, 'assign weights = second ? upper : first_three_words[63:0];', 'assign weights = {hi,lo};')
    t = one(t, '''        if (decoded_valid && decoded_beat != 3)
            first_three_words <= {decoded,first_three_words[119:40]};
''', '')
    t = one(t, '                upper <= {decoded[7:0],first_three_words[119:64]};\n', '')
    p.write_text(t)

    if not share_pack:
        return
    p = out/'model.v'
    t = p.read_text()
    t = one(t, '        reg [63:0] packed_trits;\n', '')
    t = one(t, '        reg write_word, write_trits;', '        reg write_word;')
    t = one(t, '''            if (trit_pipe[3])
                packed_trits <= {quant_negative && trit_nonzero,trit_nonzero,packed_trits[63:2]};
''', '')
    t = one(t, '                write_trits <= ternary_matrix;\n', '')
    t = one(t, 'assign activation_write_data = write_trits ? packed_trits : pack;',
            'assign activation_write_data = pack;')
    t = one(t, '''                state[QUANT_STORE]: begin
                    pack <= pack_next;''', '''                state[QUANT_STORE]: begin
                    if (!trit_matrix) pack <= pack_next;''')
    t = one(t, '            if (trit_pipe[2]) begin', '''            if (trit_pipe[3])
                pack <= {quant_negative && trit_nonzero,trit_nonzero,pack[63:2]};
            if (trit_pipe[2]) begin''')
    p.write_text(t)


def share_crc(out):
    """Requests, range checks and replies never overlap on the half duplex link."""
    p = out/'link.v'
    t = one(p.read_text(), 'address, receive_crc, transmit_crc, memory_crc;', 'address, running_crc;')
    t = one(t, 'REPLY_SELECT = 27;', 'REPLY_SELECT = 27, RANGE_BYTE1 = 28, RANGE_BYTE2 = 29;')
    t = one(t, 'reg [15:0] range_high;', 'reg [23:0] range_high;')
    a = t.index('    // A rejected sync')
    b = t.index('    wire aligned_address', a)
    t = t[:a]+'''    // Reset the transmit CRC at REPLY_END: capture_reply samples
    // the final memory CRC on this same edge. Range reads cost two
    // extra clocks per word only during the explicit CRC command.
    wire crc_rx = (state == HEADER || state == PAYLOAD) && byte_ready;
    wire crc_tx = state == SEND && tx_valid && byte_in_crc;
    wire crc_mem = (state == CHECK_RANGE && memory_complete) ||
        state == RANGE_BYTE1 || state == RANGE_BYTE2 || state == CHECK_RANGE_HIGH;
    wire [7:0] crc_in = state == SEND ? serial_output :
        state == CHECK_RANGE ? memory_result[7:0] :
        (state == HEADER || state == PAYLOAD) ? byte_in : range_high[7:0];
    always @(posedge clk) begin
        if (state == SYNC || state == COMMAND || state == REPLY_END)
            running_crc <= 32'hffffffff;
        else if (crc_rx || crc_tx || crc_mem)
            running_crc <= crc_byte(running_crc, crc_in);
    end
''' + t[b:]
    for name in ('receive_crc', 'memory_crc', 'transmit_crc'):
        t = one(t, '~'+name, '~running_crc')
    t = one(t, "                    memory_crc <= 32'hffffffff;\n", '')
    t = one(t, "                    transmit_crc <= 32'hffffffff;\n", '')
    t = one(t, '                    if (byte_in_crc) transmit_crc <= crc_byte(transmit_crc, serial_output);\n', '')
    a = t.index('                    memory_crc <= range_crc;')
    b = t.index('                    if (range_words == 1)', a)
    t = t[:a]+'''                    range_high <= memory_result[31:8];
                    state <= RANGE_BYTE1;
                end
                RANGE_BYTE1, RANGE_BYTE2: begin
                    range_high <= {8'b0,range_high[23:8]};
                    state <= state == RANGE_BYTE1 ? RANGE_BYTE2 : CHECK_RANGE_HIGH;
                end
                CHECK_RANGE_HIGH: begin
''' + t[b:]
    p.write_text(t)


MODES = ('lean', 'link')


def create(name, mode):
    if not name.startswith('kv-flow-block-') or Path(name).name != name:
        raise ValueError(name)
    generate_into(ROOT/name, mode)


def generate_into(out, mode):
    if mode not in MODES:
        raise ValueError(mode)
    if not (ROOT/ROW).exists():
        generate()
    shutil.copytree(ROOT/ROW, out)
    overlap(out)
    if mode == 'link':
        quantize(out)
        residual(out)
    compact_prefetch(out)
    store_pairs(out, share_pack=mode == 'link')
    if mode == 'link':
        share_crc(out)


if __name__ == '__main__':
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument('name')
    args.add_argument('--mode', default='lean', choices=MODES)
    opts = args.parse_args()
    create(opts.name, opts.mode)
