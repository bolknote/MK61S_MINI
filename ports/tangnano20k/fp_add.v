// Binary32 add/subtract, round to nearest even. Each register boundary splits
// a different stage of alignment, addition, normalization and rounding.
module tang_fp_add (
    input wire clk, resetn, start, subtract,
    input wire [31:0] a, b,
    output wire complete,
    output reg [31:0] result
);
    wire [31:0] effective_b = {b[31]^subtract,b[30:0]};
    wire swap = a[30:0] < b[30:0];
    wire na = a[30:23] == 255, nb = b[30:23] == 255;
    wire invalid = (na && a[22:0] != 0) || (nb && b[22:0] != 0) ||
                  (na && nb && a[31] != effective_b[31]);
    reg [7:0] valid;
    // NaNs are canonical here. For an infinity, only its sign has to
    // travel alongside the normal datapath.
    reg [6:0] nan, infinite, infinite_sign;
    reg [31:0] larger, smaller;
    reg [7:0] alignment, alignment_low;
    reg [26:0] large_significand [0:2];
    reg [26:0] small_significand [0:2];
    reg [7:0] exponent [0:4];
    reg [4:0] negative, opposite;
    reg [27:0] summed, sum_for_norm;
    reg [4:0] bounded_shift;
    reg [4:0] max_shift;
    reg clamp_needed;
    reg [26:0] normalized;
    reg [8:0] normalized_exponent;
    reg result_sign;
    // The sentinel gives a count of 27 for a zero significand.
    wire [31:0] scan_bits = {summed[26:0], 1'b1, 4'b0};
    wire [7:0] nonzero_group, first_group;
    wire [7:0] count_high_bit, count_low_bit;
    for (genvar g = 0; g < 8; g = g + 1) begin : scan
        wire [3:0] nibble = scan_bits[31-4*g -: 4];
        assign nonzero_group[g] = |nibble;
        if (g == 0) assign first_group[g] = nonzero_group[g];
        else assign first_group[g] = nonzero_group[g] && !(|nonzero_group[g-1:0]);
        assign count_high_bit[g] = first_group[g] && !(|nibble[3:2]);
        assign count_low_bit[g] = first_group[g] && !nibble[3] &&
                                   (nibble[2] || !nibble[1]);
    end
    wire [4:0] zero_count = {|(first_group & 8'hf0), |(first_group & 8'hcc),
                            |(first_group & 8'haa), |count_high_bit, |count_low_bit};
    wire [7:0] final_exponent = normalized[26] ? normalized_exponent[7:0] : 8'b0;
    wire round_up = normalized[2] && (normalized[1] || normalized[0] || normalized[3]);
    assign complete = valid[7];

    function [26:0] shift_near;
        input [26:0] significand;
        input [2:0] shift;
        reg [26:0] s;
        begin
            s = significand;
            if (shift[0]) s = {1'b0,s[26:2],|s[1:0]};
            if (shift[1]) s = {2'b0,s[26:3],|s[2:0]};
            if (shift[2]) s = {4'b0,s[26:5],|s[4:0]};
            shift_near = s;
        end
    endfunction

    function [26:0] shift_far;
        input [26:0] significand;
        input [4:0] shift;
        reg [26:0] s;
        begin
            s = significand;
            if (shift[0]) s = {8'b0,s[26:9],|s[8:0]};
            if (shift[1]) s = {16'b0,s[26:17],|s[16:0]};
            if (shift[4:2] != 0) s = {26'b0,|s};
            shift_far = s;
        end
    endfunction

    integer i;
    always @(posedge clk) begin
        valid <= resetn ? {valid[6:0],start} : 0;
        nan <= {nan[5:0],invalid};
        infinite <= {infinite[5:0],na||nb};
        infinite_sign <= {infinite_sign[5:0],na ? a[31] : effective_b[31]};
        // Only the output uses the valid enable. Intermediate registers
        // can advance together and share physical register control sets.
        larger <= swap ? effective_b : a;
        smaller <= swap ? a : effective_b;
        exponent[0] <= larger[30:23] == 0 ? 8'd1 : larger[30:23];
        alignment <= (larger[30:23] == 0 ? 8'd1 : larger[30:23]) -
                     (smaller[30:23] == 0 ? 8'd1 : smaller[30:23]);
        large_significand[0] <= {larger[30:23] != 0,larger[22:0],3'b0};
        small_significand[0] <= {smaller[30:23] != 0,smaller[22:0],3'b0};
        negative[0] <= larger[31];
        opposite[0] <= larger[31] != smaller[31];
        for (i=1;i<5;i=i+1) begin
            exponent[i] <= exponent[i-1]; negative[i] <= negative[i-1]; opposite[i] <= opposite[i-1];
        end
        large_significand[1] <= large_significand[0];
        small_significand[1] <= shift_near(small_significand[0],alignment[2:0]);
        alignment_low <= alignment;
        large_significand[2] <= large_significand[1];
        small_significand[2] <= shift_far(small_significand[1],alignment_low[7:3]);
        summed <= {1'b0,large_significand[2]} +
            ({1'b0,small_significand[2]} ^ {28{opposite[2]}}) + {27'b0,opposite[2]};
        sum_for_norm <= summed;
        // Clamp during the leading-zero scan, before the normalization
        // shifter. exponent[3] is aligned with the freshly summed value.
        max_shift <= exponent[2][4:0] - 5'd1;
        clamp_needed <= exponent[2][7:5] == 0;
        bounded_shift <= clamp_needed && zero_count > max_shift ? max_shift : zero_count;
        normalized <= sum_for_norm[27] ? {sum_for_norm[27:2],|sum_for_norm[1:0]} :
                                         sum_for_norm[26:0] << bounded_shift;
        normalized_exponent <= sum_for_norm[27] ? {1'b0,exponent[4]}+1'b1 :
                                                                  {1'b0,exponent[4]}-bounded_shift;
        result_sign <= negative[4] && (sum_for_norm != 0 || !opposite[4]);
        if (valid[6]) begin
            if (nan[6]) result <= 32'h7fc00000;
            else if (infinite[6]) result <= {infinite_sign[6],31'h7f800000};
            else if (normalized_exponent == 255) result <= {result_sign,8'hff,23'b0};
            else result <= {result_sign,final_exponent,normalized[25:3]}+round_up;
        end
    end
endmodule
