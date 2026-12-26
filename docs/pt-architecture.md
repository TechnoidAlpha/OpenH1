# GOAT H1 Path Tracing Architecture (`pt-beta2`)

Authoritative technical reference for GOAT H1's Mode 2 Visibility-Buffer Wavefront Path Tracer on Vulkan (`port/linux/vulkan/`).

---

## 1. End-to-End Pipeline Overview

GOAT H1 runs the decompiled Halo: CE engine as an ILP32 guest (`x32` / `arm64_32`) inside a 64-bit host process:

```text
Guest (ILP32 C89)                       Host (64-bit Vulkan 1.3+)
─────────────────                       ─────────────────────────
Halo engine -> D3D8 front end           xgpu_vulkan_stream*.c (stream decoder)
  (port/linux/src/d3d8_device.c)          ├── Classic rasterizer (display.ray_traced_lighting=false)
  -> xgpu_stream_encode.c                 └── Mode 2 Path Tracer (display.ray_traced_lighting=true):
  -> world_rt_game.c / lt_lights*.c            ├── xgpu_vulkan_rt.c        (BLAS / TLAS / OMM / skinning / emitters)
     (scene records, light lists,              ├── xgpu_vulkan_lt2_primary.c (Mode 2 GPU-driven VisBuf + shade)
      PBR materials, sky/weather)              ├── xgpu_vulkan_lt2.c + .inc  (Wavefront PT, ReGIR, SER, SHaRC)
                                               ├── pt/pt_denoise.c         (Native FP16 ReBLUR denoiser)
                                               ├── xgpu_vulkan_dlss.c / fsr4.c (DLSS-RR / FSR 4 / DLSS-FG)
                                               └── xgpu_vulkan_lt2_reflect.c (Post-RR RT glass, water, transparents)
```

* **Pure Linear HDR end-to-end:** On all lattice maps (`xgpu_vulkan_lt2_bake_lattice() != 0`), Wavefront PT resolves directly into `LT2_IMAGE_COMPOSE_OUT` (`RGBA16F` linear HDR; `common.sky[1]` bit 0 = `pt_linear`), followed by RT glass/water and linear 3D transparents, then a single tonemap + HUD pass.
* **Descriptor model:** All LT2 compute and ray-tracing shaders share one descriptor layout (`set 0`: uniform buffer `Lt2Uniforms`, scene TLAS, `LT2_IMAGES` sampled + storage image arrays, `LT2_BUFFERS` storage buffer array, linear sampler, effects TLAS; `set 1`: bindless RT hit table, textures, gels; push constants up to `LT2_OWN_BYTES = 128` B).

---

## 2. Ordered Per-Frame Pass Graph (Mode 2 PT)

### Stage 0 — Async Wait & Scene / Acceleration Structures (`xgpu_vulkan_rt.c`, `xgpu_vulkan_lt2_emitters.inc`)
1. **GPU skinning & instance upload:** `rt_bone_interp.comp`, `instances.comp`, `emitters.comp`.
2. **Opacity Micromaps (OMM):** `omm.comp` / `omm_windows.comp` (per-map alpha-cutout classification).
3. **BLAS / TLAS build:** Updates dynamic BLASes and scene TLAS with `LT2_PATH_MASK_GLASS` separation so opaque PT rays skip glass geometry.
4. **Emitter table & Light BVH:** `xgpu_vulkan_lt2_emitters.inc` measures static BSP/object glows (`lt2_bake_lamp_covers.comp`, `lt2_glow_measure.comp`, `lt2_bake_object_glow.comp`, `lt2_bake_glow_draw.comp`), merges quad fixtures, and maintains the SAOH Light BVH + 3D lamp grid (`lt2_pt_lamp_grid.comp`).

### Stage 1 — GPU-Driven Compact VisBuf & Material Shade (`xgpu_vulkan_lt2_primary.c`, Mode 2 default)
Controlled by `xgpu_vulkan_lt2_primary_mode()` (default `2` when `HALO_PT_VISBUF` != `0`). Replaces redundant opaque D3D8 raster draws:
1. **`lt2_visbuf_cull.comp`:** Frustum-culls scene instances into 4 indirect draw streams (`OPAQUE_BSP`, `OPAQUE_MODEL`, `CUTOUT`, `FP`) and resets 7 shade-bucket indirect headers (64 B stride per bucket).
2. **`lt2_visbuf_opaque.{vert,frag}` & `lt2_visbuf.{vert,frag}`:** `vkCmdDrawIndirectCount` writes compact `RG32_UINT` visibility buffer + hardware depth (Early-Z for opaque streams).
3. **`lt2_visbuf_classify.comp`:** Classifies 8×8 screen tiles with a 64-bit active-pixel mask into 7 disjoint material buckets:
   * `0`: `lt2_pt_primary_shade_terrain.comp`
   * `1`: `lt2_pt_primary_shade_vehicles_unsc.comp`
   * `2`: `lt2_pt_primary_shade_vehicles_cov_light.comp`
   * `3`: `lt2_pt_primary_shade_vehicles_cov_heavy.comp`
   * `4`: `lt2_pt_primary_shade_props_cov.comp`
   * `5`: `lt2_pt_primary_shade_actors.comp` (actors / FP weapon / relief)
   * `6`: `lt2_pt_primary_shade_fast.comp`
4. **Outputs (5 G-buffer targets):** Surface inputs (`WF_IMG_DI_SURF_CURR`, `RGBA32_UINT`), material guides (`WF_IMG_PT_MAT`, `RGBA32_UINT`), diffuse albedo, specular albedo, and emission.

### Stage 2 — Frame Setup, Environment, Weather & Surface Sims (`xgpu_vulkan_lt2_dlss_rr.inc`)
1. **Window-2 async barrier:** `xgpu_vulkan_lt2_air_async_wait()` drains the previous frame's async compute batch (`lights_air` + `sharc_resolve` + pre-built `regir_build`) right before PT compute begins.
2. **Effects TLAS:** `xgpu_vulkan_lt2_effects_draw()` builds the particle/beam/contrail TLAS (read by bounce/glass/water rays).
3. **Weather & sims:** `lt2_weather_roof.comp` (256×256 wind-aligned roof heightfield, skipped indoors) + wet albedo; `xgpu_vulkan_lt2_fog_sim_step()` (3D floor fog); `xgpu_vulkan_lt2_surface_sim_step()` (grass/snow trails + 2D wave-equation water heightfield).
4. **Light lists & sky:** `xgpu_vulkan_lt2_lights_draw_deferred()`, `xgpu_vulkan_lt2_visibility_keep()`, Hillaire atmosphere LUTs (`xgpu_vulkan_lt_sky_atmo_prepare_luts`) and volumetric cloud sky composite (`xgpu_vulkan_lt_sky_atmo_compose` into `LT2_IMAGE_COMPOSE_OUT`).
5. **Cube roughness & blood decals:** `pt_model_cubes()` measures any newly arrived model cubemap angular blur once via `lt2_reflect_cube_mean.comp`; `lt2_pbr_blood_apply()` updates world-space PBR blood decals.

### Stage 3 — ReGIR + Decoupled Wavefront Direct Illumination (`xgpu_vulkan_lt2_wavefront.inc`)
1. **ReGIR grid build (`lt2_pt_regir_build.comp`):** Populates 2-cascade world-space light reservoirs with cluster PVS (`PT_BUF_REGIR_CELL_PVS`) and 4-frame online visibility feedback (`PT_BUF_REGIR_VIS_PREV/CURR`). Reused from the previous frame's Window-2 async batch when valid, else run inline.
2. **Wavefront DI candidate generation & shading:**
   * **NVIDIA default (split, higher occupancy):** `lt2_pt_wf_di_unified.comp` (specialized on `rr_guides | vis_mask | regir | has_sun`) -> zero-`rayQueryEXT` `lt2_pt_wf_di_shade_unified_decoupled.comp` (generates primary direct radiance + compacted shadow/bounce queues).
   * **AMD Wave32 default (fused, `pt.di_fused_on`):** `lt2_pt_wf_di_fused_decoupled.comp` (fused zero-RT DI + 1.5 KB LDS spatial reuse) -> overlapped `lt2_pt_wf_di_vis.comp` || `lt2_pt_wf_bounce_raygen.comp` (zero barrier between disjoint queues).
3. **Compacted DI shadow rays:** `lt2_pt_wf_di_vis.comp` (indirect dispatch from `WF_BUF_COUNTS`) traces compacted sun, static-lamp, and dynamic-light visibility rays in a dedicated high-occupancy ray-query pass.

### Stage 4 — Multi-Bounce Trace & Shading + SHaRC (`xgpu_vulkan_lt2_wavefront.inc`)
Two backend execution paths share the same ray/result SSBO contract (`WF_BUF_RAYS`, `WF_BUF_RESULTS`, `WF_BUF_COUNTS`):
* **NVIDIA Hardware SER (`VK_KHR_ray_tracing_pipeline` + `VK_NV_ray_tracing_invocation_reorder`):**
  * Dedicated lean bounce RT pipeline (`lt2.ser_pipeline`, isolated from glass/water RayGen to avoid register inflation):
    * RayGen: `lt2_pt_ser_bounce.rgen` (specialized on `SER_SPEC_DI_UNIFIED`)
    * Miss / AnyHit: `lt2_pt_ser_miss.rmiss`, `lt2_pt_ser_anyhit.rahit`
    * **3-role interleaved SBT** (`SER_HIT_MESHES = 4096`, `SER_SBT_SLOTS = 4`):
      * Glossy / multi-bounce (`lt2_pt_ser_bsp.rchit`, `lt2_pt_ser_model.rchit`) — roughness-gated (`< 0.25`) specular/glossy 2nd bounce (`HALO_PT_SPEC_MULTIBOUNCE=1`, default ON).
      * Diffuse (`lt2_pt_ser_bsp_diff.rchit`, `lt2_pt_ser_model_diff.rchit`) — rough diffuse hits terminate into SHaRC + Secondary-Vertex ReGIR.
      * Bounce-2 (`lt2_pt_ser_bsp_b2.rchit`, `lt2_pt_ser_model_b2.rchit`) — optional full bounce-2 (`HALO_PT_SER_BOUNCE2=1`).
* **Compute Wavefront Fallback (AMD / non-SER):**
  * Optional 128-bin ray sort (`lt2_pt_wf_sort_prefix.comp` -> `lt2_pt_wf_sort_scatter.comp`, opt-in via `HALO_PT_RAY_SORT=1`).
  * `lt2_pt_wf_trace_posfetch.comp` (with `VK_KHR_ray_tracing_position_fetch`) or `lt2_pt_wf_trace.comp` (indirect dispatch).
  * Concurrent `lt2_pt_wf_shade_bsp.comp` || `lt2_pt_wf_shade_model.comp` (zero barrier — disjoint ray indices + atomic SHaRC updates).
* **SHaRC World-Space Radiance Cache:** 262,144 entries × 32 B = 8 MiB (`LT2_BUFFER_OWN_STILL + 0`). Updated during bounce shading and resolved via `lt2_pt_sharc_resolve.comp` (4,096 groups × 64 threads; piggybacked onto Window-2 async compute when `air_kicked == 3`, else run inline).

### Stage 5 — Volumetrics (`xgpu_vulkan_lt2_lights.c`, `xgpu_vulkan_lt2_volume.c`)
1. **Lit air froxel grid:** `lt2_lights_air_mark.comp` -> `lt2_lights_air_carry.comp` -> `lt2_lights_air.comp` (skipped when no fog/weather/lit transparents consume it; otherwise overlapped on Window-2 async compute using 1-frame reprojection).
2. **Sun-in-fog volume:** `lt2_volume_sun.comp` (`xgpu_vulkan_lt2_volume_draw`).
3. **Stochastic volumetric floor fog:** `lt2_pt_volume.comp` (`xgpu_vulkan_lt2_pt_volume_draw`) traces single-scattering + SHaRC multi-scattering floor fog into `LT2_IMAGE_PT_VOLUME` (`RGBA16F`: `rgb` in-scatter, `a` transmittance) before compose/RR.

### Stage 6 — Resolve, Denoising & Upscaling
* **Path A — NVIDIA DLSS-RR (`rr == 1`):**
  1. `lt2_pt_wf_compose_rr.comp` (default, 1-spp STBN + SHaRC with no ReSTIR GI/Spec double-accumulation) or `lt2_pt_wf_resolve_rr.comp` (if `HALO_PT_RESTIR_GI/SPEC=1` explicitly requested) fuses diffuse+specular+sky+volumetrics directly into `LT2_IMAGE_COMPOSE_OUT` and packs full-resolution DLSS-RR guide buffers (`LT2_IMAGE_PT_RR_{NORMAL,DIFFUSE,SPECULAR,DISTANCE,DEPTH}`, plus `WF_IMG_PRE_TRANSP`).
  2. `lt2_fog_screen.comp` applies Halo's multi-layer `fog_screen` (b30 interior, c10, c40, chillout) directly onto `LT2_IMAGE_COMPOSE_OUT`.
  3. Window-2 async compute batch (`lt2_lights_air_*` + `lt2_pt_sharc_resolve.comp` + next-frame `lt2_pt_regir_build.comp`) kicks onto `vk.async_queue` to overlap Tensor Core execution.
  4. `xgpu_vulkan_dlss.c` executes DLSS 4.5 Ray Reconstruction (denoising + upscaling to display resolution).
* **Path B — AMD / Non-RR Native ReBLUR (`rr == 0`):**
  1. `lt2_pt_wf_half_resolve.comp` + indirect `lt2_pt_wf_half_vis.comp` (with Path-Space ReSTIR PT spatiotemporal reuse at 0.50 spp `checker_di` on discrete GPUs or 0.25 spp `quad_di` on integrated GPUs) produce raw diffuse/specular inputs.
  2. `pt/pt_denoise.c` (`pt_denoise_run()`):
     * Pass 1: `lt2_pt_reblur_temporal.comp` (temporal accumulation, virtual specular reprojection, antilag, moments, variance, 8 B/px compact geometry guide `PT_IMG_REBLUR_GUIDE`).
     * Passes 2..N: `lt2_pt_reblur_atrous.comp` — 3-pass `{1, 3, 7}` on Wave32/iGPU, 4-pass `{1, 2, 4, 8}` on discrete non-Wave32 (Pass 0 loads full `WF_IMG_DI_SURF_CURR` into LDS; final pass fuses linear-HDR compose into `LT2_IMAGE_COMPOSE_OUT`).
  3. `lt2_fog_screen.comp` applies multi-layer `fog_screen`.
  4. Upscaling via FSR 3.1 / FSR 4 (`xgpu_vulkan_fsr4.c` via `libffx_vk_linux.so` on Linux) or native resolve.

### Stage 7 — Post-RR Forward Transparents, RT Glass/Water, Tonemap & HUD (`xgpu_vulkan_lt2_reflect.c`, `xgpu_vulkan_stream_passes.c`)
1. After upscaling/RR, `xgpu_vulkan_stream_passes.c` calls `xgpu_vulkan_lt2_reflect_post_rr()` (keeps `pt_mode = 3` pure linear HDR and clears jitter) and `xgpu_vulkan_lt2_volume_set_corners()` for display-resolution targets.
2. **RT Glass & Active Camo:** `lt2_reflect_glass*` + `lt2_glass*` (half-res persistent temporal history + dedicated separate `ser_reflect_pipeline` on SER GPUs or compute wavefront `lt2_reflect_glass_trace.comp` -> `lt2_reflect_glass_shade_{bsp,model}.comp` -> `lt2_reflect_glass_resolve.comp`).
3. **RT Water & Underwater:** `lt2_reflect_water*` (dedicated `ser_reflect_pipeline` or compute wavefront `lt2_reflect_water_trace.comp` -> `lt2_reflect_water_shade_{bsp,model}.comp`) + `lt2_pt_water_under.comp`, consuming interactive wakes and `LT2_IMAGE_WATER_SIM`.
4. **3D Transparents & Effects:** `lt2_pt_transparents.comp` + linear-HDR forward transparent draws (particles, plasma, explosions).
5. **Tonemap, Exposure, HUD & Present:** Auto-exposure (`xgpu_vulkan_exposure_*`), single clean HDR->display tonemap, 2D HUD, optional DLSS Frame Generation (`xgpu_vulkan_framegen.c`), Present.

---

## 3. NVIDIA DLSS-RR vs AMD ReBLUR Comparison & Configuration Knobs

| Dimension | NVIDIA (DLSS-RR + Hardware SER) | AMD / Non-RR (ReBLUR + Compute Wavefront) |
| --- | --- | --- |
| **DI Pipeline** | Split: `lt2_pt_wf_di_unified` -> `lt2_pt_wf_di_shade_unified_decoupled` -> `lt2_pt_wf_di_vis` (`pt.di_fused_on = 0`) | Fused Wave32: `lt2_pt_wf_di_fused_decoupled` -> overlapped `lt2_pt_wf_di_vis` \|\| `lt2_pt_wf_bounce_raygen` (`pt.di_fused_on = 1`) |
| **DI Sampling Grid** | Full-res 1 spp per pixel on discrete GPUs (`rr_checker_di = auto -> 0`) | 0.50 spp 2×1 `checker_di` (discrete) or 0.25 spp 2×2 `quad_di` (iGPU `>= 1600×900`) |
| **Multi-Bounce** | Hardware SER (`lt2.ser_pipeline`), 3-role interleaved SBT (glossy/diffuse/b2) | Compute ray-query (`lt2_pt_wf_trace_posfetch.comp`) -> concurrent `shade_bsp` \|\| `shade_model` |
| **ReSTIR GI / Spec / PT** | Default OFF under DLSS-RR (avoids double temporal accumulation; pure 1-spp STBN + SHaRC into RR) | Default ON (Path-Space ReSTIR PT spatiotemporal reuse via `lt2_pt_wf_half_resolve` + `half_vis`) |
| **Denoiser** | DLSS 4.5 Ray Reconstruction (`libnvidia-ngx-dlssd.so`) consuming full-res RR guides | Native FP16 ReBLUR (`pt/pt_denoise.c`): temporal + 3-pass `{1,3,7}` (Wave32/iGPU) or 4-pass `{1,2,4,8}` A-Trous |
| **Upscaler** | Integrated in DLSS-RR (+ optional DLSS-FG) | FSR 4 (`libffx_vk_linux.so`) / FSR 3.1 / native |
| **Subgroup Size** | Driver default (Warp32) | Explicit Wave32 (`PT_KF_WAVE32` in `pt_registry.c` on 26 hot PT/glass/water/air kernels) |

### Key Configuration & Environment Knobs

Settings are parsed in `port/linux/src/port_config.c` (user config), `port/linux/vulkan/pt/pt_config.{h,c}` (unified 53-entry declarative `HALO_PT_*` / `HALO_LT2_*` environment-override table, refreshed on settings generation and logged once at startup), `port/linux/vulkan/xgpu_vulkan_lt2_primary.c` (`xgpu_vulkan_lt2_primary_mode()`), and `port/linux/vulkan/pt/pt_denoise.c`.

| Variable / Config | Default | Effect |
| --- | --- | --- |
| `display.ray_traced_lighting` / `HALO_RAY_TRACED_LIGHTING` | `false` | Master switch: `false` = Classic raster; `true` = Mode 2 PT |
| `HALO_PT` | `1` (on) | `0` disables PT (non-functional unless built with `HALO_BUILD_HYBRID=1`) |
| `HALO_PT_VISBUF` / `HALO_PT_PRIMARY_RAYS` | `1` / `0` | Primary visibility mode: `2` = VisBuf (default), `1` = Primary-Ray PT, `0` = raster pre-pass |
| `HALO_PT_RR` | `1` (auto) | Enable/disable DLSS Ray Reconstruction (`0` forces native ReBLUR on NVIDIA) |
| `HALO_PT_REBLUR` | `1` | Enable/disable native FP16 ReBLUR denoiser (when RR is off) |
| `HALO_REBLUR_PASSES` / `HALO_PT_REBLUR_PASSES` | auto (`3` Wave32/iGPU, `4` other) | Override A-Trous pass count (`2`, `3`, or `4`) |
| `HALO_REBLUR_ADAPTIVE` | `1` | Enable/disable adaptive variance-guided ReBLUR filtering |
| `HALO_PT_SPP` / `HALO_PT_BOUNCES` | `auto` / `1` | Path budget (`auto` = 1/2/3 spp by material; `bounces > 1` or `spp > 3` routes to `lt2_pt.comp`) |
| `HALO_PT_REFERENCE` | `0` | `1` enables unbiased progressive reference accumulation via `lt2_pt.comp` + `lt2_vis.comp` |
| `HALO_PT_SHARC` | `1` | Enable/disable SHaRC world-space multi-bounce radiance hash cache |
| `HALO_PT_REGIR` / `HALO_PT_SECONDARY_REGIR` | `1` / `1` | Enable/disable primary and secondary-vertex ReGIR light grids |
| `HALO_PT_DI_FUSED` | auto (`1` Wave32, `0` NVIDIA) | Select fused Wave32 DI vs split NVIDIA DI |
| `HALO_PT_CHECKER_DI` / `HALO_PT_QUAD_DI` / `HALO_PT_RR_CHECKER_DI` | `1` / auto / auto | Control 2×1 checkerboard and 2×2 rotating-quad DI sub-sampling |
| `HALO_PT_RESTIR_PT` / `HALO_PT_RESTIR_GI` / `HALO_PT_RESTIR_SPEC` | auto (OFF on RR, ON on ReBLUR) | Control Path-Space ReSTIR PT and legacy GI/Glossy reservoir reuse |
| `HALO_PT_SPEC_MULTIBOUNCE` / `HALO_PT_SER_BOUNCE2` | `1` / `0` | Roughness-gated (`< 0.25`) specular 2nd bounce vs full SER bounce-2 |
| `HALO_PT_SER_SPLIT_SBT` / `HALO_PT_SER_DI_UNIFIED` | `1` / `0` | 3-role interleaved SER SBT; opt-in unified SER DI-vis |
| `HALO_PT_RAY_SORT` | `0` | Opt-in 128-bin global compute ray sort (non-SER fallback) |
| `HALO_PT_FUSED_RESOLVE` / `HALO_PT_FUSED_COMPOSE` | `1` / `1` | Fuse combine+resolve and direct linear-HDR compose into `LT2_IMAGE_COMPOSE_OUT` |
| `HALO_PT_STATS` / `HALO_PT_PROBE` | `0` / unset | GPU PT X-ray stats counters; single-pixel `x,y` probe readback |

---

## 4. Memory, Slot & Pipeline Registry Architecture

### Descriptor Slot Tables (`lt/lt2_slots_shared.h`, `xgpu_vulkan_lt2.h` & `pt/pt_slots.h`)
* **Total slots:** `LT2_IMAGES = 116` (sampled + storage arrays), `LT2_BUFFERS = 28` (SSBO array).
* **Polyglot slot contracts (`port/linux/vulkan/lt/lt2_slots_shared.h` & `port/linux/vulkan/pt/pt_slots.h`):** Strictly `#define` macros only (zero C types/structs/enums) so both host C89 and GLSL 460 `#include` them directly, guaranteeing zero C/GLSL slot drift (verified by `tools/test_pt_registry.py` and `tools/test_pt_slots_parity.py`).

| Slot Range | Owner / Purpose |
| --- | --- |
| **Images `0..15`** | Shared frame slots (`INPUTS`, `PREVIOUS_INPUTS`, `DIFFUSE/SPECULAR_ALBEDO`, `EMISSION`, `SKY`, `VIS`, `STILL`, `LIGHTS`, `FINAL`, `GUIDES`, etc.) |
| **Images `16..23`** | PT feedback (`16..17`), `LT2_IMAGE_META` (`18`), DLSS-RR guides (`19..23`: `DEPTH`, `NORMAL`, `DIFFUSE`, `SPECULAR`, `DISTANCE`) |
| **Images `24..63`** | Per-lane own ranges (8 slots each). Wavefront PT aliases unused hybrid lane ranges in `pt_slots.h`: `28..31` (`WF_IMG_SPEC_RES_*`), `40..47` (`WF_IMG_DI_RES_*`, `DI_SURF_*`, `PT_MAT`, `PRIM_RAD`, `PRE_TRANSP`), `48..52` (`WF_IMG_HALF_SURF_*`, `GI_RES_POS_*`, `INDIRECT_HALF`) |
| **Images `64..71`** | Full-resolution pre-pass & material targets (`LT2_IMAGE_FULL_*`), `LT2_IMAGE_SHINE`, `LT2_IMAGE_VOLUME` |
| **Images `72..88`** | Effects (`72..79`), Volume (`80..87`: includes `WEATHER_ROOF=83`, `COMPOSE_OUT=85`, `BLUE_NOISE=86`, `FOG_SIM=87`), `LT2_IMAGE_SKY_MIP=88` |
| **Images `89..103`** | Dedicated non-colliding `PT_IMG_*` slots (`pt_slots.h`): legacy resolve (`89..92`), `PT_IMG_DECAL_LIGHT=93`, ReBLUR ping-pong history/moments/lengths/A-Trous (`94..103`, with transient aliases over `89, 90, 92`) |
| **Images `104..115`** | Hillaire atmosphere LUTs & clouds (`104..112`), `LT2_IMAGE_PT_VOLUME=113`, `LT2_IMAGE_SURFACE_SIM=114`, `LT2_IMAGE_WATER_SIM=115` |
| **Buffers `0..20`** | Frame (`0`), ReGIR (`1` = `WF_BUF_REGIR`), PT secondary (`1..2`), Still/SHaRC/Lamps/RayOrder (`3..5`), Lights (`6..8`), Wavefront queues (`9..11` = `WF_BUF_COUNTS/PIXEL_MAP/RAYS`), Lamp grid & hits (`12..13` = `WF_BUF_LAMP_GRID/HITS`), Model meta & cube roughness (`14..15`), Effects & `WF_BUF_RESULTS` (`16..19`), Exposure (`20`) |
| **Buffers `21..23`** | Dedicated `PT_BUF_*` slots (`pt_slots.h`): `PT_BUF_REGIR_CELL_PVS=21`, `PT_BUF_REGIR_VIS_PREV=22`, `PT_BUF_REGIR_VIS_CURR=23` |
| **Buffers `24..27`** | `LT2_BUFFER_VOL_EFFECTS=24`, `LT2_BUFFER_SKY_ATMO=25`, `LT2_BUFFER_BLOOD_DECALS=26`, `LT2_BUFFER_PBR_MATERIALS=27` |

### Compute Pipeline Registry (`port/linux/vulkan/pt/pt_registry.{h,c}`)
* Single-source table (`pt_kernel_table[PT_KERNEL_COUNT]`) mapping each `enum pt_kernel_id` to its base shader name, `PT_KF_WAVE32` / `PT_KF_SPECIALIZED` flags, and all reachable specialization bitmasks `prep_specs[]`.
* `pt_registry_prepare()` compiles every reachable variant upfront at map load (pruning SER-bypassed compute bounce shaders on SER GPUs and RR-only vs ReBLUR-only shaders per GPU), preventing mid-gameplay pipeline stalls.
* `pt_kernel_key()` formats `"<base>@<hex>"` dispatch keys and warns in debug builds if a runtime specialization was missed during preparation.

---

## 5. Mode & Subsystem Status Matrix

| Status | Mode / Subsystem | Entry Points & Key Files | Notes |
| --- | --- | --- | --- |
| **LIVE** | **Mode 2 VisBuf Wavefront Path Tracer** | `xgpu_vulkan_lt2_primary.c`, `xgpu_vulkan_lt2.c`, `xgpu_vulkan_lt2_wavefront.inc`, `xgpu_vulkan_lt2_dlss_rr.inc`, `xgpu_vulkan_lt2_emitters.inc`, `xgpu_vulkan_lt2_lights.c`, `xgpu_vulkan_lt2_volume.c`, `xgpu_vulkan_lt2_reflect.c`, `xgpu_vulkan_lt2_effects.c`, `xgpu_vulkan_lt2_materials.c`, `pt/pt_{registry,denoise,cluster_pvs}.c`, `pt/pt_slots.h` | Default whenever `display.ray_traced_lighting = true`. Pure linear HDR end-to-end on NVIDIA (SER + DLSS-RR) and AMD/other (Wave32 compute + ReBLUR + FSR 4/3.1). |
| **LIVE (PT Diagnostic / Photo)** | **Photo Mode & Reference PT (`lt2_pt.comp`)** | `xgpu_vulkan_lt2_vis.c` (`lt2_vis.comp`), `lt2_pt.comp`, `lt2_bake_near.comp`, `xgpu_vulkan_lt2_bake.c` | Activated for Photo Mode progressive accumulation, `HALO_PT_REFERENCE=1`, `pt.bounces > 1`, `pt.samples > 3`, or `HALO_LT2_SCALE > 1`. |
| **FALLBACK** | **Classic Raster / Non-RT Renderer** | `xgpu_vulkan_stream*.c`, `xgpu_vulkan_gi.c` (when `xgpu_vulkan_lt_mode() == XGPU_VULKAN_LT_OFF`) | Used when `display.ray_traced_lighting = false` or on GPUs without ray queries / non-Vulkan hosts (macOS/iOS Metal). 100% intact. |
| **FALLBACK (Primary Vis)** | **Mode 1 Primary-Ray PT & Mode 0 Raster Pre-pass** | `xgpu_vulkan_lt2_primary.c` (`HALO_PT_PRIMARY_RAYS=1` or `HALO_PT_VISBUF=0`) | Opt-in alternatives to Mode 2 VisBuf; feed the same 5 G-buffer targets into Stage 2+. |
| **REMOVED / DEAD** | **Mode 1 Hybrid Lightmap-Bake Lighting** | **Deleted C drivers:** `xgpu_vulkan_lt2_direct.c`, `xgpu_vulkan_lt2_movers.c`, `xgpu_vulkan_lt2_reflect_scale.c`. **Excluded SPIR-V (20 kernels in `tools/vulkan_lt_shaders.py:HYBRID_ONLY_KERNELS`):** `lt2_bake*.comp` (10), `lt2_still.comp`, `lt2_direct.comp`, `lt2_direct_sun.comp`, `lt2_final.comp`, `lt2_movers*.comp` (3), `lt2_reflect_trace.comp`, `lt2_reflect_scales.comp`, `lt2_probes_fill.comp`. | Excluded from default SPIR-V builds (`HALO_BUILD_HYBRID != 1`). Retained only: `xgpu_vulkan_lt2_movers_grid.{h,c}` (standalone CPU probe-grid unit tested by `tools/test_lt2_probes.py`) and `xgpu_vulkan_lt2_hybrid_legacy.inc` (referenced by harness test `lt2_source_modes`). |
