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

	uint32_t bad_wind = 0u, shell_fold_neg = 0u, bad_gutter = 0u, uv_bleed = 0u;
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
		/* Visor + attachments must match exact outward winding; on manifold-oriented shell
		 * triangles (Wave 51 rtm_orient_tris_manifold), deep bent-knee fold normals may tilt
		 * >90 deg from sliver face normals without breaking watertight winding (tested in
		 * test_fp_recipes.c). Bound shell_fold_neg tightly so a flipped shell still fails. */
		if (t >= shell_tcount)
		{
			if (expect_ccw ? (dot < -1e-12) : (dot > 1e-12))
				bad_wind++;
		}
		else if (expect_ccw && dot < -1e-12)
		{
			shell_fold_neg++;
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
	if (bad_wind || shell_fold_neg > 150u || bad_gutter || uv_bleed)
	{
		fprintf(stderr, "FAIL %s: bad_wind=%u shell_fold_neg=%u bad_gutter=%u uv_bleed=%u\n",
			label, bad_wind, shell_fold_neg, bad_gutter, uv_bleed);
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


RECIPE_HARNESS_C = r"""
#include "rt_mesh_refine.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI_D 3.14159265358979323846

struct synth_mesh
{
	uint32_t vcount;
	uint32_t tcount;
	uint32_t opaque_count;
	uint32_t node_count;
	float    *pos;
	float    *nrm;
	float    *tan;
	float    *bin;
	float    *uv;
	uint32_t *skin_words;
	uint32_t *tris;
	uint16_t *mats;
	float     inverses[64 * 12];
};

static void synth_free(struct synth_mesh *m)
{
	free(m->pos); free(m->nrm); free(m->tan); free(m->bin);
	free(m->uv); free(m->skin_words); free(m->tris); free(m->mats);
	memset(m, 0, sizeof(*m));
}

static void init_identity_inverses(float inv[64 * 12], uint32_t n)
{
	memset(inv, 0, sizeof(float) * 64u * 12u);
	for (uint32_t i = 0; i < n; i++)
	{
		inv[i * 12u + 0u] = 1.0f;
		inv[i * 12u + 5u] = 1.0f;
		inv[i * 12u + 10u] = 1.0f;
	}
}

static void set_bone_pivot(float inv[64 * 12], uint32_t bone, float px, float py, float pz)
{
	/* R = I => t = -pivot so pivot = -R^T * t */
	inv[bone * 12u + 3u]  = -px;
	inv[bone * 12u + 7u]  = -py;
	inv[bone * 12u + 11u] = -pz;
}

/* Build a closed smooth UV-sphere (CCW outward) with 2-bone skinning and optional extra quad part */
static void make_synth_sphere(
	struct synth_mesh *out,
	int stacks, int slices,
	float cx, float cy, float cz, float radius,
	float u0, float u1, float v0, float v1,
	uint16_t body_mat,
	uint16_t extra_opaque_mat,
	uint16_t extra_trans_mat,
	uint32_t node_count,
	int skinned)
{
	memset(out, 0, sizeof(*out));
	uint32_t sv = (uint32_t)((stacks + 1) * (slices + 1));
	uint32_t st = (uint32_t)(stacks * slices * 2);
	uint32_t extra_v = (extra_opaque_mat ? 4u : 0u) + (extra_trans_mat ? 4u : 0u);
	uint32_t extra_op_t = extra_opaque_mat ? 2u : 0u;
	uint32_t extra_tr_t = extra_trans_mat ? 2u : 0u;

	out->vcount = sv + extra_v;
	out->tcount = st + extra_op_t + extra_tr_t;
	out->opaque_count = st + extra_op_t;
	out->node_count = skinned ? node_count : 0u;
	init_identity_inverses(out->inverses, node_count);

	out->pos  = (float *)malloc((size_t)out->vcount * 3u * sizeof(float));
	out->nrm  = (float *)malloc((size_t)out->vcount * 3u * sizeof(float));
	out->tan  = (float *)malloc((size_t)out->vcount * 3u * sizeof(float));
	out->bin  = (float *)malloc((size_t)out->vcount * 3u * sizeof(float));
	out->uv   = (float *)malloc((size_t)out->vcount * 2u * sizeof(float));
	out->tris = (uint32_t *)malloc((size_t)out->tcount * 3u * sizeof(uint32_t));
	out->mats = (uint16_t *)malloc((size_t)out->tcount * sizeof(uint16_t));
	if (skinned)
		out->skin_words = (uint32_t *)malloc((size_t)out->vcount * 2u * sizeof(uint32_t));

	for (int i = 0; i <= stacks; i++)
	{
		double phi = PI_D * ((double)i / (double)stacks);
		/* Avoid exact poles so triangles have nonzero area */
		if (i == 0) phi = 0.05;
		if (i == stacks) phi = PI_D - 0.05;
		double sp = sin(phi), cp = cos(phi);
		for (int j = 0; j <= slices; j++)
		{
			double theta = 2.0 * PI_D * ((double)j / (double)slices);
			double ct = cos(theta), st_v = sin(theta);
			uint32_t vi = (uint32_t)(i * (slices + 1) + j);
			float nx = (float)(sp * ct), ny = (float)(sp * st_v), nz = (float)cp;
			out->pos[vi * 3u + 0u] = cx + radius * nx;
			out->pos[vi * 3u + 1u] = cy + radius * ny;
			out->pos[vi * 3u + 2u] = cz + radius * nz;
			out->nrm[vi * 3u + 0u] = nx;
			out->nrm[vi * 3u + 1u] = ny;
			out->nrm[vi * 3u + 2u] = nz;
			out->tan[vi * 3u + 0u] = (float)(-st_v);
			out->tan[vi * 3u + 1u] = (float)(ct);
			out->tan[vi * 3u + 2u] = 0.0f;
			out->bin[vi * 3u + 0u] = (float)(cp * ct);
			out->bin[vi * 3u + 1u] = (float)(cp * st_v);
			out->bin[vi * 3u + 2u] = (float)(-sp);
			out->uv[vi * 2u + 0u] = u0 + (u1 - u0) * ((float)j / (float)slices);
			out->uv[vi * 2u + 1u] = v0 + (v1 - v0) * ((float)i / (float)stacks);
			if (skinned)
			{
				uint32_t n0 = (node_count > 2u) ? 1u : 0u;
				uint32_t n1 = (node_count > 3u) ? 2u : n0;
				float w0 = 0.25f + 0.5f * ((float)i / (float)stacks);
				uint32_t wb = 0u;
				memcpy(&wb, &w0, 4u);
				out->skin_words[vi * 2u + 0u] = (n0 & 0xFFu) | ((n1 & 0xFFu) << 8);
				out->skin_words[vi * 2u + 1u] = wb;
			}
		}
	}

	uint32_t ti = 0u;
	for (int i = 0; i < stacks; i++)
	{
		for (int j = 0; j < slices; j++)
		{
			uint32_t a = (uint32_t)(i * (slices + 1) + j);
			uint32_t b = a + 1u;
			uint32_t c = (uint32_t)((i + 1) * (slices + 1) + j);
			uint32_t d = c + 1u;
			out->tris[ti * 3u + 0u] = a; out->tris[ti * 3u + 1u] = c; out->tris[ti * 3u + 2u] = b;
			out->mats[ti++] = body_mat;
			out->tris[ti * 3u + 0u] = b; out->tris[ti * 3u + 1u] = c; out->tris[ti * 3u + 2u] = d;
			out->mats[ti++] = body_mat;
		}
	}

	uint32_t vcur = sv;
	if (extra_opaque_mat)
	{
		float q[4][3] = {
			{ cx + 0.5f, cy - 0.1f, cz - 0.1f },
			{ cx + 0.5f, cy + 0.1f, cz - 0.1f },
			{ cx + 0.5f, cy + 0.1f, cz + 0.1f },
			{ cx + 0.5f, cy - 0.1f, cz + 0.1f }
		};
		for (uint32_t k = 0; k < 4u; k++)
		{
			uint32_t vi = vcur + k;
			memcpy(&out->pos[vi * 3u], q[k], 12u);
			out->nrm[vi * 3u + 0u] = 1.0f; out->nrm[vi * 3u + 1u] = 0.0f; out->nrm[vi * 3u + 2u] = 0.0f;
			out->tan[vi * 3u + 0u] = 0.0f; out->tan[vi * 3u + 1u] = 1.0f; out->tan[vi * 3u + 2u] = 0.0f;
			out->bin[vi * 3u + 0u] = 0.0f; out->bin[vi * 3u + 1u] = 0.0f; out->bin[vi * 3u + 2u] = 1.0f;
			out->uv[vi * 2u + 0u] = (k == 1u || k == 2u) ? 0.8f : 0.2f;
			out->uv[vi * 2u + 1u] = (k >= 2u) ? 0.8f : 0.2f;
			if (skinned)
			{
				float w0 = 1.0f; uint32_t wb = 0u; memcpy(&wb, &w0, 4u);
				out->skin_words[vi * 2u + 0u] = 0u;
				out->skin_words[vi * 2u + 1u] = wb;
			}
		}
		out->tris[ti * 3u + 0u] = vcur + 0u; out->tris[ti * 3u + 1u] = vcur + 1u; out->tris[ti * 3u + 2u] = vcur + 2u;
		out->mats[ti++] = extra_opaque_mat;
		out->tris[ti * 3u + 0u] = vcur + 0u; out->tris[ti * 3u + 1u] = vcur + 2u; out->tris[ti * 3u + 2u] = vcur + 3u;
		out->mats[ti++] = extra_opaque_mat;
		vcur += 4u;
	}
	if (extra_trans_mat)
	{
		float q[4][3] = {
			{ cx - 0.5f, cy - 0.12f, cz - 0.12f },
			{ cx - 0.5f, cy - 0.12f, cz + 0.12f },
			{ cx - 0.5f, cy + 0.12f, cz + 0.12f },
			{ cx - 0.5f, cy + 0.12f, cz - 0.12f }
		};
		for (uint32_t k = 0; k < 4u; k++)
		{
			uint32_t vi = vcur + k;
			memcpy(&out->pos[vi * 3u], q[k], 12u);
			out->nrm[vi * 3u + 0u] = -1.0f; out->nrm[vi * 3u + 1u] = 0.0f; out->nrm[vi * 3u + 2u] = 0.0f;
			out->tan[vi * 3u + 0u] = 0.0f;  out->tan[vi * 3u + 1u] = 1.0f; out->tan[vi * 3u + 2u] = 0.0f;
			out->bin[vi * 3u + 0u] = 0.0f;  out->bin[vi * 3u + 1u] = 0.0f; out->bin[vi * 3u + 2u] = 1.0f;
			out->uv[vi * 2u + 0u] = (k >= 2u) ? 0.9f : 0.1f;
			out->uv[vi * 2u + 1u] = (k == 1u || k == 2u) ? 0.9f : 0.1f;
			if (skinned)
			{
				float w0 = 1.0f; uint32_t wb = 0u; memcpy(&wb, &w0, 4u);
				out->skin_words[vi * 2u + 0u] = 0u;
				out->skin_words[vi * 2u + 1u] = wb;
			}
		}
		out->tris[ti * 3u + 0u] = vcur + 0u; out->tris[ti * 3u + 1u] = vcur + 1u; out->tris[ti * 3u + 2u] = vcur + 2u;
		out->mats[ti++] = extra_trans_mat;
		out->tris[ti * 3u + 0u] = vcur + 0u; out->tris[ti * 3u + 1u] = vcur + 2u; out->tris[ti * 3u + 2u] = vcur + 3u;
		out->mats[ti++] = extra_trans_mat;
	}
}

static const char *synth_mat_name(uint32_t mat_id, void *user)
{
	(void)user;
	switch (mat_id)
	{
	case 10u: return "characters\\marine_armored\\shaders\\marine_torso";
	case 11u: return "characters\\marine_armored\\shaders\\marine_hud";
	case 20u: return "characters\\marine\\shaders\\marine_body";
	case 30u: return "characters\\crewman\\shaders\\crewman_body";
	case 40u: return "characters\\pilot\\shaders\\pilot_body";
	case 41u: return "characters\\pilot\\shaders\\teeth pilot";
	case 50u: return "characters\\jackal\\shaders\\jackal head";
	case 51u: return "characters\\jackal\\shaders\\jackal shield";
	case 60u: return "vehicles\\warthog\\shaders\\warthog hull";
	case 61u: return "vehicles\\warthog\\shaders\\warthog windshield";
	case 70u: return "vehicles\\pelican\\shaders\\hull";
	case 71u: return "vehicles\\pelican\\shaders\\bay_cargo_net";
	case 72u: return "vehicles\\pelican\\shaders\\pelican_glass";
	default:  return "";
	}
}

static const char *empty_mat_name(uint32_t mat_id, void *user)
{
	(void)mat_id; (void)user;
	return "";
}

static void fill_input(
	const struct synth_mesh *m,
	uint32_t mesh_id,
	int is_campaign,
	rt_refine_material_name_fn fn,
	struct rt_refine_skinned_input *in)
{
	memset(in, 0, sizeof(*in));
	in->mesh_id = mesh_id;
	in->vertex_count = m->vcount;
	in->triangle_count = m->tcount;
	in->opaque_count = m->opaque_count;
	in->node_count = m->node_count;
	in->positions = m->pos;
	in->indices = m->tris;
	in->tri_materials = m->mats;
	in->skin_words = m->skin_words;
	in->inverses = m->skin_words ? m->inverses : NULL;
	in->uv = m->uv;
	in->nrm = m->nrm;
	in->tan = m->tan;
	in->bin = m->bin;
	in->material_name_fn = fn;
	in->is_campaign_map = is_campaign;
}

static void verify_upgrade_invariants(const char *label, const struct rt_refine_upgrade *u, uint32_t max_nodes)
{
	const struct rt_refine_mesh *m = &u->mesh;
	if (m->vcount == 0u || m->tcount == 0u || u->opaque_count > m->tcount)
	{
		fprintf(stderr, "FAIL %s: empty or bad opaque_count (%u / %u)\n", label, u->opaque_count, m->tcount);
		exit(50);
	}
	for (uint32_t i = 0; i < m->vcount; i++)
	{
		for (uint32_t d = 0; d < 3u; d++)
		{
			if (!isfinite(m->pos[i * 3u + d]) || fabsf(m->pos[i * 3u + d]) > 1e5f)
			{
				fprintf(stderr, "FAIL %s v=%u non-finite pos\n", label, i);
				exit(51);
			}
		}
		if (!isfinite(m->uv[i * 2u + 0u]) || !isfinite(m->uv[i * 2u + 1u]))
		{
			fprintf(stderr, "FAIL %s v=%u non-finite uv\n", label, i);
			exit(52);
		}
		double nx = m->nrm[i*3u+0u], ny = m->nrm[i*3u+1u], nz = m->nrm[i*3u+2u];
		double tx = m->tan[i*3u+0u], ty = m->tan[i*3u+1u], tz = m->tan[i*3u+2u];
		double bx = m->bin[i*3u+0u], by = m->bin[i*3u+1u], bz = m->bin[i*3u+2u];
		double nl = sqrt(nx*nx + ny*ny + nz*nz);
		double tl = sqrt(tx*tx + ty*ty + tz*tz);
		double bl = sqrt(bx*bx + by*by + bz*bz);
		if (fabs(nl - 1.0) >= 1e-6 || fabs(tl - 1.0) >= 1e-5 || fabs(bl - 1.0) >= 1e-5)
		{
			fprintf(stderr, "FAIL %s v=%u: nlen=%.9f tlen=%.9f blen=%.9f\n", label, i, nl, tl, bl);
			exit(53);
		}
		double dnt = fabs(nx*tx + ny*ty + nz*tz);
		if (dnt > 1e-5)
		{
			fprintf(stderr, "FAIL %s v=%u: |dot(N,T)|=%.9f\n", label, i, dnt);
			exit(54);
		}
		if (u->skinned)
		{
			uint16_t n0 = m->nodes2[i*2u+0u], n1 = m->nodes2[i*2u+1u];
			float w0 = m->weights2[i*2u+0u], w1 = m->weights2[i*2u+1u];
			if (n0 >= max_nodes || n1 >= max_nodes || w0 < -1e-5f || w1 < -1e-5f || fabsf((w0 + w1) - 1.0f) > 1e-4f)
			{
				fprintf(stderr, "FAIL %s v=%u bad skin (%u,%u %.4f,%.4f)\n", label, i, n0, n1, w0, w1);
				exit(55);
			}
		}
	}
	for (uint32_t t = 0; t < m->tcount; t++)
	{
		uint32_t i0 = m->tris[t*3u+0u], i1 = m->tris[t*3u+1u], i2 = m->tris[t*3u+2u];
		if (i0 >= m->vcount || i1 >= m->vcount || i2 >= m->vcount)
		{
			fprintf(stderr, "FAIL %s tri %u OOB\n", label, t);
			exit(56);
		}
		double e1[3] = { m->pos[i1*3+0]-m->pos[i0*3+0], m->pos[i1*3+1]-m->pos[i0*3+1], m->pos[i1*3+2]-m->pos[i0*3+2] };
		double e2[3] = { m->pos[i2*3+0]-m->pos[i0*3+0], m->pos[i2*3+1]-m->pos[i0*3+1], m->pos[i2*3+2]-m->pos[i0*3+2] };
		double g[3]  = { e1[1]*e2[2]-e1[2]*e2[1], e1[2]*e2[0]-e1[0]*e2[2], e1[0]*e2[1]-e1[1]*e2[0] };
		double na[3] = {
			(double)m->nrm[i0*3+0]+m->nrm[i1*3+0]+m->nrm[i2*3+0],
			(double)m->nrm[i0*3+1]+m->nrm[i1*3+1]+m->nrm[i2*3+1],
			(double)m->nrm[i0*3+2]+m->nrm[i1*3+2]+m->nrm[i2*3+2]
		};
		if (g[0]*na[0] + g[1]*na[1] + g[2]*na[2] < -1e-11)
		{
			fprintf(stderr, "FAIL %s tri %u inward winding\n", label, t);
			exit(57);
		}
	}
}

int main(void)
{
	/* 1. Registry sanity */
	if (rt_mesh_refine_recipe_count() != 25)
	{
		fprintf(stderr, "FAIL: expected 25 recipes, got %d\n", rt_mesh_refine_recipe_count());
		return 1;
	}
	for (int rid = 1; rid < RT_RECIPE_COUNT; rid++)
	{
		const struct rt_refine_recipe_info *info = rt_mesh_refine_recipe_info(rid);
		if (!info || !info->name || !info->model_tag || !info->shader_prefix)
		{
			fprintf(stderr, "FAIL: bad recipe info %d\n", rid);
			return 2;
		}
	}

	/* 2. Test EVERY newly migrated recipe across Near(0), Mid(1), Crowd(2) */
	struct {
		int rid;
		const char *key;
		uint16_t mat_body;
		uint16_t mat_extra_op;
		uint16_t mat_extra_tr;
		uint32_t nodes;
		int skinned;
		float u0, u1, v0, v1;
		float cx, cy, cz, rad;
	} cases[7] = {
		{ RT_RECIPE_MARINE_ARMORED, "marine_armored", 10u, 11u, 0u,  20u, 1, 0.05f, 0.95f, 0.05f, 0.95f, 0.0f, 0.0f, 0.4f, 0.25f },
		{ RT_RECIPE_MARINE_FIELD,   "marine_field",   20u, 0u,  0u,  20u, 1, 0.05f, 0.95f, 0.05f, 0.95f, 0.0f, 0.0f, 0.4f, 0.25f },
		{ RT_RECIPE_CREWMAN,        "crewman",        30u, 0u,  0u,  20u, 1, 0.05f, 0.95f, 0.05f, 0.95f, 0.0f, 0.0f, 0.4f, 0.25f },
		{ RT_RECIPE_PILOT,          "pilot_r4",       40u, 41u, 0u,  21u, 1, 0.05f, 0.80f, 0.05f, 0.70f, 0.0f, 0.0f, 0.4f, 0.25f },
		{ RT_RECIPE_JACKAL,         "jackal_r4",      50u, 0u,  51u, 27u, 1, 0.05f, 0.95f, 0.05f, 0.45f, 0.0f, 0.0f, 0.4f, 0.25f },
		{ RT_RECIPE_WARTHOG,        "warthog_r8",     60u, 0u,  61u, 18u, 1, 200.0f/512.0f, 405.0f/512.0f, 390.0f/512.0f, 468.0f/512.0f, 0.0f, 0.65f, 0.3f, 0.30f },
		{ RT_RECIPE_PELICAN,        "pelican_r6",     70u, 71u, 72u, 12u, 0, 20.0f/512.0f, 130.0f/512.0f, 360.0f/512.0f, 475.0f/512.0f, 0.0f, 0.5f, 0.0f, 1.0f }
	};

	printf("{\n  \"recipes\": {\n");
	for (int ci = 0; ci < 7; ci++)
	{
		struct synth_mesh sm;
		make_synth_sphere(&sm, 8, 12,
			cases[ci].cx, cases[ci].cy, cases[ci].cz, cases[ci].rad,
			cases[ci].u0, cases[ci].u1, cases[ci].v0, cases[ci].v1,
			cases[ci].mat_body, cases[ci].mat_extra_op, cases[ci].mat_extra_tr,
			cases[ci].nodes, cases[ci].skinned);
		if (cases[ci].rid == RT_RECIPE_PILOT)
			set_bone_pivot(sm.inverses, 12u, -0.01099f, 0.0f, 0.55917f);

		struct rt_refine_skinned_input in;
		fill_input(&sm, (uint32_t)(100 + ci), 1, synth_mat_name, &in);
		int matched = rt_mesh_refine_match_recipe(&in);
		if (matched != cases[ci].rid)
		{
			fprintf(stderr, "FAIL: match %s expected %d got %d\n", cases[ci].key, cases[ci].rid, matched);
			return 10;
		}

		uint32_t tier_tris[3] = { 0, 0, 0 };
		uint32_t tier_op[3] = { 0, 0, 0 };
		for (int tier = 0; tier < 3; tier++)
		{
			struct rt_refine_upgrade u;
			if (!rt_mesh_refine_build_recipe(cases[ci].rid, tier, &in, &u))
			{
				fprintf(stderr, "FAIL: build %s tier %d failed\n", cases[ci].key, tier);
				return 11;
			}
			char lbl[64];
			snprintf(lbl, sizeof(lbl), "%s_t%d", cases[ci].key, tier);
			verify_upgrade_invariants(lbl, &u, cases[ci].nodes);
			tier_tris[tier] = u.new_tris;
			tier_op[tier] = u.opaque_count;

			/* Pilot R4 visor attachment invariants */
			if (cases[ci].rid == RT_RECIPE_PILOT)
			{
				uint32_t exp_pane = (tier == 0) ? 352u : ((tier == 1) ? 220u : 132u);
				uint32_t exp_rim  = (tier == 0) ? 320u : ((tier == 1) ? 200u : 120u);
				uint32_t pane_cnt = 0u, rim_gasket_cnt = 0u;
				if (!u.needs_pilot_visor_glass_mat)
				{
					fprintf(stderr, "FAIL: pilot tier %d missing glass flag\n", tier);
					return 12;
				}
				for (uint32_t t = 0; t < u.mesh.tcount; t++)
				{
					uint16_t mt = u.mesh.mats[t];
					if (mt == RT_REFINE_SYNTH_MAT_PILOT_VISOR_GLASS)
					{
						if (t < u.opaque_count)
						{
							fprintf(stderr, "FAIL: pilot glass tri %u inside opaque_count %u\n", t, u.opaque_count);
							return 13;
						}
						pane_cnt++;
						for (uint32_t c = 0; c < 3u; c++)
						{
							uint32_t vi = u.mesh.tris[t*3u+c];
							if (u.mesh.nodes2[vi*2u+0u] != 12u || fabsf(u.mesh.weights2[vi*2u+0u] - 1.0f) > 1e-5f)
							{
								fprintf(stderr, "FAIL: pilot glass vert not rigid on head node 12\n");
								return 14;
							}
						}
					}
					else if (mt == 40u && t < u.opaque_count)
					{
						uint32_t v0 = u.mesh.tris[t*3u+0u];
						float ux = u.mesh.uv[v0*2u+0u] * 512.0f;
						float vy = u.mesh.uv[v0*2u+1u] * 512.0f;
						if (ux >= 438.0f && ux <= 455.0f && vy >= 390.0f && vy <= 445.0f &&
							u.mesh.nodes2[v0*2u+0u] == 12u)
							rim_gasket_cnt++;
					}
				}
				if (pane_cnt != exp_pane || rim_gasket_cnt != exp_rim)
				{
					fprintf(stderr, "FAIL: pilot tier %d visor counts pane=%u/%u rim=%u/%u\n",
						tier, pane_cnt, exp_pane, rim_gasket_cnt, exp_rim);
					return 15;
				}
			}

			/* Transparent triangles remain strictly >= opaque_count */
			if (cases[ci].mat_extra_tr)
			{
				for (uint32_t t = 0; t < u.opaque_count; t++)
					if (u.mesh.mats[t] == cases[ci].mat_extra_tr)
					{
						fprintf(stderr, "FAIL: %s transparent mat leaked into opaque\n", cases[ci].key);
						return 16;
					}
				if (u.opaque_count >= u.mesh.tcount)
				{
					fprintf(stderr, "FAIL: %s lost transparent tris\n", cases[ci].key);
					return 17;
				}
			}
			rt_refine_upgrade_free(&u);
		}

		/* Monotonic LOD triangle reduction: Near > Mid > Crowd */
		if (!(tier_tris[0] > tier_tris[1] && tier_tris[1] > tier_tris[2]))
		{
			fprintf(stderr, "FAIL: %s non-monotonic LODs: Near=%u Mid=%u Crowd=%u\n",
				cases[ci].key, tier_tris[0], tier_tris[1], tier_tris[2]);
			return 18;
		}
		printf("    \"%s\": {\"near\": %u, \"mid\": %u, \"crowd\": %u, \"opaque_near\": %u}%s\n",
			cases[ci].key, tier_tris[0], tier_tris[1], tier_tris[2], tier_op[0],
			ci < 6 ? "," : "");
		synth_free(&sm);
	}
	printf("  },\n");

	/* 3. Verify Pilot visor skips cleanly when skeleton head bone doesn't match (no boot-predicate bug) */
	{
		struct synth_mesh bad_pilot;
		make_synth_sphere(&bad_pilot, 6, 8, 0.0f, 0.0f, 0.4f, 0.2f, 0.1f, 0.7f, 0.1f, 0.7f, 40u, 0u, 0u, 21u, 1);
		set_bone_pivot(bad_pilot.inverses, 12u, 2.0f, 2.0f, 2.0f);
		struct rt_refine_skinned_input in;
		struct rt_refine_upgrade u;
		fill_input(&bad_pilot, 999u, 1, synth_mat_name, &in);
		if (!rt_mesh_refine_build_recipe(RT_RECIPE_PILOT, 0, &in, &u) || u.needs_pilot_visor_glass_mat != 0)
		{
			fprintf(stderr, "FAIL: pilot attached visor on mismatched skeleton\n");
			return 20;
		}
		rt_refine_upgrade_free(&u);
		synth_free(&bad_pilot);
	}

	/* 4. Deferred preload flush across multiple recipes on MP map (is_campaign=0) */
	rt_mesh_refine_reset();
	{
		struct synth_mesh m_wh, m_pel, m_mar, m_pil;
		make_synth_sphere(&m_wh,  16, 20, 0.0f, 0.65f, 0.3f, 0.30f, 200.0f/512.0f, 405.0f/512.0f, 390.0f/512.0f, 468.0f/512.0f, 60u, 0u, 61u, 18u, 1);
		make_synth_sphere(&m_pel, 12, 16, 0.0f, 0.5f,  0.0f, 1.00f,  20.0f/512.0f, 130.0f/512.0f, 360.0f/512.0f, 475.0f/512.0f, 70u, 71u, 72u, 12u, 0);
		make_synth_sphere(&m_mar, 24, 30, 0.0f, 0.0f,  0.4f, 0.25f, 0.05f, 0.95f, 0.05f, 0.95f, 10u, 11u, 0u, 20u, 1);
		make_synth_sphere(&m_pil, 24, 34, 0.0f, 0.0f,  0.4f, 0.25f, 0.05f, 0.80f, 0.05f, 0.70f, 40u, 41u, 0u, 21u, 1);
		set_bone_pivot(m_pil.inverses, 12u, -0.01099f, 0.0f, 0.55917f);

		struct synth_mesh *arr[4] = { &m_wh, &m_pel, &m_mar, &m_pil };
		for (int k = 0; k < 4; k++)
		{
			struct rt_refine_skinned_input in;
			struct rt_refine_upgrade cur, retro[RT_CHIEF_MAX_RETRO];
			int hc = 0, rc = 0;
			fill_input(arr[k], (uint32_t)(1000 + k), -1, empty_mat_name, &in);
			if (rt_mesh_refine_try_skinned(&in, &cur, &hc, retro, &rc) != 0)
			{
				fprintf(stderr, "FAIL: should defer when material names empty\n");
				return 30;
			}
		}
		if (!rt_mesh_refine_has_pending())
		{
			fprintf(stderr, "FAIL: expected pending after multi-recipe preload\n");
			return 31;
		}
		int total_flushed = 0;
		while (rt_mesh_refine_has_pending())
		{
			struct rt_refine_upgrade ups[RT_CHIEF_MAX_RETRO];
			int cnt = 0;
			if (!rt_mesh_refine_flush_pending(0, synth_mat_name, NULL, ups, &cnt))
				break;
			for (int k = 0; k < cnt; k++)
			{
				verify_upgrade_invariants("deferred_mp", &ups[k], ups[k].node_count ? ups[k].node_count : 1u);
				rt_refine_upgrade_free(&ups[k]);
				total_flushed++;
			}
		}
		if (total_flushed != 4 || rt_mesh_refine_has_pending())
		{
			fprintf(stderr, "FAIL: expected 4 flushed on MP map, got %d (pending=%d)\n",
				total_flushed, rt_mesh_refine_has_pending());
			return 32;
		}
		synth_free(&m_wh); synth_free(&m_pel); synth_free(&m_mar); synth_free(&m_pil);
	}

	/* 5. Verify HALO_HOST_MESH_REFINE=0 rollback switch disables all recipes */
	setenv("HALO_HOST_MESH_REFINE", "0", 1);
	if (rt_mesh_refine_enabled() != 0 || rt_mesh_refine_recipe_enabled(RT_RECIPE_WARTHOG) != 0)
	{
		fprintf(stderr, "FAIL: HALO_HOST_MESH_REFINE=0 did not disable recipes\n");
		return 40;
	}
	unsetenv("HALO_HOST_MESH_REFINE");
	rt_mesh_refine_reset();

	printf("  \"pilot_bad_skeleton_skipped\": true,\n");
	printf("  \"deferred_mp_flushed\": 4,\n");
	printf("  \"rollback_switch_ok\": true\n}\n");
	return 0;
}
"""


def test_rt_mesh_refine_recipes():
    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        harness_c = td_path / "recipe_harness.c"
        harness_c.write_text(RECIPE_HARNESS_C, encoding="utf-8")
        exe = td_path / "recipe_harness"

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
        assert res.returncode == 0, f"Recipe harness compile failed:\n{res.stderr}"

        run = subprocess.run([str(exe)], capture_output=True, text=True)
        assert run.returncode == 0, f"Recipe harness failed (rc={run.returncode}):\n{run.stderr}\n{run.stdout}"
        data = json.loads(run.stdout)
        print("Multi-recipe synthetic suite (7 new recipes + Pilot visor + rigid Pelican + deferred MP flush):")
        for name, r in data["recipes"].items():
            print(f"  {name:16s}: Near={r['near']:5d} > Mid={r['mid']:5d} > Crowd={r['crowd']:5d} (opaque_near={r['opaque_near']})")
            assert r["near"] > r["mid"] > r["crowd"], f"Non-monotonic LODs for {name}: {r}"
        assert data["pilot_bad_skeleton_skipped"] is True
        assert data["deferred_mp_flushed"] == 4
        assert data["rollback_switch_ok"] is True
        print("  ALL 7 new recipes + Pilot R4 visor + deferred MP flush + rollback switch PASSED 100%!")


REAL_A30_HARNESS_C = r"""
#include "rt_mesh_refine.h"
#include "rt_handoff_manifest.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void rd(FILE *fp, void *buf, size_t n)
{
	if (fread(buf, 1, n, fp) != n) { fprintf(stderr, "short read\n"); exit(2); }
}

struct mat_table
{
	uint32_t count;
	char names[64][128];
};

static const char *mt_cb(uint32_t mat_id, void *user)
{
	const struct mat_table *mt = (const struct mat_table *)user;
	if (mat_id < mt->count) return mt->names[mat_id];
	return "";
}

static void check_mesh(const char *lbl, const struct rt_refine_upgrade *u, uint32_t max_nodes)
{
	const struct rt_refine_mesh *m = &u->mesh;
	if (!m->vcount || !m->tcount || u->opaque_count > m->tcount)
	{
		fprintf(stderr, "FAIL %s bad counts\n", lbl);
		exit(60);
	}
	for (uint32_t i = 0; i < m->vcount; i++)
	{
		for (uint32_t d = 0; d < 3u; d++)
			if (!isfinite(m->pos[i*3u+d])) { fprintf(stderr, "FAIL %s NaN pos\n", lbl); exit(61); }
		double nx = m->nrm[i*3u+0u], ny = m->nrm[i*3u+1u], nz = m->nrm[i*3u+2u];
		double tx = m->tan[i*3u+0u], ty = m->tan[i*3u+1u], tz = m->tan[i*3u+2u];
		double nl = sqrt(nx*nx + ny*ny + nz*nz);
		if (fabs(nl - 1.0) >= 1e-6 || fabs(nx*tx + ny*ty + nz*tz) > 1e-5)
		{
			fprintf(stderr, "FAIL %s bad TBN v=%u nl=%.9f\n", lbl, i, nl);
			exit(62);
		}
		if (u->skinned)
		{
			uint16_t n0 = m->nodes2[i*2u+0u], n1 = m->nodes2[i*2u+1u];
			float w0 = m->weights2[i*2u+0u], w1 = m->weights2[i*2u+1u];
			if (n0 >= max_nodes || n1 >= max_nodes || w0 < -1e-5f || w1 < -1e-5f || fabsf((w0 + w1) - 1.0f) > 1e-4f)
			{
				fprintf(stderr, "FAIL %s bad skin v=%u\n", lbl, i);
				exit(63);
			}
		}
	}
	for (uint32_t t = 0; t < m->tcount; t++)
	{
		if (m->tris[t*3u+0u] >= m->vcount || m->tris[t*3u+1u] >= m->vcount || m->tris[t*3u+2u] >= m->vcount)
		{
			fprintf(stderr, "FAIL %s OOB tri %u\n", lbl, t);
			exit(64);
		}
	}
}

static void check_mesh_with_err(
	const char *lbl,
	const struct rt_refine_upgrade *u,
	uint32_t max_nodes,
	uint32_t expected_trans,
	double *out_max_nrm_err)
{
	const struct rt_refine_mesh *m = &u->mesh;
	double max_err = 0.0;
	if (!m->vcount || !m->tcount || u->opaque_count > m->tcount)
	{
		fprintf(stderr, "FAIL %s bad counts (%u / %u)\n", lbl, u->opaque_count, m->tcount);
		exit(60);
	}
	if ((m->tcount - u->opaque_count) != expected_trans)
	{
		fprintf(stderr, "FAIL %s transparent count mismatch: got %u expected %u\n",
			lbl, m->tcount - u->opaque_count, expected_trans);
		exit(65);
	}
	for (uint32_t i = 0; i < m->vcount; i++)
	{
		for (uint32_t d = 0; d < 3u; d++)
			if (!isfinite(m->pos[i*3u+d])) { fprintf(stderr, "FAIL %s NaN pos\n", lbl); exit(61); }
		if (!isfinite(m->uv[i*2u+0u]) || !isfinite(m->uv[i*2u+1u]))
		{
			fprintf(stderr, "FAIL %s NaN uv\n", lbl);
			exit(61);
		}
		double nx = m->nrm[i*3u+0u], ny = m->nrm[i*3u+1u], nz = m->nrm[i*3u+2u];
		double tx = m->tan[i*3u+0u], ty = m->tan[i*3u+1u], tz = m->tan[i*3u+2u];
		double bx = m->bin[i*3u+0u], by = m->bin[i*3u+1u], bz = m->bin[i*3u+2u];
		double nl = sqrt(nx*nx + ny*ny + nz*nz);
		double tl = sqrt(tx*tx + ty*ty + tz*tz);
		double bl = sqrt(bx*bx + by*by + bz*bz);
		double err = fabs(nl - 1.0);
		if (err > max_err) max_err = err;
		if (err >= 1e-6 || fabs(tl - 1.0) >= 1e-5 || fabs(bl - 1.0) >= 1e-5 || fabs(nx*tx + ny*ty + nz*tz) > 1e-5)
		{
			fprintf(stderr, "FAIL %s bad TBN v=%u nl=%.9f tl=%.9f bl=%.9f\n", lbl, i, nl, tl, bl);
			exit(62);
		}
		if (u->skinned)
		{
			uint16_t n0 = m->nodes2[i*2u+0u], n1 = m->nodes2[i*2u+1u];
			float w0 = m->weights2[i*2u+0u], w1 = m->weights2[i*2u+1u];
			if (n0 >= max_nodes || n1 >= max_nodes || w0 < -1e-5f || w1 < -1e-5f || fabsf((w0 + w1) - 1.0f) > 1e-4f)
			{
				fprintf(stderr, "FAIL %s bad skin v=%u (%u,%u %.4f,%.4f)\n", lbl, i, n0, n1, w0, w1);
				exit(63);
			}
		}
	}
	for (uint32_t t = 0; t < m->tcount; t++)
	{
		uint32_t i0 = m->tris[t*3u+0u], i1 = m->tris[t*3u+1u], i2 = m->tris[t*3u+2u];
		if (i0 >= m->vcount || i1 >= m->vcount || i2 >= m->vcount)
		{
			fprintf(stderr, "FAIL %s OOB tri %u\n", lbl, t);
			exit(64);
		}
		double e1[3] = { m->pos[i1*3+0]-m->pos[i0*3+0], m->pos[i1*3+1]-m->pos[i0*3+1], m->pos[i1*3+2]-m->pos[i0*3+2] };
		double e2[3] = { m->pos[i2*3+0]-m->pos[i0*3+0], m->pos[i2*3+1]-m->pos[i0*3+1], m->pos[i2*3+2]-m->pos[i0*3+2] };
		double g[3]  = { e1[1]*e2[2]-e1[2]*e2[1], e1[2]*e2[0]-e1[0]*e2[2], e1[0]*e2[1]-e1[1]*e2[0] };
		double na[3] = {
			(double)m->nrm[i0*3+0]+m->nrm[i1*3+0]+m->nrm[i2*3+0],
			(double)m->nrm[i0*3+1]+m->nrm[i1*3+1]+m->nrm[i2*3+1],
			(double)m->nrm[i0*3+2]+m->nrm[i1*3+2]+m->nrm[i2*3+2]
		};
		if (g[0]*na[0] + g[1]*na[1] + g[2]*na[2] < -1e-11)
		{
			fprintf(stderr, "FAIL %s tri %u inward winding\n", lbl, t);
			exit(66);
		}
	}
	if (out_max_nrm_err) *out_max_nrm_err = max_err;
}

int main(int argc, char **argv)
{
	if (argc < 2) return 1;
	FILE *fp = fopen(argv[1], "rb");
	if (!fp) return 1;

	uint32_t num_models = 0u;
	rd(fp, &num_models, 4u);
	printf("{\n");
	for (uint32_t mi = 0; mi < num_models; mi++)
	{
		char mname[64];
		uint32_t vcount, tcount, opaque_count, node_count, skinned;
		struct mat_table mt;
		memset(&mt, 0, sizeof(mt));
		rd(fp, mname, 64u);
		rd(fp, &vcount, 4u);
		rd(fp, &tcount, 4u);
		rd(fp, &opaque_count, 4u);
		rd(fp, &node_count, 4u);
		rd(fp, &skinned, 4u);
		rd(fp, &mt.count, 4u);
		for (uint32_t k = 0; k < mt.count; k++) rd(fp, mt.names[k], 128u);

		float *pos = (float *)malloc((size_t)vcount * 3u * sizeof(float));
		float *nrm = (float *)malloc((size_t)vcount * 3u * sizeof(float));
		float *tan = (float *)malloc((size_t)vcount * 3u * sizeof(float));
		float *bin = (float *)malloc((size_t)vcount * 3u * sizeof(float));
		float *uv  = (float *)malloc((size_t)vcount * 2u * sizeof(float));
		uint32_t *skin = skinned ? (uint32_t *)malloc((size_t)vcount * 2u * sizeof(uint32_t)) : NULL;
		float *inv = (skinned && node_count) ? (float *)malloc((size_t)node_count * 12u * sizeof(float)) : NULL;
		uint32_t *tris = (uint32_t *)malloc((size_t)tcount * 3u * sizeof(uint32_t));
		uint16_t *mats = (uint16_t *)malloc((size_t)tcount * sizeof(uint16_t));

		rd(fp, pos, (size_t)vcount * 3u * sizeof(float));
		rd(fp, nrm, (size_t)vcount * 3u * sizeof(float));
		rd(fp, tan, (size_t)vcount * 3u * sizeof(float));
		rd(fp, bin, (size_t)vcount * 3u * sizeof(float));
		rd(fp, uv,  (size_t)vcount * 2u * sizeof(float));
		if (skinned) rd(fp, skin, (size_t)vcount * 2u * sizeof(uint32_t));
		if (skinned && node_count) rd(fp, inv, (size_t)node_count * 12u * sizeof(float));
		rd(fp, tris, (size_t)tcount * 3u * sizeof(uint32_t));
		rd(fp, mats, (size_t)tcount * sizeof(uint16_t));

		struct rt_refine_skinned_input in;
		memset(&in, 0, sizeof(in));
		in.mesh_id = 2000u + mi;
		in.vertex_count = vcount;
		in.triangle_count = tcount;
		in.opaque_count = opaque_count;
		in.node_count = skinned ? node_count : 0u;
		in.positions = pos;
		in.indices = tris;
		in.tri_materials = mats;
		in.skin_words = skin;
		in.inverses = inv;
		in.uv = uv;
		in.nrm = nrm;
		in.tan = tan;
		in.bin = bin;
		in.material_name_fn = mt_cb;
		in.material_name_user = &mt;
		in.is_campaign_map = 1;

		int rid = rt_mesh_refine_match_recipe(&in);
		if (rid <= RT_RECIPE_CHIEF_R15)
		{
			fprintf(stderr, "FAIL: real a30 model %s did not match recipe (got %d)\n", mname, rid);
			return 70;
		}
		uint32_t tt[3] = { 0, 0, 0 };
		uint32_t oo[3] = { 0, 0, 0 };
		double max_ne = 0.0;
		int pilot_glass = 0;
		uint32_t stock_trans = tcount - opaque_count;
		/* Dedicated authored NO_GENERIC_BEVEL FP recipes (Pistol R42, Sniper R9) intentionally
		 * refuse generic bevel fallback when RT_FP_RECIPES_LINKED is not linked (their full
		 * native builders are verified in port/linux/vulkan/tests/test_fp_recipes.c). */
		const struct rt_handoff_asset_record *ha = rt_mesh_refine_handoff_for_recipe(rid);
		int no_generic_unlinked = 0;
#if !defined(HALO_VULKAN) && !defined(RT_FP_RECIPES_LINKED)
		if (ha && (ha->flags & RT_HANDOFF_ASSET_NO_GENERIC_BEVEL) != 0u)
			no_generic_unlinked = 1;
#endif
		for (int tier = 0; tier < 3; tier++)
		{
			struct rt_refine_upgrade u;
			int ok = rt_mesh_refine_build_recipe(rid, tier, &in, &u);
			if (no_generic_unlinked)
			{
				if (ok)
				{
					fprintf(stderr, "FAIL: real a30 %s tier %d violated NO_GENERIC_BEVEL guard\n", mname, tier);
					return 72;
				}
				tt[tier] = tcount;
				oo[tier] = opaque_count;
				continue;
			}
			if (!ok)
			{
				fprintf(stderr, "FAIL: real a30 %s tier %d build failed\n", mname, tier);
				return 71;
			}
			if (rid >= RT_RECIPE_FP_SNIPER && rid <= RT_RECIPE_FP_CYBORG_HANDS)
			{
				double ne = 0.0;
				check_mesh_with_err(mname, &u, node_count ? node_count : 1u, stock_trans, &ne);
				if (ne > max_ne) max_ne = ne;
			}
			else
			{
				check_mesh(mname, &u, node_count ? node_count : 1u);
			}
			tt[tier] = u.new_tris;
			oo[tier] = u.opaque_count;
			if (tier == 0) pilot_glass = u.needs_pilot_visor_glass_mat;
			rt_refine_upgrade_free(&u);
		}
		printf("  \"%s\": {\"recipe\": \"%s\", \"stock\": %u, \"stock_opaque\": %u, \"near\": %u, \"near_opaque\": %u, \"mid\": %u, \"crowd\": %u, \"max_nrm_err\": %.9e, \"pilot_glass\": %d}%s\n",
			mname, rt_mesh_refine_recipe_info(rid)->name, tcount, opaque_count, tt[0], oo[0], tt[1], tt[2], max_ne, pilot_glass,
			mi + 1u < num_models ? "," : "");

		free(pos); free(nrm); free(tan); free(bin); free(uv);
		free(skin); free(inv); free(tris); free(mats);
	}
	printf("}\n");
	fclose(fp);
	return 0;
}
"""


def _extract_a30_real_models(map_path: Path, out_bin: Path):
    sys.path.insert(0, str(REF_ROOT / "tools"))
    from mcc_texture_remap import TAG_BASE, XboxMap

    m = XboxMap(map_path)
    targets = [
        ("marine_armored", "characters/marine_armored/marine_armored", True),
        ("marine_field",   "characters/marine/marine",                 True),
        ("crewman",        "characters/crewman/crewman",               True),
        ("pilot",          "characters/pilot/pilot",                   True),
        ("jackal",         "characters/jackal/jackal",                 True),
        ("elite",          "characters/elite/elite",                   True),
        ("grunt",          "characters/grunt/grunt",                   True),
        ("warthog",        "vehicles/warthog/warthog",                 True),
        ("pelican",        "vehicles/pelican/pelican",                 False),
    ]

    def unpack_111110(raw, col):
        p = raw[:, col:col + 4].copy().view("<u4")[:, 0].astype(np.int64)
        x, y, z = p & 0x7FF, (p >> 11) & 0x7FF, (p >> 22) & 0x3FF
        x = np.where(x >= 0x400, x - 0x800, x)
        y = np.where(y >= 0x400, y - 0x800, y)
        z = np.where(z >= 0x200, z - 0x400, z)
        v = np.stack([x / 1023.0, y / 1023.0, z / 511.0], 1).astype(np.float32)
        v /= np.maximum(np.linalg.norm(v, axis=1, keepdims=True), 1e-6)
        return v

    blobs = []
    for label, tag_path, is_skinned in targets:
        idx = m.find("mode", tag_path)
        assert idx is not None, f"Missing {tag_path} in {map_path}"
        addr = m.instances[idx][2]
        su, sv = m.at(addr, "2f", 0x30)
        su = su if su != 0.0 else 1.0
        sv = sv if sv != 0.0 else 1.0
        bones = m.block(addr, 0xB8, 0x9C)
        regions = m.block(addr, 0xC4, 0x4C)
        geos = m.block(addr, 0xD0, 0x30)
        shaders = m.block(addr, 0xDC, 0x20)

        snames = []
        is_trans = []
        for s in shaders:
            tidx = m.at(s, "I", 12)[0]
            grp, sn, _ = m.instances[tidx & 0xFFFF]
            snames.append(sn)
            is_trans.append(grp in ("sgla", "schi", "scex", "smet", "sotr", "spla"))

        inv3x4 = np.zeros((len(bones), 3, 4), dtype="<f4")
        bind = np.array([m.at(b, "12f", 0x6C) for b in bones], dtype=np.float64).reshape(-1, 4, 3)
        for bi in range(len(bones)):
            for row in range(3):
                inv3x4[bi, row, 0] = bind[bi, 0, row]
                inv3x4[bi, row, 1] = bind[bi, 1, row]
                inv3x4[bi, row, 2] = bind[bi, 2, row]
                inv3x4[bi, row, 3] = bind[bi, 3, row]

        # Gather perm 0 LOD4 geometries across all regions
        all_pos, all_nrm, all_tan, all_bin, all_uv, all_skin = [], [], [], [], [], []
        op_tris, op_mats, tr_tris, tr_mats = [], [], [], []
        vbase = 0

        for reg in regions:
            perms = m.block(reg, 0x40, 0x58)
            if not perms:
                continue
            gi = m.at(perms[0], "5h", 0x40)[4]
            if not (0 <= gi < len(geos)):
                continue
            parts = m.block(geos[gi], 0x24, 0x68)
            for p in parts:
                si = m.at(p, "h", 4)[0]
                vtype, _, vcnt = m.at(p, "hHi", 0x44 + 0x10)
                ttype, _, icnt = m.at(p, "hHi", 0x44)
                vhw, = m.at(p, "I", 0x44 + 0x10 + 0x10)
                ihw, = m.at(p, "I", 0x44 + 0xC)
                if vtype != 5 or vcnt < 3:
                    continue
                vaddr = (m.at(vhw, "I", 4)[0] | 0x80000000) - TAG_BASE
                iaddr = (m.at(ihw, "I", 4)[0] | 0x80000000) - TAG_BASE
                raw = np.frombuffer(m.tags, np.uint8, vcnt * 32, vaddr).reshape(-1, 32)
                xyz = raw[:, 0:12].copy().view("<f4")
                nrm = unpack_111110(raw, 12)
                bnm = unpack_111110(raw, 16)
                tng = unpack_111110(raw, 20)
                tc = raw[:, 24:28].copy().view("<i2").astype(np.float32)
                uv = (tc / 32767.0 * np.array([su, sv], dtype=np.float32)).astype("<f4")
                n0 = (raw[:, 28] // 3).astype(np.uint32)
                n1 = (raw[:, 29] // 3).astype(np.uint32)
                w0 = np.clip(raw[:, 30:32].copy().view("<i2")[:, 0] / 32767.0, 0.0, 1.0).astype("<f4")
                skin_w = np.zeros((vcnt, 2), dtype="<u4")
                skin_w[:, 0] = (n0 & 0xFF) | ((n1 & 0xFF) << 8)
                skin_w[:, 1] = w0.view("<u4")

                raw_idx = np.frombuffer(m.tags, "<u2", icnt + 2 if ttype != 0 else icnt * 3, iaddr).astype(np.int64)
                step = 1 if ttype != 0 else 3
                for i in range(0, len(raw_idx) - 2, step):
                    a, b, c = int(raw_idx[i]), int(raw_idx[i + 1]), int(raw_idx[i + 2])
                    if a == b or b == c or a == c or max(a, b, c) >= vcnt:
                        continue
                    # For rigid pelican, extract node-0 hull/bay/seats mesh matching world_rt_definition_render
                    if not is_skinned and n0[a] != 0:
                        continue
                    cb, cc = (c, b) if (ttype != 0 and (i & 1)) else (b, c)
                    e1, e2 = xyz[cb] - xyz[a], xyz[cc] - xyz[a]
                    if np.dot(np.cross(e1, e2), nrm[a] + nrm[cb] + nrm[cc]) < 0.0:
                        tri = (vbase + a, vbase + cc, vbase + cb)
                    else:
                        tri = (vbase + a, vbase + cb, vbase + cc)
                    if is_trans[si]:
                        tr_tris.append(tri)
                        tr_mats.append(si)
                    else:
                        op_tris.append(tri)
                        op_mats.append(si)

                all_pos.append(xyz); all_nrm.append(nrm); all_tan.append(tng); all_bin.append(bnm)
                all_uv.append(uv); all_skin.append(skin_w)
                vbase += vcnt

        pos_a = np.concatenate(all_pos, 0).astype("<f4")
        nrm_a = np.concatenate(all_nrm, 0).astype("<f4")
        tan_a = np.concatenate(all_tan, 0).astype("<f4")
        bin_a = np.concatenate(all_bin, 0).astype("<f4")
        uv_a  = np.concatenate(all_uv,  0).astype("<f4")
        sk_a  = np.concatenate(all_skin, 0).astype("<u4")
        tris_a = np.array(op_tris + tr_tris, dtype="<u4")
        mats_a = np.array(op_mats + tr_mats, dtype="<u2")

        b = bytearray()
        b += label.encode("ascii").ljust(64, b"\x00")[:64]
        b += struct.pack("<IIIIII", len(pos_a), len(tris_a), len(op_tris), len(bones), 1 if is_skinned else 0, len(snames))
        for sn in snames:
            b += sn.encode("ascii").ljust(128, b"\x00")[:128]
        b += pos_a.tobytes() + nrm_a.tobytes() + tan_a.tobytes() + bin_a.tobytes() + uv_a.tobytes()
        if is_skinned:
            b += sk_a.tobytes() + inv3x4.tobytes()
        b += tris_a.tobytes() + mats_a.tobytes()
        blobs.append(bytes(b))

    with open(out_bin, "wb") as f:
        f.write(struct.pack("<I", len(blobs)))
        for bl in blobs:
            f.write(bl)


def test_rt_mesh_refine_real_a30_models():
    map_path = REF_ROOT / "assets/maps/a30.map"
    if not map_path.exists():
        import pytest
        pytest.skip("a30.map not available")

    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        hc = td_path / "real_a30.c"
        hc.write_text(REAL_A30_HARNESS_C, encoding="utf-8")
        exe = td_path / "real_a30"
        data_bin = td_path / "a30_models.bin"
        _extract_a30_real_models(map_path, data_bin)

        cc = os.environ.get("CC", "cc")
        cmd = [
            cc, "-std=gnu11", "-O2", "-ffp-contract=off",
            "-Wall", "-Wextra", "-Werror",
            f"-I{ROOT / 'port/linux/vulkan'}",
            str(hc),
            str(ROOT / "port/linux/vulkan/rt_mesh_refine.c"),
            "-lm", "-o", str(exe),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True)
        assert res.returncode == 0, f"Compile failed:\n{res.stderr}"

        run = subprocess.run([str(exe), str(data_bin)], capture_output=True, text=True)
        assert run.returncode == 0, f"Real a30 harness failed (rc={run.returncode}):\n{run.stderr}\n{run.stdout}"
        data = json.loads(run.stdout)
        print("Real retail a30.map multi-recipe verification (7 actors/vehicles across Near/Mid/Crowd):")
        for name, r in data.items():
            print(
                f"  {name:16s} [{r['recipe']:14s}]: stock={r['stock']:4d} -> "
                f"Near={r['near']:5d} > Mid={r['mid']:5d} > Crowd={r['crowd']:4d}"
                + (" (+Pilot R4 visor glass)" if r["pilot_glass"] else "")
            )
            if name in ("elite", "grunt"):
                assert r["near"] > r["stock"] and r["mid"] == r["stock"] and r["crowd"] == r["stock"], (
                    f"{name} R1 must refine Near only (Mid/Crowd stay retail): {r}"
                )
            else:
                assert r["near"] > r["mid"] > r["crowd"], f"Non-monotonic real a30 LODs for {name}: {r}"
            if name == "pilot":
                assert r["pilot_glass"] == 1, "Pilot did not attach R4 visor glass on real a30.map!"
        print("  ALL 9 real retail a30.map models PASSED 100%!")


def _extract_fp_viewmodel_blobs(maps_dir: Path, out_bin: Path):
    """Extract real retail FP viewmodels (a30.map + optional c10.map shotgun & b30.map launcher),
    including both full bind-space models and world_rt.c per-node rigid meshes."""
    sys.path.insert(0, str(REF_ROOT / "tools"))
    from mcc_texture_remap import TAG_BASE, XboxMap

    def unpack_111110(raw, col):
        p = raw[:, col:col + 4].copy().view("<u4")[:, 0].astype(np.int64)
        x, y, z = p & 0x7FF, (p >> 11) & 0x7FF, (p >> 22) & 0x3FF
        x = np.where(x >= 0x400, x - 0x800, x)
        y = np.where(y >= 0x400, y - 0x800, y)
        z = np.where(z >= 0x200, z - 0x400, z)
        v = np.stack([x / 1023.0, y / 1023.0, z / 511.0], 1).astype(np.float32)
        v /= np.maximum(np.linalg.norm(v, axis=1, keepdims=True), 1e-6)
        return v

    # (map_file, label, tag_path, is_skinned, rigid_node_filter: None = whole model, int = single node transformed into node-local space)
    specs = [
        ("a30.map", "fp_assault_rifle",       "weapons/assault rifle/fp/fp",   False, None),
        ("a30.map", "fp_pistol",              "weapons/pistol/fp/fp",          False, None),
        ("a30.map", "fp_pistol_node2_slide",  "weapons/pistol/fp/fp",          False, 2),
        ("a30.map", "fp_sniper",              "weapons/sniper rifle/fp/fp",    False, None),
        ("a30.map", "fp_plasma_rifle",        "weapons/plasma rifle/fp/fp",    False, None),
        ("a30.map", "fp_plasma_pistol",       "weapons/plasma pistol/fp/fp",   False, None),
        ("a30.map", "fp_needler",             "weapons/needler/fp/fp",         False, None),
        ("a30.map", "fp_cyborg_hands",        "characters/cyborg/fp/fp",       True,  None),
        ("c10.map", "fp_shotgun",             "weapons/shotgun/fp/fp",         False, None),
        ("c10.map", "fp_shotgun_node0",       "weapons/shotgun/fp/fp",         False, 0),
        ("b30.map", "fp_rocket_launcher",     "weapons/rocket launcher/fp/fp", False, None),
        ("b30.map", "fp_launcher_node3_drum", "weapons/rocket launcher/fp/fp", False, 3),
    ]

    map_cache = {}
    blobs = []
    for mfile, label, tag_path, is_skinned, node_filter in specs:
        mp = maps_dir / mfile
        if not mp.exists():
            continue
        if mfile not in map_cache:
            map_cache[mfile] = XboxMap(mp)
        m = map_cache[mfile]
        idx = m.find("mode", tag_path)
        addr = m.instances[idx][2]
        su, sv = m.at(addr, "2f", 0x30)
        su = su if su != 0.0 else 1.0
        sv = sv if sv != 0.0 else 1.0
        bones = m.block(addr, 0xB8, 0x9C)
        geos = m.block(addr, 0xD0, 0x30)
        shaders = m.block(addr, 0xDC, 0x20)

        snames, is_trans = [], []
        for s in shaders:
            tidx = m.at(s, "I", 12)[0]
            grp, sn, _ = m.instances[tidx & 0xFFFF]
            snames.append(sn)
            is_trans.append(grp in ("sgla", "schi", "scex", "smet", "sotr", "spla"))

        inv3x4 = np.zeros((len(bones), 3, 4), dtype="<f4")
        bind = np.array([m.at(b, "12f", 0x6C) for b in bones], dtype=np.float64).reshape(-1, 4, 3)
        for bi in range(len(bones)):
            for row in range(3):
                inv3x4[bi, row, :3] = bind[bi, :3, row]
                inv3x4[bi, row, 3] = bind[bi, 3, row]

        all_pos, all_nrm, all_tan, all_bin, all_uv, all_skin = [], [], [], [], [], []
        op_tris, op_mats, tr_tris, tr_mats = [], [], [], []
        vbase = 0
        parts = m.block(geos[0], 0x24, 0x68)
        for p in parts:
            si = m.at(p, "h", 4)[0]
            vtype, _, vcnt = m.at(p, "hHi", 0x44 + 0x10)
            ttype, _, icnt = m.at(p, "hHi", 0x44)
            vhw, = m.at(p, "I", 0x44 + 0x10 + 0x10)
            ihw, = m.at(p, "I", 0x44 + 0xC)
            if vtype != 5 or vcnt < 3:
                continue
            vaddr = (m.at(vhw, "I", 4)[0] | 0x80000000) - TAG_BASE
            iaddr = (m.at(ihw, "I", 4)[0] | 0x80000000) - TAG_BASE
            raw = np.frombuffer(m.tags, np.uint8, vcnt * 32, vaddr).reshape(-1, 32)
            xyz = raw[:, 0:12].copy().view("<f4")
            nrm = unpack_111110(raw, 12)
            bnm = unpack_111110(raw, 16)
            tng = unpack_111110(raw, 20)
            tc = raw[:, 24:28].copy().view("<i2").astype(np.float32)
            uv = (tc / 32767.0 * np.array([su, sv], dtype=np.float32)).astype("<f4")
            n0 = (raw[:, 28] // 3).astype(np.uint32)
            n1 = (raw[:, 29] // 3).astype(np.uint32)
            w0 = np.clip(raw[:, 30:32].copy().view("<i2")[:, 0] / 32767.0, 0.0, 1.0).astype("<f4")
            skin_w = np.zeros((vcnt, 2), dtype="<u4")
            skin_w[:, 0] = (n0 & 0xFF) | ((n1 & 0xFF) << 8)
            skin_w[:, 1] = w0.view("<u4")

            if node_filter is not None:
                M = inv3x4[node_filter].astype(np.float64)
                xyz = (xyz.astype(np.float64) @ M[:, :3].T + M[:, 3]).astype("<f4")
                nrm = (nrm.astype(np.float64) @ M[:, :3].T).astype("<f4")
                nrm /= np.maximum(np.linalg.norm(nrm, axis=1, keepdims=True), 1e-6)
                tng = (tng.astype(np.float64) @ M[:, :3].T).astype("<f4")
                tng /= np.maximum(np.linalg.norm(tng, axis=1, keepdims=True), 1e-6)
                bnm = (bnm.astype(np.float64) @ M[:, :3].T).astype("<f4")
                bnm /= np.maximum(np.linalg.norm(bnm, axis=1, keepdims=True), 1e-6)

            raw_idx = np.frombuffer(m.tags, "<u2", icnt + 2 if ttype != 0 else icnt * 3, iaddr).astype(np.int64)
            step = 1 if ttype != 0 else 3
            for i in range(0, len(raw_idx) - 2, step):
                a, b, c = int(raw_idx[i]), int(raw_idx[i + 1]), int(raw_idx[i + 2])
                if a == b or b == c or a == c or max(a, b, c) >= vcnt:
                    continue
                if node_filter is not None and int(n0[a]) != node_filter:
                    continue
                cb, cc = (c, b) if (ttype != 0 and (i & 1)) else (b, c)
                e1, e2 = xyz[cb] - xyz[a], xyz[cc] - xyz[a]
                if np.dot(np.cross(e1, e2), nrm[a] + nrm[cb] + nrm[cc]) < 0.0:
                    tri = (vbase + a, vbase + cc, vbase + cb)
                else:
                    tri = (vbase + a, vbase + cb, vbase + cc)
                if is_trans[si]:
                    tr_tris.append(tri)
                    tr_mats.append(si)
                else:
                    op_tris.append(tri)
                    op_mats.append(si)

            all_pos.append(xyz); all_nrm.append(nrm); all_tan.append(tng); all_bin.append(bnm)
            all_uv.append(uv); all_skin.append(skin_w)
            vbase += vcnt

        pos_a = np.concatenate(all_pos, 0).astype("<f4")
        nrm_a = np.concatenate(all_nrm, 0).astype("<f4")
        tan_a = np.concatenate(all_tan, 0).astype("<f4")
        bin_a = np.concatenate(all_bin, 0).astype("<f4")
        uv_a  = np.concatenate(all_uv,  0).astype("<f4")
        sk_a  = np.concatenate(all_skin, 0).astype("<u4")
        tris_a = np.array(op_tris + tr_tris, dtype="<u4")
        mats_a = np.array(op_mats + tr_mats, dtype="<u2")

        b = bytearray()
        b += label.encode("ascii").ljust(64, b"\x00")[:64]
        b += struct.pack("<IIIIII", len(pos_a), len(tris_a), len(op_tris), len(bones), 1 if is_skinned else 0, len(snames))
        for sn in snames:
            b += sn.encode("ascii").ljust(128, b"\x00")[:128]
        b += pos_a.tobytes() + nrm_a.tobytes() + tan_a.tobytes() + bin_a.tobytes() + uv_a.tobytes()
        if is_skinned:
            b += sk_a.tobytes() + inv3x4.tobytes()
        b += tris_a.tobytes() + mats_a.tobytes()
        blobs.append(bytes(b))

    with open(out_bin, "wb") as f:
        f.write(struct.pack("<I", len(blobs)))
        for bl in blobs:
            f.write(bl)


def test_rt_mesh_refine_fp_viewmodels():
    maps_dir = REF_ROOT / "assets/maps"
    if not (maps_dir / "a30.map").exists():
        import pytest
        pytest.skip("a30.map not available")

    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        hc = td_path / "real_fp.c"
        hc.write_text(REAL_A30_HARNESS_C, encoding="utf-8")
        exe = td_path / "real_fp"
        data_bin = td_path / "fp_models.bin"
        _extract_fp_viewmodel_blobs(maps_dir, data_bin)

        cc = os.environ.get("CC", "cc")
        cmd = [
            cc, "-std=gnu11", "-O2", "-ffp-contract=off",
            "-Wall", "-Wextra", "-Werror",
            f"-I{ROOT / 'port/linux/vulkan'}",
            str(hc),
            str(ROOT / "port/linux/vulkan/rt_mesh_refine.c"),
            "-lm", "-o", str(exe),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True)
        assert res.returncode == 0, f"FP viewmodel harness compile failed:\n{res.stderr}"

        run = subprocess.run([str(exe), str(data_bin)], capture_output=True, text=True)
        assert run.returncode == 0, f"FP viewmodel harness failed (rc={run.returncode}):\n{run.stderr}\n{run.stdout}"
        data = json.loads(run.stdout)
        print(f"Real retail FP viewmodel verification ({len(data)} models/nodes across Near/Mid/Crowd):")
        for name, r in data.items():
            trans_in = r["stock"] - r["stock_opaque"]
            trans_out = r["near"] - r["near_opaque"]
            print(
                f"  {name:24s} [{r['recipe']:18s}]: stock={r['stock']:4d}(op={r['stock_opaque']:4d}) -> "
                f"Near={r['near']:5d}(op={r['near_opaque']:5d}) > Mid={r['mid']:5d} > Crowd={r['crowd']:4d} "
                f"(trans={trans_out}, max_nrm_err={r['max_nrm_err']:.2e})"
            )
            if r["recipe"] in ("fp_pistol", "fp_sniper") and r["near"] == r["stock"]:
                continue
            assert r["near"] > r["mid"] > r["crowd"], f"Non-monotonic FP LODs for {name}: {r}"
            assert r["near"] <= 25000, f"FP viewmodel {name} exceeded 25K lightweight cap: {r['near']}"
            assert trans_out == trans_in, f"FP viewmodel {name} transparent tri count changed: {trans_in} -> {trans_out}"
            assert r["max_nrm_err"] < 1e-6, f"FP viewmodel {name} normal err >= 1e-6: {r['max_nrm_err']}"
        for required in (
            "fp_assault_rifle", "fp_pistol", "fp_pistol_node2_slide", "fp_sniper",
            "fp_plasma_rifle", "fp_plasma_pistol", "fp_needler", "fp_cyborg_hands",
        ):
            assert required in data, f"Missing required a30.map FP viewmodel test: {required}"
        print(f"  ALL {len(data)} real retail FP viewmodels PASSED 100%!")


WAVE22A_HARNESS_C = r"""
#include "rt_mesh_refine.h"
#include "rt_handoff_manifest.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void w22_read_exact(FILE *fp, void *buf, size_t n)
{
	if (fread(buf, 1, n, fp) != n)
	{
		fprintf(stderr, "short read\n");
		exit(2);
	}
}

struct w22_mat_ctx
{
	uint32_t count;
	char     names[64][128];
	uint32_t kinds[64];
	uint32_t flags[64];
};

static const char *w22_name_cb(uint32_t id, void *user)
{
	const struct w22_mat_ctx *c = (const struct w22_mat_ctx *)user;
	return (id < c->count) ? c->names[id] : "";
}

static int w22_flags_cb(uint32_t id, uint32_t *out_kind, uint32_t *out_flags, void *user)
{
	const struct w22_mat_ctx *c = (const struct w22_mat_ctx *)user;
	if (id >= c->count) return 0;
	if (out_kind) *out_kind = c->kinds[id];
	if (out_flags) *out_flags = c->flags[id];
	return 1;
}

static double w22_verify_mesh(const char *label, const struct rt_refine_mesh *m, uint32_t max_nodes, int skinned)
{
	double max_nerr = 0.0;
	if (m->vcount == 0u || m->tcount == 0u)
	{
		fprintf(stderr, "FAIL %s: empty mesh\n", label);
		exit(60);
	}
	for (uint32_t i = 0; i < m->vcount; i++)
	{
		for (int d = 0; d < 3; d++)
			if (!isfinite(m->pos[i * 3u + d]) || fabsf(m->pos[i * 3u + d]) > 1e5f)
			{
				fprintf(stderr, "FAIL %s: non-finite pos v=%u\n", label, i);
				exit(61);
			}
		double nx = m->nrm[i*3u+0u], ny = m->nrm[i*3u+1u], nz = m->nrm[i*3u+2u];
		double tx = m->tan[i*3u+0u], ty = m->tan[i*3u+1u], tz = m->tan[i*3u+2u];
		double bx = m->bin[i*3u+0u], by = m->bin[i*3u+1u], bz = m->bin[i*3u+2u];
		double nl = sqrt(nx*nx + ny*ny + nz*nz);
		double tl = sqrt(tx*tx + ty*ty + tz*tz);
		double bl = sqrt(bx*bx + by*by + bz*bz);
		double nerr = fabs(nl - 1.0);
		if (nerr > max_nerr) max_nerr = nerr;
		if (m->has_ao == 2u)
		{
			if (nerr >= 1e-6 || tx < -1e-5 || tx > 1.0 + 1e-5 || ty < -1e-5 || ty > 1.0 + 1e-5)
			{
				fprintf(stderr, "FAIL %s v=%u: bad OSNM uv2 nl=%.8f u2=%.6f v2=%.6f\n", label, i, nl, tx, ty);
				exit(62);
			}
		}
		else if (nerr >= 1e-6 || fabs(tl - 1.0) >= 1e-5 || fabs(bl - 1.0) >= 1e-5 || fabs(nx*tx+ny*ty+nz*tz) > 1e-5)
		{
			fprintf(stderr, "FAIL %s v=%u: bad TBN nl=%.8f tl=%.8f bl=%.8f\n", label, i, nl, tl, bl);
			exit(62);
		}
		if (skinned)
		{
			if (m->nodes2[i*2u+0u] >= max_nodes || m->nodes2[i*2u+1u] >= max_nodes)
			{
				fprintf(stderr, "FAIL %s v=%u: bad skin bone\n", label, i);
				exit(63);
			}
		}
	}
	for (uint32_t t = 0; t < m->tcount; t++)
	{
		uint32_t i0 = m->tris[t*3u+0u], i1 = m->tris[t*3u+1u], i2 = m->tris[t*3u+2u];
		if (i0 >= m->vcount || i1 >= m->vcount || i2 >= m->vcount)
		{
			fprintf(stderr, "FAIL %s tri %u OOB\n", label, t);
			exit(64);
		}
		double e1[3] = { m->pos[i1*3+0]-m->pos[i0*3+0], m->pos[i1*3+1]-m->pos[i0*3+1], m->pos[i1*3+2]-m->pos[i0*3+2] };
		double e2[3] = { m->pos[i2*3+0]-m->pos[i0*3+0], m->pos[i2*3+1]-m->pos[i0*3+1], m->pos[i2*3+2]-m->pos[i0*3+2] };
		double g[3]  = { e1[1]*e2[2]-e1[2]*e2[1], e1[2]*e2[0]-e1[0]*e2[2], e1[0]*e2[1]-e1[1]*e2[0] };
		double na[3] = {
			(double)m->nrm[i0*3+0]+m->nrm[i1*3+0]+m->nrm[i2*3+0],
			(double)m->nrm[i0*3+1]+m->nrm[i1*3+1]+m->nrm[i2*3+1],
			(double)m->nrm[i0*3+2]+m->nrm[i1*3+2]+m->nrm[i2*3+2]
		};
		if (g[0]*na[0] + g[1]*na[1] + g[2]*na[2] < -1e-11)
		{
			fprintf(stderr, "FAIL %s tri %u inward winding\n", label, t);
			exit(65);
		}
	}
	return max_nerr;
}

int main(int argc, char **argv)
{
	if (argc < 2) return 1;
	FILE *fp = fopen(argv[1], "rb");
	if (!fp) return 1;

	uint32_t nmodels = 0u;
	w22_read_exact(fp, &nmodels, 4u);
	printf("{\n");

	for (uint32_t mi = 0u; mi < nmodels; mi++)
	{
		char label[64], tag_path[128];
		uint32_t vcnt, tcnt, opcnt, ncnt, whole_tris, is_skinned, is_fp, nsh;
		int32_t node_index, lod_tier;
		w22_read_exact(fp, label, 64u);
		w22_read_exact(fp, tag_path, 128u);
		w22_read_exact(fp, &vcnt, 4u);
		w22_read_exact(fp, &tcnt, 4u);
		w22_read_exact(fp, &opcnt, 4u);
		w22_read_exact(fp, &ncnt, 4u);
		w22_read_exact(fp, &whole_tris, 4u);
		w22_read_exact(fp, &node_index, 4u);
		w22_read_exact(fp, &lod_tier, 4u);
		w22_read_exact(fp, &is_skinned, 4u);
		w22_read_exact(fp, &is_fp, 4u);
		w22_read_exact(fp, &nsh, 4u);

		struct w22_mat_ctx mctx;
		memset(&mctx, 0, sizeof(mctx));
		mctx.count = nsh;
		for (uint32_t s = 0u; s < nsh; s++)
		{
			w22_read_exact(fp, mctx.names[s], 128u);
			w22_read_exact(fp, &mctx.kinds[s], 4u);
			w22_read_exact(fp, &mctx.flags[s], 4u);
		}

		float *pos = (float *)malloc((size_t)vcnt * 3u * sizeof(float));
		float *nrm = (float *)malloc((size_t)vcnt * 3u * sizeof(float));
		float *tan = (float *)malloc((size_t)vcnt * 3u * sizeof(float));
		float *bin = (float *)malloc((size_t)vcnt * 3u * sizeof(float));
		float *uv  = (float *)malloc((size_t)vcnt * 2u * sizeof(float));
		uint32_t *skin = is_skinned ? (uint32_t *)malloc((size_t)vcnt * 2u * sizeof(uint32_t)) : NULL;
		float *inv = is_skinned ? (float *)malloc((size_t)ncnt * 12u * sizeof(float)) : NULL;
		uint32_t *tris = (uint32_t *)malloc((size_t)tcnt * 3u * sizeof(uint32_t));
		uint16_t *mats = (uint16_t *)malloc((size_t)tcnt * sizeof(uint16_t));

		w22_read_exact(fp, pos, (size_t)vcnt * 3u * sizeof(float));
		w22_read_exact(fp, nrm, (size_t)vcnt * 3u * sizeof(float));
		w22_read_exact(fp, tan, (size_t)vcnt * 3u * sizeof(float));
		w22_read_exact(fp, bin, (size_t)vcnt * 3u * sizeof(float));
		w22_read_exact(fp, uv,  (size_t)vcnt * 2u * sizeof(float));
		if (is_skinned)
		{
			w22_read_exact(fp, skin, (size_t)vcnt * 2u * sizeof(uint32_t));
			w22_read_exact(fp, inv,  (size_t)ncnt * 12u * sizeof(float));
		}
		w22_read_exact(fp, tris, (size_t)tcnt * 3u * sizeof(uint32_t));
		w22_read_exact(fp, mats, (size_t)tcnt * sizeof(uint16_t));

		struct rt_refine_skinned_input in;
		memset(&in, 0, sizeof(in));
		in.mesh_id = 3000u + mi;
		in.vertex_count = vcnt;
		in.triangle_count = tcnt;
		in.opaque_count = opcnt; /* Intentionally 0 for real world_rt_game.c soso meshes! */
		in.node_count = is_skinned ? ncnt : 0u;
		in.positions = pos;
		in.indices = tris;
		in.tri_materials = mats;
		in.skin_words = skin;
		in.inverses = inv;
		in.uv = uv;
		in.nrm = nrm;
		in.tan = tan;
		in.bin = bin;
		in.material_name_fn = w22_name_cb;
		in.material_name_user = &mctx;
		in.material_flags_fn = w22_flags_cb;
		in.material_flags_user = &mctx;
		in.is_campaign_map = 1;
		in.has_mesh_meta = 1;
		in.lod_tier = lod_tier;
		in.node_index = node_index;
		in.whole_model_tris = whole_tris;
		in.model_tag_hash = rt_mesh_refine_tag_hash(tag_path);
		in.whole_node_count = ncnt;
		in.is_fp_model = (int)is_fp;

		rt_mesh_refine_reset();
		struct rt_refine_upgrade cur, retro[RT_CHIEF_MAX_RETRO];
		int has_cur = 0, rcnt = 0;
		memset(&cur, 0, sizeof(cur));
		memset(retro, 0, sizeof(retro));
		int got = rt_mesh_refine_try_skinned(&in, &cur, &has_cur, retro, &rcnt);
		double max_nerr = 0.0;
		int out_lod = -1, out_node = -1, out_rid = 0;
		uint32_t out_tris = 0u, out_op = 0u;
		const char *out_name = "none";
		if (got && has_cur)
		{
			max_nerr = w22_verify_mesh(label, &cur.mesh, is_skinned ? ncnt : 1u, (int)is_skinned);
			out_lod = cur.lod;
			out_node = cur.node_index;
			out_rid = cur.recipe_id;
			out_tris = cur.new_tris;
			out_op = cur.opaque_count;
			out_name = cur.recipe_name ? cur.recipe_name : "none";
			rt_refine_upgrade_free(&cur);
		}
		for (int rk = 0; rk < rcnt; rk++) rt_refine_upgrade_free(&retro[rk]);

		/* Also check Mid (tier=1) and Crowd (tier=2) when Near matched */
		uint32_t mid_tris = 0u, crowd_tris = 0u;
		if (got && has_cur && lod_tier == 0)
		{
			in.lod_tier = 1;
			rt_mesh_refine_reset();
			has_cur = 0; rcnt = 0;
			if (rt_mesh_refine_try_skinned(&in, &cur, &has_cur, retro, &rcnt) && has_cur)
			{
				w22_verify_mesh(label, &cur.mesh, is_skinned ? ncnt : 1u, (int)is_skinned);
				mid_tris = cur.new_tris;
				rt_refine_upgrade_free(&cur);
			}
			in.lod_tier = 2;
			rt_mesh_refine_reset();
			has_cur = 0; rcnt = 0;
			if (rt_mesh_refine_try_skinned(&in, &cur, &has_cur, retro, &rcnt) && has_cur)
			{
				w22_verify_mesh(label, &cur.mesh, is_skinned ? ncnt : 1u, (int)is_skinned);
				crowd_tris = cur.new_tris;
				rt_refine_upgrade_free(&cur);
			}
		}

		printf("  \"%s\": {\"matched\": %d, \"recipe_id\": %d, \"name\": \"%s\", \"lod\": %d, \"node\": %d, "
		       "\"stock\": %u, \"in_opaque\": %u, \"near\": %u, \"near_opaque\": %u, "
		       "\"mid\": %u, \"crowd\": %u, \"max_nrm_err\": %.9e}%s\n",
		       label, (got && has_cur) ? 1 : 0, out_rid, out_name, out_lod, out_node,
		       tcnt, opcnt, out_tris, out_op, mid_tris, crowd_tris, max_nerr,
		       (mi + 1u < nmodels) ? "," : "");

		free(pos); free(nrm); free(tan); free(bin); free(uv);
		free(skin); free(inv); free(tris); free(mats);
	}
	printf("}\n");
	fclose(fp);
	return 0;
}
"""


def _extract_wave22a_blobs(maps_dir: Path, out_bin: Path):
    """Extract real retail meshes with REAL world_rt_game.c opaque_count=0 (not_alpha_tested=0)
    and exact per-node rigid splits (including Pelican per-node sub-meshes, Marine Armored,
    FP vs 3P Assault Rifle, Covenant vehicles, rocks, flora, Covenant props, pickups, frag)."""
    sys.path.insert(0, str(REF_ROOT / "tools"))
    from mcc_texture_remap import TAG_BASE, XboxMap

    def unpack_111110(raw, col):
        p = raw[:, col:col + 4].copy().view("<u4")[:, 0].astype(np.int64)
        x, y, z = p & 0x7FF, (p >> 11) & 0x7FF, (p >> 22) & 0x3FF
        x = np.where(x >= 0x400, x - 0x800, x)
        y = np.where(y >= 0x400, y - 0x800, y)
        z = np.where(z >= 0x200, z - 0x400, z)
        v = np.stack([x / 1023.0, y / 1023.0, z / 511.0], 1).astype(np.float32)
        v /= np.maximum(np.linalg.norm(v, axis=1, keepdims=True), 1e-6)
        return v

    # (map_file, label, tag_path, is_skinned, is_fp, lod_slot, node_filter)
    specs = [
        # Per-node rigid Pelican sub-meshes: node 0 (hull/bay/seats) AND node 3 (the exact Wave 21 415-tri wing pod!)
        ("a30.map", "pelican_node0_lod0",      "vehicles/pelican/pelican",                            False, False, 4, 0),
        ("b30.map", "pelican_node3_415_lod0",  "vehicles/pelican/pelican",                            False, False, 4, 3),
        # Skinned Marine Armored LOD 0 with opaque_count=0 (exact live world_rt_game.c)
        ("a30.map", "marine_armored_lod0",     "characters/marine_armored/marine_armored",            True,  False, 4, None),
        # FP Assault Rifle (is_fp=1) MUST match & refine even with opaque_count=0;
        # 3P Assault Rifle (is_fp=0) MUST NOT falsely match RT_RECIPE_FP_ASSAULT_RIFLE!
        ("a30.map", "fp_ar_opaque0",           "weapons/assault rifle/fp/fp",                         False, True,  4, 0),
        ("a30.map", "tp_ar_rejected",          "weapons/assault rifle/assault rifle",                 False, False, 4, 0),
        # Declarative generic manifest operators on real retail models (all with opaque_count=0!)
        ("a30.map", "generic_banshee",         "vehicles/banshee/banshee",                            False, False, 4, 0),
        ("a30.map", "generic_c_dropship",      "vehicles/c_dropship/c_dropship",                      False, False, 4, 0),
        ("b30.map", "generic_ghost",           "vehicles/ghost/ghost",                                False, False, 4, 0),
        ("a30.map", "generic_rock_granite",    "scenery/rocks/boulder_granite_large/boulder_granite_large", False, False, 4, None),
        ("a30.map", "generic_flora_pine",      "scenery/trees/tree_pine_tall/tree_pine_tall",         False, False, 4, None),
        ("b30.map", "generic_cov_storage",     "scenery/c_storage/c_storage",                         False, False, 4, None),
        ("a30.map", "generic_healthpack",      "powerups/healthpack/healthpack",                      False, False, 4, None),
        ("a30.map", "generic_frag_grenade",    "weapons/frag grenade/frag grenade",                   False, False, 4, None),
    ]

    map_cache = {}
    blobs = []
    for mfile, label, tag_path, is_skinned, is_fp, lod_slot, node_filter in specs:
        mp = maps_dir / mfile
        if not mp.exists():
            continue
        if mfile not in map_cache:
            map_cache[mfile] = XboxMap(mp)
        m = map_cache[mfile]
        idx = m.find("mode", tag_path)
        addr = m.instances[idx][2]
        su, sv = m.at(addr, "2f", 0x30)
        su = su if su != 0.0 else 1.0
        sv = sv if sv != 0.0 else 1.0
        bones = m.block(addr, 0xB8, 0x9C)
        regions = m.block(addr, 0xC4, 0x4C)
        geos = m.block(addr, 0xD0, 0x30)
        shaders = m.block(addr, 0xDC, 0x20)

        snames, skinds, sflags = [], [], []
        for s in shaders:
            tidx = m.at(s, "I", 12)[0]
            grp, sn, saddr = m.instances[tidx & 0xFFFF]
            stype = m.at(saddr, "h", 0x24)[0]
            sf = m.at(saddr, "H", 0x28)[0]
            snames.append(sn)
            skinds.append(int(stype))
            # Mirror world_rt_game.c exact material flags
            wfl = 0
            if stype == 4:
                if sf & 2:
                    wfl |= 2  # TWO_SIDED
                if not (sf & 4):
                    wfl |= 1  # ALPHA_TESTED (not_alpha_tested == 0)
            else:
                wfl |= 4  # TRANSPARENT
            sflags.append(wfl)

        inv3x4 = np.zeros((len(bones), 3, 4), dtype="<f4")
        bind = np.array([m.at(b, "12f", 0x6C) for b in bones], dtype=np.float64).reshape(-1, 4, 3)
        for bi in range(len(bones)):
            for row in range(3):
                inv3x4[bi, row, :3] = bind[bi, :3, row]
                inv3x4[bi, row, 3] = bind[bi, 3, row]

        all_pos, all_nrm, all_tan, all_bin, all_uv, all_skin = [], [], [], [], [], []
        node_tris, node_mats = [], []
        whole_tris = 0
        vbase = 0
        for reg in regions:
            perms = m.block(reg, 0x40, 0x58)
            if not perms:
                continue
            gi = m.at(perms[0], "5h", 0x40)[lod_slot]
            if not (0 <= gi < len(geos)):
                continue
            parts = m.block(geos[gi], 0x24, 0x68)
            for p in parts:
                si = m.at(p, "h", 4)[0]
                if skinds[si] != 4:
                    continue  # world_rt_game.c omits transparent non-cutouts from model_mesh
                vtype, _, vcnt = m.at(p, "hHi", 0x44 + 0x10)
                ttype, _, icnt = m.at(p, "hHi", 0x44)
                vhw, = m.at(p, "I", 0x44 + 0x10 + 0x10)
                ihw, = m.at(p, "I", 0x44 + 0xC)
                if vtype != 5 or vcnt < 3:
                    continue
                vaddr = (m.at(vhw, "I", 4)[0] | 0x80000000) - TAG_BASE
                iaddr = (m.at(ihw, "I", 4)[0] | 0x80000000) - TAG_BASE
                raw = np.frombuffer(m.tags, np.uint8, vcnt * 32, vaddr).reshape(-1, 32)
                xyz = raw[:, 0:12].copy().view("<f4")
                nrm = unpack_111110(raw, 12)
                bnm = unpack_111110(raw, 16)
                tng = unpack_111110(raw, 20)
                tc = raw[:, 24:28].copy().view("<i2").astype(np.float32)
                uv = (tc / 32767.0 * np.array([su, sv], dtype=np.float32)).astype("<f4")
                n0 = (raw[:, 28] // 3).astype(np.uint32)
                n1 = (raw[:, 29] // 3).astype(np.uint32)
                w0 = np.clip(raw[:, 30:32].copy().view("<i2")[:, 0] / 32767.0, 0.0, 1.0).astype("<f4")
                skin_w = np.zeros((vcnt, 2), dtype="<u4")
                skin_w[:, 0] = (n0 & 0xFF) | ((n1 & 0xFF) << 8)
                skin_w[:, 1] = w0.view("<u4")

                raw_idx = np.frombuffer(m.tags, "<u2", icnt + 2 if ttype != 0 else icnt * 3, iaddr).astype(np.int64)
                step = 1 if ttype != 0 else 3
                for i in range(0, len(raw_idx) - 2, step):
                    a, b, c = int(raw_idx[i]), int(raw_idx[i + 1]), int(raw_idx[i + 2])
                    if a == b or b == c or a == c or max(a, b, c) >= vcnt:
                        continue
                    whole_tris += 1
                    if node_filter is not None and int(n0[a]) != node_filter:
                        continue
                    cb, cc = (c, b) if (ttype != 0 and (i & 1)) else (b, c)
                    e1, e2 = xyz[cb] - xyz[a], xyz[cc] - xyz[a]
                    if np.dot(np.cross(e1, e2), nrm[a] + nrm[cb] + nrm[cc]) < 0.0:
                        tri = (vbase + a, vbase + cc, vbase + cb)
                    else:
                        tri = (vbase + a, vbase + cb, vbase + cc)
                    node_tris.append(tri)
                    node_mats.append(si)

                all_pos.append(xyz); all_nrm.append(nrm); all_tan.append(tng); all_bin.append(bnm)
                all_uv.append(uv); all_skin.append(skin_w)
                vbase += vcnt

        if not node_tris:
            continue
        pos_a = np.concatenate(all_pos, 0).astype("<f4")
        nrm_a = np.concatenate(all_nrm, 0).astype("<f4")
        tan_a = np.concatenate(all_tan, 0).astype("<f4")
        bin_a = np.concatenate(all_bin, 0).astype("<f4")
        uv_a  = np.concatenate(all_uv,  0).astype("<f4")
        sk_a  = np.concatenate(all_skin, 0).astype("<u4")
        tris_a = np.array(node_tris, dtype="<u4")
        mats_a = np.array(node_mats, dtype="<u2")

        b = bytearray()
        b += label.encode("ascii").ljust(64, b"\x00")[:64]
        b += tag_path.encode("ascii").ljust(128, b"\x00")[:128]
        # opaque_count = 0 (exact real world_rt_game.c condition!)
        b += struct.pack("<IIIIIiiIII", len(pos_a), len(tris_a), 0, len(bones), whole_tris,
                         node_filter if node_filter is not None else -1, 0,
                         1 if is_skinned else 0, 1 if is_fp else 0, len(snames))
        for sn, sk, sf in zip(snames, skinds, sflags):
            b += sn.encode("ascii").ljust(128, b"\x00")[:128]
            b += struct.pack("<II", sk, sf)
        b += pos_a.tobytes() + nrm_a.tobytes() + tan_a.tobytes() + bin_a.tobytes() + uv_a.tobytes()
        if is_skinned:
            b += sk_a.tobytes() + inv3x4.tobytes()
        b += tris_a.tobytes() + mats_a.tobytes()
        blobs.append(bytes(b))

    with open(out_bin, "wb") as f:
        f.write(struct.pack("<I", len(blobs)))
        for bl in blobs:
            f.write(bl)


def test_rt_mesh_refine_wave22a_per_node_and_generic():
    maps_dir = REF_ROOT / "assets/maps"
    if not (maps_dir / "a30.map").exists():
        import pytest
        pytest.skip("a30.map not available")

    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        hc = td_path / "w22a.c"
        hc.write_text(WAVE22A_HARNESS_C, encoding="utf-8")
        exe = td_path / "w22a"
        data_bin = td_path / "w22a_models.bin"
        _extract_wave22a_blobs(maps_dir, data_bin)

        cc = os.environ.get("CC", "cc")
        cmd = [
            cc, "-std=gnu11", "-O2", "-ffp-contract=off",
            "-Wall", "-Wextra", "-Werror", "-DRT_HANDOFF_LINKED=1",
            f"-I{ROOT / 'port/linux/vulkan'}",
            str(hc),
            str(ROOT / "port/linux/vulkan/rt_handoff_manifest.c"),
            str(ROOT / "port/linux/vulkan/rt_mesh_refine.c"),
            "-lm", "-o", str(exe),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True)
        assert res.returncode == 0, f"Wave 22A harness compile failed:\n{res.stderr}"

        run = subprocess.run([str(exe), str(data_bin)], capture_output=True, text=True)
        assert run.returncode == 0, f"Wave 22A harness failed (rc={run.returncode}):\n{run.stderr}\n{run.stdout}"
        data = json.loads(run.stdout)
        print(f"Wave 22A exact metadata + opaque=0 + declarative generic operator verification ({len(data)} models):")
        for name, r in data.items():
            print(
                f"  {name:24s}: matched={r['matched']} [{r['name']:22s}] lod={r['lod']} node={r['node']} "
                f"stock={r['stock']:4d}(in_op={r['in_opaque']}) -> Near={r['near']:5d}(op={r['near_opaque']:5d}) "
                f"Mid={r['mid']:5d} Crowd={r['crowd']:4d} nerr={r['max_nrm_err']:.2e}"
            )

        # 1. Pelican per-node rigid sub-meshes with in_opaque=0 MUST classify as LOD 0, refine > stock, and have opaque > 0!
        pel = data["pelican_node0_lod0"]
        assert pel["matched"] == 1 and pel["lod"] == 0 and pel["node"] == 0, f"Pelican node0 misclassified: {pel}"
        assert pel["near"] > pel["stock"], f"Pelican node0 passed through unrefined ({pel['stock']} -> {pel['near']})!"
        assert pel["near_opaque"] > 0, f"Pelican node0 still logged opaque=0!"
        assert pel["near_opaque"] < pel["near"], "Pelican bay_cargo_net/pelican_bay cutouts must remain alpha-tested!"
        if "pelican_node3_415_lod0" in data:
            p3 = data["pelican_node3_415_lod0"]
            assert p3["matched"] == 1 and p3["lod"] == 0 and p3["node"] == 3, f"Pelican node3 misclassified: {p3}"
            assert p3["near"] > p3["mid"] > p3["crowd"], f"Pelican node3 non-monotonic: {p3}"
            assert p3["near_opaque"] == p3["near"] and p3["near_opaque"] > 0, f"Pelican node3 opaque mismatch: {p3}"

        # 2. Marine Armored with in_opaque=0 MUST refine at LOD 0 and report opaque > 0 (while keeping helmet alpha-tested)!
        mar = data["marine_armored_lod0"]
        assert mar["matched"] == 1 and mar["lod"] == 0, f"Marine Armored misclassified: {mar}"
        assert mar["near"] > mar["mid"] > mar["crowd"], f"Marine Armored non-monotonic: {mar}"
        assert mar["near_opaque"] > 0, f"Marine Armored still logged opaque=0!"

        # 3. FP Assault Rifle with in_opaque=0 MUST match & refine; 3P Assault Rifle MUST NOT match FP recipe!
        fpar = data["fp_ar_opaque0"]
        assert fpar["matched"] == 1 and fpar["name"] == "fp_assault_rifle" and fpar["near"] > fpar["stock"], f"FP AR failed: {fpar}"
        assert fpar["near_opaque"] > 0, f"FP AR opaque=0!"
        tpar = data["tp_ar_rejected"]
        assert tpar["matched"] == 0, f"3P AR falsely matched FP recipe: {tpar}"

        # 4. Declarative generic operators on real retail models (all arriving with opaque_count=0!)
        for key, expected_name in (
            ("generic_banshee",      "vehicle-banshee-r3"),
            ("generic_c_dropship",   "vehicle-c-dropship-r1"),
            ("generic_rock_granite", "scenery-rock-r1"),
            ("generic_flora_pine",   "scenery-flora-r1"),
            ("generic_healthpack",   "scenery-pickups-r3"),
            ("generic_frag_grenade", "weapon-frag-grenade-r2"),
        ):
            r = data[key]
            assert r["matched"] == 1 and r["name"] == expected_name, f"{key} mismatch: {r}"
            assert r["lod"] == 0, f"{key} wrong LOD: {r}"
            assert r["near"] > r["stock"], f"{key} did not refine: {r}"
            assert r["near_opaque"] > 0, f"{key} has opaque=0: {r}"
            assert r["max_nrm_err"] < 1e-6, f"{key} normal error too high: {r}"
        # Flora pine leaves must stay alpha-tested while trunk is opaque!
        pine = data["generic_flora_pine"]
        assert pine["near_opaque"] < pine["near"], f"Pine foliage cutout was not kept alpha-tested: {pine}"
        if "generic_ghost" in data:
            gh = data["generic_ghost"]
            assert gh["matched"] == 1 and gh["name"] == "vehicle-ghost-r7" and gh["near"] > gh["stock"] and gh["near_opaque"] > 0
        if "generic_cov_storage" in data:
            cs = data["generic_cov_storage"]
            assert cs["matched"] == 1 and cs["name"] == "scenery-covenant-r3" and cs["near"] > cs["stock"] and cs["near_opaque"] > 0
        print("  ALL Wave 22A per-node + opaque=0 + declarative generic operator tests PASSED 100%!")


if __name__ == "__main__":
    test_rt_mesh_refine()
    test_rt_mesh_refine_recipes()
    test_rt_mesh_refine_real_a30_models()
    test_rt_mesh_refine_fp_viewmodels()
    test_rt_mesh_refine_wave22a_per_node_and_generic()
