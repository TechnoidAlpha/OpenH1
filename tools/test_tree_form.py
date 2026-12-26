"""Exercise the offline tree geometry pass without retail assets."""

import numpy as np
import pytest
from scenery.tree_form import refine


def stem():
    # Pentagonal trunk with a vertical UV seam and two open ends.
    theta = np.arange(6) * (2 * np.pi / 5)
    theta[-1] = 0
    radial = np.column_stack([np.cos(theta), np.sin(theta), np.zeros(6)])
    p = np.vstack([radial * 0.1, radial * 0.062 + [0, 0, 2]])
    i = np.arange(5)
    f = np.column_stack((i, i + 6, i + 1, i + 1, i + 6, i + 7)).reshape(-1, 3)
    uv = np.column_stack([np.tile(np.linspace(0, 1, 6), 2), np.repeat([1.0, 0.0], 6)])
    return p, f, uv, np.tile(radial, (2, 1))


def leaves():
    p = np.array(
        [[0.08, -0.18, 1.0], [0.08, 0.18, 1.0], [0.82, 0.18, 1.0], [0.82, -0.18, 1.0]]
    )
    f = np.array([[0, 1, 2], [0, 2, 3]])
    uv = np.array([[0.0, 0.0], [0.0, 1.0], [1.0, 1.0], [1.0, 0.0]])
    return p, f, uv, np.tile([0.0, 0.0, 1.0], (4, 1))


def areas(p, f):
    a, b, c = p[f.T]
    return np.cross(c - a, b - a)


def test_bindings_and_tiers():
    row = {"path": "tree_pine"}
    parts = [
        ({"material": "leaf", "flags": 2}, leaves()),
        ({"material": "bark"}, stem()),
    ]
    assert refine(row, parts, 0) is parts
    mid = refine(row, parts, 1)
    near = refine(row, parts)
    with pytest.raises(ValueError):
        refine(row, parts, 3)
    for i, (part, (original, faces, uv, _)) in enumerate(parts):
        assert near[i][0] is mid[i][0] is part
        assert len(mid[i][1][1]) == 4 * len(faces) < len(near[i][1][1])
        p, f, tex, n = near[i][1]
        assert f.min() >= 0 and f.max() < len(p)
        assert np.isfinite(p).all() and np.isfinite(tex).all()
        assert np.allclose(np.linalg.norm(n, axis=1), 1.0)
        assert np.all((areas(p, f) * n[f].mean(axis=1)).sum(1) > 0)
        assert np.array_equal(tex[: len(uv)], uv)
        for a, b in zip(near[i][1], refine(row, parts)[i][1]):
            assert np.array_equal(a, b)
        assert np.array_equal(p[: len(original)], original)
    # Primary cutout is cupped. A smaller, oblique spray uses the same atlas.
    p, f, tex, n = near[0][1]
    assert p[4:9, 2].min() > 1
    assert np.array_equal(tex[-4:], leaves()[2])
    assert np.ptp(p[-4:, 2]) > 0.05


@pytest.mark.parametrize(
    "name", ["tree_leafy_fallentrunk", "tree_leafy_stump", "tree_desert_dead"]
)
def test_bark_seam_and_winding(name):
    src = stem()
    [(_, (p, f, uv, _))] = refine({"path": name}, [({"material": "bark"}, src)])
    left = p[np.isclose(uv[:, 0], 0)]
    right = p[np.isclose(uv[:, 0], 1)]
    assert len(left) == len(right) == 9
    assert {tuple(v) for v in left} == {tuple(v) for v in right}
    # Both open borders stay aligned with unmodified neighboring materials.
    for z in (0.0, 2.0):
        assert np.count_nonzero(p[:, 2] == z) == 41
    assert np.all((areas(p, f) * np.repeat(areas(*src[:2]), 64, axis=0)).sum(1) > 0)
    assert np.any(np.linalg.norm(p[:, :2], axis=1) > 0.082)


def test_leaf_only_uses_original_sheet_without_invented_stem():
    row = {"path": "tree_wall1"}
    card = leaves()
    [(_, (p, f, uv, _))] = refine(row, [({"material": "leaf"}, card)])
    assert len(f) == 4 * len(card[1])
    assert np.allclose(p[:4], card[0])
    assert np.allclose(uv[:4], card[2])


def test_sapling_branch_follows_painted_stem_and_closes():
    # A rising stem with the UV of a fork on the leaf atlas. The nearest
    # trunk vertex to the center of the card would make a horizontal bar.
    p = np.array(
        [[0.05, 0.0, 0.81], [0.27, 0.0, 1.05], [0.38, -0.15, 1.22], [0.38, 0.19, 1.22]]
    )
    atlas = np.array([[0.277, 1.0], [0.279, 0.598], [0.03, 0.17], [0.65, 0.17]])
    f = np.array([[0, 2, 1], [0, 1, 3], [2, 3, 1]])
    normals = np.tile([-0.75, 0.0, 0.66], (4, 1))
    parts = [
        ({"material": "bark"}, stem()),
        ({"material": "leaf"}, (p, f, atlas, normals)),
    ]
    row = {"path": "tree_leafy_sapling"}
    bark = refine(row, parts[:1])[0][1]
    points, faces, _, _ = refine(row, parts)[0][1]
    twig = points[len(bark[0]) :]
    assert len(twig) == 12
    assert np.allclose(twig[:5].mean(0), p[0])
    assert np.allclose(twig[10], p[1])
    assert np.linalg.norm(twig[0] - p[0]) < 0.005
    assert twig[0, 2] < twig[5, 2] < twig[10, 2]
    topology = faces[len(bark[1]) :]
    pairs = topology[:, [[0, 1], [1, 2], [2, 0]]].reshape(-1, 2)
    _, counts = np.unique(np.sort(pairs, axis=1), axis=0, return_counts=True)
    assert (counts == 2).all()
