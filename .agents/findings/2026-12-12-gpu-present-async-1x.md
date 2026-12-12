# 2026-12-12 GPU present 异步路径 1x 臂收口（性能线第 1 项）

结论先行：**异步 GPU present 已在生产栈持续接管；HiDPI 与 1x 两臂均实测通过。** 1x 臂
6s dtrace 200/200 成功（rc 全 0），几何全部 2560x1440 pitch 10240 exact copy、sid 1/6
双面乒乓；用户目验（拖窗/滚动/动画）无花屏、闪烁、撕裂，22:0x 签收。12-08 挂起的
"1x+flip=0 测试"到此收口，无需改动代码。

## 12-08 结论的修订

当时"live 启用未接管"的两个否决点（几何严格相等 HiDPI 4K≠1440p；`debug.phxfb_flip=1`
挡 acquire）此后已被解决：router v2 每 boot publish flip=0，12-12 的 CDCOPY/async 改动让
HiDPI 下也走 exact-copy 呈现（CoreDisplay 的 1440p display surface，4K 面不进 present）。
本条取代旧结论。

## 生产武装（boot 613AF1FB，冷启）

- router：`$base/phxboot-gpupresent` 旗标 → prepare 写 4 行 conf、删 ws 文件 →
  publish 四个 sysctl（`phxfb_flip=0`/`phxscan=1`/`phxscan_latchfix=1`/
  `nvaccel_iop_skipforeign=1`）→ 建 `ws-gpu-present`/`ws-gpu-present-async` →
  `ARMED`（21:46:35）。失败一律非致命，回 CPU 拷贝臂。
- `debug.phxscan_layout`：plane 2560x1440 pitch 2560 px acquired 1。

## HiDPI 臂（21:46–21:58，切换前）

- WS 2414：`ws gpu present: ON - 2560x1440` + `async ON` + CDCOPY=1。
- 累计 44,174 presents / 3 dropped；24000 里程碑：copy+wait 871µs、flip 4µs、
  flicker probe 0µs、present gaps 84% <16ms @100Hz。
- 对照旧 CPU 拷贝臂（~6ms/帧、1x 100Hz gap2=48%），present 成本已不在关键路径。

## 1x 臂（21:59 起）

- 用户切 UI 至 2560x1440@100Hz；`system_profiler` 确认 `Resolution 2560x1440`、
  `UI Looks like 2560x1440 @100Hz`；plane 不变、acquired 保持、WS 进程未换。
- 模式重配瞬间内核拒了一次 present：`plane lost (present refused)` → OFF（restore
  NOT verified）→ 2s 后 `restart 1` → ON 2560x1440（旧平面下 44174 presents / 3
  dropped）。重启配额 50 次用掉 1 次，属设计内交接。
- 6s dtrace（`nvmtl_vk_scanout_present` entry/return，kill -KILL 收尾）：
  **200/200 rc=0**，≈33/s（空闲桌面按需呈现）；几何全部 `2560 1440 10240`，
  sid 1/6 乒乓。证据存 `~/.vermilion/gpu-present-1x-20261212/dt_geom.{sh,out}`。
- 无崩溃报告；acquired 1；sysctl 武装不变；目验通过。

## 遗留与后续候选

- kext 的 console CPU 拷贝**已经 idle 化**（既有机制，无需新代码）：`performTransaction` 在
  `debug.nvaccel_iop_skipforeign=1` 时调用 `PHX_FB_FN_SCAN_FOREIGN` → `scanForeign()`
  读 HUBP0 当前前地址，只要不是 A（console）/B 即跳过（nvrm-accel.cpp:1526-1544、
  phxfb.cpp:892-907）；router 每 boot 武装该 knob。2026-12-12 22:0x 实测：
  `nvaccel_iop_skipped_foreign` ~100/s、`nvaccel_iop_src_surf` 不增、`iop_copy_us_sum`
  冻结（6.39s 全部来自接管前启动期）。此前"console 拷贝仍白烧 ~39/s"的说法是误读
  （`iop_ok` 把 skip 也计入）。
- 3:2 compute（scan_scale.comp）仍只在 CDCOPY=0 时有输入；生产 conf 恒 CDCOPY=1。
- `nvlog` 里程碑 8 次去重后静默（24000 presents 后不再打印），活体取证须 dtrace。

## 复测命令

```
# /tmp/dt_geom.sh（重建）：
sudo dtrace -q -p <WindowServer pid> -n '
pid$target::nvmtl_vk_scanout_present:entry  { printf("E %u %u %u sid %u\n", arg3, arg4, arg5, arg1); }
pid$target::nvmtl_vk_scanout_present:return { printf("R %d\n", (int)arg1); }'
# 6s 后 kill -KILL（dtrace 正常退出会挂）。
```
