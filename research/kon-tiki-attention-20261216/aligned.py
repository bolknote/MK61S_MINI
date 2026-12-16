"""Specialize the two RMS passes to aligned vectors in the TNG6 schedule."""
import argparse
from pathlib import Path
import shutil
import struct
from build_host import one


def schedule(root):
    image=(root/'model.tng').read_bytes()
    assert image[:4]==b'TNG6'
    offset,n=struct.unpack_from('<2I',image,16)
    tasks=struct.iter_unpack('<4I',image[4*offset:4*offset+16*n])
    shapes=[(b&4095,(b>>16)&4095,c&7,e&4095,e>>16)
            for a,b,c,e in tasks if a&255==2]
    assert len(shapes)==41 and set(shapes)=={
        (0,128,0,128,1),(256,256,0,32,4),(384,384,0,32,2)}
    for src,dst,_,width,count in shapes:
        for g in range(count):
            for i in range(width):
                for base in (src,dst):
                    assert (base | (g*width) | i)==base+g*width+i
    return shapes


def prepare(src,dst):
    dst.mkdir(exist_ok=True)
    for glob in ('*.v','build.py','tang.cst','schedule.hex','exp2.hex','pack_outregs.py'):
        for path in src.glob(glob):
            shutil.copyfile(path,dst/path.name)
    p=dst/'model.v'
    s=p.read_text()
    start=s.index('    wire [11:0] norm_destination')
    stop=s.index('    always @(posedge clk) begin\n        if (norm_fetch',start)
    s=one(s,s[start:stop],'''    // Each instruction normalizes at most 128 entries. For width 32
    // only bits 6:5 of the group offset can be nonzero. For width 128
    // the group offset is zero. The guard checks this before starting.
    wire [11:0] norm_destination =
        {destination[11:7],group_offset[6:0] | norm_out_index};
    wire [11:0] norm_source = {source[11:7],group_offset[6:0] | i[6:0]};
    reg norm_aligned, norm_shape;
    always @(posedge clk) begin
        norm_aligned <= source[6:0]==0 && destination[6:0]==0;
        if (state[INSTRUCTION_WORD] && field == 3)
            norm_shape <= address[2:0] == 0 && norm_aligned &&
                ((ext_word[11:0] == 32 && ext_word[31:16] >= 1 && ext_word[31:16] <= 4) ||
                 (ext_word[11:0] == 128 && ext_word[31:16] == 1));
    end
`ifdef TANG_SIM
    always @(posedge clk) if (resetn) begin
        if ((state[NORM_READ] || norm_input) && norm_source !== source + group_offset + i)
            $fatal(1,"invalid grouped normalization read");
        if (norm_store && norm_destination !== destination + group_offset + {5'b0,norm_out_index})
            $fatal(1,"invalid grouped normalization write");
    end
`endif
''')
    s=one(s,'state[NORM_READ]: read_ram(source+group_offset+i,NORM_SQUARE);',
            'state[NORM_READ]: read_ram(norm_source,NORM_SQUARE);')
    s=one(s,'ram_address <= source + group_offset + i;','ram_address <= norm_source;')
    p.write_text(s)


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    root=parser.parse_args().build.resolve()
    schedule(root)
    prepare(root/'retire',root/'aligned')
