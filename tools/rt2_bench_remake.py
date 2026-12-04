#!/usr/bin/env python3
"""Recordings that never go stale: a recording a replay build refuses as another version is made again from its
source on that rig, capped to its span, and the command goes on with the new one.

A render recording (port/android/host/host_render_record.h) is read only by a replay of its stream version:
host_render_replay.c takes a recording of version v whose stream is s when v <= HOST_RENDER_RECORD_VERSION and
s - v == XGPU_STREAM_VERSION - HOST_RENDER_RECORD_VERSION; a change to the stream (#1451's 29) leaves every
recording made before unreadable. What made it stays valid, so every recording names its source in its meta.json:

- a play-test's (tools/demo_to_recording.py): its demo (kept in the folder), the tick, and the span played (the
  settings: debug.demo_seek's and debug.demo_stop's seconds, the player's display settings, the lighting side);
- a moment's (tools/rt2_bench.py record): the tools/rt2_clips.py moment, its --at, --setting-off and --set.

ensure() (rt2_bench.py's verify, run, view, reference, terms and triage, after the recording is chosen) reads the
recording's header and the replay build's two versions on the rig (one ssh); when they do not fit:

- a play-test's is made again by the replay's build (goat-rig build <ref> --release, the replay rebuilt beside it)
  from the same demo and span into <stem>-r<key> (and its classic pair, <stem>-r<key>-classic, when it had one:
  both sides at once; a 1080p sibling's <stem>-r<key>-r1080), kept beside the old one, which a replay of its own
  version still reads (an Inspector source "as the player had it"). <key>: the build's game-side key's first 7
  digits (rt2_bench_hosts.key_of); <stem>: the name less its classic, sibling and identity suffix (-r<key>, an
  older -r<number> or -s<stream>). The name never carries the stream version: the game side and the demo are the
  recording's identity, so a remake for a new game side gets a new name though the stream is the same. A remade
  folder already there is used as it is when it is readable and of the same demo, tick and game side; anything
  else under that name is refused, never overwritten (but a stale remake of the same source);
- a moment's is recorded for the build's game side (rt2_bench_hosts.record: the shared recording, reused when
  another helper made it already), and the shared one used.

Where the game build refuses the demo itself (a demo plays only on a build of its layout: demo.play's reason in the
game's log), nothing can remake it: that moment needs a fresh F8 from the player on a current build, and the
command says so.

The Inspector (or anything else that starts halo_replay on a rig recording by hand) gets the readable recording
first from this command on the Mac, which remakes it when it must and prints its path under the rig's home:

    python3 tools/rt2_bench_remake.py --host 5900x --build master --name playtest-a50-1756
    python3 tools/rt2_bench_remake.py --host 5900x --build master --recording goat-rig/rt2-bench/<name>/moment.hrpl

--remake makes it again for the build's game side even where the replay reads it (the game side changed, the
stream did not), into <stem>-r<key> as above; a recording already named for the build's key is left as it is:

    python3 tools/rt2_bench_remake.py --host 5900x --build master --name playtest-b30-1814-grid2-rb72a04a --remake

--sibling also makes the recording's 1080p sibling <name>-r1080 (and its classic pair's), the picture jobs' default
size (the siblings' section below), and prints its path:

    python3 tools/rt2_bench_remake.py --host 5900x --build master --name playtest-b30-1814-grid2-r1553 --sibling
"""

from __future__ import annotations

import argparse
import concurrent.futures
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

REMOTE = "goat-rig/rt2-bench"  # (under the rig's $HOME)
MAGIC = 0x4C505248  # ("HRPL": HOST_RENDER_RECORD_MAGIC)

# (run on the rig: the replay tree's two versions and each recording's header, as JSON)
VERSIONS_SCRIPT = r'''
import json, os, re, struct, sys
tree, paths = sys.argv[1], sys.argv[2:]
def define(path, name):
    try:
        m = re.search(r"#define %s (\d+)" % name, open(path).read())
        return int(m.group(1)) if m else None
    except OSError:
        return None
replay = [define(tree + "/port/android/host/host_render_record.h", "HOST_RENDER_RECORD_VERSION"),
          define(tree + "/port/linux/src/xgpu_stream.h", "XGPU_STREAM_VERSION")]
found = {}
for path in paths:
    try:
        with open(path, "rb") as f:
            words = struct.unpack("<8I", f.read(32))
        found[path] = [words[0], words[1], words[7]] if os.path.exists(os.path.dirname(path) + "/meta.json") else None
    except (OSError, struct.error):
        found[path] = None
print(json.dumps({"replay": replay if None not in replay else None, "recordings": found}))
'''


def say(*words):
    print(*words, file=sys.stderr, flush=True)


def ssh(host, script, check=True):
    from rt2_bench import ssh as bench_ssh
    return bench_ssh(host, script, check)


def playable(header, replay):
    """whether a replay of (record version, stream version) reads a recording of header (magic, version, stream):
    host_render_replay.c's rule"""
    if not header or not replay:
        return False
    magic, version, stream = header
    record_version, stream_version = replay
    return magic == MAGIC and 1 <= version <= record_version and stream - version == stream_version - record_version


def described(header):
    return f"version {header[1]}, the stream's {header[2]}" if header else "no recording"


# a play-test recording's identity suffix: -r<the game side's key, 7 digits> (and the older -r<number>, -s<stream>)
IDENTITY = re.compile(r"-(?:r[0-9a-f]{7}|r\d{3,5}|s\d+)$")
KEY_DIGITS = 7


def keyed_name(name, key):
    """the recording name's remake for the game side key: <stem>-r<key[:7]>, its sibling suffix (-r1080) and its
    classic one kept after it; the stream version never in it"""
    classic = name.endswith("-classic")
    stem = name[:-len("-classic")] if classic else name
    sibling = stem.endswith(SIBLING)
    stem = stem[:-len(SIBLING)] if sibling else stem
    stem = IDENTITY.sub("", stem)
    return f"{stem}-r{key[:KEY_DIGITS]}" + (SIBLING if sibling else "") + ("-classic" if classic else "")


def game_side_key(host, ref):
    """the ref's game-side key as built on host (12 hex digits), or None where it is not built there yet"""
    import rt2_bench_hosts
    try:
        return rt2_bench_hosts.key_of(host, ref, "")[1]
    except SystemExit:
        return None


def target_state(source, source_meta, into, meta, header, replay, key):
    """what a remake of source (its meta source_meta) into the folder into may do there: ("use", why) a readable
    remake of the same demo, tick and game side; ("make", why) nothing there, or a stale remake of this source; or
    ("refuse", why) anything else (another demo or tick, another game side, a recording not remade from this one)"""
    if not meta and not header:
        return "make", "none made"
    if not meta:
        return "refuse", f"{into} holds a recording with no meta.json"
    same = [(k, meta.get(k), source_meta.get(k)) for k in ("demo", "tick")]
    other = [f"{k} {a} (the source's {b})" for k, a, b in same if a != b]
    if other:
        return "refuse", f"{into} is of another moment: {', '.join(other)}"
    if key and meta.get("game_key") and meta["game_key"] != key:
        return "refuse", f"{into} was made for game side {meta['game_key']}, the build's is {key}"
    if playable(header, replay):
        return "use", "readable, the same demo and tick" + (", this game side" if meta.get("game_key") else "")
    if meta.get("remade_from") == source:
        return "make", f"a stale remake of {source} ({described(header)})"
    return "refuse", (f"{into} is {described(header)}, which the replay does not read, and was not remade from "
                      f"{source} (made from {meta.get('remade_from') or 'its own demo run'})")


def versions(host, ref, folders):
    """(the replay build's (record version, stream version) or None, {folder: header or None}) on a Linux rig"""
    import rt2_scorecard
    tree = f"goat-rig/builds/{rt2_scorecard.build_folder(ref)}"
    paths = [f"{REMOTE}/{folder}/moment.hrpl" for folder in folders]
    script = (f"cd ~ && python3 -c {shlex.quote(VERSIONS_SCRIPT)} {shlex.quote(tree)} "
              + " ".join(shlex.quote(p) for p in paths))
    reply = json.loads(ssh(host, script))
    return (tuple(reply["replay"]) if reply["replay"] else None,
            {folder: reply["recordings"].get(path) for folder, path in zip(folders, paths)})


def meta_of(host, folder):
    text = ssh(host, f"cat ~/{REMOTE}/{folder}/meta.json 2>/dev/null; echo; echo '#manifest'; "
                     f"cat ~/{REMOTE}/{folder}/manifest.json 2>/dev/null", check=False)
    meta_text, _, manifest_text = text.partition("#manifest")
    try:
        meta = json.loads(meta_text) if meta_text.strip() else None
    except json.JSONDecodeError:
        meta = None
    try:
        manifest = json.loads(manifest_text) if manifest_text.strip() else {}
    except json.JSONDecodeError:
        manifest = {}
    return meta, manifest


def ensure(args):
    """args.name (and triage's args.classic, a folder) pointed at a recording the replay of args.build reads on
    args.host, each one stale remade first (the module's doc); the Windows VM's left as they are"""
    if rt2_clips.windows(args.host):
        return
    fields = [f for f in ("name", "classic") if isinstance(getattr(args, f, None), str)
              and getattr(args, f) not in ("auto", "shared")]
    if not fields:
        return
    replay, found = versions(args.host, args.build, [getattr(args, f) for f in fields])
    if not replay:
        say(f"rt2_bench: {args.build}'s replay tree on {args.host} names no recording version; not checked")
        return
    for field in fields:
        name = getattr(args, field)
        header = found.get(name)
        if playable(header, replay):
            continue
        setattr(args, field, remake(args.host, args.build, name, header, replay))


def remake(host, ref, name, header, replay, forced=False):
    """the readable recording for a stale one (the module's doc), or with forced (--remake) one made for ref's game
    side though the replay reads it: its folder name under ~/goat-rig/rt2-bench"""
    meta, manifest = meta_of(host, name)
    if header is None and meta is None:
        raise SystemExit(f"rt2_bench: no recording {host}:~/{REMOTE}/{name}")
    if forced:
        say(f"rt2_bench: {name}: --remake: made for {ref}'s game side from its source on {host}")
    else:
        say(f"rt2_bench: {name} is {described(header)}; {ref}'s replay reads version {replay[0]}, the stream's "
            f"{replay[1]}: remaking it from its source on {host}")
    if meta and meta.get("demo"):
        return remake_demo(host, ref, name, meta, replay)
    moment = (manifest or {}).get("moment") or (meta or {}).get("moment")
    if moment:
        return remake_moment(host, ref, name, meta or {}, manifest or {}, moment)
    raise SystemExit(f"rt2_bench: {name} names neither a demo nor a moment (its meta.json): it cannot be remade; "
                     "record it again by hand")


def player_config(meta, read_source, source):
    """the player's settings for a remake, as config.toml's lines: the recording's own, whole (its meta.json's
    "config", else the config.toml demo_to_recording wrote beside it: read_source()), never rebuilt from the
    HALO_* variables of its settings, which hold only the settings the environment names (the rest of the player's
    config.toml lost). A recording with neither cannot be remade as the player had it"""
    lines = list(meta["config"]) if meta.get("config") else (read_source() or "").splitlines()
    if not any(line.strip() and not line.lstrip().startswith(("#", "[")) for line in lines):
        raise SystemExit(f"rt2_bench: {source} keeps no config.toml of the player's settings: it cannot be remade "
                         "as the player had it; this moment needs a fresh F8")
    return lines


def remake_demo(host, ref, name, meta, replay, sibling=False):
    """a play-test's recording made again from its demo and span (both sides when it had a classic pair), into
    keyed_name's <stem>-r<key>[-classic] for ref's game side; sibling: its 1080p sibling instead (sibling_name: the
    window INTERNAL, render scale 1), made by ref's game from the same demo and span; the side asked for's folder"""
    import demo_to_recording
    classic = meta.get("lighting") == "classic"
    base = name[:-len("-classic")] if classic and name.endswith("-classic") else name
    sources = {"ray traced": base, "classic": f"{base}-classic"}
    metas = {"classic" if classic else "ray traced": meta}
    other = "ray traced" if classic else "classic"
    other_meta, _ = meta_of(host, sources[other])
    if other_meta and other_meta.get("demo") == meta.get("demo"):
        metas[other] = other_meta
    side_asked = "classic" if classic else "ray traced"

    def plan(key):
        """(the targets, the sides to make, the side asked for's folder) for the game side key"""
        if sibling:
            target = {"ray traced": sibling_name(base), "classic": sibling_name(f"{base}-classic")}
        else:
            if not key:
                raise SystemExit(f"rt2_bench: {ref} is not built on {host}: no game-side key to name the remake")
            target = {side: keyed_name(source, key) for side, source in sources.items()}
        _, found = versions(host, ref, list(target.values()))
        wanted = {}
        for side, m in metas.items():
            into = target[side]
            if sibling:
                if sibling_state(m, sources[side], meta_of(host, into)[0], found.get(into), replay):
                    wanted[side] = m
                continue
            if into == sources[side]:
                # (already named for this game side: never remade over itself)
                if side == side_asked and not playable(found.get(into), replay):
                    raise SystemExit(f"rt2_bench: REFUSED: {into} is named for game side {key} (the build's) but "
                                     f"is {described(found.get(into))}, which {ref}'s replay does not read: a "
                                     "real mismatch, not remade over itself")
                continue
            state, why = target_state(sources[side], m, into, meta_of(host, into)[0], found.get(into), replay, key)
            if state == "refuse":
                if side == side_asked:
                    raise SystemExit(f"rt2_bench: REFUSED: remaking {sources[side]} into {into}: {why}")
                say(f"rt2_bench: its {side} pair is not remade: {why}")
            elif state == "make":
                wanted[side] = m
        return target, wanted, target[side_asked]

    key = None if sibling else game_side_key(host, ref)
    target, wanted, asked = plan(key) if key or sibling else (None, None, None)
    if wanted is not None and not wanted:
        say(f"rt2_bench: remade already: {asked}" + (f" (game side {key})" if key else ""))
        return asked
    # (the lock: one remake of a source at a time, whatever game side it is for)
    original = target["ray traced"] if sibling else IDENTITY.sub("", keyed_name(base, "0" * KEY_DIGITS))
    who = rt2_clips.owner_playing(host)
    if who:
        raise SystemExit(f"rt2_bench: {host}'s owner is playing ({who}); not remaking {name}")
    lock = f"{REMOTE}/.remake-{original}.lock"
    if ssh(host, f"find ~/{lock} -maxdepth 0 -mmin +30 -exec rm -rf {{}} + 2>/dev/null; "
                 f"mkdir ~/{lock} 2>/dev/null && echo mine || echo taken").strip() != "mine":
        raise SystemExit(f"rt2_bench: {original} is being remade on {host} by another command now; run again when "
                         "it is done")
    started = time.monotonic()
    try:
        for build_ref, extra in ((ref, ["--release"]), (ref, ["--release", "linux_replay"])):
            result = subprocess.run([sys.executable, str(rt2_clips.RIG), f"@{host}", "build", build_ref, *extra],
                                    capture_output=True, text=True)
            if result.returncode:
                raise SystemExit(f"rt2_bench: building {build_ref} failed:\n{(result.stdout + result.stderr)[-2000:]}")
        new_replay, _ = versions(host, ref, [])
        if not sibling:
            # (the names by the game side as built now: the build may have moved the ref since)
            built = game_side_key(host, ref)
            if built != key:
                key = built
                target, wanted, asked = plan(key)
                if not wanted:
                    say(f"rt2_bench: remade already: {asked} (game side {key})")
                    return asked
        home = ssh(host, "echo $HOME").strip()
        import rt2_scorecard
        sha = ssh(host, f"git -C ~/goat-rig/builds/{rt2_scorecard.build_folder(ref)} rev-parse --short HEAD").strip()

        def one(side):
            m = wanted[side]
            source, into = sources[side], target[side]
            demo = m["demo"]
            # (the demo: beside the recording, else beside its pair's (a classic side keeps none), else where the
            # recording's settings played it from)
            played = [e.split("=", 1)[1] for e in m.get("settings", []) if e.startswith("HALO_DEMO_PLAY=")]
            places = [f"~/{REMOTE}/{source}/{shlex.quote(demo)}", f"~/{REMOTE}/{base}/{shlex.quote(demo)}",
                      *[shlex.quote(p) for p in played]]
            found = " || ".join(f"cp {p} ~/{REMOTE}/{into}/ 2>/dev/null" for p in places)
            if ssh(host, f"rm -rf ~/{REMOTE}/{into} && mkdir -p ~/{REMOTE}/{into} && {{ {found}; }} && echo ok || "
                         "true").strip() != "ok":
                raise SystemExit(f"rt2_bench: {source}'s demo {demo} is gone from {host}: nothing to remake it "
                                 "from; this moment needs a fresh F8")
            given = [e for e in m.get("settings", []) if not e.startswith(
                ("HALO_RENDER_RECORD=", "HALO_RAY_TRACED_LIGHTING=", "HALO_DEMO_PLAY=", "HALO_CONFIG_FILE=",
                 "@data/report-settings"))]
            # (the player's settings: the source's config.toml whole, the environment only the run's own)
            config = player_config(m, lambda: ssh(host, f"cat ~/{REMOTE}/{source}/config.toml 2>/dev/null || true"),
                                   source)
            if sibling:
                config = config_native(config)
            env = [f"HALO_RAY_TRACED_LIGHTING={'0' if side == 'classic' else '1'}",
                   f"HALO_DEMO_PLAY={home}/{REMOTE}/{into}/{demo}", *given]
            options = argparse.Namespace(build=ref, replay=ref,
                                         size=INTERNAL if sibling else m.get("size", "3840x2160"),
                                         seconds=demo_to_recording.SECONDS)
            common = {k: m[k] for k in ("demo", "demo_start_tick", "tick", "second", "span") if k in m}
            common.update(build=ref, sha=sha, size=options.size, remade_from=source,
                          remade_because="the 1080p sibling" if sibling else f"game side {key}")
            if key:
                common["game_key"] = key
            if not sibling and m.get("sibling_of"):
                # (a sibling remade as a sibling: its source named as make_sibling names it)
                common.update({k: m[k] for k in ("sibling_of", "source_sha", "source_recorded", "source_size")
                               if k in m})
            if sibling:
                # (its source named: a source made again leaves the sibling stale, sibling_state)
                common.update(sibling_of=source, source_sha=m.get("sha"), source_recorded=m.get("recorded"),
                              source_size=m.get("size"))
            demo_to_recording.record(options, host, home, f"{REMOTE}/{into}", side, env, m["tick"], common,
                                     config=config, expect_pass=side == "ray traced")
            return into

        # (both sides at once; the side asked for must be made, its pair's failure is said and left)
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            futures = {side: pool.submit(one, side) for side in sorted(wanted)}
        made = []
        for side, future in futures.items():
            try:
                made.append(future.result())
            except SystemExit as error:
                if target[side] == asked:
                    raise
                say(f"rt2_bench: its {side} pair {target[side]} was NOT remade: {error}")
    finally:
        ssh(host, f"rm -rf ~/{lock}", check=False)
    _, found = versions(host, ref, made)
    for folder in made:
        if not playable(found.get(folder), new_replay):
            raise SystemExit(f"rt2_bench: the remade {folder} is {described(found.get(folder))}, which {ref}'s "
                             f"replay does not read either")
    say(f"rt2_bench: remade {', '.join(made)} from {meta['demo']} in {time.monotonic() - started:.0f} s" +
        (f" (at {INTERNAL}, {name}'s 1080p sibling)" if sibling else
         f" (the old {name} kept for the replays of its version)"))
    return asked


# ---------- the 1080p siblings: routine picture checks at 1920x1080, a quarter of a 4K replay's GPU time and memory

# A play-test recording above 1080p (the players' 4K) has a sibling <name>-r1080 (classic: <name>-r1080-classic):
# the same demo and span played by the game in a 1920x1080 window at render scale 1 (the player's settings
# otherwise), so every buffer of its replay is 1080p: a real game configuration, not a replay's shortcut (the
# render scale is the game's: the stream holds its targets' pixels, so a replay cannot change it). rt2_bench.py's
# picture jobs (run, verify, view) use the sibling by default and the recording itself with --full (final looks,
# clips: run --every). A sibling is made only on purpose (make_sibling, rt2_bench_remake.py --sibling, or
# RT2_RECORD_MISSING=<why> on a picture job), never silently, and is refused when stale (sibling_state).
INTERNAL = "1920x1080"
SIBLING = "-r1080"


def pixels(size):
    w, h = (int(v) for v in str(size).split("x"))
    return w * h


def sibling_name(name):
    """<name>-r1080, a classic side's <base>-r1080-classic (its pair's name kept beside it)"""
    if name.endswith("-classic"):
        return f"{name[:-len('-classic')]}{SIBLING}-classic"
    return f"{name}{SIBLING}"


def is_sibling(name):
    return name.endswith((SIBLING, f"{SIBLING}-classic"))


def wants_sibling(meta):
    """whether a recording has (or should have) a 1080p sibling: a play-test's (a demo to play again) of more
    pixels than 1080p's"""
    return bool(meta and meta.get("demo") and pixels(meta.get("size", "3840x2160")) > pixels(INTERNAL))


def config_native(lines):
    """the player's config.toml lines at render scale 1 and no dynamic resolution (the window gives the 1080p):
    [display]'s render_scale and dynamic_resolution set, added where missing"""
    wanted = {"render_scale": "1.0", "dynamic_resolution": "false"}
    out, section, done = [], None, set()
    for line in lines:
        stripped = line.strip()
        if stripped.startswith("["):
            if section == "display":
                out += [f"{k} = {v}" for k, v in wanted.items() if k not in done]
                done = set(wanted)
            section = stripped.strip("[]").strip()
        key = stripped.split("=", 1)[0].strip() if "=" in stripped and not stripped.startswith("#") else None
        if section == "display" and key in wanted:
            out.append(f"{key} = {wanted[key]}")
            done.add(key)
            continue
        out.append(line)
    if section == "display":
        out += [f"{k} = {v}" for k, v in wanted.items() if k not in done]
    elif len(done) < len(wanted):
        out += ["[display]", *[f"{k} = {v}" for k, v in wanted.items()]]
    return out


def sibling_state(source_meta, source, meta, header, replay):
    """why the sibling of the recording source (its meta source_meta) cannot be used, None when it can: none made,
    another size, made from another recording or from an earlier making of this one, or a version the replay does
    not read"""
    if not meta:
        return "none made"
    if meta.get("size") != INTERNAL:
        return f"it is {meta.get('size')}, not {INTERNAL}"
    if meta.get("sibling_of") != source:
        return f"it was made from {meta.get('sibling_of')}, not {source}"
    if (meta.get("source_sha"), meta.get("source_recorded")) != (source_meta.get("sha"), source_meta.get("recorded")):
        return f"{source} was made again since (by {source_meta.get('sha')} at {source_meta.get('recorded')})"
    if replay and not playable(header, replay):
        return f"it is {described(header)}, which the replay does not read"
    return None


def out_size(out, size, folder):
    """rt2_bench.py's --out holds pictures of one size: a folder holding another size's is refused (a 1080p
    picture and a 4K one never compared or mixed), else stamped with this one (out/size.json)"""
    path = Path(out) / "size.json"
    try:
        was = json.loads(path.read_text())
    except (OSError, ValueError):
        was = None
    if was and was.get("size") != size:
        raise SystemExit(f"rt2_bench: REFUSED: {out} holds {was.get('size')} pictures (of {was.get('recording')}), "
                         f"this job draws {size} (of {folder}): another --out, or leave --out unset (each size its "
                         "own folder)")
    Path(out).mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps({"size": size, "recording": folder}))


def regions_scaled(regions, meta):
    """--region's x,y,w,h, given in the play-test recording's own pixels (the 4K ones a report names), in a 1080p
    sibling's (meta: the folder drawn's, with its source_size): the same command measures the same place at either
    size"""
    source = meta.get("source_size")
    if not source or not regions:
        return regions
    factor = int(meta["size"].split("x")[0]) / int(source.split("x")[0])
    return [v * factor for v in regions]


def make_sibling(host, ref, name):
    """the 1080p sibling of the recording name (both sides when it has a classic pair) made on host by ref's game;
    its folder name"""
    meta, _ = meta_of(host, name)
    if not wants_sibling(meta):
        raise SystemExit(f"rt2_bench: {name} is no play-test recording above {INTERNAL}: no sibling to make")
    replay, _ = versions(host, ref, [])
    return remake_demo(host, ref, name, meta, replay, sibling=True)


def sized(host, ref, name, full, picture):
    """(the folder a job draws, the size line its summary says): a picture job's (picture) 1080p sibling of a
    play-test recording above 1080p unless full; else the recording itself. A sibling missing or stale is refused
    (rt2_bench_remake.py --sibling makes it), or made under RT2_RECORD_MISSING=<why>"""
    if rt2_clips.windows(host):
        return name, f"size: the recording's ({host} keeps no 1080p siblings)"
    meta, _ = meta_of(host, name)
    if is_sibling(name):
        return name, f"size: {(meta or {}).get('size', '?')} (a 1080p sibling, named)"
    size = (meta or {}).get("size", "?")
    if not wants_sibling(meta):
        return name, f"size: {size} (the recording's: {INTERNAL} or less)"
    if full or not picture:
        why = "--full" if full else "this job measures the light pass's own sample, drawn at a fraction already"
        return name, f"size: {size} ({why}; the 1080p sibling {sibling_name(name)} otherwise)"
    sib = sibling_name(name)
    replay, found = versions(host, ref, [sib])
    why = sibling_state(meta, name, meta_of(host, sib)[0], found.get(sib), replay)
    if why:
        reason = os.environ.get("RT2_RECORD_MISSING", "").strip()
        if not reason:
            raise SystemExit(f"rt2_bench: REFUSED: {name} is {size}; picture jobs draw its 1080p sibling {sib}, "
                             f"which cannot be used ({why}). Run with --full for {size}, or make the sibling once: "
                             f"python3 tools/rt2_bench_remake.py --host {host} --build {ref} --name {name} --sibling "
                             f"(or RT2_RECORD_MISSING=<why> here)")
        say(f"rt2_bench: making {name}'s 1080p sibling {sib} ({why}; RT2_RECORD_MISSING={reason})")
        sib = make_sibling(host, ref, name)
    return sib, f"size: {INTERNAL} (the 1080p sibling of {name}, {size}; --full for that)"


def remake_moment(host, ref, name, meta, manifest, moment):
    """a moment's recording recorded for the build's game side (the shared recording; reused when there): its
    folder name (shared/<id>)"""
    import rt2_bench
    import rt2_bench_hosts
    if moment not in rt2_clips.MOMENTS:
        raise SystemExit(f"rt2_bench: {name} is of the moment {moment}, which this checkout's tools/rt2_clips.py "
                         "no longer has: record it again by hand")
    off = manifest.get("setting_off", meta.get("lighting") == "classic")
    at = manifest.get("at") if manifest else meta.get("at_given", meta.get("at"))
    if not manifest and at is not None and float(at) == float(rt2_clips.MOMENTS[moment][2]):
        at = None
    sets = list(manifest.get("set") or meta.get("set") or [])
    record_args = argparse.Namespace(what="record", moment=moment, build=ref, host=host, name=None, force_new=None,
                                     at=at, setting_off=off, set=sets, seconds=420)
    code = rt2_bench_hosts.record(record_args, rt2_bench.record, rt2_bench.build)
    if code:
        raise SystemExit(code)
    sha, key = rt2_bench_hosts.key_of(host, ref, rt2_bench_hosts.recipe_hash(moment))
    rid = rt2_bench_hosts.shared_id(moment, key, off, at, sets)
    have, _ = rt2_bench_hosts.manifest_list(host)
    found = rt2_bench_hosts.newest(have, rid)
    if not found:
        found = rt2_bench_hosts.bring(host, rid, [rt2_bench_hosts.probe(h, [ref]) for h in rt2_bench_hosts.HOSTS
                                                  if h != host and not rt2_clips.windows(h)])
    say(f"rt2_bench: {name} remade as shared/{found} (this game side's {moment})")
    return f"shared/{found}"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", required=True, choices=("omarchy", "5900x"))
    parser.add_argument("--build", required=True, help="the replay's build (goat-rig build's ref; master: "
                                                       "goat-rig/builds/master)")
    where = parser.add_mutually_exclusive_group(required=True)
    where.add_argument("--name", help="the recording's folder under ~/goat-rig/rt2-bench")
    where.add_argument("--recording", help="its moment.hrpl under the rig's home (an Inspector source's)")
    parser.add_argument("--remake", action="store_true",
                        help="make it again for the build's game side even where the replay reads it (the game side "
                             "changed, the stream did not): into <stem>-r<key> (the module's doc)")
    parser.add_argument("--sibling", action="store_true",
                        help="also make (or check) its 1080p sibling <name>-r1080 (and the classic pair's): the "
                             "folder printed is the sibling's")
    args = parser.parse_args()
    name = args.name
    if args.recording:
        match = re.fullmatch(rf"(?:~/)?{re.escape(REMOTE)}/(.+)/moment\.hrpl", args.recording)
        if not match:
            raise SystemExit(f"rt2_bench_remake: {args.recording} is not under ~/{REMOTE}")
        name = match.group(1)
    ns = argparse.Namespace(host=args.host, build=args.build, name=name)
    ensure(ns)
    if args.remake and ns.name == name:
        replay, found = versions(args.host, args.build, [name])
        ns.name = remake(args.host, args.build, name, found.get(name), replay, forced=True)
    if args.sibling:
        ns.name = make_sibling(args.host, args.build, ns.name)
    print(f"{REMOTE}/{ns.name}/moment.hrpl")
    return 0


if __name__ == "__main__":
    sys.exit(main())
