"""Register the rotary address before the common SDRAM address multiplexer."""
import argparse
from pathlib import Path
from build_host import one
import row_buffer


def generate(root,name):
    d=row_buffer.generate(root,name)
    path=d/'model.v'
    s=one(path.read_text(),'    reg norm_aligned, norm_shape;', '''    // EXECUTE latches position from lane_position. Compute the base
    // from that same value, one clock before ROPE_READ. Validate the
    // rotary descriptor on the last fetch, off the address enable path.
    reg [20:0] rot_address;
    reg rot_shape;
    reg norm_aligned, norm_shape;
    always @(posedge clk) begin
        rot_address <= address + {5'b0,lane_position,5'b0};
        if (state[INSTRUCTION_WORD] && field == 3)
            rot_shape <= address[2:0] == 0 && norm_aligned && ext_word[11:0] == 32 &&
                         ext_word[31:16] >= 1 && ext_word[31:16] <= 4;
    end
`ifdef TANG_SIM
    always @(posedge clk) if (resetn && state[ROPE_READ]) begin
        if (rot_address !== address + {5'b0,position,5'b0}) $fatal(1,"early rotary address");
        if (rot_shape !== (norm_shape && width == 32)) $fatal(1,"early rotary shape");
    end
`endif''')
    s=one(s,'''                state[ROPE_READ]: if (!norm_shape || width != 32) finish(4);
                    else begin
                        external_address <= address + {5'b0,position,5'b0};
                        norm_fill_index <= 0;
                        norm_fetch <= 1;
                        state <= state_bit(ROPE_SAVE);
                    end''','''                state[ROPE_READ]: begin
                    external_address <= rot_address;
                    norm_fill_index <= 0;
                    if (!rot_shape) finish(4);
                    else begin
                        norm_fetch <= 1;
                        state <= state_bit(ROPE_SAVE);
                    end
                end''')
    path.write_text(s)
    return d


if __name__ == '__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    parser.add_argument('name')
    args=parser.parse_args()
    generate(args.build.resolve(),args.name)
