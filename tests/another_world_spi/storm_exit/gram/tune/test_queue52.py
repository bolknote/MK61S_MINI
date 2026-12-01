"""Model rendering frame 2453 while the visible 2452 window waits for its deadline."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
import build_tune as tune

probe, gram, once = tune.probe, tune.gram, tune.once
HERE = Path(__file__).resolve().parent


def instrument(out, for_device=False):
    units = tune.instrument(out)
    src = (out/'main.c').read_text()
    marker = 'static bool acquire_direct('
    includes = '#ifdef AW_TRACE_HOST\n#include <assert.h>\n#include <stdlib.h>\n#endif\n#include <stddef.h>\n'
    if for_device:
        includes += 'static bool window_candidate;\n'
    src = once(src, marker, includes + '#include "queue52.h"\n'+marker)
    marker = '    if (exit_latch_pending && !input.quit'
    src = once(src, marker, '    if (!q52_flush(false)) pump_failed=true;\n'+marker)
    marker = '    if (result == 1 && storm->tail.writeback_batches'
    src = once(src, marker, '    if (result == 1 && !q52_used && storm->tail.writeback_batches')
    # Commit the pending visible write before any subsequent frame can change
    # the controller destination, even if its palette differs unexpectedly.
    marker = 'static bool page_control(unsigned operation, unsigned page) {'
    src = once(src, marker, marker + '\n    if (!q52_flush(true)) return false;')
    marker = '    unsigned previous_ready=harvest();'
    src = once(src, marker, '    if (intro_frame != 2452 && !q52_flush(true)) return 0;\n' + marker)
    marker = '    unsigned lead = intro_frame==2452'
    src = once(src, marker, '''    if (q52_eligible && intro_frame==2452) {
        tune_frames[3].wait_start=exit_now();
        return true;
    }
    if (intro_frame==2453 && !q52_flush(true)) return false;
'''+marker)
    marker = '    if (measuring()) {\n        tune_frames[intro_frame-FIRST_EXIT].deadline'
    if not for_device:
        src = once(src, marker, '''    /* Exercise an on-time deadline and an expired one independently.
     * This controlled clock exists only in the CPU/GRAM simulator. */
    if (intro_frame==2452 && !getenv("Q52_LATE")) last_frame=mk61_api->millis_ms()+500;
'''+marker)
    marker = '    if (intro_frame == 2451) exit_present = exit_now();'
    src = once(src, marker, marker + '''
    if (intro_frame==2452) {
        q52_eligible=''' + ('window_candidate' if for_device else '!getenv("Q52_MISMATCH")') + ''' && !storm->ready && pages_display->visible<2 &&
            aw_storm_frame_hash(pixels,palette)==0xb1ba4957u;
        q52_due=last_frame-tune_leads[0];
    }
''')
    marker = '    if (tune_gram && intro_frame == 2451) {\n        if (x != 0'
    src = once(src, marker, '''    if (intro_frame==2452 && q52_eligible) {
        if (!q52_used && x==170 && y==147 && width==44 && height==53 &&
            pages_display->visible==pages_display->selected && !storm->ready) {
            q52_used=q52_pending=true;
            memcpy(storm, pixels, Q52_BYTES);
            memcpy(q52_palette,palette,sizeof(q52_palette));
#ifdef AW_TRACE_HOST
            memcpy(q52_reference,pixels,Q52_BYTES);
            /* This renderer built a non-contiguous window in its reusable
             * scratch. Poison it after copying to catch any borrowed data. */
            assert(pixels==pages_display->slot[pages_display->visible]->scratch);
            memset((void *)pixels,0xa5,Q52_BYTES);
#endif
            return true;
        }
        q52_eligible=false;
        if (!q52_flush(true) || !wait_for_frame_lead(ctx,tune_leads[0])) return false;
    }
'''+marker)
    marker='                exit_host_pixels(pixels,palette,intro_frame);'
    src=once(src,marker,'''                if (q52_pending && intro_frame==2452) {
                    memcpy(deferred_pixels,pixels,sizeof(deferred_pixels));
                    memcpy(deferred_palette,palette,sizeof(deferred_palette));
                    q52_pixels_pending=q52_released=true;
                } else exit_host_pixels(pixels,palette,intro_frame);''')
    marker='                print_exit();'
    src=once(src,marker,'''                log_exit("QUEUE52 %u %u %u %u\\n",(unsigned)q52_used,
                    (unsigned)q52_released,(unsigned)q52_sent,q52_retries);
'''+marker)
    (out/'main.c').write_text(src)
    shutil.copyfile(HERE/'queue52.h',out/'queue52.h')
    return units


def check(out, data, cache):
    out.mkdir(exist_ok=True,parents=True)
    gram.make_cache(out,data)
    shutil.copyfile(gram.HERE/'gram.h',out/'gram.h')
    units=instrument(out)
    with TemporaryDirectory(dir=out) as tmp:
        fixture=Path(tmp)
        for f in data.iterdir():
            if f.is_file() and f.name.lower() not in ('awlead.bin','awg2451.bin','awx2451.bin'):
                (fixture/f.name).symlink_to(f)
        (fixture/'AWX2451.BIN').symlink_to(cache)
        (fixture/'AWG2451.BIN').symlink_to(out/'AWG2451.BIN')
        (fixture/'AWLEAD.BIN').write_bytes(bytes((4,15)))
        mock=gram.host_mock()
        marker='        if (!busy_once) { busy_once = true; return 2; }'
        mock=once(mock,marker,'''        static unsigned retries;
        if (f->x==170 && f->y==207 && f->width==44 && f->height==53 &&
            getenv("Q52_BUSY") && retries++<2) return 2;
'''+marker)
        units,app=probe.compile_intro_host(out,units,mock,fixture)
        for name,late,mismatch,busy,expected in [('early',False,False,False,'1 1 1 0'),
                ('busy',False,False,True,'1 1 1 2'), ('late',True,False,False,None),
                ('fallback',False,True,False,'0 0 0 0')]:
            env=dict(os.environ)
            for key,enabled in (('Q52_LATE',late),('Q52_MISMATCH',mismatch),('Q52_BUSY',busy)):
                if enabled: env[key]='1'
                else: env.pop(key,None)
            log=subprocess.check_output([app,fixture,'profile-pages'],text=True,env=env)
            (out/f'host-{name}.txt').write_text(log)
            probe.check_images(log)
            if 'EXIT END 0 0 0' not in log or (expected and 'QUEUE52 '+expected not in log):
                raise ValueError(f'queue did not exercise expected {name} case')
            if not late and not mismatch:
                # The VM really executed the next frame before 2452 reached
                # the display. Returning early from present alone is insufficient.
                new_ready = int(next(l for l in log.splitlines() if l.startswith('TUNE F 2453 ')).split()[5])
                previous_submit = int(next(l for l in log.splitlines() if l.startswith('TUNE X 2452 ')).split()[4])
                if new_ready >= previous_submit:
                    raise ValueError('frame 2453 did not finish drawing during the wait for frame 2452')
            print(name, next(line for line in log.splitlines() if line.startswith('QUEUE52')))


if __name__=='__main__':
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--output-dir',type=Path,required=True)
    cli.add_argument('--data',type=Path,required=True)
    cli.add_argument('--cache',type=Path,required=True)
    opt=cli.parse_args()
    check(opt.output_dir.resolve(),opt.data.resolve(),opt.cache.resolve(strict=True))
