// Run with handoff_self_test.py using the stock or instrumented RP2040 driver.
#include "rust_types.h"
#include "lcd_shell_update.hpp"
#include "lcd_scroll.hpp"
#include "io_worker.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

#define MK61_PICOCALC_SCREEN_HPP
namespace picocalc {
struct KeyEvent;
struct Screen { static constexpr unsigned WIDTH=lcd::WIDTH, HEIGHT=lcd::HEIGHT, BYTES=lcd::BYTES; };
}
#define private public
#include "hardware.hpp"
#undef private
#include "../../picocalc_raster_pio_fixture.hpp"
#ifdef TEST_STOCK
#include "lcd_wide_dma.hpp"
namespace picocalc::lcd { WideRefill wide_refill{}; }
#elif defined(TEST_IRQ_REFILL)
#include "wide_dma_trace.hpp"
namespace picocalc::wide_dma { State state{}; }
#endif

namespace picocalc {
namespace {
constexpr unsigned tx=0, rx=1, ctrl=2;
struct Channel { uintptr_t read_addr=0; unsigned transfer_count=0,al3_transfer_count=0,ctrl_trig=0; };
struct { Channel ch[3]; } registers;
auto* dma_hw=&registers;
struct Spi { unsigned cr0=1; } spi;
auto* spi1=&spi;
constexpr unsigned SPI_SSPCR0_SPH_BITS=1, DMA_SIZE_32=2;
struct Config { unsigned size=0,ring=0; bool read=false,write=false,write_ring=false; };
struct Mock {
    const u16* pixels=nullptr;
    unsigned starts=0, resumes=0, aborts=0, configures=0, services=0, windows=0;
    unsigned preparing=0, prepare_services=0;
    bool selected=false;
    bool drain_before_trigger=false;
    unsigned skip_irq=0;
    unsigned null_at=0,mode0=0,mode3=0,refills=0;
    bool centered16=false;
    unsigned core=1;
    bool stall=false;
    unsigned site=6;
    u64 usec=0;
    std::vector<u16> wire;
    void fetch() {
        auto& control=registers.ch[ctrl];
        auto segment=*reinterpret_cast<const lcd::Segment*>(control.read_addr);
        control.read_addr+=sizeof(lcd::Segment);
        if(null_at && !--null_at) segment.source=0;
        pixels=reinterpret_cast<const u16*>(segment.source);
        registers.ch[tx].transfer_count=pixels?segment.count:0;
#ifdef TEST_STOCK
        auto& irq=lcd::wide_refill;
        if(!irq.mask.load()) return;
        ++refills;
        if(skip_irq) { --skip_irq; return; }
        irq.interrupt((1u<<ctrl)|(pixels?0u:1u<<tx),control.read_addr);
#elif defined(TEST_IRQ_REFILL)
        auto& irq=wide_dma::state;
        if(!irq.mask.load()) return;
        const unsigned loaded=(control.read_addr-reinterpret_cast<uintptr_t>(irq.segments))/sizeof(lcd::Segment);
        if(skip_irq) { --skip_irq; return; }
        irq.interrupt((1u<<ctrl)|(pixels?0u:1u<<tx),loaded,
                      [&]{return static_cast<u32>(++usec);},
                      [&]{return (static_cast<u32>(usec-50)<<4)|site;});
#endif
    }
    void progress(unsigned words) {
        while(words && registers.ch[tx].transfer_count) {
            unsigned n=std::min(words,registers.ch[tx].transfer_count);
            if(raster_pio.active()) {
                assert(registers.ch[rx].transfer_count==1 && n<=raster_pio.left);
                raster_pio.left-=n;
                if(!raster_pio.left) registers.ch[rx].transfer_count=0;
            } else {
                assert(registers.ch[rx].transfer_count>=n);
                registers.ch[rx].transfer_count-=n;
            }
            wire.insert(wire.end(),pixels,pixels+n);
            pixels+=n; words-=n;
            registers.ch[tx].transfer_count-=n;
            if(!registers.ch[tx].transfer_count) fetch();
        }
    }
} mock;
#ifdef TEST_STOCK
unsigned get_core_num() { return mock.core; }
constexpr unsigned DMA_CH0_CTRL_TRIG_EN_BITS=1;
void hw_clear_bits(unsigned* word,unsigned bits) { *word &= ~bits; }
void dma_channel_abort(unsigned channel) {
    assert(!lcd::wide_refill.mask.load());
    registers.ch[channel]={};
    ++mock.aborts;
}
#endif
io_worker::FrameTransfer following=nullptr;
Config dma_channel_get_default_config(unsigned id) { assert(id==ctrl); return {}; }
void channel_config_set_transfer_data_size(Config* c,unsigned size) { c->size=size; }
void channel_config_set_read_increment(Config* c,bool inc) { c->read=inc; }
void channel_config_set_write_increment(Config* c,bool inc) { c->write=inc; }
void channel_config_set_ring(Config* c,bool wr,unsigned bits) { c->write_ring=wr; c->ring=bits; }
void dma_channel_configure(unsigned id,Config* c,unsigned* dst,const lcd::Segment* src,unsigned count,bool start) {
    assert(!registers.ch[rx].transfer_count && !registers.ch[tx].transfer_count);
    assert(id==ctrl && c->size==DMA_SIZE_32 && c->read && c->write && c->write_ring && c->ring==3);
    assert(dst==&registers.ch[tx].al3_transfer_count && count==2 && !start);
    registers.ch[ctrl].read_addr=reinterpret_cast<uintptr_t>(src);
}
void dma_channel_set_trans_count(unsigned id,unsigned count,bool start) {
    assert(id==rx && !start && count); registers.ch[rx].transfer_count=count;
}
void dma_start_channel_mask(unsigned mask) {
    assert(mask==((1<<rx)|(1<<ctrl)) && registers.ch[rx].transfer_count);
    ++mock.starts; mock.fetch();
}
void dma_channel_set_read_addr(unsigned id,const lcd::Segment* next,bool start) {
    assert(id==ctrl && start && !registers.ch[tx].transfer_count);
    registers.ch[ctrl].read_addr=reinterpret_cast<uintptr_t>(next);
    ++mock.resumes; mock.fetch();
}
bool dma_channel_is_busy(unsigned id) { return registers.ch[id].transfer_count!=0; }
bool spi_is_busy(Spi*) { return false; }
bool spi_is_readable(Spi*) { return false; }
Spi* spi_get_hw(Spi* ptr) { return ptr; }
void __dmb() {
    std::atomic_signal_fence(std::memory_order_seq_cst);
    if(mock.drain_before_trigger && mock.starts) {
        // The channel sees the third count before its trigger address.
        mock.drain_before_trigger=false;
        mock.progress(2*lcd::STRIP_ROWS*Screen::WIDTH);
    }
}
u64 time_us_64() { return ++mock.usec; }
u32 time_us_32() { return static_cast<u32>(time_us_64()); }
void tight_loop_contents() { assert(false); }
constexpr unsigned DC=0, CS=1, SPI_CPOL_0=0, SPI_CPHA_0=0, SPI_CPOL_1=1, SPI_CPHA_1=1, SPI_MSB_FIRST=0;
void command(u8 op,const u8* data=nullptr,unsigned size=0) {
    assert(!mock.selected && !registers.ch[rx].transfer_count);
    if(op==0x2a && mock.centered16) {
        assert(size==4 && data[0]==0 && data[1]==32 && data[2]==1 && data[3]==31);
    }
    if(op==0x2c) ++mock.windows;
}
void spi_set_format(Spi*,unsigned bits,unsigned cpol,unsigned cpha,unsigned) {
    if(bits==16 && !cpol && !cpha) {
        assert(mock.centered16 && mock.selected && !registers.ch[rx].transfer_count);
        ++mock.mode0;
        return;
    }
    assert(!mock.selected && !registers.ch[rx].transfer_count);
    assert((bits==16 && cpol==1 && cpha==1) || (bits==8 && cpol==0 && cpha==0));
    if(bits==16) ++mock.mode3;
}
void gpio_put(unsigned pin,bool high) {
    if(pin==CS) { assert(!registers.ch[rx].transfer_count); mock.selected=!high; }
}
void spi_write_blocking(Spi*,const u8* data,unsigned n) {
    assert(mock.centered16 && mock.selected && n==1 && *data==0x2c);
    ++mock.windows;
}
void busy_wait_us(unsigned time) { mock.usec+=time; }
alignas(4) u16 scanlines[lcd::STRIP_ROWS*Screen::WIDTH],chained_scanlines[lcd::STRIP_ROWS*Screen::WIDTH];
#include "gap.inc"
}
namespace dma_support {
void enable_irq(unsigned id) { assert(id==ctrl); }
u32 crc32(const u8* data,unsigned bytes,void (*service)()) {
    u32 crc=~0u;
    for(unsigned i=0;i<bytes;++i) {
        crc^=data[i];
        for(unsigned j=0;j<8;++j) crc=(crc>>1)^(0xedb88320u & (0u-(crc&1)));
    }
    service();
    return ~crc;
}
}
namespace io_worker {
FrameDeadlineScope::FrameDeadlineScope(WorkerDeadlineTrace::Step s):site_(s) {
    if(site_==WorkerDeadlineTrace::LCD_PREPARE) ++mock.preparing;
}
FrameDeadlineScope::~FrameDeadlineScope() {
    if(site_==WorkerDeadlineTrace::LCD_PREPARE) --mock.preparing;
}
FrameTransfer following_frame(const void*) { return following; }
void service(bool) {
    if(mock.preparing) ++mock.prepare_services;
    ++mock.services;
    mock.progress(15);
}
void wait_for_progress() {
    if(mock.stall) { mock.usec+=1000001; return; }
    ++mock.services; mock.usec+=40; mock.progress(60);
}
}
void Panel::configure_dma(bool) { assert(!registers.ch[rx].transfer_count); ++mock.configures; }
#ifndef TEST_STOCK
void Panel::abort_dma() { registers={}; ++mock.aborts; }
#endif
void Panel::start_scanline(const u16*,unsigned) { assert(false); }
bool Panel::finish_scanline(bool) { assert(false); return false; }
bool Panel::transfer_fill(u16,unsigned,unsigned) { assert(false); return false; }
#include "chain.inc"

static void check(unsigned mode,unsigned rotation,unsigned height,unsigned dispatch,bool wrap,bool race=false,
                  unsigned skip_irq=0) {
    registers={}; mock={}; mock.usec=wrap?0xfffffff0u:1000u;
    mock.skip_irq=skip_irq;
#ifdef TEST_IRQ_REFILL
    wide_dma::state.reset();
    mock.site=rotation==0?6:rotation==1?3:12;
    wide_dma::state.audio.store(wide_dma::ENGINE);
#endif
    Panel panel;
    panel.dma_tx_=tx; panel.dma_rx_=rx; panel.dma_control_=ctrl;
#ifdef TEST_STOCK
    // Exercise the IRQ fallback even at heights handled by complete chains.
    panel.raster_wide_enabled_=false;
#else
    panel.wide_feed_=mode;
#endif
    panel.color_scroll_.open=true; panel.update_.count=1;
    auto& old=panel.color_frames_[0];
    auto& next=panel.color_frames_[1];
    old.width=next.width=Screen::WIDTH; old.height=16; old.y=8;
    next.y=old.y+old.height; next.height=height;
    old.format=next.format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
    next.pixel_bytes=next.width*height/2;
    u8* pixels=panel.previous_bytes()+Panel::COLOR_SLOT_BYTES;
    next.pixels=pixels;
    for(unsigned i=0;i<16;++i) next.palette[i]=old.palette[i]=(i+7)*1234;
    for(unsigned i=0;i<next.pixel_bytes;++i) pixels[i]=(i*19+i/127)&255;
    panel.index4_pairs_.refresh(next.palette);
    following=Panel::transfer_color_slot<1>;
    panel.window_continues_=true;
    panel.start_queued_chain(); assert(!mock.starts);
    next.palette[3]^=1; assert(!panel.following_color_strip(old)); next.palette[3]^=1;
    for(unsigned i=0;i<2;++i) {
        auto slot=(rotation+i)%3;
        assert(panel.prefill_queued_color(old,panel.chain_buffer(slot),slot,i));
        if(!i) { panel.start_queued_chain(); assert(!mock.starts); }
    }
    panel.window_continues_=false;
    panel.start_queued_chain(); assert(!mock.starts);
    panel.window_continues_=true;
#ifndef TEST_STOCK
    gaps.prev_valid=true; gaps.last_bottom=next.y; gaps.last_finished=time_us_32();
    gaps.prev_post=0; gaps.prev_return=time_us_32(); gaps.longer_window=0;
    for(auto& sum:gaps.sum) sum=0;
#endif
    mock.drain_before_trigger=race;
    if(mode>=9) panel.start_queued_chain();
    assert(mock.starts==(mode>=9));
#ifdef TEST_STOCK
    // Raster Wide relies on a single control interrupt to complete the
    // descriptor list for eight rows, even before FIFO dispatch resumes.
    if(height==8 && !skip_irq) {
        assert(lcd::wide_refill.published==3 && !lcd::wide_refill.mask.load());
        assert(registers.ch[tx].transfer_count==3*Screen::WIDTH && mock.wire.empty());
    }
#endif
    mock.progress(dispatch);
    const unsigned rows=mode==11?(skip_irq==2?6:height):mode==10?9:mode==9?6:0;
    const unsigned prefix=std::min(rows,height)*Screen::WIDTH;
    assert(mock.wire.size()==(race?1920u:std::min(dispatch,prefix)));
    mock.usec+=dispatch;
#ifndef TEST_STOCK
    gaps.job_start=time_us_32(); gaps.window_start=time_us_32();
#endif
    following=nullptr;
    u32 pauses=0;
    assert(panel.transfer_chain({0,next.y,next.width,next.height},pauses,&next));
    assert(mock.starts==1 && mock.configures==(mode==8) && !mock.aborts);
    assert(pauses==unsigned(race || (mode>=9 && height>rows && dispatch>=prefix)));
    assert(mock.resumes==pauses && panel.color_chain_pauses_==pauses);
    assert(mock.wire.size()==unsigned(next.width)*height);
    for(unsigned i=0;i<mock.wire.size();++i) {
        const unsigned nibble=(i&1)?pixels[i/2]&15:pixels[i/2]>>4;
        assert(mock.wire[i]==next.palette[nibble]);
    }
#ifdef TEST_STOCK
    assert(!lcd::wide_refill.mask.load());
    assert(lcd::wide_refill.published==(skip_irq==2?2u:(height+2)/3));
#else
    assert(panel.wide_early_stalls_==pauses);
    assert(gaps.sum[TRANSITIONS]==1 && gaps.sum[TWO_PREFILLS]==1);
    assert(gaps.longer_window.load()==(mode==11 && skip_irq!=2?14u:mode==10?6u:mode>=9?2u:0u));
#ifdef TEST_IRQ_REFILL
    const auto& irq=wide_dma::state;
    const auto& r=irq.report;
    assert(!irq.mask.load() && !irq.producing.load() && r.controls);
    assert(r.nulls==pauses && r.restarts==pauses && !r.unmatched);
    assert(r.rendered==(mode==11 && skip_irq!=2?(height+2)/3-2:0));
    assert(bool(r.max_render_us)==bool(r.rendered));
    if(pauses) {
        const auto& e=r.events[0];
        assert(e.site==mock.site && r.sites[e.site]==1 && e.age>=49 && e.age<=51);
        assert(e.audio==(mock.site==6?wide_dma::ENGINE:wide_dma::NONE));
        assert(e.delay>0 && e.descriptor==(race?2:rows/3));
    }
#endif
    u32 total=0;
    for(unsigned i=CRC_AFTER;i<=BEFORE_WINDOW;++i) total+=gaps.sum[i];
    assert(total==gaps.sum[TOTAL]);
#endif
}
// Exercise both FIFO slots through the actual frame callback, including
// publication, RAMWR/CS boundaries and changing the palette between strips.
static void queued(unsigned mode,bool change_palette,bool delayed) {
    registers={}; mock={}; following=nullptr;
#ifdef TEST_IRQ_REFILL
    wide_dma::state.reset();
#endif
    Panel panel;
#ifndef TEST_STOCK
    gaps.prev_valid=false; gaps.last_bottom=0; gaps.longer_window=0;
    for(auto& sum:gaps.sum) sum=0;
    panel.wide_feed_=mode;
#endif
    panel.dma_tx_=tx; panel.dma_rx_=rx; panel.dma_control_=ctrl;
    panel.color_scroll_.open=true;
    panel.scroll_.region={0,Screen::HEIGHT};
    std::vector<u16> expected;
    unsigned checksum[10]{};
    const auto write_slot=[&](unsigned index) {
        auto slot=index%2;
        auto& f=panel.color_frames_[slot];
        f.y=8+index*32; f.width=320; f.height=index==9?16:32;
        f.pixel_bytes=f.width*f.height/2;
        f.format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
        u8* bytes=panel.previous_bytes()+slot*Panel::COLOR_SLOT_BYTES;
        f.pixels=bytes;
        for(unsigned i=0;i<16;++i) f.palette[i]=97*i+(change_palette && index>=4?1:0);
        for(unsigned i=0;i<f.pixel_bytes;++i) {
            bytes[i]=static_cast<u8>(index*23+17*i+i/79);
            expected.push_back(f.palette[bytes[i]>>4]);
            expected.push_back(f.palette[bytes[i]&15]);
        }
        checksum[index]=dma_support::crc32(bytes,f.pixel_bytes,[]{});
    };
    write_slot(0);
    for(unsigned i=0;i<10;++i) {
        if(i<9) write_slot(i+1);
        following=i==9?nullptr:(i%2?Panel::transfer_color_slot<0>:Panel::transfer_color_slot<1>);
        panel.transfer_queued_color(i%2);
        assert(!panel.failed_ && panel.frames_==i+1 && panel.color_history_.frames==i+1);
        assert(panel.frame_crc_==checksum[i] && panel.color_history_.crc[i]==checksum[i]);
        const bool armed=mode>=9 && i<9 && !(change_palette && i==3);
        assert(panel.chain_prestarted_==armed);
        auto count=mock.wire.size();
        const unsigned advance=mode==11?4400:2800;
        mock.progress(delayed?advance:120);
        unsigned sent=delayed?(mode>=10?advance:1920u):120u;
        assert(mock.wire.size()-count==(armed?sent:0u));
    }
    assert(mock.wire==expected && mock.starts==10 && !mock.aborts);
    assert(mock.windows==(change_palette?2u:1u) && !mock.selected);
    assert(mock.resumes==(delayed && mode==9?(change_palette?8u:9u):0u));
#ifdef TEST_STOCK
    assert(!lcd::wide_refill.mask.load());
#else
    assert(gaps.longer_window==(mode==11?15u:mode==10?7u:mode==9?3u:1u));
#endif
#ifdef TEST_IRQ_REFILL
    const auto& r=wide_dma::state.report;
    assert(!r.unmatched && r.nulls==mock.resumes && r.restarts==mock.resumes);
    assert(r.rendered==(mode==11?9*9+4:0));
#endif
}

#ifdef TEST_STOCK
static void check_expansion() {
    lcd::Index4Pairs table{};
    alignas(4) u16 palette[16], out[2*2048+4];
    u8 src[2048+4];
    for(unsigned n=0;n<16;++n) {
        for(unsigned k=0;k<16;++k) palette[k]=(k*217u+985u*n)^(n*5432u);
        table.refresh(palette);
        for(unsigned i=0;i<sizeof(src);++i) src[i]=i*197u+n*69u;
        for(unsigned first=0;first<4;++first) {
            for(unsigned count=0;count<=2048;count+=count<48?1:count<256?13:17) {
                std::fill_n(out,2*count+4,0xdead);
                table.expand_raster(src+first,out+2,count);
                for(unsigned i=0;i<count;++i) {
                    assert(out[2+2*i]==palette[src[first+i]>>4]);
                    assert(out[3+2*i]==palette[src[first+i]&15]);
                }
                assert(out[0]==0xdead && out[1]==0xdead);
                assert(out[2*count+2]==0xdead && out[2*count+3]==0xdead);
            }
        }
    }
}
static void raster16(bool fast,unsigned null_at,unsigned dispatch) {
    registers={}; mock={}; following=nullptr;
    mock.null_at=null_at;
    mock.centered16=true;
    mock.usec=0xfffffff0u;
    Panel panel;
    panel.dma_tx_=tx; panel.dma_rx_=rx; panel.dma_control_=ctrl;
    panel.raster16_enabled_=fast;
    panel.spi_hz_=24000000;
    panel.color_scroll_.open=true;
    panel.scroll_.region={0,Screen::HEIGHT};
    std::vector<u16> expected;
    unsigned checks[12]{};
    const auto write_slot=[&](unsigned i) {
        const unsigned slot=i%2;
        auto& f=panel.color_frames_[slot];
        f.x=32; f.y=64+16*i; f.width=256; f.height=16;
        f.pixel_bytes=2048; f.format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
        auto* data=panel.previous_bytes()+slot*Panel::COLOR_SLOT_BYTES;
        f.pixels=data;
        for(unsigned j=0;j<16;++j) f.palette[j]=0x1234*j+(i>=5);
        for(unsigned j=0;j<f.pixel_bytes;++j) {
            data[j]=static_cast<u8>(i*31+j*19+j/123);
            expected.push_back(f.palette[data[j]>>4]);
            expected.push_back(f.palette[data[j]&15]);
        }
        checks[i]=dma_support::crc32(data,f.pixel_bytes,[]{});
    };
    write_slot(0);
    for(unsigned i=0;i<12;++i) {
        if(i<11) write_slot(i+1);
        following=i==11?nullptr:(i%2?Panel::transfer_color_slot<0>:Panel::transfer_color_slot<1>);
        panel.transfer_queued_color(i%2);
        assert(!panel.failed_ && panel.frames_==i+1 && panel.color_history_.crc[i]==checks[i]);
        for(unsigned j=i;j<=i+1 && j<12;++j) {
            const auto& f=panel.color_frames_[j%2];
            assert(dma_support::crc32(f.pixels,f.pixel_bytes,[]{})==checks[j]);
        }
        assert(!lcd::wide_refill.mask.load());
        assert(!panel.chain_prestarted_ || (fast && i!=4 && i<11));
        if(panel.chain_prestarted_) mock.progress(dispatch);
    }
    assert(mock.wire==expected && mock.starts==12 && !mock.aborts && !mock.selected);
    const unsigned pauses=mock.resumes+(raster_pio.starve?12:0);
    assert(mock.resumes==(null_at?1u:0u) && panel.raster16_stalls_==pauses);
    assert(panel.color_chain_pauses_==pauses && panel.color_chain_bytes_==12*8192);
    assert(panel.raster16_windows_==12 && bool(panel.raster16_prefills_)==fast);
    if(fast) assert(!mock.preparing && mock.prepare_services==(raster_pio.enabled?12u:0u));
    assert(mock.windows==(fast?2u:12u) && mock.mode0==(fast?0u:12u) && mock.mode3+raster_pio.connections==(fast?2u:0u));
}

enum class WideFrame { Full, Mixed, First };

static void raster_wide(bool fast,unsigned null_at,unsigned dispatch,WideFrame frame=WideFrame::Full) {
    registers={}; mock={}; following=nullptr;
    mock.null_at=null_at;
    mock.usec=0xfffffff0u;
    Panel panel;
    panel.dma_tx_=tx; panel.dma_rx_=rx; panel.dma_control_=ctrl;
    panel.raster_wide_enabled_=fast;
    panel.spi_hz_=24000000;
    panel.color_scroll_.open=true;
    panel.scroll_.region={0,Screen::HEIGHT};
    std::vector<unsigned> heights;
    if(frame==WideFrame::Mixed) heights={6,6,4,8,8,16,8,8,32,8};
    else {
        // PENRASTR clears the margins on the first strip. Its three SPI
        // windows carry as many pixels as two ordinary eight-row windows.
        if(frame==WideFrame::First) heights={6,6,4};
        heights.insert(heights.end(),frame==WideFrame::First?36:38,8);
    }
    std::vector<u16> expected;
    std::vector<unsigned> checks(heights.size());
    unsigned top=8;
    const auto write_slot=[&](unsigned i) {
        const unsigned slot=i%2;
        auto& f=panel.color_frames_[slot];
        f.x=0; f.y=top; f.width=320; f.height=heights[i];
        top+=f.height;
        f.pixel_bytes=160*f.height; f.format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
        auto* data=panel.previous_bytes()+slot*Panel::COLOR_SLOT_BYTES;
        f.pixels=data;
        for(unsigned j=0;j<16;++j) f.palette[j]=0x1234*j+(i>=7);
        for(unsigned j=0;j<f.pixel_bytes;++j) {
            data[j]=static_cast<u8>(i*31+j*19+j/123);
            expected.push_back(f.palette[data[j]>>4]);
            expected.push_back(f.palette[data[j]&15]);
        }
        checks[i]=dma_support::crc32(data,f.pixel_bytes,[]{});
    };
    write_slot(0);
    for(unsigned i=0;i<heights.size();++i) {
        const bool next=i+1<heights.size();
        if(next) write_slot(i+1);
        following=!next?nullptr:(i%2?Panel::transfer_color_slot<0>:Panel::transfer_color_slot<1>);
        panel.transfer_queued_color(i%2);
        assert(!panel.failed_ && panel.frames_==i+1 && panel.frame_crc_==checks[i]);
        if(next) {
            const auto& f=panel.color_frames_[(i+1)%2];
            assert(dma_support::crc32(f.pixels,f.pixel_bytes,[]{})==checks[i+1]);
        }
        if(fast && (!next || i==6 || (heights[i]==8)!=(heights[i+1]==8)))
            assert(!panel.chain_prestarted_);
        if(panel.chain_prestarted_) mock.progress(dispatch);
    }
    assert(mock.wire==expected && mock.starts==heights.size() && !mock.aborts && !mock.selected);
    assert(mock.resumes==(null_at?1u:0u) && panel.color_chain_pauses_==mock.resumes);
    assert(panel.color_chain_bytes_==expected.size()*sizeof(u16) && !panel.raster16_windows_);
    assert(!lcd::wide_refill.mask.load() && !panel.raster16_prefills_);
    if(frame==WideFrame::First) {
        assert(mock.wire.size()==320*304 && mock.starts==39);
        assert(raster_pio.completed==36 && panel.color_chain_bytes_==194560);
    }
    if(frame==WideFrame::Full) {
        assert(mock.windows==2 && mock.mode3+raster_pio.connections==2 && !mock.mode0);
        assert(bool(mock.refills)==!fast);
        assert(bool(panel.wide8_prefills())==fast);
    }
}

static void raster16_boundaries() {
    registers={}; mock={}; following=nullptr;
    Panel panel;
    panel.dma_tx_=tx; panel.dma_rx_=rx; panel.dma_control_=ctrl;
    panel.color_scroll_.open=true;
    panel.scroll_.region={0,Screen::HEIGHT};
    panel.update_.count=1;
    const lcd::Rect rect{32,64,256,16};
    auto& frame=panel.color_frames_[0];
    frame.x=rect.x; frame.y=rect.y; frame.width=rect.width; frame.height=rect.height;
    frame.pixels=panel.previous_bytes(); frame.pixel_bytes=2048;
    frame.format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
    assert(panel.raster_window(frame,rect));
    assert(!panel.raster_window(frame,{32,64,256,8}));
    assert(!panel.raster_window(frame,{33,64,255,16}));
    panel.scroll_.offset=1;
    assert(!panel.raster_window(frame,rect));
    panel.scroll_.offset=0;
    auto& next=panel.color_frames_[1];
    next=frame; next.y+=16; next.pixels=panel.previous_bytes()+Panel::COLOR_SLOT_BYTES;
    following=Panel::transfer_color_slot<1>;
    assert(panel.following_color_strip(frame)==&next);
    ++next.y; assert(!panel.following_color_strip(frame)); --next.y;
    ++next.x; assert(!panel.following_color_strip(frame)); --next.x;
    next.width=320; next.x=0; next.pixel_bytes=2560;
    assert(!panel.following_color_strip(frame));
    panel.index4_pairs_.refresh(frame.palette);
    u32 pauses=0;
    mock.stall=true;
    assert(!panel.transfer_raster_chain(frame,pauses));
    assert(mock.aborts==3 && !panel.prefilled_frame_ && !panel.chain_prestarted_);
    mock.stall=false;
    mock.wire.clear();
    assert(panel.transfer_raster_chain(frame,pauses));
    assert(mock.wire.size()==4096 && !pauses && !panel.prefilled_frame_);

    // A PIO RX count of one is a completion token, never a pixel cursor.
    // Lose the second descriptor. The failed window must release both pins,
    // invalidate DMA configuration and let the next SPI job run normally.
    mock={};following=nullptr;
    mock.centered16=true;mock.null_at=2;
    panel.spi_hz_=24000000;panel.dma_irq_ready_=true;
    raster_pio.enabled=true;
    u32 strips=0;
    assert(!panel.transfer_color_window(frame,rect,rect.y,false,strips,pauses));
    assert(mock.aborts==3 && !mock.resumes && !mock.selected && !raster_pio.active());
    assert(!panel.dma_irq_ready_ && !panel.window_continues_ && !raster_pio.completed);
    raster_pio={};mock.wire.clear();
    assert(panel.transfer_color_window(frame,rect,rect.y,false,strips,pauses));
    assert(mock.wire.size()==4096 && mock.mode3==1 && !pauses);
}

static void recovery() {
    registers={}; mock={}; following=nullptr;
    Panel panel;
    panel.dma_tx_=tx; panel.dma_rx_=rx; panel.dma_control_=ctrl;
    panel.color_scroll_.open=true; panel.update_.count=1;
    auto& frame=panel.color_frames_[0];
    frame.pixels=panel.previous_bytes(); frame.width=Screen::WIDTH; frame.height=16;
    frame.pixel_bytes=frame.width*frame.height/2;
    frame.format=MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE;
    panel.index4_pairs_.refresh(frame.palette);
    const lcd::Rect rect{0,0,frame.width,frame.height};
    u32 pauses=0;
    mock.stall=true;
    assert(!panel.transfer_chain(rect,pauses,&frame));
    assert(mock.aborts==3 && !lcd::wide_refill.mask.load() && !panel.chain_prestarted_);
    mock.stall=false;
    // Neither core 0 nor a partial update may publish into the IRQ ring.
    const unsigned cursor=lcd::wide_refill.published;
    mock.core=0;
    assert(panel.transfer_chain(rect,pauses,&frame));
    mock.core=1;
    assert(panel.transfer_chain({0,0,frame.width,10},pauses,&frame));
    assert(lcd::wide_refill.published==cursor && !lcd::wide_refill.mask.load());
    assert(mock.wire.size()==26*frame.width);
    assert(panel.transfer_chain(rect,pauses,&frame));
    assert(lcd::wide_refill.published==6 && !lcd::wide_refill.mask.load() && pauses==0);
}
#endif
}
int main(int argc,char** argv) {
#ifdef TEST_STOCK
    picocalc::check_expansion();
    std::puts("PASS: Raster aligned expansion, tail, unaligned input and sentinels");
    picocalc::recovery();
    picocalc::raster16_boundaries();
    for(unsigned dispatch:{0u,767u,768u,1536u,2559u,2560u,4095u,4096u,8192u})
        for(unsigned stop=0;stop<=4;++stop) picocalc::raster16(true,stop,dispatch);
    picocalc::raster16(false,0,0);
    picocalc::raster16(false,2,0);
    std::puts("PASS: 47 centred 16C sequences, A/B modes, injected DMA stops, RGB565 and CRCs");
    for(unsigned dispatch:{0u,639u,640u,641u,1919u,1920u,2559u,2560u,8192u}) {
        for(unsigned stop=0;stop<=2;++stop) picocalc::raster_wide(true,stop,dispatch);
        picocalc::raster_wide(true,0,dispatch,picocalc::WideFrame::Mixed);
        picocalc::raster_wide(false,0,dispatch);
    }
    std::puts("PASS: 45 Raster Wide sequences, IRQ fallback, independent slots, mixed heights and forced stops");
    for(unsigned dispatch:{0u,640u,2559u,2560u,4096u,8192u}) {
        auto& endpoint=picocalc::raster_pio;
        endpoint={};endpoint.enabled=true;endpoint.automatic=dispatch!=0;endpoint.starve=dispatch==640;
        picocalc::raster16(true,0,dispatch);
        assert(!endpoint.active() && endpoint.completed==12 && endpoint.preloads && endpoint.preloads<12);
        endpoint={};endpoint.enabled=true;
        picocalc::raster_wide(true,0,dispatch);
        assert(!endpoint.active() && endpoint.completed==38 && endpoint.preloads && endpoint.preloads<38);
        endpoint={};endpoint.enabled=true;
        picocalc::raster_wide(true,0,dispatch,picocalc::WideFrame::First);
        assert(!endpoint.active() && endpoint.completed==36);
        endpoint={};endpoint.enabled=true;
        picocalc::raster_wide(true,0,dispatch,picocalc::WideFrame::Mixed);
        assert(!endpoint.active() && endpoint.completed==5);
        endpoint={};
    }
    std::puts("PASS: 24 Raster PIO sequences, first Wide clear, single RX token, starvation accounting and SPI handoff");
    const unsigned first_mode=11,last_mode=11;
#else
    const unsigned first_mode=8;
    const bool third=argc==2 && !std::strcmp(argv[1],"--third-group");
#ifdef TEST_IRQ_REFILL
    assert(third);
    const unsigned last_mode=11;
#else
    const unsigned last_mode=third?10:9;
#endif
#endif
    unsigned cases=0;
    for(unsigned mode=first_mode;mode<=last_mode;++mode) for(unsigned rotation=0;rotation<3;++rotation)
        for(unsigned height:{7u,8u,9u,10u,16u,31u,32u}) {
            for(unsigned dispatch:{0u,1u,959u,960u,961u,1919u,1920u,1921u,2879u,2880u,2881u,8000u})
                for(bool wrap:{false,true}) {picocalc::check(mode,rotation,height,dispatch,wrap); ++cases;}
            if(mode==10) {picocalc::check(mode,rotation,height,0,true,true); ++cases;}
            if(mode==11) {
                // One coalesced completion is recoverable. Losing both
                // deadlines must still produce a real, attributed restart.
                for(unsigned missed:{1u,2u}) {
                    picocalc::check(mode,rotation,height,8000,true,false,missed);
                    ++cases;
                }
            }
        }
    for(unsigned mode=first_mode;mode<=last_mode;++mode) for(bool changed:{false,true}) for(bool delayed:{false,true})
        picocalc::queued(mode,changed,delayed);
    std::printf("PASS: %u ten-strip FIFO sequences, RGB565 output, CRC publication and CS/palette boundaries\n",
                4*(last_mode-first_mode+1));
    std::printf("PASS: %u DMA handoffs, RGB565 pixel order, late-dispatch recovery and clock wrap\n",cases);
}
