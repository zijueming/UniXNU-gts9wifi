// SPDX-License-Identifier: BSD-2-Clause-Patent
// Replay synthetic frames. No device access. Baseline uses the original header.
// g++ -std=c++17 -Wall -Wextra -Werror -Ipackage scripts/x710/test_c2.cpp -o test_c2
#include <cassert>
#include <cstdio>
#include <cstring>
#ifdef BASELINE
#include "original.h"
#else
#include "X710Surface.h"
#endif
using x710input::Surface;
struct Sink {
    unsigned downs=0,ups=0,keys=0;
    bool point(x710io::Finger p,bool down) {
        assert(p.x<2560 && p.y<1600);
        if(down)++downs;else ++ups;
        return true;
    }
    bool accessibility(){++keys;return true;}
};
static void point(uint8_t *e,unsigned phase,unsigned x,unsigned y,unsigned id=0) {
    memset(e,0,16);
    e[0]=uint8_t((phase<<6)|(id<<2));
    e[1]=uint8_t(x>>4);e[2]=uint8_t(y>>4);
    e[3]=uint8_t((x<<4)|(y&15));
}
static const uint8_t notice[16]={0xf3,0xc2};
// First eight bytes match the recovery log. The last eight are a hypothesis.
static bool replay(unsigned rot,unsigned shift,unsigned ms,bool noise) {
    Surface s;Sink k;
    uint8_t e[16];
    for(unsigned corner=0;corner<2;++corner) {
        const bool a=(rot==1)==(corner==0);
        const unsigned t=corner*1500;
        point(e,1,a?0:1599,a?2559:0,corner*9);
        assert(s.batch(k,e,16,t));
        if(noise)for(unsigned i=shift;i<ms;i+=150)assert(s.batch(k,notice,16,t+i));
        e[0]|=0x80;assert(s.batch(k,e,16,t+ms));
        if(noise)assert(s.batch(k,notice,16,t+ms+100));
    }
    assert(!k.downs && !k.ups && !k.keys && !s.down);
    return s.rotation==rot;
}
int main(){
    unsigned count=0,pass=0,quiet=0;
    for(unsigned rot=1;rot<=2;++rot)
        for(unsigned ms=700;ms<=1100;ms+=100)
            for(unsigned shift=0;shift<150;++shift) {
                ++count;
                quiet+=replay(rot,shift,ms,false);
                pass+=replay(rot,shift,ms,true);
            }
    printf("Synthetic calibration: quiet %u/%u, periodic C2 %u/%u\n",quiet,count,pass,count);
    assert(quiet==count);
#ifdef BASELINE
    assert(pass==0);
#else
    assert(pass==count);
    // Every bit of a standalone near-match must retain the cancel behaviour.
    for(unsigned bit=0;bit<128;++bit){
        Surface s;Sink k;
        uint8_t e[16];point(e,1,0,2559);
        assert(s.batch(k,e,16,0));
        memcpy(e,notice,16);e[bit/8]^=uint8_t(1u<<(bit%8));
        (void)s.batch(k,e,16,150);
        assert(!s.gesture && !s.pending && !s.rotation && !k.downs && !k.keys);
    }
    Surface s;Sink k;s.rotation=1;
    uint8_t row[48]={};
    point(row,1,400,800);
    assert(s.batch(k,row,16,0) && k.ups==1);
    for(unsigned t=150;t<2500;t+=150)assert(s.batch(k,notice,16,t));
    assert(!k.downs && !k.keys && s.owner==0);
    assert(s.batch(k,notice,16,2600) && !k.downs && !s.count && s.owner==10);
    assert(s.batch(k,row,16,3000) && s.tick(k,3100) && s.down);
    for(unsigned t=3150;t<5500;t+=150)assert(s.batch(k,notice,16,t) && s.down);
    assert(s.batch(k,notice,16,5500) && !s.down && k.downs==1 && k.ups==3);
    // Notice in each position of a batch, retaining a single click.
    for(unsigned i=0;i<3;++i){
        s={};k={};s.rotation=2;
        point(row+(i==0?16:0),1,400,800);
        point(row+(i==2?16:32),3,400,800);
        memcpy(row+16*i,notice,16);
        row[7]=2;row[23]=1;
        assert(s.batch(k,row,48,100) && !s.down && k.downs==1 && k.ups==2 && !k.keys);
    }
    // Multi-finger and unknown events still cancel before any report.
    for(unsigned scenario=0;scenario<5;++scenario){
        s={};k={};s.rotation=1;
        point(row,1,400,800);row[7]=2;
        memcpy(row+16,notice,16);row[23]=1;
        point(row+32,3,400,800);
        if(scenario==0)point(row+32,1,400,800,1);
        if(scenario==1)row[17]=0x04;
        if(scenario==2)row[23]=0;
        if(scenario==3)row[38]=64;
        if(scenario==4)row[16]=0x05;
        assert(s.batch(k,row,48,10) && !s.down && !k.downs && !k.ups && !k.keys);
    }
    puts("PASS 128 one-bit changes, lost releases, click ordering, cancellation, count and palm guards");
#endif
}
