# `RedRT` 实机闭环验证（*Portal with RTX*）、跨 4 游戏技术总账与后续扩展空间评估

> **文档定位**：面向协作者与架构评审者的**阶段全景报告**（截至 `2026-11-30`）。  
> **扩展归档**：**RE9 / PRAGMATA / 007 初光 / 阿凡达（A/B/C 三向对比）/ DOOM 黑暗时代 / 夺宝奇兵** 扩展摸底（合计 **11 款游戏**）见 **[`11_games_rdna4_rt_audit.md`](./11_games_rdna4_rt_audit.md)** 与 **[`extended_6games_audit_20261204.csv`](./extended_6games_audit_20261204.csv)**。
> **涵盖范围**：补齐 `2026-11-29` 报告之后新增的 **Steam 官方闭源 *Portal with RTX* 5 档真机实测与 RGP 解剖**、项目正式定名 **`RedRT`** 与 Windows 免环境变量一键安装闭环、对 **`AmdExtD3DCreateInterface`（DX12）** 与 **Linux 开源驱动（Mesa RADV）** 的最新定论，以及**未来 5 大可扩展方向与明确反面清单**。

---

## 一、实机硬证：Steam 闭源 *Portal with RTX* 5 档 A/B 实测（RX 9070 XT）

- **测试平台**：AMD Radeon RX 9070 XT（`gfx1201` / RDNA4），Adrenalin `26.11.2`（`32.0.32029.2010`），Windows 11 `26300`。
- **测试对象**：Steam 官方闭源 *Portal with RTX*（`dxvk-remix` `remix-main+5a7eec84`），固定出生点 `+map testchmb_a_02`，4K 无边框（`3840×2160`），Ultra 预设（`rtx.graphicsPreset = 0`，`rtx.sparseRendering.quality = 0.45`），`PresentMon` 锁定 `NvRemixBridge.exe` 连续采集 20 秒。
- **结构化数据**：[portal_rtx_presentmon_summary.json](portal_rtx_presentmon_summary.json)。

### 1.1 五档 PresentMon + OpenRR 性能对照表

| 档位 | 配置说明 | 渲染分辨率 → 输出 | 均帧（FPS） | 均帧时 | `1% Low`（FPS） | `stdev` | `GPUBusy` | OpenRR 耗时 / 显存 | 稀疏光追状态 |
|---|---|---|---:|---:|---:|---:|---:|---|---|
| **Test A** | 原生纯默认 Ultra（TAA-U 75%，原生 NRD） | `2880×1620 → 4K` | **20.98** | `47.66 ms` | `20.13` | `0.43 ms` | `46.42 ms` | `—` | 关闭（无 RR） |
| **Test B** | 仅挂 `OpenRR v0.1.7.1plus3`（无 `RedRT`） | `1920×1080 → 4K` | **38.81** | `25.77 ms` | `36.10` | `0.48 ms` | `24.96 ms` | `7.17 ms / 647 MB` | **被 `subgroupSize=64` 强制禁用** |
| **Test C** | `OpenRR` + **`RedRT` Wave32 稀疏解锁** | `1920×1080 → 4K` | **48.35** | `20.68 ms` | `39.87` | `1.86 ms` | `19.06 ms` | `7.22 ms / 647 MB` | **已激活**（上游纯光追 **`-33.7%`**） |
| **Test D1（冠军）** | **Test C + `ONR_RR_DIRECT=1`（Vulkan 零拷贝）** | `1920×1080 → 4K` | **53.36** | **`18.74 ms`** | **`49.96`** | **`0.41 ms`** | **`18.09 ms`** | **`6.32 ms / 600 MB`** | **已激活（较原生 `2.54×`，较 Test B `+37.5%`）** |
| **Test D2（反向对照）** | D1 + 强设 MC RTX 同款 `raytraceMode (2,1,2)` | `1920×1080 → 4K` | 50.00 | `20.00 ms` | `47.13` | `0.43 ms` | `19.35 ms` | `6.32 ms / 600 MB` | 已激活（反慢 `+1.26 ms`，证伪盲套单游戏参数） |

> **关键日志铁证**：
> - **Test B `remix-dxvk.log`**：`warn: [RTX Sparse Rendering] Device subgroup size is 64, but compact_active_pixels.comp.slang requires 32. Sparse rendering will be disabled.`
> - **Test C / D1 & 通用零 SHA-256 验证**：该告警彻底消失；119 条 compute pipeline 中**精确且仅重写 1 条**（`entry=main`, `sha256=e69dc76779c02a...`, `local=32x32x1`, `req_sg=32`, `vk_result=0`）。

### 1.2 RGP 硬件计数器对照（Test A 原生 vs Test C OpenRR + RedRT）

| RGP 硬件指标 | Test A 原生 Ultra (`46.32 ms`) | Test C OpenRR + RedRT (`21.86 ms`) | 变化幅度 |
|---|---:|---:|---:|
| **总发射 Wave 数** | `6.45 M` | `4.14 M` | **`-35.8%`** |
| **头号 TraceRay RGS 耗时** | `9.42 ms` | `2.79 ms` | **`-70.4%`** |
| **L0 指令缓存命中率 (`I$`)** | `79.89%` | `87.10%` | **`+7.21 pp`** |
| **L0 数据缓存命中率 (`L0`)** | `75.77%` | `81.54%` | **`+5.77 pp`** |
| **L2 缺失总流量 (`L2Miss`)** | `9.28 GB/帧` | `4.07 GB/帧` | **`-56.1%`** |

### 1.3 零 SHA-256 通用化与免环境变量一键安装闭环
在 *Portal with RTX* 实机验证中，同步落地并修复了 3 项关键工程细节：
1. **零 SHA-256 结构指纹通吃 RTX Remix 全家桶**：[rtx-remix-universal.toml](../../profiles/rtx-remix-universal.toml) 使用 `match_process = ["*"]` 严格绑定 `d3d9.dll` 的 PE 版本指纹（`dxvk-remix` / `DXVK_Remix`）+ 静态 SPIR-V 规则 `rtx_remix_sparse_32x32_ballot`（`LocalSize == 32×32×1` + `OpGroupNonUniformBallot` + 全套 VUID 门禁），彻底摆脱“每个游戏版本手抄 SHA-256”。
2. **实机抓出的两个隐蔽根因已修复**：① 上游官方 `d3d9.dll` 的 PE `ProductName` 实际是连字符 `dxvk-remix (remix-main+5a7eec84)` 而非下划线 `DXVK_Remix`；② `process_guard.cpp` 改为显式加载 `%SystemRoot%\System32\version.dll`，防止游戏目录内的 `OptiScaler` 代理 `version.dll` 劫持 PE 版本查询。
3. **免管理员一键隐式安装实测通过**：执行 `install_user_layer.cmd` 写入 64 位 `HKCU\SOFTWARE\Khronos\Vulkan\ImplicitLayers` 后，清空全部层启用/配置环境变量直接拉起 Steam *Portal with RTX*，日志证实 `[RedRT]` 自动加载并命中通用规则；画质对照图已归档于 [screenshots/baseline_testchmb_a_02_ultra.jpg](screenshots/baseline_testchmb_a_02_ultra.jpg)、[screenshots/testB_openrr_only.jpg](screenshots/testB_openrr_only.jpg)、[screenshots/step24_redrt.jpg](screenshots/step24_redrt.jpg)（零 32×32 条纹/网格花屏）。

### 1.4 延伸实机突破：Minecraft RTX 远景发黑 / 远景自发光失效根因定位与修复
- **现象与排雷**：AMD Radeon 运行 Minecraft RTX 时，玩家近景光追正常，但中远景地形发黑/镜面化且远景岩浆/荧光石等自发光方块停止发光；A/B 实测确认与 Wave32 稀疏光追开关无关。
- **Khronos Vulkan Validation 铁证**：挂接 `VK_LAYER_KHRONOS_validation` 实机抓取日志直接捕获两条核心违规：
  - `VUID-VkFramebufferCreateInfo-pAttachments-00877` & `VUID-vkCmdBeginRenderPass-initialLayout-00895`：NVIDIA 私有 Remix API `d3d9.dll`（`remix-main+a00da12a`）创建 `[Remix API memory texture]` 时仅传 `TRANSFER_SRC | TRANSFER_DST | SAMPLED`，遗漏 **`VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT`**，随后立即用 `DxvkContext::generateMipmaps` 将 Mip 1+ 作为 `COLOR_ATTACHMENT_OPTIMAL` 绑定至 `VkFramebuffer` 绘制下采样。NVIDIA 驱动宽容放行，AMD RDNA 驱动按规范丢弃未声明 CB 附件权限的写入，导致 Mip 1+ 全 0（远景 Albedo=0 发黑、Roughness=0 镜面、Emissive=0 不发光）。
- **`RedRT` 通用根因修复与双验证（RX 9070 XT / Adrenalin `26.11.2`）**：
  - 在 `LayerCreateImage` 中新增受 Profile 与 `vkGetPhysicalDeviceFormatProperties` 严格门控的规则 `rtx_remix_mipgen_color_attachment`（含 `VkImageFormatListCreateInfo` 校验、压缩/深度/外部内存排除及驱动失败透明回退），无需 CPU DDS 离线缓存，同时修复动态自发光纹理 GPU mipgen；
  - **视觉与性能验证**：Minecraft RTX（`"NVIDIA RTX Demo"` 4K）远景冰山、树木与船体纹理完全恢复正常光追照明，同时激活 `OpenRR` + Wave32 稀疏解锁达到 **~51.8 FPS**，日志命中 **6,000+ 张**纹理（`4096×4096` / `128×64` / `64×64` / `16×16`，`RGBA8`/`RG8`/`R8`）`usage=0x7→0x17`、**0 次回退**；
  - **Vulkan 规范校验**：串联 `VK_LAYER_REDRT_unlock;VK_LAYER_KHRONOS_validation` 实测确认 `VUID-00877` 与 `VUID-00895` **双双清零（5+ → 0）**，且 0 条新增 `vkCreateImage` 校验报错。

---

## 二、5 款光追游戏跨引擎实测总账（RX 9070 XT）

| 游戏 | 引擎 / API | 光追实际波前 | SER / OMM 实测 | 主瓶颈（硬件证据） | `RedRT` 实测/定位 |
|---|---|---|---|---|---|
| ***Portal with RTX*** | DXVK-Remix / **Vulkan PT** | RT 100% W32；压缩核需 W32 | 无 OMM / 无真 SER | 驱动报 `subgroupSize=64` 锁死稀疏光追 | **已实机落地**：`38.81 → 48.35 → 53.36 FPS`（较原生 **`2.54×`**），通用规则通吃全部 Remix 游戏 |
| ***Minecraft RTX*** | DXVK-Remix / **Vulkan PT** | RT 100% W32；压缩核需 W32 | 无 OMM / 无真 SER | ① `subgroupSize=64` 锁死稀疏光追；② `d3d9.dll` 遗漏 `COLOR_ATTACHMENT_BIT` 致 AMD 丢弃 Mip 1+ | **已实机双修**：Wave32 稀疏解锁 + `vkCreateImage` 根因修复（`VUID-00877`/`00895` 清零，远景恢复正常，4K ~51.8 FPS） |
| ***Cyberpunk 2077*** | REDengine 4 / **DX12 PT** | **100% Wave32** + DynVGPR | `omm=0`；驱动无 DXR 1.2 SER | L0 `61.7%` 塌陷、MemStall `40.5%`、BVH8 填充 `55.4%`、45.7% AnyHit `IgnoreHit` | Windows DX12 侧无需强改 Wave32；等待驱动放开 DXR 1.2 OMM/SER 或转向 Linux RADV 优化 BVH8/SER |
| ***影之刃零（PBZ）*** | UE5.7 / **DX12 RT3** | **100% Wave32** + DynVGPR | `omm=0`；无 SER | 多材质 Mega-PSO（`363 CHS / 238 AHS / 1 KB 栈`）导致光追窗 `I$` 跌至 **`85.4%`**（单帧缺失 `1.80 GB`） | 属引擎级多材质架构问题；外部只适合轻度 CVar 止损或等真 SER |
| ***CONTROL Resonant*** | Northlight / **DX12 混合 PT** | **RGS + 重度 Inline RayQuery 全部 100% Wave32** | `omm=0`；无 SER | 偶发单帧 `GPUBusy` 冲高 `40–50 ms`；输出 `R11G11B10F` 令 OpenRR 走 `d3d_pack`（可优化 OpenRR） | 证伪“DX12 Inline RayQuery CS 普遍退化 Wave64”假设 |

---

## 三、近期关键架构共识与边界定论（避坑必读）

### 3.1 更名 `RedRT` 且不限于 RDNA4（RDNA 2 / 3 / 3.5 / 4 通用）
- `IsPhysDevWave32Eligible`（[wave32_unlock.cpp](../../src/vk_layer/wave32_unlock.cpp)）**不硬编码任何 `vendorID` 或 RDNA4 `deviceID`**，只检查标准 Vulkan 能力（`subgroupSize == 64` 且 `minSubgroupSize <= 32 <= maxSubgroupSize` + `subgroupSizeControl` + `computeFullSubgroups`）。
- 因此已落地的 Wave32 解锁层**天然支持 RDNA 2（RX 6000）/ RDNA 3（RX 7000）/ RDNA 3.5（核显）/ RDNA 4（RX 9000）全系**；仅有后续规划中的硬件 OMM / SER 扩展才偏 RDNA4 专属。
- 为规避 `Radeon` 商标风险并提升辨识度，对外产品名定为 **`RedRT`**，Vulkan Layer 名 `VK_LAYER_REDRT_unlock`，二进制 `redrt_layer.dll`/`.so`（环境变量优先 `REDRT_*`，向后兼容 `RDNA4_RT_*`）。

### 3.2 与 MC RTX 专用桥接（`remixbridge.dll`）的零耦合共存
- 审查 `rtx-remix-minecraft-amd-patch/src/remixbridge.cpp` 确认其本身已具备 `if (subgroupProps->subgroupSize != 64u) return;` 自动退让逻辑。
- **未装 `RedRT` 时**：MC 独立运行内置 fallback，开箱即用；**同时装了 `RedRT` 时**：`RedRT` 底层先报 `subgroupSize=32`，MC 端自动走原生 Wave32 路径零重复介入；且 `RedRT` 自身也对 `vkCreateDevice` 与已传 `requiredSubgroupSize=32` 的管线做幂等放行，双保险零冲突。

### 3.3 对 `AmdExtD3DCreateInterface`（Windows + DX12 闭源游戏）的客观定论
很多熟悉 AMD 驱动的开发者会问：“能不能通过 `amdxc64.dll!AmdExtD3DCreateInterface` 给 Windows 闭源 DX12 游戏做光追加速？”基于源码与实测，结论非常明确：
1. **它最强的能力（`IAmdExtD3DDevice5::CreateComputePipelineFromElf`）已经被 `OpenRR` 吃满了**：非常适合**自控源码与 Root Signature 的独立计算核**（离线 ACO 编出 PAL ELF 直接注入游戏的 `ID3D12Device`）。
2. **但它破不了“Windows 闭源 DX12 游戏上游光追”的硬墙**：
   - `CreateComputePipelineFromElf` **无法接管 `DispatchRays`（`ID3D12StateObject`）**（多阶段拼接、SBT relocation、continuation stack 与 GPURT 私有调用约定）；
   - 公开的 `AmdExtD3DPipelineCreateInfo` 只有极老的标志（如 `depthBoundsTestEnable`），**不存在把驱动尚未实现的 DXR 1.2 SER / OMM 变出来的隐藏开关**（实测 `26.11.2` 底座仅暴露 `D3D12_RAYTRACING_TIER_1_1` / `SM 6.8`）；
   - 主流 DX12 三大引擎的光追与重度 Inline RayQuery 又**本来就 100% 跑在 Wave32**。
3. **唯一残存窄口**：仅当某热门 DX12 游戏实锤写死巨型 `Inline RayQuery CS` 且被 LLPC 编炸（严重寄存器溢出）时，理论上可用它做高成本“单游戏外科手术”（需手工对齐闭源 GPURT BVH Header + 游戏私有 Bindless 描述符堆，驱动小版本更新易碎，ROI 极低）。

### 3.4 对 Linux + 开源驱动（Mesa RADV / Proton）的双重定论
1. **`AmdExtD3DCreateInterface` 在 Linux 上无用也不需要**：Linux 开源栈没有 `amdxc64.dll`，且 `vkd3d-proton` / Mesa RADV / ACO 全部开源，不需要闭源后门。
2. **`RedRT` 对 Linux + Mesa RADV 同样有用（源码实锤）**：本地核查 `Mesa 26.3.0` 源码确认 `radv_constants.h:77` 定义 `#define RADV_SUBGROUP_SIZE 64`，`radv_physical_device.c:1939,2023` 在 RDNA 2/3/4（`GFX10+`）上同样默认汇报 `subgroupSize = 64`（`min=32, max=64, subgroupSizeControl=true`）！因此在 Linux/SteamOS 下用 Proton 跑 RTX Remix 游戏同样会被锁死稀疏光追，`RedRT` 的解锁机制在 Linux 侧一样成立。

---

## 四、给协作者的评估指南：项目还有哪些值得扩展的空间？

把所有潜在方向按 **ROI × 工程可行性** 排成 3 个梯队 + 1 份避坑清单，方便快速判断切入点：

### 第一梯队｜高 ROI、现在就能落地（最推荐扩展）

| 方向 | 具体做什么 | 预期价值与覆盖面 | 难度 |
|---|---|---|---|
| **1. 原生 Vulkan 3A 光追大作体检与适配（已实机摸底两款）** | 对 **idTech 7/8 原生 Vulkan 大作**（*Indiana Jones* 4 帧 & *DOOM: The Dark Ages*）已完成 RGP + 全 ELF 体检：主力 `TraceRays` 与 Inline CS **均已 100% Wave32（`scratch=0`）**，已作为“安全透传”结案（详见 [`11_games_rdna4_rt_audit.md`](./11_games_rdna4_rt_audit.md)）；后续应重点转向**老一代 SPIR-V 锁 64 的 Vulkan 光追游戏**（*Quake II RTX* / *DOOM Eternal* 等） | 明确区分现代满配大作与真存在 Wave64 痛点的老一代 Vulkan 光追，避免盲调无收益目标 | 低–中 |
| **2. Linux / SteamOS / Proton 完整支持** | ① 为 `src/common/process_guard.cpp` 补齐 Linux `/proc/self/maps` 模块扫描（目前仅实现了 Windows `CreateToolhelp32Snapshot`）；② 补全 Linux 隐式层安装脚本（`~/.local/share/vulkan/implicit_layer.d/`）与 Proton Prefix 辅助安装脚本 | 一举覆盖 SteamOS / Bazzite / Linux 桌面全部 RDNA 2/3/4 玩家跑 RTX Remix 与原生 Vulkan 光追 | 低 |
| **3. RTX Remix 生态扩张 + 开源软件 SER 实验** | ① 验证 *Half-Life 2 RTX* 及热门社区 Remix Mod（*GTA IV* / *NFSU2* / *Morrowind* 等），完善边界兼容与文档；② 利用 `dxvk-remix` 开源着色器，试验 **Workgroup LDS 软件 SER（按材质/光线方向分桶排序）**，验证是否能在 RDNA4 上补回部分硬件 SER 缺口 | 夯实整个 RTX Remix 社区口碑；软件 SER 若跑出正收益，可成为 RDNA4 光追突破性研究样本 | 中 |

### 第二梯队｜驱动门禁就绪即爆发（中长期架构预留）

| 方向 | 触发条件（门禁） | 为什么值得预留 |
|---|---|---|
| **4. Vulkan / DX12 SER & OMM 协议桥接（Phase 3/4）** | Adrenalin 新驱动把 `VK_EXT_ray_tracing_invocation_reorder` 从 `MODE_NONE_EXT` 升级为真 **`REORDER_EXT`**，或开放 **`VK_EXT_opacity_micromap`** / **`D3D12_RAYTRACING_TIER_1_2` + `SM 6.9`** | 大量老/现役游戏只写了 `VK_NV_ray_tracing_invocation_reorder`、`NVAPI OMM/SER` 或旧扩展名；只要驱动底座放开，`RedRT` 的标准拦截层就能把旧游戏无缝桥接到 AMD 硬件 SER/OMM（目前 `26.11.2` 尚未放开，切忌提前空写） |
| **5. Snowdrop / RE / Glacier 等 DX12 引擎体检（已实测结案）** | 已实测 *RE9 / PRAGMATA / 007 First Light / Avatar*：全员原生硬件光追已 100% Wave32；同时实锤 *Avatar* 初始 `Ray-box=0` 系全局 N 卡 DXGI 伪装诱发的 `7.6 ms` 软 BVH 回退，改用 `StreamlineSpoofing=true + Dxgi=false` 可避坑（见 [`11_games_rdna4_rt_audit.md`](./11_games_rdna4_rt_audit.md)） | 排雷启动器“全局 N 卡 DXGI 伪装”误伤；现代 DX12 侧确认无 Wave32 解锁空间 | 已结案 |

### 第三梯队｜高技术上限、面向开源驱动上游（脱离 Windows 闭源束缚）

| 方向 | 具体做什么 | 预期价值 |
|---|---|---|
| **6. Mesa RADV + ACO 上游光追加速** | ① 给 RADV 补齐 RDNA4 硬件 OBB（实锤 `mesa-26.3.0/src/amd/vulkan/bvh/encode_gfx12.comp:213` 目前硬编码 `0x7f` 全关）；② 升级 BVH8 8 路塌缩（当前 Windows/RADV 填充率偏低）与 TLAS Rebraid；③ 在开源 `radv_pipeline_rt.c` + `ACO` 中落地真正的软件 SER 与巨型 RT 调用栈减压 | 通过 Proton + `vkd3d-proton` **连 Windows DX12 大作（2077 / 影之刃零 / 心灵杀手 2）都能一起提速 `~10%–25%`**，合入 Mesa 主线后全球 SteamOS / Linux 玩家永久受益 |

### 明确不建议投入的反面清单（已用实测排雷）
- ❌ **通用 Windows DX12 Wave32 强改 Shim**：三大主流 DX12 引擎实测光追本就 100% Wave32，强改 DXIL 风险极高且收益为 0。
- ❌ **在 Windows 闭源驱动外部替换 GPURT BVH8 建树器 / 强拆闭源 `ID3D12StateObject`**：无稳定 ABI 契约，工作量等于重写半个 DXR 驱动编译器，驱动一更新即崩。
- ❌ **在 `26.11.2` 空壳阶段提前硬写 `NV_SER → EXT_SER` 桥接**：`MODE_NONE_EXT` 下 0 收益，须随驱动更新先跑 5 秒探针再动手。
