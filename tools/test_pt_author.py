"""Asset-free contracts for the offline material workflow. No device required."""

import json
import subprocess
import tomllib

import pt_finishes
import pytest
import vulkan_lt_shaders


def test_finishes():
    rows = pt_finishes.records()
    assert list(rows) == sorted(rows)
    assert pt_finishes.OUT.read_text() == pt_finishes.compile_table(rows)
    cameras = json.loads((pt_finishes.ART.parent / "pt_cameras.json").read_text())
    for item in rows.values():
        scene, i = item["view"].split("/")
        assert 0 <= int(i) < len(cameras[scene])
        assert 0 <= item["roughness"] <= item["recess"] <= 1


def test_manual_and_rejection():
    db = {
        "version": 1,
        "materials": {"tag": {"family": "tile", "confidence": "high", "view": "m/0", "why": "floor"}},
        "manual": {},
    }
    defaults = {"tile": {"roughness": 0.3, "range": [0.1, 0.6], "f0": 0.04}}
    db["manual"]["tag"] = {"roughness": 0.4, "recess": 0.6}
    assert dict(pt_finishes.resolve(db, defaults))["tag"]["roughness"] == 0.4
    for invalid in ({"recess": 0.2}, {"roughness": 0.7}, {"roughnes": 0.3}):
        db["manual"]["tag"] = invalid
        with pytest.raises(ValueError):
            list(pt_finishes.resolve(db, defaults))
    db["manual"]["tag"] = {"status": "rejected"}
    assert not list(pt_finishes.resolve(db, defaults))


def test_schema_v2_validation_and_special_keys():
    families = {
        "unsc_paint": {
            "roughness": 0.45,
            "range": [0.25, 0.70],
            "f0": 0.04,
            "conductor": False,
            "arch_faction": "unsc",
            "arch_archetype": "metal_panel",
        },
        "high_f0_dielectric": {
            "roughness": 0.20,
            "range": [0.10, 0.50],
            "f0": 0.35,
            "conductor": False,
            "arch_faction": "none",
            "arch_archetype": "none",
        },
        "metal_soso": {
            "roughness": 0.35,
            "range": [0.20, 0.60],
            "f0": 0.55,
            "conductor": True,
            "arch_faction": "none",
            "arch_archetype": "none",
        },
    }
    db = {
        "version": 2,
        "materials": {
            "levels/a10/shaders/+ladder stair": {
                "kind": "senv",
                "family": "unsc_paint",
                "arch_faction": "unsc",
                "arch_archetype": "trim_strip",
                "channels": {"bump.rgb": "normal", "bump.a": "coverage"},
                "coat": 0.25,
                "view": "a10/1",
                "confidence": "high",
                "status": "validated",
                "why": "Literal + path key with coat and coverage bump.a",
            },
            "vehicles/scorpion/shaders/hull_double%": {
                "kind": "soso",
                "family": "metal_soso",
                "channels": {"multi.r": "unused"},
                "glow_light": 12.0,
                "view": "b30/0",
                "confidence": "medium",
                "status": "review",
                "why": "Literal % path key with soso unused multi.r",
            },
            "levels/b40/shaders/high_f0_enamel": {
                "kind": "senv",
                "family": "high_f0_dielectric",
                "view": "c40/0",
                "confidence": "high",
                "why": "Explicit conductor=false survives f0 >= 0.2",
            },
            "levels/a10/shaders/pending_item": {
                "kind": "senv",
                "family": "unsc_paint",
                "status": "pending",
                "view": "a10/0",
                "confidence": "low",
                "why": "Pending review",
            },
            "levels/a10/shaders/rejected_item": {
                "kind": "senv",
                "family": "unsc_paint",
                "status": "rejected",
                "view": "a10/0",
                "confidence": "low",
                "why": "Rejected trial",
            },
        },
        "manual": {},
    }

    rep = pt_finishes.summarize(db, families)
    assert rep["validated"] == ["levels/a10/shaders/+ladder stair"]
    assert set(rep["review"]) == {"vehicles/scorpion/shaders/hull_double%", "levels/b40/shaders/high_f0_enamel"}
    assert rep["pending"] == ["levels/a10/shaders/pending_item"]
    assert rep["rejected"] == ["levels/a10/shaders/rejected_item"]

    rows = dict(pt_finishes.resolve(db, families))
    ladder = rows["levels/a10/shaders/+ladder stair"]
    assert ladder["finish_flags"] & pt_finishes.PT_FINISH_F_HAS_CONDUCTOR
    assert not (ladder["finish_flags"] & pt_finishes.PT_FINISH_F_CONDUCTOR)
    assert ladder["finish_flags"] & pt_finishes.PT_FINISH_F_ARCH_SET
    assert ladder["arch_prof"] == ((2 << 5) | 2)
    assert ladder["finish_flags"] & pt_finishes.PT_FINISH_F_HAS_COAT
    assert ladder["ch_flags"] == (pt_finishes.PT_FINISH_CH_BUMP_RGB_NORMAL | pt_finishes.PT_FINISH_CH_IGNORE_BUMP_A_SPEC)
    assert ladder["glow_light"] is None

    hull = rows["vehicles/scorpion/shaders/hull_double%"]
    assert hull["finish_flags"] & pt_finishes.PT_FINISH_F_KIND_SOSO
    assert hull["finish_flags"] & pt_finishes.PT_FINISH_F_ARCH_BYPASS
    assert hull["finish_flags"] & pt_finishes.PT_FINISH_F_HAS_GLOW
    assert hull["glow_light"] == 12.0
    assert hull["ch_flags"] == pt_finishes.PT_FINISH_CH_IGNORE_MULTI_R_SPEC

    enamel = rows["levels/b40/shaders/high_f0_enamel"]
    assert enamel["f0"] >= 0.2
    assert (enamel["finish_flags"] & pt_finishes.PT_FINISH_F_HAS_CONDUCTOR) != 0
    assert (enamel["finish_flags"] & pt_finishes.PT_FINISH_F_CONDUCTOR) == 0

    # Invalid cases must raise ValueError
    base_entry = {
        "kind": "senv",
        "family": "unsc_paint",
        "view": "a10/0",
        "confidence": "high",
        "why": "check",
    }
    bad_cases = [
        {"kind": "sgla"},  # invalid kind
        {"arch_faction": "unsc"},  # half-pair missing archetype
        {"arch_faction": "unsc", "arch_archetype": "none"},  # half-pair none
        {"arch_faction": "none", "arch_archetype": "metal_panel"},  # half-pair none
        {"conductor": "yes"},  # non-bool conductor
        {"channels": {"multi.r": "specular"}},  # soso slot on senv
        {"channels": {"bump.a": "bogus"}},  # invalid role
        {"coat": 0.4, "transmission": 0.2},  # coat vs transmission word 31 conflict
        {"coat": 1.2},  # coat out of range
        {"delight_ao": 0.25},  # delight_ao rejected until a bake consumes it
        {"glow_light": -0.5},  # negative glow_light
    ]
    for patch in bad_cases:
        bad_db = {"version": 2, "materials": {"levels/a10/shaders/bad": base_entry | patch}, "manual": {}}
        with pytest.raises(ValueError):
            list(pt_finishes.resolve(bad_db, families))


def test_trial_preserves_best_match():
    settings = '["*"]\nglow_light=7\n["a/*"]\nglow_light=3\n["A/s"]\nemission_scale=2\n'
    rows = {key: {"roughness": 0.3, "f0": 0.5, "recess": 0.4} for key in ["a/s", "a/t", "b/w"]}
    trial = tomllib.loads(pt_finishes.trial_table(rows, settings))
    assert trial["a/s"] == {"emission_scale": 2, "roughness": 0.3, "reflectance": 0.5, "pt_recess": 0.4}
    assert trial["a/t"]["glow_light"] == 3 and trial["b/w"]["glow_light"] == 7
    assert "pt_recess" not in pt_finishes.trial_table(rows, settings, True)


def test_host_overlay_matches_trial(tmp_path):
    # Use the host parser, glob matcher, finish overlay, and canonical PbrMaterial baker directly.
    folder = pt_finishes.OUT.parent
    src_inc = folder.parent / "src"
    code = (folder / "xgpu_vulkan_lt2_materials.c").read_text()
    start = code.index("#define XGPU_VULKAN_LT2_OBJECT_GLOW_LIGHT")
    # Isolate the host table and canonical PbrMaterial baker from the Vulkan cubemap and buffer helpers.
    gpu = code.index("static float materials_smoothstep(")
    pbr_start = code.index("static uint16_t pbr_f32_to_f16(")
    sync_start = code.index("static void materials_sync_pbr(")
    finish = code.index("static void materials_finish(")
    end = code.index("void xgpu_vulkan_lt2_materials_names(")
    trial = tmp_path / "trial.toml"
    trial.write_text(pt_finishes.trial_table(pt_finishes.records(), pt_finishes.lt2_materials.TABLE.read_text()))
    source = tmp_path / "check.c"
    source.write_text(
        """
#include <assert.h>
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xgpu_stream.h"
#include "xgpu_pbr_material_abi.h"
#include "xgpu_vulkan_scenery.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "rt_handoff_manifest.h"
#include "xgpu_vulkan_lt2_materials_table.inc"
static int xgpu_vulkan_rt_material_eval_pbr(uint32_t material, uint32_t *bits, uint32_t *cube, float *perp_a, float *para_a)
{
    (void)material; (void)bits; (void)cube; (void)perp_a; (void)para_a;
    return 0;
}
const struct rt_handoff_material_record *rt_handoff_find_material_variant(const char *shader_tag, uint32_t variant_mask)
{
    (void)shader_tag; (void)variant_mask;
    return NULL;
}
int xgpu_vulkan_scenery_classify_arch_shader(const char *shader_path, uint32_t eval_bits,
    float spec_bright, int has_normal, uint32_t *out_arch_prof)
{
    (void)shader_path; (void)eval_bits; (void)spec_bright; (void)has_normal;
    if (out_arch_prof) *out_arch_prof = 0u;
    return 0;
}
#define xgpu_vulkan_pt_on() 1
#define HOST_LOG_WARN 1
#define HOST_LOG_INFO 2
static void host_logf(int level, const char *format, ...) { (void)level; (void)format; }
"""
        + code[start:gpu] + code[pbr_start:sync_start] + code[finish:end]
        + """
int main(void) {
    static struct {
        const char *name;
        unsigned f, r, recess, coat, flags, arch_prof, ch_flags;
        float glow_light;
    } cases[] = {
#include "xgpu_vulkan_pt_finishes.inc"
    };
    struct materials_curated w = {0}, t = {0};
    float glow = 48.0f;
    materials_read();
    materials_finish("unknown", &w, &glow);
    assert(w.set == 0 && glow == 48.0f);
    t.set = MATERIALS_SPECULAR_TINT;
    t.spec_tint_rgba8 = 0xFF112233u;
    materials_finish("levels/b30/shaders/metal plate floor", &t, &glow);
    assert(t.set == (MATERIALS_SPECULAR_TINT | 17u));
    assert(glow == 48.0f);
    /* Verify Schema v2 channel roles & explicit conductor=false / arch bypass on host bake */
    if (materials.finish_mode == 2) {
        /* Keep the synthetic bake state outside the subsequent finish table sweep. */
        enum { first_fixture = sizeof(cases) / sizeof(*cases) };
        _Static_assert(first_fixture + 9u <= MATERIALS_MOST, "no room for fixture slots");
        uint32_t idx_alpha = first_fixture, idx_floor = first_fixture + 1u, idx_diel = first_fixture + 2u,
            idx_hero = first_fixture + 3u, idx_fol = first_fixture + 4u,
            idx_brass = first_fixture + 5u, idx_hull = first_fixture + 6u,
            idx_soot = first_fixture + 7u, idx_primer = first_fixture + 8u;
        const struct xgpu_pbr_material *pm;
        /* 1. levels/a10/shaders/alpha test: cutout intact, bump.a ignored for specular */
        materials.names[idx_alpha] = strdup("levels/a10/shaders/alpha test");
        materials.pbr_eval[idx_alpha].mat_kind = 3u;
        materials.pbr_eval[idx_alpha].mat_flags = XGPU_WORLD_RT_MATERIAL_ALPHA_TESTED;
        materials.pbr_eval[idx_alpha].eval_class_bits = XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT |
            XGPU_WORLD_RT_EVAL_BIT_ALPHA_TESTED | XGPU_WORLD_RT_EVAL_BIT_BUMP_IS_SPECULAR_MASK;
        materials.pbr_eval_mask[idx_alpha] = 3u;
        assert(materials_match(idx_alpha));
        pm = &materials.pbr[idx_alpha];
        assert((pm->flags & PBR_MAT_ALPHA_TESTED) != 0u);
        assert((pm->flags & PBR_MAT_BUMP_IS_SPEC_MASK) == 0u);
        assert((pm->flags & PBR_MAT_IS_CONDUCTOR) == 0u);
        assert(((pm->plasma_on_rgba8 >> 24u) & PBR_CHAN_IGNORE_BUMP_A_SPEC) != 0u);
        /* 2. levels/b30/shaders/metal plate floor: positive bump.a specular mask */
        materials.names[idx_floor] = strdup("levels/b30/shaders/metal plate floor");
        materials.pbr_eval[idx_floor].mat_kind = 3u;
        materials.pbr_eval[idx_floor].eval_class_bits = XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT;
        materials.pbr_eval_mask[idx_floor] = 3u;
        assert(materials_match(idx_floor));
        pm = &materials.pbr[idx_floor];
        assert((pm->flags & PBR_MAT_IS_CONDUCTOR) != 0u);
        assert(((pm->plasma_on_rgba8 >> 24u) & PBR_CHAN_IGNORE_BUMP_A_SPEC) == 0u);
        /* 3. Explicit conductor=false survives f0 >= 0.2 */
        memset(&materials.curated[idx_diel], 0, sizeof(materials.curated[idx_diel]));
        materials.names[idx_diel] = strdup("levels/test/high_f0_dielectric");
        materials.curated[idx_diel].set = (1u << 0u) | (1u << 4u);
        materials.curated[idx_diel].values[0] = 0.25f;
        materials.curated[idx_diel].values[4] = 0.35f;
        materials.curated[idx_diel].finish_flags = PT_FINISH_F_HAS_CONDUCTOR | PT_FINISH_F_ARCH_BYPASS | PT_FINISH_F_HAS_COAT;
        materials.curated[idx_diel].finish_coat = 0.30f;
        materials.pbr_eval[idx_diel].mat_kind = 3u;
        materials.pbr_eval[idx_diel].eval_class_bits = XGPU_WORLD_RT_EVAL_CLASS_ENVIRONMENT;
        materials.pbr_eval_mask[idx_diel] = 3u;
        materials_bake_canonical_pbr_one(idx_diel);
        pm = &materials.pbr[idx_diel];
        assert((pm->flags & PBR_MAT_IS_CONDUCTOR) == 0u);
        assert(((pm->header >> PBR_HDR_ASTRA_FAM_SHIFT) & PBR_HDR_ASTRA_FAM_MASK) == 0u);
        assert(((pm->plasma_on_rgba8 >> 24u) & PBR_CHAN_HAS_COAT) != 0u);
        /* 4. Hero scenery family is preserved over generic finish arch classification */
        materials.names[idx_hero] = strdup("levels/a10/shaders/panel generic");
        materials.scenery_family[idx_hero] = XGPU_SCENERY_FAMILY_HUMAN;
        materials.scenery_profile[idx_hero] = 2u;
        materials.pbr_eval[idx_hero].mat_kind = 4u;
        materials.pbr_eval[idx_hero].eval_class_bits = XGPU_WORLD_RT_EVAL_CLASS_MODEL;
        materials.pbr_eval_mask[idx_hero] = 3u;
        assert(materials_match(idx_hero));
        pm = &materials.pbr[idx_hero];
        assert(((pm->header >> PBR_HDR_ASTRA_FAM_SHIFT) & PBR_HDR_ASTRA_FAM_MASK) == XGPU_SCENERY_FAMILY_HUMAN);
        assert(((pm->header >> PBR_HDR_ASTRA_PROF_SHIFT) & PBR_HDR_ASTRA_PROF_MASK) == 2u);
        /* 5. Foliage transmission wins over coat in w[31] (no conflict) */
        memset(&materials.curated[idx_fol], 0, sizeof(materials.curated[idx_fol]));
        materials.names[idx_fol] = strdup("scenery/trees/shaders/leaf_frond");
        materials.scenery_family[idx_fol] = XGPU_SCENERY_FAMILY_FLORA_LEAF;
        materials.curated[idx_fol].set = (1u << 0u) | (1u << 4u);
        materials.curated[idx_fol].values[0] = 0.50f;
        materials.curated[idx_fol].values[4] = 0.04f;
        materials.curated[idx_fol].finish_flags = PT_FINISH_F_HAS_COAT;
        materials.curated[idx_fol].finish_coat = 0.50f;
        materials.pbr_eval[idx_fol].mat_kind = 4u;
        materials.pbr_eval[idx_fol].mat_flags = XGPU_WORLD_RT_MATERIAL_ALPHA_TESTED | XGPU_WORLD_RT_MATERIAL_TWO_SIDED;
        materials.pbr_eval[idx_fol].eval_class_bits = XGPU_WORLD_RT_EVAL_CLASS_MODEL;
        materials.pbr_eval_mask[idx_fol] = 3u;
        materials_bake_canonical_pbr_one(idx_fol);
        pm = &materials.pbr[idx_fol];
        assert((pm->flags & PBR_MAT_FOLIAGE) != 0u);
        assert(((pm->plasma_on_rgba8 >> 24u) & PBR_CHAN_HAS_COAT) == 0u);
        /* 6. 3D ejected bullet & shotgun casings bake into zero-fetch PBR_DOMAIN_CLUTTER */
        materials.names[idx_brass] = strdup("effects\\\\particles\\\\solid\\\\casing h ar bullet");
        materials.pbr_eval[idx_brass].mat_kind = 4u;
        materials.pbr_eval[idx_brass].detail_scale = 1.0f;
        materials.pbr_eval_mask[idx_brass] = XGPU_PBR_EVAL_HAS_MATERIAL;
        materials_bake_canonical_pbr_one(idx_brass);
        pm = &materials.pbr[idx_brass];
        assert(((pm->header >> PBR_HDR_DOMAIN_SHIFT) & PBR_HDR_DOMAIN_MASK) == PBR_DOMAIN_CLUTTER);
        assert((pm->flags & (PBR_MAT_VALID | PBR_MAT_IS_CONDUCTOR | PBR_MAT_HAS_SPECULAR)) ==
            (PBR_MAT_VALID | PBR_MAT_IS_CONDUCTOR | PBR_MAT_HAS_SPECULAR));
        assert((pm->flags & (PBR_MAT_HAS_CURATED_REFL | PBR_MAT_HAS_CURATED_ROUGH)) == 0u);
        assert(pm->base_tint_rg == 0u);
        assert(pm->f0_perp_rg == pbr_pack_f16x2(0.91f, 0.76f));

        materials.names[idx_hull] = strdup("effects\\\\particles\\\\solid\\\\casing h shotgun");
        materials.pbr_eval[idx_hull].mat_kind = 4u;
        materials.pbr_eval[idx_hull].detail_scale = 2.0f;
        materials.pbr_eval_mask[idx_hull] = XGPU_PBR_EVAL_HAS_MATERIAL;
        materials_bake_canonical_pbr_one(idx_hull);
        pm = &materials.pbr[idx_hull];
        assert(((pm->header >> PBR_HDR_DOMAIN_SHIFT) & PBR_HDR_DOMAIN_MASK) == PBR_DOMAIN_CLUTTER);
        assert((pm->flags & PBR_MAT_IS_CONDUCTOR) == 0u);
        assert(pm->base_tint_rg == pbr_pack_f16x2(0.36f, 0.016f));

        materials.names[idx_soot] = strdup("effects\\\\particles\\\\solid\\\\casing h pistol");
        materials.pbr_eval[idx_soot].mat_kind = 4u;
        materials.pbr_eval[idx_soot].detail_scale = 3.0f;
        materials.pbr_eval_mask[idx_soot] = XGPU_PBR_EVAL_HAS_MATERIAL;
        materials_bake_canonical_pbr_one(idx_soot);
        pm = &materials.pbr[idx_soot];
        assert(((pm->header >> PBR_HDR_DOMAIN_SHIFT) & PBR_HDR_DOMAIN_MASK) == PBR_DOMAIN_CLUTTER);
        assert((pm->flags & PBR_MAT_IS_CONDUCTOR) == 0u);
        assert(pm->f0_perp_b_rough == pbr_pack_f16x2(0.030f, 0.78f));

        materials.names[idx_primer] = strdup("vehicles\\\\warthog\\\\warthog gun casing par");
        materials.pbr_eval[idx_primer].mat_kind = 4u;
        materials.pbr_eval[idx_primer].detail_scale = 4.0f;
        materials.pbr_eval_mask[idx_primer] = XGPU_PBR_EVAL_HAS_MATERIAL;
        materials_bake_canonical_pbr_one(idx_primer);
        pm = &materials.pbr[idx_primer];
        assert(((pm->header >> PBR_HDR_DOMAIN_SHIFT) & PBR_HDR_DOMAIN_MASK) == PBR_DOMAIN_CLUTTER);
        assert((pm->flags & PBR_MAT_IS_CONDUCTOR) != 0u);
        assert(pm->f0_perp_rg == pbr_pack_f16x2(0.68f, 0.67f));
    }
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        const struct xgpu_pbr_material *pm;
        materials.names[i] = strdup(cases[i].name);
        assert(materials_match(i));
        pm = &materials.pbr[i];
        assert((pm->flags & (PBR_MAT_HAS_CURATED_ROUGH | PBR_MAT_HAS_CURATED_REFL)) ==
            (PBR_MAT_HAS_CURATED_ROUGH | PBR_MAT_HAS_CURATED_REFL));
        printf("%s %08x %08x %08x %08x %08x %08x %08x %f\\n",
            cases[i].name, pm->flags, pm->curated_rr, pm->spec_tint_rgba8,
            pm->emit_rad_b_scale, pm->coat_bump_scale, pm->relief_pom_bump,
            pm->relief_ao_cutoff, materials.glow_light[i]);
    }
    return 0;
}
"""
    )
    binary = tmp_path / "check"
    subprocess.run(["cc", "-I", folder, "-I", src_inc, source, "-lm", "-o", binary], check=True)

    def run(**env):
        return subprocess.check_output([binary], env=env)

    assert run(HALO_PT_MATERIAL_MODE="1") != run(HALO_PT_MATERIAL_MODE="2")
    assert run(HALO_PT_MATERIAL_MODE="2") == run(HALO_LT2_MATERIALS=str(trial))


def test_host_binary_search_special_keys(tmp_path):
    """Verify literal '+' and '%' shader paths compile and resolve via C binary search."""
    families = {
        "unsc_paint": {
            "roughness": 0.45,
            "range": [0.25, 0.70],
            "f0": 0.04,
            "conductor": False,
            "arch_faction": "unsc",
            "arch_archetype": "trim_strip",
        },
        "metal_soso": {
            "roughness": 0.35,
            "range": [0.20, 0.60],
            "f0": 0.55,
            "conductor": True,
            "arch_faction": "none",
            "arch_archetype": "none",
        },
    }
    db = {
        "version": 2,
        "materials": {
            "levels/a10/shaders/+ladder stair": {
                "kind": "senv",
                "family": "unsc_paint",
                "view": "a10/1",
                "confidence": "high",
                "why": "plus key lookup",
            },
            "vehicles/scorpion/shaders/hull_double%": {
                "kind": "soso",
                "family": "metal_soso",
                "view": "b30/0",
                "confidence": "high",
                "why": "percent key lookup",
            },
        },
        "manual": {},
    }
    rows = dict(pt_finishes.resolve(db, families))
    inc = tmp_path / "special_finishes.inc"
    inc.write_text(pt_finishes.compile_table(rows))
    source = tmp_path / "lookup.c"
    source.write_text(
        """
#include <assert.h>
#include <stdint.h>
#include <string.h>
struct row {
    const char *path;
    uint16_t f0;
    uint8_t polished, recess, coat, flags, arch_prof, ch_flags;
    float glow_light;
};
static const struct row table[] = {
#include "special_finishes.inc"
};
static const struct row *find(const char *path) {
    int start = 0, end = (int)(sizeof(table) / sizeof(table[0]));
    while (start < end) {
        int mid = (start + end) / 2;
        int ord = strcmp(path, table[mid].path);
        if (ord < 0) end = mid;
        else if (ord > 0) start = mid + 1;
        else return &table[mid];
    }
    return NULL;
}
int main(void) {
    const struct row *a = find("levels/a10/shaders/+ladder stair");
    const struct row *b = find("vehicles/scorpion/shaders/hull_double%");
    assert(a != NULL && a->arch_prof == ((2u << 5u) | 2u));
    assert(b != NULL && (b->flags & (1u << 6u)) != 0u && (b->flags & (1u << 0u)) != 0u);
    assert(find("levels/a10/shaders/ladder stair") == NULL);
    return 0;
}
"""
    )
    binary = tmp_path / "lookup"
    subprocess.run(["cc", "-I", tmp_path, source, "-o", binary], check=True)
    subprocess.run([binary], check=True)


def test_shader_outputs_unique():
    kernels = vulkan_lt_shaders.KERNELS + vulkan_lt_shaders.LT2_KERNELS
    assert len({vulkan_lt_shaders.kernel_name(s, d) for _, s, d in kernels}) == len(kernels)


def test_texture_vectors():
    pytest.importorskip("numpy")
    pytest.importorskip("PIL")
    from pt_inventory import decode

    info = {"width": 1, "height": 1, "flags": 16}
    assert decode(info | {"pixels": bytes([0]), "format": 17})[0, 0].tolist() == [122, 25, 204, 255]
    assert decode(info | {"pixels": bytes([0, 248]), "format": 6})[0, 0].tolist() == [255, 0, 0, 255]


def test_comparison():
    np = pytest.importorskip("numpy")
    pytest.importorskip("PIL")
    from pt_review import check_pair, oct_normal

    a = {"env": {"HALO_PT_MATERIAL_MODE": "0", "HALO_RANDOM_SEED": "1"}, "plays": 4, "shaders": "a"}
    check_pair(a, a | {"env": a["env"] | {"HALO_PT_MATERIAL_MODE": "2"}})
    for delta in ({"plays": 5}, {"shaders": "b"}, {"env": a["env"] | {"HALO_RANDOM_SEED": "2"}}):
        with pytest.raises(ValueError):
            check_pair(a, a | delta)
    assert np.allclose(
        oct_normal(np.array([[0.0, 0.0], [1.0, 1.0], [1.0, 0.0]])), [[0, 0, 1], [0, 0, -1], [1, 0, 0]]
    )


def test_regression(tmp_path):
    pytest.importorskip("numpy")
    image = pytest.importorskip("PIL.Image")
    from pt_review import colour, regression

    a, b = tmp_path / "a", tmp_path / "b"
    for folder in (a, b):
        (folder / "pose").mkdir(parents=True)
        image.new("RGB", (2, 2), tuple(colour("floor"))).save(folder / "pose/shader.png")
        image.new("RGB", (2, 2)).save(folder / "pose/after.png")
    assert not regression("pose", a, b, ["floor"])
    changed = image.new("RGB", (2, 2))
    changed.putpixel((0, 0), (0, 4, 0))
    changed.save(b / "pose/after.png")
    assert regression("pose", a, b, ["floor"])[0]["pixels"] == 1
    changed.save(b / "pose/shader.png")
    with pytest.raises(ValueError, match="coverage"):
        regression("pose", a, b, ["floor"])
