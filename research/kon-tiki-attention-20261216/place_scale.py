"""Shorten the control path from compact FFN read to the matrix sequencer."""
def place_scale(ctx,strength):
    names=['model.matrix_scale_next_LUT4_I0_1_F_LUT2_I0',
           'independent_memory.bridge.cache_valid_LUT4_I0_I3_LUT2_F']
    cells=[ctx.cells[n] for n in names]
    sites=[c.bel for c in cells]
    assert sites==['X33Y29/LUT4','X20Y24/LUT4'],sites
    assert all(c.type=='LUT2' for c in cells)
    # Both LUTs are standalone. Neither drives a tile-local FF or MUX.
    assert all(ctx.checkBelAvail(s.replace('LUT','DFF')) for s in sites)
    before=[ctx.isBelLocationValid(s,False) for s in sites]
    for s in sites:
        ctx.unbindBel(s)
    for s,c in zip(sites,reversed(cells)):
        ctx.bindBel(s,c,strength)
    assert [ctx.isBelLocationValid(s,False) for s in sites]==before
    print('scale control',sites,flush=True)

place_scale(ctx,STRENGTH_STRONG)
