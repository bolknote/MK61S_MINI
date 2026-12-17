"""Reconcile the RTL runs, the frozen CPU traces, the MKA and the MK-61 emulator."""
from pathlib import Path
import argparse
import hashlib
import json
import lzma
import re
import struct
import subprocess
import zlib

from build_host import HERE, sha
from aligned import schedule

FREQ = 108_000_000
CASES = ('square_sin','square_sum')
TNG6 = 'f76f18321e61c9313e10a4332b2896db593937ad74b78051e6d2f28b7acfdbc1'
MKA = '57ee291803eba4cae785bdda9bdf13dc3b8aa7396bc613d17fa267bf3e2ad674'
WINNER = 'route-map-aligned-c16-9'
BITSTREAM = 'cb8f8a31eb65f2336ee3b618683af64c37fa257e7d611aa577b7de2f150dbe2f'
ARCHIVE = 'tang-pipeline-108-54-216.fs.xz'
SOURCES = ('model', 'attention', 'softmax', 'silu', 'matrix_scale', 'fp32', 'fp_add',
           'fp_divsqrt', 'exp32', 'dot_cdc', 'one_trit_dot32', 'sdram_cdc', 'trit_block_reader')


def read(path):
    return json.loads(path.read_bytes())


def words(path):
    return [int(s,16) for s in path.read_text().splitlines()]


def packed(values, code='I'):
    return struct.pack(f'<{len(values)}{code}',*values)


def oracle(root,i):
    board = root/'board'
    for key,value in read(board/'package.json')['files'].items():
        assert sha(board/key) == value, key
    expected = read(board/'oracles.json')['packed']['cases'][CASES[i]]
    base = root/'oracle'/f'case{i}'
    cpu = read(base/'oracle.json')
    assert cpu['hex'] == expected['hex']
    assert sha(board/'packed/MODEL.MKA') == MKA
    assert sha(root/'model.tng') == TNG6
    assert packed(words(base/'model.words')) == (root/'model.tng').read_bytes()
    fixture = words(base/'fixture.hex')
    ids = [w>>32 for w in fixture]
    hashes = [w & 0xffffffff for w in fixture]
    assert len(ids)==524 and hashlib.sha256(packed(ids,'H')).hexdigest()==cpu['sequence']
    assert hashlib.sha256(packed(hashes)).hexdigest()==cpu['positions_sha256']
    assert ids[:512]==expected['prompt_ids']
    assert [f'{h:08x}' for h in hashes[:512]]==expected['prefill_hashes']
    assert [d[:4] for d in cpu['decode']]==expected['decode']
    assert words(base/'sizes.hex')==[len(d[-1]) for d in cpu['decode']]
    masks = packed(words(base/'masks.hex'))
    outputs = words(base/'out.hex')
    for j,(pos,token,out,h,allowed) in enumerate(cpu['decode']):
        assert pos==513+j and token==ids[512+j] and h==f'{hashes[512+j]:08x}'
        assert out==outputs[j] and out in allowed
        assert j==11 or out==ids[513+j]
        assert masks[48*j:48*j+len(allowed)*2]==packed(allowed,'H')
    kv = packed(words(base/'kv.hex'))
    assert len(kv)==524*10*512
    for n,key in [(512,'kv_prefill'),(524,'kv_decode')]:
        crcs = [f'{zlib.crc32(kv[b:b+512*n]):08x}' for b in range(0,len(kv),524*512)]
        assert crcs==expected[key]==cpu['kv_crc32'][str(n)]
    return expected


def counters(log,prefix):
    return [{k:int(n) for k,n in re.findall(r'(\w+)=(\d+)',line)}
            for line in log.splitlines() if line.startswith(prefix)]


def check_inputs(root, i, variant, path):
    for name in ('fixture.hex','kv.hex','sizes.hex','out.hex','masks.hex','model.words'):
        assert sha(path/name) == sha(root/'oracle'/f'case{i}'/name), name
    for name in ('exp2.hex','schedule.hex'):
        assert sha(path/name) == sha(root/variant/name)


def verify_mixed(root,i,variant,*,dsp_mhz=216):
    from clock_bench import HALF_PERIODS, family_name
    family = family_name('mixed-dram-7',dsp_mhz)
    half = HALF_PERIODS[dsp_mhz][1]
    directory = root/family/variant
    path = directory/f'case{i}'
    check_inputs(root,i,variant,path)
    tb=(directory/'check.sv').read_text()
    assert 'tang_sdram #(' in tb and f'#7; forever #{half} dram_clk' in tb
    assert 'rewind=1;' in tb and '=~expected[' in tb
    assert re.findall(r'batch\((\d+),(\d+),-1\); check_kv\((\d+)\);',tb) == [
        (str(a),str(n),str(a+n)) for a,n in [(0,1),(1,2),(3,3),(6,4),(1,4),(5,3),(8,2)]]
    log=(path/'check.log').read_text()
    assert 'PASS widths 1/2/3/4, rewind and poisoned KV' in log
    assert '%Error' not in log and 'Assertion failed' not in log
    row, = counters(log,'positions=')
    bus, = counters(log,'bus ')
    assert row['positions']==19 and row['trit_groups']==7*46080
    assert bus['writes']==19*128*10 and bus['chained']>0 and bus['refresh']>2
    return dict(counters=row,sdram_cumulative=bus,bench_sha256=sha(directory/'check.sv'))


def verify(root,i,expected,family,variant):
    directory = root/family/variant
    full = family.startswith('complete')
    dram = '-dram' in family
    tb = (directory/'check.sv').read_text()
    assert full == ('force model.next_position' not in tb)
    assert full == ('for(int p=0; p<512; p+=LANES)' in tb)
    assert dram == ('tang_sdram #(' in tb)
    assert 'checksums[32*j+:32] !== fixture[at+j][31:0]' in tb
    assert 'check_kv(512);' in tb and 'check_kv(524);' in tb
    path = directory/f'case{i}'
    check_inputs(root,i,variant,path)
    log = (path/'check.log').read_text()
    assert 'PASS '+('prefix' if full else 'first/last tile')+', decode and KV' in log, path
    assert '%Error' not in log and 'Assertion failed' not in log
    decode = [(int(j),int(t),h) for j,t,h in re.findall(
        r'decode (\d+) token=(\d+) hash=([0-9a-f]{8})',log)]
    assert decode == [(j,x[2],x[3]) for j,x in enumerate(expected['decode'])], path
    board = root/'board'
    key = CASES[i]
    out = path/'verified.tsv'
    actual = subprocess.check_output([board/'verify-answer',board/'packed/MODEL.MKA',
        board/(key+'.tsv'),out],input=' '.join(str(x[1]) for x in decode),text=True).strip()
    assert actual==expected['hex'] and out.read_bytes()==(board/'packed'/key/'emulator.tsv').read_bytes()
    counts = counters(log,'positions=')
    lengths = [x['positions'] for x in counts]
    assert lengths == ([4,*range(32,513,32),12] if full else [4,512,12])
    assert counts[-2]['trit_groups']==(512 if full else 8)*11520
    assert counts[-1]['trit_groups']-counts[-2]['trit_groups']==12*46080
    for row in counts:
        assert 0<row['softmax']<=row['attention']
        assert row['matrix']+row['attention']<=row['cycles']
    result = dict(decode_ms=counts[-1]['cycles']*1000/(12*FREQ), counters=counts,
                  tokens=[x[1] for x in decode], hex=actual, bench_sha256=sha(directory/'check.sv'),
                  computed_positions=524 if full else 20)
    if full:
        result['prefill_s'] = counts[-2]['cycles']/FREQ
    if dram:
        bus = counters(log,'bus ')
        assert len(bus)==len(counts)
        checkpoints = lengths[:-1]+[524] if full else [4,8,20]
        assert [x['writes'] for x in bus]==[n*128*10 for n in checkpoints]
        assert all(0 < x['chained'] < x['reads'] and x['refresh']>2 for x in bus)
        result['sdram_cumulative']=bus
    return result


def placement(root,directory,variant,*,expected_clocks=(108,54,216)):
    d=root/directory
    for p in (d/'rtl').glob('*.v'):
        assert sha(p)==sha(root/variant/p.name)
    assert (d/'rtl/matrix_scale.v').exists()
    log=(d/'route.log').read_text()
    item={'variant':variant, 'netlist_sha256':sha(d/'tang.json'),
          'resources':{k:int(n) for k,n in re.findall(r'\b(LUT4|ALU|DFF|BSRAM|MULT36X36|MULT9X9):\s+(\d+)/',log)}}
    if (d/'map.abc').exists():
        synth=(d/'synth.log').read_text()
        assert '&verify -y' in synth and 'Networks are equivalent' in synth
        assert 'NOT EQUIVALENT' not in synth.upper()
        item['abc_script_sha256']=sha(d/'map.abc')
    if (d/'timing.json').exists():
        sta=read(d/'timing.json')
        clocks=sta['fmax']
        assert sorted(round(c['constraint']) for c in clocks.values())==sorted(expected_clocks)
        item['timing']=clocks
        item['slack_ps']={k:round(1e6/c['constraint']-1e6/c['achieved'],2)
                          for k,c in clocks.items()}
        item['critical']={}
        for path in sta['critical_paths']:
            if path['from']==path['to'] and path['from'].startswith('posedge '):
                arcs=path['path']
                item['critical'][path['from'][8:]]={
                    'source':arcs[0]['from']['cell'],'sink':arcs[-1]['to']['cell'],
                    'route_ns':round(sum(a['delay'] for a in arcs if a['type']=='routing'),4)}
        item['pass']=all(c['achieved']>=c['constraint'] for c in clocks.values())
        if item['pass']:
            item['image_sha256']=sha(d/'tang.fs')
    else:
        item['pass']=False
        item['error']=next(x for x in log.splitlines() if x.startswith('ERROR:'))
    return item


def seal(root,info):
    directory=root/WINNER
    result=info['routes'][WINNER]
    assert result['pass'] and result['variant']=='aligned'
    assert result['image_sha256']==sha(directory/'repeat.fs')==BITSTREAM
    assert sha(root/'aligned/pack_outregs.py')==sha(root/'map-aligned-c16/pack_outregs.py')
    assert sha(directory/'exp2.hex')==sha(root/'aligned/exp2.hex')
    assert sha(directory/'schedule.hex')==sha(root/'aligned/schedule.hex')
    assert sha(directory/'tang.cst')==sha(root/'aligned/tang.cst')
    crc=f"{zlib.crc32((root/'model.tng').read_bytes()):08X}"
    assert crc=='613EE11E'
    image=(directory/'tang.fs').read_bytes()
    packet=HERE/ARCHIVE
    if not packet.exists():
        compressed=lzma.compress(image,format=lzma.FORMAT_XZ,preset=6)
        assert lzma.decompress(compressed)==image
        packet.write_bytes(compressed)
    assert lzma.decompress(packet.read_bytes())==image
    info['candidate']={'route':WINNER, 'archive':ARCHIVE,'archive_sha256':sha(packet),
                       'bitstream_sha256':BITSTREAM,'bitstream_bytes':len(image),
                       'repacked_identical':True,'image_crc32':crc,
                       'fpga_measured':False}


def run(root):
    variants_after_mapping=['banks','staged','flags','retire','aligned']
    modes={'complete':['base','early','chain','fused'], 'integration':['norm'],
           'integration-dram':['base','chain','fused','light',*variants_after_mapping],
           'complete-dram':['base','banks','aligned']}
    info=dict(fabric_hz=FREQ,model_sha256=MKA,image_sha256=TNG6,
              note='RTL simulation only. Complete starts at position zero and computes all 524 positions. Integration injects positions 4..507 from CPU. The dram suffix enables the SDRAM controller and digital bus model, otherwise stalls are synthetic. Mixed replays a discarded suffix.',
              tests={},routes={},sources={})
    for v in set().union(*modes.values()):
        info['sources'][v]={name:sha(root/v/(name+'.v')) for name in (*SOURCES,'sdram')}
    for i,name in enumerate(CASES):
        expect=oracle(root,i)
        item={family:{v:verify(root,i,expect,family,v) for v in variants}
              for family,variants in modes.items()}
        item['mixed-dram-7']={v:verify_mixed(root,i,v) for v in [*variants_after_mapping,'light']}
        for v in variants_after_mapping:
            for field in ('tokens','hex','counters','sdram_cumulative'):
                assert item['integration-dram'][v][field]==item['integration-dram']['fused'][field]
            assert item['mixed-dram-7'][v]==item['mixed-dram-7']['banks']
        for variant in ('base','banks','aligned'):
            short=item['integration-dram'][variant]
            cold=item['complete-dram'][variant]
            assert short['counters'][0]==cold['counters'][0]
            assert short['sdram_cumulative'][0]==cold['sdram_cumulative'][0]
            for f in ('positions','cycles','attention','matrix','softmax','memory_wait'):
                assert short['counters'][-1][f]==cold['counters'][-1][f], (variant,f)
        for field in ('tokens','hex','counters','sdram_cumulative'):
            assert item['complete-dram']['aligned'][field]==item['complete-dram']['banks'][field]
        item['savings_pct']={}
        for mode,variant in [('complete','fused'),('complete-dram','aligned')]:
            control=item[mode]['base']
            candidate=item[mode][variant]
            item['savings_pct'][mode]={field:100*(1-candidate[field]/control[field])
                                       for field in ('prefill_s','decode_ms')}
        item['oracle']=read(root/'oracle'/f'case{i}'/'oracle.json')
        item['emulator']=[expect['emulator_passed'],expect['emulator_total']]
        info['tests'][name]=item
    scale=(root/'scale-check/results.log').read_text().splitlines()[0]
    assert scale=='PASS rows=600 accumulations=8400 overlaps=3600'
    info['scale']=scale
    sat=(root/'check-fetch/sat.log').read_text()
    assert 'SAT solving finished - model found' in sat
    assert 'SAT proof finished - no model found: SUCCESS' in sat
    info['fetch_miter']=dict(cycles=13,descriptors=2,reuse_witness=True,
                            sha256=sha(root/'check-fetch/miter.v'))
    info['rms_descriptors']=len(schedule(root))
    for directory,v in [('route-chain-3','chain'),('route-fused-9','fused'),
                        ('route-map-fused-3','fused'),('route-map-banks-3','banks'),
                        ('route-map-staged-3','staged'),('route-map-flags-9','flags'),
                        ('route-map-retire-3','retire'),('route-map-retire-9','retire'),
                        ('route-map-aligned-3','aligned'),('route-map-aligned-c16-9','aligned'),
                        ('route-map-light-3','light')]:
        info['routes'][directory]=placement(root,directory,v)
    seal(root,info)
    return info


if __name__=='__main__':
    if not __debug__:
        raise RuntimeError('Assertions required for trace verification')
    p=argparse.ArgumentParser()
    p.add_argument('build',type=Path)
    args=p.parse_args()
    data=run(args.build.resolve())
    (HERE/'pipeline.json').write_text(json.dumps(data,indent=2,sort_keys=True)+'\n')
