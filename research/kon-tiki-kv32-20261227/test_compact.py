"""Prove header validation and quantization equivalence on the generated RTL."""
import re
import subprocess
from tempfile import TemporaryDirectory
from pathlib import Path

from shape import generate_into, ROOT
from generate import generate_into as original


def rhs(text, name):
    return re.search(r'\b'+name+r' <= (.*?);', text, re.S)[1]


def quant(text, name):
    # Compose the two registered stages for a single value at QUANT_PREPARE.
    widths = {var: int(re.search(r'reg \[(\d+):0\] '+var+';',text)[1])
              for var in ['quant_mantissa','quant_shift','quant_aligned']}
    return f"""module {name}(input [31:0] fp_value, output [7:0] result);
        wire [{widths['quant_mantissa']}:0] quant_mantissa = {rhs(text,'quant_mantissa')};
        wire [{widths['quant_shift']}:0] quant_shift = {rhs(text,'quant_shift')};
        wire [{widths['quant_aligned']}:0] quant_aligned = {rhs(text,'quant_aligned')};
        wire quant_zero = {rhs(text,'quant_zero')};
        wire quant_saturated = {rhs(text,'quant_saturated')};
        wire quant_negative = fp_value[31], trit_matrix = 0, trit_nonzero = 0;
        {text[text.index('wire [7:0] quant_magnitude'):text.index(';',text.index('wire [7:0] quant_value'))+1]}
        assign result = quant_value;
    endmodule
    """


def miter(old, new):
    # Unroll exactly six header stores. Compare all fields consumed by a valid image.
    fields = new.split('state[HEADER_WORD]: begin')[1].split('endcase')[0]
    decl = new[new.index('reg [7:0] image_version'):new.index(';',new.index('reg valid_signature'))+1]
    header = old[old.index('localparam [31:0] Q4_IMAGE'):old.index(';',old.index('localparam [31:0] COMPACT_W3A3_IMAGE'))+1]
    return quant(old,'wide_q') + quant(new,'small_q') + f"""
    module compare(input [191:0] h, input [3:0] switches, input [31:0] value, output mismatch);
        {header}
        wire TERNARY_FFN, TRIT_ACTIVATIONS, PACKED_TRIT_FFN, COMPACT_TRIT_FFN;
        assign {{TERNARY_FFN, TRIT_ACTIVATIONS, PACKED_TRIT_FFN, COMPACT_TRIT_FFN}} = switches;
        {decl}
        wire [31:0] configuration [0:5];
        for (genvar n=0; n<6; n=n+1) assign configuration[n] = h[n*32+:32];
        always @* begin
            {header_loads(fields)}
        end
        wire a = {rhs(old,'layout_valid')};
        wire b = {rhs(new,'layout_valid')};
        wire kept = {{image_version,24'h474e54,16'b0,vocabulary,32'd1024,epsilon,
                      11'b0,program_start,24'b0,instruction_limit}} ==
                    {{configuration[0],configuration[1],configuration[2],configuration[3],
                      configuration[4],configuration[5]}};
        wire [7:0] wide, small_byte;
        wide_q u0(value,wide);
        small_q u1(value,small_byte);
        wire in_range = value[30:23] <= 134 || value[30:23] == 255;
        assign mismatch = (a != b) || (a && !kept) || (in_range && (wide != small_byte));
    endmodule
    """


def header_loads(fields):
    statements = fields.split('case (field)')[1]
    return '\n'.join('case (3\'d%d) '%i + statements.replace('ext_word',f'configuration[{i}]')+' endcase'
                     for i in range(6))


def test_compact():
    with TemporaryDirectory(dir=ROOT) as folder:
        tmp = Path(folder)
        original(tmp/'before', compact=False)
        generate_into(tmp/'after')
        rtl = miter(*[(tmp/sub/'model.v').read_text() for sub in ('before','after')])
        (tmp/'check.sv').write_text(rtl)
        script = 'read_verilog -sv check.sv; prep -top compare -flatten; memory_map; opt; sat -verify -prove mismatch 0'
        subprocess.run([ROOT/'deps/prev/oss-cad-suite/bin/yosys','-Q','-T','-p',script],
                       check=True,cwd=tmp)


if __name__ == '__main__':
    test_compact()
