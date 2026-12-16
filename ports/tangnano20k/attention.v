// Attention for one KV head and its two query heads, at one or two consecutive
// query positions. The two heads have separate FP32 MACs fed by one KV read.
// Each accumulation follows scalar order. Scores, exponents and normalized
// probabilities share the same RAM.
module tang_attention (
    input wire clk, resetn, start,
    input wire [20:0] key_base,
    input wire [9:0] first_position,
    input wire pair,
    input wire query_write,
    input wire [6:0] query_index,
    input wire [31:0] query_data,
    input wire result_read,
    input wire [6:0] result_index,
    output wire [31:0] result,
    output reg done,
    output wire profile_softmax, profile_wait_memory,

    output wire memory_request, memory_burst,
    output wire [20:0] memory_address,
    input wire memory_complete,
    input wire [31:0] memory_data,

    output wire scalar_start,
    output wire [2:0] scalar_operation,
    output wire [31:0] scalar_a, scalar_b,
    input wire scalar_complete,
    input wire [31:0] scalar_value,
    output wire exp_start,
    output wire [31:0] exp_input,
    input wire exp_complete,
    input wire [31:0] exp_value,

    output reg mul_start,
    output wire [31:0] mul_a,
    output reg [31:0] mul_b,
    input wire mul_complete,
    input wire [31:0] mul_value,
    input wire [32:0] mul_registered_b,
    output wire add_start, add_subtract,
    output wire [31:0] add_a, add_b,
    input wire add_complete,
    input wire [31:0] add_value
);
    localparam IDLE=0, KEY_WAIT=1, KEY_DOT=2, KEY_DRAIN=3, SCORE_SCALE=4, SCORE_DRAIN=5, SOFTMAX=6,
               VALUE_WAIT=15, VALUE_PROB_READ=16, VALUE_PROB_SAVE=17, VALUE_DOT=18, VALUE_DRAIN=19,
               PASS_START=20, VALUE_START=21, KEY_GAP=22;
    localparam [31:0] INV_SQRT_32=32'h3e3504f3, NEG_MAX=32'hff7fffff;

    localparam STATE_COUNT = KEY_GAP + 1;
    reg [STATE_COUNT-1:0] state;
    function [STATE_COUNT-1:0] state_bit;
        input [4:0] index;
        begin state_bit = {{(STATE_COUNT-1){1'b0}},1'b1} << index; end
    endfunction
    reg [1:0] stream;
    reg [2:0] key;
    reg [4:0] coordinate;
    reg [9:0] tile_start;
    reg [4:0] drain;
    reg read_bank, load_bank, loading, tile_ready, load_values;
    reg [13:0] load_row;
    reg [2:0] load_key, load_last;
    reg [4:0] load_coordinate;
    reg maximum_sign [0:3];
    reg [31:0] probabilities [0:3];
    wire [1:0] final_stream = pair ? 2'd3 : 2'd1;
    reg [9:0] second_position;
    wire [9:0] last_position = pair ? second_position : first_position;
    wire [9:0] tile_position = tile_start | {7'b0,key};
    reg final_tile;
    reg [6:0] before_final_tile;
    reg [1:0] tile_in_context;
    reg [2:0] first_key_limit, second_key_limit;
    wire position_valid = stream[1] ? tile_in_context[1] && key <= second_key_limit :
                                      tile_in_context[0] && key <= first_key_limit;
    wire [2:0] tile_last_key = pair ? second_key_limit : first_key_limit;

    // The wait state gives us a cycle to prepare the bounds for the next
    // tile. Only the three-bit key comparison is needed on the issue path.
    always @(posedge clk) begin
        tile_in_context[0] <= tile_start[9:3] <= first_position[9:3];
        tile_in_context[1] <= tile_start[9:3] <= second_position[9:3];
        first_key_limit <= tile_start[9:3] == first_position[9:3] ? first_position[2:0] : 3'd7;
        second_key_limit <= tile_start[9:3] == second_position[9:3] ? second_position[2:0] : 3'd7;
    end

    wire dot_pass = state[KEY_DOT] || state[KEY_GAP] || state[KEY_DRAIN];
    wire score_pass = state[SCORE_SCALE] || state[SCORE_DRAIN];
    wire value_pass = state[VALUE_DOT] || state[VALUE_PROB_READ] ||
                      state[VALUE_PROB_SAVE] || state[VALUE_DRAIN];

    (* ram_style="block" *) reg [31:0] kv_tile [0:511];
    (* ram_style="block" *) reg [31:0] scores [0:4095];
    reg [31:0] source_score;
    wire [31:0] accumulated [0:1];
    reg result_head;
    assign result = accumulated[result_head];
    assign profile_softmax = state[SOFTMAX];
    assign profile_wait_memory = (state[KEY_WAIT] || state[VALUE_WAIT]) && !tile_ready;
    assign memory_request = loading;
    assign memory_burst = loading && load_coordinate[2:0] == 0;
    assign memory_address = {load_row,load_values,key_base[5],load_coordinate};

    wire key_operands = state[KEY_DOT];
    wire scale_operands = state[SCORE_SCALE];
    wire value_operands = state[VALUE_DOT];
    wire issue_product = position_valid && (key_operands || scale_operands || value_operands);
    // RAM can read operands on masked positions as well. Only the DSP
    // launch needs the causal mask, so keep it off the RAM enable paths.
    wire first_add = key_operands ? coordinate == 0 : tile_position == 0;
    wire [5:0] dot_index = {2'b0,key,stream[1]};
    wire [5:0] value_index = {stream[1],coordinate};
    // The MAC lanes use the same bank address. Scale tags also carry the
    // head bit because scaled scores are written to a single RAM.
    wire [6:0] issue_index = scale_operands ? {dot_index,stream[0]} :
                             {1'b0,(value_operands ? value_index : dot_index)};
    reg [6:0] product_index;
    reg product_first;
    wire [31:0] query_operand [0:1];
    reg [31:0] probability_operand [0:1];
    reg value_operand, scale_operand;
    reg scale_head, mul_start_odd;
    // The shared streaming multiplier has nine stages. The model's adder
    // has eight stages plus the input register in tang_fp32.
    reg [7:0] mul_tags [0:8];
    reg [5:0] add_tags [0:8];
    reg [5:0] add_index;
    reg add_first, mac_add_start;
    reg [31:0] mac_add_b, mac_add_b_odd;
    wire [31:0] mul_value_odd, add_value_odd;
    wire add_complete_odd;
    wire read_accum = (dot_pass || value_pass) && mul_complete;
    wire [5:0] read_accum_index = read_accum ? mul_tags[8][5:0] :
                                  scale_operands ? dot_index : {result_index[6],result_index[4:0]};
    wire [11:0] scale_index = {mul_tags[8][1:0],tile_start[9:3],mul_tags[8][4:2]};
    wire [11:0] value_probability_index = {stream,tile_position};
    wire soft_read, soft_write, soft_done, soft_add;
    wire [11:0] soft_read_index, soft_write_index;
    wire [31:0] soft_score, soft_add_a, soft_add_b;
    wire [1:0] maximum_head;
    wire score_read = soft_read || state[VALUE_PROB_READ];
    wire [11:0] score_read_index = soft_read ? soft_read_index : value_probability_index;

    // Convert IEEE-754 magnitude ordering to an unsigned comparison, treating
    // both signs of zero as equal. This is the same comparison as the sequencer.
    function [31:0] ordered;
        input [31:0] value;
        ordered = value[30:0] == 0 ? 32'h80000000 : value[31] ? ~value : value ^ 32'h80000000;
    endfunction
    reg compare_score;
    reg [1:0] compare_stream;
    reg compare_sign;
    reg [31:0] compare_key;
    reg commit_score;
    reg [1:0] commit_stream;
    reg commit_sign;
    reg [31:0] commit_key;
    reg [31:0] maximum_key [0:3];
    // The ordering key already stores the entire magnitude. Retain the
    // original sign separately so tied positive and negative zero round-trip.
    wire [31:0] softmax_key = maximum_key[maximum_head];
    wire [31:0] softmax_maximum = {maximum_sign[maximum_head],
                                  softmax_key[30:0] ^ {31{!softmax_key[31]}}};
    wire [31:0] previous_maximum = maximum_key[compare_stream];
    reg high_greater, high_equal, low_greater;

    wire store_score = score_pass && mul_complete;
    wire [11:0] score_write_index = store_score ? scale_index : soft_write_index;
    assign add_start = mac_add_start || soft_add;
    assign add_a = soft_add ? soft_add_a : add_first ? 32'b0 : accumulated[0];
    assign add_b = soft_add ? soft_add_b : mac_add_b;
    assign scalar_operation = 3'd3; // FP32 divide
    assign scalar_a = source_score;

    tang_softmax softmax (
        .clk(clk), .resetn(resetn), .start(state[SCORE_DRAIN] && drain == 11 && final_tile),
        .first_position(first_position), .second_position(second_position), .last_head(final_stream),
        .done(soft_done), .maximum_head(maximum_head), .maximum(softmax_maximum),
        .read_score(soft_read), .read_index(soft_read_index), .score(source_score),
        .write_score(soft_write), .write_index(soft_write_index), .written_score(soft_score),
        .add_start(soft_add), .add_subtract(add_subtract), .add_a(soft_add_a), .add_b(soft_add_b),
        .add_complete(add_complete), .add_value(add_value),
        .exp_start(exp_start), .exp_input(exp_input), .exp_complete(exp_complete), .exp_value(exp_value),
        .div_start(scalar_start), .div_denominator(scalar_b), .div_complete(scalar_complete), .div_value(scalar_value)
    );

    tang_fp_attention_lane odd_head (
        .clk(clk), .resetn(resetn), .mul_start(mul_start_odd),
        .mul_a(value_operand ? probability_operand[1] : query_operand[1]),
        .mul_registered_b(mul_registered_b), .mul_value(mul_value_odd),
        .add_start(mac_add_start), .add_a(add_first ? 32'b0 : accumulated[1]), .add_b(mac_add_b_odd),
        .add_complete(add_complete_odd), .add_value(add_value_odd)
    );

    genvar lane;
    generate for (lane=0; lane<2; lane=lane+1) begin: head_ram
        (* ram_style="block" *) reg [31:0] queries [0:63];
        (* ram_style="block" *) reg [31:0] accumulators [0:63];
        reg [31:0] query_word, accum_word;
        wire write_accum = lane == 0 ? add_complete : add_complete_odd;
        wire [31:0] written_accum = lane == 0 ? add_value : add_value_odd;
        assign query_operand[lane] = query_word;
        assign accumulated[lane] = accum_word;
        always @(posedge clk) begin
            if (query_write && query_index[5] == (lane == 1))
                queries[{query_index[6],query_index[4:0]}] <= query_data;
            if (key_operands) query_word <= queries[value_index];
            if (read_accum || scale_operands || result_read)
                accum_word <= accumulators[read_accum_index];
            if ((dot_pass || value_pass) && write_accum)
                accumulators[add_tags[8]] <= written_accum;
        end
    end endgenerate

    integer p;
    always @(posedge clk) begin
        if (loading && memory_complete) kv_tile[{load_bank,load_key,load_coordinate}] <= memory_data;
        if (score_read) source_score <= scores[score_read_index];
        if (store_score || soft_write)
            scores[score_write_index] <= store_score ? mul_value : soft_score;

        if (result_read) result_head <= result_index[5];
        mul_start <= resetn && issue_product;
        mul_start_odd <= resetn && issue_product && !scale_operands;
        if (issue_product) begin
            product_index <= issue_index;
            product_first <= first_add;
        end
        if (value_operands) begin
            probability_operand[0] <= probabilities[{stream[1],1'b0}];
            probability_operand[1] <= probabilities[{stream[1],1'b1}];
        end
        if (key_operands || value_operands)
            mul_b <= kv_tile[{read_bank,key,coordinate}];
        if (scale_operands) begin
            mul_b <= INV_SQRT_32;
            scale_head <= stream[0];
        end
        value_operand <= value_operands;
        scale_operand <= scale_operands;

        mul_tags[0] <= {product_first,product_index};
        for (p=1; p<9; p=p+1) mul_tags[p] <= mul_tags[p-1];
        mac_add_start <= resetn && read_accum;
        if (read_accum) begin
            add_first <= mul_tags[8][7];
            add_index <= mul_tags[8][5:0];
            mac_add_b <= mul_value;
            mac_add_b_odd <= mul_value_odd;
        end
        add_tags[0] <= add_index;
        // The MAC launch and operand are registered. Carry the same tag.
        for (p=1; p<9; p=p+1) add_tags[p] <= add_tags[p-1];

        compare_score <= resetn && store_score;
        if (store_score) begin
            compare_stream <= mul_tags[8][1:0];
            compare_sign <= mul_value[31];
            compare_key <= ordered(mul_value);
        end
        commit_score <= resetn && compare_score;
        if (compare_score) begin
            commit_stream <= compare_stream;
            commit_sign <= compare_sign;
            commit_key <= compare_key;
        end
        high_greater <= compare_key[31:16] > previous_maximum[31:16];
        high_equal <= compare_key[31:16] == previous_maximum[31:16];
        low_greater <= compare_key[15:0] > previous_maximum[15:0];
    end
    genvar h;
    generate for (h=0; h<4; h=h+1) begin: reduce_max
        always @(posedge clk) begin
            if (state[IDLE] && start) begin
                maximum_sign[h] <= NEG_MAX[31];
                maximum_key[h] <= ordered(NEG_MAX);
            end else if (commit_score && commit_stream == h &&
                         (high_greater || (high_equal && low_greater))) begin
                maximum_sign[h] <= commit_sign;
                maximum_key[h] <= commit_key;
            end
        end
    end endgenerate

    // On a scale issue, the RAM output itself is the first multiplier input.
    // Otherwise use the registered Q coordinate or normalized probability.
    assign mul_a = scale_operand ? accumulated[scale_head] :
                   value_operand ? probability_operand[0] : query_operand[0];

    task load_tile;
        input [2:0] last_key;
        input bank;
        begin
            load_bank <= bank;
            load_key <= 0;
            load_coordinate <= 0;
            load_last <= last_key;
            loading <= 1;
            tile_ready <= 0;
        end
    endtask

    task begin_pass;
        input for_value;
        begin
            load_row <= key_base[20:7];
            final_tile <= last_position[9:3] == 0;
            load_values <= for_value;
            load_tile(last_position[9:3] == 0 ? last_position[2:0] : 3'd7,0);
            tile_start <= 0;
            read_bank <= 0;
            state <= state_bit(for_value ? VALUE_WAIT : KEY_WAIT);
        end
    endtask

    always @(posedge clk) begin
        done <= 0;
        if (!resetn) begin
            state <= state_bit(IDLE);
            loading <= 0;
            tile_ready <= 0;
        end else begin
            if (loading && memory_complete) begin
                load_coordinate <= load_coordinate + 1'b1;
                if (load_coordinate == 31) begin
                    load_row <= load_row + 1'b1;
                    load_key <= load_key + 1'b1;
                    if (load_key == load_last) begin
                        loading <= 0;
                        tile_ready <= 1;
                    end
                end
            end
            (* parallel_case *) case (1'b1)
            state[IDLE]: if (start) begin
                second_position <= first_position + 10'd1;
                state <= state_bit(PASS_START);
            end
            state[PASS_START]: begin
                before_final_tile <= last_position[9:3] - 1'b1;
                begin_pass(0);
            end
            state[KEY_WAIT], state[VALUE_WAIT]: if (tile_ready) begin
                key <= 0;
                coordinate <= 0;
                stream <= 0;
                state <= state_bit(state[KEY_WAIT] ? KEY_DOT : VALUE_PROB_READ);
                // A completed full tile has already advanced load_row to
                // the next tile, so prefetch only needs the new bounds.
                if (!final_tile)
                    load_tile(tile_start[9:3] == before_final_tile ? last_position[2:0] : 3'd7,!read_bank);
            end
            state[KEY_DOT]: begin
                if (stream[1] || !pair) begin
                    stream <= 0;
                    if (key == 7) begin
                        key <= 0;
                        if (coordinate == 31) begin
                            drain <= 0;
                            state <= state_bit(KEY_DRAIN);
                        end else begin
                            coordinate <= coordinate + 1'b1;
                            // With one position, only eight keys separate
                            // updates to the same accumulator. Wait for the
                            // adder's writeback before that key is read again.
                            if (!pair) begin
                                drain <= 0;
                                state <= state_bit(KEY_GAP);
                            end
                        end
                    end else key <= key + 1'b1;
                end else stream <= 2'd2;
            end
            state[KEY_GAP]: begin
                drain <= drain + 1'b1;
                if (drain == 2) state <= state_bit(KEY_DOT);
            end
            state[KEY_DRAIN]: begin
                drain <= drain + 1'b1;
                if (drain == 20) state <= state_bit(SCORE_SCALE);
            end
            state[SCORE_SCALE]: begin
                if (stream == final_stream) begin
                    stream <= 0;
                    if (key == 7) begin
                        drain <= 0;
                        state <= state_bit(SCORE_DRAIN);
                    end else key <= key + 1'b1;
                end else stream <= stream + 1'b1;
            end
            state[SCORE_DRAIN]: begin
                drain <= drain + 1'b1;
                if (drain == 11) begin
                    if (!final_tile) begin
                        tile_start <= tile_start + 10'd8;
                        final_tile <= tile_start[9:3] == before_final_tile;
                        read_bank <= !read_bank;
                        state <= state_bit(KEY_WAIT);
                    end
                    else state <= state_bit(SOFTMAX);
                end
            end
            state[SOFTMAX]: if (soft_done) state <= state_bit(VALUE_START);
            state[VALUE_START]: begin_pass(1);
            state[VALUE_PROB_READ]: state <= state_bit(VALUE_PROB_SAVE);
            state[VALUE_PROB_SAVE]: begin
                probabilities[stream] <= source_score;
                if (stream == final_stream) begin
                    stream <= 0;
                    state <= state_bit(VALUE_DOT);
                end else begin
                    stream <= stream + 1'b1;
                    state <= state_bit(VALUE_PROB_READ);
                end
            end
            state[VALUE_DOT]: begin
                if (stream[1] || !pair) begin
                    stream <= 0;
                    if (coordinate != 31) coordinate <= coordinate + 1'b1;
                    else if (key == tile_last_key) begin
                        drain <= 0;
                        state <= state_bit(VALUE_DRAIN);
                    end else begin
                        coordinate <= 0;
                        key <= key + 1'b1;
                        state <= state_bit(VALUE_PROB_READ);
                    end
                end else stream <= 2'd2;
            end
            state[VALUE_DRAIN]: begin
                drain <= drain + 1'b1;
                if (drain == 20) begin
                    if (!final_tile) begin
                        tile_start <= tile_start + 10'd8;
                        final_tile <= tile_start[9:3] == before_final_tile;
                        read_bank <= !read_bank;
                        state <= state_bit(VALUE_WAIT);
                    end
                    else begin
                        done <= 1;
                        state <= state_bit(IDLE);
                    end
                end
            end
            default: state <= state_bit(IDLE);
            endcase
        end
    end
endmodule
