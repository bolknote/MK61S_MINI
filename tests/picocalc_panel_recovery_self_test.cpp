#include "worker_deadline_trace.hpp"
#include "pwm_duty_ring.hpp"
// HOST-only controller boundary. Panel::flush/transfer are included verbatim
// from production hardware.cpp by picocalc_panel_recovery_self_test.py.
#include "rust_types.h"
#include "lcd_scroll.hpp"
#include "lcd_shell_update.hpp"
#include "diagnostics.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// Drawing is outside this test: supply already-rendered LCD rows while using
// the actual Panel class, Scroll and Update rather than a mirrored driver.
#define MK61_PICOCALC_SCREEN_HPP
namespace picocalc {
struct KeyEvent;
class Screen {
public:
    static constexpr unsigned WIDTH=lcd::WIDTH, HEIGHT=lcd::HEIGHT, BYTES=lcd::BYTES;
    std::array<u8,BYTES> pixels{};
    lcd::Region region{};
    lcd::ShellTheme theme{};
    const u8* data() const { return pixels.data(); }
    const lcd::ShellTheme& color_theme() const { return theme; }
    lcd::Region scroll_region() const { return region; }
};
}
#define private public
#include "hardware.hpp"
#undef private
#include "picocalc_raster_pio_fixture.hpp"
#ifdef MK61_TEST_RASTER16
#include "lcd_wide_dma.hpp"
namespace picocalc::lcd { WideRefill wide_refill{}; }
#endif

namespace picocalc {
namespace {
void require(bool condition,const char* message) {
    if(!condition) throw std::runtime_error(message);
}
struct Command { u8 op;std::vector<u8> data; };
void traced_frame_transfer(void(*transfer)(void*),void* context);
void injected_crc_work();
bool inject_crc_work=false,mask_crc_irq=false;
audio_stream::DutyRing::Result injected_pwm_result=audio_stream::DutyRing::EARLY;
struct Controller {
    static constexpr unsigned GRAM_ROWS=480;
    std::array<u16,lcd::WIDTH*GRAM_ROWS> colors{};
    std::vector<Command> commands;
    lcd::Region region{0,GRAM_ROWS};
    unsigned origin=0,x0=0,x1=319,y0=0,y1=319,cursor=0;
    unsigned spi_mode=0,mode3_windows=0;
    bool cs_high=true;
    bool pending=false,fail_completion=false,inverted=false,partial=false,display_on=true;
    bool crc_during_transfer=false;
    unsigned crc_calls=0;
    bool ignore_scroll_while_blank=false;
    unsigned partial_first=0,partial_last=479;
    void* context=nullptr;
    void (*transfer)(void*)=nullptr;
    void* next_context=nullptr;
    void (*next_transfer)(void*)=nullptr;
    std::function<void()> on_finish;
    unsigned word(const u8* data) { return ((unsigned)data[0]<<8)|data[1]; }
    void command(u8 op,const u8* data,unsigned count) {
        require(spi_mode==0,"LCD commands use SPI mode 0");
        commands.push_back({op,count?std::vector<u8>(data,data+count):std::vector<u8>{}});
        if(op==0x33) {
            require(count==6,"VSCRDEF length");
            region={(u16)word(data),(u16)word(data+2)};
            require(region.height && region.top+region.height+word(data+4)==GRAM_ROWS,
                    "VSCRDEF must cover all 480 GRAM rows");
        } else if(op==0x37) {
            require(count==2,"VSCSAD length");
            if(!ignore_scroll_while_blank || display_on) origin=word(data);
        } else if(op==0x2A) {
            require(count==4,"CASET length");x0=word(data);x1=word(data+2);
        } else if(op==0x2B) {
            require(count==4,"PASET length");y0=word(data);y1=word(data+2);
        } else if(op==0x2C) {
            require(count==0,"RAMWR length");cursor=0;
        } else if(op==0x30) {
            require(count==4,"PTLAR length");partial_first=word(data);partial_last=word(data+2);
            require(partial_first<=partial_last && partial_last<480,"partial area bounds");
        } else if(op==0x12 || op==0x13) {
            require(count==0,"partial mode command length");partial=op==0x12;
        } else if(op==0x20 || op==0x21) {
            require(count==0,"inversion command length");inverted=op==0x20;
        } else if(op==0x28 || op==0x29) {
            require(count==0,"display on/off command length");display_on=op==0x29;
        } else require(false,"unexpected controller command");
    }
    void pixels(const u16* source,unsigned count) {
        if(!cursor && spi_mode==3) ++mode3_windows;
        const unsigned width=x1-x0+1;
        require(x0<=x1 && x1<lcd::WIDTH && y0<=y1 && y1<480,"bounded LCD window");
        require(cursor+count<=width*(y1-y0+1),"bounded pixel payload");
        for(unsigned i=0;i<count;++i,++cursor) {
            const unsigned x=x0+cursor%width,y=y0+cursor/width;
            colors[y*lcd::WIDTH+x]=source[i];
        }
    }
    const u16* visible_row(unsigned y) const {
        const unsigned physical=y<region.top || y>=region.top+region.height?y:
            region.top+(y-region.top+origin-region.top)%region.height;
        return colors.data()+physical*lcd::WIDTH;
    }
    bool visible(const Screen& expected) const {
        if(origin<region.top || origin>=region.top+region.height) return false;
        const auto& theme=expected.color_theme();
        std::array<u16,lcd::WIDTH> background;
        for(unsigned y=0;y<lcd::HEIGHT;++y) {
            theme.background_row(0,y,lcd::WIDTH,background.data());
            const u16* actual=visible_row(y);
            const u8* bitmap=expected.data()+y*lcd::STRIDE;
            for(unsigned x=0;x<lcd::WIDTH;++x) {
                const bool ink=bitmap[x/8]&(0x80U>>(x%8));
                if(actual[x]!=(ink?lcd::color(theme.at(x,y)):background[x])) return false;
            }
        }
        return true;
    }
    unsigned count(u8 op) const {
        unsigned n=0;for(const auto& c:commands) n+=c.op==op;return n;
    }
    void run() {
        require(pending && transfer,"queued actual Panel transfer");
        traced_frame_transfer(transfer,context);
        context=next_context;transfer=std::exchange(next_transfer,nullptr);pending=transfer!=nullptr;
    }
} controller;
constexpr unsigned DC=0,CS=1;
constexpr int SPI_CPOL_0=0,SPI_CPHA_0=0,SPI_CPOL_1=1,SPI_CPHA_1=1,SPI_MSB_FIRST=0;
int spi1=1;
u32 hardware_spi_hz=12000000,clock_changes=0;
u32 spi_set_baudrate(int,u32 requested) {
    require(!controller.pending,"SPI clock changes only after the queued LCD transfer finishes");
    ++clock_changes;hardware_spi_hz=requested>=24000000?24000000:12000000;
    return hardware_spi_hz;
}
alignas(4) u16 scanlines[lcd::STRIP_ROWS*lcd::WIDTH]{};
u64 clock_now=0;
#ifdef MK61_TEST_RASTER16
alignas(4) u16 chained_scanlines[lcd::STRIP_ROWS*lcd::WIDTH]{};
u32 time_us_32() { return u32(clock_now); }
#endif
u64 time_us_64() { return ++clock_now; }
void busy_wait_us(unsigned) {}
void gpio_put(unsigned pin,bool high) { if(pin==CS) controller.cs_high=high; }
void spi_set_format(int,unsigned,int polarity,int phase,int) {
    const unsigned mode=2u*polarity+phase;
    require(mode==controller.spi_mode || controller.cs_high,"SPI mode changes only with CS high");
    controller.spi_mode=mode;
}
int spi_write_blocking(int,const u8* bytes,unsigned count) {
    require(count==1 && bytes[0]==0x2C && controller.spi_mode==0,"RAMWR command in SPI mode 0");
    controller.command(bytes[0],nullptr,0);return 1;
}
void command(u8 op,const u8* data=nullptr,unsigned size=0) { controller.command(op,data,size); }
}
namespace diagnostics {
Scope::Scope(Point point):point_(point),start_(0),generation_(0) {}
Scope::~Scope() { (void)point_;(void)start_;(void)generation_; }
}
namespace io_worker {
auto following_frame(const void* context) -> void(*)(void*) {
    return controller.next_context==context?controller.next_transfer:nullptr;
}
bool frame_pending() { return controller.pending; }
bool frame_slot_available() { return !controller.next_transfer; }
bool frames_suspended() { return false; }
bool submit_frame(void* context,void (*transfer)(void*),bool allow_queue=false) {
    if(controller.pending) {
        if(!allow_queue || !frame_slot_available()) return false;
        controller.next_context=context;controller.next_transfer=transfer;return true;
    }
    controller.context=context;controller.transfer=transfer;controller.pending=true;return true;
}
void service() {}
void drain() { while(controller.pending) controller.run(); }
}
namespace dma_support {
u32 crc32(const u8* bytes,unsigned size,void (*progress)()) {
    ++controller.crc_calls;
    if(progress)progress();
    injected_crc_work();
    u32 result=0;for(unsigned i=0;i<size;++i) result=result*33U+bytes[i];return result;
}
}
void Panel::start_scanline(const u16* pixels,unsigned count) { controller.pixels(pixels,count); }
bool Panel::finish_scanline(bool) {
    if(controller.on_finish) std::exchange(controller.on_finish,{})();
    if(controller.fail_completion) { controller.fail_completion=false;return false; }
    return true;
}
bool Panel::transfer_chain(const lcd::Rect& rect,u32&,const mk61_service_color_frame* frame) {
    stream_.reset(rect);
    if(controller.crc_during_transfer && frame) {
        strip_crc_=dma_support::crc32(frame->pixels,frame->pixel_bytes+frame->tile_bytes,nullptr);
        strip_crc_ready_=true;
    }
    for(unsigned i=0;i<stream_.count;++i) {
        const auto block=lcd::Stream::prepare(rect,i,scanlines,[&](unsigned row,u16* out) {
            if(frame) lcd::color_scanline(*frame,rect,row,out,color_palette_);
            else lcd::shell_scanline(previous_bytes(),rect,row,previous_theme_,out);
        });
        controller.pixels(scanlines,block.count);
        if(!finish_scanline()) return false;
    }
    return true;
}
#ifdef MK61_TEST_RASTER16
#ifdef MK61_TEST_RASTER_WIDE
bool Panel::transfer_raster_chain(const mk61_service_color_frame& frame,u32&) {
    lcd::wide_refill.started_us=time_us_32();
    publish_raster_chain(frame);
#else
bool Panel::transfer_raster16(const mk61_service_color_frame& frame,u32&) {
    lcd::wide_refill.started_us=time_us_32();
    publish_raster16(frame);
#endif
    for(unsigned i=0;i<stream_.count;++i) {
        const auto& segment=stream_.segments[i];
        controller.pixels(reinterpret_cast<const u16*>(segment.source),segment.count);
        if(!finish_scanline()) return false;
    }
    return true;
}
#endif
bool Panel::transfer_fill(u16 color,unsigned width,unsigned height) {
    for(unsigned x=0;x<width;++x) scanlines[x]=color;
    for(unsigned y=0;y<height;++y) {
        controller.pixels(scanlines,width);
        if(!finish_scanline()) return false;
    }
    return true;
}

#include "picocalc_panel_production.inc"
namespace {
void traced_frame_transfer(void(*transfer)(void*),void* context) {
    io_worker::FrameDeadlineScope frame(WorkerDeadlineTrace::FRAME);transfer(context);
}
void injected_crc_work() {
    if(!inject_crc_work)return;
    inject_crc_work=false;
    using audio_stream::DutyRing;
    DutyRing ring;std::array<u32,64> samples{};
    ring.prime_block(samples.data(),[](u32* out,unsigned n){for(unsigned i=0;i<n;++i)out[i]=i;});
    const u64 first=clock_now,dma_start=first-1260;
    // Boundary model only: inject750us of work at the real Panel CRC call.
    // A pending highest-priority IRQ is delayed only in the masked control.
    clock_now=first+(mask_crc_irq?750:20);
    injected_pwm_result=ring.refill_block(samples.data(),[&]{return u32((clock_now-dma_start)/40);},
        [&](u32* out,unsigned n){for(unsigned i=0;i<n;++i)out[i]=i;clock_now+=100;});
    if(injected_pwm_result==DutyRing::LATE)io_worker::deadline_trace.audio_fault(u32(clock_now));
    if(!mask_crc_irq)clock_now+=730;
}
}

}

namespace {
using namespace picocalc;
u32 random_word=0x239A14B7;
u8 byte() { random_word^=random_word<<13;random_word^=random_word>>17;random_word^=random_word<<5;return (u8)random_word; }
Screen shifted(const Screen& before,int delta) {
    Screen next=before;
    for(unsigned y=0;y<before.region.height;++y) {
        const int source=(int)y+delta;
        for(unsigned x=0;x<lcd::STRIDE;++x)
            next.pixels[(before.region.top+y)*lcd::STRIDE+x]=source>=0 && source<before.region.height?
                before.pixels[(before.region.top+source)*lcd::STRIDE+x]:byte();
    }
    return next;
}
void recovery(lcd::Region region,bool fail_first) {
    controller=Controller{};Panel panel;Screen frame;frame.region=region;
    for(auto& value:frame.pixels) value=byte();
    require(panel.flush(frame),"initial frame accepted");
    require(!panel.flush(frame),"busy panel does not acknowledge an unsubmitted frame");
    controller.run();require(controller.visible(frame),"initial exact frame");
    require(panel.flush(frame) && !controller.pending,"identical completed frame acknowledged without DMA");
    if(fail_first) {
        frame=shifted(frame,16);controller.commands.clear();controller.fail_completion=true;
        panel.flush(frame);controller.run();
        require(controller.count(0x33)==1 && controller.count(0x37)==0 && panel.errors()==1,
                "fault must follow first VSCRDEF and precede VSCSAD");
        controller.commands.clear();panel.flush(frame);
        require(panel.update_.count==1 && panel.update_.bytes==lcd::WIDTH*lcd::HEIGHT*2,"full recovery frame");
        controller.run();
        if(controller.count(0x33)>1 || controller.count(0x37)!=1) {
            std::fprintf(stderr,"Partial-region recovery top=%u height=%u: VSCRDEF=%u VSCSAD=%u origin=%u expected=%u\n",
                         region.top,region.height,controller.count(0x33),controller.count(0x37),controller.origin,region.top);
            require(false,"recovery must publish the zero-offset origin of the actual scroll region");
        }
        require(controller.region==region && controller.origin==region.top && panel.scroll_offset()==0,
                "partial zero-offset origin includes fixed top");
        require(controller.visible(frame),"all recovery pixels and fixed header/footer exact");
    }
    unsigned offset=0,steps=0;bool forward_wrap=false,backward_wrap=false;
    for(int delta:{61,61,61,61,61,61,-47,-47,-47,-47,-47,-47}) {
        const unsigned before=offset;
        offset=(offset+(delta%(int)region.height+region.height)%region.height)%region.height;
        forward_wrap|=delta>0 && offset<before;backward_wrap|=delta<0 && offset>before;
        frame=shifted(frame,delta);controller.commands.clear();panel.flush(frame);controller.run();
        require(controller.region==region && controller.origin==region.top+offset && panel.scroll_offset()==offset,
                "successful scroll maps absolute controller origin");
        require(controller.visible(frame),"successful bidirectional wrapping frame exact");++steps;
    }
    require(forward_wrap && backward_wrap,"fixture exercises both wrap directions");
    require(panel.scroll_offset()!=0,"configured-region fault starts from nonzero offset");
    frame.region=region.top==42?lcd::Region{40,240}:lcd::Region{42,238};frame.pixels[0]^=1;
    const auto previous_errors=panel.errors();
    controller.commands.clear();controller.fail_completion=true;panel.flush(frame);controller.run();
    require(controller.count(0x33)==1 && controller.count(0x37)==0 && panel.errors()==previous_errors+1,
            "region-switch fault follows VSCRDEF and precedes VSCSAD");
    require(controller.region==frame.region,"fault actually changed controller region");
    controller.commands.clear();panel.flush(frame);
    require(panel.update_.count==1 && panel.update_.bytes==lcd::WIDTH*lcd::HEIGHT*2,
            "configured-region failure forces full retry");
    controller.run();
    require(controller.count(0x33)<=1 && controller.count(0x37)==1,
            "configured-region retry publishes the origin of the actual scroll region");
    require(controller.region==frame.region && controller.origin==frame.region.top && panel.scroll_offset()==0,
            "region switch resets absolute origin");
    require(controller.visible(frame),"region-switch full redraw exact");
    frame.region={};frame.pixels[1]^=1;panel.flush(frame);controller.run();
    require(controller.region==lcd::Region{0,320} && controller.origin==0 && controller.visible(frame),
            "leaving scroll view restores ordinary full-screen mapping");
    std::printf("Panel actual flush/transfer: top=%u height=%u first_failure_recovery=%u scrolls=%u both_wraps configured_region_failure_retry fixed_pixels PASS\n",
                region.top,region.height,fail_first?1U:0U,steps);
}
void changed_view_before_retry(lcd::Region initial,lcd::Region failed,bool ordinary_exit) {
    controller=Controller{};Panel panel;Screen frame;frame.region=initial;
    for(auto& value:frame.pixels) value=byte();
    panel.flush(frame);controller.run();
    frame=shifted(frame,16);panel.flush(frame);controller.run();
    require(controller.region==initial && controller.origin==initial.top+16 && controller.visible(frame),
            "view-change fixture begins with a successfully configured scroll");
    if(ordinary_exit) {
        frame.region={};frame.pixels[0]^=1;panel.flush(frame);controller.run();
        require(controller.region==lcd::Region{0,320} && controller.origin==0 &&
                panel.configured_region_==lcd::Region{0,320} && controller.visible(frame),
                "ordinary fixture has cached full-screen definition and origin zero");
    }
    frame.region=failed;frame.pixels[2]^=1;
    controller.commands.clear();controller.fail_completion=true;
    panel.flush(frame);controller.run();
    require(controller.count(0x33)==1 && controller.count(0x37)==0 && panel.errors()==1 && controller.region==failed,
            "changed-view fault follows the actual definition change before origin publication");
    frame.region=ordinary_exit?lcd::Region{}:initial;frame.pixels[3]^=1;
    const auto expected=ordinary_exit?lcd::Region{0,320}:initial;
    controller.commands.clear();panel.flush(frame);
    require(panel.update_.count==1 && panel.update_.bytes==lcd::WIDTH*lcd::HEIGHT*2,
            "view change before retry still forces a full frame");
    controller.run();
    const bool visible=controller.visible(frame);
    if(controller.count(0x33)!=1 || controller.count(0x37)!=1 || controller.region!=expected ||
       controller.origin!=expected.top || panel.scroll_offset()!=0 || !visible) {
        std::fprintf(stderr,"View changed before retry initial=%u/%u failed=%u/%u target=%u/%u: VSCRDEF=%u VSCSAD=%u actual=%u/%u cached=%u/%u origin=%u visible=%u\n",
                     initial.top,initial.height,failed.top,failed.height,expected.top,expected.height,
                     controller.count(0x33),controller.count(0x37),controller.region.top,controller.region.height,
                     panel.configured_region_.top,panel.configured_region_.height,controller.origin,visible?1U:0U);
        require(false,"changed-view retry must redefine the actual region and publish its matching origin");
    }
    std::printf("Panel changed-view retry: initial=%u/%u failed=%u/%u target=%u/%u actual_definition origin fixed_pixels PASS\n",
                initial.top,initial.height,failed.top,failed.height,expected.top,expected.height);
}
void shell_theme_session(bool chain) {
    controller=Controller{};
    Panel panel;
    Screen frame;
    if(chain) { panel.dma_tx_=0;panel.dma_rx_=1;panel.dma_control_=2; }
    frame.pixels[0]=0x80;
    require(panel.flush(frame) && controller.pending,"initial shell frame queued");
    controller.run();
    require(controller.visible(frame),"initial shell palette arrives at the LCD");
    frame.theme.reset(lcd::Ink::OCHRE);
    require(panel.flush(frame) && controller.pending,"theme-only change queues a redraw");
    controller.run();
    require(controller.visible(frame) && controller.visible_row(0)[0]==lcd::color(lcd::Ink::OCHRE),
            "theme-only redraw updates the actual RGB565 pixel");
    require(panel.flush(frame) && !controller.pending,"unchanged bitmap and theme skip DMA");
    std::printf("Panel shell palette chain=%u: theme-only redraw and RGB565 output PASS\n",chain);
}
void color_session(bool chain) {
    controller=Controller{};Panel panel;Screen mono;
    mono.region={40,240};for(auto& value:mono.pixels) value=byte();
    panel.flush(mono);controller.run();mono=shifted(mono,16);panel.flush(mono);controller.run();
    if(chain) { panel.dma_tx_=0;panel.dma_rx_=1;panel.dma_control_=2; }
    std::array<u8,6144> bits{};std::array<u8,768> tiles{};tiles.fill(0x12);
    mk61_service_color_frame f{};f.pixels=bits.data();f.tiles=tiles.data();f.pixel_bytes=bits.size();f.tile_bytes=tiles.size();
    f.width=256;f.height=192;f.x=32;f.y=64;f.format=MK61_COLOR_TILE1;f.background=0x1234;
    f.palette[1]=0x001F;f.palette[2]=0xF800;
    require(panel.color(MK61_COLOR_PRESENT,&f)==1,"color accepted");
    bits.fill(255);require(panel.color(MK61_COLOR_PRESENT,&f)==2,"in-flight color rejects without copying");
    require(!panel.flush(mono),"ordinary UI cannot overwrite color session");controller.run();
    require(controller.region==mono.region && controller.origin==mono.region.top+16,
            "color preserves the active scroll mapping");
    for(unsigned y=0;y<lcd::HEIGHT;++y) {
        const u16* row=controller.visible_row(y);
        for(unsigned x=0;x<lcd::WIDTH;++x)
            require(row[x]==(x>=32 && x<288 && y>=64 && y<256?0x001F:0x1234),
                    "immutable copied palette pixels and border");
    }
    require(panel.color(MK61_COLOR_PRESENT,&f)==1,"changed color accepted");controller.run();
    require(controller.visible_row(64)[32]==0xF800,"changed tile pixels");
    const auto frames=panel.frames();require(panel.color(MK61_COLOR_PRESENT,&f)==1 && !controller.pending && panel.frames()==frames,"identical color skips LCD");
    f.background=0x5678;require(panel.color(MK61_COLOR_PRESENT,&f)==1,"border-only change");controller.run();
    require(controller.visible_row(0)[0]==0x5678 && controller.visible_row(64)[32]==0xF800,"border preserves image");
    bits[0]=0;controller.fail_completion=true;panel.color(MK61_COLOR_PRESENT,&f);controller.run();
    require(panel.errors()==1,"color completion failure recorded");
    require(panel.color(MK61_COLOR_PRESENT,&f)==1,"color full retry");
    controller.run();
    std::array<u8,1536> pairs{};pairs.fill(61);pairs[1]=52;
    std::array<u16,64> clut{};clut[61]=0xAFAF;clut[52]=0xBCBC;
    require(panel.color_palette(clut.data())==1,"64-color palette accepted");
    f.format=MK61_COLOR_TILE8;f.tiles=pairs.data();f.tile_bytes=pairs.size();bits[0]=0x80;
    require(panel.color(MK61_COLOR_PRESENT,&f)==1,"64-color tile frame accepted");
    clut[61]=0x5555;require(panel.color_palette(clut.data())==2,"busy palette rejects without mutation");
    controller.run();
    require(controller.visible_row(64)[32]==0xBCBC && controller.visible_row(64)[33]==0xAFAF,
            "copied 64-color palette used");
    require(panel.color_palette(clut.data())==1,"palette update accepted");
    require(panel.color(MK61_COLOR_PRESENT,&f)==1,"palette-only redraw accepted");
    controller.run();
    require(controller.visible_row(64)[33]==0x5555 && controller.visible_row(0)[0]==0x5678,
            "palette redraw preserves border");
    bits[0]^=1;require(panel.color(MK61_COLOR_PRESENT,&f)==1,"queue last color transfer");
    require(panel.color(MK61_COLOR_END)==1 && !controller.pending && !panel.color_active(),"end drains transfer before APP buffer release");
    std::array<u8,320> indexed{};indexed.fill(0x13);
    mk61_service_color_frame band{};band.pixels=indexed.data();band.pixel_bytes=indexed.size();
    band.y=80;band.width=320;band.height=2;
    band.format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
    band.palette[1]=0x1234;band.palette[3]=0x5678;
    require(panel.color(MK61_COLOR_PRESENT,&band)==1 && controller.pending,"single-page INDEX4 band accepted");
    controller.run();
    for(unsigned x=0;x<band.width;++x)
        require(controller.visible_row(band.y)[x]==band.palette[x&1?3:1],"single-page INDEX4 RGB565 order");
    band.palette[3]=0x9ABC;
    require(panel.color(MK61_COLOR_PRESENT,&band)==1 && controller.pending,"INDEX4 palette-only redraw");
    controller.run();
    require(controller.visible_row(band.y+1)[319]==0x9ABC,"single-page INDEX4 uses the new palette");
    std::array<u8,480> narrow{};
    for(unsigned i=0;i<narrow.size();++i) narrow[i]=u8(i*37);
    band.x=260;band.y=96;band.width=60;band.height=16;
    band.pixels=narrow.data();band.pixel_bytes=narrow.size();
    for(unsigned i=0;i<16;++i) band.palette[i]=u16(i*71);
    require(panel.color(MK61_COLOR_PRESENT,&band)==1 && controller.pending,"narrow INDEX4 window accepted");
    controller.run();
    require(panel.strips()==(chain?1:16),"960 pixels fit in one DMA transfer");
    for(unsigned y=0;y<band.height;++y) for(unsigned x=0;x<band.width;++x)
        require(controller.visible_row(band.y+y)[band.x+x]==lcd::color_pixel(band,x,y),
                "contiguous DMA rows retain their pixels and stride");
    require(panel.color(MK61_COLOR_END)==1,"single-page INDEX4 ended");
    mono.region={};require(panel.flush(mono),"mono restoration accepted");controller.run();
    require(controller.visible(mono),"complete mono snapshot restored after color");
    std::printf("Panel color session chain=%u: copy/busy, scrolling, palette/border, dirty retry, drain and mono restoration PASS\n",chain);
}
void color_chat_scroll_session(bool chain) {
    controller=Controller{};Panel panel;
    if(chain) { panel.dma_tx_=0;panel.dma_rx_=1;panel.dma_control_=2; }
    constexpr unsigned top=22,height=250,bottom=top+height,step=18;
    std::fill(controller.colors.begin()+lcd::HEIGHT*lcd::WIDTH,controller.colors.end(),0xdead);
    std::array<u8,8*lcd::WIDTH/2> packed;
    mk61_service_color_frame frame{};
    frame.pixels=packed.data();
    frame.width=lcd::WIDTH;
    frame.format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
    for(unsigned i=0;i<16;++i) frame.palette[i]=u16(i*0x1111U);
    const auto draw=[&](unsigned first,unsigned last,int shift) {
        for(unsigned y=first;y<last;y+=8) {
            const unsigned rows=std::min(8U,last-y);
            for(unsigned row=0;row<rows;++row) {
                const unsigned ink=(int(y+row)+shift)&15U;
                std::memset(packed.data()+row*lcd::WIDTH/2,ink*0x11U,lcd::WIDTH/2);
            }
            frame.y=y;frame.height=rows;frame.pixel_bytes=rows*lcd::WIDTH/2;
            require(panel.color(MK61_COLOR_PRESENT,&frame)==1,"chat stripe accepted");
            controller.run();
        }
    };
    const auto commit=[&](unsigned offset,int shift) {
        require(panel.color(MK61_COLOR_SCROLL_END)==1,"chat scroll commits after the exposed stripes");
        controller.run();
        require(controller.region==lcd::Region{top,height} && controller.origin==top+offset,
                "chat scan origin wraps inside its viewport");
        for(unsigned y=0;y<lcd::HEIGHT;++y) {
            const unsigned ink=(int(y)+(y>=top && y<bottom?shift:0))&15U;
            const u16* row=controller.visible_row(y);
            require(std::all_of(row,row+lcd::WIDTH,[&](u16 pixel) { return pixel==frame.palette[ink]; }),
                    "all visible rows, including header and editor, match after chat scroll");
        }
    };
    mk61_service_color_scroll scroll{top,height,0,0};
    require(panel.color(MK61_COLOR_SCROLL_BEGIN,&scroll)==3,"begin the initial chat viewport");
    draw(0,lcd::HEIGHT,0);
    commit(0,0);
    scroll.offset=height-step;
    require(panel.color(MK61_COLOR_SCROLL_BEGIN,&scroll)==1,"up key reuses the displayed chat");
    draw(top,top+step,-int(step));
    commit(height-step,-int(step));
    scroll.previous=scroll.offset;scroll.offset=0;
    require(panel.color(MK61_COLOR_SCROLL_BEGIN,&scroll)==1,"down key reuses the displayed chat");
    draw(bottom-step,bottom,0);
    commit(0,0);
    std::printf("Panel chat scroll chain=%u: Up/Down, exact wrapped pixels and fixed areas PASS\n",chain);
}
void color_queue_session(bool chain) {
    controller=Controller{};Panel panel;Panel::ColorHistory history;
    controller.crc_during_transfer=chain;
    if(chain) {panel.dma_tx_=0;panel.dma_rx_=1;panel.dma_control_=2;}
    mk61_service_color_scroll scroll{0,320,0,0};
    std::array<u8,320*32/2> pixels{};
    mk61_service_color_frame frame{};
    frame.width=320;frame.height=32;frame.format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
    frame.pixels=pixels.data();frame.pixel_bytes=pixels.size();
    const auto submit=[&](u16 y,u8 packed,u16 left,u16 right) {
        frame.y=y;pixels.fill(packed);
        frame.palette[packed>>4]=left;frame.palette[packed&15]=right;
        return panel.color(MK61_COLOR_PRESENT,&frame);
    };
    const auto verify=[&](unsigned y,u16 left,u16 right) {
        for(unsigned row=y;row<y+32;++row) for(unsigned x=0;x<320;++x)
            require(controller.visible_row(row)[x]==(x&1?right:left),"queued strip owns its pixels and palette");
    };
    const auto crc=[&](u8 packed) {
        u32 result=0;for(unsigned i=0;i<pixels.size();++i) result=result*33U+packed;return result;
    };

    require(panel.color(MK61_COLOR_SCROLL_BEGIN,&scroll)==3,"start fixed-origin strip transaction");
    require(submit(8,0x12,0x1234,0x5678)==1,"start first strip");
    controller.on_finish=[&] {
        require(panel.color(MK61_COLOR_PRESENT,&frame)==2,"same view still uses ordinary dirty planning");
        require(submit(40,0x34,0x2345,0x6789)==1,"submit next strip during current DMA");
        require(submit(72,0x56,0x3456,0x789a)==2,"third strip rejected while both slots are owned");
    };
    controller.run();
    require(controller.pending && panel.frames()==1,"first completion retains the queued job");
    require(!panel.color_history(history) && panel.color(MK61_COLOR_SCROLL_END)==2,"history and commit wait for the queued job");
    require(submit(72,0x56,0x3456,0x789a)==1,"reuse the released slot with the second still pending");
    frame.palette[5]=0;pixels.fill(0);
    require(panel.color(MK61_COLOR_END)==1 && !controller.pending,"END drains both strips before releasing the display");
    verify(8,0x1234,0x5678);verify(40,0x2345,0x6789);verify(72,0x3456,0x789a);
    require(controller.mode3_windows==(chain?3U:0U) && controller.spi_mode==0,
            "each chained fixed-origin strip uses mode 3 for its pixels and restores mode 0");
    require(panel.color_history(history) && history.frames==3 && history.crc[0]==crc(0x12) &&
            history.crc[1]==crc(0x34) && history.crc[2]==crc(0x56) && panel.queued_strips()==2,
            "FIFO completion and checksum include each slot's own data");
    require(controller.crc_calls==3,"each successfully delivered strip is checksummed once");

    require(panel.color(MK61_COLOR_SCROLL_BEGIN,&scroll)==3,"start another transaction for failure recovery");
    require(submit(104,0x12,0xaaaa,0xbbbb)==1 && submit(136,0x34,0xcccc,0xdddd)==1,"fill both slots before fault");
    controller.fail_completion=true;controller.run();
    const auto windows=controller.count(0x2b);
    require(panel.color(MK61_COLOR_SCROLL_END)==2,"failed first DMA still leaves a job to retire");
    controller.run();
    require(panel.errors()==1 && panel.frames()==3 && controller.count(0x2b)==windows,
            "waiting strip is dropped without pixel writes after a DMA error");
    require(panel.frame_crc()==crc(0x56),"failed transfer cannot publish its prepared CRC");
    controller.crc_during_transfer=false;
    require(controller.spi_mode==0 && controller.cs_high,"failed DMA also restores command mode and releases CS");
    require(panel.color(MK61_COLOR_SCROLL_END)==0,"failed transaction requires a repaint");
    require(panel.color(MK61_COLOR_PRESENT,&frame)==1 && controller.pending,"same view as the dropped strip repaints");
    controller.run();verify(136,0xcccc,0xdddd);
    require(panel.frame_crc()==crc(0x34),"a retry without overlap calculates its own CRC");
    require(submit(104,0x12,0xaaaa,0xbbbb)==1,"repaint the failed strip");
    controller.run();verify(104,0xaaaa,0xbbbb);
    require(panel.color(MK61_COLOR_SCROLL_END)==1,"repainted transaction commits");
    controller.run();
    std::printf("Panel fixed INDEX4 queue chain=%u: two owned slots, pixels, CRC, drain and failed-DMA retry PASS\n",chain);
}
#ifdef MK61_TEST_RASTER16
void queued_raster16_windows() {
    controller=Controller{};Panel panel;
    panel.dma_tx_=0;panel.dma_rx_=1;panel.dma_control_=2;
    controller.colors.fill(0xa55a);
    mk61_service_color_scroll scroll{0,320,0,0};
    require(panel.color(MK61_COLOR_SCROLL_BEGIN,&scroll)==3,"begin centered Raster 16C transaction");
    std::array<u8,256*16/2> pixels{};
    mk61_service_color_frame frame{};
    frame.x=32;frame.width=256;frame.height=16;
    frame.pixels=pixels.data();frame.pixel_bytes=pixels.size();
    frame.format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
    for(unsigned i=0;i<16;++i) frame.palette[i]=(u16)(0x100+i);
    const auto index=[](unsigned y,unsigned x) { return (y*3+x/7+y/16)%16; };
    const auto submit=[&](unsigned strip) {
        frame.y=64+16*strip;
        for(unsigned row=0;row<16;++row) for(unsigned x=0;x<256;x+=2)
            pixels[row*128+x/2]=(u8)((index(frame.y+row,x)<<4)|index(frame.y+row,x+1));
        require(panel.color(MK61_COLOR_PRESENT,&frame)==1,"queue Raster 16C strip");
    };
    constexpr bool contiguous=MK61_PICOCALC_LCD_CONTIGUOUS_WIDE;
    submit(0);
    require(!panel.set_raster16(false),"no driver change during a frame");
    for(unsigned strip=0;strip<12;++strip) {
        if(strip<11) submit(strip+1);
        controller.run();
        const bool closed=strip==11 || (!contiguous && strip%2==1);
        require(controller.cs_high==closed && controller.spi_mode==(closed?0U:3U),
                "Raster 16C releases SPI at the end of the window");
    }
    for(u8 command:{0x2a,0x2b,0x2c})
        require(controller.count(command)==(contiguous?1U:6U),"centered GRAM address/write commands");
    const auto timing=panel.color_chain_timing();
    require(timing.windows16==12 && timing.stalls16==0 && timing.bytes==256*192*2,
            "Raster 16C accounts for each completed strip");
    for(unsigned y=0;y<Controller::GRAM_ROWS;++y) for(unsigned x=0;x<320;++x)
        require(controller.colors[y*320+x]==(y>=64 && y<256 && x>=32 && x<288?
            frame.palette[index(y,x-32)]:0xa55a),"centered Raster 16C keeps all four margins intact");
    require(panel.color(MK61_COLOR_SCROLL_END)==1,"commit centered screen");controller.run();
    const unsigned releases=raster_pio.releases;
    panel.color(MK61_COLOR_END);
    require(raster_pio.releases==releases+1,"COLOR_END releases the Raster PIO session");
    require(panel.set_raster16(false),"driver change allowed when idle");
}
#endif
void queued_wide_windows() {
    controller=Controller{};Panel panel;
    panel.dma_tx_=0;panel.dma_rx_=1;panel.dma_control_=2;
    controller.colors.fill(0xa55a);
    mk61_service_color_scroll scroll{0,320,0,0};
    require(panel.color(MK61_COLOR_SCROLL_BEGIN,&scroll)==3,"begin dense Wide transaction");
    std::array<u8,320*32/2> pixels{};
    mk61_service_color_frame frame{};
    frame.width=320;frame.pixels=pixels.data();frame.format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
    for(unsigned i=0;i<16;++i) frame.palette[i]=(u16)(0x100+i);
    const auto index=[](unsigned y,unsigned x) { return (y*3+x/9)%16; };
    const auto submit=[&](unsigned y,unsigned rows,unsigned width=320) {
        frame.y=y;frame.width=width;frame.height=rows;frame.pixel_bytes=rows*(width/2);
        for(unsigned row=0;row<rows;++row) for(unsigned x=0;x<width;x+=2)
            pixels[(row*width+x)/2]=(u8)((index(y+row,x)<<4)|index(y+row,x+1));
        require(panel.color(MK61_COLOR_PRESENT,&frame)==1,"queue Wide strip");
    };
    constexpr bool contiguous=MK61_PICOCALC_LCD_CONTIGUOUS_WIDE;
    constexpr unsigned windows=contiguous?1:5;
    submit(8,32);
    for(unsigned strip=0;strip<10;++strip) {
        if(strip<9) submit(8+(strip+1)*32,strip==8?16:32);
        controller.run();
        const bool closed=strip==9 || (!contiguous && strip%2==1);
        require(controller.cs_high==closed && controller.spi_mode==(closed?0U:3U),
                "CS and SPI format follow the queued GRAM window");
    }
    for(u8 command:{0x2a,0x2b,0x2c})
        require(controller.count(command)==windows,"exact number of dense GRAM address/write commands");
    require(panel.frames()==10 && controller.crc_calls==10 && !controller.pending && controller.spi_mode==0,
            "each strip publishes once and the bus is released");
    Panel::ColorHistory history;
    require(panel.color_history(history) && history.frames==10,"dense strip history is published");
    for(unsigned strip=0;strip<10;++strip) {
        u32 expected=0;
        const unsigned top=8+strip*32,bottom=std::min(top+32,312U);
        for(unsigned y=top;y<bottom;++y) for(unsigned x=0;x<320;x+=2)
            expected=expected*33U+((index(y,x)<<4)|index(y,x+1));
        require(history.crc[strip]==expected,"published strip checksums stay in submission order");
    }
    for(unsigned y=0;y<Controller::GRAM_ROWS;++y) for(unsigned x=0;x<320;++x)
        require(controller.colors[y*320+x]==(y>=8 && y<312?frame.palette[index(y,x)]:0xa55a),
                "all Wide pixels and untouched GRAM rows match");

    submit(8,32);submit(72,32);controller.run();
    require(controller.cs_high,"a missing strip must close the window");
    controller.run();
    submit(8,32);submit(40,32);controller.run();
    require(!controller.cs_high,"adjacent retry opens a pair");
    controller.fail_completion=true;controller.run();
    require(panel.frames()==13 && panel.errors()==1 && controller.cs_high && controller.spi_mode==0,
            "failing second strip does not publish and restores command mode");
    require(panel.color(MK61_COLOR_SCROLL_END)==0,"report second-half failure to APP");
    submit(40,32);controller.run();
    require(panel.frames()==14 && controller.cs_high && controller.spi_mode==0,"retry sets its own window");
    require(panel.color(MK61_COLOR_SCROLL_END)==1,"repaired frame commits");controller.run();
    require(panel.color(MK61_COLOR_SCROLL_BEGIN,&scroll)==1,"reuse committed Wide mapping for boundary test");
    submit(8,32);submit(40,32);controller.run();
    ++frame.palette[0];
    submit(72,32);controller.run();
    require(controller.cs_high && controller.spi_mode==0,"a changed palette ends the active window");
    controller.run();
    require(controller.colors[72*320+72]==frame.palette[index(72,72)],"new strip uses its own palette");
    const auto before=controller.count(0x2c);
    submit(104,32);submit(136,32,160);controller.run();
    require(controller.cs_high && controller.spi_mode==0,"narrow successor starts a new window");
    controller.run();
    submit(168,32);controller.run();
    submit(200,32);controller.run();
    require(controller.count(0x2c)==before+4 && controller.cs_high,
            "narrow and late-arriving strips readdress GRAM");

    const auto frames=panel.frames(),checksums=controller.crc_calls;
    submit(8,32);submit(40,32);controller.run();
    submit(72,32);controller.run();
    submit(104,32);controller.fail_completion=true;controller.run();
    require(controller.cs_high && controller.spi_mode==0,"failure in a running sequence releases the bus");
    const auto failed_windows=controller.count(0x2c);
    controller.run();
    require(panel.frames()==frames+2 && controller.crc_calls==checksums+2 &&
            controller.count(0x2c)==failed_windows,"failed strip and queued successor do not publish");
    require(panel.color(MK61_COLOR_SCROLL_END)==0,"report mid-sequence failure to the APP");
    for(unsigned i=0;i<16;++i) frame.palette[i]+=0x200;
    submit(72,32);submit(104,32);controller.run();controller.run();
    require(controller.count(0x2c)==failed_windows+1 && panel.color(MK61_COLOR_SCROLL_END)==1,
            "retry readdresses once and commits both replacement strips");controller.run();
    for(unsigned y=72;y<136;++y) for(unsigned x=0;x<320;++x)
        require(controller.colors[y*320+x]==frame.palette[index(y,x)],"successful retry rewrites the right rows");
    std::printf("Wide: 10 strips / %u GRAM windows, CRC order, boundaries and DMA retry PASS\n",windows);
}
void queued_prefill_rows() {
    controller=Controller{};Panel panel;
    auto& current=panel.color_frames_[0];
    auto& next=panel.color_frames_[1];
    constexpr unsigned width=Screen::WIDTH,rows=lcd::STRIP_ROWS;
    std::array<u8,16*width/2> packed{};
    next.width=current.width=width;next.y=32;current.height=32;next.height=16;
    next.format=MK61_COLOR_INDEX4;next.pixels=packed.data();next.pixel_bytes=packed.size();
    for(unsigned i=0;i<16;++i) next.palette[i]=current.palette[i]=(u16)(i*0x103);
    for(unsigned y=0;y<next.height;++y)
        for(unsigned x=0;x<width/2;++x) packed[y*width/2+x]=(u8)((x+17*y)^0xad);
    panel.index4_pairs_.refresh(next.palette);
    controller.next_context=&panel;controller.next_transfer=Panel::transfer_color_slot<1>;
    std::array<std::array<u16,width*rows>,3> buffers{};
    for(unsigned first=0;first<3;++first) {
        for(unsigned block=0;block<2;++block) {
            const unsigned slot=(first+block)%3;
            require(panel.prefill_queued_color(current,buffers[slot].data(),slot,block),"adjacent queued block");
            require(panel.prefilled_buffer_==first && panel.prefilled_blocks_==block+1,"next strip keeps first slot and count");
            for(unsigned i=0;i<buffers[slot].size();++i) {
                const u8 pair=packed[(block*width*rows+i)/2];
                require(buffers[slot][i]==next.palette[i&1?pair&15:pair>>4],"prefill uses correct source rows and nibble");
            }
        }
    }
    ++next.palette[3];
    require(!panel.prefill_queued_color(current,buffers[0].data(),0,0),"palette change rejects reuse");
    --next.palette[3];++next.y;
    require(!panel.prefill_queued_color(current,buffers[0].data(),0,0),"nonadjacent strip rejects reuse");
    --next.y;controller.next_transfer=nullptr;
    require(!panel.prefill_queued_color(current,buffers[0].data(),0,0),"empty queue rejects reuse");
    std::puts("Wide prefill: two distinct three-row blocks, all ring rotations, row/palette/queue boundaries PASS");
}
void color_clock_session() {
    controller=Controller{};Panel panel;Screen mono;
    panel.spi_hz_=hardware_spi_hz=12000000;clock_changes=0;
    panel.applied_spi_request_=MK61_PICOCALC_LCD_SPI_HZ;
    const auto clock=[&](u32 hz) {
        // Native services allow an unaligned request; the driver must copy it.
        u8 bytes[8]{};std::memcpy(bytes+1,&hz,sizeof(hz));
        return panel.color(MK61_COLOR_SPI_HZ,bytes+1);
    };
    require(!panel.color(MK61_COLOR_SPI_HZ),"null clock request rejected");
    require(!clock(32000000) && !clock(1) && !clock(UINT32_MAX) && !clock_changes,"unsupported rates leave SPI untouched");
    require(panel.flush(mono) && controller.pending,"ordinary frame queued before clock switch");
    require(clock(24000000)==24000000 && !controller.pending && panel.frames()==1 && hardware_spi_hz==24000000,"12 -> 24 MHz drains actual old frame");
    mono.pixels[0]^=1;require(panel.flush(mono) && controller.pending,"next frame queued");
    require(clock(24000000)==24000000 && controller.pending && clock_changes==1,"repeated request does not stall queued frame");
    require(!clock(32000000) && controller.pending && clock_changes==1,"invalid request cannot drain or retune an active frame");
    require(panel.color(MK61_COLOR_END)==1 && !controller.pending && panel.spi_hz()==12000000 && !panel.color_spi_request_,"END restores default even before first color frame");
    require(clock(12000000)==12000000 && clock(0)==12000000 && !panel.color_spi_request_,"explicit normal/default rates accepted");
    require(clock(24000000)==24000000,"second accelerated session");
    std::array<u8,32> bits{};std::array<u8,4> tiles{};
    mk61_service_color_frame f{};f.pixels=bits.data();f.tiles=tiles.data();f.pixel_bytes=bits.size();f.tile_bytes=tiles.size();
    f.width=f.height=16;f.format=MK61_COLOR_TILE1;
    require(panel.color(MK61_COLOR_PRESENT,&f)==1 && controller.pending,"color frame queued at 24 MHz");
    require(panel.color(MK61_COLOR_END)==1 && !controller.pending && !panel.color_active() && hardware_spi_hz==12000000,"END drains color and restores default");
    const auto changes=clock_changes;
    require(panel.color(MK61_COLOR_END)==1 && clock_changes==changes,"repeated END is harmless");
    std::puts("Panel actual color clock: in-flight drain, repeated/invalid/unaligned request, 12/24/default and early/normal END restore PASS");
}
void external_clock_session() {
    controller=Controller{};Panel panel;Screen mono;
    panel.spi_hz_=hardware_spi_hz=12000000;
    panel.applied_spi_request_=MK61_PICOCALC_LCD_SPI_HZ;clock_changes=0;
    BatteryStatus battery;battery.available=true;battery.percent=100;
    for(const u8 state:{0U,0xA0U,0xB1U}) {
        battery.power_status=state;panel.power_supply(battery,false);
        panel.flush(mono);if(controller.pending) controller.run();
        require(!panel.external_power() && hardware_spi_hz==12000000,"unknown/battery/100 percent never infers external power");
    }
    for(const u8 state:{0xB7U,0xBBU,0xB3U}) {
        battery.power_status=state;panel.power_supply(battery,false);
        if(hardware_spi_hz!=24000000) require(panel.needs_refresh(),"clock-only change wakes an otherwise unchanged resident frame");
        panel.flush(mono);
        require(panel.external_power() && hardware_spi_hz==24000000,"charging/DONE/external all accelerate native UI");
    }
    mono.pixels[0]^=1;panel.flush(mono);require(controller.pending,"accelerated frame in flight");
    battery.clear_power();panel.power_supply(battery,false);
    require(panel.needs_refresh(),"power loss requests service without pixel changes");
    const auto changes=clock_changes;
    require(!panel.flush(mono) && controller.pending && clock_changes==changes,"power loss never retunes or drains in-flight DMA");
    controller.run();panel.flush(mono);
    require(hardware_spi_hz==12000000 && !controller.pending,"power loss restores normal clock even when pixels identical");
    panel.power_supply(battery,true);panel.flush(mono);
    require(hardware_spi_hz==24000000,"Pico VBUS supplies external power without PMU telemetry");
    mono.pixels[1]^=1;controller.fail_completion=true;panel.flush(mono);controller.run();
    require(panel.flush(mono) && controller.pending && hardware_spi_hz==12000000 && panel.clock_fallbacks()==1,
            "failed automatic fast transfer retries complete frame at normal clock");
    controller.run();panel.power_supply(battery,true);panel.flush(mono);
    require(hardware_spi_hz==12000000,"failed fast clock stays disabled throughout same power session");
    panel.power_supply(battery,false);panel.flush(mono);panel.power_supply(battery,true);panel.flush(mono);
    require(hardware_spi_hz==24000000,"new external-power session may retry fast clock");
    const u32 slow=12000000,fast=24000000;
    require(panel.color(MK61_COLOR_SPI_HZ,&slow)==12000000,"explicit APP slow request has priority");
    require(panel.color(MK61_COLOR_END)==1 && hardware_spi_hz==24000000,"APP END restores powered UI clock");
    panel.power_supply(battery,false);
    require(panel.color(MK61_COLOR_SPI_HZ,&fast)==24000000,"existing explicit APP fast ABI remains available");
    require(panel.color(MK61_COLOR_END)==1 && hardware_spi_hz==12000000,"APP END restores current battery UI clock");
    panel.power_supply(battery,true);
    require(panel.color(MK61_COLOR_END)==1 && hardware_spi_hz==24000000,"END also refreshes automatic policy without an explicit APP override");
    std::array<u8,32> bits{};std::array<u8,4> tiles{};
    mk61_service_color_frame frame{};frame.pixels=bits.data();frame.tiles=tiles.data();
    frame.pixel_bytes=bits.size();frame.tile_bytes=tiles.size();frame.width=frame.height=16;frame.format=MK61_COLOR_TILE1;
    require(panel.color(MK61_COLOR_PRESENT,&frame)==1,"automatic fast paletted frame queued");
    panel.power_supply(battery,false);
    require(panel.color(MK61_COLOR_PRESENT,&frame)==2 && hardware_spi_hz==24000000,"paletted DMA not disturbed by power loss");
    controller.run();
    require(panel.color(MK61_COLOR_PRESENT,&frame)==1 && hardware_spi_hz==12000000,"automatic paletted clock follows power even for identical pixels");
    panel.color(MK61_COLOR_END);
    puts("Panel powered UI: PMU/VBUS/unknown, hot unplug during DMA, same pixels, sticky error fallback and APP clock priority PASS");
}
void input_response_session() {
    controller=Controller{};Panel panel;Screen mono;
    panel.flush(mono);controller.run();require(!panel.responses(),"untagged frames do not count as key response");
    const auto first=time_us_64();panel.note_input(first);clock_now+=5000;
    mono.pixels[0]^=1;panel.flush(mono);clock_now+=8000;
    const auto second=time_us_64();panel.note_input(second);controller.run();
    require(panel.responses()==1 && panel.response_us()>=13000 && panel.response_us()<13100,
            "response spans input, preparation and actual LCD completion");
    mono.pixels[1]^=1;panel.flush(mono);clock_now+=3000;controller.run();
    require(panel.responses()==2 && panel.response_us()>=3000 && panel.response_us()<3100 && panel.response_max_us()>=13000,
            "input during DMA belongs to next snapshot");
    panel.note_input(time_us_64());clock_now+=1000;mono.pixels[2]^=1;
    controller.fail_completion=true;panel.flush(mono);controller.run();require(panel.responses()==2,"failed frame is not a visible response");
    clock_now+=2000;panel.flush(mono);controller.run();
    require(panel.responses()==3 && panel.response_us()>=3000,"retry preserves original input timestamp");
    puts("Panel response timing: actual completion, in-flight next input and failed-transfer retry PASS");
}
void color_inversion_session() {
    controller=Controller{};Panel panel;Screen mono;
    const u32 on=1,off=0,invalid=2;
    require(panel.color(MK61_COLOR_INVERT,&on)==0,"inversion requires an active color image");
    std::array<u8,128> pixels{};
    mk61_service_color_frame f{};f.pixels=pixels.data();f.pixel_bytes=pixels.size();
    f.width=f.height=16;f.format=MK61_COLOR_INDEX4;f.palette[0]=0xffff;
    require(panel.color(MK61_COLOR_PRESENT,&f)==1 && controller.pending,"color frame queued");
    require(panel.color(MK61_COLOR_INVERT,&on)==2 && !controller.count(0x20),"inversion waits for DMA");
    controller.run();
    require(panel.color(MK61_COLOR_INVERT,&invalid)==0,"invalid inversion rejected");
    require(panel.color(MK61_COLOR_INVERT,&on)==1 && controller.inverted && controller.count(0x20)==1,
            "inversion changes the whole panel with one command");
    require(panel.color(MK61_COLOR_INVERT,&on)==1 && controller.count(0x20)==1,"repeated mode is a no-op");
    require(panel.color(MK61_COLOR_PRESENT,&f)==0 && !controller.pending,"drawing while inverted is rejected");
    require(panel.color(MK61_COLOR_INVERT,&off)==1 && !controller.inverted && controller.count(0x21)==1,
            "normal mode restores without changing GRAM");
    require(panel.color(MK61_COLOR_INVERT,&on)==1 && controller.inverted,"inversion can resume");
    require(panel.color(MK61_COLOR_END)==1 && !controller.inverted && controller.count(0x21)==2,
            "ending an APP restores the native mode");
    require(panel.flush(mono) && controller.pending,"ordinary interface redraws after the APP");controller.run();
    require(controller.visible(mono),"ordinary interface remains correct after inversion");
    puts("Panel inversion: idle boundary, idempotence, drawing guard and APP cleanup PASS");
}
void color_pages_session() {
    controller=Controller{};Panel panel;Screen mono;
    // Reproduce the optical symptom with the unscrolled scanout at startup.
    controller.ignore_scroll_while_blank=true;
    mk61_service_color_pages bad{250,100},config{60,200};
    const u32 page0=0,page1=1,invalid=2,on=1,off=0;
    u32 first_page=page0;
    require(panel.color(MK61_COLOR_PAGES_BEGIN,&config)==0,"legacy page request falls back");
    require(panel.color(MK61_COLOR_PAGES_BEGIN_V2,&bad)==0,"reject pages beyond the visible screen");
    require(panel.color(MK61_COLOR_PAGES_BEGIN_V2,&config)==1 && !controller.display_on,
            "hide the first frame until the compensated colors and scan window are ready");
    require(panel.color(MK61_COLOR_PAGE_SHOW,&page0)==0,"unwritten page cannot be shown");
    require(panel.color(MK61_COLOR_PAGE_SELECT,&invalid)==0,"invalid page rejected");
    mk61_service_color_scroll scroll{60,200,0,1};
    require(panel.color(MK61_COLOR_SCROLL_BEGIN,&scroll)==0,"scroll transaction cannot overlap page mode");
    std::array<u8,12800> bytes;
    mk61_service_color_frame f{};f.pixels=bytes.data();f.width=320;f.x=0;
    f.format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
    f.y=60;f.height=80;f.pixel_bytes=12800;
    require(panel.color(MK61_COLOR_PAGE_SELECT,&page0)==1,"select page while display is blanking");
    require(panel.color(MK61_COLOR_PRESENT,&f)==2 && !controller.pending && !controller.inverted && !controller.partial,
            "wait for blanking before writing compensated GRAM or changing polarity");
    clock_now+=50000;
    auto draw=[&](u32 page,u16 color) {
        require(panel.color(MK61_COLOR_PAGE_SELECT,&page)==1,"page selected");
        f.palette[1]=color;
        f.palette[2]=color^0xffff;
        for(unsigned y=0;y<config.height;y+=80) {
            f.y=(u16)(config.top+y);f.height=(u16)(config.height-y<80?config.height-y:80);f.pixel_bytes=160*f.height;
            for(unsigned row=0;row<f.height;++row)
                std::memset(bytes.data()+160*row,y+row<config.height/2U?0x11:0x22,160);
            require(panel.color(MK61_COLOR_PRESENT,&f)==1 && controller.pending,"page strip queued");
            require(panel.color(MK61_COLOR_PAGE_SELECT,&page)==2,"cannot switch page during DMA");
            controller.run();
        }
    };
    auto visible=[&](unsigned page,u16 color) {
        require(controller.region==lcd::Region{0,480} && controller.partial && controller.inverted && controller.display_on,
                "page scan, partial mode and compensated polarity are active");
        for(unsigned y=0;y<320;++y) {
            // The optical capture shows PTLAR gating physical rows, before
            // VSCSAD selects their GRAM addresses. Outside is panel-driven.
            const bool active=y>=controller.partial_first && y<=controller.partial_last;
            require(active==(y>=config.top && y<(unsigned)config.top+config.height),
                    "partial window must stay at the same screen rows");
            if(!active) continue;
            const unsigned address=(controller.origin+y)%480;
            require(address==(y+(page==first_page?0:config.height))%480,
                    "every visible row must come from the selected GRAM page");
            const u16 expected=y-config.top<config.height/2U?color:color^0xffff;
            for(unsigned x=0;x<320;++x)
                require((controller.colors[address*320+x]^0xffffu)==expected,"GRAM complement restores exact row color");
        }
    };
    draw(page0,0x1234);
    require(!controller.display_on && controller.origin==0 &&
            controller.colors[60*320+123]==(0x1234^0xffffu),
            "first page is written at its screen coordinates in compensated polarity");
    require(controller.inverted && controller.partial && controller.count(0x30)==1,
            "configure the centered scan window before making any of the first page visible");
    require(panel.color(MK61_COLOR_PAGE_SHOW,&page0)==2 && !controller.display_on,
            "first SHOW waits while the new scan configuration takes effect");
    clock_now+=50000;
    require(panel.color(MK61_COLOR_PAGE_SHOW,&page0)==1,"first page published");visible(0,0x1234);
    require(panel.color(MK61_COLOR_PRESENT,&f)==1 && !controller.pending,"matching palettes keep the dirty check effective");
    draw(page1,0xabcd);visible(0,0x1234);
    const auto switches=controller.commands.size();
    require(panel.color(MK61_COLOR_PAGE_SHOW,&page1)==1,"second page published");visible(1,0xabcd);
    require(panel.color(MK61_COLOR_PAGE_SHOW,&page0)==1,"first page can be shown again");visible(0,0x1234);
    require(!controller.pending && controller.commands.size()==switches+2 && controller.commands[switches].op==0x37 &&
            controller.commands[switches+1].op==0x37,"a page switch only writes the scroll address");
    require(controller.count(0x30)==1 && controller.count(0x28)==1 && controller.count(0x29)==1,
            "later page switches change only the GRAM origin without another blanking interval");
    require(panel.color(MK61_COLOR_INVERT,&on)==0,"page mode owns the hardware polarity");
    require(panel.color(MK61_COLOR_INVERT,&off)==1 && controller.count(0x20)==1 && controller.inverted,
            "idempotent normal-color barrier leaves compensation intact");
    require(panel.color(MK61_COLOR_PAGES_END)==1 && !controller.inverted && !controller.partial && controller.origin==0,
            "page end restores inversion, partial mode and normal origin");
    require(panel.flush(mono) && controller.pending,"shell can redraw after page end");controller.run();
    require(controller.visible(mono),"shell pixels restored after page mode");

    require(panel.color(MK61_COLOR_PAGES_BEGIN_V2,&config)==1,"restart page transaction");
    require(panel.color(MK61_COLOR_PAGE_SELECT,&page0)==1,"select failure test page");
    f.y=60;f.height=80;f.pixel_bytes=12800;controller.fail_completion=true;
    clock_now+=50000;
    require(panel.color(MK61_COLOR_PRESENT,&f)==1,"failure test strip queued");controller.run();
    require(panel.color(MK61_COLOR_PAGE_SHOW,&page0)==0,"failed DMA cannot publish a page");
    require(panel.color(MK61_COLOR_END)==1 && controller.display_on,"APP exit cancels and unblanks a failed first page");
    require(panel.flush(mono) && controller.pending,"failure is recovered by shell redraw");controller.run();
    require(controller.visible(mono),"failure recovery restores shell pixels");

    require(panel.color(MK61_COLOR_PAGES_BEGIN_V2,&config)==1 && !controller.display_on,
            "blank a fresh session before touching the active raster");
    require(panel.color(MK61_COLOR_END)==1 && controller.display_on && !controller.inverted && !controller.partial,
            "early exit restores the display even before the first transfer");

    for(u32 white : {page0,page1}) {
        const u32 black=white^1u;
        require(panel.color(MK61_COLOR_PAGES_BEGIN_V2,&config)==1,"start spare test");
        clock_now+=50000;
        first_page=page0;
        draw(page0,0x1357);draw(page1,0x2468);
        clock_now+=50000;
        require(panel.color(MK61_COLOR_PAGE_SHOW,&page0)==1,"finish original blanking");
        require(panel.color(MK61_COLOR_PAGE_SHOW,&white)==1,"publish white test page");
        const unsigned expected=white==page0?3:4;
        const unsigned head=white==page0?0:120,tail=white==page0?80:0;
        const auto paint=[&](unsigned y,unsigned h,u16 c) {
            f.width=320;f.y=60+y;f.height=h;f.pixel_bytes=160*h;
            std::memset(bytes.data(),0x11,f.pixel_bytes);f.palette[1]=c;
            return panel.color(MK61_COLOR_PRESENT,&f);
        };
        require(panel.color(MK61_COLOR_PAGE_SPARE,&white)==expected,"report spare side");
        require(paint(tail,1,0xff00)==0,"spare cannot touch either page");
        require(paint(head+1,1,0xff00)==0,"reject non-contiguous preload");
        for(unsigned row=0; row<80; row+=20) {
            require(panel.color(MK61_COLOR_PAGE_SPARE,&white)==expected,"reselect spare");
            require(paint(head+row,20,0xa000+row)==1 && controller.pending,"queue spare rows");
            require(panel.color(MK61_COLOR_PAGE_REBASE,&white)==2,"DMA fences rebase");
            controller.run();
            for(auto page:{page0,page1}) {
                require(panel.color(MK61_COLOR_PAGE_SELECT,&page)==1,"select standard page");
                require(panel.color(MK61_COLOR_PAGE_SHOW,&page)==1,"both flashes valid while staging");
                visible(page,page?0x2468:0x1357);
            }
            if(row==0) require(panel.color(MK61_COLOR_PAGE_REBASE,&white)==0,"short preload cannot commit");
        }
        require(panel.color(MK61_COLOR_PAGE_SHOW,&white)==1,"publish last old white");
        require(panel.color(MK61_COLOR_PAGE_REBASE,&white)==0,"reject visible rebase");
        require(panel.color(MK61_COLOR_PAGE_SHOW,&black)==1,"publish last black");
        require(panel.color(MK61_COLOR_PAGE_REBASE,&white)==1,"accept composite layout");
        require(panel.color(MK61_COLOR_PAGE_SHOW,&white)==0,"stale white page invalidated");
        require(paint(head,1,0xf00f)==0,"cannot replace staged or visible rows");
        for(unsigned row=0; row<120; row+=20) {
            require(paint(tail+row,20,0xb000+row)==1,"queue late rows");
            require(panel.color(MK61_COLOR_PAGE_SHOW,&white)==2,"wait for last DMA");
            controller.run();
            visible(black,black?0x2468:0x1357);
            if(row<100) {
                require(panel.color(MK61_COLOR_PAGE_SHOW,&white)==0,"partial page fenced");
                require(panel.color(MK61_COLOR_PAGE_SPARE,&black)==0,"incomplete move owns spare rows");
            }
        }
        require(panel.color(MK61_COLOR_PAGE_SHOW,&white)==1,"publish full composite");
        require(controller.origin==(white==page0?400u:280u),"hardware origin command");
        for(unsigned row=0;row<200;++row) {
            const unsigned relative=row>=head && row<head+80?row-head:row-tail;
            const u16 color=(row>=head && row<head+80?0xa000:0xb000)+relative-relative%20;
            const unsigned address=(60+row+controller.origin)%480;
            for(unsigned x=0;x<320;++x)
                require((controller.colors[address*320+x]^0xffffu)==color,"exact combined RGB");
        }
        // Move the same page back, then alternate targets around the full
        // 480-row ring. Check both old images while the spare region fills.
        unsigned offsets[2]={0,200};
        offsets[white]=controller.origin;
        std::array<std::array<u16,200>,2> expected_rows{};
        for(unsigned page=0;page<2;++page)
            for(unsigned row=0;row<200;++row)
                expected_rows[page][row]=controller.colors[((60+offsets[page]+row)%480)*320]^0xffffu;
        const auto check_page=[&](unsigned page) {
            for(unsigned row=0;row<200;++row) {
                const unsigned address=(60+offsets[page]+row)%480;
                for(unsigned x=0;x<320;++x)
                    require((controller.colors[address*320+x]^0xffffu)==expected_rows[page][row],
                            "repeated move preserves every RGB565 pixel");
            }
        };
        for(unsigned move=0;move<14;++move) {
            const u32 target=white^(move&1u),other=target^1u;
            const bool leading=(offsets[target]+200)%480==offsets[other];
            const unsigned early=leading?0:120,late=leading?80:0;
            require(panel.color(MK61_COLOR_PAGE_SHOW,&target)==1,"show before another preload");
            require(panel.color(MK61_COLOR_PAGE_REBASE,&other)==0,"old spare data cannot be reused");
            require(panel.color(MK61_COLOR_PAGE_SPARE,&target)==(leading?3u:4u),"next spare side");
            require(panel.color(MK61_COLOR_PAGE_SPARE,&other)==0,"cannot redirect a partial transaction");
            require(paint(early,80,0x5100+move)==1,"preload reclaimed rows");
            controller.run();
            check_page(target);check_page(other);
            require(panel.color(MK61_COLOR_PAGE_SHOW,&other)==1 && controller.origin==offsets[other],
                    "unmoved page retains its origin");
            require(panel.color(MK61_COLOR_PAGE_REBASE,&target)==1,"move again");
            require(panel.color(MK61_COLOR_PAGE_SHOW,&target)==0,"repeated move fenced");
            require(paint(late,80,0x6200+move)==1,"send first late strip");controller.run();
            require(paint(late+80,40,0x7300+move)==1,"send second late strip");
            require(panel.color(MK61_COLOR_PAGE_SPARE,&target)==2,"next move must wait for DMA");
            controller.run();
            offsets[target]=(offsets[target]+(leading?400:80))%480;
            for(unsigned row=0;row<200;++row)
                expected_rows[target][row]=move+(row>=early && row<early+80?0x5100:row<late+80?0x6200:0x7300);
            check_page(other);check_page(target);
            require(panel.color(MK61_COLOR_PAGE_SHOW,&target)==1 && controller.origin==offsets[target],
                    "repeated move publishes the intended physical origin");
        }
        require(panel.color(MK61_COLOR_PAGES_END)==1 && !controller.partial && !controller.inverted &&
                !controller.origin,"end restores normal scanout");
    }
    puts("Panel spare rows: both layouts; flash preservation, row coverage, DMA fence, exact RGB, cleanup PASS");
    config={70,240};
    first_page=page1;
    require(panel.color(MK61_COLOR_PAGES_BEGIN_V2,&config)==1,"begin with the other logical page first");
    clock_now+=50000;
    draw(page1,0xac61);
    clock_now+=50000;
    require(panel.color(MK61_COLOR_PAGE_SHOW,&page1)==1,"either logical page can be first");
    visible(1,0xac61);
    const auto writes=controller.count(0x2b);
    draw(page0,0x9daa);
    require(controller.count(0x2b)==writes+4,"the hidden page splits a transfer crossing GRAM row 479");
    visible(1,0xac61);
    require(panel.color(MK61_COLOR_PAGE_SHOW,&page0)==1,"show the wrapped GRAM page");
    visible(0,0x9daa);
    require(panel.color(MK61_COLOR_END)==1,"end the wrapped page session");
    puts("Panel pages: unscrolled startup, fixed scan window, wrapped GRAM, exact RGB565 and failure cleanup PASS");
}
}
void frame_deadline_session() {
    using namespace picocalc;
    using audio_stream::DutyRing;
    auto& trace=io_worker::deadline_trace;
    for(u64 origin:{1000000ULL,0xfffffff0ULL})for(bool masked:{false,true})
    for(bool color:{false,true})for(bool chain:{false,true}) {
        controller=Controller{};Panel panel;Screen mono;
        trace.mark=trace.fault_site=trace.fault_age_us=0;
        clock_now=origin;mask_crc_irq=masked;inject_crc_work=true;
        if(chain){panel.dma_tx_=0;panel.dma_rx_=1;panel.dma_control_=2;}
        std::array<u8,6144> bits{};std::array<u8,768> tiles{};tiles.fill(0x12);
        if(color) {
            mk61_service_color_frame f{};f.pixels=bits.data();f.tiles=tiles.data();
            f.pixel_bytes=bits.size();f.tile_bytes=tiles.size();f.width=256;f.height=192;
            f.x=32;f.y=64;f.format=MK61_COLOR_TILE1;f.background=0x1234;
            f.palette[1]=0x001f;f.palette[2]=0xf800;
            require(panel.color(MK61_COLOR_PRESENT,&f)==1,"fault-vector color frame accepted");
        }else {for(auto& byte:mono.pixels)byte=0x69;require(panel.flush(mono),"fault-vector mono frame accepted");}
        controller.run();
        require(!inject_crc_work && !trace.mark,"actual frame restored outer publication");
        require(injected_pwm_result==(masked?DutyRing::LATE:DutyRing::REFILLED),"750us IRQ mask is observable; enabled work can preempt");
        require(trace.fault_site==(masked?WorkerDeadlineTrace::LCD_CRC:0),"nested CRC identifies exact injected boundary");
        require(!masked || trace.fault_age_us>=750,"record IRQ delay without changing timestamp");
        if(color) {
            for(unsigned y=0;y<320;++y)for(unsigned x=0;x<320;++x)
                require(controller.colors[y*320+x]==(x>=32 && x<288 && y>=64 && y<256?0x001f:0x1234),"injected boundary preserves every color pixel");
        }else require(controller.visible(mono),"injected boundary preserves every mono pixel");
    }
    trace.mark=trace.fault_site=trace.fault_age_us=0;clock_now=1000000;
    {io_worker::FrameDeadlineScope parent(WorkerDeadlineTrace::FRAME);
     io_worker::frame_trace_core=0;
     {io_worker::FrameDeadlineScope ignored(WorkerDeadlineTrace::LCD_CRC);clock_now+=50;
      trace.audio_fault(u32(clock_now));require(trace.fault_site==WorkerDeadlineTrace::FRAME,"core0 cannot replace core1 marker");}
     io_worker::frame_trace_core=1;}
    require(!trace.mark,"ignored core0 scope leaves core1 publication alone");
    std::puts("Actual Panel frame diagnostics:16 mono/color/chain/wrap vectors preserve every pixel; enabled750us work preempts, masked750us remains LATE at nested CRC; core0 never changes core1 trace PASS");
}
int main() {
    queued_prefill_rows();
#ifdef MK61_TEST_RASTER16
    queued_raster16_windows();
#endif
    queued_wide_windows();
    unsigned failed=0;
    for(auto region:{picocalc::lcd::Region{40,240},picocalc::lcd::Region{42,238},picocalc::lcd::Region{0,320}}) {
        try { recovery(region,region.top!=0); }
        catch(const std::exception& error) {
            ++failed;std::fprintf(stderr,"Panel region top=%u height=%u FAIL: %s\n",region.top,region.height,error.what());
        }
    }
    for(auto partial:{picocalc::lcd::Region{40,240},picocalc::lcd::Region{42,238}}) {
        for(bool ordinary_exit:{false,true}) {
            const auto initial=ordinary_exit?picocalc::lcd::Region{0,320}:
                partial.top==40?picocalc::lcd::Region{42,238}:picocalc::lcd::Region{40,240};
            try { changed_view_before_retry(initial,partial,ordinary_exit); }
            catch(const std::exception& error) {
                ++failed;std::fprintf(stderr,"Panel changed-view failed-region=%u/%u ordinary_exit=%u FAIL: %s\n",
                                     partial.top,partial.height,ordinary_exit?1U:0U,error.what());
            }
        }
    }
    for(bool chain:{false,true}) {
        try { shell_theme_session(chain); }
        catch(const std::exception& error) { ++failed;std::fprintf(stderr,"Panel shell palette FAIL: %s\n",error.what()); }
        try { color_session(chain); } catch(const std::exception& error) { ++failed;std::fprintf(stderr,"Panel color FAIL: %s\n",error.what()); }
        try { color_chat_scroll_session(chain); } catch(const std::exception& error) { ++failed;std::fprintf(stderr,"Panel chat scroll FAIL: %s\n",error.what()); }
        try { color_queue_session(chain); } catch(const std::exception& error) { ++failed;std::fprintf(stderr,"Panel queue FAIL: %s\n",error.what()); }
    }
    try { color_clock_session(); } catch(const std::exception& error) { ++failed;std::fprintf(stderr,"Panel clock FAIL: %s\n",error.what()); }
    try { external_clock_session(); } catch(const std::exception& error) { ++failed;std::fprintf(stderr,"Panel power clock FAIL: %s\n",error.what()); }
    try { input_response_session(); } catch(const std::exception& error) { ++failed;std::fprintf(stderr,"Panel input timing FAIL: %s\n",error.what()); }
    try { color_inversion_session(); } catch(const std::exception& error) { ++failed;std::fprintf(stderr,"Panel inversion FAIL: %s\n",error.what()); }
    try { color_pages_session(); } catch(const std::exception& error) { ++failed;std::fprintf(stderr,"Panel pages FAIL: %s\n",error.what()); }
    try {frame_deadline_session();}catch(const std::exception& error){++failed;std::fprintf(stderr,"Frame IRQ diagnostics FAIL: %s\n",error.what());}
    return failed?1:0;
}
