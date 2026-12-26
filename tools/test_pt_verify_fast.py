#!/usr/bin/env python3
"""Unit tests for tools/pt_verify_fast.py."""

from __future__ import annotations

import base64
import json
import subprocess
import sys
from pathlib import Path

import pytest

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import pt_verify_fast as pvf  # noqa: E402


# ---------- Real engine log fixtures

REAL_VULKAN_STATS_LINE_1 = (
    "halo-host: vulkan: 600 frames: 1200 submissions, 4200 passes, 48600 draws, 1800 clears (600 drawn), "
    "1200 attachment loads, 1800 attachment clears, 9600 texture sets written, 39000 reused, 0 pipelines made "
    "(0.0 ms), 1200 uploads ordered, 600 early, 134217728 ring bytes; 2400 stores discarded (600 at frames' ends), "
    "0 resolves in passes, 600 skipped, 0 in light; 600 passes continued, 0 put aside, 0 buffers renamed; "
    "textures 0 made, 0 remade, 128 images, 0 effects' thicknesses baked (0.0 ms apart, 0.0 ms making them); "
    "GPU 3.250 ms a frame, 8.333 ms between frames"
)

REAL_VULKAN_STATS_LINE_2 = (
    "halo-host: vulkan: 600 frames: 1200 submissions, 4800 passes, 51000 draws, 2400 clears (1200 drawn), "
    "1200 attachment loads, 2400 attachment clears, 9800 texture sets written, 41200 reused, 2 pipelines made "
    "(4.5 ms), 1200 uploads ordered, 600 early, 140000000 ring bytes; 2400 stores discarded (600 at frames' ends), "
    "0 resolves in passes, 600 skipped, 0 in light; 600 passes continued, 0 put aside, 0 buffers renamed; "
    "textures 0 made, 0 remade, 128 images, 0 effects' thicknesses baked (0.0 ms apart, 0.0 ms making them); "
    "GPU 3.550 ms a frame, 8.500 ms between frames"
)

REAL_KERNEL_TIMES_LOG = """\
halo-host: vulkan: GPU 0 of 1: NVIDIA GeForce RTX 4090 (discrete, vendor 10de, Vulkan 1.3.280, proprietary, 24564 MB device-local): chosen
halo-host: vulkan: kernel times: frames 60 to 89 (30 timed), timed 3.120 ms a frame, span 3.250 ms, between submissions 0.080 ms, measured 3.200 ms (97.5% timed), 42 timestamps a frame
halo-host: vulkan: kernel time: 1.450 ms, 1.00 a frame, LIGHT TRANSPORT lt2_pt_wf_shade.comp
halo-host: vulkan: kernel time: 0.920 ms, 1.00 a frame, DLSS RR denoise
halo-host: vulkan: kernel time: 0.410 ms, 2.00 a frame, AS scene
halo-host: vulkan: kernel time: 0.340 ms, 1.00 a frame, game HUD
halo-host: vulkan: kernel times: frames 90 to 119 (30 timed), timed 3.420 ms a frame, span 3.560 ms, between submissions 0.090 ms, measured 3.500 ms (97.7% timed), 44 timestamps a frame
halo-host: vulkan: kernel time: 1.650 ms, 1.00 a frame, LIGHT TRANSPORT lt2_pt_wf_shade.comp
halo-host: vulkan: kernel time: 0.960 ms, 1.00 a frame, DLSS RR denoise
halo-host: vulkan: kernel time: 0.450 ms, 2.00 a frame, AS scene
halo-host: vulkan: kernel time: 0.360 ms, 1.00 a frame, game HUD
halo-host: vulkan: kernel times: frames 120 to 149 (30 timed), timed 3.900 ms a frame, span 4.100 ms, between submissions 0.110 ms, measured none, 44 timestamps a frame
halo-host: vulkan: kernel time: 2.000 ms, 1.00 a frame, LIGHT TRANSPORT lt2_pt_wf_shade.comp
"""

REAL_FRAME_LOG_4 = """\
# frame log 4: seconds frame gpu render waited cpu paced generated (microseconds)
0.500000 16667 9999 2500 500 3000 0 0
1.000000 16667 9500 2400 400 2900 0 0
2.500000 8300 3100 1200 100 1500 0 0
2.516667 8400 3200 1250 110 1550 0 0
2.533333 8500 3300 1300 120 1600 0 0
2.550000 8600 3400 1350 130 1650 0 0
2.566667 9000 4200 1500 140 1900 0 1
2.583333 8200 -1 1100 90 -1 0 0
"""


# ---------- 1. Statistics (median / p95 / mean)

def test_percentile_and_summarize_series():
    vals = [1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0]
    assert pvf.percentile(vals, 0.50) == pytest.approx(5.5)
    assert pvf.percentile(vals, 0.95) == pytest.approx(9.55)
    assert pvf.percentile([], 0.50) is None

    summary = pvf.summarize_series(vals)
    assert summary is not None
    assert summary["count"] == 10
    assert summary["mean"] == pytest.approx(5.5)
    assert summary["median"] == pytest.approx(5.5)
    assert summary["p95"] == pytest.approx(9.55)
    assert summary["min"] == 1.0
    assert summary["max"] == 10.0

    with pytest.raises(ValueError):
        pvf.percentile(vals, 1.2)


# ---------- 2. HALO_VULKAN_STATS=1 parsing

def test_parse_vulkan_stats_lines():
    log = "\n".join([
        "halo-host: vulkan: GPU 0 of 1: NVIDIA GeForce RTX 4090 (discrete, vendor 10de)",
        REAL_VULKAN_STATS_LINE_1,
        "halo-host: vulkan: 600 frames: 600 depth copies for the draws that sample it",
        REAL_VULKAN_STATS_LINE_2,
        "halo-host: vulkan: 600 frames: 1200 depth copies for the draws that sample it",
    ])
    m = pvf.parse_run_log(log)
    assert m["gpu_device"] == "NVIDIA GeForce RTX 4090"
    assert m["gpu_ms_source"] == "vulkan_stats"
    assert m["vulkan_stats_intervals"] == 2
    assert m["gpu_ms_median"] == pytest.approx(3.4, abs=1e-3)
    assert m["gpu_ms_mean"] == pytest.approx(3.4, abs=1e-3)
    assert m["gpu_ms_p95"] == pytest.approx(3.535, abs=1e-3)
    assert m["submissions_per_frame"] == pytest.approx(2.0)
    # (4200 + 4800) / 1200 = 7.5 passes/frame
    assert m["passes_per_frame"] == pytest.approx(7.5)
    # (48600 + 51000) / 1200 = 83.0 draws/frame
    assert m["draws_per_frame"] == pytest.approx(83.0)
    # (1800 + 2400) / 1200 = 3.5 clears/frame
    assert m["clears_per_frame"] == pytest.approx(3.5)
    # (600 + 1200) / 1200 = 1.5 clears drawn/frame
    assert m["clears_drawn_per_frame"] == pytest.approx(1.5)
    # (600 + 1200) / 1200 = 1.5 depth copies/frame
    assert m["depth_copies_per_frame"] == pytest.approx(1.5)
    assert m["error_count"] == 0


def test_parse_d3d8_stats_fallback_when_no_vulkan_stats():
    log = (
        "frame 60: 42 draws, 3 immediate, 2 clears, 6 target changes; skipped 0 no program, 0 no target, 0 link; "
        "0 composed not sent; 128 KB mirrored, 64 KB streamed\n"
        "frame 120: 46 draws, 4 immediate, 4 clears, 8 target changes; skipped 0 no program, 0 no target, 0 link; "
        "0 composed not sent; 130 KB mirrored, 66 KB streamed\n"
    )
    m = pvf.parse_run_log(log)
    assert m["vulkan_stats_intervals"] == 0
    assert m["d3d8_stats_intervals"] == 2
    assert m["draws_per_frame"] == pytest.approx(44.0)
    assert m["clears_per_frame"] == pytest.approx(3.0)
    assert m["passes_per_frame"] is None


# ---------- 3. HALO_KERNEL_TIMES parsing

def test_parse_kernel_times_lines():
    m = pvf.parse_run_log(REAL_KERNEL_TIMES_LOG)
    assert m["gpu_device"] == "NVIDIA GeForce RTX 4090"
    # measured values are [3.200, 3.500] (third has 'measured none')
    assert m["gpu_ms_source"] == "kernel_times_measured"
    assert m["gpu_ms_median"] == pytest.approx(3.35, abs=1e-3)
    assert m["gpu_ms_p95"] == pytest.approx(3.485, abs=1e-3)
    kt = m["kernel_times"]
    assert kt["summaries_count"] == 3
    assert kt["timed_ms"]["median"] == pytest.approx(3.42, abs=1e-3)
    assert kt["measured_ms"]["count"] == 2
    assert "LIGHT TRANSPORT lt2_pt_wf_shade.comp" in kt["top_kernels"]
    assert kt["top_kernels"]["LIGHT TRANSPORT lt2_pt_wf_shade.comp"]["median_ms"] == pytest.approx(1.65, abs=1e-3)


def test_parse_kernel_times_falls_back_to_timed_when_all_measured_none():
    log = (
        "halo-host: vulkan: kernel times: frames 30 to 59 (30 timed), timed 4.100 ms a frame, "
        "span 4.300 ms, between submissions 0.100 ms, measured none, 30 timestamps a frame\n"
    )
    m = pvf.parse_run_log(log)
    assert m["gpu_ms_source"] == "kernel_times_timed"
    assert m["gpu_ms_median"] == pytest.approx(4.1, abs=1e-3)


# ---------- 4. HALO_FRAME_LOG parsing & source precedence

def test_parse_frame_log_with_warmup_and_unknown_markers():
    fm = pvf.parse_frame_log(REAL_FRAME_LOG_4, warmup_seconds=2.0)
    assert fm["total_rows"] == 8
    assert fm["measured_frames"] == 6  # rows >= 2.0s
    assert fm["generated_frames"] == 1
    # GPU values >= 2.0s excluding -1: [3.1, 3.2, 3.3, 3.4, 4.2]
    assert fm["gpu_ms"]["count"] == 5
    assert fm["gpu_ms"]["median"] == pytest.approx(3.3, abs=1e-4)
    assert fm["gpu_ms"]["p95"] == pytest.approx(4.04, abs=1e-4)
    assert fm["gpu_ms"]["mean"] == pytest.approx(3.44, abs=1e-4)
    # RENDER CPU ms: [1.1, 1.2, 1.25, 1.3, 1.35, 1.5] -> median 1.275
    assert fm["render_cpu_ms"]["median"] == pytest.approx(1.275, abs=1e-4)
    # GAME CPU ms (excluding -1): [1.5, 1.55, 1.6, 1.65, 1.9] -> median 1.6
    assert fm["game_cpu_ms"]["median"] == pytest.approx(1.6, abs=1e-4)

    # Precedence: frame_log overrides vulkan_stats for GPU ms while keeping vulkan_stats passes/draws
    combined = pvf.parse_run_log(REAL_VULKAN_STATS_LINE_1, frame_log_text=REAL_FRAME_LOG_4, warmup_seconds=2.0)
    assert combined["gpu_ms_source"] == "frame_log"
    assert combined["gpu_ms_median"] == pytest.approx(3.3, abs=1e-3)
    assert combined["render_cpu_ms_median"] == pytest.approx(1.275, abs=1e-3)
    assert combined["game_cpu_ms_median"] == pytest.approx(1.6, abs=1e-3)
    assert combined["passes_per_frame"] == pytest.approx(7.0)
    assert combined["draws_per_frame"] == pytest.approx(81.0)


# ---------- 5. Map preparation & pipeline miss separation (ui.map vs post-map-prep)

def test_map_prep_with_skipped_non_pt_and_ui_map_miss_separation():
    log = """\
halo-host: loading ui.map
halo-host: vulkan: map preparation made 48 pipelines (48 total)
halo-host: warning: vulkan: pipeline missed map preparation: vertex 0000000100000002, key 00000010 (ui menu quad)
halo-host: warning: vulkan: pipeline missed map preparation: a clear of channels f, views 1, total 2
demos: playing /tmp/b40.demo (levels\\b40\\b40, 120 blocks)
halo-host: vulkan: map preparation made 185 pipelines (233 total) (skipped 642 non-PT pipelines)
halo-host: warning: vulkan: pipeline missed map preparation: the light pass's lt2_compose, colour 1, motion 1, extras 0 0 0, total 3
"""
    m = pvf.parse_run_log(log)
    assert m["map_prep"]["pipelines_made"] == 185
    assert m["map_prep"]["pipelines_total"] == 233
    assert m["map_prep"]["pipelines_skipped_non_pt"] == 642
    assert m["map_prep"]["preparations_count"] == 2
    assert m["pipeline_misses"]["pre_load_ui_map"] == 2
    assert m["pipeline_misses"]["post_map_prep"] == 1
    assert m["pipeline_misses"]["total"] == 3
    assert "lt2_compose" in m["pipeline_misses"]["post_map_prep_details"][0]
    # Pipeline misses are warnings tracked separately, NOT counted as fatal errors
    assert m["error_count"] == 0


def test_map_prep_implicit_ui_boot_without_ui_label_and_zero_post_misses():
    log = """\
halo-host: vulkan: map preparation made 42 pipelines (42 total)
halo-host: warning: vulkan: pipeline missed map preparation: vertex 0000000000000001, total 1
halo-host: warning: vulkan: pipeline missed map preparation: vertex 0000000000000002, total 2
halo-host: vulkan: map preparation made 160 pipelines (202 total) (skipped 510 non-PT pipelines)
"""
    m = pvf.parse_run_log(log)
    assert m["map_prep"]["pipelines_made"] == 160
    assert m["map_prep"]["pipelines_total"] == 202
    assert m["map_prep"]["pipelines_skipped_non_pt"] == 510
    assert m["pipeline_misses"]["pre_load_ui_map"] == 2
    assert m["pipeline_misses"]["post_map_prep"] == 0
    assert m["pipeline_misses"]["total"] == 2


def test_map_prep_single_prep_without_skipped_clause():
    log = """\
halo-host: warning: vulkan: pipeline missed map preparation: early clear before prep
halo-host: vulkan: map preparation made 710 pipelines (710 total)
halo-host: warning: vulkan: pipeline missed map preparation: late shader miss 1
halo-host: warning: vulkan: pipeline missed map preparation: late shader miss 2
"""
    m = pvf.parse_run_log(log)
    assert m["map_prep"]["pipelines_made"] == 710
    assert m["map_prep"]["pipelines_total"] == 710
    assert m["map_prep"]["pipelines_skipped_non_pt"] == 0
    assert m["pipeline_misses"]["pre_load_ui_map"] == 1
    assert m["pipeline_misses"]["post_map_prep"] == 2
    assert m["pipeline_misses"]["total"] == 3


# ---------- 6. Error detection

def test_error_detection_catches_real_errors_and_ignores_benign_lines():
    log = """\
SDL_CreateWindow with Vulkan failed (No Vulkan support in offscreen): the frames are drawn and not shown
halo-host: warning: priority: started at nice 0 (the launcher's), and could not be raised
halo-host: warning: vulkan: pipeline missed map preparation: vertex 0000000100000002
halo-host: error: vulkan: vkQueueSubmit failed with VK_ERROR_DEVICE_LOST
halo-host: fatal: guest abort: out of heap
halo-host: error: vulkan: the GPU has not passed serial 42 in 5 s: the timeline at 41
demos: parted from the recording at tick 300
"""
    m = pvf.parse_run_log(log)
    assert m["error_count"] == 4
    kinds = [e["kind"] for e in m["errors"]]
    assert "host_error" in kinds
    assert "host_fatal" in kinds
    assert "demo_error" in kinds


# ---------- 7. Safety guard (pgrep -x openh1) & fish-safe remote commands

def test_check_live_playtest_local_blocks_and_passes():
    calls = []

    def fake_running(cmd, **kwargs):
        calls.append(cmd)
        return subprocess.CompletedProcess(cmd, 0, stdout="12345\n67890\n", stderr="")

    with pytest.raises(pvf.PlaytestActiveError, match="12345, 67890"):
        pvf.check_live_playtest(host=None, runner=fake_running)
    assert calls[0] == ["pgrep", "-x", "openh1"]

    def fake_idle(cmd, **kwargs):
        return subprocess.CompletedProcess(cmd, 1, stdout="", stderr="")

    pvf.check_live_playtest(host=None, runner=fake_idle)

    def fake_broken(cmd, **kwargs):
        return subprocess.CompletedProcess(cmd, 2, stdout="", stderr="invalid option")

    with pytest.raises(RuntimeError, match="exit 2"):
        pvf.check_live_playtest(host=None, runner=fake_broken)


def test_check_live_playtest_remote_uses_bash_lc_no_heredoc():
    seen = []

    def fake_remote_busy(cmd, **kwargs):
        seen.append(cmd)
        return subprocess.CompletedProcess(cmd, 0, stdout="4242\n", stderr="")

    with pytest.raises(pvf.PlaytestActiveError, match="5900x.fabric"):
        pvf.check_live_playtest(host="5900x.fabric", runner=fake_remote_busy)

    assert seen[0][:4] == ["ssh", "-o", "BatchMode=yes", "5900x.fabric"]
    remote_expr = seen[0][4]
    assert remote_expr.startswith("bash -lc ")
    assert "pgrep -x openh1" in remote_expr
    assert "<<" not in remote_expr

    def fake_ssh_error(cmd, **kwargs):
        return subprocess.CompletedProcess(cmd, 255, stdout="", stderr="Connection refused")

    with pytest.raises(RuntimeError, match="exit 255"):
        pvf.check_live_playtest(host="5900x.fabric", runner=fake_ssh_error)


def test_remote_bash_wrapper_is_fish_safe_and_roundtrips():
    complex_script = "export HALO_NETWORK_TEST='campaign:levels\\b30\\b30'\necho \"$HOME\" | cat\n"
    wrapped = pvf.build_remote_bash_command(complex_script)
    assert wrapped.startswith("bash -lc 'echo ")
    assert wrapped.endswith(" | base64 -d | bash'")
    assert "<<" not in wrapped
    # Ensure payload is pure ASCII base64 with zero fish-special chars
    b64_part = wrapped.split("echo ", 1)[1].split(" | base64", 1)[0]
    assert base64.b64decode(b64_part).decode("utf-8") == complex_script


def test_cmd_run_exits_cleanly_when_playtest_active(monkeypatch, tmp_path, capsys):
    def fake_guard(host=None, **_kwargs):
        raise pvf.PlaytestActiveError("live playtest active (PID 999)")

    monkeypatch.setattr(pvf, "check_live_playtest", fake_guard)
    rc = pvf.main(["run", "--suite", "fast", "--out", str(tmp_path / "out")])
    assert rc == 2
    assert "live playtest active" in capsys.readouterr().err


# ---------- 8. Suite planning & launch env

def test_fast_suite_campaign_and_demo_discovery(tmp_path):
    cases = pvf.build_fast_suite()
    assert [c.name for c in cases] == ["b40", "b30", "a10", "bg"]
    for c in cases:
        env = pvf.build_launch_env(c, shot_dir="/tmp/shots", frame_log_path="/tmp/f.log")
        assert env["SDL_VIDEODRIVER"] == "offscreen"
        assert env["HALO_PT_VISBUF"] == "1"
        assert env["HALO_VULKAN_STATS"] == "1"
        assert env["HALO_SCREENSHOT_AT"].endswith(",quit")
        assert len(c.cues) <= pvf.MAX_NETWORK_TEST_CUES

    # When demo_dir has matching .demo files, fast suite switches to tight-seek demo mode
    (tmp_path / "20261217-b40.demo").write_bytes(b"OH1DEMO")
    (tmp_path / "20261217-bloodgulch.demo").write_bytes(b"OH1DEMO")
    demo_cases = {c.name: c for c in pvf.build_fast_suite(demo_dir=str(tmp_path))}
    assert demo_cases["b40"].mode == "demo"
    assert demo_cases["bg"].mode == "demo"
    assert demo_cases["b30"].mode == "campaign"
    env_b40 = pvf.build_launch_env(demo_cases["b40"], shot_dir="/tmp/s", frame_log_path="/tmp/f")
    assert env_b40["HALO_DEMO_PLAY"].endswith("20261217-b40.demo")
    assert env_b40["HALO_DEMO_SEEK"] == "0,10"
    assert env_b40["HALO_DEMO_STOP"] == "14"
    assert env_b40["HALO_DEMO_QUIT"] == "1"


def test_astra_suite_single_launch_coalescing_and_mrp_ab():
    cases = pvf.build_astra_suite(include_mrp_ab=True)
    names = [c.name for c in cases]
    assert names == ["b30_astra", "b30_pelican_mrp", "a10_crewman"]
    # b30_astra coalesces 4 shots into 1 single launch
    assert [s.name for s in cases[0].shots] == [
        "pelican_bay_ref", "pilot_visor", "marine_skin", "foliage_backlit"
    ]
    env_ref = pvf.build_launch_env(cases[0], shot_dir="/tmp/s", frame_log_path="/tmp/f")
    env_mrp = pvf.build_launch_env(cases[1], shot_dir="/tmp/s", frame_log_path="/tmp/f")
    assert env_ref["HALO_PT_AREA_MRP"] == "0"
    assert env_mrp["HALO_PT_AREA_MRP"] == "1"
    assert env_ref["HALO_SCREENSHOT_AT"] == "4.5,7,9.5,12,quit"
    assert "debug_camera_set" in env_ref["HALO_NETWORK_TEST_CUES"]

    # --no-mrp skips the MRP A/B launch
    no_mrp = pvf.build_astra_suite(include_mrp_ab=False)
    assert [c.name for c in no_mrp] == ["b30_astra", "a10_crewman"]


def test_pbr_suite_material_mode_and_dry_run(monkeypatch, tmp_path, capsys):
    cases = pvf.build_pbr_suite()
    assert [c.name for c in cases] == [
        "pbr_a10", "pbr_b30", "pbr_c40", "pbr_c20", "pbr_chillout", "pbr_prisoner",
    ]
    for c in cases:
        assert len(c.shots) == 2
        assert len(c.cues) <= pvf.MAX_NETWORK_TEST_CUES
        env = pvf.build_launch_env(c, shot_dir="/tmp/s", frame_log_path="/tmp/f")
        assert env["HALO_PT_MATERIAL_MODE"] == "2"
        assert env["HALO_SCREENSHOT_AT"].endswith(",quit")
        if c.mode == "local":
            assert env["HALO_BOTS"] == "0"
    # Verify --env override can switch material mode to 0 for A/B comparison
    env_override = pvf.build_launch_env(
        cases[0], shot_dir="/tmp/s", frame_log_path="/tmp/f",
        extra_env={"HALO_PT_MATERIAL_MODE": "0"},
    )
    assert env_override["HALO_PT_MATERIAL_MODE"] == "0"

    def fail_if_called(*_a, **_kw):
        raise AssertionError("pgrep should not run during --dry-run")

    monkeypatch.setattr(pvf, "check_live_playtest", fail_if_called)
    rc = pvf.main([
        "run", "--suite", "pbr", "--cases", "pbr_b30,pbr_c20",
        "--out", str(tmp_path / "pbr_dry"), "--dry-run",
    ])
    assert rc == 0
    payload = json.loads(capsys.readouterr().out)
    assert payload["suite"] == "pbr"
    assert [p["case"] for p in payload["plan"]] == ["pbr_b30", "pbr_c20"]


def test_cue_limit_enforced():
    too_many = [pvf.ShotSpec(f"s{i}", float(i + 3), camera=(0, 0, 1, 0, 0, 70), bsp=i % 2) for i in range(25)]
    with pytest.raises(ValueError, match="exceeding engine limit of 32"):
        pvf.build_campaign_cues(too_many)


def test_dry_run_prints_plan_without_calling_pgrep(monkeypatch, tmp_path, capsys):
    def fail_if_called(*_a, **_kw):
        raise AssertionError("pgrep should not run during --dry-run")

    monkeypatch.setattr(pvf, "check_live_playtest", fail_if_called)
    rc = pvf.main(["run", "--suite", "fast", "--cases", "b40,b30", "--out", str(tmp_path / "dry"), "--dry-run"])
    assert rc == 0
    payload = json.loads(capsys.readouterr().out)
    assert payload["suite"] == "fast"
    assert [p["case"] for p in payload["plan"]] == ["b40", "b30"]


# ---------- 9. Markdown delta table & compare subcommand (+ side-by-side PNGs)

def _make_mock_summary(
    out_dir: Path,
    *,
    gpu_p50: float,
    gpu_p95: float,
    gpu_mean: float,
    render_ms: float,
    game_ms: float,
    passes: float,
    draws: float,
    clears: float,
    prep_made: int,
    prep_skipped: int,
    post_misses: int,
    ui_misses: int,
    color: tuple[int, int, int],
) -> Path:
    out_dir.mkdir(parents=True, exist_ok=True)
    png_path = out_dir / "b40_wall.png"
    if pvf.HAS_PIL and pvf.Image is not None:
        pvf.Image.new("RGB", (64, 36), color=color).save(png_path, format="PNG")
    summary = {
        "schema_version": 1,
        "suite": "fast",
        "host": "5900x.fabric",
        "size": "1920x1080",
        "gpu_device": "NVIDIA GeForce RTX 4090",
        "wall_seconds": 31.2,
        "aggregate": {
            "gpu_ms_median": gpu_p50,
            "gpu_ms_p95": gpu_p95,
            "gpu_ms_mean": gpu_mean,
            "render_cpu_ms_median": render_ms,
            "render_cpu_ms_p95": render_ms + 0.3,
            "game_cpu_ms_median": game_ms,
            "game_cpu_ms_p95": game_ms + 0.4,
            "passes_per_frame": passes,
            "draws_per_frame": draws,
            "clears_per_frame": clears,
            "map_prep_pipelines_made": prep_made,
            "map_prep_pipelines_skipped_non_pt": prep_skipped,
            "pipeline_misses_post_map_prep": post_misses,
            "pipeline_misses_pre_load_ui_map": ui_misses,
            "error_count": 0,
        },
        "pngs": {"b40_wall": str(png_path)} if png_path.is_file() else {},
        "cases": [
            {
                "case": "b40",
                "gpu_ms_median": gpu_p50,
                "gpu_ms_p95": gpu_p95,
                "gpu_ms_mean": gpu_mean,
                "render_cpu_ms_median": render_ms,
                "game_cpu_ms_median": game_ms,
                "passes_per_frame": passes,
                "draws_per_frame": draws,
                "clears_per_frame": clears,
                "map_prep": {
                    "pipelines_made": prep_made,
                    "pipelines_total": prep_made + 42,
                    "pipelines_skipped_non_pt": prep_skipped,
                },
                "pipeline_misses": {
                    "post_map_prep": post_misses,
                    "pre_load_ui_map": ui_misses,
                    "total": post_misses + ui_misses,
                },
                "error_count": 0,
                "pngs": {"b40_wall": str(png_path)} if png_path.is_file() else {},
            }
        ],
    }
    summary_file = out_dir / "summary.json"
    summary_file.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return out_dir


def test_compare_markdown_delta_and_side_by_side_pngs(tmp_path, capsys):
    base_dir = _make_mock_summary(
        tmp_path / "base",
        gpu_p50=3.600, gpu_p95=4.100, gpu_mean=3.650,
        render_ms=1.400, game_ms=1.800,
        passes=8.0, draws=90.0, clears=4.0,
        prep_made=320, prep_skipped=500, post_misses=2, ui_misses=1,
        color=(180, 40, 40),
    )
    cand_dir = _make_mock_summary(
        tmp_path / "cand",
        gpu_p50=3.240, gpu_p95=3.690, gpu_mean=3.285,
        render_ms=1.200, game_ms=1.700,
        passes=7.0, draws=81.0, clears=3.0,
        prep_made=185, prep_skipped=635, post_misses=0, ui_misses=1,
        color=(40, 180, 90),
    )
    diff_dir = tmp_path / "diff"

    rc = pvf.main([
        "compare", str(base_dir), str(cand_dir),
        "--out", str(diff_dir), "--label-a", "Wave12", "--label-b", "Wave13",
    ])
    assert rc == 0
    md = capsys.readouterr().out
    assert "| Metric | Wave12 | Wave13 | Delta |" in md
    assert "| GPU ms (median) | 3.600 ms | 3.240 ms | -0.360 ms (-10.0%) |" in md
    assert "| GPU ms (p95) | 4.100 ms | 3.690 ms | -0.410 ms (-10.0%) |" in md
    assert "| Render passes / frame | 8.00 | 7.00 | -1.00 (-12.5%) |" in md
    assert "| Draws / frame | 90.0 | 81.0 | -9.0 (-10.0%) |" in md
    assert "| Map prep pipelines made | 320 | 185 | -135 (-42.2%) |" in md
    assert "| Pipeline misses (post-prep) | 2 | 0 | -2 (-100.0%) |" in md
    assert "### Per-Case Breakdown" in md
    assert "`b40`" in md

    assert (diff_dir / "comparison.md").is_file()
    assert (diff_dir / "comparison.json").is_file()

    if pvf.HAS_PIL and pvf.Image is not None:
        sbs = diff_dir / "diff_b40_wall.png"
        assert sbs.is_file()
        with pvf.Image.open(sbs) as im:
            # Two 64px panels + 4px gap = 132px wide, 36px + 30px header = 66px tall
            assert im.size == (132, 66)


def test_compare_graceful_fallback_without_pillow(monkeypatch, tmp_path, capsys):
    base_dir = _make_mock_summary(
        tmp_path / "base_nopil",
        gpu_p50=3.5, gpu_p95=4.0, gpu_mean=3.55,
        render_ms=1.3, game_ms=1.6,
        passes=7.0, draws=80.0, clears=3.0,
        prep_made=200, prep_skipped=600, post_misses=0, ui_misses=0,
        color=(100, 100, 100),
    )
    cand_dir = _make_mock_summary(
        tmp_path / "cand_nopil",
        gpu_p50=3.3, gpu_p95=3.8, gpu_mean=3.35,
        render_ms=1.2, game_ms=1.5,
        passes=7.0, draws=78.0, clears=3.0,
        prep_made=190, prep_skipped=610, post_misses=0, ui_misses=0,
        color=(120, 120, 120),
    )
    monkeypatch.setattr(pvf, "HAS_PIL", False)
    diff_dir = tmp_path / "diff_nopil"
    rc = pvf.main(["compare", str(base_dir / "summary.json"), str(cand_dir / "summary.json"), "--out", str(diff_dir)])
    assert rc == 0
    captured = capsys.readouterr()
    assert "| GPU ms (median) |" in captured.out
    assert "Pillow not installed" in captured.err
    assert (diff_dir / "comparison.md").is_file()
    assert not (diff_dir / "diff_b40_wall.png").exists()


# ---------- 10. parse subcommand CLI end-to-end

def test_parse_cli_json_and_markdown(tmp_path, capsys):
    log_file = tmp_path / "run.log"
    frame_file = tmp_path / "frames.log"
    out_json = tmp_path / "parsed.json"
    log_file.write_text(
        "\n".join([
            "halo-host: loading ui.map",
            "halo-host: vulkan: map preparation made 40 pipelines (40 total)",
            "halo-host: warning: vulkan: pipeline missed map preparation: ui splash",
            "demos: playing b30.demo (levels\\b30\\b30, 50 blocks)",
            "halo-host: vulkan: map preparation made 190 pipelines (230 total) (skipped 615 non-PT pipelines)",
            REAL_VULKAN_STATS_LINE_1,
        ]) + "\n",
        encoding="utf-8",
    )
    frame_file.write_text(REAL_FRAME_LOG_4, encoding="utf-8")

    rc = pvf.main([
        "parse", str(log_file), "--frame-log", str(frame_file),
        "--warmup", "2.0", "--out", str(out_json),
    ])
    assert rc == 0
    data = json.loads(capsys.readouterr().out)
    assert out_json.is_file()
    assert data["gpu_ms_source"] == "frame_log"
    assert data["gpu_ms_median"] == pytest.approx(3.3, abs=1e-3)
    assert data["passes_per_frame"] == pytest.approx(7.0)
    assert data["draws_per_frame"] == pytest.approx(81.0)
    assert data["map_prep"]["pipelines_made"] == 190
    assert data["map_prep"]["pipelines_skipped_non_pt"] == 615
    assert data["pipeline_misses"]["pre_load_ui_map"] == 1
    assert data["pipeline_misses"]["post_map_prep"] == 0

    rc_md = pvf.main(["parse", str(log_file), "--frame-log", str(frame_file), "--warmup", "2.0", "--markdown"])
    assert rc_md == 0
    md_out = capsys.readouterr().out
    assert "| GPU ms (median) | 3.300 ms |" in md_out
    assert "| Map prep skipped (non-PT) | 615 |" in md_out


def test_parse_benchmark_and_report_cpu_gpu_lines():
    log = """\
benchmark: 3600 frames, 240.0 fps average, 185.0 fps 1% low, p95 4.80 ms, p99 5.40 ms, GPU 3.22 ms, game 1.45 ms, ok
GPU (as PresentMon's GPUBusy): 3.22 ms a frame
Game thread (CPU, as PresentMon's CPUBusy): 1.45 ms a frame
Render thread (CPU): 1.12 ms a frame
"""
    m = pvf.parse_run_log(log)
    assert m["gpu_ms_source"] == "report"
    assert m["gpu_ms_median"] == pytest.approx(3.22, abs=1e-3)
    assert m["game_cpu_ms_median"] == pytest.approx(1.45, abs=1e-3)
    assert m["render_cpu_ms_median"] == pytest.approx(1.12, abs=1e-3)


def test_custom_suite_demo_map_and_json_config(tmp_path):
    parser = pvf.build_arg_parser()

    # Custom demo mode
    args_demo = parser.parse_args([
        "run", "--suite", "custom", "--out", str(tmp_path / "o1"),
        "--demo", "/data/demos/b40.demo", "--seek", "0,15", "--stop", "20", "--shots", "17,19",
    ])
    c_demo = pvf.build_custom_suite(args_demo)
    assert len(c_demo) == 1
    env = pvf.build_launch_env(c_demo[0], shot_dir="/tmp/s", frame_log_path="/tmp/f")
    assert env["HALO_DEMO_PLAY"] == "/data/demos/b40.demo"
    assert env["HALO_DEMO_SEEK"] == "0,15"
    assert env["HALO_DEMO_STOP"] == "20"
    assert env["HALO_SCREENSHOT_AT"] == "17,19,quit"

    # Custom JSON config
    cfg = tmp_path / "suite.json"
    cfg.write_text(json.dumps({
        "cases": [{
            "name": "pelican_check",
            "mode": "campaign",
            "map_name": "b30",
            "shots": [{"name": "bay", "at_seconds": 5.0, "camera": [-66.0, 33.0, 2.3, 20.0, -4.0, 62.0], "bsp": 0}],
            "extra_env": {"HALO_PT_AREA_MRP": "1"},
        }]
    }), encoding="utf-8")
    args_cfg = parser.parse_args(["run", "--suite", "custom", "--out", str(tmp_path / "o2"), "--config", str(cfg)])
    c_cfg = pvf.build_custom_suite(args_cfg)
    assert len(c_cfg) == 1
    assert c_cfg[0].name == "pelican_check"
    env_cfg = pvf.build_launch_env(c_cfg[0], shot_dir="/tmp/s", frame_log_path="/tmp/f")
    assert env_cfg["HALO_PT_AREA_MRP"] == "1"
    assert "debug_camera_set" in env_cfg["HALO_NETWORK_TEST_CUES"]

