# GOAT H1 Standardized Asset Handoff Specification

Canonical contract between the **Study / Art Direction pipeline** (Astra) and the **Engine Integration pipeline** (`pt-beta2` / Mode 2 VisBuf + canonical 128-byte `PbrMaterial` SSBO + load-time `model_tessellate.c` / `scenery_*.c`).

## Division of Responsibilities

- **Study agent**: Owns artistic direction, material studies, geometry reconstruction, production optimization, LOD recommendations, and post-integration visual sign-off against approved studies.
- **Integration agent**: Owns engine integration, canonical `PbrMaterial` architecture, compute-safe shader & bake implementation, skinning, RT BLAS/TLAS, dynamic emitters, and runtime performance + matched gameplay verification.
- **Completion rule**: Materials, Geometry, Attachments/Transmission, Dynamic Emitters, and In-Game Verification are tracked as **independent gates**. A shader-only import is never marked complete if silhouette, transmission, or contact-shadow geometry is part of the approved study.
- **Retail-data-only rule**: No copyrighted retail Halo CE meshes or bitmaps are committed to the repository. All runtime geometry is built procedurally at map load from the user's retail `.map` data (or parametrically generated attachments bound to retail skeleton nodes), and all shaders/bakes operate over retail UVs + retail `raw_diffuse` / `inst_cc`.

---

## Handoff Bundle Layout (`build/handoff/<asset-slug>/`)

Each approved, gameplay-ready asset ships a compact `handoff.json` (or structured `README.md`) covering these 6 sections:

### 1. Identity & Integration Gates
- `asset`, `revision` (e.g. `pilot-r4`, `chief-r9`), and paths to approved reference renders.
- `retail_shader_tags`: exact Halo CE shader tag paths -> profile IDs, plus explicit exclusions (e.g. `gutted torso`).
- Explicit boolean gates: `materials`, `bake_textures`, `geometry_refinement`, `transmissive_attachments`, `dynamic_emitters`, `lod_tiers`.

### 2. Explicit UV Island Masks
- Non-overlapping UV island bounds (rects/polygons in exact texel coordinates, stating atlas `W×H` and V origin) verified against **both** the study mesh and the **retail Xbox mesh UVs**, plus priority order for any shared charts.

### 3. Material, Optical & Bake Specifications
- Per zone: how to combine with retail `raw_diffuse` and `inst_cc` (change-color), perceptual `roughness` range, dielectric `F0` or conductor `F0_rgb`, linear `emission` (with state/animation rules), and flags (`two_sided`, `foliage`, `alpha_tested`, `glass_dielectric`).
- **Foliage Thin-Sheet Transmission (`PBR_SURF_FOLIAGE_THIN`)**:
  - Applied to **leaf tissue only** (stems/trunks/branches stay opaque `PBR_SURF_OPAQUE`; alpha coverage remains independent; backlighting is strictly non-emissive).
  - Transmitted hue is derived from retail linear albedo with optional per-species overrides in `handoff.json`.
  - **Energy-conserving starting transmitted shares of the diffuse budget** (front diffuse reflection reduced correspondingly by `1 - T_share` at nominal thickness):
    - `grass`: **0.24** (24%)
    - `shrub`: **0.16** (16%)
    - `palm_frond`: **0.12** (12%)
    - `pine_needle`: **0.06** (6%)
  - Evaluated physically against direct sun, sky, ReSTIR DI, and shadowed leaves.
- **Human Skin Subsurface Scattering (SSS)**:
  - Uses explicit UV zone IDs to bake continuous skin coverage into Track 4 human surface maps — separating **face**, **ears**, and **hands**, while strictly **excluding** eyes, teeth, hair, gloves, cloth, visor, and armor, and preserving original retail faces.
  - **Starting physical parameters**:
    - `sss_blend`: **0.25**
    - `sss_diffusion_mm`: **`[1.0, 0.45, 0.25]`** mm (RGB diffusion distances)
    - `f0`: **0.028** (dielectric skin F0)
    - `roughness`: **0.48** (perceptual roughness)
  - Scatters **diffuse radiance only**, conserves combined specular energy, and rejects cross-object (`owner` mismatch) and depth/normal discontinuities.
  - Verified across Marine, Crewman, and Pilot in both direct sunlight and Pelican cabin lighting.
- **Bake specifications** (for load-time procedural GPU baking via Track 4 `surface_bake` bindless slots):
  - Target resolution (e.g. `512×512`, `1024×1024`, `2048×2048`) and physical detail scale (texels/cm or UV-to-world scale).
  - Exact channel packing (e.g. Albedo/ZoneID, Tangent Normal RG + Height/Cavity, ORM = Occlusion / Roughness / Metallic + skin coverage/SSS mask).
  - Mip filtering contract (including Toksvig normal-variance roughness broadening across mips so close-up detail stays crisp with zero distant shimmer).
  - Explicit split of **what gets baked at map load** (UV island masks, continuous skin masks, panel seams, rivets, macro bevels, etched circuit traces) vs **what remains procedural at shade time** (micro-weave, ultra-close grain, animated/view-dependent optics, Fresnel).
- All runtime procedural shade detail must remain 100% compute-safe (no `dFdx`/`dFdy`/`fwidth` or unguarded texture taps; Nyquist-filtered via ray-differential `dux`/`duy`).

### 4. Gameplay Geometry, Priorities, Rigging & LOD Requirements
- **Geometry priorities**: Classify every geometric feature as **`essential`**, **`desirable`**, or **`optional`** so performance tuning always preserves artistic intent first.
- **LOD transition requirements**: Explicitly identify which **silhouette**, **transmission**, and **contact-shadow** features must survive each LOD transition (`LOD0` hero close-up → `LOD1` mid → `LOD2` far/crowd).
- **Bone attachments & skinning**:
  - Exact Halo skeleton **bone/node name + local transform/profile** for rigid or transmissive attachments (e.g. `bip01 head` for Pilot curved smoked visor pane + rim).
  - Skin-weight preservation rules for subdivided regions (interpolating retail `(node0, node1, w0, w1)`).
  - Transmissive glass parameters: IOR, linear tint/absorption, roughness, rim/seal geometry.
- **Empirical perf budgeting**: Rather than arbitrary paper triangle caps, engine validation measures real RTX 4090 cost for single-hero and 45-actor crowd scenes (median/p95 GPU ms, skinning ms, BLAS refit ms, VRAM, and triangle deltas).

### 5. Node-Attached Dynamic Emitters
- For moving/interior emissive fixtures (e.g. Pelican cabin light strips, vehicle dashboards, glowing actors):
  - **Standardized emitter shapes**: `shape: "point" | "disk" | "rectangle" | "capsule"`.
  - **Separate orientation axes**: keep the emitter's **long axis** (`long_axis`) explicitly separate from its **emission normal** (`emission_normal`).
  - **Physical dimensions & power**:
    - Full dimensions in **world units (WU)**: `length` and `width` for `rectangle`, `length` and `radius` for `capsule`, `radius` for `point` / `disk`. (Engine converts full `length` → `strip_half_len` and `width` → `half_width` once at ingestion.)
    - **Total linear RGB power** (flux-normalized across emitter area so changing shape/size preserves total energy).
    - Node/bone name, local center position, hull-clearance offset, reach, and inner/outer cone cosines.
  - **Reference Pelican R6 layout**:
    - **10 troop-bay `rectangle` strips**: `0.142 × 0.084 WU` along local `X` / `Y`, centers `[0.617 + 0.4i, ±0.509, 1.315]` (`i = 0..4`), emission normal aiming down and inward `[0, -sign(y) * 0.2754, -0.9613]`.
    - **1 separate cockpit wash** (`disk`/spot inside canopy volume, kept distinct from bay rectangles).
  - **Sampling & ReSTIR contract**:
    - Use **true finite-area sampling** for the reference path: ReSTIR generates an emitter-local sample point (and reuses that exact sample point consistently for BRDF evaluation, PDF, and shadow visibility).
    - Representative-point GGX (Karis MRP) is retained strictly as an optional comparison mode (e.g., `HALO_PT_AREA_MRP=1`) to evaluate highlight stability under motion.

### 6. Verification & Visual Regression Checklist
- 2–3 exact `debug_camera_set` / demo moments (close-up, mid silhouette, crowd/motion).
- **Visual regression passes** (via `halo_replay` diagnostic views + live 4K captures):
  - Matched gameplay captures (stock vs materials-only vs materials+geometry)
  - Neutral clay / normal & face-normal isolation (`lt2_normal`, `lt2_face`)
  - Material isolation (`lt2_albedo`, `lt2_specular`, `lt2_material`)
  - Grazing light sweep (`PT_INSPECTION_POWER` / directional grazing angle)
  - Motion & crowd silhouette check + RTX 4090 performance telemetry.

---

## 7. Build-Time Handoff Compiler (`.h1h`) & Live Runtime Override (`HALO_HANDOFF_DIR`)

`tools/compile_handoff.py` validates every `handoff.json` against this specification and compiles it into either a deterministic little-endian binary manifest (`.h1h`) or a C11 static table header (`port/linux/vulkan/rt_handoff_builtin.inc`) consumed by `port/linux/vulkan/rt_handoff_manifest.{h,c}`.

### Compiler CLI

```sh
# Strict schema validation (CI / Astra pre-handoff gate; non-zero exit on error)
python3 tools/compile_handoff.py build/handoff/chief-r15/handoff.json --check

# Compile one or more handoff.json files into a deterministic .h1h binary manifest
python3 tools/compile_handoff.py build/handoff/chief-r15/handoff.json --out-bin chief-r15.h1h

# Inspect a compiled .h1h manifest (verifies magic, version, section bounds, and CRC-32)
python3 tools/compile_handoff.py --dump chief-r15.h1h

# Regenerate the compiled built-in table for approved Wave 17D / Chief R15 assets
python3 tools/compile_handoff.py --emit-builtin port/linux/vulkan/rt_handoff_builtin.inc
```

### Binary Format ABI (`.h1h`, Magic `"H1HM"`, Version `1`)

All records are little-endian fixed-size POD structs with explicit padding and compile-time `_Static_assert` ABI parity in `port/linux/vulkan/rt_handoff_manifest.h`:

| Section | C Struct | Size | Contents |
| --- | --- | --- | --- |
| Header | `rt_handoff_file_header` | 64 B | Magic `"H1HM"`, version (`1`), byte offsets/counts for all 5 tables, IEEE 802.3 CRC-32 over payload |
| Assets | `rt_handoff_asset_record` | 960 B | Identity (`asset_id`, folded `tag_path`, shader prefixes, `recipe_kind`, category, campaign/skinned/far flags, gates), `rt_handoff_bake_spec` (64 B), and 4 `rt_handoff_lod_tier` entries (4 × 96 B: triangle budgets, stock thresholds, PN caps, error/min-area, recipe params, retail UV SHA-256) |
| Materials | `rt_handoff_material_record` | 320 B | Folded `shader_tag`, `zone_name`, flags, linear `albedo_tint`, perceptual roughness & metalness ranges, `F0_rgb`, `grazing_rgb`, coat/sheen/IOR, foliage `transmission_share`, skin `sss_blend` + `sss_diffusion_mm`, linear `emission_rgb`, gutter UV center |
| Emitters | `rt_handoff_emitter_record` | 128 B | `bone_name`, shape (`point`/`disk`/`rectangle`/`capsule`), local `center`, unit `long_axis` & `emission_normal`, pre-halved `half_length`/`half_width`, `radius`, clearance, reach, cone cosines, linear RGB power |
| Attachments | `rt_handoff_attachment_record` | 192 B | `name`, `bone_name`, rigid/transmissive flags, per-tier triangle budgets, 4×3 bind-to-bone transform, IOR, roughness, linear tint |
| UV Rects | `rt_handoff_uv_rect_record` | 64 B | `zone_name`, priority, chart/study IDs, half-open texel bounds `[u_min, v_min, u_max, v_max)` |

### Live-Test Workflow (`HALO_HANDOFF_DIR`)

At host startup (or first material / mesh-refinement query), `rt_handoff_manifest` loads the compiled built-in table (`rt_handoff_builtin.inc`) and then scans `HALO_HANDOFF_DIR` (if set in the environment) for `*.h1h` files in lexicographical order:

```sh
mkdir -p /tmp/handoff_live
python3 tools/compile_handoff.py my_study/handoff.json --out-bin /tmp/handoff_live/01_override.h1h
HALO_HANDOFF_DIR=/tmp/handoff_live ./build/linux_x86_64/halo
```

- Any `.h1h` asset whose folded `tag_path` matches a built-in asset overrides it cleanly in place (updating `rt_mesh_refine.c` LOD budgets / `far_enabled` / tier parameters and `xgpu_vulkan_lt2_materials.c` canonical `PbrMaterial` overrides without recompiling C or GLSL).
- Assets with new `tag_path` entries are appended to the active registry automatically.
- Corrupt, truncated, wrong-version, or CRC-mismatched `.h1h` files are rejected with a warning log while keeping built-in defaults intact.
