"""Build and validate a temporary APP for the exit from the last black/white flashes."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
EDGE = HERE.parent / "writeback/edge"
sys.path.insert(0, str(EDGE))
from build_edge import check_images, once, p


def instrument(out, control_only):
    src = (p.GAME / "main.c").read_text()
    src = once(src, '"AWSTORM.BIN"', '"AWX2451.BIN"')
    if not control_only:
        from pipeline import prepare
        src = once(prepare(src), 'storm_exit_enabled = true;', 'storm_exit_enabled = mode != 0;')
        marker = 'static bool schedule_exit_black(unsigned page) {'
        src = once(src, marker, marker + '\n    exit_scheduled = exit_now();')
    mark = 'static bool acquire_direct('
    src = once(src, mark, '#include "measure.h"\n' + mark)
    mark = '    if (!acquire_external())'
    src = once(src, mark, '    mode = file_size("AWXCTL.TAG") == 1;\n' + mark)
    # Use the same initial VM state as the validated SPI scope. Skip waiting
    # for the 2350 preceding displays, consuming the corresponding mixer samples.
    mark = '    if (!aw_vm_set_part(vm, AW_VM_FIRST_PART))'
    src = once(src, mark, '''    vm->vars[0xBC] = 0x10; vm->vars[0xC6] = 0x80;
    vm->vars[0xF2] = 4000; vm->vars[0xDC] = 33;
    if (!aw_vm_set_part(vm, AW_STORM_PART))''')
    mark = '    if (!services->call(MK61_SERVICE_AUDIO_STREAM, MK61_AUDIO_OPEN,'
    a = src.index(mark); b = src.index('    audio_open = true;', a) + len('    audio_open = true;')
    src = src[:a] + src[b:]
    mark = 'static bool frame_wait(void *ctx, unsigned slices) {'
    src = once(src, mark, mark + '''
    if (intro_frame < 2350) return fast_wait(slices);
    if (!audio_open) {
        mk61_service_audio r = {0}; r.rate = AW_AUDIO_RATE; r.volume=100;
        if (!services->call(MK61_SERVICE_AUDIO_STREAM,MK61_AUDIO_OPEN,0,sizeof(r),&r)) return false;
        audio_open = true; next_audio = last_frame = mk61_api->millis_ms();
    }
    if (intro_frame == 2451) exit_wait = exit_now();
    if (intro_frame == FIRST_EXIT) before_pcm = pcm_underruns();
    if (measuring()) exits[intro_frame-FIRST_EXIT].slices = slices;
''')
    mark = '    const bool intro = vm->part == AW_STORM_PART;'
    src = once(src, mark, mark + '''
    if (!intro || !pages_ready) return false;
    if (intro_frame == 2451) exit_present = exit_now();
    if (intro_frame < 2350) { ++intro_frame; ++storm->at; return true; }
''')
    if not control_only:
        mark = 'if (intro_frame < 2350) { ++intro_frame;'
        src = once(src, mark, 'if (intro_frame < 2350) { ++exit_intro_frame; ++intro_frame;')
    # Drop only unreachable gameplay and single-page fallbacks from this
    # intro-only binary. Otherwise the observer displaces a 32k video page.
    a = src.index('    const bool gameplay =')
    b = src.index('    if (pages_ready) {\n        const uint32_t *identities', a)
    src = src[:a] + src[b:]
    a = src.index('        if (assets->fault || !wait_for_frame(ctx) || !end_pages())')
    b = src.index('\nstatic void sound(', a)
    src = src[:a] + '    }\n    return false;\n}\n' + src[b:]
    for name in ('end_pages','scroll_control','restore_pages','end_scroll'):
        m=re.search(r'^static (?:bool|unsigned) '+name+r'\(.*?^}\n',src,re.S|re.M)
        if not m: raise ValueError('missing probe-only fallback '+name)
        src=src[:m.start()]+src[m.end():]
    src = once(src, 'static unsigned scroll_offset;\nstatic int16_t previous_shake;\n', '')
    mark = '        if (shown) return !input.quit && !pump_failed;'
    src = once(src, mark, '''
        if (shown) {
            if (intro_frame == 2350) log_exit("EXIT FIRST %08X\\n", aw_storm_frame_hash(pixels,palette));
#ifdef AW_TRACE_HOST
            if (intro_frame>=2387 && intro_frame<=LAST_EXIT) {
                exit_host_pixels(pixels,palette,intro_frame);
                log_exit("SCK H %u %08X\\n",intro_frame,aw_storm_frame_hash(pixels,palette));
            }
#endif
            if (++intro_frame > LAST_EXIT) {
                unsigned ready;
                while ((ready=harvest())==2 && !input.quit && !pump_failed) pump(ctx);
                if (ready!=1) stamp_error=true;
                print_exit();
                input.quit=true;
            }
        }
''' + mark)
    mark = '    const unsigned result = services->call(MK61_SERVICE_COLOR_DISPLAY, MK61_COLOR_PRESENT'
    src = once(src, mark, '''    unsigned previous_ready=harvest();
    if (previous_ready!=1) return previous_ready;
    uint32_t submit_time=measuring() ? exit_now() : 0;
''' + mark)
    mark = '    if (result == 1 && storm->tail.writeback_batches'
    src = once(src, mark, '    if (result==1) note_rect(width*height*2u,submit_time);\n' + mark)
    mark = '        const uint32_t result = services->call(MK61_SERVICE_COLOR_DISPLAY, operation,'
    src = once(src, mark, '''        unsigned ready=harvest();
        uint32_t begin=measuring() ? exit_now() : 0;
        const uint32_t result = ready!=1 ? ready : services->call(MK61_SERVICE_COLOR_DISPLAY, operation,''')
    mark = '        if (result != 2 || input.quit || pump_failed) return false;\n        if (operation'
    src = once(src, '        if (result == 1) return true;\n' + mark, '''        if (result == 1) {
            if (operation==MK61_COLOR_PAGE_SHOW) note_latch(begin);
            return true;
        }
''' + mark)
    mark = '            const unsigned result = services->call(MK61_SERVICE_COLOR_DISPLAY, MK61_COLOR_PAGE_SHOW,'
    src = once(src, mark, '            const uint32_t begin=measuring() ? exit_now() : 0;\n'+mark)
    mark = '            if (result != 2) return result;'
    src = once(src, mark, '            if (result == 1) note_latch(begin);\n' + mark)
    mark = '    first_strip = true; last_frame = mk61_api->millis_ms();'
    src = once(src, mark, '''    if (!pages_ready || !storm->tail.available || !paired_frames ||
        actual_spi_hz!=24000000 || mk61_app_compute_hz(services)!=125000000 || !cs_begin()) {
        error="pages, clock, cache or PIO"; goto done;
    }
    log_exit("EXIT MODE %u %u %u %u\\n", mode, mk61_app_compute_hz(services), actual_spi_hz,
             background_cache.size+background_tail.size);
''' + mark)
    src = once(src, 'done:\n', 'done:\n    cs_end();\n')
    src = once(src, '    if (error) message(error, "Press any key");', '''    if (error) log_exit("EXIT FAIL %s\\n", error);''')
    (out / 'main.c').write_text(src)
    for name in ('measure.h', 'cs_stamp.h'):
        shutil.copyfile(HERE / name, out / name)
    shutil.copyfile(p.GAME / 'display_storm.cpp', out / 'display_storm.cpp')
    return [out / n if n in ('main.c','display_storm.cpp') else p.GAME / n for n in p.SOURCES]


def mock():
    src=p.host_mock()
    mark='    if (op == MK61_SERVICE_MICROS)'
    src=once(src,mark,'''    if (op == MK61_SERVICE_COMPUTE) {
        if (a == MK61_COMPUTE_PROBE) return MK61_COMPUTE_MAGIC;
        if (a == MK61_COMPUTE_HZ) return 125000000u;
        return 1;
    }
'''+mark)
    mark='        if (a == MK61_AUDIO_CLOSE) { ended = true; return 1; }'
    src=once(src,mark,'        if (a == MK61_AUDIO_PREPARE) return 1;\n'+mark)
    return once(src,'strstr(debug_output, "SCK END 0 0")','strstr(debug_output, "EXIT END 0 0 0")')


def compile_intro_host(out, units, mock_source, fixture):
    # Remove unused strings from this fixed-sequence diagnostic to preserve
    # the two 32k video buffers. Discover IDs on the host before packaging.
    lookup='const char *aw_text(uint16_t id) {'
    original=(p.GAME/'text.c').read_text()
    (out/'text.c').write_text('#include <stdio.h>\n'+once(original,lookup,
        lookup+'\n    fprintf(stderr,"TEXT %u\\n",(unsigned)id);'))
    units=[out/'text.c' if u.name=='text.c' else u for u in units]
    exe=p.compile_host(out,units,out/'main.c',mock_source,defines=())
    run=subprocess.run([exe,fixture,'profile-pages'],text=True,capture_output=True)
    if run.returncode:
        print(run.stderr[-2000:],file=sys.stderr)
        raise RuntimeError('host intro did not complete')
    ids={int(i) for i in re.findall(r'^TEXT (\d+)$',run.stderr,re.M)}
    check_images(run.stdout)
    if not ids: raise ValueError('no intro texts')
    lines=original.splitlines(True)
    lines=[s for s in lines if not (m:=re.match(r'    X\(s\d+, (0x[0-9A-F]+)',s)) or
           int(m[1],16) in ids|{65535}]
    guarded=once(''.join(lines),'if (code == 0xFFFF) return 0;',
        'if (code == 0xFFFF) { extern void exit_unknown_text(void); exit_unknown_text(); return 0; }')
    (out/'text.c').write_text(guarded)
    return units, p.compile_host(out,units,out/"main.c",mock_source,defines=())


def package(out, units, name, toolchain):
    args=[sys.executable,p.ROOT/'tools/apps/portable/build_portable_app.py','--target','picocalc-pico-h',
          '--shared-runtime','--name',name,'--arm-toolchain-bin',p.compiler_bin(toolchain),
          '--output-dir',out/'arm','--include',p.GAME,'--include',out]
    for unit in (p.ROOT/'code/zx0.cpp',p.ROOT/'sdk/portable/rp2040_divide.S',*units):
        args.extend(['--source',unit])
    subprocess.run(args,check=True)


def build(out, data, cache, toolchain, control_only):
    out.mkdir(exist_ok=True,parents=True)
    from test_clock import check
    check()
    units=instrument(out, control_only)
    with TemporaryDirectory(dir=out) as tmp:
        fixture=Path(tmp)
        for f in data.iterdir():
            if f.is_file() and f.name.lower() not in ('awxctl.tag','awx2451.bin'):
                (fixture/f.name).symlink_to(f)
        (fixture/'AWX2451.BIN').symlink_to(cache)
        units, exe = compile_intro_host(out, units, mock(), fixture)
        for mode in ([0] if control_only else [0,1]):
            if mode: (fixture/'AWXCTL.TAG').write_bytes(b'1')
            log=subprocess.check_output([exe,fixture,'profile-pages'],text=True)
            (out/f'host-{mode}.txt').write_text(log)
            check_images(log)
            from results import parse
            parse(log,mode,host=True)
    package(out, units, 'AWEXIT', toolchain)


if __name__=='__main__':
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--output-dir',type=Path,required=True)
    cli.add_argument('--data',type=Path,required=True)
    cli.add_argument('--cache',type=Path,required=True)
    cli.add_argument('--toolchain',type=Path)
    cli.add_argument('--control-only',action='store_true',help='validate the stock transfer before trying the candidate')
    opt=cli.parse_args()
    build(opt.output_dir.resolve(),opt.data.resolve(),opt.cache.resolve(),opt.toolchain,opt.control_only)
