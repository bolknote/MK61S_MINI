"""Compare identical 80-row updates with snapshot work before or after 2482."""
from pathlib import Path
import importlib.util
import json
import re
import subprocess
import sys
import tempfile

HERE=Path(__file__).resolve().parent
loader=importlib.util.spec_from_file_location('aw82', HERE.parents[1]/'preload2482/build.py')
base=importlib.util.module_from_spec(loader)
loader.loader.exec_module(base)
out=Path('.build/aw2483-timing').resolve()
baseline=Path('.build/aw2483')
if not (baseline/'arm/AWP2482.APP').exists():
    subprocess.run([sys.executable,HERE.parent/'build.py'],check=True)
out.mkdir(parents=True,exist_ok=True)
for name in ('main.c','video.c','vm.c','meter.h','cs_stamp.h','preload.h','display_storm.cpp','spare.h'):
    (out/name).write_bytes((baseline/name).read_bytes())
f=out/'spare.h'
h=f.read_text()
start=h.index('    aw_display_compact *slot =')
end=h.index('    memcpy(slot->palette',start)
body=h[start:end].replace('    for (unsigned i','    uint32_t begin = exit_now();\n    for (unsigned i')
body=base.once(body,'        if (!store_read','        uint32_t t = exit_now();\n        if (!store_read')
body=base.once(body,' ||\n            !aw_display_band_store', ''') return SPARE_FAILURE;
        read_us += exit_now()-t;
        t=exit_now();
        if (!aw_display_band_store''')
body=base.once(body,'        pages_display->identities','        pack_us += exit_now()-t;\n        pages_display->identities')
insert=h.index('static bool finish83')
h=h[:insert]+'''static uint32_t snapshot_us, read_us, pack_us, snapshot_frame;
static bool prepare83_snapshot(void) {
'''+body+'''    snapshot_us=exit_now()-begin;
    snapshot_frame=scan_frame;
    return true;
}

'''+h[insert:start]+'''    if (!candidate && !prepare83_snapshot()) return false;
    aw_display_compact *slot = pages_display->slot[seed_page];
'''+h[end:]
f.write_text(h)
f=out/'main.c'
h=f.read_text()
h=re.sub(r'static volatile uint8_t parity\[\d+\];\n','',h).replace(' parity[0]=0;','')
for clause in ['candidate && scan_frame == 2483','candidate && scan_frame >= 2475','candidate && scan_frame==2483']:
    h=base.once(h,clause,clause.replace('candidate && ',''))
h=base.once(h,'    if (scan_frame==2483','    if (candidate && scan_frame==2482 && !prepare83_snapshot()) return false;\n    if (scan_frame==2483')
h=base.once(h,'                report("PRE PATH','                report("SNAP %u %u %u %u\\n",snapshot_frame,snapshot_us,read_us,pack_us);\n                report("PRE PATH')
f.write_text(h)
units=[out/n if (out/n).exists() else base.p.GAME/n for n in base.p.SOURCES]
(out/'phase-host').unlink(missing_ok=True)
with tempfile.TemporaryDirectory() as work:
    g=Path(work)
    for p in Path('.build/game-library/sd/Games/Another World').resolve().iterdir():
        if p.is_file(): (g/p.name).symlink_to(p)
    for alias,name in [('AWPE82.BIN','AWEXIT.BIN'),('AWPS82.BIN','AWSTORM.BIN')]:
        (g/alias).symlink_to(g/name)
    for side in (0,1):
        ref=(baseline/f'host-B-{side}.txt').read_text().splitlines()
        for v in 'AB':
            assert base.host(out,units,g,v,side)==[l for l in ref if l.startswith('HASH ')]
            lines=(out/f'host-{v}-{side}.txt').read_text().splitlines()
            def signature(seq): return [r.split()[:5]+r.split()[6:] for r in seq if r.startswith('PRE F ')]
            assert signature(lines)==signature(ref)
            assert any(r.startswith('SNAP '+('2482' if v=='B' else '2483')+' ') for r in lines)
            print(v,side,'100 LCD frames, same SPI payloads',flush=True)
base.probe.package(out,units,'AWP2482',None)
meta=out/'arm/AWP2482.json'
padding=0
for _ in range(5):
    size=json.loads(meta.read_text())['memory_bytes']
    if 41353<=size<=41356: break
    padding+=41355-size
    assert padding>0
    f.write_text(base.once(h,'int main(void) {',f'static volatile uint8_t parity[{padding}];\nint main(void) {{ parity[0]=0;'))
    base.probe.package(out,units,'AWP2482',None)
assert 41353<=json.loads(meta.read_text())['memory_bytes']<=41356
