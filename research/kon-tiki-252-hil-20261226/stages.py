"""Stop after layer-zero projection and dump intermediate vectors via STORE_KV."""
import struct
import zlib
import host

SCRATCH = 0x180000
VECTORS = 0x1b0000
IDENTITY = 0x190000
NAMES = ['embedding','normalized','query','key_value']


def identity():
    matrix = bytearray()
    for i in range(128):
        for g in range(4):
            bits = int.from_bytes(b'\x88'*16,'little')
            if i//32 == g:
                bits += 1 << (4*(i%32))
            matrix += bits.to_bytes(16,'little') + struct.pack('<f',1)
    return bytes(matrix)


def capture(link, image, ids, n=1):
    assert len(image)<SCRATCH and 1 <= n <= 4
    first = struct.unpack_from('<I',image,16)[0]*4
    prefix = image[first:first+5*16]
    assert list(prefix[::16])==[1,2,3,3,3]
    def store(i):
        return struct.pack('<4I',5,i*128,(VECTORS+i*2048)//4,128)
    def collect(i):
        raw = [link.call(host.GET,VECTORS+i*2048+4*j)[0] for j in range(128)]
        link.verify(VECTORS+i*2048,struct.pack('<128I',*raw))
        return raw
    halt = struct.pack('<4I',10,0,0,0)
    # The first five operations are identical to the model. Dump the vectors
    # before K normalization or RoPE to isolate input and matrix errors.
    result = {}
    link.write(IDENTITY,identity())
    link.verify(IDENTITY,identity())
    try:
        for mode, start in [('model',prefix), ('unit',prefix[:32]+struct.pack('<4I',3,128+256*65536,IDENTITY//4,128+128*65536))]:
            rows = list(range(4)) if mode=='model' else [2]
            program = start + b''.join(store(i) for i in rows)+halt
            link.write(SCRATCH,program)
            link.verify(SCRATCH,program)
            link.write(16,struct.pack('<II',SCRATCH//4,len(program)//16))
            assert link.call(host.RESET)[0]==0
            end, hashes, cycles = link.prefill(ids[:n])
            assert end>>16==n
            data = {NAMES[i]:collect(i) for i in rows}
            print(mode, [f'{x:08x}' for x in hashes], {k:'%08x'%zlib.crc32(struct.pack('<128I',*v)) for k,v in data.items()},flush=True)
            result[mode] = dict(data=data,cycles=cycles,hashes=hashes)
    finally:
        link.write(16,image[16:24])
        link.verify(0,image)
    return result


def walking(link, image):
    """Make RMS and the first multiply exactly 1 so the second must copy each weight."""
    embed = 0x193000
    norm = 0x194000
    assert len(image)<SCRATCH
    op = struct.Struct('<4I').pack
    program = (op(1,0,embed//4,128)+op(2,128<<16,norm//4,128+65536)
               +op(5,128,VECTORS//4,128)+op(10,0,0,0))
    link.write(SCRATCH,program)
    link.verify(SCRATCH,program)
    link.write(embed,struct.pack('<4If',*[0x99999999]*4,1.)*4)
    ones = 0x3f800000
    patterns = [ones]*8+[ones|(1<<i) for i in range(23) for _ in range(2)]
    patterns += [ones|0x7fffff^(1<<i) for i in range(23) for _ in range(2)]
    patterns += [ones | ((j%4)<<18) for j in range(28)]
    assert len(patterns)==128
    gamma = struct.pack('<128I',*patterns)
    link.write(norm,gamma)
    link.verify(norm,gamma)
    try:
        link.write(12,struct.pack('<3I',0,SCRATCH//4,4))
        assert link.call(host.RESET)[0]==0
        end,hashes,cycles = link.prefill([0])
        assert end>>16==1
        raw = [link.call(host.GET,VECTORS+4*j)[0] for j in range(128)]
        link.verify(VECTORS,struct.pack('<128I',*raw))
        delta = [[i,hex(a),hex(b),hex(a^b)] for i,(a,b) in enumerate(zip(patterns,raw)) if a!=b]
        print('unit RMS differences',len(delta),delta[:10],flush=True)
        return dict(diff=delta,cycles=cycles)
    finally:
        link.write(12,image[12:24])
        link.verify(0,image)
