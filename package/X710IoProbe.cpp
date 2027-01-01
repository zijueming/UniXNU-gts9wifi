// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM-X710 diagnostics and a separate opt-in SE4 finger input experiment.
// No donor SPI, PCI configuration writes, BAR access or DMA.
#include "X710Io.h"
#include "GeniI2c.h"
#include "X710Resources.h"
#ifndef X710_HOST
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#endif

extern "C" volatile uint32_t native_legacy_transfer_calls;

namespace x710io {
static Report latest;
static unsigned started,lockWord;
static bool publish(const Report &r) {
    if(__atomic_exchange_n(&lockWord,1u,__ATOMIC_ACQUIRE))return false;
    latest=r;
    __atomic_store_n(&lockWord,0u,__ATOMIC_RELEASE);
    return true;
}

class Window {
    IOMemoryMap *mapping=nullptr;
public:
    volatile uint32_t *p=nullptr;
    bool open(uint64_t addr,unsigned bytes) {
        auto mem=IODeviceMemory::withRange(addr,bytes);
        if(!mem)return false;
        mapping=mem->map(kIOMapAnywhere|kIOMapInhibitCache);
        mem->release();
        if(!mapping || mapping->getLength()<bytes || mapping->getPhysicalAddress()!=addr)return false;
        p=reinterpret_cast<volatile uint32_t *>(mapping->getVirtualAddress());
        return p!=nullptr;
    }
    ~Window(){if(mapping)mapping->release();}
};
constexpr unsigned offBit=1u<<31;
static unsigned offMask(const volatile uint32_t *gcc,const unsigned *offsets,unsigned count,bool *valid) {
    unsigned mask=0;
    for(unsigned i=0;i<count;++i) {
        const unsigned branch=gcc[offsets[i]/4];
        if(branch==0xffffffffu && valid)*valid=false;
        if(branch&offBit)mask|=1u<<i;
    }
    return mask;
}
static bool touchClocks(Report &r,const volatile uint32_t *gcc,bool *valid=nullptr) {
    // QUP1 M/S AHB, core, core 2x and SE4. Conservatively skip gated clocks.
    constexpr unsigned regs[]={0x2327c,0x23280,0x23284,0x23294,0x184e4};
    r.tOff=offMask(gcc,regs,5,valid);
    return !r.tOff;
}
static bool wifiClocks(Report &r,const volatile uint32_t *gcc,bool *valid=nullptr) {
    constexpr unsigned regs[]={0x6b020,0x6b02c,0x6b038,0x6b03c,0x6b048,0x6b01c};
    const unsigned core=gcc[0x6b004/4],phy=gcc[0x6c000/4];
    r.gdsc=(core>>31)|((phy>>31)<<1);
    r.wOff=offMask(gcc,regs,6,valid);
    if((core==0xffffffffu || phy==0xffffffffu) && valid)*valid=false;
    if(core==0xffffffffu || phy==0xffffffffu || r.gdsc!=3){r.w=WPower;return false;}
    if(r.wOff){r.w=WClock;return false;}
    return true;
}
static unsigned pin(const volatile uint32_t *tlmm,unsigned n) {
    const auto p=tlmm+n*0x400;
    return (p[0]&(1u<<9))?((p[1]>>1)&1):(p[1]&1);
}
// Samsung bt_qca6490 shares the WLAN rails. Only observe the inherited
// UART14 (QUP2 SE6) branch and mux. Do not access the UART, send HCI,
// switch rails, reset the combo device, or claim it has initialized.
static void bluetooth(Report &r,const volatile uint32_t *gcc,const volatile uint32_t *tlmm) {
    const unsigned clock=gcc[0x1e754/4];
    if(clock==0xffffffffu || tlmm[81*0x400]==0xffffffffu || tlmm[82*0x400]==0xffffffffu)return;
    unsigned mux=0;
    for(unsigned i=0;i<4;++i) {
        const unsigned cfg=tlmm[(76+i)*0x400];
        if(cfg==0xffffffffu)return;
        mux|=((cfg>>2)&15u)<<(4*i);
    }
    r.btSample=1;r.btClockOff=clock>>31;r.btMux=mux;
}
static void wifi(Report &r,const volatile uint32_t *gcc,const volatile uint32_t *tlmm) {
    r.pins=pin(tlmm,80)|(pin(tlmm,81)<<1)|(pin(tlmm,82)<<2)|
           (pin(tlmm,94)<<3)|(pin(tlmm,96)<<4);
    if(!wifiClocks(r,gcc))return;
    if((r.pins&9)!=9 || tlmm[80*0x400]==0xffffffffu || tlmm[94*0x400]==0xffffffffu){r.w=WPins;return;}
    // The SM-X710 DT gives dm_core at 0x60000000, iatu at +0x1000,
    // conf at 0x60100000. Do not interpret the root port ID as the endpoint.
    Window dbi,config;
    if(!dbi.open(0x60000000,0x2000)){r.w=WMap;return;}
    if(!wifiClocks(r,gcc))return;
    auto ready=[&](){
        r.link=dbi.p[0x80/4]>>16;
        return liveLink(dbi.p[0x728/4],dbi.p[0x72c/4],r.link<<16);
    };
    if(!ready()){r.w=WLink;return;}
    if(!config0(dbi.p+0x1000/4)){r.w=WWindow;return;}
    if(!config.open(cfgBase,0x1000)){r.w=WMap;return;}
    if(!wifiClocks(r,gcc))return;
    if(!ready()){r.w=WLink;return;}
    if(!config0(dbi.p+0x1000/4)){r.w=WWindow;return;}
    r.pcie=config.p[0];
    r.w=classifyPci(r.pcie);
}

// Poll in a bounded test window, never route interrupts to an unowned handler.
// No GPIO, power, reset, firmware or scan-mode writes to the FTS controller.
struct Engine {
    volatile uint32_t *p;
    bool bad;
};
static uint32_t readReg(void *context,uint32_t offset) {
    auto &e=*static_cast<Engine *>(context);
    const unsigned v=e.p[offset/4];
    if(offset==GENI_RX_FIFO_STATUS && GENI_RX_FIFO_WORDS(v)>63){e.bad=true;return 0;}
    return v;
}
static void writeReg(void *context,uint32_t offset,uint32_t value) {
    auto &e=*static_cast<Engine *>(context);
    if(offset==GENI_SE_IRQ_EN)return;
    e.p[offset/4]=value;
}
static bool quiet(const volatile uint32_t *p) {
    return !(p[GENI_STATUS/4]&0x1003u) && !(p[GENI_DMA_MODE/4]&1u) &&
           !GENI_TX_FIFO_WORDS(p[GENI_TX_FIFO_STATUS/4]) &&
           !GENI_RX_FIFO_WORDS(p[GENI_RX_FIFO_STATUS/4]) && !p[GENI_M_IRQ_STATUS/4];
}
static bool receive(Report &r,Engine &e,GeniI2c &bus,uint8_t cmd,uint8_t *buf,unsigned bytes) {
    if(geni_i2c_start_read_buffer(&bus,&cmd,1,buf,bytes)){r.reason=GeniErrBusy;return false;}
    for(unsigned round=0;round<3;++round) {
        // Allow 100 kHz plus scheduling margin. Stop even if the clock stalls.
        const unsigned steps=round?80:240+bytes*7;
        for(unsigned i=0;i<steps;++i) {
            const int rc=geni_i2c_poll(&bus);
            if(rc==GeniDone && !e.bad && bus.rx_done==bytes)return true;
            if(rc!=GeniPending){r.reason=e.bad?unsigned(GeniErrState):unsigned(bus.error);return false;}
            IODelay(20);
        }
        if(geni_i2c_timeout(&bus)==GeniFailed)break;
    }
    r.reason=GeniErrTimeout;
    return false;
}
static uint64_t millis() {
    uint64_t ns=0;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return ns/1000000u;
}
static void capture(Report &r,Engine &e,GeniI2c &bus,unsigned expected,
                    const volatile uint32_t *gcc,const volatile uint32_t *tlmm) {
    uint8_t packet[eventBytes*batchMax]={};
    if(!receive(r,e,bus,0x22,packet,5)){r.t=TTransfer;return;}
    r.devId=(unsigned(packet[2])<<8)|packet[3];
    if(!r.devId || r.devId==0xffff){r.t=TBadId;return;}
    if(r.mode!=Events){r.t=TIdentified;return;}
    if(!expected || r.devId!=expected){r.t=TWrongId;return;}
    Frame f={};
    r.t=TCapture;publish(r);
    const uint64_t start=millis();
    // Bounded calibration only. No simulated desktop clicks or HID publication.
    for(unsigned tries=0;tries<1500 && millis()-start<15000;++tries) {
        IOSleep(10);
        if(!touchClocks(r,gcc)){r.t=TClock;break;}
        r.irq|=1u<<pin(tlmm,25);
        if(!quiet(e.p)){r.t=TBusy;break;}
        if(!receive(r,e,bus,0x60,packet,eventBytes)){r.t=TTransfer;break;}
        if(!packet[0])continue;
        const unsigned n=packet[7]&63u;
        if(n>=batchMax){r.t=TPacket;break;}
        if(n && !receive(r,e,bus,0x61,packet+eventBytes,n*eventBytes)){r.t=TTransfer;break;}
        if(!decode(f,packet,(1+n)*eventBytes)){r.t=TPacket;break;}
        r.update(f);publish(r);
    }
    f.clear();
    if(r.t==TCapture)r.t=TComplete;
}
static void touch(Report &r,const volatile uint32_t *gcc,const volatile uint32_t *tlmm,unsigned expected) {
    r.irq=1u<<pin(tlmm,25);
    if(!touchClocks(r,gcc)){r.t=TClock;return;}
    if(((tlmm[44*0x400]>>2)&15)!=1 || ((tlmm[45*0x400]>>2)&15)!=1 ||
       (tlmm[25*0x400]&0x23c)){r.t=TPins;return;}
    Window se;
    if(!se.open(0xa90000,0x4000)){r.t=TMap;return;}
    if(!touchClocks(r,gcc)){r.t=TClock;return;}
    auto p=se.p;
    r.protocol=(p[GENI_FW_REVISION/4]>>8)&255u;
    if(r.protocol!=GENI_PROTO_I2C || (p[GENI_IF_DISABLE/4]&1)){r.t=TProtocol;return;}
    if(!(p[GENI_CLK_CFG/4]&1) || !p[GENI_SCL_COUNTERS/4] ||
       p[GENI_CLK_CFG/4]==0xffffffffu || p[GENI_SCL_COUNTERS/4]==0xffffffffu){r.t=TTiming;return;}
    if(!quiet(p)){r.t=TBusy;return;}
    r.t=TReady;
    if(r.mode==Observe)return;
    constexpr unsigned regs[]={GENI_SE_IRQ_EN,GENI_M_IRQ_EN,GENI_DMA_MODE,GENI_TX_PACK0,GENI_TX_PACK1,
        GENI_RX_PACK0,GENI_RX_PACK1,GENI_BYTE_GRAN,GENI_TX_WATERMARK,GENI_RX_WATERMARK,
        GENI_RX_RFR_WATERMARK,GENI_TX_LEN,GENI_RX_LEN};
    constexpr unsigned count=sizeof(regs)/sizeof(regs[0]);
    unsigned saved[count];
    for(unsigned i=0;i<count;++i)saved[i]=p[regs[i]/4];
    if(!quiet(p)){r.t=TBusy;return;}
    p[GENI_SE_IRQ_EN/4]=saved[0]&~GENI_SE_M_IRQ_EN;
    p[GENI_M_IRQ_EN/4]=0;
    // Keep local status generation enabled for polling, with SE output masked.
    Engine e={p,false};
    GeniIo io={readReg,writeReg,&e};
    GeniI2c bus={};
    if(geni_i2c_prepare(&bus,&io,0x49,nullptr))r.t=TProtocol;
    else capture(r,e,bus,expected,gcc,tlmm);
    if(!touchClocks(r,gcc)){r.t=TRecovery;return;}
    if(!quiet(p) || e.bad){r.t=TRecovery;return;}
    for(unsigned i=count;i>0;--i)p[regs[i-1]/4]=saved[i-1];
}

// Only M16.5 and M16.6 request the second observation.
// The second sample never opens GENI, DBI or a PCI config window.
constexpr unsigned Recheck=1u<<24;
static GateSample gates(const volatile uint32_t *gcc,const volatile uint32_t *tlmm) {
    const unsigned votes=gcc[0x52008/4],sda=tlmm[44*0x400],scl=tlmm[45*0x400];
    if(votes==0xffffffffu || sda==0xffffffffu || scl==0xffffffffu)return {};
    // gcc-sm8550.c, QUP1 M/S AHB, core, core 2x, SE4 and six PCIe0 branches.
    const unsigned qup=((votes>>20)&3u)|(((votes>>19)&1u)<<2)|
                       (((votes>>18)&1u)<<3)|(((votes>>26)&1u)<<4);
    const unsigned mux=((sda>>2)&15u)|(((scl>>2)&15u)<<4);
    Report obs={};
    bool valid=true;
    touchClocks(obs,gcc,&valid);
    wifiClocks(obs,gcc,&valid);
    if(!valid)return {};
    unsigned pins=0;
    constexpr unsigned lines[]={80,81,82,94,96};
    for(unsigned i=0;i<5;++i) {
        const unsigned cfg=tlmm[lines[i]*0x400],io=tlmm[lines[i]*0x400+1];
        if(cfg==0xffffffffu || io==0xffffffffu)return {};
        pins|=((io>>((cfg>>9)&1u))&1u)<<i;
    }
    return {qup,votes&63u,mux,obs.tOff,obs.wOff,obs.gdsc,pins,1};
}
constexpr unsigned BoardCheck=1u<<25;
static void inventory(Board &board) {
    // Same reserved command database read by GpuPowerProbe on this board.
    // Use aligned device reads and a private snapshot. Never access the RSC.
    constexpr unsigned bytes=0x20000;
    Window db;
    if(!db.open(0x81c60000,bytes)){board.db=DbMap;return;}
    auto words=static_cast<uint32_t *>(IOMallocData(bytes));
    if(!words){board.db=DbMemory;return;}
    for(unsigned i=0;i<bytes/4;++i)words[i]=db.p[i];
    resources(board,reinterpret_cast<const uint8_t *>(words),bytes);
    IOFreeData(words,bytes);
}
static void inspectBoard(Board &b,const GateSample &s,const volatile uint32_t *gcc,
                         const volatile uint32_t *tlmm) {
    // SDA, SCL, IRQ, WLAN_EN, BT_EN, SW_CTRL, PERST, CLKREQ, WAKE.
    constexpr unsigned lines[]={44,45,25,80,81,82,94,95,96};
    unsigned outputs=0,levels=0,known=0,latch=0;
    for(unsigned i=0;i<9;++i) {
        const unsigned cfg=tlmm[lines[i]*0x400],io=tlmm[lines[i]*0x400+1];
        if(cfg==0xffffffffu || io==0xffffffffu){evaluate(b,{});return;}
        outputs|=((cfg>>9)&1u)<<i;
        levels|=(io&1u)<<i;
        // Compare bits of one IO word only for GPIO outputs on WLAN_EN/PERST.
        // A readback mismatch is ambiguous and says nothing about rail voltage.
        if((lines[i]==80 || lines[i]==94) && !(cfg&0x3cu) && (cfg&0x200u)) {
            known|=1u<<i;
            latch|=((io>>1)&1u)<<i;
        }
    }
    // The AHB branches can report CLK_OFF while idle under HW_CTL.
    const unsigned master=gcc[0x2327c/4],slave=gcc[0x23280/4];
    if(master!=0xffffffffu && slave!=0xffffffffu) {
        b.valid=1;b.levels=levels;b.outputs=outputs;
        b.gpioKnown=known;b.gpioLatch=latch;
        b.hwGated=((master>>1)&1u)|(slave&2u);
    }
    evaluate(b,s);
}
static void worker(void *arg,wait_result_t) {
    const unsigned opts=unsigned(reinterpret_cast<uintptr_t>(arg));
    Report r={};
    r.mode=opts&255;
    Window gcc,tlmm;
    if(!gcc.open(0x100000,0x70000) || !tlmm.open(0xf100000,0x64000)){
        r.w=WMap;r.t=TMap;
    } else {
        bluetooth(r,gcc.p,tlmm.p);
        wifi(r,gcc.p,tlmm.p);
        publish(r);
        if(r.mode==Events) {
            // Start the short observation window after display activity, never
            // hold GENI or block the display worker while waiting for it.
            for(unsigned i=0;i<750 && native_legacy_transfer_calls<2;++i)IOSleep(100);
            if(native_legacy_transfer_calls<2)r.t=TNoDesktop;
        }
        if(r.t==TPending)touch(r,gcc.p,tlmm.p,(opts>>8)&0xffffu);
        if((opts&Recheck) && r.mode==Observe) {
            r.early=gates(gcc.p,tlmm.p);
            r.gateStage=1;
            publish(r);
            // Bounded sleep on this worker only. A transfer call can fail.
            // It is a timing marker, never evidence of a visible desktop.
            for(unsigned i=0;i<150 && native_legacy_transfer_calls<200;++i)IOSleep(500);
            r.gateStage=native_legacy_transfer_calls>=200?2:3;
            // Keep the 128 KiB database copy outside the two adjacent reads.
            if(opts&BoardCheck)inventory(r.board);
            r.late=gates(gcc.p,tlmm.p);
            if(opts&BoardCheck)inspectBoard(r.board,r.late,gcc.p,tlmm.p);
        }
    }
    for(unsigned n=0;n<4;++n){if(publish(r))break;IOSleep(1);}
}
static unsigned options() {
    unsigned mode=0;
    if(!PE_parse_boot_argn("xi",&mode,sizeof mode) || mode<Observe || mode>Events)return 0;
    char tag[32]={};
    if(!PE_parse_boot_argn("build-tag",tag,sizeof tag))return 0;
    unsigned expected=0,conflict=0;
    const char *names[]={"touch","wifi","bluetooth","swipe","touch-hid"};
    for(auto name:names)if(PE_parse_boot_argn(name,&conflict,sizeof conflict))return 0;
    if(PE_parse_boot_argn("xb",&conflict,sizeof conflict)) {
        if(mode!=Observe || (strcmp(tag,"X710M164") && strcmp(tag,"X710M165") && strcmp(tag,"X710M166")) || conflict!=1)return 0;
        unsigned dpu=2,half=0;
        if(!PE_parse_boot_argn("dpu-scanout",&dpu,sizeof dpu) || dpu ||
           !PE_parse_boot_argn("fb-half",&half,sizeof half) || half!=2)return 0;
        if(!strcmp(tag,"X710M166"))return Observe|Recheck|BoardCheck;
        return !strcmp(tag,"X710M165")?Observe|Recheck:unsigned(Observe);
    }
    if(mode==Observe && !strcmp(tag,"X710IOP"))return mode;
    if(mode==Identify && !strcmp(tag,"X710IOI"))return mode;
    if(mode==Events && !strcmp(tag,"X710IOE") && PE_parse_boot_argn("ti",&expected,sizeof expected) &&
       expected && expected<0xffff)return mode|(expected<<8);
    return 0;
}
} // namespace x710io

#include "X710Trial.h"

extern "C" void x710_io_start(void) {
    using namespace x710io;
    bool idOnly=false;
    if(trial::enabled(idOnly)) {
        if(__atomic_exchange_n(&started,1u,__ATOMIC_ACQUIRE))return;
        trial::identifyOnly=idOnly;
        trial::mark(trial::Waiting);
        thread_t thread=nullptr;
        if(kernel_thread_start(trial::worker,nullptr,&thread)==KERN_SUCCESS)thread_deallocate(thread);
        else trial::mark(trial::Stopped);
        return;
    }
    const unsigned opts=options();
    if(!opts || __atomic_exchange_n(&started,1u,__ATOMIC_ACQUIRE))return;
    Report r={};r.mode=opts&255;publish(r);
    thread_t thread=nullptr;
    if(kernel_thread_start(worker,reinterpret_cast<void *>(uintptr_t(opts)),&thread)==KERN_SUCCESS)
        thread_deallocate(thread);
    else {r.t=TMap;r.w=WMap;r.reason=255;publish(r);}
}
extern "C" unsigned x710_io_report(char *row,unsigned cap) {
    using namespace x710io;
    if(__atomic_load_n(&trial::state,__ATOMIC_ACQUIRE))return trial::report(row,cap);
    if(!__atomic_load_n(&started,__ATOMIC_ACQUIRE) || __atomic_exchange_n(&lockWord,1u,__ATOMIC_ACQUIRE))return 0;
    const Report r=latest;
    __atomic_store_n(&lockWord,0u,__ATOMIC_RELEASE);
    if(!r.mode)return 0;
    const int n=snprintf(row,cap,
        "[x710 io2] %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u",
        r.mode,r.t,r.w,r.tOff,r.wOff,r.gdsc,r.pins,r.irq,r.protocol,r.devId,r.pcie,r.link,r.reason,
        r.batches,r.presses,r.moves,r.releases,r.peak,r.other,r.quadrant,r.btSample,r.btClockOff,r.btMux);
    if(n<=0 || unsigned(n)>=cap)return 0;
    if(!r.gateStage)return unsigned(n);
    const auto &a=r.early,&b=r.late;
    const int m=snprintf(row+n,cap-unsigned(n),
        " gates1 %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u",
        r.gateStage,a.valid,a.touchVotes,a.wifiVotes,a.mux,a.tOff,a.wOff,a.domains,a.pins,
        b.valid,b.touchVotes,b.wifiVotes,b.mux,b.tOff,b.wOff,b.domains,b.pins);
    if(m<=0 || unsigned(m)>=cap-unsigned(n))return 0;
    const unsigned pos=unsigned(n)+unsigned(m);
    const auto &d=r.board;
    if(!d.db)return pos;
    const int k=snprintf(row+pos,cap-pos," board2 %u %u %u %u %u %u %u %u %u %u",
        d.db,d.found,d.valid,d.outputs,d.levels,d.hwGated,d.touchBlock,d.wifiBlock,d.gpioKnown,d.gpioLatch);
    return k>0 && unsigned(k)<cap-pos?pos+unsigned(k):0;
}
