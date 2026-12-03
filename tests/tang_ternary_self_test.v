`timescale 1ns/1ps

module tang_ternary_self_test #(parameter TRIT_DOT=0);
    localparam LANES = 6;
    reg clk=0, fast_clk=0, resetn=0;
    always #10 clk=~clk;
    always #5 fast_clk=~fast_clk;
    reg write_activation=0, request=0, ternary=0, test=0;
    reg [8:0] write_address;
    reg [5:0] read_address;
    reg [63:0] write_data, test_activations;
    reg [31:0] weights, first_weights;
    wire ready, test_ready;
    wire [LANES*15-1:0] sums;
    wire [14:0] test_sum;
    tang_dot_cdc #(.LANES(LANES), .TERNARY_FFN(1), .TRIT_DOT(TRIT_DOT)) dut (
        .clk(clk), .resetn(resetn), .fast_clk(fast_clk), .fast_resetn(resetn),
        .write_activation(write_activation), .write_address(write_address), .write_data(write_data),
        .request(request), .test(test), .ternary(ternary), .weights(weights), .first_weights(first_weights),
        .read_address(read_address), .single_position(1'b0),
        .test_activations(test_activations), .ready(ready), .test_ready(test_ready),
        .sums(sums), .test_sum(test_sum)
    );

    reg [63:0] activations [0:LANES-1][0:47];
    reg [LANES*15-1:0] expected [0:511];
    integer sent=0, received=0;
    always @(negedge clk) if (resetn && ready) begin
        if (received >= sent || sums !== expected[received])
            $fatal(1,"Dot %0d, got %h expected %h",received,sums,expected[received]);
        received=received+1;
    end

    task automatic send(input bit trits, input integer index, input logic [63:0] codes);
        integer lane, j, weight, a, total;
        reg [63:0] chunk;
        begin
            for (lane=0; lane<LANES; lane=lane+1) begin
                total=0;
                for (j=0; j<(trits ? 32 : 8); j=j+1) begin
                    chunk=activations[lane][index+j/8];
                    a=int'($signed(chunk[8*(j%8) +: 8]));
                    if (trits) begin
                        case (codes[2*j +: 2])
                            2'b01: weight=1;
                            2'b11: weight=-1;
                            default: weight=0;
                        endcase
                    end else weight=int'(codes[4*j +: 4])-8;
                    total=total+weight*a;
                end
                expected[sent][lane*15 +: 15]=15'(total);
            end
            sent=sent+1;
            request=1;
            ternary=trits;
            read_address=6'(index);
            first_weights=codes[31:0];
            weights=trits ? codes[63:32] : codes[31:0];
            @(negedge clk);
        end
    endtask

    integer lane, word_index, iteration;
    initial begin
        repeat(5) @(negedge clk);
        resetn=1;
        for (lane=0; lane<LANES; lane=lane+1) begin
            for (word_index=0; word_index<48; word_index=word_index+1) begin
                write_activation=1;
                write_address={3'(lane),6'(word_index)};
                write_data=word_index<4 ? 64'h8080808080808080 : {$urandom(),$urandom()};
                activations[lane][word_index]=write_data;
                @(negedge clk);
            end
        end
        write_activation=0;
        // All 32 terms hit +128, then -128. Exercise neighboring Q4
        // requests with the same activation memory and FIFO.
        send(1,0,64'hffffffffffffffff);
        send(1,0,64'h5555555555555555);
        send(0,0,64'h00000000);
        send(0,1,64'hffffffff);
        request=0;
        wait(received==sent);
        for (iteration=0; iteration<112; iteration=iteration+1) begin
            @(negedge clk);
            for (int j=0; j<4; j=j+1) begin
                bit trits;
                int index;
                trits=1'($urandom());
                index=int'($urandom_range(47));
                send(trits,trits ? (index & ~3) : index,{$urandom(),$urandom()});
            end
            request=0;
            wait(received==sent);
        end
        // The diagnostic DOT stays Q4 even when the previous image was mixed.
        @(negedge clk);
        test_activations=64'h0101010101010101;
        weights=32'h99999999;
        ternary=1;
        test=1;
        @(negedge clk);
        test=0;
        wait(test_ready);
        @(negedge clk);
        if (test_sum != 15'd8) $fatal(1,"Q4 diagnostic result %h",test_sum);
        $display("PASS %0d mixed requests, %0d dot sums and Q4 diagnostic",sent,sent*LANES);
        $finish;
    end
    initial begin #1_000_000; $fatal(1,"Mixed dot timeout"); end
endmodule
