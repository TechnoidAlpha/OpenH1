"""Refine static rock meshes in model space, retaining their original UV charts."""

import numpy as np


# Corner relaxation, bedding, joint depth and chipping, respectively.
_SHAPES = {
    "beach": (1.00, 1.00, 1.00, 1.00),
    "desert": (0.76, 1.65, 1.10, 0.86),
    "forest": (1.18, 0.75, 0.84, 0.78),
    "snow": (0.95, 0.82, 1.18, 0.68),
    "volcanic": (0.52, 0.66, 1.54, 1.65),
}
PROFILES = tuple(_SHAPES)


def _areas(p, faces):
    a, b, c = p[faces].transpose(1, 0, 2)
    return np.cross(c - a, b - a)


def clockwise(positions, faces, source_normals):
    """Recover winding from authored normals when strip parity is unavailable."""
    result = np.array(faces, dtype=np.int64, copy=True)
    areas = _areas(np.asarray(positions, dtype=float), result)
    flipped = (areas * np.asarray(source_normals)[result].sum(axis=1)).sum(axis=1) < 0
    result[flipped] = result[flipped][:, [1, 0, 2]]
    return result


def _edges(faces):
    pairs = faces[:, [[0, 1], [1, 2], [2, 0]]].reshape(-1, 2)
    return np.unique(np.sort(pairs, axis=1), axis=0, return_inverse=True, return_counts=True)


def _subdivide(p, faces, uv):
    edges, index, _ = _edges(faces)
    a, b, c = faces.T
    d, e, f = index.reshape(-1, 3).T + len(p)
    refined = np.column_stack([a, d, f, d, b, e, e, c, f, d, e, f])
    return (np.vstack([p, p[edges].mean(axis=1)]), refined.reshape(-1, 3),
            np.vstack([uv, uv[edges].mean(axis=1)]))


def _geometry(p, faces):
    # A UV split needs separate indices for interpolation, but exactly one
    # position for displacement, smoothing and evaluating surface normals.
    points, chart = np.unique(p, axis=0, return_inverse=True)
    chart = chart.ravel()
    triangles = chart[faces]
    edges, _, counts = _edges(triangles)
    locked = np.zeros(len(points), dtype=bool)
    locked[edges[counts != 2]] = True  # Preserve open borders between parts.
    return points, chart, triangles, edges, locked


def _normals(p, faces):
    n = np.zeros_like(p)
    areas = _areas(p, faces)
    for i in range(3):
        np.add.at(n, faces[:, i], areas)
    lengths = np.linalg.norm(n, axis=1)
    n[lengths == 0] = [0, 0, 1]
    return n / np.where(lengths == 0, 1, lengths)[:, None]


def _move(p, delta, faces, locked):
    """Limit each move on narrow triangles to preserve their signed area."""
    delta[locked] = 0
    areas = _areas(p, faces)
    minimum = 0.15 * (areas * areas).sum(axis=1)
    for _ in range(8):
        moved = p + delta
        bad = (_areas(moved, faces) * areas).sum(axis=1) < minimum
        if not bad.any():
            return moved
        delta[np.unique(faces[bad])] *= 0.5
    # Drop this step if a pathological sliver still resists the move.
    return p


def _relief(p, profile):
    _, bedding, depth, chipping = _SHAPES[profile]
    a, b, c = (p @ np.array([[.81, -.33, .42], [.50, .84, -.29], [-.18, .44, .87]])).T
    warp = np.sin(6*a + 1.8*b) + np.sin(4.7*b - 3.1*c) + np.sin(7.1*c + 2.8*a)
    ridge = np.abs(np.sin(9*a + 5*b + 1.8*c + .27*warp))
    seam = np.abs(np.sin(3.8*a - 4*c + 1.3*b + .27*warp + .24*np.sin(16*b)))
    fault = 2.9*a + 1.13*b - 3.6*c + .13*warp + .14*np.sin(10*b - 2*c)
    bed = 4.27*c + .96*a + .39*b + .09*warp
    chip = np.maximum(0, np.sin(17*b + 6*a - 13*c) * np.cos(12*c - 7*b))
    cuts = .018*np.maximum(0, 1 - seam/.22) + .012*np.maximum(0, 1 - np.abs(np.cos(fault))/.19)
    return (.009*warp + .011*np.minimum(ridge, .57) - depth*cuts +
            .006*bedding*np.tanh(6*np.sin(bed*4.6)) - .009*chipping*chip)


def refine(positions, faces, uv, profile="beach", levels=3):
    """Return positions, clockwise triangles, UVs and smooth normals.

    Input faces must be clockwise triangles. Each step splits a triangle
    into four. Level zero only cleans degenerates and computes normals.
    No input is modified. All distances are relative to the model bounds.
    """
    if profile not in _SHAPES:
        raise ValueError(f"unknown rock profile {profile!r}")
    if isinstance(levels, bool) or not isinstance(levels, (int, np.integer)) or not 0 <= levels <= 5:
        raise ValueError("levels must be an integer between 0 and 5")
    p = np.asarray(positions, dtype=float)
    f = np.asarray(faces)
    uv = np.array(uv, dtype=float, copy=True)
    if p.ndim != 2 or p.shape[1] != 3 or uv.shape != (len(p), 2):
        raise ValueError("expected N x 3 positions and N x 2 UVs")
    if not np.isfinite(p).all() or not np.isfinite(uv).all():
        raise ValueError("nonfinite position or UV")
    if (f.ndim != 2 or f.shape[1] != 3 or not f.size or f.dtype.kind not in "iu"
            or f.min() < 0 or f.max() >= len(p)):
        raise ValueError("expected valid triangle indices")
    f = f.astype(np.int64)
    origin = p.min(axis=0) + .5 * np.ptp(p, axis=0)
    scale = np.ptp(p, axis=0).max() / 1.5
    if not np.isfinite(scale) or scale <= 0:
        raise ValueError("invalid mesh extent")
    p = (p - origin) / scale
    f = f[np.linalg.norm(_areas(p, f), axis=1) > 1e-13]
    if not len(f):
        raise ValueError("no usable triangles")
    for level in range(levels):
        p, f, uv = _subdivide(p, f, uv)
        points, chart, triangles, edges, locked = _geometry(p, f)
        neighbors = np.zeros_like(points)
        for a, b in (edges.T, edges.T[::-1]):
            np.add.at(neighbors, a, points[b])
        degree = np.bincount(edges.ravel(), minlength=len(points))
        neighbors /= np.maximum(degree, 1)[:, None]
        locked |= degree == 0
        weight = _SHAPES[profile][0] * .275 * .86**level
        points = _move(points, weight * (neighbors - points), triangles, locked)
        p = points[chart]
    points, chart, triangles, _, locked = _geometry(p, f)
    if levels:
        normals = _normals(points, triangles)
        height = _relief(points, profile) * np.clip((normals[:, 2] + 1) * 1.5, 0, 1)
        points = _move(points, normals * height[:, None], triangles, locked)
    return points[chart] * scale + origin, f, uv, _normals(points, triangles)[chart]
