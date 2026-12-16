    // RoPE for a group of 32. Each nine-cycle slot reads L,R,R,L at
    // offsets 0..3 and selects cos,sin,cos,sin in the shared RMS RAM.
    // Products at 12..15, difference and sum at 22 and 24. Writes use
    // scratch address slots 4 and 6 modulo 9. There is no fused rounding.
    reg [24:0] rot;
    reg [5:0] rot_input, rot_output;
    reg [4:0] rot_select, rot_index;
    reg [31:0] rot_operand;
    reg rot_more;
    wire rot_begin = (state[ROPE_SAVE] && !norm_fetch) || (rot[8] && rot_more);
    wire rot_read = rot_begin || rot[0] || rot[1] || rot[2];
    wire rot_right = rot[0] || rot[1];
    wire rot_sine = rot[0] || rot[2];
    wire rot_mul = |rot[5:2];
    wire rot_sum = rot[12] || rot[14];
    wire rot_store = rot[21] || rot[23];
    wire rot_last = rot[23] && rot_output == {final_row[1:0],4'hf};

    always @(posedge clk) begin
        rot <= resetn ? {rot[23:0],rot_begin} : 0;
        rot_select <= {rot_input[3:0],rot_sine};
        rot_index <= rot_select;
        if (state[ROPE_READ]) begin
            rot_input <= 0;
            rot_output <= 0;
            rot_more <= 1;
        end else begin
            if (rot[2]) begin
                rot_more <= rot_input != {final_row[1:0],4'hf};
                rot_input <= rot_input + 1'b1;
            end
            if (rot[23]) rot_output <= rot_output + 1'b1;
        end
        if (rot[11] || rot[13]) rot_operand <= mul_value;
    end
`ifdef TANG_SIM
    always @(posedge clk) if (resetn) begin
        if (rot_read && rot_store) $fatal(1,"RoPE scratch collision");
        if ((|rot[14:11]) && !mul_complete) $fatal(1,"RoPE missing product");
        if (rot_store && !add_complete) $fatal(1,"RoPE missing sum");
        if (rot_mul && (norm_fetch || norm_square || norm_second_product || norm_first_product))
            $fatal(1,"RoPE pipeline conflict");
        if (rot_begin && (source[6:0]!=0 || destination[6:0]!=0 || width!=32))
            $fatal(1,"unexpected RoPE shape");
    end
`endif
