"""Model-space relief for original Xbox understory meshes.

The snow atlases and fern each have two cutouts. Snow bushes add physical
twigs behind the original foliage. Near ferns trace the stem on each frond
and replace its card with individually curved leaflets using the same atlas.
"""

import numpy as np
from rock_study.mesh import _areas, _edges, _move, _normals, _subdivide


def _unit(v):
    return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-12)


def _fold(model, part, p, uv, n, span):
    u, v = uv.T
    if "snowbush" in model:
        # Winter shrubs have separate cards for leafy shoots and bare twigs.
        # Twigs start at the top of the texture, leafy shoots at the bottom.
        t = np.clip(v - 1, 0, 1)
        twig = u > 0.60
        x = np.where(twig, (u - 0.79) * 5, (u - 0.28) * 3)
        bow = np.sin(np.pi * t)
        lift = 0.021 * bow * (1 - 0.6 * x * x) + 0.014 * x * bow * np.sin(
            5 * t + p[:, 0] * 6 / span
        )
        lift += 0.005 * bow * np.sin(27 * u + 16 * v) * np.sin(18 * v - 9 * u)
    elif "fern" in model:
        # Each frond arches over its own rib. Stagger the leaflets along
        # either side of the central axis using the authored UV layout.
        x = np.where(u < 0.62, (u - 0.242) * 3.1, (u - 0.778) * 5.2)
        side = np.clip(abs(x), 0, 1)
        lift = np.sin(np.pi * v) * (
            0.021 * (1 - side**1.3)
            + 0.012 * side * np.sin(41 * v - 3 * side + 0.7 * np.sign(x))
        )
    elif "yellow" in model:
        # The painted spine sweeps off center toward the point.
        x = 2 * (u - 0.5 + 0.17 * (v - 0.5))
        lift = np.sin(np.pi * v) * (0.012 * np.exp(-12 * x * x) - 0.012 * x * x)
        lift += 0.009 * x * np.sin(v * 8 + p[:, 1] * 3 / span) * (1 - v)
    elif part["path"].endswith(("broadleaf top", "broadleaf bottom")):
        # Upper and lower skins are separate, nearly coincident surfaces.
        # Use the same displacement on both, including the mirrored UV chart.
        x = (v - 0.249) * 4 if part["path"].endswith("top") else (0.747 - v) * 4
        t = u / 0.66
        lift = np.sin(np.pi * t) * (
            0.018 * (1 - abs(x))
            + 0.012 * x * np.sin(6 * t)
            + 0.004 * abs(x) * np.sin(27 * t - 4 * abs(x))
        )
        return np.column_stack((np.zeros((len(p), 2)), span * lift))
    elif part["material"] == "bark":
        # Use model space so the relief continues across the UV seam.
        theta = np.arctan2(p[:, 1], p[:, 0])
        lift = 0.004 * np.sin(11 * theta + p[:, 2] / span * 2) * np.sin(v * 3)
    else:
        # Broadleaf stalks already curve along their length. Round the
        # exposed strip across its narrow horizontal band in the atlas.
        lift = 0.003 * np.sin(v * np.pi) * np.cos(28 * (u - 0.937))
    return (span * lift)[:, None] * n


def _trace(p, f, uv, samples, *, clamp=False):
    """Project points from one atlas chart onto its tessellated triangles."""
    a, b, c = uv[f.T]
    basis = np.stack([b - a, c - a], axis=-1)
    good = abs(np.linalg.det(basis)) > 1e-12
    if not good.any():
        return None
    rhs = np.asarray(samples)[:, None, :] - a[good]
    xy = np.einsum("fij,sfj->sfi", np.linalg.inv(basis[good]), rhs)
    weights = np.concatenate([1 - xy.sum(2, keepdims=True), xy], axis=2)
    margins = weights.min(2)
    index = margins.argmax(1)
    if not clamp and np.min(margins.max(1)) < -1e-6:
        return None
    coords = weights[np.arange(len(index)), index]
    if clamp:
        coords = np.maximum(coords, 0.0)
        coords /= coords.sum(1, keepdims=True)
    return np.einsum("si,sij->sj", coords, p[f[good][index]])


def _frond(p, faces, uv, n):
    """Grow detached, toothed pinnae off the authored rachis."""
    local = uv[faces.ravel()]
    small = local[:, 0].min() > 0.6
    if np.ptp(local[:, 1]) < 0.7:
        return None
    root = local[local[:, 1].argmax()]
    tip = local[local[:, 1].argmin()]
    x = 0.781 if small else 0.243
    if abs(root[0] - x) > 0.03 or abs(tip[0] - x) > 0.03:
        return None
    v = np.linspace(root[1], tip[1], 33)
    samples = np.column_stack((np.full(len(v), x), v))
    samples[0], samples[-1] = root, tip
    # The atlas curves into a narrow point. Approach it along the authored
    # spine rather than projecting beyond the end of the face.
    samples[-11:, 0] = np.linspace(x, tip[0], 11)
    line = _trace(p, faces, uv, samples)
    if line is None:
        return None
    for _ in range(3):
        line[1:-1] = 0.25 * line[:-2] + 0.5 * line[1:-1] + 0.25 * line[2:]
    # The original root is buried. Keep a tighter crown at the terrain plane,
    # then ease back to the sampled centerline below the outer leaflets.
    if line[0, 2] < 0 < line[-1, 2]:
        t = np.clip((line[:, 2] + 0.012) / 0.14, 0, 1)
        weight = 0.84 * (1 - t * t * (3 - 2 * t))
        line[:, :2] += weight[:, None] * (line[0, :2] - line[:, :2])
    length = np.linalg.norm(np.diff(line, axis=0), axis=1).sum()
    if length < 1e-7:
        return None
    tangent = _unit(np.gradient(line, axis=0))
    side = _unit(np.cross(tangent, n[faces].mean((0, 1))))
    if np.linalg.norm(side, axis=1).min() < 0.99:
        return None
    up = np.cross(side, tangent)
    phase = np.arange(6)[:, None] * np.pi / 3
    radius = length * np.linspace(0.0052, 0.00051, 33)
    normals = side[:, None] * np.cos(phase) - up[:, None] * np.sin(phase)
    stalk = (line[:, None] + radius[:, None, None] * normals).reshape(-1, 3)
    a = np.arange(6 * 32)
    b = a + 1 - 6 * (a % 6 == 5)
    idx = np.column_stack((a, a + 6, b, b, a + 6, b + 6)).reshape(-1, 3)
    color = np.tile([x, 0.95], (len(stalk), 1))
    # Each row follows a fork on one of the two original atlas fronds.
    # Values are the Y of the fork, X/Y of the two tips and the half-width
    # of a mature pinna in the 256-pixel texture.
    forks = (
        [
            (206, 168, 177, 251, 174, 13),
            (183, 162, 149, 245, 151, 11),
            (162, 168, 132, 235, 135, 10),
            (144, 176, 120, 231, 120, 8),
            (130, 181, 105, 226, 111, 7),
            (117, 186, 100, 218, 102, 6),
            (106, 190, 91, 211, 93, 5),
            (98, 191, 87, 207, 86, 4),
            (90, 193, 80, 204, 78, 3),
            (81, 193, 73, 202, 72, 2),
        ]
        if small
        else [
            (192, 6, 139, 151, 180, 16),
            (155, 7, 95, 140, 119, 14),
            (129, 14, 81, 131, 98, 12),
            (108, 26, 66, 112, 69, 11),
            (91, 28, 64, 109, 60, 9),
            (77, 37, 52, 95, 58, 8),
            (65, 42, 49, 89, 49, 6),
            (55, 46, 39, 79, 43, 5),
            (47, 50, 34, 74, 37, 4),
            (40, 49, 28, 70, 30, 4),
            (33, 52, 22, 68, 24, 3),
            (27, 55, 17, 65, 18, 2),
            (20, 54, 11, 64, 13, 2),
        ]
    )
    rng = np.random.default_rng(int(abs(np.dot(line[-1], [17343, 4934, 87111])) * 100))
    y, left, ly, right, ry, half = np.array(forks).T
    targets = (
        np.column_stack(
            [
                np.stack([left, right], axis=1).ravel(),
                np.stack([ly, ry], axis=1).ravel(),
            ]
        )
        / 256.0
    )
    tips = _trace(p, faces, uv, targets, clamp=True)
    # Follow the source surface. Lift and curl along each pinna, preserving
    # the broad asymmetric bottom pair and very close groups at the apex.
    attach = np.r_[np.repeat(y, 2) + np.tile([1.5, -1.5], len(y)), y[-1] - 3] / 256.0
    location = np.clip((root[1] - attach) / (root[1] - tip[1]), 0.01, 0.98) * 32
    i = location.astype(int)

    def at(data):
        return data[i] + (location - i)[:, None] * (data[i + 1] - data[i])

    base = at(line)
    reach = np.vstack([tips, line[-1]]) - base
    count = len(base)
    size = np.linalg.norm(reach, axis=1)
    if size.min() < 1e-7:
        return None
    axis = _unit(reach)
    across = _unit(np.cross(at(up), axis))
    normal = np.cross(axis, across)
    width = np.r_[np.repeat(half, 2), half[-1]] * length / (256 * (root[1] - tip[1]))
    # Leave clear gaps between the individual pinnae in projection.
    width = np.clip(width, 0.056 * size, 0.24 * size) * rng.uniform(0.79, 0.97, count)
    # The original texture has a narrow central lamina connecting rows
    # of smaller rounded pinnules. Give each one its own curved perimeter.
    pairs = np.clip(np.rint(size / length * 53).astype(int), 3, 12)
    pairs[-1] = 4
    parent = np.repeat(np.arange(count), 2 * pairs)
    slot = np.arange(len(parent)) - np.repeat(
        np.cumsum(2 * pairs) - 2 * pairs, 2 * pairs
    )
    sign = np.where(slot % 2 == 0, -1.0, 1.0)
    along = (
        slot // 2 + 0.4 + 0.16 * sign + rng.uniform(-0.085, 0.085, len(slot))
    ) / pairs[parent]
    site = 0.025 + 0.88 * along
    sweep = 0.43 + 0.31 * along + rng.uniform(-0.14, 0.14, len(slot))
    extent = np.interp(along, [0, 0.21, 0.48, 0.84, 1], [0.66, 1.04, 0.98, 0.53, 0.17])
    extent *= rng.uniform(0.78, 1.12, len(slot))
    lengthwise = width[parent] / size[parent]
    # Sweep the lobes forward and taper their bases toward the rachis.
    t = np.array([0, 0.29, 0.68, 0.91, 1.0])[None, :, None]
    side = np.array([-1.0, 0.0, 1.0])[None, None, :]
    bell = np.array([0.26, 0.46, 0.405, 0.23, 0.026])[None, :, None]
    bell = bell * rng.uniform(0.89, 1.11, len(parent))[:, None, None]
    x = site[:, None, None] + (sweep * extent * lengthwise)[:, None, None] * t
    x = x + side * bell * (0.93 / pairs[parent, None, None])
    x = np.clip(x, 0, 1)
    # Start under the central blade. Blend into the fold as each pinnule
    # leaves its parent to keep the attachment free of squared-off tabs.
    y = sign[:, None, None] * (0.075 + 0.925 * t) * extent[:, None, None] + side * 0.0
    curl = (
        rng.uniform(-0.28, 0.17, len(parent))[:, None, None] * t**2
        + (0.16 * t - 0.14 * abs(side) * t) * extent[:, None, None]
    )
    # A central blade runs to a fine unbroken tip on each side of the stem.
    spine = np.linspace(0, 1, 13)[None, :, None]
    spine_y = (
        np.interp(spine, [0, 0.1, 0.7, 0.93, 1], [0.065, 0.15, 0.122, 0.098, 0.009])
        * side
    )
    mids = np.arange(count)
    roll = rng.uniform(-0.30, 0.30, count)
    wave = rng.uniform(-0.22, 0.22, count)
    bend = rng.uniform(-0.08, 0.05, count)
    # Keep pigment in opaque patches shared with the shader's vein UVs.
    patches = (
        [(196, 208), (197, 180), (192, 128), (194, 119), (183, 136)]
        if small
        else [(80, 187), (28, 135), (57, 74), (38, 83), (80, 83)]
    )
    palette = np.asarray(patches)[
        np.clip((location / 8 + rng.uniform(-0.6, 0.7, count)).astype(int), 0, 4)
    ]

    def surface(x, y, curl, owner, reverse, longitudinal):
        x, y = np.broadcast_arrays(x, y)
        lateral = y * width[owner, None, None]
        rise = (0.22 * x * (1 - x) + bend[owner, None, None] * x) * size[
            owner, None, None
        ]
        rise += (
            lateral * roll[owner, None, None]
            + lateral * wave[owner, None, None] * np.sin(5.4 * x)
            - 0.36 * abs(lateral)
            + curl * width[owner, None, None]
        )
        xyz = (
            base[owner, None, None, :]
            + x[..., None] * reach[owner, None, None, :]
            + lateral[..., None] * across[owner, None, None, :]
            + rise[..., None] * normal[owner, None, None, :]
        )
        xyz = xyz.reshape(-1, 3)
        # Separate half-patches keep the shader's ribs registered to each
        # lobe even as the number and sweep of the lobes vary along the stem.
        coords = np.stack(
            np.broadcast_arrays(longitudinal, 2.0 + 1.45 * side, x)[:2], axis=3
        )
        coords = ((coords + palette[owner, None, None, :]) / 256.0).reshape(-1, 2)
        k = np.arange(len(xyz)).reshape(x.shape)[:, :-1, :-1].ravel()
        f = np.column_stack((k, k + 3, k + 1, k + 1, k + 3, k + 4)).reshape(-1, 3)
        rev = np.repeat(reverse, 4 * (x.shape[1] - 1))
        f[rev] = f[rev, ::-1]
        return xyz, f, coords, _normals(xyz, f)

    blade = surface(
        np.broadcast_to(spine, (count, 13, 1)),
        spine_y,
        0,
        mids,
        np.ones(count, bool),
        0.75 + 3 * spine,
    )
    lobes = surface(x, y, curl, parent, sign < 0, 4.25 + 3 * t)
    return _join([(stalk, idx, color, normals.reshape(-1, 3)), blade, lobes])


def _spines(model, p, f, uv, n, span, card_ids):
    snow = "snowbush" in model
    chunks = [(p, f, uv, n)] if snow else []
    for card in np.split(np.arange(len(f)), np.flatnonzero(np.diff(card_ids)) + 1):
        faces = f[card]
        if not snow:
            frond = _frond(p, faces, uv, n)
            if frond is None:
                ids, indices = np.unique(faces, return_inverse=True)
                frond = p[ids], indices.reshape(-1, 3), uv[ids], n[ids]
            chunks.append(frond)
            continue
        right = uv[faces[0], 0].mean() > 0.60
        if right:
            # These coordinates track the crooked, unbranched lower stem.
            samples = [
                (0.809, 1.05),
                (0.827, 1.1),
                (0.831, 1.15),
                (0.811, 1.2),
                (0.798, 1.25),
                (0.785, 1.3),
                (0.76, 1.35),
                (0.766, 1.4),
                (0.764, 1.45),
            ]
            color = (0.83, 1.136)
        else:
            samples = [
                (0.271, 1.95),
                (0.259, 1.84),
                (0.230, 1.76),
                (0.227, 1.65),
                (0.26, 1.55),
                (0.27, 1.45),
                (0.271, 1.37),
            ]
            color = (0.258, 1.81)
        line = _trace(p, faces, uv, samples)
        if line is None or np.linalg.norm(np.diff(line, axis=0), axis=1).min() < 1e-9:
            continue
        tangent = _unit(np.gradient(line, axis=0))
        side = _unit(np.cross(tangent, n[faces].mean(axis=(0, 1))))
        if np.linalg.norm(side, axis=1).min() < 0.9:
            continue
        radial = np.cross(tangent, side)
        sides = 5
        phase = np.arange(sides)[:, None] * 2 * np.pi / sides
        normal = side[:, None] * np.cos(phase) + radial[:, None] * np.sin(phase)
        radius = np.linspace(0.005, 0.0006, len(line)) * span
        xyz = line[:, None] + radius[:, None, None] * normal
        a = np.arange(sides * (len(line) - 1))
        b = a + 1 - (a % sides == sides - 1) * sides
        idx = np.column_stack((a, a + sides, b, b, a + sides, b + sides)).reshape(-1, 3)
        coords = np.tile(color, (xyz.size // 3, 1))
        chunks.append((xyz.reshape(-1, 3), idx, coords, normal.reshape(-1, 3)))
    return _join(chunks)


def _join(chunks):
    offsets = np.cumsum([0] + [len(c[0]) for c in chunks[:-1]])
    return tuple(
        np.concatenate(
            [c[i] + off if i == 1 else c[i] for c, off in zip(chunks, offsets)]
        )
        for i in range(4)
    )


def _leaf_bases(mesh):
    """Positions of the pale vein junctions on the refined lower skins."""
    p, f, uv, _ = mesh
    # Each leaf is its own island, including the two-plant swamp clump.
    starts = np.flatnonzero((uv[:, 0] < 0.004) & (abs(uv[:, 1] - 0.747) < 0.001))
    sites = []
    for start in starts:
        current = np.array([start])
        for _ in range(6):
            faces = f[np.isin(f, current).any(1)]
            pos = _trace(p, faces, uv, [(0.109, 0.747)])
            if pos is not None:
                sites.append(pos[0])
                break
            current = np.unique(faces)
    return np.asarray(sites)


def _petioles(mesh, lower):
    """Replace the narrow painted patches with continuous tapered stalks."""
    p, f, uv, _ = mesh
    # All four broadleaf models share the same stem chart. Follow the
    # middle of each strip, since some stems share a single root vertex.
    core = np.abs(uv[:, 0] - 0.938) < 0.002
    middles = np.flatnonzero(core & (abs(uv[:, 1] - 0.50) < 0.01))
    sites = _leaf_bases(lower)
    if len(middles) != len(sites) or not len(middles):
        return None
    paths = []
    widths = []
    for mid in middles:
        ids = np.unique(f[(f == mid).any(1)])
        rail = ids[core[ids]]
        edges = ids[(~core[ids]) & (abs(uv[ids, 1] - 0.5) < 0.01)]
        if len(rail) != 3 or len(edges) != 2:
            return None
        paths.append(p[rail[np.argsort(-uv[rail, 1])]])
        a, b = p[edges]
        widths.append(np.linalg.norm(a - b))
    root, mid, top = np.array(paths).transpose(1, 0, 2)
    target = np.linalg.norm(sites[None] - top[:, None], axis=-1).argmin(1)
    tip = sites[target]
    # Pass a quadratic through the source midpoint using chord distance.
    a = np.linalg.norm(mid - root, axis=1)
    b = np.linalg.norm(tip - mid, axis=1)
    if min(a.min(), b.min()) < 1e-6:
        return None
    weight = (a / (a + b))[:, None]
    control = (mid - (1 - weight) ** 2 * root - weight**2 * tip) / (
        2 * weight * (1 - weight)
    )
    t = np.array([0, 0.11, 0.23, 0.35, 0.47, 0.6, 0.72, 0.82, 0.9, 0.95, 0.982, 0.998])[
        None, :, None
    ]
    center = (
        (1 - t) ** 2 * root[:, None]
        + 2 * t * (1 - t) * control[:, None]
        + t**2 * tip[:, None]
    )
    axis = _unit((1 - t) * (control - root)[:, None] + t * (tip - control)[:, None])
    seed = np.eye(3)[np.argmin(abs(tip - root), axis=1)]
    across = _unit(np.cross(axis, seed[:, None]))
    up = np.cross(axis, across)
    sides = 10
    theta = np.arange(sides) * 2 * np.pi / sides
    outward = (
        across[:, :, None, :] * np.cos(theta)[:, None]
        + up[:, :, None, :] * np.sin(theta)[:, None]
    )
    radius = np.asarray(widths)[:, None, None] * np.interp(
        t, [0, 0.35, 0.81, 0.93, 0.978, 1], [0.31, 0.246, 0.17, 0.155, 0.112, 0.015]
    )
    tube = (center[:, :, None, :] + radius[..., None] * outward).reshape(
        len(root), -1, 3
    )
    vertices = np.concatenate([tube, root[:, None], tip[:, None]], axis=1)
    # Sample the opaque center of the stripe through its full length.
    # Mirroring the crosswise coordinate avoids a hard UV seam.
    tex = np.stack(
        np.broadcast_arrays(0.93 + 0.01 * np.cos(theta), 0.995 - 0.99 * t), axis=-1
    )
    tex = np.vstack([tex.reshape(-1, 2), [0.93, 0.995], [0.93, 0.005]])
    uv = np.tile(tex, (len(root), 1))
    a = np.arange(tube.shape[1] - sides)
    b = a + 1 - sides * (a % sides == sides - 1)
    rings = np.column_stack([a, a + sides, b, b, a + sides, b + sides]).reshape(-1, 3)
    a0, b0 = a[:sides], b[:sides]
    end = tube.shape[1]
    bottom = np.column_stack([a0, b0, np.full(sides, end)])
    top = np.column_stack([b0 + end - sides, a0 + end - sides, np.full(sides, end + 1)])
    faces = np.vstack([rings, bottom, top])
    faces = (faces[None] + np.arange(len(root))[:, None, None] * (end + 2)).reshape(
        -1, 3
    )
    p = vertices.reshape(-1, 3)
    return p, faces, uv, _normals(p, faces)


def _refine(model, part, mesh, tier):
    p, f, uv, n = mesh
    p = p.astype(float)
    span = np.ptp(p, axis=0).max()
    if not span or not len(f):
        return mesh
    spine = "fern" in model or "snowbush" in model
    levels = tier + int(
        tier == 2
        and (spine or part["path"].endswith(("top", "bottom")) and len(f) <= 100)
    )
    # Xbox fern and snow cards are independent strips. Record their islands
    # before subdivision so we never project a rib onto a different shoot.
    if spine and tier == 2:
        labels = np.arange(len(p))
        for tri in f:
            ids = labels[tri]
            labels[np.isin(labels, ids)] = ids.min()
        cards = np.repeat(labels[f[:, 0]], 4**levels)
    for _ in range(levels):
        old = len(p)
        # Project the new edge midpoints onto the endpoint tangent planes
        # and average. Limit the step to retain the original outline.
        edges, _, _ = _edges(f)
        p, f, attrs = _subdivide(p, f, np.column_stack((uv, n)))
        uv, n = attrs[:, :2], _unit(attrs[:, 2:])
        normals = n[edges]
        delta = p[old:, None] - p[edges]
        corr = -np.mean((delta * normals).sum(2, keepdims=True) * normals, axis=1)
        if not part["path"].endswith("broadleaf stem"):
            p[old:] += 0.56 * corr
    delta = _fold(model, part, p, uv, n, span)
    p = _move(p, delta * (0.58 if tier == 1 else 1), f, np.zeros(len(p), bool))
    blend = 0.72
    n = _unit((1 - blend) * n + blend * _normals(p, f))
    # At the folded edge of a stalk the two incident triangles can turn
    # through nearly 180 degrees. Split just the sharp corner for lighting.
    face = _unit(_areas(p, f))
    bad = (face * n[f].mean(1)).sum(1) <= 0
    if bad.any():
        ids = f[bad].ravel()
        f[bad] = np.arange(len(p), len(p) + len(ids)).reshape(-1, 3)
        p = np.vstack([p, p[ids]])
        uv = np.vstack([uv, uv[ids]])
        n = np.vstack([n, np.repeat(face[bad], 3, axis=0)])
    if spine and tier == 2:
        return _spines(model, p, f, uv, n, span, cards)
    return p, f, uv, n


def refine(row, parts, tier=2):
    """Preserve draw bindings, part order, UV islands and source texture scale."""
    if tier == 0:
        return parts
    if tier not in (1, 2):
        raise ValueError("tier must be 0, 1 or 2")
    result = [(part, _refine(row["path"], part, mesh, tier)) for part, mesh in parts]
    if tier == 2:
        lower = next(
            (
                mesh
                for part, mesh in result
                if part["path"].endswith("broadleaf bottom")
            ),
            None,
        )
        if lower is not None:
            for i, (part, mesh) in enumerate(parts):
                if part["path"].endswith("broadleaf stem"):
                    stalks = _petioles(mesh, lower)
                    if stalks is not None:
                        result[i] = part, stalks
    return result
