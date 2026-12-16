"""Move the RMS validity check into the existing four-word instruction fetch."""
from pathlib import Path
import argparse
import shutil
from build_host import one


def prepare(src,dst,flags=False):
    dst.mkdir(exist_ok=True)
    for glob in ('*.v','build.py','tang.cst','schedule.hex','exp2.hex','pack_outregs.py'):
        for path in src.glob(glob):
            shutil.copyfile(path,dst/path.name)
    p = dst/'model.v'
    s = one(p.read_text(),'''    wire norm_shape = (width == 32 || width == 128) && address[2:0] == 0 &&
                      (destination <= source || destination-source >= width);''','''    // Source and destination are known after word 1. Negative offsets
    // and in-place operations are allowed. A positive offset must be
    // at least one full vector wide. Keep the borrow in bit 12.
    wire [12:0] norm_gap = {1'b0,destination} - {1'b0,source};
    reg norm_safe32, norm_safe128, norm_shape;
    always @(posedge clk) begin
        norm_safe32 <= norm_gap == 0 || |norm_gap[12:5];
        norm_safe128 <= norm_gap == 0 || |norm_gap[12:7];
        if (state[INSTRUCTION_WORD] && field == 3)
            norm_shape <= address[2:0] == 0 &&
                ((ext_word[11:0] == 32 && norm_safe32) ||
                 (ext_word[11:0] == 128 && norm_safe128));
    end
`ifdef TANG_SIM
    wire norm_original = (width == 32 || width == 128) && address[2:0] == 0 &&
                         (destination <= source || destination-source >= width);
    always @(posedge clk) if (resetn && state[EXECUTE] && opcode == 2 &&
                              norm_shape !== norm_original)
        $fatal(1,"early RMS check mismatch");
`endif''')
    if flags:
        # Capture producer and consumer together when the fourth word arrives.
        # Nonblocking assignments keep the old producer visible on that edge.
        begin=s.index('    reg reusable_q4, reusable_trit, reuse_input;')
        end=s.index('    wire begin_matrix_scale =',begin)
        old=s[begin:end]
        check=old.replace('reusable_', 'old_reusable_').replace('reuse_input','old_reuse_input')
        s=one(s,old,'''    reg cached_q4, cached_trit, reuse_input;
    reg header_compact, in_q4, in_trit;
    reg target_q, target_k, target_gate;
    wire standard_source = source == 128 && !descriptor[0][8] && header_compact;
    always @(posedge clk) begin
        header_compact <= configuration[0] == COMPACT_W3A3_IMAGE;
        in_q4 <= standard_source && opcode == 3;
        in_trit <= standard_source && opcode == W3A3_MATRIX;
        target_q <= destination == 256;
        target_k <= destination == 384;
        target_gate <= destination == 768;
        if (!resetn || state[IDLE]) begin
            cached_q4 <= 0;
            cached_trit <= 0;
            reuse_input <= 0;
        end else if (state[INSTRUCTION_WORD] && field == 3) begin
            reuse_input <= ext_word[11:0] == 128 &&
                ((in_q4 && cached_q4) || (in_trit && cached_trit));
            cached_q4 <= ext_word[11:0] == 128 && in_q4 &&
                ((target_q && ext_word[31:16] == 128) || (target_k && ext_word[31:16] == 64));
            cached_trit <= ext_word[11:0] == 128 && in_trit && target_gate &&
                           ext_word[31:16] == 384;
        end
    end
`ifdef TANG_SIM
''' + check + '''    always @(posedge clk) if (resetn && state[EXECUTE] && reuse_input !== old_reuse_input)
        $fatal(1,"early reuse check mismatch");
`endif
''')
    p.write_text(s)


if __name__ == '__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    parser.add_argument('--flags',action='store_true')
    args=parser.parse_args()
    root=args.build.resolve()
    prepare(root/'banks',root/('flags' if args.flags else 'staged'),args.flags)
