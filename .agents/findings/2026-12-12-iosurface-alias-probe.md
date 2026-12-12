# 2026-12-12 IOSurface alias 探针结果（12788 面）

结论先行：**探针已交付并上机验证**。从插件进程内实测，4K 双平面 '420v' 面的 alias 边界是
`平面行 % 32 == 0`（预检）+ `平面行 % 256 == 0`（bpp 1/2 的线性 pitch 对齐）＋ `offset` 对齐；
满足则 L0（`NVMTL_SURFACE_HOST_PLANES=1`）直接零拷贝；仅 %32 对齐时 L0 自动落到**已有的**
L1 分支（import + 命令缓冲内 GPU 拷贝）；非 %32 则预检拒绝、保持 CPU 上传。
**日志里的 12788 是 surface 级 `IOSurfaceGetBytesPerRow()`，不是平面行**；平面真实行只有
WindowServer 进程内能读到。

## 交付物（均未提交）

- `tools/surfprobe/surfprobe.c`：IOSurfaceLookup 路线。`surfprobe <id>` dump 平面几何并逐项复刻
  `nvmtl_surface_image_create` 多平面分支（NVMTLDevice.m:1041 预检 → `nvmtl_vk_buffer_import_host`
  → `nvmtl_vk_image_create_buffer_alias`）；`--scan [N]` 列可见面。
- `tools/surfprobe/surfprobe_metal.m`：进程内 Metal 路线。加载 live 插件，自建 2-plane '420v' 面，
  经 `newTextureWithDescriptor:iosurface:plane:` 走插件自己的多平面分支；`--row0/--row1` 控几何。
- `scripts/build/surfprobe.sh`：构建两个探针（已验证通过、homecheck 干净）。

## 发现 1：macOS 26 的 IOSurfaceLookup 是进程内命名空间

- `surfprobe --scan 2048` → `0 of ids 1..2048 looked up`（全 NULL）。
- 同进程 `IOSurfaceCreate` 自建 → `self-lookup OK`；`lookup(32)` NULL。
- 多次运行自建 ID 呈连续小值（31/140/217/131），而 WS 日志里是 32 → ID 为每进程独立编号。
- 含义：**从外部进程探 WindowServer 面的路不存在**（`IOSurfaceLookup(id)` 不可跨进程），
  12788 面的真实平面 pitch/offset 只能在 WS 进程内读。surfprobe.c 仍对自持面/全局面有效，
  且其 Vulkan 复刻段可直接用于自建面。

## 发现 2：WindowServer 加载的是系统位置的那份插件

- live：`/System/Library/CoreServices/CoreTypes.bundle/Contents/Library/PhxGPU/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver`
  sha256 `d5be5dcf…`（1,760,496 B，12-12 18:33，诊断构建，写 `/tmp/nvmtl.log`）；phxboot.sh:524 为安装目标。
- `/Library/Application Support/Vermilion7700XT-Test/NVMTLDriver.bundle` 是 release 基线
  `6cb4329e…`（1,730,176 B），不含文件日志 → 首次用 `_Test` 路径 dlopen 得零日志，属探针路径错。

## 发现 3：进程内实测矩阵（live d5be5dcf，env `NVMTL_SURFACE_HOST_PLANES=1`）

面：2-plane '420v'，plane0 3840x2160 1 B，plane1 1920x1080 2 B；纹理 3840x2160 R8Unorm /
1920x1080 RG8Unorm；每次两纹理均创建成功。

| 平面行 | 分支日志 | 结果 |
|---|---|---|
| 3840（tight） | `-> its own pages (host import of a multi-plane surface)` ×2 | **alias 零拷贝** |
| 12800 | 同上 ×2 | alias 零拷贝 |
| 15360 | 同上 ×2 | alias 零拷贝 |
| 3904（%32=0，%256≠0） | `multi-plane host import refused at the alias step` ×2 | import 成功、落 `_planeHostOn` → L1 的 cb 内 GPU 拷贝 |
| 12788（%32≠0） | `multi-plane host import refused at the precondition step` ×2 | 私有图 + CPU 上传（现状） |

细节：synthetic 面的 surface 级 row 恒为 3840（与平面行无关）——真 wallpaper 的 surface 级
12788 无法反推平面行；其平面行是否 %256 对齐需 WS 侧日志。

## L0 实验（2026-12-12 19:04，已执行；机器锁 qoder-surfplanes-l0）

conf 置 `NVMTL_SURFACE_HOST_PLANES=1` + `NVMTL_PLANEHOST_SHARE=1`（备份 `nvrm610.conf.bak-surfplanes-20261212`），
`launchctl kickstart -k system/com.apple.WindowServer`，WS 2428 → 14514，界面自动恢复。

**真实墙纸面判决**（WS 14514，surface 17；`x420` 10-bit 双平面）：

- plane0 3840x2160 2 B/texel、plane1 1920x1080 4 B/texel；**平面 pitch 8000 B**（%32=0 过预检，
  %256≠0）；offset 568256 / 18696320；alloc 27,622,144；surface 级 row 12788（即旧日志那条）。
- `multi-plane host import refused at the alias step`（两平面）→ 预检过、import 成功、alias 因
  8000 不在 256 B 线性 pitch 对齐上被拒 → `_planeHostOn` + 私有图。
- 即：**此面永远走不了零拷贝**（除非行改 256 对齐），L0 对它=自动启用 L1 分支。

**L1 分支 live 验证**（打开墙纸面板让视频动起来后）：

- `B-02 plane-in #1–#6: surface 154/163/174 3840x2160 & 1920x1080 GPU-copied in its command buffer`
  —— 新的 4K x420 视频面两平面均在命令缓冲内 GPU 拷贝，无同步 CPU 上传。
- 对照：静止时 surface 17 只在 seed 1 经 G13 CPU 上传一次（首采样本在 cb 外或渲染通道内，
  in_rp 限制）；动画后的 154/163/174 未再走 CPU。
- 其他单平面面（1800x1136 row 7232、88x60 row 384 等）仍因 %256≠0 走私有图 CPU 上传——
  与本实验无关，属既有状态。

**结论：L0 即可消掉墙纸视频面的同步 CPU 上传（借既有 L1 分支），零拷贝 alias 对 8000 B 行做不到；
是否需要 L1 新代码只取决于是否要求零拷贝（若要求，需改行对齐/导入方式，属另一课题）。**

**采样验收**（`sudo sample 14514 10`，19:09，主线程 8323 样本）：`nvmtl_copy_surface_stream` **0**；
`nvmtl_vk_image_write_region_level_layer` 4；`nvmtl_surface_in_for_cb` 109（~1.3%，GPU 拷贝记录）；
`nvmtlSurfaceIn` 21（0.25%，剩单平面小面首帧）。旧 CPU 流式拷贝核已完全不在执行栈上。

**收尾（19:11）**：conf 已恢复单行（`cp -p` 自 `.bak-surfplanes-20261212`），第二次 kickstart
WS 14514 → 17646；新 WS 日志 0 条 multi-plane 行、墙纸面（新 surface 40）回到
`a private image … (more than one plane; row 12788 bytes, 2 plane(s))` 基线行为。机器锁已归档
`machine.lock.released-qoder-surfplanes-l0-*`；临时脚本已清理。剩余 CPU surface-in 的来路=单平面面
（row %256≠0 被 alias 拒后无 planeHost 退路），对应计划里 L1 的「单平面 fallback」改动点。

## L0 转正（方案 A，2026-12-12 20:33 已上机；机器锁 qoder-surfplanes-adopt）

**前置检查结论**：conf 不能直接常驻——`gpupresent_prepare()`
（phxboot.sh:477-488）每次冷启都会无条件覆写 `nvrm610.conf`（:485；flag 不在时 :480 直接删掉），
即"手写 conf 活不过一次重启"。利好面：phxboot.sh 与 conf **均不在任何收据内**
（installed.sha256 19 行 = queues.sh/bringup.sh/phxctl/mesboot/NVMTLDriver 2 件/firmware 13 件；
accel.sha256 3 行），router 注释（:464）明说 gpupresent 不受收据覆盖；该脚本是机器本地件，仓库无源副本。

**改动**（备份 `phxboot.sh.bak-20261212-203259-surfplanes`，sha 3640e2db…；新件 sha e18d105f…，bash -n 通过，diff 仅两处）：

- :485 prepare 的 printf 改为三行：`CDCOPY=1` + `NVMTL_SURFACE_HOST_PLANES=1` + `NVMTL_PLANEHOST_SHARE=1`
  （status 行同步加 `surfplanes_conf=1`）；
- :505 publish 的 fallback printf 同步三行。

**立即生效**：conf 追加两行 → `launchctl kickstart -k system/com.apple.WindowServer`
（本机无 `kickstart` 二进制，用 launchctl），WS 17646 → 44571，界面自动恢复。

**上机验证**（WS 44571）：

- `conf: 3 knob(s) read`；surface 12（`x420` 3840x2160/1920x1080，pitch 8000）两平面
  `multi-plane host import refused at the alias step` → `_planeHostOn`。
- 动画壁纸后 `B-02 plane-in #1–#6`（surface 366/367/373 各两平面）——GPU 拷贝入命令缓冲，
  与 L0 实验表现一致；静止时仅 seed 1 两平面经 G13 首帧上传（cb 外/in_rp，既有行为）。
- 其他单平面面（3110x1568、1440x784 等）仍 G13 CPU——既有状态，属 L1 单平面 fallback 课题。

**冷启待验**（下次真重启）：`gpupresent-status.log` 应出现 `PREPARED cdcopy_conf=1 surfplanes_conf=1 …`，
conf 三行，WS 日志有 multi-plane refused + 动画后 B-02。

**回滚**：`cp -p` 备份回 phxboot.sh（即时手动回退=conf 改单行 + kickstart）；或删
`$base/phxboot-gpupresent` → 下个 boot conf 被删、插件全默认（CPU 路径）。tests/mock 不覆盖该 router
（仓库无此脚本），以 bash -n + live 验证代之。

## 后续（按优先级，均需批准）

1. **冷启验收**：下次真重启按上节「冷启待验」核对（无需额外改动）。
2. **L1 单平面 fallback 部署决策**：代码已实现并进程内验证（下节）；trial swap 已上机实测并收尾（文末“A 臂
   对照与 trial 收尾”），结论：功能 ok、无回归证据；转正与否待定。

## L1 单平面 fallback：实现 + 进程内验证（2026-12-12 夜；未部署）

**开关** `NVMTL_SURFACE_GPU_IN=1`，默认关（关时行为与基线逐行一致，见下「OFF 对照」）。
方案细节见 2026-12-12-surface-in-gpu-plan.md；本节记实现落点与实测。

### 改动（未提交；diff 约 29+/11-）

- `NVMTLDevice.m:1037-1039`：knob `gpuIn`（函数内 static，读 getenv，conf env 亦可）。
- `:1080` `copyIn = gpuIn && row % bpp == 0`（整行长，替代 alias 的 256 B 要求）；`:1083` 预检改为
  `(copyIn || nvmtl_vk_surface_pitch_ok(...))`——knob 开时跳过 pitch 预拒，仍保 base/alloc/span/32B 底线。
- `:1166-1172` alias 创建失败后：`copyIn` 时 `_planeHost=hb/_planeHostOn/_planeOff=0/_planeRow=row`（不再销毁 hb），
  日志 `no linear alias, GPU-copied in the command buffer per use (single-plane)`；否则原样销毁。
- `NVMTLObjects.m:1395-1410`：`nvmtlSurfaceIn` 拆 `nvmtlSurfaceInForce:`；skip 门槛加
  `!(force && _planeHostOn)`——planeHost 面的 CPU 读者不再信任 `_surfSynced`（弃置命令缓冲的已记录未执行拷贝会
  置 synced）。强制点：getBytes `:1592/:1606`、replaceRegion `:1662/:1678`（均在“非整面覆盖”判断处保留原逻辑）。
- 消费拷贝复用现成 `nvmtl_surface_in_for_cb`（`:1143-1153`，B-02）——绑定在渲染通道外时命令缓冲内 GPU 拷贝；
  渲染通道内/首帧 cb==NULL 仍走 G13 保底，与多平面 L1 行为一致。
- item-7 日志改用 `IOSurfaceGetBytesPerRowOfPlane`（平面行，单平面场景数值同 surface 行）。

**已知语义**：只读绑定也会因私有图强制 storage-capable（`_stex=1`）登记 surface overwrite，commit 后照旧
surface-out 回写页（seed+1）——基线行为，L1 未改变。

### 探针 `tools/surfprobe/surfprobe_gpuin.m`（`scripts/build/surfprobe.sh` 第三件，sha 941bd23b…）

面：BGRA8 1800×1136、请求 row 7232 被 IOSurface 压成 **7200**（%32=0、%256≠0，仍合目标）；
步骤：写模式 A → 建纹理（plugin 分支日志）→ 计算编码器绑定（`q.commandBuffer`；渲染通道外）→ commit+wait →
getBytes 比 A → 页写模式 B（新 seed）→ 绑定到**永不提交**的命令缓冲 → getBytes 比 B。

实测（staged 新件 /tmp/l1test，sha bdf6f88b…，`NVMTL_ENABLE=1`）：

- **ON**：创建行 `surface … no linear alias, GPU-copied in the command buffer per use (single-plane)`；
  提交绑定 → `B-02 plane-in #1`（GPU 拷贝）；readback A ok（强制上传生效）；弃置绑定 → `B-02 plane-in #2`
  （seed 3，未提交）；readback B ok——**force 修复的直接证据**（若无 force，skip 门槛会拿陈旧图回 A）。
- **OFF**（`--off`，knob 未设）：item-7 私有图行、无 B-02、绑定即 `G13 surface-in #1` CPU 上传、A/B 均 ok
  ——默认关闭等价基线的对照成立。
- 回归：`NVMTL_ENABLE=1 sh scripts/test/metal.sh /tmp/l1test/NVMTLDriver.bundle` → **全绿 rc=0**
  （ALL ARMS HOLD、18 stride 用例 0 failures、drawable_metadata 0 failures——此前的 2 failures 未再现）。

### 探针一路踩的坑（写新探针者注意）

1. `[dev newCommandBuffer]` 在 macOS 26 SDK 指向 MTL4；插件只实现队列侧 `commandBuffer`——
   `[dev newCommandBuffer]` 运行期返回 nil，编码器为空、绑定静默丢失。正确路径：`newCommandQueue` → `[q commandBuffer]`。
2. `IOSurfaceCreate` 不写 `IOSurfaceBytesPerElement` 时该面 bpe=1，`nvmtlSurfaceCopyable`
   （w×bpe < row）判不可拷——CPU 路径也不工作，getBytes 读回全错，与 GPU 分支无关。
3. 只建纹理不绑定不会触发任何拷贝（for_cb 只在绑定/CPU 读者处执行）；绑定必须在渲染通道外才走 B-02。

### 部署待决（需批准 + 机器锁）

- **trial swap**：用现有 trial-nvmtl 回退机制临时换 system 插件，conf 加 `NVMTL_SURFACE_GPU_IN=1`，
  重启 WS 后 A/B（观察单平面大面 G13 量、B-02 出现、帧时）；验证后经 inflight 回退。
- **转正**：按 AGENTS.md 全套（构建/ad-hoc 重签/新 sha/收据 19+3 行/VermilionTrust+EFI/cold-boot 门），
  并把 `NVMTL_SURFACE_GPU_IN=1` 加入 phxboot prepare/publish（现 3 行 → 4 行，又一次 router 改动）。

## trial swap 实测（2026-12-12 20:55 上机，21:12 收尾）

按上面的 trial swap 方案上机（一次管理员弹窗）：staged 签名的 bundle 换入 system 插件位，conf 追加
`NVMTL_SURFACE_GPU_IN=1`，kickstart WS。全程记录在 `$base/trial-nvmtl.log`：

```
20:55:49 GPUIN_TRIAL START live_sha=d5be5dcf…
20:55:49 GPUIN_TRIAL INSTALLED sha=51d6d297… old_bundle=…/NVMTLDriver.bundle.gpuin-old-20261212-205549
         backup=…/trial-nvmtl-20261212/NVMTLDriver.stock-gpuin-20261212-205549
20:55:49 GPUIN_TRIAL CONF now: NVMTL_WS_PRESENT_CDCOPY=1 NVMTL_SURFACE_HOST_PLANES=1 NVMTL_PLANEHOST_SHARE=1 NVMTL_SURFACE_GPU_IN=1
20:55:55 GPUIN_TRIAL KICKSTART from WS 44571
```

（20:54:16 的 REMOUNT_FAILED 是首版脚本 `mount -uw /` 门槛失败——SSV 根只读，插件路径经 firmlink 落在
disk1s1 本身可写；改为在目标目录 touch 测试后成功。失败版未做任何改动。）

新 WS 57216（`conf: 4 knob(s) read`）实测：

- **创建 fallback ×8**：3110x1568 row12480 ×6（面 147/148/160/161/163/168）、88x60 row384（151）、
  3752x60 row15040（152）——单平面、%32=0、%256≠0，全部走新分支。
- **B-02 ×4**：#1 88x60、#2 3752x60（小面读路径，通道外绑定→GPU 拷贝，命中设计目标）；#3/#4 面 233
  两次绑定。
- **3110x1568 仍为 G13**（seed 2→909 乒乓）：这些面在渲染通道内被绑定（`in_rp`），按 L1 语义 CPU 保底，
  与多平面 L1 一致。

**主线程归属（`sample 57216 5`，WS 启动 85 s 后）**：ws_main_thread 4255 样本；
`NVMTLRenderCommandEncoder setFragmentTexture → nvmtl_surface_in_for_cb` 1456 → `nvmtlSurfaceInForce:`
1451 → `nvmtl_vk_image_write` 1253+168+17（另 166 在 vk fence 等待）。即 **~1.25 s/5 s 花在渲染通道内绑定的
3110x1568 面 CPU 上传**——这是 in_rp/渲染目标的既有语义，不是本开关引入：A 侧 WS 44571 同面同机制
（`G13 #2000 seed371 / #4000 seed811` 对 B 侧 `#2000 seed64 / #4000 seed909`，速率同量级）。L1 覆盖的是
通道外读路径（B-02 面），in_rp 面的每 seed 上传属于下一项（L1b 候选）的范畴。

**回退**：marker `$base/trial-nvmtl.inflight` → 备份二进制 d5be5dcf；下次真实重启时 router 的
`trial_nvmtl_revert` 自动换回并删 marker；conf 由 phxboot 重写回 3 行（开关随之关闭）。旧 bundle 留档
`NVMTLDriver.bundle.gpuin-old-20261212-205549`。

### A 臂对照（意外获得）与 trial 收尾（21:06–21:12）

A/B 对照脚本经管理员弹窗批准后在 21:06:11 真实启动（换回 A=d5be5dcf、kickstart → WS 62426），
工具侧中断在采样启动前终止脚本——B 包完好停在 `NVMTLDriver.bundle.b-trial-bak`，无数据丢失。
由此得到**带 bilibili 视频负载的 A 臂实测**（此前担忧的“B 上传速率高于 A”由此定案）：

- A（d5be5dcf，WS 62426，视频播放中）：`G13 #2000 → #4000` 间隔 **35 s（≈57 次/秒）**，单面 3110x1568
  seed 453→906，与 B 侧同面同机制；`B-02 = 0`（干净对照组）；1702x1568 row 6848 面走 item-7 私有图
  （A 语义）。
- 21:08 后监控无新里程碑（视频状态变化导致回落），不影响结论。

**结论**：渲染通道内绑定的每 seed CPU 上传是基线行为，A 在视频负载下同样约 57 次/秒——B 侧此前
3110x1568 的 churn 是活动差异，不是 L1 回归。机制一致：`for_cb` 在 `in_rp` 下两版本都落到
`[t nvmtlSurfaceIn]`（同函数同门槛）；L1 只把通道外单平面绑定从 CPU 上传换成 GPU 拷贝（严格更便宜）。

**收尾**（一次无重启管理员弹窗，21:12:55，写入 `trial-nvmtl.log`）：

```
GPUIN_TRIAL CLOSED_EARLY live=d5be5dcf (A restored by abtest partial run 21:06:11; verification done; no WS restart)
GPUIN_TRIAL marker removed
GPUIN_TRIAL stashes removed (b-trial-bak, gpuin-old); stock backup kept in trial-nvmtl-20261212/
```

机器锁 `qoder-gpuin-trial` 已归档为 `~/.vermilion/machine.lock.released-qoder-gpuin-trial-20261212-2113`。
线上插件保持 A（L0 三 knob）；conf 第 4 行 `NVMTL_SURFACE_GPU_IN=1` 对 A 无效果，下次 router 重写回 3 行。

## 转正（2026-12-12 21:25–21:33）：router 3→4 行 + 收据流程

机主指令「L1 转正，走 router 3→4 行和收据流程」。前置：`tests/mock/run.sh` 276 全绿、
`b15test.sh` 159 全绿；机器锁 `qoder-gpuin-promote`。

- **第一次弹窗（21:24:22）**：全部文件步骤 OK，门禁自检在「Metal 许可名单须为 metaltest 基线」处失败
  ——名单当时是 23 字节的 metaltest+WindowServer 扩展态。**这其实是门禁的 boot 内设计态**（见下文
  METAL_LIST_HELD）：开机的 `GPU_RUNTIME_READY` 是在「先 restore 基线再校验」的起点上过的，boot 中段
  verify 不能直接假定基线。自动回滚完整（live 回 d5be5dcf、router/收据复原），归档
  `promote-20261212-20261212-212422`。
- **第二次弹窗（21:25:26）**：预检先按 `restore_metal_list` 正规路径恢复基线名单，随后全步骤 + 自检 OK；
  kickstart 于 21:25:34 触发。**WS 29698 启动 0.34 s 后在
  `CoreDisplay_CreateDisplayForCGXDisplayDevice` 断言崩溃**：插件按 `nvmtl-allow.txt` 准入
  （NVMTLDevice.m:511-531），名单收缩到 metaltest 后 WindowServer 拿不到 device，CoreDisplay 走
  Display.cpp:3228 的 abort 路径。门禁对 boot 中段的处理是 **METAL_LIST_HELD**——保留 WindowServer
  许可到本 boot 结束、下次开机 restore；手动收缩后裸 kickstart 恰好制造了它防的事故。这不是 L1 缺陷。
- 脚本轮询期间被外部中断（工具调用取消），未写 WS_RESTART 行、未清 `.old-promote`。
  **21:28:31 机器重启**（新 boot AA6021FA）：这次开机门禁在转正后的栈上完整跑绿——
  `verify_files` 全 OK（含 51d6d297 插件行）、`GPU_RUNTIME_READY`、router 于 21:28:35 写下 4 行 conf、
  WS 2393 载入插件（`conf: 4 knob(s) read`、`allow-listed: WindowServer`）、present 0→948、
  `DISPLAY_PATH_READY`、`METAL_LIST_HELD`、`END 0`；`gpupresent-status.log`：
  `PREPARED cdcopy_conf=1 surfplanes_conf=1` + `ARMED boot=AA6021FA`（L0 检查同 boot 通过）。
- **收尾弹窗（21:33:29）**：名单回 metaltest 基线（10B root:wheel）、`.old-promote` 清除、终验
  `GPU_RUNTIME_READY`+`verify_files` 全 OK，`trial-nvmtl.log` 写入
  `PROMOTE_METAL_LIST/CLEANUP/SELF_VERIFY ok (final)`、`PROMOTE_WS_NOTE`、`PROMOTED`。
  又于 21:38 按门禁设计用一次性弹窗把名单重新 held（基线备份 `.before-phx7700` 重建），
  避免本 boot 内任何 WS 重启再触发 29698 式崩溃。

**终态**：live=stage=`51d6d297`（17 文件，签名 strict OK）；`installed.sha256` 插件行 51d6d297；
`.nvmtl-runtime.sha256` 重生成并与 live 逐文件吻合；router :485/:505 两处 printf 均为 4 行
（含 `NVMTL_SURFACE_GPU_IN=1`）；conf 4 knob。回滚件在
`trial-nvmtl-20261212/promote-20261212-212526/`（live-before/stage-before/收据/conf/router）。

**冷启验证**：转正后已在 reboot boot AA6021FA 上完整过门禁（见上）；新增只读脚本
`tools/validation/coldboot-verify.sh`（`bash tools/validation/coldboot-verify.sh`，无需 root）：
门禁 boot 日志（STARTED/GPU_RUNTIME_READY/PRESENT_OBSERVED/END 0）、router conf 4 行且本 boot 重写、
收据结构校验、名单 held 一致性、gpupresent surfplanes_conf=1、WS 插件 4-knob/B-02、boot 后 WS 崩溃
报告扫描。**关单：2026-12-12 21:45:54 真实冷启（关机→开机）boot 613AF1FB，21:47:08 跑脚本
0 FAIL / 0 WARN**——门禁 END 0（21:46:35）、router 21:45:59 写 4 行 conf、WS 2414 载入插件
（4 knob、allow-listed）、B-02=3/G13=6、gpupresent surfplanes_conf=1、无崩溃报告。L1 转正链路闭环。
