/*
PT_SLOTS.H

Polyglot C89 + GLSL 460 slot & flag contract for Path Tracing (lt2 / wavefront).
ONLY #define macros and comments are permitted in this header — NO C types,
enums, structs, or typedefs — so both host C89 and GLSL 460 compute/fragment
shaders can #include "pt_slots.h" directly.
*/

#ifndef PT_SLOTS_H
#define PT_SLOTS_H

/* ---------- dedicated non-colliding PT image slots (89..103; LT2_IMAGES = 116 in lt/lt2_slots_shared.h) */
#define PT_IMG_LIGHT_BEFORE       89
#define PT_IMG_SURFACE_BEFORE     90
#define PT_IMG_LIGHT_NOW          91
#define PT_IMG_SURFACE_NOW        92
#define PT_IMG_DECAL_LIGHT        93
#define PT_IMG_REBLUR_DIFF_PREV   94
#define PT_IMG_REBLUR_SPEC_PREV   95
#define PT_IMG_REBLUR_MOM_PREV    96
#define PT_IMG_REBLUR_LEN_PREV    97
#define PT_IMG_REBLUR_DIFF_CURR   98
#define PT_IMG_REBLUR_SPEC_CURR   99
#define PT_IMG_REBLUR_MOM_CURR    100
#define PT_IMG_REBLUR_LEN_CURR    101
#define PT_IMG_ATROUS_DIFF_OUT    102
#define PT_IMG_ATROUS_SPEC_OUT    103
/* ReBLUR-only aliases over legacy resolve slots (89, 90, 92): mutually exclusive
 * with xgpu_vulkan_pt_resolve()'s fallback path, unbound in pt_denoise_unbind_temps(). */
#define PT_IMG_ATROUS_VAR_IN      PT_IMG_LIGHT_BEFORE     /* 89: R11G11B10F (r=var_d, g=var_s) */
#define PT_IMG_ATROUS_VAR_OUT     PT_IMG_SURFACE_BEFORE   /* 90: R11G11B10F (r=var_d, g=var_s) */
#define PT_IMG_REBLUR_GUIDE       PT_IMG_SURFACE_NOW      /* 92: RG32_UINT (x=depth bits, y=packed geom key) */
/* Pass-1-only alias over slot 89 (unused until A-Trous binds var_in there after Pass 1). */
#define PT_IMG_REBLUR_GUIDE_PREV  PT_IMG_ATROUS_VAR_IN    /* 89: RG32_UINT prev-frame compact geom guide */

/* ---------- dedicated non-colliding PT buffer slots (21..23; LT2_BUFFERS = 29 in lt/lt2_slots_shared.h) */
#define PT_BUF_REGIR_CELL_PVS     21
#define PT_BUF_REGIR_VIS_PREV     22
#define PT_BUF_REGIR_VIS_CURR     23

/* ---------- cross-pass PT flags */
/* Set in wf.seed[3] / resolve seed[3] when PT_IMG_DECAL_LIGHT is bound & active. */
#define PT_FLAG_DECAL_LIGHT       (1u << 25u)
/* Set in wf.seed[3] when PT_BUF_REGIR_VIS_CURR is bound & cleared for online vis feedback. */
#define PT_FLAG_REGIR_VIS         (1u << 26u)
/* Set in wf.seed[3] on integrated / mobile GPUs (!caps.pt_recommended) for low-overhead PT tier. */
#define PT_FLAG_INTEGRATED_TIER   (1u << 27u)
/* Set in compose_rr / resolve_rr / reblur_atrous seed[3] when PT runs before decals
 * (non-deferred PREPASS_END) so LT2_IMAGE_FINAL retains its right-half specular for decal_compose_again(). */
#define PT_FLAG_KEEP_SPEC_HALF    (1u << 29u)
/* Set in LT2_IMAGE_META texel (2,0).z (own.read[1]) when PT_LIGHT_NOW is interleaved. */
#define PT_READ_FLAG_INTERLEAVED  64u
/* Set in own.read.w (wf.read[3]) when compact half-res WF_IMG_HALF_MAT (RG32UI) is active. */
#define WF_READ_FLAG_HALF_MAT     1024

/* ---------- centralized Wavefront PT image slots (exact existing slot numbers) */
/* LT2_IMAGE_OWN_DIRECT = 40..47 */
#define WF_IMG_DI_RES_PREV        40
#define WF_IMG_DI_RES_CURR        41
#define WF_IMG_DI_SURF_PREV       42
#define WF_IMG_DI_SURF_CURR       43
#define WF_IMG_PT_MAT             44
#define WF_IMG_PRIM_RAD           45
#define WF_IMG_PRE_TRANSP         46
#define WF_IMG_DI_RES_TEMP        47
/* LT2_IMAGE_OWN_MOVERS = 48..53 */
/* Wave 61A: Single-reprojection half-res handoff (RGBA8, 4 B/anchor = 1 B/px; replaces deleted 16 B/anchor HALF_SURF_PREV). */
#define WF_IMG_HALF_REPROJ        48
#define WF_IMG_HALF_SURF_CURR     49
#define WF_IMG_GI_RES_POS_PREV    50
#define WF_IMG_INDIRECT_HALF      51
#define WF_IMG_GI_RES_POS_CURR    52
#define WF_IMG_HALF_MAT           53
/* LT2_IMAGE_OWN_STILL + 4..7 = 28..31 */
#define WF_IMG_SPEC_RES_POS_PREV  28
#define WF_IMG_RR_DIST_PREV       28
#define WF_IMG_SPEC_RES_RAD_PREV  29
#define WF_IMG_SPEC_RES_POS_CURR  30
#define WF_IMG_SPEC_RES_RAD_CURR  31

/* Initial reservoir aliases (written in place by trace/shade before reuse) */
#define WF_IMG_GI_INIT_POS        WF_IMG_GI_RES_POS_CURR
#define WF_IMG_SPEC_INIT_POS      WF_IMG_SPEC_RES_POS_CURR
#define WF_IMG_SPEC_INIT_RAD      WF_IMG_SPEC_RES_RAD_CURR

/* ---------- centralized Wavefront PT buffer slots (exact existing slot numbers) */
/* LT2_BUFFER_OWN_DIRECT = 9..11 */
#define WF_BUF_COUNTS             9
#define WF_BUF_PIXEL_MAP          10
#define WF_BUF_RAYS               11
/* LT2_BUFFER_OWN_MOVERS = 12..13 */
#define WF_BUF_LAMP_GRID          12
#define WF_BUF_HITS               13
/* LT2_BUFFER_OWN_REFLECT = 14 */
#define WF_BUF_MODEL_META         14
/* LT2_BUFFER_OWN_EFFECTS + 3 = 19 */
#define WF_BUF_RESULTS            19
/* LT2_BUFFER_OWN_STILL + 2 = 5 */
#define WF_BUF_RAY_ORDER          5
/* LT2_BUFFER_OWN_VIS = 1 */
#define WF_BUF_REGIR              1

#endif /* PT_SLOTS_H */
