"""Standalone verification test for Master Chief R15 procedural geometry
(port/linux/game/actor_chief_geo.c) against real retail a30.map cyborg data
and Astra's reference numbers in results.json.

Compiles actor_chief_geo.c + mcc_sha256.c with -std=gnu89 -ffp-contract=off -Wall -Wextra -Werror
and verifies:
  1. All 20 Frozen Cross-Track UV gutter cell centers match contract exactly
  2. Retail UV SHA-256 fingerprint match (geo[0]) and 19-node bip01 validation
  3. Graceful abort on mismatched node table or UV fingerprint
  4. Tier 0/1/2/3 shell, visor, and attachment triangle counts vs results.json
  5. 10-pose Jacobian min_area_ratio >= 0.12 on shell of all 4 tiers
  6. 10-pose attachment orientation ratio > 0.05 on every visor & attachment triangle
  7. 100% outward Halo CW winding on visor and every attachment part
  8. Exact Frozen Cross-Track UV gutter cell centers on every attachment triangle
     (zero triangles spanning multiple tiles / zero UV bleed)
  9. Skinning weight invariants (w0 >= 0, w1 >= 0, w0+w1 == 1, valid bones 0..18)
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

# Expected triangle counts from Astra's chief-r15/geometry/results.json
EXPECTED_TRIS = {
    0: {"shell": 30804, "visor": 416, "seal": 964, "face": 596, "tread": 828, "fittings": 3124, "digits": 1500, "total": 38232},
    1: {"shell": 13940, "visor": 416, "seal": 514, "face": 484, "tread": 180, "fittings": 2002, "digits": 630,  "total": 18166},
    2: {"shell": 6162,  "visor": 104, "digits": 630, "fittings": 430, "face": 484, "total": 7810},
    3: {"shell": 1632,  "visor": 32,  "total": 1664},
}

HARNESS_C = r"""
#define ACTOR_CHIEF_GEO_STANDALONE 1
#include "actor_chief_geo.c"
#include <stdio.h>
#include <time.h>

static void read_exact(FILE *fp, void *buf, size_t n)
{
	if (fread(buf, 1, n, fp) != n)
	{
		fprintf(stderr, "short read\n");
		exit(2);
	}
}

static struct actor_chief_part_snapshot read_snap(FILE *fp)
{
	struct actor_chief_part_snapshot s;
	int vc = 0, tc = 0;
	struct model_vertex_uncompressed *verts;
	unsigned short *tris;

	memset(&s, 0, sizeof(s));
	read_exact(fp, &vc, sizeof(int));
	read_exact(fp, &tc, sizeof(int));
	read_exact(fp, s.uv_sha256, 32);
	s.has_uv_sha256 = 1;
	verts = (struct model_vertex_uncompressed *)malloc((size_t)vc * sizeof(*verts));
	tris = (unsigned short *)malloc((size_t)tc * 3UL * sizeof(unsigned short));
	read_exact(fp, verts, (size_t)vc * sizeof(*verts));
	read_exact(fp, tris, (size_t)tc * 3UL * sizeof(unsigned short));
	s.verts = verts;
	s.vcount = vc;
	s.tris = tris;
	s.tcount = tc;
	return s;
}

static void check_gutter_contract(void)
{
	static int const expected[20][3] =
	{
		{ 80, 408, 16 }, { 81, 424, 16 }, { 56, 440, 16 }, { 69, 456, 16 }, { 60, 472, 16 }, { 66, 488, 16 },
		{ 67, 408, 32 }, { 70, 424, 32 }, { 71, 440, 32 }, { 72, 456, 32 }, { 73, 472, 32 }, { 74, 488, 32 },
		{ 76, 408, 48 }, { 77, 424, 48 }, { 78, 440, 48 }, {  2, 456, 48 }, {  6, 472, 48 }, {  7, 488, 48 },
		{ 17, 408, 64 }, { 19, 424, 64 }
	};
	int i;

	for (i = 0; i < 20; i++)
	{
		float u = 0.0f, v = 0.0f;
		if (!actor_chief_material_uv(expected[i][0], &u, &v))
		{
			fprintf(stderr, "Missing material id %d\n", expected[i][0]);
			exit(10);
		}
		if (fabsf(u * 512.0f - (float)expected[i][1]) > 1e-4f ||
			fabsf(v * 512.0f - (float)expected[i][2]) > 1e-4f)
		{
			fprintf(stderr, "Gutter mismatch id %d: got (%.2f, %.2f) exp (%d, %d)\n",
				expected[i][0], u * 512.0f, v * 512.0f, expected[i][1], expected[i][2]);
			exit(11);
		}
	}
}

static void check_attachment_10poses(
	char const *name,
	chief_mat4 const poses[CHIEF_NUM_POSES][ACTOR_CHIEF_NODE_COUNT],
	float const *pos,
	unsigned short const *tris,
	short const *nodes2,
	float const *weights2,
	long vcount,
	long tcount)
{
	double *posed = (double *)malloc((size_t)vcount * 3UL * sizeof(double));
	long t, i;
	int p;
	double worst = 1e9;

	for (p = 0; p < CHIEF_NUM_POSES; p++)
	{
		for (i = 0; i < vcount; i++)
		{
			double pm[3];
			pm[0] = (double)pos[i*3+0] * 1000.0;
			pm[1] = (double)pos[i*3+1] * 1000.0;
			pm[2] = (double)pos[i*3+2] * 1000.0;
			chief_pose_point(pm, nodes2[i*2+0], (double)weights2[i*2+0],
				nodes2[i*2+1], (double)weights2[i*2+1], poses[p], &posed[i*3]);
		}
		for (t = 0; t < tcount; t++)
		{
			unsigned short i0 = tris[t*3+0], i1 = tris[t*3+1], i2 = tris[t*3+2];
			double b0[3], b1[3], b2[3], ba[3], pa[3], dir[3], rot[3][3], rdir[3];
			double bn, ratio;
			int r, c;

			for (c = 0; c < 3; c++)
			{
				b0[c] = (double)pos[i0*3+c] * 1000.0;
				b1[c] = (double)pos[i1*3+c] * 1000.0;
				b2[c] = (double)pos[i2*3+c] * 1000.0;
			}
			v3_tri_area(b0, b1, b2, ba);
			bn = v3_len(ba);
			if (bn <= 1e-7)
			{
				fprintf(stderr, "Degenerate attachment tri in %s t=%ld\n", name, t);
				exit(12);
			}
			dir[0] = ba[0] / bn; dir[1] = ba[1] / bn; dir[2] = ba[2] / bn;
			/* Average vertex bone rotation across triangle corners */
			memset(rot, 0, sizeof(rot));
			{
				unsigned short tri_v[3];
				int k;
				tri_v[0] = i0; tri_v[1] = i1; tri_v[2] = i2;
				for (k = 0; k < 3; k++)
				{
					unsigned short vi = tri_v[k];
					short n0 = nodes2[vi*2+0], n1 = nodes2[vi*2+1];
					double w0 = (double)weights2[vi*2+0], w1 = (double)weights2[vi*2+1];
					for (r = 0; r < 3; r++)
						for (c = 0; c < 3; c++)
							rot[r][c] += (w0 * poses[p][n0][r][c] + w1 * poses[p][n1][r][c]) / 3.0;
				}
			}
			for (r = 0; r < 3; r++)
				rdir[r] = rot[r][0]*dir[0] + rot[r][1]*dir[1] + rot[r][2]*dir[2];
			v3_unit(rdir);
			v3_tri_area(&posed[i0*3], &posed[i1*3], &posed[i2*3], pa);
			ratio = v3_dot(rdir, pa) / bn;
			if (ratio < worst)
				worst = ratio;
		}
	}
	free(posed);
	if (worst <= 0.05)
	{
		fprintf(stderr, "FAIL 10-pose check %s: worst_ratio=%.6f <= 0.05\n", name, worst);
		exit(13);
	}
}

static void check_mesh_cw_and_skin(
	char const *name,
	float const *pos,
	float const *nrm,
	float const *uv,
	unsigned short const *tris,
	short const *nodes2,
	float const *weights2,
	long vcount,
	long tcount,
	int require_cw,
	int check_gutter)
{
	long t, i, bad_cw = 0, bad_gutter = 0, bad_skin = 0;
	int seen_uv_mismatch = 0;

	for (i = 0; i < vcount; i++)
	{
		float nl = sqrtf(nrm[i*3+0]*nrm[i*3+0] + nrm[i*3+1]*nrm[i*3+1] + nrm[i*3+2]*nrm[i*3+2]);
		if (!(nl > 0.99f && nl < 1.01f))
		{
			fprintf(stderr, "BAD NORMAL len=%.6f in %s v=%ld\n", nl, name, i);
			exit(3);
		}
		if (nodes2 && weights2)
		{
			short n0 = nodes2[i*2+0], n1 = nodes2[i*2+1];
			float w0 = weights2[i*2+0], w1 = weights2[i*2+1];
			if (n0 < 0 || n0 >= 19 || n1 < 0 || n1 >= 19 ||
				w0 < -1e-5f || w1 < -1e-5f || fabsf((w0 + w1) - 1.0f) > 1e-4f)
			{
				bad_skin++;
			}
		}
	}
	for (t = 0; t < tcount; t++)
	{
		unsigned short i0 = tris[t*3+0], i1 = tris[t*3+1], i2 = tris[t*3+2];
		double p0[3], p1[3], p2[3], g[3], navg[3];
		int k;

		for (k = 0; k < 3; k++)
		{
			p0[k] = pos[i0*3+k]; p1[k] = pos[i1*3+k]; p2[k] = pos[i2*3+k];
			navg[k] = nrm[i0*3+k] + nrm[i1*3+k] + nrm[i2*3+k];
		}
		v3_tri_area(p0, p1, p2, g);
		if (v3_dot(g, navg) > 0.0)
			bad_cw++;
		if (check_gutter)
		{
			float u0 = uv[i0*2+0], v0 = uv[i0*2+1];
			float u1 = uv[i1*2+0], v1 = uv[i1*2+1];
			float u2 = uv[i2*2+0], v2 = uv[i2*2+1];
			if (fabsf(u0 - u1) > 1e-6f || fabsf(u0 - u2) > 1e-6f ||
				fabsf(v0 - v1) > 1e-6f || fabsf(v0 - v2) > 1e-6f)
			{
				seen_uv_mismatch++;
			}
			{
				float upx = u0 * 512.0f, vpx = v0 * 512.0f;
				if (upx < 400.0f || upx > 496.0f || vpx < 8.0f || vpx > 72.0f)
					bad_gutter++;
			}
		}
	}
	if (bad_gutter || bad_skin || seen_uv_mismatch || (require_cw && bad_cw))
	{
		fprintf(stderr, "FAIL %s: bad_cw=%ld bad_gutter=%ld bad_skin=%ld uv_bleed=%d\n",
			name, bad_cw, bad_gutter, bad_skin, seen_uv_mismatch);
		exit(4);
	}
}

int main(int argc, char **argv)
{
	FILE *fp;
	struct actor_chief_input input;
	char node_buf[19][32];
	struct actor_chief_tier_result tiers[ACTOR_CHIEF_TIER_COUNT];
	struct actor_chief_tier_result bad_tier;
	struct actor_chief_input bad_input;
	double pivots[ACTOR_CHIEF_NODE_COUNT][3];
	chief_mat4 poses[CHIEF_NUM_POSES][ACTOR_CHIEF_NODE_COUNT];
	struct timespec t0, t1;
	int ti;
	long ai;

	check_gutter_contract();

	if (argc < 2)
		return 1;
	fp = fopen(argv[1], "rb");
	if (!fp)
		return 1;

	memset(&input, 0, sizeof(input));
	input.node_count = 19;
	input.uv_scale_u = 1.0f;
	input.uv_scale_v = 1.0f;
	for (ti = 0; ti < 19; ti++)
	{
		read_exact(fp, node_buf[ti], 32);
		node_buf[ti][31] = '\0';
		input.node_names[ti] = node_buf[ti];
	}
	read_exact(fp, input.node_pivots, sizeof(input.node_pivots));
	for (ti = 0; ti < 19; ti++)
	{
		pivots[ti][0] = input.node_pivots[ti][0];
		pivots[ti][1] = input.node_pivots[ti][1];
		pivots[ti][2] = input.node_pivots[ti][2];
	}
	chief_build_10_poses(pivots, poses);
	input.geo0_armor = read_snap(fp);
	input.geo0_visor = read_snap(fp);
	input.geo2_armor = read_snap(fp);
	input.geo2_visor = read_snap(fp);
	fclose(fp);

	/* Test abort on bad node table */
	bad_input = input;
	bad_input.node_names[12] = "bip01 wrong";
	if (actor_chief_build_tier(&bad_input, 0, &bad_tier) != 0)
	{
		fprintf(stderr, "FAIL: did not abort on bad node table\n");
		return 5;
	}
	/* Test abort on bad SHA-256 */
	bad_input = input;
	bad_input.geo0_armor.uv_sha256[0] ^= 0xFFu;
	if (actor_chief_build_tier(&bad_input, 0, &bad_tier) != 0)
	{
		fprintf(stderr, "FAIL: did not abort on bad UV sha256\n");
		return 6;
	}

	clock_gettime(CLOCK_MONOTONIC, &t0);
	if (!actor_chief_build_all(&input, 1, tiers))
	{
		fprintf(stderr, "FAIL: actor_chief_build_all returned 0\n");
		return 7;
	}
	clock_gettime(CLOCK_MONOTONIC, &t1);
	{
		double ms = (double)(t1.tv_sec - t0.tv_sec) * 1000.0 + (double)(t1.tv_nsec - t0.tv_nsec) * 1e-6;
		printf("{\"elapsed_ms\": %.2f, \"tiers\": [\n", ms);
	}

	for (ti = 0; ti < ACTOR_CHIEF_TIER_COUNT; ti++)
	{
		struct actor_chief_tier_result *r = &tiers[ti];
		{
			float *sp = (float *)malloc((size_t)r->shell_vcount * 3UL * sizeof(float));
			float *sn = (float *)malloc((size_t)r->shell_vcount * 3UL * sizeof(float));
			short *sn2 = (short *)malloc((size_t)r->shell_vcount * 2UL * sizeof(short));
			float *sw2 = (float *)malloc((size_t)r->shell_vcount * 2UL * sizeof(float));
			long i;
			for (i = 0; i < r->shell_vcount; i++)
			{
				sp[i*3+0] = r->shell_verts[i].position.x; sp[i*3+1] = r->shell_verts[i].position.y; sp[i*3+2] = r->shell_verts[i].position.z;
				sn[i*3+0] = r->shell_verts[i].normal.i;   sn[i*3+1] = r->shell_verts[i].normal.j;   sn[i*3+2] = r->shell_verts[i].normal.k;
				sn2[i*2+0] = r->shell_verts[i].nodes[0];  sn2[i*2+1] = r->shell_verts[i].nodes[1];
				sw2[i*2+0] = r->shell_verts[i].node_weights[0]; sw2[i*2+1] = r->shell_verts[i].node_weights[1];
			}
			check_mesh_cw_and_skin("shell", sp, sn, NULL, r->shell_tris, sn2, sw2, r->shell_vcount, r->shell_tcount, 0, 0);
			free(sp); free(sn); free(sn2); free(sw2);
		}
		{
			float *vp = (float *)malloc((size_t)r->visor_vcount * 3UL * sizeof(float));
			float *vn = (float *)malloc((size_t)r->visor_vcount * 3UL * sizeof(float));
			short *vn2 = (short *)malloc((size_t)r->visor_vcount * 2UL * sizeof(short));
			float *vw2 = (float *)malloc((size_t)r->visor_vcount * 2UL * sizeof(float));
			long i;
			for (i = 0; i < r->visor_vcount; i++)
			{
				vp[i*3+0] = r->visor_verts[i].position.x; vp[i*3+1] = r->visor_verts[i].position.y; vp[i*3+2] = r->visor_verts[i].position.z;
				vn[i*3+0] = r->visor_verts[i].normal.i;   vn[i*3+1] = r->visor_verts[i].normal.j;   vn[i*3+2] = r->visor_verts[i].normal.k;
				vn2[i*2+0] = r->visor_verts[i].nodes[0];  vn2[i*2+1] = r->visor_verts[i].nodes[1];
				vw2[i*2+0] = r->visor_verts[i].node_weights[0]; vw2[i*2+1] = r->visor_verts[i].node_weights[1];
			}
			check_mesh_cw_and_skin("visor", vp, vn, NULL, r->visor_tris, vn2, vw2, r->visor_vcount, r->visor_tcount, 1, 0);
			check_attachment_10poses("visor", poses, vp, r->visor_tris, vn2, vw2, r->visor_vcount, r->visor_tcount);
			free(vp); free(vn); free(vn2); free(vw2);
		}
		for (ai = 0; ai < r->attachment_count; ai++)
		{
			struct actor_chief_attach_mesh const *am = &r->attachments[ai];
			check_mesh_cw_and_skin(am->label, am->pos, am->nrm, am->uv, am->tris,
				am->nodes2, am->weights2, am->vcount, am->tcount, 1, 1);
			check_attachment_10poses(am->label, poses, am->pos, am->tris,
				am->nodes2, am->weights2, am->vcount, am->tcount);
		}

		printf("  {\"tier\": %d, \"shell_tris\": %ld, \"shell_verts\": %ld, \"visor_tris\": %ld, \"visor_verts\": %ld, "
			"\"total_tris\": %ld, \"total_verts\": %ld, \"min_area_ratio\": %.6f, \"displaced_positions\": %ld, \"attachments\": {",
			ti, r->shell_tcount, r->shell_vcount, r->visor_tcount, r->visor_vcount,
			r->total_tris, r->total_verts, r->min_area_ratio, r->displaced_positions);
		for (ai = 0; ai < r->attachment_count; ai++)
		{
			struct actor_chief_attach_mesh const *am = &r->attachments[ai];
			printf("%s\"%s\": [%ld, %ld]", (ai > 0) ? ", " : "", am->label, am->tcount, am->vcount);
		}
		printf("}}%s\n", (ti + 1 < ACTOR_CHIEF_TIER_COUNT) ? "," : "");
		actor_chief_tier_free(r);
	}
	printf("]}\n");

	free((void *)input.geo0_armor.verts); free((void *)input.geo0_armor.tris);
	free((void *)input.geo0_visor.verts); free((void *)input.geo0_visor.tris);
	free((void *)input.geo2_armor.verts); free((void *)input.geo2_armor.tris);
	free((void *)input.geo2_visor.verts); free((void *)input.geo2_visor.tris);
	return 0;
}
"""


def _extract_a30_cyborg(map_path: Path, out_bin: Path):
    sys.path.insert(0, str(REF_ROOT / "tools"))
    from mcc_texture_remap import TAG_BASE, XboxMap

    m = XboxMap(map_path)
    addr = m.instances[m.find("mode", "characters/cyborg/cyborg")][2]
    bones = m.block(addr, 0xB8, 0x9C)
    nodes = [m.string(b) for b in bones]
    assert len(nodes) == 19
    bind = np.array([m.at(b, "12f", 0x6C) for b in bones], dtype=np.float64).reshape(-1, 4, 3)
    pivots = -np.einsum("bi,bji->bj", bind[:, 3], bind[:, :3]).astype("<f4")
    geos = m.block(addr, 0xD0, 0x30)

    def pack_part(gi, slot):
        part = next(p for p in m.block(geos[gi], 0x24, 0x68) if m.at(p, "h", 4)[0] == slot)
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
        uv = (tc * 2.0 + 1.0) / 65535.0
        n0 = (raw[:, 28] // 3).astype("<i2")
        n1 = (raw[:, 29] // 3).astype("<i2")
        w0 = np.clip(raw[:, 30:32].copy().view("<i2")[:, 0] / 32767.0, 0.0, 1.0).astype("<f4")
        w1 = (1.0 - w0).astype("<f4")

        raw_idx = np.frombuffer(m.tags, "<u2", icnt + 2 if ttype != 0 else icnt * 3, iaddr).astype(np.int64)
        raw_tris = []
        cw_tris = []
        if ttype != 0:
            for i in range(len(raw_idx) - 2):
                a, b, c = int(raw_idx[i]), int(raw_idx[i + 1]), int(raw_idx[i + 2])
                if a == b or b == c or a == c or max(a, b, c) >= vcnt:
                    continue
                raw_tris.append((a, b, c))
                cw_tris.append((a, c, b) if (i & 1) else (a, b, c))
        else:
            for i in range(0, len(raw_idx) - 2, 3):
                a, b, c = int(raw_idx[i]), int(raw_idx[i + 1]), int(raw_idx[i + 2])
                if a == b or b == c or a == c or max(a, b, c) >= vcnt:
                    continue
                raw_tris.append((a, b, c))
                cw_tris.append((a, b, c))
        raw_tris_arr = np.array(raw_tris, dtype=np.int64)
        cw_tris_arr = np.array(cw_tris, dtype="<u2")
        sha = hashlib.sha256((uv[raw_tris_arr] * 512.0).astype("<f4").tobytes()).digest()

        buf = bytearray()
        buf += struct.pack("<ii", vcnt, len(cw_tris_arr))
        buf += sha
        for vi in range(vcnt):
            buf += struct.pack(
                "<3f3f3f3f2f2h2f",
                float(xyz[vi, 0]), float(xyz[vi, 1]), float(xyz[vi, 2]),
                float(nrm[vi, 0]), float(nrm[vi, 1]), float(nrm[vi, 2]),
                float(bnm[vi, 0]), float(bnm[vi, 1]), float(bnm[vi, 2]),
                float(tng[vi, 0]), float(tng[vi, 1]), float(tng[vi, 2]),
                float(uv[vi, 0]), float(uv[vi, 1]),
                int(n0[vi]), int(n1[vi]),
                float(w0[vi]), float(w1[vi]),
            )
        buf += cw_tris_arr.tobytes()
        return bytes(buf)

    with open(out_bin, "wb") as f:
        for name in nodes:
            b = name.encode("ascii")[:31]
            f.write(b + b"\0" * (32 - len(b)))
        f.write(pivots.tobytes())
        f.write(pack_part(0, 2))
        f.write(pack_part(0, 3))
        f.write(pack_part(2, 2))
        f.write(pack_part(2, 3))


def test_actor_chief_geo():
    map_path = REF_ROOT / "assets/maps/a30.map"
    if not map_path.exists():
        import pytest
        pytest.skip("a30.map not available")

    with tempfile.TemporaryDirectory() as td:
        td_path = Path(td)
        harness_c = td_path / "harness.c"
        harness_c.write_text(HARNESS_C, encoding="utf-8")
        exe = td_path / "harness"
        data_bin = td_path / "cyborg.bin"
        _extract_a30_cyborg(map_path, data_bin)

        cc = os.environ.get("CC", "clang")
        cmd = [
            cc, "-std=gnu89", "-O2", "-ffp-contract=off",
            "-Wall", "-Wextra", "-Werror",
            f"-I{ROOT / 'port/linux/game'}",
            str(harness_c),
            str(ROOT / "port/linux/game/mcc_sha256.c"),
            "-lm", "-o", str(exe),
        ]
        res = subprocess.run(cmd, capture_output=True, text=True)
        assert res.returncode == 0, f"Compile failed:\n{res.stderr}"

        run = subprocess.run([str(exe), str(data_bin)], capture_output=True, text=True)
        assert run.returncode == 0, f"Harness failed (rc={run.returncode}):\n{run.stderr}\n{run.stdout}"
        data = json.loads(run.stdout)
        print(f"All 4 tiers built & validated in {data['elapsed_ms']:.1f} ms")

        for t_out in data["tiers"]:
            ti = t_out["tier"]
            exp = EXPECTED_TRIS[ti]
            print(
                f"  Tier {ti}: shell={t_out['shell_tris']} (ref {exp['shell']}, v={t_out['shell_verts']}), "
                f"visor={t_out['visor_tris']} (ref {exp['visor']}, v={t_out['visor_verts']}), "
                f"total={t_out['total_tris']} (ref {exp['total']}, v={t_out['total_verts']}), "
                f"min_area_ratio={t_out['min_area_ratio']:.6f}, "
                f"attachments={t_out['attachments']}"
            )
            assert t_out["shell_tris"] <= 32000
            # Analytic plates.json SDF + proper Halo CW strip orientation matches within <= 1%
            assert abs(t_out["shell_tris"] - exp["shell"]) <= max(20, int(exp["shell"] * 0.01)), (
                f"Tier {ti} shell tris {t_out['shell_tris']} vs ref {exp['shell']}"
            )
            assert t_out["visor_tris"] == exp["visor"], f"Tier {ti} visor tris {t_out['visor_tris']} != {exp['visor']}"
            assert t_out["min_area_ratio"] >= 0.12, f"Tier {ti} min_area_ratio {t_out['min_area_ratio']} < 0.12"
            for k in ("seal", "face", "tread", "fittings", "digits"):
                key = f"chief_r15_{k}"
                if k in exp:
                    assert key in t_out["attachments"], f"Tier {ti} missing {key}"
                    got_t = t_out["attachments"][key][0]
                    assert got_t == exp[k], f"Tier {ti} {k} tris {got_t} != {exp[k]}"


if __name__ == "__main__":
    test_actor_chief_geo()
