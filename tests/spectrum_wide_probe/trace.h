/* Timing of the first non-empty Wide strip. Called only from the foreground APP.
 * The including test supplies wide_now(), the Pico TIMERAWL or a synthetic clock. */
#ifndef SPECTRUM_WIDE_PROBE_TRACE_H
#define SPECTRUM_WIDE_PROBE_TRACE_H
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t guest_frames, guest_elapsed_us, bank_changes, finished, samples, unmatched, errors;
    uint32_t prefetched, early_latches, early_ready, busy_replies;
    uint32_t total_us, bank_us, latch_us, capture_us, read_us, decode_us;
    uint32_t prep_wait_us, ready_wait_us, queue_us, queue_call_us;
    uint32_t early_read_us, early_decode_us;
    uint32_t bank_age_limit, two_frame_samples, source_age_us, source_max_us;
#ifdef SPECTRUM_WIDE_COMPARE_PAIR
    uint32_t pairing,paired,complete,ages[3],maxima[3];
#endif
#ifdef SPECTRUM_WIDE_COMPARE_IDLE
    uint32_t idle,staged,reused,waits,after_bank_us;
#endif
} wide_totals;

typedef struct { uint32_t frame, page, time, published; bool valid; } wide_publication;
typedef struct {
    wide_publication bank;
    uint32_t latch, prepare, ready, first_call, call, read;
    uint32_t capture_us, prepare_us, read_us, early_prepare_us, early_read_us, call_us, busy;
    bool active, prefetched, preparing, ready_valid, called, two_frames_old;
} wide_first;

static struct {
    wide_totals totals;
    wide_publication guest[2];
    unsigned last_page;
    wide_first first;
    uint32_t start,end;
    bool end_valid, sent;
#ifdef SPECTRUM_WIDE_COMPARE_PAIR
    uint32_t publication,source,ages[3],next;
#endif
} wide_trace;

static void wide_guest(bool wide,uint32_t frame,unsigned page,bool finished) {
    if(!wide || wide_trace.totals.finished) return;
    if(finished) {
        if(wide_trace.totals.guest_frames) wide_trace.totals.guest_elapsed_us=wide_now()-wide_trace.start;
        wide_trace.totals.finished=1;wide_trace.first=(wide_first){0};wide_trace.sent=false;
        return;
    }
    wide_publication last=wide_trace.guest[wide_trace.last_page];
    /* The fixture never writes either screen during the measured loop. A repeat
     * with the same FLASH phase has been available since its first publication. */
    const bool retained=last.valid && last.page==page && !((last.frame^frame)&16);
    const uint32_t now=wide_now();
    wide_trace.guest[page]=(wide_publication){frame,page,retained?last.time:now,now,true};
    wide_trace.last_page=page;
    if(!last.valid) wide_trace.start=wide_trace.guest[page].time;
    ++wide_trace.totals.guest_frames;
    if(last.valid && page!=last.page) ++wide_trace.totals.bank_changes;
}

static void wide_latch(uint32_t frame,unsigned page,bool prefetched) {
    if(wide_trace.totals.finished) return;
    wide_first* f=&wide_trace.first;
    *f=(wide_first){.active=true,.prefetched=prefetched,.latch=wide_now()};
    const wide_publication* p=&wide_trace.guest[page];
    if(p->valid && p->frame==frame) f->bank=*p;
    f->two_frames_old=prefetched && wide_trace.guest[wide_trace.last_page].frame-frame==2;
}
static void wide_capture_begin(bool wide,uint32_t frame,unsigned page) {
    if(wide) wide_latch(frame,page,false);
}
static void wide_prefetch(uint32_t frame,unsigned page) {wide_latch(frame,page,true);}
static bool wide_after_end(void) {return wide_trace.end_valid && !wide_trace.sent;}

static void wide_capture_end(bool wide) {
    wide_first* f=&wide_trace.first;
    if(wide && f->active && wide_after_end()) f->capture_us=wide_now()-f->latch;
}
#ifdef SPECTRUM_WIDE_COMPARE_IDLE
static void wide_staged(void) {
    if(!wide_trace.totals.finished) ++wide_trace.totals.staged;
}
static void wide_reused(bool ready) {
    if(!ready || wide_trace.totals.finished) return;
    ++wide_trace.totals.reused;
    // Attribute the source and its age to the real guest selection, never
    // to the speculative decode. No PSRAM read is due at this boundary.
    wide_trace.first.ready=wide_now();
    wide_trace.first.ready_valid=true;
}
#else
#define wide_staged() ((void)0)
#define wide_reused(...) ((void)0)
#endif
static void wide_prepare_begin(void) {
    wide_first* f=&wide_trace.first;
    if(f->active) {f->preparing=true;f->prepare=wide_now();}
}
static void wide_read_begin(void) {
    if(wide_trace.first.preparing) wide_trace.first.read=wide_now();
}
static void wide_read_end(void) {
    wide_first* f=&wide_trace.first;
    if(f->preparing) {
        const uint32_t elapsed=wide_now()-f->read;
        if(wide_after_end()) f->read_us+=elapsed;
        else f->early_read_us+=elapsed;
    }
}
static void wide_prepare_end(bool nonempty) {
    wide_first* f=&wide_trace.first;
    if(!f->preparing) return;
    const uint32_t now=wide_now();
    if(wide_after_end()) f->prepare_us+=now-f->prepare;
    else f->early_prepare_us+=now-f->prepare;
    f->preparing=false;f->ready_valid=nonempty;
    if(nonempty) f->ready=now;
}
static void wide_submit_begin(void) {
    wide_first* f=&wide_trace.first;
    if(!f->ready_valid) return;
    f->call=wide_now();
    if(!f->called) {f->first_call=f->call;f->called=true;}
}
/* A prefetched bank/strip may already be available when SCROLL_END returns.
 * Only the part after that return belongs to the new gap. Times are less
 * than half a TIMERAWL period apart, including across wraparound. */
static uint32_t wide_offset(uint32_t time) {
    const uint32_t delta=time-wide_trace.end;
    return (int32_t)delta>0?delta:0;
}
static void wide_account(const wide_first* f,uint32_t now) {
    wide_totals* t=&wide_trace.totals;
    if(!f->bank.valid) {++t->unmatched;return;}
    const uint32_t bank=wide_offset(f->bank.time), latch=wide_offset(f->latch);
    const uint32_t ready=wide_offset(f->ready), queue=wide_offset(f->first_call);
    const uint32_t total=now-wide_trace.end;
    if(bank>latch || latch>ready || ready>queue || queue>total ||
       f->capture_us+f->prepare_us>ready-latch || f->read_us>f->prepare_us ||
       f->early_read_us>f->early_prepare_us || f->call_us>total-queue) {++t->errors;return;}
    ++t->samples;t->prefetched+=f->prefetched;t->early_latches+=!latch;t->early_ready+=!ready;
    t->two_frame_samples+=f->two_frames_old;
    const uint32_t age=now-f->bank.published;
    t->source_age_us+=age;
    if(age>t->source_max_us) t->source_max_us=age;
    t->busy_replies+=f->busy;
    t->total_us+=total;t->bank_us+=bank;t->latch_us+=latch-bank;
#ifdef SPECTRUM_WIDE_COMPARE_IDLE
    if(bank) {++t->waits;t->after_bank_us+=total-bank;}
#endif
    t->capture_us+=f->capture_us;t->read_us+=f->read_us;t->decode_us+=f->prepare_us-f->read_us;
    t->prep_wait_us+=ready-latch-f->capture_us-f->prepare_us;
    t->ready_wait_us+=queue-ready;t->queue_us+=total-queue;t->queue_call_us+=f->call_us;
    t->early_read_us+=f->early_read_us;t->early_decode_us+=f->early_prepare_us-f->early_read_us;
}
static void wide_submit_end(uint32_t status) {
    wide_first* f=&wide_trace.first;
    if(!f->called) return;
    const uint32_t now=wide_now();
    f->call_us+=now-f->call;
    if(status==2) {++f->busy;return;}
    if(status==1) {
        if(wide_after_end() && !wide_trace.totals.finished) wide_account(f,now);
#ifdef SPECTRUM_WIDE_COMPARE_PAIR
        wide_trace.publication=f->bank.published;
        wide_trace.source=f->bank.frame;
#endif
        wide_trace.sent=true;
    } else ++wide_trace.totals.errors;
    *f=(wide_first){0};
}
#ifdef SPECTRUM_WIDE_COMPARE_PAIR
// The first strip may enter the second slot before the previous transfer
// finishes. Track the next strip and the tail as well, on the same frames.
static void wide_accepted(unsigned strip,uint32_t source,bool paired) {
    wide_totals* t=&wide_trace.totals;
    if(t->finished || !wide_trace.end_valid) return;
    if(strip!=wide_trace.next || source!=wide_trace.source) {++t->errors;return;}
    wide_trace.next=(strip+1)%10;
    if(strip<2 || strip==9) wide_trace.ages[strip==9?2:strip]=wide_now()-wide_trace.publication;
    if(strip!=9) return;
    ++t->complete;
    t->paired+=paired;
    for(unsigned i=0;i<3;++i) {
        const uint32_t age=wide_trace.ages[i];
        t->ages[i]+=age;
        if(age>t->maxima[i]) t->maxima[i]=age;
    }
}
#else
#define wide_accepted(...) ((void)0)
#endif
static void wide_closed(void) {
    /* Empty transactions do not replace the end of the last visible frame.
     * A prefetched candidate remains valid across this fence. */
    if(wide_trace.sent) {
        wide_trace.end=wide_now();wide_trace.end_valid=true;wide_trace.sent=false;
    }
}
#endif
