"""Use the GW2A chip database to verify both routing graphs, ignoring lock strength."""
import json
from pathlib import Path


def routes(path):
    module = json.loads(path.read_text())["modules"]["top"]
    result = {}
    for name, net in module["netnames"].items():
        parts = net["attributes"].get("ROUTING", "").split(";")
        route = dict(zip(parts[::3], parts[1::3]))
        assert len(route) == len(parts[1::3])
        result[name] = route
    return result


def terminals(ctx, route):
    parents = {}
    for wire, pip in route.items():
        if pip:
            assert ctx.getPipDstWire(pip) == wire
            parents[wire] = ctx.getPipSrcWire(pip)
    roots = set(route) - parents.keys()
    reached = set(roots)
    for node in parents:
        visited = set()
        while node not in reached:
            assert node not in visited
            visited.add(node)
            node = parents[node]
        reached.update(visited)
    assert reached == route.keys()
    return roots, set(route) - set(parents.values())


def compare(ctx):
    old = routes(Path("../early-retry/tang-routed.json"))
    new = routes(Path("tang-routed.json"))
    assert old.keys() == new.keys()
    changed = {n for n in old if old[n] != new[n]}
    supply = {"$PACKER_GND", "$PACKER_VCC"}
    assert changed == supply | {"clk", "model.matrix_dots_done_LUT3_I1_F[2]",
                                "model.compact_blocks.reader.decoded[28]"}
    ends = {}
    for name in sorted(changed):
        source, sinks = terminals(ctx, old[name])
        new_source, new_sinks = terminals(ctx, new[name])
        assert sinks == new_sinks, name
        if name not in supply:
            assert source == new_source and len(source) == 1, name
        ends[name] = len(sinks)
    return ends


if 'ctx' in globals():
    print("verified sinks", json.dumps(compare(ctx), sort_keys=True))
