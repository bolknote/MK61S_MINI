"""Compact timing probe: verify that pre-roll text has no effect after frame 2350."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory
import build_tune as tune
from test_first_cs import check as check_first
from test_clock import check as check_last

probe, gram, once = tune.probe, tune.gram, tune.once


def compact_units(out, units):
    src=(out/'main.c').read_text()
    marker='    if (!pages_ready || !storm->tail.available || !paired_frames ||\n        actual_spi_hz!=24000000 || mk61_app_compute_hz(services)!=125000000 || !cs_begin()) {\n        error="pages, clock, cache or PIO"; goto done;\n    }'
    src=once(src,marker,'''    const uint32_t cpu=mk61_app_compute_hz(services);
    const bool pio_ok=cs_begin();
    log_exit("TUNE BOOT %u %u %u %u %u %u\\n",(unsigned)pages_ready,(unsigned)paired_frames,
        (unsigned)storm->tail.available,cpu,actual_spi_hz,(unsigned)pio_ok);
    if (!pages_ready) error="LCD pages";
    else if (!paired_frames) error="two direct pages";
    else if (!storm->tail.available) error="AWS5 tail";
    else if (cpu!=125000000u) error="CPU clock";
    else if (actual_spi_hz!=24000000u) error="SPI clock";
    else if (!pio_ok) error="PIO unavailable";
    if (error) goto done;''')
    marker='            if (intro_frame == 2350) log_exit'
    src=once(src,marker,'''#ifdef AW_TRACE_HOST
            if (intro_frame>=2350) log_exit("MATCH %u %08X\\n",intro_frame,aw_storm_frame_hash(pixels,palette));
#endif
'''+marker)
    marker='static void sound(void *ctx,'
    src=once(src,marker,'''bool skip_preroll_text(void) {
    return intro_frame < 2350;
}
'''+marker)
    (out/'main.c').write_text(src)
    vm=(probe.p.GAME/'vm.c').read_text()
    a=vm.index('static bool text('); b=vm.index('bool aw_vm_init',a)
    vm=vm[:a]+'''extern bool skip_preroll_text(void);
static bool text(aw_vm *v, uint16_t id, uint16_t x, uint16_t y, uint8_t color) {
    (void)v; (void)id; (void)x; (void)y; (void)color;
    return skip_preroll_text();
}
'''+vm[b:]
    (out/'vm.c').write_text(vm)
    return [out/'vm.c' if u.name=='vm.c' else u for u in units]


def build(out,data,cache,toolchain):
    check_first()
    check_last()
    out.mkdir(parents=True,exist_ok=True)
    gram.make_cache(out,data)
    shutil.copyfile(gram.HERE/'gram.h',out/'gram.h')
    units=tune.instrument(out)
    slim=compact_units(out, units)
    mock=gram.host_mock()
    with TemporaryDirectory(dir=out) as folder:
        sd=Path(folder)
        for f in data.iterdir():
            if f.is_file() and f.name.lower() not in ('awlead.bin','awg2451.bin','awx2451.bin'):
                (sd/f.name).symlink_to(f)
        (sd/'AWG2451.BIN').symlink_to(out/'AWG2451.BIN')
        (sd/'AWX2451.BIN').symlink_to(cache)
        (sd/'AWLEAD.BIN').write_bytes(bytes((4,35)))
        reference=probe.p.compile_host(out,units,out/'main.c',mock,defines=())
        log=subprocess.check_output([reference,sd,'profile-pages'],text=True)
        reference_frames=re.findall(r'^MATCH \d+ [0-9A-F]{8}$',log,re.M)
        assert len(reference_frames)==104
        (out/'host-reference.txt').write_text(log)
        app=probe.p.compile_host(out,slim,out/'main.c',mock,defines=())
        for label,has_extra in [('gram',True),('stock',False)]:
            if not has_extra: (sd/'AWG2451.BIN').unlink()
            log=subprocess.check_output([app,sd,'profile-pages'],text=True)
            (out/f'host-{label}.txt').write_text(log)
            probe.check_images(log)
            actual=re.findall(r'^MATCH \d+ [0-9A-F]{8}$',log,re.M)
            if actual!=reference_frames or 'TUNE BOOT 1 1 1 125000000 24000000 1' not in log or 'EXIT END 0 0 0' not in log:
                raise ValueError(f'compact {label} mismatched the running interpreter or hardware services')
            print(f"{label}: all 104 frames 2350..2453 matched text-enabled control; pages, pair, tail, clocks, PIO and PCM OK.",flush=True)
    probe.package(out,slim,'AWTUNE',toolchain)


if __name__=='__main__':
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--output-dir',type=Path,required=True)
    cli.add_argument('--data',type=Path,required=True)
    cli.add_argument('--cache',type=Path,required=True)
    cli.add_argument('--toolchain',type=Path)
    opt=cli.parse_args()
    build(opt.output_dir.resolve(),opt.data.resolve(),opt.cache.resolve(strict=True),opt.toolchain)
