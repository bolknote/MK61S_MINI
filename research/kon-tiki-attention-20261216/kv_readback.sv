`timescale 1ns/1ps
module kv_readback;
    reg clk=0, dram_clk=0, resetn=0;
    always #10 clk=~clk;
    initial begin #7; forever #20 dram_clk=~dram_clk; end
    reg request=0, writing=0;
    reg [20:0] address;
    reg [7:0] extra;
    reg [31:0] data;
    wire complete;
    wire [31:0] response;
    wire dram_request,dram_write;
    wire [20:0] dram_address;
    wire [31:0] dram_input;
    reg [31:0] mem [0:2097151];
    reg [31:0] fixture [0:524*10*128-1];
`include "dram_bus.svh"
    tang_sdram_cdc bridge (
        .clk(clk), .resetn(resetn), .sdram_clk(dram_clk), .sdram_resetn(resetn),
        .request(request), .write(writing), .address(address), .read_extra(extra),
        .data_in(data), .complete(complete), .data_out(response),
        .sdram_request(dram_request), .sdram_write(dram_write), .sdram_next_read(dram_next),
        .sdram_address(dram_address), .sdram_data_in(dram_input),
        .sdram_complete(dram_complete), .sdram_data_out(dram_output)
    );

    // Keep the 524 original vectors. Give each unused address a distinct
    // pattern to detect aliasing up to the final word of the tenth layer.
    function automatic [31:0] payload(input integer index);
        int pos;
        pos = index % (1024*128);
        if (pos < 524*128)
            payload = fixture[(index/(1024*128))*524*128 + pos];
        else
            payload = index*32'h9e3779b9;
    endfunction

    // Transfer the same logical words as the host CRC command. Keep request
    // high through the last valid word, even across a refresh interruption.
    task automatic transfer(input integer a,n, input bit wr, input integer index,step);
        address=21'(a);
        extra=8'(n-1);
        data=payload(index);
        request=1;
        writing=wr;
        for (int j=0; j<n; j++) begin
            @(negedge clk);
            while (!complete) @(negedge clk);
            if (!wr && response !== payload(index+j*step))
                $fatal(1,"logical %x: %x vs %x",a+j,response,fixture[index+j*step]);
        end
        @(negedge clk);
        request=0;
        writing=0;
    endtask

    task automatic vector(input integer layer, pos, component, count);
        int base,logical,j;
        base=layer*1024*128;
        logical='h88000+layer*131072;
        address=21'(logical+128*pos+32*component);
        extra=8'(count*32-1);
        request=1;
        for (int k=0;k<count;k++) begin
            for (int c=0;c<32;c++) begin
                @(negedge clk);
                while (!complete) @(negedge clk);
                j=base+(pos+k)*128+component*32+c;
                if (response !== payload(j)) $fatal(1,"vector %0d, slot %0d",count,j);
            end
        end
        @(negedge clk);
        request=0;
    endtask

    function automatic [31:0] crc_word(input [31:0] crc, w);
        reg [31:0] r;
        r=crc^w;
        for (int i=0;i<32;i++) r=(r>>1)^(r[0] ? 32'hedb88320 : 32'd0);
        crc_word=r;
    endfunction

    initial begin
        #(64'd4000000000);
        $fatal(1,"readback timeout");
    end
    initial begin
        reg [31:0] crc;
        int base,off;
        $readmemh("kv.hex",fixture);
        repeat(10) @(negedge clk);
        resetn=1;
        wait(configured);
        @(negedge clk);
        // Check the immediately adjacent address ranges too.
        mem['h87fff]=fixture[1];
        mem['h1c8000]=fixture[2];
        transfer('h87fff,1,0,1,1);
        transfer('h1c8000,1,0,2,1);
        for (int l=0;l<10;l++) begin
            base='h88000+l*131072;
            off=l*1024*128;
            for (int j=0;j<1024*128;j++) transfer(base+j,1,1,off+j,1);
        end
        for (int l=0;l<10;l++) begin
            base='h88000+l*131072;
            off=l*1024*128;
            for (int c=0;c<4;c++) begin
                for (int n=1;n<=8;n++) vector(l,0,c,n);
                vector(l,520,c,4);
                for (int pos=8;pos<1024;pos+=8) vector(l,pos,c,8);
            end
            // Host single-word reads, including cache hits and invalidation
            // by a subsequent scalar write to the same physical line.
            transfer(base+33,1,0,off+33,1);
            transfer(base+33,1,1,off+97,1);
            transfer(base+33,1,0,off+97,1);
            transfer(base+33,1,1,off+33,1);
            crc='1;
            for (int j=0;j<1024*128;j++) begin
                transfer(base+j,1,0,off+j,1);
                crc=crc_word(crc,response);
                if (j==512*128-1 || j==524*128-1)
                    $display("CRC %0d %0d %08x",l,(j+1)/128,~crc);
            end
            $fflush();
        end
        transfer('h87fff,1,0,1,1);
        transfer('h1c8000,1,0,2,1);
        if (max_gap>692 || writes!=1310740) $fatal(1,"readback protocol");
        $display("PASS host reads and all vector widths, writes=%0d max_gap=%0d",writes,max_gap);
        $finish;
    end
endmodule
