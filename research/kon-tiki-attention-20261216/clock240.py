"""Generate an isolated 108/60/240 MHz version of the early-read TNG6 engine."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
from build_host import one
import map_pipeline

BASE = 'kv-flow-block-early'
FAST = BASE + '-240'


def bench_clocks(tb, *, readback=False):
    # Exact half-period ratios, with elapsed time counted in 108 MHz cycles.
    tb = one(tb,'#10 clk=~clk;', '#20 clk=~clk;')
    tb = one(tb,'#20 dram_clk=~dram_clk;', '#36 dram_clk=~dram_clk;')
    if readback:
        return one(tb,'max_gap>692','max_gap>764')
    return one(tb,'#5 dsp=~dsp;', '#9 dsp=~dsp;')


def memory_clock(tb):
    return one(tb,'.CLOCK_HZ(54000000)', '.CLOCK_HZ(60000000)')


def prepare(root):
    source, dest = root/BASE, root/FAST
    shutil.copytree(source, dest, dirs_exist_ok=True)
    top = dest/'tang_top.v'
    rtl = top.read_text()
    # 27 * 80/9 exceeds the six-bit feedback range. Feed the second PLL
    # from the locked 108 MHz fabric clock: PFD 12, VCO 960, out 240, D 60.
    start = rtl.index('        localparam INPUT_DIVIDE = DSP_CLOCK_HZ')
    stop = rtl.index(';', rtl.index('localparam FEEDBACK =', start)) + 1
    rtl = rtl[:start] + '''        localparam INPUT_DIVIDE = 8;
        localparam FEEDBACK = 19;''' + rtl[stop:]
    rtl = one(rtl, '.FCLKIN("27"), .IDIV_SEL(INPUT_DIVIDE)', '.FCLKIN("108"), .IDIV_SEL(INPUT_DIVIDE)')
    rtl = one(rtl, '.CLKIN(clock27), .CLKOUT(fast_clk)', '.CLKIN(clk), .CLKOUT(fast_clk)')
    rtl = one(rtl, ".LOCK(dsp_locked), .RESET(1'b0)", ".LOCK(dsp_locked), .RESET(~locked)")
    top.write_text(rtl)
    script = dest/'build.py'
    s = script.read_text()
    s = one(s, 'choices=(162, 189, 198, 216, 243, 252, 270)', 'choices=(240,)')
    s = one(s, 'args = parser.parse_args()', '''args = parser.parse_args()
    if (args.clock, args.dsp_clock, args.sdram_from_dsp, args.dsp_sdram_divider) != (108, 240, True, 4):
        parser.error("this PLL cascade requires 108/60/240")''')
    s = one(s, 'dsp_clock == 54 * dsp_sdram_divider', 'dsp_clock == 60 * dsp_sdram_divider')
    s = one(s, 'dsp_clock == 216', 'dsp_clock == 240')
    script.write_text(s.replace('batched_54', 'batched_60'))


def build(root,seed):
    import clock_route
    try:
        map_pipeline.build(root, FAST, seed, 16, dsp_mhz=240)
    except subprocess.CalledProcessError:
        # Only the known first-pass transport violation has a routing fix.
        d = root/clock_route.BASE
        if seed!=clock_route.SEED or not (d/'timing.json').exists():
            raise
        clocks = json.loads((d/'timing.json').read_bytes())['fmax']
        violations = {k for k,v in clocks.items() if v['achieved']<v['constraint']}
        errors = [line for line in (d/'route.log').read_text().splitlines() if line.startswith('ERROR:')]
        if violations!={'clk'} or len(errors)!=1 or 'Max frequency' not in errors[0]:
            raise
        clock_route.close(root)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=Path)
    parser.add_argument('--seed', type=int, default=9)
    parser.add_argument('--prepare-only', action='store_true')
    args = parser.parse_args()
    root = args.build.resolve()
    prepare(root)
    if not args.prepare_only:
        build(root,args.seed)
