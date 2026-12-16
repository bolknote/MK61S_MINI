    // All four 32-element groups of a 128-wide Q4 row fit in a single
    // request (20 words, including four group scales). Stream the row into
    // a local buffer while the DSP and scaler finish the previous groups.
    // The last group must drain before the sequencer issues another row.
    reg buffer_q4, row_fetch, row_valid;
    reg [4:0] row_received, row_consumed;
    reg [2:0] row_credit;
    (* ram_style="block" *) reg [31:0] row_buffer [0:31];
    reg [31:0] buffered_word;
    wire row_start = state[MATRIX_WORD] && buffer_q4;
    wire row_push = row_fetch && memory_complete;
    wire row_pop = row_credit != 0 && row_received != row_consumed;

    always @(posedge clk) begin
        if (row_push) row_buffer[row_received] <= memory_result;
        if (row_pop) buffered_word <= row_buffer[row_consumed];
        row_valid <= resetn && row_pop;
        if (!resetn) begin
            buffer_q4 <= 0;
            row_credit <= 0;
            row_fetch <= 0;
        end else begin
            if (state[INSTRUCTION_WORD] && field == 3)
                buffer_q4 <= (opcode == 3 || opcode == 9) && ext_word[11:0] == 128;
            if (row_start) begin
                row_fetch <= 1;
                row_received <= 0;
                row_consumed <= 0;
            end else begin
                if (row_push) begin
                    row_received <= row_received + 1'b1;
                    if (row_received == 19) row_fetch <= 0;
                end
                if (row_pop) row_consumed <= row_consumed + 1'b1;
            end
            if (begin_matrix_group && buffer_q4) row_credit <= 5;
            else if (row_pop) row_credit <= row_credit - 1'b1;
        end
    end
`ifdef TANG_SIM
    always @(posedge clk) if (resetn) begin
        if (row_valid && (!matrix_reading || !buffer_q4)) $fatal(1,"Q4 row overrun");
        if (row_push && row_received >= 20) $fatal(1,"Q4 row too long");
        if (row_start && (row_fetch || row_credit != 0 || row_valid)) $fatal(1,"Q4 row still active");
        if (row_pop && row_consumed >= row_received) $fatal(1,"Q4 row underflow");
        if (buffer_q4 && state[MATRIX_ADVANCE] &&
            (row_fetch || row_received != 20 || row_consumed != 20)) $fatal(1,"Q4 incomplete row");
    end
`endif
    wire [31:0] matrix_word = buffer_q4 ? buffered_word : memory_result;
