// Four SDRAM words contain 13 radix-3 bytes and two 12-bit scale offsets.
// Each pair supplies two independent 32-term dots, in their original order.
module tang_trit_block_reader (
    input wire clk, resetn, matrix_start, more_blocks,
    input wire [18:0] scale_base,
    output reg fetch,
    input wire complete,
    input wire [31:0] data,
    input wire second, take,
    output wire available,
    output wire [63:0] weights,
    output wire [31:0] scale
);
    // The divmod below builds a constant ROM. Each read expands five weights
    // directly to the existing dot unit's 00/01/11 representation.
    function [9:0] expand_five;
        input integer code;
        integer n, j;
        begin
            n = code;
            for (j=0; j<5; j=j+1) begin
                case (n % 3)
                    1: expand_five[2*j +: 2] = 2'b01;
                    2: expand_five[2*j +: 2] = 2'b11;
                    default: expand_five[2*j +: 2] = 2'b00;
                endcase
                n = n / 3;
            end
        end
    endfunction

    reg [1:0] beat, decoded_beat;
    wire receive = fetch && complete;
    reg decoded_valid;
    wire [39:0] decoded;
    for (genvar lane=0; lane<4; lane=lane+1) begin: decoder
        (* ram_style="block" *) reg [9:0] table_word [0:255];
        integer i;
        initial for (i=0; i<256; i=i+1) table_word[i] = expand_five(i);
        reg [9:0] decoded_byte;
        always @(posedge clk) if (receive) decoded_byte <= table_word[data[8*lane +: 8]];
        assign decoded[10*lane +: 10] = decoded_byte;
    end

    reg [119:0] first_three_words;
    reg [23:0] scale_offsets;
    reg block_valid;
    // The ROM output holds the last four trits until the next receive.
    // The dot captures the second half on the same edge that starts that read.
    assign available = block_valid;
    assign weights = second ? {decoded[7:0],first_three_words[119:64]} : first_three_words[63:0];
    wire [11:0] offset = second ? scale_offsets[23:12] : scale_offsets[11:0];
    assign scale = {scale_base + {7'b0,offset},13'b0};

    always @(posedge clk) begin
        decoded_valid <= resetn && receive;
        if (receive) begin
            decoded_beat <= beat;
            if (beat == 3) scale_offsets <= data[31:8];
        end
        if (decoded_valid && decoded_beat != 3)
            first_three_words <= {decoded,first_three_words[119:40]};
        if (!resetn || matrix_start) begin
            fetch <= resetn && matrix_start;
            beat <= 0;
            block_valid <= 0;
        end else begin
            if (receive) begin
                beat <= beat + 1'b1;
                if (beat == 3) fetch <= 0;
            end
            if (decoded_valid && decoded_beat == 3) block_valid <= 1;
            if (take && second) begin
                block_valid <= 0;
                if (more_blocks) fetch <= 1;
            end
        end
    end
endmodule
