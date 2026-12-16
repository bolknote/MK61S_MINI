// Host-only KV layouts. Each row is [K0,K1,V0,V1,optional scales].
// The channel scales are frozen before evaluation. No future key is observed.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace study {
using byte = std::uint8_t;
enum Kind { F32, HALF, K8V32, K8V16, K8V8, K8V8_Q };
static std::vector<byte> storage;
static unsigned kind, row_size, v_width, degree;
static float scales[640], coefficients[40][5];
static bool calibrating;
static std::uint64_t clipped, keys;
static std::uint16_t trace[1024];
static unsigned used;

template<class T> inline void store(byte *p, T x) { std::memcpy(p,&x,sizeof x); }
template<class T> inline T get(const byte *p) { T x; std::memcpy(&x,p,sizeof x); return x; }
inline int quant(float y) {
    return static_cast<int>(std::nearbyint(std::max(-127.f,std::min(127.f,y))));
}

extern "C" int configure(unsigned format, const float *k, unsigned n, const float *c) {
    if (format > K8V8_Q || n>4 || (n && !c) || (format>=K8V32 && !k)) return -1;
    kind=format; degree=n; clipped=keys=used=0;
    v_width=kind>=K8V8 ? 1 : (kind==HALF || kind==K8V16 ? 2 : 4);
    row_size=kind==F32 ? 512 : kind==HALF ? 256 : 64+64*v_width+(v_width==1?8:0);
    if(k) {
        for(int i=0;i<640;++i) {
            if (!(k[i]>0) || !std::isfinite(k[i])) return -1;
            scales[i]=k[i];
        }
    }
    if(n) std::memcpy(coefficients,c,sizeof coefficients);
    storage.assign(kind==F32 ? 0 : 10*1024*row_size,0);
    return 10240*row_size+(kind>=K8V32 ? sizeof(scales) : 0);
}
extern "C" void calibration(int begin, float *k) {
    calibrating=begin;
    if(begin) std::fill_n(scales,640,0.f);
    else for(unsigned i=0;i<640;++i) k[i]=std::max(scales[i]/127.f,1.e-12f);
}
extern "C" void key_stats(std::uint64_t *p) { p[0]=clipped; p[1]=keys; }
extern "C" unsigned copy_tokens(std::uint16_t *p) {
    std::copy_n(trace,used,p);
    return used;
}

inline void put(unsigned layer, unsigned t, const float *k, const float *v, float *q) {
    const unsigned base=64*layer;
    if(calibrating)
        for(unsigned j=0;j<64;++j) scales[base+j]=std::max(scales[base+j],std::fabs(k[j]));
    if(kind==F32) return;
    auto *p=storage.data()+(layer*1024+t)*row_size;
    if(kind==HALF) {
        for(unsigned j=0;j<64;++j) {
            store<_Float16>(p+2*j,k[j]); store<_Float16>(p+128+2*j,v[j]);
        }
        return;
    }
    keys+=64;
    for(unsigned j=0;j<64;++j) {
        const float s=scales[base+j], f=k[j]/s;
        clipped+=std::fabs(f)>=127.5f;
        store<std::int8_t>(p+j,quant(f));
        if(kind==K8V8_Q) {
            // Both GQA queries use this key. Move the scale out of the scan.
            const unsigned h=64*(j/32)+j%32;
            q[h]*=s; q[h+32]*=s;
        }
    }
    if(v_width==4) std::memcpy(p+64,v,256);
    if(v_width==2) for(unsigned j=0;j<64;++j) store<_Float16>(p+64+2*j,v[j]);
    if(v_width==1) for(unsigned h=0;h<2;++h) {
        float m=0;
        for(unsigned j=32*h;j<32*h+32;++j) m=std::max(m,std::fabs(v[j]));
        float s=m>0?m/127.f:1.f;
        store<float>(p+128+4*h,s);
        for(unsigned j=32*h;j<32*h+32;++j) store<std::int8_t>(p+64+j,quant(v[j]/s));
    }
}
inline bool read(unsigned offset, float *dest, unsigned bytes) {
    // The pinned, unshared host loop issues one head at a time.
    if(bytes!=128 || offset%128 || offset>=10240*512) return false;
    const unsigned row=offset/512;
    const byte *p=storage.data()+row*row_size;
    const unsigned h=(offset/128)%2, j0=h*32;
    if(kind==HALF) {
        p+=offset%512/2;
        for(unsigned j=0;j<32;++j) dest[j]=get<_Float16>(p+2*j);
    } else if(offset%512<256) {
        for(unsigned j=0;j<32;++j) {
            float x=get<std::int8_t>(p+j0+j);
            dest[j]=kind==K8V8_Q ? x : x*scales[(row/1024)*64+j0+j];
        }
    } else if(v_width==4) std::memcpy(dest,p+64+4*j0,128);
    else if(v_width==2) {
        for(unsigned j=0;j<32;++j) dest[j]=get<_Float16>(p+64+2*(j0+j));
    } else {
        const float s=get<float>(p+128+4*h);
        for(unsigned j=0;j<32;++j) dest[j]=get<std::int8_t>(p+64+j0+j)*s;
    }
    return true;
}
inline float poly(unsigned layer, unsigned h, float delta) {
    if(delta<=-6.f) return 0.f;
    float u=1.f+delta*(1.f/3);
    const auto *c=coefficients[4*layer+h];
    float y=c[degree];
    for(unsigned i=degree;i;--i) y=y*u+c[i-1];
    return std::max(y,0.f);
}
} // namespace study
