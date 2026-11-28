// Run EXP for one element while the scalar unit finishes the preceding one.
// Reread operands from scratch at their point of use. The model registers
// each request and then registers the RAM output, for a three-cycle read.
module tang_silu (
    input wire clk, resetn, start,
    input wire [11:0] source, destination, last_index,
    output wire [11:0] scratch_address,
    input wire [31:0] scratch_data,
    output wire scratch_read, scratch_write, done,
    output wire exp_start,
    output wire [31:0] exp_input,
    input wire exp_complete,
    input wire [31:0] exp_value,
    output wire scalar_start,
    output wire [2:0] scalar_operation,
    output wire [31:0] scalar_a, scalar_b,
    input wire scalar_complete,
    input wire [31:0] scalar_value
);
    localparam FETCH_IDLE=0, FETCH_GATE=1, EXP_READ_1=2, EXP_READ_2=3,
               START_EXP=4, WAIT_EXP=5, EXP_READY=6, FETCH_AFTER_WRITE=7;
    localparam TAIL_IDLE=0, WAIT_SUM=1, DIV_READ_1=2, DIV_READ_2=3, DIVIDE=4,
               WAIT_DIV=5, MUL_READ_1=6, MUL_READ_2=7, PRODUCT=8, WAIT_PRODUCT=9, STORE=10;
    localparam [2:0] FADD=0, FMUL=2, FDIV=3;
    localparam [31:0] ONE=32'h3f800000;

    reg [2:0] fetch_step;
    reg [3:0] tail_step;
    reg [11:0] gate_address, up_address, write_address, last_address;
    reg read_after_write;
    wire div_read = tail_step == WAIT_SUM && scalar_complete;
    wire mul_read = tail_step == WAIT_DIV && scalar_complete;
    wire fetch_read = fetch_step == FETCH_GATE && !(div_read || mul_read || scratch_write);
    assign scratch_read = div_read || mul_read || fetch_read;
    assign scratch_write = tail_step == STORE;
    assign scratch_address = mul_read ? up_address : div_read || scratch_write ? write_address : gate_address;
    assign done = scratch_write && write_address == last_address;

    assign exp_start = fetch_step == START_EXP;
    assign exp_input = scratch_data ^ 32'h80000000;
    // EXP holds its most recent result until it completes another request.
    wire exp_ready = fetch_step == EXP_READY || (fetch_step == WAIT_EXP && exp_complete);
    wire start_sum = tail_step == TAIL_IDLE && exp_ready;
    assign scalar_start = start_sum || tail_step == DIVIDE || tail_step == PRODUCT;
    assign scalar_operation = tail_step == DIVIDE ? FDIV : tail_step == PRODUCT ? FMUL : FADD;
    assign scalar_a = tail_step == DIVIDE ? scratch_data : tail_step == PRODUCT ? scalar_value : ONE;
    assign scalar_b = tail_step == DIVIDE ? scalar_value : tail_step == PRODUCT ? scratch_data : exp_value;

    always @(posedge clk) begin
        if (!resetn) begin
            fetch_step <= FETCH_IDLE;
            tail_step <= TAIL_IDLE;
        end else if (start) begin
            gate_address <= destination;
            up_address <= source;
            write_address <= destination;
            last_address <= destination + last_index;
            // Custom schedules can put earlier output elements over later
            // source elements. Keep their original read-after-write order.
            read_after_write <= destination > source && destination - source <= last_index;
            fetch_step <= FETCH_GATE;
            tail_step <= TAIL_IDLE;
        end else begin
            case (fetch_step)
                FETCH_GATE: if (fetch_read) fetch_step <= EXP_READ_1;
                EXP_READ_1: fetch_step <= EXP_READ_2;
                EXP_READ_2: fetch_step <= START_EXP;
                START_EXP: fetch_step <= WAIT_EXP;
                WAIT_EXP, EXP_READY: begin
                    if (start_sum) begin
                        gate_address <= gate_address + 1'b1;
                        fetch_step <= gate_address == last_address ? FETCH_IDLE :
                                      read_after_write ? FETCH_AFTER_WRITE : FETCH_GATE;
                    end else if (exp_complete) fetch_step <= EXP_READY;
                end
                FETCH_AFTER_WRITE: if (scratch_write) fetch_step <= FETCH_GATE;
                default: begin end
            endcase

            case (tail_step)
                TAIL_IDLE: if (start_sum) tail_step <= WAIT_SUM;
                WAIT_SUM: if (div_read) tail_step <= DIV_READ_1;
                DIV_READ_1: tail_step <= DIV_READ_2;
                DIV_READ_2: tail_step <= DIVIDE;
                DIVIDE: tail_step <= WAIT_DIV;
                WAIT_DIV: if (mul_read) tail_step <= MUL_READ_1;
                MUL_READ_1: tail_step <= MUL_READ_2;
                MUL_READ_2: tail_step <= PRODUCT;
                PRODUCT: tail_step <= WAIT_PRODUCT;
                WAIT_PRODUCT: if (scalar_complete) tail_step <= STORE;
                STORE: begin
                    write_address <= write_address + 1'b1;
                    up_address <= up_address + 1'b1;
                    tail_step <= TAIL_IDLE;
                end
                default: begin end
            endcase
        end
    end
endmodule
