# B-03：surface-in 渲染通道内旁路 GPU 拷贝（2026-12-12 转正）

结论：B-03 已转正到线上插件（post-sign sha `589a952b…a665f6a4c`），并在真实拖动中实测生效——拖动窗口面
（1800×1136，静止布局 SHADER_READ）的 B-03 入口在拖中持续增长（8→60 次/45 s），返回值全部 0（已提交、无回退）。
同场景 CPU 大面上传从审计期的 ~19/s 量级降到 ≈2/s；桌面无看门狗、WS 连续 31 分钟稳定。剩余 CPU 上传是
同命令缓冲次序护栏（`_surfGpuIn`）下的设计内回退，非回归。

## 问题与机制

`nvmtl_surface_in_for_cb` 的 GPU 拷贝原先只在 `!cb->_c.in_rp` 时能记录（B-02）。拖动时大量脏绑定落在已开启的
渲染通道内（Vulkan 不允许 pass 内 transfer）→ 回退同步 CPU 上传（贴主线程，1–2 ms/次，4–16 ms 尾）。

B-03：pass 内改用一次性旁路命令缓冲（`nvmtl_surfin_host_async`，nvmtl_async_surfin.c），提交不等待。单设备队列
顺序 + 消费 cb 自身提交顺序保证拷贝先于使用；`up_token` 与读回/销毁/重传前的 `upload_barrier` 防悬垂。
两道防倒序护栏：`cb->_surfGpuIn`（本 cb 已填过的面 → 保 CPU 路径，维持旧语义）与入口布局门（仅
`VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL` 才走 B-03）。任何失败返回 -1 由调用方回退 CPU。

## 部署链（12-12 22:48）

- 构建 6a63fbee（1760880 B）→ 双子包（live + stage）各自 `codesign --force -s -`，签后二进制均
  `589a952b…`、CodeResources 不变 `1cc99d6e…`（签名为确定性，已验证两次独立签名逐字节相同）。
- `installed.sha256` 第 5 行换新；运行时收据按门控同款命令从 live 树重生成（17 行；diff 仅二进制 1 行）。
- 备份与回滚件 `$STAGE/promote-b03-20261212-224824/`（6 件字节级备份 + backup.sha256）。
- 前两次尝试均被自动回滚（① 复制 CodeResources 跨包验证失败——改为各自重签；② 收据 diff 预期写死 4 行，
  实际 CodeResources 跨版不变只有 2 行——校验放宽为 2 或 4 且路径白名单）。两次回滚都字节还原，
  现场无残留。
- 工具侧：`tools/validation/coldboot-verify.sh` EXPECT_SHA → `589a952b…`。

## 实测（WS pid 45885，dtrace pid-provider）

- 探针盲区：`nvmtl_vk_cmd_copy_buffer_to_image_layer:entry` 零命中但 B-02 日志证明其在跑——该符号在新构建里被
  内联，探针对 B-02/B-03 的拷贝点是盲的。权威探针是新增的 `nvmtl_surfin_host_async:entry/return`。
- 45 s 拖动窗：B-03 入口 (w=1800,h=1136,layout=5) 8→60；return rc=0 ×60；期间 CPU 上传同面 87 次、光标条
  72×614 若干。B-03 与 CPU 并存的原因是同 cb 已由 B-02 填过时的次序护栏回退（旧语义），以及可能的第二包装；
  属预期设计边界。
- 无回归：WS 45885 部署后连续 31 分钟；无 userspace_watchdog_timeout.spin / 新崩溃报告；recycling ON（4 knob 在）。

## 冷启验收（12-13 09:48，boot D6293E0D）

`coldboot-verify.sh` 全绿（0 FAIL / 0 WARN）：GPU_RUNTIME_READY（新收据在门控下通过）→ PRESENT_OBSERVED →
DISPLAY_PATH_READY → END 0（09:49:05）；4 knob conf 本 boot 重写、allow list 保持 held、WS 2396 载入 4 knob 插件；
早期 B-02 已拷 3 次、G13 6 行（正常开机量级）；无崩溃/看门狗。

## 待办

- 冷启通过后清理 `promote-b03-20261212-2245{14,31}`（失败轮备份）与 224824（转正回滚件，按惯例可留一版）。
- 若后续想把剩余 CPU 回退也吃掉，需要重新设计同 cb 较早 B-02 填充与新 seed 之间的次序（当前 CPU 上传同样是
  在消费 cb 之前执行，语义一致；B-03 直上会引入旧帧覆盖新帧风险）。
