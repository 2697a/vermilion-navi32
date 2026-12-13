# 2026-12-13 168dw 提交内的 30.9KB 链式 IB 全量解码：它不是"一次 4K 拷贝"，是 WS 合成器整帧（18 pass / 72 draw / 主 4K 面无 DCC）

**环境：** boot D6293E0D（12-13 09:48），WS pid 2396，HiDPI 1920×1080 UI @100Hz（4K backing），
async present B-03 臂。承接轮 11（168dw BIG submit ↔ 用户态 (2 IB, 672B) 提交 1:1，由 Metal 插件
submit-ahead 泵提交；root 112dw 内含 INDIRECT_BUFFER 链到 30.9KB 次级 IB）。本轮把这笔 30.9KB
链式 IB（cdw=7720）逐包解出，目标：定位 11.86ms GPU 时长的成本构成，回答 5.6GB/s 低效来源。

## 方法

- dtrace v19 探针（`radv_amdgpu_cs_chain:entry`，管理员弹窗内编译+运行，`kill -KILL` 收尾）：
  对 `ib_mapped != 0 && cdw > 160` 的 chain 事件按 **cdw 类别** 取 640B 滚动窗口（每事件 160 word，
  100% 逐 word `copyin`；tracemem 对这些 BO 映射会 fault，不可用）。20s 拖窗，跨帧拼接。
- 拼接合法性：同 (VA,cdw) 跨帧字节稳定（结构冲突 0–1/数千位置），覆盖 7680/7720 dw = 99.5%
  （尾部 34dw 窗口未覆盖，标 HOLE）。
- PM4 语义以 Mesa（radv main，gitlab freedesktop）源码为准：
  - `SET_*_REG` 体 = `[reg_offset|idx<<28, value×N]`（连续寄存器序列），**不是** (off,val) 成对；
  - `SET_CONTEXT_REG_PAIRS_PACKED` 体 = `[n, {offpair(16b|16b), v0, v1}×n/2]`；
  - `DRAW_INDEX_2` 体 = `[max_index_count, index_va_lo, index_va_hi, index_count, initiator]`
    （`radv_cs_emit_draw_indexed_packet`）。**此前把 d1 当 count 的解读作废**（"数亿计数"实为 VA 低位）。
  - gfx11 ctx 偏移 = `(reg_mm - 0x28000) >> 2`；CB_COLOR0_INFO=0x31C、ATTRIB2=0x3B0、
    DCC_BASE=0x325/0x3A8、BASE/BASEEXT=0x318/0x390；ATTRIB2 字段 = MIP0_HEIGHT[0:13]、
    MIP0_WIDTH[14:27]（均为 dim-1）；INFO.FORMAT[0:4]（10=COLOR_8_8_8_8）。

## 数据（/tmp/ib19_decode_report.txt，归档见文末）

**包直方图（1790 包）：** SET_SH_REG 755、SET_CONTEXT_REG 399、SET_UCONFIG_REG 189、DMA_DATA 100、
SET_UCONFIG_REG_INDEX 81、PAIRS_PACKED 77、DRAW_INDEX_2 53、RELEASE_MEM 36、ACQUIRE_MEM 35、
DRAW_INDEX_AUTO 19、DISPATCH_DIRECT 6、EVENT_WRITE 3、PFP_SYNC_ME 1、COPY_DATA 1、NUM_INSTANCES 1。

**绘制：** 72 笔 = 53 `DRAW_INDEX_2`（3714 索引）+ 19 `DRAW_INDEX_AUTO`（324 索引），合计 **4038**
（16 位索引，共享 index BO @ 0xffff8001_24e80…）；count 分布（两者合并）= 6×23、24×18、168×11、
48×6、192×5、30×2、54×2、12×2、3×2、174×1（6=整屏/整窗四边形，168/192=字形/圆角几何，3=小面
A3 清屏）。几何量对 4K 帧可忽略 → 成本在像素/结构，不在顶点。（原文"18×6、6×24、4×168、5×192"
为漏计 auto draw 的旧值，2026-12-13 b) 调查修正，见 `2026-12-13-b03-why-3-passes-4k-surface.md`。）

**调度：** 6 次 DISPATCH_DIRECT，均为极小网格：2×32×1×1（pkt200/207）+ 4×128×1×1（pkt1150–1280）。

**渲染 pass（18 次 RT 绑定，12 个不同表面；视口 PA_CL_VPORT=1920/-1080 → 渲染域 3840×2160 已证）：**

| 面 (48b VA) | 尺寸 | 次数 | DCC base | 说明 |
|---|---|---|---|---|
| 0x800153000000 | 3840×2160 | 3（pkt 4/248/1327） | **0（关）** | 主合成面；pass@4=3 draw/66 索引，pass@248=16 draw/1086，pass@1327=16 draw/954（后者含 10 auto） |
| 0x80015b000000 | 3840×2160 | 2（pkt 491/1084） | **0（关）** | 第二块 4K 面 |
| 0x80015d000000 | 3328×1664 | 2（pkt 1158/1282） | 有 | 窗口内容面（帧间与 0x800165000000 交替 = 双缓冲对，角色未证） |
| 0x800119a00000 | 3840×192 | 1 | 有 | 菜单条 |
| 0x80011a280000 | 3904×128 | 1 | 有 | 条带 |
| 其余 7 个 | 128²–448×256 | 各 1–2 | 0 | 图标/瓦片 |

- 全部 RT 为 **FORMAT=10（RGBA8 UNORM）**。
- **总表面写流量 ≈ 216.6 MB/帧（uncompressed）**；含 blend 读则最坏 ~433MB。
- 混合：CB_BLEND0_CONTROL 0x40000501（BLEND 使能）出现在各合成 pass。

**同步节奏：** 75 个同步包（ACQ 35 / REL 36 / EVENT 3 / PFP 1），work 事件 78 个，
work 间隔内同步包 mean 0.9、max 3 —— 同步本身不是瓶颈；但 ACQUIRE_MEM≈2/pass（全缓存失效）构成
pass 边界序列化点。DMA_DATA 100 笔共 46KB（可忽略）。

## 结论（含前提更正）

1. **前提更正（显式）：** 轮 10/11 的 "11.86ms ≈ 5.6GB/s 单笔 4K 拷贝" 口径不成立——这笔提交不是一次
   拷贝，而是 WS 合成器整帧：18 个 render pass、72 笔绘制（4038 索引）、~1000+ 个状态包。
   按本帧实际表面流量（216.6MB 写，blend 读则至 ~433MB）/11.86ms 计，等效 **18–36 GB/s**，
   仍 ≪ 本地 823–837GB/s。**瓶颈不是 VRAM 带宽**，是结构成本：
   - 同一 4K 面一帧 3 个 pass 系 WS 的三组更新批次（背景/窗内容/覆盖层，内容不同、PS 不同），
     代价是 3 次附件状态重建 + 各 pass 缓存失效 + DCC 关下的重复未压缩写——不是同内容重画；
     归因与证据见 `2026-12-13-b03-why-3-passes-4k-surface.md`；
   - 主两块 4K 面 **DCC 关闭**（0x153/0x15b），而小面/条带面 DCC 开启 → DCC 机制可用，主面被特意关
     （疑似 present/读回兼容取舍，见 `NVMTLSurfaceUsage.m` 方向的后续验证）；
   - ~1500 个状态写包/帧（SH 755 + CTX 399 + UCFG 270 + PACKED 77）与每 pass 缓存失效放大序列化。
2. **下一步杠杆（待定方向）：** a) 主合成面启用 DCC（需先验证 present/scanout 读回路径/内核可读性）；
   b) ~~减少重复 pass（调查 fork 的 surface-in/present 路径是否把一次合成拆成多次）~~ —— **已关闭**
   （2026-12-13 b) 调查：pass 属 WindowServer 自身 encoder 批次，插件 1:1 翻译，fork 无拆分，driver 无权合并）；
   c) 降低每 pass 的 L2 全失效（ACQUIRE_MEM 35 次/帧）与状态重复下发。
3. 未解：索引/纹理内容不可从用户态读（GPU BO 无 CPU 映射）；4 次 128 组调度（pkt1150–1280，
   位于 0x15d 面前）用途未定。

## 证据

- dtrace 探针/运行/原始输出/空 err/编译检查：`/tmp/dt_ib19.{d,run.sh,out,err,check.d,check.err,open,done}`
- 重建 pickle：`/tmp/final_cdw7720.pkl`；解码器：`/tmp/dec7720{b,c}.py`、报告：`/tmp/ib19_report.py`,
  `/tmp/ib19_decode_report.txt`；全 1790 包清单（轮前 dump）。
- Mesa 参照：`radv_cs_emit_draw_indexed_packet`（`/tmp/radv_cb2.c:12115-12143`）；gfx11 寄存器
  JSON（`gfx11.json`）。
- 全部归档：`~/.vermilion/gpufp-20261213/ib19/`（含 SHA256.txt）。

## 边界

- 单帧类（cdw=7720）、单显示器、静态壁纸拖窗窗口；其它帧类（18960/32136/43112 等 cdw 类）未解码。
- 尾部 34 dw 未覆盖；状态包按最后值/序对统计，未做逐 draw 的完整状态回放。
