#!/usr/bin/env python3
"""lt2's light against its converged reference, on one held frame of a recording: the check of checkpoint 2
(docs/lt2.md), in one command.

    python3 tools/lt2_reference.py --host 5900x --build rt2/lt2 [--name playtest-b30-1814-grid2-r15139c2-r1080]
        [--frame 600] [--converge 1e-3] [--plays 4000] [--bounces 8] [--fresh] [--lt2-hold 60] [--bake-hold 1600]
        [--lt2-last 16] [--warm 30] [--set VAR=value ...] [--lt2-set VAR=value ...] [--reference-set VAR=value ...]
        [--out DIR]

    python3 tools/lt2_reference.py flashlight-bounce <recording.hrpl> --replay <halo_replay> --frame N
        [--plays 256] [--out DIR]

The local flashlight-bounce command needs a recording made with ray-traced lighting. It saves the tagged
flashlights' light after exactly one diffuse bounce, before the receiver's albedo, in linear E / pi. The
rt_view file lt2.f32 has 13 floats per pixel: mean RGB, mean luminance, luminance standard deviation,
and eight batch mean luminances. reference.json records the dimensions and sample count.
This command uses the replay binary's embedded shaders.

The build is pinned to the commit its ref names when the run starts (goat-rig's sha-<commit> tree): another lane's
push or build cannot change it under the run. Each phase's time is printed. Replays of the recording (rt2_scorecard's
service, the GPU's shared lock), each playing every frame to --frame exactly, then holding it:
  reference  lt2's reference (HALO_LT2_REFERENCE=--bounces: lt/lt2_reference.comp, a path-traced sample a play of
             the same two quantities, every light by its own ray, every bounce to --bounces, no bake), accumulated
             after 20 plays until it has converged (the replay's "converge": the 90th percentile over squares of
             --tile pixels of their means' standard error over their means under --converge; --plays at most).
             Kept beside the recording (<recording>/lt2-reference/<key>), the key the recording, the frame, the
             reference kernel (a HALO_LT_SHADER_DIR's SPIR-V in --set or --reference-set, else the commit's
             lt2_reference.comp and what it includes), the bounces, the convergence and the settings: a later run
             with the same key reads it, and only a change of the reference's kernel computes it again (--fresh:
             computed again anyway, say after a change to the light lists the kernel reads)
  lt2        the ray-traced lighting (and --lt2-set), its bake read from the rig's bake cache (HALO_LT2_BAKE_CACHE,
             f8-moment's ~/goat-rig/moments/lt2-bake unless --lt2-set gives another); its light (lt2_final's diffuse
             half, E / pi), its reflections (the right half) and its mask (the vis's kind, the suns' visibility, the
             bake held) accumulated over the last --lt2-last of --lt2-hold plays, the --warm frames before the
             frame played whole (halo_replay's "lt2", "lt2_reflect" and "lt2_mask" views). Where the cache does
             not hold the bake whole (the mask's bake held on less of the structure), lt2 is played again held
             --bake-hold plays, which bakes it and writes it to the cache, and says so
  lt2 unscaled  lt2 again with its reflections before their materials' reflection scale (HALO_LT2_REFLECT_DEBUG=11:
             the traced radiance, lt2's estimate of a physical mirror's), for the reflections alone: the reference's
             mirror ray has no scale, so lt2's reflections against it are the estimator's error and the scale's lift
             together, and against this the estimator's alone
The numbers (numpy on the rig): each one's mean colour and luminance, and lt2's against the reference, on the
structure's pixels (the vis's structure where the bake holds it), the sunlit ones, the half shade and the shaded
ones (by the suns' visibility's mean over each 4x4 block: above 0.95, between, below 0.05), the first-person weapon,
the reflections' pixels and the whole picture; the 8x8 blocks' median ratio. A picture
pair (lt2 | reference, each its diffuse light, sqrt-toned to the reference's 98th percentile on the structure) in
--out. Recordings hold the game's art: they stay on the rig, only the picture comes back.
"""

import argparse
import hashlib
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

# (the reference's plays before those accumulated: the exposure's adaptation and the lists' first frames)
REFERENCE_WARM = 20

SAVE = "goat-rig/rt2-bench-views/lt2-reference"
# (lt2's bake cache on the rig: f8-moment's, the player's bake copied there, which every try shares)
BAKE = "goat-rig/moments/lt2-bake"
ROOT = Path(__file__).resolve().parent.parent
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
# (the suns' visibility a 4x4 block's mean, every pixel of a whole block of structure kept: lt2's own visibility a
# pixel is two rays of a pattern over the block, and a pixel chosen by it is chosen by its own noise)
def blocks(a, k=4):
    h, w = (a.shape[0] // k) * k, (a.shape[1] // k) * k
    out = np.zeros(a.shape, np.float32)
    out[:h, :w] = np.repeat(np.repeat(a[:h, :w].reshape(h // k, k, w // k, k).mean(axis=(1, 3)), k, 0), k, 1)
    return out
seen, whole = blocks(m[:, :, 1]), blocks(structure.astype(np.float32)) > 0.99
masks = {"structure": structure, "sunlit (block sun > 0.95)": structure & whole & (seen > 0.95),
         "half shade (block sun 0.05 to 0.95)": structure & whole & (seen >= 0.05) & (seen <= 0.95),
         "shaded (block sun < 0.05)": structure & whole & (seen < 0.05),
         "first-person weapon": np.abs(m[:, :, 0] - 4.0) < 0.25, "whole picture": np.ones_like(structure)}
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
    import rt2_scorecard
    return subprocess.run(rt2_scorecard.ssh(host, script), capture_output=True, text=True).stdout


class Clock:
    """each phase's time, printed as it ends"""

    def __init__(self):
        self.started = self.last = time.monotonic()

    def phase(self, what):
        now = time.monotonic()
        print(f"lt2_reference: {what} in {now - self.last:.0f} s", flush=True)
        self.last = now


def pin(ref):
    """the commit a ref names (origin's first, as goat-rig builds it), so that a later push to the branch, or another
    lane's build of it, cannot change the build under the run"""
    for name in (f"origin/{ref}", ref):
        found = subprocess.run(["git", "rev-parse", "--verify", "--quiet", f"{name}^{{commit}}"], cwd=ROOT,
                               capture_output=True, text=True).stdout.strip()
        if found:
            return found
    raise SystemExit(f"lt2_reference: no commit {ref} here (git fetch first)")


def build(args):
    """the pinned commit's replay built on the rig (goat-rig build <commit> linux_replay); its path under $HOME"""
    done = subprocess.run([sys.executable, str(rt2_clips_rig()), f"@{args.host}", "build", args.commit, "linux_replay"],
                          capture_output=True, text=True)
    lines = [line for line in done.stdout.splitlines() if line.strip()]
    if done.returncode or not lines or not lines[-1].endswith("/halo"):
        raise SystemExit(f"lt2_reference: the build failed: {(done.stderr or done.stdout).strip()[-400:]}")
    path = lines[-1].strip()
    return path[path.index("goat-rig/"):] + "_replay"


def kernel_key(args):
    """what the reference's kernel is: a HALO_LT_SHADER_DIR's lt2_reference.comp.spv where --set gives one, else the
    commit's lt2_reference.comp and every file it includes (its SPIR-V's source, the same compiler for every build)"""
    for setting in args.set + args.reference_set:
        if setting.startswith("HALO_LT_SHADER_DIR="):
            folder = setting.split("=", 1)[1]
            spv = ssh(args.host, f"sha256sum {shlex.quote(folder)}/lt2_reference.comp.spv 2>/dev/null").split()
            if spv:
                return "spv " + spv[0]
    digest, seen, waiting = hashlib.sha256(), set(), ["lt2_reference.comp"]
    while waiting:
        name = waiting.pop()
        if name in seen:
            continue
        seen.add(name)
        text = subprocess.run(["git", "show", f"{args.commit}:port/linux/vulkan/lt/{name}"], cwd=ROOT,
                              capture_output=True, text=True).stdout
        digest.update(name.encode() + b"\0" + text.encode() + b"\0")
        waiting += re.findall(r'^\s*#\s*include\s+"([^"]+)"', text, re.M)
    return "source " + digest.hexdigest()


def job(args, replay, env, steps, clock=None):
    """the recording replayed by one service, a step a play: (folder, request, settings, what) each, its views
    accumulated into folder (under $HOME) after rt_set's settings when given (lt2 reads them again), the step's time
    printed as what when given; the replies"""
    import rt2_bench
    import rt2_scorecard
    ssh(args.host, " && ".join(f"rm -rf ~/{folder} && mkdir -p ~/{folder}" for folder, _, _, _ in steps))
    service = rt2_scorecard.Service(args.host, replay, f"{rt2_bench.REMOTE}/{args.name}/moment.hrpl", env, "shared")
    replies = []
    try:
        for folder, request, settings, what in steps:
            if settings:
                service.ask({"cmd": "rt_set", "env": settings})
            replies.append(service.ask({"cmd": "rt_view", "n": args.frame, "warm": -1,
                                        "save": f"{args.home}/{folder}", "inline": True, "compress": True,
                                        **request}))
            if os.environ.get("LT2_REFERENCE_TIMES"):
                print(f"lt2_reference: (the play {replies[-1].get('ms', 0) / 1000:.1f} s of the step)", flush=True)
            if clock and what:
                clock.phase(what() if callable(what) else what)
    finally:
        service.close()
    return replies


HELD = r"""
import os, sys
import numpy as np
path = sys.argv[1]
n = os.path.getsize(path) // 4 // 13
w = int(round((n * 16 / 9) ** 0.5))
m = np.fromfile(path, dtype=np.float32).reshape(n // w, w, 13)
kind = np.abs(m[:, :, 0] - 1.0) < 0.25
print(float((m[:, :, 2][kind] > 0.5).mean()) if kind.any() else 1.0)
"""


def bake_held(args, folder):
    """the share of the structure's pixels whose bake is held in lt2's mask: 1 when the bake is whole"""
    out = ssh(args.host, f"python3 - ~/{folder}/lt2_mask.f32 <<'PY'\n{HELD}\nPY\n").strip().splitlines()
    return float(out[-1]) if out else 0.0


def flashlight_bounce(argv):
    parser = argparse.ArgumentParser(prog="lt2_reference.py flashlight-bounce",
                                     description="Measure a flashlight's first diffuse bounce on a local held frame.")
    parser.add_argument("recording", type=Path)
    parser.add_argument("--replay", type=Path, required=True)
    parser.add_argument("--frame", type=int, required=True)
    parser.add_argument("--plays", type=int, default=256)
    parser.add_argument("--out", type=Path, default=Path("build/lt2_flashlight_reference"))
    args = parser.parse_args(argv)
    if args.frame < 0 or not 1 <= args.plays <= 100000 - REFERENCE_WARM:
        parser.error(f"--frame must be nonnegative and --plays between 1 and {100000 - REFERENCE_WARM}")
    args.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.out.resolve()) as tmp:
        stage = Path(tmp)
        log = stage / "replay.log"
        request = {"cmd": "rt_view", "view": "lt2", "n": args.frame, "warm": -1, "hold": args.plays + REFERENCE_WARM,
                   "last": args.plays, "accumulate": "lt2", "save": tmp}
        env = dict(os.environ, HALO_LT2_REFERENCE="1", HALO_LT2_REFERENCE_FLASHLIGHT_BOUNCE="1", HALO_LT_SHADER_DIR="")

        def fail(reason):
            failure_log = args.out / "last-failure.log"
            log.replace(failure_log)
            prior = "; the existing lt2.f32 is from a previous run" if (args.out / "lt2.f32").exists() else ""
            raise SystemExit(f"flashlight-bounce: {reason}{prior}, see {failure_log}")

        with log.open("w") as stream:
            try:
                run = subprocess.run([str(args.replay.resolve()), str(args.recording), "--serve", "--verbose"],
                                     env=env, input=json.dumps(request) + "\n", stdout=subprocess.PIPE,
                                     stderr=stream, text=True)
            except OSError as exc:
                stream.write(f"{exc}\n")
                run = None
        if run is None or run.returncode or not run.stdout.strip():
            fail("replay failed")
        try:
            reply = json.loads(run.stdout)
        except ValueError:
            fail("invalid reply from the replay")
        if not reply.get("ok"):
            fail(reply.get("error", "failed to measure the frame"))
        if reply.get("n") != args.frame:
            fail("replay returned a different frame")
        enabled = dispatch_failed = False
        with log.open(errors="replace") as stream:
            for line in stream:
                if "reference dispatch failed" in line:
                    dispatch_failed = True
                if "(flashlight diffuse alone)" in line:
                    enabled = True
        if not enabled:
            fail("replay did not enable the flashlight reference")
        if dispatch_failed:
            fail("the reference kernel failed")
        sums = reply.get("accumulated", [])
        if len(sums) != 1 or sums[0].get("view") != "lt2":
            fail("missing accumulated diffuse light")
        result = sums[0]
        image = stage / "lt2.f32"
        if result["plays"] != args.plays or not image.is_file() or (
                image.stat().st_size != 13 * 4 * result["width"] * result["height"]):
            fail("incomplete accumulated image")
        result.update(f32="lt2.f32", recording=str(args.recording.resolve()), frame=args.frame,
                      term="flashlight diffuse bounce", units="linear E / pi")
        metadata = stage / "reference.json"
        metadata.write_text(json.dumps(result, indent=2) + "\n")
        image.replace(args.out / image.name)
        log.replace(args.out / log.name)
        metadata.replace(args.out / metadata.name)
    print(f"flashlight-bounce: {result['width']}x{result['height']}, {result['plays']} samples in {args.out}")
    return 0


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if argv[:1] == ["flashlight-bounce"]:
        return flashlight_bounce(argv[1:])
    import rt2_bench
    import rt2_scorecard
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", default="5900x", help="the rig holding the recording")
    parser.add_argument("--build", required=True, help="a ref or commit (pinned to its commit; its replay built)")
    parser.add_argument("--name", default="playtest-b30-1814-grid2-r15139c2-r1080", help="the recording")
    parser.add_argument("--frame", type=int, default=600)
    parser.add_argument("--plays", type=int, default=4000, help="the reference's most plays")
    parser.add_argument("--converge", type=float, default=1e-3,
                        help="the reference stops once its error is under this (the replay's converge; 0: --plays)")
    parser.add_argument("--tile", type=int, default=128, help="the squares the convergence is judged over (pixels)")
    parser.add_argument("--bounces", type=int, default=8, help="the reference's bounces (HALO_LT2_REFERENCE)")
    parser.add_argument("--fresh", action="store_true", help="the reference computed again, not read from its cache")
    parser.add_argument("--lt2-hold", type=int, default=60, help="lt2's held plays, its bake read from the cache")
    parser.add_argument("--lt2-last", type=int, default=16, help="lt2's last held plays accumulated")
    parser.add_argument("--bake-hold", type=int, default=1600,
                        help="lt2's held plays when the cache does not hold its whole bake (the bake then written)")
    parser.add_argument("--warm", type=int, default=30,
                        help="lt2's frames before the frame played whole (the rest without their GPU work; -1 all)")
    parser.add_argument("--set", action="append", default=[], help="VAR=value for every replay")
    parser.add_argument("--lt2-set", action="append", default=[], help="VAR=value for lt2's alone")
    parser.add_argument("--reference-set", action="append", default=[],
                        help="VAR=value for the reference's alone (HALO_LT_SHADER_DIR: a kernel try of it, say)")
    parser.add_argument("--out", default="build/lt2_reference")
    args = parser.parse_args(argv)
    clock = Clock()
    args.commit = pin(args.build)
    replay = build(args)
    args.home = ssh(args.host, "echo $HOME").strip()
    clock.phase(f"the build ({args.build} pinned at {args.commit[:10]}: {replay})")
    save = f"{SAVE}/{args.name}/{args.commit[:10]}"
    lt2_env = BASE + args.set + args.lt2_set
    if not any(setting.startswith("HALO_LT2_BAKE_CACHE=") for setting in lt2_env):
        lt2_env.append(f"HALO_LT2_BAKE_CACHE={args.home}/{BAKE}")

    # the reference: its cache (beside the recording) when its key matches, else computed and kept there
    recording = ssh(args.host, f"stat -c '%s %Y' ~/{rt2_bench.REMOTE}/{args.name}/moment.hrpl").strip()
    key_text = json.dumps({"recording": [args.name, recording], "frame": args.frame, "kernel": kernel_key(args),
                           "bounces": args.bounces, "plays": args.plays, "converge": args.converge,
                           "tile": args.tile, "set": sorted(args.set + args.reference_set)}, sort_keys=True)
    key = hashlib.sha256(key_text.encode()).hexdigest()[:16]
    cached = f"{rt2_bench.REMOTE}/{args.name}/lt2-reference/{key}"
    have = ssh(args.host, f"test -f ~/{cached}/key.json && echo yes").strip() == "yes"
    if have and not args.fresh:
        clock.phase(f"the reference read from its cache ({cached})")
    else:
        reply = job(args, replay, BASE + args.set + args.reference_set + [f"HALO_LT2_REFERENCE={args.bounces}"],
                    [(cached, {"view": "lt2", "hold": args.plays + REFERENCE_WARM, "last": args.plays,
                               "accumulate": "lt2,lt2_reflect", "converge": args.converge, "tile": args.tile},
                      None, None)])[0]
        plays = reply["accumulated"][0]["plays"] if reply.get("accumulated") else 0
        state = (f"converged to {reply.get('error', 0):.2g}" if reply.get("converged") else
                 f"not converged (error {reply.get('error', -1):.2g}, under {args.converge:g} wanted)")
        ssh(args.host, f"cat > ~/{cached}/key.json <<'KEY'\n{key_text}\nKEY\n")
        clock.phase(f"the reference: {plays} plays, {state}; kept in {cached}")
    ssh(args.host, f"mkdir -p ~/{save} && ln -sfn ~/{cached} ~/{save}/reference")

    # lt2: its bake from the cache, held only as long as the bake is not whole there; then, in the same service,
    # its reflections before the scale (rt_set: lt2 reads its settings again, the play from the recording's start)
    last = min(args.lt2_last, args.lt2_hold)
    lt2 = {"view": "lt2", "warm": args.warm, "hold": args.lt2_hold, "last": last,
           "accumulate": "lt2,lt2_reflect,lt2_mask"}
    unscaled = {"view": "lt2", "warm": args.warm, "hold": args.lt2_hold, "last": last, "accumulate": "lt2_reflect"}
    state = {}

    def lt2_done():
        state["held"] = bake_held(args, f"{save}/lt2")
        return f"lt2 ({args.lt2_hold} plays held; its bake {state['held'] * 100:.1f}% whole from the cache)"

    job(args, replay, lt2_env, [(f"{save}/lt2", lt2, None, lt2_done),
                                (f"{save}/lt2_unscaled", unscaled, "HALO_LT2_REFLECT_DEBUG=11",
                                 "lt2's reflections before the scale")], clock)
    if state["held"] < 0.995:
        print(f"lt2_reference: the bake cache does not hold this bake whole: held {args.bake_hold} plays to bake "
              f"it (written to the cache for the next run)", flush=True)
        job(args, replay, lt2_env, [(f"{save}/lt2", dict(lt2, hold=args.bake_hold, last=40), None, lt2_done),
                                    (f"{save}/lt2_unscaled", unscaled, "HALO_LT2_REFLECT_DEBUG=11",
                                     "lt2's reflections before the scale")], clock)

    result = json.loads(ssh(args.host, f"python3 - {shlex.quote(args.home + '/' + save)} <<'PY'\n{ANALYSE}\nPY\n")
                        .strip().splitlines()[-1])
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    subprocess.run(["scp", "-q", f"{rt2_scorecard.target(args.host)}:{save}/pair.png", str(out / "pair.png")],
                   check=True)
    clock.phase("the numbers")
    print(f"lt2_reference: frame {args.frame} of {args.name}, {result['size'][0]}x{result['size'][1]}; the "
          f"reference's error {result['reference_error'] * 100:.3f}%; the views in ~/{save}; picture "
          f"{out / 'pair.png'} (lt2 | reference, white {result['white']:.3g})")
    for name, r in result["regions"].items():
        ref = r["reference"]
        print(f"{name} ({r['pixels']} pixels): reference r g b {ref[0]:.4f} {ref[1]:.4f} {ref[2]:.4f}, luminance "
              f"{ref[3]:.4f}")
        ratio = " ".join(f"{a / b:.3f}" if b > 0 else "-" for a, b in zip(r["lt2"], ref))
        print(f"    lt2 / reference (r g b luminance): {ratio}")
    if result["lt2_blocks"]:
        print(f"lt2 / reference in the structure's 8x8 blocks, p10 p50 p90: "
              f"{' '.join(f'{x:.3f}' for x in result['lt2_blocks'])}")
    print(f"lt2_reference: {time.monotonic() - clock.started:.0f} s in all", flush=True)
    return 0


def rt2_clips_rig():
    import rt2_clips
    return rt2_clips.RIG


if __name__ == "__main__":
    sys.exit(main())
