"""The workbench's recordings copied between the rigs, checked (tools/rt2_bench.py copy, and every command that
names a host lacking its recording).

    python3 tools/rt2_bench.py copy --name playtest-b30-1814-grid2-rb72a04a-r1080 --from 5900x --to bosgame [--pair]

A recording is what the game sent the renderer (guest addresses and the bytes they held: host_render_record.h), so
the same bytes replay the same on any rig whose replay reads its stream version: a copy is as good as the original.
What is copied: the recording's folder's own files (moment.hrpl, meta.json, manifest.json, config.toml, the game's
log, the demo, summary.txt), not what a rig makes for itself beside them (*.vkpipelines: the GPU's pipeline cache,
cache/, verify-*). --pair copies the classic one too (<name>-classic). Into the destination's same folder under
~/goat-rig/rt2-bench (a shared one under shared/); bosgame's through omarchy and the VM's host into the VM (the
hops tools/rt2_clips.py reaches it by), as a tar stream, never through the Mac.

Checked, or refused and removed:
- every file's size and SHA-256 on arrival against the source's (a torn or corrupted copy never replays);
- the recording's header (magic, record version, stream version) against the source's;
- the key: the game side the recording was made by (its manifest.json's key, its shared folder's name, else its
  meta.json's commit's key on the rig's mirror, for the platform it was recorded on) is kept in the copy's
  copy.json with the files' hashes and where it came from, and the copy's own stored keys must agree with it.
  rt2_bench_hosts.refuse_mismatch then checks a copy as any recording: its key against the build's game side for
  the platform it was RECORDED on (a Linux recording replayed in the VM is checked against the build's Linux key),
  and the replay still refuses a stream version it does not read.
A folder already at the destination is used when its files are the source's (copy.json written if missing), and
refused, never overwritten, when they differ. Each copy is added to ~/dev/rt2-recordings.md's copies.
"""

from __future__ import annotations

import json
import os
import shlex
import subprocess
import time

import rt2_clips
import rt2_bench_hosts as hosts

BENCH = "goat-rig/rt2-bench"  # (under each rig's home; the VM's too)
SOURCES = ("5900x", "omarchy")  # (the Linux rigs: the VM is copied to, not from)
COPY_FILE = "copy.json"

# (on the rig: each regular file's size and SHA-256 but the rig's own, the recording's header, the copy's record)
LIST_SCRIPT = r"""cd ~/"$1" 2>/dev/null || exit 0
for f in *; do
  [ -f "$f" ] && [ ! -L "$f" ] || continue
  case "$f" in *.vkpipelines|used|copy.json|*.part) continue;; esac
  echo "F $(( $(wc -c < "$f") )) $(sha256sum < "$f" | cut -c1-64) $f"
done
[ -f moment.hrpl ] && echo "H $(od -An -tu4 -N32 moment.hrpl | tr -s ' \n' ' ')"
[ -f copy.json ] && echo "C $(tr -d '\n\r' < copy.json)"
true
"""


def say(*words):
    hosts.say(*words)


def ssh(host, script, check=True):
    from rt2_bench import ssh as bench_ssh
    return bench_ssh(host, script, check)


def parse_listing(text):
    """LIST_SCRIPT's output: {"files": {name: (size, sha256)}, "header": (magic, version, stream) or None,
    "copy": copy.json or None}"""
    found = {"files": {}, "header": None, "copy": None}
    for line in text.splitlines():
        if line.startswith("F "):
            _, size, digest, name = line.split(" ", 3)
            found["files"][name] = (int(size), digest)
        elif line.startswith("H "):
            words = [int(w) for w in line[2:].split()]
            if len(words) >= 8:
                found["header"] = (words[0], words[1], words[7])
        elif line.startswith("C "):
            try:
                found["copy"] = json.loads(line[2:])
            except json.JSONDecodeError:
                found["copy"] = {}
    return found


def listing(host, name):
    return parse_listing(ssh(host, f"set -- {shlex.quote(f'{BENCH}/{name}')}\n{LIST_SCRIPT}"))


def problems(source, arrived, key=None, arrived_keys=()):
    """why the arrived copy is not the source's recording (none: it is): a file missing, of another size or hash, or
    one the source has not; another header; a stored key other than the source's (arrived_keys: [(where, key)])"""
    found = []
    for name, (size, digest) in sorted(source["files"].items()):
        got = arrived["files"].get(name)
        if got is None:
            found.append(f"{name} missing")
        elif got[0] != size:
            found.append(f"{name} is {got[0]} bytes, the source's {size}")
        elif got[1] != digest:
            found.append(f"{name}'s SHA-256 is {got[1][:12]}, the source's {digest[:12]}")
    found += [f"{name} is not the source's" for name in sorted(set(arrived["files"]) - set(source["files"]))]
    if arrived["header"] != source["header"]:
        found.append(f"its header (magic, version, stream) is {arrived['header']}, the source's {source['header']}")
    found += [f"{where} says game side {k}, the source's {key}" for where, k in arrived_keys if key and k != key]
    return found


def stored_entry(host, name):
    return hosts.parse_recordings(ssh(host, hosts.recording_command([name]))).get(name) or {}


def platform_of(entry, host):
    """the platform the recording was recorded on: its manifest's, its copy's, else the rig's own"""
    for part in ("manifest", "copy"):
        if (entry.get(part) or {}).get("platform"):
            return entry[part]["platform"]
    return hosts.platform_of(host)


def key_of_recording(host, entry, platform=None):
    """(the game side's key the recording was made by, where it is stored), or (None, why): its stored keys (all
    agreeing), else its meta.json's commit's on the host's builder's mirror, for the platform it was recorded on
    (platform, else platform_of)"""
    keys = hosts.stored_keys(entry)
    if keys:
        distinct = {k for _, k in keys}
        if len(distinct) > 1:
            return None, "its stored keys differ: " + ", ".join(f"{w} {k}" for w, k in keys)
        return keys[0][1], keys[0][0]
    meta = entry.get("meta") or {}
    if not meta.get("sha"):
        return None, "it stores no key and its meta.json names no commit"
    tree = hosts.tree_key_at(hosts.builder_of(host), meta["sha"], platform or platform_of(entry, host))
    if not tree:
        return None, f"its commit {meta['sha']} is not in {hosts.builder_of(host)}'s mirror"
    moment = meta.get("moment")
    return tree + (hosts.recipe_hash(moment) if moment else ""), f"meta.json's commit {meta['sha']}"


def transfer(source, dest, name, part, files):
    """the files of the source's ~/BENCH/<name> streamed into the destination's ~/BENCH/<part> (tar): a Linux rig
    pulls from the source; bosgame's stream runs on the first hop (omarchy) into the VM, never through the Mac"""
    target = rt2_clips.rig_target(source)
    pack = f"tar -C ~/{BENCH}/{shlex.quote(name)} -cf - {' '.join(shlex.quote(f) for f in sorted(files))}"
    unpack = f"set -e; mkdir -p ~/{BENCH}/{part}; tar -xf - -C ~/{BENCH}/{part}"
    if not rt2_clips.windows(dest):
        result = subprocess.run(["ssh", "-o", "BatchMode=yes", rt2_clips.rig_target(dest), "bash", "-s"],
                                input=f"set -o pipefail\nssh -o BatchMode=yes {shlex.quote(target)} "
                                      f"{shlex.quote(pack)} | bash -c {shlex.quote(unpack)}\n",
                                text=True, capture_output=True)
    else:
        argv = rt2_clips.remote_argv(dest, unpack)
        first = argv[-2]
        source_side = pack if first == target else f"ssh -o BatchMode=yes {shlex.quote(target)} {shlex.quote(pack)}"
        argv = argv[:-1] + ["bash -c " + shlex.quote(f"set -o pipefail; {source_side} | {argv[-1]}")]
        result = subprocess.run(argv, stdin=subprocess.DEVNULL, text=True, capture_output=True)
    if result.returncode:
        raise SystemExit(f"rt2_bench: copying {name} from {source} to {dest} failed: "
                         f"{(result.stderr or result.stdout).strip()[-400:]}")


def free_gb(host):
    try:
        return int(ssh(host, "df -Pk ~ | tail -1 | awk '{print $4}'").strip()) / 1024 / 1024
    except (ValueError, SystemExit):
        return None


def copy(name, source, dest, register=True):
    """the recording ~/BENCH/<name> (a private one, or shared/<id>) copied from source to dest, checked (the
    module's doc); its name. Refused (SystemExit) and the part removed when anything differs"""
    if source == dest:
        raise SystemExit(f"rt2_bench: {name} is on {source} already (copy --from and --to are the same rig)")
    if rt2_clips.windows(source):
        raise SystemExit("rt2_bench: recordings are copied from a Linux rig (5900x, omarchy), not out of the VM")
    started = time.monotonic()
    src = listing(source, name)
    if "moment.hrpl" not in src["files"] or "meta.json" not in src["files"]:
        raise SystemExit(f"rt2_bench: {source} has no recording {name} (no moment.hrpl and meta.json in "
                         f"~/{BENCH}/{name})")
    entry = stored_entry(source, name)
    key, where = key_of_recording(source, entry)
    if not key:
        raise SystemExit(f"rt2_bench: REFUSED: {source}:{name}: {where}; a copy must carry the game side it was "
                         "made by")
    platform = platform_of(entry, source)
    record = {"copied_from": f"{source}:~/{BENCH}/{name}", "key": key, "key_from": where, "platform": platform,
              "header": list(src["header"] or ()), "files": {n: list(v) for n, v in src["files"].items()},
              "copied": time.strftime("%Y-%m-%d %H:%M")}
    there = listing(dest, name)
    if there["files"]:
        found = problems(src, there, key, hosts.stored_keys(stored_entry(dest, name)))
        if found:
            raise SystemExit(f"rt2_bench: REFUSED: {dest}:~/{BENCH}/{name} holds another recording ("
                             + "; ".join(found[:4]) + "); not overwritten")
        if there["copy"] is None:
            write_record(dest, name, record)
        say(f"rt2_bench: {dest} has {name} already, the same files as {source}'s (size and SHA-256 checked)")
        hosts.touch(dest, f"{BENCH}/{name}")
        return name
    size_gb = sum(s for s, _ in src["files"].values()) / 1024 ** 3
    free = free_gb(dest)
    floor = hosts.MIN_FREE_GB[dest]
    if free is not None and free - size_gb < floor:
        raise SystemExit(f"rt2_bench: {dest} has {free:.0f} GB free; {name} ({size_gb:.1f} GB) would leave under "
                         f"{floor} GB")
    parent, _, leaf = name.rpartition("/")
    part = f"{parent + '/' if parent else ''}.{leaf}.part-{os.getpid()}"
    say(f"rt2_bench: copying {name} ({size_gb:.1f} GB) from {source} to {dest}"
        + (" (through omarchy into the VM)" if rt2_clips.windows(dest) else ""))
    try:
        transfer(source, dest, name, part, src["files"])
        arrived = listing(dest, part)
        write_record(dest, part, record)
        arrived_entry = stored_entry(dest, part)
        found = problems(src, arrived, key, hosts.stored_keys(arrived_entry))
        if not found and not hosts.stored_keys({**arrived_entry, "copy": None}):
            # (a play-test's: its commit's key worked out again on the destination's builder, where it knows it,
            # for the platform it was recorded on)
            again, how = key_of_recording(dest, {**arrived_entry, "copy": None}, platform)
            if again and again != key:
                found.append(f"{how} gives game side {again} on {dest}, the source's {key}")
        if found:
            raise SystemExit(f"rt2_bench: REFUSED: the copy of {name} on {dest} is not {source}'s: "
                             + "; ".join(found[:4]) + " (removed)")
        ssh(dest, f"cd ~/{BENCH} && touch {shlex.quote(part)}/used && mv {shlex.quote(part)} {shlex.quote(name)}")
    finally:
        if ssh(dest, f"test -d ~/{BENCH}/{part} && echo left || true", check=False).strip() == "left":
            hosts.remove_folder(dest, f"{BENCH}/{part}")
    say(f"rt2_bench: copied {name} to {dest} in {time.monotonic() - started:.0f} s: {len(src['files'])} files, "
        f"sizes and SHA-256 checked, game side {key} ({where}, recorded on {platform}), stream "
        f"{(src['header'] or ('?', '?', '?'))[2]}")
    if register:
        note(dest, name, source, entry.get("meta") or {})
    if name.startswith("shared/"):
        hosts.collect(dest, keep=(name.split("/", 1)[1],))
    return name


def write_record(host, name, record):
    ssh(host, f"cat > ~/{BENCH}/{name}/{COPY_FILE} <<'EOF'\n{json.dumps(record)}\nEOF\n")


COPIES = "## Copies on other rigs (rt2_bench.py copy: same files, size and SHA-256 checked)"


def note(dest, name, source, meta):
    """a row in the hand-kept list on the Mac (~/dev/rt2-recordings.md): where the copy lives"""
    try:
        if not hosts.REGISTRY.exists():
            return
        text = hosts.REGISTRY.read_text()
        row = (f"| {name} | {dest} (copy of {source}'s) | {meta.get('size', '?')} | {meta.get('frame', '?')} | "
               f"{time.strftime('%Y-%m-%d %H:%M')} |\n")
        with hosts.REGISTRY.open("a") as f:
            if COPIES not in text:
                f.write(("" if text.endswith("\n") else "\n") + f"\n{COPIES}\n\n"
                        "| Name | Host | Size | Frame | Copied |\n|---|---|---|---|---|\n")
            f.write(row)
    except OSError:
        pass


def holders(name, hosts_probed):
    """the Linux rigs among hosts_probed (probe states) that hold the recording name (a private one or shared/<id>)"""
    rid = name.split("/", 1)[1] if name.startswith("shared/") else None
    return [s["host"] for s in hosts_probed if not rt2_clips.windows(s["host"]) and
            (rid in s["have"] if rid else name in s["named"])]


def classic_of(name):
    """the classic recording paired with name: <name>-classic, a shared one's <moment>-classic...@<key>"""
    rid = hosts.shared_name(name)
    if rid:
        moment, classic = hosts.parse_id(rid)[:2]
        return name if classic else f"shared/{moment}-classic{rid[len(moment):]}"
    return name if name.endswith("-classic") else name + "-classic"


def main(args):
    """rt2_bench.py copy: --name (and its -classic with --pair) from --from to --to"""
    if not args.name:
        raise SystemExit("rt2_bench: copy --name <recording> --from 5900x --to bosgame|omarchy")
    rid = hosts.shared_name(args.name)
    name = f"shared/{rid}" if rid else args.name
    names = [name] + ([classic_of(name)] if args.pair and classic_of(name) != name else [])
    for one in names:
        copy(one, args.source, args.to)
    return 0
