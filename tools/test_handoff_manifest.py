#!/usr/bin/env python3
"""Comprehensive H1HM v2 Binary Schema, Compiler & C11 Runtime Test Suite.

Validates:
  - H1HM v2 compilation of live Astra handoff bundles:
      build/handoff/pistol-r42/
      build/handoff/sniper-r9/
      build/handoff/chief-r15/
  - Lossless external geometry/atlas.json & retail.json ingestion
  - Known-point encode/decode round-trips for Pistol R42 (min_p/max_p across parts 0 & 1)
    and Sniper R9 (signed min_uv512/max_uv512 across parts 0 & 2 + zone-local decode)
  - 8-texel gutters, fixed Compact quality policy (NEVER stuffed into Mid),
    NO_GENERIC_BEVEL guard, explicit revisioned providers (pistol_r42/v42, sniper_r9/v9)
  - Actual protected face selection CRC-32 mismatch detection (even at identical face count)
  - (folded_model_tag, variant) coexistence for Campaign + Multiplayer Chief in BOTH
    registration orders without overwriting each other
  - 100% H1HM v1 backward compatibility
  - Clean rejection of: missing provider, mismatched fingerprint, stale/missing atlas.json,
    unknown version (version=99, version=0), corrupt CRC-32
  - Strict C11 runtime harness compiled directly against rt_handoff_manifest.c with
    clang -std=c11 -Wall -Wextra -Werror (0 warnings, 0 errors)
"""

from __future__ import annotations

import copy
import json
import math
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

WORK_ROOT = Path(__file__).resolve().parents[1]
REPO_ROOT = Path("/home/paulhontz/dev/goath1")
HANDOFF_ROOT = REPO_ROOT / "build" / "handoff"

sys.path.insert(0, str(WORK_ROOT / "tools"))
import compile_handoff as ch  # noqa: E402


def _assert_raises(exc_type, match_sub: str, fn, *args, **kwargs):
    try:
        fn(*args, **kwargs)
    except exc_type as exc:
        assert match_sub in str(exc), f"expected {match_sub!r} in error {str(exc)!r}"
        return
    raise AssertionError(f"expected {exc_type.__name__} matching {match_sub!r}, but no exception raised")


def _load_bundle_file(slug: str) -> tuple[Path, dict]:
    p = HANDOFF_ROOT / slug / "handoff.json"
    assert p.is_file(), f"missing live handoff bundle: {p}"
    return p, json.loads(p.read_text(encoding="utf-8"))


# ---------- 1. Built-In Table Parity & Coverage ----------


def test_builtin_inc_matches_emit_builtin_and_has_v2_assets():
    """Committed rt_handoff_builtin.inc matches --emit-builtin byte-for-byte with all v2 records."""
    builtin_path = WORK_ROOT / "port" / "linux" / "vulkan" / "rt_handoff_builtin.inc"
    assert builtin_path.is_file()

    bundle = ch.compile_bundle(ch.builtin_handoff_specs())
    expected = ch.emit_c_header(bundle)
    actual = builtin_path.read_text(encoding="utf-8")
    assert actual == expected, "rt_handoff_builtin.inc is out of sync with compile_handoff.py --emit-builtin"

    by_id = {a.asset_id: a for a in bundle.assets}
    assert len(bundle.assets) == 29

    # Campaign Chief R15 + Multiplayer Chief R15 coexist on identical tag_path
    assert "chief-r15" in by_id
    assert "chief-mp-r15" in by_id
    c_sp = by_id["chief-r15"]
    c_mp = by_id["chief-mp-r15"]
    assert c_sp.tag_path == "characters/cyborg/cyborg"
    assert c_mp.tag_path == "characters/cyborg/cyborg"
    assert c_sp.variant == ch.VARIANT_CAMPAIGN
    assert c_mp.variant == ch.VARIANT_MULTIPLAYER
    assert (c_sp.flags & ch.ASSET_CAMPAIGN_ONLY) != 0
    assert (c_mp.flags & ch.ASSET_CAMPAIGN_ONLY) == 0
    assert (c_mp.flags & ch.ASSET_MP_CHANGE_COLOR) != 0
    assert (c_sp.flags & ch.ASSET_NO_GENERIC_BEVEL) != 0
    assert (c_mp.flags & ch.ASSET_NO_GENERIC_BEVEL) != 0
    assert (c_sp.flags & ch.ASSET_PROVIDER_LAYOUT) != 0
    assert (c_mp.flags & ch.ASSET_PROVIDER_LAYOUT) != 0

    # Pistol R42 + Sniper R9 (revisioned providers, NO_GENERIC_BEVEL, Compact separate from Mid)
    p42 = by_id["pistol-r42"]
    assert p42.tag_path == "weapons/pistol/fp/fp"
    assert p42.variant == ch.VARIANT_FIRST_PERSON
    assert p42.recipe_kind == ch.RECIPE_KINDS["pistol_r42"] == 21
    assert p42.recipe_version == 42
    assert (p42.flags & ch.ASSET_NO_GENERIC_BEVEL) != 0
    assert p42.quality_policy == ch.QUALITY_FIXED_NEAR
    assert p42.lods[0].target_tris == 61484
    assert p42.lods[1].flags == 0 and p42.lods[1].target_tris == 0  # Mid MUST be empty!
    assert (p42.compact_tier.flags & ch.LOD_ENABLED) != 0 and p42.compact_tier.target_tris == 45432
    assert p42.atlas_gutter_px == 8
    assert p42.atlas_chart_count == 97
    assert p42.retail_part_count == 2
    assert p42.rigid_batch_count == 18
    assert p42.optic_count == 2

    s9 = by_id["sniper-r9"]
    assert s9.tag_path == "weapons/sniper rifle/fp/fp"
    assert s9.variant == ch.VARIANT_FIRST_PERSON
    assert s9.recipe_kind == ch.RECIPE_KINDS["sniper_r9"] == 22
    assert s9.recipe_version == 9
    assert (s9.flags & ch.ASSET_NO_GENERIC_BEVEL) != 0
    assert s9.quality_policy == ch.QUALITY_FIXED_NEAR
    assert s9.lods[0].target_tris == 49897
    assert s9.lods[1].flags == 0 and s9.lods[1].target_tris == 0  # Mid MUST be empty!
    assert (s9.compact_tier.flags & ch.LOD_ENABLED) != 0 and s9.compact_tier.target_tris == 36279
    assert s9.atlas_gutter_px == 8
    assert s9.atlas_chart_count == 36
    assert s9.retail_part_count == 2
    assert s9.rigid_batch_count == 12
    assert s9.optic_count == 3

    # Existing built-in assets remain intact
    for legacy_id in (
        "marine-armored-r6",
        "marine-field-r6",
        "crewman-r4",
        "pilot-r4",
        "jackal-r4",
        "warthog-r8",
        "pelican-r6",
        "fp-assault-rifle-r1",
        "fp-cyborg-hands-r1",
        "vehicle-ghost-r7",
        "scenery-rock-r1",
    ):
        assert legacy_id in by_id


# ---------- 2. Live Astra Bundle Compilation & --dump Verification ----------


def test_live_three_bundles_compile_and_dump():
    """Compile pistol-r42, sniper-r9, and chief-r15 into .h1h v2 and verify every section."""
    p_path, p_data = _load_bundle_file("pistol-r42")
    s_path, s_data = _load_bundle_file("sniper-r9")
    c_path, c_data = _load_bundle_file("chief-r15")

    bundle = ch.compile_bundle([
        (str(p_path), p_data, p_path.parent),
        (str(s_path), s_data, s_path.parent),
        (str(c_path), c_data, c_path.parent),
    ])
    blob = ch.serialize_h1h(bundle)
    dumped = ch.dump_h1h(blob)

    assert "H1HM v2 " in dumped
    assert "assets=3" in dumped
    assert "atlas_charts=159" in dumped
    assert "retail_parts=6" in dumped
    assert "rigid_batches=37" in dumped
    assert "optics=5" in dumped

    # Verify key dump lines
    assert "pistol-r42 (R42)" in dumped
    assert "recipe=pistol_r42/v42" in dumped
    assert "NO_GENERIC_BEVEL" in dumped
    assert "gutter=8px mode=min_max_p" in dumped
    assert "Compact (fixed): flags=0x1 target_tris=45432 target_verts=31048" in dumped
    assert "scale=1.150" in dumped
    assert "amber_rear_insert kind=two_interface_insert" in dumped
    assert "front_red_insert kind=two_interface_insert" in dumped

    assert "sniper-r9 (R9)" in dumped
    assert "recipe=sniper_r9/v9" in dumped
    assert "gutter=8px mode=signed_uv512" in dumped
    assert "Compact (fixed): flags=0x1 target_tris=36279 target_verts=23750" in dumped
    assert "side_status_window kind=analytical_side_window" in dumped
    assert "side_live_gauge kind=live_gauge" in dumped
    assert "rear_live_waveform kind=live_waveform_hook" in dumped

    assert "chief-r15 (R15)" in dumped
    assert "variant=campaign" in dumped
    assert "quality=distance_tiered(Near)" in dumped
    assert "mode=provider_defined" in dumped

    # Verify Pistol R42 retail part 0 has 1,444 protected cover faces & exact canonical UV SHA-256
    by_id = {a.asset_id: a for a in bundle.assets}
    p42 = by_id["pistol-r42"]
    p_rparts = bundle.retail_parts[p42.retail_part_first : p42.retail_part_first + p42.retail_part_count]
    assert len(p_rparts) == 2
    assert p_rparts[0].part_id == 0 and p_rparts[0].tri_count == 1156 and p_rparts[0].vertex_count == 1283
    assert p_rparts[0].protected_face_count == 1444
    assert p_rparts[0].uv_sha256.hex() == "38434609325e294c533ad87e72ed0c9e504d69d92f58d80dc7b618d58d42f723"
    assert p_rparts[1].part_id == 1 and p_rparts[1].tri_count == 276 and p_rparts[1].vertex_count == 317
    assert p_rparts[1].uv_sha256.hex() == "5ab414cb5166003b485d7dd12b0c415f8bf6275fb2625c56840f018485808b46"

    # Verify Sniper R9 retail parts are 0 and 2 with preserve-R7 protected face CRC
    s9 = by_id["sniper-r9"]
    s_rparts = bundle.retail_parts[s9.retail_part_first : s9.retail_part_first + s9.retail_part_count]
    assert [(rp.part_id, rp.tri_count) for rp in s_rparts] == [(0, 1965), (2, 249)]
    assert (s_rparts[0].flags & ch.RPART_HAS_PROTECTED_CRC) != 0
    assert s_rparts[0].protected_face_count > 0
    assert s_rparts[0].protected_face_crc != 0


# ---------- 3. Known-Point Encode/Decode Round-Trips (Pistol R42 & Sniper R9) ----------


def test_pistol_r42_known_point_atlas_roundtrip():
    """Verify Pistol R42 (part_id, chart_id) lookup + known-point encode/decode across parts 0 & 1."""
    p_path, p_data = _load_bundle_file("pistol-r42")
    bundle = ch.compile_bundle([(str(p_path), p_data, p_path.parent)])
    asset = bundle.assets[0]
    charts = bundle.atlas_charts[asset.atlas_chart_first : asset.atlas_chart_first + asset.atlas_chart_count]
    by_key = {(c.part_id, c.chart_id): c for c in charts}

    # Reused chart IDs across parts 0 & 1 must be distinct records!
    assert (0, 0) in by_key and (1, 0) in by_key
    assert (0, 30) in by_key and (1, 30) in by_key
    assert (0, 31) in by_key and (1, 31) in by_key
    assert by_key[(0, 0)].src_min != by_key[(1, 0)].src_min
    assert by_key[(0, 30)].origin != by_key[(1, 30)].origin
    assert (by_key[(0, 30)].flags & ch.CHART_SHARED_CHART_ID) != 0
    assert (by_key[(1, 30)].flags & ch.CHART_OPTIC_INSERT) != 0
    assert (by_key[(1, 31)].flags & ch.CHART_OPTIC_INSERT) != 0

    # Round-trip known interior & boundary points across BOTH parts 0 and 1
    test_keys = [(0, 0), (0, 11), (0, 30), (1, 0), (1, 25), (1, 30), (1, 31)]
    for key in test_keys:
        c = by_key[key]
        assert c.gutter_px == 8
        assert c.coord_mode == ch.ATLAS_COORD_MIN_MAX_P
        for alpha_u, alpha_v in ((0.0, 0.0), (0.25, 0.75), (0.5, 0.5), (1.0, 1.0)):
            src_u = c.src_min[0] + alpha_u * max(c.src_max[0] - c.src_min[0], 1e-6)
            src_v = c.src_min[1] + alpha_v * max(c.src_max[1] - c.src_min[1], 1e-6)
            bu, bv = ch.atlas_encode(asset.atlas_width, asset.atlas_height, c, src_u, src_v)
            # Check exact 8-texel inner rect bounds!
            inner_u0 = (c.origin[0] + 8.0) / 2048.0
            inner_v0 = (c.origin[1] + 8.0) / 2048.0
            inner_u1 = (c.origin[0] + c.scale[0] - 8.0) / 2048.0
            inner_v1 = (c.origin[1] + c.scale[1] - 8.0) / 2048.0
            assert inner_u0 - 1e-6 <= bu <= inner_u1 + 1e-6
            assert inner_v0 - 1e-6 <= bv <= inner_v1 + 1e-6
            dec_u, dec_v = ch.atlas_decode(asset.atlas_width, asset.atlas_height, c, bu, bv)
            assert math.isclose(dec_u, src_u, rel_tol=0.0, abs_tol=1e-4)
            assert math.isclose(dec_v, src_v, rel_tol=0.0, abs_tol=1e-4)


def test_sniper_r9_known_point_atlas_roundtrip():
    """Verify Sniper R9 signed min_uv512/max_uv512 encode/decode & zone-specific decoding across parts 0 & 2."""
    s_path, s_data = _load_bundle_file("sniper-r9")
    bundle = ch.compile_bundle([(str(s_path), s_data, s_path.parent)])
    asset = bundle.assets[0]
    charts = bundle.atlas_charts[asset.atlas_chart_first : asset.atlas_chart_first + asset.atlas_chart_count]
    by_key = {(c.part_id, c.chart_id): c for c in charts}

    # Part 0 = metal (recipe 10, 24 zones), Part 2 = grip (recipe 11, 12 zones)
    part0_charts = [c for c in charts if c.part_id == 0]
    part2_charts = [c for c in charts if c.part_id == 2]
    assert len(part0_charts) == 24
    assert len(part2_charts) == 12
    assert (by_key[(0, 0)].flags & ch.CHART_NEGATIVE_U_GRID) != 0
    assert (by_key[(0, 32)].flags & ch.CHART_POSITIVE_BRANCH) != 0
    assert (by_key[(2, 35)].flags & ch.CHART_ZONE35_RIGHT_HALF) != 0

    for key in ((0, 0), (0, 8), (0, 32), (0, 33), (2, 3), (2, 30), (2, 31), (2, 35)):
        c = by_key[key]
        assert c.gutter_px == 8
        assert c.coord_mode == ch.ATLAS_COORD_SIGNED_UV512
        for q_u, q_v in ((0.0, 0.0), (0.3, 0.7), (0.5, 0.5), (1.0, 1.0)):
            uv_u = c.src_min[0] + q_u * max(c.src_max[0] - c.src_min[0], 1e-6)
            uv_v = c.src_min[1] + q_v * max(c.src_max[1] - c.src_min[1], 1e-6)
            bu, bv = ch.atlas_encode(asset.atlas_width, asset.atlas_height, c, uv_u, uv_v)
            dec_u, dec_v = ch.atlas_decode(asset.atlas_width, asset.atlas_height, c, bu, bv)
            assert math.isclose(dec_u, uv_u, rel_tol=0.0, abs_tol=1e-4)
            assert math.isclose(dec_v, uv_v, rel_tol=0.0, abs_tol=1e-4)

        # Verify zone-specific negative-U grid formula matches README:
        # grid = (-U/512, 1 + V/512)*4; local = (fract(grid) - 0.02) / 0.96
        mid_u = 0.5 * (c.src_min[0] + c.src_max[0])
        mid_v = 0.5 * (c.src_min[1] + c.src_max[1])
        lu, lv = ch.sniper_decode_zone_local(c, mid_u, mid_v)
        if mid_u < 0.0:
            gx = (-mid_u / 512.0) * 4.0
            gy = (1.0 + mid_v / 512.0) * 4.0
            exp_u = ((gx - math.floor(gx)) - 0.02) / 0.96
            exp_v = ((gy - math.floor(gy)) - 0.02) / 0.96
        else:
            exp_u = mid_u / 512.0
            exp_v = mid_v / 512.0
        assert math.isclose(lu, exp_u, abs_tol=1e-6)
        assert math.isclose(lv, exp_v, abs_tol=1e-6)


# ---------- 4. Protected Face CRC, Rejection & v1 Compat (Python Side) ----------


def test_protected_face_crc_detects_different_selection_same_count():
    """Equal protected face count with a different selection MUST produce a different CRC-32."""
    faces_a = list(range(100, 100 + 1444))
    faces_a_permuted = list(reversed(faces_a))
    faces_b = list(range(100, 100 + 1443)) + [9999]  # Same count (1444), 1 face swapped!

    crc_a = ch.protected_faces_crc32(faces_a)
    crc_a_perm = ch.protected_faces_crc32(faces_a_permuted)
    crc_b = ch.protected_faces_crc32(faces_b)

    assert crc_a != 0
    assert crc_a == crc_a_perm, "canonical protected face CRC must be order-invariant"
    assert crc_a != crc_b, "swapped protected face with identical count MUST change CRC"


def test_reject_missing_and_stale_atlas_and_unknown_version():
    """Compiler rejects missing/corrupt/stale atlas.json and dumper rejects unknown versions."""
    p_path, p_data = _load_bundle_file("pistol-r42")

    with tempfile.TemporaryDirectory(prefix="h1hm_v2_reject_") as tmp_s:
        tmp_path = Path(tmp_s)

        # 1) Missing referenced atlas.json
        missing_dir = tmp_path / "missing_atlas"
        missing_dir.mkdir()
        d_missing = copy.deepcopy(p_data)
        d_missing["materials"]["bake"]["layout"] = "geometry/atlas.json"
        d_missing["islands"]["layout"] = "geometry/atlas.json"
        d_missing["islands"]["path"] = "retail.json"
        shutil.copy(p_path.parent / "retail.json", missing_dir / "retail.json")
        _assert_raises(
            ch.HandoffValidationError,
            "missing referenced atlas layout",
            ch.compile_handoff_dict,
            d_missing,
            source_name="missing",
            base_dir=missing_dir,
        )

        # 2) Stale atlas.json with gutter mismatch (4px instead of 8px)
        stale_dir = tmp_path / "stale_atlas"
        (stale_dir / "geometry").mkdir(parents=True)
        shutil.copy(p_path.parent / "retail.json", stale_dir / "retail.json")
        atlas_raw = json.loads((p_path.parent / "geometry" / "atlas.json").read_text(encoding="utf-8"))
        atlas_raw["gutter"] = 4
        (stale_dir / "geometry" / "atlas.json").write_text(json.dumps(atlas_raw), encoding="utf-8")
        _assert_raises(
            ch.HandoffValidationError,
            "disagrees with materials.bake.gutter",
            ch.compile_handoff_dict,
            d_missing,
            source_name="stale_gutter",
            base_dir=stale_dir,
        )

        # 3) Stale atlas.json with size mismatch (1024 instead of 2048)
        atlas_raw["gutter"] = 8
        atlas_raw["size"] = 1024
        (stale_dir / "geometry" / "atlas.json").write_text(json.dumps(atlas_raw), encoding="utf-8")
        _assert_raises(
            ch.HandoffValidationError,
            "disagrees with materials.bake.size",
            ch.compile_handoff_dict,
            d_missing,
            source_name="stale_size",
            base_dir=stale_dir,
        )

        # 4) Unknown version (99, 3, and 0) rejected cleanly by dump_h1h; v1 accepted
        bundle = ch.compile_bundle([(str(p_path), p_data, p_path.parent)])
        v1_blob = ch.serialize_h1h_v1(bundle)
        v2_blob = ch.serialize_h1h(bundle)
        assert "H1HM v1 " in ch.dump_h1h(v1_blob)

        for bad_ver in (0, 3, 99):
            bad_blob = bytearray(v2_blob)
            struct.pack_into("<I", bad_blob, 4, bad_ver)
            _assert_raises(ValueError, "unsupported .h1h version", ch.dump_h1h, bytes(bad_blob))


def test_cli_out_bin_and_dump_roundtrip():
    """Verify tools/compile_handoff.py CLI --out-bin and --dump on all three live bundles."""
    with tempfile.TemporaryDirectory(prefix="h1hm_v2_cli_") as tmp_s:
        out_h1h = Path(tmp_s) / "all3.h1h"
        cli = WORK_ROOT / "tools" / "compile_handoff.py"
        comp = subprocess.run(
            [
                sys.executable,
                str(cli),
                str(HANDOFF_ROOT / "pistol-r42" / "handoff.json"),
                str(HANDOFF_ROOT / "sniper-r9" / "handoff.json"),
                str(HANDOFF_ROOT / "chief-r15" / "handoff.json"),
                "--out-bin",
                str(out_h1h),
            ],
            capture_output=True,
            text=True,
        )
        assert comp.returncode == 0, f"CLI compile failed:\n{comp.stderr}"
        assert out_h1h.is_file() and out_h1h.stat().st_size > 1024

        dmp = subprocess.run(
            [sys.executable, str(cli), "--dump", str(out_h1h)],
            capture_output=True,
            text=True,
        )
        assert dmp.returncode == 0, f"CLI --dump failed:\n{dmp.stderr}"
        assert "H1HM v2 " in dmp.stdout
        assert "atlas_charts=159" in dmp.stdout
        assert "pistol-r42 (R42)" in dmp.stdout
        assert "sniper-r9 (R9)" in dmp.stdout
        assert "chief-r15 (R15)" in dmp.stdout


# ---------- 5. Full C11 Runtime Harness (clang -std=c11 -Wall -Wextra -Werror) ----------


C11_HARNESS = r"""
#include "rt_handoff_manifest.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(const char *msg)
{
	fprintf(stderr, "C11_FAIL: %s\n", msg);
	return 1;
}

static int approx(float a, float b, float eps)
{
	return fabsf(a - b) <= eps;
}

int main(int argc, char **argv)
{
	if (argc < 10)
		return fail("expected 9 file path arguments");

	const char *pistol_v2     = argv[1];
	const char *sniper_v2     = argv[2];
	const char *chief_sp_v2   = argv[3];
	const char *chief_mp_v2   = argv[4];
	const char *legacy_v1     = argv[5];
	const char *bad_ver99     = argv[6];
	const char *bad_ver0      = argv[7];
	const char *bad_crc       = argv[8];
	const char *corr_v2       = argv[9];

	/* 1. Verify built-in table (29 assets including Campaign+MP Chief, Pistol R42, Sniper R9) */
	rt_handoff_reload();
	if (rt_handoff_asset_count() != 29u)
		return fail("expected 29 built-in assets");

	const struct rt_handoff_asset_record *bi_sp =
		rt_handoff_find_by_tag_variant("CHARACTERS\\CYBORG\\CYBORG", RT_HANDOFF_VARIANT_CAMPAIGN);
	const struct rt_handoff_asset_record *bi_mp =
		rt_handoff_find_by_tag_variant("characters/cyborg/cyborg", RT_HANDOFF_VARIANT_MULTIPLAYER);
	if (!bi_sp || !bi_mp)
		return fail("built-in Campaign and MP Chief must both be present");
	if (bi_sp == bi_mp || strcmp(bi_sp->asset_id, "chief-r15") != 0 ||
		strcmp(bi_mp->asset_id, "chief-mp-r15") != 0)
		return fail("built-in Campaign/MP Chief identity mismatch");
	if ((bi_mp->flags & RT_HANDOFF_ASSET_MP_CHANGE_COLOR) == 0u ||
		(bi_sp->flags & RT_HANDOFF_ASSET_CAMPAIGN_ONLY) == 0u)
		return fail("built-in Campaign/MP Chief flags mismatch");
	if (rt_handoff_find_by_tag_variant("characters/cyborg/cyborg", RT_HANDOFF_VARIANT_MENU) != NULL)
		return fail("MENU variant must not falsely match Campaign/MP Chief");

	const struct rt_handoff_asset_record *bi_pistol =
		rt_handoff_find_by_tag_variant("weapons/pistol/fp/fp", RT_HANDOFF_VARIANT_FIRST_PERSON);
	if (!bi_pistol || bi_pistol->recipe_kind != RT_HANDOFF_RECIPE_PISTOL_R42 ||
		bi_pistol->recipe_version != 42u ||
		(bi_pistol->flags & RT_HANDOFF_ASSET_NO_GENERIC_BEVEL) == 0u ||
		bi_pistol->atlas_gutter_px != 8u || bi_pistol->atlas_chart_count != 97u)
		return fail("built-in Pistol R42 metadata mismatch");

	const struct rt_handoff_asset_record *bi_sniper =
		rt_handoff_find_by_tag_variant("weapons/sniper rifle/fp/fp", RT_HANDOFF_VARIANT_FIRST_PERSON);
	if (!bi_sniper || bi_sniper->recipe_kind != RT_HANDOFF_RECIPE_SNIPER_R9 ||
		bi_sniper->recipe_version != 9u ||
		(bi_sniper->flags & RT_HANDOFF_ASSET_NO_GENERIC_BEVEL) == 0u ||
		(bi_sniper->flags & RT_HANDOFF_ASSET_ROUTE_DEDICATED) == 0u ||
		bi_sniper->atlas_gutter_px != 8u || bi_sniper->atlas_chart_count != 36u)
		return fail("built-in Sniper R9 metadata mismatch");

	/* Part 3 Proposal B: verify explicit dedicated vs generic routing across all built-in assets */
	const struct rt_handoff_asset_record *bi_ghost = rt_handoff_find_by_tag("vehicles/ghost/ghost");
	if (!bi_ghost || bi_ghost->recipe_kind != RT_HANDOFF_RECIPE_GHOST_R7 ||
		bi_ghost->recipe_version != 7u ||
		(bi_ghost->flags & RT_HANDOFF_ASSET_ROUTE_DEDICATED) == 0u ||
		(bi_ghost->flags & RT_HANDOFF_ASSET_ROUTE_GENERIC) != 0u ||
		bi_ghost->feature_essential_count < 3u)
		return fail("built-in Ghost R7 dedicated routing mismatch");
	if (!rt_handoff_has_provider(RT_HANDOFF_RECIPE_GHOST_R7, 7u) ||
		rt_handoff_has_provider(RT_HANDOFF_RECIPE_GHOST_R7, 99u))
		return fail("rt_handoff_has_provider Ghost R7 check failed");
	for (uint32_t ai = 0u; ai < rt_handoff_asset_count(); ai++)
	{
		const struct rt_handoff_asset_record *a = rt_handoff_asset_at(ai);
		int is_ded = (a->flags & RT_HANDOFF_ASSET_ROUTE_DEDICATED) != 0u;
		int is_gen = (a->flags & RT_HANDOFF_ASSET_ROUTE_GENERIC) != 0u;
		if (is_ded == is_gen)
			return fail("built-in asset must set exactly one of ROUTE_DEDICATED or ROUTE_GENERIC");
		if (is_ded)
		{
			if (a->recipe_kind == RT_HANDOFF_RECIPE_GENERIC_PN ||
				a->recipe_kind == RT_HANDOFF_RECIPE_GENERIC_BEVEL ||
				a->recipe_kind == RT_HANDOFF_RECIPE_GENERIC_RELIEF ||
				a->recipe_kind == RT_HANDOFF_RECIPE_NONE)
				return fail("ROUTE_DEDICATED asset cannot use generic/none recipe_kind");
			if (!rt_handoff_has_provider(a->recipe_kind, a->recipe_version))
				return fail("ROUTE_DEDICATED asset missing registered provider");
			if (a->feature_essential_count == 0u)
				return fail("ROUTE_DEDICATED asset missing required feature groups");
		}
		else
		{
			if (a->recipe_kind != RT_HANDOFF_RECIPE_GENERIC_PN &&
				a->recipe_kind != RT_HANDOFF_RECIPE_GENERIC_BEVEL &&
				a->recipe_kind != RT_HANDOFF_RECIPE_GENERIC_RELIEF)
				return fail("ROUTE_GENERIC asset must use generic_pn/bevel/relief");
		}
	}

	/* 2. Test BOTH registration orders of Campaign + Multiplayer Chief */
	for (int order = 0; order < 2; order++)
	{
		rt_handoff_reset_empty();
		if (order == 0)
		{
			if (rt_handoff_load_file(chief_sp_v2) != 1)
				return fail("order 0: failed to load chief_sp_v2");
			if (rt_handoff_load_file(chief_mp_v2) != 1)
				return fail("order 0: failed to load chief_mp_v2");
		}
		else
		{
			if (rt_handoff_load_file(chief_mp_v2) != 1)
				return fail("order 1: failed to load chief_mp_v2");
			if (rt_handoff_load_file(chief_sp_v2) != 1)
				return fail("order 1: failed to load chief_sp_v2");
		}
		if (rt_handoff_asset_count() != 2u)
			return fail("Campaign + MP Chief overwrote each other!");

		const struct rt_handoff_asset_record *sp =
			rt_handoff_find_by_tag_variant("characters/cyborg/cyborg", RT_HANDOFF_VARIANT_CAMPAIGN);
		const struct rt_handoff_asset_record *mp =
			rt_handoff_find_by_tag_variant("characters/cyborg/cyborg", RT_HANDOFF_VARIANT_MULTIPLAYER);
		const struct rt_handoff_asset_record *legacy =
			rt_handoff_find_by_tag("characters/cyborg/cyborg");
		if (!sp || !mp || sp == mp)
			return fail("failed to resolve distinct Campaign & MP Chief records");
		if (strcmp(sp->asset_id, "chief-r15") != 0 || strcmp(mp->asset_id, "chief-mp-r15") != 0)
			return fail("Campaign/MP Chief asset_ids swapped or corrupted");
		if (!legacy || legacy != sp)
			return fail("legacy rt_handoff_find_by_tag must deterministically return Campaign Chief");
		if ((mp->flags & RT_HANDOFF_ASSET_MP_CHANGE_COLOR) == 0u)
			return fail("MP Chief missing ASSET_MP_CHANGE_COLOR");
		if (sp->atlas_coord_mode != RT_HANDOFF_ATLAS_COORD_PROVIDER_DEFINED ||
			(sp->flags & RT_HANDOFF_ASSET_PROVIDER_LAYOUT) == 0u)
			return fail("Chief missing PROVIDER_DEFINED layout");
	}

	/* 3. Load Pistol R42 + Sniper R9 v2 binaries and verify every v2 section */
	if (rt_handoff_load_file(pistol_v2) != 1)
		return fail("failed to load pistol_v2.h1h");
	if (rt_handoff_load_file(sniper_v2) != 1)
		return fail("failed to load sniper_v2.h1h");

	const struct rt_handoff_asset_record *p42 =
		rt_handoff_find_by_tag_variant("weapons/pistol/fp/fp", RT_HANDOFF_VARIANT_FIRST_PERSON);
	if (!p42)
		return fail("pistol_v2 lookup failed");
	if (p42->quality_policy != RT_HANDOFF_QUALITY_FIXED_NEAR ||
		p42->lods[0].target_tris != 61484u ||
		p42->lods[1].flags != 0u || p42->lods[1].target_tris != 0u ||
		p42->compact_tier.target_tris != 45432u)
		return fail("pistol_v2 quality policy / Compact-vs-Mid check failed");

	/* Verify select_lod_tier holds Near regardless of distance tier */
	const struct rt_handoff_lod_tier *p_sel = rt_handoff_select_lod_tier(p42, RT_HANDOFF_TIER_CROWD);
	if (!p_sel || p_sel->target_tris != 61484u)
		return fail("FIXED_NEAR weapon must not distance-switch to Crowd");

	/* Verify Pistol R42 (part, chart) keying & known-point encode/decode round-trip in C11 */
	const struct rt_handoff_atlas_chart_record *p0c0 = rt_handoff_find_atlas_chart(p42, 0u, 0u);
	const struct rt_handoff_atlas_chart_record *p1c0 = rt_handoff_find_atlas_chart(p42, 1u, 0u);
	const struct rt_handoff_atlas_chart_record *p1c30 = rt_handoff_find_atlas_chart(p42, 1u, 30u);
	if (!p0c0 || !p1c0 || !p1c30 || p0c0 == p1c0)
		return fail("Pistol R42 (part, chart) lookup collision");
	if (p0c0->gutter_px != 8u || p1c0->gutter_px != 8u ||
		(p1c30->flags & RT_HANDOFF_CHART_OPTIC_INSERT) == 0u)
		return fail("Pistol R42 chart gutter or optic flag mismatch");

	{
		const struct rt_handoff_atlas_chart_record *tests[3] = { p0c0, p1c0, p1c30 };
		for (int ti = 0; ti < 3; ti++)
		{
			const struct rt_handoff_atlas_chart_record *c = tests[ti];
			float su = c->src_min[0] + 0.37f * (c->src_max[0] - c->src_min[0]);
			float sv = c->src_min[1] + 0.63f * (c->src_max[1] - c->src_min[1]);
			float bu = 0.0f, bv = 0.0f, du = 0.0f, dv = 0.0f;
			if (!rt_handoff_atlas_encode(p42, c, su, sv, &bu, &bv))
				return fail("Pistol C11 atlas_encode failed");
			if (!rt_handoff_atlas_decode(p42, c, bu, bv, &du, &dv))
				return fail("Pistol C11 atlas_decode failed");
			if (!approx(su, du, 1e-3f) || !approx(sv, dv, 1e-3f))
				return fail("Pistol C11 atlas encode/decode round-trip error");
		}
	}

	/* Verify Pistol R42 rigid batches (9 Near + 9 Compact, slide scale 1.15) and 2 optics */
	uint32_t rb_cnt = 0u, op_cnt = 0u;
	const struct rt_handoff_rigid_batch_record *p_rb = rt_handoff_asset_rigid_batches(p42, &rb_cnt);
	const struct rt_handoff_optic_record *p_op = rt_handoff_asset_optics(p42, &op_cnt);
	if (!p_rb || rb_cnt != 18u || !p_op || op_cnt != 2u)
		return fail("Pistol R42 rigid batch or optic count mismatch");
	int found_slide_scale = 0;
	for (uint32_t i = 0u; i < rb_cnt; i++)
	{
		if (strcmp(p_rb[i].node_name, "frame slide") == 0 &&
			(p_rb[i].rigid_flag & RT_HANDOFF_BATCH_HAS_SCALE) != 0u &&
			approx(p_rb[i].scale_hint, 1.15f, 1e-4f))
			found_slide_scale = 1;
	}
	if (!found_slide_scale)
		return fail("Pistol R42 frame slide 1.15x scale hint missing");
	if (p_op[0].optic_kind != RT_HANDOFF_OPTIC_TWO_INTERFACE_INSERT ||
		!approx(p_op[0].ior, 1.498f, 1e-4f) ||
		p_op[1].optic_kind != RT_HANDOFF_OPTIC_TWO_INTERFACE_INSERT)
		return fail("Pistol R42 two-interface optic descriptors mismatch");

	/* Verify Sniper R9 signed_uv512 encode/decode across parts 0 & 2 + zone local decode + 3 optics */
	const struct rt_handoff_asset_record *s9 =
		rt_handoff_find_by_tag_variant("weapons/sniper rifle/fp/fp", RT_HANDOFF_VARIANT_FIRST_PERSON);
	if (!s9)
		return fail("sniper_v2 lookup failed");
	if (s9->lods[0].target_tris != 49897u ||
		s9->lods[1].flags != 0u || s9->lods[1].target_tris != 0u ||
		s9->compact_tier.target_tris != 36279u)
		return fail("Sniper R9 Compact-vs-Mid check failed");

	const struct rt_handoff_atlas_chart_record *s_p0_z0 = rt_handoff_find_atlas_chart(s9, 0u, 0u);
	const struct rt_handoff_atlas_chart_record *s_p0_z32 = rt_handoff_find_atlas_chart(s9, 0u, 32u);
	const struct rt_handoff_atlas_chart_record *s_p2_z30 = rt_handoff_find_atlas_chart(s9, 2u, 30u);
	const struct rt_handoff_atlas_chart_record *s_p2_z35 = rt_handoff_find_atlas_chart(s9, 2u, 35u);
	if (!s_p0_z0 || !s_p0_z32 || !s_p2_z30 || !s_p2_z35)
		return fail("Sniper R9 atlas chart lookups failed");
	if ((s_p0_z0->flags & RT_HANDOFF_CHART_NEGATIVE_U_GRID) == 0u ||
		(s_p0_z32->flags & RT_HANDOFF_CHART_POSITIVE_BRANCH) == 0u ||
		(s_p2_z35->flags & RT_HANDOFF_CHART_ZONE35_RIGHT_HALF) == 0u)
		return fail("Sniper R9 zone-specific chart flags mismatch");
	{
		const struct rt_handoff_atlas_chart_record *stests[4] = { s_p0_z0, s_p0_z32, s_p2_z30, s_p2_z35 };
		for (int ti = 0; ti < 4; ti++)
		{
			const struct rt_handoff_atlas_chart_record *c = stests[ti];
			float su = c->src_min[0] + 0.42f * (c->src_max[0] - c->src_min[0]);
			float sv = c->src_min[1] + 0.58f * (c->src_max[1] - c->src_min[1]);
			float bu = 0.0f, bv = 0.0f, du = 0.0f, dv = 0.0f, lu = 0.0f, lv = 0.0f;
			if (!rt_handoff_atlas_encode(s9, c, su, sv, &bu, &bv))
				return fail("Sniper C11 atlas_encode failed");
			if (!rt_handoff_atlas_decode(s9, c, bu, bv, &du, &dv))
				return fail("Sniper C11 atlas_decode failed");
			if (!approx(su, du, 1e-3f) || !approx(sv, dv, 1e-3f))
				return fail("Sniper C11 atlas encode/decode round-trip error");
			if (!rt_handoff_sniper_decode_zone_local(c, du, dv, &lu, &lv))
				return fail("Sniper C11 sniper_decode_zone_local failed");
		}
	}
	const struct rt_handoff_optic_record *s_op = rt_handoff_asset_optics(s9, &op_cnt);
	if (!s_op || op_cnt != 3u ||
		s_op[0].optic_kind != RT_HANDOFF_OPTIC_ANALYTICAL_SIDE_WINDOW ||
		s_op[1].optic_kind != RT_HANDOFF_OPTIC_LIVE_GAUGE ||
		s_op[2].optic_kind != RT_HANDOFF_OPTIC_LIVE_WAVEFORM_HOOK ||
		!approx(s_op[0].ior, 1.49f, 1e-4f) ||
		!approx(s_op[0].thickness, 0.00043f, 1e-6f) ||
		(s_op[2].hook_flags & RT_HANDOFF_OPTIC_HOOK_SEPARATE_DRAW) == 0u)
		return fail("Sniper R9 optics/gauge/waveform descriptors mismatch");

	/* 4. Protected face selection CRC mismatch detection & retail fingerprint verification */
	const struct rt_handoff_retail_part_record *p_rp0 = rt_handoff_find_retail_part(p42, 0u);
	if (!p_rp0 || p_rp0->protected_face_count != 1444u || p_rp0->tri_count != 1156u)
		return fail("Pistol R42 retail part 0 lookup mismatch");
	char reason[256];
	if (rt_handoff_verify_retail_part(p_rp0, 1283u, 1156u, p_rp0->uv_sha256, 1444u, NULL, reason, sizeof(reason)) != RT_HANDOFF_VERIFY_OK)
		return fail("Pistol R42 exact retail part 0 verify failed");
	uint8_t wrong_sha[32];
	memcpy(wrong_sha, p_rp0->uv_sha256, 32u);
	wrong_sha[0] ^= 0xFFu;
	if (rt_handoff_verify_retail_part(p_rp0, 1283u, 1156u, wrong_sha, 1444u, NULL, reason, sizeof(reason)) != RT_HANDOFF_VERIFY_UV_SHA256_MISMATCH)
		return fail("UV SHA-256 mismatch not detected");

	/* Synthetic protected face CRC check: same count, different face selection MUST fail! */
	uint32_t faces_expected[4] = { 10u, 20u, 30u, 40u };
	uint32_t faces_permuted[4] = { 40u, 10u, 30u, 20u };
	uint32_t faces_swapped[4]  = { 10u, 20u, 30u, 41u };
	struct rt_handoff_retail_part_record synth_rp;
	memset(&synth_rp, 0, sizeof(synth_rp));
	synth_rp.part_id = 0u;
	synth_rp.vertex_count = 100u;
	synth_rp.tri_count = 50u;
	synth_rp.protected_face_count = 4u;
	synth_rp.protected_face_crc = rt_handoff_protected_faces_crc32(faces_expected, 4u);
	synth_rp.flags = RT_HANDOFF_RPART_HAS_PROTECTED_CRC;

	if (rt_handoff_verify_retail_part(&synth_rp, 100u, 50u, NULL, 4u, faces_permuted, reason, sizeof(reason)) != RT_HANDOFF_VERIFY_OK)
		return fail("permuted identical protected face selection should pass CRC");
	if (rt_handoff_verify_retail_part(&synth_rp, 100u, 50u, NULL, 4u, faces_swapped, reason, sizeof(reason)) != RT_HANDOFF_VERIFY_PROTECTED_CRC_MISMATCH)
		return fail("same-count swapped protected face selection MUST fail CRC");

	/* 5. Provider registry checks (missing provider / wrong revision rejected cleanly) */
	if (!rt_handoff_has_provider(RT_HANDOFF_RECIPE_PISTOL_R42, 42u) ||
		!rt_handoff_has_provider(RT_HANDOFF_RECIPE_SNIPER_R9, 9u) ||
		!rt_handoff_has_provider(RT_HANDOFF_RECIPE_CHIEF_R15, 15u))
		return fail("valid providers not recognized");
	if (rt_handoff_has_provider(RT_HANDOFF_RECIPE_PISTOL_R42, 41u) ||
		rt_handoff_has_provider(RT_HANDOFF_RECIPE_SNIPER_R9, 8u) ||
		rt_handoff_has_provider(999u, 1u) ||
		rt_handoff_has_provider(0u, 0u))
		return fail("missing/mismatched provider was falsely accepted");

	/* 6. v1 backward compatibility */
	uint32_t before_v1 = rt_handoff_asset_count();
	if (rt_handoff_load_file(legacy_v1) != 1)
		return fail("v1 .h1h backward compatibility load failed");
	if (rt_handoff_asset_count() != before_v1 + 1u)
		return fail("v1 .h1h did not register new asset");
	const struct rt_handoff_asset_record *v1_a = rt_handoff_find_by_id("legacy-v1-prop");
	if (!v1_a || v1_a->variant != RT_HANDOFF_VARIANT_ANY || v1_a->lods[0].target_tris != 2400u)
		return fail("v1 .h1h upcast fields mismatch");

	/* 7. Correspondence stream flags + FIXED_COMPACT policy round-trip */
	if (rt_handoff_load_file(corr_v2) != 1)
		return fail("failed to load corr_v2.h1h");
	const struct rt_handoff_asset_record *ca = rt_handoff_find_by_id("corr-compact-test");
	if (!ca || ca->quality_policy != RT_HANDOFF_QUALITY_FIXED_COMPACT ||
		ca->correspondence_version != 1u ||
		(ca->correspondence_flags & (RT_HANDOFF_CORR_PER_CORNER_BARY | RT_HANDOFF_CORR_FEATURE_LOCAL_UV)) !=
			(RT_HANDOFF_CORR_PER_CORNER_BARY | RT_HANDOFF_CORR_FEATURE_LOCAL_UV))
		return fail("correspondence flags / FIXED_COMPACT round-trip mismatch");
	const struct rt_handoff_lod_tier *c_sel = rt_handoff_select_lod_tier(ca, RT_HANDOFF_TIER_NEAR);
	if (!c_sel || c_sel != &ca->compact_tier || c_sel->target_tris != 12345u)
		return fail("FIXED_COMPACT must select compact_tier, never Mid");

	/* 8. Clean rejection of unknown versions (99, 0) & corrupt CRC with zero registry mutation */
	uint32_t count_before_bad = rt_handoff_asset_count();
	if (rt_handoff_load_file(bad_ver99) >= 0)
		return fail("version 99 .h1h was falsely accepted");
	if (rt_handoff_load_file(bad_ver0) >= 0)
		return fail("version 0 .h1h was falsely accepted");
	if (rt_handoff_load_file(bad_crc) >= 0)
		return fail("corrupt CRC .h1h was falsely accepted");
	if (rt_handoff_asset_count() != count_before_bad)
		return fail("rejected files mutated active registry count");

	rt_handoff_shutdown();
	printf("H1HM_V2_C11_HARNESS_OK\n");
	return 0;
}
"""


def test_c11_runtime_harness_full_v2_and_v1_verification():
    """Compile and run strict C11 harness against rt_handoff_manifest.c verifying all v2 & v1 features."""
    p_path, p_data = _load_bundle_file("pistol-r42")
    s_path, s_data = _load_bundle_file("sniper-r9")
    c_path, c_data = _load_bundle_file("chief-r15")

    with tempfile.TemporaryDirectory(prefix="h1hm_v2_c11_") as tmp_s:
        tmp_path = Path(tmp_s)
        pistol_bin = tmp_path / "pistol_r42.h1h"
        sniper_bin = tmp_path / "sniper_r9.h1h"
        chief_sp_bin = tmp_path / "chief_sp_r15.h1h"
        chief_mp_bin = tmp_path / "chief_mp_r15.h1h"
        legacy_v1_bin = tmp_path / "legacy_v1.h1h"
        bad_ver99_bin = tmp_path / "bad_ver99.h1h"
        bad_ver0_bin = tmp_path / "bad_ver0.h1h"
        bad_crc_bin = tmp_path / "bad_crc.h1h"
        corr_bin = tmp_path / "corr_compact.h1h"

        pistol_blob = ch.serialize_h1h(ch.compile_bundle([(str(p_path), p_data, p_path.parent)]))
        sniper_blob = ch.serialize_h1h(ch.compile_bundle([(str(s_path), s_data, s_path.parent)]))
        chief_sp_blob = ch.serialize_h1h(ch.compile_bundle([(str(c_path), c_data, c_path.parent)]))

        # Derive Multiplayer Chief v2 spec sharing chief-r15 geometry & retail.json
        c_mp_data = copy.deepcopy(c_data)
        c_mp_data["manifest"]["slug"] = "chief-mp-r15"
        c_mp_data["manifest"]["variant"] = "multiplayer"
        c_mp_data["manifest"]["campaign_only"] = False
        c_mp_data["manifest"]["mp_change_color"] = True
        chief_mp_blob = ch.serialize_h1h(ch.compile_bundle([(str(c_path), c_mp_data, c_path.parent)]))

        # Legacy v1 binary manifest
        v1_spec = {
            "manifest": {
                "slug": "legacy-v1-prop",
                "asset": "scenery/legacy/v1_crate",
                "revision": "R1",
                "category": "scenery",
                "campaign_only": False,
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["crate bevels"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 2400},
                    "mid": {"enabled": True, "target_tris": 1200},
                },
            },
        }
        legacy_v1_blob = ch.serialize_h1h_v1(ch.compile_bundle([("v1", v1_spec)]))

        # Correspondence + FIXED_COMPACT v2 manifest
        corr_spec = {
            "manifest": {
                "slug": "corr-compact-test",
                "asset": "weapons/test/fp/fp",
                "revision": "R2",
                "variant": "first_person",
                "category": "weapon",
                "quality_policy": "fixed_compact",
                "no_generic_bevel": True,
                "correspondence": {
                    "version": 1,
                    "per_corner_bary": True,
                    "feature_local_uv": True,
                    "spanning_marked": True,
                },
            },
            "uv": {"atlas_px": [2048, 2048]},
            "materials": {"zones": {}},
            "geometry": {
                "tiers": {
                    "near": {"triangles": 20000, "vertices": 12000},
                    "compact": {"triangles": 12345, "vertices": 7777},
                },
            },
        }
        corr_blob = ch.serialize_h1h(ch.compile_bundle([("corr", corr_spec)]))

        pistol_bin.write_bytes(pistol_blob)
        sniper_bin.write_bytes(sniper_blob)
        chief_sp_bin.write_bytes(chief_sp_blob)
        chief_mp_bin.write_bytes(chief_mp_blob)
        legacy_v1_bin.write_bytes(legacy_v1_blob)
        corr_bin.write_bytes(corr_blob)

        # Corrupt binaries: version=99, version=0, and flipped payload byte (bad CRC)
        b99 = bytearray(pistol_blob)
        struct.pack_into("<I", b99, 4, 99)
        bad_ver99_bin.write_bytes(bytes(b99))

        b0 = bytearray(pistol_blob)
        struct.pack_into("<I", b0, 4, 0)
        bad_ver0_bin.write_bytes(bytes(b0))

        bcrc = bytearray(pistol_blob)
        bcrc[-1] ^= 0x55
        bad_crc_bin.write_bytes(bytes(bcrc))

        # Compile strict C11 harness
        harness_c = tmp_path / "harness.c"
        harness_exe = tmp_path / "harness"
        harness_c.write_text(C11_HARNESS, encoding="utf-8")

        vk_dir = WORK_ROOT / "port" / "linux" / "vulkan"
        cc = subprocess.run(
            [
                "clang",
                "-std=c11",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                f"-I{vk_dir}",
                str(harness_c),
                str(vk_dir / "rt_handoff_manifest.c"),
                "-lm",
                "-o",
                str(harness_exe),
            ],
            capture_output=True,
            text=True,
        )
        assert cc.returncode == 0, f"clang failed:\nstdout:\n{cc.stdout}\nstderr:\n{cc.stderr}"

        run = subprocess.run(
            [
                str(harness_exe),
                str(pistol_bin),
                str(sniper_bin),
                str(chief_sp_bin),
                str(chief_mp_bin),
                str(legacy_v1_bin),
                str(bad_ver99_bin),
                str(bad_ver0_bin),
                str(bad_crc_bin),
                str(corr_bin),
            ],
            capture_output=True,
            text=True,
        )
        assert run.returncode == 0, f"C11 harness failed:\nstdout:\n{run.stdout}\nstderr:\n{run.stderr}"
        assert "H1HM_V2_C11_HARNESS_OK" in run.stdout


def test_reject_missing_dedicated_dispatch_and_missing_feature_groups() -> None:
    """CI gate (Part 3 Proposal B): reject missing dedicated dispatch, misrouted generic,
    and missing required feature groups; verify every built-in asset has explicit routing."""
    bundle = ch.compile_bundle(ch.builtin_handoff_specs())
    ded_count = 0
    gen_count = 0
    by_slug = {a.asset_id: a for a in bundle.assets}

    assert "vehicle-ghost-r7" in by_slug
    ghost = by_slug["vehicle-ghost-r7"]
    assert ghost.recipe_kind == ch.RECIPE_KINDS["ghost_r7"] == 23
    assert ghost.recipe_version == 7
    assert (ghost.flags & ch.ASSET_ROUTE_DEDICATED) != 0
    assert (ghost.flags & ch.ASSET_ROUTE_GENERIC) == 0
    assert ghost.feature_essential_count >= 3

    for a in bundle.assets:
        is_ded = bool(a.flags & ch.ASSET_ROUTE_DEDICATED)
        is_gen = bool(a.flags & ch.ASSET_ROUTE_GENERIC)
        assert is_ded != is_gen, f"{a.asset_id}: must declare exactly one of dedicated or generic routing"
        if is_ded:
            ded_count += 1
            assert a.recipe_kind in ch.REGISTERED_DEDICATED_PROVIDERS, f"{a.asset_id}: unregistered dedicated provider"
            allowed = ch.REGISTERED_DEDICATED_PROVIDERS[a.recipe_kind]
            if allowed is not None:
                assert a.recipe_version in allowed, f"{a.asset_id}: bad version {a.recipe_version}"
            assert a.feature_essential_count > 0, f"{a.asset_id}: missing required feature groups"
        else:
            gen_count += 1
            assert a.recipe_kind in ch.GENERIC_RECIPE_KINDS, f"{a.asset_id}: generic route must use generic recipe_kind"

    assert ded_count == 19 and gen_count == 10, f"expected 19 dedicated + 10 generic, got {ded_count}+{gen_count}"

    # 1. Dedicated route pointing to generic_pn MUST be rejected
    bad_generic_for_ded = {
        "manifest": {
            "slug": "bad-ghost-generic",
            "asset": "vehicles/ghost/ghost",
            "revision": "R7",
            "category": "vehicle",
            "recipe_kind": "generic_pn",
            "routing": "dedicated",
        },
        "uv": {"atlas_px": [512, 512]},
        "materials": {"zones": {}},
        "geometry": {"essential": ["hull grooves"], "lods": {"near": {"enabled": True, "target_tris": 12000}}},
    }
    try:
        ch.compile_handoff_dict(bad_generic_for_ded, source_name="bad_generic_for_ded")
        raise AssertionError("expected failure when routing='dedicated' uses generic_pn")
    except ch.HandoffValidationError:
        pass

    # 2. Dedicated route pointing to unregistered recipe_kind or wrong version MUST be rejected
    bad_unreg = copy.deepcopy(bad_generic_for_ded)
    bad_unreg["manifest"]["recipe_kind"] = 99
    try:
        ch.compile_handoff_dict(bad_unreg, source_name="bad_unreg")
        raise AssertionError("expected failure for missing dedicated dispatch recipe_kind=99")
    except ch.HandoffValidationError:
        pass

    bad_ver = copy.deepcopy(bad_generic_for_ded)
    bad_ver["manifest"]["recipe_kind"] = "ghost_r7"
    bad_ver["manifest"]["recipe_version"] = 99
    try:
        ch.compile_handoff_dict(bad_ver, source_name="bad_ver")
        raise AssertionError("expected failure for missing dedicated dispatch version=99")
    except ch.HandoffValidationError:
        pass

    # 3. Generic route pointing to dedicated recipe_kind MUST be rejected
    bad_ded_for_gen = copy.deepcopy(bad_generic_for_ded)
    bad_ded_for_gen["manifest"]["recipe_kind"] = "ghost_r7"
    bad_ded_for_gen["manifest"]["routing"] = "generic"
    try:
        ch.compile_handoff_dict(bad_ded_for_gen, source_name="bad_ded_for_gen")
        raise AssertionError("expected failure when routing='generic' uses ghost_r7")
    except ch.HandoffValidationError:
        pass

    # 4. Dedicated route with empty geometry.essential MUST be rejected
    bad_no_essential = {
        "manifest": {
            "slug": "bad-empty-essential",
            "asset": "vehicles/ghost/ghost",
            "revision": "R7",
            "category": "vehicle",
            "recipe_kind": "ghost_r7",
            "recipe_version": 7,
            "routing": "dedicated",
        },
        "uv": {"atlas_px": [512, 512]},
        "materials": {"zones": {}},
        "geometry": {"essential": [], "lods": {"near": {"enabled": True, "target_tris": 12000}}},
    }
    try:
        ch.compile_handoff_dict(bad_no_essential, source_name="bad_no_essential")
        raise AssertionError("expected failure when dedicated asset has empty geometry.essential")
    except ch.HandoffValidationError:
        pass

    # 5. Sniper R9 dedicated manifest omitting required feature group (e.g. scope_shell) MUST be rejected
    bad_sniper_fg = {
        "manifest": {
            "slug": "bad-sniper-missing-fg",
            "asset": "weapons/sniper rifle/fp/fp",
            "revision": "R9",
            "variant": "first_person",
            "category": "weapon",
            "recipe_kind": "sniper_r9",
            "recipe_version": 9,
            "routing": "dedicated",
            "required_features": ["side_window"],  # omits scope_shell, rear_faceplate, machined_wheel, joint_seals!
            "quality_policy": "fixed_near",
            "no_generic_bevel": True,
        },
        "uv": {"atlas_px": [2048, 2048]},
        "materials": {"zones": {}},
        "geometry": {
            "essential": ["side window only"],
            "tiers": {"near": {"triangles": 49897, "vertices": 31812}},
        },
    }
    try:
        ch.compile_handoff_dict(bad_sniper_fg, source_name="bad_sniper_fg")
        raise AssertionError("expected failure when sniper_r9 omits required feature groups")
    except ch.HandoffValidationError:
        pass


def main() -> int:
    tests = [
        test_builtin_inc_matches_emit_builtin_and_has_v2_assets,
        test_live_three_bundles_compile_and_dump,
        test_pistol_r42_known_point_atlas_roundtrip,
        test_sniper_r9_known_point_atlas_roundtrip,
        test_protected_face_crc_detects_different_selection_same_count,
        test_reject_missing_and_stale_atlas_and_unknown_version,
        test_reject_missing_dedicated_dispatch_and_missing_feature_groups,
        test_cli_out_bin_and_dump_roundtrip,
        test_c11_runtime_harness_full_v2_and_v1_verification,
    ]
    for fn in tests:
        fn()
        print(f"PASS: {fn.__name__}")
    print(f"ALL {len(tests)} H1HM v2 TESTS PASSED!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
