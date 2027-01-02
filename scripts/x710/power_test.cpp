// SPDX-License-Identifier: BSD-2-Clause-Patent
// g++ -std=c++17 -Wall -Wextra -Werror -Ipackage scripts/x710/power_test.cpp -o power_test
#include <stdint.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
static void IODelay(unsigned);
#include "X710Power.h"
namespace p=x710io::trial::power;
static uint32_t core[0x4000/4],obs[0x8000/4];
static unsigned deny,opened,live,ticks,inject,at,requests,hit[2],idx[2];
static unsigned reply[2][4]={{0x6b04,0x80,0x81,1800},{0x7b04,0,0,3296}};
struct Map {
    volatile uint32_t *ptr=nullptr;
    volatile uint32_t *p=nullptr;
    bool open(uint64_t addr,unsigned bytes) {
        assert(!ptr);
        if(++opened==1) {assert(addr==0xc400000 && bytes==sizeof core);ptr=core;}
        else {assert(opened==2 && addr==0xc440000 && bytes==sizeof obs);ptr=obs;}
        ++live;
        if(deny==opened)return false;
        if(deny!=opened+2)p=ptr;
        return true;
    }
    ~Map(){if(ptr)--live;}
};
enum {Stall=1,Error,Change,Moving,BadType,AllOnes,Slow,OtherSubtype};
static void IODelay(unsigned us){
    assert(us==1 && ++ticks<=16000);
    for(unsigned rail=0;rail<2;++rail) {
        auto ch=obs+idx[rail]*8;
        if(!ch[0])continue;
        const unsigned field=hit[rail]%4;
        constexpr unsigned regs[]={4,0x46,8,0x40};
        const unsigned command=(1u<<27)|(regs[field]<<4)|((field==0 || field==3)?1:0);
        assert(ch[0]==command); // EXT_READL only, exact width and address
        const unsigned event=requests+1==at?inject:0;
        if(event==Slow && ticks<1000)continue;
        ++requests;++hit[rail];
        ch[0]=0;ch[2]=1;ch[6]=reply[rail][field];
        switch(event) {
            case Stall:ch[2]=0;break;
            case Error:ch[2]=0x05;break;
            case Moving:core[0x800+idx[rail]]=0;break;
            case Change:ch[6]^=2;break;
            case BadType:ch[6]=3;break;
            case AllOnes:ch[6]=~0u;break;
            case OtherSubtype:ch[6]^=0x100;break;
        }
    }
}
static void setup(unsigned a=21,unsigned b=767,unsigned count=768){
    assert(!live);
    memset(core,0,sizeof core);memset(obs,0,sizeof obs);
    deny=opened=inject=at=requests=ticks=hit[0]=hit[1]=0;
    idx[0]=a;idx[1]=b;
    core[0]=0x70000001;core[1]=count;
    core[0x800+a]=0x101cc00;core[0x800+b]=0x101ce00;
}
constexpr unsigned io=0x80810708u,analog=0xce0u;
static void run(unsigned a,unsigned b,unsigned n) {
    uint32_t saved[sizeof core/4];memcpy(saved,core,sizeof core);
    unsigned out[2]={};
    x710io::trial::readPower<Map>(out);
    assert(out[0]==a && out[1]==b && !live && requests==n);
    if(inject!=Moving)assert(!memcmp(core,saved,sizeof core));
    for(unsigned i=0;i<sizeof obs/4;++i) {
        if((i/8==idx[0] || i/8==idx[1]) && (i%8==2 || i%8==6))continue;
        assert(!obs[i]); // no other channel or register touched
    }
}
int main(){
    setup();run(io,analog,16);
    setup(1023,0,1024);run(io,analog,16);
    setup(0,1,2);run(io,analog,16);
    setup();inject=Slow;at=1;run(io,analog,16);assert(ticks==1015);
    for(unsigned i=1;i<=4;++i){
        setup();deny=i;auto e=p::error(i%2?p::CoreMap:p::ObserverMap);run(e,e,0);
    }
    for(unsigned v:{0u,0x60000000u,0x80000000u,~0u}){
        setup();core[0]=v;run(p::error(p::Version),p::error(p::Version),0);
    }
    for(unsigned n:{0u,1025u,~0u}){
        setup();core[1]=n;run(p::error(p::Count),p::error(p::Count),0);
    }
    setup();core[1]=21;run(p::error(p::Missing),p::error(p::Missing),0);assert(opened==1);
    setup();core[1]=767;run(io,p::error(p::Missing),8);
    setup();core[0x800]=0x1cc00;run(p::error(p::Duplicate),analog,8);
    setup();core[0x800]=0x1ce00;run(io,p::error(p::Duplicate),8);
    for(unsigned i=1;i<=16;++i){
        auto fault=[i](unsigned what,p::Reason reason) {
            setup();inject=what;at=i;
            const unsigned e=p::error(reason);
            const unsigned total=reason==p::Unstable?16:(i<=8?i+8:i);
            run(i<=8?e:io,i<=8?analog:e,total);
        };
        fault(Stall,p::Timeout);assert(ticks==requests+999);
        fault(Error,p::BusError);fault(AllOnes,p::Invalid);fault(Moving,p::Remapped);
        if(i%4==1) {
            fault(BadType,p::WrongType);
            fault(OtherSubtype,p::Unstable);
        }
        if(i%4==0)fault(Change,p::Unstable);
    }
    puts("PASS SM-X710 v7 EE0 observer-only read model, stable raw states, map bounds, timeout, denied, duplicate, remapped and unstable samples");
}
