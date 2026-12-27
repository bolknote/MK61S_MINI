#include "calculator.hpp"
#include "hardware.hpp"
#include "frame_schedule.hpp"
#include "math_probe.hpp"
#include "screen.hpp"
#include "ui.hpp"
#include "settings.hpp"
#include "storage.hpp"
#include "services.hpp"
#include "usb_diagnostics.hpp"
#include "script.hpp"
#include "m61_platform.hpp"
#include "input.hpp"
#include "clock.hpp"
#include "power.hpp"
#include "cosmic_clock.hpp"
#include "compute_clock.hpp"
#include "buffers.hpp"
#include "usb_screen.hpp"
#include "terminal.hpp"
#include "terminal_command_ids.hpp"
#include "version.hpp"
#include "io_worker.hpp"
#include "audio_stream.hpp"
#include "m3_audio.hpp"
#include "console.hpp"
#include "diagnostics.hpp"
#include "firmware.hpp"
#include "language_cache.hpp"
#include "psram.hpp"
#include "external_cache.hpp"
#include "dma_support.hpp"
#include "native_runtime.hpp"
#include "m61_text.hpp"
#include "tusb.h"
#include "hardware/clocks.h"
#include "hardware/pwm.h"
#include "hardware/watchdog.h"
#include "pico/bootrom.h"
#include "pico/rand.h"
#include "pico/unique_id.h"
#include "pico/stdlib.h"
#include <cstdio>
#include <cstring>
#include <malloc.h>
extern "C" { extern u32 __StackBottom[], __StackTop[]; }
extern "C" { extern char __end__,__HeapLimit; }

#if defined(MK61_M0_RP2040_EABI) && MK61_M0_RP2040_EABI
extern "C" __attribute__((noinline,cold,section(".m0_pow_stream_extension")))
void mk61_m0_pow_progress() {
    if(get_core_num()==0) picocalc::diagnostics::feed_watchdog();
}
#endif

namespace {
picocalc::Calculator calculator;
picocalc::Keyboard keyboard;
picocalc::Panel panel;
picocalc::Screen screen;
picocalc::Ui ui;
picocalc::Services services;
picocalc::Terminal terminal(calculator,services,ui);
picocalc::UsbScreen remote_screen;
picocalc::SleepPolicy power;
picocalc::SleepClocks sleep_clocks;
bool sleep_applied=false;
bool physical_event=false;
bool panel_ready = false;
u32 physical_keys = 0;
u8 last_physical_key = 0;
bool settings_dirty = false;
const char* settings_status = "DEFAULT";
u64 save_at = 0, last_activity = 0;
u64 last_usb_service = 0;
u32 max_usb_gap = 0;
unsigned math_failures = 0;
constexpr u32 STACK_PATTERN = 0xD52AC37E;
bool calculator_visible() {
    return !screen.bootloader_pending() && !services.active() && ui.page()==picocalc::Page::CALCULATOR && !m61_text::display_owned();
}
picocalc::Snapshot display_snapshot() {
    // Text/graphics pages own their entire raster. Reading and formatting all
    // five calculator values cannot change those pixels and stalls the VM.
    return calculator_visible()?calculator.snapshot():picocalc::Snapshot{};
}
void mark_stack() {
    uintptr_t sp;
    __asm volatile("mrs %0, msp" : "=r"(sp));
    for(volatile u32* p = __StackBottom; (uintptr_t)p + 256 < sp; ++p) *p = STACK_PATTERN;
}
u32 used_stack() {
    volatile u32* p = __StackBottom;
    while(p < __StackTop && *p == STACK_PATTERN) ++p;
    return (u32)((uintptr_t)__StackTop - (uintptr_t)p);
}

void notification_tone(unsigned duration) {
    picocalc::script::tone(2000,duration);
}
void key_click() {
    if(ui.settings().key_sound) picocalc::audio_stream::key_click();
}
void wake(u64 now) {
    if(sleep_clocks.active()) {
        sleep_clocks.leave();
        keyboard.clock_changed();
    }
    power.wake(now);
}
void begin_bootloader() {
    const u64 now=time_us_64();
    if(power.asleep()) wake(now);
    power.activity(now);
    screen.begin_bootloader((u32)(now/1000));
}
void input(u8 code, bool physical) {
    if(screen.bootloader_pending()) return;
    const u64 pressed_at=time_us_64();
    if(code==picocalc::POWER_BUTTON) {
        power.note_button();
        if(power.asleep()) wake(pressed_at);
        else { power.activity(pressed_at);power.sleep(); }
        return;
    }
    // Moving the selection in an open menu does not need an idle ROM scan.
    // Preserve wake semantics for calculator/services, active work and sleep.
    const bool menu_navigation=!services.active() && !power.asleep() && calculator.parked() &&
        ui.page()!=picocalc::Page::CALCULATOR && (code==0xB5 || code==0xB6);
    if(!menu_navigation) calculator.wake_core();
    power.activity(time_us_64());
    if(power.asleep()) { wake(time_us_64());return; }
    const bool accepted = services.active() ? services.input(code) :
        (ui.page() == picocalc::Page::CALCULATOR && picocalc::script::input(code)) || ui.input(code, calculator) ||
        (!m61_text::calculator_suspended() &&
            (physical?ui.manual_input(code,calculator):(ui.finish_input(calculator) && calculator.input(code))));
    if(accepted) {
        panel.note_input(pressed_at);
        last_activity = time_us_64();
        if(!services.native_loading()) key_click();
        if(physical) { ++physical_keys; last_physical_key = code; }
    }
    if(!menu_navigation) calculator.wake_core();
}
void save_settings() {
    if(!settings_dirty) return;
    const bool saved = picocalc::save_device_settings(ui.settings());
    settings_status = saved ? "SAVED" : "ERROR";
    if(saved) settings_dirty = false;
    else save_at = time_us_64() + 5000000;
}

__attribute__((noinline,section(".input_diagnostics")))
void report_battery_diagnostics() {
    static const char format[] __attribute__((section(".input_diagnostics_data")))=
        "BATTERY_UNKNOWN_READS=%lu I2C_SELECTION_RESTARTS=%lu BATTERY_FIRST_ERROR_PHASE=%u BATTERY_FIRST_ERROR_REG=%02X BATTERY_FIRST_ERROR_VALUE=%02X BATTERY_FIRST_ERROR_SELECTED=%02X BATTERY_FIRST_ERROR_COUNT=%d BATTERY_FIRST_ERROR_DELAY_US=%lu BATTERY_FIRST_ERROR_AT_US=%lu\n";
    const auto fault=keyboard.battery_fault();
    std::printf(format,(unsigned long)keyboard.battery_unknown_reads(),(unsigned long)keyboard.selection_restarts(),
        fault.phase,fault.reg,fault.value,fault.selected,fault.count,(unsigned long)fault.selection_us,(unsigned long)fault.at_us);
}
__attribute__((noinline,section(".input_diagnostics")))
void report_color_history() {
    picocalc::Panel::ColorHistory history;
    if(!panel.color_history(history)) return;
    const unsigned size=history.frames<picocalc::Panel::ColorHistory::CAPACITY?
        history.frames:picocalc::Panel::ColorHistory::CAPACITY;
    std::printf("LCD_COLOR_FRAMES=%lu LCD_COLOR_CRCS=",(unsigned long)history.frames);
    const char* sep="";
    for(unsigned i=history.frames-size;i<history.frames;++i) {
        std::printf("%s%08lX",sep,(unsigned long)history.crc[i%picocalc::Panel::ColorHistory::CAPACITY]);
        sep=",";
    }
    std::printf("%s\n",size?"":"-");
}
void report(unsigned math_failures) {
    char diagnostic_status[512];
    const unsigned diagnostic_size=picocalc::diagnostics::status_report(diagnostic_status,sizeof(diagnostic_status));
    std::printf("%.*s",(int)diagnostic_size,diagnostic_status);
    const unsigned firmware_size=picocalc::firmware::report(diagnostic_status,sizeof(diagnostic_status));
    std::printf("%.*s",(int)firmware_size,diagnostic_status);
    std::printf("UI_FONT_FAMILY=%u UI_FONT_SIZE=%u UI_FONT_KEY=%08lX\n",
        ui.settings().ui_font_family,ui.settings().ui_font_size,(unsigned long)ui.settings().ui_font_key);
    const auto clicks=picocalc::audio_stream::key_click_statistics();
    std::printf("KEY_SOUND=%s KEY_CLICK=%s KEY_CLICKS=%lu KEY_CLICKS_COMPLETED=%lu\n",
        ui.settings().key_sound?"ON":"OFF",clicks.active?"ACTIVE":"IDLE",
        (unsigned long)clicks.started,(unsigned long)clicks.completed);
    const auto synth=picocalc::audio_stream::synth_statistics();
    std::printf("SYNTH_DMA=%u SYNTH_BLOCKS=%lu SYNTH_UNDERRUNS=%lu\n",
        synth.dma,(unsigned long)synth.blocks,(unsigned long)synth.underruns);
    std::printf("PWM_REFILL_US=%lu PWM_REFILL_STAGE=%lu PWM_REFILL_BEFORE=%lu PWM_REFILL_AFTER=%lu PWM_REFILL_FILLED=%lu PWM_REFILL_CORE=%lu PWM_REFILL_PRIO=%lu PWM_IRQ_RESTORED=%lu\n",
        (unsigned long)synth.refill.max_us,(unsigned long)synth.refill.late_stage,(unsigned long)synth.refill.head_before,
        (unsigned long)synth.refill.head_after,(unsigned long)synth.refill.filled,(unsigned long)synth.refill.core,(unsigned long)synth.refill.priority,(unsigned long)synth.refill.restored);
    const auto m3=picocalc::m3_audio::statistics();
    std::printf("PWM_IRQ_PC=%08lX PWM_IRQ_CONTEXT=%08lX PWM_IRQ_DISPATCH_US=%lu PWM_IRQ_ENTRY_PC=%08lX\n",
        (unsigned long)synth.refill.irq_pc,(unsigned long)synth.refill.irq_context,(unsigned long)synth.refill.irq_dispatch_us,(unsigned long)synth.refill.irq_entry_pc);
    picocalc::audio_stream::report_alarm_trace();
    std::printf("M3_AUDIO=%u M3_ERROR=%d M3_BLOCKS=%lu M3_SAMPLES=%lu M3_UNDERRUNS=%lu M3_MAX_SLICE_US=%lu M3_REQUESTS=%lu M3_UART_ERRORS=%lu M3_UNLOAD_FAILURES=%lu M3_FALLBACKS=%lu\n",
        synth.coprocessor,m3.error,(unsigned long)m3.blocks,(unsigned long)m3.samples,
        (unsigned long)m3.underruns,(unsigned long)m3.max_slice,(unsigned long)m3.requests,
        (unsigned long)m3.uart_errors,(unsigned long)m3.unload_failures,(unsigned long)synth.fallbacks);
    std::printf("M3_SERVICE_GAP_US=%lu\n",(unsigned long)m3.max_service_gap_us);
    std::printf("M3_IDLE_GAP_US=%lu M3_PUMP_US=%lu M3_STEP_US=%lu M3_TX_US=%lu\n",
        (unsigned long)m3.max_idle_gap_us,(unsigned long)m3.max_pump_us,
        (unsigned long)m3.max_step_us,(unsigned long)m3.max_tx_us);
    if(!m3.active && m3.first_late.index) {
        const auto& l=m3.first_late;
        std::printf("M3_FIRST_LATE index=%lu us=%lu request_us=%lu frames=%lu input=%lu queued=%lu command=%lu gap=%lu pump=%lu step=%lu tx=%lu compute=%lu schedule=%lu\n",
            (unsigned long)l.index,(unsigned long)l.elapsed,(unsigned long)l.request_us,(unsigned long)l.frames,
            (unsigned long)l.input_bytes,(unsigned long)l.queued,(unsigned long)l.command,(unsigned long)l.gap,
            (unsigned long)l.pump,(unsigned long)l.step,(unsigned long)l.tx,(unsigned long)l.compute,(unsigned long)l.schedule);
    }
    const auto heap=mallinfo();
    const auto heap_capacity=(uintptr_t)&__HeapLimit-(uintptr_t)&__end__;
    std::printf("HEAP_BYTES=%lu HEAP_USED=%lu HEAP_FREE=%lu HEAP_ARENA=%lu HEAP_FREE_BLOCKS=%lu HEAP_TOP=%lu HEAP_TOP_CHUNK=%lu\n",
        (unsigned long)heap_capacity,(unsigned long)heap.uordblks,
        (unsigned long)(heap_capacity-heap.uordblks),(unsigned long)heap.arena,
        (unsigned long)heap.ordblks,(unsigned long)heap.keepcost,(unsigned long)heap.keepcost);
    std::printf("M3_BLOCK_US=%lu M3_STARVE_STAGE=%lu M3_STARVE_REQUEST_US=%lu M3_STARVE_AHEAD=%ld\n",
        (unsigned long)m3.max_render_us,(unsigned long)m3.starve_stage,
        (unsigned long)m3.starve_request_us,(long)m3.starve_ahead);
    std::printf("M3_PROFILE=%u M3_RENDER_SAMPLES=%lu M3_RENDER_JOBS=%lu M3_RENDER_SLICES=%lu M3_RENDER_US=%llu M3_RENDER_MAX_JOB_US=%lu M3_RENDER_MAX_SLICE_US=%lu\n",
        m3.profile_valid,(unsigned long)m3.render_samples,(unsigned long)m3.render_jobs,
        (unsigned long)m3.render_slices,(unsigned long long)m3.render_us,
        (unsigned long)m3.max_job_us,(unsigned long)m3.render_max_slice_us);
    std::printf("M3_BLOCK_MIN_US=%lu M3_BLOCK_TOTAL_US=%llu M3_LATE_BLOCKS=%lu M3_READY_POLLS=%lu M3_PRIME_US=%lu M3_MIN_QUEUED=%lu\n",
        (unsigned long)m3.min_block_us,(unsigned long long)m3.block_us,(unsigned long)m3.late_blocks,
        (unsigned long)m3.ready_polls,(unsigned long)m3.prime_us,(unsigned long)m3.min_queued);
    std::printf("M3_TRANSPORT_FLAGS=%lu M3_INLINE_INPUT=%u M3_INLINE_REQUESTS=%lu M3_STREAM_WRITE_REQUESTS=%lu M3_TX_BYTES=%lu M3_RX_BYTES=%lu\n",
        (unsigned long)m3.transport_flags,m3.inline_input,
        (unsigned long)m3.inline_requests,(unsigned long)m3.stream_write_requests,
        (unsigned long)m3.tx_bytes,(unsigned long)m3.rx_bytes);
    std::printf("M3_TX_DMA_REQUESTS=%lu M3_TX_FIFO_REQUESTS=%lu\n",
        (unsigned long)m3.tx_dma_requests,(unsigned long)m3.tx_fifo_requests);
    const auto settings_storage=picocalc::settings_storage_statistics();
    std::printf("SETTINGS_WRITES=%lu SETTINGS_ERASES=%lu SETTINGS_SEQUENCE=%lu\n",
        (unsigned long)settings_storage.writes,(unsigned long)settings_storage.erases,
        (unsigned long)settings_storage.sequence);
    const auto cache=picocalc::language_cache::statistics();
    std::printf("VM_CACHE=RAM+SD BYTES=%u USED=%u RAM_HIT=%lu RAM_MISS=%lu SD_HIT=%lu SD_MISS=%lu COMPILES=%lu STORES=%lu REJECTED=%lu PACKS=%lu THAWS=%lu PACKED=%u\n",
        cache.allocated,cache.used,(unsigned long)cache.ram_hits,(unsigned long)cache.ram_misses,
        (unsigned long)cache.disk_hits,(unsigned long)cache.disk_misses,(unsigned long)cache.compiles,
        (unsigned long)cache.stores,(unsigned long)cache.rejected,
        (unsigned long)cache.packs,(unsigned long)cache.thaws,cache.packed);
    const auto psram=picocalc::psram::statistics();
    const auto external=picocalc::external_cache::statistics();
    std::printf("PSRAM=%s BYTES=%lu ID=%06lX SPI_HZ=%lu READ_BYTES=%lu WRITE_BYTES=%lu ERRORS=%lu MODE=%s QPI_FALLBACKS=%lu READ_BATCHES=%lu WRITE_BATCHES=%lu TAIL_TIMEOUTS=%lu TAIL_STATE=%08lX\n",
        psram.ready?"OK":"UNAVAILABLE",(unsigned long)(psram.ready?picocalc::psram::CAPACITY:0),
        (unsigned long)psram.id,(unsigned long)psram.hz,(unsigned long)psram.read_bytes,
        (unsigned long)psram.write_bytes,(unsigned long)psram.errors,psram.qpi?"QPI":"SPI",(unsigned long)psram.qpi_fallbacks,
        (unsigned long)psram.read_batches,(unsigned long)psram.write_batches,
        (unsigned long)psram.tail_timeouts,(unsigned long)psram.tail_state);
    std::printf("PSRAM_BOOT_QPI_ATTEMPTS=%lu PROBE_FAILURES=%lu FIRST_PHASE=%s FIRST_QPI=%lu PROBE_ADDRESS=%08lX PROBE_EXPECTED=%08lX PROBE_ACTUAL=%08lX LAST_FAILURE=%s\n",
        (unsigned long)psram.boot.qpi_attempts,(unsigned long)psram.boot.failures,
        picocalc::psram::probe_phase_name(psram.boot.first.phase),(unsigned long)psram.boot.first.qpi,
        (unsigned long)psram.boot.first.address,(unsigned long)psram.boot.first.expected,
        (unsigned long)psram.boot.first.actual,picocalc::psram::probe_phase_name(psram.boot.last_failure));
    std::printf("EXT_CACHE=%s VM_HIT=%lu VM_MISS=%lu SD_HIT=%lu SD_MISS=%lu REJECTED=%lu STORES=%lu VM_BYTES=%lu SD_BYTES=%lu EVICTIONS=%lu\n",
        external.ready?"PSRAM":"OFF",(unsigned long)cache.psram_hits,(unsigned long)cache.psram_misses,
        (unsigned long)external.sector_hits,(unsigned long)external.sector_misses,
        (unsigned long)external.rejected,(unsigned long)external.stores,(unsigned long)external.module_bytes,
        (unsigned long)external.sector_bytes,(unsigned long)external.evictions);
    const auto buffers=shared_memory::buffer_statistics();
    const auto app_buffers=services.native_buffer_statistics();
    std::printf("APP_BUFFERS=%lu APP_BUFFER_BYTES=%lu APP_EXTERNAL_BYTES=%lu APP_WINDOWS=%lu APP_ARENA_BYTES=%lu\n",
        (unsigned long)app_buffers.count,(unsigned long)app_buffers.bytes,
        (unsigned long)app_buffers.external_bytes,(unsigned long)app_buffers.windows,(unsigned long)app_buffers.arena_bytes);
    std::printf("BUFFERS=shared SRAM_USED=%lu PSRAM_USED=%lu PSRAM_CAPACITY=%lu LARGEST=%lu ACTIVE=%lu EXTERNAL=%lu PINNED=%lu RECLAIMS=%lu IO_ERRORS=%lu VALID=%u\n",
        (unsigned long)buffers.internal_used,(unsigned long)buffers.external_used,(unsigned long)buffers.external_capacity,
        (unsigned long)buffers.external_largest,(unsigned long)buffers.active,(unsigned long)buffers.external_active,
        (unsigned long)buffers.pinned,(unsigned long)buffers.reclaims,(unsigned long)buffers.io_errors,
        shared_memory::validate_buffer_invariants());
    const auto model = calculator.snapshot();
    std::printf("MK61S PICOCALC PICO-H %s RP2040 %lu MHz\n",
                picocalc::VERSION,(unsigned long)(clock_get_hz(clk_sys) / 1000000));
    std::printf("TERMINAL=%s\n",terminal.raw()?"RAW":"COMMAND");
#if defined(MK61_USE_M0_EABI) && MK61_USE_M0_EABI
    std::printf("CORE=shared MATH=compact-binary64/owned-M0-IEEE MATH_TEST=%s failures=%u\n",
#else
    std::printf("CORE=shared MATH=compact-binary64/GCC-IEEE-softfloat MATH_TEST=%s failures=%u\n",
#endif
                math_failures ? "FAIL" : "OK", math_failures);
    std::printf("KBD=%s errors=%lu dropped=%lu X=[%s] IP=%02u RUN=%u BUSY=%u\n",
                keyboard.online() ? "OK" : "WAIT", (unsigned long)keyboard.errors(),
                (unsigned long)model.dropped_keys, model.indicator, model.ip, model.running,
                !calculator.idle());
    char raw[INDICATOR_STRING_LENGTH];
    read_stack_register(X, raw, nullptr);
    std::printf("X_RAW=[%s] PANEL_INIT=%u PHYSICAL_KEYS=%lu LAST_PHYSICAL=0x%02X\n",
                raw, panel_ready, (unsigned long)physical_keys, last_physical_key);
    const auto battery=keyboard.battery();
    std::printf("BATTERY_PERCENT=%d BATTERY_BIOS_FLAG7=%u BATTERY_AVAILABLE=%u BATTERY_ERRORS=%lu\n",
        battery.percent,battery.bios_flag7,battery.available,(unsigned long)keyboard.battery_errors());
    report_battery_diagnostics();
    std::printf("POWER_STATUS=%s POWER_VALID=%u POWER_PROTOCOL=%u POWER_BATTERY=%d POWER_EXTERNAL=%d POWER_CHARGING=%d POWER_COMPLETE=%d\n",
        battery.power_name(),battery.power_valid(),battery.power_supported(),
        battery.power_valid()?(int)battery.battery_present():-1,battery.power_valid()?(int)battery.external_power():-1,
        battery.power_valid()?(int)battery.charging():-1,battery.power_valid()?(int)battery.charge_complete():-1);
    std::printf("CONSOLE=%s CONSOLE_SWITCHES=%lu RX_USB=%lu RX_UART=%lu\n",
        picocalc::console::routing.selected()?(picocalc::console::routing.output()==picocalc::console::Channel::USB?"USB":"UART"):"BOOT",
        (unsigned long)picocalc::console::routing.switches(),
        (unsigned long)picocalc::console::routing.received(picocalc::console::Channel::USB),
        (unsigned long)picocalc::console::routing.received(picocalc::console::Channel::UART));
    std::printf("LCD_BKL=%d KBD_BKL=%d\n", keyboard.lcd_backlight(), keyboard.key_backlight());
    std::printf("LCD=ST7365P RGB565 SPI_HZ=%lu FRAMES=%lu\n",
                (unsigned long)panel.spi_hz(), (unsigned long)panel.frames());
    std::printf("LCD_DMA=%u LCD_BYTES=%lu LCD_RECTS=%lu LCD_US=%lu LCD_FULL_FRAMES=%lu LCD_CHAIN=%u LCD_STRIPS=%lu LCD_CHAIN_PAUSES=%lu LCD_QUEUED=%lu\n",
        panel.dma(),(unsigned long)panel.last_bytes(),(unsigned long)panel.last_rectangles(),
        (unsigned long)panel.last_us(),(unsigned long)panel.full_frames(),panel.chained_dma(),(unsigned long)panel.strips(),
        (unsigned long)panel.chain_pauses(),(unsigned long)panel.queued_strips());
    const auto chain=panel.color_chain_timing();
    std::printf("LCD_CHAIN_BYTES=%lu LCD_CHAIN_SETUP_US=%lu LCD_CHAIN_DMA_US=%lu LCD_CHAIN_STALLS=%lu\n",
        (unsigned long)chain.bytes,(unsigned long)chain.setup_us,(unsigned long)chain.dma_us,(unsigned long)chain.pauses);
    std::printf("LCD_16C_FAST=%u LCD_16C_WINDOWS=%lu LCD_16C_STALLS=%lu LCD_16C_PREFILLS=%lu\n",
        panel.raster16_enabled(),(unsigned long)chain.windows16,(unsigned long)chain.stalls16,
        (unsigned long)chain.prefills16);
    std::printf("LCD_WIDE8_FAST=%u LCD_WIDE8_PREFILLS=%lu\n",
        panel.raster_wide_enabled(),(unsigned long)panel.wide8_prefills());
    std::printf("LCD_RASTER_PIO_HZ=%lu LCD_RASTER_PIO_WINDOWS=%lu\n",
        (unsigned long)panel.raster_pio_hz(),(unsigned long)panel.raster_pio_windows());
    std::printf("LCD_RASTER_AUTO=%u LCD_RASTER_SLOW=%lu LCD_RASTER_AUDIO=%lu LCD_RASTER_CHANGES=%lu\n",
        panel.raster_pio_adaptive(),(unsigned long)panel.raster_pio_slow(),
        (unsigned long)panel.raster_pio_limited(),(unsigned long)panel.raster_pio_changes());
    std::printf("LCD_EXTERNAL=%u LCD_CLOCK_FALLBACKS=%lu UI_PARTIAL=%lu LCD_RESPONSE_COUNT=%lu LCD_RESPONSE_US=%lu LCD_RESPONSE_MAX_US=%lu\n",
        panel.external_power(),(unsigned long)panel.clock_fallbacks(),(unsigned long)screen.partial_renders(),
        (unsigned long)panel.responses(),(unsigned long)panel.response_us(),(unsigned long)panel.response_max_us());
    const auto dma=picocalc::dma_support::statistics();
    const auto sd=picocalc::sd::statistics();
    const auto idle=picocalc::idle_statistics();
    std::printf("SD_DMA=%u READS=%lu WRITES=%lu TRANSFERS=%lu HW_CRC=%lu CRC_ERRORS=%lu\n",
        sd.dma,(unsigned long)sd.reads,(unsigned long)sd.writes,(unsigned long)sd.dma_transfers,
        (unsigned long)sd.hardware_crc,(unsigned long)sd.crc_errors);
    std::printf("EXT_LAYOUT=PACKED VM_ENTRIES=%lu VM_PAYLOAD=%lu VM_USED=%lu SD_SLOTS=%lu SD_STRIDE=536\n",
        (unsigned long)external.module_entries,(unsigned long)external.module_payload,
        (unsigned long)external.module_used,(unsigned long)external.sector_slots);
    std::printf("DMA_WAIT0=%lu DMA_WAIT1=%lu DMA_US0=%lu DMA_US1=%lu DMA_TIMEOUTS=%lu CRC32_HW=%lu CRC_FALLBACK=%lu LCD_ERRORS=%lu\n",
        (unsigned long)dma.waits[0],(unsigned long)dma.waits[1],(unsigned long)dma.sleep_us[0],
        (unsigned long)dma.sleep_us[1],(unsigned long)dma.timeouts,(unsigned long)dma.crc32_calls,
        (unsigned long)dma.crc_fallbacks,(unsigned long)panel.errors());
    std::printf("SD_SINGLE_CMDS=%lu SD_MULTI_CMDS=%lu SD_MULTI_SECTORS=%lu SD_WRITE_FALLBACKS=%lu\n",
        (unsigned long)sd.write_single_commands,(unsigned long)sd.write_multi_commands,
        (unsigned long)sd.write_multi_sectors,(unsigned long)sd.write_fallbacks);
    std::printf("SD_SPI_HZ=%lu SD_SAFE_HZ=%lu SD_ADVERTISED_HZ=%lu SD_SPEED_FALLBACKS=%lu SD_PROBE_FAILURES=%lu SD_READY_WAITS=%lu SD_READY_SLEEP_US=%lu\n",
        (unsigned long)sd.spi_hz,(unsigned long)sd.safe_hz,(unsigned long)sd.advertised_hz,
        (unsigned long)sd.speed_fallbacks,(unsigned long)sd.speed_probe_failures,
        (unsigned long)sd.ready_waits,(unsigned long)sd.ready_sleep_us);
    std::printf("IDLE_WAITS=%lu IDLE_MS=%lu RTC_IRQS=%lu\n",(unsigned long)idle.waits,
        (unsigned long)(idle.wait_us/1000),(unsigned long)picocalc::clock::alarm_interrupts());
    std::printf("CORE_PARKED=%u\n",calculator.parked());
    std::printf("UI_RENDERS=%lu UI_SKIPS=%lu\n",(unsigned long)screen.renders(),(unsigned long)screen.skipped());
    const auto io=picocalc::io_worker::statistics();
    std::printf("IO_CORE=%u I2C_TRANSACTIONS=%lu UART_BYTES=%lu LCD_PENDING=%u LCD_FRAME_CRC=%08lX\n",
        io.running?1:0,(unsigned long)io.transactions,(unsigned long)io.uart_bytes,
        picocalc::io_worker::frame_pending(),(unsigned long)panel.frame_crc());
    report_color_history();
    std::printf("I2C_IRQ=1 I2C_IRQS=%lu I2C_TIMEOUTS=%lu I2C_ABORTS=%lu I2C_BUSY_US=%lu I2C_SLEEP_HOLDS=%lu\n",
        (unsigned long)io.i2c_irqs,(unsigned long)io.i2c_timeouts,(unsigned long)io.i2c_aborts,(unsigned long)io.i2c_busy_us,
        (unsigned long)io.i2c_sleep_holds);
    const auto deadline=picocalc::io_worker::deadline_statistics();
    std::printf("IO_DIAGNOSTIC_MAXIMA=omitted IO_I2C_RESETS=%lu IO_AUDIO_FAULT_SITE=%lu IO_AUDIO_FAULT_AGE_US=%lu\n",
        (unsigned long)deadline.resets,(unsigned long)deadline.fault_site,(unsigned long)deadline.fault_age_us);
    std::printf("UART_WAIT_US=%lu UART_FLUSH_US=%lu UART_FLUSHES=%lu\n",
        (unsigned long)io.uart_wait_us,(unsigned long)io.uart_flush_us,(unsigned long)io.uart_flushes);
    std::printf("UART_DMA=%u IO_IDLE_US=%lu UART_EVENT_WAITS=%lu UART_SLEEP_HOLDS=%lu UART_BAUD=%lu\n",io.uart_dma,(unsigned long)io.idle_us,
        (unsigned long)io.uart_event_waits,(unsigned long)io.uart_sleep_holds,(unsigned long)io.uart_baud);
    std::printf("LCD_SCROLLS=%lu LCD_SCROLL_ROWS=%lu LCD_SCROLL_OFFSET=%u\n",
        (unsigned long)panel.scrolls(),(unsigned long)panel.scrolled_rows(),panel.scroll_offset());
    std::printf("SD=%s SECTORS=%lu USB_DISK=%u FS_ERROR=[%s]\n", picocalc::files::ready() ? "OK" : "WAIT",
        (unsigned long)picocalc::sd::sectors(), picocalc::files::usb_active(), picocalc::files::error());
    const auto& settings = ui.settings();
    std::printf("UI=%s SELECT=%u VIEW=%u LANG=%s MEMORY=%u STEPS=%u SPEED=%s RANDOM=%s FONT=%u/%u SETTINGS=%s\n",
        ui.page_name(), ui.selected(), (unsigned)ui.view(), settings.russian ? "RU" : "EN",
        settings.memory, (unsigned)core_61::program_steps(), settings.classic_speed ? "CLASSIC" : "MAXIMUM",
        settings.random ? "MK61S" : "MK61", settings.calculator_font, settings.ui_font_size, settings_status);
    std::printf("Keys: ? status; m math test; ! USB BOOTSEL; calculator keys per screen.\n");
    std::printf("SERVICE=%s SOURCE=%u DIRTY=%u PATH=[%s] RESULT=[%s]\n", services.page_name(), services.source_size(),
        services.dirty(), services.path(), services.status());
    const auto source_memory=services.source_memory_statistics();
    std::printf("SOURCE_STORAGE=shared BYTES=%u SRAM_BYTES=%u PSRAM_BYTES=%u WINDOW_BYTES=%u\n",
        source_memory.bytes,source_memory.sram_bytes,source_memory.external_bytes,source_memory.window_bytes);
    std::printf("STACK_USED=%lu STACK_BYTES=%lu\n", (unsigned long)used_stack(), (unsigned long)((__StackTop - __StackBottom) * 4));
    const auto& usb = picocalc::usb::counters();
    std::printf("MSC_READ=%lu WRITE=%lu READ_ERROR=%lu WRITE_ERROR=%lu LBA=%lu SCSI=%02X\n", (unsigned long)usb.reads,
        (unsigned long)usb.writes, (unsigned long)usb.read_errors, (unsigned long)usb.write_errors,
        (unsigned long)usb.last_lba, usb.last_scsi);
    std::printf("USB_MAX_GAP_US=%lu\n",(unsigned long)max_usb_gap);
    std::printf("POWER_MODE=%s SYS_HZ=%lu PERI_HZ=%lu PLL_MASK=%u SLEEP_ENTRIES=%lu BATTERY_SLEEPS=%lu SLEEP_CLOCK0=%08lX SLEEP_CLOCK1=%08lX SLEEP_APPLIED=%u POWER_BUTTONS=%lu\n",
        sleep_clocks.active() ? sleep_clocks.usb_available() ? "SLEEP_USB" : "SLEEP_BATTERY" : power.asleep() && sleep_applied ? "SLEEP_SERVICE" : "RUN",
        (unsigned long)clock_get_hz(clk_sys), (unsigned long)clock_get_hz(clk_peri), sleep_clocks.pll_mask(),
        (unsigned long)sleep_clocks.entries(), (unsigned long)sleep_clocks.battery_entries(),
        (unsigned long)clocks_hw->sleep_en0,(unsigned long)clocks_hw->sleep_en1,sleep_applied,(unsigned long)power.button_presses());
    const auto& m3_sleep=keyboard.bios_sleep();
    std::printf("M3_SLEEP_SUPPORTED=%d M3_SLEEP_WANTED=%u M3_SLEEP_ACK=%u M3_SLEEP_WFI=%u M3_SLEEP_ERRORS=%lu\n",
        m3_sleep.supported(),m3_sleep.wanted(),m3_sleep.requested(),m3_sleep.slept(),(unsigned long)m3_sleep.errors());
    const auto date=picocalc::clock::get();
    std::printf("RUNTIME=%s USB_SCREEN=%s SCREEN_FRAMES=%lu SCREEN_ERRORS=%lu SLEEP=%u RTC=%04d-%02d-%02dT%02d:%02d:%02d RTC_SET=%u RTC_PPM=%d\n",
        services.runtime_name(),remote_screen.attached()?"ATTACHED":remote_screen.enabled()?"OFFER":"OFF",
        (unsigned long)remote_screen.frames(),(unsigned long)remote_screen.errors(),power.asleep(),date.year,date.month,date.day,date.hour,date.minute,date.second,
        picocalc::clock::configured(),picocalc::clock::calibration());
    char script_row[65]; picocalc::script::text_row(0, script_row, sizeof(script_row));
    std::printf("M61_ACTIVE=%u SUSPENDED=%u DISPLAY=%u COLS=%u ROWS=%u FONT=%u TEXT=[%s]\n", m61_text::active(), m61_text::calculator_suspended(), m61_text::display_owned(), picocalc::script::columns(), picocalc::script::rows(), picocalc::script::font_active(), script_row);
    std::printf("MSC_SD_READ_US=%llu COMMANDS=%lu MAX_READ_US=%lu MAX_READ_BYTES=%lu MAX_READ_LBA=%lu ACTIVE_BYTES=%lu ACTIVE_LBA=%lu\n",
        (unsigned long long)usb.sd_read_us, (unsigned long)usb.read_commands, (unsigned long)usb.max_read_us,
        (unsigned long)usb.max_read_bytes, (unsigned long)usb.max_read_lba,
        (unsigned long)usb.active_read_bytes, (unsigned long)usb.active_read_lba);
}
void usb_service() {
    // PMU covers the case USB-C; VBUS also detects power at Pico Micro-USB.
    // This only caches intent. The panel changes SPI between completed frames.
    panel.power_supply(keyboard.battery(),gpio_get(PICO_VBUS_PIN));
    if(!sleep_clocks.active())compute_clock::poll(millis());
    picocalc::diagnostics::Scope measure(picocalc::diagnostics::Point::USB);
    const u64 now=time_us_64();
    if(last_usb_service && now-last_usb_service>max_usb_gap) max_usb_gap=(u32)(now-last_usb_service);
    last_usb_service=now;
    if(sleep_clocks.usb_available()) tud_task_ext(0, false);
    picocalc::diagnostics::feed_watchdog();
    // A native frame has 80 rectangles. Sending one per MK61 microcode cycle
    // makes the idle calculator much slower to mirror than a foreground APP.
    // Drain a bounded burst, yielding immediately to incoming commands/keys.
    const u64 tx_until=time_us_64()+4000;
    for(unsigned packet=0;packet<4096;++packet) {
        remote_screen.tick((u32)(time_us_64()/1000),tud_cdc_connected() && !picocalc::files::usb_active());
        if(!remote_screen.holds_frame() || time_us_64()>=tx_until || tud_cdc_available()) break;
        if(sleep_clocks.usb_available()) tud_task_ext(0,false);
    }
    static u64 next_rtc=0;
    if(now>=next_rtc || picocalc::clock::alarm_pending()) {
        picocalc::clock::service();next_rtc=now+1000000;
        unsigned alarm;
        while(picocalc::clock::take_alarm(alarm)) { wake(now);notification_tone(1000);std::printf("RTC_ALARM=%c\n",'A'+alarm); }
    }
}
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((noinline,optimize("Os")))
#endif
bool key_event(picocalc::KeyEvent& event) {
    if(keyboard.poll(event)) physical_event=true;
    else if(remote_screen.key(event)) physical_event=false;
    else return false;
    // PMU keys have no release. Never latch one in an APP's held-key bitmap,
    // or deliver it to an editor, running script or calculator key queue.
    if(event.code==picocalc::POWER_BUTTON) {
        if(event.pressed()) input(event.code,physical_event);
        return false;
    }
    picocalc::controls::event(event,physical_event?picocalc::controls::Source::PHYSICAL:picocalc::controls::Source::REMOTE);
    return true;
}
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((noinline,optimize("Os")))
#endif
bool apply_sleep() {
    if(power.asleep()==sleep_applied || !panel_ready || keyboard.transaction_pending()) return false;
    sleep_applied=power.asleep();
    if(sleep_applied) {
        save_settings();picocalc::script::tone(0,0);picocalc::script::led_stop();
        panel.sleep(true);keyboard.backlight(0,0);keyboard.idle(true);
        // A cooperative APP can own timer/DMA callbacks; USB export can own
        // an SD transfer. Pause foreground execution without reclocking those
        // live peripherals or cancelling their state/ownership.
        if(!services.running() && !picocalc::files::usb_active() && !picocalc::audio_stream::active()) sleep_clocks.enter();
        keyboard.clock_changed();
    } else {
        sleep_clocks.leave();keyboard.clock_changed();keyboard.idle(false);
        panel.sleep(false);screen.invalidate();keyboard.backlight(ui.settings().lcd_backlight,ui.settings().key_backlight);
    }
    return true;
}
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((noinline,optimize("Os")))
#endif
void wait_for_wake() {
    // Keep the caller's APP/VM stack and buffers in place. Only system I/O,
    // RTC wake and keyboard polling run until the wake event is consumed.
    while(power.asleep()) {
        if(sleep_clocks.refresh()) keyboard.clock_changed();
        usb_service();
        if(!power.asleep()) break;
        picocalc::KeyEvent event{};
        if(key_event(event) && event.pressed()) input(event.code,physical_event);
        if(!power.asleep()) break;
        const bool exclusive=terminal.input_active();
        int c=picocalc::console::read(exclusive,sleep_clocks.usb_available());
        if(c>=0 && picocalc::console::input_usb()) c=remote_screen.receive((u8)c,millis());
        if(c>=0 && picocalc::console::accept(c,exclusive)) {
            if(c==5) report(math_failures);
            else {
                terminal.input_source(picocalc::console::input_usb());
                const int key=terminal.receive((u8)c);
                if(key>=0 && !picocalc::console::routing.skip_lf(c)) input((u8)key,false);
                else if(c<0x1D || c>0x1F) { power.activity(time_us_64());wake(time_us_64()); }
            }
        }
        (void)apply_sleep();
        if(power.asleep()) {
            const u64 now=time_us_64();
            u64 deadline=now+(sleep_clocks.usb_available()?1000:80000);
            if(keyboard.next_poll()>now && keyboard.next_poll()<deadline) deadline=keyboard.next_poll();
            picocalc::idle_until(deadline);
        }
    }
    (void)apply_sleep();
}
bool service_pump(void*, u8& key) {
    if(power.asleep()) { wait_for_wake();return false; }
    const u64 entered=time_us_64();
    static u64 next_service=0;
    // The VM offers a poll every 32 instructions. Device work needs a
    // bounded wall-clock cadence, not another full USB pass each time.
    if(entered<next_service) return false;
    next_service=entered+1000;
    picocalc::diagnostics::Scope measure(picocalc::diagnostics::Point::PUMP);
    usb_service();
    picocalc::script::service_effects();
    const u64 now = time_us_64();
    static u64 next = 0;
    // The color owner already prevents monochrome flushes. Avoid rendering
    // that hidden resident frame too; it otherwise consumes the APP's next
    // CPU/audio slice without putting a single pixel on the panel.
    const u64 frame_started=time_us_64();
    if(panel_ready && !panel.color_active() && !remote_screen.holds_frame() && !picocalc::io_worker::frame_pending() && frame_started >= next) {
        screen.render(display_snapshot(), keyboard.online(), &ui, &services,keyboard.battery()); if((screen.presentation_pending() || panel.needs_refresh()) && panel.flush(screen)) screen.presented(); next = picocalc::FrameSchedule::next(frame_started);
    }
    picocalc::KeyEvent event{};
    if(key_event(event) && event.pressed()) {
        key = event.code;
        if(!services.native_loading()) key_click();
        if(physical_event) { ++physical_keys;last_physical_key=key; } last_activity=now;power.activity(now);return true;
    }
    if(power.asleep()) { wait_for_wake();return false; }
    const bool exclusive=terminal.input_active();
    int c = picocalc::console::read(exclusive,sleep_clocks.usb_available());
    if(c>=0 && picocalc::console::input_usb()) c=remote_screen.receive((u8)c,(u32)(now/1000));
    if(c<0 || !picocalc::console::accept(c,exclusive)) return false;
    if(c == 5) { report(math_failures); return false; }
    terminal.input_source(picocalc::console::input_usb());
    c=terminal.receive((u8)c);
    if(c<0) return false;
    if(c != PICO_ERROR_TIMEOUT) {
        const bool skip=picocalc::console::routing.skip_lf(c);
        if(!skip) {
            if(c==picocalc::POWER_BUTTON) { input((u8)c,false);wait_for_wake();return false; }
            // A key-release listener above may already have advanced the
            // input clock. Timestamp this serial pulse at its delivery time.
            key=(u8)c;picocalc::controls::pulse(key,millis());power.activity(now);
            return true;
        }
    }
    return false;
}
} // namespace

int main() {
    picocalc::cosmic_clock::bootstrap();
    picocalc::cosmic_clock::idle_check([] { return !services.active() && calculator.idle() && !core_61::is_RUN() && !picocalc::files::usb_active(); });
    picocalc::initialize_heap();
    picocalc::firmware::enforce();
    picocalc::Settings settings;
    if(picocalc::load_device_settings(settings)) settings_status = "LOADED";
    (void)compute_clock::configure(settings.compute_profile);
    picocalc::diagnostics::initialize();
    mark_stack();
    watchdog_enable(8000, true);
    picocalc::diagnostics::watchdog_started(8000);
    const tusb_rhport_init_t usb_init{TUSB_ROLE_DEVICE, TUSB_SPEED_FULL};
    tusb_init(0, &usb_init);
    stdio_init_all();
    sleep_clocks.init();
    picocalc::clock::init();
    remote_screen.init({nullptr,
        [](void*) { return (unsigned)tud_cdc_write_available(); },
        [](void*,const u8* data,unsigned size) { const unsigned n=tud_cdc_write(data,size);tud_cdc_write_flush();return n; },
        [](void*,u8* frame) { screen.render(display_snapshot(),keyboard.online(),&ui,&services,keyboard.battery());screen.logical_frame(ui,services,frame); },
        [](void*) {
            screen.render(display_snapshot(),keyboard.online(),&ui,&services,keyboard.battery());
            if(panel_ready && !power.asleep()) if((screen.presentation_pending() || panel.needs_refresh()) && panel.flush(screen)) screen.presented();
        },
        [](void*,unsigned x,unsigned page,u8* out,unsigned count) {
            for(unsigned i=0;i<count;++i) {
                u8 bits=0;for(unsigned y=0;y<8;++y) if(screen.pixel(x+i,page*8+y)) bits|=(u8)(1U<<y);out[i]=bits;
            }
        }});
    // Process enumeration before the core's boot probes and the card's
    // potentially slow power-up. No USB worker runs in an interrupt: MSC
    // callbacks and FatFs must stay on the same foreground core.
    const u64 enumerate_until = time_us_64() + 500000;
    while(time_us_64() < enumerate_until) { tud_task_ext(0, false); picocalc::diagnostics::feed_watchdog(); }
    keyboard.init();
    picocalc::psram::init();picocalc::buffers::init();picocalc::external_cache::init();
    calculator.init();
    ui.init(settings);
    services.set_ui(ui);
    picocalc::clock::calibrate(settings.rtc_ppm);
    picocalc::clock::restore_alarms(settings.alarm_epoch,settings.alarm_flags);
    services.set_pump(service_pump, nullptr);
    services.set_color_display([](void* context,u32 operation,const void* payload) {
        if(operation>=MK61_COLOR_SCRATCH_BEGIN && operation<=MK61_COLOR_SCRATCH_RELEASE) {
            if(!panel.color_active() || remote_screen.attached() || remote_screen.holds_frame()) {
                screen.restore_scratch();return u32(0);
            }
            return screen.color_scratch(operation,*static_cast<const mk61_service_color_scratch*>(payload));
        }
        if(operation==MK61_COLOR_END) screen.restore_scratch();
        return ((picocalc::Panel*)context)->color(operation,payload);
    },&panel);
    terminal.init({nullptr,
        [](void*,const char* text,unsigned n) { picocalc::console::write(text,n); },
        [](void*) { usb_service();picocalc::script::service_effects();if(!m61_text::calculator_suspended()) calculator.tick(m61_text::active() && m61_text::display_owned(),true); },
        [](void*,u8 id,const char* args) {
            if(id==CMD_IDENTITY) {
                char uid[2*PICO_UNIQUE_BOARD_ID_SIZE_BYTES+1];pico_get_unique_board_id_string(uid,sizeof(uid));
                std::printf("MK61S PicoCalc %s CPU=RP2040 UID=%s FLASH=2097152\n",picocalc::VERSION,uid);return true;
            }
            if(id==CMD_USB_SCREEN) {
                if(*args && std::strcmp(args,"on") && std::strcmp(args,"off")) return false;
                remote_screen.enable(std::strcmp(args,"off")!=0);ui.calculator_page();return true;
            }
            if(id==CMD_DFU || id==CMD_RESET) {
                if(id==CMD_DFU && !std::strcmp(args,"status")) {
                    char text[512];const unsigned n=picocalc::firmware::report(text,sizeof(text),true);
                    std::puts("BOOTLOADER=RP2040 ROM UF2");std::printf("%.*s",(int)n,text);return true;
                }
                if((id==CMD_DFU && *args) || (id==CMD_RESET && std::strcmp(args,"now")) || services.running() || picocalc::files::usb_active()) return false;
                save_settings();
                if(id==CMD_DFU) {begin_bootloader();return true;}
                picocalc::io_worker::drain();stdio_flush();picocalc::psram::prepare_reset();
                watchdog_reboot(0,0,10);
                for(;;) tight_loop_contents();
            }
            if(id==CMD_DISPLAY) {
                const bool wide8=!std::strcmp(args,"rasterwide0") || !std::strcmp(args,"rasterwide1");
                const bool adaptive=!std::strcmp(args,"rasterpioauto");
                const bool pio=adaptive || !std::strcmp(args,"rasterpio0") || !std::strcmp(args,"rasterpio25") || !std::strcmp(args,"rasterpio31");
                if(pio || wide8 || !std::strcmp(args,"raster16c0") || !std::strcmp(args,"raster16c1")) {
                    if(services.active() || m61_text::active() || picocalc::files::usb_active() ||
                       remote_screen.attached() || !calculator.idle() || core_61::is_RUN()) return false;
                    if(pio) {
                        if(!panel.set_raster_pio(args[9]=='0'?0:args[9]=='2'?25000000:31250000,adaptive)) return false;
                        std::printf("LCD_RASTER_PIO_HZ=%lu\n",(unsigned long)panel.raster_pio_hz());
                    } else if(wide8) {
                        if(!panel.set_raster_wide(args[10]=='1')) return false;
                        std::printf("LCD_WIDE8_FAST=%u\n",panel.raster_wide_enabled());
                    } else {
                        if(!panel.set_raster16(args[9]=='1')) return false;
                        std::printf("LCD_16C_FAST=%u\n",panel.raster16_enabled());
                    }
                    return true;
                }
                if(!std::strcmp(args,"buffers")) {
                    if(services.active() || m61_text::active() || picocalc::files::usb_active() ||
                       remote_screen.attached() || !calculator.idle() || core_61::is_RUN()) return false;
                    const auto result=picocalc::buffers::self_test(usb_service);
                    std::printf("BUFFER_TEST=%s BYTES=%lu ALLOCATED=%lu WRITE_US=%lu READ_US=%lu MODE=%s\n",
                        result.passed?"PASS":"FAIL",(unsigned long)result.bytes,(unsigned long)result.allocation,
                        (unsigned long)result.write_us,(unsigned long)result.read_us,
                        picocalc::psram::statistics().qpi?"QPI":"SPI");
                    return result.passed;
                }
                if(!std::strcmp(args,"test")) {
                    if(services.active() || m61_text::active() || picocalc::files::usb_active() ||
                       remote_screen.attached() || !calculator.idle() || core_61::is_RUN()) return false;
                    picocalc::io_worker::drain();
                    picocalc::external_cache::suspend();picocalc::language_cache::discard();
                    if(shared_memory::buffer_statistics().external_active) {
                        picocalc::external_cache::init();return false;
                    }
                    const u64 started=time_us_64();
                    const bool memory=picocalc::psram::self_test(usb_service);
                    const u32 crc=picocalc::dma_support::crc32((const u8*)"123456789",9);
                    const bool cached=picocalc::external_cache::init();
                    std::printf("HARDWARE_TEST=%s PSRAM_BYTES=%lu PSRAM_US=%lu CRC32=%08lX CACHE=%u\n",
                        memory && crc==0xCBF43926U && cached?"PASS":"FAIL",
                        (unsigned long)picocalc::psram::CAPACITY,(unsigned long)(time_us_64()-started),
                        (unsigned long)crc,cached);
                    return memory && crc==0xCBF43926U && cached;
                }
                if(!std::strcmp(args,"reinit")) { panel_ready=false;return true; }
                if(!std::strcmp(args,"on")) { wake(time_us_64());return true; }
                if(!std::strcmp(args,"off") && !services.active() && !m61_text::active() && calculator.idle() && !core_61::is_RUN()) { power.sleep();return true; }
                if(!*args || !std::strcmp(args,"status")) { report(math_failures);return true; }
                return false;
            }
            if(id==CMD_VFAT_LOG) { report(math_failures);return !*args; }
            if(id==CMD_DISASM) { if(*args) return false;ui.program_view();return true; }
            return false;
        }});
    picocalc::script::attach(calculator, services);
    picocalc::script::text_profile({settings.text_rows,settings.text_width,settings.text_height,settings.text_gap});
    picocalc::script::memory_mode(settings.memory);
    calculator.set_memory_mode(settings.memory);
    core_61::configure_random_seed(settings.random != 0, get_rand_64());
    math_failures = picocalc::math_self_test();
    report(math_failures);
    (void)picocalc::files::mount();
    (void)picocalc::diagnostics::persist_crash();
    u64 next_frame = 0;
    u64 next_classic_step = 0;
    bool foreground_was_active=false;
    bool usb_force_warning_drawn=false;
    u64 usb_retry = time_us_64() + 3000000;
    last_activity = time_us_64();
    power.activity(last_activity);
    u32 settings_revision = ui.settings_revision();
    u8 applied_memory = settings.memory, applied_random = settings.random;
    u8 applied_lcd = 0, applied_keys = 255;
    picocalc::Settings applied_profile=settings;
    char previous_indicator[INDICATOR_STRING_LENGTH] = {};
    for(;;) {
        picocalc::diagnostics::context(power.asleep()?picocalc::diagnostics::State::SLEEP:
            picocalc::files::usb_active()?picocalc::diagnostics::State::USB_DISK:
            m61_text::active()?picocalc::diagnostics::State::M61:
            ui.page()==picocalc::Page::CALCULATOR?picocalc::diagnostics::State::CALCULATOR:
            picocalc::diagnostics::State::MENU);
        if(sleep_clocks.refresh()) keyboard.clock_changed();
        usb_service();
        if(sleep_clocks.usb_available() && !tud_mounted() && time_us_64() >= usb_retry) {
            tud_disconnect();
            sleep_ms(10);
            tud_connect();
            usb_retry = time_us_64() + 5000000;
        }
        picocalc::KeyEvent event{};
        if(key_event(event)) {
            const bool captured = !services.active() &&
                ui.page()==picocalc::Page::CALCULATOR && picocalc::script::input(event);
            if(captured) {
                calculator.wake_core();power.activity(time_us_64());
                if(event.pressed()) {
                    last_activity=time_us_64();key_click();
                    if(physical_event) { ++physical_keys;last_physical_key=event.code; }
                }
            } else if(event.pressed()) input(event.code,physical_event);
        }
        if(!keyboard.online()) panel_ready = false;
        if(keyboard.online() && !panel_ready && !keyboard.transaction_pending()) {
            if(!picocalc::psram::ready() && picocalc::psram::init()) picocalc::external_cache::init();
            keyboard.backlight(ui.settings().lcd_backlight, ui.settings().key_backlight);
            applied_lcd = ui.settings().lcd_backlight;
            applied_keys = ui.settings().key_backlight;
            panel.init();
            screen.invalidate();
            panel_ready = true;
            next_frame = 0;
            std::puts("PICOCALC PANEL INITIALIZED KBD=OK");
        }
        // Raw keys keep the original short burst. A shell line must not need
        // thirty full emulator cycles before it can acknowledge a file chunk.
        // Both modes have a fixed bound and yield to the core every loop.
        const unsigned input_budget=terminal.raw()?8U:terminal_core::INPUT_CAPACITY;
        for(unsigned i = 0; i < input_budget; ++i) {
            const bool exclusive=terminal.input_active();
            int c = picocalc::console::read(exclusive,sleep_clocks.usb_available());
            if(c < 0) break;
            if(picocalc::console::input_usb()) c=remote_screen.receive((u8)c,millis());
            if(c<0 || !picocalc::console::accept(c,exclusive)) continue;
            if(c == 5 || (!screen.bootloader_pending() && terminal.raw() && !services.active() && (c == '?' || c == 'm'))) {
                if(c == 'm') math_failures = picocalc::math_self_test();
                report(math_failures);
            } else if(screen.bootloader_pending()) {
                continue;
            } else if(c == '!' && terminal.raw() && !services.active()) {
                std::puts("Entering RP2040 USB BOOTSEL");
                begin_bootloader();
            } else {
                terminal.input_source(picocalc::console::input_usb());
                const int key=terminal.receive((u8)c);
                const bool skip=picocalc::console::routing.skip_lf(c);
                if(key>=0 && !skip) {
                    if(key!=picocalc::POWER_BUTTON) picocalc::controls::pulse((u8)key,millis());
                    input((u8)key,false);
                }
                else if(c<0x1D || c>0x1F) { power.activity(time_us_64());if(power.asleep()) wake(time_us_64()); }
            }
            if(c>=0x1D && c<=0x1F) break;
            if(terminal.pending()) break;
        }
        terminal.tick();
        const u64 now = time_us_64();
        if(apply_sleep()) next_frame=0;
        if(power.asleep()) {
            u64 deadline=time_us_64()+(sleep_clocks.usb_available()?1000:80000);
            if(keyboard.next_poll()>time_us_64() && keyboard.next_poll()<deadline) deadline=keyboard.next_poll();
            picocalc::idle_until(deadline);continue;
        }
        ui.sync_alarms();
        if(ui.settings_revision() != settings_revision) {
            settings_revision = ui.settings_revision();
            settings_dirty = true;
            settings_status = "PENDING";
            save_at = now + 1000000;
            picocalc::clock::calibrate(ui.settings().rtc_ppm);
        }
        const auto& current = ui.settings();
        if(current.text_rows!=applied_profile.text_rows || current.text_width!=applied_profile.text_width ||
            current.text_height!=applied_profile.text_height || current.text_gap!=applied_profile.text_gap) {
            picocalc::script::text_profile({current.text_rows,current.text_width,current.text_height,current.text_gap});
            applied_profile=current;
        }
        if(applied_memory != current.memory) {
            m61_text::cancel();
            calculator.set_memory_mode(current.memory);
            picocalc::script::memory_mode(current.memory);
            applied_memory = current.memory;
        }
        if(applied_random != current.random) {
            core_61::configure_random_seed(current.random != 0, get_rand_64());
            applied_random = current.random;
        }
        if(keyboard.online() && !keyboard.transaction_pending() &&
           (applied_lcd != current.lcd_backlight || applied_keys != current.key_backlight)) {
            keyboard.backlight(current.lcd_backlight, current.key_backlight);
            applied_lcd = current.lcd_backlight;
            applied_keys = current.key_backlight;
        }
        picocalc::script::service_effects();
        const bool foreground_active=services.active() || m61_text::active();
        if(foreground_active!=foreground_was_active) { calculator.wake_core();foreground_was_active=foreground_active; }
        if(picocalc::files::usb_active() || screen.bootloader_pending() || m61_text::calculator_suspended()) {
            // A single host READ can span thousands of sectors. Running one
            // whole MK61 microcode step between each 512-byte USB packet
            // exceeds the host's SCSI deadline on RP2040. USB owns this loop.
            next_classic_step = 0;
        } else if(current.classic_speed && core_61::is_RUN() && calculator.idle()) {
            if(!next_classic_step) next_classic_step = now + 1153846; // Shared CLASSIC cadence: 15/13 s.
            if(now >= next_classic_step) { calculator.tick(); next_classic_step = now + 1153846; }
        } else { next_classic_step = 0; calculator.tick(m61_text::active() && m61_text::display_owned(),true); }
        if(settings_dirty && now >= save_at && calculator.idle() && !core_61::is_RUN() && !picocalc::files::usb_active()) save_settings();
        services.tick();
        if(services.take_calculator_request()) ui.calculator_page();
        if(!picocalc::files::usb_active() && !services.active()) {
            picocalc::diagnostics::Scope measure(picocalc::diagnostics::Point::M61);
            m61_text::service();
        }
        static bool script_was_active = false;
        if(m61_text::active() && !script_was_active && !services.active()) ui.calculator_page();
        script_was_active = m61_text::active();
        const auto action = ui.take_action();
        if(action==picocalc::Action::USB_SCREEN) {
            remote_screen.enable(!remote_screen.enabled());ui.calculator_page();
        } else if(action==picocalc::Action::SLEEP) {
            if(!core_61::is_RUN() && calculator.idle() && !services.active() && !m61_text::active() && !picocalc::files::usb_active() && !remote_screen.attached()) power.sleep();
        } else if(action == picocalc::Action::RESET) {
            m61_text::cancel();
            calculator.init();
            ui.init();
            picocalc::clock::restore_alarms(ui.settings().alarm_epoch,ui.settings().alarm_flags);
            settings_revision = ui.settings_revision();
            settings_dirty = true;
            save_settings();
        } else if(action >= picocalc::Action::USB_DISK) {
            services.open(action, ui.settings().russian, calculator);
            if(picocalc::files::usb_active()) { max_usb_gap = 0; last_usb_service = time_us_64(); }
        } else if(action == picocalc::Action::BOOTLOADER) {
            save_settings();begin_bootloader();
        } else if(action != picocalc::Action::NONE) {
            save_settings();
            picocalc::io_worker::drain();picocalc::psram::prepare_reset();
            watchdog_reboot(0, 0, 10);
            for(;;) tight_loop_contents();
        }
        if(power.due(time_us_64(),current.sleep_minutes,screen.bootloader_pending() || core_61::is_RUN() || !calculator.idle() || services.active() || m61_text::active() || picocalc::files::usb_active() || remote_screen.attached())) power.sleep();
        const u64 frame_started=time_us_64();
        if(frame_started >= next_frame) {
            const auto& usb=picocalc::usb::counters();
            screen.animation_tick((u32)(frame_started/1000),usb.reads,usb.writes);
            // LCD owns an immutable snapshot until completion. Prepare the
            // newest frame when it is free; no hidden render or frame backlog.
            // A stalled MSC read must not hide the warning or its dismissal.
            const bool usb_force_warning=services.usb_force_confirmation();
            if((!picocalc::files::usb_active() || !usb.active_read_bytes || usb_force_warning!=usb_force_warning_drawn) && panel_ready &&
               (!remote_screen.holds_frame() || screen.bootloader_pending()) && !picocalc::io_worker::frame_pending()) {
                const auto model = display_snapshot();
                if(calculator_visible() && std::strcmp(previous_indicator, model.indicator) != 0) {
                    std::memcpy(previous_indicator, model.indicator, sizeof(previous_indicator));
                    std::printf("X=[%s]\n", model.indicator);
                }
                screen.render(model, keyboard.online(), &ui, &services,keyboard.battery());
                if((screen.presentation_pending() || panel.needs_refresh()) && panel.flush(screen)) {
                    screen.presented();
                    usb_force_warning_drawn=usb_force_warning;
                }
                next_frame = picocalc::FrameSchedule::next(frame_started);
            }
        }
        if(screen.bootloader_pending() &&
           ((screen.bootloader_ready() && panel_ready && !screen.presentation_pending() && !picocalc::io_worker::frame_pending()) ||
            screen.bootloader_timed_out())) {
            // The final instructions are on the actual panel before ROM takes
            // over. No animation can run inside ROM; a missing panel never
            // prevents emergency recovery through BOOTSEL.
            picocalc::io_worker::drain();stdio_flush();picocalc::psram::prepare_reset();
            reset_usb_boot(0,0);
            for(;;) tight_loop_contents();
        }
        // Running programs, held emulated keys and foreground services retain
        // their execution cadence. A settled calculator/menu can wait for the
        // nearest keyboard/UI deadline; USB remains serviced at least each ms.
        if(calculator.idle() && !core_61::is_RUN() &&
           !services.running() && !m61_text::active() && !picocalc::files::usb_active() && !remote_screen.attached()) {
            const u64 at=time_us_64();
            u64 deadline=at+(sleep_clocks.usb_available()?1000:16000);
            if(next_frame>at && next_frame<deadline) deadline=next_frame;
            if(keyboard.next_poll()>at && keyboard.next_poll()<deadline) deadline=keyboard.next_poll();
            picocalc::idle_until(deadline);
        } else tight_loop_contents();
    }
}
