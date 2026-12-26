/*
LT2_SLOTS_SHARED.H

Single-source-of-truth polyglot C89/C11 + GLSL 460 slot & enum contract for
lt2 (xgpu_vulkan_lt2.h and lt/lt2_common.glsl).

RULES:
- ONLY #define integer macros and block comments are permitted in this header.
- NO C types, enums, structs, typedefs, or GLSL keywords so both host C and
  GLSL 460 shaders can #include this file directly with zero drift.
- Dedicated non-colliding PT image slots (89..103) and buffer slots (21..23)
  and Wavefront PT aliases live in port/linux/vulkan/pt/pt_slots.h.
- Verified automatically by tools/test_pt_slots_parity.py.
*/

#ifndef LT2_SLOTS_SHARED_H
#define LT2_SLOTS_SHARED_H

/* ---------- image slots (0..LT2_IMAGES-1) */

/* Shared frame / pre-pass / lane output slots (0..15) */
#define LT2_IMAGE_INPUTS                0   /* the pre-pass's inputs (uint) */
#define LT2_IMAGE_PREVIOUS_INPUTS       1   /* the frame before's (uint; zero none) */
#define LT2_IMAGE_DIFFUSE_ALBEDO        2   /* the material pass's targets (float) */
#define LT2_IMAGE_SPECULAR_ALBEDO       3
#define LT2_IMAGE_EMISSION              4
#define LT2_IMAGE_SKY                   5   /* the sky map (lt/sky.glsl's: the frame lane binds it) */
#define LT2_IMAGE_VIS                   6   /* lane B (uint) */
#define LT2_IMAGE_STILL                 7   /* lane C */
#define LT2_IMAGE_LIGHTS                8   /* lane D */
#define LT2_IMAGE_DIRECT                9   /* lane F */
#define LT2_IMAGE_MOVERS                10  /* lane G */
#define LT2_IMAGE_REFLECT               11  /* lane H */
#define LT2_IMAGE_FINAL                 12  /* the frame lane's: the light image the compose reads */
#define LT2_IMAGE_GUIDES                13  /* the pre-pass's guides (uint: x the shaded normal) */
#define LT2_IMAGE_STILL_DIRECTION       14  /* lane C: RGBA16F dominant still direct light dir + share */
#define LT2_IMAGE_PROBES                15  /* lane G: its probe grid */

/* Lane B own (16..23): PT uses 16..17 for emitter feedback, 18 for reader meta, 19..23 for DLSS-RR guides */
#define LT2_IMAGE_OWN_VIS               16
#define LT2_IMAGE_PT_FEEDBACK_SAMPLES   16  /* alias of LT2_IMAGE_OWN_VIS */
#define LT2_IMAGE_PT_FEEDBACK_TILES     17
#define LT2_IMAGE_META                  18
#define LT2_IMAGE_PT_RR_DEPTH           19
#define LT2_IMAGE_PT_RR_NORMAL          20
#define LT2_IMAGE_PT_RR_DIFFUSE         21
#define LT2_IMAGE_PT_RR_SPECULAR        22
#define LT2_IMAGE_PT_RR_DISTANCE        23

/* Per-lane own blocks (8 slots each: 24..63) */
#define LT2_IMAGE_OWN_STILL             24
#define LT2_IMAGE_OWN_LIGHTS            32
#define LT2_IMAGE_OWN_DIRECT            40
#define LT2_IMAGE_OWN_MOVERS            48
#define LT2_IMAGE_OWN_REFLECT           56

/* Frame lane output-resolution images + shine + volume (64..71) */
#define LT2_IMAGE_FULL_INPUTS           64
#define LT2_IMAGE_FULL_GUIDES           65
#define LT2_IMAGE_FULL_DIFFUSE_ALBEDO   66
#define LT2_IMAGE_FULL_SPECULAR_ALBEDO  67
#define LT2_IMAGE_FULL_EMISSION         68
#define LT2_IMAGE_LIGHT_LOW             69
#define LT2_IMAGE_SHINE                 70
#define LT2_IMAGE_VOLUME                71

/* Lane I & Lane V own blocks (72..87) */
#define LT2_IMAGE_OWN_EFFECTS           72
#define LT2_IMAGE_OWN_VOLUME            80
#define LT2_IMAGE_WEATHER_ROOF          (LT2_IMAGE_OWN_VOLUME + 3) /* 83: 256x256 RGBA32F wind-aligned roof height map */
#define LT2_IMAGE_COMPOSE_OUT           (LT2_IMAGE_OWN_VOLUME + 5) /* 85: fused pure-PT compose scene color target */
#define LT2_IMAGE_BLUE_NOISE            (LT2_IMAGE_OWN_VOLUME + 6) /* 86: 64x128 RGBA8 Ulichney blue noise */
#define LT2_IMAGE_FOG_SIM               (LT2_IMAGE_OWN_VOLUME + 7) /* 87: 512x513 RGBA16F interactive 3D floor fog atlas */

/* Sky mipmap (88); dedicated non-colliding PT slots 89..103 live in pt/pt_slots.h (PT_IMG_*) */
#define LT2_IMAGE_SKY_MIP               88  /* 1024x1024 RGBA16F octahedral sky radiance mip chain */

/* Track 2 Hillaire physical atmosphere, volumetric clouds, PT volume & surface/water sim (104..115) */
#define LT2_IMAGE_SKY_TRANSMITTANCE     104 /* 256x64 RGBA16F Hillaire transmittance LUT */
#define LT2_IMAGE_SKY_MULTISCATTER      105 /* 32x32 RGBA16F Hillaire multi-scattering LUT */
#define LT2_IMAGE_SKY_VIEW              106 /* 256x128 RGBA16F Hillaire sky-view LUT */
#define LT2_IMAGE_SKY_CLOUDS            107 /* half-res RGBA16F volumetric clouds (rgb, T) */
#define LT2_IMAGE_SKY_CELESTIAL         108 /* full-res RGBA16F preserved Halo Ring / Threshold / Basis / Stars */
#define LT2_IMAGE_SKY_SCENERY           109 /* full-res RGBA16F preserved foreground cruisers / islands / mountains */
#define LT2_IMAGE_SKY_ENV_RAW           110 /* 1024x1024 RGBA16F raw captured celestials+scenery octahedral map */
#define LT2_IMAGE_SKY_CLOUD_NOISE       111 /* 512x512 RGBA8 64^3 Nubis Perlin-Worley 3D noise slice atlas */
#define LT2_IMAGE_SKY_CLOUDS_HIST       112 /* half-res RGBA16F previous-frame temporal cloud history */
#define LT2_IMAGE_PT_VOLUME             113 /* full-res RGBA16F pre-DLSS-RR stochastic volumetric fog (rgb, T) */
#define LT2_IMAGE_SURFACE_SIM           114 /* 512x513 RGBA16F persistent grass bend/flatten & snow track clipmap */
#define LT2_IMAGE_WATER_SIM             115 /* 512x513 RGBA16F interactive 2D wave-equation heightfield & caustics */

#define LT2_IMAGES                      116

/* ---------- buffer slots (0..LT2_BUFFERS-1) */

#define LT2_BUFFER_FRAME                0
#define LT2_BUFFER_OWN_VIS              1   /* 2 slots: PT secondary light proposals */
#define LT2_BUFFER_PT_SECONDARY_READ    LT2_BUFFER_OWN_VIS         /* 1: alias of LT2_BUFFER_OWN_VIS */
#define LT2_BUFFER_PT_SECONDARY_WRITE   (LT2_BUFFER_OWN_VIS + 1)   /* 2 */
#define LT2_BUFFER_OWN_STILL            3   /* 3 slots: bake texels / SHaRC / ray order */
#define LT2_BUFFER_OWN_LIGHTS           6   /* 3 slots: +0 air/grid_meta, +1 glows/PT light LUT, +2 lists */
#define LT2_BUFFER_OWN_DIRECT           9   /* 3 slots */
#define LT2_BUFFER_OWN_MOVERS           12  /* 2 slots */
#define LT2_BUFFER_OWN_REFLECT          14  /* 2 slots */
#define LT2_BUFFER_OWN_EFFECTS          16  /* 4 slots */
#define LT2_BUFFER_EXPOSURE             20  /* frame lane kept eye exposure */
/* Dedicated non-colliding PT buffer slots 21..23 live in pt/pt_slots.h (PT_BUF_*). */
#define LT2_BUFFER_VOL_EFFECTS          24  /* unified 3D emissive & volumetric effect primitives */
#define LT2_BUFFER_SKY_ATMO             25  /* 128-byte std430 struct xgpu_world_rt_sky_atmo */
#define LT2_BUFFER_BLOOD_DECALS         26  /* world-space path-traced PBR fluid blood decals */
#define LT2_BUFFER_PBR_MATERIALS        27  /* canonical 128-byte PbrMaterial SSBO (xgpu_pbr_material_abi.h) */
#define LT2_BUFFER_HOT_LAMPS            28  /* 32-byte (2x uvec4) sector-aligned hot static DI lamps */

#define LT2_BUFFERS                     29

/* ---------- 32-byte sector-aligned hot static DI lamp layout (LT2_BUFFER_HOT_LAMPS) */
#define LT2_HOT_LAMP_MAGIC              0x484C4D50u /* "HLMP" */
#define LT2_HOT_LAMP_HEADER_WORDS       8u          /* 32-byte aligned header: [0]=count, [1]=magic, [2]=total_bits */
#define LT2_HOT_LAMP_STRIDE_WORDS       8u          /* 32 bytes = 2x uvec4 = 1 NVIDIA 32B sector / 0.5 AMD 64B line */
#define LT2_HOT_LAMP_STRIDE_BYTES       32u
#define LT2_HOT_LAMP_FALLBACK_BIT       32u         /* kind_word bit 5: exact FP32 cold-record fallback */

/* ---------- diagnostic views (HALO_LT2_VIEW) */

#define LT2_VIEW_NONE                   0
#define LT2_VIEW_VIS                    1
#define LT2_VIEW_STILL                  2
#define LT2_VIEW_DIRECT                 3
#define LT2_VIEW_MOVERS                 4
#define LT2_VIEW_REFLECT                5
#define LT2_VIEW_LIGHTS                 6
#define LT2_VIEW_VOLUME                 7
#define LT2_VIEW_UPSAMPLE               8
#define LT2_VIEW_POSE                   9

/* ---------- visibility buffer sentinel and surface kinds */

#define LT2_VIS_NONE                    0xffffffffu
#define LT2_VIS_KIND_NONE               0u
#define LT2_VIS_KIND_STRUCTURE          1u
#define LT2_VIS_KIND_STILL              2u
#define LT2_VIS_KIND_MOVING             3u
#define LT2_VIS_KIND_FIRST_PERSON       4u

/* ---------- uniform lane rows (Lt2Uniforms.lane[LT2_LANES]) */

#define LT2_LANE_VIS                    0
#define LT2_LANE_STILL                  1
#define LT2_LANE_LIGHTS                 2
#define LT2_LANE_DIRECT                 3
#define LT2_LANE_MOVERS                 4
#define LT2_LANE_REFLECT                5
#define LT2_LANE_EFFECTS                6
#define LT2_LANE_VOLUME                 7
#define LT2_LANES                       8

#endif /* LT2_SLOTS_SHARED_H */
