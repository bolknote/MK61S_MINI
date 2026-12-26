#include "spectrum.h"
#include <string.h>

static bool low_ram(const spectrum_memory* m) {
    return SPECTRUM_HAS_PENTAGON && m && m->extended && (m->control&8) && !m->overlay;
}
static bool mapped_disk(const spectrum* s) {
    return !SPECTRUM_HAS_TIMEX_2068 && s->disk.mapped && (s->disk.cache || s->disk.direct_rom[s->disk.mode] ||
        (s->memory && (s->memory->rom_banks[0] || s->memory->paged_rom)));
}
#if !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
static __attribute__((noinline)) void watch_write_window(z80* z,unsigned window) {
    z->write_map[window]=NULL;
    uint8_t** pages=z->write_pages+window*16;
    for(unsigned i=0;i<6;++i)pages[i]=pages[i+8]=NULL;
}
#endif
#if SPECTRUM_HAS_PENTAGON_VIDEO && !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
static void pentagon_watch_map(spectrum* s,spectrum_pentagon_changes* changes) {
    const unsigned mode=spectrum_pentagon_video_mode(s);
    changes->windows=0;
    if(mode!=changes->mode) {changes->mode=mode;changes->repaint=3;}
    if(!mode) return;
    const unsigned bank=(s->memory->paging&8)?7:5;
    if(mode==SPECTRUM_VIDEO_16C && bank!=changes->bank) changes->repaint=3;
    changes->bank=bank;
    changes->upper=spectrum_memory_upper_bank(s->memory);
    if(bank==5 || mode==SPECTRUM_VIDEO_WIDE) changes->windows|=2;
    if((changes->upper|1u)==bank || (mode==SPECTRUM_VIDEO_WIDE && (changes->upper&~3u)==4))
        changes->windows|=8;
    for(unsigned window=1;window<4;window+=2) if(changes->windows&(1u<<window)) {
        if(mode==SPECTRUM_VIDEO_16C) watch_write_window(&s->cpu,window);
        else {
            s->cpu.write_map[window]=NULL;
            memset(s->cpu.write_pages+window*16,0,16*sizeof(*s->cpu.write_pages));
        }
    }
}

static unsigned bitmap_row(unsigned offset) {
    return ((offset>>5)&192)|((offset>>2)&56)|((offset>>8)&7);
}

static void pentagon_dirty(spectrum_pentagon_changes* changes,unsigned bank,unsigned address) {
    unsigned x=address&31,at=address&8191,strip,y,rows=1;
    if(changes->mode==SPECTRUM_VIDEO_16C) {
        if(at>=SPECTRUM_BITMAP_BYTES) return;
        y=bitmap_row(at);strip=y/64;y%=64;
    } else {
        // The central 32 cells are stored in the upper half of each bank.
        // The two wings occupy columns 24..31 and 8..15 of the lower half.
        if(address&8192) x+=8;
        else if(x>=24) x-=24;
        else if(x>=8 && x<16) x+=32;
        else return;
        if(bank&1) {
            if(at<6144) y=64+bitmap_row(at);
            else if(at<6912) {y=64+((at-6144)/32)*8;rows=8;}
            else return;
        } else if(at<2048) y=bitmap_row(at);
        else if(at>=0x1800) {
            y=256+bitmap_row(at-0x1800);
            if(y>=304) return;
        } else if(at>=0x1000 && at<0x1100) {y=((at-0x1000)/32)*8;rows=8;}
        else if(at>=0x1300 && at<0x13c0) {y=256+((at-0x1300)/32)*8;rows=8;}
        else return;
        strip=y/SPECTRUM_WIDE_STRIP_ROWS;y%=SPECTRUM_WIDE_STRIP_ROWS;
        // The scaler emits a group of 20 LCD pixels per three cells.
        spectrum_video_include_cell(&changes->strips[(bank>>1)&1][strip],x/3,y,rows);
        return;
    }
    for(unsigned page=0;page<2;++page)
        spectrum_video_include_cell(&changes->strips[page][strip],x,y,rows);
}
#endif
void spectrum_refresh_map(spectrum* s) {
    z80* z=&s->cpu;
    z->contention_mask=spectrum_is_128(s) && (s->memory->paging&1)?0x4000:0xc000;
    if(s->memory && s->memory->paged_rom)s->rom=NULL;
    if(s->memory && s->memory->rom_banks[0]) s->rom=s->memory->rom;
    z->read_map[0]=mapped_disk(s)?(s->disk.mode==SPECTRUM_DISK_BETA?s->disk.direct_rom[SPECTRUM_DISK_BETA]:NULL):
        low_ram(s->memory)?NULL:s->rom;
    z->write_map[0]=NULL;
    for(unsigned i=1;i<3;++i) {
        uint8_t* bytes=s->memory?spectrum_memory_fixed(s->memory,i==1?5:2):s->ram+(i-1)*16384;
        z->read_map[i]=z->write_map[i]=bytes;
    }
    z->read_map[3]=s->memory?spectrum_memory_mapped(s->memory,false):s->ram+32768;
    z->write_map[3]=s->memory?spectrum_memory_mapped(s->memory,true):s->ram+32768;
    spectrum_memory_map_pages(s->memory,z->read_pages,z->write_pages);
    if(!SPECTRUM_HAS_TIMEX_2068) spectrum_disk_map_pages(s,z->read_pages,z->write_pages);
    for(unsigned window=0;window<4;++window) {
        const uint8_t* const from=z->read_map[window];
        uint8_t* const to=z->write_map[window];
        for(unsigned page=0;page<16;++page) {
            const unsigned i=window*16+page;
            if(from) z->read_pages[i]=from+page*1024;
            if(to) z->write_pages[i]=to+page*1024;
        }
    }
#if !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
    if(SPECTRUM_HAS_TIMEX && s->hicolor) {
        unsigned windows=0;
        const unsigned mode=spectrum_timex_mode(s);
        if((mode==SPECTRUM_VIDEO_HICOLOR || mode==SPECTRUM_VIDEO_HIRES) && !spectrum_is_pentagon(s)) {
            const unsigned paging=s->memory?s->memory->paging:0;
            // Only the fixed bank has native video bytes in SRAM.
            // Watch its two CPU aliases, leaving the shadow screen's
            // bank-cache path available for an ordinary full snapshot.
            if(!(paging&8)) {
                watch_write_window(z,1);windows=2;
                if((paging&7)==5) {watch_write_window(z,3);windows|=8;}
            }
        }
        s->hicolor->windows=(uint8_t)windows;
    }
#endif
#if SPECTRUM_HAS_PENTAGON_VIDEO && !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
    if(s->pentagon_video) pentagon_watch_map(s,s->pentagon_video);
#endif
#if SPECTRUM_HAS_TIMEX_2068
    spectrum_timex_map(s);
#endif
}

#if !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
void spectrum_hicolor_watch(spectrum* s,spectrum_hicolor_changes* changes) {
    if(changes) *changes=(spectrum_hicolor_changes){0};
    if(changes || s->hicolor) {s->hicolor=changes;spectrum_refresh_map(s);}
}
void spectrum_hicolor_dirty(spectrum_hicolor_changes* changes,unsigned offset) {
    spectrum_video_damage* d=&changes->strips[offset>>11];
    const unsigned x=offset&31,y=((offset>>8)&7)|((offset>>2)&56);
    spectrum_video_include_cell(d,x,y,1);
}
#endif

#if SPECTRUM_HAS_PENTAGON_VIDEO && !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
void spectrum_pentagon_watch(spectrum* s,spectrum_pentagon_changes* changes) {
    if(changes) *changes=(spectrum_pentagon_changes){0};
    if(changes || s->pentagon_video) {s->pentagon_video=changes;spectrum_refresh_map(s);}
}
#endif

static uint8_t read_byte(void* raw,uint16_t address) {
    spectrum* s=raw;
#if SPECTRUM_HAS_TIMEX_2068
    uint8_t data;
    if(spectrum_timex_access(s,address,false,&data)) return data;
#endif
    if(address<0x4000 && mapped_disk(s)) return spectrum_disk_read_memory(s,address);
    if(!s->memory) return address<0x4000?s->rom[address]:s->ram[address-0x4000];
    if(address<0x4000 && !s->memory->paged_rom && !low_ram(s->memory)) return s->rom[address];
    const uint8_t* value=spectrum_memory_byte(s->memory,address,false);
    if(address<0x4000 || address>=0xc000) {
        if(s->memory->fault) s->cpu.ldir_until=0;
        spectrum_refresh_map(s);
    }
    return value?*value:255;
}
static void write_byte(void* raw,uint16_t address,uint8_t value) {
    spectrum* s=raw;
#if SPECTRUM_HAS_TIMEX_2068
    if(spectrum_timex_access(s,address,true,&value)) return;
#endif
    if(address<0x4000 && !low_ram(s->memory)) {
        if(!SPECTRUM_HAS_TIMEX_2068) spectrum_disk_write_memory(s,address,value);
        return;
    }
#if !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
    const unsigned offset=address&8191u;
    if(SPECTRUM_HAS_TIMEX && s->hicolor && (s->hicolor->windows&(1u<<(address>>14))) &&
       offset<SPECTRUM_BITMAP_BYTES) {
        uint8_t* const cell=(s->memory?s->memory->cache:s->ram)+(address&16383u);
        if(*cell!=value) {*cell=value;spectrum_hicolor_dirty(s->hicolor,offset);}
        return;
    }
#endif
    if(!s->memory) {s->ram[address-0x4000]=value;return;}
    uint8_t* const cell=spectrum_memory_byte(s->memory,address,true);
#if SPECTRUM_HAS_PENTAGON_VIDEO && !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
    spectrum_pentagon_changes* changes=s->pentagon_video;
    if(changes && (changes->windows&(1u<<(address>>14)))) {
        if(*cell!=value) pentagon_dirty(changes,address>=0xc000?changes->upper:5,address&16383u);
        *cell=value;
        // A cached write leaves the read map intact. A cache miss can evict
        // another mapped page, so retain the mapper's normal refresh then.
        if(address<0xc000 || (!s->memory->fault &&
           (uintptr_t)cell==(uintptr_t)s->cpu.read_pages[address>>10]+(address&1023u))) return;
    }
#endif
    *cell=value;
    if(address<0x4000 || address>=0xc000) {
        if(s->memory->fault) s->cpu.ldir_until=0;
        spectrum_refresh_map(s);
    }
}
enum { ULA_CONTENTION_START=14335, ULA_128_CONTENTION_START=14361 };
static unsigned ula_48_start(const spectrum* s) {
#if SPECTRUM_HAS_TIMEX_2068
    return s->timex_ntsc?9168:14320;
#else
    (void)s;return ULA_CONTENTION_START;
#endif
}
static bool ula_port(uint16_t port) {
    return SPECTRUM_HAS_TIMEX_2068?(uint8_t)port==0xfe:!(port&1);
}
static unsigned ula_bitmap(unsigned y,unsigned x) {
    return ((y&192)<<5)|((y&7)<<8)|((y&56)<<2)|x;
}
static unsigned ula_attribute(unsigned y,unsigned x) { return 6144+(y>>3)*32+x; }
static unsigned ula_128_line(unsigned at) { return ((at>>2)*18397u)>>20; }
static uint8_t floating_bus_128(spectrum* s) {
    const uint32_t at=s->cpu.io_at-s->frame_origin-(ULA_128_CONTENTION_START+1);
    if(at>=192*228) return 0xFF;
    const unsigned y=ula_128_line(at),column_time=at-y*228;
    const unsigned phase=column_time&7;
    if(column_time>=128 || phase<2 || phase>5) return 0xFF;
    const unsigned x=(column_time>>3)*2+(phase>=4);
    const unsigned offset=phase&1?ula_attribute(y,x):ula_bitmap(y,x);
    uint8_t value;
    return spectrum_bank_read(s->memory,(s->memory->paging&8)?7:5,offset,&value,1)?value:0xFF;
}
uint8_t spectrum_port_in(spectrum* s,uint16_t port) {
    if(!(s->extensions&SPECTRUM_TURBOSOUND)) s->sound.selected=0;
    uint8_t device;if(!SPECTRUM_HAS_TIMEX_2068 && spectrum_disk_in(s,port,&device)) return device;
    if(ula_port(port)) {
        uint8_t value=0xBF;
        if(s->ear && s->ear(s->ear_context,&s->cpu)) value|=0x40;
        const uint8_t* key=s->keys;
        for(unsigned rows=s->key_rows&~(port>>8);rows;rows>>=1,++key)
            if(rows&1) value&=*key|0xE0;
        return value;
    }
    if((s->extensions&SPECTRUM_ULAPLUS) && port==0xFF3B)
        return (s->ulaplus_select&64)?s->ulaplus_mode:s->ulaplus_palette[s->ulaplus_select&63];
    if(SPECTRUM_HAS_TIMEX && (s->extensions&SPECTRUM_TIMEX) && (port&255)==255) return s->timex_mode;
#if SPECTRUM_HAS_TIMEX_2068
    const unsigned reg=s->ay.adr,low=(uint8_t)port;
    if(low==0xf4) return s->timex_hsr;
    if(low==0xf5 || low==0xf6) {
        const uint8_t* regs=s->sound.asynchronous?s->sound.regs[0]:s->ay.reg;
        if(reg==15) return 255;
        if(reg!=14) return regs[reg];
        if(low==0xf5) return 255;
        unsigned value=(regs[7]&64)?regs[14]:255;
        if(s->joystick_mode<2 && (port&(0x100u<<s->joystick_mode))) {
            const unsigned held=s->joystick;
            const unsigned pins=((held&1)<<3)|((held&2)<<1)|((held&4)>>1)|((held&8)>>3)|((held&16)<<3);
            value&=~pins;
        }
        return (uint8_t)value;
    }
#endif
    if(!SPECTRUM_HAS_TIMEX_2068 && (port&0xC002)==0xC000) {
        PSG* ay=s->sound.selected?&s->ay2:&s->ay;
        const uint8_t* regs=s->sound.asynchronous?s->sound.regs[s->sound.selected]:ay->reg;
        return ay->adr==15 || (ay->adr==14 && !(regs[7]&64))?0xFF:regs[ay->adr];
    }
    if(!SPECTRUM_HAS_TIMEX_2068 && (port&0xFF)==0x1F && !s->joystick_mode) return s->joystick;
    return spectrum_is_128(s)?floating_bus_128(s):0xFF;
}
static uint8_t port_in(z80* cpu,uint16_t port) { return spectrum_port_in(cpu->userdata,port); }
/* Within a frame, floor(t/224) is floor((t/32)/7). The reciprocal is
 * exact on this bounded input and needs only a Thumb-1 multiply/shift. */
static unsigned ula_line(unsigned time) { return ((time>>5)*2341u)>>14; }
static unsigned ula_wait(void* raw,uint32_t cycles) {
    const spectrum* s=raw;
#if SPECTRUM_HAS_TIMEX_2068
    const uint32_t at=cycles-s->contention_origin;
#else
    const uint32_t at=cycles-s->frame_origin-ula_48_start(s);
#endif
    const unsigned phase=at&7;
    if(at>=192*224 || phase>=6 || at-ula_line(at)*224>=128) return 0;
    return 6-phase;
}
static unsigned ula_128_wait(void* raw,uint32_t cycles) {
    const spectrum* s=raw;
    const uint32_t at=cycles-s->frame_origin-ULA_128_CONTENTION_START;
    if(at>=192*228) return 0;
    const unsigned column=at-ula_128_line(at)*228,phase=column&7;
    return column<128 && phase<6?6-phase:0;
}

static const uint16_t spectrum_colors[16]={
    0,0x0019,0xc800,0xc819,0x0660,0x0679,0xce60,0xce79,
    0,0x001f,0xf800,0xf81f,0x07e0,0x07ff,0xffe0,0xffff
};
uint16_t spectrum_ulaplus_color(unsigned grb) {
    const unsigned r=(grb>>2)&7,g=(grb>>5)&7;
    const unsigned blue=grb&3,b=(blue<<1)|(blue?1:0);
    return (uint16_t)((((r<<2)|(r>>1))<<11)|(((g<<3)|g)<<5)|((b<<2)|(b>>1)));
}
#if SPECTRUM_RASTER_ENABLED && !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
#if SPECTRUM_HAS_RASTER
enum { RASTER_START=ULA_CONTENTION_START+1-32*224-16,
       RASTER_128_START=ULA_128_CONTENTION_START+1-32*228-16,
       RASTER_COLUMNS=40, RASTER_ROWS=256,
       RASTER_CELLS=SPECTRUM_RASTER_CELLS };

static const uint8_t* ula_screen(const spectrum* s) {
    return s->memory?s->memory->cache:s->ram;
}

static bool raster_shadow_row(spectrum* s,unsigned bitmap,unsigned attributes,uint8_t row[64]) {
    spectrum_memory* m=s->memory;
    const unsigned loads=m->loads,base=7*SPECTRUM_BANK_BYTES;
    const uint8_t* pixels=spectrum_memory_external_byte(m,base+bitmap,false);
    if(!pixels) return false;
    // The attribute fetch can evict the bitmap page, so copy the pixels first.
    memcpy(row,pixels,32);
    const uint8_t* colors=spectrum_memory_external_byte(m,base+attributes,false);
    if(loads!=m->loads) spectrum_refresh_map(s);
    if(!colors) return false;
    memcpy(row+32,colors,32);
    return true;
}

/* Store each bitmap, two latched color codes and a ULAplus mode bit.
 * The codes already account for the palette at this point on the beam. */
static void raster_classic_until(spectrum* s,uint32_t cycles) {
    const bool sinclair128=spectrum_is_128(s);
    const unsigned line_cycles=sinclair128?228:224;
    const int32_t elapsed=(int32_t)(cycles-s->frame_origin-(sinclair128?RASTER_128_START:RASTER_START));
    if(elapsed<=0 || !s->video_bytes) return;
    unsigned end=RASTER_ROWS*RASTER_COLUMNS;
    if((unsigned)elapsed<RASTER_ROWS*line_cycles) {
        const unsigned line=sinclair128?ula_128_line((unsigned)elapsed):ula_line((unsigned)elapsed);
        const unsigned through=(unsigned)elapsed-line*line_cycles;
        end=line*RASTER_COLUMNS+(through<160?(through+3)/4:RASTER_COLUMNS);
    }
    unsigned cell=s->video_cell;
    if(cell>=end) return;
    unsigned y=cell/RASTER_COLUMNS,x=cell%RASTER_COLUMNS,inside=cell%RASTER_CELLS;
    const bool plus=(s->extensions&SPECTRUM_ULAPLUS) && s->ulaplus_mode;
    const bool flash=!plus && (s->frames&16);
    const unsigned border=plus?s->ulaplus_palette[8+s->border]:s->border;
    const bool shadow=sinclair128 && (s->memory->paging&8);
    const uint8_t* screen=ula_screen(s);
    uint8_t row[64];
    for(;cell<end;++y,x=0) {
        const unsigned through=x+end-cell,stop=through<RASTER_COLUMNS?through:RASTER_COLUMNS;
        const uint8_t *bitmap=NULL,*attributes=NULL;
        if((y-32u)<192 && x<36 && stop>4) {
            const unsigned bits=ula_bitmap(y-32u,0),colors=ula_attribute(y-32u,0);
            if(shadow) {
                if(!raster_shadow_row(s,bits,colors,row)) {s->video_bytes=NULL;return;}
                bitmap=row;attributes=row+32;
            } else {
                bitmap=screen+bits;attributes=screen+colors;
            }
        }
        for(;x<stop;++x,++cell) {
            unsigned paper=border,ink=border,pixels=0;
            if(bitmap && (x-4u)<32) {
                const unsigned column=x-4;
                const unsigned color=attributes[column];
                const unsigned group=plus?(color>>6)*16:(color&64)>>3;
                pixels=bitmap[column];
                ink=group+(color&7);
                paper=group+((color>>3)&7);
                if(plus) {ink=s->ulaplus_palette[ink];paper=s->ulaplus_palette[paper+8];}
                else if(flash && (color&128)) {const unsigned swap=ink;ink=paper;paper=swap;}
            }
            uint8_t* pair=s->video_bytes+RASTER_CELLS+2*inside;
            uint8_t* mode=s->video_bytes+3*RASTER_CELLS+inside/8;
            const unsigned shift=inside&7;
            s->video_bytes[inside]=(uint8_t)pixels;
            pair[0]=(uint8_t)paper;pair[1]=(uint8_t)ink;
            *mode=(uint8_t)((shift?*mode:0)|((unsigned)plus<<shift));
            if(++inside==RASTER_CELLS) {
                if(!s->video_store(s->video_context,y/SPECTRUM_RASTER_STRIP_ROWS,s->video_bytes)) {
                    s->video_bytes=NULL;return;
                }
                inside=0;
            }
        }
    }
    s->video_cell=end;
}
#endif
#if SPECTRUM_HAS_BEAM_VIDEO
static void beam_until(spectrum* s,uint32_t cycles) {
    const unsigned mode=s->beam_mode;
    const bool wide=mode==SPECTRUM_VIDEO_WIDE;
    // The Wide bitmap extends the standard Pentagon picture by 64 lines
    // above, 48 below and 64 guest pixels at each horizontal edge.
    const unsigned start=wide || spectrum_is_pentagon(s)?spectrum_pentagon_beam_start(mode):ula_48_start(s)+1;
    const int32_t elapsed=(int32_t)(cycles-s->frame_origin-start);
    if(elapsed<=0 || !s->video_bytes || s->beam_geometry_changed) return;
    const unsigned shift=wide?4:5,columns=1u<<shift,stride=spectrum_beam_row_bytes(mode);
    const unsigned height=spectrum_beam_height(mode),ticks=wide?12:4;
    unsigned end=height*columns;
    if((unsigned)elapsed<height*224) {
        const unsigned line=ula_line((unsigned)elapsed),through=(unsigned)elapsed-224*line;
        const unsigned column=(through+ticks-1)/ticks;
        end=line*columns+(column<columns?column:columns);
    }
    if(end<=s->video_cell) return;
    const unsigned loads=SPECTRUM_HAS_PENTAGON?s->memory->loads:0;
    const uint8_t* wide_colors=NULL;
    for(unsigned cell=s->video_cell;cell<end;) {
        const unsigned row=cell>>shift,first=cell&(columns-1);
        const unsigned last=end-cell<columns-first?first+end-cell:columns;
        uint8_t* pixels=s->video_bytes+stride*(row%SPECTRUM_BEAM_ROWS);
        s->beam_io=true;
        // The ULA stores four aligned 16C rows in a single 1 KiB page
        // per plane. Only merge rows fully scanned since the last write.
        const unsigned rows=SPECTRUM_HAS_PENTAGON && mode==SPECTRUM_VIDEO_16C &&
            !(cell%(4*32)) && end-cell>=4*32?4:1;
        const bool ok=spectrum_beam_span(s,mode,row,first,last,rows,pixels,wide_colors) &&
           (last!=columns || (row+rows)%SPECTRUM_BEAM_ROWS ||
            s->video_store(s->video_context,row/SPECTRUM_BEAM_ROWS,s->video_bytes));
        s->beam_io=false;
        if(!ok) {
            s->video_bytes=NULL;break;
        }
#if SPECTRUM_HAS_PENTAGON
        // No guest instructions run inside this loop. Reuse only complete
        // rows in this batch and attribute cell. A write or 7FFD OUT starts
        // another batch, even when it splits the same scanline.
        if(wide && !first && (row&7)!=7) wide_colors=pixels+SPECTRUM_WIDE_BEAM_CELLS;
        else wide_colors=NULL;
#endif
        cell+=rows*(last-first);
    }
    // Cache evictions can affect the next CPU access, not the beam's own
    // bank lookups. Refresh the CPU view once, also on an aborted capture.
    if(SPECTRUM_HAS_PENTAGON && s->memory->loads!=loads) spectrum_refresh_map(s);
    s->video_cell=end;
}
#endif
static void raster_until(spectrum* s,uint32_t cycles) {
#if SPECTRUM_HAS_BEAM_VIDEO
    if(s->beam_mode) {beam_until(s,cycles);return;}
#endif
#if SPECTRUM_HAS_RASTER
    raster_classic_until(s,cycles);
#endif
}
static void before_video_store(void* context,uint16_t address,uint32_t cycles) {
    spectrum* s=context;
#if SPECTRUM_HAS_BEAM_VIDEO
    if(s->beam_mode) {
        const unsigned page=address>>14;
        // Pentagon adds video bytes in the two upper planes and in banks
        // 4/6. Timex always reads the internal RAM of windows $4000/$6000.
        if(page!=1 && !(spectrum_is_pentagon(s) && page==3)) return;
#if SPECTRUM_HAS_TIMEX
        if((spectrum_timex_mode(s)&3)==SPECTRUM_VIDEO_HICOLOR) {
            // Each byte in either plane belongs to exactly one beam cell.
            // Only latch it before a write if the beam has reached it and
            // capture has not yet recorded it. Port writes still latch all
            // affected cells before changing mode or palette.
            const unsigned offset=address&8191;
            if(offset>=SPECTRUM_BITMAP_BYTES) return;
            const unsigned row=((offset&0x1800)>>5)|((offset&0xe0)>>2)|((offset>>8)&7);
            const unsigned column=offset&31;
            const uint32_t sample=s->frame_origin+ula_48_start(s)+1+row*224+column*4;
            if(s->video_cell>row*32+column || (int32_t)(cycles-sample)<0) return;
        }
#endif
        beam_until(s,cycles+1);
        return;
    }
#endif
    if((address&16383)>=SPECTRUM_BITMAP_BYTES+SPECTRUM_ATTRIBUTE_BYTES) return;
    const bool sinclair128=spectrum_is_128(s);
    const unsigned paging=sinclair128?s->memory->paging:0,screen=(paging&8)?7:5;
    if((address>>14)==1?screen==5:sinclair128 && address>=0xc000 && (paging&7)==screen)
        raster_until(s,cycles+1);
}
void spectrum_raster_begin(spectrum* s,uint8_t* buffer,void* context,
                           bool (*store)(void*,unsigned,const uint8_t*)) {
#if SPECTRUM_HAS_BEAM_VIDEO
    s->beam_mode=0;s->beam_geometry_changed=false;
#endif
    s->video_context=context;s->video_bytes=store?buffer:NULL;s->video_store=store;s->video_cell=0;
    s->cpu.before_store=s->video_bytes?before_video_store:NULL;
}
#if SPECTRUM_HAS_BEAM_VIDEO
void spectrum_beam_begin(spectrum* s,unsigned mode,uint8_t* buffer,void* context,
                         bool (*store)(void*,unsigned,const uint8_t*)) {
    spectrum_raster_begin(s,buffer,context,store);
    s->beam_mode=(uint8_t)mode;
}
#endif
void spectrum_raster_end(spectrum* s) {
    s->video_bytes=NULL;s->cpu.before_store=NULL;
}
#if SPECTRUM_HAS_RASTER
void spectrum_raster_expand(uint8_t* strip) {
    uint8_t modes[RASTER_CELLS/8];
    memcpy(modes,strip+3*RASTER_CELLS,sizeof(modes));
    for(unsigned i=RASTER_CELLS;i--;) {
        const bool plus=(modes[i/8]>>(i&7))&1;
        const uint8_t* codes=strip+RASTER_CELLS+2*i;
        const uint16_t paper=plus?spectrum_ulaplus_color(codes[0]):spectrum_colors[codes[0]&15];
        const uint16_t ink=plus?spectrum_ulaplus_color(codes[1]):spectrum_colors[codes[1]&15];
        uint8_t* pair=strip+RASTER_CELLS+4*i;
        pair[0]=(uint8_t)paper;pair[1]=(uint8_t)(paper>>8);
        pair[2]=(uint8_t)ink;pair[3]=(uint8_t)(ink>>8);
    }
}
#endif
#else
void spectrum_raster_begin(spectrum* s,uint8_t* b,void* c,bool (*store)(void*,unsigned,const uint8_t*)) {
    (void)s;(void)b;(void)c;(void)store;
}
void spectrum_raster_end(spectrum* s) { (void)s; }
static inline void raster_until(spectrum* s,uint32_t cycles) { (void)s;(void)cycles; }
#endif
static void port_out(z80* cpu,uint16_t port,uint8_t value) {
    spectrum* s=cpu->userdata;
    if(!(s->extensions&SPECTRUM_TURBOSOUND)) s->sound.selected=0;
    if(!SPECTRUM_HAS_TIMEX_2068 && spectrum_disk_out(s,port,value)) return;
    if(port==0xEFF7 && s->memory && spectrum_is_pentagon(s)) {
        (void)spectrum_memory_control(s->memory,value);
#if SPECTRUM_HAS_BEAM_VIDEO && !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
        if(s->video_bytes && s->beam_mode && s->beam_mode!=spectrum_pentagon_video_mode(s)) s->beam_geometry_changed=true;
#endif
        spectrum_refresh_map(s);
    }
#if SPECTRUM_HAS_TIMEX_2068
    switch((uint8_t)port) {
    case 0xf4:
        if(s->timex_hsr!=value) {s->timex_hsr=value;spectrum_refresh_map(s);}
        return;
    case 0xf5: s->ay.adr=s->sound.selected_reg[0]=value&15;return;
    case 0xf6: spectrum_sound_write(s,0,s->ay.adr,value);return;
    }
#endif
    if(ula_port(port)) {
#if !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
        if(s->video_bytes && s->border!=(value&7)) {
            // OUT FE latches new border color at an 8-pixel boundary.
            raster_until(s,cpu->io_at-3);
        }
#endif
        s->border=value&7;
#if SPECTRUM_HAS_TAPE_RECORD
        if(s->mic) s->mic(s->mic_context,cpu->io_at,(value&8)!=0);
#endif
        if(s->beeper!=((value>>4)&1)) spectrum_sound_write(s,2,0,(value>>4)&1);
        s->beeper=(value>>4)&1;
    }
    if(s->memory && !(port&0x8002) && (spectrum_is_pentagon(s) || spectrum_is_128(s))) {
#if !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
        const unsigned previous=s->memory->paging;
        if(SPECTRUM_RASTER_ENABLED && s->video_bytes && !s->memory->locked && ((previous^value)&8))
            raster_until(s,cpu->io_at);
#endif
        (void)spectrum_memory_page(s->memory,value);
#if !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
        if(SPECTRUM_HAS_TIMEX && s->hicolor && ((s->memory->paging^previous)&8)) s->hicolor->repaint=true;
#endif
        spectrum_refresh_map(s);
    }
    if(SPECTRUM_HAS_TIMEX && (s->extensions&SPECTRUM_TIMEX) && (port&255)==255) {
        const unsigned previous=s->timex_mode;
#if SPECTRUM_HAS_BEAM_VIDEO && !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
        if(s->video_bytes && s->beam_mode && ((previous^value)&63)) raster_until(s,cpu->io_at);
#endif
        s->timex_mode=value;
#if !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
        const unsigned changed=previous^value;
        if(s->hicolor && (changed&(SPECTRUM_HAS_TIMEX_2068?63:7))) s->hicolor->repaint=true;
        bool remap=s->hicolor && (changed&7);
#if SPECTRUM_HAS_TIMEX_2068
        remap|=(changed&128) && s->timex_hsr;
#endif
        if(remap) spectrum_refresh_map(s);
#else
        (void)previous;
#endif
    }
    if(!SPECTRUM_HAS_TIMEX_2068 && (port&0xC002)==0xC000) {
        if((s->extensions&SPECTRUM_TURBOSOUND) && value>=0xFE) s->sound.selected=value==0xFE;
        else {
            PSG* ay=s->sound.selected?&s->ay2:&s->ay;ay->adr=value&15;
            s->sound.selected_reg[s->sound.selected]=ay->adr;
        }
    }
    if(!SPECTRUM_HAS_TIMEX_2068 && (port&0xC002)==0x8000) {
        const unsigned chip=s->sound.selected,reg=chip?s->ay2.adr:s->ay.adr;
        spectrum_sound_write(s,chip,reg,value);
    }
    if((s->extensions&SPECTRUM_COVOX) && (port&255)==0xFB) spectrum_sound_write(s,3,0,value);
    if((s->extensions&SPECTRUM_SPECDRUM) && (port&255)==0xDF) spectrum_sound_write(s,4,0,value);
    if(s->extensions&SPECTRUM_ULAPLUS) {
        if(port==0xBF3B) s->ulaplus_select=value;
        else if(port==0xFF3B) {
#if !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
            if(s->video_bytes) raster_until(s,cpu->io_at);
#endif
            if((s->ulaplus_select&192)==0) s->ulaplus_palette[s->ulaplus_select&63]=value;
            else if((s->ulaplus_select&192)==64) s->ulaplus_mode=value&1;
        }
    }
}
static void reset_ay(spectrum* s) {
    memset(&s->ay,0,sizeof(s->ay));PSG_setVolumeMode(&s->ay,s->sound_chip==SPECTRUM_YM?1:2);
    s->ay.quality=1;s->ay.rate=s->sample_rate?s->sample_rate:25000;
    PSG_setClock(&s->ay,spectrum_ay_clock(s));PSG_reset(&s->ay);
    s->ay2=s->ay;spectrum_sound_reset(s);
    s->sample_phase=0;s->audio_input=s->audio_output=0;
}
void spectrum_reset_cpu(spectrum* s) {
    z80_init(&s->cpu);s->cpu.read_byte=read_byte;s->cpu.write_byte=write_byte;
    s->cpu.port_in=port_in;s->cpu.port_out=port_out;s->cpu.userdata=s;
    s->hicolor=NULL;
#if SPECTRUM_HAS_PENTAGON
    s->pentagon_video=NULL;
#endif
#if SPECTRUM_HAS_TIMEX_2068
    s->timex_hsr=s->timex_mode=0;s->extensions|=SPECTRUM_TIMEX;
#endif
    if(!SPECTRUM_HAS_TIMEX_2068) spectrum_disk_filter(s);
    spectrum_refresh_map(s);
    s->frames=s->frame_tstates=s->frame_origin=0;s->border=s->beeper=s->joystick=s->key_rows=0;
    s->video_bytes=NULL;
    memset(s->keys,0x1F,sizeof(s->keys));
    reset_ay(s);
    s->ulaplus_select=s->ulaplus_mode=s->timex_mode=0;
    for(unsigned i=0;i<64;++i) {
        const unsigned c=i&7,n=(i&16)?7:6,b=(i&16)?3:2;
        s->ulaplus_palette[i]=(uint8_t)(((c&4)?n<<5:0)|((c&2)?n<<2:0)|((c&1)?b:0));
    }
}
void spectrum_init(spectrum* s,uint8_t* ram,const uint8_t* rom) {
    memset(s,0,sizeof(*s));s->ram=ram;s->rom=rom;
    s->extensions=SPECTRUM_TURBOSOUND|SPECTRUM_COVOX|SPECTRUM_SPECDRUM|SPECTRUM_ULAPLUS;
    spectrum_reset(s);
}
void spectrum_reset(spectrum* s) {
#if SPECTRUM_HAS_TIMEX_2068
    if(s->memory && !s->memory->fault && !spectrum_memory_sync(s->memory)) return;
#endif
    spectrum_reset_cpu(s);
    if(s->memory) {
        (void)spectrum_memory_reset(s->memory);
        /* Beta boots the 48K ROM with paging available. Selecting 48 BASIC
         * in the 128K ROM menu would lock 7FFD and break 128K disk loaders. */
        if((spectrum_is_pentagon(s) || spectrum_is_128(s)) && s->disk.mode==SPECTRUM_DISK_BETA) (void)spectrum_memory_page(s->memory,16);
    } else memset(s->ram,0,SPECTRUM_RAM_BYTES);
    if(!SPECTRUM_HAS_TIMEX_2068) spectrum_disk_reset(s);
    spectrum_refresh_map(s);
}
void spectrum_set_audio(spectrum* s,uint32_t rate,void (*sample)(void*,int16_t),void* context) {
    s->sample_rate=rate;s->audio_sample=sample;s->audio_context=context;
    // Preserve registers across pause/resume and only reconfigure the rate.
    PSG_setRate(&s->ay,rate?rate:25000);
}
void spectrum_attach_memory(spectrum* s,spectrum_memory* memory) {
    s->memory=memory;s->pentagon=SPECTRUM_HAS_PENTAGON && memory && !spectrum_is_128(s);spectrum_reset_cpu(s);
}
uint32_t spectrum_frame_cycles(const spectrum* s) {
    if(spectrum_model(s)==SPECTRUM_TS2068) return SPECTRUM_TS2068_FRAME_TSTATES;
    return spectrum_is_pentagon(s)?71680:spectrum_is_128(s)?SPECTRUM_128_FRAME_TSTATES:SPECTRUM_FRAME_TSTATES;
}

static void ldir_deadline(spectrum* s,uint32_t phase,uint32_t frame,uint32_t left,bool sinclair128) {
    const unsigned irq=sinclair128?36:32;
    uint32_t limit=phase<irq?irq-phase:frame-phase;
    if(limit>left) limit=left;
    s->cpu.ldir_until=s->sample_rate || s->cpu.before_store || !limit?0:(uint32_t)s->cpu.cyc+limit;
    const unsigned start=sinclair128?ULA_128_CONTENTION_START:ula_48_start(s);
    if(phase<start+192*(sinclair128?228:224)) {
        // Only batches that touch contended addresses need the shorter budget.
        const uint32_t free_cycles=phase<start?start-phase:0;
        if(limit>free_cycles) limit=free_cycles;
    }
    s->cpu.ldir_contended_until=(uint32_t)s->cpu.cyc+limit;
}

uint32_t spectrum_run(spectrum* s,uint32_t tstates) {
    uint32_t elapsed=0,phase=s->frame_tstates;
    const uint32_t frame=spectrum_frame_cycles(s);
    const bool sinclair128=spectrum_is_128(s);
    const unsigned irq=sinclair128?36:32,clock=spectrum_cpu_clock(spectrum_model(s));
    spectrum_memory* const memory=s->memory;
    const bool legacy_audio=s->sample_rate && s->audio_sample;
    s->cpu.wait=spectrum_is_pentagon(s)?NULL:sinclair128?ula_128_wait:ula_wait;
    s->frame_origin=(uint32_t)s->cpu.cyc-phase;
#if SPECTRUM_HAS_TIMEX_2068
    // Cache the absolute start once per slice instead of testing the model
    // on every contended bus access.
    s->contention_origin=s->frame_origin+ula_48_start(s);
#endif
    // Keep the frame phase local while the machine's INT level is asserted;
    // neither MMU/port callbacks nor the asynchronous audio consumer use it.
    s->cpu.int_pending=phase<irq && !(SPECTRUM_HAS_TIMEX_2068 && (s->timex_mode&64));s->cpu.int_data=0xFF;
    ldir_deadline(s,phase,frame,tstates,sinclair128);
    while(elapsed<tstates && !(memory && memory->fault)) {
        const uint32_t old_phase=phase;
        const unsigned long before=s->cpu.cyc;
        if(s->cpu.halted && (!s->cpu.wait || ((s->cpu.pc-1u)&s->cpu.contention_mask)!=0x4000) &&
           !s->cpu.nmi_pending && !s->cpu.iff_delay &&
           !(s->cpu.int_pending && s->cpu.iff1) && !s->sample_rate) {
            /* HALT repeats 4T refresh cycles without memory/port accesses.
             * Stop at the next frame boundary so INT is still sampled on
             * the same cycle; preserve bit 7 and the low-7-bit R wrap. */
            const uint32_t boundary=frame-phase;
            const uint32_t left=tstates-elapsed,limit=left<boundary?left:boundary;
            const uint32_t refresh=(limit+3)/4;
            s->cpu.cyc+=refresh*4;s->cpu.r=(s->cpu.r&128)|((s->cpu.r+refresh)&127);
        } else if(!legacy_audio && phase>=irq) {
            // No external INT edge lies inside this span. Keep per-opcode
            // execution/interrupt handling in the CPU and update machine
            // frame accounting only at the next edge or requested deadline.
            uint32_t limit=frame-phase;
            if(limit>tstates-elapsed) limit=tstates-elapsed;
            (void)z80_run(&s->cpu,limit,memory?&memory->fault:NULL);
        } else z80_step(&s->cpu);
        const uint32_t cycles=(uint32_t)(s->cpu.cyc-before);
        elapsed+=cycles;phase+=cycles;
        if(phase>=frame) {
#if !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
            if(s->video_bytes) {
                raster_until(s,s->frame_origin+frame);
                s->video_cell=0;
            }
#endif
            phase-=frame;++s->frames;
            s->frame_origin+=frame;
#if SPECTRUM_HAS_TIMEX_2068
            s->contention_origin+=frame;
#endif
            ldir_deadline(s,phase,frame,elapsed<tstates?tstates-elapsed:0,sinclair128);
        }
        if(phase<irq) s->cpu.int_pending=!(SPECTRUM_HAS_TIMEX_2068 && (s->timex_mode&64));
        else if(old_phase<irq) {
            s->cpu.int_pending=false;ldir_deadline(s,phase,frame,elapsed<tstates?tstates-elapsed:0,sinclair128);
        }
        if(legacy_audio) {
            s->frame_tstates=phase;
            s->sample_phase+=cycles*s->sample_rate;
            while(s->sample_phase>=clock) {
                s->sample_phase-=clock;
                const int32_t input=2*PSG_calc(&s->ay)+(s->beeper?8192:0);
                int32_t output=input-s->audio_input+(s->audio_output*255)/256;
                s->audio_input=input;
                if(output>32767) output=32767;else if(output < -32768) output=-32768;
                s->audio_output=output;s->audio_sample(s->audio_context,(int16_t)output);
            }
        }
    }
    s->frame_tstates=phase;s->cpu.ldir_until=s->cpu.ldir_contended_until=0;
    spectrum_sound_publish(s);
#if !defined(SPECTRUM_HIL_SNAPSHOT_ONLY)
    // Quiet screen regions still have a beam. Capture them a CPU slice
    // at a time so a frame of pixels cannot delay the next audio events.
    if(s->video_bytes) raster_until(s,(uint32_t)s->cpu.cyc);
#endif
    return elapsed;
}
static bool down(const uint8_t* keys,unsigned c) { return (keys[c/8]&(1U<<(c&7)))!=0; }
#define MATRIX(row,column) ((row)*8+(column))
enum { SYMBOL_SHIFT=64,CAPS_SHIFT=128 };
static void key(spectrum* s,unsigned mapping) {
    if(mapping&CAPS_SHIFT) { s->keys[0]&=(uint8_t)~1u;s->key_rows|=1; }
    if(mapping&SYMBOL_SHIFT) { s->keys[7]&=(uint8_t)~2u;s->key_rows|=128; }
    const unsigned row=(mapping>>3)&7;
    s->keys[row]&=(uint8_t)~(1U<<(mapping&7));s->key_rows|=(uint8_t)(1U<<row);
}
void spectrum_keyboard(spectrum* s,const uint8_t wire[32]) {
    static const uint8_t ascii['z'-' '+1]={
        ['z'-' ']=MATRIX(0,1),['x'-' ']=MATRIX(0,2),['c'-' ']=MATRIX(0,3),['v'-' ']=MATRIX(0,4),
        ['a'-' ']=MATRIX(1,0),['s'-' ']=MATRIX(1,1),['d'-' ']=MATRIX(1,2),['f'-' ']=MATRIX(1,3),['g'-' ']=MATRIX(1,4),
        ['q'-' ']=MATRIX(2,0),['w'-' ']=MATRIX(2,1),['e'-' ']=MATRIX(2,2),['r'-' ']=MATRIX(2,3),['t'-' ']=MATRIX(2,4),
        ['1'-' ']=MATRIX(3,0),['2'-' ']=MATRIX(3,1),['3'-' ']=MATRIX(3,2),['4'-' ']=MATRIX(3,3),['5'-' ']=MATRIX(3,4),
        ['0'-' ']=MATRIX(4,0),['9'-' ']=MATRIX(4,1),['8'-' ']=MATRIX(4,2),['7'-' ']=MATRIX(4,3),['6'-' ']=MATRIX(4,4),
        ['p'-' ']=MATRIX(5,0),['o'-' ']=MATRIX(5,1),['i'-' ']=MATRIX(5,2),['u'-' ']=MATRIX(5,3),['y'-' ']=MATRIX(5,4),
        ['l'-' ']=MATRIX(6,1),['k'-' ']=MATRIX(6,2),['j'-' ']=MATRIX(6,3),['h'-' ']=MATRIX(6,4),
        [' '-' ']=MATRIX(7,0),['m'-' ']=MATRIX(7,2),['n'-' ']=MATRIX(7,3),['b'-' ']=MATRIX(7,4),
        ['!'-' ']=SYMBOL_SHIFT|MATRIX(3,0),['@'-' ']=SYMBOL_SHIFT|MATRIX(3,1),['#'-' ']=SYMBOL_SHIFT|MATRIX(3,2),
        ['$'-' ']=SYMBOL_SHIFT|MATRIX(3,3),['%'-' ']=SYMBOL_SHIFT|MATRIX(3,4),['&'-' ']=SYMBOL_SHIFT|MATRIX(4,4),
        ['\''-' ']=SYMBOL_SHIFT|MATRIX(4,3),['('-' ']=SYMBOL_SHIFT|MATRIX(4,2),[')'-' ']=SYMBOL_SHIFT|MATRIX(4,1),
        ['_'-' ']=SYMBOL_SHIFT|MATRIX(4,0),['"'-' ']=SYMBOL_SHIFT|MATRIX(5,0),[';'-' ']=SYMBOL_SHIFT|MATRIX(5,1),
        [','-' ']=SYMBOL_SHIFT|MATRIX(7,3),['.'-' ']=SYMBOL_SHIFT|MATRIX(7,2),[':'-' ']=SYMBOL_SHIFT|MATRIX(0,1),
        ['?'-' ']=SYMBOL_SHIFT|MATRIX(0,3),['/'-' ']=SYMBOL_SHIFT|MATRIX(0,4),['*'-' ']=SYMBOL_SHIFT|MATRIX(7,4),
        ['-'-' ']=SYMBOL_SHIFT|MATRIX(6,3),['+'-' ']=SYMBOL_SHIFT|MATRIX(6,2),['='-' ']=SYMBOL_SHIFT|MATRIX(6,1),
        ['<'-' ']=SYMBOL_SHIFT|MATRIX(2,3),['>'-' ']=SYMBOL_SHIFT|MATRIX(2,4)
    };
    static const uint8_t special[][2]={
        {10,MATRIX(6,0)},{13,MATRIX(6,0)},{0xa5,MATRIX(0,0)},{0xa1,MATRIX(7,1)},{0xa4,MATRIX(7,1)},
        {8,CAPS_SHIFT|MATRIX(4,0)},{0x7f,CAPS_SHIFT|MATRIX(4,0)},{0xd4,CAPS_SHIFT|MATRIX(4,0)},
        {9,CAPS_SHIFT|MATRIX(7,1)},{0x82,CAPS_SHIFT|MATRIX(7,1)},{0xd0,CAPS_SHIFT|MATRIX(7,0)},
        {0x81,CAPS_SHIFT|MATRIX(3,0)},{0x83,CAPS_SHIFT|MATRIX(3,4)},{0x84,CAPS_SHIFT|MATRIX(4,2)},
        {0x86,CAPS_SHIFT|MATRIX(4,1)},{0x87,CAPS_SHIFT|MATRIX(3,1)},{0x88,CAPS_SHIFT|MATRIX(3,2)},
        {0x89,CAPS_SHIFT|MATRIX(3,3)},{0xd6,CAPS_SHIFT|MATRIX(4,3)},{0xd7,CAPS_SHIFT|MATRIX(4,4)}
    };
    static const uint8_t arrows[]={0xb7,0xb4,0xb6,0xb5,0x85};
    static const uint8_t joystick[][5]={
        {MATRIX(4,3),MATRIX(4,4),MATRIX(4,2),MATRIX(4,1),MATRIX(4,0)},
        {MATRIX(3,1),MATRIX(3,0),MATRIX(3,2),MATRIX(3,3),MATRIX(3,4)}
    };
    memset(s->keys,0x1F,sizeof(s->keys));s->joystick=s->key_rows=0;
    const bool alt=down(wire,0xA1) || down(wire,0xA4);
    for(unsigned c=' ';c<='z';++c) if(down(wire,c)) {
        const bool upper=c>='A' && c<='Z';
        const unsigned mapping=ascii[c+(upper?'a'-'A':0)-' '];
        if(mapping) key(s,mapping|(upper && !alt?CAPS_SHIFT:0));
    }
    for(unsigned i=0;i<sizeof(special)/sizeof(*special);++i)
        if(down(wire,special[i][0])) key(s,special[i][1]);
    for(unsigned i=0;i<sizeof(arrows);++i) if(down(wire,arrows[i])) {
        s->joystick|=(uint8_t)(1u<<i);
        if(SPECTRUM_HAS_TIMEX_2068?s->joystick_mode==2:s->joystick_mode!=0) {
            key(s,joystick[!SPECTRUM_HAS_TIMEX_2068 && s->joystick_mode!=1][i]);
        }
    }
}
#undef MATRIX
uint16_t spectrum_color(unsigned index) {
    return spectrum_colors[index&15];
}
static void video_raw(const spectrum* s,uint8_t bitmap[6144],uint8_t tiles[768]) {
    const unsigned base=spectrum_timex_mode(s)==1?8192:0;
    if(s->memory) {
        const unsigned bank=(s->memory->paging&8)?7:5;uint8_t bytes[SPECTRUM_CACHE_PAGE_BYTES];
        for(unsigned offset=0;offset<6144;offset+=sizeof(bytes)) {
            if(!spectrum_bank_read(s->memory,bank,base+offset,bytes,sizeof(bytes))) return;
            for(unsigned part=0;part<sizeof(bytes)/32;++part) {
                const unsigned row=(offset>>5)+part;
                const unsigned y=(row&192)|((row>>3)&7)|((row&7)<<3);
                memcpy(bitmap+y*32,bytes+part*32,32);
            }
        }
        if(!spectrum_bank_read(s->memory,bank,base+6144,tiles,768)) return;
    } else for(unsigned y=0;y<192;++y) {
        const unsigned offset=((y&0xC0)<<5)|((y&7)<<8)|((y&0x38)<<2);
        memcpy(bitmap+y*32,s->ram+base+offset,32);
    }
    if(!s->memory) memcpy(tiles,s->ram+base+6144,768);
}
void spectrum_video(const spectrum* s,uint8_t bitmap[6144],uint8_t tiles[768]) {
    video_raw(s,bitmap,tiles);
    for(unsigned i=0;i<768;++i) {
        const unsigned a=tiles[i],bright=(a&64)>>3;
        unsigned ink=(a&7)|bright,paper=((a>>3)&7)|bright;
        if((a&128) && (s->frames&16)) { unsigned t=ink;ink=paper;paper=t; }
        tiles[i]=(uint8_t)((paper<<4)|ink);
    }
}

void spectrum_video8(const spectrum* s,uint8_t bitmap[6144],uint8_t tiles[1536]) {
    video_raw(s,bitmap,tiles);
    for(int i=767;i>=0;--i) {
        const unsigned a=tiles[i];unsigned ink,paper;
        if((s->extensions&SPECTRUM_ULAPLUS) && s->ulaplus_mode) {
            const unsigned group=(a>>6)*16;ink=group+(a&7);paper=group+8+((a>>3)&7);
        } else {
            const unsigned bright=(a&64)>>3;ink=(a&7)|bright;paper=((a>>3)&7)|bright;
            if((a&128) && (s->frames&16)) { unsigned t=ink;ink=paper;paper=t; }
        }
        tiles[2*i]=(uint8_t)paper;tiles[2*i+1]=(uint8_t)ink;
    }
}
uint16_t spectrum_palette(const spectrum* s,unsigned index) {
    if(!((s->extensions&SPECTRUM_ULAPLUS) && s->ulaplus_mode)) return spectrum_color(index&15);
    return spectrum_ulaplus_color(s->ulaplus_palette[index&63]);
}
uint16_t spectrum_border(const spectrum* s) {
    if(spectrum_timex_mode(s)==SPECTRUM_VIDEO_HIRES) return spectrum_color(7^((s->timex_mode>>3)&7));
    return spectrum_palette(s,((s->extensions&SPECTRUM_ULAPLUS) && s->ulaplus_mode)?8+s->border:s->border);
}

typedef struct {
    const spectrum_source* source;
    uint32_t at,end,cache_at,cache_size;
    uint8_t cache[256];
    bool io;
} reader;
static void reader_init(reader* r,const spectrum_source* source,uint32_t at,uint32_t end) {
    memset(r,0,sizeof(*r));r->source=source;r->at=at;r->end=end;r->cache_at=UINT32_MAX;
}
static bool byte_at(reader* r,uint32_t at,uint8_t* value) {
    if(at>=r->end) return false;
    if(r->cache_at==UINT32_MAX || at<r->cache_at || at-r->cache_at>=r->cache_size) {
        r->cache_at=at;r->cache_size=r->end-at<sizeof(r->cache)?r->end-at:sizeof(r->cache);
        if(!r->source->read(r->source->context,at,r->cache,r->cache_size)) { r->io=true;return false; }
    }
    *value=r->cache[at-r->cache_at];return true;
}
static bool get(reader* r,uint8_t* value) { if(!byte_at(r,r->at,value)) return false;++r->at;return true; }
static uint16_t word(const uint8_t* p) { return (uint16_t)(p[0]|((unsigned)p[1]<<8)); }
static bool source_read(const spectrum_source* source,uint32_t at,uint8_t* out,uint32_t n) {
    return source && source->read && at<=source->size && n<=source->size-at &&
           source->read(source->context,at,out,n);
}
static bool store_bytes(spectrum* s,unsigned bank,unsigned offset,const uint8_t* bytes,unsigned count) {
    if(bank!=32) return spectrum_bank_write(s->memory,bank,offset,bytes,count);
    const unsigned banks[]={5,2,0};
    while(count) {
        const unsigned n=count<16384-(offset&16383)?count:16384-(offset&16383);
        if(offset>=49152 || !spectrum_bank_write(s->memory,banks[offset/16384],offset&16383,bytes,n)) return false;
        offset+=n;bytes+=n;count-=n;
    }
    return true;
}
static enum spectrum_error rle_data(reader* r,uint8_t* output,unsigned length,spectrum* banked,unsigned bank) {
    unsigned used=0,pending=0;uint8_t bytes[256];
    while(used<length) {
        uint8_t a,b;unsigned count=1;
        if(!get(r,&a)) return r->io?SPECTRUM_IO:SPECTRUM_FORMAT;
        if(a==0xED && byte_at(r,r->at,&b) && b==0xED) {
            uint8_t n,value;++r->at;
            if(!get(r,&n) || !get(r,&value)) return r->io?SPECTRUM_IO:SPECTRUM_FORMAT;
            count=n;a=value;
            if(!count || count>length-used) return SPECTRUM_FORMAT;
        } else if(r->io) return SPECTRUM_IO;
        if(output) memset(output+used,a,count);
        if(banked) for(unsigned left=count;left;) {
            const unsigned n=left<sizeof(bytes)-pending?left:sizeof(bytes)-pending;
            memset(bytes+pending,a,n);pending+=n;left-=n;
            if(pending==sizeof(bytes)) {
                if(!store_bytes(banked,bank,used+count-left-pending,bytes,pending)) return SPECTRUM_IO;
                pending=0;
            }
        }
        used+=count;
    }
    if(pending && !store_bytes(banked,bank,length-pending,bytes,pending)) return SPECTRUM_IO;
    return SPECTRUM_OK;
}
static enum spectrum_error rle(reader* r,uint8_t* output,unsigned length) { return rle_data(r,output,length,NULL,0); }
static enum spectrum_error raw_page(reader* r,uint8_t* out,unsigned length) {
    if(length>r->end-r->at) return SPECTRUM_FORMAT;
    if(out) for(unsigned used=0;used<length;) {
        const unsigned n=length-used<1024?length-used:1024;
        if(!source_read(r->source,r->at+used,out+used,n)) return SPECTRUM_IO;
        used+=n;
    }
    r->at+=length;return SPECTRUM_OK;
}
static enum spectrum_error load_bank(reader* r,spectrum* s,unsigned bank,bool commit) {
    if(16384U>r->end-r->at) return SPECTRUM_FORMAT;
    if(commit) {
        uint8_t bytes[1024];
        for(unsigned at=0;at<16384;at+=sizeof(bytes))
            if(!source_read(r->source,r->at+at,bytes,sizeof(bytes)) ||
               !spectrum_bank_write(s->memory,bank,at,bytes,sizeof(bytes))) return SPECTRUM_IO;
    }
    r->at+=16384;return SPECTRUM_OK;
}
enum spectrum_error spectrum_load_sna(spectrum* s,const spectrum_source* source) {
    if(SPECTRUM_HAS_TIMEX_2068) return SPECTRUM_UNSUPPORTED;
    uint8_t h[27];
    if(!source || (source->size!=49179 && source->size!=131103 && source->size!=147487)) return SPECTRUM_UNSUPPORTED;
    const bool banked=source->size!=49179;
    if(banked && (!s->memory || (!spectrum_is_pentagon(s) && !spectrum_is_128(s)))) return SPECTRUM_UNSUPPORTED;
    if(!source_read(source,0,h,sizeof(h))) return SPECTRUM_IO;
    const unsigned sp=word(h+23);
    if(h[25]>2 || h[26]>7 || (!banked && (sp<0x4000 || sp>0xFFFE))) return SPECTRUM_FORMAT;
    uint8_t footer[4]={0};
    if(banked) {
        if(!source_read(source,49179,footer,4)) return SPECTRUM_IO;
        if((footer[3] && s->disk.mode!=SPECTRUM_DISK_BETA) ||
           ((footer[2]&192) && !spectrum_is_128(s))) return SPECTRUM_UNSUPPORTED;
        const unsigned bank=footer[2]&7;
        if(source->size!=((bank==2 || bank==5)?147487U:131103U)) return SPECTRUM_FORMAT;
    }
    if(!spectrum_disk_snapshot(s) || (s->memory && !spectrum_memory_reset(s->memory))) return SPECTRUM_IO;
    if(s->memory && s->memory->extended) s->memory->control=4;
    reader r;reader_init(&r,source,27,source->size);
    enum spectrum_error error=SPECTRUM_OK;
    if(banked) {
        const unsigned banks[]={5,2,footer[2]&7U};
        for(unsigned i=0;i<3 && !error;++i) error=load_bank(&r,s,banks[i],true);
        r.at=49183;
        for(unsigned bank=0;bank<8 && !error;++bank)
            if(bank!=5 && bank!=2 && bank!=banks[2]) error=load_bank(&r,s,bank,true);
    } else if(s->memory) {
        const unsigned banks[]={5,2,0};
        for(unsigned i=0;i<3 && !error;++i) error=load_bank(&r,s,banks[i],true);
    } else error=raw_page(&r,s->ram,SPECTRUM_RAM_BYTES);
    if(error) return error;
    spectrum_reset_cpu(s);z80* z=&s->cpu;
    z->i=h[0];z->l_=h[1];z->h_=h[2];z->e_=h[3];z->d_=h[4];
    z->c_=h[5];z->b_=h[6];z->f_=h[7];z->a_=h[8];
    z->l=h[9];z->h=h[10];z->e=h[11];z->d=h[12];z->c=h[13];z->b=h[14];
    z->iy=word(h+15);z->ix=word(h+17);z->iff1=z->iff2=(h[19]&4)!=0;
    z->r=h[20];z->f=h[21];z->a=h[22];z->sp=(uint16_t)(sp+(banked?0:2));
    z->pc=banked?word(footer):(uint16_t)(read_byte(s,(uint16_t)sp)|((unsigned)read_byte(s,(uint16_t)(sp+1))<<8));
    z->interrupt_mode=h[25];s->border=h[26];
    if(s->memory) {
        if(!spectrum_memory_page(s->memory,banked?footer[2]:0x30)) return SPECTRUM_IO;
        if(footer[3]) spectrum_disk_m1(s,0x3D00,true);
    }
    spectrum_refresh_map(s);
    return SPECTRUM_OK;
}
static enum spectrum_error z80_pages(spectrum* s,const spectrum_source* source,const uint8_t* h,
                                     unsigned extra,bool banked,bool commit) {
    reader r;reader_init(&r,source,extra?32+extra:30,source->size);
    if(!extra) {
        enum spectrum_error error;
        if(h[12]&32) error=rle_data(&r,commit && !s->memory?s->ram:NULL,SPECTRUM_RAM_BYTES,commit?s->memory?s:NULL:NULL,32);
        else if(s->memory) {
            const unsigned banks[]={5,2,0};error=SPECTRUM_OK;
            for(unsigned i=0;i<3 && !error;++i) error=load_bank(&r,s,banks[i],commit);
        } else error=raw_page(&r,commit?s->ram:NULL,SPECTRUM_RAM_BYTES);
        if(error) return error;
        if(r.at==r.end) return SPECTRUM_OK;
        uint8_t marker[4];
        if(!(h[12]&32) || r.end-r.at!=4 || !source_read(source,r.at,marker,4)) return SPECTRUM_FORMAT;
        return !memcmp(marker,"\0\xED\xED\0",4)?SPECTRUM_OK:SPECTRUM_FORMAT;
    }
    unsigned pages=0;
    while(r.at<r.end) {
        uint8_t lo,hi,page;
        if(!get(&r,&lo) || !get(&r,&hi) || !get(&r,&page)) return r.io?SPECTRUM_IO:SPECTRUM_FORMAT;
        const unsigned length=lo|((unsigned)hi<<8);
        unsigned offset,bit;
        if(banked) {
            if(page<3 || page>10) return SPECTRUM_UNSUPPORTED;
            offset=page-3;bit=1U<<offset;
        } else if(page==8) { offset=0;bit=1; }
        else if(page==4) { offset=16384;bit=2; }
        else if(page==5) { offset=32768;bit=4; }
        else return SPECTRUM_UNSUPPORTED;
        if(pages&bit) return SPECTRUM_FORMAT;
        pages|=bit;
        const unsigned stored=length==65535?16384:length;
        if(!stored || stored>r.end-r.at) return SPECTRUM_FORMAT;
        const unsigned next=r.at+stored;
        reader block;reader_init(&block,source,r.at,next);
        enum spectrum_error error;
        if(banked) error=length==65535?load_bank(&block,s,offset,commit):rle_data(&block,NULL,16384,commit?s:NULL,offset);
        else if(s->memory) {
            const unsigned bank=offset==0?5:offset==16384?2:0;
            error=length==65535?load_bank(&block,s,bank,commit):rle_data(&block,NULL,16384,commit?s:NULL,bank);
        } else error=length==65535?raw_page(&block,commit?s->ram+offset:NULL,16384):rle(&block,commit?s->ram+offset:NULL,16384);
        if(error) return error;
        if(block.at!=next) return SPECTRUM_FORMAT;
        r.at=next;
    }
    return pages==(banked?255U:7U)?SPECTRUM_OK:SPECTRUM_FORMAT;
}
static unsigned z80_model(unsigned extra,unsigned hardware) {
    if(hardware<=1) return SPECTRUM_48;
    if(hardware==(extra==23?3:4)) return SPECTRUM_128;
    if(hardware==9) return SPECTRUM_P512;
    if(hardware==14) return SPECTRUM_TC2048;
    if(hardware==15) return SPECTRUM_TC2068;
    if(hardware==128) return SPECTRUM_TS2068;
    return UINT32_MAX;
}
enum spectrum_error spectrum_z80_model(const spectrum_source* source,unsigned* model) {
    uint8_t h[11];
    if(source->size<30) return SPECTRUM_FORMAT;
    if(!source_read(source,6,h,2)) return SPECTRUM_IO;
    *model=SPECTRUM_48;
    if(word(h)) return SPECTRUM_OK;
    if(source->size<37) return SPECTRUM_FORMAT;
    if(!source_read(source,30,h,8)) return SPECTRUM_IO;
    const unsigned extra=word(h);
    if((extra!=23 && extra!=54 && extra!=55) || (h[7]&128)) return SPECTRUM_UNSUPPORTED;
    *model=z80_model(extra,h[4]);
    return *model==UINT32_MAX?SPECTRUM_UNSUPPORTED:SPECTRUM_OK;
}
enum spectrum_error spectrum_load_z80(spectrum* s,const spectrum_source* source) {
    uint8_t h[30],extended[55];unsigned extra=0;uint16_t pc;bool banked=false;
    unsigned model=SPECTRUM_48;
    if(!source || source->size<30) return SPECTRUM_FORMAT;
    if(!source_read(source,0,h,sizeof(h))) return SPECTRUM_IO;
    if(h[12]==255) h[12]=1;
    if((h[29]&3)>2) return SPECTRUM_FORMAT;
    pc=word(h+6);
    if(!pc) {
        uint8_t length[2];
        if(source->size<32 || !source_read(source,30,length,2)) return SPECTRUM_FORMAT;
        extra=word(length);
        if(extra!=23 && extra!=54 && extra!=55) return SPECTRUM_UNSUPPORTED;
        if(source->size<32+extra) return SPECTRUM_FORMAT;
        if(!source_read(source,32,extended,extra)) return SPECTRUM_IO;
        model=z80_model(extra,extended[2]);banked=model==SPECTRUM_128 || model==SPECTRUM_P512;
        if(spectrum_timex_2068(model) && (!SPECTRUM_HAS_TIMEX_2068 || model!=spectrum_model(s))) return SPECTRUM_UNSUPPORTED;
        if(model==UINT32_MAX || (banked && (!s->memory || (!spectrum_is_pentagon(s) && !spectrum_is_128(s)))) ||
           (extended[5]&128) || (!SPECTRUM_HAS_TIMEX_2068 &&
           (model==SPECTRUM_TC2048?(extended[3] || !spectrum_timex_supported(extended[4])):extended[4])) ||
           (banked && (extended[3]&192) && !spectrum_is_128(s)) ||
           (model==SPECTRUM_P512 && !spectrum_is_pentagon(s)) ||
           (model==SPECTRUM_TC2048 && !SPECTRUM_HAS_SINCLAIR)) return SPECTRUM_UNSUPPORTED;
        pc=word(extended);
    }
    if(SPECTRUM_HAS_TIMEX_2068 && (!s->memory || !spectrum_timex_2068(model))) return SPECTRUM_UNSUPPORTED;
    enum spectrum_error error=z80_pages(s,source,h,extra,banked,false);
    if(SPECTRUM_HAS_TIMEX_2068 && !error && !spectrum_memory_sync(s->memory)) return SPECTRUM_IO;
    if(!error && (!spectrum_disk_snapshot(s) || (s->memory && !spectrum_memory_reset(s->memory)))) return SPECTRUM_IO;
    if(!error && s->memory && s->memory->extended) s->memory->control=4;
    if(!error) error=z80_pages(s,source,h,extra,banked,true);
    if(error) return error;
    spectrum_reset_cpu(s);z80* z=&s->cpu;
    z->a=h[0];z->f=h[1];z->c=h[2];z->b=h[3];z->l=h[4];z->h=h[5];
    z->pc=pc;z->sp=word(h+8);z->i=h[10];z->r=(h[11]&127)|((h[12]&1)<<7);
    z->e=h[13];z->d=h[14];z->c_=h[15];z->b_=h[16];z->e_=h[17];z->d_=h[18];
    z->l_=h[19];z->h_=h[20];z->a_=h[21];z->f_=h[22];z->iy=word(h+23);z->ix=word(h+25);
    z->iff1=h[27]!=0;z->iff2=h[28]!=0;z->interrupt_mode=h[29]&3;s->border=(h[12]>>1)&7;
    if(extra) {
        for(unsigned i=0;i<16;++i) PSG_writeReg(&s->ay,i,extended[7+i]);
        s->ay.adr=extended[6]&15;
    }
    if(!SPECTRUM_HAS_TIMEX_2068 && s->memory && !spectrum_memory_page(s->memory,banked?extended[3]:0x30)) return SPECTRUM_IO;
    if(SPECTRUM_HAS_SINCLAIR && model==SPECTRUM_TC2048) { s->extensions|=SPECTRUM_TIMEX;s->timex_mode=extended[4]; }
#if SPECTRUM_HAS_TIMEX_2068
    s->timex_hsr=extended[3];s->timex_mode=extended[4];
#endif
    spectrum_refresh_map(s);
    return SPECTRUM_OK;
}
