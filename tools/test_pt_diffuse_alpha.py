#!/usr/bin/env python3
"""Unit tests for the LT2_IMAGE_FULL_DIFFUSE_ALBEDO.a encoding contract.

Verifies:
1. vkstream_material_diffuse_format() in xgpu_vulkan_stream_pt.c NEVER selects
   XGPU_VULKAN_FORMAT_RGB10A2 (2-bit alpha {0, 1/3, 2/3, 1}) and selects
   XGPU_VULKAN_FORMAT_RGBA8 (4 B/px, 8-bit alpha) or XGPU_VULKAN_FORMAT_RGBA16F.
2. Mathematical proof of why RGB10A2 is incompatible with the multi-class
   diffuse_a contract: 0.75 quantizes to 2/3 (0.6667) into the skin band, and
   1/3 (0.3333) is < 0.5 and collides with the sky/empty threshold across 14 shaders.
3. Exact quantization round-trip under RGBA8 (round(a * 255) / 255) and RGBA16F
   (IEEE-754 binary16) for ALL surface classes:
   - Sky / unwritten (a = 0.0)
   - Ordinary non-skin, non-emissive matte/glossy (a = 0.75) -> skin_mask == 0.0 EXACT
   - Human skin SSS (aux_weight in (0.001..1.0]) -> strictly > 0.001, monotonic, 1.0 at max
   - Foliage thin-sheet (foliage_trans in [0.0..0.50]) -> skin_mask == 0.0, species round-trip
   - Emissive (has_em = True, a = 1.0) -> > 0.875 and >= 0.9, skin_mask == 0.0 EXACT
4. Exhaustive 256-level RGBA8 byte audit (sky, skin, 2-LSB guard band, ordinary, emissive).
5. Source-code parity against pt_eval_surface.glsl, lt2_pt_skin_sss.glsl,
   lt2_clutter_draw.frag, lt2_pt_wf_layout.glsl, material_draw.frag,
   lt2_pbr_blood.comp, lt2_pt_wf_compose_rr.comp, lt2_pt_reblur_atrous.comp,
   and compose_pt.frag.

Runnable both with pytest (`python3 -m pytest -q tools/test_pt_diffuse_alpha.py`)
and standalone (`python3 tools/test_pt_diffuse_alpha.py`).
"""

from __future__ import annotations

import math
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]
VULKAN_DIR = ROOT / "port/linux/vulkan"
LT_DIR = VULKAN_DIR / "lt"

STREAM_PT_C = VULKAN_DIR / "xgpu_vulkan_stream_pt.c"
EVAL_SURFACE_GLSL = LT_DIR / "pt_eval_surface.glsl"
SKIN_SSS_GLSL = LT_DIR / "lt2_pt_skin_sss.glsl"
CLUTTER_FRAG = LT_DIR / "lt2_clutter_draw.frag"
WF_LAYOUT_GLSL = LT_DIR / "lt2_pt_wf_layout.glsl"
MATERIAL_FRAG = LT_DIR / "material_draw.frag"
BLOOD_COMP = LT_DIR / "lt2_pbr_blood.comp"
COMPOSE_RR_COMP = LT_DIR / "lt2_pt_wf_compose_rr.comp"
ATROUS_COMP = LT_DIR / "lt2_pt_reblur_atrous.comp"
COMPOSE_PT_FRAG = LT_DIR / "compose_pt.frag"


def _clamp(x: float, lo: float, hi: float) -> float:
    return lo if x < lo else (hi if x > hi else x)


def _round_half_even_or_nearest(x: float) -> int:
    # Matches GLSL/Vulkan UNORM conversion round(clamp(x, 0, 1) * N)
    return int(math.floor(x + 0.5))


def quantize_rgb10a2(a: float) -> float:
    return _round_half_even_or_nearest(_clamp(a, 0.0, 1.0) * 3.0) / 3.0


def quantize_rgba8(a: float) -> float:
    return _round_half_even_or_nearest(_clamp(a, 0.0, 1.0) * 255.0) / 255.0


def quantize_rgba16f(a: float) -> float:
    return struct.unpack("<e", struct.pack("<e", a))[0]


def encode_diffuse_a(has_em: bool, foliage: bool, aux_weight: float) -> float:
    """Exact mirror of primary_pt_native_store() in port/linux/vulkan/lt/pt_eval_surface.glsl."""
    if has_em:
        return 1.0
    if foliage:
        return _clamp(0.75 - 0.48 * _clamp(aux_weight, 0.0, 0.50), 0.51, 0.75)
    if aux_weight > 0.001:
        return _clamp(
            (189.0 - 59.0 * _clamp(aux_weight, 0.0, 1.0)) * (1.0 / 255.0),
            130.0 / 255.0,
            188.0 / 255.0,
        )
    return 0.75


def decode_skin_mask(albedo_a: float, foliage: bool) -> float:
    """Exact mirror of sss_decode_skin_mask() in port/linux/vulkan/lt/lt2_pt_skin_sss.glsl."""
    if foliage or albedo_a < 0.5 or albedo_a > 0.745:
        return 0.0
    return _clamp(((189.0 / 255.0) - albedo_a) * (255.0 / 59.0), 0.0, 1.0)


def decode_foliage_trans(albedo_a: float) -> float:
    """Exact mirror of wf_decode_foliage_trans() in port/linux/vulkan/lt/lt2_pt_wf_layout.glsl."""
    if 0.5 <= albedo_a <= 0.875:
        if albedo_a >= 0.748:
            return 0.16
        return _clamp((0.75 - albedo_a) / 0.48, 0.0, 0.50)
    return 0.16


def is_sky(albedo_a: float) -> bool:
    return albedo_a < 0.5


def is_emissive(albedo_a: float) -> bool:
    return albedo_a > 0.875


def is_emissive_compose_pt(albedo_a: float) -> bool:
    return albedo_a >= 0.9


def _extract_c_function(text: str, name: str) -> str:
    m = re.search(rf"uint8_t\s+{re.escape(name)}\s*\([^)]*\)\s*\{{(.*?)\n\}}", text, re.DOTALL)
    assert m is not None, f"could not locate {name}() in {STREAM_PT_C}"
    return m.group(1)


def test_diffuse_format_never_selects_rgb10a2() -> None:
    src = STREAM_PT_C.read_text(encoding="utf-8")
    body = _extract_c_function(src, "vkstream_material_diffuse_format")
    assert "XGPU_VULKAN_FORMAT_RGB10A2" not in body, (
        "vkstream_material_diffuse_format() must NEVER select RGB10A2 (2-bit alpha "
        "quantizes ordinary 0.75 -> 2/3 = 0.6667 and destroys skin_sss & foliage_trans)"
    )
    assert "rgb10a2_material" not in body, (
        "vkstream_material_diffuse_format() must not branch on rgb10a2_material"
    )
    assert "XGPU_VULKAN_FORMAT_RGBA8" in body, (
        "vkstream_material_diffuse_format() must select RGBA8 (4 B/px, zero bandwidth regression)"
    )
    assert "XGPU_VULKAN_FORMAT_RGBA16F" in body, (
        "vkstream_material_diffuse_format() must retain RGBA16F for check/fallback"
    )


def test_rgb10a2_quantization_impossibility_proof() -> None:
    """Explicitly documents the Wave 43C/45C forensic proof for RGB10A2's 2-bit alpha."""
    levels = [quantize_rgb10a2(v) for v in (0.0, 1.0 / 3.0, 2.0 / 3.0, 1.0)]
    assert levels == [0.0, 1.0 / 3.0, 2.0 / 3.0, 1.0]

    # 1. Ordinary 0.75 quantizes to 2/3 = 0.6667 -> falls inside skin band [0.5, 0.745]!
    q_ord = quantize_rgb10a2(0.75)
    assert abs(q_ord - 2.0 / 3.0) < 1e-6
    assert not is_sky(q_ord)
    assert not is_emissive(q_ord)
    assert decode_skin_mask(q_ord, foliage=False) > 0.30, (
        "RGB10A2 quantizes ordinary 0.75 to 2/3 which falsely triggers skin SSS"
    )

    # 2. The only other non-sky/non-emissive level (1/3 = 0.3333) is < 0.5 -> treated as SKY!
    assert is_sky(1.0 / 3.0), "1/3 < 0.5 collides with the 14-shader sky threshold"

    # 3. Only ONE RGB10A2 level (2/3) lies in [0.5, 0.875] -> impossible to encode >1 class.
    non_em_surface_levels = [lvl for lvl in levels if not is_sky(lvl) and not is_emissive(lvl)]
    assert len(non_em_surface_levels) == 1 and abs(non_em_surface_levels[0] - 2.0 / 3.0) < 1e-6


def test_roundtrip_all_surface_classes_rgba8_and_rgba16f() -> None:
    for fmt_name, quantize in (("RGBA8", quantize_rgba8), ("RGBA16F", quantize_rgba16f)):
        # 1. Sky / unwritten (cleared to 0.0)
        a_sky = quantize(0.0)
        assert is_sky(a_sky), f"{fmt_name}: sky must satisfy a < 0.5 (got {a_sky})"
        assert not is_emissive(a_sky), f"{fmt_name}: sky must not be emissive"
        assert not is_emissive_compose_pt(a_sky), f"{fmt_name}: sky must not be compose_pt emissive"
        assert decode_skin_mask(a_sky, foliage=False) == 0.0, f"{fmt_name}: sky skin_mask != 0.0"
        assert decode_skin_mask(a_sky, foliage=True) == 0.0, f"{fmt_name}: sky foliage skin_mask != 0.0"

        # 2. Ordinary non-skin, non-emissive matte/glossy (pt_eval_surface, material_draw, clutter)
        a_ord = quantize(encode_diffuse_a(has_em=False, foliage=False, aux_weight=0.0))
        assert not is_sky(a_ord), f"{fmt_name}: ordinary must satisfy a >= 0.5 (got {a_ord})"
        assert not is_emissive(a_ord), f"{fmt_name}: ordinary must not be emissive"
        assert not is_emissive_compose_pt(a_ord), f"{fmt_name}: ordinary must not be compose_pt emissive"
        assert decode_skin_mask(a_ord, foliage=False) == 0.0, (
            f"{fmt_name}: ordinary non-skin surface MUST decode skin_mask == 0.0 EXACT (got {a_ord})"
        )
        # Sub-threshold aux_weight <= 0.001 must also encode as ordinary 0.75 -> exact 0.0
        for tiny_w in (0.0, 0.0005, 0.001):
            a_tiny = quantize(encode_diffuse_a(has_em=False, foliage=False, aux_weight=tiny_w))
            assert decode_skin_mask(a_tiny, foliage=False) == 0.0, (
                f"{fmt_name}: aux_weight={tiny_w} must decode exact 0.0"
            )

        # 3. Human Skin SSS (continuous aux_weight in (0.001..1.0])
        prev_dec = 0.0
        for step in range(2, 1001):
            w = step / 1000.0
            a_skin = quantize(encode_diffuse_a(has_em=False, foliage=False, aux_weight=w))
            assert not is_sky(a_skin), f"{fmt_name}: skin w={w} fell below 0.5 ({a_skin})"
            assert not is_emissive(a_skin), f"{fmt_name}: skin w={w} falsely emissive ({a_skin})"
            assert not is_emissive_compose_pt(a_skin), f"{fmt_name}: skin w={w} falsely compose_pt emissive"
            dec = decode_skin_mask(a_skin, foliage=False)
            assert dec > 0.001, f"{fmt_name}: skin w={w} dropped below 0.001 threshold (dec={dec})"
            assert dec >= prev_dec - 1e-6, (
                f"{fmt_name}: skin decode non-monotonic at w={w}: {dec} < {prev_dec}"
            )
            # Max quantization error: 1/59 = 0.01695 (from 59-level RGBA8 encoding + 188/255 ceiling clamp)
            assert abs(dec - w) <= 0.0175, (
                f"{fmt_name}: skin round-trip error too large at w={w}: dec={dec}"
            )
            prev_dec = dec

        # Full skin (w = 1.0) must round-trip to EXACT 1.0 under BOTH RGBA8 and RGBA16F
        a_full_skin = quantize(encode_diffuse_a(has_em=False, foliage=False, aux_weight=1.0))
        assert decode_skin_mask(a_full_skin, foliage=False) == 1.0, (
            f"{fmt_name}: full skin w=1.0 must decode to exact 1.0"
        )

        # 4. Foliage thin-sheet (Wave 12A Astra §3 species: pine 0.06, palm 0.12, shrub 0.16, grass 0.24, max 0.50)
        for species, trans in (
            ("pine_needles", 0.06),
            ("palm_fronds", 0.12),
            ("shrubs_ferns", 0.16),
            ("grass_blades", 0.24),
            ("thin_leaf_max", 0.50),
        ):
            a_fol = quantize(encode_diffuse_a(has_em=False, foliage=True, aux_weight=trans))
            assert not is_sky(a_fol), f"{fmt_name}: foliage {species} fell below 0.5 ({a_fol})"
            assert not is_emissive(a_fol), f"{fmt_name}: foliage {species} falsely emissive"
            assert decode_skin_mask(a_fol, foliage=True) == 0.0, (
                f"{fmt_name}: foliage {species} must decode skin_mask == 0.0"
            )
            dec_t = decode_foliage_trans(a_fol)
            tol = 0.005 if fmt_name == "RGBA8" else 0.001
            assert abs(dec_t - trans) <= tol, (
                f"{fmt_name}: foliage {species} trans={trans} round-tripped to {dec_t} (tol={tol})"
            )

        # Legacy 0.75 fallback on foliage returns 0.16
        assert decode_foliage_trans(quantize(0.75)) == 0.16, (
            f"{fmt_name}: legacy 0.75 foliage fallback must decode 0.16"
        )

        # 5. Emissive surfaces (has_em = True, regardless of foliage or aux_weight)
        for fol in (False, True):
            for aux in (0.0, 0.24, 1.0):
                a_em = quantize(encode_diffuse_a(has_em=True, foliage=fol, aux_weight=aux))
                assert not is_sky(a_em), f"{fmt_name}: emissive fell below 0.5"
                assert is_emissive(a_em), f"{fmt_name}: emissive failed > 0.875"
                assert is_emissive_compose_pt(a_em), f"{fmt_name}: emissive failed >= 0.9"
                assert decode_skin_mask(a_em, foliage=fol) == 0.0, (
                    f"{fmt_name}: emissive must decode skin_mask == 0.0"
                )


def test_exhaustive_rgba8_byte_partition() -> None:
    """Verify all 256 RGBA8 alpha byte values have clean guard bands and zero overlap."""
    for b in range(256):
        a = b / 255.0
        if b <= 127:
            assert is_sky(a), f"byte {b} ({a:.6f}) must be sky (< 0.5)"
            assert decode_skin_mask(a, False) == 0.0
            assert not is_emissive(a)
        elif b <= 188:
            assert not is_sky(a)
            assert not is_emissive(a)
            assert decode_skin_mask(a, False) > 0.001, f"byte {b} must decode positive skin mask"
            assert decode_skin_mask(a, True) == 0.0, f"byte {b} with foliage=True must decode 0.0"
        elif b in (189, 190):
            # 2-LSB guard band strictly between max skin byte (188) and ordinary byte (191)
            assert not is_sky(a)
            assert not is_emissive(a)
            assert decode_skin_mask(a, False) == 0.0, f"guard byte {b} must decode 0.0"
        elif b == 191:
            # Ordinary surface: round(0.75 * 255) == 191
            assert _round_half_even_or_nearest(0.75 * 255.0) == 191
            assert not is_sky(a)
            assert not is_emissive(a)
            assert decode_skin_mask(a, False) == 0.0
            assert decode_foliage_trans(a) == 0.16
        elif b <= 223:
            assert not is_sky(a)
            assert not is_emissive(a)
            assert decode_skin_mask(a, False) == 0.0
        else:
            assert not is_sky(a)
            assert is_emissive(a)
            assert decode_skin_mask(a, False) == 0.0


def test_glsl_source_contract_parity() -> None:
    """Ensure the production shaders match the exact constants verified above."""
    eval_src = EVAL_SURFACE_GLSL.read_text(encoding="utf-8")
    assert "189.0 - 59.0 * clamp(aux_weight, 0.0, 1.0)" in eval_src
    assert "130.0 / 255.0, 188.0 / 255.0" in eval_src
    assert ": 0.75;" in eval_src
    assert "diffuse_a = 1.0;" in eval_src
    assert "clamp(0.75 - 0.48 * clamp(aux_weight, 0.0, 0.50), 0.51, 0.75)" in eval_src

    sss_src = SKIN_SSS_GLSL.read_text(encoding="utf-8")
    assert "if (foliage || albedo.a < 0.5 || albedo.a > 0.745)" in sss_src
    assert "clamp(((189.0 / 255.0) - albedo.a) * (255.0 / 59.0), 0.0, 1.0)" in sss_src

    clutter_src = CLUTTER_FRAG.read_text(encoding="utf-8")
    assert "clamp(0.75 - 0.48 * clamp(foliage_trans, 0.0, 0.50), 0.51, 0.75)" in clutter_src
    assert ": 0.75;" in clutter_src

    wf_layout_src = WF_LAYOUT_GLSL.read_text(encoding="utf-8")
    assert "if (alb_a >= 0.748)" in wf_layout_src
    assert "clamp((0.75 - alb_a) / 0.48, 0.0, 0.50)" in wf_layout_src

    material_src = MATERIAL_FRAG.read_text(encoding="utf-8")
    assert "any(greaterThan(m.emission, vec3(0.0))) ? 1.0 : 0.75" in material_src

    # Verify key consumers keep consistent sky (< 0.5) & emissive (> 0.875 / >= 0.9) thresholds
    blood_src = BLOOD_COMP.read_text(encoding="utf-8")
    assert "alb.a < 0.5" in blood_src
    assert "alb.a > 0.875" in blood_src
    assert "wrote_em ? 1.0 : alb.a" in blood_src

    compose_rr_src = COMPOSE_RR_COMP.read_text(encoding="utf-8")
    assert "albedo.a < 0.5" in compose_rr_src
    assert "albedo.a > 0.875" in compose_rr_src

    atrous_src = ATROUS_COMP.read_text(encoding="utf-8")
    assert "albedo.a < 0.5" in atrous_src
    assert "albedo.a > 0.875" in atrous_src

    compose_pt_src = COMPOSE_PT_FRAG.read_text(encoding="utf-8")
    assert "albedo.a < 0.5" in compose_pt_src
    assert "albedo.a >= 0.9" in compose_pt_src


def main() -> int:
    tests = [
        test_diffuse_format_never_selects_rgb10a2,
        test_rgb10a2_quantization_impossibility_proof,
        test_roundtrip_all_surface_classes_rgba8_and_rgba16f,
        test_exhaustive_rgba8_byte_partition,
        test_glsl_source_contract_parity,
    ]
    for fn in tests:
        fn()
        print(f"PASS {fn.__name__}")
    print(f"{len(tests)} passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
