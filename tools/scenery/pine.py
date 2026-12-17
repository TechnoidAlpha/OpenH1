"""Close Sidewinder snow pine. Coordinates and UVs use Xbox model space."""
import numpy as np

from rock_study.mesh import _subdivide


def unit(v):
    return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-9)


def snow_pine(bark, leaves, seed=60):
    """Keep the bent trunk and use the card envelope to guide tiers of snowy sprays."""
    rng = np.random.default_rng(seed)
    p, f, uv, n = bark
    for _ in range(2):
        p, f, data = _subdivide(p, f, np.column_stack((uv, n)))
        uv, n = data[:, :2], unit(data[:, 2:])
    # Fluting dies away where the stem narrows.
    a = np.arctan2(n[:, 1], n[:, 0])
    flute = np.sin(13*a + p[:, 2]*2.5) + .48*np.sin(27*a - p[:, 2]*3)
    p = p + n * (.006*flute*np.clip(1-p[:, 2]/6, 0, 1))[:, None]
    wood = [(p, f, uv, n)]
    needles = [leaves]
    zaxis = np.array([0., 0., 1.])
    crowns = leaves[0]
    low, high = crowns[:, 2].min(), crowns[:, 2].max()

    def twig(root, tip, radius):
        direction = unit(tip-root)
        side = unit(np.cross(direction, zaxis))
        angle = np.arange(6)[:, None]*np.pi/3
        radial = np.cos(angle)*side + np.sin(angle)*np.cross(direction, side)
        xyz = np.vstack([root + radius*radial, tip + radius*.2*radial])
        ids = np.arange(6)
        j = (ids+1)%6
        faces = np.column_stack([ids, ids+6, j, j, ids+6, j+6]).reshape(-1, 3)
        coords = np.column_stack((np.tile(.52+ids*.018, 2), np.repeat([.69, .56], 6)))
        wood.append((xyz, faces, coords, np.tile(radial, (2, 1))))

    def spray(root, tip, width, twist):
        axis = unit(tip-root)
        side = unit(np.cross(axis, zaxis))
        across = side*np.cos(twist) + np.cross(side, axis)*np.sin(twist)
        up = unit(np.cross(across, axis))
        x = np.tile([-1., 0., 1.], 3)
        y = np.repeat([0., .49, 1.], 3)
        xyz = root + y[:, None]*(tip-root) + width*x[:, None]*across
        xyz += width*(.46*(1-x*x)+.39*y*(1-y))[:, None]*up
        normal = unit(up + .66*x[:, None]*across + .48*zaxis)
        # Two branch cutouts stacked in the right column of snowpine_leaf.
        coords = np.column_stack((.899 + .095*x, rng.choice([.497, .997])-.242*y))
        faces = np.array([[k,k+3,k+1,k+1,k+3,k+4] for k in [0,1,3,4]]).reshape(-1,3)
        needles.append((xyz, faces, coords, normal))

    for tier, h in enumerate(np.linspace(low+1.04, high-.18, 12)):
        t = (h-low)/(high-low)
        root = np.array([.072+.048*t, -.039+.031*t, h])
        nearby = crowns[np.abs(crowns[:, 2]-h+.32)<.45, :2]
        span = np.linalg.norm(nearby-root[:2], axis=1).max(initial=.22)
        length = .52*span + .40*(1.37-t)
        for i in range(5):
            theta = tier*2.4 + (i+rng.uniform(-.24,.24))*2*np.pi/5
            out = np.array([np.cos(theta), np.sin(theta), 0.])
            side = np.cross(out,zaxis)
            arm = length*rng.uniform(.73,1.21)*(out-zaxis*(.55-.36*t+rng.uniform(-.17,.17)))
            twig(root, root+.9*arm, .022*length)
            spray(root, root+arm, length*.164, rng.uniform(-.52,.52))
            for u in (.34,.69):
                for sign in (-1,1):
                    base = root + u*arm
                    offset = (.32*arm + length*(side*sign*.22-zaxis*rng.uniform(.02,.29)))
                    spray(base, base+offset, length*.099, sign*rng.uniform(.2,1.09))

    def join(parts):
        offsets = np.cumsum([0]+[len(g[0]) for g in parts[:-1]])
        return tuple(np.concatenate([g[i]+o if i==1 else g[i] for g,o in zip(parts, offsets)])
                     for i in range(4))
    return join(wood), join(needles)
