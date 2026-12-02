"""Compare paired and contiguous Wide LCD windows using per-run WSP4 deltas."""
import struct

from resident import verify_capture

ORDER = (7, 8, 8, 7)
PHASES = ("crc_after_us", "queue_us", "lcd_window_us", "dma_setup_us", "retire_us", "select_us")


def measure(packet, base, *, build, feed, frames):
    if feed not in (7, 8) or frames not in (600, 30000):
        raise ValueError("unexpected Wide window test")
    result = verify_capture(packet, base, build=build, feed=feed, frames=frames)
    counters = struct.unpack_from("<13I", packet, 39 * 4)
    split = [(value - base[f"LCD_SPLIT{i}"]) & 0xffffffff for i, value in enumerate(counters)]
    transitions, continued = split[0], split[11]
    strips = result["strips"]
    if not 0 < transitions <= result["strip_gaps"] or sum(split[1:7]) != split[12]:
        raise ValueError("inter-strip phase timings do not add up")
    if not (0 < split[8] <= transitions and 0 < split[9] <= transitions and
            split[7] >= split[1] and split[10] >= strips - 2):
        raise ValueError("missing overlapped CRC, prefill or direct GRAM addressing")
    # This resident uses the WSP4 padding byte for a per-run flag. Core 1
    # sets it only when a strip entered an open window and also kept it open.
    if packet[371] != (feed == 8):
        raise ValueError("unexpected evidence for a third queued strip in one window")
    if not 0 < continued < strips or (feed == 7 and 2 * continued > strips):
        raise ValueError("invalid number of continued GRAM windows")
    result.update(feed=feed, guest_frames=frames, continued=continued,
                  continued_fraction=continued / strips, transitions=transitions,
                  phases={k: v / transitions for k, v in zip(PHASES, split[1:7], strict=True)})
    return result


def qualifies_for_long(short_runs):
    if tuple(r["feed"] for r in short_runs) != ORDER or any(r["guest_frames"] != 600 for r in short_runs):
        return False
    first, trial1, trial2, last = short_runs
    # A gain smaller than the spread of the repeats cannot qualify a long run.
    return all(trial["interstrip_us"] < min(first["interstrip_us"], last["interstrip_us"]) and
               trial["strip_equivalent_fps"] > max(first["strip_equivalent_fps"], last["strip_equivalent_fps"])
               for trial in (trial1, trial2))
