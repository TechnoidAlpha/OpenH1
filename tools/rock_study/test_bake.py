"""Map-independent tests of the reader, pose and sidecar writer."""

import json
from types import SimpleNamespace

import numpy as np

from tools import pt_rocks as rocks


def test_strip_including_degenerate_bridges():
    indices = np.array([0, 1, 2, 3, 3, 4, 4, 5, 6])
    assert rocks.strip(indices).tolist() == [[0, 1, 2], [2, 1, 3], [4, 5, 6]]
    assert rocks.strip(indices[:2]).shape == (0, 3)


def test_placement_basis():
    quarter = np.pi / 2
    assert np.allclose([1., 0., 0.] @ rocks.rotation([quarter, 0., 0.]), [0., 1., 0.])
    assert np.allclose([1., 0., 0.] @ rocks.rotation([0., quarter, 0.]), [0., 0., 1.])
    m = rocks.rotation([.72, -.29, .35])
    assert np.allclose(m @ m.T, np.eye(3))
    assert np.isclose(np.linalg.det(m), 1.)


def test_terrain_selection():
    assert rocks.ground_material(r"levels\b40\shaders\b40_cliff_cmapb")
    assert rocks.ground_material("levels/b30/shaders/beach")
    assert not rocks.ground_material(r"levels\b40\shaders\b40_cliffmetal")
    assert not rocks.ground_material(r"levels\beach\shaders\sky")


def test_bake_variants_and_bsp_mask(tmp_path, monkeypatch):
    cache = SimpleNamespace(instances=[("scnr", "sample", 100), ("mode", "stone", 200)], data=b"sample")
    p = np.array([[0., 0., 1.], [1., 0., -1.], [-.5, .9, -1.], [-.5, -.9, -1.]])
    faces = np.array([[0, 2, 1], [0, 3, 2], [0, 1, 3], [1, 2, 3]])
    ground = np.array([[[-4., -4., 0.], [4., -4., 0.], [0., 4., 0.]]])
    item = dict(model=1, index=4, position=[0., 0., 0.], angles=[0., 0., 0.], bsp_mask=2)
    monkeypatch.setattr(rocks, "XboxMap", lambda path: cache)
    monkeypatch.setattr(rocks, "placements", lambda *_: [item.copy()])
    monkeypatch.setattr(rocks, "terrain", lambda *_: [(0, ground), (1, ground)])
    monkeypatch.setattr(rocks, "shapes", lambda *_: [
        (dict(permutation=i), (p+[0., 0., height], faces, p[:, :2], p))
        for i, height in enumerate([0., 3.])
    ])
    rocks.bake(tmp_path/"sidewinder.map", tmp_path, levels=1)
    output = tmp_path/"sidewinder"
    info = json.loads((output/"rocks.json").read_text())
    assert info["profile"] == "snow" and info["profile_id"] == 3
    assert [v["permutation"] for v in info["models"]["1"]["shapes"]] == [0, 1]
    assert [(c["bsp"], c["permutation"]) for c in info["placements"][0]["contacts"]] == [(1, 0)]
    with np.load(output/"rock-1-0.npz") as data:
        assert np.array_equal(data["source_position"], p.astype("f4"))
        assert data["refined_face"].shape == (16, 3)
