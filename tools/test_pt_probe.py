"""Check wavefront probe logs and mapping from replay shots to trace pixels."""
import csv
import shutil
import struct

import pytest

import pt_probe


def entry(frame, value):
    header = struct.pack(">4I", 0x50545746, frame, 0x80000000 | (657 << 16) | 1527, 0xFFFF0012)
    rows = [[0.] * 4 for _ in range(17)]
    rows[1] = (0.5, 4, 1.5, 1.5)
    rows[3] = (1, 53, 0.25, 7)
    rows[4] = (1519, 652, 2, 0.5)
    rows[5] = (value, value, value, 0.125)
    rows[6] = (0, 1, 0, 97.5)
    rows[11] = (1523, 654, 11, 0.75)
    rows[12] = (1, 1, 3, 0.3)
    rows[14] = (0, 0, 2, 4)
    rows[15] = (1, 2, 1, 0)
    rows[16] = (0.25, 0.125, 0.0625, 12)
    raw = header + b"".join(struct.pack(">4f", *row) for row in rows[1:])
    return "00:01 vulkan: PT probe " + raw.hex(" ", 4) + "\n"


def test_decode():
    data = pt_probe.decode(entry(0xFFAABBCC, 2))
    assert (data["frame"], data["x"], data["y"], data["owner"]) == (0xFFAABBCC, 1527, 657, 0xFFFF0012)
    assert data["changing_sum"] == 0.25 and data["sun_sum"] == data["initial_target"] == 1.5
    assert data["diffuse_luma"] == pytest.approx(2)
    assert data["specular_luma"] == pytest.approx(0.7152)
    assert data["gi_luma"] == pytest.approx(0.1444)
    assert data["final_diffuse_luma"] == 4
    assert data["ray_count"] == 1 and data["requested_samples"] == 2
    assert data["static_draws"] == 4 and data["cell_lights"] == 12
    assert data["di_id"] == 53 and data["di_source"] == 2 and data["gi_W"] == 11
    assert pt_probe.decode("vulkan: PT wavefront pipeline active") is None
    with pytest.raises(ValueError, match="68"):
        pt_probe.decode(entry(1, 2)[:-10])
    with pytest.raises(ValueError, match="header"):
        pt_probe.decode(entry(1, 2).replace("50545746", "12345678"))


def test_report(tmp_path, capsys):
    log, output = tmp_path / "shot.log", tmp_path / "probe.csv"
    log.write_text("startup\n" + entry(31, 9) + entry(30, 1) + entry(32, 1))
    pt_probe.report(log, output, 1)
    text = capsys.readouterr().out
    assert "frame=31" in text and "light=static/53" in text and "source=1519,652" in text
    assert "target=0.25 local_sums=0.5,0.25,1.5 changing=0.125,0.0625" in text
    with output.open() as file:
        rows = list(csv.DictReader(file))
    assert [row["frame"] for row in rows] == ["30", "31", "32"]
    assert float(rows[1]["diffuse_luma"]) == pytest.approx(9)


def test_spike_and_projection(tmp_path):
    pytest.importorskip("numpy")
    image = pytest.importorskip("PIL.Image")
    for frame in range(8, 13):
        shot = image.new("L", (12, 8), color=20)
        shot.putpixel((0, 0), 255 if frame == 10 else 0)  # outside crop
        shot.putpixel((8, 6), 200 if frame >= 10 else 10)  # a step, no flash
        shot.putpixel((7, 5), 120 if frame == 10 else 20)
        shot.putpixel((5, 4), 60 if frame == 10 else 10)
        shot.save(tmp_path / f"hold_4_{frame}.png")
    peaks = list(pt_probe.find(tmp_path, (2, 2, 10, 7), lag=2, trace=(6, 4), top=2))
    assert peaks == [(tmp_path / "hold_4_10.png", 100, 7, 5, 3, 2),
                     (tmp_path / "hold_4_10.png", 50, 5, 4, 2, 2)]
    with pytest.raises(ValueError, match="crop"):
        list(pt_probe.find(tmp_path, (0, 0, 16, 8)))
    (tmp_path / "hold_4_9.png").unlink()
    with pytest.raises(ValueError, match="consecutive"):
        list(pt_probe.find(tmp_path))


@pytest.mark.skipif(not shutil.which("glslangValidator"), reason="requires glslangValidator")
def test_probe_overrides(tmp_path):
    pt_probe.build(tmp_path)
    names = {f"lt2_pt_wf_{name}.comp.spv" for name in ("di_unified", "di_shade_unified", "combine", "reuse")}
    assert {p.name for p in tmp_path.iterdir()} == names
    for name in names:
        assert (tmp_path / name).read_bytes()[:4] == b"\x03\x02\x23\x07"
