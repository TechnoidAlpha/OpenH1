#!/usr/bin/env python3
"""Compare two moving renders and held scene-linear references from one Halo render recording.

Run on the Vulkan machine containing the recording and built replay. The output directory contains the
two frame-numbered PNG sequences, composed reference PNGs, raw per-lobe float measurements and a manifest.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess

import numpy as np
from PIL import Image, ImageDraw


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def reference_error(view):
    """Tile standard error from eight interleaved held-play means, with a 2% dark-tile floor."""
    width, height = view["width"], view["height"]
    data = np.memmap(view["f32"], dtype="<f4", mode="r", shape=(height, width, 13))
    if Path(view["f32"]).stat().st_size != width * height * 52 or not np.isfinite(data).all():
        raise ValueError(f"invalid linear reference {view['f32']}")
    values = data[:, :, 3]
    mean = float(np.mean(values, dtype=np.float64))
    errors = []
    for y in range(0, height, 32):
        for x in range(0, width, 32):
            batches = data[y:y + 32, x:x + 32, 5:].mean(axis=(0, 1), dtype=np.float64)
            error = batches.std(ddof=1) / np.sqrt(len(batches))
            errors.append(float(error / max(float(batches.mean()), mean * 0.02, 1e-9)))
    return {"mean_linear_luminance": mean, "tile_p90_relative_standard_error": float(np.percentile(errors, 90))}


def luminance_residuals(pictures):
    """Both playable images minus their common held reference, in display-linear luminance."""
    code = np.arange(256, dtype=np.float32) / 255.0
    lut = np.where(code <= 0.04045, code / 12.92, ((code + 0.055) / 1.055) ** 2.4)
    weights = np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)
    values = [lut[np.asarray(image)] @ weights for image in pictures]
    return [y - values[2] for y in values[:2]]


def motion_error(current, previous, regions):
    height, width = current.shape
    result = {}
    for name, (x0, y0, x1, y1) in {"full_frame": (0, 0, width, height), **regions}.items():
        if not (0 <= x0 < x1 <= width and 0 <= y0 < y1 <= height):
            raise ValueError(f"region {name} is outside the {width}x{height} frame")
        delta = current[y0:y1, x0:x1]
        stats = {"mean_absolute_error": float(np.abs(delta).mean(dtype=np.float64))}
        if previous is not None:
            change = delta - previous[y0:y1, x0:x1]
            stats["frame_difference_mae"] = float(np.abs(change).mean(dtype=np.float64))
        result[name] = stats
    return result


def compare_pose(paths, output, samples, baseline_label, candidate_label="Playable path tracing"):
    """The full-frame display error and a labeled comparison of the three original PNGs."""
    pictures = []
    for path in paths:
        with Image.open(path) as image:
            pictures.append(image.convert("RGB"))
    if any(image.size != pictures[0].size for image in pictures):
        raise ValueError("different output dimensions for the same recorded frame")
    difference = np.abs(np.asarray(pictures[1], dtype=np.float32) - np.asarray(pictures[2], dtype=np.float32))
    error = {"mean_absolute_rgb_8bit": float(difference.mean(dtype=np.float64)),
             "p90_absolute_rgb_8bit": float(np.percentile(difference, 90))}
    width = min(800, pictures[0].width)
    height = max(1, round(width * pictures[0].height / pictures[0].width))
    sheet = Image.new("RGB", (3 * width, height + 26))
    labels = [baseline_label, candidate_label, f"Held reference ({samples} spp)"]
    for i, (picture, label) in enumerate(zip(pictures, labels)):
        sheet.paste(picture.resize((width, height), Image.Resampling.LANCZOS), (i * width, 26))
        ImageDraw.Draw(sheet).text((i * width + 8, 5), label, fill="white")
    sheet.save(output)
    return error, luminance_residuals(pictures)


def pt_dimensions(folder, expected=None):
    """Return the recorded lighting and raster sizes in dispatch order, including warmup."""
    log = folder / "replay.log"
    pattern = r"source-lit path tracing dispatched at (\d+)x(\d+) [^\n]*?, render (\d+)x(\d+)"
    sizes = [{"lighting": [int(w), int(h)], "render": [int(rw), int(rh)]}
             for w, h, rw, rh in re.findall(pattern, log.read_text(errors="replace"))]
    if expected and (not sizes or sizes[-1] != {"lighting": expected, "render": expected}):
        raise RuntimeError(f"{folder.name} expected full PT input {expected}, logged {sizes}. See {log}")
    return sizes


def run_mode(replay, recording, folder, settings, requests):
    folder.mkdir()
    log = folder / "replay.log"
    environment = dict(os.environ, HALO_LT2_REFERENCE="0", HALO_LT2_VIEW="", HALO_LT_SHADER_DIR="",
                       HALO_RT_AUTO_EXPOSURE="0", **settings)
    with log.open("w") as errors:
        proc = subprocess.run([str(replay), str(recording), "--serve", "--verbose"], env=environment,
                              input="".join(json.dumps(r) + "\n" for r in requests), stdout=subprocess.PIPE,
                              stderr=errors, text=True)
    replies = [json.loads(line) for line in proc.stdout.splitlines() if line.strip()]
    if proc.returncode or len(replies) != len(requests) or not all(r.get("ok") for r in replies):
        raise RuntimeError(f"{folder.name} replay failed, see {log}. {[(r.get('error')) for r in replies if not r.get('ok')]}")
    if settings["HALO_PT"] == "1" and "source-lit path tracing dispatched" not in log.read_text(errors="replace"):
        raise RuntimeError(f"no path tracing dispatch in {log}")
    (folder / "replies.json").write_text(json.dumps(replies, indent=2) + "\n")
    return replies


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("recording", type=Path)
    parser.add_argument("--replay", type=Path, required=True)
    parser.add_argument("--previous-replay", type=Path, help="compare the previous playable PT build against this build")
    parser.add_argument("--compare-secondary", nargs=2, choices=("off", "budget", "control", "guided"),
                        metavar=("BASELINE", "CANDIDATE"), help="compare two secondary BSP samplers in playable PT")
    parser.add_argument("--secondary-candidates", type=int, choices=range(1, 9),
                        help="candidate count for both enabled secondary samplers (default 4)")
    parser.add_argument("--region", nargs=5, action="append", default=[],
                        metavar=("NAME", "X0", "Y0", "X1", "Y1"), help="measure an output-pixel rectangle, end exclusive")
    parser.add_argument("--start", type=int, required=True, help="first recorded frame of the moving clip")
    parser.add_argument("--count", type=int, default=60, help="consecutive frames to draw in each moving render")
    parser.add_argument("--frame", type=int, action="append", required=True, help="held reference within the clip, repeatable")
    parser.add_argument("--plays", type=int, default=64, help="held plays of 16 spp each, a multiple of eight")
    parser.add_argument("--bounces", type=int, default=1)
    parser.add_argument("--spp", choices=["auto", *map(str, range(1, 17))], default="1",
                        help="playable sampling budget on both builds, defaults to one path per pixel")
    parser.add_argument("--reference-bounces", type=int, choices=range(1, 9),
                        help="bounce depth for the held reference, defaults to the playable depth")
    parser.add_argument("--out", type=Path, required=True, help="new directory for this run")
    parser.add_argument("--pt-render-size", type=int, nargs=2, metavar=("WIDTH", "HEIGHT"),
                        help="require the candidate and reference to end at this full PT and raster input size")
    args = parser.parse_args()
    if args.start < 0 or not 1 <= args.count <= 100000 or not all(args.start <= n < args.start + args.count for n in args.frame):
        parser.error("choose a nonempty frame interval and reference poses inside it")
    if not 8 <= args.plays <= 100000 or args.plays % 8 or not 1 <= args.bounces <= 8:
        parser.error("plays must be a multiple of 8 in [8, 100000] and bounces in [1, 8]")
    if args.pt_render_size and min(args.pt_render_size) < 1:
        parser.error("PT render dimensions must be positive")
    if args.secondary_candidates and not args.compare_secondary:
        parser.error("--secondary-candidates requires --compare-secondary")
    recording, replay = args.recording.resolve(strict=True), args.replay.resolve(strict=True)
    reference_bounces = args.reference_bounces or args.bounces
    previous_replay = args.previous_replay.resolve(strict=True) if args.previous_replay else None
    regions = {}
    for name, *bounds in args.region:
        if name in regions or name == "full_frame":
            parser.error(f"duplicate or reserved region name {name}")
        try:
            x0, y0, x1, y1 = map(int, bounds)
        except ValueError:
            parser.error(f"region {name} requires integer pixel bounds")
        if not (0 <= x0 < x1 and 0 <= y0 < y1):
            parser.error(f"region {name} must have positive width and height in the image")
        regions[name] = (x0, y0, x1, y1)
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    metadata = {"recording_sha256": digest(recording), "replay_sha256": digest(replay), "start": args.start,
                "count": args.count, "bounces": args.bounces, "reference_bounces": reference_bounces,
                "reference_spp": 16 * args.plays, "playable_spp": args.spp, "poses": {}}
    sequence = list(range(args.start, args.start + args.count))
    moving = {}
    compare_pt = bool(previous_replay or args.compare_secondary)
    baseline = "lt2"
    if compare_pt:
        baseline = "previous" if previous_replay else "baseline"
    if previous_replay:
        metadata["previous_replay_sha256"] = digest(previous_replay)
    metadata["regions"] = regions
    for name, binary, enabled in [(baseline, previous_replay or replay, "1" if compare_pt else "0"),
                                  ("candidate", replay, "1")]:
        folder = out / name
        request = {"cmd": "rt_frames", "n": args.start, "count": args.count, "warm": -1, "last": 1,
                   "every": 1, "dir": str(folder)}
        settings = {"HALO_PT": enabled, "HALO_PT_SPP": args.spp, "HALO_PT_REFERENCE": "0", "HALO_PT_BOUNCES": str(args.bounces)}
        if args.compare_secondary:
            sampler = args.compare_secondary[0 if name == baseline else 1]
            count = args.secondary_candidates or 4
            settings.update(HALO_PT_SECONDARY={"off": "0", "guided": "1"}.get(sampler, sampler),
                            HALO_PT_SECONDARY_CANDIDATES=str(count), HALO_PT_FEEDBACK="0")
        info, frames = run_mode(binary, recording, folder, settings, [{"cmd": "info"}, request])
        if [p["frame"] for p in frames["pictures"]] != sequence:
            raise RuntimeError(f"{name} did not draw every requested frame")
        if any(not Path(p["png"]).is_file() for p in frames["pictures"]):
            raise RuntimeError(f"{name} missing image")
        moving[name] = {p["frame"]: p["png"] for p in frames["pictures"]}
        metadata[name] = {"width": frames["width"], "height": frames["height"], "build": info.get("build")}
        if args.compare_secondary:
            log = (folder / "replay.log").read_text(errors="replace")
            prefix = "PT secondary BSP emitter proposals "
            if sampler == "off":
                if prefix in log:
                    raise RuntimeError(f"{name} unexpectedly dispatched a secondary sampler")
            elif f"{prefix}{sampler} dispatched, {count} candidate(s)" not in log:
                raise RuntimeError(f"{name} did not dispatch {sampler} with {count} candidates. See {folder / 'replay.log'}")
            metadata[name]["secondary"] = {"mode": sampler, "candidates": 8 if sampler == "off" else count}
        if enabled == "1":
            metadata[name]["pt_dispatch_sizes"] = pt_dimensions(folder, args.pt_render_size if name == "candidate" else None)
    labels = ["Previous path tracer" if previous_replay else "Shipping lt2", "Playable path tracing"]
    if args.compare_secondary:
        labels = [f"{name.capitalize()} PT ({mode})" for name, mode in zip(("baseline", "candidate"), args.compare_secondary)]
    previous_n, prior_residuals = None, [None, None]
    for n in sorted(set(args.frame)):
        folder = out / f"reference-{n}"
        request = {"cmd": "rt_view", "view": "lt2", "n": n, "hold": args.plays, "last": args.plays, "warm": -1,
                   "pt_mean": True, "accumulate": "lt2,lt2_reflect", "dir": str(folder), "save": str(folder)}
        settings = {"HALO_PT": "1", "HALO_PT_REFERENCE": "1", "HALO_PT_SPP": "16", "HALO_PT_BOUNCES": str(reference_bounces)}
        reply, = run_mode(replay, recording, folder, settings, [request])
        pictures = reply.get("pictures", [])
        if (reply.get("pt_mean_plays") != args.plays or not pictures or
                pictures[-1].get("frame") != n or not Path(pictures[-1]["png"]).is_file()):
            raise RuntimeError(f"frame {n} did not compose the scene-linear mean of every held play")
        views = {v["view"]: v for v in reply["accumulated"]}
        if set(views) != {"lt2", "lt2_reflect"} or any(v["plays"] != args.plays or min(v["batches"]) == 0 for v in views.values()):
            raise RuntimeError(f"frame {n} missing a reference lobe or sample batch")
        metrics = {key: reference_error(v) for key, v in views.items()}
        metrics["pt_dispatch_sizes"] = pt_dimensions(folder, args.pt_render_size)
        metrics["candidate_vs_reference_display"], residuals = compare_pose(
            (moving[baseline][n], moving["candidate"][n], pictures[-1]["png"]),
            out / f"frame-{n}.png", args.plays * 16, *labels)
        metrics["display_linear"] = {
            name: motion_error(residual, prior if previous_n == n - 1 else None, regions)
            for name, residual, prior in zip((baseline, "candidate"), residuals, prior_residuals)
        }
        previous_n, prior_residuals = n, residuals
        metadata["poses"][n] = metrics
    (out / "comparison.json").write_text(json.dumps(metadata, indent=2, allow_nan=False) + "\n")
    print(out / "comparison.json")


if __name__ == "__main__":
    main()
