// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM-X710 only. Samsung live DT: regulator-ocp-notifier maps L12B to
// periph-1cc-supply and L14B to periph-1ce-supply. L12B also feeds DSI.
// Use SPMI0 v7, EE0 observer channels only (spmi-pmic-arb.c). The sole
// MMIO store submits EXT_READL. No RW channel, regulator write or RPMh vote.
#pragma once
#include <stdint.h>

namespace x710io { namespace trial {
namespace power {
enum Reason : unsigned {
    Ok=0,CoreMap=1,Version=2,Count=3,Missing=4,Duplicate=5,ObserverMap=6,
    Timeout=7,BusError=8,WrongType=9,Unstable=10,Remapped=11,Invalid=12
};
static constexpr unsigned error(Reason reason) {return 0xffffff00u|unsigned(reason);}
static constexpr unsigned coreBase=0xc400000,obsBase=0xc440000,table=0x2000/4;
static constexpr unsigned obsStride=0x20/4,maxChannels=1024;
static_assert(sizeof(unsigned)==4 && table+maxChannels==0x3000/4,"SPMI0 core extent");
static_assert(obsStride*maxChannels==0x8000/4,"EE0 observer extent");

// Keep the complete mapping word so a changed assignment invalidates the sample.
struct Target {
    unsigned id=0,word=0;
    Reason problem=Missing;
    void match(unsigned i,unsigned v) {
        if(problem!=Missing){problem=Duplicate;return;}
        id=i;word=v;problem=Ok;
    }
};

static inline void barrier(){
#if defined(__arm64__) || defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}

struct Reader {
    const volatile uint32_t *core;
    volatile uint32_t *obs;
    unsigned version,features;
    bool valid(const Target &t) const {
        return core[0]==version && core[1]==features && core[table+t.id]==t.word;
    }
    // Only the four fixed LDO fields below can be requested. The low byte
    // is returned first. Never use an old RDATA value after an error.
    template<unsigned reg> Reason read(const Target &t,unsigned &value) const {
        static_assert(reg==4 || reg==8 || reg==0x40 || reg==0x46,"LDO read whitelist");
        constexpr bool pair=reg==4 || reg==0x40;
        if(!valid(t))return Remapped;
        auto ch=obs+t.id*obsStride;
        ch[0]=(1u<<27)|(reg<<4)|(pair?1u:0u);
        barrier();
        for(unsigned i=0;i<1000;++i) {
            IODelay(1);
            const unsigned status=ch[0x08/4];
            if(status&0x0eu)return BusError;
            if(!(status&1u))continue;
            barrier();
            const unsigned raw=ch[0x18/4];
            if(!valid(t))return Remapped;
            value=raw&(pair?0xffffu:0xffu);
            return value==(pair?0xffffu:0xffu)?Invalid:Ok;
        }
        return Timeout;
    }
    unsigned sample(const Target &t) const {
        if(t.problem!=Ok)return error(t.problem);
        unsigned first=0,firstType=0;
        for(unsigned pass=0;pass<2;++pass) {
            unsigned type=0,en=0,st=0,set=0;
            Reason why=read<4>(t,type);
            if(why!=Ok)return error(why);
            if((type&255)!=4 && (type&255)!=0x21)return error(WrongType);
            if((why=read<0x46>(t,en))!=Ok || (why=read<8>(t,st))!=Ok ||
               (why=read<0x40>(t,set))!=Ok)return error(why);
            const unsigned packed=(en<<24)|(st<<16)|set;
            if(pass && (packed!=first || type!=firstType))return error(Unstable);
            first=packed;firstType=type;
        }
        return first; // EN_CTL, raw STATUS1, raw 0x41:0x40 setpoint. No ADC.
    }
};
} // namespace power

template<class Map> static inline void readPower(unsigned (&out)[2]) {
    using namespace power;
    Map core{},obs{};
    auto fail=[&](Reason why){out[0]=out[1]=error(why);};
    // 16 KiB-aligned maps. Never access the padding after the 0x3000 core.
    if(!core.open(coreBase,0x4000) || !core.p){fail(CoreMap);return;}
    const unsigned v=core.p[0];
    if((v>>28)!=7){fail(Version);return;}
    const unsigned f=core.p[1],n=f&0x7ffu;
    if(!n || n>maxChannels){fail(Count);return;}
    Target rails[2];
    for(unsigned i=0;i<n;++i) {
        const unsigned word=core.p[table+i],ppid=(word>>8)&0xfffu;
        if(ppid==0x1cc)rails[0].match(i,word);
        if(ppid==0x1ce)rails[1].match(i,word);
    }
    if(rails[0].problem!=Ok && rails[1].problem!=Ok) {
        out[0]=error(rails[0].problem);out[1]=error(rails[1].problem);return;
    }
    if(!obs.open(obsBase,0x8000) || !obs.p){fail(ObserverMap);return;}
    Reader reader{core.p,obs.p,v,f};
    for(unsigned i=0;i<2;++i)out[i]=reader.sample(rails[i]);
}
}} // namespace x710io::trial
