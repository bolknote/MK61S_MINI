// Share the existing binary32 arithmetic and the score RAM. While EXP works
// on one score, prepare the next subtraction and retire the preceding sum.
// The divider normalizes already reduced heads independently.
module tang_softmax (
    input wire clk, resetn, start,
    input wire [9:0] first_position, second_position,
    input wire [1:0] last_head,
    output reg done,
    output reg [1:0] maximum_head,
    input wire [31:0] maximum,

    output wire read_score,
    output wire [11:0] read_index,
    input wire [31:0] score,
    output wire write_score,
    output wire [11:0] write_index,
    output wire [31:0] written_score,

    output wire add_start, add_subtract,
    output wire [31:0] add_a, add_b,
    input wire add_complete,
    input wire [31:0] add_value,
    output wire exp_start,
    output reg [31:0] exp_input,
    input wire exp_complete,
    input wire [31:0] exp_value,
    output wire div_start,
    output wire [31:0] div_denominator,
    input wire div_complete,
    input wire [31:0] div_value
);
    localparam PREP_IDLE=0, PREP_READ=1, PREP_CAPTURE=2, PREP_SUBTRACT=3,
               PREP_WAIT=4, PREP_READY=5;
    localparam DIV_IDLE=0, DIV_READ=1, DIV_START=2, DIV_WAIT=3, DIV_STORE=4;
    reg [2:0] prep, divide;
    reg [9:0] prep_position, exp_position, div_position;
    reg [1:0] div_head;
    wire [9:0] prep_end = maximum_head[1] ? second_position : first_position;
    wire [9:0] div_end = div_head[1] ? second_position : first_position;
    reg [31:0] raw_score, captured_maximum;
    reg exp_running, exp_last;
    reg exponent_pending, pending_last;
    reg [31:0] pending_exponent;
    reg sum_running, sum_last;
    reg [31:0] sum;
    reg [3:0] reduced;
    reg [31:0] denominators [0:3];
    reg [31:0] quotient;

    // Both users arbitrate the same synchronous read port. The divider uses
    // its operand on the cycle after the read; the subtractor can wait.
    wire read_exp = prep == PREP_READ;
    wire read_div = divide == DIV_READ && reduced[div_head] && !read_exp;
    assign read_score = read_exp || read_div;
    assign read_index = read_exp ? {maximum_head,prep_position} : {div_head,div_position};
    wire store_exp = exp_running && exp_complete;
    wire store_div = divide == DIV_STORE && !store_exp;
    assign write_score = store_exp || store_div;
    assign write_index = store_exp ? {maximum_head,exp_position} : {div_head,div_position};
    assign written_score = store_exp ? exp_value : quotient;

    wire add_sum = exponent_pending && !sum_running;
    assign add_subtract = prep == PREP_SUBTRACT && !add_sum;
    assign add_start = add_sum || add_subtract;
    assign add_a = add_sum ? sum : raw_score;
    assign add_b = add_sum ? pending_exponent : captured_maximum;
    // tang_fp32 registers the operands before the eight-stage adder.
    reg [8:0] subtract_tags;
    wire subtract_done = add_complete && subtract_tags[8];
    wire sum_done = add_complete && sum_running && !subtract_tags[8];
    assign exp_start = prep == PREP_READY && !exp_running && (!exponent_pending || add_sum);
    assign div_start = divide == DIV_START;
    assign div_denominator = denominators[div_head];

    always @(posedge clk) begin
        done <= 0;
        subtract_tags <= resetn ? {subtract_tags[7:0],add_subtract} : 0;
        if (!resetn || start) begin
            prep <= resetn ? PREP_READ : PREP_IDLE;
            divide <= resetn ? DIV_READ : DIV_IDLE;
            maximum_head <= 0;
            prep_position <= 0;
            div_head <= 0;
            div_position <= 0;
            exp_running <= 0;
            exponent_pending <= 0;
            sum_running <= 0;
            sum <= 0;
            reduced <= 0;
        end else begin
            case (prep)
                PREP_READ: begin
                    captured_maximum <= maximum;
                    prep <= PREP_CAPTURE;
                end
                PREP_CAPTURE: begin
                    raw_score <= score;
                    prep <= PREP_SUBTRACT;
                end
                PREP_SUBTRACT: if (add_subtract) prep <= PREP_WAIT;
                PREP_WAIT: if (subtract_done) begin
                    exp_input <= add_value;
                    prep <= PREP_READY;
                end
                PREP_READY: if (exp_start) begin
                    exp_running <= 1;
                    exp_position <= prep_position;
                    exp_last <= prep_position == prep_end;
                    prep_position <= prep_position + 1'b1;
                    prep <= prep_position == prep_end ? PREP_IDLE : PREP_READ;
                end
                default: begin end
            endcase

            if (add_sum) begin
                exponent_pending <= 0;
                sum_running <= 1;
                sum_last <= pending_last;
            end
            if (store_exp) begin
                exp_running <= 0;
                exponent_pending <= 1;
                pending_exponent <= exp_value;
                pending_last <= exp_last;
            end
            if (sum_done) begin
                sum_running <= 0;
                sum <= add_value;
                if (sum_last) begin
                    denominators[maximum_head] <= add_value;
                    reduced[maximum_head] <= 1;
                    if (maximum_head != last_head) begin
                        maximum_head <= maximum_head + 1'b1;
                        prep_position <= 0;
                        prep <= PREP_READ;
                        sum <= 0;
                    end
                end
            end

            case (divide)
                DIV_READ: if (read_div) divide <= DIV_START;
                DIV_START: divide <= DIV_WAIT;
                DIV_WAIT: if (div_complete) begin
                    quotient <= div_value;
                    divide <= DIV_STORE;
                end
                DIV_STORE: if (store_div) begin
                    if (div_position != div_end) begin
                        div_position <= div_position + 1'b1;
                        divide <= DIV_READ;
                    end else if (div_head != last_head) begin
                        div_head <= div_head + 1'b1;
                        div_position <= 0;
                        divide <= DIV_READ;
                    end else begin
                        divide <= DIV_IDLE;
                        done <= 1;
                    end
                end
                default: begin end
            endcase
        end
    end
endmodule
