// Two independent engines see the same Q and an address-stable KV image.
// Their clocks are shared, but read requests and completion times differ.
module path_check (
    input wire clk, resetn, start, pair, query_write, result_read, grant,
    input wire [9:0] first_position,
    input wire [6:0] query_index, result_index,
    input wire [31:0] query_data,
    output wire done,
    output wire [31:0] result,
    output wire [20:0] memory_address,
    input wire [31:0] memory_data
);
    wire [20:0] key_base = 0;
    wire profile_softmax, profile_wait_memory, memory_request, memory_burst;
    wire [2:0] extra_rows, scalar_operation;
    wire scalar_start, scalar_complete, exp_start, exp_complete;
    wire mul_start, mul_complete, add_start, add_complete, add_subtract;
    wire [31:0] scalar_a, scalar_b, scalar_value, exp_input, exp_value;
    wire [31:0] mul_a, mul_b, mul_value, add_a, add_b, add_value;
    wire [32:0] mul_registered_b;
    wire memory_complete = memory_request && grant;
    tang_attention dut (.*);
    tang_fp32 #(.SCALAR_EXP(0)) math (.start(scalar_start), .operation(scalar_operation),
        .a(scalar_a), .b(scalar_b), .complete(scalar_complete), .result(scalar_value), .*);
endmodule

module attention_boundary;
    reg clk = 0, resetn = 0, start = 0, pair = 0, query_write = 0, result_read = 0, grant = 0;
    reg [9:0] first_position;
    reg [6:0] query_index, result_index;
    reg [31:0] query_data, kv [0:131071];
    wire done, ref_done;
    wire [31:0] result, ref_result;
    wire [20:0] addr, ref_addr;
    path_check revised (.memory_address(addr), .memory_data(kv[addr[16:0]]), .*);
    ref_path_check original (.memory_address(ref_addr), .memory_data(kv[ref_addr[16:0]]),
                             .result(ref_result), .done(ref_done), .*);
    always #1 clk = ~clk;
    integer checked = 0, cases = 0;
    integer clocks = 0, old_clocks = 0;

    function automatic [31:0] sample(input integer seed);
        reg [31:0] v;
        begin
            v = $urandom;
            case (seed % 23)
                0: sample = 32'h00000000;
                1: sample = 32'h80000000;
                2: sample = 32'h00000001;
                3: sample = 32'h807fffff;
                4: sample = 32'h00800000;
                5: sample = 32'h3f804000;
                default: sample = {v[31],8'd116+{4'b0,v[30:27]},v[22:0]};
            endcase
        end
    endfunction

    task automatic check(input integer pos, input bit paired, input integer stall);
        integer i, ticks, elapsed, reference;
        begin
            first_position = pos[9:0];
            pair = paired;
            for (i=0;i<128;i=i+1) begin
                query_index = i[6:0];
                query_write = 1;
                query_data = sample(i+pos);
                @(negedge clk);
            end
            query_write = 0;
            ticks = 0;
            elapsed = 0;
            reference = 0;
            start = 1;
            @(negedge clk);
            start = 0;
            while (elapsed == 0 || reference == 0) begin
                grant = ($urandom % 100) >= stall;
                @(negedge clk);
                ticks = ticks + 1;
                if (done) elapsed = ticks;
                if (ref_done) reference = ticks;
                if (ticks > 1200000) $fatal(1,"timeout %d %d",pos,paired);
            end
            for (i=0;i<(paired ? 128 : 64);i=i+1) begin
                result_read = 1;
                result_index = i[6:0];
                @(negedge clk);
                if (result !== ref_result)
                    $fatal(1,"mismatch at %d pair=%d i=%d %x %x",pos,paired,i,result,ref_result);
                checked = checked + 1;
            end
            result_read = 0;
            cases = cases + 1;
            clocks = clocks + elapsed;
            old_clocks = old_clocks + reference;
            if (!$test$plusargs("sweep"))
                $display("position=%0d pair=%0d stall=%0d before=%0d after=%0d",pos,paired,stall,reference,elapsed);
        end
    endtask
    integer k;
    initial begin
        for (k=0;k<131072;k=k+1) kv[k] = sample(k);
        repeat (4) @(negedge clk);
        resetn = 1;
        if ($test$plusargs("sweep")) begin
            // All causal lengths in one head pair with immediate KV grants.
            for (k=0;k<512;k=k+2) check(k,1,0);
            if (cases != 256 || checked != 32768) $fatal(1,"incomplete sweep");
            $display("SWEEP %0d %0d %0d",old_clocks,clocks,checked);
            $finish;
        end
        for (k=0;k<18;k=k+1) begin
            check(k,0,20);
            check(k,1,25);
        end
        check(31,1,66);
        check(63,0,48);
        check(254,1,3);
        check(510,1,0);
        check(511,1,40);
        check(512,0,15);
        check(1022,1,25);
        check(1023,0,50);
        if (cases != 44 || checked != 4288) $fatal(1,"incomplete boundary test");
        $display("PASS %0d cases, %0d FP32 results",cases,checked);
        $finish;
    end
endmodule
