// Differential test for the scalar ports. The reference always drains each
// quotient before accepting another. Both run the same list of operands.
module overlap_check;
    localparam N = 8192;
    reg clk=0, resetn=0;
    always #1 clk = ~clk;
    reg [31:0] x [0:N-1], y [0:N-1];
    reg [31:0] expected [0:N-1], observed [0:N-1];
    integer issued=0, finished=0, ref_issued=0, ref_finished=0;
    integer early=0, times=0, i;
    wire ready, done, ref_done;
    wire [31:0] value, ref_value;
    reg lookahead=0;
    wire request = issued < N && (issued == finished || lookahead);
    wire ref_request = ref_issued < N && ref_issued == ref_finished;
    tang_fp32 #(.SCALAR_EXP(0)) dut(
        .clk(clk), .resetn(resetn), .start(request), .operation(3'd3),
        .a(x[issued%N]), .b(y[issued%N]), .result(value), .complete(done), .div_slot(ready),
        .add_start(1'b0), .add_subtract(1'b0), .add_a(0), .add_b(0),
        .mul_start(1'b0), .mul_a(0), .mul_b(0), .exp_start(1'b0), .exp_input(0));
    oracle_fp32 #(.SCALAR_EXP(0)) orig(
        .clk(clk), .resetn(resetn), .start(ref_request), .operation(3'd3),
        .a(x[ref_issued%N]), .b(y[ref_issued%N]), .result(ref_value), .complete(ref_done),
        .add_start(1'b0), .add_subtract(1'b0), .add_a(0), .add_b(0),
        .mul_start(1'b0), .mul_a(0), .mul_b(0), .exp_start(1'b0), .exp_input(0));

    always @(posedge clk) if (resetn) begin
        // Block some reads as if EXP occupied the score RAM.
        lookahead <= ready && (issued < 1024 || issued%11 != 7);
        if (request) begin
            issued <= issued+1;
            if (lookahead) early <= early+1;
        end
        if (ref_request) ref_issued <= ref_issued+1;
        if (done) begin
            observed[finished] <= value;
            finished <= finished+1;
        end
        if (ref_done) begin
            expected[ref_finished] <= ref_value;
            ref_finished <= ref_finished+1;
        end
        if (finished > issued || issued > finished+2 || times > 300000)
            $fatal(1,"lost/reordered work %0d %0d",issued,finished);
        times <= times+1;
    end

    function automatic [31:0] sample(input integer k);
        case (k%16)
            0: sample=0;
            1: sample=32'h80000000;
            2: sample=32'h00000001;
            3: sample=32'h007fffff;
            4: sample=32'h00800000;
            5: sample=32'h3f800000;
            6: sample=32'h7f800000;
            7: sample=32'hff800000;
            8: sample=32'h7fc01234;
            9: sample=32'h7f7fffff;
            default: sample=$urandom;
        endcase
    endfunction

    initial begin
        for (i=0;i<N;i=i+1) begin
            x[i]=(i%2) ? sample(i/2) : $urandom;
            y[i]=(i%2) ? sample(i/32) : $urandom;
        end
        repeat (4) @(negedge clk);
        resetn=1;
        while (finished<N || ref_finished<N) @(negedge clk);
        if (finished!=N || ref_finished!=N || early < 3000) $fatal(1,"bad coverage");
        for (i=0;i<N;i=i+1)
            if (expected[i] !== observed[i])
                $fatal(1,"i=%0d %h/%h got=%h ref=%h",i,x[i],y[i],observed[i],expected[i]);
        $display("PASS %0d divisions, %0d early launches, %0d clocks",N,early,times);
        $finish;
    end
endmodule
