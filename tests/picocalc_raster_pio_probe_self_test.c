#define PICOCALC_LCD_READBACK_HOST
#define main raster_probe
#include "picocalc_raster_pio_probe.c"
#undef main
#include <assert.h>
#include <stdio.h>
#include <stdarg.h>
const mk61_app_api *mk61_api;
uint32_t mk61_app_image_crc,mk61_app_current_kind;
static uint16_t gram[320][320];
static unsigned reads,frames,calls,windows,op,param,y;
static bool selected,data_mode,reading,drawing,failed,corrupt,drop;
static uint32_t clock_us;
static uint32_t begin(void) { drawing=true;return 1; }
static void end(void) { assert(drawing && !reading);drawing=false; }
static void service(void) { clock_us+=100; }
bool picocalc_lcd_test_begin(void) { assert(drawing && !reading);return reading=true; }
bool picocalc_lcd_test_end(void) { assert(reading && !selected);reading=false;return true; }
bool picocalc_lcd_test_lines(void *ctx,bool cs,bool data) {
    (void)ctx;assert(reading);selected=cs;data_mode=data;return true;
}
bool picocalc_lcd_test_transfer(void *ctx,uint8_t out,uint8_t *in) {
    (void)ctx;assert(reading && selected);*in=0;
    if(!data_mode) { op=out;param=0;return true; }
    if(op==0x2a) { assert(param++<4);return true; }
    if(op==0x2b) {
        if(!param) y=out*256;
        if(param==1) y+=out;
        ++param;return true;
    }
    assert(op==0x2e && y<320 && param<=640);
    if(!param++) return true;
    if(drop && reads==157) return false;
    unsigned x=(param-2)/2;
    *in=(uint8_t)(gram[y][x]>>((param&1)?0:8));
    if(corrupt && y==255 && x==319) *in^=1;
    ++reads;return true;
}
static uint32_t request(uint32_t id,uint32_t op0,uint32_t b,uint32_t size,void *payload) {
    (void)b;
    if(id==MK61_SERVICE_CAPABILITIES) return ~0u;
    if(id==MK61_SERVICE_MICROS) return ++clock_us;
    if(id==MK61_SERVICE_DEBUG_WRITE) {
        if(strstr(payload,"RPIO FAIL")) failed=true;
        return 1;
    }
    assert(id==MK61_SERVICE_COLOR_DISPLAY && drawing && !reading);
    if(op0==MK61_COLOR_SPI_HZ) return *(uint32_t*)payload;
    if(op0==MK61_COLOR_END) return 1;
    if(!(calls++&1)) return 2;
    if(op0==MK61_COLOR_SCROLL_BEGIN) return frames?1:3;
    if(op0==MK61_COLOR_SCROLL_END) { ++frames;return 1; }
    if(op0==MK61_COLOR_INVERT) return 1;
    assert(op0==MK61_COLOR_PRESENT);
    const mk61_service_color_frame *f=payload;
    assert(size==sizeof(*f) && f->pixel_bytes==f->width*f->height/2);
    assert(f->format==(MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE));
    assert((f->width==320 && f->height==8) || (f->width==256 && f->height==16));
    ++windows;
    for(unsigned r=0;r<f->height;++r) for(unsigned x=0;x<f->width;++x) {
        unsigned pair=f->pixels[(r*f->width+x)/2];
        gram[f->y+r][f->x+x]=f->palette[(x&1)?pair&15:pair>>4];
    }
    return 1;
}
static int format(char *out,uint32_t n,const char *fmt,va_list args) { return vsnprintf(out,n,fmt,args); }
static const mk61_app_services services={MK61_APP_SERVICES_MAGIC,MK61_APP_SERVICES_VERSION,sizeof(services),NULL,request,NULL,format,NULL};
static const void *query(uint32_t id,uint32_t v) {
    return id==MK61_APP_SERVICE_COMMON && v==MK61_APP_SERVICES_VERSION?&services:NULL;
}
int main(void) {
    mk61_app_api api={0};
    api.magic=MK61_APP_API_MAGIC;api.version=MK61_APP_API_VERSION;api.struct_size=sizeof(api);
    api.service=service;api.graphics_begin=begin;api.graphics_end=end;api.query_service=query;mk61_api=&api;
    assert(!raster_probe() && !failed && !reading && !drawing);
    assert(windows==100 && frames==4 && reads==2*640*(304+192));
    corrupt=true;
    assert(raster_probe()==2 && failed && !reading && !drawing);
    corrupt=false;failed=false;drop=true;reads=0;
    assert(raster_probe()==2 && failed && !reading && !drawing);
    puts("PASS: 100 windows, 292864 GRAM pixels, dropped transfer and corrupted pixel detected");
}
