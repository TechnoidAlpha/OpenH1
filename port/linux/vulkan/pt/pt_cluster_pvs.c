/*
PT_CLUSTER_PVS.C

Host-side BSP cluster PVS and world-tree query implementation for Path Tracing.
Strict C89 (gnu89): declarations precede statements in every block.
*/

#include "pt_cluster_pvs.h"
#include "xgpu_dynamic_lights_world.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PT_PVS_MAX_ROW_WORDS 16u
#define PT_PVS_HEADER_WORDS 4u
#define PT_PVS_WORLD_MAX_DEPTH 128u

struct pt_cluster_pvs_state
{
	uint32_t generation;
	uint32_t bsp_id;
	uint32_t cluster_count;
	uint32_t flags;
	int pvs_ready;
	uint32_t pvs_folded[PT_PVS_MAX_CLUSTERS][PT_PVS_MASK_WORDS];

	uint32_t (*tree_texels)[4];
	uint32_t tree_texel_count;
	uint32_t tree_texel_capacity;
	uint32_t tree_cluster_count;
	int tree_valid;

	float cluster_boxes[PT_PVS_MAX_CLUSTERS][6];
	uint8_t cluster_box_valid[PT_PVS_MAX_CLUSTERS];
	uint32_t box_cluster_count;
	int boxes_valid;
};

static struct pt_cluster_pvs_state g_pvs;

static int finite_coord(float v)
{
	return v == v && v > -1.0e30f && v < 1.0e30f;
}

static void fill_all_visible(uint32_t out_mask[PT_PVS_MASK_WORDS])
{
	out_mask[0] = 0xffffffffu;
	out_mask[1] = 0xffffffffu;
	out_mask[2] = 0xffffffffu;
	out_mask[3] = 0xffffffffu;
}

static int validate_cluster_id(uint32_t cid)
{
	if (cid >= PT_PVS_MAX_CLUSTERS)
		return -1;
	if (g_pvs.tree_cluster_count > 0u && cid >= g_pvs.tree_cluster_count)
		return -1;
	if (g_pvs.pvs_ready && g_pvs.cluster_count > 0u && cid >= g_pvs.cluster_count)
		return -1;
	return (int)cid;
}

void pt_cluster_pvs_reset(void)
{
	uint32_t next_gen;

	next_gen = g_pvs.generation + 1u;
	free(g_pvs.tree_texels);
	memset(&g_pvs, 0, sizeof(g_pvs));
	g_pvs.generation = next_gen;
}

void pt_cluster_pvs_receive(const void *data, uint32_t size)
{
	uint32_t header[PT_PVS_HEADER_WORDS];
	uint32_t bsp_id, cluster_count, row_words, flags;
	uint32_t expected_row_words, tail_mask, c, w;
	uint64_t needed_bytes;
	const uint8_t *bytes;

	g_pvs.pvs_ready = 0;
	g_pvs.cluster_count = 0u;
	g_pvs.bsp_id = 0u;
	g_pvs.flags = 0u;
	memset(g_pvs.pvs_folded, 0, sizeof(g_pvs.pvs_folded));

	if (!data || size < PT_PVS_HEADER_WORDS * 4u)
	{
		g_pvs.generation++;
		return;
	}

	memcpy(header, data, sizeof(header));
	bsp_id = header[0];
	cluster_count = header[1];
	row_words = header[2];
	flags = header[3];

	if (cluster_count == 0u || cluster_count > PT_PVS_MAX_CLUSTERS)
	{
		g_pvs.generation++;
		return;
	}

	expected_row_words = (cluster_count + 31u) / 32u;
	if (row_words < expected_row_words || row_words > PT_PVS_MAX_ROW_WORDS)
	{
		g_pvs.generation++;
		return;
	}

	needed_bytes = ((uint64_t)PT_PVS_HEADER_WORDS + (uint64_t)cluster_count * (uint64_t)row_words) * 4u;
	if ((uint64_t)size < needed_bytes)
	{
		g_pvs.generation++;
		return;
	}

	tail_mask = (cluster_count & 31u) ? ((1u << (cluster_count & 31u)) - 1u) : 0xffffffffu;
	bytes = (const uint8_t *)data;

	for (c = 0u; c < cluster_count; c++)
	{
		const uint8_t *row_ptr = bytes + (PT_PVS_HEADER_WORDS + c * row_words) * 4u;
		uint32_t *dst = g_pvs.pvs_folded[c];
		uint32_t self_bit = c & 127u;

		for (w = 0u; w < expected_row_words; w++)
		{
			uint32_t word;

			memcpy(&word, row_ptr + w * 4u, sizeof(word));
			if (w + 1u == expected_row_words)
				word &= tail_mask;
			/* Bit b of word w is cluster j = (w << 5) | b;
			   (j & 127u) maps to folded word (w & 3u), bit b. */
			dst[w & 3u] |= word;
		}
		dst[self_bit >> 5u] |= (1u << (self_bit & 31u));
	}

	g_pvs.bsp_id = bsp_id;
	g_pvs.cluster_count = cluster_count;
	g_pvs.flags = flags;
	g_pvs.pvs_ready = 1;
	g_pvs.generation++;
}

uint32_t pt_cluster_pvs_generation(void)
{
	return g_pvs.generation;
}

uint32_t pt_cluster_pvs_count(void)
{
	return g_pvs.pvs_ready ? g_pvs.cluster_count : 0u;
}

int pt_cluster_pvs_ready(void)
{
	return g_pvs.pvs_ready ? 1 : 0;
}

void pt_cluster_pvs_set_world_tree(const float *texels, uint32_t texel_count, uint32_t cluster_count,
	const float (*cluster_boxes)[6])
{
	uint32_t clamped_clusters;
	uint32_t c;
	int any_valid_box;

	if (!texels && !cluster_boxes)
	{
		free(g_pvs.tree_texels);
		g_pvs.tree_texels = NULL;
		g_pvs.tree_texel_count = 0u;
		g_pvs.tree_texel_capacity = 0u;
		g_pvs.tree_cluster_count = 0u;
		g_pvs.tree_valid = 0;
		memset(g_pvs.cluster_box_valid, 0, sizeof(g_pvs.cluster_box_valid));
		g_pvs.box_cluster_count = 0u;
		g_pvs.boxes_valid = 0;
		return;
	}

	clamped_clusters = cluster_count > PT_PVS_MAX_CLUSTERS ? PT_PVS_MAX_CLUSTERS : cluster_count;

	if (texels && texel_count > 0u)
	{
		if (texel_count > g_pvs.tree_texel_capacity)
		{
			uint32_t (*grown)[4];

			grown = (uint32_t (*)[4])malloc((size_t)texel_count * sizeof(*grown));
			if (!grown)
			{
				g_pvs.tree_valid = 0;
				g_pvs.tree_texel_count = 0u;
				g_pvs.boxes_valid = 0;
				return;
			}
			free(g_pvs.tree_texels);
			g_pvs.tree_texels = grown;
			g_pvs.tree_texel_capacity = texel_count;
		}
		memcpy(g_pvs.tree_texels, texels, (size_t)texel_count * 16u);
		g_pvs.tree_texel_count = texel_count;
		g_pvs.tree_cluster_count = clamped_clusters;
		g_pvs.tree_valid = 1;

		/* A new tree without boxes clears any stale boxes from a previous BSP. */
		if (!cluster_boxes)
		{
			memset(g_pvs.cluster_box_valid, 0, sizeof(g_pvs.cluster_box_valid));
			g_pvs.box_cluster_count = 0u;
			g_pvs.boxes_valid = 0;
		}
	}
	else if (clamped_clusters > 0u && g_pvs.tree_cluster_count == 0u)
	{
		g_pvs.tree_cluster_count = clamped_clusters;
	}

	if (cluster_boxes && clamped_clusters > 0u)
	{
		memset(g_pvs.cluster_box_valid, 0, sizeof(g_pvs.cluster_box_valid));
		any_valid_box = 0;
		for (c = 0u; c < clamped_clusters; c++)
		{
			const float *b = cluster_boxes[c];

			if (finite_coord(b[0]) && finite_coord(b[1]) && finite_coord(b[2]) &&
				finite_coord(b[3]) && finite_coord(b[4]) && finite_coord(b[5]) &&
				b[0] <= b[3] && b[1] <= b[4] && b[2] <= b[5])
			{
				memcpy(g_pvs.cluster_boxes[c], b, sizeof(g_pvs.cluster_boxes[c]));
				g_pvs.cluster_box_valid[c] = 1u;
				any_valid_box = 1;
			}
		}
		g_pvs.box_cluster_count = clamped_clusters;
		g_pvs.boxes_valid = any_valid_box;
	}
}

int pt_cluster_at_point(const float p[3])
{
	uint32_t node_count, node, depth;

	if (!p || !g_pvs.tree_valid || !g_pvs.tree_texels || g_pvs.tree_texel_count < 1u)
		return -1;
	if (!finite_coord(p[0]) || !finite_coord(p[1]) || !finite_coord(p[2]))
		return -1;

	node_count = g_pvs.tree_texels[0][0];
	node = g_pvs.tree_texels[0][1];

	if (node & XGPU_DYNAMIC_LIGHTS_WORLD_CLUSTER)
	{
		if (node == XGPU_DYNAMIC_LIGHTS_WORLD_NONE)
			return -1;
		return validate_cluster_id(node & 0x7fffffffu);
	}
	if (node_count == 0u || g_pvs.tree_texel_count < 1u + 2u * node_count)
		return -1;

	for (depth = 0u; depth < PT_PVS_WORLD_MAX_DEPTH; depth++)
	{
		uint32_t at, child;
		float plane[4];
		float dist;

		if (node >= node_count)
			return -1;
		at = 1u + 2u * node;
		memcpy(plane, g_pvs.tree_texels[at], sizeof(plane));
		dist = plane[0] * p[0] + plane[1] * p[1] + plane[2] * p[2] - plane[3];
		child = (dist >= 0.0f) ? g_pvs.tree_texels[at + 1u][1] : g_pvs.tree_texels[at + 1u][0];
		if (child & XGPU_DYNAMIC_LIGHTS_WORLD_CLUSTER)
		{
			if (child == XGPU_DYNAMIC_LIGHTS_WORLD_NONE)
				return -1;
			return validate_cluster_id(child & 0x7fffffffu);
		}
		node = child;
	}
	return -1;
}

int pt_cluster_at_lamp(const float centroid[3], const float normal[3])
{
	static const float offsets[5] = { 0.05f, 0.15f, 0.30f, -0.05f, 0.0f };
	float n[3];
	float len2, inv_len;
	int i;

	if (!centroid)
		return -1;
	if (!normal)
		return pt_cluster_at_point(centroid);

	len2 = normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2];
	if (!(len2 > 1.0e-12f))
		return pt_cluster_at_point(centroid);

	inv_len = 1.0f / sqrtf(len2);
	n[0] = normal[0] * inv_len;
	n[1] = normal[1] * inv_len;
	n[2] = normal[2] * inv_len;

	for (i = 0; i < 5; i++)
	{
		float probe[3];
		int cid;

		probe[0] = centroid[0] + n[0] * offsets[i];
		probe[1] = centroid[1] + n[1] * offsets[i];
		probe[2] = centroid[2] + n[2] * offsets[i];
		cid = pt_cluster_at_point(probe);
		if (cid >= 0)
			return cid;
	}
	return -1;
}

void pt_cluster_pvs_mask_for_cluster(int cluster, uint32_t out_mask[4])
{
	if (!out_mask)
		return;
	if (!g_pvs.pvs_ready || cluster < 0 || (uint32_t)cluster >= g_pvs.cluster_count)
	{
		fill_all_visible(out_mask);
		return;
	}
	out_mask[0] = g_pvs.pvs_folded[cluster][0];
	out_mask[1] = g_pvs.pvs_folded[cluster][1];
	out_mask[2] = g_pvs.pvs_folded[cluster][2];
	out_mask[3] = g_pvs.pvs_folded[cluster][3];
}

void pt_cluster_pvs_build_regir_cells(const float c0_origin[3], float c0_cell, const float c1_origin[3],
	float c1_cell, uint32_t *out_4096x4)
{
	uint16_t active_clusters[PT_PVS_MAX_CLUSTERS];
	uint16_t z_clusters[PT_PVS_MAX_CLUSTERS];
	uint16_t zy_clusters[PT_PVS_MAX_CLUSTERS];
	uint32_t active_count, box_limit, c, cascade, x, y, z, i;

	if (!out_4096x4)
		return;

	if (!g_pvs.pvs_ready || g_pvs.cluster_count == 0u)
	{
		for (i = 0u; i < PT_PVS_REGIR_TOTAL_CELLS; i++)
			fill_all_visible(out_4096x4 + i * PT_PVS_MASK_WORDS);
		return;
	}

	active_count = 0u;
	if (g_pvs.boxes_valid)
	{
		box_limit = g_pvs.box_cluster_count < g_pvs.cluster_count ?
			g_pvs.box_cluster_count : g_pvs.cluster_count;
		for (c = 0u; c < box_limit; c++)
		{
			if (g_pvs.cluster_box_valid[c])
				active_clusters[active_count++] = (uint16_t)c;
		}
	}

	for (cascade = 0u; cascade < PT_PVS_REGIR_CASCADES; cascade++)
	{
		const float *origin = cascade == 0u ? c0_origin : c1_origin;
		float cell = cascade == 0u ? c0_cell : c1_cell;
		uint32_t base_cell = cascade * PT_PVS_REGIR_CELLS_PER_CASCADE;

		if (!origin || !(cell > 0.0f) ||
			!finite_coord(origin[0]) || !finite_coord(origin[1]) || !finite_coord(origin[2]))
		{
			for (i = 0u; i < PT_PVS_REGIR_CELLS_PER_CASCADE; i++)
				fill_all_visible(out_4096x4 + (base_cell + i) * PT_PVS_MASK_WORDS);
			continue;
		}

		for (z = 0u; z < PT_PVS_REGIR_SIDE_Z; z++)
		{
			float bmin_z = origin[2] + (float)z * cell;
			float bmax_z = bmin_z + cell;
			float center_z = bmin_z + 0.5f * cell;
			uint32_t z_count = 0u;

			for (i = 0u; i < active_count; i++)
			{
				uint32_t cl = active_clusters[i];
				const float *cb = g_pvs.cluster_boxes[cl];

				if (cb[2] <= bmax_z && cb[5] >= bmin_z)
					z_clusters[z_count++] = (uint16_t)cl;
			}

			for (y = 0u; y < PT_PVS_REGIR_SIDE_Y; y++)
			{
				float bmin_y = origin[1] + (float)y * cell;
				float bmax_y = bmin_y + cell;
				float center_y = bmin_y + 0.5f * cell;
				uint32_t zy_count = 0u;

				for (i = 0u; i < z_count; i++)
				{
					uint32_t cl = z_clusters[i];
					const float *cb = g_pvs.cluster_boxes[cl];

					if (cb[1] <= bmax_y && cb[4] >= bmin_y)
						zy_clusters[zy_count++] = (uint16_t)cl;
				}

				for (x = 0u; x < PT_PVS_REGIR_SIDE_X; x++)
				{
					float bmin_x = origin[0] + (float)x * cell;
					float bmax_x = bmin_x + cell;
					float center[3];
					uint32_t mask[PT_PVS_MASK_WORDS];
					uint32_t cell_id;
					uint32_t *dst;
					int hit, cid;

					mask[0] = 0u;
					mask[1] = 0u;
					mask[2] = 0u;
					mask[3] = 0u;
					hit = 0;

					for (i = 0u; i < zy_count; i++)
					{
						uint32_t cl = zy_clusters[i];
						const float *cb = g_pvs.cluster_boxes[cl];

						if (cb[0] <= bmax_x && cb[3] >= bmin_x)
						{
							mask[0] |= g_pvs.pvs_folded[cl][0];
							mask[1] |= g_pvs.pvs_folded[cl][1];
							mask[2] |= g_pvs.pvs_folded[cl][2];
							mask[3] |= g_pvs.pvs_folded[cl][3];
							hit = 1;
						}
					}

					center[0] = bmin_x + 0.5f * cell;
					center[1] = center_y;
					center[2] = center_z;
					cid = pt_cluster_at_point(center);
					if (cid >= 0 && (uint32_t)cid < g_pvs.cluster_count)
					{
						mask[0] |= g_pvs.pvs_folded[cid][0];
						mask[1] |= g_pvs.pvs_folded[cid][1];
						mask[2] |= g_pvs.pvs_folded[cid][2];
						mask[3] |= g_pvs.pvs_folded[cid][3];
						hit = 1;
					}

					/* When cluster AABBs are not yet ready (async build in flight),
					   probe the 8 inset cell corners so multi-room cells stay
					   conservative without missing neighboring clusters. */
					if (active_count == 0u && g_pvs.tree_valid)
					{
						float eps = 0.05f * cell;
						int corner;

						for (corner = 0; corner < 8; corner++)
						{
							float probe[3];

							probe[0] = (corner & 1) ? (bmax_x - eps) : (bmin_x + eps);
							probe[1] = (corner & 2) ? (bmax_y - eps) : (bmin_y + eps);
							probe[2] = (corner & 4) ? (bmax_z - eps) : (bmin_z + eps);
							cid = pt_cluster_at_point(probe);
							if (cid >= 0 && (uint32_t)cid < g_pvs.cluster_count)
							{
								mask[0] |= g_pvs.pvs_folded[cid][0];
								mask[1] |= g_pvs.pvs_folded[cid][1];
								mask[2] |= g_pvs.pvs_folded[cid][2];
								mask[3] |= g_pvs.pvs_folded[cid][3];
								hit = 1;
							}
						}
					}

					cell_id = base_cell + (x | (y << 4u) | (z << 8u));
					dst = out_4096x4 + cell_id * PT_PVS_MASK_WORDS;
					if (!hit)
					{
						fill_all_visible(dst);
					}
					else
					{
						dst[0] = mask[0];
						dst[1] = mask[1];
						dst[2] = mask[2];
						dst[3] = mask[3];
					}
				}
			}
		}
	}
}
