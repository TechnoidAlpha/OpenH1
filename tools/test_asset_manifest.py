"""Contract tests for the Unified Data-Driven Asset Study Manifest Registry.

Validates port/linux/vulkan/xgpu_vulkan_asset_manifest.h directly by compiling it
with the host C compiler and verifying every entry against docs/asset-handoff-spec.md,
xgpu_vulkan_scenery.h, lt/scenery_dispatch.glsl, xgpu_vulkan_rt.c,
xgpu_vulkan_surface_synth.c, and xgpu_vulkan_lt2_materials.c.
"""

import json
import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
VULKAN_DIR = ROOT / "port" / "linux" / "vulkan"
SPEC_PATH = ROOT / "docs" / "asset-handoff-spec.md"

EXPECTED_STUDIES = {
    "Pelican R6",
    "Warthog",
    "Scorpion",
    "Ghost R7",
    "Banshee R3",
    "Wraith R4",
    "Shade R5",
    "Jackal R4",
    "Frag R2",
    "Pickups R3",
    "Covenant Scenery R3",
    "Armored Marine R6",
    "Field Marine R6",
    "Crewman R4",
    "Pilot R4",
    "Master Chief R15",
    "Covenant Elite R1",
    "Covenant Grunt R1",
    "Covenant Spirit R1",
    "Flood Combat R1",
    "Covenant Hunter R1",
    "Covenant Weapons R1",
    "MA5B Assault Rifle R1",
    "Forerunner Constructs R1",
    "Flood Remaining Forms R1",
    "Captain Keyes R1",
    "Bumblebee Lifepod R1",
    "Covenant Gear R1",
    "Master Chief FP Hands R1",
    "M6D Magnum R1",
    "UNSC Heavy Arsenal R1",
    "Specials Pack R1",
    "Objectives & Supplies R1",
    "Campaign Landmarks R1",
    "Covenant Ship Interiors R1",
    "Arena Props R1",
    "Campaign Finale R1",
}

EXPECTED_HUMAN_PROFILE_IDS = {0, 2, 3, 4, 5, 6, 7, 8}

EXPECTED_BUCKET_NAMES = {
    0: "terrain",
    1: "vehicles_unsc",
    2: "vehicles_cov_light",
    3: "vehicles_cov_heavy",
    4: "props_cov",
    5: "actors_fp",
}

EXPECTED_BAKE_MODES = {
    0: "procedural_3d",
    1: "baked_toksvig",
}

FLAG_GEOMETRY_REFINED = 1 << 0
FLAG_MULTI_LOD = 1 << 1
FLAG_HIGHEST_LOD_ONLY = 1 << 2
FLAG_BONE_ATTACHMENT = 1 << 3
FLAG_TRANSMISSIVE_ATTACH = 1 << 4
FLAG_DYNAMIC_EMITTER = 1 << 5
FLAG_BAKED_TOKSVIG = 1 << 6


def is_power_of_two(n: int) -> bool:
    return n > 0 and (n & (n - 1)) == 0


def fold_path(path: str) -> str:
    return path.replace("\\", "/").lower()


@pytest.fixture(scope="module")
def manifest_data(tmp_path_factory):
    """Compile a C probe against the real xgpu_vulkan_asset_manifest.h and dump JSON."""
    cc = shutil.which("clang") or shutil.which("cc") or shutil.which("gcc")
    assert cc is not None, "C compiler required to validate xgpu_vulkan_asset_manifest.h"

    tmp_dir = tmp_path_factory.mktemp("asset_manifest")
    probe_c = tmp_dir / "probe.c"
    probe_bin = tmp_dir / "probe"

    probe_c.write_text(
        """
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "xgpu_pbr_material_abi.h"
#include "xgpu_vulkan_asset_manifest.h"

static void print_json_str(const char *s)
{
    putchar('"');
    if (s)
    {
        for (; *s; s++)
        {
            if (*s == '"' || *s == '\\\\')
                putchar('\\\\');
            putchar(*s);
        }
    }
    putchar('"');
}

int main(void)
{
    uint32_t i;

    /* Sanity-check inline helpers before dumping data. */
    assert(xgpu_asset_is_power_of_two(512u));
    assert(xgpu_asset_is_power_of_two(1024u));
    assert(xgpu_asset_is_power_of_two(2048u));
    assert(!xgpu_asset_is_power_of_two(0u));
    assert(!xgpu_asset_is_power_of_two(768u));
    assert(xgpu_asset_manifest_find_human_profile(XGPU_SCENERY_HUMAN_PILOT_BODY) != NULL);
    assert(xgpu_asset_manifest_find_human_profile(XGPU_SCENERY_HUMAN_MARINE_HUD) == NULL);
    assert(xgpu_asset_manifest_find_study_by_family(XGPU_SCENERY_FAMILY_PELICAN) != NULL);
    assert(xgpu_asset_manifest_find_study_by_family(XGPU_SCENERY_FAMILY_NONE) == NULL);

    printf("{\\n");
    printf("  \\"constants\\": {\\n");
    printf("    \\"bindless_first\\": %u,\\n", XGPU_ASSET_TRACK4_BINDLESS_FIRST);
    printf("    \\"bindless_last\\": %u,\\n", XGPU_ASSET_TRACK4_BINDLESS_LAST);
    printf("    \\"bindless_budget\\": %u,\\n", XGPU_ASSET_TRACK4_BINDLESS_BUDGET);
    printf("    \\"slots_per_bake\\": %u,\\n", XGPU_ASSET_TRACK4_SLOTS_PER_BAKE);
    printf("    \\"recipe_id_min\\": %u,\\n", XGPU_ASSET_RECIPE_ID_MIN);
    printf("    \\"recipe_id_max\\": %u,\\n", XGPU_ASSET_RECIPE_ID_MAX);
    printf("    \\"family_max\\": %u,\\n", XGPU_ASSET_FAMILY_MAX);
    printf("    \\"family_human\\": %u,\\n", XGPU_SCENERY_FAMILY_HUMAN);
    printf("    \\"family_chief\\": %u,\\n", XGPU_SCENERY_FAMILY_CHIEF);
    printf("    \\"family_elite\\": %u,\\n", XGPU_SCENERY_FAMILY_ELITE);
    printf("    \\"family_grunt\\": %u,\\n", XGPU_SCENERY_FAMILY_GRUNT);
    printf("    \\"family_spirit\\": %u,\\n", XGPU_SCENERY_FAMILY_SPIRIT);
    printf("    \\"family_flood\\": %u,\\n", XGPU_SCENERY_FAMILY_FLOOD);
    printf("    \\"family_hunter\\": %u,\\n", XGPU_SCENERY_FAMILY_HUNTER);
    printf("    \\"family_cov_weapons\\": %u,\\n", XGPU_SCENERY_FAMILY_COV_WEAPONS);
    printf("    \\"family_fp_ar\\": %u,\\n", XGPU_SCENERY_FAMILY_FP_AR);
    printf("    \\"family_forerunner\\": %u,\\n", XGPU_SCENERY_FAMILY_FORERUNNER);
    printf("    \\"family_flood_forms\\": %u,\\n", XGPU_SCENERY_FAMILY_FLOOD_FORMS);
    printf("    \\"family_captain\\": %u,\\n", XGPU_SCENERY_FAMILY_CAPTAIN);
    printf("    \\"family_bumblebee\\": %u,\\n", XGPU_SCENERY_FAMILY_BUMBLEBEE);
    printf("    \\"family_cov_gear\\": %u,\\n", XGPU_SCENERY_FAMILY_COV_GEAR);
    printf("    \\"family_fp_hands\\": %u,\\n", XGPU_SCENERY_FAMILY_FP_HANDS);
    printf("    \\"family_magnum\\": %u,\\n", XGPU_SCENERY_FAMILY_MAGNUM);
    printf("    \\"family_unsc_arsenal\\": %u,\\n", XGPU_SCENERY_FAMILY_UNSC_ARSENAL);
    printf("    \\"family_specials\\": %u,\\n", XGPU_SCENERY_FAMILY_SPECIALS);
    printf("    \\"family_objectives\\": %u,\\n", XGPU_SCENERY_FAMILY_OBJECTIVES);
    printf("    \\"family_landmarks\\": %u,\\n", XGPU_SCENERY_FAMILY_LANDMARKS);
    printf("    \\"family_ship_interiors\\": %u,\\n", XGPU_SCENERY_FAMILY_SHIP_INTERIORS);
    printf("    \\"family_arena_props\\": %u,\\n", XGPU_SCENERY_FAMILY_ARENA_PROPS);
    printf("    \\"family_finale\\": %u,\\n", XGPU_SCENERY_FAMILY_FINALE);
    printf("    \\"chief_bake_count\\": %u,\\n", XGPU_ASSET_CHIEF_BAKE_COUNT);
    printf("    \\"elite_bake_count\\": %u,\\n", XGPU_ASSET_ELITE_BAKE_COUNT);
    printf("    \\"grunt_bake_count\\": %u,\\n", XGPU_ASSET_GRUNT_BAKE_COUNT);
    printf("    \\"spirit_bake_count\\": %u,\\n", XGPU_ASSET_SPIRIT_BAKE_COUNT);
    printf("    \\"flood_bake_count\\": %u,\\n", XGPU_ASSET_FLOOD_BAKE_COUNT);
    printf("    \\"hunter_bake_count\\": %u,\\n", XGPU_ASSET_HUNTER_BAKE_COUNT);
    printf("    \\"cov_weapons_bake_count\\": %u,\\n", XGPU_ASSET_COV_WEAPONS_BAKE_COUNT);
    printf("    \\"fp_ar_bake_count\\": %u,\\n", XGPU_ASSET_FP_AR_BAKE_COUNT);
    printf("    \\"forerunner_bake_count\\": %u,\\n", XGPU_ASSET_FORERUNNER_BAKE_COUNT);
    printf("    \\"flood_forms_bake_count\\": %u,\\n", XGPU_ASSET_FLOOD_FORMS_BAKE_COUNT);
    printf("    \\"captain_bake_count\\": %u,\\n", XGPU_ASSET_CAPTAIN_BAKE_COUNT);
    printf("    \\"bumblebee_bake_count\\": %u,\\n", XGPU_ASSET_BUMBLEBEE_BAKE_COUNT);
    printf("    \\"cov_gear_bake_count\\": %u,\\n", XGPU_ASSET_COV_GEAR_BAKE_COUNT);
    printf("    \\"fp_hands_bake_count\\": %u,\\n", XGPU_ASSET_FP_HANDS_BAKE_COUNT);
    printf("    \\"magnum_bake_count\\": %u,\\n", XGPU_ASSET_MAGNUM_BAKE_COUNT);
    printf("    \\"unsc_arsenal_bake_count\\": %u,\\n", XGPU_ASSET_UNSC_ARSENAL_BAKE_COUNT);
    printf("    \\"specials_bake_count\\": %u,\\n", XGPU_ASSET_SPECIALS_BAKE_COUNT);
    printf("    \\"objectives_bake_count\\": %u,\\n", XGPU_ASSET_OBJECTIVES_BAKE_COUNT);
    printf("    \\"landmarks_bake_count\\": %u,\\n", XGPU_ASSET_LANDMARKS_BAKE_COUNT);
    printf("    \\"ship_interiors_bake_count\\": %u,\\n", XGPU_ASSET_SHIP_INTERIORS_BAKE_COUNT);
    printf("    \\"finale_bake_count\\": %u,\\n", XGPU_ASSET_FINALE_BAKE_COUNT);
    printf("    \\"chief_bake_size\\": %u,\\n", XGPU_SURFACE_SYNTH_CHIEF_BAKE_SIZE);
    printf("    \\"human_profile_max_id\\": %u,\\n", XGPU_ASSET_HUMAN_PROFILE_MAX_ID);
    printf("    \\"human_bake_size\\": %u,\\n", XGPU_SURFACE_SYNTH_HUMAN_BAKE_SIZE);
    printf("    \\"pbr_fam_mask\\": %u,\\n", PBR_HDR_ASTRA_FAM_MASK);
    printf("    \\"pbr_prof_mask\\": %u\\n", PBR_HDR_ASTRA_PROF_MASK);
    printf("  },\\n");

    printf("  \\"bakes\\": [\\n");
    for (i = 0u; i < XGPU_ASSET_BAKE_MANIFEST_COUNT; i++)
    {
        const struct xgpu_asset_bake_entry *e = &xgpu_asset_bake_manifest[i];
        printf("    {\\"material_name\\": ");
        print_json_str(e->material_name);
        printf(", \\"recipe_id\\": %u, \\"bake_width\\": %u, \\"bake_height\\": %u, "
               "\\"expected_src_w\\": %u, \\"expected_src_h\\": %u, \\"max_src_dim\\": %u, "
               "\\"needs_edge_mask\\": %d, \\"toksvig_mips\\": %d, \\"asset_id\\": ",
               e->recipe_id, e->bake_width, e->bake_height,
               e->expected_src_w, e->expected_src_h, e->max_src_dim,
               e->needs_edge_mask, e->toksvig_mips);
        print_json_str(e->asset_id);
        printf("}%s\\n", (i + 1u < XGPU_ASSET_BAKE_MANIFEST_COUNT) ? "," : "");
    }
    printf("  ],\\n");

    printf("  \\"human_profiles\\": [\\n");
    for (i = 0u; i < XGPU_ASSET_HUMAN_PROFILE_MANIFEST_COUNT; i++)
    {
        const struct xgpu_asset_human_profile_entry *h = &xgpu_asset_human_profile_manifest[i];
        printf("    {\\"study_name\\": ");
        print_json_str(h->study_name);
        printf(", \\"profile_id\\": %u, \\"bake_size\\": %u, \\"toksvig_mips\\": %d, "
               "\\"lod0_tri_budget\\": %u, \\"has_bone_attachment\\": %d}%s\\n",
               h->profile_id, h->bake_size, h->toksvig_mips,
               h->lod0_tri_budget, h->has_bone_attachment,
               (i + 1u < XGPU_ASSET_HUMAN_PROFILE_MANIFEST_COUNT) ? "," : "");
    }
    printf("  ],\\n");

    printf("  \\"studies\\": [\\n");
    for (i = 0u; i < XGPU_ASSET_STUDY_MANIFEST_COUNT; i++)
    {
        const struct xgpu_asset_study_manifest *s = &xgpu_asset_study_manifest[i];
        uint32_t computed_bucket = xgpu_asset_manifest_family_bucket(s->scenery_family);
        printf("    {\\"asset_slug\\": ");
        print_json_str(s->asset_slug);
        printf(", \\"study_name\\": ");
        print_json_str(s->study_name);
        printf(", \\"scenery_family\\": %u, \\"shade_bucket\\": %u, \\"computed_bucket\\": %u, "
               "\\"bucket_name\\": ",
               s->scenery_family, s->shade_bucket, computed_bucket);
        print_json_str(xgpu_asset_manifest_bucket_name(s->shade_bucket));
        printf(", \\"bake_mode\\": %u, \\"bake_mode_name\\": ", s->bake_mode);
        print_json_str(xgpu_asset_manifest_bake_mode_name(s->bake_mode));
        printf(", \\"flags\\": %u, \\"bake_slots_reserved\\": %u}%s\\n",
               s->flags, s->bake_slots_reserved,
               (i + 1u < XGPU_ASSET_STUDY_MANIFEST_COUNT) ? "," : "");
    }
    printf("  ]\\n");
    printf("}\\n");
    return 0;
}
"""
    )

    subprocess.run(
        [
            cc,
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{VULKAN_DIR}",
            str(probe_c),
            "-o",
            str(probe_bin),
        ],
        check=True,
    )
    out = subprocess.check_output([str(probe_bin)], text=True)
    return json.loads(out)


def test_handoff_spec_document_present():
    text = SPEC_PATH.read_text()
    for required_phrase in (
        "Toksvig",
        "surface_bake",
        "Bone attachments",
        "Dynamic Emitters",
        "Retail-data-only",
    ):
        assert required_phrase in text


def test_fp_weapon_bake_manifest_invariants(manifest_data):
    c = manifest_data["constants"]
    bakes = manifest_data["bakes"]

    assert len(bakes) == 24

    seen_paths = set()
    seen_recipes = set()
    for entry in bakes:
        path = entry["material_name"]
        folded = fold_path(path)
        assert path and path == folded, f"Shader tag path must be lowercase '/' normalized: {path!r}"
        assert folded not in seen_paths, f"Duplicate shader tag path in bake manifest: {path!r}"
        seen_paths.add(folded)

        assert entry["asset_id"], f"Missing asset_id for {path!r}"
        assert c["recipe_id_min"] <= entry["recipe_id"] <= c["recipe_id_max"]
        seen_recipes.add(entry["recipe_id"])

        w, h = entry["bake_width"], entry["bake_height"]
        assert is_power_of_two(w) and 512 <= w <= 2048, f"Invalid bake_width {w} for {path!r}"
        assert is_power_of_two(h) and 512 <= h <= 2048, f"Invalid bake_height {h} for {path!r}"

        ew, eh, max_d = entry["expected_src_w"], entry["expected_src_h"], entry["max_src_dim"]
        assert is_power_of_two(max_d) and max_d >= 256
        if ew == 0 or eh == 0:
            assert ew == 0 and eh == 0, f"Partial wildcard src dims for {path!r}"
        else:
            assert is_power_of_two(ew) and ew <= max_d
            assert is_power_of_two(eh) and eh <= max_d

        assert entry["needs_edge_mask"] in (0, 1)
        assert entry["toksvig_mips"] == 1, f"Toksvig mip flag must be set for {path!r}"

    # Every defined enum xgpu_surface_synth_recipe value (1..17) must be represented.
    assert seen_recipes == set(range(c["recipe_id_min"], c["recipe_id_max"] + 1))


def test_human_profile_manifest_invariants(manifest_data):
    c = manifest_data["constants"]
    profiles = manifest_data["human_profiles"]
    human_study_names = {
        s["study_name"] for s in manifest_data["studies"] if s["scenery_family"] == c["family_human"]
    }

    assert len(profiles) == 8

    seen_ids = set()
    for p in profiles:
        pid = p["profile_id"]
        assert 0 <= pid <= c["human_profile_max_id"] <= c["pbr_prof_mask"]
        assert pid not in seen_ids, f"Duplicate human profile_id: {pid}"
        seen_ids.add(pid)

        assert p["study_name"] in human_study_names
        assert is_power_of_two(p["bake_size"])
        assert p["bake_size"] == c["human_bake_size"] == 1024
        assert p["toksvig_mips"] == 1
        assert p["lod0_tri_budget"] > 0
        assert p["has_bone_attachment"] in (0, 1)
        if pid == 8:  # XGPU_SCENERY_HUMAN_PILOT_BODY
            assert p["has_bone_attachment"] == 1
        else:
            assert p["has_bone_attachment"] == 0

    assert seen_ids == EXPECTED_HUMAN_PROFILE_IDS


def test_study_manifest_invariants(manifest_data):
    c = manifest_data["constants"]
    studies = manifest_data["studies"]

    assert len(studies) == 37
    assert {s["study_name"] for s in studies} == EXPECTED_STUDIES

    seen_slugs = set()
    seen_names = set()
    by_name = {}
    for s in studies:
        slug = s["asset_slug"]
        name = s["study_name"]
        assert re.fullmatch(r"[a-z0-9-]+", slug), f"Invalid handoff asset_slug: {slug!r}"
        assert slug not in seen_slugs, f"Duplicate asset_slug: {slug!r}"
        assert name not in seen_names, f"Duplicate study_name: {name!r}"
        seen_slugs.add(slug)
        seen_names.add(name)
        by_name[name] = s

        fam = s["scenery_family"]
        assert 1 <= fam <= c["family_max"] <= c["pbr_fam_mask"]

        bucket = s["shade_bucket"]
        assert bucket in EXPECTED_BUCKET_NAMES
        assert bucket == s["computed_bucket"], f"Shade bucket drift for {name!r}"
        assert s["bucket_name"] == EXPECTED_BUCKET_NAMES[bucket]

        mode = s["bake_mode"]
        assert mode in EXPECTED_BAKE_MODES
        assert s["bake_mode_name"] == EXPECTED_BAKE_MODES[mode]

        if mode == 1:  # baked_toksvig
            assert (s["flags"] & FLAG_BAKED_TOKSVIG) != 0
            assert s["bake_slots_reserved"] > 0
            assert s["bake_slots_reserved"] % c["slots_per_bake"] == 0
        else:  # procedural_3d
            assert (s["flags"] & FLAG_BAKED_TOKSVIG) == 0
            assert s["bake_slots_reserved"] == 0

    # Verify key handoff gates match implemented engine features
    assert (by_name["Pelican R6"]["flags"] & (FLAG_DYNAMIC_EMITTER | FLAG_TRANSMISSIVE_ATTACH)) == (
        FLAG_DYNAMIC_EMITTER | FLAG_TRANSMISSIVE_ATTACH
    )
    assert (by_name["Pilot R4"]["flags"] & (FLAG_BONE_ATTACHMENT | FLAG_TRANSMISSIVE_ATTACH | FLAG_BAKED_TOKSVIG)) == (
        FLAG_BONE_ATTACHMENT | FLAG_TRANSMISSIVE_ATTACH | FLAG_BAKED_TOKSVIG
    )
    assert (by_name["Warthog"]["flags"] & FLAG_TRANSMISSIVE_ATTACH) != 0
    assert (by_name["Pickups R3"]["flags"] & FLAG_TRANSMISSIVE_ATTACH) != 0

    # Human study reserved slots must match the 8 Human UV-chart profiles x 2 slots.
    human_study_slots = sum(s["bake_slots_reserved"] for s in studies if s["scenery_family"] == c["family_human"])
    assert human_study_slots == len(manifest_data["human_profiles"]) * c["slots_per_bake"] == 16

    # Master Chief R15 campaign study invariants (family 24, bucket 5 actors_fp, 2048x2048 Track 4 bake = 2 slots).
    chief = by_name["Master Chief R15"]
    assert chief["asset_slug"] == "chief-r15"
    assert chief["scenery_family"] == c["family_chief"] == 24
    assert chief["shade_bucket"] == 5
    assert chief["bake_mode"] == 1
    assert chief["bake_slots_reserved"] == c["chief_bake_count"] * c["slots_per_bake"] == 2
    assert c["chief_bake_size"] == 2048
    assert (chief["flags"] & (FLAG_GEOMETRY_REFINED | FLAG_MULTI_LOD | FLAG_BONE_ATTACHMENT | FLAG_BAKED_TOKSVIG)) == (
        FLAG_GEOMETRY_REFINED | FLAG_MULTI_LOD | FLAG_BONE_ATTACHMENT | FLAG_BAKED_TOKSVIG
    )

    elite = by_name["Covenant Elite R1"]
    assert elite["asset_slug"] == "elite-r1"
    assert elite["scenery_family"] == c["family_elite"] == 27
    assert elite["shade_bucket"] == 5
    assert elite["bake_mode"] == 1
    assert elite["bake_slots_reserved"] == c["elite_bake_count"] * c["slots_per_bake"] == 10
    assert (elite["flags"] & (FLAG_GEOMETRY_REFINED | FLAG_BAKED_TOKSVIG)) == (
        FLAG_GEOMETRY_REFINED | FLAG_BAKED_TOKSVIG
    )

    grunt = by_name["Covenant Grunt R1"]
    assert grunt["asset_slug"] == "grunt-r1"
    assert grunt["scenery_family"] == c["family_grunt"] == 28
    assert grunt["shade_bucket"] == 5
    assert grunt["bake_mode"] == 1
    assert grunt["bake_slots_reserved"] == c["grunt_bake_count"] * c["slots_per_bake"] == 6

    spirit = by_name["Covenant Spirit R1"]
    assert spirit["asset_slug"] == "spirit-r1"
    assert spirit["scenery_family"] == c["family_spirit"] == 21
    assert spirit["shade_bucket"] == 3
    assert spirit["bake_mode"] == 1
    assert spirit["bake_slots_reserved"] == c["spirit_bake_count"] * c["slots_per_bake"] == 2

    flood = by_name["Flood Combat R1"]
    assert flood["asset_slug"] == "flood-r1"
    assert flood["scenery_family"] == c["family_flood"] == 29
    assert flood["shade_bucket"] == 5
    assert flood["bake_mode"] == 1
    assert flood["bake_slots_reserved"] == c["flood_bake_count"] * c["slots_per_bake"] == 4

    hunter = by_name["Covenant Hunter R1"]
    assert hunter["asset_slug"] == "hunter-r1"
    assert hunter["scenery_family"] == c["family_hunter"] == 30
    assert hunter["shade_bucket"] == 5
    assert hunter["bake_mode"] == 1
    assert hunter["bake_slots_reserved"] == c["hunter_bake_count"] * c["slots_per_bake"] == 10

    cov_weapons = by_name["Covenant Weapons R1"]
    assert cov_weapons["asset_slug"] == "cov-weapons-r1"
    assert cov_weapons["scenery_family"] == c["family_cov_weapons"] == 31
    assert cov_weapons["shade_bucket"] == 5
    assert cov_weapons["bake_mode"] == 1
    assert cov_weapons["bake_slots_reserved"] == c["cov_weapons_bake_count"] * c["slots_per_bake"] == 8
    assert (cov_weapons["flags"] & (FLAG_GEOMETRY_REFINED | FLAG_BAKED_TOKSVIG)) == (
        FLAG_GEOMETRY_REFINED | FLAG_BAKED_TOKSVIG
    )

    fp_ar = by_name["MA5B Assault Rifle R1"]
    assert fp_ar["asset_slug"] == "ar-r1"
    assert fp_ar["scenery_family"] == c["family_fp_ar"] == 32
    assert fp_ar["shade_bucket"] == 5
    assert fp_ar["bake_mode"] == 1
    assert fp_ar["bake_slots_reserved"] == c["fp_ar_bake_count"] * c["slots_per_bake"] == 4
    assert (fp_ar["flags"] & (FLAG_GEOMETRY_REFINED | FLAG_BAKED_TOKSVIG)) == (
        FLAG_GEOMETRY_REFINED | FLAG_BAKED_TOKSVIG
    )

    forerunner = by_name["Forerunner Constructs R1"]
    assert forerunner["asset_slug"] == "forerunner-r1"
    assert forerunner["scenery_family"] == c["family_forerunner"] == 33
    assert forerunner["shade_bucket"] == 5
    assert forerunner["bake_mode"] == 1
    assert forerunner["bake_slots_reserved"] == c["forerunner_bake_count"] * c["slots_per_bake"] == 2

    flood_forms = by_name["Flood Remaining Forms R1"]
    assert flood_forms["asset_slug"] == "flood-forms-r1"
    assert flood_forms["scenery_family"] == c["family_flood_forms"] == 34
    assert flood_forms["shade_bucket"] == 5
    assert flood_forms["bake_mode"] == 1
    assert flood_forms["bake_slots_reserved"] == c["flood_forms_bake_count"] * c["slots_per_bake"] == 4

    captain = by_name["Captain Keyes R1"]
    assert captain["asset_slug"] == "captain-r1"
    assert captain["scenery_family"] == c["family_captain"] == 35
    assert captain["shade_bucket"] == 5
    assert captain["bake_mode"] == 1
    assert captain["bake_slots_reserved"] == c["captain_bake_count"] * c["slots_per_bake"] == 2

    bumblebee = by_name["Bumblebee Lifepod R1"]
    assert bumblebee["asset_slug"] == "lifepod-r1"
    assert bumblebee["scenery_family"] == c["family_bumblebee"] == 22
    assert bumblebee["shade_bucket"] == 1
    assert bumblebee["bake_mode"] == 1
    assert bumblebee["bake_slots_reserved"] == c["bumblebee_bake_count"] * c["slots_per_bake"] == 4

    cov_gear = by_name["Covenant Gear R1"]
    assert cov_gear["asset_slug"] == "cov-gear-r1"
    assert cov_gear["scenery_family"] == c["family_cov_gear"] == 36
    assert cov_gear["shade_bucket"] == 5
    assert cov_gear["bake_mode"] == 1
    assert cov_gear["bake_slots_reserved"] == c["cov_gear_bake_count"] * c["slots_per_bake"] == 2

    fp_hands = by_name["Master Chief FP Hands R1"]
    assert fp_hands["asset_slug"] == "fp-hands-r1"
    assert fp_hands["scenery_family"] == c["family_fp_hands"] == 37
    assert fp_hands["shade_bucket"] == 5
    assert fp_hands["bake_mode"] == 1
    assert fp_hands["bake_slots_reserved"] == c["fp_hands_bake_count"] * c["slots_per_bake"] == 2

    magnum = by_name["M6D Magnum R1"]
    assert magnum["asset_slug"] == "magnum-r1"
    assert magnum["scenery_family"] == c["family_magnum"] == 38
    assert magnum["shade_bucket"] == 5
    assert magnum["bake_mode"] == 1
    assert magnum["bake_slots_reserved"] == c["magnum_bake_count"] * c["slots_per_bake"] == 4

    unsc_arsenal = by_name["UNSC Heavy Arsenal R1"]
    assert unsc_arsenal["asset_slug"] == "unsc-arsenal-r1"
    assert unsc_arsenal["scenery_family"] == c["family_unsc_arsenal"] == 39
    assert unsc_arsenal["shade_bucket"] == 5
    assert unsc_arsenal["bake_mode"] == 1
    assert unsc_arsenal["bake_slots_reserved"] == c["unsc_arsenal_bake_count"] * c["slots_per_bake"] == 12

    specials = by_name["Specials Pack R1"]
    assert specials["asset_slug"] == "specials-r1"
    assert specials["scenery_family"] == c["family_specials"] == 40
    assert specials["shade_bucket"] == 5
    assert specials["bake_mode"] == 1
    assert specials["bake_slots_reserved"] == c["specials_bake_count"] * c["slots_per_bake"] == 6

    objectives = by_name["Objectives & Supplies R1"]
    assert objectives["asset_slug"] == "objectives-r1"
    assert objectives["scenery_family"] == c["family_objectives"] == 41
    assert objectives["shade_bucket"] == 5
    assert objectives["bake_mode"] == 1
    assert objectives["bake_slots_reserved"] == c["objectives_bake_count"] * c["slots_per_bake"] == 8

    landmarks = by_name["Campaign Landmarks R1"]
    assert landmarks["asset_slug"] == "landmarks-r1"
    assert landmarks["scenery_family"] == c["family_landmarks"] == 42
    assert landmarks["shade_bucket"] == 5
    assert landmarks["bake_mode"] == 1
    assert landmarks["bake_slots_reserved"] == c["landmarks_bake_count"] * c["slots_per_bake"] == 8

    ship_interiors = by_name["Covenant Ship Interiors R1"]
    assert ship_interiors["asset_slug"] == "ship-interiors-r1"
    assert ship_interiors["scenery_family"] == c["family_ship_interiors"] == 43
    assert ship_interiors["shade_bucket"] == 5
    assert ship_interiors["bake_mode"] == 1
    assert ship_interiors["bake_slots_reserved"] == c["ship_interiors_bake_count"] * c["slots_per_bake"] == 6

    arena_props = by_name["Arena Props R1"]
    assert arena_props["asset_slug"] == "arena-props-r1"
    assert arena_props["scenery_family"] == c["family_arena_props"] == 44
    assert arena_props["shade_bucket"] == 5
    assert arena_props["bake_mode"] == 0
    assert arena_props["bake_slots_reserved"] == 0

    finale = by_name["Campaign Finale R1"]
    assert finale["asset_slug"] == "finale-r1"
    assert finale["scenery_family"] == c["family_finale"] == 45
    assert finale["shade_bucket"] == 5
    assert finale["bake_mode"] == 1
    assert finale["bake_slots_reserved"] == c["finale_bake_count"] * c["slots_per_bake"] == 8


def test_track4_bindless_slot_budget(manifest_data):
    c = manifest_data["constants"]
    bakes = manifest_data["bakes"]
    profiles = manifest_data["human_profiles"]

    # Match xgpu_vulkan_rt.c host bindless texture pool [640..1023] = 384 slots.
    rt_src = (VULKAN_DIR / "xgpu_vulkan_rt.c").read_text()
    m_first = re.search(r"#define\s+RT_HOST_TEX_FIRST\s+(\d+)u", rt_src)
    assert m_first is not None
    assert int(m_first.group(1)) == c["bindless_first"] == 640
    assert c["bindless_last"] - c["bindless_first"] + 1 == c["bindless_budget"] == 384
    assert c["slots_per_bake"] == 2

    fp_slots = len(bakes) * c["slots_per_bake"]
    human_slots = len(profiles) * c["slots_per_bake"]
    chief_slots = c["chief_bake_count"] * c["slots_per_bake"]
    elite_slots = c["elite_bake_count"] * c["slots_per_bake"]
    grunt_slots = c["grunt_bake_count"] * c["slots_per_bake"]
    spirit_slots = c["spirit_bake_count"] * c["slots_per_bake"]
    flood_slots = c["flood_bake_count"] * c["slots_per_bake"]
    hunter_slots = c["hunter_bake_count"] * c["slots_per_bake"]
    cov_weapons_slots = c["cov_weapons_bake_count"] * c["slots_per_bake"]
    fp_ar_slots = c["fp_ar_bake_count"] * c["slots_per_bake"]
    forerunner_slots = c["forerunner_bake_count"] * c["slots_per_bake"]
    flood_forms_slots = c["flood_forms_bake_count"] * c["slots_per_bake"]
    captain_slots = c["captain_bake_count"] * c["slots_per_bake"]
    bumblebee_slots = c["bumblebee_bake_count"] * c["slots_per_bake"]
    cov_gear_slots = c["cov_gear_bake_count"] * c["slots_per_bake"]
    fp_hands_slots = c["fp_hands_bake_count"] * c["slots_per_bake"]
    magnum_slots = c["magnum_bake_count"] * c["slots_per_bake"]
    unsc_arsenal_slots = c["unsc_arsenal_bake_count"] * c["slots_per_bake"]
    specials_slots = c["specials_bake_count"] * c["slots_per_bake"]
    objectives_slots = c["objectives_bake_count"] * c["slots_per_bake"]
    landmarks_slots = c["landmarks_bake_count"] * c["slots_per_bake"]
    ship_interiors_slots = c["ship_interiors_bake_count"] * c["slots_per_bake"]
    finale_slots = c["finale_bake_count"] * c["slots_per_bake"]
    total_slots = (
        fp_slots
        + human_slots
        + chief_slots
        + elite_slots
        + grunt_slots
        + spirit_slots
        + flood_slots
        + hunter_slots
        + cov_weapons_slots
        + fp_ar_slots
        + forerunner_slots
        + flood_forms_slots
        + captain_slots
        + bumblebee_slots
        + cov_gear_slots
        + fp_hands_slots
        + magnum_slots
        + unsc_arsenal_slots
        + specials_slots
        + objectives_slots
        + landmarks_slots
        + ship_interiors_slots
        + finale_slots
    )
    assert total_slots == 178
    assert total_slots <= c["bindless_budget"], (
        f"Track 4 bindless slot overflow: {total_slots} > {c['bindless_budget']}"
    )


def test_glsl_bucket_and_family_parity(manifest_data):
    """Verify shade bucket IDs & family IDs match lt/scenery_dispatch.glsl."""
    dispatch_glsl = (VULKAN_DIR / "lt" / "scenery_dispatch.glsl").read_text()
    scenery_h = (VULKAN_DIR / "xgpu_vulkan_scenery.h").read_text()

    glsl_buckets = dict(
        re.findall(r"#define\s+SCENERY_SHADE_BUCKET_([A-Z_]+)\s+(\d+)u", dispatch_glsl)
    )
    assert glsl_buckets == {
        "TERRAIN": "0",
        "VEHICLES_UNSC": "1",
        "VEHICLES_COV_LIGHT": "2",
        "VEHICLES_COV_HEAVY": "3",
        "PROPS_COV": "4",
        "ACTORS_FP": "5",
        "ARCH": "7",
    }

    c_fams = {
        k: int(v)
        for k, v in re.findall(r"#define\s+XGPU_SCENERY_FAMILY_([A-Z0-9_]+)\s+(\d+)u", scenery_h)
        if k not in ("SHIFT", "MASK")
    }
    glsl_fams = {
        k: int(v)
        for k, v in re.findall(r"#define\s+PT_MAT_SCENERY_FAMILY_([A-Z0-9_]+)\s+(\d+)u", dispatch_glsl)
        if k not in ("SHIFT", "MASK")
    }
    assert c_fams == glsl_fams
    assert max(c_fams.values()) == manifest_data["constants"]["family_max"]


def test_consumers_use_single_source_of_truth():
    """Ensure surface_synth.c and lt2_materials.c consume xgpu_vulkan_asset_manifest.h with zero drift."""
    synth_src = (VULKAN_DIR / "xgpu_vulkan_surface_synth.c").read_text()
    mats_src = (VULKAN_DIR / "xgpu_vulkan_lt2_materials.c").read_text()

    assert '#include "xgpu_vulkan_asset_manifest.h"' in synth_src
    assert "struct surface_recipe_desc" not in synth_src
    assert "static const struct surface_recipe_desc surface_recipes[]" not in synth_src
    assert "xgpu_asset_bake_manifest" in synth_src
    assert "xgpu_asset_manifest_find_human_profile" in synth_src

    assert '#include "xgpu_vulkan_asset_manifest.h"' in mats_src
    assert "_Static_assert(" in mats_src
    assert "xgpu_asset_study_manifest" in mats_src
