// Convert and scale up to six Q4 integer sums using the common FP32
// pipelines. A group retires before the sequencer advances to the next group,
// preserving the two rounded products and the accumulation order in each row.
module tang_matrix_scale #(
    parameter LANES = 6,
    parameter LANE_BITS = LANES <= 2 ? 1 : $clog2(LANES),
    parameter SYNC_INPUTS = 0
) (
    input wire clk, resetn, start,
    input wire [LANE_BITS-1:0] first_lane, last_lane,
    input wire [LANES*17-1:0] integer_sums,
    input wire [31:0] weight_scale,
    output wire [LANE_BITS-1:0] activation_lane, previous_lane,
    input wire [31:0] activation_scale, previous_sum,
    input wire [LANE_BITS-1:0] result_lane,
    output reg [31:0] result,
    output reg nonfinite, done,
    output wire mul_start,
    output wire [31:0] mul_a, mul_b,
    input wire mul_complete,
    input wire [31:0] mul_value,
    output wire add_start,
    output wire [31:0] add_a, add_b,
    output wire accumulated,
    output wire [LANE_BITS-1:0] accumulated_lane,
    input wire add_complete,
    input wire [31:0] add_value
);
    reg active, issuing;
    reg [LANE_BITS-1:0] issue_lane;
    wire [16:0] picked = integer_sums[17*issue_lane+:17];
    reg absolute_valid, shift_valid, weight_valid;
    reg [16:0] magnitude, magnitude_to_shift;
    reg [4:0] shift;
    wire [4:0] leading;
    wire [16:0] normalized = magnitude_to_shift << shift;
    reg [2:0] negative;
    reg [LANE_BITS-1:0] absolute_lane, shift_lane, weight_lane;
    reg [31:0] weight_operand;
    countLeadingZeros #(17,5) scan_integer(magnitude, leading);

    reg [LANE_BITS:0] multiply_tags [0:8];
    reg [LANE_BITS-1:0] add_tags [0:8];
    wire activation_return = multiply_tags[8][LANE_BITS];
    wire [LANE_BITS-1:0] returned_lane = multiply_tags[8][LANE_BITS-1:0];
    // Prime the synchronous memories a cycle ahead of each product return.
    assign activation_lane = SYNC_INPUTS ? multiply_tags[7][LANE_BITS-1:0] : returned_lane;
    assign previous_lane = activation_lane;
    // Weight products finish after all integer lanes have issued. The FP
    // units capture these handoffs, so a second input register is redundant.
    wire activation_start = resetn && active && mul_complete && !activation_return;
    assign mul_start = weight_valid || activation_start;
    assign mul_a = activation_start ? mul_value : weight_operand;
    assign mul_b = activation_start ? activation_scale : weight_scale;
    assign add_start = resetn && active && mul_complete && activation_return;
    assign add_a = previous_sum;
    assign add_b = mul_value;
    assign accumulated = resetn && active && add_complete;
    assign accumulated_lane = add_tags[8];
    reg [31:0] sums [0:LANES-1];
    wire [31:0] lane_sum = sums[result_lane];

    integer i;
    always @(posedge clk) begin
        result <= lane_sum;
        nonfinite <= &lane_sum[30:23];
        absolute_valid <= resetn && issuing;
        shift_valid <= resetn && absolute_valid;
        weight_valid <= resetn && shift_valid;
        if (issuing) begin
            absolute_lane <= issue_lane;
            magnitude <= picked[16] ? -picked : picked;
        end
        negative <= {negative[1:0],picked[16]};
        if (absolute_valid) begin
            shift_lane <= absolute_lane;
            magnitude_to_shift <= magnitude;
            shift <= leading;
        end
        if (shift_valid) begin
            weight_lane <= shift_lane;
            weight_operand <= magnitude_to_shift == 0 ? 32'b0 :
                {negative[1],8'd143-{3'b0,shift},normalized[15:0],7'b0};
        end
        multiply_tags[0] <= {activation_start, activation_start ? returned_lane : weight_lane};
        for (i=1; i<9; i=i+1) multiply_tags[i] <= multiply_tags[i-1];
        add_tags[0] <= returned_lane;
        for (i=1; i<9; i=i+1) add_tags[i] <= add_tags[i-1];

        done <= 0;
        if (!resetn) begin
            active <= 0;
            issuing <= 0;
        end else if (start) begin
            active <= 1;
            issuing <= 1;
            issue_lane <= first_lane;
        end else begin
            if (issuing) begin
                if (issue_lane == last_lane) issuing <= 0;
                else issue_lane <= issue_lane + 1'b1;
            end
            if (accumulated) begin
                sums[accumulated_lane] <= add_value;
                if (accumulated_lane == last_lane) begin
                    active <= 0;
                    done <= 1;
                end
            end
        end
    end
endmodule
