#!/usr/bin/env python3
"""The ray-traced lighting's material table (port/assets/rt/materials.toml) as the renderer embeds it: its text as a C
string, port/linux/vulkan/xgpu_vulkan_lt2_materials_table.inc, which xgpu_vulkan_lt2_materials.c includes and parses
(the hosts need no file beside them). Each quoted shader path can set numeric material properties,
the boolean pt_use_tag_power and a reason describing the authored override.

    python3 tools/lt2_materials.py           # writes the .inc again
    python3 tools/lt2_materials.py --check   # the .inc is the table's, and the table is well formed
"""

import argparse
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TABLE = ROOT / "port/assets/rt/materials.toml"
OUTPUT = ROOT / "port/linux/vulkan/xgpu_vulkan_lt2_materials_table.inc"
# (xgpu_vulkan_lt2_materials.c's fields and their ranges)
FIELDS = {"pt_recess": (0.0, 1.0), "roughness": (0.0, 1.0), "reflection_scale": (0.0, None), "highlight_scale": (0.0, None),
          "emission_scale": (0.0, None), "glow_light": (0.0, None), "reflectance": (0.0, 1.0),
          "body": (0.0, 1.0), "bump_scale": (0.0, 1.0),
          "parallax": (0.0, 0.1), "relief_bump": (0.0, 2.0), "relief_ao": (0.0, 1.0)}


def problems(text: str) -> list:
    found = []
    try:
        table = tomllib.loads(text)
    except tomllib.TOMLDecodeError as error:
        return [f"not TOML: {error}"]
    for path, fields in table.items():
        if not isinstance(fields, dict):
            found.append(f"{path!r}: not a table")
            continue
        if "\\" in path:
            found.append(f"{path!r}: write its path with forward slashes")
        for key, value in fields.items():
            if key in ("pt_use_tag_power", "rubber_metal"):
                if not isinstance(value, bool):
                    found.append(f"{path!r}: {key}: expected true or false")
                continue
            if key == "specular_tint":
                if not (isinstance(value, list) and len(value) == 3 and
                        all(not isinstance(c, bool) and isinstance(c, (int, float)) and 0.0 <= c <= 1.0 for c in value)):
                    found.append(f"{path!r}: specular_tint: expected [r, g, b] in 0..1")
                continue
            if key == "reason":
                if not isinstance(value, str):
                    found.append(f"{path!r}: reason: not a string")
                continue
            if key not in FIELDS:
                found.append(f"{path!r}: {key}: not a field ({', '.join(FIELDS)})")
            elif isinstance(value, bool) or not isinstance(value, (int, float)):
                found.append(f"{path!r}: {key}: not a number")
            else:
                low, high = FIELDS[key]
                if value < low or (high is not None and value > high):
                    found.append(f"{path!r}: {key}: {value} out of its range")
    return found


def as_c(text: str) -> str:
    lines = ["/* port/assets/rt/materials.toml as the renderer embeds it: written by tools/lt2_materials.py */",
             "static const char lt2_materials_table[] ="]
    body = text.splitlines(keepends=True) or [""]
    for line in body:
        escaped = line.replace("\\", "\\\\").replace('"', '\\"').replace("\n", "\\n").replace("\t", "\\t")
        lines.append(f'\t"{escaped}"')
    lines[-1] += ";"
    return "\n".join(lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true")
    arguments = parser.parse_args()
    text = TABLE.read_text()
    found = problems(text)
    for problem in found:
        print(f"{TABLE.relative_to(ROOT)}: {problem}", file=sys.stderr)
    if found:
        return 1
    made = as_c(text)
    if arguments.check:
        if not OUTPUT.is_file() or OUTPUT.read_text() != made:
            print(f"{OUTPUT.relative_to(ROOT)} is not the table's: run python3 tools/lt2_materials.py", file=sys.stderr)
            return 1
        return 0
    OUTPUT.write_text(made)
    return 0


if __name__ == "__main__":
    sys.exit(main())
