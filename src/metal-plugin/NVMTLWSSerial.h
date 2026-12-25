// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#include "NVMTLWSLayout.h"
// Private owner format: integral destination pixel positions at vertex slot
// zero, two non-overlapping triangles. A single immutable, retained uint16
// index buffer (0,1,2,0,2,3) is shared by the indexed commands only.
typedef struct {int32_t x,y;} N31Point;
typedef struct {N31Point v[6];uint16_t indices[6];uint32_t indexed;} N31Triangles;
static inline int n31_geometry(const N30Quad*q,const N31Triangles*t,size_t n,int hasIndex){
 static const uint16_t corners[6]={0,1,2,0,2,3};
 if(!n||n>N27_LIMIT||!q||!t)return 0;
 for(size_t j=0;j<n;j++){
    if(t[j].indexed>1||(t[j].indexed&&(!hasIndex||memcmp(corners,t[j].indices,sizeof corners))))return 0;
    for(unsigned k=0;k<6;k++){
       N31Point p=t[j].v[t[j].indexed?corners[k]:k];
       if(q[j].x[corners[k]]!=p.x||q[j].y[corners[k]]!=p.y)return 0;
    }
 }
 return 1;
}
