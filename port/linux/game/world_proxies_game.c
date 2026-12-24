/*
WORLD_PROXIES_GAME.C

What the object proxies (world_proxies.c) read of the game
(world_proxies_source.h): a definition's skeleton and collision vertices
from its tags, the window's objects and their nodes as drawn, the window's
frustum, and debug.world_proxies_view's lines. Read only; render-only.

The objects are world_scene.h's instances (workstream A), their nodes the
object's node matrices, read inside the frame's render_interpolation pose
(render_window): as drawn.
*/

#include "cseries.h"
#include "math/real_math.h"
#include "camera/director.h"
#include "game/players.h"
#include "models/model_definitions.h"
#include "objects/objects.h"
#include "objects/object_definitions.h"
#include "objects/object_types.h"
#include "physics/collision_bsp_definitions.h"
#include "physics/collision_model_definitions.h"
#include "rasterizer/rasterizer_console_vars.h"
#include "render/render.h"
#include "render/render_debug.h"
#include "scenario/scenario.h"
#include "shaders/shader_definitions.h"
#include "tag_files/tag_groups.h"

#include "object_mesh.h"
#include "world_ao.h"
#include "world_proxies.h"
#include "world_proxies_source.h"
#include "world_rt.h"
#include "world_scene.h"
#include "world_sdf.h"

#include <string.h>

int config_boolean(char const *name);
unsigned long config_changes(void);
boolean render_interpolation_object_node_matrices_ro(long object_index, real_matrix4x3 const **out_matrices);
boolean first_person_legs_wanted(long object_index);
real_matrix4x3 const *first_person_legs_node_matrices(long object_index, real_matrix4x3 const *nodes);
real_matrix4x3 const *first_person_legs_shadow_node_matrices(long object_index, real_matrix4x3 const *nodes);

/* ---------- private code */

static void frame_from_matrix(real_matrix4x3 const *matrix, struct world_proxies_frame *frame)
{
	frame->axes[0][0] = matrix->scale * matrix->forward.i;
	frame->axes[0][1] = matrix->scale * matrix->forward.j;
	frame->axes[0][2] = matrix->scale * matrix->forward.k;
	frame->axes[1][0] = matrix->scale * matrix->left.i;
	frame->axes[1][1] = matrix->scale * matrix->left.j;
	frame->axes[1][2] = matrix->scale * matrix->left.k;
	frame->axes[2][0] = matrix->scale * matrix->up.i;
	frame->axes[2][1] = matrix->scale * matrix->up.j;
	frame->axes[2][2] = matrix->scale * matrix->up.k;
	frame->position[0] = matrix->position.x;
	frame->position[1] = matrix->position.y;
	frame->position[2] = matrix->position.z;
}

/* a node named as a wheel ("front left tire", "wheel"; not a steering
wheel) */
static short node_is_wheel(char const *name)
{
	char lower[TAG_STRING_LENGTH + 1];
	short i;

	for (i = 0; i < TAG_STRING_LENGTH && name[i]; i++)
		lower[i] = name[i] >= 'A' && name[i] <= 'Z' ? (char)(name[i] - 'A' + 'a') : name[i];
	lower[i] = 0;
	return (strstr(lower, "tire") || strstr(lower, "wheel")) && !strstr(lower, "steer");
}

static short shape_class_of(short object_type)
{
	switch (object_type)
	{
	case _object_type_biped:
		return _world_proxies_source_biped;
	case _object_type_vehicle:
		return _world_proxies_source_vehicle;
	case _object_type_weapon:
	case _object_type_equipment:
	case _object_type_garbage:
	case _object_type_scenery:
	case _object_type_machine:
	case _object_type_control:
	case _object_type_light_fixture:
		return _world_proxies_source_box;
	case _object_type_projectile:
	case _object_type_sound_scenery:
		return _world_proxies_source_none;
	default:
		return _world_proxies_source_sphere;
	}
}

/* a held weapon or equipment's holder: its parent object (a unit, a
vehicle whose gun it is); NONE for anything else */
static long object_holder(long object_index)
{
	struct object_datum *object = (struct object_datum *)object_try_and_get(object_index);

	if (!object || object->object.parent_object_index == NONE ||
		(object->object.type != _object_type_weapon && object->object.type != _object_type_equipment))
		return NONE;
	return object->object.parent_object_index;
}

/* a shader's type (shaders.c's _shader_type_model) and model->shaders entry
(models.c's struct model_shader_reference, 0x20 bytes) */
enum { _world_proxies_shader_type_model = 4 };

struct world_proxies_model_shader_reference
{
	struct tag_reference shader;
	short permutation_index;
	word pad;
	long unused[3];
};

typedef char verify_world_proxies_model_shader_ref_size[
	sizeof(struct world_proxies_model_shader_reference) == 0x20 ? 1 : -1];

/* whether Halo's active-camouflage pass (rasterizer_xbox_models.c:1866) will
actually draw any part of this object's model: only models with at least one
_shader_type_model shader enter rasterizer_active_camouflage_draw(). */
static int object_has_camo_model_shader(struct object_datum const *object)
{
	struct object_definition *definition;
	struct model const *model;
	long shader_index;

	if (!object || object->definition_index == NONE)
		return 0;
	definition = object_definition_get(object->definition_index);
	if (!definition || definition->object.model.index == NONE)
		return 0;
	model = model_definition_get(definition->object.model.index);
	if (!model || !model->shaders.address || model->shaders.count <= 0)
		return 0;
	for (shader_index = 0; shader_index < model->shaders.count; shader_index++)
	{
		struct world_proxies_model_shader_reference const *ref = TAG_BLOCK_GET_ELEMENT(
			&model->shaders,
			shader_index,
			struct world_proxies_model_shader_reference);
		struct shader const *shader;

		if (ref->shader.index == NONE)
			continue;
		shader = shader_definition_get(ref->shader.index);
		if (shader && shader->base.type == _world_proxies_shader_type_model)
			return 1;
	}
	return 0;
}

/* Unified opaque-vs-camo visibility contract matching render_objects.c:834-936,
rasterizer_xbox_models.c:1866, and rasterizer_xbox_active_camouflage.c:550:
  0 = not camouflaged by Halo's active-camo pass (normal opaque VisBuf + TLAS + AO)
  1 = partially camouflaged (0 < amount < 1.0): stays in opaque VisBuf so
      refined characters/vehicles keep their canonical refined mesh during fade/shimmer
      while Halo's low-poly Pass 1 is suppressed on the host when refined camo is live
  2 = fully camouflaged (amount >= 1.0): excluded from opaque VisBuf/TLAS/AO
      (zero self-refraction, zero opaque shadows) and posed via WORLD_RT_CAMO
      so active-camo refraction uses the exact same refined skinned mesh.
Invariant: returns 2 (excluded from opaque VisBuf) IF AND ONLY IF Halo's
active-camouflage renderer will actually render this object at full cloak. */
static int object_camouflage_state(long object_index)
{
	struct object_datum *self = (struct object_datum *)object_try_and_get(object_index);
	long current = object_index;
	int depth;

	if (!rasterizer_debug_options.active_camouflage_enabled || !self)
		return 0;
	if (!object_has_camo_model_shader(self))
		return 0;
	for (depth = 0; current != NONE && depth < 16; depth++)
	{
		struct object_datum *object = (struct object_datum *)object_try_and_get(current);
		struct object_definition *definition;

		if (!object)
			break;
		definition = object_definition_get(object->definition_index);
		/* render_objects.c:844, 928-936: _object_transparency_self_occludes_bit
		overwrites model_effect.type to _render_model_effect_type_modifier, which
		is not active camo and is cleared to _none on all descendants. */
		if (definition && TEST_FLAG(definition->object.flags, _object_transparency_self_occludes_bit))
			return 0;
		if (TEST_FLAG(_object_mask_unit, object->object.type))
		{
			real super_amount;
			real amount = render_interpolation_unit_camouflage(current, &super_amount);

			if (amount >= 1.0f)
				return 2;
			if (amount > 0.0f)
				return 1;
		}
		current = object->object.parent_object_index;
	}
	return 0;
}

/* an object that may enter the ray-traced scene or occlude: drawn, not a
sound scenery; projectiles only when they have a render model (grenades,
rockets, needles — skipped by world_proxies.c's AO proxies via
_world_proxies_source_none, drawn by world_rt.c in RT/VisBuf; a held weapon
or equipment too: object_holder says which) */
static boolean object_occludes(long object_index)
{
	struct object_datum *object = (struct object_datum *)object_try_and_get(object_index);

	if (!object || TEST_FLAG(object->object.flags, _object_invisible_bit))
		return FALSE;
	if (object->object.type == _object_type_sound_scenery)
		return FALSE;
	if (object->object.type == _object_type_projectile)
	{
		struct object_definition const *definition = object->definition_index != NONE ?
			object_definition_get(object->definition_index) : NULL;

		return definition && definition->object.model.index != NONE;
	}
	return TRUE;
}

/* a static scenery placement found among found's placements: scenery or
a device on no other object, standing where one of them stands */
static int object_placed(long object_index, long definition, int (*found)(long, float const[3]))
{
	struct object_datum *object = (struct object_datum *)object_try_and_get(object_index);
	float position[3];

	if (!object || object->object.parent_object_index != NONE || (object->object.type != _object_type_scenery &&
		object->object.type != _object_type_machine && object->object.type != _object_type_control &&
		object->object.type != _object_type_light_fixture))
	{
		return FALSE;
	}
	position[0] = object->object.position.x;
	position[1] = object->object.position.y;
	position[2] = object->object.position.z;
	return found(definition, position);
}

/* one that the drawn field and its pages hold (or, awaited, that the
field on its way will hold) */
static int object_static(long object_index, long definition, int awaited)
{
	return object_placed(object_index, definition, awaited ? world_sdf_scenery_awaited : world_sdf_scenery_baked);
}

static int object_baked(long object_index, long definition)
{
	return object_static(object_index, definition, FALSE);
}

/* ---------- public code */

/* the sky in view's outdoor ambient radiosity power (the sky tag's, at
0x54, after its indoor ambient radiosity's colour and power at 0x38 and
0x44 and its outdoor colour at 0x48; its indoor fog screen at 0x98, which
tag_schema_render.c checks); 0 where none is in view: what lights an
outdoor bake besides its sun (Blood Gulch's, b30's), none in an interior's
(a10's ship: docs/rt-plan/4-path-tracing.md "Measured") */
float world_proxies_source_sky_outdoor(void)
{
	unsigned char const *sky;
	real power;

	if (!render.visible_sky_model || render.visible_sky_index == NONE)
		return 0.0f;
	sky = (unsigned char const *)scenario_get_sky(render.visible_sky_index);
	if (!sky)
		return 0.0f;
	memcpy(&power, sky + 0x54, sizeof(power));
	return power > 0.0f && power < 1.0e6f ? (float)power : 0.0f;
}

int world_proxies_source_baked(long id)
{
	struct object_datum *object = (struct object_datum *)object_try_and_get(id);

	return object && object_baked(id, object->definition_index);
}

int world_proxies_source_lightmapped(long id)
{
	struct object_datum *object = (struct object_datum *)object_try_and_get(id);

	return object && object_placed(id, object->definition_index, world_sdf_scenery_lightmapped);
}

long world_proxies_source_rays_object(long id)
{
	long holder = object_holder(id);

	return holder != NONE ? holder : id;
}

int world_proxies_source_solid(long id)
{
	struct object_datum *object = (struct object_datum *)object_try_and_get(id);
	struct object_definition const *definition;
	struct collision_model const *collision;
	long node_index;

	if (!object)
		return FALSE;
	definition = object_definition_get(object->definition_index);
	collision = definition && definition->object.collision_model.index != NONE ?
		collision_model_definition_get(definition->object.collision_model.index) : NULL;
	/* (any node's first BSP with triangles, as the bake folds them) */
	for (node_index = 0; collision && collision->nodes.address && node_index < collision->nodes.count; node_index++)
	{
		struct collision_node const *node = TAG_BLOCK_GET_ELEMENT(&collision->nodes, node_index, struct collision_node);

		if (node->bsps.address && node->bsps.count > 0 &&
			world_scene_collision_fan(TAG_BLOCK_GET_ELEMENT(&node->bsps, 0, struct collision_bsp), NULL) > 0)
		{
			return TRUE;
		}
	}
	return FALSE;
}

int world_proxies_source_field(long definition, struct world_proxies_source_field *field)
{
	unsigned long atlas[3];
	struct world_sdf_object const *object = world_sdf_object_field(definition, atlas);
	int axis;

	if (!object)
		return FALSE;
	for (axis = 0; axis < 3; axis++)
	{
		field->origin[axis] = object->origin[axis];
		field->place[axis] = object->atlas[axis];
		field->atlas[axis] = atlas[axis];
	}
	field->voxel = object->voxel;
	field->reach = object->reach;
	memcpy(field->bounds, object->bounds, sizeof(field->bounds));
	field->size[0] = object->width;
	field->size[1] = object->height;
	field->size[2] = object->depth;
	return TRUE;
}

/* the bounds of what a model draws opaque, in node 0's space (its default
pose's: each vertex by node 0's default inverse); FALSE when it draws
nothing opaque */
static int model_drawn_bounds(long model_index, float bounds[2][3])
{
	struct object_mesh const *mesh = object_mesh_get_model(model_index);
	long index;
	int axis;

	if (!mesh || mesh->vertex_count <= 0 || mesh->node_count <= 0)
		return FALSE;
	for (index = 0; index < mesh->vertex_count; index++)
	{
		real_point3d point;
		float at[3];

		matrix4x3_transform_point(&mesh->inverse[0], &mesh->vertices[index].position, &point);
		at[0] = point.x;
		at[1] = point.y;
		at[2] = point.z;
		for (axis = 0; axis < 3; axis++)
		{
			if (!index || at[axis] < bounds[0][axis])
				bounds[0][axis] = at[axis];
			if (!index || at[axis] > bounds[1][axis])
				bounds[1][axis] = at[axis];
		}
	}
	return TRUE;
}

int world_proxies_source_definition(long definition, struct world_proxies_source *source)
{
	int collision_any = FALSE;

	struct object_definition const *object_definition;
	struct model const *model;
	struct collision_model const *collision_model;
	short node_index;

	source->shape_class = _world_proxies_source_none;
	source->node_count = 0;
	source->drawn = 0;
	if (definition == NONE)
		return FALSE;
	object_definition = object_definition_get(definition);
	if (!object_definition || object_definition->object.model.index == NONE)
		return FALSE;
	source->shape_class = shape_class_of(object_definition->object.type);
	if (source->shape_class == _world_proxies_source_none)
		return FALSE;
	model = model_definition_get(object_definition->object.model.index);
	if (!model || !model->nodes.address || model->nodes.count <= 0)
		return FALSE;
	collision_model = object_definition->object.collision_model.index != NONE ?
		collision_model_definition_get(object_definition->object.collision_model.index) : NULL;
	source->bounding_radius = object_definition->object.bounding_radius;
	source->bounding_center[0] = object_definition->object.bounding_offset.x;
	source->bounding_center[1] = object_definition->object.bounding_offset.y;
	source->bounding_center[2] = object_definition->object.bounding_offset.z;
	source->node_count = (short)MIN(model->nodes.count, WORLD_PROXIES_SOURCE_MAXIMUM_NODES);
	for (node_index = 0; node_index < source->node_count; node_index++)
	{
		struct model_node const *model_node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct model_node);
		struct world_proxies_source_node *node = &source->nodes[node_index];
		real_matrix4x3 default_matrix;

		node->parent = model_node->parent_node_index;
		node->wheel = node_is_wheel(model_node->name);
		/* (the default pose's node in the model's space: its inverse's
		inverse) */
		matrix4x3_inverse(&model_node->runtime_default_inverse_matrix, &default_matrix);
		frame_from_matrix(&default_matrix, &node->default_frame);
		node->vertex_count = 0;
		node->vertex_stride = sizeof(struct collision_vertex);
		node->vertices = NULL;
		node->permutation_count = 0;
		memset(node->other_vertex_counts, 0, sizeof(node->other_vertex_counts));
		memset(node->other_vertices, 0, sizeof(node->other_vertices));
		/* (a collision node is the model's node of its index, as the collision
		tests take them: collision_models.c) */
		if (collision_model && collision_model->nodes.address && node_index < collision_model->nodes.count)
		{
			struct collision_node const *collision_node =
				TAG_BLOCK_GET_ELEMENT(&collision_model->nodes, node_index, struct collision_node);

			if (collision_node->bsps.address && collision_node->bsps.count > 0)
			{
				struct collision_bsp const *bsp = TAG_BLOCK_GET_ELEMENT(&collision_node->bsps, 0, struct collision_bsp);

				short permutation;

				if (bsp->vertices.address && bsp->vertices.count > 0)
				{
					node->vertex_count = bsp->vertices.count;
					node->vertices = &TAG_BLOCK_GET_ELEMENT(&bsp->vertices, 0, struct collision_vertex)->point.x;
					collision_any = TRUE;
				}
				/* (its other permutations: a region's other pieces, which the
				object may have instead, world_proxies_source_permutations) */
				node->permutation_count = (short)MIN(collision_node->bsps.count, WORLD_PROXIES_SOURCE_PERMUTATIONS);
				for (permutation = 1; permutation < node->permutation_count; permutation++)
				{
					bsp = TAG_BLOCK_GET_ELEMENT(&collision_node->bsps, permutation, struct collision_bsp);
					if (!bsp->vertices.address || bsp->vertices.count <= 0)
						continue;
					node->other_vertex_counts[permutation - 1] = bsp->vertices.count;
					node->other_vertices[permutation - 1] =
						&TAG_BLOCK_GET_ELEMENT(&bsp->vertices, 0, struct collision_vertex)->point.x;
				}
			}
		}
	}
	/* (a box without collision geometry is of what it draws: its bounding
	sphere is a bound for culling and pickups, about its origin on the
	floor, and much larger than a grenade or a floor marker, #773) */
	if (source->shape_class == _world_proxies_source_box && !collision_any)
		source->drawn = (short)model_drawn_bounds(object_definition->object.model.index, source->drawn_bounds);
	return TRUE;
}

/* an object that casts no shadow (its definition's "does not cast
shadow", or its kind's: a device, a projectile; render_objects.c draws it
none) */
static int object_shadowless(long object_index)
{
	struct object_datum *object = (struct object_datum *)object_try_and_get(object_index);

	return object && TEST_FLAG(object->object.flags, _object_shadowless_bit);
}

/* the unit a local player sees from in first person (director.c's
perspective and followed unit) */
static int object_first_person(long object_index)
{
	short local_player_index;

	for (local_player_index = 0; local_player_index < MAXIMUM_LOCAL_PLAYERS; local_player_index++)
	{
		if (local_player_get_player_index(local_player_index) != NONE &&
			director_get_followed_unit(local_player_index) == object_index &&
			director_get_perspective(local_player_index) == _director_perspective_first_person)
			return TRUE;
	}
	return FALSE;
}

long world_proxies_source_instances(struct world_proxies_source_instance *instances, long maximum)
{
	/* workstream A's scene: the frame's objects as drawn */
	struct world_scene_instance const *scene = world_scene_instances();
	int sdf_active = (world_ao_mode() & WORLD_AO_FIELD) != 0;
	long index, count = 0;

	for (index = 0; scene && index < world_scene_instance_count() && count < maximum; index++)
	{
		/* (nor the static scenery whose field is on its way: it comes with
		the field, faded in) */
		if (scene[index].kind != _world_scene_instance_object || !object_occludes(scene[index].id) ||
			(sdf_active && object_static(scene[index].id, scene[index].definition, TRUE)))
		{
			continue;
		}
		instances[count].id = scene[index].id;
		instances[count].definition = scene[index].definition;
		instances[count].baked = sdf_active ? object_baked(scene[index].id, scene[index].definition) : 0;
		instances[count].still = world_rt_source_still(scene[index].id);
		instances[count].field_awaited = sdf_active ? world_sdf_object_awaited(scene[index].definition) : 0;
		instances[count].holder = object_holder(scene[index].id);
		instances[count].held = instances[count].holder != NONE;
		/* (a held one: its holder's, whose own it is) */
		instances[count].first_person = object_first_person(instances[count].held ? instances[count].holder :
			scene[index].id);
		instances[count].shadowless = object_shadowless(scene[index].id) ||
			(instances[count].held && object_shadowless(instances[count].holder));
		instances[count].camouflaged = object_camouflage_state(scene[index].id);
		count++;
	}
	return count;
}

short world_proxies_source_nodes(long id, struct world_proxies_frame *frames, short maximum)
{
	struct object_datum *object = (struct object_datum *)object_try_and_get(id);
	real_matrix4x3 const *matrices;
	short count, node_index;

	if (!object)
		return 0;
	matrices = object_get_node_matrices(id);
	count = (short)(object->object.node_matrices.size / (short)sizeof(real_matrix4x3));
	if (!matrices || count <= 0)
		return 0;
	if (!render.camera.mirrored && object_first_person(id) && first_person_legs_wanted(id))
	{
		real_matrix4x3 const *shadow = first_person_legs_shadow_node_matrices(id, matrices);

		if (shadow)
			matrices = shadow;
	}
	count = MIN(count, maximum);
	for (node_index = 0; node_index < count; node_index++)
		frame_from_matrix(&matrices[node_index], &frames[node_index]);
	return count;
}

short world_proxies_source_first_person_legs_nodes(long id, struct world_proxies_frame *frames, short maximum)
{
	struct object_datum *object = (struct object_datum *)object_try_and_get(id);
	real_matrix4x3 const *matrices, *legs;
	short count, node_index;

	if (!object || render.camera.mirrored || !object_first_person(id) || !first_person_legs_wanted(id))
		return 0;
	matrices = object_get_node_matrices(id);
	count = (short)(object->object.node_matrices.size / (short)sizeof(real_matrix4x3));
	if (!matrices || count <= 0)
		return 0;
	legs = first_person_legs_node_matrices(id, matrices);
	if (!legs)
		return 0;
	count = MIN(count, maximum);
	for (node_index = 0; node_index < count; node_index++)
		frame_from_matrix(&legs[node_index], &frames[node_index]);
	return count;
}

short world_proxies_source_node_count(long id)
{
	struct object_datum *object = (struct object_datum *)object_try_and_get(id);
	short count;

	if (!object)
		return 0;
	count = (short)(object->object.node_matrices.size / (short)sizeof(real_matrix4x3));
	return count > 0 ? count : 0;
}

short world_proxies_source_node_transforms_ro(long id, float (*out)[3][4], short maximum)
{
	struct object_datum *object = (struct object_datum *)object_try_and_get(id);
	real_matrix4x3 const *matrices = NULL;
	short count, node_index;

	if (!object)
		return 0;
	count = (short)(object->object.node_matrices.size / (short)sizeof(real_matrix4x3));
	if (count <= 0)
		return 0;
	if (!render_interpolation_object_node_matrices_ro(id, &matrices))
		return -1;
	if (!matrices)
		matrices = (real_matrix4x3 const *)object_header_block_get(id, &object->object.node_matrices);
	if (!matrices)
		return 0;
	if (count > maximum)
		count = maximum;
	for (node_index = 0; node_index < count; node_index++)
	{
		real_matrix4x3 const *m = &matrices[node_index];
		float s = m->scale;

		out[node_index][0][0] = s * m->forward.i;
		out[node_index][0][1] = s * m->left.i;
		out[node_index][0][2] = s * m->up.i;
		out[node_index][0][3] = m->position.x;
		out[node_index][1][0] = s * m->forward.j;
		out[node_index][1][1] = s * m->left.j;
		out[node_index][1][2] = s * m->up.j;
		out[node_index][1][3] = m->position.y;
		out[node_index][2][0] = s * m->forward.k;
		out[node_index][2][1] = s * m->left.k;
		out[node_index][2][2] = s * m->up.k;
		out[node_index][2][3] = m->position.z;
	}
	return count;
}

short world_proxies_source_permutations(long id, signed char *permutations, short maximum)
{
	struct object_datum *object = (struct object_datum *)object_try_and_get(id);
	struct object_definition const *definition;
	struct collision_model const *collision_model;
	short count, node_index;

	if (!object)
		return 0;
	definition = object_definition_get(object->definition_index);
	if (!definition || definition->object.collision_model.index == NONE)
		return 0;
	collision_model = collision_model_definition_get(definition->object.collision_model.index);
	if (!collision_model || !collision_model->nodes.address)
		return 0;
	count = (short)MIN(collision_model->nodes.count, maximum);
	for (node_index = 0; node_index < count; node_index++)
	{
		struct collision_node const *collision_node =
			TAG_BLOCK_GET_ELEMENT(&collision_model->nodes, node_index, struct collision_node);
		short permutation = 0;

		/* (as collision_models.c takes it: the region's permutation, pinned
		to the node's BSPs; a node of no region keeps its first) */
		if (collision_node->region_index >= 0 && collision_node->region_index < MAXIMUM_REGIONS_PER_OBJECT)
		{
			permutation = collision_node->bsps.count > 0 ?
				(short)PIN(object->object.region_permutations[collision_node->region_index], 0, collision_node->bsps.count - 1) :
				-1;
		}
		permutations[node_index] = (signed char)MIN(permutation, 127);
	}
	return count;
}

int world_proxies_source_frustum(float planes[4][4])
{
	short plane;

	for (plane = 0; plane < 4; plane++)
	{
		planes[plane][0] = render.frustum.world_planes[plane].n.i;
		planes[plane][1] = render.frustum.world_planes[plane].n.j;
		planes[plane][2] = render.frustum.world_planes[plane].n.k;
		planes[plane][3] = render.frustum.world_planes[plane].d;
	}
	return TRUE;
}

int world_proxies_source_view(void)
{
	static unsigned long read_at = (unsigned long)-1;
	static int view;

	if (read_at != config_changes())
	{
		read_at = config_changes();
		view = config_boolean("debug.world_proxies_view") != 0;
	}
	return view;
}

void world_proxies_source_line(float const a[3], float const b[3], unsigned long color)
{
	real_point3d point0, point1;
	real_argb_color argb;

	point0.x = a[0];
	point0.y = a[1];
	point0.z = a[2];
	point1.x = b[0];
	point1.y = b[1];
	point1.z = b[2];
	argb.alpha = 1.0f;
	argb.red = (real)((color >> 16) & 0xff) / 255.0f;
	argb.green = (real)((color >> 8) & 0xff) / 255.0f;
	argb.blue = (real)(color & 0xff) / 255.0f;
	render_debug_line(TRUE, &point0, &point1, &argb);
}
