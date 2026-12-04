# SPDX-FileCopyrightText: 2026 BirchWoodGod
# SPDX-FileCopyrightText: 2026 The Chupathingy contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Ragdolls (port/linux/game/ragdolls.c, display.ragdolls) and Jolt Physics in the host
(port/third_party/jolt, port/linux/host/physics_jolt.cpp), drawing only: a local game with bots on Blood Gulch
(debug.network_test "local:", as tools/test_bots.py plays it), in which the bots kill and die, recorded as a demo
(docs/demos.md) with ragdolls off plays back with them on with every one of its hashes as recorded (and ragdolls are
made), and one recorded with them on plays back with them off alike. Needs bloodgulch.map in assets/maps and a Linux
build.

Chupathingy's test (tools/test_ragdolls.py, as of fccdb7691) replayed its input record with ragdolls on and off;
GOAT H1's demos hold the game state's hash three times a second, which a playback checks.
"""
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_bots  # noqa: E402

MAP = "bloodgulch"
SECONDS = 45
PLAYBACK = re.compile(r"demos: the playback of \S+ ended at tick (\d+) \(([^)]*)\): (\d+) ticks played, (\d+) hashes "
                      r"as recorded(, but it parted from the recording)?")
STARTED = re.compile(r"ragdolls: \S+ \(\S+\) started")


def _record(folder, ragdolls):
    """a local game with bots recorded, ragdolls on or off: (its demo, its output)"""
    folder.mkdir()
    status, output, debug = test_bots._play(folder, f"local:{MAP}:slayer", SECONDS, HALO_BOTS=6,
                                            HALO_DEMO_RECORD="true", HALO_RAGDOLLS=str(ragdolls).lower(),
                                            HALO_RAGDOLLS_DEBUG="1")
    assert status == 0, output[-4000:]
    # (in paths.data's demos/: port/linux/src/demo_files.c)
    demos = sorted(folder.rglob("*.demo"))
    assert demos, f"no demo recorded\n{output[-4000:]}"
    return max(demos, key=lambda path: path.stat().st_size), output + debug


def _play(folder, demo, ragdolls):
    """the demo played to its end, ragdolls on or off: its output"""
    folder.mkdir()
    status, output, debug = test_bots._play(folder, "", SECONDS + 30, HALO_DEMO_PLAY=str(demo),
                                            HALO_DEMO_QUIT="1", HALO_DEMO_RECORD="false",
                                            HALO_RAGDOLLS=str(ragdolls).lower(), HALO_RAGDOLLS_DEBUG="1",
                                            HALO_TEST_INPUT="")
    assert status == 0, output[-4000:]
    return output + debug


def _alike(output):
    match = PLAYBACK.search(output)
    assert match, f"the demo's playback did not end\n{output[-4000:]}"
    assert not match.group(5), match.group(0)
    assert int(match.group(4)) > 0, match.group(0)
    print(match.group(0), f"({len(STARTED.findall(output))} ragdolls started)")
    return match


def test_ragdolls_on_and_off_play_alike(tmp_path):
    """a game recorded with ragdolls off plays back with them on, and one recorded on plays back off: every hash as
    recorded, and ragdolls made where they are on"""
    test_bots._game(MAP)
    demo_off, recorded_off = _record(tmp_path / "record-off", False)
    assert not STARTED.search(recorded_off)
    played_on = _play(tmp_path / "play-on", demo_off, True)
    _alike(played_on)
    assert STARTED.search(played_on), "no ragdoll was made"
    demo_on, recorded_on = _record(tmp_path / "record-on", True)
    assert STARTED.search(recorded_on), "no ragdoll was made"
    _alike(_play(tmp_path / "play-off", demo_on, False))
