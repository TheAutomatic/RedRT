<div align="center">
  <img src="assets/branding/redrt-logo.png" alt="RedRT" width="128" />
  <h1>RedRT</h1>
  <p><strong>Ray Tracing &amp; Wave32 Unlocker + Zero-Overhead RT Diagnostics for AMD Radeon GPUs</strong></p>
  <p>
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-Apache--2.0--NC-blue.svg" alt="License: Apache 2.0-NC" /></a>
    <img src="https://img.shields.io/badge/Platform-Windows%20x64%20%7C%20Linux-lightgrey.svg" alt="Platform" />
    <img src="https://img.shields.io/badge/GPU-AMD%20RDNA%202%20%2F%203%20%2F%203.5%20%2F%204-ED1C24.svg" alt="GPU" />
  </p>
  <p><strong>English</strong> · <a href="README_CN.md">简体中文</a></p>
</div>

`RedRT` is an open-source Vulkan implicit layer (`VK_LAYER_REDRT_unlock`), external profile engine, optional DX12 read-only diagnostic probe (`redrt_dx12_probe.asi`), and cross-log triage toolkit designed to resolve ray-tracing and shader-execution bottlenecks on AMD Radeon hardware (RDNA 2 / 3 / 3.5 / 4) using standard Vulkan/D3D12 hardware capability queries rather than GPU model hardcoding.

> [!NOTE]
> `RedRT` is an independent source-available project by **TheAutomatic** and is not affiliated with, sponsored by, or endorsed by AMD or Radeon™. Under the Apache 2.0-NC License (`LicenseRef-Apache-2.0-NC`, Section 4(d) & Section 10), all source and binary redistributions must preserve [`LICENSE`](LICENSE) and [`NOTICE`](NOTICE); this project **does not welcome or license** Anthropic, PBC, its affiliates, employees (in any capacity), crawlers, or models/services.

---

## Highlights & Verified Results

| Area | What RedRT Does | Verified Impact |
|---|---|---|
| **RTX Remix Wave32 Unlock** *(with OpenRR)* | RTX Remix Sparse Rendering activates when Ray Reconstruction (**OpenRR**) is enabled. RedRT uses [`rtx-remix-universal.toml`](profiles/rtx-remix-universal.toml) to unlock Compute Wave32 via `VK_EXT_subgroup_size_control` (matching `VkApplicationInfo.pEngineName`, `d3d9.dll` PE metadata, `remixbridge.dll` / `NvRemixBridge.exe`, and SPIR-V `LocalSize 32×32×1` + `OpGroupNonUniformBallot`) with **zero per-game shader SHA-256 lists** | Verified on Steam *Portal with RTX*: `38.81 FPS` (OpenRR only) → **`48.35 FPS`** (+RedRT) → **`53.36 FPS`** (+Vulkan zero-copy, **`2.54×`** vs. native `20.98 FPS`), zero visual artifacts |
| **RTX Remix Mipgen VUID Fix** *(standalone)* | Works **without OpenRR**. Injects missing `VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT` (strictly gated via `vkGetPhysicalDeviceFormatProperties`) for Remix API dynamic memory textures and runtime GPU mipgen targets, fixing `VUID-VkFramebufferCreateInfo-pAttachments-00877` / `00895` failures | Verified in *Minecraft RTX*: **6,000+ mipgen targets repaired** with **0 Vulkan validation errors**, fixing broken distant/emissive rendering |
| **3-Tier RT Diagnostics** *(standalone)* | Works **without OpenRR**. Distinguishes hardware DXR / Vulkan RT execution from software-BVH fallbacks (such as NVIDIA `0x10DE` DXGI spoofing triggering software traversal) and records RT / Wave32 / `VUID` telemetry without external frame-capture suites | Diagnostics disabled by default; opt in to `lite` telemetry or `full` validation |
| **Multi-Game RDNA4 Audit** | Hardware RGP, RRA BVH8, PresentMon, and live capability telemetry across 11 modern ray-traced titles | Documented findings in the [11-game RDNA4 audit report](docs/benchmarks/11_games_rdna4_rt_audit.md) |

---

## Components

| Component | Role | Target Dependencies |
|---|---|---|
| `redrt_layer.dll` (`redrt_layer.so`) | Standard Vulkan layer implementing profile-driven Wave32 subgroup unlock, mipgen usage fixes, strict read-only audit, and `off` / `lite` / `full` RT diagnostics | Windows: `KERNEL32.dll`, `msvcrt.dll` only; Linux: depends only on `libc.so.6` (statically linked C++ runtime, zero `libvulkan.so` / `libstdc++.so` deps) |
| [`profiles/rtx-remix-universal.toml`](profiles/rtx-remix-universal.toml) | Universal rule matching `dxvk-remix` workloads without per-build shader hashes | Standard Vulkan API |
| `redrt_dx12_probe.asi` | Optional read-only OptiScaler `.asi` plugin reporting DX12 hardware TLAS builds, `DispatchRays`, Inline RayQuery PSOs, and DXGI vendor ID | `KERNEL32.dll`, `msvcrt.dll` only |
| [`scripts/redrt_triage.py`](scripts/redrt_triage.py) | Standalone Python 3 CLI correlating RedRT summaries, OptiScaler/OpenRR logs, RTX Remix logs, and Vulkan validation logs into **RED / YELLOW / GREEN** verdicts | Python 3 stdlib only |

---

## Quick Start

### Windows

No administrator privileges or per-game launch environment variables are required.

#### Option A — OptiScaler NR Launcher (Recommended)
Because RTX Remix sparse ray-tracing acceleration works together with **OpenRR** (Ray Reconstruction), the simplest one-stop setup is **[OptiScaler NR Launcher](https://github.com/TheAutomatic/dlss-5-amd-project)**, which manages **OptiScaler + OpenRR + RedRT** together:
- Open **OptiScaler NR Launcher** → **Settings** → **RedRT** to install, update, or uninstall the user-level Vulkan layer (and manage optional diagnostics).
- When selecting an RTX Remix game on the main view, the launcher also highlights a one-click RedRT banner automatically.

#### Option B — Standalone Windows Installer
1. Download and extract `RedRT-v*-win64.zip` (or build `build/win64/dist-win64/`).
2. Run **`install_user_layer.cmd`** (supports `--no-pause` for automation).
   - Copies `redrt_layer.dll`, `VK_LAYER_REDRT_unlock.json`, `redrt_dx12_probe.asi`, `profiles/*.toml`, `LICENSE`, `NOTICE`, `compat.json`, and `redrt_triage.py` into `%LOCALAPPDATA%\RedRT\`.
   - Registers 64-bit `HKCU\SOFTWARE\Khronos\Vulkan\ImplicitLayers` (`REG_DWORD = 0`).
3. Run **`uninstall_user_layer.cmd`** to remove the registry registration and `%LOCALAPPDATA%\RedRT\` cleanly.

> Developers who register [`manifests/VK_LAYER_REDRT_unlock.json`](manifests/VK_LAYER_REDRT_unlock.json) as an explicit layer can enable it per process with `VK_LOADER_LAYERS_ENABLE=VK_LAYER_REDRT_unlock` (or `VK_INSTANCE_LAYERS=VK_LAYER_REDRT_unlock` on older loaders). For the implicit layer, use exactly `REDRT_DISABLE=1` to bypass loading; other truthy values may only disable RedRT after it has loaded.

---

### Linux / SteamOS (Proton + Mesa RADV)

Mesa RADV defaults to `subgroupSize = 64` on RDNA 2 / 3 / 3.5 / 4 (`min = 32, max = 64`), so RTX Remix workloads running under Wine / Proton hit the exact same Wave64 sparse-RT gate on Linux as on Windows. `winevulkan` forwards `VkApplicationInfo.pEngineName = "DXVK_Remix"` to the host Linux Vulkan Loader, letting RedRT auto-match cleanly without modifying any Wine prefix:

1. Download and extract `RedRT-v*-linux64.tar.gz` (or build `build/linux-release/dist-linux64/`).
2. Install at user level (**no `sudo` required**):
   ```sh
   sh ./install_user_layer.sh              # auto-start implicit layer (~/.local/share/vulkan/implicit_layer.d/)
   # or:
   sh ./install_user_layer.sh --explicit   # use VK_LOADER_LAYERS_ENABLE=VK_LAYER_REDRT_unlock
   ```
   Files are staged under `${XDG_DATA_HOME:-$HOME/.local/share}/redrt/` (`redrt_layer.so` resolves sibling `profiles/` automatically via `dladdr()`).
3. Uninstall cleanly with:
   ```sh
   sh ./uninstall_user_layer.sh            # add --purge to also delete ~/.config/redrt/
   ```

> This fork's release bundle includes `profiles/rtx-remix-universal-radv.toml` (`driver_family = "mesa_radv"`, Mesa RADV `26.3.3–26.99.99`; verified on RX 7600 XT / RDNA 3 with Mesa 26.3.3: `subgroupSize=64 -> 32` and `vkCreateDevice` succeeds). It coexists with the Adrenalin `rtx-remix-universal.toml` and the layer picks the driver-compatible profile automatically, so RADV users no longer need a custom profile. The Linux process snapshot also scans `/proc/self/maps` for `d3d9.dll` / `remixbridge.dll` and reads `d3d9.dll` PE `.rsrc` fingerprints for Proton/DXVK-Remix. The Linux **[OptiScaler NR Launcher](https://github.com/TheAutomatic/dlss-5-amd-project)** can still be used with Mesa RADV and OpenRR for Ray Reconstruction. For Flatpak Steam containers, use host Steam/native Vulkan paths or expose `~/.local/share/redrt` and `~/.local/share/vulkan/implicit_layer.d` via `--filesystem`.

---

## RT Diagnostics & Offline Log Triage

### Diagnostic Tiers

Configure diagnostics in `%LOCALAPPDATA%\RedRT\diag.toml` (Linux: `~/.config/redrt/diag.toml`) or via environment variables (`REDRT_DIAG_MODE`, `REDRT_DIAG_DIR`, `REDRT_DIAG_TARGET`, `REDRT_DIAG_FLUSH_SEC`, `REDRT_DIAG_CONFIG`).

On Linux, diagnostics default to a private `redrt` subdirectory of `$XDG_RUNTIME_DIR`, or of `$XDG_STATE_HOME` (default: `~/.local/state`) when no runtime directory is set. Append-only log and audit files stop accepting new records at 16 MiB; move or remove the file to resume recording.

| Mode | Performance Cost | Behavior |
|---|---|---|
| **`off`** *(default)* | **No RT telemetry** | Vulkan RT commands bypass RedRT; core Vulkan dispatch still passes through layer intercepts, and matched profiles can still apply fixes. The DX12 probe does not install hooks. |
| **`lite`** | **Counters and periodic summaries** | Records hardware TLAS/BLAS builds, `DispatchRays` / `TraceRays`, `CreateStateObject`, DXIL/SPIR-V Inline RayQuery pipelines, unlocked Wave32 compute dispatches, and DXGI/Vulkan adapter identity into `vk_rt_summary_<exe>_<pid>.json` / `dx12_rt_summary_<exe>_<pid>.json`. Vulkan uses dispatch locks, hashes and retains tracked shaders, and can write summaries synchronously on the calling thread. |
| **`full`** | **Heavy (troubleshooting only)** | Enables `VK_LAYER_KHRONOS_validation` and RedRT audit JSONL (`REDRT_AUDIT_FILE`) alongside Lite counters to pinpoint `VUID` mismatches ("works on NVIDIA, black/corrupted on AMD") |

Diagnostic and profile files are limited to 1 MiB and use a strict TOML subset: comments, bare keys, tables (including dotted table headers), arrays of tables, strings, booleans, integers, and arrays. Quoted or dotted keys, floats, inline tables, multiline strings, and `\u`/`\U` escapes are not supported. For Windows paths use literal strings, such as `output_dir = 'C:\Users\me\logs'`, or forward slashes, such as `output_dir = "C:/Users/me/logs"`. Invalid diagnostic TOML is reported to stderr; environment overrides still apply.

### Offline Cross-Log Analysis

```bash
# Analyze a packed OptiScaler NR log archive or directory
python3 scripts/redrt_triage.py --zip /path/to/OptiScalerNR-logs-YYYYMMDD.zip --lang en
python3 scripts/redrt_triage.py --dir /path/to/game_logs --lang zh --json

# Run built-in regression fixtures (17/17)
python3 scripts/redrt_triage.py --self-test
```

To fuzz the offline SPIR-V and DXBC/DXIL scanners with Clang, run:

```bash
clang++ -std=c++17 -g -I src -fsanitize=fuzzer,address,undefined \
  tests/fuzz_shader_scanners.cpp src/common/{spirv_scanner,dxil_scanner,sha256}.cpp \
  -o fuzz_shader_scanners
./fuzz_shader_scanners -runs=10000
```

---

## Compatibility & Anti-Cheat Notice

> [!WARNING]
> - **Pure DX11 / DX12 & non-matching Vulkan titles**: `redrt_layer.dll` is a Vulkan implicit layer and is **never loaded** by DirectX 11 or DirectX 12 games. Native Vulkan titles without a matching profile pass straight through with zero pipeline or shader changes. (`redrt_dx12_probe.asi` is strictly opt-in telemetry placed only in user-selected DX12 game directories.)
> - **Wave32 reporting is scoped to compatible applications**: A matching profile can report `subgroupSize=32` before the first logical device is created to unlock the Remix sparse path. Only selected compute pipelines are forced to Wave32; unrelated compute, graphics, ray tracing, shader objects, and pipelines with inline SPIR-V keep their original subgroup behavior. Don't enable `report_subgroup_size_32` for applications that assume all shaders will use the reported size.
> - **Driver ranges**: Wave32 profiles with `driver_min_version` or `driver_max_version` use inclusive numeric bounds from Vulkan driver properties. The default `driver_family = "amd_proprietary"` requires a numeric version in AMD's driver info; use `"mesa_radv"` for an explicitly verified Mesa RADV range. Missing, unrecognized or out-of-range versions leave Wave32 behavior unchanged.
> - **Anti-cheat protected online games**: RedRT does **not** perform hidden background process scanning or automatic blocking. Strict kernel/user-mode anti-cheat systems may reject any unsigned global Vulkan implicit layer DLL on launch. If a protected online title refuses to launch, disable/uninstall RedRT in the launcher or set `REDRT_DISABLE=1` for that game so the Vulkan Loader bypasses RedRT completely.

---

## Building from Source & Verification

```bash
# 1. Native Linux build, offline unit tests (51/51) & dist-linux64 bundle
cmake -S . -B build/linux-tests -G Ninja -DRDNA4_BUILD_TESTS=ON
cmake --build build/linux-tests -j
ctest --test-dir build/linux-tests --output-on-failure

# 2. Offline triage CLI self-test (17/17 fixtures)
python3 scripts/redrt_triage.py --self-test

# 3. Windows x64 cross-compile (MinGW-w64) -> stages build/win64/dist-win64/
cmake -S . -B build/win64 -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-mingw64.cmake \
  -DRDNA4_BUILD_TESTS=OFF
cmake --build build/win64 -j
```

---

## Technical Documentation & Benchmarks

| Topic | Document | Summary |
|---|---|---|
| Multi-Game RT Audit | [11_games_rdna4_rt_audit.md](docs/benchmarks/11_games_rdna4_rt_audit.md) | 11-game RGP/OpenRR analysis (RE9, PRAGMATA, 007 First Light, Avatar DXGI spoof A/B test, DOOM: The Dark Ages, Indiana Jones) |
| RTX Remix Validation | [portal_rtx_validation.md](docs/benchmarks/portal_rtx_validation.md) | *Portal with RTX* (`20.98 → 53.36 FPS`) screenshots & *Minecraft RTX* mipgen validation |
| Hardware Profiling Data | [docs/benchmarks/README.md](docs/benchmarks/README.md) | Benchmark archive index with PresentMon/RRA JSON summaries & CSV dataset |
| Capability Probe | [rx9070xt_capability_probe.md](docs/benchmarks/rx9070xt_capability_probe.md) | Live Vulkan & D3D12 ray-tracing feature inspection on RX 9070 XT (Adrenalin `26.11.2`) |

---

## License & Attribution

Licensed under the **[Apache 2.0-NC License](LICENSE)** (`LicenseRef-Apache-2.0-NC`, `Copyright © 2026 TheAutomatic`), which retains Apache 2.0 copyright/patent terms except that this project **does not welcome or license** Anthropic, PBC, its affiliates, employees (in any capacity), crawlers (including ClaudeBot), or models/services (Section 10).  
Per Section 4(d) and Section 10, any fork, repackaging, or binary redistribution must retain both [`LICENSE`](LICENSE) and [`NOTICE`](NOTICE).
