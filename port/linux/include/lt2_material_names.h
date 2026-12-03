/*
LT2_MATERIAL_NAMES.H

The ray-traced lighting's materials named for the renderer
(port/linux/game/lt2_material_names.c): each evaluated material's index and
its shader's tag path, sent as an LT_MATERIAL_NAMES record (xgpu_stream.h),
which lt2's material table (port/assets/rt/materials.toml) is keyed by and
the renderer's logs name materials with. world_rt.c tells it of each
material as it is made. Render-only: tag names alone are read.
*/

#ifndef LT2_MATERIAL_NAMES_H
#define LT2_MATERIAL_NAMES_H

/* a map's first material made: the names before it forgotten */
void lt2_material_names_forget(void);
/* the material index (its evaluation's) made of the shader (its tag index) */
void lt2_material_named(long index, long shader_index);
/* the names kept since, sent (before the materials' evaluations are) */
void lt2_material_names_send(void);

#endif
