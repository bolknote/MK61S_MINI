"""Generate the aligned KV write combiner for the four-lane TNG6 design."""
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0,str(HERE.parent/'kon-tiki-quant-prefill-20261227'))
from generate import generate_into as base, ROOT, one

VARIANT = 'kv-flow-block-write32'


def generate_into(dst):
    base(dst, compact=False)
    p = dst/'model.v'
    t = one(p.read_text(), "    assign memory_read_extra = {tile_request ? tile_extra_rows : 3'b0,",
            """    // Opcode 5 is the only external store. Tag only aligned full
    // K/V rows. The host and all other shapes keep scalar semantics.
    reg combine_kv;
    always @(posedge clk) if (state[KV_ADDRESS])
        combine_kv <= width == 128 && address[4:0] == 0;
    assign memory_read_extra = {tile_request ? tile_extra_rows : {2'b0, state[WRITE_EXT] && combine_kv},""")
    p.write_text(t)

    p = dst/'sdram_cdc.v'
    t = one(p.read_text(), "    reg [31:0] command_data;", """    // The core fills a complete 32-word column group before publishing
    // the epoch. The RAM belongs to the memory clock until the final ACK.
    // read_extra[5] is only a write-combine hint when write is asserted.
    wire combine = read_extra[5];
    wire accept_write = resetn && state == IDLE && request && write && !complete;
    (* ram_style="block" *) reg [31:0] payload [0:31];
    wire [4:0] slot = combine ? address[4:0] : 0;
    always @(posedge clk) if (accept_write) payload[slot] <= data_in;
    reg [4:0] beat;
    wire more_writes = following_lines[0] && !(&beat);
    wire advance = sdram_request && sdram_write && sdram_complete && more_writes;
    wire [4:0] read_slot = !sdram_request ? 0 : advance ? beat + 1'b1 : beat;
    always @(posedge sdram_clk) begin
        beat <= read_slot;
        sdram_data_in <= payload[read_slot];
    end
`ifdef TANG_SIM
    reg [4:0] accepted;
    reg [15:0] block_base;
    always @(posedge clk) begin
        if (!resetn) accepted <= 0;
        else if (accept_write) begin
            if (slot != accepted || (accepted != 0 && (!combine || address[20:5] != block_base)))
                $fatal(1,"KV write sequence broken");
            block_base <= address[20:5];
            accepted <= combine ? accepted + 1'b1 : 0;
        end else if (request && !write && accepted != 0)
            $fatal(1,"read before end of KV block");
    end
`endif""")
    t = one(t, 'sdram_request && !sdram_write && following_lines != 0;',
            'sdram_request && (sdram_write ? more_writes : following_lines != 0);')
    t = one(t, '.push(sdram_request && sdram_complete),',
            '.push(sdram_request && sdram_complete && !advance),')
    t = one(t, '                sdram_data_in <= command_data;\n', '')
    t = one(t, '                if (sdram_write || sdram_offset == 7) begin',
            '                if ((sdram_write && !more_writes) || (!sdram_write && sdram_offset == 7)) begin')
    t = one(t, """                    command_address <= address;
                    command_data <= data_in;
                    write_command <= 1;
                    command_epoch <= !command_epoch;
                    state <= WRITE;""",
            """                    if (combine && !(&address[4:0])) complete <= 1;
                    else begin
                        command_address <= {address[20:5],combine ? 5'b0 : address[4:0]};
                        command_following_lines <= {4'b0,combine};
                        write_command <= 1;
                        command_epoch <= !command_epoch;
                        state <= WRITE;
                    end""")
    p.write_text(t)

    p = dst/'sdram.v'
    t = one(p.read_text(), "                        command <= writing ? WRITE : READ;",
            """                        command <= writing ? WRITE : READ;
                        // Mode 0x223 selects single-location writes. Issue
                        // one WRITE per column, with write recovery after
                        // the last beat and no crossing of a physical row.
                        if (SEPARATE_CLOCK && KEEP_ROW_OPEN && writing) begin
                            drive_data <= data_in;
                            if (next_read) begin
                                complete <= 1;
                                cycles <= COLUMN_DELAY;
                                column[4:0] <= column[4:0] + 1'b1;
                            end
                        end""")
    p.write_text(t)


if __name__ == '__main__':
    generate_into(ROOT/VARIANT)
