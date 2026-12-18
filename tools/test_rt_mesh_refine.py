"""Standalone verification test for 64-bit host FP32 procedural mesh refinement
(port/linux/vulkan/rt_mesh_refine.c) against real retail a30.map cyborg data.

Compiles rt_mesh_refine.c standalone with -std=gnu11 -O2 -ffp-contract=off -Wall -Wextra -Werror
and verifies:
  1. All 20 Frozen Cross-Track UV gutter cell centers match contract exactly
  2. Exact Astra retail.json UV SHA-256 (04712754...) AND canonical winding-invariant
     SHA-256 (6d52e234...) across raw retail strips and world_rt_face_out CCW uploads
  3. Graceful abort on mismatched skeleton pivots or UV fingerprint
  4. All 4 Chief R15 tiers (38,232 / 18,184 / 7,814 / 1,678 tris), min_area_ratio >= 0.12
  5. Full FP32 normal unit-length accuracy < 1e-6 and orthonormal TBN on every vertex
  6. 100% outward Halo CW winding on visor & every attachment part (standalone API)
     and 100% outward Vulkan CCW winding on host-ingested upgrades
  7. Exact 20 UV gutter cell centers and zero UV bleed on every attachment triangle
  8. Host ingestion order-independence: reverse LOD order (geo[4,3,2,1,0] as uploaded
     by world_rt.c), forward LOD order (geo[0..3]), deferred campaign-name flush,
     HALO_ACTOR_CHIEF_FAR_LOD=0 vs =1, and non-campaign/MP rejection
"""

import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
REF_ROOT = Path("/home/paulhontz/dev/goath1")

EXPECTED_TIERS = {
    0: {"shell": 30804, "visor": 416, "seal": 964, "face": 596, "tread": 828, "fittings": 3124, "digits": 1500, "total": 38232},
    1: {"shell": 13958, "visor": 416, "seal": 514, "face": 484, "tread": 180, "fittings": 2002, "digits": 630,  "total": 18184},
    2: {"shell": 6166,  "visor": 104, "digits": 630, "fittings": 430, "face": 484, "total": 7814},
    3: {"shell": 1646,  "visor": 32,  "total": 1678},
}

HARNESS_C = r"""
#include "rt_mesh_refine.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void read_exact(FILE *fp, void *buf, size_t n)
{
	if (fread(buf, 1, n, fp) != n)
	{
		fprintf(stderr, "short read\n");
		exit(2);
	}
}

struct raw_lod
{
	uint32_t vcount;
	uint32_t tcount;
	uint32_t armor_tcount;
	uint32_t visor_tcount;
	float    *pos;
	float    *nrm;
	float    *tan;
	float    *bin;
	float    *uv_snorm;
	float    *uv_wrt;
	uint16_t *nodes2;
	float    *weights2;
	uint32_t *raw_tris;  /* raw strip order for Astra SHA-256 check */
	uint32_t *cw_tris;   /* Halo CW outward */
	uint32_t *ccw_tris;  /* world_rt_face_out CCW outward */
	uint16_t *mats;      /* 2=armor, 3=visor */
};

static struct raw_lod read_lod(FILE *fp)
{
	struct raw_lod L;
	memset(&L, 0, sizeof(L));
	read_exact(fp, &L.vcount, 4);
	read_exact(fp, &L.tcount, 4);
	read_exact(fp, &L.armor_tcount, 4);
	read_exact(fp, &L.visor_tcount, 4);

	L.pos      = (float *)malloc((size_t)L.vcount * 3u * sizeof(float));
	L.nrm      = (float *)malloc((size_t)L.vcount * 3u * sizeof(float));
	L.tan      = (float *)malloc((size_t)L.vcount * 3u * sizeof(float));
	L.bin      = (float *)malloc((size_t)L.vcount * 3u * sizeof(float));
	L.uv_snorm = (float *)malloc((size_t)L.vcount * 2u * sizeof(float));
	L.uv_wrt   = (float *)malloc((size_t)L.vcount * 2u * sizeof(float));
	L.nodes2   = (uint16_t *)malloc((size_t)L.vcount * 2u * sizeof(uint16_t));
	L.weights2 = (float *)malloc((size_t)L.vcount * 2u * sizeof(float));
	L.raw_tris = (uint32_t *)malloc((size_t)L.tcount * 3u * sizeof(uint32_t));
	L.cw_tris  = (uint32_t *)malloc((size_t)L.tcount * 3u * sizeof(uint32_t));
	L.ccw_tris = (uint32_t *)malloc((size_t)L.tcount * 3u * sizeof(uint32_t));
	L.mats     = (uint16_t *)malloc((size_t)L.tcount * sizeof(uint16_t));

	read_exact(fp, L.pos,      (size_t)L.vcount * 3u * sizeof(float));
	read_exact(fp, L.nrm,      (size_t)L.vcount * 3u * sizeof(float));
	read_exact(fp, L.tan,      (size_t)L.vcount * 3u * sizeof(float));
	read_exact(fp, L.bin,      (size_t)L.vcount * 3u * sizeof(float));
	read_exact(fp, L.uv_snorm, (size_t)L.vcount * 2u * sizeof(float));
	read_exact(fp, L.uv_wrt,   (size_t)L.vcount * 2u * sizeof(float));
	read_exact(fp, L.nodes2,   (size_t)L.vcount * 2u * sizeof(uint16_t));
	read_exact(fp, L.weights2, (size_t)L.vcount * 2u * sizeof(float));
	read_exact(fp, L.raw_tris, (size_t)L.tcount * 3u * sizeof(uint32_t));
	read_exact(fp, L.cw_tris,  (size_t)L.tcount * 3u * sizeof(uint32_t));
	read_exact(fp, L.ccw_tris, (size_t)L.tcount * 3u * sizeof(uint32_t));
	read_exact(fp, L.mats,     (size_t)L.tcount * sizeof(uint16_t));
	return L;
}

static void free_lod(struct raw_lod *L)
{
	free(L->pos); free(L->nrm); free(L->tan); free(L->bin);
	free(L->uv_snorm); free(L->uv_wrt); free(L->nodes2); free(L->weights2);
	free(L->raw_tris); free(L->cw_tris); free(L->ccw_tris); free(L->mats);
	memset(L, 0, sizeof(*L));
}

struct packed_rt_vertex
{
	float    uv[2];
	uint32_t normal;
	uint32_t tangent;
	uint32_t lightmap_uv;
	uint32_t flags;
};

static uint32_t fold_oct16(const float v[3])
{
	float nx = v[0], ny = v[1], nz = v[2];
	float s = fabsf(nx) + fabsf(ny) + fabsf(nz);
	float ox = 0.0f, oy = 0.0f;
	if (s > 1e-12f)
	{
		ox = nx / s; oy = ny / s;
		if (nz < 0.0f)
		{
			float tx = (1.0f - fabsf(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
			float ty = (1.0f - fabsf(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
			ox = tx; oy = ty;
		}
		if (ox < -1.0f) ox = -1.0f;
		if (ox >  1.0f) ox =  1.0f;
		if (oy < -1.0f) oy = -1.0f;
		if (oy >  1.0f) oy =  1.0f;
	}
	return ((uint32_t)(uint16_t)(int16_t)lrintf(ox * 32767.0f)) |
	       (((uint32_t)(uint16_t)(int16_t)lrintf(oy * 32767.0f)) << 16);
}

static const char *test_mat_name_cb(uint32_t mat_id, void *user)
{
	(void)user;
	if (mat_id == 102u) return "characters\\cyborg\\shaders\\armor";
	if (mat_id == 103u) return "characters\\cyborg\\shaders\\visor";
	return "";
}

static const char *empty_mat_name_cb(uint32_t mat_id, void *user)
{
	(void)mat_id; (void)user;
	return "";
}

static void check_gutter_contract(void)
{
	static const int expected[20][3] = {
		{ 80, 408, 16 }, { 81, 424, 16 }, { 56, 440, 16 }, { 69, 456, 16 }, { 60, 472, 16 }, { 66, 488, 16 },
		{ 67, 408, 32 }, { 70, 424, 32 }, { 71, 440, 32 }, { 72, 456, 32 }, { 73, 472, 32 }, { 74, 488, 32 },
		{ 76, 408, 48 }, { 77, 424, 48 }, { 78, 440, 48 }, {  2, 456, 48 }, {  6, 472, 48 }, {  7, 488, 48 },
		{ 17, 408, 64 }, { 19, 424, 64 }
	};
	for (int i = 0; i < 20; i++)
	{
		float u = 0.0f, v = 0.0f;
		if (!rt_chief_material_uv(expected[i][0], &u, &v))
		{
			fprintf(stderr, "Missing gutter mat %d\n", expected[i][0]);
			exit(10);
		}
		if (fabsf(u * 512.0f - (float)expected[i][1]) > 1e-5f ||
			fabsf(v * 512.0f - (float)expected[i][2]) > 1e-5f)
		{
			fprintf(stderr, "Gutter mismatch mat %d\n", expected[i][0]);
			exit(11);
		}
	}
}

static int is_valid_gutter_uv(float u, float v)
{
	static const int cells[20][2] = {
		{ 408, 16 }, { 424, 16 }, { 440, 16 }, { 456, 16 }, { 472, 16 }, { 488, 16 },
		{ 408, 32 }, { 424, 32 }, { 440, 32 }, { 456, 32 }, { 472, 32 }, { 488, 32 },
		{ 408, 48 }, { 424, 48 }, { 440, 48 }, { 456, 48 }, { 472, 48 }, { 488, 48 },
		{ 408, 64 }, { 424, 64 }
	};
	float upx = u * 512.0f, vpx = v * 512.0f;
	for (int i = 0; i < 20; i++)
		if (fabsf(upx - (float)cells[i][0]) < 1e-4f && fabsf(vpx - (float)cells[i][1]) < 1e-4f)
			return 1;
	return 0;
}

static void verify_fp32_mesh(
	const char *label,
	const struct rt_refine_mesh *m,
	uint32_t shell_tcount,
	uint32_t visor_tcount,
	int expect_ccw,
	double *out_max_nrm_err)
{
	double max_nrm_err = 0.0;
	for (uint32_t i = 0; i < m->vcount; i++)
	{
		double nx = m->nrm[i * 3u + 0u], ny = m->nrm[i * 3u + 1u], nz = m->nrm[i * 3u + 2u];
		double tx = m->tan[i * 3u + 0u], ty = m->tan[i * 3u + 1u], tz = m->tan[i * 3u + 2u];
		double bx = m->bin[i * 3u + 0u], by = m->bin[i * 3u + 1u], bz = m->bin[i * 3u + 2u];
		double nl = sqrt(nx * nx + ny * ny + nz * nz);
		double tl = sqrt(tx * tx + ty * ty + tz * tz);
		double bl = sqrt(bx * bx + by * by + bz * bz);
		double nerr = fabs(nl - 1.0);
		if (nerr > max_nrm_err) max_nrm_err = nerr;
		if (nerr >= 1e-6 || fabs(tl - 1.0) >= 1e-5 || fabs(bl - 1.0) >= 1e-5)
		{
			fprintf(stderr, "FAIL %s v=%u: nlen=%.9f tlen=%.9f blen=%.9f\n", label, i, nl, tl, bl);
			exit(20);
		}
		double dnt = fabs(nx * tx + ny * ty + nz * tz);
		if (dnt > 1e-5)
		{
			fprintf(stderr, "FAIL %s v=%u: |dot(N,T)|=%.9f\n", label, i, dnt);
			exit(21);
		}
		uint16_t n0 = m->nodes2[i * 2u + 0u], n1 = m->nodes2[i * 2u + 1u];
		float w0 = m->weights2[i * 2u + 0u], w1 = m->weights2[i * 2u + 1u];
		if (n0 >= 19u || n1 >= 19u || w0 < -1e-5f || w1 < -1e-5f || fabsf((w0 + w1) - 1.0f) > 1e-4f)
		{
			fprintf(stderr, "FAIL %s v=%u: bad skin (%u, %u, %.4f, %.4f)\n", label, i, n0, n1, w0, w1);
			exit(22);
		}
	}

	uint32_t bad_wind = 0u, bad_gutter = 0u, uv_bleed = 0u;
	for (uint32_t t = 0; t < m->tcount; t++)
	{
		uint32_t i0 = m->tris[t * 3u + 0u];
		uint32_t i1 = m->tris[t * 3u + 1u];
		uint32_t i2 = m->tris[t * 3u + 2u];
		if (i0 >= m->vcount || i1 >= m->vcount || i2 >= m->vcount)
		{
			fprintf(stderr, "FAIL %s tri %u OOB index\n", label, t);
			exit(23);
		}
		double e1[3] = { m->pos[i1*3+0] - m->pos[i0*3+0], m->pos[i1*3+1] - m->pos[i0*3+1], m->pos[i1*3+2] - m->pos[i0*3+2] };
		double e2[3] = { m->pos[i2*3+0] - m->pos[i0*3+0], m->pos[i2*3+1] - m->pos[i0*3+1], m->pos[i2*3+2] - m->pos[i0*3+2] };
		double g[3]  = { e1[1]*e2[2] - e1[2]*e2[1], e1[2]*e2[0] - e1[0]*e2[2], e1[0]*e2[1] - e1[1]*e2[0] };
		double na[3] = {
			(double)m->nrm[i0*3+0] + (double)m->nrm[i1*3+0] + (double)m->nrm[i2*3+0],
			(double)m->nrm[i0*3+1] + (double)m->nrm[i1*3+1] + (double)m->nrm[i2*3+1],
			(double)m->nrm[i0*3+2] + (double)m->nrm[i1*3+2] + (double)m->nrm[i2*3+2]
		};
		double dot = g[0]*na[0] + g[1]*na[1] + g[2]*na[2];
		/* Visor + attachments (or all tris when expect_ccw) must match exact outward winding */
		if (expect_ccw)
		{
			if (dot < -1e-12) bad_wind++;
		}
		else if (t >= shell_tcount)
		{
			if (dot > 1e-12) bad_wind++;
		}
		/* Every attachment triangle (after shell + visor) must sit on a single exact gutter cell */
		if (t >= shell_tcount + visor_tcount)
		{
			float u0 = m->uv[i0*2+0], v0 = m->uv[i0*2+1];
			float u1 = m->uv[i1*2+0], v1 = m->uv[i1*2+1];
			float u2 = m->uv[i2*2+0], v2 = m->uv[i2*2+1];
			if (fabsf(u0 - u1) > 1e-6f || fabsf(u0 - u2) > 1e-6f ||
				fabsf(v0 - v1) > 1e-6f || fabsf(v0 - v2) > 1e-6f)
				uv_bleed++;
			if (!is_valid_gutter_uv(u0, v0))
				bad_gutter++;
		}
	}
	if (bad_wind || bad_gutter || uv_bleed)
	{
		fprintf(stderr, "FAIL %s: bad_wind=%u bad_gutter=%u uv_bleed=%u\n", label, bad_wind, bad_gutter, uv_bleed);
		exit(24);
	}
	if (out_max_nrm_err) *out_max_nrm_err = max_nrm_err;
}

static void make_skinned_input(
	const struct raw_lod *L,
	uint32_t mesh_id,
	const float inverses[19 * 12],
	int is_campaign,
	rt_refine_material_name_fn name_fn,
	struct rt_refine_skinned_input *out_in,
	struct packed_rt_vertex **out_attrs,
	uint32_t **out_skin,
	uint16_t **out_mats)
{
	struct packed_rt_vertex *attrs = (struct packed_rt_vertex *)calloc(L->vcount, sizeof(*attrs));
	uint32_t *skin = (uint32_t *)malloc((size_t)L->vcount * 2u * sizeof(uint32_t));
	uint16_t *mats = (uint16_t *)malloc((size_t)L->tcount * sizeof(uint16_t));
	for (uint32_t i = 0; i < L->vcount; i++)
	{
		const float *n = &L->nrm[i * 3u], *t = &L->tan[i * 3u], *b = &L->bin[i * 3u];
		float cx = n[1]*t[2] - n[2]*t[1], cy = n[2]*t[0] - n[0]*t[2], cz = n[0]*t[1] - n[1]*t[0];
		attrs[i].uv[0] = L->uv_wrt[i * 2u + 0u];
		attrs[i].uv[1] = L->uv_wrt[i * 2u + 1u];
		attrs[i].normal = fold_oct16(n);
		attrs[i].tangent = fold_oct16(t);
		attrs[i].lightmap_uv = 0u;
		attrs[i].flags = (cx*b[0] + cy*b[1] + cz*b[2] < 0.0f) ? 1u : 0u;
		skin[i * 2u + 0u] = ((uint32_t)L->nodes2[i * 2u + 0u] & 0xFFu) | (((uint32_t)L->nodes2[i * 2u + 1u] & 0xFFu) << 8);
		memcpy(&skin[i * 2u + 1u], &L->weights2[i * 2u + 0u], 4u);
	}
	for (uint32_t t = 0; t < L->tcount; t++)
		mats[t] = (L->mats[t] == 2u) ? 102u : 103u;

	memset(out_in, 0, sizeof(*out_in));
	out_in->mesh_id = mesh_id;
	out_in->vertex_count = L->vcount;
	out_in->triangle_count = L->tcount;
	out_in->opaque_count = L->tcount;
	out_in->node_count = 19u;
	out_in->positions = L->pos;
	out_in->indices = L->ccw_tris;
	out_in->tri_materials = mats;
	out_in->skin_words = skin;
	out_in->inverses = inverses;
	out_in->rt_attributes = attrs;
	out_in->material_name_fn = name_fn;
	out_in->is_campaign_map = is_campaign;
	*out_attrs = attrs;
	*out_skin = skin;
	*out_mats = mats;
}

int main(int argc, char **argv)
{
	if (argc < 2) return 1;
	check_gutter_contract();

	FILE *fp = fopen(argv[1], "rb");
	if (!fp) return 1;

	float pivots[19][3];
	float inverses[19 * 12];
	read_exact(fp, pivots, sizeof(pivots));
	read_exact(fp, inverses, sizeof(inverses));

	struct raw_lod lods[5];
	for (int i = 0; i < 5; i++)
		lods[i] = read_lod(fp);
	fclose(fp);

	/* 1. Verify exact Astra retail.json SHA-256 AND canonical SHA-256 on geo[0] armor */
	{
		static const uint8_t exp_raw[32] = {
			0x04u,0x71u,0x27u,0x54u,0xB2u,0x68u,0xB5u,0x40u,0xFEu,0x19u,0x28u,0xAEu,0x8Cu,0x2Eu,0x91u,0x54u,
			0xE5u,0xF8u,0x57u,0xC2u,0xC6u,0x8Bu,0x1Eu,0x78u,0x31u,0x96u,0x0Eu,0x55u,0x78u,0x57u,0x1Eu,0xAAu
		};
		static const uint8_t exp_canon[32] = {
			0x6Du,0x52u,0xE2u,0x34u,0x46u,0xF1u,0xF6u,0x6Bu,0xC7u,0xD2u,0x6Eu,0x7Eu,0x36u,0xA8u,0xFFu,0x27u,
			0xB4u,0x24u,0xF8u,0xF5u,0xA4u,0xC8u,0x17u,0x50u,0xA4u,0x44u,0xBBu,0x5Cu,0xEAu,0xAAu,0x88u,0x38u
		};
		uint8_t d_raw[32], d_canon_raw[32], d_canon_wrt[32];
		rt_mesh_uv_sha256(lods[0].uv_snorm, lods[0].vcount, lods[0].raw_tris, lods[0].armor_tcount, 1.0f, 1.0f, 512.0f, d_raw);
		rt_mesh_uv_sha256_canonical(lods[0].uv_snorm, lods[0].vcount, lods[0].raw_tris, lods[0].armor_tcount, 512.0f, 0, d_canon_raw);
		rt_mesh_uv_sha256_canonical(lods[0].uv_wrt,   lods[0].vcount, lods[0].ccw_tris, lods[0].armor_tcount, 512.0f, 1, d_canon_wrt);
		if (memcmp(d_raw, exp_raw, 32u) != 0) { fprintf(stderr, "RAW SHA-256 mismatch\n"); return 30; }
		if (memcmp(d_canon_raw, exp_canon, 32u) != 0) { fprintf(stderr, "CANON raw SHA-256 mismatch\n"); return 31; }
		if (memcmp(d_canon_wrt, exp_canon, 32u) != 0) { fprintf(stderr, "CANON wrt SHA-256 mismatch\n"); return 32; }
	}

	/* 2. Build standalone Chief source from geo[0] & geo[2] */
	struct rt_chief_source src;
	memset(&src, 0, sizeof(src));
	src.node_count = 19u;
	src.uv_scale_u = 1.0f;
	src.uv_scale_v = 1.0f;
	memcpy(src.node_pivots, pivots, sizeof(pivots));

	src.geo0_armor.pos = lods[0].pos; src.geo0_armor.nrm = lods[0].nrm;
	src.geo0_armor.tan = lods[0].tan; src.geo0_armor.bin = lods[0].bin;
	src.geo0_armor.uv  = lods[0].uv_snorm;
	src.geo0_armor.nodes2 = lods[0].nodes2; src.geo0_armor.weights2 = lods[0].weights2;
	src.geo0_armor.tris = lods[0].cw_tris;
	src.geo0_armor.vcount = lods[0].vcount; src.geo0_armor.tcount = lods[0].armor_tcount;

	src.geo0_visor.pos = lods[0].pos; src.geo0_visor.nrm = lods[0].nrm;
	src.geo0_visor.tan = lods[0].tan; src.geo0_visor.bin = lods[0].bin;
	src.geo0_visor.uv  = lods[0].uv_snorm;
	src.geo0_visor.nodes2 = lods[0].nodes2; src.geo0_visor.weights2 = lods[0].weights2;
	src.geo0_visor.tris = lods[0].cw_tris + lods[0].armor_tcount * 3u;
	src.geo0_visor.vcount = lods[0].vcount; src.geo0_visor.tcount = lods[0].visor_tcount;

	src.geo2_armor.pos = lods[2].pos; src.geo2_armor.nrm = lods[2].nrm;
	src.geo2_armor.tan = lods[2].tan; src.geo2_armor.bin = lods[2].bin;
	src.geo2_armor.uv  = lods[2].uv_snorm;
	src.geo2_armor.nodes2 = lods[2].nodes2; src.geo2_armor.weights2 = lods[2].weights2;
	src.geo2_armor.tris = lods[2].cw_tris;
	src.geo2_armor.vcount = lods[2].vcount; src.geo2_armor.tcount = lods[2].armor_tcount;

	src.geo2_visor.pos = lods[2].pos; src.geo2_visor.nrm = lods[2].nrm;
	src.geo2_visor.tan = lods[2].tan; src.geo2_visor.bin = lods[2].bin;
	src.geo2_visor.uv  = lods[2].uv_snorm;
	src.geo2_visor.nodes2 = lods[2].nodes2; src.geo2_visor.weights2 = lods[2].weights2;
	src.geo2_visor.tris = lods[2].cw_tris + lods[2].armor_tcount * 3u;
	src.geo2_visor.vcount = lods[2].vcount; src.geo2_visor.tcount = lods[2].visor_tcount;

	/* 3. Verify graceful abort on bad pivots or bad SHA */
	{
		struct rt_chief_source bad = src;
		struct rt_refine_mesh bm;
		bad.node_pivots[12][2] += 0.25f;
		if (rt_chief_build_tier_mesh(&bad, 0, 102u, 103u, &bm, NULL) != 0)
		{
			fprintf(stderr, "FAIL: did not abort on bad pivots\n");
			return 33;
		}
		bad = src;
		bad.geo0_armor.has_uv_sha256 = 1;
		bad.geo0_armor.uv_sha256[0] = 0xFFu;
		if (rt_chief_build_tier_mesh(&bad, 0, 102u, 103u, &bm, NULL) != 0)
		{
			fprintf(stderr, "FAIL: did not abort on bad SHA\n");
			return 34;
		}
	}

	/* 4. Build & verify all 4 tiers standalone (Halo CW outward, FP32 accuracy < 1e-6) */
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	struct rt_chief_tier_stats stats[4];
	double max_nrm_errs[4];
	for (int ti = 0; ti < 4; ti++)
	{
		struct rt_refine_mesh m;
		if (!rt_chief_build_tier_mesh(&src, ti, 102u, 103u, &m, &stats[ti]))
		{
			fprintf(stderr, "FAIL: rt_chief_build_tier_mesh tier %d failed\n", ti);
			return 35;
		}
		char lbl[32];
		snprintf(lbl, sizeof(lbl), "standalone_tier_%d", ti);
		verify_fp32_mesh(lbl, &m, stats[ti].shell_tris, stats[ti].visor_tris, 0, &max_nrm_errs[ti]);
		rt_refine_mesh_free(&m);
	}
	clock_gettime(CLOCK_MONOTONIC, &t1);
	double standalone_ms = (double)(t1.tv_sec - t0.tv_sec) * 1000.0 + (double)(t1.tv_nsec - t0.tv_nsec) * 1e-6;

	/* 5. Test end-to-end host ingestion in REVERSE order (geo[4,3,2,1,0], world_rt_preload order!) */
	uint32_t rev_tris[4] = { 0, 0, 0, 0 };
	uint32_t rev_far_tris[4] = { 0, 0, 0, 0 };
	uint32_t fwd_tris[4] = { 0, 0, 0, 0 };
	uint32_t def_tris[4] = { 0, 0, 0, 0 };
	double host_rev_ms = 0.0;

	/* 5a. Reverse order, HALO_ACTOR_CHIEF_FAR_LOD=0 (default: geo[3] holds Crowd 7814) */
	unsetenv("HALO_ACTOR_CHIEF_FAR_LOD");
	rt_mesh_refine_reset();
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (int step = 4; step >= 0; step--)
	{
		struct rt_refine_skinned_input in;
		struct packed_rt_vertex *attrs = NULL;
		uint32_t *skin = NULL;
		uint16_t *mats = NULL;
		struct rt_refine_upgrade cur, retro[RT_CHIEF_MAX_RETRO];
		int has_cur = 0, rcnt = 0;

		make_skinned_input(&lods[step], (uint32_t)(500 + step), inverses, 1, test_mat_name_cb,
			&in, &attrs, &skin, &mats);
		int got = rt_mesh_refine_try_skinned(&in, &cur, &has_cur, retro, &rcnt);
		if (step == 4 && got) { fprintf(stderr, "FAIL: geo[4] should stay stock\n"); return 40; }
		if (has_cur)
		{
			double merr = 0.0;
			int st_idx = (cur.lod == 3) ? 2 : cur.lod;
			verify_fp32_mesh("host_rev_cur", &cur.mesh, stats[st_idx].shell_tris, stats[st_idx].visor_tris, 1, &merr);
			rev_tris[cur.lod] = cur.new_tris;
			rt_refine_upgrade_free(&cur);
		}
		for (int k = 0; k < rcnt; k++)
		{
			double merr = 0.0;
			int st_idx = (retro[k].lod == 3) ? 2 : retro[k].lod;
			verify_fp32_mesh("host_rev_retro", &retro[k].mesh, stats[st_idx].shell_tris, stats[st_idx].visor_tris, 1, &merr);
			rev_tris[retro[k].lod] = retro[k].new_tris;
			rt_refine_upgrade_free(&retro[k]);
		}
		free(attrs); free(skin); free(mats);
	}
	clock_gettime(CLOCK_MONOTONIC, &t1);
	host_rev_ms = (double)(t1.tv_sec - t0.tv_sec) * 1000.0 + (double)(t1.tv_nsec - t0.tv_nsec) * 1e-6;

	/* 5b. Reverse order, HALO_ACTOR_CHIEF_FAR_LOD=1 (geo[3] -> Far 1678) */
	setenv("HALO_ACTOR_CHIEF_FAR_LOD", "1", 1);
	rt_mesh_refine_reset();
	for (int step = 4; step >= 0; step--)
	{
		struct rt_refine_skinned_input in;
		struct packed_rt_vertex *attrs = NULL; uint32_t *skin = NULL; uint16_t *mats = NULL;
		struct rt_refine_upgrade cur, retro[RT_CHIEF_MAX_RETRO];
		int has_cur = 0, rcnt = 0;
		make_skinned_input(&lods[step], (uint32_t)(600 + step), inverses, 1, test_mat_name_cb,
			&in, &attrs, &skin, &mats);
		rt_mesh_refine_try_skinned(&in, &cur, &has_cur, retro, &rcnt);
		if (has_cur) { rev_far_tris[cur.lod] = cur.new_tris; rt_refine_upgrade_free(&cur); }
		for (int k = 0; k < rcnt; k++) { rev_far_tris[retro[k].lod] = retro[k].new_tris; rt_refine_upgrade_free(&retro[k]); }
		free(attrs); free(skin); free(mats);
	}

	/* 5c. Forward order (geo[0,1,2,3]) with HALO_ACTOR_CHIEF_FAR_LOD=1 */
	rt_mesh_refine_reset();
	for (int step = 0; step < 4; step++)
	{
		struct rt_refine_skinned_input in;
		struct packed_rt_vertex *attrs = NULL; uint32_t *skin = NULL; uint16_t *mats = NULL;
		struct rt_refine_upgrade cur, retro[RT_CHIEF_MAX_RETRO];
		int has_cur = 0, rcnt = 0;
		make_skinned_input(&lods[step], (uint32_t)(700 + step), inverses, 1, test_mat_name_cb,
			&in, &attrs, &skin, &mats);
		rt_mesh_refine_try_skinned(&in, &cur, &has_cur, retro, &rcnt);
		if (has_cur) { fwd_tris[cur.lod] = cur.new_tris; rt_refine_upgrade_free(&cur); }
		for (int k = 0; k < rcnt; k++) { fwd_tris[retro[k].lod] = retro[k].new_tris; rt_refine_upgrade_free(&retro[k]); }
		free(attrs); free(skin); free(mats);
	}

	/* 5d. Deferred material-name flush (is_campaign = -1 during preload, then flush with 1) */
	unsetenv("HALO_ACTOR_CHIEF_FAR_LOD");
	rt_mesh_refine_reset();
	for (int step = 3; step >= 0; step--)
	{
		struct rt_refine_skinned_input in;
		struct packed_rt_vertex *attrs = NULL; uint32_t *skin = NULL; uint16_t *mats = NULL;
		struct rt_refine_upgrade cur, retro[RT_CHIEF_MAX_RETRO];
		int has_cur = 0, rcnt = 0;
		make_skinned_input(&lods[step], (uint32_t)(800 + step), inverses, -1, empty_mat_name_cb,
			&in, &attrs, &skin, &mats);
		int got = rt_mesh_refine_try_skinned(&in, &cur, &has_cur, retro, &rcnt);
		if (got) { fprintf(stderr, "FAIL: should defer while campaign unknown\n"); return 41; }
		free(attrs); free(skin); free(mats);
	}
	if (!rt_mesh_refine_has_pending()) { fprintf(stderr, "FAIL: expected pending after deferred preload\n"); return 42; }
	{
		struct rt_refine_upgrade ups[RT_CHIEF_MAX_RETRO];
		int cnt = 0;
		if (!rt_mesh_refine_flush_pending(1, test_mat_name_cb, NULL, ups, &cnt) || cnt != 4)
		{
			fprintf(stderr, "FAIL: deferred flush expected 4 upgrades, got %d\n", cnt);
			return 43;
		}
		for (int k = 0; k < cnt; k++) { def_tris[ups[k].lod] = ups[k].new_tris; rt_refine_upgrade_free(&ups[k]); }
	}

	/* 5e. Non-campaign (MP/UI) rejection */
	rt_mesh_refine_reset();
	{
		struct rt_refine_skinned_input in;
		struct packed_rt_vertex *attrs = NULL; uint32_t *skin = NULL; uint16_t *mats = NULL;
		struct rt_refine_upgrade cur, retro[RT_CHIEF_MAX_RETRO];
		int has_cur = 0, rcnt = 0;
		make_skinned_input(&lods[0], 900u, inverses, 0, test_mat_name_cb, &in, &attrs, &skin, &mats);
		if (rt_mesh_refine_try_skinned(&in, &cur, &has_cur, retro, &rcnt) != 0)
		{
			fprintf(stderr, "FAIL: upgraded Chief on non-campaign map\n");
			return 44;
		}
		free(attrs); free(skin); free(mats);
	}

	rt_mesh_refine_reset();

	printf("{\n");
	printf("  \"standalone_ms\": %.2f,\n", standalone_ms);
	printf("  \"host_rev_ms\": %.2f,\n", host_rev_ms);
	printf("  \"host_rev_tris\": [%u, %u, %u, %u],\n", rev_tris[0], rev_tris[1], rev_tris[2], rev_tris[3]);
	printf("  \"host_rev_far_tris\": [%u, %u, %u, %u],\n", rev_far_tris[0], rev_far_tris[1], rev_far_tris[2], rev_far_tris[3]);
	printf("  \"host_fwd_far_tris\": [%u, %u, %u, %u],\n", fwd_tris[0], fwd_tris[1], fwd_tris[2], fwd_tris[3]);
	printf("  \"host_deferred_tris\": [%u, %u, %u, %u],\n", def_tris[0], def_tris[1], def_tris[2], def_tris[3]);
	printf("  \"tiers\": [\n");
	for (int ti = 0; ti < 4; ti++)
	{
		printf("    {\"tier\": %d, \"shell\": %u, \"visor\": %u, \"seal\": %u, \"face\": %u, "
		       "\"tread\": %u, \"fittings\": %u, \"digits\": %u, \"total\": %u, \"verts\": %u, "
		       "\"min_area_ratio\": %.6f, \"max_nrm_err\": %.9e}%s\n",
		       ti, stats[ti].shell_tris, stats[ti].visor_tris, stats[ti].seal_tris,
		       stats[ti].face_tris, stats[ti].tread_tris, stats[ti].fittings_tris,
		       stats[ti].digits_tris, stats[ti].total_tris, stats[ti].total_verts,
		       stats[ti].min_area_ratio, max_nrm_errs[ti], ti < 3 ? "," : "");
	}
	printf("  ]\n}\n");

	for (int i = 0; i < 5; i++)
		free_lod(&lods[i]);
	return 0;
}
"""


def _extract_a30_cyborg_all_lods(map_path: Path, out_bin: Path):
    sys.path.insert(0, str(REF_ROOT / "tools"))
    from mcc_texture_remap import TAG_BASE, XboxMap

    m = XboxMap(map_path)
    addr = m.instances[m.find("mode", "characters/cyborg/cyborg")][2]
    su, sv = m.at(addr, "2f", 0x30)
    su = su if su != 0.0 else 1.0
    sv = sv if sv != 0.0 else 1.0
    bones = m.block(addr, 0xB8, 0x9C)
    assert len(bones) == 19

    # Extract 19 default inverse matrices in BOTH pivot and world_rt_game.c row-major 3x4 form
    bind = np.array([m.at(b, "12f", 0x6C) for b in bones], dtype=np.float64).reshape(-1, 4, 3)
    pivots = -np.einsum("bi,bji->bj", bind[:, 3], bind[:, :3]).astype("<f4")
    # world_rt_game.c row-major 3x4: col 0 = forward (bind[0]), col 1 = left (bind[1]), col 2 = up (bind[2]), col 3 = pos (bind[3])
    inv3x4 = np.zeros((19, 3, 4), dtype="<f4")
    for bi in range(19):
        for row in range(3):
            inv3x4[bi, row, 0] = bind[bi, 0, row]
            inv3x4[bi, row, 1] = bind[bi, 1, row]
            inv3x4[bi, row, 2] = bind[bi, 2, row]
            inv3x4[bi, row, 3] = bind[bi, 3, row]

    geos = m.block(addr, 0xD0, 0x30)

    def unpack_lod(gi: int) -> bytes:
        parts = m.block(geos[gi], 0x24, 0x68)
        armor_part = next((p for p in parts if m.at(p, "h", 4)[0] == 2), None)
        visor_part = next((p for p in parts if m.at(p, "h", 4)[0] == 3), None)

        all_pos, all_nrm, all_tan, all_bin = [], [], [], []
        all_uv_snorm, all_uv_wrt = [], []
        all_nodes2, all_weights2 = [], []
        all_raw_tris, all_cw_tris, all_ccw_tris, all_mats = [], [], [], []
        counts = {2: 0, 3: 0}
        vbase = 0

        for slot, part in ((2, armor_part), (3, visor_part)):
            if part is None:
                continue
            vtype, _, vcnt = m.at(part, "hHi", 0x44 + 0x10)
            ttype, _, icnt = m.at(part, "hHi", 0x44)
            vhw, = m.at(part, "I", 0x44 + 0x10 + 0x10)
            ihw, = m.at(part, "I", 0x44 + 0xC)
            vaddr = (m.at(vhw, "I", 4)[0] | 0x80000000) - TAG_BASE
            iaddr = (m.at(ihw, "I", 4)[0] | 0x80000000) - TAG_BASE
            assert vtype == 5
            raw = np.frombuffer(m.tags, np.uint8, vcnt * 32, vaddr).reshape(-1, 32)
            xyz = raw[:, 0:12].copy().view("<f4")

            def unpack_111110(col):
                p = raw[:, col:col + 4].copy().view("<u4")[:, 0].astype(np.int64)
                x, y, z = p & 0x7FF, (p >> 11) & 0x7FF, (p >> 22) & 0x3FF
                x = np.where(x >= 0x400, x - 0x800, x)
                y = np.where(y >= 0x400, y - 0x800, y)
                z = np.where(z >= 0x200, z - 0x400, z)
                v = np.stack([x / 1023.0, y / 1023.0, z / 511.0], 1).astype(np.float32)
                v /= np.maximum(np.linalg.norm(v, axis=1, keepdims=True), 1e-6)
                return v

            nrm = unpack_111110(12)
            bnm = unpack_111110(16)
            tng = unpack_111110(20)
            tc = raw[:, 24:28].copy().view("<i2").astype(np.float32)
            uv_snorm = ((tc * 2.0 + 1.0) / 65535.0).astype("<f4")
            uv_wrt = (tc / 32767.0 * np.array([su, sv], dtype=np.float32)).astype("<f4")
            n0 = (raw[:, 28] // 3).astype("<u2")
            n1 = (raw[:, 29] // 3).astype("<u2")
            w0 = np.clip(raw[:, 30:32].copy().view("<i2")[:, 0] / 32767.0, 0.0, 1.0).astype("<f4")
            w1 = (1.0 - w0).astype("<f4")

            raw_idx = np.frombuffer(m.tags, "<u2", icnt + 2 if ttype != 0 else icnt * 3, iaddr).astype(np.int64)
            step = 1 if ttype != 0 else 3
            for i in range(0, len(raw_idx) - 2, step):
                a, b, c = int(raw_idx[i]), int(raw_idx[i + 1]), int(raw_idx[i + 2])
                if a == b or b == c or a == c or max(a, b, c) >= vcnt:
                    continue
                all_raw_tris.append((vbase + a, vbase + b, vbase + c))
                cb, cc = (c, b) if (ttype != 0 and (i & 1)) else (b, c)
                all_cw_tris.append((vbase + a, vbase + cb, vbase + cc))
                # Simulate world_rt_face_out (CCW outward)
                e1 = xyz[cb] - xyz[a]
                e2 = xyz[cc] - xyz[a]
                cr = np.cross(e1, e2)
                if np.dot(cr, nrm[a]) + np.dot(cr, nrm[cb]) + np.dot(cr, nrm[cc]) < 0.0:
                    all_ccw_tris.append((vbase + a, vbase + cc, vbase + cb))
                else:
                    all_ccw_tris.append((vbase + a, vbase + cb, vbase + cc))
                all_mats.append(slot)
                counts[slot] += 1

            all_pos.append(xyz)
            all_nrm.append(nrm)
            all_tan.append(tng)
            all_bin.append(bnm)
            all_uv_snorm.append(uv_snorm)
            all_uv_wrt.append(uv_wrt)
            all_nodes2.append(np.stack([n0, n1], axis=1))
            all_weights2.append(np.stack([w0, w1], axis=1))
            vbase += vcnt

        pos_a = np.concatenate(all_pos, axis=0).astype("<f4")
        nrm_a = np.concatenate(all_nrm, axis=0).astype("<f4")
        tan_a = np.concatenate(all_tan, axis=0).astype("<f4")
        bin_a = np.concatenate(all_bin, axis=0).astype("<f4")
        uvs_a = np.concatenate(all_uv_snorm, axis=0).astype("<f4")
        uvw_a = np.concatenate(all_uv_wrt, axis=0).astype("<f4")
        nd2_a = np.concatenate(all_nodes2, axis=0).astype("<u2")
        wt2_a = np.concatenate(all_weights2, axis=0).astype("<f4")
        rt_a  = np.array(all_raw_tris, dtype="<u4")
        cw_a  = np.array(all_cw_tris, dtype="<u4")
        ccw_a = np.array(all_ccw_tris, dtype="<u4")
        mat_a = np.array(all_mats, dtype="<u2")

        buf = bytearray()
        buf += struct.pack("<IIII", len(pos_a), len(cw_a), counts[2], counts[3])
        buf += pos_a.tobytes()
        buf += nrm_a.tobytes()
        buf += tan_a.tobytes()
        buf += bin_a.tobytes()
        buf += uvs_a.tobytes()
        buf += uvw_a.tobytes()
        buf += nd2_a.tobytes()
        buf += wt2_a.tobytes()
        buf += rt_a.tobytes()
        buf += cw_a.tobytes()
        buf += ccw_a.tobytes()
        buf += mat_a.tobytes()
        return bytes(buf)

    with open(out_bin, "wb") as f:
        f.write(pivots.tobytes())
        f.write(inv3x4.tobytes())
        for gi in range(5):
            f.write(unpack_lod(gi))


def test_rt_mesh_refine():
    map_path = REF_ROOT / "assets/maps/a30.map"
    if not map_path.exists():
        import pytest
        pytest.skip("a30.map not available")

    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        harness_c = td_path / "harness.c"
        harness_c.write_text(HARNESS_C, encoding="utf-8")
        exe = td_path / "harness"
        data_bin = td_path / "cyborg_lods.bin"
        _extract_a30_cyborg_all_lods(map_path, data_bin)

        cc = os.environ.get("CC", "cc")
        cmd = [
            cc, "-std=gnu11", "-O2", "-ffp-contract=off",
            "-Wall", "-Wextra", "-Werror",
            f"-I{ROOT / 'port/linux/vulkan'}",
            str(harness_c),
            str(ROOT / "port/linux/vulkan/rt_mesh_refine.c"),
            "-lm", "-o", str(exe),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True)
        assert res.returncode == 0, f"Compile failed:\n{res.stderr}"

        run = subprocess.run([str(exe), str(data_bin)], capture_output=True, text=True)
        assert run.returncode == 0, f"Harness failed (rc={run.returncode}):\n{run.stderr}\n{run.stdout}"
        data = json.loads(run.stdout)

        print(f"Standalone 4 tiers built & verified in {data['standalone_ms']:.1f} ms")
        print(f"Host reverse-order preload (geo[4,3,2,1,0]) built & verified in {data['host_rev_ms']:.1f} ms")

        for t_out in data["tiers"]:
            ti = t_out["tier"]
            exp = EXPECTED_TIERS[ti]
            print(
                f"  Tier {ti}: total={t_out['total']} (shell={t_out['shell']}, visor={t_out['visor']}, "
                f"seal={t_out['seal']}, face={t_out['face']}, tread={t_out['tread']}, "
                f"fittings={t_out['fittings']}, digits={t_out['digits']}), "
                f"verts={t_out['verts']}, min_area_ratio={t_out['min_area_ratio']:.6f}, "
                f"max_nrm_err={t_out['max_nrm_err']:.2e}"
            )
            assert t_out["total"] == exp["total"], f"Tier {ti} total {t_out['total']} != {exp['total']}"
            assert t_out["shell"] == exp["shell"], f"Tier {ti} shell {t_out['shell']} != {exp['shell']}"
            assert t_out["visor"] == exp["visor"], f"Tier {ti} visor {t_out['visor']} != {exp['visor']}"
            assert t_out["min_area_ratio"] >= 0.12, f"Tier {ti} min_area_ratio {t_out['min_area_ratio']} < 0.12"
            assert t_out["max_nrm_err"] < 1e-6, f"Tier {ti} max_nrm_err {t_out['max_nrm_err']} >= 1e-6"
            for part in ("seal", "face", "tread", "fittings", "digits"):
                assert t_out[part] == exp.get(part, 0), f"Tier {ti} {part} {t_out[part]} != {exp.get(part, 0)}"

        assert data["host_rev_tris"] == [38232, 18184, 7814, 7814], f"host_rev_tris={data['host_rev_tris']}"
        assert data["host_rev_far_tris"] == [38232, 18184, 7814, 1678], f"host_rev_far_tris={data['host_rev_far_tris']}"
        assert data["host_fwd_far_tris"] == [38232, 18184, 7814, 1678], f"host_fwd_far_tris={data['host_fwd_far_tris']}"
        assert data["host_deferred_tris"] == [38232, 18184, 7814, 7814], f"host_deferred_tris={data['host_deferred_tris']}"
        print("  ALL host ingestion orders (reverse, forward, FAR_LOD=0/1, deferred flush, MP reject) PASSED 100%!")


if __name__ == "__main__":
    test_rt_mesh_refine()
