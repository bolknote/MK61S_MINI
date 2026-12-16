    // Pin-level protocol model for tang_sdram. The RTL drives the commands on
    // falling edges and samples data on rising edges. This tests that digital
    // contract, not electrical setup/hold or board-level propagation delays.
    wire dram_complete, dram_next;
    wire [31:0] dram_output;
    wire [10:0] sd_addr;
    wire [1:0] sd_bank;
    wire [2:0] sd_command;
    wire [3:0] sd_mask;
    wire sd_clk, sd_cke, sd_cs;
    tri [31:0] sd_dq;
    tang_sdram #(.CLOCK_HZ(54000000), .SEPARATE_CLOCK(1), .KEEP_ROW_OPEN(1)) ctrl (
        .clk(~dram_clk), .memory_clk(dram_clk), .resetn(resetn),
        .request(dram_request), .write(dram_write), .read_burst(!dram_write), .next_read(dram_next),
        .address(dram_address), .data_in(dram_input), .data_out(dram_output), .complete(dram_complete),
        .sd_clk(sd_clk), .sd_cke(sd_cke), .sd_cs_n(sd_cs),
        .sd_ras_n(sd_command[2]), .sd_cas_n(sd_command[1]), .sd_we_n(sd_command[0]),
        .sd_addr(sd_addr), .sd_bank(sd_bank), .sd_mask(sd_mask), .sd_dq(sd_dq)
    );
    reg [3:0] opened=0;
    reg [10:0] active_row [0:3];
    wire [20:0] column_addr = {sd_bank,active_row[sd_bank],sd_addr[7:0]};
    reg configured=0;
    integer activates=0, precharges=0, reads=0, writes=0, refreshes=0;
    integer idle_gap=0, max_gap=0, chained=0;
    reg pending_read=0;
    reg [20:0] pending_column, data_address;
    reg [3:0] beats_left=0;
    wire bus_return = beats_left != 0;
    assign sd_dq = bus_return ? mem[data_address] : 32'bz;

    always @(posedge sd_clk) if (resetn) begin
        if (!sd_cke || sd_cs || sd_mask != 0) $fatal(1,"SDRAM pins");
        pending_read <= 0;
        if (configured) begin
            idle_gap <= idle_gap + 1;
            if (idle_gap > max_gap) max_gap <= idle_gap;
        end
        if (bus_return) begin
            beats_left <= beats_left-1;
            data_address <= data_address+1;
        end
        if (pending_read) begin
            if (beats_left > 1) $fatal(1,"overlap of BL8 data");
            if (beats_left == 1) chained <= chained+1;
            data_address <= pending_column;
            beats_left <= 8;
        end
        case (sd_command)
            0: begin
                if (sd_addr != 11'h223 || refreshes < 2 || opened != 0)
                    $fatal(1,"bad mode or initialization");
                configured <= 1;
            end
            1: begin
                if (opened != 0 || bus_return || pending_read) $fatal(1,"refresh while busy");
                refreshes <= refreshes + 1;
                idle_gap <= 0;
            end
            2: begin
                if (!sd_addr[10] || bus_return || pending_read) $fatal(1,"precharge");
                precharges <= precharges + 1;
                opened <= 0;
            end
            3: begin
                if (!configured || opened[sd_bank]) $fatal(1,"activate open bank");
                opened[sd_bank] <= 1;
                active_row[sd_bank] <= sd_addr;
                activates <= activates + 1;
            end
            4: begin
                if (!opened[sd_bank] || sd_addr[10] || bus_return || pending_read)
                    $fatal(1,"write protocol");
                if (column_addr < 'h88000 || column_addr >= 'h1c8000)
                    $fatal(1,"write outside KV region");
                mem[column_addr] <= sd_dq;
                writes <= writes + 1;
            end
            5: begin
                if (!opened[sd_bank] || sd_addr[10] || sd_addr[2:0] != 0) $fatal(1,"read protocol");
                pending_read <= 1;
                pending_column <= column_addr;
                reads <= reads + 1;
            end
            7: begin end
            default: $fatal(1,"unexpected SDRAM command");
        endcase
    end
