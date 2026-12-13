"""Verify the WSP4 evidence for DMA starting before the worker takes its next strip."""
import struct

from resident import verify_capture
from window_metrics import PHASES

ORDER = (8, 9, 9, 8)


def measure(packet, base, *, build, feed, frames):
    if feed not in ORDER or frames not in (600, 30000):
        raise ValueError("unexpected Wide DMA comparison")
    result = verify_capture(packet, base, build=build, feed=feed, frames=frames)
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
    if packet[371] != (3 if feed == 9 else 1) or (feed == 9 and prepared_or_adopted > continued):
        raise ValueError("unexpected early DMA adoption or contiguous window evidence")
    result.update(feed=feed, guest_frames=frames, transitions=transitions, continued=continued,
                  dma_adoptions=prepared_or_adopted if feed == 9 else 0,
                  phases={k: v / transitions for k, v in zip(PHASES, split[1:7], strict=True)})
    return result


def qualifies_for_long(runs):
    if tuple(r["feed"] for r in runs) != ORDER or any(r["guest_frames"] != 600 for r in runs):
        return False
    first, trial1, trial2, last = runs
    return all(r["dma_adoptions"] > 0 and
               r["interstrip_us"] < min(first["interstrip_us"], last["interstrip_us"]) and
               r["strip_equivalent_fps"] > max(first["strip_equivalent_fps"], last["strip_equivalent_fps"])
               for r in (trial1, trial2))
