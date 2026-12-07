#!/usr/bin/env python3
"""The lt2 bake audit: every campaign map's BSPs baked once with HALO_LT2_AUDIT (xgpu_vulkan_lt2_bake.c's
lt2_bake_audit_dump: each texel's light, its two halves' (the even- and odd-numbered samples: their difference is
the noise), the lightmap and the anchor's low-pass there, bad values; the structure's mesh and the lamps; the bake's
numbers), then measured here on the CPU and ranked. It measures; it changes nothing of lt2's.

    python3 tools/lt2_audit.py run --build <ref> --out DIR [--hosts 5900x,omarchy] [--maps a10,b40]
        each map played once (goat-rig run, hidden and muted, the bake's cache none, the bake gate holding the
        clock while each BSP bakes), switch_bsp through every BSP; its dumps and log fetched into DIR/<host>/<map>
    python3 tools/lt2_audit.py measure --out DIR
        the checks, from the dumps: DIR/table.md and table.csv (a row a BSP), DIR/<map>.png (a page a map),
        DIR/spots.json (the worst places, with their cameras)
    python3 tools/lt2_audit.py render --build <ref> --out DIR
        the worst places drawn (Classic and lt2 at 1920x1080 on the 5900x) and lt2's passes timed there
        (debug.kernel_times) at 1920x1080 and 3840x2160 on both hosts, a run a map and variant
    python3 tools/lt2_audit.py report --out DIR
        DIR/spots/pictures (Classic | lt2, labelled), DIR/pass_times.csv and pass_times.md (each GPU and size: the
        three most expensive passes and their share of the frame, the outlier views)

The checks (a texel's numbers, lt/lt2_bake_audit.comp's):
- noise: the halves' difference, in stops, |log2(even / odd)| / 2 (the mean's error is about half the halves'
  difference), of the texel's still light (lamps and gather), as the player sees it through the anchor (the anchored
  light is the lightmap times the bake over its low-pass: the bake's relative noise passes through it); visible
  noise weighs it by the lightmap's brightness there (Halo's gamma: a dark corner's noise is not seen);
- cells: each triangle's lattice cells' aspect (its longest side over its height: the cells have its shape), the
  noisy surfaces' aspect for #1850;
- mismatch: the bake low-passed over the lightmap's texel against the lightmap there (the anchor's ratio), in stops:
  where the bake is about 0 and the lightmap lit (the anchor then falls back to the lightmap alone, or blotches), and
  where the ratio passes the anchor's clamp (lt/lt2_still.glsl's LT2_ANCHOR_RANGE, 8 stops);
- bad values: NaN, infinities, negative sums;
- seams: across each edge two triangles share (by their corners' places), the bake's light at the edge from each
  side (its texels interpolated there), where the surface goes on smoothly (normals within 15 degrees);
- the bake's numbers: GPU time, seconds from the lattice to the whole bake, lamps by kind, triangles, texels, the near
  lists' occupancy, the buffers' bytes; and from the log the bake gate's hold, the kernels' making, the ray-traced
  scene's memory.
The fog air grid's (lane D's) open cells with no still light are not checked: the air grid is made by the played
frames' lanes, not by the bake, so a hidden load that holds for its bakes does not make it.
"""

import argparse
import csv
import json
import math
import re
import struct
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

RIG = ROOT / "tools" / "rig" / "goat-rig"
REMOTE = "goat-rig/scratch/lt2-audit"
# every campaign map and its BSPs (the scenario's structure BSPs: tools/lightmap_fingerprint.py's TagCache.bsps)
MAPS = {"a10": 9, "a30": 2, "a50": 4, "b30": 2, "b40": 13, "c10": 6, "c20": 4, "c40": 13, "d20": 5, "d40": 10}
# the scenario seconds before the first switch, and between switches on each host (its GPU's bake with
# HALO_LT2_BAKE_MS's budget a frame, the bake's waits for its inputs and to settle, with room)
FIRST = 6.0
EVERY = {"5900x": 20.0, "omarchy": 35.0}
# the bake samples' halves: the mean's error from the halves' difference
LUMA = (0.2126, 0.7152, 0.0722)
# a texel is lit enough to measure where its still light (E / pi) is past this, and the lightmap's light is
LIT = 1.0e-4
# the anchor's clamp (lt/lt2_still.glsl): the lightmap more than this over the low-pass, the lightmap alone
ANCHOR_RANGE = 256.0
# the seams: two triangles' normals within this, an edge's jump measured in stops
SEAM_DEGREES = 15.0


def say(text):
    print(text, flush=True)


def ssh(host, script, check=True):
    import rt2_stability
    result = subprocess.run(["ssh", "-o", "BatchMode=yes", rt2_stability.ssh_target(host), "bash", "-s"],
                            input=script, text=True, capture_output=True)
    if check and result.returncode:
        raise SystemExit(f"lt2_audit: {host}: {result.stderr.strip()[-600:]}")
    return result.stdout


# ---------- the runs

def cues(level, bsps, every, order=None):
    """the run's cues: no damage, no AI, then each BSP switched to in turn, every seconds apart (the first: the one the
    level starts in makes no bake of its own). A switch's bake holds the clock where the bake gate does
    (lt2_bake_hold.c), and else bakes as the level plays (HALO_LT2_BAKE_MS); every leaves room for either. Two cues a
    BSP at the most: the game takes 32 (network_test.c's cues[32])"""
    out = [(1, "object_cannot_take_damage (players)"), (1, "show_hud 0"), (2, "ai_erase_all")]
    t = FIRST
    for bsp in (order if order is not None else range(bsps)):
        out += [(t, f"switch_bsp {bsp}"), (t + 1.0, "object_cannot_take_damage (players)")]
        t += every
    return out, t


def run_map(host, build, level, home, out, order=None):
    import rt2_clips
    bsps = MAPS[level]
    lines, end = cues(level, bsps, EVERY.get(host, 30.0), order)
    # (a run of an order of its own: its folder <map>+<n>, so the first run's dumps stay)
    name = level if order is None else f"{level}+{'-'.join(map(str, order))}"
    label = f"lt2-audit-{name}"
    audit = f"{home}/{REMOTE}/{build.replace('/', '-')}/{name}"
    ssh(host, f"rm -rf {audit} && mkdir -p {audit}")
    env = ["HALO_RAY_TRACED_LIGHTING=1", "HALO_SKIP_CINEMATICS=1", "HALO_NETWORK_TEST_START=2", "HALO_HIDE_HUD=1",
           "HALO_SPARTAN_LINK_HINT=true", rt2_clips.MCC_IMPORT, f"HALO_NETWORK_TEST=campaign:levels\\{level}\\{level}",
           "HALO_NETWORK_TEST_CUES=" + "|".join(f"{t:g} {line}" for t, line in lines),
           f"HALO_SCREENSHOT_AT={end + 2:g},quit", "HALO_LT2_BAKE_CACHE=", "HALO_LT2_BAKE_MS=60", f"HALO_LT2_AUDIT={audit}"]
    who = rt2_clips.owner_playing(host)
    if who:
        raise SystemExit(f"lt2_audit: {host}'s owner is playing ({who}); not starting")
    started = time.monotonic()
    command = [sys.executable, str(RIG), f"@{host}", "run", label, "--build", build, "--shared", "--size",
               "1280x720", "--seconds", "1500", "--", *env]
    result = subprocess.run(command, text=True, capture_output=True)
    dest = out / host / name
    dest.mkdir(parents=True, exist_ok=True)
    (dest / "run.txt").write_text(result.stdout + result.stderr)
    import rt2_stability
    ssh(host, f"cp ~/goat-rig/runs/{label}/game/halo.log {audit}/halo.log 2>/dev/null || true", check=False)
    subprocess.run(f"ssh -o BatchMode=yes {rt2_stability.ssh_target(host)} 'cd {audit} && tar cf - .' | "
                   f"tar xf - -C {dest}", shell=True, check=False)
    seconds = time.monotonic() - started
    dumps = len(list(dest.glob("bsp-*.audit")))
    say(f"lt2_audit: {host} {level}: {dumps} bakes dumped of {bsps} BSPs, {seconds:.0f} s (exit {result.returncode})")
    return level, dumps, seconds


def run(args):
    out = Path(args.out).expanduser()
    out.mkdir(parents=True, exist_ok=True)
    hosts = args.hosts.split(",")
    levels = args.maps.split(",") if args.maps else list(MAPS)
    # (--order "a50:1,0;b30:1,0": those maps' BSPs in that order, one host: the BSP a level starts in is baked as its
    # load holds, which a run's first cues can outrun, so a second run switches to it from another)
    if args.order:
        homes = {h: ssh(h, "echo $HOME").strip() for h in hosts}
        jobs = [(level, [int(b) for b in bsps.split(",")]) for level, bsps in
                (item.split(":") for item in args.order.split(";"))]
        for k, (level, order) in enumerate(jobs):
            h = hosts[k % len(hosts)]
            run_map(h, args.build, level, homes[h], out, order)
        return
    # (the maps shared between the hosts by their BSPs, largest first, each to the host with the least so far)
    load = {h: 0 for h in hosts}
    queue = {h: [] for h in hosts}
    for level in sorted(levels, key=lambda m: -MAPS[m]):
        h = min(hosts, key=lambda k: load[k])
        queue[h].append(level)
        load[h] += MAPS[level]
    for h in hosts:
        subprocess.run([sys.executable, str(RIG), f"@{h}", "build", args.build], capture_output=True)
    homes = {h: ssh(h, "echo $HOME").strip() for h in hosts}

    def host_queue(h):
        return [run_map(h, args.build, level, homes[h], out) for level in queue[h]]

    with ThreadPoolExecutor(len(hosts)) as pool:
        for h, done in zip(hosts, pool.map(host_queue, hosts)):
            say(f"lt2_audit: {h} done: {done}")


# ---------- the dumps

def read_mesh(path):
    import numpy as np
    data = path.read_bytes()
    if data[:8] != b"LT2DUMP1":
        raise ValueError(path)
    count = struct.unpack_from("<I", data, 8)[0]
    rec = np.dtype([("p", "<f4", (3, 3)), ("n", "<u4", 3), ("word", "<u4"), ("texel", "<f4"), ("longest", "<f4")])
    tris = np.frombuffer(data, rec, count, 12)
    at = 12 + count * rec.itemsize
    nwords = struct.unpack_from("<I", data, at)[0]
    words = np.frombuffer(data, "<u4", nwords, at + 4)
    return tris, words


def read_audit(path):
    import numpy as np
    data = path.read_bytes()
    if data[:8] != b"LT2AUD01":
        raise ValueError(path)
    texels, triangles = struct.unpack_from("<II", data, 8)
    raw = np.frombuffer(data, "<u4", texels * 8, 16).reshape(texels, 8)
    halves = raw[:, :7].copy().view("<f2").reshape(texels, 14).astype(np.float64)
    names = ["lamps", "gather", "lamps_even", "lamps_odd", "gather_even", "gather_odd", "page", "low", "own", "sun",
             "near", "back", "samples", "held"]
    out = {name: halves[:, k] for k, name in enumerate(names)}
    out["bad"] = raw[:, 7]
    return out, texels, triangles


def unfold(packed):
    import numpy as np
    x = np.clip((packed & 0xFFFF).astype(np.int16).astype(np.float64) / 32767.0, -1, 1)
    y = np.clip((packed >> 16).astype(np.int16).astype(np.float64) / 32767.0, -1, 1)
    z = 1.0 - np.abs(x) - np.abs(y)
    t = np.maximum(-z, 0.0)
    x = x + np.where(x >= 0, -t, t)
    y = y + np.where(y >= 0, -t, t)
    v = np.stack([x, y, z], -1)
    return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-12)


def lattice_points(tris):
    """each texel's triangle, its barycentrics (u, v) and its world place, in the lattice's order (a triangle's R + 1
    rows, row j's points i = 0..R - j; its first texel its table word's high bits)"""
    import numpy as np
    R = (tris["word"] & 1023).astype(np.int64)
    first = (tris["word"] >> 10).astype(np.int64)
    counts = np.where(R > 0, (R + 1) * (R + 2) // 2, 0)
    total = int((first + counts).max()) if len(R) else 0
    tri = np.full(total, -1, np.int64)
    u = np.zeros(total)
    v = np.zeros(total)
    # (the triangles of each R at once: one pattern of points, offset by each one's first texel)
    for r in np.unique(R[R > 0]):
        ts = np.nonzero(R == r)[0]
        j, i = np.meshgrid(np.arange(r + 1), np.arange(r + 1), indexing="ij")
        keep = i + j <= r
        local = np.arange(int(keep.sum()))
        at = (first[ts][:, None] + local[None, :]).ravel()
        tri[at] = np.repeat(ts, len(local))
        u[at] = np.tile(i[keep] / r, len(ts))
        v[at] = np.tile(j[keep] / r, len(ts))
    P = tris["p"].astype(np.float64)
    ok = tri >= 0
    w = np.zeros((total, 3))
    w[ok, 0], w[ok, 1], w[ok, 2] = 1 - u[ok] - v[ok], u[ok], v[ok]
    place = np.einsum("nk,nkd->nd", w, P[np.maximum(tri, 0)])
    return tri, u, v, place


def bsp_of_dumps(log, count):
    """each dump's BSP: the switch_bsp cue run last before it (the log's cue lines and the bake's "audit n written");
    one before any is the BSP the level started in, which is the one switched to that made no bake of its own"""
    bsp, out, switched, baked = None, {}, [], set()
    for line in log.splitlines():
        m = re.search(r"network test: cue at tick \d+:\s+switch_bsp (\d+)", line)
        if m:
            bsp = int(m.group(1))
            switched.append(bsp)
        m = re.search(r"lt2 bake: audit (\d+) written", line)
        if m:
            out[int(m.group(1))] = bsp
            if bsp is not None:
                baked.add(bsp)
    unbaked = [b for b in switched if b not in baked]
    start = unbaked[0] if unbaked else -1
    return [start if out.get(k) is None else out[k] for k in range(count)]


def log_numbers(log):
    """from the game's log: each dump's bake gate (the loading screen's seconds held for it, in the dumps' order), the
    kernels' making, each structure's acceleration structure (MB, by its triangles) and the top levels' most"""
    lines = log.splitlines()
    held, pending = [], None
    for line in lines:
        m = re.search(r"lt2 bake: audit (\d+) written", line)
        if m:
            pending = int(m.group(1))
        m = re.search(r"lt2 bake: settled after ([\d.]+) s", line)
        if m and pending is not None:
            held.append((pending, float(m.group(1))))
            pending = None
    kernels = re.findall(r"lt2: (\d+) of (\d+) kernels made in ([\d.]+) s", log)
    blas = {}
    for tri, mb in re.findall(r"meshes built: 1, (\d+) triangles, ([\d.]+) MB of structures", log):
        blas[int(tri)] = max(blas.get(int(tri), 0.0), float(mb))
    tops = [float(x) for x in re.findall(r"top levels ([\d.]+) MB", log)]
    return {"held": dict(held), "kernels_s": sum(float(k[2]) for k in kernels) if kernels else None,
            "blas": blas, "tlas_mb": max(tops) if tops else None}


def measure_bsp(level, host, bsp, base, log):
    """one BSP's numbers and its worst places"""
    import numpy as np
    audit, texels, triangles = read_audit(base.with_suffix(".audit"))
    mesh_path = next(base.parent.glob(base.name + "-*.bin"))
    tris, words = read_mesh(mesh_path)
    info = json.loads(base.with_suffix(".json").read_text())
    tri, u, v, place = lattice_points(tris)
    n = min(len(tri), texels)
    tri, u, v, place = tri[:n], u[:n], v[:n], place[:n]
    a = {k: val[:n] for k, val in audit.items()}
    held = (a["held"] > 0.5) & (tri >= 0)
    light = a["lamps"] + a["gather"]
    even = a["lamps_even"] + a["gather_even"]
    odd = a["lamps_odd"] + a["gather_odd"]
    lit = held & (light > LIT) & (even > 0) & (odd > 0)
    # (noise: the mean's error, about half the halves' difference, in stops; visible: by the lightmap's level in
    # Halo's gamma, its brightness as the player sees it, 0..1)
    noise = np.zeros(n)
    noise[lit] = np.abs(np.log2(even[lit] / odd[lit])) * 0.5
    seen = np.clip(a["page"], 0, 1) ** (1 / 2.2)
    visible = noise * seen
    # (where the anchor falls back to the lightmap alone, the bake's ratio past its clamp, none of its noise is seen)
    visible[held & (a["page"] > LIT) & (a["low"] * ANCHOR_RANGE < a["page"])] = 0.0
    # (the triangles' cells: their aspect, the longest side over the height to it)
    P = tris["p"].astype(np.float64)
    e = np.stack([np.linalg.norm(P[:, 1] - P[:, 0], axis=1), np.linalg.norm(P[:, 2] - P[:, 1], axis=1),
                  np.linalg.norm(P[:, 0] - P[:, 2], axis=1)], 1)
    area2 = np.linalg.norm(np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0]), axis=1)
    longest = e.max(1)
    aspect = np.where(area2 > 0, longest * longest / np.maximum(area2, 1e-12), 0)
    R = (tris["word"] & 1023).astype(np.float64)
    # (mismatch: the anchor's ratio, the lightmap over the bake's low-pass, in stops, where the lightmap is lit)
    paged = held & (a["page"] > LIT)
    ratio = np.full(n, np.nan)
    ratio[paged] = np.log2(np.maximum(a["page"][paged], 1e-9) / np.maximum(a["low"][paged], 1e-9))
    # (and not a texel whose lightmap is saturated: a glowing surface's own, which no bake lights)
    dark_bake = paged & (a["low"] < a["page"] / ANCHOR_RANGE) & ~lamp_surface(tris, words, tri) & (a["page"] < 0.98)
    bad = int(np.count_nonzero(a["bad"]))
    nan = int(np.count_nonzero(a["bad"] & 1))
    inf = int(np.count_nonzero(a["bad"] & 2))
    neg = int(np.count_nonzero(a["bad"] & 4))
    # (seams: each shared edge's light from both sides, by its corners' places; the light at an edge point is the
    # texel there: the lattice's points on an edge are its own, so each side's are compared at the edge's ends' and
    # middle's places)
    seam_stops = seams(tris, tri, u, v, light, held)
    near = a["near"][held]
    row = {
        "map": level, "host": host, "bsp": bsp, "triangles": int(triangles), "texels": int(texels),
        "lamps": info.get("lamps"), "emitters": info.get("emitters"), "self_lit": info.get("self_lit"),
        "still_lights": info.get("still_lights"), "glows": info.get("glows"),
        "noise_p50": float(np.percentile(noise[lit], 50)) if lit.any() else 0.0,
        "noise_p99": float(np.percentile(noise[lit], 99)) if lit.any() else 0.0,
        "visible_p99": float(np.percentile(visible[lit], 99)) if lit.any() else 0.0,
        "noisy_cells_aspect_p50": float(np.median(aspect[tri[lit][noise[lit] > np.percentile(noise[lit], 99)]]))
        if lit.sum() > 100 else 0.0,
        "mismatch_p50": float(np.nanpercentile(ratio, 50)) if paged.any() else 0.0,
        "mismatch_p95_abs": float(np.nanpercentile(np.abs(ratio), 95)) if paged.any() else 0.0,
        "dark_bake_share": float(dark_bake.sum() / max(paged.sum(), 1)),
        "bad": bad, "nan": nan, "inf": inf, "negative": neg,
        "seams_over_half_stop": int((seam_stops > 0.5).sum()), "seams_p99": float(np.percentile(seam_stops, 99))
        if len(seam_stops) else 0.0,
        "near_mean": float(near.mean()) if len(near) else 0.0, "near_full_share": float((near >= 31.5).mean())
        if len(near) else 0.0,
        "gpu_s": info.get("gpu_seconds"), "ms_per_million": info.get("ms_per_million"),
        "s_lattice_to_whole": info.get("seconds_lattice_to_whole"), "s_bake": info.get("seconds_bake"),
        "texels_mb": (info.get("texels_buffer_bytes") or 0) / 2 ** 20,
        "lamps_mb": (info.get("lamps_buffer_bytes") or 0) / 2 ** 20,
    }
    # (the worst places: texels with the most visible noise, the darkest bake under a lit lightmap, bad values)
    spots = []

    def spot(kind, k, value):
        t = int(tri[k])
        normal = np.cross(P[t, 1] - P[t, 0], P[t, 2] - P[t, 0])
        normal /= max(np.linalg.norm(normal), 1e-12)
        nsum = unfold(tris["n"][t]).sum(0)
        if normal @ nsum < 0:
            normal = -normal
        eye = clear_eye(P, place[k], normal)
        d = place[k] - eye
        yaw = math.degrees(math.atan2(d[1], d[0])) % 360
        pitch = math.degrees(math.atan2(d[2], math.hypot(d[0], d[1])))
        spots.append({"map": level, "bsp": bsp, "host": host, "kind": kind, "value": float(value), "triangle": t,
                      "place": place[k].round(3).tolist(), "normal": normal.round(3).tolist(),
                      "aspect": float(aspect[t]), "R": int(R[t]), "texel": float(tris["texel"][t]),
                      "page": float(a["page"][k]), "light": float(light[k]), "noise": float(noise[k]),
                      "camera": f'debug_camera_set "{eye[0]:.3f} {eye[1]:.3f} {eye[2]:.3f} {yaw:.1f} {pitch:.1f} 0 70"'})

    if lit.any():
        # (a triangle's visible noise: its texels' 90th percentile, so one texel alone does not rank it: the lit
        # texels sorted by triangle, then by visible noise, each triangle's run read at 90% of its length)
        idx = np.nonzero(lit)[0]
        order = idx[np.lexsort((visible[idx], tri[idx]))]
        ts, starts, lengths = np.unique(tri[order], return_index=True, return_counts=True)
        keep = lengths >= 6
        ts, starts, lengths = ts[keep], starts[keep], lengths[keep]
        p90 = visible[order[starts + (0.9 * (lengths - 1)).astype(np.int64)]]
        for g in np.argsort(-p90)[:40]:
            run_ = order[starts[g]:starts[g] + lengths[g]]
            spot("noise", run_[-1], p90[g])
    if dark_bake.any():
        idx = np.nonzero(dark_bake)[0]
        for k in idx[np.argsort(-a["page"][idx])][:: max(1, len(idx) // 12)][:12]:
            spot("dark bake", k, a["page"][k])
    for k in np.nonzero(a["bad"])[0][:3]:
        spot("bad value", k, float(a["bad"][k]))
    return row, spots, {"noise": noise, "visible": visible, "ratio": ratio, "place": place, "lit": lit,
                        "paged": paged, "aspect": aspect, "tri": tri}


def lamp_surface(tris, words, tri):
    """each texel whether its triangle is one of the bake's triangle lamps (the same corners): a lamp's own surface,
    whose lightmap holds its glow and which the bake does not light"""
    import numpy as np
    floats = words.view("<f4")
    count = int(words[0])
    at = 4 + 8 * 16 + 8 * 8
    keys = set()
    for k in range(count):
        w = at + k * 16
        if int(words[w + 3]) != 0:
            continue
        c = floats[w:w + 3].astype(np.float64)
        e1 = floats[w + 4:w + 7].astype(np.float64)
        e2 = floats[w + 8:w + 11].astype(np.float64)
        keys.add(tuple(np.round(c + (e1 + e2) / 3, 2)))
    P = tris["p"].astype(np.float64)
    centres = np.round(P.mean(1), 2)
    is_lamp = np.array([tuple(c) in keys for c in centres])
    return np.where(tri >= 0, is_lamp[np.maximum(tri, 0)], False)


def seams(tris, tri, u, v, light, held):
    """each shared edge's jump in stops: the light at its ends and middle from either triangle's texels"""
    import numpy as np
    P = tris["p"].astype(np.float64)
    R = (tris["word"] & 1023).astype(np.int64)
    first = (tris["word"] >> 10).astype(np.int64)
    normals = np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0])
    normals /= np.maximum(np.linalg.norm(normals, axis=1, keepdims=True), 1e-12)
    cos_limit = math.cos(math.radians(SEAM_DEGREES))

    def index(i, j, r):
        return j * (2 * r + 3 - j) // 2 + i

    # (a corner's texel: corner 0 at (0, 0), 1 at (R, 0), 2 at (0, R))
    def corner_light(t, c):
        r = R[t]
        k = first[t] + (index(0, 0, r) if c == 0 else index(r, 0, r) if c == 1 else index(0, r, r))
        return light[k] if k < len(light) and held[k] else np.nan

    edges = {}
    for t in np.nonzero(R)[0]:
        for c in range(3):
            a, b = P[t, c], P[t, (c + 1) % 3]
            key = tuple(sorted([tuple(np.round(a, 3)), tuple(np.round(b, 3))]))
            edges.setdefault(key, []).append((t, c))
    out = []
    for key, sides in edges.items():
        if len(sides) != 2:
            continue
        (t0, c0), (t1, c1) = sides
        if abs(normals[t0] @ normals[t1]) < cos_limit:
            continue
        # (the edge's two ends' light on each side; ends matched by place)
        for end in range(2):
            ca = (c0 + end) % 3
            pa = P[t0, ca]
            cb = min(range(3), key=lambda c: np.linalg.norm(P[t1, c] - pa))
            la, lb = corner_light(t0, ca), corner_light(t1, cb)
            if la > LIT and lb > LIT:
                out.append(abs(math.log2(la / lb)))
    return np.array(out)


def first_hit(P, origin, d, reach):
    """the nearest of the triangles P a ray meets within reach (Moller-Trumbore over them all), inf none"""
    import numpy as np
    e1, e2 = P[:, 1] - P[:, 0], P[:, 2] - P[:, 0]
    h = np.cross(d[None, :], e2)
    det = np.einsum("ij,ij->i", h, e1)
    ok = np.abs(det) > 1e-12
    inv = np.where(ok, 1.0 / np.where(ok, det, 1.0), 0.0)
    s = origin[None, :] - P[:, 0]
    u = np.einsum("ij,ij->i", h, s) * inv
    q = np.cross(s, e1)
    v = (q @ d) * inv
    t = np.einsum("ij,ij->i", q, e2) * inv
    hit = ok & (u >= 0) & (v >= 0) & (u + v <= 1) & (t > 1e-3) & (t < reach)
    return float(t[hit].min()) if hit.any() else math.inf


def clear_eye(P, place, normal):
    """a camera place looking at place: out along its normal (a floor's or ceiling's at a slant), as far as the
    structure leaves a clear view, 3 wu at the most, at least 0.6"""
    import numpy as np
    n = np.asarray(normal, float)
    out = n if abs(n[2]) < 0.8 else (n + np.array([0.6, 0.0, 0.0])) / np.linalg.norm(n + np.array([0.6, 0.0, 0.0]))
    out = out + np.array([0.0, 0.0, 0.15])
    out /= np.linalg.norm(out)
    start = np.asarray(place, float) + n * 0.01
    free = first_hit(P, start, out, 3.0)
    distance = max(min(3.0, free - 0.3), 0.6)
    return start + out * distance


def measure(args):
    import numpy as np
    out = Path(args.out).expanduser()
    rows, spots = [], []
    pages = {}
    for host_dir in sorted(p for p in out.iterdir() if p.is_dir() and p.name in ("5900x", "omarchy")):
        for level_dir in sorted(p for p in host_dir.iterdir() if p.is_dir()):
            log = ""
            if (level_dir / "halo.log").exists():
                log = (level_dir / "halo.log").read_text(errors="replace")
            bases = sorted(level_dir.glob("bsp-*.audit"), key=lambda p: int(p.stem.split("-")[1]))
            bsps = bsp_of_dumps(log, len(bases))
            numbers = log_numbers(log)
            for base, bsp in zip(bases, bsps):
                try:
                    row, found, arrays = measure_bsp(level_dir.name.split("+")[0], host_dir.name, bsp,
                                                     base.with_suffix(""), log)
                except (ValueError, StopIteration, OSError) as error:
                    say(f"lt2_audit: {base}: {error}")
                    continue
                row["dump"] = f"{level_dir.name}/{base.stem}"
                for spot_ in found:
                    spot_["dump"] = row["dump"]
                k = int(base.stem.split("-")[1])
                row["hold_s"] = numbers["held"].get(k)
                row["kernels_s"] = numbers["kernels_s"]
                row["blas_mb"] = numbers["blas"].get(row["triangles"])
                row["tlas_mb"] = numbers["tlas_mb"]
                rows.append(row)
                spots += found
                pages.setdefault(level_dir.name.split("+")[0], []).append((row, arrays))
                say(f"lt2_audit: {level_dir.name} bsp {bsp} ({base.stem}): noise p99 {row['noise_p99']:.3f} stops, "
                    f"visible p99 {row['visible_p99']:.3f}, mismatch p95 {row['mismatch_p95_abs']:.2f}, "
                    f"dark {row['dark_bake_share']:.3%}, bad {row['bad']}, seams {row['seams_over_half_stop']}")
    if not rows:
        raise SystemExit("lt2_audit: no dumps")
    # (a BSP baked twice, a run's own or two runs': its last bake's row and places alone)
    last = {}
    for k, r in enumerate(rows):
        last[(r["map"], r["bsp"])] = k
    keep = sorted(last.values())
    kept = {(rows[k]["map"], rows[k]["bsp"], rows[k]["dump"], rows[k]["host"]) for k in keep}
    rows = [rows[k] for k in keep]
    spots = [s for s in spots if (s["map"], s["bsp"], s["dump"], s["host"]) in kept]
    pages = {level: [(r, arr) for r, arr in items if (r["map"], r["bsp"], r["dump"], r["host"]) in kept]
             for level, items in pages.items()}
    keys = list(rows[0].keys())
    with open(out / "table.csv", "w", newline="") as f:
        w = csv.DictWriter(f, keys)
        w.writeheader()
        w.writerows(rows)
    md = ["| map | bsp | host | triangles | texels | lamps (emitters/self-lit/still/glows) | noise p50 / p99 (stops) | "
          "visible p99 | noisy cells' aspect | mismatch p50 / p95 (stops) | dark bake | bad | seams > 0.5 stop | "
          "near mean / full | bake GPU s | lattice to whole s | bake gate s | texels MB | lamps MB | BLAS MB |",
          "|" + "---|" * 20]
    for r in rows:
        md.append(f"| {r['map']} | {r['bsp']} | {r['host']} | {r['triangles']} | {r['texels']} | {r['lamps']} "
                  f"({r['emitters']}/{r['self_lit']}/{r['still_lights']}/{r['glows']}) | {r['noise_p50']:.3f} / "
                  f"{r['noise_p99']:.3f} | {r['visible_p99']:.3f} | {r['noisy_cells_aspect_p50']:.1f} | "
                  f"{r['mismatch_p50']:+.2f} / {r['mismatch_p95_abs']:.2f} | {r['dark_bake_share']:.2%} | {r['bad']} | "
                  f"{r['seams_over_half_stop']} | {r['near_mean']:.1f} / {r['near_full_share']:.0%} | "
                  f"{(r['gpu_s'] or 0):.2f} | {(r['s_lattice_to_whole'] or 0):.1f} | {r['hold_s'] or '-'} | "
                  f"{r['texels_mb']:.0f} | {r['lamps_mb']:.1f} | {r['blas_mb'] or '-'} |")
    (out / "table.md").write_text("\n".join(md) + "\n")
    # (the worst places overall: the most visible noise, the darkest bake under a lit lightmap, every bad value)
    def spread(candidates, most, apart=12.0, per_bsp=2):
        """the largest first, none within apart wu of one taken, at most per_bsp of a BSP"""
        taken, count = [], {}
        for s_ in candidates:
            key = (s_["map"], s_["bsp"])
            if count.get(key, 0) >= per_bsp or any(t["map"] == s_["map"] and t["bsp"] == s_["bsp"] and
                                                    math.dist(t["place"], s_["place"]) < apart for t in taken):
                continue
            taken.append(s_)
            count[key] = count.get(key, 0) + 1
            if len(taken) == most:
                break
        return taken

    ranked = spread(sorted([s for s in spots if s["kind"] == "noise"], key=lambda s: -s["value"]), 12) + \
        spread(sorted([s for s in spots if s["kind"] == "dark bake"], key=lambda s: -s["value"]), 6) + \
        [s for s in spots if s["kind"] == "bad value"][:4]
    (out / "spots.json").write_text(json.dumps(ranked, indent=1))
    pictures(out, pages)
    say(f"lt2_audit: {len(rows)} BSPs measured; {out / 'table.md'}, {out / 'spots.json'}")


def pictures(out, pages):
    """a page a map: each BSP's texels from above (x, y), coloured by visible noise and by the mismatch"""
    import numpy as np
    from PIL import Image, ImageDraw
    for level, items in pages.items():
        panels = []
        for row, arr in items:
            place, lit, paged = arr["place"], arr["lit"], arr["paged"]
            if not lit.any():
                continue
            lo, hi = place[lit].min(0), place[lit].max(0)
            size = 320
            scale = (size - 10) / max(hi[0] - lo[0], hi[1] - lo[1], 1e-3)
            img = np.zeros((size, size * 2, 3))
            px = ((place[:, 0] - lo[0]) * scale + 5).astype(int).clip(0, size - 1)
            py = (size - 1 - ((place[:, 1] - lo[1]) * scale + 5)).astype(int).clip(0, size - 1)
            vis = np.clip(arr["visible"] / 0.15, 0, 1)
            sel = np.nonzero(lit)[0]
            order = sel[np.argsort(vis[sel])]
            img[py[order], px[order]] = np.stack([vis[order], 0.25 + 0.0 * vis[order], 1 - vis[order]], 1)
            sel = np.nonzero(paged)[0]
            r = np.clip(np.nan_to_num(arr["ratio"][sel]) / 4, -1, 1)
            order = sel[np.argsort(np.abs(r))]
            r = np.clip(np.nan_to_num(arr["ratio"][order]) / 4, -1, 1)
            img[py[order], px[order] + size] = np.stack([np.maximum(r, 0), 0.2 + 0 * r, np.maximum(-r, 0)], 1)
            panel = Image.fromarray((img * 255).astype(np.uint8))
            canvas = Image.new("RGB", (size * 2, size + 34), (17, 17, 17))
            canvas.paste(panel, (0, 34))
            d = ImageDraw.Draw(canvas)
            d.text((4, 2), f"bsp {row['bsp']} ({row['host']}): noise p99 {row['noise_p99']:.3f} st, visible p99 "
                   f"{row['visible_p99']:.3f}; mismatch p95 {row['mismatch_p95_abs']:.2f} st, dark "
                   f"{row['dark_bake_share']:.2%}, bad {row['bad']}", fill=(255, 255, 255))
            d.text((4, 18), "left: visible noise (blue none, red 0.15 stop+), from above;  right: lightmap over the "
                   "bake's low-pass (red lightmap brighter, blue darker, 4 stops full)", fill=(240, 200, 60))
            panels.append(canvas)
        if not panels:
            continue
        w = max(p.width for p in panels)
        page = Image.new("RGB", (w, sum(p.height + 6 for p in panels) + 30), (10, 10, 10))
        ImageDraw.Draw(page).text((6, 8), f"lt2 bake audit: {level}", fill=(255, 255, 255))
        y = 30
        for p in panels:
            page.paste(p, (0, y))
            y += p.height + 6
        page.save(out / f"{level}.png")


# ---------- the worst places drawn, and lt2's passes timed there

# each camera held this long (scenario seconds), its picture this far into it (the auto exposure adapted), and the
# waits after a BSP switch (its bake from the cache, or made)
HOLD, SHOT = 5.0, 4.0
SWITCH_WAIT = {"5900x": 20.0, "omarchy": 35.0}
# the runs: (host, variant, size, pictures)
RUNS = [("5900x", "classic", "1920x1080"), ("5900x", "lt2", "1920x1080"), ("5900x", "lt2", "3840x2160"),
        ("omarchy", "lt2", "1920x1080"), ("omarchy", "lt2", "3840x2160")]


def spot_cues(spots, wait):
    out = [(1, "object_cannot_take_damage (players)"), (1, "show_hud 0"), (2, "ai_erase_all")]
    t, bsp, shots = FIRST, None, []
    for s in spots:
        if s["bsp"] != bsp:
            out.append((t, f"switch_bsp {s['bsp']}"))
            t += wait
            bsp = s["bsp"]
        out.append((t, s["camera"]))
        shots.append(round(t + SHOT, 3))
        t += HOLD
    return out, shots, t


def render_map(host, variant, size, build, level, spots, home, out):
    import rt2_clips
    import rt2_stability
    lines, shots, end = spot_cues(spots, SWITCH_WAIT.get(host, 35.0))
    label = f"lt2-audit-spots-{level}-{variant}-{size}"
    cache = f"{home}/{REMOTE}/spots-cache"
    env = ["HALO_SKIP_CINEMATICS=1", "HALO_NETWORK_TEST_START=2", "HALO_HIDE_HUD=1", "HALO_SPARTAN_LINK_HINT=true",
           rt2_clips.MCC_IMPORT, f"HALO_NETWORK_TEST=campaign:levels\\{level}\\{level}",
           "HALO_NETWORK_TEST_CUES=" + "|".join(f"{t:g} {line}" for t, line in lines),
           "HALO_SCREENSHOT_AT=" + ",".join(f"{t:g}" for t in shots) + ",quit"]
    if variant == "classic":
        env += ["HALO_RAY_TRACED_LIGHTING=0"] + rt2_clips.true_classic_env()
    else:
        env += ["HALO_RAY_TRACED_LIGHTING=1", f"HALO_LT2_BAKE_CACHE={cache}", "HALO_LT2_BAKE_MS=60",
                "HALO_KERNEL_TIMES=1"]
    ssh(host, f"mkdir -p {cache}")
    who = rt2_clips.owner_playing(host)
    if who:
        raise SystemExit(f"lt2_audit: {host}'s owner is playing ({who}); not starting")
    result = subprocess.run([sys.executable, str(RIG), f"@{host}", "run", label, "--build", build, "--shared",
                             "--size", size, "--seconds", "1200", "--", *env], text=True, capture_output=True)
    dest = out / "spots" / host / f"{level}-{variant}-{size}"
    dest.mkdir(parents=True, exist_ok=True)
    (dest / "run.txt").write_text(result.stdout + result.stderr)
    subprocess.run(f"ssh -o BatchMode=yes {rt2_stability.ssh_target(host)} 'cd ~/goat-rig/runs/{label}/game && "
                   f"tar cf - halo.log shots' | tar xf - -C {dest}", shell=True, check=False)
    say(f"lt2_audit: spots {host} {level} {variant} {size}: exit {result.returncode}")


def render(args):
    out = Path(args.out).expanduser()
    spots = json.loads((out / "spots.json").read_text())
    by_map = {}
    for s in spots:
        by_map.setdefault(s["map"], []).append(s)
    for level in by_map:
        # (BSP 0, where a level starts, last: its bake as the load holds can wait on another switch, so it is switched
        # to from another)
        by_map[level].sort(key=lambda s: (s["bsp"] == 0, s["bsp"]))
    hosts = sorted({r[0] for r in RUNS})
    homes = {h: ssh(h, "echo $HOME").strip() for h in hosts}

    def host_runs(h):
        # (lt2 first at each size: its bakes into the cache the next runs read)
        for _, variant, size in [r for r in RUNS if r[0] == h]:
            for level, group in by_map.items():
                render_map(h, variant, size, args.build, level, group, homes[h], out)

    with ThreadPoolExecutor(len(hosts)) as pool:
        list(pool.map(host_runs, hosts))


def pass_times(log, cameras):
    """each camera's lt2 passes' milliseconds a frame: the kernel times' summaries (debug.kernel_times) logged while
    it was held (after its cue, the first summary after it left out: the switch's frames), each label's mean"""
    summary = re.compile(r"vulkan: kernel times: frames (\d+) to (\d+) \((\d+) timed\), timed ([\d.]+) ms a frame")
    kernel = re.compile(r"vulkan: kernel time: ([\d.]+) ms, ([\d.]+) a frame, (.+?)\s*$")
    camera = -1
    seen_since = 0
    per = [dict() for _ in cameras]
    totals = [[] for _ in cameras]
    current = None
    for line in log.splitlines():
        if "network test: cue" in line and "debug_camera_set" in line:
            camera += 1
            seen_since = 0
            continue
        m = summary.search(line)
        if m:
            seen_since += 1
            current = None
            if 0 <= camera < len(cameras) and seen_since >= 2:
                current = camera
                totals[camera].append(float(m.group(4)))
            continue
        m = kernel.search(line)
        if m and current is not None:
            label = m.group(3)
            per[current].setdefault(label, []).append(float(m.group(1)))
    out = []
    for k in range(len(cameras)):
        n = max(len(totals[k]), 1)
        passes = {label: sum(v) / n for label, v in per[k].items()}
        # (the bake's own work, a BSP's once (its passes, the glows' measure): not the view's cost, taken out of it)
        once = sum(ms for label, ms in passes.items() if "lt2_bake" in label or "glow_measure" in label)
        out.append({"frame_ms": sum(totals[k]) / n - once if totals[k] else None,
                    "passes": {label: ms for label, ms in passes.items()
                               if "lt2_bake" not in label and "glow_measure" not in label}})
    return out


def report(args):
    """the spots' pictures side by side (Classic | lt2, labelled) and the passes' cost table"""
    from PIL import Image, ImageDraw, ImageFont
    out = Path(args.out).expanduser()
    spots = json.loads((out / "spots.json").read_text())
    try:
        font = ImageFont.truetype("DejaVuSans.ttf", 26)
    except OSError:
        try:
            font = ImageFont.truetype("/System/Library/Fonts/Helvetica.ttc", 26)
        except OSError:
            font = None
    by_map = {}
    for s in spots:
        by_map.setdefault(s["map"], []).append(s)
    for level in by_map:
        by_map[level].sort(key=lambda s: (s["bsp"] == 0, s["bsp"]))
    rows = []
    pages = out / "spots" / "pictures"
    pages.mkdir(parents=True, exist_ok=True)
    for level, group in by_map.items():
        logs = {}
        for host, variant, size in RUNS:
            p = out / "spots" / host / f"{level}-{variant}-{size}" / "halo.log"
            logs[(host, variant, size)] = p.read_text(errors="replace") if p.exists() else ""
        timed = {key: pass_times(log, group) for key, log in logs.items() if key[1] == "lt2"}
        for k, s in enumerate(group):
            shots = {}
            for variant in ("classic", "lt2"):
                p = out / "spots" / "5900x" / f"{level}-{variant}-1920x1080" / "shots" / f"at{k}.png"
                shots[variant] = Image.open(p).convert("RGB") if p.exists() else None
            if shots["classic"] and shots["lt2"]:
                w, h = shots["classic"].size
                page = Image.new("RGB", (w * 2 + 8, h + 120), (17, 17, 17))
                page.paste(shots["classic"], (0, 120))
                page.paste(shots["lt2"], (w + 8, 120))
                d = ImageDraw.Draw(page)
                d.text((10, 6), f"{level} bsp {s['bsp']}: {s['kind']} {s['value']:.3f} at {s['place']} (triangle "
                       f"{s['triangle']}, cells' aspect {s['aspect']:.1f}, lightmap {s['page']:.4f})",
                       fill=(255, 255, 255), font=font)
                d.text((10, 44), s["camera"], fill=(240, 200, 60), font=font)
                d.text((10, 84), "Classic", fill=(120, 220, 255), font=font)
                d.text((w + 18, 84), "lt2 (master)", fill=(120, 220, 255), font=font)
                name = f"{level}-bsp{s['bsp']}-{k}-{s['kind'].replace(' ', '_')}.png"
                page.save(pages / name)
                s["picture"] = str(pages / name)
            for key, cams in timed.items():
                if k < len(cams):
                    rows.append({"map": level, "spot": k, "kind": s["kind"], "host": key[0], "size": key[2],
                                 "frame_ms": cams[k]["frame_ms"], **{f"pass:{lab}": ms for lab, ms in
                                                                     cams[k]["passes"].items()}})
    (out / "spots.json").write_text(json.dumps(spots, indent=1))
    if rows:
        keys = sorted({k for r in rows for k in r}, key=lambda k: (k.startswith("pass:"), k))
        with open(out / "pass_times.csv", "w", newline="") as f:
            w = csv.DictWriter(f, keys)
            w.writeheader()
            w.writerows(rows)
        # (each host and size: the passes' mean over the cameras, the largest three and their share of the frame)
        lines = ["| GPU | size | frame ms (mean) | the three most expensive lighting passes (ms, share of the frame) | "
                 "outlier views |",
                 "|---|---|---|---|---|"]
        for host in ("5900x", "omarchy"):
            for size in ("1920x1080", "3840x2160"):
                sel = [r for r in rows if r["host"] == host and r["size"] == size and r["frame_ms"]]
                if not sel:
                    continue
                frame = sum(r["frame_ms"] for r in sel) / len(sel)
                # (the lighting's passes: lt2's kernels, the world's AO and the ray-traced scene's work; the
                # game's own passes and the early commands apart)
                labels = {k for r in sel for k in r if k.startswith("pass:") and not
                          k[5:].startswith(("game", "early commands"))}
                mean = {k: sum(r.get(k, 0.0) for r in sel) / len(sel) for k in labels}
                top = sorted(mean.items(), key=lambda kv: -kv[1])[:3]
                frames = sorted(r["frame_ms"] for r in sel)
                median = frames[len(frames) // 2]
                outliers = [f"{r['map']} #{r['spot']} {r['frame_ms']:.1f} ms" for r in sel
                            if r["frame_ms"] > 1.5 * median]
                lines.append(f"| {host} | {size} | {frame:.2f} | " + "; ".join(
                    f"{k[5:]} {v:.2f} ({v / frame:.0%})" for k, v in top) + f" | {', '.join(outliers) or '-'} |")
        (out / "pass_times.md").write_text("\n".join(lines) + "\n")
        say("\n".join(lines))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command")
    p = sub.add_parser("run")
    p.add_argument("--build", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--hosts", default="5900x,omarchy")
    p.add_argument("--maps")
    p.add_argument("--order", help="maps' BSPs in an order of their own, \"a50:1,0;b30:1,0\"")
    p = sub.add_parser("measure")
    p.add_argument("--out", required=True)
    p = sub.add_parser("render")
    p.add_argument("--build", required=True)
    p.add_argument("--out", required=True)
    p = sub.add_parser("report")
    p.add_argument("--out", required=True)
    args = parser.parse_args()
    if args.command == "run":
        run(args)
    elif args.command == "measure":
        measure(args)
    elif args.command == "render":
        render(args)
    elif args.command == "report":
        report(args)
    else:
        parser.print_help()


if __name__ == "__main__":
    main()
