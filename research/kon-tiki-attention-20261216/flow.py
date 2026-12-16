"""Generate the experimental SiLU schedule from the verified TNG6 KV variant."""
import argparse
from pathlib import Path
import shutil
from build_host import HERE, one


def model(s):
    first = s.index('    wire silu_done,')
    last = s.index('    tang_attention attention', first)
    s=s[:first]+'''    wire silu_done, silu_exp, silu_sum, silu_scalar, silu_product, silu_store;
    tang_silu silu (
        .clk(clk), .resetn(resetn), .start(state[SILU_START]), .active(silu_active),
        .source(source), .destination(destination), .last_index(final_element),
        .scratch_address(silu_address), .scratch_read(silu_read), .scratch_write(silu_write),
        .done(silu_done), .exp_start(silu_exp), .add_start(silu_sum),
        .scalar_start(silu_scalar), .mul_start(silu_product), .store(silu_store),
        .exp_complete(exp_complete), .add_complete(add_complete),
        .scalar_complete(fp_complete), .mul_complete(mul_complete)
    );

'''+s[last:]
    s=one(s,'state[SILU_RUN]: b <= silu_b;', 'state[SILU_RUN]: b <= add_value;')
    s=one(s,'if (silu_write) write_value <= fp_value;', '')
    s=one(s,'if (norm_store) begin\n                ram_address <= norm_destination;\n                write_value <= mul_value;\n            end',
          'if (norm_store) ram_address <= norm_destination;\n            if (norm_store || silu_store) write_value <= mul_value;')
    s=one(s,'''                fp_operation <= silu_operation;
                fp_a <= silu_a;
                fp_b <= silu_b;''','''                fp_operation <= FDIV;
                fp_a <= vector_word;
                fp_b <= add_value;''')
    s=one(s,'.add_start(norm_sum || tile_add || scale_add)', '.add_start(norm_sum || silu_sum || tile_add || scale_add)')
    s=one(s,'.add_a(norm_sum ?', '.add_a(silu_sum ? ONE : norm_sum ?')
    s=one(s,'.add_b(norm_sum ?', '.add_b(silu_sum ? exp_value : norm_sum ?')
    s=one(s,'wire norm_multiply = norm_square', 'wire norm_multiply = silu_product || norm_square')
    s=one(s,'wire [31:0] norm_b = norm_square ?', 'wire [31:0] norm_b = silu_active ? fp_value : norm_square ?')
    return one(s,'silu_active ? silu_exp_input : exp_input', "silu_active ? (vector_word ^ 32'h80000000) : exp_input")


def generate(root, name):
    src = root/'kv-ahead'
    d = root/name
    if not name.startswith('kv-flow') or d.parent != root:
        raise ValueError(name)
    d.mkdir(exist_ok=True)
    for pattern in ('*.v','build.py','tang.cst','exp2.hex','schedule.hex','pack_outregs.py'):
        for f in src.glob(pattern):
            shutil.copyfile(f,d/f.name)
    (d/'model.v').write_text(model((src/'model.v').read_text()))
    shutil.copyfile(HERE/'silu_flow.v',d/'silu.v')
    return d


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('build', type=Path)
    parser.add_argument('name')
    args = parser.parse_args()
    generate(args.build.resolve(), args.name)
