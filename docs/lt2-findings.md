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

## Source-lit PT on the Silent Cartographer

The south gate gives two separate checks on a relight. Its door needs the level's placed lamp power. Its floor
needs to reflect thin cyan strips while the camera moves. A high-sample image can distinguish an input error
from a one-sample reconstruction error at the same camera pose.

In the build-2565 recording the two gate lamps reached the renderer with identical white power of 0.03183 per
channel and reach 7.98 world units. In a new recording from the corrected guest they also carry placement power
of (0.12238, 0.12654, 0.07407) and reach 15.91. The PT renderer chooses the placement. These values come from
the map and the existing radiosity conversion. The camera and the scene stayed fixed for each paired comparison.
Both host revisions played the same new recording. Each reference used 64 plays at 16 paths per pixel, with the
diffuse and specular means composed in scene-linear space.

| Camera | Door diffuse luminance before | With placement | Change | Paired standard error of the difference |
| --- | ---: | ---: | ---: | ---: |
| Hall, frame 626 | 0.11571 | 0.12950 | +11.9% | 0.00112 |
| Closer, frame 686 | 0.13350 | 0.14706 | +10.2% | 0.00125 |

The region was the center door, from 47.4% to 52.7% across and 22% to 54% down the 960×540 frame. Its
display-linear luminance rose from 0.03253 to 0.03598 in the hall. The left wall's diffuse change was
−0.000077 with paired standard error 0.000072.

At one sample per pixel, rough metal still breaks up during motion. In the earlier hall reference the outgoing
specular luminance averaged 0.234 on the floor below a cyan strip and 0.0036 on the neighboring floor.
Even at 768 paths per pixel the 90th percentile of relative specular sampling error across 32-pixel tiles was
10.1%. Compare changes to emitter sampling and specular history against the raw lobe and the moving frames
together. The high-sample reference shares the candidate's scene and material assumptions.

The packaged Linux x86-64 preview from `63e1d22f2` ran on 5900x.fabric's RTX 4090 (NVIDIA 620.85.02).
These are live whole-frame times from the beach firefight and south-gate hall, 240 frames per scene per run.
The game used FSR from 1920×1080 to 3840×2160, one path per lighting pixel, one bounce and no frame generation.

| Scene | First run p50 / p90 | Warm repeat p50 / p90 |
| --- | ---: | ---: |
| Beach firefight | 16.26 / 18.93 ms | 9.48 / 12.38 ms |
| South-gate hall | 7.90 / 9.03 ms | 7.96 / 9.31 ms |

Both warm captures fit the 16.67 ms budget used for that iteration. The first beach capture exceeded it.

### The door against Classic

The lightmap in the retail b30 cache contains a broad bright patch on the receiver. On the
`metal strips decorative wide` panel at x=13.127, y=−22, its decoded luminance is 0.397 at
z=10, 0.962 at z=11 and 0.638 at z=12. The two placed fixtures are only 0.135 world units in
front of that plane. Their light hits it at a grazing angle. The level geometry blocks the
narrow sun from the center of the panel. All 703 authored BSP emitter triangles reached the
host. Three nearby material families can directly light the center, including
`light bright overhead` and `light dim white`.

A Classic raster run on the Adreno used the same retail cache, camera script and two screenshot
times as the 4090 recording. The maximum correlation of scene edges was at zero pixel offset
for both poses. Each held PT image here used 512 paths per pixel. Only the allowed number of
bounces changed between PT runs. Values are mean display-linear luminance in the door region.

| Camera | Classic | Shipping ray tracing | PT, one bounce | PT, four bounces |
| --- | ---: | ---: | ---: | ---: |
| Hall, 626 | 0.09548 | 0.07114 | 0.03499 | 0.05029 |
| Closer, 686 | 0.10802 | 0.07569 | 0.03851 | 0.05431 |

The longer paths recover 25% and 23% of the gap to Classic. Raw diffuse illumination on the door
rises by 0.0634 and 0.0689, with paired standard errors of 0.0032 and 0.0014 across eight sample
batches. A global fill would also brighten the adjacent wall, which at the first pose was
already about five times as bright as Classic in the previous high-sample run. Source inventory,
indirect transport and receiver shading remain separate tests for the rest of the baked patch.

### Rough reflections during play

The previous preview selected one of eight candidate static light samples by its diffuse irradiance alone.
A small cyan emitter can be a poor diffuse sample and still dominate a strip's reflection toward the camera.
The new reservoir evaluates each candidate against both the receiver's diffuse and GGX response, then divides
by the selected target during reconstruction of the sample weight. Both lobes still share one shadow ray.
The rifle required a material correction as well. Its shader looked up an artist-blurred cube at a mirror
direction. Treating that as a perfectly smooth physical surface concentrated the sun into isolated pixels.
PT measures the cube's angular correlation when it becomes resident and uses the resulting width for the GGX lobe.

The comparisons below used the same recordings on both revisions. The roughness correction changes the
rifle reference. Both playable builds were compared with that same corrected reference at each pose.
Each row covers five consecutive 960×540 frames. The displayed-pixel error is mean absolute display-linear
luminance error. The motion error uses the difference between adjacent frames after subtracting the change
in the corresponding 512-path reference pair. Raw specular variance is the mean of the per-pixel variances
over 32 plays with one path per lighting pixel, before filtering.

| Region | Raw variance, before → after | Display error, before → after | Motion error, before → after |
| --- | ---: | ---: | ---: |
| Distant cyan reflection, around 626 | 0.910 → 0.364 | 0.05898 → 0.05471 | 0.06341 → 0.06081 |
| Closer cyan reflection, around 686 | 0.289 → 0.169 | 0.02876 → 0.02523 | 0.02046 → 0.01762 |
| Beach rifle, around 324 | 2760.84 → 0.261 | 0.03872 → 0.03361 | 0.04632 → 0.05122 |

The rectangles in output pixel coordinates, with exclusive upper bounds, were (393,301)–(446,388),
(268,410)–(349,496) and (575,351)–(674,518). The mean raw reflected luminances in the two floor crops
were 0.1132 and 0.0768, against high-sample values of 0.1147 and 0.0778. At the distant crop the one-path
display mean was still only 0.028 against 0.079 in the held references. Suppressing isolated samples
removes some legitimate highlights. The rifle's maximum specular pixel in the held 512-path image
fell from 534.4 to 0.876 after recovering the material width. This describes a changed highlight shape.

Reprojecting a longer, unbounded glossy history onto the receiver left streaks during the approach.
At frame 626 the floor near the strip reprojects about 2.5 pixels horizontally and −4.5 vertically
between frames. A reflected emitter need not follow the same screen path. The selected build keeps
the shorter, bounded history, filters current estimates over compatible surfaces and limits isolated
peaks. Across frames 745–747 during the fast turn away from the door, whole-frame motion error fell
from 0.07832 to 0.06812 against a 256-path reference.

Allocating paths by primary material also addresses the moving rifle. The first automatic budget gave four paths
to a reflective first-person surface, two to another reflective surface with perceptual roughness above zero
and below 0.5, and one elsewhere. The allocation uses material inputs and is independent of the sampled light.

| Region | 1/2/4 display error | 1/2/4 motion error | Motion error reduction from previous preview |
| --- | ---: | ---: | ---: |
| Distant cyan reflection | 0.04541 | 0.05609 | 11.5% |
| Closer cyan reflection | 0.02175 | 0.01579 | 22.9% |
| Beach rifle | 0.02332 | 0.03951 | 14.7% |

The rifle's mean displayed luminance reached 0.0352 against the corrected reference's 0.0419. The distant
strip reached 0.0416 against 0.0792 and remains visibly weak. The fast-turn whole-frame motion error reached
0.06009, down 23% from the previous preview. The 463-frame film uses the same recorded camera, animation
and effects on each side. The raw references and region errors were computed from lossless images.

The 1/2/4 allocation missed that iteration's 16.67 ms p90 target on the beach in both warm runs. The selected build
(`5c88be0d2`) uses three paths on reflective first-person surfaces. It spends the second world path only
when view-dependent Fresnel reflectance reaches 0.2 in at least one channel on a non-mirror surface below
0.5 roughness. Explicit numeric path counts and the held reference can still be fixed independently.

Live whole-frame p90 in milliseconds on 5900x.fabric's RTX 4090, driver 620.85.02. Each cell gives the
first pass followed by two warm runs. Each scene window contains 240 frames at 3840×2160 output, FSR from
1920×1080, one bounce, with zero frames generated.

| Path allocation | Beach, first / warm / warm | Hall, first / warm / warm |
| --- | ---: | ---: |
| One everywhere | 18.70 / 11.80 / 11.81 | 9.24 / 9.79 / 9.64 |
| Two everywhere | 20.86 / 18.30 / 18.53 | 20.42 / 14.35 / 16.46 |
| First automatic 1/2/4 | 20.60 / 16.72 / 17.28 | 19.24 / 14.16 / 14.04 |
| Selected automatic 1/2/3 | 19.84 / 15.14 / 15.91 | 13.86 / 14.16 / 13.42 |

On full replay with the packaged build's shader set, the selected budget gave the following results against
the same 512-path poses. The first two regions retained their 1/2/4 motion scores. The rifle gave up some
of the four-path improvement while beating the previous preview in both measures. During the three-frame
fast turn, the selected whole-frame motion error was 0.06009.

| Region | Selected display error | Selected motion error | Motion error reduction from previous preview |
| --- | ---: | ---: | ---: |
| Distant cyan reflection | 0.04541 | 0.05609 | 11.5% |
| Closer cyan reflection | 0.02175 | 0.01579 | 22.9% |
| Beach rifle | 0.02543 | 0.04241 | 8.4% |

Selected-build mean raw specular luminance on the rifle was 0.06075 against 0.06048 in the reference.
Its displayed mean was 0.0329 against 0.0419. The distant strip reached 0.0416 against 0.0792.
The raw strip mean was 0.1140 against 0.1147; much of the displayed highlight is still lost between the one-frame estimates and the composed image.

### RTX 4090 baseline for 120 Hz

The same playable build (`5c88be0d2`) ran the b30 firefight and hall approach on the RTX 4090 with the Linux
DLSS add-on. The NGX log confirmed Super Resolution from 1920×1080 to 3840×2160. The uncapped offscreen run
advanced the game by 1/120 second per render, with one bounce, automatic 1/2/3 paths and zero generated frames.
Each scene window covered 960 frames. The two runs shared a cache. The second was the warm measurement.

| Scene | First whole-frame p90 | Warm whole-frame p90 | Warm whole-frame p99 | Warm GPU p90 | Warm frames within 8.33 ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Beach firefight | 17.04 ms | 15.61 ms | 27.85 ms | 15.62 ms | 0 / 960 |
| South-gate hall | 14.72 ms | 14.30 ms | 16.96 ms | 14.35 ms | 0 / 960 |

Warm game-thread CPU p90 was 3.71 ms on the beach and 2.48 ms in the hall. The previous FSR run used a
1/30-second motion step. Comparing the two tables also changes the sequence of poses and temporal histories.

In a separate GPU profile, six kernel-timing summaries from inside each scene window covered 180 timed frames
per scene. The path-tracing dispatch averaged 7.52 ms on the beach and 8.47 ms in the hall. DLSS averaged
1.56 and 1.54 ms respectively, and the PT resolve averaged 0.33 and 0.59 ms.

A separate 960×540 replay isolated noise at a fixed pose. The camera and draw commands stayed fixed, the
renderer advanced its random seeds, and both sample budgets used the playable filter. After 32 held plays,
16 consecutive frames gave these mean absolute changes in equivalent 8-bit gray levels.

| Region | Automatic 1/2/3 paths | 16 paths |
| --- | ---: | ---: |
| Beach sand, frame 324 | 1.92 | 0.31 |
| Rifle, frame 324 | 8.15 | 3.98 |
| Distant cyan strip, frame 626 | 9.26 | 5.78 |
| Beach sky, frame 324 | 0.00 | 0.00 |

The sand's raw specular contribution was zero. Its raw diffuse standard deviation (root mean per-pixel
variance) fell from 0.205 to 0.051. Both diffuse illumination and glossy reflections need reconstruction at
the playable ray budget.

### Full-density source-lit PT on the RTX 4090

The Silent Cartographer firefight and south-gate camera route ran with NVIDIA Ray Reconstruction at
3840×2160 output. Both the raster and PT lighting used the listed input size. This run used the 4090,
NVIDIA driver 620.85.02, NGX runtime 310.9.16, automatic 1/2/3 camera paths and one continuation bounce.
The benchmark advanced the game by 1/120 second per rendered frame with dynamic resolution, vsync and
frame generation off. Each window covers 960 rendered frames in one offscreen run per input size.

| Input | Scene | Frame p50 | Frame p90 | Frame p99 | GPU p90 | Frames within 8.33 ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 2560×1440 (Quality) | Beach | 22.04 ms | 26.59 ms | 30.44 ms | 26.54 ms | 0 / 960 |
| 2560×1440 (Quality) | Hall | 22.73 ms | 25.75 ms | 34.22 ms | 25.80 ms | 0 / 960 |
| 3840×2160 (native) | Beach | 43.23 ms | 53.33 ms | 65.36 ms | 53.32 ms | 0 / 960 |
| 3840×2160 (native) | Hall | 48.70 ms | 51.47 ms | 54.20 ms | 51.45 ms | 0 / 960 |

At 1440p input, game-thread CPU p90 was 4.25 ms on the beach and 2.53 ms in the hall. At native 4K,
the corresponding GPU times were about twice those at 1440p. Both input resolutions exceeded the 120 Hz
budget on this route.

For image quality, two fresh recordings captured 196 frames of beach combat and hall motion at 30 Hz.
Native and Quality started recording 69 frames apart. After alignment, tick, eye position, forward and up
vectors and horizontal field of view matched in every frame. All three candidates produced 3840×2160 images.
Each of the four test poses and its two adjacent frames had a separate native reference accumulated
from 32 held plays at 16 paths per pixel per play.

Mean absolute luma error was measured in the original 4K pixels on a 0–255 display-code scale.

| Crop | 1440p + SR and PT filter | 1440p + RR | Native + RR |
| --- | ---: | ---: | ---: |
| Moving beach rifle | 10.96 | 3.58 | 3.22 |
| Distant floor reflection | 17.59 | 11.68 | 9.80 |
| Near floor reflection | 9.57 | 6.79 | 6.30 |

Over nine frames with the camera at rest near the door, mean absolute change per frame was 1.01 levels
with Quality SR, 0.26 with Quality RR and 0.30 with native RR. The finite 512-sample references also
contain grain. At the more distant moving floor, the 99th percentile of positive luma error rose from
49.96 with Quality SR to 66.98 with Quality RR, even as the mean error fell. Average brightness alone
misses that behavior. Native RR retains finer sand texture and floor edges than Quality RR in the
full-resolution crops.

The preview at `31dfd00a2` skips the hybrid renderer's still-light, direction and anchor images during
ordinary PT play. Their emitter preparation still runs. The replay requests the images when measuring
the bake-coverage mask. Three RGBA16F images cover 199 MB at native 4K. Earlier GPU timestamp blocks
put that pass at 1.13–1.99 ms at native and 0.52–0.83 ms at Quality. A fresh live run on the same route
gave the following whole-frame results. Each scene again had 960 rendered frames, all above 8.33 ms.
Differences between the two live runs also include run-to-run timing variation.
The three 4K beach and gate pose readbacks and the requested mask were byte-identical before and
after the pass was removed from play. A separate Keyes run verified full 3840×2160 PT and RR at
the default lighting scale.

| Input | Beach p50 / p90 / p99 | Hall p50 / p90 / p99 |
| --- | ---: | ---: |
| 2560×1440 (Quality) | 21.37 / 25.88 / 29.98 ms | 20.60 / 21.77 / 25.21 ms |
| 3840×2160 (native) | 42.49 / 52.38 / 63.72 ms | 47.04 / 49.94 / 57.17 ms |

Two shader experiments on the same recordings stayed out of the preview. Skipping a second traversal
when the first encountered no attenuating transparent material produced identical raw diffuse, raw
specular and displayed pixels in three b30 and three d20 poses. It saved about 0.4 ms in two timed
intervals, but the late door turn took longer. Reusing the local emitter distribution more heavily
at matte secondary hits lowered beach PT kernel time from 11.81 to 11.06 ms at Quality and 27.57 to
25.64 ms at native. In the Quality hall it raised the kernel from 15.29 to 15.76 ms. Only 0.22–0.59%
of static emitter queries there qualified. That makes finite-emitter sampling at primary and glossy
surfaces a higher priority for this hall.

A guide-only replay at Quality supplied the visible emitter's distance when no sampled primary
glossy continuation had supplied one. Both raw radiance buffers were byte-identical in the three
poses. The distant-strip crop already had glossy distances at 75.86% of pixels, and another 21.64%
received the finite-emitter distance. The crop's mean absolute luma error moved from 11.457 to
11.468 and its positive-error p99 from 60.68 to 61.12. Near-floor and rifle differences were also
small. The preview keeps the original distance guide.

A second Quality experiment shared candidate emitter IDs inside each 2×2 group of matching primary
surfaces. Each receiver sampled its own point on the emitter and traced its own shadow. Over two
opposite-order runs, the PT kernel rose from 15.29 to 21.05 ms in the hall and 11.82 to 16.26 ms
on the beach. Mean reference error improved 0.73% on the distant strip, 1.53% on the near strip
and 0.20% on the rifle. Selecting and scoring the neighboring candidates inside the tracing pass
cost more than those small image gains. The experiment used only current-frame samples. The
feedback-guided sampler in NVIDIA's RTXPT prepares its tile distributions before the main trace
using previous-frame contributions, which remains a separate architectural test.

### Previous-frame light selection in b30

The optional sampler in `37ab9102d` mixes static emitter IDs learned from visible contributions in
the previous frame with the existing power and triangle-local proposals. On the RTX 4090, with
2560×1440 lighting and rasterization, 3840×2160 DLSS Ray Reconstruction output, auto 1/2/3 samples
and one bounce, its tile prepass took 0.07 ms in the south gate. Counters in the trace measured the
share of primary static-light proposals actually drawn from history. With four candidates on
receivers with history, that share was 18.3% on the beach, 49.2% at the distant cyan strip, 47.9%
at the near strip and 36.8% on the turn. Receivers without history and secondary hits kept eight candidates.

| Variant | Beach PT plus tile pass, ms | Hall PT plus tile pass, ms | Distant strip mean absolute error | Distant strip temporal error | Distant strip positive-error p99 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Original, eight candidates | 11.81 | 15.29 | 0.02660 | 0.04282 | 0.1942 |
| Four with history, learned proposals | 11.93 | 14.09 | 0.02673 | 0.04297 | 0.2105 |
| Four with history, original proposals | 11.90 | 14.04 | 0.02759 | 0.04388 | 0.2142 |
| Eight with history, learned proposals | 12.51 | 15.85 | 0.02665 | 0.04306 | 0.2195 |

The timing figures average two opposite-order clean replays. Each uses the same 515 consecutive
recorded frames with the recorded picture readbacks removed. Timings are GPU milliseconds for the
tracing and tile passes. Errors use display-linear luminance against three camera-matched native
4K 512-spp poses per crop. Temporal error is the absolute difference between the change in consecutive
output frames and the change in their references. The near-strip temporal error was 0.01558 on the
original and 0.01557 with four guided candidates. The four-candidate control accounts for essentially
all of the hall speedup. Learned proposals recover some image quality over the four-candidate control,
but the distant positive outliers exceed the original. The default keeps the original sampler.

### Assault rifle receiver in native 4K

The Silent Cartographer's first-person assault rifle selects the same 1,964-triangle mesh at all
five detail levels. A same-camera comparison found the silhouette and interpolated normals aligned
with Classic. The original base texture and multipurpose texture are 512×512. The shell stores
its worn-metal pattern in the multipurpose reflection mask. The tag has no normal or detail map.

In the source-lit shader, every nonzero reflectance used to approach white at grazing angles.
On this model the original normal and grazing endpoints both multiply the wear mask. Commit
`5f406e227` carries both authored endpoints through camera and secondary shading, direct light
selection and the Ray Reconstruction guide. On the same 4,500 painted pixels beside the ammunition
counter, mean display-linear luminance was 0.01151 in Classic, 0.09372 in the old native RR path,
and 0.01903 in the corrected native RR path. The corresponding 512-spp values changed from 0.09478
to 0.01973. The video covers 202 consecutive 30 Hz frames at native 4K with frame generation off.

Classic's silver bevel remains brighter in shade. Its artist-painted metal reflection cube and the
PT analytic sky give that bevel different incident light. With four rounds left, the recording also
contains an active first-person muzzle light and nearby warm particle-derived lights even though the
flash sprite is no longer prominent. The authored firing effect spawns muzzle and ejection particles.
The light list combines their power after losing the per-particle attachment marker. Selective removal
of duplicated illumination would require tracking the originating shot and authored particle location
through the aggregation. The 60-round pretrigger pose avoids these nearby lights.

### Where the original draw path costs time

Halo still submits structure, object and first-person draws through D3D8. The shim already discards
the lightmap and reflection draws that ray-traced lighting replaces. The recorded prepass preserves
the surfaces, alpha tests, depth and first-person stencil needed by subsequent draws. On the native
4K beach capture the median frame replayed 328 draw records. The hall replayed nine. Before this
iteration the live game thread's Quality p90 was 4.28 ms on the beach and 2.56 ms in the hall.
The GPU p90 was 25.87 and 21.74 ms in those same windows.

Across 41,044 vertex-state changes sampled from these captures, 99.8% bound a single stream.
Commit `0d57ab005` limits updates to the streams actually bound or cleared, and reuses the Vulkan
vertex attributes for a matching declaration and presence mask. A Ryzen CPU took 26.9–28.1 ns
per recorded vertex-state change before and 7.7–7.8 ns after. The output state hashes matched in
both orders, including after redefining a declaration. The change saves roughly 0.005–0.007 ms per
recorded walk of these frames.

In two 2560×1440-to-4K replays, scene acceleration structure updates, skinning, mesh builds and
opacity micromap updates together took 0.385–0.388 ms on the beach and 0.303–0.305 ms in the hall.
These times cover construction and refitting. Ray traversal and hit shading are charged to the
tracing pass, which took 11.81 and 15.29 ms on those same views before the changes below.

GPU timestamps also identify the cost of retaining the original geometry passes. In the integrated
Quality replay the material raster pass took 0.663 ms on the beach and 0.377 ms in the hall.
The additional primary-visibility query took 0.193 and 0.186 ms. The measured gaps between GPU
submissions were 0.007 and 0.006 ms. Barriers within a submission are included in its GPU time.

* **Irradiance at startup.** The old PT path scheduled 640 samples per texel over 2,097,123 texels
  in b30. The GPU reported about two seconds for the cold solve. The main bake kernel used 1.98–2.06 ms
  per timed beach frame while active. Replacing only that kernel with an empty dispatch preserved
  raw diffuse, raw specular and displayed RGB at four poses. In `80e8e4f85` normal PT prepares the
  emissive materials, fixture rows and per-triangle proposals independently. At the default b30
  allocation size the two irradiance/scratch buffers and texel index list total 504 MiB. This
  figure is calculated from buffer sizes. It excludes the lighting tables PT still uses.
  With the production refactor, the GPU span in replay frames 211–327 went from 21.953 to
  19.403 ms. The previous renderer spent 2.081 ms on the bake kernel there. In frames 570–686
  the previous bake had finished and the span changed from 22.083 to 22.026 ms. Each interval
  supplies 30 timestamped frames.
* **NVIDIA reconstruction.** Splitting the GPU timestamp around NGX showed 3.84 ms inside NGX with
  Quality input, and 7.55 ms with native 4K input. Commit `921e1e4a0` writes the encoded result
  straight to compatible scene targets, eliminating a 63.3 MiB intermediate image at 4K. Paired
  handoff timings were 4.081 to 4.018 ms at Quality and 7.900 to 7.837 ms at native. Ten moving
  native beach and hall frames with matched history had identical RGB and half-float RGBA in
  both directions of an A/B/B/A replay.
* **Candidate evaluation.** The shader computed a candidate's selection probability by searching up
  to 32 nearby light IDs even when its contribution was zero. In `dd9bb97b2` it performs that search
  after rejecting a zero contribution. The native beach trace took 27.55 ms before and 24.99 ms
  after in the paired replay. Three matched native poses had identical raw diffuse, raw specular
  and displayed output.

### Which light produced the floor outliers

A diagnostic split the raw glossy value by light source and scattering lobe. It traced 128 paths
per pixel with one bounce at the actual 2560×1440 lighting resolution. More than 96% of the mean
glossy light in each of two south-gate floor crops came from direct light evaluated at the second
surface hit. The distant strip's extreme samples were traced to static analytic fixtures. The CPU
enumerated suns followed by fixtures, while the shader used a fixture-only array. With a sun
present, static sampling could pick the wrong fixture's row and use the wrong probability for its power.

Commit `7d43c2923` indexes the sampling table with the GPU fixture row. Repeating the diagnostic
with identical seeds and shader binary, the distant crop's estimated single-path variance fell
from 187.38 to 4.29 and its mean glossy value went from 0.1542 to 0.1473. The near crop's variance
went from 0.222 to 0.184. These are two finite-sample measurements of a heavy-tailed estimator.
After the fix, the secondary surface's area-light term accounted for 99.6% of the distant crop's
measured variance and 85.5% of the near crop's. Reserving one of eight candidates for analytic
fixtures at secondary object hits measured 4.30 and 0.184. That experiment stayed out of play.

### Live 4K throughput with independent PT sources

The packaged Linux x86-64 game at `b843dd53f` ran on the RTX 4090 with production source
preparation, automatic 1/2/3 paths per lighting pixel, one bounce, DLSS Ray Reconstruction and
frame generation off. The beach firefight and south-gate traverse each cover 960 consecutive
frames with the simulation advancing by 1/120 second per frame. The original comparison is
`31dfd00a2`, run with the same input sizes, script and reporting windows. These are offscreen
whole-frame times. Each build supplied one live run per resolution.

| Input → 4K output | Scene | Previous p90, ms | New p50, ms | New p90, ms | New p99, ms | New game-thread p90, ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 2560×1440 Quality | Beach | 25.88 | 20.12 | 25.01 | 36.19 | 4.10 |
| 2560×1440 Quality | Hall | 21.77 | 21.38 | 22.87 | 25.63 | 2.48 |
| 3840×2160 native | Beach | 52.38 | 40.52 | 50.69 | 61.13 | 3.88 |
| 3840×2160 native | Hall | 49.94 | 45.62 | 48.34 | 50.65 | 3.00 |

All 3,840 measured frames exceeded 8.33 ms. The Quality hall p90 and Quality beach p99 increased
in this run. In a separate real-time cold start, the guest paused the local simulation
while the renderer prepared sources. The loading screen released after 0.4 s at simulation tick 2,
the game produced a 4K frame and the designated irradiance-cache directory contained zero files.
This interval starts after map loading when the game first asks the renderer to hold the screen.

Against the pre-split renderer with the corrected fixtures, three matched b30 PT poses had
identical displayed RGB. The hybrid pose and explicit bake-coverage image also matched.
On Keyes, two native 4K poses matched and frame 488 differed by a mean 0.537 on the 0–255
RGB scale. Repeating the moving frame with matched history gave byte-identical output.
Holding the pose for 32 further plays also gave identical output across the two builds.
The original executable's own repeat differed by 0.280 in that held comparison. With RR off,
the composed 128-spp held reference matched byte-for-byte. The moving 16-spp comparison had
mean absolute error 0.0205/255 and p99 of 1/255.

### Cost of lighting a reflected structure surface

Two diagnostic shaders isolated static next-event sampling on a secondary BSP hit. Both used
the production estimator at the first hit, and the same separately seeded stream for the sun,
live lights and terminal sky at an eligible second hit. The control kept the eight static-light
candidates and the selected light's visibility test. The other shader omitted that complete term.
Each of the four pairs ran the same recorded beach and hall windows, with the ordering reversed
between runs. Input was 2560×1440 for both rasterization and PT, with 3840×2160 RR output.

| Scene | Control PT, ms | PT with term omitted, ms | Paired PT difference, ms | Whole GPU difference, ms |
| --- | ---: | ---: | ---: | ---: |
| Beach | 11.307 | 9.727 | 1.581 (1.565–1.592) | 1.518 |
| Hall | 14.946 | 9.454 | 5.492 (5.448–5.527) | 5.628 |

Removing the term also removes its illumination. The measured difference bounds the opportunity
for a replacement that still needs to produce that light, with possible changes in occupancy
and traversal coherence. Separate untimed counters found 7.03 million eligible secondary hits
from 7.24 million paths at the distant floor pose and 7.01 million from 7.18 million at the near
pose. That is about 56 million static candidate draws at either pose. Counting at most the first
eligible hit per pixel yielded about 3.66 million visits per pose to about 21,100 combinations
of BSP triangle and outgoing direction, grouped into 64 direction bins. More than 99.9% of
visits used a key observed in the preceding frame.

This makes it possible to test a proposal shared by nearby reflected hits. Store the IDs of
emitters that contributed light under that triangle and direction. A receiver can sample those
IDs mixed with the existing distribution, sample a fresh position on the emitter and evaluate
its own material, probability and current shadow. Camera moves and dynamic blockers still
change the result. The recurrence count establishes opportunities for lookup. A moving-image
comparison against the high-sample reference must establish whether the receivers agree on which
emitters matter.

### Sharing emitter proposals at a reflected structure hit

Commits `4e249afe9` and `65599b674` implement the triangle/direction proposal described above.
They preserve a full-support distribution and test visibility on every selected light. An analytic
four-emitter check exercises the actual shader with repeated emitter IDs, partly populated tables
and hash collisions. The Vulkan lifecycle test covers camera cuts, partial views, failed updates
and switching back to the original trace. The original sampler remains available in the same build.

On the RTX 4090, four interleaved runs at 2560×1440 PT input and 3840×2160 RR output measured the
same 117 frames in each scene. Values in the GPU columns are the means across all frames and runs.
The PT column includes the table clear and uses 30 GPU timestamp samples in the hall per run.

| Secondary structure sampler | Beach GPU, ms | Hall GPU, ms | Hall PT, ms |
| --- | ---: | ---: | ---: |
| Original, eight candidates | 19.23 | 26.47 | 19.06 |
| Original proposals, four candidates | 18.84 | 23.59 | 16.34 |
| Four, also record a table | 18.89 | 23.76 | 16.58 |
| Four, guide draws with the previous table | 19.10 | 23.64 | 16.32 |

Most of the hall time saved comes from evaluating four fewer candidates per eligible hit. Guidance
spends some of that saving on a better choice of emitters. At the near and distant cyan strips,
80.9% and 83.5% of eligible hits found valid history. About 40% of all their draws used it.
The clear took 0.005 ms. Ray Reconstruction took about 4.0 ms at this input size.

Twelve camera-matched native 4K references used 512 paths per pixel, one bounce and no reconstruction.
The table compares the moving 4K outputs to those common references. Errors use display-linear
luminance. Temporal error measures the difference between the playable frame change and the
reference change over two adjacent frame pairs.

| Sampler | Distant floor absolute / temporal | Near floor absolute / temporal |
| --- | ---: | ---: |
| Original eight | 0.03455 / 0.05490 | 0.01861 / 0.02341 |
| Original four | 0.03508 / 0.05575 | 0.01875 / 0.02341 |
| Guided four | 0.03478 / 0.05542 | 0.01864 / 0.02341 |

The four-candidate controls produced identical pictures. On the turn toward daylight, guided four
reduced overview absolute error by 2.7% relative to eight. Rifle absolute error moved by less than
0.5%. The floor differences are small and depend on the crop. Resampling 32×32 spatial blocks gives
intervals spanning zero for the difference in floor error between guided four and the original eight.
These are four moments from one level, and the held references retain sampling noise.

One separate change reduces the cost of drawing from the triangle's 32 nearby lights. Their cumulative
probabilities are monotonic and end at 65,535. Five binary-search probes select the same interval
as the linear scan, including across zero-weight entries. An exhaustive GPU test covered 5,963,776
draws on lists with repeated thresholds and checked both the selected emitter and its probability.
On the 4090, three camera-matched Quality-input poses had byte-identical raw diffuse, raw specular
and reconstructed 4K RGB. Two opposite-order pairs with the eight-candidate tracer lowered PT time
from 11.27 to 10.41 ms on the beach and 14.94 to 14.25 ms in the hall. These figures belong to that
paired test; the independent guidance timings above use their own control. The hybrid shaders
continue to use the original lookup.

With four guided candidates, the five-probe lookup reduced PT from 11.09 to 10.47 ms on the
beach and 12.59 to 12.06 ms in the hall at Quality. The arithmetic change selected the same
intervals. The order of concurrent votes for the next guidance table can vary between plays.

Absolute timings also depend on transient frames. In the original Quality comparison, source
frames 615–624 averaged 58.2 ms on the GPU with eight candidates. They averaged 25.2 ms when
that comparison was repeated separately. The surrounding intervals agreed within 0.2 ms.
In a separate four-way control, the previous and current binaries using either an embedded or
externally loaded copy of the identical eight-candidate shader all measured 14.89–14.91 ms
for the hall PT block. Draws and registered lights matched. The cause of the earlier spike
was unresolved. Gains from the two paired experiments cannot be added across runs.

At native 4K, the original and guided samplers averaged 47.16 and 41.06 ms over hall frames
633–749. The beach figures were 43.72 and 37.85 ms over frames 274–390. A burst in the original
sampler around frames 282–292 dominated the beach comparison. In frames 314–390 they took
37.90 and 37.50 ms, and in 391–430 they took 37.68 and 40.28 ms. The near-floor temporal error
was 0.02333 with either native sampler. The distant error was 0.04790 with eight and 0.04831
with guided four. The high-sample comparisons and a second experiment assigning exactly half
the candidates to each proposal did not establish a further image-quality gain from that allocation.

Restricting the proposal table to specular continuations kept the four-candidate budget for diffuse
hits. The native hall-turn temporal error increased 2.7% and the 99th percentile of positive error
increased 6.6% versus guiding both lobes. The late beach segment gained 2.33 ms in the first pair
and lost 1.68 ms when the order reversed. The preview uses guidance for both diffuse and glossy
continuations. It enables guided four in its 4090 launcher; the ordinary engine default remains
eight with guidance off.

The matched pictures also expose a material difference worth isolating. On the near-strip crop
at canonical frame 686, rays from the recorded camera intersected the retail BSP's
`levels/b30/shaders/metal plate floor` on 6,935 of 6,966 sampled pixel centers. At the distant
crop it was 4,427 of 4,611. These counts use static geometry. The values 0.15 roughness and
0.55 reflectance for that material come from `port/assets/rt/materials.toml`. The retail tag
has a bumped reflection cube and colored endpoints. The hybrid conductor path in
`lt2_reflect_pixel.glsl` tints its normal reflectance and keeps the per-texel reflection mask.
In `lt2_pt.comp`, an explicit reflectance override replaces the sampled RGB with a constant
and the grazing endpoint with white. The RR specular-albedo guide makes the same replacement.
This supplies a specific comparison to run for the broad glossy appearance of the PT floor.
A held PT image shares those material choices. The bright pillar faces belong to other
materials, and the dark central door has the independent lighting differences measured above.

### Live frame times for the guided 4090 preview

The packaged Linux executables for `b843dd53f` and `e66b79ecb` ran the same Silent
Cartographer beach firefight and south-gate hall route on the RTX 4090. Each window covers
960 real frames. The simulation advances by 1/120 second each frame so both builds cover
the same action even when rendering takes longer. The game ran offscreen with frame
generation and dynamic resolution off. Both input sizes produced a 3840×2160 output.
The current preview uses four guided secondary light candidates and the five-probe lookup.

| Input | Scene | Previous PT median, ms | Current PT median, ms | Current PT p90, ms | FPS at current median |
| --- | --- | ---: | ---: | ---: | ---: |
| 2560×1440 | Beach | 19.82 | 19.31 | 23.76 | 51.8 |
| 2560×1440 | Hall | 20.10 | 18.55 | 20.04 | 53.9 |
| 3840×2160 | Beach | 40.65 | 38.97 | 49.15 | 25.7 |
| 3840×2160 | Hall | 45.69 | 39.50 | 41.40 | 25.3 |

All 3,840 current PT frames took longer than 8.33 ms. The native hall median fell by
6.20 ms. Its GPU median was 39.46 ms and the game thread median was 2.29 ms. The live
numbers cover the whole preview update. The replay experiments above isolate the cost
of changing the number of candidates, guiding the sample and accelerating the lookup.

The current package also ran its hybrid renderer with full lighting density on both grids.
Each run loaded its static irradiance cache before the firefight. A dedicated native rerun
replaced a pass that shared the GPU with a Keyes capture.

| Hybrid input | Scene | Median, ms | p90, ms | Frames within 8.33 ms |
| --- | --- | ---: | ---: | ---: |
| 2560×1440 | Beach | 10.35 | 12.45 | 2/960 |
| 2560×1440 | Hall | 8.13 | 9.45 | 735/960 |
| 3840×2160 | Beach | 19.04 | 23.22 | 0/960 |
| 3840×2160 | Hall | 14.32 | 15.87 | 0/960 |

The hybrid renderer reuses the static lighting solution across frames. The PT preview
samples sources at reflected surfaces and runs Ray Reconstruction. At native 4K the
two modes differed by 19.93 ms on the beach and 25.18 ms in the hall at their medians.

### The south-gate floor's authored reflection mask

The retail b30 environment tag `levels/b30/shaders/metal plate floor` takes its reflection
pattern from the base bitmap's alpha. The 256×256 DXT3 top mip has 11 alpha values, from
68 to 255 with a median of 204. Its fallback detail and micro-detail textures are opaque,
as are all palette entries used by its bump map. The resulting mean linear coverage over
the top mip is 0.628. The environment shader filters its texture samples before converting
the coverage to linear light.

Commit `a8e62a8cd` applies this coverage at both ends of the Fresnel curve on curated
environment metals. For the floor, head-on reflectance at unfiltered alpha values of
68, 204 and 255 is now 0.030, 0.337 and 0.550. Previously all three used 0.550.
Camera shading, reflected-hit shading and Ray Reconstruction use the same material rule.
The rule uses the existing hybrid conductor threshold of 0.2. Sixteen environment tags
in the shipped table meet that threshold. This comparison isolates the change to coverage
across those materials, including other metal surfaces visible in the hall. The floor
retains its 0.15 roughness and the same light sources.

The packaged before (`e66b79ecb`) and after executables replayed the same 221 consecutive
source frames (610–830) on the RTX 4090. Play used native 3840×2160, one bounce, the
adaptive sample count, four guided candidates, Ray Reconstruction and frame generation off.
The held references use 32 plays of 16 samples per pixel at the recorded pose, without
reconstruction. Frame 686 faces the cyan strips. Frame 830 looks through the doorway.

At frame 830 the center of the reflected opening covers x=47–53%, y=65–90% of the frame.
Two comparison bands at the same height cover x=38–44% and x=56–62%. These regions were
selected from the baseline before reading the candidate. The table gives mean display-linear
luminance on a scale of 0 to 1.

| Doorway floor at native 4K | Center | Adjacent bands | Difference |
| --- | ---: | ---: | ---: |
| Before, 512 spp | 0.0668 | 0.0299 | 0.0369 |
| After, 512 spp | 0.0558 | 0.0229 | 0.0329 |
| Before, playable | 0.0696 | 0.0300 | 0.0396 |
| After, playable | 0.0564 | 0.0228 | 0.0336 |

The central plates show their etched pattern through the reflection. The broad daylight
reflection remains weak in both the moving and held path-traced views. The mask reduced
the held center by 16.5% and the center-minus-adjacent difference by 10.8%.

In the retail game, the floor's reflection lookup is a 64×64 RGB565 cubemap named
`levels/b30/bitmaps/cube map forerunner interiors`. The sky the player sees through the
doorway comes from `sky/clear afternoon/clear afternoon`. Its model includes the ring
and distant water as separate regions. `source/render/render_sky.c` draws it relative
to the camera. A reflection of that same sky through the doorway is a target for the
new renderer. The original floor tag supplies a prepainted interior reflection.

In the cyan-strip crops, each moving frame was compared to the held reference for its
own material. At the near strip (frames 685–687), mean held luminance fell from 0.0754
to 0.0443. At the distant strip (625–627) it fell from 0.0926 to 0.0428. Both strips
look considerably fainter. Mean absolute error in the change between adjacent frames
went from 0.0155 to 0.0048 near and from 0.0353 to 0.0110 far. Dividing those errors
by their respective mean held luminances gives 0.206 to 0.109 near and 0.381 to 0.258
far. These two short crops include the effects of the material response, the renderer's
adaptive sample counts and reconstruction at the new reflectance.

The packaged game also ran the same live 960-frame windows at native 4K. The hall median
went from 39.50 to 33.26 ms and p90 from 41.40 to 34.42 ms. The beach median stayed near
38.95 ms, while its p99 went from 60.11 to 102.98 ms in this single run per build.
The adaptive sampler can assign fewer paths to a weakly reflecting texel. These timestamps
cover the whole frame and do not isolate that mechanism. None of the 1,920 measured
frames of the masked build met the 8.33 ms target.

### What the floor sees through the doorway

The b30 sky model has an 86-triangle textured ring. Five of the ten retail campaign
maps explicitly reference sky models with a `20.ring` region: a30, a50, b30, d20 and
d40. Each map's sky tags select its art. The ring is drawn in the sky pass. Level
collision geometry and the acceleration structure for world rays omit that backdrop.

At the fixed outward pose, the 4090 traced 512 glossy directions per floor pixel with
the masked build's normals, roughness, Fresnel response and transmission. All 124,200
pixels of the central band above belong to the floor tag. Of their valid directions,
71.1% escaped the world. Those misses accounted for 76.1% of the sampled continuation
weight, compared with 5.2% in the left band and 3.8% in the right. On those same central
miss directions, mean incident luminance was 0.0682 from the analytic sky tag and
0.2878 from the drawn sky capture, weighted by the floor's response.

A temporary shader changed the first glossy ray's miss response to sample the sky image
along that ray. It retained the tagged sky for diffuse transport, later bounces and
the analytic sun cone. None of the measured misses fell within the protected sun cone.
Both builds used the same mask and rendered the same held 512-spp frame. Center-floor
display-linear luminance (sRGB decoded) rose from 0.0580 to 0.1180, with the average
of the side bands rising from 0.0232 to 0.0266. The broad daylight reflection reappeared.
Projecting the sampled sky back into the camera reproduced the ring and cloud band,
with luminance correlations of 0.893 and 0.909 to the corresponding visible regions.

This sky experiment is separate from the mask preview. Approximately half the captured
sky map was black at this pose and the forward-rendered water in the visible doorway
is absent from the captured backdrop. A general environment response needs to handle
undrawn directions while preserving legitimately dark sky art.

### Camera fog in 343 Guilty Spark

The source-lit path now reads the same atmospheric, planar and screen fog as the classic camera.
The retail c10 swamp specifies atmospheric fog from the camera to 22 world units. The facility
uses 40 units and 0.85 maximum density. The renderer integrates these along the view ray,
including light from the helmet lamp, using the existing volumetric grid. Secondary and shadow
rays retain their previous treatment. This path needs no hybrid irradiance bake.

Simply enabling the hybrid fog in PT turned the rifle lavender. The painted fog screen already
has positive opacity at zero distance. Assigning that opacity to the nearest volume cell let
the flashlight illuminate an entire overlay at the eye. Commit `08ec57ac1` composites the
authored near opacity separately and lights the increase in opacity over finite distance.
Local scattering albedo is bounded. The lamp still lights both the terrain and the air.

We matched 240 consecutive swamp cameras across Classic, the old hybrid, and PT before and
after, with an additional matched facility pose. All four films were rendered on the RTX 4090.
These are mean Rec. 709 luma values of display-encoded RGB (0–1) in fixed patches at tick 1500.

| Swamp clearing | Classic | Previous PT | Corrected PT | Corrected PT, live native RR |
| --- | ---: | ---: | ---: | ---: |
| Distant canopy | 0.210 | 0.083 | 0.204 | 0.205 |
| Rifle | 0.063 | 0.025 | 0.074 | 0.073 |

The live RR run and the 128-sample held reference corroborate the local resolve. The near
slope remains brighter than Classic (0.136 versus 0.086), as does the facility floor
(0.298 versus 0.113 with the local resolve). Moving the facility camera through fog leaves
that floor discrepancy visible. The fog grid itself cost 0.084 ms on the swamp route and
0.063 ms at the facility. In two live swamp blocks on this fog revision, native 4K-to-4K
NVIDIA Ray Reconstruction used 7.83–7.94 ms alongside 51.53–51.56 ms of path tracing.
Total timed GPU work was 64.60–64.92 ms. Frame generation was off.

### Where the 8.33 ms goes at native 4K

We traced the b30 campaign route through the D3D8 guest, the host stream, the Vulkan passes
and the lighting shader. These controls use a 3840×2160 raster grid and lighting grid, the
guided four-candidate secondary sampler, the local resolve and zero generated frames. The
figures below are mean GPU spans over 30 timestamped frames per replay window. The direct-only
shader shades the primary hit. The empty shader writes black into the same native lighting
buffers. Both are diagnostic controls.

| Replay GPU span | Beach | South gate hall |
| --- | ---: | ---: |
| Full source lighting | 31.22 ms | 25.40 ms |
| Primary direct lighting only | 12.90 ms | 11.91 ms |
| Empty lighting shader | 6.65 ms | 6.12 ms |

The game emitted about 390 guest draws per beach frame and 68 per hall frame. Vulkan counted
659 and 136 draws respectively. The host walks the recorded world draws for material and
visibility prepasses, then plays the remaining forward passes, including the sky, decals,
depth/stencil masks and transparencies. It drops the covered opaque lighting passes. There
was one full-path dispatch per frame. The verified hardware path used Vulkan ray queries,
fast-trace geometry and opacity micromaps.

Target selections were common in the guest stream. Of 392 selections per beach frame and
69 per hall frame, 387 and 66 repeated the preceding target payload. Removing the repeats
in a replay copy left actual draw counts identical. Mean per-frame GPU time went from
30.66 to 30.28 ms on the beach and from 25.59 to 25.66 ms in the hall. Live game-thread
and render-thread work at p90 were 4.22 and 4.12 ms on the beach in the adaptive run.
Those timers overlap GPU work. Gaps between GPU submissions averaged 0.006 ms in the
empty-shader control.

In the empty-shader beach block the local denoiser took 1.53 ms, material capture 1.07 ms,
object glow measurement 0.68 ms and visibility 0.42 ms. Commit `b5f8181cd` loads a
12×12 tile of guides and lighting for each 8×8 workgroup. It preserves the 20-neighbor
spatial filter. In the full-path control the denoiser went from 1.81 to 1.31 ms on the
beach and from 2.51 to 1.55 ms in the hall. All RGB bytes of four 4K comparison frames
matched both the original and a repeat of the original.

### Reusing a path result across native pixels

The optional `HALO_PT_NATIVE_GROUP=16` mode selects one fresh sample in a rotating 4×4
group on compatible static surfaces and traces exceptions separately. Compatibility includes
triangle, material, normal, depth plane and specular parameters. Movers, the first-person
weapon and sharp specular surfaces retain independent lighting. The classifier builds a
compact queue for Vulkan indirect dispatch. Each native pixel still has its own material
and the selected light is from the current frame.

On the initial live build this reduced median frame times from 32.55 to 22.30 ms on the
beach and from 26.14 to 13.39 ms in the hall. The near cyan strip then broke into bright
square patches during the camera turn. Compared with full-rate sampling, error against the
camera-matched 512-spp near-strip reference rose 54.9%, and error in frame-to-frame change
rose 61.5%. At the distant strip the increases were 38.1% and 38.4%. Beach sand error
rose 202% against the 256-spp reference. The rifle retained essentially identical error
and still showed grain against its reference. Full sampling remains the preview default.

The combined Linux x86-64 preview at `b5f8181cd` ran its native launcher on the RTX 4090
with that fog fix and the tiled resolve. These are whole-frame times in the live game.
Each row covers 960 frames with a fixed 1/120 s simulation step, uncapped presentation,
native 3840×2160 at every stage, and zero generated frames. The beach window covers
scripted combat at 37–45 simulation seconds. The hall window covers a traversal and turn
at 47–55 seconds. FPS is the reciprocal of the median frame time.

| Silent Cartographer, packaged game | Median | p90 | p99 | Median FPS |
| --- | ---: | ---: | ---: | ---: |
| Beach, full sampling | 33.12 ms | 51.22 ms | 76.22 ms | 30.2 |
| Beach, experimental 4×4 sharing | 22.98 ms | 35.76 ms | 48.88 ms | 43.5 |
| Hall, full sampling | 26.12 ms | 27.60 ms | 30.46 ms | 38.3 |
| Hall, experimental 4×4 sharing | 13.56 ms | 15.94 ms | 31.12 ms | 73.8 |

None of the 3,840 frames met 8.33 ms. The preview ZIP's `./play-pt-native-4090.sh`
selects the measured full-rate local resolve. `HALO_PT_NATIVE_GROUP=16 ./play-pt-native-4090.sh`
selects the experimental mode for comparison. Neither run uses DLSS.

The full-rate game also logged 18 graphics pipelines missed during map preparation. Fourteen
were model draws with sampled world occlusion and two dynamic lights. Seventeen misses
occurred by simulation tick 1110. The last followed the camera cut. In the beach window
the GPU p90 was 51.19 ms alongside 51.22 ms whole-frame and 4.00 ms of render-thread work.
There was no logged synchronous pipeline compilation over 10 ms. The pipeline misses are a
separate cold-start concern tracked in [#1827](https://github.com/OpenH1/goath1/issues/1827).

Two replay variants changed reconstruction so each neighboring ray sample counted only once.
With 20 distinct donors, near-strip errors were still 20.8% higher for luminance and 17.0%
higher for motion than full sampling. Distant-strip errors were 21.4% and 18.9% higher.
The sand error increase fell from 202% to 15.3%. This gather added 0.43 ms on the beach and
0.35 ms in the hall over the original queue resolve. Both reconstruction variants stayed
out of the packaged game.

For a throughput bound we also forced one fresh path per 16 or 64 pixels, ignoring native
geometry and material boundaries. At 1/16 the GPU spans were 10.15 ms on the beach and
8.92 ms in the hall. At 1/64 they were 8.24 and 8.35 ms. These controls sacrifice correct
illumination at edges, in reflections and on moving objects. Even this extreme reduction in
ray density would leave essentially the entire 120 Hz frame occupied.

### Cost of lighting the hit

We ran the full-sampling package's replay with one shader change at a time. The table gives
the tracing kernel alone in milliseconds, across the same b30 windows (frames 320–436
and 679–795, 30 GPU timestamp samples each). An unmodified control repeated at the end.
These controls change the light reaching the camera. Their differences overlap.

| Trace shader | Beach | Hall |
| --- | ---: | ---: |
| Full trace, repeated control | 24.57 | 19.11 |
| Make all shadow rays visible, retain closest-hit rays and light choices | 14.70 | 16.01 |
| Remove static finite-emitter selection and its shadow, retain sun and dynamic lights | 13.35 | 6.51 |
| At the real secondary hit use a constant environment modulated by its albedo and normal | 11.56 | 11.20 |
| Estimate primary direct light once while retaining each pixel's full continuation count | 22.92 | 17.36 |

In the hall, eliminating static finite-emitter evaluation and its selected shadow saved
12.60 ms. Eliminating every shadow query while keeping light selection saved 3.10 ms.
The expensive part includes drawing light candidates, evaluating the material response,
and computing their probabilities at millions of primary and secondary hits. Faster
triangle traversal alone cannot recover that time. A secondary radiance cache alone
also leaves substantial primary work. A concrete lighting change to test is to carry
the selected emitter **point and sampling weight** across compatible shading points,
then evaluate direction, reflectance and visibility at the receiving point. The earlier
2×2 experiment copied emitter IDs and repeated the candidate computation in the trace.
For indirect light, the ground-truth check is the same moving floor strip, rifle and
combat route alongside the held references.

A final experiment allowed compatible samples from the same moving instance and triangle,
and filtered with up to 20 distinct donors. It used the same pre-fog build and native settings
as the initial full-rate control. The live beach went from 32.55 to 11.40 ms median (14.10 ms
p90), and the hall from 26.14 to 11.14 ms (14.12 ms p90). All 1,920 candidate frames exceeded
8.33 ms. At the same time, mean reference error rose 40% on the rifle and 34% at the near
reflection. On 11,722 strong silhouette-edge pixels the rifle's luminance error rose 18%.
This variant stayed out of the preview.

### The foreground floor in the c10 facility

At tick 1915, after the swamp route, the camera faces the ramp into the facility. The PT
floor was visibly washed out. Both the ambient medium and the helmet lamp were present.
With fixed exposure and the same camera, removing the medium changed the near-floor mean
from 0.0767 to 0.0773. Removing the flashlight gave 0.0765. Removing glossy lighting gave
0.0635. The larger discrepancy persisted in the diffuse light.

The BSP lists shader radiosity power and emission color for its fixtures. The running game
converted that exitance to radiance by dividing by π. The remaster code
then compared each matched source to a glow measured from the texture that depicts the
fixture. The comparison included an artist-assigned gain, 75 for several of these materials.
In the source-lit PT view, the brighter measured glow could replace the authored lamp.
In this BSP, measured glows totaling 1,243 in luminance times area displaced 1,408 source
triangles totaling 439. The runtime log calls those entries file lamps. This capture used
the game shader tags. The optional per-BSP fit to the retail lightmaps was disabled.

The initial experiment, `e8df1063b`, retained every matched source's authored power for illuminating the world.
Unmatched emissive geometry still participates. The renderer rebuilds the light list when
switching between hybrid and source-lit modes. Rays still evaluate the same geometry and
materials, and the fixtures still have their visible glow.

| Fixed c10 crop, mean display-linear luma | Classic | PT before | PT after |
| --- | ---: | ---: | ---: |
| Near floor | 0.0124 | 0.0767 | 0.0217 |
| Corridor wall | 0.0189 | 0.0320 | 0.0210 |
| Recess above the ramp | 0.0313 | 0.0725 | 0.0528 |

The floor region covers native pixels x = 1536–2188 and y = 1620–1792.
Its 192-path held value fell from 0.0877 to 0.0254. A CPU intersection
of 135 evenly spaced rays in the larger foreground crop hit the retail `metal flat generic`
material throughout. Its base map, bump map and interior cubemap are shared with b30.
The fixed swamp canopy, rifle and slope changed by less than 0.00002 in mean linear luma.

The cross-map check caught an unwanted side effect. At 256 spp in b30 the near cyan
reflection fell from 0.0445 to 0.0157 and the distant strip from 0.0433 to 0.0157.
The doorway crop fell from 0.0747 to 0.0211. Commit `07a515a07` therefore makes the
choice part of the fixture material. The 17 measured c10 facility lamp materials with
glow gains above one opt into `pt_use_tag_power`. This includes the orange fixture
shared with b40. Each marked material uses the original power wherever the same lamp
geometry has a matching source. Other materials keep their current lighting.

A separate live c10 run used the pre-existing per-BSP emitter fit to the retail lightmaps.
On the broad experimental build with native 4K Ray Reconstruction, it reduced the floor
from 0.0271 to 0.0245 and the recess from 0.0636 to 0.0563. Classic measured 0.0124
and 0.0313 respectively. The fit also emitted from both sides of its 2,050 triangles.
The preview retains the original tag sources.

The packaged preview at `07a515a07` reproduced the correction in live play on the
RTX 4090 with NVIDIA Ray Reconstruction at 3840×2160 input and output, frame
generation off. At the same facility camera the near-floor mean fell from 0.09345
to 0.02713, against 0.01238 in Classic. The corridor wall fell from 0.03874
to 0.02333 (Classic 0.01887) and the recess from 0.09152 to 0.06357 (Classic
0.03134). The floor and recess are still roughly twice as bright as the original.
The before/after pan replays the same 90 native camera frames in both builds.
At 256 spp the b30 rifle, distant reflection, near reflection and doorway recovered
their pre-experiment mean luminances of 0.00884, 0.04333, 0.04449 and 0.07475.
The live and held scores are in `build/lt2-iterations/012/scoped-check/results/`.

### The two dark panels beside the c10 facility doorway

The green-gray trapezoids at the back of the facility are two layers of
nonbreakable `c10_glass floor dark` over opaque `metal panels generator`.
In the captured camera rays, the glass starts about 22 world units from the
eye and the backing is about 24 units away. The nearby `c10light 300white`
source is present and faces into the room behind the glass. On the exposed
backing the 4090 rendered *more* light in PT than in Classic.

The following values are mean display-linear luminance of the left and right
glass patches. Each draw omission uses the same frame and renderer as its
control. Source PT here uses a held 4K frame with one bounce and 128 samples.

| Camera-visible surface | Classic left | Classic right | Source PT left | Source PT right |
| --- | ---: | ---: | ---: | ---: |
| All glass draws | 0.02870 | 0.01831 | 0.00659 | 0.00709 |
| Both glass reflection draws omitted | 0.00541 | 0.00544 | 0.00659 | 0.00709 |
| Both layers of glass entirely omitted | 0.01410 | 0.01406 | 0.02071 | 0.02288 |

Disabling each reflection draw separately also dimmed the Classic frame.
Increasing the PT path limit to five bounces gave 0.00661 and 0.00710.
The glass shader still applied its tint and diffuse texture in PT, but sampled
zero for the reflection. Its Vulkan pass previously cleared a window-sized
texture to black whenever the hybrid reflection pass had supplied no result
for the current view. Source PT skips that hybrid pass.

Commit `4e8486a91` binds one constant texel in that case. Its unit RGB and
alpha of 2 use the existing glass shader's cubemap multiplier. This restores
the material's authored reflection color and angular response. A completed
traced result, including a black reflection, still supplies its own radiance.
The capture, individual draw omissions, and source geometry measurements are
under `build/lt2-iterations/013/`.

The packaged build reproduced the glass at native 4K with Ray Reconstruction.
Left and right measured 0.03155 and 0.02140, compared with 0.00653 and 0.00702
before the fix. Both builds replayed the same 90 camera frames for the pan.
The hybrid renderer still traced its own glass and reproduced the old hybrid
frame exactly across all 3840×2160 pixels. At 256 spp the b30 rifle, both cyan
reflection crops, and the doorway retained their prior mean luminances.

### Sharing primary emitter points on the moving beach and south gate

Experiment `a76959efb` on `rt/primary-emitter-points` built one fresh light reservoir per 2×2
native pixels. A receiver could draw from its cell, a neighboring cell and two reprojected cells
from the preceding frame. Each receiver evaluated its own diffuse and glossy response and traced
its own visibility ray. Secondary lighting used the same four-candidate guided sampler in both runs.
The 4090 rendered 3840×2160 throughout with the local temporal filter, one bounce, automatic
1/2/3 paths, fixed exposure and frame generation off.

The same executable ran the scripted b30 combat and hall route with the experiment on and off.
These numbers cover 960 consecutive rendered frames per scene and setting. Mean FPS is total
frames divided by elapsed frame time.

| Scene | Sampler | Median frame | p90 frame | Mean FPS |
| --- | --- | ---: | ---: | ---: |
| Beach | Preview | 33.30 ms | 43.71 ms | 28.05 |
| Beach | Shared points | 34.66 ms | 43.67 ms | 27.53 |
| Hall | Preview | 26.30 ms | 27.77 ms | 38.39 |
| Hall | Shared points | 26.31 ms | 30.73 ms | 37.27 |

Every measured frame exceeded 8.33 ms. Independent CPU execution of the GLSL on a four-light
fixture put its estimated RGB integral within 2.19 standard errors of numerical quadrature,
including receivers with only backfacing donors. The in-game tests measure the estimator's
variance under a real frame budget.

Across 210 timestamped frames per scene, the main tracing kernel fell from 28.12 to 27.56 ms
on the beach and from 20.33 to 20.10 ms in the hall. Preparing the reservoirs cost 0.91 and
0.70 ms respectively.

For the image comparison we captured 48 consecutive rifle frames and 148 consecutive hall frames
with both samplers. Three poses per crop have separately accumulated 256-spp references for
the rifle and doorway and 512-spp references for the floor. The near reflection's mean absolute
display-linear luminance error increased 11.34% and its frame-to-frame error increased 8.18%.
On the distant strip the errors increased 3.06% and 2.50%. Rifle mean absolute error increased
0.41%. The playable preview keeps the previous primary sampler.

Selecting the brightest cyan pixels from the distant high-sample reference gave a mean cyan
intensity of 0.05362 in linear light. The preview reached 0.03684 and the experiment 0.03691.
The measure uses the lower of green and blue minus red. The full motion comparison is in
`build/lt2-iterations/014/quality/review/results/`.

### The actual emitter behind the cyan floor reflection

On the 4090, a diagnostic replay labeled each light when the CPU appended it to the sampler.
At the reflected surface the shader recorded which light its ordinary sampler selected, preserving
the same light position, visibility test and path weight. In two native 256-spp crops the sum of
the source classes reproduced the secondary finite-light control. The table reports the fraction
of that control contributed by each class.

| Source at the reflected hit | Distant floor | Near floor |
| --- | ---: | ---: |
| Transparent additive light cards | 93.92% | 98.62% |
| Of the total, cards using `light dim white` | 92.14% | 95.60% |
| Full triangles in the ordinary ray-traced BSP | 0.04% | 0.47% |
| Analytic fixtures | 6.03% | 0.90% |

The source name comes from the retail tag. The renderer measured blue-green emission on these
cards. Secondary finite lighting supplied 92.9% and 91.8% of the respective raw glossy means.
The cards also accounted for 98.6% and 96.6% of the measured secondary finite-light variance.
The measurement describes these two b30 camera positions. The class totals, material totals and
energy checks are in `build/lt2-iterations/014/follow-up/results/provenance/partition.json`.

Two held-frame omissions checked the visible signal independently. Removing direct finite-light
specular at the primary surface reduced the brightest tenth of the distant floor by 5.1% and the
near floor by 3.7%. Removing the primary glossy continuation reduced those pixels by 78.1% and
46.6%. Those percentages are changes in display-linear luminance after composition.

Halo draws these cards additively and registers their emitting triangles in the light table.
A later review found that both the playable path tracer and its reference still included the glow
instance bit in their physical ray masks. An opaque glow proxy could therefore block a path in
the build used for these measurements. Beta 1 excludes those proxies from physical intersections.
A perfect mirror ray separately gathers the submitted cards in front of the physical hit, applies
the glass transmission up to each card and continues to see the background. Rough surfaces still
sample the registered emitters.
