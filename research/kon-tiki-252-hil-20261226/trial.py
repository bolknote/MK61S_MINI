"""Reproduce the 252 MHz fault and qualify a packed TNG6 design on the same board."""
import argparse
import json
from pathlib import Path
import random
import struct
import subprocess
import sys
import time
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE.parent/'kon-tiki-hil-20261225'))
import hardware as h
import host

WORK = ROOT/'.build'/HERE.name
CASES = h.read(h.BOARD/'oracles.json')['packed']['cases']
IMAGE = (h.D/'model.tng').read_bytes()
assert zlib.crc32(IMAGE) == 0x613ee11e


def vectors(link, n):
    rng = random.Random(252)
    pairs = [(0, [-128]*8), (0xffffffff, [127]*8), (0x88888888, [127]*8)]
    pairs.extend((rng.getrandbits(32), [rng.randrange(-128,128) for i in range(8)])
                 for _ in range(n))
    errors = []
    for w, x in pairs:
        v = link.call(host.DOT, data=struct.pack('<I8b', w, *x))[0]
        expected = sum((((w >> (4*j)) & 15)-8)*y for j,y in enumerate(x)) & 0xffffffff
        if v != expected:
            errors.append([w,x,expected,v])
    print('dot errors',len(errors),'/',len(pairs),errors[:2],flush=True)
    return dict(count=len(pairs),errors=errors)


def prefix(link, out, record, widths, dump):
    record['prefix'] = []
    if not widths:
        return True
    ref = CASES['square_sin']
    words = [int(x,16) for x in (h.D/'oracle/case0/kv.hex').read_bytes().split()]
    assert len(words) == 524*128*10
    kv = struct.pack('<%dI' % len(words), *words)
    def crc(i,n):
        return zlib.crc32(kv[524*512*i:524*512*i+512*n])
    assert [f'{crc(i,524):08x}' for i in range(10)] == ref['kv_decode']
    for idx,n in enumerate(widths):
        assert link.call(host.RESET)[0] == 0
        packed, hashes, cycles = link.prefill(ref['prompt_ids'][:n])
        assert packed >> 16 == n
        got = ['%08x' % a for a in hashes]
        checks = [link.call(host.CRC,0x220000+i*0x80000,struct.pack('<I',512*n))[0] for i in range(10)]
        ok = [int(c == crc(i,n)) for i,c in enumerate(checks)]
        row = dict(n=n,expected=ref['prefill_hashes'][:n],got=got,cycles=cycles,
                   kv=checks,layer_ok=ok,profile=link.profile())
        if idx < dump:
            raw = [link.call(host.GET,0x220000+4*i)[0] for i in range(128)]
            diff = [[i, '%08x'%w, '%08x'%v] for i,(w,v) in enumerate(zip(words,raw)) if w != v]
            row.update(kv0_diff=diff,kv0_readback_equal_crc=zlib.crc32(struct.pack('<128I',*raw)) == crc(0,1))
            print('K/V wrong words',sum(t[0]<64 for t in diff),sum(t[0]>=64 for t in diff),diff[:4],flush=True)
        record['prefix'].append(row)
        print(n,got,'layers',''.join(map(str,ok)),cycles,flush=True)
        h.save(out/'trial.json',record)
    return all(r['got']==r['expected'] and all(r['layer_ok']) for r in record['prefix'])


def parse_widths(value):
    if any(c not in '1234' for c in value):
        raise argparse.ArgumentTypeError('Expected a sequence of packet widths 1 to 4')
    return [int(c) for c in value]


def trial(args):
    out = WORK/args.label
    assert out.resolve().parent == WORK.resolve()
    seal = h.verify()
    fs = args.image.resolve()
    assert fs.stat().st_size == 7261512 and h.sha(fs.read_bytes()) == args.sha
    assert h.sha(IMAGE) == seal['image']
    port = h.bp.port_for(h.SER)
    assert port == '/dev/cu.usbserial-'+h.SER+'1'
    out.mkdir()
    record = dict(fpga=args.sha,serial=h.SER,model=seal['model'],image=seal['image'])
    h.save(out/'trial.json',record)
    print('SRAM',fs,port,flush=True)
    cmd=[str(h.LOADER),'-b','tangnano20k','--usb-serial-num',h.SER,'--write-sram',str(fs)]
    with (out/'jtag.log').open('wb') as log:
        subprocess.run(cmd,stdout=log,stderr=subprocess.STDOUT,check=True,timeout=40)
    time.sleep(.65)
    assert h.bp.port_for(h.SER)==port
    with host.connect(port) as link:
        h.identify(link)
        if args.dots:
            record['dot']=vectors(link,args.dots)
            h.save(out/'trial.json',record)
        if not args.widths and not args.full and not args.stages and not args.walk:
            return
        h.put(link,IMAGE)
        try:
            if args.walk:
                from stages import walking
                record['walk']=walking(link,IMAGE)
                h.save(out/'trial.json',record)
            if args.stages:
                from stages import capture
                record['stages']=capture(link,IMAGE,CASES['square_sin']['prompt_ids'],args.stages)
                h.save(out/'trial.json',record)
            ok = prefix(link, out, record, args.widths, args.dump)
            if args.full:
                assert ok and not record.get('dot',{}).get('errors')
                assert not record.get('walk',{}).get('diff')
                record['cases'] = cases = {}
                for name,ref in CASES.items():
                    cases[name]=h.bp.run(link,h.BOARD,name,ref,out,4)
                    h.save(out/'trial.json',record)
                pre,dec=[sum(v['counters'][k]['total'] for v in cases.values()) for k in ('prefill','decode')]
                hz = len(cases)*108_000_000
                record.update(prefill_s=pre/hz,decode_ms=dec*1000/(hz*12),total_s=(pre+dec)/hz)
            link.verify(0,IMAGE)
        finally:
            assert link.call(host.RESET)[0] == 0
    record['crc_after'] = f'{zlib.crc32(IMAGE):08x}'
    h.save(out/'trial.json', record)
    if args.full:
        print('FULL PASS', record['prefill_s'], record['decode_ms'], flush=True)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('label')
    p.add_argument('image',type=Path)
    p.add_argument('sha')
    p.add_argument('--widths', default='1144', type=parse_widths,
                   help='Cold prefix packet widths. Use an empty string to skip the probe.')
    p.add_argument('--dots',type=int,default=128)
    p.add_argument('--dump',type=int,default=2)
    p.add_argument('--walk',action='store_true')
    p.add_argument('--stages',type=int,choices=(1,2,3,4))
    p.add_argument('--full',action='store_true')
    args = p.parse_args()
    WORK.mkdir(exist_ok=True,parents=True)
    h.B.mkdir(exist_ok=True,parents=True)
    with h.lock():
        trial(args)
