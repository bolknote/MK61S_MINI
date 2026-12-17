"""Common clock ratios for the Verilator SDRAM, KV and inference benches."""
from build_host import one

# Half periods (fabric, SDRAM, DSP) in integer simulator units. Preserve the
# 216 MHz bench's time base and phase offsets. Only fabric cycles measure time.
HALF_PERIODS = {216: (10, 20, 5), 240: (20, 36, 9), 252: (7, 12, 3)}


def family_name(family, dsp_mhz):
    if dsp_mhz not in HALF_PERIODS:
        raise ValueError(dsp_mhz)
    return family if dsp_mhz == 216 else f'{family}-{dsp_mhz}'


def split_family(name):
    for speed in HALF_PERIODS:
        if speed != 216 and name.endswith(f'-{speed}'):
            return name.removesuffix(f'-{speed}'), speed
    return name, 216


def refresh_limit(dsp_mhz):
    # 12 us between requests, plus the same 44 clocks to drain pending work.
    return (dsp_mhz // 4) * 12 + 44


def bench_clocks(tb, *, readback=False, dsp_mhz=240):
    core, mem, dsp = HALF_PERIODS[dsp_mhz]
    assert core * 108 == mem * (dsp_mhz // 4) == dsp * dsp_mhz
    tb = one(tb, '#10 clk=~clk;', f'#{core} clk=~clk;')
    tb = one(tb, '#20 dram_clk=~dram_clk;', f'#{mem} dram_clk=~dram_clk;')
    if readback:
        return one(tb, 'max_gap>692', f'max_gap>{refresh_limit(dsp_mhz)}')
    return one(tb, '#5 dsp=~dsp;', f'#{dsp} dsp=~dsp;')


def memory_clock(tb, dsp_mhz=240):
    return one(tb, '.CLOCK_HZ(54000000)', f'.CLOCK_HZ({(dsp_mhz // 4) * 1000000})')
