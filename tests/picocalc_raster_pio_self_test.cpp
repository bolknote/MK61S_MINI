// Execute the assembled PIO loop against replicated 16-bit DMA writes.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>
#define PICO_NO_HARDWARE 1
#include "lcd_raster.pio.h"
constexpr unsigned PICO_DEFAULT_SPI_SCK_PIN=10,PICO_DEFAULT_SPI_TX_PIN=11;
constexpr unsigned GPIO_FUNC_PIO0=6,GPIO_FUNC_SPI=1,PIO_FDEBUG_TXSTALL_LSB=24,clk_sys=5,pio_pindirs=4;
static unsigned clock_hz=125000000,mux[12],claimed,enabled,pc,divider,header,ticks;
static int available=2,offset=22;
static bool fail_init=false;
struct Registers {
    uint32_t txf[4],rxf[4];
    struct Flags {
        uint32_t bits;
        void operator=(uint32_t mask) { bits&=~mask; }
        operator uint32_t() const { return bits; }
    } fdebug;
} regs{};
using PIO=Registers*;
static PIO pio0=&regs;
constexpr auto lcd_raster_program=lcd_raster_program_instructions;
unsigned clock_get_hz(unsigned clk) { assert(clk==clk_sys);return clock_hz; }
int pio_claim_unused_sm(PIO,bool required) {
    assert(!required && !claimed);
    if(available>=0) ++claimed;
    return available;
}
void pio_sm_unclaim(PIO,int sm) { assert(sm==available && claimed && !enabled);--claimed; }
int pio_add_program(PIO,const uint16_t* const*) { return offset; }
void pio_remove_program(PIO,const uint16_t* const*,int n) { assert(n==offset); }
int lcd_raster_program_get_default_config(int n) { assert(n==offset);return 1; }
void sm_config_set_out_pins(int*,unsigned pin,unsigned count) { assert(pin==11 && count==1); }
void sm_config_set_set_pins(int*,unsigned pin,unsigned count) { assert(pin==10 && count==2); }
void sm_config_set_sideset_pins(int*,unsigned pin) { assert(pin==10); }
void sm_config_set_out_shift(int*,bool right,bool pull,unsigned bits) { assert(!right && pull && bits==16); }
void sm_config_set_clkdiv_int_frac(int*,unsigned whole,unsigned frac) { divider=whole*256+frac; }
static unsigned clock_writes=0;
void pio_sm_set_clkdiv_int_frac8(PIO,int sm,unsigned whole,unsigned frac) {
    assert(enabled && sm==available && pc==lcd_raster_offset_park);
    assert(whole==2 && (frac==0 || frac==128) && divider!=whole*256+frac);
    divider=whole*256+frac;++clock_writes;
}
int pio_sm_init(PIO,int sm,unsigned first,int*) {
    assert(claimed && sm==available && first==offset+lcd_raster_offset_park);
    if(fail_init) return -1;
    pc=first-offset;return 0;
}
unsigned pio_encode_set(unsigned dest,unsigned value) { assert(dest==pio_pindirs && value==3);return 0xe083; }
unsigned pio_encode_sideset(unsigned n,unsigned v) { assert(n==1 && v==1);return 0x1000; }
unsigned pio_encode_jmp(unsigned address) { return address; }
void pio_sm_exec(PIO,int sm,unsigned word) {
    assert(sm==available && pc==lcd_raster_offset_park);
    if(!enabled) { assert(word==0xf083);return; }
    assert(word==0x1000u+offset);pc=0;
}
void pio_sm_set_enabled(PIO,int sm,bool run) { assert(sm==available);enabled=run; }
void gpio_set_function(unsigned pin,unsigned fn) { assert(enabled && pin>=10 && pin<=11);mux[pin]=fn; }
unsigned pio_get_dreq(PIO,unsigned sm,bool write) { return sm+(write?0:4); }
void pio_sm_put(PIO,int sm,uint32_t value) { assert(sm==available && enabled);header=value; }
unsigned pio_sm_get_tx_fifo_level(PIO,int) { return 4; }
uint32_t time_us_32() { return ticks++; }
void tight_loop_contents() { assert(false); }
#include "lcd_raster_pio.hpp"

static void check_strip(unsigned count,unsigned cycles) {
    assert(pc==0 && enabled && mux[10]==6 && mux[11]==6);
    std::vector<uint16_t> expected(count),wire;
    for(unsigned i=0;i<count;++i) expected[i]=uint16_t(i*0x3d1f+count-3);
    unsigned x=0,shift=16,consumed=0,bits=0,word=0,osr=0,pushes=0;
    bool high=true;
    unsigned clock=0,last=0;
    while(pc!=lcd_raster_offset_park) {
        assert(pc<5 && clock<256u*400000);
        unsigned op=lcd_raster_program[pc++];
        bool side=(op&0x1000)!=0;
        op&=~0x1000;
        if(op==0x6030 || op==0x6001) {
            if(shift==16) {
                if(op==0x6030) osr=header;
                else {
                    assert(consumed<count);
                    osr=unsigned(expected[consumed++])*0x10001u;
                }
                shift=0;
            }
            if(op==0x6030) { x=osr>>16;shift=16;assert(side); }
            else {
                assert(high && !side);
                word=(word<<1)|(osr>>31);osr<<=1;++shift;
                if(++bits%16==0) wire.push_back(uint16_t(word));
            }
        } else if((op&~31u)==0x0040) {
            assert(!high && side);
            if(last) assert((clock>>8)-last==cycles);
            last=clock>>8;
            if(x--) pc=op&31;
        } else {
            assert(op==0x8020 && high && side && bits==16*count);
            ++pushes;
        }
        high=side;clock+=divider;
    }
    assert(high && pushes==1 && consumed==count && wire==expected);
    assert(lcd_raster_program[pc]==(0x1000|pc));
}
static void check_default() {
    picocalc::lcd::RasterPio bus;
    assert(bus.hz()==31250000 && !bus.adaptive() && !claimed);
    clock_hz=200000000;assert(!bus.begin(24000000) && !claimed);
    clock_hz=125000000;assert(!bus.begin(12000000) && !claimed);
    available=-1;assert(!bus.begin(24000000) && !claimed);
    available=2;assert(!bus.begin(24000000) && !claimed);
    bus.release();
    offset=-1;assert(!bus.begin(24000000) && !claimed);
    offset=22;bus.release();
    fail_init=true;assert(!bus.begin(24000000) && !claimed && !enabled);
    fail_init=false;bus.release();
    assert(!mux[10] && !mux[11] && !bus.windows());
    for(unsigned n:{2560u,4096u}) {
        assert(bus.begin(24000000) && claimed==1);
        bus.arm(n,false,true);bus.launch();check_strip(n,4);assert(bus.finish());
        bus.end();assert(claimed==1 && !enabled);
    }
    bus.release();
    assert(!claimed && bus.hz()==31250000 && bus.windows()==2 && !clock_writes);
    assert(bus.begin(24000000) && claimed==1);bus.end();bus.release();
    assert(bus.select(0));bus.release();
    assert(!bus.begin(24000000) && !bus.hz() && !claimed);
    std::puts("PASS: fixed 31.25 MHz by default, lazy PIO, SPI fallback, session release and override");
}
int main() {
    check_default();
    picocalc::lcd::RasterPio bus;
    assert(!bus.select(41000000));
    for(unsigned hz:{25000000u,31250000u}) {
        assert(bus.select(hz) && bus.hz()==hz && !claimed);
        clock_hz=200000000;assert(!bus.begin(24000000));
        clock_hz=125000000;assert(!bus.begin(12000000));
        assert(bus.begin(24000000) && !bus.select(0));
        assert(bus.tx_fifo()==regs.txf+2 && bus.rx_fifo()==regs.rxf+2);
        assert(bus.dreq(true)==2 && bus.dreq(false)==6);
        for(unsigned n:{2560u,4096u,2560u}) {
            bus.arm(n,false,true);bus.launch();check_strip(n,hz==25000000?5:4);
            if(n==4096) regs.fdebug.bits|=1u<<26;
            assert(bus.finish()==(n!=4096));
        }
        bus.end();
        assert(!enabled && !bus.active() && mux[10]==1 && mux[11]==1);
    }
    assert(bus.windows()==6 && !clock_writes && !bus.slow() && !bus.changes() && !bus.limited());
    assert(!bus.select(0,true) && !bus.select(25000000,true));
    assert(bus.select(31250000,true) && bus.adaptive() && !claimed);
    for(unsigned n:{2560u,4096u}) {
        assert(bus.begin(24000000) && !bus.select(31250000,false));
        for(unsigned state:{0u,1u,1u,3u,2u,1u}) {
            bus.arm(n,state&1,state&2);
            bus.launch();check_strip(n,state==1?4:5);assert(bus.finish());
        }
        bus.end();
    }
    assert(bus.windows()==18 && bus.slow()==6 && bus.limited()==4 && bus.changes()==7 && clock_writes==8);
    assert(bus.select(31250000,false) && !bus.adaptive() && bus.begin(24000000));
    bus.arm(4096,false,true);bus.launch();check_strip(4096,4);assert(bus.finish());bus.end();
    assert(bus.select(0) && !claimed && !bus.hz());
    std::puts("PASS: adaptive clock at parked strip boundaries, prefill, M3 limits and selector reset");
    std::puts("PASS: PIO words, exact 2560/4096 RGB565, 4/5 clocks per bit, RX token, stalls, mux and SM release");
}
