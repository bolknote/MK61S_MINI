#include "ui.h"
#include <string.h>

enum { COLOR_WIDTH=256, COLOR_LINES=64, WIDE_WIDTH=SPECTRUM_WIDE_WIDTH, WIDE_COLUMNS=SPECTRUM_WIDE_BEAM_CELLS,
       WIDE_GROUP_PIXELS=20, WIDE_PLANE_BLOCK_BYTES=2048, WIDE_NATIVE_GROUP=9*WIDE_COLUMNS,
       WIDE_NATIVE_ROW_BYTES=WIDE_NATIVE_GROUP/8 };
_Static_assert(WIDE_WIDTH*SPECTRUM_WIDE_STRIP_ROWS/2+2*WIDE_NATIVE_ROW_BYTES*SPECTRUM_WIDE_STRIP_ROWS
    <=SPECTRUM_VIDEO_WORK_BYTES,"Wide strip overlaps the disk cache");
_Static_assert(SPECTRUM_WIDE_CAPTURE_ROWS*WIDE_NATIVE_ROW_BYTES+2*WIDE_PLANE_BLOCK_BYTES<=SPECTRUM_VIDEO_WORK_BYTES,
    "Wide capture exceeds the workspace");
_Static_assert(SPECTRUM_WIDE_CAPTURE_ROWS==2*SPECTRUM_WIDE_STRIP_ROWS &&
    SPECTRUM_WIDE_STRIPS%2==0 && SPECTRUM_WIDE_HEIGHT%8==0,"Wide capture regions must contain two strips");

unsigned spectrum_video_mode(const spectrum* s) {
    const unsigned mode=spectrum_pentagon_video_mode(s);
    const unsigned timex=spectrum_timex_mode(s);
    return mode?mode:timex==SPECTRUM_VIDEO_HICOLOR || timex==SPECTRUM_VIDEO_HIRES?timex:0;
}

static unsigned ula_line(unsigned y) {
    return ((y&192)<<5)|((y&7)<<8)|((y&56)<<2);
}

static void hires_shades(unsigned pair,uint16_t shades[9]) {
    const unsigned ink=spectrum_color(pair),paper=spectrum_color(pair^7);
    for(unsigned i=0;i<=8;++i) {
        const unsigned rb=((ink&0xf81f)*i+(paper&0xf81f)*(8-i))>>3;
        const unsigned g=((ink&0x07e0)*i+(paper&0x07e0)*(8-i))>>3;
        shades[i]=(uint16_t)((rb&0xf81f)|(g&0x07e0));
    }
}

static bool video_read(const spectrum* s,const spectrum_video_snapshot* saved,unsigned bank,
                       unsigned offset,uint8_t* out,unsigned size) {
    if(saved && saved->io) return saved->io->read(saved->io->context,
        saved->address+(bank&1)*SPECTRUM_BANK_BYTES+offset,out,size);
#if SPECTRUM_HAS_BEAM_VIDEO && SPECTRUM_HAS_PENTAGON
    // Consecutive beam rows use different slices of the same 1 KiB pages.
    // Fill the cache once instead of opening a PSRAM transaction per slice.
    if(s->beam_io && bank!=5 && (offset&1023)+size<=1024) {
        const uint8_t* page=spectrum_memory_external_byte(s->memory,bank*SPECTRUM_BANK_BYTES+offset,false);
        if(!page) return false;
        memcpy(out,page,size);return true;
    }
#endif
    if(s->memory) return spectrum_bank_read(s->memory,bank,offset,out,size);
    memcpy(out,s->ram+offset,size);return true;
}

static bool capture_range(const spectrum* s,const spectrum_video_snapshot* saved,unsigned bank,
                          unsigned offset,unsigned bytes,uint8_t* work) {
    const uint32_t base=saved->address+(bank&1)*SPECTRUM_BANK_BYTES;
    while(bytes) {
        const unsigned count=bytes<4096?bytes:4096;
        if(!video_read(s,NULL,bank,offset,work,count) ||
           !saved->io->write(saved->io->context,base+offset,work,count)) return false;
        offset+=count;bytes-=count;
    }
    return true;
}
#if SPECTRUM_HAS_PENTAGON
static bool wide_capture(const spectrum* s,const spectrum_video_snapshot* saved,unsigned bank,uint8_t* work);
#endif

bool spectrum_video_capture(const spectrum* s,unsigned mode,uint8_t* work,spectrum_video_snapshot* saved) {
    const unsigned bank=s->memory && (s->memory->paging&8)?7:5;
    const bool timex=SPECTRUM_HAS_SINCLAIR && (mode==SPECTRUM_VIDEO_HICOLOR || mode==SPECTRUM_VIDEO_HIRES);
    saved->frames=s->frames;saved->border=timex?spectrum_border(s):0;
    saved->ulaplus=(s->extensions&SPECTRUM_ULAPLUS) && s->ulaplus_mode;
    if(timex && mode==SPECTRUM_VIDEO_HIRES) {
        const unsigned pair=(s->timex_mode>>3)&7;
        saved->border=spectrum_color(pair^7);
        hires_shades(pair,saved->palette);
    } else if(timex)
        for(unsigned i=0;i<(saved->ulaplus?64u:16u);++i) saved->palette[i]=spectrum_palette(s,i);
    if(!saved->io) return true;
#if SPECTRUM_HAS_PENTAGON
    if(mode==SPECTRUM_VIDEO_WIDE) return wide_capture(s,saved,bank,work);
#endif
    if(!SPECTRUM_HAS_PENTAGON || timex)
        return capture_range(s,saved,bank,0,14336,work);
    for(unsigned page=bank-1;page<=bank;++page) {
        // The two packed planes have a 2 KiB gap that the renderer skips.
        if(!capture_range(s,saved,page,0,SPECTRUM_BITMAP_BYTES,work) ||
           !capture_range(s,saved,page,8192,SPECTRUM_BITMAP_BYTES,work)) return false;
    }
    return true;
}

static void hicolor_attributes(const spectrum_video_snapshot* saved,uint8_t* attributes,unsigned cells) {
    const bool plus=saved->ulaplus;
    for(unsigned i=cells;i--;) {
        const unsigned a=attributes[i],group=plus?(a>>6)*16:(a&64)>>3;
        unsigned paper=group+((a>>3)&7)+(plus?8:0),ink=group+(a&7);
        if(!plus && (a&128) && (saved->frames&16)) { const unsigned t=paper;paper=ink;ink=t; }
        const uint16_t bg=saved->palette[paper],fg=saved->palette[ink];
        attributes[4*i]=(uint8_t)bg;attributes[4*i+1]=(uint8_t)(bg>>8);
        attributes[4*i+2]=(uint8_t)fg;attributes[4*i+3]=(uint8_t)(fg>>8);
    }
}

static uint32_t hires_coverage(unsigned bits) {
    // Eight source pixels become five coverage values in the range 0..8.
    // The two nibbles contribute to opposite ends, sharing the middle bin.
    static const uint16_t left[]={
        0x000,0x014,0x050,0x064,0x320,0x334,0x370,0x384,
        0x500,0x514,0x550,0x564,0x820,0x834,0x870,0x884
    };
    static const uint16_t right[]={
        0x000,0x005,0x023,0x028,0x050,0x055,0x073,0x078,
        0x410,0x415,0x433,0x438,0x460,0x465,0x483,0x488
    };
    return ((uint32_t)left[bits>>4]<<8)+right[bits&15];
}

static void hires_row(uint8_t* out,const uint8_t* even,const uint8_t* odd,unsigned cells) {
    for(unsigned x=0;x<cells;++x,out+=5) {
        const uint32_t a=hires_coverage(even[x]),b=hires_coverage(odd[x]);
        out[0]=(uint8_t)(a>>12);out[1]=(uint8_t)(a>>4);out[2]=(uint8_t)((a<<4)|(b>>16));
        out[3]=(uint8_t)(b>>8);out[4]=(uint8_t)b;
    }
}

static bool timex_strip(const spectrum* s,const spectrum_video_snapshot* saved,unsigned bank,unsigned strip,
                         uint8_t* pixels,bool hires) {
    enum { CELLS=COLOR_WIDTH*COLOR_LINES/8 };
    _Static_assert(5*CELLS<=SPECTRUM_VIDEO_WORK_BYTES,"Timex strip too large");
    uint8_t* source=pixels+4*CELLS;
    for(unsigned plane=0;plane<2;++plane) {
        const unsigned at=strip*CELLS+plane*8192;
        uint8_t* rows=pixels+plane*(hires?32:CELLS);
        if(!video_read(s,saved,bank,at,source,CELLS)) return false;
        for(unsigned y=0;y<COLOR_LINES;++y)
            memcpy(rows+y*(hires?64:32),source+ula_line(y),32);
    }
    if(hires) {
        // Interleaved native rows occupy 64 bytes before expansion.
        // Expand from the end so earlier source rows remain intact.
        for(unsigned y=COLOR_LINES;y--;) {
            uint8_t row[64];memcpy(row,pixels+64*y,sizeof(row));
            hires_row(pixels+160*y,row,row+32,32);
        }
    } else {
        hicolor_attributes(saved,pixels+CELLS,CELLS);
    }
    return true;
}

void spectrum_hicolor_flash(const spectrum* s,spectrum_hicolor_changes* changes) {
    const uint8_t* const attributes=(s->memory?s->memory->cache:s->ram)+8192;
    for(unsigned i=0;i<SPECTRUM_BITMAP_BYTES;++i)
        if(attributes[i]&128) spectrum_hicolor_dirty(changes,i);
}

void spectrum_timex_patch(const spectrum* s,const spectrum_video_snapshot* saved,unsigned mode,unsigned strip,
                          const spectrum_video_damage* d,uint8_t* pixels) {
    const uint8_t* const screen=s->memory?s->memory->cache:s->ram;
    const unsigned width=d->right-d->left,cells=width*(d->bottom-d->top);
    uint8_t* const attributes=pixels+cells;
    for(unsigned y=d->top;y<d->bottom;++y) {
        const unsigned at=ula_line(strip*COLOR_LINES+y)+d->left,offset=(y-d->top)*width;
        if(mode==SPECTRUM_VIDEO_HIRES)
            hires_row(pixels+5*offset,screen+at,screen+8192+at,width);
        else {
            memcpy(pixels+offset,screen+at,width);
            memcpy(attributes+offset,screen+8192+at,width);
        }
    }
    if(mode==SPECTRUM_VIDEO_HICOLOR) hicolor_attributes(saved,attributes,cells);
}

void spectrum_timex_frame(const spectrum_video_snapshot* saved,unsigned mode,unsigned strip,
                          const spectrum_video_damage* d,uint8_t* pixels,mk61_service_color_frame* f) {
    const unsigned cols=d->right-d->left,rows=d->bottom-d->top,cells=cols*rows;
    const bool hires=mode==SPECTRUM_VIDEO_HIRES;
    const unsigned unit=hires?10:8;
    *f=(mk61_service_color_frame){0};
    f->pixels=pixels;f->y=64+64*strip+d->top;f->width=unit*cols;f->height=rows;
    f->x=(hires?0:32)+unit*d->left;
    f->pixel_bytes=hires?5*cells:cells;
    f->format=(hires?MK61_COLOR_INDEX4:MK61_COLOR_CELL565)|MK61_COLOR_PRESERVE_OUTSIDE;
    if(hires) memcpy(f->palette,saved->palette,9*sizeof(*f->palette));
    else {f->tiles=pixels+cells;f->tile_bytes=4*cells;}
}

#if SPECTRUM_HAS_PENTAGON
static uint8_t colors(uint8_t byte) {
    // 16C packs the two brightness bits together above the two GRB triples.
#if SPECTRUM_HAS_BEAM_VIDEO
    // Each consecutive group of eight increments the left colour. The
    // four 64-byte groups select neither, left, right or both bright bits.
#define LEFT8(b) (b),(b)+16,(b)+32,(b)+48,(b)+64,(b)+80,(b)+96,(b)+112
#define PAIRS64(b) LEFT8(b),LEFT8(b+1),LEFT8(b+2),LEFT8(b+3),LEFT8(b+4),LEFT8(b+5),LEFT8(b+6),LEFT8(b+7)
    static const uint8_t pairs[256]={PAIRS64(0),PAIRS64(0x80),PAIRS64(8),PAIRS64(0x88)};
#undef PAIRS64
#undef LEFT8
    return pairs[byte];
#else
    return (uint8_t)(((byte&7)<<4)|((byte&0x40)>>3<<4)|((byte&0x80)>>4)|((byte&0x38)>>3));
#endif
}

static bool color_strip(const spectrum* s,const spectrum_video_snapshot* saved,unsigned bank,unsigned strip,uint8_t* pixels) {
    uint8_t* source=pixels+COLOR_WIDTH*COLOR_LINES/2;
    for(unsigned part=0;part<4;++part) {
        const unsigned offset=strip*2048+(part&2?8192:0);
        if(!video_read(s,saved,bank-1+(part&1),offset,source,2048)) return false;
        for(unsigned line=0;line<COLOR_LINES;++line) {
            const uint8_t* row=source+ula_line(line);
            uint8_t* target=pixels+line*(COLOR_WIDTH/2)+part;
            for(unsigned x=0;x<32;++x) target[4*x]=colors(row[x]);
        }
    }
    return true;
}

static void wide_row(uint8_t row[WIDE_COLUMNS],const uint8_t* low,const uint8_t* high) {
    memcpy(row,low+24,8);
    memcpy(row+8,high,32);
    memcpy(row+40,low+8,8);
}

static uint32_t wide_colors(uint32_t bits,uint8_t attr) {
    // Expand one bit per pixel into the low bit of each INDEX4 nibble.
    bits=(bits|(bits<<12))&0x000f000fu;
    bits=(bits|(bits<<6))&0x03030303u;
    bits=(bits|(bits<<3))&0x11111111u;
    const uint32_t paper=attr>>4;
    return paper*0x11111111u ^ bits*((attr&15)^paper);
}

static void wide_pixels(uint8_t* out,const uint8_t* bits,const uint8_t* attrs,unsigned columns) {
    // floor((6*x+3)/5) keeps 7, 6 and 7 pixels from each group of
    // three source cells. Pack their INDEX4 colors into ten bytes.
    for(unsigned col=0;col<columns;col+=3,out+=10) {
        const uint32_t a=bits[col],b=bits[col+1],c=bits[col+2];
        const uint32_t left=wide_colors(((a&0xc0)>>1)|(a&31),attrs[col]);
        const uint32_t middle=wide_colors(((b&0x7c)>>1)|(b&1),attrs[col+1]);
        const uint32_t right=wide_colors(((c&0xf0)>>1)|(c&7),attrs[col+2]);
        out[0]=(uint8_t)(left>>20);
        out[1]=(uint8_t)(left>>12);
        out[2]=(uint8_t)(left>>4);
        out[3]=(uint8_t)((left<<4)|((middle>>20)&15));
        out[4]=(uint8_t)(middle>>12);
        out[5]=(uint8_t)(middle>>4);
        out[6]=(uint8_t)((middle<<4)|((right>>24)&15));
        out[7]=(uint8_t)(right>>16);
        out[8]=(uint8_t)(right>>8);
        out[9]=(uint8_t)right;
    }
}

typedef struct { uint16_t first,bitmap,attribute;uint8_t rows,outer; } wide_area;
static const wide_area wide_areas[]={
    {0,0,0x1000,64,1},{64,0,0x1800,192,0},{256,0x1800,0x1300,48,1}
};
static const wide_area* wide_area_at(unsigned y) {
    return &wide_areas[y<64?0:y<256?1:2];
}

static void wide_attributes(uint8_t* attrs,unsigned count,bool flash) {
#if SPECTRUM_HAS_BEAM_VIDEO
    if(count==WIDE_COLUMNS && !((uintptr_t)attrs&3)) {
        uint8_t* row=__builtin_assume_aligned(attrs,4);
        for(unsigned i=0;i<WIDE_COLUMNS;i+=4) {
            uint32_t a;
            __builtin_memcpy(&a,row+i,4);
            uint32_t packed=(a&0x07070707u)|((a&0x78787878u)<<1)|((a&0x40404040u)>>3);
            // Exchange only the FLASH pairs, independently in each byte.
            if(flash) {
                uint32_t swaps=((a>>7)&0x01010101u)*15;
                uint32_t d=((packed>>4)^packed)&swaps;
                packed^=d|(d<<4);
            }
            __builtin_memcpy(row+i,&packed,4);
        }
        return;
    }
#endif
    for(unsigned i=0;i<count;++i) {
        const unsigned a=attrs[i];
        // Repeat BRIGHT in both INDEX4 colors and swap them during FLASH.
        unsigned packed=(a&7)|((a&0x78)<<1)|((a&0x40)>>3);
        if(flash && (a&0x80)) packed=(packed>>4)|(packed<<4);
        attrs[i]=(uint8_t)packed;
    }
}

static bool wide_native(const spectrum* s,unsigned bank,unsigned first,unsigned rows,uint8_t* raw,uint8_t* low) {
    uint8_t* high=low+WIDE_PLANE_BLOCK_BYTES;
    const wide_area* area=wide_area_at(first);
    const unsigned row=first-area->first,page=bank-area->outer,cells=rows/8;
    const unsigned attr_offset=area->attribute+row*4;
    if(!video_read(s,NULL,page,attr_offset,low,cells*32) ||
       !video_read(s,NULL,page,8192+attr_offset,high,cells*32)) return false;
    for(unsigned i=0;i<cells;++i) wide_row(raw+i*WIDE_NATIVE_GROUP,low+i*32,high+i*32);
    const unsigned bitmap=area->bitmap+ula_line(row&~63u);
    if(!video_read(s,NULL,page,bitmap,low,WIDE_PLANE_BLOCK_BYTES) ||
       !video_read(s,NULL,page,8192+bitmap,high,WIDE_PLANE_BLOCK_BYTES)) return false;
    for(unsigned cell=0;cell<cells;++cell,raw+=WIDE_NATIVE_GROUP) {
        for(unsigned line=0;line<8;++line) {
            const unsigned at=(row&56)*4+cell*32+line*256;
            wide_row(raw+(line+1)*WIDE_COLUMNS,low+at,high+at);
        }
    }
    return true;
}

static bool wide_capture(const spectrum* s,const spectrum_video_snapshot* saved,unsigned bank,uint8_t* work) {
    // Keep one snapshot per screen bank pair. The write tracker includes
    // hidden banks, so a bank switch needs only the regions actually written.
    const spectrum_pentagon_changes* changes=s->pentagon_video;
    const unsigned slot=(bank>>1)&1;
    const spectrum_video_damage* strips=changes && !(changes->repaint&(1u<<slot))?changes->strips[slot]:NULL;
    for(unsigned first=0;first<SPECTRUM_WIDE_HEIGHT;first+=SPECTRUM_WIDE_CAPTURE_ROWS) {
        const unsigned strip=first/SPECTRUM_WIDE_STRIP_ROWS;
        if(strips && !strips[strip].bottom && !strips[strip+1].bottom) continue;
        const unsigned remaining=SPECTRUM_WIDE_HEIGHT-first;
        const unsigned rows=remaining<SPECTRUM_WIDE_CAPTURE_ROWS?remaining:SPECTRUM_WIDE_CAPTURE_ROWS;
        if(!wide_native(s,bank,first,rows,work,work+SPECTRUM_WIDE_CAPTURE_ROWS*WIDE_NATIVE_ROW_BYTES) ||
           !saved->io->write(saved->io->context,saved->address+first*WIDE_NATIVE_ROW_BYTES,
                            work,rows*WIDE_NATIVE_ROW_BYTES)) return false;
    }
    return true;
}

static __attribute__((noinline)) bool wide_read_live(const spectrum* s,unsigned bank,unsigned first,unsigned rows,uint8_t* raw) {
    uint8_t planes[2*WIDE_PLANE_BLOCK_BYTES];
    return wide_native(s,bank,first,rows,raw,planes);
}

static bool wide_group_changed(const uint8_t* pixels,const uint8_t* bits,const uint8_t* attrs,unsigned group) {
    uint8_t old[WIDE_GROUP_PIXELS/2];
    wide_pixels(old,bits+group*3,attrs+group*3,3);
    return memcmp(pixels+group*sizeof(old),old,sizeof(old))!=0;
}

static void wide_damage(spectrum_video_damage* damage,unsigned line,const uint8_t* pixels,
                        const uint8_t* bits,const uint8_t* attrs) {
    // A dense row can enclose the damage by decoding only its two ends.
    unsigned left=0,right=WIDE_WIDTH/WIDE_GROUP_PIXELS;
    while(left<right && !wide_group_changed(pixels,bits,attrs,left)) ++left;
    if(left==right) return;
    while(right>left+1 && !wide_group_changed(pixels,bits,attrs,right-1)) --right;
    spectrum_video_include_cell(damage,left,line,1);
    spectrum_video_include_cell(damage,right-1,line,1);
}
static bool wide_strip(const spectrum* s,const spectrum_video_snapshot* saved,unsigned bank,unsigned first,
                       unsigned rows,uint8_t* pixels,mk61_service_color_frame* frame) {
    uint8_t* raw=pixels+WIDE_WIDTH*rows/2;
    const unsigned offset=first*WIDE_NATIVE_ROW_BYTES,bytes=rows*WIDE_NATIVE_ROW_BYTES;
    uint8_t* previous=NULL;
    if(saved->io) {
        if(!saved->io->read(saved->io->context,saved->address+offset,raw,bytes)) return false;
        if(saved->previous) {
            previous=raw+bytes;
            if(!saved->io->read(saved->io->context,saved->previous+offset,previous,bytes)) return false;
            if(!((saved->frames^saved->previous_frames)&16) && !memcmp(raw,previous,bytes)) {
                frame->height=0;return true;
            }
        }
    } else if(SPECTRUM_APP_PROFILE==3 || !wide_read_live(s,bank,first,rows,raw)) {
        // The dedicated Pentagon APP requires PSRAM at startup. Its
        // small updates already have their own packed SRAM path.
        return false;
    }
    spectrum_video_damage damage={0};
    uint8_t* target=pixels;
    for(unsigned cell=0;cell<rows/8;++cell,raw+=WIDE_NATIVE_GROUP) {
        wide_attributes(raw,WIDE_COLUMNS,(saved->frames&16)!=0);
        if(previous) wide_attributes(previous,WIDE_COLUMNS,(saved->previous_frames&16)!=0);
        const bool colors_same=previous && !memcmp(raw,previous,WIDE_COLUMNS);
        for(unsigned line=0;line<8;++line,target+=WIDE_WIDTH/2) {
            const unsigned at=(line+1)*WIDE_COLUMNS;
            wide_pixels(target,raw+at,raw,WIDE_COLUMNS);
            if(previous && (!colors_same || memcmp(raw+at,previous+at,WIDE_COLUMNS)))
                wide_damage(&damage,cell*8+line,target,previous+at,previous);
        }
        if(previous) previous+=WIDE_NATIVE_GROUP;
    }
    if(previous) {
        if(!damage.bottom) frame->height=0;
        else spectrum_pentagon_clip(SPECTRUM_VIDEO_WIDE,&damage,pixels,frame);
    }
    return true;
}

bool spectrum_pentagon_flash(const spectrum* s,uint8_t* work,spectrum_video_damage strips[SPECTRUM_WIDE_STRIPS],
                             spectrum_wide_gap gaps[SPECTRUM_WIDE_STRIPS]) {
    uint16_t columns[SPECTRUM_WIDE_STRIPS];
    for(unsigned strip=0;strip<SPECTRUM_WIDE_STRIPS;++strip) {
        const spectrum_video_damage* d=&strips[strip];
        // The write tracker already enclosed all RAM writes in this range.
        columns[strip]=(uint16_t)((1u<<d->right)-(1u<<d->left));
    }
    const unsigned bank=(s->memory->paging&8)?7:5;
    for(unsigned area=0;area<sizeof(wide_areas)/sizeof(*wide_areas);++area) {
        const wide_area* a=&wide_areas[area];
        const unsigned bytes=a->rows*4;
        if(!video_read(s,NULL,bank-a->outer,a->attribute,work,bytes) ||
           !video_read(s,NULL,bank-a->outer,a->attribute+8192,work+bytes,bytes)) return false;
        for(unsigned row=0;row<a->rows;row+=8) {
            uint8_t attrs[WIDE_COLUMNS];
            const unsigned offset=row*4,y=a->first+row;
            wide_row(attrs,work+offset,work+bytes+offset);
            const unsigned strip=y/SPECTRUM_WIDE_STRIP_ROWS;
            for(unsigned x=0;x<WIDE_COLUMNS;x+=3) {
                if(!((attrs[x]|attrs[x+1]|attrs[x+2])&128)) continue;
                const unsigned column=x/3;
                columns[strip]|=(uint16_t)(1u<<column);
                spectrum_video_include_cell(&strips[strip],column,y%SPECTRUM_WIDE_STRIP_ROWS,8);
            }
        }
    }
    for(unsigned strip=0;strip<SPECTRUM_WIDE_STRIPS;++strip) {
        const spectrum_video_damage* d=&strips[strip];
        unsigned left=0,right=0,previous=d->left;
        for(unsigned x=previous+1;x<d->right;++x) {
            if(!(columns[strip]&(1u<<x))) continue;
            if(x-previous-1>right-left) {left=previous+1;right=x;}
            previous=x;
        }
        // Require enough skipped RGB565 data to pay for one extra window.
        const unsigned saved=(right-left)*(d->bottom-d->top)*WIDE_GROUP_PIXELS*2;
        gaps[strip]=saved>=1920?(spectrum_wide_gap){left,right}:(spectrum_wide_gap){0};
    }
    return true;
}

static bool wide_live_cells(const spectrum* s,unsigned bank,unsigned offset,unsigned x,unsigned count,uint8_t* row) {
    while(count) {
        const unsigned end=x<8?8:x<40?40:48;
        const unsigned start=x<8?24+x:x<40?8192+x-8:x-32;
        const unsigned n=count<end-x?count:end-x;
        if(!video_read(s,NULL,bank,offset+start,row,n)) return false;
        row+=n;x+=n;count-=n;
    }
    return true;
}

bool spectrum_pentagon_patch(const spectrum* s,unsigned mode,unsigned strip,const spectrum_video_damage* d,
                            uint8_t* pixels,uint32_t wide_reference) {
    const unsigned bank=(s->memory->paging&8)?7:5,cols=d->right-d->left;
    if(mode==SPECTRUM_VIDEO_16C) {
        uint8_t row[32];
        for(unsigned y=d->top;y<d->bottom;++y,pixels+=4*cols) {
            const unsigned first=2048*strip+ula_line(y)+d->left;
            for(unsigned part=0;part<4;++part) {
                const unsigned page=bank-1+(part&1),at=first+(part&2?8192:0);
                if(!video_read(s,NULL,page,at,row,cols)) return false;
                for(unsigned x=0;x<cols;++x) pixels[4*x+part]=colors(row[x]);
            }
        }
    } else {
        uint8_t bits[WIDE_COLUMNS],attrs[WIDE_COLUMNS];
        const unsigned first=strip*SPECTRUM_WIDE_STRIP_ROWS,x=d->left*3,columns=cols*3;
        for(unsigned y=d->top;y<d->bottom;++y,pixels+=10*cols) {
            const wide_area* area=wide_area_at(first+y);
            const unsigned row=first+y-area->first,page=bank-area->outer;
            const uint32_t group=wide_reference+((first+y)/8)*WIDE_NATIVE_GROUP+x;
            const spectrum_memory_io* io=&s->memory->io;
            if(y==d->top || !(row&7)) {
                if(!wide_live_cells(s,page,area->attribute+(row/8)*32,x,columns,attrs)) return false;
                if(wide_reference && !io->write(io->context,group,attrs,columns)) return false;
                wide_attributes(attrs,columns,(s->frames&16)!=0);
            }
            if(!wide_live_cells(s,page,area->bitmap+ula_line(row),x,columns,bits)) return false;
            if(wide_reference && !io->write(io->context,group+((y&7)+1)*WIDE_COLUMNS,bits,columns)) return false;
            wide_pixels(pixels,bits,attrs,columns);
        }
    }
    return true;
}

static void index4_frame(const uint8_t* pixels,mk61_service_color_frame* frame) {
    *frame=(mk61_service_color_frame){0};
    frame->pixels=pixels;
    for(unsigned i=0;i<16;++i) frame->palette[i]=spectrum_color(i);
    frame->format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
}

void spectrum_pentagon_frame(unsigned mode,unsigned strip,const spectrum_video_damage* d,const uint8_t* pixels,
                             mk61_service_color_frame* f) {
    index4_frame(pixels,f);
    const unsigned unit=mode==SPECTRUM_VIDEO_WIDE?WIDE_GROUP_PIXELS:8;
    f->x=unit*d->left+(mode==SPECTRUM_VIDEO_WIDE?0:32);
    f->y=d->top+(mode==SPECTRUM_VIDEO_WIDE?8+strip*SPECTRUM_WIDE_STRIP_ROWS:64+strip*COLOR_LINES);
    f->width=unit*(d->right-d->left);f->height=d->bottom-d->top;
    f->pixel_bytes=f->width*f->height/2;
}

void spectrum_pentagon_wide_window(mk61_service_color_frame* frame,const spectrum_wide_gap* gap,bool right,
                                   uint8_t* pixels) {
    const unsigned first=frame->x/WIDE_GROUP_PIXELS;
    const unsigned pitch=frame->width/2;
    const unsigned skip=right?(gap->right-first)*(WIDE_GROUP_PIXELS/2):0;
    const unsigned bytes=right?pitch-skip:(gap->left-first)*(WIDE_GROUP_PIXELS/2);
    for(unsigned y=0;y<frame->height;++y)
        memcpy(pixels+y*bytes,frame->pixels+y*pitch+skip,bytes);
    frame->x+=2*skip;
    frame->width=2*bytes;
    frame->pixels=pixels;
    frame->pixel_bytes=bytes*frame->height;
}

void spectrum_pentagon_clip(unsigned mode,const spectrum_video_damage* d,uint8_t* pixels,mk61_service_color_frame* f) {
    const unsigned unit=mode==SPECTRUM_VIDEO_WIDE?10:4,pitch=f->width/2;
    const unsigned bytes=unit*(d->right-d->left),rows=d->bottom-d->top;
    const uint8_t* src=pixels+d->top*pitch+unit*d->left;
    if(src!=pixels || bytes!=pitch)
        for(unsigned y=0;y<rows;++y)memmove(pixels+y*bytes,src+y*pitch,bytes);
    f->x+=2*unit*d->left;f->y+=d->top;
    f->width=2*bytes;f->height=rows;f->pixel_bytes=bytes*rows;
}

#endif

#if SPECTRUM_HAS_BEAM_VIDEO
#if SPECTRUM_HAS_TIMEX
static void store_rgb565(uint8_t* out,uint16_t color) {
    out[0]=(uint8_t)color;out[1]=(uint8_t)(color>>8);
}
static void timex_beam(const spectrum* s,unsigned y,unsigned first,unsigned last,uint8_t* pixels) {
    const uint8_t* screen=s->memory?s->memory->cache:s->ram;
    const unsigned mode=spectrum_timex_mode(s),row=ula_line(y);
    pixels+=4*first;
    if(mode==SPECTRUM_VIDEO_HIRES) {
        const unsigned kind=128|((s->timex_mode>>3)&7);
        for(unsigned x=first;x<last;++x,pixels+=4) {
            pixels[0]=screen[row+x];pixels[1]=(uint8_t)kind;
            pixels[2]=screen[8192+row+x];pixels[3]=0;
        }
        return;
    }
    if(mode==1) screen+=8192;
    const unsigned attrs=mode==SPECTRUM_VIDEO_HICOLOR?8192+row:6144+(y>>3)*32;
    const bool plus=(s->extensions&SPECTRUM_ULAPLUS) && s->ulaplus_mode;
    // Both Timex modes span the same beam time. Use a common ten LCD
    // pixels per four guest T-states, including after a port FF write.
    for(unsigned x=first;x<last;++x,pixels+=4) {
        const unsigned a=screen[attrs+x],bits=screen[row+x];
        const unsigned group=plus?(a>>6)*16:(a&64)>>3;
        unsigned ink=group+(a&7),paper=group+((a>>3)&7);
        if(plus) {ink=s->ulaplus_palette[ink];paper=s->ulaplus_palette[paper+8];}
        else if((a&128) && (s->frames&16)) {unsigned swap=ink;ink=paper;paper=swap;}
        pixels[0]=(uint8_t)bits;pixels[1]=(uint8_t)plus;
        pixels[2]=(uint8_t)paper;pixels[3]=(uint8_t)ink;
    }
}
void spectrum_timex_beam_expand(uint8_t* pixels,unsigned rows) {
    static const uint8_t masks[]={128,128,64,32,16,8,8,4,2,1};
    unsigned last_kind=0;
    uint16_t shades[9];
    for(unsigned i=32*rows;i--;) {
        const unsigned bits=pixels[4*i],kind=pixels[4*i+1];
        const unsigned other=pixels[4*i+2],ink_code=pixels[4*i+3];
        uint8_t* out=pixels+20*i;
        if(kind&128) {
            if(kind!=last_kind) {hires_shades(kind&7,shades);last_kind=kind;}
            const uint32_t coverage[]={hires_coverage(bits),hires_coverage(other)};
            for(unsigned plane=0;plane<2;++plane)
                for(int shift=16;shift>=0;shift-=4,out+=2)
                    store_rgb565(out,shades[(coverage[plane]>>shift)&15]);
        } else {
            const uint16_t ink=kind?spectrum_ulaplus_color(ink_code):spectrum_color(ink_code);
            const uint16_t paper=kind?spectrum_ulaplus_color(other):spectrum_color(other);
            for(unsigned p=0;p<sizeof(masks);++p,out+=2) store_rgb565(out,bits&masks[p]?ink:paper);
        }
    }
}
#endif

#if SPECTRUM_HAS_PENTAGON
_Static_assert(2*SPECTRUM_BEAM_ROWS==32,"Wide strip uses one bit per bitmap or colour row");
static bool wide_beam_row(const spectrum* s,unsigned bank,unsigned offset,unsigned x,unsigned count,uint8_t* row) {
    if(count!=WIDE_COLUMNS || !s->beam_io)
        return wide_live_cells(s,bank,offset,x,count,row);
    // Both wings come from the same cache page. Consume them together
    // before fetching the middle, which can evict that page. Only the
    // central area can use bank 5, below the fixed bank's split tail.
    const unsigned base=bank*SPECTRUM_BANK_BYTES+offset;
    const uint8_t* low=bank==5?s->memory->cache+offset:spectrum_memory_external_byte(s->memory,base,false);
    if(!low) return false;
    memcpy(row,low+24,8);
    memcpy(row+40,low+8,8);
    const uint8_t* high=bank==5?s->memory->cache+offset+8192:spectrum_memory_external_byte(s->memory,base+8192,false);
    if(!high) return false;
    memcpy(row+8,high,32);
    return true;
}

unsigned spectrum_wide_beam_pack(uint8_t* dst,const uint8_t* src) {
    // The two planes can change independently on *any* line. Keep each
    // changed row once, compacting in place behind the beam's read pointer.
    const uint8_t* last[2]={NULL,NULL};
    uint32_t mask=0;
    unsigned bytes=0;
    for(unsigned i=0;i<2*SPECTRUM_BEAM_ROWS;++i,src+=WIDE_COLUMNS) {
        // Bitmap rows usually differ immediately. Avoid the resident
        // memcmp call on a mismatch, but still compare all candidate matches.
        if(last[i&1] && src[0]==last[i&1][0] && !memcmp(src,last[i&1],WIDE_COLUMNS)) continue;
        if(dst+bytes!=src) memcpy(dst+bytes,src,WIDE_COLUMNS);
        last[i&1]=dst+bytes;
        mask|=1u<<i;
        bytes+=WIDE_COLUMNS;
    }
    if(mask==3 && !memcmp(dst+WIDE_COLUMNS,dst+WIDE_COLUMNS+1,WIDE_COLUMNS-1)) {
        const unsigned pair=dst[WIDE_COLUMNS],ink=pair&15,paper=pair>>4;
        const bool full=dst[0]==0xdf && dst[1]==0x7d && dst[2]==0xf7;
        const bool empty=!(dst[0]|dst[1]|dst[2]);
        if(ink==paper || ((full || empty) && !memcmp(dst,dst+3,WIDE_COLUMNS-3))) {
            memset(dst,(full?ink:paper)*17,4);
            return 4;
        }
    }
    // No room or need for a mask if all 32 rows are present.
    if(mask!=UINT32_MAX) {memcpy(dst+bytes,&mask,4);bytes+=4;}
    return bytes;
}
bool spectrum_wide_beam_expand(uint8_t* pixels,const uint8_t* packed,unsigned bytes) {
    if(bytes==4) {
        memset(pixels,packed[0],WIDE_WIDTH*SPECTRUM_BEAM_ROWS/2);
        return true;
    }
    uint32_t mask=UINT32_MAX;
    if(bytes!=SPECTRUM_WIDE_BEAM_BYTES) {
        // A bad mask in PSRAM must not read the previous LCD strip or
        // decode past the end of the compact buffer.
        if(bytes<2*WIDE_COLUMNS+4 || bytes>SPECTRUM_WIDE_BEAM_BYTES) return false;
        memcpy(&mask,packed+bytes-4,4);
        if((mask&3)!=3 || (unsigned)__builtin_popcount(mask)*WIDE_COLUMNS+4!=bytes) return false;
    }
    const uint8_t *bits=packed,*attrs=packed+WIDE_COLUMNS;
    for(unsigned y=0;y<SPECTRUM_BEAM_ROWS;++y,mask>>=2,pixels+=WIDE_WIDTH/2) {
        if(mask&1) {bits=packed;packed+=WIDE_COLUMNS;}
        if(mask&2) {attrs=packed;packed+=WIDE_COLUMNS;}
        if(mask&3) wide_pixels(pixels,bits,attrs,WIDE_COLUMNS);
        else memcpy(pixels,pixels-WIDE_WIDTH/2,WIDE_WIDTH/2);
    }
    return true;
}
#endif

bool spectrum_beam_span(const spectrum* s,unsigned mode,unsigned y,unsigned first,unsigned last,unsigned rows,
                        uint8_t* pixels,const uint8_t* wide_colors) {
    if(rows!=1 && (mode!=SPECTRUM_VIDEO_16C || rows!=4 || (y&3) || first || last!=32)) return false;
#if SPECTRUM_HAS_PENTAGON
    if(mode==SPECTRUM_VIDEO_WIDE) {
        const wide_area* area=wide_area_at(y);
        const unsigned row=y-area->first,bank=((s->memory->paging&8)?7:5)-area->outer;
        const unsigned x=3*first,cols=3*(last-first);
        uint8_t* attrs=pixels+WIDE_COLUMNS+x;
        if(!wide_beam_row(s,bank,area->bitmap+ula_line(row),x,cols,pixels+x)) return false;
        // Ignore the four source pixels dropped by wide_pixels. Changes
        // confined to them must not force a new strip onto the LCD.
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        if(cols==WIDE_COLUMNS && !((uintptr_t)pixels&3)) {
            // Four groups of three cells per iteration. The repeating
            // DF 7D F7 mask starts on a different byte of each word.
            uint8_t* row=__builtin_assume_aligned(pixels,4);
            for(unsigned i=0;i<WIDE_COLUMNS;i+=12) {
                uint32_t v[3];
                __builtin_memcpy(v,row+i,12);
                v[0]&=0xdff77ddfu;v[1]&=0x7ddff77du;v[2]&=0xf77ddff7u;
                __builtin_memcpy(row+i,v,12);
            }
        } else
#endif
        for(unsigned i=x;i<x+cols;i+=3) {
            pixels[i]&=0xdf;pixels[i+1]&=0x7d;pixels[i+2]&=0xf7;
        }
        // Resolve FLASH and 7FFD here. Neither is necessarily the same when
        // this strip reaches the LCD, or even for the next span of this row.
        if(wide_colors) memcpy(attrs,wide_colors+x,cols);
        else {
            if(!wide_beam_row(s,bank,area->attribute+(row/8)*32,x,cols,attrs)) return false;
            wide_attributes(attrs,cols,(s->frames&16)!=0);
        }
        return true;
    }
    const unsigned bank=(s->memory->paging&8)?7:5,offset=ula_line(y)+first;
    const unsigned cols=last-first;
    pixels+=first*4;
    for(unsigned part=0;part<4;++part) {
        const unsigned page=bank-1+(part&1),at=offset+(part&2?8192:0);
        const uint8_t* src=page==5?s->memory->cache+at:
            spectrum_memory_external_byte(s->memory,page*SPECTRUM_BANK_BYTES+at,false);
        if(!src) return false;
        // The four row starts are 256 bytes apart within this page.
        // Consume them before fetching another plane can evict it.
        for(unsigned line=0;line<rows;++line) {
            const uint8_t* in=src+line*256;
            uint8_t* out=pixels+line*128+part;
            unsigned x=0;
            for(;x+4<=cols;x+=4) {
                uint8_t* dest=out+4*x;
                dest[0]=colors(in[x]);dest[4]=colors(in[x+1]);
                dest[8]=colors(in[x+2]);dest[12]=colors(in[x+3]);
            }
            for(;x<cols;++x) out[4*x]=colors(in[x]);
        }
    }
    return true;
#else
    (void)rows;(void)mode;(void)wide_colors;timex_beam(s,y,first,last,pixels);
    return true;
#endif
}
#endif

bool spectrum_video_snapshot_strip(const spectrum* s,const spectrum_video_snapshot* saved,unsigned mode,unsigned strip,
                                   uint8_t* pixels,mk61_service_color_frame* frame) {
    const bool timex=SPECTRUM_HAS_SINCLAIR && (mode==SPECTRUM_VIDEO_HICOLOR || mode==SPECTRUM_VIDEO_HIRES);
    if((!timex && (!SPECTRUM_HAS_PENTAGON || !s->memory ||
        (mode!=SPECTRUM_VIDEO_16C && mode!=SPECTRUM_VIDEO_WIDE))) ||
       strip>=(mode==SPECTRUM_VIDEO_WIDE?SPECTRUM_WIDE_STRIPS:3)) return false;
    const unsigned bank=saved->io?5:s->memory && (s->memory->paging&8)?7:5;
    if(timex) {
        static const spectrum_video_damage full={0,32,0,64};
        spectrum_timex_frame(saved,mode,strip,&full,pixels,frame);
        return timex_strip(s,saved,bank,strip,pixels,mode==SPECTRUM_VIDEO_HIRES);
    }
#if SPECTRUM_HAS_PENTAGON
    index4_frame(pixels,frame);
    if(mode!=SPECTRUM_VIDEO_WIDE) {
        frame->x=32;frame->y=64+strip*COLOR_LINES;frame->width=COLOR_WIDTH;frame->height=COLOR_LINES;
        frame->pixel_bytes=COLOR_WIDTH*COLOR_LINES/2;
        return color_strip(s,saved,bank,strip,pixels);
    }
    const unsigned first=strip*SPECTRUM_WIDE_STRIP_ROWS;
    const unsigned rows=strip+1==SPECTRUM_WIDE_STRIPS?SPECTRUM_WIDE_HEIGHT-first:SPECTRUM_WIDE_STRIP_ROWS;
    frame->y=8+first;frame->width=WIDE_WIDTH;frame->height=rows;
    frame->pixel_bytes=WIDE_WIDTH*rows/2;
    return wide_strip(s,saved,bank,first,rows,pixels,frame);
#else
    return false;
#endif
}

bool spectrum_video_strip(const spectrum* s,unsigned mode,unsigned strip,uint8_t* pixels,mk61_service_color_frame* frame) {
    spectrum_video_snapshot saved={0};
    return spectrum_video_capture(s,mode,pixels,&saved) && spectrum_video_snapshot_strip(s,&saved,mode,strip,pixels,frame);
}
