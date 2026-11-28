// Q55 range reduction by ln(2)/64. The table and degree-six polynomial are
// evaluated at fixed precision and packed to binary32 with ties to even.
module tang_exp32 (
    input wire clk, resetn, start,
    input wire [31:0] value,
    output wire complete,
    output reg [31:0] result
);
    localparam signed [63:0] ONE = 64'sd36028797018963968;
    localparam signed [63:0] LN2_BY64 = 64'sd390207173010335;
    localparam IDLE=0, BIN_OPERANDS=1, BIN_MUL=2, REDUCE_OPERANDS=3, REDUCE_MUL=4,
        REDUCED=5, TERM_OPERANDS=6, TERM_MUL=7, TERM_ADD=8, SCALE_OPERANDS=9,
        SCALE_MUL=10, NORMALIZE=11, PACK=12, RETURN=13, MUL_CROSS=14, MUL_LOW=15,
        MUL_HIGH=16, PACK_PREPARE=17, PACK_SHIFT=18, PACK_STICKY=19, PACK_ROUND=20,
        INPUT_SHIFT=21, BIN_ROUND=22;
    reg [4:0] stage, after_multiply;
    reg sign;
    reg [23:0] input_significand;
    reg [5:0] input_shift;
    reg tiny_input;
    reg [63:0] magnitude;
    reg signed [14:0] bin;
    reg [14:0] positive_bin;
    reg signed [14:0] negative_bin;
    reg signed [63:0] remainder, polynomial;
    reg [2:0] term;
    reg [63:0] multiplier_a, multiplier_b;
    wire capture_operands = stage == BIN_OPERANDS || stage == REDUCE_OPERANDS ||
                            stage == TERM_OPERANDS || stage == SCALE_OPERANDS;
    wire capture_products = stage == BIN_MUL || stage == REDUCE_MUL ||
                            stage == TERM_MUL || stage == SCALE_MUL;
    wire multiply_enable = resetn && (capture_operands || capture_products);
    wire [63:0] product_low;
    wire signed [63:0] product_high, low_high, high_low;

    // Use the operand and product registers of each DSP for the two
    // existing multiplication cycles. Hold the partial products until
    // the cross terms and carries have been collected.
    always @* begin
        case (stage)
            BIN_OPERANDS: begin multiplier_a = magnitude >> 35; multiplier_b = 64'd6051102; end
            REDUCE_OPERANDS: begin multiplier_a = {49'b0,positive_bin}; multiplier_b = LN2_BY64; end
            TERM_OPERANDS: begin multiplier_a = remainder; multiplier_b = polynomial; end
            SCALE_OPERANDS: begin multiplier_a = {7'b0,bin_scale}; multiplier_b = polynomial; end
            default: begin multiplier_a = 0; multiplier_b = 0; end
        endcase
    end
    tang_exp_partial_product #(0,0) ll(clk,multiply_enable,multiplier_a[31:0],multiplier_b[31:0],product_low);
    tang_exp_partial_product #(1,1) hh(clk,multiply_enable,multiplier_a[63:32],multiplier_b[63:32],product_high);
    tang_exp_partial_product #(0,1) lh(clk,multiply_enable,multiplier_a[31:0],multiplier_b[63:32],low_high);
    tang_exp_partial_product #(1,0) hl(clk,multiply_enable,multiplier_a[63:32],multiplier_b[31:0],high_low);
    reg signed [64:0] cross_product;
    reg [32:0] middle;
    reg [63:0] high_without_carry;
    reg signed [127:0] product;
    reg signed [9:0] power;
    reg [63:0] normalized;
    wire signed [10:0] biased = power + 11'sd127;
    reg [33:0] rounding_input;
    reg [25:0] shifted;
    reg [4:0] rounding_shift;
    wire [33:0] rounding_aligned;
    tang_fp_shift_sticky #(.WIDTH(34)) round_shift(rounding_input, rounding_shift, rounding_aligned);
    reg [7:0] output_exponent;
    reg round_up, underflow, overflow;
    reg [24:0] rounded_significand;
    (* ram_style="block" *) reg [56:0] scale_table [0:63];
    reg [56:0] bin_scale;
    reg signed [63:0] term_coefficient;
    initial $readmemh("exp2.hex", scale_table);
    assign complete = stage == RETURN;

    function signed [63:0] coefficient;
        input [2:0] index;
        case (index)
            6: coefficient = 64'sd50039995859672;
            5: coefficient = 64'sd300239975158033;
            4: coefficient = 64'sd1501199875790165;
            3: coefficient = 64'sd6004799503160661;
            2: coefficient = 64'sd18014398509481984;
            default: coefficient = ONE;
        endcase
    endfunction

    // |x| < 128, so the rounded bin index fits in 15 bits.
    wire [14:0] rounded_bin = product[50:36] + product[35];
    wire signed [63:0] taylor_product = product >>> 55;

    // REDUCE_OPERANDS already waits one clock before REDUCE_MUL.
    // Form the negative bin in parallel with loading the product inputs.
    always @(posedge clk) begin
        negative_bin <= -$signed(positive_bin);
        bin_scale <= scale_table[bin[5:0]];
        term_coefficient <= coefficient(term);
    end

    always @(posedge clk) begin
        if (!resetn) stage <= IDLE;
        else case (stage)
            IDLE: if (start) begin
                if (value[30:23] >= 134) begin
                    result <= value[30:23] == 255 && value[22:0] != 0 ? 32'h7fc00000 :
                              value[31] ? 32'b0 : 32'h7f800000;
                    stage <= RETURN;
                end else begin
                    input_significand <= {1'b1,value[22:0]};
                    // Place the significand at its highest possible exponent
                    // (133) and shift down to the actual exponent.
                    tiny_input <= value[30:23] < 8'd72;
                    input_shift <= 6'd5 - value[28:23]; // 133 - exponent, modulo 64
                    sign <= value[31];
                    stage <= INPUT_SHIFT;
                end
            end
            INPUT_SHIFT: begin
                magnitude <= tiny_input ? 64'b0 : {2'b0,input_significand,38'b0} >> input_shift;
                stage <= BIN_OPERANDS;
            end
            BIN_OPERANDS: stage <= BIN_MUL;
            BIN_MUL, REDUCE_MUL, TERM_MUL, SCALE_MUL: begin
                // The signed bin is first used after the Taylor polynomial.
                if (stage == REDUCE_MUL)
                    bin <= sign ? negative_bin : $signed(positive_bin);
                after_multiply <= stage == BIN_MUL ? BIN_ROUND : stage + 1'b1;
                stage <= MUL_CROSS;
            end
            MUL_CROSS: begin
                cross_product <= low_high + high_low;
                stage <= MUL_LOW;
            end
            MUL_LOW: begin
                middle <= {1'b0,product_low[63:32]} + {1'b0,cross_product[31:0]};
                high_without_carry <= product_high + (cross_product >>> 32);
                stage <= MUL_HIGH;
            end
            MUL_HIGH: begin
                product <= {high_without_carry + {63'b0,middle[32]},
                            middle[31:0], product_low[31:0]};
                stage <= after_multiply;
            end
            BIN_ROUND: begin
                positive_bin <= rounded_bin;
                stage <= REDUCE_OPERANDS;
            end
            REDUCE_OPERANDS: stage <= REDUCE_MUL;
            REDUCED: begin
                remainder <= sign ? product[63:0] - magnitude : magnitude - product[63:0];
                polynomial <= coefficient(6);
                term <= 5;
                stage <= TERM_OPERANDS;
            end
            TERM_OPERANDS: stage <= TERM_MUL;
            TERM_ADD: begin
                polynomial <= taylor_product + term_coefficient;
                if (term == 0) stage <= SCALE_OPERANDS;
                else begin term <= term-1'b1; stage <= TERM_OPERANDS; end
            end
            SCALE_OPERANDS: stage <= SCALE_MUL;
            NORMALIZE: begin
                normalized <= taylor_product < ONE ? taylor_product << 1 : taylor_product;
                power <= (bin >>> 6) - (taylor_product < ONE ? 1 : 0);
                stage <= PACK_PREPARE;
            end
            PACK_PREPARE: begin
                // Every result shifts by at least 31 bits. Keep their OR
                // as a sticky bit before shifting subnormals any further.
                rounding_input <= {normalized[63:31],|normalized[30:0]};
                rounding_shift <= biased <= 0 ? 5'd1 - biased[4:0] : 5'd0;
                output_exponent <= biased > 0 ? biased[7:0] - 1'b1 : 0;
                underflow <= biased <= -11'sd31;
                overflow <= biased >= 11'sd255;
                stage <= PACK_SHIFT;
            end
            PACK_SHIFT: begin
                shifted <= rounding_aligned[25:0];
                stage <= PACK_STICKY;
            end
            PACK_STICKY: begin
                round_up <= shifted[1] && (shifted[2] || shifted[0]);
                stage <= PACK_ROUND;
            end
            PACK_ROUND: begin
                rounded_significand <= {1'b0,shifted[25:2]} + round_up;
                stage <= PACK;
            end
            PACK: begin
                result <= overflow ? 32'h7f800000 : underflow ? 32'b0 :
                          {1'b0,output_exponent,23'b0} + {7'b0,rounded_significand};
                stage <= RETURN;
            end
            RETURN: stage <= IDLE;
            default: stage <= IDLE;
        endcase
    end
endmodule

module tang_exp_partial_product #(
    parameter SIGN_A = 1'b0, SIGN_B = 1'b0
) (
    input wire clk, enable,
    input wire [31:0] a, b,
    output wire [63:0] result
);
    wire [35:0] operand_a = {{4{SIGN_A && a[31]}},a};
    wire [35:0] operand_b = {{4{SIGN_B && b[31]}},b};
`ifdef TANG_SIM
    reg signed [35:0] registered_a, registered_b;
    reg [63:0] product;
    always @(posedge clk) if (enable) begin
        registered_a <= operand_a;
        registered_b <= operand_b;
        product <= registered_a * registered_b;
    end
    assign result = product;
`else
    wire [71:0] product;
    MULT36X36 #(.AREG(1'b1), .BREG(1'b1), .OUT0_REG(1'b1), .OUT1_REG(1'b1)) multiply (
        .A(operand_a), .B(operand_b), .ASIGN(SIGN_A), .BSIGN(SIGN_B),
        .CE(enable), .CLK(clk), .RESET(1'b0), .DOUT(product)
    );
    assign result = product[63:0];
`endif
endmodule
