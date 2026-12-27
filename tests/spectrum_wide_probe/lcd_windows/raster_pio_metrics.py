"""Verify counter deltas for a dense PENRASTR run, including the final drain."""


def check_adaptive(counters):
    """Validate whole strips. Back-to-back runs may inherit the preceding rate."""
    total = counters["LCD_RASTER_PIO_WINDOWS"]
    slow = counters["LCD_RASTER_SLOW"]
    audio = counters["LCD_RASTER_AUDIO"]
    changes = counters["LCD_RASTER_CHANGES"]
    if not counters["auto"]:
        if slow or audio or changes:
            raise ValueError("fixed rate changed")
        return
    fast = total - slow
    if counters["rate"] != 31_250_000 or min(slow, fast) <= 0:
        raise ValueError("both pixel rates must have been used")
    if not 0 < changes <= min(total, 2 * min(slow, fast) + 1):
        raise ValueError("inconsistent divider changes")
    if not 0 <= audio <= slow:
        raise ValueError("inconsistent audio limit count")
    if "LCD_WIDE8_PREFILLS" in counters:
        prepared = counters["LCD_WIDE8_PREFILLS"] + counters["LCD_16C_PREFILLS"]
        if not fast <= prepared <= fast + audio:
            raise ValueError("fast window was not prepared or audio guard missing")


def check_windows(mode, counters):
    rate = counters["rate"]
    if rate not in (0, 25_000_000, 31_250_000):
        raise ValueError("unexpected Raster pixel clock")
    if mode == "W":
        # The first 16 lines clear the margins in three SPI jobs (6+6+4).
        # Later frames use 38 eight-line windows. The byte count includes
        # both transports and excludes the separate background fills.
        frame_bytes, per_frame, extra, spi_only = 320 * 304 * 2, 38, 1, 3
    elif mode == "C":
        frame_bytes, per_frame, extra, spi_only = 256 * 192 * 2, 12, 0, 0
    else:
        raise ValueError("unknown Raster geometry")
    frames, remainder = divmod(counters["LCD_CHAIN_BYTES"], frame_bytes)
    if frames < 1 or remainder:
        raise ValueError("not a whole number of dense Raster frames")
    windows = per_frame * frames + extra
    if counters["LCD_COLOR_FRAMES"] != windows:
        raise ValueError("LCD window count does not match the frame geometry")
    if counters["LCD_16C_WINDOWS"] != (windows if mode == "C" else 0):
        raise ValueError("wrong Raster geometry counter")
    pio = windows - spi_only if rate else 0
    if counters["LCD_RASTER_PIO_WINDOWS"] != pio:
        raise ValueError("unexpected PIO window count")
    return dict(drained_frames=frames, pio=pio, spi=windows - pio)
