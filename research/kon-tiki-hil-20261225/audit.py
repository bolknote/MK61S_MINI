"""Offline checks. Reads board transcripts only, never opens USB."""
import statistics
from prepare import *
HERE=Path(__file__).resolve().parent
def mean(rows):
    a=statistics.mean(r['prefill_s'] for r in rows)
    b=statistics.mean(r['decode_ms'] for r in rows)
    return dict(prefill_s=a,decode_ms=b,tokens_s=1000/b,total_s=a+.012*b)
def compare(ref,observed):
    assert observed['prefill_hashes']==ref['prefill_hashes']
    assert observed['decode']==ref['decode']
    assert observed['kv_prefill']==ref['kv_prefill'] and observed['kv_decode']==ref['kv_decode']
    assert observed['hex']==ref['hex'] and observed['emulator_passed']==ref['emulator_passed']
def main():
    seal=read(B/'verified.json')
    ref=read(BOARD/'oracles.json')['packed']
    profiles={}
    log={}
    totals=dict(trials=0,hashes=0,kv_crc=0,tokens=0,emulator_inputs=0)
    def count(n,k):
        totals['trials']+=1
        totals['hashes']+=n+k
        totals['tokens']+=k
        totals['kv_crc']+=20
        totals['emulator_inputs']+=64
    for folder in ('216','240','240-repeat'):
        path=B/folder
        test=read(path/'profile.json')
        rate=folder.split('-')[0]
        assert test['fpga']==seal['profiles'][rate]['bit'] and test['serial']==SER
        assert test['model']==ref['model_sha256']==seal['model']
        assert 'write to ram' in (path/'jtag.log').read_text() and 'DONE' in (path/'jtag.log').read_text()
        assert test['cases'].keys()==ref['cases'].keys()
        rows=[]
        for name,c in test['cases'].items():
            compare(ref['cases'][name],c)
            assert (path/(name+'-emulator.tsv')).read_bytes()==(BOARD/'packed'/name/'emulator.tsv').read_bytes()
            count(512,12)
            rows.append(dict(case=name,hex=c['hex'],emulator=c['emulator_passed'],counters=c['counters'],
                prefill_s=c['counters']['prefill']['total']/108e6,decode_ms=c['counters']['decode']['total']/108e3/12))
        log[folder]=dict(sha=sha((path/'profile.json').read_bytes()),results=rows,average=mean(rows))
        profiles.setdefault(rate,[]).extend(rows)
    means={k:mean(r)for k,r in profiles.items()}
    for k,m in means.items():print(k,m)
    diff={k:100*(1-means['240'][k]/means['216'][k])for k in ('prefill_s','decode_ms','total_s')}
    print('time saved %',diff)
    probe=read(B/'252-probe/report.json')
    assert probe['fpga']==seal['profiles']['252']['bit'] and len(probe['traces'])==8
    assert probe['crc32']=='0x613ee11e'
    assert all(r['got'][0]!=r['expected'][0] and not any(r['layer_ok']) for r in probe['traces'])
    assert len({r['got'][0]for r in probe['traces']})==8
    models={}
    for k,mka in PROFILES_MKA.items():
        path=B/'board-models'/(k+'.json')
        row=read(path)
        root=B/('oracle-'+k)
        o=read(root/'oracle.json')
        assert row['serial']==SER and row['fpga']==seal['profiles']['240']['bit']
        assert row['model']==o['model']==sha(mka.read_bytes())
        raw=(root/'model.tng').read_bytes()
        assert sha(raw)==o['image']==row['image'] and o['crc']==row['crc']==f'{zlib.crc32(raw):08x}'
        assert row['cases'].keys()==o['cases'].keys()==cases().keys()
        outcomes={}
        for name,run in row['cases'].items():
            target=o['cases'][name]
            assert target['hashes']==run['hashes']
            assert [v[:4] for v in target['decode']]==run['decode']
            assert target['kv']==run['kv'] and len(run['kv'][0])==len(run['kv'][1])==10
            assert run['evaluation']==target['evaluation'] and len(run['evaluation']['results'])==64
            assert len(run['decode'])==12
            count(len(run['hashes']),len(run['decode']))
            outcomes[name]=dict(task=target['task'],angle=target['angle'],positions=len(run['hashes']),
                prefill_s=run['prefill_s'],decode_ms=run['decode_ms'],hex=run['evaluation']['hex'],
                passed=run['evaluation']['passed'],tokens=[r[2]for r in run['decode']],counters=run['counters'],
                controls_sha=sha(json.dumps([run[r] for r in ('hashes','decode','kv','evaluation')],separators=(',',':')).encode()))
        models[k]=dict(model=row['model'],image=row['image'],crc=row['crc'],trace_sha=sha(path.read_bytes()),
                      oracle_sha=sha((root/'oracle.json').read_bytes()),outcomes=outcomes)
    print(totals)
    math=read(B/'math.json')
    for k,problems in math.items():
        for key,d in problems.items():assert d['fp64']==models[k]['outcomes'][key]['hex']
    assert math['contrast']['grid_size']['first_different_id']==4
    assert math['contrast']['grid_size']['fp32']==math['contrast']['grid_size']['training']=='62 69 12 50'
    save(HERE/'results.json',dict(verified=seal,hardware=log,mean=means,time_saved_percent=diff,
        diagnostic_252=probe,models=models,checks=totals,host_exp_precision=math,
        scope='Tang only, counters at 108 MHz, not end-to-end',last_model='base',last_rate=240))
if __name__=='__main__':main()
