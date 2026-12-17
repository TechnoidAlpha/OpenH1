"""Intersect a static rock with terrain and fit the study shader's radial contour."""

import numpy as np


SLICES = 48
_ANGLES = np.arange(SLICES) * (2 * np.pi / SLICES)
_DIRECTIONS = np.stack((np.cos(_ANGLES), np.sin(_ANGLES)), axis=1)


def _cross(a, b):
    return a[..., 0] * b[..., 1] - a[..., 1] * b[..., 0]


def _segments(rock, ground, normal, eps):
    """Cut each rock face by its paired ground plane, then clip to the ground triangle."""
    d = np.einsum("ijk,ik->ij", rock - ground[:, :1], normal)
    d[np.abs(d) <= eps] = 0
    # Include cuts along an entire rock edge, excluding coplanar faces and lone points.
    below = (d < 0).sum(axis=1) == 1
    valid = below | ((d > 0).sum(axis=1) == 1)
    d, rock, ground = d[valid], rock[valid], ground[valid]
    # Use the side with a single vertex as the common end of both crossing edges.
    anchor = np.where(below[valid], d.argmin(axis=1), d.argmax(axis=1))
    rows = np.arange(len(d))
    a = rock[rows, anchor]
    height = d[rows, anchor]
    ends = []
    for k in (1, 2):
        j = (anchor + k) % 3
        t = height / (height - d[rows, j])
        ends.append(a + t[:, None] * (rock[rows, j] - a))
    start, finish = ends
    # A point lies inside if its signed distance to all three edges is nonnegative.
    xy = ground[:, :, :2]
    edge = np.roll(xy, -1, axis=1) - xy
    orientation = np.sign(_cross(edge[:, 0], edge[:, 1]))
    scale = orientation[:, None] / np.linalg.norm(edge, axis=2)
    s = _cross(edge, start[:, None, :2] - xy) * scale
    e = _cross(edge, finish[:, None, :2] - xy) * scale
    s[np.abs(s) < eps] = 0
    e[np.abs(e) < eps] = 0
    t = np.divide(s, s - e, out=np.zeros_like(s), where=s != e)
    enter = np.where(s < 0, t, 0).max(axis=1)
    leave = np.where(e < 0, t, 1).min(axis=1)
    keep = ~((s < 0) & (e < 0)).any(axis=1) & (leave > enter)
    seg = start[:, None] + np.stack((enter, leave), axis=1)[:, :, None] * (finish - start)[:, None]
    return seg[keep], np.array([np.any(d[keep] > 0), np.any(d[keep] < 0)])


def _contour(seg, eps):
    # Weight by length so dense areas of a subdivided mesh do not pull the origin.
    lengths = np.linalg.norm(seg[:, 1, :2] - seg[:, 0, :2], axis=1)
    if lengths.sum() <= eps:
        return None
    center = np.average(seg[:, :, :2].mean(axis=1), axis=0, weights=lengths)
    a = seg[:, 0, :2] - center
    delta = seg[:, 1, :2] - seg[:, 0, :2]
    det = _cross(_DIRECTIONS[:, None], delta)
    with np.errstate(divide="ignore", invalid="ignore"):
        r = _cross(a, delta) / det
        t = _cross(a, _DIRECTIONS[:, None]) / det
    hit = (np.abs(det) > eps) & (r > eps) & (t >= -1e-6) & (t <= 1 + 1e-6)
    # A partial outline on a cliff edge must not form a full ring of sediment.
    if not hit.any(axis=1).all():
        return None
    far = np.where(hit, r, -np.inf).max(axis=1)
    near = np.where(hit, r, np.inf).min(axis=1)
    width = np.median(far)
    # Small overhangs are fine. Distinct rings and stacked levels are ambiguous.
    if (far - near).max() > 0.25 * width:
        return None
    p = seg.reshape(-1, 3)
    design = np.column_stack((p[:, :2] - center, np.ones(len(p))))
    weight = np.repeat(np.sqrt(lengths), 2)
    plane, _, rank, _ = np.linalg.lstsq(design * weight[:, None], p[:, 2] * weight, rcond=None)
    if rank < 3 or np.max(np.abs(design @ plane - p[:, 2])) > 0.15 * width:
        return None
    return {"center": center.tolist(), "radii": far.tolist(), "plane": plane.tolist()}


def contact(positions, faces, ground):
    """Return a JSON-ready footprint for one world-space rock, or None.

    Ground is an M x 3 x 3 array of nearby terrain triangles of either winding.
    Radii start at +X, counterclockwise. Ground Z is plane[2] plus the dot
    product of plane[:2] and XY relative to center. Reject steep terrain, open
    cuts and contours that a single radial outline and plane cannot represent.
    """
    points = np.asarray(positions, dtype=np.float64)
    indices = np.asarray(faces)
    ground = np.asarray(ground, dtype=np.float64)
    if not points.size or not indices.size or not ground.size:
        return None
    if points.ndim != 2 or points.shape[1] != 3 or indices.ndim != 2 or indices.shape[1] != 3:
        raise ValueError("Expected XYZ positions and triangle indices")
    if ground.ndim != 3 or ground.shape[1:] != (3, 3):
        raise ValueError("Expected ground triangles with XYZ vertices")
    if indices.dtype.kind not in "iu" or indices.min() < 0 or indices.max() >= len(points):
        raise ValueError("Invalid rock triangle indices")
    if not np.isfinite(points).all() or not np.isfinite(ground).all():
        raise ValueError("Non-finite rock or terrain vertex")
    rock = points[indices]
    low, high = rock.min(axis=1), rock.max(axis=1)
    bounds = low.min(axis=0), high.max(axis=0)
    eps = max(1e-10, np.max(bounds[1] - bounds[0]) * 1e-8)
    gl, gh = ground.min(axis=1), ground.max(axis=1)
    nearby = np.all((gh >= bounds[0] - eps) & (gl <= bounds[1] + eps), axis=1)
    ground = ground[nearby]
    n = np.cross(ground[:, 1] - ground[:, 0], ground[:, 2] - ground[:, 0])
    walkable = np.abs(n[:, 2]) > 0.5 * np.linalg.norm(n, axis=1)
    n = n[walkable]
    n /= n[:, 2:3]
    ground = ground[walkable]
    gl, gh = gl[nearby][walkable], gh[nearby][walkable]
    cuts = []
    sides = np.zeros(2, dtype=bool)
    # Bound the broad-phase working set for highly tessellated terrain.
    batch = max(1, 65536 // len(rock))
    for i in range(0, len(ground), batch):
        lower, upper = gl[i:i + batch], gh[i:i + batch]
        overlap = (low[:, None] <= upper + eps) & (high[:, None] >= lower - eps)
        a, b = np.nonzero(overlap.all(axis=2))
        if len(a):
            segments, crossed = _segments(rock[a], ground[b + i], n[b + i], eps)
            cuts.append(segments)
            sides |= crossed
    return _contour(np.concatenate(cuts), eps) if sides.all() else None
