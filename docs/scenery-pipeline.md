# Scenery material pipeline

This offline prototype reads original compressed Xbox maps. It creates local render sidecars, a WebGL 2 viewer and optional matched image pairs. It leaves game code, maps, collision and animations alone. Runtime integration is a separate task. The output contains original assets and belongs under ignored `build/` only.

## Quick iteration

Use Python 3.11+ and NumPy. From the repository root run

```sh
python tools/pt_scenery.py build assets/maps/*.map
python tools/pt_scenery.py check assets/maps/*.map
python tools/pt_scenery.py preview assets/maps/{bloodgulch,b40,sidewinder,b30}.map \
  --pick bloodgulch:1766 b40:3487 b30:3256 sidewinder:1732 b40:1119 sidewinder:60 bloodgulch:86 bloodgulch:61 b30:50
python -m pytest -q tools/test_pt_scenery.py tools/rock_study
```

Open `build/scenery/index.html` directly. Wipe keeps the two views aligned. Source and Enhanced enable orbit. Scroll to zoom, change the sun controls for grazing light and hold Space to compare. A pick is the map stem and that map's model tag or wall shader tag. Omitting picks includes all matching models and walls in the selected maps. Limit preview maps to keep the embedded data small. The inventory in each manifest lists tag indices, classes and normalized paths.

Run preview again after GLSL or viewer changes. Reuse the cached sample payloads and reload the browser. Changes to the map or compiler require build again. The compiler checks file and recipe hashes before reuse and writes the manifest last. Each map has its own directory. Workers can build different maps independently. Use separate `--out` directories when evaluating competing versions of one map. The default is two jobs. Run check against the same source maps before reviewing someone else's results.

For the automated review, use Node 22+ with a Vulkan-capable Chromium on the render host. The only inputs are the generated HTML and `tools/scenery/review.mjs`. The following device selection is specific to omarchy.fabric.

```sh
export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/radeon_icd.json
export VK_ICD_FILENAMES=$VK_DRIVER_FILES
export DRI_PRIME='pci-0000_c2_00_0!'
export EXPECT_GPU=8060S CHROMIUM=/usr/lib/chromium/chromium
node tools/scenery/review.mjs build/scenery/index.html build/scenery/report
```

The browser is a child process with a temporary profile and a private debugging pipe. The review checks visibility and GL errors, saves source and near PNGs, and records source, near, mid and far measurements in `review.json`. Unsupported or disjoint GPU timers yield null. Timing covers eight warm draws per measurement and excludes readback. Each isolated model uses the first permutation of each region in its bind pose. A wall shows the selected shader's geometry in one BSP. Source uses the original base texture and cliff detail layers in preview lighting. Full game combiners, bump response, baked lighting, shadows, animation, path tracing and temporal reconstruction need independent game captures.

## File contract

Each `build/scenery/<map>/manifest.json` is version 1. The map digest covers the complete on-disk file, including its header. This differs from the earlier rock study's decompressed digest. `recipe` fingerprints the Python inputs. The binary filename is the lowercase `mesh_sha256` plus `.bin`, relative to the manifest. Check length, hash, schema, indices, ranges, material bindings and map identity before loading. Use stock data on failure or an unsupported version. The Python checker targets locally generated files. A game-side reader still needs explicit limits and checked arithmetic.

- `models` maps the model tag and path to family, regions, part bindings and static scenario placements. Resolve geometry through the chosen region permutation and active LOD. Each five-entry region list contains original geometry indices, with -1 for absent entries. Resolve each part by geometry index and part index. The shader path and bitmap provide additional identity checks. Runtime material indices are transient.
- `walls` binds the normalized environment shader path to BSP index and half-open triangle ranges beginning at `first` for `triangles` surfaces. Keep original BSP positions, normals, UVs and collision. The explicit path list excludes ladders, metalwork and icefalls. Extend it after auditing the actual terrain, especially for custom levels.
- `shapes` on rock models identifies region permutation, variant number, shader, bitmap and generated LODs. Each LOD starts at a byte `offset` in the binary. Read `vertices` interleaved 32-byte vertices of little-endian float32 XYZ, normal XYZ and UV. UVs already include the model scale. Immediately following are `triangles` triples of little-endian uint32 local indices in clockwise order. Share buffers across placements. Near has up to three subdivisions and 18,000 triangles per shape, mid up to one and 1,200. Missing tiers and far use the source mesh. These are prototype budgets. No switching distances are prescribed.
- For a placed rock use the active BSP and permutation to look up the contact. Subtract `plane[2] + dot(plane.xy, worldXY - center)` from world Z. When absent, pass a large positive height. The 48 radial samples use +X as zero and go counterclockwise. See [rock studies](../tools/rock_study/README.md) for unsupported intersections. The generic preview isolates the model and uses no ground contact.
- Plants and trees retain their original parts and nodes. Keep skinning, per-face alpha, two-sided flags, alpha test and source animation. Use the same leaf mask in raster, ray hit and shadow paths.

## Shader contract

Include `tools/rock_study/rock.glsl` followed by `tools/scenery/surface.glsl`. Both are tested as Vulkan fragment and compute GLSL. The viewer compiles the same functions as GLSL ES. No runtime renderer includes them yet.

| Material | ID | Role |
|---|---:|---|
| rock | 0 | Refined static mesh and stone response |
| cliff | 1 | World-space stone and local weathering |
| ice | 2 | Smoother cliff with frost |
| bark | 3 | Elongated splits anchored to the trunk |
| leaf | 4 | Wax, curl and diffuse transmission |

Call `scenerySurface` with the material ID, `profile_id` (beach 0, desert 1, forest 2, snow 3, volcanic 4), quality (far 0, mid 1, near 2), position, normal, eye, linear base RGB, pixel footprint in Xbox units and height above ground. Use stable world coordinates for rock and cliffs. For plants, use undeformed local coordinates with normal and eye in the same frame, then transform the result with the animated model. Use a ray cone estimate for secondary hits. The return fields are diffuse RGB, shading normal, normal and grazing reflectance, perceptual roughness and a diffuse transmission weight. Preserve geometric normals and upstream masks, alpha and emission. Budget transmitted light within the leaf BSDF in a production path tracer.

For near and mid cliffs, use `sceneryDetail` **before** the original color combination, on the primary detail and microdetail slots only. It blends three independently offset samples and preserves the original UV gradients. Keep the base texture, alpha weighting and shader-authored scales. For bindless texture evaluation use the equivalent three lookups in the renderer's texture helper. The old periodic ledges were removed after review. Check for repeated diagonal marks, contour lines and shimmer on moving cameras.

## Local validation on 2026-12-16

All 24 original map caches passed the compiler checks. The catalog identified 1,903 rock placements, 759 tree placements, 1,288 bushes and other plants, and 146 cliff batches across 10 maps (74,635 triangles). These counts describe identified inputs. The first visual review covered nine samples. The generated mesh buffers across the 24 maps total 25,463,840 bytes. A complete rebuild took 21.27 seconds here, a cached check took 0.47 seconds, and the cached four-map viewer regenerated in about 0.16 seconds.

The first 8060S review completed 36 checks at 1254 × 618. In this run the Blood Gulch wall cost about 0.60 ms near and 0.24 ms mid. The Sidewinder pine cost 0.13 ms near. These are isolated browser draw measurements. Measure whole-frame game cost, memory, image stability and actual LOD transitions before considering any runtime default.

## Blood Gulch visual reference

The local gallery at `build/scenery/reference/index.html#D159` compares the original Xbox assets in the port's stock PT replay with the latest offline wall. See `#V159` and `#walk` for the combined valley. The recipe and limits are in `build/scenery/reference/valley/ridge/README.md`. The wall study adds optional render geometry beyond the original material-only contract. `tools/scenery/canyon.py` preserves separate source UV charts while welding their displacement. It uses the filtered brightness of the original bitmap as an artistic height guide. The long, narrow forms, rusty orange and recognizable rim are deliberate. The five-step offline subdivision has 1,374,208 wall triangles and needs a separate runtime budget. It is independent of the sidecar compiler. Keep gameplay collision and visibility unchanged.

The [cliff base lighting study](file:///home/paulhontz/dev/goath1/build/scenery/reference/index.html#sunset-motion) shares a moving camera across three synthetic lighting conditions. Its Source mesh comparison uses original wall geometry in the offline tracer. The wall mesh pins open edges, then bounds displacement by triangle altitude to preserve orientation. This check leaves clearance and nonlocal intersections for separate validation. The west trail patch contains local sediment, grass and shattered stone at the ground boundary. The bank uses `tools/scenery/grass.py` with stable blade roots and pre-LOD height to keep short straw and tall green blades mixed. Tests cover loose edges, UV seams, winding, tall grass and stable color under reordering.


## Vegetation review

The expanded review on the integrated Radeon 8060S covered 33 subjects and 132 browser draws. The 28 vegetation models, four cliff samples and one rock were each drawn with source, near, mid and far settings. The browser report is in `build/flora/report/review.json`. The offline Vulkan comparison uses a separate camera and neutral ground. It includes daylight comparisons for all 28 plants and a closer rim light comparison for 12. Eight additional inspection pairs hide the leafy draws on both sides so that bark and stems can be evaluated in isolation. The counts describe models and views. Placement counts above include repeated instances.

`tools/scenery/preview.py` selects a species by source model name, calls `tree_form.py` or `shrub_form.py` for near and mid shapes, and embeds the results in the preview. Far uses the source mesh. The extra geometry is still outside the v1 sidecar. The preview combines `surface.glsl` and `foliage.glsl`. Changes include shaped trunks, roots, branches, tapered stems, folded foliage cards and 171 pinnae with 2,332 individually shaded lobes on the default near fern. That fern uses 48,208 triangles in the offline review. Its base mesh has 42. Budget for a lower cost representation at gameplay distances. Check the original silhouette and alpha cutouts when moving between detail levels. Some flat cards remain visible edge-on. The snow bush preview approximates the original self-illumination cycle at its midpoint.

Desert bark uses dry fibrous relief. Pine and leafy bark use grain and broken longitudinal splits. Supporting twigs bridge canopy cards to the nearest large branches. The stumps have exposed end grain, growth rings and modeled splinters. The stills and orbit viewer use studio lighting. Verify animation, wind, shadows, material energy, LOD transitions and cost in gameplay before enabling these changes. With the local study data present, run `build/materials/venv/bin/python tools/study_review/build.py` to refresh the shared review page, then `build/materials/venv/bin/python tools/study_review/check.py` to check navigation and decode the gallery.
