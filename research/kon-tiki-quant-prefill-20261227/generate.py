"""Derive the prefill design from the measured attention11 engine."""
import argparse
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
BASE = HERE.parent/'kon-tiki-attention11-20261227'
sys.path.insert(0,str(BASE))
import engine
from engine import ROOT, one


def gates(dst):
    assert len({(2 + 6*i) % 23 for i in range(9)}) == 9
    assert len({x % 23 for x in (0,70,96,109)}) == 4
    p = dst/'silu.v'
    t = one(p.read_text(), 'every 27 clocks', 'every 23 clocks')
    t = one(t, 'up to 25 clocks', 'up to 22 clocks')
    t = one(t, '''// The product lands on the same cycle as another gate read. Capture it
// then, and request the write address one clock later. Modulo 27 the four
// addresses use slots 0, 16, 15, 1, so a single scratch port is sufficient.''',
            '''// Modulo 23, scratch uses slots 0, 1, 4 and 17. A divide issued
// at 74 finishes by 96. The next one starts at 97 and cannot replace
// the registered quotient before the product consumes it at 99.''')
    t = one(t, 'cooldown <= 26;', 'cooldown <= 22;')
    t = one(t, 'if (pending) $fatal(1,"SiLU busy divider");', 'if (pending && !scalar_complete) $fatal(1,"SiLU busy divider");')
    t = one(t, '''            end
            if (scalar_complete) pending <= 0;
            if (mul_start && pending && !scalar_complete) $fatal(1,"SiLU late division");''',
            '''            end else if (scalar_complete) pending <= 0;
            // Another division can already be in progress at mul_start.
            if (stages[31] && pending && !scalar_complete) $fatal(1,"SiLU late division");''')
    p.write_text(t)
    p = dst/'exp32.v'
    p.write_text(one(p.read_text(), "61'b1<<26 | 61'b1<<53", "61'b1<<22 | 61'b1<<45"))


def prefetch(dst):
    p = dst/'model.v'
    t = one(p.read_text(), '''                state[QUANT_DIVIDE]: calculate(FDIV, factor == 0 ? 32'b0 : vector_word,
                                        factor == 0 ? ONE : factor, QUANT_PREPARE);''',
            '''                state[QUANT_DIVIDE]: begin
                    calculate(FDIV, factor == 0 ? 32'b0 : vector_word,
                              factor == 0 ? ONE : factor, QUANT_PREPARE);
                    // The single-port scratch word remains stable throughout
                    // the division. Fetch only inside the current group.
                    if (!(&i[4:0])) ram_address <= ram_address + 1'b1;
                end''')
    t = one(t, 'if (!last_coordinate) begin i <= next_i; state <= state_bit(QUANT_READ);',
            'if (!last_coordinate) begin i <= next_i; state <= state_bit(QUANT_DIVIDE);')
    p.write_text(t)


def quant(dst):
    p = dst/'model.v'
    t = one(p.read_text(), 'FSQRT=4, I2F=5;', 'FSQRT=4, I2F=5, QDIV=7;')
    t = one(t, 'calculate(FDIV, factor == 0', 'calculate(QDIV, factor == 0')
    p.write_text(t)
    p = dst/'fp32.v'
    t = one(p.read_text(), 'INTEGER=5, EXP=6;', 'INTEGER=5, EXP=6, QDIV=7;')
    t = one(t, 'operation == DIV || operation == SQRT', 'operation == DIV || operation == QDIV || operation == SQRT')
    t = t.replace('op == DIV || op == SQRT', 'op == DIV || op == QDIV || op == SQRT')
    t = one(t, '.sqrt(op == SQRT),', '.sqrt(op == SQRT), .quant(op == QDIV),')
    p.write_text(t)
    p = dst/'fp_divsqrt.v'
    t = one(p.read_text(), 'output wire [40:0] raw', 'output wire [40:0] raw, input wire quant')
    t = one(t, '    reg root;', '''    reg root, quant_only;
    // QDIV feeds only the integer quantizer. At exponent <= 6 at
    // most seven fractional bits contribute to the integer and its
    // half bit. With ten digits, unless all three following bits
    // are ones, rounding to binary32 cannot carry into that prefix.
    // In the ambiguous case compute all digits, guard and sticky.''')
    t = one(t, '                root <= sqrt;', '''                root <= sqrt;
                quant_only <= quant;''')
    t = one(t, '''                if (remaining == 2) begin
                    stage <= RETURN;
                end
                digits <= {digits[22:0],take_digit,take_second};''',
            '''                if (quant_only && remaining == 14 && div_exponent <= 11'sd262 && !(&digits[2:0])) begin
                    digits <= {digits[10:0],14'b0};
                    stage <= RETURN;
                end else begin
                    if (remaining == 2) stage <= RETURN;
                    digits <= {digits[22:0],take_digit,take_second};
                end''')
    p.write_text(t)


def narrow(dst):
    p = dst/'model.v'
    t = one(p.read_text(), '    reg [23:0] quant_mantissa;', '''    // With s = RN(max_abs/127), a nonzero s bounds |x|/s by
    // 127*(1+0.5) even at the smallest subnormal step. The largest
    // finite quotient exponent is 7. Nine bits include the half bit.
    reg [8:0] quant_mantissa;''')
    t = one(t, '    reg [4:0] quant_shift;', '    reg [3:0] quant_shift;')
    t = one(t, '''                    quant_mantissa <= {1'b1,fp_value[22:0]};
                    // For the in-range exponents, (149 - exponent) fits in
                    // five bits. Leave the first discarded bit for rounding.
                    quant_shift <= 5'd21 - fp_value[27:23];''', '''                    quant_mantissa <= {1'b1,fp_value[22:15]};
                    quant_shift <= 4'd6 - fp_value[26:23];''')
    t = one(t, '    wire [63:0] pack_next', '''`ifdef TANG_SIM
    always @(posedge clk) if (resetn && state[QUANT_PREPARE]) begin
        if (fp_value[30:23] > 134 && fp_value[30:23] < 255)
            $fatal(1,"QDIV exponent outside the group bound");
    end
`endif
    wire [63:0] pack_next''')
    p.write_text(t)


def generate_into(dst, compact=True):
    engine.generate_into(dst)
    gates(dst)
    prefetch(dst)
    quant(dst)
    if compact:
        narrow(dst)


def generate(name, compact=True):
    if not name.startswith('kv-flow-block-') or Path(name).name != name:
        raise ValueError(name)
    generate_into(ROOT/name, compact)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('variant')
    parser.add_argument('--wide', action='store_true', help='Retain the original 24-bit alignment shifter')
    args = parser.parse_args()
    generate(args.variant, not args.wide)
