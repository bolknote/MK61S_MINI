// 61 clocks latency. Only the softmax stream issues back-to-back work,
// with an initiation interval of 25. Every other caller waits for complete.
// The nine dependent products start at 2+6*i. Residues 0,1,2 modulo 6
// keep all three in-flight scores on distinct DSP slots.
module tang_exp32 (
    input wire clk, resetn, start,
    input wire [31:0] value,
    output wire complete,
    output reg [31:0] result
);
    localparam signed [63:0] ONE = 64'sd36028797018963968;
    localparam signed [63:0] LN2_BY64 = 64'sd390207173010335;
    reg [60:0] active;
    assign complete = active[60];
    wire [61:1] tick = active;
    wire bin_mul = tick[2];
    wire reduce_mul = tick[8];
    wire terms = tick[14] | tick[20] | tick[26] | tick[32] | tick[38] | tick[44];
    wire scale_mul = tick[50];
    wire issue = bin_mul | reduce_mul | terms | scale_mul;
    reg issued;
    wire enable = issue | issued;

    reg sign, tiny_input;
    reg [2:0] special0, special1, special2;
    reg [23:0] input_significand;
    reg [5:0] input_shift;
    reg [63:0] magnitude;
    reg [14:0] positive_bin;
    reg signed [14:0] bin, late_bin;
    reg signed [8:0] bin_power;
    // Rounding to the nearest bin leaves |r| < .006 in Q55. Keep a
    // guard bit beyond that bound for the index approximation.
    reg signed [49:0] remainder, late_remainder;
    reg signed [63:0] polynomial;
    reg signed [63:0] term_coefficient;
    (* ram_style="block" *) reg [56:0] scale_table [0:63];
    initial $readmemh("exp2.hex", scale_table);
    reg [56:0] bin_scale;
    wire [49:0] term_x = tick[38] || tick[44] ? late_remainder : remainder;
    wire [63:0] multiplier_a = bin_mul ? magnitude >> 35 :
        reduce_mul ? {49'b0,positive_bin} : scale_mul ? {7'b0,bin_scale} :
        {{14{term_x[49]}},term_x};
    wire [63:0] multiplier_b = bin_mul ? 64'd6051102 :
        reduce_mul ? LN2_BY64 : tick[14] ? 64'd50039995859672 : polynomial;
    wire [63:0] product_low;
    wire signed [63:0] product_high, low_high, high_low;
    tang_exp_partial_product #(0,0) ll(clk,enable,multiplier_a[31:0],multiplier_b[31:0],product_low);
    tang_exp_partial_product #(1,1) hh(clk,enable,multiplier_a[63:32],multiplier_b[63:32],product_high);
    tang_exp_partial_product #(0,1) lh(clk,enable,multiplier_a[31:0],multiplier_b[63:32],low_high);
    tang_exp_partial_product #(1,0) hl(clk,enable,multiplier_a[63:32],multiplier_b[31:0],high_low);
    reg signed [64:0] cross_product;
    reg [63:0] lo;
    // Both operands of the high-word addition must stay signed or the
    // arithmetic shift of a negative cross product will zero-extend.
    reg signed [63:0] hi;
    reg [31:0] low_word;
    reg [32:0] middle;
    reg [63:0] high_without_carry;
    reg signed [127:0] product;
    wire signed [63:0] taylor_product = product >>> 55;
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
    wire [14:0] rounded_bin = product[50:36] + product[35];

    always @(posedge clk) begin
        active <= resetn ? {active[59:0],start} : 0;
        issued <= resetn && issue;
        // Align all four partial products even on consecutive issue cycles.
        lo <= product_low;
        hi <= product_high;
        cross_product <= low_high + high_low;
        low_word <= lo[31:0];
        middle <= {1'b0,lo[63:32]} + {1'b0,cross_product[31:0]};
        high_without_carry <= hi + (cross_product >>> 32);
        product <= {high_without_carry + {63'b0,middle[32]},middle[31:0],low_word};
        if (start) begin
            input_significand <= {1'b1,value[22:0]};
            tiny_input <= value[30:23] < 8'd72;
            input_shift <= 6'd5 - value[28:23];
            sign <= value[31];
            special0 <= {value[30:23]>=134, value[30:23]==255 && value[22:0]!=0, value[31]};
        end
        if (tick[20]) special1 <= special0;
        if (tick[40]) special2 <= special1;
        if (tick[1]) magnitude <= tiny_input ? 64'b0 : {2'b0,input_significand,38'b0} >> input_shift;
        if (tick[7]) positive_bin <= rounded_bin;
        if (tick[9]) bin <= sign ? -$signed(positive_bin) : $signed(positive_bin);
        if (tick[13]) remainder <= sign ? product[49:0] - magnitude[49:0] : magnitude[49:0] - product[49:0];
        if (tick[27]) late_bin <= bin;
        if (tick[35]) late_remainder <= remainder;
        bin_scale <= scale_table[late_bin[5:0]];
        if (tick[50]) bin_power <= late_bin[14:6];
        // Horner feedback is consumed one cycle after each addition.
        if (tick[18]) term_coefficient <= 64'sd300239975158033;
        if (tick[24]) term_coefficient <= 64'sd1501199875790165;
        if (tick[30]) term_coefficient <= 64'sd6004799503160661;
        if (tick[36]) term_coefficient <= 64'sd18014398509481984;
        if (tick[42] || tick[48]) term_coefficient <= ONE;
        if (tick[19] || tick[25] || tick[31] || tick[37] || tick[43] || tick[49])
            polynomial <= taylor_product + term_coefficient;
        normalized <= taylor_product < ONE ? taylor_product << 1 : taylor_product;
        power <= bin_power - (taylor_product < ONE ? 1 : 0);
        if (tick[56]) begin
            rounding_input <= {normalized[63:31],|normalized[30:0]};
            rounding_shift <= biased <= 0 ? 5'd1 - biased[4:0] : 5'd0;
            output_exponent <= biased > 0 ? biased[7:0] - 1'b1 : 0;
            underflow <= biased <= -11'sd31;
            overflow <= biased >= 11'sd255;
        end
        shifted <= rounding_aligned[25:0];
        round_up <= shifted[1] && (shifted[2] || shifted[0]);
        rounded_significand <= {1'b0,shifted[25:2]} + round_up;
        if (tick[60]) begin
            result <= special2[2] ? (special2[1] ? 32'h7fc00000 : special2[0] ? 32'b0 : 32'h7f800000) :
                      overflow ? 32'h7f800000 : underflow ? 32'b0 :
                      {1'b0,output_exponent,23'b0} + {7'b0,rounded_significand};
        end
    end
`ifdef TANG_SIM
    always @(posedge clk)
        if (resetn && start && |(active & ~(61'b1<<24 | 61'b1<<49 | 61'b1<<60)))
            $fatal(1,"Invalid EXP issue spacing");
`endif
endmodule
