"""Content-addressed geometry and tag recipes for local, opt-in renderer studies."""

from collections import Counter
import hashlib
import json
import os
import re
from pathlib import Path
from tempfile import NamedTemporaryFile

import numpy as np

import pt_rocks as rocks
from . import catalog

ROOT = Path(__file__).parent
VERSION = 1
MATERIALS = ("rock", "cliff", "ice", "bark", "leaf")
# Per unique shape, not per placement. Far always reuses the game's current LOD.
BUDGETS = {"near": (3, 18000), "mid": (1, 1200)}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def file_hash(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def recipe_hash():
    # Editing a shader or the viewer must not invalidate map/geometry work.
    files = [ROOT / "bake.py", ROOT / "catalog.py", ROOT.parent / "pt_rocks.py",
             ROOT.parent / "mcc_texture_remap.py", ROOT.parent / "rock_study/mesh.py",
             ROOT.parent / "rock_study/contact.py"]
    return digest("".join(map(file_hash, files)).encode())


def atomic(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    f = NamedTemporaryFile(dir=path.parent, delete=False)
    temp = Path(f.name)
    try:
        with f:
            f.write(data)
        os.replace(temp, path)
    finally:
        temp.unlink(missing_ok=True)


def encode(obj):
    return json.dumps(obj, separators=(",", ":"), sort_keys=True, allow_nan=False).encode()+b"\n"


def lod(source, profile, budget):
    levels, cap = budget
    p, f, uv, _ = source
    while levels and len(f) * 4**levels > cap:
        levels -= 1
    if levels == 0:
        return None
    return rocks.refine(p, f, uv, profile, levels)


def append_mesh(blob, mesh):
    p, f, uv, n = mesh
    info = dict(offset=len(blob), vertices=len(p), triangles=len(f))
    blob.extend(np.column_stack((p, n, uv)).astype("<f4").tobytes())
    blob.extend(f.astype("<u4").tobytes())
    return info


def build(cache, stem, profile, source_sha):
    scenario = next(a for g, _, a in cache.instances if g == "scnr")
    models, walls = catalog.discover(cache, scenario)
    data = bytearray()
    geometry, instances = {}, []
    for model in models:
        if model["family"] != "rock":
            continue
        tag = model["tag"]
        geometry[tag] = {}
        model["shapes"] = []
        for info, source in rocks.shapes(cache, tag):
            records = {}
            n = info["permutation"]
            for name, budget in BUDGETS.items():
                mesh = lod(source, profile, budget)
                if mesh is not None:
                    records[name] = append_mesh(data, mesh)
                if name == "near":
                    geometry[tag][n] = (mesh or source)[:2]
            model["shapes"].append(dict(**info, lods=records, source_faces=len(source[1])))
        for placement in model["placements"]:
            placement["contacts"] = []
            instances.append(placement)
    if instances:
        rocks.bake_contacts(cache, scenario, instances, geometry)
    pack = dict(version=VERSION, map=stem, map_sha256=source_sha, recipe=recipe_hash(),
                profile=profile, profile_id=rocks.PROFILES.index(profile), models=models, walls=walls,
                inventory=catalog.inventory(cache), mesh_bytes=len(data), mesh_sha256=digest(data))
    return pack, data


def check(pack, blob):
    """Check binary ranges and semantic references before any mesh is drawn."""
    if pack["version"] != VERSION or len(blob) != pack["mesh_bytes"] or digest(blob) != pack["mesh_sha256"]:
        raise ValueError("bad version, length or mesh digest")
    if pack["profile_id"] != rocks.PROFILES.index(pack["profile"]):
        raise ValueError("profile mismatch")
    if pack["profile"] != catalog.PROFILES.get(pack["map"], "forest"):
        raise ValueError("wrong map environment")
    tags = {tag: (kind, path) for tag, kind, path in pack["inventory"]}
    offset = 0
    for model in pack["models"]:
        if tags[model["tag"]] != ("mode", model["path"]):
            raise ValueError("bad model tag")
        if catalog.model_family(model["path"]) != model["family"]:
            raise ValueError("wrong model family")
        perms = {s["permutation"] for s in model.get("shapes", [])}
        if bool(perms) != (model["family"] == "rock"):
            raise ValueError("wrong geometry treatment")
        for part in model["parts"]:
            if part["material"] != catalog.material(model["family"], part["path"]):
                raise ValueError("wrong model material")
        for item in model["placements"]:
            if (item["model"] != model["tag"] or len(item["position"]) != 3 or len(item["angles"]) != 3
                    or not np.isfinite(item["position"]+item["angles"]).all()):
                raise ValueError("wrong model at placement")
            for c in item.get("contacts", []):
                if (c["permutation"] not in perms or len(c["center"]) != 2 or len(c["plane"]) != 3
                        or len(c["radii"]) != 48 or min(c["radii"]) <= 0
                        or not np.isfinite(c["center"]+c["plane"]+c["radii"]).all()):
                    raise ValueError("bad rock contact")
        for shape in model.get("shapes", []):
            if set(shape["lods"]) - BUDGETS.keys():
                raise ValueError("unknown LOD")
            for name in BUDGETS:
                if name not in shape["lods"]:
                    continue
                rec = shape["lods"][name]
                count, triangles = rec["vertices"], rec["triangles"]
                if offset != rec["offset"] or count <= 0 or not 0 < triangles <= BUDGETS[name][1]:
                    raise ValueError("bad mesh range or budget")
                v = np.frombuffer(blob, "<f4", count*8, offset).reshape(-1, 8)
                offset += count * 32
                idx = np.frombuffer(blob, "<u4", triangles*3, offset)
                offset += triangles * 12
                if (idx.max() >= count or not np.isfinite(v).all()
                        or not np.allclose(np.linalg.norm(v[:, 3:6], axis=1), 1, atol=1e-4)):
                    raise ValueError("invalid rock geometry")
    if offset != len(blob):
        raise ValueError("unclaimed geometry")
    for row in pack["walls"] + [p for m in pack["models"] for p in m["parts"]]:
        if (row["material"] not in MATERIALS or tags[row["shader"]] != (row["kind"], row["path"])
                or tags[row["bitmap"]][0] != "bitm"):
            raise ValueError("bad shader binding")
    for wall in pack["walls"]:
        if (wall["path"] not in catalog.WALLS or wall["material"] != catalog.material("cliff", wall["path"])
                or not wall["batches"] or any(b["bsp"] < 0 or b["first"] < 0 or b["triangles"] <= 0
                                              for b in wall["batches"])):
            raise ValueError("invalid wall batch")


def read(folder):
    pack = json.loads((folder/"manifest.json").read_text())
    if not re.fullmatch("[a-f0-9]{64}", pack["mesh_sha256"]):
        raise ValueError("invalid mesh digest")
    blob = (folder/(pack["mesh_sha256"]+".bin")).read_bytes()
    check(pack, blob)
    return pack, blob


def run(path, out, verify=False):
    stem = path.stem.lower()
    folder = out/stem
    sha = file_hash(path)
    if (folder/"manifest.json").exists():
        try:
            pack, _ = read(folder)
            if pack["map_sha256"] == sha and pack["recipe"] == recipe_hash() and pack["map"] == stem:
                return pack, "cached"
        except (ValueError, OSError, KeyError, TypeError, IndexError):
            if verify:
                raise
    if verify:
        raise ValueError(f"Missing or stale sidecar for {path.name}")
    pack, blob = build(rocks.XboxMap(path), stem, catalog.PROFILES.get(stem, "forest"), sha)
    check(pack, blob)
    atomic(folder/(pack["mesh_sha256"]+".bin"), blob)
    atomic(folder/"manifest.json", encode(pack))
    return pack, "built"


def summary(pack):
    counts = Counter()
    for model in pack["models"]:
        counts[model["family"]] += len(model["placements"])
    return dict(map=pack["map"], placements=dict(counts), mesh_bytes=pack["mesh_bytes"],
                wall_triangles=sum(b["triangles"] for w in pack["walls"] for b in w["batches"]))
