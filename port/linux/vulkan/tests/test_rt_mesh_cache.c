/*
TEST_RT_MESH_CACHE.C

Standalone C11 unit test for port/linux/vulkan/rt_mesh_cache.{h,c} (Part 3 Proposal C).
Uses a deterministic synthetic mesh fixture (no retail data, no fractured-rock generator).
*/

#define _POSIX_C_SOURCE 200809L

#include "rt_mesh_cache.h"

#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int g_failures = 0;

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
		g_failures++; \
		return; \
	} \
} while (0)

/* ---------- deterministic synthetic mesh fixture ---------- */

struct synth_mesh
{
	float    pos[4 * 3];
	float    nrm[4 * 3];
	float    tan[4 * 3];
	float    bin[4 * 3];
	float    uv[4 * 2];
	uint16_t nodes2[4 * 2];
	float    weights2[4 * 2];
	uint32_t tris[2 * 3];
	uint16_t mats[2];
};

static void make_synth_mesh(struct synth_mesh *m, float z_offset)
{
	const float p[12] = {
		-1.0f, -1.0f, z_offset,
		 1.0f, -1.0f, z_offset,
		 1.0f,  1.0f, z_offset,
		-1.0f,  1.0f, z_offset
	};
	const float n[12] = {
		0.0f, 0.0f, 1.0f,
		0.0f, 0.0f, 1.0f,
		0.0f, 0.0f, 1.0f,
		0.0f, 0.0f, 1.0f
	};
	const float t[12] = {
		1.0f, 0.0f, 0.0f,
		1.0f, 0.0f, 0.0f,
		1.0f, 0.0f, 0.0f,
		1.0f, 0.0f, 0.0f
	};
	const float b[12] = {
		0.0f, 1.0f, 0.0f,
		0.0f, 1.0f, 0.0f,
		0.0f, 1.0f, 0.0f,
		0.0f, 1.0f, 0.0f
	};
	const float uv[8] = {
		0.0f, 0.0f,
		1.0f, 0.0f,
		1.0f, 1.0f,
		0.0f, 1.0f
	};
	const uint16_t nodes[8] = { 0, 1, 0, 1, 1, 2, 1, 2 };
	const float weights[8]  = { 0.75f, 0.25f, 0.5f, 0.5f, 1.0f, 0.0f, 0.25f, 0.75f };
	const uint32_t tris[6]  = { 0, 1, 2, 0, 2, 3 };
	const uint16_t mats[2]  = { 3, 4 };

	memcpy(m->pos, p, sizeof(p));
	memcpy(m->nrm, n, sizeof(n));
	memcpy(m->tan, t, sizeof(t));
	memcpy(m->bin, b, sizeof(b));
	memcpy(m->uv, uv, sizeof(uv));
	memcpy(m->nodes2, nodes, sizeof(nodes));
	memcpy(m->weights2, weights, sizeof(weights));
	memcpy(m->tris, tris, sizeof(tris));
	memcpy(m->mats, mats, sizeof(mats));
}

static void make_source_desc(const struct synth_mesh *m, struct rt_mesh_cache_source_desc *src)
{
	memset(src, 0, sizeof(*src));
	src->vcount = 4u;
	src->tcount = 2u;
	src->pos = m->pos;
	src->nrm = m->nrm;
	src->tan = m->tan;
	src->bin = m->bin;
	src->uv  = m->uv;
	src->nodes2 = m->nodes2;
	src->weights2 = m->weights2;
	src->tris = m->tris;
	src->mats = m->mats;
}

static int make_payload_from_synth(
	const struct synth_mesh *m,
	uint32_t flags,
	int32_t tier,
	struct rt_mesh_cache_payload *out)
{
	if (!rt_mesh_cache_payload_alloc(out, 4u, 2u, flags))
		return 0;
	out->opaque_count = 2u;
	out->source_tcount = 2u;
	out->recipe_id = 7u;
	out->recipe_rev = 3u;
	out->tier = tier;
	out->min_area_ratio = 0.42;
	memcpy(out->pos, m->pos, sizeof(m->pos));
	memcpy(out->nrm, m->nrm, sizeof(m->nrm));
	memcpy(out->tan, m->tan, sizeof(m->tan));
	memcpy(out->bin, m->bin, sizeof(m->bin));
	memcpy(out->uv, m->uv, sizeof(m->uv));
	memcpy(out->tris, m->tris, sizeof(m->tris));
	if (flags & RT_MESH_CACHE_FLAG_SKINNED)
	{
		memcpy(out->nodes2, m->nodes2, sizeof(m->nodes2));
		memcpy(out->weights2, m->weights2, sizeof(m->weights2));
	}
	if (flags & RT_MESH_CACHE_FLAG_HAS_MATS)
		memcpy(out->mats, m->mats, sizeof(m->mats));
	return 1;
}

static void make_base_key_desc(
	const uint8_t src_digest[32],
	struct rt_mesh_cache_key_desc *d)
{
	memset(d, 0, sizeof(*d));
	d->model_tag = "scenery/synthetic/test_prop";
	d->region_name = "__base";
	d->permutation_name = "default";
	d->permutation_index = 0;
	d->rigid_node_index = 2;
	d->source_lod = 0;
	memcpy(d->source_digest, src_digest, 32u);
	d->has_source_digest = 1;
	d->recipe_id = 7u;
	d->recipe_name = "synthetic_fixture";
	d->recipe_rev = 3u;
	d->generator_rev = 1u;
	d->generator_settings_hash = 0x12345678u;
	d->shape_seed = 0xCAFEBABE12345678ULL;
	d->material_profile_id = 10u;
	d->material_profile_name = "matte_painted";
	d->geometry_depends_on_material_profile = 0;
	d->mesh_format_version = RT_MESH_CACHE_SCHEMA_VERSION;
	d->tier = 0;
	d->reduction.simplifier_rev = 2u;
	d->reduction.target_tris = 1024u;
	d->reduction.target_error = 0.005f;
	d->reduction.flags = 1u;
}

/* Helper to recompute header & body checksums on an existing .h1mc file so we can
 * test post-checksum payload validation (NaN attribute / OOB index in a validly
 * checksummed disk file!). */
static uint32_t test_crc32(const uint8_t *p, size_t n)
{
	uint32_t c = ~0u;
	size_t i;
	for (i = 0; i < n; i++)
	{
		int bit;
		c ^= p[i];
		for (bit = 0; bit < 8; bit++)
			c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
	}
	return ~c;
}

static void put_u32_le(uint8_t *dst, uint32_t v)
{
	dst[0] = (uint8_t)(v & 0xFFu);
	dst[1] = (uint8_t)((v >> 8) & 0xFFu);
	dst[2] = (uint8_t)((v >> 16) & 0xFFu);
	dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static int resign_h1mc_file(const char *path, size_t body_offset, const void *patch, size_t patch_len)
{
	FILE *fp = fopen(path, "rb");
	long sz;
	uint8_t *buf;
	uint8_t sha[32];
	uint32_t body_crc, hdr_crc;

	if (!fp)
		return 0;
	fseek(fp, 0, SEEK_END);
	sz = ftell(fp);
	fseek(fp, 0, SEEK_SET);
	if (sz <= 136 || (long)(136 + body_offset + patch_len) > sz)
	{
		fclose(fp);
		return 0;
	}
	buf = (uint8_t *)malloc((size_t)sz);
	if (!buf || fread(buf, 1u, (size_t)sz, fp) != (size_t)sz)
	{
		free(buf);
		fclose(fp);
		return 0;
	}
	fclose(fp);

	memcpy(buf + 136u + body_offset, patch, patch_len);
	body_crc = test_crc32(buf + 136u, (size_t)sz - 136u);
	rt_mesh_cache_hash_bytes(buf + 136u, (size_t)sz - 136u, sha);
	put_u32_le(buf + 76u, body_crc);
	memcpy(buf + 96u, sha, 32u);
	hdr_crc = test_crc32(buf, 128u);
	put_u32_le(buf + 128u, hdr_crc);

	fp = fopen(path, "wb");
	if (!fp)
	{
		free(buf);
		return 0;
	}
	fwrite(buf, 1u, (size_t)sz, fp);
	fclose(fp);
	free(buf);
	return 1;
}

/* ---------- Test 1: miss -> store -> mem hit -> disk hit -> mem hit ---------- */

static void test_miss_write_disk_mem_hit(const char *tmp_root)
{
	char dir[1024];
	struct synth_mesh sm;
	struct rt_mesh_cache_source_desc src;
	uint8_t src_digest[32];
	struct rt_mesh_cache_key_desc kd;
	struct rt_mesh_cache_key key;
	struct rt_mesh_cache_payload payload;
	const struct rt_mesh_cache_payload *res1 = NULL, *res2 = NULL, *res3 = NULL, *res4 = NULL;
	struct rt_mesh_cache *cache = NULL;
	struct rt_mesh_cache_stats st;
	enum rt_mesh_cache_status status;
	uint32_t flags = RT_MESH_CACHE_FLAG_SKINNED | RT_MESH_CACHE_FLAG_HAS_MATS | RT_MESH_CACHE_FLAG_WINDING_CCW;

	snprintf(dir, sizeof(dir), "%s/basic_cycle", tmp_root);
	make_synth_mesh(&sm, 0.25f);
	make_source_desc(&sm, &src);
	CHECK(rt_mesh_cache_hash_source(&src, src_digest) == 1, "hash_source failed");
	make_base_key_desc(src_digest, &kd);
	rt_mesh_cache_key_compute(&kd, &key);

	cache = rt_mesh_cache_create(dir);
	CHECK(cache != NULL, "cache create failed");

	/* Cold miss */
	status = rt_mesh_cache_lookup(cache, &key, &res1);
	CHECK(status == RT_MESH_CACHE_MISS && res1 == NULL, "expected cold MISS");

	/* Store */
	CHECK(make_payload_from_synth(&sm, flags, 0, &payload), "payload alloc failed");
	status = rt_mesh_cache_store(cache, &key, &payload, &res1);
	CHECK(status == RT_MESH_CACHE_STORED && res1 != NULL, "expected STORED");

	/* Memory hit (same resident pointer!) */
	status = rt_mesh_cache_lookup(cache, &key, &res2);
	CHECK(status == RT_MESH_CACHE_MEM_HIT && res2 == res1, "expected MEM_HIT with identical pointer");

	/* Clear in-memory table -> Disk hit! */
	rt_mesh_cache_clear_memory(cache);
	status = rt_mesh_cache_lookup(cache, &key, &res3);
	CHECK(status == RT_MESH_CACHE_DISK_HIT && res3 != NULL, "expected DISK_HIT after clear_memory");
	CHECK(res3->vcount == payload.vcount && res3->tcount == payload.tcount, "counts mismatch");
	CHECK(res3->opaque_count == payload.opaque_count && res3->source_tcount == payload.source_tcount, "meta mismatch");
	CHECK(res3->recipe_id == payload.recipe_id && res3->recipe_rev == payload.recipe_rev, "recipe mismatch");
	CHECK(res3->tier == payload.tier && res3->flags == payload.flags, "tier/flags mismatch");
	CHECK(res3->min_area_ratio == payload.min_area_ratio, "min_area_ratio mismatch");
	CHECK(memcmp(res3->pos, payload.pos, sizeof(sm.pos)) == 0, "pos mismatch");
	CHECK(memcmp(res3->nrm, payload.nrm, sizeof(sm.nrm)) == 0, "nrm mismatch");
	CHECK(memcmp(res3->tan, payload.tan, sizeof(sm.tan)) == 0, "tan mismatch");
	CHECK(memcmp(res3->bin, payload.bin, sizeof(sm.bin)) == 0, "bin mismatch");
	CHECK(memcmp(res3->uv, payload.uv, sizeof(sm.uv)) == 0, "uv mismatch");
	CHECK(memcmp(res3->nodes2, payload.nodes2, sizeof(sm.nodes2)) == 0, "nodes2 mismatch");
	CHECK(memcmp(res3->weights2, payload.weights2, sizeof(sm.weights2)) == 0, "weights2 mismatch");
	CHECK(memcmp(res3->tris, payload.tris, sizeof(sm.tris)) == 0, "tris mismatch");
	CHECK(memcmp(res3->mats, payload.mats, sizeof(sm.mats)) == 0, "mats mismatch");

	/* Second lookup after disk load -> Memory hit with same pointer */
	status = rt_mesh_cache_lookup(cache, &key, &res4);
	CHECK(status == RT_MESH_CACHE_MEM_HIT && res4 == res3, "expected MEM_HIT after disk load");

	rt_mesh_cache_get_stats(cache, &st);
	CHECK(st.misses == 1u && st.stores == 1u && st.disk_hits == 1u && st.mem_hits == 2u, "stats mismatch");
	CHECK(st.resident_entries == 1u && st.resident_bytes > 0u, "resident stats mismatch");

	rt_mesh_cache_payload_free(&payload);
	rt_mesh_cache_destroy(cache);
	printf("PASS test_miss_write_disk_mem_hit\n");
}

/* ---------- Test 2: changed input invalidation & material-only invariance ---------- */

static void test_changed_input_invalidation(void)
{
	struct synth_mesh sm1, sm2;
	struct rt_mesh_cache_source_desc src1, src2;
	uint8_t d1[32], d2[32], relief1[32], relief2[32];
	struct rt_mesh_cache_key_desc kd1, kd2;
	struct rt_mesh_cache_key k1, k2;

	make_synth_mesh(&sm1, 0.0f);
	make_synth_mesh(&sm2, 0.0f);
	make_source_desc(&sm1, &src1);
	make_source_desc(&sm2, &src2);
	CHECK(rt_mesh_cache_hash_source(&src1, d1) == 1, "hash_source 1 failed");

	/* -0.0f vs +0.0f canonicalization must produce identical digest */
	sm2.pos[2] = -0.0f;
	CHECK(rt_mesh_cache_hash_source(&src2, d2) == 1, "hash_source -0.0 failed");
	CHECK(memcmp(d1, d2, 32u) == 0, "-0.0f should canonicalize to +0.0f");

	/* Position perturbation must invalidate source digest */
	sm2.pos[2] = 0.001f;
	CHECK(rt_mesh_cache_hash_source(&src2, d2) == 1, "hash_source delta failed");
	CHECK(memcmp(d1, d2, 32u) != 0, "position change must invalidate source digest");

	/* node_from_bind absent vs identity must be distinct */
	make_synth_mesh(&sm2, 0.0f);
	src2.has_node_from_bind = 1;
	{
		const float id[12] = { 1,0,0,0, 0,1,0,0, 0,0,1,0 };
		memcpy(src2.node_from_bind, id, sizeof(id));
	}
	CHECK(rt_mesh_cache_hash_source(&src2, d2) == 1, "hash_source identity failed");
	CHECK(memcmp(d1, d2, 32u) != 0, "missing node_from_bind must differ from identity");

	/* Relief fingerprint change must invalidate */
	rt_mesh_cache_hash_bytes("relief_v1", 9u, relief1);
	rt_mesh_cache_hash_bytes("relief_v2", 9u, relief2);
	make_base_key_desc(d1, &kd1);
	kd2 = kd1;
	kd1.has_relief_digest = 1;
	memcpy(kd1.relief_digest, relief1, 32u);
	kd2.has_relief_digest = 1;
	memcpy(kd2.relief_digest, relief2, 32u);
	rt_mesh_cache_key_compute(&kd1, &k1);
	rt_mesh_cache_key_compute(&kd2, &k2);
	CHECK(!rt_mesh_cache_key_equal(&k1, &k2), "relief fingerprint change must invalidate key");

	/* Tag path canonicalization: uppercase + backslashes + leading slash */
	make_base_key_desc(d1, &kd1);
	kd2 = kd1;
	kd2.model_tag = "\\SCENERY\\Synthetic\\TEST_PROP";
	rt_mesh_cache_key_compute(&kd1, &k1);
	rt_mesh_cache_key_compute(&kd2, &k2);
	CHECK(rt_mesh_cache_key_equal(&k1, &k2), "tag path normalization must yield identical key");

	/* Material-only shading edit when geometry_depends_on_material_profile == 0 */
	kd2 = kd1;
	kd2.material_profile_id = 999u;
	kd2.material_profile_name = "wet_glossy_chrome";
	kd2.geometry_depends_on_material_profile = 0;
	rt_mesh_cache_key_compute(&kd2, &k2);
	CHECK(rt_mesh_cache_key_equal(&k1, &k2), "material-only edit must keep geometry key reusable");

	/* Material profile edit when geometry_depends_on_material_profile == 1 */
	kd1.geometry_depends_on_material_profile = 1;
	kd2 = kd1;
	kd2.material_profile_id = 11u;
	rt_mesh_cache_key_compute(&kd1, &k1);
	rt_mesh_cache_key_compute(&kd2, &k2);
	CHECK(!rt_mesh_cache_key_equal(&k1, &k2), "geometry-dependent material profile change must invalidate key");

	/* Recipe rev / seed / rigid node / permutation / source_lod / schema changes */
	make_base_key_desc(d1, &kd1);
	rt_mesh_cache_key_compute(&kd1, &k1);

	kd2 = kd1; kd2.recipe_rev++; rt_mesh_cache_key_compute(&kd2, &k2);
	CHECK(!rt_mesh_cache_key_equal(&k1, &k2), "recipe_rev must invalidate");

	kd2 = kd1; kd2.shape_seed++; rt_mesh_cache_key_compute(&kd2, &k2);
	CHECK(!rt_mesh_cache_key_equal(&k1, &k2), "shape_seed must invalidate");

	kd2 = kd1; kd2.rigid_node_index = 3; rt_mesh_cache_key_compute(&kd2, &k2);
	CHECK(!rt_mesh_cache_key_equal(&k1, &k2), "rigid_node_index must invalidate");

	kd2 = kd1; kd2.permutation_index = 1; rt_mesh_cache_key_compute(&kd2, &k2);
	CHECK(!rt_mesh_cache_key_equal(&k1, &k2), "permutation_index must invalidate");

	kd2 = kd1; kd2.source_lod = 2; rt_mesh_cache_key_compute(&kd2, &k2);
	CHECK(!rt_mesh_cache_key_equal(&k1, &k2), "source_lod must invalidate");

	kd2 = kd1; kd2.mesh_format_version = 2u; rt_mesh_cache_key_compute(&kd2, &k2);
	CHECK(!rt_mesh_cache_key_equal(&k1, &k2), "mesh_format_version must invalidate");

	printf("PASS test_changed_input_invalidation\n");
}

/* ---------- Test 3: parent/child tier key derivation ---------- */

static void test_parent_child_derivation(void)
{
	struct synth_mesh sm;
	struct rt_mesh_cache_source_desc src;
	uint8_t d[32];
	struct rt_mesh_cache_key_desc kd_a, kd_b;
	struct rt_mesh_cache_key p_a, p_b, c_near, c_mid, c_crowd, c_near_alt, direct;
	struct rt_mesh_cache_reduction_desc r_near, r_mid, r_crowd, r_near_alt;

	make_synth_mesh(&sm, 0.0f);
	make_source_desc(&sm, &src);
	CHECK(rt_mesh_cache_hash_source(&src, d) == 1, "hash_source failed");

	make_base_key_desc(d, &kd_a);
	kd_b = kd_a;
	/* Parent key must ignore tier & child reduction settings */
	kd_b.tier = 2;
	kd_b.reduction.simplifier_rev = 99u;
	kd_b.reduction.target_tris = 128u;
	kd_b.reduction.target_error = 0.2f;

	rt_mesh_cache_key_parent(&kd_a, &p_a);
	rt_mesh_cache_key_parent(&kd_b, &p_b);
	CHECK(p_a.is_parent == 1u && p_a.tier == RT_MESH_CACHE_TIER_PARENT, "parent metadata wrong");
	CHECK(rt_mesh_cache_key_equal(&p_a, &p_b), "parent key must be independent of output tier & reduction");

	memset(&r_near, 0, sizeof(r_near));
	r_near.simplifier_rev = 2u; r_near.target_tris = 4000u; r_near.target_error = 0.001f;
	r_mid = r_near; r_mid.target_tris = 1500u; r_mid.target_error = 0.005f;
	r_crowd = r_near; r_crowd.target_tris = 500u; r_crowd.target_error = 0.02f;
	r_near_alt = r_near; r_near_alt.simplifier_rev = 3u;

	rt_mesh_cache_key_child(&p_a, 0, &r_near, &c_near);
	rt_mesh_cache_key_child(&p_a, 1, &r_mid, &c_mid);
	rt_mesh_cache_key_child(&p_a, 2, &r_crowd, &c_crowd);
	rt_mesh_cache_key_child(&p_a, 0, &r_near_alt, &c_near_alt);

	CHECK(c_near.is_parent == 0u && c_near.tier == 0, "child near metadata wrong");
	CHECK(!rt_mesh_cache_key_equal(&p_a, &c_near), "parent must differ from child");
	CHECK(!rt_mesh_cache_key_equal(&c_near, &c_mid), "near and mid child keys must differ");
	CHECK(!rt_mesh_cache_key_equal(&c_mid, &c_crowd), "mid and crowd child keys must differ");
	CHECK(!rt_mesh_cache_key_equal(&c_near, &c_near_alt), "simplifier_rev must change child key");

	/* rt_mesh_cache_key_compute must match parent + child exactly */
	kd_a.tier = 1;
	kd_a.reduction = r_mid;
	rt_mesh_cache_key_compute(&kd_a, &direct);
	CHECK(rt_mesh_cache_key_equal(&direct, &c_mid), "compute() must match parent+child derivation");

	printf("PASS test_parent_child_derivation\n");
}

/* ---------- Test 4: portable key invariance across roots/cameras/placements ---------- */

static void test_portable_key_invariance(const char *tmp_root)
{
	char dir_a[1024], dir_b[1024], path_a[1200], path_b[1200];
	struct synth_mesh sm;
	struct rt_mesh_cache_source_desc src;
	uint8_t d[32];
	struct rt_mesh_cache_key_desc kd;
	struct rt_mesh_cache_key key_a, key_b;
	struct rt_mesh_cache_payload payload;
	struct rt_mesh_cache *cache_a, *cache_b;
	const struct rt_mesh_cache_payload *res = NULL;
	FILE *fin, *fout;
	uint8_t buf[4096];
	size_t n;

	/* Simulated differing runtime context (camera, placement, GPU, transient mesh_id, path):
	 * none of these are part of the portable key contract, so keys computed across
	 * completely different runtime environments/roots are byte-for-byte identical. */
	snprintf(dir_a, sizeof(dir_a), "%s/portable_machine_rtx4090", tmp_root);
	snprintf(dir_b, sizeof(dir_b), "%s/portable_machine_strix_halo", tmp_root);

	make_synth_mesh(&sm, 0.5f);
	make_source_desc(&sm, &src);
	CHECK(rt_mesh_cache_hash_source(&src, d) == 1, "hash_source failed");
	make_base_key_desc(d, &kd);
	rt_mesh_cache_key_compute(&kd, &key_a);
	rt_mesh_cache_key_compute(&kd, &key_b);
	CHECK(rt_mesh_cache_key_equal(&key_a, &key_b), "portable keys must match identically");

	cache_a = rt_mesh_cache_create(dir_a);
	cache_b = rt_mesh_cache_create(dir_b);
	CHECK(cache_a && cache_b, "cache create failed");
	CHECK(make_payload_from_synth(&sm, RT_MESH_CACHE_FLAG_HAS_MATS, 0, &payload), "payload alloc failed");
	CHECK(rt_mesh_cache_store(cache_a, &key_a, &payload, &res) == RT_MESH_CACHE_STORED, "store in A failed");

	/* Copy the persisted .h1mc artifact from cache_a to cache_b (simulating portability) */
	CHECK(rt_mesh_cache_entry_path(cache_a, &key_a, path_a, sizeof(path_a)), "entry_path A failed");
	CHECK(rt_mesh_cache_entry_path(cache_b, &key_b, path_b, sizeof(path_b)), "entry_path B failed");
	mkdir(dir_b, 0755);
	fin = fopen(path_a, "rb");
	fout = fopen(path_b, "wb");
	CHECK(fin && fout, "copy open failed");
	while ((n = fread(buf, 1u, sizeof(buf), fin)) > 0u)
		CHECK(fwrite(buf, 1u, n, fout) == n, "copy write failed");
	fclose(fin);
	fclose(fout);

	CHECK(rt_mesh_cache_lookup(cache_b, &key_b, &res) == RT_MESH_CACHE_DISK_HIT && res != NULL,
		"portable disk artifact must hit in cache B");

	rt_mesh_cache_payload_free(&payload);
	rt_mesh_cache_destroy(cache_a);
	rt_mesh_cache_destroy(cache_b);
	printf("PASS test_portable_key_invariance\n");
}

/* ---------- Test 5: corruption, truncation, NaN & OOB index rejection ---------- */

static void test_corruption_and_validation(const char *tmp_root)
{
	char dir[1024], path[1200], err[128];
	struct synth_mesh sm;
	struct rt_mesh_cache_source_desc src;
	uint8_t d[32];
	struct rt_mesh_cache_key_desc kd;
	struct rt_mesh_cache_key key;
	struct rt_mesh_cache_payload payload, bad;
	const struct rt_mesh_cache_payload *res = NULL;
	struct rt_mesh_cache *cache;
	FILE *fp;

	snprintf(dir, sizeof(dir), "%s/corrupt_tests", tmp_root);
	make_synth_mesh(&sm, 0.0f);
	make_source_desc(&sm, &src);
	CHECK(rt_mesh_cache_hash_source(&src, d) == 1, "hash_source failed");
	make_base_key_desc(d, &kd);
	rt_mesh_cache_key_compute(&kd, &key);

	cache = rt_mesh_cache_create(dir);
	CHECK(cache != NULL, "cache create failed");
	CHECK(make_payload_from_synth(&sm, RT_MESH_CACHE_FLAG_HAS_MATS, 0, &payload), "payload alloc failed");

	/* Reject NaN position on store */
	CHECK(rt_mesh_cache_payload_copy(&bad, &payload), "copy failed");
	bad.pos[0] = NAN;
	CHECK(rt_mesh_cache_validate_payload(&bad, err, sizeof(err)) == 0, "NaN pos must fail validation");
	CHECK(rt_mesh_cache_store(cache, &key, &bad, &res) == RT_MESH_CACHE_INVALID, "NaN store must fail");
	rt_mesh_cache_payload_free(&bad);

	/* Reject Inf normal on store */
	CHECK(rt_mesh_cache_payload_copy(&bad, &payload), "copy failed");
	bad.nrm[1] = INFINITY;
	CHECK(rt_mesh_cache_validate_payload(&bad, err, sizeof(err)) == 0, "Inf nrm must fail validation");
	rt_mesh_cache_payload_free(&bad);

	/* Reject out-of-bounds triangle index on store */
	CHECK(rt_mesh_cache_payload_copy(&bad, &payload), "copy failed");
	bad.tris[2] = 99u;
	CHECK(rt_mesh_cache_validate_payload(&bad, err, sizeof(err)) == 0, "OOB index must fail validation");
	CHECK(rt_mesh_cache_store(cache, &key, &bad, &res) == RT_MESH_CACHE_INVALID, "OOB store must fail");
	rt_mesh_cache_payload_free(&bad);

	/* Store valid entry so we can corrupt its on-disk copy in multiple ways */
	CHECK(rt_mesh_cache_store(cache, &key, &payload, &res) == RT_MESH_CACHE_STORED, "valid store failed");
	CHECK(rt_mesh_cache_entry_path(cache, &key, path, sizeof(path)), "entry_path failed");

	/* 5a. Flip 1 bit in payload body -> CORRUPT_FALLBACK */
	rt_mesh_cache_clear_memory(cache);
	fp = fopen(path, "r+b");
	CHECK(fp != NULL, "open for flip failed");
	fseek(fp, 140, SEEK_SET);
	{
		int c = fgetc(fp);
		fseek(fp, 140, SEEK_SET);
		fputc(c ^ 0x01, fp);
	}
	fclose(fp);
	CHECK(rt_mesh_cache_lookup(cache, &key, &res) == RT_MESH_CACHE_CORRUPT_FALLBACK && res == NULL,
		"payload bit-flip must return CORRUPT_FALLBACK");

	/* 5b. Overwrite valid again, then craft valid CRC32+SHA256 with NaN position inside! */
	CHECK(rt_mesh_cache_store(cache, &key, &payload, &res) == RT_MESH_CACHE_STORED, "re-store failed");
	rt_mesh_cache_clear_memory(cache);
	{
		float nan_val = NAN;
		CHECK(resign_h1mc_file(path, 0u, &nan_val, sizeof(nan_val)), "resign NaN failed");
	}
	CHECK(rt_mesh_cache_lookup(cache, &key, &res) == RT_MESH_CACHE_CORRUPT_FALLBACK && res == NULL,
		"validly-checksummed NaN payload on disk must be rejected");

	/* 5c. Craft valid CRC32+SHA256 with out-of-bounds triangle index inside! */
	CHECK(rt_mesh_cache_store(cache, &key, &payload, &res) == RT_MESH_CACHE_STORED, "re-store 2 failed");
	rt_mesh_cache_clear_memory(cache);
	{
		/* Body layout: pos(48)+nrm(48)+tan(48)+bin(48)+uv(32) = 224 bytes before tris */
		uint32_t bad_idx = 42u;
		uint8_t le[4];
		put_u32_le(le, bad_idx);
		CHECK(resign_h1mc_file(path, 224u, le, 4u), "resign OOB index failed");
	}
	CHECK(rt_mesh_cache_lookup(cache, &key, &res) == RT_MESH_CACHE_CORRUPT_FALLBACK && res == NULL,
		"validly-checksummed OOB index on disk must be rejected");

	/* 5d. Truncated file */
	CHECK(rt_mesh_cache_store(cache, &key, &payload, &res) == RT_MESH_CACHE_STORED, "re-store 3 failed");
	rt_mesh_cache_clear_memory(cache);
	CHECK(truncate(path, 150) == 0, "truncate failed");
	CHECK(rt_mesh_cache_lookup(cache, &key, &res) == RT_MESH_CACHE_CORRUPT_FALLBACK && res == NULL,
		"truncated file must return CORRUPT_FALLBACK");

	/* 5e. Trailing garbage bytes */
	CHECK(rt_mesh_cache_store(cache, &key, &payload, &res) == RT_MESH_CACHE_STORED, "re-store 4 failed");
	rt_mesh_cache_clear_memory(cache);
	fp = fopen(path, "ab");
	CHECK(fp != NULL, "append open failed");
	fputc('X', fp);
	fclose(fp);
	CHECK(rt_mesh_cache_lookup(cache, &key, &res) == RT_MESH_CACHE_CORRUPT_FALLBACK && res == NULL,
		"trailing garbage must return CORRUPT_FALLBACK");

	/* 5f. Recovery: atomic overwrite repairs corrupt entry cleanly */
	CHECK(rt_mesh_cache_store(cache, &key, &payload, &res) == RT_MESH_CACHE_STORED, "recovery store failed");
	rt_mesh_cache_clear_memory(cache);
	CHECK(rt_mesh_cache_lookup(cache, &key, &res) == RT_MESH_CACHE_DISK_HIT && res != NULL,
		"recovered entry must DISK_HIT");

	rt_mesh_cache_payload_free(&payload);
	rt_mesh_cache_destroy(cache);
	printf("PASS test_corruption_and_validation\n");
}

/* ---------- Test 6: unwritable cache directory safe fallback ---------- */

static void test_unwritable_cache_fallback(const char *tmp_root)
{
	char blocker[1024], unwritable_dir[1100];
	struct synth_mesh sm;
	struct rt_mesh_cache_source_desc src;
	uint8_t d[32];
	struct rt_mesh_cache_key_desc kd;
	struct rt_mesh_cache_key key;
	struct rt_mesh_cache_payload payload;
	const struct rt_mesh_cache_payload *res1 = NULL, *res2 = NULL;
	struct rt_mesh_cache *cache;
	FILE *fp;

	/* Using a regular file as a parent path component guarantees unwritability
	 * even if tests ever run under root (unlike chmod 0555 alone). */
	snprintf(blocker, sizeof(blocker), "%s/not_a_dir", tmp_root);
	fp = fopen(blocker, "wb");
	CHECK(fp != NULL, "create blocker file failed");
	fputs("blocked", fp);
	fclose(fp);
	snprintf(unwritable_dir, sizeof(unwritable_dir), "%s/cache_sub", blocker);

	make_synth_mesh(&sm, 1.0f);
	make_source_desc(&sm, &src);
	CHECK(rt_mesh_cache_hash_source(&src, d) == 1, "hash_source failed");
	make_base_key_desc(d, &kd);
	rt_mesh_cache_key_compute(&kd, &key);
	CHECK(make_payload_from_synth(&sm, RT_MESH_CACHE_FLAG_HAS_MATS, 0, &payload), "payload alloc failed");

	cache = rt_mesh_cache_create(unwritable_dir);
	CHECK(cache != NULL, "cache create failed");
	CHECK(rt_mesh_cache_store(cache, &key, &payload, &res1) == RT_MESH_CACHE_UNWRITABLE,
		"unwritable dir must return UNWRITABLE");
	CHECK(res1 != NULL, "unwritable store must still return valid in-memory resident payload");
	CHECK(rt_mesh_cache_lookup(cache, &key, &res2) == RT_MESH_CACHE_MEM_HIT && res2 == res1,
		"in-memory dedup must still hit after unwritable disk fallback");

	rt_mesh_cache_payload_free(&payload);
	rt_mesh_cache_destroy(cache);
	printf("PASS test_unwritable_cache_fallback\n");
}

/* ---------- Test 7: concurrent single-flight request deduplication ---------- */

struct concurrent_ctx
{
	struct rt_mesh_cache      *cache;
	struct rt_mesh_cache_key   key;
	struct synth_mesh          sm;
	pthread_mutex_t            count_lock;
	int                        build_calls;
	const struct rt_mesh_cache_payload *results[4];
	enum rt_mesh_cache_status  statuses[4];
};

static int slow_build_cb(
	const struct rt_mesh_cache_key *key,
	struct rt_mesh_cache_payload *out_payload,
	void *user)
{
	struct concurrent_ctx *ctx = (struct concurrent_ctx *)user;
	struct timespec ts = { 0, 25 * 1000 * 1000 }; /* 25 ms */

	(void)key;
	nanosleep(&ts, NULL);
	pthread_mutex_lock(&ctx->count_lock);
	ctx->build_calls++;
	pthread_mutex_unlock(&ctx->count_lock);
	return make_payload_from_synth(&ctx->sm, RT_MESH_CACHE_FLAG_HAS_MATS, 0, out_payload);
}

struct worker_arg
{
	struct concurrent_ctx *ctx;
	int                    idx;
};

static void *worker_thread(void *p)
{
	struct worker_arg *a = (struct worker_arg *)p;
	a->ctx->statuses[a->idx] = rt_mesh_cache_get_or_build(
		a->ctx->cache, &a->ctx->key, slow_build_cb, a->ctx, &a->ctx->results[a->idx]);
	return NULL;
}

static void test_concurrent_dedup(const char *tmp_root)
{
	char dir[1024];
	struct concurrent_ctx ctx;
	struct rt_mesh_cache_source_desc src;
	uint8_t d[32];
	struct rt_mesh_cache_key_desc kd;
	pthread_t tids[4];
	struct worker_arg args[4];
	struct rt_mesh_cache_stats st;
	int i, stored_count = 0, mem_hit_count = 0;

	memset(&ctx, 0, sizeof(ctx));
	pthread_mutex_init(&ctx.count_lock, NULL);
	snprintf(dir, sizeof(dir), "%s/concurrent_dedup", tmp_root);
	ctx.cache = rt_mesh_cache_create(dir);
	CHECK(ctx.cache != NULL, "cache create failed");

	make_synth_mesh(&ctx.sm, 2.0f);
	make_source_desc(&ctx.sm, &src);
	CHECK(rt_mesh_cache_hash_source(&src, d) == 1, "hash_source failed");
	make_base_key_desc(d, &kd);
	rt_mesh_cache_key_compute(&kd, &ctx.key);

	for (i = 0; i < 4; i++)
	{
		args[i].ctx = &ctx;
		args[i].idx = i;
		CHECK(pthread_create(&tids[i], NULL, worker_thread, &args[i]) == 0, "pthread_create failed");
	}
	for (i = 0; i < 4; i++)
		pthread_join(tids[i], NULL);

	CHECK(ctx.build_calls == 1, "concurrent single-flight must invoke build_fn exactly once");
	for (i = 0; i < 4; i++)
	{
		CHECK(ctx.results[i] != NULL, "worker got NULL payload");
		CHECK(ctx.results[i] == ctx.results[0], "all workers must share identical resident pointer");
		if (ctx.statuses[i] == RT_MESH_CACHE_STORED)
			stored_count++;
		else if (ctx.statuses[i] == RT_MESH_CACHE_MEM_HIT)
			mem_hit_count++;
	}
	CHECK(stored_count == 1 && mem_hit_count == 3, "expected 1 STORED + 3 MEM_HIT across 4 concurrent callers");

	rt_mesh_cache_get_stats(ctx.cache, &st);
	CHECK(st.resident_entries == 1u, "dedup must produce exactly 1 resident entry");

	rt_mesh_cache_destroy(ctx.cache);
	pthread_mutex_destroy(&ctx.count_lock);
	printf("PASS test_concurrent_dedup\n");
}

int main(int argc, char **argv)
{
	char tmp_template[] = "/tmp/openh1_rt_mesh_cache_test_XXXXXX";
	const char *root = (argc > 1 && argv[1][0]) ? argv[1] : mkdtemp(tmp_template);
	if (!root)
	{
		fprintf(stderr, "FAIL: mkdtemp failed\n");
		return 1;
	}

	test_miss_write_disk_mem_hit(root);
	test_changed_input_invalidation();
	test_parent_child_derivation();
	test_portable_key_invariance(root);
	test_corruption_and_validation(root);
	test_unwritable_cache_fallback(root);
	test_concurrent_dedup(root);

	if (g_failures != 0)
	{
		fprintf(stderr, "FAILED: %d failure(s)\n", g_failures);
		return 1;
	}
	printf("ALL RT_MESH_CACHE TESTS PASSED (7/7)\n");
	return 0;
}
