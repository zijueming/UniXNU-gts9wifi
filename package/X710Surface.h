// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM-X710: input processing only. No retained traces, typed characters or passwords.
#pragma once
#include "X710Io.h"

namespace x710input {
using x710io::Finger;
static inline bool signature(const uint8_t *id) {
    // This tablet's Samsung fts_read_chip_id boot record, verified twice before scanning.
    return id && id[0]=='S' && id[1]=='T' && id[2]==0x39 && id[3]==0x36 && id[4]==3;
}
static inline unsigned diff(unsigned a,unsigned b) {return a>b?a-b:b-a;}
// SM-X710: Samsung's FTS vendor-event branch logs F3 C2 without
// cancelling the contact. Only admit the exact observed prefix with
// zero padding and a consistent FIFO count. Keep all other guards.
static inline bool c2Notice(const uint8_t *e,unsigned remaining) {
    if(e[0]!=0xf3 || e[1]!=0xc2 || e[7]!=remaining)return false;
    for(unsigned i=2;i<16;++i)if(i!=7 && e[i])return false;
    return true;
}
static inline unsigned corner(Finger p) {
    if(p.x<240 && p.y>=2176)return 1;  // top left, clockwise
    if(p.x>=1360 && p.y<384)return 2;  // top left, counterclockwise
    return 0;
}
// The user first holds the top left, then the bottom right. Neither produces a click.
// Once calibrated, a stationary hold on the top right requests the system accessibility panel.
struct Surface {
    unsigned rotation=0, pending=0, owner=10, count=0, sent=0;
    bool down=false,blocked=false,gesture=false;
    Finger start={},last={};
    uint64_t since=0,activity=0,firstCorner=0;
    bool invalidFrame=false,seenFinger=false;
    // Cumulative calibration diagnostics only. No coordinates or action history.
    enum Reason: unsigned {Mixed=1,UnexpectedC2=2,Overlap=4,Moved=8,Short=16,
                           Expired=32,Outside=64,SameCorner=128};
    unsigned refusals=0;
    void note(unsigned reason){if(!rotation)refusals|=reason;}
    // Allow one short grace period for a second contact. The first
    // packet moves the cursor only. A quick tap clicks on a clean up.
    template<class Sink> bool commit(Sink &sink) {
        if(down)return true;
        down=true;
        if(!sink.point(last,true))return false;
        ++sent;return true;
    }
    template<class Sink> bool release(Sink &sink) {
        if(!down)return true;
        if(!sink.point(last,false))return false;
        down=false;++sent;return true;
    }
    template<class Sink> bool abort(Sink &sink) {
        blocked=true;gesture=false;pending=0;firstCorner=0;
        return release(sink);
    }
    template<class Sink> bool expire(Sink &sink,uint64_t ms) {
        if(pending && ms-firstCorner>10000){note(Expired);pending=0;}
        if((count || blocked) && ms-activity>=2500) {
            if(count && !blocked)note(Expired);
            if(!abort(sink))return false;
            owner=10;count=0;blocked=false;
        }
        return true;
    }
    template<class Sink> bool tick(Sink &sink,uint64_t ms) {
        if(!expire(sink,ms))return false;
        if(owner<10 && count && rotation && !gesture && !blocked && !down && ms-since>=65)
            return commit(sink);
        return true;
    }
    template<class Sink> bool event(Sink &sink,unsigned id,unsigned phase,Finger p,uint64_t ms,uint64_t readMs=0) {
        if(id>=10 || phase<1 || phase>3 || (phase!=3 && (p.x>=1600 || p.y>=2560)))return false;
        const unsigned mask=1u<<id;
        if(phase==3) {
            count&=~mask;
            if(id==owner) {
                owner=10;
                if(!blocked && !gesture && rotation && !down && !commit(sink))return false;
                if(!release(sink))return false;
                // The transfer containing the release must not manufacture
                // a long hold, including the accessibility shortcut.
                if(!blocked && gesture && ms-since>=readMs && ms-since-readMs>=700 && ms-since<2400) {
                    if(!rotation) {
                        const unsigned c=corner(start);
                        if(!c)note(Outside);
                        if(pending && ms-firstCorner>10000)note(Expired);
                        else if(pending && pending==c)note(SameCorner);
                        if(pending && ms-firstCorner<=10000 && c==3-pending) { rotation=pending; pending=0; }
                        else {pending=c;firstCorner=ms;}
                    } else if(!sink.accessibility())return false;
                } else if(!rotation) {
                    if(!blocked && gesture)note(ms-since>=2400?Expired:Short);
                    pending=0;
                }
                // Reserve the shortcut corner. An aborted gesture must never click.
                gesture=false;
            }
            if(!count)blocked=false;
            return true;
        }
        if(phase==1) {
            seenFinger=true;activity=ms;
            if(count || blocked){note(Overlap);count|=mask;return abort(sink);}
            count=mask;owner=id;start=p;since=activity=ms;
            Finger pos=x710io::landscape(p,rotation==1);
            gesture=!rotation || (pos.x>=2368 && pos.y<160);
        }
        if(blocked || id!=owner)return true;
        activity=ms;
        if(gesture && (diff(start.x,p.x)>64 || diff(start.y,p.y)>64)) {
            note(Moved);return abort(sink);
        }
        if(gesture)return true;
        // Keep the original point during debounce. A fast movement
        // before confirmation cancels the tap instead of clicking its end.
        if(!down && phase==2 && ms-since<65 &&
           (diff(start.x,p.x)>64 || diff(start.y,p.y)>64))return abort(sink);
        if(!down) {
            if(phase==1) {
                last=x710io::landscape(p,rotation==1);
                return sink.point(last,false);
            }
            if(ms-since<65)return true;
            if(!commit(sink))return false;
        }
        last=x710io::landscape(p,rotation==1);
        if(!sink.point(last,true))return false;
        ++sent;return true;
    }
    template<class Sink> bool batch(Sink &sink,const uint8_t *buf,unsigned bytes,uint64_t ms,uint64_t batchStart=0) {
        // Validate the entire FIFO first. Preserve a press and a release in the same read.
        x710io::Frame check={};
        invalidFrame=!x710io::decode(check,buf,bytes);
        if(invalidFrame){if(!abort(sink))invalidFrame=false;return false;}
        if(!buf[0])return tick(sink,ms);
        // Reject a mixed batch before forwarding even its first tap.
        unsigned ids=count;
        bool mixed=false,hasContact=false;
        for(unsigned i=0;i<bytes;i+=16) {
            const auto e=buf+i;
            if(c2Notice(e,(bytes-i)/16-1))continue;
            if((e[0]&3u) || (e[6]>>6) || (e[7]>>6)) {
                note(e[0]==0xf3 && e[1]==0xc2?UnexpectedC2:Mixed);
                mixed=true;continue;
            }
            hasContact=true;
            ids|=1u<<((e[0]>>2)&15);
        }
        if(mixed || (ids&(ids-1))) {
            if(ids&(ids-1))note(Overlap);
            if(!abort(sink))return false;
            owner=10;activity=ms;
            for(unsigned i=0;i<bytes;i+=16) {
                const auto e=buf+i;
                if(e[0]&3u)continue;
                const unsigned mask=1u<<((e[0]>>2)&15);
                if((e[0]>>6)==3)count&=~mask;
                else count|=mask;
            }
            blocked=count!=0;
            return true;
        }
        // Never let a notice alone press a button, extend a hold or
        // prevent a lost-up timeout. It cannot initiate an input.
        if(!hasContact)return expire(sink,ms);
        const uint64_t readMs=batchStart && batchStart<=ms?ms-batchStart:0;
        const bool calibrating=!rotation;
        for(unsigned i=0;i<bytes;i+=16) {
            const auto e=buf+i;
            if(c2Notice(e,(bytes-i)/16-1))continue;
            const unsigned id=(e[0]>>2)&15, phase=e[0]>>6;
            Finger p={16u*e[1]+e[3]/16,16u*e[2]+(e[3]&15),phase!=3};
            if(!event(sink,id,phase,p,ms,readMs))return false;
            // A second-corner release may share a FIFO with another tap.
            // Accept only a new press in a later batch after the center hover.
            if(calibrating && rotation)return true;
        }
        return true;
    }
};
// Independent devices. An absolute pointer and a fixed accessibility shortcut.
// No general key injection interface is provided.
constexpr uint8_t descriptor[]={
    5,1,9,2,0xa1,1,0x85,1,9,1,0xa1,0,
    5,9,0x19,1,0x29,1,0x15,0,0x25,1,0x75,1,0x95,1,0x81,2,
    0x75,7,0x95,1,0x81,3,
    5,1,9,0x30,9,0x31,0x15,0,0x26,0xff,0x7f,0x75,16,0x95,2,0x81,2,0xc0,0xc0,
};
constexpr uint8_t shortcutDescriptor[]={
    5,1,9,6,0xa1,1,0x85,2,5,7,0x19,0xe0,0x29,0xe7,0x15,0,0x25,1,
    0x75,1,0x95,8,0x81,2,0x75,8,0x95,1,0x81,3,
    0x19,0,0x29,0x65,0x15,0,0x25,0x65,0x75,8,0x95,6,0x81,0,0xc0
};
static inline void pointer(uint8_t (&b)[6],Finger p,bool down) {
    unsigned x=x710io::normal(p.x,2559),y=x710io::normal(p.y,1599);
    b[0]=1;b[1]=down?1:0;b[2]=uint8_t(x);b[3]=uint8_t(x>>8);b[4]=uint8_t(y);b[5]=uint8_t(y>>8);
}
constexpr uint8_t panelOn[]={2,0x0c,0,0x3e,0,0,0,0,0}; // Left Option + Left Command + F5
constexpr uint8_t panelOff[]={2,0,0,0,0,0,0,0,0};
} // namespace x710input
