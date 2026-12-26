/*
MODEL_ATTACHMENTS.INC

Included by model_tessellate.c: unified data-driven bone-attachment subsystem
(synthetic 'sgla' glass tags, Pilot R4 curved smoked visor + elastomer seal,
and LIFO append/unload lifecycle).
*/

/* ============================================================================
 * Unified Data-Driven Bone Attachment System (Pillar #4)
 *
 * Appends procedurally generated hero attachments (rigidly skinned to a named
 * skeleton node in bind-pose model space) as real geometry parts + optional
 * synthetic shader_transparent_glass ('sgla') tags, visible to BOTH Halo's
 * raster/VisBuf + lt2_reflect_glass path and world_rt BLASes.
 *
 * All allocated tag tables, model->shaders blocks, geometry->parts blocks,
 * synthetic shader definitions, and D3D8 vertex/index buffers are backed up
 * and cleanly restored in strict LIFO order on model_tessellate_tags_unloaded().
 * Controlled by HALO_MODEL_ATTACHMENTS (default ON = 1, "0" disables).
 * ============================================================================ */

enum
{
	MTESS_ATTACH_MAX_PARTS = 128,
	MTESS_ATTACH_MAX_GEOMS = 64,
	MTESS_ATTACH_MAX_MODELS = 64,
	MTESS_ATTACH_MAX_SYNTH_SHADERS = 32,
	MTESS_ATTACH_SHADER_EXISTING_SUBSTR = 0,
	MTESS_ATTACH_SHADER_SYNTHETIC_GLASS = 1,
	MTESS_SHADER_TYPE_TRANSPARENT_GLASS = 8,
	MTESS_ATTACH_GLASS_REFLECTION_FLAT_CUBE = 1,
	MTESS_ATTACH_GLASS_REFLECTION_DYNAMIC_MIRROR = 2
};

/* Exact binary layout of shader_transparent_glass_definition (0x1E0 bytes,
matching rasterizer_xbox_transparent_geometry.c and tag_schema_render.c). */
struct mtess_shader_transparent_glass_def
{
	struct shader shader;
	word flags;
	short pad2A;
	byte reserved_before_tint_color[40];
	real_rgb_color tint_color;
	real tint_map_scale;
	struct tag_reference tint_map;
	byte reserved_before_reflection_flags[20];
	word reflection_flags;
	short reflection_type;
	real_argb_color reflection_view_perpendicular_color;
	real_argb_color reflection_view_parallel_color;
	struct tag_reference reflection_map;
	real reflection_bump_map_scale;
	struct tag_reference reflection_bump_map;
	byte reserved_before_diffuse_flags[128];
	word diffuse_flags;
	word pad152;
	real diffuse_map_scale;
	struct tag_reference diffuse_map;
	real diffuse_detail_map_scale;
	struct tag_reference diffuse_detail_map;
	byte reserved_after_diffuse_detail_map[100];
};

typedef char mtess_verify_sgla_tint_map[
	offsetof(struct mtess_shader_transparent_glass_def, tint_map) == 0x64 ? 1 : -1];
typedef char mtess_verify_sgla_refl_type[
	offsetof(struct mtess_shader_transparent_glass_def, reflection_type) == 0x8A ? 1 : -1];
typedef char mtess_verify_sgla_refl_map[
	offsetof(struct mtess_shader_transparent_glass_def, reflection_map) == 0xAC ? 1 : -1];
typedef char mtess_verify_sgla_diff_detail[
	offsetof(struct mtess_shader_transparent_glass_def, diffuse_detail_map) == 0x16C ? 1 : -1];
typedef char mtess_verify_sgla_size[
	sizeof(struct mtess_shader_transparent_glass_def) == 0x1E0 ? 1 : -1];

struct mtess_attach_glass_spec
{
	char const *tag_name;
	real tint_rgb[3];
	real perp_argb[4];
	real par_argb[4];
	word flags;
};

struct mtess_attach_mesh_out
{
	float *pos;           /* 3 * vcount (bind-pose model space, Halo wu) */
	float *nrm;           /* 3 * vcount (unit analytic normals) */
	float *uv;            /* 2 * vcount (final chart UVs before base_map_scale) */
	unsigned short *tris; /* 3 * tcount (Halo CW outward winding) */
	short *nodes2;        /* optional 2 * vcount per-vertex bone indices (NULL = rigid head_node) */
	float *weights2;      /* optional 2 * vcount per-vertex bone weights (NULL = 1.0f / 0.0f) */
	long vcount;
	long tcount;
};

typedef boolean (*mtess_attach_build_fn)(
	struct model const *model,
	short node_index,
	struct mtess_attach_mesh_out *out);

struct mtess_bone_attachment_part_desc
{
	char const *label;
	int shader_mode;
	char const *shader_match;
	struct mtess_attach_glass_spec const *glass_spec;
	mtess_attach_build_fn build_mesh;
};

struct mtess_bone_attachment_desc
{
	char const *name;
	char const *model_match;
	char const *bone_name;
	long min_lod;
	long max_lod;
	struct mtess_bone_attachment_part_desc const *parts;
	long part_count;
};

struct mtess_attach_part_backup
{
	struct vertex_buffer vertex_buffer;
	struct triangle_buffer triangle_buffer;
	void *vb_mem;
	boolean vb_contiguous;
	void *ib_mem;
	boolean ib_contiguous;
};

struct mtess_attach_geom_backup
{
	struct mtess_model_geometry *geom;
	void *orig_address;
	long orig_count;
	void *new_mem;
};

struct mtess_attach_shader_backup
{
	struct model *model;
	void *orig_address;
	long orig_count;
	void *new_mem;
};

static struct mtess_attach_part_backup g_attach_part_backups[MTESS_ATTACH_MAX_PARTS];
static long g_attach_part_backup_count = 0;

static struct mtess_attach_geom_backup g_attach_geom_backups[MTESS_ATTACH_MAX_GEOMS];
static long g_attach_geom_backup_count = 0;

static struct mtess_attach_shader_backup g_attach_shader_backups[MTESS_ATTACH_MAX_MODELS];
static long g_attach_shader_backup_count = 0;

static struct cache_file_tag_instance *g_attach_orig_tag_instances = NULL;
static long g_attach_orig_tag_count = 0;
static struct cache_file_tag_instance *g_attach_grown_tag_instances = NULL;
static void *g_attach_synth_defs[MTESS_ATTACH_MAX_SYNTH_SHADERS];
static char *g_attach_synth_names[MTESS_ATTACH_MAX_SYNTH_SHADERS];
static long g_attach_synth_count = 0;

static boolean model_attachments_enabled(void)
{
	char const *env = getenv("HALO_MODEL_ATTACHMENTS");

	if (env && strcmp(env, "0") == 0)
		return FALSE;
	return TRUE;
}

static boolean mtess_stricmp_ascii(char const *a, char const *b)
{
	if (!a || !b)
		return FALSE;
	while (*a && *b)
	{
		char ca = *a;
		char cb = *b;

		if (ca >= 'A' && ca <= 'Z')
			ca = (char)(ca - 'A' + 'a');
		if (cb >= 'A' && cb <= 'Z')
			cb = (char)(cb - 'A' + 'a');
		if (ca != cb)
			return FALSE;
		a++;
		b++;
	}
	return (*a == '\0' && *b == '\0') ? TRUE : FALSE;
}

static short mtess_find_model_node(struct model const *model, char const *bone_name)
{
	long i;

	if (!model || !bone_name || !model->nodes.address || model->nodes.count <= 0)
		return NONE;
	for (i = 0; i < model->nodes.count && i < MAXIMUM_NODES_PER_MODEL; i++)
	{
		struct model_node const *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, i, struct model_node);

		if (node && mtess_stricmp_ascii(node->name, bone_name))
			return (short)i;
	}
	return NONE;
}

static short mtess_find_model_shader_substr(struct model const *model, char const *substr)
{
	long i;
	short fallback = NONE;

	if (!model || !model->shaders.address || model->shaders.count <= 0)
		return NONE;
	for (i = 0; i < model->shaders.count && i < MAXIMUM_SHADERS_PER_MODEL; i++)
	{
		struct mtess_model_shader_reference const *sref =
			TAG_BLOCK_GET_ELEMENT(&model->shaders, i, struct mtess_model_shader_reference);
		char const *sname = NULL;
		char folded[256];

		if (!sref)
			continue;
		if (sref->shader.index != NONE && tag_index_is_group(sref->shader.index, SHADER_DEFINITION_TAG))
		{
			struct shader const *shader = shader_definition_get(sref->shader.index);

			sname = tag_get_name(sref->shader.index);
			if (shader && !shader_type_is_transparent(shader->base.type))
				fallback = (short)i;
		}
		else if (sref->shader.name)
		{
			sname = sref->shader.name;
		}
		if (sname && substr)
		{
			fold_tag_name(sname, folded, sizeof(folded));
			if (strstr(folded, substr) != NULL)
				return (short)i;
		}
	}
	return fallback;
}

/* Locate an existing cubemap bitmap tag referenced by a loaded 'sgla' shader
(preferring pelican_glass's clean neutral cubemap) so both classic rasterizer
and Vulkan PT lt2_reflect_glass execute the Fresnel reflection pass cleanly. */
static long mtess_find_glass_cubemap_tag(void)
{
	long i;
	long fallback = NONE;

	if (!global_tag_instances || global_tag_count <= 0)
		return NONE;
	for (i = 0; i < global_tag_count; i++)
	{
		struct cache_file_tag_instance const *inst = &global_tag_instances[i];
		struct mtess_shader_transparent_glass_def const *g;

		if (inst->group_tag != 'sgla' || !inst->base_address)
			continue;
		g = (struct mtess_shader_transparent_glass_def const *)inst->base_address;
		if (g->reflection_map.index == NONE || !tag_index_is_group(g->reflection_map.index, 'bitm'))
			continue;
		if (inst->name)
		{
			char folded[256];

			fold_tag_name(inst->name, folded, sizeof(folded));
			if (strstr(folded, "pelican_glass") != NULL)
				return g->reflection_map.index;
		}
		if (fallback == NONE)
			fallback = g->reflection_map.index;
	}
	return fallback;
}

/* Synthesize and register a real shader_transparent_glass ('sgla') tag in
global_tag_instances, returning its tag_index (NONE on failure). */
static long mtess_register_synthetic_glass_shader(struct mtess_attach_glass_spec const *spec)
{
	long existing = 0;
	struct cache_file_tag_instance *cur;
	struct cache_file_tag_instance *grown;
	struct mtess_shader_transparent_glass_def *def;
	char *name_copy;
	long i, max_salt = 0, new_index, cubemap_tag;
	struct cache_file_tag_instance *slot;

	if (!spec || !spec->tag_name || g_attach_synth_count >= MTESS_ATTACH_MAX_SYNTH_SHADERS)
		return NONE;
	cur = (struct cache_file_tag_instance *)cache_files_tag_instances(&existing);
	if (!cur || existing <= 0 || existing >= 32766)
		return NONE;

	/* Reuse if already registered during this map load. */
	for (i = 0; i < existing; i++)
	{
		if (cur[i].group_tag == 'sgla' && cur[i].name && mtess_stricmp_ascii(cur[i].name, spec->tag_name))
			return cur[i].tag_index;
	}

	def = (struct mtess_shader_transparent_glass_def *)calloc(1, sizeof(*def));
	name_copy = (char *)malloc(strlen(spec->tag_name) + 1);
	grown = (struct cache_file_tag_instance *)malloc((size_t)(existing + 1) * sizeof(*grown));
	if (!def || !name_copy || !grown)
	{
		safe_free(def);
		safe_free(name_copy);
		safe_free(grown);
		return NONE;
	}

	strcpy(name_copy, spec->tag_name);
	cubemap_tag = mtess_find_glass_cubemap_tag();

	def->shader.base.type = (short)MTESS_SHADER_TYPE_TRANSPARENT_GLASS;
	def->flags = spec->flags;
	def->tint_color.red = spec->tint_rgb[0];
	def->tint_color.green = spec->tint_rgb[1];
	def->tint_color.blue = spec->tint_rgb[2];
	def->tint_map_scale = 1.0f;
	def->tint_map.group_tag = 'bitm';
	def->tint_map.index = NONE;

	def->reflection_flags = 0;
	def->reflection_type = (cubemap_tag != NONE)
		? (short)MTESS_ATTACH_GLASS_REFLECTION_FLAT_CUBE
		: (short)MTESS_ATTACH_GLASS_REFLECTION_DYNAMIC_MIRROR;
	def->reflection_view_perpendicular_color.alpha = spec->perp_argb[0];
	def->reflection_view_perpendicular_color.red = spec->perp_argb[1];
	def->reflection_view_perpendicular_color.green = spec->perp_argb[2];
	def->reflection_view_perpendicular_color.blue = spec->perp_argb[3];
	def->reflection_view_parallel_color.alpha = spec->par_argb[0];
	def->reflection_view_parallel_color.red = spec->par_argb[1];
	def->reflection_view_parallel_color.green = spec->par_argb[2];
	def->reflection_view_parallel_color.blue = spec->par_argb[3];
	def->reflection_map.group_tag = 'bitm';
	def->reflection_map.index = cubemap_tag;
	def->reflection_bump_map_scale = 1.0f;
	def->reflection_bump_map.group_tag = 'bitm';
	def->reflection_bump_map.index = NONE;

	def->diffuse_map_scale = 1.0f;
	def->diffuse_map.group_tag = 'bitm';
	def->diffuse_map.index = NONE;
	def->diffuse_detail_map_scale = 1.0f;
	def->diffuse_detail_map.group_tag = 'bitm';
	def->diffuse_detail_map.index = NONE;

	memcpy(grown, cur, (size_t)existing * sizeof(*grown));
	for (i = 0; i < existing; i++)
	{
		long salt = (long)(((unsigned long)cur[i].tag_index >> 16) & 0xFFFFUL);

		if (salt > max_salt)
			max_salt = salt;
	}
	if (max_salt <= 0)
		max_salt = 0xE174;
	new_index = (((max_salt + 1) & 0x7FFF) << 16) | (existing & 0xFFFF);

	slot = &grown[existing];
	memset(slot, 0, sizeof(*slot));
	slot->group_tag = 'sgla';
	slot->parent_group_tags[0] = SHADER_DEFINITION_TAG;
	slot->parent_group_tags[1] = NONE;
	slot->tag_index = new_index;
	slot->name = name_copy;
	slot->base_address = def;

	if (!g_attach_orig_tag_instances)
	{
		g_attach_orig_tag_instances = cur;
		g_attach_orig_tag_count = existing;
	}
	else if (g_attach_grown_tag_instances && g_attach_grown_tag_instances == cur)
	{
		free(g_attach_grown_tag_instances);
	}
	g_attach_grown_tag_instances = grown;
	g_attach_synth_defs[g_attach_synth_count] = def;
	g_attach_synth_names[g_attach_synth_count] = name_copy;
	g_attach_synth_count++;

	cache_files_set_tag_instances(grown, existing + 1);
	return new_index;
}

/* Append a shader reference to model->shaders (backing up original block once). */
static short mtess_append_model_shader(struct model *model, long shader_tag_index, char const *shader_name)
{
	long old_count = model->shaders.count;
	long new_count = old_count + 1;
	struct mtess_model_shader_reference *arr;
	struct mtess_model_shader_reference *dst;
	long bi, found_backup = -1;

	if (old_count < 0 || new_count > MAXIMUM_SHADERS_PER_MODEL)
		return NONE;
	for (bi = 0; bi < g_attach_shader_backup_count; bi++)
	{
		if (g_attach_shader_backups[bi].model == model)
		{
			found_backup = bi;
			break;
		}
	}
	if (found_backup < 0 && g_attach_shader_backup_count >= MTESS_ATTACH_MAX_MODELS)
		return NONE;

	arr = (struct mtess_model_shader_reference *)calloc((size_t)new_count, sizeof(*arr));
	if (!arr)
		return NONE;
	if (old_count > 0 && model->shaders.address)
		memcpy(arr, model->shaders.address, (size_t)old_count * sizeof(*arr));

	dst = &arr[old_count];
	dst->shader.group_tag = SHADER_DEFINITION_TAG;
	dst->shader.name = (char *)shader_name;
	dst->shader.name_length = shader_name ? (long)strlen(shader_name) : 0;
	dst->shader.index = shader_tag_index;
	dst->permutation_index = 0;

	if (found_backup < 0)
	{
		struct mtess_attach_shader_backup *b = &g_attach_shader_backups[g_attach_shader_backup_count++];

		b->model = model;
		b->orig_address = model->shaders.address;
		b->orig_count = old_count;
		b->new_mem = arr;
	}
	else
	{
		free(g_attach_shader_backups[found_backup].new_mem);
		g_attach_shader_backups[found_backup].new_mem = arr;
	}

	model->shaders.address = arr;
	model->shaders.count = new_count;
	return (short)old_count;
}

/* ---------- Pilot R4 Curved Smoked Visor Pane & Rolled Elastomer Rim/Seal
Exact geometry & analytic normal profile from Astra's approved Pilot-R4 study
(optical.py:76-106 + lens.glsl):
  optical(y, z) = 58.40 - 0.0105*y^2 - 0.00000385*y^4 - 0.018*z^2 - 0.000063*z^4 (mm)
  normal(y, z)  = unit(1, 0.021*y + 0.0000154*y^3, 0.036*z + 0.000252*z^3)
  bound(a)      = (cos a, sin a) / (cos^6 a + sin^6 a)^(1/6)
  pos_wu        = (optical(y, z) - drop, y, z + 584.5) * 0.001 (bind-pose model space)
Real-time hero budget: 32 angular x (4+2) pane rings = 352 tris + 5 rolled rim
rings = 320 tris => 672 tris total, +2.52 mm guaranteed clearance over retail
Pilot face/instruments. */

enum
{
	MTESS_PILOT_VISOR_N_ANG = 32,
	MTESS_PILOT_VISOR_PANE_RINGS = 6,
	MTESS_PILOT_VISOR_RIM_RINGS = 6
};

struct mtess_pilot_ring_spec
{
	double w;
	double h;
	double drop;
	double slope;
};

static void mtess_pilot_eval_ring_vertex(
	double bx,
	double by,
	double w,
	double h,
	double drop,
	double slope,
	float out_pos[3],
	float out_nrm[3])
{
	double y = bx * w;
	double z = by * h;
	double y2 = y * y;
	double z2 = z * z;
	double x = 58.40 - 0.0105 * y2 - 0.00000385 * y2 * y2 - 0.018 * z2 - 0.000063 * z2 * z2 - drop;
	double nx = 1.0;
	double ny = 0.021 * y + 0.0000154 * y2 * y;
	double nz = 0.036 * z + 0.000252 * z2 * z;
	double nlen = sqrt(nx * nx + ny * ny + nz * nz);

	if (nlen > 1e-12)
	{
		nx /= nlen;
		ny /= nlen;
		nz /= nlen;
	}
	if (slope > 0.0 && w > 1e-6 && h > 1e-6)
	{
		double bx2 = bx * bx;
		double by2 = by * by;
		double ey = (bx2 * bx2 * bx) / w;
		double ez = (by2 * by2 * by) / h;
		double elen = sqrt(ey * ey + ez * ez);

		if (elen > 1e-12)
		{
			ey /= elen;
			ez /= elen;
			ny += slope * ey;
			nz += slope * ez;
			nlen = sqrt(nx * nx + ny * ny + nz * nz);
			if (nlen > 1e-12)
			{
				nx /= nlen;
				ny /= nlen;
				nz /= nlen;
			}
		}
	}

	out_pos[0] = (float)(x * 0.001);
	out_pos[1] = (float)(y * 0.001);
	out_pos[2] = (float)((z + 584.5) * 0.001);
	out_nrm[0] = (float)nx;
	out_nrm[1] = (float)ny;
	out_nrm[2] = (float)nz;
}

static void mtess_pilot_superellipse(int j, int n_ang, double *out_bx, double *out_by)
{
	double angle = (double)(j % n_ang) * (2.0 * MTESS_PI / (double)n_ang);
	double ca = cos(angle);
	double sa = sin(angle);
	double c2 = ca * ca;
	double s2 = sa * sa;
	double r6 = pow(c2 * c2 * c2 + s2 * s2 * s2, 1.0 / 6.0);

	if (r6 < 1e-12)
		r6 = 1.0;
	*out_bx = ca / r6;
	*out_by = sa / r6;
}

static boolean mtess_build_pilot_r4_visor_pane(
	struct model const *model,
	short node_index,
	struct mtess_attach_mesh_out *out)
{
	static struct mtess_pilot_ring_spec const pane_rings[MTESS_PILOT_VISOR_PANE_RINGS] =
	{
		{ 34.1 * 0.28, 12.37 * 0.28, 0.0,   0.0  },
		{ 34.1 * 0.56, 12.37 * 0.56, 0.0,   0.0  },
		{ 34.1 * 0.80, 12.37 * 0.80, 0.0,   0.0  },
		{ 34.1 * 1.00, 12.37 * 1.00, 0.0,   0.0  },
		{ 34.36,       12.56,        0.075, 0.46 },
		{ 34.51,       12.74,        0.37,  1.25 }
	};
	long n_ang = MTESS_PILOT_VISOR_N_ANG;
	long vcount = 1L + (long)MTESS_PILOT_VISOR_PANE_RINGS * n_ang;
	long tcount = n_ang + (long)(MTESS_PILOT_VISOR_PANE_RINGS - 1) * n_ang * 2L;
	float *pos = NULL;
	float *nrm = NULL;
	float *uv = NULL;
	unsigned short *tris = NULL;
	long r, j, ti = 0;

	(void)model;
	(void)node_index;

	pos = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	nrm = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	uv = (float *)malloc((size_t)vcount * 2UL * sizeof(float));
	tris = (unsigned short *)malloc((size_t)tcount * 3UL * sizeof(unsigned short));
	if (!pos || !nrm || !uv || !tris)
	{
		safe_free(pos);
		safe_free(nrm);
		safe_free(uv);
		safe_free(tris);
		return FALSE;
	}

	/* Vertex 0: center apex of optical visor surface */
	pos[0] = 0.0584f;
	pos[1] = 0.0f;
	pos[2] = 0.5845f;
	nrm[0] = 1.0f;
	nrm[1] = 0.0f;
	nrm[2] = 0.0f;
	uv[0] = 0.5f;
	uv[1] = 0.5f;

	for (r = 0; r < MTESS_PILOT_VISOR_PANE_RINGS; r++)
	{
		double w = pane_rings[r].w;
		double h = pane_rings[r].h;
		double drop = pane_rings[r].drop;
		double slope = pane_rings[r].slope;

		for (j = 0; j < n_ang; j++)
		{
			double bx, by;
			long vi = 1L + r * n_ang + j;

			mtess_pilot_superellipse((int)j, (int)n_ang, &bx, &by);
			mtess_pilot_eval_ring_vertex(bx, by, w, h, drop, slope, &pos[vi * 3], &nrm[vi * 3]);
			uv[vi * 2 + 0] = (float)(0.5 + 0.45 * (bx * w / 35.0));
			uv[vi * 2 + 1] = (float)(0.5 + 0.45 * (by * h / 13.0));
		}
	}

	/* Center fan with Halo CW outward winding: (center, ring0_k, ring0_i) */
	for (j = 0; j < n_ang; j++)
	{
		long k = (j + 1L) % n_ang;

		tris[ti * 3 + 0] = 0;
		tris[ti * 3 + 1] = (unsigned short)(1L + k);
		tris[ti * 3 + 2] = (unsigned short)(1L + j);
		ti++;
	}

	/* Concentric quad strips with Halo CW outward winding: (a_j, a_k, b_j), (a_k, b_k, b_j) */
	for (r = 0; r < MTESS_PILOT_VISOR_PANE_RINGS - 1; r++)
	{
		long base_a = 1L + r * n_ang;
		long base_b = 1L + (r + 1L) * n_ang;

		for (j = 0; j < n_ang; j++)
		{
			long k = (j + 1L) % n_ang;

			tris[ti * 3 + 0] = (unsigned short)(base_a + j);
			tris[ti * 3 + 1] = (unsigned short)(base_a + k);
			tris[ti * 3 + 2] = (unsigned short)(base_b + j);
			ti++;

			tris[ti * 3 + 0] = (unsigned short)(base_a + k);
			tris[ti * 3 + 1] = (unsigned short)(base_b + k);
			tris[ti * 3 + 2] = (unsigned short)(base_b + j);
			ti++;
		}
	}

	out->pos = pos;
	out->nrm = nrm;
	out->uv = uv;
	out->tris = tris;
	out->vcount = vcount;
	out->tcount = ti;
	return TRUE;
}

static boolean mtess_build_pilot_r4_visor_rim(
	struct model const *model,
	short node_index,
	struct mtess_attach_mesh_out *out)
{
	/* Starts seamlessly on the outer glass ring (34.51, 12.74, 0.37, 1.25) and
	sweeps all 5 elastomer gasket/return rings from optical.py:102-103. */
	static struct mtess_pilot_ring_spec const rim_rings[MTESS_PILOT_VISOR_RIM_RINGS] =
	{
		{ 34.51, 12.74, 0.37, 1.25 },
		{ 34.63, 12.84, 0.66, 1.80 },
		{ 34.87, 13.10, 0.67, 1.00 },
		{ 35.10, 13.35, 0.79, 1.50 },
		{ 35.25, 13.48, 1.03, 2.60 },
		{ 35.25, 13.48, 8.00, 11.0 }
	};
	long n_ang = MTESS_PILOT_VISOR_N_ANG;
	long cols = n_ang + 1L; /* duplicate seam column for continuous UVs */
	long vcount = (long)MTESS_PILOT_VISOR_RIM_RINGS * cols;
	long tcount = (long)(MTESS_PILOT_VISOR_RIM_RINGS - 1) * n_ang * 2L;
	float *pos = NULL;
	float *nrm = NULL;
	float *uv = NULL;
	unsigned short *tris = NULL;
	long r, j, ti = 0;

	(void)model;
	(void)node_index;

	pos = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	nrm = (float *)malloc((size_t)vcount * 3UL * sizeof(float));
	uv = (float *)malloc((size_t)vcount * 2UL * sizeof(float));
	tris = (unsigned short *)malloc((size_t)tcount * 3UL * sizeof(unsigned short));
	if (!pos || !nrm || !uv || !tris)
	{
		safe_free(pos);
		safe_free(nrm);
		safe_free(uv);
		safe_free(tris);
		return FALSE;
	}

	/* Map UVs squarely inside actor_human.glsl HUMAN_PROF_PILOT_BODY is_gasket:
	q.x in [438..455), q.y in [390..445) on 512x512 atlas -> satin blue-black elastomer. */
	for (r = 0; r < MTESS_PILOT_VISOR_RIM_RINGS; r++)
	{
		double w = rim_rings[r].w;
		double h = rim_rings[r].h;
		double drop = rim_rings[r].drop;
		double slope = rim_rings[r].slope;
		double u_gasket = (440.0 + 12.0 * ((double)r / (double)(MTESS_PILOT_VISOR_RIM_RINGS - 1))) / 512.0;

		for (j = 0; j < cols; j++)
		{
			double bx, by;
			double v_gasket = (394.0 + 46.0 * ((double)j / (double)n_ang)) / 512.0;
			long vi = r * cols + j;

			mtess_pilot_superellipse((int)j, (int)n_ang, &bx, &by);
			mtess_pilot_eval_ring_vertex(bx, by, w, h, drop, slope, &pos[vi * 3], &nrm[vi * 3]);
			uv[vi * 2 + 0] = (float)u_gasket;
			uv[vi * 2 + 1] = (float)v_gasket;
		}
	}

	for (r = 0; r < MTESS_PILOT_VISOR_RIM_RINGS - 1; r++)
	{
		long base_a = r * cols;
		long base_b = (r + 1L) * cols;

		for (j = 0; j < n_ang; j++)
		{
			tris[ti * 3 + 0] = (unsigned short)(base_a + j);
			tris[ti * 3 + 1] = (unsigned short)(base_a + j + 1L);
			tris[ti * 3 + 2] = (unsigned short)(base_b + j);
			ti++;

			tris[ti * 3 + 0] = (unsigned short)(base_a + j + 1L);
			tris[ti * 3 + 1] = (unsigned short)(base_b + j + 1L);
			tris[ti * 3 + 2] = (unsigned short)(base_b + j);
			ti++;
		}
	}

	out->pos = pos;
	out->nrm = nrm;
	out->uv = uv;
	out->tris = tris;
	out->vcount = vcount;
	out->tcount = ti;
	return TRUE;
}

/* Pilot R4 smoked optical lens spec (matches pilot-r4/lens.glsl: tint=(0.48,0.625,0.74),
perpendicular F0=(0.047,0.068,0.097), parallel F90=(1,1,1)). */
static struct mtess_attach_glass_spec const g_pilot_r4_visor_glass_spec =
{
	"characters\\pilot\\shaders\\pilot_visor_r4_glass",
	{ 0.48f, 0.625f, 0.74f },
	{ 1.0f, 0.047f, 0.068f, 0.097f },
	{ 1.0f, 1.0f, 1.0f, 1.0f },
	0
};

static struct mtess_bone_attachment_part_desc const g_pilot_r4_visor_parts[] =
{
	{
		"pilot_r4_visor_rim",
		MTESS_ATTACH_SHADER_EXISTING_SUBSTR,
		"pilot_body",
		NULL,
		mtess_build_pilot_r4_visor_rim
	},
	{
		"pilot_r4_visor_pane",
		MTESS_ATTACH_SHADER_SYNTHETIC_GLASS,
		NULL,
		&g_pilot_r4_visor_glass_spec,
		mtess_build_pilot_r4_visor_pane
	}
};

static struct mtess_bone_attachment_desc const g_mtess_bone_attachments[] =
{
	{
		"pilot_r4_visor",
		"characters/pilot/pilot",
		"bip01 head",
		4, 4,
		g_pilot_r4_visor_parts,
		(long)(sizeof(g_pilot_r4_visor_parts) / sizeof(g_pilot_r4_visor_parts[0]))
	}
};

#define MTESS_BONE_ATTACHMENT_COUNT (sizeof(g_mtess_bone_attachments) / sizeof(g_mtess_bone_attachments[0]))

/* Build D3D8 compressed vertex & triangle buffers for a single rigidly-skinned
bone attachment part and populate *out_part. */
static boolean mtess_build_attachment_part(
	struct model const *model,
	short head_node,
	short shader_index,
	struct mtess_attach_mesh_out const *mesh,
	char const *label,
	struct mtess_model_geometry_part *out_part)
{
	struct model_vertex_uncompressed *verts = NULL;
	real_vector3d *acc_t = NULL;
	real_vector3d *acc_b = NULL;
	void *vb_mem = NULL;
	void *ib_mem = NULL;
	boolean vb_contiguous = FALSE;
	boolean ib_contiguous = FALSE;
	unsigned long vb_bytes, ib_bytes;
	struct vertex_buffer new_vb;
	struct triangle_buffer new_ib;
	char geo_name[64];
	real uv_su, uv_sv;
	double cx = 0.0, cy = 0.0, cz = 0.0;
	long i, t;
	boolean ok = FALSE;

	if (!model || !mesh || !out_part || mesh->vcount < 3 || mesh->vcount >= UNSIGNED_SHORT_MAX ||
		mesh->tcount <= 0 || g_attach_part_backup_count >= MTESS_ATTACH_MAX_PARTS)
	{
		return FALSE;
	}

	memset(&new_vb, 0, sizeof(new_vb));
	memset(&new_ib, 0, sizeof(new_ib));

	uv_su = (model->base_map_scale.i > 1e-6f || model->base_map_scale.i < -1e-6f)
		? model->base_map_scale.i : 1.0f;
	uv_sv = (model->base_map_scale.j > 1e-6f || model->base_map_scale.j < -1e-6f)
		? model->base_map_scale.j : 1.0f;

	verts = (struct model_vertex_uncompressed *)malloc((size_t)mesh->vcount * sizeof(*verts));
	acc_t = (real_vector3d *)calloc((size_t)mesh->vcount, sizeof(*acc_t));
	acc_b = (real_vector3d *)calloc((size_t)mesh->vcount, sizeof(*acc_b));
	if (!verts || !acc_t || !acc_b)
		goto cleanup;

	for (t = 0; t < mesh->tcount; t++)
	{
		unsigned short i0 = mesh->tris[t * 3 + 0];
		unsigned short i1 = mesh->tris[t * 3 + 1];
		unsigned short i2 = mesh->tris[t * 3 + 2];
		real e1x = mesh->pos[i1 * 3 + 0] - mesh->pos[i0 * 3 + 0];
		real e1y = mesh->pos[i1 * 3 + 1] - mesh->pos[i0 * 3 + 1];
		real e1z = mesh->pos[i1 * 3 + 2] - mesh->pos[i0 * 3 + 2];
		real e2x = mesh->pos[i2 * 3 + 0] - mesh->pos[i0 * 3 + 0];
		real e2y = mesh->pos[i2 * 3 + 1] - mesh->pos[i0 * 3 + 1];
		real e2z = mesh->pos[i2 * 3 + 2] - mesh->pos[i0 * 3 + 2];
		real du1 = mesh->uv[i1 * 2 + 0] - mesh->uv[i0 * 2 + 0];
		real dv1 = mesh->uv[i1 * 2 + 1] - mesh->uv[i0 * 2 + 1];
		real du2 = mesh->uv[i2 * 2 + 0] - mesh->uv[i0 * 2 + 0];
		real dv2 = mesh->uv[i2 * 2 + 1] - mesh->uv[i0 * 2 + 1];
		real det = du1 * dv2 - du2 * dv1;

		if (fabs((double)det) > 1e-12)
		{
			real s = (det >= 0.0f) ? 1.0f : -1.0f;
			real tx = (dv2 * e1x - dv1 * e2x) * s;
			real ty = (dv2 * e1y - dv1 * e2y) * s;
			real tz = (dv2 * e1z - dv1 * e2z) * s;
			real bx = (-du2 * e1x + du1 * e2x) * s;
			real by = (-du2 * e1y + du1 * e2y) * s;
			real bz = (-du2 * e1z + du1 * e2z) * s;

			acc_t[i0].i += tx; acc_t[i0].j += ty; acc_t[i0].k += tz;
			acc_t[i1].i += tx; acc_t[i1].j += ty; acc_t[i1].k += tz;
			acc_t[i2].i += tx; acc_t[i2].j += ty; acc_t[i2].k += tz;

			acc_b[i0].i += bx; acc_b[i0].j += by; acc_b[i0].k += bz;
			acc_b[i1].i += bx; acc_b[i1].j += by; acc_b[i1].k += bz;
			acc_b[i2].i += bx; acc_b[i2].j += by; acc_b[i2].k += bz;
		}
	}

	for (i = 0; i < mesh->vcount; i++)
	{
		struct model_vertex_uncompressed *dst = &verts[i];
		real_vector3d n, tv, bv, cross_nt;
		real dot_nt, hand;

		dst->position.x = mesh->pos[i * 3 + 0];
		dst->position.y = mesh->pos[i * 3 + 1];
		dst->position.z = mesh->pos[i * 3 + 2];
		cx += (double)dst->position.x;
		cy += (double)dst->position.y;
		cz += (double)dst->position.z;

		n.i = mesh->nrm[i * 3 + 0];
		n.j = mesh->nrm[i * 3 + 1];
		n.k = mesh->nrm[i * 3 + 2];
		vec3_ensure_unit(&n, 1.0f, 0.0f, 0.0f);

		tv = acc_t[i];
		dot_nt = vec3_dot(&n, &tv);
		tv.i -= n.i * dot_nt;
		tv.j -= n.j * dot_nt;
		tv.k -= n.k * dot_nt;
		if (vec3_normalize(&tv) <= 1e-6f)
		{
			real_vector3d ref;

			ref.i = (fabs((double)n.i) < 0.9) ? 1.0f : 0.0f;
			ref.j = (fabs((double)n.i) < 0.9) ? 0.0f : 1.0f;
			ref.k = 0.0f;
			vec3_cross(&n, &ref, &tv);
			vec3_ensure_unit(&tv, 0.0f, 1.0f, 0.0f);
		}
		vec3_cross(&n, &tv, &cross_nt);
		hand = (vec3_dot(&cross_nt, &acc_b[i]) < 0.0f) ? -1.0f : 1.0f;
		bv.i = cross_nt.i * hand;
		bv.j = cross_nt.j * hand;
		bv.k = cross_nt.k * hand;
		vec3_ensure_unit(&bv, 0.0f, 0.0f, 1.0f);

		dst->normal = n;
		dst->tangent = tv;
		dst->binormal = bv;
		/* Pre-divide by model->base_map_scale so both the Xbox vertex shader and
		world_rt_game.c reconstruct the exact target UV from compressed int16s. */
		dst->texcoord.x = mesh->uv[i * 2 + 0] / uv_su;
		dst->texcoord.y = mesh->uv[i * 2 + 1] / uv_sv;
		if (mesh->nodes2 && mesh->weights2)
		{
			real w0 = clamp01((real)mesh->weights2[i * 2 + 0]);

			dst->nodes[0] = mesh->nodes2[i * 2 + 0];
			dst->nodes[1] = mesh->nodes2[i * 2 + 1];
			dst->node_weights[0] = w0;
			dst->node_weights[1] = 1.0f - w0;
		}
		else
		{
			dst->nodes[0] = head_node;
			dst->nodes[1] = head_node;
			dst->node_weights[0] = 1.0f;
			dst->node_weights[1] = 0.0f;
		}
	}

	vb_bytes = (unsigned long)mesh->vcount * (unsigned long)sizeof(struct model_vertex_compressed);
	ib_bytes = (unsigned long)mesh->tcount * 3UL * (unsigned long)sizeof(unsigned short);
	vb_mem = geometry_mem_alloc(vb_bytes, &vb_contiguous);
	ib_mem = geometry_mem_alloc(ib_bytes, &ib_contiguous);
	if (!vb_mem || !ib_mem)
		goto cleanup;

	rasterizer_geometry_compress_vertices(
		_rasterizer_vertex_type_model_uncompressed,
		mesh->vcount,
		vb_mem,
		(long)vb_bytes,
		verts,
		mesh->vcount * (long)sizeof(struct model_vertex_uncompressed));
	memcpy(ib_mem, mesh->tris, (size_t)ib_bytes);

	snprintf(geo_name, sizeof(geo_name), "%s vb %ld", label, g_attach_part_backup_count);
	d3d8_geometry_named(vb_mem, vb_bytes, geo_name);
	snprintf(geo_name, sizeof(geo_name), "%s ib %ld", label, g_attach_part_backup_count);
	d3d8_geometry_named(ib_mem, ib_bytes, geo_name);

	if (!rasterizer_vertex_buffer_new(&new_vb, _rasterizer_vertex_type_model_compressed,
			mesh->vcount, vb_mem, (long)vb_bytes) ||
		!rasterizer_triangle_buffer_new(&new_ib, _triangle_buffer_type_triangles,
			mesh->tcount, ib_mem))
	{
		if (new_ib.hardware_format)
			rasterizer_triangle_buffer_delete(&new_ib);
		if (new_vb.hardware_format)
			rasterizer_vertex_buffer_delete(&new_vb);
		goto cleanup;
	}

	{
		struct mtess_attach_part_backup *pb = &g_attach_part_backups[g_attach_part_backup_count++];

		pb->vertex_buffer = new_vb;
		pb->triangle_buffer = new_ib;
		pb->vb_mem = vb_mem;
		pb->vb_contiguous = vb_contiguous;
		pb->ib_mem = ib_mem;
		pb->ib_contiguous = ib_contiguous;
	}

	memset(out_part, 0, sizeof(*out_part));
	out_part->flags = 0;
	out_part->shader_index = shader_index;
	out_part->previous_part_index = -1;
	out_part->next_part_index = -1;
	out_part->centroid_primary_node_index = head_node;
	out_part->centroid_secondary_node_index = head_node;
	out_part->centroid_primary_node_weight = 1.0f;
	out_part->centroid_secondary_node_weight = 0.0f;
	out_part->centroid.x = (real)(cx / (double)mesh->vcount);
	out_part->centroid.y = (real)(cy / (double)mesh->vcount);
	out_part->centroid.z = (real)(cz / (double)mesh->vcount);
	out_part->vertex_buffer = new_vb;
	out_part->triangle_buffer = new_ib;

	vb_mem = NULL;
	ib_mem = NULL;
	ok = TRUE;

cleanup:
	if (vb_mem)
	{
		d3d8_geometry_unnamed(vb_mem);
		geometry_mem_free(vb_mem, vb_contiguous);
	}
	if (ib_mem)
	{
		d3d8_geometry_unnamed(ib_mem);
		geometry_mem_free(ib_mem, ib_contiguous);
	}
	safe_free(acc_b);
	safe_free(acc_t);
	safe_free(verts);
	return ok;
}

static void mtess_append_bone_attachments(struct model *model, char const *model_name)
{
	char folded[256];
	size_t di;

	if (!model || !model_name || !model->nodes.address || model->nodes.count <= 0 ||
		!model->geometries.address || model->geometries.count <= 0 ||
		!model->regions.address || model->regions.count <= 0 ||
		!model->shaders.address || model->shaders.count <= 0)
	{
		return;
	}

	fold_tag_name(model_name, folded, sizeof(folded));

	for (di = 0; di < MTESS_BONE_ATTACHMENT_COUNT; di++)
	{
		struct mtess_bone_attachment_desc const *desc = &g_mtess_bone_attachments[di];
		short head_node;
		short geom_ids[MAXIMUM_REGIONS_PER_MODEL * 5];
		long geom_id_count = 0;
		long r_idx, g_i, p_i;
		short resolved_shaders[16];
		long total_tris = 0, total_verts = 0;
		long added_geoms = 0;

		if (strcmp(folded, desc->model_match) != 0)
			continue;
		/* Pilot R4 visor attachment migrated to 64-bit Vulkan host FP32 pipeline (rt_mesh_refine.c) */
		if (mtess_host_refine_active() && strcmp(desc->name, "pilot_r4_visor") == 0)
			continue;
		if (desc->part_count <= 0 || desc->part_count > 16)
			continue;

		head_node = mtess_find_model_node(model, desc->bone_name);
		if (head_node == NONE)
		{
			platform_log("model_attach: %s skipped (%s: node '%s' not found)",
				desc->name, model_name, desc->bone_name);
			continue;
		}

		/* Collect unique geometry indices referenced in [min_lod .. max_lod]. */
		for (r_idx = 0; r_idx < model->regions.count; r_idx++)
		{
			struct model_region const *region = TAG_BLOCK_GET_ELEMENT(&model->regions, r_idx, struct model_region);
			long perm_idx;

			if (!region || !region->permutations.address || region->permutations.count <= 0)
				continue;
			for (perm_idx = 0; perm_idx < region->permutations.count; perm_idx++)
			{
				struct model_region_permutation const *perm =
					TAG_BLOCK_GET_ELEMENT(&region->permutations, perm_idx, struct model_region_permutation);
				long lod;

				if (!perm)
					continue;
				for (lod = desc->max_lod; lod >= desc->min_lod; lod--)
				{
					short gidx;
					long k;
					boolean dup = FALSE;

					if (lod < 0 || lod >= 5)
						continue;
					gidx = perm->geometry_indices[lod];
					if (!VALID_INDEX(gidx, model->geometries.count))
						continue;
					for (k = 0; k < geom_id_count; k++)
					{
						if (geom_ids[k] == gidx)
						{
							dup = TRUE;
							break;
						}
					}
					if (!dup && geom_id_count < (long)(sizeof(geom_ids) / sizeof(geom_ids[0])))
						geom_ids[geom_id_count++] = gidx;
				}
			}
		}
		if (geom_id_count <= 0)
			continue;

		/* Resolve or synthesize shaders for every attachment part. */
		for (p_i = 0; p_i < desc->part_count; p_i++)
		{
			struct mtess_bone_attachment_part_desc const *pdesc = &desc->parts[p_i];

			resolved_shaders[p_i] = NONE;
			if (pdesc->shader_mode == MTESS_ATTACH_SHADER_EXISTING_SUBSTR)
			{
				resolved_shaders[p_i] = mtess_find_model_shader_substr(model, pdesc->shader_match);
			}
			else if (pdesc->shader_mode == MTESS_ATTACH_SHADER_SYNTHETIC_GLASS && pdesc->glass_spec)
			{
				long tag_index = mtess_register_synthetic_glass_shader(pdesc->glass_spec);

				if (tag_index != NONE)
					resolved_shaders[p_i] = mtess_append_model_shader(model, tag_index, pdesc->glass_spec->tag_name);
			}
		}

		/* Append attachment parts to each unique hero geometry. */
		for (g_i = 0; g_i < geom_id_count; g_i++)
		{
			struct mtess_model_geometry *geom =
				TAG_BLOCK_GET_ELEMENT(&model->geometries, geom_ids[g_i], struct mtess_model_geometry);
			long old_parts, new_part_slots = 0, added_here = 0;
			struct mtess_model_geometry_part *new_arr;
			long bi, found_backup = -1;

			if (!geom || !geom->parts.address || geom->parts.count < 0)
				continue;
			old_parts = geom->parts.count;
			for (p_i = 0; p_i < desc->part_count; p_i++)
			{
				if (resolved_shaders[p_i] != NONE && desc->parts[p_i].build_mesh)
					new_part_slots++;
			}
			if (new_part_slots <= 0 || old_parts + new_part_slots > MAXIMUM_PARTS_PER_MODEL_GEOMETRY)
				continue;

			for (bi = 0; bi < g_attach_geom_backup_count; bi++)
			{
				if (g_attach_geom_backups[bi].geom == geom)
				{
					found_backup = bi;
					break;
				}
			}
			if (found_backup < 0 && g_attach_geom_backup_count >= MTESS_ATTACH_MAX_GEOMS)
				continue;

			new_arr = (struct mtess_model_geometry_part *)calloc((size_t)(old_parts + new_part_slots), sizeof(*new_arr));
			if (!new_arr)
				continue;
			if (old_parts > 0)
				memcpy(new_arr, geom->parts.address, (size_t)old_parts * sizeof(*new_arr));

			for (p_i = 0; p_i < desc->part_count; p_i++)
			{
				struct mtess_bone_attachment_part_desc const *pdesc = &desc->parts[p_i];
				struct mtess_attach_mesh_out mesh_out;

				if (resolved_shaders[p_i] == NONE || !pdesc->build_mesh)
					continue;
				memset(&mesh_out, 0, sizeof(mesh_out));
				if (!pdesc->build_mesh(model, head_node, &mesh_out))
					continue;
				if (mtess_build_attachment_part(model, head_node, resolved_shaders[p_i],
						&mesh_out, pdesc->label, &new_arr[old_parts + added_here]))
				{
					added_here++;
					total_tris += mesh_out.tcount;
					total_verts += mesh_out.vcount;
				}
				safe_free(mesh_out.pos);
				safe_free(mesh_out.nrm);
				safe_free(mesh_out.uv);
				safe_free(mesh_out.tris);
				safe_free(mesh_out.nodes2);
				safe_free(mesh_out.weights2);
			}

			if (added_here <= 0)
			{
				free(new_arr);
				continue;
			}

			if (found_backup < 0)
			{
				struct mtess_attach_geom_backup *gb = &g_attach_geom_backups[g_attach_geom_backup_count++];

				gb->geom = geom;
				gb->orig_address = geom->parts.address;
				gb->orig_count = old_parts;
				gb->new_mem = new_arr;
			}
			else
			{
				free(g_attach_geom_backups[found_backup].new_mem);
				g_attach_geom_backups[found_backup].new_mem = new_arr;
			}
			geom->parts.address = new_arr;
			geom->parts.count = old_parts + added_here;
			added_geoms++;
		}

		if (added_geoms > 0)
		{
			platform_log("model_attach: %s attached to %s node '%s' (%d) across %ld geom(s) (%ld verts, %ld tris)",
				desc->name, model_name, desc->bone_name, (int)head_node, added_geoms, total_verts, total_tris);
		}
	}
}

/* Append pre-built attachment meshes as separate parts to a single model geometry,
recording LIFO backups in g_attach_geom_backups / g_attach_part_backups so
mtess_unload_bone_attachments() restores geom->parts cleanly before g_backups unwinds. */
static boolean mtess_append_geometry_attachment_parts(
	struct model const *model,
	struct mtess_model_geometry *geom,
	short shader_index,
	struct mtess_attach_mesh_out const *meshes,
	char const *const *labels,
	short const *default_nodes,
	long mesh_count,
	long *out_added_verts,
	long *out_added_tris)
{
	long old_parts, added_here = 0;
	long bi, found_backup = -1, mi;
	struct mtess_model_geometry_part *new_arr;

	if (!model || !geom || !geom->parts.address || geom->parts.count < 0 ||
		!meshes || mesh_count <= 0)
	{
		return FALSE;
	}
	old_parts = geom->parts.count;
	if (old_parts + mesh_count > MAXIMUM_PARTS_PER_MODEL_GEOMETRY)
		return FALSE;

	for (bi = 0; bi < g_attach_geom_backup_count; bi++)
	{
		if (g_attach_geom_backups[bi].geom == geom)
		{
			found_backup = bi;
			break;
		}
	}
	if (found_backup < 0 && g_attach_geom_backup_count >= MTESS_ATTACH_MAX_GEOMS)
		return FALSE;

	new_arr = (struct mtess_model_geometry_part *)calloc(
		(size_t)(old_parts + mesh_count), sizeof(*new_arr));
	if (!new_arr)
		return FALSE;
	if (old_parts > 0)
		memcpy(new_arr, geom->parts.address, (size_t)old_parts * sizeof(*new_arr));

	for (mi = 0; mi < mesh_count; mi++)
	{
		short dnode = default_nodes ? default_nodes[mi] : 0;
		char const *lbl = (labels && labels[mi]) ? labels[mi] : "attach";

		if (mtess_build_attachment_part(model, dnode, shader_index,
				&meshes[mi], lbl, &new_arr[old_parts + added_here]))
		{
			added_here++;
			if (out_added_verts) *out_added_verts += meshes[mi].vcount;
			if (out_added_tris) *out_added_tris += meshes[mi].tcount;
		}
	}

	if (added_here <= 0)
	{
		free(new_arr);
		return FALSE;
	}

	if (found_backup < 0)
	{
		struct mtess_attach_geom_backup *gb = &g_attach_geom_backups[g_attach_geom_backup_count++];

		gb->geom = geom;
		gb->orig_address = geom->parts.address;
		gb->orig_count = old_parts;
		gb->new_mem = new_arr;
	}
	else
	{
		free(g_attach_geom_backups[found_backup].new_mem);
		g_attach_geom_backups[found_backup].new_mem = new_arr;
	}
	geom->parts.address = new_arr;
	geom->parts.count = old_parts + added_here;
	return TRUE;
}

static void mtess_unload_bone_attachments(void)
{
	long i;

	/* 1. Delete D3D8 buffers and free geometry memory of appended parts. */
	for (i = g_attach_part_backup_count - 1; i >= 0; i--)
	{
		struct mtess_attach_part_backup *pb = &g_attach_part_backups[i];

		rasterizer_triangle_buffer_delete(&pb->triangle_buffer);
		rasterizer_vertex_buffer_delete(&pb->vertex_buffer);
		if (pb->vb_mem)
		{
			d3d8_geometry_unnamed(pb->vb_mem);
			geometry_mem_free(pb->vb_mem, pb->vb_contiguous);
		}
		if (pb->ib_mem)
		{
			d3d8_geometry_unnamed(pb->ib_mem);
			geometry_mem_free(pb->ib_mem, pb->ib_contiguous);
		}
	}
	g_attach_part_backup_count = 0;

	/* 2. Restore original geometry->parts blocks before g_backups unwinds. */
	for (i = g_attach_geom_backup_count - 1; i >= 0; i--)
	{
		struct mtess_attach_geom_backup *gb = &g_attach_geom_backups[i];

		if (gb->geom)
		{
			gb->geom->parts.address = gb->orig_address;
			gb->geom->parts.count = gb->orig_count;
		}
		safe_free(gb->new_mem);
	}
	g_attach_geom_backup_count = 0;

	/* 3. Restore original model->shaders blocks. */
	for (i = g_attach_shader_backup_count - 1; i >= 0; i--)
	{
		struct mtess_attach_shader_backup *sb = &g_attach_shader_backups[i];

		if (sb->model)
		{
			sb->model->shaders.address = sb->orig_address;
			sb->model->shaders.count = sb->orig_count;
		}
		safe_free(sb->new_mem);
	}
	g_attach_shader_backup_count = 0;

	/* 4. Restore original tag table and free synthetic shader definitions. */
	if (g_attach_orig_tag_instances)
	{
		cache_files_set_tag_instances(g_attach_orig_tag_instances, g_attach_orig_tag_count);
		g_attach_orig_tag_instances = NULL;
		g_attach_orig_tag_count = 0;
	}
	safe_free(g_attach_grown_tag_instances);
	for (i = g_attach_synth_count - 1; i >= 0; i--)
	{
		safe_free(g_attach_synth_defs[i]);
		safe_free(g_attach_synth_names[i]);
	}
	g_attach_synth_count = 0;
}
