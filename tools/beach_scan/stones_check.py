#!/usr/bin/env python3
"""beach_stones.bin checked: every stone outward (positive volume), and the decimation's folds
(concave edges sharper than 70 degrees, which shade as black notches) per stone, by kind.
Usage: stones_check.py <beach_stones.bin>"""
import struct
import sys

import numpy as np
import trimesh

b = open(sys.argv[1], "rb").read()
magic, ver, n = struct.unpack_from("<3I", b, 0)
assert magic == 0x4E545342 and ver == 2, "not a beach_stones.bin v2"
at = 12
inside_out = 0
folds = {}
for k in range(n):
    fl, vc, tc = struct.unpack_from("<3I", b, at)
    at += 12
    v = np.frombuffer(b, "<f4", vc * 8, at).reshape(vc, 8)
    at += vc * 32
    t = np.frombuffer(b, "<u2", tc * 3, at).reshape(tc, 3).astype(int)
    at += tc * 6
    m = trimesh.Trimesh(v[:, :3].astype(np.float64), t, process=False)
    inside_out += m.volume <= 0
    bad = (m.face_adjacency_angles > np.radians(70)) & ~m.face_adjacency_convex
    folds.setdefault(fl, []).append(int(bad.sum()))
print(f"{n} stones, inside out: {inside_out}")
for fl in sorted(folds):
    c = folds[fl]
    print(f"flags {fl}: folds per stone mean {np.mean(c):.1f} max {max(c)}")
sys.exit(1 if inside_out else 0)
