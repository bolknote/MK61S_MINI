// Compare every registered operand to the old pipeline. A burst can
// present a different floating-point number at every cycle.
module operands;
    reg clk=0, push=0, scan=0, decode=0, load=0, scalar_scan=0, scalar_decode=0;
    reg [31:0] stream_value=0, scalar=0, captured_scalar=0;
    wire [32:0] ref_operand,new_operand;
    oracle_fp_operand old(clk,push,scan,decode,stream_value,
                         scalar_scan,scalar_decode,captured_scalar,ref_operand);
    tang_fp_operand dut(clk,push,scan,decode,stream_value,
                       scalar_scan,scalar_decode,load,scalar,new_operand);
    always #1 clk=~clk;
    integer verified=0;
    always @(posedge clk) begin
        scan<=push; decode<=scan;
        if (load) captured_scalar<=scalar;
    end
    task automatic step();
        automatic bit check=decode||scalar_decode;
        @(negedge clk);
        if(check) begin
            if (ref_operand!==new_operand)
                $fatal(1,"operand #%0d expected %x got %x",verified,ref_operand,new_operand);
            verified++;
        end
    endtask
    initial begin
        for (int i=0;i<2048;i++) begin
            for (int j=0;j<7;j++) begin
                stream_value=$urandom;
                if(j==0) stream_value[30:23]=0;
                if(j==1) stream_value[30:23]=255;
                push=1; step();
            end
            push=0; step(); step();
            scalar=$urandom;
            if(i%3==0) scalar[30:23]=0;
            if(i%3==1) scalar[30:23]=255;
            load=1; step(); load=0;
            scalar=$urandom;
            if(captured_scalar[30:23]==0) begin
                scalar_scan=1; step(); scalar_scan=0;
            end
            scalar_decode=1; step(); scalar_decode=0;
        end
        if(verified!=16384) $fatal(1,"lost operand");
        $display("PASS %0d operand conversions",verified);
        $finish;
    end
endmodule
