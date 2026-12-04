# ffx-vk-linux

A loader of AMD's FidelityFX SDK's signed Windows Vulkan DLLs in a native x86-64 Linux Vulkan program, without Wine:
a PE loader, the Windows runtime services the DLLs call, calling-convention bridges, and AMD's public FSR API
(`ffxvkLoad(directory)`, then `ffxCreateContext`, `ffxQuery`, `ffxConfigure`, `ffxDispatch`, `ffxDestroyContext`).
By DuIslingr, MIT licensed (see `ffx-vk-linux/LICENSE`); its copy of AMD's FSR SDK 2.4.0 API headers
(`ffx-vk-linux/third_party/ffx`) is MIT, each file's header. It carries none of AMD's binaries.

Upstream: https://github.com/DuIslingr/ffx-vk-linux, at the head of its pull request #1
(https://github.com/DuIslingr/ffx-vk-linux/pull/1, "Fix FSR4 matrix conversion and FSR3 storage image validation on
RADV"), commit `518832db9fc47b8c7f4124e21efa90dbed007b57` (2026-12-02), **not yet merged** when it was taken: it fixes
FSR 4's cooperative matrices' conversion and FSR 3's storage-image validation errors on RADV, which the game, run
under the validation layers, needs. GitHub's archive of that commit
(`https://github.com/DuIslingr/ffx-vk-linux/archive/518832db9fc47b8c7f4124e21efa90dbed007b57.tar.gz`) has SHA-256
`25bed6b2ab865b12a55176f684a069c27cec396e917b2ad414f301866d79793b`. All of its files are in `ffx-vk-linux/`,
unchanged.

What uses it: AMD FSR 4 for `display.temporal_aa = "fsr"` on Linux (`port/linux/vulkan/xgpu_vulkan_fsr4.c`,
`docs/temporal-aa.md`). The Linux x86-64 build compiles its `src/` as its `CMakeLists.txt` does (C++20, its thunks made
from Khronos's `vk.xml` by its `tools/gen_vk_thunks.py`; `tools/vulkan_build.py`'s `ffx_bridge`) into
`libffx_vk_linux.so` beside the game, which loads it only to upscale with FSR 4. It is built only where the build
computer has what it links (OpenSSL's libcrypto, libdrm and libdrm_amdgpu, SPIRV-Tools, found by pkg-config), and
needs them at run time: where they are missing it does not load, and FSR 3.1 upscales. Its tests and tools are not
built. The game's other Vulkan headers (`xgpu_vulkan_fsr4.c`'s AMD API types, on Windows too) come from its copy of
AMD's headers.

AMD's DLLs (`amd_fidelityfx_loader_vk.dll`, `amd_fidelityfx_upscaler_vk.dll`) are not in the repository and not in
the game's releases: the player supplies them.
