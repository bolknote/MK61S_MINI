"""Bounded SAT miter for the two descriptor decoders, independent of weights."""
from pathlib import Path
import argparse
import subprocess


def build(root):
    baseline=(root/'banks/model.v').read_text()
    stage=(root/'staged/model.v').read_text()
    flags=(root/'flags/model.v').read_text()
    def norm(text):
        begin=text.index('    wire [12:0] norm_gap')
        return text[begin:text.index('`ifdef TANG_SIM',begin)]
    assert norm(stage)==norm(flags)
    original=baseline[baseline.index('    wire norm_shape ='):baseline.index('    always @(posedge clk) begin\n        if (norm_fetch')]
    original=original.replace('wire norm_shape','wire norm_old')
    reuse=flags[flags.index('    reg cached_q4,'):flags.index('`ifdef TANG_SIM',flags.index('    reg cached_q4,'))]
    reuse_old=baseline[baseline.index('    reg reusable_q4,'):baseline.index('    wire begin_matrix_scale =')]
    reuse_old=reuse_old.replace('reuse_input','previous_reuse')
    # Each step of the SAT unroll is one positive edge. Consecutive fetches
    # are the minimum delay. Extra idle cycles keep the descriptor stable.
    code='''module fetch_miter(input clk, input [31:0] ext_word, output bad, output visited);
    localparam IDLE=0, INSTRUCTION_WORD=1, EXECUTE=2, ADVANCE_INSTRUCTION=3;
    localparam [31:0] COMPACT_W3A3_IMAGE=32'h36474e54;
    localparam [7:0] W3A3_MATRIX=12;
    reg [4:0] cycle;
    always @(posedge clk) cycle <= cycle+1;
    wire resetn = cycle != 0;
    wire [2:0] field = cycle < 8 ? cycle-2 : cycle-8;
    wire [3:0] state = cycle < 2 ? 1 :
        (cycle == 6 || cycle == 12) ? 4 :
        (cycle == 7 || cycle == 13) ? 8 : 2;
    reg [31:0] configuration [0:0];
    reg [31:0] descriptor [0:3];
    reg [15:0] final_row;
    always @(posedge clk) begin
        if (cycle==1) configuration[0] <= ext_word;
        if (state[INSTRUCTION_WORD]) begin
            descriptor[field[1:0]] <= ext_word;
            if (field == 3) final_row <= ext_word[31:16]-1;
        end
    end
    wire [7:0] opcode = descriptor[0][7:0];
    wire [11:0] source = descriptor[1][11:0];
    wire [11:0] destination = descriptor[1][27:16];
    wire [20:0] address = descriptor[2][20:0];
    wire [11:0] width = descriptor[3][11:0];
''' + original + norm(stage) + reuse_old + reuse + '''
    assign bad = state[EXECUTE] && ((norm_shape != norm_old) || (reuse_input != previous_reuse));
    assign visited = cycle == 12 && reuse_input && norm_shape;
endmodule
'''
    directory=root/'check-fetch'
    directory.mkdir(exist_ok=True)
    (directory/'miter.v').write_text(code)
    exe=root/'deps/prev/oss-cad-suite/bin/yosys'
    # A cover witness guards against a decoder that is never exercised.
    commands=['read_verilog -sv miter.v','prep -top fetch_miter','memory_map','opt',
              'sat -seq 13 -set-init-zero -set-at 13 visited 1 -show ext_word',
              'sat -seq 13 -set-init-zero -prove bad 0 -verify']
    with (directory/'sat.log').open('w') as stream:
        subprocess.run([exe,'-p','; '.join(commands)],cwd=directory,check=True,
                       stdout=stream,stderr=subprocess.STDOUT)
    log=(directory/'sat.log').read_text()
    assert 'SAT solving finished - model found' in log
    assert 'SAT proof finished - no model found: SUCCESS' in log
    print('PASS two descriptors, 13 cycles and positive reuse witness')


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    build(parser.parse_args().build.resolve())
