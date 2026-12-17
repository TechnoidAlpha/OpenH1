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
- **Bake specifications** (for load-time procedural GPU baking via Track 4 `surface_bake` bindless slots):
  - Target resolution (e.g. `512×512`, `1024×1024`, `2048×2048`) and physical detail scale (texels/cm or UV-to-world scale).
  - Exact channel packing (e.g. Albedo/ZoneID, Tangent Normal RG + Height/Cavity, ORM = Occlusion / Roughness / Metallic).
  - Mip filtering contract (including Toksvig normal-variance roughness broadening across mips so close-up detail stays crisp with zero distant shimmer).
  - Explicit split of **what gets baked at map load** (UV island masks, panel seams, rivets, macro bevels, etched circuit traces) vs **what remains procedural at shade time** (micro-weave, ultra-close grain, animated/view-dependent optics, Fresnel).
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
- For moving/interior emissive fixtures (e.g. Pelican cabin light strips, vehicle dashboards, glowing actors): bone/node name, local position, illumination axis, strip/disk dimensions, hull-clearance offset, linear RGB power, reach, and inner/outer cone cosines so they register directly in `lt_lights.c` for ReGIR / ReSTIR DI sampling.

### 6. Verification & Visual Regression Checklist
- 2–3 exact `debug_camera_set` / demo moments (close-up, mid silhouette, crowd/motion).
- **Visual regression passes** (via `halo_replay` diagnostic views + live 4K captures):
  - Matched gameplay captures (stock vs materials-only vs materials+geometry)
  - Neutral clay / normal & face-normal isolation (`lt2_normal`, `lt2_face`)
  - Material isolation (`lt2_albedo`, `lt2_specular`, `lt2_material`)
  - Grazing light sweep (`PT_INSPECTION_POWER` / directional grazing angle)
  - Motion & crowd silhouette check + RTX 4090 performance telemetry.
