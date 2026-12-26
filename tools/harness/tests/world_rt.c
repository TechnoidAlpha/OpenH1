/* display.ambient_occlusion "ray_traced"'s scene (port/linux/game/world_rt.c;
test_world_rt.py): a mesh's triangles turned to face out, the box, the
instances' transforms; and a frame of a fake world's objects: the meshes
made once a map as they are first needed (the structure's, a definition's
nodes', the box for one with none), each frame's instances of them on the
objects' nodes, the static scenery left out, all let go of at the map's
end, each BSP's kept by its index (a switch back makes nothing again); and
with debug.rt_render_geometry, the structure's render mesh from its first
frame (its opaque triangles first), no collision mesh made beside it. */

#include "harness.h"
#include "world_ao.h"
#include "world_proxies_source.h"
#include "world_rt.h"

#include <math.h>

void platform_log(const char *format, ...)
{
	(void)format;
}

/* debug.rt_render_geometry */
static int render_on;

const char *config_string(const char *name)
{
	return !strcmp(name, "debug.rt_render_geometry") && render_on ? "auto" : "off";
}

/* (the backend's budget: room for all of the fake world's) */
/* (display.ray_traced_lighting, lt_lights.c's: on, so debug.rt_render_geometry
"auto" traces the scene as drawn, as these tests have it) */
int lt_lights_pass_on(void)
{
	return 1;
}

unsigned long halo_world_rt_budget(void)
{
	return 64;
}

unsigned long long platform_shared_clock_microseconds(void)
{
	return 0;
}

/* ---------- the fake world

The loaded BSP (2 triangles); definition 7: two nodes, the first with a
tetrahedron wound inward, the second with none; definition 9: one node and
none (its box); objects 0x10003 (of 7, its nodes at x 10 and 20), 0x20005
(of 9, an item, at y 5, scaled 2), 0x30006 (of 7, static scenery baked)
and 0x40008 (of 11, neither an item nor any collision geometry: none).
With permuted_world, object 0x50010 alone (of 13: one node of two
collision permutations, a tetrahedron, a Jackal's shield up, and one
triangle, its frame with the shield off), its node's permutation
fake_permutation. */

static int permuted_world;
static signed char fake_permutation;

static short bsp_index = 0;
static int structure_asked, definitions_asked;

short world_rt_source_bsp(void)
{
	return bsp_index;
}

long world_rt_source_structure(short index, float *triangles, long maximum)
{
	static const float floor[2][9] = { { 0, 0, 0, 1, 0, 0, 1, 1, 0 }, { 0, 0, 0, 1, 1, 0, 0, 1, 0 } };

	CHECK(index == bsp_index, "another BSP's: %d", index);
	structure_asked++;
	if (triangles)
		memcpy(triangles, floor, sizeof(float) * 9 * (maximum < 2 ? maximum : 2));
	return 2;
}

/* (no breakable panes) */
short world_rt_source_pane_count(short index)
{
	(void)index;
	return 0;
}

long world_rt_source_pane_mesh(short index, short pane, struct world_rt_source_mesh *mesh)
{
	(void)index;
	(void)pane;
	(void)mesh;
	return 0;
}

int world_rt_source_pane_whole(short pane)
{
	(void)pane;
	return 1;
}

int world_rt_source_pane_centre(short index, short pane, float centre[3])
{
	(void)index;
	(void)pane;
	(void)centre;
	return 0;
}

long world_rt_source_shard_mesh(short index, short pane, struct world_rt_shard_sprite const *sprite,
	struct world_rt_source_mesh *mesh)
{
	(void)index;
	(void)pane;
	(void)sprite;
	(void)mesh;
	return 0;
}

int world_rt_source_shard_particle(long definition_index)
{
	(void)definition_index;
	return 0;
}

long world_rt_source_shards(struct world_rt_shard *shards, long most)
{
	(void)shards;
	(void)most;
	return 0;
}

static int casings_on;

int world_rt_source_casing_kind(long definition_index)
{
	if (!casings_on)
		return WORLD_RT_CASING_NONE;
	if (definition_index == 701)
		return WORLD_RT_CASING_AR;
	if (definition_index == 702)
		return WORLD_RT_CASING_SHOTGUN;
	return WORLD_RT_CASING_NONE;
}

long world_rt_source_casings(struct world_rt_casing *casings, long most)
{
	if (!casings_on || most < 2)
		return 0;
	memset(casings, 0, sizeof(*casings) * 2);
	casings[0].definition_index = 701;
	casings[0].position[0] = 1.0f; casings[0].position[1] = 2.0f; casings[0].position[2] = 3.0f;
	casings[0].direction[0] = 0.0f; casings[0].direction[1] = 1.0f; casings[0].direction[2] = 0.0f;
	casings[0].rotation = 0.7f;
	casings[0].radius = 1.0f;
	casings[0].age = 0.25f;
	casings[0].seed = 12345u;
	casings[0].kind = WORLD_RT_CASING_AR;
	casings[0].at_rest = 0;

	casings[1].definition_index = 702;
	casings[1].position[0] = -1.0f; casings[1].position[1] = 0.5f; casings[1].position[2] = 0.0f;
	casings[1].direction[0] = 1.0f; casings[1].direction[1] = 0.0f; casings[1].direction[2] = 0.0f;
	casings[1].rotation = 0.4f;
	casings[1].radius = 1.0f;
	casings[1].age = 1.5f;
	casings[1].seed = 54321u;
	casings[1].kind = WORLD_RT_CASING_SHOTGUN;
	casings[1].at_rest = 1;
	return 2;
}

/* (the render mesh: two opaque triangles of material 0, an alpha-tested
one of material 1, one transparent left out; and the times it was read,
and filled) */
static int render_asked, render_filled;

long world_rt_source_structure_mesh(short index, struct world_rt_source_mesh *mesh)
{
	static const float positions[7][3] = { { 0, 0, 0 }, { 0, 0, 1 }, { 0, 1, 1 }, { 0, 1, 0 }, { 5, 0, 0 }, { 5, 0, 1 },
		{ 5, 1, 1 } };
	static const unsigned long corners[3][3] = { { 0, 1, 2 }, { 0, 2, 3 }, { 4, 5, 6 } };
	int vertex, triangle, material, map;

	CHECK(index == bsp_index, "another BSP's render mesh: %d", index);
	render_asked++;
	if (mesh->vertices)
	{
		CHECK(mesh->vertex_count >= 7 && mesh->triangle_count >= 3 && mesh->material_count >= 2, "room: %ld %ld %ld",
			mesh->vertex_count, mesh->triangle_count, mesh->material_count);
		render_filled++;
		for (vertex = 0; vertex < 7; vertex++)
		{
			memset(&mesh->vertices[vertex], 0, sizeof(mesh->vertices[vertex]));
			memcpy(mesh->vertices[vertex].position, positions[vertex], sizeof(positions[vertex]));
			mesh->vertices[vertex].normal[0] = mesh->vertices[vertex].tangent[1] = 1.0f;
			mesh->vertices[vertex].binormal[2] = vertex == 6 ? -1.0f : 1.0f;
			mesh->vertices[vertex].uv[0] = (float)vertex;
		}
		for (triangle = 0; triangle < 3; triangle++)
		{
			memcpy(mesh->triangles[triangle], corners[triangle], sizeof(corners[triangle]));
			mesh->triangle_materials[triangle] = triangle == 2;
		}
		for (material = 0; material < 2; material++)
		{
			struct world_rt_source_material *out = &mesh->materials[material];

			memset(out, 0, sizeof(*out));
			for (map = 0; map < WORLD_RT_MAPS; map++)
				out->maps[map].bitmap = -1;
			out->shader = 100 + material;
			out->kind = 3;
			out->alpha_cutoff = 0.5f;
			out->alpha_map = material ? WORLD_RT_MAP_BUMP : -1;
			out->flags = material ? WORLD_RT_MATERIAL_ALPHA_TESTED : 0;
			out->alpha_scale[0] = out->alpha_scale[1] = material ? 2.0f : 1.0f;
			out->maps[WORLD_RT_MAP_BASE].bitmap = 200;
			out->maps[WORLD_RT_MAP_BUMP].bitmap = material ? 201 : -1;
			out->maps[WORLD_RT_MAP_LIGHTMAP].bitmap = 300;
		}
	}
	mesh->vertex_count = 7;
	mesh->triangle_count = 3;
	mesh->opaque_count = 2;
	mesh->material_count = 2;
	mesh->left_out = 1;
	return 3;
}

/* (definition 7's model, with model_on: two triangles on node 0 (the
second wound against its normals), one on node 1, whose default inverse
moves it 10 back along x; every other definition none) */
static int model_on, model_asked;

/* (every model drawn at one detail) */
short world_rt_source_detail(long definition, long object_index)
{
	(void)definition;
	(void)object_index;
	return 0;
}

short world_rt_source_detail_most(long definition, long object_index)
{
	(void)definition;
	(void)object_index;
	return 0;
}

short world_rt_source_details(long definition, short *details, short maximum)
{
	(void)definition;
	if (maximum < 1)
		return 0;
	details[0] = 0;
	return 1;
}

/* (the map's object definitions: none listed here, so the map's load
makes none ahead of their drawing, as these cases count them) */
long world_rt_source_definitions(long *definitions, long maximum)
{
	(void)definitions;
	(void)maximum;
	return 0;
}

long world_rt_source_model_mesh(long definition, short detail, struct world_rt_source_mesh *mesh,
	float (*inverses)[3][4])
{
	static const float positions[9][3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 1, 0, 1 }, { 0, 1, 1 },
		{ 10, 0, 0 }, { 11, 0, 0 }, { 10, 1, 0 } };
	static const unsigned long corners[3][3] = { { 0, 1, 2 }, { 3, 5, 4 }, { 6, 7, 8 } };
	int vertex, triangle, node;

	(void)detail;
	if (!model_on || definition != 7)
		return 0;
	model_asked++;
	if (mesh->vertices)
	{
		for (vertex = 0; vertex < 9; vertex++)
		{
			memset(&mesh->vertices[vertex], 0, sizeof(mesh->vertices[vertex]));
			memcpy(mesh->vertices[vertex].position, positions[vertex], sizeof(positions[vertex]));
			mesh->vertices[vertex].normal[2] = mesh->vertices[vertex].tangent[0] = mesh->vertices[vertex].binormal[1] = 1.0f;
			/* (the last triangle's corners on node 1, one by its second node alone) */
			mesh->vertices[vertex].nodes[0] = mesh->vertices[vertex].nodes[1] = vertex >= 6;
			mesh->vertices[vertex].weight = 1.0f;
		}
		mesh->vertices[8].nodes[0] = 0;
		/* (model_on 2: blended halfway, a skinned joint) */
		mesh->vertices[8].weight = model_on == 2 ? 0.5f : 0.0f;
		for (triangle = 0; triangle < 3; triangle++)
		{
			memcpy(mesh->triangles[triangle], corners[triangle], sizeof(corners[triangle]));
			mesh->triangle_materials[triangle] = 0;
		}
		memset(&mesh->materials[0], 0, sizeof(mesh->materials[0]));
		for (vertex = 0; vertex < WORLD_RT_MAPS; vertex++)
			mesh->materials[0].maps[vertex].bitmap = -1;
		mesh->materials[0].shader = 400;
		mesh->materials[0].alpha_map = -1;
	}
	if (inverses)
	{
		for (node = 0; node < 2; node++)
		{
			memset(inverses[node], 0, sizeof(inverses[node]));
			inverses[node][0][0] = inverses[node][1][1] = inverses[node][2][2] = 1.0f;
			inverses[node][0][3] = node ? (model_on == 2 ? -5.0f : -10.0f) : 0.0f;
		}
	}
	mesh->vertex_count = 9;
	mesh->triangle_count = 3;
	mesh->opaque_count = 3;
	mesh->material_count = 1;
	return 3;
}

/* (no model has additive parts: no glows here) */
long world_rt_source_model_glows(long definition, short detail, struct world_rt_source_mesh *mesh)
{
	(void)definition;
	(void)detail;
	mesh->vertex_count = mesh->triangle_count = mesh->opaque_count = mesh->material_count = mesh->left_out = 0;
	return 0;
}

/* (no objects' shading, and no generic shader's stages, here) */
int world_rt_source_shading(long id, struct world_rt_source_shading *shading)
{
	(void)id;
	memset(shading, 0, sizeof(*shading));
	return 0;
}

int world_rt_source_glow(long shader, struct world_rt_source_shading const *shading, struct world_rt_glow *glow,
	struct world_rt_source_map maps[4])
{
	(void)shader;
	(void)shading;
	(void)glow;
	(void)maps;
	return 0;
}

/* (nor the structure: it has no additive surfaces) */
long world_rt_source_structure_glows(short index, struct world_rt_source_mesh *mesh)
{
	CHECK(index == bsp_index, "another BSP's glows: %d", index);
	mesh->vertex_count = mesh->triangle_count = mesh->opaque_count = mesh->material_count = mesh->left_out = 0;
	return 0;
}

int world_rt_source_glow_still(long shader, struct world_rt_source_shading const *shading, struct world_rt_glow *glow,
	struct world_rt_source_map maps[4])
{
	return world_rt_source_glow(shader, shading, glow, maps);
}

void halo_world_rt_glows(struct world_rt_glow const *glows, unsigned long count)
{
	(void)glows;
	(void)count;
}

/* (bitmap 200 loaded, 201 once bump_loaded) */
static int bump_loaded;
static const unsigned long base_header[5], bump_header[5];

void const *world_rt_source_texture(struct world_rt_source_map const *map)
{
	return map->bitmap == 200 ? (void const *)base_header : map->bitmap == 201 && bump_loaded ? (void const *)bump_header :
		NULL;
}

void const *world_rt_source_texture_now(struct world_rt_source_map const *map)
{
	return world_rt_source_texture(map);
}

/* (the renderer's facts, #1699: no lightmap page's size, no object still;
each handing's pairs there and within their bound) */
unsigned long world_rt_source_lightmap_size(struct world_rt_source_map const *map)
{
	(void)map;
	return 0;
}

int world_rt_source_still(long object_index)
{
	(void)object_index;
	return 0;
}

void world_rt_source_still_forget(void)
{
}

/* (the placed objects held as the still bake has them: world_rt_game.c's) */
void world_rt_source_still_check(void)
{
}

int world_rt_source_placed(long object_index)
{
	(void)object_index;
	return 0;
}

/* (the instances' facts handed just before (their count; -1 none since the
last instances): every whole list has its own, of its count, the wire's
contract with the backend, xgpu_stream.h's _INSTANCE_FACTS) */
static long facts_handed = -1;

void halo_world_rt_facts(unsigned int kind, unsigned int const *pairs, unsigned long count)
{
	CHECK(pairs && count && (kind == WORLD_RT_FACTS_INSTANCES || kind == WORLD_RT_FACTS_TEXTURES) && count <= 4096,
		"facts %u, %lu of them", kind, count);
	if (kind == WORLD_RT_FACTS_INSTANCES)
		facts_handed = (long)count;
}

/* (a light's gel's cube map: none loaded here) */
void const *world_rt_source_cube_texture(struct world_rt_source_map const *map)
{
	(void)map;
	return NULL;
}

unsigned long world_rt_source_image(unsigned int image)
{
	return image;
}

unsigned long world_rt_source_texture_evictions(void)
{
	return 0;
}

short world_rt_source_definition(long definition, float sphere[4], int *item)
{
	definitions_asked++;
	/* (9 an item; 11 not, with no collision geometry either) */
	*item = definition == 9;
	sphere[0] = 0.0f;
	sphere[1] = 0.0f;
	sphere[2] = 0.5f;
	sphere[3] = 1.0f;
	return definition == 7 ? 2 : definition == 9 || definition == 11 || definition == 13 ? 1 : 0;
}

short world_rt_source_node_permutations(long definition, short node_index)
{
	return definition == 13 && node_index == 0 ? 2 : definition == 7 && node_index == 0 ? 1 : 0;
}

short world_proxies_source_permutations(long id, signed char *permutations, short maximum)
{
	CHECK(id == 0x50010 && maximum >= 1, "the permutations of %lx asked", (unsigned long)id);
	permutations[0] = fake_permutation;
	return 1;
}

long world_rt_source_node(long definition, short node_index, short permutation, float *triangles, long maximum)
{
	/* (a tetrahedron, each face wound inward) */
	static const float inward[4][9] =
	{
		{ 0, 0, 0, 1, 0, 0, 0, 1, 0 },
		{ 0, 0, 0, 0, 0, 1, 1, 0, 0 },
		{ 0, 0, 0, 0, 1, 0, 0, 0, 1 },
		{ 1, 0, 0, 0, 0, 1, 0, 1, 0 },
	};

	/* (13's: its second permutation one triangle, wound inward too) */
	if (definition == 13 && node_index == 0 && permutation == 1)
	{
		if (triangles)
		{
			CHECK(maximum >= 1, "room for %ld", maximum);
			memcpy(triangles, inward[0], sizeof(inward[0]));
		}
		return 1;
	}
	if ((definition != 7 && definition != 13) || node_index != 0 || permutation != 0)
		return 0;
	if (triangles)
	{
		CHECK(maximum >= 4, "room for %ld", maximum);
		memcpy(triangles, inward, sizeof(inward));
	}
	return 4;
}

char const *world_rt_source_name(long definition)
{
	(void)definition;
	return "a definition";
}

int world_rt_source_shader_type(long shader)
{
	(void)shader;
	return -1;
}

/* (no model materials: no instance colours) */
long world_rt_source_definition_shaders(long definition, long *shaders, long maximum)
{
	(void)definition;
	(void)shaders;
	(void)maximum;
	return 0;
}

int world_rt_source_model_colours(long id, long shader, double game_time, unsigned int *si, unsigned int *cc)
{
	(void)id;
	(void)shader;
	(void)game_time;
	*si = 0;
	*cc = 0x00FFFFFFu;
	return 0;
}

int world_rt_source_model_colours_with_shading(long id, long shader, double game_time,
	struct world_rt_source_shading const *shading, unsigned int *si, unsigned int *cc)
{
	(void)shading;
	return world_rt_source_model_colours(id, shader, game_time, si, cc);
}

void halo_world_rt_instance_colours(unsigned int const *words, unsigned long count)
{
	(void)words;
	(void)count;
}

long world_proxies_source_instances(struct world_proxies_source_instance *instances, long maximum)
{
	static const long ids[4] = { 0x10003, 0x20005, 0x30006, 0x40008 }, definitions[4] = { 7, 9, 7, 11 };
	long index;

	if (permuted_world)
	{
		memset(&instances[0], 0, sizeof(instances[0]));
		instances[0].id = 0x50010;
		instances[0].definition = 13;
		return 1;
	}
	for (index = 0; index < 4 && index < maximum; index++)
	{
		memset(&instances[index], 0, sizeof(instances[index]));
		instances[index].id = ids[index];
		instances[index].definition = definitions[index];
		instances[index].baked = index == 2;
	}
	return index;
}

/* (world_proxies_game.c's: the fake world's static placement is the one
already baked) */
int world_proxies_source_lightmapped(long id)
{
	(void)id;
	return 0;
}

/* (dynamic_lights.c's: no light fixture is lit live in the fake world) */
int dynamic_lights_fixture_lit(long id)
{
	(void)id;
	return 0;
}

/* (9's box moved along x by so much) */
static float nine_moved;

short world_proxies_source_nodes(long id, struct world_proxies_frame *frames, short maximum)
{
	short node, count = id == 0x20005 || id == 0x50010 ? 1 : 2;

	CHECK(maximum >= count, "room for %d", maximum);
	for (node = 0; node < count; node++)
	{
		float scale = id == 0x20005 ? 2.0f : 1.0f;

		memset(&frames[node], 0, sizeof(frames[node]));
		frames[node].axes[0][0] = frames[node].axes[1][1] = frames[node].axes[2][2] = scale;
		frames[node].position[0] = id == 0x20005 ? nine_moved : 10.0f * (float)(node + 1);
		frames[node].position[1] = id == 0x20005 ? 5.0f : 0.0f;
	}
	return count;
}

/* what was handed to the renderer */
static struct
{
	unsigned long id, count;
	float first[9];
} meshes[16];
static int mesh_count, releases;
/* (the last mesh as drawn: its counts, triangles' materials and the
materials it carried; the textures' slots last sent, and the times) */
static struct world_rt_mesh_header drawn;
static unsigned short drawn_materials[3];
static struct world_rt_material carried[4];
static struct world_rt_texture textures_sent[8];
static unsigned long textures_count;
static int textures_sendings;
/* (the meshes let go of alone) */
static unsigned long released[16];
static int released_count;
static struct world_ao_instance instances[16];
static unsigned long instance_count, instance_handings, move_handings;

void halo_world_ao_mesh(unsigned long id, unsigned long count, float const *triangles)
{
	if (!id)
	{
		releases++;
		return;
	}
	CHECK(mesh_count < 16, "too many meshes");
	meshes[mesh_count].id = id;
	meshes[mesh_count].count = count;
	memcpy(meshes[mesh_count].first, triangles, sizeof(meshes[mesh_count].first));
	mesh_count++;
}

void halo_world_rt_mesh(unsigned long id, void const *data, unsigned long size)
{
	struct world_rt_mesh_header const *header = data;
	float const *positions = (float const *)(header + 1);
	unsigned int const *corners = (unsigned int const *)(positions + header->vertex_count * 3);
	struct world_rt_vertex const *vertices = (struct world_rt_vertex const *)(corners + header->triangle_count * 3);
	unsigned short const *materials = (unsigned short const *)(vertices + header->vertex_count);
	struct world_rt_material const *made = (struct world_rt_material const *)((unsigned char const *)materials +
		((header->triangle_count * 2 + 3) & ~3u));
	unsigned long base_size = (unsigned long)((unsigned char const *)(made + header->material_count) -
		(unsigned char const *)data);
	int has_rigid_ext = ((header->pad[0] >> 16) == WORLD_RT_MESH_META_MAGIC) &&
		((header->pad[3] & WORLD_RT_MESH_META_FLAG_RIGID_EXT) != 0u);
	int corner;

	CHECK(id && mesh_count < 16, "a mesh as drawn %lu", id);
	if (has_rigid_ext)
	{
		struct world_rt_rigid_ext ext;

		CHECK(size == base_size + sizeof(ext), "its rigid ext size %lu", size);
		memcpy(&ext, (unsigned char const *)data + base_size, sizeof(ext));
		CHECK(ext.magic == WORLD_RT_RIGID_EXT_MAGIC && ext.version == WORLD_RT_RIGID_EXT_VERSION &&
			ext.byte_length == sizeof(ext) && (ext.flags & WORLD_RT_RIGID_EXT_HAS_NODE_FROM_BIND) != 0u,
			"its rigid ext header");
	}
	else
	{
		CHECK(size == base_size, "its size %lu", size);
	}
	CHECK((casings_on ? header->triangle_count <= 260u : header->triangle_count <= 3u) &&
		header->material_count <= 4u, "its counts");
	drawn = *header;
	memcpy(drawn_materials, materials,
		(header->triangle_count < 3u ? header->triangle_count : 3u) * sizeof(drawn_materials[0]));
	memcpy(carried, made, header->material_count * sizeof(*made));
	/* (the structure's: the tangent's sign, the last vertex's binormal
	turned) */
	if (header->vertex_count == 7)
		CHECK(vertices[0].flags == 0 && vertices[6].flags == 1 && vertices[3].uv[0] == 3.0f && vertices[0].normal == 32767,
			"the vertices: %u %u", vertices[0].flags, vertices[6].flags);
	meshes[mesh_count].id = id;
	meshes[mesh_count].count = header->triangle_count;
	for (corner = 0; corner < 3; corner++)
		memcpy(meshes[mesh_count].first + corner * 3, positions + corners[corner] * 3, 3 * sizeof(float));
	mesh_count++;
}

/* (the skinned meshes and the frame's poses) */
static int skinned_count;
static unsigned long skinned_id, skinned_size;
static struct world_rt_pose poses_sent[4];
static unsigned long poses_count, pose_handings;

void halo_world_rt_skinned_mesh(unsigned long id, void const *data, unsigned long size)
{
	struct world_rt_mesh_header const *header = data;
	unsigned int node_count;

	skinned_count++;
	skinned_id = id;
	skinned_size = size;
	CHECK(header->vertex_count == 9 && header->triangle_count == 3, "the skinned mesh's counts");
	/* (its nodes' count and default inverses last: 2, node 1's at -5) */
	CHECK(size > 4 + 2 * 48, "its size %lu", size);
	memcpy(&node_count, (unsigned char const *)data + size - 4 - 2 * 48, 4);
	CHECK(node_count == 2 && ((float const *)((unsigned char const *)data + size - 48))[3] == -5.0f,
		"its nodes' inverses: %u", node_count);
	meshes[mesh_count].id = id;
	meshes[mesh_count].count = header->triangle_count;
	mesh_count++;
}

void halo_world_rt_poses(struct world_rt_pose const *poses, unsigned long count)
{
	CHECK(count <= 4, "%lu poses", count);
	memcpy(poses_sent, poses, count * sizeof(*poses));
	poses_count = count;
	pose_handings++;
}

short world_rt_source_first_person(int which, long *model, long *unit, struct world_proxies_frame *frames, short maximum)
{
	(void)which;
	(void)model;
	(void)unit;
	(void)frames;
	(void)maximum;
	return 0;
}

void world_rt_source_first_person_next(void)
{
}

void world_rt_source_first_person_forget(void)
{
}

/* (the stream as the renderer has it, in its order: each texture's slot
and each material's evaluation once sent) */
static unsigned char slot_sent[WORLD_RT_TEXTURES], eval_sent[WORLD_RT_MATERIALS];
static int evals_sent;

void halo_world_rt_textures(struct world_rt_texture const *textures, unsigned long count)
{
	unsigned long index;

	CHECK(count && count <= 8, "%lu textures", count);
	memcpy(textures_sent, textures, count * sizeof(*textures));
	textures_count = count;
	textures_sendings++;
	for (index = 0; index < count; index++)
		if (textures[index].slot < WORLD_RT_TEXTURES)
			slot_sent[textures[index].slot] = 1;
}

/* (the engine's permutations of the placed objects, world_rt_game.c's: the
meshes here have none to gather) */
void world_rt_source_permutations_gather(void)
{
}

void world_rt_source_permutations_forget(void)
{
}

/* (the engine's material evaluation, ~/dev/rt2-material-pass.md: with
eval_on, every shader's, its base map bitmap 200 and its second map its
own, 1000 plus the shader; without, no shader of these meshes' has one,
nothing sent) */
static int eval_on;

int world_rt_source_material_eval(long shader, short permutation, int as_model, struct world_rt_source_eval *eval)
{
	int map;

	(void)permutation;
	(void)as_model;
	memset(eval, 0, sizeof(*eval));
	if (!eval_on)
		return 0;
	eval->record.class_bits = 1;
	for (map = 0; map < WORLD_RT_EVAL_MAPS; map++)
		eval->maps[map].bitmap = -1;
	eval->maps[0].bitmap = 200;
	eval->maps[1].bitmap = 1000 + shader;
	return 1;
}

int world_rt_source_material_frame(long shader, double game_time, struct world_rt_material_frame *frame)
{
	(void)shader;
	(void)game_time;
	(void)frame;
	return 0;
}

double world_rt_source_game_time(void)
{
	return 0.0;
}

/* (with eval_on, shader n's definition at shader_tags[n]) */
static char shader_tags[256];

void const *world_rt_source_shader_address(long shader)
{
	return eval_on && shader >= 0 && shader < 256 ? (void const *)&shader_tags[shader] : NULL;
}

long world_rt_source_shader_index(void const *address)
{
	char const *tag = address;

	return eval_on && tag >= shader_tags && tag < shader_tags + 256 ? (long)(tag - shader_tags) : -1;
}

void world_rt_source_material_of_shader(long shader, struct world_rt_source_material *material)
{
	int map;

	memset(material, 0, sizeof(*material));
	for (map = 0; map < WORLD_RT_MAPS; map++)
		material->maps[map].bitmap = -1;
	material->shader = shader;
}

/* (each evaluation's textures' slots in the stream before it) */
/* (lt2's materials' names: lt2_material_names.c, not under test) */
void lt2_material_names_forget(void)
{
}

void lt2_material_named(long index, long shader_index)
{
	(void)index;
	(void)shader_index;
}

void lt2_material_names_send(void)
{
}

void halo_world_rt_material_evals(struct world_rt_material_eval const *evals, unsigned long count)
{
	unsigned long index;
	int map;

	for (index = 0; index < count; index++)
	{
		CHECK(evals[index].index < WORLD_RT_MATERIALS, "an evaluation's index %u", evals[index].index);
		for (map = 0; map < WORLD_RT_EVAL_MAPS; map++)
			CHECK(!evals[index].slots[map] || (evals[index].slots[map] < WORLD_RT_TEXTURES &&
				slot_sent[evals[index].slots[map]]), "material %u's map %d (slot %u) sent after its evaluation",
				evals[index].index, map, evals[index].slots[map]);
		eval_sent[evals[index].index] = 1;
		evals_sent++;
	}
}

/* a draw naming material (world_rt_material_of's, plus one; 0 none): the
renderer has its evaluation by then */
static void drawn_with(unsigned long material)
{
	CHECK(material && material <= WORLD_RT_MATERIALS && eval_sent[material - 1],
		"a draw names material %lu before its evaluation is sent", material);
}

void halo_world_rt_material_frame(struct world_rt_material_frame const *frames, unsigned long count)
{
	(void)frames;
	(void)count;
}

void halo_world_ao_mesh_release(unsigned long id)
{
	CHECK(id && released_count < 16, "let go of %lu", id);
	released[released_count++] = id;
}

void halo_world_ao_instances(struct world_ao_instance const *given, unsigned long count)
{
	CHECK(count <= 16, "%lu instances", count);
	CHECK(!count || facts_handed == (long)count, "%lu instances after %ld facts", count, facts_handed);
	facts_handed = -1;
	memcpy(instances, given, count * sizeof(*given));
	instance_count = count;
	instance_handings++;
}

void halo_world_rt_instance_moves(struct world_ao_instance_move const *moves, unsigned long count)
{
	unsigned long index;

	CHECK(count && count <= instance_count, "%lu moves", count);
	for (index = 0; index < count; index++)
	{
		CHECK(moves[index].index < instance_count, "a move's index %u", moves[index].index);
		memcpy(instances[moves[index].index].transform, moves[index].transform, sizeof(moves[index].transform));
	}
	move_handings++;
}

#include "under_test.inc"

/* ---------- the cases */

static float signed_volume(float const *triangles, long count)
{
	double volume = 0.0;
	long index;

	for (index = 0; index < count; index++)
	{
		float const *a = triangles + index * 9, *b = a + 3, *c = a + 6;

		volume += a[0] * (b[1] * c[2] - b[2] * c[1]) + a[1] * (b[2] * c[0] - b[0] * c[2]) +
			a[2] * (b[0] * c[1] - b[1] * c[0]);
	}
	return (float)(volume / 6.0);
}

static void arithmetic_case(void)
{
	float box[12 * 9], turned[12 * 9], flat[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 }, kept[9];
	struct world_proxies_frame frame;
	float transform[3][4];
	static const float sphere[4] = { 0.0f, 0.0f, 1.0f, 2.0f };
	long index;
	int k;

	/* the box faces out (its volume 8), and is kept so */
	world_rt_box(box);
	CHECK(fabsf(signed_volume(box, 12) - 8.0f) < 1.0e-5f, "the box's volume %g", signed_volume(box, 12));
	memcpy(turned, box, sizeof(box));
	CHECK(fabsf(world_rt_orient(turned, 12, 1.0e-6f) - 8.0f) < 1.0e-5f && !memcmp(turned, box, sizeof(box)),
		"the box turned");
	/* wound inward, turned to face out: each triangle's second and third
	corners swapped */
	for (index = 0; index < 12; index++)
	{
		for (k = 0; k < 3; k++)
		{
			turned[index * 9 + 3 + k] = box[index * 9 + 6 + k];
			turned[index * 9 + 6 + k] = box[index * 9 + 3 + k];
		}
	}
	CHECK(signed_volume(turned, 12) < 0.0f, "wound inward");
	CHECK(fabsf(world_rt_orient(turned, 12, 1.0e-6f) - 8.0f) < 1.0e-5f && !memcmp(turned, box, sizeof(box)),
		"the inward box turned to face out");
	/* a flat mesh as it is */
	memcpy(kept, flat, sizeof(flat));
	world_rt_orient(kept, 1, 1.0e-6f);
	CHECK(!memcmp(kept, flat, sizeof(flat)), "a flat mesh turned");
	/* a frame's transform: its axes as columns, its position last */
	memset(&frame, 0, sizeof(frame));
	frame.axes[0][1] = 1.0f;
	frame.axes[1][0] = -1.0f;
	frame.axes[2][2] = 1.0f;
	frame.position[0] = 3.0f;
	frame.position[1] = 4.0f;
	frame.position[2] = 5.0f;
	world_rt_transform(&frame, transform);
	CHECK(transform[1][0] == 1.0f && transform[0][1] == -1.0f && transform[2][2] == 1.0f && transform[0][3] == 3.0f &&
		transform[1][3] == 4.0f && transform[2][3] == 5.0f && transform[0][0] == 0.0f, "the frame's transform");
	/* the box's about a sphere in the node's space */
	world_rt_box_transform(&frame, sphere, transform);
	CHECK(fabsf(transform[0][1] + 2.0f * WORLD_RT_BOX_SHARE) < 1.0e-6f &&
		fabsf(transform[2][2] - 2.0f * WORLD_RT_BOX_SHARE) < 1.0e-6f && transform[2][3] == 6.0f &&
		transform[0][3] == 3.0f, "the box's transform");
	CHECK(world_rt_owner(-1) == 0 && world_rt_owner(0x10003) == 4 && world_rt_owner(0x7fff0000) == 1,
		"the owners");
	/* the octahedral normals: up, along x, down (a corner), along -y */
	{
		static const float up[3] = { 0, 0, 1 }, x[3] = { 1, 0, 0 }, down[3] = { 0, 0, -1 }, minus_y[3] = { 0, -1, 0 };

		CHECK(world_rt_octahedral(up) == 0 && world_rt_octahedral(x) == 32767 &&
			world_rt_octahedral(down) == (32767UL | 32767UL << 16) && world_rt_octahedral(minus_y) == 0x80010000UL,
			"the octahedral map: %lx %lx %lx %lx", world_rt_octahedral(up), world_rt_octahedral(x),
			world_rt_octahedral(down), world_rt_octahedral(minus_y));
	}
}

static struct world_ao_instance const *instance_of(unsigned long owner, unsigned int kind)
{
	unsigned long index;

	for (index = 0; index < instance_count; index++)
	{
		if (instances[index].owner == owner && instances[index].kind == kind)
			return &instances[index];
	}
	return NULL;
}

static void frame_case(void)
{
	struct world_ao_instance const *structure, *seven, *nine, *scenery;
	unsigned long index;

	world_rt_frame(1);
	/* the meshes: the structure's, definition 7's first node's (turned to
	face out), the box for 9 */
	CHECK(mesh_count == 3, "%d meshes", mesh_count);
	CHECK(meshes[0].id == 1 && meshes[0].count == 2, "the structure's: %lu %lu", meshes[0].id, meshes[0].count);
	CHECK(meshes[1].id == 2 && meshes[1].count == 4 && meshes[1].first[3] == 0.0f && meshes[1].first[4] == 1.0f,
		"definition 7's node, turned: %lu %lu", meshes[1].id, meshes[1].count);
	CHECK(meshes[2].id == 3 && meshes[2].count == 12, "the box: %lu %lu", meshes[2].id, meshes[2].count);
	/* the instances: the structure, 7's one node with a mesh, 9's box, and
	the baked scenery's (7's) node as the structure is (owner 0) */
	CHECK(instance_count == 4, "%lu instances", instance_count);
	structure = instance_of(0, WORLD_RT_STRUCTURE);
	CHECK(structure && structure->mesh == 1, "the structure first");
	scenery = &instances[3];
	CHECK(scenery->owner == 0 && scenery->kind == WORLD_RT_STRUCTURE && scenery->mesh == 2, "the baked scenery's: %u %u %u",
		scenery->owner, scenery->kind, scenery->mesh);
	seven = instance_of(4, WORLD_RT_OBJECT);
	nine = instance_of(6, WORLD_RT_OBJECT);
	CHECK(structure && structure->mesh == 1 && structure->transform[0][0] == 1.0f && structure->transform[0][3] == 0.0f,
		"the structure's");
	CHECK(seven && seven->mesh == 2 && seven->transform[0][3] == 10.0f && seven->transform[1][1] == 1.0f,
		"definition 7's node");
	CHECK(nine && nine->mesh == 3 && fabsf(nine->transform[0][0] - 2.0f * WORLD_RT_BOX_SHARE) < 1.0e-6f &&
		nine->transform[1][3] == 5.0f && nine->transform[2][3] == 1.0f, "9's box");
	for (index = 0; index < instance_count; index++)
		CHECK(instances[index].owner != 7 && instances[index].owner != 9, "the baked scenery's or 11's");
	/* the same frame again: nothing more; the next, the same meshes, and
	nothing handed where nothing moved */
	nine_moved = 3.0f;
	world_rt_frame(1);
	CHECK(instance_handings == 1 && move_handings == 0, "handed twice in a frame");
	nine_moved = 0.0f;
	world_rt_frame(2);
	CHECK(instance_handings == 1 && move_handings == 0 && instance_count == 4 && mesh_count == 3,
		"the next frame: %lu %lu %d", instance_handings, move_handings, mesh_count);
	CHECK(structure_asked == 2 && definitions_asked == 3, "asked again: %d %d", structure_asked, definitions_asked);
	/* 9 moved: its move alone, the list kept */
	nine_moved = 3.0f;
	world_rt_frame(20);
	nine = instance_of(6, WORLD_RT_OBJECT);
	CHECK(instance_handings == 1 && move_handings == 1 && nine && nine->transform[0][3] == 3.0f, "9's move: %lu %lu",
		instance_handings, move_handings);
	nine_moved = 0.0f;
	/* another BSP: its structure's mesh */
	bsp_index = 1;
	world_rt_frame(3);
	CHECK(mesh_count == 4 && meshes[3].id == 4 && instance_of(0, WORLD_RT_STRUCTURE)->mesh == 4,
		"another BSP's structure");
	/* back to the first: its mesh kept, nothing made or read again */
	bsp_index = 0;
	world_rt_frame(4);
	CHECK(mesh_count == 4 && structure_asked == 4 && instance_of(0, WORLD_RT_STRUCTURE)->mesh == 1,
		"back to the first BSP: %d meshes, asked %d", mesh_count, structure_asked);
	CHECK(released_count == 0, "%d let go of", released_count);
	/* the map's end: every mesh let go of, made again from 1 */
	world_rt_map_unloaded();
	CHECK(releases == 1, "%d releases", releases);
	world_rt_frame(5);
	CHECK(mesh_count == 7 && meshes[4].id == 1, "made again: %d %lu", mesh_count, meshes[4].id);
	/* (debug.rt_render_geometry off: the render triangles never read) */
	CHECK(render_asked == 0, "the render triangles read %d times", render_asked);
}

static void render_case(void)
{
	int asked;

	render_on = 1;
	/* the first frame (the map's load): the render mesh at once, no
	collision mesh: its opaque triangles, then its alpha-tested one */
	world_rt_frame(1);
	CHECK(mesh_count == 3 && meshes[0].id == 1 && meshes[0].count == 3 && meshes[0].first[2] == 0.0f &&
		meshes[0].first[5] == 1.0f, "the render mesh: %d %lu %lu", mesh_count, meshes[0].id, meshes[0].count);
	CHECK(structure_asked == 0, "the collision mesh read %d times", structure_asked);
	CHECK(render_filled == 1 && drawn.opaque_count == 2 && drawn.vertex_count == 7, "filled %d, %u opaque",
		render_filled, drawn.opaque_count);
	/* (its materials the map's, both new to it; the alpha-tested one's alpha
	map the bump map's slot, at its scale) */
	CHECK(drawn.material_count == 2 && carried[0].index == 0 && carried[1].index == 1 && drawn_materials[0] == 0 &&
		drawn_materials[1] == 0 && drawn_materials[2] == 1, "its materials: %u", drawn.material_count);
	CHECK(carried[0].alpha_map == 0 && carried[1].alpha_map && carried[1].alpha_map == carried[1].bump_map &&
		carried[1].alpha_scale[0] == 2.0f && carried[0].base_map && carried[0].base_map == carried[1].base_map &&
		carried[0].lightmap && carried[0].lightmap != carried[0].base_map && carried[1].flags == WORLD_RT_MATERIAL_ALPHA_TESTED,
		"the materials' slots: %u %u %u", carried[1].alpha_map, carried[0].base_map, carried[0].lightmap);
	/* (the textures' slots: base, lightmap and bump, the bump map not loaded) */
	CHECK(textures_sendings == 1 && textures_count == 3, "the textures sent: %d, %lu", textures_sendings, textures_count);
	CHECK(textures_sent[0].header == base_header && textures_sent[0].slot == carried[0].base_map &&
		textures_sent[2].slot == carried[1].bump_map && !textures_sent[2].header, "the textures' headers");
	CHECK(instance_count == 4 && instance_of(0, WORLD_RT_STRUCTURE)->mesh == 1, "the structure's instance: %u",
		instance_of(0, WORLD_RT_STRUCTURE)->mesh);
	/* (and nothing let go of: no collision mesh was made) */
	CHECK(released_count == 0, "let go of: %d", released_count);
	/* made once; a texture sent again only as it changes */
	world_rt_frame(3);
	CHECK(mesh_count == 3 && render_filled == 1 && instance_of(0, WORLD_RT_STRUCTURE)->mesh == 1, "made again: %d",
		mesh_count);
	CHECK(textures_sendings == 1, "the textures sent again: %d", textures_sendings);
	bump_loaded = 1;
	world_rt_frame(4);
	CHECK(textures_sendings == 2 && textures_count == 1 && textures_sent[0].header == bump_header &&
		textures_sent[0].slot == carried[1].bump_map, "the bump map once loaded: %d %lu", textures_sendings, textures_count);
	/* another BSP: its render mesh at once, whose materials the map has
	already */
	bsp_index = 1;
	world_rt_frame(5);
	CHECK(mesh_count == 4 && meshes[3].count == 3 && instance_of(0, WORLD_RT_STRUCTURE)->mesh == 4,
		"another BSP's render mesh");
	CHECK(drawn.material_count == 0 && drawn_materials[2] == 1, "its materials carried again: %u", drawn.material_count);
	CHECK(released_count == 0 && structure_asked == 0, "another BSP's collision mesh: %d %d", released_count,
		structure_asked);
	/* back to the first: its render mesh at once, nothing made or read */
	bsp_index = 0;
	asked = render_asked;
	world_rt_frame(7);
	CHECK(mesh_count == 4 && render_asked == asked && instance_of(0, WORLD_RT_STRUCTURE)->mesh == 1,
		"back to the first BSP: %d meshes, its render mesh %u", mesh_count, instance_of(0, WORLD_RT_STRUCTURE)->mesh);
	world_rt_frame(8);
	CHECK(mesh_count == 4 && render_asked == asked, "back to the first BSP, the frame after: %d", mesh_count);
	/* the map's end: its render mesh again at the next map's first frame,
	the materials and textures the next map's */
	world_rt_map_unloaded();
	world_rt_frame(9);
	CHECK(mesh_count == 7 && instance_of(0, WORLD_RT_STRUCTURE)->mesh == 1 && drawn.material_count == 2,
		"after the map's end: %d meshes, %u materials", mesh_count, drawn.material_count);
	CHECK(textures_count == 3, "its textures again: %lu", textures_count);
}

static void model_case(void)
{
	struct world_ao_instance const *seven;

	render_on = model_on = 1;
	world_rt_frame(1);
	/* definition 7's model's meshes: node 0's two triangles (the second
	turned to face as its normals do), node 1's one in its own space; no
	collision mesh for it; the other definitions as before */
	CHECK(model_asked == 2, "the model read %d times", model_asked);
	CHECK(mesh_count == 4 && meshes[1].id == 2 && meshes[1].count == 2 && meshes[2].id == 3 && meshes[2].count == 1,
		"the model's meshes: %d (%lu %lu) (%lu %lu)", mesh_count, meshes[1].id, meshes[1].count, meshes[2].id,
		meshes[2].count);
	CHECK(meshes[2].first[0] == 0.0f && meshes[2].first[3] == 1.0f, "node 1's in its own space: %g %g", meshes[2].first[0],
		meshes[2].first[3]);
	CHECK(meshes[3].count == 12, "9's box: %lu", meshes[3].count);
	seven = instance_of(4, WORLD_RT_OBJECT);
	CHECK(seven && seven->mesh == 2 && seven->transform[0][3] == 10.0f, "7's node 0");
	CHECK(instance_count == 6, "%lu instances", instance_count);
	{
		struct world_rt_source_vertex vertices[3];
		unsigned long triangle[3] = { 0, 1, 2 };

		memset(vertices, 0, sizeof(vertices));
		vertices[1].position[0] = vertices[2].position[1] = 1.0f;
		vertices[0].normal[2] = vertices[1].normal[2] = vertices[2].normal[2] = -1.0f;
		world_rt_face_out(vertices, triangle);
		CHECK(triangle[0] == 0 && triangle[1] == 2 && triangle[2] == 1, "turned to face down");
		vertices[0].weight = vertices[1].weight = vertices[2].weight = 1.0f;
		vertices[1].nodes[0] = vertices[2].nodes[0] = 3;
		CHECK(world_rt_triangle_node(&vertices[0], &vertices[1], &vertices[2]) == 3, "two corners' node");
		vertices[2].nodes[0] = 4;
		CHECK(world_rt_triangle_node(&vertices[0], &vertices[1], &vertices[2]) == 0, "else the first's");
	}
}

static void skin_case(void)
{
	struct world_ao_instance const *seven = NULL;
	unsigned long index;

	render_on = 1;
	model_on = 2;
	world_rt_frame(1);
	/* definition 7's joint blends two nodes: one skinned mesh (its skinning
	after its data: 8 bytes a vertex), not a mesh for each node */
	CHECK(skinned_count == 1 && skinned_id == 2, "the skinned mesh: %d %lu", skinned_count, skinned_id);
	CHECK(mesh_count == 3, "%d meshes", mesh_count);
	/* each of its objects one instance on its first node, posed: 0x10003
	and the baked 0x30006 */
	CHECK(poses_count == 2, "%lu poses", poses_count);
	for (index = 0; index < instance_count; index++)
	{
		if (instances[index].owner == 4 && instances[index].kind == WORLD_RT_OBJECT)
			seven = &instances[index];
	}
	CHECK(seven && seven->mesh == 2 && seven->pad == 0x10003 && seven->transform[0][3] == 10.0f, "7's instance: %u %u",
		seven ? seven->mesh : 0, seven ? seven->pad : 0);
	/* its pose: its nodes' frames as drawn, its key the object's (node 0
	at 10, node 1 at 20; the renderer composes them with the inverses) */
	CHECK(poses_sent[0].mesh == 2 && poses_sent[0].owner == 4 && poses_sent[0].node_count == 2 &&
		poses_sent[0].key == 0x10003 && poses_sent[0].transforms[0][0][3] == 10.0f &&
		poses_sent[0].transforms[1][0][3] == 20.0f && poses_sent[0].transforms[1][0][0] == 1.0f, "its pose: %g %g",
		poses_sent[0].transforms[0][0][3], poses_sent[0].transforms[1][0][3]);
	/* the next frame: still, so neither posed nor made again */
	world_rt_frame(2);
	CHECK(skinned_count == 1 && pose_handings == 1, "the next frame: %d %lu", skinned_count, pose_handings);
	{
		float a[3][4] = { { 0, -2, 0, 1 }, { 2, 0, 0, 2 }, { 0, 0, 2, 3 } }, inverse[3][4], back[3][4];
		int row, column;

		CHECK(world_rt_inverse(a, inverse), "an inverse");
		world_rt_compose(a, inverse, back);
		for (row = 0; row < 3; row++)
		{
			for (column = 0; column < 4; column++)
				CHECK(fabsf(back[row][column] - (row == column ? 1.0f : 0.0f)) < 1.0e-6f, "a times its inverse");
		}
	}
}

/* a node's collision mesh of the permutation its object has now (a dead
Jackal's shield off: no shadow or occlusion of it, #1311), each made once */
static void permutation_case(void)
{
	permuted_world = 1;
	fake_permutation = 0;
	world_rt_frame(1);
	/* the structure's, 13's node's two permutations' */
	CHECK(mesh_count == 3 && meshes[1].count == 4 && meshes[2].count == 1, "%d meshes: %lu %lu", mesh_count,
		meshes[1].count, meshes[2].count);
	CHECK(instance_count == 2 && instances[1].mesh == meshes[1].id, "the first permutation's: %lu %u", instance_count,
		instances[1].mesh);
	/* its shield off: the other permutation's mesh, nothing made again */
	fake_permutation = 1;
	world_rt_frame(2);
	CHECK(mesh_count == 3 && instance_count == 2 && instances[1].mesh == meshes[2].id, "the second permutation's: %d %u",
		mesh_count, instances[1].mesh);
	/* a permutation with no geometry (or none): no instance */
	fake_permutation = -1;
	world_rt_frame(3);
	CHECK(instance_count == 1, "none: %lu instances", instance_count);
	fake_permutation = 0;
	world_rt_frame(4);
	CHECK(instance_count == 2 && instances[1].mesh == meshes[1].id, "back up: %u", instances[1].mesh);
}

/* the material pass's records before the draws naming them, from the
stream's first frame: a material the scene's meshes made is sent with its
frame, before its draws; one a draw makes (a shader none of the meshes
has, first drawn in the middle of a frame) is sent before that draw, its
textures' slots before it, never with the next frame's */
static void order_case(void)
{
	unsigned long material;

	render_on = eval_on = 1;
	/* (the first frame: the render mesh's two, sent with the frame, before
	its draws) */
	world_rt_frame(1);
	CHECK(world_rt_material_pass_on() && evals_sent == 2, "the render mesh's evaluations: %d", evals_sent);
	material = world_rt_material_of(&shader_tags[100], 0);
	CHECK(material == 1, "shader 100's material: %lu", material);
	drawn_with(material);
	/* (a shader none of the meshes has, drawn now: made, and sent before
	the draw) */
	material = world_rt_material_of(&shader_tags[150], 0);
	CHECK(material == 3, "shader 150's material: %lu", material);
	drawn_with(material);
	drawn_with(world_rt_material_of_model(&shader_tags[150], 0));
	CHECK(evals_sent == 4, "the draws' evaluations: %d", evals_sent);
	/* (none sent again) */
	world_rt_frame(2);
	drawn_with(world_rt_material_of(&shader_tags[150], 0));
	CHECK(evals_sent == 4, "sent again: %d", evals_sent);
}

/* a draw's material named by its shader's tag index (world_rt_material_shader's:
what a map's preparation's record keeps, d3d8_device.c's draw inputs), as a
record plays: the material its address names, an environment shader on a
model its own, its evaluation sent before the draw; none with no shader,
nor once the pass is off (the map let go of) */
static void named_case(void)
{
	long tag;
	unsigned long material;

	render_on = eval_on = 1;
	world_rt_frame(1);
	tag = world_rt_material_shader(&shader_tags[150]);
	CHECK(tag == 150, "shader 150's tag: %ld", tag);
	CHECK(world_rt_material_shader(&shader_tags[151]) == 151 && world_rt_material_shader(&shader_tags[150]) == 150,
		"found again beside another");
	CHECK(world_rt_material_shader(NULL) == -1, "no shader's tag");
	material = world_rt_material_named(tag, 0, 0);
	drawn_with(material);
	CHECK(material == world_rt_material_of(&shader_tags[150], 0), "shader 150's material by its tag: %lu", material);
	material = world_rt_material_named(tag, 0, 1);
	drawn_with(material);
	CHECK(material == world_rt_material_of_model(&shader_tags[150], 0) &&
		material != world_rt_material_named(tag, 0, 0), "shader 150 on a model by its tag: %lu", material);
	CHECK(!world_rt_material_named(-1, 0, 0), "no shader's material");
	world_rt_map_unloaded();
	CHECK(!world_rt_material_named(tag, 0, 0), "a material with the pass off");
}

/* Live Classic <-> Path Tracing toggle (F8 14.20.08):
 * Starting in Classic (render_on = 0) populates world_rt.definitions[] with
 * collision-only geometry at detail 0 and builds the collision BSP. Toggling
 * Path Tracing ON live (render_on = 1) without unloading the map MUST upgrade
 * BOTH the BSP AND close-up detail-0 objects to indexed render meshes (never
 * returning stale collision-only cache slots), and toggling Classic -> PT again
 * must reuse the resident PT render meshes with zero redundant rebuilds. */
static void toggle_case(void)
{
	struct world_ao_instance const *bsp_classic, *obj_classic;
	struct world_ao_instance const *bsp_pt, *obj_pt;
	unsigned long bsp_classic_mesh, obj_classic_mesh;
	unsigned long bsp_pt_mesh, obj_pt_mesh;
	int meshes_after_pt, asked_after_pt;

	render_on = 0;
	model_on = 1;
	world_rt_frame(1);
	bsp_classic = instance_of(0, WORLD_RT_STRUCTURE);
	obj_classic = instance_of(4, WORLD_RT_OBJECT);
	CHECK(bsp_classic && obj_classic, "classic mode emitted structure and object 4");
	bsp_classic_mesh = bsp_classic->mesh;
	obj_classic_mesh = obj_classic->mesh;
	CHECK(render_filled == 0 && model_asked == 0, "classic mode stayed collision-only: render=%d model=%d",
		render_filled, model_asked);

	/* Live toggle Classic -> PT (same map, no world_rt_map_unloaded!) */
	render_on = 1;
	world_rt_frame(2);
	bsp_pt = instance_of(0, WORLD_RT_STRUCTURE);
	obj_pt = instance_of(4, WORLD_RT_OBJECT);
	CHECK(bsp_pt && obj_pt, "PT mode emitted structure and object 4");
	bsp_pt_mesh = bsp_pt->mesh;
	obj_pt_mesh = obj_pt->mesh;
	CHECK(render_filled == 1 && model_asked > 0, "PT toggle built render BSP and model: render=%d model=%d",
		render_filled, model_asked);
	CHECK(bsp_pt_mesh != bsp_classic_mesh, "BSP upgraded from collision mesh %lu to render mesh %lu",
		bsp_classic_mesh, bsp_pt_mesh);
	CHECK(obj_pt_mesh != obj_classic_mesh, "detail-0 object 4 upgraded from collision mesh %lu to render mesh %lu",
		obj_classic_mesh, obj_pt_mesh);
	meshes_after_pt = mesh_count;
	asked_after_pt = model_asked;

	/* Toggle back PT -> Classic -> PT: zero redundant mesh uploads, exact cache hits */
	render_on = 0;
	world_rt_frame(3);
	CHECK(instance_of(0, WORLD_RT_STRUCTURE)->mesh == bsp_pt_mesh, "render BSP kept across PT -> Classic toggle");
	CHECK(instance_of(4, WORLD_RT_OBJECT)->mesh == obj_classic_mesh, "back to classic object 4 mesh");

	render_on = 1;
	world_rt_frame(4);
	CHECK(instance_of(0, WORLD_RT_STRUCTURE)->mesh == bsp_pt_mesh, "re-entered PT BSP mesh from cache");
	CHECK(instance_of(4, WORLD_RT_OBJECT)->mesh == obj_pt_mesh, "re-entered PT object 4 mesh from cache");
	CHECK(mesh_count == meshes_after_pt && model_asked == asked_after_pt,
		"second PT toggle reused resident meshes with zero rebuilds: meshes=%d/%d asked=%d/%d",
		mesh_count, meshes_after_pt, model_asked, asked_after_pt);
}

static void casings_case(void)
{
	int before_meshes, after_first_meshes, found = 0, i;
	unsigned long ar_mesh = 0, sg_mesh = 0;

	render_on = 1;
	casings_on = 1;
	world_rt_frame(1);
	CHECK(world_rt_particle_traced(701, -1) == 1, "AR casing particle marked traced in PT mode");
	CHECK(world_rt_particle_traced(702, -1) == 1, "Shotgun casing particle marked traced in PT mode");
	CHECK(world_rt_particle_traced(999, -1) == 0, "unrelated particle stays raster/effect");

	ar_mesh = world_rt.casing_meshes[WORLD_RT_CASING_AR - 1];
	sg_mesh = world_rt.casing_meshes[WORLD_RT_CASING_SHOTGUN - 1];
	CHECK(ar_mesh != 0 && sg_mesh != 0 && ar_mesh != sg_mesh,
		"AR (%lu) and Shotgun (%lu) 3D casing meshes built and distinct", ar_mesh, sg_mesh);
	after_first_meshes = mesh_count;

	for (i = 0; i < instance_count; i++)
	{
		if (instances[i].mesh == ar_mesh)
		{
			CHECK(fabsf(instances[i].transform[0][3] - 1.0f) < 1e-4f &&
				fabsf(instances[i].transform[1][3] - 2.0f) < 1e-4f &&
				fabsf(instances[i].transform[2][3] - 3.0f) < 1e-4f,
				"mid-air AR casing positioned at particle origin");
			found |= 1;
		}
		else if (instances[i].mesh == sg_mesh)
		{
			CHECK(fabsf(instances[i].transform[2][2]) < 1e-5f &&
				instances[i].transform[2][3] > 0.004f && instances[i].transform[2][3] < 0.005f,
				"at-rest shotgun shell rests horizontally lifted by shell radius (z=%.5f)",
				instances[i].transform[2][3]);
			found |= 2;
		}
	}
	CHECK(found == 3, "both AR and Shotgun casing instances emitted (mask=%d)", found);

	/* Second frame reuses cached BLASes with zero new mesh uploads */
	world_rt_frame(2);
	CHECK(mesh_count == after_first_meshes, "second frame reused cached casing meshes (%d vs %d)",
		mesh_count, after_first_meshes);

	/* Map unload resets cached casing meshes cleanly */
	before_meshes = mesh_count;
	world_rt_map_unloaded();
	CHECK(world_rt.casing_meshes[WORLD_RT_CASING_AR - 1] == 0 &&
		world_rt.casing_meshes[WORLD_RT_CASING_SHOTGUN - 1] == 0,
		"map end cleared casing mesh cache (prev meshes=%d)", before_meshes);
	casings_on = 0;
}

int main(int argc, char **argv)
{
	const char *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "arithmetic"))
		arithmetic_case();
	else if (!strcmp(name, "frame"))
		frame_case();
	else if (!strcmp(name, "render"))
		render_case();
	else if (!strcmp(name, "model"))
		model_case();
	else if (!strcmp(name, "skin"))
		skin_case();
	else if (!strcmp(name, "permutation"))
		permutation_case();
	else if (!strcmp(name, "order"))
		order_case();
	else if (!strcmp(name, "named"))
		named_case();
	else if (!strcmp(name, "toggle"))
		toggle_case();
	else if (!strcmp(name, "casings"))
		casings_case();
	else
		return 2;
	return 0;
}
