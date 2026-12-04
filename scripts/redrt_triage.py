#!/usr/bin/env python3
"""Offline cross-log RT health triage tool for RedRT + OptiScaler + OpenRR + Vulkan Validation."""
from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile
import time
from typing import Any
import zipfile

SEVERITY_ORDER = {"unknown": 0, "green": 1, "yellow": 2, "red": 3}

VUID_RE = re.compile(r"\b(VUID-[A-Za-z0-9_.:-]+|SYNC-HAZARD-[A-Za-z0-9_.:-]+)\b")
PACK_MS_RE = re.compile(r"\bpack(?:_ms)?\s*(?:[=:]\s*|\s+)([0-9]+(?:\.[0-9]+)?)\s*(?:ms)?\b", re.IGNORECASE)
OPENRR_ERR_RE = re.compile(r"(?:\[error\]|\b(?:fatal|abort|failed|initialization error)\b)", re.IGNORECASE)

MAX_ZIP_MEMBER_BYTES = 32 * 1024 * 1024
MAX_ZIP_TOTAL_BYTES = 128 * 1024 * 1024
RELEVANT_ZIP_EXTS = {".log", ".txt", ".json", ".jsonl", ".ini", ".toml"}


@dataclass
class TriageFinding:
    severity: str  # "red" | "yellow" | "green"
    category: str  # "hw_rt" | "spoofing" | "openrr" | "vulkan_api" | "wave32"
    code: str
    title_zh: str
    title_en: str
    detail_zh: str
    detail_en: str
    evidence: str = ""


def _safe_int(val: Any, default: int = 0) -> int:
    if isinstance(val, bool) or val is None:
        return default
    if isinstance(val, int):
        return val
    if isinstance(val, float):
        return int(val)
    if isinstance(val, str):
        s = val.strip()
        try:
            return int(s, 0)
        except ValueError:
            return default
    return default


def _decode_bytes_with_bom(data: bytes) -> str:
    if data.startswith(b"\xff\xfe") or data.startswith(b"\xfe\xff"):
        return data.decode("utf-16", errors="replace").lstrip("\ufeff")
    if data.startswith(b"\xef\xbb\xbf"):
        return data[3:].decode("utf-8", errors="replace")
    return data.decode("utf-8", errors="replace").lstrip("\ufeff")


def _read_text_limited(path: Path, max_bytes: int = 8 * 1024 * 1024) -> str:
    try:
        size = path.stat().st_size
        with path.open("rb") as f:
            if size <= max_bytes:
                return _decode_bytes_with_bom(f.read(max_bytes))
            head_cap = min(512 * 1024, max_bytes // 2)
            tail_cap = max(0, max_bytes - head_cap)
            head_raw = f.read(head_cap)
            if tail_cap <= 0:
                return _decode_bytes_with_bom(head_raw)
            f.seek(max(0, size - tail_cap))
            tail_raw = f.read(tail_cap)
            if head_raw.startswith((b"\xff\xfe", b"\xfe\xff")):
                # Preserve aligned 16-bit tail decode for UTF-16 logs.
                encoding = "utf-16-le" if head_raw.startswith(b"\xff\xfe") else "utf-16-be"
                head_txt = _decode_bytes_with_bom(head_raw)
                if (size - tail_cap) % 2 == 1 and len(tail_raw) > 1:
                    tail_raw = tail_raw[1:]
                tail_txt = tail_raw.decode(encoding, errors="replace")
            else:
                head_txt = _decode_bytes_with_bom(head_raw)
                tail_txt = tail_raw.decode("utf-8", errors="replace")
            return f"{head_txt}\n... [truncated middle] ...\n{tail_txt}"
    except OSError:
        return ""


def _collect_files(roots: list[Path]) -> list[Path]:
    found: list[Path] = []
    for root in roots:
        if not root.exists():
            continue
        if root.is_file():
            found.append(root)
            continue
        for p in sorted(root.rglob("*")):
            if p.is_file():
                found.append(p)
    return found


def _safe_extract_zip(zpath: Path, dest_dir: Path) -> None:
    total_written = 0
    with zipfile.ZipFile(zpath, "r") as zf:
        for idx, info in enumerate(zf.infolist()):
            if info.is_dir():
                continue
            member_name = info.filename.replace("\\", "/")
            base_name = Path(member_name).name
            if not base_name or base_name in (".", ".."):
                continue
            ext = Path(base_name).suffix.lower()
            if ext not in RELEVANT_ZIP_EXTS:
                continue
            if info.file_size > MAX_ZIP_MEMBER_BYTES:
                continue
            if total_written >= MAX_ZIP_TOTAL_BYTES:
                break

            rel_parts = [p for p in member_name.split("/") if p not in ("", ".", "..") and ":" not in p]
            safe_base = base_name.replace(":", "_")
            dest_resolved = dest_dir.resolve()
            if not rel_parts:
                out_path = dest_dir / f"{idx:04d}_{safe_base}"
            else:
                out_path = dest_dir.joinpath(*rel_parts)
                try:
                    if not out_path.resolve().is_relative_to(dest_resolved):
                        out_path = dest_dir / f"{idx:04d}_{safe_base}"
                except OSError:
                    out_path = dest_dir / f"{idx:04d}_{safe_base}"
                if out_path.exists():
                    out_path = out_path.parent / f"{idx:04d}_{safe_base}"

            out_path.parent.mkdir(parents=True, exist_ok=True)
            copied_here = 0
            too_large = False
            with zf.open(info, "r") as src, out_path.open("wb") as dst:
                while True:
                    chunk = src.read(65536)
                    if not chunk:
                        break
                    copied_here += len(chunk)
                    if copied_here > MAX_ZIP_MEMBER_BYTES or (total_written + copied_here) > MAX_ZIP_TOTAL_BYTES:
                        too_large = True
                        break
                    dst.write(chunk)
            if too_large:
                out_path.unlink(missing_ok=True)
                continue
            total_written += copied_here
            if info.date_time and info.date_time[0] >= 1980:
                try:
                    ts = time.mktime(info.date_time + (0, 0, -1))
                    os.utime(out_path, (ts, ts))
                except (ValueError, OverflowError, OSError):
                    pass


def _parse_ini_sections(text: str) -> dict[str, dict[str, str]]:
    sections: dict[str, dict[str, str]] = {"": {}}
    cur = ""
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line[0] in ";#":
            continue
        if line.startswith("[") and line.endswith("]"):
            cur = line[1:-1].strip().casefold()
            sections.setdefault(cur, {})
            continue
        if "=" in line:
            k, v = line.split("=", 1)
            for comment_ch in (";", "#"):
                if comment_ch in v:
                    v = v.split(comment_ch, 1)[0]
            key = k.strip().casefold()
            val = v.strip()
            if key not in sections[cur]:
                sections[cur][key] = val
    return sections


def _extract_gpu_registry_lines(text: str) -> list[str]:
    lines = text.splitlines()
    for i, raw in enumerate(lines):
        if raw.strip().lower().startswith("gpu (registry):"):
            section: list[str] = []
            for ln in lines[i + 1 :]:
                stripped = ln.strip()
                if not stripped:
                    break
                low = stripped.lower()
                if low.startswith(("ram:", "cpu:", "os:", "display:", "driver:")):
                    break
                section.append(stripped)
            return section
    # Fallback for compact/synthetic system.txt without explicit header: require [present].
    return [ln.strip() for ln in lines if "[present]" in ln.lower()]


def _detect_amd_physical_gpu(files: list[Path]) -> bool | None:
    saw_amd = False
    saw_nvidia = False

    for f in files:
        if f.name.lower() == "system.txt":
            text = _read_text_limited(f)
            for ln in _extract_gpu_registry_lines(text):
                low = ln.lower()
                if "[present]" not in low:
                    continue
                if "[not present]" in low or "[present, not started]" in low:
                    continue
                if "amd" in low or "radeon" in low:
                    saw_amd = True
                if "nvidia" in low or "geforce" in low:
                    saw_nvidia = True

    if saw_amd and saw_nvidia:
        return None
    if saw_amd:
        return True
    if saw_nvidia:
        return False

    # Secondary evidence when system.txt gave neither (e.g. Vulkan RT summary or OpenRR logs).
    for f in files:
        low_name = f.name.lower()
        if low_name.startswith("vk_rt_summary") and f.suffix.lower() == ".json":
            try:
                obj = json.loads(_read_text_limited(f, 512 * 1024))
                if isinstance(obj, dict) and obj.get("api") == "vulkan":
                    if str(obj.get("adapter_vendor_id", "")).strip().lower() == "0x1002":
                        return True
            except (ValueError, OSError):
                continue
        elif low_name in ("openrr-amd.log", "openrr_rr.log", "opennr_rr.log"):
            text = _read_text_limited(f, 512 * 1024).lower()
            if "amd" in text or "radeon" in text or "rdna" in text:
                return True
    return None


def _select_best_dx12_summary(files: list[Path]) -> tuple[dict[str, Any] | None, str]:
    dx12_files = [
        f for f in files
        if f.name.lower().startswith("dx12_rt_summary") and f.suffix.lower() == ".json"
    ]
    best_score: tuple[int, int, int, float] | None = None
    best_data: dict[str, Any] | None = None
    best_name = ""

    for f in dx12_files:
        try:
            mtime = f.stat().st_mtime
            obj = json.loads(_read_text_limited(f, 512 * 1024))
        except (ValueError, OSError):
            continue
        if not isinstance(obj, dict) or obj.get("api") != "dx12":
            continue
        hooks = 1 if bool(obj.get("hooks_installed", False)) else 0
        tlas = _safe_int(obj.get("tlas_builds", obj.get("as_builds_tlas", 0)))
        blas = _safe_int(obj.get("blas_builds", obj.get("as_builds_blas", 0)))
        dispatch = _safe_int(obj.get("dispatch_rays", 0))
        state_objs = _safe_int(obj.get("rt_state_objects", 0))
        rq_psos = _safe_int(obj.get("rayquery_psos", 0))
        tlas_srvs = _safe_int(obj.get("tlas_srvs", 0))
        active_rt = 1 if (tlas > 0 and (dispatch + state_objs + rq_psos) > 0) else 0
        activity = tlas + blas + dispatch + state_objs + rq_psos + tlas_srvs
        score = (hooks, active_rt, activity, mtime)
        if best_score is None or score > best_score:
            best_score = score
            best_data = obj
            best_name = f.name
    return best_data, best_name


def _select_best_vk_summary(files: list[Path]) -> tuple[dict[str, Any] | None, str]:
    vk_files = [
        f for f in files
        if f.name.lower().startswith("vk_rt_summary") and f.suffix.lower() == ".json"
    ]
    best_score: tuple[int, int, float] | None = None
    best_data: dict[str, Any] | None = None
    best_name = ""

    for f in vk_files:
        try:
            mtime = f.stat().st_mtime
            obj = json.loads(_read_text_limited(f, 512 * 1024))
        except (ValueError, OSError):
            continue
        if not isinstance(obj, dict) or obj.get("api") != "vulkan":
            continue
        as_total = _safe_int(obj.get("as_builds_total", 0))
        rt_pipes = _safe_int(obj.get("rt_pipelines_created", 0))
        trace = _safe_int(obj.get("trace_rays_calls", 0)) + _safe_int(
            obj.get("trace_rays_indirect_calls", 0)
        )
        rq_cs = _safe_int(obj.get("rayquery_compute_pipelines", 0))
        active_rt = 1 if (as_total > 0 and (trace + rt_pipes + rq_cs) > 0) else 0
        activity = as_total + rt_pipes + trace + rq_cs
        score = (active_rt, activity, mtime)
        if best_score is None or score > best_score:
            best_score = score
            best_data = obj
            best_name = f.name
    return best_data, best_name


def _analyze_dx12_summaries(
    files: list[Path], phys_is_amd: bool | None
) -> tuple[list[TriageFinding], dict[str, Any] | None]:
    findings: list[TriageFinding] = []
    best_data, best_name = _select_best_dx12_summary(files)
    if not best_data:
        return findings, None

    hooks = bool(best_data.get("hooks_installed", False))
    vendor = str(best_data.get("adapter_vendor_id", "")).strip()
    adapter = str(best_data.get("adapter_name", "")).strip()
    tier = str(best_data.get("raytracing_tier", "0")).strip()
    tlas = _safe_int(best_data.get("tlas_builds", best_data.get("as_builds_tlas", 0)))
    blas = _safe_int(best_data.get("blas_builds", best_data.get("as_builds_blas", 0)))
    dispatch = _safe_int(best_data.get("dispatch_rays", 0))
    state_objs = _safe_int(best_data.get("rt_state_objects", 0))
    rq_psos = _safe_int(best_data.get("rayquery_psos", 0))
    tlas_srvs = _safe_int(best_data.get("tlas_srvs", 0))
    ev = (
        f"{best_name}: vendor={vendor} ({adapter}), tier={tier}, tlas={tlas}, blas={blas}, "
        f"dispatch_rays={dispatch}, rt_so={state_objs}, rq_pso={rq_psos}, tlas_srv={tlas_srvs}"
    )

    if not hooks:
        findings.append(TriageFinding(
            severity="yellow", category="hw_rt", code="DX12_HOOKS_NOT_INSTALLED",
            title_zh="DX12 探针未完成挂接",
            title_en="DX12 probe hooks were not installed",
            detail_zh="未能检测到 D3D12Core.dll 初始化（游戏可能尚未使用 DX12，或未触发硬件探针）。",
            detail_en="D3D12Core.dll initialization was not observed (the game may not be running DX12 yet).",
            evidence=ev,
        ))
        return findings, best_data

    if tlas > 0 and (dispatch > 0 or state_objs > 0 or rq_psos > 0):
        mode_desc_zh = []
        mode_desc_en = []
        if dispatch > 0 or state_objs > 0:
            mode_desc_zh.append("DXR 1.0 TraceRays")
            mode_desc_en.append("DXR 1.0 DispatchRays")
        if rq_psos > 0:
            mode_desc_zh.append("DXR 1.1 Inline RayQuery")
            mode_desc_en.append("DXR 1.1 Inline RayQuery")
        findings.append(TriageFinding(
            severity="green", category="hw_rt", code="DX12_HW_RT_ACTIVE",
            title_zh=f"DX12 硬件光追正常生效（{' + '.join(mode_desc_zh)}）",
            title_en=f"DX12 hardware ray tracing active ({' + '.join(mode_desc_en)})",
            detail_zh=f"已实测触发硬件加速结构构建（TLAS={tlas}）与光追遍历调用，未回退软件光追。",
            detail_en=f"Hardware TLAS builds ({tlas}) and RT traversal calls observed; no software fallback.",
            evidence=ev,
        ))
    elif (tlas + blas) > 0:
        findings.append(TriageFinding(
            severity="yellow", category="hw_rt", code="DX12_AS_NO_TRACE",
            title_zh="DX12 已建加速结构但未观测到光追着色器调用",
            title_en="DX12 AS built without RT traversal calls seen",
            detail_zh="可能仅停留在主菜单/加载界面，或需要进 3D 场景走动后再打包日志。",
            detail_en="The capture may have stopped in menus before 3D RT passes executed.",
            evidence=ev,
        ))
    elif vendor.lower() == "0x10de" and phys_is_amd is True:
        findings.append(TriageFinding(
            severity="red", category="hw_rt", code="DX12_SPOOFED_SW_RT_FALLBACK",
            title_zh="疑似 N 卡 DXGI 伪装导致硬件光追失效（TLAS=0）",
            title_en="Suspected software-RT fallback caused by NVIDIA DXGI spoof (TLAS=0)",
            detail_zh="物理显卡为 AMD，但游戏看到了 0x10DE N 卡且 0 次硬件 TLAS 构建。请尝试关闭 OptiScaler 的 Dxgi N 卡伪装（仅保留 StreamlineSpoofing）。",
            detail_en="AMD physical GPU saw 0x10DE spoof with 0 hardware TLAS builds. Disable OptiScaler Dxgi spoofing (keep StreamlineSpoofing if needed).",
            evidence=ev,
        ))
    elif tier == "0":
        findings.append(TriageFinding(
            severity="red", category="hw_rt", code="DX12_DXR_TIER_ZERO",
            title_zh="DXR 硬件光追能力为 0（被隐藏或不支持）",
            title_en="DX12 RaytracingTier reported as 0",
            detail_zh="游戏创建设备时被报告为不支持 DXR，请检查显卡驱动或伪装插件设置。",
            detail_en="D3D12_OPTIONS5 reported RaytracingTier=0.",
            evidence=ev,
        ))
    else:
        findings.append(TriageFinding(
            severity="yellow", category="hw_rt", code="DX12_NO_HW_RT_DETECTED",
            title_zh="未观测到 DX12 硬件光追调用",
            title_en="No DX12 hardware ray tracing calls detected",
            detail_zh="游戏内可能未开启光追、尚未进入场景，或该游戏仅支持软件/计算着色器光追（如 Lumen 软件模式）。",
            detail_en="Ray tracing may be disabled in-game, capture stayed in menus, or the engine used software RT.",
            evidence=ev,
        ))
    return findings, best_data


def _analyze_vk_summaries(files: list[Path]) -> tuple[list[TriageFinding], bool]:
    findings: list[TriageFinding] = []
    best_data, best_name = _select_best_vk_summary(files)
    if not best_data:
        return findings, False

    as_total = _safe_int(best_data.get("as_builds_total", 0))
    tlas = _safe_int(best_data.get("as_builds_tlas", 0))
    rt_pipes = _safe_int(best_data.get("rt_pipelines_created", 0))
    trace = _safe_int(best_data.get("trace_rays_calls", 0)) + _safe_int(
        best_data.get("trace_rays_indirect_calls", 0)
    )
    rq_cs = _safe_int(best_data.get("rayquery_compute_pipelines", 0))
    unlocked_ballot = _safe_int(best_data.get("unlocked_ballot_compute_pipelines", 0))
    sg = _safe_int(best_data.get("subgroup_size", 0))
    exts = best_data.get("enabled_rt_extensions", [])
    ev = f"{best_name}: sg={sg}, as_total={as_total} (tlas={tlas}), rt_pipes={rt_pipes}, trace={trace}, rq_cs={rq_cs}, unlocked_ballot={unlocked_ballot}, exts={exts}"

    if as_total > 0 and (trace > 0 or rt_pipes > 0 or rq_cs > 0):
        findings.append(TriageFinding(
            severity="green", category="hw_rt", code="VK_HW_RT_ACTIVE",
            title_zh="Vulkan 硬件光追正常生效",
            title_en="Vulkan hardware ray tracing active",
            detail_zh=f"检测到硬件加速结构构建（total={as_total}）与光追管线/RayQuery 执行。",
            detail_en=f"Hardware acceleration structure builds ({as_total}) and RT/RayQuery pipelines observed.",
            evidence=ev,
        ))
    elif as_total > 0:
        findings.append(TriageFinding(
            severity="yellow", category="hw_rt", code="VK_AS_NO_TRACE",
            title_zh="Vulkan 已构建加速结构但未检测到光追发射",
            title_en="Vulkan AS built without trace/RayQuery observed",
            detail_zh="可能未进入光追渲染场景，或 TraceRays 通过其他路径/次级设备执行。",
            detail_en="AS builds occurred without TraceRays or RayQuery CS in the summary window.",
            evidence=ev,
        ))
    else:
        findings.append(TriageFinding(
            severity="yellow", category="hw_rt", code="VK_NO_HW_RT_DETECTED",
            title_zh="未观测到 Vulkan 硬件光追调用",
            title_en="No Vulkan hardware ray tracing calls detected",
            detail_zh="如果本游戏应运行硬件光追（如 Remix/idTech），请确认游戏内光追开关与运行场景。",
            detail_en="No Vulkan acceleration-structure builds or TraceRays calls were observed.",
            evidence=ev,
        ))

    flagged_ballot = False
    if unlocked_ballot > 0:
        flagged_ballot = True
        findings.append(TriageFinding(
            severity="yellow", category="wave32", code="VK_UNLOCKED_BALLOT_CS",
            title_zh=f"发现 {unlocked_ballot} 个未锁 Wave32 的 Ballot Compute 管线",
            title_en=f"Detected {unlocked_ballot} Ballot compute pipelines without Wave32 control",
            detail_zh="此类着色器默认假设 subgroupSize=32；请确认游戏是否触发了 Wave64 稀疏光追禁用或需要 RedRT Profile 规则。",
            detail_en="Ballot compute shaders without requiredSubgroupSize=32 may hit issues if device subgroupSize is 64.",
            evidence=ev,
        ))
    return findings, flagged_ballot


def _contains_avatar_hint(text_lower: str) -> bool:
    return "afop.exe" in text_lower or "frontiers of pandora" in text_lower or "阿凡达" in text_lower


def _analyze_optiscaler(
    files: list[Path],
    dx12_findings: list[TriageFinding],
    best_dx12: dict[str, Any] | None,
    phys_is_amd: bool | None,
) -> list[TriageFinding]:
    findings: list[TriageFinding] = []
    ini_files = [f for f in files if f.name.lower() == "optiscaler.ini"]
    log_files = [f for f in files if re.match(r"^optiscaler(?:\.\d+)?\.log$", f.name.lower())]
    has_spoof_sw_fallback = any(x.code == "DX12_SPOOFED_SW_RT_FALLBACK" for x in dx12_findings)
    has_hw_dxr = any(x.code == "DX12_HW_RT_ACTIVE" for x in dx12_findings)

    is_avatar = False
    if best_dx12 and _contains_avatar_hint(str(best_dx12.get("process", "")).lower()):
        is_avatar = True
    if not is_avatar:
        for f in files:
            low_name = f.name.lower()
            if low_name == "system.txt":
                if _contains_avatar_hint(_read_text_limited(f, 256 * 1024).lower()):
                    is_avatar = True
                    break
            elif re.match(r"^optiscaler(?:\.\d+)?\.log$", low_name):
                if _contains_avatar_hint(_read_text_limited(f, 512 * 1024).lower()):
                    is_avatar = True
                    break

    for ini in ini_files:
        sec = _parse_ini_sections(_read_text_limited(ini, 512 * 1024))
        spoof = sec.get("spoofing", {})
        dxgi = spoof.get("dxgi", "").lower()
        sl = spoof.get("streamlinespoofing", "").lower()
        vendor = spoof.get("spoofedvendorid", "").lower()
        if phys_is_amd is not False and dxgi in ("true", "1", "auto") and not has_spoof_sw_fallback and not has_hw_dxr:
            if is_avatar:
                findings.append(TriageFinding(
                    severity="red", category="spoofing", code="AVATAR_DXGI_SPOOF_CONFLICT",
                    title_zh="《阿凡达》检测到 OptiScaler 开启了 Dxgi 显卡伪装",
                    title_en="Avatar: Frontiers of Pandora has OptiScaler Dxgi spoofing enabled",
                    detail_zh="实测在 A 卡上开启 Dxgi=true 会导致游戏回退到软件光追（~7.6ms）；建议设为 Dxgi=false 且保持 StreamlineSpoofing=true。",
                    detail_en="Dxgi=true causes Snowdrop to drop HW DXR 1.1 and fall back to ~7.6ms software BVH. Set Dxgi=false + StreamlineSpoofing=true.",
                    evidence=f"{ini.name}: Dxgi={dxgi or 'unset'}, StreamlineSpoofing={sl or 'unset'}, Vendor={vendor or 'default'}",
                ))
            else:
                dx12_vendor = str(best_dx12.get("adapter_vendor_id", "")).lower() if best_dx12 else ""
                if dxgi in ("true", "1") or (best_dx12 is not None and dx12_vendor != "0x1002"):
                    findings.append(TriageFinding(
                        severity="yellow", category="spoofing", code="OPTISCALER_DXGI_SPOOF_ENABLED",
                        title_zh="OptiScaler 当前启用了 Dxgi N 卡伪装",
                        title_en="OptiScaler Dxgi NVIDIA spoofing is enabled",
                        detail_zh="对于原生支持 AMD 硬件光追的游戏（如 Snowdrop 引擎），Dxgi 伪装可能适得其反；若未用 DLSS 光追建议优先保留 StreamlineSpoofing。",
                        detail_en="Full Dxgi spoofing can disable native AMD HW DXR paths in some engines; verify HW TLAS builds remain non-zero.",
                        evidence=f"{ini.name}: Dxgi={dxgi}, StreamlineSpoofing={sl or 'unset'}, Vendor={vendor or 'default'}",
                    ))

    for lf in log_files:
        text = _read_text_limited(lf, 2 * 1024 * 1024)
        err_lines = [ln.strip() for ln in text.splitlines() if "[error]" in ln.lower() or "critical" in ln.lower()]
        if err_lines:
            findings.append(TriageFinding(
                severity="yellow", category="spoofing", code="OPTISCALER_LOG_ERRORS",
                title_zh=f"OptiScaler 日志包含 {len(err_lines)} 条错误",
                title_en=f"OptiScaler log reports {len(err_lines)} error lines",
                detail_zh="请检查是否出现后端初始化失败或 DLSSD 引导资源缺失。",
                detail_en="Check for upscaler backend init or DLSSD guide initialization failures.",
                evidence="; ".join(ln[:160] for ln in err_lines[:3]),
            ))
    return findings


def _analyze_openrr(files: list[Path]) -> list[TriageFinding]:
    findings: list[TriageFinding] = []
    openrr_files = [
        f for f in files
        if f.suffix.lower() == ".log"
        and (
            f.name.lower() in ("openrr-amd.log", "openrr_rr.log", "opennr_rr.log")
            or f.name.lower().startswith("openrr-amd")
        )
    ]
    if not openrr_files:
        return findings

    for lf in openrr_files:
        text = _read_text_limited(lf, 4 * 1024 * 1024)
        low = text.lower()
        if not text.strip():
            continue

        had_issue = False
        err_lines = [ln.strip() for ln in text.splitlines() if OPENRR_ERR_RE.search(ln)]
        if err_lines:
            had_issue = True
            findings.append(TriageFinding(
                severity="yellow", category="openrr", code="OPENRR_LOG_ERRORS",
                title_zh=f"OpenRR 日志报告 {len(err_lines)} 条错误/失败信息",
                title_en=f"OpenRR log reports {len(err_lines)} error/failure entries",
                detail_zh="检测到初始化或运行时错误记录，请检查日志末尾详细信息。",
                detail_en="Initialization or runtime failure entries found in OpenRR log.",
                evidence=f"{lf.name}: " + "; ".join(ln[:140] for ln in err_lines[:3]),
            ))
        if "direct_output=0" in low or "direct_output: 0" in low:
            had_issue = True
            findings.append(TriageFinding(
                severity="yellow", category="openrr", code="OPENRR_DIRECT_OUTPUT_OFF",
                title_zh="OpenRR 未走 direct_output 直写路径（命中拷贝回退）",
                title_en="OpenRR direct_output=0 (copy fallback active)",
                detail_zh="会引入额外图像拷贝与耗时；请检查输出贴图格式/UAV 兼容性。",
                detail_en="Direct UAV output is disabled, incurring copy overhead.",
                evidence=lf.name,
            ))
        if "sampler=0" in low or "use_sampler=0" in low:
            had_issue = True
            findings.append(TriageFinding(
                severity="yellow", category="openrr", code="OPENRR_SAMPLER_OFF",
                title_zh="OpenRR sampler=0（打包路径退化）",
                title_en="OpenRR sampler=0 active",
                detail_zh="请确认是否存在 pack 耗时升高或未启用 latest OpenRR 采样器优化。",
                detail_en="Sampler fast path is disabled (sampler=0).",
                evidence=lf.name,
            ))
        if ("exceeded" in low and "vram" in low) or "out of memory" in low or "vk_error_out_of_device_memory" in low:
            had_issue = True
            findings.append(TriageFinding(
                severity="red", category="openrr", code="OPENRR_VRAM_PRESSURE",
                title_zh="OpenRR 日志出现显存超限/分配失败",
                title_en="OpenRR VRAM budget exceeded or OOM reported",
                detail_zh="请适当降低游戏内纹理解析池（Texture Pool）或关闭非必要高显存选项。",
                detail_en="Reduce in-game texture pool size or RT resolution scale to free VRAM.",
                evidence=lf.name,
            ))

        pack_times = [float(m.group(1)) for m in PACK_MS_RE.finditer(text)]
        if pack_times and max(pack_times) > 1.5:
            had_issue = True
            findings.append(TriageFinding(
                severity="yellow", category="openrr", code="OPENRR_SLOW_PACK",
                title_zh=f"OpenRR pack 耗时偏高（峰值 {max(pack_times):.2f} ms）",
                title_en=f"OpenRR high pack latency (peak {max(pack_times):.2f} ms)",
                detail_zh="可能未命中 FP8 / direct_output 优化，建议升级 OpenRR-ASI 至最新构建。",
                detail_en="Pack latency exceeded 1.5 ms; check latest OpenRR build and FP8/direct path.",
                evidence=lf.name,
            ))

        if not had_issue and ("openrr" in low or "fp8" in low or "wmma" in low or "fmt=" in low):
            findings.append(TriageFinding(
                severity="green", category="openrr", code="OPENRR_HEALTHY",
                title_zh="OpenRR 光线重建日志未见异常",
                title_en="OpenRR Ray Reconstruction log healthy",
                detail_zh="未发现错误、direct_output=0、sampler=0、爆显存或异常 pack 耗时。",
                detail_en="No errors, copy fallback, VRAM exhaustion, or slow pack stalls detected.",
                evidence=lf.name,
            ))
    return findings


def _analyze_vulkan_and_remix(files: list[Path], already_flagged_ballot: bool) -> list[TriageFinding]:
    findings: list[TriageFinding] = []
    val_logs = [f for f in files if "vk_validation" in f.name.lower() and f.suffix.lower() in (".log", ".txt")]
    remix_logs = [f for f in files if f.name.lower() in ("remix-dxvk.log", "d3d9.log", "dxvk_remix.log")]
    audit_files = [f for f in files if "redrt_audit" in f.name.lower() and f.suffix.lower() == ".jsonl"]

    if val_logs:
        # Analyze newest non-empty validation log only so historical captures don't mask clean runs.
        for vf in sorted(val_logs, key=lambda p: p.stat().st_mtime, reverse=True):
            text = _read_text_limited(vf, 6 * 1024 * 1024)
            if not text.strip():
                continue

            error_vuid_counts: dict[str, int] = {}
            samples: dict[str, str] = {}
            critical_error_vuids: set[str] = set()
            generic_error_lines: list[str] = []

            for line in text.splitlines():
                stripped = line.strip()
                low = stripped.lower()
                is_warning_or_info = (
                    "validation performance warning" in low
                    or "validation warning" in low
                    or low.startswith("warning:")
                    or low.startswith("info:")
                )
                is_error_line = (not is_warning_or_info) and (
                    "validation error" in low or "error:" in low or "sync-hazard-write-after" in low or "sync-hazard-read-after" in low
                )
                matches = list(VUID_RE.finditer(stripped))
                if matches:
                    for m in matches:
                        v = m.group(1)
                        if is_error_line or not is_warning_or_info:
                            error_vuid_counts[v] = error_vuid_counts.get(v, 0) + 1
                            samples.setdefault(v, stripped[:160])
                            if (
                                any(tok in v for tok in ("00877", "00895", "ImageUsage", "Layout", "SYNC-HAZARD", "pAttachments"))
                                or any(tok in low for tok in ("usage", "layout", "attachment", "hazard"))
                            ):
                                critical_error_vuids.add(v)
                elif "validation error" in low and not is_warning_or_info:
                    generic_error_lines.append(stripped[:160])

            if not error_vuid_counts and not generic_error_lines:
                findings.append(TriageFinding(
                    severity="green", category="vulkan_api", code="VK_VALIDATION_CLEAN",
                    title_zh="Vulkan Validation 校验通过（0 个 VUID 报错）",
                    title_en="Vulkan Validation passed (0 VUID errors)",
                    detail_zh="已运行规范校验且未抓到 ImageUsage / Layout / 同步冒险违规。",
                    detail_en="No ImageUsage, Layout, or synchronization validation VUIDs recorded.",
                    evidence=vf.name,
                ))
            elif error_vuid_counts:
                sev = "red" if critical_error_vuids else "yellow"
                top = sorted(error_vuid_counts.items(), key=lambda kv: (-kv[1], kv[0]))[:5]
                summary = ", ".join(f"{k}(x{n})" for k, n in top)
                findings.append(TriageFinding(
                    severity=sev, category="vulkan_api", code="VK_VALIDATION_VUID_ERRORS",
                    title_zh=f"Vulkan Validation 捕获 {len(error_vuid_counts)} 类 API/同步违规",
                    title_en=f"Vulkan Validation caught {len(error_vuid_counts)} unique VUID issues",
                    detail_zh="此类规范违规常导致 N 卡驱动自动兜底放行，但 A 卡直接发黑、丢远景或画面闪烁。",
                    detail_en="Spec violations often pass silently on NVIDIA drivers but cause black/missing geometry or flicker on AMD.",
                    evidence=summary,
                ))
            else:
                findings.append(TriageFinding(
                    severity="yellow", category="vulkan_api", code="VK_VALIDATION_ERRORS",
                    title_zh=f"Vulkan Validation 捕获 {len(generic_error_lines)} 条无 VUID 错误",
                    title_en=f"Vulkan Validation reported {len(generic_error_lines)} error lines without VUID",
                    detail_zh="检测到 Validation Error 行但未解析出标准 VUID 编号，请查看原始日志。",
                    detail_en="Validation Error entries were found without standard VUID identifiers.",
                    evidence="; ".join(generic_error_lines[:3]),
                ))
            break

    for rf in remix_logs:
        text = _read_text_limited(rf, 4 * 1024 * 1024)
        for line in text.splitlines():
            low = line.lower()
            if "subgroup size is 64" in low and "disabled" in low:
                findings.append(TriageFinding(
                    severity="red", category="wave32", code="REMIX_SPARSE_DISABLED_SG64",
                    title_zh="RTX Remix 稀疏光追因 subgroupSize=64 被静默禁用",
                    title_en="RTX Remix sparse rendering silently disabled due to subgroupSize=64",
                    detail_zh="请确保 RedRT Layer 已安装并匹配该 Remix 进程，以解锁 Compute Wave32。",
                    detail_en="Install/enable RedRT Layer profile so the compaction shader runs at Wave32.",
                    evidence=line.strip()[:180],
                ))
                break

    if audit_files and not already_flagged_ballot:
        unlocked = 0
        for af in audit_files:
            for line in _read_text_limited(af, 4 * 1024 * 1024).splitlines():
                if not line.strip():
                    continue
                try:
                    rec = json.loads(line)
                    if rec.get("has_ballot") and _safe_int(rec.get("applied_req_subgroup_size", 0)) == 0:
                        unlocked += 1
                except ValueError:
                    continue
        if unlocked > 0:
            findings.append(TriageFinding(
                severity="yellow", category="wave32", code="REDRT_AUDIT_UNLOCKED_BALLOT",
                title_zh=f"RedRT 审计记录中存在 {unlocked} 条未锁 Wave32 的 Ballot 着色器",
                title_en=f"RedRT audit recorded {unlocked} Ballot shaders without Wave32 control",
                detail_zh="若为 RTX Remix / Wave32 假设游戏，建议检查 RedRT Profile 是否生效。",
                detail_en="Verify whether a RedRT Wave32 profile should match this application.",
                evidence=f"count={unlocked}",
            ))
    return findings


def analyze_paths(paths: list[Path]) -> dict[str, Any]:
    files = _collect_files(paths)
    phys_is_amd = _detect_amd_physical_gpu(files)
    dx12_f, best_dx12 = _analyze_dx12_summaries(files, phys_is_amd)
    vk_f, flagged_ballot = _analyze_vk_summaries(files)
    opti_f = _analyze_optiscaler(files, dx12_f, best_dx12, phys_is_amd)
    openrr_f = _analyze_openrr(files)
    val_f = _analyze_vulkan_and_remix(files, flagged_ballot)

    findings = dx12_f + vk_f + opti_f + openrr_f + val_f
    overall = "unknown"
    for f in findings:
        if SEVERITY_ORDER[f.severity] > SEVERITY_ORDER[overall]:
            overall = f.severity
    return {
        "schema": 1,
        "status": overall,
        "files_scanned": len(files),
        "physical_gpu_amd": phys_is_amd,
        "findings": [asdict(f) for f in findings],
    }


def format_text(report: dict[str, Any], lang: str = "zh") -> str:
    status = report["status"].upper()
    icon_map = {"RED": "[RED]", "YELLOW": "[WARN]", "GREEN": "[OK]", "UNKNOWN": "[NONE]"}
    lines = [
        f"RedRT Triage Verdict: {icon_map.get(status, status)} ({status})  |  files={report['files_scanned']}",
        "=" * 72,
    ]
    findings = report["findings"]
    if not findings:
        lines.append("未找到 RT / OpenRR / Validation 诊断日志，无法判定。" if lang == "zh" else "No RT / OpenRR / Validation logs found.")
        return "\n".join(lines)
    for item in findings:
        sev = item["severity"].upper()
        title = item["title_zh"] if lang == "zh" else item["title_en"]
        detail = item["detail_zh"] if lang == "zh" else item["detail_en"]
        lines.append(f"[{sev}] ({item['code']}) {title}")
        lines.append(f"       {detail}")
        if item.get("evidence"):
            lines.append(f"       evidence: {item['evidence']}")
    return "\n".join(lines)


def _require_fixture(number: int, condition: bool, result: Any) -> None:
    if not condition:
        raise AssertionError(f"Fixture {number} failed: {result!r}")


def _run_self_tests() -> int:
    with tempfile.TemporaryDirectory(prefix="redrt_triage_test_") as td:
        base = Path(td)

        # Case 1: Avatar spoofed fallback -> RED
        c1 = base / "avatar_spoof"
        c1.mkdir()
        (c1 / "system.txt").write_text("0000 AMD Radeon RX 9070 XT [present]\n", encoding="utf-8")
        (c1 / "dx12_rt_summary_afop_1.json").write_text(json.dumps({
            "schema": 1, "api": "dx12", "process": "afop.exe", "adapter_vendor_id": "0x10DE",
            "adapter_name": "NVIDIA GeForce RTX 4090", "raytracing_tier": "1.1",
            "hooks_installed": True, "tlas_builds": 0, "blas_builds": 0,
            "dispatch_rays": 0, "rayquery_psos": 0,
        }), encoding="utf-8")
        r1 = analyze_paths([c1])
        _require_fixture(1, r1["status"] == "red" and any(x["code"] == "DX12_SPOOFED_SW_RT_FALLBACK" for x in r1["findings"]), r1)

        # Case 2: Avatar native DXR 1.1 with Dxgi=true in INI -> GREEN (no false Avatar conflict!)
        c2 = base / "avatar_native"
        c2.mkdir()
        (c2 / "dx12_rt_summary_afop_2.json").write_text(json.dumps({
            "schema": 1, "api": "dx12", "process": "afop.exe", "adapter_vendor_id": "0x1002",
            "adapter_name": "AMD Radeon RX 9070 XT", "raytracing_tier": "1.1",
            "hooks_installed": True, "tlas_builds": 140, "blas_builds": 20,
            "dispatch_rays": 0, "rayquery_psos": 23,
        }), encoding="utf-8")
        (c2 / "OptiScaler.ini").write_text("[Spoofing]\nDxgi=true\nStreamlineSpoofing=true\n", encoding="utf-8")
        r2 = analyze_paths([c2])
        _require_fixture(2, r2["status"] == "green" and any(x["code"] == "DX12_HW_RT_ACTIVE" for x in r2["findings"]), r2)

        # Case 3: MC RTX VUID-00877 -> RED
        c3 = base / "mc_vuid"
        c3.mkdir()
        (c3 / "vk_validation_javaw.log").write_text(
            "Validation Error: [ VUID-VkFramebufferCreateInfo-pAttachments-00877 ] missing COLOR_ATTACHMENT_BIT\n",
            encoding="utf-8",
        )
        r3 = analyze_paths([c3])
        _require_fixture(3, r3["status"] == "red" and any(x["code"] == "VK_VALIDATION_VUID_ERRORS" for x in r3["findings"]), r3)

        # Case 4: Portal RTX subgroupSize=64 -> RED
        c4 = base / "portal_sg64"
        c4.mkdir()
        (c4 / "remix-dxvk.log").write_text(
            "warn: [RTX Sparse Rendering] Device subgroup size is 64, but compact_active_pixels requires 32. Sparse rendering will be disabled.\n",
            encoding="utf-8",
        )
        r4 = analyze_paths([c4])
        _require_fixture(4, r4["status"] == "red" and any(x["code"] == "REMIX_SPARSE_DISABLED_SG64" for x in r4["findings"]), r4)

        # Case 5: Indiana Jones healthy VK + OpenRR -> GREEN
        c5 = base / "indy_ok"
        c5.mkdir()
        (c5 / "vk_rt_summary_TheGreatCircle_99.json").write_text(json.dumps({
            "schema": 1, "api": "vulkan", "process": "TheGreatCircle.exe",
            "subgroup_size": 32, "as_builds_total": 3000, "as_builds_tlas": 12,
            "rt_pipelines_created": 132, "trace_rays_calls": 132, "rayquery_compute_pipelines": 4,
            "unlocked_ballot_compute_pipelines": 0,
        }), encoding="utf-8")
        (c5 / "openrr-amd.log").write_text("[OpenRR] FP8 ACO active fmt=10 direct_output=1 sampler=1 pack=0.01ms\n", encoding="utf-8")
        r5 = analyze_paths([c5])
        _require_fixture(5, r5["status"] == "green" and any(x["code"] == "VK_HW_RT_ACTIVE" for x in r5["findings"]) and any(x["code"] == "OPENRR_HEALTHY" for x in r5["findings"]), r5)

        # Case 6: OpenRR degraded -> YELLOW
        c6 = base / "openrr_slow"
        c6.mkdir()
        (c6 / "openrr-amd.log").write_text("[OpenRR] fmt=67 direct_output=0 sampler=0 pack=2.35ms\n", encoding="utf-8")
        r6 = analyze_paths([c6])
        _require_fixture(6, r6["status"] == "yellow" and len(r6["findings"]) >= 3, r6)

        # Case 7: Hybrid AMD+NVIDIA GPU -> phys_is_amd is None (NOT DX12_SPOOFED_SW_RT_FALLBACK)
        c7 = base / "hybrid_gpu"
        c7.mkdir()
        (c7 / "system.txt").write_text(
            "CPU: AMD Ryzen 9 9950X\n\nGPU (registry):\n0000 AMD Radeon Graphics [present]\n0001 NVIDIA GeForce RTX 4070 [present]\n\nRAM:\n64 GB\n",
            encoding="utf-8",
        )
        (c7 / "dx12_rt_summary_game_1.json").write_text(json.dumps({
            "schema": 1, "api": "dx12", "process": "game.exe", "adapter_vendor_id": "0x10DE",
            "adapter_name": "NVIDIA GeForce RTX 4070", "raytracing_tier": "1.1",
            "hooks_installed": True, "tlas_builds": 0,
        }), encoding="utf-8")
        r7 = analyze_paths([c7])
        _require_fixture(7, r7["physical_gpu_amd"] is None and not any(x["code"] == "DX12_SPOOFED_SW_RT_FALLBACK" for x in r7["findings"]), r7)

        # Case 8: [not present] AMD card + AMD CPU + [present] NVIDIA card -> False
        c8 = base / "not_present_amd"
        c8.mkdir()
        (c8 / "system.txt").write_text(
            "CPU: AMD Ryzen 7 9800X3D\nGPU (registry):\n0000 AMD Radeon RX 7900 XTX [not present]\n0001 NVIDIA GeForce RTX 4080 [present]\nRAM:\n32 GB\n",
            encoding="utf-8",
        )
        r8 = analyze_paths([c8])
        _require_fixture(8, r8["physical_gpu_amd"] is False, r8)

        # Case 9: Head+tail log truncation preserves both top and bottom
        c9 = base / "head_tail"
        c9.mkdir()
        big_log = c9 / "OptiScaler.log"
        big_log.write_text("HEADER_START\n" + ("midline\n" * 300) + "[error] tail crash detected\n", encoding="utf-8")
        sliced = _read_text_limited(big_log, max_bytes=128)
        _require_fixture(9, "HEADER_START" in sliced and "tail crash detected" in sliced, sliced)

        # Case 10: OpenRR error log must NOT emit OPENRR_HEALTHY
        c10 = base / "openrr_err"
        c10.mkdir()
        (c10 / "openrr-amd.log").write_text("[OpenRR] fp8 backend initialization error\n", encoding="utf-8")
        r10 = analyze_paths([c10])
        _require_fixture(10, any(x["code"] == "OPENRR_LOG_ERRORS" for x in r10["findings"]) and not any(x["code"] == "OPENRR_HEALTHY" for x in r10["findings"]), r10)

        # Case 11: Multi-summary ranking selects active game summary over newer idle child
        c11 = base / "multi_summary"
        c11.mkdir()
        f_old = c11 / "dx12_rt_summary_afop_10.json"
        f_new = c11 / "dx12_rt_summary_launcher_20.json"
        f_old.write_text(json.dumps({
            "schema": 1, "api": "dx12", "process": "afop.exe", "adapter_vendor_id": "0x1002",
            "hooks_installed": True, "tlas_builds": 50, "rayquery_psos": 10,
        }), encoding="utf-8")
        f_new.write_text(json.dumps({
            "schema": 1, "api": "dx12", "process": "launcher.exe", "adapter_vendor_id": "0x1002",
            "hooks_installed": True, "tlas_builds": 0,
        }), encoding="utf-8")
        now = time.time()
        os.utime(f_old, (now - 10, now - 10))
        os.utime(f_new, (now, now))
        r11 = analyze_paths([c11])
        _require_fixture(11, r11["status"] == "green" and any(x["code"] == "DX12_HW_RT_ACTIVE" for x in r11["findings"]), r11)

        # Case 12: Corrupt zip returns exit code 2 without crashing
        bad_zip = base / "corrupt.zip"
        bad_zip.write_bytes(b"NOT_A_VALID_ZIP")
        rc_bad = main(["--zip", str(bad_zip)])
        _require_fixture(12, rc_bad == 2, rc_bad)

        # Case 13: Validation Warning-only log does NOT misreport VK_VALIDATION_VUID_ERRORS
        c13 = base / "val_warn_only"
        c13.mkdir()
        (c13 / "vk_validation_clean.log").write_text(
            "Validation Performance Warning: [ VUID-VkDevice-pNext-09999 ] suboptimal layout\n"
            "Validation Warning: [ VUID-VkImage-usage-00001 ] advisory note\n",
            encoding="utf-8",
        )
        r13 = analyze_paths([c13])
        _require_fixture(13, r13["status"] == "green" and any(x["code"] == "VK_VALIDATION_CLEAN" for x in r13["findings"]) and not any(x["code"] == "VK_VALIDATION_VUID_ERRORS" for x in r13["findings"]), r13)

        # Case 14: Real OpenRR space-delimited pack timing triggers OPENRR_SLOW_PACK
        c14 = base / "openrr_space_pack"
        c14.mkdir()
        (c14 / "openrr-amd.log").write_text(
            "[OpenRR] FP8 ACO active fmt=10 direct_output=1 sampler=1 ingest 0.08, network 5.81, pack 2.40\n",
            encoding="utf-8",
        )
        r14 = analyze_paths([c14])
        _require_fixture(14, r14["status"] == "yellow" and any(x["code"] == "OPENRR_SLOW_PACK" for x in r14["findings"]), r14)

        # Case 15: Healthy Vulkan RT + OptiScaler.ini Dxgi=auto (no DX12 telemetry) -> GREEN without false spoof warning
        c15 = base / "vk_opti_auto"
        c15.mkdir()
        (c15 / "vk_rt_summary_vkgame_1.json").write_text(json.dumps({
            "schema": 1, "api": "vulkan", "process": "vkgame.exe",
            "subgroup_size": 32, "as_builds_total": 100, "as_builds_tlas": 2,
            "rt_pipelines_created": 4, "trace_rays_calls": 10,
        }), encoding="utf-8")
        (c15 / "OptiScaler.ini").write_text("[Spoofing]\nDxgi=auto\nStreamlineSpoofing=true\n", encoding="utf-8")
        r15 = analyze_paths([c15])
        _require_fixture(15, r15["status"] == "green" and not any(x["code"] == "OPTISCALER_DXGI_SPOOF_ENABLED" for x in r15["findings"]), r15)

        # Case 16: DX12 TLAS + TLAS SRVs with 0 DispatchRays and 0 RayQuery PSOs -> DX12_AS_NO_TRACE (not DX12_HW_RT_ACTIVE)
        c16 = base / "dx12_srv_only"
        c16.mkdir()
        (c16 / "dx12_rt_summary_menu_1.json").write_text(json.dumps({
            "schema": 1, "api": "dx12", "process": "menu.exe", "adapter_vendor_id": "0x1002",
            "hooks_installed": True, "tlas_builds": 10, "tlas_srvs": 10,
            "dispatch_rays": 0, "rt_state_objects": 0, "rayquery_psos": 0,
        }), encoding="utf-8")
        r16 = analyze_paths([c16])
        _require_fixture(16, r16["status"] == "yellow" and any(x["code"] == "DX12_AS_NO_TRACE" for x in r16["findings"]) and not any(x["code"] == "DX12_HW_RT_ACTIVE" for x in r16["findings"]), r16)

        # Case 17: Zip-Slip leading-slash / UNC paths remain strictly inside dest_dir
        slip_zip = base / "slip.zip"
        with zipfile.ZipFile(slip_zip, "w") as zf:
            zf.writestr("/escape1.log", "test1")
            zf.writestr("//srv/share/escape2.log", "test2")
            zf.writestr("C:escape3.log", "test3")
        extract_dir = base / "slip_out"
        extract_dir.mkdir()
        _safe_extract_zip(slip_zip, extract_dir)
        extracted = [p for p in extract_dir.rglob("*") if p.is_file()]
        _require_fixture(17, len(extracted) == 3 and all(p.resolve().is_relative_to(extract_dir.resolve()) for p in extracted), extracted)

    print("REDRT_TRIAGE_SELFTEST_OK (17/17 fixtures passed)")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Analyze RedRT, OptiScaler, OpenRR, and Vulkan Validation logs.")
    parser.add_argument("--dir", action="append", default=[], help="Directory containing game or diagnostic logs (repeatable).")
    parser.add_argument("--zip", help="Path to a packed OptiScalerNR-logs-*.zip archive.")
    parser.add_argument("--lang", choices=("zh", "en"), default="zh", help="Output language.")
    parser.add_argument("--json", action="store_true", help="Emit JSON output.")
    parser.add_argument("--self-test", action="store_true", help="Run built-in fixture verification.")
    args = parser.parse_args(argv)

    if args.self_test:
        return _run_self_tests()

    scan_paths: list[Path] = [Path(d) for d in args.dir]
    if args.zip:
        zpath = Path(args.zip)
        if not zpath.is_file():
            print(f"Zip file not found: {zpath}", file=sys.stderr)
            return 2
        with tempfile.TemporaryDirectory(prefix="redrt_triage_zip_") as tmp:
            try:
                _safe_extract_zip(zpath, Path(tmp))
            except zipfile.BadZipFile as exc:
                print(f"Corrupt or invalid zip archive: {zpath} ({exc})", file=sys.stderr)
                return 2
            report = analyze_paths(scan_paths + [Path(tmp)])
    else:
        if not scan_paths:
            parser.print_help()
            return 2
        report = analyze_paths(scan_paths)

    if sys.platform == "win32" and not sys.stdout.isatty():
        sys.stdout.reconfigure(encoding="utf-8")
    if args.json:
        print(json.dumps(report, ensure_ascii=False, indent=2))
    else:
        print(format_text(report, lang=args.lang))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
