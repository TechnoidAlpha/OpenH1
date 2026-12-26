#!/usr/bin/env python3
"""Build-Time SPIR-V Pass-Graph Reflection Checker, Deterministic Byte Ledger & Perf-Query Reader.

Reflects compiled SPIR-V for specialized Mode 2 Path Tracing compute and Hardware SER RT shaders
(using the repo's pinned glslang + spirv-opt + spirv-dis), resolves all LT2/PT/WF image and buffer
slot names, cross-checks C-declared write arrays and `pt_async_graph.c`'s Window-2 concurrent-access
switch lists, computes a deterministic per-frame VRAM byte ledger (zero GPU needed), and optionally
summarizes `HALO_VK_PERF_QUERY` hardware counter logs.

Usage:
    python3 tools/pt_reflect.py --ledger --check
    python3 tools/pt_reflect.py --ledger --json
    python3 tools/pt_reflect.py --check
    python3 tools/pt_reflect.py lt2_pt_wf_di_fused_decoupled.comp@36 lt2_pt_reblur_temporal.comp@3
    python3 tools/pt_reflect.py --perfq path/to/halo.log [--last 22] [--min-share 0.5]
"""

from __future__ import annotations

import argparse
import concurrent.futures
from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import re
import shutil
import statistics
import struct
import subprocess
import sys
import tempfile
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
VULKAN = ROOT / "port/linux/vulkan"
LT = VULKAN / "lt"
PT = VULKAN / "pt"
PINNED_GLSLANG = ROOT / "build/glslang-16.6.0/StandAlone/glslang"

RT_SUFFIXES = (".rgen", ".rchit", ".rahit", ".rmiss")
MIB = 1024.0 * 1024.0

# Descriptor set 0 binding -> (kind, access)
# binding 2: lt2_float[] (sampled), binding 3: lt2_uint[] (sampled)
# binding 4: lt2_float_out[] (storage write), binding 5: lt2_uint_out[] (storage write)
# binding 6: lt2_buffers[] (SSBO R/W determined from OpLoad/OpStore/OpAtomic*)
BINDINGS: dict[int, tuple[str, str]] = {
    2: ("img", "r"),
    3: ("img", "r"),
    4: ("img", "w"),
    5: ("img", "w"),
    6: ("buf", "?"),
}

# Format -> bytes per texel (from port/linux/vulkan/pt/pt_wf_resources.c, pt_denoise.c, xgpu_vulkan_lt2.c)
FORMAT_BPP: dict[str, int] = {
    "R8": 1,
    "RG8": 2,
    "R16F": 2,
    "R32F": 4,
    "R32_UINT": 4,
    "RGBA8": 4,
    "RGB10A2": 4,
    "R11G11B10F": 4,
    "RG32_UINT": 8,
    "RGBA16F": 8,
    "RGBA32_UINT": 16,
    "RGBA32F": 16,
}

# Wavefront SSBO queue record sizes (port/linux/vulkan/pt/pt_internal.h:66-70)
WF_QUEUE_BPP: dict[int, tuple[str, int]] = {
    10: ("PIXEL_MAP", 4),
    11: ("RAYS", 32),
    13: ("HITS", 24),
    14: ("MODEL_META", 4),
    19: ("RESULTS", 8),
}


@dataclass(frozen=True)
class Toolchain:
    glslang: str | None
    spirv_opt: str | None
    spirv_dis: str | None

    @property
    def missing(self) -> list[str]:
        out: list[str] = []
        if not self.glslang:
            out.append("glslang / glslangValidator")
        if not self.spirv_opt:
            out.append("spirv-opt")
        if not self.spirv_dis:
            out.append("spirv-dis")
        return out

    @property
    def ready(self) -> bool:
        return not self.missing


def find_toolchain(glslang_override: str | None = None) -> Toolchain:
    """Locate pinned glslang (or PATH glslangValidator), spirv-opt, and spirv-dis."""
    glslang: str | None = None
    candidates: list[str] = []
    if glslang_override:
        candidates.append(glslang_override)
    if os.environ.get("GLSLANG_VALIDATOR"):
        candidates.append(os.environ["GLSLANG_VALIDATOR"])
    if PINNED_GLSLANG.is_file():
        candidates.append(str(PINNED_GLSLANG))
    candidates.extend(["glslangValidator", "glslang"])
    for cand in candidates:
        if os.path.sep in cand:
            if Path(cand).is_file():
                glslang = cand
                break
        else:
            found = shutil.which(cand)
            if found:
                glslang = found
                break
    return Toolchain(
        glslang=glslang,
        spirv_opt=shutil.which("spirv-opt"),
        spirv_dis=shutil.which("spirv-dis"),
    )


# ---------------------------------------------------------------------------
# Slot name & constant resolution (parses headers, GLSL aliases & C enums)
# ---------------------------------------------------------------------------

_DEFINE_RE = re.compile(
    r"^\s*#\s*define\s+([A-Z][A-Z0-9_]+)\s+(.+?)\s*(?://.*|/\*.*)?$",
    re.MULTILINE,
)
_ENUM_ASSIGN_RE = re.compile(
    r"^\s*([A-Z][A-Z0-9_]+)\s*=\s*([^,/\n}]+?)\s*(?:,|(?=//)|(?=/\*)|$)",
    re.MULTILINE,
)

# Canonical slot sources scanned to eliminate all unresolved `?` slots (buffers 4/8/17, images 57/58/62/82, etc.)
SLOT_SOURCE_FILES: tuple[Path, ...] = (
    LT / "lt2_slots_shared.h",
    PT / "pt_slots.h",
    PT / "pt_wf_internal.h",
    LT / "lt2_pt_wf_layout.glsl",
    LT / "lt2_common.glsl",
    LT / "lt2_pt_wf_compose.glsl",
    LT / "lt2_reflect_wf_common.glsl",
    LT / "lt2_effects.glsl",
    LT / "lt2_lights_air.comp",
    VULKAN / "xgpu_vulkan_lt2_lights.c",
    VULKAN / "xgpu_vulkan_lt2_volume.c",
    VULKAN / "xgpu_vulkan_lt2_reflect.c",
)

# Additional explicit semantic aliases whose GLSL macro wraps lt2_buffers[...] instead of bare integer
_EXPLICIT_BUFFER_ALIASES: dict[int, tuple[str, ...]] = {
    4: ("LT2_BAKE_LAMPS_BUFFER",),
    8: ("LT2_LISTS_SLOT",),
    17: ("LT2_EFFECTS_SPHERES",),
}

_EXPLICIT_IMAGE_ALIASES: dict[int, tuple[str, ...]] = {
    33: ("LT2_AIR_IMAGE",),
    35: ("LT2_AIR_SUN_NOW",),
    36: ("LT2_AIR_SUN_BEFORE",),
    37: ("LT2_AIR_HIST_NOW",),
    38: ("LT2_AIR_HIST_BEFORE",),
    57: ("LT2_REFLECT_GLASS_LAYER",),
    58: ("LT2_REFLECT_GLASS_LIGHT",),
    62: ("LT2_REFLECT_GLASS_RATIO",),
    73: ("LT2_WEATHER_TARGET", "LT2_BLAST_TARGET"),
    74: ("REBLUR_BLOOM_OUT_SLOT",),
    82: ("WF_COMPOSE_VOL_SUN", "VOLUME_SUN"),
    84: ("LT2_WEATHER_HALF",),
}


@dataclass(frozen=True)
class SlotTables:
    defines: dict[str, int]
    images: dict[int, list[str]]
    buffers: dict[int, list[str]]

    def eval_expr(self, expr: str) -> int | None:
        return _eval_int_expr(expr, self.defines)

    def format_slot(self, kind: str, slot: int) -> str:
        table = self.images if kind == "img" else self.buffers
        names = table.get(slot)
        if not names:
            return f"{slot}:?"
        pt = [n for n in names if n.startswith(("WF_IMG", "PT_IMG", "WF_BUF", "PT_BUF"))]
        non_own = [n for n in names if "_OWN_" not in n]
        chosen = sorted(pt or non_own or names, key=len)
        short = []
        for n in chosen:
            s = re.sub(
                r"^(WF_IMG|PT_IMG|PT_WF_IMG|LT2_IMAGE|WF_BUF|PT_BUF|PT_WF_SLOT|LT2_BUFFER|LT2)_",
                "",
                n,
            )
            if s not in short:
                short.append(s)
        return f"{slot}:" + "|".join(short[:3])


def _eval_int_expr(expr: str, known: dict[str, int]) -> int | None:
    cleaned = re.sub(r"/\*.*?\*/", "", expr)
    cleaned = re.sub(r"//.*$", "", cleaned)
    cleaned = re.sub(r"\b(\d+)[uUlL]+\b", r"\1", cleaned).strip()
    if not cleaned:
        return None
    for tok in set(re.findall(r"\b[A-Z][A-Z0-9_]+\b", cleaned)):
        if tok not in known:
            return None
        cleaned = re.sub(rf"\b{re.escape(tok)}\b", str(known[tok]), cleaned)
    if not re.fullmatch(r"[0-9xXa-fA-F+\-*() <>|&~]+", cleaned):
        return None
    try:
        val = int(eval(cleaned, {"__builtins__": {}}, {}))
    except Exception:
        return None
    return val


def load_slot_tables() -> SlotTables:
    """Parse all LT2/PT/WF slot #defines and C enums into complete image/buffer name maps."""
    raw: dict[str, str] = {}
    for path in SLOT_SOURCE_FILES:
        if not path.is_file():
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        for m in _DEFINE_RE.finditer(text):
            name, rhs = m.group(1), m.group(2).strip()
            # Keep only integer-like expressions (skip macro invocations / lt2_buffers[...] wrappers)
            if "lt2_buffers[" in rhs or "texelFetch" in rhs or "imageLoad" in rhs:
                continue
            raw.setdefault(name, rhs)
        if path.suffix in (".h", ".c"):
            for m in _ENUM_ASSIGN_RE.finditer(text):
                name, rhs = m.group(1), m.group(2).strip()
                if name.startswith(("PT_WF_", "LT2_", "PT_", "WF_")):
                    raw.setdefault(name, rhs)

    done: dict[str, int] = {}

    def resolve_val(name: str, depth: int = 0) -> int | None:
        if name in done:
            return done[name]
        if name not in raw or depth > 16:
            return None
        expr = re.sub(r"\b(\d+)[uUlL]+\b", r"\1", raw[name])
        expr = re.sub(r"/\*.*?\*/", "", expr).strip()
        for tok in set(re.findall(r"\b[A-Z][A-Z0-9_]+\b", expr)):
            v = resolve_val(tok, depth + 1)
            if v is None:
                return None
            expr = re.sub(rf"\b{re.escape(tok)}\b", str(v), expr)
        if not re.fullmatch(r"[0-9xXa-fA-F+\-*() <>|&~]+", expr):
            return None
        try:
            done[name] = int(eval(expr, {"__builtins__": {}}, {}))
        except Exception:
            return None
        return done[name]

    for name in list(raw):
        resolve_val(name)

    images: dict[int, list[str]] = {}
    buffers: dict[int, list[str]] = {}

    def _add(table: dict[int, list[str]], slot: int, name: str) -> None:
        lst = table.setdefault(slot, [])
        if name not in lst:
            lst.append(name)

    for name, val in done.items():
        if name in ("LT2_IMAGES", "LT2_BUFFERS"):
            continue
        if re.match(r"^(WF_IMG|PT_IMG|PT_WF_IMG|LT2_IMAGE|WF_COMPOSE_VOL|LT2_REFLECT_GLASS|LT2_AIR)_", name) or name == "VOLUME_SUN":
            if 0 <= val < done.get("LT2_IMAGES", 116):
                _add(images, val, name)
        if re.match(r"^(WF_BUF|PT_BUF|PT_WF_SLOT|LT2_BUFFER|LT2_BAKE_LAMPS|LT2_LISTS)_", name) or name in ("LT2_BAKE_LAMPS_BUFFER", "LT2_LISTS_SLOT"):
            if 0 <= val < done.get("LT2_BUFFERS", 29):
                _add(buffers, val, name)

    for slot, aliases in _EXPLICIT_IMAGE_ALIASES.items():
        for alias in aliases:
            _add(images, slot, alias)
    for slot, aliases in _EXPLICIT_BUFFER_ALIASES.items():
        for alias in aliases:
            _add(buffers, slot, alias)

    return SlotTables(defines=done, images=images, buffers=buffers)


# ---------------------------------------------------------------------------
# SPIR-V compilation, spec-const folding & disassembly reflection
# ---------------------------------------------------------------------------

@dataclass(frozen=True)
class KernelSpec:
    source: str
    defines: tuple[str, ...] = ()
    spec: int | None = None
    label: str | None = None

    @property
    def display_name(self) -> str:
        if self.label:
            return self.label
        base = self.source.replace("lt2_pt_", "").replace(".comp", "")
        if self.defines:
            base += "+" + "+".join(self.defines)
        if self.spec is not None:
            base += f"@{self.spec:x}"
        return base

    @property
    def cache_key(self) -> tuple[str, tuple[str, ...], int | None]:
        return (self.source, self.defines, self.spec)


@dataclass(frozen=True)
class ReflectionResult:
    kernel: KernelSpec
    img_r: frozenset[int]
    img_w: frozenset[int]
    buf_r: frozenset[int]
    buf_w: frozenset[int]
    dyn: tuple[tuple[int, str], ...]
    spirv_bytes: int
    ray_query_inits: int


def parse_kernel_arg(arg: str) -> KernelSpec:
    spec: int | None = None
    if "@" in arg:
        arg, hexspec = arg.split("@", 1)
        spec = int(hexspec, 16)
    parts = arg.split("+")
    return KernelSpec(source=parts[0], defines=tuple(parts[1:]), spec=spec)


def reflect_kernel(kernel: KernelSpec, toolchain: Toolchain) -> ReflectionResult:
    """Compile one specialized shader variant and reflect its descriptor-set-0 slot accesses."""
    if not toolchain.ready:
        raise RuntimeError(f"Missing SPIR-V tools: {', '.join(toolchain.missing)}")
    src_path = LT / kernel.source
    if not src_path.is_file():
        raise FileNotFoundError(f"Shader source not found: {src_path}")

    default_env = "vulkan1.3" if kernel.source.endswith(RT_SUFFIXES) else "vulkan1.2"
    target_env = os.environ.get("REFLECT_ENV", default_env)

    with tempfile.TemporaryDirectory() as folder:
        out = Path(folder) / "k.spv"
        compile_cmd = [
            toolchain.glslang,
            "-V",
            "--target-env",
            target_env,
            f"-I{PT}",
            *[f"-D{d}" for d in kernel.defines],
            "-o",
            str(out),
            str(src_path),
        ]
        made = subprocess.run(compile_cmd, capture_output=True, text=True)
        if made.returncode != 0:
            raise RuntimeError(f"glslang failed for {kernel.source}:\n{made.stdout[-2000:]}{made.stderr[-2000:]}")

        opt_cmd = [toolchain.spirv_opt, f"--target-env={target_env}"]
        if kernel.spec is not None:
            opt_cmd += ["--set-spec-const-default-value", f"0:{kernel.spec}"]
        opt_cmd += [
            "--freeze-spec-const",
            "--fold-spec-const-op-composite",
            "-O",
            "-O",
            str(out),
            "-o",
            str(out),
        ]
        opt = subprocess.run(opt_cmd, capture_output=True, text=True)
        if opt.returncode != 0:
            raise RuntimeError(f"spirv-opt failed for {kernel.display_name}:\n{opt.stdout[-2000:]}{opt.stderr[-2000:]}")

        spirv_bytes = out.stat().st_size
        dis_proc = subprocess.run([toolchain.spirv_dis, str(out)], capture_output=True, text=True, check=True)
        dis = dis_proc.stdout

    return parse_spirv_disassembly(kernel, dis, spirv_bytes)


def parse_spirv_disassembly(kernel: KernelSpec, dis: str, spirv_bytes: int = 0) -> ReflectionResult:
    """Extract accessed descriptor-set-0 image and buffer slot sets from spirv-dis output."""
    binding: dict[str, int] = {}
    dset: dict[str, int] = {}
    consts: dict[str, int] = {}
    selects: dict[str, tuple[str, str]] = {}
    phis: dict[str, list[str]] = {}

    lines = dis.splitlines()
    for line in lines:
        m = re.match(r"\s*OpDecorate (%\S+) Binding (\d+)", line)
        if m:
            binding[m.group(1)] = int(m.group(2))
            continue
        m = re.match(r"\s*OpDecorate (%\S+) DescriptorSet (\d+)", line)
        if m:
            dset[m.group(1)] = int(m.group(2))
            continue
        m = re.match(r"\s*(%\S+) = OpConstant %\S+ (-?\d+)\s*$", line)
        if m:
            consts[m.group(1)] = int(m.group(2))
            continue
        m = re.match(r"\s*(%\S+) = OpConstantNull %\S+", line)
        if m:
            consts[m.group(1)] = 0
            continue
        m = re.match(r"\s*(%\S+) = OpSelect %\S+ %\S+ (%\S+) (%\S+)", line)
        if m:
            selects[m.group(1)] = (m.group(2), m.group(3))
            continue
        m = re.match(r"\s*(%\S+) = OpPhi %\S+ (.+)$", line)
        if m:
            phis[m.group(1)] = m.group(2).split()[0::2]

    arrays = {v: BINDINGS[b] + (b,) for v, b in binding.items() if dset.get(v) == 0 and b in BINDINGS}

    def resolve(ident: str, depth: int = 0) -> set[int] | None:
        if ident in consts:
            return {consts[ident]}
        if depth > 6:
            return None
        parts = selects.get(ident) or phis.get(ident)
        if not parts:
            return None
        got: set[int] = set()
        for p in parts:
            r = resolve(p, depth + 1)
            if r is None:
                return None
            got |= r
        return got

    img_r: set[int] = set()
    img_w: set[int] = set()
    buf_r: set[int] = set()
    buf_w: set[int] = set()
    dyn: list[tuple[int, str]] = []
    chains: dict[str, set[int]] = {}

    for line in lines:
        m = re.match(r"\s*(%\S+) = Op(?:InBounds)?AccessChain %\S+ (%\S+) (%\S+)(.*)$", line)
        if m and m.group(2) in arrays:
            kind, access, bind = arrays[m.group(2)]
            slots = resolve(m.group(3))
            if slots is None:
                dyn.append((bind, m.group(3)))
                continue
            if kind == "img":
                (img_r if access == "r" else img_w).update(slots)
            else:
                chains[m.group(1)] = set(slots)
            continue
        m = re.match(r"\s*(%\S+) = OpCopyObject %\S+ (%\S+)", line)
        if m and m.group(2) in chains:
            chains[m.group(1)] = set(chains[m.group(2)])

    for line in lines:
        m = re.match(r"\s*(?:%\S+ = )?(Op\w+)\s+(.*)$", line)
        if not m:
            continue
        op, rest = m.group(1), m.group(2).split()
        if op == "OpLoad" and len(rest) >= 2 and rest[1] in chains:
            buf_r |= chains[rest[1]]
        elif op == "OpStore" and rest and rest[0] in chains:
            buf_w |= chains[rest[0]]
        elif op.startswith("OpAtomic"):
            for tok in rest:
                if tok in chains:
                    buf_r |= chains[tok]
                    buf_w |= chains[tok]

    rq = len(re.findall(r"OpRayQueryInitializeKHR", dis))
    return ReflectionResult(
        kernel=kernel,
        img_r=frozenset(img_r),
        img_w=frozenset(img_w),
        buf_r=frozenset(buf_r),
        buf_w=frozenset(buf_w),
        dyn=tuple(dyn),
        spirv_bytes=spirv_bytes,
        ray_query_inits=rq,
    )


# SPIR-V binary opcode / decoration constants (zero external tool dependency).
_SPV_MAGIC = 0x07230203
_SPV_OP_TYPE_INT = 21
_SPV_OP_TYPE_ARRAY = 28
_SPV_OP_TYPE_POINTER = 32
_SPV_OP_CONSTANT = 43
_SPV_OP_CONSTANT_NULL = 46
_SPV_OP_VARIABLE = 59
_SPV_OP_LOAD = 61
_SPV_OP_STORE = 62
_SPV_OP_ACCESS_CHAIN = 65
_SPV_OP_IN_BOUNDS_ACCESS_CHAIN = 66
_SPV_OP_PTR_ACCESS_CHAIN = 67
_SPV_OP_DECORATE = 71
_SPV_OP_COPY_OBJECT = 83
_SPV_OP_IMAGE_READ = 98
_SPV_OP_SELECT = 169
_SPV_OP_PHI = 245
_SPV_OP_RAY_QUERY_INIT_KHR = 4473
_SPV_DEC_BINDING = 33
_SPV_DEC_DESCRIPTOR_SET = 34
_SPV_ATOMIC_OPCODES = frozenset(range(227, 243)) | frozenset({318, 319, 5614, 5615, 6035})

# Dynamic-slot hazard flags emitted into xgpu_vulkan_lt_graph.inc.
DYN_IMG_R = 1 << 0
DYN_IMG_W = 1 << 1
DYN_BUF_R = 1 << 2
DYN_BUF_W = 1 << 3


def parse_spirv_binary(kernel: KernelSpec, spv_bytes: bytes) -> ReflectionResult:
    """Reflect descriptor-set-0 image/buffer slot accesses directly from raw SPIR-V binary words."""
    if len(spv_bytes) < 20 or (len(spv_bytes) % 4) != 0:
        raise ValueError(f"Invalid SPIR-V binary length ({len(spv_bytes)}) for {kernel.display_name}")
    words = struct.unpack(f"<{len(spv_bytes) // 4}I", spv_bytes)
    if words[0] != _SPV_MAGIC:
        raise ValueError(f"Bad SPIR-V magic 0x{words[0]:08x} for {kernel.display_name}")

    # Decode instruction stream once.
    insns: list[tuple[int, tuple[int, ...]]] = []
    pos = 5
    n_words = len(words)
    while pos < n_words:
        w0 = words[pos]
        wcount = w0 >> 16
        opcode = w0 & 0xFFFF
        if wcount < 1 or pos + wcount > n_words:
            raise ValueError(f"Truncated SPIR-V instruction at word {pos} in {kernel.display_name}")
        insns.append((opcode, words[pos + 1 : pos + wcount]))
        pos += wcount

    binding: dict[int, int] = {}
    dset: dict[int, int] = {}
    int_types: dict[int, tuple[int, int]] = {}  # type_id -> (width, signedness)
    array_types: set[int] = set()
    ptr_pointee: dict[int, int] = {}
    var_type: dict[int, int] = {}
    consts: dict[int, int] = {}
    selects: dict[int, tuple[int, int]] = {}
    phis: dict[int, list[int]] = {}

    for op, ops in insns:
        if op == _SPV_OP_DECORATE and len(ops) >= 3:
            if ops[1] == _SPV_DEC_BINDING:
                binding[ops[0]] = ops[2]
            elif ops[1] == _SPV_DEC_DESCRIPTOR_SET:
                dset[ops[0]] = ops[2]
        elif op == _SPV_OP_TYPE_INT and len(ops) >= 3:
            int_types[ops[0]] = (ops[1], ops[2])
        elif op == _SPV_OP_TYPE_ARRAY and len(ops) >= 3:
            array_types.add(ops[0])
        elif op == _SPV_OP_TYPE_POINTER and len(ops) >= 3:
            ptr_pointee[ops[0]] = ops[2]
        elif op == _SPV_OP_VARIABLE and len(ops) >= 3:
            var_type[ops[1]] = ops[0]
        elif op == _SPV_OP_CONSTANT and len(ops) == 3:
            itype = int_types.get(ops[0])
            if itype is not None and itype[0] == 32:
                val = ops[2]
                if itype[1] == 1 and val >= 0x80000000:
                    val -= 0x100000000
                consts[ops[1]] = val
        elif op == _SPV_OP_CONSTANT_NULL and len(ops) >= 2:
            consts[ops[1]] = 0
        elif op == _SPV_OP_SELECT and len(ops) >= 5:
            selects[ops[1]] = (ops[3], ops[4])
        elif op == _SPV_OP_PHI and len(ops) >= 4:
            phis[ops[1]] = [ops[i] for i in range(2, len(ops), 2)]

    arrays = {
        v: BINDINGS[b] + (b,)
        for v, b in binding.items()
        if dset.get(v) == 0 and b in BINDINGS and ptr_pointee.get(var_type.get(v, -1)) in array_types
    }

    def resolve(ident: int, depth: int = 0) -> set[int] | None:
        if ident in consts:
            return {consts[ident]}
        if depth > 6:
            return None
        parts = selects.get(ident) or phis.get(ident)
        if not parts:
            return None
        got: set[int] = set()
        for p in parts:
            r = resolve(p, depth + 1)
            if r is None:
                return None
            got |= r
        return got

    img_r: set[int] = set()
    img_w: set[int] = set()
    buf_r: set[int] = set()
    buf_w: set[int] = set()
    dyn: list[tuple[int, str]] = []
    chains: dict[int, set[int]] = {}
    img_ptr_slots: dict[int, tuple[set[int], str]] = {}
    img_loaded_slots: dict[int, tuple[set[int], str]] = {}

    for op, ops in insns:
        if op in (_SPV_OP_ACCESS_CHAIN, _SPV_OP_IN_BOUNDS_ACCESS_CHAIN, _SPV_OP_PTR_ACCESS_CHAIN) and len(ops) >= 4:
            res_id, base = ops[1], ops[2]
            if base in arrays:
                idx_id = ops[3] if op != _SPV_OP_PTR_ACCESS_CHAIN else (ops[4] if len(ops) >= 5 else ops[3])
                kind, access, bind = arrays[base]
                slots = resolve(idx_id)
                if slots is None:
                    dyn.append((bind, f"%{idx_id}"))
                    continue
                if kind == "img":
                    (img_r if access == "r" else img_w).update(slots)
                    img_ptr_slots[res_id] = (set(slots), access)
                else:
                    chains[res_id] = set(slots)
                continue
            if base in chains:
                chains[res_id] = set(chains[base])
                continue
        elif op == _SPV_OP_COPY_OBJECT and len(ops) >= 3:
            if ops[2] in chains:
                chains[ops[1]] = set(chains[ops[2]])
            elif ops[2] in img_ptr_slots:
                img_ptr_slots[ops[1]] = img_ptr_slots[ops[2]]

    rq = 0
    for op, ops in insns:
        if op == _SPV_OP_LOAD and len(ops) >= 3:
            ptr = ops[2]
            if ptr in chains:
                buf_r |= chains[ptr]
            elif ptr in img_ptr_slots:
                img_loaded_slots[ops[1]] = img_ptr_slots[ptr]
        elif op == _SPV_OP_STORE and len(ops) >= 2:
            if ops[0] in chains:
                buf_w |= chains[ops[0]]
        elif op == _SPV_OP_IMAGE_READ and len(ops) >= 3:
            info = img_loaded_slots.get(ops[2])
            if info is not None:
                img_r |= info[0]
        elif op in _SPV_ATOMIC_OPCODES:
            for tok in ops:
                if tok in chains:
                    buf_r |= chains[tok]
                    buf_w |= chains[tok]
        elif op == _SPV_OP_RAY_QUERY_INIT_KHR:
            rq += 1

    return ReflectionResult(
        kernel=kernel,
        img_r=frozenset(img_r),
        img_w=frozenset(img_w),
        buf_r=frozenset(buf_r),
        buf_w=frozenset(buf_w),
        dyn=tuple(dyn),
        spirv_bytes=len(spv_bytes),
        ray_query_inits=rq,
    )


def reflect_spirv_bytes(
    kernel: KernelSpec,
    spv_bytes: bytes,
    spirv_opt: str | None = None,
) -> ReflectionResult:
    """Reflect already-compiled SPIR-V bytes, optionally folding specialization constant 0 via spirv-opt."""
    if kernel.spec is not None and spirv_opt:
        target_env = "vulkan1.3" if kernel.source.endswith(RT_SUFFIXES) else "vulkan1.2"
        with tempfile.TemporaryDirectory() as folder:
            inp = Path(folder) / "in.spv"
            out = Path(folder) / "out.spv"
            inp.write_bytes(spv_bytes)
            opt_cmd = [
                spirv_opt,
                f"--target-env={target_env}",
                "--set-spec-const-default-value",
                f"0:{kernel.spec}",
                "--freeze-spec-const",
                "--fold-spec-const-op-composite",
                "-O",
                str(inp),
                "-o",
                str(out),
            ]
            opt = subprocess.run(opt_cmd, capture_output=True, text=True)
            if opt.returncode != 0:
                raise RuntimeError(
                    f"spirv-opt failed for {kernel.display_name}:\n{opt.stdout[-2000:]}{opt.stderr[-2000:]}"
                )
            return parse_spirv_binary(kernel, out.read_bytes())
    return parse_spirv_binary(kernel, spv_bytes)


def reflect_many(kernels: list[KernelSpec], toolchain: Toolchain) -> dict[tuple[str, tuple[str, ...], int | None], ReflectionResult]:
    """Reflect a list of unique KernelSpecs in parallel."""
    unique: dict[tuple[str, tuple[str, ...], int | None], KernelSpec] = {}
    for k in kernels:
        unique.setdefault(k.cache_key, k)
    results: dict[tuple[str, tuple[str, ...], int | None], ReflectionResult] = {}
    workers = min(len(unique), max(1, os.cpu_count() or 4))
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
        futs = {pool.submit(reflect_kernel, spec, toolchain): key for key, spec in unique.items()}
        for fut in concurrent.futures.as_completed(futs):
            key = futs[fut]
            results[key] = fut.result()
    return results


# ---------------------------------------------------------------------------
# C source parsing: pt_async_graph.c switch lists & declared write arrays
# ---------------------------------------------------------------------------

def _extract_c_function_body(text: str, func_name: str) -> str:
    pat = re.compile(rf"\b{re.escape(func_name)}\s*\([^)]*\)\s*\{{", re.MULTILINE)
    m = pat.search(text)
    if not m:
        raise ValueError(f"Function {func_name!r} not found")
    start = m.end()
    depth = 1
    i = start
    while i < len(text) and depth > 0:
        ch = text[i]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
        i += 1
    return text[start : i - 1]


def _find_generated_graph_inc() -> Path | None:
    """Locate a build-generated xgpu_vulkan_lt_graph.inc if present on disk."""
    candidates = [
        *sorted(ROOT.glob("build/*/host/shared/lt/xgpu_vulkan_lt_graph.inc")),
        ROOT / "build/lt/xgpu_vulkan_lt_graph.inc",
    ]
    for path in candidates:
        if path.is_file():
            return path
    return None


def parse_graph_inc_async_masks(graph_inc: Path) -> tuple[set[int], set[int]]:
    """Decode PT_ASYNC_IMG_MASK_LO/HI and PT_ASYNC_BUF_MASK from a generated xgpu_vulkan_lt_graph.inc."""
    text = graph_inc.read_text(encoding="utf-8", errors="replace")

    def grab(name: str) -> int:
        m = re.search(rf"^\s*#\s*define\s+{name}\s+(0x[0-9a-fA-F]+|\d+)[uUlL]*", text, re.MULTILINE)
        if not m:
            raise ValueError(f"{name} not found in {graph_inc}")
        return int(m.group(1), 0)

    lo = grab("PT_ASYNC_IMG_MASK_LO")
    hi = grab("PT_ASYNC_IMG_MASK_HI")
    bm = grab("PT_ASYNC_BUF_MASK")
    imgs = {s for s in range(64) if (lo >> s) & 1} | {64 + s for s in range(64) if (hi >> s) & 1}
    bufs = {s for s in range(32) if (bm >> s) & 1}
    return imgs, bufs


def parse_async_graph_concurrent_slots(
    tables: SlotTables,
    path: Path | None = None,
    reflected: dict[tuple[str, tuple[str, ...], int | None], ReflectionResult] | None = None,
) -> tuple[set[int], set[int]]:
    """Parse `pt_async_graph_image_slot_concurrent` and `pt_async_graph_buffer_slot_concurrent`.

    Supports both the generated bitmask implementation (`PT_ASYNC_IMG_MASK_LO`/`HI`,
    `PT_ASYNC_BUF_MASK` from `lt/xgpu_vulkan_lt_graph.inc`) and legacy switch cases.
    """
    src = (path or (PT / "pt_async_graph.c")).read_text(encoding="utf-8", errors="replace")
    img_body = _extract_c_function_body(src, "pt_async_graph_image_slot_concurrent")
    buf_body = _extract_c_function_body(src, "pt_async_graph_buffer_slot_concurrent")

    if "PT_ASYNC_IMG_MASK_LO" in img_body and "PT_ASYNC_BUF_MASK" in buf_body:
        if "PT_ASYNC_IMG_MASK_HI" not in img_body:
            raise ValueError("pt_async_graph_image_slot_concurrent uses PT_ASYNC_IMG_MASK_LO without PT_ASYNC_IMG_MASK_HI")
        if '#include "lt/xgpu_vulkan_lt_graph.inc"' not in src:
            raise ValueError('pt_async_graph.c must #include "lt/xgpu_vulkan_lt_graph.inc"')
        graph_inc = _find_generated_graph_inc()
        if graph_inc is not None:
            return parse_graph_inc_async_masks(graph_inc)
        if reflected is not None:
            imgs, bufs = compute_async_window2_slot_sets(reflected)
            return imgs, bufs
        raise ValueError("pt_async_graph.c uses generated bitmasks but no xgpu_vulkan_lt_graph.inc or reflection set provided")

    def parse_cases(body: str) -> set[int]:
        slots: set[int] = set()
        for m in re.finditer(r"\bcase\s+([^:]+):", body):
            val = tables.eval_expr(m.group(1))
            if val is None:
                raise ValueError(f"Unable to evaluate switch case expression: {m.group(1)!r}")
            slots.add(val)
        return slots

    return parse_cases(img_body), parse_cases(buf_body)


def parse_async_graph_arm_bindings(tables: SlotTables, path: Path | None = None) -> tuple[set[int], set[int]]:
    """Parse image and buffer slots explicitly bound into `g->kept_internal` inside `pt_async_graph_arm`."""
    src = (path or (PT / "pt_async_graph.c")).read_text(encoding="utf-8", errors="replace")
    body = _extract_c_function_body(src, "pt_async_graph_arm")
    imgs: set[int] = set()
    bufs: set[int] = set()
    for m in re.finditer(r"kept_internal\.(images|buffers)\[([^\]]+)\]\s*=\s*([^;]+);", body):
        kind, idx_expr, rhs = m.group(1), m.group(2), m.group(3).strip()
        if rhs == "NULL":
            continue
        val = tables.eval_expr(idx_expr)
        if val is None:
            raise ValueError(f"Unable to evaluate kept_internal index: {idx_expr!r}")
        if kind == "images":
            imgs.add(val)
        else:
            bufs.add(val)
    return imgs, bufs


def parse_c_declared_writes(
    c_path: Path,
    func_name: str,
    array_name: str,
    tables: SlotTables,
) -> tuple[set[int], set[int]]:
    """Extract all image and buffer slots written into a C `writes_*` / `written_*` array in a function."""
    text = c_path.read_text(encoding="utf-8", errors="replace")
    body = _extract_c_function_body(text, func_name)

    img_w: set[int] = set()
    buf_w: set[int] = set()

    def record_rhs(rhs: str) -> None:
        # Handle ternary `cond ? A : B` by recording both branches (upper bound of C declarations)
        cleaned = re.sub(r"/\*.*?\*/", "", rhs).strip()
        if "?" in cleaned and ":" in cleaned:
            _, rest = cleaned.split("?", 1)
            a, b = rest.split(":", 1)
            record_rhs(a)
            record_rhs(b)
            return
        m_buf = re.match(r"LT2_WRITES_BUFFER\s*\((.+)\)$", cleaned)
        if m_buf:
            v = tables.eval_expr(m_buf.group(1))
            if v is not None:
                buf_w.add(v)
            return
        v = tables.eval_expr(cleaned)
        if v is not None:
            img_w.add(v)

    # 1. Static/aggregate initializer: `const int array_name[...] = { ... };`
    init_re = re.compile(
        rf"\b{re.escape(array_name)}\s*\[\s*\d*\s*\]\s*=\s*\{{([^}}]+)\}}",
        re.MULTILINE | re.DOTALL,
    )
    for m in init_re.finditer(body):
        for item in m.group(1).split(","):
            item = item.strip()
            if item:
                record_rhs(item)

    # 2. Element assignments: `array_name[...] = expr;` or `di->array_name[...] = expr;`
    assign_re = re.compile(
        rf"(?:[A-Za-z0-9_]+->)?\b{re.escape(array_name)}\s*\[[^\]]+\]\s*=\s*([^;]+);",
        re.MULTILINE,
    )
    for m in assign_re.finditer(body):
        record_rhs(m.group(1))

    return img_w, buf_w


# ---------------------------------------------------------------------------
# Async Window-2 soundness check & C declared-write check
# ---------------------------------------------------------------------------

# All 8 Window-2 async compute kernels dispatched by pt_async_graph.c in pure-PT mode.
# NOTE: weather_precip and volumetric_blasts run strictly in half-res mode (params.x=1 / half_res=true)
# in Window-2 async compute; their mode==0 full-res branches (img 65, 66, 73, dynamic 79) never execute
# on vk.async_queue.
ASYNC_WINDOW2_KERNELS: tuple[KernelSpec, ...] = (
    KernelSpec("lt2_pt_sharc_resolve.comp"),
    KernelSpec("lt2_pt_regir_build.comp"),
    KernelSpec("lt2_lights_air_mark.comp"),
    KernelSpec("lt2_lights_air_carry.comp", spec=0x0),
    KernelSpec("lt2_lights_air_carry.comp", spec=0x2),
    KernelSpec("lt2_lights_air_carry.comp", spec=0x8),
    KernelSpec("lt2_lights_air_carry.comp", spec=0xA),
    # Pure-PT air variants (bit 0 = 1: pure_pt)
    KernelSpec("lt2_lights_air.comp", spec=0x1),
    KernelSpec("lt2_lights_air.comp", spec=0x3),
    KernelSpec("lt2_lights_air.comp", spec=0x5),
    KernelSpec("lt2_lights_air.comp", spec=0x7),
    KernelSpec("lt2_lights_air.comp", spec=0x9),
    KernelSpec("lt2_lights_air.comp", spec=0xB),
    KernelSpec("lt2_lights_air.comp", spec=0xD),
    KernelSpec("lt2_lights_air.comp", spec=0xF),
    KernelSpec("lt2_pt_sun_vis.comp"),
    KernelSpec("lt2_weather_precip.comp"),
    KernelSpec("lt2_volumetric_blasts.comp"),
)

# Push-constant-gated non-async mode-0 image slots inside dual-mode weather_precip / volumetric_blasts
ASYNC_NON_HALF_RES_ONLY_IMAGES: dict[str, frozenset[int]] = {
    "lt2_weather_precip.comp": frozenset({65, 66, 73}),
    "lt2_volumetric_blasts.comp": frozenset({73}),
}


def compute_async_window2_slot_sets(
    reflected: dict[tuple[str, tuple[str, ...], int | None], ReflectionResult],
) -> tuple[set[int], set[int]]:
    """Compute the exact Window-2 async image & buffer slot sets from reflected ASYNC_WINDOW2_KERNELS."""
    refl_img: set[int] = set()
    refl_buf: set[int] = set()
    for kspec in ASYNC_WINDOW2_KERNELS:
        res = reflected[kspec.cache_key]
        skip_img = ASYNC_NON_HALF_RES_ONLY_IMAGES.get(kspec.source, frozenset())
        refl_img |= (res.img_r | res.img_w) - skip_img
        refl_buf |= res.buf_r | res.buf_w
    return refl_img, refl_buf


def slots_to_img_masks(slots: set[int] | frozenset[int]) -> tuple[int, int]:
    """Pack image slot indices (0..127) into (lo_u64, hi_u64)."""
    lo = 0
    hi = 0
    for s in slots:
        if s < 0 or s >= 128:
            raise ValueError(f"Image slot out of 128-bit mask range: {s}")
        if s < 64:
            lo |= 1 << s
        else:
            hi |= 1 << (s - 64)
    return lo, hi


def slots_to_buf_mask(slots: set[int] | frozenset[int]) -> int:
    """Pack buffer slot indices (0..31) into a uint32 mask."""
    mask = 0
    for s in slots:
        if s < 0 or s >= 32:
            raise ValueError(f"Buffer slot out of 32-bit mask range: {s}")
        mask |= 1 << s
    return mask


@dataclass(frozen=True)
class HazardEntry:
    kernel: str
    img_r_lo: int
    img_r_hi: int
    img_w_lo: int
    img_w_hi: int
    buf_r: int
    buf_w: int
    dynamic_slots: int


def dynamic_flags_from_dyn(dyn: tuple[tuple[int, str], ...]) -> int:
    """Convert reflected dynamic binding list into LT2_GRAPH_DYN_* bitmask."""
    flags = 0
    for bind, _ in dyn:
        if bind in (2, 3):
            flags |= DYN_IMG_R
        elif bind in (4, 5):
            flags |= DYN_IMG_W
        elif bind == 6:
            flags |= DYN_BUF_R | DYN_BUF_W
    return flags


def hazard_from_reflection(kernel_key: str, res: ReflectionResult) -> HazardEntry:
    """Build a compact C-table HazardEntry from a ReflectionResult."""
    ir_lo, ir_hi = slots_to_img_masks(res.img_r)
    iw_lo, iw_hi = slots_to_img_masks(res.img_w)
    return HazardEntry(
        kernel=kernel_key,
        img_r_lo=ir_lo,
        img_r_hi=ir_hi,
        img_w_lo=iw_lo,
        img_w_hi=iw_hi,
        buf_r=slots_to_buf_mask(res.buf_r),
        buf_w=slots_to_buf_mask(res.buf_w),
        dynamic_slots=dynamic_flags_from_dyn(res.dyn),
    )


def hazards_conflict(prev: HazardEntry, nxt: HazardEntry) -> bool:
    """True iff `nxt` requires a compute barrier after `prev` (RAW, WAW, WAR, or dynamic slot access)."""
    if prev.dynamic_slots or nxt.dynamic_slots:
        return True
    nxt_img_rw_lo = nxt.img_r_lo | nxt.img_w_lo
    nxt_img_rw_hi = nxt.img_r_hi | nxt.img_w_hi
    if (prev.img_w_lo & nxt_img_rw_lo) or (prev.img_w_hi & nxt_img_rw_hi):
        return True
    if (prev.img_r_lo & nxt.img_w_lo) or (prev.img_r_hi & nxt.img_w_hi):
        return True
    if prev.buf_w & (nxt.buf_r | nxt.buf_w):
        return True
    if prev.buf_r & nxt.buf_w:
        return True
    return False


# Specialized compute kernel variants reflected during the shader build into xgpu_vulkan_lt_graph.inc.
# Keys are C backend kernel_name() strings paired with specialization-constant-0 values.
GRAPH_SPECIALIZED_SPECS: dict[str, tuple[int, ...]] = {
    "lt2_lights_air_carry.comp": (0x0, 0x2, 0x8, 0xA),
    "lt2_lights_air.comp": (0x1, 0x3, 0x5, 0x7, 0x9, 0xB, 0xD, 0xF),
    "lt2_pt_wf_di_unified.comp": (0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0x8, 0x9, 0xA, 0xB, 0xC, 0xD, 0x14, 0x1C, 0x34, 0x3C),
    "lt2_pt_wf_di_shade_unified_decoupled.comp": (0x0, 0x2, 0x3, 0xA, 0xB, 0x12, 0x13, 0x1A, 0x1B, 0x2A, 0x2B, 0x3A, 0x3B),
    "lt2_pt_wf_di_fused_decoupled.comp": (
        0x2, 0x6, 0xB, 0x12, 0x16, 0x1B, 0x22, 0x26, 0x2B, 0x32, 0x36, 0x3B,
        0x42, 0x46, 0x4B, 0x52, 0x56, 0x5B, 0x62, 0x66, 0x6B, 0x72, 0x76, 0x7B,
    ),
    "lt2_pt_wf_di_vis.comp": (0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7),
    "lt2_pt_wf_bounce_raygen.comp": (0x0, 0x1, 0x2, 0x3, 0x8, 0x9),
    "lt2_pt_wf_shade_bsp.comp": (0x0, 0x1, 0x2, 0x3),
    "lt2_pt_wf_shade_model.comp": (0x0, 0x1, 0x2, 0x3),
    "lt2_pt_wf_half_resolve.comp": (0x0, 0x2, 0x3, 0x6, 0x7, 0xA, 0xB, 0xE, 0xF),
    "lt2_pt_wf_compose_rr.comp": (0x0, 0x2, 0x4, 0x6, 0xE, 0x16, 0x20, 0x40, 0x42, 0x44, 0x46, 0x4E, 0x56),
    "lt2_pt_wf_resolve_rr.comp": (0x0, 0x1, 0x2, 0x3),
    "lt2_pt_reblur_temporal.comp": (0x0, 0x1, 0x2, 0x3, 0x6, 0x7),
    "lt2_pt_reblur_atrous.comp": (0x0, 0x1, 0x2, 0x3, 0x4, 0x5),
    "lt2_pt_resolve.comp": (0x0, 0x1, 0x3, 0x7),
    "lt2_pt_volume.comp": (0x1, 0x2, 0x3, 0x5, 0x6, 0x7),
    "lt2_volume_sun.comp": (0x1, 0x2, 0x3, 0x6, 0x7, 0xA, 0xB, 0xE, 0xF),
    "lt2_volume_grid.comp": (0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7),
    "lt2_pt_sun_flare.comp": (0x0, 0x1, 0x2, 0x3),
    "lt2_pt_bloom_down.comp": (0x1, 0x2, 0x3, 0x4),
    "lt2_reflect_water_trace.comp": (0x1, 0x3, 0x5, 0x7),
    "lt2_reflect_glass.comp": (0x1, 0x3, 0x5),
}


def generate_lt_graph_inc(
    compiled_spv: dict[str, bytes],
    spirv_opt: str | None = None,
) -> tuple[str, list[HazardEntry], tuple[int, int, int]]:
    """Generate `xgpu_vulkan_lt_graph.inc` from already-compiled LT2 compute SPIR-V binaries.

    Returns `(inc_text, sorted_entries, (async_img_lo, async_img_hi, async_buf))`.
    Base kernels are reflected directly in-memory via `parse_spirv_binary` (zero subprocesses);
    specialized variants fold spec constant 0 via `spirv-opt` when available (or fall back
    soundly to the base kernel's unspecialized superset masks).
    """
    if spirv_opt is None and not os.environ.get("HALO_NO_SPIRV_OPT"):
        spirv_opt = shutil.which("spirv-opt")

    base_results: dict[str, ReflectionResult] = {}
    for kname, spv_bytes in sorted(compiled_spv.items()):
        if not kname.endswith(".comp"):
            continue
        base_results[kname] = parse_spirv_binary(KernelSpec(kname), spv_bytes)

    # Reflect specialized variants in parallel (only spirv-opt + in-memory binary parse, zero glslang).
    spec_jobs: list[tuple[str, KernelSpec, bytes]] = []
    for kname, specs in GRAPH_SPECIALIZED_SPECS.items():
        spv_bytes = compiled_spv.get(kname)
        if spv_bytes is None:
            continue
        for spec_val in specs:
            spec_jobs.append((f"{kname}@{spec_val:x}", KernelSpec(kname, spec=spec_val), spv_bytes))

    spec_results: dict[str, ReflectionResult] = {}
    if spec_jobs:
        if spirv_opt:
            workers = min(len(spec_jobs), max(1, os.cpu_count() or 4))
            with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
                futs = {
                    pool.submit(reflect_spirv_bytes, kspec, spv_bytes, spirv_opt): full_key
                    for full_key, kspec, spv_bytes in spec_jobs
                }
                for fut in concurrent.futures.as_completed(futs):
                    spec_results[futs[fut]] = fut.result()
        else:
            # Sound conservative fallback when spirv-opt is absent: unspecialized base masks are supersets.
            for full_key, kspec, _ in spec_jobs:
                spec_results[full_key] = base_results[kspec.source]

    # Build sorted hazard table covering every base LT2 compute kernel and every specialized variant.
    entries_by_key: dict[str, HazardEntry] = {}
    for kname, res in base_results.items():
        entries_by_key[kname] = hazard_from_reflection(kname, res)
    for full_key, res in spec_results.items():
        entries_by_key[full_key] = hazard_from_reflection(full_key, res)
    entries = [entries_by_key[k] for k in sorted(entries_by_key)]

    # Derive Window-2 async-safe slot bitmasks directly from ASYNC_WINDOW2_KERNELS.
    async_img: set[int] = set()
    async_buf: set[int] = set()
    for kspec in ASYNC_WINDOW2_KERNELS:
        lookup_key = f"{kspec.source}@{kspec.spec:x}" if kspec.spec is not None else kspec.source
        res = spec_results.get(lookup_key) or base_results.get(kspec.source)
        if res is None:
            raise RuntimeError(f"Window-2 async kernel missing from compiled LT2 SPIR-V: {lookup_key}")
        skip_img = ASYNC_NON_HALF_RES_ONLY_IMAGES.get(kspec.source, frozenset())
        async_img |= (res.img_r | res.img_w) - skip_img
        async_buf |= res.buf_r | res.buf_w
    async_img_lo, async_img_hi = slots_to_img_masks(async_img)
    async_buf_mask = slots_to_buf_mask(async_buf)

    lines: list[str] = [
        "/*",
        "XGPU_VULKAN_LT_GRAPH.INC",
        "",
        "Made by the build (tools/vulkan_lt_shaders.py + tools/pt_reflect.py):",
        "SPIR-V-derived per-kernel image/buffer hazard masks and Window-2 async-safe",
        "slot bitmasks for xgpu_vulkan_lt2.c and pt/pt_async_graph.c. Not kept in the tree.",
        "*/",
        "",
        "#ifndef XGPU_VULKAN_LT_GRAPH_INC_TYPES",
        "#define XGPU_VULKAN_LT_GRAPH_INC_TYPES",
        "",
        "#include <stdint.h>",
        "",
        "/* Dynamic descriptor-array index hazard flags (conservative barrier required). */",
        f"#define LT2_GRAPH_DYN_IMG_R {DYN_IMG_R}u",
        f"#define LT2_GRAPH_DYN_IMG_W {DYN_IMG_W}u",
        f"#define LT2_GRAPH_DYN_BUF_R {DYN_BUF_R}u",
        f"#define LT2_GRAPH_DYN_BUF_W {DYN_BUF_W}u",
        "",
        f"/* Window-2 async-safe slot masks derived from {len(ASYNC_WINDOW2_KERNELS)} SPIR-V kernels "
        f"({len(async_img)} images, {len(async_buf)} buffers). */",
        f"#define PT_ASYNC_IMG_MASK_LO 0x{async_img_lo:016x}ULL",
        f"#define PT_ASYNC_IMG_MASK_HI 0x{async_img_hi:016x}ULL",
        f"#define PT_ASYNC_BUF_MASK    0x{async_buf_mask:08x}u",
        "",
        "struct lt2_graph_hazard",
        "{",
        "\tconst char *kernel;",
        "\tuint64_t img_r[2];",
        "\tuint64_t img_w[2];",
        "\tuint32_t buf_r;",
        "\tuint32_t buf_w;",
        "\tuint8_t dynamic_slots;",
        "};",
        "",
        "#endif /* XGPU_VULKAN_LT_GRAPH_INC_TYPES */",
        "",
        "#ifdef LT2_GRAPH_DEFINE_TABLE",
        f"static const struct lt2_graph_hazard lt2_graph_hazards[{len(entries)}] = {{",
    ]
    for e in entries:
        lines.append(
            f'\t{{ "{e.kernel}", {{ 0x{e.img_r_lo:016x}ULL, 0x{e.img_r_hi:016x}ULL }}, '
            f'{{ 0x{e.img_w_lo:016x}ULL, 0x{e.img_w_hi:016x}ULL }}, '
            f'0x{e.buf_r:08x}u, 0x{e.buf_w:08x}u, {e.dynamic_slots}u }},'
        )
    lines += [
        "};",
        f"#define LT2_GRAPH_HAZARD_COUNT {len(entries)}u",
        "#endif /* LT2_GRAPH_DEFINE_TABLE */",
        "",
    ]
    return "\n".join(lines), entries, (async_img_lo, async_img_hi, async_buf_mask)


@dataclass(frozen=True)
class DeclaredWriteCheckSpec:
    name: str
    kernel: KernelSpec
    sources: tuple[tuple[Path, str, str], ...]  # (c_path, func_name, array_name)
    # Push-constant-gated writes statically reachable in SPIR-V but disabled by push-constant flags in this dispatch
    gated_off_img_w: frozenset[int] = frozenset()
    gated_off_buf_w: frozenset[int] = frozenset()


DECLARED_WRITE_CHECKS: tuple[DeclaredWriteCheckSpec, ...] = (
    DeclaredWriteCheckSpec(
        name="wf_di_fused_decoupled@36",
        kernel=KernelSpec("lt2_pt_wf_di_fused_decoupled.comp", spec=0x36),
        sources=(
            (PT / "pt_wf_di.c", "pt_wf_di_init_writes", "writes_di_raygen"),
            (PT / "pt_wf_di.c", "pt_wf_di_prepare_regir", "writes_di_raygen"),
        ),
    ),
    DeclaredWriteCheckSpec(
        name="wf_di_fused_decoupled@76",
        kernel=KernelSpec("lt2_pt_wf_di_fused_decoupled.comp", spec=0x76),
        sources=(
            (PT / "pt_wf_di.c", "pt_wf_di_init_writes", "writes_di_raygen"),
            (PT / "pt_wf_di.c", "pt_wf_di_prepare_regir", "writes_di_raygen"),
        ),
    ),
    DeclaredWriteCheckSpec(
        name="wf_di_unified@5",
        kernel=KernelSpec("lt2_pt_wf_di_unified.comp", spec=0x5),
        sources=((PT / "pt_wf_di.c", "pt_wf_di_init_writes", "writes_di"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_di_unified@d",
        kernel=KernelSpec("lt2_pt_wf_di_unified.comp", spec=0xD),
        sources=((PT / "pt_wf_di.c", "pt_wf_di_init_writes", "writes_di"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_di_unified@14",
        kernel=KernelSpec("lt2_pt_wf_di_unified.comp", spec=0x14),
        sources=((PT / "pt_wf_di.c", "pt_wf_di_dispatch_stage1a", "writes_di_prebuilt"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_di_unified@1c",
        kernel=KernelSpec("lt2_pt_wf_di_unified.comp", spec=0x1C),
        sources=((PT / "pt_wf_di.c", "pt_wf_di_dispatch_stage1a", "writes_di_prebuilt"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_di_unified@34",
        kernel=KernelSpec("lt2_pt_wf_di_unified.comp", spec=0x34),
        sources=((PT / "pt_wf_di.c", "pt_wf_di_dispatch_stage1a", "writes_di_prebuilt"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_di_unified@3c",
        kernel=KernelSpec("lt2_pt_wf_di_unified.comp", spec=0x3C),
        sources=((PT / "pt_wf_di.c", "pt_wf_di_dispatch_stage1a", "writes_di_prebuilt"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_di_shade_unified_decoupled@1a",
        kernel=KernelSpec("lt2_pt_wf_di_shade_unified.comp", defines=("WF_DECOUPLED_VIS",), spec=0x1A),
        sources=(
            (PT / "pt_wf_di.c", "pt_wf_di_init_writes", "writes_di_raygen"),
            (PT / "pt_wf_di.c", "pt_wf_di_prepare_regir", "writes_di_raygen"),
        ),
    ),
    DeclaredWriteCheckSpec(
        name="wf_di_shade_unified_decoupled@1b",
        kernel=KernelSpec("lt2_pt_wf_di_shade_unified.comp", defines=("WF_DECOUPLED_VIS",), spec=0x1B),
        sources=(
            (PT / "pt_wf_di.c", "pt_wf_di_init_writes", "writes_di_raygen"),
            (PT / "pt_wf_di.c", "pt_wf_di_prepare_regir", "writes_di_raygen"),
        ),
    ),
    DeclaredWriteCheckSpec(
        name="wf_di_vis@6",
        kernel=KernelSpec("lt2_pt_wf_di_vis.comp", spec=0x6),
        sources=(
            (PT / "pt_wf_di.c", "pt_wf_di_init_writes", "writes_di_vis"),
            (PT / "pt_wf_di.c", "pt_wf_di_prepare_regir", "writes_di_vis"),
        ),
    ),
    DeclaredWriteCheckSpec(
        name="wf_di_vis@7",
        kernel=KernelSpec("lt2_pt_wf_di_vis.comp", spec=0x7),
        sources=(
            (PT / "pt_wf_di.c", "pt_wf_di_init_writes", "writes_di_vis"),
            (PT / "pt_wf_di.c", "pt_wf_di_prepare_regir", "writes_di_vis"),
        ),
    ),
    DeclaredWriteCheckSpec(
        name="wf_bounce_raygen@1",
        kernel=KernelSpec("lt2_pt_wf_bounce_raygen.comp", spec=0x1),
        sources=((PT / "pt_wavefront.c", "pt_wf_trace", "writes_bounce"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_bounce_raygen@9",
        kernel=KernelSpec("lt2_pt_wf_bounce_raygen.comp", spec=0x9),
        sources=((PT / "pt_wavefront.c", "pt_wf_trace", "writes_bounce"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_trace",
        kernel=KernelSpec("lt2_pt_wf_trace.comp"),
        sources=((PT / "pt_wavefront.c", "pt_wf_trace", "writes_trace"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_shade_bsp@3",
        kernel=KernelSpec("lt2_pt_wf_shade_bsp.comp", spec=0x3),
        sources=((PT / "pt_wavefront.c", "pt_wf_dispatch_bounce_stripe", "writes_shade_bsp"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_shade_model@3",
        kernel=KernelSpec("lt2_pt_wf_shade_model.comp", spec=0x3),
        sources=((PT / "pt_wavefront.c", "pt_wf_dispatch_bounce_stripe", "writes_shade_model"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_half_resolve@3",
        kernel=KernelSpec("lt2_pt_wf_half_resolve.comp", spec=0x3),
        sources=((PT / "pt_wavefront.c", "pt_wf_dispatch_resolve", "writes_reuse"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_half_resolve@7",
        kernel=KernelSpec("lt2_pt_wf_half_resolve.comp", spec=0x7),
        sources=((PT / "pt_wavefront.c", "pt_wf_dispatch_resolve", "writes_reuse"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_half_vis",
        kernel=KernelSpec("lt2_pt_wf_half_vis.comp"),
        sources=((PT / "pt_wavefront.c", "pt_wf_dispatch_resolve", "writes_half_vis"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_compose_rr@6",
        kernel=KernelSpec("lt2_pt_wf_compose_rr.comp", spec=0x6),
        sources=((PT / "pt_wavefront.c", "pt_wf_dispatch_resolve", "writes_reuse"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_compose_rr@46",
        kernel=KernelSpec("lt2_pt_wf_compose_rr.comp", spec=0x46),
        sources=((PT / "pt_wavefront.c", "pt_wf_dispatch_resolve", "writes_reuse"),),
    ),
    DeclaredWriteCheckSpec(
        name="wf_compose_rr@20",
        kernel=KernelSpec("lt2_pt_wf_compose_rr.comp", spec=0x20),
        sources=((PT / "pt_wavefront.c", "pt_wf_dispatch_bounce_stripe", "writes_glass"),),
    ),
    DeclaredWriteCheckSpec(
        name="reblur_temporal@3",
        kernel=KernelSpec("lt2_pt_reblur_temporal.comp", spec=0x3),
        sources=((PT / "pt_denoise.c", "pt_denoise_run", "written_p1"),),
    ),
    DeclaredWriteCheckSpec(
        name="reblur_temporal@7",
        kernel=KernelSpec("lt2_pt_reblur_temporal.comp", spec=0x7),
        sources=((PT / "pt_denoise.c", "pt_denoise_run", "written_p1"),),
    ),
    DeclaredWriteCheckSpec(
        name="reblur_atrous@0",
        kernel=KernelSpec("lt2_pt_reblur_atrous.comp", spec=0x0),
        sources=((PT / "pt_denoise.c", "pt_denoise_run", "written_mid"),),
    ),
    DeclaredWriteCheckSpec(
        name="reblur_atrous@2",
        kernel=KernelSpec("lt2_pt_reblur_atrous.comp", spec=0x2),
        sources=((PT / "pt_denoise.c", "pt_denoise_run", "written_mid"),),
    ),
    DeclaredWriteCheckSpec(
        name="reblur_atrous@1",
        kernel=KernelSpec("lt2_pt_reblur_atrous.comp", spec=0x1),
        sources=((PT / "pt_denoise.c", "pt_denoise_run", "written_last"),),
        # Slot 46 (WF_IMG_PRE_TRANSP) is DLSS-RR only; slot 74 (REBLUR_BLOOM_OUT_SLOT = PT_BLOOM_SLOT_BASE)
        # is appended dynamically via bloom_slot when REBLUR_FLAG_BLOOM_MIP0 is active (Wave 61B).
        gated_off_img_w=frozenset({46, 74}),
    ),
    DeclaredWriteCheckSpec(
        name="reblur_atrous@5",
        kernel=KernelSpec("lt2_pt_reblur_atrous.comp", spec=0x5),
        sources=((PT / "pt_denoise.c", "pt_denoise_run", "written_last"),),
        gated_off_img_w=frozenset({46, 74}),
    ),
    DeclaredWriteCheckSpec(
        name="pt_regir_build",
        kernel=KernelSpec("lt2_pt_regir_build.comp"),
        sources=((PT / "pt_wf_di.c", "pt_wf_di_prepare_regir", "writes_regir"),),
    ),
    DeclaredWriteCheckSpec(
        name="pt_sharc_resolve",
        kernel=KernelSpec("lt2_pt_sharc_resolve.comp"),
        sources=((PT / "pt_wavefront.c", "pt_wf_sharc_resolve", "writes_sharc"),),
    ),
    DeclaredWriteCheckSpec(
        name="pt_hot_lamps_pack",
        kernel=KernelSpec("lt2_pt_hot_lamps_pack.comp"),
        sources=((PT / "pt_wf_resources.c", "pt_wf_ensure_hot_lamps", "writes"),),
    ),
    DeclaredWriteCheckSpec(
        name="pt_lamp_grid",
        kernel=KernelSpec("lt2_pt_lamp_grid.comp"),
        sources=((PT / "pt_wf_di.c", "pt_wf_di_update_lamp_grid", "writes_grid"),),
    ),
)


@dataclass
class CheckReport:
    ok: bool
    declared_write_errors: list[str] = field(default_factory=list)
    declared_write_checked: int = 0
    async_missing_images: list[int] = field(default_factory=list)
    async_stale_images: list[int] = field(default_factory=list)
    async_missing_buffers: list[int] = field(default_factory=list)
    async_stale_buffers: list[int] = field(default_factory=list)
    async_unbound_images: list[int] = field(default_factory=list)
    async_unbound_buffers: list[int] = field(default_factory=list)
    async_reflected_images: list[int] = field(default_factory=list)
    async_reflected_buffers: list[int] = field(default_factory=list)
    async_declared_images: list[int] = field(default_factory=list)
    async_declared_buffers: list[int] = field(default_factory=list)
    unresolved_slots: list[str] = field(default_factory=list)


def run_soundness_checks(
    reflected: dict[tuple[str, tuple[str, ...], int | None], ReflectionResult],
    tables: SlotTables,
) -> CheckReport:
    report = CheckReport(ok=True)

    # 1. Verify every reflected slot resolves to a known name (no `?`)
    seen_unknown: set[str] = set()
    for res in reflected.values():
        for s in sorted(res.img_r | res.img_w):
            if s not in tables.images:
                seen_unknown.add(f"img:{s} ({res.kernel.display_name})")
        for s in sorted(res.buf_r | res.buf_w):
            if s not in tables.buffers:
                seen_unknown.add(f"buf:{s} ({res.kernel.display_name})")
    report.unresolved_slots = sorted(seen_unknown)
    if report.unresolved_slots:
        report.ok = False

    # 2. Cross-check declared C write arrays vs reflected SPIR-V writes
    for chk in DECLARED_WRITE_CHECKS:
        res = reflected[chk.kernel.cache_key]
        decl_img: set[int] = set()
        decl_buf: set[int] = set()
        for c_path, func_name, arr_name in chk.sources:
            di, db = parse_c_declared_writes(c_path, func_name, arr_name, tables)
            decl_img |= di
            decl_buf |= db
        active_img_w = set(res.img_w) - set(chk.gated_off_img_w)
        active_buf_w = set(res.buf_w) - set(chk.gated_off_buf_w)
        missing_img = sorted(active_img_w - decl_img)
        missing_buf = sorted(active_buf_w - decl_buf)
        report.declared_write_checked += 1
        if missing_img:
            names = ", ".join(tables.format_slot("img", s) for s in missing_img)
            report.declared_write_errors.append(f"{chk.name}: undeclared image write(s): {names}")
            report.ok = False
        if missing_buf:
            names = ", ".join(tables.format_slot("buf", s) for s in missing_buf)
            report.declared_write_errors.append(f"{chk.name}: undeclared buffer write(s): {names}")
            report.ok = False

    # 3. Cross-check pt_async_graph.c concurrent slots against all 8 Window-2 async kernels
    decl_async_img, decl_async_buf = parse_async_graph_concurrent_slots(tables, reflected=reflected)
    arm_img, arm_buf = parse_async_graph_arm_bindings(tables)

    refl_async_img, refl_async_buf = compute_async_window2_slot_sets(reflected)

    report.async_reflected_images = sorted(refl_async_img)
    report.async_reflected_buffers = sorted(refl_async_buf)
    report.async_declared_images = sorted(decl_async_img)
    report.async_declared_buffers = sorted(decl_async_buf)

    report.async_missing_images = sorted(refl_async_img - decl_async_img)
    report.async_stale_images = sorted(decl_async_img - refl_async_img)
    report.async_missing_buffers = sorted(refl_async_buf - decl_async_buf)
    report.async_stale_buffers = sorted(decl_async_buf - refl_async_buf)
    report.async_unbound_images = sorted(arm_img - decl_async_img)
    report.async_unbound_buffers = sorted(arm_buf - decl_async_buf)

    if (
        report.async_missing_images
        or report.async_stale_images
        or report.async_missing_buffers
        or report.async_stale_buffers
        or report.async_unbound_images
        or report.async_unbound_buffers
    ):
        report.ok = False

    return report


# ---------------------------------------------------------------------------
# Deterministic Per-Frame Byte Ledger (zero GPU needed)
# ---------------------------------------------------------------------------

@dataclass(frozen=True)
class ImageFormatSpec:
    bpp: int
    # "full": W*H, "half": (W/2)*(H/2), "di": chain DI rate, "fixed": fixed byte size (not screen-scaled)
    rate: str
    fixed_bytes: int = 0
    note: str = ""


# Base image format table derived from port/linux/vulkan/pt/pt_wf_resources.c,
# port/linux/vulkan/pt/pt_denoise.c, xgpu_vulkan_lt2.c, and xgpu_vulkan_lt2_volume.c.
BASE_IMAGE_FORMATS: dict[int, ImageFormatSpec] = {
    # Fixed LUT / sky / light grid / froxel volume resources (negligible compared to screen-space traffic)
    5: ImageFormatSpec(8, "fixed", 1024 * 512 * 8, "SKY RGBA16F"),
    8: ImageFormatSpec(16, "fixed", 4 * 256 * 16, "LIGHTS table RGBA32F"),
    32: ImageFormatSpec(8, "fixed", 64 * 64 * 32 * 4, "OWN_LIGHTS 3D grid"),
    72: ImageFormatSpec(4, "fixed", 256 * 256 * 4, "OWN_EFFECTS tile atlas"),
    80: ImageFormatSpec(8, "fixed", 4 * 160 * 90 * 64 * 8, "OWN_VOLUME froxel grid"),
    83: ImageFormatSpec(16, "fixed", 256 * 256 * 16, "WEATHER_ROOF 256x256 RGBA32F"),
    86: ImageFormatSpec(4, "fixed", 64 * 128 * 4, "BLUE_NOISE 64x128 RGBA8"),
    88: ImageFormatSpec(8, "fixed", 1024 * 1024 * 8, "SKY_MIP 1024x1024 RGBA16F"),
    111: ImageFormatSpec(4, "fixed", 512 * 512 * 4, "SKY_CLOUD_NOISE 512x512 RGBA8"),
    # Metadata (4x1 RGBA32_UINT)
    18: ImageFormatSpec(16, "fixed", 64, "META 4x1 RGBA32_UINT"),
    # Screen-space G-buffer, lighting, guides, and denoiser targets
    12: ImageFormatSpec(8, "full", 0, "FINAL 2*W x H R11G11B10F"),
    19: ImageFormatSpec(4, "full", 0, "PT_RR_DEPTH R32F"),
    20: ImageFormatSpec(8, "full", 0, "PT_RR_NORMAL RGBA16F"),
    21: ImageFormatSpec(4, "full", 0, "PT_RR_DIFFUSE RGBA8"),
    22: ImageFormatSpec(4, "full", 0, "PT_RR_SPECULAR RGBA8"),
    23: ImageFormatSpec(2, "full", 0, "PT_RR_DISTANCE R16F"),
    28: ImageFormatSpec(16, "half", 0, "SPEC_RES_POS_PREV RGBA32_UINT (half-res; RR overrides to R16F full)"),
    29: ImageFormatSpec(8, "half", 0, "SPEC_RES_RAD_PREV RG32_UINT"),
    30: ImageFormatSpec(16, "half", 0, "SPEC_RES_POS_CURR RGBA32_UINT"),
    31: ImageFormatSpec(8, "half", 0, "SPEC_RES_RAD_CURR RG32_UINT"),
    40: ImageFormatSpec(8, "di", 0, "DI_RES_PREV RG32_UINT"),
    41: ImageFormatSpec(8, "di", 0, "DI_RES_CURR RG32_UINT"),
    42: ImageFormatSpec(16, "full", 0, "DI_SURF_PREV RGBA32_UINT"),
    43: ImageFormatSpec(16, "full", 0, "DI_SURF_CURR RGBA32_UINT"),
    44: ImageFormatSpec(16, "full", 0, "PT_MAT RGBA32_UINT"),
    45: ImageFormatSpec(8, "di", 0, "PRIM_RAD RG32_UINT"),
    46: ImageFormatSpec(4, "full", 0, "PRE_TRANSP RGBA8"),
    47: ImageFormatSpec(8, "di", 0, "DI_RES_TEMP RG32_UINT"),
    48: ImageFormatSpec(8, "half", 0, "HALF_REPROJ RG32_UINT"),
    49: ImageFormatSpec(16, "half", 0, "HALF_SURF_CURR RGBA32_UINT"),
    50: ImageFormatSpec(16, "half", 0, "GI_RES_POS_PREV RGBA32_UINT"),
    51: ImageFormatSpec(8, "half", 0, "INDIRECT_HALF RG32_UINT"),
    52: ImageFormatSpec(16, "half", 0, "GI_RES_POS_CURR RGBA32_UINT"),
    53: ImageFormatSpec(8, "half", 0, "HALF_MAT RG32_UINT"),
    57: ImageFormatSpec(16, "full", 0, "REFLECT_GLASS_LAYER RGBA32_UINT"),
    58: ImageFormatSpec(8, "full", 0, "REFLECT_GLASS_LIGHT RGBA16F"),
    62: ImageFormatSpec(4, "full", 0, "REFLECT_GLASS_RATIO RGBA8"),
    64: ImageFormatSpec(16, "full", 0, "FULL_INPUTS RGBA32_UINT"),
    66: ImageFormatSpec(4, "full", 0, "FULL_DIFFUSE_ALBEDO RGBA8"),
    68: ImageFormatSpec(4, "full", 0, "FULL_EMISSION R11G11B10F"),
    82: ImageFormatSpec(8, "half", 0, "VOLUME_SUN half-res RGBA16F"),
    85: ImageFormatSpec(8, "full", 0, "COMPOSE_OUT RGBA16F"),
    89: ImageFormatSpec(8, "full", 0, "REBLUR_GUIDE_PREV RG32_UINT / ATROUS_VAR_IN RG8"),
    90: ImageFormatSpec(2, "full", 0, "ATROUS_VAR_OUT RG8"),
    91: ImageFormatSpec(8, "full", 0, "LIGHT_NOW 2*W x H R11G11B10F"),
    92: ImageFormatSpec(8, "full", 0, "REBLUR_GUIDE RG32_UINT"),
    93: ImageFormatSpec(4, "full", 0, "DECAL_LIGHT R11G11B10F"),
    94: ImageFormatSpec(4, "full", 0, "REBLUR_DIFF_PREV R11G11B10F"),
    95: ImageFormatSpec(4, "full", 0, "REBLUR_SPEC_PREV R11G11B10F"),
    96: ImageFormatSpec(4, "full", 0, "REBLUR_MOM_PREV RGBA8"),
    97: ImageFormatSpec(2, "full", 0, "REBLUR_LEN_PREV RG8"),
    98: ImageFormatSpec(4, "full", 0, "REBLUR_DIFF_CURR R11G11B10F"),
    99: ImageFormatSpec(4, "full", 0, "REBLUR_SPEC_CURR R11G11B10F"),
    100: ImageFormatSpec(4, "full", 0, "REBLUR_MOM_CURR RGBA8"),
    101: ImageFormatSpec(2, "full", 0, "REBLUR_LEN_CURR RG8"),
    102: ImageFormatSpec(4, "full", 0, "ATROUS_DIFF_OUT R11G11B10F (or reactive R16F)"),
    103: ImageFormatSpec(4, "full", 0, "ATROUS_SPEC_OUT R11G11B10F (or half_env RG32_UINT half-res)"),
    113: ImageFormatSpec(8, "full", 0, "PT_VOLUME RGBA16F"),
}


@dataclass(frozen=True)
class ChainPass:
    label: str
    kernel: KernelSpec
    dispatch_scale: float  # fraction of render-resolution pixels executed (1.0=full, 0.25=quarter-area quad/half)
    # Per-pass overrides for rebound/aliased image slots (slot -> ImageFormatSpec)
    slot_overrides: tuple[tuple[int, ImageFormatSpec], ...] = ()
    # Inactive push-constant-gated slots excluded from this pass's steady-state byte count
    skip_read_imgs: frozenset[int] = frozenset()
    skip_write_imgs: frozenset[int] = frozenset()
    # Fraction of active queue rays/pixels touched by this pass (for WF_BUF_* streaming accounting)
    queue_scale: float = 0.0
    # Optional extra SER stages whose accesses union into one hardware ray-tracing pass
    extra_stages: tuple[KernelSpec, ...] = ()


@dataclass(frozen=True)
class ChainConfig:
    name: str
    description: str
    width: int
    height: int
    di_scale: float  # 0.25 for quad-DI, 1.0 for full-res DI
    half_scale: float  # 0.25 for half-res indirect, 1.0 for full-res
    passes: tuple[ChainPass, ...]
    # Deterministic upper-bound regression budget (MiB total screen+queue R+W)
    budget_total_mib: float | None = None


def build_standard_chains() -> tuple[ChainConfig, ...]:
    """Define the shipped Strix Halo and RTX 4090 PT pass chains at 720p shipped & 1080p native."""

    def amd_passes(native_1080p: bool) -> tuple[ChainPass, ...]:
        half_res_spec = 0x7 if native_1080p else 0x3
        atrous_passes = (
            (
                ChainPass(
                    label="reblur_atrous_p0@2",
                    kernel=KernelSpec("lt2_pt_reblur_atrous.comp", spec=0x2),
                    dispatch_scale=1.0,
                    slot_overrides=((89, ImageFormatSpec(4, "full", 0, "reblur_mom RGBA8")),),
                ),
                ChainPass(
                    label="reblur_atrous_p1@0",
                    kernel=KernelSpec("lt2_pt_reblur_atrous.comp", spec=0x0),
                    dispatch_scale=1.0,
                    slot_overrides=((89, ImageFormatSpec(2, "full", 0, "atrous_var RG8")),),
                ),
                ChainPass(
                    label="reblur_atrous_final@5",
                    kernel=KernelSpec("lt2_pt_reblur_atrous.comp", spec=0x5),
                    dispatch_scale=1.0,
                    slot_overrides=(
                        (89, ImageFormatSpec(2, "full", 0, "atrous_var RG8")),
                        (103, ImageFormatSpec(8, "half", 0, "reblur_half_env RG32_UINT half")),
                    ),
                    skip_write_imgs=frozenset({46}),
                ),
            )
            if native_1080p
            else (
                ChainPass(
                    label="reblur_atrous_p0@2",
                    kernel=KernelSpec("lt2_pt_reblur_atrous.comp", spec=0x2),
                    dispatch_scale=1.0,
                    slot_overrides=((89, ImageFormatSpec(4, "full", 0, "reblur_mom RGBA8")),),
                ),
                ChainPass(
                    label="reblur_atrous_final@1",
                    kernel=KernelSpec("lt2_pt_reblur_atrous.comp", spec=0x1),
                    dispatch_scale=1.0,
                    slot_overrides=(
                        (89, ImageFormatSpec(2, "full", 0, "atrous_var RG8")),
                        (103, ImageFormatSpec(8, "half", 0, "reblur_half_env RG32_UINT half")),
                    ),
                    skip_write_imgs=frozenset({46}),
                ),
            )
        )
        return (
            ChainPass(
                label="wf_di_fused_decoupled@36",
                kernel=KernelSpec("lt2_pt_wf_di_fused_decoupled.comp", spec=0x36),
                dispatch_scale=0.25,
                queue_scale=0.25,
            ),
            ChainPass(
                label="wf_bounce_raygen@9",
                kernel=KernelSpec("lt2_pt_wf_bounce_raygen.comp", spec=0x9),
                dispatch_scale=0.25,
                queue_scale=0.25,
            ),
            ChainPass(
                label="wf_trace",
                kernel=KernelSpec("lt2_pt_wf_trace.comp"),
                dispatch_scale=0.25,
                queue_scale=0.25,
            ),
            ChainPass(
                label="wf_shade_bsp@3",
                kernel=KernelSpec("lt2_pt_wf_shade_bsp.comp", spec=0x3),
                dispatch_scale=0.20,
                queue_scale=0.20,
            ),
            ChainPass(
                label="wf_shade_model@3",
                kernel=KernelSpec("lt2_pt_wf_shade_model.comp", spec=0x3),
                dispatch_scale=0.05,
                queue_scale=0.05,
            ),
            ChainPass(
                label=f"wf_half_resolve@{half_res_spec:x}",
                kernel=KernelSpec("lt2_pt_wf_half_resolve.comp", spec=half_res_spec),
                dispatch_scale=0.25,
                queue_scale=0.25,
            ),
            ChainPass(
                label="wf_half_vis",
                kernel=KernelSpec("lt2_pt_wf_half_vis.comp"),
                dispatch_scale=0.125,
                queue_scale=0.125,
            ),
            ChainPass(
                label="reblur_temporal@7",
                kernel=KernelSpec("lt2_pt_reblur_temporal.comp", spec=0x7),
                dispatch_scale=1.0,
                slot_overrides=(
                    (89, ImageFormatSpec(8, "full", 0, "reblur_guide_prev RG32_UINT")),
                    (102, ImageFormatSpec(2, "full", 0, "reblur_reactive R16F")),
                    (103, ImageFormatSpec(8, "half", 0, "reblur_half_env RG32_UINT half")),
                ),
                skip_write_imgs=frozenset({102}) if native_1080p else frozenset(),
                queue_scale=0.25,
            ),
            *atrous_passes,
        )

    def nvidia_passes() -> tuple[ChainPass, ...]:
        return (
            ChainPass(
                label="wf_di_unified@34",
                kernel=KernelSpec("lt2_pt_wf_di_unified.comp", spec=0x34),
                dispatch_scale=1.0,
            ),
            ChainPass(
                label="wf_di_shade_unified_decoupled@1a",
                kernel=KernelSpec("lt2_pt_wf_di_shade_unified.comp", defines=("WF_DECOUPLED_VIS",), spec=0x1A),
                dispatch_scale=1.0,
                # ReSTIR GI/Spec reservoirs (30, 52) are disabled on 4090 DLSS-RR
                skip_write_imgs=frozenset({30, 52}),
                queue_scale=1.0,
            ),
            ChainPass(
                label="wf_di_vis@6",
                kernel=KernelSpec("lt2_pt_wf_di_vis.comp", spec=0x6),
                dispatch_scale=1.0,
                queue_scale=1.0,
            ),
            ChainPass(
                label="ser_bounce (rgen+rchit+rmiss)",
                kernel=KernelSpec("lt2_pt_ser_bounce.rgen"),
                dispatch_scale=1.0,
                skip_write_imgs=frozenset({30, 31, 52}),
                queue_scale=1.0,
                extra_stages=(
                    KernelSpec("lt2_pt_ser_bsp.rchit"),
                    KernelSpec("lt2_pt_ser_model.rchit"),
                    KernelSpec("lt2_pt_ser_aux.rmiss"),
                ),
            ),
            ChainPass(
                label="wf_compose_rr@46",
                kernel=KernelSpec("lt2_pt_wf_compose_rr.comp", spec=0x46),
                dispatch_scale=1.0,
                slot_overrides=((28, ImageFormatSpec(2, "full", 0, "RR_DIST_PREV R16F")),),
                queue_scale=1.0,
            ),
        )

    return (
        ChainConfig(
            name="strix_720p_fsr",
            description="AMD Strix Halo (8060S) — 1280x720 internal + FSR 4 Lite (shipped 1080p)",
            width=1280,
            height=720,
            di_scale=0.25,
            half_scale=0.25,
            passes=amd_passes(native_1080p=False),
            budget_total_mib=380.0,
        ),
        ChainConfig(
            name="strix_1080p_native",
            description="AMD Strix Halo (8060S) — 1920x1080 native + SMAA (Wave 49 perfq reference)",
            width=1920,
            height=1080,
            di_scale=0.25,
            half_scale=0.25,
            passes=amd_passes(native_1080p=True),
            budget_total_mib=938.0,
        ),
        ChainConfig(
            name="rtx4090_720p_dlss_rr",
            description="NVIDIA RTX 4090 — 1280x720 internal + DLSS-RR (shipped 1080p)",
            width=1280,
            height=720,
            di_scale=1.0,
            half_scale=1.0,
            passes=nvidia_passes(),
            budget_total_mib=362.0,
        ),
        ChainConfig(
            name="rtx4090_1080p_dlss_rr",
            description="NVIDIA RTX 4090 — 1920x1080 internal + DLSS-RR (4K render_scale=0.50)",
            width=1920,
            height=1080,
            di_scale=1.0,
            half_scale=1.0,
            passes=nvidia_passes(),
            budget_total_mib=813.0,
        ),
    )


@dataclass
class PassLedgerRow:
    label: str
    img_r_count: int
    img_w_count: int
    buf_r_count: int
    buf_w_count: int
    screen_read_mib: float
    screen_write_mib: float
    queue_read_mib: float
    queue_write_mib: float
    total_read_mib: float
    total_write_mib: float
    read_slots: list[str]
    write_slots: list[str]


@dataclass
class ChainLedger:
    config: ChainConfig
    rows: list[PassLedgerRow]
    total_screen_read_mib: float
    total_screen_write_mib: float
    total_queue_read_mib: float
    total_queue_write_mib: float
    total_read_mib: float
    total_write_mib: float
    total_mib: float
    distinct_screen_images: int
    distinct_buffers: int


def compute_chain_ledger(
    cfg: ChainConfig,
    reflected: dict[tuple[str, tuple[str, ...], int | None], ReflectionResult],
    tables: SlotTables,
) -> ChainLedger:
    """Deterministically compute 1-tap streaming VRAM read & write MiB per pass from SPIR-V reflection."""
    full_pixels = float(cfg.width * cfg.height)
    rows: list[PassLedgerRow] = []
    all_screen_imgs: set[int] = set()
    all_bufs: set[int] = set()

    def img_bytes_for(slot: int, dispatch_scale: float, overrides: dict[int, ImageFormatSpec]) -> tuple[float, bool]:
        spec = overrides.get(slot) or BASE_IMAGE_FORMATS.get(slot)
        if spec is None or spec.rate == "fixed":
            return 0.0, False
        if spec.rate == "full":
            img_scale = 1.0
        elif spec.rate == "half":
            img_scale = cfg.half_scale
        elif spec.rate == "di":
            img_scale = cfg.di_scale
        else:
            img_scale = 1.0
        eff_pixels = full_pixels * min(dispatch_scale, img_scale)
        return eff_pixels * float(spec.bpp), True

    for p in cfg.passes:
        res = reflected[p.kernel.cache_key]
        img_r = set(res.img_r)
        img_w = set(res.img_w)
        buf_r = set(res.buf_r)
        buf_w = set(res.buf_w)
        for extra in p.extra_stages:
            er = reflected[extra.cache_key]
            img_r |= er.img_r
            img_w |= er.img_w
            buf_r |= er.buf_r
            buf_w |= er.buf_w

        img_r -= set(p.skip_read_imgs)
        img_w -= set(p.skip_write_imgs)
        overrides = dict(p.slot_overrides)

        sr_bytes = 0.0
        sw_bytes = 0.0
        for s in img_r:
            b, is_screen = img_bytes_for(s, p.dispatch_scale, overrides)
            sr_bytes += b
            if is_screen:
                all_screen_imgs.add(s)
        for s in img_w:
            b, is_screen = img_bytes_for(s, p.dispatch_scale, overrides)
            sw_bytes += b
            if is_screen:
                all_screen_imgs.add(s)

        qr_bytes = 0.0
        qw_bytes = 0.0
        all_bufs |= buf_r | buf_w
        if p.queue_scale > 0.0:
            q_elems = full_pixels * p.queue_scale
            for bslot in buf_r:
                if bslot in WF_QUEUE_BPP:
                    qr_bytes += q_elems * WF_QUEUE_BPP[bslot][1]
            for bslot in buf_w:
                if bslot in WF_QUEUE_BPP:
                    qw_bytes += q_elems * WF_QUEUE_BPP[bslot][1]

        sr_mib = sr_bytes / MIB
        sw_mib = sw_bytes / MIB
        qr_mib = qr_bytes / MIB
        qw_mib = qw_bytes / MIB
        rows.append(
            PassLedgerRow(
                label=p.label,
                img_r_count=len(img_r),
                img_w_count=len(img_w),
                buf_r_count=len(buf_r),
                buf_w_count=len(buf_w),
                screen_read_mib=sr_mib,
                screen_write_mib=sw_mib,
                queue_read_mib=qr_mib,
                queue_write_mib=qw_mib,
                total_read_mib=sr_mib + qr_mib,
                total_write_mib=sw_mib + qw_mib,
                read_slots=[tables.format_slot("img", s) for s in sorted(img_r)],
                write_slots=[tables.format_slot("img", s) for s in sorted(img_w)],
            )
        )

    tot_sr = sum(r.screen_read_mib for r in rows)
    tot_sw = sum(r.screen_write_mib for r in rows)
    tot_qr = sum(r.queue_read_mib for r in rows)
    tot_qw = sum(r.queue_write_mib for r in rows)
    tot_r = tot_sr + tot_qr
    tot_w = tot_sw + tot_qw
    return ChainLedger(
        config=cfg,
        rows=rows,
        total_screen_read_mib=tot_sr,
        total_screen_write_mib=tot_sw,
        total_queue_read_mib=tot_qr,
        total_queue_write_mib=tot_qw,
        total_read_mib=tot_r,
        total_write_mib=tot_w,
        total_mib=tot_r + tot_w,
        distinct_screen_images=len(all_screen_imgs),
        distinct_buffers=len(all_bufs),
    )


def format_ledger_markdown(ledgers: list[ChainLedger]) -> str:
    out: list[str] = []
    for lg in ledgers:
        c = lg.config
        out.append(f"### {c.name}: {c.description} ({c.width}x{c.height})")
        out.append("")
        out.append(
            "| Pass | img R/W | buf R/W | Screen R (MiB) | Screen W (MiB) | Queue R (MiB) | Queue W (MiB) | Total R (MiB) | Total W (MiB) |"
        )
        out.append("|---|---:|---:|---:|---:|---:|---:|---:|---:|")
        for r in lg.rows:
            out.append(
                f"| `{r.label}` | {r.img_r_count}/{r.img_w_count} | {r.buf_r_count}/{r.buf_w_count} "
                f"| {r.screen_read_mib:6.2f} | {r.screen_write_mib:6.2f} "
                f"| {r.queue_read_mib:6.2f} | {r.queue_write_mib:6.2f} "
                f"| {r.total_read_mib:6.2f} | {r.total_write_mib:6.2f} |"
            )
        budget_note = f" (budget <= {c.budget_total_mib:.1f} MiB)" if c.budget_total_mib is not None else ""
        out.append(
            f"| **TOTAL** ({lg.distinct_screen_images} screen imgs, {lg.distinct_buffers} bufs) | | "
            f"| **{lg.total_screen_read_mib:6.2f}** | **{lg.total_screen_write_mib:6.2f}** "
            f"| **{lg.total_queue_read_mib:6.2f}** | **{lg.total_queue_write_mib:6.2f}** "
            f"| **{lg.total_read_mib:6.2f}** | **{lg.total_write_mib:6.2f}** |"
        )
        out.append("")
        out.append(
            f"Combined Read+Write = **{lg.total_mib:.2f} MiB/frame** "
            f"(Read {lg.total_read_mib:.2f} MiB + Write {lg.total_write_mib:.2f} MiB){budget_note}."
        )
        out.append("")
    return "\n".join(out)


# ---------------------------------------------------------------------------
# Appendix C: HALO_VK_PERF_QUERY hardware counter reader
# ---------------------------------------------------------------------------

_PERFQ_LINE_RE = re.compile(r"perf_query: \[frame (\d+)\] (.+?) \| (.+)$")


def parse_perf_query_log(path: Path) -> tuple[str, dict[int, dict[str, dict[str, float]]]]:
    """Parse a `HALO_VK_PERF_QUERY` log into (mode, {frame: {label: {metric: val}}})."""
    frames: dict[int, dict[str, dict[str, float]]] = {}
    mode = "?"
    with path.open(encoding="utf-8", errors="replace") as fh:
        for line in fh:
            m = re.search(r"perf_query: (mode=.+)$", line)
            if m:
                mode = m.group(1).strip()
            m = _PERFQ_LINE_RE.search(line)
            if not m:
                continue
            frame_id, label, rest = int(m.group(1)), m.group(2).strip(), m.group(3)
            vals: dict[str, float] = {}
            for part in rest.split("|"):
                if "=" in part:
                    key, val = part.strip().split("=", 1)
                    num = re.match(r"-?[0-9.]+", val)
                    vals[key] = float(num.group(0)) if num else 0.0
            frames.setdefault(frame_id, {})[label] = vals
    return mode, frames


def format_perf_query_table(path: Path, last: int = 22, min_share: float = 0.5) -> str:
    mode, frames = parse_perf_query_log(path)
    lines = ["#" * 100, str(path), f"  {mode}"]
    full = sorted(f for f, v in frames.items() if "TOTAL" in v)
    if not full:
        lines.append("  no TOTAL lines found")
        return "\n".join(lines)
    steady = full[-last:]
    keys = list(frames[steady[0]]["TOTAL"].keys())
    labels: set[str] = set()
    for f in steady:
        labels.update(frames[f].keys())
    med = {
        lab: {k: statistics.median([frames[f].get(lab, {}).get(k, 0.0) for f in steady]) for k in keys}
        for lab in labels
    }
    tot = med.pop("TOTAL")
    lines.append(f"  steady frames {steady[0]}..{steady[-1]} ({len(steady)} of {len(full)} with counters)")
    lines.append("  TOTAL medians: " + " | ".join(f"{k}={tot[k]:,.2f}" for k in keys))
    mem = [k for k in keys if k.startswith("vram_")]
    other = [k for k in keys if k not in ("calls", "cycles", "waves", "valu_busy") and k not in mem]
    head = f"  {'label':50}{'calls':>6}{'cycles':>12}{'%cyc':>7}{'busy%':>7}"
    for k in mem:
        head += f"{k + ' MB':>15}{'%':>7}"
    for k in other:
        head += f"{k:>8}"
    lines.append(head)
    for lab, v in sorted(med.items(), key=lambda kv: -kv[1].get("cycles", 0.0)):
        share = 100.0 * v.get("cycles", 0.0) / tot["cycles"] if tot.get("cycles") else 0.0
        big_mem = any(tot.get(k) and 100.0 * v.get(k, 0.0) / tot[k] >= min_share for k in mem)
        if share < min_share and not big_mem:
            continue
        row = f"  {lab[-50:]:50}{v.get('calls', 0.0):>6.0f}{v.get('cycles', 0.0):>12,.0f}{share:>6.1f}%{v.get('valu_busy', 0.0):>7.1f}"
        for k in mem:
            pct = 100.0 * v.get(k, 0.0) / tot[k] if tot.get(k) else 0.0
            row += f"{v.get(k, 0.0):>15.2f}{pct:>6.1f}%"
        for k in other:
            row += f"{v.get(k, 0.0):>8.1f}"
        lines.append(row)
    return "\n".join(lines)


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def _all_required_kernels(need_check: bool, need_ledger: bool, chains: tuple[ChainConfig, ...]) -> list[KernelSpec]:
    specs: list[KernelSpec] = []
    if need_check:
        specs.extend(ASYNC_WINDOW2_KERNELS)
        specs.extend(chk.kernel for chk in DECLARED_WRITE_CHECKS)
    if need_ledger:
        for cfg in chains:
            for p in cfg.passes:
                specs.append(p.kernel)
                specs.extend(p.extra_stages)
    return specs


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Build-time SPIR-V PT pass-graph reflection checker, deterministic byte ledger, and perf-query reader."
    )
    parser.add_argument("kernels", nargs="*", help="Ad-hoc kernels: <shader.comp>[+DEFINE][@hexspec]")
    parser.add_argument("--check", action="store_true", help="Cross-check C declared writes and pt_async_graph.c safety lists")
    parser.add_argument("--ledger", action="store_true", help="Emit deterministic per-frame VRAM byte ledger for AMD & NVIDIA chains")
    parser.add_argument("--json", dest="as_json", action="store_true", help="Emit machine-readable JSON output")
    parser.add_argument("--glslang", default=None, help="Explicit path to glslang / glslangValidator")
    parser.add_argument("--perfq", type=Path, nargs="+", default=None, help="Parse HALO_VK_PERF_QUERY log(s)")
    parser.add_argument("--last", type=int, default=22, help="Number of steady frames for --perfq (default: 22)")
    parser.add_argument("--min-share", type=float, default=0.5, help="Minimum cycle/VRAM share %% for --perfq (default: 0.5)")
    args = parser.parse_args(argv)

    if args.perfq:
        for p in args.perfq:
            print(format_perf_query_table(p, last=args.last, min_share=args.min_share))
        if not args.check and not args.ledger and not args.kernels:
            return 0

    if not args.check and not args.ledger and not args.kernels:
        parser.print_help()
        return 0

    toolchain = find_toolchain(args.glslang)
    if not toolchain.ready:
        print(
            f"pt_reflect: skipping SPIR-V reflection (missing tools: {', '.join(toolchain.missing)}). "
            "Install spirv-tools / glslang to run reflection checks.",
            file=sys.stderr,
        )
        return 0 if not args.check else 2

    tables = load_slot_tables()
    chains = build_standard_chains()

    # Ad-hoc single-kernel reflection mode (Fable Appendix B)
    if args.kernels:
        ad_hoc = [parse_kernel_arg(a) for a in args.kernels]
        reflected_ad_hoc = reflect_many(ad_hoc, toolchain)
        if args.as_json:
            payload = []
            for k in ad_hoc:
                r = reflected_ad_hoc[k.cache_key]
                payload.append(
                    {
                        "kernel": r.kernel.display_name,
                        "spirv_bytes": r.spirv_bytes,
                        "ray_query_inits": r.ray_query_inits,
                        "img_r": [tables.format_slot("img", s) for s in sorted(r.img_r)],
                        "img_w": [tables.format_slot("img", s) for s in sorted(r.img_w)],
                        "buf_r": [tables.format_slot("buf", s) for s in sorted(r.buf_r)],
                        "buf_w": [tables.format_slot("buf", s) for s in sorted(r.buf_w)],
                        "dynamic": list(r.dyn),
                    }
                )
            print(json.dumps(payload, indent=2))
        else:
            for k in ad_hoc:
                r = reflected_ad_hoc[k.cache_key]
                print(f"== {r.kernel.display_name}  ({r.spirv_bytes} B SPIR-V, {r.ray_query_inits} rayQuery init)")
                print("   img R :", ", ".join(tables.format_slot("img", s) for s in sorted(r.img_r)) or "-")
                print("   img W :", ", ".join(tables.format_slot("img", s) for s in sorted(r.img_w)) or "-")
                print("   buf R :", ", ".join(tables.format_slot("buf", s) for s in sorted(r.buf_r)) or "-")
                print("   buf W :", ", ".join(tables.format_slot("buf", s) for s in sorted(r.buf_w)) or "-")
                if r.dyn:
                    print("   dynamic slot index:", len(r.dyn), "chains", sorted({b for b, _ in r.dyn}))
        if not args.check and not args.ledger:
            return 0

    needed = _all_required_kernels(args.check, args.ledger, chains)
    reflected = reflect_many(needed, toolchain)

    check_report: CheckReport | None = None
    if args.check:
        check_report = run_soundness_checks(reflected, tables)

    ledgers: list[ChainLedger] = []
    budget_failures: list[str] = []
    if args.ledger:
        for cfg in chains:
            lg = compute_chain_ledger(cfg, reflected, tables)
            ledgers.append(lg)
            if cfg.budget_total_mib is not None and lg.total_mib > cfg.budget_total_mib:
                budget_failures.append(
                    f"{cfg.name}: total {lg.total_mib:.2f} MiB exceeds deterministic budget {cfg.budget_total_mib:.2f} MiB"
                )

    exit_code = 0
    if check_report is not None and not check_report.ok:
        exit_code = 1
    if budget_failures:
        exit_code = 1

    if args.as_json:
        out_obj: dict[str, Any] = {}
        if check_report is not None:
            out_obj["check"] = {
                "ok": check_report.ok,
                "declared_write_checked": check_report.declared_write_checked,
                "declared_write_errors": check_report.declared_write_errors,
                "unresolved_slots": check_report.unresolved_slots,
                "async_graph": {
                    "reflected_images": check_report.async_reflected_images,
                    "declared_images": check_report.async_declared_images,
                    "missing_images": check_report.async_missing_images,
                    "stale_images": check_report.async_stale_images,
                    "unbound_images": check_report.async_unbound_images,
                    "reflected_buffers": check_report.async_reflected_buffers,
                    "declared_buffers": check_report.async_declared_buffers,
                    "missing_buffers": check_report.async_missing_buffers,
                    "stale_buffers": check_report.async_stale_buffers,
                    "unbound_buffers": check_report.async_unbound_buffers,
                },
            }
        if ledgers:
            out_obj["ledger"] = [
                {
                    "name": lg.config.name,
                    "description": lg.config.description,
                    "width": lg.config.width,
                    "height": lg.config.height,
                    "distinct_screen_images": lg.distinct_screen_images,
                    "distinct_buffers": lg.distinct_buffers,
                    "total_screen_read_mib": round(lg.total_screen_read_mib, 3),
                    "total_screen_write_mib": round(lg.total_screen_write_mib, 3),
                    "total_queue_read_mib": round(lg.total_queue_read_mib, 3),
                    "total_queue_write_mib": round(lg.total_queue_write_mib, 3),
                    "total_read_mib": round(lg.total_read_mib, 3),
                    "total_write_mib": round(lg.total_write_mib, 3),
                    "total_mib": round(lg.total_mib, 3),
                    "budget_total_mib": lg.config.budget_total_mib,
                    "passes": [
                        {
                            "label": r.label,
                            "img_r_count": r.img_r_count,
                            "img_w_count": r.img_w_count,
                            "buf_r_count": r.buf_r_count,
                            "buf_w_count": r.buf_w_count,
                            "screen_read_mib": round(r.screen_read_mib, 3),
                            "screen_write_mib": round(r.screen_write_mib, 3),
                            "queue_read_mib": round(r.queue_read_mib, 3),
                            "queue_write_mib": round(r.queue_write_mib, 3),
                            "total_read_mib": round(r.total_read_mib, 3),
                            "total_write_mib": round(r.total_write_mib, 3),
                            "read_slots": r.read_slots,
                            "write_slots": r.write_slots,
                        }
                        for r in lg.rows
                    ],
                }
                for lg in ledgers
            ]
            out_obj["budget_failures"] = budget_failures
        print(json.dumps(out_obj, indent=2))
        return exit_code

    if ledgers:
        print("## Deterministic Per-Frame PT Byte Ledger (1-tap streaming floor)")
        print("")
        print(format_ledger_markdown(ledgers))

    if check_report is not None:
        status = "PASS" if check_report.ok else "FAIL"
        print(f"## SPIR-V Pass-Graph Reflection Check: {status}")
        print(f"- Declared write arrays verified : {check_report.declared_write_checked}/{len(DECLARED_WRITE_CHECKS)}")
        print(
            f"- Window-2 async image slots     : {len(check_report.async_reflected_images)} reflected == "
            f"{len(check_report.async_declared_images)} in pt_async_graph.c"
        )
        print(
            f"- Window-2 async buffer slots    : {len(check_report.async_reflected_buffers)} reflected == "
            f"{len(check_report.async_declared_buffers)} in pt_async_graph.c"
        )
        print(f"- Unresolved slot names          : {len(check_report.unresolved_slots)}")
        if check_report.declared_write_errors:
            print("FAIL declared writes:")
            for err in check_report.declared_write_errors:
                print(f"  - {err}")
        if check_report.async_missing_images:
            print("FAIL pt_async_graph_image_slot_concurrent missing:", [tables.format_slot("img", s) for s in check_report.async_missing_images])
        if check_report.async_stale_images:
            print("FAIL pt_async_graph_image_slot_concurrent stale:", [tables.format_slot("img", s) for s in check_report.async_stale_images])
        if check_report.async_missing_buffers:
            print("FAIL pt_async_graph_buffer_slot_concurrent missing:", [tables.format_slot("buf", s) for s in check_report.async_missing_buffers])
        if check_report.async_stale_buffers:
            print("FAIL pt_async_graph_buffer_slot_concurrent stale:", [tables.format_slot("buf", s) for s in check_report.async_stale_buffers])
        if check_report.async_unbound_images:
            print("FAIL pt_async_graph_arm binds non-concurrent images:", [tables.format_slot("img", s) for s in check_report.async_unbound_images])
        if check_report.async_unbound_buffers:
            print("FAIL pt_async_graph_arm binds non-concurrent buffers:", [tables.format_slot("buf", s) for s in check_report.async_unbound_buffers])
        if check_report.unresolved_slots:
            print("FAIL unresolved slot names:", check_report.unresolved_slots)

    if budget_failures:
        print("FAIL deterministic byte ledger budget:")
        for bf in budget_failures:
            print(f"  - {bf}")

    return exit_code


if __name__ == "__main__":
    sys.exit(main())
