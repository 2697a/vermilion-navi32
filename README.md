<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/brand/vermilion-logo-dark.svg">
    <img alt="Vermilion" src="assets/brand/vermilion-logo-light.svg" width="480">
  </picture>
</p>

# Vermilion — Navi 32 / RX 7700 XT 优化分支

**在 AMD Radeon RX 7700 XT（Navi 32, 12 GiB）上运行 GPU 加速的 macOS Tahoe 桌面。**

本仓库基于 [KawaiiHachimi/vermilion-navi32](https://github.com/KawaiiHachimi/vermilion-navi32)（`navi32-port` 分支，基线 `dd25c69`）二次开发，整合了面向 **RX 7700 XT** 实机验证的全栈改动：`VermilionBoot` 内核扩展（`b173–b175`）、Mesa RADV Darwin 补丁（`0021–0023`）以及 `NVMTLDriver` Metal 插件（`Metal45R`–`Metal50R`），重点解决 **HiDPI 合成、图标冷渲染、Space 切换动画滞后与显存分配尖峰**。

上游 RX 7800 XT（Navi 32）与 RX 7900 XT / XTX（Navi 31）代码路径均完整保留。

> [!IMPORTANT]
> **新手与部署入口**：请直接阅读 **[docs/RX7700XT-GUIDE.md](docs/RX7700XT-GUIDE.md)**，包含完整硬件配置、编译、打包封签、安装部署、`nvrm610.local.conf` 示例、排查命令和热开关说明。

> [!WARNING]
> 本项目为独立非官方社区项目，**与 NullMoth Systems、luuumi-dev（nullarc）、AMD、Apple 及各上游项目均无隶属、审核、背书或支持关系**，请勿向它们寻求本分支的支持。本仓库不包含任何 AMD 固件、VBIOS 或 Apple 软件。

---

## 本分支核心改进（对比上游 `dd25c69`）

| 层级 | 版本 / 范围 | 主要改动 |
|---|---|---|
| **Boot kext**（`src/vermilion-boot`） | `b173–b175+` | `BoCreate` 按 BO 显式请求私有显存（GDDR6）/ 系统页；WindowServer 私有纹理 PID 隔离预算提升至 **`512 MiB`**（`PhxWsPrivate.h`）；**全进程 12 GiB 显存放置**（`debug.phxbo_vram=2` + 黑名单 `debug.phxbo_vram_deny` + GPU CP DMA 清零）；**免 `sudo` SMU 13.0.10 遥测与 GPU 统计**（`PhxGpuStats.h` / `phx_stats.cpp` / `debug.phxsmu_metrics`）；**Navi 32 GPU 故障保护页与自动恢复**（修复 GC 11.0.3 `+gGcL2Shift (+0x04)` 与 `+gGcVmShift (+0x10)` 偏移） |
| **Accel kext**（`src/vermilion-accel`） | `0.1+` | 新增 `NMXAccelStatistics`（子类化 Apple `IOAccelStatistics2`），向 `IORegistry` 实时发布 `PerformanceStatistics`（GPU 占用率、显存、核心/显存频率、温度、风扇、整卡功耗、VCN 占用）并按 PID 同步 `NMX2DContext` 的 `accumulatedGPUTime` / `lastSubmittedTime` |
| **Mesa RADV 补丁**（`patches/mesa`） | `0021–0023` | 私有显存堆（`0021`）、RX 7700 XT 硬件档案（`0022`）、WindowServer 私有纹理分配接口（`0023`） |
| **Metal 插件底座**（`src/metal-plugin`） | `Metal45R` | HiDPI `CoreDisplay Assembly` 显存平铺与跳过冗余 `33.2 MB` 主机回写；Single-submit **Direct-to-Slot** 扫描直通；异步 3 槽位 fence 等待；WindowServer 显存准入与复用 |
| **图标冷渲染与桌面流畅度**（`src/metal-plugin`） | `Metal46R–50R+` | `addr1` 磁盘缓存消除冷图标逐个渲染；`QOS_CLASS_USER_INTERACTIVE` + VBL 锚定 `NVCD_DEFER` catch-up 排水；`96 槽位 / 128 MiB` 异步 GPU 清零显存复用池；非 WindowServer 进程自动打开轻量 `NMX2DContext` 使活动监视器按应用显示实时 `% GPU` 与 `GPU 时间` |
| **VCN 4.0 全套硬件编解码**（`src/video-decoder`, `patches/ffmpeg`） | — | 补全 **H.264 + HEVC + AV1** 全套 VCN 4.0 硬件解码（含 `0002` H.264 低延迟输出与 `0003` Vulkan 1.4 头文件兼容补丁）、`PhxVideoDecoder.bundle` VideoToolbox 系统插件及全局 VCN 4.0 硬件编码（`NVMTL_NVENCVT=1`） |
| **着色器翻译器补丁**（`src/translator`） | — | 移植 `rn-air2spirv` 缺失的 3 项修复：嵌套结构体包装标量数组按向量读取（达芬奇显示着色器）、局部字聚合动态字节读（iOS 模拟器 / ASTC union）、纹理 `phi` 含 `select` 分支，均通过 `spirv-val` 校验 |
| **配置与文档**（`docs/`） | — | 新增 [RX7700XT-GUIDE.md](docs/RX7700XT-GUIDE.md) 与 [nvrm610.local.conf.rx7700xt](docs/examples/nvrm610.local.conf.rx7700xt) |

### RX 7700 XT 实测状态（macOS Tahoe `26.7.3`, 1440p @ 100 Hz HiDPI）

- **桌面与合成**：Metal 3 加速、WindowServer GPU 合成、Direct-to-Slot 扫描直通、`acquired 1`、硬件竞态计数全 `0`。
- **全进程 12 GiB 显存（`mode=2`）**：普通未白名单 Metal 应用实测带宽由 **`43.4 GB/s` 提升至 `228.0 GB/s`（5.25×）**，分配+清零耗时由 `52.31 ms` 降至 `10.93 ms`（4.8×），GPU CP DMA 清零均值 `0.46 ms`，0 回退 / 0 泄漏。
- **VCN 4.0 硬件编解码**：H.264 / HEVC / AV1 硬解与 VideoToolbox 硬编均可用。
- **白苹果级活动监视器与遥测**：GPU 历史曲线与所有 Metal 应用的 `% GPU` / `GPU 时间` 均实时更新；普通用户可直接 `sysctl -n debug.phxsmu_metrics` 读取功耗/温度/频率/风扇（空载约 `socket 22 W / board 39 W`，`0 RPM`）。
- **GPU 故障自恢复**：`debug.phxfaultdef=1` + `debug.phxrecover=1` 实机验证 `CNTL 0x00001ffe`、Engine 17 刷新确认 `1 µs`（0 超时），单个错误 Shader 越界不再拖死桌面。
- **Space 切换（`Control + 左/右`）**：`ws defer catch-up` 首帧合并后全程 `rd->fl p50 = 0.01 ms`，无持续 `NVCD_DEFER` 锁死。
- **显存复用池**：`scrub_ok = 736, scrub_fail = 0`；WindowServer 内核 BO 分配数下降 **76%**（`2,307 -> 556`），显存清零尖峰 `clears max` 下降 **62%**（`14.99 ms -> 5.68 ms`）。
- **尚未支持 / 延续上游**：S3 睡眠与唤醒、GPU DP/HDMI 音频、多显示器完整扩展。

---

## 目录结构

| 组件 | 路径 | 说明 |
|---|---|---|
| Boot kext（`VermilionBoot.kext`） | [`src/vermilion-boot`](src/vermilion-boot) | GPU 启动、固件加载、显示输出、VRAM 管理与扫描直通 |
| Accelerator kext（`VermilionAccel.kext`） | [`src/vermilion-accel`](src/vermilion-accel) | macOS 图形加速框架接口与帧缓冲控制 |
| Metal 插件（`NVMTLDriver`） | [`src/metal-plugin`](src/metal-plugin) | Metal → Vulkan 驱动插件（含 `Metal45R–Metal50R` 全部优化） |
| 着色器翻译器（`libnvmtl_translate.dylib`） | [`src/translator`](src/translator) | Metal AIR → SPIR-V 翻译器（LGPL-3.0-or-later） |
| Mesa RADV 补丁（`0001–0023`） | [`patches/mesa`](patches/mesa) | Mesa AMD Vulkan 驱动 macOS 后端与 7700 XT 补丁系列 |
| 视频解码 / 加速 | [`src/video-decoder`](src/video-decoder), [`src/video-accel`](src/video-accel), [`patches/ffmpeg`](patches/ffmpeg) | VCN HEVC/AV1 硬件解码与占位组件 |
| 构建与测试脚本 | [`scripts/`](scripts), [`tests/`](tests) | 各组件构建脚本、kext/mesa/plugin 主机侧单元测试 |
| 工具与固件脚本 | [`tools/`](tools) | `phxctl`、`mesboot`、`metaltest` 与 `fetch_firmware.sh` |
| 文档 | [`docs/`](docs) | [RX7700XT-GUIDE.md](docs/RX7700XT-GUIDE.md)、[NAVI32.md](docs/NAVI32.md)、[NAVI32-INSTALL.md](docs/NAVI32-INSTALL.md)、[BUILD.md](docs/BUILD.md)、[INSTALL.md](docs/INSTALL.md)、[ARCHITECTURE.md](docs/ARCHITECTURE.md) |

---

## 快速构建与测试

详细步骤及打包封签注意事项请见 [docs/RX7700XT-GUIDE.md](docs/RX7700XT-GUIDE.md)。

```sh
# 1. 获取 AMD 固件（navi32）
tools/firmware/fetch_firmware.sh

# 2. 构建 VermilionBoot.kext & VermilionAccel.kext
MKSDK=/path/to/MacKernelSDK ASIC=navi32 python3 scripts/build/kexts.py

# 3. 构建 Mesa RADV（先 apply 0001..0023 补丁）
MESA_DIR=/path/to/mesa-f5cb8ee0 sh scripts/build/radv.sh apply
MESA_DIR=/path/to/mesa-f5cb8ee0 VERMILION_OUT=$PWD/build sh scripts/build/radv.sh

# 4. 构建 NVMTLDriver（Release 模式，可复现）
VULKAN_HEADERS=/path/to/Vulkan-Headers/include \
PLUGIN_DEFS="-DNVMTL_RELEASE=1" \
VERMILION_OUT="$PWD/build" \
sh scripts/build/plugin.sh

# 5. 运行主机侧单元测试（无需显卡）
c++ -std=c++17 -O2 -Isrc/vermilion-boot tests/kext/bo_placement_test.cpp -o /tmp/bo_placement_test && /tmp/bo_placement_test
c++ -std=c++17 -O2 -Isrc/vermilion-boot tests/kext/ws_private_test.cpp -o /tmp/ws_private_test && /tmp/ws_private_test
c++ -std=c++17 -O2 -Isrc/vermilion-boot tests/kext/gpu_stats_test.cpp -o /tmp/gpu_stats_test && /tmp/gpu_stats_test
c++ -std=c++17 -O2 -Isrc/vermilion-boot tests/kext/faultdef_shift_test.cpp -o /tmp/faultdef_shift_test && /tmp/faultdef_shift_test
bash tests/mock/recover_test.sh
for t in test_ws_admission test_ws_cache test_ws_reuse test_ws_defer_drain test_ws_imgpool_scrub; do
  cc -Wall -O2 -Isrc/metal-plugin "tests/plugin/${t}.c" -o "/tmp/${t}" && "/tmp/${t}"
done
```

> 打包签名 `NVMTLDriver.bundle` 时请使用 `sh scripts/build/plugin.sh --stage-bundle <template.bundle> <output.bundle>`，**不要手动使用 `codesign --deep`**。

---

## 致谢与上游脉络

- [leolivm/vermilion](https://github.com/leolivm/vermilion)（RX 7900 XT 原始 Vermilion 项目）
- [ownback/vermilion-xtx](https://github.com/ownback/vermilion-xtx)（RX 7900 XTX 分支）
- [KawaiiHachimi/vermilion-navi32](https://github.com/KawaiiHachimi/vermilion-navi32)（Navi 32 / RX 7800 XT 移植分支，本仓库直接上游）
- NullMoth Systems（macOS 驱动及 metal2vulkan 着色器翻译器）、nullarc、Cobalt64、RX4Darwin、RedNavi、Linux amdgpu、Mesa、FFmpeg 与 Acidanthera 工具链，详见 [CREDITS.md](CREDITS.md)。

---

## 开源协议

**源码公开，部分组件限非商业使用**：
- Vermilion 原创代码与本分支新增测试/脚本：**MIT**
- `src/vermilion-accel` 与 `src/metal-plugin`（衍生自 NullMoth 驱动）：**PolyForm Noncommercial License 1.0.0**（禁止商业使用）
- `src/translator`（着色器翻译器）：**LGPL-3.0-or-later**
- 来自 nullarc、Linux amdgpu、Mesa、FFmpeg 的文件遵循各自原始协议

完整声明与许可文本见：[LICENSE](LICENSE)、[NOTICE](NOTICE)、[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)、[LICENSES/](LICENSES/)。
