"""Offline reference tests using synthetic inputs."""
import numpy as np
import pytest


@pytest.mark.parametrize('family', ['cliff', 'stone', 'leaf', 'bark'])
def test_material_channels(family):
    pytest.importorskip("PIL")
    from scenery.finish import bake

    pixels = np.random.default_rng(6).integers(0, 256, (64, 64, 4), dtype='u1')
    color, normal, orm = bake(pixels, family, (64, 64), 45)
    if family == 'bark':
        assert np.all(color[:, :, 3] == 255)
    else:
        assert np.array_equal(color[:, :, 3], pixels[:, :, 3] if family == 'leaf' else orm[:, :, 2])
    assert np.allclose(np.linalg.norm(normal/127.5-1, axis=-1), 1., atol=.009)
    assert all(np.ptp(layer) > 0 for layer in orm.transpose(2, 0, 1))
    for result, repeat in zip((color, normal, orm), bake(pixels, family, (64, 64), 45)):
        assert np.array_equal(result, repeat)


def test_pine_mesh():
    from scenery.pine import snow_pine

    p = np.array([[0., 0., .7], [.5, .3, 3.], [0., 0., 6.]])
    g = (p, np.array([[0, 1, 2]]), np.zeros((3, 2)), np.tile([1., 0., 0.], (3, 1)))
    for vert, faces, uv, normals in snow_pine(g, g):
        assert 1 < len(faces) < 65535//6
        assert 0 <= faces.min() <= faces.max() < len(vert)
        assert np.isfinite(vert).all() and np.all(np.abs(uv) <= 1.)
        assert np.allclose(np.linalg.norm(normals, axis=1), 1.)


def test_canyon_welds_different_uvs_before_displacement():
    from scenery.canyon import sandstone

    positions = np.array([[0, 0, 4], [0, 8, 4], [0, 8, 12], [0, 0, 12]])
    ts = np.zeros((2, 3, 5))
    ts[:, :, :3] = positions[[[0, 2, 1], [0, 3, 2]]]
    ts[1, :, 3:] = [-.25, .6]
    tex = np.full((8, 4, 4), 120, dtype=np.uint8)
    p, f, uv, normals = sandstone(ts, tex, 2)
    assert p.shape == (30, 3) and f.shape == (32, 3)
    assert len(np.unique(p, axis=0)) == 25
    assert len(np.unique(uv, axis=0)) == 2
    assert f.min() == 0 and f.max() == len(p) - 1
    assert np.allclose(np.linalg.norm(normals, axis=1), 1)
    assert np.all(np.isfinite(uv)) and np.ptp(p[:, 0]) > .05
    edge = np.isin(p[:, 1], [0, 8]) | np.isin(p[:, 2], [4, 12])
    assert edge.sum() == 18 and np.all(p[edge, 0] == 0)
    assert np.array_equal(sandstone(ts, tex, 2)[0], p)
    with pytest.raises(ValueError):
        sandstone(ts, tex, 6)


def test_canyon_relief_prevents_fold_at_shared_edge():
    from scenery.canyon import _limit_relief

    p = np.array([[0., 0., 0.], [0., 2., 0.], [1., 0., 0.], [0., 0., .03]])
    faces = np.array([[0, 1, 2], [1, 0, 3]])
    delta = np.array([[0., 0., .4], [0., 0., .4], [0., 0., .4], [0., 0., 0.]])

    def area_normal(points):
        a, b, c = points[faces.T]
        return np.cross(b - a, c - a)

    source = area_normal(p)
    assert (source * area_normal(p + delta)).sum(1).min() < 0
    relief = _limit_relief(p, faces, delta)
    assert np.all((source * area_normal(relief)).sum(1) > 0)
    assert np.all(relief[:2, 2] > 0)


def test_dead_grass_tracks_roots_and_keeps_tall_blades_green():
    from scenery.grass import straw_colors

    roots = np.random.default_rng(112).uniform(-5., 5., (128, 2))
    rgb = np.tile([76, 112, 36], (128, 3, 1))
    profile = [.4, .7, 1.]
    h = np.tile([.009, .04], 64)
    colors, amount = straw_colors(roots, h, rgb / 255., profile)
    assert np.all(amount[1::2] == 0)
    assert np.array_equal(colors[1::2], rgb[1::2])
    assert 0 < np.count_nonzero(amount > .5) < 64
    assert np.all(colors[amount > .7, -1, 0] > colors[amount > .7, -1, 1])
    sub = slice(98, 16, -3)
    other, _ = straw_colors(roots[sub], h[sub], rgb[sub] / 255., profile)
    assert np.array_equal(other, colors[sub])
