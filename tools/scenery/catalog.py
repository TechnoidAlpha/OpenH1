"""Resolve the scenery recipes against actual map tags and BSP material ranges."""

from collections import defaultdict

import pt_rocks as rocks

# Xbox paths encountered in the terrain inventory. A substring match would
# also affect ladders, metalwork, and the icefall effect.
CLIFFS = {
    "a30": ("cliff rock", "cliff rock fallen", "cliff rock tiled"),
    "a50": ("a50 cliff_inner", "a50 cliff_innerb", "a50 cliff_outer"),
    "b30": ("cliffs",),
    "b40": ("b40_cliff_wall", "b40_cliff_snow", "b40_cliff_cmap", "b40_cliff_cmapb",
            "b40_cliff_ice", "b40_cliff_iceb"),
    "d20": ("a50 cliffs_innerb", "a50 cliffs_innerc"),
    "test/beavercreek": ("beavercreek cliffs",),
    "test/bloodgulch": ("cap_cliff01b",),
    "test/sidewinder": ("sidewinder cliff",),
}
WALLS = {f"levels/{level}/shaders/{leaf}" for level, names in CLIFFS.items() for leaf in names}
PROFILES = {**rocks.ENVIRONMENTS, "beavercreek": "forest", "ratrace": "desert"}


def key(name):
    return name.lower().replace("\\", "/")


def model_family(name):
    name = key(name)
    if name.startswith("scenery/rocks/"):
        return "rock"
    if name.startswith("scenery/trees/"):
        return "tree"
    if name.startswith("scenery/plants/"):
        return "bush"
    leaf = name.split("/")[-1]
    if "/scenery/" in name and (leaf.startswith(("b40_snowbush", "c40_snowbush")) or
                              leaf in ("c10_plantclump", "c10_bigplant", "c10_smallplant")):
        return "bush"
    return None


def material(family, shader):
    leaf = key(shader).split("/")[-1]
    if family == "cliff":
        return "ice" if "cliff_ice" in leaf or leaf == "sidewinder cliff" else "cliff"
    if family == "rock":
        return "rock"
    if "trunk" in leaf or "stump" in leaf or leaf.endswith("bark"):
        return "bark"
    return "leaf"


def inventory(cache):
    """Count map-local tag resources, including unplaced models and non-scenery shaders."""
    return [(i, group, key(name)) for i, (group, name, _) in enumerate(cache.instances)
            if group in ("mode", "bitm") or group in SHADERS]


SHADERS = {"senv", "soso", "sotr", "schi", "scex", "swat", "sgla", "smet", "spla", "shdr"}


def binding(cache, shader, family):
    kind, name, root = cache.instances[shader]
    if kind != ("senv" if family == "cliff" else "soso"):
        raise ValueError(f"Unrecognized {kind} on {name}")
    flags, = cache.at(root, "H", 0x28)
    bitmap = cache.reference(root, 0x88 if kind == "senv" else 0xA4)
    return dict(shader=shader, path=key(name), kind=kind, bitmap=bitmap,
                material=material(family, name), flags=flags)


def model_record(cache, tag, family):
    _, name, address = cache.instances[tag]
    shaders = cache.block(address, 0xDC, 32)
    geometry = cache.block(address, 0xD0, 48)
    parts = []
    for g, block in enumerate(geometry):
        for j, part in enumerate(cache.block(block, 0x24, 0x68)):
            index, = cache.at(part, "h", 4)
            if not 0 <= index < len(shaders):
                raise ValueError(f"invalid shader index {index} on {name}")
            shader = cache.reference(shaders[index], 0)
            if shader is None:
                raise ValueError(f"missing shader on {name}")
            parts.append(dict(geometry=g, part=j, **binding(cache, shader, family)))
    regions = []
    for region in cache.block(address, 0xC4, 76):
        regions.append([cache.at(perm, "5h", 0x40) for perm in cache.block(region, 0x40, 88)])
    return dict(tag=tag, path=key(name), family=family, regions=regions, parts=parts,
                nodes=len(cache.block(address, 0xB8, 156)))


def discover(cache, scenario):
    groups = defaultdict(list)
    for item in rocks.scenery_placements(cache, scenario):
        tag = item["model"]
        if model_family(cache.instances[tag][1]):
            groups[tag].append(item)
    models = []
    for tag, uses in sorted(groups.items()):
        model = model_record(cache, tag, model_family(cache.instances[tag][1]))
        model["placements"] = uses
        models.append(model)
    walls = {}
    for bsp, tag, first, vertices, faces in rocks.bsp_batches(cache, scenario, lambda s: key(s) in WALLS):
        if tag not in walls:
            walls[tag] = dict(family="cliff", batches=[], **binding(cache, tag, "cliff"))
        walls[tag]["batches"].append(dict(bsp=bsp, first=first, triangles=len(faces)))
    return models, list(walls.values())
