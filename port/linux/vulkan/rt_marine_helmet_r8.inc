/* Marine R8 stamped helmet refinement (Astra Marine R8 study).
 * Included after rtm_subpart_pn_refine in rt_mesh_refine.c.
 * Input is retail bind-space characters/marine_armored/shaders/marine_helmet
 * (122-triangle source, Near=3,240 tris / Mid=1,138 tris, Crowd untouched).
 * All profile coordinates below are in thousandths of a Halo world unit (WU). */

struct r8_ring
{
	double p[3], radius;
};

static int rtm_is_exact_marine_helmet_shader(const char *sname)
{
	static const char target[] = "characters/marine_armored/shaders/marine_helmet";
	size_t i = 0u;

	if (!sname)
		return 0;
	while (sname[i] && target[i])
	{
		unsigned char a = (unsigned char)sname[i];
		unsigned char b = (unsigned char)target[i];
		if (a == '\\')
			a = '/';
		if (a >= 'A' && a <= 'Z')
			a = (unsigned char)(a - 'A' + 'a');
		if (a != b)
			return 0;
		i++;
	}
	return sname[i] == '\0' && target[i] == '\0';
}

static void r8_face(struct rtm_subpart_d *s, unsigned a, unsigned b, unsigned c, int reverse)
{
	uint32_t *p = s->tris + 3u * s->tcount++;
	p[0] = a;
	p[1] = reverse ? c : b;
	p[2] = reverse ? b : c;
}

/* Sweep a solid rolled profile, with parallel transport through bends.
 * All detail samples stay within a small opaque area of the same atlas. */
static int r8_sweep(struct rtm_subpart_d *s, const struct r8_ring *path, int count, int sides, double aspect,
	double u, double v, int head, int reverse)
{
	uint32_t base = s->vcount;
	double axis[3] = { 0.0, 0.0, 1.0 };

	if (!rtm_subpart_reserve(s, base + (uint32_t)(count * sides + 2),
		s->tcount + (uint32_t)(2 * count * sides)))
		return 0;
	for (int i = 0; i < count; i++)
	{
		double z[3], y[3];
		v3_sub(path[i + (i + 1 < count)].p, path[i - (i > 0)].p, z);
		if (v3_unit(z) < 1e-8)
			return 0;
		if (i == 0 && fabs(z[2]) > .80)
		{
			axis[0] = 1.0;
			axis[2] = 0.0;
		}
		v3_cross(z, axis, y);
		if (v3_unit(y) < 1e-8)
			return 0;
		v3_cross(y, z, axis);
		for (int j = 0; j < sides; j++)
		{
			double t = 2.0 * RT_REFINE_PI * (double)j / (double)sides;
			double co = cos(t), si = sin(t);
			struct rt_refine_vert_d *a = &s->verts[s->vcount++];
			memset(a, 0, sizeof(*a));
			a->n0 = (int16_t)head;
			a->n1 = -1;
			a->w0 = 1.0;
			for (int k = 0; k < 3; k++)
			{
				a->p[k] = .001 * (path[i].p[k] + path[i].radius * (co * aspect * axis[k] + si * y[k]));
				a->n[k] = co / aspect * axis[k] + si * y[k];
				a->t[k] = z[k];
			}
			v3_unit(a->n);
			a->uv[0] = u + .016 * (double)i / (double)(count - 1);
			a->uv[1] = v + .011 * si;
			v3_cross(a->n, a->t, a->b);
			rtm_vert_reorth_tbn(a, a->n);
			if (i > 0)
			{
				unsigned c = base + (unsigned)(sides * i + j);
				unsigned d = base + (unsigned)(sides * i + (j + 1) % sides);
				r8_face(s, c - (unsigned)sides, d - (unsigned)sides, c, reverse);
				r8_face(s, c, d - (unsigned)sides, d, reverse);
			}
		}
	}
	for (int i = 0; i < 2; i++)
	{
		int l = i * (count - 1);
		uint32_t start = base + (uint32_t)(l * sides);
		uint32_t center = s->vcount++;
		struct rt_refine_vert_d *a = &s->verts[center];
		*a = s->verts[start];
		for (int k = 0; k < 3; k++)
			a->p[k] = .001 * path[l].p[k];
		v3_sub(path[l].p, path[i ? l - 1 : 1].p, a->n);
		v3_unit(a->n);
		memcpy(a->t, a->b, sizeof(a->t));
		v3_cross(a->n, a->t, a->b);
		rtm_vert_reorth_tbn(a, a->n);
		for (int j = 0; j < sides; j++)
			r8_face(s, center, start + (unsigned)j, start + (unsigned)((j + 1) % sides), reverse ^ (!i));
	}
	return 1;
}

static int r8_build(struct rtm_subpart_d *s, int tier, unsigned max_tris)
{
	static const struct r8_ring brow[] = {
		{{27, -35, 605.4}, 1.4},  {{44, -25, 605.7}, 1.75}, {{59.8, -15, 606.2}, 1.9},
		{{61, -12, 606.3}, 1.9},  {{61.3, 0, 606.3}, 1.9},  {{61, 12, 606.3}, 1.9},
		{{59.8, 15, 606.2}, 1.9}, {{44, 25, 605.7}, 1.75},  {{27, 34.6, 605.4}, 1.4}};
	static const struct r8_ring skirt[] = {
		{{10, -34.7, 571.3}, 1.6},    {{-14, -38.2, 571.85}, 1.8}, {{-41, -25.2, 575.4}, 1.8},
		{{-43.3, -22.8, 575.6}, 1.8}, {{-49.3, 0, 575.6}, 1.8},    {{-43.3, 22.8, 575.6}, 1.8},
		{{-41, 25.2, 575.4}, 1.8},    {{-14, 38.7, 571.85}, 1.8},  {{10, 34.7, 571.3}, 1.6}};
	static const struct r8_ring boom[] = {
		{{5, -36, 579}, 2.2},  {{10, -38, 575}, 1.65}, {{19, -36, 571}, 1.15}, {{31, -30, 567}, 1.15},
		{{40, -21, 564}, 1.2}, {{43, -13, 563}, 1.35}, {{44, -9, 563}, 1.65}};
	static const struct r8_ring mic[] = {
		{{43, -13, 563}, 1.7},   {{43.6, -11.5, 563}, 2.75},
		{{44, -10, 563}, 2.9},   {{44, -5, 563}, 2.95},
		{{44, -3.5, 563}, 2.5},  {{44, -3, 563}, 1.8}};
	static const struct r8_ring strap[] = {
		{{8, -34, 574}, 1.6},  {{12, -32, 564}, 1.55}, {{20, -28, 553}, 1.45}, {{26, -19, 545}, 1.45},
		{{29, -10, 542}, 1.6}, {{30, 0, 541}, 1.65},   {{29, 10, 542}, 1.6},   {{26, 19, 545}, 1.45},
		{{20, 28, 553}, 1.45}, {{12, 32, 564}, 1.55},  {{8, 34, 574}, 1.6}};
	static const struct r8_ring optic[] = {
		{{16, -36, 598}, 1.6},   {{27, -33, 600}, 1.45},
		{{36, -27, 602}, 1.4},   {{39, -22, 603.8}, 1.4},
		{{40, -18, 604.2}, 1.4}, {{40, -7, 604.2}, 1.2}};
	static const struct r8_ring bezel[] = {
		{{40, -20, 604}, 1.3},
		{{39.9, -20, 601}, 1.0},
		{{38, -19.4, 589}, 1.0},
		{{37.6, -18, 587.6}, 1.0},
		{{37.6, -7, 587.6}, .9}};

	if (tier < 0 || tier > 1 ||
		(s->tcount != 122u && !(tier == 1 && s->tcount == 106u)) ||
		s->vcount < 100u)
		return 0;
	unsigned keep = 0u;
	int head = -1;
	double sign = 0.0;
	int anchors = 0;
	for (unsigned i = 0u; i < s->vcount; i++)
	{
		struct rt_refine_vert_d *a = s->verts + i;
		if (a->p[2] > .641 && a->p[2] < .649 && fabs(a->p[0]) < .008 && fabs(a->p[1]) < .003 && a->w0 > .999)
		{
			head = a->n0;
			anchors |= 1;
		}
		if (fabs(a->p[0] - .0611) < .001 && fabs(a->p[2] - .6063) < .001)
			anchors |= a->p[1] > 0.0 ? 2 : 4;
	}
	if (anchors != 7 || head < 0 || head >= (int)s->max_nodes)
		return 0;
	for (unsigned i = 0u; i < s->tcount; i++)
	{
		uint32_t *tr = s->tris + 3u * i;
		int boom_card = 1;
		for (int j = 0; j < 3; j++)
		{
			const struct rt_refine_vert_d *a = s->verts + tr[j];
			if (a->uv[1] < .86 || a->p[2] < .559 || a->p[2] > .58 || a->p[0] < .003)
				boom_card = 0;
		}
		if (boom_card)
			continue;
		double g[3];
		v3_tri_area(s->verts[tr[0]].p, s->verts[tr[1]].p, s->verts[tr[2]].p, g);
		sign += v3_dot(g, s->verts[tr[0]].n);
		if (keep != i)
			memcpy(s->tris + keep * 3u, tr, 3u * sizeof(*tr));
		keep++;
	}
	if (keep != s->tcount - 4u)
		return 0;
	s->tcount = keep;
	int reverse = sign < 0.0;
	int near_lod = tier == 0;
	for (int pass = 0; pass < (near_lod ? 2 : 1); pass++)
	{
		unsigned expected = s->tcount * 4u;
		if (!rtm_subpart_pn_refine_ex(s, 2, max_tris, .8191520442889918) || s->tcount != expected)
			return 0;
	}
	/* Round only the stamped upper shell. Leave the stepped flange, opening
	 * and the skinned lower section on the stock envelope. */
	for (unsigned i = 0u; i < s->vcount; i++)
	{
		struct rt_refine_vert_d *a = s->verts + i;
		double t = rtm_clamp((a->p[2] - .614) / .013, 0.0, 1.0);
		if (t <= 0.0)
			continue;
		double p[3] = { a->p[0] + .003, a->p[1], a->p[2] - .597 };
		double radius =
			sqrt(p[0] * p[0] / (.055 * .055) + p[1] * p[1] / (.042 * .042) + p[2] * p[2] / (.050 * .050));
		double scale = rtm_clamp(1.0 / radius - 1.0, -.073, .073) * .90 * t * t * (3.0 - 2.0 * t);
		for (int j = 0; j < 3; j++)
			a->p[j] += scale * p[j];
	}
	if (!rtm_subpart_recompute_normals_ex(s, reverse ? -1.0 : 1.0, .78))
		return 0;
	int k = near_lod ? 8 : 5;
#define R8_ADD(profile, sides, aspect, u, v)                                                                   \
	if (!r8_sweep(s, profile, (int)(sizeof(profile) / sizeof(*profile)), sides, aspect, u, v, head, reverse))  \
		return 0
	R8_ADD(brow, k, 1.0, .38, .68);
	R8_ADD(skirt, k, 1.0, .28, .43);
	R8_ADD(boom, k, 1.0, .40, .50);
	R8_ADD(mic, k + 2, 1.0, .60, .68);
	R8_ADD(strap, k, 1.72, .40, .50);
	R8_ADD(optic, k, 1.0, .38, .68);
	R8_ADD(bezel, k, 1.0, .40, .50);
	for (int side = -1; side <= 1; side += 2)
	{
		for (int j = 0; j < (near_lod ? 3 : 1); j++)
		{
			double x = j == 0 ? 6.0 : (j == 1 ? -12.0 : -36.0);
			double y = j == 2 ? 29.0 : 38.4;
			double z = j == 0 ? 580.0 : (j == 1 ? 596.0 : 590.0);
			double size = j == 0 ? 4.1 : 2.1;
			struct r8_ring fastener[] = {
				{{x, side * (y - 3.0), z}, size},
				{{x, side * y, z}, size},
				{{x, side * (y + .8), z}, size * .85},
				{{x, side * (y + 1.1), z}, size * .65}};
			R8_ADD(fastener, k + 2, 1.0, .38, .68);
		}
	}
#undef R8_ADD
	return s->tcount <= max_tris;
}

/* Transactional. Keep the original input available for explicit R7 fallback. */
static int rtm_marine_r8(struct rtm_subpart_d *sp, int tier, unsigned max_tris)
{
	struct rtm_subpart_d work = *sp;
	work.verts = NULL;
	work.tris = NULL;
	work.vcap = 0u;
	work.tcap = 0u;
	if (!rtm_subpart_reserve(&work, sp->vcount, sp->tcount))
		goto fail;
	memcpy(work.verts, sp->verts, sizeof(*sp->verts) * sp->vcount);
	memcpy(work.tris, sp->tris, sizeof(*sp->tris) * sp->tcount * 3u);
	if (!r8_build(&work, tier, max_tris))
		goto fail;
	rtm_subpart_free(sp);
	*sp = work;
	return 1;
fail:
	rtm_subpart_free(&work);
	return 0;
}
