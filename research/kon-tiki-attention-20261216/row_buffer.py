"""Generate the shared Q4 row reader after pipelined SiLU and rotary."""
import argparse
from pathlib import Path
from build_host import HERE, one
import rotate


def counters(tb):
    tb=one(tb, '    task automatic check_kv(input integer n);', '''    integer gates=0, rotations=0, tables=0, requests=0, words=0, concurrent=0;
    always @(posedge clk) if (resetn) begin
        if (model.silu_store) gates<=gates+1;
        if (model.rot[23]) rotations<=rotations+1;
        if (model.state[model.ROPE_READ]) tables<=tables+1;
        if (model.row_start) requests<=requests+1;
        if (model.row_push) begin
            words<=words+1;
            if (model.matrix_scaling) concurrent<=concurrent+1;
        end
    end
    task automatic check_kv(input integer n);''')
    return one(tb, '        if (inflight!=0) $fatal(1,"incomplete tile");', '''        if (inflight!=0) $fatal(1,"incomplete tile");
        if (requests*20!=words) $fatal(1,"incomplete Q4 row");
        $display("flow gates=%0d rotations=%0d tables=%0d requests=%0d words=%0d concurrent=%0d",
                 gates,rotations,tables,requests,words,concurrent);''')


def buffer(s):
    s=one(s,'    wire read_matrix_memory = (COMPACT_TRIT_FFN && compact_matrix) ? compact_fetch : matrix_reading;',
          (HERE/'q4_row.svh').read_text()+'''    wire read_matrix_memory = (COMPACT_TRIT_FFN && compact_matrix) ? compact_fetch :
                              buffer_q4 ? row_fetch : matrix_reading;''')
    s=one(s,"compact_fetch ? 5'd3 : matrix_reading ?", "compact_fetch ? 5'd3 : row_fetch ? 5'd19 : matrix_reading ?")
    s=one(s,'wire matrix_read_word = matrix_reading && !(COMPACT_TRIT_FFN && compact_matrix) && memory_complete;',
          '''wire matrix_read_word = buffer_q4 ? row_valid :
                            matrix_reading && !(COMPACT_TRIT_FFN && compact_matrix) && memory_complete;''')
    s=one(s,'fetched_weight_scale <= memory_result;', 'fetched_weight_scale <= matrix_word;')
    return one(s,'dot_weights <= memory_result;', 'dot_weights <= matrix_word;')


def generate(root,name):
    d=rotate.generate(root,name)
    path=d/'model.v'
    path.write_text(buffer(path.read_text()))
    return d


if __name__ == '__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    parser.add_argument('name')
    args=parser.parse_args()
    generate(args.build.resolve(),args.name)
