# RX 9070 XT（Adrenalin `26.11.2` / `32.0.32029.2010`）实机 Vulkan + D3D12 光追能力与 OpenRR 采样器探针报告

- **实测时间**：2026-11-29 20:36
- **实测硬件与驱动**：`AMD Radeon RX 9070 XT`（`VID=0x1002, DID=0x7550, 15.8 GB`），AMD Adrenalin **`26.11.2`**（`32.0.32029.2010`，`amdxc64.dll 8.18.10.0514`，Vulkan `1.4.359` / `2.0.416 LLPC`），Windows 11 `26300`（系统自带 `d3d12.dll` / `D3D12Core.dll 10.0.26100.10068`）。

---

## 一、Vulkan 实机光追能力底牌（共 224 项设备扩展）

| 能力 / 扩展 | `26.11.2` 实测状态 | 工程含义 |
|---|---|---|
| **`subgroupSize` 默认值** | **`64`**（`min=32, max=64`, `VK_EXT_subgroup_size_control rev 2`, `computeFullSubgroups=true`） | **AMD Vulkan 驱动仍默认报 Wave64！** `RedRT` 的 Vulkan Wave32 解锁依然是刚需 |
| **`VK_EXT_ray_tracing_invocation_reorder`（标准 SER）** | 扩展已暴露（`rev 2`），`rayTracingInvocationReorder = true`，但 **`reorderingHint = RAY_TRACING_INVOCATION_REORDER_MODE_NONE_EXT`（0）** | **当前是空实现 / 纯 API 兼容占位，无真实硬件重排加速！** 此时桥接 `VK_NV_SER → VK_EXT_SER` 只能防报错、**0 性能收益** |
| **`VK_KHR_opacity_micromap` / `VK_EXT_opacity_micromap`（OMM）** | **完全未暴露（0 / 224）** | **当前无法在 Vulkan 做 OMM 桥接**，驱动底座尚未开放 |
| **`VK_AMDX_dense_geometry_format`（DGF）** | **已暴露（`rev 1`）** | AMD 私有几何压缩扩展（需专用资产格式，主流游戏尚未采用） |
| **`VK_AMDX_shader_enqueue`（Vulkan Work Graphs）** | **未暴露** | — |
| **其他已暴露 RT / 矩阵 / 描述符扩展** | `VK_KHR_ray_tracing_pipeline`、`VK_KHR_ray_query`、`VK_KHR_acceleration_structure (rev 13)`、`VK_KHR_ray_tracing_maintenance1`、`VK_KHR_ray_tracing_position_fetch`、`VK_EXT_mesh_shader`、`VK_KHR_cooperative_matrix (rev 2)`、`VK_EXT_descriptor_buffer (rev 1)`、`VK_EXT_descriptor_heap (rev 1)` | 基础 RT 1.1 + 协同矩阵 + 描述符缓冲完备 |

---

## 二、D3D12 实机光追能力底牌（系统 `D3D12Core.dll 10.0.26100.10068`）

| D3D12 特性 | `26.11.2` 实测值 | 工程含义 |
|---|---|---|
| **`RaytracingTier`** | **`11`（`D3D12_RAYTRACING_TIER_1_1`）** | **尚未暴露 `TIER_1_2`（DXR 1.2 的 OMM + SER）**（注：即便游戏带新版 Agility SDK `1.716+` 仍需驱动同步支持 `TIER_1_2`） |
| **`HighestShaderModel`** | **`0x68`（SM 6.8）** | 未暴露 DXR 1.2 所需的 `SM 6.9` |
| **`WaveOps`** | `1`（`Min=32, Max=64, TotalLanes=4096, Int64=1`） | 正常支持 Wave32/64 |
| **`MeshShaderTier` / `SamplerFeedbackTier`** | `10`（Tier 1.0） / `100`（Tier 1.0） | 完备 |
| **`EnhancedBarriers`** | `1`（支持） | 完备 |
| **`WorkGraphsTier`** | `0`（系统 `D3D12Core.dll` 返回 `E_INVALIDARG`） | 需 Agility SDK 1.613+ |

---

## 三、意外附赠：`OpenRR` `init_sampler()` 在 `26.11.2` 的实机复现结果

在**干净进程（无游戏、无 RGP、无虚拟显示器切换）**下直接复跑 `OpenRR/gpu/src/d3d12.cpp:1168-1204` 的全部两步校验：
1. **D3D12 `VirtualQuery(heap_cpu_)`**：**`PASS`**（`DescriptorInc=32, State=0x1000, Protect=0x404 [PAGE_READWRITE | PAGE_WRITECOMBINE]`）。
2. **Vulkan `VK_EXT_descriptor_buffer` 48 字节线性 Image SRD `put_address()` 校验**：**`PASS 100%`**（`BDA=0x200bc0000 → SRD[0..4]=00bc000200`，`BDA=0x200c00000 → SRD[0..4]=00c0000200`，其余 43 字节逐位一致）。
3. **关键异常线索——DXGI 出现了两个不同 LUID 的 RX 9070 XT，而 Vulkan 只认第一个！**
   - DXGI `Adapter[0]`：`AMD Radeon RX 9070 XT`（`LUID = 00000000:000137fe`）↔ **Vulkan `VkPD[0]` 匹配此 LUID**；
   - DXGI `Adapter[2]`：**第二个 `AMD Radeon RX 9070 XT`（`LUID = 00000000:000215bc`）**（本机存在 `GameViewer Virtual Display Adapter` 远程串流虚拟显卡）↔ **Vulkan 中不存在此 LUID！**
   - **高度嫌疑**：`26.11.2` 驱动本身的 SRD 布局**并未破坏 OpenRR**！CP2077 采集时 `init_sampler()` 失败的两个头号嫌疑变成：① **DXGI 重复 LUID 失配**（若 2077 / 虚拟显示器选中了 `Adapter[2]`，则 `d3d12.cpp:1179` 按 `o.luid` 找 Vulkan 设备必败）；② **OptiScaler Vulkan `0x10DE` 伪装或 RGP 抓帧挂钩干扰了 `init_sampler()`**。仍需瞄一眼 2077 目录下的 `openrr-amd.log` 一锤定音。
