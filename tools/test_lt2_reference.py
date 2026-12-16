"""The local flashlight-bounce command may be given an older replay that accepts rt_view but ignores the
flashlight reference switch. Even a plausible nonzero light image must not replace a known measurement."""
import json
from pathlib import Path
from subprocess import CompletedProcess

import pytest

import lt2_reference


@pytest.mark.parametrize("failure", ["old-replay", "dispatch-failed", "wrong-frame"])
def test_flashlight_reference_rejects_fallback(tmp_path, monkeypatch, failure):
    old = False
    monkeypatch.setenv("HALO_LT_SHADER_DIR", "/old/shaders")

    def replay(command, *, env, input, stdout, stderr, text):
        assert command[2:] == ["--serve", "--verbose"]
        assert env["HALO_LT2_REFERENCE"] == env["HALO_LT2_REFERENCE_FLASHLIGHT_BOUNCE"] == "1"
        assert env["HALO_LT_SHADER_DIR"] == ""
        request = json.loads(input)
        assert request["cmd"] == "rt_view" and request["view"] == request["accumulate"] == "lt2"
        assert (request["hold"], request["last"], request["n"], request["warm"]) == (28, 8, 41, -1)
        values = bytes([97 if old else 0]) * (13 * 4 * 2)
        (Path(request["save"]) / "lt2.f32").write_bytes(values)
        if not old or failure != "old-replay":
            stderr.write("vulkan: lt2: the reference, 1 bounces (flashlight diffuse alone)\n")
        if old and failure == "dispatch-failed":
            stderr.write("vulkan: lt2: reference dispatch failed\n")
        result = {"ok": True, "n": 40 if old and failure == "wrong-frame" else 41,
                  "accumulated": [{"view": "lt2", "width": 2, "height": 1, "plays": 8, "batches": [1]*8}]}
        return CompletedProcess(command, 0, stdout=json.dumps(result))

    monkeypatch.setattr(lt2_reference.subprocess, "run", replay)
    args = ["flashlight-bounce", "moment.hrpl", "--replay", "halo_replay", "--frame", "41", "--plays", "8",
            "--out", str(tmp_path)]
    assert lt2_reference.main(args) == 0
    assert json.loads((tmp_path / "reference.json").read_text())["frame"] == 41
    old = True
    with pytest.raises(SystemExit, match="existing lt2.f32 is from a previous run"):
        lt2_reference.main(args)
    assert (tmp_path / "lt2.f32").read_bytes() == bytes(13 * 4 * 2)
    assert (tmp_path / "last-failure.log").is_file()
