// One signed trit per operand: 00 = 0, 01 = +1, 11 = -1.
// Each accepted word contains a complete dot for one prefill position.
module tang_one_trit_dot32 (
    input wire clk, resetn, valid, last_lane,
    input wire [63:0] weights, activations,
    output wire ready, output_last_lane,
    output wire [14:0] result
);
    reg [31:0] positive, negative;
    for (genvar i=0; i<32; i=i+1) begin: product
        wire active = weights[2*i] && activations[2*i];
        wire different = weights[2*i+1] ^ activations[2*i+1];
        always @(posedge clk) begin
            positive[i] <= active && !different;
            negative[i] <= active && different;
        end
    end
    wire [5:0] totals [0:1];
    for (genvar sign=0; sign<2; sign=sign+1) begin: count
        wire [31:0] bits = sign == 0 ? positive : negative;
        reg [2:0] four [0:7];
        reg [3:0] eight [0:3];
        reg [4:0] sixteen [0:1];
        reg [5:0] all;
        for (genvar k=0; k<8; k=k+1) begin: group4
            wire [3:0] b = bits[4*k +: 4];
            always @(posedge clk) four[k] <= {2'b0,b[0]} + {2'b0,b[1]} + {2'b0,b[2]} + {2'b0,b[3]};
        end
        for (genvar k=0; k<4; k=k+1) begin: group8
            always @(posedge clk) eight[k] <= {1'b0,four[2*k]} + {1'b0,four[2*k+1]};
        end
        for (genvar k=0; k<2; k=k+1) begin: group16
            always @(posedge clk) sixteen[k] <= {1'b0,eight[2*k]} + {1'b0,eight[2*k+1]};
        end
        always @(posedge clk) all <= {1'b0,sixteen[0]} + {1'b0,sixteen[1]};
        assign totals[sign] = all;
    end
    reg [6:0] difference;
    reg [5:0] valid_pipe, last_pipe;
    always @(posedge clk) begin
        difference <= {1'b0, totals[0]} - {1'b0, totals[1]};
        valid_pipe <= resetn ? {valid_pipe[4:0],valid} : 6'b0;
        last_pipe <= {last_pipe[4:0],last_lane};
    end
    assign result = {{8{difference[6]}},difference};
    assign ready = valid_pipe[5];
    assign output_last_lane = last_pipe[5];
endmodule
