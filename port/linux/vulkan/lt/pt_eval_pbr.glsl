// PT_EVAL_PBR.GLSL
//
// Single canonical GPU PBR material evaluator shared across ALL 6 shading entry points
// (Mode 0 raster material_draw.frag, Mode 1/2 VisBuf pt_eval_surface.glsl / lt2_pt_primary_shade.comp,
// Wavefront secondary lt2_pt_wf_shade_bsp.comp & lt2_pt_wf_shade_model.comp, and Hardware SER
// lt2_pt_ser_bsp.rchit & lt2_pt_ser_model.rchit) plus trace early-out (lt2_pt_wf_trace.comp).
//
// Consumes the locked 128-byte (2x 64B cache line) struct xgpu_pbr_material ABI from
// xgpu_pbr_material_abi.h through the caller-provided word accessor macro:
//   PBR_MAT_WORD(mat_id, w)
// Defaults to lt2_buffers[LT2_BUFFER_PBR_MATERIALS].words[((mat_id) << 5u) + (w)] whenever
// lt2_common.glsl is already included.
//
// Optional compile-time specialization defines (before #include "pt_eval_pbr.glsl"):
//   PBR_EVAL_HEADER_ONLY   : ABI constants + hot/cold unpackers only (e.g. lt2_pt_wf_trace.comp)
//   PBR_EVAL_BSP_ONLY      : clutter + senv + terrain/cliff only (no scenery_dispatch / relief)
//   PBR_EVAL_MODEL_ONLY    : clutter + soso/senv_on_model + scenery_dispatch (no senv / terrain_pbr)
//   PBR_EVAL_NO_CLUTTER    : omit PBR_DOMAIN_CLUTTER (primary specialists where clutter is routed to fast)
//   PBR_EVAL_NO_TERRAIN    : omit terrain_pbr.glsl
//   PBR_EVAL_NO_ARCH       : omit arch_pbr.glsl
//   PBR_EVAL_NO_SCENERY    : omit scenery_dispatch.glsl
//   PBR_EVAL_NO_RELIEF     : omit material_relief.glsl (secondary model shaders)
//   PBR_EVAL_NO_CHIEF      : omit MP Chief paint remap helpers (non-Chief specialists)
//   PBR_EVAL_NO_TRACK4     : omit Track 4 baked-atlas Astra families (routed to fast bucket)
//   PBR_EVAL_FAST_TIER     : slim fast-tier compute variant (skips scenery_dispatch, terrain/cliff, relief, fp_weapon)
//   SCENERY_DISPATCH_FRAGMENT : fragment shader mode (enables dFdxFine Toksvig & stage0 taps)

#ifndef PT_EVAL_PBR_GLSL
#define PT_EVAL_PBR_GLSL

#include "pt_finish.glsl"

// ---------- Canonical 128-byte (32-word) ABI mirror of xgpu_pbr_material_abi.h

#define PBR_MATERIAL_WORDS           32u
#define PBR_MATERIAL_BYTES           128u
#define PBR_MATERIALS_MAX            4096u

// header (w[0]) domains (bits 0..2)
#define PBR_DOMAIN_NONE              0u
#define PBR_DOMAIN_SENV              1u
#define PBR_DOMAIN_SOSO              2u
#define PBR_DOMAIN_SENV_ON_MODEL     3u
#define PBR_DOMAIN_SGLA              4u
#define PBR_DOMAIN_SWAT              5u
#define PBR_DOMAIN_CUTOUT            6u
#define PBR_DOMAIN_CLUTTER           7u

// header (w[0]) surface types (bits 3..5)
#define PBR_SURF_OPAQUE              0u
#define PBR_SURF_ALPHA_TEST          1u
#define PBR_SURF_FOLIAGE_THIN        2u
#define PBR_SURF_MIRROR              3u
#define PBR_SURF_GLASS_DIELECTRIC    4u
#define PBR_SURF_WATER               5u
#define PBR_SURF_EMISSIVE_LAMP       6u

// header (w[0]) bit shifts & masks
#define PBR_HDR_DOMAIN_SHIFT         0u
#define PBR_HDR_DOMAIN_MASK          0x7u
#define PBR_HDR_SURF_SHIFT           3u
#define PBR_HDR_SURF_MASK            0x7u
#define PBR_HDR_SUBTYPE_SHIFT        6u
#define PBR_HDR_SUBTYPE_MASK         0x3u
#define PBR_HDR_ASTRA_FAM_SHIFT      8u
#define PBR_HDR_ASTRA_FAM_MASK       0xFFu
#define PBR_HDR_ASTRA_PROF_SHIFT     16u
#define PBR_HDR_ASTRA_PROF_MASK      0xFFu
#define PBR_HDR_COMBINER_SHIFT       24u
#define PBR_HDR_COMBINER_MASK        0x3Fu
#define PBR_HDR_TRANS_MODE_SHIFT     30u
#define PBR_HDR_TRANS_MODE_MASK      0x3u

// flags (w[1]) explicit semantic & presence bits
#define PBR_MAT_VALID                (1u << 0u)
#define PBR_MAT_TWO_SIDED            (1u << 1u)
#define PBR_MAT_ALPHA_TESTED         (1u << 2u)
#define PBR_MAT_FOLIAGE              (1u << 3u)
#define PBR_MAT_INSTANCE_TINT        (1u << 4u)
#define PBR_MAT_HAS_ALBEDO_MAP       (1u << 5u)
#define PBR_MAT_HAS_DETAIL_MAP       (1u << 6u)
#define PBR_MAT_HAS_DETAIL2_MAP      (1u << 7u)
#define PBR_MAT_HAS_MICRO_MAP        (1u << 8u)
#define PBR_MAT_HAS_NORMAL_MAP       (1u << 9u)
#define PBR_MAT_NORMAL_IS_DX_TANGENT (1u << 10u)
#define PBR_MAT_BUMP_IS_SPEC_MASK    (1u << 11u)
#define PBR_MAT_HAS_ORM_MAP          (1u << 12u)
#define PBR_MAT_ORM_IS_SYNTH         (1u << 13u)
#define PBR_MAT_HAS_MULTI_MAP        (1u << 14u)
#define PBR_MAT_HAS_ILLUM_MAP        (1u << 15u)
#define PBR_MAT_ILLUM_UNFILTERED     (1u << 16u)
#define PBR_MAT_ILLUM_ANIMATED       (1u << 17u)
#define PBR_MAT_HAS_SPECULAR         (1u << 18u)
#define PBR_MAT_IS_CONDUCTOR         (1u << 19u)
#define PBR_MAT_IS_DYNAMIC_MIRROR    (1u << 20u)
#define PBR_MAT_HAS_CURATED_ROUGH    (1u << 21u)
#define PBR_MAT_HAS_CURATED_REFL     (1u << 22u)
#define PBR_MAT_HAS_SPEC_TINT        (1u << 23u)
#define PBR_MAT_HAS_CUBE_TINT        (1u << 24u)
#define PBR_MAT_HAS_RELIEF           (1u << 25u)
#define PBR_MAT_RUBBER_METAL         (1u << 26u)
#define PBR_MAT_HAS_RADIOSITY_EMIT   (1u << 27u)
#define PBR_MAT_CAN_SHARC_CACHE      (1u << 28u)
#define PBR_MAT_ALLOW_MICRO_ROCK     (1u << 29u)
#define PBR_MAT_PT_TAG_POWER         (1u << 30u)
#define PBR_MAT_HAS_TEX_ANIM         (1u << 31u)

// channel_flags packed in w[27] bits 24..31 (unused alpha byte of plasma_on_rgba8)
#define PBR_CHAN_IGNORE_BASE_A_SPEC  (1u << 0u)
#define PBR_CHAN_IGNORE_BUMP_A_SPEC  (1u << 1u)
#define PBR_CHAN_IGNORE_MULTI_R_SPEC (1u << 2u)
#define PBR_CHAN_HAS_COAT            (1u << 3u)
#define PBR_CHAN_SYNTH_ALBEDO        (1u << 4u)
#define PBR_CHAN_RECONSTRUCT_SPEC    (1u << 5u)

#define PBR_CONDUCTOR_THRESHOLD      0.2

#ifndef PBR_MAT_WORD
#ifdef LT2_COMMON_GLSL
#define PBR_MAT_WORD(mat_id, w) (lt2_buffers[LT2_BUFFER_PBR_MATERIALS].words[((mat_id) << 5u) + (w)])
#else
#error "Define PBR_MAT_WORD(mat_id, w) before including pt_eval_pbr.glsl (or include lt2_common.glsl first)"
#endif
#endif

// ---------- Hot (Cache Line 0: w[0..15]) & Cold (Cache Line 1: w[16..31]) Unpackers

struct PbrMatHot
{
    uint domain;
    uint surf;
    uint subtype;
    uint astra_fam;
    uint astra_prof;
    uint combiner;
    uint trans_mode;
    uint flags;
    uint albedo_slot;
    uint detail_slot;
    uint detail2_slot;
    uint micro_slot;
    uint normal_slot;
    uint orm_slot;
    uint multi_slot;
    uint illum_slot;
    uint cube_slot;
    uint alpha_slot;
    vec3 f0_perp;
    float base_roughness;
    vec3 f0_para;
    float cube_r;
    float curated_rough;
    float curated_refl;
    vec3 base_tint;
    float ior;
    vec4 spec_tint;
    vec4 cube_tint;
    uint finish_flags;
};

struct PbrMatCold
{
    vec2 uv_scale_0;
    vec2 uv_scale_1;
    vec2 uv_scale_2;
    vec2 uv_scale_3;
    float uv_scale_4;
    vec3 emit_rad;
    float emission_scale;
    vec3 plasma_on;
    vec3 plasma_off;
    float pom_depth;
    float relief_bump;
    float relief_ao;
    float alpha_cutoff;
    float clearcoat_or_trans;
    float bump_scale;
    uint channel_flags;
};

// 1-word header load (domain / surface / Astra family checks)
uint pbr_mat_header(uint mat_id)
{
    if (mat_id >= PBR_MATERIALS_MAX)
        return 0u;
    return PBR_MAT_WORD(mat_id, 0u);
}

// 1-word flags load (e.g. lt2_pt_wf_trace.comp PBR_MAT_CAN_SHARC_CACHE early-out)
uint pbr_mat_flags(uint mat_id)
{
    if (mat_id >= PBR_MATERIALS_MAX)
        return 0u;
    return PBR_MAT_WORD(mat_id, 1u);
}

// Unpack Cache Line 0 (bytes 0..63, words 0..15)
PbrMatHot pbr_mat_load_hot(uint mat_id)
{
    PbrMatHot h;
    if (mat_id >= PBR_MATERIALS_MAX)
    {
        h.domain = PBR_DOMAIN_NONE;
        h.surf = PBR_SURF_OPAQUE;
        h.subtype = 0u;
        h.astra_fam = 0u;
        h.astra_prof = 0u;
        h.combiner = 0u;
        h.trans_mode = 0u;
        h.flags = 0u;
        h.albedo_slot = 0u;
        h.detail_slot = 0u;
        h.detail2_slot = 0u;
        h.micro_slot = 0u;
        h.normal_slot = 0u;
        h.orm_slot = 0u;
        h.multi_slot = 0u;
        h.illum_slot = 0u;
        h.cube_slot = 0u;
        h.alpha_slot = 0u;
        h.f0_perp = vec3(0.0);
        h.base_roughness = 1.0;
        h.f0_para = vec3(0.0);
        h.cube_r = 0.0;
        h.curated_rough = -1.0;
        h.curated_refl = -1.0;
        h.base_tint = vec3(1.0);
        h.ior = 1.5;
        h.spec_tint = vec4(0.0);
        h.cube_tint = vec4(0.0);
        h.finish_flags = 0u;
        return h;
    }

    uint w0 = PBR_MAT_WORD(mat_id, 0u);
    uint w1 = PBR_MAT_WORD(mat_id, 1u);
    uint w2 = PBR_MAT_WORD(mat_id, 2u);
    uint w3 = PBR_MAT_WORD(mat_id, 3u);
    uint w4 = PBR_MAT_WORD(mat_id, 4u);
    uint w5 = PBR_MAT_WORD(mat_id, 5u);
    uint w6 = PBR_MAT_WORD(mat_id, 6u);
    vec2 fp_rg = unpackHalf2x16(PBR_MAT_WORD(mat_id, 7u));
    vec2 fp_br = unpackHalf2x16(PBR_MAT_WORD(mat_id, 8u));
    vec2 fa_rg = unpackHalf2x16(PBR_MAT_WORD(mat_id, 9u));
    vec2 fa_bc = unpackHalf2x16(PBR_MAT_WORD(mat_id, 10u));
    vec2 crr   = unpackHalf2x16(PBR_MAT_WORD(mat_id, 11u));
    vec2 bt_rg = unpackHalf2x16(PBR_MAT_WORD(mat_id, 12u));
    vec2 bt_bi = unpackHalf2x16(PBR_MAT_WORD(mat_id, 13u));

    h.domain       = (w0 >> PBR_HDR_DOMAIN_SHIFT)     & PBR_HDR_DOMAIN_MASK;
    h.surf         = (w0 >> PBR_HDR_SURF_SHIFT)       & PBR_HDR_SURF_MASK;
    h.subtype      = (w0 >> PBR_HDR_SUBTYPE_SHIFT)    & PBR_HDR_SUBTYPE_MASK;
    h.astra_fam    = (w0 >> PBR_HDR_ASTRA_FAM_SHIFT)  & PBR_HDR_ASTRA_FAM_MASK;
    h.astra_prof   = (w0 >> PBR_HDR_ASTRA_PROF_SHIFT) & PBR_HDR_ASTRA_PROF_MASK;
    h.combiner     = (w0 >> PBR_HDR_COMBINER_SHIFT)   & PBR_HDR_COMBINER_MASK;
    h.trans_mode   = (w0 >> PBR_HDR_TRANS_MODE_SHIFT) & PBR_HDR_TRANS_MODE_MASK;
    h.flags        = w1;
    h.albedo_slot  = w2 & 0xFFFFu;
    h.detail_slot  = w2 >> 16u;
    h.detail2_slot = w3 & 0xFFFFu;
    h.micro_slot   = w3 >> 16u;
    h.normal_slot  = w4 & 0xFFFFu;
    h.orm_slot     = w4 >> 16u;
    h.multi_slot   = w5 & 0xFFFFu;
    h.illum_slot   = w5 >> 16u;
    h.cube_slot    = w6 & 0xFFFFu;
    h.alpha_slot   = w6 >> 16u;
    h.f0_perp        = vec3(fp_rg, fp_br.x);
    h.base_roughness = fp_br.y;
    h.f0_para        = vec3(fa_rg, fa_bc.x);
    h.cube_r         = fa_bc.y;
    h.curated_rough  = crr.x;
    h.curated_refl   = crr.y;
    h.base_tint      = vec3(bt_rg, bt_bi.x);
    h.ior            = bt_bi.y;
    uint w14 = PBR_MAT_WORD(mat_id, 14u);
    h.spec_tint      = ((w1 & PBR_MAT_HAS_SPEC_TINT) != 0u) ? unpackUnorm4x8(w14) : vec4(0.0);
    h.finish_flags   = ((w1 & PBR_MAT_HAS_SPEC_TINT) == 0u) ? w14 : 0u;
    h.cube_tint      = unpackUnorm4x8(PBR_MAT_WORD(mat_id, 15u));
    return h;
}

// Unpack Cache Line 1 (bytes 64..127, words 16..31) — called lazily only when needed
PbrMatCold pbr_mat_load_cold(uint mat_id)
{
    PbrMatCold c;
    if (mat_id >= PBR_MATERIALS_MAX)
    {
        c.uv_scale_0 = vec2(1.0);
        c.uv_scale_1 = vec2(1.0);
        c.uv_scale_2 = vec2(1.0);
        c.uv_scale_3 = vec2(1.0);
        c.uv_scale_4 = 1.0;
        c.emit_rad = vec3(0.0);
        c.emission_scale = 1.0;
        c.plasma_on = vec3(0.0);
        c.plasma_off = vec3(0.0);
        c.pom_depth = 0.0;
        c.relief_bump = 0.0;
        c.relief_ao = 0.0;
        c.alpha_cutoff = 127.0 / 255.0;
        c.clearcoat_or_trans = 0.0;
        c.bump_scale = 1.0;
        c.channel_flags = 0u;
        return c;
    }

    c.uv_scale_0 = vec2(uintBitsToFloat(PBR_MAT_WORD(mat_id, 16u)), uintBitsToFloat(PBR_MAT_WORD(mat_id, 17u)));
    c.uv_scale_1 = vec2(uintBitsToFloat(PBR_MAT_WORD(mat_id, 18u)), uintBitsToFloat(PBR_MAT_WORD(mat_id, 19u)));
    c.uv_scale_2 = vec2(uintBitsToFloat(PBR_MAT_WORD(mat_id, 20u)), uintBitsToFloat(PBR_MAT_WORD(mat_id, 21u)));
    c.uv_scale_3 = vec2(uintBitsToFloat(PBR_MAT_WORD(mat_id, 22u)), uintBitsToFloat(PBR_MAT_WORD(mat_id, 23u)));
    c.uv_scale_4 = uintBitsToFloat(PBR_MAT_WORD(mat_id, 24u));
    vec2 er_rg = unpackHalf2x16(PBR_MAT_WORD(mat_id, 25u));
    vec2 er_bs = unpackHalf2x16(PBR_MAT_WORD(mat_id, 26u));
    vec2 rpb   = unpackHalf2x16(PBR_MAT_WORD(mat_id, 29u));
    vec2 rac   = unpackHalf2x16(PBR_MAT_WORD(mat_id, 30u));
    vec2 cbs   = unpackHalf2x16(PBR_MAT_WORD(mat_id, 31u));

    uint w27             = PBR_MAT_WORD(mat_id, 27u);
    c.emit_rad           = vec3(er_rg, er_bs.x);
    c.emission_scale     = er_bs.y;
    c.plasma_on          = unpackUnorm4x8(w27).rgb;
    c.plasma_off         = unpackUnorm4x8(PBR_MAT_WORD(mat_id, 28u)).rgb;
    c.pom_depth          = rpb.x;
    c.relief_bump        = rpb.y;
    c.relief_ao          = rac.x;
    c.alpha_cutoff       = rac.y;
    c.clearcoat_or_trans = cbs.x;
    c.bump_scale         = cbs.y;
    c.channel_flags      = w27 >> 24u;
    return c;
}

#ifndef PBR_EVAL_HEADER_ONLY

#ifndef HIT_TEXTURES
#define HIT_TEXTURES 1024u
#endif

#ifndef PT_MAT_SCENERY_FAMILY_NONE
#define PT_MAT_SCENERY_FAMILY_NONE    0u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_TERRAIN
#define PT_MAT_SCENERY_FAMILY_TERRAIN 5u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_CLIFF
#define PT_MAT_SCENERY_FAMILY_CLIFF   7u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_CHIEF
#define PT_MAT_SCENERY_FAMILY_CHIEF   24u
#endif
#ifndef PT_MAT_SCENERY_FAMILY_ARCH
#define PT_MAT_SCENERY_FAMILY_ARCH    26u
#endif
#define PT_CHIEF_PROF_ARMOR           0u
#define PT_CHIEF_PROF_VISOR           1u
#define PT_CHIEF_PROF_ARMOR_MP        2u

#ifdef PBR_EVAL_FAST_TIER
#ifndef PBR_EVAL_NO_TERRAIN
#define PBR_EVAL_NO_TERRAIN
#endif
#ifndef PBR_EVAL_NO_ARCH
#define PBR_EVAL_NO_ARCH
#endif
#ifndef PBR_EVAL_NO_SCENERY
#define PBR_EVAL_NO_SCENERY
#endif
#ifndef PBR_EVAL_NO_RELIEF
#define PBR_EVAL_NO_RELIEF
#endif
#endif

#if !defined(PBR_EVAL_NO_TERRAIN) && !defined(PBR_EVAL_MODEL_ONLY)
#include "terrain_pbr.glsl"
#endif

#if !defined(PBR_EVAL_NO_ARCH)
#include "arch_pbr.glsl"
#endif

#if !defined(PBR_EVAL_NO_SCENERY) && !defined(PBR_EVAL_BSP_ONLY)
#ifndef SCENERY_DISPATCH_FRAGMENT
#ifndef SCENERY_DISPATCH_COMPUTE_SAFE
#define SCENERY_DISPATCH_COMPUTE_SAFE
#endif
#endif
#include "scenery_dispatch.glsl"
#endif

#if !defined(PBR_EVAL_NO_RELIEF) && !defined(PBR_EVAL_BSP_ONLY)
#include "material_relief.glsl"
#endif

// ---------- Shared Context & Output Surface Contracts

struct PbrEvalContext
{
    uint mat_id;
    bool is_primary;       // true in Mode 0 raster / Mode 1&2 VisBuf primary; false in secondary bounces
    bool is_specular_path; // secondary bounce path class (true = glossy/delta, false = diffuse GI)
    bool is_fp;            // true for first-person weapon viewmodels
    bool has_derivs;       // true when dpx/dpy/dnx/dny are valid screen-space differentials
    bool has_local;        // true when to_world transform is valid
    bool has_local_geo;    // true when local_pos & local_geo_n are directly interpolated
    bool has_bind_pos;     // true when true bind-pose vertex position bind_pos is available
    bool uv_pre_animated;  // true if st already includes texture animation offset (e.g. Mode 0 raster senv)
    bool uv_is_prescaled;  // true if st/dst_dx/dst_dy are already multiplied by base_scale (e.g. Mode 0 raster model)
    vec2 st;
    vec2 dst_dx;
    vec2 dst_dy;
    vec3 world_pos;
    vec3 local_pos;
    vec3 bind_pos;         // true rest/bind-pose vertex position (model space, WU)
    vec3 local_geo_n;
    mat4x3 to_world;
    vec3 geo_n;            // interpolated geometric normal (unit, world space)
    vec3 flat_n;           // flat triangle normal aligned with geo_n (unit, world space)
    mat3 tbn;              // world-space tangent frame: (T, B, geo_n)
    vec3 eye;              // camera / ray origin (world space)
    vec3 view_dir;         // unit vector from surface toward eye / ray origin
    vec3 dpx;              // d(world_pos)/dx
    vec3 dpy;              // d(world_pos)/dy
    vec3 dnx;              // d(geo_n)/dx
    vec3 dny;              // d(geo_n)/dy
    float cone_width;      // world footprint: max(length(dpx), length(dpy)) in primary, wide in secondary
    float ground_h;        // height above rock ground-contact plane (1.0e6 if unavailable)
    vec4 rock_ground_plane; // rock ground-contact plane N.P + d (vec4(0.0) = none)
    uint frame_at;         // per-frame animated material table base in hit table (pass.owners.y / scene_at.z)
    uint instance_tint;    // packed RGBA8 instance tint (SCENE_INSTANCE_CLUSTER for clutter, 0 if none)
    vec3 inst_si;          // model instance self-illumination color (gamma RGB)
    vec3 inst_cc;          // model instance change color (gamma RGB, vec3(1.0) default)
    bool has_vertex_ao;    // true when per-vertex baked AO (0xA000 tag) is present
    float vertex_ao;       // interpolated per-vertex AO in [0, 1] (default 1.0)
    vec3 vertex_albedo;    // a scanned clutter stone's interpolated linear albedo (its st.y < 0); x < 0 if none
    bool has_osnm_uv;      // true when per-rock 1024px OSNM UV2 is packed in tangent slot
    uint osnm_slot;        // bindless hit_textures[] slot for per-rock OSNM (0 = fallback)
    vec2 osnm_uv;
    vec2 osnm_dux;
    vec2 osnm_duy;
};

PbrEvalContext pbr_eval_context_init()
{
    PbrEvalContext ctx;
    ctx.mat_id = 0u;
    ctx.is_primary = false;
    ctx.is_specular_path = true;
    ctx.is_fp = false;
    ctx.has_derivs = false;
    ctx.has_local = false;
    ctx.has_local_geo = false;
    ctx.has_bind_pos = false;
    ctx.uv_pre_animated = false;
    ctx.uv_is_prescaled = false;
    ctx.st = vec2(0.0);
    ctx.dst_dx = vec2(0.0);
    ctx.dst_dy = vec2(0.0);
    ctx.world_pos = vec3(0.0);
    ctx.local_pos = vec3(0.0);
    ctx.bind_pos = vec3(0.0);
    ctx.local_geo_n = vec3(0.0, 0.0, 1.0);
    ctx.to_world = mat4x3(1.0);
    ctx.geo_n = vec3(0.0, 0.0, 1.0);
    ctx.flat_n = vec3(0.0, 0.0, 1.0);
    ctx.tbn = mat3(1.0);
    ctx.eye = vec3(0.0);
    ctx.view_dir = vec3(0.0, 0.0, 1.0);
    ctx.dpx = vec3(0.0);
    ctx.dpy = vec3(0.0);
    ctx.dnx = vec3(0.0);
    ctx.dny = vec3(0.0);
    ctx.cone_width = 1.0e-5;
    ctx.ground_h = 1.0e6;
    ctx.rock_ground_plane = vec4(0.0);
    ctx.frame_at = 0u;
    ctx.instance_tint = 0u;
    ctx.inst_si = vec3(0.0);
    ctx.inst_cc = vec3(1.0);
    ctx.has_vertex_ao = false;
    ctx.vertex_ao = 1.0;
    ctx.vertex_albedo = vec3(-1.0);
    ctx.has_osnm_uv = false;
    ctx.osnm_slot = 0u;
    ctx.osnm_uv = vec2(0.0);
    ctx.osnm_dux = vec2(0.0);
    ctx.osnm_duy = vec2(0.0);
    return ctx;
}

struct PbrSurface
{
    bool valid;
    uint domain;
    uint flags;
    vec3 diffuse;
    vec3 f0;
    vec3 f90;
    vec3 emission;
    vec3 normal;
    float roughness;
    float toksvig_a2;
    float aux_weight;    // foliage: foliage_trans [0.0..0.50]; non-foliage: SSS coverage [0.0..1.0]
    uint sss_profile;    // 0=human, 1=hunter, 2=flood, 3=covenant (zero-VRAM RGBA8 alpha packing)
    bool two_sided;
    bool foliage;
    bool authored_rough;
    bool disable_toksvig;
    float glint;         // how much of it glints (0..1): dry sand (terrain_pbr.glsl, pt_glint.glsl)
};

// ---------- Internal Math, Combiner, Texture, ORM, and Reflectance Helpers

vec4 pbr_d3d_color(uint word)
{
    return unpackUnorm4x8(word).zyxw;
}

float pbr_reg(float x) { return clamp(x, -1.0, 1.0); }
vec3  pbr_reg(vec3 x)  { return clamp(x, -1.0, 1.0); }

vec3 pbr_detail_fn(uint fn, vec3 x, vec3 detail)
{
    if (fn == 0u)
        return pbr_reg(2.0 * x * detail);
    if (fn == 1u)
        return pbr_reg(x * detail);
    return pbr_reg(x + 2.0 * detail - 1.0);
}

vec3 pbr_model_detail(uint fn, vec3 x, vec3 d)
{
    if (fn == 0u)
        return pbr_reg(x * d + x * d);
    if (fn == 1u)
        return pbr_reg(x * d);
    return pbr_reg(x + (2.0 * d - 1.0));
}

float pbr_roughness_of(float alpha, float variance)
{
    return clamp(sqrt(sqrt(alpha * alpha + 2.0 * max(variance, 0.0))), 0.0, 1.0);
}

float pbr_bump_variance(vec4 bump)
{
    float spread = min(length(2.0 * bump.rgb - 1.0), 1.0);
    return spread > 0.0 ? (1.0 - spread) / spread : 1.0e6;
}

float pbr_bump_variance_dx(vec4 bump)
{
    vec3 t = (bump.rgb * 255.0 - vec3(128.0)) * (1.0 / 127.0);
    float spread = min(length(t), 1.0);
    return spread > 0.0 ? (1.0 - spread) / spread : 1.0e6;
}

vec4 pbr_texel(uint slot, vec2 st, vec2 dx, vec2 dy, bool point)
{
    uint s = min(slot, HIT_TEXTURES - 1u);
    if (!point)
        return textureGrad(hit_textures[nonuniformEXT(s)], st, dx, dy);
    vec2 size = vec2(textureSize(hit_textures[nonuniformEXT(s)], 0));
    float rho = max(length(dx * size), length(dy * size));
    int levels = textureQueryLevels(hit_textures[nonuniformEXT(s)]);
    int level = clamp(int(floor(log2(max(rho, 1.0e-8)) + 0.5)), 0, levels - 1);
    ivec2 at = ivec2(floor(fract(st) * vec2(textureSize(hit_textures[nonuniformEXT(s)], level))));
    return texelFetch(hit_textures[nonuniformEXT(s)], at, level);
}

vec3 pbr_decode_dx_normal_tbn(vec3 rgb, mat3 tbn, vec3 fallback_n)
{
    vec3 t = (rgb * 255.0 - vec3(128.0)) / vec3(127.0);
    vec3 p = tbn[0] * t.x - tbn[1] * t.y + tbn[2] * max(t.z, 0.001);
    return dot(p, p) > 1.0e-8 ? normalize(p) : fallback_n;
}

vec3 pbr_decode_dx_normal_derivs(vec3 rgb, vec3 n, vec3 dp1, vec3 dp2, vec2 duv1, vec2 duv2, mat3 tbn)
{
    vec3 t = (rgb * 255.0 - vec3(128.0)) / vec3(127.0);
    vec3 dp2perp = cross(dp2, n), dp1perp = cross(n, dp1);
    vec3 tangent = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 binormal = dp2perp * duv1.y + dp1perp * duv2.y;
    float max2 = max(dot(tangent, tangent), dot(binormal, binormal));
    if (max2 > 1.0e-24)
    {
        float scale = inversesqrt(max2);
        return normalize(tangent * (scale * t.x) - binormal * (scale * t.y) + n * max(t.z, 0.001));
    }
    return pbr_decode_dx_normal_tbn(rgb, tbn, n);
}

vec3 pbr_default_grazing(vec3 f0)
{
    return any(greaterThan(f0, vec3(0.0))) ? vec3(1.0) : vec3(0.0);
}

// Shared energy-conserving thin clearcoat fold into unified single-lobe GGX G-buffer
// (zero extra G-buffer bytes and zero extra BSDF sampling lobe; matches cov_fold_coat).
void pbr_fold_coat(float coat, inout vec3 albedo, inout vec3 f0, inout float rough, inout vec3 f90)
{
    float c = clamp(coat, 0.0, 1.0);
    if (c > 0.001)
    {
        float coat_a = clamp(0.049 + 0.12 * (rough - 0.32), 0.024, 0.093);
        float coat_r = sqrt(coat_a);
        albedo *= mix(1.0, 0.91, c);
        f0 = mix(f0, f0 * 0.92 + vec3(0.04), c);
        rough = mix(rough, min(rough, coat_r + 0.055), c * 0.62);
        f90 = mix(f90, vec3(0.92, 0.94, 0.96), c);
    }
}

void pbr_apply_reflectance(float reflectance, bool is_conductor, vec3 specular, vec3 grazing, vec3 env_mask,
    float model_mask, out vec3 f0, out vec3 f90)
{
    f0 = clamp(specular, 0.0, 1.0);
    f90 = grazing;
    if (reflectance >= 0.0)
    {
        f0 = vec3(clamp(reflectance, 0.0, 1.0));
        f90 = pbr_default_grazing(f0);
        if (is_conductor && env_mask.r >= 0.0)
        {
            f0 *= env_mask;
            f90 = env_mask;
        }
        else if (is_conductor && model_mask >= 0.0)
        {
            float m = clamp(model_mask, 0.0, 1.0);
            vec3 authored = clamp(specular, 0.0, 1.0);
            vec3 authored_g = clamp(grazing, 0.0, 1.0);
            vec3 hue_src = max(authored, authored_g);
            float hue_mx = max(hue_src.r, max(hue_src.g, hue_src.b));
            vec3 tint = hue_mx > 1.0e-4 ? (hue_src / hue_mx) : vec3(1.0);
            vec3 metal_f0 = max(vec3(clamp(reflectance, 0.0, 1.0)) * tint, authored);
            f0 = mix(vec3(0.04), metal_f0, m);
            f90 = max(pbr_default_grazing(f0), authored_g);
        }
    }
}

// MCC / mod authored PBR ORM map (exact match to material.glsl::material_pt_apply_orm)
void pbr_apply_orm(vec4 orm, inout vec3 diffuse, inout vec3 specular, inout vec3 grazing, inout vec3 emission)
{
    vec3 base_diffuse = max(diffuse, vec3(0.0));
    float ao = mix(1.0, clamp(orm.r, 0.0, 1.0), 0.65);
    float spec_ao = mix(1.0, clamp(orm.r, 0.0, 1.0), 0.50);
    float metal = clamp(orm.b * 2.0, 0.0, 1.0);
    if (orm.a > 0.0)
        emission += base_diffuse * (orm.a * 1.5);
    if (metal > 0.0)
    {
        vec3 cond_f0 = clamp(max(base_diffuse, vec3(0.04)), vec3(0.04), vec3(0.95));
        specular = mix(specular, max(specular, cond_f0), metal);
        grazing = mix(grazing, vec3(1.0), metal);
        diffuse *= (1.0 - metal * 0.85);
    }
    diffuse *= ao;
    specular *= spec_ao;
    grazing *= spec_ao;
}

// Track 4 GPU-synthesized physical PBR maps (exact match to material_draw.frag::material_pt_apply_synth_pbr)
void pbr_apply_synth_pbr(vec4 orm, inout vec3 diffuse, inout vec3 specular, inout vec3 grazing, inout vec3 emission)
{
    float ao = clamp(orm.r, 0.08, 1.0);
    float rough = clamp(orm.g, 0.06, 0.95);
    float metal = clamp(orm.b, 0.0, 1.0);
    float albedo_mod = mix(0.25, 1.75, clamp(orm.a, 0.0, 1.0));
    vec3 base_col = max(diffuse, vec3(0.0)) * albedo_mod;
    float spec_ao = mix(1.0, ao, 0.55);
    float graz_ao = mix(1.0, ao, 0.45);
    float smooth_diel = 1.0 - smoothstep(0.16, 0.50, rough);
    vec3 diel_f0 = mix(vec3(0.020, 0.022, 0.025), vec3(0.036, 0.040, 0.044), smooth_diel);
    vec3 diel_f90 = mix(vec3(0.14, 0.15, 0.17), vec3(0.92, 0.94, 0.96), smooth_diel);
    float base_max = max(base_col.r, max(base_col.g, base_col.b));
    float base_min = min(base_col.r, min(base_col.g, base_col.b));
    float chroma = base_max - base_min;
    float f0_tint = clamp(0.32 + 0.50 * smoothstep(0.45, 0.90, metal) *
        max(smoothstep(0.38, 0.72, base_max), smoothstep(0.06, 0.22, chroma)), 0.32, 0.86);
    vec3 tinted_f0 = clamp(base_col * 1.25 + vec3(0.14), vec3(0.24), vec3(0.92));
    vec3 metal_f0 = mix(vec3(0.36, 0.38, 0.42), tinted_f0, f0_tint);
    vec3 metal_graz = mix(vec3(0.82, 0.85, 0.88), mix(vec3(0.94), tinted_f0, 0.30), smoothstep(0.55, 0.92, metal));
    float metal_w = smoothstep(0.02, 0.22, metal);
    specular = mix(diel_f0, metal_f0, metal * metal) * spec_ao;
    grazing = mix(diel_f90, metal_graz, metal_w) * graz_ao;
    diffuse = base_col * (1.0 - metal * 0.65) * ao;
    if (any(greaterThan(emission, vec3(0.0))))
        emission *= mix(0.45, 1.25, ao);
}

#if !defined(PBR_EVAL_BSP_ONLY) && !defined(PBR_EVAL_NO_CHIEF)
// Multiplayer Chief R15 per-instance paint policy helpers (shared single bake across Red/Blue/FFA).
// Converts Halo's retail gamma-space inst_cc into physically calibrated satin-enamel armor albedo
// (preserving dark charcoal separation over the 0.0046 undersuit for Black and clean neutral white
// for White, while preventing zero-channel clipping or neon bloom on primary Red/Blue/Yellow).
vec3 pbr_chief_mp_paint_base(vec3 inst_cc)
{
    vec3 cc_g = mix(vec3(0.14), clamp(inst_cc, vec3(0.0), vec3(1.0)), 0.86);
    return vec3(0.008) + 0.272 * pow(cc_g, vec3(2.2));
}

// Fallback gutter paint mask when HALO_SURFACE_BAKE_CHIEF=0 (exact match to lt2_surface_bake_chief.comp:
// 1.0 strictly on painted fittings 80 visor_lip, 76 pelvic plate, 6 vent housing, 19 lamp bezel).
float pbr_chief_gutter_paint_fallback(vec2 st)
{
    int col = clamp(int((st.x - 400.0) * (1.0 / 16.0)), 0, 5);
    int row = clamp(int((st.y - 8.0) * (1.0 / 16.0)), 0, 3);
    if ((row == 0 && col == 0) || (row == 2 && (col == 0 || col == 4)) || (row == 3 && col == 1))
        return 1.0;
    return 0.0;
}

#ifdef SCENERY_DISPATCH_GLSL
// Primary VisBuf MP Chief R15 paint remap: tints strictly painted armor plates & painted fittings
// from actor_chief.glsl output using ctx.inst_cc while keeping gold visor, black undersuit, exposed
// cold titanium/alloy, ochre primer, armor lamps/optics, seals, and dark hardware 100% independent.
void pbr_apply_chief_mp_paint_primary(
    vec2 uv0, vec3 bind_pos, bool has_bind_pos, bool has_synth_pbr, float norm_a,
    vec3 inst_cc, inout vec3 diffuse, inout vec3 f0, vec3 emission)
{
    if (any(greaterThan(emission, vec3(1.0e-4))))
        return;

    vec2 st = fract(uv0) * 512.0;
    bool in_gutter = (st.x >= 400.0 && st.x < 496.0 && st.y >= 8.0 && st.y < 72.0);
    float plate_mask;
    if (in_gutter)
    {
        plate_mask = has_synth_pbr ? clamp(norm_a, 0.0, 1.0) : pbr_chief_gutter_paint_fallback(st);
    }
    else if (has_synth_pbr)
    {
        float sd = (norm_a * 2.0 - 1.0) * 16.0;
        vec3 pos = has_bind_pos ? (bind_pos * 1000.0) : vec3(0.0, 0.0, 450.0);
        // Exact actor_chief.glsl:375-378 shell contour overrides (helmet cheek + chart 13 hand cut)
        if (st.x >= 170.0 && st.x <= 372.0 && st.y >= 46.0 && st.y <= 214.0 &&
            pos.x > 4.0 && pos.x < 28.0 && abs(pos.y) > 29.0 && pos.z > 647.0 && pos.z < 657.0)
            sd = max(sd, 2.6);
        bool is_rear_pack = (st.x >= 384.0 && st.x <= 476.0 && st.y >= 90.0 && st.y <= 280.0 && abs(pos.y) < 95.0);
        if (!is_rear_pack && st.x >= 252.0 && st.x <= 412.0 && st.y >= 198.0 && st.y <= 278.0)
            sd = min(sd, st.y - 241.0 + 0.045 * (st.x - 315.0));
        plate_mask = (sd > 0.0) ? 1.0 : 0.0;
    }
    else
    {
        plate_mask = 1.0;
    }
    if (plate_mask <= 1.0e-3)
        return;

    // Separate intact painted olive armor (G > R >> B, dielectric F0 ~0.043..0.054) from:
    //   - exposed bare cold alloy metal & rear rail crest polish (F0 >= 0.17)
    //   - exposed ochre primer (R > G, G/R ~0.856)
    //   - helmet crown dark metal insert & rear backpack rubber gasket (B > G)
    float f0_max = max(f0.r, max(f0.g, f0.b));
    float non_metal = 1.0 - smoothstep(0.08, 0.20, f0_max);
    float g_over_r = diffuse.g / max(diffuse.r, 1.0e-5);
    float g_minus_b = (diffuse.g - diffuse.b) / max(diffuse.g, 1.0e-5);
    float olive_paint = smoothstep(0.90, 1.08, g_over_r) * smoothstep(0.18, 0.45, g_minus_b);
    float paint_w = plate_mask * non_metal * olive_paint;
    if (paint_w <= 1.0e-3)
        return;

    // Preserve exact R15 3D patina, groove darkening, contact AO, bevels, and micro-scuffs
    float src_luma = dot(diffuse, vec3(0.2126, 0.7152, 0.0722));
    float patina_rel = clamp(src_luma / 0.090, 0.0, 2.2);
    vec3 mp_base = pbr_chief_mp_paint_base(inst_cc);
    vec3 mp_col = mp_base * patina_rel;
    float scuff_w = smoothstep(1.38, 1.85, patina_rel);
    if (scuff_w > 0.001)
    {
        float mp_y = dot(mp_col, vec3(0.2126, 0.7152, 0.0722));
        mp_col = mix(mp_col, vec3(mp_y * 1.10 + 0.032), 0.35 * scuff_w);
    }
    mp_col = clamp(mp_col, vec3(0.0), vec3(0.55));
    diffuse = mix(diffuse, mp_col, paint_w);

    // Neutralize Campaign olive bias in painted dielectric F0 while keeping bare metal F0 intact
    float f0_y = dot(f0, vec3(0.2126, 0.7152, 0.0722));
    float mp_mx = max(mp_base.r, max(mp_base.g, mp_base.b));
    vec3 mp_hue = (mp_mx > 1.0e-4) ? (mp_base / mp_mx) : vec3(1.0);
    vec3 mp_f0 = clamp(vec3(f0_y) * mix(vec3(1.0), 0.92 + 0.12 * mp_hue, 0.50), vec3(0.0), vec3(1.0));
    f0 = mix(f0, mp_f0, paint_w);
}
#endif // SCENERY_DISPATCH_GLSL

// Secondary RT (glossy floor/water reflections + diffuse GI bounces) MP Chief R15 paint remap:
// Uses the shared baked normal.a (shell plate SDF + gutter paint_mask) and ORM map so Red/Blue/FFA
// Spartans reflect and cast GI with exact paint isolation and primary VisBuf color parity.
void pbr_apply_chief_mp_paint_secondary(
    vec2 uv0, bool orm_is_synth, vec4 orm_tex, float norm_a, float b2_blue, vec3 inst_cc,
    inout vec3 diffuse, inout vec3 f0, inout vec3 f90, inout vec3 emission)
{
    vec2 st = fract(uv0) * 512.0;
    bool in_gutter = (st.x >= 400.0 && st.x < 496.0 && st.y >= 8.0 && st.y < 72.0);
    float ao = orm_is_synth ? clamp(orm_tex.r, 0.12, 1.0) : 1.0;
    float metal = orm_is_synth ? clamp(orm_tex.b, 0.0, 1.0) : 0.0;
    float alb_mod = orm_is_synth ? mix(0.25, 1.75, clamp(orm_tex.a, 0.0, 1.0)) : 1.0;
    float non_metal = 1.0 - smoothstep(0.22, 0.52, metal);
    float paint_w = 0.0;

    if (in_gutter)
    {
        float g_paint = orm_is_synth ? clamp(norm_a, 0.0, 1.0) : pbr_chief_gutter_paint_fallback(st);
        paint_w = g_paint * non_metal;
        if (g_paint < 0.5)
        {
            // Retail cyborg base_map has unauthored texels in the attachment gutter; replace with
            // clean neutral dark/metallic attachment reflectance from baked ORM (zero inst_cc bleed).
            int col = clamp(int((st.x - 400.0) * (1.0 / 16.0)), 0, 5);
            int row = clamp(int((st.y - 8.0) * (1.0 / 16.0)), 0, 3);
            if (row == 0 && col == 5)
            {
                // 66: glossy blue status indicator
                diffuse = vec3(0.056, 0.098, 0.136);
                emission = vec3(0.42, 0.76, 1.16);
            }
            else if (row == 1 && col == 3)
            {
                // 72: shoulder / helmet optic lens
                diffuse = vec3(0.057, 0.081, 0.113);
                emission = max(emission, vec3(0.18, 0.30, 0.48));
            }
            else
            {
                vec3 att_col = mix(vec3(0.011, 0.012, 0.015), vec3(0.040, 0.044, 0.052), metal);
                diffuse = att_col * ao * clamp(alb_mod, 0.35, 1.25);
            }
        }
    }
    else
    {
        float sd = orm_is_synth ? ((norm_a * 2.0 - 1.0) * 16.0) : ((b2_blue > 0.35) ? 4.0 : -4.0);
        if (st.x >= 254.0 && st.x <= 385.0 && st.y >= 200.0 && st.y <= 277.0)
            sd = min(sd, st.y - 241.0 + 0.045 * (st.x - 315.0));
        float plate = smoothstep(-0.35, 0.55, sd);
        // Exclude helmet crown dark metal insert and rear backpack lower rubber gasket
        bool excl_crown = (st.x > 205.0 && st.x < 282.0 && st.y > 162.0 && st.y < 194.0);
        bool excl_gasket = (st.x >= 385.0 && st.x <= 474.0 && st.y > 210.0 && st.y <= 278.0);
        if (!excl_crown && !excl_gasket)
            paint_w = plate * non_metal;
    }

    if (paint_w > 1.0e-3)
    {
        vec3 mp_base = pbr_chief_mp_paint_base(inst_cc);
        vec3 mp_diff = clamp(mp_base * ao * clamp(alb_mod, 0.55, 1.30), vec3(0.0), vec3(0.55));
        float mp_mx = max(mp_base.r, max(mp_base.g, mp_base.b));
        vec3 mp_hue = (mp_mx > 1.0e-4) ? (mp_base / mp_mx) : vec3(1.0);
        vec3 mp_f0 = clamp(vec3(0.049) * mix(vec3(1.0), 0.92 + 0.12 * mp_hue, 0.50), vec3(0.0), vec3(1.0));
        diffuse = mix(diffuse, mp_diff, paint_w);
        f0 = mix(f0, mp_f0 * mix(1.0, ao, 0.55), paint_w);
        f90 = mix(f90, vec3(0.92) * mix(1.0, ao, 0.45), paint_w);
    }
}
#endif // !PBR_EVAL_BSP_ONLY && !PBR_EVAL_NO_CHIEF

#ifdef SCENERY_DISPATCH_FRAGMENT
float pbr_toksvig_quad(vec3 shaded)
{
    vec3 dnx = dFdxFine(shaded);
    vec3 dny = dFdyFine(shaded);
    float dx2 = dot(dnx, dnx);
    float dy2 = dot(dny, dny);
    return (!isnan(dx2) && !isnan(dy2) && !isinf(dx2) && !isinf(dy2))
        ? clamp(0.25 * (dx2 + dy2), 0.0, 0.24) : 0.0;
}
#endif

#if !defined(PBR_EVAL_BSP_ONLY) && !defined(PBR_EVAL_NO_TRACK4)
#include "pt_thin_film.glsl"
#include "captain.glsl"
#include "fp_hands.glsl"
#include "specials.glsl"
#include "actor_flood.glsl"
#include "actor_flood_forms.glsl"
#include "actor_grunt.glsl"
#include "lifepod.glsl"
#include "magnum.glsl"
#include "objectives.glsl"
#include "actor_hunter.glsl"
#include "cov_weapons.glsl"
#include "fp_ar.glsl"
#include "actor_forerunner.glsl"
#include "cov_gear.glsl"
#include "unsc_arsenal.glsl"
#include "landmarks.glsl"
#include "ship_interiors.glsl"
#include "arena_props.glsl"
#include "finale.glsl"
#include "actor_elite.glsl"
#include "vehicle_spirit.glsl"
#endif

// ---------- Canonical Unified PBR Evaluator

PbrSurface pt_eval_canonical_pbr(PbrEvalContext ctx)
{
    PbrSurface surf;
    surf.valid = false;
    surf.domain = PBR_DOMAIN_NONE;
    surf.flags = 0u;
    surf.diffuse = vec3(0.0);
    surf.f0 = vec3(0.0);
    surf.f90 = vec3(0.0);
    surf.emission = vec3(0.0);
    surf.normal = ctx.geo_n;
    surf.roughness = 1.0;
    surf.toksvig_a2 = 0.0;
    surf.aux_weight = 0.0;
    surf.sss_profile = 0u;
    surf.two_sided = false;
    surf.foliage = false;
    surf.authored_rough = false;
    surf.disable_toksvig = false;
    surf.glint = 0.0;

    PbrMatHot hot = pbr_mat_load_hot(ctx.mat_id);
    if ((hot.flags & PBR_MAT_VALID) == 0u || hot.domain == PBR_DOMAIN_NONE)
        return surf;

    surf.valid = true;
    surf.domain = hot.domain;
    surf.flags = hot.flags;
    surf.two_sided = (hot.flags & PBR_MAT_TWO_SIDED) != 0u;
    surf.foliage = ((hot.flags & PBR_MAT_FOLIAGE) != 0u) || (hot.surf == PBR_SURF_FOLIAGE_THIN);

    // ===== 1. PBR_DOMAIN_CLUTTER (zero texture fetches, zero Cold CL1 load, zero hardcoded 4080..4083) =====
#ifndef PBR_EVAL_NO_CLUTTER
    if (hot.domain == PBR_DOMAIN_CLUTTER)
    {
        // A scanned stone (xgpu_vulkan_terrain.c's clutter_emit_scan_stone): its own albedo and
        // roughness from its vertices, as the raster pass draws it, not the material's average
        bool scan_stone = ctx.st.y < 0.0 && ctx.vertex_albedo.x >= 0.0;
        vec3 diff = scan_stone ? ctx.vertex_albedo : max(hot.base_tint, vec3(0.0));
        if ((hot.flags & PBR_MAT_INSTANCE_TINT) != 0u &&
            ctx.instance_tint != 0u && ctx.instance_tint != 0xFFFFFFFFu)
        {
            diff *= unpackUnorm4x8(ctx.instance_tint).rgb * 2.0;
        }
        vec3 f0 = ((hot.flags & PBR_MAT_HAS_CURATED_REFL) != 0u && hot.curated_refl >= 0.0)
            ? vec3(clamp(hot.curated_refl, 0.0, 1.0))
            : clamp(hot.f0_perp, vec3(0.0), vec3(1.0));
        float rough = ((hot.flags & PBR_MAT_HAS_CURATED_ROUGH) != 0u && hot.curated_rough >= 0.0)
            ? clamp(hot.curated_rough, 0.0, 1.0)
            : clamp(hot.base_roughness, 0.0, 1.0);
        if (scan_stone)
            rough = clamp(-ctx.st.y, 0.02, 1.0);
        vec3 n = ctx.geo_n;
        if (!ctx.is_primary)
        {
            n = n * (dot(n, ctx.flat_n) < 0.0 ? -1.0 : 1.0);
            if (dot(n, ctx.view_dir) <= 0.0)
                n = ctx.flat_n;
        }
        surf.diffuse = diff;
        surf.f0 = f0;
        surf.f90 = pbr_default_grazing(f0);
        surf.emission = vec3(0.0);
        surf.normal = n;
        surf.roughness = rough;
        surf.toksvig_a2 = 0.0;
        surf.aux_weight = surf.foliage ? 0.24 : 0.0;
        surf.disable_toksvig = true;
        return surf;
    }
#endif // !PBR_EVAL_NO_CLUTTER

    bool secondary_diffuse = !ctx.is_primary && !ctx.is_specular_path;

    // ===== 2. PBR_DOMAIN_SENV (BSP & environment surfaces) =====
#ifndef PBR_EVAL_MODEL_ONLY
    if (hot.domain == PBR_DOMAIN_SENV)
    {
        uint type = hot.subtype;
        uint det_fn = hot.combiner & 3u;
        uint mic_fn = (hot.combiner >> 2u) & 3u;
        bool has_albedo  = (hot.flags & PBR_MAT_HAS_ALBEDO_MAP) != 0u;
        bool has_detail  = (hot.flags & PBR_MAT_HAS_DETAIL_MAP) != 0u;
        bool has_detail2 = (hot.flags & PBR_MAT_HAS_DETAIL2_MAP) != 0u;
        bool has_micro   = (hot.flags & PBR_MAT_HAS_MICRO_MAP) != 0u;
        bool has_normal  = (hot.flags & PBR_MAT_HAS_NORMAL_MAP) != 0u;
        bool bump_is_spec = (hot.flags & PBR_MAT_BUMP_IS_SPEC_MASK) != 0u;
        bool has_illum   = (hot.flags & PBR_MAT_HAS_ILLUM_MAP) != 0u;
        bool has_rad     = (hot.flags & PBR_MAT_HAS_RADIOSITY_EMIT) != 0u;

        // Lazy Cache Line 1 load only when any UV scale / plasma / emit_rad / foliage_trans /
        // curated channel_flags or coat field is actually needed (diffuse bounces still skip Cache Line 1).
        bool need_cold = has_detail || has_detail2 || has_micro || has_normal || bump_is_spec ||
            has_illum || has_rad || surf.foliage ||
            (!secondary_diffuse && (hot.flags & (PBR_MAT_HAS_CURATED_ROUGH | PBR_MAT_HAS_CURATED_REFL)) != 0u);
        PbrMatCold cold;
        if (need_cold)
            cold = pbr_mat_load_cold(ctx.mat_id);
        uint ch_flags = need_cold ? cold.channel_flags : 0u;
        bool is_conductor = (hot.flags & PBR_MAT_IS_CONDUCTOR) != 0u;

        // Animated UV offset ONLY if PBR_MAT_HAS_TEX_ANIM
        vec2 base_uv = ctx.st;
        if ((hot.flags & PBR_MAT_HAS_TEX_ANIM) != 0u && !ctx.uv_pre_animated && ctx.frame_at != 0u)
        {
            uint frame = ctx.frame_at + ctx.mat_id * 8u;
            base_uv += vec2(uintBitsToFloat(table.words[frame + 1u]), uintBitsToFloat(table.words[frame + 2u]));
        }

        // Base map (zero fetch if absent)
        vec4 t0 = has_albedo
            ? pbr_texel(hot.albedo_slot, base_uv, ctx.dst_dx, ctx.dst_dy, false)
            : vec4(1.0);

        // Detail & secondary detail maps (fetched ONLY when HAS_*_MAP; neutral-mean skipped on secondary diffuse)
        vec4 det_neutral = (det_fn == 1u) ? vec4(1.0) : vec4(0.5, 0.5, 0.5, 1.0);
        vec3 r0;
        float r0a;
        if (type == 0u)
        {
            bool skip_det = (!has_detail && !has_detail2) || (secondary_diffuse && det_fn != 1u);
            if (skip_det)
            {
                r0 = t0.rgb;
                r0a = t0.a;
            }
            else if (has_detail && !has_detail2)
            {
                vec4 t1 = pbr_texel(hot.detail_slot, base_uv * cold.uv_scale_0,
                    ctx.dst_dx * cold.uv_scale_0, ctx.dst_dy * cold.uv_scale_0, false);
                r0a = pbr_reg(t0.a * t1.a);
                r0 = pbr_detail_fn(det_fn, t0.rgb, t1.rgb);
            }
            else
            {
                vec4 t1 = has_detail
                    ? pbr_texel(hot.detail_slot, base_uv * cold.uv_scale_0,
                        ctx.dst_dx * cold.uv_scale_0, ctx.dst_dy * cold.uv_scale_0, false)
                    : det_neutral;
                vec4 t2 = has_detail2
                    ? pbr_texel(hot.detail2_slot, base_uv * cold.uv_scale_1,
                        ctx.dst_dx * cold.uv_scale_1, ctx.dst_dy * cold.uv_scale_1, false)
                    : det_neutral;
                r0 = pbr_reg((1.0 - t2.a) * t2.rgb + t2.a * t1.rgb);
                r0a = pbr_reg((1.0 - t2.a) * t2.a + t2.a * t1.a);
                r0a = pbr_reg(t0.a * r0a);
                r0 = pbr_detail_fn(det_fn, t0.rgb, r0);
            }
        }
        else
        {
            vec4 t1 = has_detail
                ? pbr_texel(hot.detail_slot, base_uv * cold.uv_scale_0,
                    ctx.dst_dx * cold.uv_scale_0, ctx.dst_dy * cold.uv_scale_0, false)
                : det_neutral;
            vec4 t2 = has_detail2
                ? pbr_texel(hot.detail2_slot, base_uv * cold.uv_scale_1,
                    ctx.dst_dx * cold.uv_scale_1, ctx.dst_dy * cold.uv_scale_1, false)
                : det_neutral;
            r0 = pbr_reg((1.0 - t0.a) * t2.rgb + t0.a * t1.rgb);
            r0a = (type == 1u) ? pbr_reg((1.0 - t0.a) * t2.a + t0.a * t1.a) : pbr_reg(t0.a);
            r0 = pbr_detail_fn(det_fn, t0.rgb, r0);
        }

        // Carry the existing micro sample through the POM albedo re-read.
        // Forerunner brush/scratch maps are achromatic 565. The bake encodes
        // the per-sheet mean correction in ORM.a. No second texture fetch.
        float arch_micro = 1.0;
        // Micro detail map (ONLY if HAS_MICRO_MAP)
        if (has_micro && !(secondary_diffuse && mic_fn != 1u))
        {
            vec4 t3 = pbr_texel(hot.micro_slot, base_uv * cold.uv_scale_2,
                ctx.dst_dx * cold.uv_scale_2, ctx.dst_dy * cold.uv_scale_2, false);
            arch_micro = clamp(3.05 * t3.g - 1.025, 0.35, 1.95);
            r0 = pbr_detail_fn(mic_fn, r0, t3.rgb);
            r0a = pbr_reg(r0a * t3.a);
        }

        vec3 texture_result = clamp(r0, 0.0, 1.0);
        float mask = clamp(r0a, 0.0, 1.0);
        vec3 diffuse = clamp(hot.base_tint * pow(texture_result, vec3(2.2)), vec3(0.0), vec3(1.0));

        // Self-illumination ONLY if PBR_MAT_HAS_ILLUM_MAP
        vec3 illum = vec3(0.0);
        bool has_si_color = false;
        if (has_illum)
        {
            vec2 iuv = base_uv * cold.uv_scale_4;
            vec2 idx = ctx.dst_dx * cold.uv_scale_4;
            vec2 idy = ctx.dst_dy * cold.uv_scale_4;
            vec4 i1 = pbr_texel(hot.illum_slot, iuv, idx, idy, (hot.flags & PBR_MAT_ILLUM_UNFILTERED) != 0u);
            vec3 primary_c = vec3(0.0), secondary_c = vec3(0.0);
            float plasma = 0.0;
            if (ctx.frame_at != 0u)
            {
                uint frame = ctx.frame_at + ctx.mat_id * 8u;
                primary_c = pbr_d3d_color(table.words[frame + 3u]).rgb;
                secondary_c = pbr_d3d_color(table.words[frame + 4u]).rgb;
                plasma = pbr_d3d_color(table.words[frame + 5u]).a;
            }
            vec3 plasma_on = cold.plasma_on;
            vec3 plasma_off = cold.plasma_off;
            has_si_color = any(greaterThan(primary_c + secondary_c + plasma_on + plasma_off, vec3(1.0e-3)));
            float a0 = pbr_reg(plasma + 0.5 - i1.a);
            float b0 = pbr_reg(i1.a + 0.5 - plasma);
            float a1 = pbr_reg(4.0 * (a0 >= 0.5 ? b0 * b0 : a0 * a0));
            float a2 = pbr_reg(a1 * a1);
            float blue = i1.b;
            float band = a2 >= 0.5 ? pbr_reg((2.0 * a2 - 1.0) * (2.0 * a2 - 1.0)) : 0.0;
            vec3 r1 = pbr_reg(i1.r * primary_c + i1.g * secondary_c);
            vec3 plasma_color = pbr_reg(plasma_on * band + plasma_off);
            illum = clamp(pbr_reg(plasma_color * blue + r1), 0.0, 1.0);
        }

        // Unified radiosity lamp & display emission (100% identical primary & secondary):
        // Preserve full linear texture & self-illumination chromaticity and true CRT black levels
        // (zero 10% black-floor washout and zero chroma clamping on consoles/NAV screens), while
        // keeping high-power architectural ceiling lamps matching their calibrated radiosity radiance.
        vec3 tex_lin_em = pow(texture_result, vec3(2.2));
        vec3 emission = pow(illum * texture_result, vec3(2.2));
        if (has_rad)
        {
            vec3 rad = max(cold.emit_rad, vec3(0.0));
            float rad_lum = dot(rad, vec3(0.2126, 0.7152, 0.0722));
            if (rad_lum > 0.0)
            {
                float tex_g = clamp(dot(texture_result, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
                float tex_mx = max(texture_result.r, max(texture_result.g, texture_result.b));
                float tex_mn = min(texture_result.r, min(texture_result.g, texture_result.b));
                float tex_sat = tex_mx > 1.0e-3 ? (tex_mx - tex_mn) / tex_mx : 0.0;
                if (has_si_color)
                {
                    float si_peak = max(illum.r, max(illum.g, illum.b));
                    float si_mn = min(illum.r, min(illum.g, illum.b));
                    float si_sat = si_peak > 1.0e-3 ? (si_peak - si_mn) / si_peak : 0.0;
                    // Gate by base texture luminance (NV2A combiner multiplies illum * texture_result)
                    // so dark bezels/rack housings around colored LEDs never lift to solid glowing panels.
                    float si_mask = smoothstep(0.015, 0.075, tex_mx) *
                        pow(clamp(si_peak * mix(0.10, 1.18, max(tex_g, tex_mx * 0.5)), 0.0, 1.25), 1.45);
                    float chroma_keep = clamp(max(tex_sat, si_sat) * 1.4, 0.0, 1.0);
                    vec3 si_col = emission / max(dot(emission, vec3(0.2126, 0.7152, 0.0722)), 1.0e-4);
                    vec3 rad_dir = rad / rad_lum;
                    vec3 out_dir = mix(rad_dir, clamp(si_col, vec3(0.0), vec3(4.0)), chroma_keep);
                    emission = out_dir * (rad_lum * si_mask);
                }
                else
                {
                    // Never lift dark CRT/display backgrounds to 10% solid glow; keep pure black
                    // pixels dark while preserving full texture chromaticity on colored displays.
                    float pat = smoothstep(0.015, 0.075, tex_mx) * (1.18 * pow(max(tex_g, tex_mx * 0.5), 1.35));
                    float chroma_keep = clamp(tex_sat * 1.4, 0.0, 1.0);
                    vec3 tex_dir = tex_lin_em / max(dot(tex_lin_em, vec3(0.2126, 0.7152, 0.0722)), 1.0e-4);
                    vec3 rad_dir = rad / rad_lum;
                    vec3 out_dir = mix(rad_dir, clamp(tex_dir, vec3(0.0), vec3(4.0)), chroma_keep);
                    emission = out_dir * (rad_lum * pat);
                }
            }
        }

#ifdef TERRAIN_PBR_GLSL
        bool is_terrain_pbr = TERR_SPEC_ANY_TERRAIN && (hot.astra_fam == PT_MAT_SCENERY_FAMILY_TERRAIN) && (ctx.geo_n.z > 0.45);
        bool is_cliff_pbr = TERR_SPEC_ANY_CLIFF && (hot.astra_fam == PT_MAT_SCENERY_FAMILY_CLIFF);
        if (is_terrain_pbr)
        {
            int terr_biome = int(hot.astra_prof);
            int quality = ctx.is_primary ? 2 : 1;
            float blend_a = (type != 0u) ? t0.a : 1.0;
            vec3 terr_src = max(diffuse, vec3(0.0));
            if (type != 0u)
                terr_src = mix(terr_src, pow(clamp(t0.rgb, 0.0, 1.0), vec3(2.2)), terr_biome == 1 ? 0.78 : 0.85);
            vec3 terr_diff, terr_n, terr_f0, terr_f90;
            float terr_rough;
            terrain_pbr_eval(quality, terr_biome, ctx.world_pos, ctx.geo_n, ctx.geo_n, ctx.eye,
                terr_src, blend_a, max(ctx.cone_width, 1.0e-5),
                terr_diff, terr_n, terr_rough, terr_f0, terr_f90);
            surf.diffuse = max(terr_diff, vec3(0.0));
            surf.emission = max(emission, vec3(0.0));
            surf.normal = ctx.is_primary ? terr_n
                : (dot(terr_n, ctx.view_dir) <= 0.0 ? ctx.flat_n : terr_n);
            surf.roughness = clamp(terr_rough, 0.0, 1.0);
            surf.f0 = clamp(terr_f0, vec3(0.0), vec3(1.0));
            surf.f90 = clamp(terr_f90, vec3(0.0), vec3(1.0));
            surf.toksvig_a2 = 0.0;
            surf.aux_weight = 0.0;
            surf.foliage = false;
            surf.disable_toksvig = true;
            surf.glint = ctx.is_primary ? terr_out_glint : 0.0;
            return surf;
        }
#else
        bool is_cliff_pbr = false;
#endif

        // Bump-as-specular-mask via multi_slot ONLY if PBR_MAT_BUMP_IS_SPEC_MASK
        vec4 bump_spec = vec4(1.0);
        float bump_alpha = 1.0;
        if (bump_is_spec && hot.multi_slot != 0u)
        {
            vec2 muv = base_uv * cold.uv_scale_3;
            vec2 mdx = ctx.dst_dx * cold.uv_scale_3;
            vec2 mdy = ctx.dst_dy * cold.uv_scale_3;
            bump_spec = pbr_texel(hot.multi_slot, muv, mdx, mdy, false);
            bump_alpha = bump_spec.a;
        }

        // Normal / bump map ONLY if PBR_MAT_HAS_NORMAL_MAP
        // Skip pre-fetch for baked 2K Hero BSP tiles (arch_hero_bsp_eval fetches at pom_uv).
#ifdef ARCH_PBR_GLSL
        bool is_hero_bsp = (hot.astra_fam == PT_MAT_SCENERY_FAMILY_ARCH) &&
            ((hot.flags & (PBR_MAT_HAS_ORM_MAP | PBR_MAT_ORM_IS_SYNTH)) == (PBR_MAT_HAS_ORM_MAP | PBR_MAT_ORM_IS_SYNTH)) &&
            has_normal && hot.orm_slot != 0u &&
            (hot.flags & PBR_MAT_IS_DYNAMIC_MIRROR) == 0u;
        bool is_hero_synth_albedo = is_hero_bsp && ((ch_flags & PBR_CHAN_SYNTH_ALBEDO) != 0u);
        bool is_hero_cad_relief   = is_hero_bsp && !is_hero_synth_albedo;
#else
        const bool is_hero_bsp = false;
        const bool is_hero_synth_albedo = false;
        const bool is_hero_cad_relief = false;
#endif
        vec3 shaded = ctx.geo_n;
        float bump_var = 0.0;
        vec3 senv_bump_rgb = vec3(0.5, 0.5, 1.0);
        vec2 nuv = base_uv;
        vec2 ndx = ctx.dst_dx;
        vec2 ndy = ctx.dst_dy;
        bool is_dx_tan = (hot.flags & PBR_MAT_NORMAL_IS_DX_TANGENT) != 0u;
        if (has_normal && !secondary_diffuse && !is_hero_synth_albedo)
        {
            if (!is_dx_tan)
            {
                nuv = base_uv * cold.uv_scale_3;
                ndx = ctx.dst_dx * cold.uv_scale_3;
                ndy = ctx.dst_dy * cold.uv_scale_3;
            }
            vec4 b_tex = pbr_texel(hot.normal_slot, nuv, ndx, ndy, false);
            senv_bump_rgb = b_tex.rgb;
            if (is_dx_tan)
            {
                if ((ch_flags & PBR_CHAN_RECONSTRUCT_SPEC) != 0u)
                {
                    bump_alpha = ((ch_flags & PBR_CHAN_IGNORE_BUMP_A_SPEC) != 0u) ? 1.0 : b_tex.a;
                    if ((hot.flags & PBR_MAT_IS_DYNAMIC_MIRROR) == 0u)
                        bump_var = pbr_bump_variance_dx(b_tex);
                }
                shaded = ctx.has_derivs
                    ? pbr_decode_dx_normal_derivs(b_tex.rgb, ctx.geo_n, ctx.dpx, ctx.dpy, ndx, ndy, ctx.tbn)
                    : pbr_decode_dx_normal_tbn(b_tex.rgb, ctx.tbn, ctx.geo_n);
            }
            else
            {
                bump_alpha = ((ch_flags & PBR_CHAN_IGNORE_BUMP_A_SPEC) != 0u) ? 1.0 : b_tex.a;
                vec3 bumped = ctx.tbn * (2.0 * b_tex.rgb - 1.0);
                shaded = dot(bumped, bumped) > 1.0e-8 ? normalize(bumped) : ctx.geo_n;
                if ((hot.flags & PBR_MAT_IS_DYNAMIC_MIRROR) == 0u)
                    bump_var = pbr_bump_variance(b_tex);
            }
        }

#ifdef TERRAIN_PBR_GLSL
        if (is_cliff_pbr)
        {
            int cliff_prof = int(hot.astra_prof);
            int quality = ctx.is_primary ? 2 : 1;
            vec3 cliff_diff, cliff_n, cliff_f0, cliff_f90;
            float cliff_rough;
            cliff_pbr_eval(quality, cliff_prof, ctx.world_pos, ctx.geo_n, shaded, ctx.eye,
                max(diffuse, vec3(0.0)), max(ctx.cone_width, 1.0e-5),
                cliff_diff, cliff_n, cliff_rough, cliff_f0, cliff_f90);
            surf.diffuse = max(cliff_diff, vec3(0.0));
            surf.emission = max(emission, vec3(0.0));
            surf.normal = ctx.is_primary ? cliff_n
                : (dot(cliff_n, ctx.view_dir) <= 0.0 ? ctx.flat_n : cliff_n);
            surf.roughness = clamp(cliff_rough, 0.0, 1.0);
            surf.f0 = clamp(cliff_f0, vec3(0.0), vec3(1.0));
            surf.f90 = clamp(cliff_f90, vec3(0.0), vec3(1.0));
            surf.toksvig_a2 = 0.0;
            surf.aux_weight = 0.0;
            surf.foliage = false;
            surf.disable_toksvig = true;
            return surf;
        }
#endif

#ifdef ARCH_PBR_GLSL
        if (hot.astra_fam == PT_MAT_SCENERY_FAMILY_ARCH &&
            (hot.flags & PBR_MAT_IS_DYNAMIC_MIRROR) == 0u &&
            (ctx.is_primary || ctx.is_specular_path))
        {
            int arch_quality = ctx.is_primary ? 2 : 1;
            float spec_base_mask = ((ch_flags & PBR_CHAN_IGNORE_BASE_A_SPEC) != 0u) ? 1.0 : mask;
            float raw_mask = clamp(spec_base_mask * bump_alpha *
                (bump_is_spec ? dot(bump_spec.rgb, vec3(0.2126, 0.7152, 0.0722)) : 1.0), 0.0, 1.0);
            float cur_r = ((hot.flags & PBR_MAT_HAS_CURATED_ROUGH) != 0u) ? hot.curated_rough : -1.0;
            float cur_refl = ((hot.flags & PBR_MAT_HAS_CURATED_REFL) != 0u) ? hot.curated_refl : -1.0;
            vec4 spec_tint = ((hot.flags & PBR_MAT_HAS_SPEC_TINT) != 0u) ? hot.spec_tint : vec4(0.0);
            bool has_spec_flag = (hot.flags & PBR_MAT_HAS_SPECULAR) != 0u;

            vec3 arch_diff, arch_n, arch_f0, arch_f90;
            float arch_rough;
            if (is_hero_synth_albedo)
            {
                vec3 pom_tint = hot.base_tint;
                uint family = hot.astra_prof >> 5u;
                if (ctx.is_primary && family == ARCH_FACTION_FORERUNNER)
                    pom_tint *= arch_micro;
                // Keep the combined brush, scratch or colored panel detail.
                // Both samples are already in registers before the POM read.
                if (ctx.is_primary && family == ARCH_FACTION_COVENANT && (has_detail || has_micro))
                {
                    vec3 ratio = (texture_result + .015) / (t0.rgb + .015);
                    pom_tint *= pow(clamp(ratio,.58,1.48),vec3(2.2));
                }
                arch_hero_bsp_eval(
                    arch_quality, hot.astra_prof,
                    (hot.flags & PBR_MAT_ALPHA_TESTED) != 0u,
                    has_albedo, hot.albedo_slot,
                    hot.normal_slot, hot.orm_slot,
                    base_uv, ctx.dst_dx, ctx.dst_dy, ctx.has_derivs,
                    ctx.world_pos, ctx.eye, ctx.view_dir, ctx.geo_n,
                    ctx.tbn, ctx.dpx, ctx.dpy, ctx.dnx, ctx.dny, max(ctx.cone_width, 1.0e-5),
                    pom_tint, max(diffuse, vec3(0.0)), spec_tint, max(hot.f0_perp, hot.f0_para),
                    arch_diff, arch_n, arch_rough, arch_f0, arch_f90);
            }
            else
            {
                arch_pbr_eval(
                    arch_quality, hot.astra_prof, (hot.flags & PBR_MAT_ALPHA_TESTED) != 0u,
                    has_albedo, hot.albedo_slot,
                    has_normal, hot.normal_slot, is_dx_tan, senv_bump_rgb, nuv, ndx, ndy, bump_var,
                    is_hero_cad_relief, is_hero_cad_relief ? hot.orm_slot : 0u,
                    has_spec_flag,
                    base_uv, ctx.dst_dx, ctx.dst_dy, ctx.has_derivs,
                    false, mat4x3(1.0),
                    ctx.world_pos, ctx.eye, ctx.view_dir, ctx.geo_n, shaded,
                    ctx.tbn, ctx.dpx, ctx.dpy, ctx.dnx, ctx.dny, max(ctx.cone_width, 1.0e-5),
                    t0.rgb, max(diffuse, vec3(0.0)), max(emission, vec3(0.0)),
                    raw_mask, hot.f0_perp, hot.f0_para, hot.base_roughness, cur_r, cur_refl, is_conductor, spec_tint, hot.finish_flags,
                    arch_diff, arch_n, arch_rough, arch_f0, arch_f90);
            }

            if (!surf.foliage && (ch_flags & PBR_CHAN_HAS_COAT) != 0u && cold.clearcoat_or_trans > 0.001)
                pbr_fold_coat(cold.clearcoat_or_trans, arch_diff, arch_f0, arch_rough, arch_f90);

            vec3 final_arch_n = normalize(arch_n);
            if (!ctx.is_primary)
            {
                vec3 bumped = final_arch_n * (dot(final_arch_n, ctx.flat_n) < 0.0 ? -1.0 : 1.0);
                final_arch_n = dot(bumped, bumped) > 0.5 ? normalize(bumped) : ctx.geo_n;
                if (dot(final_arch_n, ctx.view_dir) <= 0.0)
                    final_arch_n = ctx.flat_n;
            }

            surf.diffuse = max(arch_diff, vec3(0.0));
            surf.f0 = clamp(arch_f0, vec3(0.0), vec3(1.0));
            surf.f90 = clamp(arch_f90, vec3(0.0), vec3(1.0));
            surf.emission = max(emission, vec3(0.0));
            surf.normal = final_arch_n;
            surf.roughness = clamp(arch_rough, 0.0, 1.0);
            surf.toksvig_a2 = 0.0;
            surf.aux_weight = surf.foliage
                ? ((cold.clearcoat_or_trans > 0.001) ? clamp(cold.clearcoat_or_trans, 0.0, 0.50) : 0.16)
                : 0.0;
            surf.disable_toksvig = true;
            return surf;
        }
#endif

        // Unified close-range micro-rock detail when is_primary && PBR_MAT_ALLOW_MICRO_ROCK
#ifdef MATERIAL_RELIEF_GLSL
        if (ctx.is_primary && ctx.has_derivs &&
            (hot.flags & PBR_MAT_ALLOW_MICRO_ROCK) != 0u && has_albedo)
        {
            env_apply_micro_rock_slot(hot.albedo_slot, ctx.world_pos, ctx.eye, ctx.geo_n,
                ctx.dpx, ctx.dpy, ctx.dst_dx, ctx.dst_dy, shaded, diffuse);
        }
#endif

        // Primary screen-space Toksvig normal variance (Kaplanyan-Hill)
        float toksvig_a2 = 0.0;
        if (ctx.is_primary && ctx.has_derivs)
        {
#ifdef SCENERY_DISPATCH_FRAGMENT
            toksvig_a2 = pbr_toksvig_quad(shaded);
#else
            vec3 dnx = ctx.dnx;
            vec3 dny = ctx.dny;
            if (has_normal && (hot.flags & (PBR_MAT_IS_DYNAMIC_MIRROR | PBR_MAT_BUMP_IS_SPEC_MASK)) == 0u &&
                dot(ndx, ndx) + dot(ndy, ndy) > 0.0)
            {
                vec4 bx_t = pbr_texel(hot.normal_slot, nuv + ndx, ndx, ndy, false);
                vec4 by_t = pbr_texel(hot.normal_slot, nuv + ndy, ndx, ndy, false);
                vec3 nx, ny;
                if (is_dx_tan)
                {
                    nx = pbr_decode_dx_normal_tbn(bx_t.rgb, ctx.tbn, ctx.geo_n);
                    ny = pbr_decode_dx_normal_tbn(by_t.rgb, ctx.tbn, ctx.geo_n);
                }
                else
                {
                    vec3 bx_v = ctx.tbn * (2.0 * bx_t.rgb - 1.0);
                    vec3 by_v = ctx.tbn * (2.0 * by_t.rgb - 1.0);
                    nx = dot(bx_v, bx_v) > 1.0e-8 ? normalize(bx_v) : ctx.geo_n;
                    ny = dot(by_v, by_v) > 1.0e-8 ? normalize(by_v) : ctx.geo_n;
                }
                dnx += (nx - shaded);
                dny += (ny - shaded);
            }
            float dx2 = dot(dnx, dnx);
            float dy2 = dot(dny, dny);
            toksvig_a2 = (!isnan(dx2) && !isnan(dy2) && !isinf(dx2) && !isinf(dy2))
                ? clamp(0.25 * (dx2 + dy2), 0.0, 0.24) : 0.0;
#endif
        }

        // Reflectance (F0 / F90) + curated reflectance + curated spec_tint
        float spec_base_mask = ((ch_flags & PBR_CHAN_IGNORE_BASE_A_SPEC) != 0u) ? 1.0 : mask;
        vec3 env_mask_gamma = vec3(spec_base_mask * bump_alpha);
        if (bump_is_spec)
            env_mask_gamma *= bump_spec.rgb;
        vec3 env_mask = pow(clamp(env_mask_gamma, 0.0, 1.0), vec3(2.2));
        vec3 f0 = ((hot.flags & PBR_MAT_HAS_SPECULAR) != 0u)
            ? clamp(hot.f0_perp * env_mask, vec3(0.0), vec3(1.0))
            : vec3(0.0);
        vec3 f90 = any(greaterThan(f0, vec3(0.0))) ? env_mask : vec3(0.0);
        float cur_refl = ((hot.flags & PBR_MAT_HAS_CURATED_REFL) != 0u) ? hot.curated_refl : -1.0;
        if (cur_refl >= 0.0)
            pbr_apply_reflectance(cur_refl, is_conductor, f0, f90, env_mask, -1.0, f0, f90);
        if ((hot.flags & PBR_MAT_HAS_SPEC_TINT) != 0u && hot.spec_tint.a > 0.0)
        {
            float m_f0 = max(max(f0.r, max(f0.g, f0.b)), max(cur_refl, 0.90));
            f0 = clamp(hot.spec_tint.rgb * m_f0, vec3(0.0), vec3(1.0));
            f90 = mix(vec3(1.0), hot.spec_tint.rgb, 0.30);
        }

        // Direct roughness_of(r^2, bump_var) — zero env_base_a2_q inverse hack
        float final_r;
        if ((hot.flags & PBR_MAT_IS_DYNAMIC_MIRROR) != 0u)
        {
            final_r = 0.0;
        }
        else if ((hot.flags & PBR_MAT_HAS_CURATED_ROUGH) != 0u && hot.curated_rough >= 0.0)
        {
            float cr = pt_finish(hot.finish_flags, clamp(hot.curated_rough, 0.0, 1.0), env_mask.r);
            final_r = pbr_roughness_of(cr * cr, bump_var);
        }
        else if (hot.base_roughness >= 0.999)
        {
            final_r = 1.0;
        }
        else
        {
            float br = clamp(hot.base_roughness, 0.0, 1.0);
            final_r = pbr_roughness_of(br * br, bump_var);
        }

        vec3 final_n = normalize(shaded);
        if (!ctx.is_primary)
        {
            vec3 bumped = final_n * (dot(final_n, ctx.flat_n) < 0.0 ? -1.0 : 1.0);
            final_n = dot(bumped, bumped) > 0.5 ? normalize(bumped) : ctx.geo_n;
            if (dot(final_n, ctx.view_dir) <= 0.0)
                final_n = ctx.flat_n;
        }

        if (!surf.foliage && (ch_flags & PBR_CHAN_HAS_COAT) != 0u && cold.clearcoat_or_trans > 0.001)
            pbr_fold_coat(cold.clearcoat_or_trans, diffuse, f0, final_r, f90);

        surf.diffuse = max(diffuse, vec3(0.0));
        surf.f0 = clamp(f0, vec3(0.0), vec3(1.0));
        surf.f90 = clamp(f90, vec3(0.0), vec3(1.0));
        surf.emission = max(emission, vec3(0.0));
        surf.normal = final_n;
        surf.roughness = clamp(final_r, 0.0, 1.0);
        surf.toksvig_a2 = toksvig_a2;
        surf.aux_weight = surf.foliage
            ? ((cold.clearcoat_or_trans > 0.001) ? clamp(cold.clearcoat_or_trans, 0.0, 0.50) : 0.16)
            : 0.0;
        return surf;
    }
#endif // !PBR_EVAL_MODEL_ONLY

    // ===== 3. PBR_DOMAIN_SOSO & PBR_DOMAIN_SENV_ON_MODEL =====
#ifndef PBR_EVAL_BSP_ONLY
    if (hot.domain == PBR_DOMAIN_SOSO || hot.domain == PBR_DOMAIN_SENV_ON_MODEL)
    {
        bool env_on_model      = (hot.domain == PBR_DOMAIN_SENV_ON_MODEL);
        bool detail_after_refl = (hot.subtype & 1u) != 0u;
        uint det_fn            = hot.combiner & 3u;
        uint mask_kind         = (hot.combiner >> 2u) & 15u;
        bool has_albedo        = (hot.flags & PBR_MAT_HAS_ALBEDO_MAP) != 0u;
        bool has_detail        = (hot.flags & PBR_MAT_HAS_DETAIL_MAP) != 0u;
        bool has_multi         = (hot.flags & PBR_MAT_HAS_MULTI_MAP) != 0u;
        bool has_normal        = (hot.flags & PBR_MAT_HAS_NORMAL_MAP) != 0u;
        bool has_orm           = (hot.flags & PBR_MAT_HAS_ORM_MAP) != 0u;
        bool orm_is_synth      = has_orm && ((hot.flags & PBR_MAT_ORM_IS_SYNTH) != 0u);
        bool rubber_metal      = (hot.flags & PBR_MAT_RUBBER_METAL) != 0u;
#ifdef PBR_EVAL_NO_CHIEF
        const bool is_chief_mp_armor = false;
#else
        bool is_chief_mp_armor = (hot.astra_fam == PT_MAT_SCENERY_FAMILY_CHIEF &&
            hot.astra_prof == PT_CHIEF_PROF_ARMOR_MP);
#endif

        PbrMatCold cold = pbr_mat_load_cold(ctx.mat_id);

        vec2 base_scale = vec2(abs(cold.uv_scale_0.x) > 1.0e-4 ? cold.uv_scale_0.x : 1.0,
                               abs(cold.uv_scale_0.y) > 1.0e-4 ? cold.uv_scale_0.y : 1.0);
        vec2 detail_scale = vec2(abs(cold.uv_scale_1.x) > 1.0e-4 ? cold.uv_scale_1.x : 1.0,
                                 abs(cold.uv_scale_1.y) > 1.0e-4 ? cold.uv_scale_1.y : 1.0);
        vec2 detail_ratio = vec2(detail_scale.x / base_scale.x, detail_scale.y / base_scale.y);
        vec2 uv0  = ctx.uv_is_prescaled ? ctx.st : (ctx.st * base_scale);
        vec2 dux0 = ctx.uv_is_prescaled ? ctx.dst_dx : (ctx.dst_dx * base_scale);
        vec2 duy0 = ctx.uv_is_prescaled ? ctx.dst_dy : (ctx.dst_dy * base_scale);
        if ((hot.flags & PBR_MAT_HAS_TEX_ANIM) != 0u && !ctx.uv_pre_animated && ctx.frame_at != 0u)
        {
            uint frame = ctx.frame_at + ctx.mat_id * 8u;
            vec2 off = vec2(uintBitsToFloat(table.words[frame + 1u]), uintBitsToFloat(table.words[frame + 2u]));
            if (table.words[frame + 5u] == 0x4D555631u)
            {
                float c_r = uintBitsToFloat(table.words[frame + 3u]);
                float s_r = uintBitsToFloat(table.words[frame + 4u]);
                vec2 p = uv0 - vec2(0.5);
                uv0 = vec2(p.x * c_r - p.y * s_r, p.x * s_r + p.y * c_r) + vec2(0.5) + off;
                dux0 = vec2(dux0.x * c_r - dux0.y * s_r, dux0.x * s_r + dux0.y * c_r);
                duy0 = vec2(duy0.x * c_r - duy0.y * s_r, duy0.x * s_r + duy0.y * c_r);
            }
            else
                uv0 += off;
        }
#ifndef PBR_EVAL_NO_TRACK4
        if (!env_on_model && !has_albedo && !has_multi)
        {
            if (hot.astra_fam == PT_MAT_SCENERY_FAMILY_ARENA_PROPS && hot.astra_prof <= 1u)
            {
                ar9_lens_eval(ctx, hot, cold, surf);
                return surf;
            }
            if (hot.astra_fam == PT_MAT_SCENERY_FAMILY_FINALE &&
                (hot.astra_prof == 14u || hot.astra_prof == 15u))
            {
                fn9_lens_eval(ctx, hot, cold, surf);
                return surf;
            }
        }
        if (!env_on_model && has_albedo && has_normal && orm_is_synth)
        {
            switch (hot.astra_fam)
            {
            case PT_MAT_SCENERY_FAMILY_SPIRIT:
                if (hot.astra_prof <= 1u && has_multi)
                {
                    sp_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_BUMBLEBEE:
                if (hot.astra_prof <= 6u && has_multi)
                {
                    lp6_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_ELITE:
                if (hot.astra_prof <= 5u || hot.astra_prof == 7u)
                {
                    el_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_GRUNT:
                // The categorical tag already stores the rank mask.
                if (hot.astra_prof <= 3u)
                {
                    gr_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_FLOOD:
                if (hot.astra_prof <= 3u)
                {
                    fl_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_HUNTER:
                if (hot.astra_prof <= 4u && has_multi)
                {
                    hu_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case 31u:
                if (hot.astra_prof <= 11u)
                {
                    uint profile = hot.astra_prof;
                    vec3 tc = cw_coord(profile, uv0, dux0, duy0, false);
                    vec2 at = cw_coord(profile, uv0, dux0, duy0, true).xy;
                    vec4 orm = textureLod(hit_textures[nonuniformEXT(hot.orm_slot)], tc.xy, tc.z);
                    uint tag = uint(round(255.0 * pbr_texel(hot.orm_slot, at, vec2(0.0), vec2(0.0), true).a));
                    cw_finish(profile, pbr_texel(hot.albedo_slot, uv0, dux0, duy0, false).rgb, orm, tag,
                        ctx.inst_si, cold.emission_scale, surf.diffuse, surf.f0, surf.f90, surf.emission, surf.roughness);
                    vec4 nd = vec4(0.,0.,1.,.5);
                    if (!secondary_diffuse || profile >= 9u)
                        nd = textureLod(hit_textures[nonuniformEXT(hot.normal_slot)], tc.xy, tc.z);
                    cw_shell(profile, tag, nd.a, clamp(dot(ctx.geo_n, ctx.view_dir),0.,1.),
                             surf.diffuse, surf.f0, surf.f90);
                    surf.authored_rough = true;
                    surf.disable_toksvig = true;
                    if (!secondary_diffuse)
                    {
                        vec3 raw = nd.rgb;
                        vec3 wn = ctx.has_derivs
                            ? pbr_decode_dx_normal_derivs(raw, ctx.geo_n, ctx.dpx, ctx.dpy, dux0, duy0, ctx.tbn)
                            : pbr_decode_dx_normal_tbn(raw, ctx.tbn, ctx.geo_n);
                        if (dot(wn, ctx.flat_n) < 0.0) wn = -wn;
                        surf.normal = dot(wn, ctx.view_dir) > 0.0 ? wn : ctx.flat_n;
                    }
                    return surf;
                }
                break;
            case 32u:
                if (hot.astra_prof <= 3u)
                {
                    uint profile = hot.astra_prof;
                    vec3 tc = ma_coord(profile, uv0, dux0, duy0, false);
                    vec2 at = ma_coord(profile, uv0, dux0, duy0, true).xy;
                    vec4 orm = textureLod(hit_textures[nonuniformEXT(hot.orm_slot)], tc.xy, tc.z);
                    uint tag = uint(round(255.0 * pbr_texel(hot.orm_slot, at, vec2(0.0), vec2(0.0), true).a));
                    vec4 norm_s = !secondary_diffuse
                        ? textureLod(hit_textures[nonuniformEXT(hot.normal_slot)], tc.xy, tc.z)
                        : vec4(0.5, 0.5, 1.0, 0.5);
                    ma_finish(profile, pbr_texel(hot.albedo_slot, uv0, dux0, duy0, false).rgb, orm, tag, norm_s.a,
                        ctx.inst_si, cold.emission_scale, surf.diffuse, surf.f0, surf.f90, surf.emission, surf.roughness);
                    surf.authored_rough = true;
                    surf.disable_toksvig = true;
                    if (!secondary_diffuse)
                    {
                        vec3 raw = norm_s.rgb;
                        vec3 wn = ctx.has_derivs
                            ? pbr_decode_dx_normal_derivs(raw, ctx.geo_n, ctx.dpx, ctx.dpy, dux0, duy0, ctx.tbn)
                            : pbr_decode_dx_normal_tbn(raw, ctx.tbn, ctx.geo_n);
                        if (dot(wn, ctx.flat_n) < 0.0) wn = -wn;
                        surf.normal = dot(wn, ctx.view_dir) > 0.0 ? wn : ctx.flat_n;
                    }
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_FORERUNNER:
                if (hot.astra_prof <= 1u && has_multi)
                {
                    fr_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_FLOOD_FORMS:
                if (hot.astra_prof <= 3u && (has_multi || hot.astra_prof == 3u))
                {
                    ff_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_CAPTAIN:
                if (hot.astra_prof <= 3u && (has_multi || hot.astra_prof == 1u || hot.astra_prof == 3u))
                {
                    ck_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_COV_GEAR:
                if (hot.astra_prof <= 3u && (has_multi || hot.astra_prof == 3u))
                {
                    cg6_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_FP_HANDS:
                if (hot.astra_prof <= 2u && has_multi)
                {
                    fh7_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_MAGNUM:
                if (hot.astra_prof <= 5u && (has_multi || hot.astra_prof >= 4u || hot.astra_prof == 1u || hot.astra_prof == 2u))
                {
                    mg7_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_UNSC_ARSENAL:
                if (hot.astra_prof <= 15u && (has_multi || hot.astra_prof >= 14u || hot.astra_prof == 11u || hot.astra_prof == 12u))
                {
                    ua7_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_SPECIALS:
                if (hot.astra_prof <= 8u && (has_multi || hot.astra_prof == 3u || hot.astra_prof == 6u))
                {
                    sp8_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_OBJECTIVES:
                if (hot.astra_prof <= 17u && (has_multi || hot.astra_prof == 7u))
                {
                    ob8_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_LANDMARKS:
                if (hot.astra_prof <= 15u && (has_multi || hot.astra_prof == 7u || hot.astra_prof == 12u || hot.astra_prof == 13u || hot.astra_prof == 14u || hot.astra_prof == 15u))
                {
                    lm8_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_SHIP_INTERIORS:
                if (hot.astra_prof <= 5u && (has_multi || hot.astra_prof == 4u))
                {
                    sh9_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            case PT_MAT_SCENERY_FAMILY_FINALE:
                if (hot.astra_prof <= 13u && (has_multi || hot.astra_prof == 6u ||
                    hot.astra_prof == 9u || hot.astra_prof == 13u))
                {
                    fn9_eval(ctx, hot, cold, uv0, dux0, duy0, secondary_diffuse, surf);
                    return surf;
                }
                break;
            default:
                break;
            }
        }
#endif // !PBR_EVAL_NO_TRACK4
        vec2 uv1  = ctx.uv_is_prescaled ? (ctx.st * detail_ratio) : (ctx.st * detail_scale);
        vec2 dux1 = ctx.uv_is_prescaled ? (ctx.dst_dx * detail_ratio) : (ctx.dst_dx * detail_scale);
        vec2 duy1 = ctx.uv_is_prescaled ? (ctx.dst_dy * detail_ratio) : (ctx.dst_dy * detail_scale);

        vec4 b0 = vec4(1.0);
        vec4 b1 = (det_fn == 1u) ? vec4(1.0) : vec4(0.5, 0.5, 0.5, 1.0);
        vec4 b2 = vec4(0.0);
        vec4 orm_tex = vec4(1.0, 0.0, 0.0, 0.0);
        vec3 norm_rgb = vec3(0.5, 0.5, 1.0);
        bool has_norm_rgb = false;
        float norm_a = 0.5;
        vec3 shaded = ctx.geo_n;
        float cavity = 1.0;
        float pom_depth = cold.pom_depth;
        float mr_rough = hot.base_roughness;
        bool has_relief = false;

#ifdef MATERIAL_RELIEF_GLSL
        bool want_relief = ctx.is_primary && ctx.has_derivs && !env_on_model &&
            (hot.astra_fam != PT_MAT_SCENERY_FAMILY_CHIEF) &&
            ((hot.flags & (PBR_MAT_HAS_RELIEF | PBR_MAT_RUBBER_METAL)) != 0u);
        if (want_relief)
        {
            ModelReliefResult mr = model_eval_relief_pbr(
                hot.albedo_slot, hot.detail_slot, hot.multi_slot, hot.normal_slot, hot.orm_slot,
                has_albedo, has_detail, has_multi, has_normal, has_orm, orm_is_synth,
                base_scale, detail_scale, hot.base_roughness,
                cold.pom_depth, cold.relief_bump, cold.relief_ao, rubber_metal,
                env_on_model, true,
                uv0, uv1, dux0, duy0, dux1, duy1,
                ctx.dpx, ctx.dpy, ctx.world_pos, ctx.eye, ctx.geo_n, ctx.tbn);
            b0 = mr.b0;
            b1 = mr.b1;
            b2 = mr.mp_tex;
            orm_tex = mr.orm_tex;
            shaded = mr.shaded;
            cavity = mr.cavity;
            pom_depth = mr.pom_depth;
            mr_rough = mr.roughness;
            has_relief = mr.has_relief;
        }
        else
#endif
        {
            if (has_albedo)
                b0 = pbr_texel(hot.albedo_slot, uv0, dux0, duy0, false);
            if (has_detail && !(secondary_diffuse && !env_on_model && det_fn != 1u))
                b1 = pbr_texel(hot.detail_slot, uv1, dux1, duy1, false);
            // Sample multi_slot ONLY if PBR_MAT_HAS_MULTI_MAP (else vec4(0.0) with zero TMU fetch!)
            if (has_multi)
                b2 = pbr_texel(hot.multi_slot, uv0, dux0, duy0, false);
            if (has_orm)
            {
                orm_tex = pbr_texel(hot.orm_slot, uv0, dux0, duy0, false);
                mr_rough = orm_tex.g;
            }
            if (has_normal && (!secondary_diffuse || is_chief_mp_armor))
            {
                vec4 n_tex = pbr_texel(hot.normal_slot, uv0, dux0, duy0, false);
                norm_rgb = n_tex.rgb;
                has_norm_rgb = true;
                norm_a = n_tex.a;
                if (!secondary_diffuse)
                {
                    vec3 n_rgb = n_tex.rgb;
                    shaded = ctx.has_derivs
                        ? pbr_decode_dx_normal_derivs(n_rgb, ctx.geo_n, ctx.dpx, ctx.dpy, dux0, duy0, ctx.tbn)
                        : pbr_decode_dx_normal_tbn(n_rgb, ctx.tbn, ctx.geo_n);
                    if (orm_is_synth)
                    {
                        float ndv = dot(ctx.geo_n, ctx.view_dir);
                        float sdv = dot(shaded, ctx.view_dir);
                        if (sdv < 0.08 && ndv > 0.0)
                            shaded = normalize(shaded + ctx.view_dir * (0.08 - sdv) + ctx.geo_n * 0.05);
                    }
                }
            }
        }

        // Model combiner (exact PT parity with material_model_at, using pre-linearized hot.f0_perp/f0_para)
        uint ch_flags = cold.channel_flags;
        bool is_conductor = (hot.flags & PBR_MAT_IS_CONDUCTOR) != 0u;
        float r1_b = env_on_model
            ? (((ch_flags & PBR_CHAN_IGNORE_BASE_A_SPEC) != 0u) ? 1.0 : (b0.a * b1.a))
            : (((ch_flags & PBR_CHAN_IGNORE_MULTI_R_SPEC) != 0u) ? 0.0 : b2.r);
        // For Multiplayer Chief R15 armor, inst_cc is applied strictly through the R15 paint mask
        // (never through stock b2.b, preventing double-tint or bleed onto undersuit/lamps/gutter).
        float r0a_blue = is_chief_mp_armor ? 0.0 : b2.b;
        vec3 glow = pbr_reg(vec3(b2.g) * ctx.inst_si);
        vec3 tint = pbr_reg((1.0 - r0a_blue) * vec3(1.0) + r0a_blue * ctx.inst_cc);
        glow = pbr_reg(glow * tint);

        vec3 base_c = b0.rgb;
        vec3 factor = vec3(1.0);
        vec3 offset = vec3(0.0);
        if (has_detail)
        {
            float dmask = (mask_kind == 0u) ? 1.0
                : (mask_kind == 1u) ? (1.0 - b2.r)
                : (mask_kind == 2u) ? b2.r
                : (mask_kind == 3u) ? (1.0 - b2.g)
                : (mask_kind == 4u) ? b2.g
                : (mask_kind == 5u) ? (1.0 - b2.b)
                : (mask_kind == 6u) ? b2.b
                : (mask_kind == 7u) ? (1.0 - b2.a)
                : b2.a;
            float neutral = (det_fn == 1u) ? 1.0 : 0.5;
            vec3 detail = pbr_reg((1.0 - dmask) * vec3(neutral) + dmask * b1.rgb);
            if (!detail_after_refl)
            {
                base_c = pbr_model_detail(det_fn, b0.rgb, detail);
            }
            else if (det_fn == 0u)
                factor = 2.0 * detail;
            else if (det_fn == 1u)
                factor = detail;
            else
                offset = 2.0 * detail - 1.0;
        }

        vec3 albedo_gamma = clamp(base_c * tint * factor + offset, 0.0, 1.0);
        vec3 emission_gamma = base_c * glow * factor;
        vec3 diffuse = pow(albedo_gamma, vec3(2.2));
        vec3 emission = sign(emission_gamma) * pow(abs(emission_gamma), vec3(2.2));
        float glow_cov = clamp(max(glow.r, max(glow.g, glow.b)), 0.0, 1.0);
        diffuse *= (1.0 - glow_cov * 0.90);
        if ((hot.flags & PBR_MAT_HAS_RADIOSITY_EMIT) != 0u && any(greaterThan(cold.emit_rad, vec3(0.0))))
        {
            float base_mx = max(base_c.r, max(base_c.g, base_c.b));
            float em_pat = smoothstep(0.015, 0.075, base_mx) * (has_multi ? glow_cov : 1.0);
            emission = max(cold.emit_rad, vec3(0.0)) * em_pat;
        }
        else
            emission = max(emission * 2.2 * max(cold.emission_scale, 0.0), vec3(0.0));

        vec3 spec_scale = pow(max(vec3(r1_b) * factor, vec3(0.0)), vec3(2.2));
        vec3 specular = clamp(hot.f0_perp * spec_scale, vec3(0.0), vec3(1.0));
        vec3 grazing  = clamp(hot.f0_para * spec_scale, vec3(0.0), vec3(1.0));

        vec3 raw_model_diffuse = diffuse;

        // Track 4 ORM_IS_SYNTH & MCC HAS_ORM_MAP identically in primary & secondary
        if (orm_is_synth)
            pbr_apply_synth_pbr(orm_tex, diffuse, specular, grazing, emission);
        else if (has_orm)
            pbr_apply_orm(orm_tex, diffuse, specular, grazing, emission);

        float spec_mask = r1_b;
        if (has_relief)
        {
            float mirror_keep = smoothstep(0.84, 0.96, b2.r);
            float cav = mix(cavity, 1.0, mirror_keep);
            diffuse *= cav;
            specular *= mix(1.0, cav, 0.65);
            grazing *= mix(1.0, cav, 0.65);
            float d_luma = dot(max(b1.rgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
            float detail_mod = mix(clamp(0.84 + 0.32 * d_luma, 0.72, 1.16), 1.0, mirror_keep);
            spec_mask *= mix(1.0, cav, 0.70) * detail_mod;
            if (pom_depth >= 0.015)
            {
                specular = max(specular, vec3(0.028 * cavity));
                grazing = max(grazing, vec3(0.35 * cavity));
            }
        }
        if (orm_is_synth)
            spec_mask = clamp(mix(0.20, 1.0, smoothstep(0.0, 0.35, orm_tex.b)) *
                mix(1.0, clamp(orm_tex.r, 0.0, 1.0), 0.50), 0.0, 1.0);
        else if (has_orm)
            spec_mask = clamp(max(spec_mask, clamp(orm_tex.b * 2.0, 0.0, 1.0)) *
                mix(1.0, clamp(orm_tex.r, 0.0, 1.0), 0.50), 0.0, 1.0);

        // Primary screen-space Toksvig normal variance (Kaplanyan-Hill)
        float toksvig_a2 = 0.0;
        if (ctx.is_primary && ctx.has_derivs)
        {
#ifdef SCENERY_DISPATCH_FRAGMENT
            toksvig_a2 = pbr_toksvig_quad(shaded);
#else
            vec3 dnx = ctx.dnx;
            vec3 dny = ctx.dny;
            if (has_normal && dot(dux0, dux0) + dot(duy0, duy0) > 0.0)
            {
                vec3 n_c_rgb = has_norm_rgb ? norm_rgb : pbr_texel(hot.normal_slot, uv0, dux0, duy0, false).rgb;
                vec3 n_c = pbr_decode_dx_normal_tbn(n_c_rgb, ctx.tbn, ctx.geo_n);
                vec3 n_x = pbr_decode_dx_normal_tbn(pbr_texel(hot.normal_slot, uv0 + dux0, dux0, duy0, false).rgb, ctx.tbn, ctx.geo_n);
                vec3 n_y = pbr_decode_dx_normal_tbn(pbr_texel(hot.normal_slot, uv0 + duy0, dux0, duy0, false).rgb, ctx.tbn, ctx.geo_n);
                dnx += (n_x - n_c);
                dny += (n_y - n_c);
            }
            float dx2 = dot(dnx, dnx);
            float dy2 = dot(dny, dny);
            toksvig_a2 = (!isnan(dx2) && !isnan(dy2) && !isinf(dx2) && !isinf(dy2))
                ? clamp(0.25 * (dx2 + dy2), 0.0, 0.24) : 0.0;
            if (has_relief && !has_normal)
            {
                float uv_fp = max(length(dux0), length(duy0));
                float rel_w = clamp(max(smoothstep(0.0015, 0.018, uv_fp),
                                        smoothstep(0.003, 0.035, ctx.cone_width)), 0.0, 1.0);
                vec3 rel_dn = shaded - ctx.geo_n;
                float rel_a2 = toksvig_a2 + 0.35 * dot(rel_dn, rel_dn) * rel_w;
                toksvig_a2 = (!isnan(rel_a2) && !isinf(rel_a2)) ? clamp(rel_a2, 0.0, 0.24) : toksvig_a2;
            }
#endif
        }

        surf.authored_rough = has_orm;
        float mat_foliage_trans = surf.foliage
            ? ((cold.clearcoat_or_trans > 0.001) ? clamp(cold.clearcoat_or_trans, 0.0, 0.50) : 0.16)
            : 0.0;

#ifdef ARCH_PBR_GLSL
        if (hot.astra_fam == PT_MAT_SCENERY_FAMILY_ARCH &&
            (hot.flags & PBR_MAT_IS_DYNAMIC_MIRROR) == 0u &&
            (ctx.is_primary || ctx.is_specular_path))
        {
            int arch_quality = ctx.is_primary ? 2 : 1;
            bool has_spec_flag = (hot.flags & PBR_MAT_HAS_SPECULAR) != 0u;
            float raw_mask = env_on_model
                ? clamp(r1_b, 0.0, 1.0)
                : ((has_multi && (ch_flags & PBR_CHAN_IGNORE_MULTI_R_SPEC) == 0u)
                    ? clamp(b2.r, 0.0, 1.0) : (has_spec_flag ? 0.72 : 0.0));
            float cur_r = ((hot.flags & PBR_MAT_HAS_CURATED_ROUGH) != 0u) ? hot.curated_rough : -1.0;
            float cur_refl = ((hot.flags & PBR_MAT_HAS_CURATED_REFL) != 0u) ? hot.curated_refl : -1.0;
            vec4 spec_tint = ((hot.flags & PBR_MAT_HAS_SPEC_TINT) != 0u) ? hot.spec_tint : vec4(0.0);

            vec3 arch_diff, arch_n, arch_f0, arch_f90;
            float arch_rough;
            bool is_hero_synth_albedo = orm_is_synth && has_normal && hot.orm_slot != 0u &&
                ((ch_flags & PBR_CHAN_SYNTH_ALBEDO) != 0u);
            bool is_hero_cad_relief   = orm_is_synth && has_normal && hot.orm_slot != 0u &&
                !is_hero_synth_albedo;
            if (is_hero_synth_albedo)
            {
                arch_hero_bsp_eval(
                    arch_quality, hot.astra_prof,
                    (hot.flags & PBR_MAT_ALPHA_TESTED) != 0u,
                    has_albedo, hot.albedo_slot,
                    hot.normal_slot, hot.orm_slot,
                    uv0, dux0, duy0, ctx.has_derivs,
                    ctx.world_pos, ctx.eye, ctx.view_dir, ctx.geo_n,
                    ctx.tbn, ctx.dpx, ctx.dpy, ctx.dnx, ctx.dny, max(ctx.cone_width, 1.0e-5),
                    hot.base_tint, max(diffuse, vec3(0.0)), spec_tint, max(hot.f0_perp, hot.f0_para),
                    arch_diff, arch_n, arch_rough, arch_f0, arch_f90);
            }
            else
            {
                arch_pbr_eval(
                    arch_quality, hot.astra_prof, (hot.flags & PBR_MAT_ALPHA_TESTED) != 0u,
                    has_albedo, hot.albedo_slot,
                    has_normal, hot.normal_slot, true, norm_rgb, uv0, dux0, duy0, 0.0,
                    is_hero_cad_relief, is_hero_cad_relief ? hot.orm_slot : 0u,
                    has_spec_flag,
                    uv0, dux0, duy0, ctx.has_derivs,
                    ctx.has_local, ctx.to_world,
                    ctx.world_pos, ctx.eye, ctx.view_dir, ctx.geo_n, shaded,
                    ctx.tbn, ctx.dpx, ctx.dpy, ctx.dnx, ctx.dny, max(ctx.cone_width, 1.0e-5),
                    b0.rgb, max(diffuse, vec3(0.0)), max(emission, vec3(0.0)),
                    raw_mask, hot.f0_perp, hot.f0_para, hot.base_roughness, cur_r, cur_refl, is_conductor, spec_tint, hot.finish_flags,
                    arch_diff, arch_n, arch_rough, arch_f0, arch_f90);
            }

            if (!surf.foliage && (ch_flags & PBR_CHAN_HAS_COAT) != 0u && cold.clearcoat_or_trans > 0.001)
                pbr_fold_coat(cold.clearcoat_or_trans, arch_diff, arch_f0, arch_rough, arch_f90);

            vec3 final_arch_n = normalize(arch_n);
            if (!ctx.is_primary)
            {
                vec3 bumped = final_arch_n * (dot(final_arch_n, ctx.flat_n) < 0.0 ? -1.0 : 1.0);
                final_arch_n = dot(bumped, bumped) > 0.5 ? normalize(bumped) : ctx.geo_n;
                if (dot(final_arch_n, ctx.view_dir) <= 0.0)
                    final_arch_n = ctx.flat_n;
            }

            surf.diffuse = max(arch_diff, vec3(0.0));
            surf.f0 = clamp(arch_f0, vec3(0.0), vec3(1.0));
            surf.f90 = clamp(arch_f90, vec3(0.0), vec3(1.0));
            surf.emission = max(emission, vec3(0.0));
            surf.normal = final_arch_n;
            surf.roughness = clamp(arch_rough, 0.0, 1.0);
            surf.toksvig_a2 = 0.0;
            surf.aux_weight = mat_foliage_trans;
            surf.disable_toksvig = true;
            return surf;
        }
#endif

        // Astra procedural study dispatch with TRUE raw b0, b2, orm (zero fake b2 hacks!)
#ifdef SCENERY_DISPATCH_GLSL
        if (hot.astra_fam != PT_MAT_SCENERY_FAMILY_NONE)
        {
            ScenerySurfaceIn sc_in;
            sc_in.sc_fam = hot.astra_fam;
            sc_in.sc_prof = int(hot.astra_prof);
            sc_in.quality = (ctx.is_primary || (ctx.is_specular_path && ctx.cone_width < 0.035)) ? 2 : 1;
            sc_in.has_derivs = ctx.has_derivs;
            sc_in.has_local = ctx.has_local;
            sc_in.has_local_geo = ctx.has_local_geo;
            sc_in.has_bind_pos = ctx.has_bind_pos;
            sc_in.has_orm = has_orm;
            sc_in.has_synth_pbr = orm_is_synth;
            sc_in.is_fp = ctx.is_primary && ctx.is_fp;
            sc_in.is_secondary = false;
            sc_in.foliage_in = surf.foliage;
            sc_in.foliage_trans_in = mat_foliage_trans;
            sc_in.world_pos = ctx.world_pos;
            sc_in.local_pos = ctx.local_pos;
            sc_in.bind_pos = ctx.has_bind_pos ? ctx.bind_pos : ctx.local_pos;
            sc_in.local_geo_n = ctx.local_geo_n;
            sc_in.to_world = ctx.to_world;
            sc_in.face_n = ctx.geo_n;
            sc_in.flat_n = ctx.flat_n;
            sc_in.shaded_n = normalize(shaded);
            sc_in.eye_pos = ctx.eye;
            sc_in.view_dir = ctx.view_dir;
            sc_in.tbn_t = ctx.tbn[0];
            sc_in.tbn_b = ctx.tbn[1];
            sc_in.dpx = ctx.dpx;
            sc_in.dpy = ctx.dpy;
            sc_in.dnx = ctx.dnx;
            sc_in.dny = ctx.dny;
            // R3 builds a new lid in a fixed 256 chart. SOSO animation belongs
            // to the source bitmap, never to the molded cross or its side walls.
            bool molded_lid = hot.astra_fam == PT_MAT_SCENERY_FAMILY_PICKUPS && hot.astra_prof == 0u;
            sc_in.uv = molded_lid ? ctx.st : uv0;
            sc_in.dux = molded_lid ? ctx.dst_dx : dux0;
            sc_in.duy = molded_lid ? ctx.dst_dy : duy0;
            sc_in.px = max(ctx.cone_width, 1.0e-5);
            float sc_ground_h = ctx.ground_h;
            if (ctx.rock_ground_plane.w != 0.0 ||
                dot(ctx.rock_ground_plane.xyz, ctx.rock_ground_plane.xyz) > 0.5)
            {
                sc_ground_h = dot(ctx.world_pos, ctx.rock_ground_plane.xyz) + ctx.rock_ground_plane.w;
            }
            sc_in.ground_h = sc_ground_h;
            sc_in.b0 = b0;
            sc_in.b2 = b2;
            sc_in.orm = orm_tex;
            sc_in.norm_a = norm_a;
            sc_in.raw_diffuse = max(raw_model_diffuse, vec3(0.0));
            sc_in.diffuse = max(diffuse, vec3(0.0));
            sc_in.specular = specular;
            sc_in.grazing = grazing;
            sc_in.emission = emission;
            sc_in.roughness = clamp(mr_rough, 0.0, 1.0);
            sc_in.b2_mask = b2.r;
            sc_in.b2_detail = b2.b;
            sc_in.ill_rgb = glow;
            sc_in.has_vertex_ao = ctx.has_vertex_ao;
            sc_in.vertex_ao = ctx.vertex_ao;
            sc_in.has_osnm_uv = ctx.has_osnm_uv;
            sc_in.osnm_slot = ctx.osnm_slot;
            sc_in.osnm_uv = ctx.osnm_uv;
            sc_in.osnm_dux = ctx.osnm_dux;
            sc_in.osnm_duy = ctx.osnm_duy;
#ifndef SCENERY_DISPATCH_FRAGMENT
            sc_in.has_albedo = has_albedo;
            sc_in.albedo_slot = hot.albedo_slot;
#endif

            ScenerySurfaceOut sc_out;
            if (scenery_dispatch_model(sc_in, sc_out))
            {
#ifndef PBR_EVAL_NO_CHIEF
                if (is_chief_mp_armor)
                {
                    pbr_apply_chief_mp_paint_primary(uv0, sc_in.bind_pos, sc_in.has_bind_pos,
                        orm_is_synth, norm_a, ctx.inst_cc, sc_out.diffuse, sc_out.f0, sc_out.emission);
                }
#endif
#ifdef SCENERY_DISPATCH_HAS_ACTOR_JACKAL
                if (hot.astra_fam == PT_MAT_SCENERY_FAMILY_JACKAL && has_multi)
                    jackal_rank(hot.astra_prof, b2.b, ctx.inst_cc, sc_out.diffuse, sc_out.f0);
#endif
                vec3 sc_n = ctx.is_primary ? sc_out.normal
                    : (dot(sc_out.normal, ctx.view_dir) <= 0.0 ? ctx.flat_n : sc_out.normal);
                surf.diffuse = max(sc_out.diffuse, vec3(0.0));
                surf.emission = max(sc_out.emission, vec3(0.0));
                surf.normal = sc_n;
                surf.roughness = clamp(sc_out.roughness, 0.0, 1.0);
                surf.f0 = clamp(sc_out.f0, vec3(0.0), vec3(1.0));
                surf.f90 = clamp(sc_out.f90, vec3(0.0), vec3(1.0));
                surf.foliage = sc_out.foliage;
                surf.aux_weight = sc_out.foliage
                    ? clamp(sc_out.foliage_trans, 0.0, 0.50)
                    : clamp(sc_out.skin_sss, 0.0, 1.0);
                // Master Chief R15 with Track 4 synth bake already folds baked Toksvig mip roughness
                // inside actor_chief.glsl; avoid double-Toksvig that pushes undersuit valleys past
                // the 0.55 rough_spec_fold cliff.
#ifdef PBR_EVAL_NO_CHIEF
                bool sc_disable_toksvig = sc_out.disable_toksvig;
#else
                bool sc_disable_toksvig = sc_out.disable_toksvig ||
                    (hot.astra_fam == PT_MAT_SCENERY_FAMILY_CHIEF && orm_is_synth);
#endif
                surf.disable_toksvig = sc_disable_toksvig;
                float sc_toksvig = 0.0;
                if (!sc_disable_toksvig && ctx.is_primary && ctx.has_derivs)
                {
#ifdef SCENERY_DISPATCH_FRAGMENT
                    sc_toksvig = pbr_toksvig_quad(sc_n);
#else
                    float uv_fp = max(length(dux0), length(duy0));
                    float proc_w = clamp(max(smoothstep(0.0015, 0.018, uv_fp),
                                             smoothstep(0.003, 0.035, ctx.cone_width)), 0.0, 1.0);
                    vec3 proc_dn = sc_n - ctx.geo_n;
                    float proc_a2 = 0.35 * dot(proc_dn, proc_dn) * proc_w;
                    float combined = max(toksvig_a2, proc_a2) + 0.25 * min(toksvig_a2, proc_a2);
                    sc_toksvig = (!isnan(combined) && !isinf(combined)) ? clamp(combined, 0.0, 0.24) : 0.0;
#endif
                }
                surf.toksvig_a2 = sc_toksvig;
                return surf;
            }
        }
#endif

        // Default model PBR finalization: reflectance, roughness, cube_r, cube_tint, spec_tint, smask > 0.80 hue F0
        float smask = clamp(spec_mask, 0.0, 1.0);
        float curated_r = ((hot.flags & PBR_MAT_HAS_CURATED_ROUGH) != 0u) ? hot.curated_rough : -1.0;
        float curated_refl = ((hot.flags & PBR_MAT_HAS_CURATED_REFL) != 0u) ? hot.curated_refl : -1.0;

        vec3 f0, f90;
        pbr_apply_reflectance(orm_is_synth ? -1.0 : curated_refl, is_conductor, specular, grazing,
            vec3(-1.0), smask, f0, f90);

        float cube_r = hot.cube_r;
        bool has_refl = hot.base_roughness < 0.5;
        float final_r = clamp(mr_rough, 0.0, 1.0);
        if (orm_is_synth)
        {
            final_r = clamp(orm_tex.g, 0.06, 0.95);
        }
        else if (has_orm)
        {
            float base_r = cube_r > 0.0 ? clamp(cube_r * 0.50, 0.06, 0.24) : 0.12;
            float r_orm = min(final_r * 2.0, 1.0);
            final_r = clamp(sqrt(base_r * base_r + r_orm * r_orm * 0.55), 0.06, 0.95);
            if (curated_r >= 0.0)
                final_r = clamp(curated_r + (final_r - 0.42) * 0.45, max(curated_r * 0.72, 0.06), 0.95);
        }
        else if (final_r > 0.002 && final_r < 0.998)
        {
            if (curated_r >= 0.0)
            {
                if (has_refl)
                {
                    float delta = final_r - 0.28;
                    float scale = mix(1.0, 0.45, smoothstep(0.45, 0.80, curated_r));
                    float satin_r = clamp(curated_r + delta * scale, max(curated_r * 0.78, 0.08), 0.92);
                    float mirror_w = smoothstep(0.22, 0.10, final_r);
                    final_r = mix(satin_r, clamp(final_r, 0.04, satin_r), mirror_w);
                }
                else
                    final_r = clamp(curated_r + (final_r - 0.76), max(curated_r * 0.82, 0.08), 0.96);
            }
        }
        else
        {
            if (final_r == 0.0 && cube_r > 0.0)
                final_r = cube_r;
            final_r = clamp(curated_r >= 0.0 ? curated_r : final_r, 0.0, 1.0);
        }

        // CPU-measured cubemap hue tint
        if (!orm_is_synth && (hot.flags & PBR_MAT_HAS_CUBE_TINT) != 0u && hot.cube_tint.a > 0.0)
        {
            vec3 refl = max(f0, f90);
            float r_mx = max(refl.r, max(refl.g, refl.b));
            float r_mn = min(refl.r, min(refl.g, refl.b));
            float existing_sat = r_mx > 1.0e-4 ? (r_mx - r_mn) / r_mx : 0.0;
            float tint_w = hot.cube_tint.a * (1.0 - smoothstep(0.15, 0.45, existing_sat));
            f0 *= mix(vec3(1.0), hot.cube_tint.rgb, tint_w * 0.65);
            f90 *= mix(vec3(1.0), hot.cube_tint.rgb, tint_w * 0.50);
        }

        // Curated specular_tint
        if ((hot.flags & PBR_MAT_HAS_SPEC_TINT) != 0u && hot.spec_tint.a > 0.0)
        {
            float m_f0 = max(max(f0.r, max(f0.g, f0.b)), max(curated_refl, 0.90));
            f0 = clamp(hot.spec_tint.rgb * m_f0, vec3(0.0), vec3(1.0));
            f90 = mix(vec3(1.0), hot.spec_tint.rgb, 0.30);
        }

        // High-mask metallic hue transfer into F0 (smask > 0.80); skipped on explicit curated dielectrics
        if (!orm_is_synth && smask > 0.80 && !((hot.flags & PBR_MAT_HAS_CURATED_REFL) != 0u && !is_conductor))
        {
            float f0_mx = max(f0.r, max(f0.g, f0.b));
            float f0_mn = min(f0.r, min(f0.g, f0.b));
            float f0_sat = f0_mx > 1.0e-4 ? (f0_mx - f0_mn) / f0_mx : 0.0;
            if (f0_sat < 0.20)
            {
                vec3 base_albedo = diffuse;
                float a_mx = max(base_albedo.r, max(base_albedo.g, base_albedo.b));
                float a_mn = min(base_albedo.r, min(base_albedo.g, base_albedo.b));
                float a_sat = a_mx > 1.0e-4 ? (a_mx - a_mn) / a_mx : 0.0;
                if (a_sat > 0.12)
                {
                    float w_metal = smoothstep(0.80, 0.92, smask) * smoothstep(0.12, 0.35, a_sat) *
                        (1.0 - smoothstep(0.08, 0.20, f0_sat));
                    vec3 hue = base_albedo / a_mx;
                    float f0_mag = max(f0_mx, mix(f0_mx, 0.86, smoothstep(0.14, 0.06, final_r) * w_metal));
                    f0 = mix(f0, hue * f0_mag, w_metal);
                    f90 = mix(f90, mix(vec3(1.0), hue, 0.35), w_metal);
                }
            }
        }

#ifndef PBR_EVAL_NO_CHIEF
        if (is_chief_mp_armor)
        {
            pbr_apply_chief_mp_paint_secondary(uv0, orm_is_synth, orm_tex, norm_a, b2.b,
                ctx.inst_cc, diffuse, f0, f90, emission);
        }
#endif

        vec3 final_n = normalize(shaded);
        if (!ctx.is_primary)
        {
            vec3 bumped = final_n * (dot(final_n, ctx.flat_n) < 0.0 ? -1.0 : 1.0);
            final_n = dot(bumped, bumped) > 0.5 ? normalize(bumped) : ctx.geo_n;
            if (dot(final_n, ctx.view_dir) <= 0.0)
                final_n = ctx.flat_n;
        }

        if (!surf.foliage && (ch_flags & PBR_CHAN_HAS_COAT) != 0u && cold.clearcoat_or_trans > 0.001)
            pbr_fold_coat(cold.clearcoat_or_trans, diffuse, f0, final_r, f90);

        surf.diffuse = max(diffuse, vec3(0.0));
        surf.f0 = clamp(f0, vec3(0.0), vec3(1.0));
        surf.f90 = clamp(f90, vec3(0.0), vec3(1.0));
        surf.emission = max(emission, vec3(0.0));
        surf.normal = final_n;
        surf.roughness = clamp(final_r, 0.0, 1.0);
        surf.toksvig_a2 = toksvig_a2;
        surf.aux_weight = mat_foliage_trans;
        return surf;
    }
#endif // !PBR_EVAL_BSP_ONLY && !PBR_EVAL_NO_CHIEF

    // ===== 4. Fallback for CUTOUT / SGLA / SWAT =====
    {
        vec4 t0 = ((hot.flags & PBR_MAT_HAS_ALBEDO_MAP) != 0u)
            ? pbr_texel(hot.albedo_slot, ctx.st, ctx.dst_dx, ctx.dst_dy, false)
            : vec4(1.0);
        vec3 f0 = ((hot.flags & PBR_MAT_HAS_CURATED_REFL) != 0u && hot.curated_refl >= 0.0)
            ? vec3(clamp(hot.curated_refl, 0.0, 1.0))
            : clamp(hot.f0_perp, vec3(0.0), vec3(1.0));
        float rough = ((hot.flags & PBR_MAT_HAS_CURATED_ROUGH) != 0u && hot.curated_rough >= 0.0)
            ? clamp(hot.curated_rough, 0.0, 1.0)
            : clamp(hot.base_roughness, 0.0, 1.0);
        surf.diffuse = clamp(hot.base_tint * pow(clamp(t0.rgb, 0.0, 1.0), vec3(2.2)), vec3(0.0), vec3(1.0));
        surf.f0 = f0;
        surf.f90 = pbr_default_grazing(f0);
        surf.normal = ctx.geo_n;
        surf.roughness = rough;
        if (surf.foliage)
        {
            PbrMatCold cold_fb = pbr_mat_load_cold(ctx.mat_id);
            surf.aux_weight = (cold_fb.clearcoat_or_trans > 0.001)
                ? clamp(cold_fb.clearcoat_or_trans, 0.0, 0.50) : 0.16;
        }
        return surf;
    }
}

#endif // !PBR_EVAL_HEADER_ONLY

#endif // PT_EVAL_PBR_GLSL
