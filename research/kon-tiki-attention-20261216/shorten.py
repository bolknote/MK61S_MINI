"""Incrementally reroute the matrix completion signal on the early operand design."""
import json
from pathlib import Path


def refine(ctx, strength):
    module = json.loads(Path("../early-retry/tang-routed.json").read_text())["modules"]["top"]
    control = "model.matrix_dots_done_LUT3_I1_F[2]"
    displaced = "model.compact_blocks.reader.decoded[28]"
    for cell, desc in module["cells"].items():
        assert ctx.cells[cell].bel == desc["attributes"]["NEXTPNR_BEL"], cell
    # Keep both sinks and the source. Use N810 at Y27 instead of N820.
    # This releases five old PIPs and requires rerouting decoded[28].
    branch = ["X25Y35/XD2/F2", "X25Y35/N810/F2", "X25Y27/N810/N818",
              "X25Y23/W810/N814", "X17Y23/E100/W818",
              "X18Y23/N200/E101", "X18Y21/C6/N202"]
    reserved = 0
    names = (name for name in module["netnames"] if name not in {control, displaced})
    for name in [control, *names]:
        parts = module["netnames"][name]["attributes"].get("ROUTING", "").split(";")
        # Dedicated resources, including global clocks, belong to the architecture.
        if len(parts) < 3 or set(parts[2::3]) != {"1"}:
            continue
        net = ctx.getNetByAlias(name)
        if net is None:
            assert name != control
            continue
        roots = [w for w, pip in zip(parts[::3], parts[1::3]) if not pip]
        if len(roots) != 1 or not ctx.checkWireAvail(roots[0]):
            assert name != control
            continue
        if name == control:
            assert roots == ["X25Y35/F2"]
            pips = branch
        else:
            pips = [pip for pip in parts[1::3] if pip]
        if any(not ctx.checkPipAvail(p) or not ctx.checkWireAvail(ctx.getPipDstWire(p)) for p in pips):
            assert name != control
            continue
        ctx.bindWire(roots[0], net, strength)
        seen = set(roots)
        while pips:
            pending = []
            for pip in pips:
                if ctx.getPipSrcWire(pip) in seen:
                    ctx.bindPip(pip, net, strength)
                    seen.add(ctx.getPipDstWire(pip))
                else:
                    pending.append(pip)
            assert len(pending) < len(pips), name
            pips = pending
        ctx.lockNetRouting(name)
        reserved += 1
    print("matrix control incremental routing", reserved, flush=True)


refine(ctx, STRENGTH_STRONG)
