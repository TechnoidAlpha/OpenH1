"""Compile reviewed PT finishes (Schema v2) to a compact shader-path overlay. No retail data required."""

import argparse
import json
import re
import tomllib
from pathlib import Path

import lt2_materials

ART = Path(__file__).with_name("pt_art")
OUT = ART.parents[1] / "port/linux/vulkan/xgpu_vulkan_pt_finishes.inc"

PATH_RE = re.compile(r"[a-z0-9_ ./+%-]+")

VALID_KINDS = ("senv", "soso")
VALID_CONFIDENCE = ("low", "medium", "high")
VALID_STATUS = ("review", "validated", "rejected", "pending")

ARCH_FACTIONS = {
    "forerunner": 0,
    "covenant": 1,
    "unsc": 2,
    "flood": 3,
}

ARCH_ARCHETYPES = {
    "metal_panel": 0,
    "polished_floor": 1,
    "trim_strip": 2,
    "concrete_stone": 3,
    "copper_alloy": 4,
    "grate_cutout": 5,
    "biomass_flesh": 6,
    "matte_struct": 7,
}

CHANNEL_ROLES = {
    "senv": {
        "base.rgb": {"albedo"},
        "base.a": {"specular", "detail_blend", "coverage", "unused"},
        "bump.rgb": {"normal", "specular", "unused"},
        "bump.a": {"specular", "coverage", "unused"},
        "detail.a": {"specular", "unused"},
        "illum.rgb": {"emission", "unused"},
    },
    "soso": {
        "base.rgb": {"albedo"},
        "base.a": {"coverage", "detail_mask", "unused"},
        "multi.r": {"specular", "unused"},
        "multi.g": {"emission", "unused"},
        "multi.b": {"change_color", "unused"},
        "multi.a": {"detail_mask", "unused"},
    },
}

# Bit flags mirrored in port/linux/vulkan/xgpu_vulkan_lt2_materials.c
PT_FINISH_F_CONDUCTOR = 1 << 0
PT_FINISH_F_HAS_CONDUCTOR = 1 << 1
PT_FINISH_F_ARCH_SET = 1 << 2
PT_FINISH_F_ARCH_BYPASS = 1 << 3
PT_FINISH_F_HAS_COAT = 1 << 4
PT_FINISH_F_HAS_GLOW = 1 << 5
PT_FINISH_F_KIND_SOSO = 1 << 6

PT_FINISH_CH_BUMP_RGB_SPEC = 1 << 0
PT_FINISH_CH_BUMP_RGB_NORMAL = 1 << 1
PT_FINISH_CH_IGNORE_BUMP_A_SPEC = 1 << 2
PT_FINISH_CH_IGNORE_BASE_A_SPEC = 1 << 3
PT_FINISH_CH_IGNORE_MULTI_R_SPEC = 1 << 4
PT_FINISH_CH_BUMP_A_SPEC = 1 << 5

FAMILY_FIELDS = {
    "roughness",
    "range",
    "f0",
    "conductor",
    "arch_faction",
    "arch_archetype",
    "coat",
    "channels",
    "glow_light",
    "delight_ao",
}

SHADER_FIELDS = {
    "family",
    "kind",
    "view",
    "why",
    "confidence",
    "status",
    "roughness",
    "recess",
    "f0",
    "conductor",
    "arch_faction",
    "arch_archetype",
    "coat",
    "channels",
    "glow_light",
    "delight_ao",
    "transmission",
}


def _is_number(val):
    return isinstance(val, (int, float)) and not isinstance(val, bool)


def _validate_arch_pair(faction, archetype, label):
    if faction is None and archetype is None:
        return (0, 0)
    if faction is None or archetype is None:
        raise ValueError(f"{label}: arch_faction and arch_archetype must be specified as a pair")
    if faction == "none" and archetype == "none":
        return (PT_FINISH_F_ARCH_BYPASS, 0)
    if faction == "none" or archetype == "none":
        raise ValueError(f"{label}: half-pair arch_faction={faction!r} arch_archetype={archetype!r} rejected")
    if faction not in ARCH_FACTIONS:
        raise ValueError(f"{label}: invalid arch_faction {faction!r}")
    if archetype not in ARCH_ARCHETYPES:
        raise ValueError(f"{label}: invalid arch_archetype {archetype!r}")
    prof = (ARCH_FACTIONS[faction] << 5) | ARCH_ARCHETYPES[archetype]
    return (PT_FINISH_F_ARCH_SET, prof)


def _validate_channels(channels, kind, label):
    if channels is None:
        return {}, 0
    if not isinstance(channels, dict):
        raise ValueError(f"{label}: channels must be an object")
    allowed = CHANNEL_ROLES[kind]
    ch_flags = 0
    for slot_ch, role in channels.items():
        if slot_ch not in allowed:
            raise ValueError(f"{label}: invalid channel {slot_ch!r} for kind {kind!r}")
        if role not in allowed[slot_ch]:
            raise ValueError(f"{label}: invalid role {role!r} for {kind} {slot_ch!r}")
    if kind == "senv":
        if channels.get("bump.rgb") == "specular":
            ch_flags |= PT_FINISH_CH_BUMP_RGB_SPEC
        elif channels.get("bump.rgb") == "normal":
            ch_flags |= PT_FINISH_CH_BUMP_RGB_NORMAL
        if channels.get("bump.a") in ("coverage", "unused"):
            ch_flags |= PT_FINISH_CH_IGNORE_BUMP_A_SPEC
        elif channels.get("bump.a") == "specular":
            ch_flags |= PT_FINISH_CH_BUMP_A_SPEC
        if channels.get("base.a") in ("coverage", "detail_blend", "unused"):
            ch_flags |= PT_FINISH_CH_IGNORE_BASE_A_SPEC
    else:
        if channels.get("multi.r") == "unused":
            ch_flags |= PT_FINISH_CH_IGNORE_MULTI_R_SPEC
    return dict(channels), ch_flags


def _validate_families(families, v2):
    for name, fam in families.items():
        if not isinstance(fam, dict):
            raise ValueError(f"family {name!r}: not an object")
        extra = fam.keys() - FAMILY_FIELDS
        if extra:
            raise ValueError(f"family {name!r}: unsupported fields {sorted(extra)}")
        if "range" not in fam or len(fam["range"]) != 2 or not all(_is_number(x) for x in fam["range"]):
            raise ValueError(f"family {name!r}: range must be [low, high]")
        low, high = fam["range"]
        if not (0.0 <= low <= high <= 1.0):
            raise ValueError(f"family {name!r}: invalid range {fam['range']}")
        if not _is_number(fam.get("roughness")) or not (low <= fam["roughness"] <= high):
            raise ValueError(f"family {name!r}: roughness out of range")
        if not _is_number(fam.get("f0")) or not (0.0 <= fam["f0"] <= 1.0):
            raise ValueError(f"family {name!r}: f0 out of [0, 1]")
        if "conductor" in fam and not isinstance(fam["conductor"], bool):
            raise ValueError(f"family {name!r}: conductor must be boolean")
        if v2 and "conductor" not in fam:
            raise ValueError(f"family {name!r}: v2 requires explicit boolean conductor")
        _validate_arch_pair(fam.get("arch_faction"), fam.get("arch_archetype"), f"family {name!r}")
        if "coat" in fam:
            if not _is_number(fam["coat"]) or not (0.0 <= fam["coat"] <= 1.0):
                raise ValueError(f"family {name!r}: coat out of [0, 1]")
        if "glow_light" in fam and fam["glow_light"] is not None:
            if not _is_number(fam["glow_light"]) or fam["glow_light"] < 0.0:
                raise ValueError(f"family {name!r}: glow_light must be >= 0")
        if fam.get("delight_ao") not in (None, 0, 0.0) or isinstance(fam.get("delight_ao"), bool):
            raise ValueError(f"family {name!r}: delight_ao is unsupported until a bake consumes it")


def _merge_entry(path, base, manual, family):
    # Family defaults -> shader overrides -> manual overrides
    merged = {}
    for k in ("roughness", "f0", "conductor", "arch_faction", "arch_archetype", "coat", "glow_light", "delight_ao"):
        if k in family:
            merged[k] = family[k]
    merged_channels = dict(family.get("channels") or {})

    for layer_name, layer in (("shader", base), ("manual", manual)):
        extra = layer.keys() - SHADER_FIELDS
        if extra:
            raise ValueError(f"{path}: unsupported {layer_name} fields {sorted(extra)}")
        # Check half-pair arch override on each layer before merging so a layer cannot
        # silently combine a new faction with an inherited archetype.
        if ("arch_faction" in layer) != ("arch_archetype" in layer):
            raise ValueError(f"{path}: {layer_name} must specify arch_faction and arch_archetype together")
        for k, v in layer.items():
            if k == "channels":
                if v is None:
                    merged_channels = {}
                elif isinstance(v, dict):
                    merged_channels.update(v)
                else:
                    raise ValueError(f"{path}: {layer_name} channels must be an object")
            else:
                merged[k] = v

    if merged_channels:
        merged["channels"] = merged_channels
    return merged


def inspect_decisions(db, families):
    """Validate all entries and return (active_rows, pending_paths, rejected_paths)."""
    version = db.get("version", 1)
    v2 = version >= 2
    _validate_families(families, v2)
    manual_map = db.get("manual", {})
    materials_map = db.get("materials", {})
    if manual_map.keys() - materials_map.keys():
        raise ValueError("manual override has no matching shader")

    active = {}
    pending = []
    rejected = []

    for path in sorted(materials_map):
        if not PATH_RE.fullmatch(path):
            raise ValueError(f"invalid shader path {path!r}")
        raw = materials_map[path]
        man = manual_map.get(path, {})
        fam_name = man.get("family", raw.get("family"))
        if fam_name not in families:
            raise ValueError(f"{path}: unknown family {fam_name!r}")
        family = families[fam_name]
        item = _merge_entry(path, raw, man, family)

        status = item.get("status", "review")
        if status not in VALID_STATUS:
            raise ValueError(f"invalid status for {path}")
        if item.get("confidence") not in VALID_CONFIDENCE or not item.get("view") or not item.get("why"):
            raise ValueError(f"incomplete evidence for {path}")

        kind = item.get("kind")
        if v2:
            if kind not in VALID_KINDS:
                raise ValueError(f"{path}: v2 requires kind in {VALID_KINDS}")
        else:
            if kind is None:
                kind = "senv"
            elif kind not in VALID_KINDS:
                raise ValueError(f"{path}: invalid kind {kind!r}")

        if status == "pending":
            pending.append(path)
            continue
        if status == "rejected":
            rejected.append(path)
            continue

        low, high = family["range"]
        r = item["roughness"]
        recess = item.get("recess", r)
        f0 = item["f0"]
        if not (_is_number(r) and _is_number(recess) and _is_number(f0)):
            raise ValueError(f"{path}: roughness/recess/f0 must be numeric")
        if not (0.0 <= low <= r <= recess <= high <= 1.0 and 0.0 <= f0 <= 1.0):
            raise ValueError(f"{path}: roughness={r} recess={recess} f0={f0} out of range [{low}, {high}]")

        conductor = item.get("conductor")
        if v2 and not isinstance(conductor, bool):
            raise ValueError(f"{path}: v2 requires explicit boolean conductor")
        if conductor is not None and not isinstance(conductor, bool):
            raise ValueError(f"{path}: conductor must be boolean")

        arch_flag, arch_prof = _validate_arch_pair(item.get("arch_faction"), item.get("arch_archetype"), path)
        channels, ch_flags = _validate_channels(item.get("channels"), kind, path)

        coat = item.get("coat", 0.0)
        if not _is_number(coat) or not (0.0 <= coat <= 1.0):
            raise ValueError(f"{path}: coat must be in [0, 1]")
        transmission = item.get("transmission", 0.0)
        if not _is_number(transmission) or not (0.0 <= transmission <= 1.0):
            raise ValueError(f"{path}: transmission must be in [0, 1]")
        if coat > 0.0 and transmission > 0.0:
            raise ValueError(f"{path}: coat conflicts with transmission in word 31")

        glow_light = item.get("glow_light")
        if glow_light is not None and (not _is_number(glow_light) or glow_light < 0.0):
            raise ValueError(f"{path}: glow_light must be >= 0")

        delight_ao = item.get("delight_ao")
        if delight_ao not in (None, 0, 0.0) or isinstance(delight_ao, bool):
            raise ValueError(f"{path}: delight_ao is unsupported until a bake consumes it")

        flags = arch_flag
        if conductor is not None:
            flags |= PT_FINISH_F_HAS_CONDUCTOR
            if conductor:
                flags |= PT_FINISH_F_CONDUCTOR
        if coat > 0.0:
            flags |= PT_FINISH_F_HAS_COAT
        if glow_light is not None:
            flags |= PT_FINISH_F_HAS_GLOW
        if kind == "soso":
            flags |= PT_FINISH_F_KIND_SOSO

        active[path] = item | {
            "kind": kind,
            "status": status,
            "roughness": round(r * 255) / 255,
            "recess": round(recess * 255) / 255,
            "f0": round(f0 * 65535) / 65535,
            "coat": round(coat * 255) / 255,
            "channels": channels,
            "finish_flags": flags,
            "arch_prof": arch_prof,
            "ch_flags": ch_flags,
            "glow_light": float(glow_light) if glow_light is not None else None,
        }

    return active, pending, rejected


def resolve(db, families):
    active, _, _ = inspect_decisions(db, families)
    yield from active.items()


def summarize(db, families):
    active, pending, rejected = inspect_decisions(db, families)
    validated = [p for p, item in active.items() if item["status"] == "validated"]
    review = [p for p, item in active.items() if item["status"] == "review"]
    return {
        "active": list(active),
        "validated": validated,
        "review": review,
        "pending": pending,
        "rejected": rejected,
    }


def records():
    db = json.loads((ART / "decisions.json").read_text())
    families = json.loads((ART / "families.json").read_text())
    return dict(resolve(db, families))


def compile_table(rows):
    result = [
        "/* Generated by tools/pt_finishes.py (Schema v2). Sorted for binary search. */",
        "/* { path, f0_u16, polished_u8, recess_u8, coat_u8, flags_u8, arch_prof_u8, ch_flags_u8, glow_light } */",
    ]
    for path, item in rows.items():
        f0 = round(item["f0"] * 65535)
        polished = round(item["roughness"] * 255)
        recess = round(item["recess"] * 255)
        coat = round(item.get("coat", 0.0) * 255)
        flags = item.get("finish_flags", 0)
        arch_prof = item.get("arch_prof", 0)
        ch_flags = item.get("ch_flags", 0)
        glow = item.get("glow_light")
        glow_c = f"{glow:.6g}f" if glow is not None else "-1.0f"
        escaped = path.replace("\\", "\\\\").replace('"', '\\"')
        result.append(
            f'\t{{ "{escaped}", {f0}u, {polished}u, {recess}u, {coat}u, {flags}u, {arch_prof}u, {ch_flags}u, {glow_c} }},'
        )
    return "\n".join(result) + "\n"


def trial_table(rows, settings, constant=False):
    """Mirror the case-folded, longest-literal-match rule in materials_match."""
    entries = {k.lower(): v for k, v in tomllib.loads(settings).items()}
    patterns = [k for k in entries if "*" in k]
    patterns.sort(key=lambda k: -len(k.replace("*", "")))
    for path, item in rows.items():
        match = next((k for k in patterns if re.fullmatch(".*".join(map(re.escape, k.split("*"))), path)), None)
        values = entries.get(path, entries.get(match, {})).copy()
        values.update(roughness=item["roughness"], reflectance=item["f0"])
        if item.get("coat", 0.0) > 0.0:
            values["body"] = item["coat"]
        if item.get("glow_light") is not None:
            values["glow_light"] = item["glow_light"]
        values.pop("pt_recess", None)
        if not constant and item["roughness"] != item["recess"] and "specular_tint" not in values:
            values["pt_recess"] = item["recess"]
        entries[path] = values
    lines = []
    for key, values in entries.items():
        lines.append(f"[{json.dumps(key)}]")
        lines.extend(f"{k} = {json.dumps(v)}" for k, v in values.items() if k != "reason")
    text = "\n".join(lines) + "\n"
    errors = lt2_materials.problems(text)
    if errors:
        raise ValueError(errors)
    return text


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--decisions", type=Path, default=ART / "decisions.json")
    parser.add_argument("--families", type=Path, default=ART / "families.json")
    output = parser.add_mutually_exclusive_group()
    output.add_argument("--check", action="store_true")
    output.add_argument("--report", action="store_true", help="print active/pending/rejected summary")
    output.add_argument("--toml", type=Path, help="replacement trial table for HALO_LT2_MATERIALS")
    parser.add_argument("--constant", action="store_true", help="omit per-pixel recipes in trial table")
    args = parser.parse_args()
    db = json.loads(args.decisions.read_text())
    families = json.loads(args.families.read_text())
    if args.report:
        rep = summarize(db, families)
        print(
            f"active={len(rep['active'])} (validated={len(rep['validated'])}, review={len(rep['review'])}) "
            f"pending={len(rep['pending'])} rejected={len(rep['rejected'])}"
        )
        if rep["pending"]:
            print("pending:", ", ".join(rep["pending"]))
        if rep["rejected"]:
            print("rejected:", ", ".join(rep["rejected"]))
    else:
        rows = dict(resolve(db, families))
        generated = compile_table(rows)
        if args.toml:
            args.toml.write_text(trial_table(rows, lt2_materials.TABLE.read_text(), args.constant))
        elif args.check:
            if OUT.read_text() != generated:
                raise SystemExit("stale PT finishes, run python tools/pt_finishes.py")
        else:
            OUT.write_text(generated)
