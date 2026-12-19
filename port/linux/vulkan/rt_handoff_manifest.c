/*
RT_HANDOFF_MANIFEST.C

C11 host runtime manifest loader for compiled Astra asset handoffs (.h1h, magic "H1HM").
Supports Format Version 2 (with 100% Format Version 1 backward compatibility),
(folded_model_tag, variant) identity, external geometry/atlas.json charts,
per-part retail fingerprints with protected face CRC verification, rigid batch
descriptors, and declarative optic/display-hook records.
*/

#include "rt_handoff_manifest.h"
#include "rt_handoff_builtin.inc"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dirent.h>
#endif

#if defined(HALO_VULKAN) && defined(__has_include)
#if __has_include("host.h") && __has_include("halo_android_abi.h")
#include "host.h"
#define RT_HANDOFF_USE_HOST_LOG 1
#endif
#endif

/* ---------- Logging helper (host_logf in Vulkan host, stderr fallback standalone) ---------- */

static void rt_handoff_log(int is_warn, const char *fmt, ...)
{
	char msg[512];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);

#ifdef RT_HANDOFF_USE_HOST_LOG
	host_logf(is_warn ? HOST_LOG_WARN : HOST_LOG_INFO, "vulkan: handoff: %s", msg);
#else
	if (is_warn)
	{
		fprintf(stderr, "handoff: warn: %s\n", msg);
	}
	else
	{
		const char *env = getenv("HALO_HANDOFF_LOG");
		if (env && strcmp(env, "1") == 0)
			fprintf(stderr, "handoff: info: %s\n", msg);
	}
#endif
}

/* ---------- String folding & wildcard helpers ---------- */

static void rt_handoff_fold(const char *src, char *dst, size_t cap)
{
	size_t i = 0u;

	if (!dst || cap == 0u)
		return;
	if (!src)
	{
		dst[0] = '\0';
		return;
	}
	for (; src[i] != '\0' && i + 1u < cap; i++)
	{
		unsigned char c = (unsigned char)src[i];
		dst[i] = (c == '\\') ? '/' : (char)tolower(c);
	}
	dst[i] = '\0';
}

static int rt_handoff_str_eq_ci(const char *a, const char *b)
{
	if (!a || !b)
		return 0;
	while (*a && *b)
	{
		unsigned char ca = (unsigned char)*a++;
		unsigned char cb = (unsigned char)*b++;
		if (ca == '\\') ca = '/';
		if (cb == '\\') cb = '/';
		if (tolower(ca) != tolower(cb))
			return 0;
	}
	return *a == '\0' && *b == '\0';
}

static int rt_handoff_glob_match(const char *pat, const char *str)
{
	const char *star_pat = NULL;
	const char *star_str = NULL;

	while (*str)
	{
		if (*pat == '*')
		{
			star_pat = ++pat;
			star_str = str;
		}
		else if (*pat == *str)
		{
			pat++;
			str++;
		}
		else if (star_pat)
		{
			pat = star_pat;
			str = ++star_str;
		}
		else
		{
			return 0;
		}
	}
	while (*pat == '*')
		pat++;
	return *pat == '\0';
}

static int rt_handoff_ends_with_h1h(const char *name)
{
	size_t n;

	if (!name)
		return 0;
	n = strlen(name);
	if (n < 4u)
		return 0;
	return tolower((unsigned char)name[n - 4u]) == '.' &&
		tolower((unsigned char)name[n - 3u]) == 'h' &&
		tolower((unsigned char)name[n - 2u]) == '1' &&
		tolower((unsigned char)name[n - 1u]) == 'h';
}

static char *rt_handoff_strdup(const char *s)
{
	size_t n;
	char *copy;

	if (!s)
		return NULL;
	n = strlen(s) + 1u;
	copy = (char *)malloc(n);
	if (copy)
		memcpy(copy, s, n);
	return copy;
}

static int rt_handoff_cmp_cstr(const void *a, const void *b)
{
	const char *const *sa = (const char *const *)a;
	const char *const *sb = (const char *const *)b;
	return strcmp(*sa, *sb);
}

static int rt_handoff_cmp_u32(const void *a, const void *b)
{
	uint32_t ua = *(const uint32_t *)a;
	uint32_t ub = *(const uint32_t *)b;
	return (ua < ub) ? -1 : ((ua > ub) ? 1 : 0);
}

/* ---------- IEEE 802.3 CRC-32 (exact match to Python zlib.crc32) ---------- */

uint32_t rt_handoff_crc32(const void *data, size_t len)
{
	const uint8_t *bytes = (const uint8_t *)data;
	uint32_t crc = 0xFFFFFFFFu;
	size_t i;

	if (!bytes && len > 0u)
		return 0u;
	for (i = 0u; i < len; i++)
	{
		uint32_t b = (uint32_t)bytes[i];
		int bit;
		crc ^= b;
		for (bit = 0; bit < 8; bit++)
		{
			uint32_t mask = -(crc & 1u);
			crc = (crc >> 1u) ^ (0xEDB88320u & mask);
		}
	}
	return ~crc;
}

uint32_t rt_handoff_protected_faces_crc32(const uint32_t *face_indices, uint32_t count)
{
	uint32_t *sorted;
	uint8_t *le_buf;
	uint32_t crc, i;

	if (!face_indices || count == 0u)
		return 0u;

	sorted = (uint32_t *)malloc((size_t)count * sizeof(uint32_t));
	if (!sorted)
		return 0u;
	memcpy(sorted, face_indices, (size_t)count * sizeof(uint32_t));
	if (count > 1u)
		qsort(sorted, (size_t)count, sizeof(uint32_t), rt_handoff_cmp_u32);

	le_buf = (uint8_t *)malloc((size_t)count * 4u);
	if (!le_buf)
	{
		free(sorted);
		return 0u;
	}
	for (i = 0u; i < count; i++)
	{
		uint32_t v = sorted[i];
		le_buf[i * 4u + 0u] = (uint8_t)(v & 0xFFu);
		le_buf[i * 4u + 1u] = (uint8_t)((v >> 8u) & 0xFFu);
		le_buf[i * 4u + 2u] = (uint8_t)((v >> 16u) & 0xFFu);
		le_buf[i * 4u + 3u] = (uint8_t)((v >> 24u) & 0xFFu);
	}
	crc = rt_handoff_crc32(le_buf, (size_t)count * 4u);
	free(le_buf);
	free(sorted);
	return crc;
}

/* ---------- Runtime Registry State ---------- */

struct rt_handoff_source
{
	uint8_t                                    *owned_blob;          /* NULL for built-in static tables */
	struct rt_handoff_asset_record             *owned_upcast_assets; /* non-NULL for v1 upcast arrays */
	const struct rt_handoff_asset_record       *assets;
	uint32_t                                    asset_count;
	const struct rt_handoff_material_record    *materials;
	uint32_t                                    material_count;
	const struct rt_handoff_emitter_record     *emitters;
	uint32_t                                    emitter_count;
	const struct rt_handoff_attachment_record  *attachments;
	uint32_t                                    attachment_count;
	const struct rt_handoff_uv_rect_record     *uv_rects;
	uint32_t                                    uv_rect_count;
	const struct rt_handoff_atlas_chart_record *atlas_charts;
	uint32_t                                    atlas_chart_count;
	const struct rt_handoff_retail_part_record *retail_parts;
	uint32_t                                    retail_part_count;
	const struct rt_handoff_rigid_batch_record *rigid_batches;
	uint32_t                                    rigid_batch_count;
	const struct rt_handoff_optic_record       *optics;
	uint32_t                                    optic_count;
};

struct rt_handoff_active_entry
{
	uint32_t source_idx;
	uint32_t local_idx;
};

static struct
{
	int initialized;
	struct rt_handoff_source *sources;
	uint32_t source_count;
	uint32_t source_cap;
	struct rt_handoff_active_entry *active;
	uint32_t active_count;
	uint32_t active_cap;
} g_handoff;

static int rt_handoff_push_source(const struct rt_handoff_source *src, uint32_t *out_idx)
{
	if (g_handoff.source_count >= g_handoff.source_cap)
	{
		uint32_t new_cap = g_handoff.source_cap ? (g_handoff.source_cap * 2u) : 8u;
		struct rt_handoff_source *grown = (struct rt_handoff_source *)realloc(
			g_handoff.sources, (size_t)new_cap * sizeof(*grown));
		if (!grown)
			return 0;
		g_handoff.sources = grown;
		g_handoff.source_cap = new_cap;
	}
	g_handoff.sources[g_handoff.source_count] = *src;
	if (out_idx)
		*out_idx = g_handoff.source_count;
	g_handoff.source_count++;
	return 1;
}

static int rt_handoff_register_active(uint32_t source_idx, uint32_t local_idx, int *out_replaced)
{
	const struct rt_handoff_asset_record *rec = &g_handoff.sources[source_idx].assets[local_idx];
	uint32_t i;

	if (out_replaced)
		*out_replaced = 0;

	/* Key active registry by (folded tag_path, variant) so Campaign Chief and
	 * Multiplayer Chief coexist cleanly regardless of registration order. */
	for (i = 0u; i < g_handoff.active_count; i++)
	{
		const struct rt_handoff_active_entry *ae = &g_handoff.active[i];
		const struct rt_handoff_asset_record *existing =
			&g_handoff.sources[ae->source_idx].assets[ae->local_idx];
		if (rt_handoff_str_eq_ci(existing->tag_path, rec->tag_path) &&
			existing->variant == rec->variant)
		{
			g_handoff.active[i].source_idx = source_idx;
			g_handoff.active[i].local_idx = local_idx;
			if (out_replaced)
				*out_replaced = 1;
			return 1;
		}
	}

	if (g_handoff.active_count >= g_handoff.active_cap)
	{
		uint32_t new_cap = g_handoff.active_cap ? (g_handoff.active_cap * 2u) : 16u;
		struct rt_handoff_active_entry *grown = (struct rt_handoff_active_entry *)realloc(
			g_handoff.active, (size_t)new_cap * sizeof(*grown));
		if (!grown)
			return 0;
		g_handoff.active = grown;
		g_handoff.active_cap = new_cap;
	}
	g_handoff.active[g_handoff.active_count].source_idx = source_idx;
	g_handoff.active[g_handoff.active_count].local_idx = local_idx;
	g_handoff.active_count++;
	return 1;
}

static void rt_handoff_register_builtins(void)
{
	struct rt_handoff_source src;
	uint32_t sidx = 0u, i;

	memset(&src, 0, sizeof(src));
	src.owned_blob = NULL;
	src.owned_upcast_assets = NULL;
	src.assets = g_rt_handoff_builtin_assets;
	src.asset_count = RT_HANDOFF_BUILTIN_ASSET_COUNT;
	src.materials = g_rt_handoff_builtin_materials;
	src.material_count = RT_HANDOFF_BUILTIN_MATERIAL_COUNT;
	src.emitters = g_rt_handoff_builtin_emitters;
	src.emitter_count = RT_HANDOFF_BUILTIN_EMITTER_COUNT;
	src.attachments = g_rt_handoff_builtin_attachments;
	src.attachment_count = RT_HANDOFF_BUILTIN_ATTACHMENT_COUNT;
	src.uv_rects = g_rt_handoff_builtin_uv_rects;
	src.uv_rect_count = RT_HANDOFF_BUILTIN_UV_RECT_COUNT;
	src.atlas_charts = g_rt_handoff_builtin_atlas_charts;
	src.atlas_chart_count = RT_HANDOFF_BUILTIN_ATLAS_CHART_COUNT;
	src.retail_parts = g_rt_handoff_builtin_retail_parts;
	src.retail_part_count = RT_HANDOFF_BUILTIN_RETAIL_PART_COUNT;
	src.rigid_batches = g_rt_handoff_builtin_rigid_batches;
	src.rigid_batch_count = RT_HANDOFF_BUILTIN_RIGID_BATCH_COUNT;
	src.optics = g_rt_handoff_builtin_optics;
	src.optic_count = RT_HANDOFF_BUILTIN_OPTIC_COUNT;

	if (!rt_handoff_push_source(&src, &sidx))
		return;
	for (i = 0u; i < src.asset_count; i++)
		rt_handoff_register_active(sidx, i, NULL);
}

static int rt_handoff_check_section(
	uint32_t offset,
	uint32_t count,
	size_t elem_size,
	size_t header_bytes,
	size_t total_bytes)
{
	uint64_t span;

	if (count == 0u)
		return (size_t)offset <= total_bytes;
	if ((size_t)offset < header_bytes || (size_t)offset > total_bytes)
		return 0;
	if ((offset & 3u) != 0u)
		return 0;
	span = (uint64_t)count * (uint64_t)elem_size;
	if (span > (uint64_t)(total_bytes - (size_t)offset))
		return 0;
	return 1;
}

static int rt_handoff_str_terminated(const char *buf, size_t cap)
{
	return memchr(buf, '\0', cap) != NULL;
}

static int rt_handoff_validate_v1_blob(
	const uint8_t *blob,
	size_t size,
	const struct rt_handoff_file_header_v1 *hdr,
	const char *path)
{
	uint32_t crc, i;
	const struct rt_handoff_asset_record_v1 *assets;

	if (hdr->header_bytes != (uint32_t)sizeof(*hdr) || (size_t)hdr->total_bytes != size)
	{
		rt_handoff_log(1, "%s: v1 header/total byte size mismatch (hdr=%u total=%u actual=%zu)",
			path, hdr->header_bytes, hdr->total_bytes, size);
		return 0;
	}
	crc = rt_handoff_crc32(blob + sizeof(*hdr), size - sizeof(*hdr));
	if (crc != hdr->content_crc32)
	{
		rt_handoff_log(1, "%s: v1 CRC-32 mismatch (stored=0x%08x computed=0x%08x)",
			path, hdr->content_crc32, crc);
		return 0;
	}
	if (!rt_handoff_check_section(hdr->asset_offset, hdr->asset_count,
			sizeof(struct rt_handoff_asset_record_v1), sizeof(*hdr), size) ||
		!rt_handoff_check_section(hdr->material_offset, hdr->material_count,
			sizeof(struct rt_handoff_material_record), sizeof(*hdr), size) ||
		!rt_handoff_check_section(hdr->emitter_offset, hdr->emitter_count,
			sizeof(struct rt_handoff_emitter_record), sizeof(*hdr), size) ||
		!rt_handoff_check_section(hdr->attachment_offset, hdr->attachment_count,
			sizeof(struct rt_handoff_attachment_record), sizeof(*hdr), size) ||
		!rt_handoff_check_section(hdr->uv_rect_offset, hdr->uv_rect_count,
			sizeof(struct rt_handoff_uv_rect_record), sizeof(*hdr), size))
	{
		rt_handoff_log(1, "%s: corrupt v1 section table bounds", path);
		return 0;
	}

	assets = (const struct rt_handoff_asset_record_v1 *)(blob + hdr->asset_offset);
	for (i = 0u; i < hdr->asset_count; i++)
	{
		const struct rt_handoff_asset_record_v1 *a = &assets[i];
		if (!rt_handoff_str_terminated(a->asset_id, sizeof(a->asset_id)) ||
			!rt_handoff_str_terminated(a->tag_path, sizeof(a->tag_path)) ||
			!rt_handoff_str_terminated(a->shader_prefix, sizeof(a->shader_prefix)) ||
			!rt_handoff_str_terminated(a->shader_prefix_alt, sizeof(a->shader_prefix_alt)) ||
			!rt_handoff_str_terminated(a->env_toggle, sizeof(a->env_toggle)) ||
			!rt_handoff_str_terminated(a->revision, sizeof(a->revision)) ||
			a->tag_path[0] == '\0')
		{
			rt_handoff_log(1, "%s: v1 asset[%u] has unterminated or empty string", path, i);
			return 0;
		}
		if ((uint64_t)a->material_first + (uint64_t)a->material_count > (uint64_t)hdr->material_count ||
			(uint64_t)a->emitter_first + (uint64_t)a->emitter_count > (uint64_t)hdr->emitter_count ||
			(uint64_t)a->attachment_first + (uint64_t)a->attachment_count > (uint64_t)hdr->attachment_count ||
			(uint64_t)a->uv_rect_first + (uint64_t)a->uv_rect_count > (uint64_t)hdr->uv_rect_count)
		{
			rt_handoff_log(1, "%s: v1 asset[%u] slice out of range", path, i);
			return 0;
		}
	}
	return 1;
}

static int rt_handoff_validate_v2_blob(
	const uint8_t *blob,
	size_t size,
	const struct rt_handoff_file_header *hdr,
	const char *path)
{
	uint32_t crc, i;
	const struct rt_handoff_asset_record *assets;
	const struct rt_handoff_atlas_chart_record *charts;
	const struct rt_handoff_retail_part_record *rparts;
	const struct rt_handoff_rigid_batch_record *batches;
	const struct rt_handoff_optic_record *optics;

	if (hdr->header_bytes != (uint32_t)sizeof(*hdr) ||
		(size_t)hdr->total_bytes != size ||
		hdr->asset_record_bytes != (uint32_t)sizeof(struct rt_handoff_asset_record))
	{
		rt_handoff_log(1, "%s: v2 header/record size mismatch (hdr=%u rec=%u total=%u actual=%zu)",
			path, hdr->header_bytes, hdr->asset_record_bytes, hdr->total_bytes, size);
		return 0;
	}
	crc = rt_handoff_crc32(blob + sizeof(*hdr), size - sizeof(*hdr));
	if (crc != hdr->content_crc32)
	{
		rt_handoff_log(1, "%s: v2 CRC-32 mismatch (stored=0x%08x computed=0x%08x)",
			path, hdr->content_crc32, crc);
		return 0;
	}
	if (!rt_handoff_check_section(hdr->asset_offset, hdr->asset_count,
			sizeof(struct rt_handoff_asset_record), sizeof(*hdr), size) ||
		!rt_handoff_check_section(hdr->material_offset, hdr->material_count,
			sizeof(struct rt_handoff_material_record), sizeof(*hdr), size) ||
		!rt_handoff_check_section(hdr->emitter_offset, hdr->emitter_count,
			sizeof(struct rt_handoff_emitter_record), sizeof(*hdr), size) ||
		!rt_handoff_check_section(hdr->attachment_offset, hdr->attachment_count,
			sizeof(struct rt_handoff_attachment_record), sizeof(*hdr), size) ||
		!rt_handoff_check_section(hdr->uv_rect_offset, hdr->uv_rect_count,
			sizeof(struct rt_handoff_uv_rect_record), sizeof(*hdr), size) ||
		!rt_handoff_check_section(hdr->atlas_chart_offset, hdr->atlas_chart_count,
			sizeof(struct rt_handoff_atlas_chart_record), sizeof(*hdr), size) ||
		!rt_handoff_check_section(hdr->retail_part_offset, hdr->retail_part_count,
			sizeof(struct rt_handoff_retail_part_record), sizeof(*hdr), size) ||
		!rt_handoff_check_section(hdr->rigid_batch_offset, hdr->rigid_batch_count,
			sizeof(struct rt_handoff_rigid_batch_record), sizeof(*hdr), size) ||
		!rt_handoff_check_section(hdr->optic_offset, hdr->optic_count,
			sizeof(struct rt_handoff_optic_record), sizeof(*hdr), size))
	{
		rt_handoff_log(1, "%s: corrupt v2 section table bounds", path);
		return 0;
	}

	assets = (const struct rt_handoff_asset_record *)(blob + hdr->asset_offset);
	for (i = 0u; i < hdr->asset_count; i++)
	{
		const struct rt_handoff_asset_record *a = &assets[i];
		if (!rt_handoff_str_terminated(a->asset_id, sizeof(a->asset_id)) ||
			!rt_handoff_str_terminated(a->tag_path, sizeof(a->tag_path)) ||
			!rt_handoff_str_terminated(a->shader_prefix, sizeof(a->shader_prefix)) ||
			!rt_handoff_str_terminated(a->shader_prefix_alt, sizeof(a->shader_prefix_alt)) ||
			!rt_handoff_str_terminated(a->env_toggle, sizeof(a->env_toggle)) ||
			!rt_handoff_str_terminated(a->revision, sizeof(a->revision)) ||
			a->tag_path[0] == '\0')
		{
			rt_handoff_log(1, "%s: v2 asset[%u] has unterminated or empty string", path, i);
			return 0;
		}
		if (a->variant > RT_HANDOFF_VARIANT_FIRST_PERSON)
		{
			rt_handoff_log(1, "%s: v2 asset[%u] has invalid variant %u", path, i, a->variant);
			return 0;
		}
		if (a->quality_policy > RT_HANDOFF_QUALITY_FIXED_COMPACT)
		{
			rt_handoff_log(1, "%s: v2 asset[%u] has invalid quality_policy %u", path, i, a->quality_policy);
			return 0;
		}
		if (a->atlas_coord_mode > RT_HANDOFF_ATLAS_COORD_PROVIDER_DEFINED)
		{
			rt_handoff_log(1, "%s: v2 asset[%u] has invalid atlas_coord_mode %u", path, i, a->atlas_coord_mode);
			return 0;
		}
		if ((uint64_t)a->material_first + (uint64_t)a->material_count > (uint64_t)hdr->material_count ||
			(uint64_t)a->emitter_first + (uint64_t)a->emitter_count > (uint64_t)hdr->emitter_count ||
			(uint64_t)a->attachment_first + (uint64_t)a->attachment_count > (uint64_t)hdr->attachment_count ||
			(uint64_t)a->uv_rect_first + (uint64_t)a->uv_rect_count > (uint64_t)hdr->uv_rect_count ||
			(uint64_t)a->atlas_chart_first + (uint64_t)a->atlas_chart_count > (uint64_t)hdr->atlas_chart_count ||
			(uint64_t)a->retail_part_first + (uint64_t)a->retail_part_count > (uint64_t)hdr->retail_part_count ||
			(uint64_t)a->rigid_batch_first + (uint64_t)a->rigid_batch_count > (uint64_t)hdr->rigid_batch_count ||
			(uint64_t)a->optic_first + (uint64_t)a->optic_count > (uint64_t)hdr->optic_count)
		{
			rt_handoff_log(1, "%s: v2 asset[%u] slice out of range", path, i);
			return 0;
		}
	}

	charts = (const struct rt_handoff_atlas_chart_record *)(blob + hdr->atlas_chart_offset);
	for (i = 0u; i < hdr->atlas_chart_count; i++)
	{
		if (!rt_handoff_str_terminated(charts[i].zone_name, sizeof(charts[i].zone_name)) ||
			!rt_handoff_str_terminated(charts[i].bone_name, sizeof(charts[i].bone_name)))
		{
			rt_handoff_log(1, "%s: v2 atlas_chart[%u] has unterminated string", path, i);
			return 0;
		}
	}

	rparts = (const struct rt_handoff_retail_part_record *)(blob + hdr->retail_part_offset);
	for (i = 0u; i < hdr->retail_part_count; i++)
	{
		if (!rt_handoff_str_terminated(rparts[i].shader_tag, sizeof(rparts[i].shader_tag)))
		{
			rt_handoff_log(1, "%s: v2 retail_part[%u] has unterminated string", path, i);
			return 0;
		}
	}

	batches = (const struct rt_handoff_rigid_batch_record *)(blob + hdr->rigid_batch_offset);
	for (i = 0u; i < hdr->rigid_batch_count; i++)
	{
		if (!rt_handoff_str_terminated(batches[i].node_name, sizeof(batches[i].node_name)))
		{
			rt_handoff_log(1, "%s: v2 rigid_batch[%u] has unterminated string", path, i);
			return 0;
		}
	}

	optics = (const struct rt_handoff_optic_record *)(blob + hdr->optic_offset);
	for (i = 0u; i < hdr->optic_count; i++)
	{
		if (!rt_handoff_str_terminated(optics[i].name, sizeof(optics[i].name)) ||
			!rt_handoff_str_terminated(optics[i].mount_node, sizeof(optics[i].mount_node)))
		{
			rt_handoff_log(1, "%s: v2 optic[%u] has unterminated string", path, i);
			return 0;
		}
	}
	return 1;
}

/* ---------- Public Lifecycle & Loading API ---------- */

void rt_handoff_init(void)
{
	const char *env_dir;

	if (g_handoff.initialized)
		return;
	g_handoff.initialized = 1;
	rt_handoff_register_builtins();

	env_dir = getenv("HALO_HANDOFF_DIR");
	if (env_dir && env_dir[0] != '\0')
	{
		int loaded = rt_handoff_load_dir(env_dir);
		if (loaded >= 0)
			rt_handoff_log(0, "loaded %d override manifest(s) from HALO_HANDOFF_DIR=%s (%u active assets)",
				loaded, env_dir, g_handoff.active_count);
	}
}

void rt_handoff_shutdown(void)
{
	uint32_t i;

	for (i = 0u; i < g_handoff.source_count; i++)
	{
		free(g_handoff.sources[i].owned_upcast_assets);
		free(g_handoff.sources[i].owned_blob);
	}
	free(g_handoff.sources);
	free(g_handoff.active);
	memset(&g_handoff, 0, sizeof(g_handoff));
}

void rt_handoff_reload(void)
{
	rt_handoff_shutdown();
	rt_handoff_init();
}

void rt_handoff_reset_empty(void)
{
	rt_handoff_shutdown();
	g_handoff.initialized = 1;
}

static int rt_handoff_ingest_owned_blob(uint8_t *blob, size_t size, const char *label)
{
	struct rt_handoff_file_header_v1 hdr1;
	struct rt_handoff_source src;
	uint32_t sidx = 0u, i;

	if (!blob || size < sizeof(hdr1))
	{
		rt_handoff_log(1, "%s: truncated file (%zu bytes)", label, size);
		free(blob);
		return -1;
	}
	memcpy(&hdr1, blob, sizeof(hdr1));
	if (hdr1.magic[0] != RT_HANDOFF_MAGIC_0 ||
		hdr1.magic[1] != RT_HANDOFF_MAGIC_1 ||
		hdr1.magic[2] != RT_HANDOFF_MAGIC_2 ||
		hdr1.magic[3] != RT_HANDOFF_MAGIC_3)
	{
		rt_handoff_log(1, "%s: invalid magic (expected H1HM)", label);
		free(blob);
		return -1;
	}

	memset(&src, 0, sizeof(src));
	src.owned_blob = blob;

	if (hdr1.version == RT_HANDOFF_FORMAT_VERSION_V1)
	{
		struct rt_handoff_asset_record *upcast = NULL;
		const struct rt_handoff_asset_record_v1 *v1_assets;

		if (!rt_handoff_validate_v1_blob(blob, size, &hdr1, label))
		{
			free(blob);
			return -1;
		}
		if (hdr1.asset_count > 0u)
		{
			upcast = (struct rt_handoff_asset_record *)calloc(
				(size_t)hdr1.asset_count, sizeof(*upcast));
			if (!upcast)
			{
				free(blob);
				return -1;
			}
			v1_assets = (const struct rt_handoff_asset_record_v1 *)(blob + hdr1.asset_offset);
			for (i = 0u; i < hdr1.asset_count; i++)
			{
				memcpy(&upcast[i], &v1_assets[i], sizeof(v1_assets[i]));
				upcast[i].variant = (upcast[i].flags & RT_HANDOFF_ASSET_CAMPAIGN_ONLY) != 0u
					? RT_HANDOFF_VARIANT_CAMPAIGN
					: RT_HANDOFF_VARIANT_ANY;
				upcast[i].quality_policy = RT_HANDOFF_QUALITY_DISTANCE_TIERED;
				upcast[i].selected_tier = RT_HANDOFF_TIER_NEAR;
				upcast[i].atlas_width = upcast[i].bake.atlas_width;
				upcast[i].atlas_height = upcast[i].bake.atlas_height;
			}
		}
		src.owned_upcast_assets = upcast;
		src.assets = upcast;
		src.asset_count = hdr1.asset_count;
		src.materials = (const struct rt_handoff_material_record *)(blob + hdr1.material_offset);
		src.material_count = hdr1.material_count;
		src.emitters = (const struct rt_handoff_emitter_record *)(blob + hdr1.emitter_offset);
		src.emitter_count = hdr1.emitter_count;
		src.attachments = (const struct rt_handoff_attachment_record *)(blob + hdr1.attachment_offset);
		src.attachment_count = hdr1.attachment_count;
		src.uv_rects = (const struct rt_handoff_uv_rect_record *)(blob + hdr1.uv_rect_offset);
		src.uv_rect_count = hdr1.uv_rect_count;
	}
	else if (hdr1.version == RT_HANDOFF_FORMAT_VERSION)
	{
		struct rt_handoff_file_header hdr2;

		if (size < sizeof(hdr2))
		{
			rt_handoff_log(1, "%s: truncated v2 header (%zu bytes)", label, size);
			free(blob);
			return -1;
		}
		memcpy(&hdr2, blob, sizeof(hdr2));
		if (!rt_handoff_validate_v2_blob(blob, size, &hdr2, label))
		{
			free(blob);
			return -1;
		}
		src.assets = (const struct rt_handoff_asset_record *)(blob + hdr2.asset_offset);
		src.asset_count = hdr2.asset_count;
		src.materials = (const struct rt_handoff_material_record *)(blob + hdr2.material_offset);
		src.material_count = hdr2.material_count;
		src.emitters = (const struct rt_handoff_emitter_record *)(blob + hdr2.emitter_offset);
		src.emitter_count = hdr2.emitter_count;
		src.attachments = (const struct rt_handoff_attachment_record *)(blob + hdr2.attachment_offset);
		src.attachment_count = hdr2.attachment_count;
		src.uv_rects = (const struct rt_handoff_uv_rect_record *)(blob + hdr2.uv_rect_offset);
		src.uv_rect_count = hdr2.uv_rect_count;
		src.atlas_charts = (const struct rt_handoff_atlas_chart_record *)(blob + hdr2.atlas_chart_offset);
		src.atlas_chart_count = hdr2.atlas_chart_count;
		src.retail_parts = (const struct rt_handoff_retail_part_record *)(blob + hdr2.retail_part_offset);
		src.retail_part_count = hdr2.retail_part_count;
		src.rigid_batches = (const struct rt_handoff_rigid_batch_record *)(blob + hdr2.rigid_batch_offset);
		src.rigid_batch_count = hdr2.rigid_batch_count;
		src.optics = (const struct rt_handoff_optic_record *)(blob + hdr2.optic_offset);
		src.optic_count = hdr2.optic_count;
	}
	else
	{
		rt_handoff_log(1, "%s: unsupported format version %u (supported: 1..%u)",
			label, hdr1.version, RT_HANDOFF_FORMAT_VERSION);
		free(blob);
		return -1;
	}

	if (!rt_handoff_push_source(&src, &sidx))
	{
		free(src.owned_upcast_assets);
		free(blob);
		return -1;
	}

	for (i = 0u; i < src.asset_count; i++)
	{
		int replaced = 0;
		const struct rt_handoff_asset_record *a = &src.assets[i];
		if (!rt_handoff_register_active(sidx, i, &replaced))
			return -1;
		rt_handoff_log(0, "%s %s (%s, variant=%u, recipe=%u/v%u) from %s [mats=%u charts=%u rparts=%u batches=%u optics=%u]",
			replaced ? "overrode" : "loaded",
			a->asset_id, a->tag_path, a->variant, a->recipe_kind, a->recipe_version, label,
			a->material_count, a->atlas_chart_count, a->retail_part_count,
			a->rigid_batch_count, a->optic_count);
	}
	return (int)src.asset_count;
}

int rt_handoff_load_memory(const void *data, size_t size, const char *label)
{
	uint8_t *blob;

	if (!data || size < sizeof(struct rt_handoff_file_header_v1) || size > (32u * 1024u * 1024u))
	{
		rt_handoff_log(1, "%s: invalid memory buffer size %zu", label ? label : "<memory>", size);
		return -1;
	}
	if (!g_handoff.initialized)
	{
		g_handoff.initialized = 1;
		rt_handoff_register_builtins();
	}
	blob = (uint8_t *)malloc(size);
	if (!blob)
		return -1;
	memcpy(blob, data, size);
	return rt_handoff_ingest_owned_blob(blob, size, label ? label : "<memory>");
}

int rt_handoff_load_file(const char *path)
{
	FILE *fp;
	long fsize;
	uint8_t *blob;

	if (!path || !path[0])
		return -1;
	if (!g_handoff.initialized)
	{
		g_handoff.initialized = 1;
		rt_handoff_register_builtins();
	}

	fp = fopen(path, "rb");
	if (!fp)
	{
		rt_handoff_log(1, "failed to open %s", path);
		return -1;
	}
	if (fseek(fp, 0, SEEK_END) != 0)
	{
		fclose(fp);
		return -1;
	}
	fsize = ftell(fp);
	if (fsize < (long)sizeof(struct rt_handoff_file_header_v1) || fsize > (32L * 1024L * 1024L))
	{
		fclose(fp);
		rt_handoff_log(1, "%s: invalid file size %ld", path, fsize);
		return -1;
	}
	if (fseek(fp, 0, SEEK_SET) != 0)
	{
		fclose(fp);
		return -1;
	}
	blob = (uint8_t *)malloc((size_t)fsize);
	if (!blob)
	{
		fclose(fp);
		return -1;
	}
	if (fread(blob, 1u, (size_t)fsize, fp) != (size_t)fsize)
	{
		free(blob);
		fclose(fp);
		rt_handoff_log(1, "%s: short read", path);
		return -1;
	}
	fclose(fp);
	return rt_handoff_ingest_owned_blob(blob, (size_t)fsize, path);
}

int rt_handoff_load_dir(const char *dir_path)
{
	char **names = NULL;
	size_t count = 0u, cap = 0u, i;
	int loaded_files = 0;

	if (!dir_path || !dir_path[0])
		return -1;

#ifdef _WIN32
	{
		char pattern[1024];
		WIN32_FIND_DATAA found;
		HANDLE search;

		snprintf(pattern, sizeof(pattern), "%s\\*.h1h", dir_path);
		search = FindFirstFileA(pattern, &found);
		if (search == INVALID_HANDLE_VALUE)
			return 0;
		do
		{
			if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
				rt_handoff_ends_with_h1h(found.cFileName))
			{
				if (count >= cap)
				{
					size_t ncap = cap ? cap * 2u : 16u;
					char **grown = (char **)realloc(names, ncap * sizeof(*grown));
					if (!grown) break;
					names = grown;
					cap = ncap;
				}
				names[count] = rt_handoff_strdup(found.cFileName);
				if (names[count]) count++;
			}
		} while (FindNextFileA(search, &found));
		FindClose(search);
	}
#else
	{
		DIR *dir = opendir(dir_path);
		struct dirent *ent;

		if (!dir)
		{
			rt_handoff_log(1, "failed to open HALO_HANDOFF_DIR '%s'", dir_path);
			return -1;
		}
		while ((ent = readdir(dir)) != NULL)
		{
			if (!rt_handoff_ends_with_h1h(ent->d_name))
				continue;
			if (count >= cap)
			{
				size_t ncap = cap ? cap * 2u : 16u;
				char **grown = (char **)realloc(names, ncap * sizeof(*grown));
				if (!grown)
					break;
				names = grown;
				cap = ncap;
			}
			names[count] = rt_handoff_strdup(ent->d_name);
			if (names[count])
				count++;
		}
		closedir(dir);
	}
#endif

	if (count > 1u)
		qsort(names, count, sizeof(names[0]), rt_handoff_cmp_cstr);

	for (i = 0u; i < count; i++)
	{
		char full[1024];
		snprintf(full, sizeof(full), "%s/%s", dir_path, names[i]);
		if (rt_handoff_load_file(full) >= 0)
			loaded_files++;
		free(names[i]);
	}
	free(names);
	return loaded_files;
}

/* ---------- Public Query API ---------- */

uint32_t rt_handoff_asset_count(void)
{
	rt_handoff_init();
	return g_handoff.active_count;
}

const struct rt_handoff_asset_record *rt_handoff_asset_at(uint32_t index)
{
	const struct rt_handoff_active_entry *ae;

	rt_handoff_init();
	if (index >= g_handoff.active_count)
		return NULL;
	ae = &g_handoff.active[index];
	return &g_handoff.sources[ae->source_idx].assets[ae->local_idx];
}

const struct rt_handoff_asset_record *rt_handoff_find_by_tag_variant(
	const char *tag_path,
	uint32_t variant)
{
	const struct rt_handoff_asset_record *any_match = NULL;
	uint32_t i;

	if (!tag_path || !tag_path[0])
		return NULL;
	rt_handoff_init();
	for (i = 0u; i < g_handoff.active_count; i++)
	{
		const struct rt_handoff_active_entry *ae = &g_handoff.active[i];
		const struct rt_handoff_asset_record *a =
			&g_handoff.sources[ae->source_idx].assets[ae->local_idx];
		if (!rt_handoff_str_eq_ci(a->tag_path, tag_path))
			continue;
		if (a->variant == variant)
			return a;
		if (variant != RT_HANDOFF_VARIANT_ANY && a->variant == RT_HANDOFF_VARIANT_ANY && !any_match)
			any_match = a;
	}
	return any_match;
}

const struct rt_handoff_asset_record *rt_handoff_find_by_tag(const char *tag_path)
{
	const struct rt_handoff_asset_record *campaign_match = NULL;
	const struct rt_handoff_asset_record *first_match = NULL;
	uint32_t i;

	if (!tag_path || !tag_path[0])
		return NULL;
	rt_handoff_init();
	for (i = 0u; i < g_handoff.active_count; i++)
	{
		const struct rt_handoff_active_entry *ae = &g_handoff.active[i];
		const struct rt_handoff_asset_record *a =
			&g_handoff.sources[ae->source_idx].assets[ae->local_idx];
		if (!rt_handoff_str_eq_ci(a->tag_path, tag_path))
			continue;
		if (a->variant == RT_HANDOFF_VARIANT_ANY)
			return a;
		if (a->variant == RT_HANDOFF_VARIANT_CAMPAIGN && !campaign_match)
			campaign_match = a;
		if (!first_match)
			first_match = a;
	}
	return campaign_match ? campaign_match : first_match;
}

const struct rt_handoff_asset_record *rt_handoff_find_by_id(const char *asset_id)
{
	uint32_t i;

	if (!asset_id || !asset_id[0])
		return NULL;
	rt_handoff_init();
	for (i = 0u; i < g_handoff.active_count; i++)
	{
		const struct rt_handoff_active_entry *ae = &g_handoff.active[i];
		const struct rt_handoff_asset_record *a =
			&g_handoff.sources[ae->source_idx].assets[ae->local_idx];
		if (rt_handoff_str_eq_ci(a->asset_id, asset_id))
			return a;
	}
	return NULL;
}

const struct rt_handoff_asset_record *rt_handoff_find_by_recipe_variant(
	uint32_t recipe_kind,
	uint32_t variant)
{
	const struct rt_handoff_asset_record *any_match = NULL;
	uint32_t i;

	if (recipe_kind == 0u)
		return NULL;
	rt_handoff_init();
	for (i = 0u; i < g_handoff.active_count; i++)
	{
		const struct rt_handoff_active_entry *ae = &g_handoff.active[i];
		const struct rt_handoff_asset_record *a =
			&g_handoff.sources[ae->source_idx].assets[ae->local_idx];
		if (a->recipe_kind != recipe_kind)
			continue;
		if (a->variant == variant)
			return a;
		if (variant != RT_HANDOFF_VARIANT_ANY && a->variant == RT_HANDOFF_VARIANT_ANY && !any_match)
			any_match = a;
	}
	return any_match;
}

const struct rt_handoff_asset_record *rt_handoff_find_by_recipe(uint32_t recipe_kind)
{
	const struct rt_handoff_asset_record *campaign_match = NULL;
	const struct rt_handoff_asset_record *first_match = NULL;
	uint32_t i;

	if (recipe_kind == 0u)
		return NULL;
	rt_handoff_init();
	for (i = 0u; i < g_handoff.active_count; i++)
	{
		const struct rt_handoff_active_entry *ae = &g_handoff.active[i];
		const struct rt_handoff_asset_record *a =
			&g_handoff.sources[ae->source_idx].assets[ae->local_idx];
		if (a->recipe_kind != recipe_kind)
			continue;
		if (a->variant == RT_HANDOFF_VARIANT_ANY)
			return a;
		if (a->variant == RT_HANDOFF_VARIANT_CAMPAIGN && !campaign_match)
			campaign_match = a;
		if (!first_match)
			first_match = a;
	}
	return campaign_match ? campaign_match : first_match;
}

const struct rt_handoff_material_record *rt_handoff_find_material_variant(
	const char *shader_tag,
	uint32_t variant)
{
	char folded[256];
	const struct rt_handoff_material_record *best = NULL;
	int best_exact_var = 0;
	int best_exact = 0;
	int best_score = -1;
	uint32_t best_src = 0u;
	uint32_t i;

	if (!shader_tag || !shader_tag[0])
		return NULL;
	rt_handoff_init();
	rt_handoff_fold(shader_tag, folded, sizeof(folded));

	for (i = 0u; i < g_handoff.active_count; i++)
	{
		const struct rt_handoff_active_entry *ae = &g_handoff.active[i];
		const struct rt_handoff_source *src = &g_handoff.sources[ae->source_idx];
		const struct rt_handoff_asset_record *a = &src->assets[ae->local_idx];
		int exact_var = 0;
		uint32_t m;

		if (variant == RT_HANDOFF_VARIANT_ANY)
		{
			if (a->variant == RT_HANDOFF_VARIANT_CAMPAIGN ||
				(a->flags & RT_HANDOFF_ASSET_CAMPAIGN_ONLY) != 0u)
				continue;
			exact_var = (a->variant == RT_HANDOFF_VARIANT_ANY);
		}
		else
		{
			if (a->variant == variant)
				exact_var = 1;
			else if (a->variant == RT_HANDOFF_VARIANT_ANY)
				exact_var = 0;
			else
				continue;
			if (variant != RT_HANDOFF_VARIANT_CAMPAIGN &&
				(a->flags & RT_HANDOFF_ASSET_CAMPAIGN_ONLY) != 0u)
				continue;
		}

		for (m = 0u; m < a->material_count; m++)
		{
			const struct rt_handoff_material_record *mr = &src->materials[a->material_first + m];
			const char *pat = mr->shader_tag;

			if ((mr->flags & RT_HANDOFF_MAT_ZONE_ONLY) != 0u || pat[0] == '\0')
				continue;
			if (variant != RT_HANDOFF_VARIANT_CAMPAIGN &&
				(mr->flags & RT_HANDOFF_MAT_CAMPAIGN_ONLY) != 0u)
				continue;

			if (!strchr(pat, '*'))
			{
				if (strcmp(pat, folded) == 0)
				{
					int better = (!best) ||
						(exact_var > best_exact_var) ||
						(exact_var == best_exact_var && (!best_exact || ae->source_idx >= best_src));
					if (better)
					{
						best = mr;
						best_exact_var = exact_var;
						best_exact = 1;
						best_src = ae->source_idx;
					}
				}
			}
			else if (!best_exact && rt_handoff_glob_match(pat, folded))
			{
				int score = 0;
				const char *p;
				int better;
				for (p = pat; *p; p++)
				{
					if (*p != '*')
						score++;
				}
				better = (!best) ||
					(exact_var > best_exact_var) ||
					(exact_var == best_exact_var &&
						(score > best_score || (score == best_score && ae->source_idx >= best_src)));
				if (better)
				{
					best = mr;
					best_exact_var = exact_var;
					best_score = score;
					best_src = ae->source_idx;
				}
			}
		}
	}
	return best;
}

const struct rt_handoff_material_record *rt_handoff_find_material(
	const char *shader_tag,
	int is_campaign)
{
	char folded[256];
	const struct rt_handoff_material_record *best = NULL;
	int best_exact = 0;
	int best_score = -1;
	uint32_t best_src = 0u;
	uint32_t i;

	if (!shader_tag || !shader_tag[0])
		return NULL;
	rt_handoff_init();
	rt_handoff_fold(shader_tag, folded, sizeof(folded));

	for (i = 0u; i < g_handoff.active_count; i++)
	{
		const struct rt_handoff_active_entry *ae = &g_handoff.active[i];
		const struct rt_handoff_source *src = &g_handoff.sources[ae->source_idx];
		const struct rt_handoff_asset_record *a = &src->assets[ae->local_idx];
		uint32_t m;

		if (is_campaign)
		{
			if (a->variant == RT_HANDOFF_VARIANT_MULTIPLAYER)
				continue;
		}
		else
		{
			if ((a->flags & RT_HANDOFF_ASSET_CAMPAIGN_ONLY) != 0u ||
				a->variant == RT_HANDOFF_VARIANT_CAMPAIGN)
				continue;
		}

		for (m = 0u; m < a->material_count; m++)
		{
			const struct rt_handoff_material_record *mr = &src->materials[a->material_first + m];
			const char *pat = mr->shader_tag;

			if ((mr->flags & RT_HANDOFF_MAT_ZONE_ONLY) != 0u || pat[0] == '\0')
				continue;
			if (!is_campaign && (mr->flags & RT_HANDOFF_MAT_CAMPAIGN_ONLY) != 0u)
				continue;

			if (!strchr(pat, '*'))
			{
				if (strcmp(pat, folded) == 0)
				{
					if (!best || !best_exact || ae->source_idx >= best_src)
					{
						best = mr;
						best_exact = 1;
						best_src = ae->source_idx;
					}
				}
			}
			else if (!best_exact && rt_handoff_glob_match(pat, folded))
			{
				int score = 0;
				const char *p;
				for (p = pat; *p; p++)
				{
					if (*p != '*')
						score++;
				}
				if (score > best_score || (score == best_score && ae->source_idx >= best_src))
				{
					best = mr;
					best_score = score;
					best_src = ae->source_idx;
				}
			}
		}
	}
	return best;
}

const struct rt_handoff_material_record *rt_handoff_find_material_zone_variant(
	const char *asset_tag_path,
	uint32_t variant,
	const char *zone_name)
{
	const struct rt_handoff_asset_record *asset;
	const struct rt_handoff_material_record *mats;
	uint32_t count = 0u, i;

	if (!asset_tag_path || !zone_name || !zone_name[0])
		return NULL;
	asset = rt_handoff_find_by_tag_variant(asset_tag_path, variant);
	if (!asset)
		return NULL;
	mats = rt_handoff_asset_materials(asset, &count);
	for (i = 0u; i < count; i++)
	{
		if (rt_handoff_str_eq_ci(mats[i].zone_name, zone_name))
			return &mats[i];
	}
	return NULL;
}

const struct rt_handoff_material_record *rt_handoff_find_material_zone(
	const char *asset_tag_path,
	const char *zone_name)
{
	const struct rt_handoff_asset_record *asset;
	const struct rt_handoff_material_record *mats;
	uint32_t count = 0u, i;

	if (!asset_tag_path || !zone_name || !zone_name[0])
		return NULL;
	asset = rt_handoff_find_by_tag(asset_tag_path);
	if (!asset)
		return NULL;
	mats = rt_handoff_asset_materials(asset, &count);
	for (i = 0u; i < count; i++)
	{
		if (rt_handoff_str_eq_ci(mats[i].zone_name, zone_name))
			return &mats[i];
	}
	return NULL;
}

/* ---------- Per-Asset Sub-Record Slice Accessors ---------- */

static const struct rt_handoff_source *rt_handoff_source_for_asset(
	const struct rt_handoff_asset_record *asset)
{
	uint32_t i;

	if (!asset)
		return NULL;
	for (i = 0u; i < g_handoff.source_count; i++)
	{
		const struct rt_handoff_source *src = &g_handoff.sources[i];
		if (src->asset_count > 0u &&
			asset >= src->assets &&
			asset < src->assets + src->asset_count)
			return src;
	}
	return NULL;
}

const struct rt_handoff_material_record *rt_handoff_asset_materials(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count)
{
	const struct rt_handoff_source *src = rt_handoff_source_for_asset(asset);

	if (out_count)
		*out_count = 0u;
	if (!src || asset->material_count == 0u)
		return NULL;
	if (out_count)
		*out_count = asset->material_count;
	return &src->materials[asset->material_first];
}

const struct rt_handoff_emitter_record *rt_handoff_asset_emitters(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count)
{
	const struct rt_handoff_source *src = rt_handoff_source_for_asset(asset);

	if (out_count)
		*out_count = 0u;
	if (!src || asset->emitter_count == 0u)
		return NULL;
	if (out_count)
		*out_count = asset->emitter_count;
	return &src->emitters[asset->emitter_first];
}

const struct rt_handoff_attachment_record *rt_handoff_asset_attachments(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count)
{
	const struct rt_handoff_source *src = rt_handoff_source_for_asset(asset);

	if (out_count)
		*out_count = 0u;
	if (!src || asset->attachment_count == 0u)
		return NULL;
	if (out_count)
		*out_count = asset->attachment_count;
	return &src->attachments[asset->attachment_first];
}

const struct rt_handoff_uv_rect_record *rt_handoff_asset_uv_rects(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count)
{
	const struct rt_handoff_source *src = rt_handoff_source_for_asset(asset);

	if (out_count)
		*out_count = 0u;
	if (!src || asset->uv_rect_count == 0u)
		return NULL;
	if (out_count)
		*out_count = asset->uv_rect_count;
	return &src->uv_rects[asset->uv_rect_first];
}

const struct rt_handoff_atlas_chart_record *rt_handoff_asset_atlas_charts(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count)
{
	const struct rt_handoff_source *src = rt_handoff_source_for_asset(asset);

	if (out_count)
		*out_count = 0u;
	if (!src || asset->atlas_chart_count == 0u)
		return NULL;
	if (out_count)
		*out_count = asset->atlas_chart_count;
	return &src->atlas_charts[asset->atlas_chart_first];
}

const struct rt_handoff_atlas_chart_record *rt_handoff_find_atlas_chart(
	const struct rt_handoff_asset_record *asset,
	uint32_t part_id,
	uint32_t chart_id)
{
	uint32_t count = 0u, i;
	const struct rt_handoff_atlas_chart_record *charts =
		rt_handoff_asset_atlas_charts(asset, &count);

	for (i = 0u; i < count; i++)
	{
		if (charts[i].part_id == part_id && charts[i].chart_id == chart_id)
			return &charts[i];
	}
	return NULL;
}

const struct rt_handoff_retail_part_record *rt_handoff_asset_retail_parts(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count)
{
	const struct rt_handoff_source *src = rt_handoff_source_for_asset(asset);

	if (out_count)
		*out_count = 0u;
	if (!src || asset->retail_part_count == 0u)
		return NULL;
	if (out_count)
		*out_count = asset->retail_part_count;
	return &src->retail_parts[asset->retail_part_first];
}

const struct rt_handoff_retail_part_record *rt_handoff_find_retail_part(
	const struct rt_handoff_asset_record *asset,
	uint32_t part_id)
{
	uint32_t count = 0u, i;
	const struct rt_handoff_retail_part_record *parts =
		rt_handoff_asset_retail_parts(asset, &count);

	for (i = 0u; i < count; i++)
	{
		if (parts[i].part_id == part_id)
			return &parts[i];
	}
	return NULL;
}

const struct rt_handoff_rigid_batch_record *rt_handoff_asset_rigid_batches(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count)
{
	const struct rt_handoff_source *src = rt_handoff_source_for_asset(asset);

	if (out_count)
		*out_count = 0u;
	if (!src || asset->rigid_batch_count == 0u)
		return NULL;
	if (out_count)
		*out_count = asset->rigid_batch_count;
	return &src->rigid_batches[asset->rigid_batch_first];
}

const struct rt_handoff_optic_record *rt_handoff_asset_optics(
	const struct rt_handoff_asset_record *asset,
	uint32_t *out_count)
{
	const struct rt_handoff_source *src = rt_handoff_source_for_asset(asset);

	if (out_count)
		*out_count = 0u;
	if (!src || asset->optic_count == 0u)
		return NULL;
	if (out_count)
		*out_count = asset->optic_count;
	return &src->optics[asset->optic_first];
}

/* ---------- Quality Policy, Provider & Atlas Helpers ---------- */

const struct rt_handoff_lod_tier *rt_handoff_select_lod_tier(
	const struct rt_handoff_asset_record *asset,
	uint32_t requested_distance_tier)
{
	if (!asset)
		return NULL;
	if (asset->quality_policy == RT_HANDOFF_QUALITY_FIXED_COMPACT)
		return &asset->compact_tier;
	if (asset->quality_policy == RT_HANDOFF_QUALITY_FIXED_NEAR)
		return &asset->lods[RT_HANDOFF_TIER_NEAR];
	if (requested_distance_tier >= RT_HANDOFF_LOD_TIERS)
		requested_distance_tier = RT_HANDOFF_LOD_TIERS - 1u;
	return &asset->lods[requested_distance_tier];
}

int rt_handoff_has_provider(uint32_t recipe_kind, uint32_t recipe_version)
{
	switch (recipe_kind)
	{
	case RT_HANDOFF_RECIPE_CHIEF_R15:
		return (recipe_version == 0u || recipe_version == 15u);
	case RT_HANDOFF_RECIPE_PISTOL_R42:
		return (recipe_version == 42u);
	case RT_HANDOFF_RECIPE_SNIPER_R9:
		return (recipe_version == 9u);
	case RT_HANDOFF_RECIPE_GHOST_R7:
		return (recipe_version == 0u || recipe_version == 7u);
	case RT_HANDOFF_RECIPE_MARINE_ARMORED:
	case RT_HANDOFF_RECIPE_MARINE_FIELD:
	case RT_HANDOFF_RECIPE_CREWMAN:
	case RT_HANDOFF_RECIPE_PILOT_R4:
	case RT_HANDOFF_RECIPE_JACKAL_R4:
	case RT_HANDOFF_RECIPE_WARTHOG_R8:
	case RT_HANDOFF_RECIPE_PELICAN_R6:
	case RT_HANDOFF_RECIPE_FP_SNIPER_LEGACY:
	case RT_HANDOFF_RECIPE_FP_PLASMA_RIFLE:
	case RT_HANDOFF_RECIPE_FP_PLASMA_PISTOL:
	case RT_HANDOFF_RECIPE_FP_NEEDLER:
	case RT_HANDOFF_RECIPE_FP_ASSAULT_RIFLE:
	case RT_HANDOFF_RECIPE_FP_PISTOL_LEGACY:
	case RT_HANDOFF_RECIPE_FP_SHOTGUN:
	case RT_HANDOFF_RECIPE_FP_ROCKET_LAUNCHER:
	case RT_HANDOFF_RECIPE_FP_CYBORG_HANDS:
	case RT_HANDOFF_RECIPE_GENERIC_PN:
	case RT_HANDOFF_RECIPE_GENERIC_BEVEL:
	case RT_HANDOFF_RECIPE_GENERIC_RELIEF:
		return 1;
	default:
		return 0;
	}
}

int rt_handoff_atlas_encode(
	const struct rt_handoff_asset_record *asset,
	const struct rt_handoff_atlas_chart_record *chart,
	float src_u,
	float src_v,
	float *out_bake_u,
	float *out_bake_v)
{
	float atlas_w, atlas_h, g, inner_w, inner_h, span_u, span_v, q_u, q_v;

	if (!asset || !chart || !out_bake_u || !out_bake_v)
		return 0;
	if (chart->coord_mode != RT_HANDOFF_ATLAS_COORD_MIN_MAX_P &&
		chart->coord_mode != RT_HANDOFF_ATLAS_COORD_SIGNED_UV512)
		return 0;
	if (asset->atlas_width == 0u || asset->atlas_height == 0u)
		return 0;

	atlas_w = (float)asset->atlas_width;
	atlas_h = (float)asset->atlas_height;
	g = (float)chart->gutter_px;
	inner_w = chart->scale[0] - 2.0f * g;
	inner_h = chart->scale[1] - 2.0f * g;
	if (inner_w <= 0.0f || inner_h <= 0.0f)
		return 0;

	span_u = chart->src_max[0] - chart->src_min[0];
	span_v = chart->src_max[1] - chart->src_min[1];
	if (span_u < 1e-6f) span_u = 1e-6f;
	if (span_v < 1e-6f) span_v = 1e-6f;

	q_u = (src_u - chart->src_min[0]) / span_u;
	q_v = (src_v - chart->src_min[1]) / span_v;
	*out_bake_u = (chart->origin[0] + g + q_u * inner_w) / atlas_w;
	*out_bake_v = (chart->origin[1] + g + q_v * inner_h) / atlas_h;
	return 1;
}

int rt_handoff_atlas_decode(
	const struct rt_handoff_asset_record *asset,
	const struct rt_handoff_atlas_chart_record *chart,
	float bake_u,
	float bake_v,
	float *out_src_u,
	float *out_src_v)
{
	float atlas_w, atlas_h, g, inner_w, inner_h, span_u, span_v, q_u, q_v;

	if (!asset || !chart || !out_src_u || !out_src_v)
		return 0;
	if (chart->coord_mode != RT_HANDOFF_ATLAS_COORD_MIN_MAX_P &&
		chart->coord_mode != RT_HANDOFF_ATLAS_COORD_SIGNED_UV512)
		return 0;
	if (asset->atlas_width == 0u || asset->atlas_height == 0u)
		return 0;

	atlas_w = (float)asset->atlas_width;
	atlas_h = (float)asset->atlas_height;
	g = (float)chart->gutter_px;
	inner_w = chart->scale[0] - 2.0f * g;
	inner_h = chart->scale[1] - 2.0f * g;
	if (inner_w <= 0.0f || inner_h <= 0.0f)
		return 0;

	span_u = chart->src_max[0] - chart->src_min[0];
	span_v = chart->src_max[1] - chart->src_min[1];
	if (span_u < 1e-6f) span_u = 1e-6f;
	if (span_v < 1e-6f) span_v = 1e-6f;

	q_u = (bake_u * atlas_w - chart->origin[0] - g) / inner_w;
	q_v = (bake_v * atlas_h - chart->origin[1] - g) / inner_h;
	*out_src_u = chart->src_min[0] + q_u * span_u;
	*out_src_v = chart->src_min[1] + q_v * span_v;
	return 1;
}

int rt_handoff_sniper_decode_zone_local(
	const struct rt_handoff_atlas_chart_record *chart,
	float uv512_u,
	float uv512_v,
	float *out_local_u,
	float *out_local_v)
{
	if (!chart || !out_local_u || !out_local_v)
		return 0;
	if (chart->coord_mode != RT_HANDOFF_ATLAS_COORD_SIGNED_UV512)
		return 0;
	if (uv512_u < 0.0f)
	{
		float gx = (-uv512_u / 512.0f) * 4.0f;
		float gy = (1.0f + uv512_v / 512.0f) * 4.0f;
		float fx = gx - floorf(gx);
		float fy = gy - floorf(gy);
		*out_local_u = (fx - 0.02f) / 0.96f;
		*out_local_v = (fy - 0.02f) / 0.96f;
		return 1;
	}
	*out_local_u = uv512_u / 512.0f;
	*out_local_v = uv512_v / 512.0f;
	return 1;
}

int rt_handoff_verify_retail_part(
	const struct rt_handoff_retail_part_record *part,
	uint32_t actual_verts,
	uint32_t actual_tris,
	const uint8_t actual_uv_sha256[32],
	uint32_t actual_protected_count,
	const uint32_t *actual_protected_faces,
	char *out_reason,
	size_t reason_cap)
{
	if (out_reason && reason_cap > 0u)
		out_reason[0] = '\0';
	if (!part)
	{
		if (out_reason && reason_cap > 0u)
			snprintf(out_reason, reason_cap, "null retail part descriptor");
		return RT_HANDOFF_VERIFY_INVALID_ARG;
	}
	if (part->vertex_count != 0u && actual_verts != part->vertex_count)
	{
		if (out_reason && reason_cap > 0u)
			snprintf(out_reason, reason_cap, "part %u vertex count mismatch (expected %u, got %u)",
				part->part_id, part->vertex_count, actual_verts);
		return RT_HANDOFF_VERIFY_VERTEX_COUNT_MISMATCH;
	}
	if (part->tri_count != 0u && actual_tris != part->tri_count)
	{
		if (out_reason && reason_cap > 0u)
			snprintf(out_reason, reason_cap, "part %u triangle count mismatch (expected %u, got %u)",
				part->part_id, part->tri_count, actual_tris);
		return RT_HANDOFF_VERIFY_TRI_COUNT_MISMATCH;
	}
	if ((part->flags & RT_HANDOFF_RPART_HAS_UV_SHA256) != 0u)
	{
		if (!actual_uv_sha256 || memcmp(part->uv_sha256, actual_uv_sha256, 32u) != 0)
		{
			if (out_reason && reason_cap > 0u)
				snprintf(out_reason, reason_cap, "part %u canonical UV SHA-256 mismatch", part->part_id);
			return RT_HANDOFF_VERIFY_UV_SHA256_MISMATCH;
		}
	}
	if (part->protected_face_count != 0u && actual_protected_count != part->protected_face_count)
	{
		if (out_reason && reason_cap > 0u)
			snprintf(out_reason, reason_cap, "part %u protected face count mismatch (expected %u, got %u)",
				part->part_id, part->protected_face_count, actual_protected_count);
		return RT_HANDOFF_VERIFY_PROTECTED_COUNT_MISMATCH;
	}
	if ((part->flags & RT_HANDOFF_RPART_HAS_PROTECTED_CRC) != 0u)
	{
		uint32_t actual_crc = rt_handoff_protected_faces_crc32(
			actual_protected_faces, actual_protected_count);
		if (!actual_protected_faces || actual_crc != part->protected_face_crc)
		{
			if (out_reason && reason_cap > 0u)
				snprintf(out_reason, reason_cap,
					"part %u protected face selection CRC mismatch (expected 0x%08x, got 0x%08x)",
					part->part_id, part->protected_face_crc, actual_crc);
			return RT_HANDOFF_VERIFY_PROTECTED_CRC_MISMATCH;
		}
	}
	return RT_HANDOFF_VERIFY_OK;
}
