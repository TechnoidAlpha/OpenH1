"""Tree geometry for the offline Xbox material study. Distances are in model units."""

import numpy as np
from rock_study.mesh import _areas, _edges, _geometry, _move, _normals, _subdivide


def _unit(v):
    length = np.linalg.norm(v, axis=-1, keepdims=True)
    return np.where(length > 1e-10, v / np.maximum(length, 1e-10), [0.0, 0.0, 1.0])


def _average(values, index, count):
    sums = np.zeros((count, 3))
    np.add.at(sums, index, values)
    return _unit(sums)


def _stump_relief(p, low):
    """One displacement field across the body, end grain and torn bark cards."""
    x, y, z = p.T
    x = x + (0.051 if low else 0.084)
    y = y - (0.017 if low else 0.052)
    r = np.hypot(x, y)
    a = np.arctan2(y, x)
    height = 0.42 if low else 1.455
    radius = 0.45 if low else 0.54
    edge = np.clip((r / radius - 0.6) * 3.3, 0, 1)
    lip = np.clip((z - height + 0.14) / 0.14, 0, 1)
    # Follow the grain up the sides. Short, offset splinters break the rim
    # where the original top and the alpha-cut bark strip meet.
    turn = 25 * a + 2.5 * z + np.sin(8 * a + z * 4.5)
    flute = np.sin(turn) + 0.51 * np.sin(43 * a - z * 4.6)
    bark = edge * (0.007 * flute + 0.007 * np.sin(11 * a + 1.6 * z))
    torn = np.sin(39 * a) + 0.68 * np.sin(16 * a + 2) + 0.51 * np.sin(72 * a)
    cap = np.sin(44 * x - 11 * y) * np.cos(13 * y) + 0.55 * np.sin(54 * y)
    lift = lip * (edge * (0.009 if low else 0.014) * torn + 0.004 * cap)
    return np.column_stack((bark * np.cos(a), bark * np.sin(a), lift))


def _stem(g, name, tier, stump=False):
    p, f, uv, n = g
    extent = np.ptp(p, axis=0)
    log = "fallentrunk" in name
    # Smaller stems and saplings need more samples per long, slender triangle.
    levels = 1 if tier == 1 else (3 if len(f) <= 104 else 2)
    if (
        tier == 2
        and name.startswith(("tree_leafy", "tree_pine", "tree_desert"))
        and not log
    ):
        levels = 4 if stump or 30 < len(f) <= 104 else 3
    data = np.column_stack([uv, n, p])
    for level in range(levels):
        # Weld only the geometry. Split bark charts often use different repeats.
        pts, chart, _, _, _ = _geometry(p, f)
        normals = _average(data[:, 2:5], chart, len(pts))
        i, j = _edges(f)[0].T
        a, b = normals[chart[i]], normals[chart[j]]
        edge = p[j] - p[i]
        # Midpoint of a cubic with both end tangents projected onto the stem.
        d = ((b * edge).sum(1)[:, None] * b - (a * edge).sum(1)[:, None] * a) * 0.125
        length = np.linalg.norm(d, axis=1)
        limit = np.minimum(np.linalg.norm(edge, axis=1) * 0.14, extent.max() * 0.0045)
        d *= np.minimum(1.0, limit / np.maximum(length, 1e-9))[:, None]
        p, f, data = _subdivide(p, f, data)
        pts, chart, triangles, _, locked = _geometry(p, f)
        delta = np.zeros_like(pts)
        delta[chart[-len(i) :]] = d
        pts = _move(pts, delta, triangles, locked)
        if tier == 2 and level < 2 and not (log or stump):
            # Round the bends at long, angular forks. Work in the surface
            # normal only and clamp the motion to the shortest local edge.
            edges = _edges(triangles)[0]
            a, b = np.vstack([edges, edges[:, ::-1]]).T
            normal = _normals(pts, triangles)
            side = pts[b] - pts[a]
            distance = np.linalg.norm(side, axis=1).clip(1e-7)
            limit = np.full(len(pts), 0.014)
            np.minimum.at(limit, a, distance * 0.12)
            lift = (side * normal[a]).sum(1)
            total = np.bincount(a, weights=lift / distance, minlength=len(pts))
            count = np.bincount(a, weights=1 / distance, minlength=len(pts))
            move = np.clip(0.64 * total / count.clip(1e-7), -limit, limit)
            pts = _move(pts, normal * move[:, None], triangles, locked)
        p = pts[chart]

    pts, chart, triangles, _, locked = _geometry(p, f)
    normals = _average(data[:, 2:5], chart, len(pts))
    axis, a, b = (0, 1, 2) if log else (2, 0, 1)
    angle = np.arctan2(normals[:, b], normals[:, a])
    t = (pts[:, axis] - pts[:, axis].min()) / max(extent[axis], 1e-6)
    # Wider ribs near the roots, narrowing to the twigs. Fallen timber has
    # lengthwise flutes and no basal swell. Keep end grain comparatively flat.
    scale = min(0.024, extent.max() * 0.0038, max(extent[a], extent[b]) * 0.056)
    wave = 7 * angle + 2 * t + 0.43 * np.sin(3 * angle - 6 * t)
    groove = 0.68 * np.sin(wave) + 0.32 * np.sin(13 * angle - 3 * t)
    buttress = 0
    if not log and "wall" not in name:
        base = np.exp(-(((t - 0.12) / 0.17) ** 2))
        buttress = 2.9 * base * (0.5 + 0.5 * np.sin(5 * angle + 0.5)) ** 2
    relief = (
        scale
        * (1 - normals[:, axis] ** 2)
        * (groove * (1 - 0.79 * t if not log else 1) + buttress)
    )
    pts = _move(
        pts, normals * relief[:, None] * (0.47 if tier == 1 else 1.0), triangles, locked
    )
    # Successive small changes can cumulatively reverse a thin face at a
    # fork. Test the combined displacement against the *original* surface.
    start, original, triangles, _, locked = _geometry(data[:, 5:], f)
    displacement = np.zeros_like(start)
    displacement[original] = pts[chart] - start[original]
    if not stump and not log and tier == 2:
        # Irregular shallow lengthwise ridges. This field is continuous
        # through each branching fork and across the UV chart boundaries.
        x, y, z = start.T
        bend = np.sin(6.3 * z + 2.8 * x) + 0.53 * np.sin(10.6 * y - z)
        modulation = np.sin(47 * x + 13 * y + bend) + np.sin(
            53 * y - 7 * x + 0.65 * bend
        )
        step = min(0.0052, 0.0011 * extent.max())
        displacement += (step * modulation)[:, None] * _average(
            data[:, 2:5], original, len(start)
        )
    if stump and tier == 2:
        # Keep every part on exactly the same curved contour at the rim.
        # The cap has a UV split where the upper bark strip attaches.
        height = 0.42 if "crouch" in name else 1.455
        blend = np.clip((height - 0.09 - start[:, 2]) / 0.16, 0, 1)
        displacement *= blend[:, None]
        displacement += _stump_relief(start, "crouch" in name)
        locked &= start[:, 2] < 0
    pts = _move(start, displacement, triangles, locked)
    chart = original
    smooth = _normals(pts, triangles)[chart]
    n = _unit(0.51 * smooth + 0.49 * _unit(data[:, 2:5]))
    p, uv = pts[chart], data[:, :2]
    # At a tight fork the interpolated normal can point through the surface.
    # Split only those corners so both sides have outward-facing shading.
    face_normal = _unit(_areas(p, f))
    bad = (face_normal * n[f].sum(axis=1)).sum(axis=1) < 0
    if bad.any():
        ids = f[bad].ravel()
        f[bad] = np.arange(len(p), len(p) + len(ids)).reshape(-1, 3)
        p = np.vstack((p, p[ids]))
        uv = np.vstack((uv, uv[ids]))
        n = np.vstack((n, np.repeat(face_normal[bad], 3, axis=0)))
    return p, f, uv, n


def _join(meshes):
    offsets = np.cumsum([0] + [len(m[0]) for m in meshes[:-1]])
    return tuple(
        np.concatenate([m[k] + o if k == 1 else m[k] for m, o in zip(meshes, offsets)])
        for k in range(4)
    )


def _spine(name, sheet, faces, tex):
    """Positions of the painted stem base, joint, and tip on a subdivided sheet.

    The leafy atlas has a large stem at U=.277. Its painted fork at V=.598
    doubles as the attachment point of the next card. Dense and snow atlases
    have two columns of stems. The green pine atlas runs right to left.
    """
    lower, upper = tex.min(0), tex.max(0)
    if name == "tree_pine":
        start = np.array([upper[0], 0.496])
        end = start - [0.64, 0.0]
    elif "leafy" in name or "pine" in name:
        if "leafydense" in name:
            u = 0.81 if lower[0] > 1.5 else 0.30
        else:
            u = 0.798 if lower[0] > 1.5 else 0.277
        start = np.array([np.floor(lower[0] + 0.01) + u, upper[1]])
        end = start - [0.0, 0.402 if "leafy" in name else (upper[1] - lower[1]) * 0.45]
    else:
        return None
    targets = np.stack([start, (start + end) * 0.5, end])
    # Trace the painted branch in UV space, even across a diagonal on a
    # bowed quad. Snap to authored anchors when UV quantization is visible.
    a, b, c = tex[faces.T]
    basis = np.stack([b - a, c - a], axis=2).astype(float)
    valid = np.abs(np.linalg.det(basis)) > 1e-10
    if not valid.any():
        return None
    coords = np.linalg.solve(basis[valid], (targets.T - a[valid, :, None]))
    weights = np.concatenate([1 - coords.sum(axis=1, keepdims=True), coords], axis=1)
    inside = weights.min(axis=1)
    best = inside.argmax(axis=0)
    if inside.max(axis=0).min() < -0.05:
        return None
    w = np.clip(weights[best, :, np.arange(3)], 0, 1)
    positions = (sheet[faces[valid][best]] * w[:, :, None]).sum(1) / w.sum(1)[:, None]
    distance = np.linalg.norm(tex[:, None] - targets[None, :], axis=2)
    snap = distance.min(axis=0) < 0.008
    positions[snap] = sheet[distance.argmin(axis=0)[snap]]
    return positions


def _twig(root, joint, tip, radius, uv):
    """Round collar at the stem base with a closed taper into the leaves."""
    axis = _unit(tip - root)
    side = _unit(np.cross(axis, np.eye(3)[np.argmin(np.abs(axis))]))
    theta = np.arange(5)[:, None] * 2 * np.pi / 5
    radial = np.cos(theta) * side + np.sin(theta) * np.cross(axis, side)
    xyz = np.vstack(
        [
            root + radius * radial,
            joint + 0.47 * radius * radial,
            tip,
            root - axis * radius,
        ]
    )
    i = np.arange(5)
    j = (i + 1) % 5
    faces = np.column_stack(
        (
            i,
            i + 5,
            j,
            j,
            i + 5,
            j + 5,
            i + 5,
            np.full(5, 10),
            j + 5,
            i,
            j,
            np.full(5, 11),
        )
    ).reshape(-1, 3)
    coord = uv + np.vstack(
        (
            np.column_stack(
                (np.tile(0.022 * np.cos(theta[:, 0]), 2), np.repeat([0.0, 0.064], 5))
            ),
            [0.0, 0.144],
            [0.0, 0.0],
        )
    )
    return xyz, faces, coord, np.vstack([radial, radial, axis, -axis])


def _branch_joins(limbs, stem):
    """Connect remote fronds to the nearest trunk or inner woody fork."""
    wood, _, tex, normals = stem
    extent = np.ptp(wood, axis=0).max()
    anchors = []
    for branch in limbs:
        root = branch[0][:5].mean(axis=0)
        d = np.linalg.norm(wood - root, axis=1)
        k = d.argmin()
        anchors.append((d[k], k, root, branch[0][10]))
    # Grow outwards from the trunk. A remote spray may be attached to the
    # tip of an existing branch, but can never be attached to a later one.
    tips = []
    growth = []
    for distance, k, root, tip in sorted(anchors, key=lambda a: a[0]):
        start = wood[k]
        radius = min(0.0042 * extent, 0.045 * distance)
        start = start - normals[k] * radius * 0.78
        if tips:
            d = np.linalg.norm(np.array(tips) - root, axis=1)
            if d.min() < 0.78 * distance:
                start = tips[d.argmin()]
                distance = d.min()
                radius = min(0.0027 * extent, 0.039 * distance)
        if distance > 0.24 * extent:
            continue
        if distance > 0.003 * extent:
            middle = 0.51 * start + 0.49 * root
            middle[2] -= 0.061 * distance
            growth.append(_twig(start, middle, root, radius, tex[k]))
        tips.extend([root, tip])
    return growth


def _splinters(mesh, low):
    """Tapered shards along the inside of the original cutout rim."""
    p, _, uv, _ = mesh
    roots = p[uv[:, 1] > 0.06]
    if not len(roots):
        return []
    rng = np.random.default_rng(52)
    center = np.array([-0.051, 0.017, 0.0] if low else [-0.084, 0.052, 0.0])
    shards = []
    for k in rng.choice(len(roots), min(74, len(roots)), replace=False):
        origin = roots[k].copy()
        direction = _unit((origin - center) * [1, 1, 0])
        origin -= 0.007 * direction
        origin[2] -= 0.012
        height = rng.uniform(0.036, 0.084) * (0.77 if low else 1)
        side = np.cross([0, 0, 1], direction)
        for j in range(2):
            a = origin + side * j * rng.uniform(0.003, 0.013)
            drift = (
                rng.uniform(-0.24, 0.10) * direction + rng.uniform(-0.18, 0.18) * side
            )
            b = a + height * (drift + [0, 0, 1]) * (1 - j * 0.32)
            midpoint = 0.5 * (a + b) - 0.023 * height * direction
            color = np.array([rng.uniform(0.15, 0.72), rng.uniform(0.12, 0.24)])
            shards.append(_twig(a, midpoint, b, 0.067 * height, color))
    return shards


def _cards(g):
    # Separate cards by index connectivity, retaining crossings in model space.
    p, f, uv, n = g
    a, b = _edges(f)[0].T
    group = np.arange(len(p))
    while True:
        old = group.copy()
        np.minimum.at(group, a, group[b])
        np.minimum.at(group, b, group[a])
        if np.array_equal(old, group):
            break
    for key in np.unique(group[f[:, 0]]):
        ids = np.flatnonzero(group == key)
        yield p[ids], np.searchsorted(ids, f[group[f[:, 0]] == key]), uv[ids], n[ids]


def _crown(g, stem, name, tier):
    needle = "pine" in name
    p, f, uv, n = g
    # Cup each sheet along the local branch axis. On quads, a single subdivision
    # gives a central vertex and four rim midpoints while keeping all original UVs.
    ref, tris, data = _subdivide(p, f, np.column_stack((uv, n)))
    mid = _edges(f)[0]
    depth = np.linalg.norm(p[mid[:, 0]] - p[mid[:, 1]], axis=1)
    delta = np.zeros_like(ref)
    delta[len(p) :] = (
        _unit(data[len(p) :, 2:]) * depth[:, None] * (0.038 if tier == 1 else 0.083)
    )
    ref = _move(ref, delta, tris, np.zeros(len(ref), dtype=bool))
    smooth = _unit(_unit(data[:, 2:5]) * 0.53 + _normals(ref, tris) * 0.47)
    leaves = [(ref, tris, data[:, :2], smooth)]
    limbs = []
    if tier == 1 or stem is None:
        return leaves[0], limbs

    wood, _, bark_uv, _ = stem
    scale = np.ptp(wood, axis=0).max()
    for i, ((card, faces, tex, normals), (sheet, sheet_faces, atlas, _)) in enumerate(
        zip(_cards(g), _cards(leaves[0]))
    ):
        center = card.mean(0)
        close = wood[np.argmin(np.sum((wood - center) ** 2, axis=1))]
        start = card[np.argmin(np.sum((card - close) ** 2, axis=1))]
        span = np.ptp(card, axis=0).max()
        if span < 1e-6:
            continue
        path = _spine(name, sheet, sheet_faces, atlas)
        if path is not None:
            start, joint, tip = path
            k = np.argmin(np.sum((wood - start) ** 2, axis=1))
            length = np.linalg.norm(tip - start)
            # Avoid a sharp crook if an atlas island lacks a center vertex.
            joint = 0.5 * (start + tip) + 0.63 * (joint - 0.5 * (start + tip))
            if (
                0.009 * scale < length < 0.31 * scale
                and np.linalg.norm(joint - 0.5 * (start + tip)) < 0.25 * length
            ):
                radius = min(length * 0.017, scale * (0.0017 if needle else 0.0021))
                limbs.append(_twig(start, joint, tip, radius, bark_uv[k]))
        # Shorter lateral spray hinged along the branch, retaining its atlas
        # island and taper. Leave gaps and avoid doubling the full canopy.
        if i % 3 == 1 or "wall" in name:
            continue
        axis = _unit(center - start)
        angle = (-1 if i % 2 else 1) * (0.71 + 0.28 * np.sin(4.17 * i))

        def turn(v, angle=angle, axis=axis):
            return (
                np.cos(angle) * v
                + np.sin(angle) * np.cross(axis, v)
                + (1 - np.cos(angle)) * (v @ axis)[:, None] * axis
            )

        pos = start + (0.55 + 0.085 * np.cos(2.47 * i)) * turn(card - start)
        leaves.append((pos, faces, tex, _unit(turn(normals))))
    if len(limbs) > 1:
        limbs.extend(_branch_joins(limbs, stem))
    return _join(leaves), limbs


def refine(row, parts, tier=2):
    """Return the same part bindings and UV charts, in original draw order."""
    if tier not in (0, 1, 2):
        raise ValueError("tree tier must be 0, 1 or 2")
    if tier == 0:
        return parts
    name = row["path"].split("/")[-1]
    out = list(parts)
    # Only deform the shared rim when both sides of the seam are available.
    stump = (
        name in ("tree_leafy_stump", "tree_leafy_stump_crouch")
        and len(parts) == 2
        and all(part["material"] == "bark" for part, _ in parts)
    )
    bark = None
    for i, (part, g) in enumerate(parts):
        if part["material"] == "bark":
            out[i] = part, _stem(g, name, tier, stump)
            if not part.get("flags", 0) & 2:
                bark = i
    limbs = []
    for i, (part, g) in enumerate(parts):
        if part["material"] == "leaf":
            crown, branches = _crown(
                g, None if bark is None else out[bark][1], name, tier
            )
            out[i] = part, crown
            limbs.extend(branches)
    if stump and tier == 2:
        part, g = out[1]
        shards = _splinters(g, "crouch" in name)
        out[1] = part, _join([g, *shards])
    if limbs:
        part, g = out[bark]
        out[bark] = part, _join([g, *limbs])
    return out
