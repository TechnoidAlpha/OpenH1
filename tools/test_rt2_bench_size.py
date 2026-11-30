"""The workbench's sizes (tools/rt2_bench_remake.py's 1080p siblings): a picture job draws a 4K play-test
recording's 1080p sibling unless --full, a missing or stale sibling is refused, never swapped in silently, a 1080p
and a 4K replay never share a kept replay, and an --out folder never mixes sizes. Stand-in rig: no ssh."""

import json
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rt2_bench_keep  # noqa: E402
import rt2_bench_remake as remake  # noqa: E402

SOURCE = "playtest-b30-1814"
SIBLING = "playtest-b30-1814-r1080"
REPLAY = (3, 30)
HEADER = (remake.MAGIC, 3, 30)
SOURCE_META = {"demo": "x.demo", "size": "3840x2160", "sha": "327ce0170", "recorded": "2026-11-29 20:00",
               "frame": 771}


def sibling_meta(**changes):
    return {**SOURCE_META, "size": remake.INTERNAL, "sibling_of": SOURCE, "source_sha": SOURCE_META["sha"],
            "source_recorded": SOURCE_META["recorded"], "source_size": "3840x2160", **changes}


@pytest.fixture
def rig(monkeypatch):
    """a stand-in rig: {folder: meta.json}"""
    folders = {SOURCE: dict(SOURCE_META), SIBLING: sibling_meta(), "shared/a10_cryo@k": {"size": "1280x720"}}
    monkeypatch.setattr(remake, "meta_of", lambda host, folder: (folders.get(folder), {}))
    monkeypatch.setattr(remake, "versions", lambda host, ref, names: (REPLAY, {n: HEADER for n in names
                                                                               if n in folders}))
    monkeypatch.delenv("RT2_RECORD_MISSING", raising=False)
    return folders


def test_picture_jobs_draw_the_1080p_sibling_and_full_the_recording(rig):
    name, line = remake.sized("5900x", "master", SOURCE, False, True)
    assert name == SIBLING and "1920x1080" in line
    name, line = remake.sized("5900x", "master", SOURCE, True, True)
    assert name == SOURCE and "3840x2160 (--full" in line
    # (a sample job draws the recording itself; a recording of 1080p or less has no sibling)
    assert remake.sized("5900x", "master", SOURCE, False, False)[0] == SOURCE
    assert remake.sized("5900x", "master", "shared/a10_cryo@k", False, True)[0] == "shared/a10_cryo@k"


def test_a_missing_or_stale_sibling_is_refused_never_swapped(rig):
    # negative controls: each sibling the picture job must not use is refused, naming the command that makes it
    for broken in ({SIBLING: None}, {SIBLING: sibling_meta(source_sha="0000000")},
                   {SIBLING: sibling_meta(size="3840x2160")}, {SIBLING: sibling_meta(sibling_of="other")}):
        rig.update(broken)
        with pytest.raises(SystemExit, match="REFUSED.*--sibling"):
            remake.sized("5900x", "master", SOURCE, False, True)
        rig[SIBLING] = sibling_meta()
    # (--full never needs it)
    rig[SIBLING] = None
    assert remake.sized("5900x", "master", SOURCE, True, True)[0] == SOURCE


def test_an_out_folder_never_mixes_sizes(tmp_path):
    remake.out_size(tmp_path, "1920x1080", SIBLING)
    remake.out_size(tmp_path, "1920x1080", SIBLING)
    with pytest.raises(SystemExit, match="REFUSED.*1920x1080.*3840x2160"):
        remake.out_size(tmp_path, "3840x2160", SOURCE)
    assert json.loads((tmp_path / "size.json").read_text())["size"] == "1920x1080"


def test_regions_stay_in_the_recordings_own_pixels():
    assert remake.regions_scaled([1920, 1080, 400, 200], sibling_meta()) == [960, 540, 200, 100]
    assert remake.regions_scaled([1920, 1080, 400, 200], SOURCE_META) == [1920, 1080, 400, 200]


def test_the_kept_replays_key_holds_the_size(tmp_path, monkeypatch):
    monkeypatch.setattr(rt2_bench_keep, "HOME", str(tmp_path))
    folder = tmp_path / "goat-rig/rt2-bench/rec"
    folder.mkdir(parents=True)
    recording = "goat-rig/rt2-bench/rec/moment.hrpl"
    (folder / "meta.json").write_text(json.dumps({"size": "1920x1080"}))
    small = rt2_bench_keep.keep_key(recording, "replay", "script")
    assert rt2_bench_keep.keep_key(recording, "replay", "script") == small
    (folder / "meta.json").write_text(json.dumps({"size": "3840x2160"}))
    assert rt2_bench_keep.keep_key(recording, "replay", "script") != small
    assert rt2_bench_keep.room_needed(recording) > 3 * (rt2_bench_keep.ROOM_MB_PER_MPIXEL * 1920 * 1080 / 1e6)


def test_the_sibling_is_played_at_render_scale_1():
    lines = ["[display]", "render_scale = 0.5", "temporal_aa = \"dlss\"", "[audio]", "volume = 1"]
    out = remake.config_native(lines)
    assert "render_scale = 1.0" in out and "dynamic_resolution = false" in out
    assert out.index("dynamic_resolution = false") < out.index("[audio]")
    assert "render_scale = 1.0" in remake.config_native(["[audio]", "volume = 1"])
