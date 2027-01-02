// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in the X710IoProbe.cpp translation unit. Active mode requires the
// dedicated trial tag + xi=5/6, runs once, and leaves M16.6/5 boots untouched.
#pragma once
#include "X710Surface.h"
#include "TouchBoard.h"
#include "X710Wire.h"
#include "X710Supply.h"
#ifdef X710_HOST
extern "C" bool sm8550_gcc_update32(volatile uint32_t *,uint32_t,uint32_t);
#else
extern "C" bool sm8550_gcc_update32(volatile uint32_t *,uint32_t,uint32_t) __attribute__((weak_import));
#endif
extern "C" void *x710_pointer_open(void **,bool *);
extern "C" bool x710_pointer_emit(void *,const uint8_t *,unsigned);
extern "C" void x710_pointer_close(void *);

namespace x710io {
namespace trial {
enum Stage : unsigned {Waiting=1,NoDisplay,NoMap,NoBoard,InUse,NoClock,NoProtocol,NoTiming,
                      BadMux,LinesLow,Busy,NoAnswer,WrongChip,NoHid,NoScan,Calibrate,
                      Active,ReadFailed,BadFrame,HidFailed,RestoreFailed,Stopped,
                      // 7 remains reserved for the ambiguous M16.7 report.
                      RevisionUnreadable=23,ProtocolMismatch,InterfaceUnreadable,FifoDisabled,PrepareRejected,
                      Identified,WireEngineBusy,WirePinsBusy,WireLinesLow,WireIdFailure,WireWrongChip,
                      WireScanFailure,WireReadFailure,WireLostOwner,EventReceived,RailInactive};
static unsigned wirePath,wireError,hidFlags,busyMask,cleanupError;
static void noteHid(unsigned flag){__atomic_fetch_or(&hidFlags,flag,__ATOMIC_RELEASE);}
static bool identifyOnly;
// Monotonic facts only. No coordinates, event history or typed data.
static unsigned touchFlags,directReady;
// Last failed FIFO transaction only. No event bytes, coordinates or key data.
static uint64_t eventFault;
static void noteTouch(unsigned bits) {__atomic_fetch_or(&touchFlags,bits,__ATOMIC_RELEASE);}
static unsigned idRetries;
static unsigned lineInfo; // first pre-mux, post-mux, settled, last guard, then check code
static unsigned idNackSlot; // 1..3 for first ID, 4..6 for second, zero if unavailable.
static unsigned observedProtocol;
// Only the two explicitly gated M16.16 profiles may request a missing supply.
static unsigned powerData[6]={},rounds,initReport;
static bool enabled(bool &idOnly);
static bool initializeSupplies() {
    supply::Trace t;
    bool mode=false;
    const auto reason=supply::provision<Window>(t,enabled(mode) && mode==identifyOnly);
    if(reason!=supply::Good)readPower<Window>(t.after);
    for(unsigned i=0;i<2;++i) {
        __atomic_store_n(&powerData[i],t.before[i],__ATOMIC_RELAXED);
        __atomic_store_n(&powerData[2+i],t.after[i],__ATOMIC_RELAXED);
        __atomic_store_n(&powerData[4+i],t.mid[i],__ATOMIC_RELAXED);
    }
    __atomic_store_n(&initReport,(t.diag<<16)|(t.done<<8)|unsigned(reason),__ATOMIC_RELAXED);
    return reason==supply::Good;
}
static unsigned state;
static void mark(Stage s) {__atomic_store_n(&state,unsigned(s),__ATOMIC_RELEASE);}
static unsigned report(char *out,unsigned n) {
    unsigned stage=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
    if(!stage)return 0;
    // Do not record key reports, gesture positions or counts during login.
    const unsigned proto=stage==ProtocolMismatch?__atomic_load_n(&observedProtocol,__ATOMIC_RELAXED):0;
    int k=snprintf(out,n,"[x710 input2] %u path=%u err=%u proto=%u hid=%u busy=%u cleanup=%u",stage,
        __atomic_load_n(&wirePath,__ATOMIC_RELAXED),__atomic_load_n(&wireError,__ATOMIC_RELAXED),proto,__atomic_load_n(&hidFlags,__ATOMIC_ACQUIRE),
        __atomic_load_n(&busyMask,__ATOMIC_RELAXED),__atomic_load_n(&cleanupError,__ATOMIC_RELAXED));
    if(stage==WireIdFailure && k>0 && unsigned(k)<n) {
        const unsigned slot=__atomic_load_n(&idNackSlot,__ATOMIC_RELAXED);
        if(slot && slot<=6) {
            const unsigned left=n-unsigned(k);
            const int added=snprintf(out+k,left," idtry=%u nack=%u",(slot-1)/3+1,(slot-1)%3+1);
            if(added<=0 || unsigned(added)>=left)return 0;
            k+=added;
        }
    }
    const unsigned retries=__atomic_load_n(&idRetries,__ATOMIC_RELAXED);
    if(stage!=Waiting && retries && k>0 && unsigned(k)<n) {
        const unsigned left=n-unsigned(k);
        const int added=snprintf(out+k,left," retries=%u",retries);
        if(added<=0 || unsigned(added)>=left)return 0;
        k+=added;
    }
    if(stage!=Waiting && __atomic_load_n(&wirePath,__ATOMIC_RELAXED)==2 && k>0 && unsigned(k)<n) {
        const unsigned v=__atomic_load_n(&lineInfo,__ATOMIC_RELAXED);
        const unsigned left=n-unsigned(k);
        const int added=snprintf(out+k,left," lines=%x%x%x%x check=%u fail=%x",
            (v>>12)&15,(v>>8)&15,(v>>4)&15,v&15,(v>>16)&15,(v>>20)&15);
        if(added<=0 || unsigned(added)>=left)return 0;
        k+=added;
    }
    if(stage!=Waiting && stage!=NoDisplay && k>0 && unsigned(k)<n) {
        const unsigned left=n-unsigned(k);
        const int added=snprintf(out+k,left," pwr=%08x.%08x/%08x.%08x tries=%03x",
            __atomic_load_n(&powerData[0],__ATOMIC_RELAXED),__atomic_load_n(&powerData[1],__ATOMIC_RELAXED),
            __atomic_load_n(&powerData[2],__ATOMIC_RELAXED),__atomic_load_n(&powerData[3],__ATOMIC_RELAXED),
            __atomic_load_n(&rounds,__ATOMIC_RELAXED));
        if(added<=0 || unsigned(added)>=left)return 0;
        k+=added;
    }
    if(stage!=Waiting && stage!=NoDisplay && k>0 && unsigned(k)<n) {
        const unsigned left=n-unsigned(k);
        const int added=snprintf(out+k,left," init=%08x mid=%08x.%08x",
            __atomic_load_n(&initReport,__ATOMIC_RELAXED),
            __atomic_load_n(&powerData[4],__ATOMIC_RELAXED),
            __atomic_load_n(&powerData[5],__ATOMIC_RELAXED));
        if(added<=0 || unsigned(added)>=left)return 0;
        k+=added;
    }
    const unsigned milestones=__atomic_load_n(&touchFlags,__ATOMIC_ACQUIRE);
    if(stage!=Waiting && stage!=NoDisplay && k>0 && unsigned(k)<n) {
        const unsigned left=n-unsigned(k);
        const int added=snprintf(out+k,left," touch=%02x",milestones);
        if(added<=0 || unsigned(added)>=left)return 0;
        k+=added;
    }
    if((milestones&1u) && __atomic_load_n(&directReady,__ATOMIC_ACQUIRE) && stage!=Waiting && stage!=NoDisplay && k>0 && unsigned(k)<n) {
        const unsigned left=n-unsigned(k);
        const int added=snprintf(out+k,left," direct=2");
        if(added<=0 || unsigned(added)>=left)return 0;
        k+=added;
    }
    const uint64_t event=__atomic_load_n(&eventFault,__ATOMIC_ACQUIRE);
    if(event && stage!=Waiting && stage!=NoDisplay && k>0 && unsigned(k)<n) {
        const unsigned left=n-unsigned(k);
        const int added=snprintf(out+k,left," evt=%08x.%08x",unsigned(event>>32),unsigned(event));
        if(added<=0 || unsigned(added)>=left)return 0;
        k+=added;
    }
    return k>0 && unsigned(k)<n?unsigned(k):0;
}
static bool enabled(bool &idOnly) {
    unsigned val=0;
    char tag[32]={};
    if(!PE_parse_boot_argn("xi",&val,sizeof val) || (val!=5 && val!=6) ||
       !PE_parse_boot_argn("build-tag",tag,sizeof tag) || strcmp(tag,"X710M1616"))return false;
    idOnly=val==6;
    const char *exclude[]={"keyboard","touch","touch-hid","bluetooth","wifi","swipe","ti",
                           "offline-hid-input","offline-hid-home","buttons","adsp","audio","dp"};
    for(auto key:exclude)if(PE_parse_boot_argn(key,&val,sizeof val))return false;
    auto is=[&](const char *key,unsigned want) {
        return PE_parse_boot_argn(key,&val,sizeof val) && val==want;
    };
    return is("xb",1) && is("dpu-scanout",0) && is("fb-half",2) && is("usb",0) && is("platform-sleep",0);
}
struct Sink {
    void *ctx=nullptr,*keys=nullptr;
    bool held=false,pressedBefore=false;
    Finger previous={};
    bool point(Finger p,bool pressed) {
        // A clean press can share one FIFO with its release. Publish
        // finger detection before either HID edge becomes visible.
        noteTouch(2);
        uint8_t b[6];x710input::pointer(b,p,pressed);
        const bool ok=x710_pointer_emit(ctx,b,sizeof b);
        if(ok) {
            noteHid(8);
            if(pressed && !pressedBefore)noteTouch(16);
            if(!pressed && pressedBefore)noteTouch(32);
            if(pressed && pressedBefore && (previous.x!=p.x || previous.y!=p.y))noteTouch(64);
            previous=p;pressedBefore=pressed;
        }
        return ok;
    }
    bool releaseKeys() {
        if(!held)return true;
        for(unsigned i=0;i<3;++i) {
            if(x710_pointer_emit(keys,x710input::panelOff,sizeof x710input::panelOff)){held=false;return true;}
            IOSleep(2);
        }
        return false;
    }
    bool accessibility() {
        using namespace x710input;
        if(!keys){noteHid(32);return true;}
        held=true;
        const bool on=x710_pointer_emit(keys,panelOn,sizeof panelOn);
        if(on)IOSleep(55);
        if(!releaseKeys()){noteHid(32);return false;}
        noteHid(on?16:32);
        return true;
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
    bool voted=false,configured=false,software=false;
    TouchWire<TouchPads> wire{};
    // No FIFO, interrupt mask, DMA descriptor or GPI writes here. Sample the
    // SE master, secondary, DMA-active and pending interrupts while clocked.
    bool unclaimed() const {
        if(!running())return false;
        const auto p=se.p;
        const unsigned f=p[GENI_IF_DISABLE/4];
        unsigned mask=0;
        if(f==~0u || !(f&1) || ((p[GENI_FW_REVISION/4]>>8)&255)!=GENI_PROTO_I2C)mask|=1;
        if(p[GENI_STATUS/4]&0x1001u)mask|=2;
        if(p[0xe40/4]&3u)mask|=4;
        if(p[GENI_M_IRQ_STATUS/4] || p[0x640/4])mask|=8;
        if(p[0xc40/4] || p[0xd40/4])mask|=16;
        if(pads.p[25*0x400]&0x1a3cu)mask|=32;
        if(mask)__atomic_fetch_or(&busyMask,mask,__ATOMIC_RELAXED);
        return !mask;
    }
    bool exchange(unsigned cmd,uint8_t *out,unsigned n) {
        if(!unclaimed()){wire.fault=WireOwner;return false;}
        const bool ok=wire.transfer(cmd,out,n);
        if(!unclaimed()){wire.fault=WireOwner;return false;}
        return ok;
    }
    unsigned samples=0,checkAt=0;
    Stage guardLines(unsigned retry) {
        // Never drive while waiting. Validate the engine and the pin
        // configuration again after every yield, including the 35 ms wait.
        const unsigned pair=wire.pins.releasedLevels();
        if(!retry)samples|=pair<<4;
        samples=(samples&~15u)|pair;
        if(!unclaimed() || !wire.pins.same(0) || !wire.pins.same(1)) {
            checkAt=4;wire.failedPair=pair;wire.fault=WireOwner;return WireLostOwner;
        }
        if(pair!=10 || !wire.idle()) {
            if(pair!=10)wire.failedPair=pair;
            checkAt=retry?3:2;wire.fault=WireIdle;return WireLinesLow;
        }
        return Waiting;
    }
    Stage startWire() {
        software=true;
        __atomic_store_n(&idRetries,0u,__ATOMIC_RELAXED);
        __atomic_store_n(&idNackSlot,0u,__ATOMIC_RELAXED);
        wire.owner=this;wire.check=[](void *ctx){return static_cast<Session *>(ctx)->unclaimed();};
        __atomic_store_n(&wirePath,2u,__ATOMIC_RELAXED);
        for(unsigned i=0;i<4;++i) {
            if(!unclaimed())return WireEngineBusy;
            IODelay(50);
        }
        const unsigned before=TouchPads::sample(pads.p,oldCfg,false);
        samples=before<<12;
        if((before&3u)==3 || (before>>2)==3)return WirePinsBusy;
        if(!wire.pins.acquire(pads.p,oldCfg))return WirePinsBusy;
        const unsigned initial=wire.pins.releasedLevels();
        samples|=initial<<8;
        // A low line may still rise. Reject invalid reads or a new
        // owner immediately, but allow a passive settling period for low.
        if((initial&3u)==3 || (initial>>2)==3) {
            checkAt=1;wire.failedPair=initial;wire.fault=WireIdle;return WireLinesLow;
        }
        // Let the released bus settle. This is not evidence of rail state.
        // Two ordinary attempts 10 ms apart. Only after another clean NACK
        // try a slower ID pair following 400 ms of passive settling.
        IOSleep(35);
        for(unsigned retry=0;retry<3;++retry) {
            if(retry)IOSleep(retry==1?10:400);
            const Stage guard=guardLines(retry);
            if(guard!=Waiting)return guard;
            __atomic_store_n(&idRetries,retry,__ATOMIC_RELAXED);
            wire.idExtraUs=retry==2?6u:0u;
            unsigned trace=9;
            const Stage result=readWirePair(retry==2,trace);
            wire.idExtraUs=0;
            __atomic_fetch_or(&rounds,trace<<((2-retry)*4),__ATOMIC_RELAXED);
            if(result!=WireIdFailure || wire.fault!=WireNack || !wire.nackStopped || retry==2)
                return result;
        }
        return WireIdFailure;
    }
    Stage readWirePair(bool last,unsigned &trace) {
        // Drop any earlier success on NACK: two consecutive signatures
        // are mandatory before either identification or input can succeed.
        for(unsigned i=0;i<2;++i) {
            uint8_t id[5]={};
            if(!exchange(0x22,id,5)) {
                if(wire.fault==WireIdle)checkAt=5;
                if(wire.fault==WireNack) {
                    // Each byte sent in this specific transaction has a unique value.
                    const unsigned b=wire.rejectedByte;
                    const unsigned step=b==0x92?1u:b==0x22?2u:b==0x93?3u:0u;
                    if(step) {
                        trace=3*i+step;
                        if(last && identifyOnly)__atomic_store_n(&idNackSlot,trace,__ATOMIC_RELAXED);
                    }
                }
                return WireIdFailure;
            }
            if(!x710input::signature(id)){trace=8;return WireWrongChip;}
            IOSleep(5);
        }
        trace=7;
        return identifyOnly?Identified:Calibrate;
    }
    bool readEvents(unsigned cmd,uint8_t *out,unsigned n) {
        if(!software)return ready() && receive(r,eng,bus,uint8_t(cmd),out,n);
        // A late ownership refusal may occur before transfer() initializes.
        wire.startedAt=millis();wire.stoppedOk=false;wire.completedBytes=0;
        wire.firstDelay=decltype(wire)::NoDelay;
        return exchange(cmd,out,n);
    }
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
    // Supplies already verified. No IRQ routing, reset or firmware programming.
    // Use the firmware-provided GENI timing.
    Stage open() {
        if(!gcc.open(TB_GCC_BASE,0x70000) || !pads.open(0xf100000,0x64000))return NoMap;
        Board b={};inventory(b);
        if(b.db!=DbParsed || (b.found&touchRails)!=touchRails)return NoBoard;
        auto vote=gcc.p+TB_GCC_VOTE_ENABLE/4;
        // Accept only an unclaimed wrap. Do not take over any other use of SE4.
        if((*vote&qupVotes) || (pads.p[25*0x400]&0x23c))return InUse;
        for(unsigned i=0;i<2;++i) {
            oldCfg[i]=pads.p[(44+i)*0x400];
            if(oldCfg[i]&0x1a3c)return InUse;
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
        // Same short-circuit read order. Do not touch FIFO or DMA on refusal.
        const uint32_t rev=p[GENI_FW_REVISION/4];
        if(rev==~0u)return RevisionUnreadable;
        const unsigned proto=(rev>>8)&255u;
        if(proto!=GENI_PROTO_I2C) {
            __atomic_store_n(&observedProtocol,proto,__ATOMIC_RELAXED);
            return ProtocolMismatch;
        }
        const uint32_t disabled=p[GENI_IF_DISABLE/4];
        if(disabled==~0u)return InterfaceUnreadable;
        // Samsung i2c-msm-geni.c uses GSI_ONLY on a disabled FIFO.
        // Never repurpose SE DMA or change the mode of a live GPI engine.
        if(disabled&1u)return startWire();
        if(disabled)return InterfaceUnreadable;
        __atomic_store_n(&wirePath,1u,__ATOMIC_RELAXED);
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
            const unsigned proposed=TouchPads::nativeInput(oldCfg[i])|4u;
            *cfg=proposed;++pinned;
            if(*cfg!=proposed)return BadMux;
        }
        IOSleep(5);
        if(!stableLines())return LinesLow;
        if(!running() || !quiet(p))return Busy;
        eng={p,false};GeniIo io={readReg,writeReg,&eng};
        configured=true;
        if(geni_i2c_prepare(&bus,&io,0x49,nullptr))return PrepareRejected;
        for(unsigned t=0;t<2;++t) {
            uint8_t id[5]={};
            if(!ready() || !receive(r,eng,bus,0x22,id,5))return NoAnswer;
            if(!x710input::signature(id))return WrongChip;
            IOSleep(5);
        }
        return identifyOnly?Identified:Calibrate;
    }
    bool ready() const {return running() && !eng.bad && stableLines() && quiet(eng.p);}
    bool setupCommand(unsigned command) {
        if(identifyOnly || (command!=0x30 && command!=0x62 && command!=0xa0))return false;
        if(software)return exchange(command,nullptr,0);
        const uint8_t functions[]={0x30,0x61,0},clear[]={0x62},sense[]={0xa0,0,1};
        const auto data=command==0x30?functions:command==0x62?clear:sense;
        if(!ready() || geni_i2c_start_write_bytes(&bus,data,command==0x62?1:3))return false;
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
    bool scan() {
        // Both IDs already matched. Enable touch/palm/wet detection, drop
        // events from startup, then request normal mutual/self scanning.
        if(!setupCommand(0x30))return false;
        IOSleep(10);
        if(!setupCommand(0x62) || !setupCommand(0xa0))return false;
        IOSleep(50);
        noteTouch(1);
        return true;
    }
    bool finish() {
        // Software path never programmed the SE. Release lines even if
        // clocks disappeared. Do not clear votes under a newly active SE.
        bool restored=true;
        if(software) {
            restored=wire.pins.restore();
            if(!running() || (se.p[GENI_STATUS/4]&0x1001u) || (se.p[0xe40/4]&3u))return false;
        }
        // Never remove clocks under a live or stalled transfer.
        if(configured) {
            if(!running() || !quiet(se.p) || geni_i2c_busy(&bus))return false;
            for(unsigned i=regCount;i>0;--i)se.p[savedRegs[i-1]/4]=restore[i-1];
            for(unsigned i=0;i<regCount;++i)if(se.p[savedRegs[i]/4]!=restore[i])return false;
        }
        while(pinned) {
            unsigned i=--pinned;
            auto cfg=pads.p+(44+i)*0x400;
            if(*cfg!=(TouchPads::nativeInput(oldCfg[i])|4u))return false;
            *cfg=oldCfg[i]; if(*cfg!=oldCfg[i])return false;
        }
        if(voted) {
            auto vote=gcc.p+TB_GCC_VOTE_ENABLE/4;
            if((*vote&qupVotes)!=qupVotes || *vote==~0u)return false;
            if(!sm8550_gcc_update32(vote,qupVotes,0) || (*vote&qupVotes))return false;
        }
        return restored;
    }
    unsigned resyncs=0;
    bool discardUntilEmpty=false;
    uint64_t drainStart=0;
    Stage onReadError(Sink &sink,x710input::Surface &surface,unsigned command,unsigned length) {
        if(!software)return ReadFailed;
        using Wire=decltype(wire);
        const auto error=wire.fault;
        const auto delay=wire.firstDelay;
        const uint64_t elapsed=millis()-wire.startedAt;
        const unsigned meta=(command<<24)|(unsigned(error)<<20)|(unsigned(delay)<<16)|
            (wire.stoppedOk?0x8000u:0u)|unsigned(elapsed>32767?32767:elapsed);
        const unsigned progress=(length<<16)|wire.completedBytes;
        auto record=[&]() {
            const uint64_t value=(uint64_t(meta)<<32)|(resyncs<<28)|progress;
            __atomic_store_n(&eventFault,value,__ATOMIC_RELEASE);
        };
        record();
        if(error!=WireTimeout || resyncs>=2 || !wire.stoppedOk ||
           (delay!=Wire::ByteDeadline && delay!=Wire::EndDeadline))return WireReadFailure;
        // A partially consumed FIFO cannot be replayed. Drop the entire
        // gesture before clearing, retaining the board orientation.
        if(!surface.release(sink))return HidFailed;
        const auto rotation=surface.rotation;
        surface=x710input::Surface{};
        surface.rotation=rotation;
        IOSleep(5);
        if(!unclaimed() || !wire.pins.same(0) || !wire.pins.same(1)) {
            wire.fault=WireOwner;return WireLostOwner;
        }
        if(wire.pins.releasedLevels()!=10 || !wire.idle())return WireReadFailure;
        if(!setupCommand(0x62))return WireReadFailure;
        ++resyncs;record();
        discardUntilEmpty=true;
        drainStart=millis();
        return Waiting;
    }
    Stage loop(Sink &sink,x710input::Surface &surface) {
        if(!scan())return software?WireScanFailure:NoScan;
        if(sink.ctx) {
            // SM-X710: invert native X and then swap axes. This matches
            // landscape (y,1599-x) without a gesture or a synthetic click.
            surface.rotation=2;
            __atomic_store_n(&directReady,1u,__ATOMIC_RELEASE);
            mark(Active);
        } else mark(NoHid);
        const uint64_t start=millis();
        uint64_t lastRead=start;
        unsigned emptyLow=0;
        unsigned rest=0;
        for(;;) {
            // GPIO25 is active low. Sample it, not the I2C FIFO, while idle.
            // Keep the 10 ms pace for release, cancellation and recovery.
            const bool active=surface.count || surface.blocked || discardUntilEmpty;
            unsigned delay=active?10u:25u;
            if(!active && emptyLow>=4)delay=100u;
            if(software && delay<rest)delay=rest;
            IOSleep(delay);
            rest=0;
            const uint64_t now=millis();
            if(discardUntilEmpty && now-drainStart>2500)return BadFrame;
            if(!sink.ctx && now-start>30000)return NoHid;
            const auto irq=pads.p[25*0x400+1];
            if(irq==~0u || (pads.p[25*0x400]&0x23c))return BadMux;
            if(irq&1) {
                emptyLow=0;
                if(now-lastRead<(active?100u:1000u))continue;
            }
            lastRead=now;
            uint8_t data[eventBytes*batchMax]={};
            const uint64_t batchStart=millis();
            if(!readEvents(0x60,data,eventBytes)) {
                const Stage result=onReadError(sink,surface,0x60,eventBytes);
                if(result!=Waiting)return result;
                continue;
            }
            // A queued cancel or second finger wins over the press timer.
            if(!data[0]) {
                if(!(irq&1) && emptyLow<4)++emptyLow;
                if(discardUntilEmpty) {
                    // Do not re-arm on contradictory "empty" packets.
                    for(unsigned j=1;j<eventBytes;++j)if(data[j])return BadFrame;
                    discardUntilEmpty=false;
                }
                if(!surface.tick(sink,millis()))return HidFailed;
                continue;
            }
            emptyLow=0;
            const unsigned n=data[7]&63u;
            if(n>=batchMax)return BadFrame;
            if(n && !readEvents(0x61,data+eventBytes,n*eventBytes)) {
                const Stage result=onReadError(sink,surface,0x61,n*eventBytes);
                if(result!=Waiting)return result;
                continue;
            }
            if(discardUntilEmpty)continue;
            if(!sink.ctx) {
                // Registration may fail independently. Check for a valid press
                // without ever trying to use a missing HID device.
                Frame frame={};
                if(!decode(frame,data,(1+n)*eventBytes))return BadFrame;
                for(unsigned i=0;i<=n;++i) {
                    const auto e=data+i*eventBytes;
                    if((e[0]&0xc3)==0x40 && !(e[6]>>6) && !(e[7]>>6)) {
                        noteTouch(2);return NoHid;
                    }
                }
                continue;
            }
            const uint64_t end=millis();
            if(!surface.batch(sink,data,(1+n)*eventBytes,end,batchStart))return surface.invalidFrame?BadFrame:HidFailed;
            if(surface.seenFinger)noteTouch(2);
            // Limit repeated busy-polling bursts. Sleep between complete
            // transactions only. Never yield mid-bit or extend an ACK window.
            if(software && end>batchStart) {
                const uint64_t cost=end-batchStart;
                rest=unsigned(cost>160?40:cost/4);
            }
        }
    }
};
static void worker(void *,wait_result_t) {
    for(unsigned i=0;i<150 && native_legacy_transfer_calls<200;++i)IOSleep(500);
    if(native_legacy_transfer_calls<200){mark(NoDisplay);return;}
    __atomic_store_n(&touchFlags,0u,__ATOMIC_RELAXED);
    __atomic_store_n(&directReady,0u,__ATOMIC_RELAXED);
    __atomic_store_n(&eventFault,0ull,__ATOMIC_RELEASE);
    __atomic_store_n(&rounds,0u,__ATOMIC_RELAXED);
    if(!initializeSupplies()){mark(RailInactive);return;}
    Session s;
    Stage result=s.open();
    if(s.software)__atomic_store_n(&lineInfo,s.samples,__ATOMIC_RELAXED);
    if(result==Calibrate) {
        Sink sink;bool eventDriver=false;
        sink.ctx=x710_pointer_open(&sink.keys,&eventDriver);
        noteHid((eventDriver?1u:0u)|(sink.ctx?2u:0u)|(sink.keys?4u:0u));
        x710input::Surface surface;
        result=s.loop(sink,surface);
        if(sink.ctx) {
            for(unsigned i=0;i<3 && !surface.release(sink);++i)IOSleep(2);
            if(surface.down)result=HidFailed;
            if(!sink.releaseKeys())result=HidFailed;
            if(sink.keys)x710_pointer_close(sink.keys);
            x710_pointer_close(sink.ctx);
        }
    }
    if(s.software) {
        __atomic_store_n(&lineInfo,s.samples|(s.checkAt<<16)|((s.checkAt?s.wire.failedPair:0u)<<20),__ATOMIC_RELAXED);
        __atomic_store_n(&wireError,unsigned(s.wire.fault),__ATOMIC_RELAXED);
        if(s.wire.fault==WireOwner)result=WireLostOwner;
    }
    if(!s.finish()) {
        __atomic_store_n(&cleanupError,1u,__ATOMIC_RELAXED);
        if(result==Identified || result==Stopped)result=RestoreFailed;
    }
    mark(result);
}
} // trial
} // x710io
