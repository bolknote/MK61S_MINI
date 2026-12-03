// The sequencer drains a matrix group before submitting the next group.
// Diagnostics allow one outstanding word request.
module tang_dot_fifo #(
    parameter WIDTH = 32, ADDRESS_BITS = 3, STREAM_READ = 0,
    parameter RAM_STYLE = "block"
) (
    input wire write_clk, write_resetn, push,
    input wire [WIDTH-1:0] write_data,
    input wire read_clk, read_resetn, pop,
    output wire available,
    output reg valid,
    output reg [WIDTH-1:0] read_data
);
    // The callers bound the outstanding words to the queue depth.
    (* ram_style = RAM_STYLE *) reg [WIDTH-1:0] queue [0:(1<<ADDRESS_BITS)-1];
    reg [ADDRESS_BITS:0] written, written_gray, read_index, read_gray;
    reg read_pending;
    (* async_reg = "true" *) reg [ADDRESS_BITS:0] seen_first, seen;
    wire [ADDRESS_BITS:0] next_read = read_index + 1'b1;
    wire advance_read = STREAM_READ ? pop && available : read_pending;

    // Register the Gray encoding independently of the binary increment.
    always @(posedge write_clk) begin
        if (!write_resetn) begin
            written <= 0;
            written_gray <= 0;
        end else begin
            if (push) written <= written + 1'b1;
            written_gray <= written ^ (written >> 1);
        end
        if (write_resetn && push) queue[written[ADDRESS_BITS-1:0]] <= write_data;
    end

    assign available = read_gray != seen;
    always @(posedge read_clk) begin
        if (!read_resetn) begin
            seen_first <= 0;
            seen <= 0;
            read_index <= 0;
            read_gray <= 0;
            read_pending <= 0;
            valid <= 0;
        end else begin
            seen_first <= written_gray;
            seen <= seen_first;
            read_pending <= pop && available && !read_pending;
            valid <= advance_read;
            if (advance_read) begin
                read_index <= next_read;
                read_gray <= next_read ^ (next_read >> 1);
            end
        end
        if (advance_read) read_data <= queue[read_index[ADDRESS_BITS-1:0]];
    end
endmodule

// One DSP bank covers all positions by streaming one activation vector
// per fast clock. Quantization fills the other port of the activation BSRAM
// before the model submits a block. Both command and result queues cross
// clocks using dual port memory and Gray-coded pointers.
module tang_dot_cdc #(
    parameter LANES = 6,
    parameter LANE_BITS = LANES <= 2 ? 1 : $clog2(LANES),
    parameter TERNARY_FFN = 0,
    parameter TRIT_DOT = 0
) (
    input wire clk, resetn, fast_clk, fast_resetn,
    input wire write_activation,
    input wire [LANE_BITS+5:0] write_address,
    input wire [63:0] write_data,
    input wire request, test,
    input wire [31:0] weights,
    input wire [5:0] read_address,
    input wire [63:0] test_activations,
    output wire ready, test_ready,
    output wire [LANES*15-1:0] sums,
    output wire [14:0] test_sum,
    input wire ternary,
    input wire [31:0] first_weights,
    input wire single_position
);
    localparam [LANE_BITS-1:0] LAST_LANE = LANE_BITS'(LANES-1);
    localparam [LANE_BITS+5:0] TEST_ADDRESS = {LANE_BITS+6{1'b1}};
    localparam SHORT_SINGLE = TRIT_DOT == 2 && LANES == 4;
    localparam PAYLOAD_BITS = TERNARY_FFN != 0 ? 72 : 39;
    localparam COMMAND_BITS = PAYLOAD_BITS;

    wire [COMMAND_BITS-1:0] command;
    wire have_command, command_valid;
    reg [COMMAND_BITS-1:0] staged_command;
    reg command_pending;
    reg result_pending;
    wire launch_command;
    reg active, testing, issue_single;
    reg [LANE_BITS-1:0] issue_lane;
    reg [5:0] vector_address;
    reg [31:0] active_weights, active_first_weights, fetched_weights;
    reg active_ternary, fetched_ternary, fetch_first, fetch_lane_done;
    reg [1:0] issue_quarter;
    reg fetch_valid, fetch_last, fetch_test;
    // Visit all four activation words for one position before advancing to
    // the next position. One accumulator can retire the entire 32-weight dot.
    localparam PACKED_TRIT_INPUT = TRIT_DOT == 2;
    wire quartered = active_ternary && !PACKED_TRIT_INPUT;
    wire first_quarter = !quartered || issue_quarter == 0;
    wire last_quarter = !quartered || issue_quarter == 3;
    wire issue_last = active && (testing || ((issue_single || issue_lane == LAST_LANE) && last_quarter));
    wire issue_penultimate = active && !testing && (quartered ?
        issue_lane == LAST_LANE && issue_quarter == 2 : LANES > 1 && issue_lane == LAST_LANE-1'b1);
    // Fetch the next command a lane early, allowing a register after the
    // FIFO's BRAM output without delaying the next weight word.
    wire pop = have_command && !command_valid && !command_pending &&
               (!active || issue_last || issue_penultimate);
    // Encode the diagnostic address before the CDC. In the DSP domain
    // the captured address only needs an enable, with no bit-set logic.
    // Packed trits address 32 coordinates at once. Their low address bits
    // are unused; park weight bit zero there so both command formats can
    // carry the scalar flag in the same bit without widening the BRAM FIFO.
    wire [5:0] command_address = test ? TEST_ADDRESS[5:0] :
        SHORT_SINGLE && ternary ? {read_address[5:1],first_weights[0]} : read_address;
    wire [31:0] command_first_weights = SHORT_SINGLE ?
        {first_weights[31:1],single_position && !test} : first_weights;
    wire [31:0] staged_first_weights = 32'(staged_command >> 39);
    wire [PAYLOAD_BITS-1:0] payload = PAYLOAD_BITS'({ternary && !test,command_first_weights,test,weights,command_address});
    tang_dot_fifo #(.WIDTH(COMMAND_BITS)) commands (
        .write_clk(clk), .write_resetn(resetn), .push(test || request),
        .write_data(payload), .read_clk(fast_clk),
        .read_resetn(fast_resetn), .pop(pop), .available(have_command),
        .valid(command_valid), .read_data(command)
    );
    // The two arithmetic pipelines can have different latencies. Drain the
    // previous format at a transition so mixed requests retire in FIFO order.
    generate if (TRIT_DOT) begin: format_barrier
        reg [4:0] outstanding;
        reg drained, change_format, dispatch;
        always @(posedge fast_clk) begin
            if (command_valid) change_format <= command[PAYLOAD_BITS-1] != active_ternary;
            dispatch <= fast_resetn && command_pending && !dispatch && (drained || !change_format);
            if (!fast_resetn) begin
                outstanding <= 0;
                drained <= 1;
            end
            else case ({launch_command, result_pending})
                2'b10: begin outstanding <= outstanding + 1'b1; drained <= 0; end
                2'b01: begin outstanding <= outstanding - 1'b1; drained <= outstanding == 1; end
                default: ;
            endcase
        end
        assign launch_command = dispatch;
    end else assign launch_command = command_pending;
    endgenerate
    always @(posedge fast_clk) begin
        staged_command <= command;
        command_pending <= fast_resetn && (command_valid || (command_pending && !launch_command));
        if (!fast_resetn) active <= 0;
        else if (launch_command) begin
            active <= 1;
            testing <= staged_command[38];
            issue_single <= SHORT_SINGLE && staged_first_weights[0];
            active_weights <= staged_command[37:6];
            active_ternary <= TERNARY_FFN != 0 && staged_command[PAYLOAD_BITS-1];
            active_first_weights <= SHORT_SINGLE ?
                {staged_first_weights[31:1],staged_command[0]} : staged_first_weights;
            issue_lane <= staged_command[38] ? TEST_ADDRESS[LANE_BITS+5:6] : 0;
            issue_quarter <= 0;
            vector_address <= staged_command[5:0];
        end else if (active) begin
            if (issue_last) active <= 0;
            else if (last_quarter) issue_lane <= issue_lane + 1'b1;
            if (active_ternary) issue_quarter <= issue_quarter + 1'b1;
        end

        fetch_valid <= fast_resetn && active;
        fetch_last <= issue_last;
        fetch_test <= testing;
        if (active_ternary)
            fetched_weights <= {16'b0, issue_quarter[0] ?
                (issue_quarter[1] ? active_weights[31:16] : active_first_weights[31:16]) :
                (issue_quarter[1] ? active_weights[15:0] : active_first_weights[15:0])};
        else fetched_weights <= active_weights;
        fetched_ternary <= active_ternary;
        fetch_first <= first_quarter;
        fetch_lane_done <= last_quarter;
    end

    (* ram_style = "block" *) reg [63:0] activations [0:(1 << (LANE_BITS+6))-1];
    wire [5:0] read_word = quartered ? {vector_address[5:2],issue_quarter} :
        (active_ternary && PACKED_TRIT_INPUT ? {2'b0,vector_address[5:2]} : vector_address);
    reg [63:0] word_at_index;
    always @(posedge clk) begin
        if (test) activations[TEST_ADDRESS] <= test_activations;
        else if (write_activation) activations[write_address] <= write_data;
    end
    always @(posedge fast_clk) if (active) word_at_index <= activations[{issue_lane,read_word}];

    reg [31:0] dot_weights;
    (* keep *) reg [63:0] dot_activations;
    reg dot_start, dot_ternary;
    reg [8:0] last_pipe, test_pipe, first_pipe, lane_done_pipe;
    always @(posedge fast_clk) begin
        dot_weights <= fetched_weights;
        dot_activations <= word_at_index;
        dot_ternary <= fetched_ternary;
        dot_start <= fetch_valid;
        last_pipe <= {last_pipe[7:0],fetch_last};
        test_pipe <= {test_pipe[7:0],fetch_test};
        first_pipe <= {first_pipe[7:0],fetch_first};
        lane_done_pipe <= {lane_done_pipe[7:0],fetch_lane_done};
    end

    wire sum_valid;
    wire [14:0] sum;
    tang_dot_dsp #(.TERNARY_FFN(TERNARY_FFN && !TRIT_DOT)) dot (
        .clk(fast_clk), .resetn(fast_resetn), .start(dot_start && !(TRIT_DOT && dot_ternary)), .weights(dot_weights),
        .activations(dot_activations), .ready(sum_valid), .dot(sum),
        .ternary(dot_ternary)
    );
    wire retire_lane, retire_last, retire_test;
    wire [14:0] lane_sum;
    generate if (PACKED_TRIT_INPUT) begin: one_trit_dot
        reg [63:0] fetched_group, dot_group;
        always @(posedge fast_clk) begin
            fetched_group <= {active_weights,active_first_weights};
            dot_group <= fetched_group;
        end
        wire trit_ready, trit_last;
        wire [14:0] trit_sum;
        tang_one_trit_dot32 block32(
            .clk(fast_clk), .resetn(fast_resetn), .valid(dot_start && dot_ternary),
            .last_lane(last_pipe[0]), .weights(dot_group), .activations(dot_activations),
            .ready(trit_ready), .output_last_lane(trit_last), .result(trit_sum)
        );
        assign lane_sum = trit_ready ? trit_sum : sum;
        assign retire_lane = trit_ready || sum_valid;
        assign retire_last = trit_ready ? trit_last : last_pipe[8];
        assign retire_test = !trit_ready && test_pipe[8];
    end else if (TRIT_DOT) begin: trit_dot
        wire trit_ready, trit_last;
        wire [14:0] trit_sum;
        tang_trit_dot32 block32(
            .clk(fast_clk), .resetn(fast_resetn), .valid(dot_start && dot_ternary),
            .last_quarter(lane_done_pipe[0]), .last_lane(last_pipe[0]),
            .weights(dot_weights[15:0]), .activations(dot_activations),
            .ready(trit_ready), .output_last_lane(trit_last), .result(trit_sum)
        );
        assign lane_sum = trit_ready ? trit_sum : sum;
        assign retire_lane = trit_ready || sum_valid;
        assign retire_last = trit_ready ? trit_last : last_pipe[8];
        assign retire_test = !trit_ready && test_pipe[8];
    end else if (TERNARY_FFN) begin: block_dot
        reg [14:0] partial_sum, complete_sum;
        reg complete_lane, complete_last, complete_test;
        wire [14:0] next_sum = first_pipe[8] ? sum : partial_sum + sum;
        // Keep the carry chain local. The next stage can route the completed
        // sum to the position collector or the result FIFO.
        assign lane_sum = complete_sum;
        assign retire_lane = complete_lane;
        assign retire_last = complete_last;
        assign retire_test = complete_test;
        always @(posedge fast_clk) begin
            if (sum_valid) partial_sum <= next_sum;
            complete_sum <= next_sum;
            complete_lane <= fast_resetn && sum_valid && lane_done_pipe[8];
            complete_last <= last_pipe[8];
            complete_test <= test_pipe[8];
        end
    end else begin: word_dot
        assign retire_lane = sum_valid;
        assign retire_last = last_pipe[8];
        assign retire_test = test_pipe[8];
        assign lane_sum = sum;
    end endgenerate
    localparam PREVIOUS_BITS = (LANES == 1 ? 1 : LANES - 1) * 15;
    reg [PREVIOUS_BITS-1:0] earlier_sums;
    always @(posedge fast_clk)
        if (retire_lane) earlier_sums <= PREVIOUS_BITS'({lane_sum,earlier_sums} >> 15);
    wire [LANES*15-1:0] collected_sums = LANES == 1 ? lane_sum : {lane_sum,earlier_sums};
    // A single-position command retires its first and last lane together.
    // Full packets already have lane zero in the low end of the shift register.
    reg first_result;
    always @(posedge fast_clk) begin
        if (!fast_resetn) first_result <= 1;
        else if (retire_lane) first_result <= retire_last;
    end

    wire result_valid, result_test;
    wire [LANES*15-1:0] received_sums;
    reg [LANES*15:0] result_packet;
    // End the DSP pipeline before the FIFO's address and write enable.
    always @(posedge fast_clk) begin
        result_pending <= fast_resetn && retire_lane && retire_last;
        result_packet <= {retire_test,collected_sums};
        if (SHORT_SINGLE && first_result) result_packet[14:0] <= lane_sum;
    end
    tang_dot_fifo #(.WIDTH(LANES*15+1), .STREAM_READ(SHORT_SINGLE)) results (
        .write_clk(fast_clk), .write_resetn(fast_resetn), .push(result_pending),
        .write_data(result_packet), .read_clk(clk), .read_resetn(resetn),
        .pop(1'b1), .available(), .valid(result_valid), .read_data({result_test,received_sums})
    );
    // Isolate the BRAM output from the six fabric accumulators.
    reg host_ready, host_test_ready;
    reg [LANES*15-1:0] host_sums;
    always @(posedge clk) begin
        host_ready <= resetn && result_valid && !result_test;
        host_test_ready <= resetn && result_valid && result_test;
        host_sums <= received_sums;
    end
    assign sums = host_sums;
    assign ready = host_ready;
    assign test_ready = host_test_ready;
    assign test_sum = sums[LANES*15-1 -: 15];
endmodule

module tang_dot_dsp #(
    parameter TERNARY_FFN = 0
) (
    input wire clk, resetn, start,
    input wire [31:0] weights,
    input wire [63:0] activations,
    output wire ready,
    output reg signed [14:0] dot,
    input wire ternary
);
    wire signed [11:0] products[0:7];
    reg signed [11:0] captured_products[0:7];
    reg [6:0] pair_low[0:3], pair_high[0:3];
    reg signed [12:0] pairs[0:3];
    reg signed [13:0] left, right;
    reg [7:0] valid;
    reg [4:0] mode;
    assign ready = valid[7];
    always @(posedge clk) begin
        valid <= resetn ? {valid[6:0],start} : 0;
        mode <= {mode[3:0],ternary};
        left <= pairs[0] + pairs[1];
        right <= pairs[2] + pairs[3];
        dot <= left + right;
    end
    genvar i;
    generate for (i=0;i<4;i=i+1) begin: pair
        wire [11:0] a = captured_products[2*i], b = captured_products[2*i+1];
        wire [6:0] high_with_carry = pair_high[i] + {6'b0,pair_low[i][6]};
        wire signed [11:0] ternary_pair;
        reg signed [11:0] ternary_captured, ternary_aligned;
        if (TERNARY_FFN != 0) begin: trits
            tang_ternary_pair pair_products(
                .clk(clk), .low_weight(weights[4*i +: 2]), .high_weight(weights[4*i+2 +: 2]),
                .low_activation(activations[16*i +: 8]), .high_activation(activations[16*i+8 +: 8]),
                .sum(ternary_pair)
            );
        end else assign ternary_pair = 0;
        // Capture the DSP outputs, then add each half before propagating
        // the carry. This bounds the first carry chain at 216 MHz.
        always @(posedge clk) begin
            captured_products[2*i] <= products[2*i];
            captured_products[2*i+1] <= products[2*i+1];
            ternary_captured <= ternary_pair;
            ternary_aligned <= ternary_captured;
            pair_low[i] <= {1'b0,a[5:0]} + {1'b0,b[5:0]};
            pair_high[i] <= {a[11],a[11:6]} + {b[11],b[11:6]};
            pairs[i] <= TERNARY_FFN != 0 && mode[4] ?
                {ternary_aligned[11],ternary_aligned} : {high_with_carry,pair_low[i][5:0]};
        end
    end endgenerate
    generate for (i=0;i<8;i=i+1) begin: mul
        wire [3:0] w = weights[4*i +: 4] ^ 4'h8;
        wire [7:0] a = activations[8*i +: 8];
`ifdef TANG_SIM
        reg signed [11:0] ab, pipe, out;
        always @(posedge clk) begin
            ab <= $signed(w) * $signed(a);
            pipe <= ab;
            out <= pipe;
        end
        assign products[i] = out;
`else
        wire [17:0] product;
        MULT9X9 #(.AREG(1'b1),.BREG(1'b1),.PIPE_REG(1'b1),.OUT_REG(1'b1)) multiply(
            .A({{5{w[3]}},w}), .B({a[7],a}), .DOUT(product), .SOA(), .SOB(),
            .ASIGN(1'b1), .BSIGN(1'b1), .ASEL(1'b0), .BSEL(1'b0), .SIA(9'd0), .SIB(9'd0),
            .CLK(clk), .CE(1'b1), .RESET(1'b0)
        );
        assign products[i] = product[11:0];
`endif
    end endgenerate
endmodule

// A pair of trits shares the reduction stages used by two Q4 products.
module tang_ternary_pair (
    input wire clk,
    input wire [1:0] low_weight, high_weight,
    input wire [7:0] low_activation, high_activation,
    output wire signed [11:0] sum
);
    reg [8:0] low_term, high_term;
    reg [1:0] correction;
    reg [5:0] lower, upper;
    reg [9:0] pair_sum;
    wire [5:0] upper_with_carry = upper + {4'b0,lower[5:4]};
    always @(posedge clk) begin
        // Form -x as ~x + 1 and fold the +1 into the low part of the sum.
        // Use nine bits per term so that -(-128) is represented exactly.
        low_term <= low_weight[0] ? ({low_activation[7],low_activation} ^ {9{low_weight[1]}}) : 9'b0;
        high_term <= high_weight[0] ? ({high_activation[7],high_activation} ^ {9{high_weight[1]}}) : 9'b0;
        correction <= {1'b0,(&low_weight)} + {1'b0,(&high_weight)};
        lower <= {2'b0,low_term[3:0]} + {2'b0,high_term[3:0]} + {4'b0,correction};
        upper <= {low_term[8],low_term[8:4]} + {high_term[8],high_term[8:4]};
        pair_sum <= {upper_with_carry,lower[3:0]};
    end
    assign sum = {{2{pair_sum[9]}},pair_sum};
endmodule
