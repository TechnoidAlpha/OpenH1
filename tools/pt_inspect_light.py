"""Build a temporary PT reference shader with an additional white inspection light."""

import argparse
import json
import math
import shutil
from pathlib import Path

from vulkan_lt_shaders import FOLDER, spirv


def build(source, dest, values):
    if not all(map(math.isfinite, values)) or values[3] < 0:
        raise ValueError("need finite world coordinates and nonnegative intensity")
    name = "lt2_pt.comp"
    if not (source / (name + ".spv")).is_file():
        raise ValueError("use a folder from vulkan_lt_shaders.py --spv")
    defines = [f"PT_INSPECTION_{k}={v}" for k, v in zip(("X", "Y", "Z", "POWER"), values, strict=True)]
    compiled = spirv(FOLDER / name, defines)
    dest.mkdir(parents=True)
    for kernel in source.glob("*.spv"):
        if kernel.name != name + ".spv":
            shutil.copyfile(kernel, dest / kernel.name)
    (dest / (name + ".spv")).write_bytes(compiled)
    (dest / "light.json").write_text(json.dumps({"position": values[:3], "power": values[3]}) + "\n")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("source", type=Path)
    p.add_argument("dest", type=Path)
    p.add_argument("light", type=float, nargs=4, metavar="VALUE", help="x y z intensity")
    args = p.parse_args()
    build(args.source, args.dest, args.light)
