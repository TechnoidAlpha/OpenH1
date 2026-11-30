"""tools/rt2_bench_remake.py's player_config: a remake carries the recording's config.toml whole."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rt2_bench_remake  # noqa: E402

CONFIG = """[display]
temporal_aa = "dlss"
shield_glow_intensity = "light_show"
shield_color = "default"
"""


def test_the_source_config_toml_is_carried_whole():
    # (settings naming the player's config as a data file and a HALO_* variable: neither is read)
    meta = {"settings": ["HALO_DEMO_STOP=439.80", "@data/report-settings.toml=[display]\\nfov = 100.0",
                         "HALO_ANISOTROPIC_FILTERING=4"]}
    assert rt2_bench_remake.player_config(meta, lambda: CONFIG, "x") == CONFIG.splitlines()
    assert rt2_bench_remake.player_config({"config": ["[display]", "fov = 90.0"]}, lambda: CONFIG, "x") == \
        ["[display]", "fov = 90.0"]


def test_no_config_toml_refuses_rather_than_rebuilding_from_the_environment():
    meta = {"settings": ["HALO_ANISOTROPIC_FILTERING=4", "HALO_TEMPORAL_AA=dlss"]}
    with pytest.raises(SystemExit):
        rt2_bench_remake.player_config(meta, lambda: "", "x")
    with pytest.raises(SystemExit):
        rt2_bench_remake.player_config(meta, lambda: "[display]\n", "x")


# ---------- the remake's name: the game side's key and the source's name, never the stream version

import demo_to_recording  # noqa: E402

REPLAY = (5, 29)
READABLE = (rt2_bench_remake.MAGIC, 5, 29)
SOURCE = "playtest-x-rb72a04a"
DEMO = {"demo": "x.hdem", "tick": 12483, "size": "3840x2160", "config": ["[display]", "fov = 90.0"],
        "settings": [], "sha": "old"}


def stand_in(monkeypatch, key, folders=None):
    """the rig: {folder: (meta, header)}; each remade folder added there, readable; the remakes made noted"""
    rig = {SOURCE: (dict(DEMO, lighting="ray traced"), READABLE),
           SOURCE + "-classic": (dict(DEMO, lighting="classic"), READABLE), **(folders or {})}
    made = []
    monkeypatch.setattr(rt2_bench_remake, "meta_of", lambda host, name: ((rig.get(name) or (None,))[0], {}))
    monkeypatch.setattr(rt2_bench_remake, "versions",
                        lambda host, ref, names: (REPLAY, {n: (rig.get(n) or (None, None))[1] for n in names}))
    monkeypatch.setattr(rt2_bench_remake, "game_side_key", lambda host, ref: key)
    monkeypatch.setattr(rt2_bench_remake.rt2_clips, "owner_playing", lambda host: None)
    monkeypatch.setattr(rt2_bench_remake, "ssh", lambda host, script, check=True: (
        "mine" if "echo mine" in script else "/home/x" if script == "echo $HOME" else "ok" if "echo ok" in script
        else "abc"))
    monkeypatch.setattr(rt2_bench_remake.subprocess, "run",
                        lambda *a, **k: type("Done", (), {"returncode": 0, "stdout": "", "stderr": ""})())

    def record(options, host, home, folder, side, env, tick, common, config=(), expect_pass=False):
        name = folder.split("/", 2)[2]
        made.append(name)
        rig[name] = (dict(common, lighting=side), READABLE)
    monkeypatch.setattr(demo_to_recording, "record", record)
    return rig, made


def remake(name=SOURCE, forced=True, replay=REPLAY):
    return rt2_bench_remake.remake("5900x", "master", name, READABLE, replay, forced=forced)


def test_keyed_name_carries_the_game_side_not_the_stream():
    key = "c0ffee1234ab"
    assert rt2_bench_remake.keyed_name("playtest-x-rb72a04a", key) == "playtest-x-rc0ffee1"
    assert rt2_bench_remake.keyed_name("playtest-x-r1553-classic", key) == "playtest-x-rc0ffee1-classic"
    assert rt2_bench_remake.keyed_name("playtest-x-s29", key) == "playtest-x-rc0ffee1"
    assert rt2_bench_remake.keyed_name("playtest-x-rb72a04a-r1080-classic", key) == \
        "playtest-x-rc0ffee1-r1080-classic"
    assert rt2_bench_remake.keyed_name("playtest-x", key) == "playtest-x-rc0ffee1"


def test_remake_for_a_new_game_side_with_the_same_stream(monkeypatch):
    rig, made = stand_in(monkeypatch, "c0ffee1234ab")
    assert remake() == "playtest-x-rc0ffee1"
    assert sorted(made) == ["playtest-x-rc0ffee1", "playtest-x-rc0ffee1-classic"]
    meta = rig["playtest-x-rc0ffee1"][0]
    assert meta["game_key"] == "c0ffee1234ab" and meta["remade_from"] == SOURCE
    assert "29" not in meta["remade_because"]
    # (asked again: the remake there is used as it is, nothing made)
    made.clear()
    assert remake() == "playtest-x-rc0ffee1" and not made


def test_negative_controls_the_refusals_stay(monkeypatch):
    # (already named for the build's game side: nothing made, nothing over itself)
    _, made = stand_in(monkeypatch, "b72a04aa511f")
    assert remake() == SOURCE and not made
    # (... and unreadable by the replay all the same: a real mismatch, refused)
    with pytest.raises(SystemExit, match="REFUSED"):
        remake(forced=False, replay=(5, 30))
    # (the new name taken by another moment, or by another game side whose key begins the same: refused)
    for other in ({"demo": "y.hdem", "tick": 12483}, {"demo": "x.hdem", "tick": 1},
                  {"demo": "x.hdem", "tick": 12483, "game_key": "c0ffee1999ff"}):
        _, made = stand_in(monkeypatch, "c0ffee1234ab", {"playtest-x-rc0ffee1": (other, READABLE)})
        with pytest.raises(SystemExit, match="REFUSED"):
            remake()
        assert not made
    # (a recording there that was not remade from this one and that the replay does not read: never overwritten)
    _, made = stand_in(monkeypatch, "c0ffee1234ab",
                       {"playtest-x-rc0ffee1": (dict(DEMO, remade_from="elsewhere"), (rt2_bench_remake.MAGIC, 4, 27))})
    with pytest.raises(SystemExit, match="REFUSED"):
        remake()
    assert not made
