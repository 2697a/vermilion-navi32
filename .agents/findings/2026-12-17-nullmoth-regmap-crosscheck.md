# 2026-12-17 NullMoth regmap-report.txt ↔ vermilion-navi32 逐条交叉核对

用户指令："拿 NullMoth 的 regmap-report.txt 跟 vermilion 逐条交叉核对"。
全程只读：NullMoth 报告 + Linux v6.12 头文件（jsDelivr 下载到 /tmp，副本已归档
`~/.vermilion/nullmoth-regmap-20261217/`）+ vermilion-navi32 源码（不加锁、不动硬件）。

核对对象：
- 报告：NullMoth `package/rdna3` 的 `tools/gen/rdna3/regmap.py` 输出，278 条状态行
  （186 same / 83 MOVED / 9 MISSING，相对 RDNA4/gc12 口径）+ 12 条 MMHUB 变体行 + 22 条 SDMA ok 行 + 7 条 FIXUP。
  报告里每条的 **gc11 列** = Linux **gc_11_0_0**（Navi 31 / GC 11.0.0）头文件值，不是 Navi 32 值。
- vermilion 寄存器模型：绝对 dword 常量 = gc_11_0_0 偏移 + IP 段基址；Navi 32 运行时靠
  `PhxAsic.h` 的 `gGcVmShift=0x10`（VM context/aperture 块）与 `gGcL2Shift=0x04`（L2/保护故障块）修正。
- 头文件依据（Linux v6.12）：`gc_11_0_0_offset.h / _sh_mask.h`、`gc_11_0_3_offset.h / _sh_mask.h`、
  `mmhub_3_0_0/1/2_offset.h`、`mp_13_0_0_offset.h`、`nbio_4_3_0_offset.h`。

## 结论

1. **Report 自身自洽**：269 条非 MISSING 状态行的 gc11 列全部等于 Linux gc_11_0_0 头文件的同名偏移
   （GC/SDMA 245/245，MMHUB 12/12，NBIF 6/6，MP 6/6）；MMHUB 变体行 36/36 与 mmhub_3_0_0/1/2 一致；
   SDMA 22 条 ok 行与公式自洽（seg0 = 头文件 +0x600，seg-1 F32_CNTL = +0x20）。report 的 same/MOVED 只是相对 gc12 的位移。
2. **vermilion 真正用到的 report 条目共 28 个**（GC 16、MMHUB 6、MP 5、NBIF 1），全部与 report gc11 列一致；
   另 2 个 GC VM-invalidate 常量（0x291C/0x292E）report 未列（report 的 GcInvEng* 只有 Eng0）。
3. **vermilion 的用法里，除 faultdef/recover 外全部在 Navi 32 上正确**。28 个同值常量 = GC 16 +
   MMHUB 6 + MP 5 + NBIF 1：GC 16 里 6 个（aperture ×2 = 0x28DD/0x28DE、ctx0 ×4 = 0x28E8/0x2953/0x2973/0x2993）
   经 gGcVmShift 正确移位，4 个两版同址（0x2004、0x237B、0x306A、0x3085），6 个故障块常量中 phx_wait 的
   用法加了 gGcL2Shift（正确）；MMHUB/MP/NBIF 全部同址。另 report 未列的 INV_ENG17 ×2（0x291C/0x292E）
   在 `phx_vm.cpp` 里经 gGcVmShift 正确（0x292C/0x293E）。
4. **唯一不一致（6+2 个常量）**：`PhxFaultDef.h` / `PhxRecover.h`（及 `phx_vm.cpp` faultDef* 、`phx_recover.cpp`）
   直接使用**未加移位**的 0x2824/0x2828/0x2829/0x282A/0x282B/0x282C（故障块）和 0x291C/0x292E（ENG17）。
   在 GC 11.0.3 上这些绝对地址落到别的寄存器（见下表）。**两个功能默认关**
   （`debug.phxfaultdef=0`、`debug.phxrecover=0`），本机 `nvram boot-args` 当前为
   `phxdebug=1 v7700phxtrial=1 phxgate=disk phxb169=1 phxbar1g=1`（不含 phxfaultdef/phxrecover），
   所以**今天的运行路径不受影响**；这是潜伏缺陷。
5. **NullMoth 表不能原样用于 Navi 32**：GC+SDMA 245 条非 MISSING 行里，197 条在 gc_11_0_3 同偏移，
   27 条要 +0x10，20 条要 +0x4，1 条（GRBM_STATUS_SE3 0xdaf）在 gc_11_0_3 头文件里不存在
   → **48/245 在 11.0.3 上地址不对**；NullMoth 的表没有 11.0.3 位移机制（regmap 直接对 gc_11_0_0）。
6. 观察项（非错配）：`phx_vm.cpp:200` 写 CONTEXT*_CNTL 的值 0x01fffe07 在 11.0.3 上同时置位新增的
   bit 23/24（SECURE_PROTECTION_FAULT_ENABLE_INTERRUPT/DEFAULT）；11.0.0 上这两位是保留位，值相同。

## 一、Report 对 11.0.3 的分类（复核计数）

| 类别 | 条数 | 说明 |
|---|---:|---|
| gc_11_0_3 同偏移 | 197 | 含全部 SDMA `same` 行、CP/GRBM/SQ 等 |
| 需 +0x10 | 27 | GCMC_VM_FB_LOCATION_BASE/TOP、GCMC_VM_AGP_TOP/BOT/BASE、GCMC_VM_SYSTEM_APERTURE_LOW/HIGH_ADDR、GCMC_VM_MX_L1_TLB_CNTL、GCVM_CONTEXT0_CNTL、CONTEXT0/1 的 PT_BASE/START/END LO/HI（8）、CONTEXT1_CNTL、GCVM_INVALIDATE_ENG0_REQ/ACK/ADDR_RANGE_LO/HI/SEM |
| 需 +0x4 | 20 | GCVM_L2_CNTL/CNTL2/3/4/5、GCVM_L2_STATUS（2 条同名）、GCVM_L2_PROTECTION_FAULT_CNTL/CNTL2/STATUS/ADDR_LO/HI/DEFAULT_LO/HI、GCVM_L2_CONTEXT1_IDENTITY_APERTURE_{LOW,HIGH}_ADDR_LO/HI、GCVM_L2_CONTEXT_IDENTITY_PHYSICAL_OFFSET_LO/HI |
| gc_11_0_3 头文件无此名 | 1 | GRBM_STATUS_SE3（0xdaf） |

即：report 的 gc11 列 = 11.0.0 正确、11.0.3 有 48 条错位。与 vermilion 自带的 `gGcVmShift=0x10`
/ `gGcL2Shift=0x04` 规则（`PhxAsic.h:5-8`）完全一致，这 48 条恰好就是这套规则要修的两组。

## 二、vermilion 用到的 report 条目（28 条）+ 未列条目（2 条）逐条表

基址：GC seg0 0x1260、MMHUB 3.0.1 seg1 0x1A000、MP0 0x16000、MP1 0x16000+0x280、NBIO 0xd20。
"navi32 实际" = vermilion 在 gNav32 shift 下发出的绝对地址；"11.0.3 应为" = gc_11_0_3_offset + 0x1260。

### GC 同址（两版偏移相同，无需 shift）

| vermilion 常量（文件:行） | 绝对地址 | report 条目（gc11） | 11.0.3 = 11.0.0 | 判定 |
|---|---:|---|---|---|
| `PhxFaultDef.h:29` kRegGrbmStatus | 0x2004 | GrbmStatus {0,0xda4} | 0xda4 → 0x2004 | ✓ |
| `PhxRecover.h:26` kRegSqCmd | 0x237B | SqCmd {0,0x111b} | 0x111b → 0x237B | ✓ |
| `phx_ih_irq.cpp:58` (CP_INT_CNTL_RING0) | 0x306A | CpIntCntlRing0 {0,0x1e0a} | 0x1e0a → 0x306A | ✓ |
| `phx_ih_irq.cpp:59` (CP_ME1_PIPE0_INT_CNTL) | 0x3085 | CpMe1Pipe0IntCntl {0,0x1e25} | 0x1e25 → 0x3085 | ✓ |

### GC 需 gGcVmShift (+0x10) 的块（基准值 + 移位后 = 11.0.3）

| vermilion（文件:行） | 基准绝对 | report 条目（gc11） | 11.0.3 偏移→绝对 | navi32 实际 | 判定 |
|---|---:|---|---|---:|---|
| `phx_vm.cpp:20` regCtx0Cntl | 0x28E8 | GcCtx0Cntl {0,0x1688} | 0x1698 → 0x28F8 | 0x28F8 | ✓ |
| `phx_vm.cpp:21` regCtx0BaseLo | 0x2953 | GcCtx0PtBaseLo {0,0x16f3} | 0x1703 → 0x2963 | 0x2963 | ✓ |
| `phx_vm.cpp:22` regCtx0StartLo | 0x2973 | GcCtx0PtStartLo {0,0x1713} | 0x1723 → 0x2983 | 0x2983 | ✓ |
| `phx_vm.cpp:23` regCtx0EndLo | 0x2993 | GcCtx0PtEndLo {0,0x1733} | 0x1743 → 0x29A3 | 0x29A3 | ✓ |
| `phx_vram.cpp:40` gcSysApertureLow | 0x28DD | GcSysApertureLow {0,0x167d} | 0x168d → 0x28ED | 0x28ED | ✓（注释实测 0x28ED 读 0x00200000） |
| `phx_vram.cpp:41` gcSysApertureHigh | 0x28DE | GcSysApertureHigh {0,0x167e} | 0x168e → 0x28EE | 0x28EE | ✓（注释实测 0x0020ffff） |
| `phx_vm.cpp:24` regInvEng17Req | 0x291C | （report 无 ENG17） | 0x16cc → 0x292C | 0x292C | ✓ |
| `phx_vm.cpp:25` regInvEng17Ack | 0x292E | （report 无 ENG17） | 0x16de → 0x293E | 0x293E | ✓ |

Context 步长复核（gc_11_0_3）：CONTEXT1_CNTL 0x1699 / CONTEXT8_CNTL 0x16a0（+1）；CONTEXT1
PAGE_TABLE_BASE_ADDR_LO32 0x1705 / CONTEXT8 0x1713、START 0x1725/0x1733、END 0x1745/0x1753（+2 对）
→ `phx_vm.cpp:198-204` 的 `regCtx0BaseLo()+2*vmid` 等写法正确。

### GC 需 gGcL2Shift (+0x4) 的块

| vermilion（文件:行） | 基准绝对 | report 条目（gc11） | 11.0.3 偏移→绝对 | navi32 实际 | 判定 |
|---|---:|---|---|---:|---|
| `phx_wait.cpp:161` 0x2828 + gGcL2Shift（连读 3 个：STATUS、ADDR_LO、ADDR_HI） | 0x2828 | GcL2FaultStatusLo {0,0x15c8} / GcL2FaultAddrLo {0,0x15c9} / GcL2FaultAddrHi {0,0x15ca} | 0x15cc/0x15cd/0x15ce → 0x282C/0x282D/0x282E | 0x282C | ✓ |
| **未移位**：`PhxFaultDef.h:24-28`、`PhxRecover.h:27-29`、`phx_vm.cpp:479,523,548-550`、`phx_recover.cpp:78-79,110,121` | 0x2824/0x2828/0x2829/0x282A/0x282B/0x282C | GcL2FaultCntl {0,0x15c4}、GcL2FaultStatusLo {0,0x15c8}、AddrLo/Hi {0,0x15c9/0x15ca}、DefaultLo/Hi {0,0x15cb/0x15cc} | 0x15c8..0x15d0 → 0x2828..0x2830 | **0x2824..0x282C（错位）** | ✗（见第三节） |
| **未移位**：`PhxFaultDef.h:28` kRegInvReq/kRegInvAck、`PhxRecover.h:184-190` clearStatus（经 kRegCntl/Status） | 0x291C/0x292E | （report 无 ENG17） | 0x16cc/0x16de → 0x292C/0x293E | **0x291C/0x292E（错位）** | ✗ |

### MMHUB（3.0.1 seg1 = 0x1A000）

report 的 12 条 MMHUB 变体行：3_0_0 与 3_0_1 偏移相同（3_0_1 在 seg1），3_0_2 全部不同。
vermilion 用到的 6 条 report 条目 + 23 条 report 未列条目，全部与 mmhub_3_0_1_offset.h 同名同偏移：

| vermilion（文件:行） | 绝对 | 头文件（3.0.1 seg1 + 0x1A000） | report | 判定 |
|---|---:|---|---|---|
| `PhxNativeABI.h:86` MMMC_VM_FB_LOCATION_BASE | 0x1A8EC | MMMC_VM_FB_LOCATION_BASE 0x8ec | MmFbLocationBase {0,0x8ec}（3_0_1 {1,0x8ec}） | ✓ |
| `PhxNativeABI.h:87` MMMC_VM_FB_LOCATION_TOP | 0x1A8ED | 0x8ed | MmFbLocationTop {0,0x8ed} | ✓ |
| `PhxNativeABI.h:88` MMMC_VM_FB_OFFSET | 0x1A8D7 | 0x8d7 | MmFbOffset {0,0x8d7} | ✓ |
| `phx_sysctl.cpp:186` kMmL2Cntl | 0x1A700 | MMVM_L2_CNTL 0x700 | MmL2Cntl {0,0x700} | ✓ |
| `phx_sysctl.cpp:189` kMmCtx0Cntl | 0x1A740 | MMVM_CONTEXT0_CNTL 0x740 | MmCtx0Cntl {0,0x740} | ✓ |
| `phx_sysctl.cpp:191` kMmCtx0BaseLo | 0x1A7AB | MMVM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LO32 0x7ab | MmCtx0PtBaseLo {0,0x7ab} | ✓ |
| `phx_sysctl.cpp:186-192` 其余 23 个 kMm*（L2Cntl2-5 0x701/0x702/0x718/0x71E、L2Status 0x703、FaultCntl2 0x709、FaultStatus 0x70C、FaultAddrLo/Hi 0x70D/70E、FaultDefLo/Hi 0x70F/710、IdApLowLo 0x712、BankSel 0x71B、Eng0Sem 0x751、Eng17Sem 0x762、Eng17Req 0x774、Eng17Ack 0x786、Eng0RangeLo 0x787、Ctx0StartLo 0x7CB、Ctx0EndLo 0x7EB、SysapDefLsb/Msb 0x8D8/8D9、MxL1TlbCntl 0x8F3） | 0x1A7xx–0x1A8Fx | mmhub_3_0_1 同名同偏移 | 不在 report | ✓ |

MMHUB context 步长（mmhub_3_0_1）：CONTEXT1_CNTL 0x741 / CONTEXT8 0x748（+1）；PT_BASE 0x7ad/0x7bb、
START 0x7cd/0x7db、END 0x7ed/0x7fb（+2 对）→ `phx_vm.cpp:205-223` 的 `kMmCtx0* + vmid / +2*vmid` 正确。

### MP（mp_13_0_0，MP0 0x16000+0x0–0xFF，MP1 0x16000+0x280+）

| vermilion（文件:行） | 绝对 | mp_13_0_0 | report 条目 | 判定 |
|---|---:|---|---|---|
| `PhxNativeABI.h:91` C2PMSG_58 | 0x1607A | MP0_SMN_C2PMSG_58 0x07a | 不在 report | ✓ |
| `PhxNativeABI.h:92` C2PMSG_64 | 0x16080 | MP0_SMN_C2PMSG_64 0x080 | PspRingStatus（MPASP_SMN_C2PMSG_64 → 改名 MP0_） | ✓ |
| `PhxNativeABI.h:93-96` C2PMSG_67/69/70/71 | 0x16083/85/86/87 | MP0_SMN_C2PMSG_67/69/70/71 0x083/085/086/087 | 不在 report | ✓ |
| `PhxNativeABI.h:97` C2PMSG_81 | 0x16091 | MP0_SMN_C2PMSG_81 0x091 | PspSosVersion | ✓ |
| `PhxNativeABI.h:142-144` SMU MSG/ARG/RESP | 0x16282/0x16292/0x1629A | MP1_SMN_C2PMSG_66/82/90 0x282/0x292/0x29a | SmuMsg/SmuArg/SmuResp（相对 gc12 属 MOVED 到 MP1） | ✓ |
| `phx_psp_smu.cpp:268` kDalMsgReg/kDalArgReg/kDalRespReg | 0x1628A/0x16273/0x16274 | MP1_SMN_C2PMSG_74/51/52 0x28a/0x273/0x274 | 不在 report | ✓（仅名字对照） |

### NBIF / report FIXUP

| vermilion（文件:行） | 绝对 | 头文件 | report | 判定 |
|---|---:|---|---|---|
| `PhxNativeABI.h:136` PHX_NBIO_REMAP_HDP_MEM_FLUSH_CNTL | 0xE4D | nbio_4_3_0 BIF_BX0_REMAP_HDP_MEM_FLUSH_CNTL 0x12d（NBIO base[2] 0xd20） | NbifRemapHdpMemFlush {2,0x12d} same | ✓ |
| `PhxNativeABI.h:150` PHX_PPSMC_GetDriverIfVersion | 0x03 | — | FIXUP kSmuMsgGetDriverIfVersion 0x03 | ✓ |
| `PhxNativeABI.h:148-154` 其余 PPSMC 消息号（Test 0x01、GetSmuVersion 0x02、GetRunningSmuFeatures Low/High 0x0C/0x0D、Allow/DisallowGfxOff 0x28/0x29、EnableAll 0x06、Mask 0x04/0x05、DRAM addr 0x0E-0x11、Transfer 0x12、RunDcBtc 0x36） | — | — | report FIXUP 的 kSmuFeat* 位号 vermilion 未引用；report 的 kRlcBoot*/kSdma* FIXUP 也未引用 | 不适用 |

## 三、唯一不一致：PhxFaultDef / PhxRecover 未加 shift（默认关的潜伏缺陷）

`PhxFaultDef.h:23` 与 `PhxRecover.h:25` 注释写的是 "gc_11_0_0 offsets + the GC base 0x1260"。
`PhxFdEnv`（`phx_vm.cpp:432-439`）与 `PhxRecEnv`（`phx_recover.cpp:110` 附近）直接调 `rreg/wreg`
（原始绝对地址），整个 `PhxFaultDef.h`/`PhxRecover.h`/`phx_recover.cpp` 里没有任何 `gGcL2Shift`/`gGcVmShift`。
在 GC 11.0.3（Navi 32）上这些地址落到（gc_11_0_3_offset.h 绝对 + 0x1260）：

| vermilion 常量 | 实际发出的绝对 | 11.0.3 上该地址是谁 | 11.0.3 上正确应为 |
|---|---:|---|---:|
| kRegCntl 0x2824（fd:24 / rec:27） | 0x2824 | GCVM_DUMMY_PAGE_FAULT_CNTL (0x15c4) | 0x2828 (0x15c8) |
| kRegStatus 0x2828（fd:25 / rec:28） | 0x2828 | GCVM_L2_PROTECTION_FAULT_CNTL (0x15c8) | 0x282C (0x15cc) |
| kRegAddrLo 0x2829（fd:26 / rec:29） | 0x2829 | GCVM_L2_PROTECTION_FAULT_CNTL2 (0x15c9) | 0x282D (0x15cd) |
| kRegAddrHi 0x282A（fd:26 / rec:29） | 0x282A | GCVM_L2_PROTECTION_FAULT_MM_CNTL3 (0x15ca) | 0x282E (0x15ce) |
| kRegDefLo 0x282B（fd:27） | 0x282B | GCVM_L2_PROTECTION_FAULT_MM_CNTL4 (0x15cb) | 0x282F (0x15cf) |
| kRegDefHi 0x282C（fd:27） | 0x282C | GCVM_L2_PROTECTION_FAULT_STATUS (0x15cc) | 0x2830 (0x15d0) |
| kRegInvReq 0x291C（fd:28） | 0x291C | GCVM_INVALIDATE_ENG1_REQ (0x16bc) | 0x292C (0x16cc) |
| kRegInvAck 0x292E（fd:28） | 0x292E | GCVM_INVALIDATE_ENG1_ACK (0x16ce) | 0x293E (0x16de) |

（kRegGrbmStatus 0x2004、kRegSqCmd 0x237B 两版同址，不受影响。）

若在 Navi 32 上真的打开（**推断**，未实测；由代码路径 + 头文件定义推出）：
- `phxfd::enable()` 第一步 `rd(kRegCntl) != kCntlBoot(0x2)` 读的是 DUMMY_PAGE_FAULT_CNTL，除非恰好
  等于 0x2 否则返回 `kNotBoot` → **不写任何寄存器**（拒绝路径安全，但功能永不生效）。
- 若碰巧过闸：DEFAULT_ADDR 会写进 MM_CNTL3/MM_CNTL4，CNTL 会写进 DUMMY_PAGE_FAULT_CNTL，flush 打到
  ENG1 而非 ENG17；回读校验也会读错位，大概率以 kAddrMismatch/kCntlMismatch 走恢复分支。
- `faultDefStat`、`recoverPoll` 的 STATUS 读取会读到 CNTL/DUMMY_PAGE_FAULT_ADDR_LO 等别的寄存器，
  decode 无意义；`clearStatus()` 的 RMW 会写 DUMMY_PAGE_FAULT_CNTL bit0。
- 现状：两功能默认 0（`phx_sysctl.cpp:218` 注释 "Boot default 0"），本机 boot-args 不含
  `phxfaultdef`/`phxrecover` → **当前运行无影响**。修法 = 给这 6+2 个常量按 `gGcL2Shift`/`gGcVmShift` 加移位
  （并让 host 测试核对 navi32 地址）；本轮只核对、不修改。
- host 测试 `tests/mock/faultdef_test.sh` / `recover_test.sh` 用记录器 E，只测流程不校验地址对 ASIC 的正确性，
  所以移植时没暴露；`docs/NAVI32.md` 的 b126/b127 移植记录也只提了 host 测试结果。

## 四、字段级核对（sh_mask 11.0.0 vs 11.0.3）

- **GRBM_STATUS**：GUI_ACTIVE bit 31 两版相同（`phx_vm.cpp:573` 的 `grbm >> 31` ✓）；report 的字段差异是
  gc11 vs gc12（SC_CLEAN / GDS_BUSY 等），与 vermilion 无关。
- **SQ_CMD**：CMD 0-3、MODE 4-6、CHECK_VMID 7、WAVE_ID 16-20、QUEUE_ID 24-26、VM_ID 28-31 两版相同；
  `kKillBase=0x93`（bits 0,1,4,7 = CMD 3 KILL、MODE 1 BROADCAST、CHECK_VMID ✓）+ `vmid<<28` ✓。
- **CP_INT_CNTL_RING0 / CP_ME1_PIPE0_INT_CNTL**：TIME_STAMP_INT_ENABLE = bit 26（mask 0x04000000）两版相同 ✓。
- **GCVM_L2_PROTECTION_FAULT_CNTL**：CLEAR bit0、ALLOW_SUBSEQUENT bit1、11 个 *_ENABLE_DEFAULT
  占 bits 2–12（RANGE/PDE0/PDE1/PDE2/TRANSLATE_FURTHER/NACK/DUMMY_PAGE/VALID/READ/WRITE/EXECUTE），
  两版同名同移位；`kEnableDefault=0x1FFC` 恰为 bits 2–12，`kCntlBoot=0x2` = ALLOW 位，
  `kCntlClear=0x1` = CLEAR 位 ✓；bits 13/29/30/31 保持 0 ✓。
- **GCVM_L2_PROTECTION_FAULT_STATUS**（`phx_vm.cpp:572`、`phx_wait.cpp:164-167`、`PhxRecover.h:49-52`）：
  MORE_FAULTS 0、WALKER_ERROR 1–3、PERMISSION_FAULTS 4–7、MAPPING_ERROR 8、CID 9–17（mask 0x3FE00）、
  RW 18、VMID 20–23（0xF00000）两版相同 ✓（11.0.3 只多了 bit 30 FED，未解码，无害）。
  ADDR_LO/HI 的取址 `((hi & 0xF) << 32 | lo) << 12`（44 位页帧）两版一致 ✓。
- **GCVM_INVALIDATE_ENG17_REQ**：PER_VMID_INVALIDATE_REQ bit0、FLUSH_TYPE 16–17、INVALIDATE_L2_PTES/PDE0/PDE1/PDE2/L1_PTES
  bits 19–23 两版相同；`kInvVmid0=0x00F80001` = VMID 0 + 五种 flush ✓（bit24 CLEAR_FLAG 保持 0）。
- **GCVM_CONTEXT*_CNTL**：`phx_vm.cpp:200` 值 0x01fffe07 = bits 0,1,2（ENABLE_CONTEXT、DEPTH=3）+ bits 9–22
  （14 个 *_PROTECTION_FAULT_ENABLE_INTERRUPT/DEFAULT）两版相同；**11.0.3 新增 bit 23/24
  SECURE_PROTECTION_FAULT_ENABLE_INTERRUPT/DEFAULT，同一数值在 navi32 上把这两位也置 1**（11.0.0 为保留位）。
  观察项：Linux gc_11_0_3 也是全 1 模式，且这是既定值，不改判定；MMHUB 侧 `phx_vm.cpp:212,223` 写同一值。

## 五、范围外

- **SDMA**：report 的 24 条 SDMA 行（8 same / 14 moved / 2 missing）与 vermilion 无关——`src/` 里没有任何 SDMA 寄存器引用（grep 无命中）。
- **DCN 3.2 显示**（0x34C0 基址的 DCN 块、`PhxDdc.h`/`PhxPipe0/2.h`/`PhxDmub.h` 等，~500 个字面量）：
  NullMoth report 不覆盖显示 IP。
- report 里其余 ~240 条 GC/NBIF/MP/MMHUB 条目（CP 队列、RLC、着色器、SDMA 等）vermilion 未引用 = NullMoth 自用。

## 六、复用到 vermilion 的判定（接上一轮"可复用性"问题）

- NullMoth 的 regmap 表**不能直接拿来当 Navi 32 地址表**：48/245 条在 11.0.3 上错位或不存在；
  且它是 NullMoth 自己的命名/段号（gc12 段号为主，gc11 列只是对照），与 vermilion 的绝对地址体系不同。
- vermilion 自己的"gc_11_0_0 基准 + gGcVmShift/gGcL2Shift"模型在本次核对的全部寄存器上成立，
  唯一缺口是 PhxFaultDef/PhxRecover 这两个默认关的调试功能。
- report 的价值：作为独立的第三方交叉检查，确认 gc_11_0_0 基准值（269/269 一致）与两版 47+1 条差异清单。

## 复现 / 归档

- 报告原文：`~/.vermilion/nullmoth-regmap-20261217/regmap-report.txt`（12-17 自 NullMoth `rdna3-port.patch` 的 package/rdna3 提取）
- 头文件：同目录 `linux_gc_11_0_0_offset.h`、`linux_gc_11_0_0_sh_mask.h`、`linux_gc_11_0_3_offset.h`、
  `linux_gc_11_0_3_sh_mask.h`、`linux_mmhub_3_0_{0,1,2}_offset.h`、`linux_mp_13_0_0_offset.h`、`linux_nbio_4_3_0_offset.h`
  （来源 `cdn.jsdelivr.net/gh/torvalds/linux@v6.12/drivers/gpu/drm/amd/include/asic_reg/...`）
- 对照：本地 RedNavi 克隆 `上游/RedNavi`（01b8490）`RedNavi/gc_regs.h`（primary=11.0.3, alt=11.0.0）、
  `docs/COMPAT.md:84`（11.0.3 自有一套 memory-hub 偏移，11.0.0 数字在 7800 XT 上写到无关寄存器）。
