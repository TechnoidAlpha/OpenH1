/*
XGPU_VULKAN_LT2_EMITTERS.INC

Included by xgpu_vulkan_lt2_bake.c -- Live Wavefront PT Lighting & Emitter Pipeline:
  - Triangle, sun, still-light, sky-light, and alias-table builders (lt2_bake_triangle,
    lt2_bake_tag_animated_triangle, lt2_bake_sun, lt2_bake_still_lights, lt2_bake_sky_light,
    lt2_bake_list_suns, lt2_bake_alias)
  - BSP self-lit glow discovery, memory/disk glow cache, and decision pass (lt2_bake_glows*,
    lt2_bake_glow_fixture, lt2_bake_glows_decide)
  - Object/scenery glow discovery and disk cache (lt2_obj_glow_*, lt2_bake_object_glows*)
  - Volumetric spotlight clustering (lt2_bake_volume_spot*, xgpu_vulkan_lt2_bake_volume_spots)
  - Coplanar triangle/quad lamp merging (lt2_merge_*, lt2_bake_lamps_merge_range)
  - Conty-Kulla SAOH Light BVH builder and cluster PVS masks (lt2_bvh_*, lt2_bake_lamp_bvh_build,
    lt2_bake_grid_update)
  - Final lamp buffer assembly (lt2_bake_lamps_make)
*/

#define LT2_GLOWS_ENDIAN 0x01020304u
#define LT2_GLOWS_S_MAGIC "LT2GLWS2"
#define LT2_GLOWS_S_VERSION 2u
#define LT2_GLOWS_O_MAGIC "LT2GLWO1"
#define LT2_GLOWS_O_VERSION 1u
#define LT2_GLOWS_O_ENTRIES_MOST 4096u
#define LT2_GLOWS_O_TRIS_MOST 131072u

struct lt2_glows_s_header
{
	char magic[8];
	uint32_t version, endian;
	uint32_t glow_count, glow_senv, glow_still, flags;
	uint64_t key[2];
	uint64_t payload_hash[2];
	float glow_ratio;
	uint32_t reserved;
};
_Static_assert(sizeof(struct lt2_glows_s_header) == 72, "lt2_glows_s_header size");

struct lt2_glows_o_header
{
	char magic[8];
	uint32_t version, endian;
	uint32_t entry_count, total_tris;
	uint64_t bsp_key[2];
	uint64_t payload_hash[2];
};
_Static_assert(sizeof(struct lt2_glows_o_header) == 56, "lt2_glows_o_header size");

struct lt2_glows_o_entry_disk
{
	uint64_t app_key[2];
	uint32_t tri_count, kind;
};
_Static_assert(sizeof(struct lt2_glows_o_entry_disk) == 24, "lt2_glows_o_entry_disk size");

static float (*self_lit)[16];
static int self_lit_room;
/* the glows' list (xgpu_vulkan_rt_store_glows' records) and each one's
measure: its drawn emission (rgb, linear), area, and what it shows (rgb,
its lightmap's light in) */
static float glow_list[LT2_BAKE_GLOWS_MOST][16];
static float glow_drawn[LT2_BAKE_GLOWS_MOST][8];
/* the structure's additive triangles' jobs (xgpu_vulkan_rt_store_still_glows'),
from glow_list's bake.glow_senv on */
static uint32_t glow_jobs[LT2_BAKE_GLOWS_MOST][4];
/* (lt2_bake_glows_decide) each glow's light (its drawn radiance x
LT2_BAKE_GLOW_EMISSION x its glow_light x its emission_scale), whether it is lit (it
outshines its lamp's), and the file lamps a glow outshines */
static float glow_light[LT2_BAKE_GLOWS_MOST][3];
static unsigned char glow_lit[LT2_BAKE_GLOWS_MOST];
/* each lit glow's lamp it takes the place of, its light over the glow's (luminance; 0 none): the lightmap holds that
lamp's light, so the anchor's ratio counts the glow's light so scaled as the lightmap's (lt/lt2_bake_power.comp) */
static float glow_replaced[LT2_BAKE_GLOWS_MOST];
static float lamp_replaced[LT2_BAKE_GLOWS_MOST * 2];
/* (each of the level's light sources' triangles: emitter_room of them, the
set's count) */
static unsigned char *emitter_outshone;
static int emitter_room;
/* the still objects' glowing triangles (xgpu_vulkan_rt_store_object_glows'
records) and each one's drawn emission (rgb, linear; w 1 measured) */
/* (as many as are listed: object_glow_room) */
static float (*object_glow_list)[16];
static float (*object_glow_drawn)[4];
static int object_glow_room;
#define LT2_BAKE_OBJECT_GLOW_OBJECTS 4096
static uint32_t object_glow_handles[LT2_BAKE_OBJECT_GLOW_OBJECTS];
static float object_glow_boxes[LT2_BAKE_OBJECT_GLOW_OBJECTS][2][3];
static float object_glow_powers[LT2_BAKE_OBJECT_GLOW_OBJECTS];

/* a triangle lamp (its first corner, its edges wound so their cross is its
lit side, its radiance); FALSE no room or no light */
static int lt2_bake_triangle(const float c0[3], const float e1[3], const float e2[3], const float radiance[3])
{
	uint32_t at = LT2_BAKE_LAMPS_AT + bake.lamp_count * 16u, k;
	float cross[3], area, power;

	if (bake.lamp_count >= LT2_BAKE_LAMPS_MOST)
	{
		static int said;

		if (!said++)
			host_logf(HOST_LOG_WARN, "vulkan: lt2 bake: the lamps' room full (%d, LT2_BAKE_LAMPS_MOST: the near "
				"list's 16-bit index): the rest give no light", LT2_BAKE_LAMPS_MOST);
		return 0;
	}
	cross[0] = e1[1] * e2[2] - e1[2] * e2[1];
	cross[1] = e1[2] * e2[0] - e1[0] * e2[2];
	cross[2] = e1[0] * e2[1] - e1[1] * e2[0];
	area = 0.5f * sqrtf(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
	power = lt2_bake_luminance(radiance) * area * 3.14159265f;
	if (!(power > 1.0e-4f) || !isfinite(power))
		return 0;
	for (k = 0; k < 3; k++)
	{
		lt2_bake_put(at + k, c0[k]);
		lt2_bake_put(at + 4u + k, e1[k]);
		lt2_bake_put(at + 8u + k, e2[k]);
		lt2_bake_put(at + 12u + k, radiance[k]);
	}
	lamp_words[at + 3u] = LT2_BAKE_LAMP_TRIANGLE;
	lt2_bake_put(at + 7u, area);
	lt2_bake_put(at + 11u, 0.0f);
	lt2_bake_put(at + 15u, power);
	bake.lamp_count++;
	return 1;
}

static void lt2_bake_tag_animated_triangle(const float g[16])
{
	uint32_t t = 0u, extra;

	if (!bake.lamp_count)
		return;
	memcpy(&t, g + 3, sizeof(t));
	extra = xgpu_vulkan_rt_animated_emitter_kind(t, g + 4, g + 8);
	if (extra)
		lamp_words[LT2_BAKE_LAMPS_AT + (bake.lamp_count - 1u) * 16u + 3u] |= extra;
}

/* a sun (its unit direction toward it, its disk's angular diameter, its
power: the old light pass's sun rows), into the header's next */
static void lt2_bake_sun(const float forward[3], const float up[3], const float left[3], float diameter,
	const float power[3], float reach)
{
	uint32_t suns = lamp_words[1], at = 4u + suns * 16u, k;

	if (suns >= LT2_BAKE_SUNS || !(lt2_bake_luminance(power) > 0.0f))
		return;
	for (k = 0; k < 3; k++)
	{
		lt2_bake_put(at + k, forward[k]);
		lt2_bake_put(at + 4u + k, power[k]);
		lt2_bake_put(at + 8u + k, up[k]);
		lt2_bake_put(at + 12u + k, left[k]);
	}
	lt2_bake_put(at + 3u, cosf(0.5f * diameter));
	/* (its rays' reach, for the key: the kernels read lane D's row's) */
	lt2_bake_put(at + 7u, reach);
	lamp_words[1] = suns + 1u;
}

/* lane D's still lights (point, spot and panel lights the game classed
still and never seen to change): each a record naming its index in lane
D's list, which the bake's kernel reads and evaluates with lane D's own
functions (lt/lt2_lights.glsl: its units, falloff, cone, window and gel),
drawn by its colour's luminance over the sphere */
static void lt2_bake_still_lights(void)
{
	const struct xgpu_vulkan_lt2_light *lights = NULL;
	int count = xgpu_vulkan_lt2_lights_still(&lights), index;

	/* The CPU snapshot starts with the suns. The shader's lt2_still_row(0)
	is the first local light; it samples the suns separately. */
	while (count > 0 && lights->axis[3] == LT2_LIGHT_SUN)
	{
		lights++;
		count--;
	}
	for (index = 0; lights && index < count && bake.lamp_count < LT2_BAKE_LAMPS_MOST; index++)
	{
		uint32_t at = LT2_BAKE_LAMPS_AT + bake.lamp_count * 16u;
		float power = lt2_bake_luminance(lights[index].colour) * 4.0f * 3.14159265f;

		if (!(power > 0.0f) || !isfinite(power))
			continue;
		memset(&lamp_words[at], 0, sizeof(uint32_t) * 16u);
		lamp_words[at + 3u] = LT2_BAKE_LAMP_STILL;
		lamp_words[at + 4u] = (uint32_t)index;
		lt2_bake_put(at + 15u, power);
		bake.lamp_count++;
	}
}

/* a sky light of the tag's that the lightmap tool lit the level with as
sky, not as a sun: the dome (its outdoor ambient) and the wide fills, lit
live (lane D's lt2_sky_stand_in, which leaves them out of its suns and so
out of lane F's direct light: their light is the bake's gather alone) */
static int lt2_bake_sky_light(const struct xgpu_stream_lt_light *light)
{
	return (light->flags & XGPU_LT_LIGHT_REAL_SKY) &&
		((light->flags & XGPU_LT_LIGHT_SKY_DOME) || light->angular_diameter >= LT_SKY_FILL_NARROWEST);
}

/* the suns of the light list, as the old pass's sun rows take them
(xgpu_vulkan_lt.c's lt_table): its directional records the lightmap lit
directly, for the key alone (the kernels read lane D's suns); and the sky's
lights (lt2_bake_sky_light), which the kernels read as the sky's radiance
along a ray that leaves the scene (lt/lt2_sky_tag.glsl; lane G's probes'
too): each
its axis toward it and the cosine of its half angle (the dome's -2: the whole
sphere, the tool's uniform sky, below the horizon the ground in front of
it), its radiance (its power over its power scale, lt_lights_build.c's
lt_sky_light_scale: the dome's 1, a fill's sin^2 of its half angle, so its
disk's radiance is the tag's colour times power) and the chance a fill's
draw takes it (its share of the fills' light, power's luminance; the dome's
0: the cosine ray samples it as well as any draw would) */
static void lt2_bake_list_suns(void)
{
	const struct xgpu_stream_lt_light *list;
	int listed = 0, index;
	uint32_t skies = 0, k;
	float fills = 0.0f;

	list = xgpu_vulkan_lt_lights(xgpu_vulkan_lt_lights_window(), &listed, NULL);
	for (index = 0; list && index < listed; index++)
	{
		const struct xgpu_stream_lt_light *light = &list[index];

		if (light->kind != XGPU_LT_LIGHT_DIRECTIONAL || !(light->flags & XGPU_LT_LIGHT_LIGHTMAP_DIRECT))
			continue;
		if (lt2_bake_sky_light(light))
		{
			uint32_t at = LT2_BAKE_SKY_AT + skies * 8u;
			int dome = (light->flags & XGPU_LT_LIGHT_SKY_DOME) != 0;
			float scale = light->power_scale, along = 0.0f;

			if (skies >= LT2_BAKE_SKY_MOST || !(scale > 0.0f) || !(lt2_bake_luminance(light->power) > 0.0f) ||
				!isfinite(lt2_bake_luminance(light->power) / scale))
				continue;
			for (k = 0; k < 3; k++)
				along += light->forward[k] * light->forward[k];
			if (!dome && !(along > 0.0f))
				continue;
			along = dome ? 1.0f : 1.0f / sqrtf(along);
			for (k = 0; k < 3; k++)
			{
				lt2_bake_put(at + k, light->forward[k] * along);
				lt2_bake_put(at + 4u + k, light->power[k] / scale);
			}
			lt2_bake_put(at + 3u, dome ? -2.0f : cosf(0.5f * light->angular_diameter));
			lt2_bake_put(at + 7u, dome ? 0.0f : lt2_bake_luminance(light->power));
			if (!dome)
				fills += lt2_bake_luminance(light->power);
			skies++;
			continue;
		}
		lt2_bake_sun(light->forward, light->up, light->left, light->angular_diameter, light->power, light->range);
	}
	for (k = 0; k < skies; k++)
	{
		uint32_t at = LT2_BAKE_SKY_AT + k * 8u + 7u;

		lt2_bake_put(at, fills > 0.0f ? lt2_bake_get(at) / fills : 0.0f);
	}
	lamp_words[3] = skies;
}

/* the lamps' alias table (Walker; Vose's making), after the lamps */
static void lt2_bake_alias(void)
{
	uint32_t count = bake.lamp_count, alias_at = LT2_BAKE_LAMPS_AT + count * 16u, k, small_count = 0, large_count = 0;
	uint32_t *small, *large;
	float *scaled, total = 0.0f;

	lt2_bake_put(2u, 0.0f);
	if (!count)
		return;
	small = malloc(sizeof(uint32_t) * count);
	large = malloc(sizeof(uint32_t) * count);
	scaled = malloc(sizeof(float) * count);
	if (!small || !large || !scaled)
	{
		free(small);
		free(large);
		free(scaled);
		bake.lamp_count = 0;
		lamp_words[0] = 0;
		return;
	}
	for (k = 0; k < count; k++)
		total += lt2_bake_get(LT2_BAKE_LAMPS_AT + k * 16u + 15u);
	for (k = 0; k < count; k++)
	{
		scaled[k] = lt2_bake_get(LT2_BAKE_LAMPS_AT + k * 16u + 15u) / total * (float)count;
		if (scaled[k] < 1.0f)
			small[small_count++] = k;
		else
			large[large_count++] = k;
	}
	while (small_count && large_count)
	{
		uint32_t less = small[--small_count], more = large[--large_count];

		lt2_bake_put(alias_at + 2u * less, scaled[less]);
		lamp_words[alias_at + 2u * less + 1u] = more;
		scaled[more] = scaled[more] + scaled[less] - 1.0f;
		if (scaled[more] < 1.0f)
			small[small_count++] = more;
		else
			large[large_count++] = more;
	}
	while (large_count)
	{
		uint32_t k_left = large[--large_count];

		lt2_bake_put(alias_at + 2u * k_left, 1.0f);
		lamp_words[alias_at + 2u * k_left + 1u] = k_left;
	}
	while (small_count)
	{
		uint32_t k_left = small[--small_count];

		lt2_bake_put(alias_at + 2u * k_left, 1.0f);
		lamp_words[alias_at + 2u * k_left + 1u] = k_left;
	}
	free(small);
	free(large);
	free(scaled);
	lt2_bake_put(2u, total);
}

/* the glows (the Remaster's, #1785): Bungie's lightmap tool lit a glowing
surface by its radiosity power alone (power x colour / pi), whatever it
draws: a self-illuminated shader with none gave no light, and one drawn far
brighter than its power (b40's energy column: power 3, drawn as bright as
the strips of power 40) little. The rule here is what it draws: every
self-lit structure surface (a self-illuminated environment shader's, and
the structure's additive surfaces the traced mesh leaves out, world_rt.c's
structure glows) emits the higher of its lamp's light (the tool's: its
self-illuminated lamp's, or its file lamp's, lt_emitters.c's) and its drawn
radiance times LT2_BAKE_GLOW_EMISSION times its material's glow_light and emission_scale
(port/assets/rt/materials.toml: a glow that looks wrong set there, with its
reason); one lit so is a glow, apart from the anchor, its lamp left out
(lt2_bake_glows_decide). Once a lattice: the triangles listed
(xgpu_vulkan_rt_store_glows, _store_still_glows), what each draws measured
on the GPU (lt/lt2_glow_measure.comp, its material's evaluation;
lt/lt2_bake_glow_draw.comp, its glow's draw; linear) and read back a frame
or two later; then the lamps made again with them (lt2_bake_lamps_make).
The BSP's lamp ratio (each lamp shader's radiance over what it draws, their
median) is logged beside them, for reference only. */
static int lt2_bake_run(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, uint32_t first, uint32_t count,
	uint32_t flags, uint32_t extra, int written);

/* A successful dispatch owns its mapped job buffer through this submission,
even when another kind of job in the same measurement cannot dispatch. */
static int lt2_bake_glow_run(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, uint32_t count,
	struct xgpu_vulkan_buffer *buffer, uint64_t *serial)
{
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 2, buffer);
	if (!lt2_bake_run(frame, kernel, 0u, count, 0u, 0u, LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL + 2)))
		return 0;
	*serial = xgpu_vulkan_serial();
	return 1;
}

static int lt2_bake_glow_busy(uint64_t serial)
{
	return serial && serial > xgpu_vulkan_completed();
}

static void lt2_bake_glows_key(uint64_t key[2], uint32_t flags)
{
	static unsigned char senv_seen[XGPU_WORLD_RT_MATERIALS];
	static uint32_t senv_touched[XGPU_WORLD_RT_MATERIALS];
	uint32_t meta[5] = { LT2_GLOWS_S_VERSION, flags, (uint32_t)bake.glow_count, (uint32_t)bake.glow_senv,
		(uint32_t)bake.glow_still };
	uint32_t touched = 0;
	int index;

	lt2_bake_hash_start(key);
	lt2_bake_hash(key, meta, sizeof(meta));
	lt2_bake_hash(key, bake.geometry, sizeof(bake.geometry));
	for (index = 0; index < bake.glow_senv; index++)
	{
		uint32_t mat;

		memcpy(&mat, &glow_list[index][11], sizeof(mat));
		if (mat < XGPU_WORLD_RT_MATERIALS && !senv_seen[mat])
		{
			senv_seen[mat] = 1;
			senv_touched[touched++] = mat;
			xgpu_vulkan_rt_store_material_glow_hash(mat, key, xgpu_vulkan_rt_texture_slot_hash);
		}
	}
	for (index = 0; index < (int)touched; index++)
		senv_seen[senv_touched[index]] = 0;
	for (index = 0; index < bake.glow_still; index++)
	{
		uint32_t mat;

		memcpy(&mat, &glow_list[bake.glow_senv + index][11], sizeof(mat));
		xgpu_vulkan_rt_store_glow_draw_hash(glow_jobs[index][0], glow_jobs[index][1], glow_jobs[index][2],
			glow_jobs[index][3], mat, key, xgpu_vulkan_rt_texture_slot_hash);
	}
	lt2_bake_glow_code(key, 0);
}

/* Small in-memory per-BSP LRU cache of measured structure glows so revisiting a
BSP (e.g. crossing a BSP seam back and forth) restores bake.glows_measured = 1
synchronously on Frame 0 without disk I/O or a 1-frame GPU readback blackout. */
#define LT2_GLOWS_MEM_CACHE 8

struct lt2_glows_mem_entry
{
	int valid;
	uint64_t stamp;
	uint64_t key[2];
	uint32_t flags;
	int glow_count, glow_senv, glow_still;
	float glow_ratio;
	float (*drawn)[8];
	int capacity;
};

static struct lt2_glows_mem_entry glows_mem_cache[LT2_GLOWS_MEM_CACHE];
static uint64_t glows_mem_stamp;

static int lt2_bake_glows_mem_load(const uint64_t key[2], uint32_t flags)
{
	int i;

	if (bake.glow_count <= 0)
		return 0;
	for (i = 0; i < LT2_GLOWS_MEM_CACHE; i++)
	{
		struct lt2_glows_mem_entry *e = &glows_mem_cache[i];

		if (e->valid && e->flags == flags && e->key[0] == key[0] && e->key[1] == key[1] &&
			e->glow_count == bake.glow_count && e->glow_senv == bake.glow_senv &&
			e->glow_still == bake.glow_still && e->drawn)
		{
			memcpy(glow_drawn, e->drawn, (size_t)bake.glow_count * sizeof(glow_drawn[0]));
			bake.glow_ratio = e->glow_ratio;
			e->stamp = ++glows_mem_stamp;
			return 1;
		}
	}
	return 0;
}

static void lt2_bake_glows_mem_save(const uint64_t key[2], uint32_t flags)
{
	int i, slot = 0;
	uint64_t oldest = UINT64_MAX;
	struct lt2_glows_mem_entry *e;

	if (bake.glow_count <= 0)
		return;
	for (i = 0; i < LT2_GLOWS_MEM_CACHE; i++)
	{
		if (glows_mem_cache[i].valid && glows_mem_cache[i].flags == flags &&
			glows_mem_cache[i].key[0] == key[0] && glows_mem_cache[i].key[1] == key[1])
		{
			slot = i;
			break;
		}
		if (!glows_mem_cache[i].valid)
		{
			slot = i;
			oldest = 0;
		}
		else if (glows_mem_cache[i].stamp < oldest)
		{
			oldest = glows_mem_cache[i].stamp;
			slot = i;
		}
	}
	e = &glows_mem_cache[slot];
	if (e->capacity < bake.glow_count)
	{
		float (*grown)[8] = realloc(e->drawn, (size_t)bake.glow_count * sizeof(glow_drawn[0]));

		if (!grown)
			return;
		e->drawn = grown;
		e->capacity = bake.glow_count;
	}
	memcpy(e->drawn, glow_drawn, (size_t)bake.glow_count * sizeof(glow_drawn[0]));
	e->key[0] = key[0];
	e->key[1] = key[1];
	e->flags = flags;
	e->glow_count = bake.glow_count;
	e->glow_senv = bake.glow_senv;
	e->glow_still = bake.glow_still;
	e->glow_ratio = isfinite(bake.glow_ratio) && bake.glow_ratio >= 0.0f ? bake.glow_ratio : 0.0f;
	e->stamp = ++glows_mem_stamp;
	e->valid = 1;
}

static int lt2_bake_glows_cache_load(const uint64_t key[2], uint32_t flags)
{
	char folder[1024], path[1100];
	struct lt2_glows_s_header hdr;
	FILE *file;
	size_t bytes = (size_t)bake.glow_count * sizeof(glow_drawn[0]);
	float (*buf)[8];
	uint64_t check[2];
	int i, j, ok = 0;

	if (bake.glow_count <= 0 || !lt2_bake_folder(folder, sizeof(folder)))
		return 0;
	snprintf(path, sizeof(path), "%s/glows_s_%016llx%016llx.bin", folder,
		(unsigned long long)key[0], (unsigned long long)key[1]);
	file = fopen(path, "rb");
	if (!file)
		return 0;
	if (fread(&hdr, sizeof(hdr), 1, file) != 1 ||
		memcmp(hdr.magic, LT2_GLOWS_S_MAGIC, 8) || hdr.version != LT2_GLOWS_S_VERSION ||
		hdr.endian != LT2_GLOWS_ENDIAN || hdr.glow_count != (uint32_t)bake.glow_count ||
		hdr.glow_senv != (uint32_t)bake.glow_senv || hdr.glow_still != (uint32_t)bake.glow_still ||
		hdr.flags != flags || hdr.key[0] != key[0] || hdr.key[1] != key[1] ||
		!isfinite(hdr.glow_ratio) || hdr.glow_ratio < 0.0f)
	{
		fclose(file);
		return 0;
	}
	buf = malloc(bytes);
	if (buf && fread(buf, 1, bytes, file) == bytes && fgetc(file) == EOF)
	{
		lt2_bake_hash_start(check);
		lt2_bake_hash(check, buf, bytes);
		if (check[0] == hdr.payload_hash[0] && check[1] == hdr.payload_hash[1])
		{
			ok = 1;
			for (i = 0; ok && i < bake.glow_count; i++)
				for (j = 0; j < 8; j++)
					if (!isfinite(buf[i][j]))
					{
						ok = 0;
						break;
					}
		}
	}
	fclose(file);
	if (ok)
	{
		memcpy(glow_drawn, buf, bytes);
		bake.glow_ratio = hdr.glow_ratio;
	}
	free(buf);
	return ok;
}

static void lt2_bake_glows_cache_save(const uint64_t key[2], uint32_t flags)
{
	static uint32_t seq;
	char folder[1024], path[1100], tmp[1160];
	struct lt2_glows_s_header hdr;
	size_t bytes = (size_t)bake.glow_count * sizeof(glow_drawn[0]);
	FILE *file;
	int i, j, ok;

	if (bake.glow_count <= 0 || !lt2_bake_folder(folder, sizeof(folder)))
		return;
	for (i = 0; i < bake.glow_count; i++)
		for (j = 0; j < 8; j++)
			if (!isfinite(glow_drawn[i][j]))
				glow_drawn[i][j] = 0.0f;
	memset(&hdr, 0, sizeof(hdr));
	memcpy(hdr.magic, LT2_GLOWS_S_MAGIC, 8);
	hdr.version = LT2_GLOWS_S_VERSION;
	hdr.endian = LT2_GLOWS_ENDIAN;
	hdr.glow_count = (uint32_t)bake.glow_count;
	hdr.glow_senv = (uint32_t)bake.glow_senv;
	hdr.glow_still = (uint32_t)bake.glow_still;
	hdr.flags = flags;
	hdr.key[0] = key[0];
	hdr.key[1] = key[1];
	lt2_bake_hash_start(hdr.payload_hash);
	lt2_bake_hash(hdr.payload_hash, glow_drawn, bytes);
	hdr.glow_ratio = isfinite(bake.glow_ratio) && bake.glow_ratio >= 0.0f ? bake.glow_ratio : 0.0f;
	snprintf(path, sizeof(path), "%s/glows_s_%016llx%016llx.bin", folder,
		(unsigned long long)key[0], (unsigned long long)key[1]);
	snprintf(tmp, sizeof(tmp), "%s.tmp.%lu.%u", path, lt2_bake_pid(), ++seq);
	file = fopen(tmp, "wb");
	if (!file)
		return;
	ok = fwrite(&hdr, sizeof(hdr), 1, file) == 1 && fwrite(glow_drawn, 1, bytes, file) == bytes;
	if (!fclose(file) && ok)
		(void)lt2_bake_atomic_rename(tmp, path);
	else
		remove(tmp);
}

/* Synchronous pre-check called from xgpu_vulkan_lt2_bake_begin() BEFORE
lt2_bake_lamps_make(): populates glow_list for the new BSP and immediately
restores bake.glows_measured = 1 from the in-memory LRU or disk cache so
Frame 0 uploads the full glow lamp set with zero 1-frame blackout. On a cold
first-ever BSP visit, leaves glow_list populated for provisional Frame-0 lamps
while lt2_bake_glows() runs the GPU measurement on the same frame. */
static void lt2_bake_glows_try_preload(void)
{
	uint32_t cache_flags = bake.sources_only ? 1u : 0u;
	uint64_t cache_key[2];
	uint32_t last_mat = 0xFFFFFFFFu, last_at = 0xFFFFFFFFu, last_cnt = 0u;
	int index;

	if (!bake.made || bake.state == LT2_BAKE_NONE || bake.glows_measured ||
		bake.glows_made == bake.made || lt2_bake_glow_busy(bake.glow_serial))
		return;
	bake.glow_count = xgpu_vulkan_rt_store_glows(glow_list, LT2_BAKE_GLOWS_MOST);
	if (bake.glow_count > LT2_BAKE_GLOWS_MOST)
		bake.glow_count = LT2_BAKE_GLOWS_MOST;
	bake.glow_senv = bake.glow_count;
	bake.glow_still = xgpu_vulkan_rt_store_still_glows(glow_list + bake.glow_senv, glow_jobs,
		LT2_BAKE_GLOWS_MOST - bake.glow_senv);
	if (bake.glow_still > LT2_BAKE_GLOWS_MOST - bake.glow_senv)
		bake.glow_still = LT2_BAKE_GLOWS_MOST - bake.glow_senv;
	bake.glow_count += bake.glow_still;
	bake.glow_list_made = bake.made;
	if (!bake.glow_count)
		return;
	for (index = 0; index < bake.glow_senv; index++)
	{
		uint32_t mat;

		memcpy(&mat, &glow_list[index][11], sizeof(mat));
		if (mat == last_mat)
			continue;
		last_mat = mat;
		if (!xgpu_vulkan_rt_store_material_maps_found(mat))
			xgpu_vulkan_rt_textures_find_material(mat);
		if (!xgpu_vulkan_rt_store_material_maps_found(mat))
			return;
	}
	for (index = 0; index < bake.glow_still; index++)
	{
		if (glow_jobs[index][2] == last_at && glow_jobs[index][3] == last_cnt)
			continue;
		last_at = glow_jobs[index][2];
		last_cnt = glow_jobs[index][3];
		if (!xgpu_vulkan_rt_store_glow_maps_found(last_at, last_cnt))
			xgpu_vulkan_rt_textures_find_glows(last_at, last_cnt);
		if (!xgpu_vulkan_rt_store_glow_maps_found(last_at, last_cnt))
			return;
	}
	if (!bake.sources_only)
	{
		uint32_t pages = 0, loaded = 0;

		xgpu_vulkan_rt_store_lightmaps(&pages, &loaded);
		if (loaded < pages)
			return;
	}
	lt2_bake_glows_key(cache_key, cache_flags);
	if (lt2_bake_glows_mem_load(cache_key, cache_flags))
	{
		bake.glows_made = bake.made;
		bake.glows_measured = 1;
		bake.sources_how = "memory cache";
		bake.glow_serial = 0;
		bake.inputs = 0;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: loaded %u structure glow measurements from memory cache",
			(unsigned)bake.glow_count);
		return;
	}
	if (lt2_bake_glows_cache_load(cache_key, cache_flags))
	{
		lt2_bake_glows_mem_save(cache_key, cache_flags);
		bake.glows_made = bake.made;
		bake.glows_measured = 1;
		bake.sources_how = "disk cache";
		bake.glow_serial = 0;
		bake.inputs = 0;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: loaded %u structure glow measurements from disk cache",
			(unsigned)bake.glow_count);
	}
}

static void lt2_bake_glows(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t *words, *still_words;
	const uint32_t *read, *still_read;
	int index, dispatched;

	if (!bake.made || bake.state == LT2_BAKE_NONE)
		return;
	if (bake.glows_made != bake.made)
	{
		float wait_limit = lt2_bake_wait_limit(LT2_BAKE_DIFFER_SECONDS);
		uint32_t cache_flags = bake.sources_only ? 1u : 0u;
		uint64_t cache_key[2];

		if (lt2_bake_glow_busy(bake.glow_serial))
			return;
		bake.glows_made = bake.made;
		bake.glows_measured = 0;
		bake.glow_serial = 0;
		bake.glow_ratio = 0.0f;
		bake.glow_count = xgpu_vulkan_rt_store_glows(glow_list, LT2_BAKE_GLOWS_MOST);
		if (bake.glow_count > LT2_BAKE_GLOWS_MOST)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2 glows: %d self-illuminated triangles, room for %d "
				"(LT2_BAKE_GLOWS_MOST): the last %d in the structure's order give no light and no ratio",
				bake.glow_count, LT2_BAKE_GLOWS_MOST, bake.glow_count - LT2_BAKE_GLOWS_MOST);
			bake.glow_count = LT2_BAKE_GLOWS_MOST;
		}
		bake.glow_senv = bake.glow_count;
		/* (then the structure's additive surfaces) */
		bake.glow_still = xgpu_vulkan_rt_store_still_glows(glow_list + bake.glow_senv, glow_jobs,
			LT2_BAKE_GLOWS_MOST - bake.glow_senv);
		if (bake.glow_still > LT2_BAKE_GLOWS_MOST - bake.glow_senv)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2 glows: %d additive triangles, room for %d (LT2_BAKE_GLOWS_MOST): "
				"the rest give no light", bake.glow_still, LT2_BAKE_GLOWS_MOST - bake.glow_senv);
			bake.glow_still = LT2_BAKE_GLOWS_MOST - bake.glow_senv;
		}
		bake.glow_count += bake.glow_still;
		bake.glow_list_made = bake.made;
		/* (none yet: the hit table's materials may not be in it in the
		lattice's first frames, so looked for again, till the bake's set is
		taken as whole; in sources_only mode settle after 2 frames / 50 ms) */
		if (!bake.glow_count)
		{
			int done = (bake.sources_only && !bake.by_work) ?
				((bake.triangles > 0 && (bake.waited >= 0.05f || bake.waited_frames >= 2u)) ||
				 bake.waited >= LT2_BAKE_SOURCES_WAIT_SECONDS) :
				(bake.waited >= LT2_BAKE_DIFFER_SECONDS);

			if (!done)
				bake.glows_made = 0;
			else
			{
				bake.glows_measured = 1;
				bake.sources_how = "no glows";
				host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: the BSP has no self-illuminated or additive triangles");
			}
			return;
		}
		/* Resolve structure self-illuminated and additive glow maps on demand
		before computing the content-hashed disk cache key or dispatching. */
		{
			uint32_t last_mat = 0xFFFFFFFFu, last_at = 0xFFFFFFFFu, last_cnt = 0u;

			for (index = 0; index < bake.glow_senv; index++)
			{
				uint32_t mat;

				memcpy(&mat, &glow_list[index][11], sizeof(mat));
				if (mat == last_mat)
					continue;
				last_mat = mat;
				if (!xgpu_vulkan_rt_store_material_maps_found(mat))
					xgpu_vulkan_rt_textures_find_material(mat);
				if (!xgpu_vulkan_rt_store_material_maps_found(mat) && bake.waited < wait_limit)
				{
					bake.glows_made = 0;
					return;
				}
			}
			for (index = 0; index < bake.glow_still; index++)
			{
				if (glow_jobs[index][2] == last_at && glow_jobs[index][3] == last_cnt)
					continue;
				last_at = glow_jobs[index][2];
				last_cnt = glow_jobs[index][3];
				if (!xgpu_vulkan_rt_store_glow_maps_found(last_at, last_cnt))
					xgpu_vulkan_rt_textures_find_glows(last_at, last_cnt);
				if (!xgpu_vulkan_rt_store_glow_maps_found(last_at, last_cnt) && bake.waited < wait_limit)
				{
					bake.glows_made = 0;
					return;
				}
			}
		}
		/* (the lamps' shown radiance reads their lightmap: measured once its
		pages are loaded, or at most LT2_BAKE_DIFFER_SECONDS in; in pure PT
		sources_only mode the lightmap ratio is log-only and never used for
		lighting, so skip waiting for off-camera lightmap pages) */
		if (!bake.sources_only)
		{
			uint32_t pages = 0, loaded = 0;

			xgpu_vulkan_rt_store_lightmaps(&pages, &loaded);
			if (loaded < pages && bake.waited < LT2_BAKE_DIFFER_SECONDS)
			{
				bake.glows_made = 0;
				return;
			}
		}
		lt2_bake_glows_key(cache_key, cache_flags);
		if (lt2_bake_glows_mem_load(cache_key, cache_flags))
		{
			bake.glows_measured = 1;
			bake.sources_how = "memory cache";
			bake.inputs = 0;
			host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: loaded %u structure glow measurements from memory cache",
				(unsigned)bake.glow_count);
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 2, bake.list);
			return;
		}
		if (lt2_bake_glows_cache_load(cache_key, cache_flags))
		{
			lt2_bake_glows_mem_save(cache_key, cache_flags);
			bake.glows_measured = 1;
			bake.sources_how = "disk cache";
			bake.inputs = 0;
			host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: loaded %u structure glow measurements from disk cache",
				(unsigned)bake.glow_count);
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 2, bake.list);
			return;
		}
		bake.glow_cache_key[0] = cache_key[0];
		bake.glow_cache_key[1] = cache_key[1];
		bake.glow_cache_flags = cache_flags;
		if (!bake.glow_buffer)
			bake.glow_buffer = xgpu_vulkan_buffer_create((1u + LT2_BAKE_GLOWS_MOST * 9u) * (uint32_t)sizeof(uint32_t));
		if (!bake.glow_still_buffer)
			bake.glow_still_buffer = xgpu_vulkan_buffer_create((1u + LT2_BAKE_GLOWS_MOST * 8u) *
				(uint32_t)sizeof(uint32_t));
		words = bake.glow_buffer ? (uint32_t *)xgpu_vulkan_buffer_contents(bake.glow_buffer) : NULL;
		still_words = bake.glow_still_buffer ? (uint32_t *)xgpu_vulkan_buffer_contents(bake.glow_still_buffer) : NULL;
		if (!words || !still_words)
		{
			bake.glows_measured = 1;
			bake.sources_how = "fallback";
			return;
		}
		words[0] = (uint32_t)bake.glow_senv;
		for (index = 0; index < bake.glow_senv; index++)
			memcpy(&words[1 + index], &glow_list[index][3], sizeof(uint32_t));
		still_words[0] = (uint32_t)bake.glow_still;
		for (index = 0; index < bake.glow_still; index++)
			memcpy(&still_words[1 + index * 4], glow_jobs[index], sizeof(glow_jobs[index]));
		dispatched = 1;
		if (bake.glow_senv)
			dispatched = lt2_bake_glow_run(frame, "lt2_glow_measure.comp", (uint32_t)bake.glow_senv, bake.glow_buffer,
				&bake.glow_serial);
		if (dispatched && bake.glow_still)
			dispatched = lt2_bake_glow_run(frame, "lt2_bake_glow_draw.comp", (uint32_t)bake.glow_still,
				bake.glow_still_buffer, &bake.glow_serial);
		if (dispatched)
		{
			host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: %d self-illuminated and %d additive triangles measured",
				bake.glow_senv, bake.glow_still);
		}
		else
		{
			static int said;

			if (!said++)
				host_logf(HOST_LOG_WARN, "vulkan: lt2 glows: their measure not dispatched (%d triangles)",
					bake.glow_count);
			bake.glows_made = 0;
		}
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 2, bake.list);
		return;
	}
	if (bake.glows_measured || !bake.glow_serial || lt2_bake_glow_busy(bake.glow_serial))
		return;
	read = (const uint32_t *)xgpu_vulkan_buffer_contents(bake.glow_buffer);
	still_read = (const uint32_t *)xgpu_vulkan_buffer_contents(bake.glow_still_buffer);
	if (!read || !still_read)
		return;
	for (index = 0; index < bake.glow_senv; index++)
		memcpy(glow_drawn[index], &read[1 + bake.glow_senv + index * 8], sizeof(glow_drawn[index]));
	/* (an additive one's: its glow's emission, its area, the same as shown,
	and whether its glow ran) */
	for (index = 0; index < bake.glow_still; index++)
	{
		float *drawn = glow_drawn[bake.glow_senv + index];

		memcpy(drawn, &still_read[1 + bake.glow_still * 4 + index * 4], sizeof(float) * 3);
		drawn[3] = glow_list[bake.glow_senv + index][7];
		memcpy(drawn + 4, drawn, sizeof(float) * 3);
		memcpy(&drawn[7], &still_read[1 + bake.glow_still * 4 + index * 4 + 3], sizeof(float));
	}
	/* (each lamp shader's ratio: its radiance's luminance over its drawn
	luminance, area weighted over its triangles; the median of the
	shaders') */
	{
		static uint32_t shader_of[LT2_BAKE_GLOWS_MOST];
		static float tool_sum[LT2_BAKE_GLOWS_MOST], drawn_sum[LT2_BAKE_GLOWS_MOST], ratios[LT2_BAKE_GLOWS_MOST];
		int shaders = 0, k, m, glows = 0;
		float glow_area = 0.0f;

		for (index = 0; index < bake.glow_count; index++)
		{
			uint32_t material;
			/* (a lamp's drawn radiance what it shows, its lightmap texel's
			light in: most of a lamp's brightness on screen is the light
			the tool gave its own surface; a glow's, its emission) */
			float area = glow_drawn[index][3], drawn = lt2_bake_luminance(glow_drawn[index] + 4);

			if (!(glow_list[index][15] > 0.0f))
			{
				glows++;
				glow_area += area > 0.0f ? area : 0.0f;
				continue;
			}
			/* (a lamp whose lightmap could not be read shows less than it does:
			left out) */
			if (!(area > 0.0f) || !(drawn > 0.0f) || !(glow_drawn[index][7] >= 0.5f))
				continue;
			memcpy(&material, &glow_list[index][11], sizeof(material));
			for (k = 0; k < shaders && shader_of[k] != material; k++)
				;
			if (k == shaders)
			{
				shader_of[shaders] = material;
				tool_sum[shaders] = drawn_sum[shaders] = 0.0f;
				shaders++;
			}
			tool_sum[k] += lt2_bake_luminance(glow_list[index] + 12) * area;
			drawn_sum[k] += drawn * area;
		}
		for (k = 0; k < shaders; k++)
		{
			float r = tool_sum[k] / drawn_sum[k];

			for (m = k; m > 0 && ratios[m - 1] > r; m--)
				ratios[m] = ratios[m - 1];
			ratios[m] = r;
		}
		bake.glow_ratio = shaders ? (shaders % 2 ? ratios[shaders / 2] :
			0.5f * (ratios[shaders / 2 - 1] + ratios[shaders / 2])) : 0.0f;
		bake.glow_ratio = isfinite(bake.glow_ratio) && bake.glow_ratio > 0.0f ? bake.glow_ratio : 0.0f;
		for (k = 0; k < shaders; k++)
			host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: lamp %s: its radiance x area %.3g over its drawn x area %.3g, "
				"x%.3g", xgpu_vulkan_lt2_material_name(shader_of[k]), (double)tool_sum[k], (double)drawn_sum[k],
				(double)(tool_sum[k] / drawn_sum[k]));
		{
			/* (the glows' shaders: their drawn radiance (area-weighted) and area) */
			static uint32_t glow_shader[LT2_BAKE_GLOWS_MOST];
			static float glow_drawn_area[LT2_BAKE_GLOWS_MOST], glow_shader_area[LT2_BAKE_GLOWS_MOST];
			int glow_shaders = 0;

			for (index = 0; index < bake.glow_count; index++)
			{
				uint32_t material;
				float area = glow_drawn[index][3];

				if (glow_list[index][15] > 0.0f || !(area > 0.0f))
					continue;
				memcpy(&material, &glow_list[index][11], sizeof(material));
				for (k = 0; k < glow_shaders && glow_shader[k] != material; k++)
					;
				if (k == glow_shaders)
				{
					glow_shader[glow_shaders] = material;
					glow_drawn_area[glow_shaders] = glow_shader_area[glow_shaders] = 0.0f;
					glow_shaders++;
				}
				glow_drawn_area[k] += lt2_bake_luminance(glow_drawn[index]) * area;
				glow_shader_area[k] += area;
			}
			for (k = 0; k < glow_shaders; k++)
				host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: glow %s: drawn %.3g over %.1f wu^2",
					xgpu_vulkan_lt2_material_name(glow_shader[k]), (double)(glow_drawn_area[k] / glow_shader_area[k]),
					(double)glow_shader_area[k]);
		}
		if (shaders)
			host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: the BSP's lamp ratio x%.3g (the median of %d lamp shaders' "
				"radiance over their drawn radiance, x%.3g to x%.3g; for reference: every glow is lit at its drawn "
				"radiance x%.3g); %d triangles with no lamp's light (%.1f wu^2) (the Remaster's, %s: "
				"HALO_LT2_REMASTER)", (double)bake.glow_ratio, shaders, (double)ratios[0], (double)ratios[shaders - 1],
				(double)bake.glow_emission, glows, (double)glow_area, bake.remaster ? "on" : "off");
		else
			host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: no self-illuminated lamp in the BSP to take a ratio from; its %d "
				"triangles with no lamp's light lit at their drawn radiance x%.3g", glows,
				(double)bake.glow_emission);
	}
	bake.glows_measured = 1;
	bake.sources_how = "measured";
	/* Persist measured BSP structure glows in memory LRU and disk cache for instant repeat loads. */
	if (bake.glow_count > 0)
	{
		lt2_bake_glows_mem_save(bake.glow_cache_key, bake.glow_cache_flags);
		lt2_bake_glows_cache_save(bake.glow_cache_key, bake.glow_cache_flags);
	}
	/* (the lamps made again with them, at the next look) */
	bake.inputs = 0;
}

/* each glow's light and whether it is lit (lt2_bake_glows): its drawn
radiance x LT2_BAKE_GLOW_EMISSION x its material's glow_light x emission_scale, lit
where that is more than its lamp's light (luminance). By kind:
- a self-illuminated environment surface (panels, strips, screens): its
  own lamp's light (the tool's: power x colour / pi, 0 none);
- an additive surface with a file lamp (radiosity power: a light card,
  b40's energy column): that lamp's (lt_emitters.c's lifted copy of the
  same triangle, its middle within LT2_BAKE_GLOW_MATCH facing the same
  way), which is then outshone (left out of the lamps);
- an additive surface with none (no power: haze, smoke and "fake light"
  cards, energy shafts): none by rule; only where materials.toml sets its
  emission_scale (authored, with a reason).
With the Remaster's terms off, or the glows not yet measured, none */
struct lt2_bake_middle
{
	float x;
	int index;
};

static int lt2_bake_middle_order(const void *a, const void *b)
{
	const struct lt2_bake_middle *p = a, *q = b;

	return p->x < q->x ? -1 : p->x > q->x ? 1 : p->index - q->index;
}

static void lt2_bake_glows_decide(const struct xgpu_vulkan_lt_emitter *emitters, int count)
{
	static struct lt2_bake_middle *order;
	static float (*middle)[3], (*facing)[3];
	static uint64_t memo_key[2];
	static int memo_valid;
	int index, lit = 0, outshone_lamps = 0, outshone_files = 0, k;
	double power = 0.0, taken = 0.0;

	count = emitters && count > 0 ? count : 0;
	if (!bake.remaster || !bake.glows_measured)
	{
		memset(glow_lit, 0, sizeof(glow_lit));
		if (emitter_outshone)
			memset(emitter_outshone, 0, (size_t)emitter_room);
		memo_valid = 0;
		return;
	}
	{
		uint64_t key[2] = { 0xcbf29ce484222325ull, 0x84222325cbf29ce4ull };
		uint64_t sig[4] = { bake.glows_made, (uint64_t)bake.glow_count, (uint64_t)count,
			(uint64_t)(bake.remaster ? 1 : 0) | ((uint64_t)(bake.sources_only ? 1 : 0) << 1) };

		lt2_bake_hash(key, sig, sizeof(sig));
		lt2_bake_hash(key, &bake.glow_emission, sizeof(bake.glow_emission));
		if (count > 0)
			lt2_bake_hash(key, emitters, (size_t)count * sizeof(emitters[0]));
		if (memo_valid && key[0] == memo_key[0] && key[1] == memo_key[1] && count <= emitter_room)
			return;
		memo_key[0] = key[0];
		memo_key[1] = key[1];
		memo_valid = 1;
	}
	memset(glow_lit, 0, sizeof(glow_lit));
	/* (room for every triangle of the set) */
	if (count > emitter_room)
	{
		int room = emitter_room ? emitter_room : 1024;
		unsigned char *outshone;
		struct lt2_bake_middle *orders;
		float (*middles)[3], (*facings)[3];

		while (room < count)
			room *= 2;
		outshone = realloc(emitter_outshone, (size_t)room);
		if (outshone)
			emitter_outshone = outshone;
		orders = realloc(order, sizeof(*orders) * (size_t)room);
		if (orders)
			order = orders;
		middles = realloc(middle, sizeof(*middles) * (size_t)room);
		if (middles)
			middle = middles;
		facings = realloc(facing, sizeof(*facings) * (size_t)room);
		if (facings)
			facing = facings;
		if (outshone && orders && middles && facings)
			emitter_room = room;
	}
	if (emitter_outshone)
		memset(emitter_outshone, 0, (size_t)emitter_room);
	if (count > emitter_room)
		count = emitter_room;
	for (index = 0; index < count; index++)
	{
		const float *c = emitters[index].corners;
		float e1[3], e2[3];

		for (k = 0; k < 3; k++)
		{
			middle[index][k] = (c[k] + c[3 + k] + c[6 + k]) / 3.0f;
			e1[k] = c[3 + k] - c[k];
			e2[k] = c[6 + k] - c[k];
		}
		facing[index][0] = e1[1] * e2[2] - e1[2] * e2[1];
		facing[index][1] = e1[2] * e2[0] - e1[0] * e2[2];
		facing[index][2] = e1[0] * e2[1] - e1[1] * e2[0];
		order[index].x = middle[index][0];
		order[index].index = index;
	}
	qsort(order, (size_t)count, sizeof(order[0]), lt2_bake_middle_order);
	for (index = 0; index < bake.glow_count; index++)
	{
		const float *g = glow_list[index];
		uint32_t material;
		float scale, light, lamp = 0.0f;
		int match = -1;

		memcpy(&material, &g[11], sizeof(material));
		scale = bake.glow_emission * xgpu_vulkan_lt2_material_glow_light(material) *
			xgpu_vulkan_lt2_material_emission_scale(material);
		for (k = 0; k < 3; k++)
			glow_light[index][k] = glow_drawn[index][k] > 0.0f && isfinite(glow_drawn[index][k]) ?
				glow_drawn[index][k] * scale : 0.0f;
		light = lt2_bake_luminance(glow_light[index]);
		if (!(light > 0.0f) || !(g[7] > 0.0f))
			continue;
		if (index < bake.glow_senv)
			lamp = g[15] > 0.0f ? lt2_bake_luminance(g + 12) : 0.0f;
		else
		{
			/* (its file lamp: the nearest lifted copy, facing its way) */
			float m[3], n[3], best = LT2_BAKE_GLOW_MATCH * LT2_BAKE_GLOW_MATCH;
			int low = 0, high = count;

			for (k = 0; k < 3; k++)
				m[k] = g[k] + (g[4 + k] + g[8 + k]) / 3.0f;
			n[0] = g[5] * g[10] - g[6] * g[9];
			n[1] = g[6] * g[8] - g[4] * g[10];
			n[2] = g[4] * g[9] - g[5] * g[8];
			while (low < high)
			{
				int mid = (low + high) / 2;

				if (order[mid].x < m[0] - LT2_BAKE_GLOW_MATCH)
					low = mid + 1;
				else
					high = mid;
			}
			for (k = low; k < count && order[k].x <= m[0] + LT2_BAKE_GLOW_MATCH; k++)
			{
				int e = order[k].index, axis;
				float d2 = 0.0f;

				for (axis = 0; axis < 3; axis++)
					d2 += (middle[e][axis] - m[axis]) * (middle[e][axis] - m[axis]);
				if (d2 < best && facing[e][0] * n[0] + facing[e][1] * n[1] + facing[e][2] * n[2] > 0.0f)
				{
					best = d2;
					match = e;
				}
			}
			if (match >= 0)
				lamp = lt2_bake_luminance(emitters[match].radiance);
			/* (none: a surface with no radiosity power, which the level never
			made a light (an energy shaft, a haze or smoke card, a "fake
			light" cone): it emits only where materials.toml says it does) */
			else if (!xgpu_vulkan_lt2_material_emission_set(material))
				continue;
		}
		/* A fixture can depict a bright lamp while lighting the room at its tag's
		radiosity power. Keep that source when the PT material requests it. */
		if (!(light > lamp) || (lamp > 0.0f && bake.sources_only && xgpu_vulkan_lt2_material_pt_uses_tag_power(material)))
			continue;
		/* (its colour its lamp's where it has one: the level's light colour
		for the shader; what it draws is clamped at white where it is
		brightest, and a bright pale blue light drawn is near white) */
		if (lamp > 0.0f)
		{
			const float *colour = match >= 0 ? emitters[match].radiance : g + 12;

			for (k = 0; k < 3; k++)
				glow_light[index][k] = colour[k] * (light / lamp);
		}
		glow_lit[index] = 1;
		glow_replaced[index] = lamp > 0.0f ? lamp / light : 0.0f;
		lit++;
		power += (double)light * g[7];
		if (index < bake.glow_senv && g[15] > 0.0f)
			outshone_lamps++;
		if (match >= 0)
		{
			emitter_outshone[match] = 1;
			outshone_files++;
			taken += (double)lamp * g[7];
		}
	}
	host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: %d of %d self-lit triangles (%d self-illuminated, %d additive) lit at "
		"their drawn radiance x%.3g, luminance x area %.4g; in the place of %d self-illuminated lamps' and %d file "
		"lamps' (%.4g)", lit, bake.glow_count, bake.glow_senv, bake.glow_still, (double)bake.glow_emission, power,
		outshone_lamps, outshone_files, taken);
	{
		/* (the lit glows' shaders that give the most light: each one's light x
		area and its colour, the light's shares in red, green and blue) */
		static uint32_t shader[LT2_BAKE_GLOWS_MOST];
		static double sum[LT2_BAKE_GLOWS_MOST][7];
		int shaders = 0, best, shown;

		for (index = 0; index < bake.glow_count; index++)
		{
			uint32_t material;

			if (!glow_lit[index])
				continue;
			memcpy(&material, &glow_list[index][11], sizeof(material));
			for (k = 0; k < shaders && shader[k] != material; k++)
				;
			if (k == shaders)
			{
				shader[shaders] = material;
				memset(sum[shaders], 0, sizeof(sum[shaders]));
				shaders++;
			}
			for (best = 0; best < 3; best++)
			{
				sum[k][best] += (double)glow_light[index][best] * glow_list[index][7];
				/* (its place: its triangles' middles weighted by their area) */
				sum[k][3 + best] += (double)(glow_list[index][best] + (glow_list[index][4 + best] +
					glow_list[index][8 + best]) / 3.0f) * glow_list[index][7];
			}
			sum[k][6] += glow_list[index][7];
		}
		for (shown = 0; shown < 8 && shown < shaders; shown++)
		{
			double most = -1.0, total;
			uint32_t keep_shader;
			double keep[7];

			best = shown;
			for (k = shown; k < shaders; k++)
				if (0.2126 * sum[k][0] + 0.7152 * sum[k][1] + 0.0722 * sum[k][2] > most)
				{
					most = 0.2126 * sum[k][0] + 0.7152 * sum[k][1] + 0.0722 * sum[k][2];
					best = k;
				}
			keep_shader = shader[shown];
			memcpy(keep, sum[shown], sizeof(keep));
			shader[shown] = shader[best];
			memcpy(sum[shown], sum[best], sizeof(keep));
			shader[best] = keep_shader;
			memcpy(sum[best], keep, sizeof(keep));
			total = sum[shown][0] + sum[shown][1] + sum[shown][2];
			host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: lit %s: luminance x area %.4g, colour %.2f %.2f %.2f, "
				"area %.3g about %.1f %.1f %.1f", xgpu_vulkan_lt2_material_name(shader[shown]), most,
				total > 0.0 ? sum[shown][0] / total : 0.0, total > 0.0 ? sum[shown][1] / total : 0.0,
				total > 0.0 ? sum[shown][2] / total : 0.0, sum[shown][6], sum[shown][6] > 0.0 ? sum[shown][3] /
				sum[shown][6] : 0.0, sum[shown][6] > 0.0 ? sum[shown][4] / sum[shown][6] : 0.0, sum[shown][6] > 0.0 ?
				sum[shown][5] / sum[shown][6] : 0.0);
		}
	}
}

/* a glow's fixture: a flat light can light nothing in its own plane, so
alone a glow on a wall leaves its wall dark around it, where a real fixture
lights its wall through its housing and the air before it. Each lit glow
also throws a share of its light back onto its mount: its triangle lifted
off along its facing, turned to face back. (Every self-lit structure
surface is mounted on the structure: a decal on its wall, or the wall
itself.) */
static void lt2_bake_glow_fixture(const float g[16], const float light[3])
{
	float c0[3], n[3], length, back[3];
	int k;

	if (!(bake.glow_back > 0.0f))
		return;
	n[0] = g[5] * g[10] - g[6] * g[9];
	n[1] = g[6] * g[8] - g[4] * g[10];
	n[2] = g[4] * g[9] - g[5] * g[8];
	length = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	if (!(length > 0.0f))
		return;
	for (k = 0; k < 3; k++)
	{
		c0[k] = g[k] + n[k] / length * bake.glow_lift;
		back[k] = light[k] * bake.glow_back;
	}
	/* (its edges swapped: lit toward its mount; about the glow alone, lt/lt2_bake.glsl's LT2_BAKE_LAMP_FIXTURE) */
	/* (its kind's word's high bits its lift, in LT2_BAKE_LAMP_LIFT_UNIT: the
	glow's own plane that far behind it, which it never lights, lt/lt2_bake.glsl's) */
	if (lt2_bake_triangle(c0, g + 8, g + 4, back))
		lamp_words[LT2_BAKE_LAMPS_AT + (bake.lamp_count - 1u) * 16u + 3u] = LT2_BAKE_LAMP_FIXTURE |
			(uint32_t)(bake.glow_lift / LT2_BAKE_LAMP_LIFT_UNIT + 0.5f) << LT2_BAKE_LAMP_KIND_BITS;
}

/* the still objects' glows: an object classed still whose glow does not
change (xgpu_vulkan_rt.c's xgpu_vulkan_rt_store_object_glows: rigid
scenery, sound scenery and light fixtures on nothing, with no animation, no
device group, not named by the scripts, never seen to move) lights once, in
the bake, its glowing triangles each one of its lamps at what it draws
(measured on the GPU: its model materials' emission by
lt/lt2_bake_object_glow.comp, its additive parts' draw by
lt/lt2_bake_glow_draw.comp) times lane D's emission (LT2_BAKE_OBJECT_GLOW_
EMISSION) and its material's emission_scale, with every bounce and the
still world's shadows, at no cost a frame; lane D's 8 glows a frame are
left for the rest (xgpu_vulkan_rt_store_object_glows_baked). Listed again
where the list's hash changes (an object come, gone, demoted, or its glow
seen to change: lane D's from then), measured, the lamps made again; once
the bake is whole, it is baked again where a glow that came or went
reached (its object's light's reach, LT2_LAMP_LEAST's rule: lt2_bake_
changed's boxes). Said once a list */
#define LT2_BAKE_OBJECT_GLOW_LEAST 1.0e-3f

struct lt2_obj_glow_cache_entry
{
	uint64_t app_key[2];
	uint32_t tri_count, kind;
	float (*drawn)[4];
};

static struct
{
	int loaded;
	uint64_t bsp_key[2];
	struct lt2_obj_glow_cache_entry *entries;
	uint32_t count, capacity;
} obj_glow_cache;

struct lt2_obj_glow_group
{
	uint64_t app_key[2];
	uint32_t kind, tri_offset, tri_count, unique_index;
	int cacheable;
};

struct lt2_obj_glow_unique
{
	uint64_t app_key[2];
	uint32_t kind, tri_count, rep_group, job_first;
	int cacheable, cache_index;
};

static struct
{
	struct lt2_obj_glow_group *groups;
	uint32_t group_count;
	int *group_indices;
	struct lt2_obj_glow_unique *uniques;
	uint32_t unique_count;
} obj_glow_pending;

static void lt2_obj_glow_pending_clear(void)
{
	free(obj_glow_pending.groups);
	free(obj_glow_pending.group_indices);
	free(obj_glow_pending.uniques);
	memset(&obj_glow_pending, 0, sizeof(obj_glow_pending));
}

static void lt2_obj_glow_cache_clear(void)
{
	uint32_t i;

	for (i = 0; i < obj_glow_cache.count; i++)
		free(obj_glow_cache.entries[i].drawn);
	free(obj_glow_cache.entries);
	memset(&obj_glow_cache, 0, sizeof(obj_glow_cache));
}

static int lt2_obj_glow_cache_load(void)
{
	char folder[1024], path[1100];
	struct lt2_glows_o_header hdr;
	struct lt2_obj_glow_cache_entry *entries = NULL;
	FILE *file;
	uint64_t check[2];
	uint32_t i, j, sum_tris = 0;
	int ok = 0;

	if (obj_glow_cache.loaded && !memcmp(obj_glow_cache.bsp_key, bake.geometry, sizeof(bake.geometry)))
		return 0;
	lt2_obj_glow_cache_clear();
	memcpy(obj_glow_cache.bsp_key, bake.geometry, sizeof(bake.geometry));
	obj_glow_cache.loaded = 1;
	if (!lt2_bake_folder(folder, sizeof(folder)))
		return 0;
	snprintf(path, sizeof(path), "%s/glows_o_%016llx%016llx.bin", folder,
		(unsigned long long)bake.geometry[0], (unsigned long long)bake.geometry[1]);
	file = fopen(path, "rb");
	if (!file)
		return 0;
	if (fread(&hdr, sizeof(hdr), 1, file) != 1 ||
		memcmp(hdr.magic, LT2_GLOWS_O_MAGIC, 8) || hdr.version != LT2_GLOWS_O_VERSION ||
		hdr.endian != LT2_GLOWS_ENDIAN || !hdr.entry_count || hdr.entry_count > LT2_GLOWS_O_ENTRIES_MOST ||
		hdr.total_tris > LT2_GLOWS_O_TRIS_MOST ||
		hdr.bsp_key[0] != bake.geometry[0] || hdr.bsp_key[1] != bake.geometry[1])
	{
		fclose(file);
		return 0;
	}
	entries = calloc(hdr.entry_count, sizeof(*entries));
	if (!entries)
	{
		fclose(file);
		return 0;
	}
	lt2_bake_hash_start(check);
	ok = 1;
	for (i = 0; ok && i < hdr.entry_count; i++)
	{
		struct lt2_glows_o_entry_disk ed;
		size_t bytes;

		if (fread(&ed, sizeof(ed), 1, file) != 1 || !ed.tri_count || ed.kind > 1u ||
			ed.tri_count > hdr.total_tris - sum_tris)
		{
			ok = 0;
			break;
		}
		lt2_bake_hash(check, &ed, sizeof(ed));
		bytes = (size_t)ed.tri_count * sizeof(entries[i].drawn[0]);
		entries[i].app_key[0] = ed.app_key[0];
		entries[i].app_key[1] = ed.app_key[1];
		entries[i].tri_count = ed.tri_count;
		entries[i].kind = ed.kind;
		entries[i].drawn = malloc(bytes);
		if (!entries[i].drawn || fread(entries[i].drawn, 1, bytes, file) != bytes)
		{
			ok = 0;
			break;
		}
		lt2_bake_hash(check, entries[i].drawn, bytes);
		for (j = 0; j < ed.tri_count; j++)
		{
			const float *d = entries[i].drawn[j];

			if (!isfinite(d[0]) || !isfinite(d[1]) || !isfinite(d[2]) || !isfinite(d[3]))
			{
				ok = 0;
				break;
			}
		}
		sum_tris += ed.tri_count;
	}
	if (ok && (sum_tris != hdr.total_tris || fgetc(file) != EOF ||
		check[0] != hdr.payload_hash[0] || check[1] != hdr.payload_hash[1]))
		ok = 0;
	fclose(file);
	if (ok)
	{
		obj_glow_cache.entries = entries;
		obj_glow_cache.count = hdr.entry_count;
		obj_glow_cache.capacity = hdr.entry_count;
		return 1;
	}
	else
	{
		for (i = 0; i < hdr.entry_count; i++)
			free(entries[i].drawn);
		free(entries);
		return 0;
	}
}

static int lt2_obj_glow_cache_find(const uint64_t app_key[2], uint32_t kind, uint32_t tri_count)
{
	uint32_t i;

	for (i = 0; i < obj_glow_cache.count; i++)
	{
		const struct lt2_obj_glow_cache_entry *e = &obj_glow_cache.entries[i];

		if (e->app_key[0] == app_key[0] && e->app_key[1] == app_key[1] &&
			e->kind == kind && e->tri_count == tri_count)
			return (int)i;
	}
	return -1;
}

static void lt2_obj_glow_cache_upsert(const uint64_t app_key[2], uint32_t kind, uint32_t tri_count,
	const float (*drawn)[4])
{
	int existing;
	size_t bytes = (size_t)tri_count * sizeof(drawn[0]);
	uint32_t i, total_tris = 0;
	float (*copy)[4];

	if (!tri_count || !drawn)
		return;
	existing = lt2_obj_glow_cache_find(app_key, kind, tri_count);
	if (existing >= 0)
	{
		memcpy(obj_glow_cache.entries[existing].drawn, drawn, bytes);
		return;
	}
	if (obj_glow_cache.count >= LT2_GLOWS_O_ENTRIES_MOST)
		return;
	for (i = 0; i < obj_glow_cache.count; i++)
		total_tris += obj_glow_cache.entries[i].tri_count;
	if (tri_count > LT2_GLOWS_O_TRIS_MOST - total_tris)
		return;
	if (obj_glow_cache.count >= obj_glow_cache.capacity)
	{
		uint32_t cap = obj_glow_cache.capacity ? obj_glow_cache.capacity * 2u : 32u;
		struct lt2_obj_glow_cache_entry *grown;

		if (cap > LT2_GLOWS_O_ENTRIES_MOST)
			cap = LT2_GLOWS_O_ENTRIES_MOST;
		grown = realloc(obj_glow_cache.entries, sizeof(*grown) * cap);
		if (!grown)
			return;
		obj_glow_cache.entries = grown;
		obj_glow_cache.capacity = cap;
	}
	copy = malloc(bytes);
	if (!copy)
		return;
	memcpy(copy, drawn, bytes);
	{
		struct lt2_obj_glow_cache_entry *e = &obj_glow_cache.entries[obj_glow_cache.count++];

		e->app_key[0] = app_key[0];
		e->app_key[1] = app_key[1];
		e->tri_count = tri_count;
		e->kind = kind;
		e->drawn = copy;
	}
}

static void lt2_obj_glow_cache_save(void)
{
	static uint32_t seq;
	char folder[1024], path[1100], tmp[1160];
	struct lt2_glows_o_header hdr;
	FILE *file;
	uint32_t i, total_tris = 0;
	int ok;

	if (!obj_glow_cache.count || !lt2_bake_folder(folder, sizeof(folder)))
		return;
	memset(&hdr, 0, sizeof(hdr));
	memcpy(hdr.magic, LT2_GLOWS_O_MAGIC, 8);
	hdr.version = LT2_GLOWS_O_VERSION;
	hdr.endian = LT2_GLOWS_ENDIAN;
	hdr.entry_count = obj_glow_cache.count;
	hdr.bsp_key[0] = obj_glow_cache.bsp_key[0];
	hdr.bsp_key[1] = obj_glow_cache.bsp_key[1];
	lt2_bake_hash_start(hdr.payload_hash);
	for (i = 0; i < obj_glow_cache.count; i++)
	{
		const struct lt2_obj_glow_cache_entry *e = &obj_glow_cache.entries[i];
		struct lt2_glows_o_entry_disk ed;

		ed.app_key[0] = e->app_key[0];
		ed.app_key[1] = e->app_key[1];
		ed.tri_count = e->tri_count;
		ed.kind = e->kind;
		lt2_bake_hash(hdr.payload_hash, &ed, sizeof(ed));
		lt2_bake_hash(hdr.payload_hash, e->drawn, (size_t)e->tri_count * sizeof(e->drawn[0]));
		total_tris += e->tri_count;
	}
	hdr.total_tris = total_tris;
	snprintf(path, sizeof(path), "%s/glows_o_%016llx%016llx.bin", folder,
		(unsigned long long)hdr.bsp_key[0], (unsigned long long)hdr.bsp_key[1]);
	snprintf(tmp, sizeof(tmp), "%s.tmp.%lu.%u", path, lt2_bake_pid(), ++seq);
	file = fopen(tmp, "wb");
	if (!file)
		return;
	ok = fwrite(&hdr, sizeof(hdr), 1, file) == 1;
	for (i = 0; ok && i < obj_glow_cache.count; i++)
	{
		const struct lt2_obj_glow_cache_entry *e = &obj_glow_cache.entries[i];
		struct lt2_glows_o_entry_disk ed;
		size_t bytes = (size_t)e->tri_count * sizeof(e->drawn[0]);

		ed.app_key[0] = e->app_key[0];
		ed.app_key[1] = e->app_key[1];
		ed.tri_count = e->tri_count;
		ed.kind = e->kind;
		ok = fwrite(&ed, sizeof(ed), 1, file) == 1 && fwrite(e->drawn, 1, bytes, file) == bytes;
	}
	if (!fclose(file) && ok)
		(void)lt2_bake_atomic_rename(tmp, path);
	else
		remove(tmp);
}

static void lt2_bake_object_glows_finish(void)
{
	static uint32_t handles[LT2_BAKE_OBJECT_GLOW_OBJECTS];
	static float boxes[LT2_BAKE_OBJECT_GLOW_OBJECTS][2][3], power[LT2_BAKE_OBJECT_GLOW_OBJECTS][4];
	static float changed[LT2_BAKE_BOXES + 1][2][3];
	static int kinds_of[LT2_BAKE_OBJECT_GLOW_OBJECTS];
	int index, k, objects = 0, found = 0, a, b;

	/* (each object's light: its power, its middle, its reach) */
	for (index = 0; index < bake.object_glow_count; index++)
	{
		const float *one = object_glow_list[index];
		uint32_t handle, word, glows_at;
		float lit, middle[3];
		int axis;

		memcpy(&glows_at, one + 13, sizeof(glows_at));
		memcpy(&handle, one + 15, sizeof(handle));
		memcpy(&word, one + 14, sizeof(word));
		lit = lt2_bake_luminance(object_glow_drawn[index]) * xgpu_vulkan_lt2_material_glow_light(word & 0xFFFFu) *
			xgpu_vulkan_lt2_material_emission_scale(word & 0xFFFFu) * one[7] * ((word >> 31) ? 0.5f : 0.25f) /
			3.14159265f;
		if (!(lit > 0.0f) || !(object_glow_drawn[index][3] > 0.0f))
			continue;
		for (k = 0; k < objects && handles[k] != handle; k++)
			;
		if (k == objects)
		{
			if (objects == LT2_BAKE_OBJECT_GLOW_OBJECTS)
				continue;
			handles[objects] = handle;
			kinds_of[objects] = 0;
			memset(power[objects], 0, sizeof(power[objects]));
			for (axis = 0; axis < 3; axis++)
			{
				boxes[objects][0][axis] = 1.0e30f;
				boxes[objects][1][axis] = -1.0e30f;
			}
			objects++;
		}
		for (axis = 0; axis < 3; axis++)
		{
			middle[axis] = one[axis] + (one[4 + axis] + one[8 + axis]) / 3.0f;
			boxes[k][0][axis] = fminf(boxes[k][0][axis], middle[axis]);
			boxes[k][1][axis] = fmaxf(boxes[k][1][axis], middle[axis]);
		}
		power[k][0] += lit;
		/* (its colour: what it draws, weighted by its triangles' area, for the log) */
		for (axis = 0; axis < 3; axis++)
			power[k][1 + axis] += object_glow_drawn[index][axis] * one[7];
		kinds_of[k] |= 1 << (glows_at != 0xFFFFFFFFu ? 1 : 0);
	}
	for (k = 0; k < objects; k++)
	{
		float reach = sqrtf(power[k][0] / LT2_BAKE_OBJECT_GLOW_LEAST);
		int axis;

		for (axis = 0; axis < 3; axis++)
		{
			boxes[k][0][axis] -= reach;
			boxes[k][1][axis] += reach;
		}
	}
	/* (what came and went, by handle, against the last measure's:
	baked again in its boxes, once a bake is whole) */
	{
		int was_measured = bake.object_glows_measured;
		int significant_found = 0;

		for (a = 0; a < bake.object_glow_objects; a++)
		{
			for (b = 0; b < objects && handles[b] != object_glow_handles[a]; b++)
				;
			if (b == objects)
			{
				if (found <= LT2_BAKE_BOXES)
					memcpy(changed[found], object_glow_boxes[a], sizeof(changed[0]));
				if (object_glow_powers[a] >= 0.05f)
					significant_found++;
				found++;
			}
		}
		for (b = 0; b < objects; b++)
		{
			for (a = 0; a < bake.object_glow_objects && object_glow_handles[a] != handles[b]; a++)
				;
			if (a == bake.object_glow_objects)
			{
				if (found <= LT2_BAKE_BOXES)
					memcpy(changed[found], boxes[b], sizeof(changed[0]));
				if (power[b][0] >= 0.05f)
					significant_found++;
				found++;
			}
		}
		if (found && bake.state == LT2_BAKE_WHOLE)
			xgpu_vulkan_lt2_bake_changed((const float (*)[2][3])changed, found <= LT2_BAKE_BOXES ? found :
				LT2_BAKE_BOXES + 1);
		memcpy(object_glow_handles, handles, sizeof(handles[0]) * (size_t)objects);
		memcpy(object_glow_boxes, boxes, sizeof(boxes[0]) * (size_t)objects);
		for (k = 0; k < objects; k++)
			object_glow_powers[k] = power[k][0];
		bake.object_glow_objects = objects;
		bake.object_glows_measured = 1;
		xgpu_vulkan_rt_store_object_glows_baked(bake.remaster ? handles : NULL, bake.remaster ? objects : 0);
		if (!bake.sources_only || !was_measured || significant_found > 0)
		{
			float strongest = 0.0f;

			for (k = 0; k < objects; k++)
				strongest = fmaxf(strongest, power[k][0]);
			/* (each lit object, the first dozen: its power, colour, kind and place) */
			for (k = 0; k < objects && k < 12; k++)
			{
				float sum = power[k][1] + power[k][2] + power[k][3];

				host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: a still object's glow: object %08x, %s, its power %.3g, "
					"its colour %.3f %.3f %.3f (a share of the sum), at %.1f %.1f %.1f", handles[k],
					kinds_of[k] == 3 ? "its model and additive parts" : kinds_of[k] == 2 ? "its additive parts" :
					"its model", (double)power[k][0], sum > 0.0f ? (double)(power[k][1] / sum) : 0.0,
					sum > 0.0f ? (double)(power[k][2] / sum) : 0.0, sum > 0.0f ? (double)(power[k][3] / sum) : 0.0,
					(double)(boxes[k][0][0] + boxes[k][1][0]) * 0.5, (double)(boxes[k][0][1] + boxes[k][1][1]) * 0.5,
					(double)(boxes[k][0][2] + boxes[k][1][2]) * 0.5);
			}
			host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: the still objects' glows: %d objects lit (%d triangles), "
				"the strongest's power %.3g (its reach %.1f); %d came or went", objects, bake.object_glow_count,
				(double)strongest, sqrt((double)strongest / LT2_BAKE_OBJECT_GLOW_LEAST), found);
			/* (the lamps made again with them, at the next look) */
			bake.inputs = 0;
		}
	}
}

static void lt2_bake_object_glows(struct xgpu_vulkan_lt2_frame *frame)
{
	uint64_t now[2];
	int index, k, count[2] = { 0, 0 }, found = 0;

	if (!bake.made || bake.state == LT2_BAKE_NONE || lt2_bake_glow_busy(bake.object_glow_serial))
		return;
	bake.object_glow_serial = 0;
	if (bake.object_glows_made != bake.made)
	{
		lt2_obj_glow_pending_clear();
		bake.object_glows_made = bake.made;
		bake.object_glows_measured = 0;
		bake.object_glow_readback = 0;
		bake.object_glow_count = 0;
		bake.object_glow_objects = 0;
		bake.object_glows_hash[0] = bake.object_glows_hash[1] = 0;
		xgpu_vulkan_rt_store_object_glows_baked(NULL, 0);
	}
	/* (a measure under way: read once the GPU is done with it) */
	if (bake.object_glow_readback)
	{
		const uint32_t *read[2];
		uint32_t u, g, j;
		int cache_dirty = 0;

		bake.object_glow_readback = 0;
		for (k = 0; k < 2; k++)
			read[k] = bake.object_glow_buffers[k] ? (const uint32_t *)xgpu_vulkan_buffer_contents(
				bake.object_glow_buffers[k]) : NULL;
		for (u = 0; u < obj_glow_pending.unique_count; u++)
		{
			const struct lt2_obj_glow_unique *un = &obj_glow_pending.uniques[u];
			const uint32_t *words;
			uint32_t n;
			float (*measured)[4];

			if (un->job_first == 0xFFFFFFFFu)
				continue;
			words = read[un->kind];
			n = words ? words[0] : 0u;
			measured = calloc(un->tri_count, sizeof(*measured));
			if (!measured)
				continue;
			for (j = 0; j < un->tri_count; j++)
			{
				uint32_t at = un->job_first + j;

				if (words && at < n)
					memcpy(measured[j], &words[1u + n * 4u + at * 4u], sizeof(measured[j]));
				if (!isfinite(measured[j][0]) || !isfinite(measured[j][1]) ||
					!isfinite(measured[j][2]) || !isfinite(measured[j][3]))
					memset(measured[j], 0, sizeof(measured[j]));
			}
			for (g = 0; g < obj_glow_pending.group_count; g++)
			{
				const struct lt2_obj_glow_group *gr = &obj_glow_pending.groups[g];

				if (gr->unique_index != u)
					continue;
				for (j = 0; j < gr->tri_count; j++)
					memcpy(object_glow_drawn[obj_glow_pending.group_indices[gr->tri_offset + j]],
						measured[j], sizeof(measured[j]));
			}
			if (un->cacheable)
			{
				lt2_obj_glow_cache_upsert(un->app_key, un->kind, un->tri_count,
					(const float (*)[4])measured);
				cache_dirty = 1;
			}
			free(measured);
		}
		lt2_obj_glow_pending_clear();
		if (cache_dirty)
			lt2_obj_glow_cache_save();
		lt2_bake_object_glows_finish();
		return;
	}
	/* (the list as it would be now: listed and measured again where it differs) */
	found = xgpu_vulkan_rt_store_object_glows(NULL, 0, now);
	if (found < 0 || (!memcmp(now, bake.object_glows_hash, sizeof(now)) && bake.object_glows_measured))
		return;
	if (!found)
	{
		bake.object_glow_count = 0;
		memcpy(bake.object_glows_hash, now, sizeof(now));
		if (bake.object_glow_objects > 0)
			lt2_bake_object_glows_finish();
		else
			bake.object_glows_measured = 1;
		return;
	}
	/* (room for them all: the list, its measures and its jobs' buffers
	grown to the count, no glow left out) */
	if (found > object_glow_room)
	{
		float (*list)[16] = realloc(object_glow_list, sizeof(*list) * (size_t)found);
		float (*drawn)[4] = list ? realloc(object_glow_drawn, sizeof(*drawn) * (size_t)found) : NULL;

		if (list)
			object_glow_list = list;
		if (drawn)
			object_glow_drawn = drawn;
		if (!drawn)
		{
			bake.object_glow_count = 0;
			bake.object_glows_measured = 1;
			return;
		}
		object_glow_room = found;
		for (k = 0; k < 2; k++)
		{
			xgpu_vulkan_lt2_buffer_free(bake.object_glow_buffers[k]);
			bake.object_glow_buffers[k] = xgpu_vulkan_buffer_create((1u + (uint32_t)found * 8u) *
				(uint32_t)sizeof(uint32_t));
		}
	}
	bake.object_glow_count = xgpu_vulkan_rt_store_object_glows(object_glow_list, object_glow_room, now);
	if (bake.object_glow_count > object_glow_room)
		bake.object_glow_count = object_glow_room;
	/* (resolve each one's maps on demand before computing cache keys or measuring:
	a map not yet looked for reads as nothing; wait up to wait_limit) */
	{
		float wait_limit = lt2_bake_wait_limit(LT2_BAKE_DIFFER_SECONDS);
		uint32_t last_mat = 0xFFFFFFFFu, last_at = 0xFFFFFFFFu, last_cnt = 0u;

		for (index = 0; index < bake.object_glow_count; index++)
		{
			const float *one = object_glow_list[index];
			uint32_t glows_at, word, mat, gcnt;
			int ok;

			memcpy(&glows_at, one + 13, sizeof(glows_at));
			memcpy(&word, one + 14, sizeof(word));
			mat = word & 0xFFFFu;
			gcnt = (word >> 16) & 0x7FFFu;
			if (glows_at != 0xFFFFFFFFu)
			{
				if (glows_at == last_at && gcnt == last_cnt)
					continue;
				last_at = glows_at;
				last_cnt = gcnt;
				if (!xgpu_vulkan_rt_store_glow_maps_found(glows_at, gcnt))
					xgpu_vulkan_rt_textures_find_glows(glows_at, gcnt);
				ok = xgpu_vulkan_rt_store_glow_maps_found(glows_at, gcnt);
			}
			else
			{
				if (mat == last_mat)
					continue;
				last_mat = mat;
				if (!xgpu_vulkan_rt_store_material_maps_found(mat))
					xgpu_vulkan_rt_textures_find_material(mat);
				ok = xgpu_vulkan_rt_store_material_maps_found(mat);
			}
			if (!ok && bake.waited < wait_limit)
			{
				static uint64_t said;

				if (said != bake.made)
					host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: the still objects' glows wait for their maps (the first: "
						"%s, material %u, %.2f s in)", glows_at != 0xFFFFFFFFu ? "an additive part's" : "a model's",
						mat, (double)bake.waited);
				said = bake.made;
				memset(bake.object_glows_hash, 0, sizeof(bake.object_glows_hash));
				bake.object_glow_count = 0;
				return;
			}
		}
	}
	/* Group triangles by (instance, material), compute canonical appearance keys
	invariant to handles/mesh IDs/transforms, and deduplicate against the disk cache. */
	{
		uint64_t shader_hash[2];
		struct lt2_obj_glow_group *groups = NULL;
		struct lt2_obj_glow_unique *uniques = NULL;
		int *group_indices = malloc(sizeof(int) * (size_t)bake.object_glow_count);
		uint32_t group_count = 0, group_cap = 0, unique_count = 0, unique_cap = 0;
		uint32_t indices_used = 0, missing_uniques = 0, u, g, j;
		int run_start = 0;

		if (!group_indices)
		{
			bake.object_glow_count = 0;
			bake.object_glows_measured = 1;
			return;
		}
		lt2_bake_hash_start(shader_hash);
		lt2_bake_glow_code(shader_hash, 1);
		while (run_start < bake.object_glow_count)
		{
			uint32_t r_mesh, r_built, r_glows_at, r_word, r_gcnt;
			int run_end = run_start + 1;
			uint32_t run_mats_stack[16], *run_mats = run_mats_stack;
			uint32_t run_mat_count = 0, run_mat_cap = 16;

			memcpy(&r_mesh, object_glow_list[run_start] + 3, sizeof(uint32_t));
			memcpy(&r_built, object_glow_list[run_start] + 12, sizeof(uint32_t));
			memcpy(&r_glows_at, object_glow_list[run_start] + 13, sizeof(uint32_t));
			memcpy(&r_word, object_glow_list[run_start] + 14, sizeof(uint32_t));
			r_gcnt = (r_word >> 16) & 0x7FFFu;
			while (run_end < bake.object_glow_count)
			{
				uint32_t m2, b2, g2;

				memcpy(&m2, object_glow_list[run_end] + 3, sizeof(uint32_t));
				memcpy(&b2, object_glow_list[run_end] + 12, sizeof(uint32_t));
				memcpy(&g2, object_glow_list[run_end] + 13, sizeof(uint32_t));
				if (m2 != r_mesh || b2 != r_built || g2 != r_glows_at)
					break;
				run_end++;
			}
			for (index = run_start; index < run_end; index++)
			{
				uint32_t w, mat, m_i;

				memcpy(&w, object_glow_list[index] + 14, sizeof(w));
				mat = w & 0xFFFFu;
				for (m_i = 0; m_i < run_mat_count && run_mats[m_i] != mat; m_i++)
					;
				if (m_i == run_mat_count)
				{
					if (run_mat_count == run_mat_cap)
					{
						uint32_t new_cap = run_mat_cap * 2u;
						uint32_t *grown = run_mats == run_mats_stack ?
							malloc(sizeof(uint32_t) * new_cap) :
							realloc(run_mats, sizeof(uint32_t) * new_cap);

						if (!grown)
							break;
						if (run_mats == run_mats_stack)
							memcpy(grown, run_mats_stack, sizeof(run_mats_stack));
						run_mats = grown;
						run_mat_cap = new_cap;
					}
					run_mats[run_mat_count++] = mat;
				}
			}
			for (j = 0; j < run_mat_count; j++)
			{
				uint32_t mat = run_mats[j], tri_offset = indices_used, tri_count = 0;
				struct lt2_obj_glow_group grp;

				memset(&grp, 0, sizeof(grp));
				grp.kind = r_glows_at != 0xFFFFFFFFu ? 1u : 0u;
				grp.tri_offset = tri_offset;
				for (index = run_start; index < run_end; index++)
				{
					uint32_t w;

					memcpy(&w, object_glow_list[index] + 14, sizeof(w));
					if ((w & 0xFFFFu) != mat)
						continue;
					group_indices[indices_used++] = index;
					tri_count++;
				}
				grp.tri_count = tri_count;
				grp.cacheable = xgpu_vulkan_rt_store_object_glow_key(r_mesh, mat, r_built, r_glows_at, r_gcnt,
					shader_hash, xgpu_vulkan_rt_texture_slot_hash, grp.app_key);
				if (grp.cacheable)
				{
					uint32_t ti;

					lt2_bake_hash(grp.app_key, &tri_count, sizeof(tri_count));
					for (ti = 0; ti < tri_count; ti++)
					{
						uint32_t tri_id;

						memcpy(&tri_id, object_glow_list[group_indices[tri_offset + ti]] + 11, sizeof(tri_id));
						lt2_bake_hash(grp.app_key, &tri_id, sizeof(tri_id));
					}
				}
				if (group_count >= group_cap)
				{
					uint32_t cap = group_cap ? group_cap * 2u : 64u;
					struct lt2_obj_glow_group *grown = realloc(groups, sizeof(*grown) * cap);

					if (!grown)
					{
						if (run_mats != run_mats_stack)
							free(run_mats);
						free(groups);
						free(uniques);
						free(group_indices);
						return;
					}
					groups = grown;
					group_cap = cap;
				}
				u = unique_count;
				if (grp.cacheable)
				{
					for (u = 0; u < unique_count; u++)
						if (uniques[u].cacheable &&
							uniques[u].app_key[0] == grp.app_key[0] &&
							uniques[u].app_key[1] == grp.app_key[1] &&
							uniques[u].kind == grp.kind &&
							uniques[u].tri_count == grp.tri_count)
							break;
				}
				if (u == unique_count)
				{
					if (unique_count >= unique_cap)
					{
						uint32_t cap = unique_cap ? unique_cap * 2u : 32u;
						struct lt2_obj_glow_unique *grown = realloc(uniques, sizeof(*grown) * cap);

						if (!grown)
						{
							if (run_mats != run_mats_stack)
								free(run_mats);
							free(groups);
							free(uniques);
							free(group_indices);
							return;
						}
						uniques = grown;
						unique_cap = cap;
					}
					uniques[unique_count].app_key[0] = grp.app_key[0];
					uniques[unique_count].app_key[1] = grp.app_key[1];
					uniques[unique_count].kind = grp.kind;
					uniques[unique_count].tri_count = grp.tri_count;
					uniques[unique_count].rep_group = group_count;
					uniques[unique_count].job_first = 0xFFFFFFFFu;
					uniques[unique_count].cacheable = grp.cacheable;
					uniques[unique_count].cache_index = -1;
					unique_count++;
				}
				grp.unique_index = u;
				groups[group_count++] = grp;
			}
			if (run_mats != run_mats_stack)
				free(run_mats);
			run_start = run_end;
		}
		{
			int loaded_from_disk = lt2_obj_glow_cache_load();

			for (u = 0; u < unique_count; u++)
			{
				if (uniques[u].cacheable)
					uniques[u].cache_index = lt2_obj_glow_cache_find(uniques[u].app_key, uniques[u].kind,
						uniques[u].tri_count);
				if (uniques[u].cache_index < 0)
					missing_uniques++;
			}
			/* Scatter every cached appearance into object_glow_drawn[] */
			for (g = 0; g < group_count; g++)
			{
				int ci = uniques[groups[g].unique_index].cache_index;

				if (ci < 0)
					continue;
				for (j = 0; j < groups[g].tri_count; j++)
					memcpy(object_glow_drawn[group_indices[groups[g].tri_offset + j]],
						obj_glow_cache.entries[ci].drawn[j], sizeof(object_glow_drawn[0]));
			}
			if (!missing_uniques)
			{
				int was_measured = bake.object_glows_measured;

				free(groups);
				free(uniques);
				free(group_indices);
				memcpy(bake.object_glows_hash, now, sizeof(now));
				if (loaded_from_disk || !was_measured)
					host_logf(HOST_LOG_INFO,
						"vulkan: lt2 bake: loaded %u still-object glow triangles (%u appearances) from disk cache",
						(unsigned)bake.object_glow_count, (unsigned)unique_count);
				lt2_bake_object_glows_finish();
				return;
			}
		}
		/* Partial or full miss: dispatch ONLY the missing unique appearances to GPU */
		memcpy(bake.object_glows_hash, now, sizeof(now));
		if (!bake.object_glow_buffers[0] || !bake.object_glow_buffers[1])
		{
			free(groups);
			free(uniques);
			free(group_indices);
			bake.object_glow_count = 0;
			bake.object_glows_measured = 1;
			return;
		}
		{
			uint32_t *words[2];

			for (k = 0; k < 2; k++)
				words[k] = (uint32_t *)xgpu_vulkan_buffer_contents(bake.object_glow_buffers[k]);
			if (!words[0] || !words[1])
			{
				free(groups);
				free(uniques);
				free(group_indices);
				bake.object_glow_count = 0;
				bake.object_glows_measured = 1;
				return;
			}
			for (u = 0; u < unique_count; u++)
			{
				const struct lt2_obj_glow_group *rep;

				if (uniques[u].cache_index >= 0)
					continue;
				rep = &groups[uniques[u].rep_group];
				uniques[u].job_first = (uint32_t)count[uniques[u].kind];
				for (j = 0; j < rep->tri_count; j++)
				{
					const float *one = object_glow_list[group_indices[rep->tri_offset + j]];
					uint32_t job[4], glows_at, word;
					uint32_t kind = uniques[u].kind;

					memcpy(&job[0], one + 3, sizeof(uint32_t));
					memcpy(&job[1], one + 11, sizeof(uint32_t));
					memcpy(&glows_at, one + 13, sizeof(uint32_t));
					memcpy(&word, one + 14, sizeof(uint32_t));
					if (kind)
					{
						job[2] = glows_at;
						job[3] = (word >> 16) & 0x7FFFu;
					}
					else
					{
						memcpy(&job[2], one + 12, sizeof(uint32_t));
						job[3] = word & 0xFFFFu;
					}
					memcpy(&words[kind][1u + (uint32_t)count[kind] * 4u], job, sizeof(job));
					count[kind]++;
				}
			}
			for (k = 0; k < 2; k++)
				words[k][0] = (uint32_t)count[k];
		}
		for (k = 0; k < 2; k++)
		{
			if (!count[k])
				continue;
			if (!lt2_bake_glow_run(frame, k ? "lt2_bake_glow_draw.comp" : "lt2_bake_object_glow.comp",
				(uint32_t)count[k], bake.object_glow_buffers[k], &bake.object_glow_serial))
			{
				free(groups);
				free(uniques);
				free(group_indices);
				bake.object_glows_hash[0] = bake.object_glows_hash[1] = 0;
				xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 2, bake.list);
				return;
			}
		}
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 2, bake.list);
		lt2_obj_glow_pending_clear();
		obj_glow_pending.groups = groups;
		obj_glow_pending.group_count = group_count;
		obj_glow_pending.group_indices = group_indices;
		obj_glow_pending.uniques = uniques;
		obj_glow_pending.unique_count = unique_count;
		bake.object_glow_readback = 1;
	}
}

/* Match emissive lamp lens materials that emit real volumetric spotlight cones across all
 * 3 factions (UNSC ship ceilings/beacons, Forerunner temple ceilings/sconces, Covenant cruisers)
 * and return physically calibrated cone parameters. */
static int lt2_bake_volume_spot_material(uint32_t material, float *outer_cos, float *inner_cos,
	float *range, float *density)
{
	const char *name = xgpu_vulkan_lt2_material_name(material);
	char folded[256];
	size_t i;

	if (!name || !*name)
		return 0;
	for (i = 0; i + 1 < sizeof(folded) && name[i]; i++)
	{
		unsigned char c = (unsigned char)name[i];
		folded[i] = (c == '\\') ? '/' : (char)((c >= 'A' && c <= 'Z') ? (c + ('a' - 'A')) : c);
	}
	folded[i] = '\0';

	/* Existing b40 volumetric spotlight fixtures */
	if (strstr(folded, "b40_foglampsource"))
	{
		*outer_cos = 0.875f; /* ~29 deg half-angle */
		*inner_cos = 0.975f; /* ~13 deg */
		*range = 18.0f;
		*density = 4.50f;
		return 1;
	}
	if (strstr(folded, "b40_smalllightsource"))
	{
		*outer_cos = 0.895f; /* ~26 deg half-angle */
		*inner_cos = 0.980f; /* ~11 deg */
		*range = 15.0f;
		*density = 3.50f;
		return 1;
	}
	if (strstr(folded, "b40_flashlight") || strstr(folded, "b40_foglamp_50a"))
	{
		*outer_cos = 0.870f;
		*inner_cos = 0.970f;
		*range = 16.0f;
		*density = 2.80f;
		return 1;
	}
	if (strstr(folded, "light fixtures/shaders/area lights"))
	{
		*outer_cos = 0.840f; /* ~33 deg half-angle */
		*inner_cos = 0.960f;
		*range = 16.0f;
		*density = 12.0f;
		return 1;
	}

	/* UNSC shipboard ceiling fixtures & emergency beacons (a10 Pillar of Autumn, d40 The Maw) */
	if (strstr(folded, "volume light hot") || strstr(folded, "halogen on"))
	{
		*outer_cos = 0.860f; /* ~31 deg */
		*inner_cos = 0.965f;
		*range = 16.0f;
		*density = 14.0f;
		return 1;
	}
	if (strstr(folded, "flourescent") || strstr(folded, "fluorescent"))
	{
		*outer_cos = 0.830f; /* ~34 deg overhead louver cone */
		*inner_cos = 0.955f;
		*range = 12.0f;
		*density = 8.5f;
		return 1;
	}
	if (strstr(folded, "steel light") || strstr(folded, "light siren") ||
		strstr(folded, "hazard light on") || strstr(folded, "red light dim"))
	{
		*outer_cos = 0.820f; /* ~35 deg */
		*inner_cos = 0.950f;
		*range = 12.0f;
		*density = 10.0f;
		return 1;
	}

	/* Forerunner temple overhead shafts, wall sconces & corridor emitters (b30, a30, c10, c20, c40) */
	if (strstr(folded, "light bright overhead") || strstr(folded, "light bright white") ||
		strstr(folded, "c20 light bright white"))
	{
		*outer_cos = 0.855f; /* ~31 deg collimated temple shaft */
		*inner_cos = 0.965f;
		*range = 22.0f;
		*density = 13.5f;
		return 1;
	}
	if (strstr(folded, "light pin bright"))
	{
		*outer_cos = 0.865f; /* ~30 deg */
		*inner_cos = 0.970f;
		*range = 16.0f;
		*density = 13.0f;
		return 1;
	}
	if (strstr(folded, "light dim blue") || strstr(folded, "c20 light dim ") ||
		strstr(folded, "c20 light fuzzyblue") || strstr(folded, "c20light_"))
	{
		*outer_cos = 0.830f;
		*inner_cos = 0.955f;
		*range = 16.0f;
		*density = 9.0f;
		return 1;
	}

	/* Covenant cruiser overhead downlights & corridor beams (a50 Truth & Reconciliation, d20 Keyes) */
	if (strstr(folded, "covenant light bright white") || strstr(folded, "covenant light 40 white"))
	{
		*outer_cos = 0.855f; /* ~31 deg */
		*inner_cos = 0.965f;
		*range = 18.0f;
		*density = 13.0f;
		return 1;
	}
	if (strstr(folded, "covenant light dim blue") || strstr(folded, "covenant light dim white"))
	{
		*outer_cos = 0.825f;
		*inner_cos = 0.955f;
		*range = 15.0f;
		*density = 9.0f;
		return 1;
	}
	return 0;
}

static void lt2_bake_volume_spot_accum(struct xgpu_vulkan_lt2_volume_spot *spots, float *weights, int *count,
	const float c0[3], const float e1[3], const float e2[3], const float radiance[3],
	float outer_cos, float inner_cos, float range, float density)
{
	float cr[3], len, area, nx, ny, nz, cx, cy, cz, flux, lum;
	int i, k;

	cr[0] = e1[1] * e2[2] - e1[2] * e2[1];
	cr[1] = e1[2] * e2[0] - e1[0] * e2[2];
	cr[2] = e1[0] * e2[1] - e1[1] * e2[0];
	len = sqrtf(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]);
	if (!(len > 1.0e-7f))
		return;
	area = 0.5f * len;
	nx = cr[0] / len;
	ny = cr[1] / len;
	nz = cr[2] / len;
	lum = 0.2126f * radiance[0] + 0.7152f * radiance[1] + 0.0722f * radiance[2];
	flux = lum * area;
	if (!(flux > 1.0e-4f))
		return;
	cx = c0[0] + (e1[0] + e2[0]) * (1.0f / 3.0f);
	cy = c0[1] + (e1[1] + e2[1]) * (1.0f / 3.0f);
	cz = c0[2] + (e1[2] + e2[2]) * (1.0f / 3.0f);

	for (i = 0; i < *count; i++)
	{
		float w = weights[i];
		float px = spots[i].pos[0] / w, py = spots[i].pos[1] / w, pz = spots[i].pos[2] / w;
		float dx = cx - px, dy = cy - py, dz = cz - pz;
		float ax = spots[i].axis[0], ay = spots[i].axis[1], az = spots[i].axis[2];
		float alen = sqrtf(ax * ax + ay * ay + az * az);
		/* Cluster only triangles belonging to the same physical fixture (<= 0.60 wu = 1.8 m);
		 * wider radii merge distinct ceiling lamps into an offset mid-air midpoint (c20 #29). */
		if (dx * dx + dy * dy + dz * dz < 0.36f && alen > 1.0e-6f &&
			(ax * nx + ay * ny + az * nz) / alen > 0.65f)
		{
			spots[i].pos[0] += cx * flux;
			spots[i].pos[1] += cy * flux;
			spots[i].pos[2] += cz * flux;
			spots[i].axis[0] += nx * area;
			spots[i].axis[1] += ny * area;
			spots[i].axis[2] += nz * area;
			for (k = 0; k < 3; k++)
				spots[i].color[k] += radiance[k] * area;
			weights[i] += flux;
			return;
		}
	}
	if (*count >= 256)
		return;
	i = (*count)++;
	memset(&spots[i], 0, sizeof(spots[i]));
	spots[i].pos[0] = cx * flux;
	spots[i].pos[1] = cy * flux;
	spots[i].pos[2] = cz * flux;
	spots[i].range = range;
	for (k = 0; k < 3; k++)
		spots[i].color[k] = radiance[k] * area;
	spots[i].outer_cos = outer_cos;
	spots[i].axis[0] = nx * area;
	spots[i].axis[1] = ny * area;
	spots[i].axis[2] = nz * area;
	spots[i].inner_cos = inner_cos;
	spots[i].radius = 0.25f;
	spots[i].density_scale = density;
	spots[i].t_near = 0.08f;
	spots[i].meta = 0xFFFFu;
	weights[i] = flux;
}

static void lt2_bake_volume_spots_build(void)
{
	float weights[256];
	int count = 0, i, k;
	int index;
	const struct xgpu_vulkan_lt2_light *still = NULL;
	int still_count;

	for (index = 0; bake.remaster && bake.glows_measured && index < bake.glow_count; index++)
	{
		uint32_t mat;
		float oc, ic, rg, dn;
		if (!glow_lit[index])
			continue;
		memcpy(&mat, &glow_list[index][11], sizeof(mat));
		if (lt2_bake_volume_spot_material(mat, &oc, &ic, &rg, &dn))
			lt2_bake_volume_spot_accum(bake.volume_spots, weights, &count,
				glow_list[index], glow_list[index] + 4, glow_list[index] + 8, glow_light[index],
				oc, ic, rg, dn);
	}
	for (index = 0; bake.remaster && bake.object_glows_measured && index < bake.object_glow_count; index++)
	{
		const float *one = object_glow_list[index];
		uint32_t word;
		float oc, ic, rg, dn, scale, rad[3];
		if (!(object_glow_drawn[index][3] > 0.0f))
			continue;
		memcpy(&word, one + 14, sizeof(word));
		if (!lt2_bake_volume_spot_material(word & 0xFFFFu, &oc, &ic, &rg, &dn))
			continue;
		scale = xgpu_vulkan_lt2_material_glow_light(word & 0xFFFFu) *
			xgpu_vulkan_lt2_material_emission_scale(word & 0xFFFFu);
		for (k = 0; k < 3; k++)
			rad[k] = object_glow_drawn[index][k] * scale;
		lt2_bake_volume_spot_accum(bake.volume_spots, weights, &count, one, one + 4, one + 8, rad,
			oc, ic, rg, dn);
	}
	for (i = 0; i < count; i++)
	{
		float w = weights[i];
		float ax = bake.volume_spots[i].axis[0], ay = bake.volume_spots[i].axis[1], az = bake.volume_spots[i].axis[2];
		float alen = sqrtf(ax * ax + ay * ay + az * az);
		float lum;
		if (!(w > 0.0f) || !(alen > 1.0e-6f))
			continue;
		ax /= alen; ay /= alen; az /= alen;
		bake.volume_spots[i].axis[0] = ax;
		bake.volume_spots[i].axis[1] = ay;
		bake.volume_spots[i].axis[2] = az;
		bake.volume_spots[i].pos[0] = bake.volume_spots[i].pos[0] / w + ax * 0.06f;
		bake.volume_spots[i].pos[1] = bake.volume_spots[i].pos[1] / w + ay * 0.06f;
		bake.volume_spots[i].pos[2] = bake.volume_spots[i].pos[2] / w + az * 0.06f;
		lum = 0.2126f * bake.volume_spots[i].color[0] + 0.7152f * bake.volume_spots[i].color[1] +
			0.0722f * bake.volume_spots[i].color[2];
		if (lum > 40.0f)
		{
			float s = 40.0f / lum;
			for (k = 0; k < 3; k++)
				bake.volume_spots[i].color[k] *= s;
		}
	}
	still_count = xgpu_vulkan_lt2_lights_still(&still);
	for (i = 0; i < still_count && count < 256; i++)
	{
		const struct xgpu_vulkan_lt2_light *l = &still[i];
		struct xgpu_vulkan_lt2_volume_spot *s;
		float lum, ocos, icos;
		int dual_lobe;

		if ((int)(l->axis[3] + 0.5f) != LT2_LIGHT_SPOT || !(l->colour[3] > 0.05f))
			continue;
		lum = 0.2126f * l->colour[0] + 0.7152f * l->colour[1] + 0.0722f * l->colour[2];
		if (!(lum > 0.05f))
			continue;
		s = &bake.volume_spots[count++];
		memset(s, 0, sizeof(*s));
		for (k = 0; k < 3; k++)
		{
			s->pos[k] = l->position[k];
			s->color[k] = l->colour[k];
			s->axis[k] = l->axis[k];
		}
		ocos = l->colour[3];
		icos = l->extent[3] > ocos ? l->extent[3] : (ocos + (1.0f - ocos) * 0.5f);
		/* Dual-lobe recessed cone fixtures (lt_fixture_cone_extract: wide ~78 deg cup spill
		 * in outer_cos paired with a collimated 22..45 deg core in inner_cos) replace Halo's
		 * hidden translucent cone meshes (b40_foglamp / b40_volumelight): collimate the air
		 * shaft to the inner beam core and calibrate clear-air aerosol scattering so sconces
		 * (b40_spotlight) and uplights (b40_foglight) draw luminous shadowed cones indoors. */
		dual_lobe = (ocos < 0.30f && icos > 0.70f);
		if (dual_lobe)
		{
			float vol_outer = icos - 0.035f;
			float dens;

			if (vol_outer < 0.70f)
				vol_outer = 0.70f;
			if (lum > 24.0f)
			{
				float cap = 24.0f / lum;

				for (k = 0; k < 3; k++)
					s->color[k] *= cap;
				lum = 24.0f;
			}
			s->outer_cos = vol_outer;
			s->inner_cos = 0.5f * (1.0f + vol_outer);
			s->range = l->position[3] > 0.0f ? (l->position[3] < 22.0f ? l->position[3] : 22.0f) : 18.0f;
			s->radius = l->extent[0] > 0.05f ? l->extent[0] : 0.10f;
			dens = 52.0f / sqrtf(lum > 1.0f ? lum : 1.0f);
			if (dens < 16.0f)
				dens = 16.0f;
			else if (dens > 34.0f)
				dens = 34.0f;
			s->density_scale = dens;
			s->t_near = 0.0f;
		}
		else
		{
			s->range = l->position[3] > 0.0f ? (l->position[3] < 48.0f ? l->position[3] : 48.0f) : 24.0f;
			s->outer_cos = ocos;
			s->inner_cos = icos;
			s->radius = l->extent[0] > 0.05f ? l->extent[0] : 0.12f;
			s->density_scale = 2.5f;
			s->t_near = 0.05f;
		}
		s->meta = 0xFFFFu;
	}
	bake.volume_spot_count = count;
	if (count > 0)
		host_logf(HOST_LOG_INFO, "vulkan: lt2 volume: %d static volumetric spotlight cones clustered", count);
}

int xgpu_vulkan_lt2_bake_volume_spots(const struct xgpu_vulkan_lt2_volume_spot **spots)
{
	if (spots)
		*spots = bake.volume_spot_count > 0 ? bake.volume_spots : NULL;
	return bake.present ? bake.volume_spot_count : 0;
}

/* the lamps' words made again from what they come from, their hash; then
each glow marked (word 11, after the hash: lt/lt2_bake_power.comp's, which
the bake does not read) */
struct lt2_merge_lamp
{
	float c0[3], e1[3], e2[3];
	float n[3];
	float rad[3];
	float area;
	float replaced;
	uint32_t kind_word;
	unsigned char alive;
};

struct lt2_merge_edge
{
	float a[3], b[3];
	float extra[3];
	uint32_t lamp;
	uint32_t next;
};

struct lt2_merge_cell
{
	int32_t x, y, z;
	uint32_t head;
};

static uint32_t lt2_merge_cell_hash(int32_t x, int32_t y, int32_t z)
{
	uint32_t h = (uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u ^ (uint32_t)z * 83492791u;

	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	h *= 0x846ca68bu;
	h ^= h >> 16;
	return h;
}

static int lt2_merge_quantize_mid(const float a[3], const float b[3], int32_t out[3])
{
	const float inv_cell = 160.0f; /* 6.25e-3 wu cell > 5.0e-3 wu endpoint eps */
	int k;

	for (k = 0; k < 3; k++)
	{
		float m = 0.5f * (a[k] + b[k]);

		if (!isfinite(m) || fabsf(m) > 1.0e5f)
			return 0;
		out[k] = (int32_t)floorf(m * inv_cell);
	}
	return 1;
}

static float lt2_merge_dist2(const float a[3], const float b[3])
{
	float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];

	return dx * dx + dy * dy + dz * dz;
}

static void lt2_merge_table_insert(struct lt2_merge_cell *table, uint32_t mask, struct lt2_merge_edge *edges,
	uint32_t edge_index, int32_t cx, int32_t cy, int32_t cz)
{
	uint32_t slot = lt2_merge_cell_hash(cx, cy, cz) & mask;

	for (;;)
	{
		if (table[slot].head == 0xFFFFFFFFu)
		{
			table[slot].x = cx;
			table[slot].y = cy;
			table[slot].z = cz;
			table[slot].head = edge_index;
			edges[edge_index].next = 0xFFFFFFFFu;
			return;
		}
		if (table[slot].x == cx && table[slot].y == cy && table[slot].z == cz)
		{
			edges[edge_index].next = table[slot].head;
			table[slot].head = edge_index;
			return;
		}
		slot = (slot + 1u) & mask;
	}
}

static uint32_t lt2_merge_table_find(const struct lt2_merge_cell *table, uint32_t mask, int32_t cx, int32_t cy,
	int32_t cz)
{
	uint32_t slot = lt2_merge_cell_hash(cx, cy, cz) & mask;

	for (;;)
	{
		if (table[slot].head == 0xFFFFFFFFu)
			return 0xFFFFFFFFu;
		if (table[slot].x == cx && table[slot].y == cy && table[slot].z == cz)
			return table[slot].head;
		slot = (slot + 1u) & mask;
	}
}

static int lt2_merge_compatible(const struct lt2_merge_lamp *a, const struct lt2_merge_lamp *b, int has_replaced)
{
	float nd;
	int c;

	if (a->kind_word != b->kind_word)
		return 0;
	nd = a->n[0] * b->n[0] + a->n[1] * b->n[1] + a->n[2] * b->n[2];
	if (nd < 0.996f)
		return 0;
	for (c = 0; c < 3; c++)
	{
		float ra = fabsf(a->rad[c]), rb = fabsf(b->rad[c]);
		float ref = ra > rb ? ra : rb;

		if (ref < 1.0e-4f)
			ref = 1.0e-4f;
		/* Texture-sampled glow triangles on the same light panel often vary by 2-15%;
		area-weighted averaging preserves exact total emitted flux (sum of area * rad). */
		if (fabsf(a->rad[c] - b->rad[c]) > 0.15f * ref)
			return 0;
	}
	if (has_replaced && fabsf(a->replaced - b->replaced) > 0.10f)
		return 0;
	return 1;
}

static void lt2_bake_lamps_merge_range(uint32_t first, uint32_t *count_io, float *replaced_io)
{
	const float eps = 5.0e-3f;
	const float eps2 = eps * eps;
	const float max_edge2 = LT2_BAKE_QUAD_MAX_EDGE * LT2_BAKE_QUAD_MAX_EDGE;
	uint32_t count = count_io ? *count_io : 0u;
	uint32_t max_edges, cap, mask, i, out, edge_count;
	struct lt2_merge_lamp *items = NULL;
	struct lt2_merge_edge *edges = NULL;
	struct lt2_merge_cell *table = NULL;
	unsigned char *touched = NULL;
	int has_replaced = replaced_io != NULL;
	int round;

	if (!bake.read)
		lt2_bake_settings();
	if (!bake.quad_merge || count < 2u)
		return;
	max_edges = count * 4u;
	cap = 64u;
	while (cap < max_edges * 2u)
		cap <<= 1;
	mask = cap - 1u;
	items = calloc(count, sizeof(*items));
	edges = malloc(sizeof(*edges) * max_edges);
	table = malloc(sizeof(*table) * cap);
	touched = calloc(count, 1);
	if (!items || !edges || !table || !touched)
	{
		free(items);
		free(edges);
		free(table);
		free(touched);
		return;
	}
	for (i = 0; i < count; i++)
	{
		uint32_t at = LT2_BAKE_LAMPS_AT + (first + i) * 16u;
		float cr[3], len;
		int k;

		for (k = 0; k < 3; k++)
		{
			items[i].c0[k] = lt2_bake_get(at + (uint32_t)k);
			items[i].e1[k] = lt2_bake_get(at + 4u + (uint32_t)k);
			items[i].e2[k] = lt2_bake_get(at + 8u + (uint32_t)k);
			items[i].rad[k] = lt2_bake_get(at + 12u + (uint32_t)k);
		}
		items[i].kind_word = lamp_words[at + 3u];
		items[i].area = lt2_bake_get(at + 7u);
		items[i].replaced = has_replaced ? replaced_io[i] : 0.0f;
		items[i].alive = 1;
		cr[0] = items[i].e1[1] * items[i].e2[2] - items[i].e1[2] * items[i].e2[1];
		cr[1] = items[i].e1[2] * items[i].e2[0] - items[i].e1[0] * items[i].e2[2];
		cr[2] = items[i].e1[0] * items[i].e2[1] - items[i].e1[1] * items[i].e2[0];
		len = sqrtf(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]);
		if (len > 1.0e-12f && isfinite(len))
		{
			items[i].n[0] = cr[0] / len;
			items[i].n[1] = cr[1] / len;
			items[i].n[2] = cr[2] / len;
		}
	}

	/* Pass A: coplanar triangle pairs sharing an opposite diagonal -> parallelogram quads */
	memset(table, 0xFF, sizeof(*table) * cap);
	edge_count = 0;
	for (i = 0; i < count; i++)
	{
		uint32_t base_kind = items[i].kind_word & LT2_BAKE_LAMP_BASE_MASK;
		float v[3][3];
		int e, k;

		if ((items[i].kind_word & (LT2_BAKE_LAMP_QUAD | LT2_BAKE_LAMP_ANIMATED)) != 0u)
			continue;
		if (base_kind != LT2_BAKE_LAMP_TRIANGLE && base_kind != LT2_BAKE_LAMP_FIXTURE)
			continue;
		if (items[i].n[0] * items[i].n[0] + items[i].n[1] * items[i].n[1] + items[i].n[2] * items[i].n[2] < 0.5f)
			continue;
		for (k = 0; k < 3; k++)
		{
			v[0][k] = items[i].c0[k];
			v[1][k] = items[i].c0[k] + items[i].e1[k];
			v[2][k] = items[i].c0[k] + items[i].e2[k];
		}
		for (e = 0; e < 3; e++)
		{
			int32_t q[3];
			int ia = e, ib = (e + 1) % 3, iw = (e + 2) % 3;

			if (!lt2_merge_quantize_mid(v[ia], v[ib], q))
				continue;
			for (k = 0; k < 3; k++)
			{
				edges[edge_count].a[k] = v[ia][k];
				edges[edge_count].b[k] = v[ib][k];
				edges[edge_count].extra[k] = v[iw][k];
			}
			edges[edge_count].lamp = i;
			lt2_merge_table_insert(table, mask, edges, edge_count, q[0], q[1], q[2]);
			edge_count++;
		}
	}

	for (i = 0; i < count; i++)
	{
		uint32_t base_kind = items[i].kind_word & LT2_BAKE_LAMP_BASE_MASK;
		uint32_t best_j = 0xFFFFFFFFu;
		float best_ortho = 2.0f;
		float best_c0[3], best_e1[3], best_e2[3];
		float v[3][3];
		int e, k;

		if (!items[i].alive || touched[i] ||
			(items[i].kind_word & (LT2_BAKE_LAMP_QUAD | LT2_BAKE_LAMP_ANIMATED)) != 0u)
			continue;
		if (base_kind != LT2_BAKE_LAMP_TRIANGLE && base_kind != LT2_BAKE_LAMP_FIXTURE)
			continue;
		if (items[i].n[0] * items[i].n[0] + items[i].n[1] * items[i].n[1] + items[i].n[2] * items[i].n[2] < 0.5f)
			continue;
		for (k = 0; k < 3; k++)
		{
			v[0][k] = items[i].c0[k];
			v[1][k] = items[i].c0[k] + items[i].e1[k];
			v[2][k] = items[i].c0[k] + items[i].e2[k];
		}
		for (e = 0; e < 3; e++)
		{
			const float *u = v[e], *vp = v[(e + 1) % 3], *w1 = v[(e + 2) % 3];
			int32_t q[3];
			int dx, dy, dz;

			if (!lt2_merge_quantize_mid(u, vp, q))
				continue;
			for (dx = -1; dx <= 1; dx++)
				for (dy = -1; dy <= 1; dy++)
					for (dz = -1; dz <= 1; dz++)
					{
						uint32_t ei = lt2_merge_table_find(table, mask, q[0] + dx, q[1] + dy, q[2] + dz);

						for (; ei != 0xFFFFFFFFu; ei = edges[ei].next)
						{
							uint32_t j = edges[ei].lamp;
							float diag_len, tol, err[3], qe1[3], qe2[3], l1_2, l2_2, ortho;

							if (j == i || !items[j].alive || touched[j])
								continue;
							if ((items[j].kind_word & LT2_BAKE_LAMP_QUAD) != 0u)
								continue;
							if (!lt2_merge_compatible(&items[i], &items[j], has_replaced))
								continue;
							if (lt2_merge_dist2(u, edges[ei].b) > eps2 || lt2_merge_dist2(vp, edges[ei].a) > eps2)
								continue;
							diag_len = sqrtf(lt2_merge_dist2(u, vp));
							tol = 0.025f * diag_len;
							if (tol < 2.0e-3f)
								tol = 2.0e-3f;
							for (k = 0; k < 3; k++)
								err[k] = (w1[k] + edges[ei].extra[k]) - (u[k] + vp[k]);
							if (err[0] * err[0] + err[1] * err[1] + err[2] * err[2] > tol * tol)
								continue;
							for (k = 0; k < 3; k++)
							{
								qe1[k] = u[k] - w1[k];
								qe2[k] = vp[k] - w1[k];
							}
							l1_2 = qe1[0] * qe1[0] + qe1[1] * qe1[1] + qe1[2] * qe1[2];
							l2_2 = qe2[0] * qe2[0] + qe2[1] * qe2[1] + qe2[2] * qe2[2];
							if (!(l1_2 > 1.0e-10f) || !(l2_2 > 1.0e-10f))
								continue;
							ortho = fabsf(qe1[0] * qe2[0] + qe1[1] * qe2[1] + qe1[2] * qe2[2]) / sqrtf(l1_2 * l2_2);
							if (ortho < best_ortho)
							{
								best_ortho = ortho;
								best_j = j;
								for (k = 0; k < 3; k++)
								{
									best_c0[k] = w1[k];
									best_e1[k] = qe1[k];
									best_e2[k] = qe2[k];
								}
							}
						}
					}
		}
		if (best_j != 0xFFFFFFFFu)
		{
			float cr[3], new_area, w_sum;

			cr[0] = best_e1[1] * best_e2[2] - best_e1[2] * best_e2[1];
			cr[1] = best_e1[2] * best_e2[0] - best_e1[0] * best_e2[2];
			cr[2] = best_e1[0] * best_e2[1] - best_e1[1] * best_e2[0];
			if (cr[0] * items[i].n[0] + cr[1] * items[i].n[1] + cr[2] * items[i].n[2] < 0.0f)
			{
				for (k = 0; k < 3; k++)
				{
					float tmp = best_e1[k];

					best_e1[k] = best_e2[k];
					best_e2[k] = tmp;
					cr[k] = -cr[k];
				}
			}
			new_area = sqrtf(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]);
			if (new_area > 1.0e-12f && isfinite(new_area))
			{
				w_sum = items[i].area + items[best_j].area;
				if (w_sum > 0.0f)
				{
					for (k = 0; k < 3; k++)
						items[i].rad[k] = (items[i].rad[k] * items[i].area + items[best_j].rad[k] * items[best_j].area) / w_sum;
					items[i].replaced = (items[i].replaced * items[i].area + items[best_j].replaced * items[best_j].area) / w_sum;
				}
				for (k = 0; k < 3; k++)
				{
					items[i].c0[k] = best_c0[k];
					items[i].e1[k] = best_e1[k];
					items[i].e2[k] = best_e2[k];
					items[i].n[k] = cr[k] / new_area;
				}
				items[i].area = new_area;
				items[i].kind_word |= LT2_BAKE_LAMP_QUAD;
				items[best_j].alive = 0;
				touched[i] = 1;
				touched[best_j] = 1;
			}
		}
	}

	/* Pass B: collinear-edge quad-strip chaining (capped at LT2_BAKE_QUAD_MAX_EDGE) */
	for (round = 0; round < 6; round++)
	{
		uint32_t round_merges = 0;

		memset(touched, 0, count);
		memset(table, 0xFF, sizeof(*table) * cap);
		edge_count = 0;
		for (i = 0; i < count; i++)
		{
			float p[4][3], into[4][3];
			int s, k;

			if (!items[i].alive || (items[i].kind_word & LT2_BAKE_LAMP_QUAD) == 0u)
				continue;
			for (k = 0; k < 3; k++)
			{
				p[0][k] = items[i].c0[k];
				p[1][k] = items[i].c0[k] + items[i].e1[k];
				p[2][k] = items[i].c0[k] + items[i].e1[k] + items[i].e2[k];
				p[3][k] = items[i].c0[k] + items[i].e2[k];
				into[0][k] = items[i].e2[k];
				into[1][k] = -items[i].e1[k];
				into[2][k] = -items[i].e2[k];
				into[3][k] = items[i].e1[k];
			}
			for (s = 0; s < 4; s++)
			{
				int32_t q[3];
				int sb = (s + 1) & 3;

				if (!lt2_merge_quantize_mid(p[s], p[sb], q))
					continue;
				for (k = 0; k < 3; k++)
				{
					edges[edge_count].a[k] = p[s][k];
					edges[edge_count].b[k] = p[sb][k];
					edges[edge_count].extra[k] = into[s][k];
				}
				edges[edge_count].lamp = i;
				lt2_merge_table_insert(table, mask, edges, edge_count, q[0], q[1], q[2]);
				edge_count++;
			}
		}
		if (!edge_count)
			break;
		for (i = 0; i < count; i++)
		{
			float p[4][3], into[4][3];
			int s, k, merged = 0;

			if (!items[i].alive || touched[i] || (items[i].kind_word & LT2_BAKE_LAMP_QUAD) == 0u)
				continue;
			for (k = 0; k < 3; k++)
			{
				p[0][k] = items[i].c0[k];
				p[1][k] = items[i].c0[k] + items[i].e1[k];
				p[2][k] = items[i].c0[k] + items[i].e1[k] + items[i].e2[k];
				p[3][k] = items[i].c0[k] + items[i].e2[k];
				into[0][k] = items[i].e2[k];
				into[1][k] = -items[i].e1[k];
				into[2][k] = -items[i].e2[k];
				into[3][k] = items[i].e1[k];
			}
			for (s = 0; s < 4 && !merged; s++)
			{
				const float *a1 = p[s], *b1 = p[(s + 1) & 3], *into1 = into[s];
				float len1 = sqrtf(into1[0] * into1[0] + into1[1] * into1[1] + into1[2] * into1[2]);
				int32_t q[3];
				int dx, dy, dz;

				if (!(len1 > 1.0e-6f) || !lt2_merge_quantize_mid(a1, b1, q))
					continue;
				for (dx = -1; dx <= 1 && !merged; dx++)
					for (dy = -1; dy <= 1 && !merged; dy++)
						for (dz = -1; dz <= 1 && !merged; dz++)
						{
							uint32_t ei = lt2_merge_table_find(table, mask, q[0] + dx, q[1] + dy, q[2] + dz);

							for (; ei != 0xFFFFFFFFu && !merged; ei = edges[ei].next)
							{
								uint32_t j = edges[ei].lamp;
								const float *into2 = edges[ei].extra;
								float len2, cos_in, nc0[3], ne1[3], ne2[3], l1_2, l2_2, cr[3], new_area, w_sum;

								if (j == i || !items[j].alive || touched[j])
									continue;
								if (!lt2_merge_compatible(&items[i], &items[j], has_replaced))
									continue;
								if (lt2_merge_dist2(a1, edges[ei].b) > eps2 || lt2_merge_dist2(b1, edges[ei].a) > eps2)
									continue;
								len2 = sqrtf(into2[0] * into2[0] + into2[1] * into2[1] + into2[2] * into2[2]);
								if (!(len2 > 1.0e-6f))
									continue;
								cos_in = (into1[0] * into2[0] + into1[1] * into2[1] + into1[2] * into2[2]) / (len1 * len2);
								if (cos_in > -0.995f)
									continue;
								for (k = 0; k < 3; k++)
								{
									nc0[k] = a1[k] + into1[k];
									ne1[k] = into2[k] - into1[k];
									ne2[k] = b1[k] - a1[k];
								}
								l1_2 = ne1[0] * ne1[0] + ne1[1] * ne1[1] + ne1[2] * ne1[2];
								l2_2 = ne2[0] * ne2[0] + ne2[1] * ne2[1] + ne2[2] * ne2[2];
								if (l1_2 > max_edge2 || l2_2 > max_edge2)
									continue;
								cr[0] = ne1[1] * ne2[2] - ne1[2] * ne2[1];
								cr[1] = ne1[2] * ne2[0] - ne1[0] * ne2[2];
								cr[2] = ne1[0] * ne2[1] - ne1[1] * ne2[0];
								if (cr[0] * items[i].n[0] + cr[1] * items[i].n[1] + cr[2] * items[i].n[2] < 0.0f)
								{
									for (k = 0; k < 3; k++)
									{
										float tmp = ne1[k];

										ne1[k] = ne2[k];
										ne2[k] = tmp;
										cr[k] = -cr[k];
									}
								}
								new_area = sqrtf(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]);
								if (!(new_area > 1.0e-12f) || !isfinite(new_area))
									continue;
								w_sum = items[i].area + items[j].area;
								if (w_sum > 0.0f)
								{
									for (k = 0; k < 3; k++)
										items[i].rad[k] = (items[i].rad[k] * items[i].area + items[j].rad[k] * items[j].area) / w_sum;
									items[i].replaced = (items[i].replaced * items[i].area + items[j].replaced * items[j].area) / w_sum;
								}
								for (k = 0; k < 3; k++)
								{
									items[i].c0[k] = nc0[k];
									items[i].e1[k] = ne1[k];
									items[i].e2[k] = ne2[k];
									items[i].n[k] = cr[k] / new_area;
								}
								items[i].area = new_area;
								items[j].alive = 0;
								touched[i] = 1;
								touched[j] = 1;
								round_merges++;
								merged = 1;
							}
						}
			}
		}
		if (!round_merges)
			break;
	}

	out = 0;
	for (i = 0; i < count; i++)
	{
		uint32_t at;
		float power;
		int k;

		if (!items[i].alive)
			continue;
		at = LT2_BAKE_LAMPS_AT + (first + out) * 16u;
		power = lt2_bake_luminance(items[i].rad) * items[i].area * 3.14159265f;
		for (k = 0; k < 3; k++)
		{
			lt2_bake_put(at + (uint32_t)k, items[i].c0[k]);
			lt2_bake_put(at + 4u + (uint32_t)k, items[i].e1[k]);
			lt2_bake_put(at + 8u + (uint32_t)k, items[i].e2[k]);
			lt2_bake_put(at + 12u + (uint32_t)k, items[i].rad[k]);
		}
		lamp_words[at + 3u] = items[i].kind_word;
		lt2_bake_put(at + 7u, items[i].area);
		lt2_bake_put(at + 11u, 0.0f);
		lt2_bake_put(at + 15u, power);
		if (has_replaced)
			replaced_io[out] = items[i].replaced;
		out++;
	}
	if (has_replaced && out < count)
		memset(replaced_io + out, 0, sizeof(float) * (size_t)(count - out));
	*count_io = out;
	free(items);
	free(edges);
	free(table);
	free(touched);
}

/* ---------- Conty & Kulla (2018) SAOH Light BVH (64-byte cache-line nodes) */

#define LT2_LAMP_BVH_MAGIC 0x4C425648u
#define LT2_LAMP_BVH_HEADER 16u
#define LT2_LAMP_BVH_NODE_WORDS 8u
#define LT2_LAMP_BVH_BINS 12
#define LT2_LAMP_BVH_PI 3.14159265358979323846f

struct lt2_bvh_cone
{
	float axis[3];
	float theta_o;
	float theta_e;
	int omni;
};

struct lt2_bvh_leaf
{
	float bmin[3], bmax[3], centroid[3];
	struct lt2_bvh_cone cone;
	float flux;
	uint32_t lamp;
};

struct lt2_bvh_bounds
{
	float bmin[3], bmax[3];
	struct lt2_bvh_cone cone;
	float flux;
	uint32_t count;
};

static void lt2_bvh_bounds_empty(struct lt2_bvh_bounds *b)
{
	b->bmin[0] = b->bmin[1] = b->bmin[2] = 1.0e30f;
	b->bmax[0] = b->bmax[1] = b->bmax[2] = -1.0e30f;
	b->cone.axis[0] = 0.0f;
	b->cone.axis[1] = 0.0f;
	b->cone.axis[2] = 1.0f;
	b->cone.theta_o = 0.0f;
	b->cone.theta_e = 0.0f;
	b->cone.omni = 0;
	b->flux = 0.0f;
	b->count = 0u;
}

static struct lt2_bvh_cone lt2_bvh_cone_union(struct lt2_bvh_cone a, float fa, struct lt2_bvh_cone b, float fb)
{
	struct lt2_bvh_cone out;
	float dot_ab, theta_d, theta_o, theta_r, ox, oy, oz, olen;

	if (!(fa > 0.0f))
		return b;
	if (!(fb > 0.0f))
		return a;
	out.theta_e = a.theta_e > b.theta_e ? a.theta_e : b.theta_e;
	if (a.omni || b.omni || a.theta_o >= LT2_LAMP_BVH_PI - 1.0e-4f || b.theta_o >= LT2_LAMP_BVH_PI - 1.0e-4f)
	{
		out.axis[0] = 0.0f;
		out.axis[1] = 0.0f;
		out.axis[2] = 1.0f;
		out.theta_o = LT2_LAMP_BVH_PI;
		out.theta_e = LT2_LAMP_BVH_PI;
		out.omni = 1;
		return out;
	}
	if (b.theta_o > a.theta_o)
	{
		struct lt2_bvh_cone tmp = a;

		a = b;
		b = tmp;
	}
	dot_ab = a.axis[0] * b.axis[0] + a.axis[1] * b.axis[1] + a.axis[2] * b.axis[2];
	if (dot_ab > 1.0f)
		dot_ab = 1.0f;
	else if (dot_ab < -1.0f)
		dot_ab = -1.0f;
	theta_d = acosf(dot_ab);
	if (fminf(theta_d + b.theta_o, LT2_LAMP_BVH_PI) <= a.theta_o + 1.0e-5f)
	{
		out.axis[0] = a.axis[0];
		out.axis[1] = a.axis[1];
		out.axis[2] = a.axis[2];
		out.theta_o = a.theta_o;
		out.omni = 0;
		return out;
	}
	theta_o = 0.5f * (a.theta_o + theta_d + b.theta_o);
	if (theta_o >= LT2_LAMP_BVH_PI - 1.0e-4f)
	{
		out.axis[0] = 0.0f;
		out.axis[1] = 0.0f;
		out.axis[2] = 1.0f;
		out.theta_o = LT2_LAMP_BVH_PI;
		out.theta_e = LT2_LAMP_BVH_PI;
		out.omni = 1;
		return out;
	}
	theta_r = theta_o - a.theta_o;
	ox = b.axis[0] - a.axis[0] * dot_ab;
	oy = b.axis[1] - a.axis[1] * dot_ab;
	oz = b.axis[2] - a.axis[2] * dot_ab;
	olen = sqrtf(ox * ox + oy * oy + oz * oz);
	if (olen > 1.0e-6f)
	{
		float c = cosf(theta_r), s = sinf(theta_r) / olen, nlen;

		out.axis[0] = a.axis[0] * c + ox * s;
		out.axis[1] = a.axis[1] * c + oy * s;
		out.axis[2] = a.axis[2] * c + oz * s;
		nlen = sqrtf(out.axis[0] * out.axis[0] + out.axis[1] * out.axis[1] + out.axis[2] * out.axis[2]);
		if (nlen > 1.0e-6f)
		{
			out.axis[0] /= nlen;
			out.axis[1] /= nlen;
			out.axis[2] /= nlen;
		}
	}
	else
	{
		float ux = fabsf(a.axis[0]) < 0.9f ? 1.0f : 0.0f;
		float uy = fabsf(a.axis[0]) < 0.9f ? 0.0f : 1.0f;
		float px = a.axis[1] * 0.0f - a.axis[2] * uy;
		float py = a.axis[2] * ux - a.axis[0] * 0.0f;
		float pz = a.axis[0] * uy - a.axis[1] * ux;
		float plen = sqrtf(px * px + py * py + pz * pz);
		float c = cosf(theta_r), s = plen > 1.0e-6f ? sinf(theta_r) / plen : 0.0f;

		out.axis[0] = a.axis[0] * c + px * s;
		out.axis[1] = a.axis[1] * c + py * s;
		out.axis[2] = a.axis[2] * c + pz * s;
	}
	out.theta_o = theta_o;
	out.omni = 0;
	return out;
}

static void lt2_bvh_bounds_add(struct lt2_bvh_bounds *b, const struct lt2_bvh_leaf *leaf)
{
	int k;

	for (k = 0; k < 3; k++)
	{
		if (leaf->bmin[k] < b->bmin[k])
			b->bmin[k] = leaf->bmin[k];
		if (leaf->bmax[k] > b->bmax[k])
			b->bmax[k] = leaf->bmax[k];
	}
	b->cone = lt2_bvh_cone_union(b->cone, b->flux, leaf->cone, leaf->flux);
	b->flux += leaf->flux;
	b->count++;
}

static void lt2_bvh_bounds_merge(struct lt2_bvh_bounds *dst, const struct lt2_bvh_bounds *src)
{
	int k;

	if (!src->count)
		return;
	for (k = 0; k < 3; k++)
	{
		if (src->bmin[k] < dst->bmin[k])
			dst->bmin[k] = src->bmin[k];
		if (src->bmax[k] > dst->bmax[k])
			dst->bmax[k] = src->bmax[k];
	}
	dst->cone = lt2_bvh_cone_union(dst->cone, dst->flux, src->cone, src->flux);
	dst->flux += src->flux;
	dst->count += src->count;
}

static float lt2_bvh_saoh_cost(const struct lt2_bvh_bounds *b)
{
	float ex, ey, ez, area, m_omega;

	if (!b->count || !(b->flux > 0.0f))
		return 0.0f;
	ex = fmaxf(b->bmax[0] - b->bmin[0], 0.0f);
	ey = fmaxf(b->bmax[1] - b->bmin[1], 0.0f);
	ez = fmaxf(b->bmax[2] - b->bmin[2], 0.0f);
	area = 2.0f * (ex * ey + ey * ez + ez * ex) + 1.0e-3f;
	if (b->cone.omni || b->cone.theta_o >= LT2_LAMP_BVH_PI - 1.0e-4f)
		m_omega = 4.0f * LT2_LAMP_BVH_PI;
	else
	{
		float to = b->cone.theta_o;
		float tw = fminf(to + b->cone.theta_e, LT2_LAMP_BVH_PI);
		float sto = sinf(to), cto = cosf(to);

		m_omega = 2.0f * LT2_LAMP_BVH_PI * (1.0f - cto) +
			0.5f * LT2_LAMP_BVH_PI * (2.0f * tw * sto - cosf(to - 2.0f * tw) - 2.0f * to * sto + cto);
		if (!(m_omega > 1.0e-4f))
			m_omega = 1.0e-4f;
	}
	return b->flux * area * m_omega;
}

static void lt2_bvh_put_f(uint32_t *words, uint32_t at, float v)
{
	memcpy(words + at, &v, sizeof(v));
}

static uint32_t lt2_bvh_pack_snorm2x16(float x, float y)
{
	float cx = x < -1.0f ? -1.0f : (x > 1.0f ? 1.0f : x);
	float cy = y < -1.0f ? -1.0f : (y > 1.0f ? 1.0f : y);
	int32_t ix = (int32_t)(cx * 32767.0f + (cx >= 0.0f ? 0.5f : -0.5f));
	int32_t iy = (int32_t)(cy * 32767.0f + (cy >= 0.0f ? 0.5f : -0.5f));

	return ((uint32_t)(uint16_t)(int16_t)ix) | (((uint32_t)(uint16_t)(int16_t)iy) << 16u);
}

static uint32_t lt2_bvh_oct_encode(const float a[3])
{
	float l1 = fabsf(a[0]) + fabsf(a[1]) + fabsf(a[2]);
	float x = l1 > 1.0e-12f ? a[0] / l1 : 0.0f;
	float y = l1 > 1.0e-12f ? a[1] / l1 : 0.0f;

	if (a[2] < 0.0f)
	{
		float ox = (1.0f - fabsf(y)) * (x >= 0.0f ? 1.0f : -1.0f);
		float oy = (1.0f - fabsf(x)) * (y >= 0.0f ? 1.0f : -1.0f);

		x = ox;
		y = oy;
	}
	return lt2_bvh_pack_snorm2x16(x, y);
}

static uint16_t lt2_bvh_f32_to_f16_ceil(float x)
{
	uint32_t bits, mant;
	int exp;

	if (!(x > 0.0f))
		return 0u;
	if (x >= 65504.0f)
		return 0x7BFFu;
	memcpy(&bits, &x, sizeof(bits));
	exp = (int)((bits >> 23u) & 0xFFu) - 127;
	mant = bits & 0x7FFFFFu;
	if (exp >= -14)
	{
		uint32_t h_exp = (uint32_t)(exp + 15);
		uint32_t h_mant = mant >> 13u;

		if ((mant & 0x1FFFu) != 0u)
		{
			h_mant++;
			if (h_mant >= 0x400u)
			{
				h_mant = 0u;
				h_exp++;
			}
		}
		if (h_exp >= 31u)
			return 0x7BFFu;
		return (uint16_t)((h_exp << 10u) | h_mant);
	}
	if (exp < -24)
		return 0x0001u;
	{
		uint32_t rshift = (uint32_t)(-1 - exp);
		uint32_t full_mant = 0x800000u | mant;
		uint32_t h_mant = full_mant >> rshift;
		uint32_t rem_mask = (1u << rshift) - 1u;

		if ((full_mant & rem_mask) != 0u)
			h_mant++;
		return (uint16_t)h_mant;
	}
}

static uint32_t lt2_bvh_build_recursive(const struct lt2_bvh_leaf *leaves, uint32_t *order,
	uint32_t start, uint32_t end, uint32_t *out_words, uint32_t *out_extents, uint32_t *node_cursor)
{
	struct lt2_bvh_bounds whole;
	uint32_t node_idx = (*node_cursor)++;
	uint32_t base = LT2_LAMP_BVH_HEADER + node_idx * LT2_LAMP_BVH_NODE_WORDS;
	uint32_t n = end - start, i;
	float cx, cy, cz, ex, ey, ez, radius;
	int is_omni;

	lt2_bvh_bounds_empty(&whole);
	for (i = start; i < end; i++)
		lt2_bvh_bounds_add(&whole, &leaves[order[i]]);

	/* Compact 32-byte (8-word) L1-friendly node layout (kept ABI-compatible with lt2_reflect.glsl):
	   w0..w3: bounding sphere (center.xyz, radius)
	   w4:     total flux
	   w5:     octahedral-encoded emission cone axis (snorm2x16)
	   w6:     packed (sin(theta_o), cos(theta_e)) (snorm2x16)
	   w7:     bit 31 = is_leaf, bit 30 = omni; leaf: lamp index [0..29]; internal: left [0..14] | right [15..29]
	   Tight AABB half-extents (conservative fp16 round-up) are stored in a parallel 2-word/node table at header[7]. */
	cx = 0.5f * (whole.bmin[0] + whole.bmax[0]);
	cy = 0.5f * (whole.bmin[1] + whole.bmax[1]);
	cz = 0.5f * (whole.bmin[2] + whole.bmax[2]);
	ex = fmaxf(whole.bmax[0] - cx, cx - whole.bmin[0]);
	ey = fmaxf(whole.bmax[1] - cy, cy - whole.bmin[1]);
	ez = fmaxf(whole.bmax[2] - cz, cz - whole.bmin[2]);
	if (!(ex > 0.0f))
		ex = 0.0f;
	if (!(ey > 0.0f))
		ey = 0.0f;
	if (!(ez > 0.0f))
		ez = 0.0f;
	radius = sqrtf(ex * ex + ey * ey + ez * ez);
	is_omni = whole.cone.omni ||
		whole.cone.theta_o >= 0.5f * LT2_LAMP_BVH_PI - 1.0e-4f ||
		whole.cone.theta_o + whole.cone.theta_e >= LT2_LAMP_BVH_PI - 1.0e-4f;
	lt2_bvh_put_f(out_words, base + 0u, cx);
	lt2_bvh_put_f(out_words, base + 1u, cy);
	lt2_bvh_put_f(out_words, base + 2u, cz);
	lt2_bvh_put_f(out_words, base + 3u, radius);
	lt2_bvh_put_f(out_words, base + 4u, whole.flux);
	out_words[base + 5u] = lt2_bvh_oct_encode(whole.cone.axis);
	out_words[base + 6u] = lt2_bvh_pack_snorm2x16(
		is_omni ? 1.0f : sinf(whole.cone.theta_o),
		is_omni ? -1.0f : cosf(whole.cone.theta_e));
	if (out_extents)
	{
		uint32_t hx = (uint32_t)lt2_bvh_f32_to_f16_ceil(ex);
		uint32_t hy = (uint32_t)lt2_bvh_f32_to_f16_ceil(ey);
		uint32_t hz = (uint32_t)lt2_bvh_f32_to_f16_ceil(ez);

		out_extents[node_idx * 2u + 0u] = hx | (hy << 16u);
		out_extents[node_idx * 2u + 1u] = hz;
	}

	if (n == 1u)
	{
		out_words[base + 7u] = 0x80000000u | (is_omni ? 0x40000000u : 0u) |
			(leaves[order[start]].lamp & 0x3FFFFFFFu);
		return node_idx;
	}

	{
		float cmin[3] = { 1.0e30f, 1.0e30f, 1.0e30f };
		float cmax[3] = { -1.0e30f, -1.0e30f, -1.0e30f };
		float best_cost = 1.0e38f;
		int best_axis = -1, best_split = -1, axis;
		uint32_t mid = start + n / 2u;

		for (i = start; i < end; i++)
		{
			const float *c = leaves[order[i]].centroid;
			int k;

			for (k = 0; k < 3; k++)
			{
				if (c[k] < cmin[k])
					cmin[k] = c[k];
				if (c[k] > cmax[k])
					cmax[k] = c[k];
			}
		}
		for (axis = 0; axis < 3; axis++)
		{
			float span = cmax[axis] - cmin[axis];
			struct lt2_bvh_bounds bins[LT2_LAMP_BVH_BINS];
			struct lt2_bvh_bounds prefix[LT2_LAMP_BVH_BINS - 1];
			struct lt2_bvh_bounds suffix;
			float inv_span;
			int b;

			if (!(span > 1.0e-4f))
				continue;
			inv_span = (float)LT2_LAMP_BVH_BINS / span;
			for (b = 0; b < LT2_LAMP_BVH_BINS; b++)
				lt2_bvh_bounds_empty(&bins[b]);
			for (i = start; i < end; i++)
			{
				int bi = (int)((leaves[order[i]].centroid[axis] - cmin[axis]) * inv_span);

				if (bi < 0)
					bi = 0;
				else if (bi >= LT2_LAMP_BVH_BINS)
					bi = LT2_LAMP_BVH_BINS - 1;
				lt2_bvh_bounds_add(&bins[bi], &leaves[order[i]]);
			}
			lt2_bvh_bounds_empty(&suffix);
			for (b = 0; b < LT2_LAMP_BVH_BINS - 1; b++)
			{
				if (b == 0)
					prefix[b] = bins[0];
				else
				{
					prefix[b] = prefix[b - 1];
					lt2_bvh_bounds_merge(&prefix[b], &bins[b]);
				}
			}
			for (b = LT2_LAMP_BVH_BINS - 1; b >= 1; b--)
			{
				float cost;

				lt2_bvh_bounds_merge(&suffix, &bins[b]);
				if (!prefix[b - 1].count || !suffix.count)
					continue;
				cost = lt2_bvh_saoh_cost(&prefix[b - 1]) + lt2_bvh_saoh_cost(&suffix);
				if (cost < best_cost)
				{
					best_cost = cost;
					best_axis = axis;
					best_split = b;
				}
			}
		}
		if (best_axis >= 0)
		{
			float span = cmax[best_axis] - cmin[best_axis];
			float inv_span = (float)LT2_LAMP_BVH_BINS / span;
			uint32_t lo = start, hi = end;

			while (lo < hi)
			{
				int bi = (int)((leaves[order[lo]].centroid[best_axis] - cmin[best_axis]) * inv_span);

				if (bi < 0)
					bi = 0;
				else if (bi >= LT2_LAMP_BVH_BINS)
					bi = LT2_LAMP_BVH_BINS - 1;
				if (bi < best_split)
					lo++;
				else
				{
					uint32_t tmp = order[lo];

					hi--;
					order[lo] = order[hi];
					order[hi] = tmp;
				}
			}
			if (lo > start && lo < end)
				mid = lo;
		}
		{
			uint32_t left = lt2_bvh_build_recursive(leaves, order, start, mid, out_words, out_extents, node_cursor);
			uint32_t right = lt2_bvh_build_recursive(leaves, order, mid, end, out_words, out_extents, node_cursor);

			out_words[base + 7u] = (is_omni ? 0x40000000u : 0u) |
				(left & 0x7FFFu) | ((right & 0x7FFFu) << 15u);
		}
	}
	return node_idx;
}

static uint64_t lt2_bvh_assign_subtrees(uint32_t *out_words, uint32_t node_idx, int depth,
	uint32_t *next_sid, int cur_sid, uint32_t node_masks_at, uint8_t *lamp_sids, uint32_t lamp_count)
{
	uint32_t base = LT2_LAMP_BVH_HEADER + node_idx * LT2_LAMP_BVH_NODE_WORDS;
	uint32_t meta = out_words[base + 7u];
	int is_leaf = (meta & 0x80000000u) != 0u;
	uint64_t mask;

	if (cur_sid < 0 && (depth >= 6 || is_leaf))
	{
		cur_sid = (int)(*next_sid < 63u ? (*next_sid)++ : 63u);
	}
	if (is_leaf)
	{
		uint32_t lamp = meta & 0x3FFFFFFFu;
		uint32_t sid = (uint32_t)(cur_sid >= 0 ? cur_sid : 0);

		if (lamp < lamp_count)
			lamp_sids[lamp] = (uint8_t)sid;
		mask = (uint64_t)1u << sid;
	}
	else
	{
		uint32_t left = meta & 0x7FFFu;
		uint32_t right = (meta >> 15u) & 0x7FFFu;
		uint64_t ml = lt2_bvh_assign_subtrees(out_words, left, depth + 1, next_sid, cur_sid,
			node_masks_at, lamp_sids, lamp_count);
		uint64_t mr = lt2_bvh_assign_subtrees(out_words, right, depth + 1, next_sid, cur_sid,
			node_masks_at, lamp_sids, lamp_count);

		mask = ml | mr;
	}
	out_words[node_masks_at + node_idx * 2u + 0u] = (uint32_t)(mask & 0xFFFFFFFFu);
	out_words[node_masks_at + node_idx * 2u + 1u] = (uint32_t)(mask >> 32u);
	return mask;
}

static void lt2_bvh_assign_cluster_masks(uint32_t *out_words, uint32_t node_idx,
	uint32_t cluster_masks_at, const uint32_t (*lamp_cmasks)[PT_PVS_MASK_WORDS],
	uint32_t lamp_count, uint32_t out_mask[PT_PVS_MASK_WORDS])
{
	uint32_t base = LT2_LAMP_BVH_HEADER + node_idx * LT2_LAMP_BVH_NODE_WORDS;
	uint32_t meta = out_words[base + 7u];
	int is_leaf = (meta & 0x80000000u) != 0u;
	uint32_t w;

	if (is_leaf)
	{
		uint32_t lamp = meta & 0x3FFFFFFFu;

		if (lamp < lamp_count)
		{
			for (w = 0u; w < PT_PVS_MASK_WORDS; w++)
				out_mask[w] = lamp_cmasks[lamp][w];
		}
		else
		{
			for (w = 0u; w < PT_PVS_MASK_WORDS; w++)
				out_mask[w] = 0xFFFFFFFFu;
		}
	}
	else
	{
		uint32_t left = meta & 0x7FFFu;
		uint32_t right = (meta >> 15u) & 0x7FFFu;
		uint32_t ml[PT_PVS_MASK_WORDS], mr[PT_PVS_MASK_WORDS];

		lt2_bvh_assign_cluster_masks(out_words, left, cluster_masks_at, lamp_cmasks, lamp_count, ml);
		lt2_bvh_assign_cluster_masks(out_words, right, cluster_masks_at, lamp_cmasks, lamp_count, mr);
		for (w = 0u; w < PT_PVS_MASK_WORDS; w++)
			out_mask[w] = ml[w] | mr[w];
	}
	for (w = 0u; w < PT_PVS_MASK_WORDS; w++)
		out_words[cluster_masks_at + node_idx * PT_PVS_MASK_WORDS + w] = out_mask[w];
}

static void lt2_bake_lamp_bvh_build(void)
{
	const struct xgpu_vulkan_lt2_light *still_lights = NULL;
	int still_count = xgpu_vulkan_lt2_lights_still(&still_lights);
	uint32_t count = bake.lamp_count;
	uint32_t max_nodes = count > 0u ? (2u * count - 1u) : 0u;
	uint32_t lamp_sub_words = (count + 3u) / 4u;
	uint32_t need_words = LT2_LAMP_BVH_HEADER + max_nodes * LT2_LAMP_BVH_NODE_WORDS +
		max_nodes * 2u + lamp_sub_words + max_nodes * 2u + max_nodes * PT_PVS_MASK_WORDS;
	struct lt2_bvh_leaf *leaves = NULL;
	uint32_t *order = NULL;
	uint32_t *node_extents = NULL;
	uint32_t (*lamp_cmasks)[PT_PVS_MASK_WORDS] = NULL;
	int pvs_ready = pt_cluster_pvs_ready();
	uint32_t active = 0u, k, node_cursor = 0u, pvs_matched = 0u;
	uint32_t probe_stride = count > 8u ? (count / 8u) : 1u;

	while (still_count > 0 && still_lights->axis[3] == LT2_LIGHT_SUN)
	{
		still_lights++;
		still_count--;
	}
	if (need_words > bake.lamp_bvh_room)
	{
		uint32_t *grown = realloc(bake.lamp_bvh_words, (size_t)need_words * sizeof(uint32_t));

		if (!grown)
			return;
		bake.lamp_bvh_words = grown;
		bake.lamp_bvh_room = need_words;
	}
	memset(bake.lamp_bvh_words, 0, sizeof(uint32_t) * LT2_LAMP_BVH_HEADER);
	bake.lamp_bvh_words[0] = LT2_LAMP_BVH_MAGIC;
	bake.lamp_bvh_words[1] = count;
	bake.lamp_bvh_words[2] = 0u;
	bake.lamp_bvh_words[3] = 0u;
	bake.lamp_bvh_nodes = 0u;
	bake.lamp_bvh_used = LT2_LAMP_BVH_HEADER;
	bake.lamp_bvh_uploaded = 0;
	bake.lamp_bvh_pvs_gen = pt_cluster_pvs_generation();
	bake.lamp_bvh_pvs_matched = 0;
	bake.lamp_bvh_probe_count = 0u;

	if (!count || max_nodes > 32767u)
		return;
	leaves = malloc((size_t)count * sizeof(*leaves));
	order = malloc((size_t)count * sizeof(*order));
	node_extents = malloc((size_t)max_nodes * 2u * sizeof(uint32_t));
	if (!leaves || !order)
	{
		free(node_extents);
		free(leaves);
		free(order);
		return;
	}
	if (pvs_ready)
	{
		lamp_cmasks = malloc((size_t)count * sizeof(*lamp_cmasks));
		if (lamp_cmasks)
			memset(lamp_cmasks, 0xFF, (size_t)count * sizeof(*lamp_cmasks));
	}
	for (k = 0u; k < count; k++)
	{
		uint32_t at = LT2_BAKE_LAMPS_AT + k * 16u;
		uint32_t kind_word = lamp_words[at + 3u];
		uint32_t kind = kind_word & ((1u << LT2_BAKE_LAMP_KIND_BITS) - 1u);
		uint32_t base_kind = kind & LT2_BAKE_LAMP_BASE_MASK;
		int is_quad = (kind & LT2_BAKE_LAMP_QUAD) != 0u;
		float power = lt2_bake_get(at + 15u);
		struct lt2_bvh_leaf leaf;
		float probe_pos[3];
		int c;

		if (!(power > 0.0f) || !isfinite(power))
			continue;
		memset(&leaf, 0, sizeof(leaf));
		leaf.flux = power;
		leaf.lamp = k;
		if (base_kind == LT2_BAKE_LAMP_TRIANGLE || base_kind == LT2_BAKE_LAMP_FIXTURE)
		{
			float p0[3], e1[3], e2[3], p1[3], p2[3], p3[3], lit[3], nlen;
			float center_scale = is_quad ? 0.5f : (1.0f / 3.0f);

			for (c = 0; c < 3; c++)
			{
				p0[c] = lt2_bake_get(at + (uint32_t)c);
				e1[c] = lt2_bake_get(at + 4u + (uint32_t)c);
				e2[c] = lt2_bake_get(at + 8u + (uint32_t)c);
				p1[c] = p0[c] + e1[c];
				p2[c] = p0[c] + e2[c];
				p3[c] = p0[c] + e1[c] + e2[c];
				probe_pos[c] = p0[c] + center_scale * (e1[c] + e2[c]);
				leaf.bmin[c] = fminf(p0[c], fminf(p1[c], p2[c]));
				leaf.bmax[c] = fmaxf(p0[c], fmaxf(p1[c], p2[c]));
				if (is_quad)
				{
					leaf.bmin[c] = fminf(leaf.bmin[c], p3[c]);
					leaf.bmax[c] = fmaxf(leaf.bmax[c], p3[c]);
				}
			}
			lit[0] = e1[1] * e2[2] - e1[2] * e2[1];
			lit[1] = e1[2] * e2[0] - e1[0] * e2[2];
			lit[2] = e1[0] * e2[1] - e1[1] * e2[0];
			nlen = sqrtf(lit[0] * lit[0] + lit[1] * lit[1] + lit[2] * lit[2]);
			if (nlen > 1.0e-12f)
			{
				leaf.cone.axis[0] = lit[0] / nlen;
				leaf.cone.axis[1] = lit[1] / nlen;
				leaf.cone.axis[2] = lit[2] / nlen;
				leaf.cone.theta_o = 0.0f;
				leaf.cone.theta_e = 0.5f * LT2_LAMP_BVH_PI;
				leaf.cone.omni = 0;
				if (base_kind == LT2_BAKE_LAMP_FIXTURE)
				{
					float lift = (float)(kind_word >> LT2_BAKE_LAMP_KIND_BITS) * LT2_BAKE_LAMP_LIFT_UNIT + 0.08f;

					for (c = 0; c < 3; c++)
					{
						float back = -leaf.cone.axis[c] * lift;

						if (back < 0.0f)
							leaf.bmin[c] += back;
						else
							leaf.bmax[c] += back;
					}
					/* Fixtures only illuminate their own mount (~lift + 0.06 wu) before fading to zero;
					   scale their far-field BVH flux so recessed trim fixtures don't starve real room spotlights. */
					leaf.flux *= 0.25f;
					leaf.cone.theta_e = 0.5f * LT2_LAMP_BVH_PI + 0.25f;
				}
			}
			else
			{
				leaf.cone.axis[2] = 1.0f;
				leaf.cone.theta_o = LT2_LAMP_BVH_PI;
				leaf.cone.theta_e = LT2_LAMP_BVH_PI;
				leaf.cone.omni = 1;
			}
		}
		else
		{
			uint32_t which = lamp_words[at + 4u];
			const struct xgpu_vulkan_lt2_light *l;
			int shape;
			float rad;

			if (!still_lights || which >= (uint32_t)still_count)
				continue;
			l = &still_lights[which];
			shape = (int)(l->axis[3] + 0.5f);
			rad = fmaxf(l->extent[0], 0.05f);
			for (c = 0; c < 3; c++)
			{
				float pad = rad;

				if (shape == LT2_LIGHT_LINE)
					pad += fabsf(l->axis[c]) * fmaxf(l->extent[2], 0.0f);
				else if (shape == LT2_LIGHT_PANEL)
					pad += fmaxf(l->extent[0], l->extent[1]);
				probe_pos[c] = l->position[c];
				leaf.bmin[c] = l->position[c] - pad;
				leaf.bmax[c] = l->position[c] + pad;
			}
			if (shape == LT2_LIGHT_SPOT && l->colour[3] > -0.99f)
			{
				float alen = sqrtf(l->axis[0] * l->axis[0] + l->axis[1] * l->axis[1] + l->axis[2] * l->axis[2]);
				float ocos = l->colour[3] > 1.0f ? 1.0f : (l->colour[3] < -1.0f ? -1.0f : l->colour[3]);

				if (alen > 1.0e-6f)
				{
					leaf.cone.axis[0] = l->axis[0] / alen;
					leaf.cone.axis[1] = l->axis[1] / alen;
					leaf.cone.axis[2] = l->axis[2] / alen;
					leaf.cone.theta_o = 0.0f;
					leaf.cone.theta_e = acosf(ocos);
					leaf.cone.omni = 0;
				}
				else
				{
					leaf.cone.axis[2] = 1.0f;
					leaf.cone.theta_o = LT2_LAMP_BVH_PI;
					leaf.cone.theta_e = LT2_LAMP_BVH_PI;
					leaf.cone.omni = 1;
				}
			}
			else
			{
				leaf.cone.axis[2] = 1.0f;
				leaf.cone.theta_o = LT2_LAMP_BVH_PI;
				leaf.cone.theta_e = LT2_LAMP_BVH_PI;
				leaf.cone.omni = 1;
			}
		}
		for (c = 0; c < 3; c++)
			leaf.centroid[c] = 0.5f * (leaf.bmin[c] + leaf.bmax[c]);
		if (bake.lamp_bvh_probe_count < 8u && (k % probe_stride) == 0u)
		{
			float *dst = bake.lamp_bvh_probes[bake.lamp_bvh_probe_count++];

			dst[0] = probe_pos[0];
			dst[1] = probe_pos[1];
			dst[2] = probe_pos[2];
			dst[3] = leaf.cone.omni ? 0.0f : leaf.cone.axis[0];
			dst[4] = leaf.cone.omni ? 0.0f : leaf.cone.axis[1];
			dst[5] = leaf.cone.omni ? 0.0f : leaf.cone.axis[2];
		}
		if (lamp_cmasks)
		{
			int cid = pt_cluster_at_lamp(probe_pos, leaf.cone.omni ? NULL : leaf.cone.axis);

			if (cid >= 0 && (uint32_t)cid < PT_PVS_MAX_CLUSTERS)
			{
				uint32_t bit = (uint32_t)cid;

				memset(lamp_cmasks[k], 0, sizeof(lamp_cmasks[k]));
				lamp_cmasks[k][bit >> 5u] = 1u << (bit & 31u);
				pvs_matched++;
			}
			else
			{
				memset(lamp_cmasks[k], 0xFF, sizeof(lamp_cmasks[k]));
			}
		}
		order[active] = active;
		leaves[active] = leaf;
		active++;
	}
	if (active > 0u)
	{
		uint32_t root = lt2_bvh_build_recursive(leaves, order, 0u, active, bake.lamp_bvh_words,
			node_extents, &node_cursor);
		uint32_t node_masks_at = LT2_LAMP_BVH_HEADER + node_cursor * LT2_LAMP_BVH_NODE_WORDS;
		uint32_t lamp_sub_at = node_masks_at + node_cursor * 2u;
		uint8_t *lamp_sids = calloc(count, sizeof(uint8_t));

		bake.lamp_bvh_words[2] = node_cursor;
		bake.lamp_bvh_words[3] = root;
		bake.lamp_bvh_words[4] = 0u;
		bake.lamp_bvh_words[5] = 0u;
		bake.lamp_bvh_words[6] = 0u;
		bake.lamp_bvh_words[7] = 0u;
		bake.lamp_bvh_words[8] = 0u;
		bake.lamp_bvh_nodes = node_cursor;
		if (lamp_sids)
		{
			uint32_t next_sid = 0u, w;

			lt2_bvh_assign_subtrees(bake.lamp_bvh_words, root, 0, &next_sid, -1,
				node_masks_at, lamp_sids, count);
			for (w = 0u; w < lamp_sub_words; w++)
			{
				uint32_t base_k = w * 4u, packed = 0u, b;

				for (b = 0u; b < 4u && base_k + b < count; b++)
					packed |= ((uint32_t)lamp_sids[base_k + b]) << (b * 8u);
				bake.lamp_bvh_words[lamp_sub_at + w] = packed;
			}
			bake.lamp_bvh_words[4] = node_masks_at;
			bake.lamp_bvh_words[5] = lamp_sub_at;
			bake.lamp_bvh_used = lamp_sub_at + lamp_sub_words;
			free(lamp_sids);
		}
		else
		{
			bake.lamp_bvh_used = node_masks_at;
		}
		if (node_extents)
		{
			uint32_t node_extents_at = bake.lamp_bvh_used;

			memcpy(bake.lamp_bvh_words + node_extents_at, node_extents,
				(size_t)node_cursor * 2u * sizeof(uint32_t));
			bake.lamp_bvh_words[7] = node_extents_at;
			bake.lamp_bvh_used = node_extents_at + node_cursor * 2u;
		}
		if (lamp_cmasks && pvs_matched > 0u)
		{
			uint32_t cluster_masks_at = bake.lamp_bvh_used;
			uint32_t root_cmask[PT_PVS_MASK_WORDS];
			uint32_t active_pvs_words = (pt_cluster_pvs_count() + 31u) / 32u;

			if (active_pvs_words == 0u)
				active_pvs_words = 1u;
			else if (active_pvs_words > PT_PVS_MASK_WORDS)
				active_pvs_words = PT_PVS_MASK_WORDS;
			lt2_bvh_assign_cluster_masks(bake.lamp_bvh_words, root, cluster_masks_at,
				(const uint32_t (*)[PT_PVS_MASK_WORDS])lamp_cmasks, count, root_cmask);
			bake.lamp_bvh_words[6] = cluster_masks_at;
			bake.lamp_bvh_words[8] = active_pvs_words;
			bake.lamp_bvh_used = cluster_masks_at + node_cursor * PT_PVS_MASK_WORDS;
			bake.lamp_bvh_pvs_matched = 1;
		}
	}
	free(lamp_cmasks);
	free(node_extents);
	free(leaves);
	free(order);
}

/* The world grid samples local lamps and tests structure visibility. The
sky and suns share the upload, but their presence can change from one view
to the next without changing a single grid cell. Include the local rows
indirected by STILL records, whose lamp entries contain only index and power. */
static void lt2_bake_grid_update(void)
{
	const struct xgpu_vulkan_lt2_light *lights;
	uint64_t key[2];
	int count = xgpu_vulkan_lt2_lights_still(&lights);

	while (count > 0 && lights->axis[3] == LT2_LIGHT_SUN)
	{
		lights++;
		count--;
	}
	lt2_bake_hash_start(key);
	lt2_bake_hash(key, &bake.lamp_count, sizeof(bake.lamp_count));
	lt2_bake_hash(key, lamp_words + LT2_BAKE_LAMPS_AT, sizeof(uint32_t) * 16u * bake.lamp_count);
	if (count > 0)
		lt2_bake_hash(key, lights, sizeof(*lights) * (size_t)count);
	if (memcmp(key, bake.grid_key, sizeof(key)) || !bake.lamp_bvh_words ||
		bake.lamp_bvh_pvs_gen != pt_cluster_pvs_generation())
	{
		memcpy(bake.grid_key, key, sizeof(key));
		bake.grid_generation++;
		lt2_bake_lamp_bvh_build();
	}
}

static void lt2_bake_lamps_make(void)
{
	const struct xgpu_vulkan_lt_emitter *emitters;
	int count = 0, groups = 0, solved = 0, version = 0, index, lit_count;
	uint32_t marks[3], lamp, glows_from, obj_glows_from, sec_count, orig_area = 0;
	uint64_t part[2];

	memcpy(bake.parts_before, bake.parts, sizeof(bake.parts));
	memcpy(bake.parts_hash_before, bake.parts_hash, sizeof(bake.parts_hash));
	memset(lamp_words, 0, sizeof(uint32_t) * LT2_BAKE_LAMPS_AT);
	bake.lamp_count = 0;
	emitters = xgpu_vulkan_lt_emitters(&count, &groups, &solved, &version);
	lt2_bake_glows_decide(emitters, count);
	for (index = 0; emitters && index < count; index++)
	{
		const struct xgpu_vulkan_lt_emitter *emitter = &emitters[index];
		float e1[3], e2[3];
		int k;

		/* (a structure glow outshines it: the glow's light in its place) */
		if (index < emitter_room && emitter_outshone[index])
			continue;

		float ac0[3], ae1[3], ae2[3];
		uint32_t anim_extra;

		for (k = 0; k < 3; k++)
		{
			e1[k] = emitter->corners[3 + k] - emitter->corners[k];
			e2[k] = emitter->corners[6 + k] - emitter->corners[k];
		}
		anim_extra = xgpu_vulkan_rt_match_animated_emitter(emitter->corners, ac0, ae1, ae2);
		if (anim_extra)
		{
			if (lt2_bake_triangle(ac0, ae1, ae2, emitter->radiance))
				lamp_words[LT2_BAKE_LAMPS_AT + (bake.lamp_count - 1u) * 16u + 3u] |= anim_extra;
		}
		else
		{
			(void)lt2_bake_triangle(emitter->corners, e1, e2, emitter->radiance);
		}
	}
	sec_count = bake.lamp_count;
	orig_area += sec_count;
	lt2_bake_lamps_merge_range(0u, &sec_count, NULL);
	bake.lamp_count = sec_count;
	marks[0] = bake.lamp_count;
	/* (the glows measured: the self-illuminated lamps no glow outshines,
	at the tool's light, from the glows' list, which holds them) */
	if (bake.remaster && bake.glows_measured)
	{
		for (index = 0; index < bake.glow_senv; index++)
			if (glow_list[index][15] > 0.0f && !glow_lit[index])
				if (lt2_bake_triangle(glow_list[index], glow_list[index] + 4, glow_list[index] + 8,
					glow_list[index] + 12))
					lt2_bake_tag_animated_triangle(glow_list[index]);
		lit_count = 0;
	}
	else if (bake.remaster && bake.glow_list_made == bake.made && bake.glow_senv > 0)
	{
		/* Cold first-ever BSP visit before GPU glow readback completes: synthesize
		immediate provisional Frame-0 glow lamps from glow_list's tag radiance and
		materials.toml glow_light so Frame 0 never drops structure glows to 0. */
		for (index = 0; index < bake.glow_senv; index++)
		{
			const float *g = glow_list[index];
			uint32_t mat;
			float tag_lum, glow_gain, em_scale, prov_lum;
			int use_tag, k;

			if (!(g[7] > 0.0f))
				continue;
			memcpy(&mat, &g[11], sizeof(mat));
			tag_lum = g[15] > 0.0f ? lt2_bake_luminance(g + 12) : 0.0f;
			glow_gain = xgpu_vulkan_lt2_material_glow_light(mat);
			em_scale = xgpu_vulkan_lt2_material_emission_scale(mat);
			use_tag = tag_lum > 0.0f && bake.sources_only && xgpu_vulkan_lt2_material_pt_uses_tag_power(mat);
			prov_lum = bake.glow_emission * glow_gain * em_scale * 0.5f;
			if (!use_tag && glow_gain > 1.0f && prov_lum > tag_lum)
			{
				float rad[3];

				if (tag_lum > 0.0f)
				{
					float ratio = prov_lum / tag_lum;

					for (k = 0; k < 3; k++)
						rad[k] = g[12 + k] * ratio;
				}
				else
				{
					rad[0] = rad[1] = rad[2] = prov_lum;
				}
				if (lt2_bake_triangle(g, g + 4, g + 8, rad))
					lt2_bake_tag_animated_triangle(g);
				lt2_bake_glow_fixture(g, rad);
			}
			else if (g[15] > 0.0f && tag_lum > 0.0f)
			{
				if (lt2_bake_triangle(g, g + 4, g + 8, g + 12))
					lt2_bake_tag_animated_triangle(g);
			}
		}
		lit_count = 0;
	}
	else
	{
		/* (every one: the room grown to the count and they are taken again) */
		lit_count = xgpu_vulkan_rt_store_emitters(self_lit, self_lit ? self_lit_room : 0);
		if (lit_count > self_lit_room)
		{
			int room = self_lit_room ? self_lit_room : LT2_BAKE_SELF_LIT_FIRST;
			float (*grown)[16];

			while (room < lit_count)
				room *= 2;
			grown = realloc(self_lit, sizeof(*grown) * (size_t)room);
			if (grown)
			{
				self_lit = grown;
				self_lit_room = room;
			}
			lit_count = self_lit ? xgpu_vulkan_rt_store_emitters(self_lit, self_lit_room) : 0;
			if (lit_count > self_lit_room)
				lit_count = self_lit_room;
		}
	}
	for (index = 0; index < lit_count; index++)
		if (lt2_bake_triangle(self_lit[index], self_lit[index] + 4, self_lit[index] + 8, self_lit[index] + 12))
			lt2_bake_tag_animated_triangle(self_lit[index]);
	sec_count = bake.lamp_count - marks[0];
	orig_area += sec_count;
	lt2_bake_lamps_merge_range(marks[0], &sec_count, NULL);
	bake.lamp_count = marks[0] + sec_count;
	/* (the glows, lit at their drawn radiance times the BSP's lamp ratio
	and their material's emission_scale: lt2_bake_glows; none with the
	Remaster's terms off, so that its bake holds no light of theirs, their
	bounce neither) */
	glows_from = bake.lamp_count;
	memset(lamp_replaced, 0, sizeof(lamp_replaced));
	for (index = 0; bake.remaster && bake.glows_measured && index < bake.glow_count; index++)
		if (glow_lit[index])
		{
			if (lt2_bake_triangle(glow_list[index], glow_list[index] + 4, glow_list[index] + 8, glow_light[index]))
			{
				lamp_replaced[bake.lamp_count - 1u - glows_from] = glow_replaced[index];
				if (index < bake.glow_senv)
					lt2_bake_tag_animated_triangle(glow_list[index]);
			}
			lt2_bake_glow_fixture(glow_list[index], glow_light[index]);
		}
	sec_count = bake.lamp_count - glows_from;
	orig_area += sec_count;
	lt2_bake_lamps_merge_range(glows_from, &sec_count, lamp_replaced);
	bake.lamp_count = glows_from + sec_count;
	obj_glows_from = bake.lamp_count;
	/* (the still objects' glows, lit at what they draw times lane D's
	emission and their material's emission_scale: lt2_bake_object_glows; a
	two-sided or additive part both ways. With the glows apart from the
	anchor, as the structure's: none with the Remaster's terms off) */
	for (index = 0; bake.remaster && bake.object_glows_measured && index < bake.object_glow_count; index++)
	{
		const float *one = object_glow_list[index];
		uint32_t word;
		float radiance[3], scale;
		int channel;

		if (!(object_glow_drawn[index][3] > 0.0f))
			continue;
		memcpy(&word, one + 14, sizeof(word));
		scale = xgpu_vulkan_lt2_material_glow_light(word & 0xFFFFu) * xgpu_vulkan_lt2_material_emission_scale(word & 0xFFFFu);
		for (channel = 0; channel < 3; channel++)
			radiance[channel] = object_glow_drawn[index][channel] * scale;
		/* Cull negligible micro-glow triangles on still props (power < 5e-3, reach < ~2 wu)
		so thousands of dim prop decals never flood the DI alias table or light grid.
		The prop's surface emission still renders visually in the G-buffer and bounce hits. */
		{
			float c_x = one[5] * one[10] - one[6] * one[9];
			float c_y = one[6] * one[8] - one[4] * one[10];
			float c_z = one[4] * one[9] - one[5] * one[8];
			float tri_area = 0.5f * sqrtf(c_x * c_x + c_y * c_y + c_z * c_z);
			float tri_power = tri_area * lt2_bake_luminance(radiance) * 3.14159265f;

			if (!(tri_power >= 5.0e-3f))
				continue;
		}
		(void)lt2_bake_triangle(one, one + 4, one + 8, radiance);
		if (word >> 31)
		{
			float c1[3];

			for (channel = 0; channel < 3; channel++)
				c1[channel] = one[channel];
			(void)lt2_bake_triangle(c1, one + 8, one + 4, radiance);
		}
	}
	sec_count = bake.lamp_count - obj_glows_from;
	orig_area += sec_count;
	lt2_bake_lamps_merge_range(obj_glows_from, &sec_count, NULL);
	bake.lamp_count = obj_glows_from + sec_count;
	marks[1] = bake.lamp_count;
	if (bake.quad_merge && orig_area > 0u)
	{
		static uint32_t logged_orig = 0u, logged_merged = 0u, logged_quads = 0u;
		uint32_t quads = 0, tris = 0;

		for (lamp = 0; lamp < marks[1]; lamp++)
		{
			if ((lamp_words[LT2_BAKE_LAMPS_AT + lamp * 16u + 3u] & LT2_BAKE_LAMP_QUAD) != 0u)
				quads++;
			else
				tris++;
		}
		if (orig_area != logged_orig || marks[1] != logged_merged || quads != logged_quads)
		{
			logged_orig = orig_area;
			logged_merged = marks[1];
			logged_quads = quads;
			host_logf(HOST_LOG_INFO, "vulkan: lt2 lamps: merged %u -> %u (%u quads, %u tris)", orig_area, marks[1],
				quads, tris);
		}
	}
	lt2_bake_still_lights();
	lt2_bake_volume_spots_build();
	marks[2] = bake.lamp_count;
	lt2_bake_list_suns();
	bake.parts[0] = marks[0];
	bake.parts[1] = (uint32_t)version;
	bake.parts[2] = marks[1] - marks[0];
	bake.parts[3] = marks[2] - marks[1];
	bake.parts[4] = lamp_words[1] + lamp_words[3];
	lt2_bake_hash_start(part);
	lt2_bake_hash(part, lamp_words + LT2_BAKE_LAMPS_AT, sizeof(uint32_t) * 16u * marks[0]);
	bake.parts_hash[0] = part[0];
	lt2_bake_hash_start(part);
	lt2_bake_hash(part, lamp_words + LT2_BAKE_LAMPS_AT + 16u * marks[0], sizeof(uint32_t) * 16u * (marks[1] - marks[0]));
	bake.parts_hash[1] = part[0];
	lt2_bake_hash_start(part);
	lt2_bake_hash(part, lamp_words + LT2_BAKE_LAMPS_AT + 16u * marks[1], sizeof(uint32_t) * 16u * (marks[2] - marks[1]));
	bake.parts_hash[2] = part[0];
	lt2_bake_hash_start(part);
	lt2_bake_hash(part, lamp_words, sizeof(uint32_t) * LT2_BAKE_LAMPS_AT);
	bake.parts_hash[3] = part[0];
	lamp_words[0] = bake.lamp_count;
	lt2_bake_alias();
	bake.lamp_used = LT2_BAKE_LAMPS_AT + bake.lamp_count * 18u;
	lt2_bake_hash_start(bake.lights);
	lt2_bake_hash(bake.lights, lamp_words, sizeof(uint32_t) * bake.lamp_used);
	/* (word 11 1 plus the share of its light the lightmap holds: a fixture's none) */
	for (lamp = glows_from; lamp < marks[1]; lamp++)
	{
		float mark = 1.0f + (lamp - glows_from < sizeof(lamp_replaced) / sizeof(lamp_replaced[0]) ?
			lamp_replaced[lamp - glows_from] : 0.0f);

		memcpy(&lamp_words[LT2_BAKE_LAMPS_AT + lamp * 16u + 11u], &mark, sizeof(mark));
	}
	bake.lamps_uploaded = 0;
}
