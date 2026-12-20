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

    # Verify b30_beach on omarchy uses 30 Hz Pelican warmup + canonical beach pose + SMAA at 1.00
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
    assert "HALO_SCREENSHOT_AT=8.5,quit" in cmd_b30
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
    ]
    for fn in tests:
        fn()
        print(f"PASS {fn.__name__}")
    print(f"{len(tests)} passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
