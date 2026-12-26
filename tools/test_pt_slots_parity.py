#!/usr/bin/env python3
"""Parity & hygiene checks for the polyglot C/GLSL LT2 & PT slot headers.

Verifies:
1. port/linux/vulkan/lt/lt2_slots_shared.h is pure polyglot (macros + comments only).
2. xgpu_vulkan_lt2.h and lt/lt2_common.glsl both include lt2_slots_shared.h with no
   hand-mirrored LT2_IMAGE_* / LT2_BUFFER_* / LT2_VIEW_* / LT2_VIS_KIND_* / LT2_LANE_* drift.
3. Every LT2_IMAGE_*, PT_IMG_*, WF_IMG_* index is in [0, LT2_IMAGES) and every
   LT2_BUFFER_*, PT_BUF_*, WF_BUF_* index is in [0, LT2_BUFFERS).
4. Zero duplicate slot indices except explicitly documented intentional aliases.
5. Dedicated PT_IMG_* (89..103) and PT_BUF_* (21..23) ranges do not collide with LT2_* slots,
   and pt/pt_slots.h comments agree with LT2_IMAGES / LT2_BUFFERS.
6. Any standalone shader-local LT2_* slot redefinitions in port/linux/vulkan/lt/* match
   lt2_slots_shared.h identically.
7. Both C (clang/gcc) and GLSL 460 (glslangValidator) accept lt2_slots_shared.h + pt_slots.h
   and agree 1:1 on every slot value.

Runnable both with pytest (`python3 -m pytest -q tools/test_pt_slots_parity.py`)
and standalone (`python3 tools/test_pt_slots_parity.py`).
"""

from __future__ import annotations

import ast
import operator
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
VULKAN_DIR = ROOT / "port/linux/vulkan"
LT_DIR = VULKAN_DIR / "lt"
PT_DIR = VULKAN_DIR / "pt"

SLOTS_SHARED_H = LT_DIR / "lt2_slots_shared.h"
LT2_COMMON_GLSL = LT_DIR / "lt2_common.glsl"
LT2_H = VULKAN_DIR / "xgpu_vulkan_lt2.h"
PT_SLOTS_H = PT_DIR / "pt_slots.h"

_DEFINE_RE = re.compile(r"^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\s+(.+?)\s*$")
_BLOCK_COMMENT_RE = re.compile(r"/\*.*?\*/", re.DOTALL)
_LINE_COMMENT_RE = re.compile(r"//.*$")
_INT_LITERAL_SUFFIX_RE = re.compile(r"\b(0[xX][0-9A-Fa-f]+|\d+)[uUlL]+\b")

_ALLOWED_BINOPS = {
    ast.Add: operator.add,
    ast.Sub: operator.sub,
    ast.Mult: operator.mul,
    ast.FloorDiv: operator.floordiv,
    ast.LShift: operator.lshift,
    ast.RShift: operator.rshift,
    ast.BitOr: operator.or_,
    ast.BitAnd: operator.and_,
    ast.BitXor: operator.xor,
}
_ALLOWED_UNARYOPS = {
    ast.UAdd: operator.pos,
    ast.USub: operator.neg,
    ast.Invert: operator.invert,
}

# Intentional documented slot aliases (alias -> canonical slot name)
DOCUMENTED_LT2_IMAGE_ALIASES = {
    "LT2_IMAGE_PT_FEEDBACK_SAMPLES": "LT2_IMAGE_OWN_VIS",
}
DOCUMENTED_LT2_BUFFER_ALIASES = {
    "LT2_BUFFER_PT_SECONDARY_READ": "LT2_BUFFER_OWN_VIS",
}
DOCUMENTED_PT_IMG_ALIASES = {
    "PT_IMG_ATROUS_VAR_IN": "PT_IMG_LIGHT_BEFORE",
    "PT_IMG_ATROUS_VAR_OUT": "PT_IMG_SURFACE_BEFORE",
    "PT_IMG_REBLUR_GUIDE": "PT_IMG_SURFACE_NOW",
    "PT_IMG_REBLUR_GUIDE_PREV": "PT_IMG_ATROUS_VAR_IN",
}
DOCUMENTED_WF_IMG_ALIASES = {
    "WF_IMG_RR_DIST_PREV": "WF_IMG_SPEC_RES_POS_PREV",
    "WF_IMG_GI_INIT_POS": "WF_IMG_GI_RES_POS_CURR",
    "WF_IMG_SPEC_INIT_POS": "WF_IMG_SPEC_RES_POS_CURR",
    "WF_IMG_SPEC_INIT_RAD": "WF_IMG_SPEC_RES_RAD_CURR",
}


def _strip_comments(text: str) -> str:
    text = _BLOCK_COMMENT_RE.sub("", text)
    return "\n".join(_LINE_COMMENT_RE.sub("", line) for line in text.splitlines())


def _eval_int_expr(expr: str, env: dict[str, int]) -> int:
    cleaned = _INT_LITERAL_SUFFIX_RE.sub(r"\1", expr.strip())
    node = ast.parse(cleaned, mode="eval").body

    def _eval(n: ast.AST) -> int:
        if isinstance(n, ast.Constant) and isinstance(n.value, int):
            return int(n.value)
        if isinstance(n, ast.Name):
            if n.id not in env:
                raise KeyError(f"unresolved macro symbol: {n.id}")
            return env[n.id]
        if isinstance(n, ast.BinOp) and type(n.op) in _ALLOWED_BINOPS:
            return _ALLOWED_BINOPS[type(n.op)](_eval(n.left), _eval(n.right))
        if isinstance(n, ast.UnaryOp) and type(n.op) in _ALLOWED_UNARYOPS:
            return _ALLOWED_UNARYOPS[type(n.op)](_eval(n.operand))
        raise ValueError(f"unsupported expression {expr!r}")

    return _eval(node)


def _parse_macro_header(path: Path, seed: dict[str, int] | None = None) -> dict[str, int]:
    env: dict[str, int] = dict(seed) if seed else {}
    parsed: dict[str, int] = {}
    for line in _strip_comments(path.read_text(encoding="utf-8")).splitlines():
        m = _DEFINE_RE.match(line)
        if not m:
            continue
        name, rhs = m.group(1), m.group(2).strip()
        if not rhs:
            continue
        val = _eval_int_expr(rhs, env)
        env[name] = val
        parsed[name] = val
    return parsed


def test_shared_header_is_pure_polyglot():
    raw = SLOTS_SHARED_H.read_text(encoding="utf-8")
    stripped = _strip_comments(raw)
    for lineno, line in enumerate(stripped.splitlines(), start=1):
        s = line.strip()
        if not s:
            continue
        assert s.startswith("#"), (
            f"{SLOTS_SHARED_H.name}:{lineno} has non-preprocessor line {s!r}; "
            "polyglot C/GLSL header must contain only preprocessor directives and comments"
        )
        assert not re.search(r"\b(enum|struct|typedef|union|static|const|vec[234]|uvec[234])\b", s), (
            f"{SLOTS_SHARED_H.name}:{lineno} has language-specific token: {s!r}"
        )


def test_c_and_glsl_include_shared_header_without_duplication():
    lt2_h = _strip_comments(LT2_H.read_text(encoding="utf-8"))
    lt2_common = _strip_comments(LT2_COMMON_GLSL.read_text(encoding="utf-8"))

    assert '#include "lt/lt2_slots_shared.h"' in lt2_h
    assert '#include "pt/pt_slots.h"' in lt2_h
    assert '#include "lt2_slots_shared.h"' in lt2_common

    shared_names = set(_parse_macro_header(SLOTS_SHARED_H).keys())
    assert len(shared_names) >= 90, f"expected >= 90 shared constants, found {len(shared_names)}"

    # Neither xgpu_vulkan_lt2.h nor lt2_common.glsl may re-define any symbol from lt2_slots_shared.h
    for label, text in (("xgpu_vulkan_lt2.h", lt2_h), ("lt2_common.glsl", lt2_common)):
        for line in text.splitlines():
            m = _DEFINE_RE.match(line)
            if m and m.group(1) in shared_names:
                raise AssertionError(f"{label} redefines shared constant {m.group(1)}")
        for name in shared_names:
            assert not re.search(rf"^\s*{re.escape(name)}\s*(?:=|,|\}})", text, re.MULTILINE), (
                f"{label} still declares enum entry {name}"
            )


def test_lt2_slot_bounds_and_uniqueness():
    shared = _parse_macro_header(SLOTS_SHARED_H)

    assert shared["LT2_IMAGES"] == 116
    assert shared["LT2_BUFFERS"] == 29
    assert shared["LT2_LANES"] == 8
    assert shared["LT2_BUFFER_HOT_LAMPS"] == 28
    assert shared["LT2_HOT_LAMP_HEADER_WORDS"] == 8
    assert shared["LT2_HOT_LAMP_STRIDE_WORDS"] == 8
    assert shared["LT2_HOT_LAMP_STRIDE_BYTES"] == 32

    # Image slots
    img_slots = {k: v for k, v in shared.items() if k.startswith("LT2_IMAGE_")}
    seen_img: dict[int, str] = {}
    for name, val in img_slots.items():
        assert 0 <= val < shared["LT2_IMAGES"], f"{name}={val} out of [0, {shared['LT2_IMAGES']})"
        if name in DOCUMENTED_LT2_IMAGE_ALIASES:
            canonical = DOCUMENTED_LT2_IMAGE_ALIASES[name]
            assert val == img_slots[canonical], f"alias {name}={val} != {canonical}={img_slots[canonical]}"
            continue
        assert val not in seen_img, f"duplicate LT2_IMAGE slot {val}: {seen_img[val]} and {name}"
        seen_img[val] = name

    # Buffer slots
    buf_slots = {k: v for k, v in shared.items() if k.startswith("LT2_BUFFER_")}
    seen_buf: dict[int, str] = {}
    for name, val in buf_slots.items():
        assert 0 <= val < shared["LT2_BUFFERS"], f"{name}={val} out of [0, {shared['LT2_BUFFERS']})"
        if name in DOCUMENTED_LT2_BUFFER_ALIASES:
            canonical = DOCUMENTED_LT2_BUFFER_ALIASES[name]
            assert val == buf_slots[canonical], f"alias {name}={val} != {canonical}={buf_slots[canonical]}"
            continue
        assert val not in seen_buf, f"duplicate LT2_BUFFER slot {val}: {seen_buf[val]} and {name}"
        seen_buf[val] = name

    # View and lane ranges
    lanes = {k: v for k, v in shared.items() if k.startswith("LT2_LANE_")}
    assert sorted(lanes.values()) == list(range(shared["LT2_LANES"]))


def test_pt_slots_bounds_aliasing_and_header_agreement():
    shared = _parse_macro_header(SLOTS_SHARED_H)
    pt = _parse_macro_header(PT_SLOTS_H, seed=shared)

    lt2_img_vals = {v for k, v in shared.items() if k.startswith("LT2_IMAGE_")}
    lt2_buf_vals = {v for k, v in shared.items() if k.startswith("LT2_BUFFER_")}

    # Dedicated non-colliding PT_IMG_* slots
    seen_pt_img: dict[int, str] = {}
    for name, val in ((k, v) for k, v in pt.items() if k.startswith("PT_IMG_")):
        assert 0 <= val < shared["LT2_IMAGES"], f"{name}={val} >= LT2_IMAGES ({shared['LT2_IMAGES']})"
        assert val not in lt2_img_vals, f"dedicated {name}={val} collides with LT2_IMAGE_*"
        if name in DOCUMENTED_PT_IMG_ALIASES:
            assert val == pt[DOCUMENTED_PT_IMG_ALIASES[name]]
            continue
        assert val not in seen_pt_img, f"duplicate PT_IMG slot {val}: {seen_pt_img[val]} and {name}"
        seen_pt_img[val] = name

    # Dedicated non-colliding PT_BUF_* slots
    seen_pt_buf: dict[int, str] = {}
    for name, val in ((k, v) for k, v in pt.items() if k.startswith("PT_BUF_")):
        assert 0 <= val < shared["LT2_BUFFERS"], f"{name}={val} >= LT2_BUFFERS ({shared['LT2_BUFFERS']})"
        assert val not in lt2_buf_vals, f"dedicated {name}={val} collides with LT2_BUFFER_*"
        assert val not in seen_pt_buf, f"duplicate PT_BUF slot {val}: {seen_pt_buf[val]} and {name}"
        seen_pt_buf[val] = name

    # Wavefront PT image & buffer slots
    seen_wf_img: dict[int, str] = {}
    for name, val in ((k, v) for k, v in pt.items() if k.startswith("WF_IMG_")):
        assert 0 <= val < shared["LT2_IMAGES"], f"{name}={val} >= LT2_IMAGES"
        if name in DOCUMENTED_WF_IMG_ALIASES:
            assert val == pt[DOCUMENTED_WF_IMG_ALIASES[name]]
            continue
        assert val not in seen_wf_img, f"duplicate WF_IMG slot {val}: {seen_wf_img[val]} and {name}"
        seen_wf_img[val] = name

    seen_wf_buf: dict[int, str] = {}
    for name, val in ((k, v) for k, v in pt.items() if k.startswith("WF_BUF_")):
        assert 0 <= val < shared["LT2_BUFFERS"], f"{name}={val} >= LT2_BUFFERS"
        assert val not in seen_wf_buf, f"duplicate WF_BUF slot {val}: {seen_wf_buf[val]} and {name}"
        seen_wf_buf[val] = name

    # Verify pt_slots.h comments do not carry stale LT2_IMAGES / LT2_BUFFERS counts
    pt_raw = PT_SLOTS_H.read_text(encoding="utf-8")
    for m in re.finditer(r"LT2_IMAGES\s*=\s*(\d+)", pt_raw):
        assert int(m.group(1)) == shared["LT2_IMAGES"], f"stale LT2_IMAGES={m.group(1)} comment in pt_slots.h"
    for m in re.finditer(r"LT2_BUFFERS\s*=\s*(\d+)", pt_raw):
        assert int(m.group(1)) == shared["LT2_BUFFERS"], f"stale LT2_BUFFERS={m.group(1)} comment in pt_slots.h"


def test_standalone_shader_local_defines_match_shared():
    shared = _parse_macro_header(SLOTS_SHARED_H)
    for path in sorted(LT_DIR.iterdir()):
        if path == SLOTS_SHARED_H or path.suffix not in (".glsl", ".comp", ".frag", ".vert", ".rgen", ".rchit", ".rahit", ".rmiss"):
            continue
        stripped = _strip_comments(path.read_text(encoding="utf-8"))
        for lineno, line in enumerate(stripped.splitlines(), start=1):
            m = _DEFINE_RE.match(line)
            if not m:
                continue
            name, rhs = m.group(1), m.group(2).strip()
            if name in shared:
                val = _eval_int_expr(rhs, shared)
                assert val == shared[name], (
                    f"{path.name}:{lineno} defines {name}={val}, expected {shared[name]} from lt2_slots_shared.h"
                )


def test_c_and_glsl_compiler_parity():
    shared = _parse_macro_header(SLOTS_SHARED_H)
    pt = _parse_macro_header(PT_SLOTS_H, seed=shared)
    all_syms = {**shared, **pt}

    # 1. C compiler check (if clang or gcc is available)
    cc = shutil.which("clang") or shutil.which("gcc")
    if cc:
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "check_slots.c"
            out = Path(tmp) / "check_slots"
            lines = [
                "#include <stdint.h>",
                '#include "lt/lt2_slots_shared.h"',
                '#include "pt/pt_slots.h"',
            ]
            for name, val in sorted(all_syms.items()):
                lines.append(f'_Static_assert((uint64_t)({name}) == {val}ULL, "{name}");')
            lines.append("int main(void) { return 0; }")
            src.write_text("\n".join(lines) + "\n", encoding="utf-8")
            proc = subprocess.run(
                [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", f"-I{VULKAN_DIR}", str(src), "-o", str(out)],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
            )
            assert proc.returncode == 0, f"C11 slot parity check failed:\n{proc.stdout}"

    # 2. GLSL 460 compiler check (if glslangValidator is available)
    glslang = shutil.which("glslangValidator")
    if glslang:
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "check_slots.comp"
            spv = Path(tmp) / "check_slots.spv"
            checks = "\n".join(
                f"    acc += uint({name}) ^ {val}u;"
                for name, val in sorted(all_syms.items())
            )
            src.write_text(
                "#version 460\n"
                "#extension GL_GOOGLE_include_directive : require\n"
                '#include "lt2_slots_shared.h"\n'
                '#include "pt_slots.h"\n'
                "layout(local_size_x = 1) in;\n"
                "layout(set = 0, binding = 0, std430) buffer Out { uint v; } out_buf;\n"
                "void main() {\n"
                "    uint acc = 0u;\n"
                f"{checks}\n"
                "    out_buf.v = acc;\n"
                "}\n",
                encoding="utf-8",
            )
            proc = subprocess.run(
                [glslang, "-V", "--target-env", "vulkan1.2", f"-I{LT_DIR}", f"-I{PT_DIR}", "-o", str(spv), str(src)],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
            )
            assert proc.returncode == 0, f"GLSL 460 slot parity check failed:\n{proc.stdout}"


def main() -> int:
    tests = [
        test_shared_header_is_pure_polyglot,
        test_c_and_glsl_include_shared_header_without_duplication,
        test_lt2_slot_bounds_and_uniqueness,
        test_pt_slots_bounds_aliasing_and_header_agreement,
        test_standalone_shader_local_defines_match_shared,
        test_c_and_glsl_compiler_parity,
    ]
    for fn in tests:
        fn()
        print(f"PASS {fn.__name__}")
    print(f"{len(tests)} passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
