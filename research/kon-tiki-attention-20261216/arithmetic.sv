// Same scalar inputs and original unmodified reference RTL, including
// the signed cross-term that first differed on a real position-7 head.
module arithmetic;
    reg clk=0, resetn=0, start=0, root=0;
    reg [32:0] a,b;
    wire ref_done, done;
    wire [40:0] ref_raw, raw;
    oracle_fp_divsqrt original(clk,resetn,start,root,a,b,ref_done,ref_raw);
    tang_fp_divsqrt fast(clk,resetn,start,root,a,b,done,raw);
    reg exp_start=0, ref_start=0;
    reg [31:0] value;
    wire [31:0] ref_result, result;
    wire valid,ref_valid;
    oracle_exp32 exp_ref(clk,resetn,ref_start,value,ref_valid,ref_result);
    tang_exp32 exp_dut(clk,resetn,exp_start,value,valid,result);
    integer i,cycles,got;
    reg [40:0] fast_result;
    reg [31:0] stimuli[0:4095],gold[0:4095];
    always #1 clk=~clk;
    initial begin
        repeat (4) @(negedge clk);
        resetn=1;
        for(i=0;i<8192;i=i+1) begin
            a={$urandom,$urandom}; b={$urandom,$urandom};
            root=(i%4)==0;
            // Most operands are normal recoded values. Leave zeros, signed
            // values, infinities, and NaNs among the unconstrained inputs.
            if(i%5!=0) begin
                a[32:29]=4'b0100;
                b[32:29]=4'b0100;
            end
            start=1;
            @(negedge clk);
            start=0;
            cycles=0; got=0;
            while(!ref_done || !got) begin
                if(done) begin fast_result=raw; got=1; end
                if(!ref_done || !got) @(negedge clk);
                cycles=cycles+1;
                if(cycles>40) $fatal(1,"division timeout");
            end
            if (fast_result!==ref_raw) $fatal(1,"mismatch at %d: %x %x",i,fast_result,ref_raw);
            @(negedge clk);
        end
        for(i=0;i<4096;i=i+1) begin
            value=$urandom;
            if(i%2==0) value[30:23]=110+i%24;
            case(i)
                0:value=32'hb9984000;
                1:value=32'h00000000;
                2:value=32'h42b00000;
                3:value=32'hc2cff000;
                4:value=32'h7f800000;
                5:value=32'hff800000;
                6:value=32'h7fc12345;
                7:value=32'h80000000;
                default:begin end
            endcase
            stimuli[i]=value;
            ref_start=1;
            @(negedge clk);
            ref_start=0;
            while(!ref_valid) @(negedge clk);
            gold[i]=ref_result;
            @(negedge clk);
        end
        got=0;
        for(cycles=0;cycles<4096*`TEST_INTERVAL+90;cycles=cycles+1) begin
            exp_start=cycles%(`TEST_INTERVAL)==0 && cycles<4096*`TEST_INTERVAL;
            if(exp_start) value=stimuli[cycles/(`TEST_INTERVAL)];
            @(negedge clk);
            if(valid) begin
                if (got>=4096 || result!==gold[got])
                    $fatal(1,"exp[%0d] %x produced %x, expected %x",got,stimuli[got],result,gold[got]);
                got=got+1;
            end
        end
        if(got!=4096) $fatal(1,"lost EXP");
        $display("PASS 8192 DIV/SQRT and 4096 EXP, II=%0d",`TEST_INTERVAL);
        $finish;
    end
endmodule
