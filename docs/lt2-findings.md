# Findings for later

What the lt2 lanes found in the engine, the renderer and the old light pass while building lt2 (docs/lt2.md): waste,
or things that are wrong from first principles. None of it is fixed here; it is to be tackled after the ray-traced
lighting lands. Each entry says where, what, why, a rough gain and how sure its finder was.

## Ray tracing and the scene

1. **The alpha test's cost per candidate** (lane B). `lt/e1.frag` candidate_texel, via alpha_passes; lt2's copy in
   `lt/lt2_vis.glsl`. Every alpha-tested candidate reads 3 corner indices, 3 uvs and 3 positions, transforms them and
   builds a cone footprint before its one textureGrad: about 20 dependent loads per candidate, on every ray that
   crosses foliage or a grate. A per-triangle LOD constant (Akenine-Möller et al. 2021, ray cones' texel-to-area ratio)
   gives textureLod from the barycentrics and uvs alone; opacity micromaps (`omm.comp` exists) remove most candidates.
   Gain: large on foliage-heavy maps (a10's exterior, b30's trees). Sure: medium on the cost, high that the work is
   redundant.
2. **The front-face flag means different things on the structure and on objects** (lane B). `xgpu_vulkan_rt.c`
   rt_instance_of: the structure gets CULL_DISABLE alone, objects get FLIP_FACING where rt.flip is set, so
   rayQueryGetIntersectionFrontFaceEXT follows one convention on each. A kernel that culls or judges by facing across
   both is wrong on one. Fixing it would let shadow and AO rays cull back faces safely. Sure: high on the
   inconsistency, medium on whether a kernel is hurt today.
3. **A second TLAS only to leave out the pixel's own object** (lane B). `xgpu_vulkan_rt.c`'s rt.candidates (the
   scene's twin, every object triangle a candidate), read by `lt/e1.frag` visible_through and `lt/indirect.glsl`
   trace. A spare mask bit for the receiver's instances (bits 6 and 7 are free), or gl_RayFlagsNoOpaqueEXT on rays
   that start on an object, would do. Gain: one TLAS build a frame (about 0.05-0.2 ms at 1k instances) and a second
   walk on object pixels. Sure: medium; how often the second walk runs is not measured.
4. **The scene records written in full each build** (lane B). `xgpu_vulkan_rt.c` rt_scene_records writes all 16 words
   of every instance's record, moved or not. Copy the unmoved ones on the GPU, or keep one copy plus a moved list.
   Gain: small (about 64 KB uploaded a build at 1k instances). Sure: medium.
5. **Normals by the plain matrix, not its inverse transpose** (lane B). `lt/material.glsl` hit_surface
   (`mat3(to_world)`), and `lt/lt2_vis.glsl` lt2_vis_world. Right only while scale is uniform, which Halo's is. Gain:
   none today. Sure: high that it is wrong in principle.

## The old light pass

6. **The eye's ray traced up to three times** (lane B). `lt/store.glsl` store_pixel, `lt/indirect.glsl`
   reflection_strength (with a full material_hit for a roughness), `lt/e1.frag` guides_write. lt2's visibility image
   replaces it; the old pass could read the same image while it stays as the reference, and a per-material roughness
   constant would replace the material_hit. Gain: about 0.5-0.8 ms on b30. Sure: high.
7. **pixel_angle recomputed per call** (lane B). `lt/e1.frag` pixel_angle: two lengths, camera_axis and a divide per
   candidate inside alpha tests; a per-frame uniform. Gain: tiny. Sure: high.

8. **Two rays for every reflection miss** (lane H). `lt/indirect.glsl` specular_main traces to SPECULAR_REACH (25
   units), then a miss casts a second ray to 4096 to see whether it is open sky (sky_escaped). One ray to 4096, as
   lt2 traces, decides both; traversal grows little with distance. Gain: a third to a half of the old pass's specular
   ray time outdoors. Sure: high.

8a. **Two shadow rays for every sun sample** (lane F). `lt/e1.frag` sun_share walks with RT_MASK_DYNAMIC, then
   RT_MASK_STRUCTURE; one walk that classifies its candidates would halve the rays. Sure: from reading.
8b. **RIS that doesn't scale with the lights** (lane F). `lt/e1.frag` other_light and ris: each candidate rescans the
   cell's mask and computes light_estimate again, about 8 x N light evaluations a pixel (N up to 128). A compact list
   a pixel, built once. Sure: from reading; the old pass only.

## The renderer

9. **A full-window pass for every glass draw** (lane H). `xgpu_vulkan_stream.c` glass_trace (and lt2's glass, which
   keeps its shape): each glass draw clears the window-sized layer, draws it and runs a window-sized kernel, each with
   full barriers. A screen rectangle per draw, or all glass layers gathered and traced in one compacted pass. Gain:
   grows with the glass draws, several 0.1 ms on glass-heavy levels. Sure: of the structure; counts not measured.
10. **No buffer can be freed once the GPU may read it** (lane H). `xgpu_vulkan.c` has no deferred
    xgpu_vulkan_buffer_destroy, so a buffer that must grow (lt2's reflection list at a higher resolution) leaks the
    old one: a few MB each time. Sure: high.

10a. **Rays that leave out an object walk every triangle** (lane F). lt2's set has no scene_candidates (the old pass's
    twin of the scene), so lt2's rays that must skip a light's owner or the receiver's own object walk with
    gl_RayFlagsNoOpaqueEXT. Bind the twin to lt2, or (with finding 3) drop the twin and use a mask bit everywhere.
    Sure: medium on the cost in object-heavy views.

10b. **The world AO block re-uploaded whole each submission** (lane G). `xgpu_vulkan_world_ao.c`
    xgpu_vulkan_world_ao_block: about 11.3 KB, 8 KB of it the proxies' cell masks, sent even when nothing moved. A
    few KB a frame. Sure: high.
10c. **No host getter for the structure's bounds or the world AO block** (lane G). `xgpu_vulkan_rt.c`,
    `xgpu_vulkan_world_ao.c`: why lt2's probe grid follows the camera, not the level, and why its proxies are copied
    on the GPU from the upload ring. A bounds getter allows a coarse whole-level cascade.
10d. **The sky map's colour only at full resolution** (lane G). `lt/sky.glsl`, `xgpu_vulkan_lt_sky.c`: its pyramid is
    luminance alone, so a wide cone's ray (a probe's, a rough reflection's) point-samples the colour and aliases on a
    detailed sky. A small colour mip chain. Quality. Sure: medium.

10e. **A device buffer written mid-frame is renamed: copied whole, its indirect use dropped** (lane C). `xgpu_vulkan.c`
    buffer_rename from xgpu_vulkan_buffer_write: the new buffer has BUFFER_USAGE (no INDIRECT_BUFFER_BIT) and the old
    one's bytes copied (lt2's bake texels: 192 MB). A bug for lt2's indirect dispatches. Given to lane A to fix now.
10f. **The old store's kept half always allocated** (lane C). `xgpu_vulkan_rt.c` RT_STORE_TEXEL_BYTES * 2: the
    workbench checkpoint's copy, 192 of 384 MB at 2M texels; only when the workbench asks. Sure: high.
10g. **The old store's gather reads a store still filling** (lane C). `lt/store_bake.glsl`, STORE_GATHER_CLEAR in
    `xgpu_vulkan_lt_indirect.c` indirect_store_frame: the half-way clear removes only part of the start-up bias; lt2's
    frozen rounds avoid it. May explain part of b30's darker store. Sure: medium.
10h. **The light tree's kernels every frame** (lane C). `xgpu_vulkan_lt_indirect.c` indirect_light_tree: TREE_EMIT,
    MATERIALS, LEAVES and KEEP run when nothing changed; gate them on an animated value changing. 0.05-0.2 ms.
    Sure: medium.
10i. **lt_table rebuilt whole every frame** (lane C). `xgpu_vulkan_lt.c` lt_table: CPU, under 0.1 ms. Sure: high.
10j. **No destroy for device buffers** (lanes C, F, H). lt2's bake is allocated at its most (192 MB texels, 8 MB list)
    once; a deferred destroy sizes it per map and saves up to about 150 MB of video memory on small maps.

10k. **The objects' shapes built for the old pass too** (frame lane). `port/linux/game/world_ao.c` world_ao_window_begin
    builds them whenever the ray-traced lighting is on, for lt2's movers; the old pass never reads them. Gate it on
    lt2 (a capability the host sends) if the old pass stays. The world AO's CPU part a window.

10l. **world_ao_grid built every window with the ray-traced lighting on** (lane G). `port/linux/game/world_ao.c`
    world_ao_window_begin: nothing reads the grid under lt2 (only the shapes); skip it when world_ao_mode() is 0. Its
    CPU time. Sure: medium on the size.

## lt2's own

11. **Two full barriers around every lt2 dispatch** (lane H). `xgpu_vulkan_outside_begin` and `_end` drain the GPU
    around each dispatch, even between independent ones; a dispatch's written slots allow one narrow compute barrier.
    Most of lt2's dispatches depend on the one before, so the waste is between the independent ones: lane A's kernel
    times show it at checkpoint 1, then the frame lane narrows them. Gain: up to 0.1-0.3 ms a frame (unmeasured).
12. **A fresh descriptor set for every dispatch** (lane H). `xgpu_vulkan_lt2.c` lt2_set writes 4 x 80 images, 16
    buffers and the rest each dispatch: CPU time on the render thread. One set kept per slot state, with the uniforms
    a dynamic offset. Pools overflowing was a bug, fixed (9196dd1d8).
13. **A whole outside section for a 16-byte clear** (lane H). `xgpu_vulkan_lt2_fill`: two full barriers for a counter;
    clear it in the kernel before it, or ping-pong two headers. About 10 us. Sure: high.
14. **Mirrors blurred by the upsample** (lane H). `lt/lt2_scale_up.comp` upsamples the reflections' half with the
    diffuse light's surface filter; at scale 2 a mirror's view-dependent image smears. Trace mirror pixels at the
    output's resolution (the FULL slots), or a narrower filter that weighs roughness. Quality; sure it shows on b30's
    mirrors at native 4K.
14a. **Every bound image counted as read** (lane F). `xgpu_vulkan_lt2.c` lt2_begin passes every slot to
    xgpu_vulkan_outside_begin as read; a kernel's own reads would do. Small CPU time. Sure: medium.
14b. **Counter resets as whole outside sections** (lane F). `xgpu_vulkan_lt2_direct.c` resets its indirect words with 3
    fills (6 full barriers); one reset kernel, or the frame before's last kernel clearing them. A few us each.
14c. **One indirect group a tile on x** (lane F). At 8K about 129,600 groups, past AMD's 65,535; fold the count into x
    and y. Irrelevant at 4K. Sure: high.
14d. **The bake without the suns' visibility** (lane G). Every reader of a bake hit (the probes' rays, the
    reflections' hits) traces its own sun shadow ray; the still sun's visibility baked per texel makes a lookup the
    whole still answer. About half the probe fill's rays outdoors, a ray a reflection hit. Asked of lane C.
14e. **The clock set back by every cut** (lane G). `xgpu_vulkan_lt2.c`: fixed (it counts from lt2's first frame).
14f. **Objects not shadowed by other objects** (lane G). The final applied the objects' proxy shadows at structure
    pixels alone (a weapon under a Warthog fully lit). The contract now has the share at object pixels too.
14g. **The movers view mixes two units** (lane G). `lt/lt2_final.comp`'s LT2_VIEW_MOVERS: objects as absolute light
    times albedo, the structure as a 0-to-1 share, so shaded objects read black on white. Show both as light, or the
    objects' over the bake's nearby. Sure: high.
14h. **The bake's still direction is the lamps' alone** (lane G). Lane C's still direction is about 0 outdoors; the
    gather's first moment (the bake's dominant direction) would give the sky's and the bounce's light a direction, so
    objects cast directional soft shadows on it outdoors. The look. Sure: medium.
15. **Two narrow suns share one visibility in the reflections' highlight** (lane H). `lt/lt2_reflect_trace.comp`
    reads the direct image's one a for every sun; per-sun visibility from lane F would separate them. Rare in Halo's
    maps.

## Measured by the frame lane

16. **Pass times attribute a render pass to the owner current at its end** (#1717's ceiling test): the pre-pass and
   about 3 ms of light-pass work were counted under the wrong labels. Lane A fixes it for lt2's kernel times.
17. **The old upsampler's last fallback borrows light from another surface** (`lt/scale.frag` UP: "the nearest drawn"
   of any owner), which leaks light across edges at thin objects. lt2's upsample never does, and counts the pixels
   instead.
18. **DLSS's Auto render scale applied only under Ray Reconstruction** (`d3d8_device.c` render_scale_dlss_auto): with
    Super Resolution it drew native 4K. Fixed on rt2/lt2 for every DLSS upscale of the ray-traced view.

## Lane H, round 3 (the highlight's albedo ratio)

- goat-rig run's private network (`unshare -rn`) hides `debug.telnet_console` from the host, and run.sh can't pass `--no-netns`. Classic's pass globals (`rasterizer_environment_*`) can't be switched in a headless A/B. Fix: a `debug.console_startup = "<commands>"` setting, which every lane's classic comparisons would use. Small.
- lt2 has no counterpart of classic's specular lightmap pass. Outdoor metals get their highlights from it. LT2_IMAGE_STILL_DIRECTION already holds the dominant direction: a lobe toward it × still direct × the same albedo ratio would add it, with no rays. Queued.
- Classic's highlight is the light's brightness × the shader's tint, with no light hue (`specular_light_brightness` is per light). Relayed to lane F.
- The backend has no shader names, so material logs work by index only. Fix: a names record (index, tag path) from the game at load. Small.
- Specular pass with no reflection: the compose's albedo is 0 there. Proposed fix: the material pass puts the specular-pass albedo in the specular-albedo target where the reflection albedo is 0, with one bit to say which it holds. Not built.
- Decided (maintainer): the changing lights' highlight keeps the light's colour. Classic's specular pass uses only the light's brightness, an era limit (the combiner's two constants hold the material's specular colours). lt2 departs from classic here on purpose.

## Lane F, round 3 (the changing lights' highlight)

- **Every stock surface reflects as a mirror** (lane F). `xgpu_spirv.c` lt_e1_guides writes the guides' roughness byte only from an ORM map, so it is 255 ("none known") on every stock map, and `lt/lt2_reflect_trace.comp` takes 255 as a mirror. The reflections are sharper than classic's and alias more. The fix: the material's own roughness (vis triangle, its eval record, environment_roughness), as lane F's highlight does, or the pre-pass writing environment_roughness into the guides. Sure about the 255; the size of the visual difference is not measured. Given to lane H.
- **lt2_direct.comp is most of lane F's cost**: 0.6-0.85 ms at 1080p on b30, up to 7 shadow rays a pixel in light tiles, with NoOpaque walks where a light has an owner. Options: a cap of 4; half-resolution rays for lights whose shadow is soft at the pixel; the scene twin (finding 10a). Measured; the gain depends on the choice.
- The highlight costs +0.014 ms (lane F's A/B, two pairs).

## Checkpoint 2's gates (lane D)

- Passed at 5541a8575: the Android build (its import check included); `tools/scorecard/identity.py --repeat` (6 scenarios bit-identical, twice); `tools/test_render_stream.py`.
- **A b30 demo's playback parts from its recording at tick 1160 ("hud unit interface")**: lt2 on, off and the old pass alike, and master too, so not lt2's. The demo ends at 1186, when goat-rig quits the recording run; perhaps the HUD's state at the quit. Check, or say so in `docs/demos.md`.
- AGENTS.md lists `tools/test_render_replay.py`, which does not exist.
- omarchy's python3 has no pytest.

## Checkpoint 2's reference check (lane C, b30 1814 frame 600)

- **Verdict: lt2 is correct, not darker.** Against a converged one-bounce reference, all structure: lt2 +2.1%, old pass -2.0%. Sunlit ground +1.9% (neutral); the lamp-lit doorway +11.7% (multi-bounce over a one-bounce lower bound).
- **The cool shade (the teal cast):** shaded ground blue +9.3%, red and green about -4%. About half is objects missing from the bake (scenery rocks and trees are object instances; the bake's rays see the structure alone). The other half is objects' warm bounce onto still ground (lt2's sun bounce in shade is 8-24% low), plus about 5% of blue unexplained. Fix: a STILL instance bit for scenery that never moves, which the bake's rays include (given to lane C); objects' bounce in the movers' term (asked of lane G).
- **Scenery boulders black in lt2** (no light at all): the most visible error. Given to lane G.
- **halo_replay doesn't link on rt2/lt2** (host_kernel_times): rt2_bench can't run on the branch. Given to lane A.
- **rt2_bench has no lt2 view**: an lt2 light view and mask views in halo_replay's view_read. Given to lane C.
- **The old pass is 3-6% under the reference in open shade**, 6.5% in the doorway, probably the radiance cache's under-delivery (#1713). Medium sure.

## Round 4 (the new features), lanes A, F, I

- **Auto exposure's key**: derived at first from sunlit ground alone (0.36), 3.3 stops above a b30 outdoor frame's metered light, which is half shade; now the meter's own median on b30's outdoor frames (0.036). The meter itself was right (checked against the picture). Whether dark rooms lift enough is the maintainer's call on the Beta (XGPU_HDR_CAMERA_STRENGTH 0.65; 0.75 if too dark).
- **The stair-step on floors and ceilings** (the maintainer's find): a pixel lit by every light in its tile's merged list (the union of its pixels' 4-unit cells), so a light listed by one cell lit whole tiles. Now each pixel's own cell list, and a smooth trace weight instead of a cap and a drawn light. Fixed (lane F), confirmed by one picture.
- **The door panels' orange, dim highlight**: the highlight reaches the screen through the reflection albedo (ratio x T_refl), small and tinted on those panels; any clamp or precision there tints and dims it. Not a table entry: given to lane H (the specular-pass albedo on its own path).
- **Effects in reflections cost 0.32-0.37 ms** (0.12 the build, 0.19 the trace's candidate tests). Next: a per-ray cap of layers, or the effects' BLAS as one more instance of the scene's TLAS (one walk, one build fewer).
- **The scene's TLAS build is 0.30 ms every frame**, and any AS build here has about 0.05-0.1 ms fixed; full barriers in outside work serialize early AS builds.
- **run.sh's guard** `pgrep -f Applications/OpenH1/...` matched its own ssh command line; now `[A]pplications`.

## Overnight checkpoint (round 5)

- **Findings 10k and 10l withdrawn** (lane D): the world AO grid's centre is the eye, and the pre-pass's distance word is measured from it (xgpu_spirv.c's world_ao_inputs), which lt2's lt2_surface and the old pass rebuild every point from. Zeroing the grid under the ray-traced lighting (40fcaf385) put every point at the world origin's distance: lt2's picture about 3x darker, caught by the checkpoint, bisected and reverted (3b185ac71). The cells and shapes also have readers (world-AO draws that compute their own occlusion). Any change here must keep grid[0].xyz = the camera.
- **The still objects**: the facts reach the backend with every list (counts match), but the live game classes 0 objects still on b30, against the tag survey's ~97%. Lane C to find the run-time difference in world_rt_source_still.
- **The old pass's pictures need longer runs**: the light store's fill (about 28 s) outlasts a 45 s run before frame 300.
- **The boulders' halos are still missing** after the bake waits for the scenery placements and counts them (lane C, f8f1e4439) and with a fresh bake: the placements are structure instances (mask 1), which the bake's rays (0x41) take, so the cause is in the bake's near-field occlusion (its rays' offset or minimum t, the lattice's resolution against a halo's size, how the sky's share is gathered), not in what the scene holds. lt2_reference.py's numbers are unchanged by both fixes. For the next round, with lane C.
- **Validation**: the render-pass errors lane C's world AO upload introduced are fixed (fb62a20f3); the three kinds left (micromaps' pInfos-07515, OpEntryPoint-08743, vkCmdDraw-None-09600) predate this round.
- **The door panels** (lane H, 87604f7ab): its rewrite of lt2_final had dropped lane F's still lamps' highlight; restored. HALO_LT2_HIGHLIGHT_VIEW=1|2|3 shows the panels' specular-pass albedo pale (right) and the light reaching them orange (the level's warm lamps): the highlight is orange-yellow and weaker than classic's white, which takes a light's brightness alone. Keeping the light's colour (the maintainer's decision) versus classic's white for still lamps is the maintainer's call; the strength gap is a separate item.
- **Leads for the day round.** Halos (lane C): the bake's lattice is 1.34x the lightmap's texel, coarse on open sand; a rock's halo (under 1 wu) may fall between texels and be blurred by the hat basis and the gather's smoothing. Check the texel spacing under the rocks (rt_store_r) first; fixes would be a finer lattice near placements or a per-pixel near-field term. Panels' strength (lane H): compare HALO_LT2_HIGHLIGHT_VIEW=3 on the panels with classic's dynamic-light specular pass alone, to tell the lamps' light from the lobe's shape.
- **AMD (RADV) drew a black world** (fixed, lane B, d3f2adee7): XGPU_VULKAN_USAGE_STORAGE only made storage images where ray_reorder (NVIDIA's SER) exists, so on RADV every lt2 image was sampled-only and every write went to the 1x1 stand-in. New XGPU_VULKAN_USAGE_COMPUTE; a dispatch writing a non-storage slot now warns. First AMD numbers (8060S, 2560x1440 lit at 720p, no DLSS): GPU 22.9 ms p50; lt2_direct 1.32 ms and lt2_scale_down 0.90 ms are the largest lt2 kernels there.
- **The map sweep** (23 stock maps): no crash; GPU p50 3.3-5.9 ms at 4K lit at 1080p. Found: indoor maps (putput, ratrace, chillout) never bake ("no samples until the sky map is whole", their sky never drawn), so lt2 is black there (lane C); a barrier on an unbegun command buffer after the probe grid loads a cached bake, bloodgulch (lane G); HALO_NETWORK_TEST_PLAYERS=2 under goat-rig --map does not give split screen, so split screen is untested.
- **Fixed after the sweep**: indoor maps never baked (the sky map never whole; lane C: a 4 s bound, then a skyless bake with its own cache key); a first visit's reflections overbright (lane H's reflection scales measured in the frame a bake became whole, before the GPU saw it; lane C: the bake's ready and serial latched per frame); barriers recorded on submitted command buffers (lane G's movers upload, lane B's lt2 section close: an upload may submit); the micromaps' triangle arrays aligned to 256 (lane B). Validation on bloodgulch now shows only OpEntryPoint-08743 and vkCmdDraw-None-09600, both older.
- **AMD round** (8060S, RADV): the per-tile direct-light split reached 128 VGPRs and 8 waves but was not faster (about 1.6 ms before, 1.7 after), so it was undone (cbcc7a621); the RADV-only register cuts stay (lt2_direct 208 to 176 VGPRs, a third fewer instructions). More waves did not hide the ray latency: AMD's direct cost is likely RADV's shader-code BVH walk, so fewer or shorter rays (the fill's 2 rays, the suns' 4096-unit reach) are the next levers, both picture-affecting. tools/radv_stats.py gives RADV's VGPRs, waves and spills offline on any Linux box with Mesa's drm-shim (~/radv on the 5900x).
- **The upsample is bound by its output, not its arithmetic, on the 4090**: halving its instructions (lane B, 1299b7172: 4231 to 2114 on RADV, 96 to 64 VGPRs) left it at 0.65 ms at native 4K scale 2. It writes the light image, RGBA32F at twice the output's width: about 265 MB a frame at 4K. A narrower light image (RGBA16F, half the bytes) is the lever, but the image is the compose's and Halo's shaders' contract, and lane H's packed highlight uses the left half's 32-bit alpha. Weigh together, with the compose.

## Option B: no light image at the output's resolution (2026-12-03, 08c7fa201)

The compose reads lt2's light at the lighting's resolution and upsamples it at its own pixels
(lt/lt2_light_read.glsl); lt2_scale_up and the 2W x H RGBA32F image at the output's resolution are gone.
- Picture, the replay service at frame 600 of b30 held (exact: the new build twice identical): scale 1 bit for bit
  the old build's; scale 2 within 2 of 255 on 0.85% of the pixels (the upsample's half-float tile gone).
- 4090, 4K, b30 demo (75 s, interleaved): scale 2 p50 9.16 / 9.25 -> 8.88 / 8.88 ms, mean 9.41 -> 9.05; scale 1
  5.86 -> 5.83 (none expected); the old pass 17.67 -> 17.66 and classic 4.08 -> 4.09, unchanged.
- Radeon 8060S, 1440p, one 60 s run: p50 17.22 -> 16.91, mean 17.32 -> 17.09 (p90 18.57 -> 19.03, one run).
  Kernels: scale_up's 1.51 ms gone, the compose's 1.36 -> 1.72 ms (it does the upsample's walk now). The frame
  gains about a quarter of the kernel sum: scale_up overlapped other work.

## Drift from classic (step 0, 2026-12-04)

Step 0 of making lt2 look like Halo: how far lt2 is from the classic look today, per scene and per region, and
what makes it. Measured only; nothing of lt2 changed. The aim (the maintainer's): lt2 is the original's light
terms, times what each light reaches, plus bounce; with shadows and bounce off it is the original. GOAT Classic
(`display.dynamic_lights` not `"enhanced"`), measured against the Xbox at 1.1/255 mean on a30, is the reference.

### What lt2 is today (read from the code)

- **Still light** is baked again physically from the light sources, the sky and bounces. No lt2 kernel reads a
  lightmap's colour (only its texel density). The compose replaces the lightmap passes with lt2's light times the
  albedo plus emission. Nothing calibrates it to the lightmaps.
- **Objects** are lit from probes the bake fills, not by the game's object lighting.
- **Exposure:** `display.rt_auto_exposure` is on by default (-1 to +2 stops, partial adaptation, its key fitted to
  b30's outdoor classic frames, `xgpu_hdr.h`), because lt2's interiors, lit by bounces alone, come out darker than
  their lightmaps. The view is also tone mapped (Khronos PBR Neutral on SDR) whenever the ray-traced lighting is
  on; the original has no tone map.
- **Reflections** are traced and replace the cube map's term, scaled per level to the cube maps' mean brightness.
  The maintainer has decided to keep them.
- **Fog** is Halo's own parameters, modulated by the light.

### How it was measured

`tools/lt2_classic_drift.py` (its docstring has the details). Each level is played three times on omarchy at
1280x720 (its Radeon 8060S, RADV: the 3090 there has no queue that presents), the campaign started, the AI erased,
the script's camera held at each scene, a fixed frame time (1/60 s) and the rig's seed, so every run shoots the
same game moment: **classic** (the menu setting off, rt2_clips.py's true classic settings), **lt2** (the menu
setting on, everything else default: what players see, `HALO_RT_EXPOSURE_DEBUG` logging the exposure) and
**raw** (lt2 with `debug.screenshot_halves`, which skips the tone map and with it the exposure: the light at
exposure 1, as half floats, and `HALO_LT2_VIEW=cycle:16` with eight shots 16 frames apart at each camera: every
lane's view from the same run). lt2 at exposure 1 with the tone map is the raw light through `hdr_neutral`,
computed. The raw shots' views are named by the cycle's one unknown, its phase, chosen so that the none views
match the lt2 run's pictures (to about 0.01 stops, every other naming 0.04 or more). lt2's bakes are shared
through `HALO_LT2_BAKE_CACHE`; a50's bsp 2 (1137 lamps) and c10's bsp 0 (448) take longer than the timeline gives
them (the bake takes at most 8 ms of GPU a frame, `LT2_BAKE_BUDGET_MOST_MS`, whatever `HALO_LT2_BAKE_MS` asks), so
a warm lt2 run (`--warm 75`) baked them first; each lt2 and raw run's log was checked for every BSP's bake whole
(or read whole) before its shots.

Each lt2 variant is compared with classic in linear light (Rec. 709 luminance): the mean log2 ratio in stops
(additive: lt2 = exposure + tone map + bake, exactly, over a region), its per-pixel rms, the contrast (the std of
log2 luminance, lt2's less classic's), Oklab's chroma ratio and the hue shift of the mean colour, and the 0.5th
(black), 5th and 95th percentiles as 8-bit sRGB values; over a 4x3 grid, the whole frame, the pixels lt2 leaves
unlit (every view draws them alike: the sky, and on a50 the ground, below) and the rest. The text overlays (the
PRACTICE mark, tutorial hints) are left out where classic and lt2 draw them alike.

### Scenes

| Scene | Level, BSP | Camera (x y z yaw pitch) | What |
|---|---|---|---|
| b30_door_in | b30, 0 | 6.0 20.2 11.2 180 -4 | inside the underground complex's entrance hall, facing the doorway (bsp 0's portal 174: sky cluster 32, skyless 24); its shut panel in front |
| b30_door_out | b30, 0 | -4.1 20.2 11.2 0 -4 | in the doorway's outer frame looking into the hall, its lift at the far end |
| b30_beach | b30, 0 | -73.0 16.0 3.4 50 -9 | the beach in daylight, a Pelican, the cliff (the outdoor daylight scene) |
| a50_base_in | a50, 2 | 21.73 -16.38 -21.08 90 -4 | inside the Covenant base's red-lit antechamber (portal 35: skyless 72, sky 64), facing its door |
| a50_base_out | a50, 2 | 21.73 -8.38 -21.08 270 -4 | outside it at night, facing the open door |
| a10_cryo | a10, 0 | -62.25 1.2 0.91 15 -9 | the cryo bay, a hangar-sized lit room |
| a10_corridor | a10, 1 | -7.02 -2.9 0.53 180 -4 | a ship corridor, ceiling lamps, a door at its end |
| c10_swamp | c10, 0 | -138.0 -41.5 39.8 305 -6 | the swamp at night in fog and rain, from the player's start |
| c10_facility | c10, 1 | -53.16 -6.05 2.86 0 -9 | the facility's first room below the swamp |
| d40_dark | d40, 4 | -92.43 -5.21 8.11 300 -9 | a dark maintenance room under yellow ceiling lamps |

The thresholds come from `lt2_classic_drift.py doors <level>` (the cluster portals between a sky cluster and a
skyless one) and a classic survey of both sides (`survey`). c10's bsp 0 has none: its facility entrance shares
the swamp's sky clusters, so c10 is the swamp and the facility's first room. a10's window rooms (bsps 4 and 6)
could not be reached by `switch_bsp` after bsp 1, so a10 is the cryo bay and a corridor. a50's game stops drawing
the script's camera from about 62 s, so its cameras come before.

### Numbers

The surfaces (the frame less the unlit pixels and the overlays). lt2 = exposure + tone map + bake, in stops: the
exposure is lt2 over lt2 at exposure 1, the tone map lt2 at exposure 1 over the raw light, the bake the raw light
over classic (lt2's own light, the bake and the direct and reflected light, against the lightmaps). "black",
"p5" and "p95" are classic/lt2. The lanes' column is each view's share of the still, direct and reflect views'
sum (the views do not add up to the picture: the reflect view is brighter alone than its part in it, so these
are indications).

| Scene | Place | lt2 (stops) | exposure | tone map | bake | bake rms | contrast | chroma | hue | black c/l2 | p5 c/l2 | p95 c/l2 | still/direct/reflect |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| a10_cryo | indoor | +0.12 | -0.00 | -0.00 | +0.12 | 1.49 | -0.75 | x0.85 |  | 0/4 | 2/7 | 109/80 | 45/2/53 |
| a10_corridor | indoor | -0.02 | -0.04 | -0.00 | +0.02 | 1.50 | -0.49 | x0.88 | -4 | 1/6 | 10/17 | 104/79 | 41/4/54 |
| a50_base_in | indoor | +0.20 | +0.90 | +0.00 | -0.70 | 1.90 | +0.14 | x1.38 | -49 | 1/4 | 4/8 | 53/112 | 1/0/98 |
| a50_base_out | outdoor | +0.37 | +0.57 | +0.00 | -0.20 | 1.52 | -0.08 | x1.11 | -35 | 0/0 | 0/0 | 52/61 | 2/1/97 |
| b30_door_in | indoor | +1.42 | +0.38 | +0.00 | +1.04 | 2.02 | -0.48 | x0.81 | +61 | 1/1 | 3/5 | 58/71 | 51/6/43 |
| b30_door_out | threshold | +1.22 | +0.60 | +0.00 | +0.61 | 1.07 | +0.62 | x1.30 |  | 2/0 | 5/2 | 36/72 | 63/10/27 |
| b30_beach | outdoor | -0.59 | -0.99 | -0.00 | +0.41 | 0.89 | -0.10 | x1.18 | -18 | 23/21 | 30/29 | 175/145 | 25/56/19 |
| c10_swamp | outdoor | +1.26 | +0.88 | +0.00 | +0.38 | 0.62 | -0.04 | x1.40 | +16 | 6/15 | 8/19 | 52/74 | 35/32/34 |
| c10_facility | indoor | +0.97 | +0.08 | -0.00 | +0.89 | 1.01 | -0.09 | x1.77 | -0 | 6/13 | 14/25 | 44/56 | 40/21/38 |
| d40_dark | indoor | +0.23 | +0.77 | -0.00 | -0.53 | 1.10 | -0.31 | x0.89 |  | 8/8 | 11/19 | 60/52 | 52/20/28 |

The exposure each lt2 run's log gave agrees (b30's beach -1.00 stops, the darker bound; the b30 hall +0.39 to
+0.46). The unlit pixels: b30's beach sky -1.00 stops (the exposure alone), a50_base_out's 27% of the frame +0.68.
Each scene's 4x3 grid (lt2 | raw, stops; rows top to bottom), from `table.md`:

```
a10_cryo           +1.15 +1.34 +0.77 +0.87 | +1.13 +1.34 +0.78 +0.88
                   +0.24 -0.61 -0.14 -0.37 | +0.25 -0.60 -0.13 -0.37
                   -0.54 -1.18 -0.84 +0.72 | -0.53 -1.17 -0.83 +0.72
a10_corridor       -0.55 +0.78 +1.02 -0.35 | -0.49 +0.80 +1.04 -0.31
                   -0.63 -0.12 +0.33 -0.43 | -0.60 -0.08 +0.38 -0.38
                   +0.62 -0.93 -0.66 +0.66 | +0.67 -0.88 -0.61 +0.71
a50_base_in        +1.35 +1.15 +0.24 -1.09 | +0.47 +0.27 -0.65 -2.00
                   +0.84 +0.61 +0.36 -0.10 | -0.07 -0.29 -0.55 -1.00
                   +0.79 +0.21 -0.71 -1.21 | -0.12 -0.70 -1.62 -2.13
a50_base_out       -0.28 +0.24 +0.73 +0.81 | -0.95 -0.41 +0.07 +0.15
                   +0.09 -0.14 +0.83 +0.55 | -0.29 -0.75 +0.21 +0.21
                   +0.65 +0.66 +0.64 +0.65 | -0.01 -0.01 -0.00 -0.00
b30_door_in        -0.28 +2.37 +2.42 -0.20 | -0.66 +1.99 +2.04 -0.58
                   +0.75 +2.57 +2.77 +0.24 | +0.38 +2.19 +2.38 -0.12
                   +0.72 +2.73 +2.86 +0.12 | +0.33 +2.35 +2.47 -0.26
b30_door_out       +1.41 +1.63 +1.42 +1.04 | +0.79 +1.02 +0.81 +0.42
                   +1.50 +0.60 +0.82 +1.08 | +0.88 +0.03 +0.22 +0.46
                   +1.80 +0.45 +1.49 +1.35 | +1.18 -0.08 +0.89 +0.73
b30_beach          -1.00 -0.96 +0.19 -0.03 | +0.01 +0.04 +1.19 +0.96
                   -0.73 -0.49 -1.40 -1.35 | +0.29 +0.50 -0.41 -0.36
                   -0.46 -0.40 -0.43 -0.44 | +0.49 +0.60 +0.57 +0.56
c10_swamp          +1.12 +1.35 +1.85 +1.27 | +0.18 +0.44 +0.85 +0.13
                   +1.35 +1.55 +1.39 +1.10 | +0.61 +0.79 +0.52 +0.17
                   +0.90 +0.96 +1.18 +1.07 | +0.06 +0.17 +0.43 +0.21
c10_facility       +0.97 +0.51 +1.00 +1.35 | +0.90 +0.43 +0.93 +1.27
                   +0.81 +0.69 +1.00 +1.05 | +0.73 +0.61 +0.94 +0.98
                   +1.04 +1.08 +1.02 +1.08 | +0.97 +1.01 +0.95 +1.00
d40_dark           +0.54 -0.36 -0.28 +0.27 | -0.23 -1.12 -1.00 -0.50
                   +0.85 -0.33 -0.76 +0.46 | +0.08 -1.09 -1.51 -0.31
                   +1.00 +0.03 +0.53 +0.86 | +0.23 -0.73 -0.25 +0.09
```

The pictures stay out of git, in `~/dev/lt2-baselines/2026-12-04/` on the maintainer's Mac: `<scene>.png` (classic |
lt2 | lt2 at exposure 1 | lt2 over classic, red brighter and blue darker, 3 stops full), `<scene>_terms.jpg` (the
still, direct, movers and reflect views at exposure 1), `results.json` (every region's numbers) and `table.md`.

### Conclusions

- **Indoors lt2 is 0 to +1.4 stops off classic (the mean over a scene's surfaces), outdoors -0.6 to +1.3.**
  Indoors: a10 +0.1 and 0.0, a50 +0.2, d40 +0.2, c10's facility +1.0, b30's hall +1.4. Outdoors: b30's beach
  -0.6, a50 +0.4, c10's swamp +1.3. The means hide most of it: the raw light's per-pixel rms against classic is
  0.6 to 2.0 stops (1.3 on average), with cells of a 4x3 grid 1 to 2.5 stops apart within one frame (a10's cryo
  bay +1.3 at the ceiling, -1.2 on the floor; a50's antechamber +0.5 to -2.1).
- **What makes it**, averaged over the ten scenes: the exposure moves the surfaces by 0.52 stops (|mean|), the
  tone map by 0.00 (PBR Neutral is the identity below 0.8 and under 2% of any scene's pixels reach it), the bake
  (lt2's own light against the lightmaps) by 0.49, and by 1.3 rms pixel to pixel. As shares of the mean shifts,
  about half exposure, half bake, nothing tone map; of the whole per-pixel difference the bake is most of it.
- **The exposure and the bake often pull against each other, and where they do not they add.** In a50, d40 and
  on the beach the exposure (+0.9, +0.8, -1.0) cancels most of the bake's mean (-0.7, -0.5, +0.4): the exposure
  hides a bake that is too dark (a50, d40) or too bright (the beach) on average, not its shape. In b30's hall and
  doorway and c10's swamp the bake is already brighter than the lightmaps (+1.0, +0.6, +0.4) and the exposure
  lifts it further (+0.4, +0.6, +0.9): those come out 1.2 to 1.4 stops brighter than classic. The exposure's
  stated reason (interiors lit by bounces alone come out darker) holds only for a50 and d40 here; b30's and c10's
  interiors bake brighter than their lightmaps, a10's as bright.
- **The bake flattens and desaturates Halo's interiors.** Contrast is lower indoors (a10 -0.75 and -0.49, b30
  -0.48, d40 -0.31 stops of log std), the black level and the 5th percentile rise (a10 0 to 4 and 2 to 7, c10 6
  to 13) and the 95th falls (a10 109 to 80): the lightmaps' pools of light and dark become an even fill. Colour:
  the lightmaps' tints are lost (a10 x0.85, b30's hall x0.81 and its green turns teal, +61 degrees; d40's yellow
  lamps' pools x0.89 and the lamp faces pink-white), or a cold cast is added (c10 x1.4 and x1.8, blue; a50 red
  toward purple, -35 to -49 degrees). This is the bake (the raw light shows it; the exposure is a gain).
- **Reflections are a large part of lt2's interiors.** The reflect view is about half of the lanes' light in a10,
  27 to 43% in b30 and nearly all of it on a50's Covenant metal, where the still light is 1 to 2% (the views do not add up
  exactly, see above; the stock surfaces' mirror roughness, lane F's finding above, makes them sharp).
- **Objects drop out.** The Covenant crates in b30's hall and the Covenant gear in c10's facility go near-black
  under lt2 where classic lights them (blue in the difference pictures): the probe-lit movers.
- **a50's canyon floor is not lit by lt2.** Every lane's view draws it alike and its raw light equals classic's
  (the bottom row of a50_base_out: 0.00 stops raw, so +0.65 shown: the exposure alone over classic's lightmap).
- **The classic side of c10's swamp lacks the glowing mushrooms and grass tufts lt2's draws** (a drawing
  difference of the true-classic settings, not light): part of c10_swamp's +1.3 is them.
- **Next:** with shadows and bounce off lt2 should reproduce classic, so the bake's departure (its mean and its
  per-pixel shape) is the thing to fix, then whether an exposure is needed at all. The rerun below is the
  regression check.

### Rerunning it

The fast way (the replay mode): each level is recorded once, and lt2 is drawn again from the recording by the
replay of any later build whose game side is the same (lt2 is the host's renderer alone, so a lane's change of it
needs no new recording), with classic's pictures kept from the recording runs:

```sh
python3 tools/lt2_classic_drift.py record --build <ref> [--quick]   # once per game side (below)
python3 tools/lt2_classic_drift.py measure --build <ref> --quick --out DIR   # b30_gate_out, a50_base_in,
                                                                             # c10_facility, a50_lamps_night
python3 tools/lt2_classic_drift.py measure --build <ref> --out DIR           # all thirteen scenes
```

On omarchy's Radeon, shared with other runs, master 6a881c35c with the hooks: `measure` of all thirteen scenes
took 7.8 minutes, 4.7 of them the one-time bakes of a new recording or bake key (below; 9.4 minutes with the GPU
busier), so about 3 minutes with its bakes cached; `--quick` 66 seconds with its bakes cached; `record` of the five
levels about 5 minutes. The old way took 25 to 30 minutes of game runs for every measure.

The replay mode's scenes (`SCENES`; the table above is the 2026-12-04 baseline's set, of which b30_door_in,
b30_door_out and a50_base_out are gone: a50_base_out's camera is inside solid in all four of a50's BSPs):

| Scene | Level, BSP | Camera (x y z yaw pitch) | Xbox | The replay against the game's own picture |
|---|---|---|---|---|
| b30_gate_out | b30, 0 | 31.0 -22.0 9.62 180 -2 | certified | 3.3% of pixels differ, at most 19/255, 0.0003 stops |
| b30_gate_in | b30, 0 | 21.0 -22.0 9.92 0 -2 | certified | 0.7%, at most 1/255 |
| b30_beach | b30, 0 | -73.0 16.0 3.4 260 -6 | certified | 1.2%, at most 14/255 |
| a50_lift_night | a50, 0 | 29.44 10.52 102.62 120 4 | certified | 0.8 to 11%, at most 26/255, 0.001 stops |
| a50_lamps_night | a50, 0 | 26.76 26.19 102.5 225 0 | staged (rain is random per run) | 2 to 21%, at most 20/255, 0.003 stops |
| a50_base_in | a50, 2 | 21.73 -16.38 -21.08 90 -4 | staged (scripted objects) | identical (at most 1/255) |
| a50_hangar | a50, 2 | 40.16 -25.93 -26.18 240 6 | certified | identical (at most 1/255) |
| a10_cryo | a10, 0 | -62.25 1.2 0.91 15 -9 | staged (scripted objects) | 0.4%, at most 18/255 |
| a10_corridor | a10, 1 | -7.02 -2.9 0.53 180 -4 | staged (scripted objects) | 0.2%, at most 9/255 |
| a10_launch_bay | a10, 6 | -39.42 -57.67 1.99 171.3 -7.2 | certified | **not valid in the replay**: its lattice is never made there (below) |
| c10_swamp | c10, 0 | -138.0 -41.5 39.8 305 -6 | | **no reference: the game's bake not whole at the shot** |
| c10_facility | c10, 1 | -53.16 -6.05 2.86 0 -9 | | **no reference: the game's bake not whole at the shot** |
| d40_dark | d40, 4 | -92.43 -5.21 8.11 300 -9 | | 59% of pixels, at most 70/255, +0.014 stops (not explained) |

"certified": the Xbox's own frames of the scene match GOAT Classic's to 0.39 to 1.95/255 mean, pixel-aligned
(2026-12-04, `~/dev/lt2-baselines/xbox-2026-12-04/<scene>/`). "staged": the Xbox cannot take it cleanly (with the
scripts off their objects are not there; a50_lamps_night's rain differs run to run); both sides of the drift are
GOAT, staged alike, so the drift is not biased by it. a50 films its bsp 0 scenes first (their shots at 55.5 and
61.5 s, before the game stops drawing the script's camera there at about 62 s); a10 switches to bsp 6 at 54.5 s,
its shot at 73.5 s. A run takes at most 32 cues (network_test.c's `cues[32]` leaves the rest out silently, which is
why a10's window BSPs never loaded before); `plan` refuses more.

What the faithfulness check found:
- **lt2's clock was the wall clock**: its frames' seconds and the auto exposure's adaptation (`xgpu_vulkan_lt2.c`'s
  `lt2_seconds`, `xgpu_vulkan_exposure.c`'s `exposure_seconds`), so a run's or a replay's exposure depended on how
  fast it drew wherever it had not settled (b30_gate_in: two replays of one recording 0.05 stops apart, 0.14 from
  the game). `HALO_LT2_FRAME_SECONDS=<s>` steps it a frame at a time (unset, players' wall clock as before); the
  tool's lt2 runs and replays use 1/60 s, and two replays are then identical bit for bit.
- **a10's bsp 6 (the launch bay) never gets its bake lattice in the replay** (`lt2 bake: lattice of mesh 148` in the
  game's log, none in the replay's, even with every frame played whole): the replay draws bsp 1's bake there,
  never settled. Its numbers are not lt2's until that is found; the measure says so (`baked: false`).
- A level whose bakes were not in the cache when it was recorded has the game baking as it plays, so the game's
  own picture at a shot shows a bake under way (`game_bakes_whole` in its plan): measure says it has no reference.
  The replay's own frame has the bake whole; record the level again after a measure has baked it (a50, recorded
  again so, then replayed identically). c10's game bakes are never whole at its shots even so: its lamps' sets
  change as it plays (bsp 0's from 1 to 448 lamps, bsp 1's from 2050 to 2051), each a new bake, which the 14 s
  before a shot do not finish at the game's 8 ms a frame. Its replayed numbers have whole bakes; its game picture
  is no check of them.
- Earlier, before #1743 and on the 2026-12-04 scenes, a50_base_in and b30_door_in replayed to their game pictures
  within 1.4% of pixels and 0.0003 stops, and their numbers equalled the baseline table's exactly.

The recordings are kept by key, `~/goat-rig/scratch/lt2-drift-replay/rec/<level>@<key>`: the build's game side
hashed as `tools/rt2_bench.py` keys its recordings (`rt2_bench_hosts.game_key`: every file but the replay side's and
the known non-render areas'), and this tool's staging. A build whose game sends the renderer something else (#1743's
vertex flags, say) has another key, and `measure` refuses it until `record --build` has made its recordings; a
stale recording is never replayed (`--recorded <key>` takes another key's, said in the output, for a deliberate
check).

`record` plays each level's classic and lt2 runs on omarchy as `all` does, with `HALO_RENDER_RECORD` and
`HALO_RENDER_MARKS=1`, keeps the game's own pictures of the
shots and finds each shot's frame in the recordings (the replay's `info` names the frames the game read a picture
back in: `target_reads`). `measure --build` builds the ref's replay and draws each scene in one play of the lt2
recording (three at once, goat-rig's picture slots, on omarchy's Radeon): its frame as players see it, every frame
from the BSP's switch played whole so that the exposure adapts as in the game, then that frame held (the world
still) while the raw views (none, vis, still, direct, movers, reflect) are switched in, 16 plays each, as half
floats (`HALO_TONE_MAP_SKIP=1`, the replay's `debug.screenshot_halves`; `rt_frames`' `"switch_env"` and
`"halves"`, docs/replay_protocol.md). It measures them against the kept classic pictures exactly as `measure`
does (results.json, table.md, the pictures), each scene's `views_check` giving the replay's build, frame, whether
the bake was whole and settled there, and the replayed lt2 against the game's own picture of that frame. The bake
is read from a cache per build (`~/goat-rig/scratch/lt2-drift-replay/bake/<key>`, the key a hash of the files that
drive the bake but are not in its own key: `BAKE_SOURCES`); a level whose bakes are not there yet is baked first
by holding each camera's frame until nothing of the bake is under way (`rt_frames`' `"until_baked"`), once per key:
no warm runs. The ref must hold the replay mode's hooks (the replay's and `xgpu_vulkan_stream.c`'s, PR below).

The old way, every variant a game run:

```sh
python3 tools/lt2_classic_drift.py doors b30                    # a level's thresholds (camera sites)
python3 tools/lt2_classic_drift.py survey b30 --build <ref> --out DIR   # classic pictures of both sides of each
GOAT_RIG_ALLOW_LONG="a50's and c10's bakes need a warm run" \
  python3 tools/lt2_classic_drift.py all --build <ref> --out ~/dev/lt2-baselines/<date> --parallel 2 --warm 75
python3 tools/lt2_classic_drift.py measure --out ~/dev/lt2-baselines/<date>   # the numbers again from the shots
```

The numbers above are build 45994c1a6 (`all --parallel 2`, then `shoot --levels a50,c10 --warm 75` as their bakes
were not whole at their shots, then `measure`): about 25 minutes on omarchy. `--warm` only matters where a bake is not in the rig's
cache yet (`~/goat-rig/scratch/lt2-drift/bake`).

## The still light anchored to the lightmaps (lanes C and G, 2026-12-04)

`HALO_LT2_ANCHOR` (on unless `0`). Lane C's still light at a structure pixel is the BSP's own lightmap (its page
sampled as classic's lightmap pass samples it, ^2.2: the compose's units) times the bake's ratio to itself low-passed
over the lightmap's texel, in luminance (`lt/lt2_still.glsl`, "the anchor"); lane F's suns at those pixels come in
the same ratio (the anchor image, lane C's own slot 1), not on top. Lane G's probes take the lightmap at their rays'
structure hits, keep a gain to the lightmap under each probe that an object's own light alone reads, and count a
still object's back face as a back face (probes inside the Covenant crates had read as black).

The 3-scene check (`lt2_classic_drift.py all --scenes a50_base_in,b30_door_in,c10_facility --classic-from <the
first full run>`, about 6 minutes), against the step-0 baseline (bake: the raw light over classic, the surfaces):

| Scene | bake mean before | after | bake rms before | after | chroma before | after | hue before | after |
|---|---|---|---|---|---|---|---|---|
| a50_base_in | -0.70 | +0.37 | 1.90 | 1.29 | x1.38 | x1.15 | -49 | -20 |
| b30_door_in | +1.04 | +1.30 | 2.02 | 1.64 | x0.81 | x0.87 | +61 | -22 |
| c10_facility | +0.89 | +0.51 | 1.01 | 0.67 | x1.77 | x1.44 | -0 | -1 |

Where the still light is what a pixel shows, it now matches classic: on the structure's pixels the still view alone
is -0.13 and -0.07 stops (median) off classic in a10, +0.27 in c10's facility, +0.41 in b30's hall. What is left:

- **Reflections (lane H).** Their hits are lit from the bake (`lt2_still_whole_at`), not anchored, and they add on
  top: a50's antechamber is 4.6 times its still light in reflections; b30's shut door panel is +2 to +3 stops from
  them. Anchoring their hits (`lt2_still_anchored_at`) is lane H's change.
- **The sun on lit ground.** On b30's beach the still view is -0.3 stops and the still and direct views together
  +0.76: the traced sun weighs about as much as the rest of the bake's light while the bake's own sun (its baked
  visibility, in the low-pass) is a fifth of that. Part may be classic's own incident shading, which the anchor does
  not reproduce: the lightmap pass darkens each texel by lerp(1, dot(bump, incident), v0.a) (the lightmap vertices'
  incident vector, not in the hit table), so a flat surface under a directional lightmap shows less than its texel.
- **The fog.** Lane V's lit air reads the probes against the sky's light (L / L_open): holding the probes to the
  lightmaps made c10's fog bright blue, so the air reads them as filled.
- **The Covenant crates** are lit now (they were near black) but darker and browner than classic's purple, whose
  colour is mostly their cube map's reflection (lane H's).

## The sun on lit ground: classic's incident shading (lanes C, D and F, 2026-12-04)

On b30's beach the anchored light was +0.38 stops over classic on the sunlit sand (the lower half of the frame, the
raw light at exposure 1), the traced sun about seven times the still light there. The anchor took the lightmap's texel
as what classic shows. Classic's lightmap pass shows less: it multiplies the texel, in Halo's gamma, by its incident
shading, (1 - v0.a) + v0.a max(dot(bump, incident), 0) (rasterizer_xbox_environment.c's _lightmap_draw,
`lightmap_incident_radiosity_enabled`, on by default), where its vertex shader (program 16) makes the incident
direction the lightmap vertex's incident radiosity vector normalized and v0.a that vector's length squared. The texel
holds the light at the triangle's normal with its cosine in (lt_sun_k.c's fit gives b30 k 0.99 across the cosine's
bounds), so flat ground under a sun that is not overhead is shaded twice by the sun's angle in classic, and lt2, which
took the texel whole and answered the bump again at the shaded normal, came out brighter. The bake's sun was not the
cause: its baked visibility and lane F's traced sun use the same power and cosine (lt2_still_sun_light,
lt2_suns_shine), and the bake was read from the disk cache whole.

The fix: the game puts each structure vertex's incident radiosity in its hit-table vertex's flags (bits 1-30,
xgpu_stream.h's `XGPU_WORLD_RT_VERTEX_INCIDENT_*`; render-only, the bake's key masks them), lane C multiplies the
anchored lightmap by the incident shading at the pixel's bump (^2.2, `lt2_still_incident`) and takes the bake's ratio
at the interpolated normal, and lane F traces the anchored suns at the interpolated normal: the bump's response is
classic's alone. The suns at the output's resolution (`HALO_LT2_SUNS_FULL`, off by default) were not anchored at all;
they are now. The fixtures the lightmap tool baked, lit live (dynamic_lights.c's baked lights) and the glows standing
where the lightmap lights are flagged `LT2_LIGHT_LIGHTMAP` and left out where the still light is anchored.

Measured with `lt2_classic_drift.py all --scenes b30_beach,a50_base_out,d40_dark --classic-from` the step-0 anchor
run, master (4b88b339e) against the fix, the raw light at exposure 1 against classic, mean log2 of the luminance ratio
over the surfaces (the sky and the overlay left out) and over the lower half (b30's sunlit sand):

| Scene | Region | still | direct | still + direct | the picture |
|---|---|---|---|---|---|
| b30_beach | surfaces | -1.01 -> -1.22 | -0.04 -> -0.29 | +0.80 -> +0.55 | +0.42 -> +0.16 |
| b30_beach | lower half | -2.11 -> -2.48 | -0.03 -> -0.49 | +0.47 -> +0.02 | +0.38 -> -0.09 |
| a50_base_out | surfaces | -0.28 -> -0.32 | -1.32 -> -1.49 | +0.37 -> +0.32 | +0.11 -> +0.07 |
| d40_dark | surfaces | -0.73 -> -0.79 | -3.52 -> -3.52 | -0.40 -> -0.45 | -0.51 -> -0.57 |

What is left:

- **d40's changing lights.** The +0.4 stops the step-0 anchor run (65f3671d8) gave them is not on master: there the
  direct view is 3.5 stops under classic at d40_dark (about a tenth of the light), the same with the fix, and no
  fixture lit live reaches that camera (leaving them out changed nothing there). d40_dark is now 0.5 stops darker than
  classic, its still light, not its lights.
- **The bump's length.** Classic dots the bump map's filtered texel as it is (shorter than 1 where its mip level
  averages its normals); lt2 has only the shaded normal's direction (the guides'), so at a distance a noisy bump's
  incident shading is a little lighter in lt2 than in classic.
- **Recordings.** A render-stream recording made before this carries no incident radiosity: replayed, its incident
  shading is 1 (the light as before the fix). The replay loop needs recordings made again for it.

## The reflections anchored to classic's cube term (lane H, 2026-12-04)

`HALO_LT2_REFLECT_ANCHOR` (on unless `0`; `0` is the materials' scales alone, as before). Where a pixel's material has
a cube map, its reflection is classic's reflection term there (the cube map's texel along the reflected direction
through the material's own combiners, per unit of the compose's specular albedo: `lt2_scale_classic_at`) times the
traced radiance's ratio to the mean of its surface's traced reflection about it (the pixels of the same material
within 7 x 7 taps, 2 lighting pixels apart: `lt/lt2_reflect_anchor.comp`), the ratio held in luminance and in hue
(`lt/lt2_reflect_pixel.glsl`, "the anchor"). Over a door, a crate's face or a stretch of floor the reflection is as
bright and as tinted as classic's; within it the traced content (a window's sky, a lamp, an edge, a shadow) varies
about it. The reflections' structure hits are lit from the anchored still light, shaded by the lightmap pass's
incident shading as the pixels' own are; a model's anchored reflection takes classic's object reflection tint
(`object_lights.c`'s `build_distant_lights`) and distance fade (`reflection_fraction`), which the material pass's
albedo leaves out. Not anchored: a material with no cube map (a dynamic mirror), one the vis does not know (the
first-person weapon), one the material table gives a scale.

Two measures of the content were tried first and dropped: the light the surface receives, and the probes' light
along the ray. Both are another quantity than the traced reflection: a50's far door, whose lightmap is dark and which
reflects the lit antechamber, came out 3 stops over classic at the ratio's most.

Measured with `lt2_classic_drift.py` replays (the bake cache ba32c51ef8287e52), `HALO_LT2_REFLECT_ANCHOR=0` against
the anchor, at d6be03868 (the first four scenes) and at 4bbdbff4b (the last four; d6be03868 changes only the models'),
the picture against classic and the reflections' share of the raw light:

| Scene | picture (stops) | bake | bake rms | contrast | chroma | p95 c/l2 | reflect share |
|---|---|---|---|---|---|---|---|
| b30_gate_out | -0.69 -> -0.65 | +0.10 -> +0.16 | 0.54 -> 0.59 | -0.10 -> -0.13 | x0.91 -> x0.91 | 148/115 -> 148/113 | 41 -> 45 % |
| a50_base_in | +0.45 -> +0.40 | +0.34 -> +0.01 | 1.28 -> 0.71 | +0.17 -> -0.17 | x1.14 -> x1.31 | 52/88 -> 52/55 | 97 -> 93 % |
| c10_facility | +0.71 -> +0.71 | +0.33 -> +0.35 | 0.42 -> 0.46 | -0.03 -> -0.04 | x1.28 -> x1.26 | 44/56 -> 44/56 | 44 -> 60 % |
| a50_lamps_night | +1.02 -> +0.97 | +0.09 -> +0.05 | 0.49 -> 0.41 | -0.07 -> -0.06 | x1.32 -> x1.29 | 37/54 -> 37/54 | 35 -> 18 % |
| b30_door_in | +1.42 -> +1.44 | +0.99 -> +1.04 | 1.45 -> 1.45 | -0.52 -> -0.53 | x0.81 -> x0.96 | 58/76 -> 58/77 | 43 -> 68 % |
| b30_door_out | +1.28 -> +1.36 | +0.56 -> +0.64 | 0.83 -> 0.83 | +0.40 -> +0.30 | x1.01 -> x1.49 | 36/68 -> 36/68 | 32 -> 69 % |
| b30_beach | -0.82 -> -0.81 | +0.18 -> +0.18 | 0.73 -> 0.72 | -0.32 -> -0.32 | x0.90 -> x0.90 | 157/114 -> 157/114 | 12 -> 12 % |
| a50_base_out | +0.19 -> +0.38 | +0.07 -> +0.10 | 0.89 -> 0.73 | +0.06 -> +0.01 | x1.06 -> x1.18 | 55/65 -> 54/58 | 96 -> 92 % |

a50's Covenant interior is where it tells: the raw light's spread against classic falls from 1.28 to 0.71 stops rms
and the brightest twentieth from 88 to 55 (classic's 52); the hall's metal sends back what classic's cube does, not
4.6 times its still light. Elsewhere the picture moves by a tenth of a stop or less, but a50_base_out (+0.19 stops
brighter) and the hue of b30's doorway (chroma x1.01 -> x1.49).

What is left:

- **b30's shut door panel** is no darker: b30_door_in's picture is +1.4 stops either way, so its excess is not the
  reflections' (they are now two thirds of its raw light, as classic's term there says), but its still light's
  (bake +1.0).
- **Surfaces whose classic term is strong but whose classic picture is dark.** On b30_gate_out the right-hand wall
  (rows 120-460, columns 840-1040) was +0.82 stops over classic with the anchor and -0.31 without it. The anchor's
  classic term there (`HALO_LT2_REFLECT_DEBUG=12`) was bright (a cyan 0.2/0.42/0.54 per unit of the albedo), while
  classic's picture is 0.018. Traced below ("Classic's reflection blend"); fixed.
- **The chroma** of a50 and b30's doorway rose (x1.14 -> x1.31, x1.01 -> x1.49): the cube maps' tints, kept in the
  anchor's hue, are stronger than the picture's around them. a50's came down with the blend's fix (below).

### Classic's reflection blend (lane H, 2026-12-04)

Classic's reflection pass adds its colour times the framebuffer's alpha. Every factor below is from
`source/rasterizer/xbox/rasterizer_xbox_environment.c` and was confirmed in GOAT's Classic draws: the replay's `pick`
of b30_gate_out's classic recording at the right-hand wall lists the lightmap, texture, reflection lightmap mask and
reflection draws of `levels\b30\shaders\metal panels generic ext`. The lit left block, which has the same shader,
has no mask draw, because a bright lightmap leaves the mask's alpha as it was.

1. The lightmap pass writes every channel (line 1128, `D3DCOLORWRITEENABLE_ALL`, no blend). Its final combiner's G is
   `t0.a` (lines 865 and 964, `0x1C011800`), the bump map's alpha. So the alpha is `bump.a`.
2. The texture pass blends `D3DBLEND_DESTCOLOR` by `ZERO` (line 1581), and the alpha is multiplied by its own output
   too. That output is the specular mask M: the detail maps' alphas by type, times the base's, times the micro
   detail's (lines 1749, 1751 and 1808). So the alpha is `bump.a M`.
3. The reflection lightmap mask (`_reflection_lightmap_mask_draw`) is drawn only where the shader's
   `lightmap_brightness_scale` s is under 1 (line 2596). It writes the alpha alone (line 2509) by `DESTALPHA` and
   `ZERO` (lines 2511 and 2512). Its combiners give `lerp(s, 1, L)` (lines 2523 and 2526), where L is the lightmap's
   texel dotted with c0 (0x80, 0xB0, 0x50) / 255 and clamped, and s is uploaded as 8 bits (line 2621). The alpha is
   then `bump.a M lerp(s, 1, L)`.
4. The reflection pass blends `DESTALPHA` by `ONE` (line 3018). Its final combiner is `r0 x r0.a x` (the bump map's
   colour where it is the specular mask), lines 3176 to 3185. In Halo's gamma:
   `frame += lerp(C^8, C, T) B [bump.rgb] x bump.a M lerp(s, 1, L)`.
   The mirror pass (line 2737) and the specular passes (lines 1937 and 2267) blend by the same alpha.

The material pass's specular albedo was `(T B M)^2.2`, which left out both `bump.a` and the mask. b30's wall has s 0 (the
shader's tag) and lies in its lightmap's shade, so classic shows its cube term at a fraction L of its strength. The fix:

- the anchored term is multiplied by the mask at the pixel, `lerp(s, 1, L)^2.2` (`lt2_reflect_lightmap_mask`: L from
  the lightmap page as the lane C anchor reads it, s from the evaluation record's word 25);
- the specular albedos (the reflection's in `lt/material.glsl` and the specular pass's in `material_draw.frag`) are
  multiplied by `bump.a`. `m.mask` stays M, the texture pass's own output, which the material check compares.

The Xbox was not needed to settle the blend: it is the game's code, and GOAT's Classic draws it as the pick shows.

Each change was tested on its own on a50_base_in and b30_gate_out, with one experiment build for each. `bump.a`
changes nothing on these scenes: lt2 reads 1 there, from b30's X8R8G8B8 bump map and a50's P8 ones. The mask accounts
for the whole change.

Measured on the 5900x with `lt2_classic_drift.py measure --build` replays of master's recordings (b89ffc2f3's
staging, bake cache 2ac5df911b4509ab). `--env HALO_LT2_REFLECT_ANCHOR=0` is compared with the anchor, both at this
branch's head. Values are the picture against classic and the reflections' share of the raw light:

| Scene | picture (stops) | bake | bake rms | chroma | hue | p95 c/l2 | reflect share |
|---|---|---|---|---|---|---|---|
| b30_gate_out | -0.69 -> -0.68 | +0.10 -> +0.07 | 0.54 -> 0.54 | x0.91 -> x0.85 | -23 -> | 148/114 -> 148/116 | 41 -> 22 % |
| a50_base_in | +0.45 -> +0.20 | +0.33 -> -0.37 | 1.27 -> 0.69 | x1.14 -> x0.90 | -20 -> +9 | 52/88 -> 52/54 | 97 -> 78 % |
| c10_facility | +0.71 -> +0.70 | +0.33 -> +0.32 | 0.42 -> 0.42 | x1.27 -> x1.27 | -1 -> -1 | 44/56 -> 44/56 | 44 -> 32 % |
| a50_lamps_night | +0.98 -> +0.94 | +0.06 -> +0.01 | 0.49 -> 0.40 | x1.28 -> x1.26 | -2 -> -3 | 37/53 -> 37/53 | 35 -> 14 % |
| b30_gate_in | +1.12 -> +1.12 | +0.33 -> +0.29 | 0.47 -> 0.41 | x1.49 -> x1.49 | | 36/61 -> 36/57 | 61 -> 20 % |

- **b30's wall** (raw light at exposure 1, the region above): -0.23 stops against classic without the anchor, -0.19
  with it. Before the mask it was +0.82.
- **a50** keeps its gain: its spread drops from 1.27 to 0.69 stops rms, and its brightest twentieth matches classic's.
  Its chroma is no longer over classic's (x0.90).
- **b30's doorway** (b30_gate_in, which replaces b30_door_out among the scenes) is x1.49 with the anchor on or off, so
  that saturation is not the reflections'.

What is left:

- **a50's pillars and floor are darker than classic:** -1.38 and -0.36 stops (raw light), against +0.87 and +0.86
  without the anchor.
  - The mask means the same on their shaders. The pick shows its draws there. The lightmaps are R5G6B5, like b30's, and
    the mask reads their colour. s is 0.125 on the pillars (`covenant rounded caripace`) and 0.5 on the floor
    (`covenant cor floor`).
  - lt2's L there is 0.37 to 0.43. It comes from the ratio of `HALO_LT2_REFLECT_DEBUG=12` with the mask to the same
    view without it.
  - Classic's pillar is red over blue (0.026, 0.009, 0.019), while the cube term there is blue over red by about three
    to one. Classic's own reflection on the pillars is therefore small, and their light is mostly the rest of the
    pixel's.
  - The unmasked anchor (+0.87) covered a shortfall in that rest. The fix is not fitted to it. Where it is (the still
    light at the pillars or their albedo) is not traced yet.

## Classic adds its passes in its gamma (2026-12-04)

Why a50's Covenant pillars were -1.38 stops under classic and its floor -0.36 and browner, once #1746 anchored the
reflections. Traced on a50_base_in (frame 3262 of the lt2 recording, 3271 of classic's) with a debug build that
splits lt2's anchored still light at each pixel (the lightmap's texel, the incident shading, the bake's ratio, the
albedo, the sun's share) and a replay that draws classic's frame with one pass's draws left out (its reflection pass,
the reflection lightmap masks, the dynamic lights, the specular lightmaps, the fog), so that each of classic's passes is
measured on its own. Values are region means, in Halo's gamma (the framebuffer's values) unless said otherwise.

- **The still light is right.** The lightmap texel times the incident shading times the albedo (lt2's D, the
  lightmap pass times the texture pass) is classic's picture without its reflection pass to within 5% on the
  pillars: 0.127/0.089/0.057 against 0.134/0.094/0.064 (left pillar), and 10% over on the floor. The incident
  shading is 0.94, the bake's ratio 1.0 (but on the left pillar's left half, below), the albedo the material pass's.
- **Classic's reflection is not small.** Its reflection pass adds 0.033/0.014/0.073 on the left pillar, 0.042/0.018/
  0.088 on the right and 0.074/0.011/0.109 on the floor: the pink and purple of both. The dynamic lights' pass adds
  0.003 in red on the pillars, the specular lightmaps nothing, the fog nothing.
- **lt2 added it in linear light.** Classic's passes blend into an 8-bit framebuffer that holds Halo's gamma: the
  lightmap pass adds the self-illumination to the light in its combiners, and the specular and reflection passes add
  their colour to the framebuffer (`D3DBLEND_ONE`; `D3DBLEND_DESTALPHA` by `ONE`, rasterizer_xbox_environment.c's
  _reflection_draw, line 3018 of the blend states). lt2's compose (lt/compose.frag) added the same terms as linear
  light, `diffuse * albedo + reflected * specular_albedo + emission`. For a term R added to a surface D in gamma,
  classic shows (D + R)^2.2; lt2 showed D^2.2 + R^2.2. With R about half of D (the pillars), lt2 kept a third of the
  reflection's light; on the floor the cube term's blue and red were all but lost, which is the brown.
- **The fix:** with lt2 the compose takes each term to Halo's gamma (x^(1/2.2)), adds them there and takes the sum
  back to linear light: (g(diffuse x albedo) + g(emission) + g(highlight x specular pass albedo) + g(reflected x
  specular albedo))^2.2. That is classic's pixel where the terms are classic's. Inside the diffuse light, the still
  light, lane F's suns and changing lights and the objects' bounce still add in linear light (they come to the compose
  as one sum); classic adds its dynamic lights to the lightmap in gamma too.

Measured with `lt2_classic_drift.py measure` replays, the raw light at exposure 1 against classic (lt2/pillars-base,
the base 6de63e248, against the fix):

| Region (a50_base_in) | before: stops, hue, chroma | after | classic hue |
|---|---|---|---|
| left pillar | -1.22, -36, x0.76 | -0.89, -31, x0.91 | -16 |
| its left half | -2.02, -62, x1.10 | -1.63, -56, x1.09 | -29 |
| its right half | -0.40, +28, x0.66 | -0.13, +12, x0.88 | +10 |
| right pillar | -0.64, -11, x0.76 | -0.12, -8, x0.97 | -8 |
| floor | -0.32, +12, x0.62 | +0.15, +4, x1.02 | -1 |

(stops: the luminance of the region's mean colour against classic's; hue: Oklab's, degrees; chroma: against
classic's. Regions at 1280x720: the left pillar 350-500 x 230-430, its halves 360-400 and 440-490, the right pillar
790-930 x 230-430, the floor 250-1050 x 500-700.)

The quick set:

| Scene | picture before | after | bake before | after | bake rms before | after | chroma before | after |
|---|---|---|---|---|---|---|---|---|
| b30_gate_out | -0.68 | -0.63 | +0.07 | +0.20 | 0.54 | 0.53 | x0.86 | x0.99 |
| a50_base_in | +0.14 | +0.26 | -0.44 | -0.07 | 0.78 | 0.67 | x0.89 | x1.09 |
| c10_facility | +0.70 | +0.68 | +0.31 | +0.25 | 0.42 | 0.37 | x1.27 | x1.26 |
| a50_lamps_night | +0.97 | +0.97 | +0.05 | +0.05 | 0.40 | 0.40 | x1.30 | x1.28 |

With the gamma sum alone c10's facility went from +0.31 to +0.76 (rms 0.84): its still lamps' highlight, small in
linear light, is not small added in gamma. Classic's frame there draws no specular pass at all
(the replay's draws: lightmaps, dynamic lights, textures, reflection masks, reflections, fog, no specular light or
specular lightmap pass). The still lamps' highlight is classic's specular lightmap pass's counterpart (lt/
lt2_direct.glsl's lt2_still_lamps_at), and classic draws that pass only on a shader with a specular brightness and
its specular lightmap flag (rasterizer_xbox_environment.c's _specular_lightmap_draw, lines 2368 to 2372: `specular.brightness
> 0` and `_shader_environment_specular_lightmap_bit`); lt2 drew it on every shader with a specular brightness. lt2_final
now takes it only where the pixel's material has the flag (the evaluation record's
`XGPU_WORLD_RT_EVAL_BIT_SPECULAR_LIGHTMAP`), which brought c10 to +0.25. b30_gate_out's raw light is 0.13 stops
brighter, its chroma and contrast classic's (x0.86 to x0.99, -0.12 to -0.00): the reflections on its concrete, added
as classic adds them; the picture, after the exposure, is 0.05 stops nearer classic.

What is left:

- **The left pillar's left half** (-1.63 stops): the bake's ratio there is 0.15. 84% of the bake's flat light at those
  pixels is its sun (a50's moon) by the bake's visibility, which the anchor's low-pass holds (lt/lt2_still.comp:
  `centre` holds `lt2_still_sun_light`, `own` does not), so the still light keeps 16% of the lightmap, and lane F's
  traced moon, which the anchor counts on to bring the rest back, is 0 there. The bake's rays meet the structure and
  the still scenery (lt/lt2_bake.glsl, `LT2_BAKE_MASK_STILL` 0x41), lane F's every object (`LT2_MASK_SUN` 0x0B):
  traced against the still world alone, lane F's moon lights those pixels (0.0003 to 0.0097 linear), so an object
  that is not still (the antechamber's door, by its place) shadows it. The lightmap holds no moon there either (its
  texels are as orange as the rest; the bake's moon there is a sharp white patch on the left wall, the pillar's side
  and the floor by the door). So the anchor's assumption that the lightmap holds the bake's sun share fails where the
  bake's world and the lightmap's differ; lt_sun_k.c found the tool's sun shadows cast by the structure alone, which
  does not explain this either. Not fixed here.
- **The anchored reflection is about a quarter over classic's** in gamma (the floor's 0.097/0.027/0.135 against
  0.074/0.011/0.109). The reflection lightmap mask is 5 to 10% over classic's (0.38 against 0.35 on the pillars,
  0.72 against 0.68 on the floor, measured by leaving classic's mask pass out); the rest is the cube term: against
  classic's own (its unmasked reflection over lt2's specular albedo), lt2's cube texel (the atlas,
  lt2_reflect_cube_atlas.comp) is 0.06 to 0.12 higher in each channel with a slope of 1 (the right pillar, r 0.92).
- **The reflection's view factor**: classic's reflection pass squares N.V once (combiner 0 the dot, combiner 1 its
  square; combiner 2 squares only the cube term, to C^8), so its tint and brightness are lerped by (N.V)^2. lt/
  material.glsl's specular albedo and lt2_reflect_scale.glsl's classic term take (N.V)^4. On the pillars (N.V 0.7)
  classic's tint is half perpendicular, lt2's a quarter. Not changed here (it moves every reflecting surface and
  rebakes: the bake kernels include material.glsl); on these Covenant shaders the perpendicular brightness is the
  greater (0.65 against 0.46), so it would brighten lt2's reflection a little.

## Objects against classic (2026-12-04)

The maintainer, playing master 4ac24dd126, found the player's model and the vehicles "a bit shiny". The drift tool
lumped objects in with the structure, and its scenes erased the AI, so objects had not been measured.

### How it is measured

`lt2_classic_drift.py` now classes each shot's pixels by the object that drew them last in classic's recording (the
replay's ID buffer and the draws' marks): bipeds (the player's model too: `characters\`), vehicles, weapons (with the
first-person view's), the first-person view alone (its weapon and arms) and other objects. Each class is a region
with the numbers the others have, in the objects' table of `table.md`, and a crop of its largest object,
`<scene>_<class>.png` (classic | lt2 | lt2 at exposure 1 | the difference). At an object's pixels the movers view
(the object's still light) stands in the still view's place in the shares.

Two runs of their own keep the AI (the levels' recordings keep their keys). Before each shot the world is slowed to
`game_speed 0.02` for 0.1 s of the scenario's clock, 300 frames, so that lt2's temporal history sees still objects.
It is not `game_speed 0`: the shots and the cues run on the game's ticks, so none would come. All are staged (the
scripts' moments, a placed Warthog); the Xbox's certification of them is to come.

| Scene | Run (level, BSP) | Camera (x y z yaw pitch) | What |
|---|---|---|---|
| b30_obj_fp | b30_objects (b30, 0), 40 s | the player's own view | the sunlit beach as the marines land: the rifle, a marine beside, a Warthog |
| b30_obj_beach | b30_objects, 43 s | -57.4 41.8 1.8 -111 -8 | from the landed Pelicans: the player's model, marines, a Ghost |
| b30_obj_warthog | b30_objects, 44 s | -59.0 30.0 1.9 100 -6 | the Pelicans from the south, marines, a Warthog close |
| a10_obj_crew | a10_objects (a10, 0), 13 s | -55.6 0.2 0.62 -5 -10 | the cryo bay's crewman, close, under the bay's lamps |
| a10_obj_pod | a10_objects, 15 s | -55.0 -1.0 0.7 120 -6 | the player's model in the opened cryo pod, the crewman at its console |

```sh
python3 tools/lt2_classic_drift.py record --build <ref> --objects    # once per game side
python3 tools/lt2_classic_drift.py measure --build <ref> --quick --objects --out DIR
```

### The objects on master (4ac24dd126)

Measured on omarchy's Radeon. "lt2" is the picture against classic in stops, and "bake" is the raw light at
exposure 1 against classic. The shares are those of the movers, direct and reflect views (indications: see below).

| Scene | Class | pixels | lt2 | exposure | bake | bake rms | contrast | chroma | p95 c/l2 | movers/direct/reflect |
|---|---|---|---|---|---|---|---|---|---|---|
| b30_obj_fp | first-person rifle | 91310 | -2.06 | -0.97 | -1.10 | 1.60 | -0.01 | x1.20 | 134/72 | 10/2/88 |
| b30_obj_fp | biped (marines) | 70594 | -1.68 | -0.98 | -0.71 | 1.19 | +0.04 | x1.95 | 97/65 | 18/12/70 |
| b30_obj_fp | vehicle | 13662 | -1.19 | -0.97 | -0.23 | 0.77 | +0.15 | x1.12 | 71/49 | 45/20/34 |
| b30_obj_fp | structure | 660556 | -0.37 | -1.00 | +0.63 | 1.59 | +0.11 | x1.07 | 174/140 | |
| b30_obj_beach | biped (the player's model) | 3599 | -2.79 | -0.96 | -1.83 | 2.17 | +0.22 | x0.76 | 154/68 | 6/2/92 |
| b30_obj_beach | vehicle (Ghost, Pelican) | 70395 | -1.84 | -0.97 | -0.87 | 1.20 | +0.46 | x1.63 | 103/72 | 13/14/73 |
| b30_obj_beach | structure | 730618 | -0.94 | -1.00 | +0.05 | 0.87 | +0.14 | x0.91 | 193/148 | |
| b30_obj_warthog | biped | 6784 | -1.05 | -0.34 | -0.71 | 1.22 | -0.09 | x1.03 | 96/72 | 10/12/78 |
| b30_obj_warthog | vehicle (Warthog, Pelicans) | 100544 | -0.99 | -0.34 | -0.65 | 1.07 | +0.01 | x1.59 | 81/58 | 15/8/78 |
| b30_obj_warthog | structure | 554094 | -0.55 | -0.35 | -0.20 | 0.68 | -0.00 | x0.87 | 114/94 | |
| a10_obj_crew | biped (crewman) | 104153 | +0.78 | -0.36 | +1.13 | 1.37 | +0.29 | x1.59 | 54/70 | 63/0/37 |
| a10_obj_crew | object (consoles, doors) | 66182 | +2.10 | -0.35 | +2.46 | 2.74 | +0.67 | x2.08 | 80/192 | 91/0/9 |
| a10_obj_crew | structure | 749504 | -0.47 | -0.36 | -0.11 | 0.37 | +0.03 | x0.93 | 106/93 | |
| a10_obj_pod | biped (the player's model, crewman) | 53240 | -0.07 | -0.51 | +0.44 | 1.41 | +0.33 | x1.36 | 88/72 | 40/0/60 |
| a10_obj_pod | object (the pods) | 169520 | +0.91 | -0.51 | +1.42 | 2.22 | +0.32 | x1.59 | 151/158 | 70/1/29 |
| a10_obj_pod | structure | 696415 | -0.31 | -0.51 | +0.20 | 1.00 | -0.50 | x0.81 | 104/85 | |

The quick set's objects are few: a50_base_in's crates 36390 pixels, bake -0.31, chroma x1.93, hue +37; c10_facility's
27293, bake +0.23. The pictures are in `~/dev/lt2-baselines/2026-12-04-objects/` on the maintainer's Mac.

- **The objects are off much further than the structure about them, and in opposite directions by place.**
  - In b30's sun their raw light is 0.2 to 1.8 stops under classic, while the structure is +0.05 to +0.63.
  - In a10's lamp-lit bay it is 0.4 to 2.5 stops over, while the structure is -0.11 to +0.20.
- **Their chroma is 1.1 to 2.1 times classic's, and their contrast is up to 0.67 stops higher.** That is the
  "shiny" look: saturated, contrasty, and lit mostly by their reflections (60 to 92% of the lanes' light outdoors).
- **The first-person rifle** (`b30_obj_fp_first_person.png`):
  - Classic's rifle is an even silver: the cube term over the whole gun.
  - lt2's rifle is its dark brown base, with a sharp mirror of the ground and a crisp blue streak of the sky.
  - In Halo's gamma (8-bit means over the rifle's pixels): classic 61; lt2's picture 43; lt2's diffuse views (movers
    plus direct) 29; so its reflection adds about 14. Classic's cube term there is then about 61 less a diffuse of
    about 29, roughly 32. On average lt2 reflects about half of classic's, and all of it as a mirror.
- **The views do not add up at objects.** The reflect view alone is 1.3 to 4.5 times the reflection's part in the
  picture (the rifle's reflect view is 63 against the 14 above; the marines' 24 against about 0). The movers view
  leaves out the objects' shadow (movers' a), so it overstates the diffuse where objects shade each other. The
  shares above are indications only; why the reflect view at an object's pixel exceeds the picture is not traced.

### Classic's model pass against lt2's (the derivation)

Classic draws a model (`shader_model`) in one combiner pass in Halo's gamma (rasterizer_xbox_models.c's
`_rasterizer_model_draw`, 1670). It has no specular pass and no highlight from lights.

```
FB = detail(t0, t1) x min(1, v0 + G S) x lerp(1, cc, B)  +  cube(R) x v1.rgb x R_mp x v1.a
v1 = clamp(par + (perp - par) (N . V))
```

- **The combiners** are stages 0 to 7 at rasterizer_xbox_models.c:979-1056 and 910-926. The multipurpose map's
  channels: R is the reflection mask, G the self-illumination, B the change colour.
- **v0** is the vertex lighting (rasterizer_xbox.c:1205, `rasterizer_set_model_lighting`):
  - the ambient, `0.4 L + 0.03` (object_lights.c:546);
  - two distant lights (object_lights.c's `build_distant_lights`, 3136);
  - at most two point lights.
- **v1** comes from the model's vertex programs 9, 10 and 17, instructions 37 to 44 of program 9 (disassembled from
  rasterizer_xbox_vertex_shaders_data.inc). It is linear in N . V, with no power.
- **par and perp** (rasterizer_xbox_models.c:2171-2194) are the shader's parallel and perpendicular tints and
  brightnesses, times the object's reflection tint Rt and the distance fade `reflection_fraction` (1823-1841).
- **Rt** (object_lights.c:3160-3166) is `clamp(3 D + 0.5) clamp(2 L + 0.25)` in rgb and `clamp(1.5 lum(L) + 0.25)` in
  alpha:
  - D is the ground's diffuse texture under the object (`sample_diffuse_texture`, 3297);
  - L is its lightmap texel (`sample_lightmap`, 3304);
  - both are averaged over five points (3449, 3480) and eased over time (render_objects.c:1355).
- **The first-person weapon** takes the player's lighting and Rt, and a fade of 1 (first_person_weapons.c:760-842).

lt2 adds the same terms in gamma (lt/compose.frag's `halo_gamma`), but its reflection term departs from classic's in
four places:

1. **The view factor.** lt2 takes `lerp(par, perp, (N.V)^4)` (lt/material_draw.frag:362-366, lt/material.glsl:487-489)
   where classic takes N.V. Where a shader's parallel brightness is the greater, lt2's strength is the higher: at N.V
   0.7, 0.83 against classic's 0.51 for parallel 1 and perpendicular 0.3, 2.9 times in linear light. Routed to
   lt2-compose (its item (b): models N.V, the environment (N.V)^2).
2. **The lobe.** A drawn model that reflects is a perfect mirror:
   - material_draw.frag:337-343 writes its guide roughness as `model_roughness`, which is 0 wherever it reflects;
   - lt2_reflect.glsl:690-692 returns the guide's byte whenever it is not 255.
   So the cube map's own blur (`lt2_reflect_cube_alpha`, which c3323509d added so that "the sniper rifle [is] no
   longer a mirror") reaches only rays' hits, never a drawn pixel. Classic's reflection is a lookup into a soft cube:
   its sharpest reflection is the cube's own detail. This is the rifle's sharp ground and sky. The environment's
   drawn pixels skip the cube's blur the same way. Sent to lt2-compose, which owns the cube's sampling.
3. **The first-person weapon is never anchored.** Its vis is taken as none (lt2_reflect_pixel.glsl:95-100), so its
   reflection is the traced radiance as it is (293-301): no classic cube term, no Rt, no content ratio, and (2) still
   a mirror. In the sun its mirror direction sees the darker ground and a sliver of sky, so it reflects about half of
   classic's on average and all of it sharp.
4. **The reflection tint's D.** `lt2_reflect_model_tint` (lt2_reflect_pixel.glsl:185-200) takes the object's still
   light at the pixel for both D and L. Classic's D is the ground's albedo under the object and its L the lightmap
   there, one value per object (averaged over five points, eased). Where the light is under 0.17 (Halo's gamma),
   lt2's `clamp(3 D + 0.5)` falls below 1 where classic's, with the ground's albedo, stays at 1. lt2's tint also
   varies across the object with its own light, which classic's does not.

On top of these, an anchored object's reflection carries the traced content ratio about its surface's mean (up to 4
times either way, its hue 2 times: lt2_reflect_pixel.glsl's `lt2_reflect_content`). On a curved model this spreads
the bright sky above and the dark ground below over one surface, which raises the contrast that the table shows.

### What is left to fix (proposed, after lt2-compose lands)

- (1) The view factor, lt2-compose's.
- (2) A drawn model's lobe no narrower than its cube map's blur: take max(guide, cube) for a model's material in
  `lt2_reflect_roughness_derived`. For the first-person weapon, carry the cube's blur in its guide from the material
  pass. An experiment, `local/objects-cube-blur-exp` (9dc85f23fb, on omarchy's mirror), does the first, not measured.
- (3) The first-person weapon anchored as the other models are: its material from its draw (the guide or the material
  pass), so that its reflection is classic's cube term times Rt (the player's) times the content ratio.
- (4) `lt2_reflect_model_tint` with classic's D and L: the ground's diffuse texel and lightmap texel under the object,
  one value per object as `build_distant_lights` has them (the light under the object, not the pixel's).
- Then measure these scenes against this table. Neither the a10 objects' excess (+1.1 to +2.5 stops raw, 63 to 91%
  of it the movers view, the probes' still light) nor the b30 objects' shortfall in the sun is the reflection
  alone. The objects' diffuse light (lane G's probes against classic's v0, and the sun's direct on objects) is the
  next thing to split, with the reflect view's excess traced first.

## The reflection's view factors, the changing lights in gamma (2026-12-04)

What #1750 left open, measured on master's recordings after the MCC merges (4ac24dd126's game side) with a debug build
whose `HALO_LT2_REFLECT_DEBUG` views put one quantity in the reflection's place at the anchored pixels (20: classic's
term with the mask, 21: 1, so the compose shows the specular albedo, 22: the atlas's texel C^2.2, 24: classic's term
without the mask, 25: no reflection) and a replay that draws classic's frame with one pass's draws left out. lt2's
compose adds its terms in Halo's gamma, so a view's raw half floats less view 25's are that term in gamma exactly;
classic's are its PNG's values less those of its frame without the pass. Values are region means in gamma.

**The anchored reflection matches classic's reflection pass where there is no fog.** With the view factor below,
lt2's term without its content ratio (view 20) against classic's reflection pass (its frame less its frame without
the reflection draws):

| Region | classic | lt2, view 20 | ratio | classic's mask | lt2's mask |
|---|---|---|---|---|---|
| a50_base_in left pillar | 0.037/0.015/0.079 | 0.037/0.015/0.077 | 0.98 | 0.343 | 0.342 |
| a50_base_in right pillar | 0.047/0.020/0.098 | 0.047/0.020/0.098 | 1.00 | 0.380 | 0.380 |
| a50_base_in floor | 0.082/0.013/0.125 | 0.084/0.013/0.130 | 1.03 | 0.688 | 0.687 |
| b30_gate_out right wall | 0.029/0.043/0.048 | 0.029/0.043/0.049 | 1.01 | 0.242 | 0.242 |
| b30_gate_out frame | 0.044/0.078/0.084 | 0.044/0.078/0.084 | 1.00 | 0.54-0.60 | 0.54-0.60 |

(the mask: the term with it over the term without it, classic's from its frame without the mask pass.) So the
reflection lightmap mask is right (L's weights (0x80, 0xB0, 0x50) / 255 and its clamp, s's 8 bits, the ^2.2), and
the atlas's texel is classic's cube texel: classic's term without the mask per unit of lt2's specular albedo against
the atlas's (view 22 over view 21) is 0.383/0.149/0.568 against 0.375/0.147/0.549 on the left pillar, 0.389/0.081/
0.447 against 0.398/0.081/0.463 on the floor, 0.805/0.769/0.876 against 0.813/0.775/0.879 on b30's wall. The quarter
over classic and the 0.06 to 0.12 per channel of the section before do not reproduce measured this way: they were
estimates, the mask predicted from the lightmap's texel (HALO_LT2_STILL_DEBUG=1) rather than measured, classic's
cube texel its reflection over a specular albedo taken at (N.V)^4, on the recordings before today's MCC merges.
Nothing to change in lt2_reflect_lightmap_mask or the cube atlas.

What is left of the reflection against classic is the content ratio and the fog:

- The anchored reflection (with its content ratio) is 0.88 to 0.94 of classic's on a50's pillars and floor in gamma:
  the ratio's mean over a surface is 1 in linear light, and its gamma's mean is less where the traced content varies.
- On c10_facility lt2's reflection in the picture is 0.70 to 0.76 of classic's, the same with the anchor's content
  ratio or without it, and the same with the atlas made from 16 or 8 texel faces (so not the cube's level of detail;
  every anchored pixel there is a bumped cube map, as on a50 and b30). c10's facility has fog (classic's fog pass adds
  15% to the frame), and the two fogs combine differently: classic's fog pass blends in its gamma (frame (1 - f) +
  colour f), lt2's compose adds the fog's in-scattered light in linear light before the gamma (T x + S), which
  compresses every term under it. Lane V's.

**The reflection's view factor, environment shaders: (N.V)^2.** Classic's reflection pass (_reflection_draw):
combiner 0 writes the dot product to r0, combiner 1 writes r0 r0 to r0, combiner 2 squares only the cube's term (r1,
C^4 to C^8) and discards its r0 output, so combiner 3's lerp of the perpendicular and parallel colours and
brightnesses reads (N.V)^2. lt/material.glsl's specular albedo, lt2_reflect_scale.glsl's classic term and
lt2_reflect.glsl's highlight-to-reflection ratio now take (N.V)^2 (they took (N.V)^4). The bake's kernels compile to
the same SPIR-V (the bake does not read the specular albedo): no rebake.

**Models: N.V itself.** The model vertex programs (9, 10 and 17; program 9's instructions 37 to 44, decoded with
nv2a_vsh.c's fields) write oD1 = dp3(the eye's direction normalized, the normal) c[-81] + c[-80], c[-81] the
perpendicular colour and brightness less the parallel ones, c[-80] the parallel ones (rasterizer_xbox_models.c), the
colour output clamped, no power. lt/material_draw.frag (a drawn model) and lt/material.glsl's material_model (a ray's
hit) took (N.V)^4; both take N.V now. On the object scenes (lt2/objects-drift's, the raw light at exposure 1 against
classic): b30_obj_fp's bipeds -0.71 -> -0.23 stops, b30_obj_beach's vehicles -0.87 -> -0.53, b30_obj_warthog's bipeds
-0.71 -> +0.03. The first-person rifle is unchanged (-1.10 -> -1.09, the blue streak along its barrel as it was): its
reflection is a mirror of the ground and sky (roughness 0, its vis not a model material), not the tint's power.

**The changing lights add in Halo's gamma.** Classic draws its dynamic lights between the lightmap pass and the texture
pass, one draw a light, each blended ONE by ONE into the 8-bit framebuffer (_diffuse_lights_begin), which the texture
pass then multiplies by the texture: (g(lightmap) + sum of g(light i)) T. Lane F now writes the changing lights apart
(its own slot 42: each light's g, its visibility's g by it), and lt2_final adds them to the rest of the pixel's light
in gamma, (g(rest) + changing)^2.2, which the compose's albedo multiplies as classic's texture pass does. The rest
stays linear: the still light, lane F's suns (an anchored pixel's share of the lightmap's light), the lightmap's live
fixtures (`LT2_LIGHT_FLAG_LIGHTMAP`), and the objects' bounce, light the surface receives that classic has no term
for, which adds to the still light as light adds. In the quick set's frames the dynamic lights are small (classic's
pass adds 0.005 in red on a50_base_in, nothing on c10_facility), so the pictures move by a hundredth of a stop; it
tells where lights are strong against the light under them (d40, a fired weapon, the flashlight).

The quick set, master against this, on the 5900x (the raw light at exposure 1 against classic):

| Scene | Region | before: stops, hue, chroma | after |
|---|---|---|---|
| a50_base_in | left pillar | -1.20, -14.2, x0.95 | -1.11, -15.6, x0.98 |
| a50_base_in | right pillar | -0.15, -0.1, x0.98 | -0.09, -2.2, x0.98 |
| a50_base_in | floor | +0.20, +4.5, x1.01 | +0.22, +4.2, x1.03 |
| b30_gate_out | right wall | +0.38, +2.6, x0.91 | +0.43, -0.0, x0.96 |
| c10_facility | frame | +0.37, +1.4, x1.13 | +0.38, +1.3, x1.13 |

(hue: the shift from classic's, degrees.) b30's right wall is brighter than classic either way, and not from its
reflection (lt2's term there is classic's, above): its still light's.

The full set on omarchy, master against this (the drift tool's measure: the picture against classic, the raw light
at exposure 1, its spread and chroma):

| Scene | picture | bake | bake rms | chroma |
|---|---|---|---|---|
| b30_gate_out | -0.63 -> -0.62 | +0.20 -> +0.22 | 0.53 -> 0.53 | x0.99 -> x0.99 |
| b30_gate_in | +1.12 -> +1.12 | +0.25 -> +0.25 | 0.37 -> 0.37 | x1.34 -> x1.34 |
| b30_beach | -0.90 -> -0.89 | +0.10 -> +0.11 | 1.04 -> 1.04 | x0.90 -> x0.90 |
| a50_lift_night | +1.02 -> +1.02 | +0.20 -> +0.20 | 0.71 -> 0.71 | x1.29 -> x1.29 |
| a50_lamps_night | +0.97 -> +0.97 | +0.05 -> +0.05 | 0.40 -> 0.40 | x1.28 -> x1.28 |
| a50_base_in | +0.34 -> +0.36 | +0.02 -> +0.06 | 0.56 -> 0.57 | x1.10 -> x1.12 |
| a50_hangar | +0.61 -> +0.63 | +0.14 -> +0.17 | 0.49 -> 0.53 | x1.13 -> x1.14 |
| a10_cryo | +0.10 -> +0.11 | +0.31 -> +0.34 | 1.16 -> 1.19 | x1.22 -> x1.20 |
| a10_corridor | -0.10 -> -0.09 | +0.35 -> +0.37 | 0.85 -> 0.87 | x0.94 -> x0.94 |
| a10_launch_bay | +1.29 -> +1.35 | +0.28 -> +0.38 | 1.92 -> 1.94 | x0.85 -> x0.86 |
| c10_swamp | +1.46 -> +1.46 | +0.72 -> +0.72 | 0.88 -> 0.88 | x2.46 -> x2.46 |
| c10_facility | +0.68 -> +0.68 | +0.25 -> +0.26 | 0.37 -> 0.38 | x1.26 -> x1.26 |
| d40_dark | +0.14 -> +0.14 | -0.68 -> -0.67 | 1.04 -> 1.04 | x1.06 -> x1.06 |

Every scene moves by a tenth of a stop or less, and brighter: the reflections, where a shader's perpendicular
brightness exceeds its parallel one, are lerped toward it by (N.V)^2 as classic's are. Where a scene was already over
classic (a10's launch bay, a50's hangar) that is a little further from it in the frame's mean; the term itself is
classic's (above), so what is over classic there is not the view factor.

## The bake sees the world the lightmaps were made with (lane C, 2026-12-04)

The anchor (#1735) takes the still light as the lightmap times the bake over its own low-pass, so the bake has to
see what the lightmap saw. a50's left pillar's left half was -1.49 stops under classic (master 4ac24dd12, the raw
light at exposure 1): 84% of the bake's light there was a50's moon, through the antechamber's door, which neither
the lightmap nor lane F's traced moon has.

**What the lightmaps were made with.**

- The structure and the scenery: Bungie's HEK tutorial ("Radiosity (Lighting)": static models such as `.scenery`
  objects cast shadows and block light in the radiosity; vehicles and characters cast dynamic shadows), c20
  (scenery, "because these objects are non-moving, they cast shadows in lightmaps", with their collision model).
- The doors, as placed (shut): a50's antechamber has a small door (a machine, `levels\a50\devices\small door`) 4
  world units from the camera, at position 0. Traced against the structure and the still placements alone the moon
  reaches the pillar's left half (lane F's moon 0.0003 to 0.0097 linear there), the lightmap holds none of it (its
  texels as orange as the rest), and with the door in the bake's world the pillar comes to classic (below): the
  door shut out the moon in the lightmap's world too. Vehicles, characters and items are not in it (the HEK
  tutorial), so the bake leaves them out.

**"0 objects classed still" was a count, not a fault.** `world_rt_source_still` answers as designed. The static
placements (unnamed scenery and devices with no animations and no body, `world_sdf.c`'s `sdf_scenery_static`)
are sent as the structure's own instances since #1350 (`world_rt.c`, `world_proxies_source_lightmapped`), so
they were in the bake all along (b30: 577 scenery placements, the boulders among them; a50: 638 scenery and 132
light fixtures), and the backend's log counted object instances only. What was left out are the placements that
are named, animated or have a body: b30's 85 leafy trees (one looping animation each), its doors and holo
controls; a50's 124 small doors, 32 prison doors, its mustering and shuttle bay doors (a run's every object and
why, from a debug build's log, not kept).

**The rule** (`world_rt_source_placed`, `XGPU_WORLD_RT_FACT_PLACED`): scenery, a machine, a control or a light
fixture on no other object, standing at one of the scenario's placements of its definition when first asked,
whatever its name or animations. The backend keeps such an instance in the still world (the bake's mask bit) as it
moves, never demoted, and counts it in the still world's set where it first stood (`xgpu_vulkan_rt.c`'s
`rt_held`), so a door that opens or a tree that sways asks for no bake again. The bake is made as a level starts,
with its doors as placed, as the lightmaps hold them; lane F's rays see a door open. The movers' shapes are as
they were: taking the placed objects out of them took their bounce off b30_gate_out's shaded structure (0.11
stops darker than classic there, with the bake unchanged), so which shapes shade the still light stays lane G's.

| Region (raw light at exposure 1 against classic) | before: stops, hue, chroma, blue's share | after |
|---|---|---|
| a50_base_in, left pillar | -0.88, -14, x0.92, +26% | -0.13, -1, x0.96, +1% |
| its left half | -1.49, -25, x1.07, +78% | -0.15, -1, x0.98, +3% |
| its right half | -0.11, +2, x0.89, -3% | -0.10, +1, x0.89, -1% |
| right pillar | -0.12, +0, x0.97, -0% | -0.12, -1, x0.98, +1% |
| floor | +0.16, +5, x1.02, -9% | +0.16, +4, x1.02, -9% |
| b30_gate_out, shade (direct under a quarter of the still light) | -0.18, +17, x0.61, -1% | -0.21, -29, x0.35, -4% |
| b30_gate_out, sunlit | +0.40, +1, x1.42, -2% | +0.40, +1, x1.44, -3% |
| b30_beach, frame | +0.01, -2, x0.86, -2% | +0.02, -2, x0.86, -2% |

(Region means as in "Classic adds its passes in its gamma"; the blue's share is the channel's part of the mean
colour's luminance against classic's.) b30_beach does not change: its boulders were in the bake already and no
tree is in view. The teal cast in shade (checkpoint 2, against a one-bounce reference) does not show against
classic in these scenes: b30_gate_out's shade is 1 to 4% less blue than classic's, before and after.

The full set (`measure` of all thirteen scenes, master against this branch; the picture's stops, the bake's (the raw light) stops and rms against classic, the chroma). The quick set is b30_gate_out, a50_base_in, c10_facility and a50_lamps_night. The bake's rms is lower or the same in 11 of 13 scenes; d40_dark's is 0.07 higher (1.04 to 1.11, its chroma x1.06 to x0.99), a10_corridor's 0.01; a10_launch_bay's numbers are not lt2's (its lattice is never made in the replay, above).

| Scene | picture before | after | bake before | after | bake rms before | after | chroma before | after |
|---|---|---|---|---|---|---|---|---|
| b30_gate_out | -0.62 | -0.63 | +0.22 | +0.19 | 0.53 | 0.52 | x0.99 | x0.98 |
| b30_gate_in | +1.12 | +1.11 | +0.25 | +0.24 | 0.37 | 0.36 | x1.34 | x1.24 |
| b30_beach | -0.89 | -0.90 | +0.11 | +0.10 | 1.04 | 1.04 | x0.90 | x0.90 |
| a50_lift_night | +1.02 | +1.02 | +0.20 | +0.20 | 0.71 | 0.71 | x1.29 | x1.29 |
| a50_lamps_night | +0.97 | +0.97 | +0.05 | +0.05 | 0.40 | 0.40 | x1.28 | x1.28 |
| a50_base_in | +0.36 | +0.38 | +0.06 | +0.10 | 0.57 | 0.47 | x1.12 | x1.09 |
| a50_hangar | +0.63 | +0.61 | +0.17 | +0.14 | 0.53 | 0.49 | x1.14 | x1.13 |
| a10_cryo | +0.11 | +0.10 | +0.34 | +0.31 | 1.19 | 1.15 | x1.20 | x1.21 |
| a10_corridor | -0.09 | -0.09 | +0.37 | +0.39 | 0.87 | 0.88 | x0.94 | x0.95 |
| a10_launch_bay | +1.35 | +1.29 | +0.38 | +0.28 | 1.94 | 1.92 | x0.86 | x0.85 |
| c10_swamp | +1.46 | +1.46 | +0.72 | +0.72 | 0.88 | 0.88 | x2.46 | x2.46 |
| c10_facility | +0.68 | +0.68 | +0.26 | +0.25 | 0.38 | 0.37 | x1.26 | x1.26 |
| d40_dark | +0.14 | +0.12 | -0.67 | -0.72 | 1.04 | 1.11 | x1.06 | x0.99 |

## The water's refraction (lane H, 2026-12-04)

b30's beach showed hard-edged black blotches in the wave troughs, black speckles toward the horizon (behind the
objects of b30_obj_warthog too), and its surf drawn near the horizon. Both were the refraction pass that lt2 draws
before the water's own passes (`rasterizer_xbox_water.c`'s `rasterizer_water_refraction`, its shader
`xgpu_spirv.c`'s `water_refraction`); classic draws none.

- **The blotches.** It took the eye to be under the water where the ripple's normal faced away from it
  (`dot(n, v) > 0`), and refracted the eye's ray from water into air there: past the critical angle at those slopes,
  total internal reflection, no light, black. A ripple turned away from the eye is a wave's far slope, and near the
  horizon most of them. The side is now the surface's (the plane of the screen's derivatives, turned to the ripples'
  side); from above the water `refract` never has total internal reflection.
- **The surf near the horizon.** The bent ray went as far as the straight ray went to the surface behind it. At a
  grazing view over a shallow floor the straight ray runs a long way under the surface and the bent one dives, so its
  end lay far under the floor and the screen was read many pixels nearer the eye. It now goes as deep under the
  water's plane as the straight ray's surface lies (never farther than the straight ray).

The water's own passes are not the rest: on b30 its base map's multiply is 1 (a run with the refraction white gave
exactly 1 plus the run with it black), and its reflection adds 0.02 to 0.08 of the framebuffer near the shore.

Measured with `lt2_classic_drift.py measure` replays (bake cache 297b6c24c70246a3), master c5cad51a6 against the fix,
the raw light at exposure 1 against classic (stops: luminance of the region's mean; black: the 0.5th percentile's
luminance, linear, classic / lt2):

| b30_beach region (1280x720) | before | after | black before | after |
|---|---|---|---|---|
| near water, 950-1280 x 600-720 | -0.96 | -0.73 | 0.095 / 0.0003 | 0.095 / 0.046 |
| mid water, 900-1280 x 420-540 | -0.68 | -0.64 | 0.058 / 0.0012 | 0.058 / 0.019 |
| far water, 700-1280 x 300-360 | +0.58 | -0.16 | 0.215 / 0.193 | 0.215 / 0.118 |
| the dark band, 700-1000 x 470-560 | -1.66 | -1.32 | 0.049 / 0.0002 | 0.049 / 0.013 |
| sand, 100-500 x 500-700 | -0.04 | -0.04 | | |

The scene's table: black level 31/1 -> 31/35, bake rms 1.05 -> 0.58, contrast +0.19 -> -0.13. The quick set and
b30's object scenes are unchanged (no water but b30's).

What is left: the near water is still 0.6 to 0.7 stops under classic and less blue-green, and that is what is under
the water, not the water. With the fog's volume unlit (`HALO_LT2_VOLUME_LIT=0`) the near water is -0.45 stops and the
band -0.78, so about half of it is the lit fog's light under the surface (lane V: e0 there against e0_sky). With the
refraction read straight (classic's geometry), the near water is -0.57 and the band -0.93: the bend shows other floor
than classic does. The rest (about 0.3 to 0.5 stops) is the floor's own light or the fog's linear blend, not traced.

### The rocks' bands (2026-12-05)

b30's beach rocks repeated as horizontal bands into the water behind them, scoped and unscoped (F8 reports
2026-12-03_23.14.24, 23.15.15, 2026-12-04_23.06.32; reproduced at the report's camera, `debug_camera_set
"-61.311 -22.567 3.166 260.7 -2.9 0"`). The refraction put its bent point by the straight ray's length or depth and
read the screen there if the surface drawn at that pixel was under the water's plane at all. b30's floor rises
toward the beach, so the straight ray toward a deep, far point meets the shallows and the rocks much nearer the eye:
the far water was read from the shallows (the surf streaked through it), and where the point fell on a rock the bend
was stepped back to 3/4, 1/2 or 1/4 of itself, the rock's outline drawn again at each step. The bent ray is now
marched against the depth copy (8 doubling steps, 5 halvings) and the screen read where it first goes behind the
copy's surface; where that surface stands out of the water, or nothing is behind the pixel, the pixel's own texel.
The quick set and b30_beach are unchanged to 0.01 stops.

That left a pale column over each rock, its outline rising up the water: where the march met the rock the pixel's own
texel was read, and beside it the bent read, and the two carried different fog. The screen's texels are the compose's,
each surface seen through the fog along its own pixel's straight ray (T L + S): the pixel's own texel is the far floor
through a long path under the water, the bent read the floor just under the surface through a short one. Under lane
V's lit fog those differ (lavender toward the horizon, teal near): experiment builds at the spot took the contrast
between a column and the water beside it (8-bit sRGB) from 15/7/10 to 2/2/9 without the air's sun, 4/3/3 without its
probes, 6/4/8 with the sun unshadowed, and with the fog unlit (`HALO_LT2_VOLUME_LIT=0`) the columns vanish: the lit
air's light varies along a path under the water, which is lane V's design. What was wrong is the refraction showing
fogs of two paths side by side.

What the bend moves is the floor seen through the fog, T L, not the fog. So the bent read is now taken by the share the
pixel's own fog lets through, T at its straight surface (Halo's fog read exactly, as `lt/fog.glsl` and the compose
have it), and the pixel's own texel for the rest. Where that fog hides the floor (deep water) the pixel shows what
classic's does, and a fallback beside it is the same; in the shallows the floor bends. The column against the water
beside it: 15/7/10 -> 1/1/1; b30_beach's water within 0.15 stops of master's (its dark band 0.3 lighter), its
surf where classic draws it.

Tried and dropped, at the spot and on b30_beach:
- the fog taken out of the texels and put back as the pixel's own (S + T_s / T_b (c - S_b), the light grid's S and T):
  the columns went, but the grid's transmittance is its cells' middles', which parts in steps at its slices where a
  ray crosses the fog's plane (the surf in horizontal bands), and with the exact transmittance the surf vanished: the
  screen over the floor is not all at the floor's depth (the surf is drawn at the surface, before the water);
- the fallback through the bent path's fog: 15/7/10 -> 10/4/6, the bent reads also hold the floor's light;
- the march's last point under the water in place of the pixel's own texel: the boxes about the rocks in the shallows
  fainter, but each column above a rock read the same few texels by its edge, pale streaks.

The debug camera refuses a field of view of 90 degrees or more (`camera_pose.c`): the report's 35 is Halo's own
scoped field of view (the port widens Halo's 70 to `display.fov`), so the unscoped view is 70, not 100.

## Models' reflections drawn as classic's model pass (2026-12-04)

This follows "Objects against classic" above, items 2 to 4 of its derivation. Item 1 (the view factor) is #1752's.

- **The tint and fade are the draw's own.** The game no longer whitens a model's reflection tint with lt2
  (rasterizer_xbox_models.c's `rasterizer_model_reflection_tint`). The material pass takes the draw's own v1 as the
  specular albedo. That v1 is classic's exactly: the vertex program's lerp by N.V, times object_lights.c's tint (the
  ground's diffuse texel and the lightmap under the object, its samples averaged and eased) and the distance fade.
  `lt2_reflect_model_tint`, the stand-in taken from the pixel's own still light, is gone.
- **The cube's blur reaches drawn pixels.** The guides' roughness wins only where it is authored (an ORM map). A
  model's draw writes its material into the guides' low bits (material_draw.frag's `GUIDES_MATERIAL_*`), so its
  roughness, scale and anchor are its draw's, not the vis's. Environment shaders on screen had the same problem: the
  drawn roughness never held the cube's blur. They now take the wider of the two.
- **The first-person weapon is anchored**, its material from its draw.
- **The reflect view is no bug.** It shows the reflected radiance over the specular albedo's luminance
  (lt2_reflect_trace.comp), so it never read as the reflections' part of the picture: 1.3 to 4.5 times that part at
  objects. `lt2_classic_drift.py` now draws the picture with the reflections at a ten-thousandth ("noreflect") and
  reports the reflections' part (the whole less it, as the compose sums in gamma).

Measured on master c5cad51a66, before and after, raw light at exposure 1 against classic. Each cell gives stops,
contrast, chroma and the reflections' part of the picture:

| Scene | Class | before | after |
|---|---|---|---|
| b30_obj_fp | first-person rifle | -1.08, -0.02, x1.20, 62% | -1.72, -0.37, x0.75, 30% |
| b30_obj_fp | bipeds | -0.23, +0.05, x2.04, 27% | -0.24, +0.06, x2.00, 27% |
| b30_obj_beach | biped (the player's model) | -1.81, +0.23, x0.77, 72% | -1.59, +0.43, x0.72, 81% |
| b30_obj_beach | vehicles | -0.86, +0.45, x1.63, 28% | -0.67, +0.54, x1.27, 37% |
| b30_obj_warthog | vehicles | -0.51, -0.02, x1.61, 42% | -0.46, +0.07, x1.53, 52% |
| a10_obj_crew | crewman | +1.06, +0.37, x1.58, 2% | +1.06, +0.38, x1.58, 1% |
| a10_obj_pod | pods | +1.53, +0.35, x1.34, 15% | +1.53, +0.36, x1.35, 15% |
| a50_base_in | objects | +0.08, -0.08, x2.06, 20% | -0.13, +0.00, x2.11, 21% |
| c10_facility | objects | +0.26, -0.07, x0.85, 14% | +0.36, -0.10, x0.95, 16% |

The structure moved by 0.02 stops at most in every scene.

**The rifle.** The blue mirror streak is gone (`b30_obj_fp_first_person.png` in
`~/dev/lt2-baselines/2026-12-04-objects-final-after/` on the maintainer's Mac). It is darker, though, not silver:
- Its anchored reflection is classic's own term, about 5/255 in Halo's gamma. The cube's texel is 0.09 to 0.2 and v1
  R_mp v1.a about 0.18 (`HALO_LT2_REFLECT_DEBUG` 12 and 7). Classic's own reflection on it is that small too.
- Classic's silver is the lit texture, base x v0, the player's lighting in full sun: 56/255. lt2's diffuse light on
  the weapon (the probes at the eye, the traced sun from the eye) gives about half that.

So most of the objects' drift is their diffuse light, not their reflection: a10's objects +1 to +2.7 stops, b30's
-0.2 to -1.8. That is the next change: the objects' still light as classic's v0.

## Models lit as classic lights them (2026-12-05)

lt2 lit a model from lane G's probes (the bake's still light about it, each probe held to the lightmap under it) and
lane F's traced suns: a physical irradiance. Classic lights a model with its own formula, its vertex programs' v0.
object_lights.c's `build_distant_lights` gives it from the lightmap L and the ground's diffuse texel under the
object, averaged over its samples and eased:
- the ambient, 0.4 L + 0.03;
- L along the radiosity normal (its back lit by the translucency);
- the ground's colour from below;
- at most two point lights.

All of it is in Halo's gamma: about 1.4 L on the lit side and 0.4 L on the dark side.

Now a model's pixel takes classic's v0:
- The material pass evaluates it per pixel from the draw's own lighting constants (material_draw.frag's
  `model_still_light`) and writes it into the models' fog target, which lt2 does not read as fog.
- lt2_final gives the pixel no probe light, suns or changing lights. The sun is in the lightmap under the object, and
  the lamps and changing lights the game chose for it are its point lights.
- The compose adds g(A) v0 in Halo's gamma, as classic's combiners do.
- The ambient's share of v0 is multiplied by lane G's share of the light from every side that the objects about the
  model leave (movers' a, carried in the highlight's place: a model has no specular pass).

Raw light at exposure 1 against classic, on master c5cad51a66. Each cell gives stops, contrast and chroma. "Reflections"
is the change above; "v0" adds this one; "share 1" is an experiment with lane G's share held at 1:

| Scene | Class | before | reflections | v0 | share 1 |
|---|---|---|---|---|---|
| b30_obj_fp | first-person rifle | -1.08, -0.02, x1.20 | -1.72, -0.37, x0.75 | -0.06, +0.11, x0.75 | -0.06, +0.11, x0.75 |
| b30_obj_fp | marines | -0.23, +0.05, x2.04 | -0.24, +0.06, x2.00 | -0.60, +0.10, x0.74 | -0.20, +0.09, x0.84 |
| b30_obj_beach | the player's model | -1.81, +0.23, x0.77 | -1.59, +0.43, x0.72 | -0.63, +0.32, x0.89 | -0.53, +0.32, x0.92 |
| b30_obj_beach | vehicles | -0.86, +0.45, x1.63 | -0.67, +0.54, x1.27 | -0.23, +0.10, x0.80 | -0.20, +0.10, x0.80 |
| b30_obj_warthog | vehicles | -0.51, -0.02, x1.61 | -0.46, +0.07, x1.53 | -0.46, +0.09, x1.06 | -0.35, +0.07, x1.09 |
| a10_obj_crew | crewman | +1.06, +0.37, x1.58 | +1.06, +0.38, x1.58 | -1.12, +0.07, x0.70 | -0.35, +0.13, x0.94 |
| a10_obj_crew | consoles, doors | +2.73, +0.79, x2.17 | +2.72, +0.81, x2.18 | -0.27, +0.06, x0.91 | -0.10, +0.14, x0.96 |
| a10_obj_pod | the player's model, crewman | +0.41, +0.36, x1.36 | +0.41, +0.36, x1.36 | -0.55, +0.12, x0.91 | -0.41, +0.12, x0.96 |
| a10_obj_pod | pods | +1.53, +0.35, x1.34 | +1.53, +0.36, x1.35 | -0.25, +0.08, x0.88 | -0.06, +0.05, x0.90 |

The structure is unchanged: 0.04 stops at most in raw light (a50_lamps_night). The picture moves where the auto
exposure follows the objects: a10_obj_pod -0.33 to +0.02.

- **The rifle is classic's silver.** It is -0.06 stops, with no mirror streak (`b30_obj_fp_first_person.png` in
  `~/dev/lt2-baselines/2026-12-04-objects-diffuse3/`).
- **The objects' contrast is classic's** (+0.06 to +0.12 for most). Their chroma moved from x1.3 to x2.2 over classic
  to x0.7 to x1.1.
- **What is left is lane G's share.** It darkens a model in the open by 0.1 to 0.8 stops: the crewman standing in
  the bay, from -0.35 with the share at 1 to -1.12 with it. That holds even taken on v0's ambient alone, which is most
  of v0 on a side away from the radiosity normal. It is more occlusion than the objects about him can make, so
  lane G's proxies are the next thing to trace: the model's own shapes left out by the owner slot, its neighbours'
  reach.

### R measured from every side (2026-12-05)

lt2/objects-rt multiplies a model's v0 by R, lt2's light at the pixel over its light at the points where the game
samples the object's lighting. R was lane G's held still light less each sun a moving object blocks at the pixel. But
the probes hold no sun (`lt2_probes_fill.comp` takes the suns' direct light out of the lightmap they are held to), so
the subtraction took off light that was never there.

On b30_obj_beach the player stands in a landed Pelican's shadow. His sun rays meet it 1.2 to 1.6 units along them;
his feet, where the sun passes under its belly, are lit. Measured over his pixels (medians, a debug build's terms
written to the highlight view):

- the blocked sun's power on a level plane was 17 times the still light at his points;
- his own held still light was about the same as theirs (0.97 times);
- so R was 0 on 95% of his pixels: a black silhouette, -3.83 stops against classic. In lt2's own picture the shaded
  sand beside him is 0.20 of the lit sand.

R is now the light from every side at both ends (its mean over every way a surface faces: a model faces every way,
and v0 turns its surfaces itself). That is lane G's held still light's zeroth band, plus a quarter of each narrow
sun's power where its ray reaches: from the pixel past everything (the structure, the objects, the objects classed
still), from the game's points past the still world. In the Pelican's shadow R is about 0.24 for the player. The
sand beside him is at 0.20; it is tilted toward the sun, so more of its light is the sun's.

Raw light at exposure 1 against classic, stops; before, then after:

| Scene | Class | objects-rt | objects-rt-self |
|---|---|---|---|
| b30_obj_beach | the player, in the Pelican's shadow | -3.83 -> -1.38 | -3.83 -> -1.38 |
| b30_obj_beach | vehicles (the landed Pelicans) | -0.46 -> -0.14 | -1.53 -> -0.46 |
| b30_obj_fp | marines | -0.15 -> -0.13 | -0.40 -> -0.17 |
| b30_obj_fp | first-person rifle | -0.06 -> -0.06 | -0.06 -> -0.06 |
| b30_obj_warthog | Warthog | -0.26 -> -0.32 | -0.25 -> -0.33 |
| a10_obj_crew | crewman | -0.41 -> -0.41 | -0.41 -> -0.41 |
| a10_obj_pod | the player, crewman | -0.39 -> -0.42 | -0.39 -> -0.42 |

In the open, the old level-plane measure also left the Pelicans at 0.8 of their points' light (their pixels under
the sunlit sand's bounce, which a level plane does not see); from every side it is about 1.
