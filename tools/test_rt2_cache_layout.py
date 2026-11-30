"""The radiance cache's buffer layout (port/linux/vulkan/lt/indirect_cache.glsl, its modes in lt/indirect.glsl; the
backend's draws and buffer in xgpu_vulkan_lt_indirect.c): the two sides agree on the buckets, the entries' words, the
update's and the resolve's draws and the mode flags; an entry's fields fit it without overlapping; the modes' flags
are bits of their own. Reads the sources only (no build, no rig)."""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LT = ROOT / "port/linux/vulkan/lt"
CACHE = LT / "indirect_cache.glsl"
MODES = LT / "indirect.glsl"
BACKEND = ROOT / "port/linux/vulkan/xgpu_vulkan_lt_indirect.c"
# an entry's fields (indirect_cache.glsl's E_*): their words
FIELDS = {"E_STATIC": 6, "E_DYNAMIC": 6, "E_CENTROID": 3, "E_STATIC_COUNT": 1, "E_DYNAMIC_COUNT": 1, "E_STAMP": 1,
          "E_HASHES": 1, "E_MOVED": 1, "E_SUM_STATIC": 12, "E_SUM_DYNAMIC": 12, "E_SUM_OFFSET": 3, "E_MIDDLE": 3,
          "E_SUM_COUNT": 1, "E_SUM_MOVED": 1}
# the modes the cache adds (indirect.glsl's name, the backend's)
CACHE_MODES = {"CACHE_UPDATE": "INDIRECT_CACHE_UPDATE", "CACHE_RESOLVE": "INDIRECT_CACHE_RESOLVE",
               "CACHE_CLEAR": "INDIRECT_CACHE_CLEAR", "CACHE_KEEP": "INDIRECT_CACHE_KEEP",
               "CACHE_ON": "INDIRECT_CACHE_ON"}
# lt/e1.frag's flags that the indirect kernel's draws carry beside its modes (GUIDES: the denoisers' guides)
KERNEL = LT / "e1.frag"
KERNEL_FLAGS = ("GUIDES",)


def defines(path):
    """a file's #defines whose value is a plain number (u suffix dropped)"""
    out = {}
    for name, value in re.findall(r"^#define (\w+) +([0-9]+)u?\b\s*$", path.read_text(), flags=re.M):
        out[name] = int(value)
    return out


def failures():
    problems = []
    glsl, modes, c = defines(CACHE), defines(MODES), defines(BACKEND)
    for mine, theirs in (("CACHE_BUCKETS", "INDIRECT_CACHE_BUCKETS"), ("CACHE_BUCKET", "INDIRECT_CACHE_BUCKET"),
                         ("CACHE_ENTRY_WORDS", "INDIRECT_CACHE_ENTRY_WORDS"),
                         ("CACHE_PATH_SIDE", "INDIRECT_CACHE_PATH_SIDE")):
        if glsl.get(mine) is None or glsl.get(mine) != c.get(theirs):
            problems.append(f"{mine} {glsl.get(mine)} (GLSL) != {theirs} {c.get(theirs)} (backend)")
    words = glsl.get("CACHE_ENTRY_WORDS", 0)
    used = []
    for field, size in FIELDS.items():
        if field not in glsl:
            problems.append(f"{field} not defined")
            continue
        used.append((glsl[field], glsl[field] + size, field))
    used.sort()
    for (a0, a1, a), (b0, b1, b) in zip(used, used[1:]):
        if b0 < a1:
            problems.append(f"{a} ({a0}-{a1 - 1}) overlaps {b} ({b0}-{b1 - 1})")
    if used and used[-1][1] > words:
        problems.append(f"{used[-1][2]} ends at {used[-1][1]}, past the entry's {words} words")
    # (the backend's words: the overflow marks, the keys, the entries; the GLSL's are the same three parts)
    text = CACHE.read_text()
    if "#define CACHE_KEYS CACHE_BUCKETS" not in text or \
            "#define CACHE_DATA (CACHE_KEYS + CACHE_ENTRIES)" not in text or \
            "#define CACHE_WORDS (CACHE_DATA + CACHE_ENTRIES * CACHE_ENTRY_WORDS)" not in text:
        problems.append("indirect_cache.glsl's buffer parts changed: the backend's INDIRECT_CACHE_WORDS must follow")
    backend = BACKEND.read_text()
    if not re.search(r"#define INDIRECT_CACHE_WORDS \(INDIRECT_CACHE_BUCKETS \+ INDIRECT_CACHE_BUCKETS \* "
                     r"INDIRECT_CACHE_BUCKET \* \\\n\t\(1u \+ INDIRECT_CACHE_ENTRY_WORDS\)\)", backend):
        problems.append("xgpu_vulkan_lt_indirect.c's INDIRECT_CACHE_WORDS is not the overflow marks, keys and entries")
    if "#define INDIRECT_CACHE_BYTES ((uint64_t)INDIRECT_CACHE_WORDS * 4u * 2u)" not in backend:
        problems.append("the buffer is not twice the cache (the checkpoint's kept half)")
    # (the resolve's draw: a texel a bucket, CACHE_PATH_SIDE wide, every bucket once)
    side = glsl.get("CACHE_PATH_SIDE", 1)
    if glsl.get("CACHE_BUCKETS", 0) % side:
        problems.append("the buckets are no whole number of the resolve's rows")
    # (a bucket's index and the key's are masks: powers of two)
    for name in ("CACHE_BUCKETS", "CACHE_BUCKET"):
        value = glsl.get(name, 0)
        if value <= 0 or value & (value - 1):
            problems.append(f"{name} {value} is not a power of two")
    # (the modes: each the backend's value, each a bit no other mode of the kernel takes)
    for mine, theirs in CACHE_MODES.items():
        if modes.get(mine) is None or modes.get(mine) != c.get(theirs):
            problems.append(f"{mine} {modes.get(mine)} (indirect.glsl) != {theirs} {c.get(theirs)} (backend)")
    flags = {name: value for name, value in modes.items() if value >= 4096 and not name.startswith(("GRID_W", "GRID_H",
                                                                                                   "GRID_D"))}
    kernel = defines(KERNEL)
    flags.update({"e1.frag " + name: kernel[name] for name in KERNEL_FLAGS if kernel.get(name, 0) >= 4096})
    seen = {}
    for name, value in flags.items():
        if value & (value - 1):
            problems.append(f"mode {name} {value} is not one bit")
        if value in seen:
            problems.append(f"modes {seen[value]} and {name} share bit {value}")
        seen[value] = name
    if any(value >= 1 << 31 for value in flags.values()):
        problems.append("a mode past bit 30 (control.w is a signed int)")
    return problems


def test_cache_layout():
    assert failures() == []


if __name__ == "__main__":
    problems = failures()
    print("\n".join(problems) or "the radiance cache's layout agrees")
    sys.exit(1 if problems else 0)
