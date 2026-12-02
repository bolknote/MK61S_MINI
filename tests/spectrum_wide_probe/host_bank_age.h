/* Host services used only by the four-run bank-retention comparison. */
static uint32_t wide_lcd_first,wide_lcd_last,last_source;
static bool have_source;
static uint8_t wide_panel[320*320/2];
static FILE* wide_ay_events;
static void (*wide_guest_out)(z80*,uint16_t,uint8_t);

static void wide_host_out(z80* cpu,uint16_t port,uint8_t value) {
    if(port==0xfffd || port==0xbffd)
        fprintf(wide_ay_events,"%u %04x %02x\n",cpu->io_at,port,value);
    wide_guest_out(cpu,port,value);
}
static void wide_host_loaded(void) {
    char name[1024];path(name,"ay-events.txt");
    wide_ay_events=fopen(name,"w");assert(wide_ay_events);
    wide_guest_out=machine.cpu.port_out;machine.cpu.port_out=wide_host_out;
}
static bool wide_host_present(const mk61_service_color_frame* f) {
    // The second slot accepts a strip before the first transfer ends.
    if(micros_now<wide_lcd_first) return false;
    wide_lcd_first=wide_lcd_last;
    if(wide_lcd_last<micros_now) wide_lcd_last=micros_now;
    wide_lcd_last+=(16u*f->width*f->height+23)/24;
    assert(!((f->x|f->width)&1) && f->x+f->width<=320 && f->y+f->height<=320);
    assert(f->pixel_bytes==f->width*f->height/2);
    for(unsigned y=0;y<f->height;++y)
        memcpy(wide_panel+((f->y+y)*320+f->x)/2,f->pixels+y*f->width/2,f->width/2);
    if(wide_trace.first.active && wide_trace.first.bank.valid && !wide_trace.totals.finished) {
        const uint32_t source=wide_trace.first.bank.frame;
        if(have_source) assert((int32_t)(source-last_source)>0);
        last_source=source;have_source=true;
    }
    return true;
}

static void wide_host_check_history(unsigned limit,uint32_t source) {
    spectrum_pentagon_changes changes={.mode=SPECTRUM_VIDEO_WIDE};
    spectrum state={.pentagon_video=&changes};
    spectrum_app_state app={0};
    active_machine=&state;active_app=&app;
    retain_two_frames=limit==2;
    video_output queued={.mode=SPECTRUM_VIDEO_WIDE,.pending=SPECTRUM_VIDEO_WIDE,
        .saved={.address=RASTER_BASE,.previous=WIDE_REFERENCE,.frames=source-2}};
    for(unsigned age=0;age<=3;++age) {
        state.frames=source+age;bank_memory.paging=age?0:8;
        wide_publish_bank(&queued);
        video_output v=queued;
        changes.strips[1][SPECTRUM_WIDE_STRIPS-1].bottom=1;
        prefetch_wide(&v);assert(!v.prefetched);
        changes.strips[1][SPECTRUM_WIDE_STRIPS-1].bottom=0;
        changes.repaint=2;prefetch_wide(&v);assert(!v.prefetched);changes.repaint=0;
        prefetch_wide(&v);
        assert(v.prefetched==(age<=limit));
        if(v.prefetched) {
            assert(v.saved.frames==source && v.saved.previous_frames==source-2);
            assert(v.saved.address==WIDE_REFERENCE && v.saved.previous==RASTER_BASE && !v.alternate_age);
        }
    }
    active_machine=NULL;active_app=NULL;
}
static void wide_host_finish(void) {
    if(wide_ay_events) assert(!fclose(wide_ay_events));
    char name[1024];path(name,"panel.idx4");
    FILE* panel=fopen(name,"wb");assert(panel);
    assert(fwrite(wide_panel,1,sizeof(wide_panel),panel)==sizeof(wide_panel) && !fclose(panel));
    wide_trace.totals.finished=1;
    for(unsigned limit=1;limit<=2;++limit) {
        wide_host_check_history(limit,15);           // FLASH changes on guest frame 16.
        wide_host_check_history(limit,UINT32_MAX);   // The guest frame counter wraps.
    }
}
