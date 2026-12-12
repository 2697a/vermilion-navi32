# surface-in GPU 化改动方案（2026-12-12，RX 7700 XT box）

范围：metal-plugin 的 IOSurface 纹理拷贝入（`nvmtlSurfaceIn` / `nvmtl_vk_image_write` / `nvmtl_surface_in_for_cb`）。
不含：scanout present（已 GPU 化）、surface-out readback（CPU 路径本质需要）。

## 1. 现状（源码 + 活机证据）

surface-in 现在有四条路（NVMTLDevice.m `nvmtl_surface_image_create`）：

| 路径 | 机制 | 拷贝 | 入口 |
|---|---|---|---|
| host 别名 `_hostOn` | 表面页导入为 Vk 设备内存，图像直接采样 | 零拷贝 | :1069-1160（单平面，默认）；:1035-1068（多平面，需 `NVMTL_SURFACE_HOST_PLANES=1`，默认关） |
| 家族 VRAM `_vramOn` | kext 共享 BO（每 surface+plane 一块，跨进程），图像别名 | 新 seed CPU 上传；tag current 时跳过 | :1162-1180（仅单平面 + `nvmtl_vk_surface_share_on()` 默认开） |
| planeHost 私有图 `_planeHostOn` | 页导入 + **消费命令缓冲内 GPU 拷贝**进私有图 | GPU 拷贝 | 仅在多平面分支 alias 失败时设置（:1057-1060），由 `nvmtl_surface_in_for_cb` 执行（NVMTLObjects.m:1143-1153） |
| private 私有图 | IOSurfaceLock + **CPU memcpy 入 staging** + `vkCmdCopyBufferToImage` + **同步等 fence** | CPU 拷贝（热） | 其余全部（:1181-1194 → NVMTLObjects.m:1395-1429 → nvmtl_vk.c:6636-6668） |

活机（本冷启 D62990F9，/tmp/nvmtl.log）：8 个私有面，其中唯一大面是 **2-plane 4K 视频壁纸**（plane0 3840×2160、plane1 1920×1080），其余为 16×16…3752×60 的奇数 pitch 小面；`G13 surface-in #3/#4` 即该 4K 两平面的 CPU 上传。显示面本身已是 host 别名（"-> its own pages"）。

历史证据（源码注释与既往审计）：
- 10-27：System Settings 拖拽时多平面平面 CPU copy-in = WS 主线程 17%（NVMTLDevice.m:1030-1034）。
- 10-29：Safari 全屏过渡 50-100 ms present gap 的最大份额是该同步上传（nvmtl_async_surfin.c:5-9）。
- NVMTLX420.m:6-10：4K x420 解码器池 ~150 面 × 23.7 MiB 会把 kext 每客户端 host-import 上限（kHostCap 4 GiB）打满，之后 import 全失败退 CPU。
- 12-12 vsync 审计：surface-in CPU 上传列为"CPU 代劳 GPU"第 1 项（.agents/findings/2026-12-12-vsync-flip-fence-cpu-audit.md）。

### 为什么已有 async 试验是负收益（不重复其路线）

`nvmtl_async_surfin.c`（17:1x A/B：BO free 15→90/帧、上传子树 189→405 样本）只去掉了 **fence 等待**：
1. CPU memcpy 主体仍在（:75-77）；
2. 每次上传 `nvmtl_vk_buffer_create` + 销毁一块 staging BO（:72-73、:94、:55），内核 BO ioctl 翻倍。

本方案的 GPU 化只走"**页导入一次、GPU 在消费命令缓冲里拷贝**"的路线：无 staging、无每次分配的 BO、无主线程等待、无额外 submit。

## 2. 目标

把私有 CPU copy-in 的常驻面变为 GPU 执行：
- 能 alias 的 → 零拷贝（L0，现成代码，conf 开关）；
- alias 不行但能 host import 的 → 命令缓冲内 GPU 拷贝进私有图（L1，核心代码改动）；
- 不能 import 的（base/alloc 不对齐等，实测均是小面）与 CPU 访问路径 → 保留 CPU。

## 3. 分阶段设计

### L0：无代码实验（conf-only，先做）

`/Library/GPUBundles/nvmtl/nvrm610.conf` 追加（读点 NVMTLObjects.m:108-134，逐进程加载；env 优先）：

```
NVMTL_SURFACE_HOST_PLANES=1
NVMTL_PLANEHOST_SHARE=1
NVMTL_X420_TRIM=1
```

效果：多平面平面先试 alias（零拷贝）；alias 失败但 import 成功时走现有 planeHost GPU 拷贝（:1047-1060 + :1143-1153）。TRIM 防 host-import 打满 4 GiB（NVMTLX420.m:20-24）。
局限：多平面分支 precondition（row%32、pitch）在 import **之前**判定（:1041-1042），precondition 失败连 import 都不做 → 落 private CPU。若四半点位面被 precondition 挡住，L0 无效——需 L1。

### L1：核心代码改动（默认关，`NVMTL_SURFACE_GPU_IN=1` 开）

1. **NVMTLDevice.m 多平面分支（:1035-1068）**：把"alias 条件"与"copy 条件"拆开。
   - alias 条件照旧（row%32、pitch、poff+rows 在 alloc 内）；
   - copy 条件只要求：base/alloc 对齐、span 可 import、`row >= w*bpp`、`row % bpp == 0`、`poff + row*(h-1) + w*bpp <= alloc`；
   - alias 失败但 copy 成立 → `_planeHost/_planeHostOn/_planeOff/_planeRow`（不再直接落 private）。
2. **NVMTLDevice.m 单平面分支（:1069-1160）**：alias 失败后不再销毁 hb（:1157-1158），同条件降级 planeHost；alias 成功路径不变。
3. **NVMTLObjects.m `nvmtlSurfaceIn`（:1395-1429）**：`_planeHostOn` 且 seed 未变时已由 :1407 的 skip 覆盖（`_surfGen` 初始 0 = 无 vram tag 时的 `nvmtl_vram_gen`），无需改；但 for_cb 记录成功后补 `r->_surfGen = nvmtl_vram_gen(...)`，防止表面他进程带 vram tag 时误走 CPU。
4. **CPU 访问强制路径**：getBytes（:1589/:1603）与 replaceRegion（:1659/:1675）直接调 `nvmtlSurfaceIn` 之前，对 `_planeHostOn` 走强制同步 CPU 上传（新内部 flag），避免"已记录未提交 GPU 拷贝"被误判 current 后读到旧图（abandoned cb 边界）。
5. **诊断**：private 日志的 `prow` 现在打 `IOSurfaceGetBytesPerRow`（多平面下不是平面行，:1188-1192），改为各平面 `IOSurfaceGetBytesPerRowOfPlane`；新增一行统计（首个 + 2000 节流）：alias/GPU-copy/CPU 三分支各面数。
6. 默认关（knob=0 时行为与现二进制逐位等价），转正后 conf 开跑 A/B。

触碰文件：NVMTLDevice.m（:1035-1194）、NVMTLObjects.m（:1395-1429、:1583-1615、:1652-1678）、NVMTLObjects.h（`_planeHost` 语义扩到单平面注释）。无 kext 改动。

### L1b（可选，默认不做）：多平面套用家族 VRAM 共享

`nvmtl_vk_surface_vram` 的 kext 记录本就按 (surfaceID, plane) 键控（nvmtl_vk.c:2039-2072），把 :1162 的 `planeCount<=1` 限制放开、上传目标从私有图改共享 BO，可得"每面每帧一次拷贝、全进程共享、静态帧零成本"。只有当 A/B 显示进程重复拷贝或静态帧 PCIe 采样成本明显时才做。

## 4. 同步与正确性

- **快照语义变化**：CPU 路径在 `IOSurfaceLock(ReadOnly)` 下拷贝（:1416-1422），快照时刻 = SurfaceIn 调用时刻；GPU 拷贝在消费 cb 执行，快照时刻 = 使用时。跨进程时序模型与现有 `_hostOn` 零拷贝同级（WS 采样 app 面页本就依赖 app/CA 的 GPU 栅栏），也等于现有 planeHost 机制（生产代码，无锁）。对确实需要 CPU 快照语义的面，knob=0 回退。
- **生命周期**：import 随 texture 存活、`_planeHostRef` 共享、teardown 已处理（NVMTLObjects.m:1311-1315）。
- **import 压力**：L1 会让 precondition 拒面开始 import（4K 视频 ~23.7 MiB/面），须与 TRIM/SHARE 同开；kext 4 GiB 上限的失败模式已被 x420 计数器记录（X420 first host-import failure 行）。
- **队列顺序**：拷贝与采样同 cb，barrier 由 `nvmtl_vk_cmd_copy_buffer_to_image_layer` 内置（nvmtl_vk.c:7715-7725）。
- **格式**：VkBufferImageCopy 要求 copy 格式与图像一致（`row % bpp == 0` 已在 API 层强制，:7713）；不满足的面留 CPU。
- **in_rp 限制**：`nvmtl_surface_in_for_cb` 拒绝渲染通道内记录（NVMTLObjects.m:1143）；bind 发生在 pass 开启前（现有 setFragmentTexture 路径实测可用，10-27 已验），mid-pass 再绑的面退 CPU——与现有 planeHost 行为一致。

## 5. 预期收益（按活机日志的可疑面测算，probe 后校准）

- 4K 2-plane 视频面：CPU copy-in ≈ 12–41 MB/帧（视格式），MOVNTDQA 路径按实测 ~5 GB/s 折 2–8 ms/帧主线程 → 0；GPU 侧 +一次拷贝（~0.2–0.5 ms）。
- Safari 全屏/壁纸面板：新 wrapper 的 surface-in 主线程成本趋零（剩 import 建立 ~几十 µs/面）。
- 静态帧（alias 路线）：每合成 pass 一次页读；私有图路线：新 seed 一次拷贝、静态零成本。

## 6. 验收（A/B，量法在本栈已验证）

- 采样：`sudo sample WindowServer 10`（需用户在场弹窗）——`nvmtlSurfaceIn`/`nvmtl_copy_surface_stream` 样本应 ≥90% 消失，`nvmtl_surface_in_for_cb`/`nvmtl_vk_cmd_copy_buffer_to_image_*` 出现。
- syslog：`G13 surface-in #` 不再增长；`B-02 plane-in` 增长（GPU 拷贝计数）；`item 7:` private 面数下降。
- 既有指标不回归：GPU present 0 dropped、present 间隙长尾、`debug.nvaccel_iop_ok_h0` 递增、无花屏（对照 screen-corruption 既有案例）。
- 场景：a) 视频壁纸播放 5 min；b) Settings > Wallpaper 面板 60 s；c) Safari 全屏切换 ×10；d) 空闲 10 min。
- MEMCENSUS（surface copies in/us CPU、planecopy 计数）仅在 NVMTL_DIAG 测量构建可用（nvmtl_imgmem.c:92-93）；如需要精确字节数再单独出测量构建，不混入转正件。

## 7. 部署纪律

- L0：conf 文件（root 可写）+ `kickstart -k system/com.apple.WindowServer` 重启 WS；实验后恢复原 conf（备份沿用 `.bak-qoder` 模式）。不改收据、不重启。
- L1：插件代码 → 同 cap2g 转正流程（构建、ad-hoc 重签、post-sign sha、tmp+mv 新 inode、收据 17 行重生成、四门自检、stock 基线轮换、回滚三件套）→ 冷启门控验收（GPU_RUNTIME_READY→PRESENT_OBSERVED→METAL_LIST_HELD→END 0）。knob 默认 0，转正本身无行为变化；A/B 靠 conf + WS 重启。
- 全程需要机器锁与用户在场弹窗（sudo/kickstart）；当前无锁；未动任何文件与部署件。

## 8. 待确认（实施前）

1. 4K 视频面各平面真实 `BytesPerRowOfPlane`/pitch/offset（日志的 12788 是 surface 级 API，不是平面行）
   → 决定 L0 是否够、L1 走 alias 还是 GPU-copy 分支。probe 已完成（2026-12-12-iosurface-alias-probe.md）：
   `IOSurfaceLookup(id)` 在 macOS 26 是进程内命名空间，外部进程探不到 WS 面；进程内实测 live 插件
   （d5be5dcf）得边界——平面行 %256==0 → L0 零拷贝；仅 %32 对齐 → L0 自动落现有 L1 分支；
   非 %32 → 预检拒绝。剩余未知仅「墙纸面真实平面行」，L0 conf+kickstart 的 WS 日志可一次读出。
2. L1 的 knob 名与默认（建议 `NVMTL_SURFACE_GPU_IN` 默认 0）。
3. 是否一并做 L1b（多平面家族 VRAM）——建议先用 L1 数据说话。
