"""Use a circular 16 x 14 memory for both nine-clock attention tags."""
from scale13 import ROOT, HERE, one, generate_into as scaled

VARIANT = 'kv-flow-block-tag13'


def generate_into(dst, style='distributed'):
    scaled(dst)
    p = dst/'attention.v'
    t = p.read_text()
    start = t.index('    reg [7:0] mul_tags')
    stop = t.index('    reg [5:0] add_index;',start)
    t = t[:start] + '''    // A write at n is read at n+8, then visible at n+9. Inverting
    // bit 3 keeps the read and write ports exactly eight slots apart.
    (* ram_style="STYLE" *) reg [13:0] tag_store [0:15];
    reg [3:0] tag_ptr;
    reg [13:0] tags;
    wire [7:0] mul_tag = tags[13:6];
    wire [5:0] add_tag = tags[5:0];
'''.replace('STYLE',style) + t[stop:]
    t = one(t, '    integer p;', '''    wire [13:0] incoming = {product_first,product_index,add_index};
    always @(posedge clk) begin
        tag_ptr <= resetn ? tag_ptr + 4'd1 : 0;
        tag_store[tag_ptr] <= incoming;
        tags <= tag_store[tag_ptr ^ 4'd8];
    end
`ifdef TANG_SIM
    reg [13:0] reference_tag [0:8];
    reg [8:0] live;
    integer p;
    always @(posedge clk) begin
        live <= resetn ? {live[7:0],1'b1} : 0;
        reference_tag[0] <= incoming;
        for (p=1; p<9; p=p+1) reference_tag[p] <= reference_tag[p-1];
        if (resetn && live[8] && tags !== reference_tag[8]) $fatal(1,"attention tag delay");
    end
`endif''')
    t = one(t, '''        mul_tags[0] <= {product_first,product_index};
        for (p=1; p<9; p=p+1) mul_tags[p] <= mul_tags[p-1];
''', '')
    t = one(t, '''        add_tags[0] <= add_index;
        // The MAC launch and operand are registered. Carry the same tag.
        for (p=1; p<9; p=p+1) add_tags[p] <= add_tags[p-1];
''', '')
    t = t.replace('mul_tags[8]', 'mul_tag').replace('add_tags[8]', 'add_tag')
    assert 'mul_tags' not in t and 'add_tags' not in t
    p.write_text(t)


if __name__ == '__main__':
    generate_into(ROOT/VARIANT)
