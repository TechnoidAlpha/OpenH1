"""Synthetic static mesh checks, independent of retail map data."""

import numpy as np
import pytest

from tools.rock_study.mesh import PROFILES, clockwise, refine


# Two triangles connected by a diagonal UV seam.
P = np.array([[0., 0., 0.], [0., 1., 0.], [1., 1., 0.],
              [1., 1., 0.], [1., 0., 0.], [0., 0., 0.]])
UV = P[:, :2].copy()
UV[3:, 0] += 2
F = np.array([[0, 1, 2], [3, 4, 5]])


def test_split_seam_and_winding():
    p, f, uv, normals = refine(P, F, UV)
    assert f.shape == (2 * 4**3, 3)
    assert np.array_equal(uv[:len(UV)], UV)
    assert np.allclose(np.linalg.norm(normals, axis=1), 1)
    assert np.all(normals[:, 2] > 0)
    a, b, c = p[f].transpose(1, 0, 2)
    assert np.all(np.cross(c - a, b - a)[:, 2] > 0)
    for t in np.arange(9) / 8:
        i, = np.flatnonzero((uv == [t, t]).all(axis=1))
        j, = np.flatnonzero((uv == [2+t, t]).all(axis=1))
        assert np.array_equal(p[i], p[j])
        assert np.array_equal(normals[i], normals[j])
    assert np.allclose(p[:len(P)], P)  # Open border remains fixed.


def test_source_normals_correct_strip_parity():
    flipped = F.copy()
    flipped[1] = flipped[1, [1, 0, 2]]
    expected = np.tile([0, 0, 1], (len(P), 1))
    assert np.array_equal(clockwise(P, flipped, expected), F)
    _, f, _, normals = refine(P, np.vstack([F, [0, 0, 1], [2, 3, 0]]), UV, levels=0)
    assert np.array_equal(f, F)
    assert np.array_equal(normals, expected)


def test_profiles_scale_and_determinism():
    outputs = []
    for profile in PROFILES:
        p, f, uv, normals = refine(P, F, UV, profile)
        p2, f2, uv2, normals2 = refine(P * 17 + 4, F, UV, profile)
        np.testing.assert_allclose(p * 17 + 4, p2)
        np.testing.assert_allclose(normals, normals2, atol=1e-12)
        assert np.array_equal(f, f2) and np.array_equal(uv, uv2)
        assert all(not np.allclose(p, other) for other in outputs)
        outputs.append(p)


def test_thin_triangle_stays_oriented():
    p = np.array([[0, 0, 0], [.3, 1e-7, 0], [1, 0, 0]], dtype=float)
    q, f, _, normals = refine(p, [[0, 1, 2]], p[:, :2], "volcanic")
    a, b, c = q[f].transpose(1, 0, 2)
    assert np.all(np.cross(c - a, b - a)[:, 2] > 0)
    assert np.isfinite(normals).all()


@pytest.mark.parametrize("kwargs", [{"levels": -1}, {"levels": 1.5}, {"levels": 12}, {"profile": "unknown"}])
def test_reject_invalid_settings(kwargs):
    with pytest.raises(ValueError):
        refine(P, F, UV, **kwargs)


@pytest.mark.parametrize("faces", [[[-1, 1, 2]], [[0, 1, 6]], [[0, 0, 2]], [[0., 1., 2.]]])
def test_reject_bad_indices(faces):
    with pytest.raises(ValueError):
        refine(P, faces, UV)


def test_invalid_vertices():
    with pytest.raises(ValueError):
        refine(P, F, UV[:-1])
    with pytest.raises(ValueError):
        refine(P, F, UV * np.nan)
