#ifndef MK61_PICOCALC_LCD_RASTER_PIO_HPP
#define MK61_PICOCALC_LCD_RASTER_PIO_HPP

#include "hardware/clocks.h"
#include "hardware/pio.h"
#include "lcd_raster.pio.h"
#include "pico/stdlib.h"
#include <atomic>

namespace picocalc::lcd {

// Only complete, owned 8/16-row Raster chains use this endpoint.
// Commands, reads and all other jobs stay on SPI1.
class RasterPio {
    static constexpr unsigned sck=PICO_DEFAULT_SPI_SCK_PIN,tx=PICO_DEFAULT_SPI_TX_PIN;
    static_assert(tx==sck+1);
    // Four system clocks per bit at 125 MHz. The CDC override is volatile.
    uint8_t sm_=0,offset_=0,divider_=4;
    bool claimed_=false,unavailable_=false;
    bool active_=false,adaptive_=false,pressure_=false;
    uint8_t current_=0,last_=0;
    std::atomic<uint32_t> windows_{0};
    std::atomic<uint32_t> slow_{0},limited_{0},changes_{0};
    uint32_t stall_bit() const { return 1u<<(PIO_FDEBUG_TXSTALL_LSB+sm_); }
    // Only the first eligible window of a color session needs SDK locks.
    // A busy PIO or full instruction memory leaves the session on SPI1.
    bool claim() {
        const int sm=pio_claim_unused_sm(pio0,false);
        if(sm<0) return false;
        const int offset=pio_add_program(pio0,&lcd_raster_program);
        if(offset<0) { pio_sm_unclaim(pio0,sm);return false; }
        sm_=sm;offset_=offset;claimed_=true;
        return true;
    }
public:
    bool active() const { return active_; }
    uint32_t windows() const { return windows_.load(std::memory_order_relaxed); }
    bool adaptive() const { return adaptive_; }
    uint32_t slow() const { return slow_.load(std::memory_order_relaxed); }
    uint32_t limited() const { return limited_.load(std::memory_order_relaxed); }
    uint32_t changes() const { return changes_.load(std::memory_order_relaxed); }
    uint32_t hz() const { return divider_==4?31250000u:divider_==5?25000000u:0; }

    // After draining the color queue, give PIO0 back to other applications.
    // Preserve the clock selection and cumulative telemetry across sessions.
    void release() {
        if(claimed_) {
            pio_sm_set_enabled(pio0,sm_,false);
            pio_remove_program(pio0,&lcd_raster_program,offset_);
            pio_sm_unclaim(pio0,sm_);
            claimed_=false;
        }
        unavailable_=false;
        last_=0;
    }
    bool select(uint32_t rate,bool adaptive=false) {
        if(active_ || (rate && rate!=25000000 && rate!=31250000) || (adaptive && rate!=31250000)) return false;
        release();
        divider_=rate==25000000?5:rate==31250000?4:0;
        adaptive_=adaptive;
        return true;
    }

    // Both mux changes are made with CS high. Never follow a CPU overclock.
    bool begin(uint32_t spi_hz) {
        if(!divider_ || unavailable_ || spi_hz!=24000000 || clock_get_hz(clk_sys)!=125000000) return false;
        if(!claimed_ && !claim()) { unavailable_=true;return false; }
        auto config=lcd_raster_program_get_default_config(offset_);
        sm_config_set_out_pins(&config,tx,1);
        sm_config_set_set_pins(&config,sck,2);
        sm_config_set_sideset_pins(&config,sck);
        sm_config_set_out_shift(&config,false,true,16);
        // Two instructions per bit. A divider of 2.5 gives alternating
        // two/three-cycle half periods and exactly five cycles per bit.
        current_=last_?last_:divider_;
        sm_config_set_clkdiv_int_frac(&config,2,current_==5?128:0);
        if(pio_sm_init(pio0,sm_,offset_+lcd_raster_offset_park,&config)<0) {
            release();unavailable_=true;return false;
        }
        pio_sm_exec(pio0,sm_,pio_encode_set(pio_pindirs,3)|pio_encode_sideset(1,1));
        pio_sm_set_enabled(pio0,sm_,true);
        gpio_set_function(tx,GPIO_FUNC_PIO0);
        gpio_set_function(sck,GPIO_FUNC_PIO0);
        active_=true;
        return true;
    }
    void end() {
        gpio_set_function(sck,GPIO_FUNC_SPI);
        gpio_set_function(tx,GPIO_FUNC_SPI);
        pio_sm_set_enabled(pio0,sm_,false);
        active_=false;
    }
    unsigned dreq(bool write) const { return pio_get_dreq(pio0,sm_,write); }
    volatile uint32_t* tx_fifo() const { return &pio0->txf[sm_]; }
    const volatile uint32_t* rx_fifo() const { return &pio0->rxf[sm_]; }
    void arm(unsigned pixels,bool prefilled,bool audio_pressure) {
        // The RX completion token follows the last rising edge. The SM is
        // parked with SCK high, including when CS stays low between strips.
        // Never change a divider on a partial strip or restart the clock.
        if(adaptive_) {
            pressure_=audio_pressure;
            const uint8_t next=(prefilled && !audio_pressure)?4:5;
            if(current_!=next) {
                pio_sm_set_clkdiv_int_frac8(pio0,sm_,2,next==5?128:0);
                current_=next;
            }
        }
        pio0->fdebug=stall_bit();
        pio_sm_put(pio0,sm_,(pixels*16u-1u)<<16);
    }
    void launch() {
        // Let DMA supply the first pixel before the initial falling edge.
        // A broken channel must still reach the worker's bounded timeout.
        const uint32_t start=time_us_32();
        while(pio_sm_get_tx_fifo_level(pio0,sm_)<2 && time_us_32()-start<32) tight_loop_contents();
        pio_sm_exec(pio0,sm_,pio_encode_jmp(offset_)|pio_encode_sideset(1,1));
    }
    bool finish() {
        // One writer on the display worker, cumulative counters for CDC.
        if(adaptive_) {
            if(current_==5) slow_.store(slow()+1,std::memory_order_relaxed);
            if(pressure_) limited_.store(limited()+1,std::memory_order_relaxed);
            if(last_ && current_!=last_) changes_.store(changes()+1,std::memory_order_relaxed);
            last_=current_;
        }
        windows_.store(windows()+1,std::memory_order_relaxed);
        return !(pio0->fdebug&stall_bit());
    }
};
}
#endif
