"""Shorten the SDRAM completion branch without changing the sink or clocks."""
from pathlib import Path
import sys

if 'ctx' in globals():  # nextpnr starts with the routed design as cwd.
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(Path(__file__).resolve().parent))
import kv_route

VARIANT = 'kv-flow-block-early'
BASE = f'route-map-{VARIANT}-c16-3'
OUT = BASE + '-branch'
NET = 'independent_memory.bridge_address_10_LUT3_F_I2[1]'
OLD = ('X14Y27/N830/N131', 'X14Y19/S100/N838', 'X14Y19/S210/S100', 'X14Y19/A6/S210')
PATH = ('X14Y28/N800/Q0', 'X14Y20/N230/N808', 'X14Y19/A6/N231')


def replace_branch(roots, wires, pips):
    # Keep the N130 trunk for the other consumers. Replace only the path to A6.
    assert roots == ['X14Y28/Q0'] and 'X14Y19/A6' in wires
    assert all(pip in pips for pip in OLD)
    assert 'X14Y28/N130/Q0' in pips and 'X14Y27/N270/N131' in pips
    return [pip for pip in pips if pip not in OLD] + list(PATH)


if 'ctx' in globals():
    kv_route.reserve(ctx, STRENGTH_STRONG, base=BASE, target=NET, replace=replace_branch)
elif __name__ == '__main__':
    kv_route.run(Path(sys.argv[1]).resolve(), base=BASE, output=OUT, seed=3,
                 variant=VARIANT, hook=__file__)
