// A sequencer for the RV32I instructions used by schedule.S. The ROM uses
// x0-x7 and four fixed, word-aligned mailbox addresses. Execution stops on
// the result store. There is no external program or memory interface.
module tang_schedule (
    input wire clk, resetn, start,
    input wire [15:0] single_cost, pair_cost,
    input wire [7:0] confidence,
    output reg done, pair
);
    localparam IDLE=0, FETCH=1, LEFT=2, RIGHT=3, EXECUTE=4, COMMIT_BRANCH=5;
    reg [2:0] state;
    reg [4:0] pc;
    reg [31:0] rom [0:31];
    initial $readmemh("schedule.hex",rom);
    reg [31:0] instruction;
    // The fixed ROM widens 16-bit costs by at most eight bits. Its largest
    // product is 65535*255, and it subtracts costs only when pair > single.
    reg [23:0] registers [1:7];
    reg [23:0] left, right;
    wire [2:0] address = state == LEFT ? instruction[17:15] : instruction[22:20];
    wire [23:0] value = address == 0 ? 24'd0 : registers[address];
    wire [6:0] opcode = instruction[6:0];
    wire [2:0] funct = instruction[14:12];
    wire branch = opcode == 7'h63;
    wire subtract = opcode == 7'h33 && instruction[30];
    wire [23:0] immediate = {{12{instruction[31]}},instruction[31:20]};
    wire [23:0] operand = opcode == 7'h13 ? immediate : right;
    wire [23:0] addition = left + (subtract ? ~operand : operand) + {23'b0,subtract};
    reg high_greater, high_equal, low_at_least, low_equal;
    reg [4:0] branch_pc;
    wire equal_operands = high_equal && low_equal;
    wire taken = funct == 3'h7 ? high_greater || (high_equal && low_at_least) :
                 funct == 3'h1 ? !equal_operands : equal_operands;
    reg [23:0] result;

    always @* begin
        result = addition;
        if (opcode == 7'h03) begin
            case (instruction[23:22])
                0: result = {8'b0,single_cost};
                1: result = {8'b0,pair_cost};
                2: result = {16'b0,confidence};
                default: result = 0;
            endcase
        end else if (opcode == 7'h13) begin
            case (funct)
                1: result = instruction[23] ? {left[15:0],8'd0} : {left[22:0],1'b0};
                5: result = {1'b0,left[23:1]};
                7: result = {23'b0,left[0]};
                default: result = addition;
            endcase
        end
    end

    always @(posedge clk) begin
        done <= 0;
        if (!resetn) begin
            state <= IDLE;
            pair <= 0;
        end else case (state)
            IDLE: if (start) begin pc <= 0; pair <= 0; state <= FETCH; end
            FETCH: begin instruction <= rom[pc]; state <= LEFT; end
            LEFT: begin left <= value; state <= RIGHT; end
            RIGHT: begin right <= value; state <= EXECUTE; end
            EXECUTE: begin
                if (opcode == 7'h23) begin
                    pair <= right == 24'd2;
                    done <= 1;
                    state <= IDLE;
                end else if (branch) begin
                    // Compare both halves in parallel with the PC addition.
                    high_greater <= left[23:12] > right[23:12];
                    high_equal <= left[23:12] == right[23:12];
                    low_at_least <= left[11:0] >= right[11:0];
                    low_equal <= left[11:0] == right[11:0];
                    branch_pc <= pc + {instruction[26:25],instruction[11:9]};
                    state <= COMMIT_BRANCH;
                end else begin
                    if (instruction[9:7] != 0)
                        registers[instruction[9:7]] <= result;
                    pc <= pc + 5'd1;
                    state <= FETCH;
                end
            end
            COMMIT_BRANCH: begin
                pc <= taken ? branch_pc : pc + 5'd1;
                state <= FETCH;
            end
            default: state <= IDLE;
        endcase
    end
endmodule
