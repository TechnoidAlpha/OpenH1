#!/usr/bin/env python3
"""Locate a bright replay pixel and inspect its linear lighting components.

  python tools/pt_probe.py find shots --crop 40 60 900 610 --lag 1 --trace 1920 1080
  python tools/pt_probe.py build /tmp/probe
  HALO_PT_PROBE=x,y HALO_LT_SHADER_DIR=/tmp/probe halo_replay ... 2>probe.log
  python tools/pt_probe.py report probe.log --csv probe.csv

Use the same stationary view with unified wavefront DI enabled. --trace is the
internal render size before upscaling. Pixel-center mapping is approximate with
jitter or reconstruction. An unvisited path leaves its probe fields zero.
"""
import argparse
from collections import deque
import csv
import heapq
from itertools import groupby
from pathlib import Path
import re
import struct
import subprocess
from statistics import median

LT = Path(__file__).resolve().parents[1] / "port/linux/vulkan/lt"
KERNELS = ("di_unified", "di_shade_unified", "combine", "reuse")
# WF_RECORD writes float bits in rows 1..16. Row 0 is an integer header.
ROWS = (
    "static_sum static_draws sun_sum initial_target",
    "candidate_class candidate_id candidate_M candidate_W",
    "di_class di_id di_target di_W",
    "di_x di_y di_source di_visibility",
    "diffuse_r diffuse_g diffuse_b roughness",
    "specular_r specular_g specular_b depth",
    "gi_init_W gi_M gi_out_W gi_carried",
    "glossy_init_W glossy_M glossy_out_W glossy_carried",
    "glossy_x glossy_y glossy_W glossy_target",
    "glossy_test glossy_visible glossy_pairs glossy_source_luma",
    "gi_x gi_y gi_W gi_target",
    "gi_test gi_visible gi_pairs gi_source_luma",
    "glossy_r glossy_g glossy_b hit_distance",
    "gi_r gi_g gi_b final_diffuse_luma",
    "ray_count requested_samples gi_eligible glossy_eligible",
    "changing_sum changing_diffuse changing_specular cell_lights",
)
COMPONENTS = ("diffuse", "specular", "glossy", "gi")
CLASSES = {0: "none", 1: "static", 2: "changing", 3: "sun"}


def build(folder):
    folder.mkdir(parents=True, exist_ok=True)
    for name in KERNELS:
        shader = LT / f"lt2_pt_wf_{name}.comp"
        subprocess.run(["glslangValidator", "-V", "--target-env", "vulkan1.2", f"-I{LT}", f"-I{LT.parent / 'pt'}",
                        "-DWF_PROBE", str(shader), "-o", str(folder / (shader.name + ".spv"))], check=True)
    print(f"HALO_LT_SHADER_DIR={folder.resolve()}")


def decode(line):
    _, marker, payload = line.partition("vulkan: PT probe ")
    if not marker:
        return None
    words = payload.split()
    expected = 4 * (1 + len(ROWS))
    if len(words) != expected or any(not re.fullmatch("[0-9a-fA-F]{8}", word) for word in words):
        raise ValueError(f"expected {expected} hexadecimal probe words")
    magic, frame, xy, owner = (int(word, 16) for word in words[:4])
    if magic != 0x50545746 or not xy & 0x80000000:
        raise ValueError("invalid probe header")
    record = dict(frame=frame, x=xy & 0xffff, y=(xy >> 16) & 0x7fff, owner=owner)
    values = struct.unpack(f">{expected - 4}f", bytes.fromhex("".join(words[4:])))
    for i, fields in enumerate(ROWS):
        record.update(zip(fields.split(), values[i * 4:i * 4 + 4]))
    for name in COMPONENTS:
        record[name + "_luma"] = sum(record[f"{name}_{c}"] * w for c, w in
                                       zip("rgb", (0.2126, 0.7152, 0.0722)))
    return record


def report(log, csv_path, top):
    records = []
    with log.open(errors="replace") as file:
        for number, line in enumerate(file, 1):
            try:
                record = decode(line)
            except ValueError as error:
                raise ValueError(f"{log}:{number} {error}") from error
            if record:
                records.append(record)
    if not records:
        raise ValueError("no probe records found, check the probe pixel, unified DI and shader overrides")
    records.sort(key=lambda r: (r["x"], r["y"], r["frame"]))
    if csv_path:
        with csv_path.open("w", newline="") as file:
            writer = csv.DictWriter(file, fieldnames=records[0])
            writer.writeheader()
            writer.writerows(records)
    print("Linear component luma, before display processing. Diffuse and GI are demodulated.")
    for pixel, group in groupby(records, key=lambda r: (r["x"], r["y"])):
        rows = list(group)
        print(f"pixel={pixel[0]},{pixel[1]} samples={len(rows)}")
        peaks = []
        for name in COMPONENTS:
            key = name + "_luma"
            base = median(row[key] for row in rows)
            print(f"  {name:9} median={base:.6g} max={max(row[key] for row in rows):.6g}")
            peaks.extend((row[key] - base, name, i) for i, row in enumerate(rows) if row[key] > base)
        for delta, name, i in heapq.nlargest(top, peaks):
            r = rows[i]
            path = "di" if name in ("diffuse", "specular") else name
            source = f"{r[path + '_x']:g},{r[path + '_y']:g}"
            if path == "di":
                light = CLASSES.get(r["di_class"], "unknown")
                detail = (f"light={light}/{r['di_id']:g} transmission={r['di_visibility']:.4g} "
                          f"target={r['di_target']:.5g} local_sums={r['static_sum']:.5g},"
                          f"{r['changing_sum']:.5g},{r['sun_sum']:.5g} "
                          f"changing={r['changing_diffuse']:.5g},{r['changing_specular']:.5g}")
            else:
                detail = (f"carried={r[path + '_carried']:g} tested={r[path + '_test']:g} "
                          f"visible={r[path + '_visible']:g} source_luma={r[path + '_source_luma']:.5g}")
            print(f"  frame={r['frame']} owner={r['owner']} {name} +{delta:.6g} "
                  f"source={source} W={r[path + '_W']:.5g} {detail}")


def find(folder, crop=None, lag=1, trace=None, top=1):
    """Rank positive excursions above both temporal neighbors in 8-bit luma."""
    import numpy as np
    from PIL import Image

    if lag < 1 or top < 1 or (trace and min(trace) < 1):
        raise ValueError("lag, top and trace dimensions must be positive")
    paths = list(folder.glob("hold_*_*.png")) or list(folder.glob("rt_*_*.png")) or list(folder.glob("*.png"))
    frames = {}
    prefixes = set()
    for path in paths:
        match = re.fullmatch(r"(.*?)(\d+)", path.stem)
        if not match:
            raise ValueError(f"expected numbered PNGs, got {path.name}")
        prefixes.add(match[1])
        frames[int(match[2])] = path
    if len(frames) < 2 * lag + 1:
        raise ValueError("need enough shots for both temporal neighbors")
    if len(prefixes) != 1 or len(paths) != len(frames) or max(frames) - min(frames) + 1 != len(frames):
        raise ValueError("use one consecutive PNG sequence")
    window = deque(maxlen=2 * lag + 1)
    peaks = []
    size = None
    for number, path in sorted(frames.items()):
        with Image.open(path) as image:
            size = size or image.size
            if size != image.size:
                raise ValueError(f"size changed at {path}")
            x0, y0, x1, y1 = crop or (0, 0, *size)
            if not (0 <= x0 < x1 <= image.width and 0 <= y0 < y1 <= image.height):
                raise ValueError(f"crop outside {path}")
            window.append(np.asarray(image.crop((x0, y0, x1, y1)).convert("L")))
        if len(window) < window.maxlen:
            continue
        delta = window[lag].astype(np.int16) - np.maximum(window[0], window[-1])
        count = min(top, delta.size)
        indices = [delta.argmax()] if count == 1 else np.argpartition(delta.ravel(), -count)[-count:]
        for index in indices:
            y, x = divmod(int(index), delta.shape[1])
            if delta[y, x] > 0:
                peaks.append((int(delta[y, x]), number - lag, x + x0, y + y0))
        peaks = heapq.nlargest(top, peaks)
    for delta, number, x, y in peaks:
        w, h = trace or size
        tx = (2 * x + 1) * w // (2 * size[0])
        ty = (2 * y + 1) * h // (2 * size[1])
        yield frames[number], delta, x, y, tx, ty


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    compile_cmd = commands.add_parser("build", help="compile the four optional shader overrides")
    compile_cmd.add_argument("folder", type=Path)
    search = commands.add_parser("find", help="locate transient peaks in numbered PNGs")
    search.add_argument("folder", type=Path)
    search.add_argument("--crop", nargs=4, type=int, metavar=("X0", "Y0", "X1", "Y1"))
    search.add_argument("--lag", type=int, default=1)
    search.add_argument("--trace", nargs=2, type=int, metavar=("WIDTH", "HEIGHT"))
    search.add_argument("--top", type=int, default=1)
    read = commands.add_parser("report", help="summarize component peaks and export all probe records")
    read.add_argument("log", type=Path)
    read.add_argument("--csv", type=Path)
    read.add_argument("--top", type=int, default=10)
    args = parser.parse_args()
    try:
        if args.command == "build":
            build(args.folder)
        elif args.command == "find":
            peaks = list(find(args.folder, args.crop, args.lag, args.trace, args.top))
            if not peaks:
                print("No positive excursions")
            for path, delta, x, y, tx, ty in peaks:
                print(f"{path.name} pixel={x},{y} delta={delta} HALO_PT_PROBE={tx},{ty}")
        else:
            report(args.log, args.csv, args.top)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
