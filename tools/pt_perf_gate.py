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
from dataclasses import dataclass, field
import json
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
SER_LINE_RE = re.compile(r"vulkan: lt2:.*SER pipeline active\b.*", re.IGNORECASE)
OMM_TOKEN_RE = re.compile(r"\bomm=(on|off)\b", re.IGNORECASE)
PT_STATS_ANYHIT_RE = re.compile(r"vulkan: pt_stats:.*\banyhit=(\d+)\s*\(glass=(\d+)\)")

TRACKED_KERNEL_BUCKETS: tuple[str, ...] = (
    "DLSS RR",
    "lt2_pt_ser_bounce.rgen",
    "lt2_pt_wf_di_*",
    "lt2_visbuf_shade",
    "lt2_pt_volume.comp",
    "lt2_reflect_water_*",
)

MANDATORY_ENV: dict[str, str] = {
    "HALO_DEMO_RECORD": "false",
    "HALO_MAP_CACHE_MEGABYTES": "0",
    "SDL_VIDEO_DRIVER": "offscreen",
    "HALO_KERNEL_TIMES": "1",
    "HALO_PT_STATS": "1",
}


@dataclass
class KernelSummary:
    first_frame: int
    last_frame: int
    timed_frames: int
    timed_ms: float
    span_ms: float
    gap_ms: float
    measured_ms: float | None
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
    # Strip leading owner prefix (e.g. "LT2 ", "AO ") while keeping "DLSS RR" intact.
    stripped = label.strip()
    if stripped.startswith("DLSS RR") or stripped == "DLSS":
        return "DLSS RR"
    token = stripped
    if token.startswith("LT2 "):
        token = token[4:]
    elif token.startswith("AO "):
        token = token[3:]
    # Strip specialization suffix "@<hex>"
    base = token.split("@", 1)[0]

    if base == "lt2_pt_ser_bounce.rgen":
        return "lt2_pt_ser_bounce.rgen"
    if base.startswith("lt2_pt_wf_di_"):
        return "lt2_pt_wf_di_*"
    if base == "lt2_visbuf_shade" or base.startswith("lt2_visbuf_shade"):
        return "lt2_visbuf_shade"
    if base == "lt2_pt_volume.comp":
        return "lt2_pt_volume.comp"
    if base.startswith("lt2_reflect_water") or base == "lt2_pt_ser_water.rgen":
        return "lt2_reflect_water_*"
    return None


def parse_host_log(text: str, from_frame: int = 60) -> ParsedHostLog:
    """Parse `host.log` text for GPU frame/kernel timings, SER OMM status, and pt_stats anyhit."""
    summaries: list[KernelSummary] = []
    ser_active = False
    omm_states: list[str] = []
    anyhit_samples: list[int] = []
    glass_samples: list[int] = []

    for line in text.splitlines():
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

    steady = [s for s in summaries if s.first_frame >= from_frame]
    used = steady if steady else summaries

    if not used:
        return ParsedHostLog(
            frame_ms=None,
            span_ms=None,
            measured_ms=None,
            summary_count=0,
            used_summary_count=0,
            tracked_kernels={k: 0.0 for k in TRACKED_KERNEL_BUCKETS},
            raw_kernels={},
            ser_active=ser_active,
            omm_states=omm_states,
            anyhit_samples=anyhit_samples,
            glass_anyhit_samples=glass_samples,
        )

    frame_ms = statistics.median(s.timed_ms for s in used)
    span_ms = statistics.median(s.span_ms for s in used)
    measured_vals = [s.measured_ms for s in used if s.measured_ms is not None]
    measured_ms = statistics.median(measured_vals) if measured_vals else None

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
        failures.append("no 'vulkan: kernel times:' summaries found in log")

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


def build_remote_shell_command(
    *,
    binary: str,
    width: int,
    height: int,
    render_scale: float,
    map_name: str,
    profile: str,
    frames: int,
) -> str:
    """Build a safe remote/local shell command enforcing $HOME/.cache save root and env flags."""
    save_root = save_root_for(profile, map_name, home_expr="$HOME")
    env_parts = [f"{k}={shlex.quote(v)}" for k, v in MANDATORY_ENV.items()]
    env_parts.extend(
        [
            f"HALO_WIDTH={int(width)}",
            f"HALO_HEIGHT={int(height)}",
            f"HALO_RENDER_SCALE={render_scale:.2f}",
            f"HALO_SAVE_ROOT={save_root}",
            f"HALO_PERF_FRAMES={int(frames)}",
        ]
    )
    env_str = " ".join(env_parts)
    log_path = f"{save_root}/host.log"
    return (
        f'mkdir -p "{save_root}" && '
        f'rm -f "{log_path}" && '
        f'{env_str} {shlex.quote(binary)} --map {shlex.quote(map_name)} --frames {int(frames)} '
        f'> "{log_path}" 2>&1; '
        f'cat "{log_path}"'
    )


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
        lines.append(
            f"  summaries: {result.parsed.used_summary_count}/{result.parsed.summary_count} used "
            f"(span {result.parsed.span_ms:.3f} ms)"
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
        lines.append(f"    {bucket:<26s} {val:7.3f} ms")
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
    p.add_argument("--binary", default="$HOME/Applications/OpenH1/bin/openh1", help="Path to openh1 binary")
    p.add_argument("--frames", type=int, default=180, help="Frames to capture in live mode")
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
                shell_cmd = build_remote_shell_command(
                    binary=args.binary,
                    width=int(host_cfg["width"]),
                    height=int(host_cfg["height"]),
                    render_scale=float(prof_cfg["render_scale"]),
                    map_name=map_name,
                    profile=profile,
                    frames=args.frames,
                )
                cmd = ["ssh", ssh_host, shell_cmd] if ssh_host else ["bash", "-lc", shell_cmd]
                proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                parsed = parse_host_log(proc.stdout, from_frame=args.from_frame)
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
