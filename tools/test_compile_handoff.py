#!/usr/bin/env python3
"""Comprehensive standalone unit tests for Wave 20A:
  - tools/compile_handoff.py (schema validation, deterministic .h1h & C emission, --check, --dump)
  - port/linux/vulkan/rt_handoff_manifest.{h,c} (C11 ABI parity, CRC-32, binary loading,
    corrupt rejection, HALO_HANDOFF_DIR live override)
  - Integration with port/linux/vulkan/rt_mesh_refine.c (linked with -DRT_HANDOFF_LINKED=1)
"""

from __future__ import annotations

import copy
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
REF_HANDOFF_ROOT = Path("/home/paulhontz/dev/goath1/build/handoff")
sys.path.insert(0, str(ROOT / "tools"))

import compile_handoff as ch  # noqa: E402


C_HARNESS = r"""
#include "rt_handoff_manifest.h"
#include "rt_mesh_refine.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(const char *msg)
{
	fprintf(stderr, "FAIL: %s\n", msg);
	return 1;
}

static int approx(float a, float b, float eps)
{
	return fabsf(a - b) <= eps;
}

int main(int argc, char **argv)
{
	if (argc < 5)
		return fail("usage: harness <chief_r15.h1h> <custom_rich.h1h> <override_dir> <corrupt.h1h>");

	const char *chief_h1h   = argv[1];
	const char *custom_h1h  = argv[2];
	const char *override_dir = argv[3];
	const char *corrupt_h1h = argv[4];

	/* 1. Verify built-in compiled manifest table (29 built-in assets: Campaign+MP Chief + Pistol R42 + Sniper R9 + actors/vehicles/FP/scenery) */
	unsetenv("HALO_HANDOFF_DIR");
	rt_handoff_reload();
	if (rt_handoff_asset_count() != 29u)
		return fail("expected 29 built-in approved assets");

	/* Spot-check Ghost R7 dedicated routing + Wave 22A intentionally generic assets */
	const struct rt_handoff_asset_record *gen_ghost = rt_handoff_find_by_tag("vehicles/ghost/ghost");
	if (!gen_ghost || gen_ghost->recipe_kind != (uint32_t)RT_HANDOFF_RECIPE_GHOST_R7 ||
		(gen_ghost->flags & RT_HANDOFF_ASSET_ROUTE_DEDICATED) == 0u ||
		gen_ghost->lods[0].pn_subdiv_mode != 2u)
		return fail("built-in vehicle-ghost-r7 lookup mismatch");
	const struct rt_handoff_asset_record *gen_scorp = rt_handoff_find_by_tag("vehicles/scorpion/scorpion");
	if (!gen_scorp || gen_scorp->recipe_kind != (uint32_t)RT_RECIPE_GENERIC_BEVEL ||
		gen_scorp->lods[0].pn_subdiv_mode != 4u)
		return fail("built-in vehicle-scorpion-r4 lookup mismatch");
	const struct rt_handoff_asset_record *gen_rock = rt_handoff_find_by_tag("scenery/rocks/");
	if (!gen_rock || gen_rock->recipe_kind != (uint32_t)RT_RECIPE_GENERIC_RELIEF ||
		!approx(gen_rock->lods[0].max_error_wu, 0.014f, 1e-5f))
		return fail("built-in scenery-rock-r1 lookup mismatch");
	const struct rt_handoff_asset_record *gen_flora = rt_handoff_find_by_tag("scenery/trees/");
	if (!gen_flora || gen_flora->recipe_kind != (uint32_t)RT_RECIPE_GENERIC_PN ||
		strcmp(gen_flora->shader_prefix_alt, "scenery/plants/") != 0)
		return fail("built-in scenery-flora-r1 lookup mismatch");
	const struct rt_handoff_asset_record *gen_pick = rt_handoff_find_by_tag("powerups/");
	if (!gen_pick || gen_pick->recipe_kind != (uint32_t)RT_RECIPE_GENERIC_BEVEL)
		return fail("built-in scenery-pickups-r3 lookup mismatch");
	const struct rt_handoff_asset_record *gen_frag = rt_handoff_find_by_tag("weapons/frag grenade/frag grenade");
	if (!gen_frag || gen_frag->recipe_kind != (uint32_t)RT_RECIPE_GENERIC_PN)
		return fail("built-in weapon-frag-grenade-r2 lookup mismatch");

	/* Spot-check Wave 21B built-in FP viewmodels */
	const struct rt_handoff_asset_record *fp_ar = rt_handoff_find_by_tag("weapons/assault rifle/fp/fp");
	if (!fp_ar || fp_ar->recipe_kind != (uint32_t)RT_RECIPE_FP_ASSAULT_RIFLE ||
		fp_ar->category != RT_HANDOFF_CAT_WEAPON)
		return fail("built-in fp-assault-rifle lookup mismatch");
	const struct rt_handoff_asset_record *fp_hands = rt_handoff_find_by_recipe((uint32_t)RT_RECIPE_FP_CYBORG_HANDS);
	if (!fp_hands || strcmp(fp_hands->tag_path, "characters/cyborg/fp/fp") != 0 ||
		(fp_hands->flags & RT_HANDOFF_ASSET_REQUIRES_SKINNED) == 0u)
		return fail("built-in fp-cyborg-hands lookup mismatch");
	const struct rt_handoff_asset_record *fp_pr = rt_handoff_find_by_recipe((uint32_t)RT_RECIPE_FP_PLASMA_RIFLE);
	if (!fp_pr || fp_pr->lods[0].pn_subdiv_mode != 3u)
		return fail("built-in fp-plasma-rifle lookup mismatch");
	const struct rt_handoff_asset_record *fp_rl = rt_handoff_find_by_recipe((uint32_t)RT_RECIPE_FP_ROCKET_LAUNCHER);
	if (!fp_rl || fp_rl->lods[0].target_tris != 21180u)
		return fail("built-in fp-rocket-launcher lookup mismatch");

	const struct rt_handoff_asset_record *chief = rt_handoff_find_by_tag("CHARACTERS\\CYBORG\\CYBORG");
	if (!chief)
		return fail("built-in chief-r15 lookup failed (case/slash folding)");
	if (strcmp(chief->asset_id, "chief-r15") != 0)
		return fail("chief asset_id mismatch");
	if (chief->recipe_kind != (uint32_t)RT_RECIPE_CHIEF_R15)
		return fail("chief recipe_kind mismatch");
	if ((chief->flags & RT_HANDOFF_ASSET_CAMPAIGN_ONLY) == 0u)
		return fail("chief must be campaign_only");
	if (chief->lods[0].target_tris != 38232u || chief->lods[1].target_tris != 18184u ||
		chief->lods[2].target_tris != 7814u || chief->lods[3].target_tris != 1678u)
		return fail("chief built-in LOD triangle targets mismatch");
	if ((chief->lods[3].flags & RT_HANDOFF_LOD_ENABLED) != 0u ||
		(chief->lods[3].flags & RT_HANDOFF_LOD_TEST_ONLY) == 0u)
		return fail("chief Far LOD must default to test_only (disabled)");
	if (rt_mesh_refine_chief_far_lod_enabled() != 0)
		return fail("rt_mesh_refine_chief_far_lod_enabled must default to 0");

	/* Built-in Pelican R6 dynamic emitters (10 bay rects + 1 cockpit disk = 11) */
	const struct rt_handoff_asset_record *pelican = rt_handoff_find_by_recipe((uint32_t)RT_RECIPE_PELICAN);
	if (!pelican)
		return fail("built-in pelican_r6 lookup by recipe failed");
	uint32_t pel_emit_cnt = 0u;
	const struct rt_handoff_emitter_record *pel_emits = rt_handoff_asset_emitters(pelican, &pel_emit_cnt);
	if (!pel_emits || pel_emit_cnt != 11u)
		return fail("expected 11 built-in Pelican R6 emitters");
	if (pel_emits[0].shape != RT_HANDOFF_EMITTER_RECTANGLE ||
		!approx(pel_emits[0].half_length, 0.071f, 1e-5f) ||
		!approx(pel_emits[0].half_width, 0.042f, 1e-5f))
		return fail("Pelican bay strip pre-halved dimensions mismatch");
	if (pel_emits[10].shape != RT_HANDOFF_EMITTER_DISK ||
		!approx(pel_emits[10].radius, 0.12f, 1e-5f))
		return fail("Pelican cockpit disk emitter mismatch");

	/* Built-in Pilot R4 visor attachment & UV rects */
	const struct rt_handoff_asset_record *pilot = rt_handoff_find_by_tag("characters/pilot/pilot");
	if (!pilot)
		return fail("built-in pilot-r4 lookup failed");
	uint32_t att_cnt = 0u, uv_cnt = 0u;
	const struct rt_handoff_attachment_record *atts = rt_handoff_asset_attachments(pilot, &att_cnt);
	const struct rt_handoff_uv_rect_record *uvs = rt_handoff_asset_uv_rects(pilot, &uv_cnt);
	if (!atts || att_cnt != 1u || strcmp(atts[0].bone_name, "bip01 head") != 0 ||
		!approx(atts[0].ior, 1.51f, 1e-4f))
		return fail("Pilot R4 visor attachment mismatch");
	if (!uvs || uv_cnt != 10u)
		return fail("Pilot R4 UV rect count mismatch");

	/* Built-in Chief R15 material override (Campaign + MP active; Menu variant absent) */
	if (rt_handoff_find_material_variant("characters/cyborg/shaders/visor", RT_HANDOFF_VARIANT_MENU) != NULL)
		return fail("Chief visor override leaked into menu variant");
	const struct rt_handoff_material_record *cvisor =
		rt_handoff_find_material("CHARACTERS\\CYBORG\\SHADERS\\VISOR", 1);
	if (!cvisor || !approx(cvisor->roughness_min, 0.254f, 1e-4f) ||
		!approx(cvisor->f0_rgb[0], 0.76f, 1e-4f) ||
		!approx(cvisor->f0_rgb[1], 0.465f, 1e-4f) ||
		!approx(cvisor->f0_rgb[2], 0.062f, 1e-4f))
		return fail("Chief visor built-in material parameters mismatch");

	/* 2. Corrupt .h1h file MUST be rejected cleanly without breaking built-ins */
	if (rt_handoff_load_file(corrupt_h1h) >= 0)
		return fail("corrupt .h1h file was accepted");
	if (rt_handoff_asset_count() != 29u)
		return fail("corrupt load mutated active asset count");

	/* 3. Round-trip load of real compiled chief-r15/handoff.json (.h1h) */
	if (rt_handoff_load_file(chief_h1h) != 1)
		return fail("failed to load compiled real chief-r15.h1h");
	const struct rt_handoff_asset_record *chief_real = rt_handoff_find_by_tag("characters/cyborg/cyborg");
	if (!chief_real)
		return fail("chief-r15 missing after real .h1h load");
	if (chief_real->lods[0].target_tris != 38232u || chief_real->lods[1].target_tris != 18166u ||
		chief_real->lods[2].target_tris != 7810u || chief_real->lods[3].target_tris != 1664u)
		return fail("real chief-r15 LOD triangle counts mismatch");
	if (chief_real->bake.target_width != 2048u || chief_real->bake.study_width != 3072u)
		return fail("real chief-r15 bake resolution mismatch");
	if ((chief_real->lods[0].flags & RT_HANDOFF_LOD_HAS_UV_HASH) == 0u ||
		chief_real->lods[0].source_uv_sha256[0] != 0x04u ||
		chief_real->lods[0].source_uv_sha256[1] != 0x71u)
		return fail("real chief-r15 LOD0 UV SHA-256 mismatch");
	const struct rt_handoff_material_record *shell_zone =
		rt_handoff_find_material_zone("characters/cyborg/cyborg", "shell");
	if (!shell_zone || !approx(shell_zone->roughness_min, 0.363f, 1e-4f))
		return fail("real chief-r15 shell zone lookup failed");

	/* 4. Load rich custom .h1h (foliage transmission, skin SSS, capsule emitter, attachment) */
	if (rt_handoff_load_file(custom_h1h) != 1)
		return fail("failed to load custom_rich.h1h");
	if (rt_handoff_asset_count() != 30u)
		return fail("expected 30 active assets after adding new asset");
	const struct rt_handoff_material_record *leaf_mat =
		rt_handoff_find_material("scenery/trees/shaders/fern_leaf", 0);
	if (!leaf_mat || (leaf_mat->flags & RT_HANDOFF_MAT_FOLIAGE) == 0u ||
		!approx(leaf_mat->transmission_share, 0.24f, 1e-4f))
		return fail("custom foliage material transmission_share mismatch");
	const struct rt_handoff_material_record *skin_mat =
		rt_handoff_find_material("characters/custom_hero/shaders/face", 0);
	if (!skin_mat || (skin_mat->flags & RT_HANDOFF_MAT_HAS_SSS) == 0u ||
		!approx(skin_mat->sss_blend, 0.25f, 1e-4f) ||
		!approx(skin_mat->sss_diffusion_mm[0], 1.0f, 1e-4f) ||
		!approx(skin_mat->sss_diffusion_mm[1], 0.45f, 1e-4f) ||
		!approx(skin_mat->sss_diffusion_mm[2], 0.25f, 1e-4f))
		return fail("custom skin SSS parameters mismatch");
	const struct rt_handoff_asset_record *custom_asset = rt_handoff_find_by_id("custom-rich-r1");
	if (!custom_asset)
		return fail("custom-rich-r1 lookup by id failed");
	uint32_t cem_cnt = 0u;
	const struct rt_handoff_emitter_record *cems = rt_handoff_asset_emitters(custom_asset, &cem_cnt);
	if (!cems || cem_cnt != 1u || cems[0].shape != RT_HANDOFF_EMITTER_CAPSULE ||
		!approx(cems[0].half_length, 0.25f, 1e-5f) || !approx(cems[0].radius, 0.04f, 1e-5f))
		return fail("custom capsule emitter mismatch");

	/* 5. HALO_HANDOFF_DIR live override test (enables Chief Far LOD & overrides visor roughness!) */
	setenv("HALO_HANDOFF_DIR", override_dir, 1);
	unsetenv("HALO_ACTOR_CHIEF_FAR_LOD");
	rt_handoff_reload();
	if (rt_mesh_refine_chief_far_lod_enabled() != 1)
		return fail("HALO_HANDOFF_DIR override failed to enable Chief Far LOD in rt_mesh_refine");
	const struct rt_handoff_material_record *ov_visor =
		rt_handoff_find_material("characters/cyborg/shaders/visor", 1);
	if (!ov_visor || !approx(ov_visor->roughness_min, 0.125f, 1e-4f) ||
		!approx(ov_visor->f0_rgb[0], 0.91f, 1e-4f))
		return fail("HALO_HANDOFF_DIR failed to override Chief visor material");
	const struct rt_handoff_asset_record *ov_chief =
		rt_mesh_refine_handoff_for_recipe(RT_RECIPE_CHIEF_R15);
	if (!ov_chief || ov_chief->lods[0].target_tris != 41000u)
		return fail("rt_mesh_refine_handoff_for_recipe did not see HALO_HANDOFF_DIR override");

	rt_handoff_shutdown();
	printf("C_HARNESS_OK\n");
	return 0;
}
"""


def _make_rich_custom_spec() -> dict:
    return {
        "manifest": {
            "asset_id": "custom-rich-r1",
            "tag_path": "scenery/trees/custom_fern",
            "revision": "R1",
            "category": "scenery",
            "campaign_only": False,
            "recipe_kind": "none",
            "gates": {
                "materials": True,
                "bake_textures": True,
                "geometry_refinement": True,
                "transmissive_attachments": False,
                "dynamic_emitters": True,
                "lod_tiers": True,
            },
        },
        "uv": {
            "atlas_px": [512, 512],
            "priority": ["leaf", "stem"],
            "rectangles": {
                "leaf": [[0, 0, 256, 512]],
                "stem": [[256, 0, 512, 512]],
            },
        },
        "materials": {
            "bake": {
                "target_resolution": [1024, 1024],
                "channel_packing": "track4_std",
                "physical_detail_scale": 4.0,
                "toksvig_mips": True,
                "gutter_uv_bands": 8,
            },
            "overrides": {
                "scenery/trees/shaders/fern_leaf": {
                    "albedo_tint": [0.42, 0.68, 0.24],
                    "roughness": [0.42, 0.65],
                    "metalness": 0.0,
                    "F0": 0.04,
                    "foliage_species": "grass",
                    "two_sided": True,
                    "alpha_tested": True,
                },
                "characters/custom_hero/shaders/face": {
                    "roughness": 0.48,
                    "F0": 0.028,
                    "sss_blend": 0.25,
                    "sss_diffusion_mm": [1.0, 0.45, 0.25],
                },
            },
        },
        "geometry": {
            "essential": ["frond silhouette"],
            "lods": {
                "near": {"enabled": True, "target_tris": 2400, "max_error_wu": 0.002, "crease_angle_deg": 45.0},
                "mid": {"enabled": True, "target_tris": 1200, "max_error_wu": 0.005, "crease_angle_deg": 50.0},
                "crowd": {"enabled": True, "target_tris": 480, "max_error_wu": 0.012, "crease_angle_deg": 60.0},
            },
        },
        "dynamic_emitters": [
            {
                "shape": "capsule",
                "bone": "frame root",
                "center": [0.0, 0.0, 0.45],
                "long_axis": [0.0, 0.0, 2.0],
                "emission_normal": [1.0, 0.0, 0.0],
                "length": 0.50,
                "radius": 0.04,
                "hull_clearance": 0.01,
                "reach": 3.0,
                "inner_cone_cos": 0.5,
                "outer_cone_cos": 0.0,
                "power_rgb": [1.2, 0.8, 0.3],
            }
        ],
    }


def _make_chief_override_spec() -> dict:
    spec = copy.deepcopy({item[0]: item[1] for item in ch.builtin_handoff_specs()}["builtin:chief-r15"])
    spec.get("uv", {}).pop("membership", None)
    spec["geometry"]["lod_proposals"][0]["triangles"] = 41000
    spec["geometry"]["lod_proposals"][3]["role"] = "far"
    spec["geometry"]["lod_proposals"][3]["enabled"] = True
    spec["materials"]["overrides"]["characters/cyborg/shaders/visor"]["roughness"] = 0.125
    spec["materials"]["overrides"]["characters/cyborg/shaders/visor"]["F0_rgb"] = [0.91, 0.62, 0.10]
    return spec


def test_real_astra_handoffs() -> None:
    """Validate & compile real Astra handoff.json files (chief-r15, pilot-r4, sniper-r9)."""
    chief_json = REF_HANDOFF_ROOT / "chief-r15/handoff.json"
    assert chief_json.is_file(), f"Missing real chief-r15 handoff at {chief_json}"

    for rel in ("chief-r15/handoff.json", "pilot-r4/handoff.json", "sniper-r9/handoff.json"):
        p = REF_HANDOFF_ROOT / rel
        if not p.is_file():
            continue
        data = json.loads(p.read_text(encoding="utf-8"))
        bundle1 = ch.compile_bundle([(str(p), data)])
        bundle2 = ch.compile_bundle([(str(p), data)])
        bin1 = ch.serialize_h1h(bundle1)
        bin2 = ch.serialize_h1h(bundle2)
        assert bin1 == bin2, f"Non-deterministic .h1h output for {rel}"
        dump_text = ch.dump_h1h(bin1)
        assert "H1HM v2" in dump_text

    # Verify CLI --check succeeds on real chief-r15
    res = subprocess.run(
        [sys.executable, str(ROOT / "tools/compile_handoff.py"), str(chief_json), "--check"],
        capture_output=True,
        text=True,
        check=False,
    )
    assert res.returncode == 0, f"--check failed:\n{res.stderr}"
    assert "OK: 1 asset(s)" in res.stdout


def test_builtin_header_in_sync() -> None:
    """Verify committed port/linux/vulkan/rt_handoff_builtin.inc matches --emit-builtin byte-for-byte."""
    builtin_path = ROOT / "port/linux/vulkan/rt_handoff_builtin.inc"
    assert builtin_path.is_file(), "rt_handoff_builtin.inc missing"
    expected = ch.emit_c_header(ch.compile_bundle(ch.builtin_handoff_specs()))
    actual = builtin_path.read_text(encoding="utf-8")
    assert actual == expected, "rt_handoff_builtin.inc is out of sync with compile_handoff.py --emit-builtin"


def test_invalid_schema_rejection() -> None:
    """Ensure invalid schemas fail cleanly with clear diagnostic messages."""
    base = _make_rich_custom_spec()

    cases = []

    # Missing manifest
    d = copy.deepcopy(base)
    del d["manifest"]
    cases.append(("missing manifest", d))

    # Empty tag path
    d = copy.deepcopy(base)
    d["manifest"]["tag_path"] = ""
    cases.append(("empty tag_path", d))

    # Invalid category
    d = copy.deepcopy(base)
    d["manifest"]["category"] = "spaceship_invalid"
    cases.append(("invalid category", d))

    # Roughness > 1.0
    d = copy.deepcopy(base)
    d["materials"]["overrides"]["scenery/trees/shaders/fern_leaf"]["roughness"] = 1.5
    cases.append(("roughness > 1", d))

    # Inverted roughness range
    d = copy.deepcopy(base)
    d["materials"]["overrides"]["scenery/trees/shaders/fern_leaf"]["roughness"] = [0.8, 0.2]
    cases.append(("inverted roughness range", d))

    # Invalid foliage species
    d = copy.deepcopy(base)
    d["materials"]["overrides"]["scenery/trees/shaders/fern_leaf"]["foliage_species"] = "bamboo_invalid"
    cases.append(("invalid foliage species", d))

    # Negative SSS diffusion
    d = copy.deepcopy(base)
    d["materials"]["overrides"]["characters/custom_hero/shaders/face"]["sss_diffusion_mm"] = [1.0, -0.2, 0.25]
    cases.append(("negative sss_diffusion_mm", d))

    # Bad UV rect bounds (u0 >= u1)
    d = copy.deepcopy(base)
    d["uv"]["rectangles"]["leaf"] = [[300, 0, 200, 512]]
    cases.append(("invalid uv rect", d))

    # Invalid emitter shape
    d = copy.deepcopy(base)
    d["dynamic_emitters"][0]["shape"] = "pyramid"
    cases.append(("invalid emitter shape", d))

    # Zero capsule length
    d = copy.deepcopy(base)
    d["dynamic_emitters"][0]["length"] = 0.0
    cases.append(("zero capsule length", d))

    # Zero-length long_axis
    d = copy.deepcopy(base)
    d["dynamic_emitters"][0]["long_axis"] = [0.0, 0.0, 0.0]
    cases.append(("zero long_axis", d))

    # Inverted cone cosines (inner < outer)
    d = copy.deepcopy(base)
    d["dynamic_emitters"][0]["inner_cone_cos"] = 0.1
    d["dynamic_emitters"][0]["outer_cone_cos"] = 0.8
    cases.append(("inverted cone cosines", d))

    # Bad SHA-256 hex digest
    d = copy.deepcopy(base)
    d["geometry"]["lods"]["near"]["source_uv_hash"] = "not-a-sha256"
    cases.append(("bad source_uv_hash", d))

    for label, bad_dict in cases:
        raised = False
        try:
            ch.compile_bundle([(label, bad_dict)])
        except ch.HandoffValidationError as exc:
            raised = True
            assert len(exc.errors) >= 1
        assert raised, f"Expected HandoffValidationError for case: {label}"


def test_c11_roundtrip_and_live_override() -> None:
    """Compile C11 harness with rt_handoff_manifest.c + rt_mesh_refine.c and verify binary ABI & HALO_HANDOFF_DIR."""
    chief_json = REF_HANDOFF_ROOT / "chief-r15/handoff.json"
    assert chief_json.is_file(), f"Missing {chief_json}"

    with tempfile.TemporaryDirectory(prefix="test_handoff_") as td:
        td_path = Path(td)
        chief_h1h = td_path / "chief_r15.h1h"
        custom_h1h = td_path / "custom_rich.h1h"
        corrupt_h1h = td_path / "corrupt.h1h"
        ov_dir = td_path / "override_dir"
        ov_dir.mkdir()

        # 1. Compile real chief-r15.json via CLI --out-bin
        res = subprocess.run(
            [sys.executable, str(ROOT / "tools/compile_handoff.py"), str(chief_json), "--out-bin", str(chief_h1h)],
            capture_output=True,
            text=True,
            check=False,
        )
        assert res.returncode == 0, f"CLI compile chief-r15 failed:\n{res.stderr}"

        # Also test --dump CLI
        dump_res = subprocess.run(
            [sys.executable, str(ROOT / "tools/compile_handoff.py"), "--dump", str(chief_h1h)],
            capture_output=True,
            text=True,
            check=False,
        )
        assert dump_res.returncode == 0, f"--dump failed:\n{dump_res.stderr}"
        assert "chief-r15" in dump_res.stdout

        # 2. Write rich custom .h1h
        custom_bin = ch.serialize_h1h(ch.compile_bundle([("custom", _make_rich_custom_spec())]))
        custom_h1h.write_bytes(custom_bin)

        # 3. Write corrupt .h1h (flip 1 byte in payload -> CRC-32 mismatch!)
        corrupt_bytes = bytearray(custom_bin)
        corrupt_bytes[80] ^= 0x5A
        corrupt_h1h.write_bytes(bytes(corrupt_bytes))

        # 4. Write HALO_HANDOFF_DIR override .h1h for Chief R15
        ov_bin = ch.serialize_h1h(ch.compile_bundle([("override", _make_chief_override_spec())]))
        (ov_dir / "01_chief_override.h1h").write_bytes(ov_bin)

        # 5. Compile & run C11 harness with strict flags + _Static_assert ABI checks
        harness_c = td_path / "harness.c"
        harness_c.write_text(C_HARNESS, encoding="utf-8")
        exe = td_path / "harness"
        cc = os.environ.get("CC", "clang")
        cmd = [
            cc,
            "-std=gnu11",
            "-O2",
            "-ffp-contract=off",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-D_GNU_SOURCE",
            "-DRT_HANDOFF_LINKED=1",
            f"-I{ROOT / 'port/linux/vulkan'}",
            str(harness_c),
            str(ROOT / "port/linux/vulkan/rt_handoff_manifest.c"),
            str(ROOT / "port/linux/vulkan/rt_mesh_refine.c"),
            "-lm",
            "-o",
            str(exe),
        ]
        comp = subprocess.run(cmd, capture_output=True, text=True, check=False)
        assert comp.returncode == 0, f"C harness compile failed:\n{comp.stderr}"

        run = subprocess.run(
            [str(exe), str(chief_h1h), str(custom_h1h), str(ov_dir), str(corrupt_h1h)],
            capture_output=True,
            text=True,
            check=False,
        )
        assert run.returncode == 0, f"C harness failed (rc={run.returncode}):\n{run.stderr}\n{run.stdout}"
        assert "C_HARNESS_OK" in run.stdout


def main() -> int:
    tests = [
        test_real_astra_handoffs,
        test_builtin_header_in_sync,
        test_invalid_schema_rejection,
        test_c11_roundtrip_and_live_override,
    ]
    for fn in tests:
        fn()
        print(f"PASS: {fn.__name__}")
    print(f"ALL {len(tests)} HANDOFF COMPILER & RUNTIME TESTS PASSED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
