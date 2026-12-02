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
          "E_SUM_COUNT": 1, "E_SUM_MOVED": 1, "E_LIT_STATIC": 2, "E_LIT_DYNAMIC": 2, "E_LIT_STATIC_COUNT": 1,
          "E_LIT_DYNAMIC_COUNT": 1, "E_SUM_LIT_STATIC": 3, "E_SUM_LIT_DYNAMIC": 3, "E_SUM_LIT_COUNT": 1,
          "E_PLACE": 1}
# the modes the cache adds (indirect.glsl's name, the backend's)
CACHE_MODES = {"CACHE_UPDATE": "INDIRECT_CACHE_UPDATE", "CACHE_RESOLVE": "INDIRECT_CACHE_RESOLVE",
               "CACHE_CLEAR": "INDIRECT_CACHE_CLEAR", "CACHE_KEEP": "INDIRECT_CACHE_KEEP",
               "CACHE_ON": "INDIRECT_CACHE_ON"}
# the indirect kernel's sources (lt/e1.frag with LT_INDIRECT and what it includes), the ones whose main() is another
# kernel's
INDIRECT_SOURCES = [LT / name for name in ("e1.frag", "gradient_pixel.glsl", "material.glsl", "di.glsl",
                                           "light_tree.glsl", "indirect.glsl", "indirect_cache.glsl")]
WITHOUT_MAIN = {LT / "e1.frag", LT / "di.glsl"}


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
    # (the lookups' reads, cache_query_all's and cache_volume's: an entry a whole number of 32-byte sectors from a
    # sector's start, and the fields they read within its first three sectors)
    if words % 8 or (glsl.get("CACHE_BUCKETS", 0) * (1 + glsl.get("CACHE_BUCKET", 0))) % 8:
        problems.append("an entry does not start a 32-byte sector")
    for field in ("E_STATIC_COUNT", "E_LIT_STATIC_COUNT", "E_CENTROID", "E_STATIC", "E_DYNAMIC", "E_LIT_STATIC",
                  "E_LIT_DYNAMIC"):
        if glsl.get(field, 0) + FIELDS[field] > 24:
            problems.append(f"{field}, which the lookups read, is past the entry's first three sectors")
    # (the keys' wide reads, cache_bucket_keys: a bucket's keys are two 16-byte quads, one 32-byte sector, so a
    # bucket is 8 keys and the keys start (CACHE_KEYS = CACHE_BUCKETS words in) on a sector)
    if glsl.get("CACHE_BUCKET") != 8 or glsl.get("CACHE_BUCKETS", 0) % 8:
        problems.append("a bucket's keys are not one 32-byte sector (cache_bucket_keys reads two quads)")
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
    problems += flag_failures({path: path.read_text() for path in INDIRECT_SOURCES + [BACKEND]})
    return problems


def without_main(text):
    """a source without its main()'s body (lt/e1.frag's and lt/di.glsl's: drawn by their own kernels, not the
    indirect one)"""
    start = text.find("\nvoid main()")
    if start < 0:
        return text
    end = text.find("\n}\n", start)
    return text[:start] + (text[end + 2:] if end >= 0 else "")


def indirect_only(text):
    """a source as the indirect kernel compiles it (tools/vulkan_lt_shaders.py's lt_indirect_spirv defines
    LT_INDIRECT): the parts under `#ifndef LT_INDIRECT` (and `#ifdef LT_INDIRECT`'s #else) dropped. Other
    conditionals are kept whole: their flags are the kernel's on some path. (lt/di.glsl's DI_GRID is tested only
    under #ifndef LT_INDIRECT, in the direct light's own kernels, so it never meets SPECULAR_RAY's bit in one draw)"""
    out, stack = [], []
    for line in text.split("\n"):
        word = line.strip()
        if word.startswith("#if"):
            # (each frame: [whether it is LT_INDIRECT's own, whether its part now is dropped])
            mine = word in ("#ifndef LT_INDIRECT", "#ifdef LT_INDIRECT")
            stack.append([mine, word == "#ifndef LT_INDIRECT"])
            if mine:
                continue
        elif word.startswith("#else") and stack and stack[-1][0]:
            stack[-1][1] = not stack[-1][1]
            continue
        elif word.startswith("#endif") and stack:
            if stack.pop()[0]:
                continue
        if not any(frame[1] for frame in stack):
            out.append(line)
    return "\n".join(out)


def flag_failures(texts):
    """the indirect kernel's control.w flags (texts: each source's text by its path, the backend's too): every flag
    its code tests (`flags & X`, `pass.control.w & X`, `& (X | Y)`), in any source it is made of, a bit of its own
    that no other flag it tests takes, below bit 31 (control.w is a signed int); the backend's INDIRECT_X the
    same bit. Two meanings on one bit send a draw to the wrong mode (the light tree's TREE on lt/e1.frag's GUIDES
    sent every bounce and reflection drawn with the guides to tree_main)"""
    problems, values, origin = [], {}, {}
    tested = set()
    for path in INDIRECT_SOURCES:
        text = indirect_only(without_main(texts[path]) if path in WITHOUT_MAIN else texts[path])
        for name, value in re.findall(r"^#define (\w+) +([0-9]+)u?\b\s*$", text, flags=re.M):
            values.setdefault(name, int(value))
            origin.setdefault(name, path.name)
        # (control.w itself, and where a function names it flags (`int flags = pass.control.w`), from there on in it)
        scanned = re.findall(r"control\.w *& *(\(?[A-Z_][A-Z_0-9 |]*\)?)", text)
        for body in re.findall(r"int flags = pass\.control\.w;(.*?)\n}\n", text, flags=re.S):
            scanned += re.findall(r"\bflags *& *(\(?[A-Z_][A-Z_0-9 |]*\)?)", body)
        for group in scanned:
            tested.update(name for name in re.findall(r"[A-Z_][A-Z_0-9]*", group))
    seen = {}
    for name in sorted(tested):
        value = values.get(name)
        if value is None:
            problems.append(f"flag {name} has no number")
            continue
        if value <= 0 or value & (value - 1):
            problems.append(f"flag {name} {value} ({origin[name]}) is not one bit")
        elif value >= 1 << 31:
            problems.append(f"flag {name} past bit 30 (control.w is a signed int)")
        if value in seen:
            problems.append(f"flags {seen[value]} and {name} ({origin[seen[value]]}, {origin[name]}) share bit {value}")
        seen.setdefault(value, name)
    backend = {name: int(value) for name, value in
               re.findall(r"^#define (INDIRECT_\w+) +([0-9]+)u?\b\s*$", texts[BACKEND], flags=re.M)}
    for name in sorted(tested):
        theirs = backend.get("INDIRECT_" + name, backend.get(name))
        if theirs is not None and theirs != values.get(name):
            problems.append(f"{name} {values.get(name)} ({origin.get(name)}) != the backend's {theirs}")
    return problems


def test_cache_layout():
    assert failures() == []


def test_flags_collision_caught():
    """the negative control: the light tree's TREE put back on GUIDES' bit is caught"""
    texts = {path: path.read_text() for path in INDIRECT_SOURCES + [BACKEND]}
    texts[MODES] = re.sub(r"^#define TREE \d+$", "#define TREE 268435456", texts[MODES], flags=re.M)
    assert any("TREE" in problem and "GUIDES" in problem for problem in flag_failures(texts))


if __name__ == "__main__":
    problems = failures()
    print("\n".join(problems) or "the radiance cache's layout agrees")
    sys.exit(1 if problems else 0)
