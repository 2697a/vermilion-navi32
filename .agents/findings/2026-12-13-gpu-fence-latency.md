# 2026-12-13 GPU 侧计时：RADV submit → fence 完成时长（WindowServer, dtrace）

**环境：** boot D6293E0D（12-13 09:48），WS pid 2396，HiDPI 1920×1080 UI @100Hz（4K backing），
静态壁纸（`choice.image`，DefaultDesktop.heic），async present 臂 armed（flip=0/scan=1，B-03 收据）。
目标：闭掉 "HiDPI ~50fps 剩余成本在 GPU 侧 4K 合成" 的末段归因——直接测 `acd_kext_submit`
到 fence 完成（`acd_kext_wait_seq` 返回 `busy=0`）的时长。

## 方法

dtrace pid 探针挂 WS（管理员弹窗内编译 + 运行，`kill -KILL` 收尾）：

- `acd_kext_submit:entry/return`：x86_64 参数 arg0=k、arg1=plan、arg2=&last_seqno；返回时
  copyin(arg2) 得 seq，记录 `ts[seq] = timestamp`（该 seq 即 plan 最后一笔 SubSubmit 的序号，
  fence chunk 只挂最后一笔）。`acd_cs_plan`：n_ibs 偏移 16、has_fence 偏移 20、n_waits 偏移 40、
  ibs 指针偏移 8；`n48n_cs_ib.ib_bytes` 偏移 16（32B/条）。
- `acd_kext_wait_seq:entry/return`：arg1=seq、arg2=rel_ns、arg3=&busy、arg4=&acd_wait_status{retired,emitted}。
  返回时读 busy（0=GPU 已退休，非超时）与 retired；对 `ts[seq]` 存在者记
  `latency = return_ts - submit_ts`，done 后清 `ts[seq]`。
- 常量对照：sync 层切片上限 `ACD_SYNC_POLL_NS=20ms`，busy=1 表示切片超时（未退休）；
  内核 WaitSeq 上限 2s。
- 计数：`acd_backend_wait_seq`（sync-provider 路径）；`acd_kext_wait_deadline`（AMDGPU_WAIT_CS
  ioctl 路径）——**后者全程 0 次调用**，WS 的 fence 等待只走 sync-provider。
- 参考事件：`nvmtl_vk_scanout_present:entry`（present 计数，用于分段）。

## 数据

### 轮 2（30s，带标签；标定 busy/done 语义）

4s 快照 | presents | submits ok | waits | 其中 done | busy | err | ret<seq
--- | --- | --- | --- | --- | --- | --- | ---
t+7 | 210 | 934 | 801 | 801 | 0 | 0 | 0
t+11 | 212 | 1233 | 930 | 930 | 0 | 0 | 0
t+15 | 233 | 1285 | 903 | 903 | 0 | 0 | 0
t+19 | 225 | 1292 | 930 | 930 | 0 | 0 | 0
t+23 | 204 | 1209 | 946 | 946 | 0 | 0 | 0
t+27 | 223 | 1162 | 886 | 886 | 0 | 0 | 0

- **wait_seq 全部返回 busy=0（GPU 已退休），零 busy 切片、零错误、retired≥seq 恒成立**。
  >2s 的时长仅个别 16.8–33.5ms 桶（≤1/快照，疑调度抖动）。
- 等待调用自身时长：~50% 在 0.5–1ms 桶，~20–24% 在 8.4–16.8ms 桶（=阻塞至退休才返回）。
- **submit→fence 完成 latency（done 样本）双峰**：8.4–16.8ms 桶约占 36–55%（多数快照 ~50–55%）；
  0.5–1ms 桶约占 26–48%；4.2–8.4ms ~1%；1–2ms ~3–9%；>16.8ms ≤1/快照。
- submit 调用 CPU 成本：16–32µs 为主（~65–70%），8–16µs 次之（~15–25%），最大个别 >64µs。
- presents 全程 ~52–58/s（diag 时用户按指示拖窗+静置混合，presents 密度不支持"空闲 26/s"状态被覆盖）。

### 轮 4（20s，1s 时序 + 大小档 + 按线程）

- **所有提交的 n_ibs 均为 2–4（唯一档 1209/1209、1097/1097、869/869）**——IB 数分不出大合成提交。
- 1s 序列（摘录）：presents 恒定 51–57/s 逐秒；submits 251→328/s（前 12s），随后 209–241/s；
  waits 与 submits 同步 210–260/s。
- 按 tid：submits 分布于 6 个线程（82513/93582/95536/94538/6435/94629），无单线程独占；
  presents 集中在其中数条。
- latency 分布与前轮一致：如 t+15 快照 8.4–16.8ms 422/859（49%）、0.5–1ms 384/859（45%）；
  晚段 0.5–1ms 占比升高（t+3 29% → t+15 45%）。
- 第三轮（按键控 printa 的 30s 轮）尾部曾见 submits 衰减到 ~1–5/4s 而 presents 维持 ~52/s；
  本轮未复现。**该衰减已在轮 5 归因为 dtrace 伪影**（见下），轮 3 尾段速率数据作废。

### 轮 5（30s，按 ib_bytes 分档；用户全程持续拖窗）

- 每笔 plan 的总 IB 字节（`n_ibs` × `ibs[i].ib_bytes`，i=0..3，守卫读取）只有 **512B–4KB**：
  分桶 [512,1K) ~35%、[1K,2K) ~55%、[2K,4K) ~10%，**无任何 ≥4KB 的顶层提交**（n_ibs 2–4，
  单 IB 仅 ~100–500B）。
- 按 ib_bytes 分两档（≤1K / >1K）各看 latency：两档**同构双峰**——如 t+3 档1：0.5–1ms 160/382、
  8.4–16.8ms 199/382；档2：0.5–1ms 104/526、8.4–16.8ms 286/526；t+11 同形（178/215、85/287）。
  **ib_bytes 判别器为负**：8–17ms 模态不与"大顶层 IB"绑定，属系统性队列/流水延迟，重内容走
  secondary/indirect buffer 或在此粒度不可见。
- 尾段 submits 计数再次衰减（→ ~20–30/s，presents 恒 ~52–60/s），且用户确认全程在拖。
  查 `.err`：轮 5 每间隔出现 `dtrace: N dynamic variable drops with non-empty dirty list`
  （N 从 120 递增到 522），轮 3 同（92→509），并各有一次
  `invalid address (0x10) in action #2 ... acd_kext_submit:return`。轮 2/轮 4 的 `.err` 为空、
  也无衰减。**根因：按 seq 建的关联数组（`ts[]/scl[]/sib[]`）中从未被 wait 的 seq 条目从不
  回收，动态变量空间耗尽后子句被整体丢弃**，submit/wait 计数假性衰减；present 子句简单不受
  影响。故轮 3/轮 5 尾段速率不可信，**"present 可脱离合成独立空转 / presents/s 非代理"的推断
  一并撤回**；两轮的主体数据（字节分档、双峰形状）取自存活样本，结论成立。
- 修复方向（若需再跑）：`#pragma D option dynvarsize=16m` + tick 内对 `ts[]` 做清理，
  且必须检查 `.err` 的 dropped 行数。

## 判读

1. HiDPI@100Hz 活跃期，WS 的 RADV 提交面：~250–330 submits/s、~220–260 waits/s，全部带 fence、
   每笔 2–4 IB，CPU 提交成本 µs 级可忽略。
2. **fence 完成时长的一半量级为 8–17ms**（≈ 一个 100Hz 显示周期或更多），另 ~30% 在 0.5–1ms；
   GPU 流水在高占用状态持续运转，而非空闲突发。这与 "4K 合成是 ~10ms+ 级成本" 的推断相容，
   但不单独证明合成在该帧的关键路径上（样本按 wait 计，同一 seq 可被多线程等待，且非合成提交也
   进入同一分布）。
3. 与已测 CPU/展示面数据合并：主线程 callback ~7.5ms/帧 + CD 完成链 ~1.4+1.1ms + present ~1ms，
   若 GPU 合成分段 ~10ms 与 CPU 段部分串行，≈19ms/帧 ≈ 50fps 观测周期——量级自洽。
4. 已试判别器：按 IB-count（轮 4）与按 ib_bytes（轮 5）分档均为负——WS 顶层提交全部 2–4 IB、
   ≤4KB，两档同构，8–17ms 属系统性延迟。剩余判别器：
   - 按 signal syncobj handle / fence BO 打标，把 drawable 的提交与等待关联；
   - 事件级 trace（非聚合，注意 dynvarsize）后与 presents 序列做逐帧相关。

## 证据文件

- 原始输出：`/tmp/dt_gpu.out`（轮 1 无标签）、`/tmp/dt_gpu2.out`（轮 2 带标签）、
  `/tmp/dt_gpu3.out`（轮 3，keyed printa 未带 key，明细不可用）、`/tmp/dt_gpu4.out`（轮 4）、
  `/tmp/dt_gpu5.out`（轮 5，ib_bytes 分档）。
- `.err` 判别：轮 3/轮 5 有 dynamic-variable drops；轮 2/轮 4 为空（无衰减）。
- 脚本：`/tmp/dt_gpu{2,3,4,5}.d|.sh`；均已归档 `~/.vermilion/gpu-fence-20261213/`（含 SHA256）。

## 边界

- dtrace pid 探针自带开销（每 submit/wait 若干 copyin+聚合），速率本身不受明显影响（presents 稳定）。
- 30s 窗口、单显示器、静态壁纸；拖窗为主，未覆盖视频/全屏 3D。
- busy 语义依据 sync 层代码（`ACD_SYNC_POLL_NS=20ms`，`backend_wait` 的 `!busy` 语义）；
  轮 2 的 done/busy 直方图打印歧义已由带标签轮 2/轮 4 排除。
