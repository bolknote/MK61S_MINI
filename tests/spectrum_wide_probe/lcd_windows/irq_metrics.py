"""Decode the core 1 IRQ trace alongside the original WSP4 counters."""
import struct

from resident import WORDS, checksum

TRACE_BYTES = 672
SITES = ("idle", "i2c_service", "i2c_finish", "i2c_begin", "i2c_alarm", "i2c_irq", "m3", "uart",
         "frame", "pace", "compute", "lcd_control", "lcd_prepare", "lcd_wait", "lcd_crc", "lcd_publish")
AUDIO = ("none", "receive", "send", "engine", "flush")


def inspect(trace, packet, base, feed):
    if (len(trace) != TRACE_BYTES or trace[:4] != b"WDQ1" or
            checksum(trace[:-4]) != struct.unpack_from("<I", trace, TRACE_BYTES - 4)[0]):
        raise ValueError("incomplete or corrupt WDQ1 trace")
    controls, rendered, longest, nulls, restarts, unmatched = struct.unpack_from("<6I", trace, 4)
    sites = struct.unpack_from("<16I", trace, 28)
    p = dict(zip(WORDS, struct.unpack_from("<39I", packet), strict=True))
    stalls = (p["stalls"] - base["LCD_CHAIN_STALLS"]) & 0xffffffff
    early = (p["early_stalls"] - base["LCD_WIDE_EARLY_STALLS"]) & 0xffffffff
    if not controls or unmatched or nulls != restarts or restarts != stalls or early > stalls or sum(sites) != stalls:
        raise ValueError("unaccounted null trigger or DMA restart")
    if (feed == 11) != bool(rendered) or bool(rendered) != bool(longest) or rendered > 2 * controls:
        raise ValueError("wrong IRQ producer or missing refill duration")
    events = []
    remaining = list(sites)
    for i in range(min(stalls, 24)):
        at, site, age, audio, descriptor, delay = struct.unpack_from("<6I", trace, 92 + i * 24)
        if (site >= len(SITES) or not remaining[site] or audio >= len(AUDIO) or
                (site != 6 and audio) or not 2 <= descriptor < 11):
            raise ValueError("invalid DMA stop context")
        remaining[site] -= 1
        events.append(dict(at_us=at, site=SITES[site], scope_us=age, audio=AUDIO[audio],
                           group=descriptor + 1, restart_us=delay))
    return dict(irq_verified=True, irq_controls=controls, irq_rendered=rendered, irq_max_us=longest,
                irq_nulls=nulls, early_stalls=early, irq_restarts=restarts, stop_events=events,
                stop_sites={name: n for name, n in zip(SITES, sites, strict=True) if n})
