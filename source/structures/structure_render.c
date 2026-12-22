/*
STRUCTURE_RENDER.C

symbols in this file:
00184D30 0050:
	_structure_render_set_fog_offset (0000)
00184D80 0020:
	_compare_surface_indices (0000)
00184DA0 0100:
	_structure_render_dynamic_triangles_from_bitvector (0000)
00184EA0 0080:
	_structure_render_dynamic_triangles_from_indices (0000)
00184F20 00c0:
	_structure_render_build_dynamic_triangles (0000)
00184FE0 0260:
	_structure_render_pass (0000)
00185240 0120:
	_structure_render_preprocess (0000)
00185360 00b0:
	_structure_render_lightmaps (0000)
00185410 0080:
	_structure_render_diffuse_texture (0000)
00185490 0070:
	_structure_render_specular_lightmaps (0000)
00185500 0050:
	_structure_render_reflection_lightmap_masks (0000)
00185550 0040:
	_structure_render_reflection_mirrors (0000)
00185590 0080:
	_structure_render_reflections (0000)
00185610 0080:
	_structure_render_transparent_geometry (0000)
00185690 0080:
	_structure_render_fog (0000)
00185710 0070:
	_structure_render_fog_screen (0000)
00185780 0130:
	_structure_render_specular_light (0000)
001858B0 0130:
	_structure_render_diffuse_light (0000)
001859E0 0100:
	_structure_render_shadow (0000)
002A17E8 001e:
	??_C@_0BO@IFCJOOII@render_structure_shadows_draw?$AA@ (0000)
002A1808 0019:
	??_C@_0BJ@LHNNMHCN@render_structure_shadows?$AA@ (0000)
002A1824 0025:
	??_C@_0CF@BNBKIEIJ@render_structure_diffuse_lights_@ (0000)
002A184C 0020:
	??_C@_0CA@HHIKFCNA@render_structure_diffuse_lights?$AA@ (0000)
002A186C 0026:
	??_C@_0CG@DKGBAEP@render_structure_specular_lights@ (0000)
002A1894 0021:
	??_C@_0CB@HDMNCMAJ@render_structure_specular_lights@ (0000)
002A18B8 0015:
	??_C@_0BF@FGONPFDO@render_structure_fog?$AA@ (0000)
002A18D0 0026:
	??_C@_0CG@INKKMOOJ@render_structure_transparent_geo@ (0000)
002A18F8 001d:
	??_C@_0BN@HGHIIJ@render_structure_reflections?$AA@ (0000)
002A1918 0022:
	??_C@_0CC@GOLKDEIH@render_structure_diffuse_texture@ (0000)
002A193C 001b:
	??_C@_0BL@MIJLHPO@render_structure_lightmaps?$AA@ (0000)
002A1958 0027:
	??_C@_0CH@CNKEDOPG@render_structure_build_triangle_@ (0000)
002A1980 002b:
	??_C@_0CL@FLJBJLNG@?$CBstructure_render_globals?4fog_of@ (0000)
002A19AC 002d:
	??_C@_0CN@IJHJEMLI@c?3?2halo?2SOURCE?2structures?2struct@ (0000)
002A19DC 003c:
	??_C@_0DM@OPJNGOOB@surface_index_index?$DO?$DN0?5?$CG?$CG?5surfac@ (0000)
002A1A18 0030:
	??_C@_0DA@GELBPONP@unable?5to?5allocate?5dynamic?5struc@ (0000)
002A1A48 0044:
	??_C@_0EE@DHHGDPGL@there?5are?5more?5surfaces?5than?5mat@ (0000)
0030F340 47aa:
	_debug_leaf_index (0000)
	_debug_leaf_portal_index (0004)
004C0CD0 0018:
	_structure_render_globals (0000)
*/

/* ---------- headers */

#include "cseries.h"
#include "structure_render.h"

#include "bitmaps/bitmap_group_runtime.h"
#include "cseries/errors.h"
#include "cseries/profile.h"
#include "cseries/sort.h"
#include "physics/breakable_surfaces.h"
#include "rasterizer/rasterizer.h"
#include "rasterizer/rasterizer_environment.h"
#include "render/render.h"
#include "scenario/scenario.h"
#include "shaders/shader_definitions.h"
#include "shaders/shaders.h"
#include "structures/leaf_map.h"
#include "structures/structure_bsp_definitions.h"
#include "structures/structure_visibility.h"
#include "tag_files/tag_groups.h"
#include "rasterizer/rasterizer_console_vars.h" /* port: rasterizer_debug_options */
#include "render_enumerate.h" /* port: port/linux/game/render_enumerate.c */
#include "world_ao.h" /* port: world_ao_prepass_walked, world_ao_rt_scene_ready */
int world_rt_pane_traced(short pane); /* port: port/linux/game/world_rt.c */

/* ---------- constants */

enum
{
	MAXIMUM_LOCALLY_RENDERED_SURFACES = 4096,
};

enum
{
	_structure_material_coplanar_bit = 0,
	_structure_material_fog_plane_bit,
};

/* ---------- macros */

/* ---------- structures */

struct structure_render_globals
{
	boolean environment_geometry_valid;
	long environment_triangles_index;
	boolean fog_offset_valid;
	real_vector3d fog_offset_vector;
};

typedef char verify_structure_render_environment_geometry_valid_offset[
	offsetof(
		struct structure_render_globals,
		environment_geometry_valid) == 0x0 ? 1 : -1];
typedef char verify_structure_render_environment_triangles_index_offset[
	offsetof(
		struct structure_render_globals,
		environment_triangles_index) == 0x4 ? 1 : -1];
typedef char verify_structure_render_fog_offset_valid_offset[
	offsetof(
		struct structure_render_globals,
		fog_offset_valid) == 0x8 ? 1 : -1];
typedef char verify_structure_render_fog_offset_vector_offset[
	offsetof(
		struct structure_render_globals,
		fog_offset_vector) == 0xC ? 1 : -1];
typedef char verify_structure_render_globals_size[
	sizeof(struct structure_render_globals) == 0x18 ? 1 : -1];

/* ---------- prototypes */

static boolean compare_surface_indices(
	long surface_index1,
	long surface_index2);
static void structure_render_dynamic_triangles_from_bitvector(
	long surface_count,
	long *surface_indices,
	unsigned long *surface_flags,
	short *triangles);
static void structure_render_dynamic_triangles_from_indices(
	long surface_count,
	long *surface_indices,
	short *triangles);
static long structure_render_build_dynamic_triangles(
	long *surface_indices,
	long surface_count,
	unsigned long *surface_flags);
static void structure_render_pass(
	long *surface_indices,
	long surface_count,
	long dynamic_triangles_index,
	void (*begin_lightmap)(struct bitmap_data const *lightmap_bitmap),
	void (*draw_triangles)(
		struct shader const *shader,
		short shader_permutation_index,
		long dynamic_triangle_buffer_index,
		long first_triangle_index,
		long triangle_count,
		struct vertex_buffer const *vertex_buffer),
	void (*end_lightmap)(void),
	void (*draw_transparent_triangles)(
		struct shader const *shader,
		short shader_permutation_index,
		struct bitmap_data const *lightmap,
		long dynamic_triangle_buffer_index,
		long first_triangle_index,
		long triangle_count,
		struct vertex_buffer const *vertex_buffers,
		real_point3d const *centroid,
		real_plane3d const *plane,
		real_vector3d const *offset,
		void const *lighting,
		unsigned long geometry_flags));

/* ---------- globals */

static struct structure_render_globals structure_render_globals;

long debug_leaf_index = NONE;
long debug_leaf_portal_index = NONE;

static struct profile_section render_structure_build_triangle_arrays_section =
	{ "render_structure_build_triangle_arrays", NONE, TRUE };
static struct profile_section render_structure_lightmaps_section =
	{ "render_structure_lightmaps", NONE, TRUE };
static struct profile_section render_structure_diffuse_textures_section =
	{ "render_structure_diffuse_textures", NONE, TRUE };
static struct profile_section render_structure_reflections_section =
	{ "render_structure_reflections", NONE, TRUE };
static struct profile_section render_structure_transparent_geometry_section =
	{ "render_structure_transparent_geometry", NONE, TRUE };
static struct profile_section render_structure_fog_section =
	{ "render_structure_fog", NONE, TRUE };
static struct profile_section render_structure_specular_lights_section =
	{ "render_structure_specular_lights", NONE, TRUE };
static struct profile_section render_structure_specular_lights_draw_section =
	{ "render_structure_specular_lights_draw", NONE, TRUE };
static struct profile_section render_structure_diffuse_lights_section =
	{ "render_structure_diffuse_lights", NONE, TRUE };
static struct profile_section render_structure_diffuse_lights_draw_section =
	{ "render_structure_diffuse_lights_draw", NONE, TRUE };
static struct profile_section render_structure_shadows_section =
	{ "render_structure_shadows", NONE, TRUE };
static struct profile_section render_structure_shadows_draw_section =
	{ "render_structure_shadows_draw", NONE, TRUE };

static short report_dynamic_structure_triangle_failure = TRUE;
boolean debug_leaf_portals;
/* port: Wave 73D - when Pure PT VisBuf skips opaque D3D8 BSP rendering, only
transparent BSP surfaces (plus 1 opaque fog-probe surface if a fog screen is
active) are populated into dynamic_triangles; render.environment_surface_flags
and render.environment_surface_count stay intact for any fallback pass */
static boolean environment_triangles_pt_filtered = FALSE;
static long environment_filtered_surface_count = 0;

/* ---------- public code */

void structure_render_set_fog_offset(
	real_vector3d *vector_offset)
{
	match_assert(
		"c:\\halo\\SOURCE\\structures\\structure_render.c",
		103,
		!structure_render_globals.fog_offset_valid);

	structure_render_globals.fog_offset_valid = TRUE;
	structure_render_globals.fog_offset_vector.i = vector_offset->i;
	structure_render_globals.fog_offset_vector.j = vector_offset->j;
	structure_render_globals.fog_offset_vector.k = vector_offset->k;

	return;
}

/* ---------- private code */

static boolean compare_surface_indices(
	long surface_index1,
	long surface_index2)
{
	if (surface_index1 < surface_index2)
	{
		return FALSE;
	}

	if (surface_index2 < surface_index1)
	{
		return TRUE;
	}

	return FALSE;
}

static void structure_render_dynamic_triangles_from_bitvector(
	long surface_count,
	long *surface_indices,
	unsigned long *surface_flags,
	short *triangles)
{
	struct structure_bsp *structure_bsp = global_structure_bsp_get();
	long surface_index_index = 0;
	long surface_index = 0;

	if (structure_bsp->surfaces.count > 0)
	{
		do
		{
			if (*surface_flags)
			{
				short bit_index;

				for (bit_index = 0;
					bit_index < LONG_BITS;
					bit_index++, surface_index++)
				{
					if (surface_index >= structure_bsp->surfaces.count)
					{
						break;
					}

					if (TEST_FLAG(*surface_flags, bit_index))
					{
						struct structure_surface *surface = TAG_BLOCK_GET_ELEMENT(
							&structure_bsp->surfaces,
							surface_index,
							struct structure_surface);

						match_assert(
							"c:\\halo\\SOURCE\\structures\\structure_render.c",
							421,
							surface_index_index>=0 && surface_index_index<surface_count);

						*surface_indices++ = surface_index;
						triangles[surface_index_index * NUMBER_OF_VERTICES_PER_TRIANGLE + 0] =
							surface->vertex_indices[0];
						triangles[surface_index_index * NUMBER_OF_VERTICES_PER_TRIANGLE + 1] =
							surface->vertex_indices[1];
						triangles[surface_index_index * NUMBER_OF_VERTICES_PER_TRIANGLE + 2] =
							surface->vertex_indices[2];
						surface_index_index++;
					}
				}
			}
			else
			{
				surface_index += LONG_BITS;
			}

			surface_flags++;
		}
		while (surface_index < structure_bsp->surfaces.count);
	}

	return;
}

/* port: the surface indices in ascending order, as qsort_4byte with
compare_surface_indices puts them, sorted by their bytes (a radix sort)
instead of by comparisons through a function: the sort took a twentieth of
a frame in WebAssembly */
static void structure_render_sort_surface_indices(
	long *surface_indices,
	long surface_count)
{
	static long *scratch = NULL;
	static long scratch_count = 0;
	unsigned long counts[256];
	unsigned long maximum = 0;
	long *source = surface_indices;
	long *destination;
	long index;
	short shift;

	for (index = 0; index < surface_count; index++)
	{
		if (surface_indices[index] < 0)
			break;
		if ((unsigned long)surface_indices[index] > maximum)
			maximum = (unsigned long)surface_indices[index];
	}
	if (index < surface_count || surface_count <= 32)
	{
		qsort_4byte(surface_indices, surface_count, compare_surface_indices);
		return;
	}
	if (scratch_count < surface_count)
	{
		long *grown = (long *)realloc(scratch, surface_count * sizeof(long));

		if (!grown)
		{
			qsort_4byte(surface_indices, surface_count, compare_surface_indices);
			return;
		}
		scratch = grown;
		scratch_count = surface_count;
	}
	destination = scratch;
	for (shift = 0; shift < 32 && (maximum >> shift); shift += 8)
	{
		unsigned long total = 0;
		long *swap;

		memset(counts, 0, sizeof(counts));
		for (index = 0; index < surface_count; index++)
			counts[((unsigned long)source[index] >> shift) & 0xff]++;
		for (index = 0; index < 256; index++)
		{
			unsigned long bucket = counts[index];

			counts[index] = total;
			total += bucket;
		}
		for (index = 0; index < surface_count; index++)
			destination[counts[((unsigned long)source[index] >> shift) & 0xff]++] = source[index];
		swap = source;
		source = destination;
		destination = swap;
	}
	if (source != surface_indices)
		memcpy(surface_indices, source, surface_count * sizeof(long));

	return;
}

static void structure_render_dynamic_triangles_from_indices(
	long surface_count,
	long *surface_indices,
	short *triangles)
{
	struct structure_bsp *structure_bsp = global_structure_bsp_get();
	long surface_index_index;

	structure_render_sort_surface_indices(surface_indices, surface_count); /* port: (not qsort_4byte) */

	for (surface_index_index = 0;
		surface_index_index < surface_count;
		surface_index_index++)
	{
		struct structure_surface *surface = TAG_BLOCK_GET_ELEMENT(
			&structure_bsp->surfaces,
			*surface_indices,
			struct structure_surface);

		triangles[0] = surface->vertex_indices[0];
		triangles[1] = surface->vertex_indices[1];
		triangles[2] = surface->vertex_indices[2];

		surface_indices++;
		triangles += NUMBER_OF_VERTICES_PER_TRIANGLE;
	}

	return;
}

static long structure_render_build_dynamic_triangles(
	long *surface_indices,
	long surface_count,
	unsigned long *surface_flags)
{
	struct structure_bsp *structure_bsp = global_structure_bsp_get();
	long dynamic_triangles_index = NONE;

	if (surface_count > 0)
	{
		dynamic_triangles_index = rasterizer_dynamic_triangles_new(surface_count);

		if (dynamic_triangles_index != NONE)
		{
			short *triangles = rasterizer_dynamic_triangles_lock(dynamic_triangles_index);

			match_assert(
				"c:\\halo\\SOURCE\\structures\\structure_render.c",
				486,
				triangles);

			if (surface_flags)
			{
				structure_render_dynamic_triangles_from_bitvector(
					surface_count,
					surface_indices,
					surface_flags,
					triangles);
			}
			else
			{
				structure_render_dynamic_triangles_from_indices(
					surface_count,
					surface_indices,
					triangles);
			}

			rasterizer_dynamic_triangles_unlock(dynamic_triangles_index);
		}
		else if (report_dynamic_structure_triangle_failure)
		{
			error(_error_silent, "unable to allocate dynamic structure triangles.");
			report_dynamic_structure_triangle_failure = FALSE;
		}
	}

	return dynamic_triangles_index;
}

static void structure_render_pass(
	long *surface_indices,
	long surface_count,
	long dynamic_triangles_index,
	void (*begin_lightmap)(struct bitmap_data const *lightmap_bitmap),
	void (*draw_triangles)(
		struct shader const *shader,
		short shader_permutation_index,
		long dynamic_triangle_buffer_index,
		long first_triangle_index,
		long triangle_count,
		struct vertex_buffer const *vertex_buffer),
	void (*end_lightmap)(void),
	void (*draw_transparent_triangles)(
		struct shader const *shader,
		short shader_permutation_index,
		struct bitmap_data const *lightmap,
		long dynamic_triangle_buffer_index,
		long first_triangle_index,
		long triangle_count,
		struct vertex_buffer const *vertex_buffers,
		real_point3d const *centroid,
		real_plane3d const *plane,
		real_vector3d const *offset,
		void const *lighting,
		unsigned long geometry_flags))
{
	struct structure_bsp *structure_bsp = global_structure_bsp_get();
	long *surface_index_cursor = surface_indices;
	long *surface_index_end = surface_indices + surface_count;
	long first_triangle_index = 0;
	short lightmap_index;
	/* port: coalesce contiguous same-shader/same-VB draws when no per-lightmap
	callbacks or transparent draws or render marks are active */
	boolean can_coalesce = begin_lightmap == NULL && end_lightmap == NULL &&
		draw_triangles != NULL && draw_transparent_triangles == NULL &&
		!render_marks_on;
	struct shader const *pending_shader = NULL;
	long pending_shader_index = NONE;
	short pending_permutation_index = 0;
	short pending_lightmap_index = 0;
	short pending_material_index = 0;
	long pending_first_triangle_index = 0;
	long pending_triangle_count = 0;
	struct vertex_buffer const *pending_vertex_buffer = NULL;

	for (lightmap_index = 0;
		lightmap_index < structure_bsp->lightmaps.count;
		lightmap_index++)
	{
		struct structure_lightmap *lightmap;
		struct structure_material *last_material;
		struct bitmap_data *lightmap_bitmap;
		short material_index;

		if (surface_index_cursor >= surface_index_end)
		{
			break;
		}

		lightmap = TAG_BLOCK_GET_ELEMENT(
			&structure_bsp->lightmaps,
			lightmap_index,
			struct structure_lightmap);
		last_material = TAG_BLOCK_GET_ELEMENT(
			&lightmap->materials,
			lightmap->materials.count - 1,
			struct structure_material);

		if (*surface_index_cursor >= last_material->first_surface_index + last_material->surface_count)
		{
			continue;
		}

		if (structure_bsp->lightmap_group.index == NONE)
		{
			lightmap_bitmap = NULL;
		}
		else
		{
			lightmap_bitmap = bitmap_group_try_and_get_bitmap(
				structure_bsp->lightmap_group.index,
				lightmap->bitmap_index);
		}

		if (begin_lightmap)
		{
			begin_lightmap(lightmap_bitmap);
		}

		for (material_index = 0;
			material_index < lightmap->materials.count;
			material_index++)
		{
			struct structure_material *material;
			struct shader *shader;
			long *chunk_start;
			long chunk_count;

			if (surface_index_cursor >= surface_index_end)
			{
				break;
			}

			material = TAG_BLOCK_GET_ELEMENT(
				&lightmap->materials,
				material_index,
				struct structure_material);

			if (*surface_index_cursor >= material->first_surface_index + material->surface_count)
			{
				continue;
			}

			chunk_start = surface_index_cursor;
			shader = shader_definition_get(material->shader.index);

			do
			{
				surface_index_cursor++;
			}
			while (surface_index_cursor < surface_index_end
				&& *surface_index_cursor < material->first_surface_index + material->surface_count);

			chunk_count = surface_index_cursor - chunk_start;

			if (can_coalesce)
			{
				if (breakable_surface_extant(material->breakable_surface_index) &&
					!shader_type_is_transparent(shader->base.type))
				{
					if (pending_triangle_count > 0 &&
						pending_shader == shader &&
						pending_permutation_index == material->permutation_index &&
						pending_vertex_buffer->hardware_format == material->vertices.hardware_format &&
						pending_vertex_buffer->type == material->vertices.type &&
						first_triangle_index == pending_first_triangle_index + pending_triangle_count)
					{
						pending_triangle_count += chunk_count;
					}
					else
					{
						if (pending_triangle_count > 0)
						{
							render_marks_structure(
								pending_shader_index,
								pending_lightmap_index,
								pending_material_index);
							draw_triangles(
								pending_shader,
								pending_permutation_index,
								dynamic_triangles_index,
								pending_first_triangle_index,
								pending_triangle_count,
								pending_vertex_buffer);
						}
						pending_shader = shader;
						pending_shader_index = material->shader.index;
						pending_permutation_index = material->permutation_index;
						pending_lightmap_index = lightmap_index;
						pending_material_index = material_index;
						pending_first_triangle_index = first_triangle_index;
						pending_triangle_count = chunk_count;
						pending_vertex_buffer = &material->vertices;
					}
				}
				else
				{
					if (pending_triangle_count > 0)
					{
						render_marks_structure(
							pending_shader_index,
							pending_lightmap_index,
							pending_material_index);
						draw_triangles(
							pending_shader,
							pending_permutation_index,
							dynamic_triangles_index,
							pending_first_triangle_index,
							pending_triangle_count,
							pending_vertex_buffer);
						pending_triangle_count = 0;
					}
					render_marks_structure(material->shader.index, lightmap_index, material_index);
				}
			}
			else
			{
				/* port: debug.render_marks: the material's draws
				(port/linux/game/render_marks.c) */
				render_marks_structure(material->shader.index, lightmap_index, material_index);

				if (breakable_surface_extant(material->breakable_surface_index))
				{
					if (!shader_type_is_transparent(shader->base.type))
					{
						if (draw_triangles)
						{
							draw_triangles(
								shader,
								material->permutation_index,
								dynamic_triangles_index,
								first_triangle_index,
								chunk_count,
								&material->vertices);
						}
					}
					/* port: a breakable pane the ray-traced lighting traces is
					its traced glass alone (port/linux/game/world_rt.c's panes,
					lt/lt2_glass.comp), never drawn as raster glass too */
					else if (draw_transparent_triangles &&
						!world_rt_pane_traced(material->breakable_surface_index))
					{
						draw_transparent_triangles(
							shader,
							material->permutation_index,
							lightmap_bitmap,
							dynamic_triangles_index,
							first_triangle_index,
							chunk_count,
							&material->vertices,
							&material->centroid,
							TEST_FLAG(material->flags, _structure_material_coplanar_bit)
								? &material->plane
								: NULL,
							TEST_FLAG(material->flags, _structure_material_fog_plane_bit)
								? &structure_render_globals.fog_offset_vector
								: global_zero_vector3d,
							&material->lighting,
							0);
					}
				}
			}

			first_triangle_index += chunk_count;
		}

		if (end_lightmap)
		{
			end_lightmap();
		}
	}

	if (pending_triangle_count > 0)
	{
		render_marks_structure(
			pending_shader_index,
			pending_lightmap_index,
			pending_material_index);
		draw_triangles(
			pending_shader,
			pending_permutation_index,
			dynamic_triangles_index,
			pending_first_triangle_index,
			pending_triangle_count,
			pending_vertex_buffer);
		pending_triangle_count = 0;
	}

	match_vassert(
		"c:\\halo\\SOURCE\\structures\\structure_render.c",
		599,
		surface_index_cursor >= surface_index_end,
		"there are more surfaces than materials that reference them, stupid.");

	return;
}

/* port: (unless HALO_SHADOWS_REDRAWN is set) a shadow's receivers, the level's surfaces
in its volume (structure_render_shadow), kept for its place. The volume's
surfaces of every view (structure_visibility_surfaces_unfiltered) are found
once and kept, sorted, for its exact bounds (an object at rest's shadow);
each frame takes those the window's view has (render.environment_surface_flags),
which are the surfaces the walk would find, in the order it would draw them:
it takes the view's surfaces among the same leaves' and clusters', and the
triangles are sorted (structure_render_dynamic_triangles_from_indices). A
volume with as many surfaces as the walk takes (MAXIMUM_LOCALLY_RENDERED_SURFACES)
is walked each frame, as before. Returns NONE where the walk is to be made. */

enum
{
	SHADOW_RECEIVER_ENTRIES = 64,
	SHADOW_RECEIVER_PLANES = 6,
};

struct shadow_receivers_key
{
	struct structure_bsp const *structure_bsp;
	long structure_bsp_index;
	real_point3d center;
	real radius;
	real_rectangle3d bounds;
	long plane_count;
	real_plane3d planes[SHADOW_RECEIVER_PLANES];
};

static struct
{
	unsigned long long hash;
	struct shadow_receivers_key key;
	long *surfaces;
	long count;
	long capacity;
	unsigned long used;
	boolean valid;
} shadow_receivers[SHADOW_RECEIVER_ENTRIES];
static unsigned long shadow_receivers_clock = 0;
static long shadow_receivers_frame = NONE;
static boolean shadow_receivers_on = FALSE;
static unsigned long shadow_receivers_hits = 0;
static unsigned long shadow_receivers_walks = 0;
static unsigned long shadow_receivers_frames = 0;

int config_boolean(char const *name);
void platform_log(char const *format, ...);
char *getenv(char const *name);

static long structure_render_shadow_receivers(
	long *surface_indices,
	real_point3d const *center,
	real radius,
	real_rectangle3d const *bounds,
	short plane_count,
	real_plane3d const *planes)
{
	struct shadow_receivers_key key;
	unsigned long long hash = 1469598103934665603ULL;
	unsigned char const *bytes = (unsigned char const *)&key;
	long entry = NONE;
	long oldest = 0;
	long count;
	long index;

	if (render.frame_index != shadow_receivers_frame)
	{
		shadow_receivers_frame = render.frame_index;
		shadow_receivers_on = getenv("HALO_SHADOWS_REDRAWN") == NULL;
		if (shadow_receivers_on && ++shadow_receivers_frames >= 1200 && config_boolean("debug.gpu_stats"))
		{
			platform_log("retained shadows: %lu receivers' walks kept of %lu", shadow_receivers_hits,
				shadow_receivers_hits + shadow_receivers_walks);
			shadow_receivers_frames = 0;
			shadow_receivers_hits = 0;
			shadow_receivers_walks = 0;
		}
	}
	if (!shadow_receivers_on || !bounds || plane_count < 0 || plane_count > SHADOW_RECEIVER_PLANES ||
		(plane_count && !planes))
	{
		return NONE;
	}

	csmemset(&key, 0, sizeof(key));
	key.structure_bsp = global_structure_bsp_get();
	key.structure_bsp_index = global_structure_bsp_index_get();
	key.center = *center;
	key.radius = radius;
	key.bounds = *bounds;
	key.plane_count = plane_count;
	if (plane_count)
	{
		csmemcpy(key.planes, planes, plane_count * sizeof(real_plane3d));
	}
	for (index = 0; index < (long)sizeof(key); index++)
	{
		hash = (hash ^ bytes[index]) * 1099511628211ULL;
	}

	shadow_receivers_clock++;
	for (index = 0; index < SHADOW_RECEIVER_ENTRIES; index++)
	{
		if (shadow_receivers[index].valid && shadow_receivers[index].hash == hash &&
			!memcmp(&shadow_receivers[index].key, &key, sizeof(key)))
		{
			entry = index;
			break;
		}
		if (!shadow_receivers[index].valid ||
			(shadow_receivers[oldest].valid && shadow_receivers[index].used < shadow_receivers[oldest].used))
		{
			oldest = index;
		}
	}

	if (entry == NONE)
	{
		structure_visibility_surfaces_unfiltered = TRUE;
		count = structure_visibility_build_surfaces(
			surface_indices,
			MAXIMUM_LOCALLY_RENDERED_SURFACES,
			center,
			radius,
			bounds,
			plane_count,
			planes,
			0,
			NULL);
		structure_visibility_surfaces_unfiltered = FALSE;
		if (count >= MAXIMUM_LOCALLY_RENDERED_SURFACES)
		{
			return NONE;
		}
		entry = oldest;
		if (shadow_receivers[entry].capacity < count)
		{
			long capacity = count < 64 ? 64 : count;
			long *grown = (long *)realloc(shadow_receivers[entry].surfaces, capacity * sizeof(long));

			if (!grown)
			{
				return NONE;
			}
			shadow_receivers[entry].surfaces = grown;
			shadow_receivers[entry].capacity = capacity;
		}
		structure_render_sort_surface_indices(surface_indices, count);
		if (count)
		{
			csmemcpy(shadow_receivers[entry].surfaces, surface_indices, count * sizeof(long));
		}
		shadow_receivers[entry].count = count;
		shadow_receivers[entry].hash = hash;
		shadow_receivers[entry].key = key;
		shadow_receivers[entry].valid = TRUE;
		shadow_receivers_walks++;
	}
	else
	{
		shadow_receivers_hits++;
	}
	shadow_receivers[entry].used = shadow_receivers_clock;

	count = 0;
	for (index = 0; index < shadow_receivers[entry].count; index++)
	{
		long surface_index = shadow_receivers[entry].surfaces[index];

		if (BIT_VECTOR_TEST_FLAG(render.environment_surface_flags, surface_index))
		{
			surface_indices[count++] = surface_index;
		}
	}

	return count;
}

/* ---------- public code */

void structure_render_shadow_receivers_new_map(
	void)
{
	long index;

	for (index = 0; index < SHADOW_RECEIVER_ENTRIES; index++)
	{
		shadow_receivers[index].valid = FALSE;
	}

	return;
}

static boolean structure_render_pt_skip_opaque_triangles(
	void)
{
	return render.environment_surface_count > 0 &&
		!render.camera.mirrored &&
		!render_marks_on &&
		!render_enumerating &&
		rasterizer_debug_options.drawing_mode == 0 &&
		rasterizer_debug_options.statistics_mode != 2 &&
		world_ao_prepass_walked() &&
		world_ao_rt_scene_ready() &&
		world_rt_skip_prepass_lightmaps() &&
		halo_world_rt_pt_skip_d3d8_bsp();
}

static long structure_render_collect_range_from_bitvector(
	unsigned long const *surface_flags,
	long start_surface,
	long end_surface,
	long *out_indices,
	long out_count,
	long out_capacity,
	boolean first_only)
{
	long word_index;
	long end_word;

	if (start_surface < 0)
	{
		start_surface = 0;
	}
	if (start_surface >= end_surface || out_count >= out_capacity)
	{
		return out_count;
	}

	word_index = start_surface / LONG_BITS;
	end_word = (end_surface - 1) / LONG_BITS;

	for (; word_index <= end_word; word_index++)
	{
		unsigned long word = surface_flags[word_index];
		long base_surface;
		short bit_index;
		short end_bit;

		if (!word)
		{
			continue;
		}

		base_surface = word_index * LONG_BITS;
		bit_index = (base_surface < start_surface) ? (short)(start_surface - base_surface) : 0;
		end_bit = (base_surface + LONG_BITS > end_surface) ? (short)(end_surface - base_surface) : LONG_BITS;

		for (; bit_index < end_bit; bit_index++)
		{
			if (TEST_FLAG(word, bit_index))
			{
				if (out_count >= out_capacity)
				{
					return out_count;
				}
				out_indices[out_count++] = base_surface + bit_index;
				if (first_only)
				{
					return out_count;
				}
			}
		}
	}

	return out_count;
}

static boolean structure_render_build_pt_filtered_triangles(
	void)
{
	struct structure_bsp *structure_bsp = global_structure_bsp_get();
	long surface_limit = structure_bsp->surfaces.count;
	long filtered_count = 0;
	long last_surface = -1;
	boolean need_fog_probe = render.fog.screen != NULL;
	short lightmap_index;

	for (lightmap_index = 0;
		lightmap_index < structure_bsp->lightmaps.count;
		lightmap_index++)
	{
		struct structure_lightmap *lightmap = TAG_BLOCK_GET_ELEMENT(
			&structure_bsp->lightmaps,
			lightmap_index,
			struct structure_lightmap);
		short material_index;

		for (material_index = 0;
			material_index < lightmap->materials.count;
			material_index++)
		{
			struct structure_material *material = TAG_BLOCK_GET_ELEMENT(
				&lightmap->materials,
				material_index,
				struct structure_material);
			struct shader *shader;
			long start_surface;
			long end_surface;
			long prev_count;
			boolean transparent;

			if (material->surface_count <= 0 ||
				!breakable_surface_extant(material->breakable_surface_index))
			{
				continue;
			}

			shader = shader_definition_get(material->shader.index);
			transparent = shader_type_is_transparent(shader->base.type);

			if (!transparent && !need_fog_probe)
			{
				continue;
			}
			if (transparent && world_rt_pane_traced(material->breakable_surface_index))
			{
				continue;
			}

			start_surface = material->first_surface_index;
			end_surface = start_surface + material->surface_count;
			if (end_surface > surface_limit)
			{
				end_surface = surface_limit;
			}
			if (start_surface < 0 || start_surface >= end_surface)
			{
				continue;
			}
			if (start_surface <= last_surface)
			{
				return FALSE;
			}

			prev_count = filtered_count;
			filtered_count = structure_render_collect_range_from_bitvector(
				render.environment_surface_flags,
				start_surface,
				end_surface,
				render.environment_surface_indices,
				filtered_count,
				MAXIMUM_RENDERED_ENVIRONMENT_SURFACES,
				!transparent);
			if (filtered_count > prev_count)
			{
				last_surface = render.environment_surface_indices[filtered_count - 1];
				if (!transparent)
				{
					need_fog_probe = FALSE;
				}
			}
		}
	}

	environment_triangles_pt_filtered = TRUE;
	environment_filtered_surface_count = filtered_count;
	structure_render_globals.environment_triangles_index = NONE;

	if (filtered_count > 0)
	{
		long dynamic_triangles_index = rasterizer_dynamic_triangles_new(filtered_count);

		if (dynamic_triangles_index != NONE)
		{
			short *triangles = rasterizer_dynamic_triangles_lock(dynamic_triangles_index);
			long index;

			match_assert(
				"c:\\halo\\SOURCE\\structures\\structure_render.c",
				486,
				triangles);

			for (index = 0; index < filtered_count; index++)
			{
				struct structure_surface *surface = TAG_BLOCK_GET_ELEMENT(
					&structure_bsp->surfaces,
					render.environment_surface_indices[index],
					struct structure_surface);

				triangles[0] = surface->vertex_indices[0];
				triangles[1] = surface->vertex_indices[1];
				triangles[2] = surface->vertex_indices[2];
				triangles += NUMBER_OF_VERTICES_PER_TRIANGLE;
			}

			rasterizer_dynamic_triangles_unlock(dynamic_triangles_index);
			structure_render_globals.environment_triangles_index = dynamic_triangles_index;
		}
		else if (report_dynamic_structure_triangle_failure)
		{
			error(_error_silent, "unable to allocate dynamic structure triangles.");
			report_dynamic_structure_triangle_failure = FALSE;
		}
	}

	structure_render_globals.environment_geometry_valid =
		structure_render_globals.environment_triangles_index != NONE;

	return TRUE;
}

static void structure_render_ensure_full_environment_triangles(
	void)
{
	if (!environment_triangles_pt_filtered)
	{
		return;
	}

	environment_triangles_pt_filtered = FALSE;
	environment_filtered_surface_count = 0;

	profile_enter(render_structure_build_triangle_arrays_section);

	structure_render_globals.environment_triangles_index =
		structure_render_build_dynamic_triangles(
			render.environment_surface_indices,
			render.environment_surface_count,
			render.environment_surface_flags);

	profile_exit(render_structure_build_triangle_arrays_section);

	structure_render_globals.environment_geometry_valid =
		structure_render_globals.environment_triangles_index != NONE;

	return;
}

void structure_render_preprocess(
	void)
{
	struct structure_bsp *structure_bsp = global_structure_bsp_get();

	environment_triangles_pt_filtered = FALSE;
	environment_filtered_surface_count = 0;

	profile_enter(render_structure_build_triangle_arrays_section);

	if (!structure_render_pt_skip_opaque_triangles() ||
		!structure_render_build_pt_filtered_triangles())
	{
		structure_render_globals.environment_triangles_index =
			structure_render_build_dynamic_triangles(
				render.environment_surface_indices,
				render.environment_surface_count,
				render.environment_surface_flags);

		structure_render_globals.environment_geometry_valid =
			structure_render_globals.environment_triangles_index != NONE;
	}

	profile_exit(render_structure_build_triangle_arrays_section);

	if (debug_leaf_index >= 0 && debug_leaf_index < structure_bsp->leaf_map.leaves.count)
	{
		render_debug_leaf_portals(&structure_bsp->leaf_map, debug_leaf_index);
	}

	if (debug_leaf_portal_index >= 0 && debug_leaf_portal_index < structure_bsp->leaf_map.portals.count)
	{
		render_debug_leaf_portal(&structure_bsp->leaf_map, debug_leaf_portal_index);
	}

	if (debug_leaf_portals)
	{
		long portal_designator_index;

		for (portal_designator_index = 0;
			portal_designator_index < structure_bsp->leaf_map.portals.count;
			portal_designator_index++)
		{
			struct leaf_portal *portal = TAG_BLOCK_GET_ELEMENT(
				&structure_bsp->leaf_map.portals,
				portal_designator_index,
				struct leaf_portal);

			render_debug_leaf_portal(&structure_bsp->leaf_map, portal_designator_index);
		}
	}

	structure_render_globals.fog_offset_valid = FALSE;
	structure_render_globals.fog_offset_vector = *global_zero_vector3d;

	return;
}

void structure_render_lightmaps(
	void)
{
	profile_enter(render_structure_lightmaps_section);

	/* port: after world_ao_prepass_end, compose owns opaque lighting and
	drops lightmap draws (pre-pass draws still run here) */
	if (!halo_world_rt_compose_owned())
	{
		structure_render_ensure_full_environment_triangles();
		if (structure_render_globals.environment_geometry_valid)
		{
			short saved_lightmap_mode = rasterizer_globals.lightmap_mode;

			if (global_structure_bsp_get()->lightmap_group.index == NONE
				&& !rasterizer_globals.lightmap_mode)
			{
				rasterizer_globals.lightmap_mode = _rasterizer_lightmap_mode_no_lightmap;
			}

			rasterizer_environment_lightmaps_begin();

			structure_render_pass(
				render.environment_surface_indices,
				render.environment_surface_count,
				structure_render_globals.environment_triangles_index,
				rasterizer_environment_lightmap_begin,
				rasterizer_environment_lightmap_draw,
				rasterizer_environment_lightmap_end,
				NULL);

			rasterizer_environment_lightmaps_end();

			rasterizer_globals.lightmap_mode = saved_lightmap_mode;
		}
	}

	profile_exit(render_structure_lightmaps_section);

	return;
}

/* port: (structure_render.h) */
boolean structure_render_material_pass = FALSE;
int world_rt_material_pass_on(void); /* port: port/linux/game/world_rt.c */

void structure_render_materials(
	void)
{
	if (!world_rt_material_pass_on())
		return;
	structure_render_material_pass = TRUE;
	structure_render_diffuse_texture();
	structure_render_material_pass = FALSE;
}

void structure_render_diffuse_texture(
	void)
{
	profile_enter(render_structure_diffuse_textures_section);

	/* port: skip classic diffuse texture pass when compose owns opaque
	lighting, while always running the pre-pass structure_render_materials */
	if (!halo_world_rt_compose_owned() || structure_render_material_pass)
	{
		structure_render_ensure_full_environment_triangles();
		if (structure_render_globals.environment_geometry_valid)
		{
			rasterizer_environment_diffuse_textures_begin();

			structure_render_pass(
				render.environment_surface_indices,
				render.environment_surface_count,
				structure_render_globals.environment_triangles_index,
				NULL,
				rasterizer_environment_diffuse_texture_draw,
				NULL,
				NULL);

			rasterizer_environment_diffuse_textures_end();
		}
	}

	profile_exit(render_structure_diffuse_textures_section);

	return;
}

void structure_render_specular_lightmaps(
	void)
{
	/* port: compose owns opaque specular lighting */
	if (!halo_world_rt_compose_owned())
	{
		structure_render_ensure_full_environment_triangles();
		if (structure_render_globals.environment_geometry_valid)
		{
			short saved_lightmap_mode = rasterizer_globals.lightmap_mode;

			if (global_structure_bsp_get()->lightmap_group.index == NONE
				&& !rasterizer_globals.lightmap_mode)
			{
				rasterizer_globals.lightmap_mode = _rasterizer_lightmap_mode_no_lightmap;
			}

			rasterizer_environment_specular_lightmaps_begin();

			structure_render_pass(
				render.environment_surface_indices,
				render.environment_surface_count,
				structure_render_globals.environment_triangles_index,
				rasterizer_environment_specular_lightmap_begin,
				rasterizer_environment_specular_lightmap_draw,
				rasterizer_environment_specular_lightmap_end,
				NULL);

			rasterizer_environment_specular_lightmaps_end();

			rasterizer_globals.lightmap_mode = saved_lightmap_mode;
		}
	}

	return;
}

void structure_render_reflection_lightmap_masks(
	void)
{
	/* port: compose owns opaque reflection masking */
	if (!halo_world_rt_compose_owned())
	{
		structure_render_ensure_full_environment_triangles();
		if (structure_render_globals.environment_geometry_valid)
		{
			rasterizer_environment_reflection_lightmap_masks_begin();

			structure_render_pass(
				render.environment_surface_indices,
				render.environment_surface_count,
				structure_render_globals.environment_triangles_index,
				rasterizer_environment_reflection_lightmap_mask_begin,
				rasterizer_environment_reflection_lightmap_mask_draw,
				rasterizer_environment_reflection_lightmap_mask_end,
				NULL);

			rasterizer_environment_reflection_lightmap_masks_end();
		}
	}

	return;
}

void structure_render_reflection_mirrors(
	void)
{
	/* port: compose owns opaque structure reflections including dynamic mirrors */
	if (!halo_world_rt_compose_owned())
	{
		structure_render_ensure_full_environment_triangles();
		if (structure_render_globals.environment_geometry_valid)
		{
			rasterizer_environment_reflection_mirrors_begin();

			structure_render_pass(
				render.environment_surface_indices,
				render.environment_surface_count,
				structure_render_globals.environment_triangles_index,
				NULL,
				rasterizer_environment_reflection_mirror_draw,
				NULL,
				NULL);

			rasterizer_environment_reflection_mirrors_end();
		}
	}

	return;
}

void structure_render_reflections(
	void)
{
	profile_enter(render_structure_reflections_section);

	/* port: compose owns opaque structure reflections */
	if (!halo_world_rt_compose_owned())
	{
		structure_render_ensure_full_environment_triangles();
		if (structure_render_globals.environment_geometry_valid)
		{
			rasterizer_environment_reflections_begin();

			structure_render_pass(
				render.environment_surface_indices,
				render.environment_surface_count,
				structure_render_globals.environment_triangles_index,
				NULL,
				rasterizer_environment_reflection_draw,
				NULL,
				NULL);

			rasterizer_environment_reflections_end();
		}
	}

	profile_exit(render_structure_reflections_section);

	return;
}

void structure_render_transparent_geometry(
	void)
{
	profile_enter(render_structure_transparent_geometry_section);

	if (structure_render_globals.environment_geometry_valid)
	{
		long surface_count = environment_triangles_pt_filtered ?
			environment_filtered_surface_count :
			render.environment_surface_count;

		rasterizer_environment_transparent_geometry_begin();

		structure_render_pass(
			render.environment_surface_indices,
			surface_count,
			structure_render_globals.environment_triangles_index,
			NULL,
			NULL,
			NULL,
			rasterizer_environment_transparent_geometry_submit);

		rasterizer_environment_transparent_geometry_end();
	}

	profile_exit(render_structure_transparent_geometry_section);

	return;
}

void structure_render_fog(
	void)
{
	profile_enter(render_structure_fog_section);

	/* port: compose applies fog from xgpu_backend_fog (including
	atmosphere-dominant eye share in planar[2]); classic structure fog pass
	would be dropped by fog_pass_take on the host */
	if (!halo_world_rt_compose_owned())
	{
		structure_render_ensure_full_environment_triangles();
		if (structure_render_globals.environment_geometry_valid)
		{
			rasterizer_environment_fog_begin();

			structure_render_pass(
				render.environment_surface_indices,
				render.environment_surface_count,
				structure_render_globals.environment_triangles_index,
				NULL,
				rasterizer_environment_fog_draw,
				NULL,
				NULL);

			rasterizer_environment_fog_end();
		}
	}

	profile_exit(render_structure_fog_section);

	return;
}

/* port: when RT/PT compose owns the fog screen, xgpu_vulkan_stream.c's
fog_screen_take() only needs one depth-ramp draw to read the ramp uniforms;
emit the first visible opaque BSP chunk without walking the whole BSP */
static void structure_render_fog_screen_probe(
	long *surface_indices,
	long surface_count,
	long dynamic_triangles_index)
{
	struct structure_bsp *structure_bsp = global_structure_bsp_get();
	long *surface_index_cursor = surface_indices;
	long *surface_index_end = surface_indices + surface_count;
	long first_triangle_index = 0;
	short lightmap_index;

	for (lightmap_index = 0;
		lightmap_index < structure_bsp->lightmaps.count;
		lightmap_index++)
	{
		struct structure_lightmap *lightmap;
		struct structure_material *last_material;
		short material_index;

		if (surface_index_cursor >= surface_index_end)
		{
			break;
		}

		lightmap = TAG_BLOCK_GET_ELEMENT(
			&structure_bsp->lightmaps,
			lightmap_index,
			struct structure_lightmap);
		last_material = TAG_BLOCK_GET_ELEMENT(
			&lightmap->materials,
			lightmap->materials.count - 1,
			struct structure_material);

		if (*surface_index_cursor >= last_material->first_surface_index + last_material->surface_count)
		{
			continue;
		}

		for (material_index = 0;
			material_index < lightmap->materials.count;
			material_index++)
		{
			struct structure_material *material;
			struct shader *shader;
			long *chunk_start;
			long chunk_count;

			if (surface_index_cursor >= surface_index_end)
			{
				break;
			}

			material = TAG_BLOCK_GET_ELEMENT(
				&lightmap->materials,
				material_index,
				struct structure_material);

			if (*surface_index_cursor >= material->first_surface_index + material->surface_count)
			{
				continue;
			}

			chunk_start = surface_index_cursor;
			shader = shader_definition_get(material->shader.index);

			do
			{
				surface_index_cursor++;
			}
			while (surface_index_cursor < surface_index_end
				&& *surface_index_cursor < material->first_surface_index + material->surface_count);

			chunk_count = surface_index_cursor - chunk_start;

			if (chunk_count > 0 &&
				breakable_surface_extant(material->breakable_surface_index) &&
				!shader_type_is_transparent(shader->base.type))
			{
				rasterizer_environment_fog_screen_draw(
					shader,
					material->permutation_index,
					dynamic_triangles_index,
					first_triangle_index,
					chunk_count,
					&material->vertices);
				return;
			}

			first_triangle_index += chunk_count;
		}
	}

	return;
}

void structure_render_fog_screen(
	void)
{
	if (structure_render_globals.environment_geometry_valid ||
		environment_triangles_pt_filtered)
	{
		int draw_mode;

		rasterizer_environment_fog_screen_begin(FALSE);

		draw_mode = rasterizer_environment_fog_screen_draws_environment();
		if (draw_mode == 2)
		{
			if (!structure_render_globals.environment_geometry_valid)
			{
				structure_render_ensure_full_environment_triangles();
			}
			if (structure_render_globals.environment_geometry_valid)
			{
				structure_render_fog_screen_probe(
					render.environment_surface_indices,
					environment_triangles_pt_filtered ?
						environment_filtered_surface_count :
						render.environment_surface_count,
					structure_render_globals.environment_triangles_index);
			}
		}
		else if (draw_mode)
		{
			structure_render_ensure_full_environment_triangles();
			if (structure_render_globals.environment_geometry_valid)
			{
				structure_render_pass(
					render.environment_surface_indices,
					render.environment_surface_count,
					structure_render_globals.environment_triangles_index,
					NULL,
					rasterizer_environment_fog_screen_draw,
					NULL,
					NULL);
			}
		}

		rasterizer_environment_fog_screen_end();

		rasterizer_environment_fog_screen_begin(TRUE);

		draw_mode = rasterizer_environment_fog_screen_draws_environment();
		if (draw_mode == 2)
		{
			if (!structure_render_globals.environment_geometry_valid)
			{
				structure_render_ensure_full_environment_triangles();
			}
			if (structure_render_globals.environment_geometry_valid)
			{
				structure_render_fog_screen_probe(
					render.environment_surface_indices,
					environment_triangles_pt_filtered ?
						environment_filtered_surface_count :
						render.environment_surface_count,
					structure_render_globals.environment_triangles_index);
			}
		}
		else if (draw_mode)
		{
			structure_render_ensure_full_environment_triangles();
			if (structure_render_globals.environment_geometry_valid)
			{
				structure_render_pass(
					render.environment_surface_indices,
					render.environment_surface_count,
					structure_render_globals.environment_triangles_index,
					NULL,
					rasterizer_environment_fog_screen_draw,
					NULL,
					NULL);
			}
		}

		rasterizer_environment_fog_screen_end();
	}

	return;
}

void structure_render_specular_light(
	long rasterizer_light_index,
	real_point3d const *bounding_sphere_center,
	real bounding_sphere_radius,
	short cluster_count,
	short *cluster_indices)
{
	long surface_indices[MAXIMUM_LOCALLY_RENDERED_SURFACES];
	long *environment_surface_indices = surface_indices;
	long environment_surface_count;
	long environment_triangles_index;

	profile_enter(render_structure_specular_lights_section);

	if (cluster_indices)
	{
		environment_surface_count = structure_visibility_build_surfaces(
			surface_indices,
			MAXIMUM_LOCALLY_RENDERED_SURFACES,
			bounding_sphere_center,
			bounding_sphere_radius,
			NULL,
			0,
			NULL,
			cluster_count,
			cluster_indices);
		environment_triangles_index = structure_render_build_dynamic_triangles(
			surface_indices,
			environment_surface_count,
			NULL);
	}
	else
	{
		structure_render_ensure_full_environment_triangles();
		environment_triangles_index = structure_render_globals.environment_triangles_index;
		environment_surface_count = render.environment_surface_count;
		environment_surface_indices = render.environment_surface_indices;
	}

	if (environment_triangles_index != NONE)
	{
		profile_enter(render_structure_specular_lights_draw_section);

		rasterizer_environment_specular_light_begin(rasterizer_light_index);

		structure_render_pass(
			environment_surface_indices,
			environment_surface_count,
			environment_triangles_index,
			NULL,
			rasterizer_environment_specular_light_draw,
			NULL,
			NULL);

		rasterizer_environment_specular_light_end();

		if (cluster_indices)
		{
			rasterizer_dynamic_triangles_delete(environment_triangles_index);
		}

		profile_exit(render_structure_specular_lights_draw_section);
	}

	profile_exit(render_structure_specular_lights_section);

	return;
}

void structure_render_diffuse_light(
	long rasterizer_light_index,
	real_point3d const *bounding_sphere_center,
	real bounding_sphere_radius,
	short cluster_count,
	short *cluster_indices)
{
	long surface_indices[MAXIMUM_LOCALLY_RENDERED_SURFACES];
	long *environment_surface_indices = surface_indices;
	long environment_surface_count;
	long environment_triangles_index;

	profile_enter(render_structure_diffuse_lights_section);

	if (cluster_indices)
	{
		environment_surface_count = structure_visibility_build_surfaces(
			surface_indices,
			MAXIMUM_LOCALLY_RENDERED_SURFACES,
			bounding_sphere_center,
			bounding_sphere_radius,
			NULL,
			0,
			NULL,
			cluster_count,
			cluster_indices);
		environment_triangles_index = structure_render_build_dynamic_triangles(
			surface_indices,
			environment_surface_count,
			NULL);
	}
	else
	{
		structure_render_ensure_full_environment_triangles();
		environment_triangles_index = structure_render_globals.environment_triangles_index;
		environment_surface_count = render.environment_surface_count;
		environment_surface_indices = render.environment_surface_indices;
	}

	if (environment_triangles_index != NONE)
	{
		profile_enter(render_structure_diffuse_lights_draw_section);

		rasterizer_environment_diffuse_light_begin(rasterizer_light_index);

		structure_render_pass(
			environment_surface_indices,
			environment_surface_count,
			environment_triangles_index,
			NULL,
			rasterizer_environment_diffuse_light_draw,
			NULL,
			NULL);

		if (cluster_indices)
		{
			rasterizer_dynamic_triangles_delete(environment_triangles_index);
		}

		rasterizer_environment_diffuse_light_end();

		profile_exit(render_structure_diffuse_lights_draw_section);
	}

	profile_exit(render_structure_diffuse_lights_section);

	return;
}

void structure_render_shadow(
	real_point3d const *bounding_sphere_center,
	real bounding_sphere_radius,
	real_rectangle3d const *bounding_box,
	short bounding_surface_count,
	real_plane3d const *bounding_surfaces)
{
	long surface_indices[MAXIMUM_LOCALLY_RENDERED_SURFACES];
	long surface_count;
	long dynamic_triangles_index;

	profile_enter(render_structure_shadows_section);

	/* port: a map's first frame's shadows cast on every material's
	surfaces, those the window draws (port/linux/game/render_enumerate.c) */
	if (render_enumerating)
	{
		structure_render_ensure_full_environment_triangles();
		if (structure_render_globals.environment_triangles_index != NONE)
		{
			structure_render_pass(
				render.environment_surface_indices,
				render.environment_surface_count,
				structure_render_globals.environment_triangles_index,
				NULL,
				rasterizer_environment_shadow_draw,
				NULL,
				NULL);
		}
		profile_exit(render_structure_shadows_section);
		return;
	}

	/* port: the surfaces kept for the shadow's
	place (structure_render_shadow_receivers) */
	surface_count = structure_render_shadow_receivers(
		surface_indices,
		bounding_sphere_center,
		bounding_sphere_radius,
		bounding_box,
		bounding_surface_count,
		bounding_surfaces);
	if (surface_count < 0)
	{
		surface_count = structure_visibility_build_surfaces(
			surface_indices,
			MAXIMUM_LOCALLY_RENDERED_SURFACES,
			bounding_sphere_center,
			bounding_sphere_radius,
			bounding_box,
			bounding_surface_count,
			bounding_surfaces,
			0,
			NULL);
	}

	dynamic_triangles_index = structure_render_build_dynamic_triangles(
		surface_indices,
		surface_count,
		NULL);

	if (dynamic_triangles_index != NONE)
	{
		profile_enter(render_structure_shadows_draw_section);

		structure_render_pass(
			surface_indices,
			surface_count,
			dynamic_triangles_index,
			NULL,
			rasterizer_environment_shadow_draw,
			NULL,
			NULL);

		rasterizer_dynamic_triangles_delete(dynamic_triangles_index);

		profile_exit(render_structure_shadows_draw_section);
	}

	profile_exit(render_structure_shadows_section);

	return;
}
