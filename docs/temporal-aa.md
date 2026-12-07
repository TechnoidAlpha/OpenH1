# Temporal AA groundwork: motion and jitter

`display.temporal_aa` picks a temporal technique: `"off"` (the default; `"metalfx"` on a Mac, iPhone or iPad whose GPU has MetalFX's temporal scaler: Apple silicon, an A14 or later; an Intel Mac's GPU without it, or a device with the spatial scaler alone, stays off), `"fsr"`, `"dlss"` or `"metalfx"`. It works at
any render scale, the native one included. Milestone 1 (this) makes what every technique reads: each window's
per-pixel motion and a sub-pixel jitter. No SDK is drawn yet. With `"off"` nothing here runs: the frames, passes and
uploads are as before.

- **Jitter.** A Halton (2, 3) offset, in the target's pixels. Its sequence is AMD's length
  (`ffxFsr3GetJitterPhaseCount`): 8 times the display's pixels per the render's, squared (8 at the native scale, 17
  at 0.67), for each technique (`halo_motion_jitter_phases`). The front end moves the draws' pixels by it
  through their uniforms' viewport offset (`d3d8_device.c`), not the game's projection. It covers the 3D view only and
  is taken away before the tone map, so the HUD and menus are never jittered.
- **Texture LOD bias.** While the window's 3D view is upscaled, its draws into the screen's targets sample their
  textures' mip levels with the upscaler's bias added to the game's, so the render fetches the display's detail:
  FSR's and DLSS's log2(render / display) - 1 (AMD's, and NVIDIA's DLSS Programming Guide 310.6.0, 3.5, its epsilon
  0: -1 at the native scale and DLAA, -1.58 at 0.67, -2 at DLSS Performance), MetalFX's log2(render / display). Vulkan's samplers have it (`mipLodBias`), Metal's lookups (`texture_lod_bias`).
  Not the HUD, menus, shadow maps or mirrors; off, nothing changes (`d3d8_device.c`'s `draw_lod_bias`).
- **Motion.** The value is the previous position less the current one, as a fraction of the view (x right, y down),
  with the jitter left out. It is written to RGBA16F, the target's size; the backend's `motion.motion` is the
  technique's input.
  - Objects (rigid, skinned, the first-person weapon and arms): each draw that writes depth and blends nothing writes
    its motion as the second color attachment of the objects' pass. The vertex program runs a second time on the
    previous frame's registers (`xgpu_spirv.c`'s `motion`). Those are constants 192 to 383: the game's previous
    projection and each object's previous nodes (`motion_vectors.c`), else this frame's.
  - The level, the sky and everything else: a resolve pass reprojects the depth by the camera's change. It keeps an
    object's motion only where the object's depth is still the pixel's.
- **History.** The previous frame's data is render-only memory in `port/linux/game/motion_vectors.c`, never game state:
  - per window: the camera;
  - per object, by datum handle and kind: the nodes as drawn.

  A window has no history at a cut (more than 4 world units or about 60 degrees in a frame), on a new map, after a
  resize, or when it was not drawn the frame before. An object has none when it appears, respawns, is teleported (its
  root moves more than 4 world units) or changes its node count. With no history the motion is the camera's alone. A
  window with no history has zero motion and its reset flag set (`motion.reset`). Split screen keeps each window apart.
- **Not supported:** VR eyes, mirrors, feeds and MSAA.
- **Hook for masks:** transparent draws (particles, decals, glass, water) write no motion. The objects' pass and the
  resolve are where a reactive or transparency mask goes later.

`debug.motion_vectors` draws the motion over the view: grey when still, red to the right, green downward, full color
at 8 pixels a frame.

## Milestone 2: `"fsr"` (Vulkan)

AMD FidelityFX Super Resolution 3.1's upscaler, on Vulkan (Linux, Windows, Android). The setting is offered where the
renderer has it: Settings > Video > Frame Rate & Sync > Upscaler (`xgpu_backend_capabilities.temporal_upscale`).

- **Source.** `port/third_party/fidelityfx-fsr3`: the SDK's (v1.1.4) Vulkan GLSL entry points of the upscaler's passes
  and the GPU headers they include, unchanged, MIT. `tools/vulkan_fsr_shaders.py` compiles them with glslangValidator
  (as `tools/vulkan_post_shaders.py` does the post passes) into `xgpu_vulkan_fsr_shaders.c`, with each pass's bindings
  read back from its SPIR-V; `--check` verifies it. The game has no shader compiler. Options: no half floats, no
  subgroup operations, reversed depth, motion at the render resolution without the jitter; the accumulation built
  again with the SDK's sharpening option, and RCAS (`fsr1/ffx_fsr1.h`). An SDR and an HDR build of each pass (the same
  words but the accumulations').
- **Host side.** `port/linux/vulkan/xgpu_vulkan_fsr.c` is the SDK's `ffx_fsr3upscaler.cpp` (create, dispatch, the
  generated reactive mask) in C, on the core's command buffer between wide barriers. Each window (split screen's four)
  has its own history, made at its sizes. A window not at the target's top left corner is copied there first.
- **FSR 4.** Where AMD's own FSR 4 can run, it upscales in FSR 3.1's place (`port/linux/vulkan/xgpu_vulkan_fsr4.c`),
  through AMD's FidelityFX API (SDK 2.4.0, its headers ffx-vk-linux's copy). Its code is AMD's signed Vulkan DLLs,
  `amd_fidelityfx_loader_vk.dll` and `amd_fidelityfx_upscaler_vk.dll` (the SDK's `Kits/FidelityFX/signedbin`), which
  the Linux x86-64 and Windows releases carry and the repository does not: the folder `HALO_FSR4_DIR` names, else
  `fsr4` beside the executable, else the Linux release's `lib/openh1/fsr4`. On Windows the loader DLL is loaded from
  there; on Linux through ffx-vk-linux (`port/third_party/ffx-vk-linux`: a loader of Windows DLLs with no Wine, built
  beside the game as `libffx_vk_linux.so` where the build computer has OpenSSL's libcrypto, libdrm_amdgpu and
  SPIRV-Tools). The device is made with the features FSR 4's shaders use (16-bit floats, 8-bit integers, integer dot
  products, the subgroups' size, compute shaders' derivatives, AMD's coherent memory, cooperative matrices, 8-bit
  floats: those the device has) only on an AMD GPU with the DLLs found; every other device is made as before.
- **Which GPUs get FSR 4.** AMD's DLLs decide, and the game takes their answer: the newest FSR 4 they offer the GPU
  (`ffxQuery`'s versions, which the log lists) is taken. The DLLs pick a model by the GPU's family, not by a Vulkan
  feature (ffx-vk-linux's `docs/driver-provider.md` reads their checks; AMD's SDK 2.4.0 notes and
  `super-resolution-ml.md` list the GPUs): the FP8 model on the Radeon RX 9000 series (RDNA 4), the INT8 model on the
  RX 7000 series (RDNA 3), the RX 6000 series (RDNA 2, new in SDK 2.4.0) and the Ryzen AI Max ("Strix Halo"), and a
  smaller INT8 model ("Lite") on the Ryzen AI 300 and 400 series' and the Ryzen Z2's GPUs. RDNA 2 has no cooperative
  matrices and RDNA 3 none of 8-bit floats, yet AMD's INT8 models run on both, so no Vulkan feature tells which GPUs
  FSR 4 runs on: AMD's list, as its DLLs apply it, is the rule. Other GPUs get FSR 3.1.
- **FSR 4's picture checked.** A context made and dispatches accepted do not prove that the picture comes out: an
  RX 6600 on AMD's Windows driver 26.11.2, offered FSR 4.1.2, drew a black view with nothing failing (#1838). So from
  a context's third frame the game blits 16 by 16 samples of the input's rectangle and of FSR 4's output (before the
  output's blit into the destination, which at the native scale is the input's image) and of the destination's
  rectangle (after it: what is shown) into one small RGBA16F image, and reads it back without waiting (6 KB, a frame
  or two later). Where at least 16 samples of the input are lit (their largest channel 0.05 or more) and every one of
  them came out black where shown (under 0.002, or not a number), FSR 4 is let go of for the run, said in the log
  with how many of FSR 4's own output's samples were black (its failure or the blit's), and FSR 3.1 upscales from the
  next frame. Once a lit view's samples have come out, it is not checked again; a view too dark to tell is sampled
  again a second later. `HALO_VULKAN_FSR4_NO_DISPATCH=1` leaves FSR 4's dispatch out, its output never written, to
  test the check.
- **The colour's format.** AMD's API names no 16-bit UNORM format, and the SDR view's target is RGBA16 UNORM (the deep
  SDR target): told as `FFX_API_SURFACE_FORMAT_UNKNOWN`, AMD's backend viewed it as `VK_FORMAT_UNDEFINED` (the
  validation layers' VUID-VkImageViewCreateInfo-image-12397), which RADV read anyway and AMD's Windows driver need not
  (#1838's black view). A colour of a format AMD's API has no name for is blitted into an RGBA16F image of the
  context's first; FSR 4 then runs with no validation messages.
- **The shaders' needs.** The SPIR-V modules AMD's upscaler DLL gives `vkCreateShaderModule` (dumped through
  ffx-vk-linux on Strix Halo, for the full INT8 model, Lite, and the RX 6000 model by telling the DLL a Navi 23)
  declare Shader, Float16, Int8 (the full INT8 model's alone), DotProduct and DotProductInput4x8BitPacked,
  StorageImageExtendedFormats, StorageImageWriteWithoutFormat, GroupNonUniformQuad and
  ComputeDerivativeGroupLinearKHR, with SPV_KHR_integer_dot_product and SPV_KHR_compute_shader_derivatives: the
  features above (`shaderFloat16`, `shaderInt8`, `shaderIntegerDotProduct`, the storage images' two,
  `computeDerivativeGroupLinear`) and the subgroups' quad operations. No cooperative matrices, 8- or 16-bit storage
  or extended gathers in these models.
- **When it fails.** No FSR 4 offered (a GPU AMD's FSR 4 does not take), the DLLs or the bridge missing, a failure
  (a context not made, a dispatch refused) or the check above, and FSR 3.1 upscales, said once. The inputs are FSR
  3.1's; the SDR picture is told it has sRGB's curve; no reactive mask; RCAS as `display.temporal_aa_sharpness` says.
  `HALO_VULKAN_NO_FSR4=1` as without the DLLs.
- **Exposure.** Fixed at 1 (the SDK's default exposure, no pre-exposure). The frame time is fixed at 1/60 s: it only
  smooths FSR's own luminance.
- **Frame order.** The window's 3D view is drawn at `display.render_scale`'s fraction of the screen's scale (the front
  end's targets of that scale: `d3d8_device.c`'s `temporal`). Then its motion is resolved, and FSR upscales colour,
  depth, motion, jitter and reset into the window of the back buffer at the display's scale. The tone map
  (`display.hdr`'s, on FSR's output), the lens flares over it (unjittered: they test no depth, `docs/hdr.md`), the
  Panini pass, the HUD and the menus follow at the display's resolution.
  FXAA, SMAA, MSAA and supersampling are off while it is on. At the native scale the two targets are one.
- **Reactive mask.** The window's colour is copied after the level's transparent surfaces and fog
  (`motion_vectors_opaque`, `render.c`). Particles, effects, contrails, transparent objects, water decals, the dynamic
  lights' glows and the sun's glow come after that; the lens flares are drawn after the upscale, outside it. The SDK's generated mask marks where they changed the colour (tone
  mapped, largest channel, 0.9 past 0.2). The first-person weapon and the objects write their own motion.
- **Preparation.** A map prepared with a technique on also makes the objects' pipelines' motion variants. The
  enumeration's models are drawn as the window's objects are, and FSR's compute pipelines are made then too.
- **Sharpening.** `display.temporal_aa_sharpness` (0 to 1, default 0.8; Settings > Video > Frame Rate & Sync >
  Sharpness) is the SDK's sharpness: FSR's own RCAS pass at 2 - 2 × sharpness stops below its strongest
  (`FsrRcasCon`). As in the SDK it is part of the upscale, so it runs before the tone map, on `display.hdr`'s linear
  light too: the accumulation's sharpening build leaves the output to RCAS, which reads this frame's upscaled colour.
  0 dispatches neither (the frame as without it). MetalFX's output goes through the same RCAS, ported to MSL
  (`xgpu_metal_temporal.m`), in place of its copy into the back buffer; 0 is the plain copy. DLSS ignores it.
- **Phones (#1228).** `display.temporal_aa` `"fsr"` on Android or `"metalfx"` on iOS (FSR off by default, MetalFX on where the GPU has
  its temporal scaler; the Upscaler row on both). With it the host draws the screen's pixels (the swapchain or drawable at full size) and gives the game the
  render scale (`HALO_UPSCALE_RENDER_SCALE`): the 3D view is drawn at it and upscaled, with the LOD bias, as on a
  computer. Otherwise the host draws the render scale and the system stretches it, as before. The host chooses at
  the start; a change in the game takes full effect at the next one. An iPhone whose GPU has MetalFX's spatial
  scaler but not its temporal one upscales with the spatial one, unjittered (`temporal_metalfx` 2).

## Milestone 3: `"dlss"` (Vulkan, NVIDIA)

NVIDIA DLSS Super Resolution (DLAA at render scale 1) through NVIDIA's NGX, the DLSS SDK's own path on Vulkan for Linux
and Windows. It is offered where the renderer has it: Settings > Video > Frame Rate & Sync > Upscaler gains NVIDIA DLSS
(`xgpu_backend_capabilities.temporal_dlss`, its own row in the FSR row's place). Elsewhere `"dlss"` is off: no motion,
no jitter (`motion_vectors_technique`).

- **The module.** The game holds none of NVIDIA's code. `configure.py --dlss` downloads the SDK's NGX headers, its
  static library and the DLSS runtime (pinned by SHA-256, `tools/vulkan_build.py`), and builds
  `libopenh1_dlss.so` beside the game from `port/linux/vulkan/dlss/openh1_dlss.c`; it alone links NVIDIA's library.
  `libnvidia-ngx-dlss.so.310.9.16` (the DLSS runtime, NVIDIA's redistributable) and `NVIDIA-DLSS-LICENSE.txt` are
  staged beside it. The game loads the module at run time (`xgpu_vulkan_dlss.c`); without it, an NVIDIA GPU or the
  driver's NGX (`libnvidia-ngx.so`, which NVIDIA's Linux driver installs), nothing changes. `HALO_VULKAN_NO_DLSS=1`
  leaves it unloaded. Windows: `openh1_dlss.dll`, built with the game's clang and lld-link from `nvsdk_ngx_s.lib`
  (plain MSVC objects of the static runtime, clang's default), with `nvngx_dlss.dll` and the license beside it.
- **Device.** Only with the module and an NVIDIA GPU: the instance's and the device's extensions NGX asks for
  (`GetFeature*ExtensionRequirements`) are added, and buffer device addresses. NGX is identified by a project ID
  and the custom engine type.
- **Inputs.** FSR's: the colour, the depth (reversed), the motion (scaled by the render's size into its pixels,
  at the render's resolution, not jittered), the jitter, the reset; read in place at the window's corner. Exposure
  1, no auto exposure; display.hdr's linear light is marked HDR. The output is an RGBA16F image blitted into the
  window of the back buffer, where the tone map, Panini and the HUD follow. No reactive mask (DLSS has none).
- **Quality.** Any render scale: the quality mode is the one whose range of render sizes (NGX's optimal settings)
  holds the render scale's, the nearest optimal; 1.0 is DLAA. The render preset is NGX's default.
- **License.** The NVIDIA RTX SDKs license: the runtime may be shipped inside an application, the SDK must not be
  made subject to an open-source license, NVIDIA's attribution is required (splash, credits) and NVIDIA is to be
  told before a commercial release. The repository holds none of the SDK.
- **Ray Reconstruction.** The module's second feature (its ABI 2; an ABI 1 module still gives Super Resolution): NGX's
  DLSS-D. The SDK's 310.9.16 has its runtime, `libnvidia-ngx-dlssd.so.310.9.16` / `nvngx_dlssd.dll`, staged and packed
  beside Super Resolution's, and the add-on keeps the feature, but the game uses none of it: it was the old light
  pass's denoiser and upscaler on RTX, and the ray-traced lighting (lt2, `docs/lt2.md`) has no denoiser, Super
  Resolution upscaling its frame as any other.

### The add-on

The game's packages hold none of NVIDIA's files (`tools/dlss_addon.py check-package`, run by `linux_package.py` and
`ci_build.py`'s Windows staging). DLSS is an add-on the player downloads from inside the game:

- **Package.** `configure.py --dlss` then `ninja dlss_addon` writes `build/dlss-addon/`:
  `openh1-dlss-<platform>-<version>.zip` (linux-x86_64: `libopenh1_dlss.so`, `libnvidia-ngx-dlss.so.310.9.16`,
  `libnvidia-ngx-dlssd.so.310.9.16`, `libnvidia-ngx-dlssg.so.310.9.16`; windows-x64: `openh1_dlss.dll`,
  `nvngx_dlss.dll`, `nvngx_dlssd.dll`, `nvngx_dlssg.dll`; and `NVIDIA-DLSS-LICENSE.txt`, `OPENH1-DLSS-LICENSE.txt`), its
  manifest (`.json`: version, platform, size, SHA-256, each file's) and `openh1-dlss-license-<version>.txt`. The
  version is the SDK's and the module's source's (`310.9.16-<8 hex>`). The same inputs make the same bytes.
  `openh1_dlss.c` is MIT licensed (its header; the interface it includes, `xgpu_vulkan_dlss.h`, may be used so too):
  only the add-on links NVIDIA's NGX.
- **Pin.** The game downloads only what it is built with: `port/linux/src/dlss_addon_pin.h`, written by
  `tools/dlss_addon.py pin --tag <release> <manifests>` (each platform's URL,
  `https://github.com/OpenH1/goath1/releases/download/<tag>/<file>`, its size and SHA-256, and the license's). The
  committed file pins nothing: such a build offers no download.
- **In the game** (`port/linux/src/dlss_addon.c`). On an NVIDIA GPU with Vulkan (`dlss_gpu` in the renderer's
  capabilities) where the pinned add-on is not installed, Frame Rate & Sync's Upscaler row has GET DLSS; choosing it
  opens `screens/dlss_addon.xml`: NVIDIA's license (fetched and checked against the pin), ACCEPT, the download's
  progress. The archive is checked (size, SHA-256), unpacked into `<add-ons>/dlss.partial`, its files checked, then
  renamed into place as `<add-ons>/dlss` with `installed.txt` last; any failure (no network, a refused download, a
  full disk, an archive that is not the add-on's, a GPU without DLSS) says why and deletes `dlss.partial`. The
  add-ons' folder is the player's (`dlss_addon_folder.h`: `$XDG_DATA_HOME/openh1/addons`,
  `%LOCALAPPDATA%\OpenH1\addons`), never the game's.
- **Restart.** NGX's Vulkan extensions are the instance's and the device's from their making, and the backend does
  not make them again, so the module (the add-on's first, else a `--dlss` build's beside the executable:
  `xgpu_vulkan_dlss.c`) is loaded at the next start.
- **Remove.** Mods > Add-ons > NVIDIA DLSS ADD-ON (and the screen's REMOVE) deletes it. Where its module is loaded and
  cannot be deleted (Windows) a `remove` file marks it; the next start deletes it before the renderer loads anything.
- **Credit.** While it is installed, NVIDIA's attribution is in the add-on's screen and in Profiles' ABOUT (GOAT H1)
  panel. NVIDIA's logo is not shown: its marks' use needs NVIDIA's approval of a sample.
- **Tests.** `HALO_DLSS_ADDON_URL` (a folder's address, `http://127.0.0.1:<port>/` allowed) serves the pinned files in
  place of the release; `HALO_DLSS_ADDON_FOLDER` is another add-ons' folder.
- **The release workflow** (`.github/workflows/build.yml`, a release run's alone): `dlss-addon-linux` and
  `dlss-addon-windows` build with `--dlss` and `ninja dlss_addon`; `dlss-pin` runs `tools/dlss_addon.py pin --tag
  build-<N>` (the changes job's number, the release's tag) with both manifests; `linux-x86_64` and `windows` wait for
  it and build the game with that pin; the release job checks the packages hold none of NVIDIA's files, then publishes
  each `openh1-dlss-*` file beside them, the very bytes pinned. Other runs build none of it and keep the committed pin.
  DLSS never holds a release back: a platform whose add-on fails is left out of the pin, and with no pin the game keeps
  the committed one and the release publishes no add-on.

### Frame generation: `display.frame_generation`

A frame generated between each two the game draws, presented between them: up to twice the frames on screen, on top
of the frames the game really draws (their input and their own latency), never in their place. Off by default.
`"dlss"` is NVIDIA DLSS Frame Generation (Settings > Video > Frame Rate & Sync > Frame Generation, shown where it can
run); AMD FSR's frame generation is to come as another of the same generators (`xgpu_vulkan_framegen.h`'s
`struct xgpu_vulkan_framegen_generator`, the same inputs and the same presenting).

- **NVIDIA's way.** NGX's DLSS-G feature, straight from the DLSS SDK the add-on already pins (v310.9.16: its
  `nvsdk_ngx_defs_dlssg.h`, and the runtime `libnvidia-ngx-dlssg.so.310.9.16` / `nvngx_dlssg.dll`, redistributable
  under the same NVIDIA RTX SDKs license as Super Resolution's), not Streamline: NGX has it on Vulkan on Linux and
  Windows alike (NVIDIA's DLSS-FG Programming Guide 310.7.0, "Getting Started": `libnvidia-ngx-dlssg.so.<ver>` on
  Linux). The guide recommends Streamline but documents NGX's own integration; Streamline is Windows-only. An RTX 40
  or later (an RTX 50's multi-frame counts are left for later: one frame between two, 2x). The add-on's module
  (`openh1_dlss.c`, its ABI 3) asks NGX for Frame Generation's instance and device extensions beside Super
  Resolution's, so an add-on installed before this needs the newer add-on.
- **Inputs** (`xgpu_vulkan_framegen.c`): the frame drawn whole (its HUD too), the same frame before its HUD (the
  back buffer copied as soon as the 3D view is upscaled into it, again after the Panini pass: the guide's "HUD-less"
  colour, so the HUD is never warped), and the view's depth (reversed) and motion at the render's size with their
  rectangle, copied at the upscale. So it runs with `display.temporal_aa` on (its motion). The camera: the view's
  projection from its near and far planes and field of view, and the motion resolve's reprojection (clip to the
  frame before's clip), the depth reversed as the depth buffer's; no jitter (the motion has none). An SDR frame is
  generated before the frame's last pass (the gamma curve, the dither), which then goes over each frame alike.
- **HDR.** The guide's "HDR" wants the display-ready signal, HDR10's PQ in RGB10A2 (`VK_FORMAT_A2B10G10R10_UNORM_PACK32`)
  recommended, never scRGB or scene-referred linear light; `DLSSG.ColorBuffersHDR` marks it. Our `display.hdr` back
  buffer is linear light (RGBA16F) until the frame's last pass (`xgpu_vulkan_post_encode`: the PQ encoding), and the
  view's tone map comes before the HUD. So an HDR frame is generated from its encoding: the frame before its HUD is
  taken again after the tone map and the lens flares over it (`XGPU_MOTION_VIEW_DRAWN`, SDR's too: the HUD's light is
  then all that differs), and both it and the frame drawn go
  through the frame's last pass as the present draws it (`xgpu_vulkan.c`'s `frame_encoded`, at the picture's size)
  into images of their own; the generated frame and the encoded drawn one are presented as they are. scRGB's output
  (Windows' HDR swapchain where HDR10's is not offered) is linear light: none generated there, the log says so. An
  `display.hdr` frame on an SDR display is generated from its SDR encoding the same way.
- **Not generated:** split screen's windows, battery saver's intervals and VR: their frames are presented as before,
  and the log says why once.
- **Presenting** (`xgpu_vulkan.c`'s `frame_present`). The generated frame is presented as soon as it is drawn,
  through the usual present (its last pass, its letterbox). The drawn frame is recorded and submitted at once too,
  into a swapchain image of its own (the swapchain has one image more), and its present is left to a thread of
  `xgpu_vulkan_framegen.c`: it waits for the generated frame's work (on screen then, with no vsync), then for half the
  drawn frames' interval (the average of the last eight), then presents it. The render thread goes on with the next
  frame meanwhile and presents nothing more until that present is done, so the order on screen is generated, drawn,
  generated, drawn. With vsync each one takes a refresh of its own. The queue's and swapchain's calls are one at a
  time between the two threads.
- **Latency.** The drawn frame reaches the screen about half a drawn frame later than without it (the guide's
  "Maintaining the correct sequence and spacing inherently introduces a degree of latency"), plus the generation's
  own GPU time (1.35 ms at 1080p to 2.77 ms at 4K on an RTX 4090, the guide's table). NVIDIA pairs it with Reflex;
  the game has `display.low_latency`'s pacing of its own, which stays on with it. NGX's frame generation itself needs
  no Reflex.
- **Measured.** Every 5 seconds the log says the frames drawn and shown a second and how long after the generated
  frame the drawn one was presented. `HALO_FRAME_GENERATION_SHOTS=<folder>` writes the generated frame and the drawn
  one after it as PPM every 300th generated frame (`HALO_FRAME_GENERATION_SHOT_EVERY`), four at most (an HDR10
  frame's PQ codes as they are, 10 bits): the game's own screenshots read the drawn frame.

## Milestone 4: Metal's motion and `"metalfx"` (macOS, iOS)

- **Motion.** As Vulkan's. The MSL emitter writes the objects' motion as the SPIR-V emitter does
  (`xgpu_msl_options.motion`): the vertex program runs again on the previous frame's registers, 192 to 383, which the
  backend keeps past the 192 and binds as one 6 KB buffer from the frame's upload ring (`setVertexBytes` takes 4 KB at
  most). The pixel shader writes `[[color(1)]]`. The passes into the window's target have the objects' RGBA32F
  texture as their second attachment, cleared by the first of them (`xgpu_metal_set_motion_target`). Every pipeline
  drawn in them has it in its description, the writers' mask all channels and the others' none (clears too).
  `xgpu_metal_temporal.m` holds the resolve and `debug.motion_vectors`' view as MSL. Off, nothing changes: the
  emitter's text is the same for every other shader (the 746 of `tools/msl_corpus`), and no pass has the attachment.
- **MetalFX.** Offered where Metal has `MTLFXTemporalScaler` (`supportsDevice`, macOS 13 and iOS 16 on; the build
  targets macOS 14.4 and iOS 17.4): the Upscaler row's "APPLE METALFX" (`temporal_metalfx`, its own row in the FSR
  row's place). It takes the colour before its tone map, the reversed depth (`depthReversed`), the motion (a
  fraction of the view, previous less current, scaled by the render's size into its pixels: MetalFX's own sense),
  the jitter, the reset and a fixed exposure of 1. Its output is a texture of the display window's size, blitted into
  the back buffer, where the tone map, Panini and the HUD follow. Each window has a scaler of its own; a window not
  at its target's corner is copied there first. The iOS simulator's SDK has no MetalFX: none there.
- **Reactive mask.** FSR's generated one (the colour before and after the transparent draws, tone mapped, its largest
  channel's change, 0.9 past 0.2), drawn into an R8 texture, MetalFX's `reactiveMaskTexture` (macOS 14.4, iOS 17.4).
- **Preparation.** As Vulkan's: a map prepared with a technique on makes the motion variants and the passes'
  pipelines. A scaler is made off the render thread when a window first needs one or its sizes or formats change
  (100 to 300 ms each on an M1 Max, over a second the first time after a system update); until it is ready the view
  is stretched into the window (linear filtering), and its history begins with it. The first upscale's frame went
  from 183 ms of the render thread to under 1 ms (M1 Max, 1280x960 to 2560x1920).
- **Cost.** `HALO_METALFX_TIMES=<n>` logs MetalFX's GPU time, its own command buffer, every n upscales, and each
  window's first upscale's time on the render thread.
