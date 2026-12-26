"""Shorten the Q4 carry output and FP32 control paths for the 252 MHz build."""
from pathlib import Path
import sys

if 'ctx' in globals():
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(Path(__file__).resolve().parent))
import clock_route
import kv_route

SEED = 13
VARIANT = 'kv-flow-block-early-252-trit'
BASE = f'route-map-{VARIANT}-c16-{SEED}'
OUT = BASE + '-fix'

Q4 = 'separate_dsp.dot.dot.dot_DFF_Q_4'
TRIT = 'separate_dsp.dot.one_trit_dot.block32.difference_DFF_Q_2'
BYPASS = '_passthrough_lut$'
MOVED = {
    Q4: ('X19Y25/DFF1', 'X7Y29/DFF1'),
    TRIT: ('X7Y29/DFF1', 'X19Y25/DFF1'),
    Q4+BYPASS: ('X19Y25/LUT1', 'X7Y29/LUT1'),
    TRIT+BYPASS: ('X7Y29/LUT1', 'X19Y25/LUT1'),
}

# Approach the same C6 input directly from the west. Keep the final S202 tap.
CONTROL = {
    'name': 'model.fp_a_DFFE_Q_6_D_LUT4_F_I2[3]',
    'src': 'X31Y33/F6', 'dst': 'X36Y35/C6',
    'remove': ['X30Y33/E800/W101', 'X31Y33/W100/F6', 'X36Y33/S200/W202',
               'X38Y33/W200/E808'],
    'add': ['X31Y33/E100/F6', 'X32Y33/E800/E101', 'X36Y33/S200/E804'],
}


def place(ctx, strength, *, extra_routes=None):
    # Both DFFs are unconditional and share a clock. Move each with its
    # one-input bypass LUT to keep the dedicated local F1 -> XD1 connection.
    for name in (Q4, TRIT):
        reg, lut = ctx.cells[name], ctx.cells[name+BYPASS]
        assert reg.type == 'DFF' and lut.type == 'LUT4'
        assert reg.ports['CLK'].net.name == ctx.cells[Q4].ports['CLK'].net.name
        assert reg.ports['D'].net.name == lut.ports['F'].net.name
        assert lut.ports['I3'].net is not None
    for name, (old, _) in MOVED.items():
        assert ctx.cells[name].bel == old
    for suffix in ('', BYPASS):
        for name in (Q4+suffix, TRIT+suffix):
            ctx.unbindBel(MOVED[name][0])
        for name in (Q4+suffix, TRIT+suffix):
            ctx.bindBel(MOVED[name][1], ctx.cells[name], strength)
    patches = {CONTROL['name']: clock_route.reroute(CONTROL)}
    if extra_routes:
        assert not patches.keys() & extra_routes.keys()
        patches.update(extra_routes)
    kv_route.reserve(ctx, strength, base=BASE, moved=MOVED, patches=patches)


def check(ctx):
    # Only the physical endpoints of these four cells can have moved.
    pins = {}
    for name, (old, new) in MOVED.items():
        for port in (('I3', 'F') if name.endswith(BYPASS) else ('D', 'Q')):
            pins[ctx.getBelPinWire(old, port)] = ctx.getBelPinWire(new, port)
    assert len(pins) == 8 and set(pins.values()) == pins.keys()
    clock_route.check(ctx, [CONTROL], base=BASE, pin_map=pins)


def close(root):
    kv_route.run(root, base=BASE, output=OUT, seed=SEED, variant=VARIANT, hook=__file__)


if 'ctx' in globals():
    if len(ctx.cells):
        place(ctx, STRENGTH_STRONG)
    else:
        check(ctx)
elif __name__ == '__main__':
    close(Path(sys.argv[1]).resolve())
