// Host-only XNU API substitutes. Compile the actual translation unit and
// exercise its kernel hooks against simulated register windows.
#include <stdint.h>
#include "GeniI2c.h"
using wait_result_t=int;
using thread_t=void *;
constexpr unsigned kIOMapAnywhere=1,kIOMapInhibitCache=2,KERN_SUCCESS=0;
struct IOMemoryMap {
    uintptr_t getVirtualAddress();
    uint64_t getPhysicalAddress();
    uint64_t getLength();
    void release();
    uint64_t base,length;
    void *va;
};
struct IODeviceMemory {
    static IODeviceMemory *withRange(uint64_t,unsigned);
    IOMemoryMap *map(unsigned);
    void release();
    IOMemoryMap window;
};
extern void thread_deallocate(thread_t);
extern int kernel_thread_start(void (*)(void *,wait_result_t),void *,thread_t *);
extern void IODelay(unsigned);
extern void IOSleep(unsigned);
extern bool PE_parse_boot_argn(const char *,void *,unsigned);
extern void absolutetime_to_nanoseconds(uint64_t,uint64_t *);
extern uint64_t mach_absolute_time();
#ifdef TARGET_OBJECT
extern "C" int strcmp(const char *,const char *);
extern "C" int snprintf(char *,unsigned long,const char *,...) __attribute__((format(printf,3,4)));
#else
#include <cassert>
#include <cstdio>
#include <cstring>
#include <cstdlib>
static int prepareModel(GeniI2c *,const GeniIo *,uint8_t,uint32_t *);
#define geni_i2c_prepare prepareModel
#endif
#define X710_HOST 1
#include "X710IoProbe.cpp"
#ifndef TARGET_OBJECT
#undef geni_i2c_prepare
using namespace x710io;
extern "C" {volatile uint32_t native_legacy_transfer_calls=2;}
static unsigned xi,ti,failAt,clockTicks,threadCount,opens[5],maps,prepares;
static const char *buildTag,*conflict;
static uint32_t gccRegs[0x70000/4],pins[0x64000/4],root[0x2000/4],cfg[1024],se[0x4000/4];
static IODeviceMemory mem;
uintptr_t IOMemoryMap::getVirtualAddress(){return uintptr_t(va);}
uint64_t IOMemoryMap::getPhysicalAddress(){return base;}
uint64_t IOMemoryMap::getLength(){return length;}
void IOMemoryMap::release(){assert(maps);--maps;delete this;}
void IODeviceMemory::release(){}
IOMemoryMap *IODeviceMemory::map(unsigned){++maps;return new IOMemoryMap(window);}
IODeviceMemory *IODeviceMemory::withRange(uint64_t a,unsigned n) {
    struct Range {uint64_t base;uint32_t *p;unsigned bytes;};
    static const Range windows[]={{0x100000,gccRegs,sizeof gccRegs},{0xf100000,pins,sizeof pins},
        {0x60000000,root,sizeof root},{cfgBase,cfg,sizeof cfg},{0xa90000,se,sizeof se}};
    for(unsigned i=0;i<5;i++)if(a==windows[i].base) {
        assert(n==windows[i].bytes);
        ++opens[i];
        if(failAt==a)return nullptr;
        mem.window={a,n,windows[i].p};return &mem;
    }
    abort();
}
int kernel_thread_start(void (*f)(void *,int),void *arg,thread_t *t){++threadCount;f(arg,0);*t=&mem;return 0;}
void thread_deallocate(thread_t t){assert(t==&mem);}
void IODelay(unsigned us){clockTicks+=us;}
static bool simulateHandoff;
void IOSleep(unsigned ms) {
    clockTicks+=1000*ms;
    if(simulateHandoff && ms==500) {
        assert(latest.gateStage==1 && latest.early.valid && !latest.late.valid);
        native_legacy_transfer_calls=200;
        gccRegs[0x52008/4]|=1u<<21;
        gccRegs[0x23280/4]=0;
    }
}
uint64_t mach_absolute_time(){return uint64_t(clockTicks)*1000;}
void absolutetime_to_nanoseconds(uint64_t t,uint64_t *ns){*ns=t;}
bool PE_parse_boot_argn(const char *name,void *dst,unsigned n) {
    if(!strcmp(name,"build-tag")){assert(strlen(buildTag)<n);strcpy(static_cast<char *>(dst),buildTag);return true;}
    assert(n==4);
    if(!strcmp(name,"xi"))*static_cast<unsigned *>(dst)=xi;
    else if(!strcmp(name,"ti"))*static_cast<unsigned *>(dst)=ti;
    else if(!strcmp(name,"fb-half"))*static_cast<unsigned *>(dst)=2;
    else if(!strcmp(name,"dpu-scanout"))*static_cast<unsigned *>(dst)=0;
    else if(conflict && !strcmp(conflict,name))*static_cast<unsigned *>(dst)=1;
    else return false;
    return true;
}

// Interpose only on the register callbacks. Run the real GeniI2c.c state machine.
enum Sim { Normal,Stuck,Nack,Overflow,Empty,WrongId,InvalidId };
static Sim sim;
static unsigned status,cmd,offset,words,reads;
static uint8_t bytes[512];
static GeniIo original;
static uint32_t regRead(void *ctx,uint32_t reg) {
    if(reg==GENI_M_IRQ_STATUS)return status;
    if(reg==GENI_RX_FIFO_STATUS)return words;
    if(reg==GENI_RX_FIFO) {
        assert(words && offset+4<=sizeof bytes);--words;
        uint32_t val=0;memcpy(&val,bytes+offset,4);offset+=4;return val;
    }
    return original.read(ctx,reg);
}
static void regWrite(void *ctx,uint32_t reg,uint32_t val) {
    original.write(ctx,reg,val);
    if(reg==GENI_M_IRQ_CLEAR)status&=~val;
    if(reg==GENI_TX_FIFO) {
        assert(val==0x22 || val==0x60 || val==0x61);
        cmd=val;status=GENI_M_CMD_DONE;
    }
    if(reg!=GENI_M_CMD0)return;
    assert(((val>>9)&127)==0x49);
    if((val>>27)==GENI_OP_WRITE) {
        assert(val&GENI_STOP_STRETCH);
        status=sim==Stuck?0:sim==Nack?GENI_M_CMD_FAILURE:GENI_M_TX_WATERMARK;
        return;
    }
    assert((val>>27)==GENI_OP_READ);
    const unsigned length=se[GENI_RX_LEN/4];
    assert(length<=sizeof bytes);
    memset(bytes,0,sizeof bytes);words=(length+3)/4;offset=0;
    if(cmd==0x22) {
        assert(length==5);
        if(sim!=InvalidId){bytes[2]=0x12;bytes[3]=sim==WrongId?0x35:0x34;}
    } else if(cmd==0x60) {
        assert(length==16);++reads;
        if(sim==Overflow){bytes[0]=0x40;bytes[7]=32;}
        else if(sim!=Empty && reads==1){bytes[0]=0x40;bytes[7]=1;}
        else if(sim!=Empty && reads==2){bytes[0]=0x80;bytes[1]=50;bytes[2]=80;}
        else if(sim!=Empty && reads==3){bytes[0]=0xc0;bytes[7]=1;}
    } else {
        assert(cmd==0x61 && length==16);
        bytes[0]=reads==1?0x64:0xe4;bytes[1]=0x63;bytes[2]=0x9f;bytes[3]=0xff;
    }
    status=GENI_M_RX_LAST|GENI_M_CMD_DONE;
}
static int prepareModel(GeniI2c *g,const GeniIo *io,uint8_t address,uint32_t *config) {
    ++prepares;
    original=*io;GeniIo bus={regRead,regWrite,io->ctx};
    return geni_i2c_prepare(g,&bus,address,config);
}
static void reset(unsigned mode=1) {
    assert(!maps);
    simulateHandoff=false;started=0;latest={};failAt=0;conflict=nullptr;
    memset(opens,0,sizeof opens);memset(pins,0,sizeof pins);memset(se,0,sizeof se);
    memset(root,0,sizeof root);memset(gccRegs,0,sizeof gccRegs);
    cmd=words=status=offset=reads=threadCount=clockTicks=prepares=0;
    xi=mode;ti=0x1234;sim=Normal;native_legacy_transfer_calls=2;
    buildTag=mode==1?"X710IOP":mode==2?"X710IOI":"X710IOE";
    gccRegs[0x6b004/4]=gccRegs[0x6c000/4]=offBit;
    pins[80*0x400+1]=pins[94*0x400+1]=1;
    pins[44*0x400]=pins[45*0x400]=4;
    root[0x728/4]=0x11;root[0x72c/4]=16;root[0x80/4]=0x20120000;
    auto a=root+0x400;a[0]=4;a[1]=offBit;a[2]=cfgBase;a[4]=cfgBase+0xfffff;a[5]=1u<<24;
    cfg[0]=target;
    se[GENI_FW_REVISION/4]=GENI_PROTO_I2C<<8;
    se[GENI_CLK_CFG/4]=1;se[GENI_SCL_COUNTERS/4]=1;
    se[GENI_TX_PACK0/4]=123;se[GENI_M_IRQ_EN/4]=121;se[GENI_SE_IRQ_EN/4]=7;
}
extern "C" size_t append_snapshot(char *,size_t);
static void run(unsigned t,unsigned w,bool print=false) {
    uint32_t oldRoot[0x2000/4],oldSe[0x4000/4];
    memcpy(oldRoot,root,sizeof root);memcpy(oldSe,se,sizeof se);
    x710_io_start();x710_io_start();
    assert(!maps && threadCount==1 && !memcmp(oldRoot,root,sizeof root));
    if(!prepares)assert(!clockTicks || t==TNoDesktop || latest.gateStage);
    assert(latest.t==t && latest.w==w);
    if(!prepares)assert(!memcmp(oldSe,se,sizeof se));
    else assert(se[GENI_TX_PACK0/4]==123 && se[GENI_SE_IRQ_EN/4]==7 && se[GENI_M_IRQ_EN/4]==121);
    char line[256];
    assert(!x710_io_report(line,3) && x710_io_report(line,sizeof line)==strlen(line));
    const unsigned len=unsigned(strlen(line));
    assert(!x710_io_report(line,len) && x710_io_report(line,len+1)==len);
    char text[512]={};
    assert(append_snapshot(text,200)==0 && !text[0]);
    assert(append_snapshot(text,sizeof text)==strlen(line)+1);
    assert(!strncmp(text,line,strlen(line)) && text[strlen(line)]=='\n');
    if(print)fputs(text,stdout);
}
int main() {
    reset(0);x710_io_start();assert(!started);
    reset();buildTag="X710M163A";x710_io_start();assert(!started);
    reset(3);ti=0;x710_io_start();assert(!started);
    reset();buildTag="X710M165";conflict="xb";
    gccRegs[0x23280/4]=gccRegs[0x184e4/4]=offBit;
    gccRegs[0x6b004/4]=0;
    gccRegs[0x52008/4]=(7u<<18)|0x29;
    simulateHandoff=true;
    run(TClock,WPower,true);assert(!prepares && !opens[2] && !opens[3] && !opens[4]);
    assert(clockTicks==500000 && latest.gateStage==2 && latest.early.touchVotes==13);
    assert(latest.early.tOff==18 && latest.late.tOff==16 && latest.late.touchVotes==15);
    assert(latest.late.wifiVotes==41 && latest.late.mux==17 && latest.late.domains==2);
    reset();buildTag="X710M165";conflict="xb";gccRegs[0x52008/4]=0xffffffffu;
    run(TReady,WTarget);
    assert(!prepares && latest.gateStage==3 && clockTicks==75000000 && !latest.early.valid && !latest.late.valid);
    assert(opens[2]==1 && opens[3]==1 && opens[4]==1);
    reset();buildTag="X710M165";conflict="xb";gccRegs[0x184e4/4]=0xffffffffu;
    native_legacy_transfer_calls=200;
    run(TClock,WTarget);assert(!opens[4] && latest.gateStage==2 && !latest.early.valid && !latest.late.valid);
    reset(2);buildTag="X710M165";conflict="xb";x710_io_start();assert(!started);
    reset();buildTag="X710M164";conflict="xb";
    gccRegs[0x1e754/4]=offBit;
    for(unsigned i=0;i<4;++i)pins[(76+i)*0x400]=(i+1)*4;
    run(TReady,WTarget);assert(!prepares && latest.btSample && latest.btClockOff && latest.btMux==0x4321);
    reset();gccRegs[0x1e754/4]=0xffffffffu;run(TReady,WTarget);assert(!latest.btSample);
    reset();conflict="wifi";x710_io_start();assert(!started);
    reset();conflict="touch";x710_io_start();assert(!started);
    reset();run(TReady,WTarget,true);assert(!prepares && opens[3]==1);
    reset();gccRegs[0x184e4/4]=offBit;gccRegs[0x6b004/4]=0;
    run(TClock,WPower,true);assert(!opens[2] && !opens[3] && !opens[4]);
    reset();failAt=0x100000;run(TMap,WMap);
    reset(2);pins[44*0x400]=0;gccRegs[0x6b020/4]=offBit;run(TPins,WClock);assert(!opens[2] && !opens[4]);
    reset(2);se[GENI_FW_REVISION/4]=1<<8;pins[80*0x400+1]=0;run(TProtocol,WPins);
    reset(2);se[GENI_CLK_CFG/4]=0;root[0x728/4]=0;run(TTiming,WLink);assert(!opens[3]);
    reset(2);se[GENI_STATUS/4]=1;root[0x401]=0;run(TBusy,WWindow);assert(!opens[3]);
    reset(2);se[GENI_M_IRQ_STATUS/4]=1;root[0x405]=0;run(TBusy,WWindow);assert(!prepares && !opens[3]);
    reset(2);cfg[0]=0xffffffffu;run(TIdentified,WNoDevice);assert(!reads);
    reset(2);cfg[0]=0x110717cb;run(TIdentified,WOther,true);assert(!reads && latest.devId==ti);
    reset(2);sim=Stuck;run(TTransfer,WTarget);assert(latest.reason==GeniErrTimeout && clockTicks<15000);
    reset(2);sim=Nack;run(TTransfer,WTarget);assert(latest.reason==GeniErrBus);
    reset(2);sim=InvalidId;run(TBadId,WTarget);
    reset(3);native_legacy_transfer_calls=0;run(TNoDesktop,WTarget);assert(!prepares && clockTicks==75000000);
    reset(3);sim=WrongId;run(TWrongId,WTarget);assert(!reads);
    reset(3);sim=Overflow;run(TPacket,WTarget);
    reset(3);sim=Empty;run(TComplete,WTarget);assert(!latest.peak && clockTicks<=15100000);
    reset(3);run(TComplete,WTarget,true);
    assert(latest.peak==2 && latest.presses==2 && latest.releases==2 && latest.moves==1);
    Frame f={};uint8_t batch[32]={0x40,0,0,0,0,0,0,1};
    batch[16]=0x64;batch[17]=0x63;batch[18]=0x9f;batch[19]=0xff;
    assert(decode(f,batch,32) && f.active()==2);
    Finger a=landscape(f.f[9],true),b=landscape(f.f[9],false);
    assert(a.x==0 && a.y==1599 && b.x==2559 && b.y==0 && normal(b.x,2559)==32767);
    batch[0]=0xc0;batch[16]=0x68;assert(!decode(f,batch,32) && f.active()==2);
    assert(!decode(f,batch,31) && !decode(f,batch,16));
    batch[16]=0x64;batch[17]=0x64;assert(!decode(f,batch,32) && f.active()==2);
    batch[7]=0;assert(decode(f,batch,16) && f.active()==1 && f.f[9].down);
    f.clear();assert(!f.active());
    puts("PASS simulated XNU entry, clock/PCIe guards, STM transfer, failures, two-finger events, restore, deadline");
}
#endif
