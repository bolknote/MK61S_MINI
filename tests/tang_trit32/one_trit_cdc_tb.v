`timescale 1ns/1ps
module one_trit_cdc_tb #(parameter LANES = 6);
    reg clk=0, fast=0, resetn=0;
    always #4 clk=~clk;
    always #2 fast=~fast;
    reg wr=0, req=0, test=0, single_position=0;
    reg [$clog2(LANES*64)-1:0] addr;
    reg [5:0] index;
    reg [63:0] data, weights;
    wire ready, tested;
    wire [LANES*15-1:0] sums;
    wire [14:0] test_sum;
    tang_dot_cdc #(.LANES(LANES),.TERNARY_FFN(1),.TRIT_DOT(2)) dut(
        .clk(clk), .fast_clk(fast), .resetn(resetn), .fast_resetn(resetn),
        .write_activation(wr), .write_address(addr), .write_data(data),
        .request(req), .test(test), .ternary(!test), .first_weights(weights[31:0]),
        .weights(test ? 32'h99999999 : weights[63:32]), .read_address(index),
        .test_activations(64'h0101010101010101), .ready(ready), .test_ready(tested),
        .sums(sums), .test_sum(test_sum), .single_position(single_position)
    );
    function integer x(input integer lane,g,i);
        x=(i*i+lane*i+7*g+i*g/3+2)%3-1;
    endfunction
    function integer w(input integer g,i);
        w=(i+i/4+g+1)%3-1;
    endfunction
    integer expected [0:19][0:LANES-1], tags[0:19], positions[0:19], sent=0, got=0;
    integer reads=0, expected_reads=0;
    always @(posedge fast) if (resetn && dut.active) reads=reads+1;
    task send_group(input integer g);
        integer l,i;
        begin
            @(negedge clk);
            tags[sent]=g;
            single_position=LANES==4 && g%2==0;
            positions[sent]=g<0 || single_position ? 1 : LANES;
            expected_reads=expected_reads+positions[sent];
            if (g<0) test=1;
            else begin
                req=1;
                index=4*g+2;
                for(i=0;i<32;i=i+1) weights[2*i+:2]=w(g,i);
                for(l=0;l<positions[sent];l=l+1) begin
                    expected[sent][l]=0;
                    for(i=0;i<32;i=i+1) expected[sent][l]=expected[sent][l]+x(l,g,i)*w(g,i);
                end
            end
            sent=sent+1;
            @(negedge clk);
            req=0; test=0;
        end
    endtask
    integer check_lane;
    always @(posedge clk) if (resetn && (ready||tested)) begin
        if (got>=sent || tested !== (tags[got]<0) || ready===tested) $fatal(1,"Retirement order at %0d",got);
        if (tested && test_sum!==15'd8) $fatal(1,"Q4 diagnostic at %0d",got);
        if (ready) for(check_lane=0;check_lane<positions[got];check_lane=check_lane+1)
            if ($signed(sums[15*check_lane+:15]) !== expected[got][check_lane])
                $fatal(1,"Trit group %0d lane %0d",tags[got],check_lane);
        got=got+1;
    end
    integer g,l,i;
    initial begin
        repeat(5) @(negedge clk);
        resetn=1;
        for(l=0;l<LANES;l=l+1) for(g=0;g<12;g=g+1) begin
            @(negedge clk); wr=1; addr=l*64+g;
            for(i=0;i<32;i=i+1) data[2*i+:2]=x(l,g,i);
        end
        @(negedge clk); wr=0;
        for(g=0;g<12;g=g+3) begin
            send_group(g); send_group(g+1); send_group(-1); send_group(g+2);
            wait(got==sent);
        end
        if (reads!=expected_reads) $fatal(1,"Activation reads %0d, expected %0d",reads,expected_reads);
        $display("PASS %0d lanes, %0d activation reads, 4 interleaved Q4 diagnostics",LANES,reads);
        $finish;
    end
    initial begin #20000; $fatal(1,"Timeout after %0d of %0d",got,sent); end
endmodule
