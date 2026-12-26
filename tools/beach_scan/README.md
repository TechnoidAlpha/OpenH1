# The beach's scans

The path tracer's b30 beach can draw its sand and stones from CC0 scans from
[Poly Haven](https://polyhaven.com) (credited in `AUTHORS.md`) in place of
the procedural ones. The game reads them from the folder that
`HALO_PT_BEACH_SCAN` names; without it the beach is procedural, as before.

| File | Made by | What it is |
| --- | --- | --- |
| `beach_ripple.timg` | `ground_bake.py` | Aerial Beach 01's height, high-passed, as a 10 m tile: the ripples |
| `beach_grain_n/_o.timg` | `ground_bake.py` | Sand 03 as a 2 m tile: the grain's normal and AO, roughness, glint, albedo |
| `beach_damp`, `_drift`, `_shell`, `_pebble` (`_n`, `_o`) | `ground_bake.py` | Damp Beach Sand 02, Coast Sand 04, Shell Floor 01, Low Tide Rocks: the layers the shader blends by wetness, drift and the boulders' mask |
| `beach_stones.bin` | `stones.py` | The stones (below) |

`xgpu_vulkan_surface_synth.c` loads the `.timg` files (`terrain_pbr.glsl`
shades them); `xgpu_vulkan_terrain.c`'s `clutter_emit_scan_stone` places
the stones.

## The ground

```sh
python ground_bake.py <ground dir> <aerial_beach_01 displacement as 16-bit PNG> <out>   # .timg v1, raw
python pack.py <packer dir> <out> <packed>   # v2: mipmapped BC7 and zstd, the boulders' encoder
```

The ground's 4K maps (`<id>_diff_4k.png`, `_ao_4k`, `_rough_4k`, `_nor_gl_4k`,
`_disp_4k`) are downloaded by hand into `<ground dir>/<id>/`. `pack.py`
uses the TRELLIS boulders' packer (`pack_trellis_bc7_zstd.py`, with
bc7enc_rdo), which is not in this repository.

## The stones

```sh
python fetch.py models namaqualand_stones_01 namaqualand_rocks_01 stone_01 rock_07 \
  moon_rock_01 moon_rock_02 moon_rock_03 moon_rock_04 moon_rock_05 moon_rock_06 moon_rock_07 \
  rock_moss_set_01 rock_moss_set_02
python stones.py models out          # out/beach_stones.bin and out/stones_sheet.png
python stones_check.py out/beach_stones.bin
```

Each model is split into its stones (34). Each is laid on its flattest side
with a third under the sand, and kept as the scan (angular: by the boulders)
and smoothed as the sea wears it (worn: at the waterline), each at 220 and
110 triangles. The decimation's folds are relaxed. Each vertex carries the
scan's albedo luminance relative to the stone's mean (the AO map folded in)
and its roughness, which the raster pass and the path tracer both shade it
with; hue and level are the game's coastal palette. `stones_check.py` fails
if a stone is inside out.

Run the scripts that read downloaded files with `python -I`, from outside
the folder they read.
