// The board's floating point path preserves the order and rounding of the
// PicoCalc implementation. Multiply and add are separate operations.
module tang_fp32 #(parameter SCALAR_EXP=1) (
    input wire clk, resetn, start,
    input wire [2:0] operation,
    input wire [31:0] a, b,
    output wire complete,
    output reg [31:0] result,
    // The attention sequencer can use the adder while the scalar unit
    // multiplies the next pair. It drains these additions before using ADD.
    input wire add_start, add_subtract,
    input wire [31:0] add_a, add_b,
    output wire add_complete,
    output wire [31:0] add_value,
    input wire mul_start,
    input wire [31:0] mul_a, mul_b,
    output wire mul_complete,
    output wire [31:0] mul_value,
    output wire [32:0] mul_registered_b,
    input wire exp_start,
    input wire [31:0] exp_input,
    output wire exp_complete,
    output wire [31:0] exp_value
);
    localparam ADD=0, SUB=1, MUL=2, DIV=3, SQRT=4, INTEGER=5, EXP=6;
    localparam IDLE=0, CONVERT=1, CALCULATE=2, WAIT_DIV=3, ROUND_PACK=4, RETURN=5, WAIT_EXP=6,
        ROUND_PREPARE=7, WAIT_ADD=8, INTEGER_SCAN=9, INTEGER_PACK=10, ROUND_SHIFT=11, ROUND_SUBNORMAL=12,
        CONVERT_SUBNORMAL=13, START_EXP=14, ROUND_CLASSIFY=15, INTEGER_ABSOLUTE=16, WAIT_PRODUCT=17;
    reg [4:0] step;
    reg [2:0] op;
    reg [31:0] raw_a, raw_b;
    wire [32:0] rec_a, rec_b;
    wire subnormal_a = raw_a[30:23] == 0 && raw_a[22:0] != 0;
    wire subnormal_b = raw_b[30:23] == 0 && raw_b[22:0] != 0;
    wire stream_scan, stream_decode;
    wire scalar_scan = step == CONVERT && (subnormal_a || subnormal_b);
    wire scalar_decode = step == CONVERT_SUBNORMAL || (step == CONVERT && !scalar_scan);
    wire [41:0] raw_mul;
    wire [40:0] raw_div;
    reg [41:0] unrounded;
    wire div_complete;
    // The raw significand has two integer bits and a guard and sticky bit.
    // Normalize before rounding; the common normal case needs no barrel shift.
    wire [41:0] scalar_raw = op == MUL ? raw_mul : unrounded;
    wire normalize = scalar_raw[26];
    wire rounds_to_zero, overflows, stays_normal;
    wire [7:0] biased_byte;
    wire [4:0] subnormal_shift;
    tang_fp_pack_exponent pack_exponent(scalar_raw[36:27], normalize, rounds_to_zero,
        overflows, stays_normal, biased_byte, subnormal_shift);
    wire [25:0] significand = unrounded[26] ? {unrounded[26:2],|unrounded[1:0]} : unrounded[25:0];
    reg [25:0] denorm_sig, denorm_aligned;
    reg [4:0] denorm_shift;
    wire [25:0] shifted_denorm;
    tang_fp_shift_sticky shift_denorm(denorm_sig, denorm_shift, shifted_denorm);
    reg [30:0] rounded_bits;
    reg round_up;
    reg round_nan, round_infinite, round_zero, round_normal;
    reg [7:0] packed_exponent;
    // The integer input is a Q4 code or the sum of 32 Q4×INT8 products.
    // Seventeen signed bits cover the entire range, exactly in binary32.
    reg [16:0] int_magnitude;
    reg [4:0] int_shift;
    wire [4:0] leading;
    wire [16:0] normalized_integer = int_magnitude << int_shift;
    countLeadingZeros #(17,5) scan_integer(int_magnitude, leading);
    assign complete = step == RETURN;

    tang_fp_operand operand_a(clk, mul_start, stream_scan, stream_decode, mul_a,
        scalar_scan, scalar_decode, raw_a, rec_a);
    tang_fp_operand operand_b(clk, mul_start, stream_scan, stream_decode, mul_b,
        scalar_scan, scalar_decode, raw_b, rec_b);
    wire scalar_add = start && step == IDLE && (operation == ADD || operation == SUB);
    reg adder_start, adder_subtract;
    reg [31:0] adder_a, adder_b;
    // Separate the sequencer's operand mux from the FP32 magnitude comparison.
    always @(posedge clk) begin
        adder_start <= resetn && (add_start || scalar_add);
        adder_subtract <= add_start ? add_subtract : scalar_add && operation == SUB;
        adder_a <= add_start ? add_a : a;
        adder_b <= add_start ? add_b : b;
    end
    tang_fp_add adder(clk, resetn, adder_start, adder_subtract,
                      adder_a, adder_b, add_complete, add_value);
    // The scalar and stream paths share the DSP. The sequencer drains the
    // stream before starting another scalar operation.
    tang_fp_mul_stream stream(clk, resetn, mul_start, stream_scan, stream_decode,
        raw_mul, mul_complete, mul_value);
    tang_fp_raw_multiply multiplier(clk, rec_a, rec_b, raw_mul);
    tang_fp_divsqrt divider(
        .clk(clk), .resetn(resetn), .start(step == CALCULATE && (op == DIV || op == SQRT)),
        .sqrt(op == SQRT), .a(rec_a), .b(rec_b), .complete(div_complete), .raw(raw_div)
    );
    // Softmax can run EXP concurrently with scalar normalization by division.
    wire scalar_exp = SCALAR_EXP && step == START_EXP;
    tang_exp32 exponential(clk, resetn, scalar_exp || exp_start,
                           scalar_exp ? raw_a : exp_input, exp_complete, exp_value);

    assign mul_registered_b = rec_b;

    always @(posedge clk) begin
        if (!resetn) step <= IDLE;
        else case (step)
            IDLE: if (start) begin
                raw_a <= a;
                raw_b <= b;
                op <= operation;
                if (operation == INTEGER) step <= INTEGER_ABSOLUTE;
                else step <= SCALAR_EXP && operation == EXP ? START_EXP :
                             operation <= SUB ? WAIT_ADD : CONVERT;
            end
            INTEGER_ABSOLUTE: begin
                int_magnitude <= raw_a[16] ? -raw_a[16:0] : raw_a[16:0];
                step <= INTEGER_SCAN;
            end
            INTEGER_SCAN: begin int_shift <= leading; step <= INTEGER_PACK; end
            INTEGER_PACK: begin
                result <= int_magnitude == 0 ? 32'b0 :
                          {raw_a[16], 8'd143 - {3'b0,int_shift}, normalized_integer[15:0], 7'b0};
                step <= RETURN;
            end
            CONVERT, CONVERT_SUBNORMAL: begin
                step <= scalar_scan ? CONVERT_SUBNORMAL : CALCULATE;
            end
            CALCULATE: begin
                if (op == DIV || op == SQRT) step <= WAIT_DIV;
                else step <= WAIT_PRODUCT;
            end
            WAIT_PRODUCT: step <= ROUND_CLASSIFY;
            WAIT_DIV: if (div_complete) begin
                unrounded <= {1'b0,raw_div}; step <= ROUND_CLASSIFY;
            end
            ROUND_CLASSIFY: begin
                if (op == MUL) unrounded <= raw_mul;
                round_nan <= scalar_raw[41] || scalar_raw[40];
                round_infinite <= scalar_raw[39] || overflows;
                round_zero <= !scalar_raw[39] && (scalar_raw[38] || rounds_to_zero);
                round_normal <= stays_normal;
                packed_exponent <= biased_byte;
                denorm_shift <= subnormal_shift;
                step <= ROUND_PREPARE;
            end
            ROUND_PREPARE: begin
                if (round_nan) begin
                    result <= 32'h7fc00000; step <= RETURN;
                end else if (round_zero) begin
                    result <= {unrounded[37],31'b0}; step <= RETURN;
                end else if (round_infinite) begin
                    result <= {unrounded[37],31'h7f800000}; step <= RETURN;
                end else if (round_normal) begin
                    rounded_bits <= {packed_exponent,significand[24:2]};
                    round_up <= significand[1] && (significand[0] || significand[2]);
                    step <= ROUND_PACK;
                end else begin
                    denorm_sig <= significand;
                    step <= ROUND_SHIFT;
                end
            end
            ROUND_SHIFT: begin
                denorm_aligned <= shifted_denorm;
                step <= ROUND_SUBNORMAL;
            end
            ROUND_SUBNORMAL: begin
                rounded_bits <= {8'b0,denorm_aligned[24:2]};
                round_up <= denorm_aligned[1] && (denorm_aligned[2] || denorm_aligned[0]);
                step <= ROUND_PACK;
            end
            ROUND_PACK: begin
                // A carry from the fraction increments the exponent, including
                // promotion of a subnormal to the smallest normal number.
                result <= {unrounded[37],rounded_bits + {30'b0,round_up}};
                step <= RETURN;
            end
            START_EXP: step <= WAIT_EXP;
            WAIT_EXP: if (exp_complete) begin result <= exp_value; step <= RETURN; end
            WAIT_ADD: if (add_complete) begin result <= add_value; step <= RETURN; end
            RETURN: step <= IDLE;
            default: step <= IDLE;
        endcase
    end
endmodule

// Latch the recoded operands before the DSP input. The DSP captures the
// two mantissas and their product in consecutive cycles. Pipeline their
// sign, exponent and special-case flags alongside the product.
module tang_fp_raw_multiply (
    input wire clk,
    input wire [32:0] registered_a, registered_b,
    output wire [41:0] raw_product
);
    wire [23:0] significand_a = {|registered_a[31:29],registered_a[22:0]};
    wire [23:0] significand_b = {|registered_b[31:29],registered_b[22:0]};
    wire [47:0] product;
`ifdef TANG_SIM
    reg [23:0] a, b;
    reg [47:0] multiplied;
    always @(posedge clk) begin
        a <= significand_a;
        b <= significand_b;
        multiplied <= a * b;
    end
    assign product = multiplied;
`else
    wire [71:0] full_product;
    MULT36X36 #(.AREG(1'b1), .BREG(1'b1), .OUT0_REG(1'b1), .OUT1_REG(1'b1)) mantissas (
        .A({12'b0,significand_a}), .B({12'b0,significand_b}),
        .ASIGN(1'b0), .BSIGN(1'b0), .CE(1'b1), .CLK(clk), .RESET(1'b0), .DOUT(full_product)
    );
    assign product = full_product[47:0];
`endif
    wire a_nan = registered_a[31:29] == 3'b111;
    wire b_nan = registered_b[31:29] == 3'b111;
    wire a_infinite = registered_a[31:29] == 3'b110;
    wire b_infinite = registered_b[31:29] == 3'b110;
    wire a_zero = registered_a[31:29] == 0;
    wire b_zero = registered_b[31:29] == 0;
    reg invalid, nan, infinite, zero, negative;
    reg [9:0] exponent;
    reg [14:0] product_metadata;
    always @(posedge clk) begin
        invalid <= (a_nan && !registered_a[22]) || (b_nan && !registered_b[22]) ||
                   (a_infinite && b_zero) || (b_infinite && a_zero);
        nan <= a_nan || b_nan;
        infinite <= a_infinite || b_infinite;
        zero <= a_zero || b_zero;
        negative <= registered_a[32] ^ registered_b[32];
        exponent <= {1'b0,registered_a[31:23]} + {1'b0,registered_b[31:23]} - 10'd256;
        product_metadata <= {invalid,nan,infinite,zero,negative,exponent};
    end
    assign raw_product = {product_metadata,product[47:22],|product[21:0]};
endmodule

module tang_fp_recode (
    input wire [31:0] value,
    input wire [4:0] leading_zeros,
    output wire [32:0] recoded
);
    reg [8:0] exponent;
    reg [22:0] fraction;
    always @* begin
        fraction = value[22:0];
        case (value[30:23])
            0: begin
                exponent = 0;
                if (fraction != 0) begin
                    exponent = 9'd129 - {4'b0,leading_zeros};
                    fraction = (fraction << leading_zeros) << 1;
                end
            end
            255: exponent = fraction == 0 ? 9'h180 : 9'h1c0;
            default: exponent = 9'd129 + {1'b0,value[30:23]};
        endcase
    end
    assign recoded = {value[31],exponent,fraction};
endmodule

// Scalar and streaming work never need operand conversion at the same time.
// Both use the same leading-zero scan and significand shifter.
module tang_fp_operand (
    input wire clk, stream_start, stream_scan, stream_decode,
    input wire [31:0] stream_input,
    input wire scalar_scan, scalar_decode,
    input wire [31:0] scalar_input,
    output reg [32:0] registered
);
    reg [31:0] captured, stream_value;
    reg [4:0] leading_zeros;
    wire [4:0] zeros;
    wire [32:0] recoded;
    countLeadingZeros #(23,5) scan(stream_scan ? captured[22:0] : scalar_input[22:0], zeros);
    tang_fp_recode recode(stream_decode ? stream_value : scalar_input, leading_zeros, recoded);

    always @(posedge clk) begin
        if (stream_start) captured <= stream_input;
        if (stream_scan) stream_value <= captured;
        if (stream_scan || scalar_scan) leading_zeros <= zeros;
        if (stream_decode || scalar_decode) registered <= recoded;
    end
endmodule

// Match tang_fp32's streaming latencies so both heads can share MAC tags.
module tang_fp_attention_lane (
    input wire clk, resetn, mul_start,
    input wire [31:0] mul_a,
    input wire [32:0] mul_registered_b,
    output wire [31:0] mul_value,
    input wire add_start,
    input wire [31:0] add_a, add_b,
    output wire add_complete,
    output wire [31:0] add_value
);
    wire stream_scan, stream_decode;
    wire [32:0] rec_a;
    wire [41:0] raw_mul;
    reg adder_start;
    reg [31:0] adder_a, adder_b;

    tang_fp_operand operand_a(clk, mul_start, stream_scan, stream_decode, mul_a, 1'b0, 1'b0, 32'b0, rec_a);
    tang_fp_mul_stream stream(clk, resetn, mul_start, stream_scan, stream_decode, raw_mul, , mul_value);
    tang_fp_raw_multiply multiplier(clk, rec_a, mul_registered_b, raw_mul);
    tang_fp_add adder(clk, resetn, adder_start, 1'b0, adder_a, adder_b,
        add_complete, add_value);

    always @(posedge clk) begin
        adder_start <= resetn && add_start;
        adder_a <= add_a;
        adder_b <= add_b;
    end
endmodule

// Accept one IEEE binary32 pair per cycle. The product is rounded before it
// reaches the attention adder, including when the product is subnormal.
module tang_fp_mul_stream (
    input wire clk, resetn, start,
    output wire scan_operands, decode_operands,
    // The shared multiplier latches operands on decode_operands and
    // registers the raw product two clock edges later.
    input wire [41:0] unrounded,
    output wire complete,
    output reg [31:0] result
);
    reg [8:0] valid;
    assign scan_operands = valid[0];
    assign decode_operands = valid[1];

    wire normalize = unrounded[26];
    wire rounds_to_zero, overflows, stays_normal;
    wire [7:0] biased_byte;
    wire [4:0] subnormal_shift;
    tang_fp_pack_exponent pack_exponent(unrounded[36:27], normalize, rounds_to_zero,
        overflows, stays_normal, biased_byte, subnormal_shift);
    reg [25:0] significand, aligned;
    reg [4:0] shift;
    wire [25:0] shifted_significand;
    tang_fp_shift_sticky shift_product(significand, shift, shifted_significand);
    reg [7:0] exponent, aligned_exponent;
    reg [2:0] negative, nan, infinite, zero;
    reg [30:0] rounded_bits;
    reg round_up;
    assign complete = valid[8];

    always @(posedge clk) begin
        valid <= resetn ? {valid[7:0],start} : 0;
        if (valid[4]) begin
            significand <= normalize ? {unrounded[26:2],|unrounded[1:0]} : unrounded[25:0];
            exponent <= stays_normal ? biased_byte : 8'b0;
            shift <= stays_normal ? 5'b0 : subnormal_shift;
        end
        negative <= {negative[1:0],unrounded[37]};
        nan <= {nan[1:0],unrounded[41] || unrounded[40]};
        infinite <= {infinite[1:0],unrounded[39] || overflows};
        zero <= {zero[1:0],!unrounded[39] && (unrounded[38] || rounds_to_zero)};
        if (valid[5]) begin
            aligned <= shifted_significand;
            aligned_exponent <= exponent;
        end
        if (valid[6]) begin
            rounded_bits <= {aligned_exponent,aligned[24:2]};
            round_up <= aligned[1] && (aligned[2] || aligned[0]);
        end
        if (valid[7]) begin
            if (nan[2]) result <= 32'h7fc00000;
            else if (zero[2]) result <= {negative[2],31'b0};
            else if (infinite[2]) result <= {negative[2],31'h7f800000};
            else result <= {negative[2],rounded_bits + {30'b0,round_up}};
        end
    end
endmodule

// Shift the guard and sticky bits with the significand. The new low bit
// includes every discarded bit for round-to-nearest-even.
module tang_fp_shift_sticky #(parameter WIDTH=26) (
    input wire [WIDTH-1:0] significand,
    input wire [4:0] shift,
    output wire [WIDTH-1:0] aligned
);
    wire [WIDTH-1:0] bits [0:5];
    assign bits[0] = significand;
    assign aligned = bits[5];
    for (genvar stage=0; stage<5; stage=stage+1) begin: shift_stage
        localparam DISTANCE = 1 << stage;
        assign bits[stage+1] = shift[stage] ?
            {{DISTANCE{1'b0}},bits[stage][WIDTH-1:DISTANCE+1],|bits[stage][DISTANCE:0]} : bits[stage];
    end
endmodule

// Compare the recoded exponent to the packing boundaries directly. Only a
// value on the boundary needs the extra normalization bit for the decision.
module tang_fp_pack_exponent(
    input wire signed [9:0] exponent,
    input wire normalize,
    output wire rounds_to_zero, overflows, stays_normal,
    output wire [7:0] biased_byte,
    output wire [4:0] subnormal_shift
);
    assign rounds_to_zero = exponent < 10'sd105 || (exponent == 10'sd105 && !normalize);
    assign overflows = exponent >= 10'sd384 || (exponent == 10'sd383 && normalize);
    assign stays_normal = exponent >= 10'sd130 || (exponent == 10'sd129 && normalize);
    assign biased_byte = exponent[7:0] + (normalize ? 8'd128 : 8'd127);
    assign subnormal_shift = (normalize ? 5'd1 : 5'd2) - exponent[4:0];
endmodule
