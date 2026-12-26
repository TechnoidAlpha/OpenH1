#!/usr/bin/env python3
"""Build the ray-traced lighting's kernels for Vulkan (port/linux/vulkan/xgpu_vulkan_lt.c, xgpu_vulkan_lt2.c).

The build makes port/linux/vulkan/lt's SPIR-V (tools/vulkan_build.py: build/<build>/host/shared/lt/
xgpu_vulkan_lt_shaders.inc, which xgpu_vulkan_lt.c includes: the game needs no shader compiler), so the file is not
kept in the tree and parallel changes to the GLSL never clash on it:
    python3 tools/vulkan_lt_shaders.py --out <file> [--depfile <file>] [--glslang <glslangValidator>]
    python3 tools/vulkan_lt_shaders.py --check      # every kernel compiles (and passes spirv-val, when it is here)
The build compiles with its one pinned glslang (--glslang: tools/vulkan_build.py's, made from its source by the build
on Linux and macOS, never the computer's own). Run by hand, the compiler is GLSLANG_VALIDATOR, else that pinned one
when a build has made it, else the PATH's glslangValidator. --check also has spirv-val check each kernel when it is on
the PATH (the build does not: an older spirv-val than the pinned glslang refuses newer SPIR-V).

The ray-traced lighting, lt2 (xgpu_vulkan_lt2.c, docs/lt2.md): every lt/lt2_*.comp, .frag and .vert, found by name
(LT2_KERNELS). Around it (xgpu_vulkan_lt.c): the material pass's lt/material_draw.frag, the compose's lt/compose.frag
over lt/e1.vert's triangle, and the sky map's lt/sky.frag (xgpu_vulkan_lt_sky.c).
The alpha-tested triangles' opacity micromaps (xgpu_vulkan_rt.c): lt/omm.comp and its windows' lt/omm_windows.comp,
compute kernels.
The ray-traced scene's instances written on the GPU (xgpu_vulkan_rt.c): lt/instances.comp, a compute kernel.
The emitters' list (xgpu_vulkan_rt.c's rt_emitters_gpu_make; lt2's bake): lt/emitters.comp, a compute kernel.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading

ROOT = Path(__file__).resolve().parents[1]
FOLDER = ROOT / "port/linux/vulkan/lt"
PT_FOLDER = ROOT / "port/linux/vulkan/pt"
# (the build's output, which the tree no longer keeps: a copy left beside the GLSL would be the one
# xgpu_vulkan_lt.c's quoted include finds first)
STALE = FOLDER / "xgpu_vulkan_lt_shaders.inc"
STALE_GRAPH = FOLDER / "xgpu_vulkan_lt_graph.inc"
DEFAULT_OUTPUT = ROOT / "build/lt/xgpu_vulkan_lt_shaders.inc"
# (the compiler: --glslang, else GLSLANG_VALIDATOR, else the build's pinned one (tools/vulkan_build.py's
# GLSLANG_BINARY) when it is made, else the PATH's)
sys.path.insert(0, str(ROOT))
from tools import pt_reflect  # noqa: E402
from tools.vulkan_build import GLSLANG_BINARY  # noqa: E402
PINNED = ROOT / GLSLANG_BINARY
GLSLANG = os.environ.get("GLSLANG_VALIDATOR") or (str(PINNED) if PINNED.is_file() else "glslangValidator")
# (the array's name, the source, its defines)
KERNELS = [("lt_e1_vertex_spirv", "e1.vert", []),
           # (the engine's material pass: xgpu_vulkan_stream.c's material_draw, ~/dev/rt2-material-pass.md M1b)
           ("lt_material_draw_spirv", "material_draw.frag", []),
           ("lt_material_draw_model_spirv", "material_draw.frag", ["MODEL"]),
           ("lt_material_draw_opaque_spirv", "material_draw.frag", ["OPAQUE"]),
           ("lt_material_draw_model_opaque_spirv", "material_draw.frag", ["MODEL", "OPAQUE"]),
           # (and with the check's outputs, HALO_LT_MATERIAL_CHECK: its attachments bound)
           ("lt_material_draw_check_spirv", "material_draw.frag", ["CHECK"]),
           ("lt_material_draw_model_check_spirv", "material_draw.frag", ["MODEL", "CHECK"]),
           # (the light applied once, M3: xgpu_vulkan_lt.c's xgpu_vulkan_lt_compose)
           ("lt_compose_spirv", "compose.frag", []),
           ("lt_compose_pt_spirv", "compose_pt.frag", []),
           # (the sky map: xgpu_vulkan_lt_sky.c)
           ("lt_sky_spirv", "sky.frag", []),
           # (4K procedural atmospheric sky planets & moons: xgpu_vulkan_stream.c)
           ("lt_sky_planet_spirv", "sky_planet.frag", []),
           ("lt_sky_planet_bake_spirv", "sky_planet.frag", ["SKY_PLANET_BAKE"]),
           ("lt_sky_planet_sample_spirv", "sky_planet.frag", ["SKY_PLANET_SAMPLE"]),
           # (4K procedural path-traced wet blood puddles: xgpu_vulkan_stream.c)
           ("lt_decal_blood_spirv", "decal_blood.frag", []),
           # (Track 4 unified GPU PBR surface derivation baker: xgpu_vulkan_surface_synth.c)
           ("lt_surface_bake_spirv", "surface_bake.frag", []),
           # (the alpha-tested triangles' opacity micromaps: xgpu_vulkan_rt.c's rt_omm_*)
           ("lt_omm_spirv", "omm.comp", []),
           # (its windows, found once for each map and alpha reference: lt/omm_windows.comp)
           ("lt_omm_windows_spirv", "omm_windows.comp", []),
           # (the ray-traced scene's instances written on the GPU: xgpu_vulkan_rt.c's rt_instances_*)
           ("lt_instances_spirv", "instances.comp", []),
           # (the emitters' list: xgpu_vulkan_rt.c's rt_emitters_gpu_make)
           ("lt_emitters_spirv", "emitters.comp", []),
           # (GPU bone interpolation for skinned meshes: xgpu_vulkan_rt.c's rt_skin)
           ("lt_rt_bone_interp_spirv", "rt_bone_interp.comp", [])]
# (the new lighting pipeline's kernels, lt2 (xgpu_vulkan_lt2.h, docs/lt2.md): every lt/lt2_*.frag, .comp and .vert, found
# by name so that a lane adds a kernel without editing this list; includes lt2_smaa_*.comp for tile-culled compute SMAA
# and Track 4 Pillar #1B surface synth compute kernels lt2_surface_mip_toksvig.comp & lt2_surface_bake_human.comp;
# built in as lt2_kernels[], which xgpu_vulkan_lt2_kernel looks up by its source's name)
RT_SUFFIXES = (".rgen", ".rchit", ".rahit", ".rmiss")
# Hybrid-only lighting compute shaders excluded from the default pure-PT build
# (set HALO_BUILD_HYBRID=1 to include them). Kept in default PT builds:
#   - lt2_bake_lamp_covers.comp, lt2_glow_measure.comp, lt2_bake_object_glow.comp,
#     lt2_bake_glow_draw.comp (live PT emitter / glow measurement)
#   - lt2_vis.comp, lt2_bake_near.comp (Photo Mode & HALO_PT_REFERENCE via lt2_pt.comp)
HYBRID_ONLY_KERNELS = frozenset({
    "lt2_bake.comp",
    "lt2_bake_alpha.comp",
    "lt2_bake_audit.comp",
    "lt2_bake_clear.comp",
    "lt2_bake_freeze.comp",
    "lt2_bake_pack.comp",
    "lt2_bake_power.comp",
    "lt2_bake_smooth.comp",
    "lt2_bake_stitch.comp",
    "lt2_bake_unpack.comp",
    "lt2_still.comp",
    "lt2_direct.comp",
    "lt2_direct_sun.comp",
    "lt2_final.comp",
    "lt2_movers.comp",
    "lt2_movers_debug.comp",
    "lt2_movers_shapes.comp",
    "lt2_reflect_trace.comp",
    "lt2_reflect_scales.comp",
    "lt2_probes_fill.comp",
})
BUILD_HYBRID = os.environ.get("HALO_BUILD_HYBRID") == "1"
SURFACE_SYNTH_LT2_KERNELS = (
    ("lt2_surface_mip_toksvig_comp_spirv", "lt2_surface_mip_toksvig.comp", []),
    ("lt2_surface_bake_human_comp_spirv", "lt2_surface_bake_human.comp", []),
    ("lt2_surface_bake_chief_comp_spirv", "lt2_surface_bake_chief.comp", []),
    ("lt2_surface_bake_elite_comp_spirv", "lt2_surface_bake_elite.comp", []),
    ("lt2_surface_bake_grunt_comp_spirv", "lt2_surface_bake_grunt.comp", []),
    ("lt2_surface_bake_spirit_comp_spirv", "lt2_surface_bake_spirit.comp", []),
    ("lt2_surface_bake_flood_comp_spirv", "lt2_surface_bake_flood.comp", []),
    ("lt2_surface_bake_hunter_comp_spirv", "lt2_surface_bake_hunter.comp", []),
    ("lt2_surface_bake_cov_weapons_comp_spirv", "lt2_surface_bake_cov_weapons.comp", []),
    ("lt2_surface_bake_fp_ar_comp_spirv", "lt2_surface_bake_fp_ar.comp", []),
    ("lt2_surface_bake_forerunner_comp_spirv", "lt2_surface_bake_forerunner.comp", []),
    ("lt2_surface_bake_flood_forms_comp_spirv", "lt2_surface_bake_flood_forms.comp", []),
    ("lt2_surface_bake_captain_comp_spirv", "lt2_surface_bake_captain.comp", []),
    ("lt2_surface_bake_lifepod_comp_spirv", "lt2_surface_bake_lifepod.comp", []),
    ("lt2_surface_bake_cov_gear_comp_spirv", "lt2_surface_bake_cov_gear.comp", []),
    ("lt2_surface_bake_fp_hands_comp_spirv", "lt2_surface_bake_fp_hands.comp", []),
    ("lt2_surface_bake_magnum_comp_spirv", "lt2_surface_bake_magnum.comp", []),
    ("lt2_surface_bake_unsc_arsenal_comp_spirv", "lt2_surface_bake_unsc_arsenal.comp", []),
    ("lt2_surface_bake_specials_comp_spirv", "lt2_surface_bake_specials.comp", []),
    ("lt2_surface_bake_objectives_comp_spirv", "lt2_surface_bake_objectives.comp", []),
    ("lt2_surface_bake_landmarks_comp_spirv", "lt2_surface_bake_landmarks.comp", []),
    ("lt2_surface_bake_ship_interiors_comp_spirv", "lt2_surface_bake_ship_interiors.comp", []),
    ("lt2_surface_bake_finale_comp_spirv", "lt2_surface_bake_finale.comp", []),
    ("lt2_surface_bake_unsc_bsp_comp_spirv", "lt2_surface_bake_unsc_bsp.comp", []),
    ("lt2_surface_bake_bsp_cad_comp_spirv", "lt2_surface_bake_bsp_cad.comp", []),
    ("lt2_surface_reconstruct_comp_spirv", "lt2_surface_reconstruct.comp", []),
)
LT2_KERNELS = [(f"{path.stem}_{path.suffix[1:]}_spirv", path.name, [])
               for path in sorted(FOLDER.glob("lt2_*"))
               if path.suffix in (".frag", ".comp", ".vert", *RT_SUFFIXES)
               and (BUILD_HYBRID or path.name not in HYBRID_ONLY_KERNELS)]
for _synth_entry in SURFACE_SYNTH_LT2_KERNELS:
    if _synth_entry not in LT2_KERNELS:
        LT2_KERNELS.append(_synth_entry)
LT2_KERNELS.extend([("lt2_pt_wf_trace_posfetch_comp_spirv", "lt2_pt_wf_trace.comp", ["LT_POS_FETCH"]),
                    ("lt2_pt_wf_di_shade_unified_decoupled_comp_spirv", "lt2_pt_wf_di_shade_unified.comp", ["WF_DECOUPLED_VIS"])])
_INCLUDE_RE = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.MULTILINE)
_RQ_PROCEED_FIRST_RE = re.compile(r'\bLT_RQ_PROCEED_FIRST\b')


def uses_rq_proceed_first(source: Path) -> bool:
    """True when source or any transitively #include'd header references LT_RQ_PROCEED_FIRST."""
    visited: set[Path] = set()
    stack: list[Path] = [source]
    while stack:
        path = stack.pop()
        try:
            resolved = path.resolve()
        except OSError:
            continue
        if resolved in visited or not resolved.is_file():
            continue
        visited.add(resolved)
        content = resolved.read_text(encoding="utf-8", errors="replace")
        if _RQ_PROCEED_FIRST_RE.search(content):
            return True
        for match in _INCLUDE_RE.finditer(content):
            inc_name = match.group(1)
            for base in (resolved.parent, FOLDER, PT_FOLDER):
                cand = base / inc_name
                if cand.is_file():
                    stack.append(cand)
                    break
    return False


# (and each one's RADV form, <name>_radv: lt2_common.glsl's LT2_RAY_WALK with its proceed ahead of its initialize
# (LT_RQ_PROCEED_FIRST), as RADV's lowering of ray queries reads a freed initialize otherwise (Mesa 26.3.1's
# radv_nir_lower_ray_queries.c, lower_rq_proceed); xgpu_vulkan_lt.c takes them on RADV alone, and a reload's names are
# the plain set's; kernels that never reference LT_RQ_PROCEED_FIRST skip the redundant RADV compile and alias plain)
LT2_RADV_KERNELS = [(name.replace("_spirv", "_radv_spirv"), source, [*defines, "LT_RQ_PROCEED_FIRST"])
                    for name, source, defines in LT2_KERNELS
                    if not source.endswith(RT_SUFFIXES) and uses_rq_proceed_first(FOLDER / source)]


def kernel_name(source: str, defines=()) -> str:
    """the kernel's name in the backend (xgpu_vulkan_lt_kernel's; a reload's <name>.spv): its source's, a variant's
    with its defines (material_draw.frag's MODEL: material_draw_model.frag; CHECK: material_draw_check.frag; both:
    material_draw_model_check.frag)"""
    stem, dot, suffix = source.rpartition(".")
    if "MODEL" in defines:
        stem += "_model"
    if "OPAQUE" in defines:
        stem += "_opaque"
    if "SKY_PLANET_BAKE" in defines:
        stem += "_bake"
    if "SKY_PLANET_SAMPLE" in defines:
        stem += "_sample"
    if "CHECK" in defines:
        stem += "_check"
    if "LT_POS_FETCH" in defines:
        stem += "_posfetch"
    if "WF_DECOUPLED_VIS" in defines:
        stem += "_decoupled"
    return stem + dot + suffix


_GLSLANG_OPT_LOCK = threading.Lock()
_GLSLANG_OPT_CACHE: dict[str, bool] = {}
_WARNED_UNOPT = False


def _glslang_supports_opt(compiler: str) -> bool:
    """True when glslang was built with SPIRV-Tools-opt linked in (e.g. Khronos release binaries)."""
    with _GLSLANG_OPT_LOCK:
        cached = _GLSLANG_OPT_CACHE.get(compiler)
        if cached is not None:
            return cached
    with tempfile.TemporaryDirectory() as folder:
        src = Path(folder) / "probe.comp"
        out = Path(folder) / "probe.spv"
        src.write_text("#version 460\nlayout(local_size_x = 1) in;\nvoid main() {}\n", encoding="utf-8")
        try:
            probe = subprocess.run(
                [compiler, "-V", "-O", "--target-env", "vulkan1.2", "-o", str(out), str(src)],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            )
            supported = probe.returncode == 0 and out.is_file()
        except OSError:
            supported = False
    with _GLSLANG_OPT_LOCK:
        _GLSLANG_OPT_CACHE[compiler] = supported
    return supported


def spirv(source: Path, defines=(), glslang=None, validate=True) -> bytes:
    """the kernel's SPIR-V (checked by spirv-val when validate and it is on the PATH); a GLSL error prints
    glslang's lines and raises CalledProcessError"""
    global _WARNED_UNOPT
    with tempfile.TemporaryDirectory() as folder:
        output = Path(folder) / "out.spv"
        # (Vulkan 1.2's SPIR-V 1.5 for ray queries; Vulkan 1.3 / SPIR-V 1.6 for NVIDIA SER .rgen)
        compiler = glslang or GLSLANG
        stage = []
        target_env = "vulkan1.3" if source.suffix in RT_SUFFIXES else "vulkan1.2"
        want_opt = not os.environ.get("HALO_NO_SPIRV_OPT")
        # Wave 68 / Windows NV compiler fix: optimize LT2 SPIR-V (inlining, SROA on PbrEvalContext /
        # PtVertex / WfUnifiedEval, dead-branch/CSE) identically on every platform. Prefer glslang's
        # built-in SPIRV-Tools-opt (-O, linked into Khronos Windows release binaries, bit-for-bit
        # identical to spirv-opt -O and supports SER/OMM), falling back to external spirv-opt when
        # glslang was built with -DENABLE_OPT=OFF.
        use_glslang_opt = want_opt and _glslang_supports_opt(compiler)
        opt_flags = ["-O"] if use_glslang_opt else []
        made = subprocess.run([compiler, "-V", *opt_flags, *stage, "--target-env", target_env, f"-I{PT_FOLDER}",
                               *[f"-D{d}" for d in defines], "-o", str(output), str(source)],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if made.returncode:
            sys.stderr.write(made.stdout)
            raise subprocess.CalledProcessError(made.returncode, made.args, made.stdout)
        if want_opt and not use_glslang_opt:
            if shutil.which("spirv-opt"):
                opt_out = Path(folder) / "opt.spv"
                opt = subprocess.run(["spirv-opt", "-O", "--target-env=" + target_env, str(output), "-o", str(opt_out)],
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                if opt.returncode == 0:
                    output = opt_out
                elif "Invalid capability operand" not in opt.stdout:
                    sys.stderr.write(opt.stdout)
                    raise subprocess.CalledProcessError(opt.returncode, opt.args, opt.stdout)
            else:
                with _GLSLANG_OPT_LOCK:
                    if not _WARNED_UNOPT:
                        _WARNED_UNOPT = True
                        sys.stderr.write("tools/vulkan_lt_shaders.py: warning: neither glslang -O nor spirv-opt is "
                                         "available; emitting unoptimized SPIR-V\n")
        if validate and shutil.which("spirv-val"):
            subprocess.run(["spirv-val", "--target-env", target_env, str(output)], check=True)
        return output.read_bytes()


def build_outputs(glslang=None, validate=True) -> tuple[str, str, int]:
    """Compile all kernels and reflect LT2 compute SPIR-V into (shaders_inc, graph_inc, hazard_count)."""
    lines = [
        "/*",
        "XGPU_VULKAN_LT_SHADERS.INC",
        "",
        "Made by the build (tools/vulkan_lt_shaders.py): the SPIR-V of the light-transport",
        "kernels (xgpu_vulkan_lt.c) from the GLSL in port/linux/vulkan/lt. Not kept in the tree.",
        "*/",
        "",
    ]
    all_kernels = KERNELS + LT2_KERNELS + LT2_RADV_KERNELS
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 8) as pool:
        made = list(pool.map(lambda kernel: spirv(FOLDER / kernel[1], kernel[2], glslang, validate),
                             all_kernels))
    n_plain = len(KERNELS) + len(LT2_KERNELS)
    plain_by_name = {name: words for (name, _, _), words in zip(all_kernels[:n_plain], made[:n_plain])}
    emitted_radv: set[str] = set()
    for idx, ((name, _, _), words) in enumerate(zip(all_kernels, made)):
        if idx >= n_plain:
            plain_name = name.removesuffix("_radv_spirv") + "_spirv"
            if plain_by_name.get(plain_name) == words:
                continue
            emitted_radv.add(name)
        values = struct.unpack(f"<{len(words) // 4}I", words)
        lines.append(f"static const uint32_t {name}[{len(values)}] = {{")
        for start in range(0, len(values), 8):
            lines.append("\t" + ", ".join(f"0x{value:08x}" for value in values[start:start + 8]) + ",")
        lines += ["};", ""]
    # (lt2's kernels by their sources' names: xgpu_vulkan_lt2.c's xgpu_vulkan_lt2_kernel)
    lines.append("static const struct { const char *source; const uint32_t *words, *radv; size_t count, radv_count; } "
                 "lt2_kernels[] = {")
    for name, source, defines in LT2_KERNELS:
        radv_name = name.replace("_spirv", "_radv_spirv")
        radv = radv_name if radv_name in emitted_radv else name
        lines.append(f'\t{{ "{kernel_name(source, defines)}", {name}, {radv}, sizeof({name}) / sizeof(uint32_t), '
                     f'sizeof({radv}) / sizeof(uint32_t) }},')
    lines += ["\t{ NULL, NULL, NULL, 0, 0 }", "};", ""]

    # Reflect the already-compiled LT2 compute SPIR-V into xgpu_vulkan_lt_graph.inc (zero extra build rules).
    lt2_compiled = {
        kernel_name(source, defines): plain_by_name[name]
        for name, source, defines in LT2_KERNELS
        if source.endswith(".comp")
    }
    graph_inc, entries, _ = pt_reflect.generate_lt_graph_inc(lt2_compiled)
    return "\n".join(lines), graph_inc, len(entries)


def text(glslang=None, validate=True) -> str:
    return build_outputs(glslang, validate)[0]


def depfile_text(output: str) -> str:
    """the output's sources, for ninja: every GLSL file of the kernels' folder (the includes among them), this script
    (read when the build runs, so a new include is in the next build's list), and the folder itself: the lt2
    kernels are found by name (LT2_KERNELS' glob), so a new lt/lt2_*.comp is no file of the last build's list, and only
    the folder's own time, which a file added or removed changes, makes the next build run this again"""
    def escaped(path):
        return str(path).replace(os.sep, "/").replace("$", "$$").replace(" ", "\\ ").replace("#", "\\#")
    sources = sorted(path for path in FOLDER.iterdir()
                     if path.suffix in (".frag", ".vert", ".comp", *RT_SUFFIXES, ".glsl", ".h"))
    pt_deps = []
    if PT_FOLDER.is_dir():
        pt_slots = PT_FOLDER / "pt_slots.h"
        if pt_slots.is_file():
            pt_deps.append(pt_slots)
        pt_deps.append(PT_FOLDER)
    # (the output as the build named it; the sources relative to where it runs, the checkout)
    reflect_script = Path(__file__).with_name("pt_reflect.py")
    return f"{escaped(output)}: " + " ".join(
        escaped(os.path.relpath(path)) for path in [*sources, FOLDER, *pt_deps, Path(__file__), reflect_script]
    ) + "\n"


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
    parser.add_argument("--radv", action="store_true",
                        help="with --spv: lt2's kernels in their RADV forms (LT_RQ_PROCEED_FIRST) under the plain "
                             "names, for a reload on a RADV device (its build takes the RADV forms; the plain ones' "
                             "ray queries crash its pipeline compilers)")
    parser.add_argument("--missing", action="store_true",
                        help="(the build's rule when configure.py had no glslangValidator) say so and fail")
    args = parser.parse_args()
    if args.missing:
        print("tools/vulkan_lt_shaders.py: no glslang for the light-transport kernels: configure.py fetches its "
              "pinned one (tools/vulkan_build.py; it needs to be online once, and git, CMake and a C++ compiler "
              "outside Windows): run configure.py again", file=sys.stderr)
        return 1
    for stale in (STALE, STALE_GRAPH):
        if stale.exists():
            print(f"tools/vulkan_lt_shaders.py: {stale.relative_to(ROOT)} is made by the build now and not kept in the "
                  "tree (xgpu_vulkan_lt*.c would include it instead of the build's): delete it (git rm, when a merge "
                  "brought it back)", file=sys.stderr)
            return 1
    glslang = args.glslang or GLSLANG
    if not shutil.which(glslang):
        print(f"tools/vulkan_lt_shaders.py: {glslang} not found", file=sys.stderr)
        return 1
    if args.spv:
        args.spv.mkdir(parents=True, exist_ok=True)
        if args.radv:
            radv_by_plain = {name.removesuffix("_radv_spirv") + "_spirv": (name, source, defines)
                             for name, source, defines in LT2_RADV_KERNELS}
            lt2_spv = [radv_by_plain.get(name, (name, source, defines))
                       for name, source, defines in LT2_KERNELS]
        else:
            lt2_spv = LT2_KERNELS
        kernels = KERNELS + lt2_spv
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
        made, graph_made, hazard_count = build_outputs(glslang, validate=args.check)
    except subprocess.CalledProcessError:
        return 1
    if args.check:
        print(f"{len(KERNELS)} kernels and {len(LT2_KERNELS)} lt2 kernels compile "
              f"({len(LT2_RADV_KERNELS)} RADV variants, {hazard_count} graph hazard entries)")
        return 0
    args.out.parent.mkdir(parents=True, exist_ok=True)
    graph_out = args.out.with_name("xgpu_vulkan_lt_graph.inc")
    # (written only when it changed: with the rule's restat, an edit that leaves the SPIR-V the same rebuilds
    # nothing that includes it)
    for target, content in ((args.out, made), (graph_out, graph_made)):
        if not target.exists() or target.read_text() != content:
            partial = target.with_name(target.name + ".tmp")
            partial.write_text(content)
            partial.replace(target)
    if args.depfile:
        args.depfile.write_text(depfile_text(str(args.out)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
