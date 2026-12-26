/* Run the actual PENRASTR renderer against a two-slot tape area and a busy LCD. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define SPECTRUM_HIL_PACED(cpu,target_us,now_us,ready_us,resynced) do { \
    (void)(ready_us); \
    assert(!(resynced) && (int32_t)((now_us)-(target_us))<20480); \
} while(0)
#define main spectrum_app_main
#include "../examples/portable-apps/SPECTRUM/main.c"
#undef main

enum { BYTES=128*SPECTRUM_BEAM_ROWS, STRIPS=192/SPECTRUM_BEAM_ROWS };
typedef uint8_t image[STRIPS][BYTES];
static image lcd,first,second;
enum { WSTRIPS=304/16, WBYTES=320*16/2 };
typedef uint8_t wide_image[WSTRIPS][WBYTES];
static wide_image wide_lcd,wide_reference[2];
static bool wide,long_session,slow_psram;
static spectrum guest;
static spectrum_app_state state;
static spectrum_tape cassette;
enum { WORK_BYTES=12800 };
static uint8_t storage[2*SPECTRUM_BEAM_FRAME_BYTES];
static _Alignas(4) uint8_t workspace[WORK_BYTES+1];
static uint8_t* work;
static unsigned reads,writes,traffic_bytes,submits,commits,now,until,overlap,presents;
static unsigned pending_row,pending_strip;
static bool busy,failed,bad_read,bad_write,timed,opened;
static uint8_t fixed[32768],pages[16384],rom[16384],ram[49152];
static unsigned armed_at,armed;

static void pump(void) {now+=30;}
static uint32_t graphics(void) {return 1;}
static const mk61_app_api api={.graphics_begin=graphics,.service=pump};
const mk61_app_api* mk61_api=&api;
static uint32_t call(uint32_t op,uint32_t a,uint32_t b,uint32_t n,void* arg) {
    (void)b;(void)n;
    if(op==MK61_SERVICE_CAPABILITIES) return MK61_SERVICE_CAP_BUFFERS;
    if(op==MK61_SERVICE_MICROS) {
        // Change the guest screen before the first beam fetch.
        if(timed && machine.video_bytes && armed_at!=machine.frames && !machine.video_cell) {
            assert(machine.frame_tstates<(wide?17988-64*224-32:17988));
            armed_at=machine.frames;
            if(slow_psram) ++armed;
            else if(wide) bank_memory.paging=16|((armed++&1)*8);
            else if(++armed%2) memset(fixed,0,16384);
            else for(unsigned i=0;i<16384;++i) fixed[i]=(uint8_t)(i*13+i/32+1);
        }
        return now+=20;
    }
    if(op==MK61_SERVICE_BUFFER) {
        mk61_service_buffer* io=arg;
        const unsigned base=TAPE_BASE+(2u-(uintptr_t)tape->index_context)*SPECTRUM_TAPE_SLOT_BYTES-sizeof(storage);
        assert(io->handle==external && io->offset>=base);
        if(wide) assert(io->size>=100 && io->size<=SPECTRUM_WIDE_BEAM_BYTES);
        else assert(io->size>=128 && io->size<=BYTES && !(io->size&(io->size-1)));
        assert(io->offset-base<=sizeof(storage)-io->size);
        uint8_t* addr=storage+(io->offset-base);
        traffic_bytes+=io->size;
        // A static screen still needs byte comparison with the previous
        // capture. Simulate a scan that takes longer than one guest frame.
        if(slow_psram) now+=wide?1400:2200;
        if(a==MK61_BUFFER_READ) {
            if(bad_read) return 0;
            ++reads;memcpy(io->data,addr,io->size);
        } else {
            assert(a==MK61_BUFFER_WRITE);
            if(bad_write) return 0;
            ++writes;memcpy(addr,io->data,io->size);
        }
        return 1;
    }
    if(op==MK61_SERVICE_COLOR_DISPLAY) {
        if(a==MK61_COLOR_FORMATS) return 1u<<MK61_COLOR_INDEX4;
        if(a==MK61_COLOR_SPI_HZ) return 24000000;
        if(a==MK61_COLOR_END) {opened=false;return 1;}
        if(a==MK61_COLOR_SCROLL_BEGIN) {assert(!opened);opened=true;return 1;}
        assert(opened);
        if(timed && now<until) return 2;
        if(a==MK61_COLOR_SCROLL_END) {
            assert(!pending_row);
            if(failed) {
                failed=false;memset(lcd,0xdd,sizeof(lcd));memset(wide_lcd,0xdd,sizeof(wide_lcd));return 0;
            }
            if(timed && wide) assert(!memcmp(wide_lcd,wide_reference[commits&1],sizeof(wide_lcd)));
            else if(timed) assert(!memcmp(lcd,commits%2?second:first,sizeof(lcd)));
            ++commits;opened=false;
            return 1;
        }
        assert(a==MK61_COLOR_PRESENT);
        ++presents;
        if(busy) return 2;
        const mk61_service_color_frame* f=arg;
        assert((f->format&~MK61_COLOR_PRESERVE_OUTSIDE)==MK61_COLOR_INDEX4);
        const unsigned width=wide?320:256,top=wide?8:64;
        assert(f->width==width && f->pixel_bytes==width*f->height/2 && f->x==(320-width)/2);
        // A geometry change may cancel a Wide strip after its first window.
        // A full repaint starts at the top even in that case.
        if(f->y==top && !(f->format&MK61_COLOR_PRESERVE_OUTSIDE)) pending_row=0;
        assert(f->y>=top && f->y<320-top && (f->y-top)%16==pending_row);
        if(!wide) assert(f->height==16);
        else if(pending_row==12) assert(f->height==4);
        else if(pending_row==6 || !(f->format&MK61_COLOR_PRESERVE_OUTSIDE)) assert(f->height==6);
        else assert(f->height==8);
        if(pending_row) assert(f->format&MK61_COLOR_PRESERVE_OUTSIDE);
        if(!(f->format&MK61_COLOR_PRESERVE_OUTSIDE)) {
            memset(lcd,0,sizeof(lcd));memset(wide_lcd,0,sizeof(wide_lcd));
        }
        unsigned strip=(f->y-top)/16;
        if(!pending_row) pending_strip=strip;
        assert(strip==pending_strip);
        memcpy((wide?wide_lcd[strip]:lcd[strip])+pending_row*width/2,f->pixels,f->pixel_bytes);
        if(machine.video_bytes) ++overlap;
        pending_row+=f->height;
        if(pending_row==16) {pending_row=0;++submits;}
        until=now+(width*f->height*2+2)/3; // RGB565 at 24 MHz, rounded up
        return 1;
    }
    if(op==MK61_SERVICE_DISPLAY && a==MK61_SERVICE_DISPLAY_FRAMEBUFFER) {
        mk61_service_framebuffer* f=arg;f->pixels=work;f->bytes=WORK_BYTES;return 1;
    }
    if(op==MK61_SERVICE_AUDIO_STREAM) {
        assert(a==MK61_AUDIO_PSG_CONFIG_OPEN || a==MK61_AUDIO_CLOSE);
        return a==MK61_AUDIO_CLOSE?1:2;
    }
    if(op==MK61_SERVICE_DEBUG_WRITE) return 1;
    if(op==MK61_SERVICE_KEYBOARD) {
        assert(now<(long_session?700000000u:2000000u));
        memset(arg,0,32);
        const unsigned stop=slow_psram?80:long_session?30000:0;
        if(stop?machine.frames>=stop:commits>=3) ((uint8_t*)arg)[27/8]|=1u<<(27&7);
        return 1;
    }
    assert(false);return 0;
}
static const mk61_app_services common={.call=call};
static void reset(void) {
    reads=writes=traffic_bytes=submits=commits=now=until=overlap=pending_row=presents=0;
    timed=opened=busy=failed=bad_read=bad_write=wide=false;
    armed=armed_at=0;
    memset(storage,0x55,sizeof(storage));
    memset(work,0xa5,WORK_BYTES);
    memset(lcd,0x77,sizeof(lcd));
    memset(wide_lcd,0x77,sizeof(wide_lcd));
    memset(&state,0,sizeof(state));memset(&guest,0,sizeof(guest));
    active_machine=&guest;active_app=&state;
    machine.memory=&bank_memory;bank_memory.extended=true;bank_memory.control=1;
    services=&common;tape=&cassette;external=1;
}
static void draw(raster_output* r) {
    for(unsigned i=0;r->next!=RASTER_IDLE;++i) {
        // Each Wide pass can take BEGIN, 19 prepares, 39 windows and END.
        // On failed END the repaint uses the existing transaction.
        assert(i<2*(3*WSTRIPS+3));
        assert(raster_present(work,r));
    }
    assert(!opened);
    for(unsigned i=SPECTRUM_VIDEO_WORK_BYTES;i<WORK_BYTES;++i) assert(work[i]==0xa5);
}
static void capture(raster_output* r,const image data) {
    pentagon_raster_arm(r,work,now);
    assert(machine.video_bytes && !machine.beam_geometry_changed);
    for(unsigned i=0;i<STRIPS;++i) {
        memcpy(machine.video_bytes,data[i],BYTES);
        assert(machine.video_store(machine.video_context,i,machine.video_bytes));
    }
    spectrum_raster_end(&machine);pentagon_raster_finish(r);
}
static void texture(image dst,unsigned seed) {
    for(unsigned y=0;y<STRIPS;++y)
        for(unsigned i=0;i<BYTES;++i)
            dst[y][i]=(uint8_t)(i*17+(i>>4)+y*29+seed*(1+i/64));
}
static void traffic(void) {
    reset();
    raster_output r={.next=RASTER_IDLE,.clear=true};
    texture(first,1);texture(second,17);
    capture(&r,first);draw(&r);
    assert(!memcmp(first,lcd,sizeof(lcd)) && submits==STRIPS);
    assert(reads==11 && writes==11);
    printf("16C textured first frame %u reads %u writes\n",reads,writes);
    reads=writes=submits=0;
    capture(&r,first);draw(&r);
    assert(!memcmp(first,lcd,sizeof(lcd)) && !submits && reads==11 && !writes);
    printf("16C unchanged texture %u reads %u writes\n",reads,writes);
    // Index 57 is outside the sampled signature. A collision must still repaint.
    first[7][57]^=128;
    capture(&r,first);draw(&r);
    assert(!memcmp(first,lcd,sizeof(lcd)) && submits==1);
    reads=writes=submits=traffic_bytes=0;
    for(unsigned i=0;i<STRIPS;++i)
        for(unsigned x=0;x<BYTES;++x) second[i][x]=(uint8_t)(i+(x&127));
    capture(&r,second);draw(&r);
    assert(!memcmp(second,lcd,sizeof(lcd)) && submits==STRIPS);
    assert(traffic_bytes==22*128);
    printf("16C repeated rows %u bytes\n",traffic_bytes);
    second[1][10]^=8;
    capture(&r,second);draw(&r);
    assert(!memcmp(second,lcd,sizeof(lcd)) && submits==STRIPS+1);
    for(unsigned i=0;i<STRIPS;++i)
        for(unsigned x=0;x<BYTES;++x) second[i][x]=(uint8_t)(i+(x&3));
    reads=writes=submits=0;
    capture(&r,second);draw(&r);
    assert(!memcmp(second,lcd,sizeof(lcd)) && submits==STRIPS && !reads && !writes);
    capture(&r,second);draw(&r);
    assert(!memcmp(second,lcd,sizeof(lcd)) && submits==STRIPS && !reads && !writes);
    printf("16C repeated four-byte cells %u reads %u writes\n",reads,writes);
    // Alternating shared and replaced strips exercise both physical copies.
    reads=writes=traffic_bytes=submits=0;
    for(unsigned n=0;n<128;++n) {
        for(unsigned i=0;i<STRIPS;++i) if((n*13+i*5)%7<3)
            second[i][(n*31+i*37)%BYTES]^=(uint8_t)(1+n);
        capture(&r,second);draw(&r);
        assert(!memcmp(second,lcd,sizeof(lcd)));
    }
    // The old two full copies took 4584 transfers for the same 658 changes.
    assert(submits==658 && reads+writes<=2547 && traffic_bytes<=2547*BYTES);
    printf("16C 128 sparse frames: %u LCD strips, %u reads %u writes, %u bytes\n",
           submits,reads,writes,traffic_bytes);
}
static void periodic_rows(void) {
    reset();
    raster_output r={.next=RASTER_IDLE,.clear=true};
    for(unsigned period=2;period<=8;period*=2) {
        texture(first,period);
        const unsigned block=128*period;
        for(unsigned strip=0;strip<STRIPS;++strip)
            for(unsigned pos=block;pos<BYTES;pos+=block) memcpy(first[strip]+pos,first[strip],block);
        reads=writes=traffic_bytes=submits=0;
        capture(&r,first);draw(&r);
        assert(submits==STRIPS && !memcmp(lcd,first,sizeof(lcd)));
        assert(traffic_bytes==2*(STRIPS-1)*block);
        printf("16C period %u rows: %u bytes\n",period,traffic_bytes);
        // A single changed pixel at the end must invalidate the short prefix.
        first[3][BYTES-1]^=1; submits=0;
        capture(&r,first);draw(&r);
        assert(submits==1 && !memcmp(lcd,first,sizeof(lcd)));
        assert(r.bytes[r.bank][3]==BYTES);
    }
}
static void pipeline(void) {
    reset();
    raster_output r={.next=RASTER_IDLE,.clear=true};
    texture(first,3);texture(second,4);
    memcpy(second[0],first[0],BYTES);memcpy(second[9],first[9],BYTES);
    capture(&r,first);
    pentagon_raster_arm(&r,work,now);assert(!machine.video_bytes);
    while(r.next<5) assert(raster_present(work,&r));
    pentagon_raster_arm(&r,work,now);assert(!machine.video_bytes);
    while(r.next<6 || !r.ready) assert(raster_present(work,&r));
    busy=true;
    assert(raster_present(work,&r) && r.ready && r.next==6);
    capture(&r,second);
    assert(r.pending && r.ready && !memcmp(work,first[6],BYTES));
    pentagon_raster_arm(&r,work,now);assert(!machine.video_bytes);
    busy=false;failed=true;
    for(unsigned i=0;!commits;++i) {assert(i<64);assert(raster_present(work,&r));}
    assert(!memcmp(first,lcd,sizeof(lcd)) && submits==2*STRIPS);
    assert(!r.pending && r.next==0);
    draw(&r);
    assert(!memcmp(second,lcd,sizeof(lcd)) && submits==3*STRIPS-2);
    // A discarded partial capture cannot replace even the first pinned strip.
    pentagon_raster_arm(&r,work,now);
    for(unsigned i=0;i<5;++i) assert(raster_store(&r,i,first[i]));
    machine.beam_geometry_changed=true;
    spectrum_raster_end(&machine);pentagon_raster_finish(&r);
    assert(r.next==RASTER_IDLE && !r.pending);
    unsigned before=submits;
    capture(&r,second);draw(&r);
    assert(!memcmp(second,lcd,sizeof(lcd)) && submits==before);
    pentagon_raster_arm(&r,work,now);
    bad_read=true;assert(!raster_store(&r,1,second[1]));bad_read=false;
    bad_write=true;assert(!raster_store(&r,2,first[2]));
    spectrum_raster_end(&machine);
    puts("16C pending snapshot, LCD BUSY, failed END, geometry cancellation and memory errors PASS");
}
static bool memory_read(void* ctx,uint32_t at,uint8_t* out,uint32_t count) {
    if(ctx) {
        assert(at+count<=8*SPECTRUM_BANK_BYTES);
        memcpy(out,(uint8_t*)ctx+at,count);
    } else memset(out,0,count);
    return true;
}
static bool memory_write(void* ctx,uint32_t at,const uint8_t* in,uint32_t count) {
    if(ctx) {
        assert(at+count<=8*SPECTRUM_BANK_BYTES);
        memcpy((uint8_t*)ctx+at,in,count);
    }
    return true;
}
static bool memory_clear(void* ctx,uint32_t at,uint32_t count) {
    (void)ctx;(void)at;(void)count;return true;
}
static void init_guest(uint8_t* backing) {
    reset();
    spectrum_init(&machine,ram,rom);
    uint8_t* tails[]={fixed+15360,fixed+31744};
    uint8_t* runs[]={pages,pages+8192,pages+10240,pages+14336};
    assert(spectrum_memory_init_fragmented(&bank_memory,fixed,fixed+16384,tails,runs,64,
        (spectrum_memory_io){backing,memory_read,memory_write,memory_clear}));
    spectrum_attach_memory(&machine,&bank_memory);
    machine.cpu.port_out(&machine.cpu,0xeff7,1);
}
static void planes(void) {
    static uint8_t backing[8*SPECTRUM_BANK_BYTES];
    init_guest(backing);
    for(unsigned i=4*SPECTRUM_BANK_BYTES;i<sizeof(backing);++i)
        backing[i]=(uint8_t)(i*13+i/256+17*(i/SPECTRUM_BANK_BYTES));
    memcpy(fixed,backing+5*SPECTRUM_BANK_BYTES,SPECTRUM_BANK_HEAP_BYTES);
    // Alternate banks mid-line. The shadow screen alone exceeds the 16 KiB
    // cache. A dirty page must be read from SRAM before eventual eviction.
    uint8_t* dirty=spectrum_memory_external_byte(&bank_memory,6*SPECTRUM_BANK_BYTES+31,true);
    assert(dirty);*dirty^=0xff;
    const uint8_t changed=*dirty;
    bool seen[256]={0};
    machine.beam_io=true;
    for(unsigned y=0;y<192;++y) {
        unsigned split=1+y%31;
        uint8_t row[128];
        bank_memory.paging=0;
        assert(spectrum_beam_span(&machine,SPECTRUM_VIDEO_16C,y,0,split,1,row,NULL));
        bank_memory.paging=8;
        assert(spectrum_beam_span(&machine,SPECTRUM_VIDEO_16C,y,split,32,1,row,NULL));
        for(unsigned x=0;x<32;++x) for(unsigned plane=0;plane<4;++plane) {
            unsigned bank=(x<split?4:6)+(plane&1);
            unsigned offset=(y/64)*2048+(y%8)*256+((y/8)%8)*32+x+(plane/2)*8192;
            uint8_t v=bank==6 && offset==31?changed:backing[bank*SPECTRUM_BANK_BYTES+offset];
            seen[v]=true;
            unsigned left=(v&7)|((v&64)>>3),right=((v>>3)&7)|((v&128)>>4);
            assert(row[4*x+plane]==(left<<4|right));
        }
    }
    for(unsigned i=0;i<256;++i) assert(seen[i]);
    assert(!bank_memory.fault && bank_memory.writebacks==1 && bank_memory.loads==36);
    uint8_t reference[512],group[512];
    for(unsigned screen=0;screen<2;++screen) {
        bank_memory.paging=screen*8;
        for(unsigned y=0;y<192;y+=4) {
            for(unsigned line=0;line<4;++line)
                assert(spectrum_beam_span(&machine,SPECTRUM_VIDEO_16C,y+line,0,32,1,reference+line*128,NULL));
            assert(spectrum_beam_span(&machine,SPECTRUM_VIDEO_16C,y,0,32,4,group,NULL));
            assert(!memcmp(reference,group,sizeof(group)));
        }
    }
    assert(!spectrum_beam_span(&machine,SPECTRUM_VIDEO_16C,1,0,32,4,group,NULL));
    assert(!spectrum_beam_span(&machine,SPECTRUM_VIDEO_16C,0,1,32,4,group,NULL));
    assert(!bank_memory.fault);
    puts("16C four-row page reads match individual rows on both screens PASS");
    puts("16C all pixel pairs, split rows, dirty cache and both screens in 36 page loads PASS");
}
static void run_session(bool static_screen) {
    machine.cpu.halted=true;machine.cpu.pc=0x8001;machine.cpu.sp=0xbfff;
    timed=true;slow_psram=static_screen;
    emulate_session();
    slow_psram=false;
    assert(commits>=3 && !opened && !machine.video_bytes && !bank_memory.fault);
    if(!static_screen) {assert(overlap);return;}
    assert(submits==(wide?WSTRIPS:STRIPS));
    assert(machine.frames>=80 && machine.frames<=82 && armed<machine.frames);
    printf("%s slow PSRAM and static screen, %u scans in %u guest frames PASS\n",
           wide?"Wide":"16C",armed,machine.frames);
}
static void session(bool static_screen) {
    init_guest(NULL);
    memset(first,0,sizeof(first));
    for(unsigned i=0;i<16384;++i) fixed[i]=(uint8_t)(i*13+i/32+1);
    for(unsigned i=0;i<3;++i) {
        mk61_service_color_frame f;
        assert(spectrum_video_strip(&machine,SPECTRUM_VIDEO_16C,i,work,&f));
        memcpy(second+4*i,f.pixels,4*BYTES);
    }
    if(static_screen) memcpy(first,second,sizeof(first));
    run_session(static_screen);
    if(static_screen) return;
    printf("16C paced session %u LCD strips submitted during the next guest capture, %u guest frames PASS\n",
           overlap,machine.frames);
}

static uint8_t banks[8*SPECTRUM_BANK_BYTES];
static unsigned wide_address(unsigned screen,unsigned y,unsigned col,bool attr) {
    const unsigned middle=y>=64 && y<256,line=y-(y<64?0:middle?64:256);
    const unsigned bank=4+2*screen+middle;
    const unsigned plane=col<8?24+col:col<40?8192+col-8:col-32;
    unsigned row;
    if(attr) row=(y<64?0x1000:middle?0x1800:0x1300)+32*(line/8);
    else row=(y>=256?0x1800:0)+(line/64)*2048+(line%8)*256+((line/8)%8)*32;
    return bank*SPECTRUM_BANK_BYTES+row+plane;
}
static void wide_refresh(void) {
    spectrum_memory_invalidate(&bank_memory,4*SPECTRUM_BANK_BYTES,4*SPECTRUM_BANK_BYTES);
    memcpy(fixed,banks+5*SPECTRUM_BANK_BYTES,SPECTRUM_BANK_BYTES);
}
static void wide_init(bool flash) {
    init_guest(banks);
    machine.cpu.port_out(&machine.cpu,0xeff7,SPECTRUM_VIDEO_WIDE);
    wide=true;
    uint32_t rng=123;
    for(unsigned i=4*SPECTRUM_BANK_BYTES;i<sizeof(banks);++i) {
        rng=rng*1664525u+1013904223u;banks[i]=(uint8_t)(rng>>24);
    }
    for(unsigned screen=0;screen<2;++screen)
        for(unsigned y=0;y<304;y+=8) for(unsigned x=0;x<48;++x) {
            uint8_t* attr=&banks[wide_address(screen,y,x,true)];
            *attr=(*attr&(flash?0xf8:0x78))|(((*attr>>3)^7)&7);
        }
    wide_refresh();
}
// Compare all 320 x 304 pixels against the original bank bytes, independent
// of the renderer's 3-cell scaler, FLASH conversion and row compression.
static void wide_reference_span(wide_image dst,unsigned screen,unsigned y,unsigned first_x,unsigned last_x) {
    uint8_t* row=dst[y/16]+(y%16)*160;
    for(unsigned x=first_x;x<last_x;++x) {
        unsigned pixel=(6*x+3)/5;
        uint8_t bits=banks[wide_address(screen,y,pixel/8,false)];
        uint8_t attr=banks[wide_address(screen,y,pixel/8,true)];
        bool ink=(bits&(128u>>(pixel%8)))!=0;
        if((machine.frames&16) && (attr&128)) ink=!ink;
        uint8_t color=(((ink?attr:attr>>3)&7)|((attr&64)>>3));
        if(!(x&1)) row[x/2]=(uint8_t)(color<<4);
        else row[x/2]|=color;
    }
}
enum { PRIMARY, SHADOW, ALTERNATING, SPLIT };
static void wide_capture_frame(raster_output* r,unsigned pattern,wide_image expected) {
    pentagon_raster_arm(r,work,now);
    assert(machine.video_bytes && r->mode==SPECTRUM_VIDEO_WIDE && r->strips==WSTRIPS);
    machine.beam_io=true;
    for(unsigned y=0;y<304;++y) {
        uint8_t* row=machine.video_bytes+y%16*spectrum_beam_row_bytes(r->mode);
        unsigned split=pattern==SPLIT?1+y%15:16;
        unsigned screen=pattern==SHADOW || (pattern==ALTERNATING && y%2);
        bank_memory.paging=16|(screen*8);
        assert(spectrum_beam_span(&machine,r->mode,y,0,split,1,row,NULL));
        wide_reference_span(expected,screen,y,0,split*20);
        if(split<16) {
            bank_memory.paging=24;
            assert(spectrum_beam_span(&machine,r->mode,y,split,16,1,row,NULL));
            wide_reference_span(expected,1,y,split*20,320);
        }
        if(y%16==15) assert(machine.video_store(machine.video_context,y/16,machine.video_bytes));
    }
    machine.beam_io=false;
    spectrum_raster_end(&machine);pentagon_raster_finish(r);
}
static void wide_frame(raster_output* r,unsigned pattern) {
    wide_capture_frame(r,pattern,wide_reference[0]);
    draw(r);
    assert(!memcmp(wide_lcd,wide_reference[0],sizeof(wide_lcd)));
}
static void wide_count(const char* label) {
    printf("Wide %s: %u LCD strips, %u reads %u writes, %u bytes\n",label,submits,reads,writes,traffic_bytes);
    reads=writes=traffic_bytes=submits=0;
}
static void wide_traffic(void) {
    wide_init(true);
    raster_output r={.next=RASTER_IDLE,.clear=true};
    wide_frame(&r,PRIMARY);
    assert(submits==19 && reads==17 && writes==17 && traffic_bytes==34*868);
    wide_count("texture");
    wide_frame(&r,PRIMARY);
    assert(!submits && reads==17 && !writes && traffic_bytes==17*868);
    wide_count("unchanged");
    for(unsigned n=0;n<128;++n) {
        for(unsigned i=0;i<WSTRIPS;++i) if((n*13+i*5)%7<3) {
            // Flip a retained pixel in each changed strip, including 16..18.
            unsigned y=i*16+(n*7+i)%16,col=3*((n+5*i)%16);
            banks[wide_address(0,y,col,false)]^=128;
        }
        wide_refresh();wide_frame(&r,PRIMARY);
    }
    assert(submits==1042 && reads+writes<=3109 && traffic_bytes<=2698612);
    wide_count("128 sparse frames");
    // Vary only the source pixels dropped by the 384 -> 320 scaler.
    const uint8_t hidden[]={0x20,0x82,8};
    for(unsigned y=0;y<304;++y)
        for(unsigned x=0;x<48;++x) banks[wide_address(0,y,x,false)]^=hidden[x%3];
    wide_refresh();wide_frame(&r,PRIMARY);
    assert(!submits && !writes);
    wide_count("discarded pixels");
    wide_frame(&r,ALTERNATING);
    assert(submits==19 && traffic_bytes==38*SPECTRUM_WIDE_BEAM_BYTES);
    wide_count("different attributes on every row");
    wide_frame(&r,SPLIT);
    machine.frames=16;wide_frame(&r,SPLIT);
    machine.frames=32;wide_frame(&r,SHADOW);
    reads=writes=traffic_bytes=submits=0;
    memset(banks,0x16,sizeof(banks));wide_refresh();wide_frame(&r,PRIMARY);
    assert(submits==19 && traffic_bytes==34*100);
    wide_count("repeated rows");
    memset(banks,0,sizeof(banks));wide_refresh();wide_frame(&r,PRIMARY);
    assert(submits==19 && !reads && !writes);
    wide_count("solid");
    for(unsigned y=0;y<304;++y)
        for(unsigned x=0;x<48;++x) {
            banks[wide_address(0,y,x,false)]=255;
            banks[wide_address(0,y,x,true)]=7;
        }
    wide_refresh();wide_frame(&r,PRIMARY);
    assert(submits==19 && !reads && !writes);
}
static void wide_masks(void) {
    uint8_t raw[SPECTRUM_WIDE_BEAM_BYTES],packed[sizeof(raw)],out[WBYTES],expected[WBYTES];
    for(unsigned n=2;n<=32;++n) {
        for(unsigned i=0;i<32;++i) {
            if(i<n) memset(raw+48*i,(int)(i+1),48);
            else memcpy(raw+48*i,raw+48*(i-2),48);
        }
        assert(spectrum_wide_beam_expand(expected,raw,sizeof(raw)));
        unsigned size=spectrum_wide_beam_pack(packed,raw);
        assert(size==(n<32?48*n+4:sizeof(raw)));
        assert(spectrum_wide_beam_expand(out,packed,size) && !memcmp(out,expected,WBYTES));
        if(n==32) continue;
        memset(packed+size-4,0,4);
        assert(!spectrum_wide_beam_expand(out,packed,size));
        memset(packed+size-4,0xff,4);
        assert(!spectrum_wide_beam_expand(out,packed,size));
    }
    assert(!spectrum_wide_beam_expand(out,packed,0));
    assert(!spectrum_wide_beam_expand(out,packed,sizeof(raw)+1));
    puts("Wide 2..32 plane rows, malformed masks and size bounds PASS");
}
static void wide_pipeline(void) {
    wide_init(true);
    raster_output r={.next=RASTER_IDLE,.clear=true};
    wide_capture_frame(&r,PRIMARY,wide_reference[0]);
    while(!r.ready) assert(raster_present(work,&r));
    busy=true;
    assert(raster_present(work,&r) && r.clear && !r.lcd_row);
    busy=false;
    assert(raster_present(work,&r) && !r.clear && r.ready && r.lcd_row==6);
    busy=true;
    assert(raster_present(work,&r) && r.ready && !r.next && r.lcd_row==6);
    busy=false;
    assert(raster_present(work,&r) && r.ready && !r.next && r.lcd_row==12);
    assert(raster_present(work,&r) && !r.ready && r.next==1);
    while(r.next<13) assert(raster_present(work,&r));
    pentagon_raster_arm(&r,work,now);assert(!machine.video_bytes);
    while(r.next<14 || !r.ready) assert(raster_present(work,&r));
    busy=true;
    assert(raster_present(work,&r) && r.ready && r.next==14 && !r.lcd_row);
    busy=false;
    assert(raster_present(work,&r) && r.ready && r.next==14 && r.lcd_row==8);
    busy=true;
    assert(raster_present(work,&r) && r.ready && r.next==14 && r.lcd_row==8);
    machine.frames=16;
    wide_capture_frame(&r,SPLIT,wide_reference[1]);
    assert(r.pending && r.ready && !memcmp(work,wide_reference[0][14],WBYTES));
    pentagon_raster_arm(&r,work,now);assert(!machine.video_bytes);
    busy=false;failed=true;
    for(unsigned i=0;!commits;++i) {assert(i<80);assert(raster_present(work,&r));}
    assert(submits==2*WSTRIPS && !memcmp(wide_lcd,wide_reference[0],sizeof(wide_lcd)));
    draw(&r);
    assert(!memcmp(wide_lcd,wide_reference[1],sizeof(wide_lcd)));
    // Cancel a partial frame and reuse the same workspace across both geometries.
    pentagon_raster_arm(&r,work,now);
    machine.cpu.port_out(&machine.cpu,0xeff7,SPECTRUM_VIDEO_16C);
    assert(machine.beam_geometry_changed);
    spectrum_raster_end(&machine);pentagon_raster_finish(&r);
    assert(r.next==RASTER_IDLE && !r.pending);
    wide=false;texture(first,51);capture(&r,first);draw(&r);
    assert(!memcmp(first,lcd,sizeof(lcd)));
    machine.cpu.port_out(&machine.cpu,0xeff7,SPECTRUM_VIDEO_WIDE);
    wide=true;wide_frame(&r,SPLIT);
    puts("Wide LCD BUSY, pending frame, failed END, FLASH, EFF7 and 16C round trip PASS");
}
static void solid_strip(raster_output* r,unsigned i,unsigned color_index) {
    memset(machine.video_bytes,color_index*17,wide?SPECTRUM_WIDE_BEAM_BYTES:BYTES);
    assert(machine.video_store(machine.video_context,i,machine.video_bytes));
    assert(r->captured==i+1);
}
static void streaming(bool use_wide) {
    if(use_wide) wide_init(false); else init_guest(NULL);
    raster_output r={.next=RASTER_IDLE,.clear=true};
    pentagon_raster_arm(&r,work,now);
    for(unsigned i=0;i<r.strips;++i) solid_strip(&r,i,1);
    spectrum_raster_end(&machine);pentagon_raster_finish(&r);draw(&r);
    assert(commits==1 && r.valid);
    // The test clock advances 20 us on a read. Both admission paths
    // must decline a late capture across a 32-bit timer wrap.
    now=20;
    pentagon_raster_arm(&r,work,now+19-RASTER_SLICE_US);
    assert(!machine.video_bytes);
    pentagon_raster_retry_arm(&r,work,now+19-RASTER_SLICE_US);
    assert(!machine.video_bytes);
    pentagon_raster_retry_arm(&r,work,now+20-RASTER_SLICE_US);
    assert(machine.video_bytes);
    assert(!r.captured && raster_step(work,&r,0,1) && !opened);
    const unsigned before=submits;
    for(unsigned i=0;i<r.strips;++i) {
        solid_strip(&r,i,i%2?1:2);
        if(!i) {
            busy=true;
            for(unsigned k=0;k<4;++k) assert(raster_step(work,&r,0,1));
            assert(r.ready && !r.next && r.streaming && submits==before);
            busy=false;
            assert(raster_step(work,&r,0,RASTER_HALF_FRAME_US+1));
            assert(r.ready && submits==before);
        }
        for(unsigned k=0;k<5;++k) assert(raster_step(work,&r,0,1));
        assert(r.streaming && r.next==i+1 && commits==1 && opened);
        assert(submits==before+1+i/2);
        const uint8_t* pixels=wide?wide_lcd[i]:lcd[i];
        for(unsigned j=0;j<(wide?WBYTES:BYTES);++j) assert(pixels[j]==(i%2?0x11:0x22));
    }
    // Even a completely scanned image cannot commit before the frame ends.
    spectrum_raster_end(&machine);pentagon_raster_finish(&r);
    assert(!r.pending && !r.streaming && r.next==r.strips);
    failed=true;
    draw(&r);
    assert(commits==2);
    pentagon_raster_arm(&r,work,now);
    solid_strip(&r,0,3);
    for(unsigned k=0;k<3;++k) assert(raster_step(work,&r,0,1));
    assert((wide?wide_lcd[0][0]:lcd[0][0])==0x33 && r.streaming && opened);
    if(wide) assert(r.ready && r.lcd_row==8);
    machine.cpu.port_out(&machine.cpu,0xeff7,wide?SPECTRUM_VIDEO_16C:SPECTRUM_VIDEO_WIDE);
    const unsigned sent=presents;
    assert(machine.beam_geometry_changed && raster_step(work,&r,0,1) && presents==sent);
    spectrum_raster_end(&machine);pentagon_raster_finish(&r);
    assert(!r.ready && !r.streaming && !r.pending && !r.valid);
    failed=true;
    draw(&r);
    assert(commits==3 && !pending_row);
    for(unsigned i=0;i<r.strips;++i) {
        const uint8_t* pixels=wide?wide_lcd[i]:lcd[i];
        for(unsigned j=0;j<(wide?WBYTES:BYTES);++j) assert(pixels[j]==(i%2?0x11:0x22));
    }
    printf("%s live strips, unchanged rows, queue busy, END retry and EFF7 rollback PASS\n",
           wide?"Wide":"16C");
}
static void early_capture(bool use_wide) {
    if(use_wide) wide_init(false); else reset();
    const unsigned mode=use_wide?SPECTRUM_VIDEO_WIDE:SPECTRUM_VIDEO_16C;
    const unsigned count=use_wide?WSTRIPS:STRIPS,limit=use_wide?5:6;
    const unsigned start=use_wide?3620:17988;
    raster_output r={.mode=mode,.next=count-limit-1,.strips=count,.selected=true,.valid=true};
    assert(!pentagon_raster_tail(&r));
    r.same[0]=1u; // Already submitted rows cannot reduce the remaining cost.
    assert(!pentagon_raster_tail(&r));
    r.same[0]|=1u<<(count-1);
    assert(pentagon_raster_tail(&r));
    r.valid=false;assert(!pentagon_raster_tail(&r));
    r.valid=true;
    machine.frame_tstates=start;
    pentagon_raster_retry_arm(&r,work,now);assert(!machine.video_bytes);
    machine.frame_tstates=start-1;
    r.pending=true;pentagon_raster_retry_arm(&r,work,now);assert(!machine.video_bytes);
    r.pending=false;
    r.mode=use_wide?SPECTRUM_VIDEO_16C:SPECTRUM_VIDEO_WIDE;
    pentagon_raster_retry_arm(&r,work,now);assert(!machine.video_bytes);
    r.mode=mode;
    pentagon_raster_retry_arm(&r,work,now);
    assert(machine.video_bytes && !machine.video_cell && machine.beam_mode==mode);
    machine.video_cell=1;
    pentagon_raster_retry_arm(&r,work,now);assert(machine.video_cell==1);
    spectrum_raster_end(&machine);
    printf("%s sparse tail, first-fetch boundary and pending capture PASS\n",use_wide?"Wide":"16C");
}
static void same_slice(bool use_wide) {
    for(unsigned scenario=0;scenario<3;++scenario) {
        raster_output r={.next=RASTER_IDLE,.clear=true,.guard_us=100,.submit_guard_us=200};
        if(use_wide) {
            wide_init(true);
            wide_capture_frame(&r,PRIMARY,wide_reference[0]);
        } else {
            reset();texture(first,3);capture(&r,first);
        }
        assert(raster_present(work,&r) && r.selected && !r.ready);
        busy=scenario==1;
        // The mock clock advances 20 us on the post-prepare timestamp.
        // At exactly the submission guard no second operation is allowed.
        now=UINT32_MAX-10;
        assert(raster_step(work,&r,now+(scenario==2?220:221),now));
        assert(presents==(scenario==2?0u:1u));
        if(scenario) {
            assert(r.ready && !r.next && !r.lcd_row);
            busy=false;
            assert(raster_step(work,&r,now+300,now));
        }
        if(use_wide) assert(r.ready && !r.next && r.lcd_row==6);
        else assert(!r.ready && r.next==1);
        draw(&r);
        if(use_wide) assert(!memcmp(wide_reference[0],wide_lcd,sizeof(wide_lcd)));
        else assert(!memcmp(first,lcd,sizeof(lcd)));
    }
    printf("%s single submission, busy retry, deadline and timer wrap PASS\n",use_wide?"Wide":"16C");
}
static void drain_tail(bool use_wide) {
    raster_output r={.next=RASTER_IDLE,.clear=true,.guard_us=3000,.submit_guard_us=1400};
    if(use_wide) {
        wide_init(true);
        wide_capture_frame(&r,PRIMARY,wide_reference[0]);
    } else {
        reset();texture(first,3);texture(second,4);
        capture(&r,first);
    }
    const unsigned start=use_wide?14:6;
    while(r.next<start || !r.ready) assert(raster_present(work,&r));
    // No spare time. Until capture starts the ordinary guard still applies.
    now=1000;
    assert(raster_step(work,&r,now-1,now) && r.ready && r.next==start);
    pentagon_raster_arm(&r,work,now);
    assert(machine.video_bytes);
    busy=true;
    assert(raster_step(work,&r,now-1,now) && r.ready && r.next==start);
    busy=false;
    for(unsigned i=start;i<r.strips;++i) {
        if(!r.ready) assert(raster_step(work,&r,now-1,now) && r.ready && r.next==i);
        if(use_wide) assert(raster_step(work,&r,now-1,now) && r.ready && r.next==i && r.lcd_row==8);
        assert(raster_step(work,&r,now-1,now) && !r.ready && r.next==i+1);
    }
    // A failed END must not allow a full repaint on the audio budget.
    failed=true;
    assert(raster_step(work,&r,now-1,now) && r.repainted && !r.next);
    const unsigned before=reads;
    assert(raster_step(work,&r,now-1,now) && !r.ready && reads==before);
    assert(r.guard_us==3000 && r.submit_guard_us==1400);
    if(use_wide) wide_capture_frame(&r,SHADOW,wide_reference[1]);
    else capture(&r,second);
    for(unsigned i=0;!commits;++i) {assert(i<64);assert(raster_present(work,&r));}
    if(use_wide) assert(!memcmp(wide_reference[0],wide_lcd,sizeof(wide_lcd)));
    else assert(!memcmp(first,lcd,sizeof(lcd)));
    draw(&r);
    if(use_wide) assert(!memcmp(wide_reference[1],wide_lcd,sizeof(wide_lcd)));
    else assert(!memcmp(second,lcd,sizeof(lcd)));
    printf("%s drains the previous tail during capture, defers retries and preserves pacing guards PASS\n",
           use_wide?"Wide":"16C");
}
static void raster_slices(bool wide) {
    if(wide) wide_init(false);else init_guest(NULL);
    assert(pentagon_raster_slice(&machine)==2048);
    raster_output r={.next=RASTER_IDLE};
    pentagon_raster_arm(&r,work,now);
    assert(machine.video_bytes);
    const unsigned origin=spectrum_pentagon_beam_start(machine.beam_mode),blank=wide?32:68;
    for(unsigned phase=0;phase<spectrum_frame_cycles(&machine);++phase) {
        machine.frame_tstates=phase;
        const unsigned n=pentagon_raster_slice(&machine);
        assert(n && n<=2048);
        if(phase+n>=origin) {
            assert((phase+n-origin)%(8*224)==8*224-blank);
            assert(phase+n<=spectrum_frame_cycles(&machine)+(wide?4:0));
        }
    }
    spectrum_raster_end(&machine);
    printf("%s CPU slices end in horizontal blanking at all 71680 starting phases PASS\n",wide?"Wide":"16C");
}
static void wide_session(bool static_screen) {
    wide_init(false);
    const char* longer=getenv("SPECTRUM_RASTER_LONG");
    long_session=!static_screen && longer && !strcmp(longer,"1");
    for(unsigned i=0;i<2;++i)
        for(unsigned y=0;y<304;++y) wide_reference_span(wide_reference[i],static_screen?0:i,y,0,320);
    run_session(static_screen);
    if(static_screen) return;
    // fbcbfd25 committed 5999 frames with this synthetic SPI clock.
    if(long_session) assert(machine.frames==30000 && commits>5999);
    printf("Wide paced session: %u guest frames, %u LCD commits, %u strips during the next capture, %u bytes PASS\n",
           machine.frames,commits,overlap,traffic_bytes);
}
int main(void) {
    for(unsigned slot=0;slot<2;++slot) {
        work=workspace+slot; // The framebuffer ABI does not promise word alignment.
        cassette.index_context=(void*)(uintptr_t)slot;
        traffic();periodic_rows();pipeline();early_capture(false);same_slice(false);drain_tail(false);
        wide_traffic();wide_pipeline();early_capture(true);same_slice(true);drain_tail(true);
        streaming(false);streaming(true);
    }
    work=workspace;
    planes();session(false);session(true);wide_masks();raster_slices(false);raster_slices(true);wide_session(true);wide_session(false);
    return 0;
}
