`timescale 1ns/1ps
module model_check #(parameter LANES = 2, parameter COMPACT = 0);
    reg clk=0, dsp=0, dram_clk=0, resetn=0, start=0, output_logits=0;
    always #10 clk=~clk;
    always #5 dsp=~dsp;
    always #20 dram_clk=~dram_clk;
    reg [LANES*16-1:0] tokens;
    reg [2:0] count;
    reg [4:0] allowed=0;
    wire done, mem_request, mem_write, dot, dot_ternary, weights_write, dot_ready;
    wire [7:0] status;
    wire [31:0] outcome, cycles, mem_in, mem_out, weight_word, first_weights;
    wire [LANES*32-1:0] checksums;
    wire [20:0] mem_addr;
    wire [4:0] read_extra;
    wire [63:0] activations;
    wire [$clog2(LANES*64)-1:0] activation_address;
    wire [5:0] dot_address;
    wire [LANES*15-1:0] dot_results;
    wire dram_request, dram_write;
    wire [20:0] dram_address;
    wire [31:0] dram_input;
    wire mem_complete;
    integer dram_ticks=0;
    reg [2:0] beat=0;
    reg [31:0] mem [0:2097151];
    reg [47:0] fixture [0:523];
    reg [15:0] predicted [0:11];
    reg [31:0] masks [0:143], expected [0:10*524*128-1];
    reg [4:0] sizes [0:11];
    wire [127:0] profile;
    longint unsigned total, matrix, attention, softmax, stalls;
    integer trit_groups=0;
    integer compact_words=0, overlapped_words=0;
    always @(posedge clk) if (COMPACT && model.compact_fetch && mem_complete) begin
        compact_words<=compact_words+1;
        if (model.matrix_scaling) overlapped_words<=overlapped_words+1;
    end
    always @(posedge clk) if(dot && dot_ternary) trit_groups<=trit_groups+1;
    wire dram_complete = dram_request && dram_ticks%3 != 0;
    wire [20:0] word_address = dram_write ? dram_address : dram_address+{18'b0,beat};
    always @(posedge dram_clk) begin
        dram_ticks<=dram_ticks+1;
        if (!dram_request || dram_write) beat<=0;
        else if (dram_complete) beat<=beat+1'b1;
        if (dram_complete && dram_write) mem[word_address]<=dram_input;
    end
    tang_sdram_cdc memory (
        .clk(clk), .resetn(resetn), .sdram_clk(dram_clk), .sdram_resetn(resetn),
        .request(mem_request), .write(mem_write), .address(mem_addr), .read_extra(read_extra),
        .data_in(mem_in), .complete(mem_complete), .data_out(mem_out),
        .sdram_request(dram_request), .sdram_write(dram_write), .sdram_next_read(),
        .sdram_address(dram_address), .sdram_data_in(dram_input),
        .sdram_complete(dram_complete), .sdram_data_out(mem[word_address])
    );
    tang_model #(.PREFILL_LANES(LANES), .TRIT_ACTIVATIONS(1), .PACKED_TRIT_FFN(1),
                 .COMPACT_TRIT_FFN(COMPACT)) model (
        .clk(clk), .resetn(resetn), .start(start), .rewind(1'b0), .tokens(tokens), .token_count(count),
        .output_logits(output_logits), .verify_pair(1'b0), .allowed_count(allowed), .allowed_second(5'b0),
        .seek_position(11'b0), .busy(), .done(done), .status(status), .outcome(outcome), .checksum(),
        .position_checksums(checksums), .first_prediction(), .cycles(cycles), .profile(profile),
        .memory_request(mem_request), .memory_write(mem_write), .memory_burst(), .memory_read_extra(read_extra),
        .memory_address(mem_addr), .memory_data(mem_in), .memory_complete(mem_complete), .memory_result(mem_out),
        .dot_valid(dot), .dot_weights(weight_word), .dot_activations(), .dot_activation_index(dot_address),
        .activation_write(weights_write), .activation_write_index(activation_address), .activation_write_data(activations),
        .dot_ready(dot_ready), .dot_results(dot_results), .dot_ternary(dot_ternary), .dot_first_weights(first_weights)
    );
    tang_dot_cdc #(.LANES(LANES), .TERNARY_FFN(1), .TRIT_DOT(2)) dot_unit (
        .clk(clk), .resetn(resetn), .fast_clk(dsp), .fast_resetn(resetn),
        .write_activation(weights_write), .write_address(activation_address), .write_data(activations),
        .request(dot), .test(1'b0), .weights(weight_word), .first_weights(first_weights), .read_address(dot_address), .test_activations(64'b0),
        .ready(dot_ready), .test_ready(), .sums(dot_results), .test_sum(), .ternary(dot_ternary),
        .single_position(count == 1)
    );

    task automatic batch(input integer at, n, generation);
        count = 3'(n);
        tokens = 0;
        output_logits = generation >= 0;
        if (output_logits) begin
            allowed = sizes[generation];
            for (int j=0; j<12; j++) mem['h1ffff0+j] = masks[generation*12+j];
        end else allowed=0;
        for (int j=0; j<n; j++) tokens[16*j+:16] = fixture[at+j][47:32];
        start=1; @(negedge clk); start=0;
        while (!done) @(negedge clk);
        if (status != 0 || outcome[31:16] != 16'(at+n)) $fatal(1,"position %0d, status %0d",at,status);
        for (int j=0; j<n; j++)
            if (checksums[32*j+:32] !== fixture[at+j][31:0]) $fatal(1,"hash at %0d",at+j);
        if (output_logits && outcome[15:0] !== predicted[generation]) $fatal(1,"decode token %0d",generation);
        total+=cycles; matrix+=profile[31:0]; attention+=profile[63:32];
        softmax+=profile[95:64]; stalls+=profile[127:96];
        @(negedge clk);
    endtask
    task automatic report(input integer positions);
        $display("positions=%0d cycles=%0d matrix=%0d attention=%0d softmax=%0d memory_wait=%0d trit_groups=%0d",
                 positions,total,matrix,attention,softmax,stalls,trit_groups);
        $fflush();
    endtask
    task automatic check_kv(input integer n);
        for (int layer=0; layer<10; layer++)
            for (int j=0; j<n*128; j++)
                if (mem['h88000+131072*layer+j] !== expected[layer*524*128+j])
                    $fatal(1,"KV layer %0d word %0d",layer,j);
    endtask
    initial begin
        $readmemh("model.words",mem);
        $readmemh("fixture.hex",fixture); $readmemh("out.hex",predicted);
        $readmemh("masks.hex",masks); $readmemh("sizes.hex",sizes);
        $readmemh("kv.hex",expected);
        repeat(10) @(negedge clk); resetn=1;
        for(int p=0; p<512; p+=LANES) begin
            batch(p,LANES,-1);
            if ((p+LANES)%32 == 0 || p==0) report(p+LANES);
        end
        check_kv(512);
        if (trit_groups == 0) $fatal(1,"packed FFN was bypassed");
        if (COMPACT && (compact_words != 2*trit_groups || overlapped_words == 0))
            $fatal(1,"prefill traffic/overlap: %0d words %0d groups %0d overlapped",compact_words,trit_groups,overlapped_words);
        total=0; matrix=0; attention=0; softmax=0; stalls=0;
        for (int j=0; j<12; j++) batch(512+j,1,j);
        report(12); check_kv(524);
        if (COMPACT) begin
            if (compact_words != 2*trit_groups) $fatal(1,"decode compact word count");
            $display("compact_words=%0d groups=%0d words_during_scale=%0d",compact_words,trit_groups,overlapped_words);
        end
        $display("PASS prefix, decode and KV"); $finish;
    end
endmodule
