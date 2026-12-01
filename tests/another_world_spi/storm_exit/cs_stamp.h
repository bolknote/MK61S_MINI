/* Time the last rising edge of LCD CS (GPIO13). Since every sampled edge is
 * followed by idle CS until harvest, two PIO clocks per X decrement give the
 * elapsed time independently of when the CPU finished VM/PSRAM work. */
#ifdef AW_TRACE_HOST
extern uint32_t aw_phase_mock_us(void);
#define exit_now aw_phase_mock_us
static uint32_t cs_stamp(void) { return exit_now(); }
static bool cs_begin(void) { return true; }
static void cs_end(void) {}
#else
#define XREG(a) (*(volatile uint32_t *)(uintptr_t)(a))
#define XP(o) XREG(0x50200000u + (o))
#define XSM(n, o) XP(0xc8u + 0x18u * (n) + (o))
#define XRESET (1u << 10)
static bool owned, was_reset;
static uint32_t exit_now(void) { return XREG(0x40054028u); }
static void cs_end(void) {
    if (!owned)
        return;
    XP(0) = 0;
    XREG(0x4000e000u) = XRESET;
    if (!was_reset)
        XREG(0x4000f000u) = XRESET;
    owned = false;
}
static bool cs_begin(void) {
    was_reset = (XREG(0x4000c000u) & XRESET) != 0;
    if (was_reset) {
        XREG(0x4000f000u) = XRESET;
        uint32_t start = exit_now();
        while (!(XREG(0x4000c008u) & XRESET)) {
            if (exit_now() - start > 100) {
                XREG(0x4000e000u) = XRESET;
                return false;
            }
        }
    }
    /* Same ownership check as the four-channel SPI scope. No pin mux writes. */
    bool empty = !XP(0) && XP(4) == 0x0f000f00u && !XP(12) && !XP(0x30) && !XP(0x38) && !XP(0x3c) &&
                 !XP(0x40) && !XP(0x12c) && !XP(0x130) && !XP(0x138) && !XP(0x13c);
    for (unsigned n = 0; n < 4; ++n)
        empty = empty && XSM(n, 0) == 0x10000 && XSM(n, 4) == 0x1f000 && XSM(n, 8) == 0xc0000 &&
                !XSM(n, 12) && XSM(n, 20) == 0x14000000;
    if (!empty) {
        if (was_reset)
            XREG(0x4000e000u) = XRESET;
        return false;
    }
    owned = true;
    static const uint16_t code[] = {
        0x00c2, // high: jmp pin high_tick
        0x0043, //       jmp x-- low
        0x0040, // high_tick: jmp x-- high
        0x00c5, // low: jmp pin rise
        0x0043, //      jmp x-- low
        0xa041, // rise: mov y, x
        0x0040, //       jmp x-- high
    };
    for (unsigned i = 0; i < sizeof(code) / sizeof(code[0]); ++i)
        XP(0x48 + 4 * i) = code[i];
    XSM(0, 4) = (13u << 24) | (6u << 12);
    XSM(0, 16) = 0xa02b; // mov x, ~null
    XSM(0, 16) = 0;      // jmp high
    XP(0) = 1;
    return true;
}
static uint32_t cs_stamp(void) {
    XP(0) = 0;
    const uint32_t now = exit_now();
    XSM(0, 16) = 0xa0c1; // mov isr, x
    XSM(0, 16) = 0x8000; // push noblock
    const uint32_t x = XP(0x20);
    XSM(0, 16) = 0xa0c2; // mov isr, y
    XSM(0, 16) = 0x8000;
    const uint32_t y = XP(0x20);
    XP(0) = 1;
    return now - ((y - x) * 2u + 62u) / 125u;
}
#endif
