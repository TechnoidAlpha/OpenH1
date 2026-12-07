# lt2: the new ray-traced lighting pipeline

lt2 is the ray-traced lighting (`display.ray_traced_lighting`): it draws the frame's light in the old light pass's
place (`port/linux/vulkan/xgpu_vulkan_lt.c`'s `xgpu_vulkan_lt_draw`). Everything around it stays shared: the pre-pass and its inputs, the material pass, the ray-traced scene,
the sky map, the compose, DLSS. lt2 writes the same light image the old pass's FINAL writes, so the compose and Halo's
own shaders read it unchanged.

Why: #1717's ceiling test (4K, b30's 1814 demo, the 4090) cut everything #1717 planned to cut from the old pass and
still measured 13.37 ms p50. The old pass samples every light every frame and spends most of its time cleaning up the
noise that makes. lt2 computes what is still once and traces only what changes. Its budget is 8.33 ms at 4K (1080p
internal, DLSS Super Resolution), p90, on b30, a10 and a50.

## The frame

| Order | Lane | Output (slot) | What |
| --- | --- | --- | --- |
| 1 | B vis | `LT2_IMAGE_VIS`, RGBA32_UINT | each pixel's triangle, found once; nothing after it traces the eye's ray |
| 2 | D lights | `LT2_IMAGE_LIGHTS` (lane D's layout) | the suns, the changing lights, each BSP cluster's list of the changing lights that reach it |
| 3 | C still | `LT2_IMAGE_STILL`, RGBA16F | the bake's light at the structure's pixels: the still lights' direct light with still shadows, every bounce |
| 4 | F direct | `LT2_IMAGE_DIRECT`, RGBA16F; its own slot 42 | the suns' (one shadow ray each, none to a sun the bake found the still world hides wholly about the pixel: lane C's suns seen) direct light; the changing lights' (a short list, one ray each) apart, in Halo's gamma, which the frame lane adds there as classic's dynamic lights pass does |
| 5 | G movers | `LT2_IMAGE_MOVERS`, RGBA16F | the objects' still light from a probe grid; the objects' shadows on the still light, traced against the objects that can move (their triangles) where the AO's proxies say one is near |
| 6 | H reflect | `LT2_IMAGE_REFLECT`, RGBA16F | one reflection ray where a pixel shines, a compacted list, the hit lit from the bake |
| 7 | frame | `LT2_IMAGE_FINAL`, RGBA32F, 2 x width | the old pass's light image |

The formats and meanings are in `port/linux/vulkan/xgpu_vulkan_lt2.h`, which is the contract. The GPU side is
`port/linux/vulkan/lt/lt2_common.glsl`.

Rules every lane keeps:

- No ReSTIR, no radiance cache, no denoiser. Still light is baked, changing light is traced deterministically. DLSS
  Super Resolution alone must give a clean picture.
- Nothing is per tick. A frame is a rendered frame; time is seconds (`frame->seconds`, `delta`, the uniforms'
  `time`); a change is an event (`xgpu_vulkan_lt2_bake_changed`, `xgpu_vulkan_lt2_lights_changed`), never "N frames"
  of convergence. The simulation's tick rate (30, 60, 120 or none) must not matter.
- lt2 reads the game; it never writes the game's state. A game-side change (lane D's) leaves the simulation, the demo
  hash and the network messages as they were.
- Compute kernels with lt2's own layout (`lt2_common.glsl`): every image and buffer by its slot, writes as storage
  images, sparse work compacted into a list the GPU counts and launched with `xgpu_vulkan_lt2_dispatch_indirect`.
  A kernel per case, not one kernel branching on flags (NVIDIA's register cliff at 168/255).
- Every lane's output can be seen alone: `HALO_LT2_VIEW=vis|still|direct|movers|reflect|lights`. `HALO_LT2_VIEW=cycle`
  shows each in turn (none first), 32 frames each (`cycle:<n>`): one run's shots every 9 x 32 = 288 frames (8 views) step one
  view a shot, so every view comes from a single run.
- `HALO_LT2_VIEW=pose` (not in the cycle) checks that the traced objects are the drawn ones. At each object's pixel
  it shows, in world units: r, the drawn point's distance from the vis triangle as the lanes read its corners; g, its
  distance from the traced scene's own surface (a ray query). b is the angle between the pre-pass's normal and the
  triangle's vertex normal, in degrees over 180, or 2 where the vis found no triangle. The replay's `rt_view` with
  `"accumulate": "lt2"` reads the values. A skinned object's corners, normals and tangents are read from the skinning's
  output, as posed, not from the hit table's rest pose (`lt/hit_skinned.glsl`).

## Who owns what

A lane edits only its own files. Everything else is read-only to it. A lane that needs a change outside its files
writes it down in its report (what, where, why) and leaves it to the frame lane.

| Lane | Owns |
| --- | --- |
| frame | `xgpu_vulkan_lt2.h`, `xgpu_vulkan_lt2.c`, `lt/lt2_common.glsl`, `lt/lt2_final.comp`, this document, the hooks in `xgpu_vulkan_lt.c`, `xgpu_vulkan_dlss.c`, `d3d8_device.c` |
| A kernel times | the timing code in `xgpu_vulkan.c` (and `xgpu_vulkan.h`'s declarations for it), a new `xgpu_vulkan_kernel_times.c`, its setting in `port_config.c` and `port/linux/README.md`, its test |
| B vis | `xgpu_vulkan_lt2_vis.c`, `lt/lt2_vis*` |
| C still | `xgpu_vulkan_lt2_bake.c`, `lt/lt2_bake*`, `lt/lt2_still*`; the store's section of `xgpu_vulkan_rt.c` (`rt_store_*`); a getter for the sky map in `xgpu_vulkan_lt_sky.c` |
| D lights | `xgpu_vulkan_lt2_lights.c`, `lt/lt2_lights*`; any new stream record (`xgpu_stream.h`, `xgpu_stream_encode.c`, its decoding in `xgpu_vulkan_stream.c`) and the game-side files that send it |
| F direct | `xgpu_vulkan_lt2_direct.c`, `lt/lt2_direct*`, `lt/lt2_tiles*` |
| G movers | `xgpu_vulkan_lt2_movers.c`, `lt/lt2_movers*`, `lt/lt2_probes*` |
| H reflect | `xgpu_vulkan_lt2_reflect.c`, `lt/lt2_reflect*` |
| V volume | `xgpu_vulkan_lt2_volume.c`, `lt/lt2_volume*` |
| I effects | `xgpu_vulkan_lt2_effects.c`, `lt/lt2_effects*`; the capture of the effects' draws in `xgpu_vulkan_stream.c` and anything the game must send for it |

New kernels need no list: `tools/vulkan_lt_shaders.py` builds every `lt/lt2_*.comp` and `.frag` it finds,
and `xgpu_vulkan_lt2_kernel("lt2_<name>.comp")` finds them. New C files in `port/linux/vulkan` are built by every
Vulkan build (the folder is globbed), so a new file must build for Linux, Windows and Android.

The shared GLSL (`lt/*.glsl` without the `lt2_` prefix: the camera, the fog, the hash, the materials, the scene's
records, the sky) may be included read-only. Copy what needs changing into your own `lt2_` file instead of editing it.

## Checks between checkpoints

Only what is cheap. No game runs, no GPU timings, no picture work: those are the checkpoints'.

- The kernels compile: `python3 tools/vulkan_lt_shaders.py --check` (on a Mac, Homebrew's glslang).
- The Linux release build and the Windows cross build are clean:
  `tools/rig/goat-rig @omarchy build <your branch> --release` and `tools/rig/goat-rig @omarchy build <your branch> --windows`
  (omarchy, not the 5900x: the 5900x is the maintainer's playtest machine). Push your branch first; goat-rig builds
  from GitHub.
- Lane D also: `python -m pytest -q tools/harness` for what it touches, and the demo hash unchanged
  (`tools/scorecard/identity.py --repeat`, on omarchy).

## Checkpoints

1. All lanes merged into `rt2/lt2`. One 4K game run on b30 and one picture of each view. Fix list, then one round of
   fixes, all lanes at once.
2. The 4K runs on b30, a10 and a50 (p50, p90, per kernel), the workbench against the old pass and the one-bounce
   reference, the determinism gates (no Windows run on bosgame: the omarchy Windows build is the check).
3. Before the default changes: checkpoint 2 again, and a playtest.

Any comparison with the classic look runs with `display.dynamic_lights` not `"enhanced"`.

## What lt2 uses of the old pass

The map for retiring the old light pass (`rt2/lt2-retire`): every file, kernel, function, setting, binding, stream
record and tool of the old pass, each marked:

- **lt2**: the shared base lt2 runs on (keep, and move out of the old pass's files where it lives in them);
- **old**: the old pass alone (goes);
- **other**: used by classic or another path (`display.rt_bounce`, `display.rt_reflections`, the world AO, the dynamic
  lights' shadows): keep.

Measured, not guessed: a call graph of `port/linux/vulkan/*.c` and the replay's C (each function's calls and the
functions it passes as values), walked from every lt2 function with `xgpu_vulkan_lt_draw` cut to its lt2 branch;
every call from outside the old pass's files read where it is (`xgpu_vulkan_stream.c`'s, `xgpu_vulkan.c`'s,
`xgpu_vulkan_rt.c`'s, `xgpu_vulkan_gi.c`'s, `xgpu_vulkan_dlss.c`'s, the replay's) for the branch lt2 takes; the
GLSL's include graph from every kernel; each `getenv` name's files.

### C files

| File | Lines | Class | Why |
| --- | --- | --- | --- |
| `xgpu_vulkan_lt.c` | 5374 | split | the old pass's frame and the shared base in one file: see its functions below |
| `xgpu_vulkan_lt_indirect.c` | 2373 | split | the indirect light, reflections, radiance cache, light store's draws, glass (old); the fog's state (lt2) |
| `xgpu_vulkan_lt_sky.c` | 403 | lt2 | the sky map: `lt2_draw` calls `xgpu_vulkan_lt_sky_frame`, the bake `xgpu_vulkan_lt_sky_image` |
| `xgpu_vulkan_lt_lights.c` | 423 | lt2 (but one) | the stream's light lists: `xgpu_vulkan_lt2_lights_begin`, the bake read them; `xgpu_vulkan_lt_object_lamps` old |
| `xgpu_vulkan_denoise.c` | 878 | old | its only callers are `xgpu_vulkan_lt.c`'s and `_lt_indirect.c`'s old frame, and the replay's probe |
| `xgpu_vulkan_rt.c` | 7617 | split | the scene, hit set, emitters' list, skinning, micromaps, scene records (lt2 and other); light tree, radiance cache, the store's texels and checkpoints (old) |
| `xgpu_vulkan_gi.c` | | other | `display.rt_bounce` (classic's bounced light); its one old-pass line keeps the old light bound past the window |
| `xgpu_vulkan_light_shadows.c` | 333 | other | the dynamic lights' and flashlight's shadows of the classic/enhanced lights |
| `xgpu_vulkan_dlss.c` | | split | Super Resolution (lt2, other); Ray Reconstruction and its guides' pack (`lt_pack`, `lt_selected`) old: `xgpu_vulkan_lt2_on` already turns RR off |
| `xgpu_vulkan.c` | | split | the light store's set (`XGPU_VULKAN_BINDING_STORE`), the raygen pipelines (`xgpu_vulkan_trace`, `_trace_ready`: only `_lt.c` and `_lt_indirect.c` launch them) old; the bindings below; the rest other |
| `xgpu_vulkan_stream.c` | | split | the call sites below |
| `port/linux/vulkan/tools/halo_replay.c` | | split | `shaders_reload`, `lt_lights_take` lt2; `lt_work`, `lt_guide_view_read`, `denoise_probe_read`, the checkpoints old |
| `port/linux/src/xgpu_spirv.c` | | split | the forward receivers' light table (`lt_table_declare`, `lt_table_*`, `lt_forward_add`) old: lt2 binds the stand-in there (no rows, no light); the water's refraction by lt2 (`HALO_LT2`), the light grid, glass and sky reads lt2 |
| `port/linux/game/lt_lights.c`, `lt_lights_build.c`, `lt_emitters.c`, `lt_sky_fill.h`, `rt_lights_materials.c` | | lt2 | the light list, the level's emitters and suns the host's list and lt2's bake read; `HALO_LT_E1`'s guest switch goes with step 2 |
| `port/linux/src/lt2_effects_capture.c` | | lt2 | the effects' capture and the materials' names |

### `xgpu_vulkan_lt.c`'s functions

| Functions | Class | Evidence |
| --- | --- | --- |
| `xgpu_vulkan_lt_mode`, `xgpu_vulkan_lt_live` | lt2 | the switch: `xgpu_vulkan_stream.c` (32 calls), `xgpu_vulkan_rt.c`, `xgpu_vulkan_gi.c`, `d3d8_device.c`'s note; with `HALO_LT_E1` unset it is `xgpu_vulkan_lt_lights_on() ? DENOISE : OFF`, the stream's lists |
| `xgpu_vulkan_lt_guides`, `xgpu_vulkan_lt_guides_image` | lt2 | the pre-pass's second attachment (its guides): `lt2_draw` reads it (`LT2_IMAGE_FULL_GUIDES`) |
| `lt_shader`, `lt_shader_from`, `lt_rq_proceed_first`, `xgpu_vulkan_lt_kernel`, `xgpu_vulkan_lt_kernel_name`, `xgpu_vulkan_lt2_kernel*`, `lt2_kernel_from`, `xgpu_vulkan_lt_kernels_generation` | lt2 | the kernels' words and files (`HALO_LT_SHADER_DIR`): every lt2 kernel, the sky's, the compose's, the material pass's (`material_draw.frag`), `xgpu_vulkan_rt.c`'s (`omm`, `instances`, `emitters`), and the pipeline statistics' and kernel times' names (`xgpu_vulkan.c`) |
| `xgpu_vulkan_lt_shaders_reload`, `_shaders_reloads`, `_kernels_reload`, `_settings_set`, `_settings_generation`, `_restart_generation`, `_shaders_report` | lt2 | live reload and settings: the replay's `reload`/`rt_set`, `debug.agent_link` (`xgpu_vulkan_dev.c`), `xgpu_vulkan_lt2_settings_fresh` |
| `xgpu_vulkan_lt_prepare` | lt2 | its lt2 branch alone (`xgpu_vulkan_lt2_prepare`) |
| `xgpu_vulkan_lt_compose`, `_compose_prepare`, `lt_compose_described`, `lt_compose_with`, `lt_scale_draw`, `xgpu_vulkan_lt_fog_screen` | lt2 | the compose (`lt/compose.frag`) and its screen fog; it makes its kernels through `lt_shaders` (below) |
| `xgpu_vulkan_lt_drawn`, `_drawn_camera`, `_drawn_pass` | lt2 | the raster's camera for the pass (`tools/harness/tests/test_lt_camera.py`) |
| `xgpu_vulkan_lt_draw`, `xgpu_vulkan_lt_none_why`, `xgpu_vulkan_lt_inputs_next` | lt2 | the entries the stream calls; under lt2 `lt_draw` is `xgpu_vulkan_lt2_draw` and `inputs_next` returns its argument |
| `lt_shaders` | split | the compose's kernels are made in it, beside every old kernel, and it restarts the old pass's state (`lt_restart`); under lt2 the compose calls it each frame for a reload |
| `lt_settings`, `lt_mode_drawn` | split | `lt_mode_drawn` only says whether the mode draws; `lt_settings` reads the old pass's `HALO_LT_*` |
| `xgpu_vulkan_lt_block_filter`, `lt_block_kind` | old | `HALO_LT_DROP`, a check of the old pass's kinds (called by the stream in any mode, a no-op without it) |
| `lt_draw_at`, `lt_scaled`, `lt_scale_for`, `lt_scale_corners`, `lt_scales`, `lt_prepare`, `lt_main_pipeline`, `lt_pass_inputs`, `lt_pass_draw`, `lt_storage`, `lt_half*`, `lt_reservoir_draw`, `lt_reservoir_usage`, `lt_wave_usage`, `lt_di_*` (the unified direct light, ReSTIR), `lt_table`, `lt_texel`, `lt_light`, `lt_gel`, `lt_record`, `lt_power`, `lt_set`, `lt_emitter_*`, `lt_lamp_*`, `lt_object_lamp_*`, `lt_sky_stand_in`, `lt_fog_sky`, `lt_flashlight_index`, `lt_emitter_visibility`, `xgpu_vulkan_lt_reshade`, `xgpu_vulkan_lt_table_halves`, `lt_restart`, `lt_state_log`, `lt_image*`, `xgpu_vulkan_lt_images`, `lt_dump*`, `lt_dumps_read` | old | reached only from `lt_draw_at` (the old frame) and `lt_prepare`; none from lt2 or a stream branch lt2 takes |
| `xgpu_vulkan_lt_guides_on`, `_guides_get`, `lt_raster_materials`, `lt_guide_view`, `lt_half_signed`, `xgpu_vulkan_lt_guide_view_read`, `lt_indirect_fold`, `lt_di_drawn` | old | Ray Reconstruction's guides (lt2 forces Super Resolution) and the replay's guide views |
| `xgpu_vulkan_lt_work`, `_work_note`, `_work_launch`, `lt_work_turn` | old | the old pass's draws' list for the replay (`lt_work`); lt2's kernels are named by kernel times |
| `xgpu_vulkan_lt_checkpoint_*`, `lt_checkpoint_*`, `struct lt_history`, `LT_STATIC_FIELDS` | old | the replay's `rt_checkpoint`: only the old pass's histories, the denoiser's, the store's kept half |

### `xgpu_vulkan_lt_indirect.c`, `xgpu_vulkan_rt.c`, `xgpu_vulkan_lt_lights.c`, `xgpu_vulkan_lt_sky.c`

| Functions | Class | Evidence |
| --- | --- | --- |
| `xgpu_vulkan_lt_fog_given`, `_fog_record`, `_fog_colours`, `_fog_eye_share`, `_fog_screen_ramp`, `_fog_now`, `_fog_screen_now`, `indirect_fog`, `indirect_fog_colour` | lt2 | the fog's state the stream records and `lt2d_air` and `xgpu_vulkan_lt2_volume_draw` read (`xgpu_vulkan_lt_fog_now`, `_fog_screen_now`) |
| every other function of `_lt_indirect.c` (the grid, bounce, specular, cache, store frames, light tree pass, `xgpu_vulkan_lt_indirect_glass*`, `_indirect_rays`, `_indirect_on`, `xgpu_vulkan_lt_fog_sky`) | old | reached from `lt_draw_at`/`lt_prepare`, or from stream branches lt2 returns before (the glass: `xgpu_vulkan_stream.c` returns after lt2's glass); `_indirect_on` is read by `xgpu_vulkan_gi.c` only to keep the old light bound |
| `rt_store_make`, `xgpu_vulkan_rt_store_lattice`, `_store_info`, `_store_emitters`, `_store_texels_in`, `rt_store_hash_words` | lt2 | lt2's bake's lattice (`xgpu_vulkan_lt2_bake.c`) |
| `xgpu_vulkan_rt_store`, `_store_kept_half`, `_store_checkpoints`, `_checkpoints_on`, `_radiance_cache`, `_cache_air`, `_light_tree`, `_textures_same`, `_emitters_still`, `rt_emitter_objects_still` | old | called only from the old pass's files |
| `xgpu_vulkan_rt_changes` | kept | no caller, but the scene's changes (#1699) are lt2's, not the old pass's |
| `xgpu_vulkan_rt_prepare`, `_ready` | lt2 (unused today) | only `lt_prepare` calls them: under lt2 the scene's own kernels (instances, emitters, skinning, micromaps) are not made at the map's preparation but at first use. Keep and call from lt2's prepare |
| the rest of `xgpu_vulkan_rt.c` (meshes, hit set, emitters' list on the GPU, skinning, micromaps, scene records, instances) | lt2, other | lt2's kernels trace the scene; the world AO, ray-traced shadows and reflections use it in classic |
| `xgpu_vulkan_lt_lights`, `_lights_window`, `_light_changes`, `_lights_forget`, `_lights_receive`, `_lights_take`, `_lights_reset`, `_lights_on`, `_emitters`, and their statics | lt2 | lt2's lights and bake, the replay's light-list unit, the switch |
| `xgpu_vulkan_lt_object_lamps` | old | only `xgpu_vulkan_lt.c`'s lamp rows; the list still carries them (the stream's format unchanged) |
| `xgpu_vulkan_lt_light_still` | kept | no caller, but the lights' still class (#1699) is lt2's, not the old pass's |
| `xgpu_vulkan_lt_sky_*`, `sky_*` | lt2 | `lt2_draw` and the bake; `xgpu_vulkan_lt_sky_prepare` is only called by `lt_prepare`, so lt2 never prepares the sky's pipeline: call it from lt2's prepare |

### Kernels (`port/linux/vulkan/lt`; `tools/vulkan_lt_shaders.py`'s `KERNELS`)

| Kernel or include | Class | Evidence |
| --- | --- | --- |
| `lt2_*` (every kernel and include) | lt2 | `LT2_KERNELS` |
| `compose.frag` (with `lt2_light_read.glsl`, `lt2_highlight.glsl`) | lt2 | the compose |
| `sky.frag`, `sky.glsl`, `e1.vert` | lt2 | the sky map (`e1.vert` is the sky's triangle over the window; the old pass's E1 used it too) |
| `material_draw.frag` (and `MODEL`), `material.glsl` | lt2 | the material pass |
| `omm.comp`, `omm_windows.comp`, `instances.comp`, `emitters.comp` | lt2, other | `xgpu_vulkan_rt.c` |
| `camera.glsl`, `fog.glsl`, `hash.glsl`, `scene_records.glsl` | lt2 | included by lt2's kernels (and the compose) |
| `e1.frag` and its 50 variants (`LT_INDIRECT`, `LT_PART_*`, `LT_DI*`, `STORE_*`, `LT_RAYGEN`, `LT_HIT_OLD`, the `_radv` copies), `di.glsl`, `indirect.glsl`, `indirect_cache.glsl`, `light_tree.glsl`, `store.glsl`, `store_bake.glsl`, `gradient_pixel.glsl` | old | included only by `e1.frag` |
| `denoise_*.frag`, `denoise_common.glsl`, `denoise_pair.glsl` | old | the denoiser |
| `scale.frag` (`DOWN`, `UP`, `MATERIAL`) | old | `lt_scaled` alone; lt2 scales with `lt2_scale_down.comp` |

11,701 lines of GLSL are old; 2,946 of the non-`lt2_` GLSL stay.

### Bindings, sets and stream records

| Item | Class | Evidence |
| --- | --- | --- |
| `XGPU_VULKAN_BINDING_RT_BOUNCE` (10) | lt2, other | lt2's light (`xgpu_vulkan_rt_bounce_set(lt2.final)`), `display.rt_bounce`'s |
| `XGPU_VULKAN_BINDING_LT_TABLE` (11), `xgpu_vulkan_lt_table_set` | old (the setter) | the forward receivers' light table: set only by `lt_table`. Under lt2 the binding names the bounced light's image, lt2's light (below) |
| `XGPU_VULKAN_BINDING_LT_GRID` (12), `xgpu_vulkan_lt_grid_set`, `_grid_bound` | lt2 | lt2's lit air and volume bind it |
| `XGPU_VULKAN_BINDING_LT_GLASS` (13), `xgpu_vulkan_lt_glass_set` | lt2 | lt2's glass |
| `XGPU_VULKAN_BINDING_LT_SKY` (14), `xgpu_vulkan_lt_sky_set` | lt2 | the sky map |
| `XGPU_VULKAN_BINDING_LT2_READ` (16 on) | lt2 | |
| the hit set's bindings 2, 3, 5, 6, 7 (the radiance cache, the light tree, the skinning's output for it, the cache's open air, the light store's texels) | old | read only by `e1.frag`'s includes; lt2 reads the hit set's 0, 1 and 4 |
| `XGPU_VULKAN_BINDING_STORE` | other | the interlocked draws' store image (not the light store) |
| `XGPU_STREAM_LT_LIGHTS`, `_LT_INPUTS`, `_FOG`, `_LT_EFFECTS`, `_LT_MATERIAL_NAMES` | lt2 | |
| `XGPU_STREAM_VISIBILITY_RAYS` | old (its tracing) | traced only by the old pass's light-tree kernel; under lt2 a test counts 0 (below). The record stays: the game sends it |
| `XGPU_STREAM_RT_BOUNCE` | other | `display.rt_bounce` |

### Settings

No `config.toml` setting steers the old pass alone. `display.ray_traced_lighting` (`HALO_RAY_TRACED_LIGHTING`) turns
the ray-traced lighting on (lt2 too); lt2's light is shown at exposure 1, as Classic's (the auto exposure,
`xgpu_vulkan_exposure.c`, once `display.rt_auto_exposure`, is a test's alone: `HALO_RT_AUTO_EXPOSURE=1`). The old pass's
knobs are environment variables:

| Variables | Class |
| --- | --- |
| `HALO_LT_E1` (host: the mode; guest: `lt_lights.c`'s switch), `_E1_DUMP`, `_E1_DUMP_DIR`, `_E1_DUMP_EVERY`, `_E1_DUMP_FINAL`, `_E1_DUMP_REACH`, `_E1_UNSHADOWED`, `HALO_LT_DI`, `_DOME`, `_DROP`, `_GRID`, `_GRID_LIST`, `_GUIDES`, `_GUIDE_VIEW`, `_HEROES`, `_INDIRECT`, `_KIND_OFF`, `_MASK`, `_MATERIAL_RAYS`, `_ONLY`, `_RESTIR`, `_REUSE`, `_SCALE`, `_SPECULAR`, `_SPECULAR_DUMP`, `_STATE_EVERY`, `_STATE_FROM`, `_STATE_LOG`, `_STORE`, `_TABLE_LOG`, `_SKY_DUMP`, `HALO_LT_DENOISE_*` (9), `HALO_LT_SHINE_VIEW` | old |
| `HALO_LT_SHADER_DIR`, `HALO_LT_SKY_LIGHT`, `HALO_LT_SUN`, `_SUN_ANGLES`, `_REAL_SKY`, `_LIGHTS`, `_LIGHTS_DUMP`, `_LIGHTS_RECEIVED`, `_INPUTS`, `_EMITTERS`, `_MATERIAL_CHECK`, `_MATERIAL_CHECK_REPORT`, `_MASKING_DRAWN`, `_TWINS_LOG`, `_GRID_LOG`, `_GRID_VIEW`, `_SEND_COMPOSED`, `HALO_LT_UNIT` | lt2 (the list, the sky, the material pass, the kernels' folder, the replay's unit) |
| `HALO_LT2_VIEW`, `HALO_LT2_*` (lt2's own) | lt2 (`HALO_LT2` itself is gone: the ray-traced lighting is lt2) |
| `HALO_RT_BOUNCE_*`, `HALO_RT_REFLECTIONS_VIEW`, `HALO_RT_EMITTERS_CPU`, `HALO_RT_EXPOSURE_*` | other / lt2 |

### Tools

| Tool | Class |
| --- | --- |
| `tools/vulkan_lt_shaders.py` | lt2 (its old `KERNELS` entries go) |
| `tools/rt2_bench.py` | split: the recordings, hosts, copy, remake and keep layers (`rt2_bench_*.py`) and its timing stay; its terms, triage, denoiser views, checkpoints and `REFERENCE_ENV` are the old pass's (step 4 repoints the reference) |
| `tools/lt2_reference.py` | lt2 (step 4: its reference from lt2's own mode) |
| `tools/test_rt2_bench_denoiser.py`, `tools/test_rt2_cache_layout.py`, `tools/rt2_effect_k.py`, `tools/rt2_scorecard.py`, `tools/rt2_reload_check.py` | old (each drives or checks the old pass's kernels, denoiser or `HALO_LT_E1` modes) |
| `tools/test_rt2_bench*.py` (the rest), `rt2_bench_*.py`, `rt2_clips.py`, `rt2_stability.py`, `rt2_emitter_screen.py`, `rt2_lightdata_audit.py` | lt2 (recordings, rigs, the game's pictures; `rt2_emitter_screen.py` names the denoiser only in its notes) |
| `tools/harness/tests/test_lt_camera.py`, `test_lt_light_changes.py`, `test_lt2_*`, `tools/test_lt2_*.py`, `lt_emitters_data.py`, `rt_truth/emitters.py`, `lt2_materials.py`, `test_rt2_light_colour.py` | lt2 |

### Where lt2 calls into the old pass's C

- `xgpu_vulkan_lt2.c`: `xgpu_vulkan_lt_guides_image`, `xgpu_vulkan_lt_sky_frame`, `xgpu_vulkan_lt_settings_generation`,
  `xgpu_vulkan_lt_shaders_reloads`; `xgpu_vulkan_lt2_kernel` and `_kernel_built_in` live in `xgpu_vulkan_lt.c`.
- `xgpu_vulkan_lt2_bake.c`: `xgpu_vulkan_lt_sky_image`, `xgpu_vulkan_lt_lights`, `_lights_window`, `_emitters`,
  `xgpu_vulkan_lt2_kernel_words`, and `xgpu_vulkan_rt.c`'s store lattice.
- `xgpu_vulkan_lt2_lights.c`: `xgpu_vulkan_lt_light_changes`, `_lights`, `_lights_window`, `xgpu_vulkan_lt_fog_now`,
  `_fog_screen_now` (`xgpu_vulkan_lt_indirect.c`).
- `xgpu_vulkan_lt2_volume.c`: `xgpu_vulkan_lt_fog_now`, `_fog_screen_now`.
- `xgpu_vulkan_lt2_reflect.c`: names `xgpu_vulkan_lt_indirect_glass` in a comment only.
- `xgpu_vulkan_exposure.c`: `xgpu_vulkan_lt2_kernel`.
- Into lt2 from the old pass: `xgpu_vulkan_lt_draw`, `_prepare`, `_compose` (lt2's highlight), `_live`,
  `_inputs_next`, `_kernels_reload` branch on `xgpu_vulkan_lt2_on`.

### Found while mapping (lt2 today)

- The game's ray-counted visibility tests (`XGPU_STREAM_VISIBILITY_RAYS`: the glows' and lens flares' occlusion,
  `rasterizer_widget_port_occlusion_rays`) were traced only by the old pass's light-tree kernel; under lt2 none was,
  each counting 0. Lane I's `lt/lt2_visibility_rays.comp` (`xgpu_vulkan_lt2_visibility.c`) traces them now, whenever
  the ray-traced lighting is on.
- `xgpu_vulkan_rt_prepare` and `xgpu_vulkan_lt_sky_prepare` run only in the old pass's map preparation: under lt2
  the scene's own kernels and the sky's pipeline are made at their first use.
- The compose's kernels come from `lt_shaders`, which makes every old kernel too and restarts the old pass's state;
  under lt2 the compose calls it each frame (for a reload).
- `display.ray_traced_lighting` has no row in `port/linux/README.md`'s settings table, and its text still says "one
  light-transport pass through a denoiser".
- Halo's forward receivers (the shader emitter's one light model's: a lit draw with no pass light of its own,
  `xgpu_spirv.c`'s `lt_forward_*`) read the old pass's light table at `XGPU_VULKAN_BINDING_LT_TABLE`. The old pass
  bound its table there; with lt2 nothing does, and the binding names the bounced light's image in its place, which
  is lt2's light: the receivers read its texels as light rows (as many as the image is high). Kept as it is when the
  old pass goes (the picture unchanged); it wants its own change, the receivers lit by lt2 or classic again.

### Retired (`rt2/lt2-retire`)

The old pass is gone: `xgpu_vulkan_denoise.c`, `xgpu_vulkan_lt_indirect.c` (its fog's state kept as
`xgpu_vulkan_lt_fog.c`), the old frame of `xgpu_vulkan_lt.c` (the file is the shared base alone now, 600 lines of
5,400), `e1.frag` and its includes, the denoiser's kernels, `scale.frag`; in `xgpu_vulkan_rt.c` the radiance cache,
the light tree, the light store's texels and the checkpoints (the lattice kept for the bake), and the hit set's
bindings only they read; DLSS Ray Reconstruction's host side (`xgpu_vulkan_dlss.c`; the add-on's module keeps the
feature, its ABI unchanged) with `tools/vulkan_dlss_shaders.py`; the replay's `rt_checkpoint`, its `work` and its
denoiser's check; the old pass's tools and tests (`rt2_effect_k.py`, `rt2_reload_check.py`,
`test_rt2_cache_layout.py`, `test_rt2_bench_denoiser.py`, `test_rt2_bench_keep.py`). `xgpu_vulkan_lt_prepare` now
prepares the sky map's and the scene's own kernels with lt2's.

The raygen pipelines (`xgpu_vulkan_trace`, the shader binding table, the work lists and the reorder) went too, the
maintainer's decision, in a commit of their own: the device no longer asks for VK_KHR_ray_tracing_pipeline and
VK_NV_ray_tracing_invocation_reorder (NVIDIA's), and `XGPU_VULKAN_USAGE_STORAGE`, which only those devices honoured,
is gone (lt2's glass layer asks `XGPU_VULKAN_USAGE_COMPUTE`, a storage image on every device). Kept, each for a
decision of its own: the shader emitter's forward receivers' light table (above); the guest's object lamps in the
light list (the stream's format, read by nothing); `rt2_bench.py`'s triage, view, terms and reference (the old
pass's workbench, which wants reworking for lt2: its checkpoints are off, every job a replay from the start).

