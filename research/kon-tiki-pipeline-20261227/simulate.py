"""Use the placed design's clock ratios while retaining its 63 MHz SDRAM parameters."""
import argparse
import json
from unittest.mock import patch

from design import HERE, ROOT
import integration
from memory_test import simulate


def test(variant, feedback, mixed):
    if feedback != 24:
        import memory_test
        memory_test.ROW = variant
        simulate(feedback, mixed=mixed)
        return
    # The original 216 MHz test uses a different memory controller. Keep
    # 252 MHz settings for refresh and CAS, but use the 216 MHz clocks.
    with patch.object(integration, 'bench_clocks', lambda tb, **kw: tb), \
         patch.object(integration, 'family_name', lambda name, hz: name+'-216-fixed'):
        integration.simulate(ROOT, ROOT/variant, full=False, dram=True, phase=7 if mixed else 9,
                             mixed=mixed, dsp_mhz=252)


if __name__ == '__main__':
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument('--edges', action='store_true')
    args.add_argument('--variant')
    args.add_argument('--feedback', type=int, choices=range(24, 29))
    opt = args.parse_args()
    variant = opt.variant or json.loads((HERE/'placement.json').read_bytes())['variant']
    feedback = opt.feedback or json.loads((HERE/'results.json').read_bytes())['image']['bits']['dsp']['FDIV']
    test(variant, feedback, mixed=not opt.edges)
