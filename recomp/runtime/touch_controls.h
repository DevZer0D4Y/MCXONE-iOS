/* Layout/action model shared by the UIKit overlay and native layout tests.
 * Coordinates are safe-area points. Gameplay arrows drive the left stick;
 * controller arrows drive Xbox D-pad bits for menu focus. */
#pragma once
#include <math.h>
#include <stdint.h>
#define TC_MAX_BUTTONS 20
enum { TC_NORMAL, TC_MODE, TC_ZOOM };
enum { TC_LOOK = 100, TC_PAD = 101 };
typedef struct TcButton {
    const char *label; float x,y,w,h; uint32_t bit; int axis,action,round;
} TcButton;
typedef struct TcLayout {
    TcButton buttons[TC_MAX_BUTTONS]; unsigned count;
    float pad_x,pad_y,unit,scale;
} TcLayout;
static inline void tc_add(TcLayout *l,const char *name,float x,float y,float w,float h,
                          uint32_t bit,int axis,int action,int round)
{
    if(l->count<TC_MAX_BUTTONS) l->buttons[l->count++]=(TcButton){name,x,y,w,h,bit,axis,action,round};
}
static inline TcLayout tc_layout(float w,float h,int play,int fill)
{
    TcLayout l={0}; float s=w/900.f<h/500.f?w/900.f:h/500.f;
    if(s<1)s=1; if(s>1.35f)s=1.35f;
    l.scale=s; l.unit=44*s; l.pad_x=84*s; l.pad_y=h-88*s;
#define ADD(n,x,y,bw,bh,bit,axis,act,rnd) tc_add(&l,n,x,y,(bw)*s,(bh)*s,bit,axis,act,rnd)
    ADD(play?"Menu pad":"Play touch",w/2-48*s,28*s,88,44,0,-1,TC_MODE,0);
    ADD(fill?"Zoom: Fill":"Zoom: Fit",w/2+48*s,28*s,88,44,0,-1,TC_ZOOM,0);
    ADD("View",w/2-35*s,80*s,62,44,1u<<3,-1,TC_NORMAL,0);
    ADD("Pause",w/2+35*s,80*s,62,44,1u<<2,-1,TC_NORMAL,0);
    if(play) {
        ADD("Jump",w-48*s,h-86*s,64,64,1u<<4,-1,TC_NORMAL,1);
        ADD("Use",w-120*s,h-58*s,52,52,0,4,TC_NORMAL,0);
        ADD("Mine",w-120*s,h-120*s,52,52,0,5,TC_NORMAL,0);
        ADD("B",w-48*s,h-158*s,48,48,1u<<5,-1,TC_NORMAL,1);
        ADD("Run",40*s,84*s,64,44,1u<<14,-1,TC_NORMAL,0);
        ADD("Sneak",112*s,84*s,64,44,1u<<15,-1,TC_NORMAL,0);
        /* Leave the original hotbar, health and hunger unobstructed. */
        ADD("<",w-102*s,28*s,56,44,1u<<12,-1,TC_NORMAL,0);
        ADD("Craft",40*s,28*s,64,44,1u<<6,-1,TC_NORMAL,0);
        ADD("Bag",112*s,28*s,64,44,1u<<7,-1,TC_NORMAL,0);
        ADD(">",w-38*s,28*s,56,44,1u<<13,-1,TC_NORMAL,0);
    } else {
        ADD("LB",38*s,28*s,56,44,1u<<12,-1,TC_NORMAL,0);
        ADD("LT",102*s,28*s,56,44,0,4,TC_NORMAL,0);
        ADD("RB",w-38*s,28*s,56,44,1u<<13,-1,TC_NORMAL,0);
        ADD("RT",w-102*s,28*s,56,44,0,5,TC_NORMAL,0);
        ADD("A",w-88*s,h-56*s,48,48,1u<<4,-1,TC_NORMAL,1);
        ADD("B",w-36*s,h-108*s,48,48,1u<<5,-1,TC_NORMAL,1);
        ADD("X",w-140*s,h-108*s,48,48,1u<<6,-1,TC_NORMAL,1);
        ADD("Y",w-88*s,h-160*s,48,48,1u<<7,-1,TC_NORMAL,1);
        ADD("L3",w/2-28*s,h-30*s,48,44,1u<<14,-1,TC_NORMAL,0);
        ADD("R3",w/2+28*s,h-30*s,48,44,1u<<15,-1,TC_NORMAL,0);
    }
#undef ADD
    return l;
}
static inline int tc_hit(const TcLayout *l,float x,float y)
{
    for(unsigned i=0;i<l->count;++i) {
        const TcButton *b=&l->buttons[i];
        float dx=fabsf(x-b->x),dy=fabsf(y-b->y);
        if(b->round) {float r=b->w/2;if(dx*dx+dy*dy<=r*r)return (int)i;}
        else if(dx<=b->w/2&&dy<=b->h/2)return (int)i;
    }
    if(fabsf(x-l->pad_x)<=l->unit*1.5f&&fabsf(y-l->pad_y)<=l->unit*1.5f)return TC_PAD;
    return TC_LOOK;
}
static inline uint32_t tc_pad(const TcLayout *l,float x,float y,int play,float axes[6])
{
    float dx=(x-l->pad_x)/l->unit,dy=(y-l->pad_y)/l->unit;
    dx=dx<-.35f?-1:dx>.35f?1:0; dy=dy<-.35f?-1:dy>.35f?1:0;
    if(play) {float len=sqrtf(dx*dx+dy*dy);if(len>1){dx/=len;dy/=len;}axes[0]=dx;axes[1]=-dy;return 0;}
    return (dx<0?1u<<10:dx>0?1u<<11:0)|(dy<0?1u<<8:dy>0?1u<<9:0);
}
