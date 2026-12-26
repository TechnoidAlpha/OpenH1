#!/usr/bin/env python3
"""Automated PBR audit gate: retail inventory cross-check + BSDF white-furnace energy test.

Usage:
    python3 tools/pt_pbr_audit.py --all
    python3 tools/pt_pbr_audit.py --inventory --decisions inbox/from-astra/002-batch1.json
    python3 tools/pt_pbr_audit.py --furnace
"""

import argparse
import json
import math
import sys
from collections import defaultdict
from pathlib import Path

import pt_finishes

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_INVENTORY_DIR = ROOT / "build/materials/inventory"

BIOME_GROUPS = {
    "UNSC (a10/d40)": ("a10", "d40"),
    "Outdoor Forerunner (a30/b30)": ("a30", "b30"),
    "Covenant (a50/d20)": ("a50", "d20"),
    "Snow & Control Room (b40/c40)": ("b40", "c40"),
    "Flood & Library (c10/c20)": ("c10", "c20"),
    "Multiplayer": (
        "beavercreek",
        "bloodgulch",
        "boardingaction",
        "carousel",
        "chillout",
        "damnation",
        "hangemhigh",
        "longest",
        "prisoner",
        "putput",
        "ratrace",
        "sidewinder",
        "wizard",
    ),
    "UI": ("ui",),
}


# ---------- Part 1: Retail Inventory Cross-Check Gate ----------


def load_inventory(inv_dir: Path):
    """Load build/materials/inventory/*.json into shader metadata and per-map sets."""
    shaders = {}
    map_shaders = {}
    for path in sorted(inv_dir.glob("*.json")):
        data = json.loads(path.read_text())
        map_name = data.get("map", path.stem)
        seen = set()
        for row in data.get("shaders", []):
            key = row["path"].lower().replace("\\", "/")
            seen.add(key)
            if key not in shaders:
                shaders[key] = {
                    "kind": row["kind"],
                    "flags": row.get("flags", 0),
                    "power": float(row.get("power", 0.0)),
                    "maps": row.get("maps", {}),
                    "reflection": row.get("reflection", [0.0, 0.0]),
                    "maps_present": [map_name],
                }
            else:
                if map_name not in shaders[key]["maps_present"]:
                    shaders[key]["maps_present"].append(map_name)
                # Keep maximum power / union flags if any map sets them
                shaders[key]["power"] = max(shaders[key]["power"], float(row.get("power", 0.0)))
                shaders[key]["flags"] |= row.get("flags", 0)
        map_shaders[map_name] = seen
    return shaders, map_shaders


def audit_inventory(db, families, inv_dir: Path, allow_unknown: bool = False):
    active, pending, rejected = pt_finishes.inspect_decisions(db, families)
    inv_shaders, map_shaders = load_inventory(inv_dir)

    errors = []
    warnings = []
    notes = []

    base_hash_conductors = defaultdict(list)

    for path, item in active.items():
        inv = inv_shaders.get(path)
        if inv is None:
            msg = f"{path}: not found in retail inventory ({inv_dir})"
            if allow_unknown:
                warnings.append(msg)
            else:
                errors.append(msg)
            continue

        if item["kind"] != inv["kind"]:
            errors.append(f"{path}: kind={item['kind']!r} disagrees with retail inventory kind={inv['kind']!r}")

        # Alpha-tested senv with a bump map must explicitly declare bump.a role so cutout alpha
        # is never accidentally treated as a specular mask.
        is_alpha_tested_senv = inv["kind"] == "senv" and (inv["flags"] & 1) != 0
        has_bump = "bump" in inv["maps"]
        channels = item.get("channels") or {}
        if is_alpha_tested_senv and has_bump and "bump.a" not in channels:
            errors.append(
                f"{path}: alpha-tested senv with bump map must explicitly declare channels['bump.a'] "
                "(e.g. 'coverage' or 'specular')"
            )

        # Radiosity lamps (power > 0) should not be forced into arch_pbr classification.
        if inv["power"] > 0.0 and (item["finish_flags"] & pt_finishes.PT_FINISH_F_ARCH_SET) != 0:
            errors.append(
                f"{path}: radiosity emitter (power={inv['power']:.2f}) must use arch_faction='none'/arch_archetype='none'"
            )

        # Track shared base bitmap SHA-256 consistency across shaders of the same kind.
        base_map = inv["maps"].get("base")
        if base_map and base_map.get("sha256"):
            is_cond = (item["finish_flags"] & pt_finishes.PT_FINISH_F_CONDUCTOR) != 0
            base_hash_conductors[(inv["kind"], base_map["sha256"])].append((path, is_cond, item["family"]))

        if item["f0"] >= 0.2 and (item["finish_flags"] & pt_finishes.PT_FINISH_F_CONDUCTOR) == 0:
            notes.append(f"{path}: intentional high-F0 dielectric (f0={item['f0']:.3f}, conductor=false)")

    for (kind, sha), entries in sorted(base_hash_conductors.items()):
        cond_vals = {c for _, c, _ in entries}
        if len(cond_vals) > 1:
            desc = ", ".join(f"{p} (conductor={c}, {fam})" for p, c, fam in entries)
            warnings.append(f"shared {kind} base bitmap {sha[:10]} has mixed conductor flags: {desc}")

    # Compute coverage stats
    total_inv = len(inv_shaders)
    senv_total = sum(1 for s in inv_shaders.values() if s["kind"] == "senv")
    soso_total = sum(1 for s in inv_shaders.values() if s["kind"] == "soso")
    active_in_inv = {p for p in active if p in inv_shaders}
    senv_cov = sum(1 for p in active_in_inv if inv_shaders[p]["kind"] == "senv")
    soso_cov = sum(1 for p in active_in_inv if inv_shaders[p]["kind"] == "soso")

    biome_cov = {}
    for label, maps in BIOME_GROUPS.items():
        union = set()
        for m in maps:
            union |= map_shaders.get(m, set())
        done = len(union & active_in_inv)
        biome_cov[label] = (done, len(union))

    return {
        "errors": errors,
        "warnings": warnings,
        "notes": notes,
        "active": len(active),
        "pending": len(pending),
        "rejected": len(rejected),
        "total_inv": total_inv,
        "covered_inv": len(active_in_inv),
        "senv": (senv_cov, senv_total),
        "soso": (soso_cov, soso_total),
        "biomes": biome_cov,
    }


# ---------- Part 2: Exact GLSL BSDF White-Furnace Energy Conservation Test ----------


def clamp(x, lo, hi):
    return lo if x < lo else (hi if x > hi else x)


def mix(a, b, t):
    return a + (b - a) * t


def smoothstep(e0, e1, x):
    t = clamp((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def pt_smith(cosine, alpha2):
    return math.sqrt(alpha2 + (1.0 - alpha2) * cosine * cosine)


def pt_kulla_conty_factor(f0, roughness, nv):
    if roughness <= 0.02:
        return 1.0
    r = clamp(roughness, 0.0, 1.0)
    a = r * r
    mu = clamp(nv, 0.0, 1.0)
    p0 = 2.248497 + r * (-4.996708 + r * 2.917124)
    p1 = -5.522774 + r * (17.312447 + r * -10.806283)
    p2 = 2.268332 + r * (-8.699818 + r * 5.961491)
    e_ss = clamp(1.0 - a * (p0 + mu * (p1 + mu * p2)), 0.28, 1.0)
    return min(1.0 + f0 * (1.0 / e_ss - 1.0), 2.8)


def pt_eon_roughness(r):
    return clamp(r * r * 0.55, 0.0, 0.65)


def pt_eon_e_fon(mu, r):
    c1 = 0.5 - 2.0 / (3.0 * math.pi)
    c2 = 2.0 / 3.0 - 28.0 / (15.0 * math.pi)
    g = 0.0571085289 * mu + 0.491881867 * mu * mu - 0.332181442 * mu * mu * mu + 0.0714429953 * mu**4
    return (1.0 + r * (c1 + c2 * g)) / (1.0 + c1 * r)


def pt_eon_factor(nv, nl, v_dot_l, r):
    if r <= 1.0e-5:
        return 1.0
    c1 = 0.5 - 2.0 / (3.0 * math.pi)
    s = v_dot_l - nv * nl
    t = 1.0 if s <= 0.0 else max(nv, nl)
    af = 1.0 / (1.0 + c1 * r)
    single = af * (1.0 + r * s / max(t, 1.0e-5))
    # Approximate rho = 1.0 white furnace
    rho_ms = 0.38
    e_o = pt_eon_e_fon(nv, r)
    e_i = pt_eon_e_fon(nl, r)
    avg_e = af * (1.0 + (2.0 / 3.0 - 28.0 / (15.0 * math.pi)) * r)
    multi = rho_ms * max(1.0e-7, 1.0 - e_o) * max(1.0e-7, 1.0 - e_i) / max(1.0e-5, 1.0 - avg_e)
    return max(single + multi, 0.0)


def pbr_fold_coat(coat, albedo, f0, rough, f90):
    c = clamp(coat, 0.0, 1.0)
    if c > 0.001:
        coat_a = clamp(0.049 + 0.12 * (rough - 0.32), 0.024, 0.093)
        coat_r = math.sqrt(coat_a)
        albedo *= mix(1.0, 0.91, c)
        f0 = mix(f0, f0 * 0.92 + 0.04, c)
        rough = mix(rough, min(rough, coat_r + 0.055), c * 0.62)
        f90 = mix(f90, 0.94, c)
    return albedo, f0, rough, f90


def pt_visible_normal(vx, vy, vz, alpha, u1, u2):
    """Exact Heitz GGX VNDF sampler matching lt2_pt_wf_brdf.glsl::pt_visible_normal (N = +Z)."""
    vhx, vhy, vhz = alpha * vx, alpha * vy, vz
    vlen = math.sqrt(vhx * vhx + vhy * vhy + vhz * vhz)
    vhx, vhy, vhz = vhx / vlen, vhy / vlen, vhz / vlen
    lensq = vhx * vhx + vhy * vhy
    if lensq > 0.0:
        inv = 1.0 / math.sqrt(lensq)
        t1x, t1y, t1z = -vhy * inv, vhx * inv, 0.0
    else:
        t1x, t1y, t1z = 1.0, 0.0, 0.0
    t2x = vhy * t1z - vhz * t1y
    t2y = vhz * t1x - vhx * t1z
    t2z = vhx * t1y - vhy * t1x
    r = math.sqrt(u1)
    phi = 2.0 * math.pi * u2
    a = r * math.cos(phi)
    c = mix(math.sqrt(max(1.0 - a * a, 0.0)), r * math.sin(phi), 0.5 * (1.0 + vhz))
    s_rem = math.sqrt(max(1.0 - a * a - c * c, 0.0))
    nhx = a * t1x + c * t2x + s_rem * vhx
    nhy = a * t1y + c * t2y + s_rem * vhy
    nhz = max(a * t1z + c * t2z + s_rem * vhz, 0.0)
    nex, ney, nez = alpha * nhx, alpha * nhy, nhz
    nlen = math.sqrt(nex * nex + ney * ney + nez * nez)
    return nex / nlen, ney / nlen, nez / nlen


def integrate_furnace(albedo, f0, f90, roughness, nv, n_grid=24):
    """Exact white-furnace directional albedo using Heitz VNDF (specular) + stratified cosine (diffuse)."""
    sin_v = math.sqrt(max(1.0 - nv * nv, 0.0))
    vx, vy, vz = sin_v, 0.0, nv
    alpha = max(roughness * roughness, 0.001)
    alpha2 = alpha * alpha
    sv = pt_smith(nv, alpha2)
    f_ms = pt_kulla_conty_factor(f0, roughness, nv)
    f90_eff = mix(f90, f0, roughness * roughness * 0.65)
    diff_floor = mix(0.18, 0.02, smoothstep(0.75, 0.92, f0) * smoothstep(0.14, 0.06, roughness))
    r_eon = pt_eon_roughness(roughness)

    spec_sum = 0.0
    diff_sum = 0.0
    total_n = n_grid * n_grid
    for i in range(n_grid):
        u1 = (i + 0.5) / n_grid
        for j in range(n_grid):
            u2 = (j + 0.5) / n_grid
            # 1. Specular VNDF importance sample (mirrors lt2_pt.comp / ser_bounce / bounce_raygen)
            hx, hy, hz = pt_visible_normal(vx, vy, vz, alpha, u1, u2)
            vh = clamp(vx * hx + vy * hy + vz * hz, 0.0, 1.0)
            lx = 2.0 * vh * hx - vx
            ly = 2.0 * vh * hy - vy
            lz = 2.0 * vh * hz - vz
            if lz > 0.0:
                sl = pt_smith(lz, alpha2)
                ratio = lz * (nv + sv) / max(lz * sv + nv * sl, 1.0e-9)
                omvh5 = (1.0 - vh) ** 5
                fs = f0 + (f90 - f0) * omvh5
                spec_sum += (fs * f_ms) * ratio

            # 2. Diffuse cosine-weighted hemisphere sample (mirrors di_brdf_eval_static / pt_diffuse_share)
            r_cos = math.sqrt(u1)
            phi = 2.0 * math.pi * u2
            dlx = r_cos * math.cos(phi)
            dly = r_cos * math.sin(phi)
            dlz = math.sqrt(max(1.0 - u1, 0.0))
            if dlz > 0.0 and albedo > 0.0:
                v_dot_l = vx * dlx + vz * dlz
                dhx, dhy, dhz = vx + dlx, dly, vz + dlz
                dlen = math.sqrt(dhx * dhx + dhy * dhy + dhz * dhz)
                dvh = clamp((vx * dhx + vz * dhz) / max(dlen, 1.0e-8), 0.0, 1.0)
                fd = f0 + (f90_eff - f0) * ((1.0 - dvh) ** 5)
                eon = pt_eon_factor(nv, dlz, v_dot_l, r_eon)
                diff_sum += albedo * clamp(1.0 - fd, diff_floor, 1.0) * eon

    return diff_sum / total_n, spec_sum / total_n


def run_furnace_audit():
    failures = []
    rows = []

    # 1. Pure conductor (albedo=0, f0=0.95, f90=1.0): exact height-correlated Smith GGX E_ss
    #    locks white-furnace directional albedo tightly around [0.90, 1.06] across r=0.05..0.95.
    for r in (0.05, 0.15, 0.40, 0.70, 0.95):
        for nv in (0.25, 0.65, 0.95):
            _, s = integrate_furnace(0.0, 0.95, 1.0, r, nv)
            rows.append(("conductor_0.95", r, nv, 0.0, s, s))
            if not (0.90 <= s <= 1.06):
                failures.append(f"conductor_0.95 r={r} nv={nv}: spec_furnace={s:.3f} outside [0.90, 1.06]")

    # 2. Pure white dielectric (albedo=1.0, f0=0.04, f90=1.0): verify energy stays bounded
    for r in (0.15, 0.45, 0.85):
        for nv in (0.25, 0.65, 0.95):
            d, s = integrate_furnace(1.0, 0.04, 1.0, r, nv)
            tot = d + s
            rows.append(("dielectric_white", r, nv, d, s, tot))
            if not (0.85 <= tot <= 1.25):
                failures.append(f"dielectric_white r={r} nv={nv}: total={tot:.3f} (d={d:.3f}, s={s:.3f}) out of bounds")

    # 3. Clearcoat fold sanity & monotonicity (violet_enamel style)
    a0, f0_0, r0, f90_0 = 0.50, 0.05, 0.45, 0.60
    a1, f0_1, r1, f90_1 = pbr_fold_coat(0.35, a0, f0_0, r0, f90_0)
    if not (0.0 < a1 < a0 and f0_0 < f0_1 < 1.0 and 0.0 < r1 < r0 and f90_0 < f90_1 <= 1.0):
        failures.append(f"pbr_fold_coat monotonicity failed: {(a1, f0_1, r1, f90_1)}")
    d_c, s_c = integrate_furnace(a1, f0_1, f90_1, r1, 0.70)
    rows.append(("coated_enamel", r1, 0.70, d_c, s_c, d_c + s_c))
    if not (0.35 <= d_c + s_c <= 1.05):
        failures.append(f"coated_enamel total={d_c + s_c:.3f} out of bounds")

    return failures, rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--all", action="store_true", help="run both inventory and furnace gates")
    parser.add_argument("--inventory", action="store_true", help="cross-check decisions against retail inventory")
    parser.add_argument("--furnace", action="store_true", help="run BSDF white-furnace energy conservation gate")
    parser.add_argument("--decisions", type=Path, default=pt_finishes.ART / "decisions.json")
    parser.add_argument("--families", type=Path, default=pt_finishes.ART / "families.json")
    parser.add_argument("--inventory-dir", type=Path, default=DEFAULT_INVENTORY_DIR)
    parser.add_argument("--allow-unknown", action="store_true")
    args = parser.parse_args()

    run_inv = args.inventory or args.all or not args.furnace
    run_fur = args.furnace or args.all

    rc = 0
    if run_inv:
        db = json.loads(args.decisions.read_text())
        families = json.loads(args.families.read_text())
        if not args.inventory_dir.is_dir():
            print(f"ERROR: inventory directory not found: {args.inventory_dir}", file=sys.stderr)
            return 1
        res = audit_inventory(db, families, args.inventory_dir, allow_unknown=args.allow_unknown)
        pct = (100.0 * res["covered_inv"] / res["total_inv"]) if res["total_inv"] else 0.0
        print(
            f"Inventory coverage: {res['covered_inv']}/{res['total_inv']} ({pct:.1f}%) "
            f"[senv {res['senv'][0]}/{res['senv'][1]}, soso {res['soso'][0]}/{res['soso'][1]}] "
            f"| pending={res['pending']} rejected={res['rejected']}"
        )
        for label, (done, tot) in res["biomes"].items():
            bpct = (100.0 * done / tot) if tot else 0.0
            print(f"  {label:32s} {done:3d}/{tot:<3d} ({bpct:5.1f}%)")
        for note in res["notes"]:
            print(f"  NOTE: {note}")
        for warn in res["warnings"]:
            print(f"  WARN: {warn}")
        for err in res["errors"]:
            print(f"  ERROR: {err}", file=sys.stderr)
        if res["errors"]:
            rc = 1

    if run_fur:
        failures, rows = run_furnace_audit()
        print(f"BSDF white-furnace audit: {len(rows)} probe points, {len(failures)} failures")
        for name, r, nv, d, s, tot in rows:
            print(f"  {name:18s} r={r:.2f} nv={nv:.2f}  diff={d:.3f}  spec={s:.3f}  total={tot:.3f}")
        for fail in failures:
            print(f"  FAIL: {fail}", file=sys.stderr)
        if failures:
            rc = 1

    return rc


if __name__ == "__main__":
    sys.exit(main())
