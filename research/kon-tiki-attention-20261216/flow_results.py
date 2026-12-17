"""Reconcile SiLU, RoPE and Q4 changes with the frozen kv-ahead baseline."""
import argparse
import hashlib
import json
import lzma
from pathlib import Path
import shutil
import tempfile

import flow
import flow_cases
import flow_formats
import flow_route
import flow_timed
import kv_readback
import kv_results as control
import rotate
import row_buffer
from pipeline_results import (
    CASES, FREQ, HERE, MKA, TNG6, counters, oracle, placement, read, sha, verify, verify_mixed,
)

BASE = control.VARIANT
PRE = 'kv-flow-block'
FINAL = flow_route.VARIANT
STAGES = {'kv-flow':flow, 'kv-flow-rot':rotate, PRE:row_buffer, FINAL:flow_timed}
ARCHIVE = 'tang-flow-108-54-216.fs.xz'
WINNER = flow_route.OUT
BITSTREAM = 'a1e5af5a2a1323ff28e813ed82581f55816a5e7884cb6e65a0cb2c0e5bf51d49'


def verify_sources(root):
    # Rebuild the sources independent of the simulation and place-and-route copies.
    with tempfile.TemporaryDirectory(dir=root) as tmp:
        tmp=Path(tmp)
        shutil.copytree(root/BASE,tmp/BASE)
        for variant,module in STAGES.items():
            generated=module.generate(tmp,variant)
            for path in generated.iterdir():
                assert sha(path)==sha(root/variant/path.name), (variant,path.name)
    base=read(HERE/'kv.json')['source_sha256']
    for name,value in base.items():
        assert sha(root/BASE/name)==value
        if name not in ('model.v','silu.v'):
            assert sha(root/FINAL/name)==value, name
    return {f.name:sha(f) for f in sorted((root/FINAL).glob('*.v'))}


def profile(root,family,i,allowed):
    rows=counters((root/family/FINAL/f'case{i}'/'check.log').read_text(),'flow ')
    from clock_bench import split_family
    family, _ = split_family(family)
    if family=='mixed-dram-7':
        positions=[19]
        batches=[7]
    elif family=='complete-dram':
        positions=[4,*range(32,513,32),524]
        batches=[p//4 for p in positions[:-1]]+[128+12]
    else:
        positions=[4,8,20]
        batches=[1,2,2+12]
    for row,p,b in zip(rows,positions,batches,strict=True):
        assert row['gates']==384*10*p
        assert row['rotations']==16*(4+2)*10*p
        assert row['tables']==2*10*p
        # The masked classifier only runs on the twelve generated positions.
        expected_rows=(128+64+64+128)*10*b + (allowed if p in (20,524) else 0)
        assert row['requests']==expected_rows and row['words']==20*expected_rows
        assert 0<row['concurrent']<row['words']
    if family=='mixed-dram-7':
        return rows[0]
    return dict(prefill=rows[-2], decode={k:v-rows[-2][k] for k,v in rows[-1].items()})


def check_case(root,i,old):
    expected=oracle(root,i)
    assert old['oracle']==read(root/'oracle'/f'case{i}'/'oracle.json')
    assert old['emulator']==[expected['emulator_passed'],expected['emulator_total']]
    host=kv_readback.verify(root,FINAL,i)
    assert host==kv_readback.verify(root,BASE,i)==old['host']
    allowed=sum(len(d[-1]) for d in old['oracle']['decode'])
    data=dict(oracle=old['oracle'],emulator=old['emulator'],host=host,cold={},short={},mixed={},
              formats=flow_formats.check(root,FINAL,i))
    assert data['formats']==flow_formats.check(root,PRE,i)
    for variant in (BASE,*STAGES):
        part=verify(root,i,expected,'integration-dram',variant)
        data['short'][variant]={k:part[k] for k in ('decode_ms','counters','sdram_cumulative','bench_sha256')}
        data['mixed'][variant]=verify_mixed(root,i,variant)
        assert part['tokens']==old['cold'][BASE]['tokens'] and part['hex']==old['cold'][BASE]['hex']
        if variant==FINAL:
            data['short'][variant]['work']=profile(root,'integration-dram',i,allowed)
            data['mixed'][variant]['work']=profile(root,'mixed-dram-7',i,allowed)
    # Registering the address in the preceding cycle is a placement fix.
    # Demand an identical transcript down to SDRAM activity in all three tests.
    for family in ('short','mixed'):
        assert data[family][PRE]=={k:v for k,v in data[family][FINAL].items() if k!='work'}
    for variant in (BASE,PRE,FINAL):
        result=verify(root,i,expected,'complete-dram',variant)
        result['kv']=control.bursts(root,'complete-dram',variant,i,result)
        data['cold'][variant]=result
    ref=data['cold'][BASE]
    assert ref==old['cold'][BASE]
    full=data['cold'][FINAL]
    assert full==data['cold'][PRE]
    assert full['computed_positions']==524
    assert (full['tokens'],full['hex'])==(ref['tokens'],ref['hex'])
    assert full['counters'][0]==part['counters'][0]
    for a,b in zip(full['counters'], ref['counters'],strict=True):
        assert a['trit_groups']==b['trit_groups']
        assert a['softmax']==b['softmax']
    for phase in ('prefill','decode'):
        for field in ('commands','beats'):
            assert full['kv'][phase][field]==ref['kv'][phase][field]
    full['work']=profile(root,'complete-dram',i,allowed)
    assert abs(full['decode_ms']-part['decode_ms'])<0.01
    data['saved_cycles']={key:{k:ref['counters'][j][k]-full['counters'][j][k]
                      for k in ('cycles','matrix','attention','softmax','memory_wait')}
                      for j,key in ((-2,'prefill'),(-1,'decode'))}
    data['savings_pct']={k:100*(1-full[k]/ref[k]) for k in ('prefill_s','decode_ms')}
    return data


def check_routing(root):
    a,b=root/flow_route.BASE,root/flow_route.OUT
    for f in ('tang.json','tang.cst','clocks.py','pll_sites.py','map.abc'):
        assert sha(a/f)==sha(b/f)
    old,new=[read(d/'tang-routed.json')['modules']['top'] for d in (a,b)]
    def locations(m):
        return {k:c['attributes']['NEXTPNR_BEL'] for k,c in m['cells'].items()}
    assert locations(old)==locations(new)
    def branches(m):
        return {k:set(v['attributes'].get('ROUTING','').split(';')[1::3])
                for k,v in m['netnames'].items()}
    s,t=branches(old),branches(new)
    assert s.keys()==t.keys()
    net=flow_route.NET
    assert s[net]-t[net]==set(flow_route.OLD) and t[net]-s[net]==set(flow_route.PATH)
    changed=sorted(k for k in s if s[k]!=t[k])
    return dict(cells_unchanged=len(old['cells']), nets_rerouted=changed,
                branch=net, before=flow_route.OLD, after=flow_route.PATH)


def package(root,route,info):
    d=root/route
    src=root/FINAL
    result=info['routes'][route]
    assert route==WINNER and result['pass'] and result['variant']==FINAL
    assert result['image_sha256']==BITSTREAM
    for name in ('tang.cst','exp2.hex','schedule.hex'):
        assert sha(d/name)==sha(src/name)
    assert sha(root/'model.tng')==TNG6
    assert sha(src/'pack_outregs.py')==sha(root/BASE/'pack_outregs.py')
    image=(d/'tang.fs').read_bytes()
    assert result['image_sha256']==sha(d/'repeat.fs')==hashlib.sha256(image).hexdigest()
    archive=HERE/ARCHIVE
    if not archive.exists():
        compressed=lzma.compress(image,format=lzma.FORMAT_XZ,preset=6)
        assert lzma.decompress(compressed)==image
        archive.write_bytes(compressed)
    assert lzma.decompress(archive.read_bytes())==image
    info['candidate']=dict(route=route,archive=ARCHIVE,archive_sha256=sha(archive),
                           bitstream_sha256=result['image_sha256'],bitstream_bytes=len(image),
                           repacked_identical=True,image_crc32='613EE11E',fpga_measured=False)


def run(root,route):
    previous=read(HERE/'kv.json')
    assert previous['model_sha256']==MKA and previous['image_sha256']==TNG6
    assert previous['candidate']['bitstream_sha256']==control.BITSTREAM==sha(root/control.WINNER/'tang.fs')
    info=dict(fabric_hz=FREQ, clocks_mhz=[108,54,216], model_sha256=MKA, image_sha256=TNG6,
              reference_bitstream=control.BITSTREAM,reference_results_sha256=sha(HERE/'kv.json'),
              source_sha256=verify_sources(root),differential=flow_cases.verify(root,FINAL),
              method='Controller-level RTL simulation. Only cold computes 512+12 from zero. '
                     'Short and formats compute first/last four and 12 decode positions. '
                     'Formats retain the same ternary checkpoint and use one executable.',
              tests={},routes={})
    for i,name in enumerate(CASES):
        info['tests'][name]=check_case(root,i,previous['tests'][name])
    info['format_decode_ms']={
        fmt:sum(t['formats'][fmt]['decode_ms'] for t in info['tests'].values())/len(CASES)
        for fmt in flow_formats.CRC}
    info['short_decode_ms']={
        v:sum(t['short'][v]['decode_ms'] for t in info['tests'].values())/len(CASES)
        for v in (BASE,*STAGES)}
    for v in (BASE,FINAL):
        avg={field:sum(t['cold'][v][field] for t in info['tests'].values())/len(CASES)
             for field in ('prefill_s','decode_ms')}
        avg['total_s']=avg['prefill_s']+12*avg['decode_ms']/1000
        info.setdefault('mean',{})[v]=avg
    for variant,seeds in (('kv-flow',(9,)),('kv-flow-rot',(9,)),(PRE,(3,9)),(FINAL,(3,7,9,23))):
        for seed in seeds:
            directory=f'route-map-{variant}-c16-{seed}'
            info['routes'][directory]=placement(root,directory,variant)
    info['routes'][flow_route.OUT]=placement(root,flow_route.OUT,FINAL)
    info['routing_change']=check_routing(root)
    package(root,route,info)
    (HERE/'flow.json').write_text(json.dumps(info,indent=2,sort_keys=True,ensure_ascii=False)+'\n')
    print(info['mean'])
    print('PASS 1024+24 hashes, 24 tokens, 40 KV CRC32, 2 HEX and emulator traces')
    print(info['candidate'])


if __name__=='__main__':
    if not __debug__:
        raise RuntimeError('Assertions required')
    p=argparse.ArgumentParser()
    p.add_argument('build',type=Path)
    args=p.parse_args()
    run(args.build.resolve(),WINNER)
