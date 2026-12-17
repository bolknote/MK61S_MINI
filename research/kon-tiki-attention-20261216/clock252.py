"""Build the four-lane TNG6 design with two independently driven rPLLs."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess

from build_host import one
from clock240 import BASE
import clock252_route
import map_pipeline

FAST = clock252_route.VARIANT


def prepare(root):
    # The original top already has the exact 27 * 28 / 3 PLL setting.
    # Enable the area-optimized mapping and the fixed PLL sites at 63 MHz.
    dest = root/FAST
    shutil.copytree(root/BASE, dest, dirs_exist_ok=True)
    script = dest/'build.py'
    s = script.read_text()
    s = one(s, 'dsp_clock == 54 * dsp_sdram_divider', 'dsp_clock == 63 * dsp_sdram_divider')
    s = one(s, 'dsp_clock == 216', 'dsp_clock == 252')
    # Each four-input popcount has three output bits, each a single LUT4.
    # Map those 16 counters before the vendor ALU pass. Keep hard carries
    # for the two six-bit totals and the final signed subtraction.
    wide = 't:$alu a:src=*one_trit_dot32.v* %i r:Y_WIDTH>=6 %i'
    s = one(s, "a:src=*dot_cdc.v* %d; '",
            f"""a:src=*dot_cdc.v* %d {wide} %d; select -assert-count 3 {wide}; '
                     'select -set pop4 t:$macc* a:src=*one_trit_dot32.v* %i; '
                     'select -assert-count 16 @pop4; '
                     'select -set existing_alu t:$alu; maccmap @pop4; '
                     'select -set count_alu t:$alu @existing_alu %d; '
                     'select -assert-count 16 @count_alu; '
                     'techmap -map +/techmap.v @count_alu; '""")
    script.write_text(s.replace('batched_54', 'batched_63'))


def build(root, seed):
    try:
        map_pipeline.build(root, FAST, seed, 16, dsp_mhz=252)
    except subprocess.CalledProcessError:
        # Only apply the physical edit to its original placement. Synthesis,
        # routing or packing errors must never be treated as timing failures.
        d = root/clock252_route.BASE
        if seed != clock252_route.SEED or not (d/'timing.json').exists():
            raise
        clocks = json.loads((d/'timing.json').read_bytes())['fmax']
        violations = {k for k, v in clocks.items() if v['achieved'] < v['constraint']}
        errors = [s for s in (d/'route.log').read_text().splitlines() if s.startswith('ERROR:')]
        if violations != {'clk', 'separate_dsp.dot.commands.read_clk'} or len(errors) != 2:
            raise
        if not all('Max frequency' in line for line in errors):
            raise
        clock252_route.close(root)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=Path)
    parser.add_argument('--seed', type=int, default=clock252_route.SEED)
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    root = args.build.resolve()
    prepare(root)
    if not args.prepare_only:
        build(root, args.seed)
