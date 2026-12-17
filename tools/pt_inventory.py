"""Inventory Xbox shader tags, referenced bitmaps and BSP triangle ranges. Local evidence only."""

import argparse
import hashlib
import json
import re
import struct
from pathlib import Path

import hud_assets
import numpy as np
from lightmap_fingerprint import TagCache
from PIL import Image, ImageDraw
from rt2_lightdata_audit import all_tags, f32, group

# world_rt_game.c's world_rt_eval_environment and world_rt_shader_model
SLOTS = {
    "senv": {
        "base": 0x88,
        "detail": 0xB8,
        "secondary": 0xCC,
        "micro": 0xFC,
        "bump": 0x128,
        "glow": 0x254,
        "cube": 0x324,
    },
    "soso": {"base": 0xA4, "multi": 0xBC, "detail": 0xDC, "cube": 0x164},
}


def key(path):
    return path.lower().replace("\\", "/")


def bitmap(cache, address):
    p = cache.u32(address + 0x64)
    w, h, _, _, fmt, flags = struct.unpack("<5hH", cache.bytes(p + 4, 12))
    start, size = cache.u32(p + 24), cache.u32(p + 28)
    return {"width": w, "height": h, "format": fmt, "flags": flags, "pixels": cache.file[start : start + size]}


def tags(cache):
    for i, groups, name, address in all_tags(cache):
        kind = groups[0]
        if kind not in SLOTS:
            continue
        maps = {}
        for slot, offset in SLOTS[kind].items():
            ref = cache.u32(address + offset + 12)
            types, path, p = group(cache, ref)
            if types and types[0] == "bitm" and cache.i32(p + 0x60) > 0:
                image = bitmap(cache, p)
                pixels = image.pop("pixels")
                maps[slot] = dict(image, path=key(path), address=p, sha256=hashlib.sha256(pixels).hexdigest())
        shader = {
            "path": key(name),
            "kind": kind,
            "maps": maps,
            "power": f32(cache, address + 4),
            "flags": cache.u32(address + 0x28) & 0xFFFF,
            "uses": [],
        }
        if kind == "senv":
            shader.update(
                specular=f32(cache, address + 0x290),
                reflection=f32(cache, address + 0x2F4, 2),
                blend=cache.i16(address + 0x2A),
                detail_fn=cache.i16(address + 0xB0),
                scales=[f32(cache, address + off) for off in (0xB4, 0xC8, 0xF8, 0x124)],
            )
        else:
            shader.update(reflection=[f32(cache, address + off) for off in (0x144, 0x154)])
        yield i, shader


def blocks(c, addr, stride):
    start = c.u32(addr + 4)
    for j in range(c.i32(addr)):
        yield start + j * stride


def geometry(c, shaders):
    for bsp, structure, _ in c.bsps():
        surfaces = c.u32(structure + 0xFC)
        for page in blocks(c, structure + 0x104, 0x20):
            for m in blocks(c, page + 0x14, 0x100):
                index = c.u32(m + 12) & 65535
                if index not in shaders:
                    continue
                first, count = c.i32(m + 20), c.i32(m + 24)
                use = {"bsp": bsp, "first": first, "triangles": count}
                shaders[index]["uses"].append(use)
                n, data = c.i32(m + 0xB4), c.u32(m + 0xF8)
                if not data or n <= 0 or count <= 0 or first < 0 or c.i32(m + 0xEC) < n * 32:
                    continue
                verts = np.frombuffer(c.bytes(data, n * 32), "<f4").reshape(-1, 8)
                idx = np.frombuffer(c.bytes(surfaces + first * 6, count * 6), "<u2").reshape(-1, 3)
                if idx.max() >= n:
                    continue
                xyz, uv = verts[:, :3], verts[:, 6:]
                edges = xyz[idx[:, 1:]] - xyz[idx[:, :1]]
                normal = np.cross(edges[:, 0], edges[:, 1])
                area = np.linalg.norm(normal, axis=1)
                t = uv[idx[:, 1:]] - uv[idx[:, :1]]
                uv_area = abs(t[:, 0, 0] * t[:, 1, 1] - t[:, 1, 0] * t[:, 0, 1]).sum()
                use.update(
                    bounds=[xyz.min(0).tolist(), xyz.max(0).tolist()],
                    area=float(area.sum() / 2),
                    normal=(normal[area.argmax()] / max(area.max(), 1e-9)).tolist(),
                    uv_per_unit=float(np.sqrt(uv_area / max(area.sum(), 1e-9))),
                )


def inventory(path, out):
    cache = TagCache(path)
    shaders = dict(tags(cache))
    geometry(cache, shaders)
    result = {
        "map": path.stem,
        "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
        "shaders": list(shaders.values()),
    }
    out.write_text(json.dumps(result, allow_nan=False))
    return result


def decode(info):
    if info["format"] == 17:
        # Xbox P8 bump maps index the same vector palette as rasterizer_xbox.c.
        src = Path(__file__).resolve().parents[1] / "source/bitmaps/bitmaps.c"
        table = src.read_text().split("pixel32 global_vector_palette[", 1)[1].split("};", 1)[0]
        palette = np.array([int(s, 16) for s in re.findall(r"0x[0-9a-fA-F]+", table)], "<u4")
        rgba = palette.view("u1").reshape(256, 4)[:, [2, 1, 0, 3]]
        return rgba[hud_assets.stored_texels(dict(info, format=0))[..., 0]]
    if info["format"] == 6:
        raw = hud_assets.stored_texels(info)
        v = raw[..., 0].astype(np.uint16) + (raw[..., 1].astype(np.uint16) << 8)
        return np.stack(
            [(v >> 11) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31, np.full_like(v, 255)],
            axis=2,
        ).astype("u1")
    return hud_assets.decode_bitmap(info)


def textures(path, out, paths):
    cache = TagCache(path)
    shaders = {s["path"]: s for _, s in tags(cache)}
    cells = ["base", "alpha", "bump", "bump.a", "detail", "secondary", "micro", "glow", "cube", "multi"]
    sheet = Image.new("RGB", (len(cells) * 126, 154 * len(paths)), "#202429")
    draw = ImageDraw.Draw(sheet)
    for row, name in enumerate(paths):
        shader = shaders[name]
        y = row * 154
        draw.text(
            (4, y),
            f"{name}   reflection {np.round(shader['reflection'], 2)}   "
            f"power {shader['power']:.2f}   flags {shader['flags']:x}",
            fill="white",
        )
        for j, slot in enumerate(cells):
            src = {"alpha": "base", "bump.a": "bump"}.get(slot, slot)
            if src not in shader["maps"]:
                continue
            info = bitmap(cache, shader["maps"][src]["address"])
            try:
                im = Image.fromarray(decode(info))
            except (ValueError, KeyError) as exc:
                print(name, slot, exc)
                continue
            im = im.getchannel("A") if src != slot else im.convert("RGB")
            im.thumbnail((124, 117))
            sheet.paste(im, (j * 126, y + 32))
            draw.text((j * 126, y + 15), slot, fill="#7ccada")
    sheet.save(out)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("maps", type=Path, nargs="+")
    p.add_argument("--out", type=Path, default=Path("build/materials/inventory"))
    p.add_argument("--sheet", nargs="+", help="shader paths in one map, --out is a PNG")
    args = p.parse_args()
    if args.sheet:
        return textures(args.maps[0], args.out, args.sheet)
    args.out.mkdir(exist_ok=True, parents=True)
    shaders, images, pixels, bases = set(), set(), set(), set()
    for path in args.maps:
        scene = inventory(path, args.out / (path.stem + ".json"))
        for s in scene["shaders"]:
            shaders.add(s["path"])
            for slot, m in s["maps"].items():
                images.add(m["path"])
                pixels.add(m["sha256"])
                if slot == "base":
                    bases.add(m["path"])
        print(path.stem, len(scene["shaders"]), flush=True)
    print(
        len(shaders),
        "shader paths,",
        len(images),
        "bitmap paths,",
        len(bases),
        "base paths,",
        len(pixels),
        "distinct first-bitmap payloads",
    )


if __name__ == "__main__":
    main()
