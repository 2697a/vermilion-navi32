// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Vermilion contributors
//
// surfprobe: does an existing IOSurface's plane(s) become a zero-copy GPU texture? The Metal plugin decides that per
// plane in NVMTLDevice.m nvmtl_surface_image_create: multi-plane surfaces take the host-import branch only with
// NVMTL_SURFACE_HOST_PLANES=1, and a refused import (precondition, vkAllocateMemory) or a refused alias
// (nvmtl_vk_image_create_buffer_alias) drops the plane to a private image that is re-uploaded by the CPU at each new
// seed. The private-image log prints IOSurfaceGetBytesPerRow() (the SURFACE row), so a logged "row 12788" does not say
// what the plane rows are - this tool reads the plane geometry and then repeats, against the live device and from this
// process, the exact checks the plugin makes:
//
//   surface <id> [--tex plane:WxH:bpp]... [--no-vk] [--driver path]
//   --scan [N]     list the surfaces IOSurfaceLookup can see, ids 1..N (default 1024): geometry, one line each for
//                  candidates (plane count > 1 or width >= 1000); the video wallpaper surface's id can move across
//                  boots, so scan for it before probing it
//
// 1. IOSurfaceLookup(id): plane count, per plane width/height/bytesPerRow/base offset, allocation size, fourcc, seed,
//    and the surface-level bytesPerRow the plugin's private-image line prints.
// 2. Per plane (default: the plane's own dimensions; a guessed texel size from the fourcc, overridable with --tex):
//    - the plugin's multi-plane precondition (NVMTLDevice.m:1041) sub-check by sub-check;
//    - the host import of the surface's allocation (span = alloc rounded up to minImportedHostPointerAlignment),
//      the same calls as nvmtl_vk_buffer_import_host;
//    - the alias: nvmtl_vk_image_create_buffer_alias' checks (row fits w texels, row on the probed linear pitch
//      alignment, image within the imported span), vkCreateImage with DRM_FORMAT_MOD_LINEAR at {offset 0, rowPitch},
//      then vkBindImageMemory2 at the plane's offset - the exact road to a zero-copy texture.
//
// Read-only: no queue work, no writes to the surface's pages; imports are freed on exit. It talks to RADV through the
// same ICD the plugin uses. Exit: 0 done (read the verdict), 1 no Vulkan driver/device, 2 no such IOSurface, 64 usage.

#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan.h>
#include <IOSurface/IOSurface.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_DRIVER "/Library/GPUBundles/nvmtl/libvulkan_radeon.dylib"

static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkGetDeviceProcAddr gdpa;
#define F(name) static PFN_##name name;
F(vkCreateInstance) F(vkEnumeratePhysicalDevices) F(vkGetPhysicalDeviceProperties) F(vkGetPhysicalDeviceProperties2)
F(vkGetPhysicalDeviceMemoryProperties) F(vkGetPhysicalDeviceFormatProperties) F(vkEnumerateDeviceExtensionProperties)
F(vkCreateDevice) F(vkDestroyDevice) F(vkGetDeviceProcAddr) F(vkCreateImage) F(vkDestroyImage) F(vkGetImageMemoryRequirements)
F(vkCreateImageView) F(vkDestroyImageView) F(vkCreateBuffer) F(vkDestroyBuffer) F(vkGetBufferMemoryRequirements)
F(vkAllocateMemory) F(vkFreeMemory) F(vkBindBufferMemory) F(vkBindImageMemory) F(vkGetMemoryHostPointerPropertiesEXT)
F(vkGetImageSubresourceLayout) F(vkDestroyInstance)
#undef F

struct vkc {
    VkInstance inst;
    VkPhysicalDevice pd;
    VkDevice dev;
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceMemoryProperties memp;
    int hostimp;    /* VK_EXT_external_memory_host enabled */
    int linmod;     /* VK_EXT_image_drm_format_modifier enabled (the plugin's g_linmod) */
    size_t halign;  /* minImportedHostPointerAlignment */
};

static void fourcc_str(uint32_t f, char out[5])
{
    out[0] = (char)(f >> 24); out[1] = (char)(f >> 16); out[2] = (char)(f >> 8); out[3] = (char)f; out[4] = 0;
    for (int i = 0; i < 4; i++) if (out[i] < 32 || out[i] > 126) out[i] = '?';
}

/* the plugin's memtype(): a host-visible type that is not DEVICE_LOCAL if there is one, else any matching type */
static int memtype_of(const struct vkc *v, uint32_t bits, VkMemoryPropertyFlags want)
{
    if (want & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
        for (uint32_t i = 0; i < v->memp.memoryTypeCount; i++)
            if ((bits & (1u << i)) && (v->memp.memoryTypes[i].propertyFlags & want) == want
                && !(v->memp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) return (int)i;
    for (uint32_t i = 0; i < v->memp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (v->memp.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

static int vk_setup(struct vkc *v, const char *drv)
{
    void *lib = dlopen(drv, RTLD_NOW | RTLD_LOCAL);
    if (!lib) { fprintf(stderr, "no Vulkan driver: %s\n", dlerror()); return -1; }
    gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    if (!gipa) gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
    if (!gipa) { fprintf(stderr, "no Vulkan driver: %s has no GetInstanceProcAddr\n", drv); return -1; }
    vkCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    if (!vkCreateInstance) { fprintf(stderr, "no vkCreateInstance\n"); return -1; }
    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "surfprobe", 1, NULL, 0, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &ai, 0, NULL, 0, NULL };
    if (vkCreateInstance(&ici, NULL, &v->inst) != VK_SUCCESS) { fprintf(stderr, "vkCreateInstance failed\n"); return -1; }
#define I(name) name = (PFN_##name)gipa(v->inst, #name); if (!name) { fprintf(stderr, "missing %s\n", #name); return -1; }
    I(vkEnumeratePhysicalDevices) I(vkGetPhysicalDeviceProperties) I(vkGetPhysicalDeviceProperties2)
    I(vkGetPhysicalDeviceMemoryProperties) I(vkGetPhysicalDeviceFormatProperties) I(vkEnumerateDeviceExtensionProperties)
    I(vkCreateDevice) I(vkDestroyDevice) I(vkGetDeviceProcAddr) I(vkGetImageSubresourceLayout) I(vkDestroyInstance)
#undef I

    uint32_t np = 8; VkPhysicalDevice pds[8];
    if (vkEnumeratePhysicalDevices(v->inst, &np, pds) != VK_SUCCESS) { fprintf(stderr, "no Vulkan devices\n"); return -1; }
    v->pd = np ? pds[0] : VK_NULL_HANDLE;
    for (uint32_t i = 0; i < np; i++) {   /* the discrete AMD GPU, as vkbench picks it */
        vkGetPhysicalDeviceProperties(pds[i], &v->props);
        if (v->props.vendorID == 0x1002 && v->props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { v->pd = pds[i]; break; }
    }
    if (!v->pd) { fprintf(stderr, "no Vulkan device\n"); return -1; }
    vkGetPhysicalDeviceProperties(v->pd, &v->props);
    vkGetPhysicalDeviceMemoryProperties(v->pd, &v->memp);

    uint32_t ne = 64; VkExtensionProperties exts[64];
    if (vkEnumerateDeviceExtensionProperties(v->pd, NULL, &ne, exts) != VK_SUCCESS) ne = 0;
    int have_host = 0, have_lin = 0;
    for (uint32_t i = 0; i < ne; i++) {
        if (!strcmp(exts[i].extensionName, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME)) have_host = 1;
        if (!strcmp(exts[i].extensionName, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME)) have_lin = 1;
    }
    const char *en[2]; uint32_t nen = 0;
    if (have_host) en[nen++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    if (have_lin) en[nen++] = VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME;

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, nen, en, NULL };
    if (vkCreateDevice(v->pd, &dci, NULL, &v->dev) != VK_SUCCESS) { fprintf(stderr, "vkCreateDevice failed\n"); return -1; }
    gdpa = (PFN_vkGetDeviceProcAddr)gipa(v->inst, "vkGetDeviceProcAddr");
#define D(name) name = (PFN_##name)gdpa(v->dev, #name);
    D(vkCreateImage) D(vkDestroyImage) D(vkGetImageMemoryRequirements) D(vkCreateImageView) D(vkDestroyImageView)
    D(vkCreateBuffer) D(vkDestroyBuffer) D(vkGetBufferMemoryRequirements) D(vkAllocateMemory) D(vkFreeMemory)
    D(vkBindBufferMemory) D(vkBindImageMemory)
#undef D
    v->linmod = have_lin;
    if (have_host && (vkGetMemoryHostPointerPropertiesEXT = (PFN_vkGetMemoryHostPointerPropertiesEXT)
                      gdpa(v->dev, "vkGetMemoryHostPointerPropertiesEXT"))) {
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT, NULL, 0 };
        VkPhysicalDeviceProperties2 p2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &hp };
        vkGetPhysicalDeviceProperties2(v->pd, &p2);
        v->halign = (size_t)hp.minImportedHostPointerAlignment;
        if (v->halign && !(v->halign & (v->halign - 1))) v->hostimp = 1;
    }
    return 0;
}

/* nvmtl_pitch_align.c nvmtl_pitch_probe_one: an explicit DRM-linear 1-row image at this pitch, does the device take it? */
static const VkFormat slot_fmt[5] = { VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_B8G8R8A8_UNORM,
                                      VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R32G32B32A32_UINT };
static int pitch_slot(uint32_t bpp)
{
    switch (bpp) { case 1: return 0; case 2: return 1; case 4: return 2; case 8: return 3; case 16: return 4; default: return -1; }
}
static int pitch_accept(const struct vkc *v, uint32_t bpp, uint32_t pitch)
{
    const int s = pitch_slot(bpp);
    if (s < 0) return 0;
    VkSubresourceLayout pl = { 0, 0, (VkDeviceSize)pitch, 0, 0 };
    VkImageDrmFormatModifierExplicitCreateInfoEXT eci = { VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT, NULL,
        0, 1, &pl };
    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &eci, 0, VK_IMAGE_TYPE_2D, slot_fmt[s], { 32 / bpp, 1, 1 },
        1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_PREINITIALIZED };
    VkImage img = VK_NULL_HANDLE;
    if (vkCreateImage(v->dev, &ici, NULL, &img) != VK_SUCCESS) return 0;
    vkDestroyImage(v->dev, img, NULL);
    return 1;
}
static uint32_t pitch_align(const struct vkc *v, uint32_t bpp)
{
    if (pitch_slot(bpp) < 0) return 32;
    for (uint32_t p = 32; p <= 4096; p <<= 1)
        if (pitch_accept(v, bpp, p)) return pitch_accept(v, bpp, 3 * p) ? p : 32;
    return 32;
}

struct imp { VkBuffer buf; VkDeviceMemory mem; size_t size; int mt; };

/* nvmtl_vk_buffer_import_host: the caller's pages as device memory (one allocation, whole span) */
static int import_host(struct vkc *v, void *ptr, size_t size, struct imp *o)
{
    memset(o, 0, sizeof *o);
    if (!v->hostimp) { printf("  import: VK_EXT_external_memory_host is not available on this device\n"); return -1; }
    if (!ptr || !size) { printf("  import: no base address or no allocation\n"); return -1; }
    if (((uintptr_t)ptr & (v->halign - 1)) || (size & (v->halign - 1))) {
        printf("  import: ptr %p / size %zu not both a multiple of %zu\n", ptr, size, v->halign); return -1; }
    VkMemoryHostPointerPropertiesEXT mhp = { VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT, NULL, 0 };
    VkResult pr = vkGetMemoryHostPointerPropertiesEXT(v->dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, ptr, &mhp);
    if (pr != VK_SUCCESS || !mhp.memoryTypeBits) { printf("  import: no importable memory type (VkResult %d)\n", (int)pr); return -1; }
    VkExternalMemoryBufferCreateInfo emb = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL,
                                             VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT };
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &emb, 0, size,
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    if (vkCreateBuffer(v->dev, &bci, NULL, &o->buf) != VK_SUCCESS) { printf("  import: vkCreateBuffer refused\n"); return -1; }
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(v->dev, o->buf, &mr);
    int mt = memtype_of(v, mr.memoryTypeBits & mhp.memoryTypeBits,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mt < 0) { printf("  import: no host-visible, coherent, importable memory type\n");
                  vkDestroyBuffer(v->dev, o->buf, NULL); o->buf = VK_NULL_HANDLE; return -1; }
    VkMemoryAllocateFlagsInfo mafi = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, NULL, VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, 0 };
    VkImportMemoryHostPointerInfoEXT imp = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, &mafi,
                                             VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, ptr };
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, size, (uint32_t)mt };
    VkResult ar = vkAllocateMemory(v->dev, &mai, NULL, &o->mem);
    if (ar != VK_SUCCESS) { printf("  import: vkAllocateMemory refused (%d)\n", (int)ar);
                            vkDestroyBuffer(v->dev, o->buf, NULL); o->buf = VK_NULL_HANDLE; return -1; }
    if (vkBindBufferMemory(v->dev, o->buf, o->mem, 0) != VK_SUCCESS) {
        printf("  import: vkBindBufferMemory refused\n");
        vkFreeMemory(v->dev, o->mem, NULL); vkDestroyBuffer(v->dev, o->buf, NULL); memset(o, 0, sizeof *o); return -1; }
    o->size = size; o->mt = mt;
    printf("  import: ok, %zu bytes at %p, memory type %d\n", size, ptr, mt);
    return 0;
}

/* nvmtl_vk_image_create_buffer_alias, its checks and its bind, without the plugin's lifetime machinery */
static int alias_attempt(struct vkc *v, uint32_t w, uint32_t h, VkFormat fmt, uint32_t bpp, const struct imp *b,
                         size_t offset, size_t row, const char *tag)
{
    if (row < (size_t)w * bpp || row > UINT32_MAX || row % bpp) {
        printf("  alias[%s]: bytesPerRow %zu cannot hold %u texels of %u B\n", tag, row, w, bpp); return -1; }
    if (v->linmod) {
        const uint32_t al = pitch_align(v, bpp);
        if (row % al) { printf("  alias[%s]: bytesPerRow %zu is not a multiple of the %u B linear pitch alignment\n", tag, row, al); return -1; }
    }
    if (offset > b->size || row * (h - 1) + (size_t)w * bpp > b->size - offset) {
        printf("  alias[%s]: %ux%u at +%zu pitch %zu overruns the %zu-byte import\n", tag, w, h, offset, row, b->size); return -1; }
    VkFormatProperties fp; memset(&fp, 0, sizeof fp);
    vkGetPhysicalDeviceFormatProperties(v->pd, fmt, &fp);
    if (!(fp.linearTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) {
        printf("  alias[%s]: VkFormat %d cannot be sampled LINEAR (features 0x%x)\n", tag, (int)fmt, (unsigned)fp.linearTilingFeatures); return -1; }
    VkImage img = VK_NULL_HANDLE;
    if (v->linmod) {
        VkSubresourceLayout pl = { 0, 0, (VkDeviceSize)row, 0, 0 };
        VkImageDrmFormatModifierExplicitCreateInfoEXT eci = { VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT, NULL,
            0, 1, &pl };
        VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &eci, 0, VK_IMAGE_TYPE_2D, fmt, { w, h, 1 }, 1, 1,
            VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_PREINITIALIZED };
        VkResult r = vkCreateImage(v->dev, &ici, NULL, &img);
        if (r != VK_SUCCESS) { printf("  alias[%s]: vkCreateImage(DRM linear) refused (%d)\n", tag, (int)r); return -1; }
    } else {
        VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, fmt, { w, h, 1 }, 1, 1,
            VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_LINEAR,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_PREINITIALIZED };
        if (vkCreateImage(v->dev, &ici, NULL, &img) != VK_SUCCESS) { printf("  alias[%s]: vkCreateImage(LINEAR) refused\n", tag); return -1; }
        VkImageSubresource sr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 }; VkSubresourceLayout got; memset(&got, 0, sizeof got);
        vkGetImageSubresourceLayout(v->dev, img, &sr, &got);
        if (got.rowPitch != row || got.offset) {
            printf("  alias[%s]: LINEAR tiling picked pitch %llu offset %llu, the plane's is %zu - refused\n", tag,
                   (unsigned long long)got.rowPitch, (unsigned long long)got.offset, row);
            vkDestroyImage(v->dev, img, NULL); return -1; }
    }
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(v->dev, img, &mr);
    const uint32_t need = 1u << b->mt;
    if ((mr.memoryTypeBits & need) != need || (mr.alignment && offset % mr.alignment)) {
        printf("  alias[%s]: refused on %s - image types 0x%x need 0x%x, bind at %zu vs alignment %llu\n", tag,
               (mr.memoryTypeBits & need) != need ? "memory types" : "alignment", mr.memoryTypeBits, need, offset,
               (unsigned long long)mr.alignment);
        vkDestroyImage(v->dev, img, NULL); return -1;
    }
    if (mr.size > b->size - offset)
        printf("  alias[%s]: note: image size %llu runs %llu B past the import tail (never addressed)\n", tag,
               (unsigned long long)mr.size, (unsigned long long)(mr.size - (b->size - offset)));
    if (vkBindImageMemory(v->dev, img, b->mem, offset) != VK_SUCCESS) {
        printf("  alias[%s]: vkBindImageMemory refused\n", tag); vkDestroyImage(v->dev, img, NULL); return -1; }
    VkComponentMapping swz = { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                               VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY };
    VkImageViewCreateInfo vci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img, VK_IMAGE_VIEW_TYPE_2D, fmt, swz,
                                  { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(v->dev, &vci, NULL, &view) != VK_SUCCESS) {
        printf("  alias[%s]: vkCreateImageView refused\n", tag); vkDestroyImage(v->dev, img, NULL); return -1; }
    printf("  alias[%s]: ok - image %ux%u %s pitch %zu bound at +%zu (align %llu, size %llu)\n", tag, w, h,
           v->linmod ? "DRM linear" : "LINEAR", row, offset, (unsigned long long)mr.alignment, (unsigned long long)mr.size);
    vkDestroyImageView(v->dev, view, NULL);
    vkDestroyImage(v->dev, img, NULL);
    return 0;
}

struct tex { uint32_t w, h, bpp; VkFormat fmt; int set; };

/* the plugin's VkFormat for a plane texture; biplanar 8-bit: R8 + R8G8, 10-bit: R16 + R16G16, single-plane packs: BGRA8 */
static VkFormat fmt_for(uint32_t bpp, uint32_t plane)
{
    if (bpp == 1) return VK_FORMAT_R8_UNORM;
    if (bpp == 2) return plane ? VK_FORMAT_R8G8_UNORM : VK_FORMAT_R16_UNORM;
    if (bpp == 4) return plane ? VK_FORMAT_R16G16_UNORM : VK_FORMAT_B8G8R8A8_UNORM;
    if (bpp == 8) return VK_FORMAT_R16G16B16A16_UNORM;
    if (bpp == 16) return VK_FORMAT_R32G32B32A32_UINT;
    return VK_FORMAT_UNDEFINED;
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: surfprobe <surfaceID> [--tex plane:WxH:bpp]... [--no-vk] [--driver path]\n"
                                    "       surfprobe --scan [N]\n"); return 64; }
    if (!strcmp(argv[1], "--scan")) {
        uint32_t n = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 1024, found = 0, cand = 0;
        for (uint32_t i = 1; i <= n; i++) {
            IOSurfaceRef s = IOSurfaceLookup(i);
            if (!s) continue;
            found++;
            uint32_t pc = IOSurfaceGetPlaneCount(s); if (!pc) pc = 1;
            if (pc > 1 || IOSurfaceGetWidth(s) >= 1000) {
                char fc[5]; fourcc_str(IOSurfaceGetPixelFormat(s), fc);
                printf("surface %u: %zux%zu, %u plane(s), fourcc '%s', alloc %zu, row %zu, seed %u\n", i,
                       IOSurfaceGetWidth(s), IOSurfaceGetHeight(s), pc, fc, IOSurfaceGetAllocSize(s),
                       IOSurfaceGetBytesPerRow(s), IOSurfaceGetSeed(s));
                cand++;
            }
            CFRelease(s);
        }
        printf("== %u of ids 1..%u looked up, %u candidate surface(s)\n", found, n, cand);
        return 0;
    }
    uint32_t id = (uint32_t)strtoul(argv[1], NULL, 0);
    struct tex ov[8]; int nov = 0; int no_vk = 0; const char *drv = getenv("SURFPROBE_DRIVER");
    if (!drv || !*drv) drv = DEFAULT_DRIVER;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--no-vk")) no_vk = 1;
        else if (!strcmp(argv[i], "--driver") && i + 1 < argc) drv = argv[++i];
        else if (!strcmp(argv[i], "--tex") && i + 1 < argc && nov < 8) {
            unsigned p, w, h, b;
            if (sscanf(argv[++i], "%u:%ux%u:%u", &p, &w, &h, &b) == 4) { ov[nov].w = w; ov[nov].h = h; ov[nov].bpp = b; ov[nov].fmt = VK_FORMAT_UNDEFINED; ov[nov].set = (int)p; nov++; }
        } else { fprintf(stderr, "surfprobe: unknown argument %s\n", argv[i]); return 64; }
    }

    IOSurfaceRef surf = IOSurfaceLookup(id);
    if (!surf) {
        fprintf(stderr, "surfprobe: no IOSurface with ID %u (the ID is not global now, or the surface is gone)\n", id);
        return 2;
    }
    uint32_t pc = IOSurfaceGetPlaneCount(surf);
    if (!pc) pc = 1;
    char fc[5]; fourcc_str(IOSurfaceGetPixelFormat(surf), fc);
    uint8_t *base = (uint8_t *)IOSurfaceGetBaseAddress(surf);
    const size_t alloc = IOSurfaceGetAllocSize(surf);
    printf("surface %u: %zux%zu, %u plane(s), fourcc '%s' (0x%08x), alloc %zu, seed %u\n",
           id, IOSurfaceGetWidth(surf), IOSurfaceGetHeight(surf), pc, fc, IOSurfaceGetPixelFormat(surf), alloc, IOSurfaceGetSeed(surf));
    printf("  surface-level bytesPerRow %zu (the plugin's private-image line prints this one), base %p\n",
           IOSurfaceGetBytesPerRow(surf), (void *)base);
    for (uint32_t p = 0; p < pc; p++) {
        uint8_t *pb = (uint8_t *)IOSurfaceGetBaseAddressOfPlane(surf, p);
        printf("  plane %u: %zux%zu, row %zu, offset +%zu\n", p, IOSurfaceGetWidthOfPlane(surf, p),
               IOSurfaceGetHeightOfPlane(surf, p), IOSurfaceGetBytesPerRowOfPlane(surf, p),
               base && pb >= base ? (size_t)(pb - base) : (size_t)-1);
    }

    if (no_vk) { CFRelease(surf); return 0; }

    struct vkc v; memset(&v, 0, sizeof v);
    if (vk_setup(&v, drv)) { CFRelease(surf); return 1; }
    printf("device: %s (vendor 0x%04x, api %u.%u.%u)\n", v.props.deviceName, v.props.vendorID,
           VK_API_VERSION_MAJOR(v.props.apiVersion), VK_API_VERSION_MINOR(v.props.apiVersion), VK_API_VERSION_PATCH(v.props.apiVersion));
    printf("  VK_EXT_external_memory_host %s, VK_EXT_image_drm_format_modifier %s, minImportedHostPointerAlignment %zu\n",
           v.hostimp ? "yes" : "no", v.linmod ? "yes" : "no", v.halign);

    const size_t al = v.halign;
    const size_t span = al ? (alloc + al - 1) & ~(al - 1) : 0;
    int import_state = 0;   /* 0 untried, 1 ok, 2 failed */
    struct imp hb; memset(&hb, 0, sizeof hb);
    int alias_ok[8] = { 0 };

    for (uint32_t p = 0; p < pc; p++) {
        uint32_t w = IOSurfaceGetWidthOfPlane(surf, p), h = IOSurfaceGetHeightOfPlane(surf, p);
        uint32_t bpp = pc == 1 ? 4 : p == 0 ? 1 : 2;   /* 8-bit biplanar: R8 + RG8; 10-bit ('xf20': 2 + 4); overridable */
        if (!strncmp(fc, "xf2", 3)) bpp = pc == 1 ? 4 : p == 0 ? 2 : 4;
        for (int k = 0; k < nov; k++) if (ov[k].set == (int)p) { w = ov[k].w; h = ov[k].h; bpp = ov[k].bpp; }
        VkFormat fmt = fmt_for(bpp, p);
        const size_t row = IOSurfaceGetBytesPerRowOfPlane(surf, p), sh = IOSurfaceGetHeightOfPlane(surf, p);
        uint8_t *pb = (uint8_t *)IOSurfaceGetBaseAddressOfPlane(surf, p);
        const size_t poff = base && pb >= base ? (size_t)(pb - base) : (size_t)-1, need = (size_t)w * bpp;
        printf("plane %u as texture: %ux%u, %u B/texel, %s\n", p, w, h, bpp, fmt == VK_FORMAT_UNDEFINED ? "no VkFormat for that texel size" : "guessed from the fourcc");

        int pre = base && al && !((uintptr_t)base & (al - 1)) && alloc && poff < alloc && need <= row && h <= sh
                  && row % 32 == 0 && poff + row * (h - 1) + need <= alloc;
        printf("  precondition (NVMTLDevice.m:1041): base %s, base%zu=0 %s, alloc %s, poff<alloc %s, w*bpp<=row %s, h<=planeH %s, row%%32=0 %s, last-row fit %s -> %s\n",
               base ? "ok" : "NULL", al, base && !((uintptr_t)base & (al - 1)) ? "yes" : "NO", alloc ? "ok" : "0",
               poff < alloc ? "yes" : "NO", need <= row ? "yes" : "NO", h <= sh ? "yes" : "NO", row % 32 == 0 ? "yes" : "NO",
               poff + row * (h - 1) + need <= alloc ? "yes" : "NO", pre ? "PASS" : "FAIL");
        if (!pre) { printf("  verdict plane %u: CPU upload stays (precondition fails before any import)\n", p); continue; }

        if (import_state == 0) import_state = import_host(&v, base, span, &hb) ? 2 : 1;
        if (import_state == 2) { printf("  verdict plane %u: CPU upload stays (the host import was refused)\n", p); continue; }
        if (import_state == 1 && hb.mem == VK_NULL_HANDLE) { printf("  verdict plane %u: CPU upload stays (no imported span)\n", p); continue; }
        if (fmt == VK_FORMAT_UNDEFINED) { printf("  verdict plane %u: unknown texel size, alias not tried (use --tex)\n", p); continue; }

        if (alias_attempt(&v, w, h, fmt, bpp, &hb, poff, row, "alias")) {
            printf("  verdict plane %u: IMPORT OK, ALIAS REFUSED -> an in-command-buffer GPU copy into a private image is possible (the L1 path)\n", p);
        } else {
            alias_ok[p] = 1;
            printf("  verdict plane %u: ALIAS OK - zero-copy host import (what NVMTL_SURFACE_HOST_PLANES=1 wants)\n", p);
        }
    }

    int all_alias = 1, any_alias = 0;
    for (uint32_t p = 0; p < pc; p++) { all_alias &= alias_ok[p]; any_alias |= alias_ok[p]; }
    printf("== conclusion: %s\n", pc == 0 ? "no planes" :
           all_alias ? "every plane aliases - L0 (NVMTL_SURFACE_HOST_PLANES=1) gives the zero-copy path" :
           any_alias ? "some planes alias, some do not - L0 covers part; L1 finishes the rest" :
           "no plane aliases - the private image is needed; the GPU copy (L1 planeHost) would still replace the CPU upload");

    if (hb.mem) { vkFreeMemory(v.dev, hb.mem, NULL); vkDestroyBuffer(v.dev, hb.buf, NULL); }
    vkDestroyDevice(v.dev, NULL);
    vkDestroyInstance(v.inst, NULL);
    CFRelease(surf);
    return 0;
}
