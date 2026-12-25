// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <math.h>
enum { NVLY_VIEW=1,NVLY_SCISSOR=2,NVLY_INVALID=4,NVLY_REPEAT=8,
       NVLY_BLEND=16,NVLY_CONSTANT=32,NVLY_UNKNOWN=64,NVLY_MIXED=128 };
typedef struct {
    uint64_t when;
    uint32_t dst,tw,th,x,y,w,h,flags,action,blend,mask,constant,clear,load,store;
} nvly_info;
static inline uint32_t nvly_alpha(double a){
    return isfinite(a) && a>=0.0 && a<=1.0?(uint32_t)(a*1000000.0+.5):UINT32_MAX;
}
// Outward rounded viewport intersected with target and scissor. These
// are upper bounds, not guaranteed pixel coverage of a draw.
static inline void nvly_clip(nvly_info *z,unsigned w,unsigned h,const float *v,const uint32_t *s){
    z->tw=w;z->th=h;
    double l=0,t=0,r=w,b=h;
    if(v){
        z->flags|=NVLY_VIEW;
        if(!isfinite(v[0])||!isfinite(v[1])||!isfinite(v[2])||!isfinite(v[3])||v[2]<0||v[3]<0){
            z->flags|=NVLY_INVALID;z->w=z->h=0;return;
        }
        l=fmax(l,floor(v[0]));t=fmax(t,floor(v[1]));
        r=fmin(r,ceil((double)v[0]+v[2]));b=fmin(b,ceil((double)v[1]+v[3]));
    }
    if(s){
        z->flags|=NVLY_SCISSOR;
        l=fmax(l,s[0]);t=fmax(t,s[1]);r=fmin(r,(double)s[0]+s[2]);b=fmin(b,(double)s[1]+s[3]);
    }
    z->x=(uint32_t)fmin(l,w);z->y=(uint32_t)fmin(t,h);
    z->w=(uint32_t)fmax(0,r-l);z->h=(uint32_t)fmax(0,b-t);
}
