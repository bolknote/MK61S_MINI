"""nextpnr pre-route. Permute two matched register sites, preserving all logic."""
# No netlist edits. The two DFFRs have the same clock, reset and input LUT
# function. The low-fanout valid stage can take the previous remote site.
def swap(ctx, strength):
    a="model.fp.operand_a.stream_decode_DFFR_Q"
    b="model.fp.stream.valid_DFFR_Q_4"
    regs=[ctx.cells[a],ctx.cells[b]]
    lut=[ctx.cells[name+'_passthrough_lut$'] for name in (a,b)]
    assert [r.type for r in regs]==['DFFR','DFFR']
    assert [r.type for r in lut]==['LUT4','LUT4']
    for pin in ('RESET','CLK'):
        assert regs[0].ports[pin].net.name==regs[1].ports[pin].net.name
    for i in [0,1]:
        assert regs[i].ports['D'].net.name==lut[i].ports['F'].net.name
    site=[c.bel for c in lut+regs]
    assert site==['X50Y44/LUT1','X37Y29/LUT4','X50Y44/DFF1','X37Y29/DFF4'],site
    # After postPlace, Gowin has inserted FF bypass LUTs. The generic
    # placement-time checker reports even the original occupied sites as
    # unavailable. Keep each site's type, control set and local LUT -> D path.
    before=[ctx.isBelLocationValid(b,False) for b in site]
    for b in reversed(site):
        ctx.unbindBel(b)
    for i,c in enumerate(lut+regs):
        ctx.bindBel(site[i^1],c,strength)
    for i,c in enumerate(lut+regs):
        assert ctx.getBoundBelCell(site[i^1]).name==c.name
    assert [ctx.isBelLocationValid(b,False) for b in site]==before
    print('stream_decode swap',site,flush=True)

swap(ctx,STRENGTH_STRONG)
