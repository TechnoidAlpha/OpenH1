"""A workbench job (terms, reference, triage, view) asks the recording's kept replay for its frames and never starts
a replay of its own while one is kept for that recording, replay build and replay settings; each replay started costs
4-9 minutes and about 5 GB of the GPU (three at once ran the 4090 out of memory).

The real path, here on this machine: rt2_bench.accumulate (terms' and reference's jobs) -> kept_job -> KeptService ->
tools/rt2_bench_keep.py's daemon (started detached, its socket, its locks, all in a stand-in home) -> a stand-in
replay (a few lines of Python speaking the replay's protocol) that notes each start. No rig, no ssh, no GPU.
Negative control: another replay setting (the HDR view, part of the kept replay's key) does start a second replay."""

import json
import os
import subprocess
import sys
import textwrap
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rt2_bench  # noqa: E402
import rt2_scorecard  # noqa: E402

KEEP = Path(__file__).resolve().parent / "rt2_bench_keep.py"
REPLAY = rt2_scorecard.replay_path("master")
FOLDER = "goat-rig/rt2-bench/rec"

# the stand-in replay: each start noted, each request noted, the protocol's replies (rt_checkpoint keeps the frame)
FAKE = textwrap.dedent("""
    import json, os, sys
    home = os.environ["HOME"]
    open(os.path.join(home, "starts"), "a").write(f"{os.getpid()}\\n")
    for line in sys.stdin:
        request = json.loads(line)
        open(os.path.join(home, "requests"), "a").write(line)
        cmd = request.get("cmd")
        if cmd == "quit":
            break
        reply = {"ok": True}
        if cmd == "info":
            reply.update(capabilities=["rt_frames", "rt_view", "rt_checkpoint"], denoiser="ours: stand-in")
        elif cmd == "rt_checkpoint":
            reply["n"] = request["n"]
        elif cmd in ("rt_view", "rt_frames"):
            reply.update(checkpoint=bool(request.get("checkpoint")), warm=request.get("warm"),
                         accumulated=[{"view": "light", "f32": "x.f32"}])
        print(json.dumps(reply), flush=True)
""")


def setup(tmp_path, monkeypatch):
    home = tmp_path / "h"  # (short: the daemon's socket path is limited to about 100 bytes)
    for path in (REPLAY, f"{FOLDER}/moment.hrpl"):
        (home / path).parent.mkdir(parents=True, exist_ok=True)
        (home / path).write_text("stand-in")
    (home / "fake.py").write_text(FAKE)
    monkeypatch.setenv("HOME", str(home))
    # (the rig is this machine: the bridge and the daemon run here, the replay is the stand-in)
    monkeypatch.setattr(rt2_scorecard, "ssh", lambda host, script, **kw: ["bash", "-c", script])
    monkeypatch.setattr(rt2_scorecard, "remote_script",
                        lambda command, lock, replay=None: f"# {command}\nexec python3 {home}/fake.py\n")
    monkeypatch.setattr(rt2_bench, "ssh", lambda host, script, check=True: "")
    monkeypatch.setattr(rt2_bench, "owner_check", lambda host: None)
    monkeypatch.setattr(rt2_bench, "_homes", {"5900x": str(home)})
    started = []
    real_open = rt2_bench.open_service
    monkeypatch.setattr(rt2_bench, "open_service", lambda *a, **k: started.append(a) or real_open(*a, **k))
    return home, started


def terms_job(env=(), n=500):
    args = type("Args", (), {"host": "5900x", "build": "master"})()
    request = {"n": n, "hold": 800, "warm": -1, "last": 600, "accumulate": "sample"}
    return rt2_bench.accumulate(args, FOLDER, [*env, "HALO_LT_INDIRECT=0"], request, "goat-rig/views/x")


def ended(home):
    """every kept replay ended by hand (rt2_bench_keep.py stop, as release runs it on the rig): its replay quit"""
    result = subprocess.run([sys.executable, str(KEEP), "stop", "-", "-"], env={**os.environ, "HOME": str(home)},
                            capture_output=True, text=True, timeout=90)
    return result.stdout


def test_terms_jobs_join_the_kept_replay_and_start_none(tmp_path, monkeypatch):
    home, cold = setup(tmp_path, monkeypatch)
    try:
        first = terms_job()
        second = terms_job()
        assert first["kept"] and second["kept"] and second["checkpoint"]
        starts = (home / "starts").read_text().split()
        assert len(starts) == 1, starts  # (one replay for both jobs)
        assert not cold  # (no replay of a job's own)
        requests = [json.loads(line) for line in (home / "requests").read_text().splitlines()]
        # (the checkpoint kept once, CHECKPOINT_FRAMES before the frame; each job from it, warm never sent)
        assert [r["n"] for r in requests if r["cmd"] == "rt_checkpoint"] == [500 - rt2_bench.CHECKPOINT_FRAMES - 1]
        views = [r for r in requests if r["cmd"] == "rt_view"]
        assert len(views) == 2 and all(r["checkpoint"] and "warm" not in r for r in views)
        # (each job's settings given to the kept replay, the probe with them)
        assert any(r["cmd"] == "rt_reload" and "HALO_LT_INDIRECT=0" in r["env"] and rt2_bench.PROBE in r["env"]
                   for r in requests)
        # (the GPU lock held by the kept replay while its replay lives: a picture slot taken)
        info = json.loads(next((home / "goat-rig/rt2-bench/keep").glob("*.json")).read_text())
        assert info.get("gpu") is True
        # (and it can be let go of by hand: ended, its replay quit, its GPU slot free)
        said = ended(home)
        assert "ended " + info["key"] in said, said
        assert "rt2_bench_keep.py release" in (home / f"goat-rig/rt2-bench/keep/{info['key']}.ended").read_text()
        assert json.loads((home / "requests").read_text().splitlines()[-1])["cmd"] == "quit"
    finally:
        ended(home)


def test_negative_control_other_replay_settings_start_a_second_replay(tmp_path, monkeypatch):
    home, cold = setup(tmp_path, monkeypatch)
    try:
        terms_job()
        terms_job([f"{rt2_bench.HDR_SHOWN}=punchy"])  # (a replay setting: another kept replay)
        assert len((home / "starts").read_text().split()) == 2
        # (and a job the kept replay cannot serve, bosgame's, draws in a replay of its own)
        assert not rt2_bench.kept_wanted("bosgame", {"n": 500, "warm": -1})
        assert not rt2_bench.kept_wanted("5900x", {"n": 500, "warm": 8})
    finally:
        ended(home)
