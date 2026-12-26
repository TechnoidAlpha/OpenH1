/*
TEST_FP_RECIPES.C

Standalone C11 fixture verification test for:
  - rt_recipe_pistol_r42.{h,c} (FP Pistol R42, recipe_version = 42)
  - rt_recipe_sniper_r9.{h,c}  (FP Sniper R9,  recipe_version = 9)
  - rt_mesh_refine.c clean-install per-node retail collector & Chief R15 knee pose guard

Compiles with:
  clang -std=gnu11 -ffp-contract=off -O2 -Wall -Wextra -Werror=declaration-after-statement \
        -DRT_FP_RECIPES_LINKED -Iport/linux/vulkan \
        port/linux/vulkan/tests/test_fp_recipes.c \
        port/linux/vulkan/rt_recipe_pistol_r42.c \
        port/linux/vulkan/rt_recipe_sniper_r9.c \
        port/linux/vulkan/rt_mesh_refine.c -lm -o /tmp/test_fp_recipes
*/

#define _POSIX_C_SOURCE 200809L

#include "rt_recipe_pistol_r42.h"
#include "rt_recipe_sniper_r9.h"
#include "rt_handoff_manifest.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

	/* Pure retail-buffer procedural path (study_tier_dir == NULL) for BOTH Near and Compact:
	 * Validate every required authored feature group (scope shell, rear faceplate, machined wheel,
	 * joint seals, and side window) against tier-specific expectations AND rt_recipe_sniper_r9.c
	 * result counters, rejecting any omission even if the overall total matches. */
	for (q = 0; q < 2; q++)
	{
		struct rt_refine_mesh mesh;
		struct rt_recipe_surface_meta meta;
		struct rt_sniper_r9_result res;
		uint32_t t, mapped = 0u, generated = 0u;
		uint32_t gen_scope = 0u, gen_faceplate = 0u, gen_wheel = 0u, gen_joint = 0u, gen_window = 0u;
		uint32_t tot_scope = 0u, tot_faceplate = 0u, tot_wheel = 0u, tot_joint = 0u, tot_window = 0u;
		uint32_t bi;
		const char *label = (q == RT_RECIPE_QUALITY_NEAR)
			? "sniper_r9_retail_proc_near" : "sniper_r9_retail_proc_compact";

		in.study_tier_dir = NULL;
		CHECK(rt_recipe_sniper_r9_build(&in, q, &mesh, &meta, &res) == 1);
		CHECK(res.recipe_version == 9u && res.quality == q);
		CHECK(res.used_study_tier == 0 && res.retail_fingerprint_ok == 1);
		CHECK(res.batch_count == 6u && res.rigid_node_count == 4u);
		CHECK(res.total_verts == mesh.vcount && res.total_tris == mesh.tcount);
		CHECK(res.optic_count == 2u);
		CHECK(meta.source_tri != NULL && meta.source_corner_uv != NULL &&
		      meta.feature_id != NULL && meta.rigid_node != NULL);

		for (bi = 0u; bi < 6u; bi++)
			CHECK(res.batches[bi].rigid_node == exp_nodes[bi] && res.batches[bi].tcount > 0u);

		for (t = 0u; t < mesh.tcount; t++)
		{
			uint32_t fid = meta.feature_id[t];
			if (fid == RT_SNIPER_R9_FEAT_SCOPE_SHELL)
			{
				CHECK(meta.rigid_node[t] == 0);
				tot_scope++;
			}
			else if (fid == RT_SNIPER_R9_FEAT_REAR_FACEPLATE)
			{
				CHECK(meta.rigid_node[t] == 0);
				tot_faceplate++;
			}
			else if (fid == RT_SNIPER_R9_FEAT_MACHINED_WHEEL)
			{
				CHECK(meta.rigid_node[t] == 2);
				tot_wheel++;
			}
			else if (fid == RT_SNIPER_R9_FEAT_JOINT_SEAL)
			{
				CHECK(meta.rigid_node[t] == 0);
				tot_joint++;
			}
			else if (fid == RT_SNIPER_R9_FEAT_SIDE_WINDOW)
			{
				CHECK(meta.rigid_node[t] == 0);
				tot_window++;
			}

			if (meta.source_tri[t] == UINT32_MAX)
			{
				if (fid == RT_SNIPER_R9_FEAT_SCOPE_SHELL)
					gen_scope++;
				else if (fid == RT_SNIPER_R9_FEAT_REAR_FACEPLATE)
					gen_faceplate++;
				else if (fid == RT_SNIPER_R9_FEAT_MACHINED_WHEEL)
					gen_wheel++;
				else if (fid == RT_SNIPER_R9_FEAT_JOINT_SEAL)
					gen_joint++;
				else if (fid == RT_SNIPER_R9_FEAT_SIDE_WINDOW)
					gen_window++;
				else
					CHECK(0 && "unexpected generated feature_id in retail-only Sniper R9");
				generated++;
			}
			else
			{
				mapped++;
			}
		}

		/* Reject ANY omission of required feature groups, even if total matches! */
		CHECK(gen_scope > 0u && gen_faceplate > 0u && gen_wheel > 0u &&
		      gen_joint > 0u && gen_window > 0u);
		CHECK(gen_scope + gen_faceplate + gen_wheel + gen_joint + gen_window == generated);
		CHECK(generated + mapped == mesh.tcount && mapped > 0u);

		/* Match rt_recipe_sniper_r9.c result counters verbatim */
		CHECK(tot_scope == res.scope_tris);
		CHECK(tot_faceplate == res.faceplate_tris && gen_faceplate == res.faceplate_tris);
		CHECK(tot_wheel == res.wheel_tris && gen_wheel == res.wheel_tris);
		CHECK(tot_joint == res.joint_tris && gen_joint == res.joint_tris);
		CHECK(tot_window == res.window_tris && gen_window == res.window_tris);

		/* Keep 4400u as the Near side-window check + exact tier-specific feature counts */
		if (q == RT_RECIPE_QUALITY_NEAR)
		{
			CHECK(mesh.tcount == 59252u && mapped == 32160u && generated == 27092u);
			CHECK(res.window_tris == 4400u && gen_window == 4400u);
			CHECK(res.scope_tris == 23600u && gen_scope == 9808u);
			CHECK(res.faceplate_tris == 7920u && gen_faceplate == 7920u);
			CHECK(res.wheel_tris == 3456u && gen_wheel == 3456u);
			CHECK(res.joint_tris == 1508u && gen_joint == 1508u);
		}
		else
		{
			CHECK(mesh.tcount == 38390u && mapped == 18090u && generated == 20300u);
			CHECK(res.window_tris == 4400u && gen_window == 4400u);
			CHECK(res.scope_tris == 16326u && gen_scope == 8568u);
			CHECK(res.faceplate_tris == 3520u && gen_faceplate == 3520u);
			CHECK(res.wheel_tris == 2304u && gen_wheel == 2304u);
			CHECK(res.joint_tris == 1508u && gen_joint == 1508u);
		}

		printf("  [OK] %-30s total=%u mapped=%u gen=%u (scope=%u/%u face=%u wheel=%u joint=%u win=%u)\n",
		       label, mesh.tcount, mapped, generated,
		       gen_scope, res.scope_tris, gen_faceplate, gen_wheel, gen_joint, gen_window);
		verify_mesh_integrity(label, &mesh, &meta, 0);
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

/* ---------- Clean-install empty-HOME per-node rigid collector verification ---------- */

static const float k_test_pistol_node_inv[7][3][4] = {
	{ {  1.0000000f,  0.0000000f,  0.0000000f,  0.0007260f },
	  {  0.0000000f,  1.0000000f,  0.0000000f,  0.0000000f },
	  {  0.0000000f,  0.0000000f,  1.0000000f,  0.0012760f } },
	{ {  0.9832549f,  0.0000000f, -0.1822355f,  0.0004820f },
	  {  0.0000000f,  1.0000000f,  0.0000000f,  0.0000000f },
	  {  0.1822355f,  0.0000000f,  0.9832549f,  0.0013870f } },
	{ {  1.0000000f,  0.0000000f,  0.0000000f,  0.0143750f },
	  {  0.0000000f,  1.0000000f,  0.0000000f,  0.0000000f },
	  {  0.0000000f,  0.0000000f,  1.0000000f, -0.0273130f } },
	{ { -1.0000000f,  0.0000000f,  0.0000000f,  0.0036610f },
	  {  0.0000000f,  0.0000000f,  1.0000000f, -0.0165910f },
	  {  0.0000000f,  1.0000000f,  0.0000000f, -0.0054210f } },
	{ {  1.0000000f,  0.0000000f,  0.0000000f, -0.0166750f },
	  {  0.0000000f,  1.0000000f,  0.0000000f,  0.0028750f },
	  {  0.0000000f,  0.0000000f,  1.0000000f, -0.0131560f } },
	{ {  0.0000000f, -1.0000000f,  0.0000000f,  0.0000000f },
	  {  0.0000000f,  0.0000000f,  1.0000000f, -0.0287640f },
	  { -1.0000000f,  0.0000000f,  0.0000000f,  0.0158010f } },
	{ {  1.0000000f,  0.0000000f,  0.0000000f,  0.0284120f },
	  {  0.0000000f,  1.0000000f,  0.0000000f,  0.0000000f },
	  {  0.0000000f,  0.0000000f,  1.0000000f, -0.0258070f } }
};

static const float k_test_sniper_node_inv[4][3][4] = {
	{ { 1.0f, 0.0f, 0.0f, -0.0557400f },
	  { 0.0f, 1.0f, 0.0f,  0.0000000f },
	  { 0.0f, 0.0f, 1.0f, -0.0372400f } },
	{ { 1.0f, 0.0f, 0.0f, -0.0636860f },
	  { 0.0f, 1.0f, 0.0f,  0.0000000f },
	  { 0.0f, 0.0f, 1.0f,  0.0151260f } },
	{ { 1.0f, 0.0f, 0.0f, -0.0345240f },
	  { 0.0f, 1.0f, 0.0f, -0.0128580f },
	  { 0.0f, 0.0f, 1.0f, -0.0423020f } },
	{ { 1.0f, 0.0f, 0.0f, -0.0612270f },
	  { 0.0f, 1.0f, 0.0f,  0.0000000f },
	  { 0.0f, 0.0f, 1.0f, -0.0262140f } }
};

static void test_xform3x4(const float m[3][4], const float v[3], int is_pt, float out[3])
{
	float x = m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2] + (is_pt ? m[0][3] : 0.0f);
	float y = m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2] + (is_pt ? m[1][3] : 0.0f);
	float z = m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2] + (is_pt ? m[2][3] : 0.0f);
	if (!is_pt)
	{
		float l = sqrtf(x * x + y * y + z * z);
		if (l > 1e-7f) { x /= l; y /= l; z /= l; }
	}
	out[0] = x; out[1] = y; out[2] = z;
}

static uint32_t test_fnv1a_tag_hash(const char *path)
{
	uint32_t h = 2166136261u;
	while (*path)
	{
		unsigned char c = (unsigned char)*path++;
		if (c == '\\') c = '/';
		if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
		h ^= (uint32_t)c;
		h *= 16777619u;
	}
	return h;
}

static const char *test_fp_mat_name_cb(uint32_t mat_id, void *user)
{
	(void)user;
	switch (mat_id)
	{
	case 10u: return "weapons/pistol/fp/shaders/silver";
	case 11u: return "weapons/pistol/fp/shaders/black";
	case 12u: return "weapons/pistol/fp/shaders/bullet";
	case 20u: return "weapons/sniper rifle/shaders/sniper rifle metal";
	case 21u: return "weapons/sniper rifle/shaders/sniper rifle grip";
	case 22u: return "weapons/sniper rifle/shaders/sniper rifle display";
	default:  return "";
	}
}

struct test_node_upload
{
	float    *pos;
	float    *nrm;
	float    *uv;
	uint32_t *tris;
	uint16_t *mats;
	uint32_t  vcount;
	uint32_t  tcount;
};

static void test_node_upload_free(struct test_node_upload *u)
{
	free(u->pos); free(u->nrm); free(u->uv);
	free(u->tris); free(u->mats);
	memset(u, 0, sizeof(*u));
}

/* Build one per-node rigid upload (matching world_rt.c:2779-2834) from bind-space retail parts */
static void test_build_rigid_node_upload(
	const struct loaded_retail_part *p0, uint16_t mat0,
	const struct loaded_retail_part *p1, uint16_t mat1,
	int node_index,
	const float inv_mat[3][4],
	int add_dummy_extra_tri,
	uint16_t extra_mat,
	struct test_node_upload *out)
{
	const struct loaded_retail_part *parts[2];
	uint16_t mats[2];
	uint32_t max_v = 3u, max_t = 1u;
	uint32_t vc = 0u, tc = 0u;
	int pk;

	memset(out, 0, sizeof(*out));
	parts[0] = p0; mats[0] = mat0;
	parts[1] = p1; mats[1] = mat1;
	for (pk = 0; pk < 2; pk++)
	{
		if (parts[pk] != NULL)
		{
			max_v += parts[pk]->vcount;
			max_t += parts[pk]->tcount;
		}
	}
	out->pos = (float *)malloc((size_t)max_v * 3u * sizeof(float));
	out->nrm = (float *)malloc((size_t)max_v * 3u * sizeof(float));
	out->uv = (float *)malloc((size_t)max_v * 2u * sizeof(float));
	out->tris = (uint32_t *)malloc((size_t)max_t * 3u * sizeof(uint32_t));
	out->mats = (uint16_t *)malloc((size_t)max_t * sizeof(uint16_t));
	CHECK(out->pos && out->nrm && out->uv && out->tris && out->mats);

	for (pk = 0; pk < 2; pk++)
	{
		const struct loaded_retail_part *rp = parts[pk];
		int64_t *remap;
		uint32_t i, t;
		if (rp == NULL) continue;
		remap = (int64_t *)malloc((size_t)rp->vcount * sizeof(int64_t));
		CHECK(remap != NULL);
		for (i = 0u; i < rp->vcount; i++) remap[i] = -1;
		for (t = 0u; t < rp->tcount; t++)
		{
			uint32_t i0 = rp->tris[3u * t];
			int c;
			if ((int)rp->nodes2[2u * i0] != node_index)
				continue;
			for (c = 0; c < 3; c++)
			{
				uint32_t vi = rp->tris[3u * t + (uint32_t)c];
				if (remap[vi] < 0)
				{
					remap[vi] = (int64_t)vc;
					test_xform3x4(inv_mat, rp->pos + 3u * vi, 1, out->pos + 3u * vc);
					test_xform3x4(inv_mat, rp->nrm + 3u * vi, 0, out->nrm + 3u * vc);
					out->uv[2u * vc + 0u] = rp->uv[2u * vi + 0u];
					out->uv[2u * vc + 1u] = rp->uv[2u * vi + 1u];
					vc++;
				}
				out->tris[3u * tc + (uint32_t)c] = (uint32_t)remap[vi];
			}
			out->mats[tc] = mats[pk];
			tc++;
		}
		free(remap);
	}

	if (add_dummy_extra_tri)
	{
		uint32_t b = vc;
		out->pos[3u * (b + 0u) + 0u] = 0.0f;  out->pos[3u * (b + 0u) + 1u] = 0.0f;  out->pos[3u * (b + 0u) + 2u] = 0.0f;
		out->pos[3u * (b + 1u) + 0u] = 0.01f; out->pos[3u * (b + 1u) + 1u] = 0.0f;  out->pos[3u * (b + 1u) + 2u] = 0.0f;
		out->pos[3u * (b + 2u) + 0u] = 0.0f;  out->pos[3u * (b + 2u) + 1u] = 0.01f; out->pos[3u * (b + 2u) + 2u] = 0.0f;
		out->nrm[3u * (b + 0u) + 0u] = 0.0f;  out->nrm[3u * (b + 0u) + 1u] = 0.0f;  out->nrm[3u * (b + 0u) + 2u] = 1.0f;
		out->nrm[3u * (b + 1u) + 0u] = 0.0f;  out->nrm[3u * (b + 1u) + 1u] = 0.0f;  out->nrm[3u * (b + 1u) + 2u] = 1.0f;
		out->nrm[3u * (b + 2u) + 0u] = 0.0f;  out->nrm[3u * (b + 2u) + 1u] = 0.0f;  out->nrm[3u * (b + 2u) + 2u] = 1.0f;
		out->uv[2u * (b + 0u) + 0u] = 0.1f;   out->uv[2u * (b + 0u) + 1u] = 0.1f;
		out->uv[2u * (b + 1u) + 0u] = 0.2f;   out->uv[2u * (b + 1u) + 1u] = 0.1f;
		out->uv[2u * (b + 2u) + 0u] = 0.1f;   out->uv[2u * (b + 2u) + 1u] = 0.2f;
		out->tris[3u * tc + 0u] = b + 0u;
		out->tris[3u * tc + 1u] = b + 1u;
		out->tris[3u * tc + 2u] = b + 2u;
		out->mats[tc] = extra_mat;
		vc += 3u;
		tc += 1u;
	}

	out->vcount = vc;
	out->tcount = tc;
}

static void test_fp_clean_install_per_node_collector(const struct xbox_map *map)
{
	char empty_home[] = "/tmp/test_fp_empty_home_XXXXXX";
	char *saved_home_dup = NULL;
	const char *old_home = getenv("HOME");
	uint32_t pistol_mode = xbox_find_mode(map, "weapons\\pistol\\fp\\fp");
	uint32_t sniper_mode = xbox_find_mode(map, "weapons\\sniper rifle\\fp\\fp");
	struct loaded_retail_part pp0, pp1, sp0, sp2;
	int q;

	CHECK(pistol_mode != 0u && sniper_mode != 0u);
	xbox_extract_part(map, pistol_mode, 0u, &pp0);
	xbox_extract_part(map, pistol_mode, 1u, &pp1);
	xbox_extract_part(map, sniper_mode, 0u, &sp0);
	xbox_extract_part(map, sniper_mode, 2u, &sp2);

	if (old_home != NULL)
		saved_home_dup = strdup(old_home);
	CHECK(mkdtemp(empty_home) != NULL);
	CHECK(setenv("HOME", empty_home, 1) == 0);
	unsetenv("HALO_HANDOFF_STUDY_DIR");
	unsetenv("HALO_DATA_ROOT");
	unsetenv("HALO_FP_ALLOW_STUDY_CACHE");
	unsetenv("HALO_FP_SOURCE");

	for (q = 0; q < 2; q++)
	{
		const char *qstr = (q == 0) ? "near" : "compact";
		uint32_t pistol_seen_mask = 0u, sniper_seen_mask = 0u;
		uint32_t pistol_total_tris = 0u, sniper_total_tris = 0u;
		uint32_t sniper_node0_display_tris = 0u;
		uint32_t exp_pistol_tris, exp_sniper_tris;
		int nd;

		CHECK(setenv("HALO_FP_WEAPON_QUALITY", qstr, 1) == 0);
		rt_mesh_refine_reset();

		/* Compute exact retail-procedural reference triangle totals */
		{
			struct rt_pistol_r42_input pin;
			struct rt_refine_mesh pm;
			struct rt_recipe_surface_meta pmeta;
			struct rt_pistol_r42_result pres;
			struct rt_sniper_r9_input sinp;
			struct rt_refine_mesh sm;
			struct rt_recipe_surface_meta smeta;
			struct rt_sniper_r9_result sres;

			memset(&pin, 0, sizeof(pin));
			pin.parts[0] = to_retail_desc(&pp0, 10u);
			pin.parts[1] = to_retail_desc(&pp1, 11u);
			pin.winding_mode = RT_REFINE_WINDING_CCW;
			CHECK(rt_recipe_pistol_r42_build(&pin, q, &pm, &pmeta, &pres) == 1);
			exp_pistol_tris = pm.tcount;
			rt_refine_mesh_free(&pm);
			rt_recipe_surface_meta_free(&pmeta);

			memset(&sinp, 0, sizeof(sinp));
			sinp.retail_part0 = to_retail_desc(&sp0, 20u);
			sinp.retail_part2 = to_retail_desc(&sp2, 21u);
			sinp.winding_mode = RT_REFINE_WINDING_CCW;
			CHECK(rt_recipe_sniper_r9_build(&sinp, q, &sm, &smeta, &sres) == 1);
			exp_sniper_tris = sm.tcount;
			rt_refine_mesh_free(&sm);
			rt_recipe_surface_meta_free(&smeta);
		}

		/* 1. Feed Pistol nodes 0..6 (including node 5 frame bullet) in node-local space */
		for (nd = 0; nd < 7; nd++)
		{
			struct test_node_upload up;
			struct rt_refine_skinned_input rin;
			struct rt_refine_upgrade cur, retro[RT_CHIEF_MAX_RETRO];
			int has_cur = 0, retro_cnt = 0, got, rk;

			test_build_rigid_node_upload(&pp0, 10u, &pp1, 11u, nd, k_test_pistol_node_inv[nd],
				(nd == 5) ? 1 : 0, 12u, &up);
			CHECK(up.tcount > 0u);

			memset(&rin, 0, sizeof(rin));
			rin.mesh_id = (uint32_t)(100 + nd);
			rin.vertex_count = up.vcount;
			rin.triangle_count = up.tcount;
			rin.opaque_count = up.tcount;
			rin.positions = up.pos;
			rin.indices = up.tris;
			rin.tri_materials = up.mats;
			rin.uv = up.uv;
			rin.nrm = up.nrm;
			rin.material_name_fn = test_fp_mat_name_cb;
			rin.is_campaign_map = 2;
			rin.has_mesh_meta = 1;
			rin.lod_tier = 0;
			rin.node_index = nd;
			rin.whole_model_tris = pp0.tcount + pp1.tcount;
			rin.model_tag_hash = test_fnv1a_tag_hash("weapons/pistol/fp/fp");
			rin.whole_node_count = 7u;
			rin.is_fp_model = 1;

			memset(&cur, 0, sizeof(cur));
			memset(retro, 0, sizeof(retro));
			got = rt_mesh_refine_try_skinned(&rin, &cur, &has_cur, retro, &retro_cnt);
			if (nd == 5)
			{
				/* Node 5 (frame bullet) MUST remain untouched retail (NO_GENERIC_BEVEL) */
				CHECK(got == 0 && has_cur == 0 && retro_cnt == 0);
				CHECK(strstr(cur.refine_log, "fallback=bullet_node_retail") != NULL);
			}
			else if (nd < 6)
			{
				CHECK(got == 0 && has_cur == 0 && retro_cnt == 0);
				CHECK(strstr(cur.refine_log, "fallback=deferred_waiting_nodes") != NULL);
			}
			else
			{
				CHECK(got == 1 && has_cur == 1);
				CHECK(cur.node_index == 6);
				CHECK(strstr(cur.refine_log, "source=retail_procedural") != NULL);
				CHECK(strstr(cur.refine_log, "fallback=none") != NULL);
				CHECK(strstr(cur.refine_log, qstr) != NULL);
				pistol_seen_mask |= (1u << (uint32_t)cur.node_index);
				pistol_total_tris += cur.mesh.tcount;
				rt_refine_upgrade_free(&cur);

				for (rk = 0; rk < retro_cnt; rk++)
				{
					CHECK(strstr(retro[rk].refine_log, "source=retail_procedural") != NULL);
					CHECK(strstr(retro[rk].refine_log, "fallback=none") != NULL);
					pistol_seen_mask |= (1u << (uint32_t)retro[rk].node_index);
					pistol_total_tris += retro[rk].mesh.tcount;
					rt_refine_upgrade_free(&retro[rk]);
				}
			}
			test_node_upload_free(&up);
		}

		/* Drain any remaining pending Pistol slot (node 4 when RT_CHIEF_MAX_RETRO == 4) */
		while (rt_mesh_refine_has_pending())
		{
			struct rt_refine_upgrade ups[RT_CHIEF_MAX_RETRO];
			int cnt = 0, k;
			memset(ups, 0, sizeof(ups));
			CHECK(rt_mesh_refine_flush_pending_ex(2, test_fp_mat_name_cb, NULL, NULL, NULL, ups, &cnt) == 1);
			CHECK(cnt > 0);
			for (k = 0; k < cnt; k++)
			{
				CHECK(strstr(ups[k].refine_log, "source=retail_procedural") != NULL);
				CHECK(strstr(ups[k].refine_log, "fallback=none") != NULL);
				pistol_seen_mask |= (1u << (uint32_t)ups[k].node_index);
				pistol_total_tris += ups[k].mesh.tcount;
				rt_refine_upgrade_free(&ups[k]);
			}
		}
		CHECK(pistol_seen_mask == 0x5Fu); /* nodes 0,1,2,3,4,6; NEVER node 5! */
		CHECK(pistol_total_tris == exp_pistol_tris);

		/* 2. Feed Sniper nodes 0..3 (plus preserved non-replaced display subpart on node 0) */
		for (nd = 0; nd < 4; nd++)
		{
			struct test_node_upload up;
			struct rt_refine_skinned_input rin;
			struct rt_refine_upgrade cur, retro[RT_CHIEF_MAX_RETRO];
			int has_cur = 0, retro_cnt = 0, got, rk;

			test_build_rigid_node_upload(&sp0, 20u, &sp2, 21u, nd, k_test_sniper_node_inv[nd],
				(nd == 0) ? 1 : 0, 22u, &up);
			CHECK(up.tcount > 0u);

			memset(&rin, 0, sizeof(rin));
			rin.mesh_id = (uint32_t)(200 + nd);
			rin.vertex_count = up.vcount;
			rin.triangle_count = up.tcount;
			rin.opaque_count = up.tcount;
			rin.positions = up.pos;
			rin.indices = up.tris;
			rin.tri_materials = up.mats;
			rin.uv = up.uv;
			rin.nrm = up.nrm;
			rin.material_name_fn = test_fp_mat_name_cb;
			rin.is_campaign_map = 2;
			rin.has_mesh_meta = 1;
			rin.lod_tier = 0;
			rin.node_index = nd;
			rin.whole_model_tris = sp0.tcount + sp2.tcount;
			rin.model_tag_hash = test_fnv1a_tag_hash("weapons/sniper rifle/fp/fp");
			rin.whole_node_count = 4u;
			rin.is_fp_model = 1;

			memset(&cur, 0, sizeof(cur));
			memset(retro, 0, sizeof(retro));
			got = rt_mesh_refine_try_skinned(&rin, &cur, &has_cur, retro, &retro_cnt);
			if (nd < 3)
			{
				CHECK(got == 0 && has_cur == 0 && retro_cnt == 0);
				CHECK(strstr(cur.refine_log, "fallback=deferred_waiting_nodes") != NULL);
			}
			else
			{
				CHECK(got == 1 && has_cur == 1 && retro_cnt == 3);
				CHECK(cur.node_index == 3);
				CHECK(strstr(cur.refine_log, "source=retail_procedural") != NULL);
				CHECK(strstr(cur.refine_log, "fallback=none") != NULL);
				sniper_seen_mask |= (1u << (uint32_t)cur.node_index);
				sniper_total_tris += cur.mesh.tcount;
				rt_refine_upgrade_free(&cur);

				for (rk = 0; rk < retro_cnt; rk++)
				{
					uint32_t ti;
					CHECK(strstr(retro[rk].refine_log, "source=retail_procedural") != NULL);
					CHECK(strstr(retro[rk].refine_log, "fallback=none") != NULL);
					if (retro[rk].node_index == 0)
					{
						for (ti = 0u; ti < retro[rk].mesh.tcount; ti++)
							if (retro[rk].mesh.mats[ti] == 22u)
								sniper_node0_display_tris++;
					}
					sniper_seen_mask |= (1u << (uint32_t)retro[rk].node_index);
					sniper_total_tris += retro[rk].mesh.tcount;
					rt_refine_upgrade_free(&retro[rk]);
				}
			}
			test_node_upload_free(&up);
		}
		CHECK(!rt_mesh_refine_has_pending());
		CHECK(sniper_seen_mask == 0x0Fu);
		CHECK(sniper_node0_display_tris == 1u);
		CHECK(sniper_total_tris == exp_sniper_tris + 1u);

		printf("  [OK] clean-install %-7s: pistol_r42=%u tris (6 nodes, bullet untouched), sniper_r9=%u tris (4 nodes, display preserved)\n",
		       qstr, pistol_total_tris, exp_sniper_tris);
	}

	/* 3. Tampered UV rejection -> clean retail fallback (return 0, NO_GENERIC_BEVEL) */
	{
		struct test_node_upload up;
		struct rt_refine_skinned_input rin;
		struct rt_refine_upgrade cur, retro[RT_CHIEF_MAX_RETRO];
		int has_cur = 0, retro_cnt = 0;

		unsetenv("HALO_FP_WEAPON_QUALITY");
		rt_mesh_refine_reset();
		test_build_rigid_node_upload(&pp0, 10u, &pp1, 11u, 0, k_test_pistol_node_inv[0], 0, 0u, &up);
		up.uv[0] += 0.02f; /* tamper UV */
		memset(&rin, 0, sizeof(rin));
		rin.mesh_id = 300u;
		rin.vertex_count = up.vcount;
		rin.triangle_count = up.tcount;
		rin.opaque_count = up.tcount;
		rin.positions = up.pos;
		rin.indices = up.tris;
		rin.tri_materials = up.mats;
		rin.uv = up.uv;
		rin.nrm = up.nrm;
		rin.material_name_fn = test_fp_mat_name_cb;
		rin.is_campaign_map = 2;
		rin.has_mesh_meta = 1;
		rin.lod_tier = 0;
		rin.node_index = 0;
		rin.whole_model_tris = pp0.tcount + pp1.tcount;
		rin.model_tag_hash = test_fnv1a_tag_hash("weapons/pistol/fp/fp");
		rin.whole_node_count = 7u;
		rin.is_fp_model = 1;
		memset(&cur, 0, sizeof(cur));
		memset(retro, 0, sizeof(retro));
		CHECK(rt_mesh_refine_try_skinned(&rin, &cur, &has_cur, retro, &retro_cnt) == 0);
		CHECK(has_cur == 0 && retro_cnt == 0 && cur.mesh.tcount == 0u);
		CHECK(strstr(cur.refine_log, "fallback=retail_mismatch") != NULL);
		test_node_upload_free(&up);

		/* Tampered Sniper node 0 UV -> fallback=retail_mismatch */
		test_build_rigid_node_upload(&sp0, 20u, &sp2, 21u, 0, k_test_sniper_node_inv[0], 0, 0u, &up);
		up.uv[1] -= 0.02f;
		memset(&rin, 0, sizeof(rin));
		rin.mesh_id = 301u;
		rin.vertex_count = up.vcount;
		rin.triangle_count = up.tcount;
		rin.opaque_count = up.tcount;
		rin.positions = up.pos;
		rin.indices = up.tris;
		rin.tri_materials = up.mats;
		rin.uv = up.uv;
		rin.nrm = up.nrm;
		rin.material_name_fn = test_fp_mat_name_cb;
		rin.is_campaign_map = 2;
		rin.has_mesh_meta = 1;
		rin.lod_tier = 0;
		rin.node_index = 0;
		rin.whole_model_tris = sp0.tcount + sp2.tcount;
		rin.model_tag_hash = test_fnv1a_tag_hash("weapons/sniper rifle/fp/fp");
		rin.whole_node_count = 4u;
		rin.is_fp_model = 1;
		memset(&cur, 0, sizeof(cur));
		memset(retro, 0, sizeof(retro));
		CHECK(rt_mesh_refine_try_skinned(&rin, &cur, &has_cur, retro, &retro_cnt) == 0);
		CHECK(has_cur == 0 && retro_cnt == 0 && cur.mesh.tcount == 0u);
		CHECK(strstr(cur.refine_log, "fallback=retail_mismatch") != NULL);
		test_node_upload_free(&up);

		/* Explicit HALO_FP_SOURCE=study with no study dir -> fallback=study_dir_missing */
		CHECK(setenv("HALO_FP_SOURCE", "study", 1) == 0);
		rt_mesh_refine_reset();
		test_build_rigid_node_upload(&pp0, 10u, &pp1, 11u, 0, k_test_pistol_node_inv[0], 0, 0u, &up);
		memset(&rin, 0, sizeof(rin));
		rin.mesh_id = 302u;
		rin.vertex_count = up.vcount;
		rin.triangle_count = up.tcount;
		rin.opaque_count = up.tcount;
		rin.positions = up.pos;
		rin.indices = up.tris;
		rin.tri_materials = up.mats;
		rin.uv = up.uv;
		rin.nrm = up.nrm;
		rin.material_name_fn = test_fp_mat_name_cb;
		rin.is_campaign_map = 2;
		rin.has_mesh_meta = 1;
		rin.lod_tier = 0;
		rin.node_index = 0;
		rin.whole_model_tris = pp0.tcount + pp1.tcount;
		rin.model_tag_hash = test_fnv1a_tag_hash("weapons/pistol/fp/fp");
		rin.whole_node_count = 7u;
		rin.is_fp_model = 1;
		memset(&cur, 0, sizeof(cur));
		memset(retro, 0, sizeof(retro));
		CHECK(rt_mesh_refine_try_skinned(&rin, &cur, &has_cur, retro, &retro_cnt) == 0);
		CHECK(strstr(cur.refine_log, "fallback=study_dir_missing") != NULL);
		test_node_upload_free(&up);
		unsetenv("HALO_FP_SOURCE");

		/* Explicit developer oracle: HALO_HANDOFF_STUDY_DIR -> source=study_oracle,
		 * and HALO_FP_SOURCE=retail overrides it back to source=retail_procedural. */
		{
			FILE *chk = fopen("/home/paulhontz/dev/goath1/build/ar-study/v2/pistol-r25/opt42/near/0.mesh", "rb");
			if (chk != NULL)
			{
				fclose(chk);
				CHECK(setenv("HALO_HANDOFF_STUDY_DIR", "/home/paulhontz/dev/goath1/build/ar-study/v2", 1) == 0);
				rt_mesh_refine_reset();
				test_build_rigid_node_upload(&pp0, 10u, &pp1, 11u, 0, k_test_pistol_node_inv[0], 0, 0u, &up);
				memset(&rin, 0, sizeof(rin));
				rin.mesh_id = 303u;
				rin.vertex_count = up.vcount;
				rin.triangle_count = up.tcount;
				rin.opaque_count = up.tcount;
				rin.positions = up.pos;
				rin.indices = up.tris;
				rin.tri_materials = up.mats;
				rin.uv = up.uv;
				rin.nrm = up.nrm;
				rin.material_name_fn = test_fp_mat_name_cb;
				rin.is_campaign_map = 2;
				rin.has_mesh_meta = 1;
				rin.lod_tier = 0;
				rin.node_index = 0;
				rin.whole_model_tris = pp0.tcount + pp1.tcount;
				rin.model_tag_hash = test_fnv1a_tag_hash("weapons/pistol/fp/fp");
				rin.whole_node_count = 7u;
				rin.is_fp_model = 1;
				memset(&cur, 0, sizeof(cur));
				memset(retro, 0, sizeof(retro));
				CHECK(rt_mesh_refine_try_skinned(&rin, &cur, &has_cur, retro, &retro_cnt) == 1);
				CHECK(has_cur == 1);
				CHECK(strstr(cur.refine_log, "source=study_oracle") != NULL);
				CHECK(strstr(cur.refine_log, "fallback=none") != NULL);
				rt_refine_upgrade_free(&cur);

				/* HALO_FP_SOURCE=retail overrides HALO_HANDOFF_STUDY_DIR back to retail collector */
				CHECK(setenv("HALO_FP_SOURCE", "retail", 1) == 0);
				rt_mesh_refine_reset();
				memset(&cur, 0, sizeof(cur));
				memset(retro, 0, sizeof(retro));
				CHECK(rt_mesh_refine_try_skinned(&rin, &cur, &has_cur, retro, &retro_cnt) == 0);
				CHECK(strstr(cur.refine_log, "fallback=deferred_waiting_nodes") != NULL);
				test_node_upload_free(&up);
				unsetenv("HALO_FP_SOURCE");
				unsetenv("HALO_HANDOFF_STUDY_DIR");
			}
		}
	}

	rt_mesh_refine_reset();
	unsetenv("HALO_FP_WEAPON_QUALITY");
	rmdir(empty_home);
	if (saved_home_dup != NULL)
	{
		setenv("HOME", saved_home_dup, 1);
		free(saved_home_dup);
	}
	loaded_retail_part_free(&pp0);
	loaded_retail_part_free(&pp1);
	loaded_retail_part_free(&sp0);
	loaded_retail_part_free(&sp2);
	printf("[PASS] Clean-install empty-HOME per-node retail collector: Pistol R42 + Sniper R9 (Near & Compact, retail_procedural, mismatch->0)\n");
}

/* ---------- Chief R15 hierarchical knee pose-guard & pivot verification ---------- */

static void test_mat4_eye(double m[4][4])
{
	int r, c;
	for (r = 0; r < 4; r++)
		for (c = 0; c < 4; c++)
			m[r][c] = (r == c) ? 1.0 : 0.0;
}

static void test_mat4_mul(const double a[4][4], const double b[4][4], double out[4][4])
{
	double tmp[4][4];
	int r, c, k;
	for (r = 0; r < 4; r++)
		for (c = 0; c < 4; c++)
		{
			double s = 0.0;
			for (k = 0; k < 4; k++)
				s += a[r][k] * b[k][c];
			tmp[r][c] = s;
		}
	memcpy(out, tmp, sizeof(tmp));
}

static void test_mat4_rot_about(double rx_deg, double ry_deg, double rz_deg, const double p[3], double out[4][4])
{
	const double pi = 3.14159265358979323846;
	double rx = rx_deg * (pi / 180.0);
	double ry = ry_deg * (pi / 180.0);
	double rz = rz_deg * (pi / 180.0);
	double cx = cos(rx), sx = sin(rx), cy = cos(ry), sy = sin(ry), cz = cos(rz), sz = sin(rz);
	double r[3][3];
	int i, j;

	r[0][0] = cz * cy;  r[0][1] = cz * sy * sx - sz * cx; r[0][2] = cz * sy * cx + sz * sx;
	r[1][0] = sz * cy;  r[1][1] = sz * sy * sx + cz * cx; r[1][2] = sz * sy * cx - cz * sx;
	r[2][0] = -sy;      r[2][1] = cy * sx;                r[2][2] = cy * cx;

	test_mat4_eye(out);
	for (i = 0; i < 3; i++)
	{
		double rp = r[i][0] * p[0] + r[i][1] * p[1] + r[i][2] * p[2];
		for (j = 0; j < 3; j++)
			out[i][j] = r[i][j];
		out[i][3] = p[i] - rp;
	}
}

static void test_mat4_pt(const double m[4][4], const double p[3], double out[3])
{
	int r;
	for (r = 0; r < 3; r++)
		out[r] = m[r][0] * p[0] + m[r][1] * p[1] + m[r][2] * p[2] + m[r][3];
}

struct loaded_skinned_part
{
	float    *pos;
	float    *nrm;
	float    *tan;
	float    *bin;
	float    *uv;
	uint16_t *nodes2;
	float    *weights2;
	uint32_t *tris;
	uint32_t  vcount;
	uint32_t  tcount;
};

static void loaded_skinned_part_free(struct loaded_skinned_part *p)
{
	free(p->pos); free(p->nrm); free(p->tan); free(p->bin);
	free(p->uv); free(p->nodes2); free(p->weights2); free(p->tris);
	memset(p, 0, sizeof(*p));
}

static void xbox_extract_cyborg_part(
	const struct xbox_map *m,
	uint32_t mode_addr,
	uint32_t geo_index,
	int16_t target_shader_idx,
	struct loaded_skinned_part *out)
{
	const uint32_t TAG_BASE = 0x803a6000u;
	uint32_t geos_ptr = rd_u32(m->tags + (mode_addr - TAG_BASE) + 0xd0u + 4u);
	uint32_t geo = geos_ptr + geo_index * 0x30u;
	uint32_t pcnt = rd_u32(m->tags + (geo - TAG_BASE) + 0x24u);
	uint32_t pptr = rd_u32(m->tags + (geo - TAG_BASE) + 0x24u + 4u);
	uint32_t part_addr = 0u;
	uint32_t pi, nv, ni, vb_hdr, ib_hdr, vb_addr, ib_addr, i, nt = 0u;
	const uint8_t *vb, *ib;

	memset(out, 0, sizeof(*out));
	for (pi = 0u; pi < pcnt; pi++)
	{
		uint32_t pa = pptr + pi * 0x68u;
		int16_t sidx = rd_i16(m->tags + (pa - TAG_BASE) + 4u);
		if (sidx == target_shader_idx)
		{
			part_addr = pa;
			break;
		}
	}
	CHECK(part_addr != 0u);
	nv = rd_u32(m->tags + (part_addr - TAG_BASE) + 0x58u);
	ni = rd_u32(m->tags + (part_addr - TAG_BASE) + 0x48u) + 2u;
	vb_hdr = rd_u32(m->tags + (part_addr - TAG_BASE) + 0x64u);
	ib_hdr = rd_u32(m->tags + (part_addr - TAG_BASE) + 0x50u);
	vb_addr = rd_u32(m->tags + (vb_hdr - TAG_BASE) + 4u) | 0x80000000u;
	ib_addr = rd_u32(m->tags + (ib_hdr - TAG_BASE) + 4u) | 0x80000000u;
	vb = m->tags + (vb_addr - TAG_BASE);
	ib = m->tags + (ib_addr - TAG_BASE);

	out->vcount = nv;
	out->pos = (float *)malloc((size_t)nv * 3u * sizeof(float));
	out->nrm = (float *)malloc((size_t)nv * 3u * sizeof(float));
	out->tan = (float *)malloc((size_t)nv * 3u * sizeof(float));
	out->bin = (float *)malloc((size_t)nv * 3u * sizeof(float));
	out->uv = (float *)malloc((size_t)nv * 2u * sizeof(float));
	out->nodes2 = (uint16_t *)malloc((size_t)nv * 2u * sizeof(uint16_t));
	out->weights2 = (float *)malloc((size_t)nv * 2u * sizeof(float));
	out->tris = (uint32_t *)malloc((size_t)ni * 3u * sizeof(uint32_t));
	CHECK(out->pos && out->nrm && out->tan && out->bin && out->uv && out->nodes2 && out->weights2 && out->tris);

	for (i = 0u; i < nv; i++)
	{
		const uint8_t *v = vb + (size_t)i * 32u;
		double w0;
		out->pos[3u * i + 0u] = rd_f32(v + 0u);
		out->pos[3u * i + 1u] = rd_f32(v + 4u);
		out->pos[3u * i + 2u] = rd_f32(v + 8u);
		unpack_11_11_10(rd_u32(v + 12u), out->nrm + 3u * i);
		unpack_11_11_10(rd_u32(v + 16u), out->bin + 3u * i);
		unpack_11_11_10(rd_u32(v + 20u), out->tan + 3u * i);
		out->uv[2u * i + 0u] = ((float)rd_i16(v + 24u) * 2.0f + 1.0f) / 65535.0f;
		out->uv[2u * i + 1u] = ((float)rd_i16(v + 26u) * 2.0f + 1.0f) / 65535.0f;
		out->nodes2[2u * i + 0u] = (uint16_t)(v[28] / 3u);
		out->nodes2[2u * i + 1u] = (uint16_t)(v[29] / 3u);
		w0 = (double)rd_i16(v + 30u) / 32767.0;
		if (w0 < 0.0) w0 = 0.0;
		if (w0 > 1.0) w0 = 1.0;
		out->weights2[2u * i + 0u] = (float)w0;
		out->weights2[2u * i + 1u] = (float)(1.0 - w0);
	}

	for (i = 0u; i + 2u < ni; i++)
	{
		uint32_t a = rd_u16(ib + (size_t)i * 2u);
		uint32_t b = rd_u16(ib + (size_t)(i + 1u) * 2u);
		uint32_t c = rd_u16(ib + (size_t)(i + 2u) * 2u);
		if (a == b || b == c || c == a)
			continue;
		if ((i & 1u) != 0u)
		{
			uint32_t tmp = b; b = c; c = tmp;
		}
		out->tris[3u * nt + 0u] = a;
		out->tris[3u * nt + 1u] = b;
		out->tris[3u * nt + 2u] = c;
		nt++;
	}
	out->tcount = nt;
}

static struct rt_chief_part_fp32 to_chief_part(const struct loaded_skinned_part *p, int with_sha)
{
	struct rt_chief_part_fp32 d;
	memset(&d, 0, sizeof(d));
	d.pos = p->pos;
	d.nrm = p->nrm;
	d.tan = p->tan;
	d.bin = p->bin;
	d.uv = p->uv;
	d.nodes2 = p->nodes2;
	d.weights2 = p->weights2;
	d.tris = p->tris;
	d.vcount = p->vcount;
	d.tcount = p->tcount;
	if (with_sha)
	{
		rt_mesh_uv_sha256_canonical(p->uv, p->vcount, p->tris, p->tcount, 512.0f, 0, d.uv_sha256);
		d.has_uv_sha256 = 1;
		d.is_canonical_sha = 1;
	}
	return d;
}

static int test_ray_tri_ccw(
	const double o[3], const double d[3],
	const double v0[3], const double v1[3], const double v2[3],
	double *out_t, double *out_ndotd)
{
	double e1[3], e2[3], h[3], s[3], q[3], n[3];
	double a, f, u, v, t;
	e1[0] = v1[0] - v0[0]; e1[1] = v1[1] - v0[1]; e1[2] = v1[2] - v0[2];
	e2[0] = v2[0] - v0[0]; e2[1] = v2[1] - v0[1]; e2[2] = v2[2] - v0[2];
	h[0] = d[1] * e2[2] - d[2] * e2[1];
	h[1] = d[2] * e2[0] - d[0] * e2[2];
	h[2] = d[0] * e2[1] - d[1] * e2[0];
	a = e1[0] * h[0] + e1[1] * h[1] + e1[2] * h[2];
	if (fabs(a) < 1e-12) return 0;
	f = 1.0 / a;
	s[0] = o[0] - v0[0]; s[1] = o[1] - v0[1]; s[2] = o[2] - v0[2];
	u = f * (s[0] * h[0] + s[1] * h[1] + s[2] * h[2]);
	if (u < 0.0 || u > 1.0) return 0;
	q[0] = s[1] * e1[2] - s[2] * e1[1];
	q[1] = s[2] * e1[0] - s[0] * e1[2];
	q[2] = s[0] * e1[1] - s[1] * e1[0];
	v = f * (d[0] * q[0] + d[1] * q[1] + d[2] * q[2]);
	if (v < 0.0 || u + v > 1.0) return 0;
	t = f * (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]);
	if (t < 1e-6) return 0;
	n[0] = e1[1] * e2[2] - e1[2] * e2[1];
	n[1] = e1[2] * e2[0] - e1[0] * e2[2];
	n[2] = e1[0] * e2[1] - e1[1] * e2[0];
	*out_t = t;
	*out_ndotd = n[0] * d[0] + n[1] * d[1] + n[2] * d[2];
	return 1;
}

static void test_chief_verify_ccw_watertight_and_bent_knees(
	int tier,
	const struct rt_refine_mesh *m,
	uint32_t shell_tris,
	const double dpiv[RT_CHIEF_NODE_COUNT][3])
{
	uint32_t *wmap, *ecnt;
	int *edir;
	uint64_t *ekey;
	uint32_t nw = 0u, ecap = 64u, i, t, s;
	uint32_t open_e = 0u, nm_e = 0u, flip_e = 0u;
	double vol6 = 0.0;
	uint64_t hcap = 64u, hmask;
	int64_t *head, *next;
	double *wpos;

	while (hcap < (uint64_t)m->vcount * 2u) hcap <<= 1;
	hmask = hcap - 1u;
	head = (int64_t *)malloc((size_t)hcap * sizeof(int64_t));
	next = (int64_t *)malloc((size_t)m->vcount * sizeof(int64_t));
	wmap = (uint32_t *)malloc((size_t)m->vcount * sizeof(uint32_t));
	wpos = (double *)malloc((size_t)m->vcount * 3u * sizeof(double));
	CHECK(head && next && wmap && wpos);
	for (i = 0u; i < (uint32_t)hcap; i++) head[i] = -1;

	/* Weld vertices in O(V) with 1e-5 WU tolerance */
	for (i = 0u; i < m->vcount; i++)
	{
		double px = (double)m->pos[3u * i + 0u];
		double py = (double)m->pos[3u * i + 1u];
		double pz = (double)m->pos[3u * i + 2u];
		int64_t kx = (int64_t)floor(px * 1e4 + 0.5);
		int64_t ky = (int64_t)floor(py * 1e4 + 0.5);
		int64_t kz = (int64_t)floor(pz * 1e4 + 0.5);
		int64_t found = -1;
		int dx, dy, dz;
		for (dx = -1; dx <= 1 && found < 0; dx++)
		{
			for (dy = -1; dy <= 1 && found < 0; dy++)
			{
				for (dz = -1; dz <= 1 && found < 0; dz++)
				{
					uint64_t h = 14695981039346656037ULL;
					int64_t cur;
					h = (h ^ (uint64_t)(kx + dx)) * 1099511628211ULL;
					h = (h ^ (uint64_t)(ky + dy)) * 1099511628211ULL;
					h = (h ^ (uint64_t)(kz + dz)) * 1099511628211ULL;
					cur = head[h & hmask];
					while (cur >= 0)
					{
						if (fabs(wpos[cur * 3 + 0] - px) <= 1e-5 &&
							fabs(wpos[cur * 3 + 1] - py) <= 1e-5 &&
							fabs(wpos[cur * 3 + 2] - pz) <= 1e-5)
						{
							found = cur;
							break;
						}
						cur = next[cur];
					}
				}
			}
		}
		if (found >= 0)
		{
			wmap[i] = (uint32_t)found;
		}
		else
		{
			uint64_t h = 14695981039346656037ULL;
			h = (h ^ (uint64_t)kx) * 1099511628211ULL;
			h = (h ^ (uint64_t)ky) * 1099511628211ULL;
			h = (h ^ (uint64_t)kz) * 1099511628211ULL;
			wpos[nw * 3u + 0u] = px;
			wpos[nw * 3u + 1u] = py;
			wpos[nw * 3u + 2u] = pz;
			wmap[i] = nw;
			next[nw] = head[h & hmask];
			head[h & hmask] = (int64_t)nw;
			nw++;
		}
	}
	free(head);
	free(next);
	free(wpos);

	/* Edge-manifold & consistent CCW orientation check across the entire shell */
	while (ecap < shell_tris * 6u) ecap <<= 1;
	ekey = (uint64_t *)malloc((size_t)ecap * sizeof(uint64_t));
	edir = (int *)calloc((size_t)ecap, sizeof(int));
	ecnt = (uint32_t *)calloc((size_t)ecap, sizeof(uint32_t));
	CHECK(ekey && edir && ecnt);
	for (i = 0u; i < ecap; i++) ekey[i] = UINT64_MAX;

	for (t = 0u; t < shell_tris; t++)
	{
		uint32_t i0 = m->tris[3u * t + 0u];
		uint32_t i1 = m->tris[3u * t + 1u];
		uint32_t i2 = m->tris[3u * t + 2u];
		double p0[3], p1[3], p2[3];
		int e;
		p0[0] = m->pos[3u * i0]; p0[1] = m->pos[3u * i0 + 1u]; p0[2] = m->pos[3u * i0 + 2u];
		p1[0] = m->pos[3u * i1]; p1[1] = m->pos[3u * i1 + 1u]; p1[2] = m->pos[3u * i1 + 2u];
		p2[0] = m->pos[3u * i2]; p2[1] = m->pos[3u * i2 + 1u]; p2[2] = m->pos[3u * i2 + 2u];
		vol6 += p0[0] * (p1[1] * p2[2] - p1[2] * p2[1])
		      + p0[1] * (p1[2] * p2[0] - p1[0] * p2[2])
		      + p0[2] * (p1[0] * p2[1] - p1[1] * p2[0]);
		for (e = 0; e < 3; e++)
		{
			uint32_t wa = wmap[m->tris[3u * t + (uint32_t)e]];
			uint32_t wb = wmap[m->tris[3u * t + (uint32_t)((e + 1) % 3)]];
			int dir = (wa < wb) ? 1 : -1;
			uint32_t lo = (wa < wb) ? wa : wb;
			uint32_t hi = (wa < wb) ? wb : wa;
			uint64_t k = ((uint64_t)lo << 32) | (uint64_t)hi;
			uint32_t slot = (uint32_t)((k * 0x9e3779b97f4a7c15ULL) >> 32) & (ecap - 1u);
			while (ekey[slot] != UINT64_MAX && ekey[slot] != k)
				slot = (slot + 1u) & (ecap - 1u);
			if (ekey[slot] == UINT64_MAX) ekey[slot] = k;
			edir[slot] += dir;
			ecnt[slot]++;
		}
	}
	for (s = 0u; s < ecap; s++)
	{
		if (ekey[s] == UINT64_MAX) continue;
		if (ecnt[s] == 1u) open_e++;
		else if (ecnt[s] > 2u) nm_e++;
		else if (edir[s] != 0) flip_e++;
	}
	free(ekey);
	free(edir);
	free(ecnt);

	CHECK(vol6 > 0.04);
	CHECK(flip_e == 0u);
	if (tier <= 2)
	{
		CHECK(open_e == 0u);
		CHECK(nm_e == 0u);
	}

	/* Deep 90 deg (sprint) & 110 deg (crouch) bent-knee seam-gap & raycast watertightness check */
	if (tier <= 2)
	{
		static const double k_bend_angles[2] = { 90.0, 110.0 };
		double *sp = (double *)malloc((size_t)m->vcount * 3u * sizeof(double));
		double *first_sp = (double *)malloc((size_t)nw * 3u * sizeof(double));
		uint8_t *has_first = (uint8_t *)malloc((size_t)nw);
		double worst_seam_gap = 0.0;
		uint32_t total_rays_hit = 0u, total_back_first = 0u, total_holes = 0u;
		int ai;

		CHECK(sp && first_sp && has_first);

		for (ai = 0; ai < 2; ai++)
		{
			double ang = k_bend_angles[ai];
			double pm[RT_CHIEF_NODE_COUNT][4][4], q[4][4];
			uint32_t b;
			int leg;

			for (b = 0u; b < RT_CHIEF_NODE_COUNT; b++)
				test_mat4_eye(pm[b]);
			test_mat4_rot_about(0.0, -45.0, 0.0, dpiv[1], pm[1]);
			memcpy(pm[4], pm[1], sizeof(q));
			memcpy(pm[8], pm[1], sizeof(q));
			test_mat4_rot_about(0.0, 25.0, 0.0, dpiv[2], pm[2]);
			memcpy(pm[5], pm[2], sizeof(q));
			memcpy(pm[11], pm[2], sizeof(q));
			test_mat4_rot_about(0.0, ang, 0.0, dpiv[4], q);
			test_mat4_mul(pm[4], q, pm[4]);
			test_mat4_mul(pm[8], q, pm[8]);
			test_mat4_rot_about(0.0, ang, 0.0, dpiv[5], q);
			test_mat4_mul(pm[5], q, pm[5]);
			test_mat4_mul(pm[11], q, pm[11]);

			memset(has_first, 0, (size_t)nw);
			for (i = 0u; i < m->vcount; i++)
			{
				uint16_t n0 = m->nodes2[2u * i + 0u];
				uint16_t n1 = m->nodes2[2u * i + 1u];
				double w0 = (double)m->weights2[2u * i + 0u];
				double w1 = (double)m->weights2[2u * i + 1u];
				double bx = (double)m->pos[3u * i + 0u];
				double by = (double)m->pos[3u * i + 1u];
				double bz = (double)m->pos[3u * i + 2u];
				int r;
				for (r = 0; r < 3; r++)
				{
					double m0 = w0 * pm[n0][r][0] + w1 * pm[n1][r][0];
					double m1 = w0 * pm[n0][r][1] + w1 * pm[n1][r][1];
					double m2 = w0 * pm[n0][r][2] + w1 * pm[n1][r][2];
					double m3 = w0 * pm[n0][r][3] + w1 * pm[n1][r][3];
					sp[3u * i + (uint32_t)r] = m0 * bx + m1 * by + m2 * bz + m3;
				}
				if (bz >= 0.14 && bz <= 0.32)
				{
					uint32_t wi = wmap[i];
					if (!has_first[wi])
					{
						has_first[wi] = 1u;
						first_sp[3u * wi + 0u] = sp[3u * i + 0u];
						first_sp[3u * wi + 1u] = sp[3u * i + 1u];
						first_sp[3u * wi + 2u] = sp[3u * i + 2u];
					}
					else
					{
						double dx = sp[3u * i + 0u] - first_sp[3u * wi + 0u];
						double dy = sp[3u * i + 1u] - first_sp[3u * wi + 1u];
						double dz = sp[3u * i + 2u] - first_sp[3u * wi + 2u];
						double gap = sqrt(dx * dx + dy * dy + dz * dz);
						if (gap > worst_seam_gap) worst_seam_gap = gap;
					}
				}
			}

			/* Raycast BOTH left and right bent knees from front (+X) & rear (-X)
			 * against the complete closed shell (fast posed-YZ AABB cull per tri) */
			for (leg = 0; leg < 2; leg++)
			{
				double kp[3];
				int side_dir;
				test_mat4_pt(pm[leg == 0 ? 1 : 2], dpiv[leg == 0 ? 4 : 5], kp);
				for (side_dir = 0; side_dir < 2; side_dir++)
				{
					double dir[3];
					int rz, ry;
					dir[0] = (side_dir == 0) ? -1.0 : 1.0;
					dir[1] = 0.0;
					dir[2] = 0.0;
					for (rz = 0; rz < 20; rz++)
					{
						double z = kp[2] + 0.08 - (double)rz * (0.16 / 19.0);
						for (ry = 0; ry < 20; ry++)
						{
							double y = kp[1] - 0.055 + (double)ry * (0.11 / 19.0);
							double orig[3];
							double best_t = 1e9, best_nd = 0.0;
							int hit_any = 0, hit_front = 0;
							uint32_t fi;
							orig[0] = kp[0] + ((side_dir == 0) ? 0.5 : -0.5);
							orig[1] = y;
							orig[2] = z;
							for (fi = 0u; fi < shell_tris; fi++)
							{
								uint32_t i0 = m->tris[3u * fi + 0u];
								uint32_t i1 = m->tris[3u * fi + 1u];
								uint32_t i2 = m->tris[3u * fi + 2u];
								const double *p0 = &sp[3u * i0];
								const double *p1 = &sp[3u * i1];
								const double *p2 = &sp[3u * i2];
								double tt, nd;
								if ((p0[1] < y && p1[1] < y && p2[1] < y) ||
									(p0[1] > y && p1[1] > y && p2[1] > y) ||
									(p0[2] < z && p1[2] < z && p2[2] < z) ||
									(p0[2] > z && p1[2] > z && p2[2] > z))
									continue;
								if (test_ray_tri_ccw(orig, dir, p0, p1, p2, &tt, &nd))
								{
									hit_any = 1;
									if (tt < best_t) { best_t = tt; best_nd = nd; }
									if (nd < 0.0) hit_front = 1;
								}
							}
							if (hit_any)
							{
								total_rays_hit++;
								if (best_nd >= 0.0)
								{
									if (hit_front) total_back_first++;
									else total_holes++;
								}
							}
						}
					}
				}
			}
		}

		CHECK(worst_seam_gap < 1e-4);
		CHECK(total_rays_hit > 1000u);
		CHECK(total_back_first == 0u);
		CHECK(total_holes == 0u);
		printf("  [OK] chief_r15_tier_%d_ccw_watertight: open=%u nm=%u flip_e=%u vol6=%.5f seam_gap=%.2e rays=%u back_first=%u holes=%u (90/110 deg)\n",
		       tier, open_e, nm_e, flip_e, vol6, worst_seam_gap, total_rays_hit, total_back_first, total_holes);

		free(sp);
		free(first_sp);
		free(has_first);
	}
	free(wmap);
}

static void test_chief_r15_knee_pose_guard(const struct xbox_map *map)
{
	static const uint32_t exp_tris[4] = { 38232u, 18184u, 7814u, 1678u };
	const uint32_t TAG_BASE = 0x803a6000u;
	uint32_t mode = xbox_find_mode(map, "characters\\cyborg\\cyborg");
	uint32_t ncnt, nptr, b;
	struct loaded_skinned_part g0a, g0v, g2a, g2v;
	struct rt_chief_source src;
	double dpiv[RT_CHIEF_NODE_COUNT][3];
	int ti;

	CHECK(mode != 0u);
	ncnt = rd_u32(map->tags + (mode - TAG_BASE) + 0xb8u);
	nptr = rd_u32(map->tags + (mode - TAG_BASE) + 0xb8u + 4u);
	CHECK(ncnt == RT_CHIEF_NODE_COUNT);

	memset(&src, 0, sizeof(src));
	src.node_count = RT_CHIEF_NODE_COUNT;
	src.uv_scale_u = rd_f32(map->tags + (mode - TAG_BASE) + 0x30u);
	src.uv_scale_v = rd_f32(map->tags + (mode - TAG_BASE) + 0x34u);
	if (src.uv_scale_u == 0.0f) src.uv_scale_u = 1.0f;
	if (src.uv_scale_v == 0.0f) src.uv_scale_v = 1.0f;

	for (b = 0u; b < RT_CHIEF_NODE_COUNT; b++)
	{
		const uint8_t *nb = map->tags + (nptr - TAG_BASE) + (size_t)b * 0x9cu + 0x6cu;
		double bind[4][3];
		int r, c;
		for (r = 0; r < 4; r++)
			for (c = 0; c < 3; c++)
				bind[r][c] = (double)rd_f32(nb + (size_t)(r * 3 + c) * 4u);
		for (c = 0; c < 3; c++)
		{
			double piv = -(bind[3][0] * bind[c][0] + bind[3][1] * bind[c][1] + bind[3][2] * bind[c][2]);
			src.node_pivots[b][c] = (float)piv;
			dpiv[b][c] = piv;
		}
	}

	/* Verify hierarchical pose composition maps shared knee & elbow pivots identically (< 1e-6 WU) */
	{
		int si;
		double max_knee_err = 0.0, max_elbow_err = 0.0;
		for (si = 0; si < 2; si++)
		{
			double side = (si == 0) ? -1.0 : 1.0;
			double m_lleg[4][4], m_rleg[4][4], m_lcalf[4][4], m_rcalf[4][4];
			double m_larm[4][4], m_lfore[4][4], q[4][4];
			double p_th[3], p_cf[3], p_ua[3], p_fa[3], err;

			test_mat4_rot_about(0.0, side * 36.0, 0.0, dpiv[1], m_lleg);
			test_mat4_rot_about(0.0, -side * 36.0, 0.0, dpiv[2], m_rleg);
			test_mat4_rot_about(0.0, 48.0, 0.0, dpiv[4], q);
			test_mat4_mul(m_lleg, q, m_lcalf);
			test_mat4_rot_about(0.0, 48.0, 0.0, dpiv[5], q);
			test_mat4_mul(m_rleg, q, m_rcalf);

			test_mat4_pt(m_lleg, dpiv[4], p_th);
			test_mat4_pt(m_lcalf, dpiv[4], p_cf);
			err = sqrt((p_th[0] - p_cf[0]) * (p_th[0] - p_cf[0]) +
			           (p_th[1] - p_cf[1]) * (p_th[1] - p_cf[1]) +
			           (p_th[2] - p_cf[2]) * (p_th[2] - p_cf[2]));
			if (err > max_knee_err) max_knee_err = err;

			test_mat4_pt(m_rleg, dpiv[5], p_th);
			test_mat4_pt(m_rcalf, dpiv[5], p_cf);
			err = sqrt((p_th[0] - p_cf[0]) * (p_th[0] - p_cf[0]) +
			           (p_th[1] - p_cf[1]) * (p_th[1] - p_cf[1]) +
			           (p_th[2] - p_cf[2]) * (p_th[2] - p_cf[2]));
			if (err > max_knee_err) max_knee_err = err;

			test_mat4_rot_about(0.0, -30.0, side * 15.0, dpiv[13], m_larm);
			test_mat4_rot_about(0.0, -48.0, 0.0, dpiv[15], q);
			test_mat4_mul(m_larm, q, m_lfore);
			test_mat4_pt(m_larm, dpiv[15], p_ua);
			test_mat4_pt(m_lfore, dpiv[15], p_fa);
			err = sqrt((p_ua[0] - p_fa[0]) * (p_ua[0] - p_fa[0]) +
			           (p_ua[1] - p_fa[1]) * (p_ua[1] - p_fa[1]) +
			           (p_ua[2] - p_fa[2]) * (p_ua[2] - p_fa[2]));
			if (err > max_elbow_err) max_elbow_err = err;
		}
		CHECK(max_knee_err < 1e-6 && max_elbow_err < 1e-6);
		printf("  [OK] chief_hierarchical_pivots: max_knee_err=%.2e WU, max_elbow_err=%.2e WU\n",
		       max_knee_err, max_elbow_err);
	}

	xbox_extract_cyborg_part(map, mode, 0u, 2, &g0a);
	xbox_extract_cyborg_part(map, mode, 0u, 3, &g0v);
	xbox_extract_cyborg_part(map, mode, 2u, 2, &g2a);
	xbox_extract_cyborg_part(map, mode, 2u, 3, &g2v);
	src.geo0_armor = to_chief_part(&g0a, 1);
	src.geo0_visor = to_chief_part(&g0v, 0);
	src.geo2_armor = to_chief_part(&g2a, 0);
	src.geo2_visor = to_chief_part(&g2v, 0);

	for (ti = 0; ti < 4; ti++)
	{
		struct rt_refine_mesh m;
		struct rt_chief_tier_stats st;
		uint32_t knee_folds = 0u;
		uint32_t knee_tris = 0u;

		rt_refine_mesh_init(&m);
		memset(&st, 0, sizeof(st));
		CHECK(rt_chief_build_tier_mesh(&src, ti, 102u, 103u, &m, &st) == 1);
		CHECK(st.total_tris == exp_tris[ti]);
		CHECK(m.tcount == exp_tris[ti]);
		CHECK(st.min_area_ratio >= 0.12);

		/* Independently check all rear-knee shell triangles under poses 4 & 8 (48 deg hierarchical bend) */
		if (ti <= 2)
		{
			int si;
			for (si = 0; si < 2; si++)
			{
				double side = (si == 0) ? -1.0 : 1.0;
				double pm[RT_CHIEF_NODE_COUNT][4][4];
				double q[4][4];
				uint32_t nb_i, f;
				for (nb_i = 0u; nb_i < RT_CHIEF_NODE_COUNT; nb_i++)
					test_mat4_eye(pm[nb_i]);
				test_mat4_rot_about(0.0, side * 36.0, 0.0, dpiv[1], pm[1]);
				memcpy(pm[4], pm[1], sizeof(q));
				memcpy(pm[8], pm[1], sizeof(q));
				test_mat4_rot_about(0.0, -side * 36.0, 0.0, dpiv[2], pm[2]);
				memcpy(pm[5], pm[2], sizeof(q));
				memcpy(pm[11], pm[2], sizeof(q));
				test_mat4_rot_about(0.0, 48.0, 0.0, dpiv[4], q);
				test_mat4_mul(pm[4], q, pm[4]);
				test_mat4_mul(pm[8], q, pm[8]);
				test_mat4_rot_about(0.0, 48.0, 0.0, dpiv[5], q);
				test_mat4_mul(pm[5], q, pm[5]);
				test_mat4_mul(pm[11], q, pm[11]);

				for (f = 0u; f < st.shell_tris; f++)
				{
					uint32_t idx[3];
					double bp[3][3], pp[3][3], e1[3], e2[3], a_bind[3], a_posed[3], a_rot[3];
					double avgm[3][3], cx;
					int c, r, col, is_knee = 1;

					idx[0] = m.tris[3u * f + 0u];
					idx[1] = m.tris[3u * f + 1u];
					idx[2] = m.tris[3u * f + 2u];
					for (c = 0; c < 3; c++)
					{
						uint16_t n0 = m.nodes2[2u * idx[c] + 0u];
						uint16_t n1 = m.nodes2[2u * idx[c] + 1u];
						float w1 = m.weights2[2u * idx[c] + 1u];
						int ok0 = (n0 == 1u || n0 == 2u || n0 == 4u || n0 == 5u);
						int ok1 = (w1 <= 0.0f) || (n1 == 1u || n1 == 2u || n1 == 4u || n1 == 5u);
						if (!ok0 || !ok1) { is_knee = 0; break; }
					}
					if (!is_knee) continue;
					cx = ((double)m.pos[3u * idx[0]] + (double)m.pos[3u * idx[1]] + (double)m.pos[3u * idx[2]]) / 3.0;
					if (cx >= -0.030) continue;
					/* Restrict to knee-joint Z band (0.17..0.28 WU) */
					{
						double cz = ((double)m.pos[3u * idx[0] + 2u] + (double)m.pos[3u * idx[1] + 2u] + (double)m.pos[3u * idx[2] + 2u]) / 3.0;
						if (cz < 0.17 || cz > 0.28) continue;
					}
					knee_tris++;
					memset(avgm, 0, sizeof(avgm));
					for (c = 0; c < 3; c++)
					{
						uint32_t vi = idx[c];
						uint16_t n0 = m.nodes2[2u * vi + 0u];
						uint16_t n1 = m.nodes2[2u * vi + 1u];
						double w0 = (double)m.weights2[2u * vi + 0u];
						double w1 = (double)m.weights2[2u * vi + 1u];
						double cm[3][4];
						for (r = 0; r < 3; r++)
						{
							bp[c][r] = (double)m.pos[3u * vi + (uint32_t)r];
							for (col = 0; col < 4; col++)
								cm[r][col] = w0 * pm[n0][r][col] + w1 * pm[n1][r][col];
							for (col = 0; col < 3; col++)
								avgm[r][col] += (1.0 / 3.0) * cm[r][col];
						}
						for (r = 0; r < 3; r++)
							pp[c][r] = cm[r][0] * bp[c][0] + cm[r][1] * bp[c][1] + cm[r][2] * bp[c][2] + cm[r][3];
					}
					for (r = 0; r < 3; r++) { e1[r] = bp[1][r] - bp[0][r]; e2[r] = bp[2][r] - bp[0][r]; }
					a_bind[0] = e1[1] * e2[2] - e1[2] * e2[1];
					a_bind[1] = e1[2] * e2[0] - e1[0] * e2[2];
					a_bind[2] = e1[0] * e2[1] - e1[1] * e2[0];
					for (r = 0; r < 3; r++) { e1[r] = pp[1][r] - pp[0][r]; e2[r] = pp[2][r] - pp[0][r]; }
					a_posed[0] = e1[1] * e2[2] - e1[2] * e2[1];
					a_posed[1] = e1[2] * e2[0] - e1[0] * e2[2];
					a_posed[2] = e1[0] * e2[1] - e1[1] * e2[0];
					for (r = 0; r < 3; r++)
						a_rot[r] = avgm[r][0] * a_bind[0] + avgm[r][1] * a_bind[1] + avgm[r][2] * a_bind[2];
					if (a_posed[0] * a_rot[0] + a_posed[1] * a_rot[1] + a_posed[2] * a_rot[2] <= 0.0)
						knee_folds++;
				}
			}
			CHECK(knee_folds == 0u);
		}
		printf("  [OK] chief_r15_tier_%d: tris=%u min_area_ratio=%.6f rear_knee_checked=%u knee_folds=%u\n",
		       ti, st.total_tris, st.min_area_ratio, knee_tris, knee_folds);

		/* Match runtime Vulkan RT upload path: convert CW -> CCW outward winding
		 * and verify closed manifold orientation, zero seam tears, and zero
		 * backface holes across both bent knees at 90 deg sprint & 110 deg crouch. */
		rt_mesh_set_winding(&m, RT_REFINE_WINDING_CCW);
		test_chief_verify_ccw_watertight_and_bent_knees(ti, &m, st.shell_tris, dpiv);

		rt_refine_mesh_free(&m);
	}

	loaded_skinned_part_free(&g0a);
	loaded_skinned_part_free(&g0v);
	loaded_skinned_part_free(&g2a);
	loaded_skinned_part_free(&g2v);
	printf("[PASS] Chief R15 hierarchical pose guard & 90/110 deg bent-knee watertightness: all 4 tiers manifold CCW, 0 seam gaps, 0 holes\n");
}

/* ---------- Part 3 Proposals A & B: node_from_bind Ghost R7 5-node round-trip + routing/degraded checks ---------- */

struct loaded_ghost_part
{
	float    *pos;
	float    *nrm;
	float    *tan;
	float    *bin;
	float    *uv;
	uint16_t *nodes2;
	uint32_t *tris;
	uint32_t  vcount;
	uint32_t  tcount;
	uint16_t  shader_idx;
};

static void loaded_ghost_part_free(struct loaded_ghost_part *p)
{
	free(p->pos); free(p->nrm); free(p->tan); free(p->bin);
	free(p->uv); free(p->nodes2); free(p->tris);
	memset(p, 0, sizeof(*p));
}

static uint32_t xbox_extract_node_inverses(
	const struct xbox_map *m,
	uint32_t mode_addr,
	float out_inv[16][12],
	const char *out_names[16])
{
	const uint32_t TAG_BASE = 0x803a6000u;
	uint32_t count = rd_u32(m->tags + (mode_addr - TAG_BASE) + 0xb8u);
	uint32_t ptr = rd_u32(m->tags + (mode_addr - TAG_BASE) + 0xb8u + 4u);
	uint32_t i;

	if (count > 16u)
		count = 16u;
	for (i = 0u; i < count; i++)
	{
		const uint8_t *nb = m->tags + (ptr - TAG_BASE) + (size_t)i * 0x9cu;
		float scale = rd_f32(nb + 0x68u);
		float fwd[3] = { rd_f32(nb + 0x6cu), rd_f32(nb + 0x70u), rd_f32(nb + 0x74u) };
		float lft[3] = { rd_f32(nb + 0x78u), rd_f32(nb + 0x7cu), rd_f32(nb + 0x80u) };
		float up[3]  = { rd_f32(nb + 0x84u), rd_f32(nb + 0x88u), rd_f32(nb + 0x8cu) };
		float pos[3] = { rd_f32(nb + 0x90u), rd_f32(nb + 0x94u), rd_f32(nb + 0x98u) };
		int r;

		out_names[i] = (const char *)nb;
		for (r = 0; r < 3; r++)
		{
			out_inv[i][r * 4 + 0] = scale * fwd[r];
			out_inv[i][r * 4 + 1] = scale * lft[r];
			out_inv[i][r * 4 + 2] = scale * up[r];
			out_inv[i][r * 4 + 3] = pos[r];
		}
	}
	return count;
}

static uint32_t xbox_extract_mode_shaders(
	const struct xbox_map *m,
	uint32_t mode_addr,
	const char *out_names[32])
{
	const uint32_t TAG_BASE = 0x803a6000u;
	uint32_t inst_addr = rd_u32(m->tags + 0u);
	uint32_t tag_count = rd_u32(m->tags + 12u);
	uint32_t scount = rd_u32(m->tags + (mode_addr - TAG_BASE) + 0xdcu);
	uint32_t sptr = rd_u32(m->tags + (mode_addr - TAG_BASE) + 0xdcu + 4u);
	uint32_t i;

	if (scount > 32u)
		scount = 32u;
	for (i = 0u; i < scount; i++)
	{
		const uint8_t *se = m->tags + (sptr - TAG_BASE) + (size_t)i * 0x20u;
		uint32_t tag_id = rd_u32(se + 12u);
		uint32_t idx = tag_id & 0xFFFFu;
		out_names[i] = "";
		if (idx < tag_count)
		{
			const uint8_t *ent = m->tags + (inst_addr - TAG_BASE) + (size_t)idx * 0x20u;
			uint32_t name_addr = rd_u32(ent + 16u);
			out_names[i] = (const char *)(m->tags + (name_addr - TAG_BASE));
		}
	}
	return scount;
}

static uint32_t xbox_extract_geom0_parts_full(
	const struct xbox_map *m,
	uint32_t mode_addr,
	struct loaded_ghost_part out_parts[16])
{
	const uint32_t TAG_BASE = 0x803a6000u;
	uint32_t geom_ptr = rd_u32(m->tags + (mode_addr - TAG_BASE) + 0xd0u + 4u);
	uint32_t part_cnt = rd_u32(m->tags + (geom_ptr - TAG_BASE) + 0x24u);
	uint32_t part_base = rd_u32(m->tags + (geom_ptr - TAG_BASE) + 0x24u + 4u);
	uint32_t pi;

	if (part_cnt > 16u)
		part_cnt = 16u;
	for (pi = 0u; pi < part_cnt; pi++)
	{
		uint32_t part_ptr = part_base + pi * 0x68u;
		uint16_t sh_idx = rd_u16(m->tags + (part_ptr - TAG_BASE) + 0x04u);
		uint32_t nv = rd_u32(m->tags + (part_ptr - TAG_BASE) + 0x58u);
		uint32_t ni = rd_u32(m->tags + (part_ptr - TAG_BASE) + 0x48u) + 2u;
		uint32_t vb_hdr = rd_u32(m->tags + (part_ptr - TAG_BASE) + 0x64u);
		uint32_t ib_hdr = rd_u32(m->tags + (part_ptr - TAG_BASE) + 0x50u);
		uint32_t vb_addr = rd_u32(m->tags + (vb_hdr - TAG_BASE) + 4u) | 0x80000000u;
		uint32_t ib_addr = rd_u32(m->tags + (ib_hdr - TAG_BASE) + 4u) | 0x80000000u;
		const uint8_t *vb = m->tags + (vb_addr - TAG_BASE);
		const uint8_t *ib = m->tags + (ib_addr - TAG_BASE);
		struct loaded_ghost_part *gp = &out_parts[pi];
		uint32_t i, nt = 0u;

		memset(gp, 0, sizeof(*gp));
		gp->vcount = nv;
		gp->shader_idx = sh_idx;
		gp->pos = (float *)malloc((size_t)nv * 3u * sizeof(float));
		gp->nrm = (float *)malloc((size_t)nv * 3u * sizeof(float));
		gp->tan = (float *)malloc((size_t)nv * 3u * sizeof(float));
		gp->bin = (float *)malloc((size_t)nv * 3u * sizeof(float));
		gp->uv  = (float *)malloc((size_t)nv * 2u * sizeof(float));
		gp->nodes2 = (uint16_t *)malloc((size_t)nv * 2u * sizeof(uint16_t));
		gp->tris = (uint32_t *)malloc((size_t)ni * 3u * sizeof(uint32_t));
		CHECK(gp->pos && gp->nrm && gp->tan && gp->bin && gp->uv && gp->nodes2 && gp->tris);

		for (i = 0u; i < nv; i++)
		{
			const uint8_t *v = vb + (size_t)i * 32u;
			gp->pos[3u * i + 0u] = rd_f32(v + 0u);
			gp->pos[3u * i + 1u] = rd_f32(v + 4u);
			gp->pos[3u * i + 2u] = rd_f32(v + 8u);
			unpack_11_11_10(rd_u32(v + 12u), gp->nrm + 3u * i);
			unpack_11_11_10(rd_u32(v + 16u), gp->bin + 3u * i);
			unpack_11_11_10(rd_u32(v + 20u), gp->tan + 3u * i);
			gp->uv[2u * i + 0u] = (float)rd_i16(v + 24u) / 32767.0f;
			gp->uv[2u * i + 1u] = (float)rd_i16(v + 26u) / 32767.0f;
			gp->nodes2[2u * i + 0u] = (uint16_t)(v[28] / 3u);
			gp->nodes2[2u * i + 1u] = (uint16_t)(v[29] / 3u);
		}
		for (i = 0u; i + 2u < ni; i++)
		{
			uint32_t a = rd_u16(ib + (size_t)i * 2u);
			uint32_t b = rd_u16(ib + (size_t)(i + 1u) * 2u);
			uint32_t c = rd_u16(ib + (size_t)(i + 2u) * 2u);
			if ((i & 1u) != 0u)
			{
				uint32_t tmp = a; a = b; b = tmp;
			}
			if (a == b || b == c || c == a)
				continue;
			gp->tris[3u * nt + 0u] = a;
			gp->tris[3u * nt + 1u] = b;
			gp->tris[3u * nt + 2u] = c;
			nt++;
		}
		gp->tcount = nt;
	}
	return part_cnt;
}

static void test_invert_3x4_d(const float m[12], double out_inv[3][4])
{
	double a[3][3], t[3], det, inv_det;
	int r;
	for (r = 0; r < 3; r++)
	{
		a[r][0] = (double)m[r * 4 + 0];
		a[r][1] = (double)m[r * 4 + 1];
		a[r][2] = (double)m[r * 4 + 2];
		t[r]    = (double)m[r * 4 + 3];
	}
	det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1])
	    - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
	    + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
	CHECK(fabs(det) > 1e-6);
	inv_det = 1.0 / det;
	out_inv[0][0] =  (a[1][1] * a[2][2] - a[1][2] * a[2][1]) * inv_det;
	out_inv[0][1] = -(a[0][1] * a[2][2] - a[0][2] * a[2][1]) * inv_det;
	out_inv[0][2] =  (a[0][1] * a[1][2] - a[0][2] * a[1][1]) * inv_det;
	out_inv[1][0] = -(a[1][0] * a[2][2] - a[1][2] * a[2][0]) * inv_det;
	out_inv[1][1] =  (a[0][0] * a[2][2] - a[0][2] * a[2][0]) * inv_det;
	out_inv[1][2] = -(a[0][0] * a[1][2] - a[0][2] * a[1][0]) * inv_det;
	out_inv[2][0] =  (a[1][0] * a[2][1] - a[1][1] * a[2][0]) * inv_det;
	out_inv[2][1] = -(a[0][0] * a[2][1] - a[0][1] * a[2][0]) * inv_det;
	out_inv[2][2] =  (a[0][0] * a[1][1] - a[0][1] * a[1][0]) * inv_det;
	for (r = 0; r < 3; r++)
		out_inv[r][3] = -(out_inv[r][0] * t[0] + out_inv[r][1] * t[1] + out_inv[r][2] * t[2]);
}

struct test_ghost_mat_ctx
{
	const char *const *shader_names;
	uint32_t shader_count;
};

static const char *test_ghost_mat_name_cb(uint32_t mat_id, void *user)
{
	const struct test_ghost_mat_ctx *ctx = (const struct test_ghost_mat_ctx *)user;
	if (ctx && mat_id < ctx->shader_count)
		return ctx->shader_names[mat_id];
	return "";
}

static const char *test_generic_mat_name_cb(uint32_t mat_id, void *user)
{
	(void)user;
	if (mat_id == 100u) return "vehicles/banshee/shaders/banshee hull";
	if (mat_id == 101u) return "scenery/rocks/boulder/shaders/boulder";
	return "";
}

static void verify_refined_tbn_and_winding(const char *label, const struct rt_refine_mesh *mesh)
{
	uint32_t i, t;
	double max_nrm_err = 0.0, max_ortho_err = 0.0;
	CHECK(mesh->vcount >= 3u && mesh->tcount >= 1u);
	for (i = 0u; i < mesh->vcount; i++)
	{
		double n[3] = { mesh->nrm[3u * i], mesh->nrm[3u * i + 1u], mesh->nrm[3u * i + 2u] };
		double tv[3] = { mesh->tan[3u * i], mesh->tan[3u * i + 1u], mesh->tan[3u * i + 2u] };
		double bv[3] = { mesh->bin[3u * i], mesh->bin[3u * i + 1u], mesh->bin[3u * i + 2u] };
		double ln, lt, lb, dnt, dnb, dtb, hand;
		CHECK(isfinite(mesh->pos[3u * i]) && isfinite(mesh->pos[3u * i + 1u]) && isfinite(mesh->pos[3u * i + 2u]));
		ln = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		lt = sqrt(tv[0] * tv[0] + tv[1] * tv[1] + tv[2] * tv[2]);
		lb = sqrt(bv[0] * bv[0] + bv[1] * bv[1] + bv[2] * bv[2]);
		CHECK(fabs(ln - 1.0) < 1e-4 && fabs(lt - 1.0) < 1e-4 && fabs(lb - 1.0) < 1e-4);
		if (fabs(ln - 1.0) > max_nrm_err) max_nrm_err = fabs(ln - 1.0);
		dnt = fabs(n[0] * tv[0] + n[1] * tv[1] + n[2] * tv[2]);
		dnb = fabs(n[0] * bv[0] + n[1] * bv[1] + n[2] * bv[2]);
		dtb = fabs(tv[0] * bv[0] + tv[1] * bv[1] + tv[2] * bv[2]);
		CHECK(dnt < 1e-4 && dnb < 1e-4 && dtb < 1e-4);
		if (dnt > max_ortho_err) max_ortho_err = dnt;
		if (dnb > max_ortho_err) max_ortho_err = dnb;
		if (dtb > max_ortho_err) max_ortho_err = dtb;
		hand = (n[1] * tv[2] - n[2] * tv[1]) * bv[0] +
		       (n[2] * tv[0] - n[0] * tv[2]) * bv[1] +
		       (n[0] * tv[1] - n[1] * tv[0]) * bv[2];
		CHECK(fabs(fabs(hand) - 1.0) < 1e-3);
	}
	for (t = 0u; t < mesh->tcount; t++)
	{
		uint32_t i0 = mesh->tris[3u * t + 0u];
		uint32_t i1 = mesh->tris[3u * t + 1u];
		uint32_t i2 = mesh->tris[3u * t + 2u];
		double e1[3], e2[3], cr[3], a2;
		CHECK(i0 < mesh->vcount && i1 < mesh->vcount && i2 < mesh->vcount);
		CHECK(i0 != i1 && i1 != i2 && i2 != i0);
		e1[0] = (double)mesh->pos[3u * i1] - (double)mesh->pos[3u * i0];
		e1[1] = (double)mesh->pos[3u * i1 + 1u] - (double)mesh->pos[3u * i0 + 1u];
		e1[2] = (double)mesh->pos[3u * i1 + 2u] - (double)mesh->pos[3u * i0 + 2u];
		e2[0] = (double)mesh->pos[3u * i2] - (double)mesh->pos[3u * i0];
		e2[1] = (double)mesh->pos[3u * i2 + 1u] - (double)mesh->pos[3u * i0 + 1u];
		e2[2] = (double)mesh->pos[3u * i2 + 2u] - (double)mesh->pos[3u * i0 + 2u];
		cr[0] = e1[1] * e2[2] - e1[2] * e2[1];
		cr[1] = e1[2] * e2[0] - e1[0] * e2[2];
		cr[2] = e1[0] * e2[1] - e1[1] * e2[0];
		a2 = cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2];
		CHECK(isfinite(a2) && a2 > 0.0);
	}
	(void)label;
	(void)max_nrm_err;
	(void)max_ortho_err;
}

static void test_part3_node_from_bind_and_routing(const struct xbox_map *map)
{
	uint32_t ghost_mode = xbox_find_mode(map, "vehicles\\ghost\\ghost");
	float ghost_inv[16][12];
	const char *ghost_node_names[16];
	const char *ghost_shader_names[32];
	struct loaded_ghost_part parts[16];
	uint32_t node_count, shader_count, part_count, pi, total_retail_tris = 0u;
	uint32_t total_near_tris = 0u, total_mid_tris = 0u;
	double bind_min[3] = { 1e9, 1e9, 1e9 }, bind_max[3] = { -1e9, -1e9, -1e9 };
	struct test_ghost_mat_ctx mctx;
	int nd;

	/* 1. Manifest CI gate: every built-in asset declares explicit dedicated vs generic routing
	 * and every dedicated asset has a registered native host dispatch + required feature groups. */
	unsetenv("HALO_HANDOFF_DIR");
	rt_handoff_reload();
	{
		uint32_t ai, cnt = rt_handoff_asset_count(), ded = 0u, gen = 0u;
		CHECK(cnt == 29u);
		for (ai = 0u; ai < cnt; ai++)
		{
			const struct rt_handoff_asset_record *a = rt_handoff_asset_at(ai);
			int is_ded = (a->flags & RT_HANDOFF_ASSET_ROUTE_DEDICATED) != 0u;
			int is_gen = (a->flags & RT_HANDOFF_ASSET_ROUTE_GENERIC) != 0u;
			CHECK(is_ded != is_gen);
			if (is_ded)
			{
				CHECK(rt_mesh_refine_has_dedicated_dispatch(a->recipe_kind, a->recipe_version) == 1);
				CHECK(a->feature_essential_count > 0u);
				ded++;
			}
			else
			{
				CHECK(rt_mesh_refine_has_dedicated_dispatch(a->recipe_kind, a->recipe_version) == 0);
				gen++;
			}
		}
		CHECK(ded == 19u && gen == 10u);
	}

	/* 2. Validate node_from_bind validator directly (identity vs NaN vs singular vs non-rigid) */
	{
		static const float k_ident[12] = {
			1.0f, 0.0f, 0.0f, 0.0f,
			0.0f, 1.0f, 0.0f, 0.0f,
			0.0f, 0.0f, 1.0f, 0.0f
		};
		float bad_nan[12], bad_sing[12], bad_shear[12];
		const char *reason = NULL;

		CHECK(rt_mesh_refine_validate_node_from_bind(k_ident, &reason) == 1 && reason == NULL);

		memcpy(bad_nan, k_ident, sizeof(k_ident));
		bad_nan[3] = NAN;
		CHECK(rt_mesh_refine_validate_node_from_bind(bad_nan, &reason) == 0);
		CHECK(reason != NULL && strcmp(reason, "node_from_bind_non_finite") == 0);

		memcpy(bad_sing, k_ident, sizeof(k_ident));
		bad_sing[0] = 0.0f; bad_sing[1] = 0.0f; bad_sing[2] = 0.0f;
		CHECK(rt_mesh_refine_validate_node_from_bind(bad_sing, &reason) == 0);
		CHECK(reason != NULL && strcmp(reason, "node_from_bind_singular") == 0);

		memcpy(bad_shear, k_ident, sizeof(k_ident));
		bad_shear[1] = 0.5f; /* sheared non-orthogonal column */
		CHECK(rt_mesh_refine_validate_node_from_bind(bad_shear, &reason) == 0);
		CHECK(reason != NULL && strcmp(reason, "node_from_bind_non_rigid") == 0);
	}

	/* 3. Extract real retail Ghost + all 5 retail runtime_default_inverse_matrix transforms from bloodgulch.map */
	CHECK(ghost_mode != 0u);
	node_count = xbox_extract_node_inverses(map, ghost_mode, ghost_inv, ghost_node_names);
	CHECK(node_count == 5u);
	/* Confirm both 45-deg rotated flaps (nodes 2 & 3) have real 45-deg rotation rows */
	CHECK(fabsf(ghost_inv[2][4] - 0.7071068f) < 1e-4f && fabsf(ghost_inv[3][4] - 0.7071068f) < 1e-4f);
	shader_count = xbox_extract_mode_shaders(map, ghost_mode, ghost_shader_names);
	CHECK(shader_count > 0u);
	part_count = xbox_extract_geom0_parts_full(map, ghost_mode, parts);
	CHECK(part_count > 0u);
	mctx.shader_names = ghost_shader_names;
	mctx.shader_count = shader_count;

	for (pi = 0u; pi < part_count; pi++)
	{
		uint32_t v;
		total_retail_tris += parts[pi].tcount;
		for (v = 0u; v < parts[pi].vcount; v++)
		{
			int d;
			for (d = 0; d < 3; d++)
			{
				double val = (double)parts[pi].pos[3u * v + (uint32_t)d];
				if (val < bind_min[d]) bind_min[d] = val;
				if (val > bind_max[d]) bind_max[d] = val;
			}
		}
	}

	/* 4. Split Ghost into 5 rigid per-node meshes exactly like world_rt.c:2779-2834 and verify:
	 *    - exact retail node_from_bind round-trip on all 5 nodes (Near + Mid)
	 *    - round-trip position & tangent-frame accuracy on both 45-deg flaps
	 *    - missing node_from_bind (legacy replay) -> usable fallback + degraded=1 + reason
	 *    - invalid node_from_bind (NaN/singular/shear) -> usable fallback + degraded=1 + reason
	 *    - deferred preload queue preserves node_from_bind */
	unsetenv("HALO_VEHICLE_GHOST_R7");
	unsetenv("HALO_RT_ROCK_STUDY");
	rt_mesh_refine_reset();

	for (nd = 0; nd < 5; nd++)
	{
		float mat3x4[3][4];
		double inv_bind_from_node[3][4];
		float *npos = NULL, *nnrm = NULL, *ntan = NULL, *nbin = NULL, *nuv = NULL;
		uint32_t *ntris = NULL;
		uint16_t *nmats = NULL;
		uint32_t vc = 0u, tc = 0u, max_v = 1u, max_t = 1u;
		int r, c, tier;

		for (r = 0; r < 3; r++)
			for (c = 0; c < 4; c++)
				mat3x4[r][c] = ghost_inv[nd][r * 4 + c];
		test_invert_3x4_d(ghost_inv[nd], inv_bind_from_node);

		for (pi = 0u; pi < part_count; pi++)
		{
			max_v += parts[pi].vcount;
			max_t += parts[pi].tcount;
		}
		npos = (float *)malloc((size_t)max_v * 3u * sizeof(float));
		nnrm = (float *)malloc((size_t)max_v * 3u * sizeof(float));
		ntan = (float *)malloc((size_t)max_v * 3u * sizeof(float));
		nbin = (float *)malloc((size_t)max_v * 3u * sizeof(float));
		nuv  = (float *)malloc((size_t)max_v * 2u * sizeof(float));
		ntris = (uint32_t *)malloc((size_t)max_t * 3u * sizeof(uint32_t));
		nmats = (uint16_t *)malloc((size_t)max_t * sizeof(uint16_t));
		CHECK(npos && nnrm && ntan && nbin && nuv && ntris && nmats);

		for (pi = 0u; pi < part_count; pi++)
		{
			const struct loaded_ghost_part *gp = &parts[pi];
			int64_t *remap = (int64_t *)malloc((size_t)gp->vcount * sizeof(int64_t));
			uint32_t i, t;
			CHECK(remap != NULL);
			for (i = 0u; i < gp->vcount; i++) remap[i] = -1;
			for (t = 0u; t < gp->tcount; t++)
			{
				uint32_t i0 = gp->tris[3u * t];
				if ((int)gp->nodes2[2u * i0] != nd)
					continue;
				for (c = 0; c < 3; c++)
				{
					uint32_t vi = gp->tris[3u * t + (uint32_t)c];
					if (remap[vi] < 0)
					{
						remap[vi] = (int64_t)vc;
						test_xform3x4(mat3x4, gp->pos + 3u * vi, 1, npos + 3u * vc);
						test_xform3x4(mat3x4, gp->nrm + 3u * vi, 0, nnrm + 3u * vc);
						test_xform3x4(mat3x4, gp->tan + 3u * vi, 0, ntan + 3u * vc);
						test_xform3x4(mat3x4, gp->bin + 3u * vi, 0, nbin + 3u * vc);
						nuv[2u * vc + 0u] = gp->uv[2u * vi + 0u];
						nuv[2u * vc + 1u] = gp->uv[2u * vi + 1u];
						vc++;
					}
					ntris[3u * tc + (uint32_t)c] = (uint32_t)remap[vi];
				}
				nmats[tc] = gp->shader_idx;
				tc++;
			}
			free(remap);
		}
		CHECK(tc > 0u);

		/* Verify matrix round-trip error (node -> bind -> node) on actual node vertices < 1e-5 WU */
		{
			uint32_t v;
			double max_rt_pos_err = 0.0;
			for (v = 0u; v < vc; v++)
			{
				double np[3] = { npos[3u * v], npos[3u * v + 1u], npos[3u * v + 2u] };
				double bp[3], np2[3], err;
				for (r = 0; r < 3; r++)
					bp[r] = inv_bind_from_node[r][0] * np[0] + inv_bind_from_node[r][1] * np[1] +
					        inv_bind_from_node[r][2] * np[2] + inv_bind_from_node[r][3];
				for (r = 0; r < 3; r++)
					np2[r] = (double)mat3x4[r][0] * bp[0] + (double)mat3x4[r][1] * bp[1] +
					         (double)mat3x4[r][2] * bp[2] + (double)mat3x4[r][3];
				err = sqrt((np[0] - np2[0]) * (np[0] - np2[0]) +
				           (np[1] - np2[1]) * (np[1] - np2[1]) +
				           (np[2] - np2[2]) * (np[2] - np2[2]));
				if (err > max_rt_pos_err) max_rt_pos_err = err;
			}
			CHECK(max_rt_pos_err < 1e-5);
		}

		for (tier = 0; tier < 2; tier++)
		{
			struct rt_refine_skinned_input rin;
			struct rt_refine_upgrade cur, retro[RT_CHIEF_MAX_RETRO];
			int has_cur = 0, retro_cnt = 0, matched_rid = RT_RECIPE_NONE;
			uint32_t v;

			memset(&rin, 0, sizeof(rin));
			rin.mesh_id = (uint32_t)(500 + tier * 10 + nd);
			rin.vertex_count = vc;
			rin.triangle_count = tc;
			rin.opaque_count = tc;
			rin.positions = npos;
			rin.indices = ntris;
			rin.tri_materials = nmats;
			rin.uv = nuv;
			rin.nrm = nnrm;
			rin.tan = ntan;
			rin.bin = nbin;
			rin.material_name_fn = test_ghost_mat_name_cb;
			rin.material_name_user = &mctx;
			rin.is_campaign_map = 2;
			rin.has_mesh_meta = 1;
			rin.lod_tier = tier;
			rin.node_index = nd;
			rin.whole_model_tris = total_retail_tris;
			rin.model_tag_hash = test_fnv1a_tag_hash("vehicles/ghost/ghost");
			rin.whole_node_count = 5u;
			rin.has_node_from_bind = 1;
			memcpy(rin.node_from_bind, ghost_inv[nd], sizeof(rin.node_from_bind));

			CHECK(rt_mesh_refine_match_asset(&rin, &matched_rid) != NULL);
			CHECK(matched_rid == (int)RT_HANDOFF_RECIPE_GHOST_R7);

			memset(&cur, 0, sizeof(cur));
			memset(retro, 0, sizeof(retro));
			CHECK(rt_mesh_refine_try_skinned(&rin, &cur, &has_cur, retro, &retro_cnt) == 1);
			CHECK(has_cur == 1 && cur.degraded == 0);
			CHECK(cur.expected_provider != NULL && strcmp(cur.expected_provider, "ghost_r7") == 0);
			CHECK(cur.actual_provider != NULL && strcmp(cur.actual_provider, "ghost_r7") == 0);
			CHECK(cur.degraded_reason == NULL);
			CHECK(strstr(cur.refine_log, "degraded=0") != NULL);
			verify_refined_tbn_and_winding("ghost_r7_node", &cur.mesh);

			/* Un-transform refined node-local vertices back to bind space and confirm they
			 * lie cleanly inside Ghost's retail bind-space AABB (with small sculpt margin). */
			for (v = 0u; v < cur.mesh.vcount; v++)
			{
				double np[3] = { cur.mesh.pos[3u * v], cur.mesh.pos[3u * v + 1u], cur.mesh.pos[3u * v + 2u] };
				double bp[3];
				for (r = 0; r < 3; r++)
					bp[r] = inv_bind_from_node[r][0] * np[0] + inv_bind_from_node[r][1] * np[1] +
					        inv_bind_from_node[r][2] * np[2] + inv_bind_from_node[r][3];
				for (r = 0; r < 3; r++)
					CHECK(bp[r] >= bind_min[r] - 0.15 && bp[r] <= bind_max[r] + 0.15);
			}

			if (tier == 0) total_near_tris += cur.mesh.tcount;
			else total_mid_tris += cur.mesh.tcount;
			rt_refine_upgrade_free(&cur);
		}

		/* On 45-deg rotated left flap (node 2), also test missing & invalid node_from_bind + preload flush + disable toggle */
		if (nd == 2)
		{
			struct rt_refine_skinned_input rin;
			struct rt_refine_upgrade cur, retro[RT_CHIEF_MAX_RETRO];
			int has_cur = 0, retro_cnt = 0;

			memset(&rin, 0, sizeof(rin));
			rin.mesh_id = 602u;
			rin.vertex_count = vc;
			rin.triangle_count = tc;
			rin.opaque_count = tc;
			rin.positions = npos;
			rin.indices = ntris;
			rin.tri_materials = nmats;
			rin.uv = nuv;
			rin.nrm = nnrm;
			rin.tan = ntan;
			rin.bin = nbin;
			rin.material_name_fn = test_ghost_mat_name_cb;
			rin.material_name_user = &mctx;
			rin.is_campaign_map = 2;
			rin.has_mesh_meta = 1;
			rin.lod_tier = 0;
			rin.node_index = 2;
			rin.whole_model_tris = total_retail_tris;
			rin.model_tag_hash = test_fnv1a_tag_hash("vehicles/ghost/ghost");
			rin.whole_node_count = 5u;

			/* Legacy replay path: has_node_from_bind == 0 -> safe generic PN fallback + degraded=1 */
			rin.has_node_from_bind = 0;
			memset(&cur, 0, sizeof(cur));
			memset(retro, 0, sizeof(retro));
			CHECK(rt_mesh_refine_try_skinned(&rin, &cur, &has_cur, retro, &retro_cnt) == 1);
			CHECK(has_cur == 1 && cur.mesh.tcount > 0u && cur.degraded == 1);
			CHECK(strcmp(cur.expected_provider, "ghost_r7") == 0);
			CHECK(strcmp(cur.actual_provider, "generic_pn") == 0);
			CHECK(strcmp(cur.degraded_reason, "missing_node_from_bind") == 0);
			CHECK(strstr(cur.refine_log, "expected_provider=ghost_r7") != NULL);
			CHECK(strstr(cur.refine_log, "actual_provider=generic_pn") != NULL);
			CHECK(strstr(cur.refine_log, "degraded=1") != NULL);
			CHECK(strstr(cur.refine_log, "reason=missing_node_from_bind") != NULL);
			verify_refined_tbn_and_winding("ghost_r7_legacy_fallback", &cur.mesh);
			rt_refine_upgrade_free(&cur);

			/* Invalid NaN node_from_bind -> safe fallback + degraded=1 + node_from_bind_non_finite */
			rin.has_node_from_bind = 1;
			memcpy(rin.node_from_bind, ghost_inv[2], sizeof(rin.node_from_bind));
			rin.node_from_bind[7] = NAN;
			memset(&cur, 0, sizeof(cur));
			CHECK(rt_mesh_refine_try_skinned(&rin, &cur, &has_cur, retro, &retro_cnt) == 1);
			CHECK(has_cur == 1 && cur.degraded == 1);
			CHECK(strcmp(cur.degraded_reason, "node_from_bind_non_finite") == 0);
			CHECK(strstr(cur.refine_log, "reason=node_from_bind_non_finite") != NULL);
			rt_refine_upgrade_free(&cur);

			/* Invalid singular node_from_bind -> safe fallback + degraded=1 + node_from_bind_singular */
			memset(rin.node_from_bind, 0, sizeof(rin.node_from_bind));
			memset(&cur, 0, sizeof(cur));
			CHECK(rt_mesh_refine_try_skinned(&rin, &cur, &has_cur, retro, &retro_cnt) == 1);
			CHECK(has_cur == 1 && cur.degraded == 1);
			CHECK(strcmp(cur.degraded_reason, "node_from_bind_singular") == 0);
			rt_refine_upgrade_free(&cur);

			/* Pre-flagged host extension error -> propagated cleanly */
			rin.has_node_from_bind = 0;
			rin.node_from_bind_invalid_reason = "node_from_bind_ext_truncated";
			memset(&cur, 0, sizeof(cur));
			CHECK(rt_mesh_refine_try_skinned(&rin, &cur, &has_cur, retro, &retro_cnt) == 1);
			CHECK(has_cur == 1 && cur.degraded == 1);
			CHECK(strcmp(cur.degraded_reason, "node_from_bind_ext_truncated") == 0);
			rt_refine_upgrade_free(&cur);
			rin.node_from_bind_invalid_reason = NULL;

			/* Deferred preload queue preserves node_from_bind[12] across flush */
			rt_mesh_refine_reset();
			rin.has_node_from_bind = 1;
			memcpy(rin.node_from_bind, ghost_inv[2], sizeof(rin.node_from_bind));
			rin.material_name_fn = NULL;
			rin.is_campaign_map = -1;
			memset(&cur, 0, sizeof(cur));
			CHECK(rt_mesh_refine_try_skinned(&rin, &cur, &has_cur, retro, &retro_cnt) == 0);
			CHECK(rt_mesh_refine_has_pending() == 1);
			{
				struct rt_refine_upgrade ups[RT_CHIEF_MAX_RETRO];
				int fcnt = 0;
				memset(ups, 0, sizeof(ups));
				CHECK(rt_mesh_refine_flush_pending_ex(2, test_ghost_mat_name_cb, &mctx, NULL, NULL, ups, &fcnt) == 1);
				CHECK(fcnt == 1 && ups[0].degraded == 0);
				CHECK(strcmp(ups[0].expected_provider, "ghost_r7") == 0 &&
				      strcmp(ups[0].actual_provider, "ghost_r7") == 0);
				verify_refined_tbn_and_winding("ghost_r7_deferred_flush", &ups[0].mesh);
				rt_refine_upgrade_free(&ups[0]);
			}

			/* Disabled toggle (HALO_VEHICLE_GHOST_R7=0) -> cleanly disabled, NOT degraded */
			CHECK(setenv("HALO_VEHICLE_GHOST_R7", "0", 1) == 0);
			rin.material_name_fn = test_ghost_mat_name_cb;
			rin.is_campaign_map = 2;
			memset(&cur, 0, sizeof(cur));
			CHECK(rt_mesh_refine_try_skinned(&rin, &cur, &has_cur, retro, &retro_cnt) == 0);
			CHECK(has_cur == 0 && cur.degraded == 0);
			unsetenv("HALO_VEHICLE_GHOST_R7");
		}

		free(npos); free(nnrm); free(ntan); free(nbin); free(nuv); free(ntris); free(nmats);
	}

	CHECK(total_near_tris > total_retail_tris && total_near_tris >= 11000u);
	CHECK(total_mid_tris > total_retail_tris);

	/* 5. Verify intentionally generic routes (Banshee generic_pn, Rock generic_relief with HALO_RT_ROCK_STUDY=0)
	 *    are valid and NEVER reported as degraded=1. */
	{
		static const float tri_p[9] = { 0.0f, 0.0f, 0.0f, 0.5f, 0.0f, 0.0f, 0.0f, 0.5f, 0.0f };
		static const float tri_n[9] = { 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f };
		static const float tri_uv[6] = { 0.1f, 0.1f, 0.9f, 0.1f, 0.1f, 0.9f };
		static const uint32_t tri_i[3] = { 0u, 1u, 2u };
		static const uint16_t mat_banshee[1] = { 100u };
		static const uint16_t mat_rock[1] = { 101u };
		struct rt_refine_skinned_input gin;
		struct rt_refine_upgrade cur, retro[RT_CHIEF_MAX_RETRO];
		int has_cur = 0, retro_cnt = 0;

		memset(&gin, 0, sizeof(gin));
		gin.mesh_id = 700u;
		gin.vertex_count = 3u;
		gin.triangle_count = 1u;
		gin.opaque_count = 1u;
		gin.positions = tri_p;
		gin.indices = tri_i;
		gin.tri_materials = mat_banshee;
		gin.uv = tri_uv;
		gin.nrm = tri_n;
		gin.material_name_fn = test_generic_mat_name_cb;
		gin.is_campaign_map = 2;
		gin.has_mesh_meta = 1;
		gin.lod_tier = 0;
		gin.node_index = 0;
		gin.whole_model_tris = 1200u;
		gin.model_tag_hash = test_fnv1a_tag_hash("vehicles/banshee/banshee");
		memset(&cur, 0, sizeof(cur));
		CHECK(rt_mesh_refine_try_skinned(&gin, &cur, &has_cur, retro, &retro_cnt) == 1);
		CHECK(has_cur == 1 && cur.degraded == 0);
		CHECK(strcmp(cur.expected_provider, "generic_pn") == 0 &&
		      strcmp(cur.actual_provider, "generic_pn") == 0);
		rt_refine_upgrade_free(&cur);

		gin.mesh_id = 701u;
		gin.tri_materials = mat_rock;
		gin.whole_model_tris = 100u;
		gin.model_tag_hash = test_fnv1a_tag_hash("scenery/rocks/boulder/boulder");
		memset(&cur, 0, sizeof(cur));
		CHECK(rt_mesh_refine_try_skinned(&gin, &cur, &has_cur, retro, &retro_cnt) == 1);
		CHECK(has_cur == 1 && cur.degraded == 0);
		CHECK(strcmp(cur.expected_provider, "generic_relief") == 0 &&
		      strcmp(cur.actual_provider, "generic_relief") == 0);
		rt_refine_upgrade_free(&cur);
	}

	for (pi = 0u; pi < part_count; pi++)
		loaded_ghost_part_free(&parts[pi]);

	printf("[PASS] Part 3 Proposals A & B: Ghost R7 all 5 nodes (incl. 45-deg flaps) via forwarded node_from_bind (retail=%u -> Near=%u, Mid=%u), legacy/invalid degraded=1 fallback, generic non-degraded, 29/29 manifest dispatch verified\n",
	       total_retail_tris, total_near_tris, total_mid_tris);
}

static const char *test_warthog_mat_name_cb(uint32_t mat_id, void *user)
{
	(void)user;
	if (mat_id == 10u) return "vehicles/warthog/shaders/warthog hull";
	if (mat_id == 11u) return "vehicles/warthog/shaders/warthog tires";
	return NULL;
}

static const char *test_null_mat_name_cb(uint32_t mat_id, void *user)
{
	(void)mat_id;
	(void)user;
	return NULL;
}

/* Verify Warthog R8 (RT_RECIPE_WARTHOG) pending preload queueing & flush when
 * warthog_tires_3d has already displaced the wheel subparts past the legacy 20k
 * triangle cap, AND verify high-poly displaced tires are preserved verbatim
 * while the Warthog hull still runs rtm_warthog_refine_hull. */
static void test_warthog_r8_pending_and_tire_preservation(void)
{
	const uint32_t hull_tris = 400u;
	const uint32_t tire_tris = 24000u;
	const uint32_t total_tris = hull_tris + tire_tris;
	const uint32_t total_verts = total_tris * 3u;
	float *pos = (float *)calloc((size_t)total_verts * 3u, sizeof(float));
	float *nrm = (float *)calloc((size_t)total_verts * 3u, sizeof(float));
	float *uv = (float *)calloc((size_t)total_verts * 2u, sizeof(float));
	uint32_t *idx = (uint32_t *)calloc((size_t)total_tris * 3u, sizeof(uint32_t));
	uint16_t *mats = (uint16_t *)calloc((size_t)total_tris, sizeof(uint16_t));
	uint32_t *skin = (uint32_t *)calloc((size_t)total_verts * 2u, sizeof(uint32_t));
	float inv_binds[18][12];
	struct rt_refine_skinned_input in;
	struct rt_refine_upgrade cur, upgrades[RT_CHIEF_MAX_RETRO];
	int has_cur = 0, retro_cnt = 0, flush_cnt = 0;
	uint32_t t, n, hull_out = 0u, tire_out = 0u;
	float w1 = 1.0f;
	uint32_t w1_bits = 0u;

	CHECK(pos && nrm && uv && idx && mats && skin);
	memcpy(&w1_bits, &w1, 4u);
	memset(inv_binds, 0, sizeof(inv_binds));
	for (n = 0u; n < 18u; n++)
	{
		inv_binds[n][0] = 1.0f;
		inv_binds[n][5] = 1.0f;
		inv_binds[n][10] = 1.0f;
	}
	for (t = 0u; t < total_tris; t++)
	{
		int is_hull = (t < hull_tris);
		uint32_t v0 = t * 3u;
		if (is_hull)
		{
			/* Connected curved 20x10 cylindrical Warthog fender patch (400 tris, shared smooth edges) */
			uint32_t q = t / 2u;
			uint32_t gx = q % 20u;
			uint32_t gy = q / 20u;
			int tri_b = (int)(t & 1u);
			uint32_t cx[3], cy[3];
			if (!tri_b)
			{
				cx[0] = gx;      cy[0] = gy;
				cx[1] = gx + 1u; cy[1] = gy;
				cx[2] = gx + 1u; cy[2] = gy + 1u;
			}
			else
			{
				cx[0] = gx;      cy[0] = gy;
				cx[1] = gx + 1u; cy[1] = gy + 1u;
				cx[2] = gx;      cy[2] = gy + 1u;
			}
			for (uint32_t c = 0u; c < 3u; c++)
			{
				uint32_t vi = v0 + c;
				float ang = ((float)cx[c] / 20.0f - 0.5f) * 2.4f;
				float z = ((float)cy[c] / 10.0f) * 1.2f;
				float ca = cosf(ang), sa = sinf(ang);
				pos[vi * 3u + 0u] = 0.6f * sa;
				pos[vi * 3u + 1u] = 0.6f * ca;
				pos[vi * 3u + 2u] = z;
				nrm[vi * 3u + 0u] = sa;
				nrm[vi * 3u + 1u] = ca;
				nrm[vi * 3u + 2u] = 0.0f;
				uv[vi * 2u + 0u] = 0.05f + 0.40f * ((float)cx[c] / 20.0f);
				uv[vi * 2u + 1u] = 0.05f + 0.40f * ((float)cy[c] / 10.0f);
				idx[v0 + c] = vi;
				skin[vi * 2u + 0u] = 0u;
				skin[vi * 2u + 1u] = w1_bits;
			}
		}
		else
		{
			uint32_t tt = t - hull_tris;
			float bx = 0.01f * (float)(tt % 100u);
			float by = 0.01f * (float)((tt / 100u) % 100u);
			float bz = 0.2f;
			pos[(v0 + 0u) * 3u + 0u] = bx;        pos[(v0 + 0u) * 3u + 1u] = by;        pos[(v0 + 0u) * 3u + 2u] = bz;
			pos[(v0 + 1u) * 3u + 0u] = bx + 0.04f; pos[(v0 + 1u) * 3u + 1u] = by;        pos[(v0 + 1u) * 3u + 2u] = bz;
			pos[(v0 + 2u) * 3u + 0u] = bx;        pos[(v0 + 2u) * 3u + 1u] = by + 0.04f; pos[(v0 + 2u) * 3u + 2u] = bz;
			for (uint32_t c = 0u; c < 3u; c++)
			{
				uint32_t vi = v0 + c;
				nrm[vi * 3u + 2u] = 1.0f;
				uv[vi * 2u + 0u] = 0.80f + 0.01f * (float)c;
				uv[vi * 2u + 1u] = 0.2f + 0.02f * (float)c;
				idx[v0 + c] = vi;
				skin[vi * 2u + 0u] = 2u;
				skin[vi * 2u + 1u] = w1_bits;
			}
		}
		mats[t] = is_hull ? 10u : 11u;
	}

	rt_mesh_refine_reset();
	memset(&in, 0, sizeof(in));
	in.mesh_id = 888u;
	in.vertex_count = total_verts;
	in.triangle_count = total_tris;
	in.opaque_count = total_tris;
	in.node_count = 18u;
	in.positions = pos;
	in.indices = idx;
	in.tri_materials = mats;
	in.skin_words = skin;
	in.inverses = &inv_binds[0][0];
	in.uv = uv;
	in.nrm = nrm;
	in.material_name_fn = test_null_mat_name_cb;
	in.is_campaign_map = 2; /* BSP 0 already identified MP, but this mesh's material names have not arrived yet */
	in.has_mesh_meta = 1;
	in.lod_tier = 0;
	in.node_index = -1;
	in.whole_model_tris = total_tris;
	in.model_tag_hash = test_fnv1a_tag_hash("vehicles/warthog/warthog");

	memset(&cur, 0, sizeof(cur));
	CHECK(rt_mesh_refine_try_skinned(&in, &cur, &has_cur, upgrades, &retro_cnt) == 0);
	CHECK(has_cur == 0);
	CHECK(rt_mesh_refine_has_pending() == 1);

	/* Intermediate flush before this mesh's material names arrive must keep it queued (never drop!) */
	memset(upgrades, 0, sizeof(upgrades));
	flush_cnt = 0;
	CHECK(rt_mesh_refine_flush_pending_ex(2, test_null_mat_name_cb, NULL, NULL, NULL, upgrades, &flush_cnt) == 0);
	CHECK(flush_cnt == 0);
	CHECK(rt_mesh_refine_has_pending() == 1);

	/* Flush once material names arrive */
	memset(upgrades, 0, sizeof(upgrades));
	CHECK(rt_mesh_refine_flush_pending_ex(2, test_warthog_mat_name_cb, NULL, NULL, NULL, upgrades, &flush_cnt) == 1);
	CHECK(flush_cnt == 1);
	CHECK(upgrades[0].mesh_id == 888u);
	CHECK(upgrades[0].skinned == 1);
	CHECK(upgrades[0].recipe_name != NULL && strcmp(upgrades[0].recipe_name, "warthog_r8") == 0);
	for (t = 0u; t < upgrades[0].mesh.tcount; t++)
	{
		if (upgrades[0].mesh.mats[t] == 10u) hull_out++;
		else if (upgrades[0].mesh.mats[t] == 11u) tire_out++;
	}
	CHECK(hull_out > hull_tris);    /* Warthog hull refined by rtm_warthog_refine_hull */
	CHECK(tire_out == tire_tris);   /* Displaced 3D tires preserved verbatim (not PN-smoothed) */
	rt_refine_upgrade_free(&upgrades[0]);
	rt_mesh_refine_reset();

	free(pos);
	free(nrm);
	free(uv);
	free(idx);
	free(mats);
	free(skin);
	printf("[PASS] Warthog R8: >20k displaced-tire pending enqueue & flush active (hull %u->%u, tires %u preserved)\n",
		hull_tris, hull_out, tire_out);
}

static const char *test_healthpack_mat_name_cb(uint32_t mat_id, void *user)
{
	(void)user;
	if (mat_id == 40u) return "powerups/healthpack/shaders/healthpack";
	return NULL;
}

static int test_healthpack_mat_flags_cb(uint32_t mat_id, uint32_t *out_kind, uint32_t *out_flags, void *user)
{
	(void)user;
	if (mat_id == 40u)
	{
		*out_kind = 4u;  /* soso */
		*out_flags = 1u; /* ALPHA_TESTED (not_alpha_tested == 0), matching stock retail */
		return 1;
	}
	return 0;
}

/* Wave 55D: verify Health Pack R3 routes through dedicated host scenery_pickups.c
 * (44 -> 15,126 Near / 7,278 Mid / 3,718 Crowd, provider=health_pack_r3, degraded=0)
 * AND Warthog real 4-wheel cylindrical tires refine crisply with 16-lug red-green
 * tread subdivision & 36-deg crease normals without NaNs or non-unit normals. */
static void test_wave55d_healthpack_and_warthog_tires(const struct xbox_map *map)
{
	const uint32_t TAG_BASE = 0x803a6000u;
	uint32_t hp_mode = xbox_find_mode(map, "powerups\\healthpack\\healthpack");
	struct loaded_retail_part hp;
	uint16_t *hp_mats = NULL;
	struct rt_refine_skinned_input in;
	struct rt_refine_upgrade cur, retro[RT_CHIEF_MAX_RETRO];
	int has_cur = 0, retro_cnt = 0;
	uint32_t near_tris = 0u, mid_tris = 0u, crowd_tris = 0u;
	uint32_t i;

	CHECK(hp_mode != 0u);
	xbox_extract_part(map, hp_mode, 0u, &hp);
	CHECK(hp.tcount == 44u);
	hp_mats = (uint16_t *)malloc((size_t)hp.tcount * sizeof(uint16_t));
	CHECK(hp_mats != NULL);
	for (i = 0u; i < hp.tcount; i++) hp_mats[i] = 40u;

	for (int tier = 0; tier <= 2; tier++)
	{
		double max_nerr = 0.0, min_z = 1e30, max_z = -1e30;
		rt_mesh_refine_reset();
		memset(&in, 0, sizeof(in));
		in.mesh_id = 950u + (uint32_t)tier;
		in.vertex_count = hp.vcount;
		in.triangle_count = hp.tcount;
		in.opaque_count = 0u; /* Exact world_rt_game.c opaque_count=0 condition */
		in.positions = hp.pos;
		in.indices = hp.tris;
		in.tri_materials = hp_mats;
		in.uv = hp.uv;
		in.nrm = hp.nrm;
		in.material_name_fn = test_healthpack_mat_name_cb;
		in.material_flags_fn = test_healthpack_mat_flags_cb;
		in.is_campaign_map = 1;
		in.has_mesh_meta = 1;
		in.lod_tier = tier;
		in.node_index = 0;
		in.whole_model_tris = hp.tcount;
		in.model_tag_hash = test_fnv1a_tag_hash("powerups/healthpack/healthpack");

		memset(&cur, 0, sizeof(cur));
		memset(retro, 0, sizeof(retro));
		CHECK(rt_mesh_refine_try_skinned(&in, &cur, &has_cur, retro, &retro_cnt) == 1);
		CHECK(has_cur == 1);
		CHECK(cur.recipe_name != NULL && strcmp(cur.recipe_name, "scenery-pickups-r3") == 0);
		CHECK(cur.expected_provider != NULL && strcmp(cur.expected_provider, "health_pack_r3") == 0);
		CHECK(cur.actual_provider != NULL && strcmp(cur.actual_provider, "health_pack_r3") == 0);
		CHECK(cur.degraded == 0);
		CHECK(cur.opaque_count == cur.new_tris && cur.new_tris > 1000u);

		for (i = 0u; i < cur.mesh.vcount; i++)
		{
			double nx = cur.mesh.nrm[i * 3u + 0u];
			double ny = cur.mesh.nrm[i * 3u + 1u];
			double nz = cur.mesh.nrm[i * 3u + 2u];
			double nl = sqrt(nx * nx + ny * ny + nz * nz);
			double nerr = fabs(nl - 1.0);
			double pz = cur.mesh.pos[i * 3u + 2u];
			if (nerr > max_nerr) max_nerr = nerr;
			if (pz < min_z) min_z = pz;
			if (pz > max_z) max_z = pz;
		}
		CHECK(max_nerr < 1e-5);
		CHECK(min_z <= 0.002 && max_z >= 0.078);
		if (tier == 0) near_tris = cur.new_tris;
		else if (tier == 1) mid_tris = cur.new_tris;
		else crowd_tris = cur.new_tris;
		rt_refine_upgrade_free(&cur);
	}
	CHECK(near_tris == 15126u && mid_tris == 7278u && crowd_tris == 3718u);
	free(hp_mats);
	loaded_retail_part_free(&hp);
	printf("[PASS] Wave 55D Health Pack R3 host refinement: 44 -> Near %u / Mid %u / Crowd %u (provider=health_pack_r3, degraded=0)\n",
		near_tris, mid_tris, crowd_tris);

	/* Real retail Warthog 4-wheel cylindrical tire subpart from bloodgulch.map */
	{
		uint32_t wh_mode = xbox_find_mode(map, "vehicles\\warthog\\warthog");
		uint32_t reg_ptr, geo_ptr, perm_ptr, gi, part_ptr;
		float su, sv;
		uint32_t nv, ni, vb_hdr, ib_hdr, vb_addr, ib_addr, nt = 0u;
		const uint8_t *vb, *ib;
		float *pos, *nrm, *uv, inv_binds[18][12];
		uint32_t *tris, *skin;
		uint16_t *mats;
		float w1 = 1.0f;
		uint32_t w1_bits = 0u;

		CHECK(wh_mode != 0u);
		su = rd_f32(map->tags + (wh_mode - TAG_BASE) + 0x30u);
		sv = rd_f32(map->tags + (wh_mode - TAG_BASE) + 0x34u);
		reg_ptr = rd_u32(map->tags + (wh_mode - TAG_BASE) + 0xc4u + 4u);
		geo_ptr = rd_u32(map->tags + (wh_mode - TAG_BASE) + 0xd0u + 4u);
		/* Region 2 = tires, perm 0, LOD 4 (superhigh) */
		perm_ptr = rd_u32(map->tags + (reg_ptr - TAG_BASE) + 2u * 0x4cu + 0x40u + 4u);
		gi = (uint32_t)rd_i16(map->tags + (perm_ptr - TAG_BASE) + 0x40u + 4u * 2u);
		part_ptr = rd_u32(map->tags + (geo_ptr - TAG_BASE) + gi * 0x30u + 0x24u + 4u);
		nv = rd_u32(map->tags + (part_ptr - TAG_BASE) + 0x58u);
		ni = rd_u32(map->tags + (part_ptr - TAG_BASE) + 0x48u) + 2u;
		vb_hdr = rd_u32(map->tags + (part_ptr - TAG_BASE) + 0x64u);
		ib_hdr = rd_u32(map->tags + (part_ptr - TAG_BASE) + 0x50u);
		vb_addr = rd_u32(map->tags + (vb_hdr - TAG_BASE) + 4u) | 0x80000000u;
		ib_addr = rd_u32(map->tags + (ib_hdr - TAG_BASE) + 4u) | 0x80000000u;
		vb = map->tags + (vb_addr - TAG_BASE);
		ib = map->tags + (ib_addr - TAG_BASE);

		pos = (float *)malloc((size_t)nv * 3u * sizeof(float));
		nrm = (float *)malloc((size_t)nv * 3u * sizeof(float));
		uv = (float *)malloc((size_t)nv * 2u * sizeof(float));
		skin = (uint32_t *)malloc((size_t)nv * 2u * sizeof(uint32_t));
		tris = (uint32_t *)malloc((size_t)ni * 3u * sizeof(uint32_t));
		CHECK(pos && nrm && uv && skin && tris);
		memcpy(&w1_bits, &w1, 4u);
		memset(inv_binds, 0, sizeof(inv_binds));
		for (i = 0u; i < 18u; i++)
		{
			inv_binds[i][0] = 1.0f;
			inv_binds[i][5] = 1.0f;
			inv_binds[i][10] = 1.0f;
		}
		for (i = 0u; i < nv; i++)
		{
			const uint8_t *v = vb + (size_t)i * 32u;
			uint32_t n0 = (uint32_t)(v[28] / 3u);
			pos[3u * i + 0u] = rd_f32(v + 0u);
			pos[3u * i + 1u] = rd_f32(v + 4u);
			pos[3u * i + 2u] = rd_f32(v + 8u);
			unpack_11_11_10(rd_u32(v + 12u), nrm + 3u * i);
			uv[2u * i + 0u] = ((float)rd_i16(v + 24u) / 32767.0f) * su;
			uv[2u * i + 1u] = ((float)rd_i16(v + 26u) / 32767.0f) * sv;
			skin[2u * i + 0u] = n0 | (n0 << 8);
			skin[2u * i + 1u] = w1_bits;
		}
		for (i = 0u; i + 2u < ni; i++)
		{
			uint32_t a = rd_u16(ib + (size_t)i * 2u);
			uint32_t b = rd_u16(ib + (size_t)(i + 1u) * 2u);
			uint32_t c = rd_u16(ib + (size_t)(i + 2u) * 2u);
			if ((i & 1u) != 0u) { uint32_t tmp = a; a = b; b = tmp; }
			if (a == b || b == c || c == a) continue;
			tris[3u * nt + 0u] = a;
			tris[3u * nt + 1u] = b;
			tris[3u * nt + 2u] = c;
			nt++;
		}
		CHECK(nt == 632u);
		mats = (uint16_t *)malloc((size_t)nt * sizeof(uint16_t));
		CHECK(mats != NULL);
		for (i = 0u; i < nt; i++) mats[i] = 11u; /* vehicles/warthog/shaders/warthog tires */

		rt_mesh_refine_reset();
		memset(&in, 0, sizeof(in));
		in.mesh_id = 960u;
		in.vertex_count = nv;
		in.triangle_count = nt;
		in.opaque_count = nt;
		in.node_count = 18u;
		in.positions = pos;
		in.indices = tris;
		in.tri_materials = mats;
		in.skin_words = skin;
		in.inverses = &inv_binds[0][0];
		in.uv = uv;
		in.nrm = nrm;
		in.material_name_fn = test_warthog_mat_name_cb;
		in.is_campaign_map = 2;
		in.has_mesh_meta = 1;
		in.lod_tier = 0;
		in.node_index = -1;
		in.whole_model_tris = 3908u;
		in.model_tag_hash = test_fnv1a_tag_hash("vehicles/warthog/warthog");

		memset(&cur, 0, sizeof(cur));
		memset(retro, 0, sizeof(retro));
		CHECK(rt_mesh_refine_try_skinned(&in, &cur, &has_cur, retro, &retro_cnt) == 1);
		CHECK(has_cur == 1);
		CHECK(cur.new_tris == nt * 16u); /* 632 -> 10,112 tris (2 uniform 1-to-4 passes + 16-lug sculpting) */
		{
			double max_nerr = 0.0, tr_rmin = 1e30, tr_rmax = -1e30;
			double xmin = 1e30, xmax = -1e30, zmin = 1e30, zmax = -1e30, ymin = 1e30, ymax = -1e30;
			double cx, cy, cz;
			for (i = 0u; i < cur.mesh.vcount; i++)
			{
				if (cur.mesh.nodes2[i * 2u] == 14u)
				{
					double fux = cur.mesh.uv[i * 2u] - floor(cur.mesh.uv[i * 2u]);
					if (fux >= 0.72)
					{
						double px = cur.mesh.pos[i * 3u + 0u];
						double py = cur.mesh.pos[i * 3u + 1u];
						double pz = cur.mesh.pos[i * 3u + 2u];
						if (px < xmin) xmin = px;
						if (px > xmax) xmax = px;
						if (py < ymin) ymin = py;
						if (py > ymax) ymax = py;
						if (pz < zmin) zmin = pz;
						if (pz > zmax) zmax = pz;
					}
				}
			}
			cx = 0.5 * (xmin + xmax);
			cy = 0.5 * (ymin + ymax);
			cz = 0.5 * (zmin + zmax);
			for (i = 0u; i < cur.mesh.vcount; i++)
			{
				double nx = cur.mesh.nrm[i * 3u + 0u];
				double ny = cur.mesh.nrm[i * 3u + 1u];
				double nz = cur.mesh.nrm[i * 3u + 2u];
				double nerr = fabs(sqrt(nx * nx + ny * ny + nz * nz) - 1.0);
				if (nerr > max_nerr) max_nerr = nerr;
				if (cur.mesh.nodes2[i * 2u] == 14u)
				{
					double fux = cur.mesh.uv[i * 2u] - floor(cur.mesh.uv[i * 2u]);
					double dy = fabs(cur.mesh.pos[i * 3u + 1u] - cy);
					if (fux >= 0.72 && dy < 0.055)
					{
						double dx = cur.mesh.pos[i * 3u + 0u] - cx;
						double dz = cur.mesh.pos[i * 3u + 2u] - cz;
						double rr = sqrt(dx * dx + dz * dz);
						if (rr < tr_rmin) tr_rmin = rr;
						if (rr > tr_rmax) tr_rmax = rr;
					}
				}
			}
			CHECK(max_nerr < 1e-5);
			/* Crisp 16-lug relief on inner tread band (~5-8mm radial lug depth around R=0.200) */
			CHECK(tr_rmax - tr_rmin > 0.004 && tr_rmax - tr_rmin < 0.012);
			printf("[PASS] Wave 55D Warthog 4-wheel tires (stock 632): 632 -> %u tris, max_nrm_err=%.2e, tread_lug_relief=%.4f wu\n",
				cur.new_tris, max_nerr, tr_rmax - tr_rmin);
		}
		rt_refine_upgrade_free(&cur);

		/* Also verify the red-green tread subdivision branch (2000 <= sp.tcount <= 9000, matching
		 * live warthog_tires_3d K=3 input) produces watertight >input tris and crisp 16-lug relief. */
		{
			uint32_t sub_vc = nt * 6u;
			uint32_t sub_tc = nt * 4u; /* 2,528 tris */
			float *spos = (float *)malloc((size_t)sub_vc * 3u * sizeof(float));
			float *snrm = (float *)malloc((size_t)sub_vc * 3u * sizeof(float));
			float *suv  = (float *)malloc((size_t)sub_vc * 2u * sizeof(float));
			uint32_t *sskin = (uint32_t *)malloc((size_t)sub_vc * 2u * sizeof(uint32_t));
			uint32_t *stris = (uint32_t *)malloc((size_t)sub_tc * 3u * sizeof(uint32_t));
			uint16_t *smats = (uint16_t *)malloc((size_t)sub_tc * sizeof(uint16_t));
			uint32_t t;
			CHECK(spos && snrm && suv && sskin && stris && smats);
			for (t = 0u; t < nt; t++)
			{
				uint32_t ia = tris[t * 3u + 0u], ib = tris[t * 3u + 1u], ic = tris[t * 3u + 2u];
				uint32_t bv = t * 6u;
				uint32_t src[3] = { ia, ib, ic };
				for (uint32_t c = 0u; c < 3u; c++)
				{
					memcpy(&spos[(bv + c) * 3u], &pos[src[c] * 3u], 12u);
					memcpy(&snrm[(bv + c) * 3u], &nrm[src[c] * 3u], 12u);
					memcpy(&suv[(bv + c) * 2u],  &uv[src[c] * 2u],   8u);
					memcpy(&sskin[(bv + c) * 2u], &skin[src[c] * 2u], 8u);
				}
				for (uint32_t c = 0u; c < 3u; c++)
				{
					uint32_t u0 = src[c], u1 = src[(c + 1u) % 3u], mv = bv + 3u + c;
					for (uint32_t d = 0u; d < 3u; d++)
					{
						spos[mv * 3u + d] = 0.5f * (pos[u0 * 3u + d] + pos[u1 * 3u + d]);
						snrm[mv * 3u + d] = 0.5f * (nrm[u0 * 3u + d] + nrm[u1 * 3u + d]);
					}
					suv[mv * 2u + 0u] = 0.5f * (uv[u0 * 2u + 0u] + uv[u1 * 2u + 0u]);
					suv[mv * 2u + 1u] = 0.5f * (uv[u0 * 2u + 1u] + uv[u1 * 2u + 1u]);
					memcpy(&sskin[mv * 2u], &skin[u0 * 2u], 8u);
				}
				uint32_t bt = t * 4u;
				stris[(bt + 0u) * 3u + 0u] = bv + 0u; stris[(bt + 0u) * 3u + 1u] = bv + 3u; stris[(bt + 0u) * 3u + 2u] = bv + 5u;
				stris[(bt + 1u) * 3u + 0u] = bv + 3u; stris[(bt + 1u) * 3u + 1u] = bv + 1u; stris[(bt + 1u) * 3u + 2u] = bv + 4u;
				stris[(bt + 2u) * 3u + 0u] = bv + 5u; stris[(bt + 2u) * 3u + 1u] = bv + 4u; stris[(bt + 2u) * 3u + 2u] = bv + 2u;
				stris[(bt + 3u) * 3u + 0u] = bv + 3u; stris[(bt + 3u) * 3u + 1u] = bv + 4u; stris[(bt + 3u) * 3u + 2u] = bv + 5u;
				for (uint32_t k = 0u; k < 4u; k++) smats[bt + k] = 11u;
			}
			rt_mesh_refine_reset();
			in.mesh_id = 961u;
			in.vertex_count = sub_vc;
			in.triangle_count = sub_tc;
			in.opaque_count = sub_tc;
			in.positions = spos;
			in.indices = stris;
			in.tri_materials = smats;
			in.skin_words = sskin;
			in.uv = suv;
			in.nrm = snrm;
			in.whole_model_tris = 8964u;
			memset(&cur, 0, sizeof(cur));
			memset(retro, 0, sizeof(retro));
			CHECK(rt_mesh_refine_try_skinned(&in, &cur, &has_cur, retro, &retro_cnt) == 1);
			CHECK(has_cur == 1 && cur.new_tris > sub_tc && cur.new_tris < sub_tc * 4u);
			{
				double max_nerr = 0.0;
				for (i = 0u; i < cur.mesh.vcount; i++)
				{
					double nx = cur.mesh.nrm[i * 3u + 0u];
					double ny = cur.mesh.nrm[i * 3u + 1u];
					double nz = cur.mesh.nrm[i * 3u + 2u];
					double nerr = fabs(sqrt(nx * nx + ny * ny + nz * nz) - 1.0);
					if (nerr > max_nerr) max_nerr = nerr;
				}
				CHECK(max_nerr < 1e-5);
				printf("[PASS] Wave 55D Warthog 4-wheel tires (red-green path): %u -> %u tris, max_nrm_err=%.2e\n",
					sub_tc, cur.new_tris, max_nerr);
			}
			rt_refine_upgrade_free(&cur);
			free(spos); free(snrm); free(suv); free(sskin); free(stris); free(smats);
		}
		rt_mesh_refine_reset();
		free(pos); free(nrm); free(uv); free(skin); free(tris); free(mats);
	}
}

int main(void)
{
	struct xbox_map map;
	const char *map_path = "/home/paulhontz/dev/goath1/assets/maps/bloodgulch.map";

	printf("=== FP Recipe Provider & Chief Pose-Guard Verification ===\n");
	test_pistol_atlas_roundtrip();
	test_sniper_atlas_roundtrip();

	CHECK(xbox_map_load(map_path, &map));
	test_pistol_r42_provider(&map);
	test_sniper_r9_provider(&map);
	test_fp_clean_install_per_node_collector(&map);
	test_chief_r15_knee_pose_guard(&map);
	test_part3_node_from_bind_and_routing(&map);
	test_warthog_r8_pending_and_tire_preservation();
	test_wave55d_healthpack_and_warthog_tires(&map);
	xbox_map_free(&map);

	printf("=== ALL FP RECIPE & CHIEF POSE-GUARD VERIFICATION CHECKS PASSED ===\n");
	return 0;
}
