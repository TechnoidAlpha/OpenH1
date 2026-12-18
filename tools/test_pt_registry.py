"""Tests for the PT pipeline registry (port/linux/vulkan/pt/pt_registry.[ch])
and the polyglot C/GLSL slot contract (port/linux/vulkan/pt/pt_slots.h)."""

import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

import pytest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from tools import vulkan_lt_shaders  # noqa: E402

PT_DIR = ROOT / "port/linux/vulkan/pt"
PT_SLOTS_H = PT_DIR / "pt_slots.h"
PT_REGISTRY_H = PT_DIR / "pt_registry.h"
PT_REGISTRY_C = PT_DIR / "pt_registry.c"
LT2_H = ROOT / "port/linux/vulkan/xgpu_vulkan_lt2.h"
LT2_C = ROOT / "port/linux/vulkan/xgpu_vulkan_lt2.c"
LT2_COMMON_GLSL = ROOT / "port/linux/vulkan/lt/lt2_common.glsl"

EXPECTED_WAVE32 = {
    "lt2_pt_wf_di_unified.comp",
    "lt2_pt_wf_di_shade_unified.comp",
    "lt2_pt_wf_di_shade_unified_decoupled.comp",
    "lt2_pt_wf_di_vis.comp",
    "lt2_pt_wf_di_fused_decoupled.comp",
    "lt2_pt_wf_resolve_rr.comp",
    "lt2_pt_resolve.comp",
    "lt2_pt_wf_half_vis.comp",
    "lt2_pt_wf_trace.comp",
    "lt2_pt_wf_trace_posfetch.comp",
    "lt2_pt_wf_shade_bsp.comp",
    "lt2_pt_wf_shade_model.comp",
    "lt2_pt_regir_build.comp",
    "lt2_glass.comp",
    "lt2_glass_trace.comp",
    "lt2_reflect_glass.comp",
    "lt2_reflect_glass_trace.comp",
    "lt2_reflect_glass_shade_bsp.comp",
    "lt2_reflect_glass_shade_model.comp",
    "lt2_reflect_water_trace.comp",
    "lt2_reflect_water_shade.comp",
    "lt2_reflect_water_shade_bsp.comp",
    "lt2_reflect_water_shade_model.comp",
    "lt2_pt_water_under.comp",
    "lt2_lights_air.comp",
    "lt2_volume_sun.comp",
}


def _parse_registry_entries():
    text = PT_REGISTRY_C.read_text(encoding="utf-8")
    table_match = re.search(
        r"pt_kernel_table\[PT_KERNEL_COUNT\]\s*=\s*\{(.*?)\n\};", text, re.S
    )
    assert table_match, "Could not locate pt_kernel_table in pt_registry.c"
    body = table_match.group(1)
    entries = []
    for match in re.finditer(
        r"\{\s*(PT_K_[A-Z0-9_]+)\s*,\s*\"([^\"]+)\"\s*,\s*([^,]+?)\s*,\s*\{([^}]*)\}\s*,\s*(\d+)\s*\}",
        body,
        re.S,
    ):
        kid, base_name, flags, specs_text, spec_count = match.groups()
        spec_count = int(spec_count)
        specs = [
            int(tok.rstrip("uU"), 0)
            for tok in re.findall(r"0x[0-9a-fA-F]+[uU]?|\d+[uU]?", specs_text)
        ]
        entries.append(
            {
                "id": kid,
                "base_name": base_name,
                "flags": flags.strip(),
                "specs": specs[:spec_count] if spec_count else [],
                "spec_count": spec_count,
            }
        )
    assert entries, "No entries parsed from pt_kernel_table"
    return entries


def _lt2_kernels_most():
    text = LT2_C.read_text(encoding="utf-8")
    match = re.search(r"#define\s+LT2_KERNELS_MOST\s+(\d+)", text)
    assert match, "LT2_KERNELS_MOST not found in xgpu_vulkan_lt2.c"
    return int(match.group(1))


def test_registry_base_names_exist_in_lt2_kernels():
    known = {
        vulkan_lt_shaders.kernel_name(source, defines)
        for _, source, defines in vulkan_lt_shaders.LT2_KERNELS
    }
    if not vulkan_lt_shaders.BUILD_HYBRID:
        known |= vulkan_lt_shaders.HYBRID_ONLY_KERNELS
    entries = _parse_registry_entries()
    seen_ids = set()
    seen_names = set()
    for entry in entries:
        assert entry["id"] not in seen_ids, f"Duplicate kernel id {entry['id']}"
        assert entry["base_name"] not in seen_names, f"Duplicate base_name {entry['base_name']}"
        seen_ids.add(entry["id"])
        seen_names.add(entry["base_name"])
        assert entry["base_name"] in known, (
            f"{entry['id']} references unknown LT2 kernel {entry['base_name']!r}"
        )


def test_hybrid_only_kernels_excluded_by_default():
    assert len(vulkan_lt_shaders.HYBRID_ONLY_KERNELS) == 20
    lt2_sources = {source for _, source, _ in vulkan_lt_shaders.LT2_KERNELS}
    radv_sources = {source for _, source, _ in vulkan_lt_shaders.LT2_RADV_KERNELS}
    # PT emitter/glow kernels and Photo/Reference PT kernels must always remain in LT2_KERNELS.
    required_pt = {
        "lt2_bake_lamp_covers.comp",
        "lt2_glow_measure.comp",
        "lt2_bake_object_glow.comp",
        "lt2_bake_glow_draw.comp",
        "lt2_vis.comp",
        "lt2_bake_near.comp",
    }
    assert required_pt <= lt2_sources
    assert not (required_pt & vulkan_lt_shaders.HYBRID_ONLY_KERNELS)
    if not vulkan_lt_shaders.BUILD_HYBRID:
        assert not (vulkan_lt_shaders.HYBRID_ONLY_KERNELS & lt2_sources)
        assert not (vulkan_lt_shaders.HYBRID_ONLY_KERNELS & radv_sources)
    else:
        assert vulkan_lt_shaders.HYBRID_ONLY_KERNELS <= lt2_sources


def test_registry_wave32_coverage():
    entries = _parse_registry_entries()
    wave32_names = {
        entry["base_name"] for entry in entries if "PT_KF_WAVE32" in entry["flags"]
    }
    missing = EXPECTED_WAVE32 - wave32_names
    assert not missing, f"Missing PT_KF_WAVE32 flag on: {sorted(missing)}"


def test_registry_total_prepared_keys_below_limit():
    entries = _parse_registry_entries()
    limit = _lt2_kernels_most()
    assert limit >= 256, f"Expected LT2_KERNELS_MOST >= 256, got {limit}"
    registry_keys = sum(max(1, entry["spec_count"]) for entry in entries)
    # Non-registry subsystem kernels (lights, volume, effects, vis, bake, direct, movers, reflect)
    # add ~45 unique keys at most; verify generous headroom under LT2_KERNELS_MOST.
    assert registry_keys < limit, (
        f"Registry worst-case keys ({registry_keys}) must be < LT2_KERNELS_MOST ({limit})"
    )
    assert registry_keys + 50 < limit, (
        f"Registry ({registry_keys}) + subsystems (~50) approaches LT2_KERNELS_MOST ({limit})"
    )


def test_pt_slots_polyglot_and_bounds():
    text = PT_SLOTS_H.read_text(encoding="utf-8")
    # Strip block comments and line comments; every remaining non-empty line must be a preprocessor directive.
    stripped = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    stripped = re.sub(r"//[^\n]*", "", stripped)
    for lineno, line in enumerate(stripped.splitlines(), 1):
        s = line.strip()
        if not s:
            continue
        assert s.startswith("#"), f"pt_slots.h:{lineno}: non-preprocessor line not GLSL/C89 polyglot: {s!r}"
        assert not re.search(r"\b(enum|struct|typedef|union|static|extern)\b", s), (
            f"pt_slots.h:{lineno}: C declaration forbidden in polyglot header: {s!r}"
        )

    lt2_h_text = LT2_H.read_text(encoding="utf-8")
    lt2_glsl_text = LT2_COMMON_GLSL.read_text(encoding="utf-8")
    m_h_img = re.search(r"LT2_IMAGES\s*=\s*(\d+)", lt2_h_text)
    m_h_buf = re.search(r"LT2_BUFFERS\s*=\s*(\d+)", lt2_h_text)
    m_g_img = re.search(r"#define\s+LT2_IMAGES\s+(\d+)", lt2_glsl_text)
    m_g_buf = re.search(r"#define\s+LT2_BUFFERS\s+(\d+)", lt2_glsl_text)
    assert m_h_img and m_h_buf and m_g_img and m_g_buf
    assert int(m_h_img.group(1)) == 116 and int(m_g_img.group(1)) == 116
    assert int(m_h_buf.group(1)) == 28 and int(m_g_buf.group(1)) == 28

    pt_imgs = {
        name: int(val)
        for name, val in re.findall(r"#define\s+(PT_IMG_[A-Z0-9_]+)\s+(\d+)", text)
    }
    pt_bufs = {
        name: int(val)
        for name, val in re.findall(r"#define\s+(PT_BUF_[A-Z0-9_]+)\s+(\d+)", text)
    }
    assert len(pt_imgs) == 15
    assert set(pt_imgs.values()) == set(range(89, 104))
    assert len(pt_bufs) == 3
    assert set(pt_bufs.values()) == {21, 22, 23}
    assert re.search(r"#define\s+WF_IMG_PRE_TRANSP\s+46\b", text)
    assert re.search(r"#define\s+PT_FLAG_DECAL_LIGHT\s+\(1u\s*<<\s*25u\)", text)
    assert re.search(r"#define\s+PT_FLAG_REGIR_VIS\s+\(1u\s*<<\s*26u\)", text)
    assert re.search(r"#define\s+PT_READ_FLAG_INTERLEAVED\s+64u\b", text)


def test_pt_registry_c89_compile_and_runtime(tmp_path):
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not cc or not sys.platform.startswith("linux"):
        pytest.skip("needs a C compiler on Linux")
    limit = _lt2_kernels_most()
    stubs = tmp_path / "stubs"
    stubs.mkdir()
    (stubs / "xgpu_vulkan_lt2.h").write_text(
        """
        #ifndef STUB_LT2_H
        #define STUB_LT2_H
        #include <stdint.h>
        struct xgpu_vulkan_capabilities { int ray_tracing_position_fetch; };
        void xgpu_vulkan_capabilities(struct xgpu_vulkan_capabilities *caps);
        void xgpu_vulkan_lt2_kernel_prepare(const char *kernel);
        #endif
        """,
        encoding="utf-8",
    )
    (stubs / "host.h").write_text(
        """
        #ifndef STUB_HOST_H
        #define STUB_HOST_H
        #define HOST_LOG_WARN 1
        void host_logf(int level, const char *fmt, ...);
        #endif
        """,
        encoding="utf-8",
    )
    harness = tmp_path / "test_reg.c"
    harness.write_text(
        f"""
        #include <assert.h>
        #include <stdarg.h>
        #include <stdio.h>
        #include <string.h>
        #include "xgpu_vulkan_lt2.h"
        #include "host.h"
        #include "pt_slots.h"
        #include "pt_registry.h"

        static char prepared[512][128];
        static int prepared_count;
        static int warn_count;

        void xgpu_vulkan_capabilities(struct xgpu_vulkan_capabilities *caps)
        {{
            caps->ray_tracing_position_fetch = 1;
        }}

        void host_logf(int level, const char *fmt, ...)
        {{
            (void)level;
            (void)fmt;
            warn_count++;
        }}

        void xgpu_vulkan_lt2_kernel_prepare(const char *kernel)
        {{
            int i;
            for (i = 0; i < prepared_count; i++)
                if (!strcmp(prepared[i], kernel))
                    return;
            assert(prepared_count < 512);
            snprintf(prepared[prepared_count++], 128, "%s", kernel);
        }}

        static int has_key(const char *k)
        {{
            int i;
            for (i = 0; i < prepared_count; i++)
                if (!strcmp(prepared[i], k))
                    return 1;
            return 0;
        }}

        int main(int argc, char **argv)
        {{
            char buf[128];
            const char *k;
            const char *mode = argc > 1 ? argv[1] : "default";

            if (!strcmp(mode, "live_pt_default"))
            {{
                prepared_count = 0;
                pt_registry_prepare(1, 1, 1, 1, 1, 0, 1, 1, 1, 1);
                assert(!has_key("lt2_final.comp"));
                assert(!has_key("lt2_scale_down.comp"));
                assert(!has_key("lt2_scale_snap.comp"));
                assert(!has_key("lt2_pt_lamp_grid.comp"));
                return 0;
            }}
            if (!strcmp(mode, "live_pt_lamp_bvh_off"))
            {{
                prepared_count = 0;
                pt_registry_prepare(1, 1, 1, 1, 1, 0, 1, 1, 1, 1);
                assert(has_key("lt2_pt_lamp_grid.comp"));
                assert(!has_key("lt2_scale_down.comp"));
                assert(!has_key("lt2_scale_snap.comp"));
                return 0;
            }}
            if (!strcmp(mode, "live_pt_scale2"))
            {{
                prepared_count = 0;
                pt_registry_prepare(1, 1, 1, 1, 1, 0, 1, 1, 1, 1);
                assert(!has_key("lt2_pt_lamp_grid.comp"));
                assert(has_key("lt2_scale_down.comp"));
                assert(has_key("lt2_scale_snap.comp"));
                return 0;
            }}

            /* Wave32 checks */
            assert(pt_kernel_wants_wave32("lt2_pt_wf_di_unified.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_volume_sun.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_pt_wf_half_resolve.comp") == 0);
            assert(pt_kernel_wants_wave32("lt2_pt_resolve_quad.comp") == 0);

            /* Key formatting + debug warning on un-prepared spec */
            warn_count = 0;
            k = pt_kernel_key(PT_K_WF_DI_UNIFIED, 0x2u, buf, sizeof(buf));
            assert(!strcmp(k, "lt2_pt_wf_di_unified.comp@2"));
            assert(warn_count == 0);

            k = pt_kernel_key(PT_K_WF_DI_UNIFIED, 0x7fu, buf, sizeof(buf));
            assert(!strcmp(k, "lt2_pt_wf_di_unified.comp@7f"));
            assert(warn_count == 1);

            /* Retired PT_K_WF_DI_FUSED returns NULL without shifting subsequent IDs */
            assert(pt_kernel_desc_get(PT_K_WF_DI_FUSED) == NULL);
            assert(pt_kernel_desc_get(PT_K_LAMP_GRID) != NULL);
            assert(pt_kernel_desc_get(PT_K_LAMP_GRID)->id == PT_K_LAMP_GRID);
            assert(pt_kernel_desc_get(PT_K_SCALE_SNAP) != NULL);
            assert(pt_kernel_desc_get(PT_K_SCALE_SNAP)->id == PT_K_SCALE_SNAP);
            assert(pt_kernel_wants_wave32("lt2_pt_wf_di_fused.comp") == 0);

            /* Non-RR + RR worst-case union stays well below LT2_KERNELS_MOST */
            prepared_count = 0;
            pt_registry_prepare(1, 1, 0, 1, 1, 0, 1, 1, 0, 0);
            pt_registry_prepare(1, 1, 1, 1, 1, 0, 1, 1, 0, 0);
            assert(prepared_count > 60);
            assert(prepared_count < {limit});

            /* Key fixes verified present and dead legacy fused DI absent */
            assert(!has_key("lt2_pt_wf_di_fused.comp@32"));
            assert(!has_key("lt2_pt_wf_di_fused.comp@3b"));
            assert(has_key("lt2_pt_wf_di_unified.comp@0"));
            assert(has_key("lt2_pt_wf_di_unified.comp@1"));
            assert(has_key("lt2_pt_wf_di_unified.comp@c"));
            assert(has_key("lt2_pt_wf_di_unified.comp@d"));
            assert(has_key("lt2_pt_wf_di_shade_unified_decoupled.comp@0"));
            assert(has_key("lt2_pt_wf_di_shade_unified_decoupled.comp@1b"));
            assert(has_key("lt2_pt_wf_di_fused_decoupled.comp@32"));
            assert(has_key("lt2_pt_wf_di_fused_decoupled.comp@72"));
            assert(has_key("lt2_pt_wf_di_fused_decoupled.comp@3b"));
            assert(has_key("lt2_pt_wf_di_fused_decoupled.comp@7b"));
            assert(has_key("lt2_pt_reblur_temporal.comp@0"));
            assert(has_key("lt2_pt_reblur_atrous.comp@0"));
            assert(has_key("lt2_pt_reblur_atrous.comp@1"));
            assert(has_key("lt2_pt_wf_shade_bsp.comp@0"));
            assert(has_key("lt2_pt_wf_shade_model.comp@1"));
            assert(has_key("lt2_pt_wf_resolve_rr.comp@0"));
            assert(has_key("lt2_pt_wf_compose_rr.comp"));
            assert(has_key("lt2_reflect_glass.comp@5"));
            assert(has_key("lt2_reflect_water.comp@7"));
            assert(has_key("lt2_reflect_water_trace.comp@7"));
            assert(has_key("lt2_reflect_cube_mean.comp"));
            assert(has_key("lt2_lights_air.comp@0"));
            assert(has_key("lt2_lights_air.comp@f"));
            assert(has_key("lt2_scale_down.comp"));
            assert(has_key("lt2_scale_snap.comp"));
            assert(!has_key("lt2_pt_lamp_grid.comp"));
            return 0;
        }}
        """,
        encoding="utf-8",
    )
    binary = tmp_path / "test_reg"
    subprocess.run(
        [
            cc,
            "-std=gnu89",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{stubs}",
            f"-I{PT_DIR}",
            str(PT_REGISTRY_C),
            str(harness),
            "-o",
            str(binary),
        ],
        check=True,
    )
    clean_env = {
        k: v
        for k, v in os.environ.items()
        if k not in ("HALO_LT2_SCALE", "HALO_PT_LAMP_BVH")
    }
    subprocess.run([str(binary)], env=clean_env, check=True)
    subprocess.run([str(binary), "live_pt_default"], env=clean_env, check=True)
    subprocess.run(
        [str(binary), "live_pt_lamp_bvh_off"],
        env={**clean_env, "HALO_PT_LAMP_BVH": "0"},
        check=True,
    )
    subprocess.run(
        [str(binary), "live_pt_scale2"],
        env={**clean_env, "HALO_LT2_SCALE": "2"},
        check=True,
    )
