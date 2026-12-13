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
- 第三轮（按键控 printa 的 30s 轮）尾部出现 **submits 衰减到 ~1–5/4s 而 presents 维持 ~52/s**
  的异常；本轮未复现（尾部仍 ~210–240/s）。两轮用户操作差异未能对齐（是否真正停手/悬停动画在
  光标下），**该异常未解释**，列为待查；但可确认 present 计数可脱离 RADV submit 独立存在
  （present 由插件/kext 路径驱动），**presents/s 不是合成负载的代理**。

## 判读

1. HiDPI@100Hz 活跃期，WS 的 RADV 提交面：~250–330 submits/s、~220–260 waits/s，全部带 fence、
   每笔 2–4 IB，CPU 提交成本 µs 级可忽略。
2. **fence 完成时长的一半量级为 8–17ms**（≈ 一个 100Hz 显示周期或更多），另 ~30% 在 0.5–1ms；
   GPU 流水在高占用状态持续运转，而非空闲突发。这与 "4K 合成是 ~10ms+ 级成本" 的推断相容，
   但不单独证明合成在该帧的关键路径上（样本按 wait 计，同一 seq 可被多线程等待，且非合成提交也
   进入同一分布）。
3. 与已测 CPU/展示面数据合并：主线程 callback ~7.5ms/帧 + CD 完成链 ~1.4+1.1ms + present ~1ms，
   若 GPU 合成分段 ~10ms 与 CPU 段部分串行，≈19ms/帧 ≈ 50fps 观测周期——量级自洽。
4. 下一步判别器（如需把 8–17ms 钉到 4K 合成这一笔）：
   - 按首 IB 字节数（`ib_bytes` at plan->ibs[0]+16）分档，或总 IB 字节；
   - 按 signal syncobj handle / fence BO 打标，把 drawable 的提交与等待关联；
   - 事件级 trace（非聚合）后与 presents 序列做逐帧相关。

## 证据文件

- 原始输出：`/tmp/dt_gpu.out`（轮 1 无标签）、`/tmp/dt_gpu2.out`（轮 2 带标签）、
  `/tmp/dt_gpu3.out`（轮 3，keyed printa 未带 key，明细不可用）、`/tmp/dt_gpu4.out`（轮 4）。
- 脚本：`/tmp/dt_gpu{2,3,4}.d|.sh`；均已归档 `~/.vermilion/gpu-fence-20261213/`（含 SHA256）。

## 边界

- dtrace pid 探针自带开销（每 submit/wait 若干 copyin+聚合），速率本身不受明显影响（presents 稳定）。
- 30s 窗口、单显示器、静态壁纸；拖窗为主，未覆盖视频/全屏 3D。
- busy 语义依据 sync 层代码（`ACD_SYNC_POLL_NS=20ms`，`backend_wait` 的 `!busy` 语义）；
  轮 2 的 done/busy 直方图打印歧义已由带标签轮 2/轮 4 排除。
