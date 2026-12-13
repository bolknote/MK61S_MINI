"""Verify the Wide fixture on the physical LCD and M3 using the resident's WSP4 packet."""
import struct

from fixtures import FRAMES

PACKET_BYTES = 376
WORDS = ("magic build sys_hz lcd_hz feed chain_bytes setup dma stalls mode3_bytes strip_us strip_gaps "
         "strips crc queued lcd_errors dma_timeouts i2c_timeouts i2c_aborts physical_keys psram_errors "
         "m3_audio m3_error m3_blocks m3_us late underruns uart_errors unloads fallbacks synth_underruns "
         "prefilled early_stalls frame_us frame_gaps close_us step_us idle_us tx_us").split()
# Guest bank flips repaint ten bands. If bank 7 is already visible the final
# marker changes just its last two. The resident retains the last 16 in order.
BANKS = ((0x73119104, 0x49B6FB42, 0x32EFD6F6, 0x0848BCB0, 0x55462197,
          0xA94B9CA8, 0x886A12B3, 0xB2CD78F5, 0xAE3DA220, 0xA241C8A0),
         (0x4C18883A, 0x76BFE27C, 0x0DE6CFC8, 0x3741A58E, 0x6A4F38A9,
          0x96428596, 0xB7630B8D, 0x8DC461CB, 0x9134BB1E, 0xBE9D0711))
MARKER = (0x793AC5CE, 0x34129171)
HISTORIES = {(bank + BANKS[1][:8] + MARKER)[-16:] for bank in BANKS}
HISTORIES.update((bank + BANKS[1] + MARKER)[-16:] for bank in BANKS)
# RAMRD returns a dummy byte followed by 16 big-endian RGB565 pixels per position.
GRAM = tuple(tuple(0xffff if bit == "1" else 0 for bit in row)
             for row in ("1100100100011101", "1001011011010100")) + ((0xc800,) * 16,)
COUNTERS = {"chain_bytes": "LCD_CHAIN_BYTES", "mode3_bytes": "LCD_WIDE_SPI3_BYTES",
            "strips": "LCD_COLOR_FRAMES", "queued": "LCD_QUEUED", "prefilled": "LCD_WIDE_PREFILLED",
            "early_stalls": "LCD_WIDE_EARLY_STALLS", "strip_us": "LCD_WIDE_GAP_US",
            "strip_gaps": "LCD_WIDE_GAPS", "frame_us": "LCD_WIDE_FRAME_GAP_US",
            "frame_gaps": "LCD_WIDE_FRAME_GAPS", "close_us": "LCD_WIDE_CLOSE_US"}
ERROR_COUNTERS = {"lcd_errors": "LCD_ERRORS", "dma_timeouts": "DMA_TIMEOUTS",
                  "i2c_timeouts": "I2C_TIMEOUTS", "i2c_aborts": "I2C_ABORTS",
                  "physical_keys": "PHYSICAL_KEYS", "psram_errors": "PSRAM_ERRORS",
                  "unloads": "M3_UNLOAD_FAILURES", "fallbacks": "M3_FALLBACKS"}

def checksum(data):
    value = 2166136261
    for byte in data:
        value = ((value ^ byte) * 16777619) & 0xffffffff
    return value


def verify_capture(packet, base, *, build=0x445C5E9F, feed=7, frames=FRAMES, diagnose_stalls=False):
    if diagnose_stalls and (feed, frames) != (10, 600):
        raise ValueError("only a short feed 10 reproduction may contain stops")
    if len(packet) != PACKET_BYTES or packet[:4] != b"WSP4" or checksum(packet[:-4]) != struct.unpack_from("<I", packet, 372)[0]:
        raise ValueError("incomplete or corrupt WSP4 packet")
    p = dict(zip(WORDS, struct.unpack_from("<39I", packet), strict=True))
    if (p["build"], p["sys_hz"], p["lcd_hz"], p["feed"]) != (build, 125000000, 24000000, feed):
        raise ValueError("unexpected resident, Pico clock, SPI clock or Wide feed")
    history = struct.unpack_from("<16I", packet, 208)
    if p["crc"] != MARKER[-1] or history not in HISTORIES:
        raise ValueError("wrong Wide strip history or final marker")
    if tuple(struct.unpack_from(">16H", packet, 273 + 33 * i) for i in range(3)) != GRAM:
        raise ValueError("wrong physical GRAM pixels")
    for key, name in ERROR_COUNTERS.items():
        if p[key] != base[name]:
            raise ValueError(f"{name} changed during the fixture")
    if (p["m3_audio"] != 1 or p["m3_blocks"] < frames * 4 or not 0 < p["m3_us"] <= 4720 or
            any(p[k] for k in ("m3_error", "late", "underruns", "uart_errors", "synth_underruns"))):
        raise ValueError("M3 audio path, deadline or continuity failed")
    d = {k: (p[k] - base[name]) & 0xffffffff for k, name in COUNTERS.items()}
    if (not 0 < d["queued"] <= d["strips"] <= (frames + 2) * 10 or not 0 < d["prefilled"] <= d["strips"] or
            not d["chain_bytes"] or d["chain_bytes"] != d["mode3_bytes"] or
            (d["early_stalls"] and not diagnose_stalls) or
            not d["strip_gaps"] or not d["frame_gaps"] or d["frame_us"] < d["close_us"]):
        raise ValueError("missing Wide DMA, queue or timing evidence")
    return {"strips": d["strips"], "strip_gaps": d["strip_gaps"],
            "strip_equivalent_fps": d["strips"] / (10 * frames * 0.02048),
            "interstrip_us": d["strip_us"] / d["strip_gaps"],
            "interframe_us": d["frame_us"] / d["frame_gaps"],
            "before_scroll_end_us": d["close_us"] / d["frame_gaps"],
            "m3_blocks": p["m3_blocks"], "m3_max_us": p["m3_us"]}
