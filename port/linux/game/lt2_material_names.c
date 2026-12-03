/*
LT2_MATERIAL_NAMES.C

The ray-traced lighting's materials named for the renderer
(lt2_material_names.h): each one's index and its shader's tag path, kept as
world_rt.c makes it and sent with the materials' evaluations, through
port/linux/src/lt2_effects_capture.c's halo_lt2_material_names (an
LT_MATERIAL_NAMES record). Reads tag names alone.
*/

#include "cseries.h"
#include "tag_files/tag_files.h"

#include "lt2_material_names.h"

#include <string.h>

/* (xgpu_stream.h's struct xgpu_lt_material_name, XGPU_LT_MATERIAL_NAME_BYTES
and XGPU_STREAM_LT_MATERIAL_NAMES_MOST: the platform layer's) */
#define LT2_MATERIAL_NAME_BYTES 252
#define LT2_MATERIAL_NAMES_MOST 64

struct lt2_material_name
{
	unsigned long index;
	char name[LT2_MATERIAL_NAME_BYTES];
};

typedef char lt2_material_name_size_assert[sizeof(struct lt2_material_name) == 256 ? 1 : -1];

/* (port/linux/src/lt2_effects_capture.c) */
void halo_lt2_material_names(void const *names, unsigned long count);

static struct
{
	struct lt2_material_name kept[LT2_MATERIAL_NAMES_MOST];
	long count;
} lt2_names;

void lt2_material_names_forget(void)
{
	lt2_names.count = 0;
	halo_lt2_material_names(NULL, 0);
}

void lt2_material_names_send(void)
{
	if (lt2_names.count)
		halo_lt2_material_names(lt2_names.kept, (unsigned long)lt2_names.count);
	lt2_names.count = 0;
}

void lt2_material_named(long index, long shader_index)
{
	struct lt2_material_name *named;
	char const *name;

	if (index < 0 || shader_index == -1)
		return;
	if (lt2_names.count >= LT2_MATERIAL_NAMES_MOST)
		lt2_material_names_send();
	name = tag_get_name(shader_index);
	named = &lt2_names.kept[lt2_names.count++];
	memset(named, 0, sizeof(*named));
	named->index = (unsigned long)index;
	if (name)
		strncpy(named->name, name, LT2_MATERIAL_NAME_BYTES - 1);
}
