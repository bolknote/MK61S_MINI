"""Reconcile local build artifacts and three independent SRAM uploads with the CPU."""
import argparse
import json
import lzma
from pathlib import Path

from check import HERE, PREVIOUS, base, verify


def read(path):
    return json.loads(path.read_bytes())


def compare_divider(folder, info):
    source = base.OLD.name
    work = HERE.parents[1] / '.build'
    routed = work/source/'route-map-kv-flow-block-row20-c16-13'
    initial = read(routed/'image.json')
    assert base.digest((routed/'tang-routed.json').read_bytes()) == info['source'] == initial['routed']
    assert base.digest((routed/'board.fs').read_bytes()) == initial['fpga']
    old = read(routed/'tang-routed.json')
    pll = old['modules']['top']['cells']['separate_dsp.fast_pll']['parameters']
    assert int(pll['FBDIV_SEL'], 2) == 27
    pll['FBDIV_SEL'] = f"{info['bits']['dsp']['FDIV']-1:032b}"
    assert old == read(folder/'design.json')
    assert base.digest((folder/'design.json').read_bytes()) == info['routed']
    trial = read(work/PREVIOUS.name/'row20-13/trial.json')
    assert trial['fpga'] == initial['fpga'] and not trial.get('cases')
    return dict(fpga=initial['fpga'], routed=initial['routed'], bits=initial['bits'],
                trial=trial)


def collect(folder, label, destination):
    work = HERE.parents[1] / '.build'
    board = work / base.OLD.name / 'board'
    logdir = work / PREVIOUS.name
    info = read(folder/'image.json')
    archive = (work/HERE.name/(label+'-archive')/'board.fs.xz').read_bytes()
    assert lzma.decompress(archive) == (folder/'board.fs').read_bytes()
    oracle = read(board/'oracles.json')['packed']['cases']
    emulator = {k: (board/'packed'/k/'emulator.tsv').read_bytes() for k in base.CASES}
    runs = []
    for suffix in ('', '-repeat', '-archive'):
        path = logdir / (label+suffix)
        log = (path/'jtag.log').read_text()
        assert 'write to ram' in log and 'Load SRAM' in log and log.strip().endswith('DONE')
        runs.append(read(path/'trial.json'))
        for key in base.CASES:
            assert (path/(key+'-emulator.tsv')).read_bytes() == emulator[key]
            row = runs[-1]['cases'][key]
            for field in ('prefill_hashes', 'decode', 'kv_prefill', 'kv_decode', 'hex'):
                assert row[field] == oracle[key][field]
    payload = dict(image=info, archive_sha256=base.digest(archive), runs=runs,
                   prompts={k: oracle[k]['prompt_ids'] for k in base.CASES},
                   emulator={k: v.decode() for k, v in emulator.items()})
    payload['diagnostic'] = compare_divider(folder, info)
    raw = lzma.compress(json.dumps(payload, sort_keys=True, separators=(',', ':')).encode())
    report = verify(raw, archive)
    destination.mkdir(exist_ok=True)
    (destination/'row20.fs.xz').write_bytes(archive)
    (destination/'traces.json.xz').write_bytes(raw)
    (destination/'results.json').write_text(json.dumps(report, indent=2)+'\n')
    print(report['checks'], report['mean'], report['prefill_cycles'])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder', type=Path)
    parser.add_argument('label')
    parser.add_argument('--destination', type=Path, default=HERE)
    args = parser.parse_args()
    collect(args.folder, args.label, args.destination)
