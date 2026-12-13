# B-03 后 HiDPI 合成 spindump 剩余构成（2026-12-13）

结论：surface-in 上传已离开 WindowServer 主线程（`nvmtl_vk_image_write` 样本 189 → ~2，`nvmtl_surface_in_for_cb` 仅个位数）。
拖拽态主线程 CPU 从 12-12 基线 2.93s/4s（回收器后 2.35s）降到 **1.546s/4s**，`update_display_callback`
302/801（基线 650/800）。按 ~50 fps（200 帧/4s，同 boot 同二进制昨日 dtrace 实测）折算，每帧主线程 ~7.5 ms：
CA/QuartzCore 4K 合成编码 ~4.2 ms（内含每帧 IOSurface 纹理导入 ~0.9 ms）、CoreDisplay 表面完成等待 ~1.4 ms、
flip/DisplayPipe 提交 ~1.1 ms。**CPU 已落进 100Hz 的 10 ms 预算内**；50 fps 上限的剩余成本因此不在 WS 主线程，
候选在 GPU 侧 4K 合成渲染 + CoreDisplay 下采样/翻转链——本次 spindump 不覆盖，需 GPU 侧计时或静态壁纸 A/B 闭环。

## 采样条件

- boot D6293E0D（B-03 收据件 589a952b），WS pid 2396，HiDPI `1920×1080 UI ⊂ 3840×2160 backing @100Hz`。
- `spindump 2396 4 5 -onlyTarget -noBinary`，4 s × 5 ms（801 样本），与 12-12 基线同口径。
- 拖拽轮：授权后 2 s 缓冲再采样，用户持续拖窗画圈覆盖整个窗口（据 callback 302 vs 空闲轮 100 确认覆盖）。
- 空闲对照轮（未拖拽，视频壁纸 50 fps 照常播放）：主线程 800 样本 / cpu 1.112 s，`update_display_callback` 100/800。
- 证据归档：`~/.vermilion/b03-spindump-20261213/`（两轮 spindump + 解析脚本 + SHA256.txt）。

## 拖拽态主线程构成（4 s 窗，801 样本，cpu 1.546 s；每帧=样本×5ms/200）

| 环节 | 样本 | 每帧 |
|---|---|---|
| `update_display_callback` 合计 | 302 | 7.55 ms |
| └ CA `MetalCompositeLayer`（4K 合成编码，含下列绑定/导入） | 169 | 4.22 ms |
| 　└ `CA::OGL::render` 编码 | 109 | 2.73 ms |
| 　　└ `bind_image`→`MetalContext::update_surface`→`newTextureWithDescriptor:iosurface:` | 46 | 1.15 ms |
| 　　　└ `nvmtlNewSurfaceTexture`→`nvmtl_vk_buffer_import_host`→`radv_bo_from_ptr`（gem_va ioctl 22） | 37 | 0.93 ms |
| └ `CDSurface::finish`→`AccessComplete`→`commitAndWaitUntilSubmitted/waitUntilScheduled`（CD 表面完成等待） | 56 | 1.40 ms |
| └ `present_update`→`Display::Present/Commit`→`RunGPUDisplayPipe`/IOPSubmit（flip） | 45 | 1.13 ms |
| 其余 Updater/finalize/杂项 | ~32 | ~0.8 ms |
| （窗口外）事件分发 `post_port_data`、`mach_msg` 等 | 434 | — |

插件侧残余：`nvmtl_vk_image_write` ~2、`nvmtl_busy_foreign/read` 5、`nvmtl_surface_keep` 3、`nvmtl_alloc_opaque_image_mem` 1 样本——B-02/B-03 前的热点已消失。

空闲轮：`update_display_callback` 100/800 → 视频壁纸 50 fps 下空闲合成 ~2.5 ms/帧（200 帧折算）。

## 对照（同为 HiDPI 100Hz 拖拽态、不同 boot/二进制，只作趋势）

| 里程碑 | 主线程 CPU | update_display_callback | surface 上传样本 |
|---|---|---|---|
| 12-12 17:1x 基线（v5，回收器前） | 2.93 s/4 s | 650/800 | image_write 189 |
| 12-12 17:45 回收器后 | 2.35 s/4 s | 545/800 | image_write 225 |
| 12-13 B-03 后（本记录） | 1.55 s/4 s | 302/801 | image_write ~2 |

## 判读

1. B-02/B-03 消除的是主线程上传；CA 合成主体在 12-12 就存在，现已成为主线程最大项（4.2 ms/帧，其中编码 2.7 ms）。
2. 主线程 7.5 ms < 10 ms 预算，而帧率仍 ~50 fps（昨日 dtrace：present 0.95–1.02 ms、间隔 18–22 ms）→
   剩余超预算时间在 GPU 侧 4K 合成渲染与 CoreDisplay 下采样/翻转完成链，属推断（本 spindump 只有 CPU 栈；
   nvmtl.execution 线程 cpu 0.312 s/4 s、CA render-server 0.071 s，提交侧 CPU 很轻）。
3. 每帧 IOSurface 纹理导入 ~0.9 ms（CA 每帧 `newTextureWithDescriptor:iosurface:` → 我们重新
   `radv_bo_from_ptr` + gem_va ioctl）是 B-03 后可见的小优化候选，但只占预算 9%，不是 50 fps 的主因。

## 下一步候选（未做）

a) 静态壁纸 A/B：排除 50 fps 视频内容节奏，验证"产能 cap"假设；
b) GPU 侧计时：RADV submit→fence 或 kext 时间戳，量化 4K 合成+下采样时长；
c) surface 纹理导入缓存（按 IOSurface id/generation 复用，省 ~0.9 ms/帧）；
d) 720p 真 2x（合成背板恰 2560×1440，绕开 4K 合成，未实测）。

## 2026-12-13 静态壁纸 A/B（产能假设验证，同 boot/WS 2396）

操作：System Events 把桌面换为静态图（`/System/Library/CoreServices/DefaultDesktop.heic`，3840×2160 静态 heic），
壁纸商店 provider 由 `choice.aerials` 变为 `choice.image`（LastSet 10:08:30）；`WallpaperAerialsExtension`
5 秒 CPU 零增长（0:00.97 恒定）→ 视频确已停。两段式探针 `/tmp/dt_present2.d`（30 s，按 present 几何分类）：
前 10 s 手离开，之后拖窗。

结果：

- **拖拽期 presents 51.8/s、49.3/s**（最后两个 4 s 窗），与视频壁纸时 50.5 fps 一致 → **产能假设成立**：
  HiDPI 的 ~50 fps 上限与壁纸内容无关。
- 空闲期仍有 ~26/s presents（4 s 窗 159→265→366→469），几何全是 2560×1440 display set；来源疑为
  运行中 UI 的持续动画（Qoder 界面指示器），非壁纸（航拍扩展 CPU 已证空闲）。26/s 基线上叠加拖拽仍只到
  ~50/s，进一步支持产能上限。
- 全部 present 几何 = 2560×1440 pitch 10240（surface id 474/109 乒乓）；慢 present（>2 ms）同几何、
  占比 ~11%（113/999）；present 时长主桶 0.5–1 ms——present 本身不是瓶颈，与 spindump 一致。
- 帧间隔直方图本轮为累计聚合，混有 38–42 ms 长簇（空闲动画节奏）与 20–22 ms 簇（拖拽 50 Hz 节奏），
  无法按阶段拆开（本轮缺陷；下轮用 `trunc(@agg,0)` 分阶段）。

结论：静态壁纸下拖拽仍 ~50 fps → HiDPI 50 fps 上限=4K 合成管线产能，与内容、present、GUI 事件量无关；
结合 spindump（主线程 7.5 ms/帧已入预算）→ 剩余成本在 GPU 侧 4K 合成+CoreDisplay 完成链。
桌面现为静态图；恢复航拍在系统设置里重选即可。

