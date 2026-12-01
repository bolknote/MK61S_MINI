"""Apply the experimental final-black latch to a copy of the retail entry point."""


def prepare(source):
    def replace(old, new):
        nonlocal source
        if source.count(old) != 1:
            raise ValueError(f"Unexpected Another World source at {old!r}")
        source = source.replace(old, new)

    marker = "static void pump(void *ctx);"
    replace(marker, marker + """
static bool storm_exit_enabled, exit_latch_pending;
static unsigned exit_intro_frame, exit_black_page;
static uint32_t exit_black_deadline;
static bool finish_exit_latch(bool block);
""")
    marker = "    if (pages_ready && storm->ready && (storm->pending"
    replace(marker, """    if (exit_latch_pending && !input.quit && !pump_failed && !finish_exit_latch(false))
        pump_failed = true;
""" + marker)
    marker = "static bool page_rect(void *ctx,"
    replace(marker, """/* Do not enter the latch recursively through the audio/keyboard pump. */
static bool finish_exit_latch(bool block) {
    exit_latch_pending = false;
    const unsigned result = page_latch_at(NULL, exit_black_page, exit_black_deadline, block);
    if (result == 1) pages_display->visible = exit_black_page;
    if (result == 2) exit_latch_pending = true;
    return result != 0;
}

static bool schedule_exit_black(unsigned page) {
    if (!page_select(NULL, page)) return false;
    pages_display->selected = page;
    exit_black_page = page;
    exit_black_deadline = last_frame;
    exit_latch_pending = true;
    return finish_exit_latch(false);
}
""" + marker)
    marker = "    const bool intro = vm->part == AW_STORM_PART;"
    replace(marker, marker + """
    /* Finish the promised black display before either page can be touched. */
    if (exit_latch_pending && !finish_exit_latch(true)) return false;
    if (!intro && exit_intro_frame) storm_exit_enabled = false;
    const bool final_black = storm_exit_enabled && intro && exit_intro_frame++ == 2450;
""")
    marker = "        const bool shown = storm->ready && intro"
    replace(marker, """        /* Both solid pages must still be resident. Verify the live VM frame
         * before omitting its ordinary synchronous wait and page update. */
        const unsigned white = pages_display->visible;
        const unsigned black = white ^ 1u;
        const bool defer_black = final_black && white < 2 && pages_display->solid[white] == 1 &&
            pages_display->slot[white]->valid && pages_display->solid[black] == 0 &&
            pages_display->slot[black]->valid &&
            aw_storm_frame_hash(pixels, palette) == storm->tail.black_hash;
        const bool shown = defer_black ? schedule_exit_black(black) : storm->ready && intro""")
    marker = "                    storm_lcd.wait = wait_for_storm_125;"
    replace(marker, marker + "\n                    storm_exit_enabled = true;")
    marker = "    scroll_ready = scroll_disabled = pages_available = false;"
    replace(marker, marker + """
    exit_intro_frame = 0;
    storm_exit_enabled = exit_latch_pending = false;
""")
    return source
