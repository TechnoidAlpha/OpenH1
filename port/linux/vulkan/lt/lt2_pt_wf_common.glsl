// LT2_PT_WF_COMMON.GLSL
//
// Umbrella header for the striped wavefront path tracer (lt2_pt_wf_*.comp,
// lt2_pt_ser_*.r*, lt2_pt_regir_build.comp, lt2_pt_lamp_grid.comp,
// lt2_bake_lamp_covers.comp). Included after lt2_common.glsl.
//
// Modular layout (dependency order; each module has its own #ifndef guard so
// specialized shaders may include only the subset they need):
//   1. lt2_pt_wf_layout.glsl  -- flags, slot contracts, PtVertex, packing, G-buffer & queues
//   2. lt2_pt_wf_brdf.glsl    -- RNG/STBN blue noise, lobe sampling, GGX/Smith/Fresnel BRDF
//   3. lt2_pt_wf_lights.glsl  -- sky, visibility rays, Light BVH, ReGIR, lamps, suns & dynamic
//   4. lt2_pt_wf_history.glsl -- ReSTIR GI/Spec/DI reservoirs, surface match, SHaRC & secondary

#ifndef LT2_PT_WF_COMMON_GLSL
#define LT2_PT_WF_COMMON_GLSL

#include "lt2_pt_wf_layout.glsl"
#include "lt2_pt_wf_brdf.glsl"
#include "lt2_pt_wf_lights.glsl"
#include "lt2_pt_wf_history.glsl"

// HALO_PT_STATS=1 zero-overhead-when-off X-Ray telemetry counters (WF_BUF_COUNTS[288..303]).
// Gated on both WF_FLAG_PT_NATIVE_GBUF (bounce SER only, never water/glass) and WF_READ_FLAG_PT_STATS.
#ifndef WF_READ_FLAG_SER_SPLIT_SBT
#define WF_READ_FLAG_SER_SPLIT_SBT    64
#endif
#ifndef WF_READ_FLAG_SER_NO_INLINE_MB
#define WF_READ_FLAG_SER_NO_INLINE_MB 128
#endif
#ifndef WF_READ_FLAG_SER_B2_SBT
#define WF_READ_FLAG_SER_B2_SBT       256
#endif
#ifndef WF_READ_FLAG_PT_STATS
#define WF_READ_FLAG_PT_STATS         512
#endif
#define WF_STATS_BASE                 288u
#define WF_STATS_COUNT                16u
#define WF_STAT_B1_TOTAL_RAYS         0u
#define WF_STAT_B1_SKY_HITS           1u
#define WF_STAT_B1_SHARC_HITS         2u
#define WF_STAT_B1_GLOSSY_SHARC_HITS  3u
#define WF_STAT_B1_DIFF_RCHIT         4u
#define WF_STAT_B1_SPEC_RCHIT         5u
#define WF_STAT_B2_SHARC_ONLY_RAYS    6u
#define WF_STAT_B2_GLOSSY_RAYS        7u
#define WF_STAT_B2_RCHIT              8u
#define WF_STAT_ANYHIT_CALLS          9u
#define WF_STAT_ANYHIT_GLASS_IGNORES  10u
#define WF_STAT_B1_BACKFACES          11u

#define WF_STAT_INC(idx, cond) do { \
    if ((own.seed.w & WF_FLAG_PT_NATIVE_GBUF) != 0u && (own.read.w & WF_READ_FLAG_PT_STATS) != 0) { \
        uvec4 _sb = subgroupBallot(cond); \
        uint _sc = subgroupBallotBitCount(_sb); \
        if (_sc > 0u && subgroupElect()) \
            atomicAdd(lt2_buffers[WF_BUF_COUNTS].words[WF_STATS_BASE + (idx)], _sc); \
    } \
} while (false)

#endif // LT2_PT_WF_COMMON_GLSL
