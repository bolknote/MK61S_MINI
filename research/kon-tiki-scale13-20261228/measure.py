"""Run the 512+12 Tang SRAM experiment. Stop on any mismatch with the DIV15 control."""
import argparse
import hashlib
import json
import lzma
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parents[1]
TRIAL = HERE.parent/'kon-tiki-252-hil-20261226'
KV32 = HERE.parent/'kon-tiki-kv32-20261227'
CONTROL = HERE.parent/'kon-tiki-attention15-20261228'
WORK = PROJECT/'.build'/'kon-tiki-pipeline-20261227'


def run(script, *args):
    subprocess.run([sys.executable, '-B', script, *args], cwd=PROJECT, check=True)


def read(path):
    return json.loads(path.read_bytes())


def check_one(label, sha, expected):
    folder = PROJECT/'.build'/TRIAL.name/label
    trial = read(folder/'trial.json')
    assert trial['serial'] == expected['serial'] == '2025030317'
    assert trial['fpga'] == sha and trial['crc_after'] == '613ee11e'
    assert trial['image'] == expected['image'] and trial['model'] == expected['model']
    assert trial['cases'].keys() == expected['cases'].keys()
    for name, result in trial['cases'].items():
        assert result == dict(expected['cases'][name], counters=result['counters'])
        print(label, name, result['counters']['prefill']['total']/108e6, result['hex'], flush=True)


def checked_image(folder, sha, clocks):
    if folder == HERE:
        report = read(HERE/'results.json')
        image = report['image']
        packed = (HERE/'prefill.fs.xz').read_bytes()
        assert hashlib.sha256(packed).hexdigest() == report['archive_sha256']
        raw = lzma.decompress(packed)
    else:
        image = read(folder/'image.json')
        raw = (folder/'board.fs').read_bytes()
    assert hashlib.sha256(raw).hexdigest() == sha == image['fpga']
    assert image['period_ok'] and image['original_sta']['passed']
    assert image['clocks'] == clocks
    assert image['source'] == read(HERE/'placement.json')['final_sha256']
    return raw


def measure(folder, label, sha):
    assert label and label.replace('-', '').isalnum()
    control = json.loads(lzma.decompress((CONTROL/'traces.json.xz').read_bytes()))
    raw = checked_image(folder, sha, control['image']['clocks'])
    dest = WORK/(label+'-archive')
    dest.mkdir(parents=True)
    xz = dest/'board.fs.xz'
    xz.write_bytes(lzma.compress(raw))
    replica = dest/'board.fs'
    replica.write_bytes(lzma.decompress(xz.read_bytes()))
    assert replica.read_bytes() == raw
    bitfile = replica if folder == HERE else folder/'board.fs'
    for i, suffix in enumerate(('', '-repeat', '-archive')):
        args = ['--widths','44123414','--walk','--stages','1','--dots','512','--dump','2'] if i == 0 else [
            '--widths','','--dots','0']
        run(TRIAL/'trial.py',label+suffix,replica if i == 2 else bitfile,sha,*args,'--full')
        check_one(label+suffix,sha,control['runs'][i])
    run(KV32/'stress.py', dest/'stress.json')
    run(HERE.parent/'kon-tiki-divider-20261227'/'isolate.py', dest/'probe.json')
    run(KV32/'verifykv.py','--probe',dest/'probe.json')
    run(KV32/'capture.py',dest/'capture.json')
    run(KV32/'diagnostics.py',dest/'capture.json')
    print('PASS', label, sha, dest, flush=True)


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('Assertions are required')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder', type=Path, help='build directory or this experiment directory for the archived image')
    parser.add_argument('label')
    parser.add_argument('sha')
    args = parser.parse_args()
    measure(args.folder.resolve(),args.label,args.sha)
