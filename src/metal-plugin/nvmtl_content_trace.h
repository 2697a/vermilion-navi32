// SPDX-License-Identifier: MIT
#pragma once
#include "nvmtl_layer_trace.h"
#include <mach-o/dyld.h>
#include <libproc.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <stdint.h>
#include <os/log.h>
#include <pthread.h>
#include <dispatch/dispatch.h>
enum { NVCT_BYPASS, NVCT_ALIAS, NVCT_HIT, NVCT_BATCH, NVCT_COLD, NVCT_ASYNC, NVCT_KEEP, NVCT_CPU, NVCT_PENDING, NVCT_REJECT, NVCT_CHANGED, NVCT_RETRY_PENDING };
enum { NVCT_SOURCE=1, NVCT_PUBLISH, NVCT_COMPLETE, NVCT_FAILED, NVCT_SAMPLE, NVCT_SAMPLE_ERROR, NVCT_OVERFLOW, NVCT_WRAP, NVCT_RELAY, NVCT_SUPERSEDED };
enum { NVCT_CAP=4096, NVCT_READS=96 };
typedef struct {
    uint64_t event,serial,start,bound,draw,submit,finish,writer,display;
    uint32_t role,pid,kind,sid,w,h,seed,generation,producer,ready,path,slot,target,draws,finalSeed;
    nvly_info layer;
} nvct_event;
static inline uint64_t nvct_now(void){return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);}
static int nvct_identify(const char *path,uid_t uid,pid_t parent){
    const char *app="/Applications/ChatGPT.app/Contents/MacOS/ChatGPT";
    const char *prefix="/Applications/ChatGPT.app/Contents/Frameworks/Codex Framework.framework/Versions/";
    const char *helper="/Helpers/Codex (Aperitif).app/Contents/MacOS/Codex (Aperitif)";
    if(uid==88 && parent==1 && !strcmp(path,"/System/Library/PrivateFrameworks/SkyLight.framework/Resources/WindowServer"))return 3;
    if(uid<501)return 0;
    if(!strcmp(path,app))return 1;
    if(!strncmp(path,prefix,strlen(prefix))){
        const char *v=path+strlen(prefix);
        if(!strncmp(v,"Current/",8) && !strcmp(v+7,helper))return 2;
        size_t n=strspn(v,".0123456789");
        if(n && *v!='.' && !strcmp(v+n,helper))return 2;
    }
    return 0;
}
static unsigned nvct_role(void){
    static dispatch_once_t once;static unsigned role;
    dispatch_once(&once,^{
        char path[2048]; uint32_t n=sizeof path;
        if(!_NSGetExecutablePath(path,&n))role=nvct_identify(path,geteuid(),getppid());
        if(!role && geteuid()>=501 && proc_pidpath(getpid(),path,sizeof path)>0)
            role=nvct_identify(path,geteuid(),getppid());
        // Some boot sessions resolve the framework symlink before launch.
        if(!role && geteuid()==88 && getppid()==1 && getprogname() && !strcmp(getprogname(),"WindowServer"))role=3;
    });
    return role;
}
static struct {
    uint64_t next,dropped;
    unsigned first,n;
    nvct_event a[NVCT_CAP];
} nvct_q;
static pthread_mutex_t nvct_lock=PTHREAD_MUTEX_INITIALIZER;
static void nvct_drain(os_log_t log){
    for(unsigned z=0;z<384;z++){
        nvct_event rows[2]; unsigned count=0;
        pthread_mutex_lock(&nvct_lock);
        while(count<2 && nvct_q.n){
            rows[count++]=nvct_q.a[nvct_q.first];
            nvct_q.n--;nvct_q.first=(nvct_q.first+1)%NVCT_CAP;
        }
        uint64_t lost=nvct_q.dropped;
        pthread_mutex_unlock(&nvct_lock);
        if(!count)return;
        if(!os_log_type_enabled(log,OS_LOG_TYPE_INFO))continue;
        char text[940];size_t off=0;
        for(unsigned i=0;i<count;i++){
            nvct_event e=rows[i];nvly_info z=e.layer;
            int n=snprintf(text+off,sizeof text-off,
                "%s%llu,%u,%u,%u,%llu,%u,%u,%u,%u,%u,%u,%llu,%u,%u,%u,%u,%u,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u",
                i?"|":"",e.event,e.role,e.pid,e.kind,e.serial,e.sid,e.w,e.h,e.seed,e.generation,e.producer,
                e.writer,e.ready,e.path,e.slot,e.target,e.draws,e.finalSeed,e.start,e.bound,e.draw,e.submit,e.finish,e.display,
                z.when,z.dst,z.tw,z.th,z.x,z.y,z.w,z.h,z.flags,z.action,z.blend,z.mask,z.constant,z.clear,z.load,z.store);
            if(n<0 || (size_t)n>=sizeof text-off)break;
            off+=(size_t)n;
        }
        if(off)os_log_info(log,"ws174ct v2 %{public}llu %{public}s",lost,text);
    }
}
static os_log_t nvct_channel(void){
    static os_log_t log;static dispatch_once_t once;
    dispatch_once(&once,^{log=os_log_create("local.vermilion.content","surface");});
    return log;
}
static void nvct_emit(nvct_event e){
    e.pid=(uint32_t)getpid();
    pthread_mutex_lock(&nvct_lock);
    if(nvct_q.n==NVCT_CAP){
        nvct_q.first=(nvct_q.first+1)%NVCT_CAP;nvct_q.n--;nvct_q.dropped++;
    }
    e.event=++nvct_q.next;
    nvct_q.a[(nvct_q.first+nvct_q.n++)%NVCT_CAP]=e;
    pthread_mutex_unlock(&nvct_lock);
    static dispatch_source_t timer;
    static dispatch_once_t once;
    dispatch_once(&once,^{
        timer=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,dispatch_get_global_queue(QOS_CLASS_UTILITY,0));
        if(!timer)return;
        dispatch_source_set_timer(timer,dispatch_time(DISPATCH_TIME_NOW,100*NSEC_PER_MSEC),100*NSEC_PER_MSEC,15*NSEC_PER_MSEC);
        dispatch_source_set_event_handler(timer,^{nvct_drain(nvct_channel());});
        dispatch_resume(timer);
    });
}
