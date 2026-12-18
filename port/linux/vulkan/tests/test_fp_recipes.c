/*
TEST_FP_RECIPES.C

Standalone C11 fixture verification test for:
  - rt_recipe_pistol_r42.{h,c} (FP Pistol R42, recipe_version = 42)
  - rt_recipe_sniper_r9.{h,c}  (FP Sniper R9,  recipe_version = 9)

Compiles with:
  clang -std=gnu11 -O2 -Wall -Wextra -Werror=declaration-after-statement \
        -Iport/linux/vulkan port/linux/vulkan/tests/test_fp_recipes.c \
        port/linux/vulkan/rt_recipe_pistol_r42.c \
        port/linux/vulkan/rt_recipe_sniper_r9.c \
        port/linux/vulkan/rt_mesh_refine.c -lm -o /tmp/test_fp_recipes
*/

#include "rt_recipe_pistol_r42.h"
#include "rt_recipe_sniper_r9.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		exit(1); \
	} \
} while (0)

/* ---------- Minimal self-contained RFC1950 + RFC1951 (zlib/deflate) inflate ---------- */

struct tinfl_huff
{
	uint16_t count[16];
	uint16_t sym[288];
};

struct tinfl_state
{
	const uint8_t *src;
	size_t         src_len;
	size_t         src_pos;
	uint32_t       bitbuf;
	int            bitcnt;
};

static uint32_t tinfl_bits(struct tinfl_state *s, int n)
{
	uint32_t val;
	while (s->bitcnt < n)
	{
		if (s->src_pos >= s->src_len)
			return 0u;
		s->bitbuf |= (uint32_t)s->src[s->src_pos++] << s->bitcnt;
		s->bitcnt += 8;
	}
	val = s->bitbuf & ((1u << n) - 1u);
	s->bitbuf >>= n;
	s->bitcnt -= n;
	return val;
}

static void tinfl_build_huff(struct tinfl_huff *h, const uint8_t *lens, int num)
{
	uint16_t offs[16];
	int i;
	uint16_t sum = 0u;

	memset(h->count, 0, sizeof(h->count));
	for (i = 0; i < num; i++)
		h->count[lens[i]]++;
	h->count[0] = 0u;
	for (i = 0; i < 16; i++)
	{
		offs[i] = sum;
		sum = (uint16_t)(sum + h->count[i]);
	}
	for (i = 0; i < num; i++)
	{
		if (lens[i] != 0u)
			h->sym[offs[lens[i]]++] = (uint16_t)i;
	}
}

static int tinfl_decode(struct tinfl_state *s, const struct tinfl_huff *h)
{
	int code = 0;
	int first = 0;
	int idx = 0;
	int len;

	for (len = 1; len <= 15; len++)
	{
		int cnt = (int)h->count[len];
		code |= (int)tinfl_bits(s, 1);
		if (code - cnt < first)
			return (int)h->sym[idx + (code - first)];
		idx += cnt;
		first = (first + cnt) << 1;
		code <<= 1;
	}
	return -1;
}

static uint8_t *tinfl_zlib_decompress(const uint8_t *src, size_t src_len, size_t *out_len)
{
	static const uint16_t len_base[29] = {
		3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
	};
	static const uint8_t len_extra[29] = {
		0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
	};
	static const uint16_t dist_base[30] = {
		1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
		1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
	};
	static const uint8_t dist_extra[30] = {
		0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
	};
	static const uint8_t cl_order[19] = {
		16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
	};
	struct tinfl_state st;
	size_t cap = 64u * 1024u * 1024u;
	size_t pos = 0u;
	uint8_t *dst;
	int bfinal = 0;

	if (src_len < 6u)
		return NULL;
	st.src = src + 2u; /* skip 2-byte zlib header */
	st.src_len = src_len - 2u;
	st.src_pos = 0u;
	st.bitbuf = 0u;
	st.bitcnt = 0;

	dst = (uint8_t *)malloc(cap);
	if (dst == NULL)
		return NULL;

	while (!bfinal)
	{
		uint32_t btype;
		bfinal = (int)tinfl_bits(&st, 1);
		btype = tinfl_bits(&st, 2);

		if (btype == 0u)
		{
			uint16_t len;
			st.bitbuf = 0u;
			st.bitcnt = 0;
			if (st.src_pos + 4u > st.src_len)
			{
				free(dst);
				return NULL;
			}
			len = (uint16_t)(st.src[st.src_pos] | (st.src[st.src_pos + 1u] << 8u));
			st.src_pos += 4u;
			if (st.src_pos + len > st.src_len)
			{
				free(dst);
				return NULL;
			}
			while (pos + len > cap)
			{
				cap *= 2u;
				dst = (uint8_t *)realloc(dst, cap);
				if (dst == NULL)
					return NULL;
			}
			memcpy(dst + pos, st.src + st.src_pos, len);
			pos += len;
			st.src_pos += len;
		}
		else if (btype == 1u || btype == 2u)
		{
			struct tinfl_huff lit_h, dist_h;
			uint8_t lens[320];
			int i;

			if (btype == 1u)
			{
				for (i = 0; i < 144; i++) lens[i] = 8u;
				for (; i < 256; i++) lens[i] = 9u;
				for (; i < 280; i++) lens[i] = 7u;
				for (; i < 288; i++) lens[i] = 8u;
				tinfl_build_huff(&lit_h, lens, 288);
				for (i = 0; i < 32; i++) lens[i] = 5u;
				tinfl_build_huff(&dist_h, lens, 32);
			}
			else
			{
				int hlit = (int)tinfl_bits(&st, 5) + 257;
				int hdist = (int)tinfl_bits(&st, 5) + 1;
				int hclen = (int)tinfl_bits(&st, 4) + 4;
				uint8_t clens[19];
				struct tinfl_huff cl_h;

				memset(clens, 0, sizeof(clens));
				for (i = 0; i < hclen; i++)
					clens[cl_order[i]] = (uint8_t)tinfl_bits(&st, 3);
				tinfl_build_huff(&cl_h, clens, 19);

				i = 0;
				while (i < hlit + hdist)
				{
					int sym = tinfl_decode(&st, &cl_h);
					if (sym < 0)
					{
						free(dst);
						return NULL;
					}
					if (sym < 16)
					{
						lens[i++] = (uint8_t)sym;
					}
					else
					{
						uint8_t val = 0u;
						int rep = 0;
						if (sym == 16)
						{
							val = lens[i - 1];
							rep = (int)tinfl_bits(&st, 2) + 3;
						}
						else if (sym == 17)
						{
							rep = (int)tinfl_bits(&st, 3) + 3;
						}
						else
						{
							rep = (int)tinfl_bits(&st, 7) + 11;
						}
						while (rep-- > 0 && i < hlit + hdist)
							lens[i++] = val;
					}
				}
				tinfl_build_huff(&lit_h, lens, hlit);
				tinfl_build_huff(&dist_h, lens + hlit, hdist);
			}

			for (;;)
			{
				int sym = tinfl_decode(&st, &lit_h);
				if (sym < 0)
				{
					free(dst);
					return NULL;
				}
				if (sym < 256)
				{
					if (pos + 1u > cap)
					{
						cap *= 2u;
						dst = (uint8_t *)realloc(dst, cap);
						if (dst == NULL)
							return NULL;
					}
					dst[pos++] = (uint8_t)sym;
				}
				else if (sym == 256)
				{
					break;
				}
				else
				{
					int lidx = sym - 257;
					uint32_t mlen, mdist;
					int didx;
					uint32_t k;

					if (lidx < 0 || lidx >= 29)
					{
						free(dst);
						return NULL;
					}
					mlen = len_base[lidx] + tinfl_bits(&st, len_extra[lidx]);
					didx = tinfl_decode(&st, &dist_h);
					if (didx < 0 || didx >= 30)
					{
						free(dst);
						return NULL;
					}
					mdist = dist_base[didx] + tinfl_bits(&st, dist_extra[didx]);
					if (mdist > pos)
					{
						free(dst);
						return NULL;
					}
					while (pos + mlen > cap)
					{
						cap *= 2u;
						dst = (uint8_t *)realloc(dst, cap);
						if (dst == NULL)
							return NULL;
					}
					for (k = 0u; k < mlen; k++)
						dst[pos + k] = dst[pos - mdist + k];
					pos += mlen;
				}
			}
		}
		else
		{
			free(dst);
			return NULL;
		}
	}

	*out_len = pos;
	return dst;
}

/* ---------- Xbox map reader (reads retail bloodgulch.map directly) ---------- */

static uint32_t rd_u32(const uint8_t *p)
{
	return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8u) |
	       ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}

static uint16_t rd_u16(const uint8_t *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8u));
}

static int16_t rd_i16(const uint8_t *p)
{
	return (int16_t)rd_u16(p);
}

static float rd_f32(const uint8_t *p)
{
	uint32_t u = rd_u32(p);
	float f = 0.0f;
	memcpy(&f, &u, sizeof(f));
	return f;
}

static void unpack_11_11_10(uint32_t word, float out[3])
{
	int32_t ix = (int32_t)((word & 0x7FFu) << 21u) >> 21;
	int32_t iy = (int32_t)(((word >> 11u) & 0x7FFu) << 21u) >> 21;
	int32_t iz = (int32_t)(((word >> 22u) & 0x3FFu) << 22u) >> 22;
	double x = (double)ix / 1023.0;
	double y = (double)iy / 1023.0;
	double z = (double)iz / 511.0;
	double l = sqrt(x * x + y * y + z * z);
	if (l > 1e-12)
	{
		out[0] = (float)(x / l);
		out[1] = (float)(y / l);
		out[2] = (float)(z / l);
	}
	else
	{
		out[0] = 0.0f; out[1] = 0.0f; out[2] = 1.0f;
	}
}

struct xbox_map
{
	uint8_t *raw;
	size_t   raw_len;
	uint8_t *tags;
	size_t   tags_len;
};

static int xbox_map_load(const char *path, struct xbox_map *m)
{
	FILE *fp;
	long fsz;
	uint8_t *comp;
	uint8_t *decomp;
	size_t dlen = 0u;
	uint32_t tag_off, tag_sz;

	memset(m, 0, sizeof(*m));
	fp = fopen(path, "rb");
	if (fp == NULL)
		return 0;
	fseek(fp, 0, SEEK_END);
	fsz = ftell(fp);
	fseek(fp, 0, SEEK_SET);
	if (fsz <= 0x800)
	{
		fclose(fp);
		return 0;
	}
	comp = (uint8_t *)malloc((size_t)fsz);
	if (comp == NULL || fread(comp, 1u, (size_t)fsz, fp) != (size_t)fsz)
	{
		free(comp);
		fclose(fp);
		return 0;
	}
	fclose(fp);

	decomp = tinfl_zlib_decompress(comp + 0x800, (size_t)fsz - 0x800u, &dlen);
	if (decomp == NULL)
	{
		free(comp);
		return 0;
	}
	m->raw_len = 0x800u + dlen;
	m->raw = (uint8_t *)malloc(m->raw_len);
	if (m->raw == NULL)
	{
		free(comp);
		free(decomp);
		return 0;
	}
	memcpy(m->raw, comp, 0x800u);
	memcpy(m->raw + 0x800u, decomp, dlen);
	free(comp);
	free(decomp);

	tag_off = rd_u32(m->raw + 0x10u);
	tag_sz = rd_u32(m->raw + 0x14u);
	if ((size_t)tag_off + (size_t)tag_sz > m->raw_len)
	{
		free(m->raw);
		memset(m, 0, sizeof(*m));
		return 0;
	}
	m->tags = m->raw + tag_off;
	m->tags_len = tag_sz;
	return 1;
}

static void xbox_map_free(struct xbox_map *m)
{
	free(m->raw);
	memset(m, 0, sizeof(*m));
}

static uint32_t xbox_find_mode(const struct xbox_map *m, const char *target_bs)
{
	const uint32_t TAG_BASE = 0x803a6000u;
	uint32_t inst_addr = rd_u32(m->tags + 0u);
	uint32_t count = rd_u32(m->tags + 12u);
	uint32_t i;

	for (i = 0u; i < count; i++)
	{
		const uint8_t *ent = m->tags + (inst_addr - TAG_BASE) + (size_t)i * 0x20u;
		/* reversed 4cc: "mode" stored as "edom" */
		if (ent[0] == 'e' && ent[1] == 'd' && ent[2] == 'o' && ent[3] == 'm')
		{
			uint32_t name_addr = rd_u32(ent + 16u);
			const char *name = (const char *)(m->tags + (name_addr - TAG_BASE));
			const char *a = name;
			const char *b = target_bs;
			int eq = 1;
			while (*a && *b)
			{
				char ca = (*a == '/') ? '\\' : (char)tolower((unsigned char)*a);
				char cb = (*b == '/') ? '\\' : (char)tolower((unsigned char)*b);
				if (ca != cb)
				{
					eq = 0;
					break;
				}
				a++;
				b++;
			}
			if (eq && *a == '\0' && *b == '\0')
				return rd_u32(ent + 20u);
		}
	}
	return 0u;
}

struct loaded_retail_part
{
	float    *pos;
	float    *nrm;
	float    *uv;
	uint16_t *nodes2;
	float    *weights2;
	uint32_t *tris;
	uint32_t  vcount;
	uint32_t  tcount;
};

static void loaded_retail_part_free(struct loaded_retail_part *p)
{
	free(p->pos);
	free(p->nrm);
	free(p->uv);
	free(p->nodes2);
	free(p->weights2);
	free(p->tris);
	memset(p, 0, sizeof(*p));
}

static void xbox_extract_part(
	const struct xbox_map *m,
	uint32_t mode_addr,
	uint32_t part_index,
	struct loaded_retail_part *out)
{
	const uint32_t TAG_BASE = 0x803a6000u;
	uint32_t geom_ptr = rd_u32(m->tags + (mode_addr - TAG_BASE) + 0xd0u + 4u);
	uint32_t part_ptr = rd_u32(m->tags + (geom_ptr - TAG_BASE) + 0x24u + 4u) + part_index * 0x68u;
	uint32_t nv = rd_u32(m->tags + (part_ptr - TAG_BASE) + 0x58u);
	uint32_t ni = rd_u32(m->tags + (part_ptr - TAG_BASE) + 0x48u) + 2u;
	uint32_t vb_hdr = rd_u32(m->tags + (part_ptr - TAG_BASE) + 0x64u);
	uint32_t ib_hdr = rd_u32(m->tags + (part_ptr - TAG_BASE) + 0x50u);
	uint32_t vb_addr = rd_u32(m->tags + (vb_hdr - TAG_BASE) + 4u) | 0x80000000u;
	uint32_t ib_addr = rd_u32(m->tags + (ib_hdr - TAG_BASE) + 4u) | 0x80000000u;
	const uint8_t *vb = m->tags + (vb_addr - TAG_BASE);
	const uint8_t *ib = m->tags + (ib_addr - TAG_BASE);
	uint32_t i, nt = 0u;

	memset(out, 0, sizeof(*out));
	out->vcount = nv;
	out->pos = (float *)malloc((size_t)nv * 3u * sizeof(float));
	out->nrm = (float *)malloc((size_t)nv * 3u * sizeof(float));
	out->uv = (float *)malloc((size_t)nv * 2u * sizeof(float));
	out->nodes2 = (uint16_t *)malloc((size_t)nv * 2u * sizeof(uint16_t));
	out->weights2 = (float *)malloc((size_t)nv * 2u * sizeof(float));
	out->tris = (uint32_t *)malloc((size_t)ni * 3u * sizeof(uint32_t));
	CHECK(out->pos && out->nrm && out->uv && out->nodes2 && out->weights2 && out->tris);

	for (i = 0u; i < nv; i++)
	{
		const uint8_t *v = vb + (size_t)i * 32u;
		out->pos[3u * i + 0u] = rd_f32(v + 0u);
		out->pos[3u * i + 1u] = rd_f32(v + 4u);
		out->pos[3u * i + 2u] = rd_f32(v + 8u);
		unpack_11_11_10(rd_u32(v + 12u), out->nrm + 3u * i);
		/* Match opt/bridge.py: int16 / 32767 with recover_xbox_snorm16 = 1 */
		out->uv[2u * i + 0u] = (float)rd_i16(v + 24u) / 32767.0f;
		out->uv[2u * i + 1u] = (float)rd_i16(v + 26u) / 32767.0f;
		out->nodes2[2u * i + 0u] = (uint16_t)(v[28] / 3u);
		out->nodes2[2u * i + 1u] = 0u;
		out->weights2[2u * i + 0u] = 1.0f;
		out->weights2[2u * i + 1u] = 0.0f;
	}

	for (i = 0u; i + 2u < ni; i++)
	{
		uint32_t a = rd_u16(ib + (size_t)i * 2u);
		uint32_t b = rd_u16(ib + (size_t)(i + 1u) * 2u);
		uint32_t c = rd_u16(ib + (size_t)(i + 2u) * 2u);
		if ((i & 1u) != 0u)
		{
			uint32_t tmp = a;
			a = b;
			b = tmp;
		}
		if (a == b || b == c || c == a)
			continue;
		out->tris[3u * nt + 0u] = a;
		out->tris[3u * nt + 1u] = b;
		out->tris[3u * nt + 2u] = c;
		nt++;
	}
	out->tcount = nt;
}

static uint32_t xbox_extract_nodes(
	const struct xbox_map *m,
	uint32_t mode_addr,
	const char *out_names[16])
{
	const uint32_t TAG_BASE = 0x803a6000u;
	uint32_t count = rd_u32(m->tags + (mode_addr - TAG_BASE) + 0xb8u);
	uint32_t ptr = rd_u32(m->tags + (mode_addr - TAG_BASE) + 0xb8u + 4u);
	uint32_t i;

	if (count > 16u)
		count = 16u;
	for (i = 0u; i < count; i++)
		out_names[i] = (const char *)(m->tags + (ptr - TAG_BASE) + (size_t)i * 0x9cu);
	return count;
}

static struct rt_recipe_retail_part to_retail_desc(const struct loaded_retail_part *p, uint16_t mat_id)
{
	struct rt_recipe_retail_part d;
	memset(&d, 0, sizeof(d));
	d.pos = p->pos;
	d.nrm = p->nrm;
	d.uv = p->uv;
	d.nodes2 = p->nodes2;
	d.weights2 = p->weights2;
	d.tris = p->tris;
	d.vcount = p->vcount;
	d.tcount = p->tcount;
	d.material_id = mat_id;
	d.recover_xbox_snorm16 = 1;
	return d;
}

/* ---------- Common geometry & metadata quality verifier ---------- */

static void verify_mesh_integrity(
	const char *label,
	const struct rt_refine_mesh *mesh,
	const struct rt_recipe_surface_meta *meta,
	int is_pistol)
{
	uint32_t i, t;
	uint32_t degen_count = 0u;
	uint32_t bad_wind = 0u;
	double min_area2 = 1e30;
	double max_nrm_err = 0.0;
	double max_ortho_err = 0.0;

	CHECK(mesh->vcount > 0u && mesh->tcount > 0u);
	CHECK(meta->vcount == mesh->vcount && meta->tcount == mesh->tcount);

	for (i = 0u; i < mesh->vcount; i++)
	{
		const float *p = mesh->pos + 3u * i;
		const float *n = mesh->nrm + 3u * i;
		const float *ta = mesh->tan + 3u * i;
		const float *b = mesh->bin + 3u * i;
		const float *u = mesh->uv + 2u * i;
		const float *bu = meta->bake_uv + 2u * i;
		double nl, tl, bl, nt_d, nb_d, tb_d, err;

		CHECK(isfinite(p[0]) && isfinite(p[1]) && isfinite(p[2]));
		CHECK(isfinite(n[0]) && isfinite(n[1]) && isfinite(n[2]));
		CHECK(isfinite(ta[0]) && isfinite(ta[1]) && isfinite(ta[2]));
		CHECK(isfinite(b[0]) && isfinite(b[1]) && isfinite(b[2]));
		CHECK(isfinite(u[0]) && isfinite(u[1]));
		CHECK(isfinite(bu[0]) && isfinite(bu[1]));
		CHECK(bu[0] > 0.0f && bu[0] < 1.0f && bu[1] > 0.0f && bu[1] < 1.0f);
		CHECK(mesh->weights2[2u * i] == 1.0f && mesh->weights2[2u * i + 1u] == 0.0f);
		CHECK(meta->tan_sign[i] == 1 || meta->tan_sign[i] == -1);

		nl = sqrt((double)n[0] * n[0] + (double)n[1] * n[1] + (double)n[2] * n[2]);
		tl = sqrt((double)ta[0] * ta[0] + (double)ta[1] * ta[1] + (double)ta[2] * ta[2]);
		bl = sqrt((double)b[0] * b[0] + (double)b[1] * b[1] + (double)b[2] * b[2]);
		err = fabs(nl - 1.0);
		if (err > max_nrm_err) max_nrm_err = err;
		CHECK(fabs(nl - 1.0) < 1e-4 && fabs(tl - 1.0) < 1e-4 && fabs(bl - 1.0) < 1e-4);

		nt_d = fabs((double)n[0] * ta[0] + (double)n[1] * ta[1] + (double)n[2] * ta[2]);
		nb_d = fabs((double)n[0] * b[0] + (double)n[1] * b[1] + (double)n[2] * b[2]);
		tb_d = fabs((double)ta[0] * b[0] + (double)ta[1] * b[1] + (double)ta[2] * b[2]);
		if (nt_d > max_ortho_err) max_ortho_err = nt_d;
		if (nb_d > max_ortho_err) max_ortho_err = nb_d;
		if (tb_d > max_ortho_err) max_ortho_err = tb_d;
		CHECK(nt_d < 1e-3 && nb_d < 1e-3 && tb_d < 1e-3);
	}

	for (t = 0u; t < mesh->tcount; t++)
	{
		uint32_t i0 = mesh->tris[3u * t + 0u];
		uint32_t i1 = mesh->tris[3u * t + 1u];
		uint32_t i2 = mesh->tris[3u * t + 2u];
		const float *p0, *p1, *p2;
		double e1[3], e2[3], cr[3], navg[3], area2, wdot;

		CHECK(i0 < mesh->vcount && i1 < mesh->vcount && i2 < mesh->vcount);
		CHECK(meta->rigid_node[t] >= 0);
		CHECK(mesh->nodes2[2u * i0] == (uint16_t)meta->rigid_node[t]);
		CHECK(mesh->nodes2[2u * i1] == (uint16_t)meta->rigid_node[t]);
		CHECK(mesh->nodes2[2u * i2] == (uint16_t)meta->rigid_node[t]);

		p0 = mesh->pos + 3u * i0;
		p1 = mesh->pos + 3u * i1;
		p2 = mesh->pos + 3u * i2;
		e1[0] = (double)p1[0] - (double)p0[0];
		e1[1] = (double)p1[1] - (double)p0[1];
		e1[2] = (double)p1[2] - (double)p0[2];
		e2[0] = (double)p2[0] - (double)p0[0];
		e2[1] = (double)p2[1] - (double)p0[1];
		e2[2] = (double)p2[2] - (double)p0[2];
		cr[0] = e1[1] * e2[2] - e1[2] * e2[1];
		cr[1] = e1[2] * e2[0] - e1[0] * e2[2];
		cr[2] = e1[0] * e2[1] - e1[1] * e2[0];
		area2 = sqrt(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]);
		if (area2 == 0.0)
			degen_count++;
		if (area2 < min_area2)
			min_area2 = area2;

		navg[0] = (double)mesh->nrm[3u * i0] + mesh->nrm[3u * i1] + mesh->nrm[3u * i2];
		navg[1] = (double)mesh->nrm[3u * i0 + 1u] + mesh->nrm[3u * i1 + 1u] + mesh->nrm[3u * i2 + 1u];
		navg[2] = (double)mesh->nrm[3u * i0 + 2u] + mesh->nrm[3u * i1 + 2u] + mesh->nrm[3u * i2 + 2u];
		wdot = cr[0] * navg[0] + cr[1] * navg[1] + cr[2] * navg[2];
		if (wdot < 0.0)
			bad_wind++;

		/* Verify bake UV lies inside the chart's 8-texel-gutter interior rect */
		if (is_pistol)
		{
			const struct rt_pistol_r42_atlas_chart *c =
				rt_recipe_pistol_r42_find_chart(meta->part_id[t], meta->chart_id[t]);
			int k;
			CHECK(c != NULL);
			for (k = 0; k < 3; k++)
			{
				uint32_t vi = mesh->tris[3u * t + (uint32_t)k];
				double u_px = (double)meta->bake_uv[2u * vi + 0u] * 2048.0;
				double v_px = (double)meta->bake_uv[2u * vi + 1u] * 2048.0;
				CHECK(u_px >= (double)c->xywh[0] + 7.99 && u_px <= (double)(c->xywh[0] + c->xywh[2]) - 7.99);
				CHECK(v_px >= (double)c->xywh[1] + 7.99 && v_px <= (double)(c->xywh[1] + c->xywh[3]) - 7.99);
			}
		}
		else
		{
			const struct rt_sniper_r9_atlas_zone *z =
				rt_recipe_sniper_r9_find_zone(meta->chart_id[t]);
			int k;
			CHECK(z != NULL && z->part_id == meta->part_id[t]);
			for (k = 0; k < 3; k++)
			{
				uint32_t vi = mesh->tris[3u * t + (uint32_t)k];
				double u_px = (double)meta->bake_uv[2u * vi + 0u] * 2048.0;
				double v_px = (double)meta->bake_uv[2u * vi + 1u] * 2048.0;
				CHECK(u_px >= (double)z->xywh[0] + 7.99 && u_px <= (double)(z->xywh[0] + z->xywh[2]) - 7.99);
				CHECK(v_px >= (double)z->xywh[1] + 7.99 && v_px <= (double)(z->xywh[1] + z->xywh[3]) - 7.99);
			}
		}
	}

	CHECK(degen_count == 0u);
	CHECK(bad_wind == 0u);
	printf("  [OK] %-24s verts=%6u tris=%6u min_area2=%.2e max_nrm_err=%.2e max_ortho_err=%.2e\n",
	       label, mesh->vcount, mesh->tcount, min_area2, max_nrm_err, max_ortho_err);
}

/* ---------- Atlas known-point round-trip tests ---------- */

static void test_pistol_atlas_roundtrip(void)
{
	uint16_t pk, cid;
	double worst_err = 0.0;
	uint32_t checked = 0u;
	const struct rt_pistol_r42_atlas_chart *c0_30, *c1_30;

	CHECK(rt_recipe_pistol_r42_atlas_chart_count(0u) == 63u);
	CHECK(rt_recipe_pistol_r42_atlas_chart_count(1u) == 34u);

	/* Verify chart reuse across parts 0 & 1 resolves to distinct atlas rects! */
	c0_30 = rt_recipe_pistol_r42_find_chart(0u, 30u);
	c1_30 = rt_recipe_pistol_r42_find_chart(1u, 30u);
	CHECK(c0_30 != NULL && c1_30 != NULL);
	CHECK(c0_30->xywh[0] != c1_30->xywh[0] || c0_30->xywh[1] != c1_30->xywh[1]);

	for (pk = 0u; pk < 2u; pk++)
	{
		for (cid = 0u; cid < 64u; cid++)
		{
			const struct rt_pistol_r42_atlas_chart *c = rt_recipe_pistol_r42_find_chart(pk, cid);
			double pts[3][2];
			int s;
			if (c == NULL)
				continue;
			pts[0][0] = c->min_p[0];
			pts[0][1] = c->min_p[1];
			pts[1][0] = 0.5 * (c->min_p[0] + c->max_p[0]);
			pts[1][1] = 0.5 * (c->min_p[1] + c->max_p[1]);
			pts[2][0] = c->max_p[0];
			pts[2][1] = c->max_p[1];

			for (s = 0; s < 3; s++)
			{
				float buv[2];
				double dec[2];
				double u_px, v_px, e0, e1;
				CHECK(rt_recipe_pistol_r42_encode_uv(pk, cid, pts[s], buv));
				CHECK(buv[0] > 0.0f && buv[0] < 1.0f && buv[1] > 0.0f && buv[1] < 1.0f);
				u_px = (double)buv[0] * 2048.0;
				v_px = (double)buv[1] * 2048.0;
				CHECK(u_px >= (double)c->xywh[0] + 7.999 && u_px <= (double)(c->xywh[0] + c->xywh[2]) - 7.999);
				CHECK(v_px >= (double)c->xywh[1] + 7.999 && v_px <= (double)(c->xywh[1] + c->xywh[3]) - 7.999);
				CHECK(rt_recipe_pistol_r42_decode_uv(pk, cid, buv, dec));
				e0 = fabs(dec[0] - pts[s][0]);
				e1 = fabs(dec[1] - pts[s][1]);
				if (e0 > worst_err) worst_err = e0;
				if (e1 > worst_err) worst_err = e1;
				CHECK(e0 < 0.0004 && e1 < 0.0004);
			}
			checked++;
		}
	}
	CHECK(checked == 97u);

	/* Analytical R42 cover surface sanity check */
	{
		double pos_mm[3], nrm[3], nl;
		rt_recipe_pistol_r42_eval_cover_surface(15.5, 41.0, pos_mm, nrm);
		nl = sqrt(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
		CHECK(isfinite(pos_mm[0]) && isfinite(pos_mm[1]) && isfinite(pos_mm[2]));
		CHECK(fabs(pos_mm[1]) < 1e-6); /* centerline symmetry at U=41 */
		CHECK(fabs(nl - 1.0) < 1e-9);
	}
	printf("[PASS] Pistol R42 atlas round-trip: %u charts (63+34), 8-px gutters, max_err=%.6f\n",
	       checked, worst_err);
}

static void test_sniper_atlas_roundtrip(void)
{
	uint16_t zid;
	double worst_err = 0.0;

	CHECK(rt_recipe_sniper_r9_atlas_zone_count() == 36u);

	for (zid = 0u; zid < 36u; zid++)
	{
		const struct rt_sniper_r9_atlas_zone *z = rt_recipe_sniper_r9_find_zone(zid);
		double pts[3][2];
		int s;
		CHECK(z != NULL);

		pts[0][0] = z->min_uv512[0];
		pts[0][1] = z->min_uv512[1];
		pts[1][0] = 0.5 * (z->min_uv512[0] + z->max_uv512[0]);
		pts[1][1] = 0.5 * (z->min_uv512[1] + z->max_uv512[1]);
		pts[2][0] = z->max_uv512[0];
		pts[2][1] = z->max_uv512[1];

		for (s = 0; s < 3; s++)
		{
			float buv[2];
			double dec[2], loc[2];
			double u_px, v_px, e0, e1;
			int rnode = (zid == 34u) ? 2 : 0;

			CHECK(rt_recipe_sniper_r9_classify_zone(pts[s], rnode) == zid);
			CHECK(rt_recipe_sniper_r9_encode_uv(zid, pts[s], buv));
			CHECK(buv[0] > 0.0f && buv[0] < 1.0f && buv[1] > 0.0f && buv[1] < 1.0f);
			u_px = (double)buv[0] * 2048.0;
			v_px = (double)buv[1] * 2048.0;
			CHECK(u_px >= (double)z->xywh[0] + 7.999 && u_px <= (double)(z->xywh[0] + z->xywh[2]) - 7.999);
			CHECK(v_px >= (double)z->xywh[1] + 7.999 && v_px <= (double)(z->xywh[1] + z->xywh[3]) - 7.999);
			CHECK(rt_recipe_sniper_r9_decode_uv(zid, buv, dec));
			e0 = fabs(dec[0] - pts[s][0]);
			e1 = fabs(dec[1] - pts[s][1]);
			if (e0 > worst_err) worst_err = e0;
			if (e1 > worst_err) worst_err = e1;
			CHECK(e0 < 0.0002 && e1 < 0.0002);

			/* Check zone-specific local decode (negative U grid + zone 35 right half + positive 32..34) */
			CHECK(rt_recipe_sniper_r9_decode_zone_local(zid, pts[s], loc));
			if (zid == 8u)
				CHECK(loc[0] >= -0.01 && loc[0] <= 0.51); /* left half of material 8 */
			else if (zid == 35u)
				CHECK(loc[0] >= 0.49 && loc[0] <= 1.01); /* right half of material 8 */
			else if (zid >= 32u && zid <= 34u)
				CHECK(loc[0] == pts[s][0] && loc[1] == pts[s][1]);
			else
				CHECK(loc[0] >= -0.02 && loc[0] <= 1.02 && loc[1] >= -0.02 && loc[1] <= 1.02);
		}
	}

	/* Standalone analytical side window check */
	{
		struct rt_refine_mesh wm;
		struct rt_recipe_surface_meta wmeta;
		rt_refine_mesh_init(&wm);
		rt_recipe_surface_meta_init(&wmeta);
		CHECK(rt_recipe_sniper_r9_build_side_window(10u, RT_REFINE_WINDING_CCW, &wm, &wmeta));
		CHECK(wm.tcount == 4400u && wm.vcount == 2241u);
		verify_mesh_integrity("sniper_side_window", &wm, &wmeta, 0);
		rt_refine_mesh_free(&wm);
		rt_recipe_surface_meta_free(&wmeta);
	}
	printf("[PASS] Sniper R9 atlas round-trip: 36 zones (24+12), 8-px gutters, max_err=%.6f\n",
	       worst_err);
}

/* ---------- Full Pistol R42 provider verification ---------- */

static void test_pistol_r42_provider(const struct xbox_map *map)
{
	static const uint32_t exp_near_v[9] = { 16930, 1724, 9041, 518, 204, 147, 6699, 1453, 2711 };
	static const uint32_t exp_near_t[9] = { 28128, 2956, 13988, 606, 404, 180, 10162, 1584, 3476 };
	static const uint32_t exp_comp_v[9] = { 12082, 1737, 7535, 454, 103, 122, 5098, 1477, 2440 };
	static const uint32_t exp_comp_t[9] = { 19042, 2976, 11038, 478, 202, 136, 6976, 1648, 2936 };
	static const int16_t exp_nodes[9] = { 0, 1, 2, 3, 4, 6, 0, 1, 2 };
	uint32_t mode = xbox_find_mode(map, "weapons\\pistol\\fp\\fp");
	const char *node_names[16];
	uint32_t node_count;
	struct loaded_retail_part rp0, rp1;
	struct rt_pistol_r42_input in;
	int q;

	CHECK(mode != 0u);
	node_count = xbox_extract_nodes(map, mode, node_names);
	CHECK(node_count == 7u);
	xbox_extract_part(map, mode, 0u, &rp0);
	xbox_extract_part(map, mode, 1u, &rp1);
	CHECK(rp0.vcount == 1283u && rp0.tcount == 1156u);
	CHECK(rp1.vcount == 317u && rp1.tcount == 276u);

	memset(&in, 0, sizeof(in));
	in.parts[0] = to_retail_desc(&rp0, 10u);
	in.parts[1] = to_retail_desc(&rp1, 11u);
	in.node_names = node_names;
	in.node_count = node_count;
	in.winding_mode = RT_REFINE_WINDING_CCW;
	in.emit_correspondence = 1;

	CHECK(rt_recipe_pistol_r42_validate_retail(&in) == 1);

	/* Test both fixed qualities: Near & Compact against exact R42 study fixtures */
	for (q = 0; q < 2; q++)
	{
		struct rt_refine_mesh mesh;
		struct rt_recipe_surface_meta meta;
		struct rt_pistol_r42_result res;
		const uint32_t *ev = (q == RT_RECIPE_QUALITY_NEAR) ? exp_near_v : exp_comp_v;
		const uint32_t *et = (q == RT_RECIPE_QUALITY_NEAR) ? exp_near_t : exp_comp_t;
		uint32_t bi;

		in.study_tier_dir = (q == RT_RECIPE_QUALITY_NEAR)
			? "/home/paulhontz/dev/goath1/build/ar-study/v2/pistol-r25/opt42/near"
			: "/home/paulhontz/dev/goath1/build/ar-study/v2/pistol-r25/opt42/compact";

		CHECK(rt_recipe_pistol_r42_build(&in, q, &mesh, &meta, &res) == 1);
		CHECK(res.recipe_version == 42u);
		CHECK(res.quality == q);
		CHECK(res.used_study_tier == 1);
		CHECK(res.retail_fingerprint_ok == 1);
		CHECK(res.protected_cover_set_exact == 1);
		CHECK(res.protected_cover_faces == 1444u);
		CHECK(res.slide_scale_applied_in_geometry == 0);
		CHECK(res.batch_count == 9u && res.rigid_node_count == 6u);
		CHECK(res.optic_count == 2u);
		CHECK(res.optics[0].kind == RT_RECIPE_OPTIC_TWO_INTERFACE_REFLEX && res.optics[0].interfaces == 2u);
		CHECK(res.optics[1].kind == RT_RECIPE_OPTIC_TWO_INTERFACE_REFLEX && res.optics[1].interfaces == 2u);
		CHECK(res.max_uv_roundtrip_err < 0.0004);

		if (q == RT_RECIPE_QUALITY_NEAR)
		{
			CHECK(mesh.vcount == 39427u && mesh.tcount == 61484u);
		}
		else
		{
			CHECK(mesh.vcount == 31048u && mesh.tcount == 45432u);
		}

		for (bi = 0u; bi < 9u; bi++)
		{
			CHECK(res.batches[bi].vcount == ev[bi]);
			CHECK(res.batches[bi].tcount == et[bi]);
			CHECK(res.batches[bi].rigid_node == exp_nodes[bi]);
			if (exp_nodes[bi] == RT_RECIPE_PISTOL_R42_SLIDE_NODE)
				CHECK(fabsf(res.batches[bi].node_scale_hint - 1.15f) < 1e-6f);
			else
				CHECK(fabsf(res.batches[bi].node_scale_hint - 1.0f) < 1e-6f);
		}

		verify_mesh_integrity(q == 0 ? "pistol_r42_near" : "pistol_r42_compact", &mesh, &meta, 1);

		/* Negative protected cover face-set tamper test: shifting 1 vertex keeps count=1444
		 * but MUST fail the exact canonical SHA-256 face-set check! */
		{
			uint32_t t;
			uint32_t pcnt = 0u;
			uint8_t psha[32];
			for (t = 0u; t < mesh.tcount; t++)
			{
				if (meta.part_id[t] == 0u && meta.chart_id[t] == 54u)
				{
					uint32_t vi = mesh.tris[3u * t];
					if (mesh.pos[3u * vi] * 1000.0f < 16.0f)
					{
						mesh.pos[3u * vi + 1u] += 0.0001f;
						break;
					}
				}
			}
			CHECK(rt_recipe_pistol_r42_verify_protected_cover_faces(&mesh, &meta, &pcnt, psha) == 0);
			CHECK(pcnt == 1444u);
		}

		rt_refine_mesh_free(&mesh);
		rt_recipe_surface_meta_free(&meta);
	}

	/* Pure retail-buffer procedural path (study_tier_dir == NULL) + correspondence check */
	{
		struct rt_refine_mesh mesh;
		struct rt_recipe_surface_meta meta;
		struct rt_pistol_r42_result res;
		uint32_t t;
		in.study_tier_dir = NULL;
		CHECK(rt_recipe_pistol_r42_build(&in, RT_RECIPE_QUALITY_NEAR, &mesh, &meta, &res) == 1);
		CHECK(res.used_study_tier == 0 && res.batch_count == 9u && res.rigid_node_count == 6u);
		CHECK(meta.source_tri != NULL && meta.source_corner_uv != NULL);
		for (t = 0u; t < mesh.tcount; t++)
			CHECK(meta.source_tri[t] != UINT32_MAX);
		verify_mesh_integrity("pistol_r42_retail_proc", &mesh, &meta, 1);
		rt_refine_mesh_free(&mesh);
		rt_recipe_surface_meta_free(&meta);
	}

	/* Synthetic fingerprint & quality mismatch tests -> MUST return 0 cleanly! */
	{
		struct rt_refine_mesh mesh;
		struct rt_recipe_surface_meta meta;
		struct rt_pistol_r42_result res;
		struct rt_pistol_r42_input bad = in;
		float saved_u = rp0.uv[0];

		/* Invalid quality (never allow Mid=2) */
		CHECK(rt_recipe_pistol_r42_build(&in, 2, &mesh, &meta, &res) == 0);
		CHECK(mesh.vcount == 0u && mesh.tcount == 0u);

		/* UV tamper mismatch */
		rp0.uv[0] += 0.01f;
		CHECK(rt_recipe_pistol_r42_validate_retail(&bad) == 0);
		CHECK(rt_recipe_pistol_r42_build(&bad, RT_RECIPE_QUALITY_NEAR, &mesh, &meta, &res) == 0);
		CHECK(mesh.vcount == 0u && mesh.tcount == 0u);
		rp0.uv[0] = saved_u;

		/* Wrong triangle count mismatch */
		bad.parts[1].tcount = 275u;
		CHECK(rt_recipe_pistol_r42_build(&bad, RT_RECIPE_QUALITY_NEAR, &mesh, &meta, &res) == 0);
		CHECK(mesh.vcount == 0u && mesh.tcount == 0u);

		/* Wrong node name mismatch */
		bad = in;
		node_names[2] = "frame bogus_slide";
		CHECK(rt_recipe_pistol_r42_build(&bad, RT_RECIPE_QUALITY_NEAR, &mesh, &meta, &res) == 0);
		CHECK(mesh.vcount == 0u && mesh.tcount == 0u);
	}

	loaded_retail_part_free(&rp0);
	loaded_retail_part_free(&rp1);
	printf("[PASS] Pistol R42 provider: Near 61,484 / Compact 45,432, 9 batches / 6 nodes, 1,444 protected faces SHA-256 verified, mismatch->0\n");
}

/* ---------- Full Sniper R9 provider verification ---------- */

static void test_sniper_r9_provider(const struct xbox_map *map)
{
	static const uint32_t exp_near_v[6] = { 21538, 750, 1287, 745, 6736, 756 };
	static const uint32_t exp_near_t[6] = { 33946, 896, 2534, 908, 10696, 917 };
	static const uint32_t exp_comp_v[6] = { 16993, 409, 687, 442, 4794, 425 };
	static const uint32_t exp_comp_t[6] = { 26642, 384, 1336, 434, 7068, 415 };
	static const int16_t exp_nodes[6] = { 0, 1, 2, 3, 0, 1 };
	uint32_t mode = xbox_find_mode(map, "weapons\\sniper rifle\\fp\\fp");
	const char *node_names[16];
	uint32_t node_count;
	struct loaded_retail_part rp0, rp2;
	struct rt_sniper_r9_input in;
	int q;

	CHECK(mode != 0u);
	node_count = xbox_extract_nodes(map, mode, node_names);
	CHECK(node_count == 4u);
	xbox_extract_part(map, mode, 0u, &rp0);
	xbox_extract_part(map, mode, 2u, &rp2);
	CHECK(rp0.tcount == 1965u && rp2.tcount == 249u);

	memset(&in, 0, sizeof(in));
	in.retail_part0 = to_retail_desc(&rp0, 10u);
	in.retail_part2 = to_retail_desc(&rp2, 11u);
	in.node_names = node_names;
	in.node_count = node_count;
	in.winding_mode = RT_REFINE_WINDING_CCW;
	in.emit_correspondence = 1;

	CHECK(rt_recipe_sniper_r9_validate_retail(&in) == 1);

	/* Test both fixed qualities: Near & Compact against exact R9 study fixtures */
	for (q = 0; q < 2; q++)
	{
		struct rt_refine_mesh mesh;
		struct rt_recipe_surface_meta meta;
		struct rt_sniper_r9_result res;
		const uint32_t *ev = (q == RT_RECIPE_QUALITY_NEAR) ? exp_near_v : exp_comp_v;
		const uint32_t *et = (q == RT_RECIPE_QUALITY_NEAR) ? exp_near_t : exp_comp_t;
		uint32_t bi;

		in.study_tier_dir = (q == RT_RECIPE_QUALITY_NEAR)
			? "/home/paulhontz/dev/goath1/build/ar-study/v2/sniper-study/opt/near"
			: "/home/paulhontz/dev/goath1/build/ar-study/v2/sniper-study/opt/compact";

		CHECK(rt_recipe_sniper_r9_build(&in, q, &mesh, &meta, &res) == 1);
		CHECK(res.recipe_version == 9u);
		CHECK(res.quality == q);
		CHECK(res.used_study_tier == 1);
		CHECK(res.retail_fingerprint_ok == 1);
		CHECK(res.batch_count == 6u && res.rigid_node_count == 4u);
		CHECK(res.window_tris > 0u && res.scope_tris > 0u &&
		      res.faceplate_tris > 0u && res.wheel_tris > 0u && res.joint_tris > 0u);
		CHECK(res.optic_count == 2u);
		CHECK(res.optics[0].kind == RT_RECIPE_OPTIC_ANALYTICAL_WINDOW &&
		      fabsf(res.optics[0].ior - 1.49f) < 1e-5f &&
		      fabsf(res.optics[0].layer_depth_wu - 0.00043f) < 1e-7f);
		CHECK(res.optics[1].kind == RT_RECIPE_OPTIC_LIVE_WAVEFORM_MOUNT &&
		      res.optics[1].separate_draw_preserved == 1);
		CHECK(res.max_uv_roundtrip_err < 0.0002);

		if (q == RT_RECIPE_QUALITY_NEAR)
		{
			CHECK(mesh.vcount == 31812u && mesh.tcount == 49897u);
			CHECK(res.window_tris == 2420u && res.scope_tris == 9002u &&
			      res.faceplate_tris == 10978u && res.wheel_tris == 2534u && res.joint_tris == 392u);
		}
		else
		{
			CHECK(mesh.vcount == 23750u && mesh.tcount == 36279u);
		}

		for (bi = 0u; bi < 6u; bi++)
		{
			CHECK(res.batches[bi].vcount == ev[bi]);
			CHECK(res.batches[bi].tcount == et[bi]);
			CHECK(res.batches[bi].rigid_node == exp_nodes[bi]);
		}

		verify_mesh_integrity(q == 0 ? "sniper_r9_near" : "sniper_r9_compact", &mesh, &meta, 0);

		rt_refine_mesh_free(&mesh);
		rt_recipe_surface_meta_free(&meta);
	}

	/* Pure retail-buffer procedural path (study_tier_dir == NULL) + correspondence check */
	{
		struct rt_refine_mesh mesh;
		struct rt_recipe_surface_meta meta;
		struct rt_sniper_r9_result res;
		uint32_t t, mapped = 0u, generated = 0u;
		in.study_tier_dir = NULL;
		CHECK(rt_recipe_sniper_r9_build(&in, RT_RECIPE_QUALITY_NEAR, &mesh, &meta, &res) == 1);
		CHECK(res.used_study_tier == 0 && res.batch_count == 6u && res.rigid_node_count == 4u);
		CHECK(res.window_tris == 4400u);
		CHECK(meta.source_tri != NULL && meta.source_corner_uv != NULL);
		for (t = 0u; t < mesh.tcount; t++)
		{
			if (meta.source_tri[t] == UINT32_MAX)
			{
				CHECK(meta.feature_id[t] == RT_SNIPER_R9_FEAT_SIDE_WINDOW);
				generated++;
			}
			else
			{
				mapped++;
			}
		}
		CHECK(generated == 4400u && mapped > 0u);
		verify_mesh_integrity("sniper_r9_retail_proc", &mesh, &meta, 0);
		rt_refine_mesh_free(&mesh);
		rt_recipe_surface_meta_free(&meta);
	}

	/* Synthetic fingerprint & quality mismatch tests -> MUST return 0 cleanly! */
	{
		struct rt_refine_mesh mesh;
		struct rt_recipe_surface_meta meta;
		struct rt_sniper_r9_result res;
		struct rt_sniper_r9_input bad = in;
		float saved_u = rp2.uv[0];

		CHECK(rt_recipe_sniper_r9_build(&in, 2, &mesh, &meta, &res) == 0);
		CHECK(mesh.vcount == 0u && mesh.tcount == 0u);

		rp2.uv[0] += 0.01f;
		CHECK(rt_recipe_sniper_r9_validate_retail(&bad) == 0);
		CHECK(rt_recipe_sniper_r9_build(&bad, RT_RECIPE_QUALITY_NEAR, &mesh, &meta, &res) == 0);
		CHECK(mesh.vcount == 0u && mesh.tcount == 0u);
		rp2.uv[0] = saved_u;

		bad.retail_part0.tcount = 1964u;
		CHECK(rt_recipe_sniper_r9_build(&bad, RT_RECIPE_QUALITY_NEAR, &mesh, &meta, &res) == 0);
		CHECK(mesh.vcount == 0u && mesh.tcount == 0u);

		bad = in;
		node_names[2] = "frame wrong_handle";
		CHECK(rt_recipe_sniper_r9_build(&bad, RT_RECIPE_QUALITY_NEAR, &mesh, &meta, &res) == 0);
		CHECK(mesh.vcount == 0u && mesh.tcount == 0u);
	}

	loaded_retail_part_free(&rp0);
	loaded_retail_part_free(&rp2);
	printf("[PASS] Sniper R9 provider: Near 49,897 / Compact 36,279, 6 batches / 4 nodes, side window + waveform meta verified, mismatch->0\n");
}

int main(void)
{
	struct xbox_map map;
	const char *map_path = "/home/paulhontz/dev/goath1/assets/maps/bloodgulch.map";

	printf("=== FP Recipe Provider Verification (Pistol R42 & Sniper R9) ===\n");
	test_pistol_atlas_roundtrip();
	test_sniper_atlas_roundtrip();

	CHECK(xbox_map_load(map_path, &map));
	test_pistol_r42_provider(&map);
	test_sniper_r9_provider(&map);
	xbox_map_free(&map);

	printf("=== ALL FP RECIPE VERIFICATION CHECKS PASSED ===\n");
	return 0;
}
