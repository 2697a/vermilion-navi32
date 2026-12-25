// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#if NVMTL_WS_TRANSFER
#import <Foundation/Foundation.h>
#include "NVMTLWSSerial.h"
@class NVMTLRenderCommandEncoder,NVMTLBuffer,NVMTLWSDelivery,NVMTLWSOwner;
@class NVMTLTexture,NVMTLCommandBuffer,NVMTLRenderPipelineState;
__attribute__((visibility("hidden")))
int n34_resolve(NVMTLCommandBuffer *cb,NVMTLTexture *r,N27Version expected,N27Version *out);
__attribute__((visibility("hidden")))
uint64_t n34_pipeline(NVMTLRenderPipelineState *ps,unsigned slot);
#define NVMTL_WS_AUTHORITY 1
// The authoritative producer supplies independent version stamps and must
// retain this shared owner for the whole lifetime of its registered surfaces.
// Use a fresh command context to verify a completed writer's new contents.
__attribute__((visibility("hidden")))
NVMTLWSOwner *n34_open(void);
__attribute__((visibility("hidden")))
int n34_register(NVMTLWSOwner *o,NVMTLCommandBuffer *cb,NVMTLTexture *r,N27Version v);
__attribute__((visibility("hidden")))
uint64_t n34_begin_write(NVMTLWSOwner *o,NVMTLCommandBuffer *cb,NVMTLTexture *r,N27Version v);
__attribute__((visibility("hidden")))
int n34_end_write(NVMTLWSOwner *o,NVMTLCommandBuffer *cb,NVMTLTexture *r,uint64_t ticket,N27Version v);
__attribute__((visibility("hidden")))
int n34_acquire(NVMTLWSOwner *o,NVMTLRenderCommandEncoder *e,N29Display d,N27Version old);
__attribute__((visibility("hidden")))
int n34_cancel(NVMTLWSOwner *o,N29Display d);
__attribute__((visibility("hidden")))
int n34_publish(NVMTLWSOwner *o,NVMTLCommandBuffer *cb,NVMTLTexture *r,N29Display d,N27Version old,N27Version v);
#include "NVMTLWSShared.h"
@class NVMTLWSRun;
// Bind a fresh owner once, before registering any surfaces. The coordinator
// must distribute the same fixed-size anonymous backing to every participant.
__attribute__((visibility("hidden")))
int n35_connect(NVMTLWSOwner *o,int fd,uint64_t session);
__attribute__((visibility("hidden")))
NVMTLWSRun *n35_deliver(NVMTLWSOwner *o,NVMTLRenderCommandEncoder *e,N30Scene scene,
 NSData *message,NSArray *states,NSArray *textures,NVMTLBuffer *index);
__attribute__((visibility("hidden")))
int n35_publish(NVMTLWSRun *run,NVMTLCommandBuffer *fresh,NVMTLTexture *dst,N27Version next);
#include "NVMTLWSAhead.h"
// All participants use the same coordinator-issued anonymous mapping.
// Failure requires discarding the dedicated unsubmitted command buffer.
__attribute__((visibility("hidden")))
int n36_connect(NVMTLWSOwner *owner,int fd,uint64_t session);
__attribute__((visibility("hidden")))
NVMTLWSRun *n36_deliver(NVMTLWSOwner *owner,NVMTLRenderCommandEncoder *encoder,N30Scene scene,
 N36Key expected,NSArray *states,NSArray *textures,NVMTLBuffer *index);
__attribute__((visibility("hidden")))
int n36_publish(NVMTLWSRun *run,NVMTLCommandBuffer *fresh,NVMTLTexture *dst,N27Version *published);
// Plugin-internal API for a trusted, in-process compositor. The owner
// controls all writes and supplies a separate display mapping and lease.
// Read the fresh pass identity before the first draw. This is not a lease.
__attribute__((visibility("hidden")))
int n33_target(NVMTLRenderCommandEncoder *e,N27Target *out);
// The owner provides immutable objects through retirement. All value arrays
// can be released on return. Parallel mutation during packing is forbidden.
__attribute__((visibility("hidden")))
NVMTLWSDelivery *n33_pack(NVMTLWSOwner *owner,N30Scene scene,
 const N30Layout *layers,NSUInteger nl,const N30Quad *cmd,NSUInteger nc,
 const N31Triangles *geometry,NSUInteger ng,NSArray *pipelines,NSArray *inputs,
 NVMTLBuffer *index);
// Exclusive buffer only. A successful return includes endEncoding.
// On failure abandon the entire buffer, including any encoded prefix.
__attribute__((visibility("hidden")))
int n33_encode(NVMTLRenderCommandEncoder *e,NVMTLWSDelivery *packet);
#endif
