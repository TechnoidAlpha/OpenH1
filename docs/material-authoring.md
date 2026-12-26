# Offline material authoring

## Progress

Starting revision eb3d8151d, Linux arm64 release, local Xbox caches, Vulkan Adreno X2-90.
Keep recordings, tag extracts, guide buffers and screenshots under ignored build/materials.
First trials ran c40 in both modes. The control room includes moving enemies, animated holograms
and translucent overlays. Compare PT variants on one recorded frame, with a separate fixed-tick
classic recording and camera checks. The machine supports Vulkan ray queries but has no DLSS.

## Audit

* world_rt_game.c builds 128-byte environment and model evaluations by shader, permutation and
  draw class. world_rt.c associates triangles with evaluations. LT_MATERIAL_NAMES maps the ephemeral
  indices back to shader paths. The runtime table matches folded paths, then the most specific glob.
  HALO_LT2_MATERIALS replaces that table at startup. Keep existing glow, relief and lamp edits.
* rasterizer_xbox_environment.c and rasterizer_xbox_models.c describe the original passes.
  lt/material.glsl reproduces the masked detail, microdetail, self-illumination and reflection combiners.
  Blended detail can consume base alpha. Bump RGB can be a specular mask. Model multipurpose red is
  reflection, green illumination, blue change colour. Cubes inform intensity, blur or tint depending
  on the path. A reflection in the classic image need not imply exposed metal.
* lt2_pt.comp uses Schlick, Smith visibility, GGX VNDF, alpha = perceptual roughness squared,
  minimum alpha .001, approximate roughness-dependent diffuse share. The time-budgeted wavefront
  path has additional approximations including rough lobe folding, filtered normal variance,
  direct-light reservoirs and reduced secondary detail. No general layered or anisotropic BSDF or
  independently measured metallic channel. F0 >= .2 selects masked conductor behavior. The existing
  bump_scale is for LT2 reflections, not a general PT normal control. Do not reinterpret it.
* The native raster material pack, ordinary guides and bounce evaluators have distinct paths.
  lt2_pt_guides.comp uses a split-sum specular estimate, smooths luminous pixels and uses surface
  matching for hit distance. The wavefront fast path can lose bump variance when overriding
  roughness. Inputs include geometric normal, ray depth and owner. Motion uses previous transforms.
  Guide parity and temporal behavior need device tests.
* capture.py and rt2_clips.py supply isolated runs, debug_camera_set and classic settings.
  halo_replay --serve holds a frame, can average raw reference light before composition, and
  reads back linear views. pt_lab.py and pt_probe.py cover timing, stability and DI diagnostics.
  The replay draw ID is different from a lighting material ID.

## Checkpoint on 2026-12-15

The prototype is opt-in. It has 29 reviewed shader paths in eight active families, including seven
two-endpoint finishes. The library also has a rough steel candidate. Values are artistic estimates.
All 29 have a representative crop, a rationale and a confidence rating in
[decisions.json](../tools/pt_art/decisions.json). The values and ranges in
[families.json](../tools/pt_art/families.json) are perceptual roughness and linear normal-incidence
reflectance. The point of the material family is to keep a consistent response across maps.
Do not adjust the palette or invent a new roughness floor to fix a lighting problem.

The local inventory covers 24 caches, 522 folded environment and model shader paths, 661
bitmap paths, 350 base paths and 657 unique first-bitmap payload hashes. 212 paths are used
on BSP batches. It includes models, including vehicle and weapon tags. The optical edits are
for interior surfaces. Transparent and effects shader classes and dynamic instance placement
are outside that inventory. An occurrence is a shader's presence in a map and its static BSP
material batches. Bounds, area, dominant triangle normal and UV density are in map units.
Digesting a first payload does not establish equality of all frames, faces or permutations.

| Scene | Views | Authored paths seen | Pixels covered |
|---|---:|---:|---:|
| Chill Out | 8 | 10 | 99.41% |
| Prisoner | 6 | 8 | 99.44% |
| A10 cryobay | 6 | 9 | 91.53% |
| C40 control room | 4 | 6 | 98.67% |

Paths overlap. The total is 12,108,883 of 12,441,600 opaque guide pixels, 97.33% of this
deliberately chosen sample. HUD text and transparent layers can sit over those guides. Whole-game
coverage is unknown. 29 classified and visually reviewed, 493 pending, zero certified across
motion, lighting and hardware, zero rejected shader paths. Three decisions have low confidence.
The decisions default to review. Mark validated only after broader checks and keep rejected
decisions in the source with their evidence.

### What I saw

I compared the original channel sheets, scene comparisons and the representative crops. The
first round used short references. For the final still comparisons I used 16 samples per play
and 16 plays averaged before composition, with three warmup frames, one bounce, 960×540
native SDR, no RR or auto exposure. Both PT columns share the replay executable, input stream,
kernel directory and frame sequence. No claim of complete convergence. Matching classic
uses a separate game recording, same camera sequence, FOV, time step and seed. The animation
and geometry are visually aligned but their equivalence across the two game runs is unverified.

* Chill Out's floor has a nearly uniform mask. The relief comes from the existing normal.
  The original PT image had a sharp white hotspot and a field of bright specks. A dielectric
  layer reduces both. In views 3, 5 and 7 I compared wall and patterned-floor roughness
  pairs 0.30/0.25, 0.46/0.30 and 0.54/0.39 at 128 spp. The middle pair keeps readable
  tile relief without a sharp spot on the wall. The embedded and editable versions yielded
  identical RGB in those three views. The green teleporter spill is still strong. Both PT
  modes logged a still light gel missing during bake startup. Check that input before
  trying to compensate for the difference from the blue-violet classic presentation.
* At the same floor camera I tried two additional white point lights separately. A higher
  left light reveals the trim and the end of the low wall. A low light on the right picks
  up the pattern strongly even after the change. The inlay responds differently from the
  sheet around it without any new height map.
* Prisoner's engraved floor and raised edge strips share aligned reflection coverage and
  relief. The joints break up the reflected bands. A broader rough lobe softens the blue
  hotspot on the large column. The bright white patch on the ground persists in both PT
  versions. Review the light and compositing separately. The catwalk has strong relief
  under grazing light and a warm pigmented base.
* A10's first bare-steel treatment made dark uprights look silver. The oxide estimate keeps
  them darker in the later view. The bright paint is distinct from the ribbed grates, and
  the yellow stripes are still legible. The green rectangles replacing detailed console
  art occur in both PT columns. The albedo diagnostic contains those details. Check the
  emissive and compositing paths before authoring more screens.
* C40's 0.18 mirror trial blurred the reflected lines. The 0.065 estimate preserves sharp
  reflections while retaining the border. The blue wash present in classic is missing
  in parts of the floor and wall. This remains an open lighting and legacy reflection issue.
  No automatic de-lighting, contrast correction or painted AO removal was applied.

### Shipped representation and selection

Set `HALO_PT_MATERIAL_MODE=0` for the original PT materials (default), `1` for the
reviewed constants and `2` for those constants plus per-pixel roughness. Classic is unchanged.
There is no new automatic classification mode. The sorted include uses 29 path pointers,
UNORM16 F0 and two UNORM8 roughness values per entry. On a 64-bit host the estimate is
1,590 bytes including terminated strings and structure padding, before linker overhead.
The development catalog, extracted images and explanations do not ship.

The host resolves a shader name when received. The normal exact or most-specific wildcard
entry from materials.toml supplies lighting, relief and other properties. The new overlay
then changes only roughness and F0 for an exact match. Manual fields in the decisions file
override the individual record, which inherits from its family. A valid HALO_LT2_MATERIALS
file replaces the default table and bypasses the overlay. Use the TOML exporter for trials
without relinking. The parser reads it on process startup, so use a fresh replay per trial.

The ordinary material buffer remains eight words. Bit 31 enables the recipe. Bits 10–17
encode the rough endpoint only when bit 9 (explicit tint) is clear. Tint wins a collision.
Linear environment mask red interpolates from the rough recess to the polished face.
The recipe uses existing samples, adds no textures, descriptors or GPU allocations and
creates no per-material shader variant. These seven maps need only one mix, so no compute
bake, BC or ASTC side cache was justified. The existing PT estimator interprets F0 of 0.2
or more as a masked conductor. This can retain a diffuse component. No additional metallic
scalar, IOR, clearcoat, anisotropy, absorption or transmission was fitted. Glass here denotes
the interface reflection of an opaque inlay.

The shared evaluator feeds primary reference, secondary hits, SER, native reuse and guide
fallback. Native raster and the wavefront BSP shortcuts consume the same endpoints. The
native path applies normal variance in roughness to the fourth power, the reference recovers
variance from quantized guide roughness, and fast paths can differ. Existing Schlick/Smith
and VNDF sampling are preserved, including the 0.18 minimum diffuse share in pt_diffuse_share.
That approximation is a reason to test energy conservation separately. Registered area
emitters use next-event sampling and suppress duplicate non-delta emission hits. I found
no general multiple-scattering correction in this reference BSDF. No white furnace, full
MIS audit or grazing shading-normal proof was completed. Ray-cone filtering, geometric
hemisphere checks, motion vectors and linear depth reconstruction remain as implemented.
RR uses the final or reconstructed roughness, boosts the diffuse guide on luminous surfaces,
broadens their roughness and computes split-sum specular albedo. Its specular hit distance
still depends on the sampled continuation. RR and SER behavior need device validation.

## Reproduce

Use a rendering host with local caches and a build of the game and replay from this tree.
The X2 is excluded from further rendering at the user's request. The trials used the RTX
4090 rig with matching cache hashes. Its scratch replay relinked the changed Vulkan objects
against the rig build and loaded the local SPIR-V. Source checkout eb3d8151d, older
embedded build stamp c7d8151d4. Keep generated data under ignored build/materials.

```sh
python tools/pt_inventory.py assets/maps/*.map
python tools/pt_inventory.py assets/maps/chillout.map --out build/materials/tile.png \
  --sheet 'levels/a50/shaders/covenant plate floor' 'levels/a50/shaders/covenant metal strips wide'
python tools/pt_finishes.py --check
python tools/lt2_materials.py --check
python tools/vulkan_lt_shaders.py --spv build/materials/spv
ninja linux_x86_64 linux_replay
bin=build/linux_x86_64
for map in chillout prisoner a10 c40
do
  python tools/pt_author.py record "$map" --bin "$bin"
  python tools/pt_author.py replay "$map" --bin "$bin" --label baseline --guides --spp 8 --plays 8
  for mode in 0 2
  do
    python tools/pt_author.py replay "$map" --bin "$bin" --label "ref$mode" --mode "$mode" \
      --spp 16 --plays 16 --shaders build/materials/spv
  done
done
python tools/pt_review.py chillout prisoner a10 c40
python tools/pt_review.py chillout --pick 5 475 420
python tools/pt_author.py bench prisoner --bin "$bin" --label timing --shaders build/materials/spv
python tools/pt_author.py bench prisoner --bin "$bin" --label held --held 1 --shaders build/materials/spv
python tools/pt_author.py bench prisoner --bin "$bin" --label stability --held 1 --stability --shaders build/materials/spv
```

Use a new label per trial. Record once per set of cameras, reusing the classic BMPs and PT
stream. Edit [pt_cameras.json](../tools/pt_cameras.json) or supply --cameras for new poses
in x, y, z, yaw, pitch, roll, FOV order. Use a fresh --out for a new recording. --indices
limits replay to selected zero-based poses. Keep both PT runs in the same order and collect
diagnostic guides in a separate baseline. --extra-guides adds specular and emission in a
second readback. The host replay service supports four accumulated views per request.
Use --table with mode 0 for new TOML candidates and --after to select that run for review.
Run pt_finishes.py without flags to regenerate the include for a selected finish.

```sh
python tools/pt_finishes.py --toml build/materials/trial.toml
python tools/pt_inspect_light.py build/materials/spv build/materials/white -6 5.2 1.55 0.45
python tools/pt_inspect_light.py build/materials/spv build/materials/rake -6 7.5 0.24 0.19
```

Use those shader directories as --shaders with both modes on Chill Out --indices 5.
These temporary reference-only kernels add a white point source at world position XYZ
with intensity in irradiance divided by pi at unit distance. They keep level lighting.
The classic picture remains the original artistic reference for these tests. The inspection
define is absent in normal builds. Shader export now uses distinct filenames for native,
opaque and sky variants. Previously some files silently overwrote each other.

For this session the copied capture inputs are under build/materials/rig. Use
`python tools/pt_review.py --root build/materials/rig chillout prisoner a10 c40`.
Inspect build/materials/review/index.html locally. Additional sheets in review include
highlights.jpg, chillout-sweep.jpg and chillout-lights.jpg. For future comparisons,
use a separate --out and pass the prior review folder as --reference. Changes are flagged
in changes.json without using similarity as the artistic goal. The tool rejects unequal
guide coverage. Capture hashes, stable shader paths, map occurrences, priorities and
first-payload hashes can be retrieved via the local catalog.json and inventory. The first
round of captures predates automatic shader directory hashes and decision snapshots.
Preserve that gallery with its v1 decisions before changing the table.

The stored metrics use displayed SDR converted to linear sRGB. Normalized sheets align
average display luminance, lightness.png shows signed L* changes (red brighter, blue darker),
and split.png switches PT versions at the center. These are diagnostics. The authored F0
image approximates the red endpoint, and authored roughness is before footprint broadening.
Neither represents the final RR guide. Guide key zero is unclassified. Use replay rt_view
and pt_compare.py for raw per-lobe convergence measurements.

## Measured performance

RTX 4090, Vulkan, Prisoner, 960×540, playable native wavefront, 1 spp, one bounce, RR off.
All modes use the new shader build. These numbers isolate selection of finishes and include
changes to paths taken. They cannot establish the incremental instruction cost versus the
unmodified binary. Modes ran in order 0, 1, 2, 2, 1, 0.

| GPU measurement in ms | Existing | Constants | Masked |
|---|---:|---:|---:|
| Moving replay median | 1.860 | 2.025 (+8.9%) | 1.915 (+3.0%) |
| Moving mean ± SD | 2.221 ± 1.283 | 2.491 ± 1.254 | 2.336 ± 1.185 |
| Moving P90 | 4.238 | 4.485 | 4.286 |
| Held timed kernels | 2.003 | 1.999 (−0.2%) | 1.974 (−1.4%) |
| Held execution span | 4.363 | 4.338 | 4.309 |
| G-buffer passes | 0.101 | 0.102 | 0.101 |
| BSP secondary shading | 0.052 | 0.0525 | 0.052 |
| Model secondary shading | 0.037 | 0.0335 | 0.032 |
| Unified direct illumination | 0.064 | 0.064 | 0.064 |
| Trace | 0.058 | 0.044 | 0.030 |

Moving figures pool the second loop of frames 200–275 twice per mode, including cuts
and screenshot targets. The matching fixed view held frame 215 for 900 frames per run.
Held medians summarize 25–26 warmed blocks of 30 timestamped frames per mode. The span
includes submission gaps. The G-buffer is a whole pass, not isolated BRDF time. No material
kernel slowdown is apparent here. The moving result warrants longer uninterrupted runs.

In a separate held test, the last 24 consecutive frames gave one-frame luminance excursion
RMS of 0.524, 0.517 and 0.497 8-bit codes for modes 0, 1 and 2 with pt_stability lag 1.
Excursions of at least eight codes fell from about 112 to 97 per million pixels. The mean
image brightened from 53.4 to 57.1 codes. Widely spaced frames 300, 600 and 900 had *higher*
mean per-channel linear RGB standard deviation (0.00117 to 0.00137). More testing is needed
for slow variation, motion and denoising. No measurements of occupancy, registers, spills,
bandwidth, cache, load time or other GPUs. Existing textures and material buffer size are
unchanged.

## Remaining work

* Resolve the missing lighting, screen and composite discrepancies before validating the
  prototype. Recheck low-confidence overhead trim, plain floor and pipes. Add independent
  cameras in shared-shader maps, daylight, motion, RR, and longer pressure tests.
* Surface, instance, level and texture lookup are still missing from runtime selection.
  The current name stream identifies a shared evaluation. Splitting it by stable asset
  and surface identity needs corresponding triangle and draw mapping. Avoid silently
  treating one occurrence as a global override. Unreviewed tags keep existing behavior.
* Expand the pending queue by actual camera coverage, then map frequency. Keep the vehicle
  shell and cryo door separate from the structural panels. Review multiple uses before
  assigning families in natural environments. Defer broad propagation until the validation
  issues above are settled. There is no shipping asset dependency on the local captures.

## Authored estimates

Roughness is shown after quantization, from polished to recessed when the mask is used.
See the corresponding exact tag paths and evidence in the decisions file.

| View | Shader suffix | Family | F0 | Roughness | Confidence |
|---|---|---|---:|---:|---|
| a10/1 | pipes | paint | 0.040 | 0.380 | low |
| a10/1 | steel | oxide finish | 0.045 | 0.580 | medium |
| a10/2 | alpha test | paint | 0.040 | 0.490 | medium |
| a10/2 | panel generic | paint | 0.040 | 0.420 | high |
| a10/2 | panel strip | paint | 0.040 | 0.388–0.541 | medium |
| a10/2 | tech rack mount | dark composite | 0.040 | 0.420–0.600 | medium |
| a10/2 | tech rack plate | dark composite | 0.040 | 0.561 | medium |
| a10/4 | detail strips | paint | 0.040 | 0.439 | high |
| a10/4 | panel scuff | paint | 0.040 | 0.510 | high |
| c40/0 | b40_metal strips narrow ext | forerunner alloy | 0.520 | 0.298 | medium |
| c40/1 | b40_ctrlmirror | control glass | 0.040 | 0.067 | high |
| c40/1 | b40_ctrlmirrorb | control glass | 0.040 | 0.067 | high |
| c40/2 | b40_panels generic ext | forerunner alloy | 0.520 | 0.412 | medium |
| chillout/1 | covenant metal panel | violet enamel | 0.050 | 0.329–0.471 | medium |
| chillout/2 | covenant metal strips wide | polished alloy | 0.560 | 0.278–0.431 | medium |
| chillout/2 | chillout overhead light | light diffuser | 0.040 | 0.349 | low |
| chillout/3 | chillout metal flat | violet enamel | 0.050 | 0.459 | medium |
| chillout/3 | chillout plate floor | violet enamel | 0.050 | 0.361 | low |
| chillout/5 | covenant metal strips narrow | polished alloy | 0.560 | 0.259 | medium |
| chillout/5 | covenant plate floor | violet enamel | 0.050 | 0.298 | medium |
| chillout/5 | metal panels generic ext | forerunner alloy | 0.520 | 0.400 | medium |
| prisoner/0 | metal panels generator | forerunner alloy | 0.520 | 0.369 | medium |
| prisoner/0 | metal strips narrow | forerunner alloy | 0.520 | 0.310–0.478 | medium |
| prisoner/1 | metal plate floor | polished alloy | 0.560 | 0.271–0.471 | high |
| prisoner/1 | metal strips wide | forerunner alloy | 0.520 | 0.322 | medium |
| prisoner/2 | metal strips wide a | forerunner alloy | 0.520 | 0.341 | medium |
| prisoner/3 | metal flat generic | forerunner alloy | 0.520 | 0.388 | medium |
| prisoner/3 | metal panels generic | oxide finish | 0.045 | 0.522 | medium |
| prisoner/4 | metal strips decorative wide | forerunner alloy | 0.520 | 0.290–0.502 | high |
