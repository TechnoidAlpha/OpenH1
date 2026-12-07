"""The lighting workbench's hosts and shared recordings (tools/rt2_bench.py's host and recording layers).

Shared recordings. A recording holds what the GAME did: the command stream the game sent to the renderer, as the
render thread's decoder played it (port/android/host/host_render_record.h). Everything downstream of that point is
the replay's: the Vulkan backend and the light pass's C (port/linux/vulkan, xgpu_spirv.c), its shaders (lt/*.glsl:
sent by run, or the build's own), the replay itself (port/tools/replay), and, once a recording carries LT_INPUTS,
the light list (lt_lights_build.c, rebuilt in the replay by --unit). So a recording is valid for every build whose
render side is the same, and one recording serves every helper:

    ~/goat-rig/rt2-bench/shared/<moment>[-classic][-at<s>][-s<settings>]@<key>/   (meta.json, manifest.json, used)

<key> is game_key(): a hash of the build's commit tree, every file but NOT_RENDER_SIDE's, and the platform (linux,
windows). The id's other parts are the recipe: the moment, --setting-off, --at and record's --set (the moment's own
staging, tools/rt2_clips.py's MOMENTS entry and settings, is hashed into the key too, as tools/ is left out).

The rule: a recording is refused only when it may no longer drive the replay faithfully, that is when the render
stream's format or what the game writes into it may have changed. So the key is the whole game side less an explicit
list of areas known not to touch the stream (NOT_RENDER_SIDE): the replay side (the shaders, the backend's C,
xgpu_spirv.c, the replay, lt_lights_build.c: a recording with LT_INPUTS is replayed with --unit, else the light list
plays as recorded), bots and AI, menus and their assets, audio, networking, saves, the tools and the docs. Anything
else re-keys, an unlisted new file included (correctness first: a stale recording must never replay), so a file that
mixes render code with other work keys: port_config.c (render settings' defaults beside everyone's), the game's
rasterizer and render code, d3d8_device.c, xgpu_stream*, the recorder, render_prepared.c, world_rt*, lt_lights.c,
lt_emitters.c, dynamic_lights*, the materials, the game's other assets. Not in the key (each host's own, so
recordings stay per host): the maps and the MCC import's data on the host.

One limit of the rule: the backend names the guest memory it reads (host_render_record_note), so a backend change
that reads guest memory it did not read before needs a new recording (the replay then fails to find it). Pass
`--name` to keep a private recording as before, or record with a new --set to get a new id.

record: a valid shared recording is reused (0 s); else recorded (into a part folder renamed when done; a second helper recording the same id waits for the
first). Afterwards the host's shared recordings are collected to its budget (MIN_FREE_GB, MAX_SHARED_GB): the least
recently used first, never one used in the last hour.

--host auto (verify, run, view, reference, terms, triage's default): each host probed at once (one ssh each): the
5900X only when its owner is not playing (checked again before every replay: rt2_bench.owner_check), bosgame only
with no game in the VM; its replays now (drawing or queued for goat-rig's 3 picture slots), a measuring run's lock,
whether it has the build and the recording (one a Linux rig holds is copied to it, the VM too, checked on arrival:
tools/rt2_bench_copy.py). The host taken is the one where the command should end soonest
(score(): an exact try's time alone on that GPU, longer for each replay sharing it as measured, times the command's
work, plus a copy or a build first).
"""

from __future__ import annotations

import concurrent.futures
import hashlib
import inspect
import json
import os
import re
import shlex
import subprocess
import sys
import time
from pathlib import Path

import rt2_clips

SHARED = "goat-rig/rt2-bench/shared"  # (under the rig's $HOME)
HOSTS = ("5900x", "omarchy", "bosgame")
AUTO_DEFAULT = ("verify", "run", "view", "reference", "terms", "triage")
# replays drawing at once per GPU: goat-rig's 3 picture slots (rt2_scorecard.remote_script); more wait for a slot
CAPS = {"5900x": 3, "omarchy": 3, "bosgame": 3}
MIN_FREE_GB = {"5900x": 60, "omarchy": 60, "bosgame": 15}
MAX_SHARED_GB = {"5900x": 40, "omarchy": 40, "bosgame": 12}
RECENT_SECONDS = 3600  # (a recording used within this is never collected)

# the denoiser: a recording made with DLSS Ray Reconstruction is replayed with it, never with ours (rt2_bench.py's
# denoiser_checked; a replay of a build without the DLSS add-on fell back to ours silently and was watched as RR)
RR_SAID = "denoised and upscaled by NVIDIA DLSS Ray Reconstruction"  # (the game's log: xgpu_vulkan_dlss.c)
DENOISER_ENV = "HALO_REPLAY_DENOISER"  # (the replay refuses to start on another: host_render_replay.c)


def denoiser_env(recorded):
    """the replay's own setting for a recording whose game drew with the recorded denoiser ("rr" or None)"""
    return [f"{DENOISER_ENV}=rr"] if recorded == "rr" else []


# what each command measures, which decides its denoiser on a recording the game drew with Ray Reconstruction:
# "picture", the denoised picture (it must be RR's, as the game showed it: the replay refuses another); "sample", the
# light upstream of any denoiser (the reference's and the terms' sample, triage's probes: our denoiser's views, which
# RR has none of), drawn with ours by design and said so. Any command not listed is a picture command; nothing a
# command is given changes its row
JOB_MEASURES = {"record": "picture", "verify": "picture", "run": "picture", "view": "picture",
                "reference": "sample", "terms": "sample", "triage": "sample"}
NO_DLSS = "HALO_VULKAN_NO_DLSS=1"  # (the replay's DLSS add-on not loaded: ours denoises)
OPT_OUT = f"{DENOISER_ENV}=ours"  # (ours on purpose, though the recording's game log says RR: host_render_replay.c)
ANY = f"{DENOISER_ENV}=any"  # (whatever the replay has: a classic recording, no light pass to denoise)
OURS_BY_DESIGN = "ours (by design: this job measures the undenoised sample)"


def job_denoiser(what, recorded):
    """the denoiser a command's replay must draw a recording with ("rr", "ours", or None: any) and the replay's own
    settings for it (JOB_MEASURES)"""
    if recorded != "rr":
        return None, []
    if JOB_MEASURES.get(what, "picture") == "sample":
        # (the replay itself refuses ours on a recording its game log says was RR's unless told: OPT_OUT)
        return "ours", [NO_DLSS, OPT_OUT]
    return "rr", denoiser_env("rr")


def job_denoiser_refusal(wanted, info):
    """why a replay may not serve a command that wants the denoiser wanted (job_denoiser's); None: it may"""
    if wanted == "ours":
        have = info.get("denoiser")
        if not have or not have.startswith("ours"):
            return (f"this job measures the undenoised sample, drawn with our denoiser's views; this replay has "
                    f"{have or 'no denoiser said'}")
        return None
    return denoiser_refusal(wanted, info)


def denoiser_refusal(wanted, info):
    """why a replay (its info reply) may not draw a recording whose game drew with the wanted denoiser (None: it
    may): a recording made with Ray Reconstruction needs a replay with it, never a silent fallback to ours"""
    if wanted != "rr":
        return None
    have = info.get("denoiser")
    if have is None:
        return ("the recording was made with DLSS Ray Reconstruction; this replay does not say its denoiser "
                f"(built before it did, or it did not start: {info.get('error', 'no denoiser in its info')})")
    if have != "rr":
        return f"the recording was made with DLSS Ray Reconstruction; this replay has {have}"
    return None

# what leaves a recording valid: the replay side (downstream of the recorder) and the game's known non-render areas.
# Every other file keys a recording, so a file nobody listed (a new render file among them) re-keys by default.
NOT_RENDER_SIDE = (
    # the replay side: rebuilt or re-run by the replay from the recording
    "port/linux/vulkan/*",  # the backend, the light pass's C and GLSL, the denoiser, DLSS (but see RENDER_SIDE_KEPT)
    "port/tools/replay/*",
    "port/linux/src/xgpu_spirv.*", "port/linux/src/xgpu_msl.*",  # (the backends' shader translation)
    "port/linux/game/lt_lights_build.c",  # (the light-list unit: rebuilt by the replay from LT_INPUTS)
    "port/linux/game/lt_sky_fill.h",  # (its sun/fill bound, which only it and the backend read)
    "port/assets/rt/materials.toml",  # (lt2's material table: embedded in the backend, xgpu_vulkan_lt2_materials_table.inc)
    # bots and AI
    "source/ai/*", "port/linux/game/bots*", "port/assets/bots/*",
    # menus and their assets
    "port/linux/game/menu_*", "port/linux/src/menu_*", "port/linux/include/menu_*", "port/linux/include/halo_menus.h",
    "port/assets/menus/*", "tools/port_settings.py",
    # audio
    "source/sound/*", "port/assets/sounds/*", "port/linux/src/dsound_*", "port/linux/src/acoustic.*",
    "port/linux/src/hrtf_sofa.*", "port/linux/src/voice_audio.*", "port/linux/game/acoustic_game.c",
    "port/linux/game/hit_sounds.*", "port/linux/game/mod_sounds.c", "port/linux/game/mcc_audio.c",
    "port/linux/game/mcc_vorbis.*", "port/linux/game/royale_audio.*", "port/linux/game/coop_sound_sync.*",
    "port/third_party/opus/*", "port/third_party/libvorbis/*", "port/third_party/libogg/*",
    "port/third_party/celt/*", "port/third_party/stb_vorbis/*",
    # networking
    "source/networking/*", "port/linux/game/network_*", "port/linux/game/matchmaking.*",
    "port/linux/game/mcc_network.*", "port/linux/game/mcc_load_network*", "port/linux/game/server_*",
    "port/linux/src/p2p*", "port/linux/src/posix_net.c", "port/linux/src/posix_server.*", "port/linux/src/server_*",
    "port/linux/src/xnet.c", "port/linux/src/master_list.*", "port/assets/network/*", "port/assets/server_ui/*",
    "port/third_party/miniupnpc/*", "port/third_party/kcp/*",
    # saves
    "source/saved games/*", "port/linux/src/saved_game_*", "port/linux/game/checkpoint_history.*",
    "port/linux/game/mcc_checkpoint.*",
    # tools and docs (the moment's staging, tools/rt2_clips.py, is hashed into the key apart: recipe_hash)
    "tools/*", "docs/*", "website/*", ".github/*", "*.md",
)
RENDER_SIDE_KEPT = (  # (in port/linux/vulkan, yet the game's: the window's guest and host halves, the imports)
    "port/linux/vulkan/guest_vulkan.c", "port/linux/vulkan/host_vulkan.c", "port/linux/vulkan/host_imports.list",
)


def say(*words):
    print(*words, file=sys.stderr, flush=True)


# ---------- the recording's key

def game_key(tree, platform, excluded, kept):
    """the render side's hash: `git ls-tree -r` lines ("<mode> <type> <object>\\t<path>"), those whose path is
    excluded (and not kept) left out, and the platform; 12 hex digits (its source runs on the rigs: KEY_SCRIPT)"""
    import fnmatch as _fnmatch
    import hashlib as _hashlib
    digest = _hashlib.sha256(f"platform {platform}\n".encode())
    for line in sorted(line for line in tree.splitlines() if "\t" in line):
        path = line.split("\t", 1)[1]
        if any(_fnmatch.fnmatchcase(path, p) for p in excluded) and path not in kept:
            continue
        digest.update(line.encode() + b"\n")
    return digest.hexdigest()[:12]


def recipe_hash(moment, clips=rt2_clips):
    """the moment's staging (rt2_clips.py's entry and its settings, both sides): in the key, as rt2_clips.py is
    excluded from the tree's part"""
    if moment not in clips.MOMENTS:
        raise SystemExit(f"rt2_bench: no moment {moment} in this checkout's tools/rt2_clips.py")
    entry = clips.MOMENTS[moment]
    text = json.dumps([repr(entry), clips.settings(moment, True), clips.settings(moment, False),
                       clips.SIZE, clips.FPS], sort_keys=True)
    return hashlib.sha256(text.encode()).hexdigest()[:8]


def sets_hash(sets):
    """record's --set in a shared recording's name: the hash of the settings (any order), None for none"""
    return hashlib.sha256("\n".join(sorted(sets)).encode()).hexdigest()[:8] if sets else None


def shared_id(moment, key, setting_off=False, at=None, sets=(), any_sets=None):
    """the shared recording's folder name: the moment, the recipe's parts that differ from the default, @key.
    any_sets (a query's, not a folder's): any record --set, the one whose hash is any_sets ("" none) preferred"""
    end = rt2_clips.MOMENTS[moment][2] if moment in rt2_clips.MOMENTS else None
    parts = [moment]
    if setting_off:
        parts.append("classic")
    if at == ANY_AT:
        parts.append("at" + ANY_AT)
    elif at is not None and (end is None or float(at) != float(end)):
        parts.append(f"at{float(at):g}")
    if any_sets is not None:
        parts.append("s" + ANY_SETS + any_sets)
    elif sets:
        parts.append("s" + sets_hash(sets))
    return "-".join(parts) + "@" + key


def platform_of(host):
    return "windows" if rt2_clips.windows(host) else "linux"


def builder_of(host):
    return rt2_clips.WINDOWS_BUILDER if rt2_clips.windows(host) else host


def tree_of(host, ref):
    # (goat-rig's worktree name, rt2_scorecard.build_folder: not imported, it needs numpy): a commit's "sha-" and its
    # first 10 hex digits, a branch's name with each run of other characters a "-"
    if re.fullmatch(r"[0-9a-f]{10,40}", ref):
        name = "sha-" + ref[:10]
    else:
        name = re.sub(r"[^A-Za-z0-9._-]+", "-", ref).strip("-") or "unnamed"
    return name + (".win" if rt2_clips.windows(host) else "")


ROOT = Path(__file__).resolve().parent.parent


def whole_sha(ref, hosts=("5900x", "omarchy")):
    """a commit given by a short sha (7 to 39 hex digits) as its whole sha, so that every name of a commit finds the
    same goat-rig tree (goat-rig build names a commit's tree sha-<its first 10 hex digits> whatever was typed: a
    short sha's tree_of would look for another); this checkout's git first, else a rig's mirror; a branch of that
    name (origin's) stays a branch, as goat-rig build resolves it. Anything else unchanged"""
    if not re.fullmatch(r"[0-9a-f]{7,39}", ref or ""):
        return ref

    def local(name):
        return subprocess.run(["git", "rev-parse", "--verify", "--quiet", f"{name}^{{commit}}"], cwd=ROOT,
                              capture_output=True, text=True).stdout.strip()
    if local(f"refs/remotes/origin/{ref}"):
        return ref
    found = local(ref)
    for host in ([] if found else hosts):
        from rt2_bench import ssh
        found = ssh(host, f"git -C ~/goat-rig/repo.git rev-parse --verify --quiet '{ref}^{{commit}}'",
                    check=False).strip()
        if found:
            break
    if not re.fullmatch(r"[0-9a-f]{40}", found):
        raise SystemExit(f"rt2_bench: {ref}: no such commit here or in a rig's mirror (git fetch, or give a branch)")
    say(f"rt2_bench: {ref} is the commit {found} (goat-rig's tree sha-{found[:10]})")
    return found


KEY_SCRIPT = """
import json, sys
tree = sys.stdin.read()
{source}
print(game_key(tree, {platform!r}, {excluded!r}, {kept!r}))
"""


def key_command(host, ref, mirror=False, platform=None):
    """a bash line printing '<sha> <key>' for the ref's build worktree (on the host's builder), or nothing; mirror:
    the ref's commit in the host's mirror instead (a guess for a ref not built there: goat-rig build fetches
    first); platform: the key for another platform's game than the host's (a recording copied from another rig)"""
    source = inspect.getsource(game_key)
    script = KEY_SCRIPT.format(source=source, platform=platform or platform_of(host), excluded=NOT_RENDER_SIDE,
                               kept=RENDER_SIDE_KEPT)
    if mirror:
        git = "git -C ~/goat-rig/repo.git"
        names = " ".join(shlex.quote(n) for n in (f"refs/heads/{ref}", f"refs/remotes/origin/{ref}", ref))
        return (f"c=; for n in {names}; do c=$({git} rev-parse --verify -q \"$n^{{commit}}\") && break; done; "
                f"if [ -n \"$c\" ]; then echo \"${{c:0:9}} $({git} ls-tree -r $c | "
                f"python3 -c {shlex.quote(script)})\"; fi")
    tree = f"~/goat-rig/builds/{tree_of(host, ref)}"
    return (f"if git -C {tree} rev-parse HEAD >/dev/null 2>&1; then "
            f"echo \"$(git -C {tree} rev-parse --short HEAD) $(git -C {tree} ls-tree -r HEAD | "
            f"python3 -c {shlex.quote(script)})\"; fi")


def replay_from_command(host, ref):
    """a bash line printing '<commit the ref's replay was built from> <the ref's commit in the mirror>' (each '-'
    when unknown) on the host's builder: the commit from goat-rig build's stamp (<binary>.built-from), unknown when
    there is none or the binary is newer than it (built some other way); the ref's commit as goat-rig build resolves
    it (GitHub's branch as last fetched, then one pushed to the mirror, then a sha)"""
    binary = "build/windows/halo_replay.exe" if rt2_clips.windows(host) else "build/linux_x86_64/halo_replay"
    replay = f"~/goat-rig/builds/{tree_of(host, ref)}/{binary}"
    names = " ".join(shlex.quote(n) for n in (f"refs/remotes/origin/{ref}", f"refs/heads/{ref}",
                                               f"refs/remotes/{ref}", ref))
    return (f"(r={replay}; f=-; if [ -f \"$r.built-from\" ] && [ -e \"$r\" ] && ! [ \"$r\" -nt \"$r.built-from\" ]; "
            f"then f=$(head -c 40 \"$r.built-from\"); fi; c=-; for n in {names}; do "
            f"x=$(git -C ~/goat-rig/repo.git rev-parse --verify -q \"$n^{{commit}}\" 2>/dev/null) && {{ c=$x; break; }}; "
            f"done; echo \"$f $c\")")


def replay_fresh(built_from, wanted):
    """whether a replay built from built_from is the ref's (wanted: the ref's commit); unknown either way is not"""
    return built_from not in (None, "", "-") and built_from == wanted


def key_of(host, ref, recipe, platform=None):
    """(sha, key) of the ref as built for the host; the key the recording's game side and the moment's staging;
    platform: the same tree's key for another platform's game (a recording copied from a rig of that platform)"""
    from rt2_bench import ssh
    builder = builder_of(host)
    line = (ssh(builder, key_command(host, ref, platform=platform)) if not rt2_clips.windows(builder) else ""
            ).strip()
    if not line:
        raise SystemExit(f"rt2_bench: {ref} is not built for {host} (no worktree on {builder})")
    sha, key = line.split()
    return sha, f"{key}{recipe}"


# ---------- the shared folder on a host

def manifest_list(host):
    """the host's shared recordings: {id: {"manifest": ..., "mb": size, "age": seconds since last used}}"""
    from rt2_bench import ssh
    script = (f"mkdir -p ~/{SHARED}; cd ~/{SHARED}; now=$(date +%s); for d in */; do d=${{d%/}}; "
              "[ -f \"$d/meta.json\" ] || continue; u=$(stat -c %Y \"$d/used\" 2>/dev/null || stat -c %Y \"$d\"); "
              "echo \"R $d $(du -sm \"$d\" | cut -f1) $((now-u))\"; "
              "echo \"M $(tr -d '\\n\\r' < \"$d/manifest.json\" 2>/dev/null)\"; done; "
              "echo \"F $(df -Pk ~ | tail -1 | awk '{print $4}')\"")
    found, free_kb = {}, 0
    last = None
    for line in ssh(host, script).splitlines():
        if line.startswith("R "):
            _, name, mb, age = line.split()
            last = found[name] = {"mb": int(mb), "age": int(age), "manifest": {}}
        elif line.startswith("M ") and last is not None and line[2:].strip():
            try:
                last["manifest"] = json.loads(line[2:])
            except json.JSONDecodeError:
                pass
        elif line.startswith("F "):
            free_kb = int(line.split()[1] or 0)
    return found, free_kb / 1024 / 1024


def touch(host, folder):
    from rt2_bench import ssh
    ssh(host, f"touch ~/{folder}/used", check=False)


def remove_folder(host, folder):
    """a recording's folder removed (in the VM its data folder's junctions first: rm -rf would follow them)"""
    from rt2_bench import ssh
    unlink = rt2_clips.windows_unlink(f"{folder}/data") + "; " if rt2_clips.windows(host) else ""
    ssh(host, f"{unlink}rm -rf ~/{folder}", check=False)


def collect(host, keep=()):
    """the host's shared recordings collected to its budget: least recently used first, never one used within
    RECENT_SECONDS nor one in keep; stale part folders and verify folders over a day old too"""
    from rt2_bench import ssh
    ssh(host, f"cd ~/{SHARED} 2>/dev/null && find . -maxdepth 1 -name '.*.part-*' -mmin +1440 -print0 | "
              "xargs -0r rm -rf; find . -mindepth 2 -maxdepth 2 -name 'verify-*' -mmin +1440 -print0 | "
              "xargs -0r rm -rf; true", check=False)
    found, free_gb = manifest_list(host)
    total = sum(r["mb"] for r in found.values()) / 1024
    removed = []
    for name, r in sorted(found.items(), key=lambda kv: -kv[1]["age"]):
        if free_gb >= MIN_FREE_GB[host] and total <= MAX_SHARED_GB[host]:
            break
        if r["age"] < RECENT_SECONDS or name in keep:
            continue
        remove_folder(host, f"{SHARED}/{name}")
        free_gb += r["mb"] / 1024
        total -= r["mb"] / 1024
        removed.append(name)
    if removed:
        say(f"rt2_bench: {host}: collected {len(removed)} old shared recordings ({', '.join(removed)}); "
            f"{free_gb:.0f} GB free, {total:.1f} GB shared")
    return removed


# ---------- record: reuse, copy or record

def wanted_id(args, key):
    return shared_id(args.moment, key, args.setting_off, args.at, args.set)


REGISTRY = Path.home() / "dev" / "rt2-recordings.md"  # (the hand-kept list on the Mac: a row added per recording)


ANY_AT = "*"  # (shared_id's at for a query: any end second)
ANY_SETS = "*"  # (a query's settings flag "s*<hash>": any record --set, <hash>'s first; parse_id's sets "*<hash>")


def parse_id(name):
    """a shared folder's name: (moment, classic, at or None, the settings' hash or None, key, generation), or None"""
    m = re.fullmatch(r"([A-Za-z0-9_]+)((?:-[a-z]+[^-@~]*)*)@([0-9A-Za-z]+)(?:~(\d+))?", name)
    if not m:
        return None
    moment, flags, key, gen = m.group(1), m.group(2), m.group(3), int(m.group(4) or 1)
    classic, at, sets = False, None, None
    for flag in [f for f in flags.split("-") if f]:
        if flag == "classic":
            classic = True
        elif flag.startswith("at"):
            at = flag[2:]
        elif flag.startswith("s"):
            sets = flag[1:]
    return moment, classic, at, sets, key, gen


def shared_name(name):
    """the shared recording a --name (or triage --classic) names, "<id>" or "shared/<id>" (its folder under
    SHARED: a moment's own, a -classic one), else None (a private recording's folder)"""
    if not name:
        return None
    rid = name[len("shared/"):] if name.startswith("shared/") else name
    return rid if "/" not in rid and parse_id(rid) else None


def generation(name, rid):
    """name's generation when it is a recording rid asks for (rid's at "*": any end second), else 0"""
    a, b = parse_id(name), parse_id(rid)
    if not a or not b or a[:2] != b[:2] or a[4] != b[4]:
        return 0
    if not (b[3] or "").startswith(ANY_SETS) and a[3] != b[3]:
        return 0
    if b[2] != ANY_AT and a[2] != b[2]:
        return 0
    return a[5]


def preferred_sets(rid):
    """a query's preferred settings hash ("s*<hash>"), else None (a folder's name, or no preference)"""
    sets = (parse_id(rid) or (None,) * 4)[3] or ""
    return sets[len(ANY_SETS):] or None if sets.startswith(ANY_SETS) else None


def newest(names, rid):
    """the recording among names that rid asks for: (any record --set asked) the one recorded with the preferred
    settings, then one recorded with none, then another; the moment's own end before another (any end second
    asked); then the newest generation (a --force-new recording supersedes the one before), or None"""
    want = preferred_sets(rid)

    def rank(name):
        sets = parse_id(name)[3]
        return 2 if want and sets == want else 1 if sets is None else 0
    found = [((rank(n), parse_id(n)[2] is None, generation(n, rid)), n) for n in names if generation(n, rid)]
    return max(found)[1] if found else None


def ambiguous(names, rid):
    """where rid takes any record --set and names hold neither the preferred one nor one recorded without: the
    newest of each settings variant when there is more than one (which to use is the caller's to say), else []"""
    b = parse_id(rid)
    if not b or not (b[3] or "").startswith(ANY_SETS):
        return []
    want = preferred_sets(rid)
    variants = {parse_id(n)[3] for n in names if generation(n, rid)}
    if None in variants or (want and want in variants) or len(variants) < 2:
        return []
    return sorted(newest([n for n in names if parse_id(n)[3] == v], rid) for v in variants)


def everywhere(platform, hosts=HOSTS):
    """each host's shared recordings, probed at once: {host: (found, free_gb)} (an unreachable host left out)"""
    def one(host):
        try:
            return host, manifest_list(host)
        except SystemExit:
            return host, None
    with concurrent.futures.ThreadPoolExecutor(max_workers=len(hosts)) as pool:
        return {h: r for h, r in pool.map(one, [h for h in hosts if platform_of(h) == platform]) if r}


def record(args, record_fn, build_fn):
    """rt2_bench record without --name: REFUSED when a valid shared recording of the moment exists on any host of
    the platform (it says which: run/view/reference/terms/triage find it by --moment, copying it to the host they
    choose); else recorded once, into the shared folder, and listed (the host's records.log, rt2-recordings.md).
    --force-new REASON records a new generation anyway (rid~N, which supersedes the one before), the reason logged"""
    from rt2_bench import ssh, owner_check
    if args.host in (None, "auto"):
        args.host = "omarchy"
    started = time.monotonic()
    owner_check(args.host)
    build_fn(args.host, args.build)
    sha, key = key_of(args.host, args.build, recipe_hash(args.moment))
    rid = wanted_id(args, key)
    found = everywhere(platform_of(args.host))
    existing = [(h, newest(f, rid), f) for h, (f, _) in found.items() if newest(f, rid)]
    if not existing and args.at is None:
        # (no --at: a recording of the moment to another second counts too; --at S records to S)
        loose = shared_id(args.moment, key, args.setting_off, ANY_AT, args.set)
        existing = [(h, newest(f, loose), f) for h, (f, _) in found.items() if newest(f, loose)]
    if existing and not args.force_new:
        # (refused: the recording this would make is there already)
        for host, name, f in existing:
            m = f[name]["manifest"]
            say(f"rt2_bench: NOT RECORDED: the moment is recorded for this game side already: {host}:~/{SHARED}/"
                f"{name} (recorded {m.get('created', '?')} by {m.get('build', '?')} {m.get('sha', '?')})")
        here = [n for h, n, _ in existing if h == args.host]
        if args.name and here:
            alias(args.host, args.name, newest(here, rid))
        say(f"rt2_bench: use it: rt2_bench.py run|view|reference|terms|triage --moment {args.moment} --build "
            f"{args.build} (found by --moment, copied to the host chosen). Only a change to the game's side makes "
            "a new one (tools/rt2_bench_hosts.py's doc); else --force-new REASON")
        return 0
    if existing:
        top = max(parse_id(name)[5] for _, name, _ in existing if generation(name, rid)) if any(
            generation(name, rid) for _, name, _ in existing) else 0
        rid_new = f"{rid}~{top + 1}"
        say(f"rt2_bench: --force-new ({args.force_new}): recording {rid_new}, superseding "
            + ", ".join(f"{h}:{n}" for h, n, _ in existing))
    else:
        rid_new = rid
    folder = f"{SHARED}/{rid_new}"
    lock = f"{SHARED}/.{rid}.lock"
    if ssh(args.host, f"mkdir -p ~/{SHARED}; find ~/{lock} -maxdepth 0 -mmin +30 -exec rm -rf {{}} + 2>/dev/null; "
                      f"mkdir ~/{lock} 2>/dev/null && echo mine || echo taken").strip() != "mine":
        say(f"rt2_bench: {rid} is being recorded on {args.host} by another helper now; NOT RECORDED again. Wait "
            f"for it, then run with --moment {args.moment}")
        return 0
    part = f".{rid}.part-{int(time.time())}"
    name = args.name
    try:
        args.name = f"shared/{part}"
        code = record_fn(args)
        if code:
            return code
        manifest = {"id": rid_new, "key": key, "platform": platform_of(args.host), "moment": args.moment,
                    "setting_off": bool(args.setting_off), "at": args.at, "set": list(args.set),
                    "build": args.build, "sha": sha, "made_on": args.host,
                    "created": time.strftime("%Y-%m-%d %H:%M"), "reason": args.force_new or "first for its key"}
        ssh(args.host, f"cat > ~/{SHARED}/{part}/manifest.json <<'EOF'\n{json.dumps(manifest)}\nEOF\n"
                       f"touch ~/{SHARED}/{part}/used && mv ~/{SHARED}/{part} ~/{folder} && "
                       f"echo {shlex.quote(json.dumps(manifest))} >> ~/{SHARED}/records.log")
        say(f"rt2_bench: the shared recording {args.host}:~/{folder} (every helper's on this game side)")
        listed(args.host, manifest)
        if name:
            alias(args.host, name, rid_new)
    finally:
        args.name = name
        ssh(args.host, f"rm -rf ~/{lock}", check=False)
        if ssh(args.host, f"test -d ~/{SHARED}/{part} && echo left || true", check=False).strip() == "left":
            remove_folder(args.host, f"{SHARED}/{part}")
    collect(args.host, keep=(rid_new,))
    say(f"rt2_bench: {time.monotonic() - started:.0f} s")
    return 0


def alias(host, name, rid):
    """--name kept working: ~/goat-rig/rt2-bench/<name> a link to the shared recording (a Linux rig's; in the VM
    the shared folder's own name is used), unless a folder of that name is there"""
    from rt2_bench import ssh
    if rt2_clips.windows(host):
        say(f"rt2_bench: in the VM, --name {name}: use --moment (the shared recording shared/{rid})")
        return
    left = ssh(host, f"cd ~/goat-rig/rt2-bench && if [ -e {shlex.quote(name)} ] && [ ! -L {shlex.quote(name)} ]; "
                     f"then echo taken; else ln -sfn shared/{shlex.quote(rid)} {shlex.quote(name)}; fi").strip()
    if left == "taken":
        say(f"rt2_bench: ~/goat-rig/rt2-bench/{name} is another folder; use --moment (shared/{rid})")
    else:
        say(f"rt2_bench: --name {name} is the shared recording shared/{rid} on {host}")


def listed(host, m):
    """a row for the new recording in the hand-kept list on the Mac (rt2-recordings.md), when it is there"""
    try:
        if REGISTRY.exists():
            with REGISTRY.open("a") as f:
                f.write(f"| {m['moment']} ({'classic' if m['setting_off'] else 'on'}) | {host} | shared/{m['id']} | "
                        f"{m['build']} {m['sha']} | shared, by rt2_bench record {m['created']}; "
                        f"{m['reason']} |\n")
    except OSError:
        pass


def copy(source, dest, name):
    """a recording (a private one's name under rt2-bench, or shared/<id>) copied from a Linux rig to another rig or
    into the VM, its files' sizes and hashes, header and key checked on arrival (tools/rt2_bench_copy.py)"""
    import rt2_bench_copy
    return rt2_bench_copy.copy(name, source, dest)


# ---------- the hosts: probed, chosen

def probe_script(host, refs):
    """one bash script: the host's replays, GPU load and lock, owner, builds and shared recordings"""
    lines = [f"mkdir -p ~/{SHARED}"]
    if rt2_clips.windows(host):
        lines += ["echo \"replays $(tasklist //NH //FO CSV | grep -ic '^\\\"halo_replay')\"",
                  f"echo \"game $({rt2_clips.WINDOWS_GAME_RUNNING} | head -1 | tr -d '\\r\\n')\"",
                  "echo \"util $(nvidia-smi --query-gpu=utilization.gpu --format=csv,noheader,nounits "
                  "2>/dev/null | head -1 | tr -d '\\r ')\""]
        for ref in refs:
            lines.append(f"test -f ~/{rt2_clips_replay(host, ref)} && echo \"built {ref}\"")
            # (the commit of the replay copied into the VM: its stamp copied with it)
            lines.append(f"echo \"copied {ref} $(head -c 40 ~/{rt2_clips_replay(host, ref)}.built-from 2>/dev/null "
                         f"|| echo -)\"")
    else:
        # (the replays drawing (argv0 halo_replay) or queued for one of the GPU's 3 picture slots: each replay's
        # outermost script once, its wrappers not counted again; the larger of the two counts)
        lines += ["echo \"replays $(ps -eo pid=,ppid=,args= | awk '{a=$0; sub(/^ *[0-9]+ +[0-9]+ +/, \"\", a)} "
                  "a ~ /^[^ ]*halo_replay( |$)/ {n++; next} a ~ /halo_replay/ && a ~ /gpu-shared/ {w[$1]=$2} "
                  "END {for (p in w) if (!(w[p] in w)) o++; print (o > n ? o : n) + 0}')\"",
                  f"echo \"game $(pgrep -fa \"{rt2_clips.OWNER_GAME}\" | head -1)\"",
                  "u=$(nvidia-smi --query-gpu=utilization.gpu --format=csv,noheader,nounits 2>/dev/null | head -1);"
                  " [ -n \"$u\" ] || u=$(cat /sys/class/drm/card*/device/gpu_busy_percent 2>/dev/null | sort -n | "
                  "tail -1); echo \"util $u\"",
                  "flock -n -s ~/goat-rig/locks/gpu.lock true 2>/dev/null && echo 'lock free' || echo 'lock held'",
                  # (rt2_bench.py run's kept replays: idle ones draw nothing, busy ones serve a run)
                  "for j in ~/goat-rig/rt2-bench/keep/*.json; do [ -S \"${j%.json}.sock\" ] || continue; b=idle; "
                  "[ -e \"${j%.json}.busy\" ] && b=busy; echo \"kept $b $(cat \"$j\")\"; done"]
        for ref in refs:
            lines.append(f"echo \"from {ref} $( {replay_from_command(host, ref)})\"")
            lines.append(f"if test -x ~/{rt2_clips_replay(host, ref)}; then echo \"built {ref}\"; "
                         f"echo \"key {ref} $({key_command(host, ref)})\"; "
                         f"else echo \"key {ref} $({key_command(host, ref, mirror=True)})\"; fi")
    lines.append(f"cd ~/{SHARED} && for d in *@*/; do [ -f \"$d/manifest.json\" ] && echo \"have ${{d%/}}\"; "
                 "done; cd ~/goat-rig/rt2-bench && for d in */; do [ -f \"$d/meta.json\" ] && echo \"named ${d%/}\";"
                 " done; true")
    return "\n".join(lines) + "\n"


def rt2_clips_replay(host, ref):
    from rt2_bench import replay_path
    return replay_path(host, ref)


def probe(host, refs):
    """the host's state for choose(): replays, util, game, lock, built refs, keys, have (shared ids), named"""
    from rt2_bench import ssh
    state = {"host": host, "replays": 0, "util": 0.0, "game": "", "lock": "free", "built": set(), "keys": {},
             "lkeys": {},
             "have": set(), "named": set(), "kept": [], "from": {}, "copied": {}, "error": None}
    try:
        text = ssh(host, probe_script(host, refs))
        if rt2_clips.windows(host):
            # (the Windows builds' keys: their worktrees are on the builder)
            # (and the same tree's Linux key: a Linux rig's shared recording of it, copied into the VM, serves too)
            keys = ssh(builder_of(host), "\n".join(f"echo \"key {ref} $({key_command(host, ref)})\"\n"
                                                    f"echo \"lkey {ref} $({key_command(host, ref, platform='linux')})\"\n"
                                                    f"echo \"from {ref} $( {replay_from_command(host, ref)})\""
                                                    for ref in refs))
            text += "\n" + keys
    except (SystemExit, OSError) as error:
        state["error"] = str(error)[-200:]
        return state
    for line in text.splitlines():
        word, _, rest = line.strip().partition(" ")
        if word == "replays":
            state["replays"] = int(rest or 0)
        elif word == "util":
            try:
                state["util"] = float(rest)
            except ValueError:
                pass
        elif word == "game":
            state["game"] = rest.strip()
        elif word == "lock":
            state["lock"] = rest.strip()
        elif word == "built":
            state["built"].add(rest.strip())
        elif word in ("key", "lkey"):
            ref, _, value = rest.partition(" ")
            if value.split():
                state["keys" if word == "key" else "lkeys"][ref] = tuple(value.split()[:2])
        elif word == "from":
            ref, _, value = rest.partition(" ")
            words = value.split()
            if len(words) == 2:
                state["from"][ref] = tuple(words)
        elif word == "copied":
            ref, _, value = rest.partition(" ")
            state["copied"][ref] = value.strip() or "-"
        elif word == "have":
            state["have"].add(rest.strip())
        elif word == "named":
            state["named"].add(rest.strip())
        elif word == "kept":
            busy, _, info = rest.partition(" ")
            try:
                state["kept"].append({**json.loads(info), "busy": busy == "busy"})
            except ValueError:
                pass
    # (a replay built from another commit than its ref's, or from one unknown, is not built: it is built again)
    for ref, copied in state["copied"].items():
        if ref in state["from"]:
            state["from"][ref] = (copied, state["from"][ref][1])
    for ref in refs:
        if not replay_fresh(*state["from"].get(ref, (None, None))):
            state["built"].discard(ref)
    # (an idle kept replay is no load)
    state["replays"] = max(0, state["replays"] - sum(1 for k in state["kept"] if not k["busy"]))
    return state


def score(state, needs, work=1):
    """the seconds the command is expected to take there (lower is better): an exact try's time on the host's GPU
    alone and its start (ALONE, OVERHEAD), longer by SLOWER for each replay sharing the GPU (measured), times the
    command's work in tries (WORK), plus what must be done
    first (its replay built, BUILD_SECONDS; each recording copied from another rig, COPY_SECONDS) and a measuring
    run's lock (LOCK_SECONDS). None: not eligible (its owner playing, a game in the VM, unreachable, or a
    recording it lacks and cannot be given)"""
    host = state["host"]
    if state["error"] or state["game"]:
        return None
    # (run: a replay kept there for this build and recording, its checkpoint a try's couple of seconds away)
    s = WARM_SECONDS + OVERHEAD[host] if state.get("warm") else \
        (ALONE[host] + OVERHEAD[host]) * (1 + SLOWER[host] * state["replays"]) * work
    if state["lock"] == "held":
        s += LOCK_SECONDS
    for need in needs:
        if need in state["ready"]:
            continue
        if need[0] == "built":
            s += BUILD_SECONDS
        elif need[0] in ("shared", "shared-named", "named") and need[1] != "?" and state["copyable"].get(need):
            s += COPY_SECONDS[host]
        else:
            return None  # (a recording it cannot be given, or no guess of its key: not sent there on spec)
    return s


# measured 2026-11-28 on a50_shields (1300-1380 frames, every frame whole): one exact try alone on each GPU (its
# replay's seconds), the hops' and start's seconds besides, and how much longer a try takes for each replay beside it
# (omarchy: 3 at once 118 s each, 6 at once 106 s then 204 s, the 3 picture slots: its throughput stays one try's;
# the 4090: 6 tries 4 s apart 14-24 s each; the VM: 2 at once 33 s each)
ALONE = {"5900x": 9.3, "omarchy": 35.0, "bosgame": 19.7}
OVERHEAD = {"5900x": 2.0, "omarchy": 3.0, "bosgame": 8.0}
SLOWER = {"5900x": 0.4, "omarchy": 1.2, "bosgame": 0.7}
COPY_SECONDS = {"5900x": 50.0, "omarchy": 50.0, "bosgame": 110.0}  # (1.8 GB rig to rig: 50 s measured 5900X to
# omarchy; 2.0 GB from the 5900X into the VM through omarchy and its host, hashed at both ends: 106 s measured)
BUILD_SECONDS = 30.0  # (the replay built warm)
LOCK_SECONDS = 60.0
WARM_SECONDS = 3.0  # (run, a kept replay's try from its checkpoint)
# a command's work in exact tries (run --watch: a session of tries)
WORK = {"run": 1, "view": 1, "verify": 4, "reference": 6, "terms": 12, "triage": 15}


def why(state):
    if state["error"]:
        return "unreachable: " + state["error"][-80:]
    if state["game"]:
        return ("a game in the VM: " if rt2_clips.windows(state["host"]) else "its owner is playing: ") + \
            state["game"][:60]
    return "lacks " + ", ".join(n[1] for n in state["needs"] if n not in state["ready"] and n[0] != "built") + \
        " and no Linux rig holds it to copy"


def holds(other, need, state):
    """whether the probed rig other holds what need asks of state's host: that very shared folder (shared-named),
    a private folder (named), or a generation of a shared id (shared: in the VM, of the id a Linux rig records for
    the same tree, state["alt"])"""
    if need[0] == "shared-named":
        return need[1] in other["have"]
    if need[0] == "named":
        return need[1] in other["named"]
    if need[0] == "shared" and need[1] != "?":
        return bool(newest(other["have"], state.get("alt", {}).get(need[1], need[1])))
    return False


def choose(hosts, needs_of, describe=True, work=1):
    """the least-busy eligible host: (host, its state, the states of all); needs_of(state) gives what the command
    needs on it and which of those it has (sets state['ready'], state['copyable'])"""
    with concurrent.futures.ThreadPoolExecutor(max_workers=len(hosts)) as pool:
        states = list(pool.map(lambda h: probe(h, needs_of(None)), hosts))
    for state in states:
        state["needs"], state["ready"] = needs_of(state)
    scored = []
    for state in states:
        # (what another Linux rig holds can be copied here, the VM included: tools/rt2_bench_copy.py)
        state["copyable"] = {need: True for need in state["needs"] if any(
            o["host"] != state["host"] and not rt2_clips.windows(o["host"]) and holds(o, need, state)
            for o in states)}
        state["score"] = score(state, state["needs"], work)
        if state["score"] is not None:
            scored.append(state)
    if describe:
        say("rt2_bench: hosts: " + "; ".join(
            f"{s['host']} " + (f"not eligible ({why(s)})"
                               if s["score"] is None else
                               f"{s['replays']}/{CAPS[s['host']]} replays, GPU {s['util']:.0f}%"
                               f"{', lock held' if s['lock'] == 'held' else ''}"
                               f"{'' if all(n in s['ready'] for n in s['needs']) else ', ' + ', '.join(n[0] + ' missing' for n in s['needs'] if n not in s['ready'])}"
                               f" (about {s['score']:.0f} s)") for s in states))
    if not scored:
        raise SystemExit("rt2_bench: no host is eligible now: " + "; ".join(f"{s['host']} {why(s)}" for s in
                                                                         states) +
                         ". A recording no Linux rig has: record it once (rt2_bench.py record --moment ... --build "
                         "...); one a rig has is copied to the rig chosen (rt2_bench.py copy)")
    best = min(scored, key=lambda s: (s["score"], HOSTS.index(s["host"])))
    return best["host"], best, states


# ---------- resolving a command's host and recordings

def needs_for(args):
    """the function choose() asks: the refs to probe (state None), else (needs, ready) for the host's state. A need
    is ("built", ref), ("named", name), ("shared", base id: any generation) or ("shared-named", id: a shared
    recording --name or triage --classic names, that very folder)"""

    def needs_of(state):
        if state is None:
            return [args.build]
        needs, ready = [("built", args.build)], set()
        if args.build in state["built"]:
            ready.add(("built", args.build))
        names = [args.name] if args.name else []
        if args.what == "triage" and args.classic and args.classic not in ("auto", "shared"):
            names.append(args.classic)
        for name in names:
            # (a shared recording named: found among the host's shared ones, that very folder)
            rid = shared_name(name)
            need = ("shared-named", rid) if rid else ("named", name)
            needs.append(need)
            if (rid in state["have"]) if rid else (name in state["named"]):
                ready.add(need)
        key = state["keys"].get(args.build)
        if args.name is None and key:
            # (in the VM: the Linux recording of the same tree, copied there, serves as the VM's own)
            linux = state.get("lkeys", {}).get(args.build)
            state["alt"] = dict(zip(wanted_ids(args, key[1]), wanted_ids(args, linux[1]))) if linux else {}
            for rid in wanted_ids(args, key[1]):
                need = ("shared", rid)
                needs.append(need)
                if newest(state["have"], rid) or newest(state["have"], state["alt"].get(rid, rid)):
                    ready.add(need)
        elif args.name is None:
            needs.append(("shared", "?"))  # (not built there: its key unknown until it is)
        # (run from a checkpoint, and view, reference, terms and triage from the same one: a replay kept there for
        # this build and the recording it would use)
        # (only where a replay is kept: rt2_scorecard's import may re-run python under its numpy venv)
        if args.what in ("run", "view", "reference", "terms", "triage") and not getattr(args, "exact", False) \
                and getattr(args, "warm", None) is None and state.get("kept"):
            from rt2_scorecard import replay_path
            recordings = {f"goat-rig/rt2-bench/{n}/moment.hrpl" for n in names}
            if args.name is None and key:
                recordings |= {f"{SHARED}/{newest(state['have'], rid)}/moment.hrpl"
                               for rid in wanted_ids(args, key[1]) if newest(state["have"], rid)}
            state["warm"] = any(k.get("replay") == replay_path(args.build) and k.get("recording") in recordings
                                for k in state.get("kept", ()))
        return needs, ready

    return needs_of


def wanted_ids(args, tree_key):
    """the shared recordings a command asks for: the moment's (to --at's second, else any), and triage --classic
    auto's classic one"""
    recipe = recipe_hash(args.moment)
    at = ANY_AT if args.at is None else args.at
    # (a recording made with record --set (its name's -s<hash>) found too: the one whose settings are this
    # command's own --set first, else one made without, else the only one; several others: the command says which
    # there are and stops (provide))
    prefer = sets_hash(getattr(args, "set", ()) or ()) or ""
    # (run --setting-off and the rest: the moment's classic recording, the setting off, not its ray-traced one)
    ids = [shared_id(args.moment, tree_key + recipe, setting_off=bool(getattr(args, "setting_off", False)), at=at,
                     any_sets=prefer)]
    if args.what == "triage" and args.classic in ("auto", "shared"):
        ids.append(shared_id(args.moment, tree_key + recipe, setting_off=True, at=at, any_sets=prefer))
    return ids


def resolve(args, build_fn):
    """args.host chosen (auto) and args.name / args.classic pointed at the recordings to use, every one present on
    the host (its replay built, the recordings copied there first); never records"""
    if args.what == "record":
        return
    if args.host in (None, "auto"):
        hosts = list(HOSTS) if args.what in AUTO_DEFAULT or args.host == "auto" else ["omarchy"]
    else:
        hosts = [args.host]
    needs_of = needs_for(args)
    work = WORK.get(args.what, 1) * (5 if getattr(args, "watch", False) else 1)
    host, state, states = choose(hosts, needs_of, describe=len(hosts) > 1, work=work)
    tried = []
    while True:
        try:
            provide(args, host, state, states, needs_of, build_fn)
            return
        except SystemExit as error:
            # (its key guessed wrong, a copy failed: the next host, if any)
            tried.append(host)
            rest = sorted((s for s in states if s["score"] is not None and s["host"] not in tried),
                          key=lambda s: s["score"])
            if not rest or len(hosts) == 1:
                raise
            say(f"rt2_bench: {host}: {str(error)[:200]}; trying {rest[0]['host']}")
            host, state = rest[0]["host"], rest[0]


def provide(args, host, state, states, needs_of, build_fn):
    args.host = host
    if ("built", args.build) not in state["ready"]:
        built_from, wanted = state.get("from", {}).get(args.build, ("-", "-"))
        say(f"rt2_bench: building {args.build}'s replay on {host}" +
            (f" (built from {built_from[:9]}, {args.build} is {wanted[:9]})" if built_from != "-" else ""))
        build_fn(host, args.build, game=False)
        state = probe(host, [args.build])
        state["needs"], state["ready"] = needs_of(state)
    built_from, wanted = state.get("from", {}).get(args.build, ("-", "-"))
    if not replay_fresh(built_from, wanted):
        raise SystemExit(f"rt2_bench: {host}'s replay of {args.build} (~/goat-rig/builds/{tree_of(host, args.build)}) "
                         f"is not its commit's after building it (built from {built_from}, {args.build} is {wanted}); "
                         "not running it")
    say(f"rt2_bench: the replay on {host} built from {built_from[:9]} ({args.build})")
    if args.name is None:
        key = state["keys"].get(args.build)
        if not key:
            raise SystemExit(f"rt2_bench: {args.build} has no worktree on {builder_of(host)}")
        ids = wanted_ids(args, key[1])
        got = []
        for rid in ids:
            alt = state.get("alt", {}).get(rid, rid)
            choices = ambiguous(state["have"], rid) or ambiguous(state["have"], alt)
            if not newest(state["have"], rid) and not newest(state["have"], alt):
                for other in states:
                    if other["host"] != host and not rt2_clips.windows(other["host"]):
                        choices = choices or ambiguous(other["have"], alt)
            if choices:
                refuse_variants(host, args, choices)
            name = newest(state["have"], rid) or newest(state["have"], alt)
            if not name:
                name = bring(host, alt, [s for s in states if s["host"] != host])
            got.append(name)
            touch(host, f"{SHARED}/{name}")
            if parse_id(name)[3]:
                said = recorded_sets(host, [name]).get(name) or "?"
                say(f"rt2_bench: NOTE: {name} was recorded with record --set {said} (the game's settings then); "
                    f"another: --name shared/<id>")
        args.name = f"shared/{got[0]}"
        if len(got) > 1:
            args.classic = f"shared/{got[1]}"
        say(f"rt2_bench: {args.what} on {host}, the recording {args.name}"
            + (f", classic {args.classic}" if args.what == "triage" and args.classic else ""))
    else:
        # (a shared recording named: its folder under shared/, copied from another rig where this one has none)
        for attr in ("name", "classic"):
            rid = shared_name(getattr(args, attr, None)) if attr == "name" or args.what == "triage" else None
            if not rid:
                continue
            if rid not in state["have"]:
                bring_exact(host, rid, [s for s in states if s["host"] != host])
            touch(host, f"{SHARED}/{rid}")
            setattr(args, attr, f"shared/{rid}")
        # (a private recording this host lacks: copied from a Linux rig that has it, checked on arrival)
        for need in [n for n in state["needs"] if n[0] == "named" and n not in state["ready"]]:
            sources = [s["host"] for s in states if s["host"] != host and holds(s, need, state)]
            if not sources:
                raise SystemExit(f"rt2_bench: {host} has no recording {need[1]}, nor does another Linux rig "
                                 "(record without --name for a shared one)")
            say(f"rt2_bench: {host} lacks {need[1]}: copying it from {sources[0]}")
            copy(sources[0], host, need[1])


def recorded_sets(host, names):
    """{name: its record --set as one line} from the shared recordings' manifests on host"""
    from rt2_bench import ssh
    text = ssh(host, "; ".join(f"echo \"{n} $(tr -d '\\n' < ~/{SHARED}/{shlex.quote(n)}/manifest.json 2>/dev/null)\""
                               for n in names), check=False)
    found = {}
    for line in text.splitlines():
        name, _, manifest = line.partition(" ")
        try:
            found[name] = " ".join(json.loads(manifest).get("set") or [])
        except ValueError:
            pass
    return found


def refuse_variants(host, args, choices):
    """several recordings of the moment made with different record --set and none without: which to use is said"""
    sets = recorded_sets(host, choices)
    raise SystemExit(f"rt2_bench: {args.moment} has recordings with different record --set and none without; "
                     "say which with --name shared/<id> (or --set the same settings as one):\n" +
                     "\n".join(f"    shared/{n}: {sets.get(n, '(on another rig)')}" for n in choices))


# ---------- the recordings used: their stored key against the build's, however they were named

# (on the rig: each named folder under ~/goat-rig/rt2-bench with every link on the way resolved (an alias, a link
# made by hand, a shared folder that is itself a link), its manifest.json and meta.json)
RECORDING_SCRIPT = r"""
b=$(cd -P ~/goat-rig/rt2-bench 2>/dev/null && pwd -P)
for n in "$@"; do
  echo "@@name $n"
  p=$(cd -P ~/goat-rig/rt2-bench/"$n" 2>/dev/null && pwd -P) || p=
  echo "@@real ${p#$b/}"
  [ -n "$p" ] || continue
  echo "@@manifest"; cat "$p/manifest.json" 2>/dev/null; echo
  echo "@@meta"; cat "$p/meta.json" 2>/dev/null; echo
  echo "@@copy"; cat "$p/copy.json" 2>/dev/null; echo
done
"""


def recording_command(names):
    return f"set -- {' '.join(shlex.quote(n) for n in names)}\n{RECORDING_SCRIPT}"


def parse_recordings(text):
    """RECORDING_SCRIPT's output: {name: {"real": folder under rt2-bench or "", "manifest": {} | None, "meta": ...}}"""
    found, entry, part, lines = {}, None, None, []

    def close():
        if entry is not None and part:
            body = "\n".join(lines).strip()
            try:
                entry[part] = json.loads(body) if body else None
            except json.JSONDecodeError:
                entry[part] = None

    for line in text.splitlines():
        if line.startswith("@@name "):
            close()
            entry, part, lines = {"real": "", "manifest": None, "meta": None, "copy": None}, None, []
            found[line[len("@@name "):]] = entry
        elif line.startswith("@@real ") and entry is not None:
            entry["real"] = line[len("@@real "):].strip()
        elif line.strip() in ("@@manifest", "@@meta", "@@copy") and entry is not None:
            close()
            part, lines = line.strip()[2:], []
        else:
            lines.append(line)
    close()
    return found


def stored_keys(entry):
    """the keys stored with a recording: [(where, key)] from its manifest, its copy's record (a recording copied
    from another rig: the key it was made by, tools/rt2_bench_copy.py) and its real folder's shared name"""
    keys = []
    manifest = entry.get("manifest") or {}
    if manifest.get("key"):
        keys.append(("manifest.json", str(manifest["key"])))
    copied = entry.get("copy") or {}
    if copied.get("key"):
        keys.append(("copy.json", str(copied["key"])))
    real = entry.get("real", "")
    if real.startswith("shared/"):
        parsed = parse_id(real.split("/", 1)[1])
        if parsed:
            keys.append((f"folder {real}", parsed[4]))
    return keys


def mismatch(name, entry, tree_key, recipe_of, key_at=None):
    """why the recording named name may not be replayed by a build whose game side's key is tree_key, or None.
    recipe_of(moment): the moment's staging hash; key_at(sha): a commit's game-side key (12 hex digits, or None),
    asked only for a recording that stores no key (a play-test's or a private one: its meta.json's commit)"""
    if not entry or not entry.get("real"):
        return f"{name}: no such recording"
    shown = name if entry["real"] == name else f"{name} (really {entry['real']})"
    meta = entry.get("meta") or {}
    manifest = entry.get("manifest") or {}
    moment = manifest.get("moment") or meta.get("moment")
    keys = stored_keys(entry)
    if not keys and meta.get("sha") and key_at:
        tree = key_at(meta["sha"])
        if tree:
            recipe = recipe_of(moment, meta["sha"]) if moment else ""
            keys.append((f"meta.json's commit {meta['sha']}", tree + recipe))
    if not keys:
        return f"{shown}: no key stored with it (no manifest.json key, shared folder name or known commit)"
    # (a moment's key is the tree's and the staging's; a play-test's the tree's alone)
    wanted = tree_key + (recipe_of(moment, None) if moment else "")
    wrong = [(where, key) for where, key in keys if key != wanted]
    if wrong:
        return (f"{shown}: recorded for game side {wrong[0][1]} ({wrong[0][0]}), the build's is {wanted}: a "
                "recording from another game side draws false pictures")
    return None


def tree_key_at(builder, sha, platform):
    """a commit's game-side key (12 hex digits) for platform's game, from the builder's mirror; None when the
    mirror lacks the commit"""
    from rt2_bench import ssh
    script = KEY_SCRIPT.format(source=inspect.getsource(game_key), platform=platform, excluded=NOT_RENDER_SIDE,
                               kept=RENDER_SIDE_KEPT)
    key = ssh(builder, f"git -C ~/goat-rig/repo.git ls-tree -r {shlex.quote(sha)} 2>/dev/null | "
                       f"python3 -c {shlex.quote(script)}", check=False).strip()
    return key if re.fullmatch(r"[0-9a-f]{12}", key) and key != game_key("", platform, (), ()) else None


def let_through(args, what):
    """False without RT2_DIAGNOSE=<why>; else what (a refusal overridden) said loudly now, again when the command
    ends and in a file beside its pictures (args.out): nothing it prints is a valid measure of the build"""
    why = os.environ.get("RT2_DIAGNOSE", "").strip()
    if not why:
        return False
    banner = (f"rt2_bench: !!!!! RT2_DIAGNOSE={why}: {what} let through. NOT A VALID MEASURE of {args.build}: "
              "never report these numbers or pictures as the build's !!!!!")
    import atexit
    say(banner)
    atexit.register(say, banner)
    try:
        out = Path(getattr(args, "out", None) or ".").expanduser()
        out.mkdir(parents=True, exist_ok=True)
        with (out / "RT2_DIAGNOSE-NOT-A-MEASURE.txt").open("a") as f:
            f.write(banner + "\n")
    except OSError:
        pass
    return True


def refuse_mismatch(args):
    """args.name (and triage's args.classic) checked on args.host after every link is resolved: the key stored
    with each recording must be the build's game side's, or the command is refused. RT2_DIAGNOSE=<why> lets a
    mismatch through for a deliberate cross-build check, said loudly"""
    from rt2_bench import ssh
    names = [n for n in (args.name, getattr(args, "classic", None) if args.what == "triage" else None)
             if isinstance(n, str) and n not in ("auto", "shared")]
    if not names:
        return
    found = parse_recordings(ssh(args.host, recording_command(names)))
    builder = builder_of(args.host)
    tree_keys = {}

    def recipe_of(moment, sha):
        return recipe_at(builder, sha, moment) if sha else recipe_hash(moment)

    def check(name):
        # (a recording is checked against the build's game side for the platform it was RECORDED on: a Linux
        # recording copied into the VM against the build's Linux key)
        entry = found.get(name) or {}
        platform = next((p.get("platform") for p in (entry.get("manifest"), entry.get("copy"))
                         if p and p.get("platform")), platform_of(args.host))
        if platform not in tree_keys:
            tree_keys[platform] = (key_of(args.host, args.build, "") if platform == platform_of(args.host) else
                                   key_of(args.host, args.build, "", platform))[1]
        return mismatch(name, found.get(name), tree_keys[platform], recipe_of,
                        lambda sha: tree_key_at(builder, sha, platform))

    problems = [p for p in (check(n) for n in names) if p]
    if not problems:
        return
    if let_through(args, "a recording from another game side (" + "; ".join(problems) + ")"):
        return
    raise SystemExit("rt2_bench: REFUSED: " + "; ".join(problems) + f". Use the shared recording for {args.build}"
                     f" (--moment {args.moment} without --name), or remake it from its source for this build; "
                     "RT2_DIAGNOSE=<why> only for a deliberate cross-build check")


class NoRecording(SystemExit):
    """bring()'s refusal: no shared recording rid on any Linux rig (rt2_bench.py then records it: remade)"""

    def __init__(self, rid, message):
        super().__init__(message)
        self.rid = rid


def bring(host, rid, others):
    """the newest generation of rid copied to host (a Linux rig or the VM) from a Linux rig with it; its name. None
    anywhere: refused, with the record command (a run never records)"""
    sources = [(newest(s["have"], rid), s["host"]) for s in others
               if not rt2_clips.windows(s["host"]) and newest(s["have"], rid)]
    if sources:
        name, source = max(sources, key=lambda x: generation(x[0], rid))
        say(f"rt2_bench: {host} lacks the shared recording {name}: copying it from {source}")
        copy(source, host, f"shared/{name}")
        return name
    raise NoRecording(rid, f"rt2_bench: no shared recording {rid} on {host} or a Linux rig: this game side has "
                           "none yet. Record it once: rt2_bench.py record --moment ... --build ... "
                           + (" --setting-off" if "-classic" in rid else ""))


def bring_exact(host, rid, others):
    """the shared recording rid itself (that generation) copied to host from a Linux rig with it; refused where
    none has it"""
    sources = [s["host"] for s in others if not rt2_clips.windows(s["host"]) and rid in s["have"]]
    if not sources:
        raise SystemExit(f"rt2_bench: no shared recording {rid} on {host} or a Linux rig")
    say(f"rt2_bench: {host} lacks the shared recording {rid}: copying it from {sources[0]}")
    copy(sources[0], host, f"shared/{rid}")


# ---------- files back to the Mac (bosgame: through the hops; no scp in the VM's path)

def fetch(host, folder, names, out):
    """files of a rig folder (under its home) copied into the Mac's out folder"""
    out.mkdir(parents=True, exist_ok=True)
    if not names:
        return
    if rt2_clips.windows(host):
        listed = " ".join(shlex.quote(n) for n in names)
        source = subprocess.Popen(rt2_clips.remote_argv(host, f"cd ~/{folder} && tar -cf - {listed}"),
                                  stdout=subprocess.PIPE)
        subprocess.run(["tar", "-xf", "-", "-C", str(out)], stdin=source.stdout, check=False)
        source.stdout.close()
        source.wait()
    else:
        subprocess.run(["scp", "-q", *[f"{rt2_clips.rig_target(host)}:{folder}/{n}" for n in names], str(out)],
                       check=False)


# ---------- migration of existing recordings (once; helpers that have finished only)

def recipe_at(builder, sha, moment):
    """recipe_hash() by the commit's own tools/rt2_clips.py (a recording made before: its staging then)"""
    import importlib.util
    import tempfile
    from rt2_bench import ssh
    text = ssh(builder, f"git -C ~/goat-rig/repo.git show {shlex.quote(sha)}:tools/rt2_clips.py")
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / "rt2_clips_then.py"
        path.write_text(text)
        spec = importlib.util.spec_from_file_location(f"rt2_clips_{sha}", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
    return recipe_hash(moment, module)


def migrate(host, name, dry=False):
    """a helper's recording ~/goat-rig/rt2-bench/<name> MOVED into the shared folder under its key (its build's
    commit must be in the builder's mirror): (its id, whether that id was there already: then left alone)"""
    from rt2_bench import ssh, meta_of
    meta = meta_of(host, f"goat-rig/rt2-bench/{name}")
    mirror = "~/goat-rig/repo.git"
    builder = builder_of(host)
    platform = platform_of(host)
    source = inspect.getsource(game_key)
    script = KEY_SCRIPT.format(source=source, platform=platform, excluded=NOT_RENDER_SIDE, kept=RENDER_SIDE_KEPT)
    key = ssh(builder, f"git -C {mirror} ls-tree -r {shlex.quote(meta['sha'])} | python3 -c {shlex.quote(script)}"
              ).strip()
    if not re.fullmatch(r"[0-9a-f]{12}", key):
        raise SystemExit(f"rt2_bench: {name}: its commit {meta['sha']} is not in {builder}'s mirror")
    off = meta.get("lighting") == "classic"
    recipe = recipe_at(builder, meta["sha"], meta["moment"])
    rid = shared_id(meta["moment"], key + recipe, off, meta.get("at"))
    have, _ = manifest_list(host)
    if dry or rid in have:
        return rid, rid in have
    manifest = {"id": rid, "key": key + recipe, "platform": platform,
                "moment": meta["moment"], "setting_off": off, "at": meta.get("at"), "set": [],
                "build": meta["build"], "sha": meta["sha"], "made_on": host, "created": meta.get("recorded"),
                "migrated_from": name}
    q, r = shlex.quote(name), shlex.quote(rid)
    # (moved, not copied; on a Linux rig the old name left as a link to it, so its owner's --name still works)
    ssh(host, f"set -e; cd ~/goat-rig/rt2-bench; mkdir -p shared; cat > {q}/manifest.json <<'EOF'\n"
              f"{json.dumps(manifest)}\nEOF\ntouch {q}/used; mv {q} shared/{r}" +
        (f"; cmd //c mklink //J \"$(cygpath -w ~/goat-rig/rt2-bench)\\\\{name}\" "
         f"\"$(cygpath -w ~/goat-rig/rt2-bench/shared/{rid})\" >/dev/null" if rt2_clips.windows(host) else
         f"; ln -sfn shared/{r} {q}"))
    return rid, False
