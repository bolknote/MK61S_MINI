"""Offline check of the TNG6 kit and, optionally, two saved board_profile runs.

No device discovery, firmware loading, or serial communication occurs here.
The FPGA SHA identifies the selected file. The UART protocol cannot read it back.
"""
import argparse
import copy
import json
import lzma
from pathlib import Path
import sys
import zlib

from pipeline_results import (ARCHIVE, BITSTREAM, CASES, FREQ, HERE, MKA, TNG6,
                              WINNER, oracle, read, sha)

BASE='8b597c917f1187010e21e97d6048c489b9bb6240b40487a4238a2e3d324d9bd2'


def verify_kit(root, kv=False, flow=False):
    sys.path.insert(0,str(HERE.parents[1]/'ports/tangnano20k'))
    import export
    data=root/'board'
    if kv or flow:
        import kv_results
        report=read(HERE/'kv.json')
        assert report['reference_bitstream']==BITSTREAM
        assert report['reference_results_sha256']==sha(HERE/'pipeline.json')
        assert report['candidate']['bitstream_sha256']==kv_results.BITSTREAM
        current=root/kv_results.WINNER/'tang.fs'
        archive=HERE/kv_results.ARCHIVE
        assert sha(current)==kv_results.BITSTREAM
        assert sha(archive)==report['candidate']['archive_sha256']
        assert lzma.decompress(archive.read_bytes())==current.read_bytes()
        assert report['routes'][kv_results.WINNER]['pass']
        if flow:
            import flow_results
            latest=read(HERE/'flow.json')
            assert latest['reference_bitstream']==kv_results.BITSTREAM
            assert latest['reference_results_sha256']==sha(HERE/'kv.json')
            assert latest['model_sha256']==MKA and latest['image_sha256']==TNG6
            image=latest['candidate']
            assert image['route']==flow_results.WINNER and image['archive']==flow_results.ARCHIVE
            assert image['bitstream_sha256']==flow_results.BITSTREAM
            route=latest['routes'][image['route']]
            assert route['pass'] and route['variant']==flow_results.FINAL
            current=root/image['route']/'tang.fs'
            archive=HERE/flow_results.ARCHIVE
            assert sha(current)==image['bitstream_sha256']==route['image_sha256']
            assert sha(archive)==image['archive_sha256']
            assert lzma.decompress(archive.read_bytes())==current.read_bytes()
    else:
        assert sha(root/'prev-base/tang.fs')==BASE
    assert sha(root/WINNER/'tang.fs')==BITSTREAM
    assert lzma.decompress((HERE/ARCHIVE).read_bytes())==(root/WINNER/'tang.fs').read_bytes()
    assert sha(data/'packed/MODEL.MKA')==MKA and sha(root/'model.tng')==TNG6
    model=(data/'packed/MODEL.MKA').read_bytes()
    image,_=export.pack(model,compact_trit_ffn=True)
    assert image==(root/'model.tng').read_bytes() and zlib.crc32(image)==0x613ee11e
    assert zlib.crc32((data/'packed/image.bin').read_bytes())==0x685e6981
    expected={}
    for i,name in enumerate(CASES):
        x=oracle(root,i)
        assert len(x['prefill_hashes'])==512 and len(x['decode'])==12
        decoder=read(root/'oracle'/f'case{i}'/'oracle.json')['decode']
        lines=(data/'packed'/name/'decode.tsv').read_text().splitlines()
        for line,(pos,token,out,h,allowed) in zip(lines,decoder,strict=True):
            assert line.split()==[str(pos),str(token),str(out),h,str(len(allowed)),*map(str,allowed)]
        expected[name]={k:v for k,v in x.items() if k!='prompt_ids'}
    return expected


def check_record(record,expected):
    assert record['model']==MKA and record['image_crc'].lower()=='613ee11e'
    assert record['fabric_hz']==FREQ and record['lanes']==4
    assert record['cases'].keys()==expected.keys()
    result={}
    for name,want in expected.items():
        got=record['cases'][name]
        for key,value in want.items():
            assert got[key]==value, (name,key)
        for phase in ('prefill','decode'):
            r=got['counters'][phase]
            assert all(type(r[k]) is int and r[k]>0 for k in
                       ('total','matrix','attention','softmax','sdram_wait'))
            assert r['softmax']<=r['attention'] and r['sdram_wait']<=r['total']
            assert r['matrix']+r['attention']<=r['total']
        result[name]=dict(prefill_s=got['counters']['prefill']['total']/FREQ,
                          decode_ms=got['counters']['decode']['total']*1000/(12*FREQ))
    return result


def saved(path,expected,root):
    record=read(path)
    result=check_record(record,expected)
    for name in CASES:
        actual=path.parent/(name+'-emulator.tsv')
        assert actual.read_bytes()==(root/'board/packed'/name/'emulator.tsv').read_bytes()
    return result


def selftest(expected):
    # This is an in-memory parser fixture only. Never write a fake profile.
    record=dict(model=MKA,image_crc='613ee11e',fabric_hz=FREQ,lanes=4,cases=copy.deepcopy(expected))
    for x in record['cases'].values():
        x['counters']={ph:dict(total=10,matrix=2,attention=4,softmax=1,sdram_wait=2)
                       for ph in ('prefill','decode')}
    check_record(record,expected)
    for path in [('image_crc',),('lanes',),('model',),('fabric_hz',),
                 ('cases','square_sin','prefill_hashes',49),
                 ('cases','square_sum','decode',11,2),
                 ('cases','square_sin','decode',2,3),
                 ('cases','square_sum','kv_prefill',0),
                 ('cases','square_sin','kv_decode',9),
                 ('cases','square_sum','hex'),
                 ('cases','square_sum','emulator_passed'),
                 ('cases','square_sin','counters','decode','total')]:
        bad=copy.deepcopy(record)
        x=bad
        for k in path[:-1]:
            x=x[k]
        x[path[-1]]='bad' if isinstance(x[path[-1]],str) else -1
        try:
            check_record(bad,expected)
        except AssertionError:
            continue
        raise AssertionError(f'undetected mismatch {path}')


if __name__=='__main__':
    if not __debug__:
        raise RuntimeError('Assertions required')
    p=argparse.ArgumentParser()
    p.add_argument('build',type=Path)
    pair=p.add_mutually_exclusive_group()
    pair.add_argument('--kv', action='store_true', help='Compare aligned and kv-ahead on TNG6')
    pair.add_argument('--flow', action='store_true', help='Compare kv-ahead and the SiLU/RoPE/Q4 pipeline on TNG6')
    p.add_argument('--profiles',nargs=2,type=Path,metavar=('BASE_JSON','CANDIDATE_JSON'))
    args=p.parse_args()
    root=args.build.resolve()
    expected=verify_kit(root, args.kv, args.flow)
    selftest(expected)
    print('Offline kit and comparison self-test PASS. No device accessed.')
    if args.profiles:
        a,b=args.profiles
        assert a.resolve()!=b.resolve()
        before,after=(saved(path,expected,root) for path in args.profiles)
        for name in CASES:
            savings={k:round((1-after[name][k]/v)*100,4) for k,v in before[name].items()}
            print(json.dumps(dict(task=name,base=before[name],candidate=after[name],
                                  savings_pct=savings)))
