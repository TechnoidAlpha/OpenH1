"""rt2_bench.py run's kept replay: one replay service (halo_replay --serve) per (rig, recording, replay build) that
outlives the run that started it, so the light pass's checkpoint it keeps (rt_checkpoint, in the GPU's memory) serves
every later run: a try in a couple of seconds, not a play of the recording from its start.

This file runs ON THE RIG (python3 -c <this source> connect ...; rt2_bench.py sends it inline as base64, nothing
installed):

    connect <recording> <replay> <build> <replay script>
        joins the kept replay for (recording, replay build), starting it if there is none (detached, setsid), and
        bridges standard input and output to it: the replay's protocol, a JSON request a line, a reply a line. Its
        first line out is {"keep": "warm" | "cold", "why": ..., "state": {"checkpoint": F | null, "applied": {...}}}:
        what the kept replay holds (the frame its checkpoint was kept at, the settings it was last given).

The kept replay (serve, the forked daemon) takes the GPU lock as goat-rig's picture runs do (gpu.lock shared and one
of its 3 picture slots) before its replay starts and holds it for as long as the replay lives, as its memory on the
GPU (about 5 GB on the 4090) is held that long: a kept replay is one of the 3 picture slots, busy or idle. It serves
one run at a time (the next waits), and ends, its replay and the GPU let go, writing why in keep/<key>.ended: after
IDLE seconds unjoined; at once when idle and a run waits for the GPU (a measuring run blocked on gpu.lock, seen in
/proc/locks, or a picture run waiting for a slot, which touches locks/gpu-wanted: the least recently used idle kept
replay gives way); when the machine's owner starts playing; when its replay or recording file changes (a rebuild:
another build, another service); or to make room (at most MOST kept per rig, the least recently used idle one ends). Its socket, state and log are in
~/goat-rig/rt2-bench/keep/<key>.*, key = the recording's and the replay's paths and the replay's script (its
environment) hashed.

A timing request (the replay's cost) is measured with the GPU alone, gpu.lock exclusive for its length, as goat-rig's
measuring runs are (Kept.measure_alone): its reply says "alone", how long it waited, and any other renderer running.
"""

import base64
import fcntl
import hashlib
import json
import os
import shlex
import signal
import socket
import subprocess
import sys
import time

HOME = os.path.expanduser("~")
KEEP = os.path.join(HOME, "goat-rig", "rt2-bench", "keep")
LOCKS = os.path.join(HOME, "goat-rig", "locks")
# (5 minutes: the workbench's requests come seconds to a couple of minutes apart (a run's tries, a terms after a
# view); past that the checkpoint is not worth holding 5 GB of the GPU and a picture slot for, against one exact play
# to keep it again (1814 on the 5900X: about 2 minutes). A run that wants the GPU meanwhile takes it at once anyway)
IDLE = 5 * 60
MOST = 3
WANTED = "gpu-wanted"  # (locks/<it>: touched every half second by a picture run waiting for a slot)
WANTED_SECONDS = 3
# a replay's memory on the GPU by its recording's size (5900X's 4090, 2026-11-30: a 1280x720 recording's replay
# 2.1 GB, a 3840x2160 one's 6.8-9.1 GB): about 1 GB a million pixels and 1.2 GB besides. A replay starts only with
# that much free (nvidia-smi; other GPUs unchecked): three 4K replays at once ran the 24 GB card out of memory
ROOM_MB_PER_MPIXEL = 1000
ROOM_MB_BASE = 1200
ROOM_WAIT = 10 * 60
OWNER_GAME = f"^{HOME}/Applications/OpenH1[^/ ]*/bin/openh1"


def identity(path):
    s = os.stat(os.path.join(HOME, path))
    return [s.st_dev, s.st_ino, s.st_size, s.st_mtime_ns]


def paths(key):
    base = os.path.join(KEEP, key)
    named = {k: f"{base}.{k}" for k in ("json", "ended", "log", "start", "busy")}
    # (the socket by its name in KEEP, the working folder: a socket's path is limited to about 100 bytes)
    return {**named, "sock": f"{key}.sock"}


def owner_playing():
    return subprocess.run(["pgrep", "-f", OWNER_GAME], capture_output=True).returncode == 0


def other_renderers(own):
    """the game's or a replay's processes on the rig other than own's (the kept replay's process) and its children:
    "pid command" each (a renderer beside a timing run, whether or not it took the GPU lock)"""
    parents = {}
    for name in os.listdir("/proc"):
        if not name.isdigit():
            continue
        try:
            with open(f"/proc/{name}/stat") as f:
                fields = f.read().rsplit(")", 1)[1].split()
            parents[int(name)] = int(fields[1])
        except (OSError, IndexError, ValueError):
            continue
    mine = set()
    for pid in parents:
        at = pid
        while at > 1 and own is not None:
            if at == own:
                mine.add(pid)
                break
            at = parents.get(at, 0)
    others = []
    for pid in parents:
        if pid in mine:
            continue
        try:
            program = os.path.basename(os.readlink(f"/proc/{pid}/exe"))
            with open(f"/proc/{pid}/cmdline", "rb") as f:
                command = f.read().replace(b"\0", b" ").decode(errors="replace").strip()
        except OSError:
            continue
        if program in ("halo_replay", "openh1", "halo"):
            others.append(f"{pid} {command[:160]}")
    return others


def wanted_now():
    """a picture run waiting for a slot (locks/gpu-wanted touched within WANTED_SECONDS)"""
    try:
        return time.time() - os.stat(os.path.join(LOCKS, WANTED)).st_mtime < WANTED_SECONDS
    except OSError:
        return False


def measuring_waits():
    """a measuring run blocked on gpu.lock (exclusive): a waiter on its inode in /proc/locks ("->")"""
    try:
        inode = str(os.stat(os.path.join(LOCKS, "gpu.lock")).st_ino)
        with open("/proc/locks") as f:
            lines = f.read().splitlines()
    except OSError:
        return False
    for line in lines:
        words = line.split()
        if len(words) > 6 and words[1] == "->" and words[2] == "FLOCK" and words[4] == "WRITE" and \
                words[6].rsplit(":", 1)[-1] == inode:
            return True
    return False


def least_recent_idle(key):
    """this kept replay the least recently used of the idle ones alive (the one to give way)"""
    mine, others = None, []
    for name in os.listdir(KEEP):
        if not name.endswith(".json"):
            continue
        try:
            with open(os.path.join(KEEP, name)) as f:
                info = json.load(f)
            os.kill(info["pid"], 0)
        except (OSError, ValueError, KeyError):
            continue
        if os.path.exists(os.path.join(KEEP, name[:-5] + ".busy")) or not info.get("gpu"):
            continue
        if name[:-5] == key:
            mine = info.get("used", 0)
        else:
            others.append(info.get("used", 0))
    return mine is not None and all(mine <= u for u in others)


def recording_size(recording):
    """(width, height) of the recording (its meta.json's size; 4K where unknown)"""
    try:
        with open(os.path.join(HOME, os.path.dirname(recording), "meta.json")) as f:
            w, h = (int(v) for v in json.load(f).get("size", "3840x2160").split("x"))
    except (OSError, ValueError, AttributeError):
        w, h = 3840, 2160
    return w, h


def room_needed(recording):
    """the MB a replay of the recording needs on the GPU (by its size: a 1080p sibling's about a quarter of 4K's)"""
    w, h = recording_size(recording)
    return int(ROOM_MB_BASE + ROOM_MB_PER_MPIXEL * w * h / 1e6)


def gpu_free_mb():
    """the GPU's free memory in MB (nvidia-smi), None where it cannot be asked"""
    try:
        out = subprocess.run(["nvidia-smi", "--query-gpu=memory.free", "--format=csv,noheader,nounits"],
                             capture_output=True, text=True, timeout=10).stdout.split()
        return int(out[0]) if out else None
    except (OSError, ValueError, subprocess.TimeoutExpired):
        return None


def write_json(path, value):
    with open(path + ".part", "w") as f:
        json.dump(value, f)
    os.replace(path + ".part", path)


# ---------- the kept replay (the daemon)

class Kept:
    def __init__(self, key, recording, replay, build, script):
        self.key, self.recording, self.replay, self.build, self.script = key, recording, replay, build, script
        self.p = paths(key)
        self.ids = [identity(recording), identity(replay)]
        self.process = None
        self.state = {"checkpoint": None, "applied": {}}
        self.info = {"key": key, "recording": recording, "replay": replay, "build": build, "pid": os.getpid(),
                     "started": time.time(), "used": time.time(), "runs": 0}
        self.locks = []
        self.ending = None
        self.no_room = None

    def save(self):
        write_json(self.p["json"], self.info)

    def lock(self):
        """goat-rig's picture-run lock: gpu.lock shared, then one of its 3 picture slots (held while the replay
        lives); waiting for a slot, locks/gpu-wanted touched (an idle kept replay gives way)"""
        if self.locks:
            return
        os.makedirs(LOCKS, exist_ok=True)
        gpu = open(os.path.join(LOCKS, "gpu.lock"), "a")
        fcntl.flock(gpu, fcntl.LOCK_SH)
        while True:
            for s in range(3):
                slot = open(os.path.join(LOCKS, f"gpu-shared-{s}.lock"), "a")
                try:
                    fcntl.flock(slot, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    slot.truncate(0)
                    slot.write(f"kept replay {self.key} pid {os.getpid()} since {time.strftime('%H:%M:%S')}\n")
                    slot.flush()
                    self.locks = [gpu, slot]
                    self.info["gpu"] = True
                    self.save()
                    return
                except OSError:
                    slot.close()
            with open(os.path.join(LOCKS, WANTED), "a"):
                os.utime(os.path.join(LOCKS, WANTED))
            # (gpu.lock let go while waiting for a slot: a slot's owner measuring waits for it alone
            # (measure_alone), and a waiter holding it shared would never let it: the two waited on each other)
            fcntl.flock(gpu, fcntl.LOCK_UN)
            time.sleep(0.5)
            fcntl.flock(gpu, fcntl.LOCK_SH)

    def unlock(self):
        for f in self.locks[1:]:
            # (the slot's label cleared, as goat-rig's runs leave theirs)
            try:
                f.truncate(0)
            except OSError:
                pass
        for f in self.locks:
            f.close()
        self.locks = []
        self.info["gpu"] = False

    def start_replay(self):
        """the replay started under the GPU lock, once the GPU has room for it (idle kept replays asked to give
        way meanwhile); False where it has none after ROOM_WAIT"""
        self.lock()
        need, waited = room_needed(self.recording), time.time()
        while True:
            free = gpu_free_mb()
            if free is None or free >= need:
                break
            if self.ending is not None:
                self.no_room = self.ending
                return False
            if time.time() - waited > ROOM_WAIT:
                self.no_room = f"no room on the GPU for {ROOM_WAIT // 60} minutes ({free} MB free, {need} MB needed)"
                return False
            with open(os.path.join(LOCKS, WANTED), "a"):
                os.utime(os.path.join(LOCKS, WANTED))
            time.sleep(1)
        log = open(self.p["log"], "ab")
        self.process = subprocess.Popen(["bash", "-c", self.script], cwd=HOME, stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=log, text=True, bufsize=1)
        return True

    def forward(self, line):
        """a request to the replay: its reply (the state noted from it); None if the replay stopped"""
        if self.process is None and not self.start_replay():
            return None
        try:
            self.process.stdin.write(line if line.endswith("\n") else line + "\n")
            self.process.stdin.flush()
            reply = self.process.stdout.readline()
        except (BrokenPipeError, OSError):
            reply = ""
        if not reply:
            return None
        try:
            request, answer = json.loads(line), json.loads(reply)
        except ValueError:
            return reply
        if answer.get("ok"):
            cmd = request.get("cmd")
            if cmd == "rt_checkpoint":
                self.state["checkpoint"] = None if request.get("drop") else answer.get("n")
            elif cmd in ("rt_reload", "rt_set"):
                for word in (request.get("env") or "").split():
                    if word.startswith("-") and "=" not in word:
                        self.state["applied"].pop(word[1:], None)
                    elif "=" in word:
                        k, _, v = word.partition("=")
                        self.state["applied"][k] = v
        return reply

    def measure_alone(self, line):
        """a timing request (the replay's cost): measured with the GPU alone, as goat-rig's measuring runs are
        (gpu.lock exclusive), not under the picture runs' shared lock the kept replay otherwise holds: up to two
        other picture runs drew on the GPU beside a cost, and their work landed in its Vulkan timestamps (a b30
        reservoir pass read 24.6 ms for 5.4, every kernel set alike, for as long as it went on). The shared lock is
        let go first and taken back after (two kept replays waiting to measure never hold it while they wait); idle
        kept replays give way to the waiter as to any measuring run. The reply says so: "alone" true, the seconds it
        waited, and any other renderer on the rig not under the lock (the owner's game, a run without goat-rig)
        in "others", which makes "alone" false"""
        gpu = self.locks[0] if self.locks else None
        waited = time.time()
        if gpu is not None:
            fcntl.flock(gpu, fcntl.LOCK_UN)
            fcntl.flock(gpu, fcntl.LOCK_EX)
        waited = time.time() - waited
        try:
            others = other_renderers(self.process.pid if self.process else None)
            reply = self.forward(line)
        finally:
            if gpu is not None:
                fcntl.flock(gpu, fcntl.LOCK_SH)
        if reply is None:
            return None
        try:
            answer = json.loads(reply)
        except ValueError:
            return reply
        answer["alone"] = gpu is not None and not others
        answer["alone_waited_s"] = round(waited, 1)
        answer["others"] = others
        return json.dumps(answer)

    def stop(self, why):
        self.ending = why

    def session(self, conn):
        # (busy first: a kept replay waiting here for a slot is not one to give way)
        open(self.p["busy"], "w").close()
        self.lock()
        try:
            stream = conn.makefile("rw", buffering=1, encoding="utf-8", newline="\n")
            for line in stream:
                if not line.strip():
                    continue
                request = json.loads(line)
                cmd = request.get("cmd")
                if cmd == "keep_hello":
                    match = request.get("ids") == self.ids
                    stream.write(json.dumps({"ok": True, "match": match, "state": self.state,
                                             "started": self.info["started"], "runs": self.info["runs"]}) + "\n")
                    stream.flush()
                    if not match:
                        self.stop("its replay or recording changed (rebuilt or recorded again)")
                        return
                    self.info["runs"] += 1
                    continue
                if cmd == "quit":
                    return
                if cmd == "keep_end":
                    # (the run that joined it found it broken: a backend failure, its pictures wrong from then on)
                    stream.write(json.dumps({"ok": True}) + "\n")
                    stream.flush()
                    self.stop(request.get("why") or "asked to end by the run that joined it")
                    return
                if cmd == "cost":
                    reply = self.measure_alone(line)
                else:
                    reply = self.forward(line)
                if reply is None:
                    why = self.no_room or "its replay stopped (see keep/" + self.key + ".log)"
                    stream.write(json.dumps({"ok": False, "error": "the kept replay stopped: " + why}) + "\n")
                    stream.flush()
                    self.stop(why)
                    return
                stream.write(reply if reply.endswith("\n") else reply + "\n")
                stream.flush()
        except (OSError, ValueError):
            pass
        finally:
            try:
                conn.close()
            except OSError:
                pass
            try:
                os.unlink(self.p["busy"])
            except OSError:
                pass
            # (the GPU lock kept with the replay: its memory is on the GPU until it ends)
            if self.process is None:
                self.unlock()
            self.info["used"] = time.time()
            self.save()

    def serve(self, listener):
        signal.signal(signal.SIGTERM,
                      lambda *_: self.stop("asked to end (to make room for another kept replay, or by hand: rt2_bench_keep.py release)"))
        listener.settimeout(1)
        self.save()
        try:
            while self.ending is None:
                try:
                    conn, _ = listener.accept()
                except socket.timeout:
                    if time.time() - self.info["used"] > IDLE:
                        self.stop(f"{IDLE // 60} idle minutes ran out (its GPU let go)")
                    elif self.locks and measuring_waits():
                        self.stop("gave the GPU to a measuring run waiting for it")
                    elif self.locks and wanted_now() and least_recent_idle(self.key):
                        self.stop("gave its picture slot to a run waiting for one")
                    elif owner_playing():
                        self.stop("the machine's owner started playing")
                    else:
                        try:
                            if [identity(self.recording), identity(self.replay)] != self.ids:
                                self.stop("its replay or recording changed (rebuilt or recorded again)")
                        except OSError:
                            self.stop("its replay or recording is gone")
                    continue
                except InterruptedError:
                    continue
                conn.setblocking(True)
                self.session(conn)
        finally:
            for name in ("sock", "json", "busy"):
                try:
                    os.unlink(self.p[name])
                except OSError:
                    pass
            write_json(self.p["ended"], {"why": self.ending or "it ended", "at": time.time()})
            if self.process:
                try:
                    self.process.stdin.write('{"cmd":"quit"}\n')
                    self.process.stdin.close()
                except (BrokenPipeError, OSError, ValueError):
                    pass
                try:
                    self.process.wait(timeout=30)
                except subprocess.TimeoutExpired:
                    self.process.kill()
                    self.process.wait()
            self.unlock()


def make_room(keep_key):
    """at most MOST kept replays on the rig: the least recently used idle ones asked to end (SIGTERM)"""
    alive = []
    for name in os.listdir(KEEP):
        if not name.endswith(".json") or name[:-5] == keep_key:
            continue
        try:
            with open(os.path.join(KEEP, name)) as f:
                info = json.load(f)
            os.kill(info["pid"], 0)
        except (OSError, ValueError, KeyError):
            continue
        alive.append((info.get("used", 0), info["pid"], os.path.exists(os.path.join(KEEP, name[:-5] + ".busy"))))
    idle = sorted(a for a in alive if not a[2])
    for used, pid, _ in idle[:max(0, len(alive) + 1 - MOST)]:
        try:
            os.kill(pid, signal.SIGTERM)
        except OSError:
            pass


def spawn(key, recording, replay, build, script):
    """the kept replay started detached (double fork, its own session); its socket listening before this returns"""
    p = paths(key)
    try:
        os.unlink(p["sock"])
    except OSError:
        pass
    listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    listener.bind(p["sock"])
    listener.listen(8)
    if os.fork():
        listener.close()
        os.wait()
        return
    os.setsid()
    if os.fork():
        os._exit(0)
    try:
        devnull = os.open(os.devnull, os.O_RDWR)
        log = os.open(p["log"], os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)
        os.dup2(devnull, 0)
        os.dup2(log, 1)
        os.dup2(log, 2)
        # (none of the run's files kept open: the start lock above all, which would block the next run)
        os.closerange(3, listener.fileno())
        os.closerange(listener.fileno() + 1, 4096)
        Kept(key, recording, replay, build, script).serve(listener)
    finally:
        os._exit(0)


# ---------- a run joining it (the bridge)

def keep_key(recording, replay, script):
    """the kept replay's key: the recording's and the replay's paths, the replay's script (its environment: the HDR
    view, read once at its start, so a replay kept with another one is never joined) and the recording's size (its
    meta.json's: a 1080p sibling's replay and a 4K one's are never one, whatever their folders are called)"""
    w, h = recording_size(recording)
    return hashlib.sha256(f"{recording}\0{replay}\0{script}\0{w}x{h}".encode()).hexdigest()[:16]


def connect(recording, replay, build, script):
    os.makedirs(KEEP, exist_ok=True)
    os.chdir(KEEP)
    key = keep_key(recording, replay, script)
    p = paths(key)
    ids = [identity(recording), identity(replay)]
    why = None
    for _ in range(2):
        with open(p["start"], "a") as start:
            fcntl.flock(start, fcntl.LOCK_EX)
            conn = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            try:
                conn.connect(p["sock"])
            except OSError:
                conn.close()
                conn = None
                if why is None:
                    try:
                        with open(p["ended"]) as f:
                            ended = json.load(f)
                        why = f"the kept replay ended {(time.time() - ended['at']) / 60:.0f} min ago: {ended['why']}"
                    except (OSError, ValueError, KeyError):
                        why = "none kept for this recording and replay yet (the first run)"
                make_room(key)
                spawn(key, recording, replay, build, script)
                conn = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                conn.connect(p["sock"])
        stream = conn.makefile("rw", buffering=1, encoding="utf-8", newline="\n")
        # (the hello waits, in the kept replay, for the GPU lock and for any run before this one)
        stream.write(json.dumps({"cmd": "keep_hello", "ids": ids}) + "\n")
        stream.flush()
        hello = json.loads(stream.readline() or "{}")
        if hello.get("match"):
            break
        conn.close()
        why = "the kept replay's replay or recording changed (rebuilt or recorded again)"
        for _ in range(100):
            if not os.path.exists(p["sock"]):
                break
            time.sleep(0.1)
    else:
        print(json.dumps({"keep": "error", "why": "could not join a kept replay"}), flush=True)
        return 1
    print(json.dumps({"keep": "cold" if why else "warm", "why": why, "state": hello["state"],
                      "started": hello.get("started"), "runs": hello.get("runs")}), flush=True)
    for line in sys.stdin:
        if not line.strip():
            continue
        stream.write(line)
        stream.flush()
        if json.loads(line).get("cmd") == "quit":
            break
        reply = stream.readline()
        if not reply:
            break
        sys.stdout.write(reply)
        sys.stdout.flush()
    conn.close()
    return 0


# ---------- ending kept replays by hand (stop, on the rig; release, from the Mac)

def stop(build="", recording="", wait=60):
    """the kept replays of build and recording ("": any) asked to end (SIGTERM: an idle one ends at once, its replay
    quit and the GPU let go; a busy one after the run it serves), waited for; a line each, and 0"""
    os.makedirs(KEEP, exist_ok=True)
    asked = []
    for name in sorted(os.listdir(KEEP)):
        if not name.endswith(".json"):
            continue
        try:
            with open(os.path.join(KEEP, name)) as f:
                info = json.load(f)
        except (OSError, ValueError):
            continue
        if build and info.get("build") != build or recording and recording not in info.get("recording", ""):
            continue
        busy = os.path.exists(os.path.join(KEEP, name[:-5] + ".busy"))
        try:
            os.kill(info["pid"], signal.SIGTERM)
        except (OSError, KeyError):
            continue
        asked.append(info)
        print(f"ending the kept replay {info['key']} ({info.get('build')}, {info.get('recording')})"
              + (": busy, it ends after the run it serves" if busy else ""), flush=True)
    deadline = time.time() + wait
    for info in asked:
        while time.time() < deadline:
            try:
                os.kill(info["pid"], 0)
            except OSError:
                print(f"ended {info['key']}", flush=True)
                break
            time.sleep(0.5)
        else:
            print(f"{info['key']} still running after {wait} s (busy)", flush=True)
    if not asked:
        print("no kept replay matched", flush=True)
    return 0


def release(argv):
    """from the Mac: rt2_bench_keep.py release --host 5900x [--build REF] [--name RECORDING]: stop on the rig"""
    import argparse
    import subprocess as sp
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import rt2_clips
    parser = argparse.ArgumentParser(prog="rt2_bench_keep.py release",
                                     description="end kept workbench replays on a rig, their GPU memory let go")
    parser.add_argument("--host", required=True, choices=("omarchy", "5900x"))
    parser.add_argument("--build", default="", help="only this build's (goat-rig's ref)")
    parser.add_argument("--name", default="", help="only those of recordings whose path holds this")
    args = parser.parse_args(argv)
    with open(os.path.abspath(__file__)) as f:
        source = base64.b64encode(f.read().encode()).decode()
    command = " ".join(["python3 -c", shlex.quote("import base64, sys; exec(base64.b64decode(sys.argv.pop(1)))"),
                        source, "stop", shlex.quote(args.build or "-"), shlex.quote(args.name or "-")])
    return sp.run(["ssh", "-o", "BatchMode=yes", rt2_clips.rig_target(args.host), "bash -c " + shlex.quote(command)]
                  ).returncode


if __name__ == "__main__":
    if len(sys.argv) >= 6 and sys.argv[1] == "connect":
        recording, replay, build, script = sys.argv[2:6]
        if not script.startswith(("set ", "#")):
            script = base64.b64decode(script).decode()  # (rt2_bench.py sends it as base64)
        sys.exit(connect(recording, replay, build, script))
    if len(sys.argv) == 4 and sys.argv[1] == "stop":
        sys.exit(stop(*[a if a != "-" else "" for a in sys.argv[2:4]]))
    if len(sys.argv) >= 2 and sys.argv[1] == "release":
        sys.exit(release(sys.argv[2:]))
    sys.exit("usage: rt2_bench_keep.py connect <recording> <replay> <build> <replay script>\n"
             "       rt2_bench_keep.py release --host 5900x [--build REF] [--name RECORDING]  (from the Mac)\n"
             "       rt2_bench_keep.py stop <build|-> <recording|->  (on the rig)")
