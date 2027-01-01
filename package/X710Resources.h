// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM-X710 board 04. Resource names follow the Samsung runtime device tree.
// This file only consumes copies, never live device memory.
#pragma once
#include "QcomRpmh.h"
#include "X710Io.h"

namespace x710io {
enum Rail : unsigned {
    TouchIo,TouchAnalog,WlanIo,WlanAon,WlanDigital,WlanRfa1,WlanRfa2,
    WlanPmuCandidate,PcieQref,PciePll,RailCount
};
constexpr unsigned touchRails=(1u<<TouchIo)|(1u<<TouchAnalog);
constexpr unsigned radioRails=(1u<<WlanIo)|(1u<<WlanAon)|(1u<<WlanDigital)|
                              (1u<<WlanRfa1)|(1u<<WlanRfa2);
constexpr unsigned phyRails=(1u<<PcieQref)|(1u<<PciePll);
constexpr unsigned sharedStorage=phyRails|(1u<<WlanRfa2);
constexpr unsigned sharedBluetooth=radioRails&~(1u<<WlanAon);
constexpr unsigned qupVotes=(1u<<18)|(1u<<19)|(1u<<20)|(1u<<21)|(1u<<26);
static_assert(!(touchRails&(radioRails|phyRails)) && !(qupVotes&63),"board groups");
enum DbState : unsigned {DbNone,DbMap,DbMemory,DbInvalid,DbAlias,DbParsed};

static inline void resources(Board &b,const uint8_t *blob,size_t size) {
    // The Samsung WLAN supply property for PMU is empty. List smpg5
    // separately for comparison to mainline, never assume ownership.
    constexpr char names[RailCount][8]={"ldob12","ldob14","ldob15","smpg2","smpe4",
                                        "smpg6","smpg4","smpg5","ldoe1","ldoe3"};
    b.db=DbInvalid;b.found=0;
    if(!blob || size<144 || blob[0]!=1 || blob[1] || blob[2] || blob[3])return;
    unsigned addresses[RailCount]={},mask=0;
    for(unsigned i=0;i<RailCount;++i) {
        QcomRpmhResource r={};
        int result=qcom_cmd_db_find(blob,size,names[i],&r);
        if(result==QcomRpmhMissing)continue;
        if(result!=QcomRpmhOk || !r.address || (r.address&3u))return;
        for(unsigned j=0;j<i;++j)if(addresses[j]==r.address){b.db=DbAlias;return;}
        addresses[i]=r.address;
        mask|=1u<<i;
    }
    b.found=mask;
    b.db=DbParsed;
}

// Resolve unmet conditions without enabling anything. All inputs refer to the
// same observation. A successful lookup is not an enable or a voltage reading.
enum Blocker : unsigned {
    Unknown=1,MissingRail=2,NoVote=4,BranchOff=8,PinMux=16,LineDriven=32,
    DomainOff=64,ResetOrEnable=128,LinesLow=256
};
static inline void evaluate(Board &b,const GateSample &s) {
    b.touchBlock=b.wifiBlock=Unknown;
    if(!s.valid || !b.valid || b.db!=DbParsed)return;
    b.touchBlock=b.wifiBlock=0;
    if((b.found&touchRails)!=touchRails)b.touchBlock|=MissingRail;
    if((b.found&(radioRails|phyRails))!=(radioRails|phyRails))b.wifiBlock|=MissingRail;
    if(s.touchVotes!=31)b.touchBlock|=NoVote;
    if(s.tOff)b.touchBlock|=BranchOff;
    if(s.mux!=0x11)b.touchBlock|=PinMux;
    if(b.outputs&7u)b.touchBlock|=LineDriven;
    if((b.levels&3u)!=3u)b.touchBlock|=LinesLow;
    if(s.wifiVotes!=63)b.wifiBlock|=NoVote;
    if(s.wOff)b.wifiBlock|=BranchOff;
    if(s.domains!=3)b.wifiBlock|=DomainOff;
    if((s.pins&9)!=9)b.wifiBlock|=ResetOrEnable;
}

// The platform owner has to authorize a *temporary* acquisition of the bus.
// No direct GCC read-modify-write, no implicit pin ownership. The provider
// must preserve unrelated votes and restore only what this call acquired.
enum BusResult : unsigned {Denied,ClockFailed,PinFailed,BusFailed,IdFailed,Identified,RestoreFailed};
template<class Owner>
static inline BusResult identifyOnce(Owner &owner,unsigned &deviceId) {
    deviceId=0;
    if(!owner.exclusive() || !owner.powerConfirmed(touchRails))return Denied;
    if(!owner.getClocks(qupVotes))return ClockFailed;
    BusResult result=BusFailed;
    unsigned id=0;
    if(owner.i2cIdle()) {
        if(owner.getPins(44,45,1)) {
            if(owner.linesHigh() && owner.i2cIdle()) {
                id=owner.readStmId();
                result=(id && id<65535)?Identified:IdFailed;
            }
            if(!owner.putPins())result=RestoreFailed;
        } else result=PinFailed;
    }
    if(!owner.putClocks() || result==RestoreFailed)return RestoreFailed;
    if(result==Identified)deviceId=id;
    return result;
}
} // namespace x710io
