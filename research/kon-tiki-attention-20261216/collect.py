"""Verify the sealed predictions and export a small report without private training data."""
from pathlib import Path
import argparse
import collections
import gzip
import json
import hashlib
import lzma
import math
import re
import struct
import subprocess
import zlib

HERE=Path(__file__).resolve().parent

def read(f):
    return json.loads(f.read_bytes())

def sha(f):
    return hashlib.sha256(f.read_bytes()).hexdigest()

def write(f,obj):
    f.parent.mkdir(parents=True,exist_ok=True)
    f.write_text(json.dumps(obj,ensure_ascii=False,indent=2,sort_keys=True,allow_nan=False)+'\n')

def diff(base,new):
    a=b=g=l=s=0
    clusters=collections.defaultdict(list)
    for x,y in zip(base,new,strict=True):
        assert x["id"]==y["id"]
        a+=x['correct']
        b+=y['correct']
        g+=y['correct'] and not x['correct']
        l+=x['correct'] and not y['correct']
        s+=x['code']==y['code']
        # Pair members can be correlated. Use a cluster-robust standard error.
        clusters[x['pair'] or x['id']].append(int(y['correct'])-int(x['correct']))
    assert b-a==g-l
    n=len(base)
    m=len(clusters)
    delta=(b-a)/n
    se=math.sqrt(sum((sum(v)-len(v)*delta)**2 for v in clusters.values())*m/(m-1))/n
    return dict(base=a,trial=b,gains=g,losses=l,identical_hex=s,n=n,clusters=m,delta_pp=100*delta,
                approx_95_pp=[100*(delta-1.96*se),100*(delta+1.96*se)])

def pairs(rows):
    groups=collections.defaultdict(list)
    for r in rows:
        if r['pair']:
            groups[(r['cohort'],r['pair'])].append(r)
    counts=collections.defaultdict(collections.Counter)
    for (name,_),batch in groups.items():
        if len(batch)==1:
            continue
        assert len(batch)==2
        score=counts[name]
        score['pairs']+=1
        score['both_passed']+=int(all(r['correct'] for r in batch))
        score['same_program']+=int(batch[0]['code']==batch[1]['code'])
    return counts

def results(root):
    data=root/'models'
    scores=data/'scores-vnni'
    pilots={}
    for d in sorted(data.glob("*-d?-512")):
        meta=read(d/'complete.json')
        assert sha(d/'weights.mka')==meta['sha256']
        assert sha(d/'attention.json')==meta['sidecar']
        assert meta['script']==sha(HERE/'pilot.py')
        family,degree,_=d.name.split('-')
        for script,tail in [('pilot','-512'),('recall','')]:
            record=read(data/f'{script}.py-{family}-{degree[1:]}{tail}.memory.json')
            assert record['code']==0 and 0<record['peak_mib']<7168
            meta[script+'_nvml_peak_mib']=record['peak_mib']
        recall=read(d/'recall.json')
        assert recall['image']==meta['sha256']
        for n,runs in recall['results'].items():
            passed=sum(r['correct'] for r in runs)
            total=sum(r['total'] for r in runs)
            assert total==96*int(n)
            recall['results'][n]=dict(runs=runs,accuracy=passed/total,correct=passed,n=total,
                perfect_sequences=sum(r['perfect'] for r in runs))
        pilots[d.name]=dict(training=meta,recall=recall)
    assert len(pilots)==4
    for field in ('source','stream','examples','steps','prompt_tokens','target_tokens','seed'):
        assert len({v['training'][field] for v in pilots.values()})==1
    summary={}
    for panel,n in [('new',768),('old_scope',1344),('old_broad',2048)]:
        rows={}
        info={}
        for path in sorted((scores/panel).glob("*/summary.json")):
            name=path.parent.name
            meta=read(path)
            assert meta['n']==n
            datafile=path.parent/'predictions.jsonl.gz'
            assert sha(datafile)==meta['predictions']
            data_rows=list(map(json.loads,gzip.open(datafile)))
            assert len({r['id'] for r in data_rows})==len(data_rows)==n
            assert all((q['passed']==64)==q['correct'] for q in data_rows)
            assert sum(q['correct'] for q in data_rows)==meta['correct']
            if name[:-4] in pilots:
                assert meta['model']==pilots[name[:-4]]['training']['sha256']
            if panel=='new' and name in ('setun-f32','q4-f32'):
                assert meta['archived_predictions_equal']
            rows[name]=data_rows
            info[name]=meta
            info[name]['pairs']=pairs(data_rows)
            info[name]['denominators']=collections.Counter(r['cohort'] for r in data_rows)
            assert collections.Counter(r['cohort'] for r in data_rows if r['correct'])==meta['groups']
        assert len(rows)==11
        assert len(set(m['tasks'] for m in info.values()))==1
        effects={}
        for family in ['q4','setun']:
            effects[family]=diff(rows[family+'-d0-512-f32'],rows[family+'-d4-512-f32'])
        summary[panel]=dict(arms=info,polynomial_vs_matched_softmax=effects)
    literals=read(root/'literals.json')
    assert len(literals)==16
    for case in literals.values():
        assert set(case['results'])=={'setun-f32',*pilots}
    return dict(arms=pilots,panels=summary,repairs=read(scores/'repairs.json'),literals=literals,
                calibration={k:v for k,v in read(data/'scales.json').items() if k!='scales'},
                logit_tests=read(root/'logits.json'),kernels=read(root/'ablation.json'),
                field=read(root/'field.json'))

def check_swap(control,trial,scale=False,wire=False):
    """Audit the routed files, including every port and each occupied BEL."""
    def netlist(path):
        a=read(path/'tang-routed.json')['modules']['top']
        names={bit:(n,i) for n,v in a['netnames'].items() for i,bit in enumerate(v['bits'])}
        logic={}
        sites={}
        for n,c in a['cells'].items():
            conn={p:tuple(names[b] if type(b) is int else b for b in bits)
                  for p,bits in c['connections'].items()}
            logic[n]=(c['type'],c['parameters'],c['port_directions'],conn)
            bel=c['attributes']['NEXTPNR_BEL']
            assert bel not in sites
            sites[bel]=n
        return logic,sites
    before,left=netlist(control)
    after,right=netlist(trial)
    assert before==after, 'logical cell, parameter or pin changed'
    assert left.keys()==right.keys()
    delta={site:(name,right[site]) for site,name in left.items() if right[site]!=name}
    if wire:
        assert not delta
        tool=trial.parent/'deps/prev/oss-cad-suite/bin/nextpnr-himbaechel'
        output=subprocess.check_output([tool,'--device','GW2AR-LV18QN88C8/I7',
            '--vopt','family=GW2A-18C','--run',HERE/'verify_wires.py'],
            cwd=trial,stderr=subprocess.STDOUT,text=True)
        sinks=json.loads(next(line[len("verified sinks "):] for line in output.splitlines()
                              if line.startswith("verified sinks ")))
        return dict(cells=len(before),logic_equal=True,moved=delta,changed_routes_sinks=sinks)
    if scale:
        assert set(delta)=={'X33Y29/LUT4','X20Y24/LUT4'}
        for site,(a,b) in delta.items():
            assert before[a][0]==after[b][0]=='LUT2'
            assert site.replace('LUT','DFF') not in left
        return dict(cells=len(before),logic_equal=True,moved=delta)
    assert set(delta)=={'X50Y44/LUT1','X37Y29/LUT4','X50Y44/DFF1','X37Y29/DFF4'}
    for site,(a,b) in delta.items():
        assert before[a][:3]==after[b][:3]
        if before[a][0]=='DFFR':
            for pin in ('RESET','CLK'):
                assert before[a][3][pin]==after[b][3][pin]
            loc=site.replace('DFF','LUT')
            assert before[a][3]['D']==before[left[loc]][3]['F']
            assert after[b][3]['D']==after[right[loc]][3]['F']
    return dict(cells=len(before),logic_equal=True,moved=delta)

def routing(root):
    result={}
    jobs=[('baseline','prev-base'),('pipe','sta-pipe'),('both','sta-fast'),('both27','sta-27')]
    for glob in ('seed-27-*','tuned-27-*'):
        jobs.extend((d.name,d.name) for d in sorted(root.glob(glob)))
    if (root/'local-27/route.log').exists():
        jobs.append(('local27','local-27'))
    jobs.append(('paired27','pair-27'))
    jobs.append(('timed27','timed-27'))
    jobs.append(('early','early-27'))
    jobs.append(('early_retry','early-retry'))
    jobs.append(('early_scale','early-scale'))
    jobs.append(('early_wire','early-wire'))
    jobs.append(('router2','router2-27'))
    for label,path in jobs:
        route=root/path
        log=(route/'route.log').read_text()
        item={'seed':int(label.split('-')[-1]) if label.startswith(("seed-","tuned-")) else 9,
              'timing_weight':40 if label=='tuned-27-9' else 32,
              'netlist_sha256':sha(route/'tang.json'),
              'resources':{k:int(n) for k,n in re.findall(
            r'\b(LUT4|ALU|DFF|BSRAM|MULT36X36|MULT9X9):\s+(\d+)/',log)}}
        if label in ('early_retry','early_scale','early_wire'):
            item['seed']=3
            assert item['netlist_sha256']==result['early']['netlist_sha256']
            for f in ('clocks.py','pll_sites.py','tang.cst'):
                assert sha(route/f)==sha(root/'early-27'/f)
        elif label.startswith(('seed-','tuned-')) or label in ('local27','paired27','timed27','router2'):
            assert item['netlist_sha256']==result['both27']['netlist_sha256']
            for f in ('clocks.py','pll_sites.py','tang.cst'):
                assert sha(route/f)==sha(root/'sta-27'/f)
            if label in ('local27','paired27'):
                item['placement']=[line for line in log.splitlines() if line.startswith('stream_decode ')]
                assert item['placement'], 'placement hook did not run'
        else:
            for name in ['exp32.v','fp_divsqrt.v','softmax.v','fp32.v']:
                variant={'baseline':'base','pipe':'signedpipe'}.get(label,label)
                if not (root/variant/name).exists():
                    variant=label
                assert sha(root/variant/name)==sha(route/'rtl'/name),(label,name)
        if (route/'timing.json').exists():
            if label=='paired27':
                item['audit']=check_swap(root/'sta-27',route)
            if label=='early_scale':
                item['audit']=check_swap(root/'early-retry',route,True)
            if label=='early_wire':
                item['audit']=check_swap(root/'early-retry',route,wire=True)
            clocks=read(route/'timing.json')['fmax']
            assert sorted(round(c['constraint']) for c in clocks.values())==[54,108,216]
            item['clocks']=clocks
            item['timing_pass']=all(x['achieved']>=x['constraint'] for x in clocks.values())
            for path_info in read(route/'timing.json')['critical_paths']:
                if path_info['from']==path_info['to']=='posedge clk':
                    arcs=path_info['path']
                    item['critical_path']=dict(source=arcs[0]['from']['cell'],sink=arcs[-1]['to']['cell'],
                        delay_ns=sum(a['delay'] for a in arcs),
                        routing_ns=sum(a['delay'] for a in arcs if a['type']=='routing'))
        elif 'ERROR:' in log:
            item['error']=next(line for line in log.splitlines() if 'ERROR:' in line)
        else:
            raise ValueError(f'not yet finished: {route}')
        if (route/'tang.fs').exists():
            assert item['timing_pass']
            item['image_sha256']=sha(route/'tang.fs')
        result[label]=item
    assert result['baseline']['image_sha256']=='8b597c917f1187010e21e97d6048c489b9bb6240b40487a4238a2e3d324d9bd2'
    candidate=result['early_wire']
    assert candidate['image_sha256']=='cbb0821cb622af5e2cccb31e9340e1599af31fc6ac654ca6e3f1ab4c7f5b2dfb'
    archive=HERE/'tang-softmax-27-108-54-216.fs.xz'
    assert lzma.decompress(archive.read_bytes())==(root/'early-wire/tang.fs').read_bytes()
    candidate['archive_sha256']=sha(archive)
    repeat=root/'confirmation/early-wire'
    if (repeat/'tang.fs').exists():
        for name in ['tang.fs','timing.json','tang-routed.json']:
            assert sha(repeat/name)==sha(root/'early-wire'/name),name
        candidate['repeat_build_identical']=True
    return result

def integration(root,i):
    oracle=read(root/'oracle'/f'case{i}'/'oracle.json')
    expected=[(k,d[2],d[3]) for k,d in enumerate(oracle['decode'])]
    assert len(expected)==12
    counts={}
    package=root/'board'
    name='square_'+oracle['task']
    packed=package/'packed'
    mka=packed/'MODEL.MKA'
    for key,value in read(package/'package.json')['files'].items():
        assert sha(package/key)==value
    reference=read(package/'oracles.json')['packed']['cases'][name]
    assert reference['kv_prefill']==oracle['kv_crc32']['512']
    assert reference['kv_decode']==oracle['kv_crc32']['524']
    assert reference['hex']==oracle['hex']
    for variant in ('base','both27','early'):
        folder=root/'integration'/variant/f'case{i}'
        log=(folder/'check.log').read_text()
        for filename in ['fixture.hex','model.words','kv.hex','sizes.hex','out.hex','masks.hex']:
            assert sha(folder/filename)==sha(root/'oracle'/f'case{i}'/filename)
        assert 'PASS first/last tile, decode and KV' in log
        actual=[(int(j),int(t),h) for j,t,h in re.findall(
            r'decode (\d+) token=(\d+) hash=([0-9a-f]{8})',log)]
        assert actual==expected
        out=folder/'checked.tsv'
        program=subprocess.check_output([package/'verify-answer',mka,package/(name+'.tsv'),out],
                text=True,input=' '.join(str(t) for _,t,_ in actual)).strip()
        assert program==oracle['hex'] and out.read_bytes()==(packed/name/'emulator.tsv').read_bytes()
        totals=[{k:int(n) for k,n in re.findall(r'(\w+)=(\d+)',line)}
                for line in log.splitlines() if line.startswith('positions=')]
        assert [x.pop('positions') for x in totals]==[4,512,12]
        counts[variant]=dict(zip(('first4','last4','decode12'),totals))
    assert counts['early']==counts['both27'], 'selector changed latency'
    return dict(cpu_oracle=oracle,rtl=counts,injected_positions=[4,507],
                decode_total_savings_cycles=counts['base']['decode12']['cycles']-counts['both27']['decode12']['cycles'],
                emulator_passed=reference['emulator_passed'],emulator_total=reference['emulator_total'])

def clocks(root):
    bench={}
    for label,path in [('baseline','base'),('divider','radix'),('pipe','signedpipe'),('both','signed'),('both27','slot27'),('early','early')]:
        folder={'baseline':'base','divider':'radix'}.get(label,label)
        log=root/folder/(folder+'-softmax.log')
        lines=(log if log.exists() else root/path/'result.log').read_text()
        results=re.findall(r'Softmax position=(\d+) pair=(\d) clip=(\d): (\d+) cycles, exact',lines)
        assert len(results)==8
        bench[label]=[dict(position=int(t),two_positions=bool(int(b)),clip=bool(int(c)),cycles=int(n))
                      for t,b,c,n in results]
    field={}
    for i,task in enumerate(('sin','sum')):
        folder=root/f'case{i}'
        item=read(folder/'field.json')
        assert item['sequence']==read(root/'logits.json')['tasks'][i]['sequence']
        field[task]=dict(sequence_sha256=item['sequence'],hex=item['code'],score_sha256=sha(folder/'scores.bin'))
        partial=integration(root,i)
        assert partial['cpu_oracle']['sequence']==item['sequence']
        assert partial['cpu_oracle']['hex']==item['code']
        field[task]['integration']=partial
        for label,name in [('divider','radix'),('pipe','signedpipe'),('both','signed'),('both27','slot27'),('early','early')]:
            slug='radix' if label=='divider' else label
            log=folder/(slug+'-replay.log')
            lines=(log if log.exists() else folder/(name+'.log')).read_text()
            phases=re.findall(r'PASS phase=(\d) words=(\d+) base=(\d+) candidate=(\d+)',lines)
            assert [r[0] for r in phases]==['1','0'],(task,label)
            field[task][label]={}
            for phase,count,base,candidate in phases:
                assert int(count)==(5253120 if phase=='1' else 248880)
                assert int(base)==(374835200 if phase=='1' else 20045640)
                # Only replace the softmax component of the earlier board run.
                # The SRAM fixture models stalls, not actual SDRAM timings.
                old=([13.868017,13.867989] if phase=='1' else [65.685785,65.685687])[i]
                projected=old-(int(base)-int(candidate))/(108000000 if phase=='1' else 1296000)
                unit='s_per_512' if phase=='1' else 'ms_per_token'
                field[task][label]['prefill' if phase=='1' else 'decode']=dict(words=int(count),
                    before=int(base),after=int(candidate),speedup=int(base)/int(candidate),
                    projection=projected,unit=unit,previous_board=old)
        assert field[task]['early']==field[task]['both27']
        for variant in ('base','both27','early'):
            expected=20045640 if variant=='base' else field[task]['both27']['decode']['after']
            assert partial['rtl'][variant]['decode12']['softmax']==expected
    check={}
    for variant in ('both','both27','early'):
        path=root/variant
        arithmetic=(path/(variant+'-arithmetic.log')).read_text().splitlines()[0]
        assert arithmetic.startswith('PASS 8192 DIV/SQRT and 4096 EXP')
        silu=(path/(variant+'-silu.log')).read_text()
        assert silu.count(', exact')>=4
        check[variant]=dict(arithmetic=arithmetic,silu_exact=silu.count(', exact'))
    assert (root/'early/early-operands.log').read_text().startswith('PASS 16384 operand conversions')
    check['early']['operand_conversions']=16384
    info=read(root/'image.txt')
    info['image_sha256']=sha(root/'model.tng')
    image=(root/'model.tng').read_bytes()
    model=(root/'models/half-06144.mka').read_bytes()
    assert struct.unpack_from('<I',image,28)[0]==zlib.crc32(model)
    assert f'{zlib.crc32(image):08x}'==info['image_crc32']=='613ee11e'
    assert hashlib.sha256(model).hexdigest()==info['model_sha256']
    return dict(microbench=bench,replay=field,route=routing(root),tng=info,checks=check,
                measurements='RTL differential replay; board times projected by replacing only softmax')

if __name__=="__main__":
    ap=argparse.ArgumentParser()
    ap.add_argument("build",type=Path)
    ap.add_argument("--hardware",action="store_true")
    args=ap.parse_args()
    if args.hardware:
        write(HERE/"hardware.json",clocks(args.build.resolve()))
    else:
        write(HERE/"results.json",results(args.build.resolve()))
