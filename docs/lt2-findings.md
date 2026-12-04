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
