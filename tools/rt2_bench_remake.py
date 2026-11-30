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
  from the same demo and span into <name>-s<stream> (and its classic pair, <name>-s<stream>-classic, when it had
  one: both sides at once), kept beside the old one, which a replay of its own version still reads (an Inspector
  source "as the player had it"). A remade folder already there and readable is used as it is;
- a moment's is recorded for the build's game side (rt2_bench_hosts.record: the shared recording, reused when
  another helper made it already), and the shared one used.

Where the game build refuses the demo itself (a demo plays only on a build of its layout: demo.play's reason in the
game's log), nothing can remake it: that moment needs a fresh F8 from the player on a current build, and the
command says so.

The Inspector (or anything else that starts halo_replay on a rig recording by hand) gets the readable recording
first from this command on the Mac, which remakes it when it must and prints its path under the rig's home:

    python3 tools/rt2_bench_remake.py --host 5900x --build master --name playtest-a50-1756
    python3 tools/rt2_bench_remake.py --host 5900x --build master --recording goat-rig/rt2-bench/<name>/moment.hrpl
"""

from __future__ import annotations

import argparse
import concurrent.futures
import json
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


def remake(host, ref, name, header, replay):
    """the readable recording for a stale one (the module's doc): its folder name under ~/goat-rig/rt2-bench"""
    meta, manifest = meta_of(host, name)
    if header is None and meta is None:
        raise SystemExit(f"rt2_bench: no recording {host}:~/{REMOTE}/{name}")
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


def remake_demo(host, ref, name, meta, replay):
    """a play-test's recording made again from its demo and span (both sides when it had a classic pair), into
    <base>-s<stream>[-classic]; the side asked for's folder"""
    import demo_to_recording
    classic = meta.get("lighting") == "classic"
    base = name[:-len("-classic")] if classic and name.endswith("-classic") else name
    original = re.sub(r"-s\d+$", "", base)
    target = {"ray traced": f"{original}-s{replay[1]}", "classic": f"{original}-s{replay[1]}-classic"}
    sources = {"ray traced": base, "classic": f"{base}-classic"}
    metas = {"classic" if classic else "ray traced": meta}
    other = "ray traced" if classic else "classic"
    other_meta, _ = meta_of(host, sources[other])
    if other_meta and other_meta.get("demo") == meta.get("demo"):
        metas[other] = other_meta
    _, found = versions(host, ref, list(target.values()))
    wanted = {side: m for side, m in metas.items() if not playable(found.get(target[side]), replay)}
    asked = target["classic" if classic else "ray traced"]
    if not wanted:
        say(f"rt2_bench: remade already: {asked}")
        return asked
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
        for build_ref, extra in ((ref, ["--release"]), (ref, ["linux_replay"])):
            result = subprocess.run([sys.executable, str(rt2_clips.RIG), f"@{host}", "build", build_ref, *extra],
                                    capture_output=True, text=True)
            if result.returncode:
                raise SystemExit(f"rt2_bench: building {build_ref} failed:\n{(result.stdout + result.stderr)[-2000:]}")
        new_replay, _ = versions(host, ref, [])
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
            env = [f"HALO_RAY_TRACED_LIGHTING={'0' if side == 'classic' else '1'}",
                   f"HALO_DEMO_PLAY={home}/{REMOTE}/{into}/{demo}", *given]
            options = argparse.Namespace(build=ref, replay=ref, size=m.get("size", "3840x2160"),
                                         seconds=demo_to_recording.SECONDS)
            common = {k: m[k] for k in ("demo", "demo_start_tick", "tick", "second", "span") if k in m}
            common.update(build=ref, sha=sha, size=options.size, remade_from=source,
                          remade_because=f"stream {replay[1]}")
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
    say(f"rt2_bench: remade {', '.join(made)} from {meta['demo']} in {time.monotonic() - started:.0f} s (the old "
        f"{name} kept for the replays of its version)")
    return asked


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
    args = parser.parse_args()
    name = args.name
    if args.recording:
        match = re.fullmatch(rf"(?:~/)?{re.escape(REMOTE)}/(.+)/moment\.hrpl", args.recording)
        if not match:
            raise SystemExit(f"rt2_bench_remake: {args.recording} is not under ~/{REMOTE}")
        name = match.group(1)
    ns = argparse.Namespace(host=args.host, build=args.build, name=name)
    ensure(ns)
    print(f"{REMOTE}/{ns.name}/moment.hrpl")
    return 0


if __name__ == "__main__":
    sys.exit(main())
