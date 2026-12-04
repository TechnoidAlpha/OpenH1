#!/usr/bin/env python3
"""A play-test report's moment as a render recording: the session's demo played on a rig, seeked to a few seconds
before the report's tick, recorded (HALO_RENDER_RECORD, with marks) and stopped just after it, so the Inspector and
tools/rt2_bench.py replay what the player saw, frame by frame.

    python3 tools/demo_to_recording.py --host 5900x --demo 5900x:<install>/demos/<session>.demo \\
        --report <the report's folder> --name playtest-a50-1756 [--build master] [--before 4] [--after 1]

The report (F8: report.md and settings.txt) gives the tick (its "Time: N ticks" line) and the player's display
settings (settings.txt's display.* lines, the ones a recording draws by; the window's, the frame cap's and the
overlay's left out), written into the run's own config.toml (HALO_CONFIG_FILE, a file in the run's data folder:
no limit to how many, where the guest's environment keeps only its first 128 entries and a full report's settings
as HALO_* variables lost some, the light pass's among them). The environment holds only the run's own settings (the
demo's play, seek and stop, the recording, the frame time, the lighting side). --tick or --second instead name the
moment by hand; --set VAR=value adds a setting (the environment's: it overrides config.toml). The demo is copied into the recording's folder (a rig path is copied there, a local file
sent), never played where it lies, so nothing of the player's own install is read but the file.

The game (--build, goat-rig build --release: a play-tester's install is a release, and a demo plays only on a build
of its layout; a refused demo's reason is printed: build the commit the report names then) plays the demo
(demo.play) at the rig's goat-rig run (hidden, muted, loopback), debug.demo_seek to the seek snapshot before the
moment less --before, debug.demo_stop at the moment plus --after, a fixed frame time of 1/60 s
(debug.frame_time), the MCC import linked, --size (default 3840x2160) the window. The recording, the demo, the
game's log, the run's summary and meta.json (with the report's frame: the first recorded frame at or past the
tick, found by the replay's marks) go to ~/goat-rig/rt2-bench/<name>/ on the rig; the run's own folder is removed.
Then the same again with ray-traced lighting off (the menu setting alone changed) into <name>-classic: the classic
look, the art direction's reference to compare the ray-traced one against (--no-classic: none). Recordings hold
the game's art: they stay on the rig. Then name both as Inspector sources ("recording": those paths), classic as B.

Whether the playback was exact: the game's log says so ("parted from the recording" if not), quoted at the end.
A recording is refused (no meta.json: not a recording to use) when the game's log says a setting was left out of
its environment, or, with ray-traced lighting on, the log has no line of the light pass (the backend's "vulkan:
light transport" lines): a play-test recording without the pass the player saw. The settings written are kept as
the recording's config.toml beside it, and meta.json's "config".

The recording's meta.json names its source (the demo, kept beside it, the tick, the span played: "span", the seek's
and the stop's seconds, and every setting), so tools/rt2_bench_remake.py makes it again from them when a replay of
a newer stream version refuses it (<stem>-r<game-side key>). A game build that refuses the demo itself (another build's
layout) is said so plainly: that moment needs a fresh F8 on a current build.
"""

import argparse
import json
import os
import re
import shlex
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rt2_clips  # noqa: E402
import rt2_scorecard  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
REMOTE = "goat-rig/rt2-bench"
TICKS_PER_SECOND = 30
SECONDS = float(os.environ.get("RT2_RECORD_SECONDS", "360"))  # (RT2_RECORD_SECONDS: another cap, for a slow build) (a run's limit in real seconds: a safety cap only, debug.demo_stop ends the game; a 4K
# ray-traced side with the bounce takes over 115 s)
# (the game's log lines saying it will not play a demo: demo.c's demo_open)
DEMO_REFUSED = r"does not play|recorded by another build|is not a demo|damaged header|cannot open"
FPS = 60
# (display settings a recording does not draw by: the window, the pacing, the overlay, the menus' fade)
# (the backend's lines when the light pass runs: xgpu_vulkan_lt.c's)
LIGHT_PASS = "vulkan: light transport"
NOT_DRAWN = {"display.mode", "display.resolution", "display.window_size", "display.window_scale",
             "display.resolution_scaling", "display.vsync", "display.max_fps", "display.vrr", "display.low_latency",
             "display.refresh_rate", "display.perf_overlay", "display.menu_fade", "display.fullscreen"}


def say(*words):
    print(*words, file=sys.stderr, flush=True)


def ssh(host, script, check=True):
    result = subprocess.run(["ssh", "-o", "BatchMode=yes", rt2_clips.rig_target(host), "bash", "-s"],
                            input=script, text=True, capture_output=True)
    if check and result.returncode:
        raise SystemExit(f"demo_to_recording: {host}: {(result.stderr or result.stdout).strip()[-800:]}")
    return result.stdout


def environment_names():
    """each setting's HALO_* name, how it is read and its default (a GRAPHICS_* macro resolved to the desktop's:
    its last #define), from port_config.c's table"""
    table = (ROOT / "port/linux/src/port_config.c").read_text()
    macros = dict(re.findall(r'#define (GRAPHICS_\w+) "((?:[^"\\]|\\.)*)"', table))
    found = {}
    for key, kind, default, env, style in re.findall(
            r'\{\s*"([a-z_]+\.[a-z0-9_]+)",\s*_config_(\w+),\s*("(?:[^"\\]|\\.)*"|\w+),\s*"(HALO_\w+)",'
            r'\s*_environment_(\w+)', table):
        default = macros.get(default, default.strip('"'))
        found[key] = (env, kind, style, default.replace('\\"', '').strip('"'))
    return found


def graphics_preset_names():
    """the settings display.graphics chooses where the player set none (port_config.c's config_graphics)"""
    table = (ROOT / "port/linux/src/port_config.c").read_text()
    block = table[table.index("} config_graphics[] ="):]
    block = block[:block.index("};")]
    return re.findall(r'\{\s*"(display\.[a-z0-9_]+)"', block)


def toml_value(kind, value):
    """a setting's value, unquoted (settings.txt's, or the table's default), as config.toml reads it: text quoted,
    a real with its point"""
    if kind == "string":
        return json.dumps(value)
    if kind == "real" and re.fullmatch(r"-?\d+", value):
        return value + ".0"
    return value


def display_config(settings_text):
    """a report's settings.txt display.* lines as config.toml lines ("key = value" under [display]), the values as
    settings.txt has them (config.toml's own form). A report lists every setting at its value (#1427); an older one
    listed only those that differed from their defaults, so one display.graphics chooses that it does not list was
    at its default, written (display.graphics "classic" would otherwise choose its classic value: a tester's
    display.dynamic_lights "enhanced", which the ray-traced lighting needs, beside the classic preset)"""
    names = environment_names()
    given = {}
    for line in settings_text.splitlines():
        match = re.match(r"\s*display\.([a-z0-9_]+)\s*=\s*(.*?)\s*$", line)
        if match:
            given[f"display.{match.group(1)}"] = match.group(2)
    if "display.graphics" in given:
        for key in graphics_preset_names():
            if key not in given and key in names:
                given[key] = names[key][3]
    lines, skipped = [], []
    for key, value in given.items():
        if key in NOT_DRAWN or key == "display.ray_traced_lighting":
            continue
        if key not in names:
            skipped.append(key)
            continue
        # (settings.txt writes text unquoted: config.toml's text is quoted, its other kinds as they are)
        lines.append(f"{key.split('.', 1)[1]} = {toml_value(names[key][1], value.strip(chr(34)))}")
    if skipped:
        say(f"demo_to_recording: no setting for {', '.join(skipped)} in this checkout; left out")
    return ["[display]", *lines] if lines else []


def config_from_env(env):
    """a recording's settings as an older demo_to_recording passed them (the player's display settings as HALO_*
    variables): (their config.toml lines, the run's own left); for a remake"""
    by_env = {name: (key, kind, style) for key, (name, kind, style, _) in environment_names().items()
              if key.startswith("display.")}
    lines, rest = [], []
    for item in env:
        unset = item.startswith("-") and "=" not in item
        name, _, value = item[1:].partition("=") if unset else item.partition("=")
        if name not in by_env or name == "HALO_RAY_TRACED_LIGHTING":
            rest.append(item)
            continue
        key, kind, style = by_env[name]
        if style == "value":
            text = toml_value(kind, value.strip('"'))
        else:
            # (a switch: set is true for set_is_true, false for set_is_false; unset the other)
            text = "true" if (style == "set_is_true") != unset else "false"
        lines.append(f"{key.split('.', 1)[1]} = {text}")
    return (["[display]", *lines] if lines else []), rest


def ray_traced_on(settings_text):
    """whether the report's game had ray-traced lighting on (settings.txt's display.ray_traced_lighting)"""
    match = re.search(r"^\s*display\.ray_traced_lighting\s*=\s*(\S+)", settings_text, re.M)
    return bool(match) and match.group(1).strip('"').lower() in ("true", "1", "on", "yes")


def config_items(config, folder_name):
    """the run's settings that give the game config (lines) as its config.toml: goat-rig run's @data file in the
    run's data folder, named by HALO_CONFIG_FILE ({run:game}: the run's one instance's folder)"""
    if not config:
        return []
    text = "\\n".join(config)
    return [f"@data/{folder_name}.toml={text}", f"HALO_CONFIG_FILE={{run:game}}/data/{folder_name}.toml"]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", default="5900x", choices=("5900x", "omarchy"))
    parser.add_argument("--demo", required=True, help="<host>:<path> of a demo on the rig, or a local file")
    parser.add_argument("--report", help="the report's folder (report.md, settings.txt)")
    parser.add_argument("--tick", type=int, help="the moment's game tick (default: the report's Time line)")
    parser.add_argument("--second", type=float, help="the moment as the demo's second instead")
    parser.add_argument("--before", type=float, default=4, help="seconds recorded before the moment, at least")
    parser.add_argument("--after", type=float, default=1, help="seconds recorded after it")
    parser.add_argument("--name", required=True, help="the folder ~/goat-rig/rt2-bench/<name> on the rig")
    parser.add_argument("--build", default="master", help="the game's build (goat-rig build --release)")
    parser.add_argument("--replay", default="master", help="the replay's build that finds the frame")
    parser.add_argument("--size", default="3840x2160")
    parser.add_argument("--seconds", type=float, default=SECONDS, help="the run's limit in real seconds")
    parser.add_argument("--no-classic", action="store_true",
                        help="no classic pair (<name>-classic: the menu setting off, the art direction's reference)")
    parser.add_argument("--set", action="append", default=[], help="VAR=value for the game, again for more")
    parser.add_argument("--replay-set", action="append", default=[],
                        help="VAR=value for the replay that finds the frame (VK_DRIVER_FILES=<its ICD>: a rig whose offscreen "
                        "replay would take another GPU than its games, omarchy's 3090), again for more")
    args = parser.parse_args()

    host, folder = args.host, f"{REMOTE}/{args.name}"
    report = Path(args.report) if args.report else None
    settings_text = (report / "settings.txt").read_text() if report else ""
    config = display_config(settings_text)
    tick = args.tick
    if tick is None and args.second is None:
        if not report:
            raise SystemExit("demo_to_recording: --report, --tick or --second")
        found = re.search(r"Time: (\d+) ticks", (report / "report.md").read_text())
        if not found:
            raise SystemExit("demo_to_recording: the report has no Time line; give --tick")
        tick = int(found.group(1))

    who = rt2_clips.owner_playing(host)
    if who:
        raise SystemExit(f"demo_to_recording: {host}'s owner is playing ({who}); not starting")
    # (only the sides made now begun again: --no-classic keeps a classic pair there)
    ssh(host, f"rm -rf ~/{folder}" + ("" if args.no_classic else f" ~/{folder}-classic") + f" && mkdir -p ~/{folder}")
    demo_name = Path(args.demo.split(":", 1)[-1]).name
    if ":" in args.demo and not Path(args.demo).exists():
        where, path = args.demo.split(":", 1)
        if where != host:
            raise SystemExit("demo_to_recording: the demo must be on --host, or local")
        ssh(host, f"cp {path} ~/{folder}/{shlex.quote(demo_name)}")
    else:
        subprocess.run(["scp", "-q", args.demo, f"{rt2_clips.rig_target(host)}:{folder}/{demo_name}"], check=True)

    for ref, extra in ((args.build, ["--release"]), (args.replay, ["--release", "linux_replay"] if args.replay == args.build else ["linux_replay"])):
        result = subprocess.run([sys.executable, str(rt2_clips.RIG), f"@{host}", "build", ref, *extra],
                                capture_output=True, text=True)
        if result.returncode:
            raise SystemExit(f"demo_to_recording: building {ref} failed:\n{(result.stdout + result.stderr)[-2000:]}")
    tree = f"goat-rig/builds/{rt2_scorecard.build_folder(args.build)}"
    info = ssh(host, f"python3 ~/{tree}/tools/demo_info.py ~/{folder}/{shlex.quote(demo_name)}")
    start = int(re.search(r"from tick (\d+)", info).group(1))
    second = args.second if args.second is not None else (tick - start) / TICKS_PER_SECOND
    if tick is None:
        tick = start + round(second * TICKS_PER_SECOND)
    # (a seek lands on the snapshot nearest before its target: at 1 s, by the whole seconds to the target)
    by = int(second - args.before) - 1
    home = ssh(host, "echo $HOME").strip()
    env = [f"HALO_DEMO_PLAY={home}/{folder}/{demo_name}", f"HALO_DEMO_STOP={second + args.after:.2f}",
           "HALO_RENDER_MARKS=1", f"HALO_FRAME_TIME={1 / FPS:.10f}", rt2_clips.MCC_IMPORT]
    if by > 0:
        env.append(f"HALO_DEMO_SEEK=1,{by}")
    env += args.set
    say(f"demo_to_recording: {demo_name} from tick {start}: the moment at tick {tick}, {second:.2f} s into it; "
        f"seeking {by} s at 1 s, stopping at {second + args.after:.2f} s, on {host} at {args.size}")
    sha = ssh(host, f"git -C ~/{tree} rev-parse --short HEAD").strip()
    common = {"demo": demo_name, "demo_start_tick": start, "tick": tick, "second": round(second, 2),
              "span": {"seek_seconds": max(by, 0), "stop_second": round(second + args.after, 2)},
              "build": args.build, "sha": sha, "size": args.size, "config": config}
    sides = [("ray traced", folder, "1")] + ([] if args.no_classic else [("classic", folder + "-classic", "0")])
    # (the light pass checked for on the ray-traced side when the player had it on, or no report said)
    expect_pass = ray_traced_on(settings_text) if report else True
    # (both sides at once: goat-rig run --shared lets two games draw together, and the classic side's GPU work is
    # light beside the ray-traced one's)
    import concurrent.futures
    with concurrent.futures.ThreadPoolExecutor(max_workers=len(sides)) as pool:
        jobs = [pool.submit(record, args, host, home, into, lighting, [f"HALO_RAY_TRACED_LIGHTING={switch}"] + env,
                            tick, common, config=config, expect_pass=expect_pass and switch == "1")
                for lighting, into, switch in sides]
        for job in jobs:
            job.result()
    return 0


def record(args, host, home, folder, lighting, env, tick, common, config=(), expect_pass=False):
    """one side (the menu setting on or off) played and recorded into folder (env the run's settings, config the
    player's as config.toml lines), checked (the module's doc), its frame found, meta.json written"""
    ssh(host, f"mkdir -p ~/{folder} && rm -f ~/{folder}/moment.hrpl ~/{folder}/meta.json ~/{folder}/config.used.toml")
    classic = lighting == "classic"
    if classic:
        # (true classic, rt2_clips.TRUE_CLASSIC: the player's config.toml with every enhanced drawing option at its
        # classic value; an environment setting of one of them, which would win over the file, dropped)
        config = rt2_clips.true_classic_config(list(config))
        names = {f"HALO_{key.upper()}" for key in rt2_clips.TRUE_CLASSIC} - {"HALO_RAY_TRACED_LIGHTING"}
        env = [e for e in env if e.lstrip("-").split("=", 1)[0] not in names]
    if config:
        ssh(host, f"cat > ~/{folder}/config.toml <<'EOF'\n" + "\n".join(config) + "\nEOF\n")
    env = [f"HALO_RENDER_RECORD={home}/{folder}/moment.hrpl"] + env + config_items(config, "report-settings")
    label = f"d2i-{Path(folder).name}"[:80]
    started = time.monotonic()
    result = subprocess.run([sys.executable, str(rt2_clips.RIG), f"@{host}", "run", label, "--build", args.build,
                             "--shared", *(["--keep"] if classic else []), "--size", args.size, "--seconds", str(args.seconds), "--",
                             *env], capture_output=True, text=True)
    # (the settings file the game read, as it left it: config.used.toml, checked below for a classic side)
    ssh(host, f"cp ~/goat-rig/runs/{label}/game/halo.log ~/{folder}/game.log 2>/dev/null; "
        f"cp ~/goat-rig/runs/{label}/game/data/report-settings.toml ~/{folder}/config.used.toml 2>/dev/null; "
        f"cp ~/goat-rig/runs/{label}/summary.txt ~/{folder}/ 2>/dev/null; rm -rf ~/goat-rig/runs/{label}", check=False)
    if classic:
        used = ssh(host, f"cat ~/{folder}/config.used.toml 2>/dev/null || true", check=False)
        wrong = rt2_clips.true_classic_check(used) if used.strip() else ["no settings file left by the run"]
        enhanced = ssh(host, f"grep -m3 -E {shlex.quote(rt2_clips.NOT_CLASSIC_LOG)} ~/{folder}/game.log || true",
                       check=False).strip()
        if wrong or enhanced:
            raise SystemExit(f"demo_to_recording: the classic run was not true classic ({host}:~/{folder}): "
                             + "; ".join(wrong) + (f"\nits log: {enhanced}" if enhanced else ""))
    demo_lines = ssh(host, f"grep -E '^demos: |parted from|refused' ~/{folder}/game.log || true").strip()
    say(demo_lines)
    refused = [line for line in demo_lines.splitlines() if re.search(DEMO_REFUSED, line)]
    if refused:
        raise SystemExit(f"demo_to_recording: the game ({args.build}) REFUSES the demo: {refused[0]}\n"
                         "No build of today can play it again: this moment needs a fresh F8 from the player on a "
                         "current build (or the commit the report names built: --build <sha>)")
    # (a setting the guest's environment had no room for: host_common.c's "... is left out")
    full = ssh(host, "grep -E -o \"environment is full .*|guest's environment.* is left out\" "
                     f"~/{folder}/game.log || true", check=False).strip()
    if full:
        raise SystemExit(f"demo_to_recording: settings dropped, the recording is not the report's:\n{full}")
    # (a game that died part way, a lost device: its recording stops short of the moment)
    fatal = ssh(host, f"grep -m1 -E 'fatal:' ~/{folder}/game.log || true", check=False).strip()
    if fatal:
        raise SystemExit(f"demo_to_recording: the {lighting} game stopped: {fatal}")
    if expect_pass and not ssh(host, f"grep -m1 -F {shlex.quote(LIGHT_PASS)} ~/{folder}/game.log || true",
                               check=False).strip():
        raise SystemExit(f"demo_to_recording: the {lighting} game drew no light pass (no \"{LIGHT_PASS}\" line in "
                         f"{host}:~/{folder}/game.log) though the player had ray-traced lighting on: not the "
                         "report's picture; check its config.toml beside it")
    if not ssh(host, f"test -s ~/{folder}/moment.hrpl && echo yes", check=False).strip():
        raise SystemExit(f"demo_to_recording: no {lighting} recording made:\n" +
                         "\n".join((result.stdout + result.stderr).strip().splitlines()[-12:]))

    # (the report's frame: the first frame whose marks' tick reaches the moment's)
    service = rt2_scorecard.Service(host, rt2_scorecard.replay_path(args.replay), f"{folder}/moment.hrpl",
                                    list(args.replay_set), "shared")
    try:
        frames = service.ask({"cmd": "info"})["frames"]

        def tick_of(n):
            return (service.ask({"cmd": "draws", "n": n}).get("frame") or {}).get("tick") or -1

        # (forward only where it can: the replay plays on from the frame it holds, and goes back only by playing
        # from the recording's start, a whole replay of a 4K recording each time. The frames are FPS a second of
        # game time, TICKS_PER_SECOND ticks: the frame estimated from the first's tick, a little before, then
        # stepped forward to the first at or past the moment; a binary search only where the estimate overshot)
        first_tick = tick_of(0)
        guess = 0 if first_tick < 0 else max(0, min(frames - 1, (tick - first_tick) * FPS // TICKS_PER_SECOND - 6))
        frame = None
        if guess and tick_of(guess) < tick:
            for n in range(guess + 1, frames):
                if tick_of(n) >= tick:
                    frame = n
                    break
        if frame is None:
            low, high = 0, frames - 1
            while low < high:
                middle = (low + high) // 2
                if tick_of(middle) >= tick:
                    high = middle
                else:
                    low = middle + 1
            frame = low
        last_tick = tick_of(frames - 1)
    finally:
        service.close()
    # (a run that ended before the moment, its limit reached or the game stopped: the recording is short of it)
    if last_tick < tick:
        raise SystemExit(f"demo_to_recording: the {lighting} recording stops at tick {last_tick}, before the moment's "
                         f"{tick} (the run's limit, --seconds {args.seconds:g}, reached?): not the report's moment")
    meta = dict(common, lighting=lighting, frame=frame, frames=frames, settings=env, config=list(config),
                parted="parted from" in demo_lines, recorded=time.strftime("%Y-%m-%d %H:%M"))
    if classic:
        meta["config_profile"] = rt2_clips.TRUE_CLASSIC_PROFILE
    size = ssh(host, f"cat > ~/{folder}/meta.json <<'EOF'\n{json.dumps(meta, indent=1)}\nEOF\n"
               f"du -sh ~/{folder}/moment.hrpl | cut -f1").strip()
    say(f"demo_to_recording: {lighting}: {frames} frames ({size}) in {time.monotonic() - started:.0f} s; the "
        f"moment's frame {frame} (tick {tick}); {'PARTED from the demo' if meta['parted'] else 'the demo played exactly'}"
        f": {host}:~/{folder}/moment.hrpl")


if __name__ == "__main__":
    sys.exit(main())
