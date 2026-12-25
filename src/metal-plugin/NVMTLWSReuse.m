/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <os/lock.h>
#include "NVMTLWSReuse.h"
#include "NVMTLWSBindings.h"
static inline int nvmtl_index_range_valid(const nvk_buffer *, size_t);
static inline int nvmtl_ws_slot_matches(const nvk_cmdbuf *, unsigned, const void *, int);

static int nvmtl_ws_inspect_pipelines(void)
{
    const char *name=getprogname();
    return name && !strcmp(name,"WindowServer") && geteuid()==88 && getppid()==1;
}

static WSHistory wsHistory;
static os_unfair_lock wsHistoryLock = OS_UNFAIR_LOCK_INIT;
static uint64_t wsCBNumber, wsEligible, wsPredicted, wsPlaced, wsReused, wsReusedPlaced;
#include "NVMTLWSCache.m"

static int nvmtl_ws_copy_source(NVMTLTexture *t, IOSurfaceRef s, MTLTextureDescriptor *d,
                                unsigned w, unsigned h, unsigned fmt, WSShape *shape)
{
    if (!s || !t->_planeHostOn || t->_planeOff || t->_planeRow>UINT32_MAX ||
        t->_hostOn || t->_vramOn || t->_drawable || t->_scanOn || t->_scanTiled ||
        t->_drawTiled || t->_fbo || t->_aliased || t->_parent || t->_heap ||
        (fmt!=VK_FORMAT_B8G8R8A8_UNORM && fmt!=VK_FORMAT_B8G8R8A8_SRGB)) return 0;
    const char *me=getprogname();
    if (!me || strcmp(me,"WindowServer") || geteuid()!=88 || getppid()!=1) return 0;
    if (d.textureType!=MTLTextureType2D || d.depth!=1 || d.arrayLength!=1 ||
        d.mipmapLevelCount!=1 || d.sampleCount!=1 ||
        (d.usage & ~(MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView)) ||
        IOSurfaceGetPlaneCount(s)>1 || IOSurfaceGetWidth(s)!=w || IOSurfaceGetHeight(s)!=h ||
        IOSurfaceGetPixelFormat(s)!=0x42475241 || IOSurfaceGetBytesPerElement(s)!=4 ||
        IOSurfaceGetBytesPerRow(s)!=t->_planeRow || nvmtl_vk_linear_pitch_ok(t->_planeRow,4)) return 0;
    MTLTextureSwizzleChannels sw=d.swizzle;
    if (sw.red!=MTLTextureSwizzleRed || sw.green!=MTLTextureSwizzleGreen ||
        sw.blue!=MTLTextureSwizzleBlue || sw.alpha!=MTLTextureSwizzleAlpha) return 0;
    *shape=(WSShape){w,h,(uint32_t)t->_planeRow,fmt,(uint32_t)d.usage};
    if (!ws_geometry(*shape)) return 0;
    CFTypeRef name=IOSurfaceCopyValue(s,CFSTR("IOSurfaceName"));
    int exclude=name && (CFGetTypeID(name)!=CFStringGetTypeID() ||
        CFStringHasPrefix((CFStringRef)name,CFSTR("CoreDisplay")) ||
        CFStringHasPrefix((CFStringRef)name,CFSTR("CAMetalLayer")));
    if (name) CFRelease(name);
    return !exclude;
}

// Only a new backing can consume an idle image. Its new wrapper keeps the
// ordinary first upload, IOSurface lifetime and independent seed tracking.
static int nvmtl_ws_create(NVMTLTexture *t, WSShape shape, int storage)
{
    WSKey key={shape,(uint64_t)t->_ropt,storage && nvmtl_vk_format_is_storage(shape.format)};
    int enabled=ws_enabled();
    uint64_t now=ws_now();
    if (enabled) ws_track_session(now);
    os_unfair_lock_lock(&wsHistoryLock);
    WSClass *v=ws_class(&wsPolicy,key,now);
    int policy=ws_choose(v,now,!ws_predict(&wsHistory,shape,now));
    uint64_t estimated=v->bytes;
    uint64_t token=t->_wsToken=ws_track(&wsHistory,shape);
    wsGen[token%WSHistorySize]=(struct WSGeneration){.key=key,.token=token,.born=now,
        .session=enabled ? wsStarted : 0,.fast=policy==WSProbe || policy==WSRebuild};
    uint64_t eligible=++wsEligible, predicted=(wsPredicted+=ws_selected(policy));
    if (enabled) {
        WSSpec *s=ws_record(key);
        ++s->seen;
        s->large+=policy==WSLarge;
        s->shorts+=policy==WSShort;
        s->cold+=policy==WSCold;
        s->backoff+=policy==WSBackoff;
        s->rebuild+=policy==WSRebuild;
        s->probe+=policy==WSProbe;
        if (policy==WSProbe) v->probeAt=now+WSProbeMS;
        wsStats.large+=policy==WSLarge;
        wsStats.shorts+=policy==WSShort;
        wsStats.backoff+=policy==WSBackoff;
        wsStats.cold+=policy==WSCold;
    }
    os_unfair_lock_unlock(&wsHistoryLock);

    int attempt=0, recycled=0, actual=0, rc=0;
    if (enabled && ws_selected(policy)) {
        int owner=nvmtl_ws_owner();
        os_unfair_lock_lock(&wsHistoryLock);
        now=ws_now();
        v=ws_class(&wsPolicy,key,now);
        if (!owner) {++wsStats.busy; ++ws_record(key)->busy;}
        else if (now<v->retryAt) {++wsStats.backoff; ++ws_record(key)->backoff;}
        else if (ws_take(&wsBank,key,now,owner,&t->_i)) recycled=1;
        else if (!ws_room(wsCharged,estimated)) {++wsStats.noRoom; ++ws_record(key)->full;}
        else if (policy==WSAllow || now>=v->allocateAt) {
            attempt=1;
            // Rebuilds consume ready slots immediately. Throttle only fresh
            // allocations to prevent a busy scrub worker causing a new storm.
            if (policy!=WSAllow) v->allocateAt=now+100;
        } else ++ws_record(key)->limited;
        os_unfair_lock_unlock(&wsHistoryLock);
        if (recycled && !nvmtl_ws_owner()) {
            ws_destroy_retired(&t->_i);
            recycled=0;
            os_unfair_lock_lock(&wsHistoryLock);
            ++wsStats.revoked;
            ++ws_record(key)->revoked_take;
            os_unfair_lock_unlock(&wsHistoryLock);
        }
    }
    if (recycled) actual=1;
    else rc=attempt ? nvmtl_vk_image_create_ws(shape.w,shape.h,shape.format,storage,&t->_i,&actual)
        : nvmtl_vk_image_create_typed(shape.w,shape.h,shape.format,4,0,1,storage,2,1,&t->_i);
    t->_wsPlaced=(rc==0 && actual==1);
    t->_wsRecycled=recycled;
    if (t->_wsPlaced) {
        t->_wsMem=t->_i.mem;
        t->_wsBytes=t->_i.alloc;
    }
    os_unfair_lock_lock(&wsHistoryLock);
    now=ws_now();
    v=ws_class(&wsPolicy,key,now);
    if (!rc) v->bytes=t->_i.alloc;
    if (attempt || recycled) ws_result(v,now,t->_wsPlaced);
    if (attempt) {
        ++wsStats.tries;
        if (t->_wsPlaced) {
            ++wsStats.newImages;
            wsCharged+=ws_charge(t->_i.alloc);
        } else ++wsStats.stalled;
    }
    if (enabled) {
        WSSpec *s=ws_record(key);
        s->tries+=attempt;
        s->newImages+=attempt && t->_wsPlaced;
        s->miss+=attempt && !t->_wsPlaced;
        s->hits+=recycled;
        --wsCreating;
    }
    int first=recycled && wsStats.hits==0;
    if (recycled) ++wsStats.hits;
    uint64_t placed=(wsPlaced+=t->_wsPlaced);
    os_unfair_lock_unlock(&wsHistoryLock);
    if (first) nvlog("ws174 cache first checkout uptime_ms=%llu %ux%u bytes=%llu",now,shape.w,shape.h,t->_wsBytes);
    if (eligible<=6 || (t->_wsPlaced && placed<=6) || !(eligible%64))
        nvlog("ws174 copies=%llu predicted=%llu placed=%llu size=%ux%u row=%u hit=%d",
              eligible,predicted,placed,shape.w,shape.h,shape.row,(int)t->_wsPlaced);
    return rc;
}

// Count direct draws with a live, declared fragment image slot. This is
// encoding evidence, not a GPU fetch counter. Scalar tokens do not retain views.
static inline void nvmtl_ws_drew(NVMTLRenderCommandEncoder *e)
{
    NVMTLCommandBuffer *cb=e->_cb;
    if (!e->_ps || !cb || cb->_c.nobind) return;
    uint32_t mask=e->_wsMask & ~e->_selfTex & (e->_wsDirect | e->_wsTable);
    for (uint32_t m=mask; m; m&=m-1) {
        unsigned i=__builtin_ctz(m);
        if (!nvmtl_ws_slot_matches(&cb->_c,i,e->_wsViews[i],!(e->_wsDirect & (1u<<i))))
            mask&=~(1u<<i);
    }
    if (!mask) return;
    static _Atomic unsigned reported;
    if ((mask & e->_wsTable) && !atomic_load_explicit(&reported,memory_order_relaxed) &&
        !atomic_exchange_explicit(&reported,1,memory_order_relaxed))
        nvlog("ws174 matched bindless fragment mask=%#x",mask & e->_wsTable);
    os_unfair_lock_lock(&wsHistoryLock);
    if (!cb->_wsNumber) cb->_wsNumber=++wsCBNumber;
    uint64_t now=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000000;
    int report=0,firstCached=0;
    while (mask) {
        unsigned i=__builtin_ctz(mask);
        mask&=mask-1;
        WSTrace *tr=wsHistory.entries+e->_wsTokens[i]%WSHistorySize;
        if (tr->token!=e->_wsTokens[i] || cb->_wsNumber<=tr->lastCB) continue;
        if (ws_note(&wsHistory,e->_wsTokens[i],e->_wsSeeds[i],cb->_wsNumber,now)) {
            ++wsReused;
            int hit=(e->_wsHits>>i)&1;
            wsReusedPlaced+=hit;
            if (hit) {
                ++wsStats.reused;
                firstCached|=!wsStats.hotHits && ((e->_wsCached>>i)&1u);
                wsStats.hotHits+=(e->_wsCached>>i)&1u;
            }
            report|=wsReused<=5 || (hit && wsReusedPlaced<=5) || !(wsReused%128);
        }
        ws_learn(e->_wsTokens[i],now,(e->_wsHits>>i)&1u,(e->_wsCached>>i)&1u);
    }
    uint64_t reused=wsReused, yes=wsReusedPlaced;
    os_unfair_lock_unlock(&wsHistoryLock);
    if (firstCached) nvlog("ws174 cache first reuse window uptime_ms=%llu",now);
    if (report) nvlog("ws174 reuse_windows=%llu placed_windows=%llu",reused,yes);
}
