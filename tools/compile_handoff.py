#!/usr/bin/env python3
"""Build-time handoff.json Asset Compiler & Validator (Wave 20A).

Validates Astra study handoff.json files against docs/asset-handoff-spec.md and
compiles them into:
  1. Deterministic little-endian binary manifests (.h1h, magic "H1HM") for
     zero-parsing runtime ingestion (HALO_HANDOFF_DIR hot overrides).
  2. Clean C11 static table headers (rt_handoff_builtin.inc) for built-in
     approved assets (Chief R15 + Wave 17D migrated actors/vehicles).

CLI:
  python3 tools/compile_handoff.py input.json --check
  python3 tools/compile_handoff.py input.json --out-bin out.h1h
  python3 tools/compile_handoff.py input.json ... --out-c rt_handoff_builtin.inc
  python3 tools/compile_handoff.py --emit-builtin port/linux/vulkan/rt_handoff_builtin.inc
  python3 tools/compile_handoff.py --dump out.h1h
"""

from __future__ import annotations

import argparse
import json
import math
import re
import struct
import sys
import zlib
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple

# ---------- Binary ABI constants (must match port/linux/vulkan/rt_handoff_manifest.h) ----------

MAGIC = b"H1HM"
FORMAT_VERSION_V1 = 1
FORMAT_VERSION = 2
LOD_TIERS = 4
UNASSIGNED_U32 = 0xFFFFFFFF

VARIANT_ANY = 0
VARIANT_CAMPAIGN = 1
VARIANT_MULTIPLAYER = 2
VARIANT_MENU = 3
VARIANT_FIRST_PERSON = 4

VARIANT_NAMES = {
    "any": VARIANT_ANY,
    "default": VARIANT_ANY,
    "campaign": VARIANT_CAMPAIGN,
    "sp": VARIANT_CAMPAIGN,
    "multiplayer": VARIANT_MULTIPLAYER,
    "mp": VARIANT_MULTIPLAYER,
    "menu": VARIANT_MENU,
    "first_person": VARIANT_FIRST_PERSON,
    "first-person": VARIANT_FIRST_PERSON,
    "fp": VARIANT_FIRST_PERSON,
}
VARIANT_TO_STR = {
    VARIANT_ANY: "any",
    VARIANT_CAMPAIGN: "campaign",
    VARIANT_MULTIPLAYER: "multiplayer",
    VARIANT_MENU: "menu",
    VARIANT_FIRST_PERSON: "first_person",
}

QUALITY_DISTANCE_TIERED = 0
QUALITY_FIXED_NEAR = 1
QUALITY_FIXED_COMPACT = 2

QUALITY_NAMES = {
    "distance_tiered": QUALITY_DISTANCE_TIERED,
    "tiered": QUALITY_DISTANCE_TIERED,
    "fixed_near": QUALITY_FIXED_NEAR,
    "near": QUALITY_FIXED_NEAR,
    "fixed_compact": QUALITY_FIXED_COMPACT,
    "compact": QUALITY_FIXED_COMPACT,
}
QUALITY_TO_STR = {
    QUALITY_DISTANCE_TIERED: "distance_tiered",
    QUALITY_FIXED_NEAR: "fixed_near",
    QUALITY_FIXED_COMPACT: "fixed_compact",
}

TIER_NEAR = 0
TIER_MID = 1
TIER_CROWD = 2
TIER_FAR = 3
TIER_COMPACT = 4

TIER_TO_STR = {
    TIER_NEAR: "Near",
    TIER_MID: "Mid",
    TIER_CROWD: "Crowd",
    TIER_FAR: "Far",
    TIER_COMPACT: "Compact",
}

CAT_OTHER = 0
CAT_ACTOR = 1
CAT_VEHICLE = 2
CAT_WEAPON = 3
CAT_SCENERY = 4
CAT_ENVIRONMENT = 5

CATEGORY_NAMES = {
    "other": CAT_OTHER,
    "actor": CAT_ACTOR,
    "character": CAT_ACTOR,
    "vehicle": CAT_VEHICLE,
    "weapon": CAT_WEAPON,
    "scenery": CAT_SCENERY,
    "prop": CAT_SCENERY,
    "environment": CAT_ENVIRONMENT,
}
CATEGORY_TO_STR = {
    CAT_OTHER: "other",
    CAT_ACTOR: "actor",
    CAT_VEHICLE: "vehicle",
    CAT_WEAPON: "weapon",
    CAT_SCENERY: "scenery",
    CAT_ENVIRONMENT: "environment",
}

RECIPE_KINDS = {
    "none": 0,
    "chief_r15": 1,
    "chief": 1,
    "marine_armored": 2,
    "marine_field": 3,
    "crewman": 4,
    "pilot_r4": 5,
    "pilot": 5,
    "jackal_r4": 6,
    "jackal": 6,
    "warthog_r8": 7,
    "warthog": 7,
    "pelican_r6": 8,
    "pelican": 8,
    "fp_sniper": 9,
    "fp_sniper_legacy": 9,
    "fp_plasma_rifle": 10,
    "fp_plasma_pistol": 11,
    "fp_needler": 12,
    "fp_assault_rifle": 13,
    "fp_pistol": 14,
    "fp_pistol_legacy": 14,
    "fp_shotgun": 15,
    "fp_rocket_launcher": 16,
    "fp_cyborg_hands": 17,
    "generic_pn": 18,
    "generic_bevel": 19,
    "generic_relief": 20,
    "pistol_r42": 21,
    "sniper_r9": 22,
    "ghost_r7": 23,
    "ghost": 23,
}
RECIPE_TO_STR = {
    0: "none",
    1: "chief_r15",
    2: "marine_armored",
    3: "marine_field",
    4: "crewman",
    5: "pilot_r4",
    6: "jackal_r4",
    7: "warthog_r8",
    8: "pelican_r6",
    9: "fp_sniper",
    10: "fp_plasma_rifle",
    11: "fp_plasma_pistol",
    12: "fp_needler",
    13: "fp_assault_rifle",
    14: "fp_pistol",
    15: "fp_shotgun",
    16: "fp_rocket_launcher",
    17: "fp_cyborg_hands",
    18: "generic_pn",
    19: "generic_bevel",
    20: "generic_relief",
    21: "pistol_r42",
    22: "sniper_r9",
    23: "ghost_r7",
}

GENERIC_RECIPE_KINDS = frozenset({
    RECIPE_KINDS["generic_pn"],
    RECIPE_KINDS["generic_bevel"],
    RECIPE_KINDS["generic_relief"],
})

# Dedicated native host dispatch table (must stay in sync with
# rt_handoff_has_provider() and rt_mesh_refine_has_dedicated_dispatch()).
# Values are allowed recipe_version sets, or None for unversioned dedicated recipes.
REGISTERED_DEDICATED_PROVIDERS: Dict[int, Optional[frozenset]] = {
    1: frozenset({0, 15}),   # chief_r15
    2: None,                 # marine_armored
    3: None,                 # marine_field
    4: None,                 # crewman
    5: None,                 # pilot_r4
    6: None,                 # jackal_r4
    7: None,                 # warthog_r8
    8: None,                 # pelican_r6
    9: None,                 # fp_sniper_legacy
    10: None,                # fp_plasma_rifle
    11: None,                # fp_plasma_pistol
    12: None,                # fp_needler
    13: None,                # fp_assault_rifle
    14: None,                # fp_pistol_legacy
    15: None,                # fp_shotgun
    16: None,                # fp_rocket_launcher
    17: None,                # fp_cyborg_hands
    21: frozenset({42}),     # pistol_r42
    22: frozenset({9}),      # sniper_r9
    23: frozenset({0, 7}),   # ghost_r7
}

# Required feature groups enforced when manifest.required_features is declared
# (or for versioned authored dedicated providers that must never silently omit pieces).
REQUIRED_FEATURE_GROUPS_BY_RECIPE: Dict[int, Tuple[str, ...]] = {
    22: ("scope_shell", "rear_faceplate", "machined_wheel", "joint_seals", "side_window"),
    23: ("hull_grooves", "cockpit_saddle", "drive_hub"),
}

ASSET_CAMPAIGN_ONLY = 1 << 0
ASSET_REQUIRES_SKINNED = 1 << 1
ASSET_FAR_ENABLED = 1 << 2
ASSET_FALLBACK_CROWD = 1 << 3
ASSET_NO_GENERIC_BEVEL = 1 << 4
ASSET_RIGID_SPLIT_ALLOWED = 1 << 5
ASSET_MP_CHANGE_COLOR = 1 << 6
ASSET_PROVIDER_LAYOUT = 1 << 7
ASSET_ROUTE_DEDICATED = 1 << 8
ASSET_ROUTE_GENERIC = 1 << 9

ATLAS_COORD_NONE = 0
ATLAS_COORD_MIN_MAX_P = 1
ATLAS_COORD_SIGNED_UV512 = 2
ATLAS_COORD_PROVIDER_DEFINED = 3

ATLAS_COORD_TO_STR = {
    ATLAS_COORD_NONE: "none",
    ATLAS_COORD_MIN_MAX_P: "min_max_p",
    ATLAS_COORD_SIGNED_UV512: "signed_uv512",
    ATLAS_COORD_PROVIDER_DEFINED: "provider_defined",
}

CHART_TOP_LEFT_ORIGIN = 1 << 0
CHART_NEGATIVE_U_GRID = 1 << 1
CHART_ZONE35_RIGHT_HALF = 1 << 2
CHART_POSITIVE_BRANCH = 1 << 3
CHART_OPTIC_INSERT = 1 << 4
CHART_SHARED_CHART_ID = 1 << 5

CORR_NONE = 0
CORR_PER_CORNER_BARY = 1 << 0
CORR_FEATURE_LOCAL_UV = 1 << 1
CORR_SPANNING_MARKED = 1 << 2

RPART_HAS_UV_SHA256 = 1 << 0
RPART_HAS_SOURCE_SHA256 = 1 << 1
RPART_HAS_PROTECTED_CRC = 1 << 2
RPART_HAS_SHADER_TAG = 1 << 3

BATCH_RIGID = 1 << 0
BATCH_HAS_SCALE = 1 << 1
BATCH_TIER_COMPACT = 1 << 2
BATCH_OPTIONAL_SPLIT = 1 << 3

OPTIC_NONE = 0
OPTIC_TWO_INTERFACE_INSERT = 1
OPTIC_ANALYTICAL_SIDE_WINDOW = 2
OPTIC_LIVE_GAUGE = 3
OPTIC_LIVE_WAVEFORM_HOOK = 4
OPTIC_TRANSMISSIVE_VISOR = 5

OPTIC_KIND_NAMES = {
    "none": OPTIC_NONE,
    "two_interface_insert": OPTIC_TWO_INTERFACE_INSERT,
    "two_interface_reflex": OPTIC_TWO_INTERFACE_INSERT,
    "analytical_side_window": OPTIC_ANALYTICAL_SIDE_WINDOW,
    "live_gauge": OPTIC_LIVE_GAUGE,
    "live_waveform_hook": OPTIC_LIVE_WAVEFORM_HOOK,
    "transmissive_visor": OPTIC_TRANSMISSIVE_VISOR,
}
OPTIC_KIND_TO_STR = {
    OPTIC_NONE: "none",
    OPTIC_TWO_INTERFACE_INSERT: "two_interface_insert",
    OPTIC_ANALYTICAL_SIDE_WINDOW: "analytical_side_window",
    OPTIC_LIVE_GAUGE: "live_gauge",
    OPTIC_LIVE_WAVEFORM_HOOK: "live_waveform_hook",
    OPTIC_TRANSMISSIVE_VISOR: "transmissive_visor",
}

OPTIC_HOOK_TWO_INTERFACE = 1 << 0
OPTIC_HOOK_SEALED_ANALYTICAL = 1 << 1
OPTIC_HOOK_LIVE_GAME_STATE = 1 << 2
OPTIC_HOOK_SEPARATE_DRAW = 1 << 3
OPTIC_HOOK_HAS_ABSORPTION = 1 << 4
OPTIC_HOOK_EMBEDDED_CHARTS = 1 << 5

GATE_BITS = {
    "materials": 1 << 0,
    "bake_textures": 1 << 1,
    "geometry_refinement": 1 << 2,
    "transmissive_attachments": 1 << 3,
    "dynamic_emitters": 1 << 4,
    "lod_tiers": 1 << 5,
    "in_game_verification": 1 << 6,
}

LOD_ENABLED = 1 << 0
LOD_HAS_UV_HASH = 1 << 1
LOD_TEST_ONLY = 1 << 2

BAKE_ENABLED = 1 << 0
BAKE_TOKSVIG_MIPS = 1 << 1
BAKE_EDGE_MASK = 1 << 2
BAKE_SKIN_SSS = 1 << 3

PACK_NONE = 0
PACK_TRACK4_STD = 1
PACK_CHIEF_ATLAS = 2
PACK_HUMAN_SSS = 3
PACK_WEAPON_ATLAS = 4

PACK_NAMES = {
    "none": PACK_NONE,
    "track4_std": PACK_TRACK4_STD,
    "chief_atlas": PACK_CHIEF_ATLAS,
    "human_sss": PACK_HUMAN_SSS,
    "weapon_atlas": PACK_WEAPON_ATLAS,
}

MAT_HAS_ALBEDO_TINT = 1 << 0
MAT_HAS_ROUGHNESS = 1 << 1
MAT_HAS_METALNESS = 1 << 2
MAT_HAS_F0 = 1 << 3
MAT_HAS_COAT = 1 << 4
MAT_HAS_SHEEN = 1 << 5
MAT_HAS_IOR = 1 << 6
MAT_HAS_TRANSMISSION = 1 << 7
MAT_HAS_SSS = 1 << 8
MAT_HAS_EMISSION = 1 << 9
MAT_TWO_SIDED = 1 << 10
MAT_FOLIAGE = 1 << 11
MAT_ALPHA_TESTED = 1 << 12
MAT_GLASS_DIELECTRIC = 1 << 13
MAT_IS_CONDUCTOR = 1 << 14
MAT_DISABLE_LEGACY_RELIEF = 1 << 15
MAT_CAMPAIGN_ONLY = 1 << 16
MAT_ZONE_ONLY = 1 << 17
MAT_HAS_GRAZING_RGB = 1 << 18
MAT_HAS_UV_GUTTER = 1 << 19

EMITTER_POINT = 0
EMITTER_DISK = 1
EMITTER_RECTANGLE = 2
EMITTER_CAPSULE = 3

EMITTER_SHAPES = {
    "point": EMITTER_POINT,
    "disk": EMITTER_DISK,
    "rectangle": EMITTER_RECTANGLE,
    "rect": EMITTER_RECTANGLE,
    "capsule": EMITTER_CAPSULE,
}
EMITTER_SHAPE_TO_STR = {
    EMITTER_POINT: "point",
    EMITTER_DISK: "disk",
    EMITTER_RECTANGLE: "rectangle",
    EMITTER_CAPSULE: "capsule",
}

ATTACH_RIGID = 1 << 0
ATTACH_TRANSMISSIVE = 1 << 1
ATTACH_HAS_XFORM = 1 << 2

# Canonical foliage thin-sheet transmission shares (docs/asset-handoff-spec.md Section 3)
FOLIAGE_SPECIES_TRANSMISSION = {
    "grass": 0.24,
    "shrub": 0.16,
    "palm_frond": 0.12,
    "pine_needle": 0.06,
}

# Canonical human skin SSS defaults (docs/asset-handoff-spec.md Section 3)
SKIN_SSS_DEFAULT_BLEND = 0.25
SKIN_SSS_DEFAULT_DIFFUSION_MM = (1.0, 0.45, 0.25)

# Binary struct formats matching port/linux/vulkan/rt_handoff_manifest.h
FILE_HEADER_V1_FMT = "<4s15I"
FILE_HEADER_FMT = "<4s31I"
LOD_TIER_FMT = "<6I8f2I32s"
BAKE_SPEC_FMT = "<8I3f5I"
ASSET_HEAD_FMT = "<64s128s96s96s48s16s16I"
ASSET_V2_TAIL_FMT = "<24I"
MATERIAL_FMT = "<128s48s4I32f"
EMITTER_FMT = "<40s3I19f"
ATTACHMENT_FMT = "<32s40s6I17f7I"
UV_RECT_FMT = "<32s4I4f"
ATLAS_CHART_FMT = "<32s32s8I12f4I"
RETAIL_PART_FMT = "<128s8I32s32s"
RIGID_BATCH_FMT = "<40s8If5I"
OPTIC_FMT = "<32s40s6I10f6I"

assert struct.calcsize(FILE_HEADER_V1_FMT) == 64
assert struct.calcsize(FILE_HEADER_FMT) == 128
assert struct.calcsize(LOD_TIER_FMT) == 96
assert struct.calcsize(BAKE_SPEC_FMT) == 64
assert struct.calcsize(ASSET_HEAD_FMT) == 512
assert struct.calcsize(ASSET_V2_TAIL_FMT) == 96
assert struct.calcsize(ASSET_HEAD_FMT) + struct.calcsize(BAKE_SPEC_FMT) + 4 * struct.calcsize(LOD_TIER_FMT) == 960
assert (
    struct.calcsize(ASSET_HEAD_FMT)
    + struct.calcsize(BAKE_SPEC_FMT)
    + 4 * struct.calcsize(LOD_TIER_FMT)
    + struct.calcsize(ASSET_V2_TAIL_FMT)
    + struct.calcsize(LOD_TIER_FMT)
    == 1152
)
assert struct.calcsize(MATERIAL_FMT) == 320
assert struct.calcsize(EMITTER_FMT) == 128
assert struct.calcsize(ATTACHMENT_FMT) == 192
assert struct.calcsize(UV_RECT_FMT) == 64
assert struct.calcsize(ATLAS_CHART_FMT) == 160
assert struct.calcsize(RETAIL_PART_FMT) == 224
assert struct.calcsize(RIGID_BATCH_FMT) == 96
assert struct.calcsize(OPTIC_FMT) == 160


class HandoffValidationError(ValueError):
    """Raised when a handoff.json violates the schema contract."""

    def __init__(self, errors: Sequence[str]):
        self.errors = list(errors)
        super().__init__("\n".join(self.errors))


# ---------- Compiled IR Dataclasses ----------


@dataclass
class LodTierSpec:
    flags: int = 0
    target_tris: int = 0
    target_verts: int = 0
    stock_min_tris: int = 0
    pn_subdiv_mode: int = 0
    pn_max_tris: int = 0
    max_error_wu: float = 0.0
    min_area_ratio: float = 0.0
    crease_angle_deg: float = 0.0
    param_waist: float = 0.0
    param_collar: float = 0.0
    param_joint: float = 0.0
    param_crown: float = 0.0
    param_intakes: float = 0.0
    source_uv_sha256: bytes = b"\x00" * 32

    def pack(self) -> bytes:
        return struct.pack(
            LOD_TIER_FMT,
            self.flags,
            self.target_tris,
            self.target_verts,
            self.stock_min_tris,
            self.pn_subdiv_mode,
            self.pn_max_tris,
            self.max_error_wu,
            self.min_area_ratio,
            self.crease_angle_deg,
            self.param_waist,
            self.param_collar,
            self.param_joint,
            self.param_crown,
            self.param_intakes,
            0,
            0,
            self.source_uv_sha256,
        )


@dataclass
class BakeSpec:
    flags: int = 0
    target_width: int = 0
    target_height: int = 0
    study_width: int = 0
    study_height: int = 0
    atlas_width: int = 0
    atlas_height: int = 0
    channel_packing: int = PACK_NONE
    physical_detail_scale: float = 0.0
    retail_uv_scale: Tuple[float, float] = (1.0, 1.0)
    gutter_band_count: int = 0

    def pack(self) -> bytes:
        return struct.pack(
            BAKE_SPEC_FMT,
            self.flags,
            self.target_width,
            self.target_height,
            self.study_width,
            self.study_height,
            self.atlas_width,
            self.atlas_height,
            self.channel_packing,
            self.physical_detail_scale,
            self.retail_uv_scale[0],
            self.retail_uv_scale[1],
            self.gutter_band_count,
            0,
            0,
            0,
            0,
        )


@dataclass
class MaterialRecord:
    shader_tag: str = ""
    zone_name: str = ""
    asset_index: int = 0
    flags: int = 0
    profile_id: int = UNASSIGNED_U32
    study_zone_id: int = UNASSIGNED_U32
    albedo_tint: Tuple[float, float, float] = (1.0, 1.0, 1.0)
    raw_diffuse_weight: float = 0.0
    roughness_min: float = 0.0
    roughness_max: float = 0.0
    metalness_min: float = 0.0
    metalness_max: float = 0.0
    f0_rgb: Tuple[float, float, float] = (0.04, 0.04, 0.04)
    grazing_rgb: Tuple[float, float, float] = (1.0, 1.0, 1.0)
    coat: float = 0.0
    sheen: float = 0.0
    ior: float = 1.5
    transmission_share: float = 0.0
    sss_blend: float = 0.0
    sss_diffusion_mm: Tuple[float, float, float] = (0.0, 0.0, 0.0)
    emission_rgb: Tuple[float, float, float] = (0.0, 0.0, 0.0)
    uv_gutter_center: Tuple[float, float] = (0.0, 0.0)

    def pack(self) -> bytes:
        return struct.pack(
            MATERIAL_FMT,
            _fixed_str(self.shader_tag, 128),
            _fixed_str(self.zone_name, 48),
            self.asset_index,
            self.flags,
            self.profile_id,
            self.study_zone_id,
            self.albedo_tint[0],
            self.albedo_tint[1],
            self.albedo_tint[2],
            self.raw_diffuse_weight,
            self.roughness_min,
            self.roughness_max,
            self.metalness_min,
            self.metalness_max,
            self.f0_rgb[0],
            self.f0_rgb[1],
            self.f0_rgb[2],
            self.grazing_rgb[0],
            self.grazing_rgb[1],
            self.grazing_rgb[2],
            self.coat,
            self.sheen,
            self.ior,
            self.transmission_share,
            self.sss_blend,
            self.sss_diffusion_mm[0],
            self.sss_diffusion_mm[1],
            self.sss_diffusion_mm[2],
            self.emission_rgb[0],
            self.emission_rgb[1],
            self.emission_rgb[2],
            self.uv_gutter_center[0],
            self.uv_gutter_center[1],
            0.0,
            0.0,
            0.0,
            0.0,
            0.0,
        )


@dataclass
class EmitterRecord:
    bone_name: str = ""
    asset_index: int = 0
    shape: int = EMITTER_POINT
    flags: int = 0
    center: Tuple[float, float, float] = (0.0, 0.0, 0.0)
    long_axis: Tuple[float, float, float] = (1.0, 0.0, 0.0)
    emission_normal: Tuple[float, float, float] = (0.0, 0.0, -1.0)
    half_length: float = 0.0
    half_width: float = 0.0
    radius: float = 0.0
    hull_clearance: float = 0.0
    reach: float = 0.0
    inner_cone_cos: float = -1.0
    outer_cone_cos: float = -1.0
    power_rgb: Tuple[float, float, float] = (0.0, 0.0, 0.0)

    def pack(self) -> bytes:
        return struct.pack(
            EMITTER_FMT,
            _fixed_str(self.bone_name, 40),
            self.asset_index,
            self.shape,
            self.flags,
            self.center[0],
            self.center[1],
            self.center[2],
            self.long_axis[0],
            self.long_axis[1],
            self.long_axis[2],
            self.emission_normal[0],
            self.emission_normal[1],
            self.emission_normal[2],
            self.half_length,
            self.half_width,
            self.radius,
            self.hull_clearance,
            self.reach,
            self.inner_cone_cos,
            self.outer_cone_cos,
            self.power_rgb[0],
            self.power_rgb[1],
            self.power_rgb[2],
        )


@dataclass
class AttachmentRecord:
    name: str = ""
    bone_name: str = ""
    asset_index: int = 0
    flags: int = 0
    tri_budget: Tuple[int, int, int, int] = (0, 0, 0, 0)
    transform_rows: Tuple[float, ...] = (
        1.0, 0.0, 0.0,
        0.0, 1.0, 0.0,
        0.0, 0.0, 1.0,
        0.0, 0.0, 0.0,
    )
    ior: float = 1.5
    roughness: float = 0.0
    tint_rgb: Tuple[float, float, float] = (1.0, 1.0, 1.0)

    def pack(self) -> bytes:
        return struct.pack(
            ATTACHMENT_FMT,
            _fixed_str(self.name, 32),
            _fixed_str(self.bone_name, 40),
            self.asset_index,
            self.flags,
            self.tri_budget[0],
            self.tri_budget[1],
            self.tri_budget[2],
            self.tri_budget[3],
            *self.transform_rows,
            self.ior,
            self.roughness,
            self.tint_rgb[0],
            self.tint_rgb[1],
            self.tint_rgb[2],
            0, 0, 0, 0, 0, 0, 0,
        )


@dataclass
class UvRectRecord:
    zone_name: str = ""
    asset_index: int = 0
    priority: int = 0
    chart_id: int = UNASSIGNED_U32
    study_zone_id: int = UNASSIGNED_U32
    u_min: float = 0.0
    v_min: float = 0.0
    u_max: float = 0.0
    v_max: float = 0.0

    def pack(self) -> bytes:
        return struct.pack(
            UV_RECT_FMT,
            _fixed_str(self.zone_name, 32),
            self.asset_index,
            self.priority,
            self.chart_id,
            self.study_zone_id,
            self.u_min,
            self.v_min,
            self.u_max,
            self.v_max,
        )


@dataclass
class AtlasChartRecord:
    zone_name: str = ""
    bone_name: str = ""
    asset_index: int = 0
    part_id: int = 0
    chart_id: int = 0
    material_idx: int = 0
    coord_mode: int = ATLAS_COORD_NONE
    zone_id: int = UNASSIGNED_U32
    flags: int = 0
    gutter_px: int = 0
    u0: float = 0.0
    v0: float = 0.0
    u1: float = 0.0
    v1: float = 0.0
    src_min: Tuple[float, float] = (0.0, 0.0)
    src_max: Tuple[float, float] = (0.0, 0.0)
    origin: Tuple[float, float] = (0.0, 0.0)
    scale: Tuple[float, float] = (0.0, 0.0)

    def pack(self) -> bytes:
        return struct.pack(
            ATLAS_CHART_FMT,
            _fixed_str(self.zone_name, 32),
            _fixed_str(self.bone_name, 32),
            self.asset_index,
            self.part_id,
            self.chart_id,
            self.material_idx,
            self.coord_mode,
            self.zone_id,
            self.flags,
            self.gutter_px,
            self.u0,
            self.v0,
            self.u1,
            self.v1,
            self.src_min[0],
            self.src_min[1],
            self.src_max[0],
            self.src_max[1],
            self.origin[0],
            self.origin[1],
            self.scale[0],
            self.scale[1],
            0, 0, 0, 0,
        )


@dataclass
class RetailPartRecord:
    shader_tag: str = ""
    asset_index: int = 0
    part_id: int = 0
    retail_lod: int = 0
    vertex_count: int = 0
    tri_count: int = 0
    protected_face_count: int = 0
    protected_face_crc: int = 0
    flags: int = 0
    uv_sha256: bytes = b"\x00" * 32
    source_sha256: bytes = b"\x00" * 32

    def pack(self) -> bytes:
        return struct.pack(
            RETAIL_PART_FMT,
            _fixed_str(self.shader_tag, 128),
            self.asset_index,
            self.part_id,
            self.retail_lod,
            self.vertex_count,
            self.tri_count,
            self.protected_face_count,
            self.protected_face_crc,
            self.flags,
            self.uv_sha256,
            self.source_sha256,
        )


@dataclass
class RigidBatchRecord:
    node_name: str = ""
    asset_index: int = 0
    part_id: int = 0
    material_idx: int = 0
    node_index: int = 0
    node_name_hash: int = 0
    rigid_flag: int = 0
    vertex_count: int = 0
    tri_count: int = 0
    scale_hint: float = 1.0

    def pack(self) -> bytes:
        return struct.pack(
            RIGID_BATCH_FMT,
            _fixed_str(self.node_name, 40),
            self.asset_index,
            self.part_id,
            self.material_idx,
            self.node_index,
            self.node_name_hash,
            self.rigid_flag,
            self.vertex_count,
            self.tri_count,
            self.scale_hint,
            0, 0, 0, 0, 0,
        )


@dataclass
class OpticRecord:
    name: str = ""
    mount_node: str = ""
    asset_index: int = 0
    optic_kind: int = OPTIC_NONE
    mount_node_index: int = UNASSIGNED_U32
    part_id: int = UNASSIGNED_U32
    chart_id: int = UNASSIGNED_U32
    hook_flags: int = 0
    ior: float = 1.5
    roughness: float = 0.0
    f0: float = 0.04
    thickness: float = 0.0
    tint: Tuple[float, float, float] = (1.0, 1.0, 1.0)
    absorption_rgb: Tuple[float, float, float] = (0.0, 0.0, 0.0)

    def pack(self) -> bytes:
        return struct.pack(
            OPTIC_FMT,
            _fixed_str(self.name, 32),
            _fixed_str(self.mount_node, 40),
            self.asset_index,
            self.optic_kind,
            self.mount_node_index,
            self.part_id,
            self.chart_id,
            self.hook_flags,
            self.ior,
            self.roughness,
            self.f0,
            self.thickness,
            self.tint[0],
            self.tint[1],
            self.tint[2],
            self.absorption_rgb[0],
            self.absorption_rgb[1],
            self.absorption_rgb[2],
            0, 0, 0, 0, 0, 0,
        )


@dataclass
class AssetRecord:
    asset_id: str
    tag_path: str
    shader_prefix: str = ""
    shader_prefix_alt: str = ""
    env_toggle: str = ""
    revision: str = ""
    category: int = CAT_OTHER
    recipe_kind: int = 0
    flags: int = 0
    gates_mask: int = 0
    scenery_family: int = 0
    feature_essential_count: int = 0
    feature_desirable_count: int = 0
    feature_optional_count: int = 0
    material_first: int = 0
    material_count: int = 0
    emitter_first: int = 0
    emitter_count: int = 0
    attachment_first: int = 0
    attachment_count: int = 0
    uv_rect_first: int = 0
    uv_rect_count: int = 0
    bake: BakeSpec = field(default_factory=BakeSpec)
    lods: List[LodTierSpec] = field(default_factory=lambda: [LodTierSpec() for _ in range(LOD_TIERS)])
    # v2 fields
    variant: int = VARIANT_ANY
    quality_policy: int = QUALITY_DISTANCE_TIERED
    selected_tier: int = TIER_NEAR
    recipe_version: int = 0
    atlas_crc: int = 0
    atlas_width: int = 0
    atlas_height: int = 0
    atlas_gutter_px: int = 0
    atlas_coord_mode: int = ATLAS_COORD_NONE
    correspondence_flags: int = CORR_NONE
    correspondence_version: int = 0
    atlas_chart_first: int = 0
    atlas_chart_count: int = 0
    retail_part_first: int = 0
    retail_part_count: int = 0
    rigid_batch_first: int = 0
    rigid_batch_count: int = 0
    optic_first: int = 0
    optic_count: int = 0
    compact_tier: LodTierSpec = field(default_factory=LodTierSpec)

    def pack_v1(self) -> bytes:
        assert len(self.lods) == LOD_TIERS
        head = struct.pack(
            ASSET_HEAD_FMT,
            _fixed_str(self.asset_id, 64),
            _fixed_str(self.tag_path, 128),
            _fixed_str(self.shader_prefix, 96),
            _fixed_str(self.shader_prefix_alt, 96),
            _fixed_str(self.env_toggle, 48),
            _fixed_str(self.revision, 16),
            self.category,
            self.recipe_kind,
            self.flags & 0xF,
            self.gates_mask,
            self.scenery_family,
            self.feature_essential_count,
            self.feature_desirable_count,
            self.feature_optional_count,
            self.material_first,
            self.material_count,
            self.emitter_first,
            self.emitter_count,
            self.attachment_first,
            self.attachment_count,
            self.uv_rect_first,
            self.uv_rect_count,
        )
        return head + self.bake.pack() + b"".join(tier.pack() for tier in self.lods)

    def pack(self) -> bytes:
        assert len(self.lods) == LOD_TIERS
        head = struct.pack(
            ASSET_HEAD_FMT,
            _fixed_str(self.asset_id, 64),
            _fixed_str(self.tag_path, 128),
            _fixed_str(self.shader_prefix, 96),
            _fixed_str(self.shader_prefix_alt, 96),
            _fixed_str(self.env_toggle, 48),
            _fixed_str(self.revision, 16),
            self.category,
            self.recipe_kind,
            self.flags,
            self.gates_mask,
            self.scenery_family,
            self.feature_essential_count,
            self.feature_desirable_count,
            self.feature_optional_count,
            self.material_first,
            self.material_count,
            self.emitter_first,
            self.emitter_count,
            self.attachment_first,
            self.attachment_count,
            self.uv_rect_first,
            self.uv_rect_count,
        )
        v2_tail = struct.pack(
            ASSET_V2_TAIL_FMT,
            self.variant,
            self.quality_policy,
            self.selected_tier,
            self.recipe_version,
            self.atlas_crc,
            self.atlas_width,
            self.atlas_height,
            self.atlas_gutter_px,
            self.atlas_coord_mode,
            self.correspondence_flags,
            self.correspondence_version,
            self.atlas_chart_first,
            self.atlas_chart_count,
            self.retail_part_first,
            self.retail_part_count,
            self.rigid_batch_first,
            self.rigid_batch_count,
            self.optic_first,
            self.optic_count,
            0, 0, 0, 0, 0,
        )
        return head + self.bake.pack() + b"".join(tier.pack() for tier in self.lods) + v2_tail + self.compact_tier.pack()


@dataclass
class CompiledBundle:
    assets: List[AssetRecord] = field(default_factory=list)
    materials: List[MaterialRecord] = field(default_factory=list)
    emitters: List[EmitterRecord] = field(default_factory=list)
    attachments: List[AttachmentRecord] = field(default_factory=list)
    uv_rects: List[UvRectRecord] = field(default_factory=list)
    atlas_charts: List[AtlasChartRecord] = field(default_factory=list)
    retail_parts: List[RetailPartRecord] = field(default_factory=list)
    rigid_batches: List[RigidBatchRecord] = field(default_factory=list)
    optics: List[OpticRecord] = field(default_factory=list)


# ---------- Utility Helpers ----------


def _fold_path(path: str) -> str:
    return path.strip().replace("\\", "/").lower()


def _fixed_str(text: str, capacity: int) -> bytes:
    raw = text.encode("utf-8")
    if len(raw) >= capacity:
        raw = raw[: capacity - 1]
    return raw + b"\x00" * (capacity - len(raw))


def _check_str_len(errors: List[str], field_name: str, value: str, capacity: int) -> None:
    if len(value.encode("utf-8")) >= capacity:
        errors.append(f"{field_name}: string exceeds max length {capacity - 1}: {value!r}")


def _is_number(v: Any) -> bool:
    return isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(float(v))


def _is_int(v: Any) -> bool:
    return isinstance(v, int) and not isinstance(v, bool)


def _as_vec3(errors: List[str], ctx: str, val: Any, lo: Optional[float] = None, hi: Optional[float] = None) -> Optional[Tuple[float, float, float]]:
    if not isinstance(val, (list, tuple)) or len(val) != 3 or not all(_is_number(x) for x in val):
        errors.append(f"{ctx}: expected 3 finite numbers, got {val!r}")
        return None
    out = (float(val[0]), float(val[1]), float(val[2]))
    for idx, c in enumerate(out):
        if lo is not None and c < lo:
            errors.append(f"{ctx}[{idx}]: {c} < {lo}")
            return None
        if hi is not None and c > hi:
            errors.append(f"{ctx}[{idx}]: {c} > {hi}")
            return None
    return out


def _as_unit_vec3(errors: List[str], ctx: str, val: Any) -> Optional[Tuple[float, float, float]]:
    v = _as_vec3(errors, ctx, val)
    if v is None:
        return None
    mag = math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2])
    if mag < 1e-6:
        errors.append(f"{ctx}: vector must be non-zero")
        return None
    return (v[0] / mag, v[1] / mag, v[2] / mag)


def _as_range_01(errors: List[str], ctx: str, val: Any) -> Optional[Tuple[float, float]]:
    if _is_number(val):
        f = float(val)
        if not (0.0 <= f <= 1.0):
            errors.append(f"{ctx}: {f} outside [0.0, 1.0]")
            return None
        return (f, f)
    if isinstance(val, (list, tuple)) and len(val) == 2 and all(_is_number(x) for x in val):
        lo, hi = float(val[0]), float(val[1])
        if not (0.0 <= lo <= hi <= 1.0):
            errors.append(f"{ctx}: invalid range [{lo}, {hi}] (must satisfy 0 <= min <= max <= 1)")
            return None
        return (lo, hi)
    errors.append(f"{ctx}: expected number or [min, max] in [0, 1], got {val!r}")
    return None


def _snap_pow2(dim: int, max_dim: int = 2048) -> int:
    if dim <= 0:
        return 0
    p = 1
    while (p << 1) <= dim and (p << 1) <= max_dim:
        p <<= 1
    return max(p, 16)


def _infer_category(tag_path: str) -> int:
    if tag_path.startswith("characters/"):
        return CAT_ACTOR
    if tag_path.startswith("vehicles/"):
        return CAT_VEHICLE
    if tag_path.startswith("weapons/"):
        return CAT_WEAPON
    if tag_path.startswith("scenery/") or tag_path.startswith("powerups/"):
        return CAT_SCENERY
    if tag_path.startswith("levels/"):
        return CAT_ENVIRONMENT
    return CAT_OTHER


def _infer_recipe_kind(asset_id: str, tag_path: str, revision: str = "") -> int:
    s = f"{asset_id} {tag_path}".lower()
    rev = revision.strip().lower()
    if "cyborg/fp" in s or "fp_cyborg_hands" in s or "cyborg-fp" in s:
        return RECIPE_KINDS["fp_cyborg_hands"]
    if "cyborg" in s or "chief" in s:
        return RECIPE_KINDS["chief_r15"]
    if "marine_armored" in s or "marine armored" in s:
        return RECIPE_KINDS["marine_armored"]
    if "characters/marine/marine" in s or "marine_field" in s or "marine-field" in s:
        return RECIPE_KINDS["marine_field"]
    if "crewman" in s:
        return RECIPE_KINDS["crewman"]
    if "pilot" in s:
        return RECIPE_KINDS["pilot_r4"]
    if "jackal" in s:
        return RECIPE_KINDS["jackal_r4"]
    if "warthog" in s:
        return RECIPE_KINDS["warthog_r8"]
    if "pelican" in s:
        return RECIPE_KINDS["pelican_r6"]
    if "sniper-r9" in s or "sniper_r9" in s or ("sniper" in s and rev == "r9"):
        return RECIPE_KINDS["sniper_r9"]
    if "sniper" in s:
        return RECIPE_KINDS["fp_sniper"]
    if "plasma rifle" in s or "plasma_rifle" in s or "plasma-rifle" in s:
        return RECIPE_KINDS["fp_plasma_rifle"]
    if "plasma pistol" in s or "plasma_pistol" in s or "plasma-pistol" in s:
        return RECIPE_KINDS["fp_plasma_pistol"]
    if "needler" in s:
        return RECIPE_KINDS["fp_needler"]
    if "assault rifle" in s or "assault_rifle" in s or "assault-rifle" in s:
        return RECIPE_KINDS["fp_assault_rifle"]
    if "pistol-r42" in s or "pistol_r42" in s or ("pistol" in s and rev == "r42"):
        return RECIPE_KINDS["pistol_r42"]
    if "pistol" in s:
        return RECIPE_KINDS["fp_pistol"]
    if "shotgun" in s:
        return RECIPE_KINDS["fp_shotgun"]
    if "rocket launcher" in s or "rocket_launcher" in s or "rocket-launcher" in s:
        return RECIPE_KINDS["fp_rocket_launcher"]
    if "ghost-r7" in s or "ghost_r7" in s or ("vehicles/ghost/" in s and rev == "r7"):
        return RECIPE_KINDS["ghost_r7"]
    return 0


def _infer_recipe_version(revision: str, recipe_kind: int) -> int:
    m = re.search(r"(\d+)$", revision.strip())
    if m:
        return int(m.group(1))
    if recipe_kind == RECIPE_KINDS["pistol_r42"]:
        return 42
    if recipe_kind == RECIPE_KINDS["sniper_r9"]:
        return 9
    if recipe_kind == RECIPE_KINDS["chief_r15"]:
        return 15
    if recipe_kind == RECIPE_KINDS["ghost_r7"]:
        return 7
    return 0


def _node_name_hash(node_name: str) -> int:
    folded = node_name.strip().lower().encode("utf-8")
    return zlib.crc32(folded) & 0xFFFFFFFF


def protected_faces_crc32(face_indices: Sequence[int]) -> int:
    """Canonical IEEE CRC-32 over sorted ascending uint32 little-endian face indices."""
    if not face_indices:
        return 0
    ordered = sorted(int(i) for i in face_indices)
    payload = struct.pack(f"<{len(ordered)}I", *ordered)
    return zlib.crc32(payload) & 0xFFFFFFFF


def atlas_encode(
    atlas_w: int,
    atlas_h: int,
    chart: AtlasChartRecord,
    src_u: float,
    src_v: float,
) -> Tuple[float, float]:
    """Encode source coordinate (p or uv512) into normalized [0, 1] bake UV."""
    if chart.coord_mode not in (ATLAS_COORD_MIN_MAX_P, ATLAS_COORD_SIGNED_UV512):
        raise ValueError(f"unsupported atlas coord_mode {chart.coord_mode}")
    g = float(chart.gutter_px)
    inner_w = chart.scale[0] - 2.0 * g
    inner_h = chart.scale[1] - 2.0 * g
    if inner_w <= 0.0 or inner_h <= 0.0 or atlas_w <= 0 or atlas_h <= 0:
        raise ValueError("degenerate atlas chart bounds")
    span_u = max(chart.src_max[0] - chart.src_min[0], 1e-6)
    span_v = max(chart.src_max[1] - chart.src_min[1], 1e-6)
    q_u = (src_u - chart.src_min[0]) / span_u
    q_v = (src_v - chart.src_min[1]) / span_v
    bake_u = (chart.origin[0] + g + q_u * inner_w) / float(atlas_w)
    bake_v = (chart.origin[1] + g + q_v * inner_h) / float(atlas_h)
    return bake_u, bake_v


def atlas_decode(
    atlas_w: int,
    atlas_h: int,
    chart: AtlasChartRecord,
    bake_u: float,
    bake_v: float,
) -> Tuple[float, float]:
    """Decode normalized [0, 1] bake UV back to source coordinate (p or uv512)."""
    if chart.coord_mode not in (ATLAS_COORD_MIN_MAX_P, ATLAS_COORD_SIGNED_UV512):
        raise ValueError(f"unsupported atlas coord_mode {chart.coord_mode}")
    g = float(chart.gutter_px)
    inner_w = chart.scale[0] - 2.0 * g
    inner_h = chart.scale[1] - 2.0 * g
    if inner_w <= 0.0 or inner_h <= 0.0 or atlas_w <= 0 or atlas_h <= 0:
        raise ValueError("degenerate atlas chart bounds")
    span_u = max(chart.src_max[0] - chart.src_min[0], 1e-6)
    span_v = max(chart.src_max[1] - chart.src_min[1], 1e-6)
    q_u = (bake_u * float(atlas_w) - chart.origin[0] - g) / inner_w
    q_v = (bake_v * float(atlas_h) - chart.origin[1] - g) / inner_h
    src_u = chart.src_min[0] + q_u * span_u
    src_v = chart.src_min[1] + q_v * span_v
    return src_u, src_v


def sniper_decode_zone_local(
    chart: AtlasChartRecord,
    uv512_u: float,
    uv512_v: float,
) -> Tuple[float, float]:
    """Decode Sniper R9 signed uv512 into zone-local coordinates."""
    if chart.coord_mode != ATLAS_COORD_SIGNED_UV512:
        raise ValueError("expected SIGNED_UV512 chart")
    if uv512_u < 0.0:
        gx = (-uv512_u / 512.0) * 4.0
        gy = (1.0 + uv512_v / 512.0) * 4.0
        fx = gx - math.floor(gx)
        fy = gy - math.floor(gy)
        return (fx - 0.02) / 0.96, (fy - 0.02) / 0.96
    return uv512_u / 512.0, uv512_v / 512.0


def _resolve_external_path(ref: str, base_dir: Optional[Path]) -> Optional[Path]:
    """Resolve an external JSON path relative to base_dir or its ancestor repo root."""
    p = Path(ref)
    if p.is_absolute():
        return p if p.is_file() else None
    if base_dir is None:
        return None
    cand = base_dir / p
    if cand.is_file():
        return cand
    # Walk up ancestors of base_dir (for manifest paths relative to repo root)
    cur = base_dir.resolve()
    for _ in range(6):
        parent = cur.parent
        if parent == cur:
            break
        cur = parent
        cand = cur / p
        if cand.is_file():
            return cand
    return None


def _infer_shader_prefix(tag_path: str, shader_tags: Sequence[str]) -> str:
    if shader_tags:
        folded = [_fold_path(t) for t in shader_tags if t]
        if len(folded) == 1:
            p = folded[0]
            slash = p.rfind("/")
            return p[: slash + 1] if slash >= 0 else p
        prefix = folded[0]
        for s in folded[1:]:
            while prefix and not s.startswith(prefix):
                prefix = prefix[:-1]
        slash = prefix.rfind("/")
        if slash >= 0:
            return prefix[: slash + 1]
    slash = tag_path.rfind("/")
    if slash >= 0:
        return tag_path[: slash + 1] + "shaders/"
    return ""


def _parse_sha256(errors: List[str], ctx: str, val: Any) -> Optional[bytes]:
    if not isinstance(val, str):
        errors.append(f"{ctx}: expected 64-char hex SHA-256 string")
        return None
    s = val.strip().lower()
    if not re.fullmatch(r"[0-9a-f]{64}", s):
        errors.append(f"{ctx}: invalid SHA-256 hex digest {val!r}")
        return None
    return bytes.fromhex(s)


# ---------- Schema Validator & Compiler ----------


def compile_handoff_dict(
    data: Dict[str, Any],
    source_name: str = "<memory>",
    asset_index: int = 0,
    base_dir: Optional[Path] = None,
) -> Tuple[
    AssetRecord,
    List[MaterialRecord],
    List[EmitterRecord],
    List[AttachmentRecord],
    List[UvRectRecord],
    List[AtlasChartRecord],
    List[RetailPartRecord],
    List[RigidBatchRecord],
    List[OpticRecord],
]:
    """Validate a parsed handoff.json dict and compile it into binary-ready v2 records."""
    errors: List[str] = []
    if not isinstance(data, dict):
        raise HandoffValidationError([f"{source_name}: root must be a JSON object"])

    if base_dir is None and source_name and not source_name.startswith("<") and not source_name.startswith("builtin:"):
        sp = Path(source_name)
        if sp.is_file():
            base_dir = sp.parent

    # --- Section 1: Manifest & Identity ---
    manifest = data.get("manifest")
    if not isinstance(manifest, dict):
        raise HandoffValidationError([f"{source_name}: missing required 'manifest' object"])

    raw_tag = manifest.get("tag_path") or manifest.get("model") or manifest.get("asset")
    if not isinstance(raw_tag, str) or not raw_tag.strip():
        errors.append(f"{source_name}: manifest must define non-empty 'tag_path', 'model', or 'asset'")
        tag_path = ""
    else:
        tag_path = _fold_path(raw_tag)

    revision = str(manifest.get("revision", "")).strip()
    raw_id = manifest.get("asset_id") or manifest.get("slug")
    if isinstance(raw_id, str) and raw_id.strip():
        asset_id = raw_id.strip().lower()
    elif tag_path:
        base_slug = tag_path.rsplit("/", 1)[-1]
        asset_id = f"{base_slug}-{revision.lower()}" if revision else base_slug
    else:
        asset_id = ""
        errors.append(f"{source_name}: manifest must define 'asset_id' or 'slug'")

    _check_str_len(errors, f"{source_name}: asset_id", asset_id, 64)
    _check_str_len(errors, f"{source_name}: tag_path", tag_path, 128)
    _check_str_len(errors, f"{source_name}: revision", revision, 16)

    # Category
    raw_cat = manifest.get("category")
    if raw_cat is None:
        category = _infer_category(tag_path)
    elif isinstance(raw_cat, str) and raw_cat.strip().lower() in CATEGORY_NAMES:
        category = CATEGORY_NAMES[raw_cat.strip().lower()]
    elif _is_int(raw_cat) and 0 <= raw_cat <= CAT_ENVIRONMENT:
        category = int(raw_cat)
    else:
        errors.append(f"{source_name}: invalid manifest.category {raw_cat!r}")
        category = CAT_OTHER

    # Recipe kind & explicit revision
    raw_recipe = manifest.get("recipe_kind")
    if raw_recipe is None:
        recipe_kind = _infer_recipe_kind(asset_id, tag_path, revision)
    elif isinstance(raw_recipe, str) and raw_recipe.strip().lower() in RECIPE_KINDS:
        recipe_kind = RECIPE_KINDS[raw_recipe.strip().lower()]
    elif _is_int(raw_recipe) and raw_recipe >= 0:
        recipe_kind = int(raw_recipe)
    else:
        errors.append(f"{source_name}: invalid manifest.recipe_kind {raw_recipe!r}")
        recipe_kind = 0

    raw_rver = manifest.get("recipe_version")
    if raw_rver is None:
        recipe_version = _infer_recipe_version(revision, recipe_kind)
    elif _is_int(raw_rver) and raw_rver >= 0:
        recipe_version = int(raw_rver)
    else:
        errors.append(f"{source_name}: invalid manifest.recipe_version {raw_rver!r}")
        recipe_version = 0

    # Campaign-only & asset flags
    asset_flags = 0
    raw_campaign = manifest.get("campaign_only")
    if isinstance(raw_campaign, bool):
        if raw_campaign:
            asset_flags |= ASSET_CAMPAIGN_ONLY
    elif raw_campaign is not None:
        errors.append(f"{source_name}: manifest.campaign_only must be boolean")
    else:
        excludes = manifest.get("exclude", [])
        if isinstance(excludes, list) and any(
            isinstance(x, str) and "multiplayer" in x.lower() for x in excludes
        ):
            asset_flags |= ASSET_CAMPAIGN_ONLY

    raw_skinned = manifest.get("requires_skinned")
    if isinstance(raw_skinned, bool):
        if raw_skinned:
            asset_flags |= ASSET_REQUIRES_SKINNED
    elif raw_skinned is not None:
        errors.append(f"{source_name}: manifest.requires_skinned must be boolean")
    elif category == CAT_ACTOR or recipe_kind in (1, 2, 3, 4, 5, 6, 7):
        asset_flags |= ASSET_REQUIRES_SKINNED

    if manifest.get("fallback_crowd") is True:
        asset_flags |= ASSET_FALLBACK_CROWD

    # Explicit v2 asset flags
    raw_no_bevel = manifest.get("no_generic_bevel")
    if isinstance(raw_no_bevel, bool):
        if raw_no_bevel:
            asset_flags |= ASSET_NO_GENERIC_BEVEL
    elif raw_no_bevel is not None:
        errors.append(f"{source_name}: manifest.no_generic_bevel must be boolean")
    elif recipe_kind in (
        RECIPE_KINDS["pistol_r42"],
        RECIPE_KINDS["sniper_r9"],
        RECIPE_KINDS["chief_r15"],
    ):
        asset_flags |= ASSET_NO_GENERIC_BEVEL

    raw_rigid_split = manifest.get("rigid_split_allowed")
    if isinstance(raw_rigid_split, bool):
        if raw_rigid_split:
            asset_flags |= ASSET_RIGID_SPLIT_ALLOWED
    elif raw_rigid_split is not None:
        errors.append(f"{source_name}: manifest.rigid_split_allowed must be boolean")
    elif recipe_kind in (
        RECIPE_KINDS["chief_r15"],
        RECIPE_KINDS["pistol_r42"],
        RECIPE_KINDS["sniper_r9"],
    ):
        asset_flags |= ASSET_RIGID_SPLIT_ALLOWED

    raw_mp_cc = manifest.get("mp_change_color")
    if isinstance(raw_mp_cc, bool):
        if raw_mp_cc:
            asset_flags |= ASSET_MP_CHANGE_COLOR
    elif raw_mp_cc is not None:
        errors.append(f"{source_name}: manifest.mp_change_color must be boolean")

    raw_prov_layout = manifest.get("provider_layout")
    if isinstance(raw_prov_layout, bool):
        if raw_prov_layout:
            asset_flags |= ASSET_PROVIDER_LAYOUT
    elif raw_prov_layout is not None:
        errors.append(f"{source_name}: manifest.provider_layout must be boolean")

    # Explicit dedicated vs intentionally generic routing declaration (Part 3 Proposal B)
    raw_routing = manifest.get("routing")
    if raw_routing is not None:
        if not isinstance(raw_routing, str) or raw_routing.strip().lower() not in ("dedicated", "generic"):
            errors.append(f"{source_name}: manifest.routing must be 'dedicated' or 'generic', got {raw_routing!r}")
        else:
            routing_mode = raw_routing.strip().lower()
            if routing_mode == "dedicated":
                asset_flags |= ASSET_ROUTE_DEDICATED
                if recipe_kind in GENERIC_RECIPE_KINDS or recipe_kind == 0:
                    errors.append(
                        f"{source_name}: manifest.routing='dedicated' cannot use generic/none recipe_kind={recipe_kind}"
                    )
                elif recipe_kind not in REGISTERED_DEDICATED_PROVIDERS:
                    errors.append(
                        f"{source_name}: manifest.routing='dedicated' has missing dedicated dispatch for recipe_kind={recipe_kind}"
                    )
                else:
                    allowed_vers = REGISTERED_DEDICATED_PROVIDERS[recipe_kind]
                    if allowed_vers is not None and recipe_version not in allowed_vers:
                        errors.append(
                            f"{source_name}: manifest.routing='dedicated' recipe_kind={recipe_kind} "
                            f"recipe_version={recipe_version} has no registered dedicated dispatch "
                            f"(allowed: {sorted(allowed_vers)})"
                        )
            else:
                asset_flags |= ASSET_ROUTE_GENERIC
                if recipe_kind not in GENERIC_RECIPE_KINDS:
                    errors.append(
                        f"{source_name}: manifest.routing='generic' requires generic_pn/generic_bevel/generic_relief, "
                        f"got recipe_kind={recipe_kind}"
                    )
    else:
        if recipe_kind in GENERIC_RECIPE_KINDS:
            asset_flags |= ASSET_ROUTE_GENERIC
        elif recipe_kind != 0:
            asset_flags |= ASSET_ROUTE_DEDICATED

    raw_req_features = manifest.get("required_features")
    if raw_req_features is not None:
        if not isinstance(raw_req_features, list) or not raw_req_features or not all(
            isinstance(f, str) and f.strip() for f in raw_req_features
        ):
            errors.append(f"{source_name}: manifest.required_features must be a non-empty list of non-empty strings")
        elif recipe_kind in REQUIRED_FEATURE_GROUPS_BY_RECIPE:
            declared = {f.strip().lower() for f in raw_req_features}
            missing_fg = [g for g in REQUIRED_FEATURE_GROUPS_BY_RECIPE[recipe_kind] if g not in declared]
            if missing_fg:
                errors.append(
                    f"{source_name}: missing required feature group(s) for recipe_kind={recipe_kind}: {missing_fg}"
                )

    # Model variant (paired with folded tag_path as the registry key)
    raw_variant = manifest.get("variant")
    if raw_variant is not None:
        if isinstance(raw_variant, str) and raw_variant.strip().lower() in VARIANT_NAMES:
            variant = VARIANT_NAMES[raw_variant.strip().lower()]
        elif _is_int(raw_variant) and 0 <= raw_variant <= VARIANT_FIRST_PERSON:
            variant = int(raw_variant)
        else:
            errors.append(f"{source_name}: invalid manifest.variant {raw_variant!r}")
            variant = VARIANT_ANY
    else:
        if "/fp/" in tag_path or asset_id.startswith("fp-") or recipe_kind in (
            RECIPE_KINDS["pistol_r42"],
            RECIPE_KINDS["sniper_r9"],
        ):
            variant = VARIANT_FIRST_PERSON
        elif (asset_flags & ASSET_MP_CHANGE_COLOR) != 0 or "-mp-" in f"-{asset_id}-":
            variant = VARIANT_MULTIPLAYER
        elif (asset_flags & ASSET_CAMPAIGN_ONLY) != 0:
            variant = VARIANT_CAMPAIGN
        else:
            variant = VARIANT_ANY

    if variant == VARIANT_MULTIPLAYER and (asset_flags & ASSET_CAMPAIGN_ONLY) != 0:
        asset_flags &= ~ASSET_CAMPAIGN_ONLY

    # Optional versioned surface-correspondence stream flags
    corr_flags = CORR_NONE
    corr_version = 0
    corr_sec = manifest.get("correspondence") or (
        data.get("geometry", {}).get("correspondence") if isinstance(data.get("geometry"), dict) else None
    )
    if corr_sec is not None:
        if not isinstance(corr_sec, dict):
            errors.append(f"{source_name}: correspondence must be an object")
        else:
            if corr_sec.get("per_corner_bary") is True:
                corr_flags |= CORR_PER_CORNER_BARY
            if corr_sec.get("feature_local_uv") is True:
                corr_flags |= CORR_FEATURE_LOCAL_UV
            if corr_sec.get("spanning_marked") is True:
                corr_flags |= CORR_SPANNING_MARKED
            cver = corr_sec.get("version")
            if cver is not None:
                if _is_int(cver) and cver >= 0:
                    corr_version = int(cver)
                else:
                    errors.append(f"{source_name}: correspondence.version must be non-negative int")
            elif corr_flags != CORR_NONE:
                corr_version = 1

    # Retail shader tags map
    shader_tags_map: Dict[str, Optional[int]] = {}
    for key_name in ("retail_shader_tags", "profiles", "shader_profiles"):
        raw_map = manifest.get(key_name)
        if raw_map is None:
            continue
        if not isinstance(raw_map, dict):
            errors.append(f"{source_name}: manifest.{key_name} must be an object")
            continue
        for st_path, st_val in raw_map.items():
            folded_st = _fold_path(str(st_path))
            prof_id: Optional[int] = None
            if _is_int(st_val):
                prof_id = int(st_val)
            elif isinstance(st_val, dict) and _is_int(st_val.get("runtime_id")):
                prof_id = int(st_val["runtime_id"])
            if folded_st not in shader_tags_map or prof_id is not None:
                shader_tags_map[folded_st] = prof_id

    shader_prefix = _fold_path(str(manifest.get("shader_prefix", "")))
    if not shader_prefix:
        shader_prefix = _infer_shader_prefix(tag_path, list(shader_tags_map.keys()))
    shader_prefix_alt = _fold_path(str(manifest.get("shader_prefix_alt", "")))
    env_toggle = str(manifest.get("env_toggle", "")).strip()
    _check_str_len(errors, f"{source_name}: shader_prefix", shader_prefix, 96)
    _check_str_len(errors, f"{source_name}: shader_prefix_alt", shader_prefix_alt, 96)
    _check_str_len(errors, f"{source_name}: env_toggle", env_toggle, 48)

    # Scenery family
    scenery_family = 0
    raw_fam = manifest.get("scenery_family", manifest.get("family"))
    if raw_fam is not None:
        if _is_int(raw_fam) and 0 <= raw_fam <= 255:
            scenery_family = int(raw_fam)
        else:
            errors.append(f"{source_name}: manifest.family/scenery_family must be 0..255")

    # Gates bitmask
    gates_mask = 0
    gates = manifest.get("gates", {})
    if gates is not None:
        if not isinstance(gates, dict):
            errors.append(f"{source_name}: manifest.gates must be an object")
        else:
            for gname, gval in gates.items():
                bit = GATE_BITS.get(gname)
                if bit is None:
                    continue
                if gval is True or (isinstance(gval, str) and gval.lower() in ("done", "passed", "true", "complete")):
                    gates_mask |= bit
                elif gval is False or (isinstance(gval, str) and gval.lower() in ("pending", "false", "open", "not_applicable", "n/a")):
                    pass
                else:
                    errors.append(f"{source_name}: manifest.gates.{gname}: invalid value {gval!r}")

    # --- Section 2: UV / Islands ---
    uv_rects: List[UvRectRecord] = []
    bake = BakeSpec()
    uv_sec = data.get("uv") or data.get("islands")
    if uv_sec is not None:
        if not isinstance(uv_sec, dict):
            errors.append(f"{source_name}: uv/islands must be an object")
        else:
            atlas = uv_sec.get("atlas_px") or uv_sec.get("atlas")
            if atlas is not None:
                if (
                    isinstance(atlas, (list, tuple))
                    and len(atlas) == 2
                    and _is_int(atlas[0])
                    and _is_int(atlas[1])
                    and atlas[0] > 0
                    and atlas[1] > 0
                ):
                    bake.atlas_width = int(atlas[0])
                    bake.atlas_height = int(atlas[1])
                else:
                    errors.append(f"{source_name}: uv.atlas_px must be [W, H] positive integers")

            rscale = uv_sec.get("retail_uv_scale")
            if rscale is not None:
                if (
                    isinstance(rscale, (list, tuple))
                    and len(rscale) == 2
                    and _is_number(rscale[0])
                    and _is_number(rscale[1])
                    and float(rscale[0]) > 0.0
                    and float(rscale[1]) > 0.0
                ):
                    bake.retail_uv_scale = (float(rscale[0]), float(rscale[1]))
                else:
                    errors.append(f"{source_name}: uv.retail_uv_scale must be [u_scale, v_scale] > 0")

            priority_list = uv_sec.get("priority", [])
            priority_map: Dict[str, int] = {}
            if isinstance(priority_list, list):
                for idx, z in enumerate(priority_list):
                    if isinstance(z, str):
                        priority_map[z.strip().lower()] = idx

            rects = uv_sec.get("rectangles")
            if rects is not None:
                if not isinstance(rects, dict):
                    errors.append(f"{source_name}: uv.rectangles must be an object")
                else:
                    for zname, rect_list in rects.items():
                        if not isinstance(rect_list, list):
                            errors.append(f"{source_name}: uv.rectangles.{zname} must be a list")
                            continue
                        prio = priority_map.get(str(zname).strip().lower(), len(priority_map))
                        for ri, r in enumerate(rect_list):
                            if not (
                                isinstance(r, (list, tuple))
                                and len(r) == 4
                                and all(_is_number(x) for x in r)
                            ):
                                errors.append(f"{source_name}: uv.rectangles.{zname}[{ri}] must be [u0,v0,u1,v1]")
                                continue
                            u0, v0, u1, v1 = (float(r[0]), float(r[1]), float(r[2]), float(r[3]))
                            if u0 < 0.0 or v0 < 0.0 or u0 >= u1 or v0 >= v1:
                                errors.append(
                                    f"{source_name}: uv.rectangles.{zname}[{ri}] invalid bounds [{u0},{v0},{u1},{v1}]"
                                )
                                continue
                            _check_str_len(errors, f"{source_name}: uv zone", str(zname), 32)
                            uv_rects.append(
                                UvRectRecord(
                                    zone_name=str(zname),
                                    asset_index=asset_index,
                                    priority=prio,
                                    u_min=u0,
                                    v_min=v0,
                                    u_max=u1,
                                    v_max=v1,
                                )
                            )
            if _is_int(uv_sec.get("gutter_band_count")) and uv_sec["gutter_band_count"] >= 0:
                bake.gutter_band_count = int(uv_sec["gutter_band_count"])

    # --- Section 3: Materials & Bake ---
    materials_out: List[MaterialRecord] = []
    mat_sec = data.get("materials")
    if not isinstance(mat_sec, dict):
        errors.append(f"{source_name}: missing required 'materials' object")
    else:
        defaults = mat_sec.get("defaults", {})
        if not isinstance(defaults, dict):
            defaults = {}
        default_flags = 0
        flag_src = mat_sec.get("flags") if isinstance(mat_sec.get("flags"), dict) else defaults
        if flag_src.get("two_sided") is True:
            default_flags |= MAT_TWO_SIDED
        if flag_src.get("foliage") is True:
            default_flags |= MAT_FOLIAGE
        if flag_src.get("alpha_tested") is True:
            default_flags |= MAT_ALPHA_TESTED
        if flag_src.get("glass_dielectric") is True:
            default_flags |= MAT_GLASS_DIELECTRIC
        if (asset_flags & ASSET_CAMPAIGN_ONLY) != 0:
            default_flags |= MAT_CAMPAIGN_ONLY

        default_raw_w = 0.0
        raw_dw = mat_sec.get("raw_diffuse_weight", defaults.get("raw_diffuse_weight"))
        if raw_dw is not None:
            if _is_number(raw_dw) and 0.0 <= float(raw_dw) <= 1.0:
                default_raw_w = float(raw_dw)
            else:
                errors.append(f"{source_name}: materials.raw_diffuse_weight must be in [0, 1]")

        # Parse Bake spec (materials.bake or top-level bake)
        bake_sec = mat_sec.get("bake") or data.get("bake")
        if bake_sec is not None:
            if not isinstance(bake_sec, dict):
                errors.append(f"{source_name}: materials.bake must be an object")
            else:
                bake.flags |= BAKE_ENABLED
                res = (
                    bake_sec.get("target_resolution")
                    or bake_sec.get("resolution")
                    or bake_sec.get("size")
                    or bake_sec.get("candidate_resolution")
                )
                study_res = bake_sec.get("candidate_resolution") or res
                if res is not None:
                    if (
                        isinstance(res, (list, tuple))
                        and len(res) == 2
                        and _is_int(res[0])
                        and _is_int(res[1])
                        and 16 <= res[0] <= 16384
                        and 16 <= res[1] <= 16384
                    ):
                        tw, th = int(res[0]), int(res[1])
                        if (tw & (tw - 1)) == 0 and (th & (th - 1)) == 0 and tw <= 4096 and th <= 4096:
                            bake.target_width, bake.target_height = tw, th
                        else:
                            bake.target_width = _snap_pow2(tw, 2048)
                            bake.target_height = _snap_pow2(th, 2048)
                    else:
                        errors.append(f"{source_name}: bake resolution must be [W, H] integers in 16..16384")
                if study_res is not None and isinstance(study_res, (list, tuple)) and len(study_res) == 2:
                    if _is_int(study_res[0]) and _is_int(study_res[1]):
                        bake.study_width = int(study_res[0])
                        bake.study_height = int(study_res[1])

                if bake_sec.get("toksvig_mips", True) is not False:
                    bake.flags |= BAKE_TOKSVIG_MIPS
                if bake_sec.get("edge_mask") is True:
                    bake.flags |= BAKE_EDGE_MASK
                if bake_sec.get("skin_sss") is True:
                    bake.flags |= BAKE_SKIN_SSS

                raw_pack = bake_sec.get("channel_packing")
                if isinstance(raw_pack, str) and raw_pack.strip().lower() in PACK_NAMES:
                    bake.channel_packing = PACK_NAMES[raw_pack.strip().lower()]
                elif _is_int(raw_pack) and 0 <= raw_pack <= PACK_WEAPON_ATLAS:
                    bake.channel_packing = int(raw_pack)
                elif bake.target_width > 0:
                    if recipe_kind == RECIPE_KINDS["chief_r15"]:
                        bake.channel_packing = PACK_CHIEF_ATLAS
                    elif category == CAT_WEAPON:
                        bake.channel_packing = PACK_WEAPON_ATLAS
                    elif category == CAT_ACTOR:
                        bake.channel_packing = PACK_HUMAN_SSS
                    else:
                        bake.channel_packing = PACK_TRACK4_STD

                raw_scale = bake_sec.get("physical_detail_scale")
                if raw_scale is not None:
                    if _is_number(raw_scale) and float(raw_scale) > 0.0:
                        bake.physical_detail_scale = float(raw_scale)
                    else:
                        errors.append(f"{source_name}: bake.physical_detail_scale must be > 0")
                elif isinstance(bake_sec.get("reference_scale"), str):
                    m = re.match(r"\s*([0-9]+(?:\.[0-9]+)?)\s+samples", bake_sec["reference_scale"])
                    if m:
                        bake.physical_detail_scale = float(m.group(1))

                raw_gb = bake_sec.get("gutter_uv_bands", bake_sec.get("gutter_band_count"))
                if raw_gb is not None:
                    if _is_int(raw_gb) and raw_gb >= 0:
                        bake.gutter_band_count = int(raw_gb)
                    else:
                        errors.append(f"{source_name}: bake.gutter_uv_bands must be non-negative integer")

        def _parse_material_entry(
            zone_name: str,
            entry: Dict[str, Any],
            explicit_shader_tag: str = "",
            is_zone_only: bool = False,
        ) -> None:
            ctx = f"{source_name}: materials.{zone_name}"
            rec = MaterialRecord(
                shader_tag=_fold_path(str(entry.get("shader_tag", explicit_shader_tag))),
                zone_name=zone_name,
                asset_index=asset_index,
                flags=default_flags | (MAT_ZONE_ONLY if is_zone_only else 0),
                raw_diffuse_weight=default_raw_w,
            )
            _check_str_len(errors, f"{ctx}.shader_tag", rec.shader_tag, 128)
            _check_str_len(errors, f"{ctx}.zone_name", rec.zone_name, 48)

            if _is_int(entry.get("profile_id")) and entry["profile_id"] >= 0:
                rec.profile_id = int(entry["profile_id"])
            elif rec.shader_tag in shader_tags_map and shader_tags_map[rec.shader_tag] is not None:
                rec.profile_id = int(shader_tags_map[rec.shader_tag])  # type: ignore[arg-type]

            if _is_int(entry.get("study_id")) and entry["study_id"] >= 0:
                rec.study_zone_id = int(entry["study_id"])
            elif _is_int(entry.get("study_zone_id")) and entry["study_zone_id"] >= 0:
                rec.study_zone_id = int(entry["study_zone_id"])

            if "raw_diffuse_weight" in entry:
                dw = entry["raw_diffuse_weight"]
                if _is_number(dw) and 0.0 <= float(dw) <= 1.0:
                    rec.raw_diffuse_weight = float(dw)
                else:
                    errors.append(f"{ctx}.raw_diffuse_weight must be in [0, 1]")

            if "albedo_tint" in entry:
                v = _as_vec3(errors, f"{ctx}.albedo_tint", entry["albedo_tint"], lo=0.0)
                if v is not None:
                    rec.albedo_tint = v
                    rec.flags |= MAT_HAS_ALBEDO_TINT

            # Roughness (scalar or [min, max])
            for rk in ("roughness_range", "roughness_base_range", "roughness", "perceptual_roughness_base", "roughness_base"):
                if rk in entry:
                    rr = _as_range_01(errors, f"{ctx}.{rk}", entry[rk])
                    if rr is not None:
                        rec.roughness_min, rec.roughness_max = rr
                        rec.flags |= MAT_HAS_ROUGHNESS
                    break

            # Metalness (scalar or [min, max])
            for mk in ("metalness_range", "metalness", "metallic"):
                if mk in entry:
                    mr = _as_range_01(errors, f"{ctx}.{mk}", entry[mk])
                    if mr is not None:
                        rec.metalness_min, rec.metalness_max = mr
                        rec.flags |= MAT_HAS_METALNESS
                        if mr[0] >= 0.5:
                            rec.flags |= MAT_IS_CONDUCTOR
                    break

            # F0 scalar or RGB
            f0_parsed = False
            for fk in ("F0_rgb", "f0_rgb", "reference_film_rgb", "study_reflection_F0_rgb", "F0_rgb_base", "F0_rgb_slack"):
                if fk in entry:
                    v = _as_vec3(errors, f"{ctx}.{fk}", entry[fk], lo=0.0, hi=1.0)
                    if v is not None:
                        rec.f0_rgb = v
                        rec.flags |= MAT_HAS_F0
                        if max(v) >= 0.2:
                            rec.flags |= MAT_IS_CONDUCTOR
                    f0_parsed = True
                    break
            if not f0_parsed and ("F0" in entry or "f0" in entry):
                fval = entry.get("F0", entry.get("f0"))
                if _is_number(fval) and 0.0 <= float(fval) <= 1.0:
                    f = float(fval)
                    rec.f0_rgb = (f, f, f)
                    rec.flags |= MAT_HAS_F0
                    if f >= 0.2:
                        rec.flags |= MAT_IS_CONDUCTOR
                else:
                    errors.append(f"{ctx}.F0: must be in [0.0, 1.0]")

            if "grazing_rgb" in entry:
                gv = _as_vec3(errors, f"{ctx}.grazing_rgb", entry["grazing_rgb"], lo=0.0, hi=1.0)
                if gv is not None:
                    rec.grazing_rgb = gv
                    rec.flags |= MAT_HAS_GRAZING_RGB

            if "coat" in entry or "clearcoat" in entry:
                cv = entry.get("coat", entry.get("clearcoat"))
                if _is_number(cv) and 0.0 <= float(cv) <= 1.0:
                    rec.coat = float(cv)
                    rec.flags |= MAT_HAS_COAT
                else:
                    errors.append(f"{ctx}.coat: must be in [0.0, 1.0]")

            if "sheen" in entry or "fuzz" in entry:
                sv = entry.get("sheen", entry.get("fuzz"))
                if _is_number(sv) and 0.0 <= float(sv) <= 1.0:
                    rec.sheen = float(sv)
                    rec.flags |= MAT_HAS_SHEEN
                else:
                    errors.append(f"{ctx}.sheen/fuzz: must be in [0.0, 1.0]")

            if "ior" in entry:
                iv = entry["ior"]
                if _is_number(iv) and 1.0 <= float(iv) <= 4.0:
                    rec.ior = float(iv)
                    rec.flags |= MAT_HAS_IOR
                else:
                    errors.append(f"{ctx}.ior: must be in [1.0, 4.0]")

            # Foliage transmission share
            if "foliage_species" in entry:
                sp = str(entry["foliage_species"]).strip().lower()
                if sp not in FOLIAGE_SPECIES_TRANSMISSION:
                    errors.append(f"{ctx}.foliage_species: unknown species {sp!r}")
                else:
                    rec.transmission_share = FOLIAGE_SPECIES_TRANSMISSION[sp]
                    rec.flags |= MAT_HAS_TRANSMISSION | MAT_FOLIAGE
            for tk in ("transmission_share", "foliage_transmission", "transmission"):
                if tk in entry:
                    tv = entry[tk]
                    if _is_number(tv) and 0.0 <= float(tv) <= 1.0:
                        rec.transmission_share = float(tv)
                        rec.flags |= MAT_HAS_TRANSMISSION
                    else:
                        errors.append(f"{ctx}.{tk}: must be in [0.0, 1.0]")
                    break

            # Human Skin SSS
            if "sss_blend" in entry or "sss_diffusion_mm" in entry or entry.get("skin_sss") is True:
                sb = entry.get("sss_blend", SKIN_SSS_DEFAULT_BLEND)
                if _is_number(sb) and 0.0 <= float(sb) <= 1.0:
                    rec.sss_blend = float(sb)
                else:
                    errors.append(f"{ctx}.sss_blend: must be in [0.0, 1.0]")
                sd = entry.get("sss_diffusion_mm", list(SKIN_SSS_DEFAULT_DIFFUSION_MM))
                sd_v = _as_vec3(errors, f"{ctx}.sss_diffusion_mm", sd, lo=0.0)
                if sd_v is not None:
                    rec.sss_diffusion_mm = sd_v
                rec.flags |= MAT_HAS_SSS

            if "emission" in entry and isinstance(entry["emission"], (list, tuple)):
                ev = _as_vec3(errors, f"{ctx}.emission", entry["emission"], lo=0.0)
                if ev is not None:
                    rec.emission_rgb = ev
                    rec.flags |= MAT_HAS_EMISSION

            if "uv_gutter_center" in entry:
                ug = entry["uv_gutter_center"]
                if isinstance(ug, (list, tuple)) and len(ug) == 2 and all(_is_number(x) for x in ug):
                    rec.uv_gutter_center = (float(ug[0]), float(ug[1]))
                    rec.flags |= MAT_HAS_UV_GUTTER
                else:
                    errors.append(f"{ctx}.uv_gutter_center: expected [u, v]")

            # Explicit boolean flags on the material entry
            if entry.get("two_sided") is True:
                rec.flags |= MAT_TWO_SIDED
            if entry.get("foliage") is True:
                rec.flags |= MAT_FOLIAGE
            if entry.get("alpha_tested") is True:
                rec.flags |= MAT_ALPHA_TESTED
            if entry.get("glass_dielectric") is True:
                rec.flags |= MAT_GLASS_DIELECTRIC
            if entry.get("conductor") is True or entry.get("is_conductor") is True:
                rec.flags |= MAT_IS_CONDUCTOR
            if entry.get("disable_legacy_relief") is True:
                rec.flags |= MAT_DISABLE_LEGACY_RELIEF
            if entry.get("campaign_only") is True:
                rec.flags |= MAT_CAMPAIGN_ONLY
            elif entry.get("campaign_only") is False:
                rec.flags &= ~MAT_CAMPAIGN_ONLY
            if entry.get("zone_only") is True:
                rec.flags |= MAT_ZONE_ONLY
            elif entry.get("zone_only") is False:
                rec.flags &= ~MAT_ZONE_ONLY

            materials_out.append(rec)

        # 1) Explicit shader-tag keyed overrides (canonical runtime format)
        overrides = mat_sec.get("overrides")
        if overrides is not None:
            if not isinstance(overrides, dict):
                errors.append(f"{source_name}: materials.overrides must be an object")
            else:
                for st_key, ov in overrides.items():
                    if not isinstance(ov, dict):
                        errors.append(f"{source_name}: materials.overrides[{st_key!r}] must be an object")
                        continue
                    zname = str(ov.get("zone_name", _fold_path(st_key).rsplit("/", 1)[-1]))
                    _parse_material_entry(zname, ov, explicit_shader_tag=st_key, is_zone_only=False)

        # 2) Astra zones dict (as in chief-r15/handoff.json)
        zones = mat_sec.get("zones")
        if zones is not None:
            if not isinstance(zones, dict):
                errors.append(f"{source_name}: materials.zones must be an object")
            else:
                for zname, zdict in zones.items():
                    if not isinstance(zdict, dict):
                        continue
                    # Match zone to a retail shader tag if the tag ends with /<zname> (e.g. visor -> .../visor)
                    matched_tag = ""
                    for st in shader_tags_map:
                        if st.rsplit("/", 1)[-1] == str(zname).lower():
                            matched_tag = st
                            break
                    is_zonly = matched_tag == ""
                    _parse_material_entry(str(zname), zdict, explicit_shader_tag=matched_tag, is_zone_only=is_zonly)

        # 3) Direct zone dicts under materials (as in pilot-r4/handoff.json: vest, trousers, boot, lens)
        skip_mat_keys = {
            "space", "defaults", "zones", "overrides", "bake", "flags", "source",
            "units", "raw_diffuse_weight", "inst_cc_weight", "emission", "new_zones",
            "bake_only", "reference_shader", "study_equations", "finish",
            "optics", "optics_list", "gauge",
        }
        for mk, mv in mat_sec.items():
            if mk in skip_mat_keys or not isinstance(mv, dict):
                continue
            _parse_material_entry(str(mk), mv, explicit_shader_tag="", is_zone_only=True)

    # --- Section 4: Geometry, LODs, Feature Priorities & Attachments ---
    lods = [LodTierSpec() for _ in range(LOD_TIERS)]
    compact_tier = LodTierSpec()
    has_compact_tier = False
    attachments_out: List[AttachmentRecord] = []
    essential_cnt = desirable_cnt = optional_cnt = 0

    geo_sec = data.get("geometry")
    if not isinstance(geo_sec, dict):
        errors.append(f"{source_name}: missing required 'geometry' object")
    else:
        for fname, target in (("essential", "e"), ("desirable", "d"), ("optional", "o")):
            fv = geo_sec.get(fname)
            if fv is not None:
                if not isinstance(fv, list):
                    errors.append(f"{source_name}: geometry.{fname} must be a list")
                else:
                    if target == "e":
                        essential_cnt = len(fv)
                    elif target == "d":
                        desirable_cnt = len(fv)
                    else:
                        optional_cnt = len(fv)

        def _parse_lod_into(spec: LodTierSpec, entry: Dict[str, Any], ctx: str, is_far: bool = False) -> None:
            role = str(entry.get("role", "")).strip().lower()
            is_test_only = "test only" in role or entry.get("test_only") is True
            enabled_val = entry.get("enabled")
            if isinstance(enabled_val, bool):
                if enabled_val:
                    spec.flags |= LOD_ENABLED
            elif not is_test_only:
                spec.flags |= LOD_ENABLED
            if is_test_only:
                spec.flags |= LOD_TEST_ONLY
            if is_far and (spec.flags & LOD_ENABLED) != 0 and not is_test_only:
                nonlocal asset_flags
                asset_flags |= ASSET_FAR_ENABLED

            for tk in ("target_tris", "triangles", "armor_triangles"):
                if tk in entry:
                    tv = entry[tk]
                    if _is_int(tv) and tv >= 0:
                        spec.target_tris = int(tv)
                    else:
                        errors.append(f"{ctx}.{tk}: must be non-negative integer")
                    break

            for vk in ("target_verts", "vertices", "armor_vertices"):
                if vk in entry:
                    vv = entry[vk]
                    if _is_int(vv) and vv >= 0:
                        spec.target_verts = int(vv)
                    else:
                        errors.append(f"{ctx}.{vk}: must be non-negative integer")
                    break

            if "stock_min_tris" in entry:
                sv = entry["stock_min_tris"]
                if _is_int(sv) and sv >= 0:
                    spec.stock_min_tris = int(sv)
                else:
                    errors.append(f"{ctx}.stock_min_tris: must be non-negative integer")

            for pk in ("pn_subdiv_mode", "subdiv_k"):
                if pk in entry:
                    pv = entry[pk]
                    if _is_int(pv) and 0 <= pv <= 4:
                        spec.pn_subdiv_mode = int(pv)
                    else:
                        errors.append(f"{ctx}.{pk}: must be 0..4")
                    break

            for pmk in ("pn_max_tris", "max_tris"):
                if pmk in entry:
                    pm = entry[pmk]
                    if _is_int(pm) and pm >= 0:
                        spec.pn_max_tris = int(pm)
                    else:
                        errors.append(f"{ctx}.{pmk}: must be non-negative integer")
                    break

            for ek in ("max_error_wu", "waist_p95_wu", "bevel_width", "relief_amp"):
                if ek in entry:
                    ev = entry[ek]
                    if _is_number(ev) and float(ev) >= 0.0:
                        spec.max_error_wu = float(ev)
                    else:
                        errors.append(f"{ctx}.{ek}: must be >= 0")
                    break

            if "min_area_ratio" in entry:
                av = entry["min_area_ratio"]
                if _is_number(av) and 0.0 <= float(av) <= 1.0:
                    spec.min_area_ratio = float(av)
                else:
                    errors.append(f"{ctx}.min_area_ratio: must be in [0, 1]")

            if "crease_angle_deg" in entry:
                cv = entry["crease_angle_deg"]
                if _is_number(cv) and 0.0 <= float(cv) <= 180.0:
                    spec.crease_angle_deg = float(cv)
                else:
                    errors.append(f"{ctx}.crease_angle_deg: must be in [0, 180]")

            if "source_uv_hash" in entry and entry["source_uv_hash"] is not None:
                h = _parse_sha256(errors, f"{ctx}.source_uv_hash", entry["source_uv_hash"])
                if h is not None:
                    spec.source_uv_sha256 = h
                    spec.flags |= LOD_HAS_UV_HASH

            settings = entry.get("settings")
            if isinstance(settings, dict):
                for sk, attr in (
                    ("waist", "param_waist"),
                    ("collar", "param_collar"),
                    ("joint", "param_joint"),
                    ("crown", "param_crown"),
                    ("intakes", "param_intakes"),
                ):
                    if sk in settings:
                        sv = settings[sk]
                        if _is_number(sv) and float(sv) >= 0.0:
                            setattr(spec, attr, float(sv))
                        else:
                            errors.append(f"{ctx}.settings.{sk}: must be >= 0")

        def _parse_lod_entry(tier_idx: int, entry: Dict[str, Any], ctx: str) -> None:
            if not (0 <= tier_idx < LOD_TIERS):
                errors.append(f"{ctx}: invalid LOD tier index {tier_idx}")
                return
            _parse_lod_into(lods[tier_idx], entry, ctx, is_far=(tier_idx == 3))

        # Parse LOD proposals (chief-r15 list) / tiers (pistol-r42, sniper-r9 dict) / lods (canonical dict or list).
        # NEVER stuff 'compact' into lods[1] (Mid): route it exclusively to compact_tier!
        tier_name_map = {"near": 0, "lod0": 0, "mid": 1, "lod1": 1, "crowd": 2, "lod2": 2, "far": 3, "lod3": 3}
        if isinstance(geo_sec.get("lod_proposals"), list):
            for idx, item in enumerate(geo_sec["lod_proposals"]):
                if not isinstance(item, dict):
                    errors.append(f"{source_name}: geometry.lod_proposals[{idx}] must be an object")
                    continue
                t_idx = item.get("tier")
                if not _is_int(t_idx):
                    role_w = str(item.get("role", "")).strip().lower().split(" ")[0]
                    if role_w == "compact":
                        _parse_lod_into(compact_tier, item, f"{source_name}: geometry.lod_proposals[{idx}]")
                        has_compact_tier = True
                        continue
                    t_idx = tier_name_map.get(role_w, idx)
                _parse_lod_entry(int(t_idx), item, f"{source_name}: geometry.lod_proposals[{idx}]")
        elif isinstance(geo_sec.get("lods"), dict):
            for tname, tdict in geo_sec["lods"].items():
                if not isinstance(tdict, dict):
                    errors.append(f"{source_name}: geometry.lods.{tname} must be an object")
                    continue
                tkey = str(tname).strip().lower()
                if tkey == "compact":
                    _parse_lod_into(compact_tier, tdict, f"{source_name}: geometry.lods.{tname}")
                    has_compact_tier = True
                    continue
                t_idx = tier_name_map.get(tkey)
                if t_idx is None:
                    errors.append(f"{source_name}: geometry.lods unknown tier {tname!r}")
                    continue
                _parse_lod_entry(t_idx, tdict, f"{source_name}: geometry.lods.{tname}")
        elif isinstance(geo_sec.get("lods"), list):
            for idx, tdict in enumerate(geo_sec["lods"]):
                if isinstance(tdict, dict):
                    _parse_lod_entry(idx, tdict, f"{source_name}: geometry.lods[{idx}]")
        elif isinstance(geo_sec.get("tiers"), dict):
            for tname, tdict in geo_sec["tiers"].items():
                if not isinstance(tdict, dict):
                    continue
                tkey = str(tname).strip().lower()
                if tkey == "compact":
                    _parse_lod_into(compact_tier, tdict, f"{source_name}: geometry.tiers.{tname}")
                    has_compact_tier = True
                    continue
                t_idx = tier_name_map.get(tkey)
                if t_idx is not None:
                    _parse_lod_entry(t_idx, tdict, f"{source_name}: geometry.tiers.{tname}")

        if isinstance(geo_sec.get("compact"), dict):
            _parse_lod_into(compact_tier, geo_sec["compact"], f"{source_name}: geometry.compact")
            has_compact_tier = True

        # Parse attachments (canonical list OR pilot-r4 single attachment fields)
        raw_atts = geo_sec.get("attachments")
        if raw_atts is not None:
            if not isinstance(raw_atts, list):
                errors.append(f"{source_name}: geometry.attachments must be a list")
            else:
                for ai, ad in enumerate(raw_atts):
                    actx = f"{source_name}: geometry.attachments[{ai}]"
                    if not isinstance(ad, dict):
                        errors.append(f"{actx}: must be an object")
                        continue
                    aname = str(ad.get("name", f"attach_{ai}")).strip()
                    abone = str(ad.get("bone", ad.get("node", ""))).strip()
                    if not abone:
                        errors.append(f"{actx}: missing bone/node name")
                    _check_str_len(errors, f"{actx}.name", aname, 32)
                    _check_str_len(errors, f"{actx}.bone", abone, 40)
                    aflags = ATTACH_RIGID if ad.get("rigid", True) else 0
                    if ad.get("transmissive") is True:
                        aflags |= ATTACH_TRANSMISSIVE
                    budgets = [0, 0, 0, 0]
                    rb = ad.get("tri_budget")
                    if isinstance(rb, list):
                        for bi, bv in enumerate(rb[:4]):
                            if _is_int(bv) and bv >= 0:
                                budgets[bi] = int(bv)
                            else:
                                errors.append(f"{actx}.tri_budget[{bi}]: must be non-negative int")
                    xform = (1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0)
                    rx = ad.get("transform_rows") or ad.get("local_transform")
                    if rx is not None:
                        flat: List[float] = []
                        if isinstance(rx, list) and len(rx) == 4 and all(isinstance(r, list) and len(r) == 3 for r in rx):
                            for r in rx:
                                flat.extend(float(x) for x in r)
                        elif isinstance(rx, list) and len(rx) == 12 and all(_is_number(x) for x in rx):
                            flat = [float(x) for x in rx]
                        else:
                            errors.append(f"{actx}.transform_rows: expected 4x3 or 12 floats")
                        if len(flat) == 12:
                            xform = tuple(flat)
                            aflags |= ATTACH_HAS_XFORM
                    aior = float(ad.get("ior", 1.5))
                    if not (1.0 <= aior <= 4.0):
                        errors.append(f"{actx}.ior: must be in [1.0, 4.0]")
                    arough = float(ad.get("roughness", 0.0))
                    if not (0.0 <= arough <= 1.0):
                        errors.append(f"{actx}.roughness: must be in [0.0, 1.0]")
                    atint = (1.0, 1.0, 1.0)
                    if "tint_rgb" in ad:
                        tv = _as_vec3(errors, f"{actx}.tint_rgb", ad["tint_rgb"], lo=0.0, hi=1.0)
                        if tv is not None:
                            atint = tv
                    attachments_out.append(
                        AttachmentRecord(
                            name=aname,
                            bone_name=abone,
                            asset_index=asset_index,
                            flags=aflags,
                            tri_budget=(budgets[0], budgets[1], budgets[2], budgets[3]),
                            transform_rows=xform,
                            ior=aior,
                            roughness=arough,
                            tint_rgb=atint,
                        )
                    )
        elif isinstance(geo_sec.get("node"), str) and geo_sec.get("node"):
            # Pilot R4 style single attachment
            abone = str(geo_sec["node"]).strip()
            aflags = ATTACH_RIGID | ATTACH_TRANSMISSIVE
            budgets = [0, 0, 0, 0]
            pt = geo_sec.get("proposed_total_attachment_triangles")
            if isinstance(pt, list):
                for bi, bv in enumerate(pt[:4]):
                    if _is_int(bv) and bv >= 0:
                        budgets[bi] = int(bv)
            xform = (1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0)
            rx = geo_sec.get("model_to_head_local_rows")
            if isinstance(rx, list) and len(rx) == 4 and all(isinstance(r, list) and len(r) == 3 for r in rx):
                xform = tuple(float(x) for r in rx for x in r)
                aflags |= ATTACH_HAS_XFORM
            lens = mat_sec.get("lens", {}) if isinstance(mat_sec, dict) else {}
            aior = float(lens.get("ior", 1.51)) if isinstance(lens, dict) else 1.51
            atint = (1.0, 1.0, 1.0)
            if isinstance(lens, dict) and isinstance(lens.get("normal_incidence_transmission_tint_linear_rgb_before_fresnel"), list):
                tv = _as_vec3(
                    errors,
                    f"{source_name}: materials.lens.tint",
                    lens["normal_incidence_transmission_tint_linear_rgb_before_fresnel"],
                    lo=0.0,
                    hi=1.0,
                )
                if tv is not None:
                    atint = tv
            attachments_out.append(
                AttachmentRecord(
                    name="visor_pane",
                    bone_name=abone,
                    asset_index=asset_index,
                    flags=aflags,
                    tri_budget=(budgets[0], budgets[1], budgets[2], budgets[3]),
                    transform_rows=xform,
                    ior=aior,
                    roughness=0.04,
                    tint_rgb=atint,
                )
            )

    # --- Section 5: Dynamic Emitters ---
    emitters_out: List[EmitterRecord] = []
    raw_emitters = data.get("dynamic_emitters")
    if raw_emitters is None:
        raw_emitters = data.get("emitters", [])
    if not isinstance(raw_emitters, list):
        errors.append(f"{source_name}: dynamic_emitters must be a list")
    else:
        for ei, ed in enumerate(raw_emitters):
            ectx = f"{source_name}: dynamic_emitters[{ei}]"
            if not isinstance(ed, dict):
                errors.append(f"{ectx}: must be an object")
                continue
            raw_shape = str(ed.get("shape", ed.get("type", ""))).strip().lower()
            if raw_shape not in EMITTER_SHAPES:
                errors.append(f"{ectx}.shape: must be point|disk|rectangle|capsule, got {raw_shape!r}")
                continue
            shape = EMITTER_SHAPES[raw_shape]

            bone = str(ed.get("bone", ed.get("node", ""))).strip()
            if not bone:
                errors.append(f"{ectx}.bone: non-empty bone/node name required")
            _check_str_len(errors, f"{ectx}.bone", bone, 40)

            center = _as_vec3(errors, f"{ectx}.center", ed.get("center", ed.get("local_center", [0.0, 0.0, 0.0])))
            if center is None:
                center = (0.0, 0.0, 0.0)

            if "long_axis" in ed:
                long_axis = _as_unit_vec3(errors, f"{ectx}.long_axis", ed["long_axis"]) or (1.0, 0.0, 0.0)
            else:
                if shape in (EMITTER_RECTANGLE, EMITTER_CAPSULE):
                    errors.append(f"{ectx}.long_axis: required for {raw_shape} emitter")
                long_axis = (1.0, 0.0, 0.0)

            if "emission_normal" in ed:
                enorm = _as_unit_vec3(errors, f"{ectx}.emission_normal", ed["emission_normal"]) or (0.0, 0.0, -1.0)
            else:
                enorm = (0.0, 0.0, -1.0)

            # Full world-unit dimensions -> pre-halved once at compile/ingestion per Spec Section 5
            half_len = 0.0
            half_wid = 0.0
            radius = 0.0
            if shape == EMITTER_RECTANGLE:
                length = ed.get("length")
                width = ed.get("width")
                if not (_is_number(length) and float(length) > 0.0):
                    errors.append(f"{ectx}.length: rectangle requires positive full WU length")
                else:
                    half_len = 0.5 * float(length)
                if not (_is_number(width) and float(width) > 0.0):
                    errors.append(f"{ectx}.width: rectangle requires positive full WU width")
                else:
                    half_wid = 0.5 * float(width)
            elif shape == EMITTER_CAPSULE:
                length = ed.get("length")
                rad = ed.get("radius")
                if not (_is_number(length) and float(length) > 0.0):
                    errors.append(f"{ectx}.length: capsule requires positive full WU length")
                else:
                    half_len = 0.5 * float(length)
                if not (_is_number(rad) and float(rad) > 0.0):
                    errors.append(f"{ectx}.radius: capsule requires positive WU radius")
                else:
                    radius = float(rad)
            elif shape == EMITTER_DISK:
                rad = ed.get("radius")
                if not (_is_number(rad) and float(rad) > 0.0):
                    errors.append(f"{ectx}.radius: disk requires positive WU radius")
                else:
                    radius = float(rad)
            else:  # point
                rad = ed.get("radius", 0.0)
                if not (_is_number(rad) and float(rad) >= 0.0):
                    errors.append(f"{ectx}.radius: point requires non-negative WU radius")
                else:
                    radius = float(rad)

            hull_clearance = float(ed.get("hull_clearance", 0.0))
            if not math.isfinite(hull_clearance) or hull_clearance < 0.0:
                errors.append(f"{ectx}.hull_clearance: must be >= 0")
            reach = float(ed.get("reach", 0.0))
            if not math.isfinite(reach) or reach < 0.0:
                errors.append(f"{ectx}.reach: must be >= 0")

            inner_cos = float(ed.get("inner_cone_cos", -1.0))
            outer_cos = float(ed.get("outer_cone_cos", -1.0))
            if not (-1.0 <= inner_cos <= 1.0) or not (-1.0 <= outer_cos <= 1.0) or inner_cos < outer_cos:
                errors.append(f"{ectx}: invalid cone cosines (inner={inner_cos}, outer={outer_cos})")

            power = _as_vec3(
                errors,
                f"{ectx}.power_rgb",
                ed.get("power_rgb", ed.get("linear_rgb_power")),
                lo=0.0,
            )
            if power is None:
                power = (0.0, 0.0, 0.0)

            emitters_out.append(
                EmitterRecord(
                    bone_name=bone,
                    asset_index=asset_index,
                    shape=shape,
                    flags=0,
                    center=center,
                    long_axis=long_axis,
                    emission_normal=enorm,
                    half_length=half_len,
                    half_width=half_wid,
                    radius=radius,
                    hull_clearance=hull_clearance,
                    reach=reach,
                    inner_cone_cos=inner_cos,
                    outer_cone_cos=outer_cos,
                    power_rgb=power,
                )
            )

    # --- Section 6: Quality Policy (never stuff Compact into Mid) ---
    raw_qpol = manifest.get("quality_policy")
    if raw_qpol is None and isinstance(geo_sec, dict):
        raw_qpol = geo_sec.get("quality_policy")
    if raw_qpol is not None:
        if isinstance(raw_qpol, str) and raw_qpol.strip().lower() in QUALITY_NAMES:
            quality_policy = QUALITY_NAMES[raw_qpol.strip().lower()]
        elif _is_int(raw_qpol) and 0 <= raw_qpol <= QUALITY_FIXED_COMPACT:
            quality_policy = int(raw_qpol)
        else:
            errors.append(f"{source_name}: invalid quality_policy {raw_qpol!r}")
            quality_policy = QUALITY_DISTANCE_TIERED
    else:
        lod_note = str(geo_sec.get("lod", "")).lower() if isinstance(geo_sec, dict) else ""
        if has_compact_tier or "no distance switching" in lod_note or "fixed quality" in lod_note or "fixed fallback" in lod_note:
            quality_policy = QUALITY_FIXED_NEAR
        else:
            quality_policy = QUALITY_DISTANCE_TIERED

    raw_stier = manifest.get("selected_tier")
    if raw_stier is None and isinstance(geo_sec, dict):
        raw_stier = geo_sec.get("selected_tier")
    if raw_stier is not None:
        stier_map = {"near": TIER_NEAR, "mid": TIER_MID, "crowd": TIER_CROWD, "far": TIER_FAR, "compact": TIER_COMPACT}
        if isinstance(raw_stier, str) and raw_stier.strip().lower() in stier_map:
            selected_tier = stier_map[raw_stier.strip().lower()]
        elif _is_int(raw_stier) and 0 <= raw_stier <= TIER_COMPACT:
            selected_tier = int(raw_stier)
        else:
            errors.append(f"{source_name}: invalid selected_tier {raw_stier!r}")
            selected_tier = TIER_NEAR
    else:
        selected_tier = TIER_COMPACT if quality_policy == QUALITY_FIXED_COMPACT else TIER_NEAR

    # --- Section 7: External geometry/atlas.json & Provider-Defined Atlas Layout ---
    atlas_charts_out: List[AtlasChartRecord] = []
    atlas_crc = 0
    atlas_width = bake.atlas_width
    atlas_height = bake.atlas_height
    atlas_gutter_px = 0
    atlas_coord_mode = ATLAS_COORD_NONE

    bake_sec_ref = None
    if isinstance(mat_sec, dict):
        bake_sec_ref = mat_sec.get("bake") or data.get("bake")
    if isinstance(bake_sec_ref, dict) and _is_int(bake_sec_ref.get("gutter")):
        if int(bake_sec_ref["gutter"]) < 0:
            errors.append(f"{source_name}: materials.bake.gutter must be >= 0")
        else:
            atlas_gutter_px = int(bake_sec_ref["gutter"])

    atlas_ref: Optional[str] = None
    if isinstance(bake_sec_ref, dict) and isinstance(bake_sec_ref.get("layout"), str):
        if bake_sec_ref["layout"].strip().lower().endswith(".json"):
            atlas_ref = bake_sec_ref["layout"].strip()
    if atlas_ref is None and isinstance(uv_sec, dict) and isinstance(uv_sec.get("layout"), str):
        if uv_sec["layout"].strip().lower().endswith(".json"):
            atlas_ref = uv_sec["layout"].strip()

    atlas_obj: Optional[Dict[str, Any]] = None
    if isinstance(data.get("atlas"), dict):
        atlas_obj = data["atlas"]
        atlas_raw = json.dumps(atlas_obj, sort_keys=True, separators=(",", ":")).encode("utf-8")
        atlas_crc = zlib.crc32(atlas_raw) & 0xFFFFFFFF
    elif atlas_ref is not None:
        resolved_atlas = _resolve_external_path(atlas_ref, base_dir)
        if resolved_atlas is None:
            errors.append(f"{source_name}: missing referenced atlas layout {atlas_ref!r}")
        else:
            try:
                atlas_raw = resolved_atlas.read_bytes()
                atlas_crc = zlib.crc32(atlas_raw) & 0xFFFFFFFF
                parsed_atlas = json.loads(atlas_raw.decode("utf-8"))
                if not isinstance(parsed_atlas, dict):
                    errors.append(f"{source_name}: atlas layout {atlas_ref!r} must be a JSON object")
                else:
                    atlas_obj = parsed_atlas
            except Exception as exc:
                errors.append(f"{source_name}: failed to parse atlas layout {atlas_ref!r}: {exc}")

    # Build recipe_id -> part_id mapping from materials.bake.recipe_ids when available
    recipe_to_part_hint: Dict[int, int] = {}
    if isinstance(bake_sec_ref, dict) and isinstance(bake_sec_ref.get("recipe_ids"), dict):
        rkeys = sorted(int(k) for k in bake_sec_ref["recipe_ids"].keys() if str(k).isdigit())
        if recipe_kind == RECIPE_KINDS["sniper_r9"]:
            # Sniper R9 retail parts are 0 (metal/recipe 10) and 2 (grip/recipe 11)
            recipe_to_part_hint = {10: 0, 11: 2}
        else:
            for idx_rk, rk in enumerate(rkeys):
                recipe_to_part_hint[rk] = idx_rk

    # Zone study_id -> zone name map for friendly Pistol chart labeling
    pistol_zone_by_part_study: Dict[Tuple[int, int], str] = {}
    if isinstance(mat_sec, dict) and isinstance(mat_sec.get("zones"), dict):
        for zn, zd in mat_sec["zones"].items():
            if not isinstance(zd, dict) or not _is_int(zd.get("study_id")):
                continue
            st = _fold_path(str(zd.get("shader_tag", "")))
            pid_guess = 1 if st.endswith("/black") else 0
            pistol_zone_by_part_study[(pid_guess, int(zd["study_id"]))] = str(zn)

    if atlas_obj is not None:
        raw_asize = atlas_obj.get("size")
        if _is_int(raw_asize) and raw_asize > 0:
            aw, ah = int(raw_asize), int(raw_asize)
        elif (
            isinstance(raw_asize, (list, tuple))
            and len(raw_asize) == 2
            and _is_int(raw_asize[0])
            and _is_int(raw_asize[1])
            and raw_asize[0] > 0
            and raw_asize[1] > 0
        ):
            aw, ah = int(raw_asize[0]), int(raw_asize[1])
        else:
            errors.append(f"{source_name}: atlas.json missing valid 'size'")
            aw, ah = 0, 0

        if aw > 0 and ah > 0:
            if isinstance(bake_sec_ref, dict) and isinstance(bake_sec_ref.get("size"), (list, tuple)) and len(bake_sec_ref["size"]) == 2:
                bw, bh = bake_sec_ref["size"]
                if _is_int(bw) and _is_int(bh) and (int(bw) != aw or int(bh) != ah):
                    errors.append(f"{source_name}: atlas.json size {aw}x{ah} disagrees with materials.bake.size {bw}x{bh}")
            atlas_width, atlas_height = aw, ah
            bake.atlas_width, bake.atlas_height = aw, ah

        raw_agutter = atlas_obj.get("gutter")
        if raw_agutter is not None:
            if not (_is_int(raw_agutter) and raw_agutter >= 0):
                errors.append(f"{source_name}: atlas.json gutter must be non-negative integer")
            else:
                agutter = int(raw_agutter)
                if isinstance(bake_sec_ref, dict) and _is_int(bake_sec_ref.get("gutter")) and int(bake_sec_ref["gutter"]) != agutter:
                    errors.append(
                        f"{source_name}: atlas.json gutter ({agutter}) disagrees with materials.bake.gutter ({bake_sec_ref['gutter']})"
                    )
                atlas_gutter_px = agutter
                if bake.gutter_band_count == 0:
                    bake.gutter_band_count = agutter

        origin_str = str(atlas_obj.get("origin", "top left")).lower()
        base_chart_flags = CHART_TOP_LEFT_ORIGIN if "top" in origin_str else 0

        if isinstance(atlas_obj.get("parts"), dict):
            # Pistol R42 style: keyed by (part_id, chart_id) with min_p / max_p
            atlas_coord_mode = ATLAS_COORD_MIN_MAX_P
            part_keys_sorted = sorted(atlas_obj["parts"].keys(), key=lambda x: int(x) if str(x).isdigit() else 0)
            chart_part_counts: Dict[int, int] = {}
            for pk in part_keys_sorted:
                pdict = atlas_obj["parts"][pk]
                if isinstance(pdict, dict):
                    for ck in pdict.keys():
                        if str(ck).isdigit():
                            cid_i = int(ck)
                            chart_part_counts[cid_i] = chart_part_counts.get(cid_i, 0) + 1

            for pk in part_keys_sorted:
                if not str(pk).isdigit():
                    errors.append(f"{source_name}: atlas.json parts key {pk!r} must be integer")
                    continue
                pid = int(pk)
                pdict = atlas_obj["parts"][pk]
                if not isinstance(pdict, dict):
                    errors.append(f"{source_name}: atlas.json parts[{pk!r}] must be an object")
                    continue
                mat_tok = 10 + pid
                if isinstance(bake_sec_ref, dict) and isinstance(bake_sec_ref.get("recipe_ids"), dict):
                    rkeys = sorted(int(k) for k in bake_sec_ref["recipe_ids"].keys() if str(k).isdigit())
                    if pid < len(rkeys):
                        mat_tok = rkeys[pid]
                for ck in sorted(pdict.keys(), key=lambda x: int(x) if str(x).isdigit() else 0):
                    if not str(ck).isdigit():
                        errors.append(f"{source_name}: atlas.json parts[{pk}][{ck!r}] must be integer")
                        continue
                    cid = int(ck)
                    cd = pdict[ck]
                    cctx = f"{source_name}: atlas.parts[{pid}][{cid}]"
                    if not isinstance(cd, dict):
                        errors.append(f"{cctx}: must be an object")
                        continue
                    xywh = cd.get("xywh")
                    min_p = cd.get("min_p")
                    max_p = cd.get("max_p")
                    if not (isinstance(xywh, list) and len(xywh) == 4 and all(_is_number(v) for v in xywh)):
                        errors.append(f"{cctx}.xywh: expected [x, y, w, h]")
                        continue
                    if not (isinstance(min_p, list) and len(min_p) == 2 and all(_is_number(v) for v in min_p)):
                        errors.append(f"{cctx}.min_p: expected [u, v]")
                        continue
                    if not (isinstance(max_p, list) and len(max_p) == 2 and all(_is_number(v) for v in max_p)):
                        errors.append(f"{cctx}.max_p: expected [u, v]")
                        continue
                    x, y, w, h = (float(xywh[0]), float(xywh[1]), float(xywh[2]), float(xywh[3]))
                    if w <= 2.0 * atlas_gutter_px or h <= 2.0 * atlas_gutter_px:
                        errors.append(f"{cctx}.xywh: inner area non-positive for gutter={atlas_gutter_px}")
                        continue
                    if atlas_width > 0 and atlas_height > 0 and (x < 0 or y < 0 or x + w > atlas_width or y + h > atlas_height):
                        errors.append(f"{cctx}.xywh: rect [{x},{y},{w},{h}] outside {atlas_width}x{atlas_height}")
                        continue
                    cflags = base_chart_flags
                    if chart_part_counts.get(cid, 0) > 1:
                        cflags |= CHART_SHARED_CHART_ID
                    if recipe_kind == RECIPE_KINDS["pistol_r42"] and pid == 1 and cid in (30, 31):
                        cflags |= CHART_OPTIC_INSERT
                    bones = cd.get("bones", [])
                    bname = str(bones[0]).strip() if isinstance(bones, list) and bones else ""
                    zname = pistol_zone_by_part_study.get((pid, cid), f"p{pid}_c{cid}")
                    atlas_charts_out.append(
                        AtlasChartRecord(
                            zone_name=zname,
                            bone_name=bname,
                            asset_index=asset_index,
                            part_id=pid,
                            chart_id=cid,
                            material_idx=mat_tok,
                            coord_mode=ATLAS_COORD_MIN_MAX_P,
                            zone_id=cid if (pid, cid) in pistol_zone_by_part_study else UNASSIGNED_U32,
                            flags=cflags,
                            gutter_px=atlas_gutter_px,
                            u0=x / float(atlas_width),
                            v0=y / float(atlas_height),
                            u1=(x + w) / float(atlas_width),
                            v1=(y + h) / float(atlas_height),
                            src_min=(float(min_p[0]), float(min_p[1])),
                            src_max=(float(max_p[0]), float(max_p[1])),
                            origin=(x, y),
                            scale=(w, h),
                        )
                    )
        elif isinstance(atlas_obj.get("zones"), dict):
            # Sniper R9 style: keyed by (part_id from recipe, zone_id) with signed min_uv512 / max_uv512
            atlas_coord_mode = ATLAS_COORD_SIGNED_UV512
            parsed_zones: List[AtlasChartRecord] = []
            for zk, zd in atlas_obj["zones"].items():
                if not str(zk).isdigit() or not isinstance(zd, dict):
                    errors.append(f"{source_name}: atlas.json zones[{zk!r}] must be int-keyed object")
                    continue
                zid = int(zk)
                zctx = f"{source_name}: atlas.zones[{zid}]"
                xywh = zd.get("xywh")
                min_uv = zd.get("min_uv512")
                max_uv = zd.get("max_uv512")
                recipe_tok = zd.get("recipe", 0)
                if not (_is_int(recipe_tok) and recipe_tok >= 0):
                    errors.append(f"{zctx}.recipe: expected non-negative int")
                    continue
                if not (isinstance(xywh, list) and len(xywh) == 4 and all(_is_number(v) for v in xywh)):
                    errors.append(f"{zctx}.xywh: expected [x, y, w, h]")
                    continue
                if not (isinstance(min_uv, list) and len(min_uv) == 2 and all(_is_number(v) for v in min_uv)):
                    errors.append(f"{zctx}.min_uv512: expected [u, v]")
                    continue
                if not (isinstance(max_uv, list) and len(max_uv) == 2 and all(_is_number(v) for v in max_uv)):
                    errors.append(f"{zctx}.max_uv512: expected [u, v]")
                    continue
                x, y, w, h = (float(xywh[0]), float(xywh[1]), float(xywh[2]), float(xywh[3]))
                if w <= 2.0 * atlas_gutter_px or h <= 2.0 * atlas_gutter_px:
                    errors.append(f"{zctx}.xywh: inner area non-positive for gutter={atlas_gutter_px}")
                    continue
                if atlas_width > 0 and atlas_height > 0 and (x < 0 or y < 0 or x + w > atlas_width or y + h > atlas_height):
                    errors.append(f"{zctx}.xywh: rect [{x},{y},{w},{h}] outside {atlas_width}x{atlas_height}")
                    continue
                pid = recipe_to_part_hint.get(int(recipe_tok), 0 if int(recipe_tok) == 10 else 2)
                cflags = base_chart_flags
                if float(min_uv[0]) < 0.0:
                    cflags |= CHART_NEGATIVE_U_GRID
                if zid == 35:
                    cflags |= CHART_ZONE35_RIGHT_HALF
                if zid in (32, 33, 34):
                    cflags |= CHART_POSITIVE_BRANCH
                zname = str(zd.get("zone", f"zone_{zid}")).strip()
                parsed_zones.append(
                    AtlasChartRecord(
                        zone_name=zname,
                        bone_name="",
                        asset_index=asset_index,
                        part_id=pid,
                        chart_id=zid,
                        material_idx=int(recipe_tok),
                        coord_mode=ATLAS_COORD_SIGNED_UV512,
                        zone_id=zid,
                        flags=cflags,
                        gutter_px=atlas_gutter_px,
                        u0=x / float(atlas_width),
                        v0=y / float(atlas_height),
                        u1=(x + w) / float(atlas_width),
                        v1=(y + h) / float(atlas_height),
                        src_min=(float(min_uv[0]), float(min_uv[1])),
                        src_max=(float(max_uv[0]), float(max_uv[1])),
                        origin=(x, y),
                        scale=(w, h),
                    )
                )
            parsed_zones.sort(key=lambda c: (c.part_id, c.chart_id))
            atlas_charts_out.extend(parsed_zones)
        else:
            errors.append(f"{source_name}: atlas.json must contain 'parts' or 'zones'")
    elif (asset_flags & ASSET_PROVIDER_LAYOUT) != 0 or recipe_kind == RECIPE_KINDS["chief_r15"]:
        atlas_coord_mode = ATLAS_COORD_PROVIDER_DEFINED
        asset_flags |= ASSET_PROVIDER_LAYOUT
        if atlas_width == 0:
            atlas_width = bake.atlas_width or 512
        if atlas_height == 0:
            atlas_height = bake.atlas_height or 512

    # --- Section 8: Per-Part Retail Fingerprints (retail.json or inline retail_parts) ---
    retail_parts_out: List[RetailPartRecord] = []
    retail_ref: Optional[str] = None
    if isinstance(uv_sec, dict):
        for rk in ("path", "membership"):
            rv = uv_sec.get(rk)
            if isinstance(rv, str) and rv.strip().lower().endswith(".json"):
                retail_ref = rv.strip()
                break
    if retail_ref is None and isinstance(geo_sec, dict):
        rv = geo_sec.get("retail_counts")
        if isinstance(rv, str) and rv.strip().lower().endswith(".json"):
            retail_ref = rv.strip()

    retail_data: Any = None
    if isinstance(data.get("retail_parts"), list):
        retail_data = data["retail_parts"]
    elif retail_ref is not None and base_dir is not None:
        resolved_retail = _resolve_external_path(retail_ref, base_dir)
        if resolved_retail is None:
            errors.append(f"{source_name}: missing referenced retail fingerprint file {retail_ref!r}")
        else:
            try:
                retail_data = json.loads(resolved_retail.read_text(encoding="utf-8"))
            except Exception as exc:
                errors.append(f"{source_name}: failed to parse retail file {retail_ref!r}: {exc}")

    # Optional verification.results (e.g. Pistol R42 results.json protected_faces = 1444)
    results_protected_faces = 0
    ver_sec = data.get("verification")
    if isinstance(ver_sec, dict) and isinstance(ver_sec.get("results"), str) and base_dir is not None:
        res_path = _resolve_external_path(ver_sec["results"].strip(), base_dir)
        if res_path is not None:
            try:
                res_obj = json.loads(res_path.read_text(encoding="utf-8"))
                if isinstance(res_obj, dict):
                    for k in ("near", "r42", "compact"):
                        sub = res_obj.get(k)
                        if isinstance(sub, dict) and _is_int(sub.get("protected_faces")) and sub["protected_faces"] > 0:
                            results_protected_faces = int(sub["protected_faces"])
                            break
            except Exception:
                pass

    def _expand_ranges(ranges_list: Any) -> List[int]:
        out: List[int] = []
        if not isinstance(ranges_list, list):
            return out
        for item in ranges_list:
            if isinstance(item, list) and len(item) == 2 and _is_int(item[0]) and _is_int(item[1]):
                lo, hi = int(item[0]), int(item[1])
                if lo <= hi:
                    out.extend(range(lo, hi + 1))
        return out

    if isinstance(retail_data, list):
        # Pistol R42 / Sniper R9 / canonical retail_parts list
        shader_list = list(shader_tags_map.keys())
        for idx_rp, rp in enumerate(retail_data):
            if not isinstance(rp, dict):
                errors.append(f"{source_name}: retail_parts[{idx_rp}] must be an object")
                continue
            pid = int(rp["part"]) if _is_int(rp.get("part")) else idx_rp
            v_cnt = int(rp.get("vertices", rp.get("vertex_count", 0)) or 0)
            t_cnt = int(rp.get("triangles", rp.get("triangle_count", rp.get("tri_count", 0))) or 0)
            rlod = int(rp.get("retail_lod", 0) or 0)
            rflags = 0

            raw_sh = rp.get("shader") or rp.get("shader_tag") or ""
            if not raw_sh and recipe_kind == RECIPE_KINDS["sniper_r9"]:
                if pid == 0:
                    raw_sh = "weapons/sniper rifle/shaders/sniper rifle metal"
                elif pid == 2:
                    raw_sh = "weapons/sniper rifle/shaders/sniper rifle grip"
            elif not raw_sh and idx_rp < len(shader_list):
                raw_sh = shader_list[idx_rp]
            sh_folded = _fold_path(str(raw_sh)) if raw_sh else ""
            if sh_folded:
                rflags |= RPART_HAS_SHADER_TAG

            uv_sha = b"\x00" * 32
            if rp.get("canonical_uv_sha256") or rp.get("uv_sha256"):
                h = _parse_sha256(
                    errors,
                    f"{source_name}: retail_parts[{idx_rp}].uv_sha256",
                    rp.get("canonical_uv_sha256", rp.get("uv_sha256")),
                )
                if h is not None:
                    uv_sha = h
                    rflags |= RPART_HAS_UV_SHA256

            src_sha = b"\x00" * 32
            if rp.get("source_sha256"):
                h = _parse_sha256(errors, f"{source_name}: retail_parts[{idx_rp}].source_sha256", rp["source_sha256"])
                if h is not None:
                    src_sha = h
                    rflags |= RPART_HAS_SOURCE_SHA256

            prot_cnt = 0
            prot_crc = 0
            if isinstance(rp.get("protected_face_indices"), list):
                pidx = [int(x) for x in rp["protected_face_indices"] if _is_int(x) and x >= 0]
                prot_cnt = len(pidx)
                prot_crc = protected_faces_crc32(pidx)
                if prot_cnt > 0:
                    rflags |= RPART_HAS_PROTECTED_CRC
            elif isinstance(rp.get("protected_face_ranges"), list):
                pidx = _expand_ranges(rp["protected_face_ranges"])
                prot_cnt = len(pidx)
                prot_crc = protected_faces_crc32(pidx)
                if prot_cnt > 0:
                    rflags |= RPART_HAS_PROTECTED_CRC
            elif isinstance(rp.get("charts"), list):
                # Sniper R9 retail.json: extract exact "preserve R7" protected face ranges
                pidx = []
                for ch_item in rp["charts"]:
                    if isinstance(ch_item, dict) and str(ch_item.get("name", "")).strip().lower() == "preserve r7":
                        pidx.extend(_expand_ranges(ch_item.get("ranges")))
                if pidx:
                    uniq = sorted(set(pidx))
                    prot_cnt = len(uniq)
                    prot_crc = protected_faces_crc32(uniq)
                    rflags |= RPART_HAS_PROTECTED_CRC

            if _is_int(rp.get("protected_face_count")) and rp["protected_face_count"] > 0:
                prot_cnt = int(rp["protected_face_count"])
            if rp.get("protected_face_crc") is not None:
                raw_pcrc = rp["protected_face_crc"]
                if _is_int(raw_pcrc) and 0 <= raw_pcrc <= 0xFFFFFFFF:
                    prot_crc = int(raw_pcrc)
                    rflags |= RPART_HAS_PROTECTED_CRC
                elif isinstance(raw_pcrc, str):
                    try:
                        prot_crc = int(raw_pcrc, 16) & 0xFFFFFFFF
                        rflags |= RPART_HAS_PROTECTED_CRC
                    except ValueError:
                        errors.append(f"{source_name}: retail_parts[{idx_rp}].protected_face_crc invalid hex")

            if prot_cnt == 0 and pid == 0 and results_protected_faces > 0:
                prot_cnt = results_protected_faces

            retail_parts_out.append(
                RetailPartRecord(
                    shader_tag=sh_folded,
                    asset_index=asset_index,
                    part_id=pid,
                    retail_lod=rlod,
                    vertex_count=v_cnt,
                    tri_count=t_cnt,
                    protected_face_count=prot_cnt,
                    protected_face_crc=prot_crc,
                    flags=rflags,
                    uv_sha256=uv_sha,
                    source_sha256=src_sha,
                )
            )
    elif isinstance(retail_data, dict):
        # Chief R15 style retail.json (lods[], charts[], armor_face_ranges[])
        rlods = retail_data.get("lods", [])
        if isinstance(rlods, list) and rlods and isinstance(rlods[0], dict):
            lod0_uv_sha = lods[0].source_uv_sha256 if (lods[0].flags & LOD_HAS_UV_HASH) else (b"\x00" * 32)
            has_lod0_uv = (lods[0].flags & LOD_HAS_UV_HASH) != 0
            # Armor face ranges CRC if present
            armor_faces: List[int] = []
            afr = retail_data.get("armor_face_ranges")
            if isinstance(afr, list):
                for item in afr:
                    if isinstance(item, list) and len(item) >= 2 and _is_int(item[0]) and _is_int(item[1]):
                        start, cnt = int(item[0]), int(item[1])
                        armor_faces.extend(range(start, start + cnt))
            armor_crc = protected_faces_crc32(armor_faces) if armor_faces else 0

            for pid_c, (sh_raw, counts) in enumerate(rlods[0].items()):
                if not isinstance(counts, dict):
                    continue
                sh_f = _fold_path(str(sh_raw))
                is_armor = sh_f.endswith("/armor")
                rflags = RPART_HAS_SHADER_TAG
                uv_bytes = lod0_uv_sha if (is_armor and has_lod0_uv) else (b"\x00" * 32)
                if is_armor and has_lod0_uv:
                    rflags |= RPART_HAS_UV_SHA256
                pcnt = len(armor_faces) if (is_armor and armor_faces) else 0
                pcrc = armor_crc if (is_armor and armor_faces) else 0
                if pcnt > 0:
                    rflags |= RPART_HAS_PROTECTED_CRC
                retail_parts_out.append(
                    RetailPartRecord(
                        shader_tag=sh_f,
                        asset_index=asset_index,
                        part_id=pid_c,
                        retail_lod=0,
                        vertex_count=int(counts.get("vertices", 0) or 0),
                        tri_count=int(counts.get("triangles", 0) or 0),
                        protected_face_count=pcnt,
                        protected_face_crc=pcrc,
                        flags=rflags,
                        uv_sha256=uv_bytes,
                    )
                )
        # Provider-defined retail chart bounds (e.g. Chief R15 26 charts)
        if atlas_coord_mode == ATLAS_COORD_PROVIDER_DEFINED and not atlas_charts_out and isinstance(retail_data.get("charts"), list):
            aw_f = float(atlas_width or 512)
            ah_f = float(atlas_height or 512)
            for ch_item in retail_data["charts"]:
                if not isinstance(ch_item, dict) or not _is_int(ch_item.get("chart")):
                    continue
                bpx = ch_item.get("bounds_px")
                if not (isinstance(bpx, list) and len(bpx) == 4 and all(_is_number(v) for v in bpx)):
                    continue
                u0_px, v0_px, u1_px, v1_px = (float(bpx[0]), float(bpx[1]), float(bpx[2]), float(bpx[3]))
                nodes_list = ch_item.get("nodes", [])
                bname = str(nodes_list[0]).strip() if isinstance(nodes_list, list) and nodes_list else ""
                cid = int(ch_item["chart"])
                atlas_charts_out.append(
                    AtlasChartRecord(
                        zone_name=f"chart_{cid}",
                        bone_name=bname,
                        asset_index=asset_index,
                        part_id=0,
                        chart_id=cid,
                        material_idx=0,
                        coord_mode=ATLAS_COORD_PROVIDER_DEFINED,
                        zone_id=UNASSIGNED_U32,
                        flags=CHART_TOP_LEFT_ORIGIN,
                        gutter_px=atlas_gutter_px,
                        u0=u0_px / aw_f,
                        v0=v0_px / ah_f,
                        u1=u1_px / aw_f,
                        v1=v1_px / ah_f,
                        src_min=(u0_px, v0_px),
                        src_max=(u1_px, v1_px),
                        origin=(u0_px, v0_px),
                        scale=(max(u1_px - u0_px, 0.0), max(v1_px - v0_px, 0.0)),
                    )
                )

    # --- Section 9: Rigid Batch Descriptors ---
    rigid_batches_out: List[RigidBatchRecord] = []
    if isinstance(geo_sec, dict):
        retail_nodes = geo_sec.get("retail_nodes", [])
        if not isinstance(retail_nodes, list):
            retail_nodes = []

        def _parse_batch_list(batch_list: Any, is_compact: bool) -> None:
            if not isinstance(batch_list, list):
                return
            for bdict in batch_list:
                if not isinstance(bdict, dict):
                    continue
                node_idx = int(bdict.get("node", bdict.get("node_index", 0)) or 0)
                bname = str(bdict.get("bone", bdict.get("node_name", ""))).strip()
                if not bname and 0 <= node_idx < len(retail_nodes):
                    bname = str(retail_nodes[node_idx]).strip()
                if "part" in bdict and _is_int(bdict["part"]):
                    pid = int(bdict["part"])
                    mat_i = 10 + pid
                elif "recipe" in bdict and _is_int(bdict["recipe"]):
                    mat_i = int(bdict["recipe"])
                    pid = recipe_to_part_hint.get(mat_i, 0 if mat_i == 10 else 2)
                else:
                    pid = int(bdict.get("part_id", 0) or 0)
                    mat_i = int(bdict.get("material_idx", pid) or 0)
                bflags = BATCH_RIGID if bdict.get("rigid", True) else 0
                if is_compact:
                    bflags |= BATCH_TIER_COMPACT
                if bdict.get("optional_split") is True:
                    bflags |= BATCH_OPTIONAL_SPLIT
                scale_h = float(bdict.get("scale_hint", 1.0))
                if "scale_hint" in bdict and abs(scale_h - 1.0) > 1e-6:
                    bflags |= BATCH_HAS_SCALE
                elif recipe_kind == RECIPE_KINDS["pistol_r42"] and bname.lower() == "frame slide":
                    scale_h = 1.15
                    bflags |= BATCH_HAS_SCALE
                rigid_batches_out.append(
                    RigidBatchRecord(
                        node_name=bname,
                        asset_index=asset_index,
                        part_id=pid,
                        material_idx=mat_i,
                        node_index=node_idx,
                        node_name_hash=_node_name_hash(bname),
                        rigid_flag=bflags,
                        vertex_count=int(bdict.get("vertices", bdict.get("vertex_count", 0)) or 0),
                        tri_count=int(bdict.get("triangles", bdict.get("tri_count", 0)) or 0),
                        scale_hint=scale_h,
                    )
                )

        if isinstance(geo_sec.get("rigid_batches"), list):
            _parse_batch_list(geo_sec["rigid_batches"], is_compact=False)
        elif isinstance(geo_sec.get("tiers"), dict):
            near_t = geo_sec["tiers"].get("near")
            if isinstance(near_t, dict) and isinstance(near_t.get("batches"), list):
                _parse_batch_list(near_t["batches"], is_compact=False)
            comp_t = geo_sec["tiers"].get("compact")
            if isinstance(comp_t, dict) and isinstance(comp_t.get("batches"), list):
                _parse_batch_list(comp_t["batches"], is_compact=True)
        elif isinstance(geo_sec.get("lod_proposals"), list) and geo_sec["lod_proposals"]:
            # Chief R15: record LOD0 group rigid-split eligibility (single-bone groups marked OPTIONAL_SPLIT)
            prop0 = geo_sec["lod_proposals"][0]
            if isinstance(prop0, dict) and isinstance(prop0.get("groups"), dict):
                chief_nodes = retail_data.get("nodes", []) if isinstance(retail_data, dict) else []
                for gidx, (gname, ginfo) in enumerate(prop0["groups"].items()):
                    if not isinstance(ginfo, dict):
                        continue
                    gbones = ginfo.get("bones", [])
                    is_single = isinstance(gbones, list) and len(gbones) == 1
                    bname = str(gbones[0]) if is_single else str(gname)
                    nidx = chief_nodes.index(bname) if (is_single and bname in chief_nodes) else gidx
                    bflags = (BATCH_RIGID | BATCH_OPTIONAL_SPLIT) if is_single else 0
                    rigid_batches_out.append(
                        RigidBatchRecord(
                            node_name=bname,
                            asset_index=asset_index,
                            part_id=1 if gname == "visor" else 0,
                            material_idx=1 if gname == "visor" else 0,
                            node_index=nidx,
                            node_name_hash=_node_name_hash(bname),
                            rigid_flag=bflags,
                            vertex_count=int(ginfo.get("vertices", 0) or 0),
                            tri_count=int(ginfo.get("triangles", 0) or 0),
                            scale_hint=1.0,
                        )
                    )

    # --- Section 10: Declarative Optics / Attachments / Display-Hooks ---
    optics_out: List[OpticRecord] = []
    raw_optics_list = None
    if isinstance(mat_sec, dict) and isinstance(mat_sec.get("optics_list"), list):
        raw_optics_list = mat_sec["optics_list"]
    elif isinstance(geo_sec, dict) and isinstance(geo_sec.get("optics"), list):
        raw_optics_list = geo_sec["optics"]

    if isinstance(raw_optics_list, list):
        for oi, od in enumerate(raw_optics_list):
            octx = f"{source_name}: optics[{oi}]"
            if not isinstance(od, dict):
                errors.append(f"{octx}: must be an object")
                continue
            okind_raw = od.get("optic_kind", od.get("kind", "none"))
            if isinstance(okind_raw, str) and okind_raw.strip().lower() in OPTIC_KIND_NAMES:
                okind = OPTIC_KIND_NAMES[okind_raw.strip().lower()]
            elif _is_int(okind_raw) and 0 <= okind_raw <= OPTIC_TRANSMISSIVE_VISOR:
                okind = int(okind_raw)
            else:
                errors.append(f"{octx}.optic_kind: invalid value {okind_raw!r}")
                continue
            otint = _as_vec3(errors, f"{octx}.tint", od.get("tint", [1.0, 1.0, 1.0]), lo=0.0) or (1.0, 1.0, 1.0)
            oabs = _as_vec3(errors, f"{octx}.absorption_rgb", od.get("absorption_rgb", [0.0, 0.0, 0.0]), lo=0.0) or (0.0, 0.0, 0.0)
            optics_out.append(
                OpticRecord(
                    name=str(od.get("name", f"optic_{oi}")).strip(),
                    mount_node=str(od.get("mount_node", od.get("bone", ""))).strip(),
                    asset_index=asset_index,
                    optic_kind=okind,
                    mount_node_index=int(od.get("mount_node_index", UNASSIGNED_U32)),
                    part_id=int(od.get("part_id", UNASSIGNED_U32)),
                    chart_id=int(od.get("chart_id", UNASSIGNED_U32)),
                    hook_flags=int(od.get("hook_flags", 0)),
                    ior=float(od.get("ior", 1.5)),
                    roughness=float(od.get("roughness", 0.0)),
                    f0=float(od.get("f0", od.get("F0", 0.04))),
                    thickness=float(od.get("thickness", 0.0)),
                    tint=otint,
                    absorption_rgb=oabs,
                )
            )
    elif isinstance(mat_sec, dict):
        # Pistol R42 two-interface optics (materials.optics dict)
        p_opt = mat_sec.get("optics")
        if isinstance(p_opt, dict) and p_opt.get("interfaces") == 2:
            ior_v = float(p_opt.get("ior", 1.498))
            f0_v = float(p_opt.get("F0", p_opt.get("f0", 0.0397)))
            rough_v = float(p_opt.get("roughness", 0.094))
            abs_raw = p_opt.get("absorption_per_WU", [70.0, 140.0, 280.0])
            abs_v = _as_vec3(errors, f"{source_name}: materials.optics.absorption_per_WU", abs_raw, lo=0.0) or (70.0, 140.0, 280.0)
            em_sec = mat_sec.get("emission", {}) if isinstance(mat_sec.get("emission"), dict) else {}
            amber_tint = tuple(float(x) for x in em_sec.get("amber_peak", [0.48, 0.185, 0.014]))
            front_tint = tuple(float(x) for x in em_sec.get("rear_insert", [0.043, 0.00055, 0.00023]))
            hflags = OPTIC_HOOK_TWO_INTERFACE | OPTIC_HOOK_HAS_ABSORPTION | OPTIC_HOOK_EMBEDDED_CHARTS
            optics_out.append(
                OpticRecord(
                    name="amber_rear_insert",
                    mount_node="frame slide",
                    asset_index=asset_index,
                    optic_kind=OPTIC_TWO_INTERFACE_INSERT,
                    mount_node_index=2,
                    part_id=1,
                    chart_id=30,
                    hook_flags=hflags,
                    ior=ior_v,
                    roughness=rough_v,
                    f0=f0_v,
                    thickness=0.0005,
                    tint=(amber_tint[0], amber_tint[1], amber_tint[2]),
                    absorption_rgb=abs_v,
                )
            )
            optics_out.append(
                OpticRecord(
                    name="front_red_insert",
                    mount_node="frame gun",
                    asset_index=asset_index,
                    optic_kind=OPTIC_TWO_INTERFACE_INSERT,
                    mount_node_index=0,
                    part_id=1,
                    chart_id=31,
                    hook_flags=hflags,
                    ior=ior_v,
                    roughness=rough_v,
                    f0=f0_v,
                    thickness=0.0005,
                    tint=(front_tint[0], front_tint[1], front_tint[2]),
                    absorption_rgb=abs_v,
                )
            )
        # Sniper R9 sealed analytical side window + live gauge + separate rear waveform hook
        s_gauge = mat_sec.get("gauge")
        if isinstance(s_gauge, dict):
            mount_n = str(s_gauge.get("frame", "frame gun")).strip()
            ior_v = float(s_gauge.get("ior", 1.49))
            rough_v = float(s_gauge.get("roughness", 0.115))
            thick_v = float(s_gauge.get("layer_depth_wu", 0.00043))
            f0_v = ((ior_v - 1.0) / (ior_v + 1.0)) ** 2
            abs_raw = s_gauge.get("absorption_optical_depth_rgb", [0.31, 0.105, 0.22])
            abs_v = _as_vec3(errors, f"{source_name}: materials.gauge.absorption_optical_depth_rgb", abs_raw, lo=0.0) or (0.31, 0.105, 0.22)
            optics_out.append(
                OpticRecord(
                    name="side_status_window",
                    mount_node=mount_n,
                    asset_index=asset_index,
                    optic_kind=OPTIC_ANALYTICAL_SIDE_WINDOW,
                    mount_node_index=0,
                    part_id=0,
                    chart_id=8,
                    hook_flags=OPTIC_HOOK_SEALED_ANALYTICAL | OPTIC_HOOK_HAS_ABSORPTION | OPTIC_HOOK_EMBEDDED_CHARTS,
                    ior=ior_v,
                    roughness=rough_v,
                    f0=f0_v,
                    thickness=thick_v,
                    tint=(1.0, 1.0, 1.0),
                    absorption_rgb=abs_v,
                )
            )
            optics_out.append(
                OpticRecord(
                    name="side_live_gauge",
                    mount_node=mount_n,
                    asset_index=asset_index,
                    optic_kind=OPTIC_LIVE_GAUGE,
                    mount_node_index=0,
                    part_id=0,
                    chart_id=8,
                    hook_flags=OPTIC_HOOK_SEALED_ANALYTICAL | OPTIC_HOOK_LIVE_GAME_STATE | OPTIC_HOOK_EMBEDDED_CHARTS,
                    ior=ior_v,
                    roughness=rough_v,
                    f0=f0_v,
                    thickness=thick_v,
                    tint=(1.0, 1.0, 1.0),
                    absorption_rgb=abs_v,
                )
            )
            excludes = manifest.get("exclude", [])
            keep_live = str(bake_sec_ref.get("keep_live", "")).lower() if isinstance(bake_sec_ref, dict) else ""
            has_rear_waveform = (
                "live display" in keep_live
                or (isinstance(excludes, list) and any("rear display" in str(x).lower() for x in excludes))
            )
            if has_rear_waveform:
                optics_out.append(
                    OpticRecord(
                        name="rear_live_waveform",
                        mount_node=mount_n,
                        asset_index=asset_index,
                        optic_kind=OPTIC_LIVE_WAVEFORM_HOOK,
                        mount_node_index=0,
                        part_id=UNASSIGNED_U32,
                        chart_id=UNASSIGNED_U32,
                        hook_flags=OPTIC_HOOK_LIVE_GAME_STATE | OPTIC_HOOK_SEPARATE_DRAW,
                        ior=1.0,
                        roughness=0.0,
                        f0=0.0,
                        thickness=0.0,
                        tint=(1.0, 1.0, 1.0),
                        absorption_rgb=(0.0, 0.0, 0.0),
                    )
                )

    if (asset_flags & ASSET_ROUTE_DEDICATED) != 0 and essential_cnt == 0:
        if raw_routing is not None or (isinstance(geo_sec, dict) and "essential" in geo_sec):
            errors.append(
                f"{source_name}: dedicated asset must declare at least one required feature group in geometry.essential"
            )

    if errors:
        raise HandoffValidationError(errors)

    asset = AssetRecord(
        asset_id=asset_id,
        tag_path=tag_path,
        shader_prefix=shader_prefix,
        shader_prefix_alt=shader_prefix_alt,
        env_toggle=env_toggle,
        revision=revision,
        category=category,
        recipe_kind=recipe_kind,
        flags=asset_flags,
        gates_mask=gates_mask,
        scenery_family=scenery_family,
        feature_essential_count=essential_cnt,
        feature_desirable_count=desirable_cnt,
        feature_optional_count=optional_cnt,
        bake=bake,
        lods=lods,
        variant=variant,
        quality_policy=quality_policy,
        selected_tier=selected_tier,
        recipe_version=recipe_version,
        atlas_crc=atlas_crc,
        atlas_width=atlas_width,
        atlas_height=atlas_height,
        atlas_gutter_px=atlas_gutter_px,
        atlas_coord_mode=atlas_coord_mode,
        correspondence_flags=corr_flags,
        correspondence_version=corr_version,
        compact_tier=compact_tier,
    )
    return (
        asset,
        materials_out,
        emitters_out,
        attachments_out,
        uv_rects,
        atlas_charts_out,
        retail_parts_out,
        rigid_batches_out,
        optics_out,
    )


def compile_bundle(items: Sequence[Tuple[Any, ...]]) -> CompiledBundle:
    """Compile a sequence of (source_name, parsed_dict[, base_dir]) into a deterministic CompiledBundle."""
    bundle = CompiledBundle()
    compiled_entries = []
    for item in items:
        if len(item) == 3:
            src_name, data, base_dir = item
        else:
            src_name, data = item[0], item[1]
            base_dir = None
        compiled_entries.append(
            compile_handoff_dict(data, source_name=src_name, asset_index=0, base_dir=base_dir)
        )

    # Deterministic ordering by (folded tag_path, variant, asset_id)
    compiled_entries.sort(key=lambda e: (e[0].tag_path, e[0].variant, e[0].asset_id))

    for aidx, (asset, mats, emits, atts, uvs, charts, rparts, batches, optics) in enumerate(compiled_entries):
        asset.material_first = len(bundle.materials)
        asset.material_count = len(mats)
        for m in mats:
            m.asset_index = aidx
            bundle.materials.append(m)

        asset.emitter_first = len(bundle.emitters)
        asset.emitter_count = len(emits)
        for em in emits:
            em.asset_index = aidx
            bundle.emitters.append(em)

        asset.attachment_first = len(bundle.attachments)
        asset.attachment_count = len(atts)
        for at in atts:
            at.asset_index = aidx
            bundle.attachments.append(at)

        asset.uv_rect_first = len(bundle.uv_rects)
        asset.uv_rect_count = len(uvs)
        for uv in uvs:
            uv.asset_index = aidx
            bundle.uv_rects.append(uv)

        asset.atlas_chart_first = len(bundle.atlas_charts)
        asset.atlas_chart_count = len(charts)
        for ch in charts:
            ch.asset_index = aidx
            bundle.atlas_charts.append(ch)

        asset.retail_part_first = len(bundle.retail_parts)
        asset.retail_part_count = len(rparts)
        for rp in rparts:
            rp.asset_index = aidx
            bundle.retail_parts.append(rp)

        asset.rigid_batch_first = len(bundle.rigid_batches)
        asset.rigid_batch_count = len(batches)
        for rb in batches:
            rb.asset_index = aidx
            bundle.rigid_batches.append(rb)

        asset.optic_first = len(bundle.optics)
        asset.optic_count = len(optics)
        for op in optics:
            op.asset_index = aidx
            bundle.optics.append(op)

        bundle.assets.append(asset)

    return bundle


# ---------- Binary (.h1h) Serialization & Inspection ----------


def serialize_h1h_v1(bundle: CompiledBundle) -> bytes:
    """Serialize bundle into legacy H1HM Format Version 1 (64-byte header, 960-byte assets)."""
    asset_bytes = b"".join(a.pack_v1() for a in bundle.assets)
    mat_bytes = b"".join(m.pack() for m in bundle.materials)
    emit_bytes = b"".join(e.pack() for e in bundle.emitters)
    att_bytes = b"".join(a.pack() for a in bundle.attachments)
    uv_bytes = b"".join(u.pack() for u in bundle.uv_rects)

    header_size = struct.calcsize(FILE_HEADER_V1_FMT)
    asset_off = header_size
    mat_off = asset_off + len(asset_bytes)
    emit_off = mat_off + len(mat_bytes)
    att_off = emit_off + len(emit_bytes)
    uv_off = att_off + len(att_bytes)
    payload = asset_bytes + mat_bytes + emit_bytes + att_bytes + uv_bytes
    total_bytes = header_size + len(payload)
    crc = zlib.crc32(payload) & 0xFFFFFFFF

    header = struct.pack(
        FILE_HEADER_V1_FMT,
        MAGIC,
        FORMAT_VERSION_V1,
        header_size,
        total_bytes,
        0,
        len(bundle.assets),
        len(bundle.materials),
        len(bundle.emitters),
        len(bundle.attachments),
        len(bundle.uv_rects),
        asset_off,
        mat_off,
        emit_off,
        att_off,
        uv_off,
        crc,
    )
    return header + payload


def serialize_h1h(bundle: CompiledBundle) -> bytes:
    """Serialize bundle into H1HM Format Version 2 (128-byte header, 1152-byte assets + v2 sections)."""
    asset_bytes = b"".join(a.pack() for a in bundle.assets)
    mat_bytes = b"".join(m.pack() for m in bundle.materials)
    emit_bytes = b"".join(e.pack() for e in bundle.emitters)
    att_bytes = b"".join(a.pack() for a in bundle.attachments)
    uv_bytes = b"".join(u.pack() for u in bundle.uv_rects)
    chart_bytes = b"".join(c.pack() for c in bundle.atlas_charts)
    rpart_bytes = b"".join(r.pack() for r in bundle.retail_parts)
    batch_bytes = b"".join(b.pack() for b in bundle.rigid_batches)
    optic_bytes = b"".join(o.pack() for o in bundle.optics)

    header_size = struct.calcsize(FILE_HEADER_FMT)
    asset_off = header_size
    mat_off = asset_off + len(asset_bytes)
    emit_off = mat_off + len(mat_bytes)
    att_off = emit_off + len(emit_bytes)
    uv_off = att_off + len(att_bytes)
    chart_off = uv_off + len(uv_bytes)
    rpart_off = chart_off + len(chart_bytes)
    batch_off = rpart_off + len(rpart_bytes)
    optic_off = batch_off + len(batch_bytes)
    payload = (
        asset_bytes
        + mat_bytes
        + emit_bytes
        + att_bytes
        + uv_bytes
        + chart_bytes
        + rpart_bytes
        + batch_bytes
        + optic_bytes
    )
    total_bytes = header_size + len(payload)
    crc = zlib.crc32(payload) & 0xFFFFFFFF

    schema_features = 0
    for a in bundle.assets:
        schema_features |= a.correspondence_flags

    header = struct.pack(
        FILE_HEADER_FMT,
        MAGIC,
        FORMAT_VERSION,
        header_size,
        total_bytes,
        0,
        len(bundle.assets),
        len(bundle.materials),
        len(bundle.emitters),
        len(bundle.attachments),
        len(bundle.uv_rects),
        asset_off,
        mat_off,
        emit_off,
        att_off,
        uv_off,
        crc,
        len(bundle.atlas_charts),
        len(bundle.retail_parts),
        len(bundle.rigid_batches),
        len(bundle.optics),
        chart_off,
        rpart_off,
        batch_off,
        optic_off,
        1152,
        schema_features,
        0, 0, 0, 0, 0, 0,
    )
    return header + payload


def _c_str(raw: bytes) -> str:
    return raw.split(b"\x00", 1)[0].decode("utf-8", errors="replace")


def _fmt_asset_flags(flags: int) -> str:
    names = []
    for bit, name in (
        (ASSET_CAMPAIGN_ONLY, "CAMPAIGN_ONLY"),
        (ASSET_REQUIRES_SKINNED, "SKINNED"),
        (ASSET_FAR_ENABLED, "FAR"),
        (ASSET_FALLBACK_CROWD, "FALLBACK_CROWD"),
        (ASSET_NO_GENERIC_BEVEL, "NO_GENERIC_BEVEL"),
        (ASSET_RIGID_SPLIT_ALLOWED, "RIGID_SPLIT_ALLOWED"),
        (ASSET_MP_CHANGE_COLOR, "MP_CHANGE_COLOR"),
        (ASSET_PROVIDER_LAYOUT, "PROVIDER_LAYOUT"),
        (ASSET_ROUTE_DEDICATED, "ROUTE_DEDICATED"),
        (ASSET_ROUTE_GENERIC, "ROUTE_GENERIC"),
    ):
        if flags & bit:
            names.append(name)
    return "|".join(names) if names else "NONE"


def dump_h1h(blob: bytes) -> str:
    v1_hdr_size = struct.calcsize(FILE_HEADER_V1_FMT)
    if len(blob) < v1_hdr_size:
        raise ValueError(f"truncated .h1h file ({len(blob)} < {v1_hdr_size} bytes)")
    v1_fields = struct.unpack_from(FILE_HEADER_V1_FMT, blob, 0)
    (
        magic, version, hdr_bytes, total_bytes, flags,
        acnt, mcnt, ecnt, attcnt, uvcnt,
        aoff, moff, eoff, attoff, uvoff,
        crc_stored,
    ) = v1_fields
    if magic != MAGIC:
        raise ValueError(f"bad .h1h magic: {magic!r}")
    if version not in (FORMAT_VERSION_V1, FORMAT_VERSION):
        raise ValueError(f"unsupported .h1h version: {version}")

    is_v2 = version == FORMAT_VERSION
    expected_hdr = struct.calcsize(FILE_HEADER_FMT) if is_v2 else v1_hdr_size
    if len(blob) < expected_hdr or hdr_bytes != expected_hdr or total_bytes != len(blob):
        raise ValueError(f"size mismatch: header={hdr_bytes}, total={total_bytes}, actual={len(blob)}")
    crc_actual = zlib.crc32(blob[expected_hdr:]) & 0xFFFFFFFF
    if crc_actual != crc_stored:
        raise ValueError(f"CRC-32 mismatch: stored=0x{crc_stored:08x}, actual=0x{crc_actual:08x}")

    chart_cnt = rpart_cnt = batch_cnt = optic_cnt = 0
    chart_off = rpart_off = batch_off = optic_off = 0
    asset_sz = 960
    if is_v2:
        v2_fields = struct.unpack_from(FILE_HEADER_FMT, blob, 0)
        (
            chart_cnt, rpart_cnt, batch_cnt, optic_cnt,
            chart_off, rpart_off, batch_off, optic_off,
            asset_sz, _schema_feat,
        ) = v2_fields[16:26]
        if asset_sz != 1152:
            raise ValueError(f"unexpected v2 asset_record_bytes: {asset_sz}")

    lines = [
        f"H1HM v{version} ({total_bytes} bytes, CRC32=0x{crc_stored:08x})",
        (
            f"  counts: assets={acnt}, materials={mcnt}, emitters={ecnt}, attachments={attcnt}, "
            f"uv_rects={uvcnt}, atlas_charts={chart_cnt}, retail_parts={rpart_cnt}, "
            f"rigid_batches={batch_cnt}, optics={optic_cnt}"
            if is_v2
            else f"  counts: assets={acnt}, materials={mcnt}, emitters={ecnt}, attachments={attcnt}, uv_rects={uvcnt}"
        ),
    ]
    for i in range(acnt):
        off = aoff + i * asset_sz
        head = struct.unpack_from(ASSET_HEAD_FMT, blob, off)
        aid = _c_str(head[0])
        tpath = _c_str(head[1])
        sprefix = _c_str(head[2])
        rev = _c_str(head[5])
        cat, rkind, aflags, gates, sfam = head[6:11]
        bake_f = struct.unpack_from(BAKE_SPEC_FMT, blob, off + 512)
        if is_v2:
            v2t = struct.unpack_from(ASSET_V2_TAIL_FMT, blob, off + 960)
            (
                var_i, qpol_i, stier_i, rver_i,
                acrc, aw, ah, agutter, acmode,
                cflags, cver,
                ch_first, ch_cnt, rp_first, rp_cnt, rb_first, rb_cnt, op_first, op_cnt,
            ) = v2t[:19]
            lines.append(
                f"  [asset {i}] {aid} ({rev or '-'}) tag={tpath} variant={VARIANT_TO_STR.get(var_i, str(var_i))} "
                f"cat={CATEGORY_TO_STR.get(cat, str(cat))} "
                f"recipe={RECIPE_TO_STR.get(rkind, str(rkind))}/v{rver_i} "
                f"quality={QUALITY_TO_STR.get(qpol_i, str(qpol_i))}({TIER_TO_STR.get(stier_i, str(stier_i))}) "
                f"flags=0x{aflags:x}[{_fmt_asset_flags(aflags)}] gates=0x{gates:x}"
            )
            lines.append(
                f"    atlas: {aw}x{ah} gutter={agutter}px mode={ATLAS_COORD_TO_STR.get(acmode, str(acmode))} "
                f"crc=0x{acrc:08x} charts={ch_cnt} retail_parts={rp_cnt} rigid_batches={rb_cnt} optics={op_cnt}"
            )
            if cflags != 0 or cver != 0:
                lines.append(f"    correspondence: v{cver} flags=0x{cflags:x}")
        else:
            lines.append(
                f"  [asset {i}] {aid} ({rev or '-'}) tag={tpath} cat={CATEGORY_TO_STR.get(cat, str(cat))} "
                f"recipe={RECIPE_TO_STR.get(rkind, str(rkind))} family={sfam} flags=0x{aflags:x} gates=0x{gates:x}"
            )
        if sprefix:
            lines.append(f"    shader_prefix={sprefix}")
        if bake_f[0] & BAKE_ENABLED:
            lines.append(
                f"    bake: {bake_f[1]}x{bake_f[2]} (study {bake_f[3]}x{bake_f[4]}, atlas {bake_f[5]}x{bake_f[6]}, "
                f"pack={bake_f[7]}, gutters={bake_f[11]}, flags=0x{bake_f[0]:x})"
            )
        for ti in range(LOD_TIERS):
            lf = struct.unpack_from(LOD_TIER_FMT, blob, off + 576 + ti * 96)
            if lf[0] != 0 or lf[1] != 0 or lf[3] != 0:
                tier_name = ("Near", "Mid", "Crowd", "Far")[ti]
                lines.append(
                    f"    LOD{ti} ({tier_name}): flags=0x{lf[0]:x} target_tris={lf[1]} target_verts={lf[2]} "
                    f"stock_min={lf[3]} pn=({lf[4]},{lf[5]}) err={lf[6]:.6f} min_area={lf[7]:.4f}"
                )
        if is_v2:
            cf = struct.unpack_from(LOD_TIER_FMT, blob, off + 1056)
            if cf[0] != 0 or cf[1] != 0 or cf[2] != 0:
                lines.append(
                    f"    Compact (fixed): flags=0x{cf[0]:x} target_tris={cf[1]} target_verts={cf[2]}"
                )
    for i in range(mcnt):
        mf = struct.unpack_from(MATERIAL_FMT, blob, moff + i * 320)
        lines.append(
            f"  [mat {i}] asset={mf[2]} zone={_c_str(mf[1])} shader={_c_str(mf[0]) or '<zone-only>'} "
            f"flags=0x{mf[3]:x} rough=[{mf[10]:.3f},{mf[11]:.3f}] F0=({mf[14]:.3f},{mf[15]:.3f},{mf[16]:.3f})"
        )
    for i in range(ecnt):
        ef = struct.unpack_from(EMITTER_FMT, blob, eoff + i * 128)
        lines.append(
            f"  [emit {i}] asset={ef[1]} shape={EMITTER_SHAPE_TO_STR.get(ef[2], str(ef[2]))} "
            f"bone={_c_str(ef[0])} center=({ef[4]:.3f},{ef[5]:.3f},{ef[6]:.3f}) "
            f"half=({ef[13]:.4f},{ef[14]:.4f}) r={ef[15]:.4f} power=({ef[20]:.2f},{ef[21]:.2f},{ef[22]:.2f})"
        )
    for i in range(uvcnt):
        uf = struct.unpack_from(UV_RECT_FMT, blob, uvoff + i * 64)
        lines.append(
            f"  [uv_rect {i}] asset={uf[1]} zone={_c_str(uf[0])} prio={uf[2]} "
            f"rect=[{uf[5]:.1f},{uf[6]:.1f},{uf[7]:.1f},{uf[8]:.1f}]"
        )
    if is_v2:
        for i in range(chart_cnt):
            ch = struct.unpack_from(ATLAS_CHART_FMT, blob, chart_off + i * 160)
            lines.append(
                f"  [atlas_chart {i}] asset={ch[2]} (part={ch[3]}, chart={ch[4]}) mat={ch[5]} "
                f"zone={_c_str(ch[0])} mode={ATLAS_COORD_TO_STR.get(ch[6], str(ch[6]))} gutter={ch[9]}px "
                f"uv=[{ch[10]:.4f},{ch[11]:.4f},{ch[12]:.4f},{ch[13]:.4f}] "
                f"origin=({ch[18]:.0f},{ch[19]:.0f}) scale=({ch[20]:.0f},{ch[21]:.0f}) "
                f"src=[({ch[14]:.2f},{ch[15]:.2f})..({ch[16]:.2f},{ch[17]:.2f})] flags=0x{ch[8]:x}"
            )
        for i in range(rpart_cnt):
            rp = struct.unpack_from(RETAIL_PART_FMT, blob, rpart_off + i * 224)
            uv_hex = rp[9].hex()[:16] if (rp[8] & RPART_HAS_UV_SHA256) else "-"
            lines.append(
                f"  [retail_part {i}] asset={rp[1]} part={rp[2]} lod={rp[3]} verts={rp[4]} tris={rp[5]} "
                f"protected={rp[6]} crc=0x{rp[7]:08x} uv_sha256={uv_hex}... shader={_c_str(rp[0]) or '-'}"
            )
        for i in range(batch_cnt):
            rb = struct.unpack_from(RIGID_BATCH_FMT, blob, batch_off + i * 96)
            lines.append(
                f"  [rigid_batch {i}] asset={rb[1]} part={rb[2]} mat={rb[3]} node={rb[4]}({_c_str(rb[0])}) "
                f"hash=0x{rb[5]:08x} flags=0x{rb[6]:x} verts={rb[7]} tris={rb[8]} scale={rb[9]:.3f}"
            )
        for i in range(optic_cnt):
            op = struct.unpack_from(OPTIC_FMT, blob, optic_off + i * 160)
            p_s = "-" if op[5] == UNASSIGNED_U32 else str(op[5])
            c_s = "-" if op[6] == UNASSIGNED_U32 else str(op[6])
            n_s = "-" if op[4] == UNASSIGNED_U32 else str(op[4])
            lines.append(
                f"  [optic {i}] asset={op[2]} name={_c_str(op[0])} kind={OPTIC_KIND_TO_STR.get(op[3], str(op[3]))} "
                f"mount={_c_str(op[1])}({n_s}) part={p_s} chart={c_s} flags=0x{op[7]:x} "
                f"ior={op[8]:.3f} rough={op[9]:.3f} thick={op[11]:.5f} "
                f"tint=({op[12]:.3f},{op[13]:.3f},{op[14]:.3f})"
            )
    return "\n".join(lines)


# ---------- C11 Static Table Header Emitter (rt_handoff_builtin.inc) ----------


def _c_quote(text: str) -> str:
    escaped = text.replace("\\", "\\\\").replace('"', '\\"')
    return f'"{escaped}"'


def _c_float(val: float) -> str:
    if val == 0.0:
        return "0.0f"
    s = f"{val:.8g}"
    if "." not in s and "e" not in s and "E" not in s:
        s += ".0"
    return f"{s}f"


def _c_bytes(raw: bytes) -> str:
    return "{ " + ", ".join(f"0x{b:02x}u" for b in raw) + " }"


def _c_lod_tier(t: LodTierSpec) -> str:
    return (
        f"{{ 0x{t.flags:08x}u, {t.target_tris}u, {t.target_verts}u, {t.stock_min_tris}u, "
        f"{t.pn_subdiv_mode}u, {t.pn_max_tris}u, {_c_float(t.max_error_wu)}, {_c_float(t.min_area_ratio)}, "
        f"{_c_float(t.crease_angle_deg)}, {_c_float(t.param_waist)}, {_c_float(t.param_collar)}, "
        f"{_c_float(t.param_joint)}, {_c_float(t.param_crown)}, {_c_float(t.param_intakes)}, "
        f"{{ 0u, 0u }}, {_c_bytes(t.source_uv_sha256)} }}"
    )


def emit_c_header(bundle: CompiledBundle) -> str:
    lines: List[str] = [
        "/* AUTO-GENERATED by tools/compile_handoff.py (H1HM v2) -- DO NOT EDIT BY HAND. */",
        "/* Compiled default manifest table for approved GOAT H1 Astra assets. */",
        "",
        "#ifndef RT_HANDOFF_BUILTIN_UNUSED",
        "#if defined(__GNUC__) || defined(__clang__)",
        "#define RT_HANDOFF_BUILTIN_UNUSED __attribute__((unused))",
        "#else",
        "#define RT_HANDOFF_BUILTIN_UNUSED",
        "#endif",
        "#endif",
        "",
        f"#define RT_HANDOFF_BUILTIN_ASSET_COUNT       {len(bundle.assets)}u",
        f"#define RT_HANDOFF_BUILTIN_MATERIAL_COUNT    {len(bundle.materials)}u",
        f"#define RT_HANDOFF_BUILTIN_EMITTER_COUNT     {len(bundle.emitters)}u",
        f"#define RT_HANDOFF_BUILTIN_ATTACHMENT_COUNT  {len(bundle.attachments)}u",
        f"#define RT_HANDOFF_BUILTIN_UV_RECT_COUNT     {len(bundle.uv_rects)}u",
        f"#define RT_HANDOFF_BUILTIN_ATLAS_CHART_COUNT {len(bundle.atlas_charts)}u",
        f"#define RT_HANDOFF_BUILTIN_RETAIL_PART_COUNT {len(bundle.retail_parts)}u",
        f"#define RT_HANDOFF_BUILTIN_RIGID_BATCH_COUNT {len(bundle.rigid_batches)}u",
        f"#define RT_HANDOFF_BUILTIN_OPTIC_COUNT       {len(bundle.optics)}u",
        "",
    ]

    # Assets
    lines.append("RT_HANDOFF_BUILTIN_UNUSED")
    lines.append(
        f"static const struct rt_handoff_asset_record g_rt_handoff_builtin_assets[{max(len(bundle.assets), 1)}] = {{"
    )
    if not bundle.assets:
        lines.append("\t{ {0} }")
    for a in bundle.assets:
        lines.append("\t{")
        lines.append(f"\t\t{_c_quote(a.asset_id)}, {_c_quote(a.tag_path)},")
        lines.append(f"\t\t{_c_quote(a.shader_prefix)}, {_c_quote(a.shader_prefix_alt)},")
        lines.append(f"\t\t{_c_quote(a.env_toggle)}, {_c_quote(a.revision)},")
        lines.append(
            f"\t\t{a.category}u, {a.recipe_kind}u, 0x{a.flags:08x}u, 0x{a.gates_mask:08x}u, {a.scenery_family}u,"
        )
        lines.append(
            f"\t\t{a.feature_essential_count}u, {a.feature_desirable_count}u, {a.feature_optional_count}u,"
        )
        lines.append(
            f"\t\t{a.material_first}u, {a.material_count}u, {a.emitter_first}u, {a.emitter_count}u, "
            f"{a.attachment_first}u, {a.attachment_count}u, {a.uv_rect_first}u, {a.uv_rect_count}u,"
        )
        b = a.bake
        lines.append(
            f"\t\t{{ 0x{b.flags:08x}u, {b.target_width}u, {b.target_height}u, {b.study_width}u, {b.study_height}u, "
            f"{b.atlas_width}u, {b.atlas_height}u, {b.channel_packing}u, {_c_float(b.physical_detail_scale)}, "
            f"{{ {_c_float(b.retail_uv_scale[0])}, {_c_float(b.retail_uv_scale[1])} }}, {b.gutter_band_count}u, {{ 0u, 0u, 0u, 0u }} }},"
        )
        lines.append("\t\t{")
        for t in a.lods:
            lines.append(f"\t\t\t{_c_lod_tier(t)},")
        lines.append("\t\t},")
        lines.append(
            f"\t\t{a.variant}u, {a.quality_policy}u, {a.selected_tier}u, {a.recipe_version}u, "
            f"0x{a.atlas_crc:08x}u, {a.atlas_width}u, {a.atlas_height}u, {a.atlas_gutter_px}u, {a.atlas_coord_mode}u,"
        )
        lines.append(
            f"\t\t0x{a.correspondence_flags:08x}u, {a.correspondence_version}u, "
            f"{a.atlas_chart_first}u, {a.atlas_chart_count}u, {a.retail_part_first}u, {a.retail_part_count}u, "
            f"{a.rigid_batch_first}u, {a.rigid_batch_count}u, {a.optic_first}u, {a.optic_count}u, "
            f"{{ 0u, 0u, 0u, 0u, 0u }},"
        )
        lines.append(f"\t\t{_c_lod_tier(a.compact_tier)}")
        lines.append("\t},")
    lines.append("};")
    lines.append("")

    # Materials
    lines.append("RT_HANDOFF_BUILTIN_UNUSED")
    lines.append(
        f"static const struct rt_handoff_material_record g_rt_handoff_builtin_materials[{max(len(bundle.materials), 1)}] = {{"
    )
    if not bundle.materials:
        lines.append("\t{ {0} }")
    for m in bundle.materials:
        lines.append(
            f"\t{{ {_c_quote(m.shader_tag)}, {_c_quote(m.zone_name)}, {m.asset_index}u, 0x{m.flags:08x}u, "
            f"0x{m.profile_id:08x}u, 0x{m.study_zone_id:08x}u, "
            f"{{ {_c_float(m.albedo_tint[0])}, {_c_float(m.albedo_tint[1])}, {_c_float(m.albedo_tint[2])} }}, "
            f"{_c_float(m.raw_diffuse_weight)}, {_c_float(m.roughness_min)}, {_c_float(m.roughness_max)}, "
            f"{_c_float(m.metalness_min)}, {_c_float(m.metalness_max)}, "
            f"{{ {_c_float(m.f0_rgb[0])}, {_c_float(m.f0_rgb[1])}, {_c_float(m.f0_rgb[2])} }}, "
            f"{{ {_c_float(m.grazing_rgb[0])}, {_c_float(m.grazing_rgb[1])}, {_c_float(m.grazing_rgb[2])} }}, "
            f"{_c_float(m.coat)}, {_c_float(m.sheen)}, {_c_float(m.ior)}, {_c_float(m.transmission_share)}, "
            f"{_c_float(m.sss_blend)}, "
            f"{{ {_c_float(m.sss_diffusion_mm[0])}, {_c_float(m.sss_diffusion_mm[1])}, {_c_float(m.sss_diffusion_mm[2])} }}, "
            f"{{ {_c_float(m.emission_rgb[0])}, {_c_float(m.emission_rgb[1])}, {_c_float(m.emission_rgb[2])} }}, "
            f"{{ {_c_float(m.uv_gutter_center[0])}, {_c_float(m.uv_gutter_center[1])} }}, "
            f"{{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f }} }},"
        )
    lines.append("};")
    lines.append("")

    # Emitters
    lines.append("RT_HANDOFF_BUILTIN_UNUSED")
    lines.append(
        f"static const struct rt_handoff_emitter_record g_rt_handoff_builtin_emitters[{max(len(bundle.emitters), 1)}] = {{"
    )
    if not bundle.emitters:
        lines.append("\t{ {0} }")
    for e in bundle.emitters:
        lines.append(
            f"\t{{ {_c_quote(e.bone_name)}, {e.asset_index}u, {e.shape}u, 0x{e.flags:08x}u, "
            f"{{ {_c_float(e.center[0])}, {_c_float(e.center[1])}, {_c_float(e.center[2])} }}, "
            f"{{ {_c_float(e.long_axis[0])}, {_c_float(e.long_axis[1])}, {_c_float(e.long_axis[2])} }}, "
            f"{{ {_c_float(e.emission_normal[0])}, {_c_float(e.emission_normal[1])}, {_c_float(e.emission_normal[2])} }}, "
            f"{_c_float(e.half_length)}, {_c_float(e.half_width)}, {_c_float(e.radius)}, "
            f"{_c_float(e.hull_clearance)}, {_c_float(e.reach)}, {_c_float(e.inner_cone_cos)}, {_c_float(e.outer_cone_cos)}, "
            f"{{ {_c_float(e.power_rgb[0])}, {_c_float(e.power_rgb[1])}, {_c_float(e.power_rgb[2])} }} }},"
        )
    lines.append("};")
    lines.append("")

    # Attachments
    lines.append("RT_HANDOFF_BUILTIN_UNUSED")
    lines.append(
        f"static const struct rt_handoff_attachment_record g_rt_handoff_builtin_attachments[{max(len(bundle.attachments), 1)}] = {{"
    )
    if not bundle.attachments:
        lines.append("\t{ {0} }")
    for at in bundle.attachments:
        xform_s = ", ".join(_c_float(x) for x in at.transform_rows)
        lines.append(
            f"\t{{ {_c_quote(at.name)}, {_c_quote(at.bone_name)}, {at.asset_index}u, 0x{at.flags:08x}u, "
            f"{{ {at.tri_budget[0]}u, {at.tri_budget[1]}u, {at.tri_budget[2]}u, {at.tri_budget[3]}u }}, "
            f"{{ {xform_s} }}, {_c_float(at.ior)}, {_c_float(at.roughness)}, "
            f"{{ {_c_float(at.tint_rgb[0])}, {_c_float(at.tint_rgb[1])}, {_c_float(at.tint_rgb[2])} }}, "
            f"{{ 0u, 0u, 0u, 0u, 0u, 0u, 0u }} }},"
        )
    lines.append("};")
    lines.append("")

    # UV Rects
    lines.append("RT_HANDOFF_BUILTIN_UNUSED")
    lines.append(
        f"static const struct rt_handoff_uv_rect_record g_rt_handoff_builtin_uv_rects[{max(len(bundle.uv_rects), 1)}] = {{"
    )
    if not bundle.uv_rects:
        lines.append("\t{ {0} }")
    for u in bundle.uv_rects:
        lines.append(
            f"\t{{ {_c_quote(u.zone_name)}, {u.asset_index}u, {u.priority}u, 0x{u.chart_id:08x}u, 0x{u.study_zone_id:08x}u, "
            f"{_c_float(u.u_min)}, {_c_float(u.v_min)}, {_c_float(u.u_max)}, {_c_float(u.v_max)} }},"
        )
    lines.append("};")
    lines.append("")

    # Atlas Charts (v2)
    lines.append("RT_HANDOFF_BUILTIN_UNUSED")
    lines.append(
        f"static const struct rt_handoff_atlas_chart_record g_rt_handoff_builtin_atlas_charts[{max(len(bundle.atlas_charts), 1)}] = {{"
    )
    if not bundle.atlas_charts:
        lines.append("\t{ {0} }")
    for ch in bundle.atlas_charts:
        lines.append(
            f"\t{{ {_c_quote(ch.zone_name)}, {_c_quote(ch.bone_name)}, {ch.asset_index}u, {ch.part_id}u, "
            f"{ch.chart_id}u, {ch.material_idx}u, {ch.coord_mode}u, 0x{ch.zone_id:08x}u, 0x{ch.flags:08x}u, "
            f"{ch.gutter_px}u, {_c_float(ch.u0)}, {_c_float(ch.v0)}, {_c_float(ch.u1)}, {_c_float(ch.v1)}, "
            f"{{ {_c_float(ch.src_min[0])}, {_c_float(ch.src_min[1])} }}, "
            f"{{ {_c_float(ch.src_max[0])}, {_c_float(ch.src_max[1])} }}, "
            f"{{ {_c_float(ch.origin[0])}, {_c_float(ch.origin[1])} }}, "
            f"{{ {_c_float(ch.scale[0])}, {_c_float(ch.scale[1])} }}, {{ 0u, 0u, 0u, 0u }} }},"
        )
    lines.append("};")
    lines.append("")

    # Retail Parts (v2)
    lines.append("RT_HANDOFF_BUILTIN_UNUSED")
    lines.append(
        f"static const struct rt_handoff_retail_part_record g_rt_handoff_builtin_retail_parts[{max(len(bundle.retail_parts), 1)}] = {{"
    )
    if not bundle.retail_parts:
        lines.append("\t{ {0} }")
    for rp in bundle.retail_parts:
        lines.append(
            f"\t{{ {_c_quote(rp.shader_tag)}, {rp.asset_index}u, {rp.part_id}u, {rp.retail_lod}u, "
            f"{rp.vertex_count}u, {rp.tri_count}u, {rp.protected_face_count}u, 0x{rp.protected_face_crc:08x}u, "
            f"0x{rp.flags:08x}u, {_c_bytes(rp.uv_sha256)}, {_c_bytes(rp.source_sha256)} }},"
        )
    lines.append("};")
    lines.append("")

    # Rigid Batches (v2)
    lines.append("RT_HANDOFF_BUILTIN_UNUSED")
    lines.append(
        f"static const struct rt_handoff_rigid_batch_record g_rt_handoff_builtin_rigid_batches[{max(len(bundle.rigid_batches), 1)}] = {{"
    )
    if not bundle.rigid_batches:
        lines.append("\t{ {0} }")
    for rb in bundle.rigid_batches:
        lines.append(
            f"\t{{ {_c_quote(rb.node_name)}, {rb.asset_index}u, {rb.part_id}u, {rb.material_idx}u, "
            f"{rb.node_index}u, 0x{rb.node_name_hash:08x}u, 0x{rb.rigid_flag:08x}u, {rb.vertex_count}u, "
            f"{rb.tri_count}u, {_c_float(rb.scale_hint)}, {{ 0u, 0u, 0u, 0u, 0u }} }},"
        )
    lines.append("};")
    lines.append("")

    # Optics / Display Hooks (v2)
    lines.append("RT_HANDOFF_BUILTIN_UNUSED")
    lines.append(
        f"static const struct rt_handoff_optic_record g_rt_handoff_builtin_optics[{max(len(bundle.optics), 1)}] = {{"
    )
    if not bundle.optics:
        lines.append("\t{ {0} }")
    for op in bundle.optics:
        lines.append(
            f"\t{{ {_c_quote(op.name)}, {_c_quote(op.mount_node)}, {op.asset_index}u, {op.optic_kind}u, "
            f"0x{op.mount_node_index:08x}u, 0x{op.part_id:08x}u, 0x{op.chart_id:08x}u, 0x{op.hook_flags:08x}u, "
            f"{_c_float(op.ior)}, {_c_float(op.roughness)}, {_c_float(op.f0)}, {_c_float(op.thickness)}, "
            f"{{ {_c_float(op.tint[0])}, {_c_float(op.tint[1])}, {_c_float(op.tint[2])} }}, "
            f"{{ {_c_float(op.absorption_rgb[0])}, {_c_float(op.absorption_rgb[1])}, {_c_float(op.absorption_rgb[2])} }}, "
            f"{{ 0u, 0u, 0u, 0u, 0u, 0u }} }},"
        )
    lines.append("};")
    lines.append("")
    return "\n".join(lines)


# ---------- Built-in Approved Assets (Chief R15 + 7 Wave 17D Actors/Vehicles) ----------


def _find_handoff_root() -> Optional[Path]:
    """Locate live Astra study handoff bundles (build/handoff/) if present locally."""
    candidates = [
        Path(__file__).resolve().parents[1] / "build" / "handoff",
        Path("/home/paulhontz/dev/goath1/build/handoff"),
    ]
    for cand in candidates:
        if cand.is_dir():
            return cand
    return None


def _load_study_builtin(
    slug: str,
    handoff_root: Optional[Path],
    *,
    recipe_kind: str,
    recipe_version: int,
    env_toggle: str,
    fallback_spec: Dict[str, Any],
) -> Tuple[str, Dict[str, Any], Optional[Path]]:
    if handoff_root is not None:
        hpath = handoff_root / slug / "handoff.json"
        if hpath.is_file():
            parsed = json.loads(hpath.read_text(encoding="utf-8"))
            man = parsed.setdefault("manifest", {})
            man["slug"] = slug
            man["variant"] = "first_person"
            man["category"] = "weapon"
            man["recipe_kind"] = recipe_kind
            man["recipe_version"] = recipe_version
            man["routing"] = "dedicated"
            if recipe_kind == "sniper_r9":
                man["required_features"] = ["scope_shell", "rear_faceplate", "machined_wheel", "joint_seals", "side_window"]
            man["no_generic_bevel"] = True
            man["rigid_split_allowed"] = True
            man["env_toggle"] = env_toggle
            man["quality_policy"] = "fixed_near"
            return (f"builtin:{slug}", parsed, hpath.parent)
    return (f"builtin:{slug}", fallback_spec, None)


def builtin_handoff_specs() -> List[Tuple[Any, ...]]:
    """Declarative handoff specs for Campaign+MP Chief R15, Pistol R42, Sniper R9, and all approved assets."""
    handoff_root = _find_handoff_root()
    chief_base_dir = (handoff_root / "chief-r15") if (handoff_root and (handoff_root / "chief-r15" / "retail.json").is_file()) else None
    pelican_emitters: List[Dict[str, Any]] = []
    for i in range(5):
        cx = 0.617 + 0.4 * i
        for sign in (-1.0, 1.0):
            pelican_emitters.append({
                "shape": "rectangle",
                "bone": "hull",
                "center": [cx, sign * 0.509, 1.315],
                "long_axis": [1.0, 0.0, 0.0],
                "emission_normal": [0.0, -sign * 0.2754, -0.9613],
                "length": 0.142,
                "width": 0.084,
                "hull_clearance": 0.015,
                "reach": 2.4,
                "inner_cone_cos": 0.25,
                "outer_cone_cos": 0.0,
                "power_rgb": [0.42, 0.36, 0.28],
            })
    # Separate cockpit wash (disk inside canopy volume)
    pelican_emitters.append({
        "shape": "disk",
        "bone": "hull",
        "center": [2.85, 0.0, 1.48],
        "long_axis": [1.0, 0.0, 0.0],
        "emission_normal": [0.0, 0.0, -1.0],
        "radius": 0.12,
        "hull_clearance": 0.02,
        "reach": 1.6,
        "inner_cone_cos": 0.45,
        "outer_cone_cos": 0.05,
        "power_rgb": [0.18, 0.26, 0.34],
    })

    chief_lods = [
        {
            "role": "near", "tier": 0, "triangles": 38232, "vertices": 25829,
            "min_area_ratio": 0.12110444, "waist_p95_wu": 0.00115293,
            "source_uv_hash": "04712754b268b540fe1928ae8c2e9154e5f857c2c68b1e7831960e5578571eaa",
            "settings": {"waist": 5.0, "collar": 5.0, "joint": 8.0, "crown": 3.8, "intakes": 5.0},
        },
        {
            "role": "mid", "tier": 1, "triangles": 18184, "vertices": 14472,
            "min_area_ratio": 0.12285849, "waist_p95_wu": 0.00119634,
            "source_uv_hash": "04712754b268b540fe1928ae8c2e9154e5f857c2c68b1e7831960e5578571eaa",
            "settings": {"waist": 8.0, "collar": 8.0, "joint": 12.0, "crown": 7.0, "intakes": 10.0},
        },
        {
            "role": "crowd", "tier": 2, "triangles": 7814, "vertices": 8329,
            "min_area_ratio": 0.12271190, "waist_p95_wu": 0.00094981,
            "source_uv_hash": "04712754b268b540fe1928ae8c2e9154e5f857c2c68b1e7831960e5578571eaa",
            "settings": {"waist": 13.0, "collar": 13.0, "joint": 19.0, "crown": 0.0, "intakes": 0.0},
        },
        {
            "role": "far test only", "tier": 3, "triangles": 1678, "vertices": 2050,
            "min_area_ratio": 0.13655030, "waist_p95_wu": 0.00182736,
            "source_uv_hash": "f448be6e68a57af03c47c90c3facf1f6b81e9742c73ba4e5713ed39735d8aa79",
            "settings": {"waist": 16.0, "collar": 18.0, "joint": 0.0, "crown": 0.0, "intakes": 0.0},
        },
    ]

    chief_uv_sec: Dict[str, Any] = {
        "atlas_px": [512, 512],
        "retail_uv_scale": [1.0, 1.0],
        "gutter_band_count": 20,
    }
    if chief_base_dir is not None:
        chief_uv_sec["membership"] = "retail.json"

    pistol_r42_fallback = {
        "manifest": {
            "slug": "pistol-r42",
            "asset": "weapons/pistol/fp/fp",
            "revision": "R42",
            "variant": "first_person",
            "category": "weapon",
            "recipe_kind": "pistol_r42",
            "recipe_version": 42,
            "routing": "dedicated",
            "quality_policy": "fixed_near",
            "no_generic_bevel": True,
            "rigid_split_allowed": True,
            "campaign_only": False,
            "requires_skinned": False,
            "shader_prefix": "weapons/pistol/fp/shaders/",
            "env_toggle": "HALO_PISTOL_R42",
            "gates": {"materials": False, "geometry_refinement": False, "lod_tiers": False},
        },
        "uv": {"atlas_px": [2048, 2048]},
        "materials": {"bake": {"size": [2048, 2048], "gutter": 8}, "zones": {}},
        "geometry": {
            "essential": ["R42 shoulder wrap around independent 1.15x slide, 1,444 protected cover faces, two-interface optics"],
            "tiers": {
                "near": {"triangles": 61484, "vertices": 39427},
                "compact": {"triangles": 45432, "vertices": 31048},
            },
        },
        "dynamic_emitters": [],
    }
    sniper_r9_fallback = {
        "manifest": {
            "slug": "sniper-r9",
            "asset": "weapons/sniper rifle/fp/fp",
            "revision": "R9",
            "variant": "first_person",
            "category": "weapon",
            "recipe_kind": "sniper_r9",
            "recipe_version": 9,
            "routing": "dedicated",
            "required_features": ["scope_shell", "rear_faceplate", "machined_wheel", "joint_seals", "side_window"],
            "quality_policy": "fixed_near",
            "no_generic_bevel": True,
            "rigid_split_allowed": True,
            "campaign_only": False,
            "requires_skinned": False,
            "shader_prefix": "weapons/sniper rifle/shaders/",
            "env_toggle": "HALO_SNIPER_R9",
            "gates": {"materials": False, "geometry_refinement": False, "lod_tiers": False},
        },
        "uv": {"atlas_px": [2048, 2048]},
        "materials": {"bake": {"size": [2048, 2048], "gutter": 8}, "zones": {}},
        "geometry": {
            "essential": ["R9 scope silhouette, sealed analytical side window, live gauge, separate rear waveform"],
            "tiers": {
                "near": {"triangles": 49897, "vertices": 31812},
                "compact": {"triangles": 36279, "vertices": 23750},
            },
        },
        "dynamic_emitters": [],
    }

    pistol_r42_spec = _load_study_builtin(
        "pistol-r42",
        handoff_root,
        recipe_kind="pistol_r42",
        recipe_version=42,
        env_toggle="HALO_PISTOL_R42",
        fallback_spec=pistol_r42_fallback,
    )
    sniper_r9_spec = _load_study_builtin(
        "sniper-r9",
        handoff_root,
        recipe_kind="sniper_r9",
        recipe_version=9,
        env_toggle="HALO_SNIPER_R9",
        fallback_spec=sniper_r9_fallback,
    )

    return [
        ("builtin:chief-r15", {
            "manifest": {
                "slug": "chief-r15",
                "asset": "characters/cyborg/cyborg",
                "revision": "R15",
                "variant": "campaign",
                "category": "actor",
                "recipe_kind": "chief_r15",
                "recipe_version": 15,
                "routing": "dedicated",
                "quality_policy": "distance_tiered",
                "campaign_only": True,
                "requires_skinned": True,
                "no_generic_bevel": True,
                "rigid_split_allowed": True,
                "provider_layout": True,
                "scenery_family": 24,
                "shader_prefix": "characters/cyborg/shaders/",
                "env_toggle": "HALO_ACTOR_CHIEF_GEO",
                "retail_shader_tags": {
                    "characters/cyborg/shaders/armor": 0,
                    "characters/cyborg/shaders/visor": 1,
                },
                "gates": {
                    "materials": True,
                    "bake_textures": True,
                    "geometry_refinement": True,
                    "transmissive_attachments": False,
                    "dynamic_emitters": False,
                    "lod_tiers": True,
                    "in_game_verification": True,
                },
            },
            "uv": dict(chief_uv_sec),
            "materials": {
                "bake": {
                    "target_resolution": [2048, 2048],
                    "candidate_resolution": [3072, 3072],
                    "channel_packing": "chief_atlas",
                    "physical_detail_scale": 6.0,
                    "toksvig_mips": True,
                    "gutter_uv_bands": 20,
                },
                "overrides": {
                    "characters/cyborg/shaders/visor": {
                        "zone_name": "visor",
                        "profile_id": 1,
                        "roughness": 0.254,
                        "F0_rgb": [0.76, 0.465, 0.062],
                        "grazing_rgb": [0.98, 0.735, 0.306],
                        "coat": 0.074,
                        "emission": [0.0, 0.0, 0.0],
                        "is_conductor": True,
                        "disable_legacy_relief": True,
                        "campaign_only": True,
                    },
                    "characters/cyborg/shaders/armor": {
                        "zone_name": "armor",
                        "profile_id": 0,
                        "disable_legacy_relief": True,
                        "campaign_only": True,
                    },
                },
                "zones": {
                    "shell": {"roughness": 0.363, "F0_rgb": [0.052, 0.054, 0.041], "coat": 0.084},
                    "carrier": {"roughness_base_range": [0.441, 0.618], "F0_rgb": [0.02, 0.021, 0.026]},
                    "collar": {"roughness_base_range": [0.341, 0.532], "F0_rgb": [0.026, 0.025, 0.029]},
                    "waist": {"roughness_base_range": [0.336, 0.538], "F0_rgb": [0.026, 0.025, 0.029]},
                    "tread": {"roughness_base_range": [0.496, 0.77], "F0": 0.032},
                    "visor_lip": {"study_id": 80, "roughness": 0.365, "F0_rgb": [0.043, 0.044, 0.036]},
                    "visor_gasket": {"study_id": 81, "roughness": 0.59, "F0": 0.016},
                },
            },
            "geometry": {
                "essential": [
                    "head and chest silhouettes, crown recesses, boot profile, throat folds, continuous waist",
                    "retail skin weights and locked attachment borders",
                    "olive visor lip, graphite seal, asymmetric shoulder optics, rear latch",
                ],
                "desirable": ["small tread flutes, optic seats, stepped vents"],
                "optional": ["micro edge chips and braid in shading"],
                "lod_proposals": chief_lods,
            },
            "dynamic_emitters": [],
        }, chief_base_dir),
        ("builtin:chief-mp-r15", {
            "manifest": {
                "slug": "chief-mp-r15",
                "asset": "characters/cyborg/cyborg",
                "revision": "R15",
                "variant": "multiplayer",
                "category": "actor",
                "recipe_kind": "chief_r15",
                "recipe_version": 15,
                "routing": "dedicated",
                "quality_policy": "distance_tiered",
                "campaign_only": False,
                "requires_skinned": True,
                "no_generic_bevel": True,
                "rigid_split_allowed": True,
                "mp_change_color": True,
                "provider_layout": True,
                "scenery_family": 24,
                "shader_prefix": "characters/cyborg/shaders/",
                "env_toggle": "HALO_ACTOR_CHIEF_MP_GEO",
                "retail_shader_tags": {
                    "characters/cyborg/shaders/armor": 0,
                    "characters/cyborg/shaders/visor": 1,
                },
                "gates": {
                    "materials": False,
                    "bake_textures": False,
                    "geometry_refinement": False,
                    "transmissive_attachments": False,
                    "dynamic_emitters": False,
                    "lod_tiers": False,
                    "in_game_verification": False,
                },
            },
            "uv": dict(chief_uv_sec),
            "materials": {
                "bake": {
                    "target_resolution": [2048, 2048],
                    "candidate_resolution": [3072, 3072],
                    "channel_packing": "chief_atlas",
                    "physical_detail_scale": 6.0,
                    "toksvig_mips": True,
                    "gutter_uv_bands": 20,
                },
                "overrides": {
                    "characters/cyborg/shaders/visor": {
                        "zone_name": "visor",
                        "profile_id": 1,
                        "roughness": 0.254,
                        "F0_rgb": [0.76, 0.465, 0.062],
                        "grazing_rgb": [0.98, 0.735, 0.306],
                        "coat": 0.074,
                        "emission": [0.0, 0.0, 0.0],
                        "is_conductor": True,
                        "disable_legacy_relief": True,
                        "campaign_only": False,
                    },
                    "characters/cyborg/shaders/armor": {
                        "zone_name": "armor",
                        "profile_id": 0,
                        "disable_legacy_relief": True,
                        "campaign_only": False,
                    },
                },
                "zones": {
                    "shell": {"roughness": 0.363, "F0_rgb": [0.052, 0.054, 0.041], "coat": 0.084},
                    "carrier": {"roughness_base_range": [0.441, 0.618], "F0_rgb": [0.02, 0.021, 0.026]},
                    "collar": {"roughness_base_range": [0.341, 0.532], "F0_rgb": [0.026, 0.025, 0.029]},
                    "waist": {"roughness_base_range": [0.336, 0.538], "F0_rgb": [0.026, 0.025, 0.029]},
                    "tread": {"roughness_base_range": [0.496, 0.77], "F0": 0.032},
                    "visor_lip": {"study_id": 80, "roughness": 0.365, "F0_rgb": [0.043, 0.044, 0.036]},
                    "visor_gasket": {"study_id": 81, "roughness": 0.59, "F0": 0.016},
                },
            },
            "geometry": {
                "essential": [
                    "shared R15 geometry recipe with per-instance multiplayer change color on painted plates and fittings",
                    "independent gold visor, black undersuit, exposed alloy, wear, lamps and seals",
                    "fitted visor lip, horizontal waist folds, shoulder hardware, rear latch and boot tread",
                ],
                "desirable": ["small tread flutes, optic seats, stepped vents"],
                "optional": ["micro edge chips and braid in shading"],
                "lod_proposals": chief_lods,
            },
            "dynamic_emitters": [],
        }, chief_base_dir),
        ("builtin:marine-armored-r6", {
            "manifest": {
                "slug": "marine-armored-r6",
                "asset": "characters/marine_armored/marine_armored",
                "revision": "R6",
                "category": "actor",
                "recipe_kind": "marine_armored",
                "routing": "dedicated",
                "campaign_only": False,
                "requires_skinned": True,
                "scenery_family": 23,
                "shader_prefix": "characters/marine_armored/shaders/",
                "shader_prefix_alt": "characters/marine armored/shaders/",
                "env_toggle": "HALO_MODEL_TESSELLATION",
                "gates": {"materials": True, "bake_textures": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {
                "bake": {
                    "target_resolution": [1024, 1024],
                    "channel_packing": "human_sss",
                    "toksvig_mips": True,
                    "skin_sss": True,
                },
                "zones": {
                    "skin": {
                        "roughness": 0.48, "F0": 0.028,
                        "sss_blend": 0.25, "sss_diffusion_mm": [1.0, 0.45, 0.25],
                    },
                },
            },
            "geometry": {
                "essential": ["armored silhouette and helmet curve", "retail face and skin weights"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 5982, "stock_min_tris": 1250, "pn_subdiv_mode": 2, "pn_max_tris": 16000},
                    "mid": {"enabled": True, "target_tris": 3028, "stock_min_tris": 950, "pn_subdiv_mode": 1, "pn_max_tris": 16000},
                    "crowd": {"enabled": True, "target_tris": 1500, "stock_min_tris": 550, "pn_subdiv_mode": 0, "pn_max_tris": 16000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:marine-field-r6", {
            "manifest": {
                "slug": "marine-field-r6",
                "asset": "characters/marine/marine",
                "revision": "R6",
                "category": "actor",
                "recipe_kind": "marine_field",
                "routing": "dedicated",
                "campaign_only": False,
                "requires_skinned": True,
                "scenery_family": 23,
                "shader_prefix": "characters/marine/shaders/marine_",
                "env_toggle": "HALO_MODEL_TESSELLATION",
                "gates": {"materials": True, "bake_textures": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {
                "bake": {
                    "target_resolution": [1024, 1024],
                    "channel_packing": "human_sss",
                    "toksvig_mips": True,
                    "skin_sss": True,
                },
                "zones": {
                    "skin": {
                        "roughness": 0.48, "F0": 0.028,
                        "sss_blend": 0.25, "sss_diffusion_mm": [1.0, 0.45, 0.25],
                    },
                },
            },
            "geometry": {
                "essential": ["boonie hat and fatigue silhouette", "retail face and skin weights"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 3996, "stock_min_tris": 850, "pn_subdiv_mode": 2, "pn_max_tris": 16000},
                    "mid": {"enabled": True, "target_tris": 1858, "stock_min_tris": 650, "pn_subdiv_mode": 1, "pn_max_tris": 16000},
                    "crowd": {"enabled": True, "target_tris": 1002, "stock_min_tris": 420, "pn_subdiv_mode": 0, "pn_max_tris": 16000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:crewman-r4", {
            "manifest": {
                "slug": "crewman-r4",
                "asset": "characters/crewman/crewman",
                "revision": "R4",
                "category": "actor",
                "recipe_kind": "crewman",
                "routing": "dedicated",
                "campaign_only": False,
                "requires_skinned": True,
                "fallback_crowd": True,
                "scenery_family": 23,
                "shader_prefix": "characters/crewman/shaders/",
                "env_toggle": "HALO_MODEL_TESSELLATION",
                "gates": {"materials": True, "bake_textures": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {
                "bake": {
                    "target_resolution": [1024, 1024],
                    "channel_packing": "human_sss",
                    "toksvig_mips": True,
                    "skin_sss": True,
                },
                "zones": {
                    "skin": {
                        "roughness": 0.48, "F0": 0.028,
                        "sss_blend": 0.25, "sss_diffusion_mm": [1.0, 0.45, 0.25],
                    },
                },
            },
            "geometry": {
                "essential": ["uniform silhouette and retail face"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 3788, "stock_min_tris": 800, "pn_subdiv_mode": 2, "pn_max_tris": 16000},
                    "mid": {"enabled": True, "target_tris": 1902, "stock_min_tris": 550, "pn_subdiv_mode": 1, "pn_max_tris": 16000},
                    "crowd": {"enabled": True, "target_tris": 950, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 16000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:pilot-r4", {
            "manifest": {
                "slug": "pilot-r4",
                "asset": "characters/pilot/pilot",
                "revision": "R4",
                "category": "actor",
                "recipe_kind": "pilot_r4",
                "routing": "dedicated",
                "campaign_only": False,
                "requires_skinned": True,
                "fallback_crowd": True,
                "scenery_family": 23,
                "shader_prefix": "characters/pilot/shaders/",
                "env_toggle": "HALO_MODEL_ATTACHMENTS",
                "gates": {
                    "materials": True, "bake_textures": True, "geometry_refinement": True,
                    "transmissive_attachments": True, "lod_tiers": True,
                },
            },
            "uv": {
                "atlas_px": [512, 512],
                "retail_uv_scale": [0.99950099, 2.1681819],
                "priority": ["sole", "boot", "trousers", "clasp", "rib", "vest"],
                "rectangles": {
                    "sole": [[484, 448, 512, 512]],
                    "boot": [[290, 480, 484, 512], [435, 448, 484, 480]],
                    "trousers": [[255, 255, 435, 274], [250, 274, 435, 324], [255, 324, 435, 480]],
                    "clasp": [[160, 328, 254, 345]],
                    "rib": [[108, 356, 154, 415], [223, 248, 254, 274]],
                    "vest": [[0, 324, 255, 512]],
                },
            },
            "materials": {
                "bake": {
                    "target_resolution": [1024, 1024],
                    "channel_packing": "human_sss",
                    "toksvig_mips": True,
                    "skin_sss": True,
                },
                "zones": {
                    "vest": {"study_id": 24, "roughness": 0.454, "F0": 0.031, "coat": 0.063},
                    "trousers": {"study_id": 36, "roughness": 0.759, "fuzz": 0.28},
                    "boot": {"roughness": 0.51, "F0": 0.028},
                    "lens": {
                        "ior": 1.51, "F0_rgb": [0.047, 0.068, 0.097],
                        "albedo_tint": [0.48, 0.625, 0.74], "glass_dielectric": True,
                    },
                    "skin": {
                        "roughness": 0.48, "F0": 0.028,
                        "sss_blend": 0.25, "sss_diffusion_mm": [1.0, 0.45, 0.25],
                    },
                },
            },
            "geometry": {
                "essential": ["curved smoked optical visor pane + elastomer rim on bip01 head", "retail face and skin"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 8756, "stock_min_tris": 1500, "pn_subdiv_mode": 2, "pn_max_tris": 16000},
                    "mid": {"enabled": True, "target_tris": 5160, "stock_min_tris": 900, "pn_subdiv_mode": 1, "pn_max_tris": 16000},
                    "crowd": {"enabled": True, "target_tris": 2288, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 16000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
                "attachments": [
                    {
                        "name": "visor_pane",
                        "bone": "bip01 head",
                        "rigid": True,
                        "transmissive": True,
                        "tri_budget": [320, 160, 0, 0],
                        "ior": 1.51,
                        "roughness": 0.04,
                        "tint_rgb": [0.48, 0.625, 0.74],
                        "transform_rows": [
                            [0.08715383, 0.99619484, 8.78931e-07],
                            [1.116318e-06, -9.50035e-07, 1.0],
                            [0.99619490, -0.08715378, -1.16507e-06],
                            [-0.55608279, 0.05967735, 4.49013e-07],
                        ],
                    },
                ],
            },
            "dynamic_emitters": [],
        }),
        ("builtin:jackal-r4", {
            "manifest": {
                "slug": "jackal-r4",
                "asset": "characters/jackal/jackal",
                "revision": "R4",
                "category": "actor",
                "recipe_kind": "jackal_r4",
                "routing": "dedicated",
                "campaign_only": False,
                "requires_skinned": True,
                "scenery_family": 14,
                "shader_prefix": "characters/jackal/shaders/",
                "env_toggle": "HALO_ACTOR_JACKAL_R4",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["head crest, eyes, arm profile, curved energy shield"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 4773, "stock_min_tris": 1800, "pn_subdiv_mode": 1, "pn_max_tris": 12000},
                    "mid": {"enabled": True, "target_tris": 2449, "stock_min_tris": 1200, "pn_subdiv_mode": 0, "pn_max_tris": 12000},
                    "crowd": {"enabled": True, "target_tris": 2221, "stock_min_tris": 700, "pn_subdiv_mode": 0, "pn_max_tris": 12000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:warthog-r8", {
            "manifest": {
                "slug": "warthog-r8",
                "asset": "vehicles/warthog/warthog",
                "revision": "R8",
                "category": "vehicle",
                "recipe_kind": "warthog_r8",
                "routing": "dedicated",
                "campaign_only": False,
                "requires_skinned": True,
                "fallback_crowd": True,
                "scenery_family": 11,
                "shader_prefix": "vehicles/warthog/shaders/",
                "shader_prefix_alt": "vehicles/rwarthog/shaders/",
                "env_toggle": "HALO_WARTHOG_R8_GEO",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["hull step relief, wheel well curvature, rollcage and turret silhouette"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 20074, "stock_min_tris": 2200, "pn_subdiv_mode": 2, "pn_max_tris": 12000},
                    "mid": {"enabled": True, "target_tris": 10560, "stock_min_tris": 1100, "pn_subdiv_mode": 1, "pn_max_tris": 12000},
                    "crowd": {"enabled": True, "target_tris": 2798, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 12000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:pelican-r6", {
            "manifest": {
                "slug": "pelican-r6",
                "asset": "vehicles/pelican/pelican",
                "revision": "R6",
                "category": "vehicle",
                "recipe_kind": "pelican_r6",
                "routing": "dedicated",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "scenery_family": 12,
                "shader_prefix": "vehicles/pelican/shaders/",
                "env_toggle": "HALO_VEHICLE_PELICAN",
                "gates": {
                    "materials": True, "geometry_refinement": True,
                    "transmissive_attachments": True, "dynamic_emitters": True, "lod_tiers": True,
                },
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["hull panel seams, troop bay interior, seats, cockpit canopy"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 10697, "stock_min_tris": 2600, "pn_subdiv_mode": 0, "pn_max_tris": 0},
                    "mid": {"enabled": True, "target_tris": 5345, "stock_min_tris": 250, "pn_subdiv_mode": 0, "pn_max_tris": 0},
                    "crowd": {"enabled": True, "target_tris": 2620, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": pelican_emitters,
        }),
        # ---------- Wave 21B + H1HM v2: First-Person Viewmodels (Sniper R9, Pistol R42, Covenant PN, UNSC) ----------
        sniper_r9_spec,
        ("builtin:fp-plasma-rifle-r1", {
            "manifest": {
                "slug": "fp-plasma-rifle-r1",
                "asset": "weapons/plasma rifle/fp/fp",
                "revision": "R1",
                "category": "weapon",
                "recipe_kind": "fp_plasma_rifle",
                "routing": "dedicated",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "weapons/plasma rifle/fp/shaders/",
                "env_toggle": "HALO_MODEL_TESSELLATION",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["crease-preserving double-precision PN subdivision on Covenant carapace"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 12869, "stock_min_tris": 1200, "pn_subdiv_mode": 3, "pn_max_tris": 12000},
                    "mid": {"enabled": True, "target_tris": 5965, "stock_min_tris": 400, "pn_subdiv_mode": 1, "pn_max_tris": 12000},
                    "crowd": {"enabled": True, "target_tris": 2259, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 12000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:fp-plasma-pistol-r1", {
            "manifest": {
                "slug": "fp-plasma-pistol-r1",
                "asset": "weapons/plasma pistol/fp/fp",
                "revision": "R1",
                "category": "weapon",
                "recipe_kind": "fp_plasma_pistol",
                "routing": "dedicated",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "weapons/plasma pistol/shaders/pp ",
                "env_toggle": "HALO_MODEL_TESSELLATION",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["crease-preserving double-precision PN subdivision on Covenant shell"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 9254, "stock_min_tris": 850, "pn_subdiv_mode": 3, "pn_max_tris": 12000},
                    "mid": {"enabled": True, "target_tris": 2400, "stock_min_tris": 120, "pn_subdiv_mode": 1, "pn_max_tris": 12000},
                    "crowd": {"enabled": True, "target_tris": 1030, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 12000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:fp-needler-r1", {
            "manifest": {
                "slug": "fp-needler-r1",
                "asset": "weapons/needler/fp/fp",
                "revision": "R1",
                "category": "weapon",
                "recipe_kind": "fp_needler",
                "routing": "dedicated",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "weapons/needler/shaders/needler ",
                "env_toggle": "HALO_MODEL_TESSELLATION",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["crease-preserving PN subdivision on Needler housing while keeping transparent crystal needles crisp"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 13406, "stock_min_tris": 1100, "pn_subdiv_mode": 3, "pn_max_tris": 12000},
                    "mid": {"enabled": True, "target_tris": 3714, "stock_min_tris": 400, "pn_subdiv_mode": 1, "pn_max_tris": 12000},
                    "crowd": {"enabled": True, "target_tris": 1774, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 12000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:fp-assault-rifle-r1", {
            "manifest": {
                "slug": "fp-assault-rifle-r1",
                "asset": "weapons/assault rifle/fp/fp",
                "revision": "R1",
                "category": "weapon",
                "recipe_kind": "fp_assault_rifle",
                "routing": "dedicated",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "weapons/assault rifle/fp/shaders/",
                "env_toggle": "HALO_FP_BEVEL",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["hard-surface convex edge beveling on MA5B receiver and shroud; preserves illuminated ammo display/compass"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 16060, "stock_min_tris": 1200, "pn_subdiv_mode": 0, "pn_max_tris": 11000},
                    "mid": {"enabled": True, "target_tris": 7331, "stock_min_tris": 80, "pn_subdiv_mode": 0, "pn_max_tris": 11000},
                    "crowd": {"enabled": True, "target_tris": 1964, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 11000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        pistol_r42_spec,
        ("builtin:fp-shotgun-r5", {
            "manifest": {
                "slug": "fp-shotgun-r5",
                "asset": "weapons/shotgun/fp/fp",
                "revision": "R5",
                "category": "weapon",
                "recipe_kind": "fp_shotgun",
                "routing": "dedicated",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "weapons/shotgun/shaders/shotgun ",
                "env_toggle": "HALO_FP_BEVEL",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["hard-surface convex edge beveling plus FP32 rest-space smooth receiver normal profile"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 13816, "stock_min_tris": 700, "pn_subdiv_mode": 0, "pn_max_tris": 14000},
                    "mid": {"enabled": True, "target_tris": 5835, "stock_min_tris": 110, "pn_subdiv_mode": 0, "pn_max_tris": 14000},
                    "crowd": {"enabled": True, "target_tris": 1516, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 14000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:fp-rocket-launcher-r5", {
            "manifest": {
                "slug": "fp-rocket-launcher-r5",
                "asset": "weapons/rocket launcher/fp/fp",
                "revision": "R5",
                "category": "weapon",
                "recipe_kind": "fp_rocket_launcher",
                "routing": "dedicated",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "weapons/rocket launcher/shaders/rocket launcher ",
                "env_toggle": "HALO_FP_BEVEL",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["hard-surface convex edge beveling plus SPNKr R5 cylindrical shell, turned lips, display inset, and twin barrel arcs"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 21180, "stock_min_tris": 900, "pn_subdiv_mode": 0, "pn_max_tris": 11000},
                    "mid": {"enabled": True, "target_tris": 8520, "stock_min_tris": 100, "pn_subdiv_mode": 0, "pn_max_tris": 11000},
                    "crowd": {"enabled": True, "target_tris": 2176, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 11000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:fp-cyborg-hands-r1", {
            "manifest": {
                "slug": "fp-cyborg-hands-r1",
                "asset": "characters/cyborg/fp/fp",
                "revision": "R1",
                "category": "actor",
                "recipe_kind": "fp_cyborg_hands",
                "routing": "dedicated",
                "campaign_only": False,
                "requires_skinned": True,
                "fallback_crowd": True,
                "shader_prefix": "characters/cyborg/fp/shaders/",
                "env_toggle": "HALO_FP_BEVEL",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["organic PN subdivision on rubber undersuit gloves and hard-surface beveling on MJOLNIR hand plates across 37 bones"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 11686, "stock_min_tris": 1200, "pn_subdiv_mode": 2, "pn_max_tris": 12000},
                    "mid": {"enabled": True, "target_tris": 3682, "stock_min_tris": 600, "pn_subdiv_mode": 1, "pn_max_tris": 12000},
                    "crowd": {"enabled": True, "target_tris": 1612, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 12000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        # ---------- Dedicated Vehicle Provider (Part 3 Proposal B: Ghost R7) ----------
        ("builtin:vehicle-ghost-r7", {
            "manifest": {
                "slug": "vehicle-ghost-r7",
                "asset": "vehicles/ghost/ghost",
                "revision": "R7",
                "category": "vehicle",
                "recipe_kind": "ghost_r7",
                "recipe_version": 7,
                "routing": "dedicated",
                "required_features": ["hull_grooves", "cockpit_saddle", "drive_hub"],
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "vehicles/ghost/shaders/",
                "env_toggle": "HALO_VEHICLE_GHOST_R7",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": [
                    "R3 folded-contour hull grooves on Type-32 RAV Ghost chassis",
                    "R6 sculpted cockpit saddle",
                    "R7 machined circular drive hub in bind space via forwarded node_from_bind",
                ],
                "lods": {
                    "near": {"enabled": True, "target_tris": 12000, "stock_min_tris": 1200, "pn_subdiv_mode": 2, "pn_max_tris": 14000, "crease_angle_deg": 42.0},
                    "mid": {"enabled": True, "target_tris": 6000, "stock_min_tris": 400, "pn_subdiv_mode": 1, "pn_max_tris": 8000, "crease_angle_deg": 42.0},
                    "crowd": {"enabled": True, "target_tris": 2000, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 4000, "crease_angle_deg": 42.0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        # ---------- Wave 22A: Intentionally Generic Mesh Operators ----------
        ("builtin:vehicle-banshee-r3", {
            "manifest": {
                "slug": "vehicle-banshee-r3",
                "asset": "vehicles/banshee/banshee",
                "revision": "R3",
                "category": "vehicle",
                "recipe_kind": "generic_pn",
                "routing": "generic",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "vehicles/banshee/shaders/",
                "env_toggle": "HALO_VEHICLE_BANSHEE_R3",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["crease-preserving FP32 PN subdivision on Type-26 GSA Banshee fuselage, canopy, and wings"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 12000, "stock_min_tris": 1000, "pn_subdiv_mode": 2, "pn_max_tris": 14000, "crease_angle_deg": 45.0},
                    "mid": {"enabled": True, "target_tris": 6000, "stock_min_tris": 350, "pn_subdiv_mode": 1, "pn_max_tris": 8000, "crease_angle_deg": 45.0},
                    "crowd": {"enabled": True, "target_tris": 2000, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 4000, "crease_angle_deg": 45.0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:vehicle-wraith-r4", {
            "manifest": {
                "slug": "vehicle-wraith-r4",
                "asset": "vehicles/wraith/wraith",
                "revision": "R4",
                "category": "vehicle",
                "recipe_kind": "generic_pn",
                "routing": "generic",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "vehicles/wraith/shaders/",
                "env_toggle": "HALO_VEHICLE_WRAITH_R4",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["crease-preserving FP32 PN subdivision on Type-25 Wraith mortar tank carapace"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 12000, "stock_min_tris": 1000, "pn_subdiv_mode": 2, "pn_max_tris": 14000, "crease_angle_deg": 45.0},
                    "mid": {"enabled": True, "target_tris": 6000, "stock_min_tris": 350, "pn_subdiv_mode": 1, "pn_max_tris": 8000, "crease_angle_deg": 45.0},
                    "crowd": {"enabled": True, "target_tris": 2000, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 4000, "crease_angle_deg": 45.0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:vehicle-shade-r5", {
            "manifest": {
                "slug": "vehicle-shade-r5",
                "asset": "vehicles/c gun turret/c gun turret",
                "revision": "R5",
                "category": "vehicle",
                "recipe_kind": "generic_pn",
                "routing": "generic",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "vehicles/c gun turret/shaders/",
                "shader_prefix_alt": "vehicles/c_gun_turret/shaders/",
                "env_toggle": "HALO_VEHICLE_SHADE_R5",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["crease-preserving FP32 PN subdivision on Covenant Shade turret pedestal and weapon housing"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 10000, "stock_min_tris": 600, "pn_subdiv_mode": 2, "pn_max_tris": 12000, "crease_angle_deg": 45.0},
                    "mid": {"enabled": True, "target_tris": 5000, "stock_min_tris": 200, "pn_subdiv_mode": 1, "pn_max_tris": 6000, "crease_angle_deg": 45.0},
                    "crowd": {"enabled": True, "target_tris": 1500, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 3000, "crease_angle_deg": 45.0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:vehicle-scorpion-r4", {
            "manifest": {
                "slug": "vehicle-scorpion-r4",
                "asset": "vehicles/scorpion/scorpion",
                "revision": "R4",
                "category": "vehicle",
                "recipe_kind": "generic_bevel",
                "routing": "generic",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "vehicles/scorpion/shaders/",
                "env_toggle": "HALO_VEHICLE_SCORPION_R4",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["hard-surface FP32 convex edge beveling on M808B Scorpion hull and turret armor plates"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 12000, "stock_min_tris": 1000, "pn_subdiv_mode": 4, "pn_max_tris": 14000, "crease_angle_deg": 35.0, "max_error_wu": 0.008},
                    "mid": {"enabled": True, "target_tris": 6000, "stock_min_tris": 350, "pn_subdiv_mode": 2, "pn_max_tris": 8000, "crease_angle_deg": 35.0, "max_error_wu": 0.008},
                    "crowd": {"enabled": True, "target_tris": 2000, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 4000, "crease_angle_deg": 35.0, "max_error_wu": 0.0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:vehicle-c-dropship-r1", {
            "manifest": {
                "slug": "vehicle-c-dropship-r1",
                "asset": "vehicles/c_dropship/c_dropship",
                "revision": "R1",
                "category": "vehicle",
                "recipe_kind": "generic_pn",
                "routing": "generic",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "vehicles/c_dropship/shaders/",
                "env_toggle": "HALO_MODEL_TESSELLATION",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["crease-preserving FP32 PN subdivision on Spirit Covenant dropship forks and hull"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 12000, "stock_min_tris": 600, "pn_subdiv_mode": 2, "pn_max_tris": 14000, "crease_angle_deg": 45.0},
                    "mid": {"enabled": True, "target_tris": 6000, "stock_min_tris": 200, "pn_subdiv_mode": 1, "pn_max_tris": 8000, "crease_angle_deg": 45.0},
                    "crowd": {"enabled": True, "target_tris": 2000, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 4000, "crease_angle_deg": 45.0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:scenery-rock-r1", {
            "manifest": {
                "slug": "scenery-rock-r1",
                "asset": "scenery/rocks/",
                "revision": "R1",
                "category": "scenery",
                "recipe_kind": "generic_relief",
                "routing": "generic",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "scenery/rocks/",
                "env_toggle": "HALO_SCENERY_ROCKS",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["watertight FP32 PN subdivision plus deterministic strata surface relief on boulders and rocks"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 8000, "stock_min_tris": 80, "pn_subdiv_mode": 2, "pn_max_tris": 12000, "crease_angle_deg": 55.0, "max_error_wu": 0.014},
                    "mid": {"enabled": True, "target_tris": 4000, "stock_min_tris": 32, "pn_subdiv_mode": 1, "pn_max_tris": 6000, "crease_angle_deg": 55.0, "max_error_wu": 0.008},
                    "crowd": {"enabled": True, "target_tris": 1200, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 2000, "crease_angle_deg": 55.0, "max_error_wu": 0.0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:scenery-flora-r1", {
            "manifest": {
                "slug": "scenery-flora-r1",
                "asset": "scenery/trees/",
                "revision": "R1",
                "category": "scenery",
                "recipe_kind": "generic_pn",
                "routing": "generic",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "scenery/trees/",
                "shader_prefix_alt": "scenery/plants/",
                "env_toggle": "HALO_SCENERY_FLORA",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["curved FP32 PN subdivision on tree trunks and stems while keeping alpha-tested foliage cards intact"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 6000, "stock_min_tris": 60, "pn_subdiv_mode": 2, "pn_max_tris": 10000, "crease_angle_deg": 50.0},
                    "mid": {"enabled": True, "target_tris": 3000, "stock_min_tris": 24, "pn_subdiv_mode": 1, "pn_max_tris": 5000, "crease_angle_deg": 50.0},
                    "crowd": {"enabled": True, "target_tris": 1000, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 2000, "crease_angle_deg": 50.0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:scenery-covenant-r3", {
            "manifest": {
                "slug": "scenery-covenant-r3",
                "asset": "scenery/c_storage/",
                "revision": "R3",
                "category": "scenery",
                "recipe_kind": "generic_bevel",
                "routing": "generic",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "scenery/c_",
                "shader_prefix_alt": "levels/b40/scenery/b40_metal_wide/shaders/",
                "env_toggle": "HALO_SCENERY_COVENANT",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["hard-surface FP32 convex edge beveling on Covenant supply crates, uplinks, barriers, and field generators"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 8000, "stock_min_tris": 60, "pn_subdiv_mode": 4, "pn_max_tris": 10000, "crease_angle_deg": 35.0, "max_error_wu": 0.005},
                    "mid": {"enabled": True, "target_tris": 4000, "stock_min_tris": 24, "pn_subdiv_mode": 2, "pn_max_tris": 5000, "crease_angle_deg": 35.0, "max_error_wu": 0.005},
                    "crowd": {"enabled": True, "target_tris": 1200, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 2000, "crease_angle_deg": 35.0, "max_error_wu": 0.0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:scenery-pickups-r3", {
            "manifest": {
                "slug": "scenery-pickups-r3",
                "asset": "powerups/",
                "revision": "R3",
                "category": "scenery",
                "recipe_kind": "generic_bevel",
                "routing": "generic",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "powerups/",
                "env_toggle": "HALO_SCENERY_PICKUPS",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["hard-surface FP32 convex edge beveling on healthpacks, ammo cases, and powerup frames"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 6000, "stock_min_tris": 40, "pn_subdiv_mode": 4, "pn_max_tris": 8000, "crease_angle_deg": 32.0, "max_error_wu": 0.003},
                    "mid": {"enabled": True, "target_tris": 3000, "stock_min_tris": 16, "pn_subdiv_mode": 2, "pn_max_tris": 4000, "crease_angle_deg": 32.0, "max_error_wu": 0.003},
                    "crowd": {"enabled": True, "target_tris": 1000, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 2000, "crease_angle_deg": 32.0, "max_error_wu": 0.0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:weapon-frag-grenade-r2", {
            "manifest": {
                "slug": "weapon-frag-grenade-r2",
                "asset": "weapons/frag grenade/frag grenade",
                "revision": "R2",
                "category": "weapon",
                "recipe_kind": "generic_pn",
                "routing": "generic",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "weapons/frag grenade/shaders/",
                "env_toggle": "HALO_FRAG_GRENADE_R2",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["crease-preserving FP32 PN subdivision on M9 HE-DP fragmentation grenade cast-iron body and fuze"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 6000, "stock_min_tris": 100, "pn_subdiv_mode": 2, "pn_max_tris": 8000, "crease_angle_deg": 45.0},
                    "mid": {"enabled": True, "target_tris": 3000, "stock_min_tris": 40, "pn_subdiv_mode": 1, "pn_max_tris": 4000, "crease_angle_deg": 45.0},
                    "crowd": {"enabled": True, "target_tris": 800, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 2000, "crease_angle_deg": 45.0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:w14-b40-spotlight-r1", {
            "manifest": {
                "slug": "w14-b40-spotlight-r1",
                "asset": "levels/b40/devices/b40_spotlight/b40_spotlight",
                "revision": "R1",
                "category": "scenery",
                "recipe_kind": "generic_bevel",
                "routing": "generic",
                "campaign_only": True,
                "requires_skinned": False,
                "fallback_crowd": False,
                "env_toggle": "HALO_W14_B40_SPOTLIGHT_R1",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["Refine rigid b40-spotlight on opaque surfaces. Retain retail UVs."],
                "lods": {
                    "near": {"enabled": True, "target_tris": 272, "stock_min_tris": 68, "pn_subdiv_mode": 2, "pn_max_tris": 14000, "crease_angle_deg": 45.0, "max_error_wu": 0.001},
                    "mid": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                    "crowd": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:w14-b40-ctorch-r1", {
            "manifest": {
                "slug": "w14-b40-ctorch-r1",
                "asset": "levels/b40/scenery/b40_ctorch/b40_ctorch",
                "revision": "R1",
                "category": "scenery",
                "recipe_kind": "generic_pn",
                "routing": "generic",
                "campaign_only": True,
                "requires_skinned": False,
                "fallback_crowd": False,
                "env_toggle": "HALO_W14_B40_CTORCH_R1",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["Refine rigid b40-ctorch on opaque surfaces. Retain retail UVs."],
                "lods": {
                    "near": {"enabled": True, "target_tris": 584, "stock_min_tris": 146, "pn_subdiv_mode": 2, "pn_max_tris": 14000, "crease_angle_deg": 45.0, "max_error_wu": 0.0},
                    "mid": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                    "crowd": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:w14-shuttle-bay-doors-r1", {
            "manifest": {
                "slug": "w14-shuttle-bay-doors-r1",
                "asset": "levels/a50/devices/shuttle bay doors/shuttle bay doors",
                "revision": "R1",
                "category": "scenery",
                "recipe_kind": "generic_pn",
                "routing": "generic",
                "campaign_only": True,
                "requires_skinned": False,
                "fallback_crowd": False,
                "env_toggle": "HALO_W14_SHUTTLE_BAY_DOORS_R1",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["Refine rigid shuttle-bay-doors on opaque surfaces. Retain retail UVs."],
                "lods": {
                    "near": {"enabled": True, "target_tris": 2200, "stock_min_tris": 550, "pn_subdiv_mode": 2, "pn_max_tris": 14000, "crease_angle_deg": 45.0, "max_error_wu": 0.0},
                    "mid": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                    "crowd": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:w14-baton-r1", {
            "manifest": {
                "slug": "w14-baton-r1",
                "asset": "scenery/baton/baton",
                "revision": "R1",
                "category": "scenery",
                "recipe_kind": "generic_bevel",
                "routing": "generic",
                "campaign_only": True,
                "requires_skinned": False,
                "fallback_crowd": False,
                "env_toggle": "HALO_W14_BATON_R1",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["Refine rigid baton on opaque surfaces. Retain retail UVs."],
                "lods": {
                    "near": {"enabled": True, "target_tris": 256, "stock_min_tris": 64, "pn_subdiv_mode": 2, "pn_max_tris": 14000, "crease_angle_deg": 45.0, "max_error_wu": 0.001},
                    "mid": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                    "crowd": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        # Wave 15: Shared-seam multi-material bevel/PN campaign props (12 models, 981 placements)
        *[
            ("builtin:" + slug, {
                "manifest": {
                    "slug": slug,
                    "asset": asset,
                    "revision": "R1",
                    "category": "scenery",
                    "recipe_kind": "generic_bevel",
                    "routing": "generic",
                    "campaign_only": True,
                    "requires_skinned": False,
                    "fallback_crowd": False,
                    "env_toggle": env_toggle,
                    "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
                },
                "uv": {"atlas_px": [512, 512]},
                "materials": {"zones": {}},
                "geometry": {
                    "essential": [desc],
                    "lods": {
                        "mid": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                        "crowd": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                        "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                        "near": {
                            "enabled": True,
                            "target_tris": target_tris,
                            "stock_min_tris": stock_min_tris,
                            "pn_subdiv_mode": 2,
                            "pn_max_tris": 20000,
                            "crease_angle_deg": crease_deg,
                            "max_error_wu": max_err,
                        },
                    },
                },
                "dynamic_emitters": [],
            })
            for (slug, asset, env_toggle, desc, target_tris, stock_min_tris, crease_deg, max_err) in (
                ("seam-a50-small-door-r1", "levels/a50/devices/small door/small door", "HALO_SEAM_A50_SMALL_DOOR_R1", "Weld rigid charts by position and bone for small-door", 840, 60, 42.0, 0.0015),
                ("seam-b40-b40-outerdoor-r1", "levels/b40/devices/b40_outerdoor/b40_outerdoor", "HALO_SEAM_B40_B40_OUTERDOOR_R1", "Weld rigid charts by position and bone for b40-outerdoor", 3360, 240, 42.0, 0.0015),
                ("seam-a10-door-blast-r1", "levels/a10/devices/doors/door blast/door blast", "HALO_SEAM_A10_DOOR_BLAST_R1", "Weld rigid charts by position and bone for door-blast", 14112, 1008, 42.0, 0.0015),
                ("seam-a10-h-oxy-tank-r1", "levels/a10/devices/h oxy tank/h oxy tank", "HALO_SEAM_A10_H_OXY_TANK_R1", "Weld rigid charts by position and bone for h-oxy-tank", 4690, 335, 55.0, 0.0015),
                ("seam-b30-door-small-r1", "levels/b30/devices/doors/door small/door small", "HALO_SEAM_B30_DOOR_SMALL_R1", "Weld rigid charts by position and bone for door-small", 13300, 950, 42.0, 0.0015),
                ("seam-a10-door-blast-closed-r1", "levels/a10/devices/doors/door blast closed/door blast closed", "HALO_SEAM_A10_DOOR_BLAST_CLOSED_R1", "Weld rigid charts by position and bone for door-blast-closed", 5936, 424, 42.0, 0.0015),
                ("seam-a10-door-small-no-glass-r1", "levels/a10/devices/doors/door small no glass/door small no glass", "HALO_SEAM_A10_DOOR_SMALL_NO_GLASS_R1", "Weld rigid charts by position and bone for door-small-no-glass", 7952, 568, 42.0, 0.0015),
                ("seam-a10-h-computer-bank-r1", "levels/a10/devices/h computer bank/h computer bank", "HALO_SEAM_A10_H_COMPUTER_BANK_R1", "Weld rigid charts by position and bone for h-computer-bank", 1736, 124, 42.0, 0.0015),
                ("seam-c20-holo-tri-control-r1", "levels/c20/devices/holo tri control/holo tri control", "HALO_SEAM_C20_HOLO_TRI_CONTROL_R1", "Weld rigid charts by position and bone for holo-tri-control", 3262, 233, 42.0, 0.0015),
                ("seam-a10-door-cryo-chamber-r1", "levels/a10/devices/doors/door cryo chamber/door cryo chamber", "HALO_SEAM_A10_DOOR_CRYO_CHAMBER_R1", "Weld rigid charts by position and bone for door-cryo-chamber", 6328, 452, 42.0, 0.0015),
                ("seam-c10-door-small-bashed-r1", "levels/c10/devices/door_small_bashed/door_small_bashed", "HALO_SEAM_C10_DOOR_SMALL_BASHED_R1", "Weld rigid charts by position and bone for door-small-bashed", 14504, 1036, 42.0, 0.0015),
                ("seam-landing-beacon-r1", "scenery/landing beacon/landing beacon", "HALO_SEAM_LANDING_BEACON_R1", "Weld rigid charts by position and bone for landing-beacon", 3220, 230, 42.0, 0.0015),
                # Wave 15: Deterministic runtime hero light fixtures (3 models, 594 placements)
                ("fixture-wall2-r1", "levels/b30/devices/light fixtures/light fixture wall2/light fixture wall2", "HALO_FIXTURE_WALL2_R1", "Weld rigid charts by position and bone for light-fixture-wall2", 2856, 204, 42.0, 0.0022),
                ("fixture-ceiling-r1", "levels/a50/devices/light_ceiling/light_ceiling", "HALO_FIXTURE_CEILING_R1", "Weld rigid charts by position and bone for light-ceiling", 1820, 130, 42.0, 0.0022),
                ("fixture-ground-r1", "levels/a50/devices/light_ground/light_ground", "HALO_FIXTURE_GROUND_R1", "Weld rigid charts by position and bone for light-ground", 2408, 172, 42.0, 0.0022),
                # Wave 16: Shared-seam multi-material campaign props batch 2 (20 models, 258 placements)
                ("seam-mustering-door-r1", "levels/a50/devices/mustering_door/mustering_door", "HALO_SEAM_MUSTERING_DOOR_R1", "Weld rigid charts by position and bone for mustering-door", 2352, 168, 42.0, 0.0015),
                ("seam-door-small-r1", "levels/a10/devices/doors/door small/door small", "HALO_SEAM_DOOR_SMALL_R1", "Weld rigid charts by position and bone for door-small", 8428, 602, 42.0, 0.0015),
                ("seam-door-large-r1", "levels/c20/devices/door_large/door_large", "HALO_SEAM_DOOR_LARGE_R1", "Weld rigid charts by position and bone for door-large", 8008, 572, 42.0, 0.0015),
                ("seam-door-airlock-r1", "levels/a10/devices/doors/door airlock/door airlock", "HALO_SEAM_DOOR_AIRLOCK_R1", "Weld rigid charts by position and bone for door-airlock", 6692, 478, 42.0, 0.0015),
                ("seam-b40-giantdoor-r1", "levels/b40/devices/b40_giantdoor/b40_giantdoor", "HALO_SEAM_B40_GIANTDOOR_R1", "Weld rigid charts by position and bone for b40-giantdoor", 5068, 362, 42.0, 0.0015),
                ("seam-door-jeff-tube-r1", "levels/a10/devices/doors/door jeff tube/door jeff tube", "HALO_SEAM_DOOR_JEFF_TUBE_R1", "Weld rigid charts by position and bone for door-jeff-tube", 7392, 528, 42.0, 0.0015),
                ("seam-b40-garagedoor-r1", "levels/b40/devices/b40_garagedoor/b40_garagedoor", "HALO_SEAM_B40_GARAGEDOOR_R1", "Weld rigid charts by position and bone for b40-garagedoor", 10304, 736, 42.0, 0.0015),
                ("seam-door-small-burnt-r1", "levels/a10/devices/doors/door small burnt/door small burnt", "HALO_SEAM_DOOR_SMALL_BURNT_R1", "Weld rigid charts by position and bone for door-small-burnt", 7980, 570, 42.0, 0.0015),
                ("seam-door-blast-half-r1", "levels/a10/devices/doors/door blast half/door blast half", "HALO_SEAM_DOOR_BLAST_HALF_R1", "Weld rigid charts by position and bone for door-blast-half", 6020, 430, 42.0, 0.0015),
                ("seam-b40-foglight-r1", "levels/b40/devices/b40_foglight/b40_foglight", "HALO_SEAM_B40_FOGLIGHT_R1", "Weld rigid charts by position and bone for b40-foglight", 1120, 80, 42.0, 0.0015),
                ("seam-h-barricade-large-gap-r1", "scenery/h_barricade_large_gap/h_barricade_large_gap", "HALO_SEAM_H_BARRICADE_LARGE_GAP_R1", "Weld rigid charts by position and bone for h-barricade-large-gap", 5208, 372, 42.0, 0.0015),
                ("seam-h-gun-rack-r1", "levels/a10/devices/h gun rack/h gun rack", "HALO_SEAM_H_GUN_RACK_R1", "Weld rigid charts by position and bone for h-gun-rack", 2772, 198, 42.0, 0.0015),
                ("seam-b40-shaftring-r1", "levels/b40/scenery/b40_shaftring/b40_shaftring", "HALO_SEAM_B40_SHAFTRING_R1", "Weld rigid charts by position and bone for b40-shaftring", 3024, 216, 42.0, 0.005),
                ("seam-b40-cpanel-r1", "levels/b40/scenery/b40_cpanel/b40_cpanel", "HALO_SEAM_B40_CPANEL_R1", "Weld rigid charts by position and bone for b40-cpanel", 3080, 220, 42.0, 0.0015),
                ("seam-h-barricade-small-visor-r1", "scenery/h_barricade_small_visor/h_barricade_small_visor", "HALO_SEAM_H_BARRICADE_SMALL_VISOR_R1", "Weld rigid charts by position and bone for h-barricade-small-visor", 3528, 252, 42.0, 0.0015),
                ("seam-blue-landing-beacon-r1", "scenery/blue landing beacon/blue landing beacon", "HALO_SEAM_BLUE_LANDING_BEACON_R1", "Weld rigid charts by position and bone for blue-landing-beacon", 3220, 230, 42.0, 0.0015),
                ("seam-chair-pod-r1", "levels/a10/devices/chairs/chair pod/chair pod", "HALO_SEAM_CHAIR_POD_R1", "Weld rigid charts by position and bone for chair-pod", 2856, 204, 42.0, 0.0015),
                ("seam-alert-light-r1", "levels/a10/devices/alert_light/alert_light", "HALO_SEAM_ALERT_LIGHT_R1", "Weld rigid charts by position and bone for alert-light", 1204, 86, 42.0, 0.0015),
                ("seam-h-computer-bank-burnt-r1", "levels/a10/devices/h computer bank burnt/h computer bank burnt", "HALO_SEAM_H_COMPUTER_BANK_BURNT_R1", "Weld rigid charts by position and bone for h-computer-bank-burnt", 1736, 124, 42.0, 0.0015),
                ("seam-h-barricade-large-r1", "scenery/h_barricade_large/h_barricade_large", "HALO_SEAM_H_BARRICADE_LARGE_R1", "Weld rigid charts by position and bone for h-barricade-large", 4984, 356, 42.0, 0.0015),
                # Wave 16: Sibling hero light fixtures (5 models, 166 placements)
                ("fixture-wall3-r1", "levels/b30/devices/light fixtures/light fixture wall3/light fixture wall3", "HALO_FIXTURE_WALL3_R1", "Weld rigid charts by position and bone for light-fixture-wall3", 2352, 168, 46.0, 0.0032),
                ("fixture-ceiling-large-r1", "levels/a50/devices/light_ceiling_large/light_ceiling_large", "HALO_FIXTURE_CEILING_LARGE_R1", "Weld rigid charts by position and bone for light-ceiling-large", 1820, 130, 42.0, 0.005),
                ("fixture-red-point-light-r1", "levels/c10/scenery/red point light/red point light", "HALO_FIXTURE_RED_POINT_LIGHT_R1", "Weld rigid charts by position and bone for red-point-light", 2576, 184, 38.0, 0.0011),
                ("fixture-cyan-point-light-r1", "levels/c10/scenery/cyan point light/cyan point light", "HALO_FIXTURE_CYAN_POINT_LIGHT_R1", "Weld rigid charts by position and bone for cyan-point-light", 2576, 184, 38.0, 0.0011),
                ("fixture-green-point-light-r1", "levels/c10/scenery/green point light/green point light", "HALO_FIXTURE_GREEN_POINT_LIGHT_R1", "Weld rigid charts by position and bone for green-point-light", 2576, 184, 38.0, 0.0011),
            )
        ],
        # Wave 17: Iconic campaign setpieces, vehicles, machinery & final 4 light fixtures (23 models, 88 placements)
        *[
            ("builtin:" + slug, {
                "manifest": {
                    "slug": slug,
                    "asset": asset,
                    "revision": "R1",
                    "category": "scenery",
                    "recipe_kind": recipe_kind,
                    "routing": "generic",
                    "campaign_only": True,
                    "requires_skinned": False,
                    "fallback_crowd": False,
                    "env_toggle": env_toggle,
                    "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
                },
                "uv": {"atlas_px": [512, 512]},
                "materials": {"zones": {}},
                "geometry": {
                    "essential": [desc],
                    "lods": {
                        "mid": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                        "crowd": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                        "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                        "near": {
                            "enabled": True,
                            "target_tris": target_tris,
                            "stock_min_tris": stock_min_tris,
                            "pn_subdiv_mode": pn_subdiv_mode,
                            "pn_max_tris": pn_max_tris,
                            "crease_angle_deg": crease_deg,
                            "max_error_wu": max_err,
                        },
                    },
                },
                "dynamic_emitters": [],
            })
            for (slug, asset, recipe_kind, env_toggle, desc, target_tris, stock_min_tris, pn_subdiv_mode, pn_max_tris, crease_deg, max_err) in (
                ("seam-fighterbomber-r1", "vehicles/fighterbomber/fighterbomber", "generic_bevel", "HALO_SEAM_FIGHTERBOMBER_R1", "Weld rigid charts by position and bone for fighterbomber", 24000, 2514, 2, 24000, 42.0, 0.004),
                ("seam-lifepod-entry-r1", "vehicles/lifepod_entry/lifepod_entry", "generic_pn", "HALO_SEAM_LIFEPOD_ENTRY_R1", "Weld rigid charts by position and bone for lifepod-entry", 9200, 2690, 2, 9200, 42.0, 0.0015),
                ("seam-lifepod-device-r1", "levels/a10/devices/lifepod device/lifepod device", "generic_bevel", "HALO_SEAM_LIFEPOD_DEVICE_R1", "Weld rigid charts by position and bone for lifepod-device", 20000, 1679, 2, 20000, 42.0, 0.0015),
                ("seam-lifepod-r1", "vehicles/lifepod/lifepod", "generic_pn", "HALO_SEAM_LIFEPOD_R1", "Weld rigid charts by position and bone for lifepod", 21500, 7486, 2, 21500, 42.0, 0.0015),
                ("seam-lifepod-crashed-r1", "scenery/vehicles/lifepod_crashed/lifepod_crashed", "generic_pn", "HALO_SEAM_LIFEPOD_CRASHED_R1", "Weld rigid charts by position and bone for lifepod-crashed", 19000, 6954, 2, 19000, 42.0, 0.0015),
                ("seam-lifepod-atmosphere-entry-r1", "scenery/vehicles/lifepod_atmosphere_entry/lifepod_atmosphere_entry", "generic_pn", "HALO_SEAM_LIFEPOD_ATMOSPHERE_ENTRY_R1", "Weld rigid charts by position and bone for lifepod-atmosphere-entry", 7000, 2234, 2, 7000, 42.0, 0.0015),
                ("seam-engine-piston-r1", "levels/a10/devices/engine piston/engine piston", "generic_bevel", "HALO_SEAM_ENGINE_PISTON_R1", "Weld rigid charts by position and bone for engine-piston", 1680, 120, 2, 1680, 42.0, 0.0015),
                ("seam-b40-lift1600-r1", "levels/b40/devices/b40_lift1600/b40_lift1600", "generic_bevel", "HALO_SEAM_B40_LIFT1600_R1", "Weld rigid charts by position and bone for b40-lift1600", 1736, 124, 2, 1736, 42.0, 0.0015),
                ("seam-b40-lift4800-r1", "levels/b40/devices/b40_lift4800/b40_lift4800", "generic_bevel", "HALO_SEAM_B40_LIFT4800_R1", "Weld rigid charts by position and bone for b40-lift4800", 1736, 124, 2, 1736, 42.0, 0.0015),
                ("seam-lift-r1", "levels/c10/devices/lift/lift", "generic_bevel", "HALO_SEAM_LIFT_R1", "Weld rigid charts by position and bone for lift", 2968, 212, 2, 2968, 42.0, 0.0015),
                ("seam-platform-r1", "levels/c20/devices/platform/platform", "generic_bevel", "HALO_SEAM_PLATFORM_R1", "Weld rigid charts by position and bone for platform", 11508, 822, 2, 11508, 42.0, 0.003),
                ("seam-chair-pilot-r1", "levels/a10/devices/chairs/chair pilot/chair pilot", "generic_bevel", "HALO_SEAM_CHAIR_PILOT_R1", "Weld rigid charts by position and bone for chair-pilot", 9072, 648, 2, 9072, 42.0, 0.0015),
                ("seam-door-jeff-tube-burnt-r1", "levels/a10/devices/doors/door jeff tube burnt/door jeff tube burnt", "generic_bevel", "HALO_SEAM_DOOR_JEFF_TUBE_BURNT_R1", "Weld rigid charts by position and bone for door-jeff-tube-burnt", 6664, 476, 2, 6664, 42.0, 0.0015),
                ("seam-elevator-r1", "levels/a10/devices/elevator/elevator", "generic_bevel", "HALO_SEAM_ELEVATOR_R1", "Weld rigid charts by position and bone for elevator", 10192, 728, 2, 10192, 42.0, 0.0015),
                ("seam-torpedo-bridge-r1", "levels/a30/devices/torpedo_bridge/torpedo_bridge", "generic_bevel", "HALO_SEAM_TORPEDO_BRIDGE_R1", "Weld rigid charts by position and bone for torpedo-bridge", 20000, 1566, 2, 20000, 42.0, 0.004),
                ("seam-index-platform-r1", "levels/c20/devices/index platform/index platform", "generic_bevel", "HALO_SEAM_INDEX_PLATFORM_R1", "Weld rigid charts by position and bone for index-platform", 20000, 2176, 2, 20000, 42.0, 0.003),
                ("seam-c40-brokendoor-r1", "levels/c40/devices/c40_brokendoor/c40_brokendoor", "generic_bevel", "HALO_SEAM_C40_BROKENDOOR_R1", "Weld rigid charts by position and bone for c40-brokendoor", 10304, 736, 2, 10304, 42.0, 0.0015),
                ("seam-h-barricade-small-r1", "scenery/h_barricade_small/h_barricade_small", "generic_bevel", "HALO_SEAM_H_BARRICADE_SMALL_R1", "Weld rigid charts by position and bone for h-barricade-small", 3024, 216, 2, 3024, 42.0, 0.0015),
                ("seam-door-mainshaft-r1", "levels/c20/devices/door_mainshaft/door_mainshaft", "generic_bevel", "HALO_SEAM_DOOR_MAINSHAFT_R1", "Weld rigid charts by position and bone for door-mainshaft", 3024, 216, 2, 3024, 42.0, 0.0015),
                ("seam-light-fixture-floor2-r1", "levels/b30/devices/light fixtures/light fixture floor2/light fixture floor2", "generic_bevel", "HALO_SEAM_LIGHT_FIXTURE_FLOOR2_R1", "Weld rigid charts by position and bone for light-fixture-floor2", 2576, 184, 2, 2576, 42.0, 0.0015),
                ("seam-light-fixture-ceiling2-r1", "levels/b30/devices/light fixtures/light fixture ceiling2/light fixture ceiling2", "generic_bevel", "HALO_SEAM_LIGHT_FIXTURE_CEILING2_R1", "Weld rigid charts by position and bone for light-fixture-ceiling2", 3136, 224, 2, 3136, 42.0, 0.0015),
                ("seam-light-fixture-floor1-r1", "levels/b30/devices/light fixtures/light fixture floor1/light fixture floor1", "generic_bevel", "HALO_SEAM_LIGHT_FIXTURE_FLOOR1_R1", "Weld rigid charts by position and bone for light-fixture-floor1", 1904, 136, 2, 1904, 42.0, 0.0015),
                ("fixture-orange-point-light-r1", "levels/c10/scenery/orange point light/orange point light", "generic_bevel", "HALO_FIXTURE_ORANGE_POINT_LIGHT_R1", "Weld rigid charts by position and bone for orange-point-light", 2576, 184, 2, 2576, 38.0, 0.0011),
            )
        ],
        # Wave 18: Iconic unrefined campaign actors & plasma grenade (8 models: Spark, Sentinel, Hunter, Flood x4, Plasma Grenade)
        *[
            ("builtin:" + slug, {
                "manifest": {
                    "slug": slug,
                    "asset": asset,
                    "revision": "R1",
                    "category": category,
                    "recipe_kind": "generic_pn",
                    "routing": "generic",
                    "campaign_only": True,
                    "requires_skinned": req_skinned,
                    "fallback_crowd": False,
                    "env_toggle": env_toggle,
                    "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
                },
                "uv": {"atlas_px": [512, 512]},
                "materials": {"zones": {}},
                "geometry": {
                    "essential": [desc],
                    "lods": {
                        "near": {
                            "enabled": True,
                            "target_tris": near_t,
                            "stock_min_tris": near_min,
                            "pn_subdiv_mode": 2,
                            "pn_max_tris": near_t,
                            "crease_angle_deg": crease_deg,
                            "max_error_wu": max_err,
                        },
                        "mid": (
                            {
                                "enabled": True,
                                "target_tris": mid_t,
                                "stock_min_tris": mid_min,
                                "pn_subdiv_mode": 2,
                                "pn_max_tris": mid_t,
                                "crease_angle_deg": crease_deg,
                                "max_error_wu": max_err,
                            }
                            if mid_t > 0
                            else {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0}
                        ),
                        "crowd": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                        "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                    },
                },
                "dynamic_emitters": [],
            })
            for (slug, asset, category, req_skinned, env_toggle, desc, near_t, near_min, mid_t, mid_min, crease_deg, max_err) in (
                ("seam-actor-monitor-r1", "characters/monitor/monitor", "actor", False, "HALO_SEAM_ACTOR_MONITOR_R1", "Conforming rigid patches on monitor, lock blend triangles and optical zones", 6200, 1126, 2700, 750, 52.0, 0.002),
                ("seam-actor-sentinel-r1", "characters/sentinel/sentinel", "actor", False, "HALO_SEAM_ACTOR_SENTINEL_R1", "Conforming rigid patches on sentinel, lock blend triangles and optical zones", 6900, 1586, 3360, 1200, 48.0, 0.0025),
                ("seam-actor-hunter-r1", "characters/hunter/hunter", "actor", True, "HALO_SEAM_ACTOR_HUNTER_R1", "Conforming rigid patches on hunter, lock blend triangles and optical zones", 7400, 2006, 3900, 1200, 50.0, 0.003),
                ("seam-actor-plasma-grenade-r1", "weapons/plasma grenade/plasma grenade", "weapon", False, "HALO_SEAM_ACTOR_PLASMA_GRENADE_R1", "Conforming rigid patches on plasma grenade, lock blend triangles and optical zones", 1720, 136, 0, 0, 65.0, 0.00165),
                ("seam-actor-floodcombat-human-r1", "characters/floodcombat_human/floodcombat_human", "actor", True, "HALO_SEAM_ACTOR_FLOODCOMBAT_HUMAN_R1", "Conforming rigid patches on floodcombat_human, lock blend triangles and optical zones", 5500, 1744, 2850, 900, 61.0, 0.0025),
                ("seam-actor-floodcombat-elite-r1", "characters/floodcombat elite/floodcombat elite", "actor", True, "HALO_SEAM_ACTOR_FLOODCOMBAT_ELITE_R1", "Conforming rigid patches on floodcombat elite, lock blend triangles and optical zones", 5100, 1600, 2730, 800, 61.0, 0.003),
                ("seam-actor-floodcarrier-r1", "characters/floodcarrier/floodcarrier", "actor", True, "HALO_SEAM_ACTOR_FLOODCARRIER_R1", "Conforming rigid patches on floodcarrier, lock blend triangles and optical zones", 2750, 1022, 1820, 700, 66.0, 0.004),
                ("seam-actor-flood-infection-r1", "characters/flood_infection/flood_infection", "actor", True, "HALO_SEAM_ACTOR_FLOOD_INFECTION_R1", "Conforming rigid patches on flood_infection, lock blend triangles and optical zones", 1950, 636, 1100, 400, 64.0, 0.002),
                # Wave 19: Remaining campaign characters (Keyes, Flood Keyes, Spec-Ops Elite, corpse) + 3rd-person world/Covenant/PC weapons
                ("seam-actor-captain-r1", "characters/captain/captain", "actor", True, "HALO_SEAM_ACTOR_CAPTAIN_R1", "Conforming rigid patches on captain, keep articulation, facial animation and effects intact", 4600, 1304, 0, 0, 52.0, 0.00165),
                ("seam-actor-captain-ingame-r1", "characters/captain_ingame/captain_ingame", "actor", True, "HALO_SEAM_ACTOR_CAPTAIN_INGAME_R1", "Conforming rigid patches on captain_ingame, keep articulation, facial animation and effects intact", 4180, 1308, 0, 0, 52.0, 0.00165),
                ("seam-actor-flood-captain-r1", "characters/flood_captain/flood_captain", "actor", True, "HALO_SEAM_ACTOR_FLOOD_CAPTAIN_R1", "Conforming rigid patches on flood_captain, keep articulation, facial animation and effects intact", 7800, 2650, 0, 0, 60.0, 0.008),
                ("seam-actor-elite-special-r1", "characters/elite/elite_special/elite_special", "actor", True, "HALO_SEAM_ACTOR_ELITE_SPECIAL_R1", "Conforming rigid patches on elite_special, keep articulation, facial animation and effects intact", 4650, 1022, 2320, 940, 52.0, 0.003),
                ("seam-actor-elite-corpse-r1", "characters/elite/elite_corpse/elite_corpse", "actor", False, "HALO_SEAM_ACTOR_ELITE_CORPSE_R1", "Conforming rigid patches on elite_corpse, keep articulation, facial animation and effects intact", 4210, 1698, 0, 0, 52.0, 0.002),
                ("seam-actor-world-pistol-r1", "weapons/pistol/pistol", "weapon", False, "HALO_SEAM_ACTOR_WORLD_PISTOL_R1", "Conforming rigid patches on pistol, keep articulation, facial animation and effects intact", 2600, 787, 0, 0, 43.0, 0.0006),
                ("seam-actor-world-sniper-rifle-r1", "weapons/sniper rifle/sniper rifle", "weapon", False, "HALO_SEAM_ACTOR_WORLD_SNIPER_RIFLE_R1", "Conforming rigid patches on sniper rifle, keep articulation, facial animation and effects intact", 3960, 1349, 0, 0, 45.0, 0.0012),
                ("seam-actor-energy-sword-r1", "weapons/energy sword/energy sword", "weapon", False, "HALO_SEAM_ACTOR_ENERGY_SWORD_R1", "Conforming rigid patches on energy sword, keep articulation, facial animation and effects intact", 940, 32, 0, 0, 55.0, 0.0014),
                ("seam-actor-fuel-rod-gun-r1", "weapons/fuel rod gun/fuel rod gun", "weapon", False, "HALO_SEAM_ACTOR_FUEL_ROD_GUN_R1", "Conforming rigid patches on fuel rod gun, keep articulation, facial animation and effects intact", 2640, 629, 0, 0, 56.0, 0.002),
                ("seam-actor-flamethrower-r1", "weapons/flamethrower/flamethrower", "weapon", False, "HALO_SEAM_ACTOR_FLAMETHROWER_R1", "Conforming rigid patches on flamethrower, keep articulation, facial animation and effects intact", 3850, 1442, 0, 0, 47.0, 0.0013),
                ("seam-actor-flamethrower-fp-r1", "weapons/flamethrower/fp/fp", "weapon", False, "HALO_SEAM_ACTOR_FLAMETHROWER_FP_R1", "Conforming rigid patches on flamethrower fp, keep articulation, facial animation and effects intact", 6850, 2166, 0, 0, 47.0, 0.0013),
                # Wave 20: Final 6 campaign 3rd-person world weapons (100% campaign weapon coverage)
                ("seam-actor-world-assault-rifle-r1", "weapons/assault rifle/assault rifle", "weapon", False, "HALO_SEAM_ACTOR_WORLD_ASSAULT_RIFLE_R1", "World assault rifle only. Preserve displays, cutouts, emission, UV charts and rigid nodes.", 3590, 748, 0, 0, 46.0, 0.0015),
                ("seam-actor-world-shotgun-r1", "weapons/shotgun/shotgun", "weapon", False, "HALO_SEAM_ACTOR_WORLD_SHOTGUN_R1", "World shotgun only. Preserve displays, cutouts, emission, UV charts and rigid nodes.", 3780, 1086, 0, 0, 44.0, 0.0018),
                ("seam-actor-world-rocket-launcher-r1", "weapons/rocket launcher/rocket launcher", "weapon", False, "HALO_SEAM_ACTOR_WORLD_ROCKET_LAUNCHER_R1", "World rocket launcher only. Preserve displays, cutouts, emission, UV charts and rigid nodes.", 4670, 1446, 0, 0, 44.0, 0.0013),
                ("seam-actor-world-plasma-rifle-r1", "weapons/plasma rifle/plasma rifle", "weapon", False, "HALO_SEAM_ACTOR_WORLD_PLASMA_RIFLE_R1", "World plasma rifle only. Preserve displays, cutouts, emission, UV charts and rigid nodes.", 3300, 1010, 0, 0, 55.0, 0.0016),
                ("seam-actor-world-plasma-pistol-r1", "weapons/plasma pistol/plasma pistol", "weapon", False, "HALO_SEAM_ACTOR_WORLD_PLASMA_PISTOL_R1", "World plasma pistol only. Preserve displays, cutouts, emission, UV charts and rigid nodes.", 2570, 770, 0, 0, 55.0, 0.0013),
                ("seam-actor-world-needler-r1", "weapons/needler/needler", "weapon", False, "HALO_SEAM_ACTOR_WORLD_NEEDLER_R1", "World needler only. Preserve displays, cutouts, emission, UV charts and rigid nodes.", 2460, 544, 0, 0, 54.0, 0.0018),
            )
        ],
    ]


# ---------- CLI Entry Point ----------


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        description="Validate and compile GOAT H1 handoff.json manifests into .h1h binary or C11 header tables."
    )
    parser.add_argument("inputs", nargs="*", help="Input handoff.json file(s)")
    parser.add_argument("--check", action="store_true", help="Validate schema strictly without writing outputs")
    parser.add_argument("--out-bin", type=Path, help="Output deterministic little-endian .h1h binary manifest")
    parser.add_argument("--out-c", type=Path, help="Output C11 static table header (.inc)")
    parser.add_argument(
        "--emit-builtin",
        type=Path,
        help="Compile all built-in approved assets (Chief R15 + 7 Wave 17D assets) into a C11 .inc header",
    )
    parser.add_argument(
        "--emit-builtin-bin",
        type=Path,
        help="Compile all built-in approved assets into a binary .h1h file",
    )
    parser.add_argument("--dump", type=Path, help="Inspect and print human-readable summary of a .h1h file")
    args = parser.parse_args(argv)

    if args.dump:
        try:
            print(dump_h1h(args.dump.read_bytes()))
            return 0
        except Exception as exc:
            print(f"error: {exc}", file=sys.stderr)
            return 1

    if args.emit_builtin or args.emit_builtin_bin:
        bundle = compile_bundle(builtin_handoff_specs())
        if args.emit_builtin:
            args.emit_builtin.parent.mkdir(parents=True, exist_ok=True)
            args.emit_builtin.write_text(emit_c_header(bundle), encoding="utf-8")
        if args.emit_builtin_bin:
            args.emit_builtin_bin.parent.mkdir(parents=True, exist_ok=True)
            args.emit_builtin_bin.write_bytes(serialize_h1h(bundle))
        return 0

    if not args.inputs:
        parser.error("provide one or more handoff.json inputs, --dump <file.h1h>, or --emit-builtin <path>")

    items: List[Tuple[str, Dict[str, Any], Path]] = []
    for raw_path in args.inputs:
        p = Path(raw_path).resolve()
        try:
            parsed = json.loads(p.read_text(encoding="utf-8"))
        except Exception as exc:
            print(f"error reading {p}: {exc}", file=sys.stderr)
            return 1
        items.append((str(p), parsed, p.parent))

    try:
        bundle = compile_bundle(items)
    except HandoffValidationError as exc:
        for err in exc.errors:
            print(f"schema error: {err}", file=sys.stderr)
        return 1

    if args.check:
        print(
            f"OK: {len(bundle.assets)} asset(s), {len(bundle.materials)} material(s), "
            f"{len(bundle.emitters)} emitter(s), {len(bundle.attachments)} attachment(s), "
            f"{len(bundle.uv_rects)} UV rect(s), {len(bundle.atlas_charts)} atlas chart(s), "
            f"{len(bundle.retail_parts)} retail part(s), {len(bundle.rigid_batches)} rigid batch(es), "
            f"{len(bundle.optics)} optic(s)"
        )
        return 0

    if args.out_bin:
        args.out_bin.parent.mkdir(parents=True, exist_ok=True)
        args.out_bin.write_bytes(serialize_h1h(bundle))
    if args.out_c:
        args.out_c.parent.mkdir(parents=True, exist_ok=True)
        args.out_c.write_text(emit_c_header(bundle), encoding="utf-8")

    if not args.out_bin and not args.out_c:
        print(dump_h1h(serialize_h1h(bundle)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
