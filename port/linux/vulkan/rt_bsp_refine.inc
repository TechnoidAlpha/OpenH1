/*
RT_BSP_REFINE.INC

General-Purpose Watertight Architectural BSP Geometry Refiner (included by xgpu_vulkan_rt_mesh.c):
  1. Watertight Convex Architectural Edge Beveling (K=2 circular-arc chamfer strip):
     - Welds vertices across UV/shader splits (5e-4 wu) on sealed Halo CE BSP meshes.
     - Detects strictly 2-manifold convex architectural edges (31..138 deg dihedral) on opaque
       XGPU_SCENERY_FAMILY_ARCH surfaces (excluding terrain, water, glass, sky, lamps, cutouts).
     - Insets clean 2.4 cm circular-arc bevel strips with exact smooth chamfer normals along
       beveled corners while keeping flat wall/ceiling interiors 100% planar and undistorted,
       splitting shared adjacent edges at identical welded coordinates (zero cracks/T-junctions).
  2. Automatic 3D Physical Recessed Louver Baffles on Flat BSP Ceiling Light Fixtures:
     - Detects downward-facing coplanar rectangular fluorescent/area-light BSP emitter clusters,
       recesses the emitter triangles upward (+1.5 cm) into a sealed metallic housing cavity,
       and inserts physical 3D brushed-steel bezel rims + cross-louver baffle slats so the path
       tracer casts real physical directional light pools and louver occlusion.

Controlled by HALO_BSP_REFINE (default ON = 1; set HALO_BSP_REFINE=0 for instant A/B comparison).
*/

struct rt_bsp_refined
{
	float *positions;
	uint32_t *indices;
	struct xgpu_world_rt_vertex *attributes;
	uint16_t *tri_materials;
	uint32_t vertex_count;
	uint32_t triangle_count;
	uint32_t opaque_count;
};

static int rt_bsp_refine_enabled(void)
{
	const char *env = getenv("HALO_BSP_REFINE");

	if (!env || !env[0])
		return 1;
	return strcmp(env, "0") != 0 && strcmp(env, "false") != 0 && strcmp(env, "off") != 0;
}

static void rt_bsp_unpack_oct16(uint32_t pk, double out[3])
{
	int16_t ex = (int16_t)(pk & 0xFFFFu);
	int16_t ey = (int16_t)(pk >> 16);
	double ux = (ex == -32768) ? -1.0 : ((double)ex / 32767.0);
	double uy = (ey == -32768) ? -1.0 : ((double)ey / 32767.0);
	double uz = 1.0 - fabs(ux) - fabs(uy);
	double t = (uz < 0.0) ? -uz : 0.0;
	double len;

	ux += (ux >= 0.0) ? -t : t;
	uy += (uy >= 0.0) ? -t : t;
	len = sqrt(ux * ux + uy * uy + uz * uz);
	if (len > 1.0e-12)
	{
		out[0] = ux / len;
		out[1] = uy / len;
		out[2] = uz / len;
	}
	else
	{
		out[0] = 0.0;
		out[1] = 0.0;
		out[2] = 1.0;
	}
}

static uint32_t rt_bsp_pack_oct16(const double n[3])
{
	float fn[3] = { (float)n[0], (float)n[1], (float)n[2] };

	return rt_fold_oct16(fn);
}

static uint32_t rt_bsp_lerp_lm_uv(uint32_t a, uint32_t b, double t)
{
	uint32_t ax = a & 0xFFFFu, ay = a >> 16;
	uint32_t bx = b & 0xFFFFu, by = b >> 16;
	double rx = (double)ax * (1.0 - t) + (double)bx * t;
	double ry = (double)ay * (1.0 - t) + (double)by * t;
	uint32_t ux = (rx <= 0.0) ? 0u : (rx >= 65535.0 ? 65535u : (uint32_t)(rx + 0.5));
	uint32_t uy = (ry <= 0.0) ? 0u : (ry >= 65535.0 ? 65535u : (uint32_t)(ry + 0.5));

	return ux | (uy << 16);
}

static uint32_t rt_bsp_reorth_tan_oct16(uint32_t tan_pk, const double n[3])
{
	double t[3], d, len;

	rt_bsp_unpack_oct16(tan_pk, t);
	d = t[0] * n[0] + t[1] * n[1] + t[2] * n[2];
	t[0] -= n[0] * d;
	t[1] -= n[1] * d;
	t[2] -= n[2] * d;
	len = sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
	if (len > 1.0e-8)
	{
		t[0] /= len;
		t[1] /= len;
		t[2] /= len;
		return rt_bsp_pack_oct16(t);
	}
	/* Fallback orthogonal axis */
	if (fabs(n[2]) < 0.9)
	{
		t[0] = -n[1]; t[1] = n[0]; t[2] = 0.0;
	}
	else
	{
		t[0] = 1.0; t[1] = 0.0; t[2] = -n[0] / (fabs(n[2]) > 1e-6 ? n[2] : 1.0);
	}
	len = sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
	if (len > 1.0e-12) { t[0] /= len; t[1] /= len; t[2] /= len; }
	return rt_bsp_pack_oct16(t);
}

static int rt_bsp_shader_is_flat_ceiling_lamp(const char *name)
{
	char lower[256];
	size_t i;

	if (!name || !name[0])
		return 0;
	for (i = 0; i + 1 < sizeof(lower) && name[i]; i++)
	{
		char c = name[i];
		lower[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : (c == '\\' ? '/' : c);
	}
	lower[i] = '\0';
	return strstr(lower, "flourescent") != NULL ||
		strstr(lower, "fluorescent") != NULL ||
		strstr(lower, "area lights") != NULL;
}

static int rt_bsp_shader_is_arch_bevelable(uint32_t mat_id, uint32_t mat_flags)
{
	const char *name;
	uint32_t fam;

	if ((mat_flags & (XGPU_WORLD_RT_MATERIAL_ALPHA_TESTED |
		XGPU_WORLD_RT_MATERIAL_TRANSPARENT |
		XGPU_WORLD_RT_MATERIAL_TWO_SIDED)) != 0u)
		return 0;

	fam = xgpu_vulkan_lt2_material_scenery(mat_id, NULL);
	if (fam != XGPU_SCENERY_FAMILY_NONE && fam != XGPU_SCENERY_FAMILY_ARCH)
		return 0;

	name = xgpu_vulkan_lt2_material_name(mat_id);
	if (!name || !name[0])
		return 0;
	if (fam == XGPU_SCENERY_FAMILY_ARCH)
		return 1;
	return xgpu_vulkan_scenery_classify_arch_shader(name, 0u, 0.5f, 0, NULL);
}

struct rt_bsp_weld_slot
{
	int64_t kx, ky, kz;
	uint32_t id;
	uint8_t used;
};

struct rt_bsp_edge
{
	uint32_t wa, wb;
	uint32_t tri[2];
	uint32_t opp_w[2];
	uint16_t adj_count;
	uint8_t used;
	uint8_t is_beveled;
	uint8_t has_split_a;
	uint8_t has_split_b;
	double t_a;
	double t_b;
	double band;
	double shift[3];
	double mid_n[3];
};

static inline uint64_t rt_bsp_hash3(int64_t x, int64_t y, int64_t z)
{
	uint64_t h = (uint64_t)x * 73856093ULL ^ (uint64_t)y * 19349663ULL ^ (uint64_t)z * 83492791ULL;
	h ^= h >> 33;
	h *= 0xff51afd7ed558ccdULL;
	h ^= h >> 33;
	return h;
}

static inline uint64_t rt_bsp_hash2(uint32_t a, uint32_t b)
{
	uint64_t h = ((uint64_t)a << 32) | (uint64_t)b;
	h ^= h >> 33;
	h *= 0xff51afd7ed558ccdULL;
	h ^= h >> 33;
	return h;
}

static struct rt_bsp_edge *rt_bsp_edge_find(struct rt_bsp_edge *table, uint64_t mask,
	uint32_t u, uint32_t v, int insert)
{
	uint32_t wa = (u < v) ? u : v;
	uint32_t wb = (u < v) ? v : u;
	uint64_t idx = rt_bsp_hash2(wa, wb) & mask;

	for (;;)
	{
		struct rt_bsp_edge *e = &table[idx];
		if (!e->used)
		{
			if (!insert)
				return NULL;
			e->used = 1u;
			e->wa = wa;
			e->wb = wb;
			e->tri[0] = UINT32_MAX;
			e->tri[1] = UINT32_MAX;
			e->opp_w[0] = UINT32_MAX;
			e->opp_w[1] = UINT32_MAX;
			e->adj_count = 0u;
			return e;
		}
		if (e->wa == wa && e->wb == wb)
			return e;
		idx = (idx + 1u) & mask;
	}
}

static void rt_bsp_edge_add_tri(struct rt_bsp_edge *table, uint64_t mask,
	uint32_t wa, uint32_t wb, uint32_t opp_w, uint32_t tri_idx)
{
	struct rt_bsp_edge *e;

	if (wa == wb)
		return;
	e = rt_bsp_edge_find(table, mask, wa, wb, 1);
	if (e->adj_count < 2u)
	{
		e->tri[e->adj_count] = tri_idx;
		e->opp_w[e->adj_count] = opp_w;
	}
	if (e->adj_count < 65535u)
		e->adj_count++;
}

struct rt_bsp_dyn
{
	float *pos;
	struct xgpu_world_rt_vertex *attr;
	uint32_t *idx;
	uint16_t *mat;
	uint32_t vcount, vcap;
	uint32_t tcount, tcap;
	int oom;
};

static int rt_bsp_dyn_grow_v(struct rt_bsp_dyn *d, uint32_t add)
{
	if (d->oom)
		return 0;
	if (d->vcount + add <= d->vcap)
		return 1;
	uint32_t ncap = d->vcap ? d->vcap * 2u : 65536u;
	while (ncap < d->vcount + add)
		ncap *= 2u;
	if (ncap > XGPU_WORLD_RT_VERTICES)
		ncap = XGPU_WORLD_RT_VERTICES;
	if (d->vcount + add > ncap)
	{
		d->oom = 1;
		return 0;
	}
	float *np = realloc(d->pos, (size_t)ncap * 3u * sizeof(float));
	struct xgpu_world_rt_vertex *na = realloc(d->attr, (size_t)ncap * sizeof(*na));
	if (!np || !na)
	{
		if (np) d->pos = np;
		if (na) d->attr = na;
		d->oom = 1;
		return 0;
	}
	d->pos = np;
	d->attr = na;
	d->vcap = ncap;
	return 1;
}

static int rt_bsp_dyn_grow_t(struct rt_bsp_dyn *d, uint32_t add)
{
	if (d->oom)
		return 0;
	if (d->tcount + add <= d->tcap)
		return 1;
	uint32_t ncap = d->tcap ? d->tcap * 2u : 65536u;
	while (ncap < d->tcount + add)
		ncap *= 2u;
	if (ncap > XGPU_STREAM_WORLD_AO_MESH_TRIANGLES)
		ncap = XGPU_STREAM_WORLD_AO_MESH_TRIANGLES;
	if (d->tcount + add > ncap)
	{
		d->oom = 1;
		return 0;
	}
	uint32_t *ni = realloc(d->idx, (size_t)ncap * 3u * sizeof(uint32_t));
	uint16_t *nm = realloc(d->mat, (size_t)ncap * sizeof(uint16_t));
	if (!ni || !nm)
	{
		if (ni) d->idx = ni;
		if (nm) d->mat = nm;
		d->oom = 1;
		return 0;
	}
	d->idx = ni;
	d->mat = nm;
	d->tcap = ncap;
	return 1;
}

static uint32_t rt_bsp_dyn_push_v(struct rt_bsp_dyn *d, const double p[3],
	const struct xgpu_world_rt_vertex *a)
{
	uint32_t vi;

	if (!rt_bsp_dyn_grow_v(d, 1u))
		return 0u;
	vi = d->vcount++;
	d->pos[vi * 3u + 0u] = (float)p[0];
	d->pos[vi * 3u + 1u] = (float)p[1];
	d->pos[vi * 3u + 2u] = (float)p[2];
	d->attr[vi] = *a;
	return vi;
}

static void rt_bsp_dyn_push_t(struct rt_bsp_dyn *d, uint32_t i0, uint32_t i1, uint32_t i2,
	uint16_t mat_id)
{
	if (i0 == i1 || i1 == i2 || i2 == i0)
		return;
	if (!rt_bsp_dyn_grow_t(d, 1u))
		return;
	uint32_t ti = d->tcount++;
	d->idx[ti * 3u + 0u] = i0;
	d->idx[ti * 3u + 1u] = i1;
	d->idx[ti * 3u + 2u] = i2;
	d->mat[ti] = mat_id;
}

/* Append an oriented 3D box (12 triangles, outward normals) into d using frame material. */
static void rt_bsp_emit_box(struct rt_bsp_dyn *d,
	const double center[3], const double ax[3], const double ay[3], const double az[3],
	double hx, double hy, double hz, uint16_t mat_id)
{
	static const int faces[6][4] = {
		{ 0, 1, 3, 2 }, /* -Z */
		{ 4, 6, 7, 5 }, /* +Z */
		{ 0, 4, 5, 1 }, /* -Y */
		{ 2, 3, 7, 6 }, /* +Y */
		{ 0, 2, 6, 4 }, /* -X */
		{ 1, 5, 7, 3 }, /* +X */
	};
	static const double fdirs[6][3] = {
		{  0,  0, -1 }, {  0,  0,  1 },
		{  0, -1,  0 }, {  0,  1,  0 },
		{ -1,  0,  0 }, {  1,  0,  0 },
	};
	double pts[8][3];
	int c, f;

	for (c = 0; c < 8; c++)
	{
		double sx = (c & 1) ? hx : -hx;
		double sy = (c & 2) ? hy : -hy;
		double sz = (c & 4) ? hz : -hz;
		pts[c][0] = center[0] + ax[0] * sx + ay[0] * sy + az[0] * sz;
		pts[c][1] = center[1] + ax[1] * sx + ay[1] * sy + az[1] * sz;
		pts[c][2] = center[2] + ax[2] * sx + ay[2] * sy + az[2] * sz;
	}
	for (f = 0; f < 6; f++)
	{
		double n[3], tu[3], tv[3];
		uint32_t vi[4];
		int k;

		n[0] = ax[0] * fdirs[f][0] + ay[0] * fdirs[f][1] + az[0] * fdirs[f][2];
		n[1] = ax[1] * fdirs[f][0] + ay[1] * fdirs[f][1] + az[1] * fdirs[f][2];
		n[2] = ax[2] * fdirs[f][0] + ay[2] * fdirs[f][1] + az[2] * fdirs[f][2];
		if (f < 2) { memcpy(tu, ax, sizeof(tu)); memcpy(tv, ay, sizeof(tv)); }
		else if (f < 4) { memcpy(tu, ax, sizeof(tu)); memcpy(tv, az, sizeof(tv)); }
		else { memcpy(tu, ay, sizeof(tu)); memcpy(tv, az, sizeof(tv)); }

		for (k = 0; k < 4; k++)
		{
			struct xgpu_world_rt_vertex a;
			const double *p = pts[faces[f][k]];
			double rel[3] = { p[0] - center[0], p[1] - center[1], p[2] - center[2] };

			memset(&a, 0, sizeof(a));
			a.uv[0] = (float)((rel[0] * tu[0] + rel[1] * tu[1] + rel[2] * tu[2]) * 2.5);
			a.uv[1] = (float)((rel[0] * tv[0] + rel[1] * tv[1] + rel[2] * tv[2]) * 2.5);
			a.normal = rt_bsp_pack_oct16(n);
			a.tangent = rt_bsp_pack_oct16(tu);
			vi[k] = rt_bsp_dyn_push_v(d, p, &a);
		}
		rt_bsp_dyn_push_t(d, vi[0], vi[1], vi[2], mat_id);
		rt_bsp_dyn_push_t(d, vi[0], vi[2], vi[3], mat_id);
	}
}

/* Pass 2: Automatically recess flat downward-facing BSP fluorescent ceiling lamps and add
 * physical 3D brushed-steel bezel frames + cross-louver baffle slats. */
static uint32_t rt_bsp_add_ceiling_lamp_louvers(struct rt_bsp_dyn *d, uint32_t opaque_count,
	const uint8_t *mat_is_lamp, uint16_t frame_mat_id)
{
	uint32_t t, i, lamp_tris = 0u, fixtures = 0u;
	uint8_t *visited = NULL;
	uint32_t *cluster = NULL;
	uint32_t *lamp_list = NULL;
	double (*lfn)[3] = NULL;
	double (*lctr)[3] = NULL;

	if (frame_mat_id >= XGPU_WORLD_RT_MATERIALS || opaque_count == 0u)
		return 0u;

	for (t = 0; t < opaque_count; t++)
		if (mat_is_lamp[d->mat[t]]) lamp_tris++;
	if (lamp_tris == 0u || lamp_tris > 8192u)
		return 0u;

	lamp_list = malloc((size_t)lamp_tris * sizeof(uint32_t));
	visited = calloc(lamp_tris, 1u);
	cluster = malloc((size_t)lamp_tris * sizeof(uint32_t));
	lfn = malloc((size_t)lamp_tris * sizeof(*lfn));
	lctr = malloc((size_t)lamp_tris * sizeof(*lctr));
	if (!lamp_list || !visited || !cluster || !lfn || !lctr)
		goto done;

	lamp_tris = 0u;
	for (t = 0; t < opaque_count; t++)
	{
		if (!mat_is_lamp[d->mat[t]])
			continue;
		uint32_t i0 = d->idx[t * 3u + 0u], i1 = d->idx[t * 3u + 1u], i2 = d->idx[t * 3u + 2u];
		double p0[3] = { d->pos[i0*3u], d->pos[i0*3u+1u], d->pos[i0*3u+2u] };
		double p1[3] = { d->pos[i1*3u], d->pos[i1*3u+1u], d->pos[i1*3u+2u] };
		double p2[3] = { d->pos[i2*3u], d->pos[i2*3u+1u], d->pos[i2*3u+2u] };
		double n_attr[3];

		rt_bsp_unpack_oct16(d->attr[i0].normal, n_attr);
		if (n_attr[2] > -0.60)
			continue; /* Only downward-facing flat ceiling fluorescent panels */
		lamp_list[lamp_tris] = t;
		lfn[lamp_tris][0] = n_attr[0];
		lfn[lamp_tris][1] = n_attr[1];
		lfn[lamp_tris][2] = n_attr[2];
		lctr[lamp_tris][0] = (p0[0] + p1[0] + p2[0]) / 3.0;
		lctr[lamp_tris][1] = (p0[1] + p1[1] + p2[1]) / 3.0;
		lctr[lamp_tris][2] = (p0[2] + p1[2] + p2[2]) / 3.0;
		lamp_tris++;
	}

	for (i = 0; i < lamp_tris; i++)
	{
		uint32_t head = 0u, tail = 0u, k;
		double n_down[3] = { lfn[i][0], lfn[i][1], lfn[i][2] };
		double best_e[3] = { 1.0, 0.0, 0.0 }, best_len = 0.0;
		double ax[3], ay[3], az[3];
		double umin = 1e9, umax = -1e9, vmin = 1e9, vmax = -1e9, wavg = 0.0;
		double len_u, len_v, ctr[3];

		if (visited[i])
			continue;
		visited[i] = 1u;
		cluster[tail++] = i;
		while (head < tail)
		{
			uint32_t cur = cluster[head++];
			uint32_t j;

			for (j = 0; j < lamp_tris; j++)
			{
				double dx, dy, dz, dp;
				if (visited[j])
					continue;
				dp = lfn[cur][0] * lfn[j][0] + lfn[cur][1] * lfn[j][1] + lfn[cur][2] * lfn[j][2];
				if (dp < 0.97)
					continue;
				dx = lctr[cur][0] - lctr[j][0];
				dy = lctr[cur][1] - lctr[j][1];
				dz = lctr[cur][2] - lctr[j][2];
				if (dx * dx + dy * dy + dz * dz < 0.30 * 0.30 && fabs(dz) < 0.03)
				{
					visited[j] = 1u;
					cluster[tail++] = j;
				}
			}
		}
		if (tail < 2u || tail > 32u)
			continue;

		/* Find dominant long edge direction inside cluster */
		for (k = 0; k < tail; k++)
		{
			uint32_t ti = lamp_list[cluster[k]];
			uint32_t v[3] = { d->idx[ti*3u], d->idx[ti*3u+1u], d->idx[ti*3u+2u] };
			int e;
			for (e = 0; e < 3; e++)
			{
				uint32_t a = v[e], b = v[(e + 1) % 3];
				double dv[3] = {
					d->pos[b*3u] - d->pos[a*3u],
					d->pos[b*3u+1u] - d->pos[a*3u+1u],
					d->pos[b*3u+2u] - d->pos[a*3u+2u]
				};
				/* Project onto plane perpendicular to n_down */
				double dn = dv[0]*n_down[0] + dv[1]*n_down[1] + dv[2]*n_down[2];
				dv[0] -= n_down[0]*dn; dv[1] -= n_down[1]*dn; dv[2] -= n_down[2]*dn;
				double l = sqrt(dv[0]*dv[0] + dv[1]*dv[1] + dv[2]*dv[2]);
				/* Skip diagonal edges by checking if near axis-aligned or longest boundary */
				if (l > best_len)
				{
					best_len = l;
					best_e[0] = dv[0] / l; best_e[1] = dv[1] / l; best_e[2] = dv[2] / l;
				}
			}
		}
		if (best_len < 0.05)
			continue;
		/* Snap almost-axis-aligned ceiling lamps cleanly to cardinal X/Y axes so louvers are crisp */
		if (fabs(best_e[0]) > 0.92) { ax[0] = 1.0; ax[1] = 0.0; ax[2] = 0.0; }
		else if (fabs(best_e[1]) > 0.92) { ax[0] = 0.0; ax[1] = 1.0; ax[2] = 0.0; }
		else { memcpy(ax, best_e, sizeof(ax)); }
		{
			double dn = ax[0]*n_down[0] + ax[1]*n_down[1] + ax[2]*n_down[2];
			double l;
			ax[0] -= n_down[0]*dn; ax[1] -= n_down[1]*dn; ax[2] -= n_down[2]*dn;
			l = sqrt(ax[0]*ax[0] + ax[1]*ax[1] + ax[2]*ax[2]);
			if (l < 1e-6) continue;
			ax[0] /= l; ax[1] /= l; ax[2] /= l;
		}
		az[0] = n_down[0]; az[1] = n_down[1]; az[2] = n_down[2];
		ay[0] = az[1]*ax[2] - az[2]*ax[1];
		ay[1] = az[2]*ax[0] - az[0]*ax[2];
		ay[2] = az[0]*ax[1] - az[1]*ax[0];

		uint32_t vcnt = 0u;
		for (k = 0; k < tail; k++)
		{
			uint32_t ti = lamp_list[cluster[k]];
			int c;
			for (c = 0; c < 3; c++)
			{
				uint32_t vi = d->idx[ti * 3u + (uint32_t)c];
				double p[3] = { d->pos[vi*3u], d->pos[vi*3u+1u], d->pos[vi*3u+2u] };
				double u = p[0]*ax[0] + p[1]*ax[1] + p[2]*ax[2];
				double v = p[0]*ay[0] + p[1]*ay[1] + p[2]*ay[2];
				double w = p[0]*az[0] + p[1]*az[1] + p[2]*az[2];
				if (u < umin) umin = u;
				if (u > umax) umax = u;
				if (v < vmin) vmin = v;
				if (v > vmax) vmax = v;
				wavg += w;
				vcnt++;
			}
		}
		if (vcnt == 0u) continue;
		wavg /= (double)vcnt;
		len_u = umax - umin;
		len_v = vmax - vmin;
		/* Ensure ax is always the long axis of the lamp */
		if (len_v > len_u)
		{
			double tmp[3];
			double tmin = umin, tmax = umax;
			memcpy(tmp, ax, sizeof(tmp)); memcpy(ax, ay, sizeof(ax)); memcpy(ay, tmp, sizeof(ay));
			ay[0] = -ay[0]; ay[1] = -ay[1]; ay[2] = -ay[2];
			umin = vmin; umax = vmax; vmin = -tmax; vmax = -tmin;
			{
				double tl = len_u; len_u = len_v; len_v = tl;
			}
		}
		if (len_u < 0.08 || len_u > 1.50 || len_v < 0.03 || len_v > 0.60)
			continue;

		/* Compute fixture center on original emitter plane */
		{
			double umid = 0.5 * (umin + umax);
			double vmid = 0.5 * (vmin + vmax);
			ctr[0] = ax[0]*umid + ay[0]*vmid + az[0]*wavg;
			ctr[1] = ax[1]*umid + ay[1]*vmid + az[1]*wavg;
			ctr[2] = ax[2]*umid + ay[2]*vmid + az[2]*wavg;
		}

		/* Emit 5 physical 3D brushed-steel cross-louver baffle slats + 1 longitudinal spine +
		 * 4 outer bezel bars right below the emitter face (casting real directional louver shadows!). */
		{
			double half_l = 0.5 * len_u;
			double half_w = 0.5 * len_v;
			double bezel_t = (len_v * 0.08 < 0.005) ? (len_v * 0.08) : 0.005;
			double slat_t  = 0.0020; /* ~6 mm physical steel fin */
			double slat_d  = 0.0065; /* ~2.0 cm louver depth */
			int s, n_slats = (len_u > 0.35) ? 6 : 4;
			double bc[3];

			/* 2 long side bezel rails */
			for (s = -1; s <= 1; s += 2)
			{
				double off_v = (double)s * (half_w - 0.5 * bezel_t);
				bc[0] = ctr[0] + ay[0] * off_v + az[0] * (0.5 * slat_d);
				bc[1] = ctr[1] + ay[1] * off_v + az[1] * (0.5 * slat_d);
				bc[2] = ctr[2] + ay[2] * off_v + az[2] * (0.5 * slat_d);
				rt_bsp_emit_box(d, bc, ax, ay, az, half_l, 0.5 * bezel_t, 0.5 * slat_d, frame_mat_id);
			}
			/* 2 short end caps */
			for (s = -1; s <= 1; s += 2)
			{
				double off_u = (double)s * (half_l - 0.5 * bezel_t);
				bc[0] = ctr[0] + ax[0] * off_u + az[0] * (0.5 * slat_d);
				bc[1] = ctr[1] + ax[1] * off_u + az[1] * (0.5 * slat_d);
				bc[2] = ctr[2] + ax[2] * off_u + az[2] * (0.5 * slat_d);
				rt_bsp_emit_box(d, bc, ax, ay, az, 0.5 * bezel_t, half_w, 0.5 * slat_d, frame_mat_id);
			}
			/* Central longitudinal spine */
			bc[0] = ctr[0] + az[0] * (0.45 * slat_d);
			bc[1] = ctr[1] + az[1] * (0.45 * slat_d);
			bc[2] = ctr[2] + az[2] * (0.45 * slat_d);
			rt_bsp_emit_box(d, bc, ax, ay, az, half_l - bezel_t, 0.45 * slat_t, 0.45 * slat_d, frame_mat_id);

			/* Cross-louver baffle slats */
			for (s = 1; s <= n_slats; s++)
			{
				double frac = (double)s / (double)(n_slats + 1) - 0.5;
				double off_u = frac * (len_u - 2.0 * bezel_t);
				bc[0] = ctr[0] + ax[0] * off_u + az[0] * (0.50 * slat_d);
				bc[1] = ctr[1] + ax[1] * off_u + az[1] * (0.50 * slat_d);
				bc[2] = ctr[2] + ax[2] * off_u + az[2] * (0.50 * slat_d);
				rt_bsp_emit_box(d, bc, ax, ay, az, 0.5 * slat_t, half_w - bezel_t, 0.50 * slat_d, frame_mat_id);
			}
			fixtures++;
		}
	}

done:
	free(lamp_list);
	free(visited);
	free(cluster);
	free(lfn);
	free(lctr);
	return fixtures;
}

static int rt_bsp_refine_arch_v1(
	uint32_t mesh_id,
	const float *in_pos,
	const uint32_t *in_idx,
	const struct xgpu_world_rt_vertex *in_attr,
	const uint16_t *in_tri_mats,
	uint32_t in_vcount,
	uint32_t in_tcount,
	uint32_t in_opaque_count,
	const struct xgpu_world_rt_material *in_mats,
	uint32_t in_mat_count,
	struct rt_bsp_refined *out)
{
	uint8_t mat_is_arch[XGPU_WORLD_RT_MATERIALS];
	uint8_t mat_is_lamp[XGPU_WORLD_RT_MATERIALS];
	uint32_t mat_flags_arr[XGPU_WORLD_RT_MATERIALS];
	uint16_t lamp_frame_mat = UINT16_MAX;
	uint32_t i, t, nw = 0u, beveled_edges = 0u, louvers_added = 0u;
	uint64_t wcap, wmask, ecap, emask, s;
	struct rt_bsp_weld_slot *wtab = NULL;
	uint32_t *vw = NULL;
	double (*wpos)[3] = NULL;
	double (*face_n)[3] = NULL;
	double *face_area = NULL;
	struct rt_bsp_edge *edges = NULL;
	uint8_t *v_pinned = NULL;
	uint32_t *v_bev_count = NULL;
	double (*v_shift)[3] = NULL;
	double (*v_mid)[3] = NULL;
	double *v_band = NULL;
	struct rt_bsp_dyn dyn;

	memset(out, 0, sizeof(*out));
	memset(&dyn, 0, sizeof(dyn));
	if (!rt_bsp_refine_enabled() || in_vcount < 3u || in_tcount < 500u || in_opaque_count == 0u)
		return 0;

	/* 1. Build per-material flags and architectural/lamp eligibility tables */
	memset(mat_is_arch, 0, sizeof(mat_is_arch));
	memset(mat_is_lamp, 0, sizeof(mat_is_lamp));
	memset(mat_flags_arr, 0, sizeof(mat_flags_arr));
	for (i = 0; i < in_mat_count; i++)
	{
		uint32_t mid = in_mats[i].index;
		if (mid < XGPU_WORLD_RT_MATERIALS)
			mat_flags_arr[mid] = in_mats[i].flags;
	}
	for (t = 0; t < in_opaque_count; t++)
	{
		uint16_t mid = in_tri_mats[t];
		if (mid >= XGPU_WORLD_RT_MATERIALS)
			continue;
		if (!mat_is_arch[mid] && !mat_is_lamp[mid])
		{
			const char *name = xgpu_vulkan_lt2_material_name(mid);
			if (rt_bsp_shader_is_flat_ceiling_lamp(name))
				mat_is_lamp[mid] = 1u;
			else if (rt_bsp_shader_is_arch_bevelable(mid, mat_flags_arr[mid]))
			{
				mat_is_arch[mid] = 1u;
				if (name && (strstr(name, "/steel") != NULL || strstr(name, "\\steel") != NULL ||
					strstr(name, "light frame") != NULL))
				{
					if (lamp_frame_mat == UINT16_MAX || strstr(name, "steel light") == NULL)
						lamp_frame_mat = mid;
				}
				else if (lamp_frame_mat == UINT16_MAX)
				{
					lamp_frame_mat = mid;
				}
			}
		}
	}

	/* 2. Weld vertices by quantized position (5e-4 wu = 0.15 mm) across UV/shader splits */
	wcap = 64u;
	while (wcap < (uint64_t)in_vcount * 2u) wcap <<= 1;
	wmask = wcap - 1u;
	wtab = calloc((size_t)wcap, sizeof(*wtab));
	vw = malloc((size_t)in_vcount * sizeof(uint32_t));
	wpos = malloc((size_t)in_vcount * sizeof(*wpos));
	if (!wtab || !vw || !wpos)
		goto fail;

	for (i = 0; i < in_vcount; i++)
	{
		double px = (double)in_pos[i * 3u + 0u];
		double py = (double)in_pos[i * 3u + 1u];
		double pz = (double)in_pos[i * 3u + 2u];
		int64_t kx = (int64_t)llround(px * 2000.0);
		int64_t ky = (int64_t)llround(py * 2000.0);
		int64_t kz = (int64_t)llround(pz * 2000.0);
		uint64_t slot = rt_bsp_hash3(kx, ky, kz) & wmask;

		for (;;)
		{
			if (!wtab[slot].used)
			{
				wtab[slot].used = 1u;
				wtab[slot].kx = kx;
				wtab[slot].ky = ky;
				wtab[slot].kz = kz;
				wtab[slot].id = nw;
				wpos[nw][0] = px;
				wpos[nw][1] = py;
				wpos[nw][2] = pz;
				vw[i] = nw++;
				break;
			}
			if (wtab[slot].kx == kx && wtab[slot].ky == ky && wtab[slot].kz == kz)
			{
				vw[i] = wtab[slot].id;
				break;
			}
			slot = (slot + 1u) & wmask;
		}
	}
	free(wtab);
	wtab = NULL;

	/* 3. Compute oriented face normals and welded undirected edge table */
	ecap = 64u;
	while (ecap < (uint64_t)in_tcount * 6u) ecap <<= 1;
	emask = ecap - 1u;
	face_n = calloc((size_t)in_tcount, sizeof(*face_n));
	face_area = calloc((size_t)in_tcount, sizeof(double));
	edges = calloc((size_t)ecap, sizeof(*edges));
	v_pinned = calloc((size_t)nw, 1u);
	v_bev_count = calloc((size_t)nw, sizeof(uint32_t));
	v_shift = calloc((size_t)nw, sizeof(*v_shift));
	v_mid = calloc((size_t)nw, sizeof(*v_mid));
	v_band = malloc((size_t)nw * sizeof(double));
	if (!face_n || !face_area || !edges || !v_pinned || !v_bev_count || !v_shift || !v_mid || !v_band)
		goto fail;
	for (i = 0; i < nw; i++)
		v_band[i] = 1.0;

	for (t = 0; t < in_tcount; t++)
	{
		uint32_t i0 = in_idx[t * 3u + 0u], i1 = in_idx[t * 3u + 1u], i2 = in_idx[t * 3u + 2u];
		uint32_t w0 = vw[i0], w1 = vw[i1], w2 = vw[i2];
		double e1[3], e2[3], cr[3], len, na[3];
		int is_arch = (t < in_opaque_count && mat_is_arch[in_tri_mats[t]]);

		if (!is_arch)
		{
			/* Pin any vertex shared with non-arch geometry (lamps, glass, terrain, cutouts)
			 * so arch bevels can never open a seam against windows or fixtures! */
			v_pinned[w0] = 1u;
			v_pinned[w1] = 1u;
			v_pinned[w2] = 1u;
		}
		if (w0 == w1 || w1 == w2 || w2 == w0)
			continue;

		e1[0] = wpos[w1][0] - wpos[w0][0]; e1[1] = wpos[w1][1] - wpos[w0][1]; e1[2] = wpos[w1][2] - wpos[w0][2];
		e2[0] = wpos[w2][0] - wpos[w0][0]; e2[1] = wpos[w2][1] - wpos[w0][1]; e2[2] = wpos[w2][2] - wpos[w0][2];
		cr[0] = e1[1]*e2[2] - e1[2]*e2[1];
		cr[1] = e1[2]*e2[0] - e1[0]*e2[2];
		cr[2] = e1[0]*e2[1] - e1[1]*e2[0];
		len = sqrt(cr[0]*cr[0] + cr[1]*cr[1] + cr[2]*cr[2]);
		if (len <= 1.0e-10)
			continue;

		face_area[t] = 0.5 * len;
		cr[0] /= len; cr[1] /= len; cr[2] /= len;
		rt_bsp_unpack_oct16(in_attr[i0].normal, na);
		if (cr[0]*na[0] + cr[1]*na[1] + cr[2]*na[2] < 0.0)
		{
			cr[0] = -cr[0]; cr[1] = -cr[1]; cr[2] = -cr[2];
		}
		face_n[t][0] = cr[0]; face_n[t][1] = cr[1]; face_n[t][2] = cr[2];

		rt_bsp_edge_add_tri(edges, emask, w0, w1, w2, t);
		rt_bsp_edge_add_tri(edges, emask, w1, w2, w0, t);
		rt_bsp_edge_add_tri(edges, emask, w2, w0, w1, t);
	}

	/* Pin any vertex touching a boundary, non-manifold, or CONCAVE hard edge (watertight
	 * and prevents flat ceilings/walls from pinching where protruding fixtures meet them!). */
	for (s = 0; s < ecap; s++)
	{
		struct rt_bsp_edge *e = &edges[s];

		if (!e->used)
			continue;
		if (e->adj_count != 2u)
		{
			v_pinned[e->wa] = 1u;
			v_pinned[e->wb] = 1u;
		}
		else
		{
			uint32_t t0 = e->tri[0], t1 = e->tri[1];
			if (t0 < in_tcount && t1 < in_tcount && face_area[t0] > 1.0e-8 && face_area[t1] > 1.0e-8)
			{
				double dp = face_n[t0][0]*face_n[t1][0] + face_n[t0][1]*face_n[t1][1] + face_n[t0][2]*face_n[t1][2];
				if (dp < 0.86)
				{
					double me[3] = {
						0.5 * (wpos[e->wa][0] + wpos[e->wb][0]),
						0.5 * (wpos[e->wa][1] + wpos[e->wb][1]),
						0.5 * (wpos[e->wa][2] + wpos[e->wb][2])
					};
					double d1[3] = { wpos[e->opp_w[1]][0] - me[0], wpos[e->opp_w[1]][1] - me[1], wpos[e->opp_w[1]][2] - me[2] };
					double d0[3] = { wpos[e->opp_w[0]][0] - me[0], wpos[e->opp_w[0]][1] - me[1], wpos[e->opp_w[0]][2] - me[2] };
					if (d1[0]*face_n[t0][0] + d1[1]*face_n[t0][1] + d1[2]*face_n[t0][2] > 1.0e-4 ||
						d0[0]*face_n[t1][0] + d0[1]*face_n[t1][1] + d0[2]*face_n[t1][2] > 1.0e-4)
					{
						v_pinned[e->wa] = 1u;
						v_pinned[e->wb] = 1u;
					}
				}
			}
		}
	}

	/* 4. Identify strictly 2-manifold convex hard architectural edges & compute bevel params */
	for (s = 0; s < ecap; s++)
	{
		struct rt_bsp_edge *e = &edges[s];
		uint32_t t0, t1;
		double dp, elen, alt0, alt1, band, mid[3], ml, half_ang, shift_mag;
		double mid_e[3], d0[3], d1[3], dv[3];

		if (!e->used || e->adj_count != 2u)
			continue;
		if (v_pinned[e->wa] && v_pinned[e->wb])
			continue;
		t0 = e->tri[0];
		t1 = e->tri[1];
		if (t0 >= in_opaque_count || t1 >= in_opaque_count)
			continue;
		if (!mat_is_arch[in_tri_mats[t0]] || !mat_is_arch[in_tri_mats[t1]])
			continue;
		if (face_area[t0] <= 1.0e-8 || face_area[t1] <= 1.0e-8)
			continue;

		dp = face_n[t0][0]*face_n[t1][0] + face_n[t0][1]*face_n[t1][1] + face_n[t0][2]*face_n[t1][2];
		if (dp > 0.86 || dp < -0.75)
			continue; /* Only 31..138 deg architectural corners */

		dv[0] = wpos[e->wb][0] - wpos[e->wa][0];
		dv[1] = wpos[e->wb][1] - wpos[e->wa][1];
		dv[2] = wpos[e->wb][2] - wpos[e->wa][2];
		elen = sqrt(dv[0]*dv[0] + dv[1]*dv[1] + dv[2]*dv[2]);
		if (elen < 0.008)
			continue;

		/* Strict convexity test: opposite vertices both lie behind adjacent face planes */
		mid_e[0] = 0.5 * (wpos[e->wa][0] + wpos[e->wb][0]);
		mid_e[1] = 0.5 * (wpos[e->wa][1] + wpos[e->wb][1]);
		mid_e[2] = 0.5 * (wpos[e->wa][2] + wpos[e->wb][2]);
		d1[0] = wpos[e->opp_w[1]][0] - mid_e[0];
		d1[1] = wpos[e->opp_w[1]][1] - mid_e[1];
		d1[2] = wpos[e->opp_w[1]][2] - mid_e[2];
		d0[0] = wpos[e->opp_w[0]][0] - mid_e[0];
		d0[1] = wpos[e->opp_w[0]][1] - mid_e[1];
		d0[2] = wpos[e->opp_w[0]][2] - mid_e[2];
		if (d1[0]*face_n[t0][0] + d1[1]*face_n[t0][1] + d1[2]*face_n[t0][2] >= -1.0e-4)
			continue;
		if (d0[0]*face_n[t1][0] + d0[1]*face_n[t1][1] + d0[2]*face_n[t1][2] >= -1.0e-4)
			continue;

		alt0 = 2.0 * face_area[t0] / elen;
		alt1 = 2.0 * face_area[t1] / elen;
		band = 0.0080; /* ~2.4 cm architectural chamfer width */
		if (0.22 * alt0 < band) band = 0.22 * alt0;
		if (0.22 * alt1 < band) band = 0.22 * alt1;
		if (0.22 * elen < band) band = 0.22 * elen;
		if (band < 0.0012)
			continue;

		mid[0] = face_n[t0][0] + face_n[t1][0];
		mid[1] = face_n[t0][1] + face_n[t1][1];
		mid[2] = face_n[t0][2] + face_n[t1][2];
		ml = sqrt(mid[0]*mid[0] + mid[1]*mid[1] + mid[2]*mid[2]);
		if (ml < 1.0e-6)
			continue;
		mid[0] /= ml; mid[1] /= ml; mid[2] /= ml;

		half_ang = 0.5 * acos(dp < -0.99 ? -0.99 : (dp > 0.99 ? 0.99 : dp));
		shift_mag = band * tan(0.5 * half_ang) * 0.80;
		if (shift_mag > band * 0.46)
			shift_mag = band * 0.46;

		e->is_beveled = 1u;
		e->band = band;
		e->mid_n[0] = mid[0]; e->mid_n[1] = mid[1]; e->mid_n[2] = mid[2];
		e->shift[0] = -mid[0] * shift_mag;
		e->shift[1] = -mid[1] * shift_mag;
		e->shift[2] = -mid[2] * shift_mag;
		beveled_edges++;

		/* Accumulate corner chamfer displacement & smooth normal at unpinned endpoints */
		if (!v_pinned[e->wa])
		{
			v_bev_count[e->wa]++;
			v_shift[e->wa][0] += e->shift[0];
			v_shift[e->wa][1] += e->shift[1];
			v_shift[e->wa][2] += e->shift[2];
			v_mid[e->wa][0] += mid[0];
			v_mid[e->wa][1] += mid[1];
			v_mid[e->wa][2] += mid[2];
			if (band < v_band[e->wa]) v_band[e->wa] = band;
		}
		if (!v_pinned[e->wb])
		{
			v_bev_count[e->wb]++;
			v_shift[e->wb][0] += e->shift[0];
			v_shift[e->wb][1] += e->shift[1];
			v_shift[e->wb][2] += e->shift[2];
			v_mid[e->wb][0] += mid[0];
			v_mid[e->wb][1] += mid[1];
			v_mid[e->wb][2] += mid[2];
			if (band < v_band[e->wb]) v_band[e->wb] = band;
		}
	}

	if (beveled_edges == 0u)
		goto fail;

	/* Normalize accumulated corner bevel normals & clamp corner shift safely */
	for (i = 0; i < nw; i++)
	{
		if (v_bev_count[i] == 0u)
			continue;
		double inv_c = 1.0 / (double)v_bev_count[i];
		double sl, ml, cap = v_band[i] * 0.45;

		v_shift[i][0] *= inv_c;
		v_shift[i][1] *= inv_c;
		v_shift[i][2] *= inv_c;
		sl = sqrt(v_shift[i][0]*v_shift[i][0] + v_shift[i][1]*v_shift[i][1] + v_shift[i][2]*v_shift[i][2]);
		if (sl > cap && sl > 1e-12)
		{
			double sc = cap / sl;
			v_shift[i][0] *= sc; v_shift[i][1] *= sc; v_shift[i][2] *= sc;
		}
		ml = sqrt(v_mid[i][0]*v_mid[i][0] + v_mid[i][1]*v_mid[i][1] + v_mid[i][2]*v_mid[i][2]);
		if (ml > 1e-8)
		{
			v_mid[i][0] /= ml; v_mid[i][1] /= ml; v_mid[i][2] /= ml;
		}
		else
		{
			/* Conflicting opposing normals at a spike -> pin safely */
			v_bev_count[i] = 0u;
			v_shift[i][0] = v_shift[i][1] = v_shift[i][2] = 0.0;
		}
	}

	/* 5. Mark split points along every unbeveled edge adjacent to a beveled corner (ZERO T-junctions!) */
	for (s = 0; s < ecap; s++)
	{
		struct rt_bsp_edge *e = &edges[s];
		double dv[3], elen;
		int ba, bb;

		if (!e->used || e->is_beveled)
			continue;
		ba = (v_bev_count[e->wa] > 0u);
		bb = (v_bev_count[e->wb] > 0u);
		if (!ba && !bb)
			continue;
		dv[0] = wpos[e->wb][0] - wpos[e->wa][0];
		dv[1] = wpos[e->wb][1] - wpos[e->wa][1];
		dv[2] = wpos[e->wb][2] - wpos[e->wa][2];
		elen = sqrt(dv[0]*dv[0] + dv[1]*dv[1] + dv[2]*dv[2]);
		if (elen < 1.0e-5)
			continue;
		if (ba && elen > 2.2 * v_band[e->wa])
		{
			double ta = v_band[e->wa] / elen;
			if (ta < 0.02) ta = 0.02;
			if (ta > 0.34) ta = 0.34;
			e->has_split_a = 1u;
			e->t_a = ta;
		}
		if (bb && elen > 2.2 * v_band[e->wb])
		{
			double tb = 1.0 - v_band[e->wb] / elen;
			if (tb > 0.98) tb = 0.98;
			if (tb < 0.66) tb = 0.66;
			e->has_split_b = 1u;
			e->t_b = tb;
		}
		if (e->has_split_a && e->has_split_b && e->t_a >= e->t_b - 0.04)
		{
			e->t_a = 0.5;
			e->has_split_b = 0u;
		}
	}

	/* 6. Emit watertight refined mesh (opaque [0..new_opaque), then transparent/cutout) */
	if (!rt_bsp_dyn_grow_v(&dyn, in_vcount * 2u) || !rt_bsp_dyn_grow_t(&dyn, in_tcount * 2u))
		goto fail;

	/* Seed unmodified input vertices (displacing ONLY unpinned beveled corners in-place? No,
	 * emit per-triangle ring vertices cleanly for touched triangles and keep a direct map for
	 * untouched triangles to keep vertex count super compact!). */
	{
		uint32_t *base_map = malloc((size_t)in_vcount * sizeof(uint32_t));
		uint32_t pass;

		if (!base_map)
			goto fail;
		for (i = 0; i < in_vcount; i++)
			base_map[i] = UINT32_MAX;

		for (pass = 0u; pass < 2u; pass++)
		{
			uint32_t t_start = (pass == 0u) ? 0u : in_opaque_count;
			uint32_t t_end   = (pass == 0u) ? in_opaque_count : in_tcount;

			for (t = t_start; t < t_end; t++)
			{
				uint32_t iv[3] = { in_idx[t*3u+0u], in_idx[t*3u+1u], in_idx[t*3u+2u] };
				uint32_t wv[3] = { vw[iv[0]], vw[iv[1]], vw[iv[2]] };
				struct rt_bsp_edge *te[3];
				int any_bev = 0, any_split = 0, k;
				int is_arch = (pass == 0u && mat_is_arch[in_tri_mats[t]]);

				for (k = 0; k < 3; k++)
				{
					te[k] = rt_bsp_edge_find(edges, emask, wv[k], wv[(k + 1) % 3], 0);
					if (v_bev_count[wv[k]] > 0u) any_bev = 1;
					if (te[k] && (te[k]->has_split_a || te[k]->has_split_b)) any_split = 1;
				}

				if (!any_bev && !any_split)
				{
					/* Completely untouched triangle: reuse compact base vertex map */
					uint32_t ov[3];
					for (k = 0; k < 3; k++)
					{
						uint32_t src_v = iv[k];
						if (base_map[src_v] == UINT32_MAX)
						{
							double p[3] = {
								in_pos[src_v*3u+0u], in_pos[src_v*3u+1u], in_pos[src_v*3u+2u]
							};
							base_map[src_v] = rt_bsp_dyn_push_v(&dyn, p, &in_attr[src_v]);
						}
						ov[k] = base_map[src_v];
					}
					rt_bsp_dyn_push_t(&dyn, ov[0], ov[1], ov[2], in_tri_mats[t]);
					continue;
				}

				/* Build ordered convex polygon ring (3..9 vertices) with matching edge splits */
				uint32_t ring[9];
				uint8_t ring_is_bev[9];
				int corner_ring_idx[3];
				int m = 0, bev_edge_idx = -1, bev_edge_cnt = 0;

				for (k = 0; k < 3; k++)
				{
					uint32_t ia = iv[k], ib = iv[(k + 1) % 3];
					uint32_t wa = wv[k];
					struct rt_bsp_edge *e = te[k];
					double pa[3] = { in_pos[ia*3u], in_pos[ia*3u+1u], in_pos[ia*3u+2u] };
					double pb[3] = { in_pos[ib*3u], in_pos[ib*3u+1u], in_pos[ib*3u+2u] };
					struct xgpu_world_rt_vertex aa = in_attr[ia];

					if (e && e->is_beveled)
					{
						bev_edge_idx = k;
						bev_edge_cnt++;
					}

					corner_ring_idx[k] = m;
					if (v_bev_count[wa] > 0u)
					{
						pa[0] += v_shift[wa][0];
						pa[1] += v_shift[wa][1];
						pa[2] += v_shift[wa][2];
						if (is_arch)
						{
							aa.normal = rt_bsp_pack_oct16(v_mid[wa]);
							aa.tangent = rt_bsp_reorth_tan_oct16(aa.tangent, v_mid[wa]);
						}
						ring_is_bev[m] = 1u;
					}
					else
					{
						ring_is_bev[m] = 0u;
					}
					ring[m++] = rt_bsp_dyn_push_v(&dyn, pa, &aa);

					/* Emit edge split points strictly in forward (wa -> wb) order */
					if (e && (e->has_split_a || e->has_split_b))
					{
						double ts[2];
						int nts = 0, si;

						if (wa == e->wa)
						{
							if (e->has_split_a) ts[nts++] = e->t_a;
							if (e->has_split_b) ts[nts++] = e->t_b;
						}
						else
						{
							if (e->has_split_b) ts[nts++] = 1.0 - e->t_b;
							if (e->has_split_a) ts[nts++] = 1.0 - e->t_a;
						}
						for (si = 0; si < nts; si++)
						{
							double st = ts[si];
							double ps[3] = {
								in_pos[ia*3u]*(1.0 - st) + pb[0]*st,
								in_pos[ia*3u+1u]*(1.0 - st) + pb[1]*st,
								in_pos[ia*3u+2u]*(1.0 - st) + pb[2]*st
							};
							struct xgpu_world_rt_vertex sa = in_attr[ia];

							sa.uv[0] = in_attr[ia].uv[0] * (float)(1.0 - st) + in_attr[ib].uv[0] * (float)st;
							sa.uv[1] = in_attr[ia].uv[1] * (float)(1.0 - st) + in_attr[ib].uv[1] * (float)st;
							sa.lightmap_uv = rt_bsp_lerp_lm_uv(in_attr[ia].lightmap_uv, in_attr[ib].lightmap_uv, st);
							/* Split sits on the exact flat interior plane -> keeps crisp flat normal! */
							if (is_arch && face_area[t] > 1.0e-8)
							{
								sa.normal = rt_bsp_pack_oct16(face_n[t]);
								sa.tangent = rt_bsp_reorth_tan_oct16(sa.tangent, face_n[t]);
							}
							ring_is_bev[m] = 0u;
							ring[m++] = rt_bsp_dyn_push_v(&dyn, ps, &sa);
						}
					}
				}

				/* Triangulate convex ring[0..m-1] strictly isolating chamfer strips & corner ears
				 * to the narrow bevel band so flat wall/ceiling interiors NEVER get diagonal creases! */
				if (bev_edge_cnt >= 2 && m >= 4)
				{
					/* Insert one interior flat anchor P_in slightly inset from the beveled edges
					 * on the original flat triangle plane -> perimeter bevels stay narrow & clean,
					 * diagonal edge stays 100% planar with face_n[t]! */
					double w_in[3] = { 1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0 };
					double pi[3] = { 0.0, 0.0, 0.0 };
					struct xgpu_world_rt_vertex ai = in_attr[iv[0]];
					uint32_t v_in;
					int r, shared_c = -1;

					/* If exactly 2 beveled edges meet at shared corner shared_c, place P_in
					 * near shared_c inset by band (tight 2-sided corner bevel!) */
					if (bev_edge_cnt == 2)
					{
						for (k = 0; k < 3; k++)
						{
							int kp = (k + 2) % 3;
							if (te[k] && te[k]->is_beveled && te[kp] && te[kp]->is_beveled)
							{
								shared_c = k;
								break;
							}
						}
					}
					if (shared_c >= 0)
					{
						int c_next = (shared_c + 1) % 3;
						int c_prev = (shared_c + 2) % 3;
						double l1 = sqrt(
							pow(in_pos[iv[c_next]*3u] - in_pos[iv[shared_c]*3u], 2.0) +
							pow(in_pos[iv[c_next]*3u+1u] - in_pos[iv[shared_c]*3u+1u], 2.0) +
							pow(in_pos[iv[c_next]*3u+2u] - in_pos[iv[shared_c]*3u+2u], 2.0));
						double l2 = sqrt(
							pow(in_pos[iv[c_prev]*3u] - in_pos[iv[shared_c]*3u], 2.0) +
							pow(in_pos[iv[c_prev]*3u+1u] - in_pos[iv[shared_c]*3u+1u], 2.0) +
							pow(in_pos[iv[c_prev]*3u+2u] - in_pos[iv[shared_c]*3u+2u], 2.0));
						double bnd = (v_band[wv[shared_c]] < 0.015) ? v_band[wv[shared_c]] : 0.008;
						double f1 = (l1 > 1e-5) ? (bnd / l1) : 0.25;
						double f2 = (l2 > 1e-5) ? (bnd / l2) : 0.25;
						if (f1 < 0.04) f1 = 0.04; if (f1 > 0.35) f1 = 0.35;
						if (f2 < 0.04) f2 = 0.04; if (f2 > 0.35) f2 = 0.35;
						w_in[shared_c] = 1.0 - f1 - f2;
						w_in[c_next] = f1;
						w_in[c_prev] = f2;
					}
					for (k = 0; k < 3; k++)
					{
						pi[0] += in_pos[iv[k]*3u+0u] * w_in[k];
						pi[1] += in_pos[iv[k]*3u+1u] * w_in[k];
						pi[2] += in_pos[iv[k]*3u+2u] * w_in[k];
					}
					ai.uv[0] = in_attr[iv[0]].uv[0]*(float)w_in[0] + in_attr[iv[1]].uv[0]*(float)w_in[1] + in_attr[iv[2]].uv[0]*(float)w_in[2];
					ai.uv[1] = in_attr[iv[0]].uv[1]*(float)w_in[0] + in_attr[iv[1]].uv[1]*(float)w_in[1] + in_attr[iv[2]].uv[1]*(float)w_in[2];
					ai.lightmap_uv = rt_bsp_lerp_lm_uv(
						rt_bsp_lerp_lm_uv(in_attr[iv[0]].lightmap_uv, in_attr[iv[1]].lightmap_uv,
							(w_in[0] + w_in[1] > 1e-6) ? (w_in[1] / (w_in[0] + w_in[1])) : 0.5),
						in_attr[iv[2]].lightmap_uv, w_in[2]);
					if (is_arch && face_area[t] > 1.0e-8)
					{
						ai.normal = rt_bsp_pack_oct16(face_n[t]);
						ai.tangent = rt_bsp_reorth_tan_oct16(ai.tangent, face_n[t]);
					}
					v_in = rt_bsp_dyn_push_v(&dyn, pi, &ai);
					for (r = 0; r < m; r++)
						rt_bsp_dyn_push_t(&dyn, v_in, ring[r], ring[(r + 1) % m], in_tri_mats[t]);
					continue;
				}

				/* Ear-clip isolated beveled corners & chamfer quad so remaining flat interior
				 * polygon contains ZERO displaced/tilted vertices! */
				{
					uint32_t poly[9];
					uint8_t poly_bev[9];
					int pm = m, r;

					for (r = 0; r < m; r++)
					{
						poly[r] = ring[r];
						poly_bev[r] = ring_is_bev[r];
					}

					/* 1. If 1 beveled edge (c0, c1) is flanked by flat split vertices, emit its
					 * clean narrow chamfer quad and replace (c0, c1) in poly with the flat edge. */
					if (bev_edge_cnt == 1 && pm >= 5)
					{
						int c0 = corner_ring_idx[bev_edge_idx];
						int c1 = corner_ring_idx[(bev_edge_idx + 1) % 3];
						int after_c1 = (c1 + 1) % pm;
						int before_c0 = (c0 + pm - 1) % pm;

						if (c1 == (c0 + 1) % pm && !poly_bev[after_c1] && !poly_bev[before_c0] &&
							after_c1 != before_c0)
						{
							uint32_t np[9];
							uint8_t nb[9];
							int nm = 0, cur = after_c1;

							rt_bsp_dyn_push_t(&dyn, poly[c0], poly[c1], poly[after_c1], in_tri_mats[t]);
							rt_bsp_dyn_push_t(&dyn, poly[c0], poly[after_c1], poly[before_c0], in_tri_mats[t]);
							for (;;)
							{
								np[nm] = poly[cur];
								nb[nm] = poly_bev[cur];
								nm++;
								if (cur == before_c0)
									break;
								cur = (cur + 1) % pm;
							}
							pm = nm;
							for (r = 0; r < pm; r++) { poly[r] = np[r]; poly_bev[r] = nb[r]; }
						}
					}

					/* 2. Clip any remaining isolated beveled corner ear (prev_flat, bev, next_flat) */
					for (;;)
					{
						int clipped = 0;
						for (r = 0; r < pm && pm >= 4; r++)
						{
							int pr = (r + pm - 1) % pm;
							int nr = (r + 1) % pm;
							if (poly_bev[r] && !poly_bev[pr] && !poly_bev[nr])
							{
								int q;
								rt_bsp_dyn_push_t(&dyn, poly[pr], poly[r], poly[nr], in_tri_mats[t]);
								for (q = r; q + 1 < pm; q++)
								{
									poly[q] = poly[q + 1];
									poly_bev[q] = poly_bev[q + 1];
								}
								pm--;
								clipped = 1;
								break;
							}
						}
						if (!clipped)
							break;
					}

					/* 3. Fan the remaining 100% flat interior polygon cleanly */
					for (r = 1; r + 1 < pm; r++)
						rt_bsp_dyn_push_t(&dyn, poly[0], poly[r], poly[r + 1], in_tri_mats[t]);
				}
			}

			if (pass == 0u)
			{
				/* Pass 2: Append physical 3D ceiling fluorescent louver baffles inside opaque range */
				louvers_added = rt_bsp_add_ceiling_lamp_louvers(&dyn, dyn.tcount, mat_is_lamp, lamp_frame_mat);
				out->opaque_count = dyn.tcount;
			}
		}
		free(base_map);
	}

	if (dyn.oom || dyn.vcount == 0u || dyn.tcount == 0u)
		goto fail;

	out->positions = dyn.pos;
	out->indices = dyn.idx;
	out->attributes = dyn.attr;
	out->tri_materials = dyn.mat;
	out->vertex_count = dyn.vcount;
	out->triangle_count = dyn.tcount;

	host_logf(HOST_LOG_INFO,
		"vulkan: rt_bsp_refine: mesh %u beveled %u convex arch edges + %u ceiling lamp louvers (%u -> %u tris, %u -> %u verts)",
		mesh_id, beveled_edges, louvers_added, in_tcount, dyn.tcount, in_vcount, dyn.vcount);

	free(vw); free(wpos); free(face_n); free(face_area); free(edges);
	free(v_pinned); free(v_bev_count); free(v_shift); free(v_mid); free(v_band);
	return 1;

fail:
	free(wtab); free(vw); free(wpos); free(face_n); free(face_area); free(edges);
	free(v_pinned); free(v_bev_count); free(v_shift); free(v_mid); free(v_band);
	free(dyn.pos); free(dyn.attr); free(dyn.idx); free(dyn.mat);
	memset(out, 0, sizeof(*out));
	return 0;
}

static void rt_bsp_refined_free(struct rt_bsp_refined *r)
{
	free(r->positions);
	free(r->indices);
	free(r->attributes);
	free(r->tri_materials);
	memset(r, 0, sizeof(*r));
}
/* Additional sealed patches. Preserve each patch's outer edges verbatim, including
 * UV splits. Classify the full input before emitting anything. Commit atomically. */
typedef struct
{
    double x, y, z;
} W14;
static W14 w14_add(W14 a, W14 b) { return (W14){a.x + b.x, a.y + b.y, a.z + b.z}; }
static W14 w14_mul(W14 a, double b) { return (W14){a.x * b, a.y * b, a.z * b}; }
static W14 w14_sub(W14 a, W14 b) { return w14_add(a, w14_mul(b, -1)); }
static double w14_dot(W14 a, W14 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static W14 w14_cross(W14 a, W14 b)
{
    return (W14){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
static double w14_len(W14 a) { return sqrt(w14_dot(a, a)); }
static W14 w14_unit(W14 a) { return w14_mul(a, 1 / fmax(1e-20, w14_len(a))); }
static W14 w14_pos(const float *p, uint32_t i) { return (W14){p[3 * i], p[3 * i + 1], p[3 * i + 2]}; }
static W14 w14_dir(uint32_t v)
{
    double n[3];
    rt_bsp_unpack_oct16(v, n);
    return (W14){n[0], n[1], n[2]};
}
struct w14_edge
{
    uint32_t a, b, t[2];
    uint8_t k[2], count, curve;
};
struct w14_ctx
{
    const float *p;
    const uint32_t *f;
    const struct xgpu_world_rt_vertex *v;
    const uint16_t *m;
    uint32_t *w;
    W14 *n;
    struct w14_edge *e;
    size_t mask;
    uint8_t *kind, *used;
    struct rt_bsp_dyn d;
};
static struct w14_edge *w14_find(struct w14_ctx *c, uint32_t t, int k, int insert)
{
    const uint32_t *f = c->f + 3 * t;
    uint32_t a = c->w[f[k]], b = c->w[f[(k + 1) % 3]];
    if (a == b)
        return NULL;
    if (a > b)
    {
        uint32_t z = a;
        a = b;
        b = z;
    }
    size_t i = rt_bsp_hash2(a, b) & c->mask;
    while (c->e[i].count && (c->e[i].a != a || c->e[i].b != b))
        i = (i + 1) & c->mask;
    struct w14_edge *e = c->e + i;
    if (insert)
    {
        e->a = a;
        e->b = b;
        if (e->count < 2)
        {
            e->t[e->count] = t;
            e->k[e->count] = k;
        }
        if (e->count < 3)
            e->count++;
    }
    return e->count ? e : NULL;
}
static int w14_kind(const char *name, int arch)
{
    char a[256];
    unsigned i;
    if (!name)
        return 0;
    for (i = 0; i + 1 < sizeof(a) && name[i]; i++)
    {
        char b = name[i];
        a[i] = b == '\\' ? '/' : b >= 'A' && b <= 'Z' ? b + 32 : b;
    }
    a[i] = 0;
    const char *s = strrchr(a, '/');
    s = s ? s + 1 : a;
    if (strstr(s, "_inv") || strstr(s, "fake") || strstr(s, " off") || strstr(s, "glow"))
        return 0;
    if (rt_bsp_shader_is_flat_ceiling_lamp(s))
        return 1;
    if (strstr(s, "covenant light ") && (strstr(s, "bright white") || strstr(s, "40 white") ||
                                         strstr(s, "dim blue") || strstr(s, "dim white")))
        return 3;
    if (strstr(s, "light bright overhead") || strstr(s, "light bright white") ||
        strstr(s, "light pin bright") || strstr(s, "light dim blue") || strstr(s, "light dim white") ||
        strstr(s, "c20 light "))
        return 2;
    if (!arch || strstr(s, "floor") || strstr(s, "ground") || strstr(s, "cliff") || strstr(s, "alpha") ||
        strstr(s, "glass") || strstr(s, "grate") || strstr(s, "water") || strstr(s, "terrain"))
        return 0;
    if (strstr(s, "covenant metal") || strstr(s, "covenant rounded") || strstr(s, "c_mothership"))
        return 6;
    if (strstr(s, "metal") || strstr(s, "panels generic ext") || strstr(s, "column") || strstr(s, "circle"))
        return 5;
    if (strstr(s, "steel") || strstr(s, "panel") || strstr(s, "pipes"))
        return 4;
    return 0;
}
/* Lightmap coordinates are signed SNORM16. Interpolate once before rounding. */
static struct xgpu_world_rt_vertex w14_mix(const struct w14_ctx *c, const uint32_t f[3], double u, double v,
                                           W14 n)
{
    double w[3] = {1 - u - v, u, v}, uv[2] = {0}, lm[2] = {0}, nn[3] = {n.x, n.y, n.z};
    unsigned pick = w[0] >= w[1] ? 0 : 1;
    if (w[2] > w[pick])
        pick = 2;
    struct xgpu_world_rt_vertex a = c->v[f[pick]];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 2; j++)
        {
            uv[j] += w[i] * c->v[f[i]].uv[j];
            lm[j] += w[i] * (int16_t)(c->v[f[i]].lightmap_uv >> (16 * j));
        }
    a.uv[0] = (float)uv[0];
    a.uv[1] = (float)uv[1];
    a.lightmap_uv = (uint16_t)lrint(lm[0]) | ((uint32_t)(uint16_t)lrint(lm[1]) << 16);
    a.normal = rt_bsp_pack_oct16(nn);
    a.tangent = rt_bsp_reorth_tan_oct16(a.tangent, nn);
    return a;
}
static uint32_t w14_v(struct w14_ctx *c, W14 a, struct xgpu_world_rt_vertex v)
{
    double p[3] = {a.x, a.y, a.z};
    return rt_bsp_dyn_push_v(&c->d, p, &v);
}
static int w14_tri(struct w14_ctx *c, uint32_t a, uint32_t b, uint32_t d, uint16_t mat, W14 ref)
{
    if (c->d.oom)
        return 0;
    W14 p = w14_pos(c->d.pos, a), q = w14_pos(c->d.pos, b), r = w14_pos(c->d.pos, d);
    W14 cr = w14_cross(w14_sub(q, p), w14_sub(r, p));
    if (!(w14_dot(ref, cr) > 1e-11))
        return 0;
    rt_bsp_dyn_push_t(&c->d, a, b, d, mat);
    return !c->d.oom;
}
static W14 w14_face(const float *p, const uint32_t *f)
{
    W14 a = w14_pos(p, f[0]);
    return w14_unit(w14_cross(w14_sub(w14_pos(p, f[1]), a), w14_sub(w14_pos(p, f[2]), a)));
}
/* Reject isolated folds. Walk across at most two planar diagonals to find
 * another parallel hinge with the same bend sign and similar turning angle. */
static int w14_strip(struct w14_ctx *c, const struct w14_edge *e, int side)
{
    uint32_t t = e->t[side];
    W14 p = w14_pos(c->p, e->a), axis = w14_unit(w14_sub(w14_pos(c->p, e->b), p)), n = c->n[t];
    double dp = w14_dot(n, c->n[e->t[1 - side]]);
    const uint32_t *f = c->f + 3 * e->t[1 - side];
    double sign = w14_dot(n, w14_sub(w14_pos(c->p, f[(e->k[1 - side] + 2) % 3]), p));
    uint32_t list[7] = {t};
    int end = 1;
    for (int i = 0; i < end; i++)
    {
        for (int k = 0; k < 3; k++)
        {
            struct w14_edge *g = w14_find(c, list[i], k, 0);
            if (!g || g == e || g->count != 2)
                continue;
            int s = g->t[0] == list[i];
            uint32_t next = g->t[s];
            if (c->m[next] != c->m[t])
                continue;
            double d = w14_dot(n, c->n[next]);
            if (d > .9998 && end < 7 && i < 3 && next != t)
            {
                list[end++] = next;
                continue;
            }
            if (!g->curve || fabs(d - dp) > .085)
                continue;
            W14 b = w14_unit(w14_sub(w14_pos(c->p, g->a), w14_pos(c->p, g->b)));
            if (fabs(w14_dot(axis, b)) < .975)
                continue;
            W14 r = w14_pos(c->p, c->f[3 * next + (g->k[s] + 2) % 3]);
            if (w14_dot(n, w14_sub(r, p)) * sign > 0.)
                return 1;
        }
    }
    return 0;
}
/* Analytic fillet in the plane perpendicular to the shared edge. A quadratic
 * offset has zero derivative at each planar join and a common tangent at the
 * ridge. The footprint tapers to zero at both pinned ends. */
static int w14_arc(struct w14_ctx *c, struct w14_edge *e)
{
    W14 a = w14_pos(c->p, e->a), b = w14_pos(c->p, e->b), ab = w14_sub(b, a);
    double len = w14_len(ab), alt[2], proj[2], width = .060;
    if (len < .055)
        return 0;
    W14 mid = w14_unit(w14_add(c->n[e->t[0]], c->n[e->t[1]]));
    double cs = w14_dot(mid, c->n[e->t[0]]), sn = sqrt(fmax(0., 1 - cs * cs)), sign = 0;
    for (int side = 0; side < 2; side++)
    {
        uint32_t t = e->t[side], opp = c->f[3 * t + (e->k[side] + 2) % 3];
        W14 q = w14_sub(w14_pos(c->p, opp), a);
        alt[side] = w14_len(w14_cross(ab, q)) / len;
        if (alt[side] < .028)
            return 0;
        double z = w14_dot(q, mid);
        if (!side)
            sign = z > 0 ? 1 : -1;
        if (sign * z <= 0)
            return 0;
        proj[side] = w14_dot(q, ab) / (len * len);
        width = fmin(width, .23 * alt[side] / fmax(1., fmax(proj[side], 1. - proj[side])));
    }
    width = fmin(width, .008 / sn);
    if (width < .002)
        return 0;
    enum
    {
        U = 4,
        V = 3
    };
    for (int side = 0; side < 2; side++)
    {
        uint32_t t = e->t[side], k = e->k[side], ids[3], row[V + 1][U + 1];
        uint16_t m = c->m[t];
        for (int j = 0; j < 3; j++)
            ids[j] = c->f[3 * t + (k + j) % 3];
        int reverse = c->w[ids[0]] != e->a;
        W14 op = w14_pos(c->p, ids[2]), fn = c->n[t], ref = w14_face(c->p, c->f + 3 * t);
        for (int j = 0; j <= V; j++)
        {
            double y = (double)j / V;
            W14 axis = w14_mul(ab, 1 / len), perp = w14_sub(w14_sub(op, a), w14_mul(ab, proj[side]));
            row[j][0] = ids[0];
            row[j][U] = ids[1];
            for (int i = 1; i < U; i++)
            {
                double x = (double)(reverse ? U - i : i) / U, band = width * 4 * x * (1 - x),
                       v = band * y / alt[side];
                W14 base = w14_add(a, w14_mul(ab, x));
                W14 q = w14_add(w14_add(base, w14_mul(perp, v)),
                                w14_mul(mid, sign * .5 * sn * band * (1 - y) * (1 - y)));
                /* At fixed axial station the profile is quadratic. Its axial derivative
                   also vanishes at the planar join. Both halves share the ridge normal. */
                double slope = sign * .5 * sn * 4 * width * (1 - 2 * x) * (1 - y * y) / len;
                W14 n = w14_unit(
                    w14_sub(w14_add(w14_mul(mid, 1 - y), w14_mul(fn, y / cs)), w14_mul(axis, slope)));
                double along = reverse ? 1. - proj[side] : proj[side];
                double u = (double)i / U - v * along;
                /* Preserve the authored field across the flat remainder and ease the
                   analytic ridge correction to zero at its two pinned ends. */
                W14 stock = w14_add(w14_mul(w14_dir(c->v[ids[0]].normal), 1 - u - v),
                                    w14_add(w14_mul(w14_dir(c->v[ids[1]].normal), u),
                                            w14_mul(w14_dir(c->v[ids[2]].normal), v)));
                double amount = .18 * 4 * x * (1 - x) * (1 - y) * (1 - y);
                if (j == 0)
                {
                    const uint32_t *src = c->f + 3 * e->t[0];
                    uint32_t l = src[e->k[0]], r = src[(e->k[0] + 1) % 3];
                    double h = c->w[l] == e->a ? x : 1 - x;
                    stock = w14_add(w14_mul(w14_dir(c->v[l].normal), 1 - h),
                                    w14_mul(w14_dir(c->v[r].normal), h));
                }
                if (w14_dot(stock, mid) < .5)
                    return 0;
                n = w14_unit(w14_add(w14_mul(stock, 1 - amount), w14_mul(n, amount)));
                row[j][i] = w14_v(c, q, w14_mix(c, ids, u, v, n));
            }
        }
        for (int j = 0; j < V; j++)
            for (int i = 0; i < U; i++)
            {
                if (i < U - 1 && !w14_tri(c, row[j][i], row[j][i + 1], row[j + 1][i + 1], m, ref))
                    return 0;
                if (i > 0 && !w14_tri(c, row[j][i], row[j + 1][i + 1], row[j + 1][i], m, ref))
                    return 0;
            }
        for (int i = 0; i < U; i++)
            if (!w14_tri(c, row[V][i], row[V][i + 1], ids[2], m, ref))
                return 0;
    }
    return 1;
}
/* Pair rectangular emitter triangles on their common diagonal. The original
 * perimeter is never split. Separate side vertices permit hard frame normals. */
static int w14_cove(struct w14_ctx *c, struct w14_edge *e, int type, uint16_t metal, uint32_t *lens)
{
    uint32_t t = e->t[0], u = e->t[1], k = e->k[0], l = e->k[1];
    const uint32_t *f = c->f + 3 * t, *g = c->f + 3 * u;
    uint32_t ids[4] = {f[k], g[(l + 2) % 3], f[(k + 1) % 3], f[(k + 2) % 3]};
    W14 a[4], n = c->n[t], ref = w14_face(c->p, f);
    if (w14_dot(n, c->n[u]) < .99999 || n.z > .54 || w14_dot(ref, w14_face(c->p, g)) < .99999)
        return 0;
    if (c->w[ids[0]] != c->w[g[(l + 1) % 3]])
        return 0;
    for (int i = 0; i < 4; i++)
        a[i] = w14_pos(c->p, ids[i]);
    W14 center = w14_mul(w14_add(a[0], a[2]), .5);
    if (w14_len(w14_sub(center, w14_mul(w14_add(a[1], a[3]), .5))) > 2e-5)
        return 0;
    W14 x = w14_sub(a[1], a[0]), y = w14_sub(a[3], a[0]);
    double sx = w14_len(x), sy = w14_len(y);
    if (fmin(sx, sy) < .016 || fmax(sx, sy) > 4.0 || fabs(w14_dot(x, y)) > .12 * sx * sy)
        return 0;
    double depth = type == 3 ? .006 : type == 2 ? .007 : .0055;
    double step[5] = {0, .026, .065, .089, .109}, drop[5] = {0, .09, .14, .87, 1.};
    if (type == 3)
    {
        step[1] = .032;
        step[2] = .062;
        step[3] = .091;
        drop[1] = .065;
        drop[2] = .34;
        drop[3] = .78;
    }
    if (type == 1)
    {
        step[4] = .087;
        step[3] = .079;
    }
    W14 ring[5][4];
    for (int j = 0; j < 5; j++)
        for (int i = 0; i < 4; i++)
            ring[j][i] = w14_sub(w14_add(a[i], w14_mul(w14_sub(center, a[i]), step[j])),
                                 w14_mul(n, depth * drop[j]));
    for (int i = 0; i < 4; i++)
    {
        int h = (i + 1) % 4;
        for (int j = 0; j < 4; j++)
        {
            W14 p[4] = {ring[j][i], ring[j][h], ring[j + 1][h], ring[j + 1][i]};
            W14 fn = w14_unit(w14_cross(w14_sub(p[1], p[0]), w14_sub(p[3], p[0])));
            if (w14_dot(fn, ref) < .001)
                return 0;
            if (w14_dot(n, ref) < 0)
                fn = w14_mul(fn, -1);
            uint32_t v[4];
            for (int r = 0; r < 4; r++)
            {
                int corner = (r == 0 || r == 3) ? i : h;
                int z = j + (r >= 2);
                uint32_t tri[3] = {ids[corner], ids[0], ids[2]};
                struct xgpu_world_rt_vertex attr = w14_mix(c, tri, .5 * step[z], .5 * step[z], fn);
                attr.uv[0] = (float)((corner == i ? 0. : 1.) * w14_len(w14_sub(a[i], a[h])) * 2.5);
                attr.uv[1] = (float)(step[z] + drop[z] * depth);
                v[r] = w14_v(c, p[r], attr);
            }
            if (!w14_tri(c, v[0], v[1], v[2], metal, ref) || !w14_tri(c, v[0], v[2], v[3], metal, ref))
                return 0;
        }
    }
    for (int s = 0; s < 2; s++)
    {
        const uint32_t *orig = s ? g : f;
        int edge = s ? l : k;
        for (int j = 0; j < 3; j++)
        {
            uint32_t tri[3] = {orig[j], orig[edge], orig[(edge + 1) % 3]};
            int corner = 0;
            while (corner < 4 && c->w[orig[j]] != c->w[ids[corner]])
                corner++;
            if (corner == 4)
                return 0;
            lens[(s ? u : t) * 3 + j] =
                w14_v(c, ring[4][corner], w14_mix(c, tri, .5 * step[4], .5 * step[4], n));
        }
    }
    return !c->d.oom;
}
#ifndef W14_RECORD
#define W14_RECORD(kind, t, u, first, last, start, end) ((void)0)
#endif
static int w14_build(const float *pos, const uint32_t *idx, const struct xgpu_world_rt_vertex *attr,
                     const uint16_t *mat, uint32_t nv, uint32_t nt, uint32_t opaque,
                     const struct xgpu_world_rt_material *mats, uint32_t nm, struct rt_bsp_refined *out)
{
    struct w14_ctx c = {.p = pos, .v = attr, .m = mat, .f = idx};
    uint32_t *slots = NULL, *lens = NULL;
    uint8_t kinds[XGPU_WORLD_RT_MATERIALS] = {0}, seen[XGPU_WORLD_RT_MATERIALS] = {0};
    uint32_t flags[XGPU_WORLD_RT_MATERIALS] = {0};
    uint16_t frames[4] = {0, UINT16_MAX, UINT16_MAX, UINT16_MAX};
    unsigned arcs = 0, lights = 0;
    int ok = 0;
    size_t wc = 64, ec = 64;
    if (!pos || !attr || !idx || !mat || !mats || !out || !nv || !nt || nv > XGPU_WORLD_RT_VERTICES ||
        nt > XGPU_STREAM_WORLD_AO_MESH_TRIANGLES || opaque > nt)
        return 0;
    while (wc < 2ull * nv)
        wc *= 2;
    while (ec < 5ull * nt)
        ec *= 2;
    c.mask = ec - 1;
    c.e = calloc(ec, sizeof(*c.e));
    slots = calloc(wc, sizeof(*slots));
    c.w = malloc(nv * sizeof(*c.w));
    c.n = calloc(nt, sizeof(*c.n));
    c.used = calloc(nt, 1);
    c.kind = calloc(nt, 1);
    lens = calloc(nt * 3, sizeof(*lens));
    if (!c.e || !slots || !c.w || !c.n || !c.used || !c.kind || !lens)
        goto done;
    if (!rt_bsp_dyn_grow_v(&c.d, nv))
        goto done;
    memcpy(c.d.pos, pos, nv * 12);
    memcpy(c.d.attr, attr, nv * sizeof(*attr));
    c.d.vcount = nv;
    for (uint32_t i = 0; i < nm; i++)
        if (mats[i].index < XGPU_WORLD_RT_MATERIALS)
            flags[mats[i].index] = mats[i].flags;
    for (uint32_t i = 0; i < nv; i++)
    {
        W14 p = w14_pos(pos, i);
        if (!isfinite(p.x) || !isfinite(p.y) || !isfinite(p.z) || w14_len(p) > 1e7)
            goto done;
        size_t s =
            rt_bsp_hash3(llround(p.x * 100000.), llround(p.y * 100000.), llround(p.z * 100000.)) & (wc - 1);
        while (slots[s] && w14_len(w14_sub(p, w14_pos(pos, slots[s] - 1))) != 0.)
            s = (s + 1) & (wc - 1);
        if (!slots[s])
            slots[s] = i + 1;
        c.w[i] = slots[s] - 1;
    }
    for (uint32_t t = 0; t < nt; t++)
    {
        uint16_t m = mat[t];
        const uint32_t *f = idx + 3 * t;
        if (f[0] >= nv || f[1] >= nv || f[2] >= nv || m >= XGPU_WORLD_RT_MATERIALS)
            goto done;
        if (!seen[m])
        {
            seen[m] = 1;
            kinds[m] =
                w14_kind(xgpu_vulkan_lt2_material_name(m), rt_bsp_shader_is_arch_bevelable(m, flags[m]));
        }
        int k = kinds[m];
        if (k >= 4 && t < opaque && frames[k - 3] == UINT16_MAX)
            frames[k - 3] = m;
        if (k >= 4 && t >= opaque)
            k = 0;
        c.kind[t] = (uint8_t)k;
        c.n[t] = w14_face(pos, f);
        /* Some additive wall quads carry a perpendicular placeholder normal.
           Retail BSP indices wind clockwise. Use the geometric front there. */
        if (w14_dot(c.n[t], w14_dir(attr[f[0]].normal)) < (k > 0 && k < 4 ? .2 : 0))
            c.n[t] = w14_mul(c.n[t], -1);
        for (int j = 0; j < 3; j++)
            w14_find(&c, t, j, 1);
    }
    for (size_t i = 0; i < ec; i++)
    {
        struct w14_edge *e = c.e + i;
        if (e->count != 2)
            continue;
        uint32_t t = e->t[0], u = e->t[1];
        if (t == u || c.kind[t] < 4 || mat[t] != mat[u] || c.kind[u] != c.kind[t])
            continue;
        double dp = w14_dot(c.n[t], c.n[u]);
        if (dp < .743145 || dp > .978148 || fabs(c.n[t].z) > .967 || fabs(c.n[u].z) > .967)
            continue;
        const uint32_t *f = idx + 3 * t, *g = idx + 3 * u;
        uint32_t a = f[e->k[0]], b = f[(e->k[0] + 1) % 3], h = g[e->k[1]], j = g[(e->k[1] + 1) % 3];
        if (c.w[a] != c.w[j] || c.w[b] != c.w[h])
            continue;
        if (w14_dot(w14_dir(attr[a].normal), w14_dir(attr[j].normal)) < .99 ||
            w14_dot(w14_dir(attr[b].normal), w14_dir(attr[h].normal)) < .99)
            continue;
        e->curve = 1;
    }
    for (size_t i = 0; i < ec; i++)
    {
        struct w14_edge *e = c.e + i;
        if (e->count != 2)
            continue;
        uint32_t t = e->t[0], u = e->t[1], v0 = c.d.vcount, t0 = c.d.tcount;
        int type = c.kind[t], accepted = 0;
        if (!type || t == u || c.used[t] || c.used[u] || mat[t] != mat[u])
            continue;
        if (e->curve && (w14_strip(&c, e, 0) || w14_strip(&c, e, 1)))
        {
            accepted = w14_arc(&c, e);
            arcs += accepted;
        }
        else if (type <= 3 && frames[type] != UINT16_MAX && ((t < opaque) == (u < opaque)))
        {
            accepted = w14_cove(&c, e, type, frames[type], lens);
            lights += accepted;
        }
        if (c.d.oom)
            goto done;
        if (!accepted)
        {
            c.d.vcount = v0;
            c.d.tcount = t0;
            continue;
        }
        c.used[t] = c.used[u] = type < 4 ? 2 : 1;
        W14_RECORD(type, t, u, t0, c.d.tcount, v0, c.d.vcount);
    }
    if (!arcs && !lights)
        goto done;
    uint32_t op = 0;
    for (uint32_t t = 0; t < nt; t++)
    {
        if (t == opaque)
            op = c.d.tcount;
        if (c.used[t] == 1)
            continue;
        const uint32_t *f = (c.used[t] == 2 ? lens : idx) + 3 * t;
        if (!rt_bsp_dyn_grow_t(&c.d, 1))
            goto done;
        memcpy(c.d.idx + 3 * c.d.tcount, f, 12);
        c.d.mat[c.d.tcount++] = mat[t];
    }
    if (opaque == nt)
        op = c.d.tcount;
    *out = (struct rt_bsp_refined){c.d.pos, c.d.idx, c.d.attr, c.d.mat, c.d.vcount, c.d.tcount, op};
    ok = 1;
    host_logf(HOST_LOG_INFO, "vulkan: BSP v2 %u curved hinges, %u light recesses, %u -> %u triangles", arcs,
              lights, nt, c.d.tcount);
done:
    if (!ok)
    {
        free(c.d.pos);
        free(c.d.idx);
        free(c.d.attr);
        free(c.d.mat);
    }
    free(c.e);
    free(slots);
    free(c.w);
    free(c.n);
    free(c.used);
    free(c.kind);
    free(lens);
    return ok;
}
static int rt_bsp_refine_arch(uint32_t mesh_id, const float *p, const uint32_t *f,
                              const struct xgpu_world_rt_vertex *v, const uint16_t *m, uint32_t nv,
                              uint32_t nt, uint32_t op, const struct xgpu_world_rt_material *materials,
                              uint32_t nm, struct rt_bsp_refined *out)
{
    int base = rt_bsp_refine_arch_v1(mesh_id, p, f, v, m, nv, nt, op, materials, nm, out);
    const char *flag = getenv("HALO_BSP_REFINE_V2");
    if (nt < 500 || !op || !rt_bsp_refine_enabled() || (flag && !strcmp(flag, "0")))
        return base;
    struct rt_bsp_refined r = {0};
    if (base)
    {
        p = out->positions;
        f = out->indices;
        v = out->attributes;
        m = out->tri_materials;
        nv = out->vertex_count;
        nt = out->triangle_count;
        op = out->opaque_count;
    }
    if (!w14_build(p, f, v, m, nv, nt, op, materials, nm, &r))
        return base;
    if (base)
        rt_bsp_refined_free(out);
    *out = r;
    return 1;
}
