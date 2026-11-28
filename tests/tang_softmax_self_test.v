`timescale 1ns/1ps

module tang_softmax_self_test;
    reg clk=0, resetn=0, start=0;
    always #5 clk=~clk;
    reg [9:0] first_position, second_position;
    reg [1:0] last_head;
    reg [31:0] scores [0:4095], expected [0:4095], maxima [0:3];
    reg [31:0] score;
    wire done, read_score, write_score, subtract, add_start, exp_start, div_start;
    wire add_complete, exp_complete, div_complete;
    wire [1:0] maximum_head;
    wire [11:0] read_index, write_index;
    wire [31:0] written_score, add_a, add_b, add_value;
    wire [31:0] exp_input, exp_value, div_denominator, div_value;
    tang_softmax dut (
        .clk(clk), .resetn(resetn), .start(start), .first_position(first_position),
        .second_position(second_position), .last_head(last_head), .done(done),
        .maximum_head(maximum_head), .maximum(maxima[maximum_head]),
        .read_score(read_score), .read_index(read_index), .score(score),
        .write_score(write_score), .write_index(write_index), .written_score(written_score),
        .add_start(add_start), .add_subtract(subtract), .add_a(add_a), .add_b(add_b),
        .add_complete(add_complete), .add_value(add_value),
        .exp_start(exp_start), .exp_input(exp_input), .exp_complete(exp_complete), .exp_value(exp_value),
        .div_start(div_start), .div_denominator(div_denominator),
        .div_complete(div_complete), .div_value(div_value)
    );
    always @(posedge clk) begin
        if (read_score) score <= scores[read_index];
        if (write_score) scores[write_index] <= written_score;
    end

    tang_fp32 arithmetic (
        .clk(clk), .resetn(resetn), .start(div_start), .operation(3'd3),
        .a(score), .b(div_denominator), .complete(div_complete), .result(div_value),
        .add_start(add_start), .add_subtract(subtract), .add_a(add_a), .add_b(add_b),
        .add_complete(add_complete), .add_value(add_value),
        .mul_start(1'b0), .mul_a(32'b0), .mul_b(32'b0), .mul_complete(), .mul_value(), .mul_registered_b(),
        .exp_start(exp_start), .exp_input(exp_input), .exp_complete(exp_complete), .exp_value(exp_value)
    );

    reg ref_start=0;
    reg [2:0] ref_operation;
    reg [31:0] ref_a, ref_b;
    wire ref_complete;
    wire [31:0] ref_result;
    tang_fp32 reference (
        .clk(clk), .resetn(resetn), .start(ref_start), .operation(ref_operation),
        .a(ref_a), .b(ref_b), .complete(ref_complete), .result(ref_result),
        .add_start(1'b0), .add_subtract(1'b0), .add_a(32'b0), .add_b(32'b0),
        .add_complete(), .add_value(),
        .mul_start(1'b0), .mul_a(32'b0), .mul_b(32'b0), .mul_complete(), .mul_value(), .mul_registered_b(),
        .exp_start(1'b0), .exp_input(32'b0), .exp_complete(), .exp_value()
    );
    task scalar;
        input [2:0] op;
        input [31:0] a,b;
        output [31:0] result;
        begin
            @(negedge clk);
            ref_operation=op; ref_a=a; ref_b=b; ref_start=1;
            @(negedge clk);
            ref_start=0;
            while (!ref_complete) @(negedge clk);
            result=ref_result;
        end
    endtask

    localparam [31:0] UNTOUCHED=32'h7fc00123;
    task compare;
        input [9:0] position;
        input pair;
        input clip;
        integer h, i, limit, cycles;
        reg [31:0] sum, delta, exponential;
        begin
            first_position=position;
            second_position=position+1'b1;
            last_head=pair ? 3 : 1;
            for (i=0; i<4096; i=i+1) begin
                scores[i]=UNTOUCHED;
                expected[i]=UNTOUCHED;
            end
            for (h=0; h<=last_head; h=h+1) begin
                maxima[h]=32'h40000000+(h << 18);
                limit=h>=2 ? second_position : first_position;
                for (i=0; i<=limit; i=i+1) begin
                    if (i==0) scores[h*1024+i]=maxima[h];
                    else if (clip && i%11<6) scores[h*1024+i]=32'hc3800000;
                    else scores[h*1024+i]=32'h3f000000|((i*307+(h+1)*29917)&32'h007fffff);
                end
                // The old softmax adds in increasing position order and
                // divides each exponent directly by the rounded sum.
                sum=0;
                for (i=0; i<=limit; i=i+1) begin
                    scalar(1,scores[h*1024+i],maxima[h],delta);
                    scalar(6,delta,0,exponential);
                    expected[h*1024+i]=exponential;
                    scalar(0,sum,exponential,sum);
                end
                for (i=0; i<=limit; i=i+1)
                    scalar(3,expected[h*1024+i],sum,expected[h*1024+i]);
            end
            @(negedge clk); start=1;
            @(negedge clk); start=0;
            cycles=0;
            while (!done && cycles<1000000) begin
                cycles=cycles+1;
                @(negedge clk);
            end
            if (!done) $fatal(1,"softmax stalled");
            for (i=0; i<4096; i=i+1)
                if (scores[i] !== expected[i])
                    $fatal(1,"position=%0d pair=%0d element=%0d got=%08x expected=%08x",
                           position,pair,i,scores[i],expected[i]);
            $display("Softmax position=%0d pair=%0d clip=%0d: %0d cycles, exact",position,pair,clip,cycles);
        end
    endtask

    initial begin
        repeat (4) @(negedge clk);
        resetn=1;
        compare(0,0,0);
        compare(7,1,1);
        compare(31,0,1);
        compare(511,1,0);
        compare(1022,1,1);
        $finish;
    end
    initial begin
        #20000000;
        $fatal(1,"softmax test timed out");
    end
endmodule
