#!/usr/bin/env python3
"""Build the light-transport kernels for Vulkan (port/linux/vulkan/xgpu_vulkan_lt.c).

The build makes port/linux/vulkan/lt's SPIR-V (tools/vulkan_build.py: build/<build>/host/shared/lt/
xgpu_vulkan_lt_shaders.inc, which xgpu_vulkan_lt.c includes: the game needs no shader compiler), so the file is not
kept in the tree and parallel changes to the GLSL never clash on it:
    python3 tools/vulkan_lt_shaders.py --out <file> [--depfile <file>] [--glslang <glslangValidator>]
    python3 tools/vulkan_lt_shaders.py --check      # every kernel compiles (and passes spirv-val, when it is here)
The build compiles with its one pinned glslang (--glslang: tools/vulkan_build.py's, made from its source by the build
on Linux and macOS, never the computer's own). Run by hand, the compiler is GLSLANG_VALIDATOR, else that pinned one
when a build has made it, else the PATH's glslangValidator. --check also has spirv-val check each kernel when it is on
the PATH (the build does not: an older spirv-val than the pinned glslang refuses newer SPIR-V).

The lighting at a reduced resolution (xgpu_vulkan_lt.c's lt_scaled): lt/scale.frag's DOWN and UP.
E1/E2 (the flashlight's direct light, accumulated by count): lt/e1.vert, a triangle over the window, and lt/e1.frag.
W3, the denoiser (xgpu_vulkan_denoise.c): lt/denoise_gradient.frag, denoise_temporal.frag, denoise_guide.frag (and
its FOLD) and denoise_atrous.frag (and its PAIR and FINAL, lt/denoise_pair.glsl),
with lt/denoise_common.glsl and lt/gradient_pixel.glsl included.
The indirect light and reflections (xgpu_vulkan_lt_indirect.c): lt/e1.frag again with LT_INDIRECT (its lights' functions,
lt/indirect.glsl's main, lt/indirect_cache.glsl's cells), and with LT_PART_GRID, _BOUNCE, _SPECULAR, _CACHE each of
its modes that light hits alone (e1_indirect_<part>.frag).
The unified direct light (the default; HALO_LT_DI=old off): lt/e1.frag again with LT_DI (lt/di.glsl's main).
The alpha-tested triangles' opacity micromaps (xgpu_vulkan_rt.c): lt/omm.comp and its windows' lt/omm_windows.comp,
compute kernels.
The ray-traced scene's instances written on the GPU (xgpu_vulkan_rt.c): lt/instances.comp, a compute kernel.
The light tree's emitters' list (xgpu_vulkan_rt.c's rt_emitters_gpu_make): lt/emitters.comp, a compute kernel.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FOLDER = ROOT / "port/linux/vulkan/lt"
# (the build's output, which the tree no longer keeps: a copy left beside the GLSL would be the one
# xgpu_vulkan_lt.c's quoted include finds first)
STALE = FOLDER / "xgpu_vulkan_lt_shaders.inc"
DEFAULT_OUTPUT = ROOT / "build/lt/xgpu_vulkan_lt_shaders.inc"
# (the compiler: --glslang, else GLSLANG_VALIDATOR, else the build's pinned one (tools/vulkan_build.py's
# GLSLANG_BINARY) when it is made, else the PATH's)
sys.path.insert(0, str(ROOT))
from tools.vulkan_build import GLSLANG_BINARY  # noqa: E402
PINNED = ROOT / GLSLANG_BINARY
GLSLANG = os.environ.get("GLSLANG_VALIDATOR") or (str(PINNED) if PINNED.is_file() else "glslangValidator")
# (the array's name, the source, its defines)
KERNELS = [("lt_e1_vertex_spirv", "e1.vert", []), ("lt_e1_spirv", "e1.frag", []),
           ("lt_denoise_gradient_spirv", "denoise_gradient.frag", []),
           ("lt_denoise_temporal_spirv", "denoise_temporal.frag", []),
           # (the workbench's view of the temporal stage: xgpu_vulkan_denoise.c's HALO_LT_DENOISE_PROBE)
           ("lt_denoise_temporal_probe_spirv", "denoise_temporal.frag", ["PROBE"]),
           ("lt_denoise_atrous_spirv", "denoise_atrous.frag", []),
           ("lt_denoise_atrous_pair_spirv", "denoise_atrous.frag", ["PAIR"]),
           ("lt_denoise_atrous_final_spirv", "denoise_atrous.frag", ["FINAL"]), ("lt_denoise_guide_spirv", "denoise_guide.frag", []),
           ("lt_denoise_guide_fold_spirv", "denoise_guide.frag", ["FOLD"]),
           ("lt_indirect_spirv", "e1.frag", ["LT_INDIRECT"]),
           # (its parts that light hits, a kernel each: lt/indirect.glsl's LT_PART_*, xgpu_vulkan_lt_indirect.c's
           # indirect_kernel)
           ("lt_indirect_grid_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_GRID"]),
           ("lt_indirect_bounce_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_BOUNCE"]),
           # (the bounce as a ray-tracing pipeline's raygen shader, its threads reordered by their hits where the device
           # has VK_NV_ray_tracing_invocation_reorder: lt/indirect.glsl's LT_RAYGEN and LT_REORDER, xgpu_vulkan.c's
           # xgpu_vulkan_trace)
           ("lt_indirect_bounce_raygen_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_BOUNCE", "LT_RAYGEN", "LT_REORDER"]),
           ("lt_indirect_specular_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_SPECULAR"]),
           ("lt_indirect_cache_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_CACHE"]),
           # (the light store's samples, its clearing and its checkpoint's copies: lt/store.glsl, lt/store_bake.glsl;
           # xgpu_vulkan_lt_indirect.c's indirect_store_frame)
           ("lt_indirect_store_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_STORE"]),
           # (the grid and the reflections as raygen kernels too, without the reorder, which slows them:
           # xgpu_vulkan_lt_indirect.c's indirect_launch)
           ("lt_indirect_grid_raygen_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_GRID", "LT_RAYGEN"]),
           ("lt_indirect_specular_raygen_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_SPECULAR", "LT_RAYGEN"]),
           # (the grid's cells sorted into work lists, then each list lit in full waves by launches whose counts the
           # GPU writes: lt/indirect.glsl's LT_GRID_MARK and LT_GRID_LIST, xgpu_vulkan_lt_indirect.c's
           # indirect_grid_listed)
           ("lt_indirect_grid_mark_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_GRID", "LT_RAYGEN", "LT_GRID_MARK"]),
           ("lt_indirect_grid_list_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_GRID", "LT_RAYGEN", "LT_GRID_LIST"]),
           # (the same parts reading the light store where it is on (HALO_LT_STORE=1): their hits tagged with its
           # triangle, lt/indirect.glsl's STORE_READ; off, the kernels above, as before it)
           ("lt_indirect_grid_store_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_GRID", "STORE_READ"]),
           ("lt_indirect_bounce_store_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_BOUNCE", "STORE_READ"]),
           ("lt_indirect_specular_store_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_SPECULAR", "STORE_READ"]),
           ("lt_indirect_grid_store_raygen_spirv", "e1.frag",
            ["LT_INDIRECT", "LT_PART_GRID", "STORE_READ", "LT_RAYGEN"]),
           ("lt_indirect_grid_store_list_spirv", "e1.frag",
            ["LT_INDIRECT", "LT_PART_GRID", "STORE_READ", "LT_RAYGEN", "LT_GRID_LIST"]),
           ("lt_indirect_bounce_store_raygen_spirv", "e1.frag",
            ["LT_INDIRECT", "LT_PART_BOUNCE", "STORE_READ", "LT_RAYGEN", "LT_REORDER"]),
           ("lt_indirect_specular_store_raygen_spirv", "e1.frag",
            ["LT_INDIRECT", "LT_PART_SPECULAR", "STORE_READ", "LT_RAYGEN"]),
           # (the ReSTIR GI combine where the store is on: the pixels its gather layer lights as the bounce wrote them,
           # lt/indirect.glsl's STORE_COMBINE; off, e1_indirect.frag's, as before it)
           ("lt_indirect_combine_store_spirv", "e1.frag", ["LT_INDIRECT", "STORE_COMBINE"]),
           # (the same where the device adds floats atomically: xgpu_vulkan_lt_indirect.c's, lt/indirect_cache.glsl's
           # cache_add)
           ("lt_indirect_cache_atomic_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_CACHE", "CACHE_FLOAT_ATOMICS"]),
           # (the radiance cache's update for the light store's paths, the dynamic lights alone at its hits:
           # lt/indirect.glsl's STORE_PATHS, xgpu_vulkan_lt_indirect.c's indirect_cache_frame)
           ("lt_indirect_cache_paths_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_CACHE", "STORE_PATHS"]),
           # (the others' update where the store is on, the still world's surface paths left to the above:
           # STORE_SPLIT; off, the update is the plain kernel's, as before the store)
           ("lt_indirect_cache_split_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_CACHE", "STORE_SPLIT"]),
           ("lt_indirect_cache_split_atomic_spirv", "e1.frag",
            ["LT_INDIRECT", "LT_PART_CACHE", "STORE_SPLIT", "CACHE_FLOAT_ATOMICS"]),
           ("lt_indirect_cache_paths_atomic_spirv", "e1.frag",
            ["LT_INDIRECT", "LT_PART_CACHE", "STORE_PATHS", "CACHE_FLOAT_ATOMICS"]),
           # (the parts with the old samplers at their hits, HALO_LT_DI=old's (comparing): lt/di.glsl's di_hit_on is
           # known when a part is built, LT_HIT_OLD; drawn, never launched: xgpu_vulkan_lt_indirect.c's indirect_kernel)
           ("lt_indirect_grid_old_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_GRID", "LT_HIT_OLD"]),
           ("lt_indirect_bounce_old_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_BOUNCE", "LT_HIT_OLD"]),
           ("lt_indirect_specular_old_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_SPECULAR", "LT_HIT_OLD"]),
           ("lt_indirect_cache_old_spirv", "e1.frag", ["LT_INDIRECT", "LT_PART_CACHE", "LT_HIT_OLD"]),
           # (the unified direct light, the default; HALO_LT_DI=old off: lt/di.glsl's main)
           ("lt_e1_di_spirv", "e1.frag", ["LT_DI"]),
           # (its reservoirs' draws: lt/di.glsl's LT_DI_RESERVOIR)
           ("lt_e1_di_reservoir_spirv", "e1.frag", ["LT_DI", "LT_DI_RESERVOIR"]),
           # (the level's light sources' reservoirs alone; the main draw with RIS: lt/di.glsl's LT_DI_LEVEL, LT_DI_RIS)
           ("lt_e1_di_reservoir_level_spirv", "e1.frag", ["LT_DI", "LT_DI_RESERVOIR", "LT_DI_LEVEL"]),
           ("lt_e1_di_ris_spirv", "e1.frag", ["LT_DI", "LT_DI_RIS"]),
           # (the reservoirs' draws launched as raygen kernels where the device has them: lt/di.glsl's LT_DI_LAUNCH,
           # xgpu_vulkan_lt.c's lt_reservoir_draw)
           ("lt_e1_di_reservoir_raygen_spirv", "e1.frag", ["LT_DI", "LT_DI_RESERVOIR", "LT_DI_LAUNCH"]),
           ("lt_e1_di_reservoir_level_raygen_spirv", "e1.frag", ["LT_DI", "LT_DI_RESERVOIR", "LT_DI_LEVEL", "LT_DI_LAUNCH"]),
           # (its main draw as two raygen kernels where the device has them, the shading and its rays: lt/di.glsl's
           # LT_DI_SHADE, LT_DI_TRACE, xgpu_vulkan_lt.c's lt_di_wave)
           ("lt_e1_di_shade_spirv", "e1.frag", ["LT_DI", "LT_DI_SHADE"]),
           ("lt_e1_di_trace_spirv", "e1.frag", ["LT_DI", "LT_DI_TRACE"]),
           # (the same where the light store is on (HALO_LT_STORE=1): the structure's pixels' level light its direct
           # layer, lt/di.glsl's STORE_DIRECT; off, the kernels above, as before it)
           ("lt_e1_di_store_spirv", "e1.frag", ["LT_DI", "STORE_DIRECT"]),
           ("lt_e1_di_reservoir_level_store_spirv", "e1.frag", ["LT_DI", "LT_DI_RESERVOIR", "LT_DI_LEVEL", "STORE_DIRECT"]),
           ("lt_e1_di_reservoir_level_store_raygen_spirv", "e1.frag",
            ["LT_DI", "LT_DI_RESERVOIR", "LT_DI_LEVEL", "LT_DI_LAUNCH", "STORE_DIRECT"]),
           ("lt_e1_di_shade_store_spirv", "e1.frag", ["LT_DI", "LT_DI_SHADE", "STORE_DIRECT"]),
           # (the lighting at a reduced resolution: xgpu_vulkan_lt.c's lt_scaled)
           ("lt_scale_down_spirv", "scale.frag", ["DOWN"]), ("lt_scale_up_spirv", "scale.frag", ["UP"]),
           # (the material pass's targets at the lighting's pixels: lt_scaled)
           ("lt_scale_down_material_spirv", "scale.frag", ["DOWN", "MATERIAL"]),
           # (the engine's material pass: xgpu_vulkan_stream.c's material_draw, ~/dev/rt2-material-pass.md M1b)
           ("lt_material_draw_spirv", "material_draw.frag", []),
           ("lt_material_draw_model_spirv", "material_draw.frag", ["MODEL"]),
           # (the light applied once, M3: xgpu_vulkan_lt.c's xgpu_vulkan_lt_compose)
           ("lt_compose_spirv", "compose.frag", []),
           # (the sky map: xgpu_vulkan_lt_sky.c)
           ("lt_sky_spirv", "sky.frag", []),
           # (the alpha-tested triangles' opacity micromaps: xgpu_vulkan_rt.c's rt_omm_*)
           ("lt_omm_spirv", "omm.comp", []),
           # (its windows, found once for each map and alpha reference: lt/omm_windows.comp)
           ("lt_omm_windows_spirv", "omm_windows.comp", []),
           # (the ray-traced scene's instances written on the GPU: xgpu_vulkan_rt.c's rt_instances_*)
           ("lt_instances_spirv", "instances.comp", []),
           # (the light tree's emitters' list: xgpu_vulkan_rt.c's rt_emitters_gpu_make)
           ("lt_emitters_spirv", "emitters.comp", [])]
# (the ray-query kernels' RADV set, <name>_radv: lt/e1.frag's RAY_WALK written with its proceed ahead of its
# initialize (LT_RQ_PROCEED_FIRST), as RADV's lowering of ray queries reads a freed initialize otherwise (Mesa 26.3.1's
# radv_nir_lower_ray_queries.c, lower_rq_proceed); xgpu_vulkan_lt.c's xgpu_vulkan_lt_kernel takes them on RADV alone.
# Not KERNELS' (the workbench's reloads and their names are the plain set's)
RADV_KERNELS = [(f"{name}_radv", source, [*defines, "LT_RQ_PROCEED_FIRST"]) for name, source, defines in KERNELS
                if source == "e1.frag"]
# (the new lighting pipeline's kernels, lt2 (xgpu_vulkan_lt2.h, docs/lt2.md): every lt/lt2_*.frag, .comp and .rgen, found
# by name so that a lane adds a kernel without editing this list; built in as lt2_kernels[], which
# xgpu_vulkan_lt2_kernel looks up by its source's name)
LT2_KERNELS = [(f"{path.stem}_{path.suffix[1:]}_spirv", path.name, [])
               for path in sorted(FOLDER.glob("lt2_*")) if path.suffix in (".frag", ".comp", ".rgen")]
# (and each one's RADV form, <name>_radv: LT_RQ_PROCEED_FIRST, lt2_common.glsl's LT2_RAY_WALK, as the old pass's RADV set)
LT2_RADV_KERNELS = [(name.replace("_spirv", "_radv_spirv"), source, ["LT_RQ_PROCEED_FIRST"])
                    for name, source, _ in LT2_KERNELS]


def kernel_name(source: str, defines=()) -> str:
    """the kernel's name in the backend (xgpu_vulkan_lt_kernel's; a reload's <name>.spv): its source's, a variant's
    with its define (e1.frag's LT_INDIRECT: e1_indirect.frag)"""
    if "LT_INDIRECT" in defines:
        for define in defines:
            if define.startswith("LT_PART_"):
                atomic = "_atomic" if "CACHE_FLOAT_ATOMICS" in defines else ""
                listed = "_mark" if "LT_GRID_MARK" in defines else "_list" if "LT_GRID_LIST" in defines else ""
                paths = "_paths" if "STORE_PATHS" in defines else "_store" if "STORE_READ" in defines else \
                    "_split" if "STORE_SPLIT" in defines else ""
                old = "_old" if "LT_HIT_OLD" in defines else ""
                stage = ".rgen" if "LT_RAYGEN" in defines else ".frag"
                return source.replace(".frag", f"_indirect_{define[8:].lower()}{paths}{atomic}{listed}{old}{stage}")
        return source.replace(".frag", "_indirect_combine_store.frag" if "STORE_COMBINE" in defines else
                              "_indirect.frag")
    if "LT_DI" in defines:
        store = "_store" if "STORE_DIRECT" in defines else ""
        for define in ("LT_DI_SHADE", "LT_DI_TRACE"):
            if define in defines:
                return source.replace(".frag", f"_di_{define[6:].lower()}{store}.rgen")
        if "LT_DI_RESERVOIR" in defines:
            stage = ".rgen" if "LT_DI_LAUNCH" in defines else ".frag"
            return source.replace(".frag", ("_di_reservoir_level" if "LT_DI_LEVEL" in defines else "_di_reservoir") +
                                  store + stage)
        return source.replace(".frag", "_di_ris.frag" if "LT_DI_RIS" in defines else f"_di{store}.frag")
    if "MODEL" in defines:
        return source.replace(".frag", "_model.frag")
    if "MATERIAL" in defines:
        return source.replace(".frag", "_down_material.frag")
    for define in ("FOLD", "PAIR", "FINAL", "PROBE", "DOWN", "UP"):
        if define in defines:
            return source.replace(".frag", f"_{define.lower()}.frag")
    return source


def spirv(source: Path, defines=(), glslang=None, validate=True) -> bytes:
    """the kernel's SPIR-V (checked by spirv-val when validate and it is on the PATH); a GLSL error prints
    glslang's lines and raises CalledProcessError"""
    with tempfile.TemporaryDirectory() as folder:
        output = Path(folder) / "out.spv"
        # (Vulkan 1.2's SPIR-V 1.5: ray queries; the backend asks for Vulkan 1.3)
        # (a raygen kernel from a .frag source: its stage named, lt/indirect.glsl's LT_RAYGEN)
        stage = ["-S", "rgen"] if {"LT_RAYGEN", "LT_DI_SHADE", "LT_DI_TRACE", "LT_DI_LAUNCH"} & set(defines) else []
        made = subprocess.run([glslang or GLSLANG, "-V", *stage, "--target-env", "vulkan1.2", *[f"-D{d}" for d in defines],
                               "-o", str(output), str(source)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              text=True)
        if made.returncode:
            sys.stderr.write(made.stdout)
            raise subprocess.CalledProcessError(made.returncode, made.args, made.stdout)
        if validate and shutil.which("spirv-val"):
            subprocess.run(["spirv-val", "--target-env", "vulkan1.2", str(output)], check=True)
        return output.read_bytes()


def text(glslang=None, validate=True) -> str:
    lines = [
        "/*",
        "XGPU_VULKAN_LT_SHADERS.INC",
        "",
        "Made by the build (tools/vulkan_lt_shaders.py): the SPIR-V of the light-transport",
        "kernels (xgpu_vulkan_lt.c) from the GLSL in port/linux/vulkan/lt. Not kept in the tree.",
        "*/",
        "",
    ]
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        made = list(pool.map(lambda kernel: spirv(FOLDER / kernel[1], kernel[2], glslang, validate),
                             KERNELS + RADV_KERNELS + LT2_KERNELS + LT2_RADV_KERNELS))
    for (name, _, _), words in zip(KERNELS + RADV_KERNELS + LT2_KERNELS + LT2_RADV_KERNELS, made):
        values = struct.unpack(f"<{len(words) // 4}I", words)
        lines.append(f"static const uint32_t {name}[{len(values)}] = {{")
        for start in range(0, len(values), 8):
            lines.append("\t" + ", ".join(f"0x{value:08x}" for value in values[start:start + 8]) + ",")
        lines += ["};", ""]
    # (lt2's kernels by their sources' names: xgpu_vulkan_lt2.c's xgpu_vulkan_lt2_kernel)
    lines.append("static const struct { const char *source; const uint32_t *words, *radv; size_t count, radv_count; } "
                 "lt2_kernels[] = {")
    for name, source, _ in LT2_KERNELS:
        radv = name.replace("_spirv", "_radv_spirv")
        lines.append(f'\t{{ "{source}", {name}, {radv}, sizeof({name}) / sizeof(uint32_t), '
                     f'sizeof({radv}) / sizeof(uint32_t) }},')
    lines += ["\t{ NULL, NULL, NULL, 0, 0 }", "};", ""]
    return "\n".join(lines)


def depfile_text(output: str) -> str:
    """the output's sources, for ninja: every GLSL file of the kernels' folder (the includes among them), this script
    (read when the build runs, so a new include is in the next build's list), and the folder itself: the lt2
    kernels are found by name (LT2_KERNELS' glob), so a new lt/lt2_*.comp is no file of the last build's list, and only
    the folder's own time, which a file added or removed changes, makes the next build run this again"""
    def escaped(path):
        return str(path).replace(os.sep, "/").replace("$", "$$").replace(" ", "\\ ").replace("#", "\\#")
    sources = sorted(path for path in FOLDER.iterdir() if path.suffix in (".frag", ".vert", ".comp", ".rgen", ".glsl"))
    # (the output as the build named it; the sources relative to where it runs, the checkout)
    return f"{escaped(output)}: " + " ".join(escaped(os.path.relpath(path)) for path in [*sources, FOLDER, Path(__file__)]) + \
        "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", type=Path, default=DEFAULT_OUTPUT,
                        help=f"the file to write (default {DEFAULT_OUTPUT.relative_to(ROOT)})")
    parser.add_argument("--depfile", type=Path, help="also write the output's sources there, for ninja")
    parser.add_argument("--glslang", help="the glslangValidator to compile with (default: GLSLANG_VALIDATOR, the "
                        "build's pinned one, the PATH's)")
    parser.add_argument("--check", action="store_true", help="only compile every kernel: fail on an error")
    parser.add_argument("--spv", type=Path, metavar="FOLDER",
                        help="instead write each kernel's SPIR-V as FOLDER/<its name>.spv, the files a reload reads "
                             "(HALO_LT_SHADER_DIR, the replay's rt_reload, debug.agent_link's reload: the plain "
                             "forms, not the RADV ones, which read the same names)")
    parser.add_argument("--missing", action="store_true",
                        help="(the build's rule when configure.py had no glslangValidator) say so and fail")
    args = parser.parse_args()
    if args.missing:
        print("tools/vulkan_lt_shaders.py: no glslang for the light-transport kernels: configure.py fetches its "
              "pinned one (tools/vulkan_build.py; it needs to be online once, and git, CMake and a C++ compiler "
              "outside Windows): run configure.py again", file=sys.stderr)
        return 1
    if STALE.exists():
        print(f"tools/vulkan_lt_shaders.py: {STALE.relative_to(ROOT)} is made by the build now and not kept in the "
              "tree (xgpu_vulkan_lt.c would include it instead of the build's): delete it (git rm, when a merge "
              "brought it back)", file=sys.stderr)
        return 1
    glslang = args.glslang or GLSLANG
    if not shutil.which(glslang):
        print(f"tools/vulkan_lt_shaders.py: {glslang} not found", file=sys.stderr)
        return 1
    if args.spv:
        args.spv.mkdir(parents=True, exist_ok=True)
        kernels = KERNELS + LT2_KERNELS
        try:
            with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
                made = list(pool.map(lambda kernel: spirv(FOLDER / kernel[1], kernel[2], glslang), kernels))
        except subprocess.CalledProcessError:
            return 1
        for (_, source, defines), words in zip(kernels, made):
            (args.spv / f"{kernel_name(source, defines)}.spv").write_bytes(words)
        print(f"{len(kernels)} kernels' SPIR-V in {args.spv}")
        return 0
    try:
        made = text(glslang, validate=args.check)
    except subprocess.CalledProcessError:
        return 1
    if args.check:
        print(f"{len(KERNELS)} light-transport kernels compile, {len(RADV_KERNELS)} of their RADV set and {len(LT2_KERNELS)} lt2 kernels")
        return 0
    args.out.parent.mkdir(parents=True, exist_ok=True)
    # (written only when it changed: with the rule's restat, an edit that leaves the SPIR-V the same rebuilds
    # nothing that includes it)
    if not args.out.exists() or args.out.read_text() != made:
        partial = args.out.with_name(args.out.name + ".tmp")
        partial.write_text(made)
        partial.replace(args.out)
    if args.depfile:
        args.depfile.write_text(depfile_text(str(args.out)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
