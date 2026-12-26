# Static rock studies

Run the offline baker from the repository root with Python and NumPy. It reads locally installed, compressed Xbox maps. It does not modify the maps, collision, or game settings. The shared Xbox reader lives in `mcc_texture_remap.py`. No MCC data is needed.

```sh
python tools/pt_rocks.py assets/maps/bloodgulch.map assets/maps/sidewinder.map
python tools/pt_rocks.py assets/maps/*.map --out build/rocks
python -m pytest -q tools/rock_study
```

The tests use synthetic geometry. The two shader tests need glslangValidator and spirv-val. The default three subdivisions produce up to 64 output triangles per source triangle. Use `--levels 1` or `--levels 2` for faster iterations. Each run replaces that map's sidecars under the selected output folder. Use separate output folders to compare settings. The files contain local game geometry and must stay out of version control and distribution.

## What the baker covers

The scanner follows each scenario scenery placement through its palette entry and object tag to a model under `scenery/rocks/`. It reads the highest available detail geometry of every permutation of a single-region, single-part rock. The original strip parity, UVs and base map scales are preserved. New triangles share positions across UV seams. The mesh generator measures relief relative to each model's extent.

These are artistic defaults. `--profile` overrides the selection for all maps in a run. A new map with matching rocks needs an explicit profile or a new default in `pt_rocks.ENVIRONMENTS`. Review its ground shader names in `ground_material` before relying on the contours.

| ID | Profile | Maps | Surface response |
|---|---|---|---|
| 0 | beach | b30 | Damp base, pale deposits |
| 1 | desert | bloodgulch, a50 | Layered fractures, iron staining and dust |
| 2 | forest | a30, c10 | Moss and moisture in recesses |
| 3 | snow | sidewinder, b40, c40 | Frost and snow on upward faces |
| 4 | volcanic | d20 | Pits and ash on angular shards |

The volcanic treatment is an interpretation of the shards in Keyes. The profiles do not claim to identify the geology of the original assets. BSP cliff surfaces, effects, loose debris and moving objects are outside this pass.

## Using the results in a renderer

1. Load `<map>/rocks.json` version 1. Verify `map_sha256` against the Xbox reader's decompressed map bytes, including the header. Resolve the model by its map-local tag index and choose the active permutation. The scenario's variant number alone may permit multiple permutations.
2. Load the shape's NPZ with pickle disabled. Keys start with `source_` or `refined_` followed by `position`, `uv`, `normal` or `face`. Vertex attributes are float32. Faces are clockwise uint32 triples. Positions and normals are in model space. Each placement stores XYZ position and yaw, pitch and roll in radians. For row vectors use `position @ rotation(angles) + translation`. Rotate normals without translation. Share one render mesh across placements. Keep collision unchanged.
3. Sample the original shape's base bitmap in linear RGB. The mesh UVs already include the model scale. Include `rock.glsl` and call `rockSurface` with world position, world normal, eye position, base color, world units per pixel or ray footprint, signed vertical height over terrain and profile ID. The outputs are diffuse color, world shading normal, roughness and specular reflectance at normal and grazing incidence. Static objects keep the same pattern in all views.
4. Find the contact matching the scenery index, BSP and shape permutation. Compute XY offset from `center` and subtract `plane[2] + dot(plane[:2], offset)` from world Z. For a terrain treatment, interpolate the 48 radii counterclockwise from +X, wrapping the last to the first. The radial distance outside the rock is the length of the offset minus the interpolated radius. Use that distance to taper material buildup or scatter. A missing match means skip terrain buildup and pass a large positive height to the shader.

The fitter rejects open cuts, steep triangles and contours that a single ring and ground plane cannot describe. A successful contour for one permutation does not establish coverage for the others. The runtime still needs asset binding, level-of-detail selection, acceleration structure updates and performance testing before deployment.
