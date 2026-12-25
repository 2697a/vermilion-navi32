/* SPDX-License-Identifier: MIT
 * Stand-in for the unbundled DRM header, only for the mocked marshaller test.
 * Vulkan, DRM and the CS path are not exercised. */
#ifndef TEST_AMDGPU_DRM_H
#define TEST_AMDGPU_DRM_H
#include "navi48_native_abi.h"
#define drm_amdgpu_gem_create_in n48n_gem_create_in
#define drm_amdgpu_gem_va n48n_gem_va
#define drm_amdgpu_cs_chunk_ib n48n_cs_ib
union drm_amdgpu_ctx { struct n48n_ctx data; };
struct drm_amdgpu_cs_chunk { uint32_t chunk_id, length_dw; uint64_t chunk_data; };
struct drm_amdgpu_cs_chunk_sem { uint32_t handle; };
struct drm_amdgpu_cs_chunk_syncobj { uint32_t handle, flags; uint64_t point; };
struct drm_amdgpu_cs_chunk_fence { uint32_t handle, offset; };
#define AMDGPU_VA_OP_MAP N48N_VA_OP_MAP
#define AMDGPU_VA_OP_UNMAP N48N_VA_OP_UNMAP
#define AMDGPU_VM_PAGE_EXECUTABLE N48N_VM_PAGE_EXECUTABLE
#define AMDGPU_VM_MTYPE_UC N48N_VM_MTYPE_UC
#define AMDGPU_VM_PAGE_PRT N48N_VM_PAGE_PRT
#define AMDGPU_CTX_OP_ALLOC_CTX N48N_CTX_OP_ALLOC
#define AMDGPU_CTX_OP_FREE_CTX N48N_CTX_OP_FREE
#define AMDGPU_CTX_OP_QUERY_STATE2 N48N_CTX_OP_QUERY_STATE2
#define AMDGPU_IB_FLAG_CE N48N_IB_FLAG_CE
#define AMDGPU_IB_FLAG_PREAMBLE N48N_IB_FLAG_PREAMBLE
#define AMDGPU_IB_FLAG_TC_WB_NOT_INVALIDATE N48N_IB_FLAG_TC_WB_NOT_INVALIDATE
#define AMDGPU_IB_FLAG_EMIT_MEM_SYNC N48N_IB_FLAG_EMIT_MEM_SYNC
#define AMDGPU_IB_FLAGS_SECURE N48N_IB_FLAG_SECURE
#define AMDGPU_GEM_DOMAIN_GTT 2
#define AMDGPU_GEM_DOMAIN_VRAM 4
#define AMDGPU_GEM_CREATE_NO_CPU_ACCESS 2
#define AMDGPU_GEM_CREATE_CP_MQD_GFX9 N48N_GEM_CP_MQD_GFX9
#define AMDGPU_GEM_CREATE_ENCRYPTED N48N_GEM_ENCRYPTED
#define AMDGPU_GEM_CREATE_PREEMPTIBLE N48N_GEM_PREEMPTIBLE
enum {
   AMDGPU_CHUNK_ID_IB = 1, AMDGPU_CHUNK_ID_FENCE, AMDGPU_CHUNK_ID_BO_HANDLES,
   AMDGPU_CHUNK_ID_SCHEDULED_DEPENDENCIES, AMDGPU_CHUNK_ID_DEPENDENCIES,
   AMDGPU_CHUNK_ID_SYNCOBJ_IN, AMDGPU_CHUNK_ID_SYNCOBJ_OUT, AMDGPU_CHUNK_ID_SYNCOBJ_TIMELINE_WAIT,
   AMDGPU_CHUNK_ID_SYNCOBJ_TIMELINE_SIGNAL, AMDGPU_CHUNK_ID_CP_GFX_SHADOW
};
#endif
