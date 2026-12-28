// A slow scalar host access must still work before and after each KV block.
module store_tb;
    reg clk=0, dram_clk=0, resetn=0;
    always #7 clk = !clk;
    integer phase;
    initial begin
        if (!$value$plusargs("phase=%d",phase)) phase=1;
        #(phase);
        forever #12 dram_clk = !dram_clk;
    end
    reg [31:0] mem [0:2097151];
    reg [20:0] address;
    reg [31:0] data_in;
    reg [7:0] extra;
    reg request=0, wr=0;
    wire ack, dram_request, dram_write;
    wire [20:0] dram_address;
    wire [31:0] data_out, dram_input;
    `include "bus63.svh"
    tang_sdram_cdc bridge (
        .clk(clk), .resetn(resetn), .sdram_clk(dram_clk), .sdram_resetn(resetn),
        .request(request), .write(wr), .address(address), .read_extra(extra),
        .data_in(data_in), .complete(ack), .data_out(data_out),
        .sdram_request(dram_request), .sdram_write(dram_write), .sdram_next_read(dram_next),
        .sdram_address(dram_address), .sdram_data_in(dram_input),
        .sdram_complete(dram_complete), .sdram_data_out(dram_output)
    );
    integer commands=0;
    reg last_req=0;
    always @(posedge dram_clk) begin
        if (dram_write && dram_request && !last_req) commands <= commands+1;
        last_req <= dram_request;
    end
    task automatic transact(input [20:0] addr, input [31:0] val, input bit store, batch);
        @(negedge clk);
        address=addr; data_in=val; request=1; wr=store; extra=batch?8'd32:0;
        do @(negedge clk); while (!ack);
        if (!store && data_out !== val) $fatal(1,"read %h = %h, expected %h",addr,data_out,val);
        request=0;
    endtask
    integer row, i;
    reg [20:0] base;
    initial begin
        #20000000; $fatal(1,"timeout");
    end
    initial begin
        repeat (8) @(negedge clk);
        resetn=1;
        for (row=0; row<80; row++) begin
            base=21'h88000+row*32;
            transact(base+13,32'hcafebabe,1,0);
            transact(base+13,32'hcafebabe,0,0);
            for (i=0;i<32;i++) begin
                if ((i+row)%7==0) repeat (5) @(negedge clk);
                transact(base+i,32'hdead0000+row*32+i,1,1);
                if (writes != row*34+1+(i==31?32:0)) $fatal(1,"early or missing writes");
            end
            if (commands != row*3+2) $fatal(1,"expected one write descriptor per block");
            transact(base+13,32'hdead0000+row*32+13,0,0);
            transact(base+13,32'h51eed123,1,0);
            for (i=0;i<32;i++)
                transact(base+i,i==13?32'h51eed123:32'hdead0000+row*32+i,0,0);
        end
        if (commands!=240 || writes!=2720 || refreshes<10 || max_gap>800)
            $fatal(1,"incorrect transfer or refresh counts");
        $display("PASS phase=%0d descriptors=%0d words=%0d refresh=%0d max_gap=%0d",
                 phase,commands,writes,refreshes,max_gap);
        $finish;
    end
endmodule
