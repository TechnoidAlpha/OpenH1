#!/usr/bin/env python3
"""Dual-rig benchmark & screenshot runner for GOAT H1 Path Tracing.

Runs verified F8 playtest scenes headlessly on 5900x.fabric (RTX 4090) and/or
omarchy.fabric (Radeon 8060S) over fish-safe SSH (`bash -lc`), collecting
steady-state GPU timing, span ms, estimated FPS, top 6 Vulkan kernels, any
HALO_PT_STATS diagnostic block, and optional PNG screenshots + summary.json.

Pure Python 3 standard library only (includes a fast stdlib BMP->PNG encoder).

Examples:
    tools/pt_rig_bench.py --rig 5900x --scenes c40_hall,b30_beach,bloodgulch
    tools/pt_rig_bench.py --rig both --out /tmp/bench_wave27
    tools/pt_rig_bench.py --rig 5900x --env HALO_PT_STATS=1 --scenes c40_hall,c40_door
    tools/pt_rig_bench.py --rig 5900x --compare /tmp/bench_base/summary.json --out /tmp/bench_new
    tools/pt_rig_bench.py --compare /tmp/bench_base/summary.json --against /tmp/bench_new/summary.json
"""

from __future__ import annotations

import argparse
import base64
import concurrent.futures
import datetime
import json
import math
import os
import re
import shlex
import statistics
import struct
import subprocess
import sys
import time
import zlib
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Sequence, Tuple


# ---------- Constants & Canonical Rig Defaults

DEFAULT_RIG_HOSTS: Dict[str, str] = {
    "5900x": "5900x.fabric",
    "omarchy": "omarchy.fabric",
}

DEFAULT_RIG_BINS: Dict[str, str] = {
    "5900x": "/home/paulhontz/goat-rig/builds/pt-beta2/build/linux_x86_64/halo",
    "omarchy": "/home/paulhontz/goat-rig/builds/pt-beta2/build/linux_x86_64/halo",
}

DEFAULT_RIG_AA: Dict[str, str] = {
    "5900x": "dlss",
    "omarchy": "fsr",
}

DEFAULT_SCENES: Tuple[str, ...] = ("c40_hall", "b30_beach", "bloodgulch")
DEFAULT_SIZE = "1920x1080"
DEFAULT_STEADY_FRAMES = 90
DEFAULT_KERNEL_TIMES = 1
FIXED_FRAME_TIME = 1.0 / 60.0        # 60 Hz deterministic simulation step (does not cap GPU FPS)
WARMUP_SIM_SECONDS = 2.0             # camera cues complete at 1.6s; steady-state starts at 2.0s
PLAYTEST_PROCESS_NAME = "openh1"
SSH_CONNECT_TIMEOUT = 8
MAX_NETWORK_TEST_CUES = 32


@dataclass(frozen=True)
class SceneSpec:
    """Verified F8 playtest camera pose & map configuration."""
    name: str
    mode: str           # "campaign" | "local"
    map_name: str       # e.g. "c40", "b30", "bloodgulch", "a50"
    bsp: int
    camera: str         # exact debug_camera_set string: "x y z yaw pitch roll fov"
    source_report: str
    description: str
    warmup_s: float = WARMUP_SIM_SECONDS
    frame_time: float = FIXED_FRAME_TIME


CANONICAL_SCENES: Dict[str, SceneSpec] = {
    "c40_hall": SceneSpec(
        name="c40_hall",
        mode="campaign",
        map_name="c40",
        bsp=2,
        camera="363.484 -679.128 75.103 94.0 21.4 -0.0 70.0",
        source_report="F8 2026-12-18_11.31.02",
        description="c40 BSP 2 interior hall (low-FPS playtest pose)",
    ),
    "c40_door": SceneSpec(
        name="c40_door",
        mode="campaign",
        map_name="c40",
        bsp=2,
        camera="364.276 -692.808 74.451 114.8 3.7 0.0 70.0",
        source_report="F8 2026-12-18_11.30.20",
        description="c40 BSP 2 doorway floor reflection pose",
    ),
    "b30_beach": SceneSpec(
        name="b30_beach",
        mode="campaign",
        map_name="b30",
        bsp=0,
        camera="-63.105 23.100 2.018 265.2 -14.1 0.0 70.0",
        source_report="F8 2026-12-18_11.24.27",
        description="b30 BSP 0 sunlit beach ground pose",
        # The standard warm-up: b30's Pelican cutscene takes the camera back from the cue after
        # about 5 s of the level, so a longer warm-up measures and pictures the cutscene's ocean.
    ),
    "bloodgulch": SceneSpec(
        name="bloodgulch",
        mode="local",
        map_name="bloodgulch",
        bsp=0,
        camera="98.800 -149.307 0.711 272.0 13.4 -0.0 70.0",
        source_report="F8 2026-12-18_11.26.59",
        description="Blood Gulch BSP 0 base exterior pose",
    ),
    "a50_shield": SceneSpec(
        name="a50_shield",
        mode="campaign",
        map_name="a50",
        bsp=0,
        camera="21.076 -15.752 90.018 210.6 -5.7 0.0 8.7",
        source_report="F8 2026-12-18_11.33.52",
        description="a50 BSP 0 Covenant shield zoom pose (8.7 deg FOV)",
    ),
}

BASE_HEADLESS_ENV: Dict[str, str] = {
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
    # PT defaults (Mode 2 GPU-driven VisBuf)
    "HALO_GRAPHICS": "enhanced",
    "HALO_DYNAMIC_LIGHTS": "enhanced",
    "HALO_HDR": "on",
    "HALO_RAY_TRACED_LIGHTING": "1",
    "HALO_PT": "1",
    "HALO_PT_VISBUF": "1",
    "HALO_VULKAN_STATS": "1",
    "HALO_GPU_STATS": "1",
    # Non-negotiable safety invariants (also re-enforced after user --env overrides)
    "HALO_DEMO_RECORD": "false",
    "HALO_SKIP_CINEMATICS": "1",
}


# ---------- Compiled Log Regexes

RE_VULKAN_GPU = re.compile(r"vulkan:\s+GPU\s+\d+\s+of\s+\d+:\s+(?P<name>[^(\n]+?)\s*\(")

RE_KERNEL_SUMMARY = re.compile(
    r"vulkan:\s+kernel\s+times:\s+frames\s+(?P<first>\d+)\s+to\s+(?P<last>\d+)\s+"
    r"\((?P<timed_frames>\d+)\s+timed\),\s+"
    r"timed\s+(?P<timed_ms>[\d.]+)\s+ms\s+a\s+frame,\s+"
    r"span\s+(?P<span_ms>[\d.]+)\s+ms,\s+"
    r"between\s+submissions\s+(?P<between_ms>[\d.]+)\s+ms,\s+"
    r"measured\s+(?:(?P<measured_ms>[\d.]+)\s+ms\s+\((?P<timed_pct>[\d.]+)%\s+timed\)|none),\s+"
    r"(?P<timestamps>[\d.]+)\s+timestamps\s+a\s+frame"
)

RE_KERNEL_LINE = re.compile(
    r"vulkan:\s+kernel\s+time:\s+(?P<ms>[\d.]+)\s+ms,\s+(?P<per_frame>[\d.]+)\s+a\s+frame,\s+(?P<label>.+?)\s*$"
)

RE_VULKAN_STATS = re.compile(
    r"vulkan:\s+(?P<frames>\d+)\s+frames:.*?"
    r"GPU\s+(?P<gpu_ms>[\d.]+)\s+ms\s+a\s+frame,\s+"
    r"(?P<frame_ms>[\d.]+)\s+ms\s+between\s+frames"
)

RE_CAMERA_CUE_LOG = re.compile(r"network\s+test:\s+cue\s+at\s+tick\s+\d+:\s+debug_camera_set\b")

RE_PT_STATS_START = re.compile(
    r"(?:HALO_PT_STATS|\bpt_stats\b|\bpt\s+stats\b|PT_STATS)",
    re.IGNORECASE,
)

ERROR_PATTERNS: Tuple[Tuple[str, re.Pattern[str]], ...] = (
    ("host_fatal", re.compile(r"(?:^|\s)fatal:\s+", re.IGNORECASE)),
    ("host_error", re.compile(r"halo-host:\s+error:\s+")),
    ("vk_error", re.compile(r"\bVK_ERROR_[A-Z0-9_]+\b")),
    ("gpu_hang", re.compile(r"the\s+GPU\s+has\s+not\s+passed\s+serial")),
    ("crash_signal", re.compile(r"(?:guest\s+abort:|\bSIGSEGV\b|\bSIGABRT\b|\bSIGBUS\b|Segmentation\s+fault)")),
    ("assertion", re.compile(r"(?:assertion\s+failed|Assertion\s+`.+'\s+failed)", re.IGNORECASE)),
    ("map_missing", re.compile(r"map\s+missing:")),
)

BENIGN_ERROR_EXCLUSIONS: Tuple[re.Pattern[str], ...] = (
    re.compile(r"SDL_CreateWindow\s+with\s+Vulkan\s+failed.*the\s+frames\s+are\s+drawn\s+and\s+not\s+shown"),
    re.compile(r"warning:\s+vulkan:\s+pipeline\s+missed\s+map\s+preparation"),
)


# ---------- Pure-Stdlib BMP -> PNG Converter

def _png_chunk(tag: bytes, data: bytes) -> bytes:
    crc = zlib.crc32(tag + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)


def bmp_bytes_to_png_bytes(bmp: bytes) -> bytes:
    """Convert an uncompressed 24-bit BGR or 32-bit BGRA BMP to RGB PNG using stdlib only."""
    if len(bmp) < 54 or bmp[:2] != b"BM":
        raise ValueError("Not a valid BMP file")
    pixel_offset = struct.unpack_from("<I", bmp, 10)[0]
    width, height_signed = struct.unpack_from("<ii", bmp, 18)
    bpp = struct.unpack_from("<H", bmp, 28)[0]
    compression = struct.unpack_from("<I", bmp, 30)[0]
    if width <= 0 or height_signed == 0:
        raise ValueError(f"Invalid BMP dimensions: {width}x{height_signed}")
    if bpp not in (24, 32) or compression not in (0, 3):
        raise ValueError(f"Unsupported BMP format: bpp={bpp}, compression={compression}")

    height = abs(height_signed)
    top_down = height_signed < 0
    bytes_pp = bpp // 8
    src_stride = ((width * bytes_pp + 3) // 4) * 4
    row_rgb_len = width * 3

    scanlines = bytearray((1 + row_rgb_len) * height)
    dst_stride = 1 + row_rgb_len
    for y in range(height):
        src_y = y if top_down else (height - 1 - y)
        src_start = pixel_offset + src_y * src_stride
        row = bmp[src_start : src_start + width * bytes_pp]
        dst_start = y * dst_stride
        scanlines[dst_start] = 0  # PNG filter type 0 (None)
        scanlines[dst_start + 1 : dst_start + dst_stride : 3] = row[2::bytes_pp]
        scanlines[dst_start + 2 : dst_start + dst_stride : 3] = row[1::bytes_pp]
        scanlines[dst_start + 3 : dst_start + dst_stride : 3] = row[0::bytes_pp]

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)  # 8-bit RGB
    idat = zlib.compress(bytes(scanlines), level=3)
    return (
        b"\x89PNG\r\n\x1a\n"
        + _png_chunk(b"IHDR", ihdr)
        + _png_chunk(b"IDAT", idat)
        + _png_chunk(b"IEND", b"")
    )


def convert_bmp_to_png(bmp_path: Path, png_path: Path) -> Path:
    """Convert a BMP file on disk to a PNG file using pure Python stdlib."""
    png_path.parent.mkdir(parents=True, exist_ok=True)
    png_path.write_bytes(bmp_bytes_to_png_bytes(bmp_path.read_bytes()))
    return png_path


# Compact inline pure-stdlib Python snippet for remote BMP -> PNG conversion before scp.
REMOTE_BMP_TO_PNG_PY = (
    "import struct,sys,zlib\n"
    "src,dst=sys.argv[1],sys.argv[2]\n"
    "b=open(src,'rb').read()\n"
    "off=struct.unpack_from('<I',b,10)[0]\n"
    "w,hs=struct.unpack_from('<ii',b,18)\n"
    "bpp=struct.unpack_from('<H',b,28)[0]\n"
    "h=abs(hs);td=hs<0;pp=bpp//8;st=((w*pp+3)//4)*4;ds=1+w*3\n"
    "out=bytearray(ds*h)\n"
    "for y in range(h):\n"
    " sy=y if td else h-1-y\n"
    " r=b[off+sy*st:off+sy*st+w*pp];d=y*ds;out[d]=0\n"
    " out[d+1:d+ds:3]=r[2::pp];out[d+2:d+ds:3]=r[1::pp];out[d+3:d+ds:3]=r[0::pp]\n"
    "def ck(t,d): return struct.pack('>I',len(d))+t+d+struct.pack('>I',zlib.crc32(t+d)&0xffffffff)\n"
    "png=b'\\x89PNG\\r\\n\\x1a\\n'+ck(b'IHDR',struct.pack('>IIBBBBB',w,h,8,2,0,0,0))"
    "+ck(b'IDAT',zlib.compress(bytes(out),3))+ck(b'IEND',b'')\n"
    "open(dst,'wb').write(png)\n"
)


# ---------- SSH & Rig Safety Helpers

class RigOfflineError(RuntimeError):
    """Raised when a remote rig cannot be reached over SSH."""


class PlaytestActiveError(RuntimeError):
    """Raised when `openh1` is actively running on 5900x.fabric."""


def resolve_rig_host(rig: str) -> str:
    """Resolve rig name to SSH target, honoring ~/.config/goat-rig/hosts if present."""
    hosts = dict(DEFAULT_RIG_HOSTS)
    cfg = Path.home() / ".config" / "goat-rig" / "hosts"
    if cfg.is_file():
        try:
            for line in cfg.read_text(encoding="utf-8", errors="replace").splitlines():
                stripped = line.strip()
                if not stripped or stripped.startswith("#"):
                    continue
                parts = stripped.split()
                if len(parts) == 2:
                    hosts[parts[0]] = parts[1]
        except OSError:
            pass
    return hosts.get(rig, rig)


def build_remote_bash_command(script: str) -> str:
    """Wrap any remote script in `bash -lc '...'` (fish-safe on 5900x.fabric)."""
    if re.fullmatch(r"[A-Za-z0-9_./:= -]+", script):
        return f"bash -lc '{script}'"
    payload = base64.b64encode(script.encode("utf-8")).decode("ascii")
    return f"bash -lc 'echo {payload} | base64 -d | bash'"


def ssh_run(
    host: str,
    script: str,
    *,
    timeout: int = 30,
    runner: Callable[..., subprocess.CompletedProcess[str]] = subprocess.run,
) -> subprocess.CompletedProcess[str]:
    """Execute a bash script over non-interactive SSH wrapped in `bash -lc`."""
    cmd = [
        "ssh",
        "-o", "BatchMode=yes",
        "-o", f"ConnectTimeout={SSH_CONNECT_TIMEOUT}",
        "-o", "ServerAliveInterval=15",
        "-o", "ServerAliveCountMax=3",
        host,
        build_remote_bash_command(script),
    ]
    return runner(cmd, capture_output=True, text=True, timeout=timeout, check=False)


def check_rig_ready(
    rig: str,
    host: str,
    *,
    runner: Callable[..., subprocess.CompletedProcess[str]] = subprocess.run,
) -> None:
    """Verify SSH reachability and (on 5900x) ensure `openh1` is NOT running.

    Raises:
        PlaytestActiveError: if `openh1` is running on 5900x.fabric.
        RigOfflineError: if the rig cannot be reached over SSH.
    """
    if rig == "5900x":
        try:
            res = ssh_run(host, f"pgrep -x {PLAYTEST_PROCESS_NAME}", timeout=SSH_CONNECT_TIMEOUT + 10, runner=runner)
        except subprocess.TimeoutExpired as exc:
            raise RigOfflineError(f"{host}: SSH timed out after {exc.timeout}s") from exc
        if res.returncode == 0:
            pids = ", ".join(res.stdout.split()) or "unknown"
            raise PlaytestActiveError(
                f"Live playtest detected on {rig} ({host}): "
                f"`{PLAYTEST_PROCESS_NAME}` is running (PID(s): {pids}). Aborting cleanly."
            )
        if res.returncode == 1:
            return  # pgrep exit 1 = no openh1 running -> safe to proceed
        detail = (res.stderr or res.stdout or f"exit {res.returncode}").strip()
        raise RigOfflineError(f"{host}: unreachable or check failed (exit {res.returncode}): {detail}")

    # For omarchy (or any other rig): quick reachability check via bash -lc
    try:
        res = ssh_run(host, "true", timeout=SSH_CONNECT_TIMEOUT + 10, runner=runner)
    except subprocess.TimeoutExpired as exc:
        raise RigOfflineError(f"{host}: SSH timed out after {exc.timeout}s") from exc
    if res.returncode != 0:
        detail = (res.stderr or res.stdout or f"exit {res.returncode}").strip()
        raise RigOfflineError(f"{host}: unreachable (exit {res.returncode}): {detail}")


# ---------- Cues, Timing, & Environment Builder

def resolve_aa_env(rig: str, aa_mode: str) -> Tuple[str, Dict[str, str]]:
    """Resolve --aa {auto,dlss,fsr,smaa} into (effective_mode, HALO_* env vars).

    Uses port_config.c's exact settings:
    - dlss: HALO_TEMPORAL_AA=dlss, HALO_RENDER_SCALE=0 (Auto: 0.67 Quality <=1440p, 0.50 Performance at 4K)
    - fsr:  HALO_TEMPORAL_AA=fsr,  HALO_RENDER_SCALE=0 (Auto: 0.67 Quality <=1440p, 0.50 Performance at 4K)
    - smaa: HALO_TEMPORAL_AA=off,  HALO_ANTI_ALIASING=smaa, HALO_RENDER_SCALE=1.0
    """
    effective = DEFAULT_RIG_AA.get(rig, "smaa") if aa_mode == "auto" else aa_mode
    if effective == "dlss":
        return "dlss", {
            "HALO_TEMPORAL_AA": "dlss",
            "HALO_RENDER_SCALE": "0",
        }
    if effective == "fsr":
        return "fsr", {
            "HALO_TEMPORAL_AA": "fsr",
            "HALO_RENDER_SCALE": "0",
        }
    if effective == "smaa":
        return "smaa", {
            "HALO_TEMPORAL_AA": "off",
            "HALO_ANTI_ALIASING": "smaa",
            "HALO_RENDER_SCALE": "1.0",
        }
    raise ValueError(f"Unknown --aa mode: {aa_mode!r}")


def compute_timing(
    scene: SceneSpec,
    *,
    frames: Optional[int],
    seconds: Optional[float],
) -> Tuple[float, float, float, int]:
    """Return (shot_at_sim_seconds, warmup_sim_seconds, frame_time, exit_after_wall_seconds).

    - Standard scenes (frame_time=1/60, warmup_s=2.0): default frames=90 -> shot_at=3.5s (210 frames).
    - `--seconds S`: shot_at=max(warmup_s + 0.5, S) sim seconds.
    `HALO_SCREENSHOT_AT=<shot_at>,quit` exits cleanly the frame after saving the screenshot;
    `HALO_EXIT_AFTER` is only a safety ceiling so the process can never hang.
    """
    warmup_s = scene.warmup_s
    frame_time = scene.frame_time
    if seconds is not None:
        if seconds <= 0:
            raise ValueError(f"--seconds must be positive, got {seconds}")
        shot_at = max(warmup_s + 0.5, float(seconds))
    else:
        steady_frames = DEFAULT_STEADY_FRAMES if frames is None else int(frames)
        if steady_frames < 1:
            raise ValueError(f"--frames must be >= 1, got {steady_frames}")
        shot_at = round(warmup_s + steady_frames * frame_time, 4)

    # Generous wall-clock safety ceiling (slower GPUs like 8060S can take ~40-60ms/frame + map load),
    # while normal runs exit immediately via HALO_SCREENSHOT_AT=<shot_at>,quit.
    total_frames = max(120, int(math.ceil(shot_at / frame_time)))
    exit_after = max(45, int(math.ceil(total_frames * 0.12 + 30)))
    return shot_at, warmup_s, frame_time, exit_after


def build_scene_cues(scene: SceneSpec) -> List[Tuple[float, str]]:
    """Build deterministic HaloScript cues with all campaign & cutscene safety guards.

    Note: Halo's network_test.c wraps each cue line in `(...)` automatically, so
    top-level calls like `begin ...` must NOT have outer parentheses.
    """
    clear_cutscene = "begin (cinematic_stop) (camera_control false) (cinematic_show_letterbox false)"
    cues: List[Tuple[float, str]] = [
        (0.1, "object_cannot_take_damage (players)"),
        (0.1, "show_hud 0"),
        (0.1, "ai_erase_all"),
        (0.2, clear_cutscene),
    ]
    if scene.bsp != 0:
        cues.extend([
            (0.5, f"switch_bsp {scene.bsp}"),
            (0.8, "ai_erase_all"),
            (0.9, clear_cutscene),
        ])
    cam_cmd = f'debug_camera_set "{scene.camera}"'
    cues.append((1.1, cam_cmd))
    # Re-assert cutscene clear & camera lock after first second so map scripts cannot steal view
    cues.append((1.4, clear_cutscene))
    cues.append((1.6, cam_cmd))

    # For maps with longer opening intros (e.g. b30 Pelican drop), re-assert after intro settles
    if scene.warmup_s > 2.5:
        cues.extend([
            (round(scene.warmup_s - 1.5, 2), "ai_erase_all"),
            (round(scene.warmup_s - 1.2, 2), clear_cutscene),
            (round(scene.warmup_s - 1.0, 2), cam_cmd),
        ])

    cues.sort(key=lambda item: item[0])
    if len(cues) > MAX_NETWORK_TEST_CUES:
        raise ValueError(f"Scene {scene.name} generated {len(cues)} cues (max {MAX_NETWORK_TEST_CUES})")
    return cues


def build_scene_env(
    scene: SceneSpec,
    *,
    rig: str = "5900x",
    aa_mode: str = "auto",
    shot_dir: str,
    frame_log_path: str,
    data_root: str,
    save_root: str,
    config_file: str,
    size: str,
    shot_at_s: float,
    frame_time: float,
    exit_after_s: int,
    kernel_times: int,
    user_env: Dict[str, str],
) -> Dict[str, str]:
    """Assemble verified HALO_* environment variables with strict safety invariants."""
    env: Dict[str, str] = dict(BASE_HEADLESS_ENV)
    _, aa_env = resolve_aa_env(rig, aa_mode)
    env.update(aa_env)
    env["HALO_WINDOW_SIZE"] = size
    env["HALO_DATA_ROOT"] = data_root
    env["HALO_SAVE_ROOT"] = save_root
    env["HALO_CONFIG_FILE"] = config_file
    env["HALO_SCREENSHOT_DIR"] = shot_dir
    env["HALO_FRAME_LOG"] = frame_log_path
    env["HALO_FRAME_TIME"] = f"{frame_time:.10f}"
    env["HALO_EXIT_AFTER"] = str(exit_after_s)
    if kernel_times > 0:
        env["HALO_KERNEL_TIMES"] = str(kernel_times)

    if scene.mode == "campaign":
        env["HALO_NETWORK_TEST"] = f"campaign:levels\\{scene.map_name}\\{scene.map_name}"
        env["HALO_NETWORK_TEST_START"] = "2"
    elif scene.mode == "local":
        env["HALO_NETWORK_TEST"] = f"local:{scene.map_name}:slayer"
        env["HALO_NETWORK_TEST_START"] = "2"
        env["HALO_BOTS"] = "0"
    else:
        raise ValueError(f"Unsupported scene mode: {scene.mode}")

    cues = build_scene_cues(scene)
    env["HALO_NETWORK_TEST_CUES"] = "|".join(f"{t:g} {cmd}" for t, cmd in cues)
    env["HALO_SCREENSHOT_AT"] = f"{shot_at_s:g},quit"

    # Apply user --env overrides
    env.update(user_env)

    # Re-enforce non-negotiable safety invariants unconditionally
    env["HALO_DEMO_RECORD"] = "false"
    env["HALO_SKIP_CINEMATICS"] = "1"
    return env


# ---------- Log & Frame Log Parsing

def percentile(values: Sequence[float], frac: float) -> Optional[float]:
    if not values:
        return None
    ordered = sorted(float(v) for v in values)
    pos = frac * (len(ordered) - 1)
    lo = int(math.floor(pos))
    hi = min(lo + 1, len(ordered) - 1)
    return ordered[lo] + (ordered[hi] - ordered[lo]) * (pos - lo)


def parse_frame_log(text: str, warmup_seconds: float = WARMUP_SIM_SECONDS) -> Dict[str, Any]:
    """Parse HALO_FRAME_LOG rows after warmup_seconds into steady-state GPU ms stats."""
    gpu_ms: List[float] = []
    frame_ms: List[float] = []
    all_gpu_ms: List[float] = []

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
        except ValueError:
            continue
        if g_us >= 0:
            all_gpu_ms.append(g_us / 1000.0)
        if sec < warmup_seconds:
            continue
        if f_us > 0:
            frame_ms.append(f_us / 1000.0)
        if g_us >= 0:
            gpu_ms.append(g_us / 1000.0)

    series = gpu_ms if gpu_ms else all_gpu_ms
    return {
        "steady_frames": len(gpu_ms),
        "total_frames": len(all_gpu_ms),
        "gpu_ms_median": round(percentile(series, 0.50), 3) if series else None,
        "gpu_ms_p95": round(percentile(series, 0.95), 3) if series else None,
        "gpu_ms_mean": round(sum(series) / len(series), 3) if series else None,
        "frame_ms_median": round(percentile(frame_ms, 0.50), 3) if frame_ms else None,
    }


def extract_pt_stats_blocks(log_text: str) -> List[str]:
    """Extract any HALO_PT_STATS / pt stats diagnostic blocks from a run log."""
    lines = log_text.splitlines()
    blocks: List[str] = []
    i = 0
    n = len(lines)
    while i < n:
        line = lines[i]
        if RE_PT_STATS_START.search(line):
            buf = [line.rstrip()]
            i += 1
            # Collect contiguous indented or matching continuation lines
            while i < n:
                nxt = lines[i]
                stripped = nxt.strip()
                if not stripped:
                    break
                if (
                    nxt.startswith((" ", "\t"))
                    or RE_PT_STATS_START.search(nxt)
                    or re.match(r"^(?:vulkan:\s{2,}|pt_stats[:\s]|pt\s+stats[:\s])", nxt, re.IGNORECASE)
                ):
                    buf.append(nxt.rstrip())
                    i += 1
                else:
                    break
            blocks.append("\n".join(buf))
            continue
        i += 1
    return blocks


def parse_scene_log(
    log_text: str,
    frame_log_text: Optional[str] = None,
    warmup_seconds: float = WARMUP_SIM_SECONDS,
) -> Dict[str, Any]:
    """Parse steady-state GPU ms, Span ms, Est FPS, Top 6 Kernels, and HALO_PT_STATS."""
    gpu_device: Optional[str] = None
    kernel_summaries: List[Dict[str, Any]] = []
    vulkan_stats_gpu: List[float] = []
    last_camera_cue_line = -1
    errors: List[Dict[str, Any]] = []

    for line_no, raw_line in enumerate(log_text.splitlines(), start=1):
        line = raw_line.rstrip("\r\n")
        if not line:
            continue

        if gpu_device is None:
            m_gpu = RE_VULKAN_GPU.search(line)
            if m_gpu:
                gpu_device = m_gpu.group("name").strip()

        if RE_CAMERA_CUE_LOG.search(line):
            last_camera_cue_line = line_no

        m_ks = RE_KERNEL_SUMMARY.search(line)
        if m_ks:
            measured_raw = m_ks.group("measured_ms")
            kernel_summaries.append({
                "line": line_no,
                "first_frame": int(m_ks.group("first")),
                "last_frame": int(m_ks.group("last")),
                "timed_frames": int(m_ks.group("timed_frames")),
                "timed_ms": float(m_ks.group("timed_ms")),
                "span_ms": float(m_ks.group("span_ms")),
                "between_ms": float(m_ks.group("between_ms")),
                "measured_ms": float(measured_raw) if measured_raw is not None else None,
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

        m_vk = RE_VULKAN_STATS.search(line)
        if m_vk:
            vulkan_stats_gpu.append(float(m_vk.group("gpu_ms")))
            continue

        if not any(exc.search(line) for exc in BENIGN_ERROR_EXCLUSIONS):
            for kind, pat in ERROR_PATTERNS:
                if pat.search(line):
                    errors.append({"line": line_no, "kind": kind, "text": line.strip()})
                    break

    # Select steady-state kernel summaries:
    # Prefer summaries logged strictly after the final debug_camera_set cue.
    # If >=2 summaries exist after the cue, drop the first one (which may overlap the camera jump).
    if last_camera_cue_line > 0:
        post_cam = [s for s in kernel_summaries if s["line"] > last_camera_cue_line]
    else:
        post_cam = []

    if len(post_cam) >= 2:
        steady = post_cam[1:]
    elif len(post_cam) == 1:
        steady = post_cam
    elif len(kernel_summaries) >= 3:
        steady = kernel_summaries[len(kernel_summaries) // 2 :]
    else:
        steady = kernel_summaries

    frame_stats = parse_frame_log(frame_log_text, warmup_seconds=warmup_seconds) if frame_log_text else {}

    # Aggregate steady-state kernel breakdown (median across steady summaries)
    all_kernels: Dict[str, Dict[str, float]] = {}
    if steady:
        labels = sorted({lbl for s in steady for lbl in s["kernels"]})
        for lbl in labels:
            ms_vals = [s["kernels"].get(lbl, (0.0, 0.0))[0] for s in steady]
            cnt_vals = [s["kernels"].get(lbl, (0.0, 0.0))[1] for s in steady]
            all_kernels[lbl] = {
                "ms": round(statistics.median(ms_vals), 3),
                "per_frame": round(sum(cnt_vals) / len(cnt_vals), 2),
            }

    sorted_kernels = sorted(all_kernels.items(), key=lambda kv: (-kv[1]["ms"], kv[0]))
    top_6_kernels = [
        {"label": lbl, "ms": info["ms"], "per_frame": info["per_frame"]}
        for lbl, info in sorted_kernels[:6]
    ]

    measured_vals = [s["measured_ms"] for s in steady if s["measured_ms"] is not None]
    timed_vals = [s["timed_ms"] for s in steady]
    span_vals = [s["span_ms"] for s in steady]

    timed_ms = round(statistics.median(timed_vals), 3) if timed_vals else None
    span_ms = round(statistics.median(span_vals), 3) if span_vals else None
    measured_ms = round(statistics.median(measured_vals), 3) if measured_vals else None

    # Best Total GPU ms: steady measured_ms > frame_log steady median > steady timed_ms > vulkan_stats
    gpu_ms: Optional[float] = None
    gpu_ms_source = "none"
    if measured_ms is not None:
        gpu_ms = measured_ms
        gpu_ms_source = "kernel_times_measured"
    elif frame_stats.get("gpu_ms_median") is not None:
        gpu_ms = float(frame_stats["gpu_ms_median"])
        gpu_ms_source = "frame_log_median"
    elif timed_ms is not None:
        gpu_ms = timed_ms
        gpu_ms_source = "kernel_times_timed"
    elif vulkan_stats_gpu:
        gpu_ms = round(vulkan_stats_gpu[-1], 3)
        gpu_ms_source = "vulkan_stats"

    fps_denom = gpu_ms if (gpu_ms is not None and gpu_ms > 0) else (span_ms if (span_ms and span_ms > 0) else None)
    est_fps = round(1000.0 / fps_denom, 1) if fps_denom else None

    pt_stats_blocks = extract_pt_stats_blocks(log_text)

    return {
        "gpu_device": gpu_device,
        "gpu_ms": gpu_ms,
        "gpu_ms_source": gpu_ms_source,
        "span_ms": span_ms,
        "timed_ms": timed_ms,
        "est_fps": est_fps,
        "frame_log_gpu_ms_median": frame_stats.get("gpu_ms_median"),
        "frame_log_gpu_ms_p95": frame_stats.get("gpu_ms_p95"),
        "frame_log_frames": frame_stats.get("steady_frames", 0),
        "steady_summaries": len(steady),
        "total_summaries": len(kernel_summaries),
        "top_kernels": top_6_kernels,
        "all_kernels": all_kernels,
        "pt_stats_blocks": pt_stats_blocks,
        "errors": errors,
        "error_count": len(errors),
    }


# ---------- Remote Execution Engine

def build_remote_scene_script(
    scene: SceneSpec,
    *,
    rig: str,
    aa_mode: str,
    remote_bin: str,
    remote_scene_dir: str,
    size: str,
    shot_at_s: float,
    frame_time: float,
    exit_after_s: int,
    kernel_times: int,
    user_env: Dict[str, str],
    want_png: bool,
) -> str:
    """Generate a self-contained bash script to run one scene on a remote rig."""
    data_dir = f"{remote_scene_dir}/data"
    save_dir = f"{remote_scene_dir}/saves"
    shot_dir = f"{remote_scene_dir}/shots"
    out_dir = f"{remote_scene_dir}/out"
    config_file = f"{remote_scene_dir}/config.toml"
    frame_log = f"{out_dir}/frames.log"
    run_log = f"{out_dir}/run.log"

    env = build_scene_env(
        scene,
        rig=rig,
        aa_mode=aa_mode,
        shot_dir=shot_dir,
        frame_log_path=frame_log,
        data_root=data_dir,
        save_root=save_dir,
        config_file=config_file,
        size=size,
        shot_at_s=shot_at_s,
        frame_time=frame_time,
        exit_after_s=exit_after_s,
        kernel_times=kernel_times,
        user_env=user_env,
    )

    lines: List[str] = [
        "set -uo pipefail",
        f"BIN={shlex.quote(remote_bin)}",
        'if [ ! -x "$BIN" ]; then echo "pt_rig_bench: remote binary not executable: $BIN" >&2; exit 127; fi',
        f"mkdir -p {shlex.quote(data_dir)} {shlex.quote(save_dir)} {shlex.quote(shot_dir)} {shlex.quote(out_dir)}",
        # Discover Xbox maps directory cleanly without touching user saves/demos
        'BIN_DIR="$(dirname "$BIN")"',
        'REPO_ROOT="$(cd "$BIN_DIR/../.." 2>/dev/null && pwd || true)"',
        'MAPS_SRC=""',
        'for cand in "${HALO_MAPS_DIR:-}" "$HOME/goat-rig/maps" "$HOME/halo-x86-maps/maps" '
        '"$REPO_ROOT/assets/maps" "$HOME/Applications/OpenH1/share/openh1/maps"; do',
        '  if [ -n "$cand" ] && [ -d "$cand" ]; then MAPS_SRC="$cand"; break; fi',
        "done",
        'if [ -z "$MAPS_SRC" ]; then echo "pt_rig_bench: no Halo maps directory found on host" >&2; exit 126; fi',
        f'ln -sfn "$MAPS_SRC" {shlex.quote(data_dir)}/maps',
        'if [ -n "$REPO_ROOT" ] && [ -d "$REPO_ROOT/port/assets/menus" ]; then '
        'export HALO_MENU_FILES="$REPO_ROOT/port/assets/menus"; fi',
        # Pick an ephemeral localhost UDP port so concurrent runs never collide
        "HALO_NET_PORT=$(python3 -c 'import socket; s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); "
        "s.bind((\"127.0.0.1\",0)); print(s.getsockname()[1])')",
        "export HALO_NET_PORT",
    ]

    for k, v in sorted(env.items()):
        lines.append(f"export {k}={shlex.quote(v)}")

    # Run with hard timeout guard slightly above HALO_EXIT_AFTER
    hard_timeout = int(exit_after_s + 25)
    lines.append(
        f'timeout -k 5 {hard_timeout} "$BIN" > {shlex.quote(run_log)} 2>&1; rc=$?'
    )

    if want_png:
        lines.append(
            f'if [ -f {shlex.quote(shot_dir)}/at0.bmp ]; then '
            f'python3 -c {shlex.quote(REMOTE_BMP_TO_PNG_PY)} '
            f'{shlex.quote(shot_dir)}/at0.bmp {shlex.quote(out_dir)}/shot.png; fi'
        )

    lines.append("exit $rc")
    return "\n".join(lines) + "\n"


def _scp_file(host: str, remote_path: str, local_path: Path, timeout: int = 30) -> bool:
    """Copy a single file from remote host via scp. Returns True on success."""
    local_path.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        "scp", "-q",
        "-o", "BatchMode=yes",
        "-o", f"ConnectTimeout={SSH_CONNECT_TIMEOUT}",
        f"{host}:{remote_path}",
        str(local_path),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, check=False)
    return res.returncode == 0 and local_path.is_file()


def _read_remote_text(host: str, remote_path: str, timeout: int = 20) -> str:
    """Read a remote text file over fish-safe SSH when not saving to --out."""
    res = ssh_run(host, f"if [ -f {shlex.quote(remote_path)} ]; then cat {shlex.quote(remote_path)}; fi", timeout=timeout)
    return res.stdout if res.returncode == 0 else ""


def run_rig(
    rig: str,
    *,
    host: str,
    remote_bin: str,
    aa_mode: str,
    scenes: Sequence[SceneSpec],
    size: str,
    frames: Optional[int],
    seconds: Optional[float],
    kernel_times: int,
    user_env: Dict[str, str],
    out_dir: Optional[Path],
    keep_tmp: bool,
) -> Dict[str, Any]:
    """Run all requested scenes sequentially on one rig, with safety checks & cleanup."""
    rig_t0 = time.monotonic()
    effective_aa, _ = resolve_aa_env(rig, aa_mode)
    result: Dict[str, Any] = {
        "rig": rig,
        "host": host,
        "binary": remote_bin,
        "binary_sha256": None,
        "aa": effective_aa,
        "status": "ok",
        "status_detail": "",
        "gpu_device": None,
        "wall_seconds": 0.0,
        "scenes": {},
    }

    # Pre-flight check: SSH reachability + (on 5900x) pgrep -x openh1 guard
    try:
        check_rig_ready(rig, host)
    except PlaytestActiveError as exc:
        result["status"] = "busy"
        result["status_detail"] = str(exc)
        result["wall_seconds"] = round(time.monotonic() - rig_t0, 2)
        return result
    except RigOfflineError as exc:
        result["status"] = "offline"
        result["status_detail"] = str(exc)
        result["wall_seconds"] = round(time.monotonic() - rig_t0, 2)
        return result

    remote_root = f"/tmp/pt_rig_bench_{os.getpid()}_{int(time.time())}_{rig}"
    created_tmp = False
    try:
        mk = ssh_run(host, f"mkdir -p {shlex.quote(remote_root)}", timeout=20)
        if mk.returncode != 0:
            detail = (mk.stderr or mk.stdout or f"exit {mk.returncode}").strip()
            result["status"] = "error"
            result["status_detail"] = f"Failed to create remote tmp dir {remote_root}: {detail}"
            return result
        created_tmp = True
        # The binary's hash names the build, shaders included (they are compiled into it), so that
        # a comparison can tell two captures of the same build apart from a change
        result["binary_sha256"] = remote_sha256(host, remote_bin)

        for scene in scenes:
            # Re-verify openh1 is still not running before every scene on 5900x
            if rig == "5900x":
                try:
                    check_rig_ready(rig, host)
                except PlaytestActiveError as exc:
                    result["status"] = "busy"
                    result["status_detail"] = str(exc)
                    break

            shot_at_s, warmup_s, frame_time, exit_after_s = compute_timing(
                scene, frames=frames, seconds=seconds
            )
            print(
                f"[pt_rig_bench] [{rig}] running {scene.name} "
                f"({scene.map_name}, BSP {scene.bsp}, aa={effective_aa}, shot@{shot_at_s:g}s)...",
                file=sys.stderr,
                flush=True,
            )

            remote_scene_dir = f"{remote_root}/{scene.name}"
            script = build_remote_scene_script(
                scene,
                rig=rig,
                aa_mode=aa_mode,
                remote_bin=remote_bin,
                remote_scene_dir=remote_scene_dir,
                size=size,
                shot_at_s=shot_at_s,
                frame_time=frame_time,
                exit_after_s=exit_after_s,
                kernel_times=kernel_times,
                user_env=user_env,
                want_png=(out_dir is not None),
            )

            scene_t0 = time.monotonic()
            timed_out = False
            proc_rc = -1
            proc_stderr = ""
            try:
                proc = ssh_run(host, script, timeout=exit_after_s + 50)
                proc_rc = proc.returncode
                proc_stderr = (proc.stderr or "").strip()
            except subprocess.TimeoutExpired:
                timed_out = True
                proc_rc = 124
                proc_stderr = f"SSH scene execution exceeded {exit_after_s + 50}s timeout"
            scene_wall = round(time.monotonic() - scene_t0, 2)

            remote_log_path = f"{remote_scene_dir}/out/run.log"
            remote_frames_path = f"{remote_scene_dir}/out/frames.log"
            remote_png_path = f"{remote_scene_dir}/out/shot.png"

            saved_log: Optional[str] = None
            saved_frames: Optional[str] = None
            saved_png: Optional[str] = None

            if out_dir is not None:
                out_dir.mkdir(parents=True, exist_ok=True)
                local_log = out_dir / f"{rig}_{scene.name}.log"
                local_frames = out_dir / f"{rig}_{scene.name}_frames.log"
                local_png = out_dir / f"{rig}_{scene.name}.png"

                if _scp_file(host, remote_log_path, local_log):
                    saved_log = str(local_log)
                    log_text = local_log.read_text(encoding="utf-8", errors="replace")
                else:
                    log_text = ""

                if _scp_file(host, remote_frames_path, local_frames):
                    saved_frames = str(local_frames)
                    frame_text: Optional[str] = local_frames.read_text(encoding="utf-8", errors="replace")
                else:
                    frame_text = None

                if _scp_file(host, remote_png_path, local_png):
                    saved_png = str(local_png)
            else:
                log_text = _read_remote_text(host, remote_log_path)
                raw_frames = _read_remote_text(host, remote_frames_path)
                frame_text = raw_frames if raw_frames else None

            metrics = parse_scene_log(log_text, frame_log_text=frame_text, warmup_seconds=warmup_s)
            if metrics.get("gpu_device") and not result["gpu_device"]:
                result["gpu_device"] = metrics["gpu_device"]

            if timed_out:
                scene_status = "timeout"
            elif proc_rc in (126, 127):
                scene_status = "error"
            elif metrics["gpu_ms"] is None and metrics["span_ms"] is None:
                scene_status = "error"
            elif metrics["error_count"] > 0:
                scene_status = "warn"
            else:
                scene_status = "ok"

            scene_entry: Dict[str, Any] = {
                "scene": scene.name,
                "map": scene.map_name,
                "bsp": scene.bsp,
                "camera": scene.camera,
                "source_report": scene.source_report,
                "status": scene_status,
                "exit_code": proc_rc,
                "stderr": proc_stderr,
                "wall_seconds": scene_wall,
                "screenshot": saved_png,
                "log": saved_log,
                "frame_log": saved_frames,
            }
            scene_entry.update(metrics)
            result["scenes"][scene.name] = scene_entry

            # Remove per-scene temp dir early to avoid filling /tmp on multi-scene runs
            if not keep_tmp:
                ssh_run(host, f"rm -rf {shlex.quote(remote_scene_dir)}", timeout=15)

    finally:
        if created_tmp:
            if keep_tmp:
                print(f"[pt_rig_bench] [{rig}] keeping remote tmp dir: {host}:{remote_root}", file=sys.stderr)
            else:
                try:
                    ssh_run(host, f"rm -rf {shlex.quote(remote_root)}", timeout=20)
                except Exception:
                    pass

    if result["binary_sha256"] is not None and remote_sha256(host, remote_bin) != result["binary_sha256"]:
        result["status"] = "error"
        result["status_detail"] = f"{remote_bin} changed during the run"
    result["wall_seconds"] = round(time.monotonic() - rig_t0, 2)
    return result


def remote_sha256(host: str, path: str) -> Optional[str]:
    res = ssh_run(host, f"sha256sum {shlex.quote(path)}", timeout=30)
    words = (res.stdout or "").split()
    return words[0] if res.returncode == 0 and words else None


# ---------- Terminal Formatting & Comparison

def _fmt_opt(val: Optional[float], digits: int = 2, suffix: str = "") -> str:
    if val is None:
        return "N/A"
    return f"{val:.{digits}f}{suffix}"


def _fmt_delta(before: Optional[float], after: Optional[float], digits: int = 2, suffix: str = "") -> str:
    if before is None or after is None:
        return "N/A"
    diff = after - before
    pct = f" ({(diff / before) * 100.0:+.1f}%)" if abs(before) > 1e-9 else ""
    return f"{diff:+.{digits}f}{suffix}{pct}"


def format_run_report(summary: Dict[str, Any]) -> str:
    """Render a crisp terminal table per rig: Scene, Total GPU ms, Span ms, Est FPS, Top 6 Kernels, HALO_PT_STATS."""
    out: List[str] = []
    rigs: Dict[str, Any] = summary.get("rigs") or {}

    for rig_name, rdata in rigs.items():
        host = rdata.get("host", rig_name)
        status = rdata.get("status", "unknown")
        gpu = rdata.get("gpu_device") or "unknown GPU"
        wall = rdata.get("wall_seconds", 0.0)

        out.append("=" * 104)
        if status == "offline":
            out.append(f"RIG: {rig_name} ({host})  [OFFLINE]  {rdata.get('status_detail', '')}")
            out.append("=" * 104)
            continue
        if status == "busy":
            out.append(f"RIG: {rig_name} ({host})  [ABORTED: PLAYTEST ACTIVE]  {rdata.get('status_detail', '')}")
            if not rdata.get("scenes"):
                out.append("=" * 104)
                continue
        else:
            aa_lbl = rdata.get("aa")
            aa_part = f"  |  AA: {aa_lbl}" if aa_lbl else ""
            out.append(f"RIG: {rig_name} ({host})  |  GPU: {gpu}{aa_part}  |  wall: {wall:.1f}s")
        out.append("-" * 104)

        hdr = f"{'Scene':<14} {'Total GPU ms':>12} {'Span ms':>10} {'Est FPS':>9}   {'Top 6 Kernels'}"
        out.append(hdr)
        out.append("-" * 104)

        scenes: Dict[str, Any] = rdata.get("scenes") or {}
        if not scenes:
            out.append(f"  (no scene results; status={status}: {rdata.get('status_detail', '')})")
        for scene_name, sdata in scenes.items():
            gpu_str = _fmt_opt(sdata.get("gpu_ms"), 2)
            span_str = _fmt_opt(sdata.get("span_ms"), 2)
            fps_str = _fmt_opt(sdata.get("est_fps"), 1)
            kernels: List[Dict[str, Any]] = sdata.get("top_kernels") or []

            if kernels:
                k0 = kernels[0]
                first_k = f"1) {k0['label']}: {k0['ms']:.2f} ms"
            else:
                st = sdata.get("status", "unknown")
                detail = sdata.get("stderr") or ""
                first_k = f"(no kernel_times; status={st}" + (f": {detail[:48]}" if detail else "") + ")"

            out.append(f"{scene_name:<14} {gpu_str:>12} {span_str:>10} {fps_str:>9}   {first_k}")
            for idx, k in enumerate(kernels[1:6], start=2):
                out.append(f"{'':<48}   {idx}) {k['label']}: {k['ms']:.2f} ms")

            if sdata.get("screenshot"):
                out.append(f"{'':<48}   [png: {sdata['screenshot']}]")

        # Emit any HALO_PT_STATS blocks found in logs
        for scene_name, sdata in scenes.items():
            blocks = sdata.get("pt_stats_blocks") or []
            if blocks:
                out.append("-" * 104)
                out.append(f"HALO_PT_STATS [{rig_name} / {scene_name}] (latest of {len(blocks)} block(s)):")
                for line in blocks[-1].splitlines():
                    out.append(f"  {line}")

        # Emit concise error/warning summary if any
        for scene_name, sdata in scenes.items():
            errs = sdata.get("errors") or []
            if errs:
                out.append(f"WARNINGS/ERRORS [{rig_name} / {scene_name}] ({len(errs)}):")
                for err in errs[:5]:
                    out.append(f"  L{err['line']} [{err['kind']}]: {err['text']}")

        out.append("=" * 104)

    return "\n".join(out) + "\n"


def load_summary_doc(path_str: str) -> Dict[str, Any]:
    """Load a summary.json from a file path or a directory containing summary.json."""
    p = Path(path_str).expanduser()
    if p.is_dir():
        p = p / "summary.json"
    if not p.is_file():
        raise FileNotFoundError(f"Baseline summary JSON not found: {p}")
    return json.loads(p.read_text(encoding="utf-8"))


def format_comparison_report(baseline: Dict[str, Any], candidate: Dict[str, Any]) -> str:
    """Print crisp before/after GPU ms, Span ms, Est FPS, and top-kernel delta tables."""
    out: List[str] = []
    base_rigs = baseline.get("rigs") or {}
    cand_rigs = candidate.get("rigs") or {}

    # Match rigs by name; if single rig vs single rig with different names, still compare cleanly
    rig_pairs: List[Tuple[str, str, Dict[str, Any], Dict[str, Any]]] = []
    for rname, cdata in cand_rigs.items():
        if rname in base_rigs:
            rig_pairs.append((rname, rname, base_rigs[rname], cdata))
    if not rig_pairs and len(base_rigs) == 1 and len(cand_rigs) == 1:
        bname, bdata = next(iter(base_rigs.items()))
        cname, cdata = next(iter(cand_rigs.items()))
        rig_pairs.append((bname, cname, bdata, cdata))

    if not rig_pairs:
        return "COMPARE: no matching rigs found between baseline and current summary.\n"

    out.append("")
    out.append("=" * 104)
    out.append("COMPARISON: BASELINE vs CURRENT")
    out.append("=" * 104)

    for b_rig, c_rig, bdata, cdata in rig_pairs:
        rig_label = c_rig if b_rig == c_rig else f"{b_rig} -> {c_rig}"
        b_scenes = bdata.get("scenes") or {}
        c_scenes = cdata.get("scenes") or {}
        shared = [s for s in c_scenes if s in b_scenes]

        out.append(f"RIG: {rig_label}")
        b_sha, c_sha = bdata.get("binary_sha256"), cdata.get("binary_sha256")
        if b_sha and b_sha == c_sha:
            out.append(f"WARNING: the same build as the baseline ({c_sha[:12]}): any difference is noise")
        if not shared:
            out.append("  (no overlapping scenes to compare)")
            continue

        out.append(
            f"{'Scene':<14} {'Base ms':>9} {'Curr ms':>9} {'Delta ms (%)':>18} "
            f"{'Base FPS':>9} {'Curr FPS':>9} {'Delta FPS':>15}"
        )
        out.append("-" * 104)

        for sname in shared:
            bs = b_scenes[sname]
            cs = c_scenes[sname]
            b_gpu = bs.get("gpu_ms")
            c_gpu = cs.get("gpu_ms")
            b_fps = bs.get("est_fps")
            c_fps = cs.get("est_fps")
            out.append(
                f"{sname:<14} {_fmt_opt(b_gpu, 2):>9} {_fmt_opt(c_gpu, 2):>9} "
                f"{_fmt_delta(b_gpu, c_gpu, 2):>18} "
                f"{_fmt_opt(b_fps, 1):>9} {_fmt_opt(c_fps, 1):>9} "
                f"{_fmt_delta(b_fps, c_fps, 1):>15}"
            )

        # Top-kernel delta breakdown per matched scene
        for sname in shared:
            bs = b_scenes[sname]
            cs = c_scenes[sname]
            b_all: Dict[str, Any] = bs.get("all_kernels") or {
                k["label"]: {"ms": k["ms"]} for k in (bs.get("top_kernels") or [])
            }
            c_all: Dict[str, Any] = cs.get("all_kernels") or {
                k["label"]: {"ms": k["ms"]} for k in (cs.get("top_kernels") or [])
            }
            top_names = list(dict.fromkeys(
                [k["label"] for k in (cs.get("top_kernels") or [])[:6]]
                + [k["label"] for k in (bs.get("top_kernels") or [])[:6]]
            ))
            if not top_names:
                continue
            top_names.sort(
                key=lambda lbl: -max(
                    float((b_all.get(lbl) or {}).get("ms", 0.0)),
                    float((c_all.get(lbl) or {}).get("ms", 0.0)),
                )
            )
            out.append("")
            out.append(f"  Top Kernels [{rig_label} / {sname}]:")
            out.append(f"  {'Kernel':<54} {'Base ms':>9} {'Curr ms':>9} {'Delta ms (%)':>18}")
            out.append("  " + "-" * 94)
            for lbl in top_names[:8]:
                b_ms = float((b_all.get(lbl) or {}).get("ms", 0.0))
                c_ms = float((c_all.get(lbl) or {}).get("ms", 0.0))
                shown = lbl if len(lbl) <= 54 else lbl[:51] + "..."
                out.append(
                    f"  {shown:<54} {b_ms:>9.2f} {c_ms:>9.2f} {_fmt_delta(b_ms, c_ms, 2):>18}"
                )

        out.append("=" * 104)

    return "\n".join(out) + "\n"


# ---------- CLI

def parse_env_args(items: Sequence[str]) -> Dict[str, str]:
    out: Dict[str, str] = {}
    for item in items:
        if "=" not in item:
            raise ValueError(f"--env expects KEY=VAL, got {item!r}")
        k, v = item.split("=", 1)
        k = k.strip()
        if not k:
            raise ValueError(f"--env has empty key in {item!r}")
        out[k] = v
    return out


def parse_scenes_arg(raw: str) -> List[SceneSpec]:
    tokens = [t.strip().lower() for t in raw.split(",") if t.strip()]
    if not tokens:
        raise ValueError("--scenes cannot be empty")
    if tokens == ["all"]:
        return list(CANONICAL_SCENES.values())
    selected: List[SceneSpec] = []
    seen = set()
    for tok in tokens:
        if tok == "all":
            for name, spec in CANONICAL_SCENES.items():
                if name not in seen:
                    selected.append(spec)
                    seen.add(name)
            continue
        if tok not in CANONICAL_SCENES:
            valid = ", ".join(CANONICAL_SCENES.keys())
            raise ValueError(f"Unknown scene {tok!r}. Valid scenes: {valid} (or 'all')")
        if tok not in seen:
            selected.append(CANONICAL_SCENES[tok])
            seen.add(tok)
    return selected


def build_arg_parser() -> argparse.ArgumentParser:
    scene_lines = "\n".join(
        f"  {s.name:<12} {s.map_name:<10} BSP {s.bsp}  ({s.source_report})  {s.description}"
        for s in CANONICAL_SCENES.values()
    )
    epilog = (
        "Canonical built-in F8 scenes:\n"
        f"{scene_lines}\n\n"
        "Safety invariants (always enforced):\n"
        "  - HALO_DEMO_RECORD=false (playtest demos are never rotated out)\n"
        "  - HALO_SKIP_CINEMATICS=1 + deathless + ai_erase_all + cinematic_stop/letterbox clear\n"
        "  - pgrep -x openh1 check on 5900x.fabric before launch (aborts cleanly if user is playing)\n"
        "  - Fish-safe SSH via bash -lc '...' and automatic remote tmp cleanup (unless --keep-tmp)\n"
    )
    parser = argparse.ArgumentParser(
        prog="pt_rig_bench.py",
        description="Self-contained dual-rig PT benchmark & screenshot runner (5900x.fabric / omarchy.fabric).",
        epilog=epilog,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument(
        "--rig",
        choices=("5900x", "omarchy", "both"),
        default="5900x",
        help="Target rig(s) to benchmark (default: 5900x; 'both' runs both in parallel)",
    )
    parser.add_argument(
        "--scenes",
        default=",".join(DEFAULT_SCENES),
        help=f"Comma-separated scene names or 'all' (default: {','.join(DEFAULT_SCENES)})",
    )
    parser.add_argument(
        "--env",
        action="append",
        default=[],
        metavar="KEY=VAL",
        help="Extra environment variable forwarded to the game process (repeatable)",
    )
    parser.add_argument(
        "--bin",
        dest="binary",
        default=None,
        metavar="PATH",
        help="Override remote halo binary path (applies to selected rig(s))",
    )
    parser.add_argument(
        "--bin-5900x",
        default=None,
        metavar="PATH",
        help=f"Override 5900x binary (default: {DEFAULT_RIG_BINS['5900x']})",
    )
    parser.add_argument(
        "--bin-omarchy",
        default=None,
        metavar="PATH",
        help=f"Override omarchy binary (default: {DEFAULT_RIG_BINS['omarchy']})",
    )
    parser.add_argument(
        "--out",
        default=None,
        metavar="DIR",
        help="Optional output directory: saves <rig>_<scene>.png, raw logs, and summary.json",
    )
    parser.add_argument(
        "--compare",
        default=None,
        metavar="BASELINE.json",
        help="Baseline summary.json (or dir) for crisp before/after ms, FPS, and top-kernel delta table",
    )
    parser.add_argument(
        "--against",
        default=None,
        metavar="CANDIDATE.json",
        help="Optional offline candidate summary.json to compare against --compare without running SSH",
    )

    dur = parser.add_mutually_exclusive_group()
    dur.add_argument(
        "--frames",
        type=int,
        default=None,
        metavar="N",
        help=f"Steady-state frames to measure after camera settle (default: {DEFAULT_STEADY_FRAMES}, ~6s wall on 4090)",
    )
    dur.add_argument(
        "--seconds",
        type=float,
        default=None,
        metavar="S",
        help="Total scenario seconds before screenshot & clean quit (e.g. --seconds 6)",
    )

    parser.add_argument(
        "--size",
        default=DEFAULT_SIZE,
        metavar="WxH",
        help=f"Render resolution (default: {DEFAULT_SIZE})",
    )
    parser.add_argument(
        "--aa",
        choices=("auto", "dlss", "fsr", "smaa"),
        default="auto",
        help="Upscaler / AA mode (default: auto -> dlss on 5900x, fsr on omarchy; both use HALO_RENDER_SCALE=0)",
    )
    parser.add_argument(
        "--kernel-times",
        type=int,
        default=DEFAULT_KERNEL_TIMES,
        metavar="N",
        help=f"HALO_KERNEL_TIMES interval (default: {DEFAULT_KERNEL_TIMES}; 0 disables per-kernel timestamps)",
    )
    parser.add_argument(
        "--keep-tmp",
        action="store_true",
        help="Keep temporary remote working directories after exit (default: clean up)",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Print planned rig/scene environment & cues as JSON without running SSH",
    )
    parser.add_argument(
        "--list-scenes",
        action="store_true",
        help="List all built-in canonical F8 scenes with BSPs and camera poses, then exit",
    )
    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_arg_parser()
    args = parser.parse_args(argv)

    if args.list_scenes:
        for s in CANONICAL_SCENES.values():
            print(f"{s.name:<12} mode={s.mode:<8} map={s.map_name:<10} bsp={s.bsp}  [{s.source_report}]")
            print(f'             camera="{s.camera}"  -- {s.description}')
        return 0

    # Offline comparison mode (--compare BASELINE.json --against CANDIDATE.json)
    if args.against is not None:
        if not args.compare:
            print("[pt_rig_bench] error: --against requires --compare BASELINE.json", file=sys.stderr)
            return 2
        try:
            base_doc = load_summary_doc(args.compare)
            cand_doc = load_summary_doc(args.against)
        except (FileNotFoundError, json.JSONDecodeError) as exc:
            print(f"[pt_rig_bench] error: {exc}", file=sys.stderr)
            return 2
        print(format_comparison_report(base_doc, cand_doc), end="")
        return 0

    try:
        user_env = parse_env_args(args.env)
        scenes = parse_scenes_arg(args.scenes)
        # Validate --frames / --seconds early
        for s in scenes:
            compute_timing(s, frames=args.frames, seconds=args.seconds)
    except ValueError as exc:
        print(f"[pt_rig_bench] error: {exc}", file=sys.stderr)
        return 2

    baseline_doc: Optional[Dict[str, Any]] = None
    if args.compare:
        try:
            baseline_doc = load_summary_doc(args.compare)
        except (FileNotFoundError, json.JSONDecodeError) as exc:
            print(f"[pt_rig_bench] error loading --compare: {exc}", file=sys.stderr)
            return 2

    target_rigs = ["5900x", "omarchy"] if args.rig == "both" else [args.rig]
    rig_bins: Dict[str, str] = {}
    for r in target_rigs:
        override = args.bin_5900x if r == "5900x" else args.bin_omarchy
        rig_bins[r] = override or args.binary or DEFAULT_RIG_BINS[r]
    rig_hosts = {r: resolve_rig_host(r) for r in target_rigs}

    if args.dry_run:
        plan: Dict[str, Any] = {
            "rigs": {},
            "size": args.size,
            "aa": args.aa,
            "kernel_times": args.kernel_times,
            "keep_tmp": args.keep_tmp,
        }
        for r in target_rigs:
            eff_aa, _ = resolve_aa_env(r, args.aa)
            rig_scenes = []
            for s in scenes:
                s_shot_at, s_warmup, s_ft, s_exit = compute_timing(s, frames=args.frames, seconds=args.seconds)
                env = build_scene_env(
                    s,
                    rig=r,
                    aa_mode=args.aa,
                    shot_dir="/tmp/pt_rig_bench_dry/shots",
                    frame_log_path="/tmp/pt_rig_bench_dry/out/frames.log",
                    data_root="/tmp/pt_rig_bench_dry/data",
                    save_root="/tmp/pt_rig_bench_dry/saves",
                    config_file="/tmp/pt_rig_bench_dry/config.toml",
                    size=args.size,
                    shot_at_s=s_shot_at,
                    frame_time=s_ft,
                    exit_after_s=s_exit,
                    kernel_times=args.kernel_times,
                    user_env=user_env,
                )
                rig_scenes.append({
                    "name": s.name,
                    "mode": s.mode,
                    "map": s.map_name,
                    "bsp": s.bsp,
                    "camera": s.camera,
                    "warmup_s": s_warmup,
                    "shot_at_s": s_shot_at,
                    "frame_time": s_ft,
                    "exit_after_s": s_exit,
                    "env": env,
                })
            plan["rigs"][r] = {
                "host": rig_hosts[r],
                "binary": rig_bins[r],
                "aa": eff_aa,
                "scenes": rig_scenes,
            }
        print(json.dumps(plan, indent=2))
        return 0

    out_dir = Path(args.out).expanduser().resolve() if args.out else None
    if out_dir is not None:
        out_dir.mkdir(parents=True, exist_ok=True)

    t0 = time.monotonic()
    rig_results: Dict[str, Dict[str, Any]] = {}

    if len(target_rigs) > 1:
        with concurrent.futures.ThreadPoolExecutor(max_workers=len(target_rigs)) as pool:
            futures = {
                pool.submit(
                    run_rig,
                    r,
                    host=rig_hosts[r],
                    remote_bin=rig_bins[r],
                    aa_mode=args.aa,
                    scenes=scenes,
                    size=args.size,
                    frames=args.frames,
                    seconds=args.seconds,
                    kernel_times=args.kernel_times,
                    user_env=user_env,
                    out_dir=out_dir,
                    keep_tmp=args.keep_tmp,
                ): r
                for r in target_rigs
            }
            for fut in concurrent.futures.as_completed(futures):
                rname = futures[fut]
                try:
                    rig_results[rname] = fut.result()
                except Exception as exc:  # defensive: never crash dual-rig run
                    rig_results[rname] = {
                        "rig": rname,
                        "host": rig_hosts[rname],
                        "binary": rig_bins[rname],
                        "status": "error",
                        "status_detail": f"Unexpected failure: {exc}",
                        "gpu_device": None,
                        "wall_seconds": 0.0,
                        "scenes": {},
                    }
        # Preserve deterministic display order (5900x, omarchy)
        rig_results = {r: rig_results[r] for r in target_rigs if r in rig_results}
    else:
        r = target_rigs[0]
        rig_results[r] = run_rig(
            r,
            host=rig_hosts[r],
            remote_bin=rig_bins[r],
            aa_mode=args.aa,
            scenes=scenes,
            size=args.size,
            frames=args.frames,
            seconds=args.seconds,
            kernel_times=args.kernel_times,
            user_env=user_env,
            out_dir=out_dir,
            keep_tmp=args.keep_tmp,
        )

    summary: Dict[str, Any] = {
        "schema_version": 1,
        "tool": "pt_rig_bench",
        "timestamp_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "wall_seconds": round(time.monotonic() - t0, 2),
        "config": {
            "rig": args.rig,
            "aa": args.aa,
            "scenes": [s.name for s in scenes],
            "size": args.size,
            "frames": args.frames if args.frames is not None else (None if args.seconds is not None else DEFAULT_STEADY_FRAMES),
            "seconds": args.seconds,
            "kernel_times": args.kernel_times,
            "user_env": user_env,
        },
        "rigs": rig_results,
    }

    report_txt = format_run_report(summary)
    print(report_txt, end="")

    cmp_txt = ""
    if baseline_doc is not None:
        cmp_txt = format_comparison_report(baseline_doc, summary)
        print(cmp_txt, end="")

    if out_dir is not None:
        summary_path = out_dir / "summary.json"
        summary_path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
        if cmp_txt:
            (out_dir / "comparison.txt").write_text(cmp_txt, encoding="utf-8")
        print(f"[pt_rig_bench] wrote {summary_path}", file=sys.stderr)

    # Exit code semantics:
    # - 2 if single requested rig was aborted due to live playtest (openh1 running)
    # - 1 if no rig completed with ok/warn results
    # - 0 if at least one rig ran cleanly (even if the other rig was offline in --rig both)
    statuses = [r["status"] for r in rig_results.values()]
    if len(statuses) == 1 and statuses[0] == "busy":
        return 2
    if not any(st == "ok" for st in statuses):
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
