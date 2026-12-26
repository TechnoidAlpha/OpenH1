#!/usr/bin/env python3
"""The beach stone library from Poly Haven's CC0 stone scans: each model split into its stones,
each stone turned to lie on its flattest side and a third buried, an angular copy (the scan) and
a worn copy (smoothed as the sea wears it), each at two sizes (cobble 220, pebble 110 triangles).

Each vertex carries what the path tracer shades it with, taken from the scan's own maps around it:
its albedo's luminance relative to the stone's mean (the AO map folded in: the cavities the decimation
removed), and its roughness. Hue and level are the game's (the coastal stones' palette).

beach_stones.bin: u32 magic 'BSTN', u32 version 2, u32 count, then per stone u32 flags (bit 0 worn,
bit 1 cobble detail), u32 vertex count, u32 triangle count, vertices as 8 floats (position, normal,
relative albedo, roughness; x half-length 1, z up, ground at 0), triangles as 3 u16.
Usage: stones.py <models> <out>"""
import glob
import os
import struct
import sys

import fast_simplification
import numpy as np
import trimesh
from scipy.spatial import cKDTree
from PIL import Image, ImageDraw
from pygltflib import GLTF2

src, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)

COMP = {5120: np.int8, 5121: np.uint8, 5122: np.int16, 5123: np.uint16, 5125: np.uint32, 5126: np.float32}
NCOMP = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


def accessor(g, blob, i):
    a = g.accessors[i]
    bv = g.bufferViews[a.bufferView]
    n = NCOMP[a.type]
    dt = np.dtype(COMP[a.componentType])
    off = (bv.byteOffset or 0) + (a.byteOffset or 0)
    stride = bv.byteStride or dt.itemsize * n
    raw = np.frombuffer(blob, np.uint8, count=stride * (a.count - 1) + dt.itemsize * n, offset=off)
    if stride == dt.itemsize * n:
        return raw.view(dt).reshape(a.count, n)
    return np.stack([raw[k * stride:k * stride + dt.itemsize * n].view(dt) for k in range(a.count)])


def node_matrix(nd):
    if nd.matrix:
        return np.array(nd.matrix, np.float64).reshape(4, 4).T
    m = np.eye(4)
    if nd.scale:
        m = m @ np.diag(list(nd.scale) + [1])
    if nd.rotation:
        x, y, z, w = nd.rotation
        r = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                      [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                      [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
        rm = np.eye(4)
        rm[:3, :3] = r
        m = rm @ m
    if nd.translation:
        t = np.eye(4)
        t[:3, 3] = nd.translation
        m = t @ m
    return m


def load_gltf(path):
    g = GLTF2().load(path)
    blob = open(os.path.join(os.path.dirname(path), g.buffers[0].uri), "rb").read()
    meshes = []

    def walk(ni, parent):
        nd = g.nodes[ni]
        m = parent @ node_matrix(nd)
        if nd.mesh is not None:
            for pr in g.meshes[nd.mesh].primitives:
                v = accessor(g, blob, pr.attributes.POSITION).astype(np.float64)
                f = accessor(g, blob, pr.indices).reshape(-1, 3).astype(np.int64)
                uv = accessor(g, blob, pr.attributes.TEXCOORD_0).astype(np.float64)
                v = (np.c_[v, np.ones(len(v))] @ m.T)[:, :3]
                v = v[:, [0, 2, 1]] * [1, -1, 1]  # y-up to z-up
                # (x, y, z) to (x, -z, y) is a rotation: the triangles keep their winding
                meshes.append((trimesh.Trimesh(v, f, process=True), v, uv))
        for c in nd.children or []:
            walk(c, m)
    for ni in g.scenes[g.scene or 0].nodes:
        walk(ni, np.eye(4))
    return meshes


def unfold(m, limit_deg=70.0, passes=20):
    """The decimation's folds (a triangle turned back over its neighbour, which shades and shadows
    as a black notch) relaxed: only the vertices of concave edges sharper than the limit move,
    toward their neighbours' mean, until none is left."""
    m = m.copy()
    for _ in range(passes):
        bad = (m.face_adjacency_angles > np.radians(limit_deg)) & ~m.face_adjacency_convex
        if not bad.any():
            break
        verts = np.unique(m.face_adjacency_edges[bad])
        nb = m.vertex_neighbors
        v = m.vertices.copy()
        for i in verts:
            v[i] = 0.5 * v[i] + 0.5 * v[nb[i]].mean(0)
        m.vertices = v
    return m


def decimate(m, tris):
    if len(m.faces) <= tris:
        return m
    v, f = fast_simplification.simplify(m.vertices.astype(np.float32), m.faces.astype(np.int32),
                                        target_count=tris)
    return trimesh.Trimesh(v, f, process=True)


def texture(d, kind, size=128):
    """The model's map, box-filtered to size: each vertex takes its neighbourhood's mean, as the
    decimated stone's vertices stand for a patch of the scan. None if the model has none."""
    found = glob.glob(f"{d}/textures/*_{kind}_*")
    if not found:
        return None
    im = Image.open(found[0]).convert("RGB")
    return np.asarray(im.resize((size, size), Image.BOX), np.float64) / 255.0


def sample(tex, uv):
    h, w = tex.shape[:2]
    x = np.clip((uv[:, 0] % 1.0) * w, 0, w - 1).astype(int)
    y = np.clip((uv[:, 1] % 1.0) * h, 0, h - 1).astype(int)
    return tex[y, x]


stones = []  # (name, mesh in metres, raw vertices, their luminance x AO, their roughness)
for gl in sorted(glob.glob(f"{src}/*/*.gltf")):
    name = os.path.basename(os.path.dirname(gl))
    if name.startswith("lambis"):
        continue
    d = os.path.dirname(gl)
    diff, arm, rough_map = texture(d, "diff"), texture(d, "arm"), texture(d, "rough")
    loaded = load_gltf(gl)
    raw_v = np.concatenate([r[1] for r in loaded])
    raw_uv = np.concatenate([r[2] for r in loaded])
    lin = sample(diff, raw_uv) ** 2.2
    if arm is not None:  # AO, roughness, metal
        a = sample(arm, raw_uv)
        raw_ao, raw_rough = a[:, 0], a[:, 1]
    else:  # the mossy sets: roughness alone
        raw_ao, raw_rough = np.ones(len(raw_uv)), sample(rough_map, raw_uv)[:, 0]
    raw_lum = (lin @ [0.2126, 0.7152, 0.0722]) * np.sqrt(raw_ao)
    parts = []
    for m, _, _ in loaded:
        parts += m.split(only_watertight=False)
    big = max(p.extents.max() for p in parts)
    for k, p in enumerate(sorted(parts, key=lambda p: -p.extents.max())):
        if p.extents.max() < 0.30 * big or len(p.faces) < 300:
            continue
        stones.append((f"{name}_{k}", p, raw_v, raw_lum, raw_rough))
print(len(stones), "stones")

recs, sheet = [], []
for name, m, raw_v, raw_lum, raw_rough in stones:
    # lie on the flattest side: principal axes, longest along x, thinnest up
    c = m.vertices - m.vertices.mean(0)
    w, vecs = np.linalg.eigh(np.cov(c.T))
    R = vecs[:, ::-1]
    if np.linalg.det(R) < 0:
        R[:, 2] *= -1
    v = c @ R
    half = np.abs(v[:, 0]).max()
    v /= half
    zmin, zmax = v[:, 2].min(), v[:, 2].max()
    # the fuller side down: a stone rests on its broad face
    flip = (v[:, 2] - zmin).mean() > (zmax - v[:, 2]).mean()
    if flip:
        v[:, 2] = -v[:, 2]
        v[:, 1] = -v[:, 1]
        zmin, zmax = v[:, 2].min(), v[:, 2].max()
    shift = zmin + 0.30 * (zmax - zmin)
    v[:, 2] -= shift
    # the scan's vertices in the stone's frame, for its attributes
    rv = ((raw_v - m.vertices.mean(0)) @ R) / half
    if flip:
        rv[:, 1:] = -rv[:, 1:]
    rv[:, 2] -= shift
    tree = cKDTree(rv)
    base = trimesh.Trimesh(v, m.faces, process=True)
    mid = decimate(base, 4000)
    worn = mid.copy()
    trimesh.smoothing.filter_taubin(worn, lamb=0.55, nu=-0.56, iterations=40)
    for worn_flag, src_m in ((0, mid), (1, worn)):
        for cob, tris in ((1, 220), (0, 110)):
            d = unfold(decimate(src_m, tris))
            assert d.volume > 0, f"{name}: inside out"
            vn = d.vertex_normals
            dist, nb = tree.query(d.vertices, k=12)
            wgt = 1.0 / np.maximum(dist, 1e-4)
            wgt /= wgt.sum(1, keepdims=True)
            lum = (raw_lum[nb] * wgt).sum(1)
            rough = (raw_rough[nb] * wgt).sum(1)
            # the scan's pattern at reduced contrast: moss and lichen are not the beach's, and a
            # stone's albedo varies less over it than these scans' lit-and-stained surfaces suggest
            gain = 0.30 if "moss" in name else 0.50
            rel = np.clip(1.0 + gain * (lum / lum.mean() - 1.0), 0.60, 1.40)
            rough = np.clip(rough, 0.45, 0.97)
            if worn_flag:
                rough = rough * 0.85  # the sea polishes what it rounds
            attrs = np.c_[rel, rough]
            recs.append((worn_flag | (cob << 1), d.vertices.astype(np.float32), vn.astype(np.float32),
                         attrs.astype(np.float32), d.faces.astype(np.uint16)))
            if cob:
                sheet.append((name + (" worn" if worn_flag else ""), d, rel, rough))

with open(f"{out}/beach_stones.bin", "wb") as f:
    f.write(struct.pack("<3I", 0x4E545342, 2, len(recs)))
    for flags, v, n, at, t in recs:
        f.write(struct.pack("<3I", flags, len(v), len(t)))
        f.write(np.c_[v, n, at].astype("<f4").tobytes())
        f.write(t.astype("<u2").tobytes())
print("wrote", len(recs), "stones,", os.path.getsize(f"{out}/beach_stones.bin"), "bytes")
for name, d, rel, rough in sheet:
    print(f"  {name:34s} rel {rel.min():.2f}..{rel.max():.2f} sd {rel.std():.2f}  rough {rough.min():.2f}..{rough.max():.2f} mean {rough.mean():.2f}")

# contact sheet: each stone from 35 degrees above, lit from the upper left
cell = 200
cols = 8
img = Image.new("RGB", (cols * cell, ((len(sheet) + cols - 1) // cols) * cell), (245, 245, 245))
dr = ImageDraw.Draw(img)
el = np.radians(35)
fwd = np.array([0, np.cos(el), -np.sin(el)])
L = np.array([-0.5, -0.4, 0.77])
L /= np.linalg.norm(L)
for k, (name, d, rel, rough) in enumerate(sheet):
    ox, oy = (k % cols) * cell + cell // 2, (k // cols) * cell + cell // 2 + 15
    up = np.cross(np.array([1.0, 0, 0]), fwd)
    tri = d.vertices[d.faces]
    depth = (tri.mean(1) @ fwd)
    fn = d.face_normals
    for i in np.argsort(-depth):
        if fn[i] @ fwd > 0:
            continue
        sh = 0.25 + 0.75 * max(fn[i] @ L, 0)
        pts = [(ox + p[0] * 80, oy - (p @ up) * 80) for p in tri[i]]
        col = int(min(255, (60 + 170 * sh) * 0.75 * rel[d.faces[i]].mean()))
        dr.polygon(pts, fill=(col, int(col * 0.96), int(col * 0.9)))
    dr.text(((k % cols) * cell + 4, (k // cols) * cell + 2), name[:30], fill=(0, 0, 0))
img.save(f"{out}/stones_sheet.png")
