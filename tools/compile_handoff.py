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
FORMAT_VERSION = 1
LOD_TIERS = 4
UNASSIGNED_U32 = 0xFFFFFFFF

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
    "sniper_r9": 9,
    "sniper": 9,
    "fp_sniper": 9,
    "fp_plasma_rifle": 10,
    "fp_plasma_pistol": 11,
    "fp_needler": 12,
    "fp_assault_rifle": 13,
    "fp_pistol": 14,
    "fp_shotgun": 15,
    "fp_rocket_launcher": 16,
    "fp_cyborg_hands": 17,
    "generic_pn": 18,
    "generic_bevel": 19,
    "generic_relief": 20,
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
    9: "sniper_r9",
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
}

ASSET_CAMPAIGN_ONLY = 1 << 0
ASSET_REQUIRES_SKINNED = 1 << 1
ASSET_FAR_ENABLED = 1 << 2
ASSET_FALLBACK_CROWD = 1 << 3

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
FILE_HEADER_FMT = "<4s15I"
LOD_TIER_FMT = "<6I8f2I32s"
BAKE_SPEC_FMT = "<8I3f5I"
ASSET_HEAD_FMT = "<64s128s96s96s48s16s16I"
MATERIAL_FMT = "<128s48s4I32f"
EMITTER_FMT = "<40s3I19f"
ATTACHMENT_FMT = "<32s40s6I17f7I"
UV_RECT_FMT = "<32s4I4f"

assert struct.calcsize(FILE_HEADER_FMT) == 64
assert struct.calcsize(LOD_TIER_FMT) == 96
assert struct.calcsize(BAKE_SPEC_FMT) == 64
assert struct.calcsize(ASSET_HEAD_FMT) == 512
assert struct.calcsize(ASSET_HEAD_FMT) + struct.calcsize(BAKE_SPEC_FMT) + 4 * struct.calcsize(LOD_TIER_FMT) == 960
assert struct.calcsize(MATERIAL_FMT) == 320
assert struct.calcsize(EMITTER_FMT) == 128
assert struct.calcsize(ATTACHMENT_FMT) == 192
assert struct.calcsize(UV_RECT_FMT) == 64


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
        return head + self.bake.pack() + b"".join(tier.pack() for tier in self.lods)


@dataclass
class CompiledBundle:
    assets: List[AssetRecord] = field(default_factory=list)
    materials: List[MaterialRecord] = field(default_factory=list)
    emitters: List[EmitterRecord] = field(default_factory=list)
    attachments: List[AttachmentRecord] = field(default_factory=list)
    uv_rects: List[UvRectRecord] = field(default_factory=list)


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


def _infer_recipe_kind(asset_id: str, tag_path: str) -> int:
    s = f"{asset_id} {tag_path}".lower()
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
    if "sniper" in s:
        return RECIPE_KINDS["sniper_r9"]
    if "plasma rifle" in s or "plasma_rifle" in s or "plasma-rifle" in s:
        return RECIPE_KINDS["fp_plasma_rifle"]
    if "plasma pistol" in s or "plasma_pistol" in s or "plasma-pistol" in s:
        return RECIPE_KINDS["fp_plasma_pistol"]
    if "needler" in s:
        return RECIPE_KINDS["fp_needler"]
    if "assault rifle" in s or "assault_rifle" in s or "assault-rifle" in s:
        return RECIPE_KINDS["fp_assault_rifle"]
    if "pistol" in s:
        return RECIPE_KINDS["fp_pistol"]
    if "shotgun" in s:
        return RECIPE_KINDS["fp_shotgun"]
    if "rocket launcher" in s or "rocket_launcher" in s or "rocket-launcher" in s:
        return RECIPE_KINDS["fp_rocket_launcher"]
    return 0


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
) -> Tuple[AssetRecord, List[MaterialRecord], List[EmitterRecord], List[AttachmentRecord], List[UvRectRecord]]:
    """Validate a parsed handoff.json dict and compile it into binary-ready records."""
    errors: List[str] = []
    if not isinstance(data, dict):
        raise HandoffValidationError([f"{source_name}: root must be a JSON object"])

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

    # Recipe kind
    raw_recipe = manifest.get("recipe_kind")
    if raw_recipe is None:
        recipe_kind = _infer_recipe_kind(asset_id, tag_path)
    elif isinstance(raw_recipe, str) and raw_recipe.strip().lower() in RECIPE_KINDS:
        recipe_kind = RECIPE_KINDS[raw_recipe.strip().lower()]
    elif _is_int(raw_recipe) and raw_recipe >= 0:
        recipe_kind = int(raw_recipe)
    else:
        errors.append(f"{source_name}: invalid manifest.recipe_kind {raw_recipe!r}")
        recipe_kind = 0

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
        }
        for mk, mv in mat_sec.items():
            if mk in skip_mat_keys or not isinstance(mv, dict):
                continue
            _parse_material_entry(str(mk), mv, explicit_shader_tag="", is_zone_only=True)

    # --- Section 4: Geometry, LODs, Feature Priorities & Attachments ---
    lods = [LodTierSpec() for _ in range(LOD_TIERS)]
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

        def _parse_lod_entry(tier_idx: int, entry: Dict[str, Any], ctx: str) -> None:
            if not (0 <= tier_idx < LOD_TIERS):
                errors.append(f"{ctx}: invalid LOD tier index {tier_idx}")
                return
            spec = lods[tier_idx]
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
            if tier_idx == 3 and (spec.flags & LOD_ENABLED) != 0 and not is_test_only:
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

        # Parse LOD proposals (chief-r15 list) / tiers (sniper-r9 dict) / lods (canonical dict or list)
        tier_name_map = {"near": 0, "lod0": 0, "mid": 1, "lod1": 1, "compact": 1, "crowd": 2, "lod2": 2, "far": 3, "lod3": 3}
        if isinstance(geo_sec.get("lod_proposals"), list):
            for idx, item in enumerate(geo_sec["lod_proposals"]):
                if not isinstance(item, dict):
                    errors.append(f"{source_name}: geometry.lod_proposals[{idx}] must be an object")
                    continue
                t_idx = item.get("tier")
                if not _is_int(t_idx):
                    role_w = str(item.get("role", "")).strip().lower().split(" ")[0]
                    t_idx = tier_name_map.get(role_w, idx)
                _parse_lod_entry(int(t_idx), item, f"{source_name}: geometry.lod_proposals[{idx}]")
        elif isinstance(geo_sec.get("lods"), dict):
            for tname, tdict in geo_sec["lods"].items():
                if not isinstance(tdict, dict):
                    errors.append(f"{source_name}: geometry.lods.{tname} must be an object")
                    continue
                t_idx = tier_name_map.get(str(tname).strip().lower())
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
                if isinstance(tdict, dict):
                    t_idx = tier_name_map.get(str(tname).strip().lower())
                    if t_idx is not None:
                        _parse_lod_entry(t_idx, tdict, f"{source_name}: geometry.tiers.{tname}")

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
    )
    return asset, materials_out, emitters_out, attachments_out, uv_rects


def compile_bundle(items: Sequence[Tuple[str, Dict[str, Any]]]) -> CompiledBundle:
    """Compile a sequence of (source_name, parsed_dict) into a deterministic CompiledBundle."""
    bundle = CompiledBundle()
    compiled_entries = []
    for src_name, data in items:
        compiled_entries.append(compile_handoff_dict(data, source_name=src_name, asset_index=0))

    # Deterministic ordering by folded tag_path then asset_id
    compiled_entries.sort(key=lambda e: (e[0].tag_path, e[0].asset_id))

    for aidx, (asset, mats, emits, atts, uvs) in enumerate(compiled_entries):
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

        bundle.assets.append(asset)

    return bundle


# ---------- Binary (.h1h) Serialization & Inspection ----------


def serialize_h1h(bundle: CompiledBundle) -> bytes:
    asset_bytes = b"".join(a.pack() for a in bundle.assets)
    mat_bytes = b"".join(m.pack() for m in bundle.materials)
    emit_bytes = b"".join(e.pack() for e in bundle.emitters)
    att_bytes = b"".join(a.pack() for a in bundle.attachments)
    uv_bytes = b"".join(u.pack() for u in bundle.uv_rects)

    header_size = struct.calcsize(FILE_HEADER_FMT)
    asset_off = header_size
    mat_off = asset_off + len(asset_bytes)
    emit_off = mat_off + len(mat_bytes)
    att_off = emit_off + len(emit_bytes)
    uv_off = att_off + len(att_bytes)
    payload = asset_bytes + mat_bytes + emit_bytes + att_bytes + uv_bytes
    total_bytes = header_size + len(payload)
    crc = zlib.crc32(payload) & 0xFFFFFFFF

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
    )
    return header + payload


def _c_str(raw: bytes) -> str:
    return raw.split(b"\x00", 1)[0].decode("utf-8", errors="replace")


def dump_h1h(blob: bytes) -> str:
    header_size = struct.calcsize(FILE_HEADER_FMT)
    if len(blob) < header_size:
        raise ValueError(f"truncated .h1h file ({len(blob)} < {header_size} bytes)")
    fields = struct.unpack_from(FILE_HEADER_FMT, blob, 0)
    (
        magic, version, hdr_bytes, total_bytes, flags,
        acnt, mcnt, ecnt, attcnt, uvcnt,
        aoff, moff, eoff, attoff, uvoff,
        crc_stored,
    ) = fields
    if magic != MAGIC:
        raise ValueError(f"bad .h1h magic: {magic!r}")
    if version != FORMAT_VERSION:
        raise ValueError(f"unsupported .h1h version: {version}")
    if hdr_bytes != header_size or total_bytes != len(blob):
        raise ValueError(f"size mismatch: header={hdr_bytes}, total={total_bytes}, actual={len(blob)}")
    crc_actual = zlib.crc32(blob[header_size:]) & 0xFFFFFFFF
    if crc_actual != crc_stored:
        raise ValueError(f"CRC-32 mismatch: stored=0x{crc_stored:08x}, actual=0x{crc_actual:08x}")

    lines = [
        f"H1HM v{version} ({total_bytes} bytes, CRC32=0x{crc_stored:08x})",
        f"  counts: assets={acnt}, materials={mcnt}, emitters={ecnt}, attachments={attcnt}, uv_rects={uvcnt}",
    ]
    asset_sz = 960
    for i in range(acnt):
        off = aoff + i * asset_sz
        head = struct.unpack_from(ASSET_HEAD_FMT, blob, off)
        aid = _c_str(head[0])
        tpath = _c_str(head[1])
        sprefix = _c_str(head[2])
        rev = _c_str(head[5])
        cat, rkind, aflags, gates, sfam = head[6:11]
        bake_f = struct.unpack_from(BAKE_SPEC_FMT, blob, off + 512)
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
                    f"    LOD{ti} ({tier_name}): flags=0x{lf[0]:x} target_tris={lf[1]} stock_min={lf[3]} "
                    f"pn=({lf[4]},{lf[5]}) err={lf[6]:.6f} min_area={lf[7]:.4f}"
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


def emit_c_header(bundle: CompiledBundle) -> str:
    lines: List[str] = [
        "/* AUTO-GENERATED by tools/compile_handoff.py -- DO NOT EDIT BY HAND. */",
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
        f"#define RT_HANDOFF_BUILTIN_ASSET_COUNT      {len(bundle.assets)}u",
        f"#define RT_HANDOFF_BUILTIN_MATERIAL_COUNT   {len(bundle.materials)}u",
        f"#define RT_HANDOFF_BUILTIN_EMITTER_COUNT    {len(bundle.emitters)}u",
        f"#define RT_HANDOFF_BUILTIN_ATTACHMENT_COUNT {len(bundle.attachments)}u",
        f"#define RT_HANDOFF_BUILTIN_UV_RECT_COUNT    {len(bundle.uv_rects)}u",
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
            lines.append(
                f"\t\t\t{{ 0x{t.flags:08x}u, {t.target_tris}u, {t.target_verts}u, {t.stock_min_tris}u, "
                f"{t.pn_subdiv_mode}u, {t.pn_max_tris}u, {_c_float(t.max_error_wu)}, {_c_float(t.min_area_ratio)}, "
                f"{_c_float(t.crease_angle_deg)}, {_c_float(t.param_waist)}, {_c_float(t.param_collar)}, "
                f"{_c_float(t.param_joint)}, {_c_float(t.param_crown)}, {_c_float(t.param_intakes)}, "
                f"{{ 0u, 0u }}, {_c_bytes(t.source_uv_sha256)} }},"
            )
        lines.append("\t\t}")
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
    return "\n".join(lines)


# ---------- Built-in Approved Assets (Chief R15 + 7 Wave 17D Actors/Vehicles) ----------


def builtin_handoff_specs() -> List[Tuple[str, Dict[str, Any]]]:
    """Declarative handoff specs for Chief R15 and all 7 Wave 17D migrated actors/vehicles."""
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

    return [
        ("builtin:chief-r15", {
            "manifest": {
                "slug": "chief-r15",
                "asset": "characters/cyborg/cyborg",
                "revision": "R15",
                "category": "actor",
                "recipe_kind": "chief_r15",
                "campaign_only": True,
                "requires_skinned": True,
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
            "uv": {
                "atlas_px": [512, 512],
                "retail_uv_scale": [1.0, 1.0],
                "gutter_band_count": 20,
            },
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
                "lod_proposals": [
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
                ],
            },
            "dynamic_emitters": [],
        }),
        ("builtin:marine-armored-r6", {
            "manifest": {
                "slug": "marine-armored-r6",
                "asset": "characters/marine_armored/marine_armored",
                "revision": "R6",
                "category": "actor",
                "recipe_kind": "marine_armored",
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
        # ---------- Wave 21B: First-Person Viewmodels (Covenant PN, UNSC Bevel+Profiles, Cyborg Hands) ----------
        ("builtin:fp-sniper-r1", {
            "manifest": {
                "slug": "fp-sniper-r1",
                "asset": "weapons/sniper rifle/fp/fp",
                "revision": "R1",
                "category": "weapon",
                "recipe_kind": "fp_sniper",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "weapons/sniper rifle/shaders/",
                "env_toggle": "HALO_FP_BEVEL",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["hard-surface convex edge beveling on receiver, barrel, and scope"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 11492, "stock_min_tris": 1500, "pn_subdiv_mode": 0, "pn_max_tris": 11000},
                    "mid": {"enabled": True, "target_tris": 8748, "stock_min_tris": 80, "pn_subdiv_mode": 0, "pn_max_tris": 11000},
                    "crowd": {"enabled": True, "target_tris": 2236, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 11000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:fp-plasma-rifle-r1", {
            "manifest": {
                "slug": "fp-plasma-rifle-r1",
                "asset": "weapons/plasma rifle/fp/fp",
                "revision": "R1",
                "category": "weapon",
                "recipe_kind": "fp_plasma_rifle",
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
        ("builtin:fp-pistol-r5", {
            "manifest": {
                "slug": "fp-pistol-r5",
                "asset": "weapons/pistol/fp/fp",
                "revision": "R5",
                "category": "weapon",
                "recipe_kind": "fp_pistol",
                "campaign_only": False,
                "requires_skinned": False,
                "fallback_crowd": True,
                "shader_prefix": "weapons/pistol/fp/shaders/",
                "env_toggle": "HALO_FP_BEVEL",
                "gates": {"materials": True, "geometry_refinement": True, "lod_tiers": True},
            },
            "uv": {"atlas_px": [512, 512]},
            "materials": {"zones": {}},
            "geometry": {
                "essential": ["hard-surface convex edge beveling plus FP32 rest-space front slide crown and rear graphite arch normal profiles"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 14978, "stock_min_tris": 700, "pn_subdiv_mode": 0, "pn_max_tris": 11000},
                    "mid": {"enabled": True, "target_tris": 5851, "stock_min_tris": 100, "pn_subdiv_mode": 0, "pn_max_tris": 11000},
                    "crowd": {"enabled": True, "target_tris": 1558, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 11000},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:fp-shotgun-r5", {
            "manifest": {
                "slug": "fp-shotgun-r5",
                "asset": "weapons/shotgun/fp/fp",
                "revision": "R5",
                "category": "weapon",
                "recipe_kind": "fp_shotgun",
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
        # ---------- Wave 22A: Declarative Generic Mesh Operators (Retiring remaining model_tessellate.c) ----------
        ("builtin:vehicle-ghost-r7", {
            "manifest": {
                "slug": "vehicle-ghost-r7",
                "asset": "vehicles/ghost/ghost",
                "revision": "R7",
                "category": "vehicle",
                "recipe_kind": "generic_pn",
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
                "essential": ["crease-preserving FP32 PN subdivision on Type-32 RAV Ghost chassis and side hubs"],
                "lods": {
                    "near": {"enabled": True, "target_tris": 12000, "stock_min_tris": 1200, "pn_subdiv_mode": 2, "pn_max_tris": 14000, "crease_angle_deg": 42.0},
                    "mid": {"enabled": True, "target_tris": 6000, "stock_min_tris": 400, "pn_subdiv_mode": 1, "pn_max_tris": 8000, "crease_angle_deg": 42.0},
                    "crowd": {"enabled": True, "target_tris": 2000, "stock_min_tris": 0, "pn_subdiv_mode": 0, "pn_max_tris": 4000, "crease_angle_deg": 42.0},
                    "far": {"enabled": False, "test_only": True, "target_tris": 0, "stock_min_tris": 0},
                },
            },
            "dynamic_emitters": [],
        }),
        ("builtin:vehicle-banshee-r3", {
            "manifest": {
                "slug": "vehicle-banshee-r3",
                "asset": "vehicles/banshee/banshee",
                "revision": "R3",
                "category": "vehicle",
                "recipe_kind": "generic_pn",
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

    items: List[Tuple[str, Dict[str, Any]]] = []
    for raw_path in args.inputs:
        p = Path(raw_path)
        try:
            parsed = json.loads(p.read_text(encoding="utf-8"))
        except Exception as exc:
            print(f"error reading {p}: {exc}", file=sys.stderr)
            return 1
        items.append((str(p), parsed))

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
            f"{len(bundle.uv_rects)} UV rect(s)"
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
