// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
// A producer serial is content metadata only. It is never a permission.
typedef struct {int32_t pid; uint64_t seq; uint32_t ready;} nvct_stamp;
static inline int nvct_same(nvct_stamp a,nvct_stamp b){
    return a.pid==b.pid && a.seq==b.seq && (!a.pid || (a.ready==1 && b.ready==1));
}
static inline int nvct_preserve(int copied,int completed,int recording,int producing,int overwrite){
    return copied && completed && !recording && producing && !overwrite;
}
static inline int nvct_cold(int eligible,int fresh,int undefined,int synced,int recording,int used){
    return eligible && fresh && undefined && !synced && !recording && !used;
}
