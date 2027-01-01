// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in the X710IoProbe.cpp translation unit. Active mode requires the
// dedicated trial tag + xi=4, runs once, and leaves M16.6/5 boots untouched.
#pragma once
#include "X710Surface.h"
#include "TouchBoard.h"
#ifdef X710_HOST
extern "C" bool sm8550_gcc_update32(volatile uint32_t *,uint32_t,uint32_t);
#else
extern "C" bool sm8550_gcc_update32(volatile uint32_t *,uint32_t,uint32_t) __attribute__((weak_import));
#endif
extern "C" void *x710_pointer_open();
extern "C" bool x710_pointer_emit(void *,const uint8_t *,unsigned);
extern "C" void x710_pointer_close(void *);

namespace x710io {
namespace trial {
enum Stage : unsigned {Waiting=1,NoDisplay,NoMap,NoBoard,InUse,NoClock,NoProtocol,NoTiming,
                      BadMux,LinesLow,Busy,NoAnswer,WrongChip,NoHid,NoScan,Calibrate,
                      Active,ReadFailed,BadFrame,HidFailed,RestoreFailed,Stopped};
static unsigned state;
static void mark(Stage s) {__atomic_store_n(&state,unsigned(s),__ATOMIC_RELEASE);}
static unsigned report(char *out,unsigned n) {
    unsigned stage=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
    if(!stage)return 0;
    // Do not record key reports, gesture positions or counts during login.
    int k=snprintf(out,n,"[x710 input1] %u",stage);
    return k>0 && unsigned(k)<n?unsigned(k):0;
}
static bool enabled() {
    unsigned val=0;
    char tag[32]={};
    if(!PE_parse_boot_argn("xi",&val,sizeof val) || val!=4 ||
       !PE_parse_boot_argn("build-tag",tag,sizeof tag) || strcmp(tag,"X710M167"))return false;
    const char *exclude[]={"keyboard","touch","touch-hid","bluetooth","wifi","swipe","ti",
                           "offline-hid-input","offline-hid-home","buttons","adsp","audio","dp"};
    for(auto key:exclude)if(PE_parse_boot_argn(key,&val,sizeof val))return false;
    auto is=[&](const char *key,unsigned want) {
        return PE_parse_boot_argn(key,&val,sizeof val) && val==want;
    };
    return is("xb",1) && is("dpu-scanout",0) && is("fb-half",2) && is("usb",0) && is("platform-sleep",0);
}
struct Sink {
    void *ctx=nullptr;
    bool point(Finger p,bool pressed) {
        uint8_t b[6];x710input::pointer(b,p,pressed);
        return x710_pointer_emit(ctx,b,sizeof b);
    }
    bool accessibility() {
        using namespace x710input;
        const bool on=x710_pointer_emit(ctx,panelOn,sizeof panelOn);
        IOSleep(55);
        for(unsigned i=0;i<3;++i) {
            if(x710_pointer_emit(ctx,panelOff,sizeof panelOff))return on;
            IOSleep(2);
        }
        return false;
    }
};
static constexpr unsigned savedRegs[]={
    GENI_SE_IRQ_EN, GENI_M_IRQ_EN, GENI_DMA_MODE, GENI_TX_PACK0, GENI_TX_PACK1,
    GENI_RX_PACK0, GENI_RX_PACK1, GENI_BYTE_GRAN, GENI_TX_WATERMARK, GENI_RX_WATERMARK,
    GENI_RX_RFR_WATERMARK, GENI_TX_LEN, GENI_RX_LEN
};
constexpr unsigned regCount=sizeof(savedRegs)/sizeof(savedRegs[0]);
struct Session {
    Window gcc,pads,se;
    Engine eng={};
    Report r={};
    GeniI2c bus={};
    unsigned oldCfg[2]={},pinned=0,restore[regCount]={};
    bool voted=false,configured=false;
    bool running() const {
        auto g=gcc.p;
        const unsigned v=g[TB_GCC_VOTE_ENABLE/4];
        if(v==~0u || (v&qupVotes)!=qupVotes)return false;
        constexpr unsigned branches[]={TB_HALT_M_AHB,TB_HALT_S_AHB,TB_HALT_CORE,TB_HALT_CORE_2X,TB_HALT_S4};
        for(unsigned i=0;i<5;++i) {
            const unsigned x=g[branches[i]/4];
            if(x==~0u || ((x&offBit) && !(i<2 && (x&2u))))return false;
        }
        return true;
    }
    bool stableLines() const {
        for(unsigned i=0;i<3;++i) {
            for(unsigned n=44;n<=45;++n) {
                unsigned cfg=pads.p[n*0x400],v=pads.p[n*0x400+1];
                if(v==~0u || !(v&1) || (cfg&0x23c)!=4u)return false;
            }
            IODelay(30);
        }
        return true;
    }
    // No power, voltage, IRQ routing, reset or firmware programming. Only use
    // this board's boot-on supplies and firmware-provided GENI I2C timing.
    Stage open() {
        if(!gcc.open(TB_GCC_BASE,0x70000) || !pads.open(0xf100000,0x64000))return NoMap;
        Board b={};inventory(b);
        if(b.db!=DbParsed || (b.found&touchRails)!=touchRails)return NoBoard;
        auto vote=gcc.p+TB_GCC_VOTE_ENABLE/4;
        // Accept only an unclaimed wrap. Do not take over any other use of SE4.
        if((*vote&qupVotes) || (pads.p[25*0x400]&0x23c))return InUse;
        for(unsigned i=0;i<2;++i) {
            oldCfg[i]=pads.p[(44+i)*0x400];
            if(oldCfg[i]&0x123c)return InUse;
        }
#ifndef X710_HOST
        if(!sm8550_gcc_update32)return NoClock;
#endif
        if(!sm8550_gcc_update32(vote,0,qupVotes))return NoClock;
        voted=true;
        for(unsigned i=0;i<500 && !running();++i)IODelay(10);
        if(!running())return NoClock;
        if(!se.open(TB_SE_BASE,TB_SE_SIZE))return NoMap;
        auto p=se.p;
        if(!running())return NoClock;
        if(((p[GENI_FW_REVISION/4]>>8)&255)!=GENI_PROTO_I2C || (p[GENI_IF_DISABLE/4]&1))return NoProtocol;
        if(!quiet(p))return Busy;
        const unsigned clock=p[GENI_CLK_CFG/4],scl=p[GENI_SCL_COUNTERS/4];
        if(!(clock&1) || clock==~0u || !scl || scl==~0u)return NoTiming;
        for(unsigned i=0;i<regCount;++i) {
            restore[i]=p[savedRegs[i]/4];
            if(restore[i]==~0u)return Busy;
        }
        if((restore[0]&GENI_SE_M_IRQ_EN) || restore[1])return InUse;
        for(unsigned i=0;i<2;++i) {
            auto cfg=pads.p+(44+i)*0x400;
            if(*cfg!=oldCfg[i])return BadMux;
            // QUP1 SE4, input/open-drain, no forced level. Preserve unrelated bits.
            const unsigned proposed=(oldCfg[i]&~0x3ffu)|4u;
            *cfg=proposed;++pinned;
            if(*cfg!=proposed)return BadMux;
        }
        IOSleep(5);
        if(!stableLines())return LinesLow;
        if(!running() || !quiet(p))return Busy;
        eng={p,false};GeniIo io={readReg,writeReg,&eng};
        configured=true;
        if(geni_i2c_prepare(&bus,&io,0x49,nullptr))return NoProtocol;
        for(unsigned t=0;t<2;++t) {
            uint8_t id[5]={};
            if(!ready() || !receive(r,eng,bus,0x22,id,5))return NoAnswer;
            if(!x710input::signature(id))return WrongChip;
            IOSleep(5);
        }
        return Calibrate;
    }
    bool ready() const {return running() && !eng.bad && stableLines() && quiet(eng.p);}
    bool scan() {
        // Enable the volatile scan mode only after both chip matches.
        const uint8_t sense[]={0xa0,0,1};
        if(!ready() || geni_i2c_start_write_bytes(&bus,sense,sizeof sense))return false;
        for(unsigned round=0;round<3;++round) {
            for(unsigned n=0;n<240;++n) {
                const int rc=geni_i2c_poll(&bus);
                if(rc!=GeniPending)return rc==GeniDone && !eng.bad;
                IODelay(20);
            }
            if(geni_i2c_timeout(&bus)==GeniFailed)break;
        }
        return false;
    }
    bool finish() {
        // Never remove clocks under a live or stalled transfer.
        if(configured) {
            if(!running() || !quiet(se.p) || geni_i2c_busy(&bus))return false;
            for(unsigned i=regCount;i>0;--i)se.p[savedRegs[i-1]/4]=restore[i-1];
            for(unsigned i=0;i<regCount;++i)if(se.p[savedRegs[i]/4]!=restore[i])return false;
        }
        while(pinned) {
            unsigned i=--pinned;
            auto cfg=pads.p+(44+i)*0x400;
            if(*cfg!=((oldCfg[i]&~0x3ffu)|4u))return false;
            *cfg=oldCfg[i]; if(*cfg!=oldCfg[i])return false;
        }
        if(voted) {
            auto vote=gcc.p+TB_GCC_VOTE_ENABLE/4;
            if((*vote&qupVotes)!=qupVotes || *vote==~0u)return false;
            if(!sm8550_gcc_update32(vote,qupVotes,0) || (*vote&qupVotes))return false;
        }
        return true;
    }
    Stage loop(Sink &sink,x710input::Surface &surface) {
        if(!scan())return NoScan;
        mark(Calibrate);
        const uint64_t start=millis();
        unsigned idle=0;
        for(;;) {
            IOSleep(10);
            if(!surface.rotation && millis()-start>180000)return Stopped;
            if(!surface.tick(sink,millis()))return HidFailed;
            const auto irq=pads.p[25*0x400+1];
            if(irq==~0u || (pads.p[25*0x400]&0x23c))return BadMux;
            if((irq&1) && ++idle<10)continue;
            idle=0;
            uint8_t data[eventBytes*batchMax]={};
            if(!ready() || !receive(r,eng,bus,0x60,data,eventBytes))return ReadFailed;
            if(!data[0])continue;
            const unsigned n=data[7]&63u;
            if(n>=batchMax)return BadFrame;
            if(n && (!ready() || !receive(r,eng,bus,0x61,data+eventBytes,n*eventBytes)))return ReadFailed;
            if(!surface.batch(sink,data,(1+n)*eventBytes,millis()))return BadFrame;
            if(surface.rotation)mark(Active);
        }
    }
};
static void worker(void *,wait_result_t) {
    for(unsigned i=0;i<150 && native_legacy_transfer_calls<200;++i)IOSleep(500);
    if(native_legacy_transfer_calls<200){mark(NoDisplay);return;}
    Session s;
    Stage result=s.open();
    if(result==Calibrate) {
        Sink sink;sink.ctx=x710_pointer_open();
        if(!sink.ctx)result=NoHid;
        else {
            x710input::Surface surface;
            result=s.loop(sink,surface);
            for(unsigned i=0;i<3 && !surface.release(sink);++i)IOSleep(2);
            x710_pointer_close(sink.ctx);
        }
    }
    if(!s.finish())result=RestoreFailed;
    mark(result);
}
} // trial
} // x710io
