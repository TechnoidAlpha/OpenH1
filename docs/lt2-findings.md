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

## Measured by the frame lane

8. **Pass times attribute a render pass to the owner current at its end** (#1717's ceiling test): the pre-pass and
   about 3 ms of light-pass work were counted under the wrong labels. Lane A fixes it for lt2's kernel times.
9. **The old upsampler's last fallback borrows light from another surface** (`lt/scale.frag` UP: "the nearest drawn"
   of any owner), which leaks light across edges at thin objects. lt2's upsample never does, and counts the pixels
   instead.
10. **DLSS's Auto render scale applied only under Ray Reconstruction** (`d3d8_device.c` render_scale_dlss_auto): with
    Super Resolution it drew native 4K. Fixed on rt2/lt2 for every DLSS upscale of the ray-traced view.
