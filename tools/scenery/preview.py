"""Produce a portable file:// study. The viewer reads the same binaries as the consumer."""

import base64
from pathlib import Path

import numpy as np
import pt_rocks as rocks

from . import bake, shrub_form, tree_form


def b64(data):
    return base64.b64encode(data).decode("ascii")


def geometry(p, f, uv, n):
    return {
        "v": b64(np.column_stack((p, n, uv)).astype("<f4")),
        "i": b64(f.astype("<u4")),
    }


def wall_geometry(cache, row):
    scenario = next(a for g, _, a in cache.instances if g == "scnr")
    batches = []
    best = None
    for bsp, tag, first, v, f in rocks.bsp_batches(
        cache, scenario, lambda name: name.replace(chr(92), "/").lower() == row["path"]
    ):
        if tag != row["shader"] or not len(f):
            continue
        batches.append((bsp, v, f))
        a, b, c = v[f, :3].transpose(1, 0, 2)
        cross = np.cross(c - a, b - a)
        area = np.linalg.norm(cross, axis=1)
        # Favor high, upright faces away from narrow slivers.
        score = (
            (area - np.abs(cross[:, 2]))
            * area
            / np.maximum(0.0001, np.sum((b - a) ** 2 + (c - a) ** 2, axis=1))
        )
        k = score.argmax()
        if best is None or best[0] < score[k]:
            best = score[k], v, f, k, bsp, first
    if not best:
        raise ValueError("Missing BSP geometry")
    _, v, f, k, bsp, first = best
    parts = [
        (row, wall_batch(p, indices))
        for section, p, indices in batches
        if section == bsp
    ]
    return parts, wall_frame(v, f, k, bsp, first)


def wall_batch(v, f):
    bits = v[:, 3].copy().view("<u4")
    n = np.column_stack(
        [
            ((bits << left).view("<i4") >> right) / float(2 ** (31 - right) - 1)
            for left, right in [(21, 21), (10, 21), (0, 22)]
        ]
    )
    return v[:, :3], f, v[:, 6:8], n


def wall_frame(v, f, k, bsp, first):
    n = wall_batch(v, f)[3]
    a, b, c = v[f[k], :3]
    axis = np.cross(c - a, b - a)
    axis /= np.linalg.norm(axis)
    if np.dot(axis, n[f[k]].mean(0)) < 0:
        axis *= -1
    radius = min(4.2, max(1.0, np.linalg.norm(b - c) * 0.27))
    framing = {
        "center": ((a + b + c) / 3).tolist(),
        "radius": float(radius),
        "angle": float(np.arctan2(axis[1], axis[0])),
        "pitch": float(np.arcsin(np.clip(axis[2], -0.8, 0.8))),
        "bsp": bsp,
        "first": first,
    }
    return framing


def model_geometry(cache, row):
    address = cache.instances[row["tag"]][2]
    scale = [v or 1 for v in cache.at(address, "ff", 0x30)]
    blocks = cache.block(address, 0xD0, 48)
    selected = {
        next(g for g in reversed(region[0]) if g >= 0)
        for region in row["regions"]
        if region
    }
    parts = []
    for part in row["parts"]:
        if part["geometry"] in selected:
            ref = cache.block(blocks[part["geometry"]], 0x24, 104)[part["part"]]
            p, f, uv, n = rocks.read_part(cache, ref, row["path"])
            parts.append((part, (p, f, uv * scale, n)))
    xyz = np.concatenate([g[0] for _, g in parts])
    center = 0.5 * (xyz.max(0) + xyz.min(0))
    return parts, {
        "center": center.tolist(),
        "radius": float(np.ptp(xyz, axis=0).max()) * 0.57,
        "angle": -1.1,
        "pitch": 0.09 if row["family"] in ("tree", "bush") else 0.26,
    }


def detail_layers(cache, row):
    """rasterizer_xbox_environment's detail slots and tag-authored scale."""
    address = cache.instances[row["shader"]][2]
    ids = [cache.reference(address, off) for off in (0xB8, 0xCC, 0xFC)]
    rescale = cache.at(address, "H", 0x6C)[0] & 1
    base = cache.bitmap(row["bitmap"])
    scales = []
    for slot, off in zip(ids, (0xB4, 0xC8, 0xF8)):
        scale = cache.at(address, "f", off)[0]
        tex = cache.bitmap(slot) if rescale and slot is not None else base
        scales.extend(scale * base[k] / tex[k] for k in ("width", "height"))
    modes = [cache.at(address, "h", off)[0] for off in (0x2A, 0xB0, 0xF4)]
    return {"layers": ids, "scales": scales, "modes": modes}


def vegetation_species(row):
    """IDs in foliage.glsl, matched against the model name, not map-local tags."""
    name = row["path"].rsplit("/", 1)[-1]
    if row["family"] == "tree":
        for prefix, species in (
            ("tree_pine_snow", 2),
            ("tree_pine", 1),
            ("tree_desert", 3),
            ("tree_leafy_stump", 4),
            ("tree_wall", 5),
            ("tree_leafy_fallentrunk", 11),
            ("tree_leafy", 0),
        ):
            if name.startswith(prefix):
                return species
    if row["family"] == "bush":
        for prefix, species in (
            ("plant fern", 6),
            ("b40_snowbush", 7),
            ("c40_snowbush", 7),
            ("c10_", 8),
            ("plant_yellow", 9),
            ("plant_broadleaf", 10),
        ):
            if name.startswith(prefix):
                return species
    return -1


def assets(path, pack, blob, selection):
    cache = rocks.XboxMap(path)
    textures, samples = {}, []
    for row in pack["walls"] + pack["models"]:
        tag = row["shader"] if row["family"] == "cliff" else row["tag"]
        if tag not in selection:
            continue
        extract = wall_geometry if row["family"] == "cliff" else model_geometry
        parts, frame = extract(cache, row)
        species = vegetation_species(row)
        foliage = {}
        if species >= 0:
            form = tree_form if row["family"] == "tree" else shrub_form
            foliage = {
                lod: form.refine(row, parts, tier)
                for lod, tier in (("mid", 1), ("near", 2))
            }
        draws = []
        for i, (part, g) in enumerate(parts):
            base = part["bitmap"]
            draw = {
                "source": geometry(*g),
                "material": bake.MATERIALS.index(part["material"]),
                "texture": base,
                "flags": part["flags"],
            }
            if row["family"] == "cliff":
                draw.update(detail_layers(cache, part))
            if species == 7:
                # Snow bush and its dark variant share their bitmap. Use the
                # model shader controls at the midpoint of the animation.
                addr = cache.instances[part["shader"]][2]
                draw["translucency"] = cache.at(addr, "f", 0x38)[0]
                bounds = np.array(cache.at(addr, "6f", 0x78)).reshape(2, 3)
                draw["glow"] = bounds.mean(axis=0).tolist()
            for lod, refined in foliage.items():
                draw[lod] = geometry(*refined[i][1])
            for texture in [base, *draw.get("layers", [])]:
                if texture is not None and texture not in textures:
                    image = np.rint(cache.bitmap_rgba(texture)).astype("u1")
                    textures[texture] = {
                        "w": image.shape[1],
                        "h": image.shape[0],
                        "rgba": b64(image),
                    }
            if row["family"] == "rock":
                shape = next(
                    s for s in row["shapes"] if s["geometry"] == part["geometry"]
                )
                for lod, rec in shape["lods"].items():
                    begin = rec["offset"]
                    split = begin + rec["vertices"] * 32
                    draw[lod] = {
                        "v": b64(blob[begin:split]),
                        "i": b64(blob[split : split + rec["triangles"] * 12]),
                    }
            draws.append(draw)
        samples.append(
            dict(
                family=row["family"],
                path=row["path"],
                tag=tag,
                map=pack["map"],
                profile=pack["profile_id"],
                species=species,
                draws=draws,
                **frame,
            )
        )
    return {"samples": samples, "textures": textures}


def gallery(out, paths, packs, picks):
    wanted = set(picks)
    payload = []
    for path, pack in zip(paths, packs):
        stem = pack["map"]
        ids = [w["shader"] for w in pack["walls"]] + [m["tag"] for m in pack["models"]]
        selection = [i for i in ids if not picks or f"{stem}:{i}" in wanted]
        if not selection:
            continue
        wanted.difference_update(f"{stem}:{i}" for i in selection)
        # Only the data payload is cached. Shader/UI iteration is independent.
        stamp = [
            bake.file_hash(Path(module.__file__)) for module in (tree_form, shrub_form)
        ]
        stamp += [
            bake.file_hash(Path(__file__)),
            pack["map_sha256"],
            pack["recipe"],
            selection,
        ]
        folder = out / stem
        dest = folder / ("preview-" + bake.digest(bake.encode(stamp)) + ".json")
        if not dest.exists():
            blob = (folder / (pack["mesh_sha256"] + ".bin")).read_bytes()
            bake.atomic(dest, bake.encode(assets(path, pack, blob, selection)))
        payload.append(dest.read_text())
    if wanted or not payload:
        raise ValueError(f"No matching samples for {sorted(wanted)}")
    src = (bake.ROOT / "viewer.html").read_text()
    glsl = (bake.ROOT.parent / "rock_study/rock.glsl").read_text() + (
        bake.ROOT / "surface.glsl"
    ).read_text()
    glsl += "\n" + (bake.ROOT / "foliage.glsl").read_text()
    data = ",".join(payload).replace("<", "\\u003c")
    bake.atomic(
        out / "index.html",
        src.replace("/*SHADER*/", glsl).replace("/*DATA*/", data).encode(),
    )
