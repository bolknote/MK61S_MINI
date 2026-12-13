#include <assert.h>
#include <stdint.h>
#include <string.h>

static uint32_t clock_us,origin;
static uint32_t wide_now(void) {return clock_us;}
static void at(uint32_t t) {clock_us=origin+t;}
#include "trace.h"

static void exercise(uint32_t start) {
    origin=start;
    memset(&wide_trace,0,sizeof(wide_trace));
    at(0);wide_guest(true,1,0,false);wide_capture_begin(true,1,0);
    at(1);wide_capture_end(true);wide_prepare_begin();
    at(2);wide_prepare_end(true);wide_submit_begin();wide_submit_end(1);
    at(100);wide_closed();
    /* A transaction with no changed strips must not restart the gap clock. */
    at(102);wide_capture_begin(true,1,0);wide_capture_end(true);wide_prepare_begin();
    at(108);wide_prepare_end(false);wide_closed();
    at(112);wide_guest(true,2,1,false);
    at(118);wide_guest(true,3,1,false); /* already available at 112 */
    at(120);wide_capture_begin(true,3,1);
    at(123);wide_capture_end(true);
    at(126);wide_prepare_begin();
    at(129);wide_read_begin();at(134);wide_read_end();
    at(139);wide_prepare_end(true);
    at(145);wide_submit_begin();at(148);wide_submit_end(2);
    at(160);wide_submit_begin();at(164);wide_submit_end(1);
    wide_totals t=wide_trace.totals;
    assert(t.samples==1 && t.total_us==64 && t.bank_us==12 && t.latch_us==8 && t.capture_us==3);
    assert(t.read_us==5 && t.decode_us==8 && t.prep_wait_us==3 && t.ready_wait_us==6);
    assert(t.queue_us==19 && t.queue_call_us==7 && t.busy_replies==1 && !t.unmatched && !t.errors);
    assert(t.source_age_us==46 && t.source_max_us==46); // The repeated frame itself was published at 118.
#ifdef SPECTRUM_WIDE_COMPARE_PAIR
    wide_accepted(0,3,false);
#ifdef SPECTRUM_WIDE_COMPARE_IDLE
    assert(t.waits==1 && t.after_bank_us==52);
    wide_staged();wide_reused(false);
    assert(wide_trace.totals.staged==1 && !wide_trace.totals.reused);
#endif
    at(165);
    for(unsigned i=1;i<10;++i) wide_accepted(i,3,false);
    t=wide_trace.totals;
    assert(t.complete==1 && t.paired==0 && t.ages[0]==46 && t.ages[1]==47 && t.ages[2]==47);
#endif

    /* Prefetch a previous guest bank while the last visible frame still owns the LCD. */
    at(166);wide_guest(true,4,0,false);
    at(168);wide_guest(true,5,1,false);
    at(170);wide_prefetch(4,0);
    at(172);wide_prepare_begin();
    at(174);wide_read_begin();at(179);wide_read_end();
    at(187);wide_prepare_end(true);
    at(200);wide_closed();
    at(203);wide_submit_begin();at(208);wide_submit_end(1);
    t=wide_trace.totals;
    assert(t.samples==2 && t.total_us==72 && t.queue_us==24 && t.ready_wait_us==9);
    assert(t.prefetched==1 && t.early_ready==1 && t.early_latches==1);
    assert(t.read_us==5 && t.decode_us==8 && t.early_read_us==5 && t.early_decode_us==10);
    assert(t.queue_call_us==12 && t.busy_replies==1 && !t.errors && !t.unmatched);
#ifdef SPECTRUM_WIDE_COMPARE_PAIR
    for(unsigned i=0;i<10;++i) wide_accepted(i,4,true);
    t=wide_trace.totals;
    assert(t.complete==2 && t.paired==1 && t.ages[2]==89 && t.maxima[0]==46 && t.maxima[2]==47);
#endif

    /* First band empty, second band visible. FLASH starts a new availability period. */
    at(210);wide_closed();
    at(215);wide_guest(true,16,1,false);
    at(220);wide_capture_begin(true,16,1);wide_capture_end(true);
    at(225);wide_prepare_begin();at(228);wide_prepare_end(false);
    at(235);wide_prepare_begin();at(239);wide_prepare_end(true);
    at(240);wide_submit_begin();wide_submit_end(1);
    t=wide_trace.totals;
    assert(t.samples==3 && t.total_us==102 && t.bank_us==17 && t.decode_us==15 && t.prep_wait_us==15);
    at(245);wide_closed();wide_guest(true,17,1,true);
    at(270);wide_prefetch(16,1);wide_prepare_begin();wide_prepare_end(true);wide_submit_begin();wide_submit_end(1);
    assert(wide_trace.totals.finished && wide_trace.totals.samples==3 && !wide_trace.totals.errors);
}
int main(void) {
    exercise(0);exercise(UINT32_MAX-130);return 0;
}
