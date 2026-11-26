// Attention for one KV head and its two query heads, at one or two consecutive
// query positions. Every accumulation follows the scalar implementation's
// order. Scores, exponents and normalized probabilities share the same RAM.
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

    output wire memory_request, memory_burst,
    output wire [20:0] memory_address,
    input wire memory_complete,
    input wire [31:0] memory_data,

    output wire scalar_start,
    output reg [2:0] scalar_operation,
    output reg [31:0] scalar_a, scalar_b,
    input wire scalar_complete,
    input wire [31:0] scalar_value,

    output reg mul_start,
    output wire [31:0] mul_a,
    output reg [31:0] mul_b,
    input wire mul_complete,
    input wire [31:0] mul_value,
    output reg add_start,
    output wire [31:0] add_a,
    output reg [31:0] add_b,
    input wire add_complete,
    input wire [31:0] add_value
);
    localparam IDLE=0, KEY_WAIT=1, KEY_DOT=2, KEY_DRAIN=3, SCORE_SCALE=4, SCORE_DRAIN=5,
               SOFT_READ=6, SOFT_SUB=7, SOFT_EXP=8, SOFT_ADD=9, SOFT_ADVANCE=10,
               PROB_READ=11, PROB_DIVIDE=12, PROB_STORE=13, SCALAR_WAIT=14,
               VALUE_WAIT=15, VALUE_PROB_READ=16, VALUE_PROB_SAVE=17, VALUE_DOT=18, VALUE_DRAIN=19, PASS_START=20, VALUE_START=21;
    localparam FADD=0, FSUB=1, FDIV=3, FEXP=6;
    localparam [31:0] INV_SQRT_32=32'h3e3504f3, NEG_MAX=32'hff7fffff;

    localparam STATE_COUNT = VALUE_START + 1;
    reg [STATE_COUNT-1:0] state, continuation;
    function [STATE_COUNT-1:0] state_bit;
        input [4:0] index;
        begin state_bit = {{(STATE_COUNT-1){1'b0}},1'b1} << index; end
    endfunction
    reg [1:0] stream;
    reg [2:0] key;
    reg [4:0] coordinate;
    reg [9:0] tile_start, time_index;
    reg [4:0] drain;
    reg read_bank, load_bank, loading, tile_ready, load_values;
    reg [13:0] load_row;
    reg [2:0] load_key, load_last;
    reg [4:0] load_coordinate;
    reg [31:0] maxima [0:3];
    reg [31:0] probabilities [0:3];
    reg [31:0] denominator;
    wire [1:0] final_stream = pair ? 2'd3 : 2'd1;
    reg [9:0] second_position;
    wire [9:0] last_position = pair ? second_position : first_position;
    wire [9:0] stream_end = stream[1] ? second_position : first_position;
    reg at_stream_end;
    // The index and head are stable throughout the scalar softmax operation.
    always @(posedge clk) at_stream_end <= time_index == stream_end;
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

    wire dot_pass = state[KEY_DOT] || state[KEY_DRAIN];
    wire score_pass = state[SCORE_SCALE] || state[SCORE_DRAIN];
    wire value_pass = state[VALUE_DOT] || state[VALUE_PROB_READ] ||
                      state[VALUE_PROB_SAVE] || state[VALUE_DRAIN];

    (* ram_style="block" *) reg [31:0] queries [0:127];
    (* ram_style="block" *) reg [31:0] kv_tile [0:511];
    (* ram_style="block" *) reg [31:0] scores [0:4095];
    (* ram_style="block" *) reg [31:0] accumulators [0:127];
    reg [31:0] source_score, accumulated;
    assign result = accumulated;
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
    wire [6:0] dot_index = {2'b0,key,stream};
    wire [6:0] value_index = {stream,coordinate};
    wire [6:0] issue_index = value_operands ? value_index : dot_index;
    reg [6:0] product_index;
    reg product_first;
    reg [31:0] query_operand, probability_operand;
    reg value_operand, scale_operand;
    // The shared streaming multiplier has nine stages. The model's adder
    // has eight stages plus the input register in tang_fp32.
    reg [7:0] mul_tags [0:8];
    reg [6:0] add_tags [0:8];
    reg [6:0] add_index;
    reg add_first;
    wire read_accum = (dot_pass || value_pass) && mul_complete;
    wire [6:0] read_accum_index = read_accum ? mul_tags[8][6:0] : scale_operands ? dot_index : result_index;
    wire [11:0] scale_index = {mul_tags[8][1:0],tile_start[9:3],mul_tags[8][4:2]};
    wire [11:0] soft_index = {stream,time_index};
    wire [11:0] value_probability_index = {stream,tile_position};
    wire score_read = state[SOFT_READ] || state[PROB_READ] || state[VALUE_PROB_READ];
    wire [11:0] score_read_index = state[VALUE_PROB_READ] ? value_probability_index : soft_index;

    // Convert IEEE-754 magnitude ordering to an unsigned comparison, treating
    // both signs of zero as equal. This is the same comparison as the sequencer.
    function [31:0] ordered;
        input [31:0] value;
        ordered = value[30:0] == 0 ? 32'h80000000 : value[31] ? ~value : value ^ 32'h80000000;
    endfunction
    reg compare_score;
    reg [1:0] compare_stream;
    reg [31:0] compare_value, compare_key;
    reg commit_score;
    reg [1:0] commit_stream;
    reg [31:0] commit_value, commit_key;
    reg [31:0] maximum_key [0:3];

    wire store_exp = state[SOFT_ADD];
    wire store_prob = state[PROB_STORE];
    wire store_score = score_pass && mul_complete;
    wire [11:0] score_write_index = store_score ? scale_index : soft_index;
    assign add_a = add_first ? 32'b0 : accumulated;
    integer p;
    always @(posedge clk) begin
        if (query_write) queries[query_index] <= query_data;
        if (loading && memory_complete) kv_tile[{load_bank,load_key,load_coordinate}] <= memory_data;
        if (score_read) source_score <= scores[score_read_index];
        if (store_score || store_exp || store_prob)
            scores[score_write_index] <= store_score ? mul_value : scalar_value;

        if (read_accum || scale_operands || result_read)
            accumulated <= accumulators[read_accum_index];
        if ((dot_pass || value_pass) && add_complete)
            accumulators[add_tags[8]] <= add_value;

        mul_start <= resetn && issue_product;
        if (issue_product) begin
            product_index <= issue_index;
            product_first <= first_add;
        end
        if (key_operands)
            query_operand <= queries[value_index];
        if (value_operands)
            probability_operand <= probabilities[stream];
        if (key_operands || value_operands)
            mul_b <= kv_tile[{read_bank,key,coordinate}];
        if (scale_operands) mul_b <= INV_SQRT_32;
        value_operand <= value_operands;
        scale_operand <= scale_operands;

        mul_tags[0] <= {product_first,product_index};
        for (p=1; p<9; p=p+1) mul_tags[p] <= mul_tags[p-1];
        add_start <= resetn && read_accum;
        if (read_accum) begin
            add_first <= mul_tags[8][7];
            add_index <= mul_tags[8][6:0];
            add_b <= mul_value;
        end
        add_tags[0] <= add_index;
        // add_start and add_b are the registered product. Carry the same tag.
        for (p=1; p<9; p=p+1) add_tags[p] <= add_tags[p-1];

        compare_score <= resetn && store_score;
        if (store_score) begin
            compare_stream <= mul_tags[8][1:0];
            compare_value <= mul_value;
            compare_key <= ordered(mul_value);
        end
        commit_score <= resetn && compare_score;
        if (compare_score) begin
            commit_stream <= compare_stream;
            commit_value <= compare_value;
            commit_key <= compare_key;
        end
    end
    genvar h;
    generate for (h=0; h<4; h=h+1) begin: reduce_max
        reg high_greater, high_equal, low_greater;
        always @(posedge clk) begin
            high_greater <= compare_key[31:16] > maximum_key[h][31:16];
            high_equal <= compare_key[31:16] == maximum_key[h][31:16];
            low_greater <= compare_key[15:0] > maximum_key[h][15:0];
            if (state[IDLE] && start) begin
                maxima[h] <= NEG_MAX;
                maximum_key[h] <= ordered(NEG_MAX);
            end else if (commit_score && commit_stream == h &&
                         (high_greater || (high_equal && low_greater))) begin
                maxima[h] <= commit_value;
                maximum_key[h] <= commit_key;
            end
        end
    end endgenerate

    // On a scale issue, the RAM output itself is the first multiplier input.
    // Otherwise use the registered Q coordinate or normalized probability.
    assign mul_a = scale_operand ? accumulated : value_operand ? probability_operand : query_operand;

    assign scalar_start = state[SOFT_SUB] || state[SOFT_EXP] ||
                          state[SOFT_ADD] || state[PROB_DIVIDE];
    always @* begin
        scalar_operation = FSUB;
        scalar_a = source_score;
        scalar_b = maxima[stream];
        (* parallel_case *) case (1'b1)
            state[SOFT_EXP]: begin scalar_operation = FEXP; scalar_a = scalar_value; scalar_b = 0; end
            state[SOFT_ADD]: begin scalar_operation = FADD; scalar_a = denominator; scalar_b = scalar_value; end
            state[PROB_DIVIDE]: begin scalar_operation = FDIV; scalar_b = denominator; end
            default: begin end
        endcase
    end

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

    task wait_scalar;
        input [4:0] next_state;
        begin
            continuation <= state_bit(next_state);
            state <= state_bit(SCALAR_WAIT);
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
                if (stream == final_stream) begin
                    stream <= 0;
                    if (key == 7) begin
                        key <= 0;
                        if (coordinate == 31) begin
                            drain <= 0;
                            state <= state_bit(KEY_DRAIN);
                        end else coordinate <= coordinate + 1'b1;
                    end else key <= key + 1'b1;
                end else stream <= stream + 1'b1;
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
                    else begin
                        time_index <= 0;
                        denominator <= 0;
                        state <= state_bit(SOFT_READ);
                    end
                end
            end
            state[SOFT_READ]: state <= state_bit(SOFT_SUB);
            state[SOFT_SUB]: wait_scalar(SOFT_EXP);
            state[SOFT_EXP]: wait_scalar(SOFT_ADD);
            state[SOFT_ADD]: wait_scalar(SOFT_ADVANCE);
            state[SOFT_ADVANCE]: begin
                denominator <= scalar_value;
                if (at_stream_end) begin
                    time_index <= 0;
                    state <= state_bit(PROB_READ);
                end else begin
                    time_index <= time_index + 1'b1;
                    state <= state_bit(SOFT_READ);
                end
            end
            state[PROB_READ]: state <= state_bit(PROB_DIVIDE);
            state[PROB_DIVIDE]: wait_scalar(PROB_STORE);
            state[PROB_STORE]: begin
                if (!at_stream_end) begin
                    time_index <= time_index + 1'b1;
                    state <= state_bit(PROB_READ);
                end else if (stream != final_stream) begin
                    stream <= stream + 1'b1;
                    time_index <= 0;
                    denominator <= 0;
                    state <= state_bit(SOFT_READ);
                end else state <= state_bit(VALUE_START);
            end
            state[VALUE_START]: begin_pass(1);
            state[SCALAR_WAIT]: if (scalar_complete) state <= continuation;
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
                if (stream == final_stream) begin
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
                end else stream <= stream + 1'b1;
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
