// One 32-term dot accepts four valid beats of eight INT8 activations each.
// Weight codes are the TNG3 codes (01 = +1, 11 = -1). Internally a digit
// has independent plus and minus rails, so negation simply exchanges them.
module tang_trit_dot32 (
    input wire clk, resetn, valid, last_quarter, last_lane,
    input wire [15:0] weights,
    input wire [63:0] activations,
    output wire ready, output_last_lane,
    output wire signed [14:0] result
);
    // Nine balanced digits cover +/-9841. The extreme legal dot is +/-4096.
    localparam DIGITS = 9, WIDTH = 2*DIGITS;
    localparam ENCODE_STAGES = 2, REDUCE_STAGES = 8, COLLECT_STAGES = 1;
    localparam QUARTER_STAGES = ENCODE_STAGES + REDUCE_STAGES;
    localparam RESULT_STAGES = COLLECT_STAGES + REDUCE_STAGES + 2*DIGITS + 4;

    function automatic [11:0] encode_byte(input integer byte_code);
        integer biased, digit;
        begin
            // 364 = 1 + 3 + ... + 3^5. Subtracting one from each base-3
            // digit of (x + 364) gives the six balanced digits of signed x.
            biased = (byte_code < 128 ? byte_code : byte_code-256) + 364;
            for (integer j=0; j<6; j=j+1) begin
                digit = biased % 3;
                encode_byte[2*j +: 2] = {digit == 0, digit == 2};
                biased = biased / 3;
            end
        end
    endfunction

    (* ram_style="block" *) reg [11:0] codebook [0:255];
    initial for (integer i=0; i<256; i=i+1) codebook[i] = encode_byte(i);
    wire [8*WIDTH-1:0] products;
    for (genvar i=0; i<8; i=i+1) begin: product
        reg [11:0] encoded, scaled;
        reg positive, negative;
        always @(posedge clk) begin
            encoded <= codebook[activations[8*i +: 8]];
            positive <= weights[2*i +: 2] == 2'b01;
            negative <= weights[2*i +: 2] == 2'b11;
        end
        for (genvar d=0; d<6; d=d+1) begin: digit
            always @(posedge clk) begin
                scaled[2*d]   <= (positive && encoded[2*d])   || (negative && encoded[2*d+1]);
                scaled[2*d+1] <= (positive && encoded[2*d+1]) || (negative && encoded[2*d]);
            end
        end
        assign products[WIDTH*i +: WIDTH] = {{(WIDTH-12){1'b0}}, scaled};
    end

    wire [2*WIDTH-1:0] quarter;
    tang_trit_reduce8 #(DIGITS) reduce_quarter(clk, products, quarter);
    reg [QUARTER_STAGES-1:0] quarter_valid, quarter_end, lane_end;
    always @(posedge clk) begin
        quarter_valid <= resetn ? {quarter_valid[QUARTER_STAGES-2:0], valid} : 0;
        quarter_end <= {quarter_end[QUARTER_STAGES-2:0], last_quarter};
        lane_end <= {lane_end[QUARTER_STAGES-2:0], last_lane};
    end

    reg [6*WIDTH-1:0] previous_quarters;
    reg [8*WIDTH-1:0] block_terms;
    always @(posedge clk) begin
        if (quarter_valid[QUARTER_STAGES-1])
            previous_quarters <= {quarter, previous_quarters[6*WIDTH-1:2*WIDTH]};
        block_terms <= {quarter, previous_quarters};
    end
    wire [2*WIDTH-1:0] rows;
    tang_trit_reduce8 #(DIGITS) reduce_block(clk, block_terms, rows);

    // Resolve the two remaining rows one digit per pipeline stage. Every
    // stage consumes the incoming balanced carry and emits a canonical digit.
    wire [2*DIGITS+1:0] carry;
    wire [WIDTH-1:0] canonical;
    assign carry[1:0] = 0;
    for (genvar d=0; d<DIGITS; d=d+1) begin: normalize
        wire [3:0] operands;
        wire [1:0] digit_sum;
        tang_trit_delay #(4, 2*d) wait_carry(clk,
            {rows[WIDTH+2*d +: 2], rows[2*d +: 2]}, operands);
        tang_trit_add3 add(clk, operands[1:0], operands[3:2], carry[2*d +: 2],
            digit_sum, carry[2*d+2 +: 2]);
        tang_trit_delay #(2, 2*(DIGITS-1-d)) align(clk, digit_sum, canonical[2*d +: 2]);
    end

    // Decode triples at their actual place values, then add all three
    // contributions exactly. Four registers separate lookup and binary carry.
    wire [14:0] contribution [0:2];
    for (genvar k=0; k<3; k=k+1) begin: decode
        localparam PLACE = k == 0 ? 1 : k == 1 ? 27 : 729;
        function automatic [14:0] value(input integer bits);
            integer weight, total;
            begin
                weight = PLACE;
                total = 0;
                for (integer j=0; j<3; j=j+1) begin
                    if (bits & (1 << (2*j))) total = total + weight;
                    if (bits & (2 << (2*j))) total = total - weight;
                    weight = weight * 3;
                end
                value = 15'(total);
            end
        endfunction
        reg [14:0] lookup [0:63];
        initial for (integer i=0; i<64; i=i+1) lookup[i] = value(i);
        reg [14:0] word;
        always @(posedge clk) word <= lookup[canonical[6*k +: 6]];
        assign contribution[k] = word;
    end
    reg [14:0] binary_sum, binary_carry;
    reg [7:0] low, high;
    reg [14:0] binary_result;
    always @(posedge clk) begin
        binary_sum <= contribution[0] ^ contribution[1] ^ contribution[2];
        binary_carry <= ((contribution[0] & contribution[1]) |
                         (contribution[0] & contribution[2]) |
                         (contribution[1] & contribution[2])) << 1;
        low <= {1'b0, binary_sum[6:0]} + {1'b0, binary_carry[6:0]};
        high <= binary_sum[14:7] + binary_carry[14:7];
        binary_result <= {high + {7'b0, low[7]}, low[6:0]};
    end
    reg [RESULT_STAGES-1:0] finished, final_lane;
    always @(posedge clk) begin
        finished <= resetn ? {finished[RESULT_STAGES-2:0],
                        quarter_valid[QUARTER_STAGES-1] && quarter_end[QUARTER_STAGES-1]} : 0;
        final_lane <= {final_lane[RESULT_STAGES-2:0], lane_end[QUARTER_STAGES-1]};
    end
    assign ready = finished[RESULT_STAGES-1];
    assign output_last_lane = final_lane[RESULT_STAGES-1];
    assign result = binary_result;
endmodule

// Each output digit satisfies a+b+c = sum+3*carry. The first LUT stage
// classifies the two inputs. The second merges the third digit. Two rails
// (positive, negative) are mutually exclusive on every input and output.
module tang_trit_add3 (
    input wire clk,
    input wire [1:0] a, b, c,
    output reg [1:0] sum, carry
);
    wire a_zero = !(|a), b_zero = !(|b);
    wire one_plus = (a[0] && b_zero) || (b[0] && a_zero);
    wire one_minus = (a[1] && b_zero) || (b[1] && a_zero);
    reg single_plus, single_minus, double_plus, double_minus, residue_zero;
    reg residue_plus, residue_minus;
    reg [1:0] third;
    reg third_zero;
    always @(posedge clk) begin
        single_plus <= one_plus;
        single_minus <= one_minus;
        double_plus <= a[0] && b[0];
        double_minus <= a[1] && b[1];
        residue_plus <= one_plus || (a[1] && b[1]);
        residue_minus <= one_minus || (a[0] && b[0]);
        residue_zero <= a == {b[0], b[1]};
        third <= c;
        third_zero <= !(|c);
        sum[0] <= (residue_zero && third[0]) || (residue_plus && third_zero) ||
                  (residue_minus && third[1]);
        sum[1] <= (residue_zero && third[1]) || (residue_minus && third_zero) ||
                  (residue_plus && third[0]);
        carry[0] <= (double_plus && !third[1]) || (single_plus && third[0]);
        carry[1] <= (double_minus && !third[0]) || (single_minus && third[1]);
    end
endmodule

module tang_trit_delay #(parameter WIDTH=2, STAGES=1) (
    input wire clk, input wire [WIDTH-1:0] data, output wire [WIDTH-1:0] delayed
);
    wire [WIDTH-1:0] pipe [0:STAGES];
    assign pipe[0] = data;
    for (genvar s=0; s<STAGES; s=s+1) begin: stage
        reg [WIDTH-1:0] q;
        always @(posedge clk) q <= pipe[s];
        assign pipe[s+1] = q;
    end
    assign delayed = pipe[STAGES];
endmodule

module tang_trit_compress #(parameter DIGITS=9, localparam W=2*DIGITS) (
    input wire clk, input wire [W-1:0] a, b, c, output wire [W-1:0] sum, shifted_carry
);
    wire [W-1:0] carry;
    for (genvar j=0; j<DIGITS; j=j+1) begin: digit
        tang_trit_add3 add(clk, a[2*j +: 2], b[2*j +: 2], c[2*j +: 2],
            sum[2*j +: 2], carry[2*j +: 2]);
    end
    assign shifted_carry = carry << 2;
endmodule

// A carry-save tree accepts eight numbers per clock. Carry moves one
// ternary place to the left at each compressor, with no ripple between LUTs.
module tang_trit_reduce8 #(parameter DIGITS=9, localparam W=2*DIGITS) (
    input wire clk, input wire [8*W-1:0] terms, output wire [2*W-1:0] rows
);
    wire [6*W-1:0] six;
    wire [4*W-1:0] four;
    wire [3*W-1:0] three;
    for (genvar i=0; i<2; i=i+1) begin: group
        tang_trit_compress #(DIGITS) first(clk, terms[(3*i)*W +: W],
            terms[(3*i+1)*W +: W], terms[(3*i+2)*W +: W], six[(2*i)*W +: W], six[(2*i+1)*W +: W]);
        tang_trit_compress #(DIGITS) second(clk, six[(3*i)*W +: W],
            six[(3*i+1)*W +: W], six[(3*i+2)*W +: W], four[(2*i)*W +: W], four[(2*i+1)*W +: W]);
    end
    tang_trit_delay #(2*W, 2) keep_two(clk, terms[6*W +: 2*W], six[4*W +: 2*W]);
    tang_trit_compress #(DIGITS) third(clk, four[0 +: W], four[W +: W], four[2*W +: W],
        three[0 +: W], three[W +: W]);
    tang_trit_delay #(W, 2) keep_one(clk, four[3*W +: W], three[2*W +: W]);
    tang_trit_compress #(DIGITS) fourth(clk, three[0 +: W], three[W +: W], three[2*W +: W],
        rows[0 +: W], rows[W +: W]);
endmodule
