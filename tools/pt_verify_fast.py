#!/usr/bin/env python3
"""Fast, single-launch deterministic verification harness for GOAT H1 Path Tracing.

Slashes per-wave RTX 4090 verification wall-clock time to ~25-45 seconds while
collecting matched captures (PNGs + optional side-by-side contact sheets) and
exact per-frame GPU/CPU/pass/draw/pipeline-prep metrics.

Subcommands:
    run      Run a verification suite (`fast`, `astra`, `pbr`, `custom`) locally or over SSH.
    compare  Compare two runs (summary.json or run dirs) -> Markdown delta table + side-by-sides.
    parse    Parse an existing run.log (and optional frame_log) into structured JSON metrics.

Examples:
    python3 tools/pt_verify_fast.py run --suite fast --out /tmp/pt_verify/wave13
    python3 tools/pt_verify_fast.py run --suite fast --host 5900x.fabric --out /tmp/pt_verify/wave13
    python3 tools/pt_verify_fast.py run --suite astra --host 5900x.fabric --out /tmp/pt_verify/astra13
    python3 tools/pt_verify_fast.py compare /tmp/pt_verify/base /tmp/pt_verify/wave13 --out /tmp/pt_verify/diff
    python3 tools/pt_verify_fast.py parse /tmp/pt_verify/wave13/b40/run.log --frame-log /tmp/pt_verify/wave13/b40/frames.log
"""

from __future__ import annotations

import argparse
import base64
import datetime
import json
import math
import os
import re
import shlex
import shutil
import socket
import statistics
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable, Dict, Iterable, List, Optional, Sequence, Tuple

try:
    from PIL import Image, ImageDraw
    HAS_PIL = True
except ImportError:  # pragma: no cover - tested via monkeypatch
    Image = None  # type: ignore[assignment]
    ImageDraw = None  # type: ignore[assignment]
    HAS_PIL = False


# ---------- Engine constants (audited against port/linux/ C sources)

# port/linux/game/network_test.c: cues[32]; entries past 32 are silently dropped.
MAX_NETWORK_TEST_CUES = 32

# port/linux/src/d3d8_device.c: moments[64] for debug.screenshot_at.
MAX_SCREENSHOT_AT = 64

# Fixed simulation frame step (60 Hz) for deterministic captures & temporal history.
DEFAULT_FRAME_TIME = 1.0 / 60.0
DEFAULT_SIZE = "1920x1080"
DEFAULT_TIMEOUT_SECONDS = 90
PLAYTEST_PROCESS_NAME = "openh1"

# Default base environment for headless, muted, deterministic Mode 2 VisBuf PT runs.
BASE_HEADLESS_ENV: Dict[str, str] = {
    "SDL_VIDEODRIVER": "offscreen",
    "SDL_AUDIODRIVER": "dummy",
    "SDL_AUDIO_DRIVER": "dummy",
    "HALO_HIDDEN_WINDOW": "1",
    "HALO_NO_AUDIO": "1",
    "HALO_VOLUME": "0",
    "HALO_NO_CLIPBOARD": "1",
    "HALO_NET_ONLINE": "false",
    "HALO_UPDATE_AUTO": "false",
    "HALO_CRASH_ANSWER": "no",
    "HALO_NET_ADDRESS": "127.0.0.1",
    "HALO_NET_BROADCAST": "127.255.255.255",
    "HALO_NET_ALLOW_UPNP": "false",
    "HALO_NET_PUBLIC_LOBBY": "false",
    "HALO_DISPLAY_MODE": "windowed",
    "HALO_FULLSCREEN": "false",
    "HALO_RESOLUTION_SCALING": "native",
    "HALO_NO_VSYNC": "1",
    "HALO_MAX_FPS": "-1",
    "HALO_SKIP_CINEMATICS": "1",
    "HALO_HIDE_HUD": "1",
    "HALO_RANDOM_SEED": "1",
}

DEFAULT_PT_ENV: Dict[str, str] = {
    "HALO_GRAPHICS": "enhanced",
    "HALO_DYNAMIC_LIGHTS": "enhanced",
    "HALO_HDR": "on",
    "HALO_RAY_TRACED_LIGHTING": "1",
    "HALO_PT": "1",
    "HALO_PT_VISBUF": "1",
    "HALO_VULKAN_STATS": "1",
    "HALO_GPU_STATS": "1",
}


# ---------- Compiled log regexes (matched against real C host_logf/platform_log strings)

# port/linux/vulkan/xgpu_vulkan_stream.c:13327
RE_VULKAN_STATS = re.compile(
    r"vulkan:\s+(?P<frames>\d+)\s+frames:\s+"
    r"(?P<submissions>\d+)\s+submissions,\s+"
    r"(?P<passes>\d+)\s+passes,\s+"
    r"(?P<draws>\d+)\s+draws,\s+"
    r"(?P<clears>\d+)\s+clears\s+\((?P<clears_drawn>\d+)\s+drawn\)"
    r".*?"
    r"(?P<pipelines_made>\d+)\s+pipelines\s+made\s+\((?P<pipelines_ms>[\d.]+)\s+ms\)"
    r".*?"
    r"GPU\s+(?P<gpu_ms>[\d.]+)\s+ms\s+a\s+frame,\s+"
    r"(?P<frame_ms>[\d.]+)\s+ms\s+between\s+frames"
)

# port/linux/vulkan/xgpu_vulkan_stream.c:13345
RE_VULKAN_DEPTH_COPIES = re.compile(
    r"vulkan:\s+(?P<frames>\d+)\s+frames:\s+(?P<depth_copies>\d+)\s+depth\s+copies\s+for\s+the\s+draws\s+that\s+sample\s+it"
)

# port/linux/src/d3d8_device.c:11622 (debug.gpu_stats every 60 frames)
RE_D3D8_STATS = re.compile(
    r"frame\s+(?P<frame>\d+):\s+(?P<draws>\d+)\s+draws,\s+(?P<immediate>\d+)\s+immediate,\s+"
    r"(?P<clears>\d+)\s+clears,\s+(?P<target_changes>\d+)\s+target\s+changes"
)

# port/linux/vulkan/xgpu_vulkan_kernel_times.c:121
RE_KERNEL_SUMMARY = re.compile(
    r"vulkan:\s+kernel\s+times:\s+frames\s+(?P<first>\d+)\s+to\s+(?P<last>\d+)\s+"
    r"\((?P<timed_frames>\d+)\s+timed\),\s+"
    r"timed\s+(?P<timed_ms>[\d.]+)\s+ms\s+a\s+frame,\s+"
    r"span\s+(?P<span_ms>[\d.]+)\s+ms,\s+"
    r"between\s+submissions\s+(?P<between_ms>[\d.]+)\s+ms,\s+"
    r"measured\s+(?:(?P<measured_ms>[\d.]+)\s+ms\s+\((?P<timed_pct>[\d.]+)%\s+timed\)|none),\s+"
    r"(?P<timestamps>[\d.]+)\s+timestamps\s+a\s+frame"
)

# port/linux/vulkan/xgpu_vulkan_kernel_times.c:145
RE_KERNEL_LINE = re.compile(
    r"vulkan:\s+kernel\s+time:\s+(?P<ms>[\d.]+)\s+ms,\s+(?P<per_frame>[\d.]+)\s+a\s+frame,\s+(?P<label>.+?)\s*$"
)

# port/linux/vulkan/xgpu_vulkan_stream.c:13565 & 13570
RE_MAP_PREP = re.compile(
    r"vulkan:\s+map\s+preparation\s+made\s+(?P<made>\d+)\s+pipelines\s+"
    r"\((?P<total>\d+)\s+total\)"
    r"(?:\s+\(skipped\s+(?P<skipped>\d+)\s+non-PT\s+pipelines\))?"
)

# port/linux/vulkan/xgpu_vulkan_stream.c:2298,4196,4217,9362,9746,9954,13472
RE_PIPELINE_MISS = re.compile(
    r"vulkan:\s+pipeline\s+missed\s+map\s+preparation:\s*(?P<detail>.+?)\s*$"
)

# port/linux/vulkan/xgpu_vulkan.c:16316
RE_VULKAN_GPU = re.compile(
    r"vulkan:\s+GPU\s+\d+\s+of\s+\d+:\s+(?P<name>[^(\n]+?)\s*\("
)

# port/linux/game/benchmark.c:602
RE_BENCHMARK_LINE = re.compile(
    r"benchmark:\s+(?P<frames>\d+)\s+frames,\s+(?P<fps>[\d.]+)\s+fps\s+average,\s+"
    r"(?P<low1>[\d.]+)\s+fps\s+1%\s+low,\s+p95\s+(?P<p95>[\d.]+)\s+ms,\s+"
    r"p99\s+(?P<p99>[\d.]+)\s+ms,\s+GPU\s+(?P<gpu>[\d.]+)\s+ms,\s+"
    r"game\s+(?P<game>[\d.]+)\s+ms"
)

# port/linux/src/report.c:3356-3360
RE_REPORT_GAME_CPU = re.compile(r"Game\s+thread\s+\(CPU[^)]*\):\s+(?P<ms>[\d.]+)\s+ms\s+a\s+frame")
RE_REPORT_RENDER_CPU = re.compile(r"Render\s+thread\s+\(CPU\):\s+(?P<ms>[\d.]+)\s+ms\s+a\s+frame")
RE_REPORT_GPU = re.compile(r"GPU\s+\(as\s+PresentMon's\s+GPUBusy\):\s+(?P<ms>[\d.]+)\s+ms\s+a\s+frame")

# Map transition cues in logs (to separate ui.map pre-load misses from gameplay misses)
RE_DEMO_PLAYING = re.compile(r"demos:\s+playing\s+\S+\s+\((?P<map>[^,)]+),")
RE_NETWORK_TEST_MAP = re.compile(r"network\s+test:\s+(?:campaign|local|host):(?P<map>[^\s|]+)")
RE_UI_MAP_HINT = re.compile(r"(?:\bui\.map\b|levels\\ui\\ui|\bmain\s+menu\s+loaded\b|\bloading\s+ui\b)", re.IGNORECASE)
RE_GENERIC_MAP_LOAD = re.compile(
    r"(?:loading\s+map|opening\s+map|loaded\s+map|map_name)\s*[:=]\s*(?P<map>[^\s,;]+)",
    re.IGNORECASE,
)

# Error patterns in host/game logs (strict: avoids false positives on normal warnings/info)
ERROR_PATTERNS: Tuple[Tuple[str, re.Pattern[str]], ...] = (
    ("host_fatal", re.compile(r"(?:^|\s)fatal:\s+", re.IGNORECASE)),
    ("host_error", re.compile(r"halo-host:\s+error:\s+")),
    ("vk_error", re.compile(r"\bVK_ERROR_[A-Z0-9_]+\b")),
    ("vk_validation", re.compile(r"(?:\bVUID-[A-Za-z0-9_-]+\b|validation\s+error)", re.IGNORECASE)),
    ("gpu_hang", re.compile(r"the\s+GPU\s+has\s+not\s+passed\s+serial")),
    ("render_broken", re.compile(r"(?:pictures\s+from\s+here\s+on\s+are\s+wrong|the\s+backend\s+cannot\s+draw)")),
    ("crash_signal", re.compile(r"(?:guest\s+abort:|\bSIGSEGV\b|\bSIGABRT\b|\bSIGBUS\b|Segmentation\s+fault)")),
    ("assertion", re.compile(r"(?:assertion\s+failed|Assertion\s+`.+'\s+failed)", re.IGNORECASE)),
    ("demo_error", re.compile(r"(?:parted\s+from\s+the\s+recording|recorded\s+by\s+another\s+build|is\s+not\s+a\s+demo|damaged\s+header)")),
    ("map_missing", re.compile(r"map\s+missing:")),
)

# Benign lines that should never be flagged as errors even if a pattern overlaps
BENIGN_ERROR_EXCLUSIONS: Tuple[re.Pattern[str], ...] = (
    re.compile(r"SDL_CreateWindow\s+with\s+Vulkan\s+failed.*the\s+frames\s+are\s+drawn\s+and\s+not\s+shown"),
    re.compile(r"warning:\s+vulkan:\s+pipeline\s+missed\s+map\s+preparation"),
)


# ---------- Statistics helpers

def percentile(values: Sequence[float], fraction: float) -> Optional[float]:
    """Linearly interpolated percentile matching tools/bench.py (fraction in [0, 1])."""
    if not values:
        return None
    if not 0.0 <= fraction <= 1.0:
        raise ValueError(f"fraction must be in [0, 1], got {fraction}")
    ordered = sorted(float(v) for v in values)
    pos = fraction * (len(ordered) - 1)
    lo = int(math.floor(pos))
    hi = min(lo + 1, len(ordered) - 1)
    return ordered[lo] + (ordered[hi] - ordered[lo]) * (pos - lo)


def summarize_series(values: Sequence[float]) -> Optional[Dict[str, Any]]:
    """Return count, mean, median (p50), p95, p99, min, max for a numeric series."""
    clean = [float(v) for v in values if v is not None and math.isfinite(float(v))]
    if not clean:
        return None
    ordered = sorted(clean)
    return {
        "count": len(ordered),
        "mean": round(sum(ordered) / len(ordered), 4),
        "median": round(percentile(ordered, 0.50), 4),  # type: ignore[arg-type]
        "p95": round(percentile(ordered, 0.95), 4),     # type: ignore[arg-type]
        "p99": round(percentile(ordered, 0.99), 4),     # type: ignore[arg-type]
        "min": round(ordered[0], 4),
        "max": round(ordered[-1], 4),
    }


def _weighted_mean(pairs: Sequence[Tuple[float, float]]) -> Optional[float]:
    total_w = sum(w for _, w in pairs if w > 0)
    if total_w <= 0:
        return None
    return sum(v * w for v, w in pairs if w > 0) / total_w


# ---------- Parsers: HALO_FRAME_LOG and run.log

def parse_frame_log(text: str, warmup_seconds: float = 0.0) -> Dict[str, Any]:
    """Parse debug.frame_log (HALO_FRAME_LOG) into per-frame GPU, RENDER, GAME CPU, and frame metrics.

    Supports both format 3 (7 cols) and format 4 (8 cols):
        seconds frame_us gpu_us render_us waited_us cpu_us [paced_us [generated]]
    """
    frame_ms: List[float] = []
    gpu_ms: List[float] = []
    render_ms: List[float] = []
    waited_ms: List[float] = []
    game_cpu_ms: List[float] = []
    generated = 0
    total_rows = 0

    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        fields = line.split()
        if len(fields) < 6:
            continue
        try:
            sec = float(fields[0])
            f_us = int(fields[1])
            g_us = int(fields[2])
            r_us = int(fields[3])
            w_us = int(fields[4])
            c_us = int(fields[5])
            gen = int(fields[7]) if len(fields) >= 8 else 0
        except ValueError:
            continue
        total_rows += 1
        if sec < warmup_seconds:
            continue
        if f_us > 0:
            frame_ms.append(f_us / 1000.0)
        if g_us >= 0:
            gpu_ms.append(g_us / 1000.0)
        if r_us >= 0:
            render_ms.append(r_us / 1000.0)
        if w_us >= 0:
            waited_ms.append(w_us / 1000.0)
        if c_us >= 0:
            game_cpu_ms.append(c_us / 1000.0)
        generated += gen

    return {
        "total_rows": total_rows,
        "measured_frames": len(frame_ms),
        "warmup_seconds": warmup_seconds,
        "frame_ms": summarize_series(frame_ms),
        "gpu_ms": summarize_series(gpu_ms),
        "render_cpu_ms": summarize_series(render_ms),
        "game_cpu_ms": summarize_series(game_cpu_ms),
        "waited_ms": summarize_series(waited_ms),
        "generated_frames": generated,
    }


def _is_ui_map_name(name: Optional[str]) -> bool:
    if not name:
        return False
    low = name.strip().lower().replace("/", "\\")
    return low in ("ui", "ui.map", "levels\\ui\\ui", "maps\\ui.map") or low.endswith("\\ui.map") or low.endswith("\\ui")


def parse_run_log(
    text: str,
    frame_log_text: Optional[str] = None,
    warmup_seconds: float = 0.0,
) -> Dict[str, Any]:
    """Parse a GOAT H1 run.log (and optional HALO_FRAME_LOG) into structured JSON metrics.

    Extracts:
    - GPU ms (median, p95, mean) from frame_log > kernel_times > vulkan_stats > benchmark
    - RENDER CPU ms & GAME CPU ms (median, p95, mean) from frame_log / report / benchmark
    - Vulkan render passes/frame, draws/frame, clears/frame, clears_drawn/frame, submissions/frame
    - Map preparation pipelines made, total, skipped non-PT pipelines
    - Pipeline missed map preparation counts separated into ui.map / pre-load vs post-map-prep
    - Kernel time breakdown (when HALO_KERNEL_TIMES > 0)
    - Error detection (fatal/error/VK_ERROR/TDR/crash/demo divergence)
    """
    vulkan_intervals: List[Dict[str, Any]] = []
    depth_copy_intervals: List[Tuple[float, float]] = []
    d3d8_intervals: List[Dict[str, int]] = []
    kernel_summaries: List[Dict[str, Any]] = []
    map_preparations: List[Dict[str, Any]] = []
    raw_misses: List[Dict[str, Any]] = []
    errors: List[Dict[str, Any]] = []

    gpu_device: Optional[str] = None
    benchmark_gpu_ms: Optional[float] = None
    benchmark_game_cpu_ms: Optional[float] = None
    report_render_cpu_ms: Optional[float] = None
    report_game_cpu_ms: Optional[float] = None
    report_gpu_ms: Optional[float] = None

    current_map_hint: Optional[str] = None
    last_prep_index = -1

    for line_no, raw_line in enumerate(text.splitlines(), start=1):
        line = raw_line.rstrip("\r\n")
        if not line:
            continue

        # GPU device identification
        if gpu_device is None:
            m_gpu = RE_VULKAN_GPU.search(line)
            if m_gpu:
                gpu_device = m_gpu.group("name").strip()

        # Map transition tracking
        m_demo = RE_DEMO_PLAYING.search(line)
        if m_demo:
            current_map_hint = m_demo.group("map").strip()
        else:
            m_nt = RE_NETWORK_TEST_MAP.search(line)
            if m_nt:
                current_map_hint = m_nt.group("map").strip()
            else:
                m_gen = RE_GENERIC_MAP_LOAD.search(line)
                if m_gen:
                    current_map_hint = m_gen.group("map").strip()
                elif RE_UI_MAP_HINT.search(line):
                    current_map_hint = "ui.map"

        # HALO_VULKAN_STATS=1 600-frame summary
        m_vk = RE_VULKAN_STATS.search(line)
        if m_vk:
            frames = int(m_vk.group("frames"))
            if frames > 0:
                vulkan_intervals.append({
                    "line": line_no,
                    "frames": frames,
                    "submissions": int(m_vk.group("submissions")),
                    "passes": int(m_vk.group("passes")),
                    "draws": int(m_vk.group("draws")),
                    "clears": int(m_vk.group("clears")),
                    "clears_drawn": int(m_vk.group("clears_drawn")),
                    "pipelines_made": int(m_vk.group("pipelines_made")),
                    "pipelines_ms": float(m_vk.group("pipelines_ms")),
                    "gpu_ms": float(m_vk.group("gpu_ms")),
                    "frame_ms": float(m_vk.group("frame_ms")),
                    "submissions_per_frame": int(m_vk.group("submissions")) / frames,
                    "passes_per_frame": int(m_vk.group("passes")) / frames,
                    "draws_per_frame": int(m_vk.group("draws")) / frames,
                    "clears_per_frame": int(m_vk.group("clears")) / frames,
                    "clears_drawn_per_frame": int(m_vk.group("clears_drawn")) / frames,
                })
            continue

        # Depth copies line
        m_dc = RE_VULKAN_DEPTH_COPIES.search(line)
        if m_dc:
            dc_frames = int(m_dc.group("frames"))
            if dc_frames > 0:
                depth_copy_intervals.append((int(m_dc.group("depth_copies")) / dc_frames, float(dc_frames)))
            continue

        # D3D8 60-frame stats fallback
        m_d3d = RE_D3D8_STATS.search(line)
        if m_d3d:
            d3d8_intervals.append({
                "frame": int(m_d3d.group("frame")),
                "draws": int(m_d3d.group("draws")),
                "immediate": int(m_d3d.group("immediate")),
                "clears": int(m_d3d.group("clears")),
                "target_changes": int(m_d3d.group("target_changes")),
            })
            continue

        # HALO_KERNEL_TIMES summary & kernel lines
        m_ks = RE_KERNEL_SUMMARY.search(line)
        if m_ks:
            measured_raw = m_ks.group("measured_ms")
            pct_raw = m_ks.group("timed_pct")
            kernel_summaries.append({
                "line": line_no,
                "first_frame": int(m_ks.group("first")),
                "last_frame": int(m_ks.group("last")),
                "timed_frames": int(m_ks.group("timed_frames")),
                "timed_ms": float(m_ks.group("timed_ms")),
                "span_ms": float(m_ks.group("span_ms")),
                "between_ms": float(m_ks.group("between_ms")),
                "measured_ms": float(measured_raw) if measured_raw is not None else None,
                "timed_pct": float(pct_raw) if pct_raw is not None else None,
                "timestamps_per_frame": float(m_ks.group("timestamps")),
                "kernels": {},
            })
            continue

        m_kl = RE_KERNEL_LINE.search(line)
        if m_kl and kernel_summaries:
            label = m_kl.group("label").strip()
            ms = float(m_kl.group("ms"))
            per_frame = float(m_kl.group("per_frame"))
            prev = kernel_summaries[-1]["kernels"].get(label, (0.0, 0.0))
            kernel_summaries[-1]["kernels"][label] = (prev[0] + ms, prev[1] + per_frame)
            continue

        # Map preparation summary
        m_prep = RE_MAP_PREP.search(line)
        if m_prep:
            skipped_raw = m_prep.group("skipped")
            prep_entry = {
                "line": line_no,
                "made": int(m_prep.group("made")),
                "total": int(m_prep.group("total")),
                "skipped_non_pt": int(skipped_raw) if skipped_raw is not None else 0,
                "has_skipped_clause": skipped_raw is not None,
                "map_hint": current_map_hint,
                "is_ui_map": _is_ui_map_name(current_map_hint),
            }
            map_preparations.append(prep_entry)
            last_prep_index = len(map_preparations) - 1
            continue

        # Pipeline missed map preparation
        m_miss = RE_PIPELINE_MISS.search(line)
        if m_miss:
            raw_misses.append({
                "line": line_no,
                "detail": m_miss.group("detail").strip(),
                "prep_index": last_prep_index,
                "map_hint": current_map_hint,
            })
            continue

        # Benchmark / report CPU & GPU lines
        m_bench = RE_BENCHMARK_LINE.search(line)
        if m_bench:
            benchmark_gpu_ms = float(m_bench.group("gpu"))
            benchmark_game_cpu_ms = float(m_bench.group("game"))
        m_rc = RE_REPORT_RENDER_CPU.search(line)
        if m_rc:
            report_render_cpu_ms = float(m_rc.group("ms"))
        m_gc = RE_REPORT_GAME_CPU.search(line)
        if m_gc:
            report_game_cpu_ms = float(m_gc.group("ms"))
        m_rg = RE_REPORT_GPU.search(line)
        if m_rg:
            report_gpu_ms = float(m_rg.group("ms"))

        # Error detection
        if not any(exc.search(line) for exc in BENIGN_ERROR_EXCLUSIONS):
            for kind, pat in ERROR_PATTERNS:
                if pat.search(line):
                    errors.append({"line": line_no, "kind": kind, "text": line.strip()})
                    break

    # Classify ui.map pre-load map preparation vs gameplay map preparation.
    # If >=2 map preparations occurred and the first has no explicit gameplay map hint
    # and skipped_non_pt == 0 (typical ui.map boot before gameplay map loads), classify
    # prep 0 as ui.map pre-load.
    if len(map_preparations) >= 2:
        first = map_preparations[0]
        if not first["is_ui_map"] and not first["map_hint"] and first["skipped_non_pt"] == 0:
            first["is_ui_map"] = True

    # Identify first gameplay map prep (if any) and primary (last non-UI) gameplay map prep.
    gameplay_prep_indices = [i for i, p in enumerate(map_preparations) if not p["is_ui_map"]]
    first_gameplay_prep_idx = gameplay_prep_indices[0] if gameplay_prep_indices else None
    primary_prep = map_preparations[gameplay_prep_indices[-1]] if gameplay_prep_indices else (
        map_preparations[-1] if map_preparations else None
    )

    pre_load_misses: List[Dict[str, Any]] = []
    post_map_prep_misses: List[Dict[str, Any]] = []
    for miss in raw_misses:
        pidx = miss["prep_index"]
        if first_gameplay_prep_idx is None:
            pre_load_misses.append(miss)
        elif pidx < first_gameplay_prep_idx:
            pre_load_misses.append(miss)
        elif map_preparations[pidx]["is_ui_map"] or _is_ui_map_name(miss["map_hint"]):
            pre_load_misses.append(miss)
        else:
            post_map_prep_misses.append(miss)

    # Parse frame log if provided
    frame_metrics = parse_frame_log(frame_log_text, warmup_seconds=warmup_seconds) if frame_log_text else None

    # Kernel times aggregation
    kernel_measured_vals = [s["measured_ms"] for s in kernel_summaries if s["measured_ms"] is not None]
    kernel_timed_vals = [s["timed_ms"] for s in kernel_summaries]
    kernel_span_vals = [s["span_ms"] for s in kernel_summaries]
    kernel_breakdown: Dict[str, Dict[str, float]] = {}
    if kernel_summaries:
        all_labels = sorted({lbl for s in kernel_summaries for lbl in s["kernels"]})
        for lbl in all_labels:
            ms_vals = [s["kernels"].get(lbl, (0.0, 0.0))[0] for s in kernel_summaries]
            cnt_vals = [s["kernels"].get(lbl, (0.0, 0.0))[1] for s in kernel_summaries]
            kernel_breakdown[lbl] = {
                "median_ms": round(percentile(ms_vals, 0.50) or 0.0, 4),
                "p95_ms": round(percentile(ms_vals, 0.95) or 0.0, 4),
                "mean_ms": round(sum(ms_vals) / len(ms_vals), 4),
                "per_frame": round(sum(cnt_vals) / len(cnt_vals), 2),
            }

    # Resolve best GPU ms series (priority: frame_log > kernel_times > vulkan_stats > report/benchmark)
    gpu_ms_source = "none"
    gpu_stats: Optional[Dict[str, Any]] = None
    if frame_metrics and frame_metrics["gpu_ms"]:
        gpu_stats = frame_metrics["gpu_ms"]
        gpu_ms_source = "frame_log"
    elif kernel_measured_vals:
        gpu_stats = summarize_series(kernel_measured_vals)
        gpu_ms_source = "kernel_times_measured"
    elif kernel_timed_vals:
        gpu_stats = summarize_series(kernel_timed_vals)
        gpu_ms_source = "kernel_times_timed"
    elif vulkan_intervals:
        gpu_stats = summarize_series([iv["gpu_ms"] for iv in vulkan_intervals])
        gpu_ms_source = "vulkan_stats"
    elif report_gpu_ms is not None:
        gpu_stats = summarize_series([report_gpu_ms])
        gpu_ms_source = "report"
    elif benchmark_gpu_ms is not None:
        gpu_stats = summarize_series([benchmark_gpu_ms])
        gpu_ms_source = "benchmark"

    # Resolve RENDER CPU ms and GAME CPU ms
    render_cpu_stats: Optional[Dict[str, Any]] = None
    game_cpu_stats: Optional[Dict[str, Any]] = None
    if frame_metrics and frame_metrics["render_cpu_ms"]:
        render_cpu_stats = frame_metrics["render_cpu_ms"]
    elif report_render_cpu_ms is not None:
        render_cpu_stats = summarize_series([report_render_cpu_ms])

    if frame_metrics and frame_metrics["game_cpu_ms"]:
        game_cpu_stats = frame_metrics["game_cpu_ms"]
    elif report_game_cpu_ms is not None:
        game_cpu_stats = summarize_series([report_game_cpu_ms])
    elif benchmark_game_cpu_ms is not None:
        game_cpu_stats = summarize_series([benchmark_game_cpu_ms])

    # Passes / draws / clears / submissions per frame
    passes_per_frame: Optional[float] = None
    draws_per_frame: Optional[float] = None
    clears_per_frame: Optional[float] = None
    clears_drawn_per_frame: Optional[float] = None
    submissions_per_frame: Optional[float] = None
    depth_copies_per_frame: Optional[float] = None

    if vulkan_intervals:
        passes_per_frame = _weighted_mean([(iv["passes_per_frame"], iv["frames"]) for iv in vulkan_intervals])
        draws_per_frame = _weighted_mean([(iv["draws_per_frame"], iv["frames"]) for iv in vulkan_intervals])
        clears_per_frame = _weighted_mean([(iv["clears_per_frame"], iv["frames"]) for iv in vulkan_intervals])
        clears_drawn_per_frame = _weighted_mean([(iv["clears_drawn_per_frame"], iv["frames"]) for iv in vulkan_intervals])
        submissions_per_frame = _weighted_mean([(iv["submissions_per_frame"], iv["frames"]) for iv in vulkan_intervals])
    elif d3d8_intervals:
        draws_per_frame = sum(d["draws"] for d in d3d8_intervals) / len(d3d8_intervals)
        clears_per_frame = sum(d["clears"] for d in d3d8_intervals) / len(d3d8_intervals)

    if depth_copy_intervals:
        depth_copies_per_frame = _weighted_mean(depth_copy_intervals)

    def _r(val: Optional[float], digits: int = 3) -> Optional[float]:
        return round(val, digits) if val is not None else None

    return {
        "gpu_device": gpu_device,
        "gpu_ms_source": gpu_ms_source,
        "gpu_ms_median": _r(gpu_stats["median"]) if gpu_stats else None,
        "gpu_ms_p95": _r(gpu_stats["p95"]) if gpu_stats else None,
        "gpu_ms_mean": _r(gpu_stats["mean"]) if gpu_stats else None,
        "gpu_ms": gpu_stats,
        "render_cpu_ms_median": _r(render_cpu_stats["median"]) if render_cpu_stats else None,
        "render_cpu_ms_p95": _r(render_cpu_stats["p95"]) if render_cpu_stats else None,
        "render_cpu_ms_mean": _r(render_cpu_stats["mean"]) if render_cpu_stats else None,
        "render_cpu_ms": render_cpu_stats,
        "game_cpu_ms_median": _r(game_cpu_stats["median"]) if game_cpu_stats else None,
        "game_cpu_ms_p95": _r(game_cpu_stats["p95"]) if game_cpu_stats else None,
        "game_cpu_ms_mean": _r(game_cpu_stats["mean"]) if game_cpu_stats else None,
        "game_cpu_ms": game_cpu_stats,
        "frame_ms": frame_metrics["frame_ms"] if frame_metrics else None,
        "submissions_per_frame": _r(submissions_per_frame, 2),
        "passes_per_frame": _r(passes_per_frame, 2),
        "draws_per_frame": _r(draws_per_frame, 2),
        "clears_per_frame": _r(clears_per_frame, 2),
        "clears_drawn_per_frame": _r(clears_drawn_per_frame, 2),
        "depth_copies_per_frame": _r(depth_copies_per_frame, 2),
        "map_prep": {
            "pipelines_made": primary_prep["made"] if primary_prep else None,
            "pipelines_total": primary_prep["total"] if primary_prep else None,
            "pipelines_skipped_non_pt": primary_prep["skipped_non_pt"] if primary_prep else None,
            "preparations_count": len(map_preparations),
            "all_preparations": map_preparations,
        },
        "pipeline_misses": {
            "post_map_prep": len(post_map_prep_misses),
            "pre_load_ui_map": len(pre_load_misses),
            "total": len(raw_misses),
            "post_map_prep_details": [m["detail"] for m in post_map_prep_misses[:20]],
            "pre_load_details": [m["detail"] for m in pre_load_misses[:20]],
        },
        "kernel_times": {
            "summaries_count": len(kernel_summaries),
            "timed_ms": summarize_series(kernel_timed_vals),
            "measured_ms": summarize_series(kernel_measured_vals),
            "span_ms": summarize_series(kernel_span_vals),
            "top_kernels": dict(
                sorted(kernel_breakdown.items(), key=lambda kv: (-kv[1]["median_ms"], kv[0]))[:15]
            ),
        },
        "vulkan_stats_intervals": len(vulkan_intervals),
        "d3d8_stats_intervals": len(d3d8_intervals),
        "error_count": len(errors),
        "errors": errors,
    }


# ---------- Safety guard (live playtest check)

class PlaytestActiveError(RuntimeError):
    """Raised when `openh1` is actively running on the target host."""


def build_remote_bash_command(script: str) -> str:
    """Wrap a bash command cleanly for SSH even when remote login shell is fish.

    Avoids SSH heredocs and fish single-quote escaping quirks by using `bash -lc`
    with ASCII-only base64 payload when special characters are present.
    """
    if re.fullmatch(r"[A-Za-z0-9_./:= -]+", script):
        return f"bash -lc '{script}'"
    payload = base64.b64encode(script.encode("utf-8")).decode("ascii")
    return f"bash -lc 'echo {payload} | base64 -d | bash'"


def check_live_playtest(
    host: Optional[str] = None,
    runner: Callable[..., subprocess.CompletedProcess[str]] = subprocess.run,
) -> None:
    """Abort cleanly if `openh1` is currently running locally or on `--host`.

    Never collides with a live playtest on the GPU.
    """
    if host:
        cmd = ["ssh", "-o", "BatchMode=yes", host, build_remote_bash_command(f"pgrep -x {PLAYTEST_PROCESS_NAME}")]
    else:
        cmd = ["pgrep", "-x", PLAYTEST_PROCESS_NAME]

    result = runner(cmd, capture_output=True, text=True, check=False)
    if result.returncode == 0:
        pids = ", ".join(result.stdout.split()) or "unknown"
        where = f"remote host {host}" if host else "local machine"
        raise PlaytestActiveError(
            f"Refusing to run: live playtest detected on {where} "
            f"(`{PLAYTEST_PROCESS_NAME}` running, PID(s): {pids})."
        )
    if result.returncode == 1:
        # pgrep exit code 1 means no matching processes -> safe to proceed.
        return
    # Any other exit code (e.g. ssh exit 255, missing binary) is an execution error.
    where = f"remote host {host}" if host else "local machine"
    detail = (result.stderr or result.stdout or "").strip()
    raise RuntimeError(
        f"Failed to check for live `{PLAYTEST_PROCESS_NAME}` on {where} "
        f"(exit {result.returncode}): {detail}"
    )


# ---------- Suite & Launch Case Definitions

@dataclass
class ShotSpec:
    """One named screenshot captured during a single launch."""
    name: str
    at_seconds: float
    camera: Optional[Tuple[float, float, float, float, float, float]] = None  # x, y, z, yaw, pitch, fov
    bsp: Optional[int] = None
    description: str = ""


@dataclass
class LaunchCase:
    """A single engine launch producing 1..N matched PNG captures and telemetry."""
    name: str
    mode: str  # "campaign" | "local" | "demo"
    map_name: str
    shots: List[ShotSpec] = field(default_factory=list)
    cues: List[Tuple[float, str]] = field(default_factory=list)
    demo_path: Optional[str] = None
    demo_seek: Optional[str] = None       # "<at>,<by>" (single jump supported by demo.c)
    demo_stop: Optional[float] = None
    extra_env: Dict[str, str] = field(default_factory=dict)
    warmup_seconds: float = 0.0
    timeout_seconds: int = DEFAULT_TIMEOUT_SECONDS
    description: str = ""


def _camera_cue(camera: Tuple[float, float, float, float, float, float]) -> str:
    x, y, z, yaw, pitch, fov = camera
    return f'debug_camera_set "{x:g} {y:g} {z:g} {yaw:g} {pitch:g} 0 {fov:g}"'


def build_campaign_cues(
    shots: Sequence[ShotSpec],
    start_bsp: int = 0,
    keep_ai: bool = False,
    pre_cues: Sequence[Tuple[float, str]] = (),
) -> List[Tuple[float, str]]:
    """Build deterministic sorted cues for a single-launch multi-shot campaign run.

    Enforces network_test.c's 32-cue maximum so cues are never silently dropped.
    """
    cues: List[Tuple[float, str]] = [
        (0.5, "object_cannot_take_damage (players)"),
        (0.5, "show_hud 0"),
        (0.5, "cinematic_show_letterbox 0"),
    ]
    if not keep_ai:
        cues.append((1.0, "ai_erase_all"))
    cues.extend(pre_cues)

    current_bsp = start_bsp
    for shot in shots:
        if shot.bsp is not None and shot.bsp != current_bsp:
            switch_t = max(1.5, round(shot.at_seconds - 2.0, 3))
            cues.append((switch_t, f"switch_bsp {shot.bsp}"))
            current_bsp = shot.bsp
        if shot.camera is not None:
            cam_t = max(1.6, round(shot.at_seconds - 1.4, 3))
            cues.append((cam_t, _camera_cue(shot.camera)))

    cues.sort(key=lambda item: item[0])
    if len(cues) > MAX_NETWORK_TEST_CUES:
        raise ValueError(
            f"Launch requires {len(cues)} cues, exceeding engine limit of {MAX_NETWORK_TEST_CUES} "
            "(port/linux/game/network_test.c)"
        )
    return cues


def build_fast_suite(
    demo_dir: Optional[str] = None,
    cases_filter: Optional[Sequence[str]] = None,
) -> List[LaunchCase]:
    """Build the `--suite fast` preset: b40, b30, a10, bg (~25-45s total on RTX 4090).

    If `demo_dir` contains matching `.demo` files (for local runs), uses tight
    single-seek demo playback (`HALO_DEMO_SEEK` + `HALO_DEMO_STOP` + `HALO_SCREENSHOT_AT`).
    Otherwise runs deterministic headless campaign/local captures requiring only retail maps.
    """
    # Tight demo discovery if local demo_dir is passed
    discovered: Dict[str, str] = {}
    if demo_dir and Path(demo_dir).is_dir():
        for key, patterns in (
            ("b40", ("*b40*.demo",)),
            ("b30", ("*b30*.demo",)),
            ("a10", ("*a10*.demo",)),
            ("bg", ("*bloodgulch*.demo", "*bg*.demo")),
        ):
            for pat in patterns:
                matches = sorted(Path(demo_dir).glob(pat))
                if matches:
                    discovered[key] = str(matches[0])
                    break

    all_cases: List[LaunchCase] = []

    # 1. b40 (Assault on the Control Room — indoor/outdoor snow canyon + bridge lamps)
    if "b40" in discovered:
        all_cases.append(LaunchCase(
            name="b40",
            mode="demo",
            map_name="b40",
            demo_path=discovered["b40"],
            demo_seek="0,10",
            demo_stop=14.0,
            shots=[ShotSpec("b40_shot", 13.0, description="b40 demo tight seek")],
            warmup_seconds=10.5,
            description="b40 demo playback (tight seek)",
        ))
    else:
        b40_shots = [
            ShotSpec("b40_wall", 4.5, camera=(48.185, 21.738, 48.62, 268.9, 5.2, 70), bsp=3,
                     description="b40 BSP 3 lamp-lit bridge wall"),
            ShotSpec("b40_cliff", 7.5, camera=(35.542, -61.452, 0.186, 355.8, 45.7, 70), bsp=0,
                     description="b40 BSP 0 snowy canyon cliff"),
        ]
        all_cases.append(LaunchCase(
            name="b40",
            mode="campaign",
            map_name="b40",
            shots=b40_shots,
            cues=build_campaign_cues(b40_shots, start_bsp=0),
            warmup_seconds=2.5,
            description="b40 deterministic campaign (BSP 3 lamps + BSP 0 canyon)",
        ))

    # 2. b30 (The Silent Cartographer — sunlit beach + south entrance threshold)
    if "b30" in discovered:
        all_cases.append(LaunchCase(
            name="b30",
            mode="demo",
            map_name="b30",
            demo_path=discovered["b30"],
            demo_seek="0,40",
            demo_stop=44.0,
            shots=[ShotSpec("b30_shot", 43.0, description="b30 demo tight seek")],
            warmup_seconds=40.5,
            description="b30 demo playback (tight seek)",
        ))
    else:
        b30_shots = [
            ShotSpec("b30_beach", 4.5, camera=(-73.0, 16.0, 3.4, 260.0, -6.0, 70), bsp=0,
                     description="b30 sunlit beach & foliage"),
            ShotSpec("b30_gate_out", 7.0, camera=(31.0, -22.0, 9.62, 180.0, -2.0, 70), bsp=0,
                     description="b30 sunlit platform facing south doorway"),
        ]
        all_cases.append(LaunchCase(
            name="b30",
            mode="campaign",
            map_name="b30",
            shots=b30_shots,
            cues=build_campaign_cues(b30_shots, start_bsp=0),
            warmup_seconds=2.5,
            description="b30 deterministic campaign (beach + south gate)",
        ))

    # 3. a10 (The Pillar of Autumn — cryo bay interior + halogen emitters)
    if "a10" in discovered:
        all_cases.append(LaunchCase(
            name="a10",
            mode="demo",
            map_name="a10",
            demo_path=discovered["a10"],
            demo_seek="0,12",
            demo_stop=16.0,
            shots=[ShotSpec("a10_shot", 15.0, description="a10 demo tight seek")],
            warmup_seconds=12.5,
            description="a10 demo playback (tight seek)",
        ))
    else:
        a10_shots = [
            ShotSpec("a10_cryo", 4.5, camera=(-62.25, 1.2, 0.91, 15.0, -9.0, 70), bsp=0,
                     description="a10 cryo bay interior"),
            ShotSpec("a10_corridor", 7.5, camera=(-7.02, -2.9, 0.53, 180.0, -4.0, 70), bsp=1,
                     description="a10 ship corridor ceiling lamps"),
        ]
        all_cases.append(LaunchCase(
            name="a10",
            mode="campaign",
            map_name="a10",
            shots=a10_shots,
            cues=build_campaign_cues(a10_shots, start_bsp=0),
            warmup_seconds=2.5,
            description="a10 deterministic campaign (cryo bay + corridor)",
        ))

    # 4. bg (Blood Gulch — outdoor canyon, bases, sky & foliage)
    if "bg" in discovered:
        all_cases.append(LaunchCase(
            name="bg",
            mode="demo",
            map_name="bloodgulch",
            demo_path=discovered["bg"],
            demo_seek="0,10",
            demo_stop=14.0,
            shots=[ShotSpec("bg_shot", 13.0, description="bloodgulch demo tight seek")],
            warmup_seconds=10.5,
            description="Blood Gulch demo playback (tight seek)",
        ))
    else:
        bg_shots = [
            ShotSpec("bg_canyon", 4.5, camera=(68.0, -118.0, 4.5, 145.0, -5.0, 70), bsp=0,
                     description="Blood Gulch red base & canyon overview"),
        ]
        all_cases.append(LaunchCase(
            name="bg",
            mode="local",
            map_name="bloodgulch",
            shots=bg_shots,
            cues=build_campaign_cues(bg_shots, start_bsp=0),
            extra_env={"HALO_BOTS": "0", "HALO_NETWORK_TEST_START": "2"},
            warmup_seconds=2.0,
            description="Blood Gulch deterministic local capture",
        ))

    if cases_filter:
        wanted = {c.strip().lower() for c in cases_filter if c.strip()}
        all_cases = [c for c in all_cases if c.name.lower() in wanted]
        if not all_cases:
            raise ValueError(f"No cases matched --cases={','.join(cases_filter)} in suite 'fast'")
    return all_cases


def build_astra_suite(
    include_mrp_ab: bool = True,
    cases_filter: Optional[Sequence[str]] = None,
) -> List[LaunchCase]:
    """Build the `--suite astra` preset for visual & optical sign-off.

    Coalesces multiple close-up shots per map into single launches using
    `debug_camera_set` + `debug_object_place` in headless `SDL_VIDEODRIVER=offscreen`:
    - `b30_astra`: Pelican R6 troop bay (10 bay rects), Pilot visor close-up,
      Marine sunlit skin SSS, and backlit palm/shrub foliage (reference finite-area sampling).
    - `b30_pelican_mrp`: Exact matched Pelican bay shot with `HALO_PT_AREA_MRP=1` (Karis MRP A/B).
    - `a10_crewman`: Cryo bay Crewman skin SSS close-up under indoor halogen lamps.
    """
    b30_pre_cues = [
        # Place a Pelican on the sunlit b30 landing beach with clear sightlines for bay & cockpit shots
        (1.2, 'debug_object_place "vehicles\\pelican\\pelican -63.0 34.0 1.4 20"'),
        # Place a Marine & Pilot right beside/inside the landing zone for deterministic skin/visor close-ups
        (1.3, 'debug_object_place "characters\\marine\\marine -59.5 34.5 1.2 195"'),
    ]
    b30_shots = [
        ShotSpec(
            "pelican_bay_ref",
            4.5,
            camera=(-66.2, 32.8, 2.35, 20.0, -4.0, 62),
            bsp=0,
            description="Pelican R6 troop bay interior (10 finite-area rect emitters, reference)",
        ),
        ShotSpec(
            "pilot_visor",
            7.0,
            camera=(-59.6, 35.3, 2.85, 200.0, -8.0, 52),
            bsp=0,
            description="Pelican cockpit & Pilot smoked visor close-up",
        ),
        ShotSpec(
            "marine_skin",
            9.5,
            camera=(-58.6, 34.2, 2.35, 162.0, -5.0, 48),
            bsp=0,
            description="Marine sunlit face/hands skin SSS close-up",
        ),
        ShotSpec(
            "foliage_backlit",
            12.0,
            camera=(-73.0, 16.0, 3.4, 260.0, -4.0, 65),
            bsp=0,
            description="b30 backlit palm fronds & coastal shrubs (PBR_SURF_FOLIAGE_THIN)",
        ),
    ]

    cases: List[LaunchCase] = [
        LaunchCase(
            name="b30_astra",
            mode="campaign",
            map_name="b30",
            shots=b30_shots,
            cues=build_campaign_cues(b30_shots, start_bsp=0, keep_ai=True, pre_cues=b30_pre_cues),
            extra_env={"HALO_PT_AREA_MRP": "0"},
            warmup_seconds=2.5,
            description="Astra b30 single-launch: Pelican bay (ref) + Pilot visor + Marine skin + backlit foliage",
        ),
    ]

    if include_mrp_ab:
        mrp_shots = [
            ShotSpec(
                "pelican_bay_mrp",
                4.5,
                camera=(-66.2, 32.8, 2.35, 20.0, -4.0, 62),
                bsp=0,
                description="Pelican R6 troop bay interior (Karis MRP GGX comparison, HALO_PT_AREA_MRP=1)",
            ),
        ]
        cases.append(LaunchCase(
            name="b30_pelican_mrp",
            mode="campaign",
            map_name="b30",
            shots=mrp_shots,
            cues=build_campaign_cues(mrp_shots, start_bsp=0, keep_ai=True, pre_cues=b30_pre_cues),
            extra_env={"HALO_PT_AREA_MRP": "1"},
            warmup_seconds=2.5,
            description="Astra Pelican bay Karis MRP A/B comparison (HALO_PT_AREA_MRP=1)",
        ))

    # a10 Crewman skin close-up (verified coordinates from tools/lt2_classic_drift.py's a10_obj_crew)
    a10_shots = [
        ShotSpec(
            "crewman_skin",
            13.0,
            camera=(-55.6, 0.2, 0.62, -5.0, -10.0, 55),
            bsp=0,
            description="a10 cryo bay Crewman close-up under indoor halogen lamps (skin SSS)",
        ),
    ]
    a10_cues = [
        (0.5, "object_cannot_take_damage (players)"),
        (0.5, "show_hud 0"),
        (0.5, "cinematic_show_letterbox 0"),
        (12.2, _camera_cue((-55.6, 0.2, 0.62, -5.0, -10.0, 55))),
        (12.8, "game_speed 0.05"),
        (13.1, "game_speed 1"),
    ]
    cases.append(LaunchCase(
        name="a10_crewman",
        mode="campaign",
        map_name="a10",
        shots=a10_shots,
        cues=a10_cues,
        warmup_seconds=10.5,
        description="Astra a10 cryo bay Crewman skin SSS close-up",
    ))

    if cases_filter:
        wanted = {c.strip().lower() for c in cases_filter if c.strip()}
        cases = [c for c in cases if c.name.lower() in wanted]
        if not cases:
            raise ValueError(f"No cases matched --cases={','.join(cases_filter)} in suite 'astra'")
    return cases


def build_pbr_suite(
    cases_filter: Optional[Sequence[str]] = None,
) -> List[LaunchCase]:
    """Build the `--suite pbr` preset for Schema v2 PBR automation, Marine R7 & Pelican Trial A A/B.

    Covers all major Halo CE biomes & hero fixes using verified cameras from tools/pt_cameras.json:
    - `pbr_a10`: UNSC painted bulkheads, `alpha test` cutout vents, oxide steel & scuffed cryo deck
    - `pbr_b30`: Armored Marine side profile (R7 helmet/wear) & Pelican underside upward view (Trial A)
    - `pbr_c40`: Control Room inlaid glass mirrors & Forerunner vertical alloy panels
    - `pbr_c20`: Library copper alloy walls & platform
    - `pbr_chillout`: Covenant violet enamel panels, patterned floor & polished alloy strips
    - `pbr_prisoner`: Engraved Forerunner metal plate floor & oxide catwalk

    Defaults to HALO_PT_MATERIAL_MODE=2; pass `--env HALO_PT_MATERIAL_MODE=0` for exact A/B baseline.
    """
    pbr_env = {"HALO_PT_MATERIAL_MODE": "2"}
    mp_env = {"HALO_BOTS": "0", "HALO_NETWORK_TEST_START": "2", "HALO_PT_MATERIAL_MODE": "2"}

    a10_shots = [
        ShotSpec("a10_panels", 4.5, camera=(-55.0, -1.5, 0.85, 0.0, -8.0, 78.0), bsp=0,
                 description="a10/2 UNSC painted panels, vent alpha-test cutouts & tech rack"),
        ShotSpec("a10_cryo", 7.0, camera=(-55.0, 2.5, 0.65, 155.0, -10.0, 74.0), bsp=0,
                 description="a10/4 cryo bay scuffed deck & painted detail strips"),
    ]
    b30_pre_cues = [
        (1.2, 'debug_object_place "vehicles\\pelican\\pelican -63.0 34.0 3.2 20"'),
        (1.3, 'debug_object_place "characters\\marine_armored\\marine_armored -59.5 34.5 1.2 195"'),
    ]
    b30_shots = [
        ShotSpec("b30_marine_r7", 4.5, camera=(-59.1, 35.4, 2.35, -105.0, -5.0, 48.0), bsp=0,
                 description="b30 armored Marine side profile (R7 35-deg helmet & plate edge wear)"),
        ShotSpec("b30_pelican_belly", 7.0, camera=(-64.5, 32.0, 1.35, 35.0, 28.0, 62.0), bsp=0,
                 description="b30 Pelican underside upward angle (Trial A groove darkening check)"),
    ]
    c40_shots = [
        ShotSpec("c40_mirror", 4.5, camera=(362.7, -712.7, 74.6, 90.0, -8.0, 74.0), bsp=0,
                 description="c40/1 Control Room inlaid glass mirror & Forerunner borders"),
        ShotSpec("c40_panels", 7.0, camera=(362.7, -712.7, 74.6, 220.0, 35.0, 74.0), bsp=0,
                 description="c40/2 Control Room vertical Forerunner alloy panels"),
    ]
    c20_shots = [
        ShotSpec("c20_copper", 4.5, camera=(-85.45316, -17.47648, -3.56056, -165.67606, -10.20397, 73.0), bsp=0,
                 description="c20/2 Library copper alloy wall & platform"),
        ShotSpec("c20_shaft", 7.0, camera=(-5.86922, -29.30414, 37.4236, -146.30993, 81.79327, 73.0), bsp=0,
                 description="c20/5 Library shaft & copper trim"),
    ]
    chillout_shots = [
        ShotSpec("chillout_panel", 4.5, camera=(-0.6, -3.8, 0.7, 46.0, -8.0, 78.0), bsp=0,
                 description="chillout/1 Covenant violet enamel curved panel & strips"),
        ShotSpec("chillout_floor", 7.0, camera=(-3.6, 6.3, 0.7, 179.0, -4.0, 74.0), bsp=0,
                 description="chillout/5 Covenant patterned floor & polished alloy strips"),
    ]
    prisoner_shots = [
        ShotSpec("prisoner_floor", 4.5, camera=(7.6, -2.6, 0.32, 132.0, -6.0, 75.0), bsp=0,
                 description="prisoner/1 engraved Forerunner metal plate floor"),
        ShotSpec("prisoner_catwalk", 7.0, camera=(7.3, 4.8, 3.92, -90.0, -12.0, 76.0), bsp=0,
                 description="prisoner/3 oxide catwalk & Forerunner flat pillars"),
    ]

    cases: List[LaunchCase] = [
        LaunchCase(
            name="pbr_a10", mode="campaign", map_name="a10", shots=a10_shots,
            cues=build_campaign_cues(a10_shots, start_bsp=0), extra_env=dict(pbr_env),
            warmup_seconds=2.5, description="PBR a10 UNSC panels, alpha-test vents & cryo deck",
        ),
        LaunchCase(
            name="pbr_b30", mode="campaign", map_name="b30", shots=b30_shots,
            cues=build_campaign_cues(b30_shots, start_bsp=0, keep_ai=True, pre_cues=b30_pre_cues),
            extra_env=dict(pbr_env), warmup_seconds=2.5,
            description="PBR b30 Marine R7 side profile & Pelican underside Trial A",
        ),
        LaunchCase(
            name="pbr_c40", mode="campaign", map_name="c40", shots=c40_shots,
            cues=build_campaign_cues(c40_shots, start_bsp=0), extra_env=dict(pbr_env),
            warmup_seconds=2.5, description="PBR c40 Control Room mirrors & Forerunner panels",
        ),
        LaunchCase(
            name="pbr_c20", mode="campaign", map_name="c20", shots=c20_shots,
            cues=build_campaign_cues(c20_shots, start_bsp=0), extra_env=dict(pbr_env),
            warmup_seconds=2.5, description="PBR c20 Library copper walls & platform",
        ),
        LaunchCase(
            name="pbr_chillout", mode="local", map_name="chillout", shots=chillout_shots,
            cues=build_campaign_cues(chillout_shots, start_bsp=0), extra_env=dict(mp_env),
            warmup_seconds=2.0, description="PBR Chill Out Covenant enamel & alloy strips",
        ),
        LaunchCase(
            name="pbr_prisoner", mode="local", map_name="prisoner", shots=prisoner_shots,
            cues=build_campaign_cues(prisoner_shots, start_bsp=0), extra_env=dict(mp_env),
            warmup_seconds=2.0, description="PBR Prisoner metal plate floor & oxide catwalk",
        ),
    ]

    if cases_filter:
        wanted = {c.strip().lower() for c in cases_filter if c.strip()}
        cases = [c for c in cases if c.name.lower() in wanted]
        if not cases:
            raise ValueError(f"No cases matched --cases={','.join(cases_filter)} in suite 'pbr'")
    return cases


def build_custom_suite(args: argparse.Namespace) -> List[LaunchCase]:
    """Build a custom single-launch or JSON-configured suite."""
    if args.config:
        raw = json.loads(Path(args.config).read_text(encoding="utf-8"))
        items = raw if isinstance(raw, list) else raw.get("cases", [])
        cases: List[LaunchCase] = []
        for idx, item in enumerate(items):
            shots = [
                ShotSpec(
                    name=s["name"],
                    at_seconds=float(s["at_seconds"]),
                    camera=tuple(s["camera"]) if s.get("camera") else None,
                    bsp=s.get("bsp"),
                    description=s.get("description", ""),
                )
                for s in item.get("shots", [])
            ]
            cues = [(float(t), str(cmd)) for t, cmd in item.get("cues", [])]
            if not cues and item.get("mode", "campaign") in ("campaign", "local") and shots:
                cues = build_campaign_cues(shots, start_bsp=int(item.get("start_bsp", 0)))
            cases.append(LaunchCase(
                name=item.get("name", f"custom_{idx}"),
                mode=item.get("mode", "demo" if item.get("demo_path") else "campaign"),
                map_name=item.get("map_name", "b30"),
                shots=shots,
                cues=cues,
                demo_path=item.get("demo_path"),
                demo_seek=item.get("demo_seek"),
                demo_stop=float(item["demo_stop"]) if item.get("demo_stop") is not None else None,
                extra_env={str(k): str(v) for k, v in item.get("extra_env", {}).items()},
                warmup_seconds=float(item.get("warmup_seconds", 0.0)),
                timeout_seconds=int(item.get("timeout_seconds", DEFAULT_TIMEOUT_SECONDS)),
                description=item.get("description", ""),
            ))
        return cases

    if args.demo:
        shot_times = [float(x) for x in args.shots.split(",") if x.strip()] if args.shots else [5.0]
        shots = [ShotSpec(f"shot_{i}", t) for i, t in enumerate(shot_times)]
        return [LaunchCase(
            name=Path(args.demo).stem,
            mode="demo",
            map_name=args.map or Path(args.demo).stem,
            demo_path=args.demo,
            demo_seek=args.seek,
            demo_stop=args.stop,
            shots=shots,
            warmup_seconds=args.warmup,
            timeout_seconds=args.timeout,
            description=f"Custom demo {args.demo}",
        )]

    map_name = args.map or "b30"
    shot_times = [float(x) for x in args.shots.split(",") if x.strip()] if args.shots else [4.5]
    shots = [ShotSpec(f"{map_name}_shot_{i}", t) for i, t in enumerate(shot_times)]
    cues: List[Tuple[float, str]] = []
    if args.cues:
        for entry in args.cues.split("|"):
            entry = entry.strip()
            if not entry:
                continue
            sec_str, _, cmd_str = entry.partition(" ")
            cues.append((float(sec_str), cmd_str.strip()))
    else:
        cues = build_campaign_cues(shots)
    return [LaunchCase(
        name=map_name,
        mode="local" if map_name == "bloodgulch" else "campaign",
        map_name=map_name,
        shots=shots,
        cues=cues,
        warmup_seconds=args.warmup,
        timeout_seconds=args.timeout,
        description=f"Custom capture on {map_name}",
    )]


# ---------- Environment construction for a launch

def _free_local_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def build_launch_env(
    case: LaunchCase,
    *,
    shot_dir: str,
    frame_log_path: str,
    size: str = DEFAULT_SIZE,
    frame_time: Optional[float] = DEFAULT_FRAME_TIME,
    kernel_times: int = 0,
    extra_env: Optional[Dict[str, str]] = None,
    port: Optional[int] = None,
) -> Dict[str, str]:
    """Assemble the exact verified HALO_* environment variables for one launch."""
    env: Dict[str, str] = {}
    env.update(BASE_HEADLESS_ENV)
    env.update(DEFAULT_PT_ENV)
    env["HALO_WINDOW_SIZE"] = size
    env["HALO_SCREENSHOT_DIR"] = shot_dir
    env["HALO_FRAME_LOG"] = frame_log_path
    env["HALO_EXIT_AFTER"] = str(case.timeout_seconds)
    if port is not None:
        env["HALO_NET_PORT"] = str(port)
    if frame_time is not None and frame_time > 0:
        env["HALO_FRAME_TIME"] = f"{frame_time:.10f}"
    if kernel_times > 0:
        env["HALO_KERNEL_TIMES"] = str(kernel_times)

    if case.mode == "demo":
        if not case.demo_path:
            raise ValueError(f"Case {case.name}: demo mode requires demo_path")
        env["HALO_DEMO_PLAY"] = case.demo_path
        env["HALO_DEMO_QUIT"] = "1"
        if case.demo_seek:
            env["HALO_DEMO_SEEK"] = case.demo_seek
        if case.demo_stop is not None and case.demo_stop > 0:
            env["HALO_DEMO_STOP"] = f"{case.demo_stop:g}"
    elif case.mode == "campaign":
        env["HALO_NETWORK_TEST"] = f"campaign:levels\\{case.map_name}\\{case.map_name}"
        env["HALO_NETWORK_TEST_START"] = "2"
    elif case.mode == "local":
        env["HALO_NETWORK_TEST"] = f"local:{case.map_name}:slayer"
        env["HALO_NETWORK_TEST_START"] = "2"
    else:
        raise ValueError(f"Unknown case mode: {case.mode}")

    if case.cues:
        if len(case.cues) > MAX_NETWORK_TEST_CUES:
            raise ValueError(
                f"Case {case.name} has {len(case.cues)} cues (engine max is {MAX_NETWORK_TEST_CUES})"
            )
        env["HALO_NETWORK_TEST_CUES"] = "|".join(f"{t:g} {cmd}" for t, cmd in case.cues)

    if case.shots:
        if len(case.shots) > MAX_SCREENSHOT_AT:
            raise ValueError(
                f"Case {case.name} has {len(case.shots)} shots (engine max is {MAX_SCREENSHOT_AT})"
            )
        moments = ",".join(f"{s.at_seconds:g}" for s in case.shots)
        env["HALO_SCREENSHOT_AT"] = f"{moments},quit"

    env.update(case.extra_env)
    if extra_env:
        env.update(extra_env)
    return env


# ---------- Image utilities (optional Pillow, pure stdlib fallback)

def convert_bmp_to_png(bmp_path: Path, png_path: Path) -> Path:
    """Convert a BMP file to PNG using Pillow if available; otherwise keep/copy BMP."""
    png_path.parent.mkdir(parents=True, exist_ok=True)
    if HAS_PIL and Image is not None:
        with Image.open(bmp_path) as im:
            im.convert("RGB").save(png_path, format="PNG", compress_level=3)
        return png_path
    fallback = png_path.with_suffix(bmp_path.suffix)
    if bmp_path.resolve() != fallback.resolve():
        shutil.copy2(bmp_path, fallback)
    return fallback


def make_side_by_side_png(
    left_path: Path,
    right_path: Path,
    out_path: Path,
    left_label: str = "BEFORE",
    right_label: str = "AFTER",
    max_panel_width: int = 1280,
) -> Optional[Path]:
    """Create a labeled `BEFORE | AFTER` side-by-side PNG when Pillow is available."""
    if not HAS_PIL or Image is None or ImageDraw is None:
        return None
    if not left_path.is_file() or not right_path.is_file():
        return None
    with Image.open(left_path) as im_l, Image.open(right_path) as im_r:
        left = im_l.convert("RGB")
        right = im_r.convert("RGB")
        target_w = min(max_panel_width, max(left.width, right.width))
        left_h = max(1, round(left.height * target_w / left.width))
        right_h = max(1, round(right.height * target_w / right.width))
        panel_h = max(left_h, right_h)
        if left.size != (target_w, left_h):
            left = left.resize((target_w, left_h), Image.Resampling.LANCZOS)
        if right.size != (target_w, right_h):
            right = right.resize((target_w, right_h), Image.Resampling.LANCZOS)
        header_h = 30
        gap = 4
        canvas = Image.new("RGB", (target_w * 2 + gap, panel_h + header_h), color=(20, 22, 26))
        draw = ImageDraw.Draw(canvas)
        draw.rectangle([0, 0, target_w, header_h - 1], fill=(34, 38, 46))
        draw.rectangle([target_w + gap, 0, target_w * 2 + gap, header_h - 1], fill=(30, 46, 38))
        draw.text((10, 8), left_label, fill=(245, 245, 245))
        draw.text((target_w + gap + 10, 8), right_label, fill=(220, 255, 230))
        canvas.paste(left, (0, header_h))
        canvas.paste(right, (target_w + gap, header_h))
        out_path.parent.mkdir(parents=True, exist_ok=True)
        canvas.save(out_path, format="PNG", compress_level=3)
    return out_path


# ---------- Local & Remote Execution

def _default_local_binary() -> Path:
    root = Path(__file__).resolve().parent.parent
    for candidate in (
        root / "build" / "linux_x86_64" / "halo",
        root / "build" / "linux_arm64" / "halo",
        root / "build" / "macos" / "halo",
    ):
        if candidate.is_file():
            return candidate
    return root / "build" / "linux_x86_64" / "halo"


def _run_case_local(
    case: LaunchCase,
    *,
    binary: str,
    data_root: Optional[str],
    out_case_dir: Path,
    size: str,
    frame_time: Optional[float],
    kernel_times: int,
    extra_env: Dict[str, str],
) -> Dict[str, Any]:
    out_case_dir.mkdir(parents=True, exist_ok=True)
    raw_shots_dir = out_case_dir / "raw_shots"
    raw_shots_dir.mkdir(parents=True, exist_ok=True)
    frame_log_path = out_case_dir / "frames.log"
    run_log_path = out_case_dir / "run.log"

    env = os.environ.copy()
    launch_env = build_launch_env(
        case,
        shot_dir=str(raw_shots_dir),
        frame_log_path=str(frame_log_path),
        size=size,
        frame_time=frame_time,
        kernel_times=kernel_times,
        extra_env=extra_env,
        port=_free_local_port(),
    )
    if data_root:
        launch_env["HALO_DATA_ROOT"] = str(Path(data_root).expanduser().resolve())
    env.update(launch_env)

    t0 = time.monotonic()
    with run_log_path.open("w", encoding="utf-8", errors="replace") as log_file:
        proc = subprocess.run(
            [binary],
            env=env,
            stdout=log_file,
            stderr=subprocess.STDOUT,
            timeout=case.timeout_seconds + 30,
            check=False,
        )
    wall_s = round(time.monotonic() - t0, 3)

    # Convert BMPs -> named PNGs
    pngs: Dict[str, str] = {}
    for idx, shot in enumerate(case.shots):
        bmp = raw_shots_dir / f"at{idx}.bmp"
        if bmp.is_file():
            saved = convert_bmp_to_png(bmp, out_case_dir / f"{shot.name}.png")
            pngs[shot.name] = str(saved)

    log_text = run_log_path.read_text(encoding="utf-8", errors="replace")
    frame_text = frame_log_path.read_text(encoding="utf-8", errors="replace") if frame_log_path.is_file() else None
    metrics = parse_run_log(log_text, frame_log_text=frame_text, warmup_seconds=case.warmup_seconds)
    metrics.update({
        "case": case.name,
        "map": case.map_name,
        "mode": case.mode,
        "exit_code": proc.returncode,
        "wall_seconds": wall_s,
        "run_log": str(run_log_path),
        "frame_log": str(frame_log_path) if frame_log_path.is_file() else None,
        "pngs": pngs,
    })
    return metrics


def _build_remote_case_script(
    case: LaunchCase,
    *,
    remote_binary: str,
    remote_data_root: Optional[str],
    remote_work_dir: str,
    size: str,
    frame_time: Optional[float],
    kernel_times: int,
    extra_env: Dict[str, str],
) -> str:
    """Build a self-contained bash script to run one case remotely and convert BMP->PNG."""
    remote_shots = f"{remote_work_dir}/raw_shots"
    remote_out = f"{remote_work_dir}/out"
    remote_frames = f"{remote_out}/frames.log"
    remote_log = f"{remote_out}/run.log"

    launch_env = build_launch_env(
        case,
        shot_dir=remote_shots,
        frame_log_path=remote_frames,
        size=size,
        frame_time=frame_time,
        kernel_times=kernel_times,
        extra_env=extra_env,
    )
    if remote_data_root:
        launch_env["HALO_DATA_ROOT"] = remote_data_root

    lines = [
        "set -uo pipefail",
        f"mkdir -p {shlex.quote(remote_shots)} {shlex.quote(remote_out)}",
        "HALO_NET_PORT=$(python3 -c 'import socket; s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); s.bind((\"127.0.0.1\",0)); print(s.getsockname()[1])')",
        "export HALO_NET_PORT",
    ]
    for k, v in sorted(launch_env.items()):
        lines.append(f"export {k}={shlex.quote(v)}")
    lines.append(
        f"timeout {int(case.timeout_seconds + 20)} {shlex.quote(remote_binary)} "
        f"> {shlex.quote(remote_log)} 2>&1; rc=$?"
    )

    # Convert BMPs to PNGs on the remote host using Pillow if available, else copy BMPs
    shot_pairs = json.dumps([[i, s.name] for i, s in enumerate(case.shots)])
    py_convert = (
        "import json, shutil, sys; from pathlib import Path; "
        "raw=Path(sys.argv[1]); out=Path(sys.argv[2]); shots=json.loads(sys.argv[3]); "
        "pil=True\n"
        "try:\n from PIL import Image\nexcept ImportError:\n pil=False\n"
        "for idx, name in shots:\n"
        " bmp=raw/f'at{idx}.bmp'\n"
        " if not bmp.is_file(): continue\n"
        " if pil:\n"
        "  with Image.open(bmp) as im: im.convert('RGB').save(out/f'{name}.png', format='PNG', compress_level=3)\n"
        " else:\n"
        "  shutil.copy2(bmp, out/f'{name}.bmp')\n"
    )
    lines.append(
        f"python3 -c {shlex.quote(py_convert)} "
        f"{shlex.quote(remote_shots)} {shlex.quote(remote_out)} {shlex.quote(shot_pairs)}"
    )
    lines.append("exit $rc")
    return "\n".join(lines) + "\n"


def _run_case_remote(
    case: LaunchCase,
    *,
    host: str,
    remote_binary: str,
    remote_data_root: Optional[str],
    remote_root: str,
    out_case_dir: Path,
    size: str,
    frame_time: Optional[float],
    kernel_times: int,
    extra_env: Dict[str, str],
) -> Dict[str, Any]:
    out_case_dir.mkdir(parents=True, exist_ok=True)
    remote_work = f"{remote_root}/{case.name}"
    script = _build_remote_case_script(
        case,
        remote_binary=remote_binary,
        remote_data_root=remote_data_root,
        remote_work_dir=remote_work,
        size=size,
        frame_time=frame_time,
        kernel_times=kernel_times,
        extra_env=extra_env,
    )
    t0 = time.monotonic()
    proc = subprocess.run(
        ["ssh", "-o", "BatchMode=yes", host, build_remote_bash_command(script)],
        capture_output=True,
        text=True,
        timeout=case.timeout_seconds + 60,
        check=False,
    )
    wall_s = round(time.monotonic() - t0, 3)

    # Fetch outputs via scp (no heredocs, fish-safe!)
    scp_cmd = ["scp", "-q", "-r", "-o", "BatchMode=yes", f"{host}:{remote_work}/out/.", str(out_case_dir)]
    scp_res = subprocess.run(scp_cmd, capture_output=True, text=True, check=False)
    if scp_res.returncode != 0:
        raise RuntimeError(f"scp from {host}:{remote_work}/out failed: {scp_res.stderr.strip()}")

    # Clean up remote scratch folder
    subprocess.run(
        ["ssh", "-o", "BatchMode=yes", host, build_remote_bash_command(f"rm -rf {shlex.quote(remote_work)}")],
        capture_output=True,
        text=True,
        check=False,
    )

    # Convert any leftover BMPs locally if remote lacked Pillow
    pngs: Dict[str, str] = {}
    for shot in case.shots:
        png = out_case_dir / f"{shot.name}.png"
        bmp = out_case_dir / f"{shot.name}.bmp"
        if png.is_file():
            pngs[shot.name] = str(png)
        elif bmp.is_file():
            saved = convert_bmp_to_png(bmp, png)
            pngs[shot.name] = str(saved)

    run_log_path = out_case_dir / "run.log"
    frame_log_path = out_case_dir / "frames.log"
    log_text = run_log_path.read_text(encoding="utf-8", errors="replace") if run_log_path.is_file() else ""
    frame_text = frame_log_path.read_text(encoding="utf-8", errors="replace") if frame_log_path.is_file() else None

    metrics = parse_run_log(log_text, frame_log_text=frame_text, warmup_seconds=case.warmup_seconds)
    metrics.update({
        "case": case.name,
        "map": case.map_name,
        "mode": case.mode,
        "exit_code": proc.returncode,
        "wall_seconds": wall_s,
        "run_log": str(run_log_path) if run_log_path.is_file() else None,
        "frame_log": str(frame_log_path) if frame_log_path.is_file() else None,
        "pngs": pngs,
    })
    return metrics


# ---------- Suite summary aggregation

def aggregate_suite_results(
    suite: str,
    case_results: Sequence[Dict[str, Any]],
    *,
    host: Optional[str],
    size: str,
    wall_seconds: float,
    extra_pngs: Optional[Dict[str, str]] = None,
) -> Dict[str, Any]:
    """Combine per-case metrics into a top-level summary.json structure."""
    def _collect(key: str) -> List[float]:
        return [float(c[key]) for c in case_results if c.get(key) is not None]

    gpu_medians = _collect("gpu_ms_median")
    gpu_p95s = _collect("gpu_ms_p95")
    gpu_means = _collect("gpu_ms_mean")
    render_medians = _collect("render_cpu_ms_median")
    render_p95s = _collect("render_cpu_ms_p95")
    game_medians = _collect("game_cpu_ms_median")
    game_p95s = _collect("game_cpu_ms_p95")
    passes = _collect("passes_per_frame")
    draws = _collect("draws_per_frame")
    clears = _collect("clears_per_frame")

    prep_made = [c["map_prep"]["pipelines_made"] for c in case_results if c["map_prep"]["pipelines_made"] is not None]
    prep_skipped = [
        c["map_prep"]["pipelines_skipped_non_pt"]
        for c in case_results
        if c["map_prep"]["pipelines_skipped_non_pt"] is not None
    ]
    post_misses = sum(c["pipeline_misses"]["post_map_prep"] for c in case_results)
    pre_misses = sum(c["pipeline_misses"]["pre_load_ui_map"] for c in case_results)
    total_errors = sum(c["error_count"] for c in case_results)

    all_pngs: Dict[str, str] = {}
    for c in case_results:
        for shot_name, path in (c.get("pngs") or {}).items():
            all_pngs[shot_name] = path
    if extra_pngs:
        all_pngs.update(extra_pngs)

    gpu_device = next((c["gpu_device"] for c in case_results if c.get("gpu_device")), None)

    def _avg(vals: List[float], digits: int = 3) -> Optional[float]:
        return round(sum(vals) / len(vals), digits) if vals else None

    return {
        "schema_version": 1,
        "timestamp_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "suite": suite,
        "host": host or "local",
        "size": size,
        "gpu_device": gpu_device,
        "wall_seconds": round(wall_seconds, 3),
        "aggregate": {
            "gpu_ms_median": round(statistics.median(gpu_medians), 3) if gpu_medians else None,
            "gpu_ms_p95": round(max(gpu_p95s), 3) if gpu_p95s else None,
            "gpu_ms_mean": _avg(gpu_means, 3),
            "render_cpu_ms_median": round(statistics.median(render_medians), 3) if render_medians else None,
            "render_cpu_ms_p95": round(max(render_p95s), 3) if render_p95s else None,
            "game_cpu_ms_median": round(statistics.median(game_medians), 3) if game_medians else None,
            "game_cpu_ms_p95": round(max(game_p95s), 3) if game_p95s else None,
            "passes_per_frame": _avg(passes, 2),
            "draws_per_frame": _avg(draws, 2),
            "clears_per_frame": _avg(clears, 2),
            "map_prep_pipelines_made": sum(prep_made) if prep_made else None,
            "map_prep_pipelines_skipped_non_pt": sum(prep_skipped) if prep_skipped else None,
            "pipeline_misses_post_map_prep": post_misses,
            "pipeline_misses_pre_load_ui_map": pre_misses,
            "error_count": total_errors,
        },
        "pngs": all_pngs,
        "cases": list(case_results),
    }


# ---------- Comparison & Markdown delta table

def load_summary(path_or_dir: Path) -> Tuple[Dict[str, Any], Path]:
    """Load a summary.json (or a parse output JSON) from a file or directory."""
    p = path_or_dir.expanduser()
    if p.is_dir():
        summary_file = p / "summary.json"
        if not summary_file.is_file():
            raise FileNotFoundError(f"No summary.json found in {p}")
        return json.loads(summary_file.read_text(encoding="utf-8")), p
    if not p.is_file():
        raise FileNotFoundError(f"File not found: {p}")
    return json.loads(p.read_text(encoding="utf-8")), p.parent


def _extract_flat_metrics(doc: Dict[str, Any]) -> Dict[str, Optional[float]]:
    """Normalize either a suite summary.json or a single-log parse JSON into comparable scalars."""
    if "aggregate" in doc and isinstance(doc["aggregate"], dict):
        agg = doc["aggregate"]
        return {
            "gpu_ms_median": agg.get("gpu_ms_median"),
            "gpu_ms_p95": agg.get("gpu_ms_p95"),
            "gpu_ms_mean": agg.get("gpu_ms_mean"),
            "render_cpu_ms_median": agg.get("render_cpu_ms_median"),
            "game_cpu_ms_median": agg.get("game_cpu_ms_median"),
            "passes_per_frame": agg.get("passes_per_frame"),
            "draws_per_frame": agg.get("draws_per_frame"),
            "clears_per_frame": agg.get("clears_per_frame"),
            "map_prep_pipelines_made": agg.get("map_prep_pipelines_made"),
            "map_prep_pipelines_skipped_non_pt": agg.get("map_prep_pipelines_skipped_non_pt"),
            "pipeline_misses_post_map_prep": agg.get("pipeline_misses_post_map_prep"),
            "pipeline_misses_pre_load_ui_map": agg.get("pipeline_misses_pre_load_ui_map"),
            "error_count": agg.get("error_count"),
        }
    mp = doc.get("map_prep") or {}
    pm = doc.get("pipeline_misses") or {}
    return {
        "gpu_ms_median": doc.get("gpu_ms_median"),
        "gpu_ms_p95": doc.get("gpu_ms_p95"),
        "gpu_ms_mean": doc.get("gpu_ms_mean"),
        "render_cpu_ms_median": doc.get("render_cpu_ms_median"),
        "game_cpu_ms_median": doc.get("game_cpu_ms_median"),
        "passes_per_frame": doc.get("passes_per_frame"),
        "draws_per_frame": doc.get("draws_per_frame"),
        "clears_per_frame": doc.get("clears_per_frame"),
        "map_prep_pipelines_made": mp.get("pipelines_made"),
        "map_prep_pipelines_skipped_non_pt": mp.get("pipelines_skipped_non_pt"),
        "pipeline_misses_post_map_prep": pm.get("post_map_prep"),
        "pipeline_misses_pre_load_ui_map": pm.get("pre_load_ui_map"),
        "error_count": doc.get("error_count"),
    }


def _fmt_num(val: Optional[float], unit: str, digits: int) -> str:
    if val is None:
        return "N/A"
    if digits == 0:
        return f"{int(round(val))}{unit}"
    return f"{val:.{digits}f}{unit}"


def _fmt_delta(before: Optional[float], after: Optional[float], unit: str, digits: int) -> str:
    if before is None or after is None:
        return "N/A"
    diff = after - before
    pct = f" ({(diff / before) * 100.0:+.1f}%)" if abs(before) > 1e-9 else ""
    if digits == 0:
        return f"{int(round(diff)):+d}{unit}{pct}"
    return f"{diff:+.{digits}f}{unit}{pct}"


DELTA_ROWS: Tuple[Tuple[str, str, str, int], ...] = (
    ("GPU ms (median)", "gpu_ms_median", " ms", 3),
    ("GPU ms (p95)", "gpu_ms_p95", " ms", 3),
    ("GPU ms (mean)", "gpu_ms_mean", " ms", 3),
    ("RENDER CPU ms (median)", "render_cpu_ms_median", " ms", 3),
    ("GAME CPU ms (median)", "game_cpu_ms_median", " ms", 3),
    ("Render passes / frame", "passes_per_frame", "", 2),
    ("Draws / frame", "draws_per_frame", "", 1),
    ("Clears / frame", "clears_per_frame", "", 1),
    ("Map prep pipelines made", "map_prep_pipelines_made", "", 0),
    ("Map prep skipped (non-PT)", "map_prep_pipelines_skipped_non_pt", "", 0),
    ("Pipeline misses (post-prep)", "pipeline_misses_post_map_prep", "", 0),
    ("Pipeline misses (ui.map pre-load)", "pipeline_misses_pre_load_ui_map", "", 0),
    ("Errors", "error_count", "", 0),
)


def format_markdown_delta_table(
    baseline: Dict[str, Any],
    candidate: Dict[str, Any],
    label_a: str = "Baseline",
    label_b: str = "Candidate",
) -> str:
    """Render a crisp Markdown delta table comparing baseline vs candidate metrics."""
    a = _extract_flat_metrics(baseline)
    b = _extract_flat_metrics(candidate)

    lines = [
        f"| Metric | {label_a} | {label_b} | Delta |",
        "| --- | ---: | ---: | ---: |",
    ]
    for title, key, unit, digits in DELTA_ROWS:
        lines.append(
            f"| {title} | {_fmt_num(a.get(key), unit, digits)} | "
            f"{_fmt_num(b.get(key), unit, digits)} | "
            f"{_fmt_delta(a.get(key), b.get(key), unit, digits)} |"
        )

    # Per-case breakdown if both documents have matching cases
    a_cases = {c["case"]: c for c in baseline.get("cases", []) if "case" in c}
    b_cases = {c["case"]: c for c in candidate.get("cases", []) if "case" in c}
    shared = [name for name in a_cases if name in b_cases]
    if shared:
        lines.extend([
            "",
            "### Per-Case Breakdown",
            "",
            f"| Case | {label_a} GPU p50 / p95 | {label_b} GPU p50 / p95 | p50 Delta | Passes | Draws | Post-Prep Misses |",
            "| --- | ---: | ---: | ---: | ---: | ---: | ---: |",
        ])
        for name in shared:
            ca = _extract_flat_metrics(a_cases[name])
            cb = _extract_flat_metrics(b_cases[name])
            a_gpu = f"{_fmt_num(ca['gpu_ms_median'], '', 2)} / {_fmt_num(ca['gpu_ms_p95'], '', 2)} ms"
            b_gpu = f"{_fmt_num(cb['gpu_ms_median'], '', 2)} / {_fmt_num(cb['gpu_ms_p95'], '', 2)} ms"
            d_p50 = _fmt_delta(ca["gpu_ms_median"], cb["gpu_ms_median"], " ms", 2)
            p_txt = f"{_fmt_num(ca['passes_per_frame'], '', 1)} -> {_fmt_num(cb['passes_per_frame'], '', 1)}"
            d_txt = f"{_fmt_num(ca['draws_per_frame'], '', 0)} -> {_fmt_num(cb['draws_per_frame'], '', 0)}"
            m_txt = f"{_fmt_num(ca['pipeline_misses_post_map_prep'], '', 0)} -> {_fmt_num(cb['pipeline_misses_post_map_prep'], '', 0)}"
            lines.append(f"| `{name}` | {a_gpu} | {b_gpu} | {d_p50} | {p_txt} | {d_txt} | {m_txt} |")

    return "\n".join(lines) + "\n"


def _resolve_png_map(doc: Dict[str, Any], root_dir: Path) -> Dict[str, Path]:
    """Find shot_name -> PNG path from summary.json or fallback directory scan."""
    found: Dict[str, Path] = {}
    for name, raw_path in (doc.get("pngs") or {}).items():
        p = Path(raw_path)
        if not p.is_file():
            candidate = root_dir / p.name
            if candidate.is_file():
                p = candidate
        if p.is_file():
            found[name] = p
    for c in doc.get("cases", []):
        for name, raw_path in (c.get("pngs") or {}).items():
            if name in found:
                continue
            p = Path(raw_path)
            if not p.is_file():
                candidate = root_dir / c.get("case", "") / p.name
                if candidate.is_file():
                    p = candidate
            if p.is_file():
                found[name] = p
    if not found and root_dir.is_dir():
        for png in sorted(root_dir.rglob("*.png")):
            found.setdefault(png.stem, png)
    return found


def compare_runs(
    baseline_path: Path,
    candidate_path: Path,
    *,
    out_dir: Optional[Path] = None,
    label_a: str = "BEFORE",
    label_b: str = "AFTER",
) -> Tuple[str, List[Path]]:
    """Compare baseline vs candidate, returning (markdown_table, generated_side_by_side_pngs)."""
    base_doc, base_dir = load_summary(baseline_path)
    cand_doc, cand_dir = load_summary(candidate_path)
    md = format_markdown_delta_table(base_doc, cand_doc, label_a=label_a, label_b=label_b)

    generated: List[Path] = []
    if out_dir is not None:
        out_dir.mkdir(parents=True, exist_ok=True)
        (out_dir / "comparison.md").write_text(md, encoding="utf-8")
        a_flat = _extract_flat_metrics(base_doc)
        b_flat = _extract_flat_metrics(cand_doc)
        (out_dir / "comparison.json").write_text(
            json.dumps({"baseline": a_flat, "candidate": b_flat}, indent=2) + "\n",
            encoding="utf-8",
        )
        a_pngs = _resolve_png_map(base_doc, base_dir)
        b_pngs = _resolve_png_map(cand_doc, cand_dir)
        shared_shots = sorted(set(a_pngs) & set(b_pngs))
        if shared_shots and HAS_PIL:
            for shot in shared_shots:
                dest = out_dir / f"diff_{shot}.png"
                saved = make_side_by_side_png(
                    a_pngs[shot],
                    b_pngs[shot],
                    dest,
                    left_label=f"{label_a}: {shot}",
                    right_label=f"{label_b}: {shot}",
                )
                if saved is not None:
                    generated.append(saved)
    return md, generated


# ---------- CLI Handlers

def _parse_env_overrides(items: Sequence[str]) -> Dict[str, str]:
    out: Dict[str, str] = {}
    for item in items:
        if "=" not in item:
            raise ValueError(f"--env expects KEY=VALUE, got {item!r}")
        k, v = item.split("=", 1)
        out[k.strip()] = v
    return out


def cmd_run(args: argparse.Namespace) -> int:
    extra_env = _parse_env_overrides(args.env)
    cases_filter = [c for c in args.cases.split(",") if c.strip()] if args.cases else None

    if args.suite == "fast":
        cases = build_fast_suite(demo_dir=args.demo_dir, cases_filter=cases_filter)
    elif args.suite == "astra":
        cases = build_astra_suite(include_mrp_ab=not args.no_mrp, cases_filter=cases_filter)
    elif args.suite == "pbr":
        cases = build_pbr_suite(cases_filter=cases_filter)
    elif args.suite == "custom":
        cases = build_custom_suite(args)
    else:
        raise ValueError(f"Unknown suite: {args.suite}")

    frame_time = None if args.uncapped_sim else args.frame_time
    out_dir = Path(args.out).expanduser().resolve()

    if args.dry_run:
        plan = []
        for case in cases:
            env = build_launch_env(
                case,
                shot_dir=str(out_dir / case.name / "raw_shots"),
                frame_log_path=str(out_dir / case.name / "frames.log"),
                size=args.size,
                frame_time=frame_time,
                kernel_times=args.kernel_times,
                extra_env=extra_env,
            )
            plan.append({
                "case": case.name,
                "mode": case.mode,
                "map": case.map_name,
                "shots": [s.name for s in case.shots],
                "env": env,
            })
        print(json.dumps({"suite": args.suite, "host": args.host or "local", "plan": plan}, indent=2))
        return 0

    # Strict safety guard: NEVER collide with a live playtest!
    try:
        check_live_playtest(host=args.host)
    except PlaytestActiveError as exc:
        print(f"[pt_verify_fast] {exc}", file=sys.stderr)
        return 2

    out_dir.mkdir(parents=True, exist_ok=True)
    binary = args.binary or (str(_default_local_binary()) if not args.host else "~/goath1/build/linux_x86_64/halo")
    remote_root = f"/tmp/pt_verify_fast_{os.getpid()}_{int(time.time())}"

    suite_t0 = time.monotonic()
    case_results: List[Dict[str, Any]] = []
    for case in cases:
        print(f"[pt_verify_fast] running {case.name} ({case.description})...", file=sys.stderr, flush=True)
        if args.host:
            res = _run_case_remote(
                case,
                host=args.host,
                remote_binary=binary,
                remote_data_root=args.data_root,
                remote_root=remote_root,
                out_case_dir=out_dir / case.name,
                size=args.size,
                frame_time=frame_time,
                kernel_times=args.kernel_times,
                extra_env=extra_env,
            )
        else:
            res = _run_case_local(
                case,
                binary=binary,
                data_root=args.data_root,
                out_case_dir=out_dir / case.name,
                size=args.size,
                frame_time=frame_time,
                kernel_times=args.kernel_times,
                extra_env=extra_env,
            )
        case_results.append(res)

    # Auto-generate Pelican bay Ref vs MRP side-by-side contact sheet for Astra suite
    extra_pngs: Dict[str, str] = {}
    if args.suite == "astra" and HAS_PIL:
        png_index = {k: Path(v) for c in case_results for k, v in (c.get("pngs") or {}).items()}
        if "pelican_bay_ref" in png_index and "pelican_bay_mrp" in png_index:
            sbs = make_side_by_side_png(
                png_index["pelican_bay_ref"],
                png_index["pelican_bay_mrp"],
                out_dir / "pelican_bay_ref_vs_mrp.png",
                left_label="REF: Finite-Area ReSTIR (HALO_PT_AREA_MRP=0)",
                right_label="MRP: Karis GGX (HALO_PT_AREA_MRP=1)",
            )
            if sbs is not None:
                extra_pngs["pelican_bay_ref_vs_mrp"] = str(sbs)

    wall_total = time.monotonic() - suite_t0
    summary = aggregate_suite_results(
        args.suite,
        case_results,
        host=args.host,
        size=args.size,
        wall_seconds=wall_total,
        extra_pngs=extra_pngs,
    )
    summary_path = out_dir / "summary.json"
    summary_path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summary["aggregate"], indent=2))
    print(f"[pt_verify_fast] wrote {summary_path} in {wall_total:.1f}s", file=sys.stderr)
    return 0 if summary["aggregate"]["error_count"] == 0 else 1


def cmd_compare(args: argparse.Namespace) -> int:
    out_dir = Path(args.out).expanduser().resolve() if args.out else None
    md, generated = compare_runs(
        Path(args.baseline),
        Path(args.candidate),
        out_dir=out_dir,
        label_a=args.label_a,
        label_b=args.label_b,
    )
    print(md, end="")
    if out_dir is not None:
        if generated:
            print(f"\n[pt_verify_fast] wrote {len(generated)} side-by-side PNG(s) to {out_dir}", file=sys.stderr)
        elif not HAS_PIL:
            print(
                "[pt_verify_fast] Pillow not installed; skipped side-by-side PNG generation "
                "(Markdown & JSON written)",
                file=sys.stderr,
            )
    return 0


def cmd_parse(args: argparse.Namespace) -> int:
    log_path = Path(args.log).expanduser()
    log_text = log_path.read_text(encoding="utf-8", errors="replace")
    frame_text = None
    if args.frame_log:
        frame_text = Path(args.frame_log).expanduser().read_text(encoding="utf-8", errors="replace")
    metrics = parse_run_log(log_text, frame_log_text=frame_text, warmup_seconds=args.warmup)
    if args.out:
        out_p = Path(args.out).expanduser()
        out_p.parent.mkdir(parents=True, exist_ok=True)
        out_p.write_text(json.dumps(metrics, indent=2) + "\n", encoding="utf-8")
    if args.markdown:
        flat = _extract_flat_metrics(metrics)
        lines = ["| Metric | Value |", "| --- | ---: |"]
        for title, key, unit, digits in DELTA_ROWS:
            lines.append(f"| {title} | {_fmt_num(flat.get(key), unit, digits)} |")
        print("\n".join(lines))
    else:
        print(json.dumps(metrics, indent=2))
    return 0


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="pt_verify_fast.py",
        description="Fast single-launch deterministic PT verification harness (RTX 4090 / local).",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    # run
    p_run = sub.add_parser("run", help="Run a deterministic verification suite locally or over SSH.")
    p_run.add_argument("--suite", choices=("fast", "astra", "pbr", "custom"), default="fast",
                       help="Verification preset (default: fast)")
    p_run.add_argument("--out", required=True, help="Output directory for summary.json, logs, and PNGs")
    p_run.add_argument("--host", default=None, help="Optional remote SSH host (e.g. 5900x.fabric; fish-safe)")
    p_run.add_argument("--binary", default=None, help="Path to halo binary (local or on --host)")
    p_run.add_argument("--data-root", default=None, help="Optional HALO_DATA_ROOT containing maps/")
    p_run.add_argument("--demo-dir", default=None, help="Optional local directory of .demo files for --suite fast")
    p_run.add_argument("--cases", default=None, help="Comma-separated subset of case names to run")
    p_run.add_argument("--size", default=DEFAULT_SIZE, help=f"Window/render size (default: {DEFAULT_SIZE})")
    p_run.add_argument("--frame-time", type=float, default=DEFAULT_FRAME_TIME,
                       help="Fixed HALO_FRAME_TIME seconds (default: 1/60)")
    p_run.add_argument("--uncapped-sim", action="store_true", help="Omit HALO_FRAME_TIME (real-time sim clock)")
    p_run.add_argument("--kernel-times", type=int, default=0,
                       help="Optional HALO_KERNEL_TIMES=N interval (0=off for unperturbed GPU ms)")
    p_run.add_argument("--no-mrp", action="store_true", help="For --suite astra: skip Karis MRP A/B launch")
    p_run.add_argument("--env", action="append", default=[], help="Extra KEY=VALUE env override (repeatable)")
    p_run.add_argument("--dry-run", action="store_true", help="Print planned launches and exit without touching GPU")
    # custom suite flags
    p_run.add_argument("--config", default=None, help="JSON suite file for --suite custom")
    p_run.add_argument("--map", default=None, help="Map name for --suite custom (e.g. b30, b40, a10, bloodgulch)")
    p_run.add_argument("--demo", default=None, help="Demo file path for --suite custom")
    p_run.add_argument("--seek", default=None, help="HALO_DEMO_SEEK '<at>,<by>' for --suite custom")
    p_run.add_argument("--stop", type=float, default=None, help="HALO_DEMO_STOP seconds for --suite custom")
    p_run.add_argument("--shots", default=None, help="Comma-separated screenshot seconds for --suite custom")
    p_run.add_argument("--cues", default=None, help="HALO_NETWORK_TEST_CUES string for --suite custom")
    p_run.add_argument("--warmup", type=float, default=0.0, help="Warmup seconds excluded from frame_log stats")
    p_run.add_argument("--timeout", type=int, default=DEFAULT_TIMEOUT_SECONDS, help="Per-launch timeout seconds")
    p_run.set_defaults(func=cmd_run)

    # compare
    p_cmp = sub.add_parser("compare", help="Compare baseline vs candidate runs -> Markdown table + side-by-sides.")
    p_cmp.add_argument("baseline", help="Baseline run directory or summary.json")
    p_cmp.add_argument("candidate", help="Candidate run directory or summary.json")
    p_cmp.add_argument("--out", default=None, help="Output directory for comparison.md, comparison.json, and diff PNGs")
    p_cmp.add_argument("--label-a", default="BEFORE", help="Baseline column/image label (default: BEFORE)")
    p_cmp.add_argument("--label-b", default="AFTER", help="Candidate column/image label (default: AFTER)")
    p_cmp.set_defaults(func=cmd_compare)

    # parse
    p_parse = sub.add_parser("parse", help="Parse any existing run.log (+ optional frame_log) into JSON metrics.")
    p_parse.add_argument("log", help="Path to run.log / halo.log")
    p_parse.add_argument("--frame-log", default=None, help="Optional path to HALO_FRAME_LOG file")
    p_parse.add_argument("--warmup", type=float, default=0.0, help="Warmup seconds excluded from frame_log stats")
    p_parse.add_argument("--out", default=None, help="Optional output JSON file path")
    p_parse.add_argument("--markdown", action="store_true", help="Print a Markdown summary table instead of JSON")
    p_parse.set_defaults(func=cmd_parse)

    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    sys.exit(main())
