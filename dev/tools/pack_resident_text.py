#!/usr/bin/env python3
"""Generate the F401 text bitstream; firmware builds use committed data only."""
from pathlib import Path
import argparse,ast,collections,heapq,importlib.util,json,re
ROOT=Path(__file__).resolve().parents[2]
spec=importlib.util.spec_from_file_location('m8',ROOT/'dev/lib/m8_codec.py');m8=importlib.util.module_from_spec(spec);spec.loader.exec_module(m8)
PATTERN=re.compile(r'\b(PT|MP8)\(\s*("(?:[^"\\]|\\.)*")\s*\)')
def arrays(name,values):
    lines=[f'static const uint8_t {name}[] = {{']
    lines += ['  '+','.join(str(x) for x in values[i:i+20])+',' for i in range(0,len(values),20)]
    return '\n'.join(lines+['};'])+'\n'
def pack9(values):
    out=bytearray((len(values)*9+7)//8+1)
    for i,v in enumerate(values):
        bit=i*9;part=v<<(bit%8);out[bit//8]|=part&255;out[bit//8+1]|=(part>>8)&255
    return out

def bit_overlap(left, right):
    for length in range(min(len(left), len(right)), 0, -1):
        if left.endswith(right[:length]):
            return length
    return 0

def pack_messages(messages):
    # Each message has its own bit offset and includes its encoded terminator.
    # It can therefore start anywhere in another message, even between codes.
    blocks = {}
    for message in sorted(set(messages), key=lambda bits: (-len(bits), bits)):
        if not any(message in block for block in blocks.values()):
            blocks[len(blocks)] = message

    overlaps = {(i, j): bit_overlap(left, right)
                for i, left in blocks.items() for j, right in blocks.items() if i != j}
    next_id = len(blocks)
    while overlaps:
        i, j = max(overlaps, key=overlaps.get)
        length = overlaps[i, j]
        if not length:
            break
        merged = blocks.pop(i) + blocks.pop(j)[length:]
        overlaps = {pair: score for pair, score in overlaps.items()
                    if i not in pair and j not in pair}
        for k, block in blocks.items():
            overlaps[next_id, k] = bit_overlap(merged, block)
            overlaps[k, next_id] = bit_overlap(block, merged)
        blocks[next_id] = merged
        next_id += 1

    stream = ''.join(blocks.values())
    assert len(stream) < 65535, "packed text must fit the reserved pointer range"
    offsets = [stream.index(message) for message in messages]
    data = bytes(int(stream[i:i+8].ljust(8, '0'), 2) for i in range(0, len(stream), 8))
    return data, offsets

def generate(root=ROOT):
    messages={}
    for path in sorted((root/'code').glob('*')):
        if path.suffix not in ('.cpp','.hpp','.h','.inc','.ino'):continue
        for kind,literal in PATTERN.findall(path.read_text()):
            text=ast.literal_eval(literal);messages[kind=='MP8',text]=(m8.encode(text) if kind=='MP8' else text.encode())+b'\0'
    if not messages:messages[False,'']=b'\0'
    keys=sorted(messages);sequences=[list(messages[key]) for key in keys];pairs=[]
    # Allocate pair codes above every literal byte, including those that will
    # only occur inside a pair. Fall back to the full alphabet for UTF-8/M8.
    first_pair = 128 if all(max(data) < 128 for data in messages.values()) else 256
    for token in range(first_pair, first_pair + 128):
        frequencies=collections.Counter((seq[i],seq[i+1]) for seq in sequences for i in range(len(seq)-1))
        if not frequencies:break
        pair,count=min(frequencies.items(),key=lambda item:(-item[1],item[0]))
        if count<4:break
        pairs.append(pair);next_sequences=[]
        for seq in sequences:
            out=[];i=0
            while i<len(seq):
                if i+1<len(seq) and (seq[i],seq[i+1])==pair:out.append(token);i+=2
                else:out.append(seq[i]);i+=1
            next_sequences.append(out)
        sequences=next_sequences
    frequencies=collections.Counter(t for seq in sequences for t in seq)
    heap=[];serial=0
    for token,count in sorted(frequencies.items()):heapq.heappush(heap,(count,serial,token));serial+=1
    while len(heap)>1:
        a,_,left=heapq.heappop(heap);b,_,right=heapq.heappop(heap)
        heapq.heappush(heap,(a+b,serial,(left,right)));serial+=1
    lengths={}
    def visit(node,depth):
        if isinstance(node,int):lengths[node]=max(1,depth)
        else:visit(node[0],depth+1);visit(node[1],depth+1)
    visit(heap[0][2],0);ordered=sorted(lengths,key=lambda t:(lengths[t],t));maximum=max(lengths.values())
    assert maximum<32
    counts=[sum(lengths[t]==i for t in ordered) for i in range(maximum+1)];assert max(counts)<256
    codes={};code=0;previous=0
    for token in ordered:
        code<<=lengths[token]-previous;codes[token]=(code,lengths[token]);code+=1;previous=lengths[token]
    code_bits = {token: format(code, f'0{width}b') for token, (code, width) in codes.items()}
    data, offsets = pack_messages([''.join(code_bits[token] for token in seq) for seq in sequences])
    depths={i:0 for i in range(first_pair)}
    for i,pair in enumerate(pairs,first_pair):depths[i]=1+max(depths[t] for t in pair)
    depth=max(depths.values())
    catalog=['// Generated by dev/tools/pack_resident_text.py.\n',f'constexpr unsigned MAX_PAIR_DEPTH={depth}, MAX_LITERAL_BYTES={max(len(v) for v in messages.values())};\n',
             f'constexpr unsigned FIRST_PAIR={first_pair};\n',
             f'using Token = {"uint8_t" if first_pair == 128 else "uint16_t"};\n',
             'constexpr unsigned INVALID_OFFSET=~0U;\nstruct LiteralEntry {const char* text;unsigned offset;bool m8;};\n',
             'constexpr LiteralEntry LITERALS[] = {\n']
    for key,offset in zip(keys,offsets):catalog.append('  {'+json.dumps(key[1],ensure_ascii=False)+','+str(offset)+','+str(key[0]).lower()+'},\n')
    catalog += ['};\nconstexpr bool equal_literal(const char* a,const char* b) {while(*a&&*a==*b){++a;++b;}return *a==*b;}\n',
                'constexpr unsigned literal_offset(const char* text,bool m8) {for(const auto& item:LITERALS)if(item.m8==m8&&equal_literal(item.text,text))return item.offset;return INVALID_OFFSET;}\n']
    runtime='// Generated by dev/tools/pack_resident_text.py.\n'+f'constexpr unsigned MAX_CODE_BITS={maximum};\n'
    pack = bytes if first_pair == 128 else pack9
    symbols = pack(ordered)
    pair_symbols = pack([v for pair in pairs for v in pair]) or b'\0'
    runtime+=arrays('CODE_COUNTS',counts)+arrays('CODE_SYMBOLS',symbols)+arrays('PAIR_SYMBOLS',pair_symbols)+arrays('MESSAGE_BITS',data)
    stored = len(data) + len(symbols) + len(pair_symbols) + len(counts)
    return {root/'code/packed_text_catalog.inc':''.join(catalog),root/'code/packed_text_data.inc':runtime},sum(len(v) for v in messages.values()),stored

def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--check',action='store_true');args=parser.parse_args()
    outputs,raw,stored=generate()
    for path,text in outputs.items():
        if args.check:
            if not path.exists() or path.read_text()!=text:raise SystemExit(f'{path}: regenerate packed text')
        else:path.write_text(text)
    print(f'Packed text: literals {raw} -> {stored} bytes (decoder and caller code measured separately)')
if __name__=='__main__':main()
