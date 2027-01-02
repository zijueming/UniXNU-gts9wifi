// Host harness for the extracted single-layer branch. No user data or hardware.
#include <stdint.h>
#include "NativeHalfCodes.h"
#ifdef TARGET_OBJECT
extern bool PE_parse_boot_argn(const char *,void *,unsigned);
extern "C" void *IOMalloc(unsigned long);
extern "C" void IOFree(void *,unsigned long);
extern "C" int strcmp(const char *,const char *);
extern "C" int snprintf(char *,unsigned long,const char *,...) __attribute__((format(printf,3,4)));
extern uint64_t nowUs();
extern uint64_t mach_absolute_time();
#else
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
static void *IOMalloc(size_t n) {return malloc(n);}
static void IOFree(void *p,size_t) {free(p);}
static unsigned modeArg,halfArg=2,dpuArg,xiArg;
static const char *tag;
static bool PE_parse_boot_argn(const char *name,void *ptr,unsigned size) {
    if(!strcmp(name,"build-tag")) {
        assert(strlen(tag)<size);
        strcpy(static_cast<char *>(ptr),tag);
    } else {
        assert(size==4);
        *static_cast<unsigned *>(ptr)=!strcmp(name,"xi")?xiArg:!strcmp(name,"xb")?modeArg:!strcmp(name,"fb-half")?halfArg:dpuArg;
    }
    return true;
}
static uint64_t tick=1000;
static uint64_t nowUs() {return tick+=10;}
static uint64_t mach_absolute_time() {return tick;}
static bool corrupt;
#endif
#include "conversion.inc"
struct Mapping {
    void *ptr;
    uint64_t length;
    uintptr_t getVirtualAddress() const {return uintptr_t(ptr);}
    uint64_t getLength() const {return length;}
};
struct Video {unsigned v_rowBytes;};
static unsigned converted,timed,retired;
static bool shadowValid,transferred;
static uint64_t stored,confirmed;
constexpr int kIOReturnBadArgument=-1,kIOReturnSuccess=0,request=0;
#define OSSafeReleaseNULL(p) ((p)=nullptr)
static void native_legacy_copy_timing_observed(uint64_t,uint64_t) {++timed;}
static void countFormat(unsigned) {++converted;}
static void obsPath(unsigned) {}
static void native_legacy_transfer_observed(int,int,uint64_t value) {stored=value;}
static void finishTransfer(int,bool,uint64_t when) {++retired;confirmed=when;}
void submit(Mapping *bootMapping,Mapping *source,Video video,unsigned sourceStride,
            unsigned width,unsigned height,const void *surface) {
    const unsigned xb=x710::mode();
    const uint64_t length=uint64_t(width)*height*4;
#include "transfer.inc"
}
#ifndef TARGET_OBJECT
extern "C" size_t snapshot(char *,size_t);
static void dump(unsigned count) {
    char text[8192]={};
    const auto size=snapshot(text,sizeof text);
    assert(size==strlen(text) && std::count(text,text+size,'\n')==int(count));
    assert(snapshot(text,110)==0);
    fputs(text,stdout);
}
int main(int argc,char **argv) {
    using namespace x710;
    assert(argc==7);
    xiArg=unsigned(atoi(argv[6]));
    modeArg=unsigned(atoi(argv[1]));tag=argv[2];
    halfArg=unsigned(atoi(argv[3]));dpuArg=unsigned(atoi(argv[4]));
    assert(mode()==unsigned(atoi(argv[5])));
    const bool wide=(!strcmp(tag,"X710M165") || !strcmp(tag,"X710M166") || !strcmp(tag,"X710M1613")) && mode();
    assert(wideTest()==wide);
    if((!strcmp(tag,"X710M164") && mode()) || wide) {
        assert(combined());
        assert(decide(true,true,false,false)==Copy);
        assert(decide(true,false,false,false)==Retry);
        assert(decide(true,false,false,true)==Retry);
        assert(decide(true,true,false,true)==Copy);
        assert(decide(true,false,true,true)==Skip);
        assert(decide(false,false,false,false)==Skip);
        char line[96]={};
        assert(!x710_sync_report(line,4));
        assert(x710_sync_report(line,sizeof line));
        assert(!strcmp(line,wide?"[display xs2] 1 1 1 1 1 0 0":"[display xs1] 1 1 1 1 1"));
    } else assert(!combined());
    constexpr uint64_t black=0x3c00000000000000ULL,red=black|0x3c00,green=black|0x3c000000;
    const unsigned ss=Width+8,ds=Width+16;
    std::vector<uint64_t> a(ss*Height,red),b(ss*Height,green);
    std::vector<uint32_t> dst(ds*Height,0xdeadbeef);
    Mapping mem={dst.data(),dst.size()*4},one={a.data(),a.size()*8},two={b.data(),b.size()*8};
    auto send=[&](Mapping &src) {
        const unsigned n=retired;
        transferred=false;shadowValid=true;
        submit(&mem,&src,{ds*4},ss*8,Width,Height,&src);
        assert(retired==n+1 && !shadowValid && transferred);
        for(unsigned y=0;y<Height;++y)for(unsigned x=Width;x<ds;++x)assert(dst[y*ds+x]==0xdeadbeef);
    };
    send(one);
    assert(converted==1 && timed==1 && stored==Width*Height*4);
    for(unsigned y=0;y<Height;++y)for(unsigned x=0;x<Width;++x)assert(dst[y*ds+x]==0xffff0000);
    if(!mode()) {
        assert(!head);dump(0);return 0;
    }
    assert(head==1 && probe.index==Samples && !probe.rec.mismatch && probe.rec.slot==1);
    if(mode()==1) {
        std::fill(b.begin()+192*ss,b.begin()+448*ss,black);
        send(two);
        assert(probe.rec.slot==2 && !probe.rec.mismatch && dst[800*ds+1280]==0xff00ff00);
        for(auto &g:probe.rec.grid)assert(g.first==192 && g.end==448 && g.mask==0xf0);
        std::fill(a.begin()+1200*ss,a.begin()+1472*ss,black);
        send(one);
        for(auto &g:probe.rec.grid)assert(g.first==1200 && g.end==1472 && g.mask==0xf00000);
        std::fill(b.begin(),b.end(),green);
        corrupt=true;send(two);corrupt=false;
        assert(probe.rec.mismatch==128 && !probe.rec.grid[0].end && !probe.rec.grid[1].end);
        assert(probe.rec.grid[2].first==192 && probe.rec.grid[2].end==448 && probe.rec.diffMask==0xff0);
        b[column(0)]=0x7e00;send(two);
        assert(probe.rec.invalid==1 && probe.rec.mismatch==0);
        assert(!convertHalfRows(dst.data(),mem.length,ds*4,a.data(),ss*8*(Height-1)+Width*8-1,ss*8,Width,Height,nullptr));
        assert(!convertHalfRows(dst.data(),mem.length,ds*4,a.data(),one.length,Width*8-8,Width,Height,nullptr));
        assert(probe.begin(1,1,&one,dst.data(),mem.length,ds*4,a.data(),one.length,ss*8,Width-1,Height)==Off);
        assert(probe.begin(1,1,&one,dst.data(),mem.length,ds*4,a.data(),one.length,~uint64_t(7),Width,Height)==Off);
        assert(probe.begin(1,1,&one,dst.data(),mem.length,ds*4,a.data(),one.length,ss*8,Width,Height)==Live);
        probe.fail();assert(!writer);
        // Use the observed 20,480-byte FP16 pitch and a tightly packed GOP.
        // Corrupt only the host test table to isolate the CPU stage.
        std::fill(a.begin(),a.end(),red);
        const uint8_t original=halfTable()[0x3c00];
        halfTable()[0x3c00]=0;
        submit(&mem,&one,{Width*4},Width*8,Width,Height,&one);
        halfTable()[0x3c00]=original;
        assert(!probe.rec.grid[0].end && probe.rec.grid[1].end==Height && probe.rec.grid[2].end==Height);
        assert(probe.rec.grid[1].mask==0xffffff && !probe.rec.mismatch);
        submit(&mem,&one,{Width*4},Width*8,Width,Height,&one);
        assert(!probe.rec.grid[1].end && !probe.rec.grid[2].end && !probe.rec.mismatch);
        for(unsigned i=0;i<Width*Height;++i)assert(dst[i]==0xffff0000);
        dump(7);
        if(wide) {
            assert(wideFrames==7 && fallbackFrames==0 && probe.paired);
            // Each channel exercises every 16-bit pattern in the active area.
            for(unsigned i=0;i<Width*Height;++i) {
                a[i]=uint16_t(i)|(uint64_t(uint16_t(i*179+3))<<16)|
                     (uint64_t(uint16_t(i*433+7))<<32)|(uint64_t(uint16_t(~i))<<48);
            }
            std::vector<uint32_t> ref(Width*Height);
            assert(convertHalfRows(ref.data(),ref.size()*4,Width*4,a.data(),one.length,Width*8,Width,Height,nullptr));
            auto compare=[&](unsigned offset,unsigned pitch,bool paired) {
                const unsigned n=offset+(Height-1)*pitch+Width;
                assert(n<dst.size());
                std::fill(dst.begin(),dst.end(),0xdeadbeef);
                Mapping target={dst.data()+offset,(n-offset)*4ULL};
                const auto before=head;
                submit(&target,&one,{pitch*4},Width*8,Width,Height,&one);
                assert(head==before+1 && probe.paired==paired && !probe.rec.mismatch);
                for(unsigned i=0;i<dst.size();++i) {
                    const unsigned x=(i-offset)%pitch,y=(i-offset)/pitch;
                    const uint32_t expected=i>=offset && x<Width && y<Height?ref[y*Width+x]:0xdeadbeef;
                    assert(dst[i]==expected);
                }
            };
            compare(2,Width,true);
            compare(2,Width+8,true);
            compare(1,Width,false);
            compare(2,Width+1,false);
            char line[96]={};
            assert(x710_sync_report(line,sizeof line) && !strcmp(line,"[display xs2] 1 1 1 1 1 9 2"));
        }
        return 0;
    }
    for(unsigned i=1;i<12;++i)send(i&1?two:one);
    assert(warmup==12 && converted==12 && !start);
    send(one);
    assert(probe.rec.phase==Paint && converted==12 && !probe.rec.mismatch && stored==Width*Height*4);
    for(unsigned y=0;y<Height;++y)for(unsigned x=0;x<Width;++x)assert(dst[y*ds+x]==color(region(y),x/640));
    FILE *preview=fopen("pattern.ppm","wb");
    assert(preview);
    fprintf(preview,"P6\n640 400\n255\n");
    for(unsigned y=0;y<Height;y+=4)for(unsigned x=0;x<Width;x+=4)
        for(int k=16;k>=0;k-=8)fputc((dst[y*ds+x]>>k)&255,preview);
    fclose(preview);
    dst[320]=0;
    send(two);
    assert(probe.rec.phase==Hold && !stored && !confirmed && probe.rec.mismatch==1 && !dst[320]);
    dump(14);
    if(getenv("TEST_CANCEL"))cancel();
    else tick=start+10000000;
    send(two);
    assert(probe.rec.phase==Live && converted==13 && timed==13 && dst[320]==0xff00ff00);
    assert(!probe.rec.mismatch && confirmed);
    for(unsigned i=0;i<20;++i)send(one);
    assert(head==35 && converted==33 && timed==33);
    dump(History);
}
#endif
