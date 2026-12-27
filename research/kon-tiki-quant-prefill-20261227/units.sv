// Run the archived FP32+SiLU engine and its successor independently. The
// activation materializer takes a single byte from each quantization quotient.
module arithmetic_path (
    input wire clk, resetn, launch, gate_start, active,
    input wire [31:0] x, scale, data,
    input wire [11:0] source, destination, last_index,
    output wire complete, done, write,
    output wire [31:0] result,
    output reg [31:0] saved,
    output wire [11:0] addr
);
    wire read, exp_start, add_start, scalar_start, mul_start, store;
    wire exp_complete, add_complete, mul_complete;
    wire [31:0] exp_value, add_value, mul_value;
    wire [32:0] mul_registered_b;
    reg scalar_pending;
    reg [31:0] stage1, stage2, word, numerator, divisor;
    always @(posedge clk) begin
        stage1 <= data;
        stage2 <= stage1;
        word <= stage2;
        scalar_pending <= resetn && scalar_start;
        if (scalar_start) begin
            numerator <= word;
            divisor <= add_value;
        end
        if (store) saved <= mul_value;
        if (resetn && (launch || scalar_pending) && fp.step != 0)
            $fatal(1,"busy scalar input");
    end
    tang_silu gate (.scratch_address(addr), .scratch_read(read), .scratch_write(write),
                    .start(gate_start), .scalar_complete(complete), .*);
    tang_fp32 #(.SCALAR_EXP(0)) fp (.start(launch || scalar_pending),
        .operation(launch ? 3'd7 : 3'd3), .a(launch ? x : numerator), .b(launch ? scale : divisor),
        .exp_input(word ^ 32'h80000000), .add_a(32'h3f800000), .add_b(exp_value),
        .add_subtract(1'b0), .mul_a(word), .mul_b(result), .*);
endmodule

module arithmetic_check;
    reg clk=0, resetn=0, launch=0, gate_start=0, active=0;
    always #1 clk = ~clk;
    reg [11:0] source, destination, last_index;
    reg [31:0] x, scale, mem [0:1023], ref_mem [0:1023];
    wire [31:0] result, ref_result, saved, ref_saved;
    wire [11:0] addr, ref_addr;
    wire complete, ref_complete, done, ref_done, write, ref_write;
    arithmetic_path revised (.data(mem[addr[9:0]]), .*);
    ref_arithmetic_path original (.data(ref_mem[ref_addr[9:0]]), .addr(ref_addr),
        .result(ref_result), .saved(ref_saved), .complete(ref_complete),
        .done(ref_done), .write(ref_write), .*);
    integer n=0, shorter=0, changed=0, clocks=0, original_clocks=0;
    integer i, j;
    reg [31:0] random_word;
    // Same rounding as QUANT_PREPARE, QUANT_ALIGN and QUANT_STORE in model.v.
    function automatic [7:0] encode(input [31:0] v);
        reg [8:0] shifted;
        reg [7:0] m;
        begin
            shifted = {1'b1,v[22:0]} >> (5'd21 - v[27:23]);
            m = v[30:23] <= 125 ? 8'd0 :
                v[30:23] >= 150 ? 8'd127 : shifted[8:1] + shifted[0];
            encode = v[31] ? -m : m;
        end
    endfunction
    function automatic [7:0] narrow_encode(input [31:0] v);
        reg [8:0] shifted;
        reg [7:0] m;
        begin
            shifted = {1'b1,v[22:15]} >> (4'd6 - v[26:23]);
            m = v[30:23] <= 125 ? 8'd0 :
                v[30:23] >= 150 ? 8'd127 : shifted[8:1] + shifted[0];
            narrow_encode = v[31] ? -m : m;
        end
    endfunction
    task automatic quantize(input [31:0] a, b);
        integer t, latency, baseline;
        reg [31:0] r, ref_r;
        begin
            x=a; scale=b; launch=1;
            @(negedge clk);
            launch=0; t=1; latency=0; baseline=0;
            while (!latency || !baseline) begin
                if (complete) begin latency=t; r=result; end
                if (ref_complete) begin baseline=t; ref_r=ref_result; end
                if (t>35) $fatal(1,"division timeout");
                @(negedge clk);
                t=t+1;
            end
            if (encode(r) !== encode(ref_r) || latency>baseline)
                $fatal(1,"quant %x/%x got %x (%x) expected %x (%x)",a,b,r,encode(r),ref_r,encode(ref_r));
            if ((r[30:23]<=134 || r[30:23]==255) && narrow_encode(r)!==encode(ref_r))
                $fatal(1,"narrow alignment %x %x",r,ref_r);
            // x / scale = 2.499999903... rounds to 2.5 in FP32, then 3 in INT8.
            if (a==32'h404587e6 && b==32'h3f9e0652 &&
                (r!==32'h40200000 || encode(r)!==3 || latency!=baseline))
                $fatal(1,"shortened an ambiguous half threshold");
            shorter += (latency<baseline);
            changed += (r!=ref_r);
            clocks += latency; original_clocks += baseline;
            n += 1;
        end
    endtask
    task automatic silu(input integer start_in, start_out, size);
        integer k, t, a, b, na, nb;
        begin
            source=start_in; destination=start_out; last_index=size-1;
            for (k=0;k<1024;k=k+1) begin
                mem[k]=$urandom;
                case (k%17)
                    0: mem[k]=0;
                    1: mem[k]=32'h80000000;
                    2: mem[k]=1;
                    3: mem[k]=32'h807fffff;
                    4: mem[k]=32'h00800000;
                    5: mem[k]=32'h7f800000;
                    6: mem[k]=32'hff800000;
                    7: mem[k]=32'h7fc05432;
                    8: mem[k]=32'hbf800000;
                    9: mem[k]=32'h7f7fffff;
                    default: if (k&1) mem[k][30:23]=8'd115+(k%17);
                endcase
                ref_mem[k]=mem[k];
            end
            gate_start=1;
            @(negedge clk);
            gate_start=0; active=1; a=0; b=0; na=0; nb=0; t=0;
            while (!a || !b) begin
                @(negedge clk);
                t=t+1;
                if (write) begin
                    if (addr!=start_out+na) $fatal(1,"SiLU order");
                    mem[addr[9:0]]=saved;
                    na=na+1;
                end
                if (ref_write) begin
                    ref_mem[ref_addr[9:0]]=ref_saved;
                    nb=nb+1;
                end
                if (done) a=t;
                if (ref_done) b=t;
                if (t>120000) $fatal(1,"SiLU timeout");
            end
            @(negedge clk);
            active=0;
            if (na!=size || nb!=size || a>b) $fatal(1,"SiLU count or latency");
            for (k=0;k<1024;k=k+1)
                if (mem[k] !== ref_mem[k]) $fatal(1,"SiLU word %d: %x != %x",k,mem[k],ref_mem[k]);
            $display("SiLU %d/%d n=%d exact, clocks %d -> %d",source,destination,size,b,a);
        end
    endtask
    initial begin
        repeat (5) @(negedge clk);
        resetn=1;
        for (i=0;i<65536;i=i+1) begin
            random_word=$urandom;
            case (i%8)
                0: quantize(random_word,$urandom);
                1: quantize(random_word & 32'h807fffff, ($urandom & 32'h007fffff) | 1);
                2: quantize(random_word,32'h3f800000);
                3: quantize(random_word & 32'h807fffff,32'h00000001);
                default: quantize({random_word[31],8'd120+(8'(i%15)),random_word[22:0]},
                                    ($urandom & 32'h007fffff) | 32'h3f800000);
            endcase
        end
        // Adjacent binary32 encodings of x for x/scale near every half integer.
        if (half_vectors[2]!==32'h404587e6) $fatal(1,"half vector table");
        for (i=0;i<128;i=i+1)
            for (j=-4;j<=4;j=j+1) begin
                quantize(half_vectors[i]+j,32'h3f9e0652);
                quantize((half_vectors[i]+j) | 32'h80000000,32'h3f9e0652);
            end
        quantize(0,0);
        quantize(32'h7fc12345,0);
        quantize(32'h80000000,32'h7f800000);
        quantize(32'h00000001,32'h00000002);
        if (n!=67844 || !changed || !shorter || shorter==n) $fatal(1,"quantizer coverage");
        $display("QDIV exact bytes=%d short=%d changed_intermediate=%d clocks=%d -> %d",
                 n,shorter,changed,original_clocks,clocks);
        silu(0,512,384);
        silu(384,0,384);
        silu(0,0,128);
        silu(0,1,65);
        silu(7,31,1);
        $finish;
    end
    reg [31:0] half_vectors [0:127];
    initial $readmemh("half.hex",half_vectors);
endmodule
