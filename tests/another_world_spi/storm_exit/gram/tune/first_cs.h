/* One independent PIO SM records the first falling CS edge of an accepted
 * transaction. Arm before the service call; discard that sample on BUSY. */
static struct {
    uint32_t deadline, released, ready, wait_start, wait_end, submit, first, hook;
} tune_frames[5];
static uint8_t tune_leads[2];
static bool tune_gram;
static unsigned first_tracking;
static uint32_t first_clock;
#ifndef AW_TRACE_HOST
static void first_init(void) {
    /* At 125 MHz both loops sample CS once per two clocks. If CS starts low,
     * wait for a high before capturing a subsequent fall. RX FIFO is one-shot. */
    const uint16_t code[] = {0x00ca,0x0047,0x0007,0x004b,0x00ca,0x000d,0xa0c1,0x8000,0x000f};
    for (unsigned i=0; i<9; ++i) XP(0x48+4*(7+i))=code[i];
    XSM(1,4)=(13u<<24)|(15u<<12)|(7u<<7);
}
#else
static void first_init(void) {}
#endif
static void first_collect(void) {
    if (!first_tracking) return;
#ifdef AW_TRACE_HOST
    tune_frames[first_tracking-1].first=first_clock;
#else
    if (XP(4)&(1u<<9)) return;
    uint32_t elapsed=~XP(0x24);
    tune_frames[first_tracking-1].first=first_clock + (elapsed*2u+62u)/125u;
    XP(0)=XP(0)&~2u;
#endif
    first_tracking=0;
}
static bool first_arm(unsigned frame) {
    first_collect();
    if (frame<FIRST_EXIT || frame>LAST_EXIT || tune_frames[frame-FIRST_EXIT].first || first_tracking)
        return false;
#ifndef AW_TRACE_HOST
    XP(0)=XP(0)&~2u;
    while (!(XP(4)&(1u<<9))) (void)XP(0x24);
    XSM(1,16)=0xa02b;
    XSM(1,16)=7;
#endif
    first_clock=exit_now();
#ifndef AW_TRACE_HOST
    XP(0)=XP(0)|2u;
#endif
    first_tracking=frame-FIRST_EXIT+1;
    return true;
}
static void first_result(bool armed, unsigned result, uint32_t begin) {
    if (!armed) return;
    if (result==1) {
        tune_frames[first_tracking-1].submit=begin;
        first_collect();
        return;
    }
#ifndef AW_TRACE_HOST
    XP(0)=XP(0)&~2u;
#endif
    first_tracking=0;
}
