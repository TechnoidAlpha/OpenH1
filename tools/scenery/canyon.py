"""Visual-only Blood Gulch cliff reference in Xbox world coordinates."""

import numpy as np


def _unit(v):
    return v / np.maximum(1e-10, np.linalg.norm(v, axis=-1, keepdims=True))


def _normals(p, f):
    n = np.zeros_like(p)
    a, b, c = p[f.T]
    faces = _unit(np.cross(b - a, c - a))
    for k in f.T:
        np.add.at(n, k, faces)
    return _unit(n)


def _split(vertices, faces):
    pairs = faces[:, [0, 1, 1, 2, 2, 0]].reshape(-1, 2)
    keys = pairs.min(1) * len(vertices) + pairs.max(1)
    edges, ids = np.unique(keys, return_inverse=True)
    x, y = np.divmod(edges, len(vertices))
    a, b, c = faces.T
    e, g, h = (ids.reshape(-1, 3) + len(vertices)).T
    parts = [[a, e, h], [e, b, g], [h, g, c], [e, g, h]]
    f = np.stack(parts, axis=1).transpose(2, 1, 0).reshape(-1, 3)
    return np.vstack((vertices, (vertices[x] + vertices[y]) * 0.5)), f


def _sample(a, x, y):
    w, h = a.shape[1], a.shape[0]
    i, j = np.floor(x).astype(int), np.floor(y).astype(int)
    u, v = x - i, y - j
    return (1 - v) * ((1 - u) * a[j % h, i % w] + u * a[j % h, (i + 1) % w]) + v * (
        (1 - u) * a[(j + 1) % h, i % w] + u * a[(j + 1) % h, (i + 1) % w]
    )


def _edge_weight(faces, count):
    """Pin the open rim and floor. Ease into the displaced surface over four rows."""
    pairs = faces[:, [0, 1, 1, 2, 2, 0]].reshape(-1, 2)
    keys = pairs.min(1) * count + pairs.max(1)
    edges, n = np.unique(keys, return_counts=True)
    a, b = np.divmod(edges, count)
    weight = np.ones(count)
    weight[a[n == 1]] = 0
    weight[b[n == 1]] = 0
    for _ in range(3):
        old = weight.copy()
        np.minimum.at(weight, a, old[b] + 0.25)
        np.minimum.at(weight, b, old[a] + 0.25)
    return weight * weight * (3 - 2 * weight)


def _limit_relief(p, faces, delta):
    """Keep each displaced face oriented with its original BSP triangle.

    Faces on adjacent sides of a sharp bend can fold when their shared
    edge moves. Limit the shared vertices using the tightest adjoining
    triangle. Separate intersection tests are needed for distant surfaces.
    """
    a, b, c = p[faces.T]
    normal = _unit(np.cross(b - a, c - a))
    # Bound each projected move by a fraction of the smallest altitude.
    # The sum of the three barycentric gradient norms times this bound
    # stays below one, so the projected mapping cannot reverse direction.
    longest = np.maximum.reduce(
        [np.linalg.norm(v, axis=1) for v in (b - a, c - a, c - b)]
    )
    height = np.linalg.norm(np.cross(b - a, c - a), axis=1) / np.maximum(longest, 1e-12)
    scale = np.ones(len(p))
    for indices in faces.T:
        tangent = np.linalg.norm(np.cross(normal, delta[indices]), axis=1)
        np.minimum.at(scale, indices, 0.28 * height / np.maximum(1e-12, tangent))
    # Feather the transition across neighboring rows to avoid a sharp ridge.
    for _ in range(3):
        limit = scale[faces].min(axis=1) + 0.25
        for indices in faces.T:
            np.minimum.at(scale, indices, limit)
    return p + delta * scale[:, None]


def sandstone(triangles, rgba, levels=5):
    """Return world XYZ, CCW indices, original UVs and world normals.

    Split UVs and positions in parallel. Matching face order lets every UV
    chart share one displaced position and normal at each seam.
    """
    t = np.asarray(triangles, dtype=np.float64)
    if t.ndim != 3 or t.shape[1:] != (3, 5) or not len(t) or not np.isfinite(t).all():
        raise ValueError("Expected finite XYZUV triangles")
    if (
        rgba.dtype != np.uint8
        or rgba.ndim != 3
        or min(rgba.shape[:2]) < 1
        or rgba.shape[2] < 3
    ):
        raise ValueError("Expected byte RGB or RGBA")
    if not isinstance(levels, int) or not 0 <= levels <= 5:
        raise ValueError("Expected 0 to 5 subdivision levels")
    corners = t[:, [0, 2, 1]].reshape(-1, 5).copy()
    corners[:, :3] = corners[:, :3].round(4)
    chart, cf = np.unique(corners, axis=0, return_inverse=True)
    p, f = np.unique(corners[:, :3], axis=0, return_inverse=True)
    f, cf = f.reshape(-1, 3), cf.reshape(-1, 3)
    uv = chart[:, 3:]
    for _ in range(levels):
        p, f = _split(p, f)
        uv, cf = _split(uv, cf)
    weld = np.empty(len(uv), dtype=int)
    weld[cf.ravel()] = f.ravel()
    # Follow the original iron streaks, suppressing tiny compression blocks
    # before they can become facets. Negative UV islands wrap on both axes.
    atlas = rgba[:, :, :3] @ np.array([0.34, 0.56, 0.10]) / 255.0
    for step in (1, 2, 4):
        for axis in (0, 1):
            atlas = 0.5 * atlas + 0.25 * (
                np.roll(atlas, step, axis) + np.roll(atlas, -step, axis)
            )
    v, u = (uv[:, ::-1] * atlas.shape - 0.5).T
    value = _sample(atlas, u, v)
    streak = np.bincount(weld, weights=value) / np.bincount(weld)
    # The long axes follow small changes in the cliff's original mapping.
    # Vary their width without adding horizontal bands across the wall.
    noise = np.random.default_rng(4085).uniform(-1, 1, (512, 512))
    drip = _sample(noise, u * 0.094, v * 0.011)
    grooves = _sample(noise, u * 0.246 + 0.42 * drip, v * 0.042)
    fluting = np.bincount(weld, weights=drip + 0.42 * grooves) / np.bincount(weld)
    x, y, z = p.T
    chips = _sample(
        noise, x * 1.82 + y * 0.73 + z * 0.24, y * 1.37 - x * 0.62 + z * 0.61
    )
    # Deepen the long iron-rich ribs while eroding isolated chips in the
    # troughs. Preserve shared edges at the floor and rim.
    wear = np.clip(0.48 - 1.35 * fluting + 0.58 * chips, 0, 1)
    fracture = np.maximum(0, 1 - np.abs(grooves + 0.32 * drip) / 0.29)
    fracture = np.bincount(weld, weights=fracture) / np.bincount(weld)
    rib = np.tanh(1.64 * fluting)
    offset = (
        np.clip((streak - 0.33) * 2.65, -0.33, 0.33)
        + 0.246 * rib
        + (0.027 + 0.038 * wear) * chips
        - 0.083 * wear * fracture
    )
    weight = _edge_weight(f, len(p)) * np.clip((z - 1.1) / 3, 0, 1)
    p = _limit_relief(p, f, _normals(p, f) * (weight * offset)[:, None])
    return p[weld], cf, uv, _normals(p, f)[weld]
