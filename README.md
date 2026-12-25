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
| **Boot kext**（`src/vermilion-boot`） | `b173–b175` | `BoCreate` 按 BO 显式请求私有显存（GDDR6）/ 系统页；WindowServer 私有纹理 PID 隔离预算通道；`WsBudget::limit` 提升至 **`512 MiB`**（`PhxWsPrivate.h`） |
| **Mesa RADV 补丁**（`patches/mesa`） | `0021–0023` | 私有显存堆（`0021`）、RX 7700 XT 硬件档案（`0022`）、WindowServer 私有纹理分配接口（`0023`） |
| **Metal 插件底座**（`src/metal-plugin`） | `Metal45R` | HiDPI `CoreDisplay Assembly` 显存平铺与跳过冗余 `33.2 MB` 主机回写；Single-submit **Direct-to-Slot** 扫描直通；异步 3 槽位 fence 等待；WindowServer 显存准入与复用 |
| **图标冷渲染缓存**（`NVMTLLibraryLoad.m`） | `Metal46R` | 补齐 `addr1` 磁盘缓存、`nvmtl_air_text_flags` 与 `nvmtl_memo`，避免 Finder / 设置 / 启动台图标首次打开反复编译着色器 |
| **Space 切换流畅度**（`NVMTLEventSync.m`, `nvmtl_scanout.c`） | `Metal47R–48R` | `nvmtl.execution` 提升至 `QOS_CLASS_USER_INTERACTIVE`；VBL 锚定 `NVCD_DEFER` catch-up 排水（100 Hz 下锚定 `VBL_{k+1} - 1.4 ms`）、轮询相位异常值过滤与代次化定时器取消；Release 版可见 `syslog` 遥测 |
| **异步清零 WS 显存复用池**（`nvmtl_vk.c`） | `Metal49R–50R` | 修正未压缩格式 `bw=1, bh=1` 误过滤 Bug；升级为 `96 槽位 / 128 MiB` 的 `EMPTY -> CLEANING -> READY -> EVICT` 状态机，入池即 `nvmtl_bl_forget(view)`，后台串行队列 GPU 零清除并保留 `SHADER_READ_ONLY_OPTIMAL` 布局 |
| **配置与文档**（`docs/`） | — | 新增 [RX7700XT-GUIDE.md](docs/RX7700XT-GUIDE.md) 与 [nvrm610.local.conf.rx7700xt](docs/examples/nvrm610.local.conf.rx7700xt) |

### RX 7700 XT 实测状态（macOS Tahoe `26.7.1`, 1440p @ 100 Hz HiDPI）

- **桌面与合成**：Metal 3 加速、WindowServer GPU 合成、Direct-to-Slot 扫描直通、`acquired 1`、硬件竞态计数全 `0`。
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
