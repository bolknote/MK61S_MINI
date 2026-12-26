"""Use the pin-level memory bench with the same controller and a different physical clock."""
import argparse
from math import gcd
from unittest.mock import patch

from prepare import ROOT, ROW
from build_host import one
import integration


def simulate(feedback=25, *, mixed=True):
    # Keep the 252 MHz design's mode register and refresh schedule. Only
    # change periods of the free-running testbench clocks, in exact ratios.
    dsp = 9*feedback
    periods = (dsp//gcd(dsp, 108), 4*108//gcd(dsp, 108), 108//gcd(dsp, 108))
    assert periods[0]*108 == periods[1]*dsp/4 == periods[2]*dsp

    def clocks(tb, *, dsp_mhz):
        assert dsp == dsp_mhz
        tb = one(tb, '#10 clk=~clk;', f'#{periods[0]} clk=~clk;')
        tb = one(tb, '#20 dram_clk=~dram_clk;', f'#{periods[1]} dram_clk=~dram_clk;')
        return one(tb, '#5 dsp=~dsp;', f'#{periods[2]} dsp=~dsp;')

    period = integration.memory_clock
    limit = integration.refresh_limit
    with patch.dict(integration.HALF_PERIODS, {dsp: periods}), \
            patch.object(integration, 'bench_clocks', clocks), \
            patch.object(integration, 'memory_clock', lambda tb, _: period(tb, 252)), \
            patch.object(integration, 'refresh_limit', lambda _: limit(252)):
        integration.simulate(ROOT, ROOT/ROW, full=False, dram=True, phase=7 if mixed else 9,
                             mixed=mixed, dsp_mhz=dsp)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('feedback', type=int, choices=range(24, 29))
    parser.add_argument('--edges', action='store_true', help='Check first/last positions and decode')
    args = parser.parse_args()
    simulate(args.feedback, mixed=not args.edges)
