"""Synthetic rocks and terrain for the offline footprint bake."""

import json

import numpy as np
import pytest

from tools.rock_study.contact import contact


def box(zs=(-1, 1)):
    square = [(-1, -1), (1, -1), (1, 1), (-1, 1)]
    p = np.array([(x, y, z) for z in zs for x, y in square], dtype=float)
    f = []
    for j in range(len(zs) - 1):
        for i in range(4):
            a = 4 * j + i
            b = 4 * j + (i + 1) % 4
            f.extend([(a, b, b + 4), (a, b + 4, a + 4)])
    return p, np.array(f)


def floor(z=0):
    corners = np.array([[-2, -2, z], [2, -2, z], [2, 2, z], [-2, 2, z]], dtype=float)
    return corners[[[0, 1, 2], [2, 3, 0]]]


def test_sloped_terrain():
    p, f = box()
    g = floor()
    g[:, :, 2] = g[:, :, 0] * 0.25 - g[:, :, 1] * 0.125
    off = [21, -15, 48]
    g[0] = g[0, ::-1]
    result = contact(p + off, f, g + off)
    json.dumps(result, allow_nan=False)
    assert result["center"] == pytest.approx(off[:2])
    assert result["plane"] == pytest.approx([0.25, -0.125, 48])
    angle = np.arange(48) * (2 * np.pi / 48)
    expected = 1 / np.maximum(np.abs(np.sin(angle)), np.abs(np.cos(angle)))
    assert result["radii"] == pytest.approx(expected)


def test_cut_on_shared_edges():
    p, f = box((-1, 0, 1))
    result = contact(p, f, floor())
    assert result["radii"][0] == pytest.approx(1)
    assert result["radii"][6] == pytest.approx(np.sqrt(2))


def test_finite_terrain():
    p, f = box()
    assert contact(p, f, floor()[:1]) is None
    assert contact(p, f, floor() * 0.2) is None
    assert contact(p, f, floor()[:, :, [0, 2, 1]]) is None
    assert contact(p, f, np.zeros_like(floor())) is None
    assert contact(p, f, np.vstack([floor(-0.4), floor(0.4)])) is None


@pytest.mark.parametrize("z", [-2, -1, 1, 2])
def test_clear_or_tangent(z):
    p, f = box()
    assert contact(p, f, floor(z)) is None


def test_invalid_data():
    p, f = box()
    assert contact(p, f, []) is None
    with pytest.raises(ValueError):
        contact(p, f - 1, floor())
    p[0, 0] = np.nan
    with pytest.raises(ValueError):
        contact(p, f, floor())
