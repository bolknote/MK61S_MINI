// Hardware sequencer for the MKA transformer schedule. A prefill batch advances
// all of its positions through one instruction before fetching the next one.
module tang_model #(
    parameter PREFILL_LANES = 4,
    parameter TERNARY_FFN = 0,
    parameter TRIT_ACTIVATIONS = 0,
    parameter PACKED_TRIT_FFN = 0,
    parameter COMPACT_TRIT_FFN = 0
) (
    input wire clk, resetn, start, rewind,
    input wire [PREFILL_LANES*16-1:0] tokens,
    input wire [2:0] token_count,
    input wire output_logits, verify_pair,
    input wire [4:0] allowed_count, allowed_second,
    input wire [10:0] seek_position,
    output wire busy,
    output reg done,
    output reg [7:0] status,
    output wire [31:0] outcome,
    output wire [31:0] checksum,
    output wire [PREFILL_LANES*32-1:0] position_checksums,
    output reg [15:0] first_prediction,
    output reg [31:0] cycles,
    output wire [127:0] profile,
    output wire memory_request, memory_write,
    output wire memory_burst,
    output wire [4:0] memory_read_extra,
    output wire [20:0] memory_address,
    output reg [31:0] memory_data,
    input wire memory_complete,
    input wire [31:0] memory_result,
    output reg dot_valid,
    output reg [31:0] dot_weights,
    output wire [PREFILL_LANES*64-1:0] dot_activations,
    output reg [5:0] dot_activation_index,
    output wire activation_write,
    output wire [$clog2(PREFILL_LANES*64)-1:0] activation_write_index,
    output wire [63:0] activation_write_data,
    input wire dot_ready,
    input wire [PREFILL_LANES*15-1:0] dot_results,
    output wire dot_ternary,
    output reg [31:0] dot_first_weights
);
    localparam [7:0]
        IDLE=0, HEADER=1, HEADER_WORD=2, CHECK_HEADER=3, FETCH=4, INSTRUCTION_WORD=5,
        EXECUTE=6, READ_EXT=7, WRITE_EXT=8, READ_RAM=9, WRITE_RAM=10, FP_START=11, FP_WAIT=12,
        EMBED_SCALE=13, EMBED_NEXT=14, EMBED_CONVERT=15, EMBED_SCALE_VALUE=16, EMBED_STORE=17, EMBED_ADVANCE=18,
        NORM_READ=19, NORM_SQUARE=20, NORM_ACCUMULATE=21, NORM_NEXT=22, NORM_EPSILON=23,
        NORM_SQRT=24, NORM_INVERSE=25, NORM_FACTOR=26, NORM_WEIGHT=27, NORM_VALUE=28,
        NORM_PRODUCT=29, NORM_SCALE=30, NORM_STORE=31, NORM_ADVANCE=32,
        QUANT_MAX_READ=33, QUANT_MAX_UPDATE=34, QUANT_SCALE=35, QUANT_READ=36,
        QUANT_DIVIDE=37, QUANT_STORE=38, MATRIX_WORD=39, MATRIX_STREAM=40,
        QUANT_PREPARE=41, QUANT_ALIGN=42,
        MATRIX_SCALE_WAIT=44, MATRIX_ADVANCE=47, MATRIX_NEXT_ROW=48,
        ROPE_READ=49, ROPE_SAVE=50, ROPE_COS=51, ROPE_SIN=52, ROPE_LC=53,
        ROPE_RS=54, ROPE_LEFT=55, ROPE_RC=56, ROPE_LS=57, ROPE_RIGHT=58, ROPE_STORE=59, ROPE_NEXT=60,
        KV_READ=61, KV_WORD=62, KV_NEXT=63,
        ADD_READ=86, ADD_RESULT=87, ADD_WRITE=88, ADD_NEXT=89,
        SILU_START=90, SILU_RUN=91,
        CHECK_TOKENS=96, MATRIX_NEXT_LANE=97, READ_PAIR_FIRST=98, READ_PAIR_SECOND=99,
        READ_RAM_RESULT=100, READ_PAIR_RESULT=101,
        EMBED_ADDRESS=104, KV_ADDRESS=105, CHECK_LAYOUT=106, BEST_COMPARE=107, BEST_COMMIT=108,
        QUANT_MAX_COMMIT=109, ADVANCE_POSITION=110, ADVANCE_INSTRUCTION=111, FINISH=112,
        CHECK_TOKEN_RANGE=113, ALLOWED_READ=114, ALLOWED_TOKEN=115,
        ALLOWED_OFFSET=116, ALLOWED_ROW=117,
        ATT_TILE_BEGIN=120, ATT_TILE_READ=121, ATT_TILE_COPY=122, ATT_TILE_START=123, ATT_TILE_WAIT=124,
        ATT_OUT_READ=125, ATT_OUT_WRITE=126, ATT_OUT_NEXT=127, VERIFY_RESULT=128,
        CHECK_TOKEN_ACCEPT=129, ALLOWED_ACCEPT=130, TRIT_THRESHOLD=131;
    localparam [2:0] FADD=0, FSUB=1, FMUL=2, FDIV=3, FSQRT=4, I2F=5;
    localparam [31:0] ONE=32'h3f800000, NEG_MAX=32'hff7fffff;
    localparam [31:0] Q4_IMAGE=32'h32474e54, TERNARY_IMAGE=32'h33474e54;
    localparam [7:0] TERNARY_MATRIX=11;
    localparam [31:0] W3A3_IMAGE=32'h34474e54;
    localparam [31:0] PACKED_W3A3_IMAGE=32'h35474e54;
    localparam [31:0] COMPACT_W3A3_IMAGE=32'h36474e54;
    localparam [7:0] W3A3_MATRIX=12;
    // Last 64 bytes of SDRAM, beyond all supported model and KV allocations.
    localparam [20:0] ALLOWED_ADDRESS=21'h1ffff0;
    localparam LANE_BITS = PREFILL_LANES <= 2 ? 1 : $clog2(PREFILL_LANES);
    localparam VECTOR_ADDR_BITS = $clog2(PREFILL_LANES*1536);

    localparam STATE_COUNT = TRIT_THRESHOLD + 1;
    // Each pipeline holds its own return state while the operation retires.
    reg [STATE_COUNT-1:0] state;
    reg [7:0] sdram_return, vector_return, fp_return;
    reg [2:0] finish_status;
    function [STATE_COUNT-1:0] state_bit;
        input [7:0] index;
        begin state_bit = {{(STATE_COUNT-1){1'b0}},1'b1} << index; end
    endfunction
    reg [31:0] configuration [0:5];
    reg [31:0] descriptor [0:3];
    reg [2:0] field;
    reg [20:0] pc, cursor, embedding_offset;
    reg [8:0] instructions_left;
    reg [10:0] next_position, position;
    reg [PREFILL_LANES*16-1:0] input_tokens;
    reg [15:0] checked_token;
    reg [20:0] embedding_offsets [0:PREFILL_LANES-1];
    reg [2:0] batch_count;
    reg layout_valid, context_fits;
    reg [LANE_BITS-1:0] lane, last_lane;
    reg [15:0] best_token, row, final_row;
    reg [11:0] final_element, final_quant_offset;
    reg [6:0] final_group;
    reg last_element, last_group, last_quant_group, last_row, last_row_group;
    reg last_coordinate;
    reg want_logits, check_draft, second_head;
    reg [4:0] second_allowed;
    wire [LANE_BITS-1:0] head_lane = check_draft ? LANE_BITS'(second_head) : last_lane;
    reg [4:0] allowed_rows, allowed_index;
    reg classifier, masked_head;
    reg ternary_matrix;
    reg trit_matrix;
    reg compact_matrix;
    reg [20:0] row_offset;
    reg [11:0] i, group_offset;
    reg [5:0] group_number;
    reg [1:0] head;
    reg [LANE_BITS-1:0] tile_first_lane;
    reg [9:0] tile_first_position;
    reg tile_pair;
    reg [20:0] external_address;
    reg matrix_reading, matrix_scale_next, matrix_dots_done;
    reg [1:0] matrix_dot_count;
    reg [5:0] matrix_activation_index;
    reg [31:0] fetched_weight_scale, scale_weight;
    reg [31:0] accumulator, factor, max_value, left_value, right_value, cosine, sine;
    reg [31:0] candidate_key, maximum_key;
    reg candidate_is_larger, magnitude_is_larger;
    reg [31:0] ext_word;
    wire signed [16:0] integer_sum [0:PREFILL_LANES-1];
    // The scaler already tags each FP32 operand a cycle before it returns.
    // Use those tags to address block RAM in the four-position packed model.
    localparam SYNC_SCALES = TERNARY_FFN || (PACKED_TRIT_FFN && PREFILL_LANES == 4);
    localparam SCALE_RAM_STYLE = SYNC_SCALES ? "block" : "auto";
    (* ram_style = SCALE_RAM_STYLE *) reg [31:0] matrix_accumulator [0:PREFILL_LANES-1];
    reg [31:0] lane_checksums [0:PREFILL_LANES-1];
    reg [31:0] hash_input, hash_output;
    reg [LANE_BITS-1:0] hash_input_lane, hash_output_lane;
    reg [1:0] hash_valid;
    reg [63:0] pack;
    (* ram_style = SCALE_RAM_STYLE *) reg [31:0] act_scale [0:PREFILL_LANES*16-1];
    reg [23:0] quant_mantissa;
    reg [4:0] quant_shift;
    reg [8:0] quant_aligned;
    reg quant_negative, quant_zero, quant_saturated;
    reg trit_nonzero;
    // Both the FFN scale and its cutoff halve a nonnegative binary32 value.
    // In the bottom two exponent bins, the hidden bit is bit 23 of this
    // encoding. Round the shifted significand to nearest, ties to even.
    reg [30:0] trit_operand;
    wire [23:0] half_subnormal = {1'b0,trit_operand[23:1]} +
                                  {23'b0,(&trit_operand[1:0])};
    wire [30:0] trit_half = |trit_operand[30:24] ?
        {trit_operand[30:23] - 8'd1,trit_operand[22:0]} : {7'b0,half_subnormal};
    wire [31:0] quant_scale_value = trit_matrix ? {1'b0,trit_half} : fp_value;

    wire [7:0] opcode = descriptor[0][7:0];
    wire [11:0] source = descriptor[1][11:0];
    wire [11:0] destination = descriptor[1][27:16];
    wire [20:0] address = descriptor[2][20:0];
    wire [11:0] width = descriptor[3][11:0];
    wire [10:0] lane_position = next_position + {{(11-LANE_BITS){1'b0}},lane};
    wire [15:0] input_token = input_tokens[lane*16 +: 16];
    reg [15:0] allowed_token;
    reg token_in_range;
    reg draft_matches;
    always @(posedge clk) draft_matches <= best_token == input_tokens[31:16];
    always @(posedge clk) if (resetn) begin
        if ((state[IDLE] && start && !rewind) || (state[VERIFY_RESULT] && draft_matches))
            best_token <= 0;
        else if (state[BEST_COMMIT] && candidate_is_larger) best_token <= row;
    end

    wire [20:0] rotary_cos = address + {5'b0,position,i[3:0],1'b0};
    wire [4:0] next_coordinate = i[4:0]+1'b1;
    // A scratch read or write separates successive index advances. Prepare
    // the carry inputs during that cycle so the three-bit adders run in parallel.
    reg [2:0] index_carry;
    always @(posedge clk) index_carry <= {&i[8:0],&i[5:0],&i[2:0]};
    wire [11:0] next_i = {i[11:9] + {2'b0,index_carry[2]}, i[8:6] + {2'b0,index_carry[1]},
                          i[5:3] + {2'b0,index_carry[0]}, i[2:0] + 3'd1};
    wire [11:0] output_coordinate = destination + {5'b0,head,i[4:0]};
    wire [3:0] embed_code = ext_word[4*i[2:0] +: 4] ^ 4'h8;
    wire [31:0] magnitude = {1'b0,vector_word[30:0]};
    wire [31:0] group_max = magnitude_is_larger ? magnitude : max_value;

    // The exported schedule ends attention before writing gate/up. Reuse
    // their space: virtual 768..1535 overlaps physical 256..1023. The down
    // output can reuse the start of up after SiLU has consumed it.
    localparam COMPACT_SCRATCH = TERNARY_FFN || COMPACT_TRIT_FFN;
    localparam SCRATCH_WORDS = COMPACT_SCRATCH ? 1024 : 1536;
    (* ram_style="block" *) reg [31:0] scratch [0:PREFILL_LANES*SCRATCH_WORDS-1];
    reg [11:0] ram_address, pair_address;
    reg [31:0] vector_read, vector_word, first_operand, write_value;
    wire silu_active = state[SILU_RUN];
    wire silu_read, silu_write;
    wire [11:0] silu_address;
    wire [31:0] fp_value;
    reg silu_write_pending, silu_scalar_pending;
    wire [LANE_BITS+1:0] lane_segment = {1'b0,lane,1'b0} + {{2{1'b0}},lane};
    wire [LANE_BITS+1:0] segment = lane_segment + {{LANE_BITS{1'b0}},ram_address[10:9]};
    wire [9:0] compact_address = {ram_address[9] ^ (ram_address[10] || (&ram_address[9:8])),
                                  ram_address[8:0]};
    wire [VECTOR_ADDR_BITS-1:0] vector_address = COMPACT_SCRATCH ?
        VECTOR_ADDR_BITS'({lane,compact_address}) : {segment,ram_address[8:0]};
    always @(posedge clk) begin
        if (state[WRITE_RAM] || silu_write_pending) scratch[vector_address] <= write_value;
        else vector_read <= scratch[vector_address];
        vector_word <= vector_read;
    end

    reg [31:0] fp_a, fp_b;
    reg [2:0] fp_operation;
    wire fp_complete, tile_done, tile_request, tile_burst;
    wire [31:0] tile_result;
    wire [20:0] tile_address;
    wire tile_scalar, tile_mul, tile_add, mul_complete, add_complete;
    wire tile_subtract, tile_exp, exp_complete, tile_softmax, tile_wait_memory;
    wire [31:0] exp_input, exp_value;
    wire [2:0] tile_operation;
    wire [31:0] tile_a, tile_b, mul_a, mul_b, add_a, add_b, mul_value, add_value;
    wire [32:0] mul_registered_b;
    wire [6:0] tile_index = {lane != tile_first_lane,head[0],i[4:0]};

    wire silu_done, silu_exp, silu_scalar;
    wire [2:0] silu_operation;
    wire [31:0] silu_a, silu_b, silu_exp_input;
    tang_silu silu (
        .clk(clk), .resetn(resetn), .start(state[SILU_START]),
        .source(source), .destination(destination), .last_index(final_element),
        .scratch_address(silu_address), .scratch_data(vector_word), .scratch_read(silu_read),
        .scratch_write(silu_write), .done(silu_done),
        .exp_start(silu_exp), .exp_input(silu_exp_input), .exp_complete(exp_complete), .exp_value(exp_value),
        .scalar_start(silu_scalar), .scalar_operation(silu_operation), .scalar_a(silu_a), .scalar_b(silu_b),
        .scalar_complete(fp_complete), .scalar_value(fp_value)
    );

    tang_attention attention (
        .clk(clk), .resetn(resetn), .start(state[ATT_TILE_START]),
        .key_base(address + {15'b0,head[1],5'b0}),
        .first_position(tile_first_position), .pair(tile_pair),
        .query_write(state[ATT_TILE_COPY]), .query_index(tile_index), .query_data(vector_word),
        .result_read(state[ATT_OUT_READ]), .result_index(tile_index), .result(tile_result), .done(tile_done),
        .profile_softmax(tile_softmax), .profile_wait_memory(tile_wait_memory),
        .memory_request(tile_request), .memory_burst(tile_burst), .memory_address(tile_address),
        .memory_complete(memory_complete), .memory_data(memory_result),
        .scalar_start(tile_scalar), .scalar_operation(tile_operation), .scalar_a(tile_a), .scalar_b(tile_b),
        .scalar_complete(fp_complete), .scalar_value(fp_value),
        .exp_start(tile_exp), .exp_input(exp_input), .exp_complete(exp_complete), .exp_value(exp_value),
        .mul_start(tile_mul), .mul_a(mul_a), .mul_b(mul_b), .mul_complete(mul_complete), .mul_value(mul_value),
        .mul_registered_b(mul_registered_b),
        .add_start(tile_add), .add_subtract(tile_subtract), .add_a(add_a), .add_b(add_b),
        .add_complete(add_complete), .add_value(add_value)
    );

    wire begin_matrix_scale = state[MATRIX_STREAM] && !matrix_reading && matrix_dots_done;
    wire matrix_scaling = state[MATRIX_SCALE_WAIT];
    wire [LANE_BITS-1:0] scale_last_lane = classifier ? head_lane : last_lane;
    wire scale_done, scale_mul, scale_add, matrix_nonfinite;
    wire [31:0] scale_mul_a, scale_mul_b, scale_add_a, scale_add_b, matrix_value;
    wire [LANE_BITS-1:0] scale_activation_lane, scale_previous_lane, scale_accumulated_lane;
    wire scale_accumulated;
    wire [31:0] matrix_activation_scale, matrix_previous_sum;
    wire [LANE_BITS+3:0] scale_address = {scale_activation_lane,group_number[3:0]};
    generate if (SYNC_SCALES) begin: scale_memory
        reg [31:0] read_scale, read_sum;
        always @(posedge clk) begin
            read_scale <= act_scale[scale_address];
            read_sum <= matrix_accumulator[scale_previous_lane];
        end
        assign matrix_activation_scale = read_scale;
        assign matrix_previous_sum = read_sum;
    end else begin: scale_lookup
        assign matrix_activation_scale = act_scale[scale_address];
        assign matrix_previous_sum = matrix_accumulator[scale_previous_lane];
    end endgenerate
    // Register the sum read address when the group starts. Once a lane's
    // result is consumed, prime the next address before advancing the lane.
    reg [LANE_BITS-1:0] scale_result_lane;
    always @(posedge clk) begin
        if (begin_matrix_scale) scale_result_lane <= lane;
        else if (state[MATRIX_ADVANCE] && lane != last_lane)
            scale_result_lane <= lane + 1'b1;
    end
    wire [PREFILL_LANES*17-1:0] packed_integer_sums;
    genvar dot_lane;
    generate for (dot_lane=0;dot_lane<PREFILL_LANES;dot_lane=dot_lane+1) begin: pack_sums
        assign packed_integer_sums[17*dot_lane+:17] = integer_sum[dot_lane];
    end endgenerate
    tang_matrix_scale #(.LANES(PREFILL_LANES), .SYNC_INPUTS(SYNC_SCALES)) scale (
        .clk(clk), .resetn(resetn), .start(begin_matrix_scale),
        .first_lane(lane), .last_lane(scale_last_lane), .integer_sums(packed_integer_sums), .weight_scale(scale_weight),
        .activation_lane(scale_activation_lane), .previous_lane(scale_previous_lane),
        .activation_scale(matrix_activation_scale),
        .previous_sum(group_number == 0 ? 32'b0 : matrix_previous_sum),
        .result_lane(scale_result_lane), .result(matrix_value), .nonfinite(matrix_nonfinite), .done(scale_done),
        .mul_start(scale_mul), .mul_a(scale_mul_a), .mul_b(scale_mul_b),
        .mul_complete(mul_complete), .mul_value(mul_value),
        .add_start(scale_add), .add_a(scale_add_a), .add_b(scale_add_b),
        .accumulated(scale_accumulated), .accumulated_lane(scale_accumulated_lane),
        .add_complete(add_complete), .add_value(add_value)
    );

    // The FP unit samples the scalar operands only after an operation is issued.
    // Decode its B input independently of issue/return control and keep the
    // register next to the scalar unit. Inactive states can drive zero.
    wire [31:0] scalar_b;
    generate if (COMPACT_TRIT_FFN) begin: scalar_operand
        reg [31:0] b;
        always @(posedge clk) begin
            (* parallel_case *) case (1'b1)
                state[EMBED_SCALE_VALUE], state[NORM_PRODUCT]: b <= factor;
                state[NORM_SQUARE], state[ADD_RESULT]: b <= vector_word;
                state[NORM_ACCUMULATE], state[NORM_INVERSE],
                    state[ROPE_RS], state[ROPE_RIGHT]: b <= fp_value;
                state[NORM_NEXT]: b <= width == 32 ? 32'h42000000 : 32'h43000000;
                state[NORM_EPSILON]: b <= configuration[3];
                state[NORM_SCALE]: b <= ext_word;
                state[QUANT_MAX_COMMIT]: b <= 32'h42fe0000;
                state[QUANT_DIVIDE]: b <= factor == 0 ? ONE : factor;
                state[ROPE_SIN], state[ROPE_RC]: b <= cosine;
                state[ROPE_LC], state[ROPE_LS]: b <= sine;
                state[SILU_RUN]: b <= silu_b;
                default: b <= 0;
            endcase
        end
        assign scalar_b = b;
`ifdef TANG_SIM
        always @(posedge clk) if (resetn && !tile_scalar && (state[FP_START] || silu_scalar_pending))
            if (b !== fp_b) $fatal(1,"scalar B operand");
`endif
    end else assign scalar_b = fp_b;
    endgenerate
    tang_fp32 #(.SCALAR_EXP(0)) fp(.clk(clk), .resetn(resetn), .start(state[FP_START] || tile_scalar || silu_scalar_pending),
                 .operation(tile_scalar ? tile_operation : fp_operation),
                 .a(tile_scalar ? tile_a : fp_a), .b(tile_scalar ? tile_b : scalar_b),
                 .complete(fp_complete), .result(fp_value),
                 .add_start(tile_add || scale_add), .add_subtract(tile_subtract),
                 .add_a(matrix_scaling ? scale_add_a : add_a),
                 .add_b(matrix_scaling ? scale_add_b : add_b),
                 .add_complete(add_complete), .add_value(add_value),
                 .mul_start(tile_mul || scale_mul), .mul_a(matrix_scaling ? scale_mul_a : mul_a),
                 .mul_b(matrix_scaling ? scale_mul_b : mul_b),
                 .mul_complete(mul_complete), .mul_value(mul_value),
                 .mul_registered_b(mul_registered_b),
                 .exp_start(tile_exp || silu_exp), .exp_input(silu_active ? silu_exp_input : exp_input),
                 .exp_complete(exp_complete), .exp_value(exp_value));

    assign busy = !state[IDLE];
    assign outcome = {5'b0,next_position,best_token};
    assign checksum = lane_checksums[last_lane];
    wire begin_matrix_group = state[MATRIX_WORD] ||
        (begin_matrix_scale && {1'b0,group_number} != final_group);
    wire compact_fetch, compact_available;
    wire [63:0] compact_weights;
    wire [31:0] compact_scale;
    wire compact_take = COMPACT_TRIT_FFN && compact_matrix && (matrix_reading || begin_matrix_group) && compact_available;
    wire read_matrix_memory = (COMPACT_TRIT_FFN && compact_matrix) ? compact_fetch : matrix_reading;
    generate if (COMPACT_TRIT_FFN) begin: compact_blocks
        tang_trit_block_reader reader(
            .clk(clk), .resetn(resetn), .matrix_start(state[EXECUTE] && compact_matrix),
            .more_blocks(!last_row || matrix_activation_index[5:2] != final_group[3:0]),
            .scale_base(descriptor[0][31:13]),
            .fetch(compact_fetch), .complete(memory_complete), .data(memory_result),
            .second(matrix_activation_index[2]), .take(compact_take), .available(compact_available),
            .weights(compact_weights), .scale(compact_scale)
        );
    end else begin
        assign compact_fetch = 0;
        assign compact_available = 0;
        assign compact_weights = 0;
        assign compact_scale = 0;
    end endgenerate
    assign memory_request = tile_request || state[READ_EXT] || state[WRITE_EXT] || read_matrix_memory;
    assign memory_write = state[WRITE_EXT];
    assign memory_address = state[ATT_TILE_WAIT] ? tile_address : external_address;
    assign memory_burst = tile_burst;
    // Both formats end in a FP32 scale. Q4 has four weight words of eight
    // nibbles each, and a ternary group has two words of sixteen trits each.
    wire [4:0] extra_weight_words = dot_ternary ? 5'd2 : 5'd4;
    assign memory_read_extra = tile_request ? 5'd31 : compact_fetch ? 5'd3 : matrix_reading ? extra_weight_words : 5'd0;
    assign dot_ternary = (TERNARY_FFN || PACKED_TRIT_FFN) && ternary_matrix;
    // The registered last_group can lag group_number when the already
    // fetched group starts scaling in the first clock of MATRIX_STREAM.

    wire matrix_read_word = matrix_reading && !(COMPACT_TRIT_FFN && compact_matrix) && memory_complete;
    wire matrix_weight_word = matrix_read_word && !matrix_scale_next;
    // Queue both ternary words as one 32-weight group. The Q4 path still
    // launches as soon as each word arrives from SDRAM.
    wire launch_dot = matrix_weight_word && (!dot_ternary || matrix_activation_index[1]);
    wire last_weight_word = dot_ternary ? matrix_activation_index[1] : (&matrix_activation_index[1:0]);
    wire [1:0] final_dot_count = dot_ternary ? 2'd0 : 2'd3;
    wire hash_start = state[MATRIX_ADVANCE] && last_group && !matrix_nonfinite;

    // Count complete matrix/attention instructions, including their setup.
    // Softmax and SDRAM stalls are subsets of the instruction counters.
    wire clear_profile = !resetn || (state[IDLE] && start && !rewind);
    reg in_matrix, in_attention;
    always @(posedge clk) begin
        if (clear_profile || state[ADVANCE_INSTRUCTION] || state[FINISH]) begin
            in_matrix <= 0;
            in_attention <= 0;
        end else if (state[EXECUTE]) begin
            in_matrix <= opcode == 3 || opcode == 9 || dot_ternary || trit_matrix;
            in_attention <= opcode == 6;
        end
    end
    wire memory_stall = (!memory_complete && (state[READ_EXT] || state[WRITE_EXT] ||
                          (state[MATRIX_STREAM] && read_matrix_memory))) || tile_wait_memory;
    tang_cycle_counter matrix_cycles(clk, clear_profile, in_matrix, profile[31:0]);
    tang_cycle_counter attention_cycles(clk, clear_profile, in_attention, profile[63:32]);
    tang_cycle_counter softmax_cycles(clk, clear_profile, tile_softmax, profile[95:64]);
    tang_cycle_counter sdram_cycles(clk, clear_profile, memory_stall, profile[127:96]);

    // These flags are consumed after the current element's RAM or FP stage.
    always @(posedge clk) begin
        last_element <= i == final_element;
        last_coordinate <= i == 12'd31;
        last_group <= {1'b0,group_number} == final_group;
        last_quant_group <= group_offset == final_quant_offset;
        last_row <= row == final_row;
        last_row_group <= {10'b0,group_number} == final_row;
    end

    function [31:0] ordered;
        input [31:0] value;
        ordered = value[30:0] == 0 ? 32'h80000000 : value[31] ? ~value : value ^ 32'h80000000;
    endfunction

    wire [7:0] quant_magnitude = quant_zero ? 8'd0 : quant_saturated ? 8'd127 :
                                quant_aligned[8:1] + quant_aligned[0];
    wire [7:0] quant_value = trit_matrix ? { {7{quant_negative && trit_nonzero}}, trit_nonzero } :
                             quant_negative ? -quant_magnitude : quant_magnitude;
    wire [63:0] pack_next = {quant_value,pack[63:8]};

    // The reader stays one group ahead of FP32 within a row. Hold the dot
    // replies and the scale until FP32 takes the group.
    // At that edge the reader can start the next group with cleared sums.
    always @(posedge clk) begin
        if (!resetn) begin
            matrix_reading <= 0;
            matrix_dots_done <= 0;
        end else if (begin_matrix_group) begin
            matrix_reading <= !compact_take;
            matrix_scale_next <= 0;
            matrix_dots_done <= 0;
            matrix_dot_count <= 0;
        end else begin
            if ((matrix_read_word && matrix_scale_next) || compact_take) matrix_reading <= 0;
            if (matrix_weight_word && last_weight_word) matrix_scale_next <= 1;
            if (dot_ready) begin
                matrix_dot_count <= matrix_dot_count + 1'b1;
                if (matrix_dot_count == final_dot_count) matrix_dots_done <= 1;
            end
        end
        if (matrix_read_word && matrix_scale_next) fetched_weight_scale <= memory_result;
        if (compact_take) fetched_weight_scale <= compact_scale;
        if (begin_matrix_scale) scale_weight <= fetched_weight_scale;
        if (state[MATRIX_WORD]) matrix_activation_index <= compact_take ? 6'd4 : 6'd0;
        else if (compact_take) matrix_activation_index <= matrix_activation_index + 6'd4;
        else if (matrix_weight_word) matrix_activation_index <= matrix_activation_index + (dot_ternary ? 6'd2 : 6'd1);
    end

    // Read the quantized activations in parallel with the weight register.
    always @(posedge clk) begin
        dot_valid <= resetn && (launch_dot || compact_take);
        if (matrix_weight_word && dot_ternary && !matrix_activation_index[1])
            dot_first_weights <= memory_result;
        if (launch_dot) begin
            dot_weights <= memory_result;
            dot_activation_index <= matrix_activation_index;
        end
        if (compact_take) begin
            dot_first_weights <= compact_weights[31:0];
            dot_weights <= compact_weights[63:32];
            dot_activation_index <= state[MATRIX_WORD] ? 6'd0 : matrix_activation_index;
        end
    end
    // Both formats share the activation RAM. A packed FFN group has one
    // 64-bit entry per 32 coordinates. The DSP reads four entries per group.
    generate if (PACKED_TRIT_FFN) begin: pack_activations
        // Register the packed write before the activation BSRAM. All words
        // finish quantizing before the first SDRAM weight request can return.
        reg [63:0] packed_trits;
        reg write_word, write_trits;
        reg [LANE_BITS+5:0] write_index;
        always @(posedge clk) begin
            write_word <= resetn && state[QUANT_STORE] && i[2:0] == 7 &&
                          (!ternary_matrix || i[4:3] == 3);
            if (state[QUANT_STORE]) begin
                packed_trits <= {quant_negative && trit_nonzero,trit_nonzero,packed_trits[63:2]};
                write_index <= {lane,ternary_matrix ? {2'b0,group_number[3:0]} : {group_number[3:0],i[4:3]}};
                write_trits <= ternary_matrix;
            end
        end
        assign activation_write = write_word;
        assign activation_write_index = write_index;
        assign activation_write_data = write_trits ? packed_trits : pack;
    end else begin
        assign activation_write = state[QUANT_STORE] && i[2:0] == 7;
        assign activation_write_index = {lane,group_number[3:0],i[4:3]};
        assign activation_write_data = pack_next;
    end endgenerate
    genvar p;
    generate for (p=0; p<PREFILL_LANES; p=p+1) begin: prefill_lane
        (* ram_style="block" *) reg [63:0] quantized [0:47];
        reg [63:0] activation_chunk;
        reg signed [16:0] dot_total, scale_sum;
        wire signed [14:0] dot_result = dot_results[p*15 +: 15];
        assign dot_activations[p*64 +: 64] = activation_chunk;
        assign integer_sum[p] = scale_sum;
        assign position_checksums[p*32 +: 32] = lane_checksums[p];
        always @(posedge clk) begin
            if (state[QUANT_STORE] && i[2:0] == 7 && lane == p)
                quantized[{group_number[3:0],i[4:3]}] <= pack_next;
            if (launch_dot)
                activation_chunk <= quantized[matrix_activation_index];
            if (begin_matrix_scale) scale_sum <= dot_total;
            if (begin_matrix_group) dot_total <= 0;
            else if (dot_ready) dot_total <= dot_total + {{2{dot_result[14]}},dot_result};
        end
    end endgenerate

    task read_ext;
        input [20:0] word_address;
        input [7:0] next_state;
        begin external_address <= word_address; sdram_return <= next_state; state <= state_bit(READ_EXT); end
    endtask
    task write_ext;
        input [20:0] word_address;
        input [31:0] word_value;
        input [7:0] next_state;
        begin external_address <= word_address; memory_data <= word_value;
              sdram_return <= next_state; state <= state_bit(WRITE_EXT); end
    endtask
    task read_ram;
        input [11:0] word_address;
        input [7:0] next_state;
        begin ram_address <= word_address; vector_return <= next_state; state <= state_bit(READ_RAM); end
    endtask
    task read_pair;
        input [11:0] first, second;
        input [7:0] next_state;
        begin
            ram_address <= first; pair_address <= second; vector_return <= next_state; state <= state_bit(READ_PAIR_FIRST);
        end
    endtask
    task put_ram;
        input [11:0] dest;
        input [31:0] value;
        input [7:0] next_state;
        begin ram_address <= dest; write_value <= value; vector_return <= next_state; state <= state_bit(WRITE_RAM); end
    endtask
    task calculate;
        input [2:0] operation;
        input [31:0] a, b;
        input [7:0] next_state;
        begin fp_operation <= operation; fp_a <= a; fp_b <= b; fp_return <= next_state; state <= state_bit(FP_START); end
    endtask
    task finish;
        input [2:0] code;
        begin finish_status <= code; state <= state_bit(FINISH); end
    endtask

    integer k;
    always @(posedge clk) begin
        done <= 0;
        silu_write_pending <= resetn && silu_write;
        silu_scalar_pending <= resetn && silu_scalar;
        if (!resetn) begin
            state <= state_bit(IDLE);
            next_position <= 0;
            cycles <= 0;
            hash_valid <= 0;
        end else begin
            if (silu_read || silu_write) ram_address <= silu_address;
            if (silu_write) write_value <= fp_value;
            // Scalar operands are captured by FP32 on start. Pulsing them
            // removes the hold mux from the wide operand selectors.
            if (TERNARY_FFN || COMPACT_TRIT_FFN) begin
                fp_a <= 0;
                fp_b <= 0;
            end
            if (silu_scalar) begin
                fp_operation <= silu_operation;
                fp_a <= silu_a;
                fp_b <= silu_b;
            end
            if (busy) cycles <= cycles + 1'b1;
            if (read_matrix_memory && memory_complete) external_address <= external_address + 1'b1;
            // The rounded result is ready as each lane retires. Only the
            // final group needs to visit the lane-by-lane vector write path.
            if (scale_accumulated && !last_group)
                matrix_accumulator[scale_accumulated_lane] <= add_value;
            // Update each checksum while the sequencer writes the row and
            // starts the next one. The DSP sees only registered operands.
            hash_valid <= {hash_valid[0],hash_start};
            if (hash_start) begin
                hash_input <= lane_checksums[lane] ^ matrix_value;
                hash_input_lane <= lane;
            end
            if (hash_valid[0]) begin
                hash_output <= hash_input * 32'd16777619;
                hash_output_lane <= hash_input_lane;
            end
            if (hash_valid[1]) lane_checksums[hash_output_lane] <= hash_output;
            (* parallel_case *) case (1'b1)
                state[IDLE]: if (rewind) begin
                        if (seek_position <= next_position) next_position <= seek_position;
                    end
                    else if (start) begin
                        input_tokens <= tokens; batch_count <= token_count; want_logits <= output_logits;
                        allowed_rows <= allowed_count;
                        second_allowed <= allowed_second;
                        check_draft <= verify_pair;
                        second_head <= 0;
                        first_prediction <= 0;
                        lane <= 0;
                        field <= 0; cycles <= 0;
                        for (k=0; k<PREFILL_LANES; k=k+1) lane_checksums[k] <= 2166136261;
                        state <= state_bit(HEADER);
                    end
                state[HEADER]: read_ext({18'b0,field},HEADER_WORD);
                state[HEADER_WORD]: begin
                    configuration[field] <= ext_word;
                    field <= field+1'b1;
                    state <= field == 5 ? state_bit(CHECK_HEADER) : state_bit(HEADER);
                end
                state[CHECK_HEADER]: begin
                    last_lane <= LANE_BITS'(batch_count-1'b1);
                    layout_valid <= (configuration[0] == Q4_IMAGE ||
                                    (TERNARY_FFN != 0 && configuration[0] == TERNARY_IMAGE) ||
                                    (TRIT_ACTIVATIONS != 0 && configuration[0] == W3A3_IMAGE) ||
                                    (PACKED_TRIT_FFN != 0 && configuration[0] == PACKED_W3A3_IMAGE) ||
                                    (COMPACT_TRIT_FFN != 0 && configuration[0] == COMPACT_W3A3_IMAGE)) &&
                                    configuration[2] == 1024 &&
                                    configuration[1] != 0 && configuration[1] <= 65535 &&
                                    configuration[4] < 21'h88000 && configuration[5] != 0 &&
                                    configuration[5] <= 184;
                    context_fits <= batch_count != 0 && batch_count <= PREFILL_LANES &&
                                    next_position + {8'b0,batch_count} <= 1024;
                    state <= state_bit(CHECK_LAYOUT);
                end
                state[CHECK_LAYOUT]: begin
                    if (!layout_valid) finish(4);
                    else if (!context_fits) finish(5);
                    else state <= state_bit(CHECK_TOKENS);
                end
                state[CHECK_TOKENS]: begin checked_token <= input_token; state <= state_bit(CHECK_TOKEN_RANGE); end
                state[CHECK_TOKEN_RANGE]: begin
                    token_in_range <= checked_token < configuration[1][15:0];
                    state <= state_bit(CHECK_TOKEN_ACCEPT);
                end
                state[CHECK_TOKEN_ACCEPT]: begin
                    if (!token_in_range) finish(5);
                    else begin
                        embedding_offsets[lane] <= checked_token*21'd20;
                        if (lane != last_lane) begin lane <= lane+1'b1; state <= state_bit(CHECK_TOKENS); end
                        else begin
                            pc <= configuration[4][20:0]; instructions_left <= configuration[5][8:0];
                            lane <= 0; field <= 0; state <= state_bit(FETCH);
                        end
                    end
                end
                state[FETCH]: if (!instructions_left) finish(4);
                       else read_ext(pc+{18'b0,field}, INSTRUCTION_WORD);
                state[INSTRUCTION_WORD]: begin
                    descriptor[field[1:0]] <= ext_word;
                    if (field == 0) begin
                        classifier <= ext_word[7:0] == 8'd9;
                        ternary_matrix <= (TERNARY_FFN != 0 && configuration[0] == TERNARY_IMAGE &&
                                           ext_word[7:0] == TERNARY_MATRIX) ||
                                          (((PACKED_TRIT_FFN != 0 && configuration[0] == PACKED_W3A3_IMAGE) ||
                                            (COMPACT_TRIT_FFN != 0 && configuration[0] == COMPACT_W3A3_IMAGE)) &&
                                           ext_word[7:0] == W3A3_MATRIX);
                        trit_matrix <= ((TRIT_ACTIVATIONS != 0 && configuration[0] == W3A3_IMAGE) ||
                                        (PACKED_TRIT_FFN != 0 && configuration[0] == PACKED_W3A3_IMAGE) ||
                                        (COMPACT_TRIT_FFN != 0 && configuration[0] == COMPACT_W3A3_IMAGE)) &&
                                       ext_word[7:0] == W3A3_MATRIX;
                        compact_matrix <= COMPACT_TRIT_FFN && configuration[0] == COMPACT_W3A3_IMAGE &&
                                          ext_word[7:0] == W3A3_MATRIX;
                    end
                    // Decode loop limits once, keeping incrementers off the
                    // path from an inner-loop counter to the next state.
                    if (field == 3) begin
                        final_row <= ext_word[31:16] - 1'b1;
                        final_element <= ext_word[11:0] - 1'b1;
                        final_quant_offset <= ext_word[11:0] - 12'd32;
                        final_group <= ext_word[11:5] - 1'b1;
                    end
                    field <= field+1'b1;
                    state <= field == 3 ? state_bit(EXECUTE) : state_bit(FETCH);
                end
                state[READ_EXT], state[WRITE_EXT]: if (memory_complete) begin
                    ext_word <= memory_result;
                    if (sdram_return == ALLOWED_TOKEN)
                        allowed_token <= allowed_index[0] ? memory_result[31:16] : memory_result[15:0];
                    state <= state_bit(sdram_return);
                end
                state[READ_RAM]: state <= state_bit(READ_RAM_RESULT);
                state[READ_RAM_RESULT], state[WRITE_RAM]: state <= state_bit(vector_return);
                state[READ_PAIR_FIRST]: begin ram_address <= pair_address; state <= state_bit(READ_PAIR_SECOND); end
                state[READ_PAIR_SECOND]: state <= state_bit(READ_PAIR_RESULT);
                state[READ_PAIR_RESULT]: begin first_operand <= vector_word; state <= state_bit(vector_return); end
                state[FP_START]: state <= state_bit(FP_WAIT);
                state[FP_WAIT]: if (fp_complete) state <= state_bit(fp_return);
                state[FINISH]: begin status <= {5'b0,finish_status}; done <= 1; state <= state_bit(IDLE); end
                state[ADVANCE_POSITION]: begin
                    if (lane == last_lane) state <= state_bit(ADVANCE_INSTRUCTION);
                    else begin lane <= lane+1'b1; state <= state_bit(EXECUTE); end
                end
                state[ADVANCE_INSTRUCTION]: begin
                    lane <= 0; pc <= pc+4; field <= 0;
                    instructions_left <= instructions_left-1'b1;
                    state <= state_bit(FETCH);
                end

                state[EXECUTE]: begin
                    i <= 0; group_offset <= 0; group_number <= 0; row <= 0; head <= 0;
                    if (COMPACT_TRIT_FFN && compact_matrix) external_address <= address;
                    masked_head <= classifier && allowed_rows != 0;
                    accumulator <= 0; cursor <= address;
                    position <= lane_position;
                    if (descriptor[0][8] && !want_logits) state <= state_bit(ADVANCE_INSTRUCTION);
                    else if (descriptor[0][8] && !check_draft && lane != last_lane) lane <= last_lane;
                    else if (classifier && lane != head_lane) lane <= head_lane;
                    else case (opcode)
                        1: begin embedding_offset <= embedding_offsets[lane]; state <= state_bit(EMBED_ADDRESS); end
                        2: state <= state_bit(NORM_READ);
                        3,9: state <= state_bit(QUANT_MAX_READ);
                        TERNARY_MATRIX: if (dot_ternary) state <= state_bit(QUANT_MAX_READ); else finish(4);
                        W3A3_MATRIX: if (trit_matrix) state <= state_bit(QUANT_MAX_READ); else finish(4);
                        4: state <= state_bit(ROPE_READ);
                        5: state <= state_bit(KV_ADDRESS);
                        6: state <= state_bit(ATT_TILE_BEGIN);
                        7: state <= state_bit(ADD_READ);
                        8: state <= state_bit(SILU_START);
                        10: begin next_position <= next_position+{8'b0,batch_count}; finish(0); end
                        default: finish(4);
                    endcase
                end

                state[EMBED_ADDRESS]: begin cursor <= address+embedding_offset; state <= state_bit(EMBED_SCALE); end
                state[EMBED_SCALE]: read_ext(cursor+4,EMBED_NEXT);
                state[EMBED_NEXT]: begin factor <= ext_word; read_ext(cursor+{19'b0,i[4:3]},EMBED_CONVERT); end
                state[EMBED_CONVERT]: calculate(I2F,{{28{embed_code[3]}},embed_code},0,EMBED_SCALE_VALUE);
                state[EMBED_SCALE_VALUE]: calculate(FMUL,fp_value,factor,EMBED_STORE);
                state[EMBED_STORE]: put_ram(destination+i,fp_value,EMBED_ADVANCE);
                state[EMBED_ADVANCE]: if (last_element) state <= state_bit(ADVANCE_POSITION);
                    else begin
                        i <= next_i;
                        if (i[4:0] == 31) begin cursor <= cursor+5; state <= state_bit(EMBED_SCALE); end
                        else read_ext(cursor+{19'b0,next_coordinate[4:3]},EMBED_CONVERT);
                    end

                state[NORM_READ]: read_ram(source+group_offset+i,NORM_SQUARE);
                state[NORM_SQUARE]: calculate(FMUL,vector_word,vector_word,NORM_ACCUMULATE);
                state[NORM_ACCUMULATE]: calculate(FADD,accumulator,fp_value,NORM_NEXT);
                state[NORM_NEXT]: if (last_element) calculate(FDIV,fp_value,width == 32 ? 32'h42000000 : 32'h43000000,NORM_EPSILON);
                    else begin accumulator <= fp_value; i <= next_i; state <= state_bit(NORM_READ); end
                state[NORM_EPSILON]: calculate(FADD,fp_value,configuration[3],NORM_SQRT);
                state[NORM_SQRT]: calculate(FSQRT,fp_value,0,NORM_INVERSE);
                state[NORM_INVERSE]: calculate(FDIV,ONE,fp_value,NORM_FACTOR);
                state[NORM_FACTOR]: begin factor <= fp_value; i <= 0; state <= state_bit(NORM_WEIGHT); end
                state[NORM_WEIGHT]: read_ext(address+{9'b0,i},NORM_VALUE);
                state[NORM_VALUE]: read_ram(source+group_offset+i,NORM_PRODUCT);
                state[NORM_PRODUCT]: calculate(FMUL,vector_word,factor,NORM_SCALE);
                state[NORM_SCALE]: calculate(FMUL,fp_value,ext_word,NORM_STORE);
                state[NORM_STORE]: put_ram(destination+group_offset+i,fp_value,NORM_ADVANCE);
                state[NORM_ADVANCE]: if (!last_element) begin i <= next_i; state <= state_bit(NORM_WEIGHT); end
                    else if (last_row_group) state <= state_bit(ADVANCE_POSITION);
                    else begin
                        group_number <= group_number+1'b1; group_offset <= group_offset+width;
                        i <= 0; accumulator <= 0; state <= state_bit(NORM_READ);
                    end

                state[QUANT_MAX_READ]: read_ram(source+group_offset+i,QUANT_MAX_UPDATE);
                state[QUANT_MAX_UPDATE]: begin
                    // The first element seeds the maximum of each group.
                    magnitude_is_larger <= i[4:0] == 0 || magnitude > max_value;
                    state <= state_bit(QUANT_MAX_COMMIT);
                end
                state[QUANT_MAX_COMMIT]: if (last_coordinate) begin
                        if (trit_matrix) begin
                            trit_operand <= group_max[30:0];
                            state <= state_bit(QUANT_SCALE);
                        end
                        else calculate(FDIV,group_max,32'h42fe0000,QUANT_SCALE);
                    end
                    else begin max_value <= group_max; i <= next_i; state <= state_bit(QUANT_MAX_READ); end
                state[QUANT_SCALE]: begin
                    factor <= quant_scale_value;
                    act_scale[{lane,group_number[3:0]}] <= quant_scale_value;
                    i <= 0; pack <= 0;
                    if (trit_matrix) begin
                        trit_operand <= trit_half;
                        state <= state_bit(TRIT_THRESHOLD);
                    end
                    else state <= state_bit(QUANT_READ);
                end
                // Preserve both binary32 roundings, including subnormal groups.
                // Keep the original scale in act_scale and reuse factor for the cutoff.
                state[TRIT_THRESHOLD]: begin
                    factor <= {1'b0,trit_half};
                    state <= state_bit(QUANT_READ);
                end
                state[QUANT_READ]: read_ram(source+group_offset+i,QUANT_DIVIDE);
                state[QUANT_DIVIDE]: if (trit_matrix) begin
                    trit_nonzero <= magnitude != 0 && magnitude >= factor;
                    quant_negative <= vector_word[31];
                    state <= state_bit(QUANT_STORE);
                end else calculate(FDIV, factor == 0 ? 32'b0 : vector_word,
                                        factor == 0 ? ONE : factor, QUANT_PREPARE);
                state[QUANT_PREPARE]: begin
                    quant_mantissa <= {1'b1,fp_value[22:0]};
                    // For the in-range exponents, (149 - exponent) fits in
                    // five bits. Leave the first discarded bit for rounding.
                    quant_shift <= 5'd21 - fp_value[27:23];
                    quant_negative <= fp_value[31];
                    quant_zero <= fp_value[30:23] <= 8'd125;
                    quant_saturated <= fp_value[30:23] >= 8'd150;
                    state <= state_bit(QUANT_ALIGN);
                end
                state[QUANT_ALIGN]: begin
                    quant_aligned <= quant_mantissa >> quant_shift;
                    state <= state_bit(QUANT_STORE);
                end
                state[QUANT_STORE]: begin
                    pack <= pack_next;
                    if (!last_coordinate) begin i <= next_i; state <= state_bit(QUANT_READ); end
                    else if (!last_quant_group) begin
                        group_offset <= group_offset+12'd32; group_number <= group_number+1'b1;
                        i <= 0; state <= state_bit(QUANT_MAX_READ);
                    end else if (!classifier && lane != last_lane) begin
                        lane <= lane+1'b1; i <= 0; group_number <= 0; group_offset <= 0;
                        state <= state_bit(QUANT_MAX_READ);
                    end else begin
                        lane <= classifier ? head_lane : 0;
                        group_number <= 0;
                        if (classifier) maximum_key <= ordered(NEG_MAX);
                        allowed_index <= 0;
                        state <= masked_head ? state_bit(ALLOWED_READ) : state_bit(MATRIX_WORD);
                    end
                end
                state[ALLOWED_READ]: read_ext((second_head ? 21'h1ffc00 : ALLOWED_ADDRESS)+{17'b0,allowed_index[4:1]},ALLOWED_TOKEN);
                state[ALLOWED_TOKEN]: begin
                    token_in_range <= allowed_token < configuration[1][15:0];
                    state <= state_bit(ALLOWED_ACCEPT);
                end
                state[ALLOWED_ACCEPT]: begin
                    if (!token_in_range) finish(5);
                    else begin row <= allowed_token; state <= state_bit(ALLOWED_OFFSET); end
                end
                state[ALLOWED_OFFSET]: begin row_offset <= row*21'd20; state <= state_bit(ALLOWED_ROW); end
                state[ALLOWED_ROW]: begin cursor <= address+row_offset; group_number <= 0; state <= state_bit(MATRIX_WORD); end
                state[MATRIX_WORD]: begin
                    if (!(COMPACT_TRIT_FFN && compact_matrix)) external_address <= cursor;
                    state <= state_bit(MATRIX_STREAM);
                end
                state[MATRIX_STREAM]: if (begin_matrix_scale) state <= state_bit(MATRIX_SCALE_WAIT);
                state[MATRIX_SCALE_WAIT]: begin
                    if (last_group) begin
                        if (scale_done) state <= state_bit(MATRIX_ADVANCE);
                    end else if (scale_accumulated && scale_accumulated_lane == scale_last_lane) begin
                        if (!(TERNARY_FFN || PACKED_TRIT_FFN)) cursor <= cursor+21'd5;
                        group_number <= group_number+1'b1;
                        state <= state_bit(MATRIX_STREAM);
                    end
                end
                state[MATRIX_ADVANCE]: begin
                    if (matrix_nonfinite) finish(6);
                    else if (classifier) begin
                        candidate_key <= ordered(matrix_value);
                        state <= state_bit(BEST_COMPARE);
                    end else put_ram(destination+row[11:0],matrix_value,MATRIX_NEXT_LANE);
                end
                state[MATRIX_NEXT_LANE]: begin
                    if (classifier || lane == last_lane) begin
                        lane <= classifier ? head_lane : 0;
                        // The mixed-format reader has already passed the
                        // scale word. Reuse its address for the next row.
                        cursor <= (TERNARY_FFN || PACKED_TRIT_FFN) ? external_address : cursor+21'd5;
                        state <= state_bit(MATRIX_NEXT_ROW);
                    end else begin lane <= lane+1'b1; state <= state_bit(MATRIX_ADVANCE); end
                end
                state[MATRIX_NEXT_ROW]: if (masked_head ? allowed_index+5'd1 == allowed_rows : last_row)
                        state <= state_bit(check_draft && !second_head && classifier ?
                                           VERIFY_RESULT : ADVANCE_INSTRUCTION);
                    else if (masked_head) begin
                        allowed_index <= allowed_index+1'b1;
                        state <= state_bit(ALLOWED_READ);
                    end else begin row <= row+1'b1; group_number <= 0; state <= state_bit(MATRIX_WORD); end

                state[VERIFY_RESULT]: begin
                    first_prediction <= best_token;
                    if (draft_matches) begin
                        second_head <= 1;
                        allowed_rows <= second_allowed;
                        lane <= 1;
                        state <= state_bit(EXECUTE);
                    end else begin
                        // KV rows past the committed cursor are unreachable.
                        last_lane <= 0;
                        batch_count <= 1;
                        state <= state_bit(ADVANCE_INSTRUCTION);
                    end
                end

                state[ROPE_READ]: read_pair(source+group_offset+i,source+group_offset+i+12'd16,ROPE_SAVE);
                state[ROPE_SAVE]: begin
                    left_value <= first_operand; right_value <= vector_word;
                    read_ext(rotary_cos,ROPE_COS);
                end
                state[ROPE_COS]: begin cosine <= ext_word; read_ext(memory_address+1'b1,ROPE_SIN); end
                state[ROPE_SIN]: begin sine <= ext_word; calculate(FMUL,left_value,cosine,ROPE_LC); end
                state[ROPE_LC]: begin accumulator <= fp_value; calculate(FMUL,right_value,sine,ROPE_RS); end
                state[ROPE_RS]: calculate(FSUB,accumulator,fp_value,ROPE_LEFT);
                state[ROPE_LEFT]: put_ram(destination+group_offset+i,fp_value,ROPE_RC);
                state[ROPE_RC]: calculate(FMUL,right_value,cosine,ROPE_LS);
                state[ROPE_LS]: begin accumulator <= fp_value; calculate(FMUL,left_value,sine,ROPE_RIGHT); end
                state[ROPE_RIGHT]: calculate(FADD,accumulator,fp_value,ROPE_STORE);
                state[ROPE_STORE]: put_ram(destination+group_offset+i+12'd16,fp_value,ROPE_NEXT);
                state[ROPE_NEXT]: if (i != 15) begin i <= next_i; state <= state_bit(ROPE_READ); end
                    else if (last_row_group) state <= state_bit(ADVANCE_POSITION);
                    else begin group_number <= group_number+1'b1; group_offset <= group_offset+12'd32;
                               i <= 0; state <= state_bit(ROPE_READ); end

                state[KV_ADDRESS]: begin cursor <= address+{3'b0,position,7'b0}; state <= state_bit(KV_READ); end
                state[KV_READ]: read_ram(source+i,KV_WORD);
                state[KV_WORD]: write_ext(cursor+{9'b0,i},vector_word,KV_NEXT);
                state[KV_NEXT]: if (last_element) state <= state_bit(ADVANCE_POSITION);
                    else begin i <= next_i; state <= state_bit(KV_READ); end

                state[BEST_COMPARE]: begin
                    candidate_is_larger <= candidate_key > maximum_key;
                    state <= state_bit(BEST_COMMIT);
                end
                state[BEST_COMMIT]: begin
                    if (candidate_is_larger) maximum_key <= candidate_key;
                    state <= state_bit(MATRIX_NEXT_LANE);
                end

                state[ATT_TILE_BEGIN]: begin
                    tile_first_lane <= lane;
                    tile_first_position <= lane_position[9:0];
                    tile_pair <= lane != last_lane;
                    state <= state_bit(ATT_TILE_READ);
                end
                state[ATT_TILE_READ]: read_ram(source+{5'b0,head,i[4:0]},ATT_TILE_COPY);
                state[ATT_TILE_COPY]: begin
                    if (!last_coordinate) begin
                        i <= next_i;
                        state <= state_bit(ATT_TILE_READ);
                    end else begin
                        i <= 0;
                        if (!head[0]) begin
                            head[0] <= 1;
                            state <= state_bit(ATT_TILE_READ);
                        end else if (tile_pair && lane == tile_first_lane) begin
                            lane <= lane+1'b1;
                            head[0] <= 0;
                            state <= state_bit(ATT_TILE_READ);
                        end else state <= state_bit(ATT_TILE_START);
                    end
                end
                state[ATT_TILE_START]: begin
                    lane <= tile_first_lane;
                    head[0] <= 0;
                    state <= state_bit(ATT_TILE_WAIT);
                end
                state[ATT_TILE_WAIT]: if (tile_done) state <= state_bit(ATT_OUT_READ);
                state[ATT_OUT_READ]: state <= state_bit(ATT_OUT_WRITE);
                state[ATT_OUT_WRITE]: put_ram(output_coordinate,tile_result,ATT_OUT_NEXT);
                state[ATT_OUT_NEXT]: begin
                    if (!last_coordinate) begin
                        i <= next_i;
                        state <= state_bit(ATT_OUT_READ);
                    end else begin
                        i <= 0;
                        if (!head[0]) begin
                            head[0] <= 1;
                            state <= state_bit(ATT_OUT_READ);
                        end else if (tile_pair && lane == tile_first_lane) begin
                            lane <= lane+1'b1;
                            head[0] <= 0;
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
                end

                state[ADD_READ]: read_pair(destination+i,source+i,ADD_RESULT);
                state[ADD_RESULT]: calculate(FADD,first_operand,vector_word,ADD_WRITE);
                state[ADD_WRITE]: put_ram(destination+i,fp_value,ADD_NEXT);
                state[ADD_NEXT]: if (last_element) state <= state_bit(ADVANCE_POSITION);
                    else begin i <= next_i; state <= state_bit(ADD_READ); end
                state[SILU_START]: state <= state_bit(SILU_RUN);
                state[SILU_RUN]: if (silu_done) state <= state_bit(ADVANCE_POSITION);
                default: finish(4);
            endcase
        end
    end
endmodule

// Retire the high half one clock after a carry. PROFILE is read only after
// the inference reply, by which point both halves have settled.
module tang_cycle_counter (
    input wire clk, clear, count,
    output wire [31:0] cycles
);
    reg [15:0] low, high;
    reg carry;
    assign cycles = {high,low};
    always @(posedge clk) begin
        if (clear) begin
            low <= 0;
            high <= 0;
            carry <= 0;
        end else begin
            if (count) low <= low + 1'b1;
            if (carry) high <= high + 1'b1;
            carry <= count && (&low);
        end
    end
endmodule
