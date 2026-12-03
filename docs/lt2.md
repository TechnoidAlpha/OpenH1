# lt2: the new ray-traced lighting pipeline

lt2 replaces the old light pass's frame (`port/linux/vulkan/xgpu_vulkan_lt.c`'s `xgpu_vulkan_lt_draw`) behind
`HALO_LT2=1`. Everything around it stays shared: the pre-pass and its inputs, the material pass, the ray-traced scene,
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
| 4 | F direct | `LT2_IMAGE_DIRECT`, RGBA16F | the suns' (one shadow ray each) and the changing lights' (a short list, one ray each) direct light |
| 5 | G movers | `LT2_IMAGE_MOVERS`, RGBA16F | the objects' still light from a probe grid; the objects' shadows on the still light from the AO's proxies |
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

New kernels need no list: `tools/vulkan_lt_shaders.py` builds every `lt/lt2_*.comp`, `.frag` and `.rgen` it finds,
and `xgpu_vulkan_lt2_kernel("lt2_<name>.comp")` finds them. New C files in `port/linux/vulkan` are built by every
Vulkan build (the folder is globbed), so a new file must build for Linux, Windows and Android.

The old pass's GLSL (`lt/*.glsl` without the `lt2_` prefix) may be included read-only. Copy what needs changing into
your own `lt2_` file instead of editing it. The old pass stays as it is, as the reference.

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
