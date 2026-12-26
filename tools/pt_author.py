"""Record, replay and inspect offline PT material trials. See docs/material-authoring.md."""

import argparse
import hashlib
import json
import os
import re
import subprocess
import tempfile
import tomllib
from pathlib import Path

import numpy as np
import pt_finishes
import pt_stability
import rt2_clips

CAMERAS = Path(__file__).with_name("pt_cameras.json")
SETTINGS = {
    "SDL_VIDEO_DRIVER": "offscreen",
    "SDL_AUDIO_DRIVER": "dummy",
    "HALO_HIDDEN_WINDOW": "1",
    "HALO_VOLUME": "0",
    "HALO_NO_CLIPBOARD": "1",
    "HALO_NET_ONLINE": "false",
    "HALO_UPDATE_AUTO": "false",
    "HALO_NET_ALLOW_UPNP": "false",
    "HALO_NET_PUBLIC_LOBBY": "false",
    "HALO_NET_ADDRESS": "127.0.0.1",
    "HALO_DISPLAY_MODE": "windowed",
    "HALO_RESOLUTION_SCALING": "native",
    "HALO_FRAME_TIME": "0.0666666667",
    "HALO_RANDOM_SEED": "1",
    "HALO_DYNAMIC_RESOLUTION": "false",
    "HALO_TEMPORAL_AA": "off",
    "HALO_ANTI_ALIASING": "off",
    "HALO_FRAME_GENERATION": "off",
    "HALO_HDR": "off",
    "HALO_RT_AUTO_EXPOSURE": "0",
    "HALO_PT_RR": "0",
    "HALO_PT_SPP": "1",
    "HALO_PT_BOUNCES": "1",
    "HALO_LT2_VIEWS": "0",
    "HALO_RENDER_SCALE": "1",
    "HALO_LT2_SCALE": "1",
    "HALO_VSYNC": "false",
    "HALO_PT": "1",
    "HALO_RAY_TRACED_LIGHTING": "1",
    "HALO_LT2_MATERIALS_LOG": "1",
}


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def write(path, value):
    path.write_text(json.dumps(value, indent=2, allow_nan=False) + "\n")


def shader_hash(folder):
    if not folder:
        return None
    paths = sorted(folder.glob("*.spv"))
    if not paths:
        raise ValueError("no shader binaries")
    return hashlib.sha256(json.dumps([(p.name, digest(p)) for p in paths]).encode()).hexdigest()


def environment(root):
    return (
        {k: v for k, v in os.environ.items() if not k.startswith("HALO_")}
        | SETTINGS
        | {"XDG_CACHE_HOME": str(root / "cache"), "HALO_VULKAN_PIPELINE_CACHE": str(root / "pipeline.cache")}
    )


def record(args, root):
    cameras = json.loads(args.cameras.read_text())[args.map]
    game = args.bin / "halo"
    scenario = (
        "campaign:levels\\" + args.map + "\\" + args.map
        if re.fullmatch("[a-d][0-9]0", args.map)
        else "local:" + args.map
    )
    start = 10 if args.map == "a10" else 1
    if any((root / mode / "scene.hrpl").exists() for mode in ("classic", "pt")):
        raise ValueError("choose a fresh --out for a new recording")
    for mode in ("classic", "pt"):
        folder = root / mode
        folder.mkdir(parents=True, exist_ok=True)
        env = environment(root)
        if scenario.startswith("local:"):
            env["HALO_FRAME_TIME"] = "0.0333333333"
        if mode == "classic":
            env.update(dict(x.split("=", 1) for x in rt2_clips.true_classic_env()))
            env.update(HALO_PT="0", HALO_RAY_TRACED_LIGHTING="0")
        with tempfile.TemporaryDirectory(dir=root) as tmp:
            home = Path(tmp)
            (home / "maps").symlink_to(args.maps.resolve())
            (home / "saves").mkdir()
            env.update(
                HOME=tmp,
                HALO_DATA_ROOT=tmp,
                HALO_SAVE_ROOT=str(home / "saves"),
                HALO_CONFIG_FILE=str(home / "config.toml"),
                HALO_WINDOW_SIZE=args.size,
                HALO_RENDER_MARKS="1",
                HALO_RENDER_RECORD=str(folder / "scene.hrpl"),
                HALO_MAP_CACHE_MEGABYTES="730",
                HALO_NETWORK_TEST=scenario,
                HALO_NETWORK_TEST_START="3" if scenario.startswith("local:") else "1",
                HALO_SKIP_CINEMATICS="1",
                HALO_HIDE_HUD="1",
                HALO_SPARTAN_LINK_HINT="true",
                HALO_SCREENSHOT_DIR=str(folder),
                HALO_SCREENSHOT_AT=",".join(f"{start + 0.3 + i * 0.5:g}" for i in range(len(cameras))) + ",quit",
                HALO_NETWORK_TEST_CUES="|".join(
                    f'{start + i * 0.5:g} debug_camera_set "{" ".join(map(str, c))}"'
                    for i, c in enumerate(cameras)
                ),
            )
            with (folder / "log").open("w") as log:
                subprocess.run(
                    [game.resolve()], env=env, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=240
                )
        log = (folder / "log").read_text(errors="replace")
        if mode == "classic" and re.search(rt2_clips.NOT_CLASSIC_LOG, log):
            raise ValueError("classic settings were not applied")
        if mode == "pt" and "source-lit path tracing dispatched" not in log:
            raise ValueError("PT inactive")
        if log.count('debug_camera_set "') < len(cameras):
            raise ValueError("missing camera cues")
        write(
            folder / "record.json",
            {
                "game": digest(game),
                "stream": digest(folder / "scene.hrpl"),
                "map": digest(args.maps / (args.map + ".map")),
                "cameras": cameras,
                "settings": {k: v for k, v in env.items() if k.startswith("HALO_")},
            },
        )


def replay(args, root):
    folder = root / args.label
    folder.mkdir()
    stream = root / "pt/scene.hrpl"
    data = json.loads((root / "pt/record.json").read_text())
    classic = json.loads((root / "classic/record.json").read_text())
    if data["stream"] != digest(stream) or any(data[k] != classic[k] for k in ("map", "game", "cameras")):
        raise ValueError("recordings changed or mismatched")
    exe = (args.bin / "halo_replay").resolve()
    env = environment(root)
    env.update(
        HALO_PT_REFERENCE="1",
        HALO_PT_NATIVE_GBUF="0",
        HALO_PT_SPP=str(args.spp),
        HALO_PT_MATERIAL_MODE=str(args.mode),
    )
    shaders = shader_hash(args.shaders)
    finishes = pt_finishes.records()
    if args.mode and pt_finishes.OUT.read_text() != pt_finishes.compile_table(finishes):
        raise ValueError("stale embedded finishes, regenerate and rebuild or use --table")
    if args.mode == 1:
        for item in finishes.values():
            item["recess"] = item["roughness"]
    if args.table:
        trial = tomllib.loads(args.table.read_text())
        # Snapshot explicit entries so review never draws a newer recipe on an older trial.
        for key in list(finishes):
            values = trial.get(key, {})
            if "roughness" not in values or "reflectance" not in values:
                del finishes[key]
                continue
            r = values["roughness"]
            finishes[key].update(roughness=r, recess=values.get("pt_recess", r), f0=values["reflectance"])
        env["HALO_LT2_MATERIALS"] = str(args.table.resolve())
    if args.shaders:
        env["HALO_LT_SHADER_DIR"] = str(args.shaders.resolve())
    with (
        (folder / "log").open("w") as log,
        subprocess.Popen(
            [exe, stream, "--serve", "--verbose"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=log,
            text=True,
            env=env,
        ) as service,
    ):

        def request(**values):
            print(json.dumps(values), file=service.stdin, flush=True)
            resp = json.loads(service.stdout.readline())
            if not resp.get("ok"):
                raise RuntimeError(resp)
            return resp

        info = request(cmd="info")
        shots = info["target_reads"]
        if len(shots) != len(data["cameras"]):
            raise ValueError("unexpected target reads")
        indices = args.indices or list(range(len(shots)))
        if len(set(indices)) != len(indices) or not all(0 <= i < len(shots) for i in indices):
            raise ValueError("invalid camera indices")
        for i in indices:
            path = folder / str(i)
            path.mkdir(exist_ok=True)
            opts = {"n": shots[i], "warm": 3, "dir": str(path)}
            if args.guides:
                arrays = {}
                groups = ["lt2_material,lt2_normal,lt2_face,lt2_albedo"]
                if args.extra_guides:
                    groups.append("lt2_specular,lt2_emission")
                for group in groups:
                    res = request(
                        cmd="rt_view",
                        view="lt2_material",
                        accumulate=group,
                        hold=1,
                        last=1,
                        save=str(path),
                        **opts,
                    )
                    if len(res["accumulated"]) != len(group.split(",")):
                        raise ValueError("incomplete guide readback")
                    for v in res["accumulated"]:
                        raw = Path(v["f32"])
                        arrays[v["view"][4:]] = (
                            np.fromfile(raw, "<f4").reshape(v["height"], v["width"], 13)[:, :, :3].copy()
                        )
                        raw.unlink()
                np.savez_compressed(path / "guide.npz", **arrays)
            res = request(cmd="rt_frames", pt_mean=True, hold=args.plays, last=args.plays, **opts)
            if res.get("pt_mean_plays") != args.plays or res["pictures"][-1]["frame"] != shots[i]:
                raise ValueError("reference mean incomplete")
            Path(res["pictures"][-1]["png"]).replace(path / "pt.png")
            write(path / "result.json", res)
            print(args.map, args.label, i, shots[i], flush=True)
        service.stdin.close()
        if service.wait(timeout=60):
            raise RuntimeError("replay failed")
    logs = (folder / "log").read_text(errors="replace")
    if "source-lit path tracing dispatched" not in logs or "pictures from here on are wrong" in logs:
        raise ValueError("invalid PT replay")
    names = {
        int(k) + 1: v.lower().replace("\\", "/")
        for k, v in re.findall(r"lt2 materials: material (\d+) (?:is |\()([^)\n]+)", logs)
    }
    write(folder / "names.json", names)
    write(
        folder / "run.json",
        {
            "spp": args.spp,
            "plays": args.plays,
            "stream": data["stream"],
            "shots": shots,
            "indices": indices,
            "guides": args.guides,
            "exe": digest(exe),
            "shaders": shaders,
            "mode": args.mode,
            "finishes": finishes if args.mode or args.table else None,
            "table": digest(args.table) if args.table else None,
            "env": {k: v for k, v in env.items() if k.startswith("HALO_")},
        },
    )


def benchmark(args, root):
    """Unpaced playable runs. Keep the timestamped log for per-dispatch analysis."""
    folder = root / args.label
    folder.mkdir()
    stream = root / "pt/scene.hrpl"
    capture = json.loads((root / "baseline/run.json").read_text())
    stream_hash = digest(stream)
    if stream_hash != capture["stream"]:
        raise ValueError("benchmark stream changed")
    load_shots = capture["shots"]
    first, last = load_shots[0], load_shots[-1]
    shaders = shader_hash(args.shaders)
    exe = (args.bin / "halo_replay").resolve()
    runs = []
    for i, mode in enumerate((0, 1, 2, 2, 1, 0)):
        env = environment(root)
        env.update(
            HALO_PT_REFERENCE="0",
            HALO_PT_MATERIAL_MODE=str(mode),
            HALO_KERNEL_TIMES="1",
            HALO_PT_NATIVE_GBUF="1",
            HALO_PT_SPP="1",
        )
        if args.shaders:
            env["HALO_LT_SHADER_DIR"] = str(args.shaders.resolve())
        if args.held is not None:
            cmd = {
                "cmd": "hold",
                "n": load_shots[args.held],
                "frames": 900,
                "shots": list(range(877, 901)) if args.stability else [60, 300, 600, 900],
                "dir": str(folder / str(i)),
                "reset": True,
            }
            with (folder / f"{i}.log").open("w") as log:
                rep = subprocess.check_output(
                    [exe, stream, "--serve", "--verbose"],
                    env=env,
                    input=json.dumps(cmd) + "\n",
                    stderr=log,
                    text=True,
                    timeout=180,
                )
            response = json.loads(rep)
            if not response.get("ok") or len(response["shots"]) != len(cmd["shots"]):
                raise RuntimeError(rep[:200])
            logs = (folder / f"{i}.log").read_text(errors="replace")
            if "PT wavefront pipeline active" not in logs or "pictures from here on are wrong" in logs:
                raise ValueError("invalid held run")
            blocks = logs.split("kernel times: ")[1:]
            frames = []
            for block in blocks:
                header = re.match(r"frames (\d+) to (\d+) .*?timed ([\d.]+) ms a frame, span ([\d.]+) ms", block)
                if not header or int(header[1]) < cmd["n"] + 100:
                    continue
                times = {"timed": float(header[3]), "span": float(header[4])}
                for ms, name in re.findall(r"kernel time: ([\d.]+) ms, [\d.]+ a frame, ([^\n@]+)", block):
                    times[name] = times.get(name, 0) + float(ms)
                frames.append(times)
            if not frames:
                raise ValueError("no held kernel measurements")
            run = {"mode": mode, "samples": frames, "command": cmd}
            if args.stability:
                run["stability"] = pt_stability.measure(folder / str(i), None, 1)[1]
            runs.append(run)
            print(i, mode, len(frames), np.median([f["timed"] for f in frames]), flush=True)
            write(
                folder / "held.json", {"stream": stream_hash, "exe": digest(exe), "shaders": shaders, "runs": runs}
            )
            continue
        with (folder / f"{i}.log").open("w") as log:
            output = subprocess.check_output(
                [exe, stream, "--frames", f"{first}-{last}", "--loop", "2", "--unpaced", "--verbose"],
                env=env,
                stderr=log,
                text=True,
            )
        (folder / f"{i}.time").write_text(output)
        log = (folder / f"{i}.log").read_text(errors="replace")
        if "source-lit path tracing dispatched" not in log or "pictures from here on are wrong" in log:
            raise ValueError("PT did not run correctly")
        pairs = re.findall(r"^frame\s+(\d+)\s+.*?\bgpu\s+([\d.]+)", output, re.MULTILINE)
        if [int(n) for n, _ in pairs] != list(range(first, last + 1)) * 2:
            raise ValueError("unexpected frame order")
        ms = np.array([float(v) for _, v in pairs[last - first + 1 :]])
        if not np.all(ms > 0):
            raise ValueError("missing GPU timestamps")
        span = re.findall(r"kernel times: .*?span ([\d.]+) ms", log)
        runs.append(
            {
                "mode": mode,
                "median": float(np.median(ms)),
                "mean": float(ms.mean()),
                "sd": float(ms.std()),
                "p90": float(np.percentile(ms, 90)),
                "ms": ms.tolist(),
                "span": span,
            }
        )
        print(i, mode, runs[-1]["median"], flush=True)
        write(
            folder / "timing.json",
            {"stream": stream_hash, "exe": digest(exe), "shaders": shaders, "shots": load_shots, "runs": runs},
        )


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("action", choices=["record", "replay", "bench"])
    p.add_argument("map")
    p.add_argument("--bin", type=Path, required=True)
    p.add_argument("--maps", type=Path, default=Path("assets/maps"))
    p.add_argument("--out", type=Path, default=Path("build/materials"))
    p.add_argument("--size", default="960x540")
    p.add_argument("--cameras", type=Path, default=CAMERAS)
    p.add_argument("--label", default="baseline")
    p.add_argument("--held", type=int, help="benchmark a fixed camera index")
    p.add_argument("--stability", action="store_true", help="sample the final 24 frames of --held runs")
    p.add_argument("--indices", type=int, nargs="+")
    p.add_argument("--table", type=Path)
    p.add_argument("--shaders", type=Path)
    p.add_argument("--extra-guides", action="store_true", help="also dump specular and emission")
    p.add_argument("--guides", action="store_true")
    p.add_argument("--spp", type=int, default=8, choices=range(1, 17))
    p.add_argument("--plays", type=int, default=8)
    p.add_argument("--mode", type=int, choices=[0, 1, 2], default=0)
    args = p.parse_args()
    if not re.fullmatch(r"[a-zA-Z0-9_-]+", args.map) or not re.fullmatch(r"[a-zA-Z0-9_-]+", args.label):
        p.error("invalid map or trial name")
    args.guides |= args.extra_guides
    if args.stability and (args.action != "bench" or args.held is None):
        p.error("--stability needs bench --held")
    if args.plays < 1 or (args.table and args.mode):
        p.error("choose positive plays and use mode 0 with an external table")
    root = args.out.resolve() / args.map
    if args.action == "record":
        record(args, root)
    elif args.action == "bench":
        benchmark(args, root)
    else:
        replay(args, root)


if __name__ == "__main__":
    main()
