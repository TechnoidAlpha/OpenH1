"""The shared Vulkan host renderer: the Linux builds and the Android app
build the same sources (tools/linux_guest_build.py, android_build.py).

The renderer's shared parts (the SPIR-V emitter, the Xbox's texture
decoding) are built beside a host stand-in for platform.h; the window and
command stream are the same on both platforms through SDL3. The Linux
builds' VR mode (HALO_VR) adds its eye passes and composition
(host_vulkan_vr.c) and the stream's VR records (port/linux/host/
host_vr_stream.c).
"""
import functools
import hashlib
import io
import os
import platform
import shutil
import sys
import zipfile
from pathlib import Path
from typing import List, Optional

from .build_common import (ASTC_CXX_FLAGS, ASTC_DIR, ASTC_HOST_CXX_SOURCES, ASTC_HOST_SOURCES, astc_encoder_sources,
                           download)
from .ninja_syntax import Writer

LINUX_DIR = Path("port/linux")

# The Khronos Vulkan headers, for the hosts' renderer (port/linux/vulkan),
# downloaded by the builds that have it when they are configured, as Vulkan-Headers has them
# (Apache-2.0 OR MIT). The host loads the Vulkan loader itself, so the build
# needs no Vulkan package.
VULKAN_HEADERS_TAG = "vulkan-sdk-1.4.363.0"
VULKAN_HEADERS_URLS = [
    "https://raw.githubusercontent.com/KhronosGroup/Vulkan-Headers/{tag}/include/{name}",
    "https://cdn.jsdelivr.net/gh/KhronosGroup/Vulkan-Headers@{tag}/include/{name}",
]
VULKAN_HEADERS = {
    "vulkan/vk_platform.h": "a2cd9085c66776845d2524c3b0e73ccf4827ba046aa6f676c4b8ddbed47d6552",
    "vulkan/vulkan_core.h": "2f64fd6c7c3f342b0e44f039f1c359b7f0e6cfcb71a7dca1cc5156282faa3b51",
    "vk_video/vulkan_video_codecs_common.h": "d2e7caa396c521d03d491a269572b1d31b925b5127d22fda14199951ebae89f8",
    "vk_video/vulkan_video_codec_h264std.h": "fded484cef9f90fbbd089e0647268f36e5f4292179fbc5428a2c9e8d7709bbe9",
    "vk_video/vulkan_video_codec_h264std_decode.h": "37b970c3d80536ad1ac074cfe19b58ee03c3075378e02179e1dc5e4351266821",
    "vk_video/vulkan_video_codec_h264std_encode.h": "227e092b53c4e7ca1a948ed021704511c1ed16040cd6188ff6703e5ae66db64d",
    "vk_video/vulkan_video_codec_h265std.h": "0b81f8986ada015ef2e127449eff9d9634899bb59a0a9277a4054e9ec4416c12",
    "vk_video/vulkan_video_codec_h265std_decode.h": "879a0dd370a1b1ad184638906c52bdfe7d80d639fbc5a5baa8b02d7c5b60b147",
    "vk_video/vulkan_video_codec_h265std_encode.h": "abb3e72af22e4e0a3dbe5dff7be1b275949388809fb3987830341e8f495ea1c7",
    "vk_video/vulkan_video_codec_av1std.h": "c75c1d324b97d247aef0008024bc7f3adb98c741ab7f66c882ec38fdacc7ee33",
    "vk_video/vulkan_video_codec_av1std_decode.h": "7e3a1ce177c12546d410f3179ce1b81f2da7a8eba4f525b29cd563ab4099c0e5",
    "vk_video/vulkan_video_codec_av1std_encode.h": "8d166b4543260a38347860443b1a59c7a5e86cdb0d0facaf4c704f667de030e3",
    "vk_video/vulkan_video_codec_vp9std.h": "0a47125865376a3fe7014b69ff6db9d04e30ebf8c4d15664f1d894649ad5c09d",
    "vk_video/vulkan_video_codec_vp9std_decode.h": "1ceb1a8d0e3370e508cf688a6e57dc314cd82186b60f3cef420ea4b1b483865d",
}
VULKAN_DIR = Path("port/linux/vulkan")
# the renderer's parts the hosts build from port/linux/src (the SPIR-V
# emitter, and the Xbox's texture decoding, VULKAN_DECODE_SOURCES), beside a
# stand-in for the guest's platform.h (port/linux/vulkan/
# xgpu_vulkan_platform.h), as the macOS build's host does
# (tools/macos_build.py, SHARED_SOURCES)
VULKAN_SHARED_SOURCES = ["xgpu.h", "xgpu_backend.h", "loading_presentation.h", "loading_art.h", "loading_art_tables.h", "loading_ring.h", "loading_scene.h", "xgpu_shader.h", "xgpu_spirv.h", "xgpu_spirv.c", "xgpu_hdr.h",
                         "xgpu_dynamic_lights_world.h", "xgpu_dynamic_lights_world.c", "vr.h", "vr_host.h", "vr_visor.h"]
VULKAN_DECODE_SOURCES = ["xbox_texture_decode.c"]
# the VR mode's: the stream's VR records and late latch (host_vr_stream.h),
# built beside the same stand-ins, and a stand-in for the guest's settings
# (xgpu_vulkan_port_config.h), which they read
VR_STREAM_SOURCES = [Path("port/linux/host/host_vr_stream.c")]

# display.temporal_aa "dlss" (configure.py --dlss: port/linux/vulkan/
# xgpu_vulkan_dlss.h): NVIDIA's DLSS SDK, downloaded at configure time from
# its GitHub release (the NVIDIA RTX SDKs license, its LICENSE.txt: not open
# source; the repository holds none of it). Its NGX headers and static library
# build the module beside the game (libopenh1_dlss.so), which alone links them;
# the DLSS runtimes (libnvidia-ngx-dlss.so.<version>, Super Resolution's, and
# libnvidia-ngx-dlssd.so.<version>, Ray Reconstruction's: redistributable with
# the game) and the license are staged beside it. Linux x86-64, and Windows x64
# (openh1_dlss.dll, nvngx_dlss.dll and nvngx_dlssd.dll beside it:
# tools/windows_build.py).
# The light-transport kernels' SPIR-V (port/linux/vulkan/lt, xgpu_vulkan_lt.c's
# lt/xgpu_vulkan_lt_shaders.inc) is made by every build that has the
# renderer, not kept in the tree (tools/vulkan_lt_shaders.py), with the
# PATH's glslangValidator (GLSLANG_VALIDATOR names another), else Khronos'
# release of glslang, downloaded at configure time where it has one for
# this computer (BSD-3-Clause and others, its LICENSE.txt). Without either
# the build's step says so and fails; the builds without the renderer
# (macOS, iOS) need neither.
GLSLANG_VERSION = "16.6.0"
GLSLANG_URL = ("https://github.com/KhronosGroup/glslang/releases/download/{version}/"
               "glslang-{version}-{platform}-release.zip")
GLSLANG_RELEASES = {  # (sys.platform, machine): (the release's platform, its zip's SHA-256)
    ("linux", "x86_64"): ("linux-x86_64", "a3fc4f083b1793eb53e55fa3577ac9649ffbe0340715e30d116290fb5382393f"),
    ("darwin", "arm64"): ("macos-universal", "1086bc6c7ce8ff188e4e1d1a69078e9e38156a4c2c3f13e4f91b9289a1d90453"),
    ("darwin", "x86_64"): ("macos-universal", "1086bc6c7ce8ff188e4e1d1a69078e9e38156a4c2c3f13e4f91b9289a1d90453"),
    ("win32", "amd64"): ("windows-x86_64", "82bf434e69b9bb4829de7e2b4bc2c5e7a7861e53d66cf75e5cc70f5f694a8d9b"),
}
GLSLANG_DIR = Path("build/third_party") / f"glslang-{GLSLANG_VERSION}"

DLSS_SDK_TAG = "v310.9.16"
DLSS_SDK_URLS = [
    "https://raw.githubusercontent.com/NVIDIA/DLSS/{tag}/{name}",
    "https://cdn.jsdelivr.net/gh/NVIDIA/DLSS@{tag}/{name}",
]
DLSS_SDK_FILES = {
    "LICENSE.txt": "d4216e39ebef5f9b50a6712ebb37beeb5379862a67733a9999c651f21592aaf0",
    "include/nvsdk_ngx.h": "dc38e7467cf415379c9d12ae1b6e4a494c453ed92720fb53e92aecb523e7b848",
    "include/nvsdk_ngx_defs.h": "ea23f33497cd274860d1c25a97644fce807dcb0037c594547203343103fad03e",
    "include/nvsdk_ngx_defs_vk.h": "0a24d0861ace7d6b9362a67b7f08bea1b33ea123c5ce730b19133de8a891d031",
    "include/nvsdk_ngx_defs_dlssd.h": "2e97fe1595b1334f71b51724f2cb67496e8c296a7a2eec5606da53055882e716",
    "include/nvsdk_ngx_params.h": "943bc8cc5cdae03b6303016fbad3183636f2335ae27a2d18776798c3b4efabbc",
    "include/nvsdk_ngx_vk.h": "2d364ce7132881eb669e9498fd570d74cba563b1fbebc82c235f8e1ad2dd8b6d",
    "include/nvsdk_ngx_loader.h": "abdf5f66a692620538357d29fdf78e3e2a677ee8140b7a638962ecb766585e75",
}
# (each platform's NGX library and DLSS runtimes)
DLSS_SDK_PLATFORM_FILES = {
    "linux": {
        "lib/Linux_x86_64/libnvsdk_ngx.a": "d3c50bb0d9624fc35e502a8e929b8fc1e2b505017ebdb84c0d5b627e11a235df",
        "lib/Linux_x86_64/rel/libnvidia-ngx-dlss.so.310.9.16":
            "30982c937afed85c96b8d313323de9a650a2eec6de1bb0f714b21750f4ce98f6",
        "lib/Linux_x86_64/rel/libnvidia-ngx-dlssd.so.310.9.16":
            "a5d59de18841f15779039dda567a15dd723ba737915f489271fdb5f109fbfb96",
    },
    "windows": {
        "lib/Windows_x86_64/x64/nvsdk_ngx_s.lib": "7b9a5239c1145af5f645ab472aa066f9ea79db36ac819562312aae69d65f3765",
        "lib/Windows_x86_64/rel/nvngx_dlss.dll": "d00b5b0ab29c3ca101b70c3a5ecb3a01b7ef33766a3383a28a18623083e6123e",
        "lib/Windows_x86_64/rel/nvngx_dlssd.dll": "b49435ae346f227feafe7bbe937d88277ea0ee7323975ec06488f377fdb46cee",
    },
}
DLSS_RUNTIME = "libnvidia-ngx-dlss.so.310.9.16"
DLSS_RUNTIME_WINDOWS = "nvngx_dlss.dll"
# (Ray Reconstruction's)
DLSS_RR_RUNTIME = "libnvidia-ngx-dlssd.so.310.9.16"
DLSS_RR_RUNTIME_WINDOWS = "nvngx_dlssd.dll"


def fetch_dlss_sdk(sdk_dir: Path, platform: str = "linux") -> None:
    """Download the DLSS SDK's files the module needs into sdk_dir (configure
    time, once; a file whose SHA-256 is wrong is downloaded again): the
    headers, the license, and platform's (linux, windows) library and runtime."""
    for name, digest in {**DLSS_SDK_FILES, **DLSS_SDK_PLATFORM_FILES[platform]}.items():
        path = sdk_dir / name
        if path.is_file() and hashlib.sha256(path.read_bytes()).hexdigest() == digest:
            continue
        print(f"Downloading NVIDIA's DLSS SDK's {name} ({DLSS_SDK_TAG})")
        path.parent.mkdir(parents=True, exist_ok=True)
        data = download([url.format(tag=DLSS_SDK_TAG, name=name) for url in DLSS_SDK_URLS], digest)
        path.with_name(path.name + ".tmp").write_bytes(data)
        path.with_name(path.name + ".tmp").replace(path)


def dlss_module(n: Writer, prefix: str, label: str, build: Path, host_cc: str, host_cflags: str,
                vulkan_headers: Path, sdk_dir: Path) -> List[Path]:
    """Build the DLSS module beside the game, and stage the DLSS runtimes
    (Super Resolution's, Ray Reconstruction's) and the SDK's license beside
    it: their paths (the module, the runtimes, the license)"""
    module = build / "libopenh1_dlss.so"
    obj = build / "host" / "obj" / "dlss" / "openh1_dlss.c.o"
    library = sdk_dir / "lib/Linux_x86_64/libnvsdk_ngx.a"
    n.build(outputs=obj, rule=host_cc, inputs=VULKAN_DIR / "dlss" / "openh1_dlss.c",
            variables={"cflags": f"{host_cflags} -fvisibility=hidden -I{sdk_dir / 'include'} -I{vulkan_headers}"})
    n.rule(name=f"{prefix}_dlss_link",
           command=f"${prefix}_cc -shared -o $out $in {library} -lstdc++ -ldl -Wl,--no-undefined",
           description=f"{label} LINK $out")
    n.build(outputs=module, rule=f"{prefix}_dlss_link", inputs=obj, implicit=[library])
    runtimes = [build / DLSS_RUNTIME, build / DLSS_RR_RUNTIME]
    for runtime in runtimes:
        n.build(outputs=runtime, rule=f"{prefix}_copy", inputs=sdk_dir / "lib/Linux_x86_64/rel" / runtime.name)
    license_copy = build / "NVIDIA-DLSS-LICENSE.txt"
    n.build(outputs=license_copy, rule=f"{prefix}_copy", inputs=sdk_dir / "LICENSE.txt")
    return [module, *runtimes, license_copy]


def dlss_module_windows(n: Writer, build: Path, host_cflags: str, cross_prefix: str, sdk_dir: Path) -> List[Path]:
    """The Windows build's DLSS module, openh1_dlss.dll (the same source, with
    the game's clang and lld-link: NGX's nvsdk_ngx_s.lib is plain MSVC
    objects of the static runtime, clang's default), and the DLSS runtimes
    and the SDK's license beside it: their paths (as dlss_module's)"""
    module = build / "openh1_dlss.dll"
    obj = build / "host" / "obj" / "dlss" / "openh1_dlss.c.o"
    library = sdk_dir / "lib/Windows_x86_64/x64/nvsdk_ngx_s.lib"
    n.build(outputs=obj, rule="windows_host_cc", inputs=VULKAN_DIR / "dlss" / "openh1_dlss.c",
            variables={"cflags": f"{host_cflags} -I{sdk_dir / 'include'}"})
    n.rule(name="windows_dlss_link",
           command=f"{cross_prefix}$windows_cc --target=x86_64-pc-windows-msvc -fuse-ld=lld -shared -g "
           f"-Wl,/DYNAMICBASE -Wl,/HIGHENTROPYVA -o $out $in {library} -ladvapi32 -luser32",
           description="WINDOWS LINK $out")
    n.build(outputs=module, rule="windows_dlss_link", inputs=obj, implicit=[library])
    runtimes = [build / DLSS_RUNTIME_WINDOWS, build / DLSS_RR_RUNTIME_WINDOWS]
    for runtime in runtimes:
        n.build(outputs=runtime, rule="windows_copy", inputs=sdk_dir / "lib/Windows_x86_64/rel" / runtime.name)
    license_copy = build / "NVIDIA-DLSS-LICENSE.txt"
    n.build(outputs=license_copy, rule="windows_copy", inputs=sdk_dir / "LICENSE.txt")
    return [module, *runtimes, license_copy]


# the DLSS add-on's targets the builds made (configure.py's ninja dlss_addon)
DLSS_ADDON_TARGETS: List[str] = []


def dlss_addon(n: Writer, prefix: str, platform: str, outputs: List[Path], out: Path) -> str:
    """ninja dlss_addon_<prefix>: the add-on's archive, manifest and license
    (tools/dlss_addon.py pack) in out from the module, the DLSS runtimes and
    NVIDIA's license (dlss_module's outputs); its target's name"""
    module, *runtimes, license_copy = outputs
    runtime_options = " ".join(f"--runtime {runtime}" for runtime in runtimes)
    stamp = out / f"{platform}.stamp"
    n.rule(name=f"{prefix}_dlss_addon",
           command=(f"$python tools/dlss_addon.py pack --platform {platform} --module {module} "
                    f"{runtime_options} --license {license_copy} --out {out} --stamp $out"),
           description=f"DLSS ADD-ON {platform}")
    n.build(outputs=stamp, rule=f"{prefix}_dlss_addon", inputs=[module, *runtimes, license_copy],
            implicit=[Path("tools/dlss_addon.py")])
    target = f"dlss_addon_{prefix}"
    n.build(outputs=target, rule="phony", inputs=[stamp])
    DLSS_ADDON_TARGETS.append(target)
    return target


def fetch_vulkan_headers(vulkan_dir: Path) -> None:
    """Download the Vulkan headers into vulkan_dir (configure time, once; a
    header whose SHA-256 is wrong is downloaded again)."""
    for name, digest in VULKAN_HEADERS.items():
        header = vulkan_dir / name
        if header.is_file() and hashlib.sha256(header.read_bytes()).hexdigest() == digest:
            continue
        print(f"Downloading Vulkan-Headers' {name} ({VULKAN_HEADERS_TAG})")
        header.parent.mkdir(parents=True, exist_ok=True)
        data = download([url.format(tag=VULKAN_HEADERS_TAG, name=name) for url in VULKAN_HEADERS_URLS], digest)
        header.with_suffix(".tmp").write_bytes(data)
        header.with_suffix(".tmp").replace(header)


@functools.lru_cache(maxsize=None)
def glslang_validator() -> Optional[str]:
    """the glslangValidator the builds compile the light-transport kernels with (configure time, once): the
    GLSLANG_VALIDATOR setting's, the PATH's, else the pinned release's (GLSLANG_RELEASES, downloaded once into
    GLSLANG_DIR); None when there is none"""
    named = os.environ.get("GLSLANG_VALIDATOR")
    if named:
        return named
    found = shutil.which("glslangValidator")
    if found:
        return found
    release = GLSLANG_RELEASES.get((sys.platform, platform.machine().lower()))
    if not release:
        print("configure.py: no glslangValidator on the PATH and no glslang release for this computer: the "
              "builds with the Vulkan renderer fail until one is installed (apt glslang-tools)")
        return None
    name, digest = release
    binary = GLSLANG_DIR / ("glslang.exe" if sys.platform == "win32" else "glslang")
    if binary.is_file():
        return str(binary)
    print(f"Downloading glslang {GLSLANG_VERSION} ({name}) for the light-transport kernels")
    try:
        data = download([GLSLANG_URL.format(version=GLSLANG_VERSION, platform=name)], digest)
    except RuntimeError as error:
        print(f"configure.py: {error}: the builds with the Vulkan renderer fail until glslangValidator is "
              "installed or configure.py can download it")
        return None
    GLSLANG_DIR.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        if "LICENSE.txt" in archive.namelist():
            (GLSLANG_DIR / "LICENSE.txt").write_bytes(archive.read("LICENSE.txt"))
        partial = binary.with_name(binary.name + ".tmp")
        partial.write_bytes(archive.read(f"bin/{binary.name}"))
    partial.chmod(0o755)
    partial.replace(binary)
    return str(binary)


def lt_shaders(n: Writer, prefix: str, label: str, shared_dir: Path) -> Path:
    """the light-transport kernels' SPIR-V for xgpu_vulkan_lt.c (tools/vulkan_lt_shaders.py), made by the build
    beside the renderer's shared copies (its quoted include, lt/xgpu_vulkan_lt_shaders.inc, found through
    -I<shared_dir>); its sources are the depfile's, every GLSL file of port/linux/vulkan/lt"""
    output = shared_dir / "lt" / "xgpu_vulkan_lt_shaders.inc"
    glslang = glslang_validator()
    if glslang:
        command = f'$python tools/vulkan_lt_shaders.py --glslang "{glslang}" --out $out --depfile $out.d'
    else:
        command = "$python tools/vulkan_lt_shaders.py --missing"
    n.rule(name=f"{prefix}_vulkan_lt_shaders", command=command, description=f"{label} LT SHADERS $out",
           depfile="$out.d", deps="gcc", restat=True)
    n.build(outputs=output, rule=f"{prefix}_vulkan_lt_shaders", implicit=[Path("tools/vulkan_lt_shaders.py")])
    return output


def host_vulkan_renderer(n: Writer, prefix: str, label: str, build: Path, host_cc: str,
                         host_cflags: str, vulkan_headers: Path, vr: bool = False,
                         texture_decoding: bool = True, astc_cxx: Optional[str] = None) -> List[Path]:
    """Build the Vulkan host, returning objects: with vr, the VR mode's eye
    passes, composition and stream records (VR_STREAM_SOURCES); with
    texture_decoding (every host's), the Xbox's texture decoding
    (VULKAN_DECODE_SOURCES); with astc_cxx (a rule compiling C++: the
    Android app's), the DXT textures as ASTC on a device without BC
    (HALO_ASTC: port/linux/astc, with astc-encoder)."""
    # the Vulkan renderer (port/linux/vulkan), with the renderer's shared
    # parts copied beside a stand-in for the guest's platform.h, which
    # their quoted includes would otherwise find in port/linux/src; the
    # XDK's enumerations and texture format words for the stand-in
    host_obj_dir = build / "host" / "obj"
    host_objects: List[Path] = []
    shared_dir = build / "host" / "shared"
    xdk = Path("port/include/xdk")
    if os.name == "nt":
        # (no POSIX shell: tools/guest_build_steps.py's steps, the 64-bit
        # Windows build's)
        steps = "$python tools/guest_build_steps.py"
        n.rule(name=f"{prefix}_vulkan_copy", command=f"{steps} copy $in $out", description=f"{label} SHARED $out")
        n.rule(name=f"{prefix}_vulkan_xdk_enums",
               command=f"{steps} xdk-enums $out {xdk / 'xdk_pdb.h'} {xdk / 'xdk_d3d8.h'}",
               description=f"{label} SHARED $out")
    else:
        n.rule(name=f"{prefix}_vulkan_copy", command="cp $in $out", description=f"{label} SHARED $out")
        n.rule(name=f"{prefix}_vulkan_xdk_enums",
               command=(f"(sed -n '/^\\/\\* ---------- enumerations/,/^\\/\\* ---------- structures and unions/p' "
                        f"{xdk / 'xdk_pdb.h'} | sed '$$d' && "
                        f"grep -E '^#define D3D(FORMAT|SIZE|TEXTURE)_' {xdk / 'xdk_d3d8.h'}) > $out"),
               description=f"{label} SHARED $out")
    shared_copies: List[Path] = []
    shared_names = VULKAN_SHARED_SOURCES + (VULKAN_DECODE_SOURCES if texture_decoding else [])
    for name in shared_names:
        n.build(outputs=shared_dir / name, rule=f"{prefix}_vulkan_copy", inputs=LINUX_DIR / "src" / name)
        shared_copies.append(shared_dir / name)
    n.build(outputs=shared_dir / "platform.h", rule=f"{prefix}_vulkan_copy",
            inputs=VULKAN_DIR / "xgpu_vulkan_platform.h")
    if vr:
        n.build(outputs=shared_dir / "port_config.h", rule=f"{prefix}_vulkan_copy",
                inputs=VULKAN_DIR / "xgpu_vulkan_port_config.h")
        shared_copies.append(shared_dir / "port_config.h")
    n.build(outputs=shared_dir / "xdk_enums.h", rule=f"{prefix}_vulkan_xdk_enums",
            inputs=[xdk / "xdk_pdb.h", xdk / "xdk_d3d8.h"])
    shared_copies += [shared_dir / "platform.h", shared_dir / "xdk_enums.h", lt_shaders(n, prefix, label, shared_dir)]
    vulkan_cflags = f"-I{shared_dir} -I{VULKAN_DIR} -I{vulkan_headers} {host_cflags}"
    if astc_cxx:
        vulkan_cflags += f" -DHALO_ASTC=1 -I{ASTC_DIR}"
    vulkan_sources = [shared_dir / name for name in shared_names if name.endswith(".c")]
    vr_sources = {"host_vulkan_vr.c", "xgpu_vulkan_vr_shaders.c"}
    vulkan_sources += sorted(source for source in VULKAN_DIR.glob("*.c")
                             if not source.name.startswith("guest_") and (vr or source.name not in vr_sources))
    if vr:
        vulkan_sources += VR_STREAM_SOURCES
    for source in vulkan_sources:
        obj = host_obj_dir / "vulkan" / (source.name + ".o")
        n.build(outputs=obj, rule=host_cc, inputs=source, order_only=shared_copies,
                variables={"cflags": vulkan_cflags})
        host_objects.append(obj)
    if astc_cxx:
        astc_cxx_flags = " ".join(["-g", "-fPIC", *ASTC_CXX_FLAGS])
        for source in ASTC_HOST_SOURCES:
            obj = host_obj_dir / "astc" / (source.name + ".o")
            n.build(outputs=obj, rule=host_cc, inputs=source, variables={"cflags": host_cflags})
            host_objects.append(obj)
        for source in ASTC_HOST_CXX_SOURCES:
            obj = host_obj_dir / "astc" / (source.name + ".o")
            n.build(outputs=obj, rule=astc_cxx, inputs=source,
                    variables={"cflags": f"{astc_cxx_flags} -Wall -I{ASTC_DIR}"})
            host_objects.append(obj)
        for source in astc_encoder_sources():
            obj = host_obj_dir / "astc" / (source.name + ".o")
            n.build(outputs=obj, rule=astc_cxx, inputs=source, variables={"cflags": f"{astc_cxx_flags} -w"})
            host_objects.append(obj)
    return host_objects
