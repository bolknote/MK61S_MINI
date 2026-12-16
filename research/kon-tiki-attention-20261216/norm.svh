    // Load the layer's RMS weights through the existing 32-word CDC path.
    // A single lane populates this cache. Groups and remaining lanes in the
    // same instruction reuse it. Output-only RMS starts at the last lane.
    (* ram_style="block" *) reg [31:0] norm_weights [0:127];
    reg [31:0] norm_weight;
    reg [6:0] norm_fill_index, norm_read_index, norm_out_index;
    reg norm_fetch, norm_summing, norm_first;
    reg [2:0] norm_delay;
    reg [21:0] norm_flow;
    wire norm_square = state[NORM_SQUARE];
    wire norm_sum = norm_summing && mul_complete;
    wire norm_last_sum = state[NORM_NEXT] && !norm_summing && add_complete;

    // One scratch read every two clocks. After the three-cycle RAM read,
    // the two rounded multiplications use alternate cycles on one pipeline.
    // Their nine-cycle latency also keeps all RAM writes off the read phase.
    wire norm_input = state[NORM_VALUE];
    wire norm_first_product = norm_flow[2];
    wire norm_second_product = norm_flow[11];
    wire norm_store = norm_flow[20];
    wire norm_write = norm_flow[21];
    wire norm_multiply = norm_square || norm_first_product || norm_second_product;
    wire [31:0] norm_a = norm_second_product ? mul_value : vector_word;
    wire [31:0] norm_b = norm_square ? vector_word : norm_second_product ? norm_weight : factor;
    wire [31:0] norm_partial = norm_first ? 32'b0 : add_value;
    wire [11:0] norm_destination = destination + group_offset + {5'b0,norm_out_index};

    // Address and ordering assumptions apply only to the fixed TNG6 graph.
    // Reject unsupported descriptors before any speculative memory access.
    wire norm_shape = (width == 32 || width == 128) && address[2:0] == 0 &&
                      (destination <= source || destination-source >= width);
    always @(posedge clk) begin
        if (norm_fetch && memory_complete)
            norm_weights[norm_fill_index] <= memory_result;
        if (norm_flow[10]) norm_weight <= norm_weights[norm_read_index];
        if (!resetn) begin
            norm_flow <= 0;
            norm_summing <= 0;
        end else begin
            norm_flow <= {norm_flow[20:0],norm_input};
            if (state[NORM_READ] && i == 0) begin
                norm_summing <= 1;
                norm_first <= 1;
            end else if (norm_sum) begin
                norm_first <= 0;
                if (state[NORM_NEXT]) norm_summing <= 0;
            end
            if (norm_square) norm_delay <= 4;
            else if (state[NORM_ACCUMULATE]) norm_delay <= norm_delay - 1'b1;
            if (state[NORM_WEIGHT]) begin
                norm_read_index <= 0;
                norm_out_index <= 0;
            end else begin
                if (norm_flow[10]) norm_read_index <= norm_read_index + 1'b1;
                if (norm_store) norm_out_index <= norm_out_index + 1'b1;
            end
        end
    end
`ifdef TANG_SIM
    always @(posedge clk) if (resetn) begin
        if (norm_sum && !norm_first && !add_complete) $fatal(1,"RMS feedback missed");
        if (norm_multiply && (scale_mul || tile_mul)) $fatal(1,"RMS multiplier busy");
        if (norm_sum && (tile_add || scale_add)) $fatal(1,"RMS adder busy");
        if (norm_first_product && norm_second_product) $fatal(1,"RMS phase");
        if ((norm_second_product || norm_store) && !mul_complete) $fatal(1,"RMS return");
        if (norm_store && norm_input) $fatal(1,"RMS scratch port conflict");
        if (norm_write && norm_flow[0]) $fatal(1,"RMS memory conflict");
        if (norm_input && norm_fetch) $fatal(1,"RMS incomplete coefficients");
    end
`endif
