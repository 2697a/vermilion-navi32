# vsync / page flip / GPU fence / DCN 3.2 适配审计（2026-12-12，RX 7700 XT box）

范围：`vermilion-boot`（DCN 3.2 扫描/flip/IH）、`vermilion-accel`（PhxAMDFB VBL tick、NVAccel IOP、surface-ready）、`metal-plugin`
（GPU present、surface-in）。全部结论有源码坐标或活机计数；标 (unverified) 的除外。

## 判定

四条链路无功能性故障。两处结构性「CPU 代劳」：插件合成面 surface-in 的 CPU 上传（热路径），kext CPU 扫描
拷贝/3:2 缩放（当前稳态被 GPU present 旁路，属回退路径）。最大结构偏差是 VBL 为软件 timer tick（显示引擎
vblank IRQ 未启用），实测健康。

## vsync：软件 VBL tick（非硬件 vblank 中断）

- phxfb.cpp:54-66 设计：thread_call 按实测帧周期触发（measureRefresh :663-681 读 OTG H/V total + frame
  counter），提前 1.5 ms 分阶段重定时（XNU coalescing 规避，≤50 µs 精度），lockToPipe :686-704 把下一次
  tick 锁到 OTG0 vblank start（1/4 帧窗口内）。
- 显示 IRQ 不订阅：phx_ih_irq.cpp:57-59 只开 CP/ME EOP TIME_STAMP；OTG/HUBP 中断未用。
- 活机：vbl_n +502/5 s（100.4 Hz），迟到均值 64 µs、峰值 432 µs，handlers=2、procs≈2/tick —— 健康。
- 风险：相位精度依赖内核 timer 唤醒；负载下迟到增大会直接推迟 WS 合成节拍（呈现为 >16 ms 间隙）。

## page flip：MMIO HUBPREQ + 轮询完成

- 提交：phx_scan.cpp:44-55 scanFlipLocked（FLIP_CONTROL immediate 位 + ADDR_HI/LO，Linux hubp3 时序）；
  不等待 latch，present 即返回（:279-340），槽位三缓冲、无空闲槽丢帧（活机 0 dropped/15000）。
- 完成检测：:57-77 scanPollLocked 轮询 FLIP_CONTROL bit8 + EARLIEST_INUSE；每帧 status 驱动记账，
  50 ms watchdog（:102-123）只负责恢复/看门，不参与正常路径。
- acquire 纪律：:221-222 要求 console A 在屏且 flip 空闲（debug.phxfb_flip=0）；restore 忙等 500×100 µs
  + 即时 flip 兜底（:80-100，最坏 ~51 ms CPU spin，罕见路径）。
- 活机：flip 5 µs avg；present copy+wait 1826 µs；间隙 <16 ms 11807、<33 ms 1621、>100 ms 203（自 18:41 起
  15000 帧，长尾多为应用启动）。
- phxfb 自己的 A/B flip（flipWaitLocked :737-760）在 vblank 前 300 µs 内 IODelay(20) 小忙等——当前 flip=0
  不用。

## GPU fence：EOP 中断 + surface-ready 补偿 + Vulkan fence

- 队列 fence：phx_wait.cpp:47-179 doWaitSeq：前 20 µs spin → EOP IRQ 睡眠（gFenceEvt，2 ms deadline
  兜底）→ 50 µs 定时步；EOP 由 ihDrain/irqFilter 记录并 thread_wakeup（phx_ih_irq.cpp:128-133, :192-213）。
- Apple 原生「平面 surface 最后一次 GPU 写等待」在本栈不触发（phx_scan.cpp:28-30 注释）→ 替代：插件 commit
  时打 pending、GPU 完成打 ready，swap 端 nvSurfWaitReady 等标记（nvrm-accel.cpp:1970-2036，100 ms 上限，
  超时保留旧画面 + iop_timeout_skip）。活机 surface_gpu_on=1，稳态 waits=0（IOP 不走拷贝）。
- GPU present 的拷贝用 Vulkan fence 同步等待（nvmtl_scanout.c:359，1 s 上限）；CPU 在 nvmtl.execution 线程
  等 GPU，不是干活。
- flushBos（clflushopt 全 BO 遍历，phx_wait.cpp:8-45）当前关闭（debug.phxbos_flush=0）。

## CPU 代劳 GPU 清单（重点）

1. **插件 surface-in CPU 上传**（热路径）：NVMTLObjects.m:1395-1440。host-backed 面只查 busy stamp；其余非
   VRAM-current 就 IOSurfaceLock + nvmtl_vk_image_write CPU 拷进私有镜像。4K HiDPI 合成面 ~5 ms/帧
   （12-12 17:1x spindump 实测；surface-in 是 update_display_callback 主成本之一）。VRAM-current 跳过机制
   存在（:1414-1420）但未覆盖合成目标。这是当前最值得 GPU 化的项（vkCmdCopyBufferToImage 或扩大
   VRAM-current 覆盖）。
2. **kext CPU 扫描拷贝/3:2 缩放**：nvrm-accel.cpp:1511-1769（nvIopCopyFrameNT / nvIopScale3x2 SIMD，
   movnti + sfence）。当前稳态被 GPU present 旁路：performTransaction 见 HUBP0 扫 slot → 调
   PHX_FB_FN_SCAN_FOREIGN → 跳过（:1525-1540）。活机 skipped_foreign +51/s（=每帧）、copy_us_sum 冻结。
   仅在无 GPU present（登录窗、插件 OFF、模式切换窗口）时运行，属回退路径；GPU 拷贝引擎可做，但设计上
   依赖 CPU 读后 fence 保证像素就绪。
3. **BGRA→l10r/2101010 CPU 加宽**：插件 nvmtl_scanout.c:325-334（10-bit 扫描 + BGRA 面，罕见）；kext
   拷贝路径 :1734-1735 同类。
4. **VBL tick 本身**是 CPU（内核 timer）在替代显示引擎 vblank 中断做节拍：100 wakeups/s + 每 tick 4 个
   OTG 寄存器读 —— 属结构设计，不是 bug。
5. IOP 事务完成节拍也依赖同一 tick（gIopVsync，当前 0=即时完成）。

## 未决/风险

- 软件 tick 迟到峰值 432 µs；负载大时需复测 phxfb_vbl_late_us_max。
- 三维槽位/handoff 依靠每帧 status + 50 ms watchdog，无 VUPDATE 中断；正常路径实测 0 丢弃。
- 3:2 缩放 present 不支持 10-bit 扫描（nvmtl_scanout.c:305-312 直接 OFF），8-bit 限定。
- 当前 CDCOPY=1：present 收 1440p CoreDisplay 面走精确 GPU 拷贝；3:2 分支需 CDCOPY=0（试验配置），未在用。
- VRR 手动触发/ramp 路径 (phx_scan.cpp:299-329) 本机未测 (unverified)。
