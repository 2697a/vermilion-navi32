# 2026-12-13 杠杆 b) 归因：同一 4K 面一帧 3 个 pass = WindowServer 的多批次编码，非重复渲染、非 fork 拆分

承接 `2026-12-13-b03-composite-stream-decode.md`（轮 12，cdw=7720 帧）。用户指令"先查 b) 为什么同一 4K 面
一帧要 3 个 pass"。方法：对已归档的 `/tmp/final_cdw7720.pkl`（= `~/.vermilion/gpufp-20261213/ib19/`）
重跑修正后的解码器（补计 `DRAW_INDEX_AUTO 0x2d`），逐 draw 快照 SH/CTX 状态（PS 程序、viewport/scissor、
CB_BLEND0_CONTROL、RT 附件），并统计同一 20s 抓取里全部 cdw 类别的速率（`dt_ib19.out`）。全程只读。

## 结论

1. **3 个 pass 内容不同，不是同一合成重画**（0x1530000 / 3840×2160，三 pass 共 35 笔 draw）：

   | pass | 首包 | draw（I=索引 / A=auto） | 索引 | 首绘形态 | 区域 |
   |---|---|---|---|---|---|
   | @4 | pkt 4 | 3（I30,I30,I6） | 66 | I30 PS 0x24215 混合关（不透明），随后 0x2458a/0x24563 混合开 | 整屏 viewport |
   | @248 | pkt 248 | 16（I6 + I168×5 + A24×10） | 1086 | I6 PS 0x24e70 混合关；主组 I168×5 同一 PS 0x24f48、viewport=窗区矩形 5 块 | 拖拽窗区域 |
   | @1327 | pkt 1327 | 16（I6,I6,A6，3×(I48,I168,A6)，I54,I24,I24,I168,A6） | 954 | I6 两笔混合开（无整屏 clear） | 菜单栏内 3 个 ~32×32 点 + 中区大矩形 |

   PS 程序集合互不重叠（0x24215/0x2458a/0x24563 vs 0x24e70/0x24f48/0x24f4e/0x24f52 vs
   0x245b7/0x2458a/0x24f5b/0x24f5e/0x245e4/0x24f63）；viewport 分别是整屏 / 窗区 / 32×32 小点。
   即 pass1=背景级批次、pass2=拖拽窗内容批次、pass3=覆盖层/状态项批次（语义归属为推断，内容差异为实测）。

2. **边界来自 WindowServer 自己的 Metal render encoder 批次**。dtrace `-p 2396` = WindowServer；
   Metal→Vulkan 插件 1:1 翻译 encoder→render pass；fork 源码内唯一 `vkCmdBeginRenderPass` 调用点
   （nvmtl_vk.c:5294，`__ac_cmdbuf` 内部工具管线）不参与合成流；scanout 的 3:2 缩放是独立 compute
   提交（nvmtl_scanout.c:319，g_scan.cb），也不在本流内。**fork 既不拆分也不复制 pass。**

3. **批次因果链实测**：菜单栏面（3840×192@128 / 3904×128@209）、图标面（192²@450、128²@660/701、
   448×256@722、2×A3 清屏 pass@850/956、I48+I6@885/991、I6@1062）夹在 0x153 的 pass2 与 pass3 之间；
   pass3（pkt1327）消费刚渲染的层 → 同目标必须重新 bind。0x153 pass3 每例 ACQ/REL 8/9 次，
   与"逐状态项失缓存"一致；pass1/pass2 各 1/1。

4. **帧间动态，非固定 3 个**：同窗 18960 类帧 0x15b 3 pass/28 draw、0x153 1 pass/2 draw；32048 类帧
   48 pass/27 面。7720 类仅占 44.5 笔/s 提交中的 23/s（共 94 个 cdw 类别；20s 抓取 799 事件）。
   0x15b 本帧 2 pass（@491：I6,I12,I168,I168,A24,A24 窗区；@1084：I6×2 同 PS 0x24215 整屏，混合开/关
   各一，疑 fill+copy 对）。0x15d（3328×1664，DCC 开）本帧 2 pass；18960 帧里该尺寸面换成 0x1650000
   → 3328×1664 面为双缓冲对（用途未证，疑窗口级背板/模糊源；两侧 128-group compute 用途未证）。

5. **代价含义与杠杆判定**：3 个 pass = 3 次附件状态重建（SH 41/92/211 = 344 笔，仅 35 笔 draw）+
   每 pass ACQ/REL 缓存失效 + DCC 关下对同一 4K 面重复未压缩写。**pass 结构属 Apple 侧，driver 无权
   合并 → 杠杆 b) 关闭**；可控项仍是 a) 主面 DCC 与 present/scanout 路径。

## 口径修正（轮 12 笔记）

- 轮 12 的 "72 draw / 4038 索引" 正确，但 per-pass 表漏计 `DRAW_INDEX_AUTO 0x2d`（19 笔，324 索引）：
  72 = 53 索引 draw（3714 索引）+ 19 auto draw（324）。"16-draw 全帧合成"两条 pass 实测成立（1086/954 索引）。
- draw 计数直方图修正：6×23、24×18、168×11、48×6、192×5、30×2、54×2、12×2、3×2、174×1。
- A3 auto draw（3 顶点整屏三角形）= 小面 pass 的"清屏"形态；0x102b400/0x1057400 的 "空 pass"实为
  A3 清屏 pass。

## 未证实 / 边界

- 各 pass 语义标签（背景/窗口/覆盖层）为内容推断；顶点/索引数据不可读，覆盖范围未实测。
- 一个 CB 是否严格=一帧：总提交率 44.5/s 与 present ~45/s 同量级支持 1:1，但未逐 present 打标。
- 0x153/0x15b 两块 4K 面的显示角色（哪个进 scanout）未证；present 拷贝源 VA 未对账。

证据：/tmp/final_cdw7720.pkl（字节偏移键，7680 word 连续）、~/.vermilion/gpufp-20261213/ib19/
（dt_ib19.out 18s 抓取、full_1790_packet_listing.txt）。本次重解码脚本内联命令，未新增文件。
