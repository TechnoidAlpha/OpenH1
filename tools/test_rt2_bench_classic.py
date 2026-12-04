"""rt2_bench.py run on a classic recording (ray-traced lighting off): no light pass, so nothing to keep a checkpoint
of. run draws a recording marked classic in a replay a try, every frame before whole (or --warm N as asked),
names that path, and never dies at the checkpoint (it used to: "frame n + 1 has no light pass" as a traceback
unless given --exact). A ray-traced recording whose replay draws no light pass is refused (something is broken).

Stand-ins here: the recording's meta.json, the kept replay (its rt_checkpoint refuses as the real replay does on a
classic recording) and the replay of a try's own. Negative control: a ray-traced recording still keeps a checkpoint
and draws from it."""

import argparse
import base64
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import pytest  # noqa: E402

import rt2_bench  # noqa: E402

_last = {}

CLASSIC = {"moment": "playtest", "build": "b", "sha": "abc", "size": "1920x1080", "frame": 700, "frames": 760,
           "lighting": "classic"}
STATS = {"mean": 0.1, "rgb": [0.1, 0.1, 0.1]}
REPLY = {"pictures": [{"png_base64": base64.b64encode(b"png").decode(), "frame": 700, "k": 1}], "stats": STATS,
         "ms": 10}
# (the real replay's refusal on a classic recording, host_render_replay.c's serve_rt_checkpoint)
REFUSAL = "5900x: rt_checkpoint: frame n + 1 has no light pass to keep it at"


class Kept:
    def __init__(self, asked, light_pass):
        self.asked, self.light_pass = asked, light_pass

    def ask(self, request):
        self.asked.append(request)
        if request["cmd"] == "info":
            return {"capabilities": ["rt_frames", "rt_checkpoint"]}
        if request["cmd"] == "rt_checkpoint" and not self.light_pass:
            raise RuntimeError(REFUSAL)
        return REPLY if request["cmd"] == "rt_frames" else {"ok": True}

    def close(self):
        self.asked.append({"cmd": "closed"})


def run(tmp_path, monkeypatch, capsys, meta, light_pass=False, **given):
    kept, drawn, opened = [], [], []
    _last.update(kept=kept, drawn=drawn)
    monkeypatch.setattr(rt2_bench, "meta_of", lambda host, folder: dict(meta))
    monkeypatch.setattr(rt2_bench, "ssh", lambda host, script, check=True: "")
    monkeypatch.setattr(rt2_bench, "_homes", {"5900x": "/home/x"})
    monkeypatch.setattr(rt2_bench, "open_kept",
                        lambda *a: opened.append(a) or (Kept(kept, light_pass), {"keep": "cold", "state": {}}))
    monkeypatch.setattr(rt2_bench, "draw_once", lambda host, ref, folder, request, env=(), out=None:
                        drawn.append(dict(request)) or REPLY)
    args = argparse.Namespace(name="rec", moment="playtest", build="master", host="5900x", frame=None, count=30,
                              hold=0, out=str(tmp_path / "out"), region=[], warm=None, exact=False, last=20,
                              every=0, reset=False, checkpoint=rt2_bench.CHECKPOINT_FRAMES, set=[], settings=None,
                              unit=None, built_in=True, watch=False, repeat=1, json=False)
    vars(args).update(given)
    assert rt2_bench.run(args) == 0
    return opened, kept, drawn, capsys.readouterr().err


def test_classic_recording_is_drawn_exact_and_says_so(tmp_path, monkeypatch, capsys):
    opened, kept, drawn, said = run(tmp_path, monkeypatch, capsys, CLASSIC)
    assert not opened and not kept  # (no kept replay started, no checkpoint asked)
    assert len(drawn) == 1 and drawn[0]["warm"] == -1 and "checkpoint" not in drawn[0]
    assert "path: a classic recording" in said and "every frame before played whole (exact)" in said


def test_classic_warm_is_kept_as_asked(tmp_path, monkeypatch, capsys):
    _, _, drawn, said = run(tmp_path, monkeypatch, capsys, CLASSIC, warm=8)
    assert drawn[0]["warm"] == 8 and "checkpoint" not in drawn[0]
    assert "(--warm 8)" in said


def test_ray_traced_recording_with_no_light_pass_is_refused(tmp_path, monkeypatch, capsys):
    # (not marked classic, its checkpoint refused for no light pass: broken, refused; the kept replay ended, nothing
    # drawn another way)
    meta = {k: v for k, v in CLASSIC.items() if k != "lighting"}
    with pytest.raises(SystemExit, match="REFUSED.*ray-traced recording"):
        run(tmp_path, monkeypatch, capsys, meta)
    kept = _last["kept"]
    assert [r["cmd"] for r in kept][-3:] == ["rt_checkpoint", "keep_end", "closed"] and not _last["drawn"]


def test_classic_denoiser_is_none(monkeypatch, capsys):
    monkeypatch.setattr(rt2_bench, "_classic", {("5900x", "rec"): True})
    monkeypatch.setattr(rt2_bench, "_said", set())
    monkeypatch.setattr(rt2_bench, "ssh", lambda host, script, check=True: "rr")  # (the game.log says RR)
    assert rt2_bench.recorded_denoiser("5900x", "rec") is None
    service = type("S", (), {"ask": lambda self, r: {"denoiser": "ours"}, "close": lambda self: None})()
    rt2_bench.denoiser_checked(service, "5900x", "rec")
    assert "denoiser: none (classic)" in capsys.readouterr().err


def test_negative_control_ray_traced_keeps_its_checkpoint(tmp_path, monkeypatch, capsys):
    meta = dict(CLASSIC, lighting="ray traced")
    opened, kept, drawn, said = run(tmp_path, monkeypatch, capsys, meta, light_pass=True)
    assert opened and not drawn
    assert [r["n"] for r in kept if r["cmd"] == "rt_checkpoint"] == [700 - 29 - rt2_bench.CHECKPOINT_FRAMES - 1]
    assert [r for r in kept if r["cmd"] == "rt_frames"][0]["checkpoint"] is True
    assert "classic" not in said
