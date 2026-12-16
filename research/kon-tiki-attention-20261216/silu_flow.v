// One new gate every 27 clocks, using the existing FP32 pipelines.
// All offsets are relative to the first gate scratch read. A read takes 3
// clocks, the normalizer may consume up to 25 clocks, including subnormals.
//
//   read gate     0   issue EXP  3   stream ADD  64   read gate again  70
//   latch DIV    73   issue DIV 74   read up     96   stream MUL       99
//   product     108   address 109   write      110
//
// The product lands on the same cycle as another gate read. Capture it
// then, and request the write address one clock later. Modulo 27 the four
// addresses use slots 0, 16, 15, 1, so a single scratch port is sufficient.
module tang_silu (
    input wire clk, resetn, start, active,
    input wire [11:0] source, destination, last_index,
    output wire [11:0] scratch_address,
    output wire scratch_read, scratch_write, done,
    output wire exp_start, add_start, scalar_start, mul_start, store,
    input wire exp_complete, add_complete, scalar_complete, mul_complete
);
    reg [11:0] gate_address, numerator, up_address, write_address, last_address;
    reg running, serialize;
    reg [4:0] cooldown;
    reg [2:0] fetch;
    reg [44:0] stages;
    wire launch = running && cooldown == 0;
    wire read_gate = stages[5];
    wire read_up = stages[31];
    assign scratch_read = launch || read_gate || read_up;
    assign scratch_write = stages[44];
    assign scratch_address = read_up ? up_address : read_gate ? numerator :
                             scratch_write ? write_address : gate_address;
    assign exp_start = fetch[2];
    assign add_start = active && exp_complete;
    assign scalar_start = stages[8];
    assign mul_start = stages[34];
    assign store = stages[43];
    assign done = scratch_write && write_address == last_address;

    always @(posedge clk) begin
        fetch <= resetn ? {fetch[1:0],launch} : 0;
        stages <= resetn ? {stages[43:0],add_start} : 0;
        if (!resetn) running <= 0;
        else if (start) begin
            gate_address <= destination;
            numerator <= destination;
            up_address <= source;
            write_address <= destination;
            last_address <= destination + last_index;
            // Keep the sequential read-after-write semantics of custom layouts.
            serialize <= destination > source && destination - source <= last_index;
            cooldown <= 0;
            running <= 1;
        end else begin
            if (launch) begin
                running <= !serialize && gate_address != last_address;
                gate_address <= gate_address + 1'b1;
                cooldown <= 26;
            end else if (cooldown != 0) cooldown <= cooldown - 1'b1;
            if (read_gate) numerator <= numerator + 1'b1;
            if (read_up) up_address <= up_address + 1'b1;
            if (scratch_write) begin
                write_address <= write_address + 1'b1;
                if (serialize && !done) running <= 1;
            end
        end
    end
`ifdef TANG_SIM
    reg pending;
    always @(posedge clk) begin
        if (!resetn || start) pending <= 0;
        else if (active) begin
            if ((launch && (read_gate || read_up)) || (read_gate && read_up) ||
                (scratch_read && scratch_write)) $fatal(1,"SiLU scratch port conflict");
            if (scalar_start != add_complete) $fatal(1,"SiLU sum not aligned");
            if (store != mul_complete) $fatal(1,"SiLU product not aligned");
            if (scalar_start) begin
                if (pending) $fatal(1,"SiLU busy divider");
                pending <= 1;
            end
            if (scalar_complete) pending <= 0;
            if (mul_start && pending && !scalar_complete) $fatal(1,"SiLU late division");
        end
    end
`endif
endmodule
