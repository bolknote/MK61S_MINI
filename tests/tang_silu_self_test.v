`timescale 1ns/1ps

module tang_silu_self_test;
    reg clk=0, resetn=0, start=0;
    always #5 clk=~clk;

    reg [11:0] source, destination, last_index;
    reg [31:0] words [0:127], expected [0:127];
    reg [31:0] read_word, scratch_data;
    wire [11:0] address;
    wire read_request, write_word, done, exp_start, exp_complete, scalar_start, scalar_complete;
    wire [2:0] scalar_operation;
    wire [31:0] exp_input, exp_value, scalar_a, scalar_b, scalar_value;
    reg scalar_pending, write_pending;
    reg [2:0] operation;
    reg [11:0] ram_address;
    reg [31:0] a, b, written;

    tang_silu dut (
        .clk(clk), .resetn(resetn), .start(start),
        .source(source), .destination(destination), .last_index(last_index),
        .scratch_address(address), .scratch_data(scratch_data), .scratch_read(read_request),
        .scratch_write(write_word), .done(done),
        .exp_start(exp_start), .exp_input(exp_input), .exp_complete(exp_complete), .exp_value(exp_value),
        .scalar_start(scalar_start), .scalar_operation(scalar_operation), .scalar_a(scalar_a), .scalar_b(scalar_b),
        .scalar_complete(scalar_complete), .scalar_value(scalar_value)
    );
    tang_fp32 #(.SCALAR_EXP(0)) arithmetic (
        .clk(clk), .resetn(resetn), .start(scalar_pending), .operation(operation),
        .a(a), .b(b), .complete(scalar_complete), .result(scalar_value),
        .add_start(1'b0), .add_subtract(1'b0), .add_a(32'b0), .add_b(32'b0), .add_complete(), .add_value(),
        .mul_start(1'b0), .mul_a(32'b0), .mul_b(32'b0), .mul_complete(), .mul_value(), .mul_registered_b(),
        .exp_start(exp_start), .exp_input(exp_input), .exp_complete(exp_complete), .exp_value(exp_value)
    );

    integer writes=0, cycles=0;
    always @(posedge clk) begin
        cycles <= cycles + 1;
        scalar_pending <= resetn && scalar_start;
        if (scalar_start) begin operation <= scalar_operation; a <= scalar_a; b <= scalar_b; end
        if (read_request || write_word) ram_address <= address;
        write_pending <= resetn && write_word;
        if (write_word) written <= scalar_value;
        if (write_pending) begin
            if (int'(ram_address) != int'(destination)+writes) $fatal(1,"SiLU write order");
            words[ram_address[6:0]] <= written;
            writes <= writes+1;
        end else read_word <= words[ram_address[6:0]];
        scratch_data <= read_word;
    end

    reg ref_start=0;
    reg [2:0] ref_operation;
    reg [31:0] ref_a, ref_b;
    wire ref_complete;
    wire [31:0] ref_value;
    tang_fp32 reference (
        .clk(clk), .resetn(resetn), .start(ref_start), .operation(ref_operation),
        .a(ref_a), .b(ref_b), .complete(ref_complete), .result(ref_value),
        .add_start(1'b0), .add_subtract(1'b0), .add_a(32'b0), .add_b(32'b0), .add_complete(), .add_value(),
        .mul_start(1'b0), .mul_a(32'b0), .mul_b(32'b0), .mul_complete(), .mul_value(), .mul_registered_b(),
        .exp_start(1'b0), .exp_input(32'b0), .exp_complete(), .exp_value()
    );

    task automatic compute(input [2:0] op, input [31:0] a,b, output [31:0] result);
        begin
            @(negedge clk);
            ref_operation=op;
            ref_a=a;
            ref_b=b;
            ref_start=1;
            @(negedge clk);
            ref_start=0;
            while (!ref_complete) @(negedge clk);
            result=ref_value;
        end
    endtask

    function automatic [31:0] sample(input integer i, input bit exceptional);
        if (exceptional && i%8<5) begin
            case (i%8)
                0: sample=32'hc3000000;
                1: sample=32'h43000000;
                2: sample=32'h7fc12345;
                3: sample=32'h80000000;
                default: sample=32'h00000001;
            endcase
        end else sample={i[0],8'd124+{6'b0,i[5:4]},i[6:0],16'h35af};
    endfunction

    task automatic check(input [11:0] src,dst, input integer count, input bit exceptional);
        reg [31:0] gate, value;
        integer i, began, sequential_cycles, pipe_cycles;
        begin
            source=src; destination=dst; last_index=12'(count-1);
            writes=0;
            for (i=0;i<128;i++) begin
                words[i]=sample(i,exceptional);
                expected[i]=words[i];
            end
            began=cycles;
            for (i=0;i<count;i++) begin
                gate=expected[int'(dst)+i];
                compute(6,gate ^ 32'h80000000,0,value);
                compute(0,32'h3f800000,value,value);
                compute(3,gate,value,value);
                compute(2,value,expected[int'(src)+i],value);
                expected[int'(dst)+i]=value;
            end
            sequential_cycles=cycles-began;
            began=cycles;
            start=1;
            @(negedge clk);
            start=0;
            while (!done) @(negedge clk);
            repeat (2) @(negedge clk);
            pipe_cycles=cycles-began;
            if (writes != count) $fatal(1,"SiLU write count %0d, expected %0d",writes,count);
            for (i=0;i<128;i++)
                if (words[i] !== expected[i]) $fatal(1,"SiLU word %0d, %h != %h",i,words[i],expected[i]);
            if (count == 48 && pipe_cycles >= sequential_cycles) $fatal(1,"SiLU did not pipeline");
            $display("SiLU src=%0d dst=%0d count=%0d scalar=%0d pipelined=%0d, exact",
                src,dst,count,sequential_cycles,pipe_cycles);
        end
    endtask

    initial begin
        repeat (4) @(negedge clk);
        resetn=1;
        check(48,0,48,0);
        check(64,7,31,1);
        check(19,19,24,1);
        check(17,19,24,0);
        check(19,17,24,1);
        check(19,17,1,1);
        $finish;
    end
    initial begin #2_000_000; $fatal(1,"SiLU timeout"); end
endmodule
