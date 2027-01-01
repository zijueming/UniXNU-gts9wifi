// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM-X710 board 04. No allocation, MMIO or driver registration in this file.
#pragma once
#include <stdint.h>

namespace x710io {
enum Mode : unsigned { Disabled, Observe, Identify, Events };
enum Touch : unsigned {
    TPending, TMap, TClock, TPins, TProtocol, TTiming, TBusy, TReady,
    TTransfer, TBadId, TIdentified, TWrongId, TCapture, TPacket, TComplete, TRecovery, TNoDesktop
};
enum Wifi : unsigned {
    WPending, WMap, WPower, WClock, WPins, WLink, WWindow, WNoDevice, WOther, WTarget
};
constexpr unsigned eventBytes=16, batchMax=32, contacts=10;
constexpr unsigned target=0x110317cb, cfgBase=0x60100000;
struct Finger {unsigned x,y; bool down;};
struct Frame {
    Finger f[contacts];
    unsigned presses,moves,releases,other,peak,firstX,firstY;
    unsigned active() const {
        unsigned n=0;
        for(const auto &p:f)if(p.down)++n;
        return n;
    }
    void clear() {for(auto &p:f)p.down=false;}
};
// The packet size, zero-based IDs and count field are for the Tab S9 variant.
// Commit only complete FIFO batches. A failed batch must release the old set.
static inline bool decode(Frame &state,const uint8_t *data,unsigned bytes) {
    if(!data || bytes<eventBytes || bytes>eventBytes*batchMax || bytes%eventBytes)return false;
    if(!data[0])return bytes==eventBytes;
    if((data[7]&63u)+1u!=bytes/eventBytes)return false;
    Frame next=state;
    for(unsigned i=0;i<bytes;i+=eventBytes) {
        const auto e=data+i;
        if(!e[0])return false;
        if(e[0]&3){++next.other;continue;}
        const unsigned id=(e[0]>>2)&15,phase=e[0]>>6;
        if(id>=contacts || !phase)return false;
        Finger &p=next.f[id];
        if(phase==3){p.down=false;++next.releases;continue;}
        unsigned x=16u*e[1]+e[3]/16,y=16u*e[2]+(e[3]&15);
        if(x>=1600 || y>=2560)return false;
        if(!next.presses && !next.moves){next.firstX=x;next.firstY=y;}
        p={x,y,true};
        if(phase==1)++next.presses;else ++next.moves;
        const unsigned n=next.active();
        if(n>next.peak)next.peak=n;
    }
    state=next;
    return true;
}
// Both rotations remain candidates until a corner test. No double mirroring.
static inline Finger landscape(Finger p,bool clockwise) {
    return clockwise?Finger{2559-p.y,p.x,p.down}:Finger{p.y,1599-p.x,p.down};
}
static inline unsigned normal(unsigned v,unsigned maximum) {
    return (v*32767u+maximum/2)/maximum;
}
// Masks use the same bit ordering as tOff and wOff. No register addresses
// or unrelated AP clock votes leave the board worker.
struct GateSample {
    unsigned touchVotes,wifiVotes,mux,tOff,wOff,domains,pins,valid;
};
struct Board {
    unsigned db,found,valid,outputs,levels,hwGated,touchBlock,wifiBlock;
    unsigned gpioKnown,gpioLatch;
};
struct Report {
    Board board;
    unsigned mode,t,w,tOff,wOff,gdsc,pins,irq,protocol,devId,pcie,link,reason;
    unsigned batches,presses,moves,releases,peak,other,quadrant;
    unsigned btSample,btClockOff,btMux;
    unsigned gateStage;
    GateSample early,late;
    void update(const Frame &f) {
        ++batches;
        presses=f.presses;moves=f.moves;releases=f.releases;peak=f.peak;other=f.other;
        // Coarse location of the first point only. No track, SSID, MAC or addresses.
        if(presses || moves)quadrant=1u+(f.firstX>=800)+2u*(f.firstY>=1280);
    }
};
static inline unsigned classifyPci(uint32_t id) {
    if(!id || id==0xffffffffu || !(id&0xffffu) || (id&0xffffu)==0xffffu)return WNoDevice;
    return id==target?WTarget:WOther;
}
static inline bool config0(const volatile uint32_t *atu) {
    // Unrolled outbound ATU 0, exact bus 1/device 0/function 0. No reprogramming.
    return atu[0]==4 && atu[1]==0x80000000u && atu[2]==cfgBase && !atu[3] &&
           atu[4]==cfgBase+0xfffffu && atu[5]==(1u<<24) && !atu[6] && !atu[8];
}
static inline bool liveLink(unsigned ltssm,unsigned debug,unsigned status) {
    return (ltssm&63u)==0x11 && (debug&0x10) && !(debug&0x20) &&
           (status&(1u<<29)) && !(status&(1u<<27)) && (status&0x03f00000u);
}
} // namespace x710io
