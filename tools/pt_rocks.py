"""Bake local rock study sidecars from original Xbox maps. See tools/rock_study/README.md."""

import argparse
import hashlib
import json
import struct
from pathlib import Path

import numpy as np

if __package__:
    from .mcc_texture_remap import TAG_BASE, XboxMap
    from .rock_study.contact import contact
    from .rock_study.mesh import PROFILES, refine
else:
    from mcc_texture_remap import TAG_BASE, XboxMap
    from rock_study.contact import contact
    from rock_study.mesh import PROFILES, refine


# Artistic defaults, not material IDs. Tag and bitmap IDs change between maps.
ENVIRONMENTS = {
    "a30": "forest", "a50": "desert", "b30": "beach", "b40": "snow",
    "c10": "forest", "c40": "snow", "d20": "volcanic",
    "bloodgulch": "desert", "sidewinder": "snow",
}


def rotation(angles):
    """Row-vector form of matrix4x3_rotation_from_angles in matrix_math.c."""
    cy, cp, cr = np.cos(angles)
    sy, sp, sr = np.sin(angles)
    return np.array([
        [cy * cp, sy * cr - cy * sp * sr, cy * sp * cr + sy * sr],
        [-sy * cp, sy * sp * sr + cy * cr, cy * sr - sy * sp * cr],
        [-sp, -cp * sr, cp * cr],
    ])


def scenery_placements(cache, scenario):
    palette = [cache.reference(p, 0) for p in cache.block(scenario, 0x21C, 48)]
    for index, obj in enumerate(cache.block(scenario, 0x210, 72)):
        slot, = cache.at(obj, "h")
        if not 0 <= slot < len(palette) or palette[slot] is None:
            continue
        kind, _, scenery = cache.instances[palette[slot]]
        if kind != "scen":
            continue
        tag = cache.reference(scenery, 0x28)
        if tag is None:
            continue
        group, name, _ = cache.instances[tag]
        if group != "mode":
            continue
        yield dict(index=index, model=tag, variant=cache.at(obj, "h", 6)[0], position=cache.at(obj, "3f", 8),
                   angles=cache.at(obj, "3f", 20), bsp_mask=cache.at(obj, "H", 32)[0])


def placements(cache, scenario):
    for item in scenery_placements(cache, scenario):
        name = cache.instances[item["model"]][1]
        if name.lower().replace("\\", "/").startswith("scenery/rocks/"):
            yield item


def strip(indices):
    # Strip parity includes degenerate bridge triangles.
    if len(indices) < 3:
        return np.empty((0, 3), dtype=int)
    f = np.lib.stride_tricks.sliding_window_view(indices, 3).copy()
    f[1::2, :2] = f[1::2, 1::-1]
    return f[np.all(f != np.roll(f, 1, axis=1), axis=1)]


def read_part(cache, part, name):
    uv, faces, p, normals = cache.part_geometry(part)
    if uv is None:
        raise ValueError(f"{name} has no vertex data")
    mode, _, count = cache.at(part, "hHi", 0x44)
    if mode:
        hardware, = cache.at(part, "I", 0x50)
        offset = (cache.at(hardware, "I", 4)[0] | 0x80000000) - TAG_BASE
        faces = strip(np.frombuffer(cache.tags, "<u2", count+2, offset).astype(int))
    return p, faces, uv, normals


def shapes(cache, tag):
    """Highest LOD of each alternative of a single-region, single-part scenery model."""
    _, name, address = cache.instances[tag]
    regions = cache.block(address, 0xC4, 0x4C)
    if len(regions) != 1:
        raise ValueError(f"{name} needs multi-region support")
    geometries = cache.block(address, 0xD0, 0x30)
    shaders = cache.block(address, 0xDC, 32)
    scale = [v or 1.0 for v in cache.at(address, "ff", 0x30)]
    for number, perm in enumerate(cache.block(regions[0], 0x40, 0x58)):
        levels = [i for i in cache.at(perm, "5h", 0x40) if i >= 0]
        if not levels:
            continue
        parts = cache.block(geometries[levels[-1]], 0x24, 0x68)
        if len(parts) != 1:
            raise ValueError(f"{name} needs multi-part support")
        part, = parts
        shader_index, = cache.at(part, "h", 4)
        if not 0 <= shader_index < len(shaders):
            raise ValueError(f"{name} has an invalid shader index")
        shader = cache.reference(shaders[shader_index], 0)
        if shader is None:
            raise ValueError(f"{name} has no shader")
        kind, path, root = cache.instances[shader]
        if kind != "soso":
            raise ValueError(f"{name} has unsupported shader {kind}")
        p, faces, uv, normals = read_part(cache, part, name)
        info = dict(permutation=number, variant=cache.at(perm, "h", 0x24)[0],
                    geometry=levels[-1], shader=path, bitmap=cache.reference(root, 0xA4))
        yield info, (p, faces, uv * scale, normals)


def ground_material(name):
    leaf = name.lower().replace("\\", "/").split("/")[-1]
    return any(word in leaf for word in ("ground", "riverbed", "beach", "swamp_", "cliff_snow",
                                          "cliff_ice", "b40_cliff_cmap", "b40_cliff_wall",
                                          "sidewinder ice", "c10 moss", "a50 cell01_top"))


def bsp_batches(cache, scenario, accept):
    """Stream compressed BSP vertices directly from the decompressed map."""
    for i, ref in enumerate(cache.block(scenario, 0x5A4, 32)):
        start, size, base = cache.at(ref, "III")
        data = memoryview(cache.data)[start:start+size]

        def word(addr):
            return struct.unpack_from("<I", data, addr-base)[0]

        def block(addr, stride):
            first = word(addr+4)
            return range(first, first+stride*word(addr), stride)

        structure = word(base)
        surfaces = word(structure+0xFC)
        for page in block(structure+0x104, 32):
            for mat in block(page+20, 256):
                shader = word(mat+12) & 0xffff
                if shader == 0xffff or not accept(cache.instances[shader][1]):
                    continue
                first, count = word(mat+20), word(mat+24)
                idx = np.frombuffer(data, "<u2", count*3, surfaces-base+first*6)
                vertices = np.frombuffer(data, "<f4", word(mat+0xB4)*8, word(mat+0xF8)-base)
                yield i, shader, first, vertices.reshape(-1, 8), idx.reshape(-1, 3)


def terrain(cache, scenario):
    from itertools import groupby

    batches = bsp_batches(cache, scenario, ground_material)
    for i, group in groupby(batches, key=lambda batch: batch[0]):
        yield i, np.concatenate([vertices[faces, :3] for _, _, _, vertices, faces in group])


def bake_contacts(cache, scenario, items, models):
    for bsp, ground in terrain(cache, scenario):
        lower, upper = ground.min(axis=1), ground.max(axis=1)
        for item in items:
            if item["bsp_mask"] and not item["bsp_mask"] & (1 << bsp):
                continue
            matrix = rotation(item["angles"])
            for shape, (points, faces) in models[item["model"]].items():
                p = points @ matrix + item["position"]
                near = np.all((upper >= p.min(0)) & (lower <= p.max(0)), axis=1)
                if near.any():
                    result = contact(p, faces, ground[near])
                    if result:
                        item["contacts"].append(dict(bsp=bsp, permutation=shape, **result))


def bake(path, out, profile=None, levels=3):
    cache = XboxMap(path)
    scenario = next(a for g, _, a in cache.instances if g == "scnr")
    items = list(placements(cache, scenario))
    if not items:
        return None
    env = profile or ENVIRONMENTS.get(path.stem.lower())
    if env not in PROFILES:
        raise ValueError(f"Choose a --profile for {path.name}")
    folder = out / path.stem
    folder.mkdir(exist_ok=True, parents=True)
    models, records = {}, {}
    for tag in sorted({item["model"] for item in items}):
        records[tag] = dict(name=cache.instances[tag][1], shapes=[])
        models[tag] = {}
        for info, raw in shapes(cache, tag):
            n = info["permutation"]
            refined = refine(*raw[:3], env, levels)
            models[tag][n] = refined[:2]
            arrays = {}
            for stage, geometry in (("source", raw), ("refined", refined)):
                for key, value in zip(("position", "face", "uv", "normal"), geometry):
                    arrays[f"{stage}_{key}"] = value.astype("<u4" if key == "face" else "<f4")
            filename = f"rock-{tag}-{n}.npz"
            np.savez(folder / filename, **arrays)
            records[tag]["shapes"].append(dict(**info, file=filename, source_faces=len(raw[1]),
                                              refined_faces=len(refined[1])))
        if not models[tag]:
            raise ValueError(f"No renderable shapes for {records[tag]['name']}")
    for item in items:
        item["contacts"] = []
    bake_contacts(cache, scenario, items, models)
    result = dict(version=1, map=path.name, map_sha256=hashlib.sha256(cache.data).hexdigest(),
                  profile=env, profile_id=PROFILES.index(env), levels=levels, models=records, placements=items)
    (folder / "rocks.json").write_text(json.dumps(result, allow_nan=False, separators=(",", ":"))+"\n")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("maps", type=Path, nargs="+")
    parser.add_argument("--out", type=Path, default=Path("build/rocks"))
    parser.add_argument("--profile", choices=PROFILES)
    parser.add_argument("--levels", type=int, choices=range(4), default=3)
    args = parser.parse_args()
    for path in args.maps:
        result = bake(path, args.out, args.profile, args.levels)
        if not result:
            print(path.name, "no placed rock models")
            continue
        placements = result["placements"]
        count = sum(bool(item["contacts"]) for item in placements)
        shapes = sum(len(m["shapes"]) for m in result["models"].values())
        print(path.name, result["profile"], shapes, "shapes,", len(placements),
              "placements,", count, "with at least one contour", flush=True)


if __name__ == "__main__":
    main()
