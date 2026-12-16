// Compare every normalized FP32 word for a full, position-major agent trace.
module runner #(parameter ORIG=0)(
    input wire clk,resetn,start,
    input wire [9:0] pos,
    input wire pair,
    input wire [31:0] maxima [0:3],
    input wire [31:0] score,
    output wire done,read_score,write_score,
    output wire [11:0] read_index,write_index,
    output wire [31:0] written_score
);
    wire [9:0] first_position=pos, second_position=pos+1'b1;
    wire [1:0] last_head=pair?3:1;
    wire [1:0] maximum_head;
    wire [31:0] maximum=maxima[maximum_head];
    wire add_start, add_subtract, add_complete, exp_start, exp_complete, div_start, div_complete;
    wire [31:0] add_a,add_b,add_value,exp_input,exp_value,div_denominator,div_value;
    wire [2:0] operation=3'd3;
    wire mul_start=0;
    wire [31:0] mul_a=0,mul_b=0;
    wire mul_complete;
    wire [31:0] mul_value;
    wire [32:0] mul_registered_b;
    generate if (ORIG) begin
        oracle_softmax normalizer (.*);
        oracle_fp32 fp (.start(div_start),.a(score),.b(div_denominator),
                       .complete(div_complete),.result(div_value),.*);
    end else begin
        tang_softmax normalizer (.*);
        tang_fp32 fp (.start(div_start),.a(score),.b(div_denominator),
                     .complete(div_complete),.result(div_value),.*);
    end endgenerate
endmodule

module replay;
    reg clk=0, resetn=0, start=0, pair;
    reg [9:0] pos;
    reg [31:0] maxima [0:3];
    reg [31:0] mem0 [0:4095],mem1 [0:4095];
    reg [31:0] score0,score1;
    wire done0,done1,read0,read1,write0,write1;
    wire [11:0] ri0,ri1,wi0,wi1;
    wire [31:0] data0,data1;
    runner #(1) old(clk,resetn,start,pos,pair,maxima,score0,done0,read0,write0,ri0,wi0,data0);
    runner #(0) dut(clk,resetn,start,pos,pair,maxima,score1,done1,read1,write1,ri1,wi1,data1);
    always #1 clk=~clk;
    always @(posedge clk) begin
        if (read0) score0<=mem0[ri0];
        if (read1) score1<=mem1[ri1];
        if (write0) mem0[wi0]<=data0;
        if (write1) mem1[wi1]<=data1;
    end
    integer fd,t,k,h,i,n,cycles,at0,at1;
    longint sums0=0,sums1=0,total=0;
    reg [31:0] max_word;
    initial begin
        fd=$fopen("paired.bin","rb");
        if (!fd) $fatal(1,"missing trace");
        repeat(5) @(negedge clk);
        resetn=1;
        for (t=0;t<524;t=t+(t<512?2:1)) begin
            pair=t<512; pos=t;
            for (k=0;k<20;k=k+1) begin
                for(h=0;h<(pair?4:2);h=h+1) begin
                    n=t+1+(h>>1);
                    if ($fread(max_word,fd)!=4) $fatal(1,"truncated maximum");
                    maxima[h]=max_word;
                    if ($fread(mem0,fd,1024*h,n)!=n*4) $fatal(1,"truncated row");
                    for(i=0;i<n;i=i+1) mem1[1024*h+i]=mem0[1024*h+i];
                end
                start=1;
                @(negedge clk);
                start=0;
                cycles=0;at0=0;at1=0;
                while((at0==0 || at1==0) && cycles<500000) begin
                    @(negedge clk);
                    cycles=cycles+1;
                    if(done0) at0=cycles;
                    if(done1) at1=cycles;
                end
                if (at0==0 || at1==0) $fatal(1,"stalled");
                for(h=0;h<(pair?4:2);h=h+1) begin
                    n=t+1+(h>>1);
                    for(i=0;i<n;i=i+1) begin
                        if (mem0[1024*h+i]!==mem1[1024*h+i])
                            $fatal(1,"t=%d group=%d h=%d i=%d %x %x",t,k,h,i,mem0[1024*h+i],mem1[1024*h+i]);
                    end
                    total=total+n;
                end
                // The sequencer observes done on the next active edge.
                sums0=sums0+at0+1;
                sums1=sums1+at1+1;
            end
            if (t==510 || t==523) begin
                $display("PASS phase=%0d words=%0d base=%0d candidate=%0d",pair,total,sums0,sums1);
                total=0;sums0=0;sums1=0;
            end else if(t%128==126) begin
                $display("verified %0d positions",t+2);
                $fflush();
            end
        end
        if($fgetc(fd)!=-1) $fatal(1,"trailing data");
        $fclose(fd);
        $finish;
    end
endmodule
