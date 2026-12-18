/*
RT_HANDOFF_MANIFEST.C

C11 host runtime manifest loader for compiled Astra asset handoffs (.h1h, magic "H1HM").
Registers compiled built-in assets (rt_handoff_builtin.inc) on first query and scans
HALO_HANDOFF_DIR (if set in environment) for live .h1h hot-override manifests.
*/

#include "rt_handoff_manifest.h"
#include "rt_handoff_builtin.inc"

#include <ctype.h>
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

static int rt_handoff_cmp_cstr(const void *a, const void *b)
{
	const char *const *sa = (const char *const *)a;
	const char *const *sb = (const char *const *)b;
	return strcmp(*sa, *sb);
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

/* ---------- Runtime Registry State ---------- */

struct rt_handoff_source
{
	uint8_t *owned_blob; /* NULL for built-in static tables */
	const struct rt_handoff_asset_record      *assets;
	uint32_t                                   asset_count;
	const struct rt_handoff_material_record   *materials;
	uint32_t                                   material_count;
	const struct rt_handoff_emitter_record    *emitters;
	uint32_t                                   emitter_count;
	const struct rt_handoff_attachment_record *attachments;
	uint32_t                                   attachment_count;
	const struct rt_handoff_uv_rect_record    *uv_rects;
	uint32_t                                   uv_rect_count;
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

	/* Override any existing active entry with the same folded tag_path */
	for (i = 0u; i < g_handoff.active_count; i++)
	{
		const struct rt_handoff_active_entry *ae = &g_handoff.active[i];
		const struct rt_handoff_asset_record *existing =
			&g_handoff.sources[ae->source_idx].assets[ae->local_idx];
		if (rt_handoff_str_eq_ci(existing->tag_path, rec->tag_path))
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

static int rt_handoff_validate_blob(const uint8_t *blob, size_t size, const char *path)
{
	struct rt_handoff_file_header hdr;
	uint32_t crc;
	const struct rt_handoff_asset_record *assets;
	uint32_t i;

	if (!blob || size < sizeof(hdr))
	{
		rt_handoff_log(1, "%s: truncated file (%zu bytes)", path, size);
		return 0;
	}
	memcpy(&hdr, blob, sizeof(hdr));
	if (hdr.magic[0] != RT_HANDOFF_MAGIC_0 ||
		hdr.magic[1] != RT_HANDOFF_MAGIC_1 ||
		hdr.magic[2] != RT_HANDOFF_MAGIC_2 ||
		hdr.magic[3] != RT_HANDOFF_MAGIC_3)
	{
		rt_handoff_log(1, "%s: invalid magic (expected H1HM)", path);
		return 0;
	}
	if (hdr.version != RT_HANDOFF_FORMAT_VERSION)
	{
		rt_handoff_log(1, "%s: unsupported format version %u (expected %u)",
			path, hdr.version, RT_HANDOFF_FORMAT_VERSION);
		return 0;
	}
	if (hdr.header_bytes != (uint32_t)sizeof(hdr) || (size_t)hdr.total_bytes != size)
	{
		rt_handoff_log(1, "%s: header/total byte size mismatch (hdr=%u total=%u actual=%zu)",
			path, hdr.header_bytes, hdr.total_bytes, size);
		return 0;
	}
	crc = rt_handoff_crc32(blob + sizeof(hdr), size - sizeof(hdr));
	if (crc != hdr.content_crc32)
	{
		rt_handoff_log(1, "%s: CRC-32 mismatch (stored=0x%08x computed=0x%08x)",
			path, hdr.content_crc32, crc);
		return 0;
	}

	if (!rt_handoff_check_section(hdr.asset_offset, hdr.asset_count,
			sizeof(struct rt_handoff_asset_record), sizeof(hdr), size) ||
		!rt_handoff_check_section(hdr.material_offset, hdr.material_count,
			sizeof(struct rt_handoff_material_record), sizeof(hdr), size) ||
		!rt_handoff_check_section(hdr.emitter_offset, hdr.emitter_count,
			sizeof(struct rt_handoff_emitter_record), sizeof(hdr), size) ||
		!rt_handoff_check_section(hdr.attachment_offset, hdr.attachment_count,
			sizeof(struct rt_handoff_attachment_record), sizeof(hdr), size) ||
		!rt_handoff_check_section(hdr.uv_rect_offset, hdr.uv_rect_count,
			sizeof(struct rt_handoff_uv_rect_record), sizeof(hdr), size))
	{
		rt_handoff_log(1, "%s: corrupt section table bounds", path);
		return 0;
	}

	assets = (const struct rt_handoff_asset_record *)(blob + hdr.asset_offset);
	for (i = 0u; i < hdr.asset_count; i++)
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
			rt_handoff_log(1, "%s: asset[%u] has unterminated or empty string", path, i);
			return 0;
		}
		if ((uint64_t)a->material_first + (uint64_t)a->material_count > (uint64_t)hdr.material_count ||
			(uint64_t)a->emitter_first + (uint64_t)a->emitter_count > (uint64_t)hdr.emitter_count ||
			(uint64_t)a->attachment_first + (uint64_t)a->attachment_count > (uint64_t)hdr.attachment_count ||
			(uint64_t)a->uv_rect_first + (uint64_t)a->uv_rect_count > (uint64_t)hdr.uv_rect_count)
		{
			rt_handoff_log(1, "%s: asset[%u] slice out of range", path, i);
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
		free(g_handoff.sources[i].owned_blob);
	free(g_handoff.sources);
	free(g_handoff.active);
	memset(&g_handoff, 0, sizeof(g_handoff));
}

void rt_handoff_reload(void)
{
	rt_handoff_shutdown();
	rt_handoff_init();
}

int rt_handoff_load_file(const char *path)
{
	FILE *fp;
	long fsize;
	uint8_t *blob;
	struct rt_handoff_file_header hdr;
	struct rt_handoff_source src;
	uint32_t sidx = 0u, i;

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
	if (fsize < (long)sizeof(hdr) || fsize > (32L * 1024L * 1024L))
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

	if (!rt_handoff_validate_blob(blob, (size_t)fsize, path))
	{
		free(blob);
		return -1;
	}

	memcpy(&hdr, blob, sizeof(hdr));
	memset(&src, 0, sizeof(src));
	src.owned_blob = blob;
	src.assets = (const struct rt_handoff_asset_record *)(blob + hdr.asset_offset);
	src.asset_count = hdr.asset_count;
	src.materials = (const struct rt_handoff_material_record *)(blob + hdr.material_offset);
	src.material_count = hdr.material_count;
	src.emitters = (const struct rt_handoff_emitter_record *)(blob + hdr.emitter_offset);
	src.emitter_count = hdr.emitter_count;
	src.attachments = (const struct rt_handoff_attachment_record *)(blob + hdr.attachment_offset);
	src.attachment_count = hdr.attachment_count;
	src.uv_rects = (const struct rt_handoff_uv_rect_record *)(blob + hdr.uv_rect_offset);
	src.uv_rect_count = hdr.uv_rect_count;

	if (!rt_handoff_push_source(&src, &sidx))
	{
		free(blob);
		return -1;
	}

	for (i = 0u; i < src.asset_count; i++)
	{
		int replaced = 0;
		const struct rt_handoff_asset_record *a = &src.assets[i];
		if (!rt_handoff_register_active(sidx, i, &replaced))
			return -1;
		rt_handoff_log(0, "%s %s (%s) from %s [mats=%u emits=%u atts=%u uvs=%u]",
			replaced ? "overrode" : "loaded",
			a->asset_id, a->tag_path, path,
			a->material_count, a->emitter_count, a->attachment_count, a->uv_rect_count);
	}
	return (int)src.asset_count;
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
				names[count] = strdup(found.cFileName);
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
			names[count] = strdup(ent->d_name);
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

const struct rt_handoff_asset_record *rt_handoff_find_by_tag(const char *tag_path)
{
	uint32_t i;

	if (!tag_path || !tag_path[0])
		return NULL;
	rt_handoff_init();
	for (i = 0u; i < g_handoff.active_count; i++)
	{
		const struct rt_handoff_active_entry *ae = &g_handoff.active[i];
		const struct rt_handoff_asset_record *a =
			&g_handoff.sources[ae->source_idx].assets[ae->local_idx];
		if (rt_handoff_str_eq_ci(a->tag_path, tag_path))
			return a;
	}
	return NULL;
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

const struct rt_handoff_asset_record *rt_handoff_find_by_recipe(uint32_t recipe_kind)
{
	uint32_t i;

	if (recipe_kind == 0u)
		return NULL;
	rt_handoff_init();
	for (i = 0u; i < g_handoff.active_count; i++)
	{
		const struct rt_handoff_active_entry *ae = &g_handoff.active[i];
		const struct rt_handoff_asset_record *a =
			&g_handoff.sources[ae->source_idx].assets[ae->local_idx];
		if (a->recipe_kind == recipe_kind)
			return a;
	}
	return NULL;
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

		if (!is_campaign && (a->flags & RT_HANDOFF_ASSET_CAMPAIGN_ONLY) != 0u)
			continue;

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
