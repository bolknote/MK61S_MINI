/* Copy the single visible 2452 window before its display time.
 * The storm cache is retired by 2452. Only its prefix is reused, and the
 * ordinary writeback hook is disabled while those bytes belong to the LCD. */
enum { Q52_BYTES=44*53/2 };
_Static_assert(Q52_BYTES <= offsetof(aw_display_storm,ready), "do not overwrite the live availability flag");
static uint16_t q52_palette[16];
static unsigned q52_retries;
static uint32_t q52_due;
static bool q52_eligible, q52_pending, q52_locked, q52_used, q52_released, q52_sent;
#ifdef AW_TRACE_HOST
static uint8_t q52_reference[Q52_BYTES];
static bool q52_pixels_pending;
#endif

static bool q52_flush(bool block) {
    if (!q52_pending || q52_locked) return true;
    q52_locked=true;
    bool ok=true;
    do {
        if (input.quit || pump_failed) { ok=false;break; }
        if ((int32_t)(mk61_api->millis_ms()-q52_due)>=0) {
            mk61_service_color_frame f={0};
            f.x=170;f.y=60+147;f.width=44;f.height=53;
            f.format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
            f.pixels=(const uint8_t *)(const void *)storm;
            f.pixel_bytes=Q52_BYTES;
            memcpy(f.palette,q52_palette,sizeof(f.palette));
#ifdef AW_TRACE_HOST
            assert(!memcmp(f.pixels,q52_reference,Q52_BYTES));
#endif
            const bool armed=first_arm(2452);
            const uint32_t begin=exit_now();
            unsigned r=services->call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_PRESENT,0,sizeof(f),&f);
            first_result(armed,r,begin);
            if (r==1) {
                q52_pending=false;q52_sent=true;
                tune_frames[3].wait_end=begin;
                exits[3].bytes+=4u*Q52_BYTES;
                exits[3].last_submit=begin;
                pending_frame=2452;
                storm->tail.writeback_batches=0;
#ifdef AW_TRACE_HOST
                if (q52_pixels_pending) {
                    aw_host_check_pixels(deferred_pixels,deferred_palette,2452);
                    q52_pixels_pending=false;
                }
#endif
                break;
            }
            if (r!=2) {ok=false;break;}
            ++q52_retries;
        }
        if (block) pump(NULL);
    } while (block);
    q52_locked=false;
    return ok;
}
