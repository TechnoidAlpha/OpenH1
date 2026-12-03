#!/usr/bin/env python3
"""AMD's compiler statistics of lt2's kernels, made by RADV with no AMD GPU.

Mesa's RADV compiles each kernel's compute pipeline on a fake AMD device: its
amdgpu drm-shim (libamdgpu_noop_drm_shim.so, LD_PRELOAD, AMDGPU_GPU_ID the chip)
answers the kernel driver's calls, so RADV and its compiler, ACO, run as on that
GPU, on any Linux computer. Each kernel's statistics are read back through
VK_KHR_pipeline_executable_properties (tools/radv_stats/radv_stats.c, compiled
here against the build's Vulkan headers): its VGPRs and SGPRs, what it spilled,
its scratch and LDS, and its waves (subgroups) per SIMD, the occupancy.

The kernels are tools/vulkan_lt_shaders.py's lt2 set in their RADV form
(LT_RQ_PROCEED_FIRST, as the game takes them on RADV), and their descriptor
layout is read from their own SPIR-V (each binding's set, number, type and
count; uniform buffers dynamic, as lt2's are; 256 bytes of push constants), so
a kernel with its own layout is compiled as it is made.

    python3 tools/radv_stats.py --icd ~/radv/radeon_null_icd.json \\
        --shim ~/radv/build-shim/src/amd/drm-shim/libamdgpu_noop_drm_shim.so [--gpu strix1]

--icd: a manifest for the RADV to use (an unpacked vulkan-radeon of the same
Mesa as the shim); --shim: the shim, built from Mesa's source (meson with
-Dtools=drm-shim -Dvulkan-drivers=amd, then ninja
src/amd/drm-shim/libamdgpu_noop_drm_shim.so alone). --gpu: the shim's chip
(its amdgpu_list_devices: strix1 is RDNA 3.5's gfx1150, navi31 RDNA 3's
gfx1100). --times: the kernels' measured times on AMD, "name=ms,...", which
order the table (the rest by their VGPRs). The table flags SPILL (VGPRs or
SGPRs spilled, or scratch) and LOW OCC (fewer than --low waves per SIMD).
"""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools import vulkan_lt_shaders as lt  # noqa: E402

DRIVER = ROOT / "tools/radv_stats/radv_stats.c"
# (AMD's measured times, ms: the lt2 lane's, Strix Halo at 4K)
TIMES = "scale_up=1.56,direct=1.32,scale_down=0.90,reflect_mirror_select=0.73,reflect_trace=0.60,final=0.38," \
    "vis=0.38,volume_grid=0.36"

# (VkDescriptorType)
SAMPLER, COMBINED, SAMPLED_IMAGE, STORAGE_IMAGE, UNIFORM_TEXEL, STORAGE_TEXEL, UNIFORM, STORAGE, UNIFORM_DYNAMIC = \
    0, 1, 2, 3, 4, 5, 6, 7, 8
ACCELERATION_STRUCTURE = 1000150000
# (SPIR-V's opcodes, decorations and storage classes)
OP_DECORATE, OP_VARIABLE, OP_TYPE_POINTER, OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY, OP_CONSTANT = 71, 59, 32, 28, 29, 43
OP_TYPE_IMAGE, OP_TYPE_SAMPLER, OP_TYPE_SAMPLED_IMAGE, OP_TYPE_STRUCT = 25, 26, 27, 30
OP_TYPE_ACCELERATION_STRUCTURE = 5341
DECORATION_BLOCK, DECORATION_BUFFER_BLOCK, DECORATION_BINDING, DECORATION_SET = 2, 3, 33, 34
CLASS_UNIFORM_CONSTANT, CLASS_UNIFORM, CLASS_STORAGE_BUFFER = 0, 2, 12
DIM_BUFFER = 5
# (a runtime array's count in the layout)
RUNTIME_COUNT = 1024


def layout_of(spirv: bytes) -> list[tuple[int, int, int, int]]:
    """the kernel's bindings, (set, binding, VkDescriptorType, count), from its SPIR-V"""
    words = struct.unpack(f"<{len(spirv) // 4}I", spirv)
    decorations: dict[int, dict[int, int]] = {}
    types: dict[int, tuple] = {}
    constants: dict[int, int] = {}
    variables = []
    at = 5
    while at < len(words):
        count, op = words[at] >> 16, words[at] & 0xffff
        operands = words[at + 1:at + count]
        if op == OP_DECORATE:
            decorations.setdefault(operands[0], {})[operands[1]] = operands[2] if len(operands) > 2 else 1
        elif op == OP_CONSTANT:
            constants[operands[1]] = operands[2]
        elif op in (OP_TYPE_POINTER, OP_TYPE_ARRAY, OP_TYPE_RUNTIME_ARRAY, OP_TYPE_IMAGE, OP_TYPE_SAMPLER,
                    OP_TYPE_SAMPLED_IMAGE, OP_TYPE_STRUCT, OP_TYPE_ACCELERATION_STRUCTURE):
            types[operands[0]] = (op, *operands[1:])
        elif op == OP_VARIABLE:
            variables.append((operands[0], operands[1], operands[2]))
        at += count

    def kind(type_id: int, storage: int) -> tuple[int, int]:
        """(VkDescriptorType, count) of a variable's pointee"""
        entry = types[type_id]
        if entry[0] == OP_TYPE_ARRAY:
            inner, count = kind(entry[1], storage)
            return inner, count * constants[entry[2]]
        if entry[0] == OP_TYPE_RUNTIME_ARRAY:
            return kind(entry[1], storage)[0], RUNTIME_COUNT
        if entry[0] == OP_TYPE_SAMPLED_IMAGE:
            # (a samplerBuffer is a texel buffer, not an image and its sampler)
            image = types[entry[1]]
            return (UNIFORM_TEXEL if image[2] == DIM_BUFFER else COMBINED), 1
        if entry[0] == OP_TYPE_SAMPLER:
            return SAMPLER, 1
        if entry[0] == OP_TYPE_ACCELERATION_STRUCTURE:
            return ACCELERATION_STRUCTURE, 1
        if entry[0] == OP_TYPE_IMAGE:
            dim, sampled = entry[2], entry[6]
            if dim == DIM_BUFFER:
                return (STORAGE_TEXEL if sampled == 2 else UNIFORM_TEXEL), 1
            return (STORAGE_IMAGE if sampled == 2 else SAMPLED_IMAGE), 1
        if entry[0] == OP_TYPE_STRUCT:
            block = decorations.get(type_id, {})
            if storage == CLASS_STORAGE_BUFFER or DECORATION_BUFFER_BLOCK in block:
                return STORAGE, 1
            return UNIFORM_DYNAMIC, 1
        raise ValueError(f"a binding of an unknown type (opcode {entry[0]})")

    bindings = []
    for pointer, variable, storage in variables:
        if storage not in (CLASS_UNIFORM_CONSTANT, CLASS_UNIFORM, CLASS_STORAGE_BUFFER):
            continue
        decorated = decorations.get(variable, {})
        if DECORATION_BINDING not in decorated:
            continue
        descriptor, count = kind(types[pointer][2], storage)
        bindings.append((decorated.get(DECORATION_SET, 0), decorated[DECORATION_BINDING], descriptor, count))
    return sorted(set(bindings))


def vulkan_include(given: str | None) -> Path:
    """the Vulkan headers: given, else a build's (configure.py's third_party), else the system's"""
    if given:
        return Path(given)
    for found in sorted(ROOT.glob("build/*/third_party/vulkan-headers")):
        if (found / "vulkan/vulkan_core.h").is_file():
            return found
    return Path("/usr/include")


def statistics(output: str) -> dict[str, float]:
    found = {}
    for line in output.splitlines():
        if line.startswith("stat "):
            name, _, value = line.split(" ", 2)[2].partition(" = ")
            try:
                found[name.strip()] = float(value)
            except ValueError:
                pass
    return found


def pick(found: dict[str, float], *names: str) -> float | None:
    for name in names:
        for key, value in found.items():
            if key.lower() == name.lower():
                return value
    return None


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--icd", required=True, help="the RADV's Vulkan manifest (VK_ICD_FILENAMES)")
    parser.add_argument("--shim", required=True, help="Mesa's libamdgpu_noop_drm_shim.so")
    parser.add_argument("--gpu", default="strix1", help="the shim's chip (AMDGPU_GPU_ID)")
    parser.add_argument("--times", default=TIMES, help="the kernels' AMD times, name=ms,...")
    parser.add_argument("--low", type=int, default=4, help="LOW OCC under this many waves per SIMD")
    parser.add_argument("--kernel", action="append", help="only these sources (lt2_vis.comp, ...)")
    parser.add_argument("--vulkan-include", help="the Vulkan headers' folder (holding vulkan/)")
    parser.add_argument("--glslang", help="glslangValidator (else tools/vulkan_lt_shaders.py's)")
    parser.add_argument("--raw", action="store_true", help="every statistic of each kernel too")
    arguments = parser.parse_args(argv)

    kernels = [source for _, source, _ in lt.LT2_KERNELS if source.endswith(".comp")]
    if arguments.kernel:
        kernels = [source for source in kernels if source in arguments.kernel]
    times = {}
    for item in filter(None, arguments.times.split(",")):
        name, _, ms = item.partition("=")
        times[name.strip()] = float(ms)
    work = Path(tempfile.mkdtemp(prefix="radv_stats_"))
    driver = work / "radv_stats"
    subprocess.run(["cc", "-O1", "-I", str(vulkan_include(arguments.vulkan_include)), str(DRIVER), "-lvulkan", "-o",
                    str(driver)], check=True)
    environment = dict(os.environ, LD_PRELOAD=arguments.shim, AMDGPU_GPU_ID=arguments.gpu,
                       VK_ICD_FILENAMES=arguments.icd, VK_DRIVER_FILES=arguments.icd, VK_LOADER_LAYERS_DISABLE="all")
    rows, device = [], ""
    for source in kernels:
        name = source[len("lt2_"):-len(".comp")]
        try:
            spirv = lt.spirv(lt.FOLDER / source, ["LT_RQ_PROCEED_FIRST"], arguments.glslang, validate=False)
        except subprocess.CalledProcessError:
            rows.append((name, None, "does not compile"))
            continue
        (work / f"{name}.spv").write_bytes(spirv)
        (work / f"{name}.layout").write_text("".join(f"{s} {b} {t} {c}\n" for s, b, t, c in layout_of(spirv)))
        made = subprocess.run([str(driver), str(work / f"{name}.spv"), str(work / f"{name}.layout")],
                              capture_output=True, text=True, env=environment)
        for line in made.stdout.splitlines():
            if line.startswith("device "):
                device = line[7:]
        if made.returncode:
            error = next((line for line in made.stdout.splitlines() if line.startswith("error")), made.stderr.strip())
            rows.append((name, None, error))
            continue
        found = statistics(made.stdout)
        if arguments.raw:
            print(f"{name}: " + ", ".join(f"{key} {value:g}" for key, value in found.items()))
        rows.append((name, found, ""))

    def order(row):
        name, found, _ = row
        if name in times:
            return (0, -times[name], name)
        return (1, -(pick(found, "VGPRs") or 0) if found else 0, name)

    print(f"{device or 'no device'} (AMDGPU_GPU_ID={arguments.gpu}); SGPRs as RADV allocates them")
    print(f"{'kernel':<24} {'AMD ms':>7} {'VGPRs':>6} {'SGPRs':>6} {'spill v':>8} {'spill s':>8} {'scratch':>8} "
          f"{'LDS':>7} {'waves':>6} {'instr':>7}  flags")
    for name, found, error in sorted(rows, key=order):
        ms = f"{times[name]:.2f}" if name in times else ""
        if found is None:
            print(f"{name:<24} {ms:>7}  {error}")
            continue
        vgprs, sgprs = pick(found, "VGPRs"), pick(found, "SGPRs")
        spilled_v, spilled_s = pick(found, "Spilled VGPRs") or 0, pick(found, "Spilled SGPRs") or 0
        scratch = pick(found, "Scratch size", "Scratch") or 0
        lds = pick(found, "LDS size", "LDS") or 0
        waves = pick(found, "Subgroups per SIMD", "Waves per SIMD")
        instructions = pick(found, "Instructions")
        flags = []
        if spilled_v or spilled_s or scratch:
            flags.append("SPILL")
        if waves is not None and waves < arguments.low:
            flags.append("LOW OCC")

        def number(value):
            return "?" if value is None else f"{value:g}"

        print(f"{name:<24} {ms:>7} {number(vgprs):>6} {number(sgprs):>6} {number(spilled_v):>8} {number(spilled_s):>8} "
              f"{number(scratch):>8} {number(lds):>7} {number(waves):>6} {number(instructions):>7}  {' '.join(flags)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
