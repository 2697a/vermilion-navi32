# 2026-12-12 CDCOPY=0 / 3:2 compute 臂评估：不切换（性能线第 2 项收口）

结论先行：**生产保持 `NVMTL_WS_PRESENT_CDCOPY=1`，不切 CDCOPY=0。** 3:2 compute 保留为已验证
fallback（v5 HiDPI 实拍 231/231 帧 4K l10r），仅当 CDCOPY=0 重新成为生产配置时才有输入。
不跑 Dock 陈旧活体验证，用户 22:3x 确认直接收口。

## 两条 present 路线对照

| 维度 | CDCOPY=1（生产） | CDCOPY=0（试验） |
|---|---|---|
| 呈现对象 | CoreDisplay 写出的 display-set 面：面板尺寸 1440p，所有区域最新（`nvmtl_ws_note_display`，NVMTLWSPresent.m:155-192） | SkyLight 4K 合成目标（l10r/BGRA）：增量合成，未变区域可能陈旧（`nvmtl_ws_note_shown`，:109-137） |
| 3:2 compute | 无输入（CDCOPY=1 下 4K 面不进 present） | 唯一输入臂（3840x2160 → 2560x1440，scan_scale.comp，nvmtl_scanout.c:305-324） |
| present 成本 | exact 1440p GPU 拷贝 0.87–1.0ms/帧（本 boot 24,000 帧实测） | 4K l10r compute 1.7–3.1ms/帧（v5 实测，含队列等待） |
| 额外开关 | 无 | 需 `NVMTL_WS_SKIP_CDQUEUE=1` 挡 CoreDisplay 准备面（E1） |
| 回退安全 | 安全（CPU 拷贝臂 6.2ms） | 插件 OFF 时 kext CPU 回退对 4K l10r 不解码 → 色错 |

## 不切换的理由

1. **成本**：exact 拷贝 0.87–1.0ms vs compute 1.7–3.1ms，慢一倍以上；生产 present 已不在关键路径，
   换臂只会把成本推回去。
2. **陈旧风险**：CDCOPY=0 呈现 SkyLight 增量合成目标，上游 E0 trace（2026-10-25）见过 Dock 带在
   两个目标间 ping-pong 陈旧；本机未复现，但换臂等于把已知风险引回生产。
3. **色错风险**：插件 OFF/崩溃时 kext 回退对 4K l10r 裸字节缩放（`nvIopScale3x2` 无 l10r 参数），
   颜色必错；CDCOPY=0 生产化要求插件永不在场，不成立。
4. **不省上游成本**：CoreDisplay display-set 面的写两臂都发生（都在 CoreDisplay 队列），换臂不减少
   上游合成工作。

## 保留资产

- 3:2 compute（`src/metal-plugin/scan_scale.comp` / `scan_scale.spv.h`）：与 kext `nvIopScale3x2`
  bit-exact 对拍；v5 HiDPI 100Hz dtrace 231/231 帧 4K l10r=1、3000 presents/2 drops（capture 面
  跳过）/0 OFF、acquired 1 常驻。作为 fallback 保留——若将来出现必须由插件接管 4K 合成的场景，
  可直接启用。
- 复现配置（仅供将来）：conf 写 `NVMTL_WS_PRESENT_CDCOPY=0` + `NVMTL_WS_SKIP_CDQUEUE=1`，
  kickstart WS；boot 时 router 会按 4 行模板重写回 CDCOPY=1。

## 范围说明

CDCOPY 选择与用户可见的显示器设置（1x / HiDPI）无关：两臂都在两种模式下验证过；生产路线在
两种分辨率下都走 exact 1440p 呈现，用户随时可切 HiDPI。
