"""Keep only the used fields and exact validation flags of the six-word header."""
from write32 import generate_into as write32, ROOT, one
from generate import narrow

VARIANT = 'kv-flow-block-write32h'


def generate_into(dst):
    write32(dst)
    narrow(dst)
    p = dst/'model.v'
    t = one(p.read_text(), '    reg [31:0] configuration [0:5];', """    // Check high bits before truncation. No header word is exposed
    // raw except epsilon. All supported image IDs have the same low 24 bits.
    reg [7:0] image_version, instruction_limit;
    reg [15:0] vocabulary;
    reg [31:0] epsilon;
    reg [20:0] program_start;
    reg valid_signature, valid_vocabulary, valid_context, valid_start, valid_limit;""")
    t = one(t, '                    configuration[field] <= ext_word;', """                    case (field)
                        0: begin
                            image_version <= ext_word[31:24];
                            valid_signature <= ext_word[23:0] == 24'h474e54;
                        end
                        1: begin
                            vocabulary <= ext_word[15:0];
                            valid_vocabulary <= ext_word[31:16] == 0 && ext_word[15:0] != 0;
                        end
                        2: valid_context <= ext_word == 1024;
                        3: epsilon <= ext_word;
                        4: begin
                            program_start <= ext_word[20:0];
                            valid_start <= ext_word < 21'h88000;
                        end
                        5: begin
                            instruction_limit <= ext_word[7:0];
                            valid_limit <= ext_word != 0 && ext_word <= 184;
                        end
                    endcase""")
    t = one(t, """                                    configuration[2] == 1024 &&
                                    configuration[1] != 0 && configuration[1] <= 65535 &&
                                    configuration[4] < 21'h88000 && configuration[5] != 0 &&
                                    configuration[5] <= 184;""",
            """                                    valid_signature && valid_vocabulary &&
                                    valid_context && valid_start && valid_limit;""")
    for value in ('Q4', 'TERNARY', 'W3A3', 'PACKED_W3A3', 'COMPACT_W3A3'):
        t = t.replace('configuration[0] == '+value+'_IMAGE',
                      'image_version == '+value+'_IMAGE[31:24]')
    for original, new in (('configuration[3]', 'epsilon'), ('configuration[1][15:0]', 'vocabulary'),
                          ('configuration[4][20:0]', 'program_start'),
                          ('configuration[5][8:0]', "{1'b0,instruction_limit}")):
        t = t.replace(original, new)
    assert 'configuration[' not in t
    p.write_text(t)


if __name__ == '__main__':
    generate_into(ROOT/VARIANT)
