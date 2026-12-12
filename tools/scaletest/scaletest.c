// SPDX-License-Identifier: MIT
// scaletest: host-side cross-check of src/metal-plugin/scan_scale.comp against the accel's CPU exact-3:2 kernel
// (vermilion-accel/accel/nvrm-accel.cpp, nvIopScale3x2: vertical pavgb then horizontal pavgb/pshufb picks, alpha
// forced to 255; pavgb(a,b) = (a+b+1)>>1 per byte). The reference below restates that kernel's semantics in scalar
// C; the shader must match it bit-exactly on every pattern.
//
//   scaletest [spv=src/metal-plugin/scan_scale.spv] [srcW=3840] [srcH=2160] [dstW=2560] [dstH=1440]
//
// SCALETEST_L10R=1: the source is read as packed ARGB2101010 (l10r); the reference narrows every source pixel
// first (the accel CPU copy's formula) and then runs the same pavgb kernel, matching the shader's "narrow, then
// scale" semantics.
//
// Runs on RADV directly, the way the Metal plugin does (libvulkan_radeon.dylib from /Library/GPUBundles/nvmtl).
// Exit: 0 exact match on all patterns, 2 mismatch, 1 no driver/device, 5 Vulkan failure, 64 usage.
#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __APPLE__
#define DEFAULT_DRIVER "/Library/GPUBundles/nvmtl/libvulkan_radeon.dylib"
#else
#define DEFAULT_DRIVER "libvulkan.so.1"
#endif

static PFN_vkGetInstanceProcAddr gipa;
#define F(name) static PFN_##name name;
F(vkCreateInstance) F(vkEnumeratePhysicalDevices) F(vkGetPhysicalDeviceProperties) F(vkGetPhysicalDeviceQueueFamilyProperties)
F(vkGetPhysicalDeviceMemoryProperties) F(vkCreateDevice) F(vkGetDeviceProcAddr) F(vkGetDeviceQueue)
F(vkCreateBuffer) F(vkGetBufferMemoryRequirements) F(vkAllocateMemory) F(vkBindBufferMemory) F(vkMapMemory)
F(vkCreateShaderModule) F(vkCreateDescriptorSetLayout) F(vkCreatePipelineLayout) F(vkCreateComputePipelines)
F(vkCreateDescriptorPool) F(vkAllocateDescriptorSets) F(vkUpdateDescriptorSets) F(vkCreateCommandPool)
F(vkAllocateCommandBuffers) F(vkCreateFence) F(vkBeginCommandBuffer) F(vkEndCommandBuffer) F(vkCmdBindPipeline)
F(vkCmdBindDescriptorSets) F(vkCmdPushConstants) F(vkCmdDispatch) F(vkCmdPipelineBarrier) F(vkQueueSubmit)
F(vkWaitForFences) F(vkResetFences) F(vkResetCommandBuffer) F(vkDeviceWaitIdle) F(vkCmdUpdateBuffer)
#undef F

#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "VK FAILED %d: %s\n", r_, #x); exit(5); } } while (0)

static uint32_t mem_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, VkMemoryPropertyFlags want) {
  for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
    if ((bits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & want) == want) return i;
  return 0;
}

// The CPU kernel, restated (nvrm-accel.cpp nvIopScale3x2, asm body): every average is a per-byte pavgb, i.e.
// (a + b + 1) >> 1, and every output pixel's alpha is forced to 255 (its por mask 0,0,0,0xff x4).
static inline uint32_t pavg32(uint32_t a, uint32_t b) {
  uint32_t r = 0;
  for (int s = 0; s < 32; s += 8) r |= ((((a >> s) & 0xffu) + ((b >> s) & 0xffu) + 1u) >> 1) << s;
  return r;
}
// l10r (ARGB2101010) narrowing, the accel CPU copy's formula (nvrm-accel.cpp, scan_l10r.comp).
static inline uint32_t decode_l10r(uint32_t v) {
  return 0xff000000u | ((v >> 6) & 0xff0000u) | ((v >> 4) & 0xff00u) | ((v >> 2) & 0xffu);
}
static void ref_scale(const uint32_t *s, uint32_t spr, uint32_t *d, uint32_t dpr, uint32_t dw, uint32_t dh) {
  for (uint32_t y = 0; y < dh; y++) {
    const uint32_t yt = y >> 1;
    const int odd_y = (int)(y & 1u);
    const uint32_t *r0 = s + (size_t)yt * 3 * spr + (odd_y ? spr : 0);
    const uint32_t *r1 = s + (size_t)yt * 3 * spr + 2 * spr;
    for (uint32_t x = 0; x < dw; x++) {
      const uint32_t sx = (x >> 1) * 3;
#define VF(col) (odd_y ? pavg32(r0[col], r1[col]) : r0[col])
      const uint32_t v = (x & 1u) ? pavg32(VF(sx + 1), VF(sx + 2)) : VF(sx);
#undef VF
      d[(size_t)y * dpr + x] = v | 0xff000000u;
    }
  }
}

static uint32_t g_seed;
static uint32_t rnd(void) { g_seed = g_seed * 1664525u + 1013904223u; return g_seed; }

static void fill_pattern(uint32_t *s, uint32_t sw, uint32_t sh, int p) {
  g_seed = 0x5ca1ab1eu;
  for (uint32_t y = 0; y < sh; y++)
    for (uint32_t x = 0; x < sw; x++) {
      uint32_t v;
      switch (p) {
        case 0: v = rnd(); break;                                    // uniform random (random alpha too)
        case 1: v = (x * 255u / (sw - 1)) | (((y * 255u / (sh - 1)) & 0xffu) << 8) |
                    (((x + y) & 0xffu) << 16) | 0xff000000u; break;  // gradients
        case 2: v = ((x ^ y) & 1u) ? 0xffffffffu : 0x00000000u; break; // 1px checkerboard, byte extremes
        case 3: {                                                    // rounding edges: bytes around .5 sums
          static const uint8_t e[6] = {0, 1, 127, 128, 254, 255};
          v = e[rnd() % 6] | (e[rnd() % 6] << 8) | (e[rnd() % 6] << 16) | (e[rnd() % 6] << 24);
        } break;
        default: v = 0x80808080u; break;
      }
      s[(size_t)y * sw + x] = v;
    }
}

static int load_file(const char *path, uint8_t **out, size_t *sz) {
  FILE *f = fopen(path, "rb");
  if (!f) return -1;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (n <= 0) { fclose(f); return -1; }
  uint8_t *b = malloc((size_t)n);
  if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return -1; }
  fclose(f);
  *out = b; *sz = (size_t)n;
  return 0;
}

int main(int argc, char **argv) {
  const char *spv_path = argc > 1 ? argv[1] : "src/metal-plugin/scan_scale.spv";
  uint32_t SW = argc > 2 ? (uint32_t)atoi(argv[2]) : 3840, SH = argc > 3 ? (uint32_t)atoi(argv[3]) : 2160;
  uint32_t DW = argc > 4 ? (uint32_t)atoi(argv[4]) : 2560, DH = argc > 5 ? (uint32_t)atoi(argv[5]) : 1440;
  if ((uint64_t)SW * 2 != (uint64_t)DW * 3 || (uint64_t)SH * 2 != (uint64_t)DH * 3) {
    fprintf(stderr, "usage: scaletest [spv] [srcW srcH dstW dstH] (exact 3:2 only)\n");
    return 64;
  }
  const int l10r = getenv("SCALETEST_L10R") && getenv("SCALETEST_L10R")[0] != '0';
  uint8_t *spv = NULL; size_t spv_sz = 0;
  if (load_file(spv_path, &spv, &spv_sz)) { fprintf(stderr, "cannot read %s\n", spv_path); return 64; }

  const char *drv = getenv("SCALETEST_DRIVER");
  if (!drv || !*drv) drv = DEFAULT_DRIVER;
  void *lib = dlopen(drv, RTLD_NOW | RTLD_LOCAL);
  if (!lib) { fprintf(stderr, "NO VULKAN DRIVER: %s\n", dlerror()); return 1; }
  gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
  if (!gipa) gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
  if (!gipa) { fprintf(stderr, "NO VULKAN DRIVER: %s has no GetInstanceProcAddr\n", drv); return 1; }

  vkCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
  VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "scaletest", 1, NULL, 0, VK_API_VERSION_1_1};
  VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &ai, 0, NULL, 0, NULL};
  VkInstance inst;
  CK(vkCreateInstance(&ici, NULL, &inst));
#define I(name) name = (PFN_##name)gipa(inst, #name); if (!name) { fprintf(stderr, "missing %s\n", #name); return 5; }
  I(vkEnumeratePhysicalDevices) I(vkGetPhysicalDeviceProperties) I(vkGetPhysicalDeviceQueueFamilyProperties)
  I(vkGetPhysicalDeviceMemoryProperties) I(vkCreateDevice) I(vkGetDeviceProcAddr)
#undef I
  uint32_t np = 8; VkPhysicalDevice pds[8];
  CK(vkEnumeratePhysicalDevices(inst, &np, pds));
  VkPhysicalDevice pd = VK_NULL_HANDLE; VkPhysicalDeviceProperties props;
  for (uint32_t i = 0; i < np; i++) {
    vkGetPhysicalDeviceProperties(pds[i], &props);
    if (props.vendorID == 0x1002 && props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { pd = pds[i]; break; }
  }
  if (!pd && np) pd = pds[0];
  if (!pd) { fprintf(stderr, "NO VULKAN DEVICE\n"); return 1; }
  vkGetPhysicalDeviceProperties(pd, &props);
  uint32_t nq = 16; VkQueueFamilyProperties qf[16];
  vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
  uint32_t qfi = UINT32_MAX;
  for (uint32_t i = 0; i < nq; i++)
    if (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { qfi = i; break; }
  if (qfi == UINT32_MAX) { fprintf(stderr, "NO VULKAN DEVICE: no compute queue\n"); return 1; }
  VkPhysicalDeviceMemoryProperties mp;
  vkGetPhysicalDeviceMemoryProperties(pd, &mp);
  float prio = 1.0f;
  VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, qfi, 1, &prio};
  VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, 0, NULL, NULL};
  VkDevice dev;
  CK(vkCreateDevice(pd, &dci, NULL, &dev));
#define D(name) name = (PFN_##name)vkGetDeviceProcAddr(dev, #name); if (!name) { fprintf(stderr, "missing %s\n", #name); return 5; }
  D(vkGetDeviceQueue) D(vkCreateBuffer) D(vkGetBufferMemoryRequirements) D(vkAllocateMemory) D(vkBindBufferMemory)
  D(vkMapMemory) D(vkCreateShaderModule) D(vkCreateDescriptorSetLayout) D(vkCreatePipelineLayout)
  D(vkCreateComputePipelines) D(vkCreateDescriptorPool) D(vkAllocateDescriptorSets) D(vkUpdateDescriptorSets)
  D(vkCreateCommandPool) D(vkAllocateCommandBuffers) D(vkCreateFence) D(vkBeginCommandBuffer) D(vkEndCommandBuffer)
  D(vkCmdBindPipeline) D(vkCmdBindDescriptorSets) D(vkCmdPushConstants) D(vkCmdDispatch) D(vkCmdPipelineBarrier)
  D(vkQueueSubmit) D(vkWaitForFences) D(vkResetFences) D(vkResetCommandBuffer) D(vkDeviceWaitIdle) D(vkCmdUpdateBuffer)
#undef D
  VkQueue q;
  vkGetDeviceQueue(dev, qfi, 0, &q);

  printf("device: %s (driver %u.%u.%u); %ux%u -> %ux%u, exact 3:2, shader %s (%zu bytes)%s\n", props.deviceName,
         VK_VERSION_MAJOR(props.driverVersion), VK_VERSION_MINOR(props.driverVersion), VK_VERSION_PATCH(props.driverVersion),
         SW, SH, DW, DH, spv_path, spv_sz, l10r ? ", source read as l10r" : "");

  // src and dst: host-visible, host-coherent (the plugin's src is a host import; dst is read back to compare)
  VkBuffer buf[2]; VkDeviceMemory mem[2]; void *map[2];
  const VkDeviceSize sz[2] = {(VkDeviceSize)SW * SH * 4, (VkDeviceSize)DW * DH * 4};
  for (int b = 0; b < 2; b++) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, sz[b],
                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    CK(vkCreateBuffer(dev, &bi, NULL, &buf[b]));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(dev, buf[b], &mr);
    VkMemoryAllocateInfo ma = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size,
                               mem_type(&mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    CK(vkAllocateMemory(dev, &ma, NULL, &mem[b]));
    CK(vkBindBufferMemory(dev, buf[b], mem[b], 0));
    CK(vkMapMemory(dev, mem[b], 0, VK_WHOLE_SIZE, 0, &map[b]));
  }

  VkShaderModuleCreateInfo smci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, spv_sz, (const uint32_t *)spv};
  VkShaderModule sm; CK(vkCreateShaderModule(dev, &smci, NULL, &sm));
  VkDescriptorSetLayoutBinding bnd[2] = {
    {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
    {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
  VkDescriptorSetLayoutCreateInfo dsl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, bnd};
  VkDescriptorSetLayout setl; CK(vkCreateDescriptorSetLayout(dev, &dsl, NULL, &setl));
  VkPushConstantRange pcr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 20};
  VkPipelineLayoutCreateInfo plc = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &setl, 1, &pcr};
  VkPipelineLayout play; CK(vkCreatePipelineLayout(dev, &plc, NULL, &play));
  VkComputePipelineCreateInfo cpci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", NULL}, play};
  VkPipeline pipe; CK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, NULL, &pipe));
  VkDescriptorPoolSize dps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
  VkDescriptorPoolCreateInfo dpc = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &dps};
  VkDescriptorPool dp; CK(vkCreateDescriptorPool(dev, &dpc, NULL, &dp));
  VkDescriptorSetAllocateInfo dsa = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1, &setl};
  VkDescriptorSet ds; CK(vkAllocateDescriptorSets(dev, &dsa, &ds));
  VkDescriptorBufferInfo dbi[2] = {{buf[0], 0, VK_WHOLE_SIZE}, {buf[1], 0, VK_WHOLE_SIZE}};
  VkWriteDescriptorSet wds[2] = {
    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi[0], NULL},
    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &dbi[1], NULL}};
  vkUpdateDescriptorSets(dev, 2, wds, 0, NULL);
  VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, qfi};
  VkCommandPool pool; CK(vkCreateCommandPool(dev, &cpi, NULL, &pool));
  VkCommandBuffer cb;
  VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
  CK(vkAllocateCommandBuffers(dev, &cbai, &cb));
  VkFence f; VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0};
  CK(vkCreateFence(dev, &fci, NULL, &f));

  uint32_t *ref = malloc(sz[1]);
  uint32_t *dec = l10r ? malloc(sz[0]) : NULL;
  if (!ref || (l10r && !dec)) { fprintf(stderr, "oom\n"); return 5; }
  const uint32_t pc[5] = {SW, DW, DW, DH, l10r ? 1u : 0u};   // src_pitch(px), dst_pitch(px), dst_w, dst_h, l10r
  static const char *pname[5] = {"random", "gradients", "checkerboard", "rounding edges", "constant 0x80808080"};
  int fails = 0;
  for (int p = 0; p < 5; p++) {
    fill_pattern((uint32_t *)map[0], SW, SH, p);
    memset(map[1], 0xa5, sz[1]);   // a dispatch that never runs cannot pass
    const uint32_t *refsrc = (const uint32_t *)map[0];
    if (l10r) {
      for (size_t i = 0; i < (size_t)SW * SH; i++) dec[i] = decode_l10r(refsrc[i]);
      refsrc = dec;
    }
    ref_scale(refsrc, SW, ref, DW, DW, DH);

    CK(vkResetCommandBuffer(cb, 0));
    VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL};
    CK(vkBeginCommandBuffer(cb, &cbi));
    VkMemoryBarrier h2c = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_HOST_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &h2c, 0, NULL, 0, NULL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, play, 0, 1, &ds, 0, NULL);
    vkCmdPushConstants(cb, play, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vkCmdDispatch(cb, (DW * DH + 255) / 256, 1, 1);
    VkMemoryBarrier c2h = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &c2h, 0, NULL, 0, NULL);
    CK(vkEndCommandBuffer(cb));
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL};
    CK(vkQueueSubmit(q, 1, &si, f));
    CK(vkWaitForFences(dev, 1, &f, VK_TRUE, UINT64_MAX));
    CK(vkResetFences(dev, 1, &f));
    CK(vkDeviceWaitIdle(dev));

    const uint32_t *got = (const uint32_t *)map[1];
    long bad = 0; unsigned maxd = 0; long first = -1;
    for (size_t i = 0; i < (size_t)DW * DH; i++) {
      if (got[i] == ref[i]) continue;
      if (first < 0) first = (long)i;
      uint32_t x = got[i] ^ ref[i];
      for (int s = 0; s < 32; s += 8) {
        unsigned a = (got[i] >> s) & 0xffu, b = (ref[i] >> s) & 0xffu, d = a > b ? a - b : b - a;
        if (d > maxd) maxd = d;
      }
      (void)x;
      bad++;
    }
    printf("pattern %d (%-18s): %s  mismatches %ld/%u  max channel diff %u%s\n", p, pname[p],
           bad ? "FAIL" : "PASS", bad, DW * DH, maxd,
           first >= 0 ? "" : "  (bit-exact)");
    if (first >= 0) {
      const long i = first; const uint32_t y = (uint32_t)(i / DW), x = (uint32_t)(i % DW);
      printf("  first at (%u,%u): gpu 0x%08x ref 0x%08x\n", x, y, got[i], ref[i]);
      fails++;
    }
  }
  printf("%s: %d of 5 patterns differ from the CPU pavgb kernel\n", fails ? "FAIL" : "PASS", fails);
  return fails ? 2 : 0;
}
