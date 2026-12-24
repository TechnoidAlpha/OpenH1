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
LT_DIR = ROOT / "port/linux/vulkan/lt"
PT_SLOTS_H = PT_DIR / "pt_slots.h"
PT_CONFIG_C = PT_DIR / "pt_config.c"
PT_REGISTRY_H = PT_DIR / "pt_registry.h"
PT_REGISTRY_C = PT_DIR / "pt_registry.c"
LT2_H = ROOT / "port/linux/vulkan/xgpu_vulkan_lt2.h"
LT2_C = ROOT / "port/linux/vulkan/xgpu_vulkan_lt2.c"
LT2_COMMON_GLSL = LT_DIR / "lt2_common.glsl"
LT2_SLOTS_SHARED_H = LT_DIR / "lt2_slots_shared.h"

EXPECTED_WAVE32 = {
    "lt2_pt_wf_di_unified.comp",
    "lt2_pt_hot_lamps_pack.comp",
    "lt2_pt_wf_di_shade_unified.comp",
    "lt2_pt_wf_di_shade_unified_decoupled.comp",
    "lt2_pt_wf_di_vis.comp",
    "lt2_pt_wf_bounce_raygen.comp",
    "lt2_pt_wf_di_fused_decoupled.comp",
    "lt2_pt_lamp_grid.comp",
    "lt2_pt_wf_sort_prefix.comp",
    "lt2_pt_wf_sort_scatter.comp",
    "lt2_pt_wf_combine.comp",
    "lt2_pt_wf_compose_rr.comp",
    "lt2_pt_wf_reuse.comp",
    "lt2_pt_wf_resolve_rr.comp",
    "lt2_pt_wf_half_resolve.comp",
    "lt2_pt_wf_half_vis.comp",
    "lt2_pt_sharc_resolve.comp",
    "lt2_pt.comp",
    "lt2_pt_resolve_quad.comp",
    "lt2_pt_resolve.comp",
    "lt2_pt_reblur_temporal.comp",
    "lt2_pt_reblur_atrous.comp",
    "lt2_pt_mean.comp",
    "lt2_pt_guides.comp",
    "lt2_reflect_cube_mean.comp",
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
    "lt2_reflect_glass_resolve.comp",
    "lt2_reflect_glass_anchor.comp",
    "lt2_reflect_water.comp",
    "lt2_reflect_water_trace.comp",
    "lt2_reflect_water_shade.comp",
    "lt2_reflect_water_shade_bsp.comp",
    "lt2_reflect_water_shade_model.comp",
    "lt2_pt_water_under.comp",
    "lt2_lights_air_mark.comp",
    "lt2_lights_air_carry.comp",
    "lt2_lights_air.comp",
    "lt2_volume_sun.comp",
    "lt2_final.comp",
    "lt2_scale_down.comp",
    "lt2_scale_snap.comp",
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


def _resolve_comp_source(base_name):
    for _, source, defines in vulkan_lt_shaders.LT2_KERNELS:
        if vulkan_lt_shaders.kernel_name(source, defines) == base_name:
            return LT_DIR / source
    candidate = LT_DIR / base_name
    assert candidate.exists(), f"Could not resolve GLSL source for {base_name!r}"
    return candidate


def _parse_local_size(glsl_path):
    text = glsl_path.read_text(encoding="utf-8")
    m = re.search(r"layout\s*\(([^)]*local_size[^)]*)\)", text)
    if not m:
        for inc in re.findall(r'#include\s+"([^"]+)"', text):
            inc_path = glsl_path.parent / inc
            if inc_path.exists():
                m = re.search(r"layout\s*\(([^)]*local_size[^)]*)\)", inc_path.read_text(encoding="utf-8"))
                if m:
                    break
    assert m, f"Missing layout(local_size_...) in {glsl_path.name}"
    body = m.group(1).replace("LT2_TILE", "16")
    dims = []
    for axis in ("local_size_x", "local_size_y", "local_size_z"):
        dm = re.search(rf"\b{axis}\s*=\s*(\d+)", body)
        dims.append(int(dm.group(1)) if dm else 1)
    return dims[0] * dims[1] * dims[2]


def _parse_wave64_denylist():
    text = PT_REGISTRY_C.read_text(encoding="utf-8")
    m = re.search(r"pt_wave64_denylist\[\]\s*=\s*\{(.*?)\};", text, re.S)
    assert m, "Could not locate pt_wave64_denylist in pt_registry.c"
    return set(re.findall(r'"([^"]+)"', m.group(1)))


def test_registry_wave32_coverage():
    reg_h = PT_REGISTRY_H.read_text(encoding="utf-8")
    reg_c = PT_REGISTRY_C.read_text(encoding="utf-8")
    assert re.search(r"#define\s+PT_KF_WAVE64\b", reg_h), "PT_KF_WAVE64 must be defined in pt_registry.h"
    assert not re.search(r"\bPT_KF_WAVE32\b", reg_h), "Legacy opt-in PT_KF_WAVE32 must be removed from pt_registry.h"
    assert not re.search(r"\bPT_KF_WAVE32\b", reg_c), "Legacy opt-in PT_KF_WAVE32 must be removed from pt_registry.c"

    denylist = _parse_wave64_denylist()
    assert "lt2_visbuf_classify.comp" in denylist

    entries = _parse_registry_entries()
    wave32_names = set()
    wave64_names = set(denylist)
    for entry in entries:
        base_name = entry["base_name"]
        assert base_name.endswith(".comp"), f"Unexpected non-compute stage in pt_kernel_table: {base_name!r}"
        if "PT_KF_WAVE64" in entry["flags"]:
            wave64_names.add(base_name)
        else:
            wave32_names.add(base_name)
            wg_size = _parse_local_size(_resolve_comp_source(base_name))
            assert wg_size > 0 and wg_size % 32 == 0 and wg_size <= 1024, (
                f"{base_name} defaults to Wave32 but workgroup size {wg_size} violates "
                "Vulkan requiredSubgroupSize=32 alignment (must be multiple of 32 and <= 1024)"
            )
    missing = EXPECTED_WAVE32 - wave32_names
    assert not missing, f"Expected Wave32-by-default (no PT_KF_WAVE64) on: {sorted(missing)}"

    # Wave 48C: Every .comp kernel in LT2_KERNELS defaults to Wave32 unless explicitly denylisted;
    # verify workgroup size % 32 == 0 and <= 1024 across ALL of them so no shader violates Vulkan spec.
    lt2_comp = {
        vulkan_lt_shaders.kernel_name(source, defines)
        for _, source, defines in vulkan_lt_shaders.LT2_KERNELS
        if source.endswith(".comp")
    }
    for comp_name in sorted(lt2_comp - wave64_names):
        wg_size = _parse_local_size(_resolve_comp_source(comp_name))
        assert wg_size > 0 and wg_size % 32 == 0 and wg_size <= 1024, (
            f"Unregistered {comp_name} defaults to Wave32 but workgroup size {wg_size} violates "
            "Vulkan requiredSubgroupSize=32 alignment"
        )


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
    shared_text = LT2_SLOTS_SHARED_H.read_text(encoding="utf-8")
    assert '#include "lt/lt2_slots_shared.h"' in lt2_h_text
    assert '#include "lt2_slots_shared.h"' in lt2_glsl_text
    m_img = re.search(r"#define\s+LT2_IMAGES\s+(\d+)", shared_text)
    m_buf = re.search(r"#define\s+LT2_BUFFERS\s+(\d+)", shared_text)
    assert m_img and m_buf
    lt2_images = int(m_img.group(1))
    lt2_buffers = int(m_buf.group(1))
    assert lt2_images == 116
    assert lt2_buffers == 29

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
    assert all(0 <= v < lt2_images for v in pt_imgs.values())
    assert len(pt_bufs) == 3
    assert set(pt_bufs.values()) == {21, 22, 23}
    assert all(0 <= v < lt2_buffers for v in pt_bufs.values())
    assert re.search(r"#define\s+WF_IMG_PRE_TRANSP\s+46\b", text)
    assert re.search(r"#define\s+PT_FLAG_DECAL_LIGHT\s+\(1u\s*<<\s*25u\)", text)
    assert re.search(r"#define\s+PT_FLAG_REGIR_VIS\s+\(1u\s*<<\s*26u\)", text)
    assert re.search(r"#define\s+PT_READ_FLAG_INTERLEAVED\s+64u\b", text)


def _write_c89_stubs(stubs):
    stubs.mkdir(exist_ok=True)
    (stubs / "xgpu_vulkan_lt2.h").write_text(
        """
        #ifndef STUB_LT2_H
        #define STUB_LT2_H
        #include <stdint.h>
        struct xgpu_vulkan_capabilities {
            int ray_tracing_position_fetch;
            int pt_recommended;
        };
        void xgpu_vulkan_capabilities(struct xgpu_vulkan_capabilities *caps);
        int xgpu_vulkan_prefer_wave32(void);
        void xgpu_vulkan_lt2_kernel_prepare(const char *kernel);
        #endif
        """,
        encoding="utf-8",
    )
    (stubs / "host.h").write_text(
        """
        #ifndef STUB_HOST_H
        #define STUB_HOST_H
        #define HOST_LOG_INFO 0
        #define HOST_LOG_WARN 1
        void host_logf(int level, const char *fmt, ...);
        #endif
        """,
        encoding="utf-8",
    )


def test_pt_registry_c89_compile_and_runtime(tmp_path):
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not cc or not sys.platform.startswith("linux"):
        pytest.skip("needs a C compiler on Linux")
    limit = _lt2_kernels_most()
    stubs = tmp_path / "stubs"
    _write_c89_stubs(stubs)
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
        static int g_prefer_wave32;

        unsigned xgpu_vulkan_lt_settings_generation(void)
        {{
            return 1u;
        }}

        int xgpu_vulkan_prefer_wave32(void)
        {{
            return g_prefer_wave32;
        }}

        void xgpu_vulkan_capabilities(struct xgpu_vulkan_capabilities *caps)
        {{
            caps->ray_tracing_position_fetch = 1;
            caps->pt_recommended = 1;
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
            int id;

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

            /* Wave32-by-default checks across all active registered compute kernels */
            for (id = 0; id < (int)PT_KERNEL_COUNT; id++)
            {{
                const struct pt_kernel_desc *desc = pt_kernel_desc_get((enum pt_kernel_id)id);
                if (desc)
                {{
                    int expect_w32 = (desc->flags & PT_KF_WAVE64) == 0u;
                    assert(pt_kernel_wants_wave32(desc->base_name) == expect_w32);
                }}
            }}
            assert(pt_kernel_wants_wave32("lt2_pt_wf_di_unified.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_volume_sun.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_pt_wf_half_resolve.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_pt_sharc_resolve.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_pt_wf_compose_rr.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_pt_resolve_quad.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_pt.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_reflect_water.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_lights_air_mark.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_lights_air_carry.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_final.comp") == 1);

            /* Unregistered .comp kernels default to Wave32 unless explicitly denylisted */
            assert(pt_kernel_wants_wave32("lt2_volume_grid.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_pt_bloom_up.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_pbr_blood.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_pt_volume.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_direct.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_tiles.comp") == 1);

            /* Explicit Wave64 denylist and non-compute stages must return 0 */
            assert(pt_kernel_wants_wave32("lt2_visbuf_classify.comp") == 0);
            assert(pt_kernel_wants_wave32("lt2_sky_clouds.comp") == 0);
            assert(pt_kernel_wants_wave32("lt2_pt_sun_flare.comp") == 0);
            assert(pt_kernel_wants_wave32("lt2_pt_bloom_down.comp") == 0);
            assert(pt_kernel_wants_wave32("lt2_sky_compose.comp") == 0);
            assert(pt_kernel_wants_wave32(NULL) == 0);
            assert(pt_kernel_wants_wave32("") == 0);
            assert(pt_kernel_wants_wave32(".comp") == 0);
            assert(pt_kernel_wants_wave32("lt2_pt_ser_bounce.rgen") == 0);
            assert(pt_kernel_wants_wave32("lt2_pt_ser_bsp.rchit") == 0);
            assert(pt_kernel_wants_wave32("lt2_pt_ser_miss.rmiss") == 0);
            assert(pt_kernel_wants_wave32("lt2_pt_ser_anyhit.rahit") == 0);
            assert(pt_kernel_wants_wave32("lt2_visbuf.vert") == 0);
            assert(pt_kernel_wants_wave32("compose_pt.frag") == 0);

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

            /* Non-RR + RR worst-case union stays well below LT2_KERNELS_MOST */
            g_prefer_wave32 = 0;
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
            assert(!has_key("lt2_pt_wf_resolve_rr.comp@0"));
            assert(has_key("lt2_pt_wf_compose_rr.comp"));
            assert(has_key("lt2_pt_wf_compose_rr.comp@40"));
            assert(has_key("lt2_reflect_glass.comp@5"));
            assert(has_key("lt2_reflect_water.comp@7"));
            assert(has_key("lt2_reflect_water_trace.comp@7"));
            assert(has_key("lt2_reflect_cube_mean.comp"));
            assert(has_key("lt2_lights_air.comp@0"));
            assert(has_key("lt2_lights_air.comp@f"));
            assert(has_key("lt2_scale_down.comp"));
            assert(has_key("lt2_scale_snap.comp"));
            assert(!has_key("lt2_pt_lamp_grid.comp"));

            /* RDNA Wave32 inline-DI-vis specialization path */
            g_prefer_wave32 = 1;
            prepared_count = 0;
            pt_registry_prepare(1, 1, 0, 1, 1, 0, 1, 1, 0, 0);
            assert(has_key("lt2_pt_wf_di_fused_decoupled.comp@6"));
            assert(has_key("lt2_pt_wf_di_fused_decoupled.comp@76"));
            assert(prepared_count < {limit});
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
            "-pthread",
            f"-I{stubs}",
            f"-I{PT_DIR}",
            str(PT_REGISTRY_C),
            str(PT_CONFIG_C),
            str(harness),
            "-o",
            str(binary),
        ],
        check=True,
    )
    clean_env = {
        k: v
        for k, v in os.environ.items()
        if not k.startswith(("HALO_PT_", "HALO_LT2_", "HALO_REBLUR_"))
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


def test_pt_registry_wave64_opt_out_and_stage_guard(tmp_path):
    """Verify PT_KF_WAVE64 opts a compute kernel out of Wave32 and non-.comp
    stages always return 0 even without PT_KF_WAVE64."""
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not cc or not sys.platform.startswith("linux"):
        pytest.skip("needs a C compiler on Linux")
    stubs = tmp_path / "stubs"
    _write_c89_stubs(stubs)

    patched_reg_c = tmp_path / "pt_registry_patched.c"
    src = PT_REGISTRY_C.read_text(encoding="utf-8")
    patched, n1 = re.subn(
        r"(PT_K_RESOLVE_QUAD,\s*\"lt2_pt_resolve_quad\.comp\",\s*)PT_KF_NONE",
        r"\1PT_KF_WAVE64",
        src,
        count=1,
    )
    assert n1 == 1, "Failed to patch PT_K_RESOLVE_QUAD to PT_KF_WAVE64"
    patched, n2 = re.subn(
        r"(PT_K_MEAN,\s*)\"lt2_pt_mean\.comp\"",
        r'\1"lt2_pt_mean.rgen"',
        patched,
        count=1,
    )
    assert n2 == 1, "Failed to patch PT_K_MEAN to non-.comp stage"
    patched_reg_c.write_text(patched, encoding="utf-8")

    harness = tmp_path / "test_w64.c"
    harness.write_text(
        """
        #include <assert.h>
        #include <stdarg.h>
        #include "xgpu_vulkan_lt2.h"
        #include "host.h"
        #include "pt_registry.h"

        unsigned xgpu_vulkan_lt_settings_generation(void) { return 1u; }
        int xgpu_vulkan_prefer_wave32(void) { return 1; }
        void xgpu_vulkan_capabilities(struct xgpu_vulkan_capabilities *caps)
        {
            caps->ray_tracing_position_fetch = 1;
            caps->pt_recommended = 1;
        }
        void host_logf(int level, const char *fmt, ...) { (void)level; (void)fmt; }
        void xgpu_vulkan_lt2_kernel_prepare(const char *kernel) { (void)kernel; }

        int main(void)
        {
            /* PT_KF_WAVE64 explicitly opts out of Wave32 */
            assert(pt_kernel_wants_wave32("lt2_pt_resolve_quad.comp") == 0);
            /* Non-.comp stage returns 0 even if registered with PT_KF_NONE */
            assert(pt_kernel_wants_wave32("lt2_pt_mean.rgen") == 0);
            /* Unmodified registered .comp kernels remain Wave32-by-default */
            assert(pt_kernel_wants_wave32("lt2_pt_sharc_resolve.comp") == 1);
            assert(pt_kernel_wants_wave32("lt2_pt_wf_half_resolve.comp") == 1);
            return 0;
        }
        """,
        encoding="utf-8",
    )
    binary = tmp_path / "test_w64"
    subprocess.run(
        [
            cc,
            "-std=gnu89",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-pthread",
            f"-I{stubs}",
            f"-I{PT_DIR}",
            str(patched_reg_c),
            str(PT_CONFIG_C),
            str(harness),
            "-o",
            str(binary),
        ],
        check=True,
    )
    subprocess.run([str(binary)], check=True)


def test_pt_light_now_contiguous_contract():
    """PT_IMG_LIGHT_NOW must stay contiguous ([0..W-1] diffuse, [W..2*W-1] specular)
    across pt_wavefront, pt_denoise, xgpu_vulkan_pt_resolve, and lt2_pt_reblur_atrous."""
    wf_src = (PT_DIR / "pt_wavefront.c").read_text(encoding="utf-8")
    denoise_src = (PT_DIR / "pt_denoise.c").read_text(encoding="utf-8")
    resolve_src = (PT_DIR.parent / "xgpu_vulkan_pt_resolve.c").read_text(encoding="utf-8")
    atrous_src = (PT_DIR.parent / "lt" / "lt2_pt_reblur_atrous.comp").read_text(encoding="utf-8")

    # pt_wavefront must never emit PT_READ_FLAG_INTERLEAVED or set wf_interleaved_this_frame = 1.
    assert "wf_interleaved_this_frame = 1" not in wf_src
    assert not re.search(r"wf\.read\[1\]\s*\|=.*PT_READ_FLAG_INTERLEAVED", wf_src)

    # Both ReBLUR and fallback resolve must keep interleaved_light = 0.
    assert re.search(r"\binterleaved_light\s*=\s*0\s*;", denoise_src)
    assert re.search(r"\binterleaved_light\s*=\s*0\s*;", resolve_src)
    assert not re.search(r"\binterleaved_light\s*=\s*\(", resolve_src)

    # ReBLUR SPEC_FINAL_COMPOSE writes diffuse (w_d) and, when not single-width fused compose
    # (Wave 74B: lt2_pt.spec_half_unwritten = 1), writes contiguous specular (w_s).
    final_idx = atrous_src.rfind("imageStore(lt2_float_out[PT_IMG_LIGHT_NOW], w_d")
    assert final_idx != -1
    final_tail = atrous_src[final_idx:]
    assert "imageStore(lt2_float_out[PT_IMG_LIGHT_NOW], w_s" in final_tail
