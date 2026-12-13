#ifndef MK61_WIDE_DMA_TRACE_HPP
#define MK61_WIDE_DMA_TRACE_HPP
#include "lcd_chain.hpp"
#include <atomic>
#include <cstdint>
#include <cstring>

namespace picocalc::wide_dma {
enum AudioStep : uint32_t { NONE, RECEIVE, SEND, ENGINE, FLUSH };
struct Event {
    uint32_t at, site, age, audio, descriptor, delay;
};
struct Report {
    uint32_t magic, controls, rendered, max_render_us, nulls, restarts, unmatched;
    uint32_t sites[16];
    Event events[24];
    uint32_t checksum;
};
static_assert(sizeof(Report)==672);
struct State {
    // All writes during playback are on core 1. Only the IRQ writes the
    // producer cursor between arm() and the release of producing.
    std::atomic<uint32_t> mask, producing, audio;
    unsigned control, tx_bit, count, published, slot, height;
    lcd::Segment* segments;
    const uint8_t* source;
    const uint32_t* palette;
    uint16_t* buffers[3];
    Report report;
    Event pending;
    std::atomic<uint32_t> captured;

    void reset() {
        mask.store(0,std::memory_order_release);
        producing.store(0,std::memory_order_release);
        captured.store(0,std::memory_order_relaxed);
        report={};
        report.magic=0x31514457; // WDQ1
    }
    void arm(unsigned tx,unsigned ctrl,lcd::Stream& stream,unsigned next_slot,
             const uint8_t* pixels,const uint32_t* colors,unsigned rows,
             uint16_t* a,uint16_t* b,uint16_t* c,bool refill) {
        control=ctrl;
        tx_bit=1u<<tx;
        count=stream.count;
        segments=stream.segments;
        published=2;
        slot=next_slot;
        source=pixels;
        height=rows;
        palette=colors;
        buffers[0]=a;
        buffers[1]=b;
        buffers[2]=c;
        captured.store(0,std::memory_order_relaxed);
        producing.store(refill && count>2,std::memory_order_relaxed);
        mask.store(tx_bit|(1u<<ctrl),std::memory_order_release);
    }
    void disarm() {
        mask.store(0,std::memory_order_release);
        producing.store(0,std::memory_order_release);
    }
    void capture(uint32_t now,uint32_t mark,unsigned index) {
        const auto site=mark&15u;
        pending={now,site,mark?((now-(mark>>4))&0x0fffffffu):0,
                 site==6?audio.load(std::memory_order_relaxed):0,index,0};
        ++report.nulls;
        captured.store(1,std::memory_order_release);
        producing.store(0,std::memory_order_release);
    }
    void restart(unsigned index,uint32_t now) {
        Event e{now,0,0,0,index,0};
        if(captured.load(std::memory_order_acquire) && pending.descriptor==index) {
            e=pending;
            e.delay=now-e.at;
        } else ++report.unmatched;
        captured.store(0,std::memory_order_release);
        ++report.sites[e.site];
        if(report.restarts<24) report.events[report.restarts]=e;
        ++report.restarts;
    }
    // A control completion means the TX channel has loaded another block.
    // At the start of block N, N-1 is free for N+2. The two already
    // published blocks bridge the IRQ, even if a completion is coalesced.
    template<class Clock>
    __attribute__((always_inline)) inline void refill(unsigned loaded,Clock now) {
        if(!producing.load(std::memory_order_relaxed)) return;
        if(loaded>published) {
            producing.store(0,std::memory_order_release);
            return;
        }
        // Coalesced completions can free two slots in one IRQ.
        while(published<count && published<=loaded+1) {
            const uint32_t begin=now();
            const unsigned first=published*lcd::STRIP_ROWS;
            const unsigned rows=height-first<lcd::STRIP_ROWS?height-first:lcd::STRIP_ROWS;
            const unsigned pixels=rows*lcd::WIDTH;
            const auto* in=source+first*(lcd::WIDTH/2);
            auto* out=static_cast<uint8_t*>(__builtin_assume_aligned(buffers[slot],4));
            for(unsigned i=0;i<pixels/2;++i) {
                const uint32_t pair=palette[in[i]];
                __builtin_memcpy(out+4*i,&pair,4);
            }
            auto& desc=segments[published];
            desc.count=pixels;
            std::atomic_thread_fence(std::memory_order_release);
            desc.source=reinterpret_cast<uintptr_t>(out);
            std::atomic_thread_fence(std::memory_order_release);
            if(++slot==3) slot=0;
            ++published;
            ++report.rendered;
            const uint32_t elapsed=now()-begin;
            if(elapsed>report.max_render_us) report.max_render_us=elapsed;
        }
        if(published==count) producing.store(0,std::memory_order_release);
    }
    template<class Clock,class Mark>
    __attribute__((always_inline)) inline void interrupt(uint32_t bits,unsigned loaded,Clock now,Mark mark) {
        // A quiet TX IRQ denotes a null trigger. Only the null after the
        // last descriptor is normal. Capture the interrupted scope before
        // the foreground has time to leave it and restart the channel.
        if(!loaded || loaded>count) return;
        if(bits&tx_bit) capture(now(),mark(),loaded-1);
        if(bits&(1u<<control)) {
            ++report.controls;
            refill(loaded,now);
        }
    }
};
extern State state;
uint32_t worker_mark();
}
#endif
