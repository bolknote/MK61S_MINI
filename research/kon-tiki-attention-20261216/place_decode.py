"""Pass floorplan constraints to nextpnr before placement, seed 9."""
# In the initial placement this enable register landed at X50Y44,
# while the load clusters sat around X40Y24 and X45Y30. Constrain just
# this one register. The stock placer legalizes the LUT / FF pairing.
ctx.cells["pll"].setAttr("BEL", "X55Y45/PLL")
ctx.cells["separate_dsp.fast_pll"].setAttr("BEL", "X0Y45/PLL")
ctx.cells["model.fp.operand_a.stream_decode_DFFR_Q"].setAttr("BEL", "X43Y29/DFF4")
print("stream_decode at X43Y29/DFF4",flush=True)
