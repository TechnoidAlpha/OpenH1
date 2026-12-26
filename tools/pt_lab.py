#!/usr/bin/env python3
"""Profile and compare wavefront PT builds on identical 4K recordings. See docs/pt-lab.md."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import subprocess

import numpy as np
from PIL import Image

from pt_compare import digest, pt_dimensions, reference_error, run_mode
from pt_stability import stability

TARGET = 1000 / 120
SETTINGS = dict(HALO_PT="1", HALO_PT_RR="1", HALO_PT_SPP="auto", HALO_PT_BOUNCES="1",
                HALO_PT_REFERENCE="0", HALO_FRAME_GENERATION="off", HALO_DYNAMIC_RESOLUTION="false",
                HALO_TEMPORAL_AA="dlss", HALO_RAY_TRACED_LIGHTING="1", HALO_HDR="on")


def write_json(path, data):
    path.write_text(json.dumps(data, indent=2, allow_nan=False) + "\n")


def timing(log, start, count, loops):
    pairs = re.findall(r"^frame\s+(\d+)\s+.*?\bgpu\s+([\d.]+)", log, re.MULTILINE)
    if [int(n) for n, _ in pairs] != list(range(start, start + count)) * loops:
        raise ValueError("incomplete GPU timings or wrong frame range")
    values = np.array([float(v) for _, v in pairs])
    if not np.all(np.isfinite(values) & (values > 0)):
        raise ValueError("invalid GPU time")
    return dict(ms=values.tolist(), mean=values.mean(), median=np.median(values),
                p90=np.percentile(values, 90), p99=np.percentile(values, 99),
                missed=100 * np.mean(values > TARGET))


def shot_numbers(case, mode):
    start = case["warm"] + 1 if mode == "held" else 1
    return range(start, start + case[mode])


def validate(folder, case):
    for log in ("tlog", "replay.log"):
        contents = (folder / log).read_text(errors="replace")
        if "pictures from here on are wrong" in contents or "the backend cannot draw" in contents:
            raise ValueError(f"replay reported incorrect rendering in {folder / log}")
        if "PT wavefront pipeline active" not in contents or "source-lit PT denoised and upscaled" not in contents:
            raise ValueError(f"wavefront / RR inactive in {folder / log}")
        dims = "x".join(map(str, case["input"]))
        if f"source-lit path tracing dispatched at {dims} " not in contents:
            raise ValueError(f"unexpected PT size in {folder / log}")
    pt_dimensions(folder, case["input"])
    return timing((folder / "time").read_text(), *case["timing"])


def capture(replay, stream, case, dest):
    dest.mkdir(parents=True)
    start, count, loops = case["timing"]
    env = dict(os.environ, HALO_LT_SHADER_DIR="", HALO_LT2_REFERENCE="0", HALO_LT2_VIEW="",
               HALO_RT_AUTO_EXPOSURE="0", **SETTINGS)
    with (dest / "time").open("w") as out, (dest / "tlog").open("w") as err:
        subprocess.run([replay, stream, "--frames", f"{start}-{start+count-1}", "--loop", str(loops),
                        "--unpaced", "--verbose"], env=env, stdout=out, stderr=err, check=True)
    for mode in ("motion", "held"):
        (dest / mode).mkdir()
    shots = list(shot_numbers(case, "held"))
    commands = [dict(cmd="hold", n=case["pose"], frames=shots[-1] + 4, shots=shots, dir=str(dest / "held")),
                dict(cmd="rt_frames", n=case["start"], count=case["motion"], warm=45, last=case["motion"],
                     every=1, dir=str(dest / "motion"))]
    held, moving = run_mode(replay, stream, dest / "play", SETTINGS, commands)
    if ([shot["k"] for shot in held["shots"]] != shots or
            [shot["frame"] for shot in moving["pictures"]] != list(range(case["start"], case["start"] + case["motion"]))):
        raise ValueError(f"incomplete capture in {dest}")
    for name in ("replay.log", "replies.json"):
        (dest / "play" / name).rename(dest / name)
    (dest / "play").rmdir()
    print(dest, validate(dest, case)["median"], "ms", flush=True)


def reference(replay, stream, case, dest):
    plays = case["plays"]
    if plays < 8 or plays % 8:
        raise ValueError("reference plays must be a positive multiple of eight")
    settings = dict(SETTINGS, HALO_PT_REFERENCE="1", HALO_PT_SPP="16")
    request = dict(cmd="rt_view", view="lt2", n=case["pose"], hold=plays, last=plays, warm=8,
                   pt_mean=True, accumulate="lt2,lt2_reflect", dir=str(dest), save=str(dest))
    reply, = run_mode(replay, stream, dest, settings, [request])
    pt_dimensions(dest, case["input"])
    views = {v["view"]: v for v in reply["accumulated"]}
    if (reply.get("pt_mean_plays") != plays or set(views) != {"lt2", "lt2_reflect"} or
            any(v["plays"] != plays or min(v["batches"]) == 0 for v in views.values())):
        raise ValueError("incomplete reference")
    picture = Path(reply["pictures"][-1]["png"])
    if reply["pictures"][-1]["frame"] != case["pose"]:
        raise ValueError("wrong reference pose")
    # Leave the original in place so the backend's saved reply remains usable.
    (dest / "mean.png").hardlink_to(picture)
    write_json(dest / "errors.json", {name: reference_error(v) for name, v in views.items()})


def paths(folder, case, mode):
    prefix = "hold_" + str(case["pose"]) if mode == "held" else "rt_" + str(case["start"])
    return [folder / mode / f"{prefix}_{n}.png" for n in shot_numbers(case, mode)]


def analyse(frames):
    stats = {}
    for lag in (1, 3, 6):
        if len(frames) > lag * 2:
            stats[str(lag)] = stability(frames, lag, locate=True)
    if not stats:
        raise ValueError("need at least three consecutive shots")
    return stats


def sequence(folder, out, case, mode, ref):
    regions = case["regions"] if mode == "held" else {"Motion": case["motion_region"]}
    frames, images, scores = [], [], {}
    for path in paths(folder, case, mode):
        with Image.open(path) as im:
            if list(im.size) != case["output"]:
                raise ValueError(f"unexpected image size in {path}")
            frames.append(np.asarray(im.convert("L")))
            # Quick playback, with a separate native-resolution inspection mode.
            preview = out / "preview" / folder.parent.name / folder.name / path.name
            preview.parent.mkdir(parents=True, exist_ok=True)
            im.reduce(3).save(preview, compress_level=1)
            images.append([preview.relative_to(out).as_posix(), path.relative_to(out).as_posix()])
    for name, (x, y, w, h) in {"Full": [0, 0, *case["output"]], **regions}.items():
        if not (0 <= x < w <= frames[0].shape[1] and 0 <= y < h <= frames[0].shape[0]):
            raise ValueError(f"invalid region {name}")
        crop = [v[y:h, x:w] for v in frames]
        stats = analyse(crop)
        for entry in stats.values():
            entry["peak_position"][1] += x
            entry["peak_position"][2] += y
        if ref is not None and mode == "held":
            target = ref[y:h, x:w].astype(np.float32)
            stats["reference_mae"] = float(np.mean([np.abs(v - target).mean() for v in crop]))
            stats["reference_bias"] = float(np.mean([v.mean() for v in crop]) - target.mean())
        scores[name] = stats
    return dict(images=images, scores=scores)


def report(out, suite):
    def analyse_scene(scene):
        case = suite[scene]
        root = out / "raw" / scene
        meta = json.loads((root / "run.json").read_text())
        if meta["case"] != case:
            raise ValueError(f"{scene} configuration changed since capture")
        result = meta
        gpu_name = re.search(r"GPU \d+ of \d+: (.+?) \(", (root / "before" / "tlog").read_text(errors="replace"))
        if gpu_name:
            result["device"] = gpu_name[1]
        ref = None
        if case.get("plays"):
            path = root / "reference" / "mean.png"
            with Image.open(path) as image:
                if list(image.size) != case["output"]:
                    raise ValueError(f"reference size mismatch in {path}")
                ref = np.asarray(image.convert("L"))
            result["reference"] = path.relative_to(out).as_posix()
            result["errors"] = json.loads((path.parent / "errors.json").read_text())
        for side in ("before", "after"):
            folder = root / side
            gpu = validate(folder, case)
            print(scene, side, gpu["median"], "ms", flush=True)
            result[side] = dict(gpu=gpu, held=sequence(folder, out, case, "held", ref),
                                motion=sequence(folder, out, case, "motion", None))
        if "control" in meta:
            result["control"].update({mode: sequence(root / "control", out, case, mode, ref)
                                      for mode in ("held", "motion")})
        write_json(out / (scene + ".json"), result)
        return scene, result

    # A full suite can have hundreds of 4K shots. Keep only two luma sequences in flight.
    with ThreadPoolExecutor(max_workers=2) as workers:
        data = dict(workers.map(analyse_scene, suite))
    write_json(out / "results.json", data)
    template = Path(__file__).with_suffix(".html").read_text()
    payload = json.dumps(data, ensure_ascii=True, allow_nan=False).replace("<", "\\u003c")
    (out / "index.html").write_text(template.replace("/*DATA*/", payload))
    print(out / "index.html")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--suite", type=Path, default=Path(__file__).with_suffix(".json"))
    parser.add_argument("--scene", action="append", help="select a suite entry, repeatable")
    parser.add_argument("--before", type=Path)
    parser.add_argument("--after", type=Path)
    parser.add_argument("--streams", type=Path, help="directory containing <scene>.hrpl")
    parser.add_argument("--report-only", action="store_true", help="regenerate from local raw captures")
    args = parser.parse_args()
    suite = json.loads(args.suite.read_text())
    if args.scene:
        suite = {name: suite[name] for name in args.scene}
    out = args.out.resolve()
    if not args.report_only:
        if not (args.before and args.after and args.streams):
            parser.error("capture needs --before, --after and --streams")
        builds = dict(before=args.before.resolve(), after=args.after.resolve())
        hashes = {key: digest(p) for key, p in builds.items()}
        for name, case in suite.items():
            stream = (args.streams / (name + ".hrpl")).resolve()
            root = out / "raw" / name
            root.mkdir(parents=True)
            write_json(root / "run.json", dict(case=case, stream=digest(stream),
                                                binaries=dict(hashes, reference=hashes["after"])))
            for side, binary in builds.items():
                capture(binary, stream, case, root / side)
            if case.get("plays"):
                reference(builds["after"], stream, case, root / "reference")
    report(out, suite)


if __name__ == "__main__":
    main()
