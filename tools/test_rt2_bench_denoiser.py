"""tools/rt2_bench.py never replays a recording made with DLSS Ray Reconstruction with our denoiser: the replay's info
names its denoiser, and a recording whose game log says Ray Reconstruction denoised it is refused by a replay without
it, with the reason (a replay of a build without the DLSS add-on fell back to ours silently and was watched as RR).
No rig, no ssh: the decision alone (rt2_bench_hosts', which rt2_bench.denoiser_checked asks), on stand-in replies."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rt2_bench_hosts as hosts  # noqa: E402 (importing the bench itself needs numpy)

OURS = "ours: this NVIDIA GPU has no DLSS Ray Reconstruction (the DLSS add-on is not installed)"


def test_rr_recording_refuses_a_replay_without_rr():
    why = hosts.denoiser_refusal("rr", {"ok": True, "denoiser": OURS})
    assert why and "Ray Reconstruction" in why and "add-on is not installed" in why
    # (a replay that does not say its denoiser, an older one or one that refused to start, is refused too)
    assert hosts.denoiser_refusal("rr", {"ok": True})
    assert "no reply" in hosts.denoiser_refusal("rr", {"error": "no reply"})
    # (and the replay itself is told to refuse: its own setting)
    assert hosts.denoiser_env("rr") == ["HALO_REPLAY_DENOISER=rr"]


def test_negative_control_rr_replay_and_other_recordings_pass():
    assert hosts.denoiser_refusal("rr", {"ok": True, "denoiser": "rr"}) is None
    # (a recording made with ours, or classic, is drawn by any replay, and the replay is told nothing)
    assert hosts.denoiser_refusal(None, {"ok": True, "denoiser": OURS}) is None
    assert hosts.denoiser_refusal(None, {"ok": True}) is None
    assert hosts.denoiser_env(None) == []
