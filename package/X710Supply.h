// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM-X710 (board 04), apps RSC DRV2. Only active state VRM requests.
// No PMIC writes, sleep/wake sets, IRQ routing, disable, or reset.
// Samsung SM8550: rpmh-regulator.c, rpmh-rsc.c and sec_common_fn.c.
#pragma once
#include "X710Power.h"
#include "X710Resources.h"
#ifndef X710_HOST
#include "AppsSmmuLock.h"
#else
extern "C" bool sm8550_apps_smmu_lock(void);
extern "C" void sm8550_apps_smmu_unlock(void);
#endif

namespace x710io { namespace trial { namespace supply {
enum Reason : unsigned {
    Good, InitialRead, Changing, UnexpectedState, Database, Mapping, NoOwner,
    Layout, NotIdle, IrqConflict, Changed, Program, Trigger, Completion,
    Retire, IoVerify, AnalogVerify, Unstable, OnlyCheck, OtherActive, InvalidRead
};
constexpr unsigned unavailable=0xffffff0du;
struct Trace {
    unsigned before[2]={unavailable,unavailable};
    unsigned mid[2]={unavailable,unavailable};
    unsigned after[2]={unavailable,unavailable};
    unsigned done=0,diag=0;
};
static inline bool equal(const unsigned *x,const unsigned *y) {
    return x[0]==y[0] && x[1]==y[1];
}
static inline bool ready(unsigned x,unsigned i) {
    // PM8550 PLDO voltage selectors are 8 mV apart. The request is always
    // exactly 3300. Only the two immediately adjacent encodings are allowed.
    const unsigned mv=x&65535u;
    return (x>>24)!=255 && ((x>>16)&255)!=255 &&
           (x&0x80800000u)==0x80800000u && (i?(mv==3296 || mv==3300 || mv==3304):mv==1800);
}
static inline bool off(unsigned x,unsigned i) {
    // Only accept the exact, repeatedly observed M16.11 cold configuration.
    return x==(i?0x00030c80u:0x00030708u);
}
struct Rails {
    unsigned base[2]={};
    static unsigned u16(const uint8_t *v){return unsigned(v[0])|(unsigned(v[1])<<8);}
    bool parse(const uint8_t *db,unsigned size) {
        if(!db || size!=0x20000 || (db[140]&1u))return false;
        Board b={};resources(b,db,size);
        if(b.db!=DbParsed || (b.found&touchRails)!=touchRails)return false;
        unsigned hits[2]={};
        for(unsigned i=0;i<2;++i) {
            QcomRpmhResource r={};
            if(qcom_cmd_db_find(db,size,i?"ldob14":"ldob12",&r)!=QcomRpmhOk ||
               (r.address&0xffff000fu)!=0x40000u)return false;
            base[i]=r.address;
        }
        // Do not accept a second ID or an alias for either VRM register bank.
        for(unsigned n=0;n<8;++n) {
            auto s=db+8+16*n;
            if(!u16(s))break;
            const unsigned at=144+u16(s+2),count=u16(s+6);
            if(at>size || count>(size-at)/24)return false;
            for(unsigned j=0;j<count;++j) {
                auto e=db+at+24*j;
                const unsigned a=u16(e+16)|(u16(e+18)<<16);
                for(unsigned i=0;i<2;++i) {
                    const char *name=i?"ldob14":"ldob12";
                    bool same=true;
                    for(unsigned k=0;k<8;++k)if(e[k]!=(k<6?unsigned(name[k]):0u))same=false;
                    if(!same && (a&0xffff0u)!=base[i])continue;
                    if(!same || u16(s)!=4 || a!=base[i] || ++hits[i]!=1)return false;
                }
            }
        }
        return hits[0]==1 && hits[1]==1 && base[0]!=base[1];
    }
    template<class Map> bool load() {
        constexpr unsigned size=0x20000;
        Map db;
        if(!db.open(0x81c60000,size) || !db.p)return false;
        auto copy=static_cast<uint32_t *>(IOMallocData(size));
        if(!copy)return false;
        for(unsigned k=0;k<size/4;++k)copy[k]=db.p[k];
        const bool good=parse(reinterpret_cast<const uint8_t *>(copy),size);
        IOFreeData(copy,size);
        return good;
    }
};

// This board has one channel with three active TCSs. TCS 2 is shared
// with the other platform drivers under sm8550_apps_smmu_lock.
struct Owner {
    bool held=false;
    Owner() {
#ifndef X710_HOST
        if(!sm8550_apps_smmu_lock || !sm8550_apps_smmu_unlock)return;
#endif
        held=sm8550_apps_smmu_lock();
    }
    ~Owner(){if(held)sm8550_apps_smmu_unlock();}
    Owner(const Owner&)=delete;
    Owner& operator=(const Owner&)=delete;
};
struct Rsc {
    volatile uint32_t *drv;
    static constexpr unsigned tcs=2,bit=1u<<tcs,mode=1u<<16,go=1u<<24;
    unsigned get(unsigned offset) const {return drv[(0xd00+offset)/4];}
    void put(unsigned offset,unsigned v) const {
        drv[(0xd00+offset)/4]=v;
        power::barrier();
    }
    bool sync(unsigned offset,unsigned v) const {
        put(offset,v);
        for(unsigned wait=0;wait<100;++wait) {
            if(get(offset)==v)return true;
            IODelay(1);
        }
        return false;
    }
    Reason vote(const Rails &rails,unsigned index,Trace &t) const {
        const unsigned ver=drv[0],cfg=drv[3],major=(ver>>16)&255;
        const unsigned count=(cfg>>12)&63,slots=cfg>>27;
        t.diag=(major<<8)|slots;
        if(major!=3 || cfg==~0u || count<7 || count>32 || slots<3 || slots>24)return Layout;
        const auto l=qcom_rsc_layout(ver);
        if(l.tcs_stride!=672 || l.cmd_stride!=24 || l.status!=0x28 || l.cmd_data!=0x3c)return Layout;
        const unsigned b=l.tcs_stride*tcs,control=b+l.control,en=b+l.cmd_enable,wait=b+l.wait_for_cmpl;
        const unsigned status=b+l.status;
        // Never race a live command, service somebody else's IRQ or enable an interrupt.
        if((get(0)|get(l.irq_status))&bit)return IrqConflict;
        for(unsigned j=0;j<3;++j) {
            const unsigned v=j*l.tcs_stride;
            const unsigned st=get(v+l.status),ce=get(v+l.cmd_enable);
            if(st==~0u || !(st&1) || ce) {
                t.diag=(j<<12)|((st&15)<<8)|(ce&255);
                return j==tcs?NotIdle:OtherActive;
            }
        }
        if(get(control) || get(wait)) {
            t.diag=(get(control)>>16)|(get(wait)&255);
            return NotIdle;
        }
        // Per Samsung VRM, voltage in mV, PMIC5 LDO HPM, then ENABLE last.
        // Never select a higher setpoint for the display's shared L12B.
        const unsigned root=rails.base[index];
        const unsigned addr[3]={root,root+8,root+4},val[3]={index?3300u:1800u,7,1};
        constexpr unsigned msg=0x10108u,completed=0x10100u;
        unsigned old[3]={};
        for(unsigned i=0;i<3;++i) {
            const unsigned c=b+l.cmd_stride*i;
            old[i]=get(c+l.cmd_data+4);
            if(old[i]==~0u)return InvalidRead;
        }
        auto matches=[&](){
            for(unsigned i=0;i<3;++i) {
                const unsigned c=b+l.cmd_stride*i;
                if(get(c+l.cmd_msgid)!=msg || get(c+l.cmd_addr)!=addr[i] || get(c+l.cmd_data)!=val[i])return false;
            }
            return true;
        };
        if(drv[0]!=ver || drv[3]!=cfg || get(en) || get(control) || get(wait) ||
           !(get(status)&1) || ((get(0)|get(l.irq_status))&bit))return Changed;
        for(unsigned i=0;i<3;++i) {
            const unsigned c=b+l.cmd_stride*i;
            put(c+l.cmd_msgid,msg);put(c+l.cmd_addr,addr[i]);put(c+l.cmd_data,val[i]);
        }
        if(!matches() || get(control) || get(en) || get(wait))return Program;
        if(!sync(wait,7) || !sync(en,7) || !sync(control,mode) || !matches() ||
           ((get(0)|get(l.irq_status))&bit)) {
            if(matches() && (get(control)==mode || get(control)==0) && (get(status)&1)) {
                if(sync(control,0) && sync(en,0))sync(wait,0);
            }
            return Trigger;
        }
        put(control,mode|go);
        bool fresh=false,finish=false;
        // An old completion bit alone cannot authorize SPMI acceptance or another vote.
        for(unsigned n=0;n<2500;++n) {
            const unsigned st=get(status),irq=get(l.irq_status);
            if(st==~0u || irq==~0u)return InvalidRead;
            unsigned mask=0;
            for(unsigned i=0;i<3;++i) {
                const unsigned v=get(b+l.cmd_stride*i+l.cmd_data+4);
                if(v==~0u)return InvalidRead;
                if((v&completed)==completed)mask|=1u<<i;
                if((v^old[i])&completed)fresh=true;
            }
            if(!(st&1) || (irq&bit))fresh=true;
            t.diag=(index<<15)|((irq&bit)?0x4000:0)|(fresh?0x2000:0)|((st&15)<<8)|mask;
            if(fresh && (st&1) && mask==7){finish=true;break;}
            IODelay(10);
        }
        // Never cancel an in-flight request on a timeout. Further use of this
        // slot is refused while its command mask remains active.
        if(!finish)return Completion;
        if(!matches() || get(wait)!=7 || get(en)!=7 || (get(0)&bit) ||
           (get(control)&~go)!=mode || drv[0]!=ver || drv[3]!=cfg)return Changed;
        if(!sync(control,mode) || !sync(control,0) || !sync(en,0) || !sync(wait,0))return Retire;
        if(get(l.irq_status)&bit)put(l.irq_clear,bit);
        for(unsigned n=0;n<100;++n) {
            if(!(get(l.irq_status)&bit)){
                t.done|=1u<<index;
                return Good;
            }
            IODelay(1);
        }
        return Retire;
    }
};
template<class Map> static Reason provision(Trace &t,bool check) {
    readPower<Map>(t.before);
    IOSleep(5);
    unsigned now[2]={};
    readPower<Map>(now);
    if(!equal(t.before,now))return Changing;
    for(unsigned i=0;i<2;++i) {
        if((now[i]>>24)==255)return InitialRead;
        if(!ready(now[i],i) && !off(now[i],i))return UnexpectedState;
    }
    const bool io=ready(now[0],0),analog=ready(now[1],1);
    if(!io && analog)return UnexpectedState;
    Rails rails;
    Map rsc;
    if(!analog) {
        if(!check)return OnlyCheck;
        if(!rails.load<Map>())return Database;
        if(!rsc.open(0x17a20000,0x10000) || !rsc.p)return Mapping;
    }
    auto request=[&](unsigned i,const unsigned *previous)->Reason {
        unsigned confirm[2]={};
        readPower<Map>(confirm);
        if(!equal(previous,confirm) || !off(confirm[i],i))return Changed;
        Owner lock;
        if(!lock.held)return NoOwner;
        return Rsc{rsc.p}.vote(rails,i,t);
    };
    if(!io) {
        Reason rc=request(0,now);
        if(rc!=Good)return rc;
    }
    // Require IO power good before starting the Samsung minimum 1 ms delay.
    IOSleep(2);
    readPower<Map>(t.mid);
    if(!ready(t.mid[0],0) || t.mid[1]!=now[1])return IoVerify;
    IOSleep(2);
    if(!analog) {
        Reason rc=request(1,t.mid);
        if(rc!=Good)return rc;
    }
    IOSleep(15);
    readPower<Map>(now);
    if(!ready(now[0],0) || !ready(now[1],1))return AnalogVerify;
    IOSleep(25);
    readPower<Map>(t.after);
    if(!equal(t.after,now))return Unstable;
    return Good;
}
}}}
