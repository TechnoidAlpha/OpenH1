"""Asset-free checks of Xbox-style foliage cards in model space."""

import numpy as np
import pytest
from scenery.shrub_form import refine


def card(shader, uv_bounds, reverse=False):
    positions = np.array(
        [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [1.0, 1.0, 0.0], [0.0, 1.0, 0.0]]
    )
    uv = np.array(uv_bounds[0]) + positions[:, :2] * np.subtract(*uv_bounds[::-1])
    faces = np.array([[0, 2, 1], [0, 3, 2]])
    normals = np.tile([0.0, 0.0, 1.0], (4, 1))
    if reverse:
        positions[:, 2] -= 0.001
        normals *= -1
        faces = faces[:, ::-1]
    return ({"path": shader, "material": "leaf"}, (positions, faces, uv, normals))


@pytest.mark.parametrize(
    ("plant", "bounds", "extra_faces"),
    [
        ("b40_snowbush", ((0, 1), (0.57, 2)), 60),
        ("c40_snowbushsmall_dark", ((0.61, 1), (0.99, 2)), 80),
        ("plant_yellowbig", ((0, 0), (1, 1)), 0),
    ],
)
def test_form(plant, bounds, extra_faces):
    source = [card("foliage", bounds)]
    saved = tuple(a.copy() for a in source[0][1])
    row = {"path": plant}
    assert refine(row, source, 0) is source
    for tier in (1, 2):
        [(part, (p, f, uv, n))] = refine(row, source, tier)
        assert part is source[0][0]
        assert 0 <= f.min() <= f.max() < len(p)
        assert np.isfinite(p).all() and np.allclose(np.linalg.norm(n, axis=1), 1)
        assert np.all(uv >= bounds[0]) and np.all(uv <= bounds[1])
        assert np.array_equal(uv[:4], saved[2])
        a, b, c = p[f.T]
        area = np.cross(c - a, b - a)
        assert np.all((area * n[f].mean(1)).sum(1) > 0)
        count = 8 if tier == 1 else 128 if extra_faces else 32
        assert len(f) == count + (extra_faces if tier == 2 else 0)
        assert np.all(area[:count, 2] > 0)
        assert 0.0001 < np.ptp(p[:, 2]) < 0.1
        for current, repeat in zip((p, f, uv, n), refine(row, source, tier)[0][1]):
            np.testing.assert_array_equal(current, repeat)
    for current, original in zip(source[0][1], saved):
        np.testing.assert_array_equal(current, original)


def test_opposite_leaf_skins_stay_apart():
    top = card("broadleaf top", ((0, 0), (0.66, 0.498)))
    bottom = card("broadleaf bottom", ((0, 0.996), (0.66, 0.498)), reverse=True)
    result = refine({"path": "c10_bigplant"}, [top, bottom])
    assert [part for part, _ in result] == [top[0], bottom[0]]
    upper, lower = [mesh[0] for _, mesh in result]
    assert np.ptp(upper[:, 2]) > 0.01
    np.testing.assert_allclose(upper[:, 2] - lower[:, 2], 0.001)


def test_partial_atlas_does_not_spawn_detached_spines():
    source = [card("fern", ((0.15, 0.4), (0.34, 0.8)))]
    row = {"path": "plant fern"}
    assert len(refine(row, source)[0][1][1]) == 128
    with pytest.raises(ValueError):
        refine(row, source, 3)


@pytest.mark.parametrize(
    "x,half,tip,count", [(0.243, 0.24, 0.0, 27), (0.781, 0.156, 0.19, 21)]
)
def test_fern_replaces_card_with_individual_pinnae(x, half, tip, count):
    # A diamond with a single root and tip like the original frond chart.
    uv = np.array([[x, 1.0], [x + half, 0.59], [x, tip], [x - half, 0.59]])
    p = np.column_stack([uv, np.zeros(4)])
    f = np.array([[0, 1, 2], [0, 2, 3]])
    n = np.tile([0.0, 0.0, 1.0], (4, 1))
    parts = [({"path": "fern", "material": "leaf"}, (p, f, uv, n))]
    row = {"path": "plant fern"}
    assert refine(row, parts, 0) is parts
    middle = refine(row, parts, 1)[0][1]
    np.testing.assert_array_equal(middle[2][:4], uv)
    assert len(middle[1]) == 8
    positions, faces, atlas, normals = refine(row, parts)[0][1]
    assert np.isfinite(positions).all() and np.allclose(
        np.linalg.norm(normals, axis=1), 1
    )
    assert np.all(atlas >= uv.min(0)) and np.all(atlas <= uv.max(0))
    np.testing.assert_array_equal(positions, refine(row, parts)[0][1][0])
    a, b, c = positions[faces.T]
    area = np.cross(c - a, b - a)
    assert np.all((area * normals[faces].sum(1)).sum(1) > 0)
    # Each pinna begins inside the stem and tapers toward the free end.
    stem = positions[:198].reshape(-1, 6, 3).mean(1)
    leaf_end = 198 + count * 39
    leaves = positions[198:leaf_end].reshape(count, 13, 3, 3)
    origins = leaves[:, 0, 1]
    assert np.allclose(origins[:, 0], stem[0, 0])
    spacing = -np.diff(origins[:-1, 1])
    assert np.all(spacing > 0)
    assert spacing[-6:].mean() < 0.7 * spacing[:6].mean()
    assert abs(leaves[-1, -1, 1, 1] - stem[-1, 1]) < 0.005
    width = np.linalg.norm(leaves[:, :, 0, :] - leaves[:, :, 2, :], axis=2)
    assert np.all(width[:, -1] < width[:, 5])
    # First primary pair is asymmetric and projects toward both margins.
    assert leaves[0, -1, 1, 0] < x - 0.5 * half
    assert leaves[1, -1, 1, 0] > x + 0.5 * half
    assert np.ptp(leaves[:, :, :, 2]) > 0.01
    # The narrower independent lobes must taper and stay on separate strips.
    lobes = positions[leaf_end:].reshape(-1, 5, 3, 3)
    assert len(lobes) > 6 * count
    widths = np.linalg.norm(lobes[:, :, 0, :] - lobes[:, :, 2, :], axis=2)
    assert np.all(widths[:, -1] < widths[:, 1])
    lobe_ids = (faces[384 + 48 * count :] - leaf_end) // 15
    assert np.all(np.ptp(lobe_ids, axis=1) == 0)


def test_broadleaf_petiole_is_closed_and_touches_leaf():
    # An open V in the original stem atlas, with a common base vertex.
    uv = np.array(
        [
            [0.938, 1.0],
            [0.884, 0.5],
            [0.938, 0.5],
            [0.992, 0.5],
            [0.884, 0],
            [0.938, 0],
            [0.992, 0],
        ]
    )
    p = np.column_stack(
        [uv[:, 0] + (1 - uv[:, 1]) * 0.25 - 0.938, abs(uv[:, 0] - 0.938), 1 - uv[:, 1]]
    )
    f = np.array([[0, 1, 2], [0, 2, 3], [1, 4, 2], [4, 5, 2], [2, 5, 3], [5, 6, 3]])
    stem = (
        {"path": "broadleaf stem", "material": "leaf"},
        (p, f, uv, np.tile([0.0, 1.0, 0.0], (7, 1))),
    )
    leaf = card("broadleaf bottom", ((0, 0.996), (0.66, 0.498)), reverse=True)
    leaf[1][0][:, 2] = 1
    source = [stem, leaf]
    row = {"path": "c10_plantclump"}
    assert refine(row, source, 0) is source
    assert len(refine(row, source, 1)[0][1][1]) == 24
    result = refine(row, source)
    pos, triangles, atlas, n = result[0][1]
    assert np.all((0.919 < atlas[:, 0]) & (atlas[:, 0] < 0.941))
    edges = triangles[:, [[0, 1], [1, 2], [2, 0]]].reshape(-1, 2)
    assert np.all(np.unique(np.sort(edges, axis=1), axis=0, return_counts=True)[1] == 2)
    assert np.allclose(np.linalg.norm(n, axis=1), 1.0)
    base, tip = pos[-2:]
    np.testing.assert_allclose(base, p[0])
    assert abs(tip[2] - 1) < 0.02
    np.testing.assert_allclose(tip[:2], [0.109 / 0.66, 0.5], atol=0.001)
    rings = pos[:-2].reshape(-1, 10, 3)
    assert np.linalg.norm(rings[1, 0] - rings[1, 5]) > np.linalg.norm(
        rings[-2, 0] - rings[-2, 5]
    )
