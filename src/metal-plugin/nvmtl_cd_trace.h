// SPDX-License-Identifier: MIT
#pragma once
#include "nvmtl_cd_handoff.h"
#include <dispatch/dispatch.h>
#include <os/log.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>

/* Producers copy bounded metadata only. The two short locks are never held
 * across a GPU call, a kernel call, a dispatch or log formatting. */
static nvcd_book nvcd_state;
static pthread_mutex_t nvcd_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t nvcd_ring_mu=PTHREAD_MUTEX_INITIALIZER;
static nvcd_ring nvcd_events;
static inline uint64_t nvcd_time(void){return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);}
nvcd_frame nvcd_commit_mode(uint32_t sid,int waited,unsigned proof){
    pthread_mutex_lock(&nvcd_mu);
    nvcd_frame f=nvcd_begin_mode(&nvcd_state,sid,waited,nvcd_time(),proof);
    pthread_mutex_unlock(&nvcd_mu);
    return f;
}
nvcd_frame nvcd_commit(uint32_t sid,int waited){
    return nvcd_commit_mode(sid,waited,NVCD_WRITE);
}
void nvcd_candidate(const nvcd_frame *f,unsigned w,unsigned h){
    pthread_mutex_lock(&nvcd_mu);
    nvcd_eligible(&nvcd_state,f,w,h);
    pthread_mutex_unlock(&nvcd_mu);
}
static int nvcd_coalesce(nvcd_frame *f){
    pthread_mutex_lock(&nvcd_mu);
    int skip=nvcd_skip_copy(&nvcd_state,f,nvcd_time());
    pthread_mutex_unlock(&nvcd_mu);
    if(skip)f->reason=NVCD_COALESCED;
    return skip;
}
static int nvcd_stale(nvcd_frame *f){
    pthread_mutex_lock(&nvcd_mu);
    unsigned why=nvcd_check(&nvcd_state,f);
    pthread_mutex_unlock(&nvcd_mu);
    if(why) f->reason=why;
    return why!=0;
}
static void nvcd_publish(nvcd_frame *f,int rc){
    pthread_mutex_lock(&nvcd_mu);
    f->flip_predecessor=nvcd_state.accepted;
    nvcd_result(&nvcd_state,f,rc);
    pthread_mutex_unlock(&nvcd_mu);
}
static void nvcd_reset(void){
    pthread_mutex_lock(&nvcd_mu);
    nvcd_invalidate(&nvcd_state);
    pthread_mutex_unlock(&nvcd_mu);
}
static void nvcd_flush(os_log_t logger){
    /* Stable event numbers expose log loss even when kernel logging is throttled.
       Uptime nanoseconds match the external geometry/sysctl sampler exactly. */
    for(unsigned i=0;i<64;i++){
        nvcd_frame batch[2]; unsigned n=0;
        pthread_mutex_lock(&nvcd_ring_mu);
        while(n<2 && nvcd_pop(&nvcd_events,&batch[n]))n++;
        uint64_t lost=nvcd_events.lost;
        pthread_mutex_unlock(&nvcd_ring_mu);
        if(!n)return;
        if(!os_log_type_enabled(logger,OS_LOG_TYPE_INFO))continue;
        char msg[974]; int off=0;
        for(unsigned j=0;j<n;j++){
            const nvcd_frame t=batch[j];
            int len=snprintf(msg+off,sizeof msg-off,
                "%s%llu,%llu,%u,%u,%u,%u,%u,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%u,%u,%u,%u,%u,%llu,%llu,%llu,%llu,%u,%llu,%u,%u,%u,%u,%u,%u",
                j?"|":"",t.event,t.seq,t.sid,t.waited,t.held,t.reason,t.width,t.height,t.commit,t.done,t.enter,
                t.locked,t.copy,t.ready,t.flip,t.end,t.vbl,t.presents,t.latched,t.replaced,t.front,t.pending,t.slot,t.deferred,t.pending_at_flip,
                t.generation,t.writer,t.prior_writer,t.prior_accepted,t.proof,t.flip_predecessor,t.canvas,t.exposure,t.ex,t.ey,t.ew,t.eh);
            if(len<0 || (size_t)len>=sizeof msg-off)break;
            off+=len;
        }
        if(off)os_log_info(logger,"ws174cd v4 %{public}llu %{public}s",lost,msg);
    }
}
void nvcd_finish(nvcd_frame *f,unsigned reason){
    f->reason=reason;
    if(!f->end)f->end=nvcd_time();
    pthread_mutex_lock(&nvcd_ring_mu);
    nvcd_push(&nvcd_events,*f);
    pthread_mutex_unlock(&nvcd_ring_mu);
    static dispatch_once_t once;
    static dispatch_source_t clock;
    dispatch_once(&once,^{
        os_log_t logger=os_log_create("local.vermilion.handoff","timing");
        clock=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,dispatch_get_global_queue(QOS_CLASS_UTILITY,0));
        if(!clock)return;
        dispatch_source_set_timer(clock,dispatch_time(DISPATCH_TIME_NOW,250*NSEC_PER_MSEC),250*NSEC_PER_MSEC,50*NSEC_PER_MSEC);
        dispatch_source_set_event_handler(clock,^{nvcd_flush(logger);});
        dispatch_resume(clock);
    });
}
