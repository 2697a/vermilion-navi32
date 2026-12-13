# 2026-12-13 GPU 侧计时：RADV submit → fence 完成时长（WindowServer；dtrace + 内核 GPUTime）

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

### 轮 6（30s，signal syncobj 打标 + present 逐帧关联；用户全程拖窗）

- **方法：** `acd_kext_submit:return` 读 plan->signals（ptr@48、n@56；元素 `struct acd_cs_sync`
  24B：u32 handle@0、u64 point@8、bool timeline@16），守卫读前 4 个并打包进 seq_hp0/hp1；
  `acd_kext_wait_seq:return` 按 seq→handle 归因 `@w_by_h[handle]=quantize(lat)`（每笔提交
  signal 2 个 handle，故每次等待同时计入"恒有"的 handle 3 与该帧 handle）；present 入口用
  该线程**最近未消费的 wait**（取用即清零）做逐帧门控归因：gate handle、门控 wait 时长、
  wait 返回→present 间隔。`dynvarsize=16m`；`.err` 空、无 dynvar drops、6 个 4s 窗 submits
  恒定 1167–1282/4s（无衰减，证实轮 3/5 尾段衰减确为伪影）。探针 /tmp/dt_gpu6.d/.sh。
- **信号结构：** 全部提交 `n_signals=2`、`has_fence=1`（fence_handle 恒 1）。每笔恒信号
  handle 3（全局）+ 一个帧 handle（常用 2/4/5/6/7；8+ 为每帧新建一次性 handle）。
- **逐帧门控（核心）：** present 前最后未消费 wait 的 handle 分布——
  t+3：h5=92、h6=85、h2=31、其他 5（共 213=presents）；t+15：h6=124、h5=86、h2=11；
  t+19：h6=125、h5=51、h2=34；t+23：h6=145、h5=31、h2=29 → **83–91% 的 present 由
  h5/h6（双缓冲帧 syncobj 乒乓）的门控 wait 放出**。
- **门控 wait 时长：** t+3 192/213（90%）@8.4–16.8ms、200/213 ≥4ms；t+15 220/221 ≥4ms
  （59@4–8ms + 161@8–16ms）；t+19 207/212、t+23 205/209 @8–16ms。
- **wait 返回→present：** t+3 163/212 ≤64µs、192/213 ≤131µs；t+15 164/221 ≤32µs ——
  门控 fence 一退休，present 在几十 µs 内立即提交。
- **按 handle 时长（t+3）：** h5 167/183、h6 81/95 @8–16ms（~90%）；h2 多数 @0.5–1ms；
  全局 h3 440/897 @8–16ms（=全体双峰，与轮 2–5 一致）。
- **判读：** 8–17ms 双峰的**长模态 = present 等待的帧 fence**：WS present 工作线程每帧阻塞在
  帧 syncobj 上等该帧最后提交的 GPU 工作退休，退休后立即 flip；~50fps 节拍=帧 fence 退休节拍，
  GPU 流水常驻深度≈1 个显示周期。结合轮 4/5（全部 ≤4KB、两档同构）——延迟为系统性队列占用，
  不绑大顶层 IB，与「GPU 侧 4K 合成 ~10ms+ 常驻」相符。
- **边界：** handle 块重叠（每次等待同时计入 h3+帧 handle，各块互不独立）；present 门控为
  "最近未消费 wait"启发式（1:1 覆盖已由 gate 总数≈presents 验证）；未区分该 fence 是 drawable
  完成还是 swapchain acquire（按时机推断为完成门控：submit 后 8–16ms、退休即 present）。

### 轮 7（30s，生产者提交身份指纹；用户全程拖窗）

- **方法：** submit 入口增读 plan->waits（ptr@32、n@40），按 signal[0] 帧 handle 记录生产者 tid
  （`@prod_tid[h0,tid]`）；present 入口把该线程最近未消费 wait（gate）与本线程最近一笔提交
  （`ls_t/ls_h`）配对 → `@p_sub_h/@p_sub_gap`；尝试读 `ibs[0].va_start` 处首个 PM4 dword 做操作码
  指纹。`dynvarsize=16m`，四个 8s 窗 submits 人均 ~300/s（无衰减）。
- **IB 内容指纹失败（边界）：** `va_start` 是 GPU VA（0xffff8001…，对应 n48n_info.va_high_first=
  0xFFFF8000_00000000），dtrace `copyin` 不可读——.err 每笔 submit 报
  `invalid address (0xffff80010002b000) ... acd_kext_submit:entry`；操作码/首 IB 字节聚合全 key 0
  作废。错误发生在该读取动作处，其前的指纹（handle/tid/waits 计数）均已生效。
- **n_waits=0（全体提交，三段快照一致）：** WS 的 RADV 提交从不携带 waits——排序全在用户态
  wait_seq（与"等待全走 backend_wait_seq"互证）。即不存在"带 acquire-wait 的提交"这种身份，
  生产者只能按"谁 signal 了该 fence"判定。
- **信号结构复证：** n_signals=2，signal[1]≡handle 3（2492/2492）；signal[0]=帧 handle。
- **生产者面（t+15 窗，按 signal[0] 分区）：** 门控主角 h5/h6 **几乎只由 5 个 worker 池 tid
  signal**（115081/125269/125938/126128/134645；tid 6435 各窗仅 3–9 笔 <2%）；h2 也仅 worker；
  h4 由 6435（236/676≈35%，其余两窗 44–49%，≈0.5–1 笔/帧）与 worker 池共同 signal；
  一次性 handle 8–20 仅部分窗口出现、之后收回 → 瞬时同步对象。6435 角色未验证（疑 WS 主线程）。
- **present 前本线程最后一笔提交：** t+7 h4=360/h2=53/h5=2、t+15 h4=276/h2=142/h5=20/h6=4、
  t+23 h4=279/h2=147/h5=36；submit→present 间隔 8–16ms 主桶（427/436、449/459）——present 线程
  "提交→等 8–16ms→present"，与其门控 wait 起点同拍。
- **等待面（t+15，按 seq 首 handle 分区，四块恰为全体 1724 的划分；h3 块=全体因每笔同时计入）：**
  h5 356（323 @8–16ms）、h6 251（244 @8–16ms）、h4 631（303 长 + ~328 个 ≤2ms 短桶，双峰）、
  h2 441（291 @0.5–1ms + 110 长，双峰）。
- **判读：** 门控 fence h5/h6 的生产者=**present 工作线程池自身的提交**，非 tid 6435 的 h4 提交、
  也非外部 swapchain acquire。结合轮 6（h5/h6 乒乓、退休即 present）——"drawable 完成 vs acquire"
  二选一证据指向 **drawable/帧提交完成**：帧 fence 由池内提交 signal、双槽轮转，每帧
  池提交 GPU 工作 →（8–16ms GPU 执行）→门控 wait 退休→present。h2/h4 的短桶等待为同池的
  帧内序同步（非门控）。
- **遗留（已由轮 8 完成，见下）：** 具体门控 seq 的逐笔生产者链接（`s_tid[seq]` + "gate seq 是否即
  本线程最后提交"）。

### 轮 8（30s，门控 seq 逐笔生产者链接；用户全程拖窗）

- **方法：** 在轮 7 基础上加 `s_tid[seq]=tid`（submit:return），wait 返回时记 `lw_sq[tid]=seq`；
  present 入口判定 gate seq 的生产者 tid、是否等于 present 线程、`ls_sq[tid]==lw_sq[tid]`（gate 是否
  即本线程最后一笔提交）。IB 内容读取已移除，`.err` 空；1s 行齐全，三窗均 ~290–330 subs/s、
  230–270 waits/s、52–57 presents/s。
- **门控与生产者（三窗同构）：**
  - gate handle：t+7 h6=248/h5=97/h2=82；t+15 h6=236/h5=174/h2=25；t+23 h6=257/h5=182/h2=11
    → **h5/h6 占 80–89%**，h2 次之（5–19%）。
  - gate 生产者**只出现 5 个 worker 池 tid**（本轮池代号 205699/205701/234134/234136/234876；
    轮 7 的 115081 系已换代，tid 6435 仍常驻）：单窗 45–122 笔/线程，每线程产出 h6/h5/h2 混合。
  - **门控 fence 的生产者 ≠ present 线程：t+7 346/431（80%）、t+15 411/436（94%）、
    t+23 439/454（97%）**；同线程时 gate seq 几乎总等于该线程最后一笔提交（84/85、25/25、15/15）。
  - present 前本线程最后一笔：h4 占 79–95%（339/431、404/436、430/454），其余 h2/h5/h6；
    间隔 4–16ms（8–16ms 主桶）。
  - h4 生产者：6435 326（43%）+ 池 438（57%），复证轮 7 的 35–49%。
- **判读：** 门控 fence 是 **WS 池内"该帧最后一笔 GPU 工作"的完成信号**——由池中任一 worker 的提交
  产出，present 线程只是等待者（80–97% 跨线程）；同线程少数=「谁最后提交谁 present」的偶合。
  **"drawable 完成 vs swapchain acquire" 二选一终结于 drawable/帧提交完成**：生产者是池内 RADV
  提交、等待时长=GPU 退休时长（4–16ms）、退休后几十 µs 内 flip。每帧结构：池提交帧工作（信令
  h5/h6 双槽乒乓）→（4–16ms GPU 执行）→任一 present 线程等到退休→flip。
- **遗留：** h5/h6 交替与具体帧号的一一对应未直接验证（需事件级 trace，非聚合）；门控归因本身
  已闭环。

### 轮 9（30s，事件级逐帧 trace：gate 与帧的对应；用户全程拖窗）

- **方法：** 事件级 printf + 离线对齐——submit 记录 seq/生产者/信号句柄；wait 返回输出
  `W ts tid seq lat h`；present 入口输出 `P ts tid gate_seq gate_h gate_lat producer_tid last_submit_seq`。
  **探针 bug：** last_submit_seq 字段恒 0（精简时漏掉 ls_* 赋值），本轮 lsq 不可用、相关对账作废；
  其余字段有效（轮 8 的 ls_* 数据不受影响）。`.err` 空；1416 presents/28.0s=50.6/s；W 行 5895。
- **核心结果 1——没有 h5/h6 逐帧乒乓：** gate handle 分布 **h5=1328（93.8%）、h6=63（4.4%）、h2=21（1.5%）、
  h4=3、h7=1**；相邻帧同 handle 89.8%；h5 连续段最长 132 帧；h5-only 子序列相邻交替仅 7.2%，
  lag-2 重复 92.7%；奇偶映射无结构。**轮 6–8 聚合里的 h5/h6 混合=运行期句柄绑定重绑定的过渡段，
  不是双缓冲逐帧轮转。**
- **核心结果 2——帧↔fence 由 seq 一一对应：** 1416 presents 有 1416 个不同 gate seq、100% 严格递增、
  步长中位 4（2–9）——每帧的帧完成 fence 是**同一角色句柄上的新 seq**；句柄号是运行期绑定
  （本窗稳态=h5；轮 6–8 的 h6 主导=同一角色绑定在 h6 的时段）。
- **过渡形态：** h6 门控的 63 帧链尾**全部**为 `h4→h5→h6`（h5 等待中位 10.07ms、h6 10.01ms，先后都等）
  ——绑定切换帧把新旧两个角色 fence 都等一遍；h2 门控的 21 帧链长=1（只有拷贝等待，无帧 fence 等待）。
- **每帧时间线（相对上一 present，中位；帧间隔 19.25ms）：** 拷贝等待（h2）返回 **+0.60ms**；
  本线程 GPU 提交（h4 信号）**≈+8.7ms**；帧末提交（h5 信号，另一 worker）**≈+8.9ms**；
  h4 等待返回 **+18.32ms**；h5 等待返回 **+19.27ms ≈ present 时刻** → GPU 工作 ~10ms 贴满 19.25ms 周期，
  退休即 flip。
- **等待链：** slot0（门控）h5 1328/1416；slot1 h4 1327（中位 9.64ms）；slot2（=present 内拷贝等待）
  h2 1261（中位 0.56ms）；last-W==gate 1416/1416 自洽。
- **判读：** 修订轮 6 的"双缓冲乒乓"：实为**单帧完成角色信号量 + 每帧新 seq**；present 门控=等该帧
  最后一笔 GPU 提交退休（10ms 级），退休即 flip。h5/h6 是同一角色的不同绑定实例，切换时过渡帧双等。
- **边界：** 单个 28s 拖窗窗、静态壁纸；lsq bug 使"h4 等待是否本线程提交"本轮不可复核（待需要时补测）；
  句柄号分配顺序不可跨会话推断。

### 轮 10（内核 GPUTime 逐笔 trace，A/B：1x vs HiDPI；用户全程拖窗）

- **方法（内核侧，非 dtrace）：** `debug.phxgpu_time_on=1` + `debug.phxgpu_trace=1`（b157/b158；
  vermilion-boot `phx_gputime.cpp` / `phx_queue.cpp gpuSubmit`）。每笔用户提交在 IB 前/后各插一个
  GPU 时间戳（top/bottom-of-pipe，SMUIO GOLDEN_TSC 100MHz），记录 队列/ctx/CPU 入队时刻/start/end/
  IB dwords/IB 数 于 4096 环；`debug.phxgpu_trace_dump` 读文本、`debug.phxgpu_time` 读聚合、
  `debug.phxgpu_time_reset` 清零。一次管理员弹窗脚本：enable → 35s（用户持续拖窗）→ dump → disable；
  两臂各一次（A=1x 2560×1440@100Hz；B=HiDPI UI 1920×1080@100Hz / 3840×2160 backing）。
- **样本：** 环各保留最后 4096 笔。A 总量 21,386 笔/35s（窗口 6.31s，649/s）；B 总量 10,817 笔/35s
  （窗口 ~13.2s，309/s）。均为 gfx 队列、ctx=1 WS pid 2396（B 另含微量 DisplaysExt/SecurityAgent，
  <0.3%）。帧切分=以 dur>2.5ms 的"大提交"为界（离线 `/tmp/analyze10d.py`）。
- **核心 A/B（中位）：**
  - 帧周期：A **10.00ms**（p10–p90 9.69–10.32，100fps 满帧）；B **20.77ms**（15.67–27.91，抖动大，48.1fps）
  - GPU 忙/帧：A **5.15ms（51.2%）**；B **15.16ms（68.5%）**；35s 聚合占空 A 47.8%、B 69.5%
  - 大提交（两臂同为 dw=168、2 IB 的同尺寸命令列表，唯一变量是面尺寸）：
    A **3.55ms**（3.25–3.80）→ B **11.86ms**（10.12–14.18）；像素 2.25×、时间 3.34×；
    有效带宽（ARGB 读写双程）A ≈ 8.3 GB/s → B ≈ **5.6 GB/s**
  - 周边像素相关提交（每笔）：472dw 0.18–0.46 → 1.11ms；520dw 0.26 → 0.94ms（3.4–3.6×）；
    **136dw 两臂恒定 0.53ms**（与像素无关的每提交固定成本）
  - B 每帧构成：168dw 大 pass ~9.7ms + 472/520dw ~2.0ms + 136dw ~0.55ms + 小笔 ~0.1ms ≈ 15.2ms
- **判读：** 见判读第 5 条（含对轮 9 占空口径的更正）。
- **边界：** trace 使每笔提交多两个 end-of-pipe 事件 + 3 次 GOLDEN_TSC 读（仅追踪期，逐笔 µs 级扰动）；
  TraceRec 无 fence seq——与轮 5–9 的句柄/seq 只能按时间与结构对齐，不能逐笔 join；
  168dw pass 的 IB 内容（GPU VA）不可读，pass 语义（合成 or 转换）未直证；单显示器/静态壁纸/拖窗负载。

### 轮 11（提交指纹 userland↔kernel 1:1；调用栈定位 168dw pass 出处）

- **方法（双通道，一次弹窗）：** dtrace pid 2396 探针挂 `acd_kext_submit:entry/return`
  （copyin plan：n_ibs@16、has_fence@20、ibs@8、每 32B 偏移 16 的 ib_bytes，守卫读前 4 个 IB），
  每笔成功提交打 `S ts tid seq nib hf tot b0..b3`；对指纹 `nib==2 && tot==672` 另打 `BIG` +
  **ustack(20)**。同一 30s 窗内同时开内核 GPUTime（`time_on/reset/trace=1`，`kill -KILL` 后 dump）。
  用户全程拖窗。
- **指纹 1:1（正面）：** userland 7,635 笔/28.0s；`(2 IB, 672 B)` 恰 1,229 笔（~44–45/s），
  **ib_bytes 对 100% 唯一：`(224, 448)`**（56dw+112dw 两条 IB）。内核环（最后 4096 笔，窗口
  12.92s）`(2 IB, dw=168)` 591 笔 = 45.7/s；userland 同窗（最后 4096 笔，14.85s）665 笔
  = 44.8/s——**速率差 2% 内，指纹逐笔对应成立**。
- **提交面分布（userland tot）：** 1888B/472dw 4009（134/s）、544B/136dw 1400、**672B/168dw
  1229**、2080B/520dw 587、1824B/456dw 139、其余零散。presents 标记 465–499/10s（~50/s）。
- **内核侧大 pass 时长：** 91% 落 10–14ms（中位 12.12ms、p90 13.2ms、max 18.2ms）；另有
  ~29 笔 0–8ms 短尾（非拖窗时刻/静置帧，未单独证）。
- **调用栈（1,229/1,229 完全一致，从内到外）：** `acd_kext_submit` ← `acd_ioctl` ←
  `ac_drm_cs_submit_raw2` ← `radv_amdgpu_winsys_cs_submit` ← `radv_queue_submit` ←
  `vk_queue_submit_final` ← `vk_queue_submit` ← `vk_common_QueueSubmit2` ←
  `vk_common_QueueSubmit` ← `nvmtl_vk_submit_begin_at` ←
  `-[NVMTLCommandBuffer(EventSubmission) nvmtlSubmitAhead]` ← `nvmtl_gsub_ahead_pass` ←
  `__nvmtl_pump_buffers_block_invoke_2` ← libdispatch（`_dispatch_call_block_and_release` /
  `_dispatch_lane_serial_drain` / `_dispatch_workloop_worker_thread` / `pthread_wqthread`）。
- **生产者：** 6 条线程（263786/264810/264811/265687/270715/270716，各 134–267 笔）=
  libdispatch workloop worker 池，执行插件自身的 submit-ahead 泵。
- **判读：** 168dw pass 是 **WindowServer 合成器（Metal 编码）的整帧命令缓冲**，经 Metal 插件
  `nvmtlSubmitAhead`/`nvmtl_gsub_ahead_pass` 的 **submit-ahead 泵**（后台 dispatch workloop）
  提交到 RADV gfx 队列——不是 RADV 内部拷贝/blit、不是 present/scanout 提交、也不在主线程编码。
  即轮 10 的 ~12ms GPU 段就是 4K 整帧合成 pass 本身；RADV 执行效率（5.6 GB/s 有效带宽）是该
  pass 的成本所在，成为 HiDPI 吞吐的下一个杠杆。
- **边界：** IB 内容（GPU VA）不可读，pass 内部着色/混合语义未直证（栈只证明"谁的、哪条路径"）；
  ustack 20 帧内 WS 侧已剥离但泵内符号完整；单 28–30s 窗、静态壁纸、拖窗负载。

## 判读

1. HiDPI@100Hz 活跃期，WS 的 RADV 提交面：~250–330 submits/s、~220–260 waits/s，全部带 fence、
   每笔 2–4 IB，CPU 提交成本 µs 级可忽略。
2. **fence 完成时长的一半量级为 8–17ms**（≈ 一个 100Hz 显示周期或更多），另 ~30% 在 0.5–1ms；
   GPU 流水在高占用状态持续运转，而非空闲突发。这与 "4K 合成是 ~10ms+ 级成本" 的推断相容，
   但不单独证明合成在该帧的关键路径上（样本按 wait 计，同一 seq 可被多线程等待，且非合成提交也
   进入同一分布）。
3. 与已测 CPU/展示面数据合并：主线程 callback ~7.5ms/帧 + CD 完成链 ~1.4+1.1ms + present ~1ms，
   若 GPU 合成分段 ~10ms 与 CPU 段部分串行，≈19ms/帧 ≈ 50fps 观测周期——量级自洽。
4. 已试判别器：IB-count（轮 4）与 ib_bytes（轮 5）皆负——WS 顶层提交全部 2–4 IB、≤4KB，
   两档同构；**signal syncobj 打标（轮 6）为正面结果**——present 门控 wait 集中在 h5/h6
   （帧完成角色句柄；轮 9 修订：非乒乓，单角色+每帧新 seq），其中 ~90% 为 8–16ms，wait 退休后
   ≤64µs 即 present。即 8–17ms 双峰的长模态就是 present 等待的帧 fence 退休时间；50fps=该 fence
   的退休节拍。**生产者身份（轮 7）为正面结果**：门控 h5/h6 由 present 工作线程池自身提交 signal
   （n_waits 恒 0），指向 drawable/帧提交完成而非 acquire。**逐笔生产者链接（轮 8）完成**：80–97%
   的 present 门控 fence 由**另一条** worker 线程的提交 signal；同线程时 gate seq 几乎即其最后一笔提交。
   **轮 9 事件级修订：** 帧↔fence 由 seq 一一对应（1416/1416 唯一、严格递增、步长中位 4）；h5/h6
   混合为绑定切换过渡（切换帧 h4→h5→h6 双等），非双缓冲轮转。门控归因闭环。
5. **轮 10（内核 GPUTime 逐笔 A/B）为正面结果：~10ms GPU 段 = 一笔 168 dword 的全帧 pass，
   以 ~5.6–8.3 GB/s 有效带宽执行**（ARGB 读写双程口径；本卡本地显存实测 823–837 GB/s → 用掉约
   1/100–1/150；且效率随 4K 反而下降：1x 8.3 → HiDPI 5.6 GB/s）。同尺寸命令列表（dw=168、2 IB）
   两臂唯一变量是面尺寸：3.55ms @2560×1440 → 11.86ms @3840×2160（像素 2.25×、时间 3.34×）。
   周边像素相关提交同步放大 3.4–3.6×/笔（472dw 0.18–0.46→1.11ms；520dw 0.26→0.94ms），
   而 136dw 提交两臂恒定 0.53ms——与像素无关的每提交固定 GPU 成本（与 RELEASE_MEM 全 GL2
   WB/INV、管道排空一致的签名，未单独证）。
   **同时修正轮 9 的占空口径（事实前提更正）：** 轮 9 由 fence 延迟推得的 "GPU 段 ~10.3ms、
   占空 ~54%（近一半闲置）" 只覆盖帧尾两笔提交的在途时间，低估了帧内更早的 GPU 工作。
   内核逐笔实测：HiDPI 帧周期 20.77ms、GPU 忙于帧内 15.16ms（68.5%；35s 聚合 69.5%），
   1x 帧周期 10.00ms、忙 5.15ms（51.2%；聚合 47.8%）。"串行、非吞吐饱和" 方向不变（HiDPI 仍
   有 ~31% 空闲），但真实构成是：大 pass ~9.7ms + 周边像素缩放提交 ~2.6ms + 固定提交成本
   ~0.55ms。硬件能力佐证不变：本地 BO 拷贝 823–837 GB/s、present 拷贝 ~1ms、1x 100fps 满帧。
6. **轮 11（提交指纹定位）为正面结果：** 168dw pass 与 userland `(2 IB, 672 B, ibs 224+448)`
   逐笔 1:1（速率 45.7 vs 44.8/s），调用栈唯一且泵内完全符号化——该 pass 由 **Metal 插件
   submit-ahead 泵**（`__nvmtl_pump_buffers_block_invoke_2` → `nvmtl_gsub_ahead_pass` →
   `nvmtlSubmitAhead` → `nvmtl_vk_submit_begin_at` → vkQueueSubmit → RADV → acd_kext_submit，
   生产者为 6 条 libdispatch workloop 线程）提交。归属：**WindowServer 合成器整帧命令缓冲的
   异步泵提交**，非 RADV 内部路径、非 present/scanout、非主线程编码。下一个杠杆 = 该 4K 合成
   pass 在 RADV/硬件上的执行效率（当前 5.6 GB/s 有效带宽）。

## 证据文件

- 原始输出：`/tmp/dt_gpu.out`（轮 1 无标签）、`/tmp/dt_gpu2.out`（轮 2 带标签）、
  `/tmp/dt_gpu3.out`（轮 3，keyed printa 未带 key，明细不可用）、`/tmp/dt_gpu4.out`（轮 4）、
  `/tmp/dt_gpu5.out`（轮 5，ib_bytes 分档）、`/tmp/dt_gpu6.out`（轮 6，signal syncobj +
  present 门控逐帧关联）、`/tmp/dt_gpu7.out`（轮 7，n_waits=0 + 生产者 tid/handle 指纹）、
  `/tmp/dt_gpu8.out`（轮 8，门控 seq 逐笔生产者链接）、`/tmp/dt_gpu9.out`（轮 9，事件级逐帧
  P/W 行；lsq 字段恒 0 作废）。
- `.err` 判别：轮 3/轮 5 有 dynamic-variable drops；轮 2/轮 4/轮 6/轮 8/轮 9 为空；轮 7 仅 GPU-VA
  copyin invalid address（IB 内容指纹失败，非 dynvar drops）。
- 脚本：`/tmp/dt_gpu{2..9}.d|.sh`；均已归档 `~/.vermilion/gpu-fence-20261213/`（含 SHA256）。
  轮 9 离线分析脚本 `/tmp/analyze9{,b,c,d}.py`。
- 轮 10（内核 GPUTime）：原始 `/tmp/gputime10.{trace.txt,time.txt,open,done}`（1x 臂）、
  `/tmp/gputime11.*`（HiDPI 臂）、运行脚本 `/tmp/gputime_run1{0,1}.sh`、读取器
  `/tmp/gputrace_reader.c`、离线分析 `/tmp/analyze10{,b,c,d}.py`；全部归档
  `~/.vermilion/gputime-20261213/`（含 SHA256 与 `ab_analyze.txt`）。开关已还原为 0/0。
- 轮 11（提交指纹 + 内核 trace 双通道）：`/tmp/gpufp11.{dt.out(2.0MB),trace.txt(266KB),time.txt,
  open,done,check.err(空)}`、探针 `/tmp/dt_gpu11.d`、运行脚本 `/tmp/gpufp_run11.sh`、离线分析
  `/tmp/analyze11.py`；归档 `~/.vermilion/gpufp-20261213/`（含 SHA256）。sysctl 已还原 0/0。

## 边界

- dtrace pid 探针自带开销（每 submit/wait 若干 copyin+聚合），速率本身不受明显影响（presents 稳定）。
- 30s 窗口、单显示器、静态壁纸；拖窗为主，未覆盖视频/全屏 3D。
- busy 语义依据 sync 层代码（`ACD_SYNC_POLL_NS=20ms`，`backend_wait` 的 `!busy` 语义）；
  轮 2 的 done/busy 直方图打印歧义已由带标签轮 2/轮 4 排除。
