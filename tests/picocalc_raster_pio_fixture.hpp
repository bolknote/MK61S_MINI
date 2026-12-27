#pragma once
#include <cassert>
#include <cstdint>

namespace picocalc {
#ifndef MK61_PICOCALC_M3_AUDIO_HPP
namespace m3_audio { inline bool raster_pressure() { return false; } }
#endif
// Boundary for tests that extract Panel methods without the Pico SDK.
// The endpoint has a single completion token, not one RX word per pixel.
struct RasterPioFixture {
    bool enabled=false,connected=false,starve=false;
    unsigned left=0,completed=0,connections=0;
    uint32_t tx=0,rx=0,rate=0;
    bool automatic=false;
    unsigned preloads=0,releases=0;
    void release() { assert(!connected);++releases; }
    bool select(uint32_t value,bool adapt=false) { automatic=adapt;rate=value;enabled=value!=0;return true; }
    bool adaptive() const { return automatic; }
    uint32_t slow() const { return 0; }
    uint32_t limited() const { return 0; }
    uint32_t changes() const { return 0; }
    uint32_t hz() const { return rate; }
    uint32_t windows() const { return completed; }
    bool active() const { return connected; }
    bool begin(uint32_t hz) {
        assert(!connected);
        if(!enabled || hz!=24000000) return false;
        ++connections;
        return connected=true;
    }
    void end() { assert(connected);connected=false;left=0; }
    unsigned dreq(bool write) const { return write?21:22; }
    uint32_t* tx_fifo() { return &tx; }
    const uint32_t* rx_fifo() { return &rx; }
    void arm(unsigned n,bool prepared,bool) {
        assert(connected && !left && (n==2560 || n==4096));
        left=n;preloads+=prepared;
    }
    void launch() { assert(connected && left); }
    bool finish() { assert(connected && !left);++completed;return !starve; }
};
inline RasterPioFixture raster_pio;
}
