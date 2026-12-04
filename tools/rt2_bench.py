#!/usr/bin/env python3
"""The ray-traced lighting's workbench: a moment recorded once on a rig, then the light pass's shaders and settings
changed and its frames drawn again by the replay in seconds, with numbers, without the game.

    python3 tools/rt2_bench.py record --moment a50_shields --build local/my-branch [--at 46]
        plays tools/rt2_clips.py's moment on the rig (the menu setting, the MCC import, debug.frame_time) with
        HALO_RENDER_RECORD, until --at seconds on the scenario's clock (default the moment's end), the game's own
        pictures of every 20th frame kept beside it (HALO_RENDER_SHOTS), in ~/goat-rig/rt2-bench/<name>/
    python3 tools/rt2_bench.py verify --moment a50_shields --build local/my-branch
        the acceptance test: the replay's frames against the game's own pictures (lossless, pixel for pixel), every
        frame before played whole; the same frame by two replays (determinism); and how far a faster try strays
        (--converge: only so many frames before played whole, against the exact frame)
    python3 tools/rt2_bench.py run --moment a50_shields --build local/my-branch [--hold 60 | --count 30]
        [--checkpoint K | --exact | --warm N] [--set HALO_LT_SUN=0] [--settings FILE] [--region x,y,w,h] [--watch]
        [--repeat 2] [--out DIR]
        the workbench: the light pass's kernels compiled here from port/linux/vulkan/lt (only those whose source
        changed: tools/vulkan_lt_shaders.py's compiler), sent to the rig, and the moment's frames drawn by the
        build's replay with them (HALO_LT_SHADER_DIR) and the settings; each version's numbers and its last
        picture (lossless PNG) in --out. --watch: again on each saved change of the GLSL or of --settings (VAR=value
        lines: the light pass's HALO_LT_* settings), until Ctrl-C. --repeat 2: unchanged code twice, compared

    python3 tools/rt2_bench.py reference --moment a50_shields --build local/my-branch --region x,y,w,h [--plays 2000]
        lt2's ground truth on the held frame (REFERENCE_ENV: lt/lt2_reference.comp's path-traced sample a play,
        every light by its own ray, every bounce, no bake; accumulated), converged when the mean's error from 8
        batches is under 1%, against the real-time frame: error = bias (the held real-time mean less it) + motion (as
        recorded less held), and the held noise. (The old light pass's view, terms and triage went with it.)

What is drawn is the game's frame sequence as recorded: the camera, the objects and the lights moving as they did,
the light pass's histories (the denoiser's, the radiance cache's, the reservoirs') made by the same frames as in the
game. The light pass's state comes from an exact play kept at a checkpoint (below); --exact plays every frame from
the recording's start whole in a replay of its own (the game's frames bit for bit, about 32 s for a50_shields' 1360
frames on omarchy); --warm N plays only the N frames before whole (faster, but the histories start cold there;
verify --converge measures its error). --hold instead holds the moment's
frame (played exactly first) as though the world stood still while time goes on: the noise and the convergence.

Checkpoints (the default): one replay serves every try, across runs: on omarchy and the 5900X the replay is kept on
the rig for (recording, replay build) by the first run (tools/rt2_bench_keep.py: ended after 5 idle minutes, when a
run waits for the GPU, when the owner plays, when the replay is rebuilt), and later runs join it, so only the first
plays the recording through (view, reference, terms and triage join it too: kept_job); each
run says "warm: from the kept checkpoint" or "cold (why)". It plays the recording once, exactly, to --checkpoint
frames before the first measured frame and keeps the light pass's whole state there (rt_checkpoint: its images and
histories, the bounce's, the denoiser's, the pre-pass's occlusion's). Each try then reloads the kernels and settings
(rt_reload), plays the frames before the checkpoint without their GPU work, puts the state back, and plays the last
--checkpoint frames and the measured ones whole with the new code: a couple of seconds, not a full replay. With
unchanged code a try is the full replay bit for bit (verify checks it); with new code the frames before the
checkpoint were drawn by the code the run started with, so its effect needs --checkpoint frames to reach the
histories (verify --change measures how far a try strays by k). --exact: each try a fresh replay with every frame
whole (the old way, ~35 s); --warm N: a fresh replay, the N frames before whole and the histories cold. bosgame
keeps no replay between runs (each run's first try plays the recording through; --watch's later ones do not).
A classic recording (lighting off: no light pass to keep) is never checkpointed: each try a replay of its own,
every frame before whole (or --warm N as asked), the summary's "path: a classic recording ..." line says so.

The numbers are tools/rt2_stability.py's measures on the presented picture's sRGB decoded to linear light (Rec. 709
luminance): the mean, the colour's means, the temporal standard deviation of each pixel over the last --last plays
(p50, p99; relative to the pixel's mean where it is above 0.002) and each --region's mean and deviation. They are
computed by the replay (rt_frames), next to the pictures: no picture crosses the network but the last.

What a try reaches: the GLSL of port/linux/vulkan/lt and the HALO_LT_* settings; with --unit, how the light list
is built (port/linux/game/lt_lights_build.c, from the recording's LT_INPUTS). Not reached without recording again:
what feeds the list's inputs (lt_lights.c's gather, lt_emitters.c, world_rt.c's object lamps, dynamic_lights.c). The backend's C (xgpu_vulkan_lt*.c, the denoiser's and the bounce's C): push the branch to the rig's
mirror and run again on the same recording: every command first checks the commit its replay was built from (the
stamp goat-rig build leaves beside it) against the ref's in the mirror and, when they differ, builds the replay again
(goat-rig build <ref> linux_replay, about 30 s warm; the kept replay then ends and a new one starts), printing the
commit it runs. Recordings hold the game's art: they stay on the rig.

A shared recording is keyed by the build's whole game side less the areas known not to touch the render stream
(rt2_bench_hosts.NOT_RENDER_SIDE: the replay side, bots and AI, menus, audio, networking, saves, tools, docs), plus
the moment's staging. A change in a listed area keeps every recording valid; any other change, an unlisted new file
included, re-keys them (recorded again), so a stale recording never replays. Every recording a command uses, however
it is reached (--name, an alias, a link made by hand), is checked by the key stored with the folder it really is
(its manifest.json, its shared name, else its meta.json's commit) against the build's, and refused when they differ.
A replay always shows a Punchy recording Faithful (HALO_HDR_MODE_SHOWN=faithful: the classic answer key as the light
is under white). Only RT2_DIAGNOSE=<why> lets either through, for a deliberate check, said loudly in its output.

The size drawn: a play-test recording above 1080p (the players' 4K) has a 1080p sibling, <name>-r1080, the same
demo and span played by the game in a 1920x1080 window (tools/rt2_bench_remake.py's siblings), and the picture jobs
(run, verify, view) draw it by default: a quarter of a 4K replay's GPU time and memory, three at once on the 4090.
--full draws the recording itself, for final looks and clips (run --every is full by default). --region stays in
the recording's own pixels at either size. The sample jobs (reference, terms, triage) draw the recording itself (our
denoiser runs the light at a fraction of 4K already). Each command says its size first; the kept replay's key holds
the size, the default --out is build/rt2_bench/<size>, and an --out holding another size's pictures is refused. A
missing or stale sibling is refused with the command that makes it, never made silently.

--host bosgame: the same on the Windows VM's RTX 3090 (rt2_clips.py's bosgame hosts: the hops through omarchy, Git
Bash in the VM), the Windows build and its replay (windows_replay) cross-compiled on omarchy, the replay copied
into the VM, the recordings in the VM's ~/goat-rig/rt2-bench.

    python3 tools/rt2_bench.py copy --name playtest-b30-1814-grid2-rb72a04a-r1080 --from 5900x --to bosgame [--pair]
        a recording copied to another rig (bosgame: into the VM, through omarchy), every file's size and SHA-256,
        the header and the key checked on arrival, else refused and removed (tools/rt2_bench_copy.py). Any command
        whose host lacks its recording (--host bosgame, or the one --host auto chose) copies it the same way first,
        and says so; a copy is then checked like any recording (its key against the build's for the platform it
        was recorded on; the replay refuses a stream version it does not read)
"""

from __future__ import annotations

import argparse
import base64
import concurrent.futures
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

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import rt2_bench_cache  # noqa: E402
import rt2_bench_copy  # noqa: E402
import rt2_bench_hosts  # noqa: E402
import rt2_bench_remake  # noqa: E402
import rt2_clips  # noqa: E402
import rt2_scorecard  # noqa: E402
import vulkan_lt_shaders  # noqa: E402

REMOTE = "goat-rig/rt2-bench"  # (under the rig's $HOME)
SIZE = rt2_clips.SIZE
# (a moment recorded at 1080p instead: the close-up stills for the players)
SIZES = {"a50_gravlift": "1920x1080"}
SHOT_EVERY = 20
VERIFY = f"verify-{os.getpid()}"  # (verify's folder in the recording's: its own, as recordings are shared)
WINDOWS_BUILDS = "goat-rig/builds"  # (bosgame: the replays in the VM, under its home)
# run's default --checkpoint: the frames played whole with the new code before the measured ones. verify --change
# HALO_LT_DENOISE_CAP=16 (a50_shields, 5900X): 8.6% of pixels off at 20, 1.7% (at most 4 of 255) at 60, then about
# 0.8% (at most 3) from 100 on, the reservoirs' noise; warm 120's cold start strays 16% (at most 11)
CHECKPOINT_FRAMES = 60
# (#1530: a classic recording is the answer key, so every replay shows a Punchy recording Faithful, the light as it
# is under white; the ray-traced side's camera is untouched. Another value only with RT2_DIAGNOSE)
HDR_SHOWN = "HALO_HDR_MODE_SHOWN"
HDR_SHOWN_FAITHFUL = f"{HDR_SHOWN}=faithful"


def shown_env(env=()):
    """env with HALO_HDR_MODE_SHOWN=faithful, unless it gives the setting itself (main allows that only under
    RT2_DIAGNOSE)"""
    env = list(env)
    return env if any(e.startswith(HDR_SHOWN + "=") for e in env) else env + [HDR_SHOWN_FAITHFUL]


def say(*words):
    print(*words, file=sys.stderr, flush=True)


def ssh(host, script, check=True):
    if rt2_clips.windows(host):
        result = subprocess.run(rt2_clips.remote_argv(host, script), stdin=subprocess.DEVNULL, text=True,
                                capture_output=True)
    else:
        result = subprocess.run(["ssh", "-o", "BatchMode=yes", rt2_clips.rig_target(host), "bash", "-s"],
                                input=script, text=True, capture_output=True)
    if check and result.returncode:
        raise SystemExit(f"rt2_bench: {host}: {(result.stderr or result.stdout).strip()[-800:]}")
    return result.stdout


def owner_check(host):
    if host != "omarchy":
        who = rt2_clips.owner_playing(host)
        if who:
            raise SystemExit(f"rt2_bench: {host}'s owner is playing ({who}); not starting")


def name_of(args):
    return args.name or f"{args.moment}-{args.build.replace('/', '-')}"


# ---------- the size drawn (rt2_bench_remake.py's 1080p siblings): routine picture checks at 1920x1080, a quarter
# of a 4K replay's GPU time and memory (three at once fit the 4090); --full, and clips (run --every), at 4K

PICTURE_JOBS = ("run", "verify", "view")
OUT_BASE = ROOT / "build" / "rt2_bench"
_size_line = ""


def choose_size(args):
    """args.name pointed at what the job draws (rt2_bench_remake.sized), the size said once, and args.out made
    the size's own folder where none was given (build/rt2_bench/<size>)"""
    global _size_line
    picture = args.what in PICTURE_JOBS
    if picture and args.what == "run" and args.every and not args.full:
        args.full = True
        say("rt2_bench: run --every keeps a clip's frames: drawn full size (--full)")
    name, _size_line = rt2_bench_remake.sized(args.host, args.build, name_of(args), args.full, picture)
    if name != name_of(args):
        args.name = name
    say(f"rt2_bench: {_size_line}")
    if args.out is None:
        size = re.search(r"\d+x\d+", _size_line)
        args.out = str(OUT_BASE / (size.group(0) if size else "unsized"))


out_size = rt2_bench_remake.out_size
regions_scaled = rt2_bench_remake.regions_scaled


def replay_path(host, ref):
    """the build's replay under the rig's home"""
    if rt2_clips.windows(host):
        return f"{WINDOWS_BUILDS}/{rt2_scorecard.build_folder(ref)}.win/halo_replay.exe"
    return rt2_scorecard.replay_path(ref)


def build(host, ref, game=True):
    """the replay built warm on the rig (and the game, for a recording: goat-rig build's default targets)"""
    if rt2_clips.windows(host):
        return build_windows(host, ref, game)
    for extra in ([[]] if game else []) + [["linux_replay"]]:
        # (master on a rig is the --release build the play-tests' recordings are made by: kept so, not reconfigured)
        # (RT2_RELEASE=1: another ref built so too, a recording set made by a pinned commit of master)
        release = ["--release"] if ref in ("master", "origin/master") or os.environ.get("RT2_RELEASE") == "1" else []
        result = subprocess.run([sys.executable, str(rt2_clips.RIG), f"@{host}", "build", ref, *release, *extra],
                                capture_output=True, text=True)
        if result.returncode:
            raise SystemExit(f"rt2_bench: building {ref} failed:\n{(result.stdout + result.stderr)[-2000:]}")


def build_windows(host, ref, game):
    """the Windows build cross-compiled on omarchy (goat-rig @bosgame build: the game, which goat-rig @bosgame run
    puts in the VM, and windows_replay), the replay and SDL3.dll copied into the VM's goat-rig/builds/<name>.win
    when they differ from those there"""
    targets = (["windows"] if game else []) + ["windows_replay"]
    result = subprocess.run([sys.executable, str(rt2_clips.RIG), f"@{host}", "build", ref, *targets],
                            capture_output=True, text=True)
    if result.returncode:
        raise SystemExit(f"rt2_bench: building {ref} failed:\n{(result.stdout + result.stderr)[-2000:]}")
    built = f"goat-rig/builds/{rt2_scorecard.build_folder(ref)}.win/build/windows"
    # (its commit's stamp too: the probe reads it; and the DLSS add-on every goat-rig Windows build has: a recording
    # made with Ray Reconstruction is drawn with it, the replay refusing ours)
    files = "halo_replay.exe SDL3.dll halo_replay.exe.built-from openh1_dlss.dll nvngx_dlss.dll nvngx_dlssd.dll"
    builder = ["ssh", "-o", "BatchMode=yes", rt2_clips.rig_target(rt2_clips.WINDOWS_BUILDER)]
    there = os.path.dirname(replay_path(host, ref))
    digest = subprocess.run(builder + [f"cd ~/{built} && sha256sum {files} | cut -c1-64"], capture_output=True,
                            text=True, check=True).stdout
    if ssh(host, f"cd ~/{there} 2>/dev/null && sha256sum {files} | cut -c1-64 || true") == digest:
        return
    source = subprocess.Popen(builder + [f"tar -C ~/{built} -cf - {files}"], stdout=subprocess.PIPE)
    sink = subprocess.run(rt2_clips.remote_argv(host, f"set -e; mkdir -p ~/{there}; tar -xf - -C ~/{there}"),
                          stdin=source.stdout, capture_output=True, text=True)
    source.stdout.close()
    if source.wait() or sink.returncode:
        raise SystemExit(f"rt2_bench: copying the replay into the VM failed: {sink.stderr.strip()[-400:]}")


# ---------- record

def record(args):
    level, start, end, _, _, what = rt2_clips.MOMENTS[args.moment]
    at = args.at if args.at is not None else end
    folder = f"{REMOTE}/{name_of(args)}"
    home = service_home(args.host)
    on_windows = rt2_clips.windows(args.host)
    owner_check(args.host)
    build(args.host, args.build)
    say(f"rt2_bench: {args.build} built on {args.host}; recording {args.moment} to {at:g} s ({what})")
    ssh(args.host, (rt2_clips.windows_unlink(f"{folder}/data") + "; " if on_windows else "") +
        f"rm -rf ~/{folder} && mkdir -p ~/{folder}/game")
    if on_windows:
        # (the game's own data folder in the VM, the maps and the MCC import linked: goat-rig run's @link there)
        rt2_clips.windows_data_folder(args.host, f"{folder}/data")
        env = rt2_clips.windows_settings(args.moment, f"{home}/{folder}/data")
        # (--setting-off: the classic look, the menu setting's switch alone changed)
        if args.setting_off:
            env = ["HALO_RAY_TRACED_LIGHTING=0" if e.startswith("HALO_RAY_TRACED_LIGHTING=") else e for e in env]
    else:
        env = rt2_clips.settings(args.moment, not args.setting_off)
    env = [e for e in env if not e.startswith(("HALO_SCREENSHOT_", "HALO_TRACE"))]
    env += [f"HALO_RENDER_RECORD={home}/{folder}/moment.hrpl", "HALO_RENDER_MARKS=1",
            f"HALO_RENDER_SHOTS={home}/{folder}/game", f"HALO_RENDER_SHOT_FRAMES=0-1000000/{SHOT_EVERY}",
            # (rt2_clips' fixed frame time, without its video: 1/60 s of game time a frame)
            f"HALO_FRAME_TIME={1 / rt2_clips.FPS:.10f}",
            "HALO_TRACE=bench.trace", f"HALO_TRACE_SECONDS={at + 0.1:g}"]
    # (--set: the game's own settings for the recording, a measuring log's)
    env += args.set
    label = f"bench-{name_of(args)}"[:80]
    started = time.monotonic()
    # (bosgame's run: one game in the VM through winvm, muted and on loopback, under bosgame's lock; its window
    # 1280x720, the run's own size there)
    options = ["--seconds", str(args.seconds)] if on_windows else ["--shared", "--size", SIZES.get(args.moment, SIZE), "--seconds",
                                                                   str(args.seconds)]
    result = subprocess.run([sys.executable, str(rt2_clips.RIG), f"@{args.host}", "run", label, "--build",
                             args.build, *options, "--", *env], capture_output=True, text=True)
    tail = (result.stdout + result.stderr).strip().splitlines()
    if on_windows:
        keep_windows_logs(args.host, label, folder)
    else:
        ssh(args.host, f"cp ~/goat-rig/runs/{label}/game/halo.log ~/{folder}/game.log 2>/dev/null; "
            f"cp ~/goat-rig/runs/{label}/summary.txt ~/{folder}/ 2>/dev/null; rm -rf ~/goat-rig/runs/{label}",
            check=False)
    if result.returncode:
        # (goat-rig run's FAIL lines quoted first: a render stream's error, which fails the run though the game
        # exited 0; the shared recording's part folder is then removed, rt2_bench_hosts.record)
        failures = [line.strip() for line in tail if line.strip().startswith("FAIL ")]
        raise SystemExit("rt2_bench: the recording's run failed:\n" + "\n".join(failures + tail[-12:]))
    tree = rt2_scorecard.build_folder(args.build) + (".win" if on_windows else "")
    sha = ssh(rt2_clips.WINDOWS_BUILDER if on_windows else args.host,
              f"git -C ~/goat-rig/builds/{tree} rev-parse --short HEAD")
    shots = sorted(int(m) for m in re.findall(r"frame_(\d+)\.png",
                                              ssh(args.host, f"ls ~/{folder}/game")))
    meta = {"moment": args.moment, "build": args.build, "sha": sha.strip(), "at": at, "size": SIZES.get(args.moment, SIZE),
            "lighting": "classic" if args.setting_off else "ray traced",
            # (the source, for a remake when a newer replay refuses it: tools/rt2_bench_remake.py)
            "setting_off": bool(args.setting_off), "set": list(args.set), "at_given": args.at,
            "shots": shots, "shot_every": SHOT_EVERY, "recorded": time.strftime("%Y-%m-%d %H:%M")}
    if args.setting_off and not on_windows:
        # (rt2_clips.settings' classic side is true classic: checked in the game's log, not assumed)
        enhanced = ssh(args.host, f"grep -m3 -E {shlex.quote(rt2_clips.NOT_CLASSIC_LOG)} ~/{folder}/game.log || true",
                       check=False).strip()
        if enhanced:
            raise SystemExit(f"rt2_bench: the classic recording was not true classic ({args.host}:~/{folder}): "
                             f"{enhanced}")
        meta["config_profile"] = rt2_clips.TRUE_CLASSIC_PROFILE
        meta["classic_settings"] = rt2_clips.true_classic_env()
    service = open_service(args.host, args.build, folder)
    try:
        meta["frames"] = service.ask({"cmd": "info"})["frames"]
    finally:
        service.close()
    # (the moment's frame: the last game picture a few frames before the recording's end)
    usable = [n for n in shots if n < meta["frames"] - 2]
    meta["frame"] = usable[-1] if usable else meta["frames"] - 3
    ssh(args.host, f"cat > ~/{folder}/meta.json <<'EOF'\n{json.dumps(meta, indent=1)}\nEOF\n"
        f"du -sh ~/{folder} | cut -f1")
    say(f"rt2_bench: recorded {meta['frames']} frames in {time.monotonic() - started:.0f} s, the moment's frame "
        f"{meta['frame']}, {len(shots)} game pictures: {args.host}:~/{folder}")
    return 0


def keep_windows_logs(host, label, folder):
    """bosgame's run kept on omarchy (goat-rig @bosgame run's ~/goat-rig/runs/<label>/bosgame): its game log and
    summary copied beside the recording in the VM, the run's folder there removed"""
    builder = ["ssh", "-o", "BatchMode=yes", rt2_clips.rig_target(rt2_clips.WINDOWS_BUILDER)]
    run = f"goat-rig/runs/{label}"
    source = subprocess.Popen(builder + [f"cd ~/{run}/bosgame 2>/dev/null && tar -cf - halo.log summary.txt "
                                         "2>/dev/null; true"], stdout=subprocess.PIPE)
    subprocess.run(rt2_clips.remote_argv(host, f"cd ~/{folder} && tar -xf - 2>/dev/null; "
                                               "[ -e halo.log ] && mv halo.log game.log; true"),
                   stdin=source.stdout, capture_output=True)
    source.stdout.close()
    source.wait()
    subprocess.run(builder + [f"rm -rf ~/{run}"], capture_output=True)


def meta_of(host, folder):
    text = ssh(host, f"cat ~/{folder}/meta.json", check=False)
    if not text.strip():
        raise SystemExit(f"rt2_bench: no recording at {host}:~/{folder} (rt2_bench.py record first)")
    return json.loads(text)


class WindowsService(rt2_scorecard.Service):
    """the replay's service in bosgame's VM (halo_replay.exe --serve, through the hops), under bosgame's locks held
    shared on its host (a game run there waits for it); refused while a game runs in the VM"""

    def __init__(self, host, replay, recording, env):
        command = " ".join(["exec", "env", *[shlex.quote(e) for e in env], shlex.quote(replay),
                            shlex.quote(recording), "--serve"])
        script = (f"cd ~\nif [ -n \"$({rt2_clips.WINDOWS_GAME_RUNNING})\" ]; then "
                  "echo 'a game is running in the VM' >&2; exit 3; fi\n" + command + "\n")
        self.host = host
        self.errors = tempfile.TemporaryFile()
        self.process = subprocess.Popen(rt2_clips.remote_argv(host, script, rt2_clips.WINDOWS_LOCKS),
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.errors, text=True,
                                        bufsize=1)


# ---------- the denoiser: a recording made with DLSS Ray Reconstruction is replayed with it, never with ours

DENOISER_ENV = rt2_bench_hosts.DENOISER_ENV
_recorded = {}
_said = set()
_denoisers = {}  # ((host, folder): the denoiser its replay said, for each job's summary)


def recorded_denoiser(host, folder):
    """the denoiser the recording's game drew with: "rr" where its game.log says Ray Reconstruction denoised it,
    else None (ours, or classic: any replay draws it)"""
    if (host, folder) not in _recorded and classic_recording(host, folder):
        # (a classic recording draws no light pass and no denoiser, whatever its game.log says of RR)
        _recorded[(host, folder)] = None
    if (host, folder) not in _recorded:
        said = ssh(host, f"grep -qF {shlex.quote(rt2_bench_hosts.RR_SAID)} ~/{folder}/game.log 2>/dev/null && "
                         "echo rr || true", check=False).strip()
        _recorded[(host, folder)] = "rr" if said == "rr" else None
    return _recorded[(host, folder)]


# the command run (main sets it): what it measures decides its denoiser (rt2_bench_hosts.JOB_MEASURES)
_what = "run"


def denoiser_env(host, folder):
    """the replay's own settings for the recording: on one made with Ray Reconstruction, HALO_REPLAY_DENOISER=rr for
    a command that judges the denoised picture, HALO_VULKAN_NO_DLSS=1 and HALO_REPLAY_DENOISER=ours for one that
    measures the sample; on a classic one HALO_REPLAY_DENOISER=any (no light pass, whatever its game.log says)"""
    if classic_recording(host, folder):
        return [rt2_bench_hosts.ANY]
    return rt2_bench_hosts.job_denoiser(_what, recorded_denoiser(host, folder))[1]


def denoiser_checked(service, host, folder):
    """the service, refused (closed, the reason raised) where its denoiser is not the recording's; the denoiser
    said once a recording"""
    try:
        info = service.ask({"cmd": "info"})
    except (OSError, ValueError, SystemExit) as error:
        info = {"error": str(error)}
    wanted = rt2_bench_hosts.job_denoiser(_what, recorded_denoiser(host, folder))[0]
    why = rt2_bench_hosts.job_denoiser_refusal(wanted, info)
    if why:
        service.close()
        raise SystemExit(f"rt2_bench: REFUSED: {why}. Every goat-rig build on an NVIDIA rig has the DLSS add-on "
                         "since this check: build the replay again (goat-rig build REF linux_replay)")
    said = ("none (classic)" if classic_recording(host, folder) else
            rt2_bench_hosts.OURS_BY_DESIGN if wanted == "ours" else
            info.get("denoiser", "unknown (a replay that does not say it)"))
    _denoisers[(host, folder)] = said
    if (host, folder) not in _said:
        _said.add((host, folder))
        say(f"rt2_bench: denoiser: {said}" + (" (the recording's)" if wanted == "rr" else
                                               "; the recording's was Ray Reconstruction" if wanted == "ours" else ""))
    return service


def open_service(host, ref, folder, env=()):
    owner_check(host)
    env = shown_env(list(env) + denoiser_env(host, folder))
    if rt2_clips.windows(host):
        service = WindowsService(host, replay_path(host, ref), f"{folder}/moment.hrpl", list(env))
    else:
        service = rt2_scorecard.Service(host, rt2_scorecard.replay_path(ref), f"{folder}/moment.hrpl", list(env),
                                        "shared")
    return denoiser_checked(service, host, folder)


class KeptService(rt2_scorecard.Service):
    """run's replay on a Linux rig: the one kept for (rig, recording, replay build) (tools/rt2_bench_keep.py, sent
    inline), started detached if there is none; its checkpoint outlives this run. status: what it holds"""

    def __init__(self, host, ref, replay, recording, env=()):
        # (the HDR view is read once, at the replay's start: so it is in the kept replay's own environment, and in
        # its key, rt2_bench_keep.connect's: a replay kept with another view is never joined)
        shown = [e for e in shown_env(env) if e.startswith((HDR_SHOWN + "=", DENOISER_ENV + "=",
                                                             rt2_bench_hosts.NO_DLSS))]
        replay_script = rt2_scorecard.remote_script(
            " ".join(["env", *[shlex.quote(e) for e in shown], shlex.quote(replay), shlex.quote(recording),
                      "--serve"]), "kept", replay)
        # (the program and the replay's script as base64: nothing in them quoted through the rig's login shell)
        packed = [base64.b64encode(t.encode()).decode() for t in (KEEP_SOURCE.read_text(), replay_script)]
        command = " ".join(["exec python3 -c", shlex.quote(KEEP_BOOT), packed[0], "connect", shlex.quote(recording),
                            shlex.quote(replay), shlex.quote(ref), packed[1]])
        self.host = host
        self.errors = tempfile.TemporaryFile()
        self.process = subprocess.Popen(rt2_scorecard.ssh(host, command), stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=self.errors, text=True, bufsize=1)
        line = self.process.stdout.readline()
        self.status = json.loads(line) if line.strip() else {"keep": "error", "why": self.tail()}

    def tail(self):
        self.errors.seek(0)
        return " / ".join(self.errors.read().decode(errors="replace").strip().splitlines()[-3:]) or "no reply"


KEEP_SOURCE = ROOT / "tools" / "rt2_bench_keep.py"
KEEP_BOOT = "import base64, sys; exec(base64.b64decode(sys.argv.pop(1)))"


def open_kept(host, ref, folder, env=()):
    """run's replay: the kept one (Linux rigs), else one of this run's own; (service, its status). env: only its
    HALO_HDR_MODE_SHOWN is the replay's own (the rest goes with each try)"""
    owner_check(host)
    shown = [e for e in env if e.startswith(HDR_SHOWN + "=")]
    if rt2_clips.windows(host):
        return open_service(host, ref, folder, shown), {"keep": "cold", "why": f"{host} keeps no replay between "
                                                        "runs", "state": {}}
    service = KeptService(host, ref, rt2_scorecard.replay_path(ref), f"{folder}/moment.hrpl",
                          shown + denoiser_env(host, folder))
    if service.status.get("keep") not in ("warm", "cold"):
        why = service.status.get("why")
        service.close()
        return open_service(host, ref, folder, shown), {"keep": "cold", "why": f"no kept replay ({why})",
                                                        "state": {}}
    return denoiser_checked(service, host, folder), service.status


# a classic recording (ray-traced lighting off: record --setting-off, demo_to_recording's classic side) has no light
# pass, so nothing to keep a checkpoint of (the replay's rt_checkpoint refuses: "no light pass"): its frames are drawn
# in a replay of their own, every frame before played whole (exact) or --warm N as asked, and every command says so
NO_LIGHT_PASS = "no light pass"
_classic = {}


def classic_meta(meta):
    """whether a recording's meta.json says it was made with ray-traced lighting off"""
    return (meta or {}).get("lighting") == "classic" or (meta or {}).get("setting_off") is True


def classic_recording(host, folder):
    """classic_meta of the folder's meta.json (none, or unreadable: not known as classic; the kept replay's
    checkpoint then says so, kept_job)"""
    if (host, folder) not in _classic:
        try:
            meta = json.loads(ssh(host, f"cat ~/{folder}/meta.json 2>/dev/null", check=False) or "{}")
        except ValueError:
            meta = {}
        _classic[(host, folder)] = classic_meta(meta)
    return _classic[(host, folder)]


def denoiser_said(host, folders):
    """the denoisers the jobs' replays said, for a summary line"""
    named = [_denoisers[(host, f)] for f in folders if (host, f) in _denoisers]
    return "denoiser " + (" / ".join(dict.fromkeys(named)) if named else "not asked (every result cached)")


# ---------- the jobs' replays: the recording's kept replay, its checkpoint, a request each (view, reference, terms,
# triage); a replay of the job's own only on bosgame (no replay kept there) or for a classic recording

def kept_wanted(host, request):
    """a job's frames from the kept replay's checkpoint: never now. The replay's rt_checkpoint kept the old light
    pass's state (its histories, its denoiser's); the ray-traced lighting is lt2, whose state (its bake, its
    exposure) the replay keeps none of, so every job plays its frames from the recording's start"""
    return False


def kept_request(request):
    """the request as the kept replay is asked it (and as the cache keys it): from the checkpoint, not the start"""
    request = {k: v for k, v in request.items() if k != "warm"}
    request["checkpoint"] = True
    return request


# a checkpoint kept up to this many frames before a job's own is used as it is (the frames after it played whole:
# with unchanged code the full play's bit for bit), so run (--count 30: its checkpoint 29 frames earlier) and the
# jobs share one
CHECKPOINT_SLACK = 240
_kept_said = {}


def kept_job(host, ref, folder, env, request):
    """a job's reply from the kept replay of (recording, replay build) on the rig: started (cold, then kept) where
    there is none, its checkpoint kept CHECKPOINT_FRAMES before the job's frame unless the one it holds will do, the
    job's settings given by rt_reload (the previous run's taken back), its frames played from the checkpoint;
    (reply, how). Never asked for a recording marked classic (job_reply draws it in a replay of its own). Refused
    loudly, never drawn cold instead, where no replay can be kept or the kept one fails: a replay
    of the job's own would take as much of the GPU again (three at once ran the 4090 out of memory); a kept replay
    whose backend failed is ended (its pictures wrong from then on)"""
    env = [e for e in env if not e.startswith((DENOISER_ENV + "=", rt2_bench_hosts.NO_DLSS))]
    at = request["n"] - CHECKPOINT_FRAMES - 1
    owner_check(host)
    shown = [e for e in env if e.startswith(HDR_SHOWN + "=")]
    service = KeptService(host, ref, rt2_scorecard.replay_path(ref), f"{folder}/moment.hrpl",
                          shown + denoiser_env(host, folder))
    keep = service.status
    if keep.get("keep") not in ("warm", "cold"):
        service.close()
        raise SystemExit(f"rt2_bench: REFUSED: no kept replay of {folder} ({keep.get('why')}); not drawn in a "
                         "replay of its own (as much of the GPU again)")
    denoiser_checked(service, host, folder)
    started = time.monotonic()

    def failed(error, what):
        try:
            service.ask({"cmd": "keep_end", "why": f"{what} failed: {error}"})
        except (RuntimeError, OSError, ValueError):
            pass
        raise SystemExit(f"rt2_bench: REFUSED: the kept replay's {what} failed ({error}); the kept replay is ended "
                         f"(its pictures wrong from then on). Its log: ~/goat-rig/rt2-bench/keep/ on {host}")

    try:
        state = keep.get("state") or {}
        applied = dict(state.get("applied") or {})
        kept_at = state.get("checkpoint")
        if kept_at is not None and at - CHECKPOINT_SLACK <= kept_at <= at:
            how = f"kept replay, warm (its checkpoint at frame {kept_at})"
        else:
            why = keep.get("why") or (f"its checkpoint at frame {kept_at}, this job's at {at}" if kept_at is not None
                                      else "it holds no checkpoint")
            try:
                if applied:
                    # (the checkpoint kept with the build's own kernels and settings, as a fresh replay's)
                    service.ask({"cmd": "rt_reload", "env": " ".join(f"-{k}" for k in applied), "dir": ""})
                    applied = {}
                service.ask({"cmd": "rt_checkpoint", "n": at})
            except RuntimeError as error:
                if NO_LIGHT_PASS in str(error):
                    # (a recording marked classic never comes here (job_reply): a ray-traced one with no light
                    # pass is broken, refused)
                    failed(f"{error}; {folder} is a ray-traced recording (its meta.json does not say classic): "
                           "the recording or the replay is broken", "checkpoint")
                failed(error, "checkpoint")
            how = f"kept replay, cold ({why}): its checkpoint kept at frame {at} in {time.monotonic() - started:.0f} s"
        given = dict(e.partition("=")[::2] for e in env if not e.startswith(HDR_SHOWN + "="))
        words = [f"{k}={v}" for k, v in given.items()] + [f"-{k}" for k in applied if k not in given]
        try:
            if words:
                service.ask({"cmd": "rt_reload", "env": " ".join(words), "dir": given.get("HALO_LT_SHADER_DIR", "")})
            reply = service.ask(kept_request(request))
            if "HALO_LT_UNIT" in given:
                reply["lt_unit"] = service.ask({"cmd": "info"}).get("lt_unit")
        except RuntimeError as error:
            failed(error, request.get("cmd", "request"))
    finally:
        service.close()
    if _kept_said.get((host, folder)) != how.split(" (")[0]:
        _kept_said[(host, folder)] = how.split(" (")[0]
        say(f"rt2_bench: {how}")
    return reply, how


def job_reply(host, ref, folder, env, request):
    """a job's reply: from the kept replay (kept_job) where kept_wanted, else a replay of its own (bosgame, an
    explicit --warm, a classic recording: no light pass to keep); (reply, kept)"""
    if kept_wanted(host, request) and not classic_recording(host, folder):
        return kept_job(host, ref, folder, env, request)[0], True
    service = open_service(host, ref, folder, env)
    try:
        return service.ask(request), False
    finally:
        service.close()


# ---------- verify

def draw_once(host, ref, folder, request, env=(), out=None):
    """one try in a replay of its own (a fresh process: the backend as at the stream's start, so the frames are
    the game's; within one process a play from the start again still differs, see the module's doc): the reply"""
    service = open_service(host, ref, folder, env)
    try:
        if "rt_frames" not in service.ask({"cmd": "info"}).get("capabilities", []):
            raise SystemExit("rt2_bench: this replay has no rt_frames (build it from a branch with the workbench)")
        if out:
            ssh(host, f"mkdir -p ~/{out}")
            request = {**request, "dir": f"{service_home(host)}/{out}"}
        reply = service.ask(request)
        if any(e.startswith("HALO_LT_UNIT=") for e in env):
            reply["lt_unit"] = service.ask({"cmd": "info"}).get("lt_unit")
        return reply
    finally:
        service.close()


def compare(host, replay, first, second):
    """halo_replay --compare of two folders of frame_<n>.png on the rig: (all identical, its lines)"""
    lines = ssh(host, f"~/{replay} --compare ~/{first} ~/{second} || true").strip().splitlines()
    last = lines[-1] if lines else "?"
    return last.endswith(" 0 differ") and not last.startswith("0 "), lines


def verify(args):
    folder = f"{REMOTE}/{name_of(args)}"
    meta = meta_of(args.host, folder)
    replay = replay_path(args.host, args.build)
    if args.build != meta["build"]:
        say(f"rt2_bench: note: recorded by {meta['build']}, replayed by {args.build}: only the same build is "
            "expected to match")
    frames = [n for n in meta["shots"] if n <= meta["frame"]][-args.pictures:]
    ssh(args.host, f"rm -rf ~/{folder}/{VERIFY}")

    def drawn(tag, n, warm):
        out = f"{folder}/{VERIFY}/{tag}"
        started = time.monotonic()
        reply = draw_once(args.host, args.build, folder, {"cmd": "rt_frames", "n": n, "count": 1, "warm": warm,
                                                           "last": 1}, env=args.set, out=f"{out}/raw")
        if unit_line(reply):
            say("    " + unit_line(reply))
        ssh(args.host, f"mv {shlex.quote(reply['pictures'][-1]['png'])} ~/{out}/frame_{n:05d}.png")
        return reply, time.monotonic() - started

    ok = True
    # 1. fidelity: each game picture against the replay's frame, every frame before it played whole
    exact = None
    for n in frames:
        exact, seconds = drawn("exact", n, -1)
        say(f"rt2_bench: frame {n} drawn exactly in {seconds:.1f} s (a replay of its own, every frame before whole)")
    same, lines = compare(args.host, replay, f"{folder}/{VERIFY}/exact", f"{folder}/game")
    say("rt2_bench: FIDELITY (the replay's frames against the game's own pictures): " + lines[-1])
    for line in lines[:-1]:
        say("    " + line)
    ok &= same
    # 2. determinism: the moment's frame drawn again by another replay
    last = frames[-1]
    drawn("again", last, -1)
    ssh(args.host, f"mkdir -p ~/{folder}/{VERIFY}/exact1 && cp ~/{folder}/{VERIFY}/exact/frame_{last:05d}.png "
        f"~/{folder}/{VERIFY}/exact1/")
    same, lines = compare(args.host, replay, f"{folder}/{VERIFY}/again", f"{folder}/{VERIFY}/exact1")
    say("rt2_bench: DETERMINISM (the same frame by two replays): " + lines[-1] +
        f"; the exact frame's mean {exact['stats']['mean']:.6f}")
    ok &= same
    # 3. the fast tries' error: only the warm frames before the moment played whole, against the exact frame
    for warm in [int(w) for w in args.converge.split(",") if w]:
        reply, seconds = drawn(f"warm{warm}", last, warm)
        same, lines = compare(args.host, replay, f"{folder}/{VERIFY}/warm{warm}", f"{folder}/{VERIFY}/exact1")
        say(f"rt2_bench: warm {warm} ({seconds:.1f} s): {lines[0] if lines else '?'}; mean "
            f"{reply['stats']['mean']:.6f}")
    # 6. the light-list unit (--unit): every list it built the recorded one, and a second play from the start in the
    # same replay too (none of the first play's inputs reaching the second's lists)
    if args.unit:
        service = open_service(args.host, args.build, folder, args.set)
        try:
            for _ in range(2):
                service.ask({"cmd": "rt_frames", "n": last, "count": 1, "warm": -1, "last": 1})
            info = service.ask({"cmd": "info"}).get("lt_unit") or {}
        finally:
            service.close()
        same = bool(info.get("loaded")) and info.get("rebuilt", 0) > 0 and not info.get("differ")
        say(f"rt2_bench: UNIT (two plays from the start in one replay): {unit_line({'lt_unit': info})}")
        ok &= same
    say("rt2_bench: VERIFY " + ("PASS: the replay draws the game's frames, the same every time" if ok else "FAIL"))
    return 0 if ok else 1


def frames_named(host, folder):
    """rt_<n>_<k>.png in a rig folder renamed frame_<n+k-1>.png (halo_replay --compare's names)"""
    moves = []
    for name in ssh(host, f"ls ~/{folder}").split():
        match = re.match(r"rt_(\d+)_(\d+)\.png$", name)
        if match:
            moves.append(f"mv {name} frame_{int(match.group(1)) + int(match.group(2)) - 1:05d}.png")
    if moves:
        ssh(host, f"cd ~/{folder} && " + " && ".join(moves))


_homes = {}


def service_home(host):
    if host not in _homes:
        # (in the Windows VM the home as the replay takes paths: C:/Users/<name>)
        _homes[host] = ssh(host, "cygpath -m ~" if rt2_clips.windows(host) else "echo $HOME").strip()
    return _homes[host]


# ---------- run: the workbench's loop

INCLUDE = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.M)


def sources_of(source, seen=None):
    """a kernel's GLSL file and those it includes, under port/linux/vulkan/lt"""
    seen = seen if seen is not None else []
    path = vulkan_lt_shaders.FOLDER / source
    if path in seen or not path.exists():
        return seen
    seen.append(path)
    for name in INCLUDE.findall(path.read_text(errors="replace")):
        sources_of(name, seen)
    return seen


class Kernels:
    """the kernels compiled here into one folder, each only when its sources changed"""

    def __init__(self, folder):
        self.folder = Path(folder)
        self.keys = {}

    def key(self, source, defines):
        digest = hashlib.sha256(" ".join(defines).encode())
        for path in sources_of(source):
            digest.update(path.name.encode() + b"\0" + path.read_bytes())
        return digest.hexdigest()

    def compile(self):
        """the changed kernels compiled (in parallel): their names; a GLSL error raises CalledProcessError"""
        wanted = {}
        for _, source, defines in vulkan_lt_shaders.KERNELS:
            name = vulkan_lt_shaders.kernel_name(source, defines)
            key = self.key(source, defines)
            if self.keys.get(name) != key:
                wanted[name] = (source, defines, key)

        def one(item):
            name, (source, defines, key) = item
            words = vulkan_lt_shaders.spirv(vulkan_lt_shaders.FOLDER / source, defines)
            return name, key, words

        with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
            for name, key, words in pool.map(one, wanted.items()):
                (self.folder / f"{name}.spv").write_bytes(words)
                self.keys[name] = key
        return sorted(wanted)


def edited_kernels(args):
    """view/reference/terms/triage --kernels: the working tree's kernels as run sends them (compiled here, only those
    whose sources changed since the last time: build/rt2_bench/kernels), in a rig folder named by their contents
    (~/goat-rig/rt2-bench/spv/<hash>, kept for the cache's key and reused); the setting that points the replay
    there"""
    if not getattr(args, "kernels", False):
        return []
    local = ROOT / "build" / "rt2_bench" / "kernels"
    local.mkdir(parents=True, exist_ok=True)
    kept = local / "keys.json"
    kernels = Kernels(local)
    try:
        kernels.keys = json.loads(kept.read_text())
    except (OSError, ValueError):
        pass
    started = time.monotonic()
    changed = kernels.compile()
    kept.write_text(json.dumps(kernels.keys))
    names = sorted(f"{vulkan_lt_shaders.kernel_name(source, defines)}.spv"
                   for _, source, defines in vulkan_lt_shaders.KERNELS)
    digest = hashlib.sha256()
    for name in names:
        digest.update(name.encode() + b"\0" + (local / name).read_bytes())
    remote = f"{REMOTE}/spv/{digest.hexdigest()[:16]}"
    if rt2_clips.windows(args.host):
        stream = subprocess.run(["tar", "--no-xattrs", "--no-mac-metadata", "-C", str(local), "-cf", "-", *names],
                                capture_output=True, check=True, env={**os.environ, "COPYFILE_DISABLE": "1"}).stdout
        subprocess.run(rt2_clips.remote_argv(args.host, f"mkdir -p ~/{remote} && tar -xf - -C ~/{remote}"),
                       check=True, capture_output=True, input=stream)
    else:
        ssh(args.host, f"mkdir -p ~/{remote}")
        subprocess.run(["rsync", "-a", *[str(local / n) for n in names], f"{rt2_clips.rig_target(args.host)}:{remote}/"],
                       check=True, capture_output=True)
    say(f"rt2_bench: the working tree's kernels ({len(changed)} compiled, {time.monotonic() - started:.1f} s): "
        f"{args.host}:~/{remote}")
    return [f"HALO_LT_SHADER_DIR={service_home(args.host)}/{remote}"]


UNIT_SOURCES = [ROOT / "port/linux/game/lt_lights_build.c", ROOT / "port/linux/game/lt_lights.h",
                ROOT / "port/linux/game/lt_lights_inputs.h", ROOT / "port/linux/game/lt_light_colour.h",
                ROOT / "port/linux/game/lt_sky_fill.h"]

# on the rig: the working tree's lt_lights_build.c compiled as the build's linux_lt_unit compiles it (its commands,
# ninja -t commands), linked with the build's musl objects, into the folder the sources came to
UNIT_COMPILE = r"""
set -e
tree=~/goat-rig/builds/$1; out=~/$2
cd "$tree"
[ -f build/linux_x86_64/lt_lights_unit.so ] || { echo "no lt_lights_unit.so in $1 (goat-rig build <ref> linux_lt_unit)" >&2; exit 5; }
ninja -t commands build/linux_x86_64/lt_lights_unit.so | grep -E 'lt_lights_build\.c\.o$|-shared .*lt_lights_unit\.so' |
  sed -e "s#port/linux/game/lt_lights_build.c#$out/lt_lights_build.c#" \
      -e "s#-MMD -MF [^ ]*##" \
      -e "s#-o build/linux_x86_64/lt_unit/lt_lights_build.c.o#-o $out/lt_lights_build.c.o#" \
      -e "s#-o build/linux_x86_64/lt_lights_unit.so#-o $out/lt_lights_unit.so.part#" \
      -e "s#build/linux_x86_64/lt_unit/lt_lights_build.c.o#$out/lt_lights_build.c.o#" > "$out/commands.sh"
bash "$out/commands.sh"
mv "$out/lt_lights_unit.so.part" "$out/lt_lights_unit.so"
"""


def unit_env(args):
    """--unit: the light list built again in the replay from the recording's inputs by the working tree's
    lt_lights_build.c (compiled on the rig in about a second, into ~/goat-rig/rt2-bench/unit/<its sources' hash>,
    reused while they are the same); the setting that loads it. --unit built: the build's own lt_lights_unit.so"""
    unit = getattr(args, "unit", None)
    if not unit:
        return []
    if rt2_clips.windows(args.host):
        raise SystemExit("rt2_bench: --unit runs on omarchy or the 5900X (the replay's unit is Linux's)")
    tree = rt2_scorecard.build_folder(args.build)
    if unit == "built":
        return [f"HALO_LT_UNIT={service_home(args.host)}/goat-rig/builds/{tree}/build/linux_x86_64/lt_lights_unit.so"]
    digest = hashlib.sha256(tree.encode())
    for path in UNIT_SOURCES:
        digest.update(path.name.encode() + b"\0" + path.read_bytes())
    remote = f"{REMOTE}/unit/{digest.hexdigest()[:16]}"
    started = time.monotonic()
    if ssh(args.host, f"test -f ~/{remote}/lt_lights_unit.so && echo kept", check=False).strip() != "kept":
        ssh(args.host, f"mkdir -p ~/{remote}")
        subprocess.run(["rsync", "-a", *[str(p) for p in UNIT_SOURCES], f"{rt2_clips.rig_target(args.host)}:{remote}/"],
                       check=True, capture_output=True)
        result = subprocess.run(rt2_scorecard.ssh(args.host, "bash -s " + tree + " " + remote), input=UNIT_COMPILE,
                                text=True, capture_output=True)
        if result.returncode:
            raise SystemExit(f"rt2_bench: lt_lights_build.c does not compile:\n{(result.stderr or result.stdout)[-2000:]}")
        say(f"rt2_bench: the working tree's light-list unit built on {args.host} in {time.monotonic() - started:.1f} s")
    return [f"HALO_LT_UNIT={service_home(args.host)}/{remote}/lt_lights_unit.so"]


def unit_line(info):
    """the replay's light-list unit's counts (info's lt_unit)"""
    unit = (info or {}).get("lt_unit")
    if not unit:
        return None
    if not unit.get("loaded"):
        return f"the light-list unit {unit.get('path')} NOT loaded"
    note = (f"{unit['differ']} other (the first at list {unit['first_differ']})" if unit["differ"] else
            "every one the same as recorded")
    return (f"light lists built again by the unit: {unit['rebuilt']} ({note}); {unit['as_recorded']} as recorded "
            "(no inputs recorded with them)")


def settings_from(path, given):
    values = {}
    if path:
        for line in Path(path).read_text().splitlines():
            line = line.split("#", 1)[0].strip()
            if "=" in line:
                key, _, value = line.partition("=")
                values[key.strip()] = value.strip()
    for item in given:
        key, _, value = item.partition("=")
        values[key] = value
    return values


def shown(stats, base):
    def delta(value, was):
        if was is None or was == 0:
            return f"{value:.5f}"
        return f"{value:.5f} ({(value / was - 1) * 100:+.2f}%)"

    std = stats.get("temporal_std", {})
    bstd = (base or {}).get("temporal_std", {})
    parts = [f"mean {delta(stats['mean'], (base or {}).get('mean'))}",
             "rgb " + "/".join(f"{c:.4f}" for c in stats["rgb"])]
    if std:
        parts.append(f"std p50 {delta(std['p50'], bstd.get('p50'))} p99 {delta(std['p99'], bstd.get('p99'))} "
                     f"rel p99 {delta(std['relative_p99'], bstd.get('relative_p99'))}")
    for i, region in enumerate(stats.get("regions", [])):
        was = (base or {}).get("regions", [])
        was = was[i] if i < len(was) else {}
        parts.append(f"region {i + 1} mean {delta(region['mean'], was.get('mean'))} "
                     f"rel std {region['relative_std']:.4f}")
    return "; ".join(parts)


def run(args):
    folder = f"{REMOTE}/{name_of(args)}"
    meta = meta_of(args.host, folder)
    frame = args.frame if args.frame is not None else meta["frame"]
    if args.count and not args.hold and args.frame is None:
        frame = max(0, meta["frame"] - args.count + 1)
    out = Path(args.out).expanduser()
    out_size(out, meta.get("size", "?"), folder)
    regions = regions_scaled([float(v) for r in args.region for v in r.split(",")], meta)
    if len(regions) % 4:
        raise SystemExit("rt2_bench: --region x,y,w,h")
    remote = f"{REMOTE}/spv/{os.getpid()}"
    home = service_home(args.host)
    # (a classic recording: no light pass, so no checkpoint; exact unless --warm N was asked, said below)
    classic = classic_meta(meta)
    checkpointed = args.warm is None and not args.exact and not classic
    warm = -1 if args.exact or args.warm is None else args.warm
    request = {"cmd": "rt_frames", "n": frame, "warm": warm, "last": args.last, "inline": True,
               "compress": True}

    def classic_path():
        return ("a classic recording (lighting off: no light pass, so no checkpoint): each try a replay of its own, "
                + ("every frame before played whole (exact)" if warm < 0 else
                   f"the {warm} before played whole (--warm {warm})"))

    if checkpointed:
        request["checkpoint"] = True
        request.pop("warm")
    request.update({"hold": args.hold} if args.hold else {"count": args.count})
    if args.every:
        request["every"] = args.every
    if regions:
        request["regions"] = regions
    if args.reset:
        request["reset"] = True
    what = (f"frame {frame} held {args.hold} plays" if args.hold else
            f"frames {frame}-{frame + args.count - 1} as recorded")
    how = (f"from a checkpoint {args.checkpoint} frames before (the replay kept on the rig)" if checkpointed else
           classic_path() if classic else
           "every frame before played whole (exact, a replay a try)" if warm < 0 else
           f"the {warm} before played whole (a replay a try)")
    say(f"rt2_bench: {args.moment} ({meta['build']} {meta['sha']}): {what}; {how}; the last {args.last} measured; "
        f"replay {args.build}; {meta.get('size', '?')}")
    scratch = tempfile.TemporaryDirectory()
    kernels = Kernels(scratch.name)
    base = None
    version = 0
    pictures = []

    def stamp():
        paths = [p for p in vulkan_lt_shaders.FOLDER.glob("*.*") if p.suffix != ".inc"]
        if args.settings:
            paths.append(Path(args.settings))
        if args.unit == "tree":
            paths += UNIT_SOURCES
        return tuple(sorted((str(p), p.stat().st_mtime_ns) for p in paths if p.exists()))

    service = None
    applied = {}
    started = time.monotonic()
    cold = None  # (why the run's first try had to keep a checkpoint, and its seconds; None: warm)
    try:
        ssh(args.host, f"mkdir -p ~/{remote}/k")
        if checkpointed:
            checkpoint_at = frame - args.checkpoint - 1
            if checkpoint_at < 0:
                raise SystemExit("rt2_bench: --checkpoint reaches before the recording's start")
            service, keep = open_kept(args.host, args.build, folder, args.set)
            if "rt_checkpoint" not in service.ask({"cmd": "info"}).get("capabilities", []):
                raise SystemExit("rt2_bench: this replay has no rt_checkpoint (build it from a branch with it), "
                                 "or run with --exact")
            state = keep.get("state") or {}
            applied = dict(state.get("applied") or {})
            kept_at = state.get("checkpoint")
            if kept_at != checkpoint_at:
                why = keep.get("why") or (f"the kept checkpoint is at frame {kept_at}, this try's at {checkpoint_at}"
                                          if kept_at is not None else "the kept replay holds no checkpoint")
                if applied:
                    # (the checkpoint kept with the build's own kernels and settings, as a fresh replay's)
                    service.ask({"cmd": "rt_reload", "env": " ".join(f"-{k}" for k in applied), "dir": ""})
                    applied = {}
                t0 = time.monotonic()
                try:
                    service.ask({"cmd": "rt_checkpoint", "n": checkpoint_at})
                except RuntimeError as error:
                    if NO_LIGHT_PASS not in str(error):
                        raise
                    # (a ray-traced recording with no light pass: something is broken (the recording, the replay
                    # or its backend); only a recording marked classic takes the classic path)
                    try:
                        service.ask({"cmd": "keep_end", "why": f"no light pass to keep ({error})"})
                    except (RuntimeError, OSError, ValueError):
                        pass
                    raise SystemExit(f"rt2_bench: REFUSED: {folder} is a ray-traced recording (its meta.json does "
                                     f"not say classic) but its replay drew no light pass ({error}): the recording "
                                     "or the replay is broken; not drawn another way")
                cold = (why, time.monotonic() - t0)
                say(f"rt2_bench: the checkpoint kept at frame {checkpoint_at} (an exact play, the build's own "
                    f"kernels) in {cold[1]:.1f} s")
        if not checkpointed:
            cold = ("classic" if classic else "--exact" if warm < 0 else f"--warm {warm}", None)
        seen = None
        while True:
            now = stamp()
            if now != seen or len(pictures) < args.repeat:
                seen = now
                version += 1
                t0 = time.monotonic()
                try:
                    changed = kernels.compile() if not args.built_in else []
                except subprocess.CalledProcessError as error:
                    say(f"v{version}: the GLSL does not compile ({error}); the last version kept")
                    if not args.watch:
                        return 1
                    time.sleep(0.25)
                    continue
                t_compile = time.monotonic() - t0
                if args.unit == "tree":
                    try:
                        args.set = [e for e in args.set if not e.startswith("HALO_LT_UNIT=")] + unit_env(args)
                    except SystemExit as error:
                        say(f"v{version}: {error}; the last version kept")
                        if not args.watch:
                            return 1
                        time.sleep(0.25)
                        continue
                settings = settings_from(args.settings, args.set)
                env = [f"{k}={v}" for k, v in settings.items()]
                if not args.built_in:
                    if changed and rt2_clips.windows(args.host):
                        # (no rsync in the VM: the changed kernels as a tar stream through the hops)
                        names = [f"{name}.spv" for name in changed]
                        stream = subprocess.run(["tar", "--no-xattrs", "--no-mac-metadata", "-C", scratch.name,
                                                 "-cf", "-", *names], capture_output=True, check=True,
                                                env={**os.environ, "COPYFILE_DISABLE": "1"}).stdout
                        subprocess.run(rt2_clips.remote_argv(args.host, f"tar -xf - -C ~/{remote}/k"), check=True,
                                       capture_output=True, input=stream)
                    elif changed:
                        subprocess.run(["rsync", "-a", "--delete", f"{scratch.name}/",
                                        f"{rt2_clips.rig_target(args.host)}:{remote}/k/"], check=True,
                                       capture_output=True)
                    env.append(f"HALO_LT_SHADER_DIR={home}/{remote}/k")
                t1 = time.monotonic()
                if service:
                    # (the kernels and settings read again by the one replay, its frames from the checkpoint)
                    given = dict(settings)
                    words = [f"{k}={v}" for k, v in given.items()] + [f"-{k}" for k in applied if k not in given]
                    if not args.built_in:
                        words.append(f"HALO_LT_SHADER_DIR={home}/{remote}/k")
                    service.ask({"cmd": "rt_reload", "env": " ".join(words),
                                 **({} if args.built_in else {"dir": f"{home}/{remote}/k"})})
                    applied = given
                    reply = service.ask(request)
                    if "HALO_LT_UNIT" in given:
                        reply["lt_unit"] = service.ask({"cmd": "info"}).get("lt_unit")
                else:
                    # (each try a replay of its own: exact, and the same every time)
                    reply = draw_once(args.host, args.build, folder, request, env)
                t_render = time.monotonic() - t1
                picture = out / f"v{version}.png"
                data = base64.b64decode(reply["pictures"][-1]["png_base64"])
                picture.write_bytes(data)
                (out / "latest.png").write_bytes(data)
                if args.every:
                    # (each kept play's picture, to look at consecutive frames: the flicker a deviation can average)
                    for kept in reply["pictures"]:
                        (out / f"v{version}_{kept['frame']:05d}_{kept['k']:04d}.png").write_bytes(
                            base64.b64decode(kept["png_base64"]))
                digest = hashlib.sha256(data).hexdigest()[:12]
                stats = reply["stats"]
                pictures.append((digest, json.dumps(stats, sort_keys=True)))
                base = base or stats
                total = time.monotonic() - t0
                say(f"v{version} [{', '.join(changed) or 'no kernel changed'}"
                    f"{'; ' + ' '.join(env[:-1] if not args.built_in else env) if settings else ''}]: "
                    f"{shown(stats, base)}")
                if unit_line(reply):
                    say("    " + unit_line(reply))
                say(f"    {picture} (sha {digest}); edit to numbers {total:.1f} s: compile {t_compile:.1f}, "
                    f"replay {t_render:.1f} (its frames {reply['ms'] / 1000:.1f})")
                if version == 1:
                    whole = time.monotonic() - started
                    if cold is None:
                        say(f"rt2_bench: warm: from the kept checkpoint (frame {checkpoint_at}), {whole:.1f} s")
                    elif cold[0] == "classic":
                        say(f"rt2_bench: path: {classic_path()}, {whole:.1f} s")
                    elif cold[1] is None:
                        say(f"rt2_bench: cold ({cold[0]}: a replay of its own, from the recording's start), "
                            f"{whole:.1f} s")
                    else:
                        say(f"rt2_bench: cold ({cold[0]}): the checkpoint kept in {cold[1]:.1f} s, {whole:.1f} s "
                            f"in all; the next runs of this recording and build start from it")
                if args.json:
                    with open(out / "versions.jsonl", "a") as log:
                        log.write(json.dumps({"version": version, "changed": changed, "settings": settings,
                                              "stats": stats, "picture": str(picture), "sha": digest,
                                              "size": meta.get("size"), "recording": folder,
                                              "seconds": {"compile": t_compile, "replay": t_render}}) + "\n")
            if not args.watch and len(pictures) >= args.repeat:
                if args.repeat > 1:
                    same = len(set(pictures)) == 1
                    say(f"rt2_bench: {args.repeat} tries of unchanged code: "
                        f"{'identical pictures and numbers' if same else 'DIFFERENT'}")
                    return 0 if same else 1
                return 0
            time.sleep(0.2)
    except KeyboardInterrupt:
        return 0
    finally:
        if service:
            service.close()
        ssh(args.host, f"rm -rf ~/{remote}", check=False)
        scratch.cleanup()


# ---------- the results' cache: a replay's accumulated views and replies kept by everything they depend on

# What a replay's result depends on, each part hashed on the rig (FINGERPRINT): the recording (moment.hrpl's
# bytes: every record the game sent, the lights' tables and their inputs among them), the light pass's code (the
# replay's binary: the backend's C and the kernels' SPIR-V built into it, with only the two parts that name the
# build rather than its code blanked: the commit label HALO_REPLAY_BUILD and the linker's build id), any kernels or
# light-list unit the settings point the replay to (HALO_LT_SHADER_DIR's files, HALO_LT_UNIT's), and the GPU and
# its driver; then the settings and the request themselves (job_key). The replay draws the same frame bit for bit
# for the same inputs (verify's DETERMINISM), so a result kept under that key is the result a replay would give.
# CACHE_VERSION: what the bench asks of a result (its files' layout); raised when that changes.
CACHE = "cache"  # (beside the recording: ~/goat-rig/rt2-bench/<name>/cache/<key>)
CACHE_GB = float(os.environ.get("RT2_BENCH_CACHE_GB", "20"))  # (each rig's whole cache, oldest used dropped first)
CACHE_FREE_GB = 60  # (never cached when the rig's disk would have less free)

from rt2_bench_cache import CACHE_VERSION, FINGERPRINT_LIB, job_key  # noqa: E402,F401

FINGERPRINT = FINGERPRINT_LIB + r"""
job = json.loads(sys.argv[1])
home = os.path.expanduser("~")
tree = os.path.join(home, job["replay"]).split("/build/")[0]
commits = subprocess.run(["git", "-C", tree, "rev-list", "--max-count=2000", "HEAD"], capture_output=True,
                         text=True).stdout.split()
gpu = subprocess.run("nvidia-smi --query-gpu=name,driver_version --format=csv,noheader 2>/dev/null || "
                     "(pacman -Q mesa vulkan-radeon 2>/dev/null; grep -h PCI_ID /sys/class/drm/card*/device/uevent "
                     "2>/dev/null | sort -u)", shell=True, capture_output=True, text=True).stdout.strip()
print(json.dumps(fingerprint(job, home, commits, gpu + " / " + os.uname().release)))
"""

# the settings that point the replay to files: their contents are part of the key
FILE_SETTINGS = ("HALO_LT_SHADER_DIR", "HALO_LT_UNIT")


class Cache:
    """the rig's kept results for one build's replay (lookups and saves by job_key); off with --no-cache"""

    def __init__(self, args, folders, env_paths=()):
        self.host = args.host
        self.on = not getattr(args, "no_cache", False) and not rt2_clips.windows(args.host)
        self.hits, self.misses = [], []
        self.fingerprints = {}
        if not self.on:
            return
        paths = {}
        for setting in env_paths:
            key, _, value = setting.partition("=")
            if key in FILE_SETTINGS:
                paths[key] = value
        job = {"folders": list(folders), "replay": replay_path(args.host, args.build), "paths": paths}
        started = time.monotonic()
        found = json.loads(ssh(args.host, f"MSYS2_ARG_CONV_EXCL='*' python3 - {shlex.quote(json.dumps(job))} <<'PY'\n{FINGERPRINT}\nPY\n")
                           .strip().splitlines()[-1])
        self.seconds = time.monotonic() - started
        for folder in folders:
            self.fingerprints[folder] = {"version": CACHE_VERSION, "recording": found["recordings"][folder],
                                         "code": found["code"], "files": found["files"], "gpu": found["gpu"]}

    def key(self, folder, env, request):
        # (the replay's whole environment, the HDR view included: a result shown another way is another result)
        if not self.on:
            return None  # (--no-cache: nothing looked up or kept, no fingerprints)
        return job_key(self.fingerprints[folder], shown_env(env), request)

    def place(self, folder, key):
        return f"{folder}/{CACHE}/{key}"

    def look(self, items):
        """the kept entries of these (folder, key)s read in one go (each one's use time renewed)"""
        if not self.on or not items:
            return
        script = "".join(f"e=~/{self.place(folder, key)}/entry.json; if [ -f $e ]; then touch $e; "
                         f"echo \"{key} $(base64 -w0 $e)\"; fi\n" for folder, key in items)
        self.known = getattr(self, "known", {})
        for folder, key in items:
            self.known.setdefault(key, None)
        for line in ssh(self.host, script, check=False).splitlines():
            key, _, data = line.partition(" ")
            if data:
                self.known[key] = json.loads(base64.b64decode(data))

    def get(self, folder, key, kind):
        """the kept result (the f32 file's rig path for "f32", else the reply), or None"""
        if not self.on:
            return None
        if key not in getattr(self, "known", {}):
            self.look([(folder, key)])
        entry = self.known.get(key)
        place = self.place(folder, key)
        if not entry:
            self.misses.append(key)
            return None
        self.hits.append(key)
        return f"{service_home(self.host)}/{place}/{entry['f32']}" if kind == "f32" else entry["reply"]

    def put(self, folder, key, save, reply, f32=None, inputs=None):
        """a fresh result kept: the save folder (an f32 accumulation's) moved under the key, or the reply alone"""
        if not self.on:
            return f32
        place = self.place(folder, key)
        entry = {"key": key, "inputs": inputs, "reply": reply, "made": time.strftime("%Y-%m-%d %H:%M:%S")}
        if f32:
            entry["f32"] = os.path.basename(f32)
        free = f"$(( $(df -Pk ~ | awk 'NR==2 {{print $4}}') / 1048576 ))"
        script = (f"set -e; if [ {free} -lt {CACHE_FREE_GB + 1} ]; then echo full; exit 0; fi\n"
                  f"mkdir -p ~/{folder}/{CACHE}; rm -rf ~/{place}.part ~/{place}\n" +
                  (f"mv ~/{save} ~/{place}.part\n" if f32 else f"mkdir -p ~/{place}.part\n") +
                  f"cat > ~/{place}.part/entry.json <<'EOF'\n{json.dumps(entry)}\nEOF\n"
                  f"mv ~/{place}.part ~/{place}; echo kept")
        if ssh(self.host, script).strip() != "kept":
            say(f"rt2_bench: the rig has under {CACHE_FREE_GB} GB free: not cached")
            return f32
        return f"{service_home(self.host)}/{place}/{entry['f32']}" if f32 else None

    def trim(self):
        """the rig's whole cache (every recording's) kept under CACHE_GB, the least recently used dropped first"""
        if not self.on or not self.misses:
            return
        script = (f"cd ~/{REMOTE} 2>/dev/null || exit 0\n"
                  f"ls -d */{CACHE}/*/ 2>/dev/null | grep -v '\\.part/$' | while read d; do "
                  "echo \"$(stat -c %Y \"$d/entry.json\" 2>/dev/null || echo 0) $(du -sk \"$d\" | cut -f1) $d\"; "
                  f"done | sort -rn | awk -v cap={int(CACHE_GB * 1048576)} '{{t += $2; if (t > cap) print $3}}' | "
                  "xargs -r rm -rf")
        ssh(self.host, script, check=False)

    def summary(self):
        if not self.on:
            return "the cache off"
        return (f"cache: {len(self.hits)} kept, {len(self.misses)} drawn (the inputs hashed in "
                f"{self.seconds:.1f} s)")


# ---------- the ground truth: lt2 against its converged estimate

# the reference: lt2's own (lt/lt2_reference.comp: a path-traced sample a play of lt2's light, every light by its own
# ray, every bounce to the number given, no bake), the same held frame; tools/lt2_reference.py's
REFERENCE_ENV = ["HALO_LT2_REFERENCE=8"]

ANALYSE = r"""
import json, sys, zlib, struct
import numpy as np
job = json.loads(sys.argv[1])
# (the views are at the light pass's resolution, the recording's size or a fraction of it (a 4K play-test's at
# 1920x1080): their size found from the first file, the recording's aspect kept; the regions, in the recording's
# pixels, scaled to them)
first = np.fromfile(next(iter(job["files"].values())), dtype=np.float32)
pixels = first.size // 13
scale = (pixels / float(job["width"] * job["height"])) ** 0.5
W = int(round(job["width"] * scale))
H = pixels // W
def load(path):
    a = np.fromfile(path, dtype=np.float32).reshape(H, W, 13)
    return a
def png(path, grey):
    g = np.clip(grey, 0, 255).astype(np.uint8)
    raw = b"".join(b"\x00" + bytes(row) for row in g)
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 0, 0, 0, 0)) +
                          chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))
images = {k: load(v) for k, v in job["files"].items()}
boxes = [[0, 0, W, H]] + [[v * scale for v in box] for box in job["regions"]]
out = {"regions": []}
for box in boxes:
    x, y, w, h = [int(v) for v in box]
    r = {"box": box}
    for k, a in images.items():
        sub = a[y:y + h, x:x + w]
        batches = np.nanmean(sub[:, :, 5:].reshape(-1, 8), axis=0)
        good = batches[np.isfinite(batches)]
        r[k] = {"mean": float(sub[:, :, 3].mean()), "rgb": [float(sub[:, :, c].mean()) for c in range(3)],
                "noise": float(sub[:, :, 4].mean()),
                "stderr": float(good.std(ddof=1) / np.sqrt(len(good))) if len(good) > 1 else None}
    out["regions"].append(r)
def tone(l, white):
    return 255.0 * np.sqrt(np.clip(l / white, 0, 1))
pics = job.get("pictures", {})
for name, spec in pics.items():
    kind = spec[0]
    if kind == "light":
        l = images[spec[1]][:, :, 3]
        png(f"{job['dir']}/{name}.png", tone(l, spec[2]))
    elif kind == "error":
        a, b = images[spec[1]][:, :, 3], images[spec[2]][:, :, 3]
        rel = (a - b) / np.maximum(b, spec[3])
        png(f"{job['dir']}/{name}.png", 128.0 + 127.0 * np.clip(rel, -1, 1))
print(json.dumps(out))
"""


PROBE = "HALO_LT2_VIEWS=1"  # (lt2's views: a setting no code reads, halo_replay's view_setting's)


def accumulate(args, folder, env, request, save):
    """one replay of its own: rt_view's accumulation of the views into the rig's save folder; the reply"""
    home = service_home(args.host)
    ssh(args.host, f"mkdir -p ~/{save}")
    reply, kept = job_reply(args.host, args.build, folder, list(env) + [PROBE],
                            {**request, "cmd": "rt_view", "save": f"{home}/{save}", "inline": True, "compress": True})
    return {**reply, "kept": kept}


def as_drawn(host, request, kept=None):
    """the request as its replay plays it, which the cache keys: from the kept replay's checkpoint (kept_request),
    or from the recording's start in a replay of its own"""
    kept = kept_wanted(host, request) if kept is None else kept
    return kept_request(request) if kept else request


def analyse(args, files, regions, pictures, save, out):
    """the saved views' numbers on the rig (whole picture first, then each region), their pictures copied to out"""
    job = {"width": 1280, "height": 720, "files": files, "regions": regions, "pictures": pictures,
           "dir": f"{service_home(args.host)}/{save}"}
    # (the recording's size: its meta's, else the moments' own)
    size = meta_of(args.host, f"{REMOTE}/{name_of(args)}").get("size", SIZE)
    w, h = (int(v) for v in size.split("x"))
    job["width"], job["height"] = w, h
    # (MSYS2_ARG_CONV_EXCL: Git Bash in bosgame's VM hands the job to Windows' Python unconverted)
    text = ssh(args.host, f"mkdir -p ~/{save} && MSYS2_ARG_CONV_EXCL='*' python3 - {shlex.quote(json.dumps(job))} "
                          f"<<'PY'\n{ANALYSE}\nPY\n")
    result = json.loads(text.strip().splitlines()[-1])
    if pictures:
        rt2_bench_hosts.fetch(args.host, save, [f"{name}.png" for name in pictures], out)
    return result


def linux_only(args):
    """reference, terms and triage: their numbers worked out by numpy on the rig (bosgame's VM too: Python 3.12
    and numpy there), their pictures copied back (rt2_bench_hosts.fetch: scp, or a tar stream through the VM's
    hops)"""


def regions_of(args):
    linux_only(args)
    regions = [[float(v) for v in r.split(",")] for r in args.region]
    if any(len(r) != 4 for r in regions):
        raise SystemExit("rt2_bench: --region x,y,w,h")
    return regions


def realtime_and_reference(args, folder, meta, save, cache=None):
    """the game's light at the moment's frame (as recorded, exact), the same frame held (its noise and its mean), the
    reference (lt2's, held, accumulated): their saved files and seconds"""
    frame = args.frame if args.frame is not None else meta["frame"]
    held = args.hold or 120
    plays = args.plays
    skip = args.skip
    jobs = {
        "realtime": ([*args.set], {"n": frame, "count": 1, "warm": -1, "last": 1, "accumulate": "lt2"}),
        "held": ([*args.set], {"n": frame, "hold": held, "warm": -1, "last": held - 20, "accumulate": "lt2"}),
        "reference": ([*args.set, *REFERENCE_ENV], {"n": frame, "hold": plays + skip, "warm": -1, "last": plays,
                                                    "accumulate": "lt2"}),
    }
    files, seconds = {}, {}
    cache = cache or Cache(args, [folder], args.set)
    keys = {name: cache.key(folder, [*env, PROBE], as_drawn(args.host, request)) for name, (env, request) in jobs.items()}
    cache.look([(folder, key) for key in keys.values()])
    for name, key in keys.items():
        path = cache.get(folder, key, "f32")
        if path:
            files[name] = path
            seconds[name] = 0.0
    wanted = {name: job for name, job in jobs.items() if name not in files}

    def one(item):
        name, (env, request) = item
        started = time.monotonic()
        reply = accumulate(args, folder, env, request, f"{save}/{name}")
        if not reply.get("ok"):
            raise SystemExit(f"rt2_bench: {name}: {reply.get('error')}")
        view = reply["accumulated"][0]
        drawn = as_drawn(args.host, request, reply["kept"])
        key = keys[name] if drawn == as_drawn(args.host, request) else cache.key(folder, [*env, PROBE], drawn)
        path = cache.put(folder, key, f"{save}/{name}", {k: v for k, v in reply.items() if k != "accumulated"},
                         f32=view["f32"], inputs={"env": sorted([*env, PROBE]), "request": drawn})
        return name, path, time.monotonic() - started

    if wanted:
        owner_check(args.host)
    # (the kept replay answers one job at a time, each from its checkpoint: one after another; replays of their own
    # (bosgame) three at once, goat-rig run --shared's limit; the longest first)
    order = sorted(wanted.items(), key=lambda item: -item[1][1].get("hold", 1))
    kept = any(kept_wanted(args.host, request) for _, request in wanted.values())
    if kept:
        # (here, one at a time: a refusal ends the command at once, no job after it started)
        for item in order:
            name, path, took = one(item)
            files[name] = path
            seconds[name] = took
            say(f"rt2_bench: {name} in {took:.0f} s")
    else:
        with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
            for name, path, took in pool.map(one, order):
                files[name] = path
                seconds[name] = took
    cache.trim()
    return files, seconds, frame


def number(value, digits=4):
    return "-" if value is None else f"{value:.{digits}g}"


def reference(args):
    folder = f"{REMOTE}/{name_of(args)}"
    meta = meta_of(args.host, folder)
    save = f"goat-rig/rt2-bench-views/{name_of(args)}-{os.getpid()}"
    out = Path(args.out).expanduser()
    regions = regions_of(args)
    started = time.monotonic()
    try:
        cache = Cache(args, [folder], args.set)
        files, seconds, frame = realtime_and_reference(args, folder, meta, save, cache=cache)
        white = args.scale or 0.05
        pictures = {"reference": ["light", "reference", white], "realtime": ["light", "realtime", white],
                    "error": ["error", "realtime", "reference", white * 0.02],
                    "bias": ["error", "held", "reference", white * 0.02]}
        result = analyse(args, files, regions, pictures, save, out)
    finally:
        ssh(args.host, f"rm -rf ~/{save}", check=False)
    say(f"rt2_bench: reference at frame {frame}: {args.plays} plays (after {args.skip}) with "
        f"{' '.join(REFERENCE_ENV)} (lt2's reference, its sample accumulated); total "
        f"{time.monotonic() - started:.0f} s ({', '.join(f'{k} {v:.0f} s' for k, v in seconds.items())}; "
        f"{cache.summary()}; {denoiser_said(args.host, [folder])})")
    for name in pictures:
        say(f"    {name}: {out / (name + '.png')}")
    for i, r in enumerate(result["regions"]):
        say(reference_line(r, "whole picture" if i == 0 else f"region {i} {','.join(f'{v:g}' for v in r['box'])}"))
    if args.json:
        (out / "reference.json").write_text(json.dumps({"frame": frame, "seconds": seconds, **result}, indent=1))
    return 0


def reference_line(r, label):
    ref, rt, held = r["reference"], r["realtime"], r["held"]
    base = ref["mean"] or 1e-12
    converged = ref["stderr"] is not None and ref["stderr"] <= 0.01 * base
    return (f"{label}:\n    reference {number(ref['mean'])} +- {number(ref['stderr'], 2)} "
            f"({'converged' if converged else 'NOT converged'}: the mean's error from 8 batches, <= 1% wanted)\n"
            f"    realtime {number(rt['mean'])}: error {(rt['mean'] / base - 1) * 100:+.1f}% = bias "
            f"{(held['mean'] / base - 1) * 100:+.1f}% (the held frame's mean against the reference) + motion "
            f"{(rt['mean'] - held['mean']) / base * 100:+.1f}% (as recorded against held); noise "
            f"{held['noise'] / base * 100:.1f}% (each pixel's deviation over the held plays)")


def remake_missing(args, missing):
    """--moment on a game side with no shared recording of it yet: refused unless RT2_RECORD_MISSING=<why> asks
    for it, then recorded (rt2_bench_hosts.record: the moment's own staging, to its end; refused there when
    another helper made it meanwhile) and found as usual"""
    _, classic, at, _, _, _ = rt2_bench_hosts.parse_id(missing.rid)
    # (a new recording is never made unasked: recordings are reused, and one is made only when it is wanted,
    # ~/dev/rt2-recordings.md; RT2_RECORD_MISSING=<reason> says so)
    if not os.environ.get("RT2_RECORD_MISSING"):
        raise SystemExit(f"rt2_bench: {args.build}'s game side has no {missing.rid.split('@')[0]} recording. "
                         f"Reuse an existing recording (--name, a play-test's), or ask for one to be made, then "
                         f"run again with RT2_RECORD_MISSING=<why> to record it")
    say(f"rt2_bench: {args.build}'s game side has no {missing.rid.split('@')[0]} recording yet: recording it now "
        f"(RT2_RECORD_MISSING={os.environ['RT2_RECORD_MISSING']}), then the {args.what}")
    host = args.host if args.host not in (None, "auto") else None
    for off in [classic] + ([True] if args.what == "triage" and args.classic in ("auto", "shared") and not classic
                            else []):
        record_args = argparse.Namespace(**{**vars(args), "what": "record", "name": None, "force_new": None,
                                            "setting_off": off, "set": [], "seconds": 420, "host": host,
                                            "at": None if at in (None, rt2_bench_hosts.ANY_AT) else float(at)})
        code = rt2_bench_hosts.record(record_args, record, build)
        if code:
            raise SystemExit(code)
        host = record_args.host
    args.host = host


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("what", choices=["record", "verify", "run", "reference", "copy"])
    parser.add_argument("--moment", choices=list(rt2_clips.MOMENTS), help="tools/rt2_clips.py's (all but copy)")
    parser.add_argument("--build", help="the build (goat-rig build's ref: a branch, local/<name>) (all but copy)")
    parser.add_argument("--from", dest="source", default="5900x", choices=rt2_bench_copy.SOURCES,
                        help="copy: the Linux rig holding the recording (default 5900x)")
    parser.add_argument("--to", choices=("omarchy", "5900x", *rt2_clips.WINDOWS_HOSTS),
                        help="copy: the rig it is copied to (bosgame: into the VM, through omarchy)")
    parser.add_argument("--pair", action="store_true", help="copy: its classic pair too (<name>-classic)")
    parser.add_argument("--host", default=None, choices=("auto", "omarchy", "5900x", *rt2_clips.WINDOWS_HOSTS),
                        help="the rig (bosgame: the Windows VM with the RTX 3090, through omarchy); auto, the "
                             "default but for record: the least-busy eligible one, the recording copied there "
                             "(tools/rt2_bench_hosts.py); record: omarchy by default")
    parser.add_argument("--name", help="a private recording's folder ~/goat-rig/rt2-bench/<name>, or a shared one by "
                                       "its id (<moment>[-classic]@<key>, or shared/<id>) (default: the shared "
                                       "recording of the moment for the build's game side, found by --moment, the "
                                       "classic one with --setting-off)")
    parser.add_argument("--force-new", metavar="REASON",
                        help="record: a new recording although a valid one exists (the reason logged)")
    parser.add_argument("--at", type=float, help="record: the moment's second the recording ends at; the others: "
                                                 "the shared recording to that second (default: any)")
    parser.add_argument("--setting-off", action="store_true",
                        help="record: the setting off (the classic look; triage's --classic recording)")
    parser.add_argument("--seconds", type=float, default=420, help="record: the run's limit in real seconds")
    parser.add_argument("--pictures", type=int, default=3, help="verify: the game's pictures compared (the last)")
    parser.add_argument("--converge", default="30,120,300,600",
                        help="verify: the warms whose frame is compared with the exact one (the fast tries' error)")
    parser.add_argument("--frame", type=int, help="run: the frame (default the moment's, record's)")
    parser.add_argument("--count", type=int, default=30, help="run: the frames played as recorded, to the moment's")
    parser.add_argument("--hold", type=int, default=0, help="run: the moment's frame held this many plays instead")
    parser.add_argument("--reset", action="store_true", help="run --hold: the histories begun again (the scorecard's)")
    parser.add_argument("--checkpoint", type=int, default=CHECKPOINT_FRAMES,
                        help="run: the frames played whole with the new code before the measured ones, from the "
                             f"checkpoint (default {CHECKPOINT_FRAMES}; verify --change gives the error by k)")
    parser.add_argument("--exact", action="store_true",
                        help="run: each try a fresh replay, every frame before played whole (no checkpoint)")
    parser.add_argument("--warm", type=int, default=None,
                        help="run: each try a fresh replay, only the N frames before played whole (-1: every one, "
                             "as --exact); verify --converge gives its error")
    parser.add_argument("--every", type=int, default=0,
                        help="run: every so many plays' picture kept as v<version>_<frame>_<play>.png (consecutive frames)")
    parser.add_argument("--last", type=int, default=20, help="run: the plays measured (the last)")
    parser.add_argument("--set", action="append", default=[], help="run: VAR=value, a light pass setting (again); record: the game's environment")
    parser.add_argument("--settings", help="run: a file of VAR=value lines, watched with --watch")
    parser.add_argument("--region", action="append", default=[], help="run: x,y,w,h, a region measured (again)")
    parser.add_argument("--built-in", action="store_true", help="run: the build's own kernels (no GLSL compiled)")
    parser.add_argument("--watch", action="store_true", help="run: again on each saved change, until Ctrl-C")
    parser.add_argument("--repeat", type=int, default=1, help="run: unchanged code drawn this many times, compared")
    parser.add_argument("--json", action="store_true", help="run: each version's numbers into OUT/versions.jsonl")
    parser.add_argument("--plays", type=int, default=2000, help="reference/triage: the reference's plays accumulated")
    parser.add_argument("--skip", type=int, default=200,
                        help="reference: the held plays first left out (the bounce's own history filling)")
    parser.add_argument("--scale", type=float, default=0, help="view: white's value (0: the 99th percentile)")
    parser.add_argument("--full", action="store_true",
                        help="run/verify/view: a play-test recording at its own size (4K), for final looks and "
                             "clips, not its 1080p sibling (the default; run --every is full by default)")
    parser.add_argument("--out", default=None, help="run: the pictures' folder (default build/rt2_bench/<size>; "
                                                    "one size a folder)")
    parser.add_argument("--kernels", action="store_true",
                        help="view/reference/terms/triage: the working tree's kernels (as run sends them), not the "
                             "build's own")
    parser.add_argument("--unit", nargs="?", const="tree", choices=("tree", "built"),
                        help="the light list built again from the recording's inputs by the working tree's "
                             "lt_lights_build.c (compiled on the rig; run --watch: again on each saved change), or "
                             "the build's own (--unit built); a recording made by a build with the inputs")
    parser.add_argument("--no-cache", action="store_true",
                        help="reference/terms/triage: every result drawn again, none kept (the cache: ~/goat-rig/"
                             "rt2-bench/<name>/cache, keyed by the recording, the replay's code, the kernels, the "
                             "GPU, the settings and the request)")
    args = parser.parse_args()
    if args.what == "copy":
        if not args.to:
            parser.error("copy: --to omarchy|5900x|bosgame")
        return rt2_bench_copy.main(args)
    if not args.moment or not args.build:
        parser.error(f"{args.what}: --moment and --build are required")
    shown =[e for e in args.set if e.startswith(HDR_SHOWN + "=") and e != HDR_SHOWN_FAITHFUL]
    if shown and args.what != "record" and not rt2_bench_hosts.let_through(args, f"{shown[0]} (not Faithful)"):
        raise SystemExit(f"rt2_bench: REFUSED: {shown[0]}: a classic answer key is shown Faithful (#1530); "
                         "another view only with RT2_DIAGNOSE=<why>")
    global _what
    _what = args.what
    if args.what == "record":
        return rt2_bench_hosts.record(args, record, build)
    try:
        rt2_bench_hosts.resolve(args, build)
    except rt2_bench_hosts.NoRecording as missing:
        remake_missing(args, missing)
        rt2_bench_hosts.resolve(args, build)
    # (a recording the replay refuses as another version: remade from its demo or moment, then used)
    rt2_bench_remake.ensure(args)
    # (the size drawn: a picture job's 1080p sibling of a 4K play-test recording unless --full; said once)
    choose_size(args)
    # (the recordings as used, every link resolved: their stored key against the build's, else refused)
    rt2_bench_hosts.refuse_mismatch(args)
    if args.what == "reference":
        args.set = [*args.set, *edited_kernels(args)]
    if args.what in ("verify", "run", "reference"):
        args.set = [*args.set, *unit_env(args)]
    return {"record": record, "verify": verify, "run": run, "reference": reference}[args.what](args)


if __name__ == "__main__":
    sys.exit(main())
