"""Feed each rotary table row to every head of the same lane from scratch RAM."""
from pathlib import Path
import argparse
from build_host import HERE, one
import flow


def rotate(s):
    s=one(s,'''        ROPE_READ=49, ROPE_SAVE=50, ROPE_COS=51, ROPE_SIN=52, ROPE_LC=53,
        ROPE_RS=54, ROPE_LEFT=55, ROPE_RC=56, ROPE_LS=57, ROPE_RIGHT=58, ROPE_STORE=59, ROPE_NEXT=60,''',
          '        ROPE_READ=49, ROPE_SAVE=50, ROPE_COS=51,')
    s=one(s,'reg [31:0] accumulator, factor, max_value, left_value, right_value, cosine, sine;', 'reg [31:0] factor, max_value;')
    s=one(s,'accumulator <= 0; cursor <= address;', 'cursor <= address;')
    s=one(s,'    wire [20:0] rotary_cos = address + {5\'b0,position,i[3:0],1\'b0};\n','')
    s=one(s,'''                state[NORM_INVERSE],
                    state[ROPE_RS], state[ROPE_RIGHT]: b <= fp_value;''',
          '                state[NORM_INVERSE]: b <= fp_value;')
    s=one(s,'''                state[ROPE_SIN], state[ROPE_RC]: b <= cosine;
                state[ROPE_LC], state[ROPE_LS]: b <= sine;
''','')
    s=one(s,'    wire norm_square =', (HERE/'rotation.svh').read_text()+'    wire norm_square =')
    s=one(s,'assign norm_write = norm_flow[21];','assign norm_write = norm_flow[21] || rot[22] || rot[24];')
    s=one(s,'wire norm_multiply = silu_product ||', 'wire norm_multiply = rot_mul || silu_product ||')
    s=one(s,'norm_second_product ? norm_weight : factor;', '(norm_second_product || rot_mul) ? norm_weight : factor;')
    s=one(s,'norm_partial = norm_first ?', 'norm_partial = rot_sum ? rot_operand : norm_first ?')
    s=one(s,'if (norm_flow[10]) norm_weight <= norm_weights[norm_read_index];',
          '''if (norm_flow[10] || state[ROPE_COS])
            norm_weight <= norm_weights[state[ROPE_COS] ? {2'b0,rot_index} : norm_read_index];''')
    s=one(s,'.add_start(norm_sum || silu_sum || tile_add || scale_add), .add_subtract(tile_subtract),',
          '.add_start(rot_sum || norm_sum || silu_sum || tile_add || scale_add), .add_subtract(rot[12] || tile_subtract),')
    s=one(s,'norm_sum ? norm_partial : matrix_scaling', '(norm_sum || rot_sum) ? norm_partial : matrix_scaling')
    s=one(s,'norm_sum ? mul_value : matrix_scaling', '(norm_sum || rot_sum) ? mul_value : matrix_scaling')
    s=one(s,'if (norm_store) ram_address <= norm_destination;', '''if (rot_read) ram_address <= {source[11:7],rot_input[5:4],rot_right,rot_input[3:0]};
            if (rot_store) begin
                ram_address <= {destination[11:7],rot_output[5:4],rot[23],rot_output[3:0]};
                write_value <= add_value;
            end
            if (norm_store) ram_address <= norm_destination;''')
    a=s.index('                state[ROPE_READ]: read_pair')
    b=s.index('                state[KV_ADDRESS]:',a)
    return s[:a]+'''                // Reuse the 32-word READ and the norm buffer. The exporter
                // emits in-place rotary groups of 32, aligned to 128 words.
                state[ROPE_READ]: if (!norm_shape || width != 32) finish(4);
                    else begin
                        external_address <= address + {5'b0,position,5'b0};
                        norm_fill_index <= 0;
                        norm_fetch <= 1;
                        state <= state_bit(ROPE_SAVE);
                    end
                state[ROPE_SAVE]: if (!norm_fetch) state <= state_bit(ROPE_COS);
                state[ROPE_COS]: if (rot_last) state <= state_bit(ADVANCE_POSITION);

'''+s[b:]


def generate(root,name):
    if not name.startswith('kv-flow-'):
        raise ValueError(name)
    d=flow.generate(root,name)
    path=d/'model.v'
    path.write_text(rotate(path.read_text()))
    return d


if __name__ == '__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    parser.add_argument('name')
    args=parser.parse_args()
    generate(args.build.resolve(),args.name)
