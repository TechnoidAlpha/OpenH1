"""Matched timing, frame and stability contracts of the path tracing lab."""
import json

import pytest

np = pytest.importorskip("numpy")
Image = pytest.importorskip("PIL.Image")

from pt_lab import analyse, paths, report, timing, write_json


def test_timing_requires_complete_repeated_range():
    log = "header\nframe   50  8.10 ms  cpu 0  gpu 8.0  draws 44\nframe 51  cpu 0  gpu 10.0\n"
    data = timing(log * 2, 50, 2, 2)
    assert data["median"] == 9 and data["missed"] == 50
    for bad in (log, log.replace("51", "50") * 2, log.replace("gpu 8", "gpu 0") * 2):
        with pytest.raises(ValueError):
            timing(bad, 50, 2, 2)


def test_excursions_across_strip_boundary():
    frames = [np.zeros((160, 32), dtype=np.uint8) for _ in range(13)]
    frames[6][130, 17] = 8
    metrics = analyse(frames)
    for lag in (1, 3, 6):
        m = metrics[str(lag)]
        assert m["peak_position"] == [6, 17, 130]
        assert m["flashes_8_per_million"] == pytest.approx(1e6 / (32 * 160 * (13 - 2 * lag)))
    with pytest.raises(ValueError):
        analyse(frames[:2])


def test_report_compares_native_crops_and_rejects_incomplete_run(tmp_path):
    case = dict(title="Test </script>", pose=100, start=155, warm=9, held=7, motion=7, timing=[99, 1, 2],
                input=[4, 4], output=[8, 8], regions={"test": [2, 1, 7, 5]}, motion_region=[0, 0, 8, 8], plays=8)
    root = tmp_path / "raw" / "scene"
    ref = root / "reference"
    ref.mkdir(parents=True)
    Image.new("RGB", (8, 8)).save(ref / "mean.png")
    write_json(ref / "errors.json", {})
    write_json(root / "run.json", dict(case=case))
    for side in ("before", "after"):
        base = root / side
        base.mkdir()
        for name in ("tlog", "replay.log"):
            (base / name).write_text("PT wavefront pipeline active\nsource-lit PT denoised and upscaled\n"
                                     "source-lit path tracing dispatched at 4x4 (1 spp), render 4x4\n")
        (base / "time").write_text("frame 99 cpu 0.0 gpu 8.1\n" * 2)
        for mode in ("held", "motion"):
            (base / mode).mkdir()
            for i, path in enumerate(paths(base, case, mode)):
                image = Image.new("RGB", (8, 8))
                if i == 3 and side == "before":
                    image.putpixel((3, 4), (255, 255, 255))
                image.save(path)
    suite = {"scene": case}
    report(tmp_path, suite)
    scene = json.loads((tmp_path / "results.json").read_text())["scene"]
    assert "Test </script>" not in (tmp_path / "index.html").read_text()
    values = scene["before"]["held"]["scores"]["test"]
    assert values["3"]["peak_position"] == [3, 3, 4]
    assert values["reference_mae"] == pytest.approx(255 / (7 * 5 * 4))
    assert scene["after"]["held"]["scores"]["test"]["reference_mae"] == 0
    log = root / "after" / "tlog"
    valid = log.read_text()
    log.write_text(valid + "the pictures from here on are wrong")
    with pytest.raises(ValueError, match="incorrect rendering"):
        report(tmp_path, suite)
    log.write_text(valid)
    (root / "after" / "held" / "hold_100_11.png").unlink()
    with pytest.raises(FileNotFoundError):
        report(tmp_path, suite)
