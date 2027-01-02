// SPDX-License-Identifier: BSD-2-Clause-Patent
// Private, single-primary SM-X710 diagnostic. Included after halfTable().
// Never retain a mapping or dereference a previously observed surface.
#pragma once
namespace x710 {
constexpr unsigned Width=2560, Height=1600, Samples=600, History=32;
constexpr unsigned limits[]={0,192,384,576,800,1200,1600};
constexpr unsigned step(unsigned y) {return y<800?8:16;}
constexpr unsigned column(unsigned i) {return 320+640*i;}
static_assert(Samples==4*(800/step(0)+800/step(800)) && column(3)<Width && limits[6]==Height,
              "Recalculate probe storage for the new geometry");
static unsigned region(unsigned y) {
    unsigned i=0;
    while(i<5 && y>=limits[i+1])++i;
    return i;
}
static unsigned color(unsigned row,unsigned col) {
    constexpr unsigned rgb[]={0x345c84,0x427563,0x886446,0x754f78};
    return 0xff000000u | (rgb[col]+row*0x080808u);
}
static inline uint32_t pixel(uint64_t p,const uint8_t *table) {
    const uint32_t r=uint32_t(p)&0xffff,g=uint32_t(p>>16)&0xffff,b=uint32_t(p>>32)&0xffff;
    const uint32_t rv=(r&0x8000)?0:table[r],gv=(g&0x8000)?0:table[g],bv=(b&0x8000)?0:table[b];
    return 0xff000000u|(rv<<16)|(gv<<8)|bv;
}
// Test input half bits independently of the lookup used by the converter.
// Count non-finite samples separately. RGB codes 0..12 are near black.
static bool darkHalf(uint16_t v) {return (v&0x8000) || v<native_half::kEncoded[12];}
static bool darkRGB(unsigned v) {return (v&255)<=12 && ((v>>8)&255)<=12 && ((v>>16)&255)<=12;}

// Mask bit 4*row+column indicates at least half the cell samples were dark.
// Longest contiguous run of >=3 dark samples across a row, end exclusive.
struct Grid {
    unsigned mask,first,end,run;
    uint8_t count[4];
    void add(unsigned y,unsigned bits) {
        const unsigned r=region(y),next=y+step(y);
        for(unsigned i=0;i<4;++i) {
            count[i]+=(bits>>i)&1;
            if(next==limits[r+1]) {
                if(2u*count[i]*step(y)>=next-limits[r])mask|=1u<<(4*r+i);
                count[i]=0;
            }
        }
        if(bits==7 || bits==11 || bits==13 || bits==14 || bits==15) {
            run+=step(y);
            if(run>end-first){first=next-run;end=next;}
        } else run=0;
    }
};
enum Phase : unsigned { Off, Live, Paint, Hold };
struct Record {
    uint64_t time;
    unsigned seq,slot,phase,srcRow,dstRow,writeUs,readUs,invalid,mismatch,diffMask;
    struct Result {unsigned mask,first,end;} grid[3];
};
static Record ring[History];
static unsigned head,busy,writer,misses,aborted;
static uint64_t start;
static unsigned warmup;
static const void *seen[4];
static unsigned slot(const void *ptr) {
    for(unsigned i=0;i<4;++i)if(!seen[i] || seen[i]==ptr){seen[i]=ptr;return i+1;}
    return 0;
}
// SM-X710 has a little-endian BGRA framebuffer. Like the native BGRA
// copy path, issue aligned 64-bit stores only on a compatible mapping.
// All callers use even endpoints. Sampled pixels are converted once.
using StorePair=uint64_t __attribute__((__may_alias__));
static inline uint64_t pack(uint32_t lo,uint32_t hi) {
    return uint64_t(lo)|(uint64_t(hi)<<32);
}
static inline void pairs(const uint64_t *in,volatile uint32_t *out,
                         unsigned begin,unsigned end,const uint8_t *table) {
    auto target=reinterpret_cast<volatile StorePair *>(out);
    for(unsigned x=begin;x<end;x+=2) {
        const uint32_t a=pixel(in[x],table),b=pixel(in[x+1],table);
        target[x/2]=pack(a,b);
    }
}
static_assert(Width%2==0 && column(0)%2==0 && column(1)%2==0 &&
              column(2)%2==0 && column(3)%2==0 && column(3)+1<Width,"paired row bounds");
static unsigned cachedMode,wideFrames,fallbackFrames;
static unsigned mode() {
    auto &cached=cachedMode;
    unsigned m=__atomic_load_n(&cached,__ATOMIC_ACQUIRE);
    if(!m) {
        unsigned xb=0,half=0,dpu=2;
        char tag[32]={};
        PE_parse_boot_argn("xb",&xb,sizeof xb);
        if(xb==1 || xb==2) {
            PE_parse_boot_argn("build-tag",tag,sizeof tag);
            PE_parse_boot_argn("fb-half",&half,sizeof half);
            PE_parse_boot_argn("dpu-scanout",&dpu,sizeof dpu);
        }
        m=3;
        if(half==2 && dpu==0 && ((xb==1 && !strcmp(tag,"X710M163A")) ||
                                (xb==2 && !strcmp(tag,"X710M163B"))))m=xb;
        if(half==2 && dpu==0 && xb==1 && (!strcmp(tag,"X710M164") || !strcmp(tag,"X710M165") || !strcmp(tag,"X710M166") || !strcmp(tag,"X710M1614"))) {
            unsigned xi=0;
            if(PE_parse_boot_argn("xi",&xi,sizeof xi) && (!strcmp(tag,"X710M1614")?(xi==5 || xi==6):xi==1))m=!strcmp(tag,"X710M164")?4:5;
        }
        __atomic_store_n(&cached,m,__ATOMIC_RELEASE);
    }
    return (m==4 || m==5)?1:(m<=2?m:0);
}
static inline bool combined() {
    return mode()==1 && __atomic_load_n(&cachedMode,__ATOMIC_ACQUIRE)>=4;
}
static inline bool wideTest() {
    return __atomic_load_n(&cachedMode,__ATOMIC_ACQUIRE)==5;
}
enum Decision {Copy,Retry,Skip};
static unsigned readyNow,readyLate,noFence,timedOut,deferred;
static inline Decision decide(bool available,bool complete,bool slow,bool resuming) {
    if(!available){__atomic_fetch_add(&noFence,1u,__ATOMIC_RELAXED);return Skip;}
    if(complete) {
        __atomic_fetch_add(resuming?&readyLate:&readyNow,1u,__ATOMIC_RELAXED);
        return Copy;
    }
    if(slow){__atomic_fetch_add(&timedOut,1u,__ATOMIC_RELAXED);return Skip;}
    if(!resuming)__atomic_fetch_add(&deferred,1u,__ATOMIC_RELAXED);
    return Retry;
}
// PM transitions, blanks or a different presentation path end an active trial.
// A blank before the first eligible frame does not disable the test.
static void cancel() {
    if(__atomic_load_n(&start,__ATOMIC_ACQUIRE))__atomic_store_n(&aborted,1u,__ATOMIC_RELEASE);
}
struct Probe {
    Record rec;
    Grid grids[3];
    unsigned wanted[Samples],index;
    bool paired;
    Phase begin(unsigned m,uint64_t now,const void *surface,volatile void *dst,uint64_t dl,uint64_t ds,
                const void *src,uint64_t sl,uint64_t ss,unsigned width,unsigned height) {
        if(m!=1 && m!=2)return Off;
        if(!dst || !src || !surface || width!=Width || height!=Height ||
           (uintptr_t(dst)&3) || (uintptr_t(src)&7) || (ds&3) || (ss&7) ||
           ds<Width*4 || ss<Width*8 || ds>0xffffffffu || ss>0xffffffffu ||
           dl<ds*(Height-1)+Width*4 || sl<ss*(Height-1)+Width*8 ||
           __atomic_exchange_n(&writer,1u,__ATOMIC_ACQUIRE)) {
            cancel();
            __atomic_fetch_add(&misses,1u,__ATOMIC_RELAXED);
            return Off;
        }
        Phase phase=Live;
        if(m==2 && warmup>=12 && !__atomic_load_n(&aborted,__ATOMIC_ACQUIRE)) {
            uint64_t then=__atomic_load_n(&start,__ATOMIC_ACQUIRE);
            if(!then) {
                __atomic_store_n(&start,now,__ATOMIC_RELEASE);
                phase=Paint;
            } else if(now>=then && now-then<10000000)phase=Hold;
        }
        rec={};
        paired=phase==Live && wideTest() && !((uintptr_t(dst)|ds)&7u);
        rec.phase=phase;rec.time=now;rec.slot=slot(surface);
        rec.srcRow=unsigned(ss);rec.dstRow=unsigned(ds);
        for(auto &g:grids)g={};
        index=0;
        return phase;
    }
    // Sample the exact half words used for each of the four CPU stores.
    // The same pixel() function handles every other pixel and the normal path.
    void copyRow(unsigned y,const uint64_t *in,volatile uint32_t *out,const uint8_t *table) {
        unsigned s=0,c=0,x=0;
        for(unsigned i=0;i<4;++i) {
            if(paired){pairs(in,out,x,column(i),table);x=column(i);}
            else for(;x<column(i);++x)out[x]=pixel(in[x],table);
            const uint64_t p=in[x];
            const uint32_t v=pixel(p,table);
            if(paired) {
                reinterpret_cast<volatile StorePair *>(out)[x/2]=pack(v,pixel(in[x+1],table));
                x+=2;
            } else out[x++]=v;
            wanted[index++]=v;
            bool dark=true,bad=false;
            for(unsigned k=0;k<3;++k) {
                const uint16_t h=uint16_t(p>>(16*k));
                dark=dark && darkHalf(h);
                bad=bad || (h&0x7c00)==0x7c00;
            }
            if(bad)++rec.invalid;
            if(dark && !bad)s|=1u<<i;
            if(darkRGB(v))c|=1u<<i;
        }
        if(paired)pairs(in,out,x,Width,table);
        else for(;x<Width;++x)out[x]=pixel(in[x],table);
        grids[0].add(y,s);grids[1].add(y,c);
    }
    void paint(volatile void *dst,uint64_t stride) {
        for(unsigned y=0;y<Height;++y) {
            auto out=reinterpret_cast<volatile uint32_t *>(static_cast<volatile uint8_t *>(dst)+stride*y);
            for(unsigned i=0;i<4;++i) {
                const unsigned v=color(region(y),i);
                for(unsigned x=640*i;x<640*(i+1);++x)out[x]=v;
            }
        }
    }
    void readback(const volatile void *dst,uint64_t stride) {
        unsigned j=0;
        for(unsigned y=0;y<Height;y+=step(y)) {
            auto row=reinterpret_cast<const volatile uint32_t *>(static_cast<const volatile uint8_t *>(dst)+stride*y);
            unsigned dark=0;
            for(unsigned i=0;i<4;++i) {
                const unsigned expected=rec.phase==Live?wanted[j++]:color(region(y),i);
                const unsigned v=row[column(i)];
                if(darkRGB(v))dark|=1u<<i;
                if(((v^expected)&0xffffff)!=0) {
                    ++rec.mismatch;
                    rec.diffMask|=1u<<(region(y)*4+i);
                }
            }
            grids[2].add(y,dark);
        }
    }
    void fail() {
        cancel();
        __atomic_fetch_add(&misses,1u,__ATOMIC_RELAXED);
        __atomic_store_n(&writer,0u,__ATOMIC_RELEASE);
    }
    void finish(uint64_t written,uint64_t done) {
        if(rec.phase==Live && index!=Samples){fail();return;}
        if(wideTest())__atomic_fetch_add(paired?&wideFrames:&fallbackFrames,1u,__ATOMIC_RELAXED);
        if(warmup<12)++warmup;
        rec.writeUs=rec.phase==Hold?0:unsigned(written-rec.time);
        rec.readUs=unsigned(done-written);
        for(unsigned i=0;i<3;++i)rec.grid[i]={grids[i].mask,grids[i].first,grids[i].end};
        if(!__atomic_exchange_n(&busy,1u,__ATOMIC_ACQUIRE)) {
            rec.seq=++head;
            ring[head%History]=rec;
            __atomic_store_n(&busy,0u,__ATOMIC_RELEASE);
        } else __atomic_fetch_add(&misses,1u,__ATOMIC_RELAXED);
        __atomic_store_n(&writer,0u,__ATOMIC_RELEASE);
    }
};
static Probe probe;
} // namespace x710

extern "C" unsigned x710_sync_report(char *out,unsigned cap) {
    using namespace x710;
    if(!combined())return 0;
    if(wideTest()) {
        const int n=snprintf(out,cap,"[display xs2] %u %u %u %u %u %u %u",
            __atomic_load_n(&readyNow,__ATOMIC_RELAXED),__atomic_load_n(&deferred,__ATOMIC_RELAXED),
            __atomic_load_n(&readyLate,__ATOMIC_RELAXED),__atomic_load_n(&timedOut,__ATOMIC_RELAXED),
            __atomic_load_n(&noFence,__ATOMIC_RELAXED),__atomic_load_n(&wideFrames,__ATOMIC_RELAXED),
            __atomic_load_n(&fallbackFrames,__ATOMIC_RELAXED));
        return n>0 && unsigned(n)<cap?unsigned(n):0;
    }
    const int n=snprintf(out,cap,"[display xs1] %u %u %u %u %u",
        __atomic_load_n(&readyNow,__ATOMIC_RELAXED),__atomic_load_n(&deferred,__ATOMIC_RELAXED),
        __atomic_load_n(&readyLate,__ATOMIC_RELAXED),__atomic_load_n(&timedOut,__ATOMIC_RELAXED),
        __atomic_load_n(&noFence,__ATOMIC_RELAXED));
    return n>0 && unsigned(n)<cap?unsigned(n):0;
}

// Each log tick starts at the newest retained sequence. Never wait for a writer.
// Only scalar aggregates leave the driver. No addresses or pixel values.
extern "C" unsigned x710_band_report(unsigned *cursor,char *out,unsigned cap) {
    using namespace x710;
    if(!mode() || __atomic_exchange_n(&busy,1u,__ATOMIC_ACQUIRE))return 0;
    const unsigned seq=*cursor?*cursor:head;
    Record r=ring[seq%History];
    __atomic_store_n(&busy,0u,__ATOMIC_RELEASE);
    if(!seq || seq!=r.seq)return 0;
    *cursor=seq-1;
    const auto &s=r.grid[0],&c=r.grid[1],&g=r.grid[2];
    const int n=snprintf(out,cap,
        "[display xb1] %u %llu %u %u %u %u %u %u %u %u %x %x/%u/%u %x/%u/%u %x/%u/%u %u",
        seq,(unsigned long long)r.time,r.phase,r.slot,r.srcRow,r.dstRow,r.writeUs,r.readUs,
        r.invalid,r.mismatch,r.diffMask,s.mask,s.first,s.end,c.mask,c.first,c.end,g.mask,g.first,g.end,
        __atomic_load_n(&misses,__ATOMIC_RELAXED));
    return n>0 && unsigned(n)<cap?unsigned(n):0;
}
