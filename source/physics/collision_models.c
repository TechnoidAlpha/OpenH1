/*
COLLISION_MODELS.C
*/

/* ---------- headers */

#include "cseries.h"
#include "cseries/errors.h" /* port: error */
#include "collisions.h"

#include "collision_bsp.h"
#include "collision_bsp_definitions.h"
#include "collision_model_definitions.h"
#include "collision_models.h"
#include "collision_features.h"
#include "collision_usage.h"

#include "objects/object_definitions.h" /* port: MAXIMUM_REGIONS_PER_OBJECT */
#include "objects/object_types.h"
#include "objects/objects.h"
#include "tag_files/tag_groups.h"

/* ---------- constants */

/* port: direct-mapped non-game_state cache of conservative local bounding
spheres for collision model node BSPs */
enum
{
	COLLISION_BSP_BOUNDS_CACHE_SLOTS = 2048,
};

/* ---------- macros */

/* ---------- structures */

struct collision_bsp_local_bounds
{
	struct collision_bsp const *bsp;
	void const *vertices_address;
	long vertex_count;
	void const *nodes_address;
	long node_count;
	real_point3d center;
	real radius;
	boolean valid;
	byte pad[3];
};

/* ---------- prototypes */

static boolean collision_node_region_valid(
	struct collision_node const *collision_node);
static boolean collision_bsp_get_local_bounds(
	struct collision_bsp const *bsp,
	real_point3d *center,
	real *radius);
static boolean collision_node_missed_by_vector(
	struct collision_bsp const *collision_bsp,
	real_matrix4x3 const *node_matrix,
	real_point3d const *point,
	real_vector3d const *vector,
	real extra_radius);

/* ---------- globals */

/* port: whether a map's malformed collision model was reported (once each) */
static boolean warned_about_collision_model_nodes;
static boolean warned_about_collision_model_regions;
static struct collision_bsp_local_bounds collision_bsp_bounds_cache[COLLISION_BSP_BOUNDS_CACHE_SLOTS];

/* ---------- public code */

boolean collision_model_instance_new(
	struct collision_model_instance *instance,
	long object_index)
{
	boolean result = FALSE;

	struct object_datum *object = object_get(object_index);
	struct object_definition *object_definition = object_definition_get(object->definition_index);

	if (object_definition->object.collision_model.index != NONE)
	{
		long node_count;

		instance->object_index = object_index;
		instance->model = collision_model_definition_get(object_definition->object.collision_model.index);
		instance->region_permutation_indices = object->object.region_permutations;
		instance->matrices = object_get_node_matrices(object_index);

		/* port: a collision model (from the map) with more nodes than its
		object has node matrices (its model's nodes: the retail collision
		models have no more) tests only those the object has */
		node_count = object->object.node_matrices.size / (long)sizeof(real_matrix4x3);
		if (instance->model->nodes.count > node_count)
		{
			if (!warned_about_collision_model_nodes)
			{
				error(_error_silent, "collision model %s has %ld nodes, its object %ld",
					tag_get_name(object_definition->object.collision_model.index),
					instance->model->nodes.count,
					node_count);
				warned_about_collision_model_nodes = TRUE;
			}
		}
		else
		{
			node_count = instance->model->nodes.count;
		}
		instance->node_count = (short)MAX(node_count, 0);

		result = TRUE;
	}

	return result;
}

boolean collision_model_test_sphere(
	struct collision_model_instance const *instance,
	real_point3d const *center,
	real radius)
{
	const struct collision_node *collision_node;
	struct collision_bsp *collision_bsp;
	short node_index;
	short perm;
	real_point3d transformed_center;
	real_matrix4x3 inverted_matrix;

	/* port: (instance->node_count, collision_node_region_valid) */
	for (node_index = 0; node_index < instance->node_count; ++node_index)
	{
		collision_node = TAG_BLOCK_GET_ELEMENT(&instance->model->nodes, node_index, struct collision_node);

		if (collision_node_region_valid(collision_node))
		{
			perm = instance->region_permutation_indices[collision_node->region_index];

			if (perm != NONE && collision_node->bsps.count > 0)
			{
				perm = PIN(perm, 0, collision_node->bsps.count - 1);

				collision_bsp = TAG_BLOCK_GET_ELEMENT(&collision_node->bsps, perm, struct collision_bsp);

				if (collision_bsp->bsp3d.nodes.count > 0)
				{
					matrix4x3_inverse(&instance->matrices[node_index], &inverted_matrix);
					matrix4x3_transform_point(&inverted_matrix, center, &transformed_center);
				}
			}
		}
	}

	return FALSE;
}

boolean collision_model_test_point(
	struct collision_model_instance const *instance,
	real_point3d const *point)
{
	const struct collision_node *collision_node;
	struct collision_bsp *collision_bsp;
	short i;
	short perm;
	real_point3d transformed_point;

	/* port: (instance->node_count, collision_node_region_valid) */
	for (i = 0; i < instance->node_count; i++)
	{
		collision_node = TAG_BLOCK_GET_ELEMENT(&instance->model->nodes, i, struct collision_node);

		if (collision_node_region_valid(collision_node))
		{
			perm = instance->region_permutation_indices[collision_node->region_index];

			if (perm != NONE && collision_node->bsps.count > 0)
			{
				perm = PIN(perm, 0, collision_node->bsps.count - 1);

				collision_bsp = TAG_BLOCK_GET_ELEMENT(&collision_node->bsps, perm, struct collision_bsp);

				if (collision_bsp->bsp3d.nodes.count > 0)
				{
					matrix4x3_inverse_transform_point(&instance->matrices[i], point, &transformed_point);

					if (bsp3d_test_point(&collision_bsp->bsp3d, 0, &transformed_point) == NONE)
					{
						return TRUE;
					}
				}
			}
		}
	}

	return FALSE;
}

static LARGE_INTEGER collision_model_test_vector_time;

boolean collision_model_test_vector(
		struct collision_model_instance const *instance,
		unsigned long flags,
		real_point3d const *point,
		real_vector3d const *vector,
		struct collision_model_test_vector_result *result)
{
	short node_index;
	boolean return_value = FALSE;

	collision_log_usage(3);
	collision_log_start_time(&collision_model_test_vector_time);

	result->bsp_result.t = FLT_MAX;

	/* port: (instance->node_count, collision_node_region_valid) */
	for (node_index = 0; node_index < instance->node_count; ++node_index)
	{
		struct collision_node const *collision_node = TAG_BLOCK_GET_ELEMENT(&instance->model->nodes, node_index, struct collision_node);

		if (collision_node_region_valid(collision_node))
		{
			short perm = instance->region_permutation_indices[collision_node->region_index];

			if (perm != NONE && collision_node->bsps.count > 0)
			{
				struct collision_bsp *collision_bsp;

				perm = PIN(perm, 0, collision_node->bsps.count - 1);

				collision_bsp = TAG_BLOCK_GET_ELEMENT(&collision_node->bsps, perm, struct collision_bsp);

				if (collision_bsp->bsp3d.nodes.count > 0)
				{
					real_matrix4x3 inverted_matrix;
					real_point3d transformed_point;
					real_vector3d transformed_vector;

					/* port: conservative world-space bounding-sphere pre-cull
					before inverting the node matrix */
					if (collision_node_missed_by_vector(
						collision_bsp,
						&instance->matrices[node_index],
						point,
						vector,
						0.0f))
					{
						continue;
					}

					matrix4x3_inverse(&instance->matrices[node_index], &inverted_matrix);
					matrix4x3_transform_point(&inverted_matrix, point, &transformed_point);
					matrix4x3_transform_vector(&inverted_matrix, vector, &transformed_vector);

					if (collision_bsp_test_vector(flags, collision_bsp, 0, NULL, &transformed_point, &transformed_vector, result->bsp_result.t, &result->bsp_result))
					{
						result->node_index = node_index;
						result->region_index = collision_node->region_index;
						result->bsp_index = perm;

						return_value = TRUE;
					}
				}
			}
		}
	}

	collision_log_end_time(3, collision_model_test_vector_time.QuadPart);

	return return_value;
}

boolean collision_model_test_pill(
		struct collision_model_instance const *instance,
		real_point3d const *point,
		real_vector3d const *vector,
		real radius,
		struct collision_model_test_pill_result *result)
{
	const struct collision_node *collision_node;
	struct collision_bsp *collision_bsp;
	short i;
	short perm;
	real_point3d transformed_point;
	real_matrix4x3 inverted_matrix;
	real_vector3d transformed_vector;
	boolean return_val;
	real scaled_radius;

	result->bsp_result.t = FLT_MAX;

	return_val = FALSE;

	/* port: (instance->node_count, collision_node_region_valid) */
	for (i = 0; i < instance->node_count; i++)
	{
		collision_node = TAG_BLOCK_GET_ELEMENT(&instance->model->nodes, i, struct collision_node);

		if (collision_node_region_valid(collision_node))
		{
			perm = instance->region_permutation_indices[collision_node->region_index];

			if (perm != NONE && collision_node->bsps.count > 0)
			{
				perm = PIN(perm, 0, collision_node->bsps.count - 1);

				collision_bsp = TAG_BLOCK_GET_ELEMENT(&collision_node->bsps, perm, struct collision_bsp);

				if (collision_bsp->bsp3d.nodes.count > 0)
				{
					/* port: conservative world-space bounding-sphere pre-cull
					inflated by the pill radius before inverting the node matrix */
					if (collision_node_missed_by_vector(
						collision_bsp,
						&instance->matrices[i],
						point,
						vector,
						radius))
					{
						continue;
					}

					matrix4x3_inverse(&instance->matrices[i], &inverted_matrix);
					matrix4x3_transform_point(&inverted_matrix, point, &transformed_point);
					matrix4x3_transform_vector(&inverted_matrix, vector, &transformed_vector);

					scaled_radius = inverted_matrix.scale * radius;

					if (collision_bsp_test_pill(
						collision_bsp,
						&transformed_point,
						&transformed_vector,
						scaled_radius,
						result->bsp_result.t,
						&result->bsp_result))
					{
						result->node_index = i;
						result->region_index = collision_node->region_index;
						result->bsp_index = perm;

						return_val = TRUE;
					}
				}
			}
		}
	}

	return return_val;
}

boolean collision_model_get_features_in_sphere(
		const struct collision_model_instance *instance,
		const real_point3d *center,
		real radius,
		real height,
		real width,
		struct collision_feature_list *features)
{
	const struct collision_node *collision_node;
	struct collision_bsp *collision_bsp;
	short i;
	short perm;
	real_point3d transformed_center;
	real_matrix4x3 inverted_matrix;
	boolean return_val;
	struct collision_bsp_test_sphere_result result;
	real scaled_radius;
	const real_matrix4x3 *matrix;

	return_val = FALSE;

	/* port: (instance->node_count, collision_node_region_valid) */
	for (i = 0; i < instance->node_count; i++)
	{
		collision_node = TAG_BLOCK_GET_ELEMENT(&instance->model->nodes, i, struct collision_node);

		if (collision_node_region_valid(collision_node))
		{
			perm = instance->region_permutation_indices[collision_node->region_index];

			if (perm != NONE && collision_node->bsps.count > 0)
			{
				perm = PIN(perm, 0, collision_node->bsps.count - 1);

				collision_bsp = TAG_BLOCK_GET_ELEMENT(&collision_node->bsps, perm, struct collision_bsp);

				if (collision_bsp->bsp3d.nodes.count > 0)
				{
					matrix = &instance->matrices[i];
					matrix4x3_inverse(matrix, &inverted_matrix);
					matrix4x3_transform_point(&inverted_matrix, center, &transformed_center);

					scaled_radius = inverted_matrix.scale * radius;

					if (collision_bsp_test_sphere(
						collision_bsp,
						0,
						0,
						&transformed_center,
						scaled_radius,
						&result))
					{
						collision_bsp_get_features_in_sphere(
							collision_bsp,
							&result,
							matrix,
							height,
							width,
							instance->object_index,
							features);

						return_val = TRUE;
					}
				}
			}
		}
	}

	return return_val;
}

void render_debug_collision_model(
	struct collision_model_instance const *instance)
{
	const struct collision_node *collision_node;
	struct collision_bsp *collision_bsp;
	short i;
	short perm;

	/* port: (instance->node_count, collision_node_region_valid) */
	for (i = 0; i < instance->node_count; i++)
	{
		collision_node = TAG_BLOCK_GET_ELEMENT(&instance->model->nodes, i, struct collision_node);

		if (collision_node_region_valid(collision_node))
		{
			perm = instance->region_permutation_indices[collision_node->region_index];

			if (perm != NONE && collision_node->bsps.count > 0)
			{
				perm = PIN(perm, 0, collision_node->bsps.count - 1);

				collision_bsp = TAG_BLOCK_GET_ELEMENT(&collision_node->bsps, perm, struct collision_bsp);

				if (collision_bsp->surfaces.count > 0 && collision_bsp->edges.count > 0 && collision_bsp->vertices.count > 0)
				{
					render_debug_collision_bsp(collision_bsp, &instance->matrices[i]);
				}
			}
		}
	}
}

/* ---------- private code */

/* port: whether a collision node is tested: one of no region (NONE) is
not, as before, nor is one whose region (from the map) is none of an
object's MAXIMUM_REGIONS_PER_OBJECT (the retail ones are at most 4) */
static boolean collision_node_region_valid(
	struct collision_node const *collision_node)
{
	if (collision_node->region_index == NONE)
	{
		return FALSE;
	}
	if (collision_node->region_index < 0 ||
		collision_node->region_index >= MAXIMUM_REGIONS_PER_OBJECT)
	{
		if (!warned_about_collision_model_regions)
		{
			error(_error_silent, "a collision node's region #%d is not one of an object's %d",
				collision_node->region_index,
				MAXIMUM_REGIONS_PER_OBJECT);
			warned_about_collision_model_regions = TRUE;
		}
		return FALSE;
	}

	return TRUE;
}

/* port: lazily compute and cache a node BSP's conservative local bounding
sphere from its vertices (outside game_state; keyed by bsp/vertices/nodes so
map reloads auto-invalidate) */
static boolean collision_bsp_get_local_bounds(
	struct collision_bsp const *bsp,
	real_point3d *center,
	real *radius)
{
	long vertex_count = bsp->vertices.count;
	void const *vertices_address = bsp->vertices.address;
	void const *nodes_address = bsp->bsp3d.nodes.address;
	long node_count = bsp->bsp3d.nodes.count;
	unsigned long key;
	unsigned long slot;
	struct collision_bsp_local_bounds *entry;
	struct collision_vertex const *vertices = NULL;
	real min_x;
	real min_y;
	real min_z;
	real max_x;
	real max_y;
	real max_z;
	real_point3d local_center;
	real max_dist_sq;
	real local_radius;
	long i;

	if (vertex_count <= 0 || !vertices_address)
	{
		return FALSE;
	}

	key = (unsigned long)(size_t)bsp ^ ((unsigned long)(size_t)vertices_address >> 4);
	slot = ((key >> 4) ^ (key >> 15)) & (COLLISION_BSP_BOUNDS_CACHE_SLOTS - 1);
	entry = &collision_bsp_bounds_cache[slot];

	if (entry->bsp == bsp &&
		entry->vertices_address == vertices_address &&
		entry->vertex_count == vertex_count &&
		entry->nodes_address == nodes_address &&
		entry->node_count == node_count)
	{
		if (!entry->valid)
		{
			return FALSE;
		}
		*center = entry->center;
		*radius = entry->radius;
		return TRUE;
	}

	if (!bsp->vertices.definition ||
		bsp->vertices.definition->element_size == (long)sizeof(struct collision_vertex))
	{
		vertices = (struct collision_vertex const *)vertices_address;
	}

	entry->bsp = bsp;
	entry->vertices_address = vertices_address;
	entry->vertex_count = vertex_count;
	entry->nodes_address = nodes_address;
	entry->node_count = node_count;
	entry->valid = FALSE;

	{
		struct collision_vertex const *first = vertices ?
			&vertices[0] :
			TAG_BLOCK_GET_ELEMENT(&bsp->vertices, 0, struct collision_vertex);

		if (!valid_real_point3d(&first->point))
		{
			return FALSE;
		}
		min_x = max_x = first->point.x;
		min_y = max_y = first->point.y;
		min_z = max_z = first->point.z;
	}

	for (i = 1; i < vertex_count; i++)
	{
		struct collision_vertex const *vertex = vertices ?
			&vertices[i] :
			TAG_BLOCK_GET_ELEMENT(&bsp->vertices, i, struct collision_vertex);
		real vx = vertex->point.x;
		real vy = vertex->point.y;
		real vz = vertex->point.z;

		if (!valid_real(vx) || !valid_real(vy) || !valid_real(vz))
		{
			return FALSE;
		}
		if (vx < min_x) min_x = vx;
		if (vx > max_x) max_x = vx;
		if (vy < min_y) min_y = vy;
		if (vy > max_y) max_y = vy;
		if (vz < min_z) min_z = vz;
		if (vz > max_z) max_z = vz;
	}

	local_center.x = (min_x + max_x) * 0.5f;
	local_center.y = (min_y + max_y) * 0.5f;
	local_center.z = (min_z + max_z) * 0.5f;
	if (!valid_real_point3d(&local_center))
	{
		return FALSE;
	}

	max_dist_sq = 0.0f;
	for (i = 0; i < vertex_count; i++)
	{
		struct collision_vertex const *vertex = vertices ?
			&vertices[i] :
			TAG_BLOCK_GET_ELEMENT(&bsp->vertices, i, struct collision_vertex);
		real dx = vertex->point.x - local_center.x;
		real dy = vertex->point.y - local_center.y;
		real dz = vertex->point.z - local_center.z;
		real dist_sq = dx * dx + dy * dy + dz * dz;

		if (!valid_real(dist_sq))
		{
			return FALSE;
		}
		if (dist_sq > max_dist_sq)
		{
			max_dist_sq = dist_sq;
		}
	}

	local_radius = square_root(max_dist_sq) * 1.001f + 1.0e-3f;
	if (!valid_real(local_radius) || !(local_radius >= 0.0f))
	{
		return FALSE;
	}

	entry->center = local_center;
	entry->radius = local_radius;
	entry->valid = TRUE;
	*center = local_center;
	*radius = local_radius;
	return TRUE;
}

/* port: returns TRUE only when the world-space vector is conservatively
guaranteed to miss the node BSP's inflated bounding sphere */
static boolean collision_node_missed_by_vector(
	struct collision_bsp const *collision_bsp,
	real_matrix4x3 const *node_matrix,
	real_point3d const *point,
	real_vector3d const *vector,
	real extra_radius)
{
	real_point3d local_center;
	real local_radius;
	real scale;
	real_point3d world_center;
	real world_radius;

	if (!collision_bsp_get_local_bounds(collision_bsp, &local_center, &local_radius))
	{
		return FALSE;
	}

	scale = node_matrix->scale < 0.0f ? -node_matrix->scale : node_matrix->scale;
	if (!valid_real(scale) || !(scale > 0.0f) ||
		!valid_real(extra_radius) || !(extra_radius >= 0.0f))
	{
		return FALSE;
	}

	matrix4x3_transform_point(node_matrix, &local_center, &world_center);
	world_radius = local_radius * scale + extra_radius + 2.0e-3f;
	if (!valid_real(world_radius) || !valid_real_point3d(&world_center))
	{
		return FALSE;
	}

	return !fast_vector_intersects_sphere(point, vector, &world_center, world_radius);
}
