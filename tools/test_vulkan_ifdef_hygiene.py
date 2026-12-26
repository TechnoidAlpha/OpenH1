#!/usr/bin/env python3
"""Vulkan preprocessor `#ifdef` hygiene check.

Prevents silent feature disablement caused by testing a C `enum` constant
(or `static const` 64-bit flag bit) with `#ifdef` / `#ifndef` / `defined(...)`,
which evaluates to FALSE with zero compiler warnings (e.g. Wave 31.1's bug:
`#ifdef VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT` instead of
`#ifdef VK_EXT_opacity_micromap`).

Verifies:
1. Parses `vulkan_core.h` to collect all `#define VK_*` macros, all C `enum`
   constants starting with `VK_`, and all `static const` `VK_*` 64-bit flag
   constants.
2. Scans every `.c`, `.h`, and `.inc` file under `port/linux/vulkan/` (and
   `port/android/`, `port/windows/`, `port/macos/` when present) for
   `#ifdef VK_*`, `#ifndef VK_*`, and `defined(VK_*)` / `defined VK_*`.
3. Fails if any preprocessor guard tests a `VK_*` enum or `static const`
   constant that is not a `#define` macro.
4. Self-tests that a synthetic `#ifdef VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT`
   (plus `#ifndef`, `defined(...)`, and 64-bit `static const` flag guards) is
   caught and rejected, while valid `#ifdef VK_EXT_opacity_micromap` passes.

Runnable both with pytest (`python3 -m pytest -q tools/test_vulkan_ifdef_hygiene.py`)
and standalone (`python3 tools/test_vulkan_ifdef_hygiene.py`).
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
SCAN_DIRS = (
    ROOT / "port/linux/vulkan",
    ROOT / "port/android",
    ROOT / "port/windows",
    ROOT / "port/macos",
)
SCAN_SUFFIXES = {".c", ".h", ".inc"}

_BLOCK_COMMENT_RE = re.compile(r"/\*.*?\*/", re.DOTALL)
_LINE_COMMENT_RE = re.compile(r"//[^\n]*")
_DEFINE_VK_RE = re.compile(r"^\s*#\s*define\s+(VK_[A-Za-z0-9_]+)\b", re.MULTILINE)
_ENUM_BLOCK_RE = re.compile(r"\benum\b[^{;]*\{([^}]*)\}", re.DOTALL)
_ENUM_IDENT_RE = re.compile(r"^\s*(VK_[A-Za-z0-9_]+)\s*(?:=|,\s*$|$)", re.MULTILINE)
_STATIC_CONST_VK_RE = re.compile(
    r"^\s*static\s+const\s+[A-Za-z0-9_]+\s+(VK_[A-Za-z0-9_]+)\s*=",
    re.MULTILINE,
)

_IFDEF_RE = re.compile(r"^\s*#\s*if(?:n)?def\s+(VK_[A-Za-z0-9_]+)\b")
_IF_ELIF_RE = re.compile(r"^\s*#\s*(?:if|elif)\b(.*)$")
_DEFINED_VK_RE = re.compile(r"\bdefined\s*(?:\(\s*(VK_[A-Za-z0-9_]+)\s*\)|(VK_[A-Za-z0-9_]+)\b)")


@dataclass(frozen=True)
class VulkanSymbols:
    header: Path
    macros: frozenset[str]
    enum_constants: frozenset[str]
    static_consts: frozenset[str]

    @property
    def non_macro_constants(self) -> frozenset[str]:
        return (self.enum_constants | self.static_consts) - self.macros


@dataclass(frozen=True)
class GuardViolation:
    path: str
    line: int
    symbol: str
    kind: str
    directive: str


def find_vulkan_core_h() -> Path:
    """Locate vulkan_core.h from the build tree or system Vulkan headers."""
    candidates = sorted(ROOT.glob("build/*/third_party/vulkan-headers/vulkan/vulkan_core.h"))
    for path in candidates:
        if path.is_file():
            return path
    for fallback in (
        Path("/usr/include/vulkan/vulkan_core.h"),
        Path("/usr/local/include/vulkan/vulkan_core.h"),
    ):
        if fallback.is_file():
            return fallback
    raise FileNotFoundError(
        "Could not locate vulkan_core.h in build/*/third_party/vulkan-headers/vulkan/ "
        "or /usr/include/vulkan/vulkan_core.h"
    )


def _strip_comments_preserve_lines(text: str) -> str:
    """Replace C comments with spaces while preserving line numbers."""
    def _blank_block(match: re.Match[str]) -> str:
        return "\n" * match.group(0).count("\n")

    no_blocks = _BLOCK_COMMENT_RE.sub(_blank_block, text)
    return _LINE_COMMENT_RE.sub("", no_blocks)


def parse_vulkan_core_h(path: Path) -> VulkanSymbols:
    """Extract #define VK_* macros, enum VK_* constants, and static const VK_* symbols."""
    cleaned = _strip_comments_preserve_lines(path.read_text(encoding="utf-8", errors="replace"))
    macros = frozenset(_DEFINE_VK_RE.findall(cleaned))
    enums: set[str] = set()
    for block in _ENUM_BLOCK_RE.findall(cleaned):
        for name in _ENUM_IDENT_RE.findall(block):
            enums.add(name)
    static_consts = frozenset(_STATIC_CONST_VK_RE.findall(cleaned))
    return VulkanSymbols(
        header=path,
        macros=macros,
        enum_constants=frozenset(enums),
        static_consts=static_consts,
    )


def _logical_directives(text: str) -> list[tuple[int, str]]:
    """Return (1-based start line, logical directive line) for preprocessor lines."""
    cleaned = _strip_comments_preserve_lines(text)
    raw_lines = cleaned.splitlines()
    directives: list[tuple[int, str]] = []
    i = 0
    n = len(raw_lines)
    while i < n:
        line = raw_lines[i]
        start_line = i + 1
        while line.endswith("\\") and i + 1 < n:
            i += 1
            line = line[:-1] + " " + raw_lines[i]
        if line.lstrip().startswith("#"):
            directives.append((start_line, line))
        i += 1
    return directives


def scan_source_text(text: str, label: str, symbols: VulkanSymbols) -> tuple[int, list[GuardViolation]]:
    """Scan C/header source text for invalid `#ifdef`/`#ifndef`/`defined()` VK_* guards."""
    checked_guards = 0
    violations: list[GuardViolation] = []
    for lineno, line in _logical_directives(text):
        found: list[str] = []
        m = _IFDEF_RE.match(line)
        if m:
            found.append(m.group(1))
        else:
            m_if = _IF_ELIF_RE.match(line)
            if m_if:
                expr = m_if.group(1)
                for dm in _DEFINED_VK_RE.finditer(expr):
                    found.append(dm.group(1) or dm.group(2))
        for sym in found:
            checked_guards += 1
            if sym in symbols.macros:
                continue
            if sym in symbols.enum_constants:
                violations.append(
                    GuardViolation(label, lineno, sym, "C enum constant", line.strip())
                )
            elif sym in symbols.static_consts:
                violations.append(
                    GuardViolation(label, lineno, sym, "static const VkFlags64 constant", line.strip())
                )
    return checked_guards, violations


def iter_source_files() -> list[Path]:
    files: list[Path] = []
    for base in SCAN_DIRS:
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if path.is_file() and path.suffix in SCAN_SUFFIXES:
                files.append(path)
    return files


def test_vulkan_header_symbol_extraction() -> None:
    """Verify vulkan_core.h parsing distinguishes macros from C enum / static const symbols."""
    symbols = parse_vulkan_core_h(find_vulkan_core_h())
    assert len(symbols.macros) > 500, f"expected >500 VK_* macros, got {len(symbols.macros)}"
    assert len(symbols.enum_constants) > 1000, (
        f"expected >1000 VK_* enum constants, got {len(symbols.enum_constants)}"
    )
    assert "VK_EXT_opacity_micromap" in symbols.macros
    assert "VK_KHR_ray_tracing_pipeline" in symbols.macros
    assert "VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT" in symbols.enum_constants
    assert "VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT" not in symbols.macros


def test_synthetic_enum_ifdef_rejected() -> None:
    """Self-test: synthetic `#ifdef VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT` is caught."""
    symbols = parse_vulkan_core_h(find_vulkan_core_h())

    bad_samples = [
        "#ifdef VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT\n#endif\n",
        "#ifndef VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT\n#endif\n",
        "#if defined(VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT)\n#endif\n",
        "#if defined(VK_KHR_ray_tracing_pipeline) && \\\n    defined(VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT)\n#endif\n",
    ]
    for sample in bad_samples:
        checked, violations = scan_source_text(sample, "<synthetic>", symbols)
        assert checked >= 1
        assert any(
            v.symbol == "VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT"
            for v in violations
        ), f"failed to catch enum guard in sample: {sample!r}"

    if "VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR" in symbols.static_consts:
        _, sc_violations = scan_source_text(
            "#ifdef VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR\n#endif\n",
            "<synthetic-flags2>",
            symbols,
        )
        assert len(sc_violations) == 1
        assert sc_violations[0].symbol == "VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR"

    good_sample = (
        "/* #ifdef VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT */\n"
        "// #ifdef VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT\n"
        "#ifdef VK_EXT_opacity_micromap\n"
        "#if defined(VK_KHR_ray_tracing_pipeline) && defined(VK_NV_ray_tracing_invocation_reorder)\n"
        "#endif\n"
        "#endif\n"
    )
    checked, violations = scan_source_text(good_sample, "<synthetic-good>", symbols)
    assert checked == 3
    assert violations == [], f"unexpected violations on valid guards: {violations}"


def test_port_vulkan_ifdef_hygiene() -> None:
    """Every `#ifdef`/`#ifndef`/`defined()` VK_* guard in port/ must test a real `#define` macro."""
    symbols = parse_vulkan_core_h(find_vulkan_core_h())
    files = iter_source_files()
    assert files, "no source files discovered under port/"

    total_guards = 0
    violations: list[GuardViolation] = []
    for path in files:
        rel = path.relative_to(ROOT).as_posix()
        checked, file_violations = scan_source_text(
            path.read_text(encoding="utf-8", errors="replace"),
            rel,
            symbols,
        )
        total_guards += checked
        violations.extend(file_violations)

    assert total_guards > 0, "expected to find Vulkan preprocessor guards in port/linux/vulkan/"
    if violations:
        lines = [
            f"Found {len(violations)} invalid Vulkan preprocessor guard(s) testing non-macro constants "
            f"(header: {symbols.header}):"
        ]
        for v in violations:
            lines.append(
                f"  {v.path}:{v.line}: `{v.symbol}` is a {v.kind}, NOT a `#define` macro "
                f"(guard: `{v.directive}`)"
            )
        raise AssertionError("\n".join(lines))


def main() -> int:
    symbols = parse_vulkan_core_h(find_vulkan_core_h())
    tests = [
        test_vulkan_header_symbol_extraction,
        test_synthetic_enum_ifdef_rejected,
        test_port_vulkan_ifdef_hygiene,
    ]
    for fn in tests:
        fn()
        print(f"PASS {fn.__name__}")

    files = iter_source_files()
    total_guards = 0
    for path in files:
        checked, _ = scan_source_text(
            path.read_text(encoding="utf-8", errors="replace"),
            path.relative_to(ROOT).as_posix(),
            symbols,
        )
        total_guards += checked
    print(
        f"OK: audited {len(files)} files, {total_guards} VK_* preprocessor guards "
        f"against {symbols.header} ({len(symbols.macros)} macros, "
        f"{len(symbols.enum_constants)} enum constants, {len(symbols.static_consts)} static consts)."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
