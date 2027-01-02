// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM-X710 only. GPIO44 = SDA, GPIO45 = SCL. An enabled output always
// has a low latch. The GPIO inputs, not output latches, determine bus state.
#pragma once
namespace x710io { namespace trial {
enum WireError : unsigned { WireOk,WireIdle,WireTimeout,WireConflict,WireNack,WireOwner,WireInvalid };
struct TouchPads {
    // The DT describes native QUP mode. The software bus instead uses
    // mux 0, where M16.8 saw both lines high with the GPIO pull-up too.
    static constexpr unsigned oe=1u<<9, i2cPull=1u<<13, gpioPull=3u;
    volatile uint32_t *base=nullptr;
    unsigned initial[2]={},now[2]={},latch[2]={},saved=0;
    bool mayDrive[2]={};
    static unsigned nativeInput(unsigned cfg) {return (cfg&~0x3ffu)|i2cPull;}
    static unsigned input(unsigned cfg) {return nativeInput(cfg)|gpioPull;}
    // Two bits per line: 0 unobserved, 1 low, 2 high, 3 invalid.
    static unsigned sample(volatile uint32_t *pads,const unsigned *expected,bool released) {
        unsigned pair=0;
        for(unsigned i=0;i<2;++i) {
            auto p=pads+(44+i)*0x400;
            const unsigned cfg=p[0],io=p[1];
            const bool bad=cfg!=expected[i] || (cfg&oe) || io==~0u ||
                           (released && ((io&2u) || (p[2]&1u))) || p[0]!=cfg;
            pair|=(bad?3u:1u+(io&1u))<<(2*i);
        }
        return pair;
    }
    unsigned releasedLevels() const {return sample(base,now,true);}
    volatile uint32_t *pin(unsigned i) const {return base+(44+i)*0x400;}
    bool same(unsigned i) const {
        auto p=pin(i);
        return p[0]==now[i] && !(p[1]&2u) && !(p[2]&1u);
    }
    bool acquire(volatile uint32_t *pins,const unsigned *expected) {
        base=pins;
        for(unsigned i=0;i<2;i++) {
            auto p=pin(i);
            initial[i]=p[0];
            unsigned io=p[1];
            if(initial[i]!=expected[i] || (initial[i]&0x1a3cu) || io==~0u || (p[2]&1u))return false;
            latch[i]=io&2u;
        }
        for(unsigned i=0;i<2;i++) {
            auto p=pin(i);
            if(p[0]!=initial[i] || (p[1]&2u)!=latch[i] || (p[2]&1u))return false;
            now[i]=initial[i];++saved;
            if(latch[i])p[1]=0;
            if(!same(i))return false;
            p[0]=input(initial[i]);
            if(p[0]!=input(initial[i]))return false;
            now[i]=input(initial[i]);
            if(!same(i))return false;
        }
        IODelay(60);
        return true;
    }
    bool drive(unsigned i,bool low) {
        auto p=pin(i);
        if(!same(i))return false;
        const unsigned next=input(initial[i])|(low?oe:0);
        if(now[i]!=next) {
            if(low)mayDrive[i]=true;
            p[0]=next;
            if(p[0]!=next)return false;
            now[i]=next;
            mayDrive[i]=low;
        }
        return p[0]==next && !(p[1]&2u);
    }
    int level(unsigned i) const {
        auto p=pin(i);const unsigned value=p[1];
        return p[0]!=now[i] || value==~0u || (value&2u)?-1:int(value&1);
    }
    bool release() {
        bool ok=true;
        // Release both independently on every exit, including a failed acquisition.
        for(unsigned i=0;i<saved;i++) {
            auto p=pin(i);
            if(mayDrive[i] && !(p[1]&2u) && !(p[2]&1u)) {
                const unsigned actual=p[0];
                // A posted OE write can take effect after an unsuccessful
                // readback. Reconcile only the two levels we wrote ourselves.
                if(actual==input(initial[i]) || actual==(input(initial[i])|oe))now[i]=actual;
            }
            if(p[0]!=now[i]){ok=false;continue;}
            if(now[i]&oe) {
                const unsigned released=now[i]&~oe;
                for(unsigned retry=0;retry<3 && p[0]==now[i] && !(p[1]&2u);++retry) {
                    p[0]=released;
                    if(p[0]==released) {now[i]=released;break;}
                    IODelay(1);
                }
                if(now[i]&oe)ok=false;
            }
            mayDrive[i]=(now[i]&oe)!=0;
        }
        return ok;
    }
    bool restore() {
        bool ok=release();
        while(saved) {
            unsigned i=--saved;
            auto p=pin(i);
            if(!same(i) || (p[0]&oe)){ok=false;continue;}
            p[0]=initial[i];
            if(p[0]!=initial[i]){ok=false;continue;}
            if(latch[i])p[1]=latch[i]; // OE still clear.
            if((p[1]&2u)!=latch[i])ok=false;
        }
        return ok;
    }
};

// Read ID and the event FIFO. Writes are limited to the three fixed volatile
// commands for this board. No address, arbitrary payload, reset or flash API.
// START, repeated START and STOP have distinct waveforms. On arbitration loss
// just float both pins. No forced STOP, reset clocks or bus-clear pulses.
template<class Pads> struct TouchWire {
    Pads pins={};
    WireError fault=WireOk;
    uint64_t deadline=0,startedAt=0;
    bool eventRead=false,stoppedOk=false;
    unsigned completedBytes=0;
    enum DelayPoint : unsigned { NoDelay=0, SclWait, ByteDeadline, EndDeadline };
    DelayPoint firstDelay=NoDelay;
    void delayAt(DelayPoint where){if(firstDelay==NoDelay)firstDelay=where;}
    void *owner=nullptr;
    bool (*check)(void *)=nullptr;
    bool cleanStop=false;
    bool nackStopped=false;
    unsigned rejectedByte=0; // Internal only. Never publish arbitrary transfer data.
    bool owns(){return (check && check(owner)) || fail(WireOwner);}
    static constexpr unsigned data=0,clock=1;
    bool fail(WireError f){fault=f;return false;}
    bool set(unsigned i,bool low) {
        if(!pins.drive(i,low))return fail(WireOwner);
        if(low) {
            IODelay(1);
            if(pins.level(i)!=0)return fail(WireConflict);
        }
        return true;
    }
    // Only used for the third bounded ID pair, never for event reads.
    unsigned idExtraUs=0;
    unsigned failedPair=0;
    bool idle() {
        for(unsigned i=0;i<4;++i) {
            const int sda=pins.level(data),scl=pins.level(clock);
            if(sda!=1 || scl!=1) {
                failedPair=(sda<0?3u:1u+unsigned(sda))|((scl<0?3u:1u+unsigned(scl))<<2);
                return fail(WireIdle);
            }
            IODelay(10);
        }
        return true;
    }
    bool rise(int *early=nullptr) {
        if(!set(clock,false))return false;
        // Only the event path permits a longer, still bounded, SCL stretch.
        for(unsigned n=0;n<(eventRead?1000u:250u);++n) {
            int v=pins.level(clock);
            if(v<0)return fail(WireOwner);
            if(v) {if(early)*early=pins.level(data);IODelay(4+idExtraUs);return pins.level(clock)==1 || fail(WireConflict);}
            if(eventRead && (n&31u)==31u) {
                if(!owns())return false;
                if(millis()>=deadline)break;
            }
            IODelay(2);
        }
        delayAt(SclWait);
        return fail(WireTimeout);
    }
    bool start(bool repeated) {
        if(repeated) {
            if(!set(data,false))return false;
            IODelay(5);
            if(!rise())return false;
        }
        if(pins.level(data)!=1 || pins.level(clock)!=1)return fail(WireConflict);
        if(!set(data,true))return false;
        IODelay(5);
        return set(clock,true);
    }
    bool stop() {
        if(!set(data,true))return false;
        IODelay(5);
        if(!rise() || !set(data,false))return false;
        IODelay(6);
        return idle();
    }
    bool bit(bool low,bool checkHigh,unsigned &sample,bool ack=false) {
        if(!set(data,low))return false;
        IODelay(5+idExtraUs);
        int early=-1;
        const bool compare=ack && idExtraUs;
        if(!rise(compare?&early:nullptr))return false;
        const int value=pins.level(data);
        if(value<0)return fail(WireOwner);
        if((checkHigh && !value) || (low && value))return fail(WireConflict);
        if(compare) {
            // Disagreement during the high phase is not a valid ACK or NACK.
            if(early!=value)return fail(WireConflict);
        }
        sample=unsigned(value);
        return set(clock,true);
    }
    bool send(unsigned v) {
        if(!owns())return false;
        unsigned sample=0;
        for(unsigned mask=128;mask;mask>>=1)
            if(!bit(!(v&mask),(v&mask)!=0,sample))return false;
        if(!bit(false,false,sample,true))return false;
        if(!sample)return true;
        rejectedByte=v;
        return fail(WireNack);
    }
    bool read(uint8_t &v,bool last) {
        if(!owns())return false;
        unsigned sample=0,b=0;
        for(unsigned i=0;i<8;++i) {
            if(!bit(false,false,sample))return false;
            b=b*2u+sample;
        }
        if(!owns())return false;
        const bool expired=millis()>=deadline;
        if(!bit(!last && !expired,last || expired,sample))return false;
        if(expired){delayAt(ByteDeadline);cleanStop=true;return fail(WireTimeout);}
        v=uint8_t(b);
        return true;
    }
    bool transfer(unsigned cmd,uint8_t *out,unsigned n) {
        fault=WireOk;cleanStop=false;rejectedByte=0;nackStopped=false;
        if(!((out && ((cmd==0x22 && n==5) || (cmd==0x60 && n==16) ||
                   (cmd==0x61 && n && n<=496 && !(n%16)))) || (!out && !n && (cmd==0x30 || cmd==0x62 || cmd==0xa0))))
            return fail(WireInvalid);
        eventRead=(cmd==0x60 || cmd==0x61);
        firstDelay=NoDelay;stoppedOk=false;completedBytes=0;
        startedAt=millis();
        // Extra scheduling margin only for event FIFO reads. Keep the
        // original ID, mode setup and zero-payload write timing unchanged.
        const bool bulk=cmd==0x61;
        // Only continuations get a progress window. At most 48 ms without
        // an accepted byte, and at most 544 ms even for the 496-byte case.
        const uint64_t limit=startedAt+48u+n;
        deadline=bulk?startedAt+48u:startedAt+(eventRead?48u:12u)+(n+2)/3;
        bool ok=owns() && idle() && start(false) && send(0x92) && send(cmd);
        if(ok && out) {
            ok=start(true) && send(0x93);
            for(unsigned i=0;ok && i<n;++i) {
                ok=read(out[i],i+1==n);
                if(ok) {
                    ++completedBytes;
                    // Never revive a transfer if time ran out in its ACK phase.
                    // Keep the normal NACK/STOP path on the following byte,
                    // or the existing final deadline check on the final STOP.
                    if(bulk) {
                        const uint64_t now=millis();
                        if(now<deadline)deadline=now+48u<limit?now+48u:limit;
                    }
                }
            }
        } else if(ok && cmd==0x30)ok=send(0x61) && send(0);
        else if(ok && cmd==0xa0)ok=send(0) && send(1);
        // 0x62 (clear pending events) has no payload.
        if(ok || fault==WireNack || cleanStop) {
            const bool stopped=owns() && stop();
            stoppedOk=stopped;
            nackStopped=stopped && fault==WireNack;
            ok=ok && stopped;
        }
        if(!pins.release()){nackStopped=false;return fail(WireOwner);}
        if((ok || nackStopped) && millis()>=deadline) {
            delayAt(EndDeadline);
            // A late NACK is still a NACK. It must never enable FIFO recovery.
            nackStopped=false;
            if(eventRead && fault==WireNack)return false;
            return fail(WireTimeout);
        }
        return ok;
    }
};
}} // namespace x710io::trial
