/* Hardware-only LCD qualification. Use the same INDEX4 windows and queue as
 * PENRASTR. Read back the panel itself while no M3 stream is active. */
#include "mk61_app.h"
#include "picocalc_lcd_readback.h"
#include "picocalc_lcd_spi1_readback.h"
#include <string.h>

static const mk61_app_services *svc;
static uint8_t packed[2048],row[640];
static const uint16_t colors[16]={
    0,0xffff,0x5555,0xaaaa,0xf800,0x07e0,0x001f,0x1234,
    0x8001,0x7ffe,0x0180,0x40b3,0x00ff,0xff00,0x69c3,0x963c
};
static void report(const char *text) {
    svc->call(MK61_SERVICE_DEBUG_WRITE,(uint32_t)strlen(text),0,0,(void *)text);
}
static bool send(unsigned op,void *data,unsigned size) {
    const uint32_t now=svc->call(MK61_SERVICE_MICROS,0,0,0,NULL);
    do {
        unsigned r=svc->call(MK61_SERVICE_COLOR_DISPLAY,op,0,size,data);
        if(r==1 || (op==MK61_COLOR_SCROLL_BEGIN && r==3)) return true;
        if(r!=2) return false;
        mk61_api->service();
    } while((uint32_t)(svc->call(MK61_SERVICE_MICROS,0,0,0,NULL)-now)<2000000u);
    return false;
}
static unsigned pattern(unsigned x,unsigned y,unsigned pass) {
    // Include long runs, a checkerboard and sharply changing row boundaries.
    unsigned n=(y&7)<2?x>>5:(y&7)<4?2+(x&1):x*13+y*7+(x>>3)+(y>>3);
    return (n^(pass?15:0))&15;
}
static bool test(unsigned width,unsigned height,unsigned rows,unsigned pass) {
    const unsigned left=(320-width)/2,top=(320-height)/2;
    mk61_service_color_scroll scroll={0,320,0,0};
    if(!send(MK61_COLOR_SCROLL_BEGIN,&scroll,sizeof(scroll))) return false;
    mk61_service_color_frame f={0};
    f.x=left;f.width=width;f.height=rows;f.pixels=packed;f.pixel_bytes=width*rows/2;
    f.format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
    memcpy(f.palette,colors,sizeof(colors));
    for(unsigned y=top;y<top+height;y+=rows) {
        f.y=y;
        unsigned i=0;
        for(unsigned r=0;r<rows;++r) for(unsigned x=left;x<left+width;x+=2)
            packed[i++]=(uint8_t)(pattern(x,y+r,pass)<<4|pattern(x+1,y+r,pass));
        if(!send(MK61_COLOR_PRESENT,&f,sizeof(f))) return false;
    }
    // SCROLL_END queues a final job. The no-op INVERT is an idle barrier.
    uint32_t normal=0;
    if(!send(MK61_COLOR_SCROLL_END,NULL,0) || !send(MK61_COLOR_INVERT,&normal,sizeof(normal))) return false;
    picocalc_lcd_read_bus bus={NULL,hw_lines,hw_transfer};
    for(unsigned y=top;y<top+height;++y) {
        if(!hw_begin()) return false;
        const bool ok=picocalc_lcd_read_row565(&bus,y,row);
        if(!hw_end() || !ok) return false;
        for(unsigned x=left;x<left+width;++x) {
            unsigned got=row[2*x]|(row[2*x+1]<<8),expected=colors[pattern(x,y,pass)];
            if(got!=expected) {
                char text[96];
                mk61_app_snprintf(svc,text,sizeof(text),"RPIO x=%u y=%u got=%04X expected=%04X\n",x,y,got,expected);
                report(text);
                return false;
            }
        }
        mk61_api->service();
    }
    return true;
}
int main(void) {
    svc=mk61_app_get_services(mk61_api,MK61_SERVICE_CAP_COLOR_DISPLAY|MK61_SERVICE_CAP_DEBUG_IO|MK61_SERVICE_CAP_FORMAT);
    if(!svc || !mk61_api->graphics_begin()) return 1;
    uint32_t hz=24000000;
    bool ok=svc->call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_SPI_HZ,0,sizeof(hz),&hz)==hz;
    for(unsigned pass=0;ok && pass<2;++pass)
        ok=test(320,304,8,pass) && test(256,192,16,pass);
    svc->call(MK61_SERVICE_COLOR_DISPLAY,MK61_COLOR_END,0,0,NULL);
    mk61_api->graphics_end();
    report(ok?"RPIO PASS pixels=292864\n":"RPIO FAIL\n");
    return ok?0:2;
}
