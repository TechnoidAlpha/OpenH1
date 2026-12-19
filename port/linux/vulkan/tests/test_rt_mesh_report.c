/*
TEST_RT_MESH_REPORT.C

Standalone C11 unit test for port/linux/vulkan/rt_mesh_report.{h,c} (Part 3 Proposal D).
Verifies:
1. Exact Astra F8 Markdown columns & formatting
2. Unique BLAS byte accounting (counted ONCE per unique blas_id across instances & shared rows)
3. Separation of resident-but-unused tiers from active scene geometry & BLAS totals
4. Cursor hit row identification (callout + [cursor] table marker + global switcher)
5. Visibility of degraded & declined assets even when no refinement succeeded
6. Cell sanitization (pipes, backticks, newlines) & empty-snapshot handling
7. Atomic file publishing & removal
*/

#define _POSIX_C_SOURCE 200809L

#include "rt_mesh_report.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_failures = 0;

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
		g_failures++; \
		return; \
	} \
} while (0)

static struct rt_mesh_report_entry make_entry(
	const char *model,
	const char *perm,
	int32_t node,
	int32_t tier,
	const char *expected,
	const char *actual,
	const char *source,
	uint32_t rev,
	uint32_t in_tris,
	uint32_t out_tris,
	uint32_t instances,
	uint64_t blas_id,
	uint64_t blas_bytes,
	const char *cache_status,
	int degraded,
	int declined,
	const char *reason,
	int cursor_hit,
	int resident)
{
	struct rt_mesh_report_entry e;
	memset(&e, 0, sizeof(e));
	if (model)        snprintf(e.model, sizeof(e.model), "%s", model);
	if (perm)         snprintf(e.permutation, sizeof(e.permutation), "%s", perm);
	e.node = node;
	e.tier = tier;
	if (expected)     snprintf(e.expected_provider, sizeof(e.expected_provider), "%s", expected);
	if (actual)       snprintf(e.actual_provider, sizeof(e.actual_provider), "%s", actual);
	if (source)       snprintf(e.source, sizeof(e.source), "%s", source);
	e.revision = rev;
	e.input_tris = in_tris;
	e.output_tris = out_tris;
	e.instance_count = instances;
	e.blas_id = blas_id;
	e.blas_bytes = blas_bytes;
	if (cache_status) snprintf(e.cache_status, sizeof(e.cache_status), "%s", cache_status);
	e.degraded = degraded;
	e.declined = declined;
	if (reason)       snprintf(e.degradation_reason, sizeof(e.degradation_reason), "%s", reason);
	e.cursor_hit = cursor_hit;
	e.resident = resident;
	return e;
}

static void test_blas_dedup_unused_separation_cursor_and_degraded(void)
{
	struct rt_mesh_report_snapshot snap;
	struct rt_mesh_report_summary sum;
	struct rt_mesh_report_entry e;
	char md[16384];
	size_t n, need;
	const char *unused_hdr;
	const char *p_shared_a, *p_shared_b, *p_unused, *p_declined, *p_degraded, *p_cursor;

	rt_mesh_report_snapshot_init(&snap);

	/* 1. Active mesh with 12 instances sharing BLAS #100 (262144 bytes) */
	e = make_entry("scenery/rocks/b30_rock_a", "__base", 0, RT_MESH_REPORT_TIER_NEAR,
		"generic_relief", "generic_relief", "cache_disk", 2u,
		336u, 1344u, 12u, 100u, 262144u, "disk_hit", 0, 0, "", 0, 1);
	CHECK(rt_mesh_report_snapshot_add(&snap, &e), "add rock_a");

	/* 2. Second active row sharing the EXACT same static BLAS #100 (must NOT double-count 262144!) */
	e = make_entry("scenery/rocks/b30_rock_a", "mossy", 0, RT_MESH_REPORT_TIER_NEAR,
		"generic_relief", "generic_relief", "cache_mem", 2u,
		336u, 1344u, 5u, 100u, 262144u, "mem_hit", 0, 0, "", 0, 1);
	CHECK(rt_mesh_report_snapshot_add(&snap, &e), "add rock_a mossy");

	/* 3. Active FP cursor-hit mesh on BLAS #200 (131072 bytes) */
	e = make_entry("weapons/sniper rifle/fp/fp", "__base", 1, RT_MESH_REPORT_TIER_NEAR,
		"sniper_r9", "sniper_r9", "host_recipe", 9u,
		1420u, 59252u, 1u, 200u, 131072u, "stored", 0, 0, "", 1, 1);
	CHECK(rt_mesh_report_snapshot_add(&snap, &e), "add sniper cursor hit");

	/* 4. Degraded vehicle fallback (dedicated recipe fell back to generic_pn) on BLAS #250 */
	e = make_entry("vehicles/ghost/ghost", "__base", 3, RT_MESH_REPORT_TIER_NEAR,
		"ghost_r7", "generic_pn", "retail_fallback", 7u,
		410u, 1640u, 2u, 250u, 32768u, "miss", 1, 0, "missing_node_from_bind", 0, 1);
	CHECK(rt_mesh_report_snapshot_add(&snap, &e), "add degraded ghost");

	/* 5. Declined asset where NO refinement succeeded (output_tris=0, inst=0, blas=0, resident=0) */
	e = make_entry("scenery/rocks/b30_beach_study", "__base", 0, RT_MESH_REPORT_TIER_NEAR,
		"b30_rock_study", "none", "declined", 14u,
		336u, 0u, 0u, 0u, 0u, "n/a", 0, 1, "opt_in_study_disabled", 0, 0);
	CHECK(rt_mesh_report_snapshot_add(&snap, &e), "add declined study");

	/* 6. Resident-but-unused Crowd tier on BLAS #300 (65536 bytes): MUST NOT inflate active BLAS bytes! */
	e = make_entry("characters/cyborg/cyborg", "__base", -1, RT_MESH_REPORT_TIER_CROWD,
		"chief_r15", "chief_r15", "cache_disk", 15u,
		1800u, 7814u, 0u, 300u, 65536u, "disk_hit", 0, 0, "", 0, 1);
	CHECK(rt_mesh_report_snapshot_add(&snap, &e), "add resident unused chief crowd");

	/* 7. Resident-but-unused tier referencing ALREADY-ACTIVE BLAS #100 (must not double-count total!) */
	e = make_entry("scenery/rocks/b30_rock_a", "wet_unused", 0, RT_MESH_REPORT_TIER_MID,
		"generic_relief", "generic_relief", "cache_mem", 2u,
		336u, 1344u, 0u, 100u, 262144u, "mem_hit", 0, 0, "", 0, 1);
	CHECK(rt_mesh_report_snapshot_add(&snap, &e), "add resident unused shared blas");

	rt_mesh_report_summarize(&snap, &sum);
	CHECK(sum.active_entries == 5u, "expected 5 active entries (including degraded + declined)");
	CHECK(sum.active_instances == 20u, "expected 12+5+1+2+0 = 20 active instances");
	CHECK(sum.active_unique_blas_count == 3u, "expected 3 unique active BLASes (#100, #200, #250)");
	CHECK(sum.active_unique_blas_bytes == (262144u + 131072u + 32768u),
		"active BLAS bytes must count each unique BLAS once");
	CHECK(sum.unused_entries == 2u, "expected 2 resident-but-unused entries");
	CHECK(sum.unused_unique_blas_count == 1u, "expected 1 unique unused-only BLAS (#300; #100 already active)");
	CHECK(sum.unused_unique_blas_bytes == 65536u, "unused BLAS bytes must be 65536");
	CHECK(sum.total_unique_blas_count == 4u, "expected 4 total unique BLASes");
	CHECK(sum.total_unique_blas_bytes == (262144u + 131072u + 32768u + 65536u),
		"total unique BLAS bytes mismatch");
	CHECK(sum.degraded_count == 1u && sum.declined_count == 1u, "degraded/declined counts wrong");
	CHECK(sum.cursor_hit_index == 2, "cursor_hit_index wrong");

	need = rt_mesh_report_format_markdown(&snap, NULL, 0u);
	CHECK(need > 0u && need < sizeof(md), "measure length invalid");
	n = rt_mesh_report_format_markdown(&snap, md, sizeof(md));
	CHECK(n == need && strlen(md) == need, "formatted length mismatch");

	/* Check heading and exact columns */
	CHECK(strstr(md, "## Active refined meshes\n\n") == md, "missing section heading");
	CHECK(strstr(md, "| Model | Perm | Node | Tier | Expected | Actual | Source | Rev | Tris (in->out) | Inst | BLAS bytes | Cache | Reason |") != NULL,
		"missing required Markdown columns");
	CHECK(strstr(md, "3 unique BLAS (425984 B") != NULL, "active unique BLAS summary mismatch");
	CHECK(strstr(md, "Resident unused tiers: 2 rows, 1 unique unused BLAS (65536 B") != NULL,
		"unused unique BLAS summary mismatch");
	CHECK(strstr(md, "- Degraded / declined: 1 degraded, 1 declined\n") != NULL,
		"missing degraded/declined summary line");
	CHECK(strstr(md, "- Cursor hit: weapons/sniper rifle/fp/fp (perm=__base, node=1, tier=Near, provider=sniper_r9, tris=1420->59252)\n") != NULL,
		"missing cursor hit callout");

	/* Check subsection separation */
	unused_hdr = strstr(md, "### Resident unused tiers");
	CHECK(unused_hdr != NULL, "missing Resident unused tiers subsection");

	p_cursor = strstr(md, "| [cursor] weapons/sniper rifle/fp/fp |");
	CHECK(p_cursor != NULL && p_cursor < unused_hdr, "cursor hit row must be marked in active table");

	p_degraded = strstr(md, "| vehicles/ghost/ghost | __base | 3 | Near | ghost_r7 | generic_pn | retail_fallback | v7 | 410->1640 | 2 | 32768 | miss | degraded: missing_node_from_bind |");
	CHECK(p_degraded != NULL && p_degraded < unused_hdr, "degraded row must be visible in active table");

	p_declined = strstr(md, "| scenery/rocks/b30_beach_study | __base | 0 | Near | b30_rock_study | none | declined | v14 | 336->0 | 0 | 0 | n/a | declined: opt_in_study_disabled |");
	CHECK(p_declined != NULL && p_declined < unused_hdr, "declined row must stay visible even with 0 output tris & 0 instances");

	p_shared_a = strstr(md, "| scenery/rocks/b30_rock_a | __base | 0 | Near | generic_relief | generic_relief | cache_disk | v2 | 336->1344 | 12 | 262144 | disk_hit | - |");
	p_shared_b = strstr(md, "| scenery/rocks/b30_rock_a | mossy | 0 | Near | generic_relief | generic_relief | cache_mem | v2 | 336->1344 | 5 | 262144 (shared) | mem_hit | - |");
	CHECK(p_shared_a != NULL && p_shared_b != NULL, "shared BLAS rows must show first + (shared)");

	p_unused = strstr(unused_hdr, "| characters/cyborg/cyborg | __base | all | Crowd | chief_r15 | chief_r15 | cache_disk | v15 | 1800->7814 | 0 | 65536 | disk_hit | - |");
	CHECK(p_unused != NULL, "resident unused Crowd tier must appear under Resident unused tiers");
	CHECK(strstr(md, "characters/cyborg/cyborg") == p_unused + 2, "unused tier must NOT appear in active table");

	rt_mesh_report_snapshot_free(&snap);
	printf("PASS test_blas_dedup_unused_separation_cursor_and_degraded\n");
}

static void test_sanitization_empty_and_publish(const char *tmp_root)
{
	struct rt_mesh_report_snapshot snap;
	struct rt_mesh_report_entry e1, e2;
	char md[4096];
	char path[1024];
	FILE *fp;
	size_t n;

	/* Empty snapshot -> 0 bytes */
	rt_mesh_report_snapshot_init(&snap);
	CHECK(rt_mesh_report_format_markdown(&snap, md, sizeof(md)) == 0u && md[0] == '\0',
		"empty snapshot must format as empty string");

	/* Sanitize pipes, backticks, and newlines */
	e1 = make_entry("bad|model`name\ninjected", "p|0", 0, RT_MESH_REPORT_TIER_NEAR,
		"exp|1", "act`1", "host", 1u, 10u, 20u, 1u, 55u, 4096u, "stored",
		1, 0, "bad|reason`with\nnewline", 1, 1);
	CHECK(rt_mesh_report_snapshot_add(&snap, &e1), "add bad entry");
	n = rt_mesh_report_format_markdown(&snap, md, sizeof(md));
	CHECK(n > 0u, "formatted sanitized entry");
	CHECK(strchr(md, '`') == NULL, "backticks must be stripped from report cells");
	CHECK(strstr(md, "bad model name injected") != NULL, "sanitized model name missing");
	CHECK(strstr(md, "degraded: bad reason with newline") != NULL, "sanitized reason missing");
	rt_mesh_report_snapshot_free(&snap);

	/* Global registry upsert, cursor-hit switching, atomic file publish, and empty cleanup */
	snprintf(path, sizeof(path), "%s/published_active_meshes.md", tmp_root);
	rt_mesh_report_global_reset();

	e1 = make_entry("vehicles/warthog/warthog", "__base", 0, RT_MESH_REPORT_TIER_NEAR,
		"warthog_r8", "warthog_r8", "host_recipe", 8u, 900u, 3600u, 2u, 701u, 98304u, "stored", 0, 0, "", 0, 1);
	e2 = make_entry("vehicles/pelican/pelican", "__base", 0, RT_MESH_REPORT_TIER_NEAR,
		"pelican_r6", "pelican_r6", "cache_disk", 6u, 1500u, 6000u, 1u, 702u, 163840u, "disk_hit", 0, 0, "", 0, 1);

	CHECK(rt_mesh_report_global_upsert(&e1), "global upsert e1");
	CHECK(rt_mesh_report_global_upsert(&e2), "global upsert e2");
	CHECK(rt_mesh_report_global_set_cursor_hit("vehicles/pelican/pelican", "__base", 0, RT_MESH_REPORT_TIER_NEAR) == 1,
		"set cursor hit pelican");
	CHECK(rt_mesh_report_global_publish(path) == 1, "global publish failed");

	fp = fopen(path, "rb");
	CHECK(fp != NULL, "published file missing");
	n = fread(md, 1u, sizeof(md) - 1u, fp);
	fclose(fp);
	md[n] = '\0';
	CHECK(strstr(md, "| [cursor] vehicles/pelican/pelican |") != NULL, "published file missing cursor hit");
	CHECK(strstr(md, "| vehicles/warthog/warthog |") != NULL, "published file missing warthog");

	/* Reset & publish empty removes stale file */
	rt_mesh_report_global_reset();
	CHECK(rt_mesh_report_global_publish(path) == 1, "empty publish failed");
	CHECK(access(path, F_OK) != 0, "empty publish should remove stale snapshot file");

	printf("PASS test_sanitization_empty_and_publish\n");
}

int main(int argc, char **argv)
{
	char tmp_template[] = "/tmp/openh1_rt_mesh_report_test_XXXXXX";
	const char *root = (argc > 1 && argv[1][0]) ? argv[1] : mkdtemp(tmp_template);
	if (!root)
	{
		fprintf(stderr, "FAIL: mkdtemp failed\n");
		return 1;
	}

	test_blas_dedup_unused_separation_cursor_and_degraded();
	test_sanitization_empty_and_publish(root);

	if (g_failures != 0)
	{
		fprintf(stderr, "FAILED: %d failure(s)\n", g_failures);
		return 1;
	}
	printf("ALL RT_MESH_REPORT TESTS PASSED (2/2)\n");
	return 0;
}
