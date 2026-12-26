"""Reproduce the measured bitstream with the original 252 MHz synthesis constraints."""
import json
import subprocess

from prepare import ROOT, ROW, HERE, generate
from build_host import sha
import divider
import image
import map_pipeline


def build():
    expected = json.loads((HERE/'results.json').read_bytes())['image']
    seed = 13
    directory = ROOT / f'route-map-{ROW}-c16-{seed}'
    if not (ROOT/ROW).exists():
        generate()
    if not directory.exists():
        try:
            map_pipeline.build(ROOT, ROW, seed, cuts=16, dsp_mhz=252)
        except subprocess.CalledProcessError:
            # A failed timing target still produces the complete placed design.
            # Accept only the known path violation on the exact archived layout.
            messages = (directory/'route.log').read_text().splitlines()
            errors = [line for line in messages if line.startswith('ERROR:')]
            if len(errors) != 1 or 'Max frequency' not in errors[0] or 'commands.read_clk' not in errors[0]:
                raise
    assert sha(directory/'tang.json') == expected['netlist']
    assert sha(directory/'tang-routed.json') == expected['source']
    assert image.details(directory) == expected['original_sta']
    output = ROOT.parent / HERE.name / 'repack'
    output.parent.mkdir(exist_ok=True)
    divider.build(directory, output, expected['bits']['dsp']['FDIV'])
    assert json.loads((output/'image.json').read_bytes()) == expected
    assert sha(output/'board.fs') == expected['fpga']
    print('PASS', output/'board.fs', expected['fpga'])


if __name__ == '__main__':
    build()
