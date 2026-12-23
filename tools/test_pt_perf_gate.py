#!/usr/bin/env python3
"""Unit tests for the Dual-GPU Path Tracing Performance Gate (tools/pt_perf_gate.py).

Runnable both with pytest (`python3 -m pytest -q tools/test_pt_perf_gate.py`)
and standalone (`python3 tools/test_pt_perf_gate.py`).
"""

from __future__ import annotations

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from tools import pt_perf_gate as gate  # noqa: E402


SAMPLE_4090_C40_LOG = """\
vulkan: lt2: Dedicated Lean Bounce SER pipeline active (3-role SBT: diff on, b2 on, hit stride 64, spec multi-bounce on, full 2-bounce on, SER DI unified on, omm=on; separate reflect pipeline: water on, glass on, omm=on)
vulkan: kernel times: frames 0 to 29 (30 timed), timed 18.500 ms a frame, span 20.100 ms, between submissions 0.400 ms, measured 19.200 ms (96.4% timed), 42.0 timestamps a frame
vulkan: kernel time: 3.000 ms, 1.0 a frame, DLSS RR
vulkan: kernel time: 4.000 ms, 1.0 a frame, LT2 lt2_pt_ser_bounce.rgen
vulkan: kernel times: frames 60 to 89 (30 timed), timed 9.950 ms a frame, span 10.200 ms, between submissions 0.120 ms, measured 10.070 ms (98.8% timed), 42.0 timestamps a frame
vulkan: kernel time: 1.520 ms, 1.0 a frame, DLSS RR
vulkan: kernel time: 2.180 ms, 1.0 a frame, LT2 lt2_pt_ser_bounce.rgen
vulkan: kernel time: 0.910 ms, 1.0 a frame, LT2 lt2_pt_wf_di_unified.comp@5
vulkan: kernel time: 1.120 ms, 1.0 a frame, LT2 lt2_pt_wf_di_shade_unified_decoupled.comp@12
vulkan: kernel time: 0.210 ms, 1.0 a frame, LT2 lt2_pt_wf_di_vis.comp
vulkan: kernel time: 0.480 ms, 1.0 a frame, LT2 lt2_visbuf_shade
vulkan: kernel time: 0.340 ms, 1.0 a frame, LT2 lt2_pt_volume.comp
vulkan: kernel time: 0.150 ms, 1.0 a frame, LT2 lt2_reflect_water_trace.comp
vulkan: kernel time: 0.090 ms, 1.0 a frame, LT2 lt2_reflect_water_shade_bsp.comp
vulkan: pt_stats: b1=412345 (sky=0 0.0% sharc=210000 50.9% gsharc=12000 2.9% back=0) rchit(diff=180000 spec=60000 b2=24000) b2(sharc_only=18000 glossy=6000) anyhit=0 (glass=0)
vulkan: kernel times: frames 90 to 119 (30 timed), timed 9.990 ms a frame, span 10.250 ms, between submissions 0.110 ms, measured 10.100 ms (98.9% timed), 42.0 timestamps a frame
vulkan: kernel time: 1.540 ms, 1.0 a frame, DLSS RR
vulkan: kernel time: 2.200 ms, 1.0 a frame, LT2 lt2_pt_ser_bounce.rgen
vulkan: kernel time: 0.920 ms, 1.0 a frame, LT2 lt2_pt_wf_di_unified.comp@5
vulkan: kernel time: 1.140 ms, 1.0 a frame, LT2 lt2_pt_wf_di_shade_unified_decoupled.comp@12
vulkan: kernel time: 0.200 ms, 1.0 a frame, LT2 lt2_pt_wf_di_vis.comp
vulkan: kernel time: 0.500 ms, 1.0 a frame, LT2 lt2_visbuf_shade
vulkan: kernel time: 0.360 ms, 1.0 a frame, LT2 lt2_pt_volume.comp
vulkan: kernel time: 0.160 ms, 1.0 a frame, LT2 lt2_reflect_water_trace.comp
vulkan: kernel time: 0.100 ms, 1.0 a frame, LT2 lt2_reflect_water_shade_bsp.comp
vulkan: pt_stats: b1=412100 (sky=0 0.0% sharc=210500 51.1% gsharc=12100 2.9% back=0) rchit(diff=179500 spec=60100 b2=23900) b2(sharc_only=17900 glossy=6000) anyhit=0 (glass=0)
"""

SAMPLE_STRIX_HALO_C40_LOG = """\
vulkan: kernel times: frames 60 to 89 (30 timed), timed 11.780 ms a frame, span 12.100 ms, between submissions 0.210 ms, measured 11.990 ms (98.2% timed), 36.0 timestamps a frame
vulkan: kernel time: 3.240 ms, 1.0 a frame, LT2 lt2_pt_wf_di_fused_decoupled.comp@36
vulkan: kernel time: 0.970 ms, 1.0 a frame, LT2 lt2_pt_wf_half_resolve.comp
vulkan: kernel time: 0.880 ms, 1.0 a frame, LT2 lt2_visbuf_shade
vulkan: kernel time: 0.620 ms, 1.0 a frame, LT2 lt2_pt_volume.comp
vulkan: kernel time: 0.450 ms, 1.0 a frame, LT2 lt2_reflect_water_shade_bsp.comp
"""


def test_baselines_json_has_wave38_seeds():
    data = gate.load_baselines(gate.DEFAULT_BASELINES)
    assert data["seeded_from"]
    assert data["thresholds"]["max_pct"] == 3.0
    assert data["thresholds"]["max_ms"] == 0.25

    h5900 = data["hosts"]["5900x"]
    assert h5900["require_omm"] is True
    assert h5900["width"] == 3840 and h5900["height"] == 2160
    assert 0.0 < h5900["profiles"]["4k_050"]["maps"]["c40"]["frame_ms"] <= 8.0
    assert 0.0 < h5900["profiles"]["4k_050"]["maps"]["b30"]["frame_ms"] <= 9.0
    assert 0.0 < h5900["profiles"]["4k_058"]["maps"]["c40"]["frame_ms"] <= 10.0
    assert 0.0 < h5900["profiles"]["4k_058"]["maps"]["b30"]["frame_ms"] <= 9.0
    assert h5900["profiles"]["4k_058"]["maps"]["c40"]["max_anyhit"] == 0
    assert h5900["profiles"]["4k_058"]["maps"]["b30"]["max_anyhit"] == 30000
    assert h5900["profiles"]["4k_058"]["maps"]["c40"]["scene"] == "c40_hall"
    assert h5900["profiles"]["4k_058"]["maps"]["b30"]["scene"] == "b30_beach"

    hom = data["hosts"]["omarchy"]
    assert hom["require_omm"] is False
    assert hom["width"] == 1920 and hom["height"] == 1080
    assert 0.0 < hom["profiles"]["1080p_100"]["maps"]["c40"]["frame_ms"] <= 11.40
    assert 0.0 < hom["profiles"]["1080p_100"]["maps"]["b30"]["frame_ms"] <= 9.36
    assert 0.0 < hom["profiles"]["1080p_067"]["maps"]["c40"]["frame_ms"] <= 8.5
    assert hom["profiles"]["1080p_100"]["maps"]["c40"]["scene"] == "c40_hall"
    assert hom["profiles"]["1080p_100"]["maps"]["b30"]["scene"] == "b30_beach"


def test_parse_rtx4090_host_log_metrics_and_kernels():
    parsed = gate.parse_host_log(SAMPLE_4090_C40_LOG, from_frame=60)
    assert parsed.summary_count == 3
    assert parsed.used_summary_count == 2  # warm-up frames 0..29 excluded
    assert abs(parsed.frame_ms - 9.97) < 1e-6
    assert abs(parsed.tracked_kernels["DLSS RR"] - 1.53) < 1e-6
    assert abs(parsed.tracked_kernels["lt2_pt_ser_bounce.rgen"] - 2.19) < 1e-6
    assert abs(parsed.tracked_kernels["lt2_pt_wf_di_*"] - 2.25) < 1e-6
    assert abs(parsed.tracked_kernels["lt2_visbuf_shade"] - 0.49) < 1e-6
    assert abs(parsed.tracked_kernels["lt2_pt_volume.comp"] - 0.35) < 1e-6
    assert abs(parsed.tracked_kernels["lt2_reflect_water_*"] - 0.25) < 1e-6
    assert parsed.ser_active is True
    assert parsed.omm_states == ["on", "on"]
    assert parsed.omm_ok is True
    assert parsed.anyhit_max == 0


def test_parse_strix_halo_host_log_fused_di():
    parsed = gate.parse_host_log(SAMPLE_STRIX_HALO_C40_LOG, from_frame=60)
    assert abs(parsed.frame_ms - 11.78) < 1e-6
    assert abs(parsed.tracked_kernels["lt2_pt_wf_di_*"] - 3.24) < 1e-6
    assert abs(parsed.tracked_kernels["lt2_pt_wf_half_resolve.comp"] - 0.97) < 1e-6
    assert parsed.ser_active is False
    res = gate.evaluate_run(
        parsed,
        host="omarchy",
        profile="1080p_100",
        map_name="c40",
        baseline_ms=11.84,
        require_omm=False,
        max_anyhit=None,
    )
    assert res.passed is True, res.failures


def test_threshold_pass_and_fail_pct_and_abs_ms():
    parsed = gate.parse_host_log(SAMPLE_4090_C40_LOG, from_frame=60)

    # Within +3% and +0.25 ms passes (9.97 vs 9.80 = +0.17 ms / +1.73%)
    ok = gate.evaluate_run(
        parsed,
        host="5900x",
        profile="4k_058",
        map_name="c40",
        baseline_ms=9.80,
        require_omm=True,
        max_anyhit=0,
    )
    assert ok.passed is True

    # +3.11% regression (> +3% even though +0.24 ms < 0.25 ms) must fail
    parsed_pct = gate.parse_host_log(
        SAMPLE_4090_C40_LOG.replace("timed 9.950 ms", "timed 7.950 ms").replace("timed 9.990 ms", "timed 7.950 ms"),
        from_frame=60,
    )
    fail_pct = gate.evaluate_run(
        parsed_pct,
        host="5900x",
        profile="4k_050",
        map_name="c40",
        baseline_ms=7.71,
        require_omm=True,
        max_anyhit=0,
    )
    assert fail_pct.passed is False
    assert any("frame regression" in f for f in fail_pct.failures)

    # +0.29 ms regression (> +0.25 ms even though +2.45% < 3%) must fail
    parsed_abs = gate.parse_host_log(
        SAMPLE_STRIX_HALO_C40_LOG.replace("timed 11.780 ms", "timed 12.130 ms"),
        from_frame=60,
    )
    fail_abs = gate.evaluate_run(
        parsed_abs,
        host="omarchy",
        profile="1080p_100",
        map_name="c40",
        baseline_ms=11.84,
        require_omm=False,
        max_anyhit=None,
    )
    assert fail_abs.passed is False
    assert any("frame regression" in f for f in fail_abs.failures)


def test_omm_off_fails_gate():
    # Bounce SER omm=off fails
    bad_bounce = SAMPLE_4090_C40_LOG.replace("SER DI unified on, omm=on", "SER DI unified on, omm=off")
    p1 = gate.parse_host_log(bad_bounce, from_frame=60)
    assert p1.omm_ok is False
    r1 = gate.evaluate_run(
        p1, host="5900x", profile="4k_058", map_name="c40", baseline_ms=9.99, require_omm=True, max_anyhit=0
    )
    assert r1.passed is False
    assert any("OMM" in f for f in r1.failures)

    # Reflect SER omm=off also fails
    bad_reflect = SAMPLE_4090_C40_LOG.replace("water on, glass on, omm=on", "water on, glass on, omm=off")
    p2 = gate.parse_host_log(bad_reflect, from_frame=60)
    r2 = gate.evaluate_run(
        p2, host="5900x", profile="4k_058", map_name="c40", baseline_ms=9.99, require_omm=True, max_anyhit=0
    )
    assert r2.passed is False
    assert any("OMM" in f for f in r2.failures)

    # Missing SER line altogether fails when require_omm=True
    no_ser = "\n".join(line for line in SAMPLE_4090_C40_LOG.splitlines() if "SER pipeline active" not in line)
    p3 = gate.parse_host_log(no_ser, from_frame=60)
    r3 = gate.evaluate_run(
        p3, host="5900x", profile="4k_058", map_name="c40", baseline_ms=9.99, require_omm=True, max_anyhit=0
    )
    assert r3.passed is False
    assert any("OMM" in f for f in r3.failures)


def test_anyhit_invariants_c40_and_b30():
    # c40 must be strictly 0
    bad_c40 = SAMPLE_4090_C40_LOG.replace("anyhit=0 (glass=0)", "anyhit=1 (glass=0)")
    p_c40 = gate.parse_host_log(bad_c40, from_frame=60)
    r_c40 = gate.evaluate_run(
        p_c40, host="5900x", profile="4k_058", map_name="c40", baseline_ms=9.99, require_omm=True, max_anyhit=0
    )
    assert r_c40.passed is False
    assert any("anyhit invariant failed on c40" in f for f in r_c40.failures)

    # b30 < 30000 passes at 29999, fails at 30000
    ok_b30 = SAMPLE_4090_C40_LOG.replace("anyhit=0 (glass=0)", "anyhit=29999 (glass=12)")
    p_b30_ok = gate.parse_host_log(ok_b30, from_frame=60)
    r_b30_ok = gate.evaluate_run(
        p_b30_ok, host="5900x", profile="4k_058", map_name="b30", baseline_ms=10.40, require_omm=True, max_anyhit=30000
    )
    assert r_b30_ok.passed is True

    bad_b30 = SAMPLE_4090_C40_LOG.replace("anyhit=0 (glass=0)", "anyhit=30000 (glass=12)")
    p_b30_bad = gate.parse_host_log(bad_b30, from_frame=60)
    r_b30_bad = gate.evaluate_run(
        p_b30_bad, host="5900x", profile="4k_058", map_name="b30", baseline_ms=10.40, require_omm=True, max_anyhit=30000
    )
    assert r_b30_bad.passed is False
    assert any("anyhit invariant failed on b30" in f for f in r_b30_bad.failures)


def test_safety_rules_save_root_env_and_pgrep():
    cmd_c40 = gate.build_remote_shell_command(
        binary="$HOME/goat-rig/builds/pt-beta2/build/linux_x86_64/halo",
        width=3840,
        height=2160,
        render_scale=0.58,
        map_name="c40",
        profile="4k_058",
        frames=90,
        host="5900x",
    )
    assert "$HOME/.cache/openh1-perf-gate/4k_058_c40" in cmd_c40
    assert "/tmp" not in cmd_c40
    # Must NOT pass invalid CLI flags (--map / --frames) to halo
    assert "--map" not in cmd_c40
    assert "--frames" not in cmd_c40
    # Must mirror exact pt_rig_bench.py headless launch contract
    assert "HALO_NETWORK_TEST='campaign:levels\\c40\\c40'" in cmd_c40
    assert "HALO_NETWORK_TEST_START=2" in cmd_c40
    assert "switch_bsp 2" in cmd_c40
    assert '363.484 -679.128 75.103 94.0 21.4 -0.0 70.0' in cmd_c40
    assert "HALO_SKIP_CINEMATICS=1" in cmd_c40
    assert "HALO_WINDOW_SIZE=3840x2160" in cmd_c40
    assert "HALO_RENDER_SCALE=0.58" in cmd_c40
    assert "HALO_TEMPORAL_AA=dlss" in cmd_c40
    assert "HALO_DATA_ROOT=" in cmd_c40
    assert "HALO_SAVE_ROOT=" in cmd_c40
    assert "HALO_SCREENSHOT_AT=3.5,quit" in cmd_c40
    assert "HALO_EXIT_AFTER=" in cmd_c40
    assert "HALO_DEMO_RECORD=false" in cmd_c40
    assert "HALO_MAP_CACHE_MEGABYTES=0" in cmd_c40
    assert "SDL_VIDEO_DRIVER=offscreen" in cmd_c40

    # Verify b30_beach on omarchy uses standard 60 Hz warmup (before Pelican re-grab) + canonical beach pose + SMAA at 1.00
    cmd_b30 = gate.build_remote_shell_command(
        binary="$HOME/goat-rig/builds/pt-beta2/build/linux_x86_64/halo",
        width=1920,
        height=1080,
        render_scale=1.00,
        map_name="b30",
        profile="1080p_100",
        frames=90,
        host="omarchy",
    )
    assert "HALO_NETWORK_TEST='campaign:levels\\b30\\b30'" in cmd_b30
    assert "HALO_WINDOW_SIZE=1920x1080" in cmd_b30
    assert "HALO_RENDER_SCALE=1.00" in cmd_b30
    assert "HALO_TEMPORAL_AA=off" in cmd_b30
    assert "HALO_ANTI_ALIASING=smaa" in cmd_b30
    assert "-63.105 23.100 2.018 265.2 -14.1 0.0 70.0" in cmd_b30
    assert "HALO_SCREENSHOT_AT=3.5,quit" in cmd_b30
    assert "HALO_DEMO_RECORD=false" in cmd_b30
    assert "HALO_MAP_CACHE_MEGABYTES=0" in cmd_b30
    assert "/tmp" not in cmd_b30

    # Fish-safe wrapper encodes cleanly for bash -lc
    wrapped = gate.wrap_remote_bash_command(cmd_c40)
    assert wrapped.startswith("bash -lc 'echo ") and wrapped.endswith(" | base64 -d | bash'")

    def fake_pgrep_busy(argv, **kwargs):
        assert argv == ["ssh", "5900x.fabric", "pgrep", "-x", "openh1"]
        return subprocess.CompletedProcess(argv, 0, stdout="4242\n", stderr="")

    raised = False
    try:
        gate.check_no_active_playtest(ssh_host="5900x.fabric", force=False, runner=fake_pgrep_busy)
    except RuntimeError as exc:
        raised = "4242" in str(exc)
    assert raised, "Expected active openh1 playtest to block remote run"

    # --force bypasses the pgrep guard cleanly
    gate.check_no_active_playtest(ssh_host="5900x.fabric", force=True, runner=fake_pgrep_busy)


def test_cli_parse_log_exit_codes_and_update_baseline():
    with tempfile.TemporaryDirectory() as tmp:
        td = Path(tmp)
        log_ok = td / "ok.log"
        log_ok.write_text(
            SAMPLE_4090_C40_LOG.replace("timed 9.950 ms", "timed 9.850 ms").replace("timed 9.990 ms", "timed 9.890 ms"),
            encoding="utf-8",
        )
        log_bad = td / "bad.log"
        log_bad.write_text(
            SAMPLE_4090_C40_LOG.replace("timed 9.950 ms", "timed 10.600 ms").replace("timed 9.990 ms", "timed 10.600 ms"),
            encoding="utf-8",
        )
        base_copy = td / "baselines.json"
        shutil.copy(gate.DEFAULT_BASELINES, base_copy)

        rc_ok = gate.main(
            [
                "--parse-log",
                str(log_ok),
                "--host",
                "5900x",
                "--profile",
                "4k_058",
                "--map",
                "c40",
                "--baseline",
                str(base_copy),
            ]
        )
        assert rc_ok == 0

        rc_bad = gate.main(
            [
                "--parse-log",
                str(log_bad),
                "--host",
                "5900x",
                "--profile",
                "4k_058",
                "--map",
                "c40",
                "--baseline",
                str(base_copy),
            ]
        )
        assert rc_bad != 0

        rc_upd = gate.main(
            [
                "--parse-log",
                str(log_ok),
                "--host",
                "5900x",
                "--profile",
                "4k_058",
                "--map",
                "c40",
                "--baseline",
                str(base_copy),
                "--update-baseline",
            ]
        )
        assert rc_upd == 0
        updated = json.loads(base_copy.read_text(encoding="utf-8"))
        assert updated["hosts"]["5900x"]["profiles"]["4k_058"]["maps"]["c40"]["frame_ms"] == 9.87
        assert updated["hosts"]["5900x"]["profiles"]["4k_058"]["maps"]["c40"]["kernels_ms"]["lt2_pt_wf_di_*"] == 2.25


def _make_menu_summary(idx: int, *, timed_ms: float = 0.040, timed_pct: float = 22.5, ts: int = 12) -> str:
    f0 = idx * 30
    f1 = f0 + 29
    measured = timed_ms / (timed_pct / 100.0) if timed_pct > 0 else timed_ms
    return (
        f"vulkan: kernel times: frames {f0} to {f1} (30 timed), timed {timed_ms:.3f} ms a frame, "
        f"span {timed_ms + 0.010:.3f} ms, between submissions 0.005 ms, "
        f"measured {measured:.3f} ms ({timed_pct:.1f}% timed), {ts} timestamps a frame\n"
        f"vulkan: kernel time: {timed_ms:.3f} ms, 1.00 a frame, UI blit\n"
    )


def test_filters_20_menu_summaries_before_debug_camera_set_and_extracts_steady_10_11_ms():
    chunks = [_make_menu_summary(i, timed_ms=0.035 + (i % 3) * 0.005, timed_pct=15.0 + (i % 4) * 10.0, ts=10 + (i % 12)) for i in range(19)]
    # Add a loading transition summary (higher ms, still < 80% timed and 0 PT kernels)
    chunks.append(_make_menu_summary(19, timed_ms=0.930, timed_pct=55.0, ts=40))
    # Camera cues fire after menu/loading
    chunks.append('halo-linux: network test: cue at tick 33: debug_camera_set "363.484 -679.128 75.103 94.0 21.4 -0.0 70.0"\n')
    chunks.append('halo-linux: network test: cue at tick 48: debug_camera_set "363.484 -679.128 75.103 94.0 21.4 -0.0 70.0"\n')
    # Post-cue summary #1 (straddles camera jump / warmup: 10.650 ms)
    chunks.append(
        "vulkan: kernel times: frames 728 to 814 (30 timed), timed 10.650 ms a frame, "
        "span 10.753 ms, between submissions 0.103 ms, measured 10.739 ms (99.2% timed), 86 timestamps a frame\n"
        "vulkan: kernel time: 2.910 ms, 1.00 a frame, LT2 lt2_pt_wf_di_fused_decoupled.comp@36\n"
        "vulkan: kernel time: 0.910 ms, 1.00 a frame, LT2 lt2_pt_wf_half_resolve.comp\n"
        "vulkan: kernel time: 0.650 ms, 1.00 a frame, LT2 lt2_visbuf_shade\n"
    )
    # Post-cue summary #2 (pure steady-state: 10.110 ms)
    chunks.append(
        "vulkan: kernel times: frames 817 to 902 (30 timed), timed 10.110 ms a frame, "
        "span 10.214 ms, between submissions 0.104 ms, measured 10.229 ms (98.8% timed), 85 timestamps a frame\n"
        "vulkan: kernel time: 2.680 ms, 1.00 a frame, LT2 lt2_pt_wf_di_fused_decoupled.comp@36\n"
        "vulkan: kernel time: 0.840 ms, 1.00 a frame, LT2 lt2_pt_wf_half_resolve.comp\n"
        "vulkan: kernel time: 0.610 ms, 1.00 a frame, LT2 lt2_visbuf_shade\n"
    )
    log_text = "".join(chunks)

    parsed = gate.parse_host_log(log_text, from_frame=120)
    assert parsed.summary_count == 22
    assert parsed.camera_cue_count == 2
    assert parsed.post_cue_summary_count == 2
    assert parsed.used_summary_count == 1
    assert parsed.selection_reason == "post_camera_cue_steady"
    assert abs(parsed.frame_ms - 10.110) < 1e-6
    assert abs(parsed.tracked_kernels["lt2_pt_wf_di_*"] - 2.680) < 1e-6
    assert abs(parsed.tracked_kernels["lt2_pt_wf_half_resolve.comp"] - 0.840) < 1e-6
    assert abs(parsed.tracked_kernels["lt2_visbuf_shade"] - 0.610) < 1e-6
    assert parsed.pt_kernel_ms > 4.0

    res = gate.evaluate_run(
        parsed,
        host="omarchy",
        profile="1080p_100",
        map_name="c40",
        baseline_ms=10.008,
        require_omm=False,
        max_anyhit=None,
    )
    assert res.passed is True, res.failures


def test_single_post_cue_summary_and_stale_post_cue_menu_straggler():
    # Single active summary after debug_camera_set (like 1080p_067 / c40 frames 1930..2043)
    log_single = (
        "".join(_make_menu_summary(i) for i in range(25))
        + 'halo-linux: network test: cue at tick 48: debug_camera_set "363.484 -679.128 75.103 94.0 21.4 -0.0 70.0"\n'
        + "vulkan: kernel times: frames 1930 to 2043 (30 timed), timed 7.420 ms a frame, "
          "span 7.510 ms, between submissions 0.090 ms, measured 7.490 ms (99.1% timed), 84 timestamps a frame\n"
        + "vulkan: kernel time: 1.280 ms, 1.00 a frame, LT2 lt2_pt_wf_di_fused_decoupled.comp@36\n"
        + "vulkan: kernel time: 0.370 ms, 1.00 a frame, LT2 lt2_pt_wf_half_resolve.comp\n"
        + "vulkan: kernel time: 0.340 ms, 1.00 a frame, LT2 lt2_visbuf_shade\n"
    )
    p1 = gate.parse_host_log(log_single, from_frame=120)
    assert p1.used_summary_count == 1
    assert p1.selection_reason == "post_camera_cue_single"
    assert abs(p1.frame_ms - 7.420) < 1e-6
    r1 = gate.evaluate_run(
        p1, host="omarchy", profile="1080p_067", map_name="c40", baseline_ms=7.357, require_omm=False, max_anyhit=None
    )
    assert r1.passed is True, r1.failures

    # A stale menu summary flushing right after debug_camera_set must NOT cause the lone real summary to be dropped
    log_straggler = (
        "".join(_make_menu_summary(i) for i in range(10))
        + 'halo-linux: network test: cue at tick 48: debug_camera_set "363.484 -679.128 75.103 94.0 21.4 -0.0 70.0"\n'
        + _make_menu_summary(10, timed_ms=0.045, timed_pct=30.0, ts=14)
        + "vulkan: kernel times: frames 1930 to 2043 (30 timed), timed 7.420 ms a frame, "
          "span 7.510 ms, between submissions 0.090 ms, measured 7.490 ms (99.1% timed), 84 timestamps a frame\n"
        + "vulkan: kernel time: 1.280 ms, 1.00 a frame, LT2 lt2_pt_wf_di_fused_decoupled.comp@36\n"
        + "vulkan: kernel time: 0.340 ms, 1.00 a frame, LT2 lt2_visbuf_shade\n"
    )
    p2 = gate.parse_host_log(log_straggler, from_frame=120)
    assert p2.used_summary_count == 1
    assert abs(p2.frame_ms - 7.420) < 1e-6


def test_menu_only_and_zero_pt_logs_fail_loudly_never_false_pass():
    # 1. Menu-only log (no debug_camera_set, 20 x 0.04 ms summaries, zero PT kernels)
    menu_only = "".join(_make_menu_summary(i) for i in range(20))
    p_menu = gate.parse_host_log(menu_only, from_frame=60)
    r_menu = gate.evaluate_run(
        p_menu,
        host="omarchy",
        profile="1080p_100",
        map_name="c40",
        baseline_ms=10.008,
        require_omm=False,
        max_anyhit=None,
    )
    assert r_menu.passed is False
    assert any("too low" in f for f in r_menu.failures)
    assert any("zero PT/visbuf kernel activity" in f for f in r_menu.failures)

    # CLI --parse-log and --update-baseline must also reject menu-only logs
    with tempfile.TemporaryDirectory() as tmp:
        td = Path(tmp)
        log_file = td / "menu_only.log"
        log_file.write_text(menu_only, encoding="utf-8")
        base_copy = td / "baselines.json"
        shutil.copy(gate.DEFAULT_BASELINES, base_copy)
        before = base_copy.read_text(encoding="utf-8")

        rc = gate.main([
            "--parse-log", str(log_file),
            "--host", "omarchy", "--profile", "1080p_100", "--map", "c40",
            "--baseline", str(base_copy),
        ])
        assert rc != 0

        rc_upd = gate.main([
            "--parse-log", str(log_file),
            "--host", "omarchy", "--profile", "1080p_100", "--map", "c40",
            "--baseline", str(base_copy),
            "--update-baseline",
        ])
        assert rc_upd != 0
        assert base_copy.read_text(encoding="utf-8") == before

    # 2. Pre-cue menu summaries + debug_camera_set with ZERO summaries after the cue
    no_post_cue = (
        "".join(_make_menu_summary(i) for i in range(12))
        + 'halo-linux: network test: cue at tick 48: debug_camera_set "363.484 -679.128 75.103 94.0 21.4 -0.0 70.0"\n'
    )
    p_none = gate.parse_host_log(no_post_cue, from_frame=60)
    assert p_none.frame_ms is None
    assert p_none.used_summary_count == 0
    assert p_none.selection_reason == "post_camera_cue_no_summaries"
    r_none = gate.evaluate_run(
        p_none,
        host="omarchy",
        profile="1080p_100",
        map_name="c40",
        baseline_ms=10.008,
        require_omm=False,
        max_anyhit=None,
    )
    assert r_none.passed is False
    assert any("after debug_camera_set cue" in f for f in r_none.failures)

    # 3. Non-PT classic/rasterized frames (2.5 ms, >= 0.5 ms, high timed %, but zero PT kernels) must fail
    classic_only = (
        "vulkan: kernel times: frames 120 to 149 (30 timed), timed 2.500 ms a frame, "
        "span 2.600 ms, between submissions 0.050 ms, measured 2.550 ms (98.0% timed), 52 timestamps a frame\n"
        "vulkan: kernel time: 1.900 ms, 12.00 a frame, bsp classic draw\n"
        "vulkan: kernel time: 0.600 ms, 4.00 a frame, model classic draw\n"
    )
    p_classic = gate.parse_host_log(classic_only, from_frame=60)
    r_classic = gate.evaluate_run(
        p_classic,
        host="omarchy",
        profile="1080p_100",
        map_name="c40",
        baseline_ms=10.008,
        require_omm=False,
        max_anyhit=None,
    )
    assert r_classic.passed is False
    assert any("zero PT/visbuf kernel activity" in f for f in r_classic.failures)


def test_offline_parse_log_without_camera_cues_filters_menu_prefix():
    # Manual run log without debug_camera_set: 15 menu summaries + 2 real PT gameplay summaries
    manual_log = (
        "".join(_make_menu_summary(i) for i in range(15))
        + "vulkan: kernel times: frames 600 to 685 (30 timed), timed 10.200 ms a frame, "
          "span 10.300 ms, between submissions 0.100 ms, measured 10.290 ms (99.1% timed), 86 timestamps a frame\n"
        + "vulkan: kernel time: 2.700 ms, 1.00 a frame, LT2 lt2_pt_wf_di_fused_decoupled.comp@36\n"
        + "vulkan: kernel time: 0.850 ms, 1.00 a frame, LT2 lt2_pt_wf_half_resolve.comp\n"
        + "vulkan: kernel time: 0.620 ms, 1.00 a frame, LT2 lt2_visbuf_shade\n"
        + "vulkan: kernel times: frames 688 to 773 (30 timed), timed 10.000 ms a frame, "
          "span 10.100 ms, between submissions 0.100 ms, measured 10.090 ms (99.1% timed), 85 timestamps a frame\n"
        + "vulkan: kernel time: 2.600 ms, 1.00 a frame, LT2 lt2_pt_wf_di_fused_decoupled.comp@36\n"
        + "vulkan: kernel time: 0.830 ms, 1.00 a frame, LT2 lt2_pt_wf_half_resolve.comp\n"
        + "vulkan: kernel time: 0.600 ms, 1.00 a frame, LT2 lt2_visbuf_shade\n"
    )
    parsed = gate.parse_host_log(manual_log, from_frame=60)
    assert parsed.camera_cue_count == 0
    assert parsed.summary_count == 17
    assert parsed.used_summary_count == 2
    assert parsed.selection_reason == "active_gameplay_filtered"
    assert abs(parsed.frame_ms - 10.100) < 1e-6
    assert abs(parsed.tracked_kernels["lt2_pt_wf_di_*"] - 2.650) < 1e-6

    res = gate.evaluate_run(
        parsed,
        host="omarchy",
        profile="1080p_100",
        map_name="c40",
        baseline_ms=10.008,
        require_omm=False,
        max_anyhit=None,
    )
    assert res.passed is True, res.failures


def test_default_frames_capture_multiple_post_cue_summaries():
    args = gate._parse_args([])
    assert args.frames == gate.DEFAULT_STEADY_FRAMES
    assert args.frames >= 180

    # G-BUFFER prefixed visbuf_shade labels must classify into the tracked bucket
    assert gate.classify_kernel_bucket("G-BUFFER lt2_visbuf_shade") == "lt2_visbuf_shade"

    for map_name in ("c40", "b30"):
        pose = gate.resolve_scene_pose(map_name)
        cues = gate.build_scene_cues(pose)
        last_cam_t = max(t for t, cmd in cues if "debug_camera_set" in cmd)
        shot_at, _warmup_s, frame_time, _exit_after = gate.compute_timing(pose, args.frames)
        post_cue_frames = (shot_at - last_cam_t) / frame_time
        # >= 200 post-cue frames guarantees 2+ full post-cue summaries while finishing
        # at shot_at <= 5.0s before b30's Pelican intro re-grabs camera control.
        assert post_cue_frames >= 200, f"{map_name}: only {post_cue_frames:.1f} frames after last camera cue"
        if map_name == "b30":
            assert shot_at <= 5.0, f"b30 shot_at={shot_at}s exceeds Pelican camera re-grab (~5.2s)"


def main() -> int:
    tests = [
        test_baselines_json_has_wave38_seeds,
        test_parse_rtx4090_host_log_metrics_and_kernels,
        test_parse_strix_halo_host_log_fused_di,
        test_threshold_pass_and_fail_pct_and_abs_ms,
        test_omm_off_fails_gate,
        test_anyhit_invariants_c40_and_b30,
        test_safety_rules_save_root_env_and_pgrep,
        test_cli_parse_log_exit_codes_and_update_baseline,
        test_filters_20_menu_summaries_before_debug_camera_set_and_extracts_steady_10_11_ms,
        test_single_post_cue_summary_and_stale_post_cue_menu_straggler,
        test_menu_only_and_zero_pt_logs_fail_loudly_never_false_pass,
        test_offline_parse_log_without_camera_cues_filters_menu_prefix,
        test_default_frames_capture_multiple_post_cue_summaries,
    ]
    for fn in tests:
        fn()
        print(f"PASS {fn.__name__}")
    print(f"{len(tests)} passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
