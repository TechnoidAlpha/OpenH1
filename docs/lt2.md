# lt2: the new ray-traced lighting pipeline

lt2 is the ray-traced lighting (`display.ray_traced_lighting`): it draws the frame's light in the old light pass's
place (`port/linux/vulkan/xgpu_vulkan_lt.c`'s `xgpu_vulkan_lt_draw`). Everything around it stays shared: the pre-pass and its inputs, the material pass, the ray-traced scene,
the sky map, the compose, DLSS. lt2 writes the same light image the old pass's FINAL writes, so the compose and Halo's
own shaders read it unchanged.

Why: #1717's ceiling test (4K, b30's 1814 demo, the 4090) cut everything #1717 planned to cut from the old pass and
still measured 13.37 ms p50. The old pass samples every light every frame and spends most of its time cleaning up the
noise that makes. lt2 computes what is still once and traces only what changes. Its budget is 8.33 ms at 4K (1080p
internal, DLSS Super Resolution), p90, on b30, a10 and a50.

## Experimental source-lit path

The Vulkan host can light opaque world and character surfaces directly from Halo's lights, emissive geometry and
sky tags. Enable the ray-traced lighting setting and start the game with `HALO_PT=1`. From a Linux x86-64 source
build, both switches can be set at launch.

```sh
HALO_RAY_TRACED_LIGHTING=1 HALO_PT=1 build/linux_x86_64/halo
```

The default wavefront tracer keeps sun and static lamp samples in the direct lighting
reservoir. A changing light only participates at the current surface, in the current
frame. This keeps an expired, moved or reassigned light from inheriting the previous
winner's weight. It also removes the per-frame upload of the light ID lookup table.

At each camera hit the shade pass visits the cell's changing lights. It evaluates
diffuse and specular lighting at the same sampled point on each emitter and selects
one with probability proportional to the sum of those lobes' luminance. If all lights
are visible, every possible winner reconstructs the same total luminance. Color and
the split between lobes can still vary. One visibility ray tests the winner. The
flashlight gets a separate test. The number of candidate evaluations grows with the
cell list, while the shadow ray budget stays fixed.

At a wavefront bounce, the playable tracer evaluates a single changing light
directly. For cells with two or more changing lights it samples the cell's
strength distribution once. Within
18 world units of the camera it first evaluates the flashlight if present. The raw
reference evaluates the entire list. The paths share one evaluation loop so lanes
with different list lengths can shade together. Keep the random draw inside the
loop because evaluating the flashlight can advance the hit's random state.

`HALO_PT_UNIFIED_DI=0` selects the older direct lighting pair for comparison.
The two pairs use different reservoir layouts and must be selected together.

The Vulkan host retains the last uploaded emitter rows and updates the span from
the first changed row through the last. The grid kernel rebuilds the union of
currently and previously occupied 4×4×4 bricks. Old cells must be cleared because
all lists share an allocator that resets each build. A window move or invalidated
grid still rebuilds every cell. A skipped material pass leaves the rebuild pending.

Object glows outside the camera frustum can illuminate a reflected surface.

This launches native 4K input on an RTX card with the [DLSS add-on](temporal-aa.md#the-add-on) installed.

```sh
HALO_RAY_TRACED_LIGHTING=1 HALO_PT=1 HALO_PT_RR=1 HALO_TEMPORAL_AA=dlss \
HALO_WINDOW_SIZE=3840x2160 HALO_RESOLUTION=native HALO_RENDER_SCALE=1 HALO_LT2_SCALE=1 \
HALO_DYNAMIC_RESOLUTION=false HALO_FRAME_GENERATION=off build/linux_x86_64/halo
```

`lt2_pt.comp` starts at the rasterized surface, evaluates diffuse and rough GGX reflection, samples registered
sources with visibility rays, and follows a diffuse or specular continuation through the posed ray-tracing scene.
For the static sources, eight candidates share one visibility ray. Selection accounts for the receiving
surface's diffuse and glossy response to each candidate. At a reflecting model, the original game looks up a
direction in an artist-blurred cube map. PT measures the angular blur of that cube and uses it for the model's
GGX roughness at camera and bounce hits. The model's multipurpose reflection mask and the tag's perpendicular
and parallel reflection colors determine its normal and grazing reflectance. PT and the specular albedo supplied
to Ray Reconstruction use both endpoints. On curated metal models the multipurpose blue channel
interpolates from painted dielectric (F0 of 0.04) to exposed metal. Camera and secondary hits
use the same conversion, including the original cubemap tint.

For an environment shader with a curated metal reflectance (F0 of at least 0.2), the table value
describes exposed metal. The engine's texture and bump masks determine how much of it reflects at
each texel. The path tracer applies that coverage at both normal and grazing incidence, including
secondary hits. Ray Reconstruction receives the same masked material as the camera ray.

In the one-bounce wavefront tracer, unified direct lighting saves the selected light's
target density in 14 spare bits of the reservoir. A neighbor can read the original
density even when the two pixels have different materials. It still evaluates the light
at the receiving surface.

The wavefront tracer builds its world-space light grid from the local lamp records
and the fixture rows they reference. A structure change invalidates visibility even
when the lamps match. The sky and suns share the lamp upload but do not enter this
grid. A change to them alone still updates lighting and its history.

After six matching samples on a static surface, unified direct lighting can drop from
four static lamp proposals to two. Both budgets give the near list three quarters of
the weight and the global list one quarter. Without a near list all draws are global.
Moving objects, narrow highlights and large roughness changes keep four proposals.
The spatial pass tries one random neighbor for direct lighting. To compare the
previous search budget, compile the shade override with `-DWF_DI_SPATIAL_TAPS=3`.

Only the static lamp and sun pass can mark a sample fully visible. The shading
pass can skip a shadow ray for that pixel's own verified winner. It always tests
a neighbor's winner. To audit this optimization, compile the shade override with
`-DWF_DI_RETRACE=1`. Compare a warmed indoor view with and without the override.
A large brightness difference indicates a disagreement about occlusion. The
changing-light traversal that excludes owners is absent from the persistent pass.

At ordinary structure bounce hits, the default playable sampler pairs a nearby and a
global draw. It samples visibility less often for dim contributions and weights the
survivors by the reciprocal of that probability.

Bounce rays run in horizontal stripes. Structure and model hits grow from opposite
ends of one array, since a closest hit belongs to only one queue. The buffers reserve
68 bytes per ray (72 with global sorting) plus four bytes per pixel. The automatic
stripe fits the maximum ray count for every pixel into the smaller of 256 MiB and
one twelfth of device-local memory. The 24-bit ray offset and the device's storage
buffer range also limit an explicit `HALO_PT_WAVEFRONT_STRIPE`.

Trace and shade put initial diffuse and glossy samples in the current frame's
reservoirs. Combine reads each pixel's samples before replacing them with temporal
results. The previous frame stays read-only. This saves two position and two radiance
images, or 48 bytes per pixel. Once all stripes finish, spatial reuse streams neighbors
through pairwise MIS. Spatial winners affect only the displayed frame, so copies of
one path cannot spread recursively through history. Forward and reverse shifts use
reciprocal solid-angle Jacobians. Extremely distorted pairs are excluded in both
directions so the two MIS weights agree about whether the path can be shifted.

The surface record already stores roughness. Glossy history uses the spare byte to
refine the source shading normal. Keep the decoded normal at full precision through
the GGX evaluation. Rounding to half precision can move the peak of a narrow lobe.
Ray Reconstruction gets the weighted mean disparity of the reflection candidates
converted back to distance, independent of the random choice for visibility.

With Ray Reconstruction, a one-sample pixel eligible for both diffuse and glossy reuse
alternates lobes on a checkerboard. Each glossy turn combines a fresh observation
with up to six previous draws, the same nominal twelve-frame budget used for a
glossy ray every frame. A ray rejected below the horizon counts as a zero observation.
On the diffuse turn there was no glossy draw. A reflection can fill that gap only if
the reprojected pixel was on the previous glossy phase and its lobe still overlaps.
This prevents a one-pixel motion from chaining frames with no new observation.
Other single-sample paths scale the glossy history length with the probability of
drawing a glossy ray.

At a glossy secondary hit the directional variant keeps the reflected sky, direct
specular and glossy terminal contribution at the camera receiver that sampled them.
Only the diffuse estimate used by the world-space cache can reconnect to another
receiver. The local term averages actual glossy draws, including zero returns.
The history image stays at two 32-bit words per pixel. One stores the weighted
diffuse radiance using three 8-bit mantissas and a shared exponent. The other stores
the local reflection in RGB9E5. Compile the two shade kernels, combine and reuse
together with `WF_DIRECTIONAL=0` for the previous encoding. Never mix the layouts.

Carried winners and spatial winners need current visibility. A fresh center path already
has it. The diffuse reservoir records the winner in bit 8, consecutive frames without a
draw in bits 9 through 11 and relative change in bits 12 through 15. In automatic
one-sample Ray Reconstruction mode, stable static receivers can defer one of two
or three of four diffuse turns. Invalid reprojection, a large change or six frames
without a draw force a refresh on the next diffuse turn. A deferred receiver still
participates in temporal and spatial reuse.

The world-space cache tracks agreement across two recent updates in the sign bits
of the nonnegative red and green channels. A converged static cell without moving
lights can refresh on one in 128 rays. Uncertain cells keep the one in 32 cadence.
Two substantial changes in succession reduce the weight of old lighting.

The diffuse lighting per unit albedo and the already-weighted specular radiance occupy separate halves of the light
image. The final material pass applies albedo, adds specular radiance and surface emission, and applies the game's
fog and display mapping. Opaque lighting uses fixed exposure in this mode. The painted sky, forward effects, glass
and water still use the existing renderer. The sky lighting uses the authored ambient color and directional fills.
On a map load, PT measures the emissive materials, publishes the static light table and builds the nearby
light lists for each structure triangle. Play can begin once those inputs are ready and the renderer has
drawn four complete frames. The per-texel irradiance buffers and their solve belong to hybrid lighting and
explicit bake diagnostics. PT still shares the structure geometry and scene light registration with hybrid.
Levels can require work to recover the sources that produced the original baked lighting.

The Silent Cartographer's south gate illustrates this. The two lamps flanking its center door share a generic
white light tag with intensity 0.1. Their scenario placements give them a warm color and intensity 0.5. The
guest records both the tag power and the available placement power. PT uses the placement for nongelled point
and spot fixtures when positive color and intensity are present. A fresh recording carries these fields. Older
recordings and empty placements use the tag power. The light dump exposes `placement_power` and `placement_range`
alongside the tag values.

| Launch option | Effect |
| --- | --- |
| `HALO_PT_SPP` | `auto` or unset assigns one path to ordinary surfaces, three to reflective first-person surfaces, and two to other non-mirror surfaces with perceptual roughness below 0.5 and view-dependent Fresnel reflectance of at least 0.2 in any color channel. A number from 1 through 16 fixes the count for every lit pixel. Held reference mode defaults to one fixed path. |
| `HALO_PT_FEEDBACK=1` | Samples half of eligible primary static-light candidates from the previous frame's visible contributions. `control` builds and validates the same tables with the same budget and draws all candidates from the usual proposals. Both are experimental and off by default. |
| `HALO_PT_FEEDBACK_CANDIDATES` | Candidate count from 1 through 8 for primary receivers in tiles with usable history. The default is 8. Secondary hits and empty tiles always draw 8. |
| `HALO_PT_SECONDARY=1` | Uses visible emitters from the previous frame to guide direct lighting at the first bounce on structure geometry. `budget` draws from the original distributions at the same candidate count. `control` also maintains the two proposal tables. Unset or `0` selects the original eight-candidate tracer. This option takes precedence over primary feedback. |
| `HALO_PT_SECONDARY_CANDIDATES` | Candidate count from 1 through 8 at an eligible structure hit, including when its history is empty. Defaults to 4. Primary surfaces, object hits and deeper bounces use 8. |
| `HALO_PT_BOUNCES` | Surface bounces after the primary hit, 1 through 8, default 1. |
| `HALO_LT2_SCALE` | Lighting divisor, 1 through 4. Source-lit PT defaults to 1 and traces at the full raster input resolution. |
| `HALO_PT_RR=1` | Requests NVIDIA DLSS Ray Reconstruction for a single view with a floating-point scene buffer (`display.hdr=auto` or `on`). Requires `HALO_TEMPORAL_AA=dlss` and the DLSS add-on. A render scale of 1 uses native input. For a 4K output, `HALO_RENDER_SCALE=0.6666667` uses DLSS Quality from 2560×1440. |
| `HALO_PT_REFERENCE=1` | Runs the same estimator with playable filtering disabled. The replay can accumulate its output across held plays. |

Feedback stores one shadow-tested, BRDF-weighted primary contribution per 4×4 pixels.
Before the next trace, `lt2_pt_feedback_tiles.comp` reprojects those sparse samples with motion, owner,
mesh, material, normal and depth checks. Each 16×16 tile receives four emitter IDs weighted by their
observed contribution. The trace samples fresh positions on those emitters, evaluates the receiving
surface and traces current visibility. Its proposal PDF includes duplicates in the tile and the global
and near-light probabilities. Changes to the visible emitter table, camera history, viewport or resolution
start a new history. Reference mode always uses its original proposals. To count proposal activity with a
shader override, compile the feedback trace kernel with `PT_FEEDBACK_DIAGNOSTICS`. The raw diffuse
RGB channels then contain tile eligibility, the number of actual tile draws and total primary candidates.

Secondary guidance keys a hit by its structure triangle and the outgoing direction in an 8×8
octahedral map. One path in sixteen can record the emitter it saw, weighted by its visible
contribution to the material at the hit. Each of the 65,536 buckets can hold three emitter IDs.
An exact key match lets the next frame draw each occupied slot with probability 1/6. The remaining
probability goes to the existing power and triangle-local distributions. The sampler accounts for
repeated IDs in the combined probability. Each hit draws a fresh position on the selected light,
evaluates its own material and casts its own shadow ray. The two tables occupy 2 MiB in total.
Camera cuts, missed frames, resolution changes and changes to the emitter list discard history.
Held references and partial viewports use the original sampler.

`lt2_pt_resolve.comp` reconstructs playable lighting before composition. It reprojects with the raster motion
vectors (including skinned models), falls back to the previous camera for the BSP, and tests receiver, material,
normal and depth before reusing history. The glossy filter gathers current samples over matching roughness
and specular mask, including a second ring of neighbors on rough reflective surfaces. An isolated peak is
limited using the next-brightest compatible tap when the neighborhood has enough samples. This filtering
can dim a thin highlight. Glossy history is bounded by the inner neighborhood and lasts up to four frames.
Diffuse gathers neighbors near the receiver's plane on static geometry. The confidence of that estimate
controls how quickly it responds to a changing shadow or flash. Diffuse history reaches 24 frames on the
world, twelve on other objects and four on the first-person model. Camera cuts,
resolution changes and skipped frames begin fresh history.

With Ray Reconstruction active, the renderer gives NGX the current noisy image before the playable spatial
and temporal filters. It supplies diffuse and specular albedo, world-space shading normal, roughness,
specular hit distance, depth, motion vectors and camera jitter. The HUD is composed afterward. An unavailable
feature or rejected evaluation falls back to the existing rendering path.

### Compare a change

For repeatable comparisons across multiple maps, use the [path tracing lab](pt-lab.md).
It pairs two playable builds, times each on the same streams, and writes a local browser
report with synchronized playback, peak inspection and held high-sample references.

`b30_beach_gate` in `tools/rt2_clips.py` stages the landing-zone firefight, cuts to the south gate, moves inside
and turns toward daylight. Record it once with ray-traced lighting and render marks enabled. On the Vulkan machine,
give the comparison tool that recording, the replay from the build under test, and frame numbers from the recording.
The following example draws 60 consecutive frames and holds one of them. Actual frame numbers depend on the recording.

```sh
python tools/pt_compare.py beach.hrpl --replay build/linux_x86_64/halo_replay \
    --start 300 --count 60 --frame 326 --plays 64 --out build/pt-beach
```

To compare two revisions of the playable path tracer, supply the previous executable with
`--previous-replay`. The tool uses one fixed path for the moving frames unless you pass `--spp auto`
or another sample count. Request consecutive held poses to measure flicker. For example,
`--frame 625 --frame 626 --region strip 393 301 446 388` measures a crop of the cyan reflection on the
960×540 south-gate recording. Extend `--start` and `--count` to cover the requested frames.
The manifest reports the mean absolute luminance error for each pose. For adjacent poses it also reports
how much the change from one playable frame to the next differs from the change in the reference at those same
pixels. Both measures use display-linear luminance and share the candidate's high-sample reference.
For source diagnosis, `--bounces 1 --reference-bounces 4` also reveals energy that the playable path loses
at its bounce limit. Use equal depths to isolate sampling and reconstruction error.

The tool requires NumPy and Pillow. Its two PNG sequences use the same frame IDs. The held reference averages diffuse and
specular separately in scene-linear RGB before composition (1,024 samples per pixel in this example). It keeps
the raw float fields, their tile-level batch error, a three-way image and the playable image's RGB error in display space. A discrepancy that survives increasing the reference's
sampling budget points to the scene inputs, material conversion or transport model. A discrepancy confined to
the playable image points to sampling or reconstruction. Use a separate live run for frame-time percentiles.

For sparkle, compare the same warmed-up PNGs from two replay runs. Use one folder per build.
For a fixed camera, request consecutive `hold` shots. For moving frames, use `rt_frames` with
`every=1`. Choose a crop that stays on the same surface. The four crop values are left, top,
right and bottom in output pixels.

```sh
python tools/pt_stability.py --crop 950 850 2600 1450 before after
python tools/pt_stability.py --lag 3 --crop 950 850 2600 1450 before after
```

The first command measures changes from each pixel's median over the hold, including drift
as lighting converges. The second counts peaks above both neighboring frames at the given lag.
The tool reports brightness and deviations in 8-bit luma codes, and threshold crossings per
million pixel observations. Check the mean for changes in exposure. Moving edges and actual
flashes of light can also cross these thresholds.

To trace a flash back to a light or reused path, use the same held view and internal
render size. The coordinates below are an example. Replace them with a trace pixel
from `find`. Build the four instrumented shader overrides into a separate directory.

```sh
python tools/pt_probe.py find after --crop 950 850 2600 1450 --lag 3 --trace 1920 1080
python tools/pt_probe.py build build/probe
HALO_PT_PROBE=937,616 HALO_LT_SHADER_DIR="$PWD/build/probe" \
    build/linux_x86_64/halo_replay recording.hrpl --serve 2>probe.log <hold.jsonl
python tools/pt_probe.py report probe.log --csv probe.csv
```

In the report, `local_sums` lists static, changing and sun proposal weights before
visibility. Only the static and sun weights compete. The reported `light` identifies
the persistent winner. The `changing` pair gives the separate diffuse and specular
luminance after visibility, excluding the flashlight. The CSV includes the static
draw budget, cell size, temporal and selected light indices, direct and indirect
lighting, visibility tests, sample counts
and the source pixels for reused samples. These are shader values before reconstruction.
The pixel mapping is approximate with jitter and upscaling. A zero field can mean that
the path never ran. Readback skips busy slots and the last in-flight frames, so use
the logged frame numbers. Leave the overrides disabled for performance measurements.

To compare secondary light sampling in one executable, pass `--compare-secondary off guided --spp auto`.
Use `--compare-secondary budget guided --secondary-candidates 4` to isolate the effect of guidance at
the same candidate count. Each pair shares the recorded motion and held references. The manifest records
both sampler settings and the runner checks that the requested kernels dispatched.

The source-lit PT target on the RTX 4090 is an image close to native 3840×2160 at 120 rendered frames per
second, with frame generation off. Compare against a native 3840×2160 high-sample reference. Measure native
4K and DLSS Quality from 2560×1440, tracing at the full input resolution in each (`HALO_LT2_SCALE=1`).
Judge reconstruction on moving geometry, fine floor detail and reflected highlights. Measure whole-frame p90
against 8.33 ms and report p99 and the fraction of frames over budget. Verify the PT lighting, render and DLSS
output sizes in the renderer log. The comparison tool's `--pt-render-size 3840 2160` checks the final
candidate and reference dispatches. For live timing, advance the game by 1/120 second per rendered frame.
Offscreen runs measure throughput. A 120 Hz display is
needed to check presentation pacing.

### Reference implementations for the 4090

NVIDIA's RTXPT v1.9 sample uses contribution feedback from the previous frame to choose lights for
the next frame. It combines global power and feedback with a local sampler per screen tile, reprojected
using surface depth and motion. Halo already evaluates eight light candidates per shading point, chooses
one and tests its visibility. A comparison of feedback-guided selection can keep Halo's emitters, GGX
response, live shadow rays and full-resolution image while changing how those candidates are chosen.
The moving south-gate strip and the beach rifle exercise two different distributions of glossy light.
See the [RTXPT lighting pipeline](https://github.com/NVIDIA-RTX/RTXPT/blob/main/Docs/Design.md)
and the [RTXDI direct-light resampling guide](https://github.com/NVIDIA-RTX/RTXDI/blob/main/Doc/Integration.md).

RTXPT also updates a world-space radiance cache from sparse paths. Nearby surfaces can reuse that
estimate for indirect illumination. For Halo, compare cache updates around a moving actor, a muzzle
flash and a door opening against the held reference. Brightness missing from the held reference
also warrants inspecting the map's authored sources. Quake II RTX documents how its renderer
identifies emissive surfaces and supplies materials for a game originally presented with lightmaps.
See the [SHaRC integration guide](https://github.com/NVIDIA-RTX/RTXGI/blob/main/Docs/SharcGuide.md)
and [Quake II RTX materials](https://github.com/NVIDIA/Q2RTX/blob/master/readme.md).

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

The shipping lt2 lanes follow these rules.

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

