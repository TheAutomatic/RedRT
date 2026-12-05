# 新增 6 款 RT/PT 大作 RGP 扩展摸底报告（2026-11-30 ~ 2026-12-04）

> **文档定位**：继 [portal_rtx_validation.md](./portal_rtx_validation.md)（*Portal with RTX* 实机闭环报告）之后，补全截至 **`2026-12-04`** 新增采集与离线深度剖析的 **6 款光追/路径光追大作（17 份新 `.rgp` + 实机配置/OpenRR/OptiScaler 日志）**，汇总形成 **11 款游戏全量摸底总账**，彻底界定 `RedRT`、`OpenRR` 与启动器伪装策略的工程边界。

---

## 一、11 款光追游戏全量摸底总账（RX 9070 XT / RDNA4）

| 游戏 | 引擎 / API | 光追形态（ELF 实测） | 光追主力波前 | OMM / SER 实测 | 主瓶颈 / 异常发现 | `RedRT` 结论 |
|---|---|---|---|---|---|---|
| ***Portal with RTX*** | DXVK-Remix / **Vulkan PT** | `RT_STAGE` + 稀疏 `compact_active_pixels` CS | RT W32；压缩核默认被 `sg=64` 锁死 | `omm=0` / 无硬件 SER | 驱动报 `subgroupSize=64` 强制禁用稀疏光追 | ✅ **已落地提帧 `2.54×`**（`20.98 → 53.36 FPS`） |
| ***Minecraft RTX*** | DXVK-Remix / **Vulkan PT** | `RT_STAGE` + 稀疏 CS + mipgen FB | RT W32；压缩核需 W32；mipgen 缺 `CB` 位 | `omm=0` / 无硬件 SER | `subgroupSize=64` 禁稀疏 + `VUID-00877/00895` 远景全黑 | ✅ **已双修落地**（远景复明 + ~51.8 FPS） |
| ***Cyberpunk 2077*** | REDengine 4 / **DX12 PT** | `RT_STAGE` + Inline CS | **100% Wave32** + DynVGPR | `omm=0` / 无 DXR 1.2 SER | L0 `61.7%` 塌陷、MemStall `40.5%`、BVH8 填充 `55.4%` | ❌ 无 W64 退化；留作 Linux RADV/未来 SER |
| ***影之刃零（PBZ）*** | UE5.7 / **DX12 RT3/PT** | Mega `StateObject`（`363 CHS/238 AHS`） | **100% Wave32** + DynVGPR | `omm=0` / 无 SER | 1 KB 调用栈 + 多材质致光追窗 `I$` 跌至 `85.4%` | ❌ 无 W64 退化；待真 SER |
| ***CONTROL Resonant*** | Northlight / **DX12 混合 PT** | `RT_STAGE` + 重度 Inline CS | **100% Wave32** | `omm=0` / 无 SER | 偶发 `GPUBusy` 冲高；`R11G11B10F` 令 OpenRR 走 `d3d_pack` | ❌ 无 W64 退化 |
| ***生化危机：安魂曲（RE9）*** | RE Engine / **DX12 PT** | **20 个纯 Inline RayQuery CS**（`DXR_StateObj=0`） | **20/20 全 Wave32** + DynVGPR + `scr=0` | `omm=0` / 无 SER | RE 核最高达 `104 KB` / `125 VGPR` / `10× BVH8`；OpenRR `fmt=67` | ❌ 无 W64 退化 |
| ***PRAGMATA（识质存在）*** | RE Engine / **DX12 RT** | **15 个纯 Inline RayQuery CS**（`DXR_StateObj=0`） | **15/15 全 Wave32** + `scr=0` | `omm=0` / 无 SER | 同 RE Engine 特征：`Color/Output` 均 `fmt=67` | ❌ 无 W64 退化 |
| ***007：初光*** | Glacier / **DX12 RT** | **1,063 个 `RT_STAGE`（`DXR_StateObj=1`）** + 1 遍历核 | **1,063/1,063 全 Wave32** + DynVGPR + `scr=0` | `omm=0` / 无 SER | 单核最大 `182 KB / 128 VGPR`；OpenRR `fmt=10` `direct_output=1` | ❌ 无 W64 退化 |
| ***阿凡达：潘多拉边境*** | Snowdrop / **DX12 RT** | **23 个 Inline RayQuery CS**（A/B 实锤） | **23/23 全 Wave32**（裸跑 / AMD 伪装 / `Dxgi=false`+OpenRR） | `omm=0` / 无 SER | **OptiScaler 默认 N 卡 DXGI 伪装会诱发退回 `7.6 ms` 软 BVH** | ✅ 无需改 Shader；`StreamlineSpoofing=true + Dxgi=false` + OpenRR 已 3 帧实测闭环 |
| ***DOOM：黑暗时代*** | idTech 8 / **Vulkan RT** | `75` `RT_STAGE` + `105` `Inline RayQuery CS` | **180/180 全 Wave32**（`W64=0`） | `omm=0` / 无 SER | 原生 Vulkan 已满配 Wave32（`BVH8_CO=126`, `RT_CO=180`） | ❌ **安全透传，无提帧空间** |
| ***夺宝奇兵：古老之圈*** | idTech 7 / **Vulkan PT** | `132` `TraceRays` + `4` Inline CS + `297` PS(W64) | **主 PT 132/132 + CS 4/4 全 Wave32** | `omm=0` / 无 SER | ~3,000 次/帧 BVH 重建（`14–21%`）、`13.3 GB` 爆显存；旧版 `OpenRR 0.1.7` 慢倍增 | ❌ **已默认拉满，安全透传** |

---

## 二、新增 6 款游戏逐项深度取证

### 2.1 *生化危机：安魂曲*（RE9 / Capcom RE Engine DX12 Path Tracing）
- **采集信息**：4K `PathTracing_Standard` + `DLSS MaxPerformance`（实际 NGX 为 `1920×1080 -> 3840×2160`），驱动 `26.20.25.01`。
- **底层 Shader 形态**（`20,289` COs）：
  - `DXR_StateObj = 0`，`RT_STAGE = 0`，完全使用 **20 个 Inline RayQuery Compute Shader**（最大核 `104,716 B`、`125 VGPRs`、含 `10` 条 `image_bvh8_intersect_ray`），**20 / 20 全部原生 `Wave32 + Dynamic VGPR + scratch = 0`**。
- **OpenRR 实测（`v0.1.7.1plus3`, `7d38831`）**：
  - RE Engine 的 `Color` 与 `Output` 均为 `DXGI_FORMAT_R9G9B9E5_SHAREDEXP`（`fmt=67`），导致 `direct_output=0`，`d3d_pack` 额外消耗 **`0.22–0.25 ms`**；
  - 本次同时给到 10 路 NGX 引导图（含 `DLSS.DisocclusionMask` `fmt=54` 与 `DLSSD.ScreenSpaceSubsurfaceScatteringGuide` `fmt=54`）；
  - 在 `26.20.25.01` + RGP 挂钩下 `selftest_tex` 失败（`sampler=0`），`post_f_lt` 回退手动历史混合，总耗时 **`7.23–8.42 ms`**（`network 7.04–8.15 ms`）。
- **RGP 质检记录**：`生化危机-安魂曲_雨夜街道_235518.rgp` 虽开启 `SPM`（36 计数器）且 Queue 显示整帧 `29.50 ms + 1.35 ms`，但控制器误留在 `renderop / dispatch`，SQTT 仅录到 `2.04 ms`（`153` 事件、`openrr_ev=0`）。因 20/20 PT 核已确认全 Wave32，无需重抓。

### 2.2 *PRAGMATA（识质存在）*（Capcom RE Engine DX12 RT）
- **底层 Shader 形态**：检查两批（`PRAGMATA_基地舱室_061833.rgp` 含 `12,870` COs；`识质存在_基地场景_001724.rgp` / `植栽温室走廊_002743.rgp` 含 `7,787` / `9,442` COs）——`DXR_StateObj = 0`，**15 / 15 个 Inline RayQuery Compute Shader 全部原生 Wave32、`scratch = 0`**。
- **OpenRR 实测（`v0.1.7.1plus3`）**：同为 RE Engine，`Color/Output` 均 `fmt=67`（`direct_output=0`），`1280×720 -> 3840×2160` 稳态 **`5.27–5.79 ms`**（`pack 0.23–0.24 ms`，`sampler=0`）。

### 2.3 *007：初光（007 First Light）*（IOI Glacier Engine DX12 RT）
- **底层 Shader 形态**（`35,224` / `35,231` COs）：
  - 与 RE Engine 相反，采用典型 **DXR `DispatchRays` StateObject 架构**（`DXR_StateObj = 1`，`Inline RayQuery CS = 0`）：共 **1,063 个 `RT_STAGE` 着色器 + 1 个 `bvh8` 统一遍历核**（最大单核 `182,668 B`、`128 VGPRs`），**1,063 / 1,063 全部原生 `Wave32 + Dynamic VGPR + scratch = 0`**（另 1 个未归属 `unk`）。
- **OpenRR 实测（`v0.1.7.1plus3`）**：`Color/Output` 为 `fmt=10`（FP16），`direct_guides=1 direct_output=1`（`pack = 0.000 ms`），`1920×1080 -> 3840×2160` 因 RGP 下 `sampler=0` 耗时 `8.41 ms`；实景两份 `.rgp` 同样因 RDP `renderop / dispatch` 模式仅录到 `0.32–1.53 ms`（`2–7` 事件），但全量 ELF 已摸清，无需重抓。

### 2.4 *阿凡达：潘多拉边境（Avatar: Frontiers of Pandora）* —— 四向 A/B/C/D 根因与修复实锤（6 帧对照）
此前最初抓包中硬件 `Ray-box = 0`，曾被质疑“PC 版可能全靠 Snowdrop 软件 BVH”。通过四组同画质（`rtspec=5, rtdiffuse=4, bvhQuality=1, ss reflection4=0`）整帧对照（含修正配置后的 3 场景实测复现），**一锤定音**：

| 对照样本 | 注入与伪装配置 | 帧时 (`spm_frame_ms`) | 事件 / 屏障 | `BVH8_CO` | `Ray-box` 硬件求交 | `Ray-triangle` | 主光追特征与结论 |
|---|---|---|---|---:|---:|---:|---|
| **`9070XT未装插件版`** (`025902`) | **纯原版裸跑**（无 OptiScaler / 无 OpenRR） | `17.06 ms` | 6,445 / 764 | **23**（23/23 W32） | **`50,127,376`** | **`6,252,996`** | ✅ **原生硬件 DXR 1.1**：#1 RT Pass 仅 `1.083 ms`，`CmdDispatchBuildBVH=18`，`RT` 占波次周期 `13.8%` |
| **`7900XT伪装7900XTX版`** (`031428`) | OptiScaler `SpoofedVendorId=0x1002 / 0x744C` (7900 XTX)，无 OpenRR | `13.99 ms` | 7,389 / 737 | **23**（23/23 W32） | **`34,684,448`** | **`4,389,990`** | ✅ **硬件 DXR 1.1 完整保留**：#1 RT Pass 仅 `0.505 ms`，`CmdDispatchBuildBVH=18`，证伪“OptiScaler Hook 必坏光追” |
| **`有插件初始版`** (`012449`) | OptiScaler 默认 **N 卡伪装** (`Found NVIDIA GPUs: 1`) + OpenRR + DLSS RR | `24.65 ms` | 6,792 / 689 | **`0`** | **`0`** | **`0`** | ❌ **退化为纯软件 Compute BVH**：#1=`4.987 ms`（软件光追共 `~7.6 ms` / 31%）；OpenRR 因 `sampler=0` 致 `post_f=3.004 ms`（共 `8.56 ms`） |
| **`Dxgi=false+OpenRR 溪流`** (`220732`) | `StreamlineSpoofing=true + Dxgi=false` + `OpenRR v0.1.7.1plus6` (单卡 9070 XT) | `32.12 ms` (OSD `28.28 ms`) | 9,529 / 830 | **23**（23/23 W32） | **`238,433,744`** | **`35,097,278`** | ✅ **硬件 DXR 1.1 + OpenRR 双满血**：硬件 RT 占 `23.6%`（`~7.58 ms`）；OpenRR `21` dispatches（`ACO FP8+FP16`、`direct_guides=1 direct_output=1`，日志稳态 `10.95–11.01 ms`，RGP 采样 `12.80 ms`） |
| **`Dxgi=false+OpenRR 营地`** (`221246`) | 同上（4K Quality `1440p->4K`） | `30.63 ms` (OSD `27.55 ms`) | 12,452 / 845 | **23**（23/23 W32） | **`129,393,326`** | **`23,896,154`** | ✅ **双满血复现**：硬件 RT 占 `11.6%`（`~3.53 ms`）；OpenRR `21` dispatches（RGP `12.28 ms`，气泡 `0.004 ms`） |
| **`Dxgi=false+OpenRR 岩壁`** (`221452`) | 同上（4K Quality `1440p->4K`） | `29.53 ms` (OSD `23.50 ms`) | 13,562 / 1,049 | **23**（23/23 W32） | **`90,252,262`** | **`12,702,558`** | ✅ **双满血复现**：硬件 RT 占 `7.6%`（`~2.20 ms`）；OpenRR `21` dispatches（RGP `12.27 ms`，气泡 `0.003 ms`） |

- **工程定论**：
  1. RX 9070 XT 原版对《阿凡达》**完全支持硬件 DXR 1.1 Inline RayQuery（23/23 Wave32）**，“没有 DXR”纯属误判。
  2. 软件光追回退由 **全局无脑开启 `Spoofing.Dxgi = true`（对游戏渲染器本体伪装 NVIDIA）+ DLSS RR / OpenRR 触发路径切换**引起。
  3. **启动器通用伪装策略修正**：对包含 `sl.interposer.dll` 的现代 Streamline 游戏，**不要全局开启 N 卡 `Dxgi = true`**；应默认使用 **`StreamlineSpoofing = true` + `Dxgi = false`**（只向 Streamline 暴露 N 卡以解锁 DLSS 光线重建，让游戏引擎继续看到真 AMD 显卡走原生 DXR），仅在非 Streamline 或强校验 DXGI 的老游戏上才按需启用 `Dxgi = true` / `DxgiBlacklist`。
  4. **单变量闭环实测通过（2026-12-04）**：保留 `openrr-amd.asi` (`v0.1.7.1plus6`)，仅设 `StreamlineSpoofing = true` + `Dxgi = false`，`hkD3D12CreateDevice` 正确识别 `AMD Radeon RX 9070 XT`，3 个场景全部恢复 **23/23 Wave32 + DynVGPR + scratch=0** 硬件 BVH8（`90M–238M Ray-box`），同时 OpenRR D3D12 Direct（`ACO strict` + `FP8` + `direct_guides=1 direct_output=1`，`ingest=0.001 ms / pack=0.000 ms`，吃进 8 路含 SSS 引导图）连续 33,000+ 帧稳跑 `10.95–11.01 ms`。

### 2.5 *DOOM：黑暗时代（DOOM: The Dark Ages）*（idTech 8 原生 Vulkan RT）
- 检查 `DOOM-黑暗时代_实景_034040.rgp`（`controller = frame`, `sqtt = 75 MB`, `active = 32.08 ms`, `events = 644`, `CO = 1,304`, `RT_CO = 180`, `BVH8_CO = 126`, `OMM = 0`）：
- 内嵌全部 **180 个 RT/BVH8 Shader** 为 **`75` 个 `RT_STAGE` + `105` 个 `Inline RayQuery CS`**，**180 / 180 全部原生 Wave32（`Wave64 = 0`）**。因核心光追架构已完全确认全 Wave32 且同源 idTech 8，无 `RedRT` 提帧空间。

### 2.6 *夺宝奇兵：古老之圈（Indiana Jones and the Great Circle）*（idTech 7 原生 Vulkan PT — 4 帧实机审计）
分别在 `2026-12-01`（`OpenRR 0.1.7`, `1080p -> 4K` Performance）与 `2026-12-03`（`OpenRR v0.1.7.1plus6`, `1440p -> 4K` Quality 连续 3 帧）完成整帧抓包：

| 样本 / 配置 | 分辨率（主视口 / 次视口） | RGP 实测帧时 | 硬件光追求交（前 ~39ms SPM 窗） | #1 `TraceRays` PT 占比 / 墙钟 | #2 BVH 构建次数 / 占比 / 墙钟 | OpenRR 实测耗能与路径 |
|---|---|---|---|---|---|---|
| `2026-12-01` (`021538`, `OpenRR 0.1.7`) | `1920×1080 -> 4K` / `640×360 -> 540p` | `62.54 ms`（SQTT `63.73 ms`） | `458.9M` Box / `103.5M` Tri | `49.18%` / `33.47 ms` | 2,848 次 / `17.77%` / `11.17 ms` | **拷贝模式 `ONR_RR_DIRECT=0`**：主视口 **`12.04–12.33 ms`**（`ingest 0.72 + pack 0.44`）+ 次视口 `1.81 ms` |
| `2026-12-03` 帧1 (`233429`, `v0.1.7.1plus6`) | `2560×1440 -> 4K` / `853×480 -> 720p` | `73.19 ms` HUD（SQTT `118.41 ms`） | `469.6M` Box / `96.0M` Tri | `54.56%` / `77.76 ms` | 2,838 次 / `16.60%` / `20.01 ms` | **`both-direct` + ACO + FP8 + `sampler=1`**：主视口 clean **`9.98–10.31 ms`**（`ingest 0.14`, **`pack 0.007–0.012`**）+ 次视口 `1.73 ms` |
| `2026-12-03` 帧2 (`233610`, `v0.1.7.1plus6`) | 同上（Quality） | `112.47 ms` HUD（SQTT `121.17 ms`） | `395.9M` Box / `93.7M` Tri | `48.44%` / `69.72 ms` | 3,038 次 / `21.28%` / `30.81 ms` | 同上（`raw` 因 `13.27/13.28 GB` 爆显存抖至 `12.9–15.1 ms`） |
| `2026-12-03` 帧3 (`233835`, `v0.1.7.1plus6`) | 同上（Quality） | `111.48 ms` HUD（SQTT `115.52 ms`） | `320.5M` Box / `69.6M` Tri | `54.96%` / `72.80 ms` | 2,919 次 / `14.26%` / `18.28 ms` | 同上 |

- **全量 433 个 RT/BVH8 ELF 精确拆解（4 帧一致）**：
  - **主路径光追 `vkCmdTraceRaysKHR`（`132` COs）**：`1` 个统一 `_cs_` 分发器（`1920 B`, `vgpr=13`, `dyn=1`）+ `131` 个 `RT_STAGE` 子核（`_rgen_1` 等）——**132 / 132 全部原生 `Wave32 + Dynamic VGPR + scratch = 0`**！
  - **Compute Inline RayQuery（`4` COs）**：**4 / 4 全部原生 `Wave32`**（4 帧合计约 `3.10–4.36 ms`）。
  - **为何初扫出现 `297` 个 Wave64 BVH8 ELF？**：经 `.symtab` 与 `.note` 逐一核查，**297 / 297 全都是图形像素着色器（`_amdgpu_ps_main` / NGG PS）**，全帧仅运行 `0.02–0.35 ms`（`< 0.9%` 波次周期），不属于优化目标。
- **`OpenRR v0.1.7.1plus6` 升级收益实证**：
  - 升级后自动命中 `ACO strict + VK_EXT_shader_float8 + VK_KHR_pipeline_binary + direct mode=both-direct + sampler=1`；
  - 即使渲染输入从 `1080p` 拉高到 **1.78 倍像素量的 `1440p`**，主视口 `clean` 仍只需 `9.98–10.31 ms`，其中拷贝与打包开销（`ingest+pack`）从旧版的 `1.16 ms` 降至 **`0.15 ms`**（`pack` 几乎归零）。
  - 同时确认游戏中存在的 `853×480 -> 1280×720`（`1.73 ms` / `113 MB` VRAM）属于 idTech 7 自己申请的 **第 2 个低分辨率辅助视口（`viewport 2`）**，仅在部分过场/辅助相机激活（`frame 1200` 后即停止调用）。
- **结论**：《夺宝奇兵》已被驱动与引擎拉满（慢在 1440p 路径光追硬算力、每帧 ~3,000 次 BVH 重建与 13.3 GB 顶满显存），`RedRT` 无可插手的无损提帧点，作为“安全透传”结案。

---

## 三、工具链与采集质检防踩坑记录

1. **`RadeonDeveloperPanelCLI` 持久化状态陷阱**：RDP 会记住上次调试使用的 `renderop / dispatch` 触发器。在该模式下 RGP GUI 顶部仍会基于 CPU 帧标记算出看似正常的 `13–29 ms`，导致误判已抓全帧；实际 SQTT 仅录到 `0.3–2.5 ms` 切片，且大作缓存 1–3.5 万个 CodeObject 会使 `.rgp` 仍高达 `150–960 MB`。必须同时校验 **`controller == frame` + 几千个有效事件 + 千万级着色像素 + 千万级以上 `Ray-box` 采样**。
2. **《阿凡达》同会话二次抓帧挂死**：`afop.exe` 在同一进程会话内第 2 次 RGP dump 容易卡在 18%/38%，实测重启游戏重开新会话首次触发即稳过。
3. **`>100 ms` 极重帧的 SPM 缓冲截断**：128 MB SPM 缓冲在 `~38–40 ms` 写满后会提前截断计数（`spm_frame_ms ≈ 38–40 ms`），而 `256 MB` SQTT 仍能录下完整 `115–121 ms` 全帧；解读重帧计数器时不可将前 40 ms 采样与全帧 SQTT 混算比率。
4. **`rgp_analyzer` Vulkan `no_comment` 误归因边界**：AMD Vulkan ACO 驱动编译的所有游戏 Shader 均不含 `.comment` 段，`rgp_analyzer` 原先用 `!has_comment && has_gpr_max` 识别 OpenRR ACO 核在 DX12 下精准，在原生 Vulkan 游戏下会把游戏本体 Shader 也记入 `openrr_ev`。已确认 Vulkan 样本须以 OpenRR 日志 + ELF `wmma_fp8`/`wmma_f16` 精确筛选为准。

---

## 四、对 `RedRT` 整体战略定位的最终校正

经过本轮横跨 **9 款现代 2024–2026 DX12 / Vulkan 光追大作（RE Engine / Glacier / Snowdrop / REDengine 4 / UE5.7 / Northlight / idTech 7 / idTech 8）** 的实机摸底，得出行业级硬结论：

1. **现代原生 3A + Adrenalin 26.x 上，`Wave64` 退化已经基本绝迹**：所有 9 款现代大作的主力光追与 Compute RayQuery 核均已原生运行在 **Wave32 + Dynamic VGPR + `scratch = 0`**，证明驱动编译器本身已相当成熟。
2. **`RedRT` 真正不可替代的高价值战场已经非常明确**：
   - **第一主战场：RTX Remix 全系及社区老游戏 Mod**（如 *Portal with RTX*、*Minecraft RTX*、*Half-Life 2 RTX* 等）——`subgroupSize=64` 硬锁稀疏光追 + `vkCreateImage` 遗漏 `COLOR_ATTACHMENT_BIT` 均已被 `RedRT` 通用零 SHA-256 方案实机根治（实测 **`2.54×`** 提帧与远景画质修复）。
   - **第二战场：Linux / SteamOS / Proton 全生态推广 + 老一代 SPIR-V 锁 64 的 Vulkan 光追游戏**（Mesa RADV 实测同样 `RADV_SUBGROUP_SIZE=64`，可无损移植）。
   - **第三战场（中长期）：Windows 驱动放开硬件 SER/OMM 后的标准协议桥接 + Mesa RADV/ACO 上游 BVH8/OBB/软件 SER 开源加速**。

对应结构化汇总数据见：[extended_6games_audit_20261204.csv](./extended_6games_audit_20261204.csv)。
