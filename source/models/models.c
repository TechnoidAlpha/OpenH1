/*
MODELS.C

symbols in this file:
00112DB0 0430:
	_render_model_parts (0000)
001131E0 0110:
	_model_interpolate_node_orientations (0000)
001132F0 0090:
	_model_get_node_orientations (0000)
00113380 0140:
	_model_get_node_matrices (0000)
001134C0 0110:
	_model_node_matrices_from_orientations (0000)
001135D0 00a0:
	_model_find_marker (0000)
00113670 0030:
	_model_get_default_inverse_matrix (0000)
001136A0 0070:
	_model_find_node (0000)
00113710 0010:
	_model_geometry_part_build_tangent_matrices (0000)
00113720 0860:
	_render_model (0000)
00113F80 01d0:
	_model_get_marker_by_name (0000)
00114150 0070:
	_model_build_tangent_matrices (0000)
0027F98C 000d:
	??_C@_0N@PBHIAIOK@render_model?$AA@ (0000)
0027F9A0 0061:
	??_C@_0GB@CAHPCM@part?9?$DOcentroid_secondary_node_in@ (0000)
0027FA08 005d:
	??_C@_0FN@MLJHGCND@part?9?$DOcentroid_primary_node_inde@ (0000)
0027FA68 002c:
	??_C@_0CM@MBIKHGBC@?$CBTEST_FLAG?$CIflags?0?5_render_model_@ (0000)
0027FA94 001f:
	??_C@_0BP@PJEILNMK@c?3?2halo?2SOURCE?2models?2models?4c?$AA@ (0000)
0027FAB4 001e:
	??_C@_0BO@FFDGBNA@node?9?$DOparent_node_index?$CB?$DNNONE?$AA@ (0000)
0027FAD8 0064:
	??_C@_0GE@EAOMEKOC@?$CIactual_detail_level_index?5?$DO?$DN?50?$CJ@ (0000)
0027FB3C 001e:
	??_C@_0BO@INPHBEBB@actual_detail_level_index?5?$DO?50?$AA@ (0000)
0027FB60 0060:
	??_C@_0GA@CEBIGMGH@geometry_detail_level_index?$DO?$DN0?5?$CG@ (0000)
0027FBC0 0009:
	??_C@_08OEDKDIOB@lighting?$AA@ (0000)
0027FBD0 0073:
	??_C@_0HD@NKPBNIND@object_marker?9?$DOnode_index?$DO?$DN0?5?$CG?$CG?5@ (0000)
0027FC44 0008:
	??_C@_07LGFKJAB@markers?$AA@ (0000)
0027FC4C 000e:
	??_C@_0O@BKFGBDDJ@node_matrices?$AA@ (0000)
0030A390 05f8:
	_render_model_section (0000)
00456650 0088:
	_default_function_values (0000)
	_default_render_model_change_colors (0000)
	_default_render_model_effect (0000)
	_default_render_model_region_permutation_indices (0000)
*/

/* ---------- headers */

#include "cseries.h"
#include "cseries/errors.h"
#include "cseries/profile.h"
#include "models.h"

#include "model_definitions.h"

#include "game/game.h"
#include "math/real_math.h"
#include "objects/objects.h"
#include "rasterizer/rasterizer.h"
#include "rasterizer/rasterizer_geometry.h"
#include "render/render.h"
#include "render/render_debug.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "shaders/shader_definitions.h"
#include "shaders/shaders.h"
#include "rasterizer/rasterizer_console_vars.h"
#include "rasterizer/rasterizer_model_types.h"
/* port: model tags and static enclosure recognition at map initialization. */
#include "cache/cache_files.h"
#include "rasterizer/rasterizer_transparent_geometry.h"
#include "model_detail.h" /* port: port/linux/game/model_detail.c */
#include "motion_vectors.h" /* port: port/linux/game/motion_vectors.c */

/* ---------- constants */

enum
{
	NUMBER_OF_DETAIL_LEVELS_PER_MODEL = 5,
	CORTANA_MODEL_NODE_LIST_CHECKSUM = 124371095,
};

enum
{
	_scenario_cortana_hack_bit = 0,
	_scenario_demo_ui_bit,
	NUMBER_OF_SCENARIO_FLAGS
};

enum
{
	_rasterizer_geometry_no_sort_bit = 0,
	_rasterizer_geometry_no_queue_bit,
	_rasterizer_geometry_no_fog_bit,
	_rasterizer_geometry_no_zbuffer_bit,
	_rasterizer_geometry_sky_bit,
	_rasterizer_geometry_viewspace_bit,
	_rasterizer_geometry_atmospheric_fog_but_no_planar_fog_bit,
	_rasterizer_geometry_first_person_bit,
	_rasterizer_geometry_parts_define_local_nodes_bit,
	NUMBER_OF_RASTERIZER_GEOMETRY_FLAGS
};

enum
{
	_render_model_immediate_bit = 0,
	_render_model_shadow_bit,
	_render_model_no_planar_fog_bit,
	_render_model_first_person_bit,
	NUMBER_OF_RENDER_MODEL_FLAGS
};

enum
{
	_render_model_pass_solid = 0,
	_render_model_pass_decal,
	_render_model_pass_transparent,
	NUMBER_OF_RENDER_MODEL_PASSES
};

enum
{
	_model_geometry_part_stripped_bit = 0,
	_model_geometry_part_local_nodes_bit,
	NUMBER_OF_MODEL_GEOMETRY_PART_FLAGS
};

enum
{
	_shader_type_screen = 0,
	_shader_type_effect,
	_shader_type_decal,
	_shader_type_environment,
	_shader_type_model,
	_shader_type_transparent_generic,
	_shader_type_transparent_chicago,
	_shader_type_transparent_water,
	_shader_type_transparent_glass,
	_shader_type_transparent_meter,
	_shader_type_transparent_plasma,
	NUMBER_OF_SHADER_TYPES
};

enum
{
	_shader_model_detail_after_reflection_bit = 0,
	_shader_model_two_sided_bit,
	_shader_model_not_alpha_tested_bit,
	_shader_model_alpha_blended_decal_bit,
	_shader_model_true_atmospheric_fog_bit,
	_shader_model_nocull_two_sided_bit,
	NUMBER_OF_SHADER_MODEL_FLAGS
};

/* ---------- macros */

/* ---------- structures */

struct model_shader_reference
{
	struct tag_reference shader;
	short permutation_index;
	word pad;
	long unused[3];
};

struct model_geometry
{
	byte reserved[0x24];
	struct tag_block parts;
};

struct model_geometry_part
{
	unsigned long flags;
	short shader_index;
	char previous_part_index;
	char next_part_index;
	short centroid_primary_node_index;
	short centroid_secondary_node_index;
	real centroid_primary_node_weight;
	real centroid_secondary_node_weight;
	real_point3d centroid;
	struct tag_block uncompressed_vertices;
	struct tag_block compressed_vertices;
	struct tag_block triangles;
	struct triangle_buffer triangle_buffer;
	struct vertex_buffer vertex_buffer;
};

typedef char verify_model_shader_reference_size[sizeof(struct model_shader_reference) == 0x20 ? 1 : -1];
typedef char verify_model_geometry_part_size[sizeof(struct model_geometry_part) == 0x68 ? 1 : -1];

struct shader_model_definition
{
	struct shader shader;
	word flags;
	short type;
	byte reserved_before_translucency[0xC];
	real translucency;
};

struct render_sort_filth
{
	short *previous_group_presorted_index_reference;
	short *next_group_presorted_index_reference;
	short group_index;
	short next_part_index;
	short part_index;
	word pad;
};

typedef char verify_render_model_effect_size[sizeof(struct render_model_effect) == 0x28 ? 1 : -1];
typedef char verify_rasterizer_model_begin_parameters_size[sizeof(struct rasterizer_model_begin_parameters) == 0xCC ? 1 : -1];

/* ---------- prototypes */

#include "rasterizer/rasterizer_models.h"

static void render_model_parts(
	struct model const *model,
	char const *region_permutation_indices,
	short region_permutation_count,
	struct render_skinning const *skinning,
	long object_index,
	short geometry_detail_level_index,
	short detail_rules, /* port: model_detail_rules */
	short forced_shader_permutation_index,
	long flags);
static void model_geometry_part_build_tangent_matrices(
	struct model_geometry_part *part);
static void model_data_error(
	struct model const *model,
	char const *problem);
static short model_find_marker_search(
	long model_index,
	char const *name);

#ifdef HALO_VR
/* port/linux/game/vr_scope.c */
boolean vr_scope_hides_part(long object_index, long shader_index);
#endif

/* ---------- globals */

extern boolean rasterizer_model_cortana_hack;

extern boolean render_model_nodes;
extern boolean render_model_markers;
extern boolean render_model_vertex_counts;
extern boolean render_model_index_counts;
extern boolean render_model_no_geometry;

static real default_function_values[MAXIMUM_FUNCTION_VALUES_PER_MODEL] = { 0 };
static real_rgb_color default_render_model_change_colors[MAXIMUM_CHANGE_COLORS_PER_MODEL] = { 0 };
static struct render_model_effect default_render_model_effect = { 0 };
static char default_render_model_region_permutation_indices[MAXIMUM_REGIONS_PER_MODEL] = { 0 };

static struct profile_section render_model_section = { "render_model", NONE, TRUE };

/* port: Each name looked up in a model's markers is kept with what the
game's search found for it (model_find_marker_search), so that the next
lookup of that name compares it once instead of searching again: the
effects, lights and attachments of the objects look their markers up by
name each tick. What is kept is the search's own answer, so a model whose
markers are out of order or named twice answers as it did, and a name it
doesn't find is kept as not found. A name is kept as it was asked (its
case too), with the model and the markers block it was found in; a map's
tags don't change while it plays, and a new map forgets them all
(model_port_markers_forget). A name of 32 characters or more is searched
for each time. Not in the game state. */
enum
{
	MODEL_PORT_MARKER_CACHE_SIZE = 1024,
	MODEL_PORT_MARKER_NAME_WORDS = 8,
};

struct model_port_marker_entry
{
	unsigned long generation;
	long model_index;
	void const *markers;
	long marker_count;
	unsigned long name[MODEL_PORT_MARKER_NAME_WORDS];
	short marker_index;
};

static struct model_port_marker_entry model_port_marker_cache[MODEL_PORT_MARKER_CACHE_SIZE];
static unsigned long model_port_marker_generation = 1;

/* port: per-model cache of whether any shader on the model reads classic
struct render_lighting under pure PT (transparent shaders, alpha-blended model
decals, Cortana, or any non-opaque shader type); invalidated alongside
model_port_marker_cache by model_port_markers_forget on map load/unload */
enum
{
	MODEL_PORT_LIGHTING_CACHE_SIZE = 256,
};

struct model_port_lighting_entry
{
	unsigned long generation;
	long model_index;
	boolean needs_classic_lighting;
};

static struct model_port_lighting_entry model_port_lighting_cache[MODEL_PORT_LIGHTING_CACHE_SIZE];
#ifdef HALO_PORT_CACHE_CHECK
static unsigned long model_port_marker_checked;
static unsigned long model_port_marker_asked;
#endif

/* ---------- private code */

/* port: a part the walk of the solid pass found for the decal or the
transparent pass, kept in the order walked so that the later passes draw
the same parts in the same order without walking the model again
(render_model_parts) */
struct render_model_part_found
{
	struct model_geometry_part *part;
	struct shader *shader;
	long shader_tag_index;
	short permutation_index;
	short part_index;
	boolean transparent;
};

enum
{
	/* (a model's decal and transparent parts; more than this and the
	passes walk the model each, as the game does) */
	RENDER_MODEL_PARTS_FOUND_MAXIMUM = 256,
};

struct render_model_parts_found
{
	short count;
	boolean overflow;
	struct render_model_part_found parts[RENDER_MODEL_PARTS_FOUND_MAXIMUM];
};

static void render_model_part_decal_draw(
	struct shader *shader,
	short permutation_index,
	struct model_geometry_part *part,
	long flags)
{
	match_assert("c:\\halo\\SOURCE\\models\\models.c", 491, !TEST_FLAG(flags, _render_model_shadow_bit));

	rasterizer_model_draw(
		shader,
		permutation_index,
		&part->triangle_buffer,
		NONE,
		part->triangle_buffer.count,
		&part->vertex_buffer,
		NONE);
}

static void render_model_part_transparent_submit(
	struct model const *model,
	struct render_skinning const *skinning,
	struct shader *shader,
	short permutation_index,
	struct model_geometry_part *part,
	short part_index,
	long flags,
	struct render_sort_filth *sort_filth,
	short *sort_filth_count)
{
	boolean immediate = TEST_FLAG(flags, _render_model_immediate_bit);
	real_point3d centroid;
	/* port: the root's matrix for a node the model
	doesn't have (a map's index) */
	short centroid_node_index = VALID_INDEX(part->centroid_primary_node_index, skinning->node_matrix_count) ?
		part->centroid_primary_node_index :
		0;

	match_assert("c:\\halo\\SOURCE\\models\\models.c", 442, !TEST_FLAG(flags, _render_model_shadow_bit));
	match_assert(
		"c:\\halo\\SOURCE\\models\\models.c",
		445,
		part->centroid_primary_node_index>=0 && part->centroid_primary_node_index<model->nodes.count);
	match_assert(
		"c:\\halo\\SOURCE\\models\\models.c",
		446,
		part->centroid_secondary_node_index>=0 && part->centroid_secondary_node_index<model->nodes.count);

	matrix4x3_transform_point(
		&skinning->node_matrices[centroid_node_index],
		&part->centroid,
		&centroid);
	rasterizer_model_transparent_geometry_submit(
		shader,
		permutation_index,
		&part->triangle_buffer,
		NONE,
		part->triangle_buffer.count,
		&part->vertex_buffer,
		NONE,
		&centroid,
		/* port: no sort record once all of sort_filth is
		used (it wrote one past it) */
		*sort_filth_count<MAXIMUM_PARTS_PER_MODEL_GEOMETRY ? &sort_filth[*sort_filth_count] : NULL);

	if (*sort_filth_count<MAXIMUM_PARTS_PER_MODEL_GEOMETRY &&
		sort_filth[*sort_filth_count].group_index!=NONE &&
		!immediate &&
		/* port: part zero can head a link
		(models_fix_transparent_part_links); no stock
		model's part has a previous part of 0 */
		(part->next_part_index>0 || part->previous_part_index>=0))
	{
		sort_filth[*sort_filth_count].part_index = part_index;
		sort_filth[*sort_filth_count].next_part_index = part->next_part_index;
		(*sort_filth_count)++;
	}
}

static void render_model_sort_filth_link(
	struct render_sort_filth *sort_filth,
	short sort_filth_count)
{
	short i, j;

	for (i = 0; i<sort_filth_count; i++)
	{
		for (j = 0; j<sort_filth_count; j++)
		{
			if (sort_filth[i].next_part_index==sort_filth[j].part_index && sort_filth[i].next_part_index>0)
			{
				*sort_filth[i].next_group_presorted_index_reference = sort_filth[j].group_index;
				*sort_filth[j].previous_group_presorted_index_reference = sort_filth[i].group_index;
				break;
			}
		}
	}
}

/* port: one pass's walk of the model's parts; the solid pass's, given
found, also keeps the decal and transparent parts it walks past for the
later passes (*last_shader_tag_index: the last part's shader walked) */
static void render_model_parts_walk(
	struct model const *model,
	char const *region_permutation_indices,
	short region_permutation_count,
	struct render_skinning const *skinning,
	long object_index,
	short geometry_detail_level_index,
	short detail_rules,
	short forced_shader_permutation_index,
	long flags,
	short pass,
	struct render_model_parts_found *found,
	long *last_shader_tag_index)
{
	struct render_sort_filth sort_filth[MAXIMUM_PARTS_PER_MODEL_GEOMETRY];
	short sort_filth_count = 0;
	short region_index;
	/* port: no more regions than the permutations passed in hold: an
	object's MAXIMUM_REGIONS_PER_OBJECT, or the default's
	MAXIMUM_REGIONS_PER_MODEL (a map's count; retail models have 8 at
	most) */
	short region_count = (short)MIN(model->regions.count, region_permutation_count);

	for (region_index = 0; region_index<region_count; region_index++)
	{
		struct model_region *region = TAG_BLOCK_GET_ELEMENT(&model->regions, region_index, struct model_region);
		char permutation_index = region_permutation_indices[region_index];

		if (permutation_index!=NONE)
		{
			struct model_region_permutation *permutation;
			short geometry_index;

			/* port: a permutation the region has, and a geometry the model
			has (a map's indices); a bad one draws nothing */
			if (!VALID_INDEX(permutation_index, region->permutations.count))
			{
				model_data_error(model, "region permutation");
				continue;
			}
			permutation = TAG_BLOCK_GET_ELEMENT(
				&region->permutations,
				permutation_index,
				struct model_region_permutation);
			/* port: the level display.model_detail chooses for the permutation
			(port/linux/game/model_detail.c): stock, the model's */
			geometry_index = model_detail_geometry_index(model, permutation, geometry_detail_level_index, detail_rules);
			if (geometry_index!=NONE && !VALID_INDEX(geometry_index, model->geometries.count))
			{
				model_data_error(model, "geometry");
				continue;
			}

			if (!render_model_no_geometry && geometry_index!=NONE)
			{
				struct model_geometry *geometry = TAG_BLOCK_GET_ELEMENT(&model->geometries, geometry_index, struct model_geometry);
				short part_index;

				for (part_index = 0; part_index<geometry->parts.count; part_index++)
				{
					struct model_geometry_part *part = TAG_BLOCK_GET_ELEMENT(&geometry->parts, part_index, struct model_geometry_part);
					struct model_shader_reference *shader_reference;
					struct shader *shader;
					short shader_permutation_index;

					/* port: a shader the model has (a map's index); a part
					without one isn't drawn */
					if (!VALID_INDEX(part->shader_index, model->shaders.count))
					{
						model_data_error(model, "shader");
						continue;
					}
					shader_reference = TAG_BLOCK_GET_ELEMENT(
						&model->shaders,
						part->shader_index,
						struct model_shader_reference);
					shader = shader_definition_get(shader_reference->shader.index);
					render_marks_model_shader(shader_reference->shader.index); /* port: debug.render_marks */
					*last_shader_tag_index = shader_reference->shader.index;
#ifdef HALO_VR
					/* port: not the display on the back of a scope raised
					to the eye in the VR mode (port/linux/game/vr_scope.c) */
					if (vr_scope_hides_part(object_index, shader_reference->shader.index))
						continue;
#endif
					shader_permutation_index = forced_shader_permutation_index ? forced_shader_permutation_index : shader_reference->permutation_index;

					if (shader_type_is_valid_for_model(shader->base.type) &&
						!TEST_FLAG(part->flags, _model_geometry_part_stripped_bit))
					{
						boolean transparent = shader_type_is_transparent(shader->base.type);
						boolean decal = !transparent && shader->base.type==_shader_type_model &&
							TEST_FLAG(((struct shader_model_definition *)shader_get_and_verify_type(shader, _shader_type_model))->flags, _shader_model_alpha_blended_decal_bit);

						if (transparent || decal)
						{
							if (found)
							{
								/* (kept for the passes after) */
								if (found->count<RENDER_MODEL_PARTS_FOUND_MAXIMUM)
								{
									struct render_model_part_found *entry = &found->parts[found->count++];

									entry->part = part;
									entry->shader = shader;
									entry->shader_tag_index = shader_reference->shader.index;
									entry->permutation_index = shader_permutation_index;
									entry->part_index = part_index;
									entry->transparent = transparent;
								}
								else
								{
									found->overflow = TRUE;
								}
							}
							else if (transparent && pass==_render_model_pass_transparent)
							{
								render_model_part_transparent_submit(model, skinning, shader, shader_permutation_index,
									part, part_index, flags, sort_filth, &sort_filth_count);
							}
							else if (decal && pass==_render_model_pass_decal)
							{
								render_model_part_decal_draw(shader, shader_permutation_index, part, flags);
							}
						}
						else if (pass==_render_model_pass_solid)
						{
							if (TEST_FLAG(flags, _render_model_shadow_bit))
							{
								rasterizer_environment_shadow_model_draw(
									shader,
									shader_permutation_index,
									&part->triangle_buffer,
									&part->vertex_buffer);
							}
							else
							{
								rasterizer_model_draw(
									shader,
									shader_permutation_index,
									&part->triangle_buffer,
									NONE,
									part->triangle_buffer.count,
									&part->vertex_buffer,
									NONE);
								rasterizer_debug_model_vertices(object_index, skinning, part);
							}
						}
					}
				}
			}
		}
	}

	render_model_sort_filth_link(sort_filth, sort_filth_count);
}

/* port: the solid pass walks the model's regions, permutations, levels and
parts once and keeps the decal and transparent parts it passes, which the
later passes draw in the order the game's own walk of each would (each walk
looks the same tags up, and draws nothing of the other passes'); a model
with more than RENDER_MODEL_PARTS_FOUND_MAXIMUM of them is walked again for
each pass */
static void render_model_parts(
	struct model const *model,
	char const *region_permutation_indices,
	short region_permutation_count,
	struct render_skinning const *skinning,
	long object_index,
	short geometry_detail_level_index,
	short detail_rules, /* port: model_detail_rules */
	short forced_shader_permutation_index,
	long flags)
{
	/* port: display.ambient_occlusion "world"'s pre-pass draws the opaque
	parts alone, the transparent ones queued by the window's own draw
	(render_world_ao_prepass) */
	short last_pass = TEST_FLAG(flags, _render_model_shadow_bit) ? _render_model_pass_solid :
		render_world_ao_prepass ? _render_model_pass_decal : _render_model_pass_transparent;
	struct render_model_parts_found found;
	long last_shader_tag_index = NONE;
	short pass;
	short index;

	found.count = 0;
	found.overflow = FALSE;
	render_model_parts_walk(model, region_permutation_indices, region_permutation_count, skinning, object_index,
		geometry_detail_level_index, detail_rules, forced_shader_permutation_index, flags,
		_render_model_pass_solid, last_pass>_render_model_pass_solid ? &found : NULL, &last_shader_tag_index);
	if (last_pass==_render_model_pass_solid || found.count==0)
		return;
	if (found.overflow)
	{
		for (pass = _render_model_pass_decal; pass<=last_pass; pass++)
		{
			render_model_parts_walk(model, region_permutation_indices, region_permutation_count, skinning, object_index,
				geometry_detail_level_index, detail_rules, forced_shader_permutation_index, flags,
				pass, NULL, &last_shader_tag_index);
		}
		return;
	}
	for (index = 0; index<found.count; index++)
	{
		struct render_model_part_found *entry = &found.parts[index];

		if (!entry->transparent)
		{
			render_marks_model_shader(entry->shader_tag_index); /* port: debug.render_marks */
			render_model_part_decal_draw(entry->shader, entry->permutation_index, entry->part, flags);
		}
	}
	if (last_pass>=_render_model_pass_transparent)
	{
		struct render_sort_filth sort_filth[MAXIMUM_PARTS_PER_MODEL_GEOMETRY];
		short sort_filth_count = 0;

		for (index = 0; index<found.count; index++)
		{
			struct render_model_part_found *entry = &found.parts[index];

			if (entry->transparent)
			{
				render_marks_model_shader(entry->shader_tag_index); /* port: debug.render_marks */
				render_model_part_transparent_submit(model, skinning, entry->shader, entry->permutation_index,
					entry->part, entry->part_index, flags, sort_filth, &sort_filth_count);
			}
		}
		render_model_sort_filth_link(sort_filth, sort_filth_count);
	}
	/* (the shader the game's last walk ended on: debug.render_marks's) */
	render_marks_model_shader(last_shader_tag_index);
}

/* ---------- public code */

/* port: a pickup's energy inside its two-sided glass shell is drawn before
the shell with the engine's own part links (render_model_parts), as Halo CE
Restored's tags link them, so that the centroid sort cannot put it after the
glass; models with links of their own, skinned ones and those with other
transparent parts are left as they are */
static void model_geometry_fix_transparent_part_links(
	struct model const *model, struct model_geometry *geometry)
{
	short i, glass = NONE, energy = NONE, transparent_count = 0;
	struct model_geometry_part *parts = geometry->parts.address;

	if (model->nodes.count != 1 || geometry->parts.count < 2 ||
		geometry->parts.count > MAXIMUM_PARTS_PER_MODEL_GEOMETRY || !parts)
	{
		return;
	}
	for (i = 0; i < geometry->parts.count; ++i)
	{
		struct shader *shader;
		struct model_shader_reference const *reference;

		if (parts[i].flags || parts[i].previous_part_index != NONE || parts[i].next_part_index != NONE ||
			!VALID_INDEX(parts[i].shader_index, model->shaders.count))
		{
			return;
		}
		reference = TAG_BLOCK_GET_ELEMENT(&model->shaders, parts[i].shader_index, struct model_shader_reference);
		shader = shader_definition_get(reference->shader.index);
		if (shader_type_is_transparent(shader->base.type))
		{
			++transparent_count;
			if (shader->base.type == _shader_type_transparent_glass)
			{
				glass = i;
			}
			else if (shader->base.type == _shader_type_transparent_generic)
			{
				energy = i;
			}
		}
	}
	if (transparent_count == 2 && glass != NONE && energy != NONE &&
		rasterizer_transparent_geometry_is_enclosure(
			shader_definition_get(TAG_BLOCK_GET_ELEMENT(&model->shaders, parts[glass].shader_index, struct model_shader_reference)->shader.index),
			&parts[glass].vertex_buffer, &parts[glass].triangle_buffer,
			shader_definition_get(TAG_BLOCK_GET_ELEMENT(&model->shaders, parts[energy].shader_index, struct model_shader_reference)->shader.index),
			&parts[energy].vertex_buffer))
	{
		/* (a link to part zero is none: with the glass part zero, the two
		parts, which have no links of their own, change places) */
		if (glass == 0)
		{
			struct model_geometry_part swap = parts[glass];
			parts[glass] = parts[energy];
			parts[energy] = swap;
			glass = energy;
			energy = 0;
		}
		parts[energy].next_part_index = (char)glass;
		parts[glass].previous_part_index = (char)energy;
	}
}

/* port: the links of every model the map loaded (at its start: the meshes
do not change, and the next map's tags are loaded afresh) */
void models_fix_transparent_part_links(void)
{
	struct tag_iterator iterator;
	long index;

	tag_iterator_new(&iterator, MODELS_GROUP_TAG);
	while ((index = tag_iterator_next(&iterator)) != NONE)
	{
		struct model *model = model_definition_get(index);
		long geometry;
		for (geometry = 0; geometry < model->geometries.count; ++geometry)
		{
			model_geometry_fix_transparent_part_links(model,
				TAG_BLOCK_GET_ELEMENT(&model->geometries, geometry, struct model_geometry));
		}
	}
}

void model_interpolate_node_orientations(
	struct model const *model,
	struct real_orientation *original_node_orientations,
	struct real_orientation *target_node_orientations,
	short frame_index,
	short frame_count)
{
	real fraction = (real)(frame_index + 1) / (real)frame_count;
	real inverse_fraction = 1.f - fraction;
	short node_index;
	/* port: no more nodes than the engine's arrays hold (a map's count) */
	short node_count = (short)MIN(model->nodes.count, MAXIMUM_NODES_PER_MODEL);

	match_assert(
		"c:\\halo\\SOURCE\\models\\models.c",
		579,
		frame_count>0);
	match_assert(
		"c:\\halo\\SOURCE\\models\\models.c",
		580,
		frame_index<frame_count);

	for (node_index = 0; node_index < node_count; node_index++)
	{
		struct real_orientation *target = &target_node_orientations[node_index];
		struct real_orientation *original = &original_node_orientations[node_index];

		target->scale = original->scale * inverse_fraction + target->scale * fraction;
		quaternions_interpolate_and_normalize(
			&original->rotation,
			&target->rotation,
			fraction,
			&target->rotation);
		target->translation.x = original->translation.x * inverse_fraction + target->translation.x * fraction;
		target->translation.y = original->translation.y * inverse_fraction + target->translation.y * fraction;
		target->translation.z = original->translation.z * inverse_fraction + target->translation.z * fraction;
	}

	return;
}

void model_get_node_orientations(
	struct model const *model,
	real_orientation *node_orientations)
{
	short node_index;
	/* port: no more nodes than the engine's arrays hold (a map's count) */
	short node_count = (short)MIN(model->nodes.count, MAXIMUM_NODES_PER_MODEL);

	for (node_index = 0; node_index<node_count; node_index++)
	{
		struct model_node *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct model_node);

		node_orientations[node_index].rotation = node->default_rotation;
		node_orientations[node_index].translation = node->default_translation;
		node_orientations[node_index].scale = 1.f;
	}

	return;
}

void model_get_node_matrices(
	struct model const *model,
	real_matrix4x3 *node_matrices,
	real_point3d const *origin,
	real_vector3d const *forward,
	real_vector3d const *up)
{
	short node_queue[MAXIMUM_NODES_PER_MODEL];
	short read_index, write_index;
	/* port: the nodes the queue and the matrices hold (a map's count) */
	short node_count = (short)MIN(model->nodes.count, MAXIMUM_NODES_PER_MODEL);

	/* port: a model without nodes has no matrices */
	if (node_count<=0)
	{
		return;
	}

	node_queue[0] = 0;
	read_index = 0;
	write_index = 1;

	while (read_index!=write_index)
	{
		short node_index = node_queue[read_index++];
		struct model_node *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct model_node);
		real_matrix4x3 node_matrix;

		matrix4x3_from_point_and_quaternion(&node_matrix, &node->default_translation, &node->default_rotation);

		if (node_index == 0)
		{
			matrix4x3_from_point_and_vectors(
				&node_matrices[node_index],
				origin ? origin : global_origin3d,
				forward ? forward : global_forward3d,
				up ? up : global_up3d);
			matrix4x3_multiply(&node_matrices[node_index], &node_matrix, &node_matrices[node_index]);
		}
		else
		{
			short parent_node_index = node->parent_node_index;

			match_assert("c:\\halo\\SOURCE\\models\\models.c", 650, node->parent_node_index!=NONE);
			/* port: a parent the model doesn't have is the root (a map's index) */
			if (!VALID_INDEX(parent_node_index, node_count))
			{
				model_data_error(model, "node's parent");
				parent_node_index = 0;
			}
			matrix4x3_multiply(&node_matrices[parent_node_index], &node_matrix, &node_matrices[node_index]);
		}

		/* port: only nodes the model has, and no more than the queue holds (a
		map's links, which could go in a loop) */
		if (node->next_sibling_node_index!=NONE)
		{
			if (VALID_INDEX(node->next_sibling_node_index, node_count) && write_index<MAXIMUM_NODES_PER_MODEL)
			{
				node_queue[write_index++] = node->next_sibling_node_index;
			}
			else
			{
				model_data_error(model, "node's sibling");
			}
		}
		if (node->first_child_node_index!=NONE)
		{
			if (VALID_INDEX(node->first_child_node_index, node_count) && write_index<MAXIMUM_NODES_PER_MODEL)
			{
				node_queue[write_index++] = node->first_child_node_index;
			}
			else
			{
				model_data_error(model, "node's child");
			}
		}
	}

	return;
}

void model_node_matrices_from_orientations(
	struct model const *model,
	real_matrix4x3 *node_matrices,
	real_orientation const *node_orientations,
	real_point3d const *origin,
	real_vector3d const *forward,
	real_vector3d const *up)
{
	real_matrix4x3 root_matrix;
	/* port: the nodes the queue and the matrices hold (a map's count) */
	short node_count = (short)MIN(model->nodes.count, MAXIMUM_NODES_PER_MODEL);

	matrix4x3_from_point_and_vectors(&root_matrix, origin, forward, up);

	if (node_count>0)
	{
		short node_queue[MAXIMUM_NODES_PER_MODEL];
		short read_index = 0;
		short write_index = 1;

		node_queue[0] = 0;

		do
		{
			short node_index = node_queue[read_index++];
			struct model_node *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct model_node);
			real_matrix4x3 const *parent_matrix = node_index==0 ? &root_matrix : &node_matrices[node->parent_node_index];
			real_matrix4x3 node_matrix;

			/* port: a parent the model doesn't have is the root (a map's index) */
			if (node_index!=0 && !VALID_INDEX(node->parent_node_index, node_count))
			{
				model_data_error(model, "node's parent");
				parent_matrix = &node_matrices[0];
			}

			matrix4x3_from_orientation(&node_matrix, &node_orientations[node_index]);
			matrix4x3_multiply(parent_matrix, &node_matrix, &node_matrices[node_index]);

			/* port: only nodes the model has, and no more than the queue holds
			(a map's links, which could go in a loop) */
			if (node->next_sibling_node_index!=NONE)
			{
				if (VALID_INDEX(node->next_sibling_node_index, node_count) && write_index<MAXIMUM_NODES_PER_MODEL)
				{
					node_queue[write_index++] = node->next_sibling_node_index;
				}
				else
				{
					model_data_error(model, "node's sibling");
				}
			}
			if (node->first_child_node_index!=NONE)
			{
				if (VALID_INDEX(node->first_child_node_index, node_count) && write_index<MAXIMUM_NODES_PER_MODEL)
				{
					node_queue[write_index++] = node->first_child_node_index;
				}
				else
				{
					model_data_error(model, "node's child");
				}
			}
		}
		while (read_index!=write_index);
	}

	return;
}

/* port: (the game's model_find_marker, whose answers it keeps) */
static short model_find_marker_search(
	long model_index,
	char const *name)
{
	if (model_index != NONE && name && *name)
	{
		struct model *model = model_definition_get(model_index);
		short lower_bound = 0;
		short upper_bound = (short)model->markers.count - 1;

		while (lower_bound <= upper_bound)
		{
			short marker_index = (short)((lower_bound + upper_bound) / 2);
			struct model_marker *marker = TAG_BLOCK_GET_ELEMENT(
				&model->markers,
				marker_index,
				struct model_marker);
			long comparison = _stricmp(name, marker->name);

			if (comparison == 0)
			{
				return marker_index;
			}
			if (comparison < 0)
			{
				upper_bound = marker_index - 1;
			}
			else
			{
				lower_bound = marker_index + 1;
			}
		}
	}

	return NONE;
}

/* port: (model_port_marker_cache) */
void model_port_markers_forget(
	void)
{
#ifdef HALO_PORT_CACHE_CHECK
	error(_error_silent, "model_find_marker: %lu kept answers checked, of %lu asked", model_port_marker_checked, model_port_marker_asked);
#endif
	model_port_marker_generation++;
	if (!model_port_marker_generation)
		model_port_marker_generation = 1;
}

/* port: whether any shader on model_index can read classic render_lighting
when pure PT owns opaque model shading (source/render/render_objects.c) */
boolean model_needs_classic_lighting(
	long model_index)
{
	struct model_port_lighting_entry *entry;
	struct model *model;
	short shader_index;
	boolean needs = FALSE;

	if (model_index == NONE)
		return FALSE;
	entry = &model_port_lighting_cache[
		((unsigned long)model_index) & (MODEL_PORT_LIGHTING_CACHE_SIZE - 1)];
	if (entry->generation == model_port_marker_generation &&
		entry->model_index == model_index)
	{
		return entry->needs_classic_lighting;
	}
	model = model_definition_get(model_index);
	if (!model)
		return TRUE;
	if (model->node_list_checksum == CORTANA_MODEL_NODE_LIST_CHECKSUM)
	{
		needs = TRUE;
	}
	else
	{
		for (shader_index = 0;
			model->shaders.address && shader_index < model->shaders.count;
			shader_index++)
		{
			struct model_shader_reference const *shader_reference = TAG_BLOCK_GET_ELEMENT(
				&model->shaders,
				shader_index,
				struct model_shader_reference);
			struct shader *shader;

			if (shader_reference->shader.index == NONE)
				continue;
			shader = shader_definition_get(shader_reference->shader.index);
			if (!shader)
				continue;
			if (shader_type_is_transparent(shader->base.type))
			{
				needs = TRUE;
				break;
			}
			if (shader->base.type == _shader_type_model)
			{
				struct shader_model_definition const *shader_model =
					(struct shader_model_definition const *)shader_get_and_verify_type(
						shader,
						_shader_type_model);

				if (TEST_FLAG(shader_model->flags, _shader_model_alpha_blended_decal_bit))
				{
					needs = TRUE;
					break;
				}
			}
			else if (shader->base.type != _shader_type_environment)
			{
				needs = TRUE;
				break;
			}
		}
	}
	entry->generation = model_port_marker_generation;
	entry->model_index = model_index;
	entry->needs_classic_lighting = needs;

	return needs;
}

short model_find_marker(
	long model_index,
	char const *name)
{
	if (model_index != NONE && name && *name)
	{
		union
		{
			unsigned long words[MODEL_PORT_MARKER_NAME_WORDS];
			char characters[MODEL_PORT_MARKER_NAME_WORDS * sizeof(unsigned long)];
		} key;
		unsigned long hash = 2166136261UL ^ (unsigned long)model_index;
		short length;

		csmemset(&key, 0, sizeof(key));
		for (length = 0; length < (short)sizeof(key.characters) && name[length]; length++)
		{
			key.characters[length] = name[length];
			hash = (hash ^ (unsigned char)name[length]) * 16777619UL;
		}
		if (length < (short)sizeof(key.characters))
		{
			struct model *model = model_definition_get(model_index);
			struct model_port_marker_entry *entry =
				&model_port_marker_cache[(hash ^ (hash >> 15)) & (MODEL_PORT_MARKER_CACHE_SIZE - 1)];
			short word;

#ifdef HALO_PORT_CACHE_CHECK
			model_port_marker_asked++;
#endif
			if (entry->generation == model_port_marker_generation &&
				entry->model_index == model_index &&
				entry->markers == model->markers.address &&
				entry->marker_count == model->markers.count)
			{
				for (word = 0; word < MODEL_PORT_MARKER_NAME_WORDS && entry->name[word] == key.words[word]; word++)
				{
				}
				if (word == MODEL_PORT_MARKER_NAME_WORDS)
				{
#ifdef HALO_PORT_CACHE_CHECK
					/* (-DHALO_PORT_CACHE_CHECK: each kept answer searched for again) */
					if (!(++model_port_marker_checked % 1000000))
						error(_error_silent, "model_find_marker: %lu kept answers checked, of %lu asked", model_port_marker_checked, model_port_marker_asked);
					if (entry->marker_index != model_find_marker_search(model_index, name))
					{
						error(_error_silent, "model_find_marker: kept #%d for %s, search finds #%d",
							entry->marker_index, name, model_find_marker_search(model_index, name));
						__builtin_trap();
					}
#endif
					return entry->marker_index;
				}
			}
			entry->generation = model_port_marker_generation;
			entry->model_index = model_index;
			entry->markers = model->markers.address;
			entry->marker_count = model->markers.count;
			for (word = 0; word < MODEL_PORT_MARKER_NAME_WORDS; word++)
				entry->name[word] = key.words[word];
			entry->marker_index = model_find_marker_search(model_index, name);

			return entry->marker_index;
		}
	}

	return model_find_marker_search(model_index, name);
}

real_matrix4x3 *model_get_default_inverse_matrix(
	struct model *model,
	short node_index)
{
	struct model_node *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct model_node);

	return &node->runtime_default_inverse_matrix;
}

short model_find_node(
	long model_index,
	char const *name)
{
	if (model_index!=NONE)
	{
		short node_index;
		struct model *model = model_definition_get(model_index);

		for (node_index = 0; node_index<model->nodes.count; node_index++)
		{
			struct model_node *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct model_node);

			if (!csstrcmp(node->name, name))
			{
				return node_index;
			}
		}
	}

	return NONE;
}

short model_get_marker_by_name(
	long model_index,
	char const *name,
	byte const *region_permutations,
	short const *node_remapping_table,
	short node_count,
	real_matrix4x3 const *node_matrices,
	boolean mirrored_flag,
	struct object_marker *markers,
	short maximum_marker_count)
{
	short result = 0;
	short marker_index = model_find_marker(model_index, name);

	match_assert("c:\\halo\\SOURCE\\models\\models.c", 760, node_matrices);
	match_assert("c:\\halo\\SOURCE\\models\\models.c", 761, markers);

	if (marker_index!=NONE)
	{
		short i;

		struct model *model = model_definition_get(model_index);
		struct model_marker* marker = TAG_BLOCK_GET_ELEMENT(&model->markers, marker_index, struct model_marker);
		/* port: the nodes the matrices passed in hold (a map's counts) */
		short matrix_count = node_remapping_table ?
			(short)MIN(node_count, MAXIMUM_NODES_PER_MODEL) :
			(short)MIN(model->nodes.count, MAXIMUM_NODES_PER_MODEL);

		for (i =0; i<marker->instances.count; i++)
		{
			struct model_marker_instance* instance = TAG_BLOCK_GET_ELEMENT(&marker->instances, i, struct model_marker_instance);

			/* port: a marker on a region or node the model doesn't have is
			skipped (a map's indices); the permutations passed in are an
			object's (retail's markers are on regions 5 at most) */
			if ((region_permutations && instance->region_index>=MAXIMUM_REGIONS_PER_OBJECT) ||
				instance->node_index>=MIN(model->nodes.count, MAXIMUM_NODES_PER_MODEL))
			{
				model_data_error(model, "marker");
				continue;
			}

			if (!region_permutations ||
				region_permutations[instance->region_index]==instance->permutation_index)
			{
				struct object_marker *object_marker;
				short marker_node_index;

				if (result>=maximum_marker_count)
				{
					break;
				}

				marker_node_index = node_remapping_table ? node_remapping_table[instance->node_index] : instance->node_index;
				if (!VALID_INDEX(marker_node_index, matrix_count))
				{
					model_data_error(model, "marker");
					continue;
				}

				object_marker = &markers[result++];
				object_marker->node_index = marker_node_index;
				matrix4x3_from_point_and_quaternion(&object_marker->node_matrix, &instance->translation, &instance->rotation);
				match_assert(
					"c:\\halo\\SOURCE\\models\\models.c",
					785,
					object_marker->node_index>=0 && object_marker->node_index<(node_remapping_table ? node_count : model->nodes.count));
				
				matrix4x3_multiply(&node_matrices[object_marker->node_index], &object_marker->node_matrix, &object_marker->matrix);
				if (mirrored_flag)
				{
					negate_vector3d(&object_marker->matrix.left, &object_marker->matrix.left);
				}
			}
		}
	}

	return result;
}

void model_build_tangent_matrices(
	struct model *model)
{
	short geometry_index;

	for (geometry_index = 0; geometry_index < model->geometries.count; geometry_index++)
	{
		struct model_geometry *geometry = TAG_BLOCK_GET_ELEMENT(
			&model->geometries,
			geometry_index,
			struct model_geometry);
		short part_index;

		for (part_index = 0; part_index < geometry->parts.count; part_index++)
		{
			model_geometry_part_build_tangent_matrices(TAG_BLOCK_GET_ELEMENT(
				&geometry->parts,
				part_index,
				struct model_geometry_part));
		}
	}

	return;
}

static void model_geometry_part_build_tangent_matrices(
	struct model_geometry_part *part)
{
	return;
}

/* port: a map's model with an index past what it has */
static void model_data_error(
	struct model const *model,
	char const *problem)
{
	if (model_data_report_once(model))
	{
		error(
			_error_silent,
			"### ERROR a model (%ld nodes) has a bad %s index; it is skipped",
			model->nodes.count,
			problem);
	}

	return;
}

void render_model(
	long model_index,
	real level_of_detail_pixels,
	real_matrix4x3 const *node_matrices,
	char const *region_permutation_indices,
	real_rgb_color const *change_colors,
	real const *function_values,
	struct render_lighting const *lighting,
	real_point3d const *centroid,
	real radius,
	struct render_model_effect const *model_effect,
	long unique_identifier,
	short forced_shader_permutation_index,
	unsigned long flags)
{
	struct model *model = model_definition_get(model_index);
	real effective_cutoff;

	profile_enter(render_model_section);

	match_assert("c:\\halo\\SOURCE\\models\\models.c", 82, lighting);
	/* port: debug.render_marks: the model's draws are the object's
	(port/linux/game/render_marks.c) */
	render_marks_model(model_index, unique_identifier, TEST_FLAG(flags, _render_model_first_person_bit),
		TEST_FLAG(flags, _render_model_shadow_bit));

	if (model->node_list_checksum==CORTANA_MODEL_NODE_LIST_CHECKSUM &&
		TEST_FLAG(global_scenario_get()->flags, _scenario_cortana_hack_bit))
	{
		rasterizer_model_cortana_hack = TRUE;
	}
	else
	{
		rasterizer_model_cortana_hack = FALSE;
	}

	/* port: the model measured as display.model_detail says
	(halo_model_detail_scale, port/linux/src/d3d8_device.c): stock, in the lines
	of the 480-line screen; non-stock clamps the visibility cutoff to 0.75 px so
	scenery, trees, and props stay drawn until sub-pixel instead of popping out
	before display.draw_distance */
	effective_cutoff = halo_model_detail_stock() ?
		model->detail_cutoff_pixels[0] :
		MIN(model->detail_cutoff_pixels[0], 0.75f);
	if (level_of_detail_pixels*halo_model_detail_scale(FALSE)>=effective_cutoff ||
		TEST_FLAG(flags, _render_model_shadow_bit))
	{
		real_matrix4x3 relative_node_matrices[MAXIMUM_NODES_PER_MODEL];
		struct rasterizer_model_begin_parameters model_parameters;
		short geometry_detail_level_index;
		short node_index;
		/* port: how many regions the permutations passed in hold (an
		object's; the default's otherwise) */
		short region_permutation_count = region_permutation_indices ?
			MAXIMUM_REGIONS_PER_OBJECT :
			MAXIMUM_REGIONS_PER_MODEL;
		/* port: no more nodes than relative_node_matrices holds (a map's count) */
		short node_count = (short)MIN(model->nodes.count, MAXIMUM_NODES_PER_MODEL);
		/* port: the size the level of detail is chosen by (display.model_detail) */
		real detail_level_pixels = level_of_detail_pixels*halo_model_detail_scale(TRUE);
		/* port: how the permutations take that level (display.model_detail) */
		short detail_rules;

		if (!region_permutation_indices)
		{
			region_permutation_indices = default_render_model_region_permutation_indices;
		}
		if (!model_effect)
		{
			model_effect = &default_render_model_effect;
		}
		if (!change_colors)
		{
			change_colors = default_render_model_change_colors;
		}
		if (!function_values)
		{
			function_values = default_function_values;
		}
		if (!centroid)
		{
			centroid = &node_matrices->position;
		}

		if (node_matrices)
		{
			for (node_index = 0; node_index<node_count; node_index++)
			{
				struct model_node *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct model_node);

				matrix4x3_multiply(
					&node_matrices[node_index],
					&node->runtime_default_inverse_matrix,
					&relative_node_matrices[node_index]);
			}
		}
		else
		{
			for (node_index = 0; node_index<node_count; node_index++)
			{
				relative_node_matrices[node_index] = render.frustum.world_to_view;
			}
		}
		/* port: display.temporal_aa: the nodes the vertex shader is given are
		these, the object's named with node_matrices (port/linux/game/
		motion_vectors.c) */
		motion_vectors_model_relative(node_matrices, relative_node_matrices);

		geometry_detail_level_index = NUMBER_OF_DETAIL_LEVELS_PER_MODEL-1;
		while (geometry_detail_level_index>0 &&
			detail_level_pixels<model->detail_cutoff_pixels[geometry_detail_level_index])
		{
			geometry_detail_level_index--;
		}
		if (rasterizer_debug_options.debug_model_lod!=NONE)
		{
			geometry_detail_level_index = PIN(rasterizer_debug_options.debug_model_lod, 0, NUMBER_OF_DETAIL_LEVELS_PER_MODEL-1);
		}
		match_assert(
			"c:\\halo\\SOURCE\\models\\models.c",
			169,
			geometry_detail_level_index>=0 && geometry_detail_level_index<NUMBER_OF_DETAIL_LEVELS_PER_MODEL);
		/* port: stock, unless display.model_detail chose the level; a
		close-up's level only at the size the Xbox chose it at */
		detail_rules = model_detail_rules(model, level_of_detail_pixels);

		if (!TEST_FLAG(flags, _render_model_shadow_bit))
		{
			if (render_model_nodes)
			{
				for (node_index = 0; node_index<node_count; node_index++)
				{
					struct model_node *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct model_node);

					/* port: and the parent is one the model has (a map's index) */
					if (VALID_INDEX(node->parent_node_index, node_count))
					{
						render_debug_line(
							TRUE,
							&node_matrices[node_index].position,
							&node_matrices[node->parent_node_index].position,
							global_real_argb_white);
					}
					render_debug_matrix(TRUE, &node_matrices[node_index], 0.05f);
				}
			}

			if (render_model_markers)
			{
				short marker_index;

				for (marker_index = 0; marker_index<model->markers.count; marker_index++)
				{
					struct model_marker *marker = TAG_BLOCK_GET_ELEMENT(&model->markers, marker_index, struct model_marker);
					short instance_index;

					for (instance_index = 0; instance_index<marker->instances.count; instance_index++)
					{
						struct model_marker_instance *instance = TAG_BLOCK_GET_ELEMENT(
							&marker->instances,
							instance_index,
							struct model_marker_instance);

						/* port: and the region and node are ones the model has room
						for (a map's indices) */
						if (instance->region_index<region_permutation_count &&
							instance->node_index<node_count &&
							region_permutation_indices[instance->region_index]==instance->permutation_index)
						{
							real_matrix4x3 marker_matrix;

							matrix4x3_from_point_and_quaternion(&marker_matrix, &instance->translation, &instance->rotation);
							matrix4x3_multiply(&node_matrices[instance->node_index], &marker_matrix, &marker_matrix);
							render_debug_matrix(FALSE, &marker_matrix, 0.05f);
							render_debug_string_at_point(FALSE, &marker_matrix.position, marker->name, global_real_argb_white);
						}
					}
				}
			}

			if (render_model_vertex_counts || render_model_index_counts)
			{
				short maximum_actual_detail_level_index = geometry_detail_level_index;
				boolean has_unstripped_parts = FALSE;
				short vertex_count = 0;
				short index_count = 0;
				short region_index;
				real distance;

				/* port: the regions and permutations render_model_parts draws (a
				map's counts and indices) */
				for (region_index = 0; region_index<MIN(model->regions.count, region_permutation_count); region_index++)
				{
					struct model_region *region = TAG_BLOCK_GET_ELEMENT(&model->regions, region_index, struct model_region);
					char permutation_index = region_permutation_indices[region_index];

					if (VALID_INDEX(permutation_index, region->permutations.count))
					{
						struct model_region_permutation *permutation = TAG_BLOCK_GET_ELEMENT(
							&region->permutations,
							permutation_index,
							struct model_region_permutation);
						short actual_detail_level_index;
						short geometry_index;

						for (actual_detail_level_index = geometry_detail_level_index+1;
							actual_detail_level_index<NUMBER_OF_DETAIL_LEVELS_PER_MODEL;
							actual_detail_level_index++)
						{
							if (permutation->geometry_indices[actual_detail_level_index]!=
								permutation->geometry_indices[geometry_detail_level_index])
							{
								break;
							}
						}
						match_assert("c:\\halo\\SOURCE\\models\\models.c", 247, actual_detail_level_index > 0);
						actual_detail_level_index--;
						match_assert(
							"c:\\halo\\SOURCE\\models\\models.c",
							249,
							(actual_detail_level_index >= 0) && (actual_detail_level_index < NUMBER_OF_DETAIL_LEVELS_PER_MODEL));
						maximum_actual_detail_level_index = MAX(maximum_actual_detail_level_index, actual_detail_level_index);

						/* port: the geometry render_model_parts draws */
						geometry_index = model_detail_geometry_index(model, permutation, geometry_detail_level_index, detail_rules);
						if (VALID_INDEX(geometry_index, model->geometries.count))
						{
							struct model_geometry *geometry = TAG_BLOCK_GET_ELEMENT(&model->geometries, geometry_index, struct model_geometry);
							short part_index;

							for (part_index = 0; part_index<geometry->parts.count; part_index++)
							{
								struct model_geometry_part *part = TAG_BLOCK_GET_ELEMENT(&geometry->parts, part_index, struct model_geometry_part);

								vertex_count+= part->vertex_buffer.count;
								switch (part->triangle_buffer.type)
								{
								case _triangle_buffer_type_triangles:
									index_count+= 3*part->triangle_buffer.count;
									has_unstripped_parts = TRUE;
									break;
								case _triangle_buffer_type_precompiled_strip:
									index_count+= part->triangle_buffer.count+2;
									break;
								default:
									match_assert("c:\\halo\\SOURCE\\models\\models.c", 276, !"unreachable");
								}
							}
						}
					}
				}

				distance = fabs(
					render.frustum.world_to_view.forward.k*centroid->x +
					render.frustum.world_to_view.left.k*centroid->y +
					render.frustum.world_to_view.up.k*centroid->z +
					render.frustum.world_to_view.position.z);
				level_of_detail_pixels = distance/render.frustum.projection_world_to_screen.j*level_of_detail_pixels*0.5f;
				if (level_of_detail_pixels>0.0001f)
				{
					real_argb_color const *detail_level_colors[NUMBER_OF_DETAIL_LEVELS_PER_MODEL];
					real_argb_color const *color;
					char string[256];
					real_point3d point;

					detail_level_colors[0] = global_real_argb_blue;
					detail_level_colors[1] = global_real_argb_green;
					detail_level_colors[2] = global_real_argb_yellow;
					detail_level_colors[3] = global_real_argb_orange;
					detail_level_colors[4] = global_real_argb_red;
					color = detail_level_colors[maximum_actual_detail_level_index];
					if (has_unstripped_parts && (game_time_get()+model_index)%30<15)
					{
						color = global_real_argb_white;
					}

					csstrcpy(string, "");
					if (render_model_vertex_counts)
					{
						_snprintf(string+csstrlen(string), sizeof(string)-csstrlen(string), "%d", vertex_count);
					}
					if (render_model_vertex_counts && render_model_index_counts)
					{
						_snprintf(string+csstrlen(string), sizeof(string)-csstrlen(string), "/");
					}
					if (render_model_index_counts)
					{
						_snprintf(string+csstrlen(string), sizeof(string)-csstrlen(string), "%d", index_count);
					}

					set_real_point3d(&point, centroid->x, centroid->y, centroid->z+level_of_detail_pixels);
					render_debug_string_at_point(FALSE, &point, string, color);
				}
			}
		}

		model_parameters.unique_identifier = unique_identifier;
		model_parameters.lighting = *lighting;
		model_parameters.centroid = *centroid;
		model_parameters.radius = radius;
		model_parameters.effect = *model_effect;
		model_parameters.animation.colors = change_colors;
		model_parameters.animation.values = function_values;
		model_parameters.skinning.node_matrices = relative_node_matrices;
		model_parameters.skinning.node_matrix_count = node_count;
		model_parameters.geometry_flags = 0;
		model_parameters.base_map_scale = model->base_map_scale;

		if (TEST_FLAG(flags, _render_model_immediate_bit))
		{
			model_parameters.geometry_flags = FLAG(_rasterizer_geometry_no_sort_bit) |
				FLAG(_rasterizer_geometry_no_queue_bit) |
				FLAG(_rasterizer_geometry_no_fog_bit) |
				FLAG(_rasterizer_geometry_no_zbuffer_bit) |
				FLAG(_rasterizer_geometry_sky_bit);
		}
		SET_FLAG(model_parameters.geometry_flags, _rasterizer_geometry_atmospheric_fog_but_no_planar_fog_bit, TEST_FLAG(flags, _render_model_no_planar_fog_bit));
		SET_FLAG(model_parameters.geometry_flags, _rasterizer_geometry_first_person_bit, TEST_FLAG(flags, _render_model_first_person_bit));

		if (TEST_FLAG(flags, _render_model_shadow_bit))
		{
			rasterizer_environment_shadow_model_begin(&model_parameters);
		}
		else
		{
			rasterizer_model_begin(&model_parameters, FALSE);
		}
		render_model_parts(
			model,
			region_permutation_indices,
			region_permutation_count,
			&model_parameters.skinning,
			unique_identifier,
			geometry_detail_level_index,
			detail_rules,
			forced_shader_permutation_index,
			flags);
		if (TEST_FLAG(flags, _render_model_shadow_bit))
		{
			rasterizer_environment_shadow_model_end();
		}
		else
		{
			rasterizer_model_end();
		}
	}

	rasterizer_model_cortana_hack = FALSE;

	profile_exit(render_model_section);

	return;
}

/* port: TRUE the first time a map's model, animation or other tag data is
found bad. The checks run every frame; the report goes out once. */
boolean model_data_report_once(
	void const *data)
{
	static void const *reported_data[32];
	static long next_reported_index = 0;
	/* (and no more than this many reports in all: with more bad tags than
	the list holds, each would push another out and be reported again
	every frame) */
	static long report_count = 0;
	long reported_index;

	for (reported_index = 0; reported_index<(long)NUMBEROF(reported_data); reported_index++)
	{
		if (reported_data[reported_index]==data)
		{
			return FALSE;
		}
	}
	if (report_count >= 4 * (long)NUMBEROF(reported_data))
	{
		return FALSE;
	}
	report_count++;
	reported_data[next_reported_index] = data;
	next_reported_index = (next_reported_index+1)%(long)NUMBEROF(reported_data);

	return TRUE;
}
