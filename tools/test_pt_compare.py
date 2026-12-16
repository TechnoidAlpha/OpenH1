"""Frame-to-frame error subtracts the change in the reference before measuring flicker."""
import pytest

np = pytest.importorskip("numpy")
Image = pytest.importorskip("PIL.Image")

from pt_compare import luminance_residuals, motion_error, pt_dimensions


def render(values):
    return Image.fromarray(np.repeat(np.uint8([values])[:, :, None], 3, axis=2))


def test_pt_dimensions_detects_subsampled_lighting_after_native_startup(tmp_path):
    log = tmp_path / "replay.log"
    log.write_text("vulkan: source-lit path tracing dispatched at 3840x2160 (1 spp), render 3840x2160\n"
                   "vulkan: source-lit path tracing dispatched at 960x540 (1/2/3 spp, 1 bounces), render 2560x1440\n")
    assert pt_dimensions(tmp_path)[-1] == {"lighting": [960, 540], "render": [2560, 1440]}
    with pytest.raises(RuntimeError, match="expected full PT input"):
        pt_dimensions(tmp_path, [2560, 1440])
    log.write_text("vulkan: source-lit path tracing dispatched at 2560x1440 (1 spp), render 2560x1440\n")
    assert pt_dimensions(tmp_path, [2560, 1440])[0]["lighting"] == [2560, 1440]


def test_motion_distinguishes_lighting_noise_from_the_recorded_action():
    # A white highlight moves left. In the previous build a second pixel flashes
    # at the same time. A fixed exposure offset would have zero temporal error.
    old = render([0, 255, 0])
    now = render([255, 0, 0])
    before = luminance_residuals([old, old, old])
    after = luminance_residuals([render([255, 0, 255]), now, now])
    regions = {"glint": (2, 0, 3, 1)}

    previous = motion_error(after[0], before[0], regions)
    assert previous["full_frame"]["frame_difference_mae"] == pytest.approx(1 / 3)
    assert previous["glint"]["frame_difference_mae"] == pytest.approx(1)
    assert motion_error(after[1], before[1], regions)["full_frame"]["frame_difference_mae"] == 0
    assert "frame_difference_mae" not in motion_error(after[0], None, regions)["glint"]
    assert motion_error(after[0], after[0], regions)["glint"]["frame_difference_mae"] == 0
    with pytest.raises(ValueError, match="outside"):
        motion_error(after[0], None, {"outside": (2, 0, 4, 1)})


@pytest.mark.parametrize("same_build", [False, True])
def test_cli_compares_both_playable_paths_against_the_same_deeper_reference(tmp_path, monkeypatch, same_build):
    import json
    import sys
    import pt_compare

    paths = [tmp_path / name for name in ("scene.hrpl", "previous", "candidate")]
    for path in paths:
        path.write_text(path.name)
    recording, previous, candidate = paths
    calls = []

    def replay(binary, recording_path, folder, settings, requests):
        assert recording_path == recording
        sampler = settings.get("HALO_PT_SECONDARY")
        calls.append((binary, settings["HALO_PT"], settings["HALO_PT_BOUNCES"], sampler))
        folder.mkdir()
        log = ""
        if sampler in ("1", "control"):
            mode = "guided" if sampler == "1" else sampler
            assert settings["HALO_PT_FEEDBACK"] == "0"
            log = f"PT secondary BSP emitter proposals {mode} dispatched, {settings['HALO_PT_SECONDARY_CANDIDATES']} candidate(s)"
        (folder / "replay.log").write_text(log)
        request = requests[-1]
        n = request["n"]
        if request["cmd"] == "rt_frames":
            frames = []
            for i in range(n, n + request["count"]):
                image = folder / f"{i}.png"
                render([0, 255] if i == 7 else [255, 0]).save(image)
                frames.append({"frame": i, "png": str(image)})
            return [{}, {"pictures": frames, "width": 2, "height": 1}]
        image = folder / "held.png"
        render([0, 255] if n == 7 else [255, 0]).save(image)
        lobes = []
        for name in ["lt2", "lt2_reflect"]:
            field = folder / (name + ".f32")
            np.zeros((1, 2, 13), dtype="<f4").tofile(field)
            lobes.append({"view": name, "f32": str(field), "width": 2, "height": 1, "plays": 8, "batches": [1] * 8})
        return [{"pt_mean_plays": 8, "pictures": [{"frame": n, "png": str(image)}], "accumulated": lobes}]

    out = tmp_path / "result"
    monkeypatch.setattr(pt_compare, "run_mode", replay)
    compare = ["--compare-secondary", "control", "guided", "--secondary-candidates", "6"] if same_build else ["--previous-replay", str(previous)]
    monkeypatch.setattr(sys, "argv", ["pt_compare", str(recording), "--replay", str(candidate), *compare,
                        "--start", "7", "--count", "2", "--plays", "8",
                        "--frame", "7", "--frame", "8", "--reference-bounces", "4", "--out", str(out)])
    pt_compare.main()
    assert calls == [(candidate if same_build else previous, "1", "1", "control" if same_build else None),
                     (candidate, "1", "1", "1" if same_build else None), (candidate, "1", "4", None), (candidate, "1", "4", None)]
    manifest = json.loads((out / "comparison.json").read_text())
    assert manifest["reference_bounces"] == 4
    if same_build:
        assert manifest["baseline"]["secondary"] == {"mode": "control", "candidates": 6}
        assert manifest["candidate"]["secondary"] == {"mode": "guided", "candidates": 6}
    baseline = "baseline" if same_build else "previous"
    assert manifest["poses"]["8"]["display_linear"][baseline]["full_frame"]["frame_difference_mae"] == 0
