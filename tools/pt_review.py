"""Make three-way sheets, pixel queries and coverage reports from local pt_author captures."""

import argparse
import base64
import hashlib
import json
from collections import Counter
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont
from pt_author import write
from pt_finishes import ART, records


def load(path):
    return json.loads(path.read_text())


def colour(name):
    return list(hashlib.sha256(name.encode()).digest()[:3]) if name else [0, 0, 0]


def image(rgb):
    return Image.fromarray(np.clip(rgb * 255 + 0.5, 0, 255).astype("u1"))


def linear(im):
    x = np.asarray(im.convert("RGB"), dtype=np.float32) / 255
    return np.where(x <= 0.04045, x / 12.92, ((x + 0.055) / 1.055) ** 2.4)


def display(rgb):
    return image(np.where(rgb <= 0.0031308, rgb * 12.92, 1.055 * rgb ** (1 / 2.4) - 0.055))


def oct_normal(pair):
    x, y = pair[..., 0], pair[..., 1]
    z = 1 - abs(x) - abs(y)
    t = np.maximum(-z, 0)
    n = np.stack([x - np.copysign(t, x), y - np.copysign(t, y), z], axis=-1)
    return n / np.linalg.norm(n, axis=-1, keepdims=True)


def sheet(rows, titles, path, width=720, detail_titles=None):
    cell = int(width * rows[0][0].height / rows[0][0].width)
    out = Image.new("RGB", (width * len(titles), (cell + 38) * len(rows)), "#101a24")
    draw = ImageDraw.Draw(out)
    font = ImageFont.load_default(size=19)
    for i, row in enumerate(rows):
        for j, im in enumerate(row):
            x, y = width * j, i * (cell + 38)
            title = detail_titles[j] if i and detail_titles else titles[j]
            draw.text((x + 12, y + 7), title, fill=["white", "#bcdbff", "#94e8cc"][j % 3], font=font)
            out.paste(im.resize((width, cell), Image.Resampling.LANCZOS), (x, y + 38))
    out.save(path, quality=95)


def check_pair(a, b):
    for field in ("spp", "plays", "stream", "shots", "exe", "shaders", "indices", "guides"):
        if a.get(field) != b.get(field):
            raise ValueError(f"mismatched {field}")
    ignored = {"HALO_PT_MATERIAL_MODE", "HALO_LT2_MATERIALS"}
    for field in (a["env"].keys() | b["env"].keys()) - ignored:
        if a["env"].get(field) != b["env"].get(field):
            raise ValueError(f"mismatched {field}")


def stats(rgb):
    luma = rgb @ np.array([0.2126, 0.7152, 0.0722])
    saturation = 1 - rgb.min(axis=-1) / np.maximum(rgb.max(axis=-1), 1e-6)
    saturation[rgb.max(axis=-1) == 0] = 0
    average = rgb.mean(axis=0)
    return {
        "mean": luma.mean(),
        "std": luma.std(),
        "p99": np.percentile(luma, 99),
        "saturation": float(saturation.mean()),
        "rgb_fraction": (average / max(float(average.sum()), 1e-6)).tolist(),
        "clipping": float(np.mean(rgb.max(axis=-1) >= 1)),
        "rgb": rgb.mean(axis=0).tolist(),
    }


def review(root, out, before, after, table, pick=None):
    base = root / "baseline"
    names = {int(k): v for k, v in load(base / "names.json").items()}
    a, b = load(root / before / "run.json"), load(root / after / "run.json")
    check_pair(a, b)
    guide_run = load(base / "run.json")
    if any(load(root / label / "names.json") != load(base / "names.json") for label in (before, after)):
        raise ValueError("material ID mapping changed")
    for name in ("pt", "classic"):
        record = load(root / name / "record.json")
        if name == "pt":
            pt = record
        elif any(record[k] != pt[k] for k in ("game", "map", "cameras")) or any(
            record["settings"][k] != pt["settings"][k]
            for k in (
                "HALO_WINDOW_SIZE",
                "HALO_FRAME_TIME",
                "HALO_SCREENSHOT_AT",
                "HALO_NETWORK_TEST_CUES",
                "HALO_RANDOM_SEED",
            )
        ):
            raise ValueError("classic camera or timing mismatch")
    indices = a.get("indices", range(len(a["shots"])))
    if pick and pick[0] not in indices:
        raise ValueError("camera index outside capture")
    if a["stream"] != pt["stream"] or a["stream"] != guide_run["stream"] or a["shots"] != guide_run["shots"]:
        raise ValueError("guide stream mismatch")
    if a["mode"] != 0 or a["table"] or not (b["mode"] or b["table"]):
        raise ValueError("select an existing PT baseline and an authored candidate")
    if b.get("finishes") is not None and b["finishes"] != table:
        raise ValueError("authoring snapshot differs from review table")
    spp = a["spp"] * a["plays"]
    titles = ["Classic", f"Existing PT   /   {spp} spp", f"Authored PT   /   {spp} spp"]
    counts, rows = Counter(), []
    for i in indices:
        if pick and i != pick[0]:
            continue
        dest = out / root.name / str(i)
        dest.mkdir(parents=True, exist_ok=True)
        data = np.load(base / str(i) / "guide.npz")
        guide, normal, face = data["material"], data["normal"], data["face"]
        ids = guide[..., 0].astype(int)
        if pick:
            _, x, y = pick
            if not 0 <= y < ids.shape[0] or not 0 <= x < ids.shape[1]:
                raise ValueError("pixel outside guide")
            name = names.get(ids[y, x])
            print(
                json.dumps(
                    {
                        "shader": name,
                        "guide": guide[y, x].tolist(),
                        "face": face[y, x].tolist(),
                        "entry": table.get(name),
                    },
                    indent=2,
                )
            )
            return
        pics = [Image.open(root / "classic" / f"at{i}.bmp").convert("RGB")] + [
            Image.open(root / label / str(i) / "pt.png").convert("RGB") for label in (before, after)
        ]
        if any(pic.size != ids.shape[::-1] for pic in pics):
            raise ValueError("use full-resolution guides")
        rows.append(pics)
        for key, pic in zip(["classic", "before", "after"], pics):
            pic.save(dest / (key + ".png"))
        sheet([pics], titles, dest / "compare.jpg", pics[0].width)
        rgb = [linear(pic) for pic in pics]
        levels = [np.mean(im @ np.array([0.2126, 0.7152, 0.0722])) for im in rgb]
        sheet(
            [[display(im * (levels[0] / max(level, 1e-6))) for im, level in zip(rgb, levels)]],
            titles,
            dest / "normalized.jpg",
        )
        split = pics[1].copy()
        split.paste(pics[2].crop((split.width // 2, 0, *split.size)), (split.width // 2, 0))
        split.save(dest / "split.png")

        # CIELAB lightness change in displayed SDR. Sign is red for more, blue for less.
        def lightness(im):
            lum = im @ np.array([0.2126, 0.7152, 0.0722])
            return np.where(lum > (6 / 29) ** 3, 116 * np.cbrt(lum) - 16, 903.3 * lum)

        delta = (lightness(rgb[2]) - lightness(rgb[1])) / 12
        image(np.stack([delta, abs(delta) * 0.32, -delta], axis=-1)).save(dest / "lightness.png")
        image(0.5 + 0.5 * oct_normal(normal)).save(dest / "normal.png")
        image(0.5 + 0.5 * oct_normal(face)).save(dest / "face.png")
        display(data["albedo"]).save(dest / "albedo.png")
        if "emission" in data:
            display(data["specular"]).save(dest / "source-specular.png")
            display(data["emission"] / (1 + data["emission"])).save(dest / "emission.png")
        image(guide[..., 1]).save(dest / "source-roughness.png")
        image(guide[..., 2]).save(dest / "mask.png")
        overlays = {k: np.zeros((*ids.shape, 3), dtype="u1") for k in ("shader", "family", "review", "recipe")}
        roughness, reflectance = np.zeros(ids.shape), np.zeros(ids.shape)
        group = {}
        for uid in np.unique(ids):
            name = names.get(uid, "")
            group.setdefault(name, []).append(uid)
        summary = {}
        for name, indices in group.items():
            mask = np.isin(ids, indices)
            num = int(mask.sum())
            counts[name] += num
            item = table.get(name)
            overlays["shader"][mask] = colour(name)
            if item:
                overlays["family"][mask] = colour(item["family"])
                overlays["review"][mask] = [40, 182, 136] if item.get("status") == "validated" else [248, 179, 76]
                weight = np.where(guide[mask, 2] < 0, 1.0, np.minimum(guide[mask, 2], 1.0))
                r, recess = item["roughness"], item["recess"]
                roughness[mask] = recess + (r - recess) * weight
                reflectance[mask] = item["f0"] * (weight if item["f0"] >= 0.2 else 1)
                if r != recess:
                    overlays["recipe"][mask] = [92, 180, 255]
            summary[name] = {
                "pixels": num,
                "ids": list(map(int, indices)),
                "colour": colour(name),
                "metrics": [stats(im[mask]) for im in rgb],
            }
            if item and item["view"] == f"{root.name}/{i}":
                ys, xs = np.where(mask)
                mid = np.argmin((xs - xs.mean()) ** 2 + (ys - ys.mean()) ** 2)
                x, y = np.clip([xs[mid] - 155, ys[mid] - 100], 0, [pics[0].width - 310, pics[0].height - 200])
                box = (int(x), int(y), int(x + 310), int(y + 200))
                focus = Image.fromarray(np.where(mask[..., None], np.asarray(pics[2]), np.asarray(pics[2]) // 5))
                slug = name.replace("/", "_")
                focus.save(dest / (slug + ".png"))
                sheet(
                    [
                        [pic.crop(box) for pic in pics],
                        [
                            focus.crop(box),
                            display(data["albedo"]).crop(box),
                            image(guide[..., 2]).convert("RGB").crop(box),
                        ],
                    ],
                    titles,
                    dest / (slug + ".jpg"),
                    420,
                    ["Isolated surface", "Linear albedo shown in sRGB", "Reflection mask R"],
                )
        image(roughness).save(dest / "authored-roughness.png")
        image(reflectance).save(dest / "authored-f0.png")
        for key, values in overlays.items():
            layer = Image.fromarray(values)
            layer.save(dest / (key + ".png"))
            if key == "shader":
                Image.blend(pics[2], layer, 0.45).save(dest / "overlay.png")
        write(dest / "metrics.json", summary)
    sheet(rows, titles, out / (root.name + ".jpg"), 600)
    write(out / root.name / "coverage.json", dict(counts))
    return counts


def gallery(out, maps, table, root, after):
    views = {}
    for name in maps:
        capture = load(root / name / after / "run.json")
        for i in capture.get("indices", range(len(capture["shots"]))):
            path = out / name / str(i)
            labels = {",".join(map(str, v["colour"])): k for k, v in load(path / "metrics.json").items()}
            mask = base64.b64encode((path / "shader.png").read_bytes()).decode()
            views[f"{name}/{i}"] = {"labels": labels, "image": "data:image/png;base64," + mask}
    data = json.dumps({"views": views, "materials": table}).replace("<", r"\u003c")
    (out / "index.html").write_text((ART / "review.html").read_text().replace("REVIEW_DATA", data))


def catalog(inventory, counts, table, out):
    db = load(ART / "decisions.json")
    entries = {}
    for path in sorted(inventory.glob("*.json")):
        scene = load(path)
        for shader in scene["shaders"]:
            key = shader["path"]
            entry = entries.setdefault(key, {"pixels": counts[key], "uses": {}, "status": "pending"})
            entry["uses"][scene["map"]] = {
                "map_hash": scene["sha256"],
                "batches": len(shader["uses"]),
                "channels": {s: m["sha256"] for s, m in shader["maps"].items()},
            }
            if key in table:
                entry.update({"status": "review"} | table[key])
            elif key in db["materials"]:
                entry["status"] = (db["materials"][key] | db["manual"].get(key, {})).get("status", "pending")
    priority = sorted(
        entries, key=lambda k: (entries[k]["status"] != "pending", -counts[k], -len(entries[k]["uses"]), k)
    )
    write(
        out / "catalog.json",
        {
            "version": db["version"],
            "renderer": db["renderer"],
            "manual": db["manual"],
            "materials": {k: entries[k] for k in priority},
        },
    )


def regression(view, reference, current, table):
    """Flag even small differences for review. No automatic preference for a closer match."""
    a, b = reference / view, current / view
    shaders = [np.asarray(Image.open(path / "shader.png")) for path in (a, b)]
    frames = [np.asarray(Image.open(path / "after.png"), dtype=np.int16) for path in (a, b)]
    if frames[0].shape != frames[1].shape or not np.array_equal(*shaders):
        raise ValueError(f"geometry or material coverage changed at {view}")
    delta = np.abs(frames[1] - frames[0])
    changed = delta.max(axis=-1) > 0
    differences = []
    for key in table:
        mask = (shaders[0] == colour(key)).all(axis=-1)
        if (mask & changed).any():
            differences.append(
                {
                    "view": str(view),
                    "shader": key,
                    "pixels": int((mask & changed).sum()),
                    "mean_abs_rgb8": float(delta[mask].mean()),
                    "peak_rgb8": int(delta[mask].max()),
                }
            )
    return differences


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("maps", nargs="+")
    p.add_argument("--root", type=Path, default=Path("build/materials"))
    p.add_argument("--out", type=Path, default=Path("build/materials/review"))
    p.add_argument("--inventory", type=Path, default=Path("build/materials/inventory"))
    p.add_argument("--reference", type=Path, help="flag changed authored surfaces against a saved review")
    p.add_argument("--before", default="ref0")
    p.add_argument("--after", default="ref2")
    p.add_argument("--pick", type=int, nargs=3, metavar=("VIEW", "X", "Y"))
    args = p.parse_args()
    snapshot = load(args.root / args.maps[0] / args.after / "run.json").get("finishes")
    if args.reference and args.reference.resolve() == args.out.resolve():
        p.error("keep the reference in a separate directory")
    table = records() if snapshot is None else snapshot
    counts = Counter()
    for name in args.maps:
        c = review(args.root / name, args.out, args.before, args.after, table, args.pick)
        if c:
            counts.update(c)
    if counts:
        if args.reference:
            changes = []
            for name in args.maps:
                capture = load(args.root / name / args.after / "run.json")
                for i in capture.get("indices", range(len(capture["shots"]))):
                    view = Path(name) / str(i)
                    changes.extend(regression(view, args.reference, args.out, table))
            write(args.out / "changes.json", changes)
            print(f"{len(changes)} changed surface views for inspection")
        total = counts.total()
        authored = sum(counts[k] for k in table)
        validated = sum(counts[k] for k in table if table[k].get("status") == "validated")
        print(
            f"{len(counts.keys() & table.keys())} authored, {authored}/{total} ({authored / total:.2%}) pixels, "
            f"{validated / total:.2%} validated"
        )
        write(args.out / "coverage.json", dict(counts.most_common()))
        gallery(args.out, args.maps, table, args.root, args.after)
        if args.inventory.is_dir():
            catalog(args.inventory, counts, table, args.out)


if __name__ == "__main__":
    main()
