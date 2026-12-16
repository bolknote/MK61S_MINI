"""Measure W3/A3 storage and execution separately from training or attention changes."""
import argparse
import concurrent.futures
import hashlib
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import zlib

from build_host import HERE, one, sha
from flow_cases import UNIT_NAMES
from pipeline_results import FREQ, MKA, counters, oracle, packed, verify, words

CRC = {'TNG4':'337D9AA8', 'TNG5':'685E6981', 'TNG6':'613EE11E'}
# Two 32-weight groups plus scales. TNG6 stores 13 bytes of trits and
# two exact scale offsets in the remaining three bytes.
PAIR_BYTES = {'TNG4':40, 'TNG5':24, 'TNG6':16}
FFN_PAIRS = 10*3*128*384//64


def formats(root):
    sys.path.insert(0,str(HERE.parents[1]/'ports/tangnano20k'))
    import export
    model = root/'board/packed/MODEL.MKA'
    assert sha(model)==MKA
    header,tensors,_=export.read_model(model.read_bytes())
    assert header[2]==2 and header[4]==10
    assert sum(t[0]*t[1] for j,t in enumerate(tensors) if export.ffn_tensor(j))==64*FFN_PAIRS
    result={}
    for fmt in CRC:
        data,_=export.pack(model.read_bytes(),packed_trit_ffn=(fmt=='TNG5'),compact_trit_ffn=(fmt=='TNG6'))
        assert data[:4].decode()==fmt and f'{zlib.crc32(data):08X}'==CRC[fmt]
        result[fmt]=bytes(data)
    assert result['TNG6']==(root/'model.tng').read_bytes()
    assert result['TNG5']==(root/'board/packed/image.bin').read_bytes()
    assert len({len(image)-FFN_PAIRS*PAIR_BYTES[k] for k,image in result.items()})==1
    return result


def bench(root,variant):
    # All three modes use exactly the same Verilator binary. Select the checks
    # for the FFN traffic from the file header, not from a compiler switch.
    s=(root/'integration-dram'/variant/'check.sv').read_text()
    s=one(s,'    integer trit_groups=0;', '''    integer q4_ffn=0;
    always @(posedge clk) if(dot && model.trit_matrix && !dot_ternary) q4_ffn<=q4_ffn+1;
    integer trit_groups=0;''')
    s=one(s,'if (trit_groups == 0) $fatal(1,"packed FFN was bypassed");',
          '''if (mem[0] == 32'h34474e54) begin
            if (trit_groups != 0 || q4_ffn != 2*4*46080) $fatal(1,"Q4 FFN count");
        end else if (trit_groups != 2*46080 || q4_ffn != 0) $fatal(1,"packed FFN count");''')
    s=one(s,'if (COMPACT && (compact_words', "if (mem[0] == 32'h36474e54 && (compact_words")
    return one(s,'        if (COMPACT) begin', '''        $display("format=%08x q4_ffn=%0d trit=%0d compact=%0d",mem[0],q4_ffn,trit_groups,compact_words);
        if (mem[0] == 32'h36474e54) begin''')


def run(root,variant):
    images=formats(root)
    d=root/'flow-formats'/variant
    d.mkdir(exist_ok=True,parents=True)
    (d/'check.sv').write_text(bench(root,variant))
    cmd=[root/'deps/oss-cad-suite/bin/verilator','--binary','--timing','-DTANG_SIM',
         '-Wno-fatal','-Wno-USEBEFOREDECL','-j','2','--top-module','model_check',
         '-GLANES=4','-GCOMPACT=1','check.sv',*[root/variant/(unit+'.v') for unit in UNIT_NAMES],
         root/'deps/HardFloat-1/source/HardFloat_primitives.v']
    with (d/'build.log').open('w') as stream:
        subprocess.run(cmd,cwd=d,stdout=stream,stderr=subprocess.STDOUT,check=True)
    for fmt in ('TNG4','TNG5','TNG6'):
        image=''.join(f'{v:08x}\n' for v, in struct.iter_unpack('<I',images[fmt]))
        def test(i):
            path=d/fmt/f'case{i}'
            path.mkdir(exist_ok=True,parents=True)
            (path/'model.words').write_text(image)
            for name in ('fixture.hex','kv.hex','sizes.hex','out.hex','masks.hex'):
                shutil.copyfile(root/'oracle'/path.name/name,path/name)
            for name in ('exp2.hex','schedule.hex'):
                shutil.copyfile(root/variant/name,path/name)
            with (path/'check.log').open('w') as stream:
                subprocess.run([d/'obj_dir/Vmodel_check'],cwd=path,stdout=stream,stderr=subprocess.STDOUT,check=True)
        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            list(pool.map(test,[0,1]))
        print(fmt,'PASS',flush=True)


def check(root,variant,i):
    images=formats(root)
    base = root/'flow-formats'/variant
    assert (base/'check.sv').read_text() == bench(root,variant)
    ref = verify(root,i,oracle(root,i),'integration-dram',variant)
    refdir=root/'integration-dram'/variant/f'case{i}'
    def tokens(log):
        return re.findall(r'^decode \d+ token=\d+ hash=[0-9a-f]{8}$',log,re.M)
    expected=tokens((refdir/'check.log').read_text())
    assert len(expected)==12
    records={}
    for fmt,data in images.items():
        d=base/fmt/f'case{i}'
        assert packed(words(d/'model.words'))==data
        for f in ('fixture.hex','kv.hex','sizes.hex','out.hex','masks.hex','exp2.hex','schedule.hex'):
            assert sha(d/f)==sha(refdir/f)
        log=(d/'check.log').read_text()
        assert 'PASS first/last tile, decode and KV' in log and '%Error' not in log
        assert tokens(log)==expected
        head,q,t,c=re.search(r'^format=(\w+) q4_ffn=(\d+) trit=(\d+) compact=(\d+)$',log,re.M).groups()
        assert int(head,16)==int.from_bytes(data[:4],'little')
        groups=14*46080
        assert list(map(int,(q,t,c))) == [4*groups if fmt=='TNG4' else 0,
            0 if fmt=='TNG4' else groups,2*groups if fmt=='TNG6' else 0]
        times=counters(log,'positions=')
        assert [x['positions'] for x in times]==[4,512,12]
        if fmt=='TNG6':
            assert ref['counters']==times
        records[fmt]=dict(bytes=len(data),crc32=CRC[fmt],sha256=hashlib.sha256(data).hexdigest(),
                          ffn_bytes=FFN_PAIRS*PAIR_BYTES[fmt],
                          first4_cycles=times[0]['cycles'],last4_cycles=times[1]['cycles'],
                          decode_cycles=times[2]['cycles'],decode_ms=times[2]['cycles']*1000/(12*FREQ),
                          matrix_cycles=[r['matrix'] for r in times],q4_ffn=int(q),trit_ffn=int(t))
    return records


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    parser.add_argument('variant')
    args=parser.parse_args()
    root=args.build.resolve()
    run(root,args.variant)
    for i in range(2):
        print(check(root,args.variant,i))
