/*
RT_MESH_REPORT.C

F8 Active Refined Meshes diagnostics registry, unique-BLAS accounting, and
Markdown formatter for report.md (Part 3 Proposal D).
*/

#define _POSIX_C_SOURCE 200809L

#include "rt_mesh_report.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

/* ---------- tier strings ---------- */

const char *rt_mesh_report_tier_name(int32_t tier)
{
	switch (tier)
	{
	case RT_MESH_REPORT_TIER_NEAR:     return "Near";
	case RT_MESH_REPORT_TIER_MID:      return "Mid";
	case RT_MESH_REPORT_TIER_CROWD:    return "Crowd";
	case RT_MESH_REPORT_TIER_FAR:      return "Far";
	case RT_MESH_REPORT_TIER_SUPERLOW: return "SuperLow";
	default:                           return "-";
	}
}

/* ---------- snapshot lifecycle ---------- */

void rt_mesh_report_snapshot_init(struct rt_mesh_report_snapshot *snap)
{
	if (!snap)
		return;
	memset(snap, 0, sizeof(*snap));
}

void rt_mesh_report_snapshot_free(struct rt_mesh_report_snapshot *snap)
{
	if (!snap)
		return;
	free(snap->entries);
	memset(snap, 0, sizeof(*snap));
}

void rt_mesh_report_snapshot_clear(struct rt_mesh_report_snapshot *snap)
{
	if (!snap)
		return;
	snap->count = 0u;
}

static int rtmr_entry_key_matches(
	const struct rt_mesh_report_entry *a,
	const struct rt_mesh_report_entry *b)
{
	return strcmp(a->model, b->model) == 0
		&& strcmp(a->permutation, b->permutation) == 0
		&& a->node == b->node
		&& a->tier == b->tier
		&& strcmp(a->expected_provider, b->expected_provider) == 0;
}

int rt_mesh_report_snapshot_add(
	struct rt_mesh_report_snapshot *snap,
	const struct rt_mesh_report_entry *entry)
{
	if (!snap || !entry)
		return 0;
	if (snap->count == snap->capacity)
	{
		uint32_t new_cap = snap->capacity ? snap->capacity * 2u : 16u;
		struct rt_mesh_report_entry *grown = (struct rt_mesh_report_entry *)realloc(
			snap->entries, (size_t)new_cap * sizeof(*grown));
		if (!grown)
			return 0;
		snap->entries = grown;
		snap->capacity = new_cap;
	}
	snap->entries[snap->count++] = *entry;
	return 1;
}

int rt_mesh_report_snapshot_upsert(
	struct rt_mesh_report_snapshot *snap,
	const struct rt_mesh_report_entry *entry)
{
	uint32_t i;
	if (!snap || !entry)
		return 0;
	for (i = 0u; i < snap->count; i++)
	{
		if (rtmr_entry_key_matches(&snap->entries[i], entry))
		{
			snap->entries[i] = *entry;
			return 1;
		}
	}
	return rt_mesh_report_snapshot_add(snap, entry);
}

int rt_mesh_report_entry_is_active(const struct rt_mesh_report_entry *e)
{
	if (!e)
		return 0;
	/* Active scene table includes:
	 * - any geometry referenced by scene instances (instance_count > 0)
	 * - the cursor hit row (cursor_hit != 0)
	 * - any degraded or declined asset so failures stay visible even when
	 *   no refinement succeeded (output_tris == 0 / blas_bytes == 0 / instance_count == 0).
	 * Resident-but-unused tiers (instance_count == 0, not cursor hit, not degraded/declined)
	 * are separated into the dedicated Resident unused tiers section. */
	if (e->instance_count > 0u || e->cursor_hit != 0 || e->degraded != 0 || e->declined != 0)
		return 1;
	return 0;
}

/* ---------- unique BLAS ID set helper ---------- */

struct rtmr_id_set
{
	uint64_t *ids;
	uint32_t  count;
	uint32_t  capacity;
};

static int rtmr_id_set_contains(const struct rtmr_id_set *set, uint64_t id)
{
	uint32_t i;
	for (i = 0u; i < set->count; i++)
	{
		if (set->ids[i] == id)
			return 1;
	}
	return 0;
}

static int rtmr_id_set_insert(struct rtmr_id_set *set, uint64_t id)
{
	if (rtmr_id_set_contains(set, id))
		return 0;
	if (set->count == set->capacity)
	{
		uint32_t new_cap = set->capacity ? set->capacity * 2u : 16u;
		uint64_t *grown = (uint64_t *)realloc(set->ids, (size_t)new_cap * sizeof(*grown));
		if (!grown)
			return 0;
		set->ids = grown;
		set->capacity = new_cap;
	}
	set->ids[set->count++] = id;
	return 1;
}

static void rtmr_id_set_free(struct rtmr_id_set *set)
{
	free(set->ids);
	set->ids = NULL;
	set->count = 0u;
	set->capacity = 0u;
}

/* ---------- summary & deduplicated BLAS byte accounting ---------- */

void rt_mesh_report_summarize(
	const struct rt_mesh_report_snapshot *snap,
	struct rt_mesh_report_summary *out)
{
	struct rtmr_id_set active_blas = { NULL, 0u, 0u };
	struct rtmr_id_set unused_blas = { NULL, 0u, 0u };
	uint32_t i;

	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	out->cursor_hit_index = -1;
	if (!snap || snap->count == 0u || !snap->entries)
		return;

	/* Pass 1: active scene rows (including degraded/declined & cursor hit) */
	for (i = 0u; i < snap->count; i++)
	{
		const struct rt_mesh_report_entry *e = &snap->entries[i];
		if (e->cursor_hit && out->cursor_hit_index < 0)
			out->cursor_hit_index = (int32_t)i;
		if (e->degraded)
			out->degraded_count++;
		if (e->declined)
			out->declined_count++;

		if (!rt_mesh_report_entry_is_active(e))
			continue;

		out->active_entries++;
		out->active_instances += e->instance_count;
		if (e->blas_bytes > 0u)
		{
			if (e->blas_id != 0u)
			{
				if (rtmr_id_set_insert(&active_blas, e->blas_id))
				{
					out->active_unique_blas_count++;
					out->active_unique_blas_bytes += e->blas_bytes;
				}
			}
			else
			{
				out->active_unique_blas_count++;
				out->active_unique_blas_bytes += e->blas_bytes;
			}
		}
	}

	/* Pass 2: resident-but-unused tiers (separated from active totals) */
	for (i = 0u; i < snap->count; i++)
	{
		const struct rt_mesh_report_entry *e = &snap->entries[i];
		if (rt_mesh_report_entry_is_active(e))
			continue;
		if (!e->resident)
			continue;

		out->unused_entries++;
		if (e->blas_bytes > 0u)
		{
			if (e->blas_id != 0u)
			{
				if (!rtmr_id_set_contains(&active_blas, e->blas_id)
					&& rtmr_id_set_insert(&unused_blas, e->blas_id))
				{
					out->unused_unique_blas_count++;
					out->unused_unique_blas_bytes += e->blas_bytes;
				}
			}
			else
			{
				out->unused_unique_blas_count++;
				out->unused_unique_blas_bytes += e->blas_bytes;
			}
		}
	}

	out->total_unique_blas_count = out->active_unique_blas_count + out->unused_unique_blas_count;
	out->total_unique_blas_bytes = out->active_unique_blas_bytes + out->unused_unique_blas_bytes;

	rtmr_id_set_free(&active_blas);
	rtmr_id_set_free(&unused_blas);
}

/* ---------- Markdown formatter ---------- */

struct rtmr_writer
{
	char  *buf;
	size_t cap;
	size_t len;
};

static void rtmr_printf(struct rtmr_writer *w, const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	if (w->buf && w->len < w->cap)
		n = vsnprintf(w->buf + w->len, w->cap - w->len, fmt, ap);
	else
		n = vsnprintf(NULL, 0u, fmt, ap);
	va_end(ap);

	if (n > 0)
		w->len += (size_t)n;
}

static void rtmr_sanitize_cell(const char *src, char *dst, size_t dst_size, const char *fallback)
{
	size_t out = 0u;
	const char *p = (src && src[0]) ? src : fallback;

	if (!dst || dst_size == 0u)
		return;
	if (!p)
		p = "-";
	for (; *p && out + 1u < dst_size; p++)
	{
		unsigned char c = (unsigned char)*p;
		if (c == '|' || c == '`' || c == '\r' || c == '\n' || c == '\t')
			dst[out++] = ' ';
		else if (c >= 0x20u)
			dst[out++] = (char)c;
	}
	dst[out] = '\0';
}

static void rtmr_format_bytes_human(uint64_t bytes, char *out, size_t out_size)
{
	if (bytes >= 1024u * 1024u)
		snprintf(out, out_size, "%llu B (%.2f MiB)",
			(unsigned long long)bytes, (double)bytes / (1024.0 * 1024.0));
	else if (bytes >= 1024u)
		snprintf(out, out_size, "%llu B (%.1f KiB)",
			(unsigned long long)bytes, (double)bytes / 1024.0);
	else
		snprintf(out, out_size, "%llu B", (unsigned long long)bytes);
}

struct rtmr_row_ref
{
	const struct rt_mesh_report_entry *entry;
	uint32_t                           orig_index;
};

static int rtmr_cmp_row_ref(const void *pa, const void *pb)
{
	const struct rtmr_row_ref *a = (const struct rtmr_row_ref *)pa;
	const struct rtmr_row_ref *b = (const struct rtmr_row_ref *)pb;
	int c;

	c = strcmp(a->entry->model, b->entry->model);
	if (c != 0)
		return c;
	c = strcmp(a->entry->permutation, b->entry->permutation);
	if (c != 0)
		return c;
	if (a->entry->node != b->entry->node)
		return (a->entry->node < b->entry->node) ? -1 : 1;
	if (a->entry->tier != b->entry->tier)
		return (a->entry->tier < b->entry->tier) ? -1 : 1;
	c = strcmp(a->entry->expected_provider, b->entry->expected_provider);
	if (c != 0)
		return c;
	return (a->orig_index < b->orig_index) ? -1 : (a->orig_index > b->orig_index ? 1 : 0);
}

static void rtmr_write_table_header(struct rtmr_writer *w)
{
	rtmr_printf(w,
		"| Model | Perm | Node | Tier | Expected | Actual | Source | Rev | Tris (in->out) | Inst | BLAS bytes | Cache | Reason |\n"
		"| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |\n");
}

static void rtmr_write_row(
	struct rtmr_writer *w,
	const struct rt_mesh_report_entry *e,
	struct rtmr_id_set *seen_blas)
{
	char model[160];
	char model_cell[192];
	char perm[80];
	char node_cell[24];
	char expected[80];
	char actual[80];
	char source[48];
	char rev_cell[24];
	char blas_cell[48];
	char cache_cell[48];
	char reason_raw[160];
	char reason_cell[192];
	int shared = 0;

	rtmr_sanitize_cell(e->model, model, sizeof(model), "<unknown>");
	if (e->cursor_hit)
		snprintf(model_cell, sizeof(model_cell), "[cursor] %s", model);
	else
		snprintf(model_cell, sizeof(model_cell), "%s", model);

	rtmr_sanitize_cell(e->permutation, perm, sizeof(perm), "-");
	if (e->node < 0)
		snprintf(node_cell, sizeof(node_cell), "all");
	else
		snprintf(node_cell, sizeof(node_cell), "%d", (int)e->node);

	rtmr_sanitize_cell(e->expected_provider, expected, sizeof(expected), "-");
	rtmr_sanitize_cell(e->actual_provider, actual, sizeof(actual), "-");
	rtmr_sanitize_cell(e->source, source, sizeof(source), "-");

	if (e->revision > 0u)
		snprintf(rev_cell, sizeof(rev_cell), "v%u", e->revision);
	else
		snprintf(rev_cell, sizeof(rev_cell), "-");

	if (e->blas_bytes > 0u && e->blas_id != 0u)
	{
		if (rtmr_id_set_contains(seen_blas, e->blas_id))
			shared = 1;
		else
			rtmr_id_set_insert(seen_blas, e->blas_id);
	}
	if (shared)
		snprintf(blas_cell, sizeof(blas_cell), "%llu (shared)", (unsigned long long)e->blas_bytes);
	else
		snprintf(blas_cell, sizeof(blas_cell), "%llu", (unsigned long long)e->blas_bytes);

	rtmr_sanitize_cell(e->cache_status, cache_cell, sizeof(cache_cell), "-");

	if (e->declined)
	{
		if (e->degradation_reason[0])
			snprintf(reason_raw, sizeof(reason_raw), "declined: %s", e->degradation_reason);
		else
			snprintf(reason_raw, sizeof(reason_raw), "declined");
	}
	else if (e->degraded)
	{
		if (e->degradation_reason[0])
			snprintf(reason_raw, sizeof(reason_raw), "degraded: %s", e->degradation_reason);
		else
			snprintf(reason_raw, sizeof(reason_raw), "degraded");
	}
	else if (e->degradation_reason[0])
	{
		snprintf(reason_raw, sizeof(reason_raw), "%s", e->degradation_reason);
	}
	else
	{
		snprintf(reason_raw, sizeof(reason_raw), "-");
	}
	rtmr_sanitize_cell(reason_raw, reason_cell, sizeof(reason_cell), "-");

	rtmr_printf(w, "| %s | %s | %s | %s | %s | %s | %s | %s | %u->%u | %u | %s | %s | %s |\n",
		model_cell,
		perm,
		node_cell,
		rt_mesh_report_tier_name(e->tier),
		expected,
		actual,
		source,
		rev_cell,
		e->input_tris,
		e->output_tris,
		e->instance_count,
		blas_cell,
		cache_cell,
		reason_cell);
}

size_t rt_mesh_report_format_markdown(
	const struct rt_mesh_report_snapshot *snap,
	char *buf,
	size_t buf_size)
{
	struct rt_mesh_report_summary sum;
	struct rtmr_writer w = { buf, buf_size, 0u };
	struct rtmr_row_ref *active_rows = NULL;
	struct rtmr_row_ref *unused_rows = NULL;
	struct rtmr_id_set seen_blas = { NULL, 0u, 0u };
	uint32_t active_n = 0u, unused_n = 0u, i;
	char active_bytes_str[64];
	char unused_bytes_str[64];

	if (buf && buf_size > 0u)
		buf[0] = '\0';
	if (!snap || snap->count == 0u || !snap->entries)
		return 0u;

	rt_mesh_report_summarize(snap, &sum);
	if (sum.active_entries == 0u && sum.unused_entries == 0u)
		return 0u;

	if (sum.active_entries > 0u)
		active_rows = (struct rtmr_row_ref *)malloc((size_t)sum.active_entries * sizeof(*active_rows));
	if (sum.unused_entries > 0u)
		unused_rows = (struct rtmr_row_ref *)malloc((size_t)sum.unused_entries * sizeof(*unused_rows));

	for (i = 0u; i < snap->count; i++)
	{
		const struct rt_mesh_report_entry *e = &snap->entries[i];
		if (rt_mesh_report_entry_is_active(e))
		{
			if (active_rows && active_n < sum.active_entries)
			{
				active_rows[active_n].entry = e;
				active_rows[active_n].orig_index = i;
				active_n++;
			}
		}
		else if (e->resident)
		{
			if (unused_rows && unused_n < sum.unused_entries)
			{
				unused_rows[unused_n].entry = e;
				unused_rows[unused_n].orig_index = i;
				unused_n++;
			}
		}
	}

	if (active_rows && active_n > 1u)
		qsort(active_rows, active_n, sizeof(*active_rows), rtmr_cmp_row_ref);
	if (unused_rows && unused_n > 1u)
		qsort(unused_rows, unused_n, sizeof(*unused_rows), rtmr_cmp_row_ref);

	rtmr_format_bytes_human(sum.active_unique_blas_bytes, active_bytes_str, sizeof(active_bytes_str));
	rtmr_format_bytes_human(sum.unused_unique_blas_bytes, unused_bytes_str, sizeof(unused_bytes_str));

	rtmr_printf(&w, "## Active refined meshes\n\n");
	rtmr_printf(&w, "- Active scene: %u row%s, %u instance%s, %u unique BLAS (%s)\n",
		sum.active_entries, sum.active_entries == 1u ? "" : "s",
		sum.active_instances, sum.active_instances == 1u ? "" : "s",
		sum.active_unique_blas_count, active_bytes_str);
	rtmr_printf(&w, "- Resident unused tiers: %u row%s, %u unique unused BLAS (%s)\n",
		sum.unused_entries, sum.unused_entries == 1u ? "" : "s",
		sum.unused_unique_blas_count, unused_bytes_str);
	if (sum.degraded_count > 0u || sum.declined_count > 0u)
	{
		rtmr_printf(&w, "- Degraded / declined: %u degraded, %u declined\n",
			sum.degraded_count, sum.declined_count);
	}
	if (sum.cursor_hit_index >= 0 && (uint32_t)sum.cursor_hit_index < snap->count)
	{
		const struct rt_mesh_report_entry *ch = &snap->entries[sum.cursor_hit_index];
		char ch_model[160], ch_perm[80], ch_actual[80], ch_node[24];
		rtmr_sanitize_cell(ch->model, ch_model, sizeof(ch_model), "<unknown>");
		rtmr_sanitize_cell(ch->permutation, ch_perm, sizeof(ch_perm), "-");
		rtmr_sanitize_cell(ch->actual_provider, ch_actual, sizeof(ch_actual), "-");
		if (ch->node < 0)
			snprintf(ch_node, sizeof(ch_node), "all");
		else
			snprintf(ch_node, sizeof(ch_node), "%d", (int)ch->node);
		rtmr_printf(&w, "- Cursor hit: %s (perm=%s, node=%s, tier=%s, provider=%s, tris=%u->%u)\n",
			ch_model,
			ch_perm,
			ch_node,
			rt_mesh_report_tier_name(ch->tier),
			ch_actual,
			ch->input_tris,
			ch->output_tris);
	}

	if (active_n > 0u)
	{
		rtmr_printf(&w, "\n");
		rtmr_write_table_header(&w);
		for (i = 0u; i < active_n; i++)
			rtmr_write_row(&w, active_rows[i].entry, &seen_blas);
	}

	if (unused_n > 0u)
	{
		rtmr_printf(&w, "\n### Resident unused tiers\n\n");
		rtmr_write_table_header(&w);
		for (i = 0u; i < unused_n; i++)
			rtmr_write_row(&w, unused_rows[i].entry, &seen_blas);
	}

	rtmr_id_set_free(&seen_blas);
	free(active_rows);
	free(unused_rows);
	return w.len;
}

/* ---------- snapshot file publishing (atomic per-PID file for guest report.c) ---------- */

static int rtmr_mkdir_one(const char *path)
{
#ifdef _WIN32
	return (_mkdir(path) == 0 || errno == EEXIST) ? 1 : 0;
#else
	return (mkdir(path, 0755) == 0 || errno == EEXIST) ? 1 : 0;
#endif
}

static int rtmr_mkdir_parent(const char *file_path)
{
	char buf[1200];
	char *last_sep;
	char *p;
	size_t n;

	if (!file_path || !file_path[0])
		return 0;
	n = strlen(file_path);
	if (n >= sizeof(buf))
		return 0;
	memcpy(buf, file_path, n + 1u);

	last_sep = strrchr(buf, '/');
#ifdef _WIN32
	{
		char *bs = strrchr(buf, '\\');
		if (bs && (!last_sep || bs > last_sep))
			last_sep = bs;
	}
#endif
	if (!last_sep || last_sep == buf)
		return 1;
	*last_sep = '\0';

	for (p = buf + 1; *p; p++)
	{
		if (*p == '/' || *p == '\\')
		{
			char saved = *p;
			*p = '\0';
#ifdef _WIN32
			if (!(p - buf == 2 && buf[1] == ':'))
#endif
				rtmr_mkdir_one(buf);
			*p = saved;
		}
	}
	return rtmr_mkdir_one(buf);
}

int rt_mesh_report_default_snapshot_path(char *out, size_t out_size)
{
	const char *env_override = getenv("HALO_RT_MESH_REPORT_PATH");
	unsigned long pid;

	if (!out || out_size == 0u)
		return 0;
	out[0] = '\0';
	if (env_override && env_override[0])
		return snprintf(out, out_size, "%s", env_override) < (int)out_size;

#ifdef _WIN32
	{
		const char *local = getenv("LOCALAPPDATA");
		pid = (unsigned long)_getpid();
		if (!local || !local[0])
			return 0;
		return snprintf(out, out_size, "%s\\OpenH1\\rt_active_meshes_%lu.md", local, pid) < (int)out_size;
	}
#else
	{
		const char *xdg = getenv("XDG_CACHE_HOME");
		const char *home = getenv("HOME");
		pid = (unsigned long)getpid();
		if (xdg && xdg[0])
			return snprintf(out, out_size, "%s/openh1/rt_active_meshes_%lu.md", xdg, pid) < (int)out_size;
		if (home && home[0])
			return snprintf(out, out_size, "%s/.cache/openh1/rt_active_meshes_%lu.md", home, pid) < (int)out_size;
		return 0;
	}
#endif
}

int rt_mesh_report_write_snapshot_file(
	const struct rt_mesh_report_snapshot *snap,
	const char *path_override)
{
	char path[1200];
	char tmp_path[1264];
	size_t need;
	char *text;
	int ok = 0;

	if (path_override && path_override[0])
	{
		if (snprintf(path, sizeof(path), "%s", path_override) >= (int)sizeof(path))
			return 0;
	}
	else if (!rt_mesh_report_default_snapshot_path(path, sizeof(path)))
	{
		return 0;
	}

	need = rt_mesh_report_format_markdown(snap, NULL, 0u);
	if (need == 0u)
	{
		remove(path);
		return 1;
	}

	if (!rtmr_mkdir_parent(path))
		return 0;

	text = (char *)malloc(need + 1u);
	if (!text)
		return 0;
	rt_mesh_report_format_markdown(snap, text, need + 1u);

#ifdef _WIN32
	if (snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%lu", path, (unsigned long)_getpid()) < (int)sizeof(tmp_path))
	{
		FILE *fp = fopen(tmp_path, "wb");
		if (fp)
		{
			ok = (fwrite(text, 1u, need, fp) == need) && (fflush(fp) == 0);
			if (fclose(fp) != 0)
				ok = 0;
			if (ok && !MoveFileExA(tmp_path, path, MOVEFILE_REPLACE_EXISTING))
				ok = 0;
			if (!ok)
				remove(tmp_path);
		}
	}
#else
	if (snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%lu", path, (unsigned long)getpid()) < (int)sizeof(tmp_path))
	{
		int fd = open(tmp_path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
		if (fd >= 0)
		{
			size_t off = 0u;
			ok = 1;
			while (off < need)
			{
				ssize_t w = write(fd, text + off, need - off);
				if (w < 0)
				{
					if (errno == EINTR)
						continue;
					ok = 0;
					break;
				}
				if (w == 0)
				{
					ok = 0;
					break;
				}
				off += (size_t)w;
			}
			if (close(fd) != 0)
				ok = 0;
			if (ok && rename(tmp_path, path) != 0)
				ok = 0;
			if (!ok)
				unlink(tmp_path);
		}
	}
#endif

	free(text);
	return ok;
}

void rt_mesh_report_remove_snapshot_file(const char *path_override)
{
	char path[1200];
	if (path_override && path_override[0])
	{
		remove(path_override);
		return;
	}
	if (rt_mesh_report_default_snapshot_path(path, sizeof(path)))
		remove(path);
}

/* ---------- thread-safe process-wide registry ---------- */

#ifdef _WIN32
static SRWLOCK g_rtmr_lock = SRWLOCK_INIT;
#define RTMR_LOCK()   AcquireSRWLockExclusive(&g_rtmr_lock)
#define RTMR_UNLOCK() ReleaseSRWLockExclusive(&g_rtmr_lock)
#else
static pthread_mutex_t g_rtmr_lock = PTHREAD_MUTEX_INITIALIZER;
#define RTMR_LOCK()   pthread_mutex_lock(&g_rtmr_lock)
#define RTMR_UNLOCK() pthread_mutex_unlock(&g_rtmr_lock)
#endif

static struct rt_mesh_report_snapshot g_rtmr_registry = { NULL, 0u, 0u };

void rt_mesh_report_global_reset(void)
{
	RTMR_LOCK();
	rt_mesh_report_snapshot_free(&g_rtmr_registry);
	RTMR_UNLOCK();
	rt_mesh_report_remove_snapshot_file(NULL);
}

int rt_mesh_report_global_upsert(const struct rt_mesh_report_entry *entry)
{
	int ok;
	if (!entry)
		return 0;
	RTMR_LOCK();
	ok = rt_mesh_report_snapshot_upsert(&g_rtmr_registry, entry);
	RTMR_UNLOCK();
	return ok;
}

void rt_mesh_report_global_clear_cursor_hit(void)
{
	uint32_t i;
	RTMR_LOCK();
	for (i = 0u; i < g_rtmr_registry.count; i++)
		g_rtmr_registry.entries[i].cursor_hit = 0;
	RTMR_UNLOCK();
}

int rt_mesh_report_global_set_cursor_hit(
	const char *model,
	const char *permutation,
	int32_t node,
	int32_t tier)
{
	uint32_t i;
	int matched = 0;
	const char *perm = permutation ? permutation : "";

	if (!model)
		return 0;
	RTMR_LOCK();
	for (i = 0u; i < g_rtmr_registry.count; i++)
	{
		struct rt_mesh_report_entry *e = &g_rtmr_registry.entries[i];
		if (!matched
			&& strcmp(e->model, model) == 0
			&& strcmp(e->permutation, perm) == 0
			&& e->node == node
			&& e->tier == tier)
		{
			e->cursor_hit = 1;
			matched = 1;
		}
		else
		{
			e->cursor_hit = 0;
		}
	}
	RTMR_UNLOCK();
	return matched;
}

int rt_mesh_report_global_snapshot(struct rt_mesh_report_snapshot *out)
{
	uint32_t i;
	int ok = 1;

	if (!out)
		return 0;
	rt_mesh_report_snapshot_init(out);

	RTMR_LOCK();
	for (i = 0u; i < g_rtmr_registry.count; i++)
	{
		if (!rt_mesh_report_snapshot_add(out, &g_rtmr_registry.entries[i]))
		{
			ok = 0;
			break;
		}
	}
	RTMR_UNLOCK();

	if (!ok)
		rt_mesh_report_snapshot_free(out);
	return ok;
}

int rt_mesh_report_global_publish(const char *path_override)
{
	struct rt_mesh_report_snapshot snap;
	int ok;

	if (!rt_mesh_report_global_snapshot(&snap))
		return 0;
	ok = rt_mesh_report_write_snapshot_file(&snap, path_override);
	rt_mesh_report_snapshot_free(&snap);
	return ok;
}
