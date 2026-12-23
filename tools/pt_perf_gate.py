#!/usr/bin/env python3
"""Dual-GPU Path Tracing Performance & Invariant Regression Gate.

Supports:
  - Offline log check:
      python3 tools/pt_perf_gate.py --parse-log host.log --host 5900x --profile 4k_058 --map c40
  - Remote RTX 4090 (5900x, 4K render_scale=0.58 & 0.50, c40 + b30):
      python3 tools/pt_perf_gate.py --host 5900x
  - Remote AMD Radeon 8060S Strix Halo (omarchy, native 1920x1080, c40 + b30):
      python3 tools/pt_perf_gate.py --host omarchy
  - Local run:
      python3 tools/pt_perf_gate.py --local --host omarchy --profile 1080p_100 --map c40

Enforced safety & correctness invariants:
  1. Checks `pgrep -x openh1` before disturbing a remote or local host (refuses unless `--force`).
  2. Uses `$HOME/.cache/openh1-perf-gate/...` save root (never `/tmp` tmpfs).
  3. Always sets `HALO_DEMO_RECORD=false HALO_MAP_CACHE_MEGABYTES=0 SDL_VIDEO_DRIVER=offscreen`.
  4. Asserts SER `omm=on` (and zero `omm=off`) on RTX/SER hosts (`require_omm=true`) or whenever
     a SER pipeline is active in the log.
  5. Asserts `anyhit` invariants (`c40 == 0`, `b30 < 30000`) when `pt_stats` is present.
  6. Fails (non-zero exit) if total GPU frame time regresses beyond `+3%` or `+0.25 ms` (configurable).
"""

from __future__ import annotations

import argparse
import base64
from dataclasses import dataclass, field
import json
import math
from pathlib import Path
import re
import shlex
import statistics
import subprocess
import sys
from typing import Any, Callable

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_BASELINES = ROOT / "tools/pt_perf_baselines.json"

SUMMARY_RE = re.compile(
    r"vulkan: kernel times: frames (\d+) to (\d+) \((\d+) timed\), timed ([\d.]+) ms a frame, "
    r"span ([\d.]+) ms, between submissions ([\d.]+) ms, measured (?:([\d.]+) ms \(([\d.]+)% timed\)|none), "
    r"([\d.]+) timestamps a frame"
)
KERNEL_RE = re.compile(r"vulkan: kernel time: ([\d.]+) ms, ([\d.]+) a frame, (.+?)\s*$")
CAMERA_CUE_RE = re.compile(r"network\s+test:\s+cue\s+at\s+tick\s+\d+:\s+debug_camera_set\b")
SER_LINE_RE = re.compile(r"vulkan: lt2:.*SER pipeline active\b.*", re.IGNORECASE)
OMM_TOKEN_RE = re.compile(r"\bomm=(on|off)\b", re.IGNORECASE)
PT_STATS_ANYHIT_RE = re.compile(r"vulkan: pt_stats:.*\banyhit=(\d+)\s*\(glass=(\d+)\)")

# Steady-state filtering & PT-activity invariants (prevents menu/loading false passes).
DEFAULT_STEADY_FRAMES = 180
MIN_STEADY_FRAME_MS = 0.5
MIN_GAMEPLAY_TIMESTAMPS = 40.0
MIN_GAMEPLAY_TIMED_PCT = 80.0

TRACKED_KERNEL_BUCKETS: tuple[str, ...] = (
    "DLSS RR",
    "lt2_pt_ser_bounce.rgen",
    "lt2_pt_wf_di_*",
    "lt2_pt_wf_half_resolve.comp",
    "lt2_visbuf_shade",
    "lt2_pt_volume.comp",
    "lt2_reflect_water_*",
)

MANDATORY_ENV: dict[str, str] = {
    "SDL_VIDEODRIVER": "offscreen",
    "SDL_VIDEO_DRIVER": "offscreen",
    "SDL_AUDIODRIVER": "dummy",
    "SDL_AUDIO_DRIVER": "dummy",
    "HALO_HIDDEN_WINDOW": "1",
    "HALO_NO_AUDIO": "1",
    "HALO_VOLUME": "0",
    "HALO_NO_CLIPBOARD": "1",
    "HALO_NET_ONLINE": "false",
    "HALO_UPDATE_AUTO": "false",
    "HALO_UPDATE_ANSWER": "no",
    "HALO_SERVER_AUTO_UPDATE": "false",
    "HALO_CRASH_ANSWER": "no",
    "HALO_NET_ADDRESS": "127.0.0.1",
    "HALO_NET_BROADCAST": "127.255.255.255",
    "HALO_NET_ALLOW_UPNP": "false",
    "HALO_NET_PUBLIC_LOBBY": "false",
    "HALO_NET_JOIN_FROM_CLIPBOARD": "false",
    "HALO_DISCORD_APPLICATION": "",
    "HALO_DISPLAY_MODE": "windowed",
    "HALO_FULLSCREEN": "false",
    "HALO_RESOLUTION_SCALING": "native",
    "HALO_NO_VSYNC": "1",
    "HALO_MAX_FPS": "-1",
    "HALO_HIDE_HUD": "1",
    "HALO_RANDOM_SEED": "1",
    "HALO_GRAPHICS": "enhanced",
    "HALO_DYNAMIC_LIGHTS": "enhanced",
    "HALO_HDR": "on",
    "HALO_RAY_TRACED_LIGHTING": "1",
    "HALO_PT": "1",
    "HALO_PT_VISBUF": "1",
    "HALO_VULKAN_STATS": "1",
    "HALO_GPU_STATS": "1",
    "HALO_KERNEL_TIMES": "1",
    "HALO_PT_STATS": "1",
    "HALO_DEMO_RECORD": "false",
    "HALO_MAP_CACHE_MEGABYTES": "0",
    "HALO_SKIP_CINEMATICS": "1",
}

FIXED_FRAME_TIME = 1.0 / 60.0
B30_FRAME_TIME = 1.0 / 30.0
WARMUP_SIM_SECONDS = 2.0
B30_WARMUP_SIM_SECONDS = 5.5
DEFAULT_RIG_BINARY = "$HOME/goat-rig/builds/pt-beta2/build/linux_x86_64/halo"
FALLBACK_APP_BINARY = "$HOME/Applications/OpenH1/bin/openh1"


@dataclass(frozen=True)
class ScenePose:
    """Canonical F8 playtest pose mirrored from tools/pt_rig_bench.py."""
    name: str
    mode: str           # "campaign" | "local"
    map_name: str       # e.g. "c40", "b30", "bloodgulch"
    bsp: int
    camera: str         # exact debug_camera_set string: "x y z yaw pitch roll fov"
    warmup_s: float = WARMUP_SIM_SECONDS
    frame_time: float = FIXED_FRAME_TIME


CANONICAL_POSES: dict[str, ScenePose] = {
    "c40_hall": ScenePose(
        name="c40_hall",
        mode="campaign",
        map_name="c40",
        bsp=2,
        camera="363.484 -679.128 75.103 94.0 21.4 -0.0 70.0",
    ),
    "b30_beach": ScenePose(
        name="b30_beach",
        mode="campaign",
        map_name="b30",
        bsp=0,
        camera="-63.105 23.100 2.018 265.2 -14.1 0.0 70.0",
        # Standard warmup (2.0s @ 1/60): matches tools/pt_rig_bench.py. b30's Pelican
        # intro cutscene re-takes camera control after ~5s of sim time, so finishing at
        # shot_at=5.0s (180 frames) captures 204 steady post-cue frames on the pinned pose.
    ),
    "bloodgulch": ScenePose(
        name="bloodgulch",
        mode="local",
        map_name="bloodgulch",
        bsp=0,
        camera="98.800 -149.307 0.711 272.0 13.4 -0.0 70.0",
    ),
}

MAP_DEFAULT_POSE: dict[str, str] = {
    "c40": "c40_hall",
    "b30": "b30_beach",
    "bloodgulch": "bloodgulch",
}


def resolve_scene_pose(map_name: str, scene_name: str | None = None) -> ScenePose:
    """Resolve a map/scene identifier to its canonical F8 playtest pose."""
    key = (scene_name or MAP_DEFAULT_POSE.get(map_name.lower(), map_name)).lower()
    if key in CANONICAL_POSES:
        return CANONICAL_POSES[key]
    return ScenePose(
        name=key,
        mode="campaign",
        map_name=map_name,
        bsp=0,
        camera="",
    )


def build_scene_cues(pose: ScenePose) -> list[tuple[float, str]]:
    """Build deterministic HaloScript cues mirroring tools/pt_rig_bench.py."""
    clear_cutscene = "begin (cinematic_stop) (camera_control false) (cinematic_show_letterbox false)"
    cues: list[tuple[float, str]] = [
        (0.1, "object_cannot_take_damage (players)"),
        (0.1, "show_hud 0"),
        (0.1, "ai_erase_all"),
        (0.2, clear_cutscene),
    ]
    if pose.bsp != 0:
        cues.extend(
            [
                (0.5, f"switch_bsp {pose.bsp}"),
                (0.8, "ai_erase_all"),
                (0.9, clear_cutscene),
            ]
        )
    if pose.camera:
        cam_cmd = f'debug_camera_set "{pose.camera}"'
        cues.append((1.1, cam_cmd))
        cues.append((1.4, clear_cutscene))
        cues.append((1.6, cam_cmd))
        if pose.warmup_s > 2.5:
            cues.extend(
                [
                    (round(pose.warmup_s - 1.5, 2), "ai_erase_all"),
                    (round(pose.warmup_s - 1.2, 2), clear_cutscene),
                    (round(pose.warmup_s - 1.0, 2), cam_cmd),
                ]
            )
    cues.sort(key=lambda item: item[0])
    return cues


def compute_timing(pose: ScenePose, frames: int) -> tuple[float, float, float, int]:
    """Return (shot_at_sim_seconds, warmup_sim_seconds, frame_time, exit_after_wall_seconds)."""
    steady_frames = max(1, int(frames))
    warmup_s = pose.warmup_s
    frame_time = pose.frame_time
    shot_at = round(warmup_s + steady_frames * frame_time, 4)
    total_frames = max(120, int(math.ceil(shot_at / frame_time)))
    exit_after = max(45, int(math.ceil(total_frames * 0.12 + 30)))
    return shot_at, warmup_s, frame_time, exit_after


def resolve_aa_env(aa_mode: str | None, render_scale: float, host: str | None = None) -> dict[str, str]:
    """Resolve temporal AA env vars while honoring the explicit profile render_scale."""
    mode = (aa_mode or "").lower()
    if not mode or mode == "auto":
        if host == "5900x":
            mode = "dlss"
        elif render_scale >= 0.999:
            mode = "smaa"
        else:
            mode = "fsr"
    if mode == "dlss":
        return {"HALO_TEMPORAL_AA": "dlss"}
    if mode == "fsr":
        return {"HALO_TEMPORAL_AA": "fsr"}
    if mode == "smaa":
        return {"HALO_TEMPORAL_AA": "off", "HALO_ANTI_ALIASING": "smaa"}
    raise ValueError(f"Unknown AA mode: {aa_mode!r}")


@dataclass
class KernelSummary:
    first_frame: int
    last_frame: int
    timed_frames: int
    timed_ms: float
    span_ms: float
    gap_ms: float
    measured_ms: float | None
    timed_pct: float | None = None
    timestamps_per_frame: float = 0.0
    line_no: int = 0
    kernels: dict[str, float] = field(default_factory=dict)


@dataclass
class ParsedHostLog:
    frame_ms: float | None
    span_ms: float | None
    measured_ms: float | None
    summary_count: int
    used_summary_count: int
    tracked_kernels: dict[str, float]
    raw_kernels: dict[str, float]
    ser_active: bool
    omm_states: list[str]
    anyhit_samples: list[int]
    glass_anyhit_samples: list[int]
    timed_pct: float | None = None
    timestamps_per_frame: float | None = None
    pt_kernel_ms: float = 0.0
    camera_cue_count: int = 0
    post_cue_summary_count: int = 0
    selection_reason: str = "none"

    @property
    def omm_ok(self) -> bool:
        return bool(self.omm_states) and all(s == "on" for s in self.omm_states)

    @property
    def anyhit_max(self) -> int | None:
        return max(self.anyhit_samples) if self.anyhit_samples else None

    @property
    def anyhit_last(self) -> int | None:
        return self.anyhit_samples[-1] if self.anyhit_samples else None


@dataclass
class GateResult:
    passed: bool
    host: str
    profile: str
    map_name: str
    baseline_ms: float | None
    measured_ms: float | None
    delta_ms: float | None
    delta_pct: float | None
    failures: list[str]
    notes: list[str]
    parsed: ParsedHostLog


def classify_kernel_bucket(label: str) -> str | None:
    """Map a raw Vulkan kernel_times label into one of the tracked perf-gate buckets."""
    # Strip leading owner prefix (e.g. "LT2 ", "AO ", "G-BUFFER ") while keeping "DLSS RR" intact.
    stripped = label.strip()
    if stripped.startswith("DLSS RR") or stripped == "DLSS":
        return "DLSS RR"
    token = stripped
    if token.startswith("LT2 "):
        token = token[4:]
    elif token.startswith("AO "):
        token = token[3:]
    elif token.startswith("G-BUFFER "):
        token = token[9:]
    # Strip specialization suffix "@<hex>"
    base = token.split("@", 1)[0]

    if base == "lt2_pt_ser_bounce.rgen":
        return "lt2_pt_ser_bounce.rgen"
    if base.startswith("lt2_pt_wf_di_"):
        return "lt2_pt_wf_di_*"
    if base == "lt2_pt_wf_half_resolve.comp":
        return "lt2_pt_wf_half_resolve.comp"
    if base == "lt2_visbuf_shade" or base.startswith("lt2_visbuf_shade"):
        return "lt2_visbuf_shade"
    if base == "lt2_pt_volume.comp":
        return "lt2_pt_volume.comp"
    if base.startswith("lt2_reflect_water") or base == "lt2_pt_ser_water.rgen":
        return "lt2_reflect_water_*"
    return None


def is_pt_kernel_label(label: str) -> bool:
    """Return True if a Vulkan kernel_times label represents PT / visbuf GPU work."""
    if classify_kernel_bucket(label) is not None:
        return True
    token = label.strip()
    if token.startswith("LT2 "):
        token = token[4:]
    base = token.split("@", 1)[0]
    return (
        base.startswith("lt2_pt_")
        or base.startswith("lt2_visbuf")
        or base.startswith("lt2_reflect_")
    )


def summary_pt_kernel_ms(summary: KernelSummary) -> float:
    """Total per-frame ms spent in PT / visbuf / reflection kernels for one summary."""
    return sum(ms for lbl, ms in summary.kernels.items() if is_pt_kernel_label(lbl))


def _filter_active_gameplay(candidates: list[KernelSummary]) -> tuple[list[KernelSummary], bool]:
    """Filter out menu/loading summaries when higher-activity PT gameplay summaries exist.

    Returns (selected_summaries, filtered_to_active).
    """
    if not candidates:
        return [], False

    def _is_pt_active(s: KernelSummary, *, require_min_timestamps: bool) -> bool:
        if s.timed_ms < MIN_STEADY_FRAME_MS:
            return False
        if s.timed_pct is not None and s.timed_pct < MIN_GAMEPLAY_TIMED_PCT:
            return False
        if s.kernels and summary_pt_kernel_ms(s) <= 0.0:
            return False
        if require_min_timestamps and s.timestamps_per_frame > 0.0 and s.timestamps_per_frame < MIN_GAMEPLAY_TIMESTAMPS:
            return False
        return True

    strict = [s for s in candidates if _is_pt_active(s, require_min_timestamps=True)]
    if strict:
        return strict, True

    relaxed = [s for s in candidates if _is_pt_active(s, require_min_timestamps=False)]
    if relaxed:
        return relaxed, True

    return candidates, False


def parse_host_log(text: str, from_frame: int = 60) -> ParsedHostLog:
    """Parse `host.log` text for steady-state GPU frame/kernel timings, SER OMM status, and pt_stats anyhit."""
    summaries: list[KernelSummary] = []
    camera_cue_lines: list[int] = []
    ser_active = False
    omm_states: list[str] = []
    anyhit_samples: list[int] = []
    glass_samples: list[int] = []

    for line_no, line in enumerate(text.splitlines(), start=1):
        if CAMERA_CUE_RE.search(line):
            camera_cue_lines.append(line_no)
            continue

        m = SUMMARY_RE.search(line)
        if m:
            summaries.append(
                KernelSummary(
                    first_frame=int(m.group(1)),
                    last_frame=int(m.group(2)),
                    timed_frames=int(m.group(3)),
                    timed_ms=float(m.group(4)),
                    span_ms=float(m.group(5)),
                    gap_ms=float(m.group(6)),
                    measured_ms=float(m.group(7)) if m.group(7) is not None else None,
                    timed_pct=float(m.group(8)) if m.group(8) is not None else None,
                    timestamps_per_frame=float(m.group(9)),
                    line_no=line_no,
                )
            )
            continue

        km = KERNEL_RE.search(line)
        if km and summaries:
            ms = float(km.group(1))
            label = km.group(3).strip()
            cur = summaries[-1].kernels
            cur[label] = cur.get(label, 0.0) + ms
            continue

        if SER_LINE_RE.search(line):
            ser_active = True
            omm_states.extend(tok.lower() for tok in OMM_TOKEN_RE.findall(line))
            continue

        am = PT_STATS_ANYHIT_RE.search(line)
        if am:
            anyhit_samples.append(int(am.group(1)))
            glass_samples.append(int(am.group(2)))

    camera_cue_count = len(camera_cue_lines)
    post_cue_summaries: list[KernelSummary] = []

    if camera_cue_lines:
        last_cue_line = camera_cue_lines[-1]
        post_cue_summaries = [s for s in summaries if s.line_no > last_cue_line]
        if not post_cue_summaries:
            used: list[KernelSummary] = []
            selection_reason = "post_camera_cue_no_summaries"
        else:
            active_post, _ = _filter_active_gameplay(post_cue_summaries)
            if len(active_post) >= 2:
                # Drop the first post-cue summary, which may straddle the camera jump / warmup.
                used = active_post[1:]
                selection_reason = "post_camera_cue_steady"
            else:
                used = active_post
                selection_reason = "post_camera_cue_single"
    else:
        after_from = [s for s in summaries if s.first_frame >= from_frame]
        base = after_from if after_from else summaries
        used, filtered = _filter_active_gameplay(base)
        if not used:
            selection_reason = "none"
        elif filtered and len(used) < len(base):
            selection_reason = "active_gameplay_filtered"
        elif after_from:
            selection_reason = "from_frame"
        else:
            selection_reason = "all_summaries"

    if not used:
        return ParsedHostLog(
            frame_ms=None,
            span_ms=None,
            measured_ms=None,
            summary_count=len(summaries),
            used_summary_count=0,
            tracked_kernels={k: 0.0 for k in TRACKED_KERNEL_BUCKETS},
            raw_kernels={},
            ser_active=ser_active,
            omm_states=omm_states,
            anyhit_samples=anyhit_samples,
            glass_anyhit_samples=glass_samples,
            timed_pct=None,
            timestamps_per_frame=None,
            pt_kernel_ms=0.0,
            camera_cue_count=camera_cue_count,
            post_cue_summary_count=len(post_cue_summaries),
            selection_reason=selection_reason,
        )

    frame_ms = statistics.median(s.timed_ms for s in used)
    span_ms = statistics.median(s.span_ms for s in used)
    measured_vals = [s.measured_ms for s in used if s.measured_ms is not None]
    measured_ms = statistics.median(measured_vals) if measured_vals else None
    pct_vals = [s.timed_pct for s in used if s.timed_pct is not None]
    timed_pct = statistics.median(pct_vals) if pct_vals else None
    timestamps_per_frame = statistics.median(s.timestamps_per_frame for s in used)
    pt_kernel_ms = statistics.median(summary_pt_kernel_ms(s) for s in used)

    all_labels = sorted({lbl for s in used for lbl in s.kernels})
    raw_kernels = {
        lbl: statistics.median(s.kernels.get(lbl, 0.0) for s in used)
        for lbl in all_labels
    }

    # Aggregate tracked buckets per summary first, then take median across summaries.
    tracked_kernels: dict[str, float] = {}
    for bucket in TRACKED_KERNEL_BUCKETS:
        per_summary = []
        for s in used:
            total = sum(ms for lbl, ms in s.kernels.items() if classify_kernel_bucket(lbl) == bucket)
            per_summary.append(total)
        tracked_kernels[bucket] = statistics.median(per_summary)

    return ParsedHostLog(
        frame_ms=frame_ms,
        span_ms=span_ms,
        measured_ms=measured_ms,
        summary_count=len(summaries),
        used_summary_count=len(used),
        tracked_kernels=tracked_kernels,
        raw_kernels=raw_kernels,
        ser_active=ser_active,
        omm_states=omm_states,
        anyhit_samples=anyhit_samples,
        glass_anyhit_samples=glass_samples,
        timed_pct=timed_pct,
        timestamps_per_frame=timestamps_per_frame,
        pt_kernel_ms=pt_kernel_ms,
        camera_cue_count=camera_cue_count,
        post_cue_summary_count=len(post_cue_summaries),
        selection_reason=selection_reason,
    )


def load_baselines(path: Path = DEFAULT_BASELINES) -> dict[str, Any]:
    return json.loads(path.read_text(encoding="utf-8"))


def save_baselines(data: dict[str, Any], path: Path = DEFAULT_BASELINES) -> None:
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def default_max_anyhit(map_name: str) -> int | None:
    m = map_name.lower()
    if m == "c40":
        return 0
    if m == "b30":
        return 30000
    return None


def evaluate_run(
    parsed: ParsedHostLog,
    *,
    host: str,
    profile: str,
    map_name: str,
    baseline_ms: float | None,
    require_omm: bool,
    max_anyhit: int | None,
    max_pct: float = 3.0,
    max_ms: float = 0.25,
) -> GateResult:
    """Evaluate parsed log against baseline thresholds and OMM/anyhit invariants."""
    failures: list[str] = []
    notes: list[str] = []

    if parsed.frame_ms is None:
        if parsed.camera_cue_count > 0 and parsed.post_cue_summary_count == 0:
            failures.append(
                f"no 'vulkan: kernel times:' summaries found after debug_camera_set cue "
                f"({parsed.summary_count} pre-cue summaries ignored; increase --frames or check run)"
            )
        else:
            failures.append("no 'vulkan: kernel times:' summaries found in log")
    else:
        if parsed.frame_ms < MIN_STEADY_FRAME_MS:
            failures.append(
                f"steady-state frame time too low ({parsed.frame_ms:.3f} ms < {MIN_STEADY_FRAME_MS:.3f} ms): "
                "likely menu/loading frames instead of PT gameplay"
            )
        if parsed.pt_kernel_ms <= 0.0:
            failures.append(
                "steady-state summaries have zero PT/visbuf kernel activity "
                "(likely menu/loading frames or PT disabled)"
            )

    delta_ms: float | None = None
    delta_pct: float | None = None
    if parsed.frame_ms is not None and baseline_ms is not None and baseline_ms > 0.0:
        delta_ms = parsed.frame_ms - baseline_ms
        delta_pct = (delta_ms / baseline_ms) * 100.0
        if delta_ms > max_ms or delta_pct > max_pct:
            failures.append(
                f"frame regression: {parsed.frame_ms:.3f} ms vs baseline {baseline_ms:.3f} ms "
                f"({delta_ms:+.3f} ms, {delta_pct:+.2f}%; gate: <= +{max_pct:.2f}% and <= +{max_ms:.3f} ms)"
            )
        else:
            notes.append(
                f"frame timing OK: {parsed.frame_ms:.3f} ms vs {baseline_ms:.3f} ms "
                f"({delta_ms:+.3f} ms, {delta_pct:+.2f}%)"
            )

    # SER OMM invariant: fail if any omm=off appears, or if require_omm=True without omm=on.
    if parsed.omm_states:
        if not parsed.omm_ok:
            failures.append(f"SER OMM invariant failed: observed omm={parsed.omm_states} (expected all 'on')")
        else:
            notes.append(f"SER OMM OK: {len(parsed.omm_states)}x omm=on")
    elif require_omm or parsed.ser_active:
        failures.append("SER OMM invariant failed: expected 'omm=on' on SER pipeline log line, found none")

    # anyhit invariant: c40 requires == 0; b30 requires < 30000.
    if max_anyhit is not None and parsed.anyhit_max is not None:
        if max_anyhit == 0:
            if parsed.anyhit_max != 0:
                failures.append(f"anyhit invariant failed on {map_name}: max anyhit={parsed.anyhit_max} (expected 0)")
            else:
                notes.append(f"anyhit OK on {map_name}: 0")
        else:
            if parsed.anyhit_max >= max_anyhit:
                failures.append(
                    f"anyhit invariant failed on {map_name}: max anyhit={parsed.anyhit_max} (expected < {max_anyhit})"
                )
            else:
                notes.append(f"anyhit OK on {map_name}: max={parsed.anyhit_max} (< {max_anyhit})")
    elif max_anyhit is not None and require_omm:
        notes.append(f"anyhit stats not logged for {map_name} (pass HALO_PT_STATS=1 to enforce cap {max_anyhit})")

    return GateResult(
        passed=not failures,
        host=host,
        profile=profile,
        map_name=map_name,
        baseline_ms=baseline_ms,
        measured_ms=parsed.frame_ms,
        delta_ms=delta_ms,
        delta_pct=delta_pct,
        failures=failures,
        notes=notes,
        parsed=parsed,
    )


def save_root_for(profile: str, map_name: str, home_expr: str = "$HOME") -> str:
    """Return a disk-backed save root under `$HOME/.cache/...` (never `/tmp` tmpfs)."""
    safe_profile = re.sub(r"[^A-Za-z0-9._-]", "_", profile)
    safe_map = re.sub(r"[^A-Za-z0-9._-]", "_", map_name)
    root = f"{home_expr}/.cache/openh1-perf-gate/{safe_profile}_{safe_map}"
    if root.startswith("/tmp") or "/tmp/" in root:
        raise ValueError(f"Refusing tmpfs save root: {root}")
    return root


def check_no_active_playtest(
    *,
    ssh_host: str | None,
    force: bool = False,
    runner: Callable[..., subprocess.CompletedProcess[str]] = subprocess.run,
) -> None:
    """Refuse to run if `pgrep -x openh1` sees an active playtest unless `--force` is set."""
    if force:
        return
    cmd = ["ssh", ssh_host, "pgrep", "-x", "openh1"] if ssh_host else ["pgrep", "-x", "openh1"]
    proc = runner(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if proc.returncode == 0 and proc.stdout.strip():
        target = ssh_host or "localhost"
        pids = ", ".join(proc.stdout.strip().splitlines())
        raise RuntimeError(
            f"Refusing to disturb active openh1 playtest on {target} (PIDs: {pids}). "
            "Pass --force only if you explicitly intend to run alongside it."
        )


def _shell_value(val: str) -> str:
    """Quote a shell value, preserving $HOME expansion while safely escaping everything else."""
    if "$HOME" in val:
        escaped = val.replace("\\", "\\\\").replace('"', '\\"').replace("`", "\\`")
        return f'"{escaped}"'
    return shlex.quote(val)


def build_headless_env(
    *,
    width: int,
    height: int,
    render_scale: float,
    map_name: str,
    profile: str,
    frames: int,
    scene_name: str | None = None,
    aa_mode: str | None = None,
    host: str | None = None,
    home_expr: str = "$HOME",
) -> tuple[dict[str, str], ScenePose, int]:
    """Assemble the exact headless `halo` env vars mirroring tools/pt_rig_bench.py."""
    pose = resolve_scene_pose(map_name, scene_name=scene_name)
    shot_at_s, _warmup_s, frame_time, exit_after_s = compute_timing(pose, frames)
    run_root = save_root_for(profile, pose.map_name, home_expr=home_expr)
    data_root = f"{run_root}/data"
    save_root = f"{run_root}/saves"
    shot_dir = f"{run_root}/shots"
    config_file = f"{run_root}/config.toml"
    frame_log = f"{run_root}/frames.log"

    env: dict[str, str] = dict(MANDATORY_ENV)
    env.update(resolve_aa_env(aa_mode, render_scale, host=host))
    env["HALO_WINDOW_SIZE"] = f"{int(width)}x{int(height)}"
    env["HALO_RENDER_SCALE"] = f"{render_scale:.2f}"
    env["HALO_DATA_ROOT"] = data_root
    env["HALO_SAVE_ROOT"] = save_root
    env["HALO_CONFIG_FILE"] = config_file
    env["HALO_SCREENSHOT_DIR"] = shot_dir
    env["HALO_FRAME_LOG"] = frame_log
    env["HALO_FRAME_TIME"] = f"{frame_time:.10f}"
    env["HALO_EXIT_AFTER"] = str(exit_after_s)

    if pose.mode == "campaign":
        env["HALO_NETWORK_TEST"] = f"campaign:levels\\{pose.map_name}\\{pose.map_name}"
        env["HALO_NETWORK_TEST_START"] = "2"
    elif pose.mode == "local":
        env["HALO_NETWORK_TEST"] = f"local:{pose.map_name}:slayer"
        env["HALO_NETWORK_TEST_START"] = "2"
        env["HALO_BOTS"] = "0"
    else:
        raise ValueError(f"Unsupported pose mode: {pose.mode!r}")

    cues = build_scene_cues(pose)
    env["HALO_NETWORK_TEST_CUES"] = "|".join(f"{t:g} {cmd}" for t, cmd in cues)
    env["HALO_SCREENSHOT_AT"] = f"{shot_at_s:g},quit"

    # Re-enforce non-negotiable safety invariants unconditionally.
    env["HALO_DEMO_RECORD"] = "false"
    env["HALO_MAP_CACHE_MEGABYTES"] = "0"
    env["HALO_SKIP_CINEMATICS"] = "1"
    env["SDL_VIDEO_DRIVER"] = "offscreen"
    env["SDL_VIDEODRIVER"] = "offscreen"
    return env, pose, exit_after_s


def build_remote_shell_command(
    *,
    binary: str,
    width: int,
    height: int,
    render_scale: float,
    map_name: str,
    profile: str,
    frames: int,
    scene_name: str | None = None,
    aa_mode: str | None = None,
    host: str | None = None,
) -> str:
    """Build a fish-safe bash script launching headless `halo` with real env-var cues (never --map/--frames)."""
    env, _pose, exit_after_s = build_headless_env(
        width=width,
        height=height,
        render_scale=render_scale,
        map_name=map_name,
        profile=profile,
        frames=frames,
        scene_name=scene_name,
        aa_mode=aa_mode,
        host=host,
        home_expr="$HOME",
    )
    run_root = save_root_for(profile, map_name, home_expr="$HOME")
    data_root = env["HALO_DATA_ROOT"]
    save_root = env["HALO_SAVE_ROOT"]
    shot_dir = env["HALO_SCREENSHOT_DIR"]
    log_path = f"{run_root}/host.log"
    hard_timeout = int(exit_after_s + 25)

    lines: list[str] = [
        "set -uo pipefail",
        f"BIN={_shell_value(binary)}",
        f'if [ ! -x "$BIN" ] && [ -x "{FALLBACK_APP_BINARY}" ]; then BIN="{FALLBACK_APP_BINARY}"; fi',
        'if [ ! -x "$BIN" ]; then echo "pt_perf_gate: binary not executable: $BIN" >&2; exit 127; fi',
        f'mkdir -p "{data_root}" "{save_root}" "{shot_dir}"',
        f'rm -f "{log_path}" "{env["HALO_FRAME_LOG"]}"',
        'BIN_DIR="$(dirname "$BIN")"',
        'REPO_ROOT="$(cd "$BIN_DIR/../.." 2>/dev/null && pwd || true)"',
        'MAPS_SRC=""',
        'for cand in "${HALO_MAPS_DIR:-}" "$HOME/goat-rig/maps" "$HOME/halo-x86-maps/maps" '
        '"$REPO_ROOT/assets/maps" "$HOME/Applications/OpenH1/share/openh1/maps"; do',
        '  if [ -n "$cand" ] && [ -d "$cand" ]; then MAPS_SRC="$cand"; break; fi',
        "done",
        'if [ -z "$MAPS_SRC" ]; then echo "pt_perf_gate: no Halo maps directory found on host" >&2; exit 126; fi',
        f'ln -sfn "$MAPS_SRC" "{data_root}/maps"',
        'if [ -n "$REPO_ROOT" ] && [ -d "$REPO_ROOT/port/assets/menus" ]; then '
        'export HALO_MENU_FILES="$REPO_ROOT/port/assets/menus"; fi',
        "HALO_NET_PORT=$(python3 -c 'import socket; s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); "
        's.bind(("127.0.0.1",0)); print(s.getsockname()[1])\')',
        "export HALO_NET_PORT",
    ]
    for k, v in sorted(env.items()):
        lines.append(f"export {k}={_shell_value(v)}")
    lines.append(f'timeout -k 5 {hard_timeout} "$BIN" > "{log_path}" 2>&1; rc=$?')
    lines.append(f'if [ -f "{log_path}" ]; then cat "{log_path}"; fi')
    lines.append("exit $rc")
    return "\n".join(lines) + "\n"


def wrap_remote_bash_command(script: str) -> str:
    """Wrap a bash script in fish-safe `bash -lc '...'` (5900x.fabric uses fish)."""
    payload = base64.b64encode(script.encode("utf-8")).decode("ascii")
    return f"bash -lc 'echo {payload} | base64 -d | bash'"


def format_result_table(result: GateResult) -> str:
    status = "PASS" if result.passed else "FAIL"
    lines = [
        f"[{status}] {result.host} / {result.profile} / {result.map_name}",
    ]
    if result.measured_ms is not None:
        if result.baseline_ms is not None and result.delta_ms is not None and result.delta_pct is not None:
            lines.append(
                f"  frame_ms : {result.measured_ms:.3f} ms "
                f"(baseline {result.baseline_ms:.3f} ms, {result.delta_ms:+.3f} ms / {result.delta_pct:+.2f}%)"
            )
        else:
            lines.append(f"  frame_ms : {result.measured_ms:.3f} ms (no baseline)")
    if result.parsed.span_ms is not None:
        extra = [f"span {result.parsed.span_ms:.3f} ms"]
        if result.parsed.timestamps_per_frame is not None and result.parsed.timestamps_per_frame > 0.0:
            extra.append(f"{result.parsed.timestamps_per_frame:.0f} ts/frame")
        if result.parsed.timed_pct is not None:
            extra.append(f"{result.parsed.timed_pct:.1f}% timed")
        if result.parsed.selection_reason and result.parsed.selection_reason != "none":
            extra.append(result.parsed.selection_reason)
        lines.append(
            f"  summaries: {result.parsed.used_summary_count}/{result.parsed.summary_count} used "
            f"({', '.join(extra)})"
        )
    elif result.parsed.summary_count > 0:
        lines.append(
            f"  summaries: {result.parsed.used_summary_count}/{result.parsed.summary_count} used "
            f"({result.parsed.selection_reason})"
        )
    if result.parsed.omm_states or result.parsed.ser_active:
        lines.append(f"  SER omm  : {','.join(result.parsed.omm_states) or 'missing'}")
    if result.parsed.anyhit_max is not None:
        lines.append(
            f"  anyhit   : max={result.parsed.anyhit_max} last={result.parsed.anyhit_last} "
            f"(glass max={max(result.parsed.glass_anyhit_samples) if result.parsed.glass_anyhit_samples else 0})"
        )
    lines.append("  kernels  :")
    for bucket in TRACKED_KERNEL_BUCKETS:
        val = result.parsed.tracked_kernels.get(bucket, 0.0)
        lines.append(f"    {bucket:<28s} {val:7.3f} ms")
    for failure in result.failures:
        lines.append(f"  FAIL     : {failure}")
    return "\n".join(lines)


def update_baseline_entry(
    baselines: dict[str, Any],
    *,
    host: str,
    profile: str,
    map_name: str,
    parsed: ParsedHostLog,
) -> None:
    if parsed.frame_ms is None:
        raise ValueError("Cannot update baseline from a log with no kernel times summaries")
    entry = baselines["hosts"][host]["profiles"][profile]["maps"][map_name]
    entry["frame_ms"] = round(parsed.frame_ms, 3)
    entry["kernels_ms"] = {
        k: round(v, 3) for k, v in parsed.tracked_kernels.items() if v > 0.0
    }


def _parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    p = argparse.ArgumentParser(
        description="Dual-GPU Path Tracing Performance & Invariant Regression Gate"
    )
    p.add_argument("--host", choices=("5900x", "omarchy"), default="5900x", help="Target GPU host baseline")
    p.add_argument("--profile", default=None, help="Profile name (e.g. 4k_050, 4k_058, 1080p_100)")
    p.add_argument("--map", dest="maps", default=None, help="Map or comma-separated maps (e.g. c40,b30)")
    p.add_argument("--parse-log", type=Path, default=None, help="Offline mode: parse an existing host.log")
    p.add_argument("--local", action="store_true", help="Run locally instead of over SSH")
    p.add_argument("--ssh-host", default=None, help="Override SSH target hostname")
    p.add_argument(
        "--binary",
        default=None,
        help="Path to halo/openh1 binary (default: host baseline binary or $HOME/goat-rig/builds/pt-beta2/build/linux_x86_64/halo)",
    )
    p.add_argument("--aa", default=None, choices=("auto", "dlss", "fsr", "smaa"), help="Override temporal AA mode")
    p.add_argument(
        "--frames",
        type=int,
        default=DEFAULT_STEADY_FRAMES,
        help=(
            f"Steady-state frames to capture after warmup in live mode "
            f"(default: {DEFAULT_STEADY_FRAMES}, enough for 2+ post-cue kernel_times summaries)"
        ),
    )
    p.add_argument("--from-frame", type=int, default=60, help="Skip warm-up summaries starting before this frame")
    p.add_argument("--baseline", type=Path, default=DEFAULT_BASELINES, help="Path to pt_perf_baselines.json")
    p.add_argument("--max-pct", type=float, default=None, help="Max allowed regression percent (default: from JSON, 3.0)")
    p.add_argument("--max-ms", type=float, default=None, help="Max allowed regression ms (default: from JSON, 0.25)")
    p.add_argument("--update-baseline", action="store_true", help="Update baseline JSON when invariants pass")
    p.add_argument("--force", action="store_true", help="Bypass pgrep -x openh1 active playtest guard")
    p.add_argument("--json", dest="as_json", action="store_true", help="Emit JSON report")
    return p.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = _parse_args(argv)
    baselines = load_baselines(args.baseline)
    host_cfg = baselines["hosts"][args.host]
    thresh = baselines.get("thresholds", {})
    max_pct = args.max_pct if args.max_pct is not None else float(thresh.get("max_pct", 3.0))
    max_ms = args.max_ms if args.max_ms is not None else float(thresh.get("max_ms", 0.25))
    require_omm = bool(host_cfg.get("require_omm", False))

    results: list[GateResult] = []
    if args.parse_log is not None:
        profiles = list(host_cfg["profiles"].keys())
        profile = args.profile or profiles[0]
        if profile not in host_cfg["profiles"]:
            print(f"error: unknown profile {profile!r} for host {args.host!r}", file=sys.stderr)
            return 2
        prof_cfg = host_cfg["profiles"][profile]
        map_name = (args.maps.split(",")[0].strip() if args.maps else next(iter(prof_cfg["maps"].keys())))
        map_cfg = prof_cfg["maps"].get(map_name, {})
        baseline_ms = map_cfg.get("frame_ms")
        max_anyhit = map_cfg["max_anyhit"] if "max_anyhit" in map_cfg else default_max_anyhit(map_name)
        text = args.parse_log.read_text(encoding="utf-8", errors="replace")
        parsed = parse_host_log(text, from_frame=args.from_frame)
        res = evaluate_run(
            parsed,
            host=args.host,
            profile=profile,
            map_name=map_name,
            baseline_ms=baseline_ms,
            require_omm=require_omm,
            max_anyhit=max_anyhit,
            max_pct=max_pct,
            max_ms=max_ms,
        )
        results.append(res)
        if args.update_baseline:
            # Allow baseline update only if non-timing invariants (OMM, anyhit, valid summaries) pass.
            inv_res = evaluate_run(
                parsed,
                host=args.host,
                profile=profile,
                map_name=map_name,
                baseline_ms=None,
                require_omm=require_omm,
                max_anyhit=max_anyhit,
                max_pct=max_pct,
                max_ms=max_ms,
            )
            if inv_res.passed:
                update_baseline_entry(baselines, host=args.host, profile=profile, map_name=map_name, parsed=parsed)
                save_baselines(baselines, args.baseline)
            else:
                print("error: refusing --update-baseline because invariants failed", file=sys.stderr)
                for f in inv_res.failures:
                    print(f"  - {f}", file=sys.stderr)
                return 1
    else:
        ssh_host = None if args.local else (args.ssh_host or host_cfg["ssh_host"])
        try:
            check_no_active_playtest(ssh_host=ssh_host, force=args.force)
        except RuntimeError as exc:
            print(f"error: {exc}", file=sys.stderr)
            return 2

        selected_profiles = [args.profile] if args.profile else list(host_cfg["profiles"].keys())
        requested_maps = [m.strip() for m in args.maps.split(",") if m.strip()] if args.maps else None
        binary_path = args.binary or str(host_cfg.get("binary", DEFAULT_RIG_BINARY))
        aa_mode = args.aa or host_cfg.get("aa", "auto")
        updated = False
        for profile in selected_profiles:
            if profile not in host_cfg["profiles"]:
                print(f"error: unknown profile {profile!r} for host {args.host!r}", file=sys.stderr)
                return 2
            prof_cfg = host_cfg["profiles"][profile]
            run_maps = requested_maps or list(prof_cfg["maps"].keys())
            for map_name in run_maps:
                map_cfg = prof_cfg["maps"].get(map_name, {})
                baseline_ms = map_cfg.get("frame_ms")
                max_anyhit = map_cfg["max_anyhit"] if "max_anyhit" in map_cfg else default_max_anyhit(map_name)
                scene_name = map_cfg.get("scene")
                pose = resolve_scene_pose(map_name, scene_name=scene_name)
                shell_cmd = build_remote_shell_command(
                    binary=binary_path,
                    width=int(host_cfg["width"]),
                    height=int(host_cfg["height"]),
                    render_scale=float(prof_cfg["render_scale"]),
                    map_name=map_name,
                    profile=profile,
                    frames=args.frames,
                    scene_name=scene_name,
                    aa_mode=aa_mode,
                    host=args.host,
                )
                cmd = (
                    ["ssh", "-o", "BatchMode=yes", ssh_host, wrap_remote_bash_command(shell_cmd)]
                    if ssh_host
                    else ["bash", "-lc", shell_cmd]
                )
                proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                steady_from = max(args.from_frame, int(round(pose.warmup_s / pose.frame_time)))
                parsed = parse_host_log(proc.stdout, from_frame=steady_from)
                res = evaluate_run(
                    parsed,
                    host=args.host,
                    profile=profile,
                    map_name=map_name,
                    baseline_ms=baseline_ms,
                    require_omm=require_omm,
                    max_anyhit=max_anyhit,
                    max_pct=max_pct,
                    max_ms=max_ms,
                )
                results.append(res)
                if args.update_baseline:
                    inv_res = evaluate_run(
                        parsed,
                        host=args.host,
                        profile=profile,
                        map_name=map_name,
                        baseline_ms=None,
                        require_omm=require_omm,
                        max_anyhit=max_anyhit,
                        max_pct=max_pct,
                        max_ms=max_ms,
                    )
                    if inv_res.passed and map_name in prof_cfg["maps"]:
                        update_baseline_entry(
                            baselines, host=args.host, profile=profile, map_name=map_name, parsed=parsed
                        )
                        updated = True
        if updated:
            save_baselines(baselines, args.baseline)

    if args.as_json:
        payload = [
            {
                "passed": r.passed,
                "host": r.host,
                "profile": r.profile,
                "map": r.map_name,
                "baseline_ms": r.baseline_ms,
                "measured_ms": r.measured_ms,
                "delta_ms": r.delta_ms,
                "delta_pct": r.delta_pct,
                "omm_states": r.parsed.omm_states,
                "anyhit_max": r.parsed.anyhit_max,
                "used_summaries": r.parsed.used_summary_count,
                "total_summaries": r.parsed.summary_count,
                "pt_kernel_ms": round(r.parsed.pt_kernel_ms, 3),
                "selection_reason": r.parsed.selection_reason,
                "kernels_ms": r.parsed.tracked_kernels,
                "failures": r.failures,
            }
            for r in results
        ]
        print(json.dumps(payload, indent=2))
    else:
        for r in results:
            print(format_result_table(r))

    all_passed = all(r.passed for r in results) if not args.update_baseline else all(
        r.parsed.frame_ms is not None and not [f for f in r.failures if not f.startswith("frame regression:")]
        for r in results
    )
    return 0 if all_passed else 1


if __name__ == "__main__":
    sys.exit(main())
