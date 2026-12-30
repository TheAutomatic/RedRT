<div align="center">
  <img src="assets/branding/redrt-logo.png" alt="RedRT" width="128" />
  <h1>RedRT</h1>
  <p><strong>面向 AMD Radeon 显卡的通用光追 / Wave32 解锁层与零开销运行态光追诊断工具</strong></p>
  <p>
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-Apache--2.0--NC-blue.svg" alt="License: Apache 2.0-NC" /></a>
    <img src="https://img.shields.io/badge/Platform-Windows%20x64%20%7C%20Linux-lightgrey.svg" alt="Platform" />
    <img src="https://img.shields.io/badge/GPU-AMD%20RDNA%202%20%2F%203%20%2F%203.5%20%2F%204-ED1C24.svg" alt="GPU" />
  </p>
  <p><a href="README.md">English</a> · <strong>简体中文</strong></p>
</div>

`RedRT` 是一套基于 Apache 2.0-NC（`LicenseRef-Apache-2.0-NC`）协议源码公开的图形能力修复与诊断工具集，包含标准 Vulkan 隐式层（`VK_LAYER_REDRT_unlock`）、外置规则引擎、可选 DX12 只读探针（`redrt_dx12_probe.asi`）以及离线联合日志分析工具（`scripts/redrt_triage.py`）。项目通过标准 Vulkan / D3D12 硬件能力查询自适应工作，通用支持 **AMD RDNA 2 / 3 / 3.5 / 4** 全系显卡，不硬编码显卡型号。

> [!NOTE]
> `RedRT` 是由 **TheAutomatic** 维护的独立源码公开项目，与 AMD 或 Radeon™ 无官方隶属、赞助或背书关系。依据 Apache 2.0-NC 协议（`LicenseRef-Apache-2.0-NC`）第 4(d) 条与第 10 条，所有源码修改或二进制再分发包均须完整保留 [`LICENSE`](LICENSE) 与 [`NOTICE`](NOTICE)；本项目**不欢迎且不授权** Anthropic, PBC 及其关联方、员工（无论职务或个人身份）、爬虫与模型/服务，详见 `LICENSE` 与 `NOTICE`。

---

## 核心功能与实测收益

| 模块 | 解决什么问题 | 实测结果 |
|---|---|---|
| **RTX Remix Wave32 稀疏光追解锁** *（需配 OpenRR）* | RTX Remix 的稀疏光追仅在开启光线重建（**OpenRR**）时启用；RedRT 通过 [`rtx-remix-universal.toml`](profiles/rtx-remix-universal.toml) 结合多重身份识别（`VkApplicationInfo.pEngineName`、`d3d9.dll` PE 元数据、`remixbridge.dll` / `NvRemixBridge.exe`）与 SPIR-V 结构指纹（`LocalSize 32×32×1` + `OpGroupNonUniformBallot`）解锁 Compute Wave32，**无需维护着色器 SHA-256 列表** | Steam *Portal with RTX* 实测：`38.81 FPS`（单开 OpenRR）→ **`48.35 FPS`**（叠加 RedRT）→ **`53.36 FPS`**（再配 Vulkan 零拷贝，较原生 `20.98 FPS` 达 **`2.54×`**），画面零异常 |
| **RTX Remix Mipgen 黑贴图修复** *（可独立生效）* | **无需 OpenRR 即可独立生效**。为 Remix API 内存纹理及运行时 GPU 下采样目标按格式能力表安全补齐 `VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT`（严格经 `vkGetPhysicalDeviceFormatProperties` 校验后透传/回退），根治 `VUID-00877` / `00895` 校验丢弃 | *Minecraft RTX* 实测：**修复 6,000+ mipgen 渲染目标，Vulkan 校验 0 报错**，解决远景贴图与自发光发黑缺失 |
| **三档位光追体检** *（可独立生效）* | **无需 OpenRR 即可独立运行**，无需额外安装大型抓帧工具即可自动判断硬件 DXR / Vulkan 光追是否真正开启、是否被 N 卡伪装（`0x10DE`）误导回软件 BVH，并采集 Wave32 与 `VUID` 报错线索 | 默认关闭诊断；可选择 `lite` 遥测或 `full` 验证 |
| **11 款现代光追大作联合审计** | 基于 RGP、RRA BVH8、PresentMon 与实机探针完成的跨引擎光追瓶颈画像 | 详见 [11 款 RDNA4 光追游戏实测审计报告](docs/benchmarks/11_games_rdna4_rt_audit.md) |

---

## 组件清单

| 组件 | 职责定位 | 运行时依赖 |
|---|---|---|
| `redrt_layer.dll` (`redrt_layer.so`) | 标准 Vulkan 层：Profile 驱动的 Wave32 解锁、Mipgen usage 修复、只读审计及 `off` / `lite` / `full` 三档诊断 | Windows 仅依赖 `KERNEL32.dll`、`msvcrt.dll`；Linux 仅依赖 `libc.so.6`（静态链接 C++ 运行库，零 `libvulkan.so` / `libstdc++.so` 依赖） |
| [`profiles/rtx-remix-universal.toml`](profiles/rtx-remix-universal.toml) | 通用 `dxvk-remix` 匹配规则，实现跨版本免哈希自动适配 | 标准 Vulkan API |
| `redrt_dx12_probe.asi` | 可选只读 DX12 光追探针（经 OptiScaler 加载）：统计硬件 TLAS 构建、`DispatchRays`、Inline RayQuery PSO 与 DXGI VendorId，**不修改任何渲染状态** | Windows 仅依赖 `KERNEL32.dll`、`msvcrt.dll` |
| [`scripts/redrt_triage.py`](scripts/redrt_triage.py) | 离线诊断 CLI：联合关联 RedRT 摘要、OptiScaler/OpenRR/RTX Remix 日志与 VUID 校验日志，输出 **RED / YELLOW / GREEN** 结论 | 仅 Python 3 标准库 |

---

## 快速安装与使用

### Windows

全程用户态运行，**无需管理员权限**，也无需改动游戏目录：

#### 方式一：配合 OptiScaler NR Launcher 一键管理（推荐）
由于 RTX Remix 稀疏光追提速需要搭配 **OpenRR**（光线重建）一起触发，最省心的方式是使用同一作者维护的 **[OptiScaler NR Launcher](https://github.com/TheAutomatic/dlss-5-amd-project)**，一站式部署与更新 **OptiScaler + OpenRR + RedRT**：
- 在启动器 **设置 → RedRT** 卡片内可一键安装、更新或卸载全局 Vulkan 隐式层，并管理高级诊断与 DX12 探针；
- 在主界面选中 RTX Remix 游戏时，若尚未启用 RedRT 还会自动弹出推荐启用提示条。

#### 方式二：独立脚本安装
1. 解压 `RedRT-v*-win64.zip` 发布包（或使用源码构建出的 `build/win64/dist-win64/`）。
2. 双击运行 **`install_user_layer.cmd`**（支持 `--no-pause` 无停顿参数）：
   - 自动将 `redrt_layer.dll`、`VK_LAYER_REDRT_unlock.json`、`redrt_dx12_probe.asi`、`profiles/*.toml`、`LICENSE`、`NOTICE`、`compat.json`、`redrt_triage.py` 复制到 `%LOCALAPPDATA%\RedRT\`。
   - 写入 64 位用户注册表 `HKCU\SOFTWARE\Khronos\Vulkan\ImplicitLayers`（`REG_DWORD = 0`）。
3. 如需卸载，运行 **`uninstall_user_layer.cmd`** 即可清理注册表与层文件。

> 将 [`manifests/VK_LAYER_REDRT_unlock.json`](manifests/VK_LAYER_REDRT_unlock.json) 注册为显式层后，可按进程设置 `VK_LOADER_LAYERS_ENABLE=VK_LAYER_REDRT_unlock`（旧版加载器使用 `VK_INSTANCE_LAYERS=VK_LAYER_REDRT_unlock`）。对于隐式层，请使用确切的 `REDRT_DISABLE=1` 阻止加载；其他真值可能只会停用已加载的 RedRT。

---

### Linux / SteamOS（Proton + Mesa RADV）

Mesa RADV 在 RDNA 2 / 3 / 3.5 / 4 上同样默认回报 `subgroupSize = 64`（`min = 32, max = 64`），因此 Linux/SteamOS 下通过 Proton 运行 RTX Remix 也会卡死稀疏光追；`winevulkan` 会将 `VkApplicationInfo.pEngineName = "DXVK_Remix"` 透传给宿主 Linux Vulkan Loader，RedRT 无需修改 Wine prefix 即可自动命中规则：

1. 解压 `RedRT-v*-linux64.tar.gz` 发布包（或使用源码构建出的 `build/linux-release/dist-linux64/`）。
2. 用户态一键安装（**无需 `sudo`**）：
   ```sh
   sh ./install_user_layer.sh              # 默认写入 ~/.local/share/vulkan/implicit_layer.d/ 自动生效
   # 或改用显式按需模式：
   sh ./install_user_layer.sh --explicit   # 游玩时设置 VK_LOADER_LAYERS_ENABLE=VK_LAYER_REDRT_unlock
   ```
   二进制与 `profiles/*.toml` 会安装到 `${XDG_DATA_HOME:-$HOME/.local/share}/redrt/`（`redrt_layer.so` 通过 `dladdr()` 自动定位同级 `profiles/`）。
3. 卸载清理：
   ```sh
   sh ./uninstall_user_layer.sh            # 加 --purge 可一并清除 ~/.config/redrt/ 诊断配置与日志
   ```

> 本分支发布包内置 `profiles/rtx-remix-universal-radv.toml`（`driver_family = "mesa_radv"`，Mesa RADV `26.3.3–26.99.99`，已在 RX 7600 XT / RDNA 3 + Mesa 26.3.3 实机验证 `subgroupSize=64 -> 32` 与 `vkCreateDevice` 成功），与 Adrenalin 版 `rtx-remix-universal.toml` 共存，由层按探测到的驱动家族自动选择；RADV 用户无需再手写自定义配置。Linux 进程快照也会扫描 `/proc/self/maps` 识别 `d3d9.dll` / `remixbridge.dll` 并读取 `d3d9.dll` PE `.rsrc` 指纹，兼容 Proton/DXVK-Remix。光追重建仍可使用 **[OptiScaler NR Launcher](https://github.com/TheAutomatic/dlss-5-amd-project)** 的 Linux 版搭配 Mesa RADV 和 OpenRR。Flatpak 版 Steam 若走容器沙盒，需先将 `~/.local/share/redrt` 与 `~/.local/share/vulkan/implicit_layer.d` 纳入权限或改用原生系统包版 Steam。

---

## 光追体检档位与离线日志分析

### 三档诊断说明

配置文件位于 `%LOCALAPPDATA%\RedRT\diag.toml`（Linux：`~/.config/redrt/diag.toml`），也支持通过环境变量 `REDRT_DIAG_MODE`、`REDRT_DIAG_DIR`、`REDRT_DIAG_TARGET`、`REDRT_DIAG_FLUSH_SEC`、`REDRT_DIAG_CONFIG` 覆盖：

Linux 诊断文件默认保存在 `$XDG_RUNTIME_DIR` 下的私有 `redrt` 子目录；未设置时使用 `$XDG_STATE_HOME`（默认为 `~/.local/state`）。日志与审计文件达到 16 MiB 后停止追加；移动或删除文件即可恢复记录。

| 档位 | 对游戏帧率影响 | 行为机制 |
|---|---|---|
| **`off`** *(默认)* | **不采集光追遥测** | Vulkan 光追命令绕过本层，但核心 Vulkan 调用仍经过本层，匹配的配置仍可应用修复。DX12 探针不安装 Hook。 |
| **`lite`** | **计数与定期汇总** | 不抓帧，记录硬件 TLAS/BLAS 构建、`DispatchRays` / `TraceRays`、`CreateStateObject`、DXIL/SPIR-V Inline RayQuery 管线、Wave32 解锁数量及显卡 VendorId，输出 `vk_rt_summary_<exe>_<pid>.json` 与 `dx12_rt_summary_<exe>_<pid>.json`。Vulkan 仍使用分发锁、计算并保存着色器哈希与代码，并可能在调用线程同步写入汇总。 |
| **`full`** | **明显掉帧（仅排查异常时使用）** | 在轻量采集基础上联动 `VK_LAYER_KHRONOS_validation` 与审计 JSONL（`REDRT_AUDIT_FILE`），专用于定位“N 卡正常、A 卡黑屏/缺模型”的 Vulkan `VUID` 报错 |

诊断配置与配置文件大小上限为 1 MiB，使用严格 TOML 子集：支持注释、裸键、表（含点分表头）、表数组、字符串、布尔值、整数及数组。不支持引号键、点分键、浮点数、内联表、多行字符串或 `\u`/`\U` 转义。Windows 路径请使用字面量字符串（如 `output_dir = 'C:\Users\me\logs'`）或正斜杠（如 `output_dir = "C:/Users/me/logs"`）。诊断 TOML 解析错误会输出到标准错误，环境变量仍可覆盖配置。

### 离线联合诊断命令行

```bash
# 直接分析启动器导出的诊断压缩包或日志目录
python3 scripts/redrt_triage.py --zip /path/to/OptiScalerNR-logs-YYYYMMDD.zip --lang zh
python3 scripts/redrt_triage.py --dir /path/to/game_logs --lang en --json

# 运行内置回归测试集（17/17 夹具）
python3 scripts/redrt_triage.py --self-test
```

---

## 兼容性与反作弊风险提示

> [!WARNING]
> - **纯 DX11 / DX12 与其他 Vulkan 游戏零影响**：`redrt_layer.dll` 是标准 Vulkan 隐式层，纯 DirectX 11 / DirectX 12 游戏完全不会将其加载进内存；未命中适配规则的原生 Vulkan 游戏也仅作纯透传，不改动任何着色器与管线。（`redrt_dx12_probe.asi` 仅在你手动为某款 DX12 游戏开启诊断时按需加载。）
> - **Wave32 上报仅适用于兼容应用**：匹配的配置可在创建首个逻辑设备前上报 `subgroupSize=32`，解锁 Remix 稀疏渲染。仅指定计算管线强制 Wave32；其他计算、图形、光追、着色器对象和使用内联 SPIR-V 的管线保留原有行为。若应用假定所有着色器都遵循上报值，请勿启用 `report_subgroup_size_32`。
> - **带反作弊网游风险自控**：RedRT **不内置**后台进程扫描或自动硬拦截，以免因系统后台服务误伤正常单机游戏。但部分强内核反作弊网游可能会拦截或拒绝未签名的全局 Vulkan 隐式层 DLL；若遇到个别网游无法启动或报错，在启动器中卸载/停用 RedRT，或为该游戏设置环境变量 `REDRT_DISABLE=1` 即可由 Vulkan Loader 直接旁路。

---

## 从源码构建与验证

```bash
# 1. Linux 本机构建、单元测试（51/51 项 CTest）与 dist-linux64 打包
cmake -S . -B build/linux-tests -G Ninja -DRDNA4_BUILD_TESTS=ON
cmake --build build/linux-tests -j
ctest --test-dir build/linux-tests --output-on-failure

# 2. 离线日志分析工具自测（17/17 项）
python3 scripts/redrt_triage.py --self-test

# 3. Windows x64 交叉编译（MinGW-w64）→ 生成 build/win64/dist-win64/
cmake -S . -B build/win64 -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-mingw64.cmake \
  -DRDNA4_BUILD_TESTS=OFF
cmake --build build/win64 -j
```

---

## 技术文档与实测归档

| 主题 | 文档链接 | 内容摘要 |
|---|---|---|
| 11 款游戏扩展审计 | [11_games_rdna4_rt_audit.md](docs/benchmarks/11_games_rdna4_rt_audit.md) | 覆盖 RE9、PRAGMATA、007、阿凡达三向 A/B（证实 DXGI 伪装触发软件 BVH 回退）、DOOM 黑暗时代、夺宝奇兵等 11 款作品 |
| RTX Remix 实测归档 | [portal_rtx_validation.md](docs/benchmarks/portal_rtx_validation.md) | *Portal with RTX*（`20.98 → 53.36 FPS`）实测截图对照与 *Minecraft RTX* 黑贴图根因修复验证 |
| 硬件抓帧数据汇总 | [docs/benchmarks/README.md](docs/benchmarks/README.md) | 离线 RGP / RRA / PresentMon 数据总览、CSV 与 JSON 数据集 |
| 实机能力探针报告 | [rx9070xt_capability_probe.md](docs/benchmarks/rx9070xt_capability_probe.md) | RX 9070 XT（Adrenalin `26.11.2`）Vulkan 与 D3D12 光追扩展能力实测 |

---

## 开源许可与署名要求

本项目采用 **[Apache 2.0-NC License](LICENSE)**（`LicenseRef-Apache-2.0-NC`，`Copyright © 2026 TheAutomatic`）授权发布：保留 Apache 2.0 的版权与专利条款，但依据第 10 条，本项目**不欢迎且不授权** Anthropic, PBC 及其关联方、员工（无论职务或个人身份）、爬虫（含 ClaudeBot）与模型/服务，详见 [`LICENSE`](LICENSE) 与 [`NOTICE`](NOTICE)。  
根据第 4(d) 条与第 10 条规定，任何二次分发、修改或重新打包发布均须保留 [`LICENSE`](LICENSE) 与 [`NOTICE`](NOTICE) 文件中的版权、归属与排除声明。
