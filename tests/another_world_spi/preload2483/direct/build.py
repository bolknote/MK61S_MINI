"""Host proof: compare to the raw INDEX4 strips directly at their existing PSRAM addresses."""
from pathlib import Path
import tempfile,importlib.util,json,re,subprocess,sys
baseline=Path('.build/aw2483-timing')
out=Path('.build/aw2483-direct').resolve()
out.mkdir(parents=True,exist_ok=True)
if not (baseline/'arm/AWP2482.APP').exists():
 subprocess.run([sys.executable,'tests/another_world_spi/preload2483/timing/build.py'],check=True)
s=importlib.util.spec_from_file_location('aw82','tests/another_world_spi/preload2482/build.py')
m=importlib.util.module_from_spec(s);s.loader.exec_module(m)
for f in ('main.c','video.c','vm.c','meter.h','cs_stamp.h','preload.h','display_storm.cpp','spare.h'):
 (out/f).write_bytes((baseline/f).read_bytes())
f=out/'spare.h';h=f.read_text()
a=h.index('static bool prepare83_snapshot');b=h.index('static bool finish83',a)
original=h[a:b].replace('prepare83_snapshot','prepare_packed_snapshot')
h=h[:a]+original+'''static aw_display_compact *alias_slot;
static uint32_t alias_mask, direct_reads, direct_us;
int seed_read(aw_display_compact *slot,unsigned band,uint8_t *dest) {
    if(slot!=alias_slot || !(alias_mask & (1u<<band))) return 0;
    unsigned offset=(band-seed_first/AW_VIDEO_BAND_ROWS)*AW_VIDEO_BAND_ROWS*AW_VIDEO_STRIDE;
    uint32_t start=exit_now();
    bool ok=store_read(NULL,external.size-seed_bytes+offset,dest,AW_VIDEO_BAND_ROWS*AW_VIDEO_STRIDE);
    direct_us+=exit_now()-start;
    ++direct_reads;
    return ok?1:-1;
}
void seed_replaced(aw_display_compact *slot,unsigned band) {
    if(slot==alias_slot) alias_mask &= ~(1u<<band);
}
static bool prepare83_snapshot(void) {
    if (!candidate) return prepare_packed_snapshot();
    uint32_t start=exit_now();
    alias_slot=pages_display->slot[seed_page];
    alias_mask=0x3ffu<<(seed_first/AW_VIDEO_BAND_ROWS);
    for(unsigned i=0;i<10;++i)pages_display->identities[seed_page][seed_first/AW_VIDEO_BAND_ROWS+i]=0;
    snapshot_frame=scan_frame;
    snapshot_us=exit_now()-start;
    return alias_slot->valid;
}
'''+h[b:]
h=m.once(h,'    if (!candidate && !prepare83_snapshot()) return false;','')
f.write_text(h)
f=out/'main.c';h=f.read_text()
h=m.once(h,'candidate && scan_frame==2482','scan_frame==2482')
h=m.once(h,'                report("PRE PATH','                report("RAW %u %u\\n",direct_reads,direct_us);\n                report("PRE PATH')
h=re.sub(r'static volatile uint8_t parity\[\d+\];\n','',h).replace(' parity[0]=0;','')
f.write_text(h)
f=out/'display_compact.c';h=(m.p.GAME/f.name).read_text().replace('static bool read_band(','''extern int seed_read(aw_display_compact *, unsigned, uint8_t *);
extern void seed_replaced(aw_display_compact *,unsigned);
static bool read_band(''').replace('    const unsigned size = d->band_sizes[band];','    int redirected=seed_read(d,band,d->scratch);\n    if(redirected) return redirected>0;\n    const unsigned size = d->band_sizes[band];').replace('    d->band_sizes[band] = (uint16_t)size;','    seed_replaced(d,band);\n    d->band_sizes[band] = (uint16_t)size;')
f.write_text(h)
units=[out/n if (out/n).exists() else m.p.GAME/n for n in m.p.SOURCES]
(out/'phase-host').unlink(missing_ok=True)
with tempfile.TemporaryDirectory() as work:
 g=Path(work)
 for p in Path('.build/game-library/sd/Games/Another World').resolve().iterdir():
  if p.is_file(): (g/p.name).symlink_to(p)
 for a,b in [('AWPE82.BIN','AWEXIT.BIN'),('AWPS82.BIN','AWSTORM.BIN')]: (g/a).symlink_to(g/b)
 for layout in (0,1):
  for mode in 'AB':
   hashes=m.host(out,units,g,mode,layout)
   ref=(baseline/f'host-B-{layout}.txt').read_text().splitlines()
   assert hashes==[l for l in ref if l.startswith('HASH ')]
   def events(seq):return [r.split()[:5]+r.split()[6:] for r in seq if r.startswith('PRE F ')]
   assert events(ref)==events((out/f'host-{mode}-{layout}.txt').read_text().splitlines())
   print(layout,'raw PSRAM snapshot: 100 pixel comparisons, equal transfers')

m.probe.package(out,units,'AWP2482',None)
meta=out/'arm/AWP2482.json'
f=out/'main.c';original=f.read_text();padding=0
for _ in range(6):
 size=json.loads(meta.read_text())['memory_bytes']
 if 41353<=size<=41356: break
 padding+=41355-size
 assert padding>0
 f.write_text(m.once(original,'int main(void) {',f'static volatile uint8_t parity[{padding}];\nint main(void) {{ parity[0]=0;'))
 m.probe.package(out,units,'AWP2482',None)
assert 41353<=json.loads(meta.read_text())['memory_bytes']<=41356
