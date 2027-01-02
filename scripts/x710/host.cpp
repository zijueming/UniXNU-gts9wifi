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
extern void *IOMallocData(unsigned long);
extern void IOFreeData(void *,unsigned long);
extern void IOSleep(unsigned);
extern bool PE_parse_boot_argn(const char *,void *,unsigned);
extern void absolutetime_to_nanoseconds(uint64_t,uint64_t *);
extern uint64_t mach_absolute_time();
#ifdef TARGET_OBJECT
extern "C" int strcmp(const char *,const char *);
extern "C" int snprintf(char *,unsigned long,const char *,...) __attribute__((format(printf,3,4)));
#else
#include <cassert>
#include <initializer_list>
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
static unsigned xi,ti,failAt,clockTicks,threadCount,opens[6],maps,prepares;
static uint32_t commandDb[0x20000/4];
static bool noMemory;
void *IOMallocData(unsigned long bytes){return noMemory?nullptr:malloc(bytes);}
void IOFreeData(void *p,unsigned long){free(p);}
static const char *buildTag,*conflict;
static uint32_t gccRegs[0x70000/4],pins[0x64000/4],root[0x2000/4],cfg[1024],se[0x4000/4];
static IODeviceMemory mem;
static uint32_t pcore[0x4000/4],pobs[0x8000/4],rsc[0x10000/4],rails[2];
static bool shared,denyLock,dropComplete,dropReady,slowRail,stale,failAnalog;
static unsigned sent,lastSent,slotRead;
extern "C" bool sm8550_apps_smmu_lock(void){assert(!shared);return shared=!denyLock;}
extern "C" void sm8550_apps_smmu_unlock(void){assert(shared);shared=false;}
static constexpr unsigned tcs=(0xd00+2*672)/4;
static void powerSetup(bool cold) {
    assert(!shared);denyLock=dropComplete=dropReady=slowRail=stale=failAnalog=false;
    sent=lastSent=slotRead=0;
    memset(pcore,0,sizeof pcore);memset(pobs,0,sizeof pobs);memset(rsc,0,sizeof rsc);
    pcore[0]=0x70000001;pcore[1]=512;pcore[0x800+33]=0x101cc00;pcore[0x800+42]=0x101ce00;
    rails[0]=cold?0x00030708:0x80830708;
    rails[1]=cold?0x00030c80:0x80830ce4;
    rsc[0]=0x30001;rsc[3]=(16u<<27)|(8u<<12);
    for(unsigned j=0;j<3;++j)rsc[(0xd00+j*672+0x28)/4]=1;
}
static bool powerStep() {
    for(unsigned i=0;i<2;++i) {
        auto o=pobs+(i?42:33)*8;
        if(!o[0])continue;
        const unsigned reg=(o[0]>>4)&255;
        assert(!shared && o[0]>>27==1);
        o[2]=1;o[0]=0;
        switch(reg){
            case 4:o[6]=0x6b04;break;
            case 0x46:o[6]=rails[i]>>24;break;
            case 8:o[6]=(rails[i]>>16)&255;break;
            case 0x40:o[6]=rails[i]&65535u;break;
            default:abort();
        }
        if(++slotRead==64 && slowRail)rails[0]=0x00030708;
        return true;
    }
    if(!shared)return false;
    auto c=rsc+tcs;
    if(c[9]!=0x1010000 || dropComplete || stale)return true;
    if(c[10]==1){c[10]=0;return true;}
    c[10]=1;
    assert(c[8]==7 && c[11]==7 && !rsc[0xd00/4]);
    unsigned i=c[14]==0x40100;
    assert(c[14]==0x40000+0x100*i && sent<2);
    if(i)assert(rails[0]==0x80830708 && (!sent || clockTicks-lastSent>=1000));
    else assert(!sent && rails[1]==0x00030c80);
    const unsigned offsets[]={0,8,4},values[]={i?3300u:1800u,7,1};
    for(unsigned k=0;k<3;++k) {
        auto q=c+k*6;
        assert(q[13]==0x10108 && q[14]==c[14]+offsets[k] && q[15]==values[k]);
        q[16]=0x10100;
    }
    lastSent=clockTicks;++sent;
    if(!dropReady && !(failAnalog && i))rails[i]=i?0x80830ce4:0x80830708;
    return true;
}
uintptr_t IOMemoryMap::getVirtualAddress(){return uintptr_t(va);}
uint64_t IOMemoryMap::getPhysicalAddress(){return base;}
uint64_t IOMemoryMap::getLength(){return length;}
void IOMemoryMap::release(){assert(maps);--maps;delete this;}
void IODeviceMemory::release(){}
IOMemoryMap *IODeviceMemory::map(unsigned){++maps;return new IOMemoryMap(window);}
IODeviceMemory *IODeviceMemory::withRange(uint64_t a,unsigned n) {
    if(a==0xc400000 || a==0xc440000 || a==0x17a20000) {
        if(failAt==a)return nullptr;
        assert(!shared);
        assert(n==(a==0xc400000?sizeof pcore:a==0xc440000?sizeof pobs:sizeof rsc));
        mem.window={a,n,a==0xc400000?pcore:a==0xc440000?pobs:rsc};return &mem;
    }
    struct Range {uint64_t base;uint32_t *p;unsigned bytes;};
    static const Range windows[]={{0x100000,gccRegs,sizeof gccRegs},{0xf100000,pins,sizeof pins},
        {0x60000000,root,sizeof root},{cfgBase,cfg,sizeof cfg},{0xa90000,se,sizeof se},{0x81c60000,commandDb,sizeof commandDb}};
    for(unsigned i=0;i<6;i++)if(a==windows[i].base) {
        assert(n==windows[i].bytes);
        ++opens[i];
        if(failAt==a)return nullptr;
        mem.window={a,n,windows[i].p};return &mem;
    }
    abort();
}
int kernel_thread_start(void (*f)(void *,int),void *arg,thread_t *t){++threadCount;f(arg,0);*t=&mem;return 0;}
void thread_deallocate(thread_t t){assert(t==&mem);}
static void (*padStep)()=nullptr;
static void (*padWait)(unsigned)=nullptr;
void IODelay(unsigned us){clockTicks+=us;if(!powerStep() && padStep)padStep();}
static bool simulateHandoff;
void IOSleep(unsigned ms) {
    clockTicks+=1000*ms;
    if(padWait)padWait(ms);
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
    else if(!strcmp(name,"ti") && ti)*static_cast<unsigned *>(dst)=ti;
    else if(!strcmp(name,"usb") || !strcmp(name,"platform-sleep"))*static_cast<unsigned *>(dst)=0;
    else if(!strcmp(name,"fb-half"))*static_cast<unsigned *>(dst)=2;
    else if(!strcmp(name,"dpu-scanout"))*static_cast<unsigned *>(dst)=0;
    else if(conflict && !strcmp(conflict,name))*static_cast<unsigned *>(dst)=1;
    else return false;
    return true;
}

// Interpose only on the register callbacks. Run the real GeniI2c.c state machine.
enum Sim { Normal,Stuck,Nack,Overflow,Empty,WrongId,InvalidId,Gesture,PrepareRace };
static Sim sim;
static unsigned status,cmd,offset,words,reads;
static uint8_t bytes[512];
static GeniIo original;
static uint32_t regRead(void *ctx,uint32_t reg) {
    if(sim==PrepareRace && reg==GENI_IF_DISABLE)return 1;
    if(reg==GENI_M_IRQ_STATUS)return status;
    if(reg==GENI_RX_FIFO_STATUS)return words;
    if(reg==GENI_RX_FIFO) {
        assert(words && offset+4<=sizeof bytes);--words;
        uint32_t val=0;memcpy(&val,bytes+offset,4);offset+=4;return val;
    }
    return original.read(ctx,reg);
}
static bool periodicC2;
static unsigned setupCount,failSetup,centerReports;
static void regWrite(void *ctx,uint32_t reg,uint32_t val) {
    original.write(ctx,reg,val);
    if(reg==GENI_M_IRQ_CLEAR)status&=~val;
    if(reg==GENI_TX_FIFO) {
        if(val!=0x22 && val!=0x60 && val!=0x61) {
            constexpr unsigned sequence[]={0x6130,0x62,0x100a0};
            assert(xi==5 && setupCount<3 && sequence[setupCount]==val);
            assert(se[GENI_TX_LEN/4]==(setupCount==1?1u:3u));
            if(++setupCount==failSetup){status=GENI_M_CMD_FAILURE;return;}
        }
        cmd=val;status=GENI_M_CMD_DONE;
    }
    if(reg!=GENI_M_CMD0)return;
    assert(((val>>9)&127)==0x49);
    if((val>>27)==GENI_OP_WRITE) {
        assert((val&GENI_STOP_STRETCH) || (xi==5 && (se[GENI_TX_LEN/4]==3 || se[GENI_TX_LEN/4]==1)));
        status=sim==Stuck?0:sim==Nack?GENI_M_CMD_FAILURE:GENI_M_TX_WATERMARK;
        return;
    }
    assert((val>>27)==GENI_OP_READ);
    const unsigned length=se[GENI_RX_LEN/4];
    assert(length<=sizeof bytes);
    memset(bytes,0,sizeof bytes);words=(length+3)/4;offset=0;
    if(cmd==0x22) {
        assert(length==5);
        if((xi==5 || xi==6) && sim!=WrongId){bytes[0]='S';bytes[1]='T';bytes[2]=0x39;bytes[3]=0x36;bytes[4]=3;}
        else if(sim!=InvalidId){bytes[2]=0x12;bytes[3]=sim==WrongId?0x35:0x34;}
    } else if(cmd==0x60) {
        assert(length==16);++reads;
        if(sim==Gesture) {
            // Test direct mode and the reserved shortcut, ending with malformed FIFO.
            if(reads==1 || reads==11 || reads==21 || reads==31)bytes[0]=0x40;
            if(reads==9 || reads==19 || reads==29 || reads==32)bytes[0]=0xc0;
            if(reads==1){bytes[2]=159;bytes[3]=15;}
            if(reads==11){bytes[1]=99;bytes[3]=240;}
            if(reads==21){bytes[1]=99;bytes[2]=159;bytes[3]=255;}
            if(reads==31){bytes[1]=50;bytes[2]=80;}
            if(reads==33){bytes[0]=0x40;bytes[7]=32;}
            if(periodicC2 && !bytes[0] && !(reads%2)){bytes[0]=0xf3;bytes[1]=0xc2;}
        }
        else if(sim==Overflow || (sim==Empty && xi==5 && reads==61)){bytes[0]=0x40;bytes[7]=32;}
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
    trial::idNackSlot=trial::idRetries=0;
    trial::state=0;simulateHandoff=false;started=0;latest={};failAt=0;conflict=nullptr;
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
static void mockDatabase() {
    memset(commandDb,0,sizeof commandDb);
    commandDb[0]=1;commandDb[1]=QCOM_CMD_DB_MAGIC;
    commandDb[2]=4;commandDb[3]=(10u<<16)|240;
    const char names[][8]={"ldob12","ldob14","ldob15","smpg2","smpe4","smpg6","smpg4","smpg5","ldoe1","ldoe3"};
    for(unsigned i=0;i<10;++i) {
        auto row=commandDb+36+6*i;
        memcpy(row,names[i],8);
        row[4]=0x40000+256*i;
    }
}
static void boardSetup() {
    reset();buildTag="X710M166";conflict="xb";
    native_legacy_transfer_calls=200;
    mockDatabase();
    gccRegs[0x23280/4]=offBit|2;gccRegs[0x184e4/4]=offBit;
    for(auto o:{0x6b020,0x6b02c,0x6b038,0x6b03c,0x6b048,0x6b01c})gccRegs[o/4]=offBit;
    gccRegs[0x6b004/4]=gccRegs[0x6c000/4]=0;
    pins[44*0x400]=pins[45*0x400]=0;
    pins[80*0x400+1]=pins[94*0x400+1]=0;
    pins[96*0x400+1]=1;
}
struct BusOwner {
    unsigned stop,clocks=0,mux=0,reads=0;
    bool exclusive(){return stop!=1;}
    bool powerConfirmed(unsigned mask){assert(mask==3);return stop!=2;}
    bool getClocks(unsigned mask) {
        assert(mask==0x43c0000u && !(gccRegs[0x52008/4]&mask));
        if(stop==3)return false;
        gccRegs[0x52008/4]|=mask;
        gccRegs[0x23280/4]=2;gccRegs[0x184e4/4]=0;
        clocks=1;return true;
    }
    bool i2cIdle(){
        assert(clocks);
        return stop!=4 && ((se[GENI_FW_REVISION/4]>>8)&255)==GENI_PROTO_I2C && quiet(se);
    }
    bool getPins(unsigned a,unsigned b,unsigned f){
        assert(clocks && a==44 && b==45 && f==1);
        if(stop==5)return false;
        assert(!pins[44*0x400] && !pins[45*0x400]);
        pins[44*0x400]=pins[45*0x400]=4;
        mux=1;return true;
    }
    bool linesHigh(){assert(mux);return stop!=6;}
    unsigned readStmId(){
        assert(mux && clocks);++reads;
        Report r={};r.mode=Identify;
        if(stop==7)sim=InvalidId;
        touch(r,gccRegs,pins,0);
        return r.t==TIdentified?r.devId:0;
    }
    bool putPins(){
        assert(mux && clocks);mux=0;
        pins[44*0x400]=pins[45*0x400]=0;
        return stop!=8;
    }
    bool putClocks(){
        assert(!mux && clocks);clocks=0;
        gccRegs[0x52008/4]&=~qupVotes;
        gccRegs[0x23280/4]=offBit|2;gccRegs[0x184e4/4]=offBit;
        return stop!=9;
    }
};
static void boardTests() {
    const BusResult expect[]={Identified,Denied,Denied,ClockFailed,BusFailed,PinFailed,BusFailed,IdFailed,RestoreFailed,RestoreFailed};
    for(unsigned i=0;i<10;++i) {
        boardSetup();
        gccRegs[0x52008/4]=0x81; // unrelated owners
        BusOwner owner{i};
        unsigned id=0xffff;
        assert(identifyOnce(owner,id)==expect[i] && id==(i?0u:0x1234u));
        assert(!owner.clocks && !owner.mux && owner.reads==unsigned(!i || i>=7));
        assert(gccRegs[0x52008/4]==0x81 && !pins[44*0x400] && !pins[45*0x400]);
        assert(prepares==owner.reads && !maps);
    }
    for(Sim fault:{Stuck,Nack,InvalidId}) {
        boardSetup();sim=fault;
        BusOwner bus{0};unsigned id=0xffff;
        assert(identifyOnce(bus,id)==IdFailed && !id && !bus.mux && !bus.clocks);
        assert(!gccRegs[0x52008/4] && !pins[44*0x400] && !pins[45*0x400] && !maps);
    }
    boardSetup();
    static uint32_t originalGcc[sizeof gccRegs/4],originalPins[sizeof pins/4];
    memcpy(originalGcc,gccRegs,sizeof gccRegs);memcpy(originalPins,pins,sizeof pins);
    run(TClock,WPower,true);
    assert(!memcmp(originalGcc,gccRegs,sizeof gccRegs) && !memcmp(originalPins,pins,sizeof pins));
    const auto &b=latest.board;
    assert(b.db==DbParsed && b.found==1023 && b.valid && b.hwGated==2);
    assert(b.touchBlock==(NoVote|BranchOff|PinMux|LinesLow) && b.wifiBlock==(NoVote|BranchOff|DomainOff|ResetOrEnable));
    assert(!opens[2] && !opens[3] && !opens[4] && opens[5]==1 && !prepares);
    boardSetup();
    pins[80*0x400]=pins[94*0x400]=0x200;
    pins[80*0x400+1]=2; // latch high, input low
    pins[94*0x400+1]=1; // latch low, input high
    run(TClock,WPower);
    assert(b.gpioKnown==0x48 && b.gpioLatch==8 && (b.levels&0x48)==0x40);
    assert((latest.late.pins&9)==1 && !prepares);
    boardSetup();pins[80*0x400]=0x204;pins[94*0x400]=0;
    run(TClock,WPower);assert(!b.gpioKnown && !b.gpioLatch);
    boardSetup();pins[80*0x400]=0x200;pins[95*0x400]=0xffffffffu;
    run(TClock,WPower);assert(!b.valid && !b.gpioKnown && !b.gpioLatch);
    // Conservative maxima for a read-only report, including a 32-bit PCI ID.
    auto saved=latest;
    latest.mode=Observe;latest.t=7;latest.w=9;latest.tOff=31;latest.wOff=63;latest.gdsc=3;
    latest.pins=31;latest.irq=3;latest.protocol=255;latest.pcie=0xffffffffu;latest.link=65535;
    latest.reason=255;latest.btSample=1;latest.btClockOff=1;latest.btMux=65535;
    latest.gateStage=3;latest.early=latest.late={31,63,255,31,63,3,31,1};
    latest.board={DbParsed,1023,1,511,511,3,511,511,72,72};
    char sample[256];
    unsigned length=x710_io_report(sample,sizeof sample);
    assert(length && length==strlen(sample) && length<sizeof sample && strstr(sample," board2 "));
    assert(!x710_io_report(sample,length) && x710_io_report(sample,length+1)==length);
    printf("PASS maximum-width observer report %u/256 bytes before NUL\n",length);
    latest=saved;
    boardSetup();failAt=0x81c60000;run(TClock,WPower);assert(b.db==DbMap && b.wifiBlock==Unknown);
    boardSetup();noMemory=true;run(TClock,WPower);assert(b.db==DbMemory);noMemory=false;
    boardSetup();commandDb[1]=0;run(TClock,WPower);assert(b.db==DbInvalid && !b.found);
    boardSetup();commandDb[46]=commandDb[40];run(TClock,WPower);assert(b.db==DbAlias && !b.found);
    boardSetup();commandDb[36+6*5]=0;run(TClock,WPower);assert(b.db==DbParsed && (b.wifiBlock&MissingRail));
    boardSetup();pins[95*0x400]=0xffffffffu;run(TClock,WPower);assert(!b.valid && b.touchBlock==Unknown);
    boardSetup();pins[45*0x400]=512;run(TClock,WPower);assert(b.touchBlock&LineDriven);
    boardSetup();buildTag="X710M165";run(TClock,WPower);assert(!opens[5] && !b.db);
    for(unsigned wrong:{2u,3u}) {
        boardSetup();xi=wrong;x710_io_start();assert(!started && !prepares);
    }
    boardSetup();buildTag="X710M166X";x710_io_start();assert(!started);
    puts("PASS STM ownership/rollback model, read-only QCA6490 resource inventory and invalid inputs");
}

struct MockSink {
    unsigned down=0,up=0,shortcuts=0;
    bool point(Finger p,bool press) {
        assert(p.x<=2559 && p.y<=1599);
        uint8_t report[6]={};
        x710input::pointer(report,p,press);
        assert(report[0]==1 && report[1]==unsigned(press));
        if(press)++down;else ++up;
        return true;
    }
    bool accessibility(){++shortcuts;return true;}
};
static unsigned opened,closed,hidReports;
static bool forceNoHid,forceNoVote;
extern "C" bool sm8550_gcc_update32(volatile uint32_t *v,uint32_t clear,uint32_t set) {
    assert(v==gccRegs+0x52008/4 && ((clear==qupVotes && !set) || (set==qupVotes && !clear)));
    if(forceNoVote)return false;
    *v=(*v&~clear)|set;
    gccRegs[0x184e4/4]=set?0:offBit;
    return true;
}
extern "C" void *x710_pointer_open(void **keys,bool *driver){
    *driver=true;
    if(forceNoHid)return nullptr;
    opened+=2;*keys=&hidReports;return &opened;
}
static unsigned buttonDowns,buttonUps,lastPointerX,lastPointerY;
static bool buttonHeld;
extern "C" bool x710_pointer_emit(void *c,const uint8_t *b,unsigned n) {
    if(n==6) {
        if(!buttonHeld && b[1])++buttonDowns;
        if(buttonHeld && !b[1])++buttonUps;
        buttonHeld=b[1]!=0;
        lastPointerX=b[2]+256*b[3];lastPointerY=b[4]+256*b[5];
    }
    assert((c==&opened && n==6 && b[0]==1) || (c==&hidReports && n==9 && b[0]==2));
    if(n==9)assert(!memcmp(b,x710input::panelOn,n) || !memcmp(b,x710input::panelOff,n));
    if(n==6 && !b[1]) {
        uint8_t center[6];x710input::pointer(center,Finger{1280,800,false},false);
        if(!memcmp(center,b,sizeof center))++centerReports;
    }
    ++hidReports;return true;
}
extern "C" void x710_pointer_close(void *c){assert(c==&opened || c==&hidReports);++closed;}
static void trialSetup() {
    boardSetup();powerSetup(false);buildTag="X710M1616";xi=5;ti=0;
    trial::wirePath=trial::wireError=trial::hidFlags=trial::busyMask=trial::cleanupError=0;
    opened=closed=hidReports=setupCount=failSetup=centerReports=0;
    periodicC2=false;trial::touchFlags=0;trial::directReady=0;
    buttonDowns=buttonUps=lastPointerX=lastPointerY=0;buttonHeld=false;
    se[GENI_M_IRQ_EN/4]=se[GENI_SE_IRQ_EN/4]=0;
    pins[44*0x400+1]=pins[45*0x400+1]=1;
    gccRegs[0x52008/4]=0x81;
    forceNoHid=forceNoVote=false;
}
static void trialRun(trial::Stage expected,bool restore=true) {
    uint32_t copy[sizeof se/4];memcpy(copy,se,sizeof se);
    unsigned c=gccRegs[0x52008/4],a=pins[44*0x400],b=pins[45*0x400];
    x710_io_start();x710_io_start();
    assert(threadCount==1 && !maps && opened==closed && trial::state==unsigned(expected));
    char text[256];assert(x710_io_report(text,sizeof text) && !strncmp(text,"[x710 input2] ",14));
    if(restore) {
        assert(gccRegs[0x52008/4]==c && pins[44*0x400]==a && pins[45*0x400]==b);
        for(auto reg:trial::savedRegs)assert(copy[reg/4]==se[reg/4]);
    }
}
// Simulated pull-ups and a slave at address 0x49. Track individual
// clock edges, ACK ownership, repeated START and final NACK + STOP.
static unsigned scenario=0;
static unsigned injected=0,clears=0,emptyReads=0,staleReads=0,stretchSamples=0;
struct Slave {
    bool low[2]={},slaveLow=false,rx=false,nack=false,conflict=false;
    unsigned starts=0,stops=0,rises=0,bit=0,byte=0,n=0,reads=0,stretch=0;
    unsigned ownsCalls=0,loseAt=0,lateAt=0,lastNack=0;
    uint8_t sent[192]={};
    bool touchMode=false;
    uint8_t nextByte() const {
        if(!touchMode || reads<10)return response[reads%5];
        if(staleReads)return staleReads%16==0?0x40:0;
        if(emptyReads)return scenario==10 && emptyReads==9?1:0;
        unsigned row=(reads-10)/16+1,j=(reads-10)%16;
        if(scenario==16 && row==2 && j==2)return 1;
        if(scenario==17) {
            // A normal first tap, delivered in a single 32-byte batch.
            if(row==1)return j==0?0x40:j==1?50:j==2?40:j==7?1:0;
            if(row==2)return j==0?0xc0:0;
            return !j?0x40:j==7?32:0;
        }
        if(scenario==15) {
            // Two long continuations during the first and second corner holds.
            // Populate the full batches with down-state coordinate updates.
            if(row>=2 && row<=15) {
                const uint8_t move[]={0x80,0,159,15};
                return j<4?move[j]:j==7?uint8_t(15-row):0;
            }
            if(row>=25 && row<=39) {
                const uint8_t move[]={0x80,99,0,240};
                return j<4?move[j]:j==7?uint8_t(39-row):0;
            }
            if(row>39)row-=27;
            else if(row>15)row-=13;
        }
        assert(row<=26);
        if((scenario==2 || scenario==4 || (scenario==6 && !injected)) && row==2 && j==7)return 1;
        // Two 0.8 s corner holds, one drag, one tap, then malformed input
        // so the production driver exits, closes HID and releases the bus.
        if(row==1 || row==11) {
            const uint8_t a[]={0x40,0,159,15},b[]={0x40,99,0,240};
            return j<4?(row==1?a[j]:b[j]):0;
        }
        if(row==9 || row==19 || row==23 || row==25)return j?0:0xc0;
        if(row==21 || row==22 || row==24) {
            if(j==0)return row==22?0x80:0x40;
            if(j==1)return row==22?60:48;
            if(j==2)return 64;
            return 0;
        }
        if(row==26)return !j?0x40:j==7?32:0;
        return !j?0xf3:j==1?0xc2:0;
    }
    uint8_t response[5]={'S','T',0x39,0x36,3};
    bool drive(unsigned i,bool pull) {
        const bool changed=low[i]!=pull;
        low[i]=pull;
        if(!changed)return true;
        if(!i && !low[1]) {
            if(pull){++starts;bit=byte=0;rx=false;}
            else ++stops;
        }
        if(i && pull)slaveLow=false;
        if(i && !pull) {
            ++rises;
            // Deliberately pause the simulated host while reading event data.
            if(touchMode && rx && !emptyReads && bit==3 && !staleReads) {
                const unsigned at=scenario==8?10+22*16+1:(scenario==2 || scenario==6)?43u:27u;
                if(reads==at && (!injected || scenario==7)) {
                    if(scenario==1 || scenario==2){++injected;clockTicks+=22000;}
                    if((scenario>=5 && scenario<=8) || scenario==10 || scenario==11){++injected;clockTicks+=72000;}
                }
            }
            if(scenario==15 && rx && !bit && n>=3 && sent[n-2]==0x61)
                clockTicks+=reads<10+15*16?595u:447u;
            if(rises==lateAt)clockTicks+=1000000;
            if(bit<8) {
                if(rx)slaveLow=!(nextByte()&(128u>>bit));
                else byte=byte*2+!low[0];
                if(conflict && rises==1)slaveLow=true;
                ++bit;
            } else {
                if(rx) {
                    if(staleReads)--staleReads;
                    else if(emptyReads)--emptyReads;
                    else ++reads;
                    if(!low[0]){lastNack=reads;rx=false;}
                } else {
                    assert(n<sizeof sent);
                    sent[n++]=uint8_t(byte);
                    if(touchMode && byte==0x62 && reads>10) {
                        ++clears;
                        // Model losing partial FIFO data on clear, a stale
                        // packet already in flight and then a quiet interval.
                        reads=scenario==8?10+23*16:10;
                        staleReads=scenario==11?16*30:16;emptyReads=16;
                    }
                    slaveLow=!nack;
                    if(byte==0x93 && !nack)rx=true;
                }
                bit=byte=0;
            }
        }
        return true;
    }
    int level(unsigned i) {
        if(touchMode && i && !low[i] && scenario==9 && rx && reads==27 && bit==4 && stretchSamples<350) {
            ++stretchSamples;return 0;
        }
        if(touchMode && i && !low[i] && (scenario==3 || scenario==4) && rx &&
           reads==(scenario==3?27u:43u) && bit==4)return 0;
        if(i && !low[i] && rises==1 && stretch){--stretch;return 0;}
        return !low[i] && (i || !slaveLow);
    }
    bool release(){low[0]=low[1]=false;return true;}
};
// Feed the real GPIO worker with a simulated 0x49 slave by observing OE
// transitions during IODelay. Inject failures only in the test environment.
struct LinkModel {
    Slave s;
    unsigned slot=0,failures=0,settles=0,backoffs=0;
    bool busyAfterNack=false,stopLow=false,corruptSecond=false,unstableAck=false;
};
static LinkModel linkModel;
static void modelDelay() {
    auto &m=linkModel;auto &s=m.s;
    if(m.corruptSecond && s.stops==1)s.response[4]=4;
    s.nack=m.slot && s.n+1<=m.slot*m.failures && (s.n+1)%m.slot==0;
    for(unsigned i=0;i<2;++i) {
        auto p=pins+(44+i)*0x400;
        assert(!(p[1]&2u));
        if((p[0]&trial::TouchPads::oe))assert(m.settles==1);
        s.drive(i,(p[0]&trial::TouchPads::oe)!=0);
    }
    for(unsigned i=0;i<2;++i)pins[(44+i)*0x400+1]=s.level(i);
    if(m.unstableAck && m.backoffs==2 && s.n==3 && !s.low[1])pins[44*0x400+1]=0;
    if(m.stopLow && s.stops)pins[44*0x400+1]=0;
}
static void modelWait(unsigned ms) {
    if(ms!=35 && ms!=10 && ms!=400)return;
    for(unsigned i=0;i<2;++i)assert(pins[(44+i)*0x400]==((1u<<13)|3u));
    auto &m=linkModel;
    if(ms==35){++m.settles;assert(!m.s.starts);}
    if(ms==10 || ms==400) {
        assert(ms==(m.backoffs?400u:10u));
        ++m.backoffs;assert(m.s.stops && !m.s.low[0] && !m.s.low[1]);
        if(m.busyAfterNack)se[GENI_M_IRQ_STATUS/4]=1;
    }
}
static void touchWait(unsigned ms) {
    if(ms==35)modelWait(ms);
}
static void reproduceTimeout() {
    for(scenario=1;scenario<=11;++scenario) {
        injected=clears=emptyReads=staleReads=stretchSamples=0;
        buttonDowns=buttonUps=0;buttonHeld=false;
        trialSetup();powerSetup(true);xi=5;se[GENI_IF_DISABLE/4]=1;pins[25*0x400+1]=1;
        linkModel={};linkModel.s.touchMode=true;
        padStep=modelDelay;padWait=touchWait;
        const bool blocked=scenario==3 || scenario==4 || scenario==7;
        trialRun(blocked?trial::WireReadFailure:trial::BadFrame);
        padStep=nullptr;padWait=nullptr;
        auto &s=linkModel.s;
        assert(trial::rounds==0x700 && !trial::cleanupError && opened==closed);
        char sample[256]={};
        assert(x710_io_report(sample,sizeof sample));
        if(scenario==10 || scenario==11) {
            assert(trial::touchFlags==3 && trial::hidFlags==15 && hidReports==1);
            assert(clears==1 && injected==1 && !trial::wireError);
            assert(scenario==10?!emptyReads:staleReads>0);
        } else if(blocked) {
            assert(trial::touchFlags==3 && trial::hidFlags==15 && hidReports==(scenario==7?3u:1u));
            assert(trial::wireError==trial::WireTimeout && strstr(sample," touch=03 direct=2 evt="));
            assert(clears==(scenario==7?2u:0u));
            if(scenario==7)assert(injected==3);
        } else {
            assert(trial::touchFlags==0x73 && trial::hidFlags==15 && !centerReports);
            assert(!trial::wireError && strstr(sample," touch=73 direct=2") && !s.low[0] && !s.low[1]);
            if(scenario==5 || scenario==6 || scenario==8) {
                assert(injected==1 && clears==1 && strstr(sample," evt="));
            } else {
                assert(!clears && !trial::eventFault && !strstr(sample," evt="));
                if(scenario==9)assert(stretchSamples==350);
                else assert(injected==1);
            }
        }
        assert(!buttonHeld && buttonDowns==buttonUps && buttonUps==((blocked || scenario>=10)?0u:4u));
        if(trial::eventFault) {
            const auto ev=trial::eventFault;
            assert((ev>>56)==((scenario==4 || scenario==6)?0x61u:0x60u));
            assert(((ev>>48)&15)==((scenario==3 || scenario==4)?1u:2u));
            assert(((ev>>28)&15)==clears);
            assert(((ev>>16)&4095)==16 && (ev&65535)==1);
        }
        for(unsigned i=16;i+1<s.n;) {
            assert(s.sent[i]==0x92);
            if(s.sent[i+1]==0x62) {
                assert(i+3<s.n && s.sent[i+2]==0x92 && s.sent[i+3]==0x60);
                i+=2;
            } else {
                assert((s.sent[i+1]==0x60 || s.sent[i+1]==0x61) && s.sent[i+2]==0x93);
                i+=3;
            }
        }
        printf("PASS fault simulation %u, injected %u, clears %u, touch %02x, HID %u\n",
                scenario,injected,clears,trial::touchFlags,hidReports);
    }
    injected=clears=emptyReads=staleReads=stretchSamples=0;
    scenario=0;
}
static void testLongGestures() {
#ifndef CHECK_BASELINE
    scenario=15;
    buttonDowns=buttonUps=0;buttonHeld=false;
    trialSetup();powerSetup(true);xi=5;se[GENI_IF_DISABLE/4]=1;pins[25*0x400+1]=1;
    linkModel={};linkModel.s.touchMode=true;
    padStep=modelDelay;padWait=touchWait;
    // Same terminating malformed sentinel as gpioInputTest().
    trialRun(trial::BadFrame);
    padStep=nullptr;padWait=nullptr;
    auto &s=linkModel.s;
    unsigned continuations=0;
    for(unsigned j=16;j<s.n;j+=3)if(s.sent[j+1]==0x61)++continuations;
    assert(continuations==2 && !clears && s.stops==33 && s.reads==858);
    assert(trial::touchFlags==0x73 && trial::hidFlags==15 && !centerReports);
    assert(!trial::eventFault && !trial::wireError && !trial::cleanupError && opened==closed);
    assert(!buttonHeld && buttonDowns==4 && buttonUps==4);
    scenario=0;
    puts("PASS cold GPIO, 208/224-byte motion batches, two holds, hover, drag, tap, paired releases, no FIFO clear");
    scenario=16;
    buttonDowns=buttonUps=0;buttonHeld=false;
    trialSetup();powerSetup(true);xi=5;se[GENI_IF_DISABLE/4]=1;pins[25*0x400+1]=1;
    linkModel={};linkModel.s.touchMode=true;
    padStep=modelDelay;padWait=touchWait;
    trialRun(trial::BadFrame);
    padStep=nullptr;padWait=nullptr;
    assert(buttonDowns==3 && buttonUps==3 && !buttonHeld && trial::directReady);
    char rec[256]={};
    assert(x710_io_report(rec,sizeof rec) && strstr(rec," direct=2") && !strstr(rec," cal="));
    trial::eventFault=0x6122807b20e000dfull;
    assert(x710_io_report(rec,sizeof rec) && strstr(rec," direct=2 evt=6122807b.20e000df"));
    assert(!x710_io_report(rec,strlen(rec)));
    puts("PASS GPIO unexpected C2 cancels contact, direct mode retained, no stray click");
    scenario=17;
    trialSetup();powerSetup(true);xi=5;se[GENI_IF_DISABLE/4]=1;pins[25*0x400+1]=0;
    linkModel={};linkModel.s.touchMode=true;
    padStep=modelDelay;padWait=touchWait;
    trialRun(trial::BadFrame);
    padStep=nullptr;padWait=nullptr;
    assert(!centerReports && hidReports==3 && buttonDowns==1 && buttonUps==1 && !buttonHeld);
    assert(lastPointerX==x710io::normal(640,2559) && lastPointerY==x710io::normal(799,1599));
    assert(trial::touchFlags==0x33 && trial::directReady && !trial::eventFault && !trial::cleanupError);
    puts("PASS direct first tap without corners, same FIFO, mapped hover/press/release, no artificial center report");
    scenario=0;
#endif
}
static void gpioInputTest() {
    trialSetup();powerSetup(true);xi=5;se[GENI_IF_DISABLE/4]=1;pins[25*0x400+1]=1;
    linkModel={};linkModel.s.touchMode=true;
    padStep=modelDelay;padWait=touchWait;
    trialRun(trial::BadFrame);
    padStep=nullptr;padWait=nullptr;
    auto &s=linkModel.s;
    const uint8_t setup[]={0x92,0x22,0x93,0x92,0x22,0x93,
                           0x92,0x30,0x61,0,0x92,0x62,0x92,0xa0,0,1};
    assert(!memcmp(s.sent,setup,sizeof setup) && s.n==sizeof setup+26*3);
    for(unsigned j=sizeof setup;j<s.n;j+=3)
        assert(s.sent[j]==0x92 && s.sent[j+1]==0x60 && s.sent[j+2]==0x93);
    assert(s.stops==31 && s.reads==426 && !s.low[0] && !s.low[1]);
    assert(sent==2 && (trial::initReport&65535)==0x300 && trial::rounds==0x700);
    assert(trial::touchFlags==0x73 && trial::hidFlags==15 && !centerReports);
    assert(!trial::cleanupError && !trial::wireError && opened==closed);
    char sample[256];
    assert(x710_io_report(sample,sizeof sample) && strstr(sample," touch=73 direct=2"));
    puts("PASS GPIO cold boot, 2 IDs, 3 exact scan writes, 26 FIFO events, C2 holds, pointer hover, tap, drag and release");
}
static void supplyTests() {
    using namespace trial::supply;
    auto start=[](){trialSetup();xi=6;powerSetup(true);};
    auto reject=[](Reason why,unsigned mask=0) {
        trialRun(trial::RailInactive);
        assert(!shared && !prepares && !reads && !trial::rounds && !trial::wirePath && !opened);
        assert((trial::initReport&65535)==(unsigned(why)|(mask<<8)));
    };
    start();trialRun(trial::Identified);
    assert(sent==2 && !shared && !rsc[tcs+8] && !rsc[tcs+9] && !rsc[tcs+11]);
    assert(!rsc[0xd00/4] && (trial::initReport&65535)==0x300 && clockTicks-lastSent>=40000);
    char text[256];assert(x710_io_report(text,sizeof text) && strstr(text," mid=80830708.00030c80"));
    assert(strstr(text,"pwr=00030708.00030c80/80830708.80830ce4 tries=000"));
    start();rails[0]=0x80830708;trialRun(trial::Identified);assert(sent==1 && (trial::initReport&65535)==0x200);
    for(unsigned mv:{3296,3300,3304}) {
        trialSetup();xi=6;rails[1]=0x80830000+mv;trialRun(trial::Identified);
        assert(!sent && !trial::initReport);
    }
    start();xi=5;sim=Overflow;trialRun(trial::BadFrame);
    assert(sent==2 && setupCount==3 && trial::touchFlags==1 && !hidReports);
    start();xi=5;dropReady=true;reject(IoVerify,1);assert(!setupCount && !trial::touchFlags);
    start();failAt=0xc400000;reject(InitialRead);
    start();failAt=0x17a20000;reject(Mapping);
    start();commandDb[35]=1;reject(Database);
    start();commandDb[40]=0x50000;reject(Database);
    start();commandDb[46]=commandDb[40];reject(Database);
    start();commandDb[46]=0x40104;reject(Database);
    start();commandDb[2]=5;reject(Database);
    start();denyLock=true;reject(NoOwner);
    start();rsc[0]=0x40000;reject(Layout);
    start();rsc[3]=~0u;reject(Layout);
    start();rsc[tcs+11]=1;reject(NotIdle);
    start();rsc[tcs+8]=1;reject(NotIdle);
    start();rsc[tcs+9]=1u<<16;reject(NotIdle);
    start();rsc[tcs+10]=0;reject(NotIdle);
    start();rsc[0xd00/4+11]=1;reject(OtherActive);
    start();rsc[0xd00/4]=4;reject(IrqConflict);
    start();rsc[0xd00/4+1]=4;reject(IrqConflict);
    start();rsc[tcs+16]=~0u;reject(InvalidRead);
    start();dropComplete=true;reject(Completion);assert(!sent && rsc[tcs+11]==7);
    start();stale=true;for(unsigned j=0;j<3;++j)rsc[tcs+16+j*6]=0x10100;
    reject(Completion);assert(!sent && rsc[tcs+9]==0x1010000);
    start();dropReady=true;reject(IoVerify,1);assert(sent==1);
    start();failAnalog=true;reject(AnalogVerify,3);assert(sent==2);
    start();slowRail=true;reject(Changed,1);assert(sent==1);
    start();rails[1]=0x80830ce4;reject(UnexpectedState);
    for(unsigned x:{0x00030707u,0x80030708u,0x00830708u,0x01030708u,0x80830709u}) {
        start();rails[0]=x;reject(UnexpectedState);assert(!sent);
    }
    puts("PASS SM-X710 active-only L12B then L14B, HPM before enable, inherited rails, slot ownership, stale/timeout and no I2C without two stable rails");
}
static void linkTests() {
    using namespace trial;
    auto runLink=[](LinkModel value,Stage expected,unsigned retries,unsigned delays,unsigned mode=6u) {
        trialSetup();xi=mode;se[GENI_IF_DISABLE/4]=1;
        linkModel=value;padStep=modelDelay;padWait=modelWait;
        trialRun(expected);
        padStep=nullptr;padWait=nullptr;
        const auto &m=linkModel;
        assert(!prepares && !reads && !opened && !hidReports && !hidFlags && !cleanupError);
        assert(wirePath==2 && idRetries==retries && m.backoffs==delays && m.settles==1);
        assert(clockTicks<570000 && !pins[44*0x400] && !pins[45*0x400]);
        char line[256],small[256];
        assert(x710_io_report(line,sizeof line));
        assert(!x710_io_report(small,strlen(line)) && x710_io_report(small,strlen(line)+1)==strlen(line));
        assert(!strcmp(small,line));
        assert(strstr(line," pwr=80830708.80830ce4/80830708.80830ce4 tries="));
        if(expected==trial::Identified || (expected==WireIdFailure && wireError==WireNack)) {
            unsigned history=0;
            for(unsigned i=0;i<=retries;++i)
                history|=(i<m.failures?m.slot:7u)<<((2-i)*4);
            assert(history==trial::rounds);
        }
        if(retries)assert(strstr(line,retries==1?" retries=1":" retries=2"));
        else assert(!strstr(line," retries="));
        if(expected==WireIdFailure && wireError==WireNack && mode==6) {
            char tail[64];
            snprintf(tail,sizeof tail," idtry=%u nack=%u retries=2",(m.slot-1)/3+1,(m.slot-1)%3+1);
            assert(strstr(line,tail));
        } else assert(!strstr(line," idtry="));
    };
    LinkModel a={};
    runLink(a,trial::Identified,0,0);
    assert(linkModel.s.reads==10 && linkModel.s.n==6);
    for(unsigned slot=1;slot<=6;++slot)for(unsigned count=1;count<=3;++count) {
        LinkModel v={};v.slot=slot;v.failures=count;
        runLink(v,count==3?WireIdFailure:trial::Identified,count==3?2:count,count==3?2:count);
        auto &s=linkModel.s;
        assert(s.n==count*slot+(count<3?6:0) && s.reads==(slot>3?5*count:0)+(count<3?10:0));
        assert(!s.low[0] && !s.low[1] && s.stops==count*(slot>3?2:1)+(count<3?2:0));
        assert(wireError==(count<3?WireOk:WireNack));
        const unsigned expected[]={0x92,0x22,0x93};
        for(unsigned j=0;j<s.n;++j)assert(s.sent[j]==expected[(j<slot*count?j%slot:j-slot*count)%3]);
    }
    a.corruptSecond=true;runLink(a,WireWrongChip,0,0);
    a={};a.slot=1;a.failures=3;runLink(a,WireIdFailure,2,2,5);
    a.unstableAck=true;runLink(a,WireIdFailure,2,2);assert(wireError==WireConflict && rounds==0x119);
    a.unstableAck=false;
    a.busyAfterNack=true;runLink(a,WireLostOwner,0,1);assert(linkModel.s.n==1 && busyMask==8);
    a.busyAfterNack=false;a.stopLow=true;runLink(a,WireIdFailure,0,0);assert(wireError==WireIdle);
    a.stopLow=false;a.s.conflict=true;runLink(a,WireIdFailure,0,0);assert(wireError==WireConflict);
    a.s.conflict=false;a.s.stretch=305;runLink(a,WireIdFailure,0,0);assert(wireError==WireTimeout);
    TouchWire<Slave> w;w.check=[](void *){return true;};
    w.pins.nack=true;w.pins.lateAt=9;uint8_t out[5]={};
    assert(!w.transfer(0x22,out,5) && w.fault==WireTimeout && !w.nackStopped);
    puts("PASS GPIO board bias, settle, bounded NACK at all 6 stages, fresh double match, no retry on conflict, timeout, ID mismatch, failed STOP or lost owner");
}

static unsigned lineCase,idleChecks;
static void lateWait(unsigned ms) {
    modelWait(ms);
    if(ms==35) {
        if(lineCase==1)pins[44*0x400+1]=1;
        if(lineCase==2)pins[45*0x400+1]=0;
        if(lineCase==3)pins[44*0x400+1]=~0u;
    }
    if(ms==10 && lineCase==4)pins[44*0x400+1]=0;
}
static void lateDelay() {
    modelDelay();
    if(!linkModel.settles && lineCase==1 && (pins[44*0x400]&3u)==3)pins[44*0x400+1]=0;
    if(!linkModel.settles && lineCase==5 && (pins[45*0x400]&3u)==3)pins[45*0x400+1]=~0u;
    if(linkModel.settles && lineCase==6 && ++idleChecks==2)pins[44*0x400+1]=0;
    if(linkModel.settles && lineCase==7 && ++idleChecks==5)pins[45*0x400+1]=0;
}
static void sampleTests() {
    using namespace trial;
    assert(TouchPads::input(0)==0x2003 && TouchPads::nativeInput(0)==0x2000);
    const Stage result[]={trial::Identified,trial::Identified,WireLinesLow,WireLostOwner,WireLinesLow,
                          WireLinesLow,WireLinesLow,WireIdFailure};
    const char *expected[]={"aaaa check=0 fail=0","a9aa check=0 fail=0","aa66 check=2 fail=6","aabb check=4 fail=b",
                            "aaa9 check=3 fail=9","ae00 check=1 fail=e","aaaa check=2 fail=9","aaaa check=5 fail=6"};
    for(lineCase=0;lineCase<8;++lineCase) {
        trialSetup();xi=6;se[GENI_IF_DISABLE/4]=1;
        linkModel={};idleChecks=0;padStep=lateDelay;padWait=lateWait;
        if(lineCase==4){linkModel.slot=1;linkModel.failures=1;}
        const bool blocked=lineCase==3 || lineCase==5;
        trialRun(result[lineCase],!blocked);
        padStep=nullptr;padWait=nullptr;
        char text[256];assert(x710_io_report(text,sizeof text));
        assert(strstr(text,expected[lineCase]));
        assert(linkModel.s.n==(lineCase<2?6u:lineCase==4?1u:0u));
        assert(!hidFlags && !opened && !reads && !prepares);
        assert(cleanupError==unsigned(blocked));
        assert(!(pins[44*0x400]&0x200u) && !(pins[45*0x400]&0x200u));
        assert(linkModel.settles==(lineCase==5?0u:1u));
    }
    puts("PASS GPIO pull distinct from native QUP, passive low recovery, per-line samples, stuck SCL, invalid reads, retry guard");
}


// Synthetic timings derived from two snapshots, without capturing any event payload.
struct PacedSlave: Slave {
    unsigned period=0,pauseAt=0,pauseUs=0,lateAck=0;
    bool drive(unsigned i,bool pull) {
        if(i && !pull && low[1] && rx && !bit) {
            const unsigned goal=period*(reads+1);
            if(clockTicks<goal)clockTicks=goal;
            if(pauseAt==reads+1)clockTicks+=pauseUs;
        }
        if(i && !pull && low[1] && rx && bit==8 && lateAck==reads+1)clockTicks+=55000;
        return Slave::drive(i,pull);
    }
};
static void progressTests() {
    using namespace trial;
    const unsigned traces[][3]={{208,169,118},{224,223,123}};
    for(auto &q:traces) {
        TouchWire<PacedSlave> bus;
        auto &s=bus.pins;
        bus.owner=&s;bus.check=[](void *){return true;};
        uint8_t buf[496]={};
        clockTicks=0;
        s.period=(q[2]*1000u+q[1])/(q[1]+1);
        const bool done=bus.transfer(0x61,buf,q[0]);
#ifdef CHECK_BASELINE
        assert(!done && bus.fault==WireTimeout && bus.firstDelay==decltype(bus)::ByteDeadline);
        assert(bus.completedBytes==q[1] && clockTicks/1000==q[2]);
#else
        assert(done && bus.fault==WireOk && bus.completedBytes==q[0]);
        assert(clockTicks/1000>=q[2]);
        for(unsigned i=0;i<q[0];++i)assert(buf[i]==s.response[i%5]);
#endif
        assert(bus.stoppedOk && s.stops==1 && !s.low[0] && !s.low[1]);
        printf("PASS synthetic 0x61 bytes %u/%u, %u ms, STOP confirmed\n",bus.completedBytes,q[0],clockTicks/1000);
    }
    for(unsigned rot:{1u,2u}) {
        using namespace x710input;
        Surface t={};MockSink o;
        const Finger a={0,2559,true},b={1599,0,true};
        const Finger first=rot==1?a:b,second=rot==1?b:a;
        assert(t.event(o,0,1,first,1000) && t.event(o,0,3,first,2000));
        assert(t.event(o,0,1,second,2700));
        uint8_t tail[48]={0xc0};
        tail[7]=2;tail[16]=0x40;tail[17]=50;tail[18]=80;tail[23]=1;tail[32]=0xc0;
        assert(t.batch(o,tail,48,3800) && t.rotation==rot && !t.count && !t.down);
#ifdef CHECK_BASELINE
        assert(o.down==1 && o.up==2);
#else
        assert(!o.down && !o.up && !o.shortcuts);
        uint8_t move[16]={0x80,50,80};
        assert(t.batch(o,move,16,3900) && t.batch(o,tail+32,16,3950));
        assert(!o.down && !o.up && !o.shortcuts);
        assert(t.batch(o,tail+16,32,4100) && o.down==1 && o.up==2 && !t.down);
#endif
    }
#ifdef CHECK_BASELINE
    puts("PASS reproduced unintended tap following calibration in same batch in both orientations");
#else
    puts("PASS same batch after calibration suppressed in both orientations, new tap works");
    for(unsigned size=16;size<=496;size+=16) {
        TouchWire<PacedSlave> bus;
        auto &s=bus.pins;
        bus.owner=&s;bus.check=[](void *){return true;};
        uint8_t buf[496]={};
        clockTicks=0;s.period=850;
        assert(bus.transfer(0x61,buf,size) && bus.completedBytes==size && bus.stoppedOk);
        assert(clockTicks/1000<48+size);
        s={};clockTicks=0;s.period=600;s.pauseAt=size/2;s.pauseUs=55000;
        assert(!bus.transfer(0x61,buf,size) && bus.fault==WireTimeout && bus.completedBytes==size/2-1);
        assert(bus.stoppedOk && s.stops==1 && s.lastNack==size/2);
        s={};clockTicks=0;s.period=5000;
        assert(!bus.transfer(0x61,buf,size) && bus.fault==WireTimeout && bus.stoppedOk);
        assert(bus.completedBytes<size && clockTicks/1000>=48+size && clockTicks/1000<=48+size+5);
        for(unsigned late: {size/2,size}) {
            s={};clockTicks=0;s.period=600;s.lateAck=late;
            assert(!bus.transfer(0x61,buf,size) && bus.fault==WireTimeout && bus.stoppedOk);
            assert(bus.firstDelay==(late<size?decltype(bus)::ByteDeadline:decltype(bus)::EndDeadline));
            assert(bus.completedBytes==late && s.stops==1 && s.lastNack==(late<size?late+1:late));
        }
    }
    puts("PASS all 31 continuation lengths, stalled byte, late ACK and final NACK, global bound, STOP and no partial success");
    using namespace x710input;
    for(unsigned rot: {0u,1u})for(unsigned held: {680u,750u}) {
        Surface t={};t.rotation=rot;MockSink o;
        Finger p=rot?Finger{5,5,true}:Finger{5,2555,true};
        assert(t.event(o,0,1,p,1000));
        uint8_t release[16]={0xc0};
        assert(t.batch(o,release,16,1000+held+160,1000+held));
        assert(!o.down && !o.up && o.shortcuts==unsigned(rot && held>=700));
        assert(t.pending==unsigned(!rot && held>=700));
    }
    puts("PASS long release transfer cannot trigger false calibration or accessibility shortcut");
#endif
}

static void wireTests() {
    progressTests();
    using namespace trial;
    TouchWire<Slave> x;
    Slave &s=x.pins;
    x.owner=&s;
    x.check=[](void *p){auto &a=*static_cast<Slave *>(p);return ++a.ownsCalls!=a.loseAt;};
    uint8_t buf[496]={};
    for(unsigned size:{5u,16u,496u}) {
        s={};s.stretch=4;
        const unsigned cmd=size==5?0x22:(size==16?0x60:0x61);
        assert(x.transfer(cmd,buf,size) && x.fault==WireOk);
        assert(s.starts==2 && s.stops==1 && s.sent[0]==0x92 && s.sent[1]==cmd && s.sent[2]==0x93);
        assert(s.n==3 && s.reads==size && s.lastNack==size && !s.low[0] && !s.low[1]);
        for(unsigned i=0;i<size;++i)assert(buf[i]==s.response[i%5]);
    }
    s={};assert(x.transfer(0x30,nullptr,0));
    assert(s.starts==1 && s.stops==1 && s.n==4 && s.sent[0]==0x92 && s.sent[1]==0x30 && s.sent[2]==0x61 && s.sent[3]==0);
    s={};assert(x.transfer(0x62,nullptr,0));
    assert(s.starts==1 && s.stops==1 && s.n==2 && s.sent[0]==0x92 && s.sent[1]==0x62);
    s={};assert(!x.transfer(0xfa,nullptr,0) && !x.transfer(0x30,buf,3) && !x.transfer(0x62,nullptr,1) && !s.n);
    s={};assert(x.transfer(0xa0,nullptr,0));
    assert(s.starts==1 && s.stops==1 && s.n==4 && s.sent[0]==0x92 && s.sent[1]==0xa0 && !s.sent[2] && s.sent[3]==1);
    s={};assert(!x.transfer(0x61,buf,512) && !x.transfer(0x22,buf,16) && !x.transfer(0x55,nullptr,0) && !s.rises);
    s={};s.nack=true;assert(!x.transfer(0x22,buf,5) && x.fault==WireNack && s.stops==1);
    s={};s.conflict=true;assert(!x.transfer(0x22,buf,5) && x.fault==WireConflict && !s.stops);
    s={};s.stretch=300;assert(!x.transfer(0x22,buf,5) && x.fault==WireTimeout && !s.stops);
    s={};s.loseAt=11;assert(!x.transfer(0x61,buf,496) && x.fault==WireOwner && !s.stops && !s.low[0] && !s.low[1]);
    s={};s.lateAt=42;assert(!x.transfer(0x61,buf,496) && x.fault==WireTimeout && s.stops==1 && s.lastNack==2);
    TouchPads pads;
    unsigned saved[2]={};
    pins[44*0x400]=pins[45*0x400]=0;
    pins[44*0x400+1]=pins[45*0x400+1]=0;
    assert(pads.acquire(pins,saved));
    pads.mayDrive[0]=true;
    pins[44*0x400]|=TouchPads::oe;
    assert(pads.restore() && !pins[44*0x400] && !pins[45*0x400]);
    puts("PASS open drain ID, scan, 16/496-byte reads, ACK, NACK, repeated START, stretch, arbitration, deadline and ownership loss");
}
static void calibrationTests() {
    using namespace x710input;
    Surface t={};MockSink o;
    const Finger p={5,2555,true},other={601,702,true};
    auto hold=[&](Finger x,unsigned start,unsigned duration) {
        assert(t.event(o,0,1,x,start) && t.event(o,0,3,x,start+duration));
    };
    uint8_t notice[16]={0xf3,0xc2,1};
    assert(t.batch(o,notice,16,200) && t.refusals==2);
    notice[1]=0;
    assert(t.batch(o,notice,16,300) && t.refusals==3);
    assert(t.event(o,0,1,p,400) && t.event(o,1,1,p,500) && t.refusals==7);
    assert(t.event(o,1,3,p,600) && t.event(o,0,3,p,610));
    assert(t.event(o,0,1,p,700) && t.event(o,0,2,other,800) && t.refusals==15);
    assert(t.event(o,0,3,p,900));
    hold(p,1000,400);assert(t.refusals==31);
    hold(p,2000,2500);assert(t.refusals==63);
    hold(other,5000,1000);assert(t.refusals==127);
    hold(p,7000,1000);hold(p,8500,1000);assert(t.refusals==255 && !t.rotation);
    assert(!o.down && !o.up && !o.shortcuts);
    t={};hold(p,0,1000);assert(t.tick(o,11001) && t.refusals==32);
    t={};t.rotation=1;assert(t.batch(o,notice,16,13000) && !t.refusals);
    for(unsigned n:{14u,15u})for(unsigned offset=1;offset<n;++offset) {
        uint8_t data[240]={};
        for(unsigned j=0;j<n;++j) {
            auto e=data+16*j;
            e[0]=j==0?0x40:0x80;e[1]=0;e[2]=159;e[3]=15;
            // A later ordinary coordinate may reflect additional queued events.
            e[7]=uint8_t(n-1);
            if(j==offset){e[0]=0xf3;e[1]=0xc2;e[2]=e[3]=0;e[7]=uint8_t(n-1-j);}
        }
        t={};assert(t.batch(o,data,16*n,100,5) && !t.refusals);
        assert(t.event(o,0,3,p,1150) && t.pending==1);
        data[16*offset+7]++;
        t={};assert(t.batch(o,data,16*n,100,5) && t.refusals==2 && !t.pending);
    }
    puts("PASS eight refusal flags only while calibrating, C2 in every continuation slot of 14 and 15 events");
}
static void cancellationTests() {
    using namespace x710input;
    Surface s;MockSink k;
    Finger a={0,2559,true},b={1599,0,true},c={600,700,true};
    assert(s.event(k,0,1,a,0) && s.event(k,0,3,a,900) && s.pending);
    assert(s.tick(k,11000) && !s.pending);
    assert(s.event(k,0,1,b,11500) && s.event(k,0,3,b,12400) && !s.rotation);
    s={};s.rotation=1;
    uint8_t mixed[32]={0x40};mixed[7]=1;mixed[16]=0x44;
    assert(s.batch(k,mixed,32,0) && !s.down && !k.down && s.blocked);
    assert(s.tick(k,3000) && !s.blocked);
    assert(s.event(k,0,1,c,3100) && s.event(k,1,1,c,3120) && !s.down && !k.down);
    assert(s.tick(k,6000) && s.event(k,0,1,{0,0,true},6100));
    uint8_t palm[16]={0xc0};palm[6]=64;
    assert(s.batch(k,palm,16,7100) && !k.shortcuts && !k.down);
    assert(s.event(k,0,1,c,8000) && s.tick(k,8070) && s.down);
    assert(s.batch(k,palm,16,8200) && !s.down && k.down==1 && !k.shortcuts);
    assert(s.event(k,0,1,c,8900) && s.event(k,0,2,a,8920) && s.event(k,0,3,a,8940));
    assert(!s.down && k.down==1);
    assert(s.event(k,0,1,c,9000) && s.batch(k,mixed,32,9100) && s.tick(k,9101));
    assert(!s.down && k.down==1);
    puts("PASS simultaneous fingers, non-finger release, stale calibration, pending-click cancellation and held-button cleanup");
}

static void inputTests() {
    assert(!trial::supply::ready(0,0) && !trial::supply::ready(3296,1) && !trial::supply::ready(0x80000708u,0));
    assert(!trial::supply::ready(0xffffff07u,0) && !trial::supply::ready(0x00800708u,0) && !trial::supply::ready(0x01000708u,0));
    wireTests();
    supplyTests();
    reproduceTimeout();
    testLongGestures();gpioInputTest();
    linkTests();
    sampleTests();
    calibrationTests();cancellationTests();
    using namespace x710input;
    uint8_t id[5]={'S','T',0x39,0x36,3};
    assert(signature(id));for(auto &v:id){v^=1;assert(!signature(id));v^=1;}
    for(unsigned rot:{1u,2u}) {
        Surface s;MockSink k;
        Finger a={0,2559,true},b={1599,0,true},center={800,1280,true};
        if(rot==2){Finger t=a;a=b;b=t;}
        auto hold=[&](unsigned n,Finger p,uint64_t now) {
            assert(s.event(k,n,1,p,now) && s.event(k,n,3,p,now+900));
        };
        hold(0,a,0);assert(!s.rotation);
        hold(9,b,1000);assert(s.rotation==rot && !k.down && !k.up);
        hold(0,rot==1?Finger{0,0,true}:Finger{1599,2559,true},2000);
        assert(k.shortcuts==1 && !k.down && !k.up);
        assert(s.event(k,0,1,center,3100) && s.event(k,0,2,a,3200) && s.event(k,0,3,a,3300));
        assert(k.down==2 && k.up==2 && !s.down);
        assert(s.event(k,0,1,center,4000) && s.event(k,1,1,center,4100) && !s.down);
        assert(s.event(k,0,3,center,4200) && s.event(k,1,3,center,4300));
        assert(s.event(k,0,1,center,5000) && s.tick(k,7600) && !s.down);
        uint8_t batch[32]={0x40};batch[7]=1;batch[16]=0xc0;batch[1]=54;batch[2]=70;
        unsigned before=k.down;
        assert(s.batch(k,batch,32,8100) && k.down==before+1 && !s.down);
        batch[16]=0xff;batch[7]=2;assert(!s.batch(k,batch,32,8200));
        uint8_t buf[6];pointer(buf,landscape(a,rot==1),true);
        assert(!buf[2]&&!buf[3]&&!buf[4]&&!buf[5]);
        pointer(buf,landscape(b,rot==1),false);
        assert(buf[2]==255&&buf[3]==127&&buf[4]==255&&buf[5]==127);
    }
    puts("PASS both rotations, two-corner calibration, tap, drag, release, no typing, gesture, bad batch, lost release");
    trialSetup();buildTag="X710M166";x710_io_start();assert(!started);
    trialSetup();conflict="keyboard";x710_io_start();assert(!started);
    trialSetup();ti=123;x710_io_start();assert(!started);
    trialSetup();native_legacy_transfer_calls=0;trialRun(trial::NoDisplay);
    trialSetup();commandDb[1]=0;trialRun(trial::NoBoard);
    trialSetup();forceNoVote=true;trialRun(trial::NoClock);
    trialSetup();pins[44*0x400]=512;trialRun(trial::InUse);
    trialSetup();gccRegs[0x52008/4]|=1u<<26;trialRun(trial::InUse);
    trialSetup();se[GENI_SCL_COUNTERS/4]=0;trialRun(trial::NoTiming);
    trialSetup();se[GENI_STATUS/4]=1;trialRun(trial::Busy);
    auto refused=[](uint32_t rev,uint32_t disabled,trial::Stage why,const char *expected) {
        trialSetup();se[GENI_FW_REVISION/4]=rev;se[GENI_IF_DISABLE/4]=disabled;
        uint32_t before[sizeof se/4];memcpy(before,se,sizeof se);
        trialRun(why);
        assert(!prepares && !reads && !opened && !memcmp(before,se,sizeof se));
        char text[256];assert(x710_io_report(text,sizeof text));
        assert(strstr(text,expected));
        assert(!x710_io_report(text,8));
    };
    refused(3u<<8,2,trial::InterfaceUnreadable,"[x710 input2] 25 ");
    refused(~0u,0,trial::RevisionUnreadable,"[x710 input2] 23 ");
    refused(0,1,trial::ProtocolMismatch,"proto=0 ");
    refused(1u<<8,0,trial::ProtocolMismatch,"proto=1 ");
    refused(255u<<8,0,trial::ProtocolMismatch,"proto=255 ");
    refused(3u<<8,~0u,trial::InterfaceUnreadable,"[x710 input2] 25 ");
    trialSetup();xi=4;x710_io_start();assert(!started);
    for(unsigned mode : {5u,6u}) {
        for(const char *prior : {"X710M168","X710M169","X710M1610","X710M1611","X710M1612","X710M1613","X710M1614","X710M1615","X710M161"}) {
            trialSetup();buildTag=prior;xi=mode;x710_io_start();
            assert(!started && !threadCount && !opened && !reads);
        }
    }
    trialSetup();xi=6;trialRun(trial::Identified);assert(!opened && !reads && !hidReports);
    trialSetup();se[GENI_IF_DISABLE/4]=1;se[0x640/4]=1;trialRun(trial::WireEngineBusy);
    assert(!prepares && trial::busyMask==8 && !trial::cleanupError);
    trialSetup();se[GENI_IF_DISABLE/4]=1;se[0xe40/4]=1;trialRun(trial::WireEngineBusy,false);
    assert(trial::busyMask==4 && trial::cleanupError);
    trialSetup();se[GENI_IF_DISABLE/4]=1;pins[44*0x400+2]=1;trialRun(trial::WirePinsBusy);
    trialSetup();se[GENI_IF_DISABLE/4]=1;pins[45*0x400+1]=0;trialRun(trial::WireLinesLow);
    assert(!prepares && !opened && trial::wirePath==2 && trial::wireError==trial::WireIdle);
    trialSetup();se[GENI_IF_DISABLE/4]=1;trialRun(trial::WireIdFailure);
    assert(!prepares && !opened && trial::wireError==trial::WireConflict);
    trialSetup();se[GENI_STATUS/4]=4096;trialRun(trial::Busy);
    puts("PASS ID-only, independent GENI/DMA interlocks and GPIO abort with restored pins");
    trialSetup();sim=PrepareRace;trialRun(trial::PrepareRejected);
    assert(prepares==1 && !reads && !opened);
    puts("PASS separate GENI revision, protocol, interface, FIFO and late rejection stages with no HID or transfer");
    trialSetup();pins[45*0x400+1]=0;trialRun(trial::LinesLow);assert(!prepares);
    trialSetup();sim=WrongId;trialRun(trial::WrongChip);assert(!opened && !reads);
    trialSetup();forceNoHid=true;trialRun(trial::NoHid);
    assert(!opened && reads==1 && !hidReports && trial::touchFlags==3 && setupCount==3);
    for(unsigned fail=1;fail<=3;++fail) {
        trialSetup();failSetup=fail;trialRun(trial::NoScan);
        assert(setupCount==fail && !reads && !hidReports && !trial::touchFlags);
    }
    trialSetup();sim=Overflow;trialRun(trial::BadFrame);
    trialSetup();sim=Empty;pins[25*0x400+1]=1;
    trialRun(trial::BadFrame);
    assert(!hidReports && reads==61 && clockTicks>=61000000 && clockTicks<62000000);
    assert(trial::directReady && trial::touchFlags==1);
    puts("PASS inactive IRQ: 61 safety polls over 61 seconds, zero reports, no calibration or pointer timeout");
    trialSetup();sim=Empty;pins[25*0x400+1]=0;
    trialRun(trial::BadFrame);
    assert(!hidReports && reads==61 && clockTicks>=5700000 && clockTicks<6200000);
    puts("PASS persistently low GPIO returning empty packets backs off to 100 ms");
    trial::Sink sink;bool driver=false;
    assert(sink.accessibility() && !hidReports && (trial::hidFlags&32u));
    sink.ctx=x710_pointer_open(&sink.keys,&driver);assert(sink.accessibility() && hidReports==2);
    x710_pointer_close(sink.keys);
    x710_pointer_close(sink.ctx);
    trialSetup();sim=Gesture;pins[25*0x400+1]=1;
    trialRun(trial::BadFrame);
    assert(hidReports==11 && reads==33 && opened==closed && trial::hidFlags==31);
    assert(!centerReports && buttonDowns==3 && buttonUps==3 && trial::touchFlags==0x33 && setupCount==3);
    trialSetup();sim=Gesture;pins[25*0x400+1]=1;periodicC2=true;
    trialRun(trial::BadFrame);
    assert(hidReports==11 && reads==33 && trial::touchFlags==0x33 && setupCount==3);
    char statusLine[256];
    assert(x710_io_report(statusLine,sizeof statusLine) && strstr(statusLine," touch=33 direct=2"));
    puts("PASS double ID then 30/62/A0, FIFO failure stops, C2 interleave, direct mode, press and release milestones");
    puts("PASS integration: mock GENI chip handshake, scan command, direct input, system shortcut, click, release and exit");
    puts("PASS X710M1616 gated GENI and clock owner simulation, ID refusal, inherited supply checks, HID failure and cleanup");
}

int main() {
    inputTests();
    boardTests();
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
