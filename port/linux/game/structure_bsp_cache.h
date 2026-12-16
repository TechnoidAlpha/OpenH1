/*
STRUCTURE_BSP_CACHE.H

The map's structure bsps, each kept as it was read and checked
(structure_bsp_cache.c).
*/

#ifndef STRUCTURE_BSP_CACHE_H
#define STRUCTURE_BSP_CACHE_H

#include "cseries.h"

struct scenario_structure_bsp_reference;
struct structure_bsp;
struct structure_lightmap;
struct structure_material;

/* a read-only view into a kept bsp's copy in memory: bsp points to the copy's
struct structure_bsp, and structure_bsp_cache_view_at translates pointers inside
[base_address, base_address + size) into bytes[0..size) */
struct structure_bsp_cache_view
{
	struct structure_bsp const *bsp;
	void const *base_address;
	byte const *bytes;
	unsigned long size;
};

/* read-only view of a kept bsp's copy: FALSE where it is not kept or invalid */
boolean structure_bsp_cache_view_get(struct scenario_structure_bsp_reference const *reference,
	struct structure_bsp_cache_view *out);
/* translates count elements of element_size bytes at address (where the bsp
loads) into view->bytes; NULL if out of bounds or invalid */
void const *structure_bsp_cache_view_at(struct structure_bsp_cache_view const *view,
	void const *address, long count, unsigned long element_size);

/* the bsp's copy put back where it loads, as it was read and checked, and
the rest of the region bsps load in (region_size bytes at region; none, a
Custom Edition map's) as a read leaves it (0xCD): TRUE; or FALSE with none
kept, for the caller to fill the region and read the bsp */
boolean structure_bsp_cache_restore(struct scenario_structure_bsp_reference const *reference, void *region,
	unsigned long region_size);
/* the bsp where it loads, just read and checked, kept (if there is room) */
void structure_bsp_cache_keep(struct scenario_structure_bsp_reference const *reference);
/* how many bytes from where the bsp loads its copy is (0: none kept) */
long structure_bsp_cache_copy_offset(struct scenario_structure_bsp_reference const *reference);
/* whether another bsp may be kept */
boolean structure_bsp_cache_room(void);
/* each kept bsp's lightmaps' materials, read from its copy (where they are
in it: their pointers lead into the copy, not where the bsp loads) */
void structure_bsp_cache_materials(
	void (*visit)(void *context, struct structure_lightmap const *lightmap, struct structure_material const *material),
	void *context);
/* ...and those of one bsp's copy: FALSE where it is not kept */
boolean structure_bsp_cache_reference_materials(struct scenario_structure_bsp_reference const *reference,
	void (*visit)(void *context, struct structure_lightmap const *lightmap, struct structure_material const *material),
	void *context);
/* whether a kept bsp has a mirror (a cluster's), read from its copy */
boolean structure_bsp_cache_has_mirrors(void);
/* every copy let go of (the map's scenario unloaded) */
void structure_bsp_cache_dispose(void);

#endif
