# RedRT Benchmarks & Hardware Profiling Archive

Measured RDNA4 (AMD Radeon RX 9070 XT) ray-tracing profiling data, shader/ELF audits, capability probes, and end-to-end validation captures preserved for contributors and developers.

| Document / Dataset | Scope | Highlights |
|---|---|---|
| [11_games_rdna4_rt_audit.md](11_games_rdna4_rt_audit.md) | 11 modern DX12 & Vulkan RT/PT games (`RGP` + `RRA` + ELF + PresentMon) | Confirms native DX12/Vulkan AAA titles already run RT/Inline RayQuery at Wave32, documents the *Avatar* DXGI spoof -> software BVH fallback root cause (`7.6 ms`), and verifies `StreamlineSpoofing=true + Dxgi=false` restoring native HW DXR 1.1 alongside OpenRR (`90–238M Ray-box/frame`) |
| [extended_6games_audit_20261204.csv](extended_6games_audit_20261204.csv) | Machine-readable CSV summary | Per-game shader counts, Wave32 ratios, OpenRR formats, and hardware bottlenecks across audited captures |
| [portal_rtx_validation.md](portal_rtx_validation.md) | Steam *Portal with RTX* & *Minecraft RTX* validation | Full 5-way A/B data (`20.98 → 53.36 FPS` / **`2.54×`**), `VUID-00877/00895` mipgen fix, and architectural boundaries |
| [rx9070xt_capability_probe.md](rx9070xt_capability_probe.md) | Vulkan & D3D12 hardware capability matrix (`Adrenalin 26.11.2`) | Confirms default Vulkan `subgroupSize = 64` (Wave64) vs. `VK_EXT_ray_tracing_invocation_reorder = MODE_NONE_EXT` and `RaytracingTier = 1.1` |
| [portal_rtx_presentmon_summary.json](portal_rtx_presentmon_summary.json) | PresentMon summary JSON | Baseline, OpenRR-only, RedRT Wave32, and zero-copy measurements alongside [`screenshots/`](screenshots/step24_redrt.jpg) |
| [cp2077_presentmon_summary.json](cp2077_presentmon_summary.json) & [cp2077_rra_summary.json](cp2077_rra_summary.json) | *Cyberpunk 2077* Overdrive telemetry | 60-second PresentMon & RTIP 3.1 BVH8/RayHistoryV2 capture summaries |
| [control_resonant_presentmon_summary.json](control_resonant_presentmon_summary.json) | *CONTROL Resonant* telemetry | Hybrid RT/PT PresentMon summary |
