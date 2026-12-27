#include "hardware.hpp"
#include "lcd_wide_dma.hpp"
#include "lcd_raster_pio.hpp"
#include "m3_audio.hpp"
#include "lcd_shell_update.hpp"
#include "diagnostics.hpp"
#include "io_worker.hpp"
#include "crc32.hpp"
#include "dma_support.hpp"
#include "hardware/i2c.h"
#include "hardware/spi.h"
#include "hardware/dma.h"
#include "hardware/sync.h"
#include "pico/stdlib.h"
#include <cstring>
#ifndef MK61_PICOCALC_LCD_COLOR_CHAIN
#define MK61_PICOCALC_LCD_COLOR_CHAIN 1
#endif

namespace picocalc {
namespace {
constexpr unsigned DC = MK61_PICOCALC_LCD_DC_PIN;
constexpr unsigned RESET = MK61_PICOCALC_LCD_RESET_PIN;
constexpr unsigned CS = PICO_DEFAULT_SPI_CSN_PIN;
// Alongside wide_dma_state, below the linker's core 0 stack limit.
lcd::RasterPio raster_pio __scratch_y("raster_pio_state"){};
// The core 1 stack uses the upper 2 KiB of scratch X. Its otherwise unused
// lower half holds both DMA rows, preserving the main heap for viewers/APPs.
// NOLOAD scratch storage: every byte handed to DMA is filled by scanline().
alignas(4) u16 scanlines[lcd::STRIP_ROWS*Screen::WIDTH] __attribute__((section(".lcd_dma.scanlines")));
// Three rows fit below the core 1 stack in scratch X; the other strip
// occupies 1920 bytes of ordinary SRAM. No RGB565 frame is allocated.
alignas(4) u16 chained_scanlines[lcd::STRIP_ROWS*Screen::WIDTH];

void command(u8 op, const u8* data = nullptr, unsigned size = 0) {
    io_worker::FrameDeadlineScope frame_trace(WorkerDeadlineTrace::LCD_CONTROL);
    gpio_put(DC, 0);
    gpio_put(CS, 0);
    busy_wait_us(1);
    spi_write_blocking(spi1, &op, 1);
    if(size) {
        busy_wait_us(1);
        gpio_put(DC, 1);
        busy_wait_us(1);
        spi_write_blocking(spi1, data, size);
    }
    busy_wait_us(1);
    gpio_put(CS, 1);
    busy_wait_us(1);
}

struct InitCommand { u8 op, count, data[1]; };
// ST7365P native setup. Leave power, VCOM, gamma and scan timing at the
// panel's reset/NVM values: ILI9488 parameters at the same addresses differ.
// RGB565/MADCTL/INVON/entry mode match the working PicOS PicoCalc driver.
constexpr InitCommand PANEL_INIT[] = {
    {0x3A, 1, {0x55}}, {0x36, 1, {0x48}}, {0x21, 0, {}},
    {0xB7, 1, {0xC6}}, {0x55, 1, {0x00}}, // Content-adaptive brightness off.
    {0x38, 0, {}}, {0x13, 0, {}} // Idle off, normal display mode.
};

int write_backlight(u8 reg, u8 value) {
    u8 message[] = {(u8)(reg | 0x80U), value};
    if(io_worker::blocking_i2c(false,message,2) != 2) return -1;
    sleep_ms(16);
    u8 response[2] = {};
    if(io_worker::blocking_i2c(true,response,2) != 2 ||
       response[0] != reg) return -1;
    return response[1];
}
} // namespace

void Keyboard::init() {
    i2c_init(i2c1, 10000);
    gpio_set_function(PICO_DEFAULT_I2C_SDA_PIN, GPIO_FUNC_I2C);
    gpio_set_function(PICO_DEFAULT_I2C_SCL_PIN, GPIO_FUNC_I2C);
    gpio_pull_up(PICO_DEFAULT_I2C_SDA_PIN);
    gpio_pull_up(PICO_DEFAULT_I2C_SCL_PIN);
    online_ = pending_ = false;io_phase_=0;
    due_ = battery_due_ = power_due_ = 0;battery_={};battery_errors_=0;
    selected_at_=0;selected_reg_=0;selection_restarts_=battery_unknown_reads_=0;battery_fault_={};
    io_worker::start();
}

bool Keyboard::request_register(u8 reg,u8 phase,u64 now) {
    if(!io_worker::request_i2c(false,&reg,1)) return false;
    selected_reg_=reg;selected_at_=now;io_phase_=phase;return true;
}
void Keyboard::record_battery_fault(u8 phase,int count,const u8* reply,u64 now) {
    if(battery_fault_.phase) return;
    const u64 elapsed=now-selected_at_;
    battery_fault_={(u32)now,(u32)(elapsed>UINT32_MAX?UINT32_MAX:elapsed),count,phase,reply[0],reply[1],selected_reg_};
}
bool Keyboard::poll(KeyEvent& event) {
    const u64 now = time_us_64();
    if(io_phase_) {
        if(io_phase_==10 && pending_) {
            // An APP/SD pause can outlive the BIOS register selection. Probe
            // again before reading; the requested state is reconciled next.
            if(now-selected_at_>=900000) {
                if(request_register(BIOS_SLEEP_REG,9,now)) {pending_=false;++selection_restarts_;}
            } else if(now>=due_ && io_worker::request_i2c(true,nullptr,2)) pending_=false;
            return false;
        }
        if((io_phase_==4 || io_phase_==6 || io_phase_==8) && pending_ && now>=due_) {
            // Southbridge discards an unconsumed register selection after1s.
            // An SD operation may keep feeding the watchdog while core0's
            // keyboard poll is delayed. Renew before reading a stale0,0.
            if(now-selected_at_>=900000) {
                if(request_register(selected_reg_,io_phase_-1,now)) {pending_=false;++selection_restarts_;}
            } else if(io_worker::request_i2c(true,nullptr,2)) pending_=false;
            return false;
        }
        if((io_phase_==4 || io_phase_==6 || io_phase_==8) && pending_) return false;
        int count;u8 response[2]{};
        if(!io_worker::take_i2c(count,response)) return false;
        const u8 phase=io_phase_;io_phase_=0;
        if(phase==9 || phase==11) {
            if(count==(phase==9?1:2)) { pending_=true;io_phase_=10;due_=now+16000; }
            else bios_sleep_.reply(now,-1,response);
            return false;
        }
        if(phase==10) {
            pending_=false;bios_sleep_.reply(now,count,response);return false;
        }
        if(phase==1) {
            if(count==1) { pending_=true;due_=now+16000; }
            else { online_=false;battery_.power_status=0;++errors_;due_=now+100000; }
            return false;
        }
        if(phase==3 || phase==5 || phase==7) {
            if(count==1) { pending_=true;io_phase_=phase+1;due_=now+16000; }
            else { record_battery_fault(phase,count,response,now);++battery_errors_;if(phase==3) battery_.clear_reading();else battery_.clear_power(); }
            return false;
        }
        if(phase==4) {
            pending_=false;
            if(count!=2 || !battery_.decode(response[0],response[1])) {record_battery_fault(phase,count,response,now);++battery_errors_;battery_.clear_reading();}
            else if((response[1]&127)==127) ++battery_unknown_reads_;
            battery_due_=now+20000000;return false;
        }
        if(phase==6) {
            pending_=false;
            if(count!=2) {record_battery_fault(phase,count,response,now);++battery_errors_;battery_.clear_power();}
            else battery_.decode_power(response[0],response[1]); // Old BIOS: unsupported, not an I2C error.
            power_due_=now+(battery_.power_supported()?1000000:20000000);return false;
        }
        if(phase==8) {
            pending_=false;
            // Older Southbridge echoes its previous payload for an unknown
            // register. Seed that payload with a version byte outside the
            // power tag range before discovering the optional register.
            if(count==2 && response[0]<=1 && (response[1]&BIOS_POWER_TAG_MASK)!=BIOS_POWER_TAG) {
                const u8 reg=BIOS_POWER_REG;
                if(!request_register(reg,5,now)) power_due_=now;
            } else {if(count!=2) {record_battery_fault(phase,count,response,now);++battery_errors_;}battery_.clear_power();}
            return false;
        }
        pending_=false;online_=count==2;
        if(!online_) { battery_.power_status=0;++errors_;due_=now+100000;return false; }
        event={response[0],response[1]};
        if(idle_ && !event.state) due_=now+64000;
        return event.state!=0;
    }
    if(online_ && !pending_) {
        const auto op=bios_sleep_.next(now);
        if(op!=BiosSleep::NONE) {
            const u8 message[2]={(u8)(BIOS_SLEEP_REG|(op==BiosSleep::PROBE?0:0x80)),
                (u8)(op==BiosSleep::ENTER?BIOS_SLEEP_ENTER:BIOS_SLEEP_LEAVE)};
            if(io_worker::request_i2c(false,message,op==BiosSleep::PROBE?1:2)) {
                selected_reg_=BIOS_SLEEP_REG;selected_at_=now;io_phase_=op==BiosSleep::PROBE?9:11;
            }
            return false;
        }
    }
    if(!idle_ && online_ && !pending_ && now>=battery_due_) {
        const u8 reg=0x0B;
        if(request_register(reg,3,now)) battery_due_=now+20000000;
        return false;
    }
    if(!idle_ && online_ && !pending_ && now>=power_due_) {
        const bool known=battery_.power_supported();const u8 reg=known?BIOS_POWER_REG:0x01;
        if(request_register(reg,known?5:7,now)) power_due_=now+20000000;
        return false;
    }
    if(now < due_) return false;
    diagnostics::Scope measure(diagnostics::Point::KEYBOARD);
    if(!pending_) {
        const u8 reg = 0x09;
        (void)request_register(reg,1,now);
        return false;
    }
    if(now-selected_at_>=900000) {
        if(request_register(selected_reg_,1,now)) {pending_=false;++selection_restarts_;}
    } else if(io_worker::request_i2c(true,nullptr,2)) io_phase_=2;
    return false;
}

void Keyboard::clock_changed() { io_worker::drain();i2c_set_baudrate(i2c1, 10000); }

void Keyboard::backlight(u8 lcd, u8 keys) {
    // Do not touch PMU shutdown, reset, SD or PSRAM registers.
    // The stock BIOS quantizes LCD PWM in steps of 16 and caps it at 240.
    lcd_backlight_ = write_backlight(0x05, lcd);
    key_backlight_ = write_backlight(0x0A, keys);
}

void Panel::init() {
    io_worker::drain();
    raster_pio.release();
    static_assert(Screen::WIDTH==lcd::WIDTH && Screen::HEIGHT==lcd::HEIGHT && Screen::BYTES==lcd::BYTES);
    if(!dma()) {
        dma_tx_=dma_claim_unused_channel(false);
        dma_rx_=dma_claim_unused_channel(false);
        if(!dma()) {
            if(dma_tx_>=0) dma_channel_unclaim((unsigned)dma_tx_);
            if(dma_rx_>=0) dma_channel_unclaim((unsigned)dma_rx_);
            dma_tx_=dma_rx_=-1;
        }
    }
    if(dma() && dma_control_<0) dma_control_=dma_claim_unused_channel(false);
    // ST7365P specifies >=66 ns per write clock (<=15.15 MHz).
    // 12.5 MHz has an 80 ns cycle at the stock 125 MHz system clock.
    applied_spi_request_=MK61_PICOCALC_LCD_SPI_HZ;
    spi_hz_ = spi_init(spi1, applied_spi_request_);
    color_spi_request_ = 0;
    gpio_set_function(PICO_DEFAULT_SPI_SCK_PIN, GPIO_FUNC_SPI);
    gpio_set_function(PICO_DEFAULT_SPI_TX_PIN, GPIO_FUNC_SPI);
    gpio_set_function(PICO_DEFAULT_SPI_RX_PIN, GPIO_FUNC_SPI);
    const unsigned control_pins[] = {CS, DC, RESET};
    for(unsigned pin : control_pins) {
        gpio_init(pin);
        gpio_set_dir(pin, GPIO_OUT);
        gpio_put(pin, 1);
    }
    gpio_put(RESET, 0);
    sleep_ms(10);
    gpio_put(RESET, 1);
    sleep_ms(200);
    command(0x01);
    sleep_ms(150);
    for(const auto& c : PANEL_INIT) command(c.op, c.data, c.count);
    command(0x11);
    sleep_ms(120);
    command(0x29);
    sleep_ms(120);
    valid_ = false;scroll_={};color_scroll_.reset();scroll_configured_=false;pending_scroll_rows_=0;
    frames_ = 0;
    full_frames_=0;
}

void Panel::sleep(bool enabled) {
    io_worker::drain();
    color_scroll_.fault();
    if(enabled) { command(0x28);command(0x10); }
    else { command(0x11);sleep_ms(120);command(0x29);valid_=false; }
}
bool Panel::flush(const Screen& screen) {
    if(io_worker::frames_suspended()) return false;
    if(color_active_) return false;
    if(io_worker::frame_pending()) return false;
    color_scroll_.reset();
    if(take_failure()) valid_=false;
    apply_clock();
    // The retained BASIC/APP image is usually identical. Avoid walking all
    // dirty tiles at every UI poll while a chess search is computing.
    const auto& theme=screen.color_theme();
    if(valid_ && previous_theme_.same(theme) && std::memcmp(previous_bytes(),screen.data(),Screen::BYTES)==0) return true;
    diagnostics::Scope measure(diagnostics::Point::LCD);
    const auto region=screen.scroll_region();
    bool force=!valid_;
    if(force || scroll_.region!=region) {
        force|=scroll_.offset!=0;scroll_={region,0};
    }
    const bool scroll_safe=region.valid() && theme.scroll_safe(region.top,region.height) &&
        previous_theme_.scroll_safe(region.top,region.height);
    if(!scroll_safe && scroll_.offset) {scroll_={region,0};force=true;}
    const int delta=force || !scroll_safe?0:lcd::Scroll::find(previous_bytes(),screen.data(),region);
    pending_scroll_rows_=delta<0?-delta:delta;
    if(delta) scroll_.rotate(previous_bytes(),delta);
    lcd::plan_shell(update_,previous_bytes(),screen.data(),previous_theme_,theme,force);
    if(!update_.count && !delta) {previous_theme_=theme;return true;}
    std::memcpy(previous_,screen.data(),Screen::BYTES);
    previous_theme_=theme;
    if(input_at_ && (!frame_input_at_ || input_at_<frame_input_at_)) frame_input_at_=input_at_;
    input_at_=0;
    valid_=io_worker::submit_frame(this,[](void* context) { ((Panel*)context)->transfer(); });
    return valid_;
}
u32 Panel::clock_request() const {
    return color_spi_request_?color_spi_request_:
        external_power_ && !auto_fast_failed_?24000000:MK61_PICOCALC_LCD_SPI_HZ;
}
bool Panel::clock_pending() const { return clock_request()!=applied_spi_request_; }
void Panel::apply_clock() {
    const u32 request=clock_request();
    if(request!=applied_spi_request_ && !io_worker::frame_pending()) {
        spi_hz_=spi_set_baudrate(spi1,request);applied_spi_request_=request;
    }
}
bool Panel::take_failure() {
    const bool failed=failed_.exchange(false,std::memory_order_acquire);
    if(failed && !color_spi_request_ && applied_spi_request_==24000000 && !auto_fast_failed_) {
        auto_fast_failed_=true;++clock_fallbacks_;
    }
    return failed;
}
void Panel::completed_input(u64 now) {
    if(!frame_input_at_) return;
    const u64 elapsed=now-frame_input_at_;
    if(elapsed<=UINT32_MAX) {
        response_us_.store((u32)elapsed,std::memory_order_relaxed);
        if(elapsed>response_max_us_.load(std::memory_order_relaxed))
            response_max_us_.store((u32)elapsed,std::memory_order_relaxed);
        responses_.fetch_add(1,std::memory_order_relaxed);
    }
    frame_input_at_=0;
}
bool Panel::color_history(ColorHistory& out) const {
    // The worker publishes each completed transfer before releasing its slot.
    // The reporting core owns submission of the next one.
    if(io_worker::frame_pending()) return false;
    out=color_history_;
    return true;
}
Panel::ColorChainTiming Panel::color_chain_timing() const {
    return {color_chain_bytes_.load(std::memory_order_relaxed),color_chain_setup_us_.load(std::memory_order_relaxed),
            color_chain_dma_us_.load(std::memory_order_relaxed),color_chain_pauses_.load(std::memory_order_relaxed),
            raster16_windows_.load(std::memory_order_relaxed),raster16_stalls_.load(std::memory_order_relaxed),
            raster16_prefills_.load(std::memory_order_relaxed)};
}
bool Panel::set_raster16(bool enable) {
    if(color_active_ || color_scroll_.open || io_worker::frame_pending()) return false;
    raster16_enabled_=enable;
    return true;
}
bool Panel::set_raster_wide(bool enable) {
    if(color_active_ || color_scroll_.open || io_worker::frame_pending()) return false;
    raster_wide_enabled_=enable;
    return true;
}
bool Panel::set_raster_pio(u32 hz,bool adaptive) {
    if(color_active_ || color_scroll_.open || io_worker::frame_pending() || !chained_dma()) return false;
    return raster_pio.select(hz,adaptive);
}
bool Panel::raster_pio_adaptive() const { return raster_pio.adaptive(); }
u32 Panel::raster_pio_slow() const { return raster_pio.slow(); }
u32 Panel::raster_pio_limited() const { return raster_pio.limited(); }
u32 Panel::raster_pio_changes() const { return raster_pio.changes(); }
u32 Panel::raster_pio_hz() const { return raster_pio.hz(); }
u32 Panel::raster_pio_windows() const { return raster_pio.windows(); }
u32 Panel::color_palette(const u16* colors) {
    if(!colors) return 0;
    if(io_worker::frame_pending()) return 2;
    if(std::memcmp(colors,color_palette_,sizeof(color_palette_))) {
        std::memcpy(color_palette_,colors,sizeof(color_palette_));palette_dirty_=true;
    }
    return 1;
}
u32 Panel::color_clock(u32 hz) {
    if(hz && hz!=12000000 && hz!=24000000) return 0;
    if(hz==color_spi_request_) { apply_clock();return spi_hz_; }
    // The previous frame belongs to core 1. Finish it before changing SPI;
    // the request never changes the shared peripheral or CPU clock.
    io_worker::drain();
    color_spi_request_=hz;
    apply_clock();
    return spi_hz_;
}
bool Panel::color_pages_settled() const {
    // Let scanout pick up DISPOFF or the first page configuration before
    // changing what it can expose. Only entry to page mode waits here.
    constexpr u32 settle_us=45000;
    return (u32)time_us_64()-pages_scan_changed_at_>=settle_us;
}
#if defined(PICO_ON_DEVICE) && defined(__GNUC__) && !defined(__clang__)
__attribute__((noinline,optimize("Os")))
#endif
void Panel::set_color_page_origin(unsigned page) {
    const unsigned start=color_page_offset(page);
    const u8 origin[]={(u8)(start>>8),(u8)start};
    command(0x37,origin,sizeof(origin));
    pages_origin_=page;
    if(!pages_display_on_) pages_scan_changed_at_=(u32)time_us_64();
}
#if defined(PICO_ON_DEVICE) && defined(__GNUC__) && !defined(__clang__)
__attribute__((noinline,optimize("Os")))
#endif
void Panel::prepare_color_pages() {
    // PTLAR gates physical rows. Put the first upload at the same GRAM rows
    // so it displays correctly even if scanout starts without scrolling.
    pages_first_=pages_write_;
    pages_base_=0;
    const unsigned top=pages_top_,bottom=top+pages_height_-1;
    const u8 area[]={(u8)(top>>8),(u8)top,(u8)(bottom>>8),(u8)bottom};
    const u8 full[]={0,0,1,0xe0,0,0};
    command(0x33,full,sizeof(full));
    command(0x30,area,sizeof(area));
    // Select the compensated polarity before enabling the partial window.
    command(0x20);
    command(0x12);
    set_color_page_origin(pages_first_);
    pages_configured_=true;
    scroll_={};scroll_configured_=false;
}
#if defined(PICO_ON_DEVICE) && defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("Os")))
#endif
void Panel::end_color_pages() {
    if(!pages_active_) return;
    if(pages_configured_) {
        // Restore the normal scan origin before the shell redraws. The panel
        // has 480 GRAM rows even though only 320 rows are physically visible.
        const u8 full[] = {0,0,1,0xe0,0,0},origin[] = {0,0};
        command(0x13);command(0x33,full,sizeof(full));command(0x37,origin,sizeof(origin));command(0x21);
        scroll_={};scroll_configured_=false;configured_region_={};configured_start_=0;
    }
    if(!pages_display_on_) command(0x29);
    pages_active_=pages_configured_=pages_selected_=false;
    pages_written_=0;color_active_=false;valid_=false;color_frames_[color_slot_]={};
}
bool Panel::queue_color(const mk61_service_color_frame& frame) {
    const auto& previous=color_frames_[color_slot_];
    // A fixed-origin strip transaction can submit a complete new window.
    // Dirty comparisons, page flips and border clears still wait for idle.
    if(!color_scroll_.open || scroll_.region!=lcd::Region{0,Screen::HEIGHT} || scroll_.offset ||
       frame.format!=(MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE) || frame.pixel_bytes>COLOR_SLOT_BYTES ||
       (previous.format&~MK61_COLOR_PRESERVE_OUTSIDE)!=MK61_COLOR_INDEX4 || previous.pixel_bytes>COLOR_SLOT_BYTES ||
       lcd::same_color_view(previous,frame) || failed_.load(std::memory_order_acquire) ||
       !io_worker::frame_slot_available()) return false;

    // Each queued job owns its pixels and palette until core 1 releases it.
    const unsigned slot=color_slot_^1u;
    lcd::copy_color(color_frames_[slot],frame,previous_bytes()+slot*COLOR_SLOT_BYTES);
    if(!io_worker::submit_frame(this,slot?transfer_color_slot<1>:transfer_color_slot<0>,true)) return false;
    color_slot_=slot;++queued_strips_;
    return true;
}
u32 Panel::color(u32 operation,const void* payload) {
    if(operation==MK61_COLOR_SCROLL_BEGIN) {
        if(pages_active_ || color_inverted_) return 0;
        if(!payload || !lcd::ColorScroll::accepts(*(const mk61_service_color_scroll*)payload)) return 0;
        if(io_worker::frames_suspended() || io_worker::frame_pending()) return 2;
        if(take_failure()) {color_scroll_.fault();color_frames_[color_slot_]={};}
        const unsigned result=color_scroll_.begin(scroll_,*(const mk61_service_color_scroll*)payload);
        if(result) {color_active_=true;valid_=false;}
        return result;
    }
    if(operation==MK61_COLOR_SCROLL_END) {
        if(payload) return 0;
        if(io_worker::frames_suspended() || io_worker::frame_pending()) return 2;
        if(take_failure()) {color_scroll_.fault();color_frames_[color_slot_]={};}
        if(!color_scroll_.ready()) return 0;
        if(!io_worker::submit_frame(this,[](void* context) {((Panel*)context)->transfer_color_scroll();})) return 2;
        color_scroll_.committed();return 1;
    }
    if(operation==MK61_COLOR_SPI_HZ) {
        if(!payload) return 0;
        u32 hz;std::memcpy(&hz,payload,sizeof(hz));
        return color_clock(hz);
    }
    if(operation==MK61_COLOR_PALETTE64) return color_palette((const u16*)payload);
    if(operation==MK61_COLOR_AVAILABLE) return 1;
    if(operation==MK61_COLOR_FORMATS) return (2u<<MK61_COLOR_RGB565)-1;
    if(operation==MK61_COLOR_PAGES_BEGIN_V2) {
        if(!payload || pages_active_ || color_active_ || color_scroll_.open || color_inverted_) return 0;
        mk61_service_color_pages r;std::memcpy(&r,payload,sizeof(r));
        if(!r.height || r.height>240 || r.top>Screen::HEIGHT-r.height) return 0;
        if(io_worker::frames_suspended() || io_worker::frame_pending()) return 2;
        if(failed_.load(std::memory_order_acquire)) return 0;
        // The first frame uses the compensating palette. Hide scanout
        // before changing polarity or writing anything into GRAM.
        command(0x28);
        pages_top_=r.top;pages_height_=r.height;pages_active_=true;pages_configured_=pages_selected_=false;
        pages_display_on_=false;pages_scan_changed_at_=(u32)time_us_64();
        spare_page_=2;spare_rows_=late_rows_=0;spare_write_=page_rebased_=false;
        pages_written_=0;color_active_=true;valid_=false;color_frames_[color_slot_]={};
        return 1;
    }
    if(operation==MK61_COLOR_PAGE_SPARE || operation==MK61_COLOR_PAGE_REBASE) {
        if(!payload || !pages_active_ || !pages_display_on_ ||
           !spare_height() || spare_height()>=pages_height_) return 0;
        u32 page;std::memcpy(&page,payload,sizeof(page));
        if(page>1 || (!page_rebased_ && spare_page_<2 && page!=spare_page_)) return 0;
        if(io_worker::frames_suspended() || io_worker::frame_pending()) return 2;
        if(failed_.load(std::memory_order_acquire) || pages_written_!=3) return 0;
        if(operation==MK61_COLOR_PAGE_REBASE) {
            if(page_rebased_ || page!=spare_page_ || page==pages_origin_ || spare_rows_!=spare_height()) return 0;
            // Move only the hidden page. The old first page becomes second
            // and vice versa, leaving the next free strip on the other side.
            pages_base_=page==pages_first_?page_row(pages_height_):spare_origin();
            pages_first_^=1u;
            page_rebased_=true;
            pages_written_&=~(1u<<page);
        } else if(page_rebased_) {
            // Both pages are complete and the previous DMA has retired.
            spare_rows_=late_rows_=0;
            page_rebased_=false;
        }
        spare_page_=page;pages_write_=page;pages_selected_=true;pages_snapshot_=2;
        spare_write_=operation==MK61_COLOR_PAGE_SPARE;
        return spare_write_?(page==pages_first_?3:4):1;
    }
    if(operation==MK61_COLOR_PAGE_SELECT || operation==MK61_COLOR_PAGE_SHOW) {
        if(!payload || !pages_active_ || color_inverted_) return 0;
        u32 page;std::memcpy(&page,payload,sizeof(page));if(page>1) return 0;
        if(io_worker::frames_suspended() || io_worker::frame_pending()) return 2;
        if(failed_.load(std::memory_order_acquire)) return 0;
        if(operation==MK61_COLOR_PAGE_SELECT) {if(spare_write_) pages_snapshot_=2;spare_write_=false;pages_write_=page;pages_selected_=true;return 1;}
        if(!pages_configured_ || !(pages_written_&(1u<<page))) return 0;
        if(pages_origin_!=page) set_color_page_origin(page);
        if(!pages_display_on_) {
            if(!color_pages_settled()) return 2;
            command(0x29);
            pages_display_on_=true;
        }
        return 1;
    }
    if(operation==MK61_COLOR_PAGES_END) {
        if(payload || !pages_active_) return 0;
        if(io_worker::frames_suspended() || io_worker::frame_pending()) return 2;
        end_color_pages();return 1;
    }
    if(operation==MK61_COLOR_INVERT) {
        if(!payload) return 0;
        u32 inverted;std::memcpy(&inverted,payload,sizeof(inverted));
        if(inverted>1 || !color_active_ || color_scroll_.open || (pages_active_ && inverted)) return 0;
        if(io_worker::frames_suspended() || io_worker::frame_pending()) return 2;
        if(failed_.load(std::memory_order_acquire)) return 0;
        if((bool)inverted!=color_inverted_) {
            // Native setup uses INVON (0x21). INVOFF reverses the displayed
            // colors without modifying GRAM, including the unused margins.
            command(inverted?0x20:0x21);
            color_inverted_=inverted;
        }
        return 1;
    }
    if(operation==MK61_COLOR_END) {
        if(color_active_) {
            io_worker::drain();
            raster_pio.release();
            if(pages_active_) end_color_pages();
            if(color_inverted_) {command(0x21);color_inverted_=false;}
            // An aborted transaction has not published its target origin.
            if(color_scroll_.open) scroll_=scroll_configured_?
                lcd::Scroll{configured_region_,unsigned(configured_start_)-configured_region_.top}:lcd::Scroll{};
            color_scroll_.reset();color_active_=false;valid_=false;color_frames_[color_slot_]={};
        }
        if(color_spi_request_) (void)color_clock(0);
        else apply_clock();
        return 1;
    }
    if(operation!=MK61_COLOR_PRESENT || !payload || color_inverted_) return 0;
    const auto* frame=(const mk61_service_color_frame*)payload;
    if(!lcd::valid_color(*frame)) return 0;
    if(pages_active_ && (!pages_selected_ || frame->format!=(MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE) ||
       frame->y<pages_top_ || frame->y+frame->height>pages_top_+pages_height_)) return 0;
    if(io_worker::frames_suspended()) return 2;
    if(io_worker::frame_pending()) return queue_color(*frame)?1:2;
    if(pages_active_ && !pages_configured_) {
        if(!color_pages_settled()) return 2;
        prepare_color_pages();
    }
    // Pending jobs own their origin. Count only accepted, full-width rows.
    const bool late=pages_active_ && page_rebased_ && pages_write_==spare_page_ &&
        late_rows_<pages_height_-spare_height();
    const bool early=pages_active_ && spare_write_;
    if(pages_active_ && spare_page_<2 && failed_.load(std::memory_order_acquire)) return 0;
    if(early || late) {
        const unsigned room=early?spare_height()-spare_rows_:pages_height_-spare_height()-late_rows_;
        const unsigned start=early?(spare_page_==pages_first_?0:pages_height_-spare_height())+spare_rows_:
            (spare_page_==pages_first_?0:spare_height())+late_rows_;
        if(frame->x || frame->width!=Screen::WIDTH || frame->y!=pages_top_+start || frame->height>room) return 0;
    }
    const bool failed=take_failure();
    if(failed) color_scroll_.fault();
    if(!color_scroll_.open) color_scroll_.valid=false;
    apply_clock();
    mk61_service_color_frame page_frame;
    if(pages_active_) {
        page_frame=*frame;
        for(auto& color:page_frame.palette) color^=0xffffu;
        // Both snapshots use the same palette representation for dirty checks.
        frame=&page_frame;
    }
    const auto& previous=color_frames_[color_slot_];
    const bool geometry=early || late || !color_active_ || failed || (pages_active_ && pages_snapshot_!=pages_write_) ||
        !lcd::same_color_view(previous,*frame);
    const bool force=geometry || ((frame->format&~MK61_COLOR_PRESERVE_OUTSIDE)==MK61_COLOR_TILE8 && palette_dirty_);
    color_clear_=!(frame->format&MK61_COLOR_PRESERVE_OUTSIDE) && (geometry || previous.background!=frame->background);
    lcd::plan_color(update_,previous,*frame,force);
    if(!update_.count && !color_clear_) return 1;
    color_slot_=0;
    lcd::copy_color(color_frames_[0],*frame,previous_bytes());
    if(pages_active_) {
        pages_snapshot_=pages_write_;
        transfer_origin_=early?spare_origin():color_page_offset(pages_write_);
    }
    palette_dirty_=false;
    color_active_=true;valid_=false;
    if(!io_worker::submit_frame(this,[](void* context) {
        auto* panel=(Panel*)context;panel->transfer_color(panel->color_frames_[0]);
    })) {
        failed_.store(true,std::memory_order_release);return 2;
    }
    if(early) spare_rows_+=frame->height;
    if(late) late_rows_+=frame->height;
    if(pages_active_ && !early && (!late || late_rows_==pages_height_-spare_height())) pages_written_|=1u<<pages_write_;
    return 1;
}
void Panel::configure_dma(bool chain) {
    io_worker::FrameDeadlineScope frame_trace(WorkerDeadlineTrace::LCD_CONTROL);
    const bool use_chain=chain && chained_dma();
    if(!dma_irq_ready_ || dma_chain_configured_!=use_chain) {
        // Transfer runs on core 1, independently of the core which claimed
        // the channels during panel initialization.
        dma_support::enable_irq((unsigned)dma_tx_);dma_support::enable_irq((unsigned)dma_rx_);
        auto tx=dma_channel_get_default_config((unsigned)dma_tx_);
        channel_config_set_transfer_data_size(&tx,DMA_SIZE_16);
        channel_config_set_dreq(&tx,raster_pio.active()?raster_pio.dreq(true):spi_get_dreq(spi1,true));
        channel_config_set_read_increment(&tx,true);
        channel_config_set_write_increment(&tx,false);
        if(use_chain) {
            channel_config_set_chain_to(&tx,(unsigned)dma_control_);
            channel_config_set_irq_quiet(&tx,true);
        }
        auto rx=dma_channel_get_default_config((unsigned)dma_rx_);
        channel_config_set_transfer_data_size(&rx,DMA_SIZE_16);
        channel_config_set_dreq(&rx,raster_pio.active()?raster_pio.dreq(false):spi_get_dreq(spi1,false));
        channel_config_set_read_increment(&rx,false);
        channel_config_set_write_increment(&rx,false);
        // SPI is full duplex. Drain every received word too, so RX cannot
        // retain data between DMA windows and ordinary controller commands.
        const auto* source=raster_pio.active()?raster_pio.rx_fifo():&spi_get_hw(spi1)->dr;
        auto* target=raster_pio.active()?raster_pio.tx_fifo():&spi_get_hw(spi1)->dr;
        dma_channel_configure((unsigned)dma_rx_,&rx,&discard_,source,0,false);
        dma_channel_configure((unsigned)dma_tx_,&tx,target,nullptr,0,false);
        dma_irq_ready_=true;
        dma_chain_configured_=use_chain;
    }
}
void Panel::start_scanline(const u16* pixels,unsigned count) {
    if(!dma()) { spi_write16_blocking(spi1,pixels,count);return; }
    configure_dma(false);
    dma_channel_set_read_addr((unsigned)dma_tx_,pixels,false);
    dma_channel_set_trans_count((unsigned)dma_rx_,count,false);
    dma_channel_set_trans_count((unsigned)dma_tx_,count,false);
    dma_start_channel_mask((1U<<dma_tx_) | (1U<<dma_rx_));
}
void Panel::abort_dma() {
    lcd::wide_refill.disarm();
    chain_prestarted_=false;
    prefilled_frame_=nullptr;prefilled_blocks_=0;
    // Stop the control channel first: an in-flight chain must not restart a
    // data channel after its abort. Disable both before draining transactions.
    if(dma_control_>=0) {
        hw_clear_bits(&dma_hw->ch[dma_control_].ctrl_trig,DMA_CH0_CTRL_TRIG_EN_BITS);
        hw_clear_bits(&dma_hw->ch[dma_tx_].ctrl_trig,DMA_CH0_CTRL_TRIG_EN_BITS);
        dma_channel_abort((unsigned)dma_control_);
    }
    dma_channel_abort((unsigned)dma_tx_);dma_channel_abort((unsigned)dma_rx_);
    dma_irq_ready_=false;
}
const mk61_service_color_frame* Panel::following_color_strip(const mk61_service_color_frame& current) const {
    const auto job=io_worker::following_frame(this);
    const mk61_service_color_frame* const next=job==transfer_color_slot<0>?&color_frames_[0]:
        job==transfer_color_slot<1>?&color_frames_[1]:nullptr;
    if(!next || next->x!=current.x || next->width!=current.width || next->y!=current.y+current.height ||
       std::memcmp(next->palette,current.palette,sizeof(current.palette))) return nullptr;
    // The IRQ ring and complete chains use different descriptor layouts.
    // Keep an eight-row window separate from shorter clears and taller Wide jobs.
    if(current.width!=Screen::WIDTH || (raster_wide_enabled_ && (current.height==8 || next->height==8))) {
        if(next->height!=current.height || next->pixels==current.pixels ||
           !raster_window(*next,{next->x,next->y,next->width,next->height})) return nullptr;
    }
    return next;
}
bool Panel::prefill_queued_color(const mk61_service_color_frame& current,u16* pixels,unsigned buffer,unsigned block) {
    const auto* next=following_color_strip(current);
    if(!next || next->height<=2*lcd::STRIP_ROWS) return false;

    // Both snapshots remain owned by the queue. The palette lookup still
    // corresponds to the current strip and the next strip has the same palette.
    io_worker::FrameDeadlineScope frame_trace(WorkerDeadlineTrace::LCD_PREPARE);
    const lcd::Rect rect{next->x,next->y,next->width,next->height};
    for(unsigned row=0;row<lcd::STRIP_ROWS;++row)
        index4_pairs_.line(*next,rect,block*lcd::STRIP_ROWS+row,pixels+row*Screen::WIDTH);
    if(!block) {prefilled_frame_=next;prefilled_buffer_=(u8)buffer;}
    prefilled_blocks_=(u8)(block+1);
    return true;
}
u16* Panel::chain_buffer(unsigned slot) {
    if(slot==0) return scanlines;
    if(slot==1) return chained_scanlines;
    return previous_+Screen::BYTES/sizeof(u16)-lcd::STRIP_ROWS*Screen::WIDTH;
}
unsigned Panel::publish_prefilled(unsigned count) {
    unsigned slot=prefilled_buffer_;
    for(unsigned i=0;i<count;++i) {
        stream_.segments[i]={lcd::STRIP_ROWS*Screen::WIDTH,(uintptr_t)chain_buffer(slot)};
        slot=(slot+1)%3;
    }
    return slot;
}
// Only complete, owned INDEX4 snapshots leave predictable space behind their
// packed pixels. Preserve both inputs for CRC, damage comparison and retry.
bool Panel::raster_window(const mk61_service_color_frame& f,const lcd::Rect& rect) const {
    const bool centered=f.width==256 && f.height==16 && f.x==32 && f.pixel_bytes==2048;
    const bool wide=raster_wide_enabled_ && f.width==320 && f.height==8 && !f.x && f.pixel_bytes==1280;
    return (centered || wide) && rect.x==f.x && rect.y==f.y && rect.width==f.width && rect.height==f.height &&
           lcd::Index4Pairs::supports(f.format) && color_scroll_.open && !scroll_.offset &&
           scroll_.region==lcd::Region{0,Screen::HEIGHT} && update_.count==1 &&
           (f.pixels==(const u8*)previous_ || f.pixels==(const u8*)previous_+COLOR_SLOT_BYTES);
}
void Panel::prepare_raster_chain(const mk61_service_color_frame& f,lcd::Segment* blocks) {
    io_worker::FrameDeadlineScope frame_trace(WorkerDeadlineTrace::LCD_PREPARE);
    const unsigned slot=f.pixels==previous_bytes()?0:1;
    auto* const local=previous_bytes()+slot*COLOR_SLOT_BYTES;
    if(f.width==Screen::WIDTH) {
        // Each Wide slot owns a different two-row head and all six tail
        // rows. The other slot is reusable as soon as the FIFO publishes it.
        constexpr unsigned width=320,packed=width*8/2,head=2*width,tail=6*width;
        static_assert(head*sizeof(u16)<=sizeof(scanlines) && sizeof(scanlines)==sizeof(chained_scanlines));
        static_assert(packed+tail*sizeof(u16)<=COLOR_SLOT_BYTES);
        auto* const first=slot?chained_scanlines:scanlines;
        auto* const last=reinterpret_cast<u16*>(local+packed);
        blocks[0]={head,(uintptr_t)first};
        blocks[1]={tail,(uintptr_t)last};
        index4_pairs_.expand_raster(f.pixels,first,head/2);
        index4_pairs_.expand_raster(f.pixels+head/2,last,tail/2);
        return;
    }
    constexpr unsigned width=256,packed=width*16/2;
    static_assert(3*width*sizeof(u16)<=sizeof(scanlines) && sizeof(scanlines)==sizeof(chained_scanlines));
    static_assert(2*COLOR_SLOT_BYTES+4*width*sizeof(u16)<=sizeof(previous_));
    static_assert(packed+6*width*sizeof(u16)<=COLOR_SLOT_BYTES);
    // The last six rows are local to this slot. Once they are on the wire,
    // all three shared buffers can be reused by the next queued window.
    blocks[0]={3*width,(uintptr_t)scanlines};
    blocks[1]={3*width,(uintptr_t)chained_scanlines};
    blocks[2]={4*width,(uintptr_t)(previous_bytes()+2*COLOR_SLOT_BYTES)};
    blocks[3]={6*width,(uintptr_t)(local+packed)};
    const u8* src=f.pixels;
    for(unsigned i=0;i<4;++i) {
        const auto& segment=blocks[i];
        const unsigned pairs=segment.count/2;
        index4_pairs_.expand_raster(src,reinterpret_cast<u16*>(segment.source),pairs);
        src+=pairs;
        // The current strip is fully owned. All four descriptors of
        // the successor remain private until its expansion completes.
        if(i==1 && raster_pio.active()) io_worker::service();
    }
}
void Panel::publish_raster_chain(const mk61_service_color_frame& f) {
    static_assert(lcd::Stream::CAPACITY>=9);
    stream_.count=f.width==Screen::WIDTH?2:4;
    if(prefilled_frame_==&f)
        std::memcpy(stream_.segments,stream_.segments+5,stream_.count*sizeof(lcd::Segment));
    else prepare_raster_chain(f,stream_.segments);
    stream_.segments[stream_.count]={};
}
u32 Panel::start_chain_dma(unsigned total,bool timed,const mk61_service_color_frame* wide,unsigned next_slot) {
    auto control=dma_channel_get_default_config((unsigned)dma_control_);
    channel_config_set_transfer_data_size(&control,DMA_SIZE_32);
    channel_config_set_read_increment(&control,true);
    channel_config_set_write_increment(&control,true);
    channel_config_set_ring(&control,true,3); // AL3 count, then read-address trigger.
    dma_support::enable_irq((unsigned)dma_control_);
    // Control completion signals that the previous strip is free. Pixel DMA
    // uses quiet IRQs: its null trigger still wakes a producer after a stall.
    dma_channel_configure((unsigned)dma_control_,&control,
        &dma_hw->ch[dma_tx_].al3_transfer_count,stream_.segments,2,false);
    // PIO pushes one completion token per strip. SPI receives one word
    // per pixel. In both cases RX retires only after the final wire edge.
    if(raster_pio.active())
        raster_pio.arm(total,prefilled_frame_!=nullptr,raster_pio.adaptive() && m3_audio::raster_pressure());
    dma_channel_set_trans_count((unsigned)dma_rx_,raster_pio.active()?1:total,false);__dmb();
    if(wide) lcd::wide_refill.arm(dma_tx_,dma_control_,stream_,next_slot,*wide,index4_pairs_,
                                  chain_buffer(0),chain_buffer(1),chain_buffer(2));
    const u32 dma_started=timed?time_us_32():0;
    dma_start_channel_mask((1U<<dma_rx_) | (1U<<dma_control_));
    if(raster_pio.active()) raster_pio.launch();
    return dma_started;
}
void Panel::start_queued_chain() {
    // The current strip has retired, SPI is still in pixel mode and the
    // worker FIFO owns the successor. Wide has two RGB565 blocks ready,
    // Raster 16C has all four.
    if(!window_continues_ || !prefilled_frame_ || get_core_num()!=1) return;
    const auto& f=*prefilled_frame_;
    if(prefilled_blocks_!=(f.width==Screen::WIDTH?2:4)) return;
    const lcd::Rect rect{f.x,f.y,f.width,f.height};
    const u32 setup=time_us_32();
    unsigned free_slot=0;
    const bool ring=f.width==Screen::WIDTH && !(raster_wide_enabled_ && f.height==8);
    if(ring) {
        stream_.reset(rect);
        free_slot=publish_prefilled(prefilled_blocks_);
    } else publish_raster_chain(f);
    auto& irq=lcd::wide_refill;
    irq.started_us=start_chain_dma(f.width*f.height,true,ring?&f:nullptr,free_slot);
    irq.setup_us=irq.started_us-setup;
    chain_prestarted_=true;
}
bool Panel::transfer_raster_chain(const mk61_service_color_frame& f,u32& pauses) {
    io_worker::FrameDeadlineScope frame_trace(WorkerDeadlineTrace::LCD_WAIT);
    auto& timer=lcd::wide_refill;
    if(!chain_prestarted_) {
        const u32 setup=time_us_32();
        configure_dma();
        publish_raster_chain(f);
        timer.started_us=start_chain_dma(f.width*f.height,true,nullptr,0);
        timer.setup_us=timer.started_us-setup;
    }
    chain_prestarted_=false;prefilled_frame_=nullptr;prefilled_blocks_=0;
    const u64 limit=time_us_64()+1000000;
    const bool pair=!color_clear_ && (f.format&MK61_COLOR_PRESERVE_OUTSIDE);
    {
        io_worker::FrameDeadlineScope trace(WorkerDeadlineTrace::LCD_CRC);
        strip_crc_=dma_support::crc32(f.pixels,f.pixel_bytes,[] {io_worker::service();});
        strip_crc_ready_=true;
    }
    const auto loaded=[&] {
        return (dma_hw->ch[dma_control_].read_addr-(uintptr_t)stream_.segments)/sizeof(lcd::Segment);
    };
    while(dma_channel_is_busy((unsigned)dma_rx_) || dma_channel_is_busy((unsigned)dma_tx_) ||
          dma_channel_is_busy((unsigned)dma_control_) || loaded()!=stream_.count+1) {
        if(time_us_64()>=limit) { abort_dma();return false; }
        // A quiet null before the terminator is a real stop. Only resume
        // at a verified descriptor boundary after the SPI FIFO has drained.
        if(!raster_pio.active() && !dma_channel_is_busy((unsigned)dma_control_) && !dma_channel_is_busy((unsigned)dma_tx_) &&
           !spi_is_busy(spi1) && !spi_is_readable(spi1)) {
            __dmb();
            const unsigned left=dma_hw->ch[dma_rx_].transfer_count;
            const unsigned cursor=loaded();
            if(left && cursor && cursor<=stream_.count) {
                unsigned expected=0;
                for(unsigned i=cursor-1;i<stream_.count;++i) expected+=stream_.segments[i].count;
                if(expected==left) {
                    ++pauses;
                    dma_channel_set_read_addr((unsigned)dma_control_,stream_.segments+cursor-1,true);
                }
            }
        }
        const bool wide=f.width==Screen::WIDTH;
        if(pair && !prefilled_frame_ && (wide || loaded()==4) && !dma_channel_is_busy((unsigned)dma_control_) &&
           dma_channel_is_busy((unsigned)dma_tx_)) {
            if(const auto* next=following_color_strip(f)) {
                // Leave the active descriptors and null terminator untouched.
                prepare_raster_chain(*next,stream_.segments+5);
                prefilled_frame_=next;prefilled_blocks_=stream_.count;
                auto& prefills=wide?wide8_prefills_:raster16_prefills_;
                prefills.store(prefills.load(std::memory_order_relaxed)+1,std::memory_order_relaxed);
            }
        }
        io_worker::wait_for_progress();
    }
    if(raster_pio.active()) {
        if(!raster_pio.finish()) ++pauses;
    } else while(spi_is_busy(spi1)) tight_loop_contents();
    return true;
}
bool Panel::transfer_chain(const lcd::Rect& rect,u32& pauses,const mk61_service_color_frame* frame) {
    io_worker::FrameDeadlineScope frame_trace(WorkerDeadlineTrace::LCD_WAIT);
    static_assert(sizeof(lcd::Segment)==2*sizeof(u32));
    // Small dirty windows keep the scalar path and its existing service cadence.
    const bool indexed_pairs=frame && lcd::Index4Pairs::supports(frame->format) &&
        (pages_active_ || rect.width>=lcd::Index4Pairs::pixels_per_step);
    const bool full_indexed_strip=indexed_pairs && rect.width==Screen::WIDTH &&
        frame->pixel_bytes<=COLOR_SLOT_BYTES && color_scroll_.open && !scroll_.offset;
    const bool timed=full_indexed_strip || (frame && raster_window(*frame,rect));
    const u32 setup_started=timed?time_us_32():0;
    const u32 initial_pauses=pauses;
    const bool prestarted=chain_prestarted_;
    chain_prestarted_=false;
    if(!prestarted) {configure_dma();stream_.reset(rect);}
    // Both packed slots leave room for a third RGB565 DMA buffer at the tail.
    static_assert(2*COLOR_SLOT_BYTES+sizeof(scanlines)<=sizeof(previous_));
    const unsigned depth=indexed_pairs && stream_.count>2 &&
        size_t(frame->pixels-previous_bytes())+frame->pixel_bytes+frame->tile_bytes<=sizeof(previous_)-sizeof(scanlines)?3:2;
    const bool keep_ahead=full_indexed_strip && depth==3;
    const bool whole_strip=full_indexed_strip && depth==3 && update_.count==1 && !color_clear_ &&
        rect.y==frame->y && rect.height==frame->height;
    const bool irq_refill=whole_strip && get_core_num()==1 &&
        frame->format==(MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE);
    const bool use_prefill=whole_strip && prefilled_frame_==frame;
    const unsigned saved_blocks=use_prefill?prefilled_blocks_:0;
    if(prestarted && (!irq_refill || saved_blocks!=2)) {abort_dma();return false;}
    unsigned slot=0;
    if(prestarted) slot=(prefilled_buffer_+saved_blocks)%3;
    else if(use_prefill) slot=publish_prefilled(saved_blocks);
    prefilled_frame_=nullptr;prefilled_blocks_=0;
    const auto service=[] { io_worker::service(); };
    const auto descriptor=[&](unsigned index) {
    io_worker::FrameDeadlineScope frame_trace(WorkerDeadlineTrace::LCD_PREPARE);
        const auto next=lcd::Stream::prepare(rect,index,chain_buffer(slot),
            [&](unsigned row,u16* out) {
                if(full_indexed_strip) {
                    index4_pairs_.line(*frame,rect,row,out);
                    if(!keep_ahead) service();
                } else if(indexed_pairs) index4_pairs_.line(*frame,rect,row,out,service);
                else if(frame) {
                    lcd::color_scanline(*frame,rect,row,out,color_palette_,service);
                    // Unlike the paired path, a short scalar row may finish
                    // without reaching a transport service point.
                    service();
                }
                else lcd::shell_scanline(previous_bytes(),rect,row,previous_theme_,out);
            });
        if(++slot==depth) slot=0;
        // Count first, trigger address last; a DMA race can only cause a
        // harmless null/zero-count stop, subsequently resumed at the wire cursor.
        stream_.segments[index].count=next.count;__dmb();
        stream_.segments[index].source=next.source;__dmb();
    };
    // Keep two blocks ready at kickoff. In a wide strip, publish each new
    // block before servicing I/O. An M3 transport step can take longer than
    // a block on the wire. Once all free buffers are filled, the normal
    // DMA wait services audio and I2C while the prepared blocks transmit.
    unsigned prepared=saved_blocks;
    while(prepared<2 && prepared<stream_.count) descriptor(prepared++);
    const unsigned total=rect.width*rect.height;
    const u32 dma_started=prestarted?lcd::wide_refill.started_us:
        start_chain_dma(total,timed,irq_refill?frame:nullptr,slot);
    const u32 setup_us=prestarted?lcd::wide_refill.setup_us:dma_started-setup_started;
    const u64 limit=time_us_64()+1000000;
    const auto loaded=[&] {
        return (dma_hw->ch[dma_control_].read_addr-(uintptr_t)stream_.segments)/sizeof(lcd::Segment);
    };
    const auto resume=[&] {
        if(dma_channel_is_busy((unsigned)dma_control_) || dma_channel_is_busy((unsigned)dma_tx_) ||
           spi_is_busy(spi1) || spi_is_readable(spi1)) return;
        __dmb();
        const unsigned pixels=total-dma_hw->ch[dma_rx_].transfer_count;
        const unsigned next=lcd::Stream::next(pixels,rect.width);
        if(next<prepared && loaded()>=next+1) {
            // A null trigger has stopped this descriptor. Rewind only after
            // the previous SPI/RX data is drained, so no strip is duplicated.
            dma_channel_set_read_addr((unsigned)dma_control_,stream_.segments+next,true);++pauses;
        }
    };
    if(irq_refill) {
        // IRQ owns the ring until publication completes or a quiet null
        // trigger hands the remaining blocks back to the worker.
        auto& irq=lcd::wide_refill;
        while(irq.mask.load(std::memory_order_acquire)) {
            if(time_us_64()>=limit) { abort_dma();return false; }
            io_worker::wait_for_progress();
        }
        prepared=irq.published;
        slot=irq.slot;
    }
    while(prepared<stream_.count) {
        // A slot is reusable once DMA has loaded the descriptor that follows
        // its previous contents. The third slot starts free while DMA runs.
        if(loaded()+depth-2>=prepared) {
            descriptor(prepared++);resume();
        } else {
            resume();
            if(time_us_64()>=limit) { abort_dma();return false; }
            io_worker::wait_for_progress();
        }
        if(!keep_ahead) service();
    }
    // The compressed snapshot is owned until this job returns. Every pixel
    // descriptor is published, so the CRC can run alongside the DMA tail.
    // Publish it only after the SPI transfer succeeds.
    if(whole_strip && dma_channel_is_busy((unsigned)dma_tx_)) {
        io_worker::FrameDeadlineScope crc_trace(WorkerDeadlineTrace::LCD_CRC);
        strip_crc_=dma_support::crc32(frame->pixels,frame->pixel_bytes+frame->tile_bytes,service);
        strip_crc_ready_=true;
    }
    const unsigned prefill_limit=whole_strip?2:0;
    while(dma_channel_is_busy((unsigned)dma_rx_) || dma_channel_is_busy((unsigned)dma_tx_) ||
          dma_channel_is_busy((unsigned)dma_control_) || loaded()!=stream_.count+1) {
        resume();
        if(time_us_64()>=limit) { abort_dma();return false; }
        // Continue the ring across the boundary. Each block of the next
        // window needs its own released slot, including the second block.
        if(prefilled_blocks_<prefill_limit && loaded()+depth-2>=prepared+prefilled_blocks_ &&
           dma_channel_is_busy((unsigned)dma_tx_) &&
           prefill_queued_color(*frame,chain_buffer(slot),slot,prefilled_blocks_)) {
            slot=(slot+1)%3;
            continue;
        }
        io_worker::wait_for_progress();
    }
    while(spi_is_busy(spi1)) tight_loop_contents();
    if(timed) {
        const u32 dma_us=time_us_32()-dma_started;
        // Only core 1 writes these totals. Core 0 samples them for status.
        const auto add=[](std::atomic<u32>& sum,u32 value) {
            sum.store(sum.load(std::memory_order_relaxed)+value,std::memory_order_relaxed);
        };
        add(color_chain_bytes_,total*2);add(color_chain_setup_us_,setup_us);
        add(color_chain_dma_us_,dma_us);add(color_chain_pauses_,pauses-initial_pauses);
    }
    return true;
}
bool Panel::finish_scanline(bool service_io) {
    io_worker::FrameDeadlineScope frame_trace(WorkerDeadlineTrace::LCD_WAIT);
    if(!dma()) return true;
    if(!dma_support::wait((unsigned)dma_tx_,dma_rx_,service_io?io_worker::wait_for_progress:nullptr)) return false;
    while(spi_is_busy(spi1)) tight_loop_contents();
    return true;
}
bool Panel::transfer_fill(u16 color,unsigned width,unsigned height) {
    io_worker::FrameDeadlineScope frame_trace(WorkerDeadlineTrace::LCD_WAIT);
    if(!dma()) {
        for(unsigned x=0;x<width;++x) scanlines[x]=color;
        for(unsigned row=0;row<height;++row) {
            start_scanline(scanlines,width);io_worker::service();
        }
        return true;
    }
    configure_dma(false);
    auto tx=dma_channel_get_default_config((unsigned)dma_tx_);
    channel_config_set_transfer_data_size(&tx,DMA_SIZE_16);
    channel_config_set_dreq(&tx,spi_get_dreq(spi1,true));
    channel_config_set_read_increment(&tx,false);
    channel_config_set_write_increment(&tx,false);
    // The constant remains alive until both DMA channels and SPI drain.
    // Invalidate cached configuration: the next image must increment reads.
    dma_channel_configure((unsigned)dma_tx_,&tx,&spi_get_hw(spi1)->dr,&color,width*height,false);
    dma_irq_ready_=false;
    dma_channel_set_trans_count((unsigned)dma_rx_,width*height,false);
    dma_start_channel_mask((1U<<dma_tx_) | (1U<<dma_rx_));
    const u64 limit=time_us_64()+1000000;
    while(dma_channel_is_busy((unsigned)dma_tx_) || dma_channel_is_busy((unsigned)dma_rx_)) {
        if(time_us_64()>=limit) { abort_dma();return false; }
        io_worker::wait_for_progress();
    }
    return finish_scanline();
}
void Panel::transfer() {
    const u64 start=time_us_64();
    u32 strips=0,pauses=0,windows=0;
    const bool manage_scroll=scroll_configured_ || pending_scroll_rows_;
    const lcd::Region physical=scroll_.region.valid()?scroll_.region:lcd::Region{0,lcd::HEIGHT};
    const unsigned start_row=physical.top+(scroll_.region.valid()?scroll_.offset:0);
    const bool redefine=manage_scroll && (!scroll_configured_ || configured_region_!=physical);
    if(redefine) {
        // VSCRDEF includes the hidden rows below the 320-line panel.
        const unsigned bottom=GRAM_ROWS-physical.top-physical.height;
        const u8 definition[]={(u8)(physical.top>>8),(u8)physical.top,(u8)(physical.height>>8),(u8)physical.height,(u8)(bottom>>8),(u8)bottom};
        command(0x33,definition,sizeof(definition));
        // A failed transfer may retry after the UI changes the scroll region.
        // Cache the definition already sent; the origin awaits VSCSAD below.
        scroll_configured_=true;
        configured_region_=physical;configured_start_=lcd::HEIGHT;
    }
    for(unsigned index=0;index<update_.count;++index) {
      const auto& area=update_.rectangles[index];
      for(unsigned first=0;first<area.height;) {
        const unsigned count=scroll_.run(area.y+first,area.height-first);
        const lcd::Rect rect{area.x,(u16)(area.y+first),area.width,(u16)count};
        const unsigned physical_y=scroll_.map(rect.y);
        const unsigned right=rect.x+rect.width-1,bottom=physical_y+rect.height-1;
        ++windows;first+=count;
        const u8 columns[]={(u8)(rect.x>>8),(u8)rect.x,(u8)(right>>8),(u8)right};
        const u8 rows[]={(u8)(physical_y>>8),(u8)physical_y,(u8)(bottom>>8),(u8)bottom};
        command(0x2A,columns,sizeof(columns));
        command(0x2B,rows,sizeof(rows));
        // Keep RAMWR and all of its pixels in one CS transaction. Window
        // writes use the same ST7365P initialization, with CABC disabled.
        gpio_put(DC,0);gpio_put(CS,0);busy_wait_us(1);
        const u8 ram_write=0x2C;
        spi_write_blocking(spi1,&ram_write,1);
        busy_wait_us(1);gpio_put(DC,1);busy_wait_us(1);
        // Controller commands remain 8-bit; pixels are native RGB565 words.
        // This halves DMA bus transactions without an extra SRAM buffer.
        spi_set_format(spi1,16,SPI_CPOL_0,SPI_CPHA_0,SPI_MSB_FIRST);
        bool ok=true;
        if(chained_dma()) {
            ok=transfer_chain(rect,pauses);strips+=stream_.count;
        } else {
          lcd::shell_scanline(previous_bytes(),rect,0,previous_theme_,scanlines);
          start_scanline(scanlines,rect.width);
          for(unsigned row=1;row<=rect.height;++row) {
            // Convert the next row while DMA sends the other buffer. Neither
            // the snapshot nor an in-flight scanline is modified by core 0.
            if(row<rect.height) lcd::shell_scanline(previous_bytes(),rect,row,previous_theme_,scanlines+(row&1)*Screen::WIDTH);
            if(!finish_scanline()) { ok=false;break; }
            if(row<rect.height) start_scanline(scanlines+(row&1)*Screen::WIDTH,rect.width);
            io_worker::service();
          }
        }
        if(!ok) {
            gpio_put(CS,1);errors_.fetch_add(1);
            spi_set_format(spi1,8,SPI_CPOL_0,SPI_CPHA_0,SPI_MSB_FIRST);
            failed_.store(true,std::memory_order_release);return;
        }
        busy_wait_us(1);gpio_put(CS,1);busy_wait_us(1);
        spi_set_format(spi1,8,SPI_CPOL_0,SPI_CPHA_0,SPI_MSB_FIRST);
    }
      }
    // Publish the new scan origin after writing its exposed rows (VSCSAD).
    if(manage_scroll && (redefine || configured_start_!=start_row)) {
        const u8 origin[]={(u8)(start_row>>8),(u8)start_row};command(0x37,origin,sizeof(origin));
        configured_region_=physical;configured_start_=start_row;scroll_configured_=true;
    }
    if(pending_scroll_rows_) { scrolls_.fetch_add(1);scrolled_rows_.fetch_add(pending_scroll_rows_); }
    io_worker::FrameDeadlineScope publish_trace(WorkerDeadlineTrace::LCD_PUBLISH);
    last_us_.store((u32)(time_us_64()-start),std::memory_order_relaxed);
    last_strips_.store(strips,std::memory_order_relaxed);
    last_pauses_.store(pauses,std::memory_order_relaxed);
    last_bytes_.store(update_.bytes,std::memory_order_relaxed);
    last_rectangles_.store(windows,std::memory_order_relaxed);
    completed_input(time_us_64());
    if(update_.bytes==Screen::WIDTH*Screen::HEIGHT*2) full_frames_.fetch_add(1,std::memory_order_relaxed);
    { io_worker::FrameDeadlineScope crc_trace(WorkerDeadlineTrace::LCD_CRC);
    frame_crc_.store(dma_support::crc32(previous_bytes(),sizeof(previous_),[] {io_worker::service();}),std::memory_order_relaxed);
    }
    frames_.fetch_add(1,std::memory_order_relaxed);
}

bool Panel::transfer_color_rect(const mk61_service_color_frame& frame,const lcd::Rect& rect,bool background,
                                u32& strips,u32& pauses,u32& windows) {
    if(pages_active_) {
        if(background || rect.y<pages_top_ || rect.y+rect.height>pages_top_+pages_height_) return false;
        const unsigned row=rect.y+transfer_origin_;
        const unsigned start=row<GRAM_ROWS?row:row-GRAM_ROWS;
        const unsigned rows_before_wrap=GRAM_ROWS-start;
        ++windows;
        if(rect.height<=rows_before_wrap) return transfer_color_window(frame,rect,start,false,strips,pauses);
        const lcd::Rect head{rect.x,rect.y,rect.width,(u16)rows_before_wrap};
        if(!transfer_color_window(frame,head,start,false,strips,pauses)) return false;
        const lcd::Rect tail{rect.x,(u16)(rect.y+rows_before_wrap),rect.width,(u16)(rect.height-rows_before_wrap)};
        ++windows;
        return transfer_color_window(frame,tail,0,false,strips,pauses);
    }
    if(!scroll_.offset) {
        ++windows;
        return transfer_color_window(frame,rect,rect.y,background,strips,pauses);
    }
    for(unsigned first=0;first<rect.height;) {
        const unsigned count=scroll_.run(rect.y+first,rect.height-first);
        const lcd::Rect piece{rect.x,(u16)(rect.y+first),rect.width,(u16)count};
        ++windows;
        if(!transfer_color_window(frame,piece,scroll_.map(piece.y),background,strips,pauses)) return false;
        first+=count;
    }
    return true;
}
bool Panel::transfer_color_window(const mk61_service_color_frame& frame,const lcd::Rect& rect,unsigned physical_y,
                                  bool background,u32& strips,u32& pauses) {
    io_worker::FrameDeadlineScope frame_trace(WorkerDeadlineTrace::LCD_CONTROL);
    const bool raster=MK61_PICOCALC_LCD_COLOR_CHAIN && chained_dma() && !background && raster_window(frame,rect);
    const bool fast=raster && (frame.width==Screen::WIDTH || raster16_enabled_);
    const bool mode3=MK61_PICOCALC_LCD_COLOR_CHAIN && chained_dma() && !background &&
        (rect.width==Screen::WIDTH || fast) && lcd::Index4Pairs::supports(frame.format) &&
        frame.pixel_bytes<=COLOR_SLOT_BYTES && color_scroll_.open && !scroll_.offset;
    const bool can_pair=mode3 && !color_clear_ && update_.count==1 &&
        frame.format==(MK61_COLOR_INDEX4|MK61_COLOR_PRESERVE_OUTSIDE) &&
        rect.y==frame.y && rect.height==frame.height && scroll_.region==lcd::Region{0,Screen::HEIGHT};
    const bool continuing=window_continues_;
    if(!continuing) {
        // Extending PASET only sets an address limit. No pixels beyond this
        // strip change until an adjacent FIFO job supplies their data.
        const unsigned right=rect.x+rect.width-1,bottom=can_pair?Screen::HEIGHT-1:physical_y+rect.height-1;
        const u8 columns[]={(u8)(rect.x>>8),(u8)rect.x,(u8)(right>>8),(u8)right};
        const u8 rows[]={(u8)(physical_y>>8),(u8)physical_y,(u8)(bottom>>8),(u8)bottom};
        command(0x2A,columns,sizeof(columns));command(0x2B,rows,sizeof(rows));
    }
    if(mode3 && !continuing) {
        // RAMWR uses mode 0. Change the idle level of SCK with CS high.
        command(0x2C);
        if(fast && raster_pio.begin(spi_hz_)) dma_irq_ready_=false;
        else spi_set_format(spi1,16,SPI_CPOL_1,SPI_CPHA_1,SPI_MSB_FIRST);
        gpio_put(DC,1);gpio_put(CS,0);busy_wait_us(1);
    } else if(!mode3) {
        gpio_put(DC,0);gpio_put(CS,0);busy_wait_us(1);
        const u8 ram_write=0x2C;spi_write_blocking(spi1,&ram_write,1);
        busy_wait_us(1);gpio_put(DC,1);busy_wait_us(1);
        spi_set_format(spi1,16,SPI_CPOL_0,SPI_CPHA_0,SPI_MSB_FIRST);
    }
    const bool indexed_pairs=lcd::Index4Pairs::supports(frame.format) &&
        (pages_active_ || rect.width>=lcd::Index4Pairs::pixels_per_step);
    const auto prepare=[&](unsigned row,u16* out,void (*progress)()=nullptr) {
    io_worker::FrameDeadlineScope frame_trace(WorkerDeadlineTrace::LCD_PREPARE);
        if(background) for(unsigned x=0;x<rect.width;++x) out[x]=frame.background;
        else if(indexed_pairs) index4_pairs_.line(frame,rect,row,out,progress);
        else lcd::color_scanline(frame,rect,row,out,color_palette_,progress);
    };
    bool ok=true;
    const unsigned pixels=rect.width*rect.height;
    if(MK61_PICOCALC_LCD_COLOR_CHAIN && background) {
        ok=transfer_fill(frame.background,rect.width,rect.height);
        strips+=dma()?1:rect.height;
    } else if(!background && dma() && (frame.format&~MK61_COLOR_PRESERVE_OUTSIDE)==MK61_COLOR_RGB565 &&
              rect.x==frame.x && rect.width==frame.width) {
        // The panel owns an aligned copy of the little-endian RGB565 words.
        // A whole-width window can go directly to the pixel DMA channel.
        start_scanline(reinterpret_cast<const u16*>(frame.pixels)+(rect.y-frame.y)*rect.width,pixels);
        ok=finish_scanline(true);
        ++strips;
    } else if(MK61_PICOCALC_LCD_COLOR_CHAIN && dma() && pixels<=sizeof(scanlines)/sizeof(*scanlines)) {
        const auto service=[] { io_worker::service(); };
        for(unsigned row=0;row<rect.height;++row) {
            prepare(row,scanlines+row*rect.width,service);
            if(!indexed_pairs) service();
        }
        start_scanline(scanlines,pixels);
        ok=finish_scanline(true);
        ++strips;
    } else if(raster) {
        const u32 before=pauses;
        ok=fast?transfer_raster_chain(frame,pauses):transfer_chain(rect,pauses,&frame);
        strips+=stream_.count;
        const auto add=[](std::atomic<u32>& sum,u32 value) {
            sum.store(sum.load(std::memory_order_relaxed)+value,std::memory_order_relaxed);
        };
        if(frame.width!=Screen::WIDTH) {
            add(raster16_stalls_,pauses-before);
            if(ok) add(raster16_windows_,1);
        }
        if(fast) {
            add(color_chain_pauses_,pauses-before);
            if(ok) {
                add(color_chain_bytes_,pixels*2);
                add(color_chain_setup_us_,lcd::wide_refill.setup_us);
                add(color_chain_dma_us_,time_us_32()-lcd::wide_refill.started_us);
            }
        }
    } else if(MK61_PICOCALC_LCD_COLOR_CHAIN && chained_dma()) {
        ok=transfer_chain(rect,pauses,&frame);strips+=stream_.count;
    } else {
        prepare(0,scanlines);start_scanline(scanlines,rect.width);
        for(unsigned row=1;row<=rect.height;++row) {
            if(row<rect.height) prepare(row,scanlines+(row&1U)*Screen::WIDTH);
            if(!finish_scanline()) { ok=false;break; }
            if(row<rect.height) start_scanline(scanlines+(row&1U)*Screen::WIDTH,rect.width);
            io_worker::service();
        }
        strips+=rect.height;
    }
    // Carry CS and the pixel format over only to a compatible FIFO job.
    window_continues_=ok && can_pair && (!continuing || MK61_PICOCALC_LCD_CONTIGUOUS_WIDE) &&
                      following_color_strip(frame);
    if(!window_continues_) {
        busy_wait_us(1);gpio_put(CS,1);busy_wait_us(1);
        if(raster_pio.active()) { raster_pio.end();dma_irq_ready_=false; }
        else spi_set_format(spi1,8,SPI_CPOL_0,SPI_CPHA_0,SPI_MSB_FIRST);
    }
    return ok;
}
void Panel::transfer_queued_color(unsigned slot) {
    // A failed write invalidates the transaction. Drop its waiting strip so
    // SCROLL_END can report failure and the caller can repaint in order.
    if(failed_.load(std::memory_order_acquire)) {prefilled_frame_=nullptr;return;}
    const auto& frame=color_frames_[slot];
    color_clear_=false;
    update_.rectangles[0]={frame.x,frame.y,frame.width,frame.height};
    update_.count=1;update_.bytes=frame.width*frame.height*2;
    transfer_color(frame);
}

void Panel::transfer_color(const mk61_service_color_frame& frame) {
    const u64 start=time_us_64();
    strip_crc_ready_=false;
    // Use the palette from the queued snapshot, including the compensation
    // for hardware pages. The lookup is shared by all INDEX4 rectangles.
    if(lcd::Index4Pairs::supports(frame.format)) index4_pairs_.refresh(frame.palette);
    // Source coordinates stay logical even when GRAM wraps. Legacy color APPs
    // can also preserve pixels left by a scrolled surface; END's next full
    // monochrome flush restores its own origin without losing fixed pixels.
    bool ok=true;unsigned border_bytes=0;u32 strips=0,pauses=0,windows=0;
    if(color_clear_) {
        const lcd::Rect borders[]={
            {0,0,Screen::WIDTH,frame.y},
            {0,(u16)(frame.y+frame.height),Screen::WIDTH,(u16)(Screen::HEIGHT-frame.y-frame.height)},
            {0,frame.y,frame.x,frame.height},
            {(u16)(frame.x+frame.width),frame.y,(u16)(Screen::WIDTH-frame.x-frame.width),frame.height}};
        for(const auto& r:borders) if(r.width && r.height && ok) {
            ok=transfer_color_rect(frame,r,true,strips,pauses,windows);border_bytes+=r.width*r.height*2;
        }
    }
    for(unsigned i=0;i<update_.count && ok;++i) ok=transfer_color_rect(frame,update_.rectangles[i],false,strips,pauses,windows);
    if(!ok) { prefilled_frame_=nullptr;errors_.fetch_add(1);failed_.store(true,std::memory_order_release);return; }
    io_worker::FrameDeadlineScope publish_trace(WorkerDeadlineTrace::LCD_PUBLISH);
    last_us_.store((u32)(time_us_64()-start),std::memory_order_relaxed);
    last_bytes_.store(update_.bytes+border_bytes,std::memory_order_relaxed);
    last_rectangles_.store(windows,std::memory_order_relaxed);
    last_strips_.store(strips,std::memory_order_relaxed);last_pauses_.store(pauses,std::memory_order_relaxed);
    { io_worker::FrameDeadlineScope crc_trace(WorkerDeadlineTrace::LCD_CRC);
    const u32 crc=strip_crc_ready_?strip_crc_:
        dma_support::crc32(frame.pixels,frame.pixel_bytes+frame.tile_bytes,[] {io_worker::service();});
    frame_crc_.store(crc,std::memory_order_relaxed);
    // Full TILE1 OSD updates leave completed guest strips available after pause.
    if(frame.format!=MK61_COLOR_TILE1) {
        color_history_.crc[color_history_.frames%ColorHistory::CAPACITY]=crc;
        ++color_history_.frames;
    }
    }
    frames_.fetch_add(1,std::memory_order_relaxed);
    start_queued_chain();
}

void Panel::transfer_color_scroll() {
    io_worker::FrameDeadlineScope frame_trace(WorkerDeadlineTrace::LCD_CONTROL);
    const auto region=scroll_.region;
    const unsigned start=region.top+scroll_.offset;
    if(!scroll_configured_ || configured_region_!=region) {
        const unsigned bottom=GRAM_ROWS-region.top-region.height;
        const u8 definition[]={(u8)(region.top>>8),(u8)region.top,(u8)(region.height>>8),(u8)region.height,(u8)(bottom>>8),(u8)bottom};
        command(0x33,definition,sizeof(definition));
        scroll_configured_=true;configured_region_=region;configured_start_=lcd::HEIGHT;
    }
    if(configured_start_!=start) {
        const u8 origin[]={(u8)(start>>8),(u8)start};command(0x37,origin,sizeof(origin));
        configured_start_=start;
    }
    if(color_scroll_.rows) {
        scrolls_.fetch_add(1);scrolled_rows_.fetch_add(color_scroll_.rows);
    }
}

} // namespace picocalc
