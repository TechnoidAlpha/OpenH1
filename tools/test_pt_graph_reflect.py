#!/usr/bin/env python3
"""Unit tests for the Build-Time SPIR-V PT Pass-Graph Reflection Checker,
`pt_async_graph.c` Slot-List Soundness, Deterministic Byte Ledger & Perf Baselines.

Runnable both with pytest (`python3 -m pytest -q tools/test_pt_graph_reflect.py`)
and standalone (`python3 tools/test_pt_graph_reflect.py`).
"""

from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from tools import pt_perf_gate as gate  # noqa: E402
from tools import pt_reflect as refl  # noqa: E402
from tools import vulkan_lt_shaders as vls  # noqa: E402


SYNTHETIC_SPIRV_DIS = """\
               OpDecorate %img_r Binding 2
               OpDecorate %img_r DescriptorSet 0
               OpDecorate %img_w Binding 4
               OpDecorate %img_w DescriptorSet 0
               OpDecorate %bufs Binding 6
               OpDecorate %bufs DescriptorSet 0
        %c43 = OpConstant %uint 43
        %c44 = OpConstant %uint 44
        %c45 = OpConstant %uint 45
         %c0 = OpConstantNull %uint
         %c9 = OpConstant %uint 9
        %c19 = OpConstant %uint 19
        %sel = OpSelect %uint %cond %c43 %c44
        %p_r = OpAccessChain %ptr_img %img_r %sel
        %p_w = OpAccessChain %ptr_img %img_w %c45
       %pb_0 = OpAccessChain %ptr_buf %bufs %c0 %c0
       %pb_9 = OpAccessChain %ptr_buf %bufs %c9 %c0
      %pb_19 = OpAccessChain %ptr_buf %bufs %c19 %c0
     %pb_19c = OpCopyObject %ptr_buf %pb_19
       %val0 = OpLoad %uint %pb_0
               OpStore %pb_19c %val0
       %old9 = OpAtomicIAdd %uint %pb_9 %c0 %c0 %c43
               OpRayQueryInitializeKHR %rq %tlas %c0 %c0 %org %t0 %dir %t1
"""

SYNTHETIC_PERFQ_LOG = """\
halo-host: vulkan: perf_query: mode=read (RADV)
halo-host: vulkan: perf_query: [frame 80] TOTAL | calls=40 | cycles=26600000 | waves=500000 | valu_busy=20.0% | vram_read=633.00 MB
halo-host: vulkan: perf_query: [frame 80] reblur_temporal@3 | calls=4 | cycles=3000000 | waves=80000 | valu_busy=30.0% | vram_read=112.00 MB
halo-host: vulkan: perf_query: [frame 81] TOTAL | calls=40 | cycles=26800000 | waves=502000 | valu_busy=20.2% | vram_read=635.00 MB
halo-host: vulkan: perf_query: [frame 81] reblur_temporal@3 | calls=4 | cycles=3100000 | waves=81000 | valu_busy=30.5% | vram_read=114.00 MB
"""


def test_slot_tables_resolve_all_appendix_a_unknowns():
    tables = refl.load_slot_tables()
    # Appendix A previously-unknown buffers: 4, 8, 17
    for bslot, expected_sub in (
        (4, "BAKE_LAMPS"),
        (8, "LISTS"),
        (17, "EFFECTS_SPHERES"),
    ):
        formatted = tables.format_slot("buf", bslot)
        assert ":?" not in formatted, f"Buffer slot {bslot} unresolved: {formatted}"
        assert expected_sub in formatted, f"Buffer slot {bslot} expected {expected_sub}, got {formatted}"

    # Appendix A previously-unknown images: 57, 58, 62, 82 (plus 73, 84)
    for islot, expected_sub in (
        (57, "GLASS_LAYER"),
        (58, "GLASS_"),
        (62, "GLASS_RATIO"),
        (73, "TARGET"),
        (82, "VOL"),
        (84, "WEATHER_HALF"),
    ):
        formatted = tables.format_slot("img", islot)
        assert ":?" not in formatted, f"Image slot {islot} unresolved: {formatted}"
        assert expected_sub in formatted, f"Image slot {islot} expected {expected_sub}, got {formatted}"


def test_parse_spirv_disassembly_handles_select_copy_atomic_and_rq():
    res = refl.parse_spirv_disassembly(refl.KernelSpec("synthetic.comp"), SYNTHETIC_SPIRV_DIS, spirv_bytes=1234)
    assert res.img_r == frozenset({43, 44})
    assert res.img_w == frozenset({45})
    assert res.buf_r == frozenset({0, 9})
    assert res.buf_w == frozenset({9, 19})
    assert res.dyn == ()
    assert res.ray_query_inits == 1
    assert res.spirv_bytes == 1234


def test_perfq_log_reader():
    with tempfile.TemporaryDirectory() as tmp:
        p = Path(tmp) / "perfq.log"
        p.write_text(SYNTHETIC_PERFQ_LOG, encoding="utf-8")
        mode, frames = refl.parse_perf_query_log(p)
        assert "mode=read" in mode
        assert sorted(frames.keys()) == [80, 81]
        assert frames[80]["TOTAL"]["vram_read"] == 633.0
        table = refl.format_perf_query_table(p, last=2, min_share=0.5)
        assert "reblur_temporal@3" in table
        assert "634.00" in table  # median of 633 & 635


def test_async_graph_and_declared_writes_soundness():
    tc = refl.find_toolchain()
    if not tc.ready:
        print(f"SKIP test_async_graph_and_declared_writes_soundness (missing {', '.join(tc.missing)})")
        return

    tables = refl.load_slot_tables()
    chains = refl.build_standard_chains()
    needed = refl._all_required_kernels(need_check=True, need_ledger=True, chains=chains)
    # Also verify ser_glass.rgen has zero unresolved slots
    needed.append(refl.KernelSpec("lt2_pt_ser_glass.rgen"))
    reflected = refl.reflect_many(needed, tc)

    report = refl.run_soundness_checks(reflected, tables)
    assert report.unresolved_slots == [], f"Unresolved slot names: {report.unresolved_slots}"
    assert report.declared_write_errors == [], f"Undeclared writes: {report.declared_write_errors}"
    assert report.declared_write_checked == len(refl.DECLARED_WRITE_CHECKS)
    assert report.async_missing_images == [], f"pt_async_graph missing image slots: {report.async_missing_images}"
    assert report.async_stale_images == [], f"pt_async_graph stale image slots: {report.async_stale_images}"
    assert report.async_missing_buffers == [], f"pt_async_graph missing buffer slots: {report.async_missing_buffers}"
    assert report.async_stale_buffers == [], f"pt_async_graph stale buffer slots: {report.async_stale_buffers}"
    assert report.async_unbound_images == [], f"pt_async_graph_arm binds non-concurrent images: {report.async_unbound_images}"
    assert report.async_unbound_buffers == [], f"pt_async_graph_arm binds non-concurrent buffers: {report.async_unbound_buffers}"
    assert report.ok is True


def test_deterministic_byte_ledger_invariants_and_regression_detection():
    tc = refl.find_toolchain()
    if not tc.ready:
        print(f"SKIP test_deterministic_byte_ledger_invariants_and_regression_detection (missing {', '.join(tc.missing)})")
        return

    tables = refl.load_slot_tables()
    chains = refl.build_standard_chains()
    needed = refl._all_required_kernels(need_check=False, need_ledger=True, chains=chains)
    reflected = refl.reflect_many(needed, tc)

    ledgers = {cfg.name: refl.compute_chain_ledger(cfg, reflected, tables) for cfg in chains}
    for name, lg in ledgers.items():
        assert lg.total_read_mib > 0.0 and lg.total_write_mib > 0.0
        assert lg.config.budget_total_mib is not None
        assert lg.total_mib <= lg.config.budget_total_mib, (
            f"{name}: {lg.total_mib:.2f} MiB exceeds budget {lg.config.budget_total_mib:.2f} MiB"
        )

    # Exact 2.25x area ratio between 1920x1080 and 1280x720 for identical pass graphs (RTX 4090)
    ratio_r = ledgers["rtx4090_1080p_dlss_rr"].total_read_mib / ledgers["rtx4090_720p_dlss_rr"].total_read_mib
    ratio_w = ledgers["rtx4090_1080p_dlss_rr"].total_write_mib / ledgers["rtx4090_720p_dlss_rr"].total_write_mib
    assert abs(ratio_r - 2.25) < 1e-6, f"Expected exact 2.25x read scaling, got {ratio_r}"
    assert abs(ratio_w - 2.25) < 1e-6, f"Expected exact 2.25x write scaling, got {ratio_w}"

    # Regression detection proof: adding a single full-frame 16 B/px read (slot 44 PT_MAT) to
    # reblur_atrous_p0@2 must add exactly 1280*720*16 / 2^20 = 14.0625 MiB at 720p and trip budget!
    strix_720_cfg = next(c for c in chains if c.name == "strix_720p_fsr")
    mutated = dict(reflected)
    atrous_key = refl.KernelSpec("lt2_pt_reblur_atrous.comp", spec=0x2).cache_key
    orig = mutated[atrous_key]
    assert 44 not in orig.img_r
    mutated[atrous_key] = refl.ReflectionResult(
        kernel=orig.kernel,
        img_r=orig.img_r | frozenset({44}),
        img_w=orig.img_w,
        buf_r=orig.buf_r,
        buf_w=orig.buf_w,
        dyn=orig.dyn,
        spirv_bytes=orig.spirv_bytes,
        ray_query_inits=orig.ray_query_inits,
    )
    regressed = refl.compute_chain_ledger(strix_720_cfg, mutated, tables)
    delta_mib = regressed.total_read_mib - ledgers["strix_720p_fsr"].total_read_mib
    expected_delta = (1280 * 720 * 16) / refl.MIB  # 14.0625 MiB
    assert abs(delta_mib - expected_delta) < 1e-6, f"Expected +{expected_delta} MiB, got +{delta_mib}"
    assert regressed.total_mib > strix_720_cfg.budget_total_mib, "Silent full-frame read must trip byte budget!"


def test_refreshed_perf_baselines_parse_cleanly_with_pt_perf_gate():
    data = gate.load_baselines(gate.DEFAULT_BASELINES)
    assert data["schema_version"] == 1
    assert data["thresholds"]["max_pct"] == 3.0
    assert data["thresholds"]["max_ms"] == 0.25

    h5900 = data["hosts"]["5900x"]
    assert h5900["require_omm"] is True
    assert h5900["profiles"]["4k_050"]["maps"]["c40"]["frame_ms"] == 7.72
    assert h5900["profiles"]["4k_050"]["maps"]["b30"]["frame_ms"] == 6.742
    assert h5900["profiles"]["4k_050"]["maps"]["bloodgulch"]["frame_ms"] == 5.844
    assert h5900["profiles"]["4k_050"]["maps"]["b30"]["kernels_ms"]["DLSS RR"] == 2.636

    hom = data["hosts"]["omarchy"]
    assert hom["require_omm"] is False
    assert hom["profiles"]["1080p_100"]["maps"]["c40"]["frame_ms"] == 10.008
    assert hom["profiles"]["1080p_100"]["maps"]["b30"]["frame_ms"] == 7.314
    assert hom["profiles"]["1080p_067"]["maps"]["c40"]["frame_ms"] == 7.357
    assert hom["profiles"]["1080p_067"]["maps"]["b30"]["frame_ms"] == 7.3
    assert hom["profiles"]["1080p_067"]["maps"]["bloodgulch"]["frame_ms"] == 6.533
    assert hom["profiles"]["1080p_067"]["maps"]["b30"]["kernels_ms"]["lt2_pt_wf_di_*"] == 0.705

    # Verify resolve_aa_env maps omarchy profiles cleanly: 1.00 -> smaa, 0.67 -> fsr
    assert gate.resolve_aa_env(hom["aa"], 1.00, host="omarchy") == {
        "HALO_TEMPORAL_AA": "off",
        "HALO_ANTI_ALIASING": "smaa",
    }
    assert gate.resolve_aa_env(hom["aa"], 0.67, host="omarchy") == {"HALO_TEMPORAL_AA": "fsr"}


def test_pt_async_graph_uses_generated_bitmasks():
    src = (ROOT / "port/linux/vulkan/pt/pt_async_graph.c").read_text(encoding="utf-8")
    assert '#include "lt/xgpu_vulkan_lt_graph.inc"' in src
    img_body = refl._extract_c_function_body(src, "pt_async_graph_image_slot_concurrent")
    buf_body = refl._extract_c_function_body(src, "pt_async_graph_buffer_slot_concurrent")
    assert "PT_ASYNC_IMG_MASK_LO" in img_body and "PT_ASYNC_IMG_MASK_HI" in img_body
    assert "PT_ASYNC_BUF_MASK" in buf_body
    assert "switch" not in img_body and "case " not in img_body
    assert "switch" not in buf_body and "case " not in buf_body


def test_generated_graph_hazard_table_soundness_and_elision():
    tc = refl.find_toolchain()
    if not tc.ready:
        print(f"SKIP test_generated_graph_hazard_table_soundness_and_elision (missing {', '.join(tc.missing)})")
        return

    # Compile all kernels required for async Window-2, dynamic-slot checks, independent pairs, and dependent chains.
    base_kernels = [
        ("lt2_pt_sharc_resolve.comp", ()),
        ("lt2_pt_regir_build.comp", ()),
        ("lt2_lights_air_mark.comp", ()),
        ("lt2_lights_air_carry.comp", ()),
        ("lt2_lights_air.comp", ()),
        ("lt2_pt_sun_vis.comp", ()),
        ("lt2_weather_precip.comp", ()),
        ("lt2_weather_precip_upsample.comp", ()),
        ("lt2_volumetric_blasts.comp", ()),
        ("lt2_pt_bloom_down.comp", ()),
        ("lt2_pt_bloom_up.comp", ()),
        ("lt2_reflect_cube_mean.comp", ()),
        ("lt2_pbr_blood.comp", ()),
        ("lt2_weather_roof.comp", ()),
        ("lt2_fog_sim.comp", ()),
        ("lt2_surface_sim.comp", ()),
        ("lt2_water_sim.comp", ()),
        ("lt2_lights_grid.comp", ()),
        ("lt2_lights_glow.comp", ()),
        ("lt2_pt_hot_lamps_pack.comp", ()),
        ("lt2_volume_grid.comp", ()),
        ("lt2_volume_sun.comp", ()),
        ("lt2_pt_volume.comp", ()),
        ("lt2_fog_screen.comp", ()),
        ("lt2_pt_wf_di_fused_decoupled.comp", ()),
        ("lt2_pt_wf_di_unified.comp", ()),
        ("lt2_pt_wf_di_shade_unified.comp", ("WF_DECOUPLED_VIS",)),
        ("lt2_pt_wf_di_vis.comp", ()),
        ("lt2_pt_wf_bounce_raygen.comp", ()),
        ("lt2_pt_wf_trace.comp", ()),
        ("lt2_pt_wf_shade_bsp.comp", ()),
        ("lt2_pt_wf_shade_model.comp", ()),
        ("lt2_pt_wf_half_resolve.comp", ()),
        ("lt2_pt_wf_half_vis.comp", ()),
        ("lt2_pt_wf_compose_rr.comp", ()),
        ("lt2_pt_reblur_temporal.comp", ()),
        ("lt2_pt_reblur_atrous.comp", ()),
        ("lt2_reflect_water_shade_bsp.comp", ()),
        ("lt2_reflect_water_shade_model.comp", ()),
    ]
    compiled: dict[str, bytes] = {}
    for src_name, defs in base_kernels:
        kname = vls.kernel_name(src_name, defs)
        compiled[kname] = vls.spirv(vls.FOLDER / src_name, defs, glslang=tc.glslang, validate=False)

    inc_text, entries, (async_lo, async_hi, async_buf) = refl.generate_lt_graph_inc(
        compiled, spirv_opt=tc.spirv_opt
    )
    by_key = {e.kernel: e for e in entries}

    # 1. Strictly sorted for C bsearch
    keys = [e.kernel for e in entries]
    assert keys == sorted(keys) and len(keys) == len(set(keys))

    # 2. Binary SPIR-V reflector matches spirv-dis live reflection bit-for-bit
    live_specs = [
        ("lt2_pt_wf_di_fused_decoupled.comp@36", refl.KernelSpec("lt2_pt_wf_di_fused_decoupled.comp", spec=0x36)),
        ("lt2_pt_wf_di_unified.comp@34", refl.KernelSpec("lt2_pt_wf_di_unified.comp", spec=0x34)),
        (
            "lt2_pt_wf_di_shade_unified_decoupled.comp@1a",
            refl.KernelSpec("lt2_pt_wf_di_shade_unified.comp", defines=("WF_DECOUPLED_VIS",), spec=0x1A),
        ),
        ("lt2_pt_wf_di_vis.comp@6", refl.KernelSpec("lt2_pt_wf_di_vis.comp", spec=0x6)),
        ("lt2_pt_wf_bounce_raygen.comp@9", refl.KernelSpec("lt2_pt_wf_bounce_raygen.comp", spec=0x9)),
        ("lt2_pt_wf_shade_bsp.comp@3", refl.KernelSpec("lt2_pt_wf_shade_bsp.comp", spec=0x3)),
        ("lt2_pt_wf_shade_model.comp@3", refl.KernelSpec("lt2_pt_wf_shade_model.comp", spec=0x3)),
        ("lt2_pt_wf_half_resolve.comp@3", refl.KernelSpec("lt2_pt_wf_half_resolve.comp", spec=0x3)),
        ("lt2_pt_wf_compose_rr.comp@46", refl.KernelSpec("lt2_pt_wf_compose_rr.comp", spec=0x46)),
        ("lt2_pt_reblur_temporal.comp@7", refl.KernelSpec("lt2_pt_reblur_temporal.comp", spec=0x7)),
        ("lt2_pt_reblur_atrous.comp@1", refl.KernelSpec("lt2_pt_reblur_atrous.comp", spec=0x1)),
        ("lt2_pt_bloom_down.comp", refl.KernelSpec("lt2_pt_bloom_down.comp")),
        ("lt2_pt_bloom_up.comp", refl.KernelSpec("lt2_pt_bloom_up.comp")),
        ("lt2_weather_precip.comp", refl.KernelSpec("lt2_weather_precip.comp")),
    ]
    live_map = refl.reflect_many([sp for _, sp in live_specs], tc)
    for key, sp in live_specs:
        expected = refl.hazard_from_reflection(key, live_map[sp.cache_key])
        assert by_key[key] == expected, f"Mismatch for {key}: generated={by_key[key]} live={expected}"

    # 3. Soundness guarantee: dynamic-slot kernels MUST have dynamic_slots != 0 and ALWAYS conflict
    for dyn_key in (
        "lt2_pt_bloom_down.comp",
        "lt2_pt_bloom_up.comp",
        "lt2_reflect_cube_mean.comp",
        "lt2_weather_precip.comp",
        "lt2_weather_precip_upsample.comp",
    ):
        assert by_key[dyn_key].dynamic_slots != 0, f"{dyn_key} must set dynamic_slots != 0!"
        assert refl.hazards_conflict(by_key[dyn_key], by_key["lt2_pt_sun_vis.comp"]) is True
        assert refl.hazards_conflict(by_key["lt2_pt_sun_vis.comp"], by_key[dyn_key]) is True

    # 4. Known truly slot-independent pairs have ZERO RAW/WAW/WAR overlap (auto-elided!)
    for a, b in (
        ("lt2_pbr_blood.comp", "lt2_weather_roof.comp"),
        ("lt2_fog_sim.comp", "lt2_surface_sim.comp"),
        ("lt2_surface_sim.comp", "lt2_water_sim.comp"),
        ("lt2_lights_grid.comp", "lt2_lights_glow.comp"),
        ("lt2_pt_hot_lamps_pack.comp", "lt2_pt_regir_build.comp"),
        ("lt2_volume_sun.comp@3", "lt2_pt_volume.comp@3"),
        ("lt2_pt_volume.comp@3", "lt2_pt_wf_half_resolve.comp@3"),
        ("lt2_pt_wf_di_vis.comp@6", "lt2_volume_grid.comp"),
        ("lt2_pt_sharc_resolve.comp", "lt2_pt_sun_vis.comp"),
    ):
        assert not refl.hazards_conflict(by_key[a], by_key[b]), f"Expected zero slot hazard between {a} and {b}"

    # 5. Sub-resource-disjoint _nobarrier pairs honestly report their shared slots (soundness!)
    for a, b in (
        ("lt2_pt_wf_shade_bsp.comp@3", "lt2_pt_wf_shade_model.comp@3"),
        ("lt2_pt_wf_di_vis.comp@6", "lt2_pt_wf_bounce_raygen.comp@9"),
        ("lt2_reflect_water_shade_bsp.comp", "lt2_reflect_water_shade_model.comp"),
    ):
        assert refl.hazards_conflict(by_key[a], by_key[b]), (
            f"Sub-resource-disjoint pair {a} / {b} shares Vulkan slot(s) and must not be silently masked out"
        )

    # 6. Known dependent pairs MUST trigger a barrier
    for a, b in (
        ("lt2_pt_wf_di_fused_decoupled.comp@36", "lt2_pt_wf_bounce_raygen.comp@9"),
        ("lt2_pt_wf_bounce_raygen.comp@9", "lt2_pt_wf_trace.comp"),
        ("lt2_pt_wf_trace.comp", "lt2_pt_wf_shade_bsp.comp@3"),
        ("lt2_pt_wf_half_resolve.comp@3", "lt2_pt_wf_half_vis.comp"),
        ("lt2_pt_wf_half_vis.comp", "lt2_pt_reblur_temporal.comp@7"),
        ("lt2_pt_reblur_temporal.comp@7", "lt2_pt_reblur_atrous.comp@2"),
        ("lt2_pt_reblur_atrous.comp@2", "lt2_pt_reblur_atrous.comp@1"),
        ("lt2_pt_reblur_atrous.comp@1", "lt2_fog_screen.comp"),
        ("lt2_pt_wf_di_unified.comp@34", "lt2_pt_wf_di_shade_unified_decoupled.comp@1a"),
        ("lt2_pt_wf_di_shade_unified_decoupled.comp@1a", "lt2_pt_wf_di_vis.comp@6"),
        ("lt2_volume_sun.comp@3", "lt2_pt_wf_compose_rr.comp@46"),
        ("lt2_pt_volume.comp@3", "lt2_pt_wf_compose_rr.comp@46"),
    ):
        assert refl.hazards_conflict(by_key[a], by_key[b]), f"Dependent pair {a} -> {b} MUST trigger a barrier!"

    # 7. Generated C header compiles cleanly under -std=gnu89 -Wall -Wextra -Werror and passes runtime checks
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if cc and sys.platform.startswith("linux"):
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            (t / "xgpu_vulkan_lt_graph.inc").write_text(inc_text, encoding="utf-8")
            harness = t / "check_graph.c"
            harness.write_text(
                f"""
                #include <assert.h>
                #include <string.h>
                #define LT2_GRAPH_DEFINE_TABLE 1
                #include "xgpu_vulkan_lt_graph.inc"

                int main(void)
                {{
                    size_t i;
                    assert(LT2_GRAPH_HAZARD_COUNT == {len(entries)}u);
                    assert(PT_ASYNC_IMG_MASK_LO == 0x{async_lo:016x}ULL);
                    assert(PT_ASYNC_IMG_MASK_HI == 0x{async_hi:016x}ULL);
                    assert(PT_ASYNC_BUF_MASK == 0x{async_buf:08x}u);
                    for (i = 1u; i < (size_t)LT2_GRAPH_HAZARD_COUNT; i++)
                        assert(strcmp(lt2_graph_hazards[i - 1u].kernel, lt2_graph_hazards[i].kernel) < 0);
                    return 0;
                }}
                """,
                encoding="utf-8",
            )
            bin_path = t / "check_graph"
            subprocess.run(
                [cc, "-std=gnu89", "-Wall", "-Wextra", "-Werror", f"-I{t}", str(harness), "-o", str(bin_path)],
                check=True,
            )
            subprocess.run([str(bin_path)], check=True)


def main() -> int:
    tests = [
        test_slot_tables_resolve_all_appendix_a_unknowns,
        test_parse_spirv_disassembly_handles_select_copy_atomic_and_rq,
        test_perfq_log_reader,
        test_async_graph_and_declared_writes_soundness,
        test_deterministic_byte_ledger_invariants_and_regression_detection,
        test_refreshed_perf_baselines_parse_cleanly_with_pt_perf_gate,
        test_pt_async_graph_uses_generated_bitmasks,
        test_generated_graph_hazard_table_soundness_and_elision,
    ]
    for fn in tests:
        fn()
        print(f"PASS {fn.__name__}")
    print(f"{len(tests)} passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
