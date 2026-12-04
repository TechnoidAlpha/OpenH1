#!/usr/bin/env python3
"""lt2's light against its converged reference, on one held frame of a recording: the check of checkpoint 2
(docs/lt2.md), in one command.

    python3 tools/lt2_reference.py --host 5900x --build rt2/lt2 [--name playtest-b30-1814-grid2-r15139c2-r1080]
        [--frame 600] [--plays 2000] [--bounces 8] [--lt2-hold 700] [--set VAR=value ...] [--lt2-set VAR=value ...]
        [--out DIR]

Two replays of the recording (rt2_scorecard's service, the GPU's shared lock), each playing every frame to --frame
exactly, then holding it:
  lt2        the ray-traced lighting (and --lt2-set: HALO_LT2_BAKE_CACHE, say); its light (lt2_final's diffuse half,
             E / pi), its reflections (the right half) and its mask (the vis's kind, the suns' visibility, the bake
             held) accumulated over the last 40 of --lt2-hold plays (halo_replay's "lt2", "lt2_reflect" and
             "lt2_mask" views): the hold leaves a bake not in the cache time to finish
  reference  lt2's reference (HALO_LT2_REFERENCE=--bounces: lt/lt2_reference.comp, a path-traced sample a play of
             the same two quantities, every light by its own ray, every bounce to --bounces, no bake), accumulated
             over --plays after 20
  lt2 unscaled  lt2 again with its reflections before their materials' reflection scale (HALO_LT2_REFLECT_DEBUG=11:
             the traced radiance, lt2's estimate of a physical mirror's), for the reflections alone: the reference's
             mirror ray has no scale, so lt2's reflections against it are the estimator's error and the scale's lift
             together, and against this the estimator's alone
The numbers (numpy on the rig): each one's mean colour and luminance, and lt2's against the reference, on the
structure's pixels (the vis's structure where the bake holds it), the sunlit ones (the suns' visibility above 0.75),
the shaded ones (below 0.05), the reflections' pixels and the whole picture; the 8x8 blocks' median ratio. A picture
pair (lt2 | reference, each its diffuse light, sqrt-toned to the reference's 98th percentile on the structure) in
--out. Recordings hold the game's art: they stay on the rig, only the picture comes back.
"""

import argparse
import json
import shlex
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rt2_bench  # noqa: E402
import rt2_scorecard  # noqa: E402

# (the reference's plays before those accumulated: the exposure's adaptation and the lists' first frames)
REFERENCE_WARM = 20

SAVE = "goat-rig/rt2-bench-views/lt2-reference"
# (the picture as the light is: no tone of DLSS's in the light's views)
BASE = ["HALO_HDR_MODE_SHOWN=faithful", "HALO_VULKAN_NO_DLSS=1"]

ANALYSE = r"""
import json, os, struct, sys, zlib
import numpy as np
base, F = sys.argv[1], 13
def load(name):
    path = f"{base}/{name}.f32"
    n = os.path.getsize(path) // 4 // F
    w = int(round((n * 16 / 9) ** 0.5))
    return np.fromfile(path, dtype=np.float32).reshape(n // w, w, F)
def resample(a, w, h):
    H, W = a.shape[:2]
    return a[(np.arange(h) * H // h).clip(0, H - 1)][:, (np.arange(w) * W // w).clip(0, W - 1)]
v = {"lt2": load("lt2/lt2"), "mask": load("lt2/lt2_mask"), "lt2_reflect": load("lt2/lt2_reflect"),
     "reference": load("reference/lt2"), "reference_reflect": load("reference/lt2_reflect")}
if os.path.exists(f"{base}/lt2_unscaled/lt2_reflect.f32"):
    v["lt2_unscaled_reflect"] = load("lt2_unscaled/lt2_reflect")
H, W = v["lt2"].shape[:2]
v = {k: a if a.shape[:2] == (H, W) else resample(a, W, H) for k, a in v.items()}
m = v["mask"]
structure = (np.abs(m[:, :, 0] - 1.0) < 0.25) & (m[:, :, 2] > 0.5)
shiny = v["reference_reflect"][:, :, 3] > 0.0
masks = {"structure": structure, "sunlit": structure & (m[:, :, 1] > 0.75),
         "shaded": structure & (m[:, :, 1] < 0.05), "whole picture": np.ones_like(structure)}
out = {"size": [W, H], "regions": {}}
for name, mask in masks.items():
    r = {"pixels": int(mask.sum())}
    for k in ("lt2", "reference"):
        r[k] = [float(v[k][:, :, c][mask].mean()) if mask.any() else 0.0 for c in range(4)]
    out["regions"][name] = r
r = {"pixels": int(shiny.sum())}
r["lt2"] = [float(v["lt2_reflect"][:, :, c][shiny].mean()) if shiny.any() else 0.0 for c in range(4)]
r["reference"] = [float(v["reference_reflect"][:, :, c][shiny].mean()) if shiny.any() else 0.0 for c in range(4)]
out["regions"]["reflections"] = r
if "lt2_unscaled_reflect" in v:
    u = {"pixels": int(shiny.sum()), "reference": r["reference"]}
    u["lt2"] = [float(v["lt2_unscaled_reflect"][:, :, c][shiny].mean()) if shiny.any() else 0.0 for c in range(4)]
    out["regions"]["reflections before the scale"] = u
batches = v["reference"][:, :, 5:][structure].mean(axis=0)
out["reference_error"] = float(batches.std(ddof=1) / np.sqrt(len(batches)) / max(batches.mean(), 1e-12))
def box(a, k=8):
    h, w = (a.shape[0] // k) * k, (a.shape[1] // k) * k
    return a[:h, :w].reshape(h // k, k, w // k, k).mean(axis=(1, 3))
full = box(structure.astype(np.float32)) > 0.99
ratio = box(v["lt2"][:, :, 3]) / np.maximum(box(v["reference"][:, :, 3]), 1e-5)
out["lt2_blocks"] = [float(x) for x in np.percentile(ratio[full], [10, 50, 90])] if full.any() else []
white = float(np.percentile(v["reference"][:, :, 3][structure], 98)) if structure.any() else 1.0
row = None
for k in ("lt2", "reference"):
    panel = 255.0 * np.sqrt(np.clip(v[k][:, :, :3] / white, 0, 1))
    row = panel if row is None else np.concatenate([row, np.zeros((H, 8, 3)), panel], axis=1)
g = np.clip(row, 0, 255).astype(np.uint8)
raw = b"".join(b"\x00" + bytes(line) for line in g.reshape(g.shape[0], -1))
def chunk(t, d):
    c = struct.pack(">I", len(d)) + t + d
    return c + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
open(f"{base}/pair.png", "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", g.shape[1],
    g.shape[0], 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))
out["white"] = white
print(json.dumps(out))
"""


def ssh(host, script):
    return subprocess.run(rt2_scorecard.ssh(host, script), capture_output=True, text=True).stdout


def job(args, home, name, env, request):
    ssh(args.host, f"rm -rf ~/{SAVE}/{name} && mkdir -p ~/{SAVE}/{name}")
    started = time.monotonic()
    service = rt2_scorecard.Service(args.host, rt2_scorecard.replay_path(args.build),
                                    f"{rt2_bench.REMOTE}/{args.name}/moment.hrpl", env, "shared")
    try:
        service.ask({"cmd": "rt_view", "n": args.frame, "warm": -1, "save": f"{home}/{SAVE}/{name}",
                     "inline": True, "compress": True, **request})
    finally:
        service.close()
    print(f"lt2_reference: {name} in {time.monotonic() - started:.0f} s", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", default="5900x", help="the rig holding the recording")
    parser.add_argument("--build", required=True, help="goat-rig build's ref (its replay built: linux_replay)")
    parser.add_argument("--name", default="playtest-b30-1814-grid2-r15139c2-r1080", help="the recording")
    parser.add_argument("--frame", type=int, default=600)
    parser.add_argument("--plays", type=int, default=2000, help="the reference's plays accumulated")
    parser.add_argument("--bounces", type=int, default=8, help="the reference's bounces (HALO_LT2_REFERENCE)")
    parser.add_argument("--lt2-hold", type=int, default=700, help="lt2's held plays (its bake's time)")
    parser.add_argument("--set", action="append", default=[], help="VAR=value for every replay")
    parser.add_argument("--lt2-set", action="append", default=[], help="VAR=value for lt2's alone")
    parser.add_argument("--out", default="build/lt2_reference")
    args = parser.parse_args()
    subprocess.run([sys.executable, str(rt2_clips_rig()), f"@{args.host}", "build", args.build, "linux_replay"],
                   check=True, capture_output=True)
    home = ssh(args.host, "echo $HOME").strip()
    jobs = {
        "lt2": (BASE + args.set + args.lt2_set,
                {"view": "lt2", "hold": args.lt2_hold, "last": 40, "accumulate": "lt2,lt2_reflect,lt2_mask"}),
        "lt2_unscaled": (BASE + args.set + args.lt2_set + ["HALO_LT2_REFLECT_DEBUG=11"],
                         {"view": "lt2", "hold": args.lt2_hold, "last": 40, "accumulate": "lt2_reflect"}),
        "reference": (BASE + args.set + [f"HALO_LT2_REFERENCE={args.bounces}"],
                      {"view": "lt2", "hold": args.plays + REFERENCE_WARM, "last": args.plays,
                       "accumulate": "lt2,lt2_reflect"}),
    }
    for name, (env, request) in jobs.items():
        job(args, home, name, env, request)
    result = json.loads(ssh(args.host, f"python3 - {shlex.quote(home + '/' + SAVE)} <<'PY'\n{ANALYSE}\nPY\n")
                        .strip().splitlines()[-1])
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    subprocess.run(["scp", "-q", f"{rt2_scorecard.target(args.host)}:{SAVE}/pair.png", str(out / "pair.png")],
                   check=True)
    print(f"lt2_reference: frame {args.frame} of {args.name}, {result['size'][0]}x{result['size'][1]}; the "
          f"reference's error {result['reference_error'] * 100:.3f}%; picture {out / 'pair.png'} "
          f"(lt2 | reference, white {result['white']:.3g})")
    for name, r in result["regions"].items():
        ref = r["reference"]
        print(f"{name} ({r['pixels']} pixels): reference r g b {ref[0]:.4f} {ref[1]:.4f} {ref[2]:.4f}, luminance "
              f"{ref[3]:.4f}")
        ratio = " ".join(f"{a / b:.3f}" if b > 0 else "-" for a, b in zip(r["lt2"], ref))
        print(f"    lt2 / reference (r g b luminance): {ratio}")
    if result["lt2_blocks"]:
        print(f"lt2 / reference in the structure's 8x8 blocks, p10 p50 p90: "
              f"{' '.join(f'{x:.3f}' for x in result['lt2_blocks'])}")
    return 0


def rt2_clips_rig():
    import rt2_clips
    return rt2_clips.RIG


if __name__ == "__main__":
    sys.exit(main())
