"""Verify the WSP4 evidence for DMA starting before the worker takes its next strip."""
import struct

from resident import WORDS, verify_capture
from window_metrics import PHASES

ORDER = (8, 9, 9, 8)
THIRD_ORDER = (8, 10, 10, 8)
IRQ_ORDER = (8, 11, 11, 8)
FRAME_APPS = ("control", "candidate", "candidate", "control")
FRAME_ORDER = (11,) * len(FRAME_APPS)


def measure(packet, base, *, build, feed, frames, diagnose_stalls=False):
    if feed not in (8, 9, 10, 11) or frames not in (600, 30000):
        raise ValueError("unexpected Wide DMA comparison")
    result = verify_capture(packet, base, build=build, feed=feed, frames=frames, diagnose_stalls=diagnose_stalls)
    counters = struct.unpack_from("<13I", packet, 39 * 4)
    split = [(v - base[f"LCD_SPLIT{i}"]) & 0xffffffff for i, v in enumerate(counters)]
    transitions, prepared_or_adopted, addressed, continued, total = split[0], *split[9:13]
    if not 0 < transitions <= result["strip_gaps"] or sum(split[1:7]) != total:
        raise ValueError("incomplete inter-strip timing")
    if not (0 < split[8] <= transitions and split[7] >= split[1] and
            addressed >= result["strips"] - 2 and 0 < continued < result["strips"] and
            0 < prepared_or_adopted <= transitions):
        raise ValueError("missing CRC, prefill or GRAM window evidence")
    # Bit 0 proves that a window spanned three jobs. Bit 1 is set only when
    # transfer_chain adopted the very same DMA already running on its behalf.
    # Bit 2 proves the successor actually took over three published groups.
    # Bit 3 requires the IRQ to have published the last descriptor.
    if packet[371] != {8: 1, 9: 3, 10: 7, 11: 15}[feed] or (feed >= 9 and prepared_or_adopted > continued):
        raise ValueError("unexpected early DMA adoption or contiguous window evidence")
    if feed >= 10 or "LCD_CHAIN_STALLS" in base:
        # A fourth-group stop misses the old two-group cutoff. Check the
        # full per-run delta, including the terminal block, with wraparound.
        if "LCD_CHAIN_STALLS" not in base:
            raise ValueError("missing baseline for DMA restarts")
        stalls = struct.unpack_from("<I", packet, WORDS.index("stalls") * 4)[0]
        result["dma_restarts"] = (stalls - base["LCD_CHAIN_STALLS"]) & 0xffffffff
        if result["dma_restarts"] and not diagnose_stalls:
            raise ValueError("Wide DMA chain restarted")
    result.update(feed=feed, guest_frames=frames, transitions=transitions, continued=continued,
                  dma_adoptions=prepared_or_adopted if feed >= 9 else 0,
                  phases={k: v / transitions for k, v in zip(PHASES, split[1:7], strict=True)})
    return result


def qualifies_for_long(runs, order=ORDER):
    if tuple(r["feed"] for r in runs) != order or any(r["guest_frames"] != 600 for r in runs):
        return False
    if order in (THIRD_ORDER, IRQ_ORDER) and any(r.get("dma_restarts") != 0 for r in runs):
        return False
    if order == IRQ_ORDER and any("rejection" in r or not r.get("irq_verified") or
                                  r.get("irq_nulls") != 0 or r.get("early_stalls") != 0 or
                                  (r["feed"] == 11) != bool(r.get("irq_rendered")) for r in runs):
        return False
    first, trial1, trial2, last = runs
    return all(r["dma_adoptions"] > 0 and
               r["interstrip_us"] < min(first["interstrip_us"], last["interstrip_us"]) and
               r["strip_equivalent_fps"] > max(first["strip_equivalent_fps"], last["strip_equivalent_fps"])
               for r in (trial1, trial2))


def frame_qualifies(runs):
    """Compare two APPs on the same IRQ producer, measuring frame boundaries."""
    if tuple(r.get("app") for r in runs) != FRAME_APPS:
        return False
    for r in runs:
        if ("rejection" in r or r.get("guest_frames") != 600 or r.get("feed") != 11 or
                not r.get("irq_verified") or r.get("irq_rendered", 0) <= 0 or r.get("dma_adoptions", 0) <= 0 or
                any(r.get(k) != 0 for k in ("dma_restarts", "early_stalls", "irq_nulls", "irq_restarts"))):
            return False
    first, trial1, trial2, last = runs
    return all(r["interframe_us"] < min(first["interframe_us"], last["interframe_us"]) and
               r["strip_equivalent_fps"] > max(first["strip_equivalent_fps"], last["strip_equivalent_fps"])
               for r in (trial1, trial2))
