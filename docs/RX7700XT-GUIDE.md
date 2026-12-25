# AMD Radeon RX 7700 XT（Navi 32）macOS 完整部署与优化指南

本指南整理了在 **AMD Radeon RX 7700 XT（12 GiB, PCI `1002:747e`, Revision `0xff`）** 上运行 macOS Tahoe `26.7.1` 的完整实测配置、编译流程、部署步骤、排查命令及回滚方案。

> [!WARNING]
> 本项目为独立非官方社区移植与优化分支，与 NullMoth Systems、luuumi-dev（nullarc）、AMD、Apple 及各上游项目均无隶属关系，请勿就本分支改动向上游或相关厂商寻求支持。

> [!IMPORTANT]
> 本仓库不分发任何 AMD 固件、VBIOS 或 Apple 系统文件。所有固件需自行通过 `tools/firmware/fetch_firmware.sh` 从 `linux-firmware` 拉取。

---

## 1. 实测硬件环境

| 项目 | 实测配置 |
|---|---|
| 显卡 | AMD Radeon RX 7700 XT（Navi 32 XL, 12 GiB GDDR6, PCI `1002:747e`, rev `0xff`） |
| 总线 | PCIe x16 |
| 系统 | macOS Tahoe `26.7.1`（x86_64） |
| 显示器 | 2560×1440 物理面板 @ `100 Hz`（HiDPI `3840×2160` 渲染，UI 缩放 `1920×1080`，DisplayPort） |
| Metal | Metal 3（WindowServer GPU 合成 + 扫描直通） |
| 内核扩展 | `VermilionBoot.kext`（`org.vermilion.boot`, build `175`）+ `VermilionAccel.kext`（`org.vermilion.accel`, `0.1`） |

其他 Navi 32 显卡（如 RX 7800 XT）及其他显示器/刷新率组合请同时参考 [NAVI32.md](NAVI32.md) 与 [NAVI32-INSTALL.md](NAVI32-INSTALL.md)。

---

## 2. 本分支相对上游 `KawaiiHachimi/vermilion-navi32` 的改动总览

本分支基于上游 `navi32-port` 分支（提交 `dd25c69`），共拆分为 4 层逻辑清晰的改动：

### 2.1 内核扩展层：`VermilionBoot.kext`（`b173–b175`）
- **`b173`**：`BoCreate` 支持按 BO 显式请求私有显存（GDDR6）或系统内存（GTT），`QueryInfo` 独立通告能力并在回退后回报真实落位。
- **`b174`**：为 WindowServer 扫描输出所有者提供按 PID 隔离的私有纹理预算请求通道。
- **`b175`**：将 `src/vermilion-boot/PhxWsPrivate.h` 中的 `WsBudget::limit` 从 `64 MiB` 提升至 **`512 MiB`**，保证 WindowServer 在 HiDPI 合成、切空间和缩放期间的渲染目标、flatten/capture 表面及直通 scanout 缓冲可常驻 GDDR6。
- 配套主机侧单元测试：`tests/kext/bo_placement_test.cpp`（27/27）、`tests/kext/ws_private_test.cpp`（110/110）。

### 2.2 Vulkan 驱动层：Mesa RADV Darwin 补丁（`0021–0023`）
- `patches/mesa/0021-radv-darwin-private-heap.patch`：私有显存堆支持。
- `patches/mesa/0022-radv-darwin-7700-profile.patch`：RX 7700 XT（Navi 32 XL）硬件档案匹配。
- `patches/mesa/0023-radv-darwin-ws-texture.patch`：WindowServer 私有显存纹理分配接口。
- 配套测试位于 `tests/mesa/`。

### 2.3 Metal 插件底座：`Metal45R`
- HiDPI `CoreDisplay Assembly` 显存平铺与直通合成、跳过冗余 `33.2 MB` PCIe 主机回写（`NVMTL_WS_ASSEMBLY_SKIP_HOST=1`）。
- Single-submit **Direct-to-Slot** 扫描直通（`NVMTL_WS_SCANOUT_DIRECT_SLOT=1`）与 **Direct VRAM** 缓冲（`NVMTL_WS_SCANOUT_DIRECT_VRAM=1`）。
- 异步 fence 等待（`NVMTL_WS_SCANOUT_ASYNC_WAIT=1`），3 槽位流水线不阻塞提交线程。
- WindowServer 私有纹理准入、回收与 `nvmtl_imgmem` 显存池优化。

### 2.4 桌面图标与 Space 切换深度修复：`Metal46R–Metal50R`
| 版本 | 问题现象 | 根因与修复 |
|---|---|---|
| `Metal46R` | Finder 应用程序、系统设置、启动台图标首次点击逐个渲染 | 在 `NVMTLLibraryLoad.m` 补齐 `addr1` 磁盘缓存、`nvmtl_air_text_flags` 与 `nvmtl_memo`，避免冷图标反复重编 AIR → SPIR-V |
| `Metal47R` | `Control + 左/右` 切空间起步有明显拖影与滞后 | 将 `nvmtl.execution` 串行队列提升为 `QOS_CLASS_USER_INTERACTIVE`（`NVMTLEventSync.m`）；为 `NVCD_DEFER` 引入追帧排水机制并将重试轮询收紧至 `200 µs` |
| `Metal48R` | 全屏侧切空间仍固定多出 `~6.8 ms` 延迟 | 实测 100 Hz 切空间时 WindowServer 在 `VBL_k + 6.8 ms` 才完成 GPU 渲染，原 `3.8 ms` 等待窗提前超时。在 `nvmtl_scanout.c` 将 hold 截止锚定为 `VBL_{k+1} - 1.4 ms`（100 Hz 下约 `8.6 ms`，上限 `13.0 ms` 且不超过 `ready + 14.5 ms`），新增轮询相位异常值过滤与代次化定时器取消，并将关键统计改为 `-DNVMTL_RELEASE=1` 下可见的 `syslog(LOG_NOTICE, "NVMTL: ...")` |
| `Metal49R` | 切空间首帧偶发 `11–14 ms` 启动尖峰 | `nvmtl_vk_format_block()` 对未压缩格式返回 `bw = 1, bh = 1`，导致旧复用池误拒 100% 未压缩纹理。修正过滤条件为 `bw <= 1 && bh <= 1`，复用池开始命中，内核分配与清零锁争用大幅下降 |
| `Metal50R` | `Metal49R` 进桌面瞬间出现一次花屏 | 旧复用池绕过 `nvmtl_ws_scrub` 与 `nvmtl_bl_forget`。将 `g_ws_imgpool` 升级为 `96 槽位 / 128 MiB` 的 **`EMPTY -> CLEANING -> READY -> EVICT`** 异步清零状态机：入池即调用 `nvmtl_bl_forget(i->view)`，限制仅接收 `2D / 1-mip / 1-layer / VK_IMAGE_ASPECT_COLOR_BIT` 未压缩纹理，在 `nvmtl.ws.imgpool.scrub` 串行队列执行 GPU 零清除并转入 `VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL`，出池保留该 layout，杜绝脏显存/DCC 残留 |

实测结果（RX 7700 XT, 100 Hz HiDPI）：
- `NVMTL: ws defer catch-up`：切空间首帧合并后全程 `rd->fl p50 = 0.01 ms`，`timeout = 0`。
- `NVMTL: WS VRAM pool`：`scrub_ok = 736, scrub_fail = 0`，`debug.phxbo_ws_stat` 分配数从 `2,307` 降至 `556`（下降 **76%**），`clears max` 从 `14.99 ms` 降至 `5.68 ms`（下降 **62%**）。
- `debug.phxscan_race_stat` 三项硬件竞态计数全为 **`0`**。

---

## 3. 完整编译流程

### 3.1 环境准备
- Xcode Command Line Tools（`xcode-select -p`）
- `MacKernelSDK`（构建 kext 时需要）
- `Vulkan-Headers`（`VULKAN_HEADERS` 指向包含 `vulkan/vulkan_core.h` 的 `include` 目录）
- Rust + `x86_64-apple-darwin` target（仅重编 `libnvmtl_translate.dylib` 时需要）
- Meson / Ninja（仅重编 Mesa RADV 时需要）

### 3.2 拉取固件与编译 kext
```sh
tools/firmware/fetch_firmware.sh
MKSDK=/path/to/MacKernelSDK ASIC=navi32 python3 scripts/build/kexts.py
```
仅编译 boot kext 可在命令末尾加 `boot`。产出位于 `build/VermilionBoot.kext` 与 `build/VermilionAccel.kext`。

### 3.3 应用补丁并编译 Mesa RADV
```sh
MESA_DIR=/path/to/mesa-f5cb8ee0 sh scripts/build/radv.sh apply
MESA_DIR=/path/to/mesa-f5cb8ee0 VERMILION_OUT=$PWD/build sh scripts/build/radv.sh
```
本分支新增的 `0021–0023` 补丁位于 `patches/mesa/`。

### 3.4 编译 Metal 插件与可复现校验
```sh
VULKAN_HEADERS=/path/to/Vulkan-Headers/include \
PLUGIN_DEFS="-DNVMTL_RELEASE=1" \
VERMILION_OUT="$PWD/build" \
sh scripts/build/plugin.sh
```

> [!CAUTION]
> **切勿手动对整个 `NVMTLDriver.bundle` 执行 `codesign --force --sign - --deep`！**
> `--deep` 会重签 bundle 内部的 `libnvmtl_translate.dylib` 并改写 `CodeResources` 封签，导致 WindowServer 或运行时校验失败（`invalid resource directory (directory or signature have been modified)`）。

请务必使用官方脚本，基于你现有完整的 `NVMTLDriver.bundle` 模板打包签名：
```sh
VULKAN_HEADERS=/path/to/Vulkan-Headers/include \
PLUGIN_DEFS="-DNVMTL_RELEASE=1" \
sh scripts/build/plugin.sh --stage-bundle \
  /path/to/existing/NVMTLDriver.bundle \
  /path/to/output/NVMTLDriver.bundle

/usr/bin/codesign --verify --strict --deep /path/to/output/NVMTLDriver.bundle
```

### 3.5 运行主机侧单元测试（无需硬件）
```sh
# kext 侧测试
c++ -std=c++17 -O2 -Isrc/vermilion-boot tests/kext/bo_placement_test.cpp -o /tmp/bo_placement_test && /tmp/bo_placement_test
c++ -std=c++17 -O2 -Isrc/vermilion-boot tests/kext/ws_private_test.cpp -o /tmp/ws_private_test && /tmp/ws_private_test

# Metal 插件侧测试
for t in test_ws_admission test_ws_cache test_ws_reuse test_ws_defer_drain test_ws_imgpool_scrub; do
  cc -Wall -O2 -Isrc/metal-plugin "tests/plugin/${t}.c" -o "/tmp/${t}" && "/tmp/${t}"
done
```

---

## 4. 部署与系统配置

### 4.1 基础安装
OpenCore `EFI/OC/Kexts`、`boot-args`（`phxdebug=1 amfi=0x80 amfi_get_out_of_my_way=1 phxclaimforce=1`）、`VermilionAccel.kext` AuxKC、AIR runtime、白名单与 `spvcache` / `aircache` 目录权限配置请按 [NAVI32-INSTALL.md](NAVI32-INSTALL.md) 第 0–7 节操作。

### 4.2 更新 `NVMTLDriver.bundle`
若使用常规目录部署，可直接用：
```sh
sudo sh scripts/build/plugin.sh --install-bundle /path/to/output/NVMTLDriver.bundle
```
若你的环境采用 `Vermilion7700XT-PhxBoot` / `CoreTypes.bundle/Contents/Library/PhxGPU/` 双位置校验布局，更新时务必保持以下 4 项严格同步（并保留 live 文件的 `SF_RESTRICTED` 标志）：
1. `/Library/Application Support/Vermilion7700XT-Test/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver`
2. `/System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PhxGPU/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver`
3. `/Library/Application Support/Vermilion7700XT-Test/.nvmtl-runtime.sha256`（按 `LC_ALL=C sort` 排序）
4. `/Library/Application Support/Vermilion7700XT-PhxBoot/installed.sha256`

### 4.3 写入 RX 7700 XT 推荐配置 `nvrm610.local.conf`
将本仓库提供的示例配置复制到 `/Library/GPUBundles/nvmtl/nvrm610.local.conf`：
```sh
sudo cp docs/examples/nvrm610.local.conf.rx7700xt /Library/GPUBundles/nvmtl/nvrm610.local.conf
sudo chown root:wheel /Library/GPUBundles/nvmtl/nvrm610.local.conf
sudo chmod 644 /Library/GPUBundles/nvmtl/nvrm610.local.conf
```
该文件优先级高于 `nvrm610.conf`，且不会被 `phxboot.sh` 重写。

### 4.4 解决「每次重启登录清空图标缓存」
如果遇到 Finder / 系统设置 / 启动台图标在每次重启后都重新逐个渲染，且 `/Library/Caches/com.apple.iconservices.store` 时间戳每次登录都被重置，可以禁用会触发缓存清理的 `com.apple.appplaceholdersyncd`（写入 Data 卷，重启及同盘升级均保留）：
```sh
launchctl disable gui/$(id -u)/com.apple.appplaceholdersyncd
launchctl bootout gui/$(id -u)/com.apple.appplaceholdersyncd 2>/dev/null || true
```
如需恢复：
```sh
launchctl enable gui/$(id -u)/com.apple.appplaceholdersyncd
```

---

## 5. 上机验证与排查命令

### 5.1 检查 kext 与扫描输出状态
```sh
kmutil showloaded | grep -i vermilion
sysctl debug.phxscan_layout debug.phxscan_race_stat
sysctl debug.phxbo_ws_stat debug.phxbo_vram_stat
```
正常预期：
- `debug.phxscan_layout` 显示 `acquired 1`。
- `debug.phxscan_race_stat` 显示 `earliest lag 0, accepted flips forgotten 0, on-screen slot reported reusable 0, latchfix 1`。
- `debug.phxbo_ws_stat` 中 `limit_bytes=536870912`、`placed` 占比接近 100%。

### 5.2 检查 `Metal48R–Metal50R` 运行遥测（Release 版直接可见）
```sh
/usr/bin/log show --style compact --last 5m \
  --predicate 'eventMessage CONTAINS "NVMTL: WS VRAM pool" OR eventMessage CONTAINS "NVMTL: ws defer" OR eventMessage CONTAINS "WindowServer capture wait"'
```
正常预期：
- `NVMTL: WS VRAM pool: dedicated image recycle ON (96 entries / 128 MiB, async scrub)`
- `hit=` 持续增长，`scrub_ok=` 持续增长，**`scrub_fail=0`**
- `NVMTL: ws defer catch-up: drain #...` 正常触发，`timeouts` 接近 0

---

## 6. 免重启热开关与已知说明

### 6.1 免重启热开关
删除对应文件即可恢复默认开启：
- 关闭切空间 `NVCD_DEFER` catch-up 排水：
  ```sh
  sudo touch /Library/GPUBundles/nvmtl/ws-defer-drain-off
  ```
- 关闭 WindowServer 私有显存纹理复用池：
  ```sh
  sudo touch /Library/GPUBundles/nvmtl/ws-vram-pool-off
  ```

### 6.2 关于全屏空间切回时 Dock「往上顶一下」
从全屏空间（`FullscreenSpace`）切回普通桌面（`ManagedSpace`）时，macOS 会在横滑结束瞬间把 `Space Forces Hidden` 从 `1` 切回 `0`，再让 Dock 单独从屏幕底边滑出。这是 macOS 原生行为，并非驱动异常。

### 6.3 关于系统升级后的持久化
- `com.apple.appplaceholdersyncd` 禁用状态位于 Data 卷，就地升级系统后自动保留。
- `NVMTLDriver.bundle` 位于系统卷（SSV）目录，macOS 升级后系统卷会被重建，常规恢复 Vermilion 运行环境后只需重新安装对应版本的 `NVMTLDriver.bundle`（若跨大版本升级或 ABI 变动，请基于本分支重新编译）。

### 6.4 已知限制
- 系统 S3 睡眠/唤醒、GPU DP/HDMI 音频、多显示器完整扩展仍以上游进度为准，详见 [NAVI32.md](NAVI32.md) 与 [ROADMAP.md](../ROADMAP.md)。
