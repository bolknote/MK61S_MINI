"""Recheck the original place-and-route files and board transcripts, offline."""
import json
import lzma
from pathlib import Path
import subprocess
import sys

from audit import verify
import close
import clock_results as cr

HERE = close.HERE
WORK = HERE.parents[1]/'.build'/HERE.name
sys.path.insert(0, str(HERE.parent/'kon-tiki-hil-20261225'))
import hardware as h


def isolate(folder, trial, *, count=0, pll=None, divider=None):
    """Prove that a diagnostic image only touched its stated routes or PLL."""
    src = h.read(h.D/close.BASE/'tang-routed.json')
    dst = h.read(WORK/folder/'design.json')
    top = src['modules']['top']
    if pll:
        top['cells'][pll]['parameters']['FBDIV_SEL'] = f'{divider-1:032b}'
    for name in sorted(close.PATCH)[:count]:
        a = top['netnames'][name]['attributes']
        b = dst['modules']['top']['netnames'][name]['attributes']
        old = set(a['ROUTING'].split(';')[1::3])
        new = set(b['ROUTING'].split(';')[1::3])
        assert old-new == set(close.PATCH[name]['remove'])
        assert new-old == set(close.PATCH[name]['add'])
        a['ROUTING'] = b['ROUTING']
    assert src == dst
    assert cr.sha(WORK/folder/'design.fs') == trial['fpga']


def collect():
    seal = h.verify()
    assert cr.sha(h.D/close.BASE/'tang.fs') == seal['profiles'][252]['bit']
    assert cr.sha(h.D/close.OUT/'tang.fs') == close.FPGA
    subprocess.run([h.LOADER.parent/'nextpnr-himbaechel', '--device', 'GW2AR-LV18QN88C8/I7',
                    '--vopt', 'family=GW2A-18C', '--run', HERE/'branches.py'],
                   cwd=h.D/close.OUT, check=True)
    bits = cr.image(h.D, close.OUT, 252, archive_dir=HERE)
    bits['route_report']['wires'] = cr.check_wires(h.D, close)
    runs = {}
    refs = h.read(h.BOARD/'oracles.json')['packed']['cases']
    for label in ('original', 'trace240', 'trace252', 'walk252', 'lower216', 'slow81',
                  'twobits', 'fivebits', 'fivebits-repeat', 'control',
                  'routed', 'routed-repeat', 'routed-final'):
        path = WORK/label
        log = (path/'jtag.log').read_text()
        assert 'write to ram' in log and 'Load SRAM' in log and log.strip().endswith('DONE')
        row = runs[label] = h.read(path/'trial.json')
        assert row['serial'] == seal['serial'] and row['crc_after'] == '613ee11e'
        assert row['model'] == seal['model'] and row['image'] == seal['image']
        for name, raw in row.get('cases', {}).items():
            for key, value in raw.items():
                if key != 'counters':
                    assert refs[name][key] == value, (label, name, key)
            assert (path/(name+'-emulator.tsv')).read_bytes() == (
                h.BOARD/'packed'/name/'emulator.tsv').read_bytes()
    isolate('core81', runs['slow81'], pll='pll', divider=9)
    isolate('route252-d3-f24', runs['lower216'], pll='separate_dsp.fast_pll', divider=24)
    isolate('pair18', runs['twobits'], count=2)
    isolate('bus18', runs['fivebits'], count=5)
    bits['fpga_measured'] = all(runs[k]['fpga'] == close.FPGA and
                                runs[k]['cases'].keys() == refs.keys()
                                for k in ('routed', 'routed-repeat', 'routed-final'))
    assert bits['fpga_measured']
    return dict(candidate=bits, runs=runs)


if __name__ == '__main__':
    payload = collect()
    raw = lzma.compress(json.dumps(payload, sort_keys=True, separators=(',', ':')).encode())
    report = verify(raw)
    (HERE/'traces.json.xz').write_bytes(raw)
    h.save(HERE/'results.json', report)
    print(report['mean'])
