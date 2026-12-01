"""Build the parameterized timing probe for the final storm frames."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
sys.path.insert(0,str(HERE.parents[2]))
from storm_exit.gram import build_gram as gram

probe, once = gram.probe, gram.once


def instrument(out):
    units=gram.instrument(out)
    src=(out/'main.c').read_text()
    marker='mode = file_size("AWXCTL.TAG"); if (mode > 3) {error="bad GRAM mode";goto done;}'
    src=once(src,marker,'''mode=1;
    if (file_size("AWLEAD.BIN")!=2 || !file_read("AWLEAD.BIN",0,tune_leads,2) ||
        tune_leads[0]>35 || tune_leads[1]>35) {error="bad AWLEAD.BIN";goto done;}
    tune_gram=file_size("AWG2451.BIN")==25632;''')
    src=once(src,'unsigned lead = mode == 1 && intro_frame == 2452 ? 4u : mode == 1 && intro_frame == 2453 ? 15u : 0u;',
             'unsigned lead = intro_frame==2452 || intro_frame==2453 ? tune_leads[intro_frame-2452] : 0;')
    src=src.replace('if (mode && intro_frame', 'if (tune_gram && intro_frame')
    marker='    log_exit("EXIT MODE '
    src=once(src,marker,'    first_init();\n'+marker)
    marker='    last_frame = aw_frame_deadline(last_frame, mk61_api->millis_ms(), slices);'
    src=once(src,marker,marker+'''
    if (measuring()) {
        tune_frames[intro_frame-FIRST_EXIT].deadline=last_frame*1000u;
        tune_frames[intro_frame-FIRST_EXIT].ready=exit_now();
    }''')
    marker='            if (++intro_frame > LAST_EXIT) {'
    src=once(src,marker,'''            if (intro_frame>=FIRST_EXIT-1 && intro_frame<LAST_EXIT)
                tune_frames[intro_frame+1-FIRST_EXIT].released=exit_now();
'''+marker)
    marker='static bool wait_for_frame_lead(void *ctx, unsigned lead_ms) {'
    src=once(src,marker,marker+'''
    if (measuring() && !tune_frames[intro_frame-FIRST_EXIT].wait_start)
        tune_frames[intro_frame-FIRST_EXIT].wait_start=exit_now();''')
    marker='    return !input.quit && !pump_failed;\n}\n/* The last hidden storm page'
    src=once(src,marker,'''    if (measuring()) tune_frames[intro_frame-FIRST_EXIT].wait_end=exit_now();
'''+marker)
    marker='    exit_scheduled = exit_now();'
    src=once(src,marker,marker+'\n    tune_frames[1].wait_start=exit_scheduled;')
    marker='    uint32_t submit_time=measuring() ? exit_now() : 0;'
    src=once(src,marker,'''    bool armed=measuring() && intro_frame>=2452 && pages_display->visible==pages_display->selected && first_arm(intro_frame);
'''+marker)
    marker='    if (result==1) note_rect(width*height*2u,submit_time);'
    src=once(src,marker,'    first_result(armed,result,submit_time);\n'+marker)
    marker='        uint32_t begin=measuring() ? exit_now() : 0;'
    src=once(src,marker,'''        bool armed=ready==1 && measuring() && operation==MK61_COLOR_PAGE_SHOW && first_arm(FIRST_EXIT+latches);
'''+marker)
    marker='        if (result == 1) {\n            if (operation==MK61_COLOR_PAGE_SHOW)'
    src=once(src,marker,'        first_result(armed,result,begin);\n'+marker)
    marker='            const uint32_t begin=measuring() ? exit_now() : 0;'
    src=once(src,marker,'''            bool armed=measuring() && first_arm(FIRST_EXIT+latches);
'''+marker)
    marker='            if (result == 1) note_latch(begin);'
    src=once(src,marker,'''            first_result(armed,result,begin);
            if (result==1 && measuring() && latches==1) tune_frames[1].wait_end=begin;
'''+marker)
    (out/'main.c').write_text(src)
    path=out/'gram.h'
    s=path.read_text()
    marker='    if (side != 3 && side != 4) return false;'
    path.write_text(once(s,marker,'''    if (!side && n==2443) {tune_gram=false;return true;}
'''+marker))
    path=out/'measure.h'
    s=path.read_text()
    marker='static unsigned latches;'
    s=once(s,marker,marker+'\n#include "first_cs.h"')
    marker='static void print_exit(void) {'
    s=once(s,marker,marker+'''
    first_collect();
    log_exit("TUNE SET %u %u %u\\n",tune_leads[0],tune_leads[1],(unsigned)tune_gram);
    for (unsigned i=0;i<5;++i) {
        if (!tune_frames[i].first || !exits[i].stamp ||
            (int32_t)(exits[i].stamp-tune_frames[i].first)<-2) stamp_error=true;
        log_exit("TUNE F %u %u %u %u %u\\n",i+FIRST_EXIT,tune_frames[i].deadline,
            tune_frames[i].released,tune_frames[i].ready,tune_frames[i].wait_start);
        log_exit("TUNE X %u %u %u %u %u\\n",i+FIRST_EXIT,tune_frames[i].wait_end,
            tune_frames[i].submit,tune_frames[i].first,exits[i].stamp);
    }
''')
    path.write_text(s)
    path=out/'cs_stamp.h'
    s=path.read_text()
    marker='static uint32_t cs_stamp(void) {\n    XP(0) = 0;'
    s=once(s,marker,'static uint32_t cs_stamp(void) {\n    const uint32_t previous=XP(0)&15u;\n    XP(0)=previous&~1u;')
    marker='    XP(0) = 1;\n    return now -'
    path.write_text(once(s,marker,'    XP(0)=previous;\n    return now -'))
    shutil.copyfile(HERE/'first_cs.h',out/'first_cs.h')
    return units


def build(out,data,cache,toolchain):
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
        (fixture/'AWLEAD.BIN').write_bytes(bytes((4,15)))
        mock=gram.host_mock()
        marker='            return gram_service(a,*(const uint32_t *)payload);'
        mock=once(mock,marker,'            return getenv("TUNE_OLD")?0:gram_service(a,*(const uint32_t *)payload);')
        units,app=probe.compile_intro_host(out,units,mock,fixture)
        for label,has_cache,old,one,two in [('stock',False,False,4,15),('old-fw',True,True,0,35),
                                             ('tuned',True,False,4,15),('opposite',True,False,35,0)]:
            extra=fixture/'AWG2451.BIN'
            extra.unlink(missing_ok=True)
            if has_cache: extra.symlink_to(out/'AWG2451.BIN')
            (fixture/'AWLEAD.BIN').write_bytes(bytes((one,two)))
            env=dict(os.environ);env.pop('TUNE_OLD',None)
            if old: env['TUNE_OLD']='1'
            log=subprocess.check_output([app,fixture,'profile-pages'],text=True,env=env)
            (out/f'host-{label}.txt').write_text(log)
            probe.check_images(log)
            n=int(has_cache and not old)
            if f"TUNE SET {one} {two} {n}" not in log or 'EXIT END 0 0 0' not in log:
                raise ValueError(f'wrong timing mode for {label}')
            for tag in ('F','X'):
                rows=re.findall(r'^TUNE '+tag+r' (\d+) (\d+) (\d+) (\d+) (\d+)$',log,re.M)
                if [int(r[0]) for r in rows]!=list(range(2449,2454)) or any(not int(v) for r in rows for v in r):
                    raise ValueError(f'missing {tag} timestamps for {label}: {rows}')
            print(f'{label}: 67 exact frames, 5 complete frame timelines')
    probe.package(out,units,'AWTUNE',toolchain)


if __name__=='__main__':
    cli=argparse.ArgumentParser(description=__doc__)
    cli.add_argument('--output-dir',type=Path,required=True)
    cli.add_argument('--data',type=Path,required=True)
    cli.add_argument('--cache',type=Path,required=True)
    cli.add_argument('--toolchain',type=Path)
    opt=cli.parse_args()
    build(opt.output_dir.resolve(),opt.data.resolve(),opt.cache.resolve(strict=True),opt.toolchain)
