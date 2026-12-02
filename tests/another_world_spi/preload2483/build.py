"""Build the 2483 A/B for the resident one-rebase panel driver."""
import importlib.util
import json
from pathlib import Path
import tempfile

HERE=Path(__file__).resolve().parent
loader=importlib.util.spec_from_file_location('aw82', HERE.parent/'preload2482/build.py')
base=importlib.util.module_from_spec(loader)
loader.loader.exec_module(base)
out=Path('.build/aw2483').resolve()
out.mkdir(exist_ok=True,parents=True)
game=Path('.build/game-library/sd/Games/Another World').resolve()
units=base.sources(out,True,True)
src=out/'main.c'
text=src.read_text()
once=base.once
text=once(text,'#include "preload.h"', '#ifdef AW_TRACE_HOST\n#define SPARE_FAILURE (fprintf(stderr,"spare failed line %d frame %u rows %u\\n",__LINE__,scan_frame,seed_rows), false)\n#else\n#define SPARE_FAILURE false\n#endif\n#include "preload.h"')
text=once(text,'#include "preload.h"', '#include "preload.h"\n#include "spare.h"')
text=once(text,'    if (candidate && scan_frame >= 2479', '''    if (candidate && scan_frame >= 2475 && scan_frame <= 2478) {ctx=(void *)pixels; wait=stage83;}
    if (candidate && scan_frame==2483 && !finish83(pixels,palette)) return false;
    if (scan_frame >= 2479''')
# Reserve the first (and only) rebase in this firmware for the measured scene.
text=once(text,'static bool stage_exit_strip(void) {','static bool stage_exit_strip(void) {\n    if (scan_frame < 2475) { storm_exit.enabled=false; return true; }')
text=once(text,'EXTERNAL_BYTES + reserve[tier]', 'EXTERNAL_BYTES + reserve[tier] + 12800u')
text=once(text,'list_bytes, external.size, NULL','list_bytes, external.size - seed_bytes, NULL')
text=once(text,'static bool page_rect(', 'static unsigned seed_first;\nstatic bool page_rect(')
text=once(text,'    if (storm_exit.clipping) {', """    if (candidate && scan_frame == 2483) {
        const unsigned top = y > seed_first ? y : seed_first;
        const unsigned bottom = y + height < seed_first + 80 ? y + height : seed_first + 80;
        if (top >= bottom) return true;
        pixels += (top-y)*(width/2);
        y = top;
        height = bottom-top;
    }
    if (storm_exit.clipping) {""")
src.write_text(text)
(out/'spare.h').write_text((HERE/'spare.h').read_text().replace('return false;', 'return SPARE_FAILURE;'))
(out/'phase-host').unlink(missing_ok=True)
with tempfile.TemporaryDirectory() as work:
    g=Path(work)
    for path in game.iterdir():
        if path.is_file(): (g/path.name).symlink_to(path)
    for alias,name in [('AWPE82.BIN','AWEXIT.BIN'),('AWPS82.BIN','AWSTORM.BIN')]:
        (g/alias).symlink_to(g/name)
    reference=[l for l in Path('.build/aw2482/reference/host-A-0.txt').read_text().splitlines() if l.startswith('HASH ')]
    for mode in 'AB':
        for swap in (0,1):
            assert base.host(out,units,g,mode,swap)==reference
            log=(out/f'host-{mode}-{swap}.txt').read_text()
            assert ('PRE PATH '+str(int(mode=='B'))+' 0') in log.splitlines()
            print(mode,swap,'100 LCD images passed',flush=True)
base.probe.package(out,units,'AWP2482',None)
meta=out/'arm/AWP2482.json'
original=src.read_text()
padding=0
for _ in range(4):
    size=json.loads(meta.read_text())['memory_bytes']
    if size==41356: break
    padding+=41356-size
    assert padding>0
    src.write_text(once(original,'int main(void) {',f'static volatile uint8_t parity[{padding}];\nint main(void) {{ parity[0]=0;'))
    base.probe.package(out,units,'AWP2482',None)
assert 41353 <= json.loads(meta.read_text())['memory_bytes'] <= 41356
