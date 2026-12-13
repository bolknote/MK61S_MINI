/* Diagnostic ZXVIDEO.APP. Four fresh launches in the same SD folder select
 * REPEAT, ALTERN, ALTERN, REPEAT. The resident can sample GRAM before F10. */
#include <stdint.h>
#include <string.h>
#ifdef SPECTRUM_WIDE_COMPARE_IDLE
#ifndef SPECTRUM_WIDE_COMPARE_PAIR
#define SPECTRUM_WIDE_COMPARE_PAIR 1
#endif
static unsigned idle_decode;
#define SPECTRUM_WIDE_IDLE idle_decode
#endif
#ifdef SPECTRUM_WIDE_COMPARE_PAIR
#define SPECTRUM_WIDE_COMPARE_BANK_AGE
static unsigned pair_frames;
#define SPECTRUM_WIDE_PAIR pair_frames
#else
// Keep the two older experiments on their original transaction schedule.
#define SPECTRUM_WIDE_PAIR 0
#endif
#ifdef SPECTRUM_WIDE_COMPARE_BANK_AGE
static unsigned retain_two_frames;
#define SPECTRUM_WIDE_RETAIN_TWO_FRAMES retain_two_frames
#ifdef SPECTRUM_WIDE_PROBE_HOST
static void wide_host_loaded(void);
#endif
#else
// Keep the original REPEAT/ALTERN comparison on its one-frame policy.
#define SPECTRUM_WIDE_RETAIN_TWO_FRAMES 0
#endif
static inline uint32_t pacing_clock_us(void);
#define wide_now pacing_clock_us
#include "trace.h"

static void run_wide_fixture(void);
#define SPECTRUM_WIDE_OBSERVE(event,...) wide_##event(__VA_ARGS__)
#define SPECTRUM_HIL_AFTER_FILE() do { if(file_id==MK61_SERVICE_INVALID_ID) run_wide_fixture(); goto done; } while(0)
#ifdef SPECTRUM_WIDE_COMPARE_IDLE
#include "wide_idle.c"
#else
#include "../../examples/portable-apps/SPECTRUM/main.c"
#endif

enum { RUNS=4 };
#ifdef SPECTRUM_WIDE_COMPARE_IDLE
enum { RECORD_MAGIC=0x34474257, RECORD_WORDS=44 }; /* WBG4 */
#elif defined(SPECTRUM_WIDE_COMPARE_PAIR)
enum { RECORD_MAGIC=0x33474257, RECORD_WORDS=39 }; /* WBG3 */
#else
enum { RECORD_MAGIC=0x32474257, RECORD_WORDS=30 }; /* WBG2 */
#endif
typedef struct { uint32_t magic,run;wide_totals totals;uint32_t check; } wide_record;
_Static_assert(sizeof(wide_record)==RECORD_WORDS*4,"Wide trace file format changed");

static uint32_t record_check(const wide_record* record) {
    uint32_t hash=2166136261u;
    const uint8_t* bytes=(const uint8_t*)record;
    for(unsigned i=0;i<offsetof(wide_record,check);++i) hash=(hash^bytes[i])*16777619u;
    return hash;
}
static void run_wide_fixture(void) {
    static const char log[]="TRACE.BIN";
    uint32_t size;
    if(!file_size(log,&size) || size!=RUNS*sizeof(wide_record)) {
        status_event("WIDE missing TRACE.BIN\n");return;
    }
    wide_record record;
    const wide_record empty={0};
    unsigned slot=RUNS;
    for(unsigned i=0;i<RUNS;++i) {
        if(!file_call(MK61_FILE_BYTES_READ,log,&record,i*sizeof(record),sizeof(record))) {
            status_event("WIDE trace read failed\n");return;
        }
        if(!memcmp(&record,&empty,sizeof(record))) {
            if(slot==RUNS) slot=i;
        } else if(slot!=RUNS || record.magic!=RECORD_MAGIC || record.run!=i+1 || record.check!=record_check(&record)) {
            status_event("WIDE invalid trace record\n");return;
        }
    }
    if(slot==RUNS) {status_event("WIDE four runs recorded\n");return;}
#ifdef SPECTRUM_WIDE_COMPARE_PAIR
#ifdef SPECTRUM_WIDE_COMPARE_IDLE
    pair_frames=1;
    idle_decode=slot==1 || slot==2;
#else
    pair_frames=slot==1 || slot==2;
#endif
    retain_two_frames=1;
    strcpy(snapshot_path,"RUN.SZX");
#elif defined(SPECTRUM_WIDE_COMPARE_BANK_AGE)
    retain_two_frames=slot==1 || slot==2;
    strcpy(snapshot_path,"REPEAT.SZX");
#else
    strcpy(snapshot_path,slot==0 || slot==3?"REPEAT.SZX":"ALTERN.SZX");
#endif
    if(!load_snapshot(MK61_SERVICE_INVALID_ID)) return;
#if defined(SPECTRUM_WIDE_COMPARE_BANK_AGE) && defined(SPECTRUM_WIDE_PROBE_HOST)
    wide_host_loaded();
#endif
    memset(&wide_trace,0,sizeof(wide_trace));
#ifdef SPECTRUM_WIDE_COMPARE_IDLE
    wide_trace.totals.idle=idle_decode;
#endif
    wide_trace.totals.bank_age_limit=1+SPECTRUM_WIDE_RETAIN_TWO_FRAMES;
#ifdef SPECTRUM_WIDE_COMPARE_PAIR
    wide_trace.totals.pairing=pair_frames;
#endif
    started=true;emulate();
    if(!wide_trace.totals.finished) {status_event("WIDE fixture interrupted\n");return;}
    record=(wide_record){.magic=RECORD_MAGIC,.run=slot+1,.totals=wide_trace.totals};
    record.check=record_check(&record);
    if(!file_call(MK61_FILE_BYTES_WRITE,log,&record,slot*sizeof(record),sizeof(record))) {
        status_event("WIDE trace write failed\n");return;
    }
    status_event("WIDE trace saved\n");
}
