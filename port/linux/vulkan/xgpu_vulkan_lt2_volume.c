/*
XGPU_VULKAN_LT2_VOLUME.C

lt2, lane V: the lit air (xgpu_vulkan_lt2.h's lane V, docs/lt2.md, the
design in lt/lt2_volume.glsl). Halo's own fog, the window's as the game made
it (xgpu_vulkan_lt_fog_now: the stream's fog record), lit by the light in
the air (lane D's lt/lt2_lights_air.comp: the suns through their shadows,
the still light, the changing lights), laid out as the old pass's light
grid with its fog layers (lt/lt2_volume_grid.comp, a thread a column), and
bound as the light grid (xgpu_vulkan_lt_grid_set) in place of lane D's,
which has no fog layers: so the compose shows the surfaces through it
(lt/compose.frag's fogged) and the transparents take their fog from it
(xgpu_spirv.c's lt_fog_register), as with the old pass, unchanged.

It replaces Halo's fog draw, as the old pass's fog did (the game's fog pass
is left out where the material pass owns the view: xgpu_vulkan_stream.c's
fog_pass_take). Unlit it is Halo's fog exactly: the levels whose look is
their mist (port/linux/game/lt_fog_levels.c's table, sent with the fog
record) have a share of their fog unlit, at Classic's brightness, the light
it takes a blend of the air's and Classic's by that share; HALO_LT2_VOLUME_LIT
(0 to 1: 0 every level unlit, the comparison; 1 every level lit) overrides
the table. HALO_LT2_VOLUME_G sets the phase function's g (0.25; 0
isotropic, as the fog tags are). Where the window has no fog, nothing:
lane D's grid stays bound (its narrow image reads as no fog).

The grid's cells are too coarse for a sun's shadow's edge in the air (a
shaft's side drawn as stairs a column wide): where the four cells a pixel's
read blends do not agree on the first sun's visibility (the grid kernel's
sun edges), lt/lt2_volume_sun.comp traces it along the pixel's own ray, at
the lighting's resolution as the other lanes' pixel kernels run (a texel for
the output pixel under its middle), and the readers take the difference to
each output pixel with the rest of lt2's light, by the same upsample on the
pixel's own surface and by view distance (lt/lt2_light_read.glsl's
lt2_light_both); the compose adds it to the grid's fog. HALO_LT2_VOLUME_SUN=0
leaves it out (the grid's fog alone, the comparison).
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt_sky_atmo.h"
#include "xgpu_vulkan_scenery.h"
#include "xgpu_vulkan_terrain.h"
extern int xgpu_vulkan_terrain_surface_sim_visible(const float eye[3]);
extern int xgpu_vulkan_lt2_lights_sun_absent_steady(void);
extern uint32_t xgpu_vulkan_lt2_lights_air_generation(void);
extern uint32_t xgpu_vulkan_lt2_lights_emitters_generation(void);
#include "pt/pt_camera.h"
#include "pt/pt_cluster_pvs.h"
#include "host.h"
#include "xgpu.h"

#include <ctype.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#if defined(__has_include) && __has_include("xgpu_vulkan_sim_world.h")
#include "xgpu_vulkan_sim_world.h"
#else
/* Exact ABI contract matching xgpu_vulkan_sim_world.h (Phase 1A). */
#ifndef XGPU_WORLD_RT_SIM_AGENTS
#define XGPU_WORLD_RT_SIM_AGENTS 64u
enum
{
	XGPU_WORLD_RT_SIM_AGENT_FOOT = 0u,
	XGPU_WORLD_RT_SIM_AGENT_WHEEL = 1u,
	XGPU_WORLD_RT_SIM_AGENT_HOVER_JET = 2u,
	XGPU_WORLD_RT_SIM_AGENT_CHASSIS = 3u,
	XGPU_WORLD_RT_SIM_AGENT_BLAST = 4u,
	XGPU_WORLD_RT_SIM_AGENT_PROJECTILE = 5u,
};
#define XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED     (1u << 0)
#define XGPU_WORLD_RT_SIM_AGENT_FLAG_LOCAL_PLAYER (1u << 1)
#define XGPU_WORLD_RT_SIM_AGENT_FLAG_IN_WATER     (1u << 2)
struct xgpu_world_rt_sim_agent
{
	float pos[3];
	float radius;
	float vel[3];
	float strength;
	uint32_t kind;
	uint32_t flags;
	float height;
	float param;
};
#endif
extern uint32_t xgpu_vulkan_sim_world_get(struct xgpu_world_rt_sim_agent *out, uint32_t max_out);
#endif
_Static_assert(sizeof(struct xgpu_world_rt_sim_agent) == 48, "xgpu_world_rt_sim_agent 48 bytes");

/* (lt/lt2_volume.glsl's) */
#define VOLUME_GRID (LT2_IMAGE_OWN_VOLUME + 0)
/* (lt/lt2_volume_grid.comp's sun edges, lt/lt2_volume_sun.comp's output) */
#define VOLUME_EDGES (LT2_IMAGE_OWN_VOLUME + 1)
#define VOLUME_SUN (LT2_IMAGE_OWN_VOLUME + 2)
/* SOTA Interactive 3D Volumetric Floor Fog (lt/lt2_fog_sim.comp) */
#define FOG_SIM_NX 128u
#define FOG_SIM_NY 128u
#define FOG_SIM_NZ 16u
#define FOG_SIM_ATLAS_W 512u
#define FOG_SIM_TEX_H 513u
#define FOG_SIM_CELL_XY 0.15625f
#define FOG_SIM_EXTENT_XY 20.0f
#define FOG_SIM_INJECTORS_MAX 48
#define FOG_SIM_TRACK_PROXIES 64
#define FOG_SIM_TRACK_LIGHTS 32
/* Unified GPU Surface Interaction Clipmaps (lt/lt2_surface_sim.comp, lt/lt2_water_sim.comp) */
#define SURFACE_SIM_N 512u
#define SURFACE_SIM_TEX_H 513u
#define SURFACE_SIM_EXTENT_XY 40.0f
#define SURFACE_SIM_CELL_XY 0.078125f
#define SURFACE_SIM_INV_EXTENT 0.025f
#define SURFACE_SIM_WAVE_C 1.55f
/* the phase function's g: a subtle forward lobe so looking toward the sun
keeps natural atmospheric bloom without bleaching outdoor valleys milky beige */
#define VOLUME_G 0.15f

struct surface_sim_own
{
	float origin_dt[4];
	float prev_origin[4];
	float params[4];
	uint32_t meta[4];
};
_Static_assert(sizeof(struct surface_sim_own) == 64, "lt2_surface_sim/water_sim LT2_OWN 64 bytes");

struct fog_sim_own
{
	float origin_dt[4];
	float prev_origin[4];
	float extent_cell[4];
	float plane[4];
	float fog_params[4];
	uint32_t meta[4];
};
_Static_assert(sizeof(struct fog_sim_own) == 96, "lt2_fog_sim.comp LT2_OWN 96 bytes");

struct pt_volume_own
{
	float plane[4];
	float fog_params[4];
	float planar_col[4];
	float sky_open[4];
	float atmo_params[4];
	float atmo_col[4];
	uint32_t seed[4];
	float strata[4];
};
_Static_assert(sizeof(struct pt_volume_own) == 128, "lt2_pt_volume.comp LT2_OWN 128 bytes");

struct fog_sim_injector
{
	float pos[3], radius;
	float vel[3], strength;
	float extra[4]; /* x: kind (0=body, 1=blast, 2=projectile, 3=plume), y: swirl/updraft, z: cavity, w: rim */
};
_Static_assert(sizeof(struct fog_sim_injector) == 48, "lt2_fog_sim.comp injector 48 bytes");

struct fog_sim_track
{
	float pos[3];
	int owner;
};

_Static_assert(XGPU_LT_GRID_WIDTH == 160 && XGPU_LT_GRID_HEIGHT == 90 && XGPU_LT_GRID_DEPTH == 64,
	"lt/lt2_volume.glsl's LT2_VOLUME_W, _H, _D");

/* the kernel's own (lt/lt2_volume.glsl's LT2_OWN) */
struct volume_own
{
	float plane[4], atmospheric[4], planar[4];
	/* the share of the fog lit (0 Halo's fog, 1 lit physically), the
	atmosphere dominant, g */
	float mode[4];
	/* the fog screen's ramp */
	float screen[4];
	int32_t corners[4];
	/* x lane D's stamp of the first sun's visibility this frame (0
	none: no sun edges), y and z the frame's range of projected beam rows. */
	int32_t sun[4];
	/* the sky tag's mean radiance (xgpu_vulkan_lt2_sky_tag_mean; w 0):
	the open air's light besides the suns, lt/lt2_volume.glsl's L_open */
	float sky[4];
};

static struct
{
	int read, sun_on, g_override;
	/* HALO_LT2_VOLUME_LIT's share, over the level's (-1 none given) */
	float lit;
	float g;
	/* cached outdoor biome detection (refreshed on materials_scenery_gen change) */
	uint32_t biome_gen;
	uint32_t biome_cached;
	/* the share last said in the log (-1 none yet) */
	float said_lit;
	struct xgpu_vulkan_image *grid, *edges, *sun;
	/* unified per-frame volumetric spotlight beams buffer (LT2_BUFFER_FRAME, up to 64 beams) */
	struct xgpu_vulkan_buffer *beams;
	/* cached BSP clusters (apex, cone midpoint, far shaft) for static baked volume spots */
	uint32_t spot_pvs_gen;
	const struct xgpu_vulkan_lt2_volume_spot *spot_pvs_ptr;
	int spot_pvs_count;
	int16_t spot_pvs_cl[256][3];
	int spots_on;
	/* HALO_LT2_VOLUME_SCALE override (0 auto, 1 force full-res, 2 force half-res, 4 force quarter-res) */
	int vol_scale;
	/* the sun's image made this frame */
	int sun_now;
	/* 1 when a skybox was drawn this frame (compose_clear == 0), so lt2_volume_sun skips unused sky sun_diff */
	int sky_drawn_hint;
	int grid_fresh;
	/* Wave 75D: exact bit-identical lt2_volume_grid reuse on converged stationary frames */
	int grid_cache_valid;
	int grid_cache_age;
	uint32_t grid_cache_air_gen;
	uint32_t grid_cache_emit_gen;
	uint32_t grid_cache_suns;
	float grid_cache_seconds;
	float grid_cache_camera[4][4];
	int32_t grid_cache_corners[4];
	struct volume_own grid_cache_own;
	int said;
	/* SOTA Interactive 3D Volumetric Floor Fog & Pre-DLSS-RR Sun Shafts state */
	int fog_sim_on;
	int sun_shafts_on, sun_shafts_forced;
	int fog_sim_active, fog_sim_valid, fog_sim_parity, fog_sim_said;
	uint32_t fog_sim_frames;
	struct xgpu_vulkan_image *fog_sim[2];
	struct xgpu_vulkan_image *pt_volume;
	int pt_volume_drawn;
	struct xgpu_vulkan_buffer *fog_sim_injectors;
	float fog_sim_origin[3];
	float fog_sim_plane[4];
	float fog_sim_params[4];
	float fog_sim_planar_col[3];
	float fog_sim_prev_eye[3];
	int fog_sim_prev_eye_valid;
	float fog_sim_time;
	struct fog_sim_track proxy_prev[FOG_SIM_TRACK_PROXIES];
	int proxy_prev_count;
	struct fog_sim_track light_prev[FOG_SIM_TRACK_LIGHTS];
	int light_prev_count;
	/* Unified GPU Surface Interaction Clipmaps (Grass/Snow trails + 2D Wave-Equation Water) */
	int surface_sim_on, water_sim_on;
	uint32_t surface_map_gen;
	int surface_map_mode; /* 0 = off, 1 = grass, 2 = snow */
	int surface_map_has_water;
	int surface_map_has_water_shader;
	uint32_t water_sim_agent_latch;
	int surface_sim_active, surface_sim_valid, surface_sim_parity, surface_sim_said;
	uint32_t surface_sim_frames;
	struct xgpu_vulkan_image *surface_sim[2];
	float surface_sim_origin[2];
	float surface_sim_time;
	int water_sim_active, water_sim_valid, water_sim_parity, water_sim_said;
	uint32_t water_sim_frames;
	struct xgpu_vulkan_image *water_sim[2];
	float water_sim_origin[2];
	float water_sim_z;
	int water_sim_z_valid;
	float water_sim_time;
	struct xgpu_vulkan_buffer *sim_agents_buf;
	float surface_prev_eye[3];
	int surface_prev_eye_valid;
} volume;

static void volume_settings(void)
{
	const char *lit = getenv("HALO_LT2_VOLUME_LIT"), *g = getenv("HALO_LT2_VOLUME_G");
	const char *sun = getenv("HALO_LT2_VOLUME_SUN"), *spots = getenv("HALO_PT_VOLUME_SPOTS");
	const char *vscale = getenv("HALO_LT2_VOLUME_SCALE");
	const char *ifog = getenv("HALO_INTERACTIVE_FOG");
	const char *shafts = getenv("HALO_PT_SUN_SHAFTS");
	const char *ssim = getenv("HALO_SURFACE_SIM");
	const char *wsim = getenv("HALO_WATER_SIM");

	static unsigned seen;

	if (!xgpu_vulkan_lt2_settings_fresh(&seen))
		return;
	volume.read = 1;
	volume.lit = lit && *lit ? (float)atof(lit) : -1.0f;
	if (volume.lit > 1.0f)
		volume.lit = 1.0f;
	if (!(volume.lit >= 0.0f))
		volume.lit = -1.0f;
	volume.sun_on = !(sun && sun[0] == '0');
	volume.spots_on = !(spots && spots[0] == '0');
	volume.fog_sim_on = !(ifog && ifog[0] == '0');
	volume.sun_shafts_on = !(shafts && shafts[0] == '0');
	volume.sun_shafts_forced = (shafts && shafts[0] == '1') ? 1 : 0;
	volume.surface_sim_on = !(ssim && ssim[0] == '0');
	volume.water_sim_on = !(wsim && wsim[0] == '0');
	volume.vol_scale = (vscale && *vscale) ? atoi(vscale) : 0;
	if (volume.vol_scale < 1 || volume.vol_scale > 4)
		volume.vol_scale = 0;
	volume.g_override = (g && *g) ? 1 : 0;
	volume.g = volume.g_override ? (float)atof(g) : VOLUME_G;
	if (!(volume.g >= 0.0f && volume.g <= 1.0f / 3.0f))
	{
		volume.g = VOLUME_G;
		volume.g_override = 0;
	}
}

#define VOLUME_BEAMS_MOST 64

struct volume_frustum
{
	float eye[3];
	float fwd[3];
	float planes[5][3]; /* inward unit normals: near, right, left, bottom, top */
	int valid;
};

static int volume_normalize(float v[3])
{
	float len2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
	float inv;

	if (!(len2 > 1.0e-12f))
		return 0;
	inv = 1.0f / sqrtf(len2);
	v[0] *= inv;
	v[1] *= inv;
	v[2] *= inv;
	return 1;
}

/* Build 5 inward-facing unit frustum plane normals from pass->camera[0..3]
 * (matching camera_screen in lt/camera.glsl). */
static void volume_frustum_init(struct volume_frustum *f, const float camera[4][4])
{
	const float *middle = camera[1];
	const float *right = camera[2];
	const float *down = camera[3];
	float r2 = right[0] * right[0] + right[1] * right[1] + right[2] * right[2];
	float d2 = down[0] * down[0] + down[1] * down[1] + down[2] * down[2];
	float off_x, off_y, axis[3], a2;
	int k;

	memset(f, 0, sizeof(*f));
	memcpy(f->eye, camera[0], sizeof(f->eye));
	if (!(r2 > 1.0e-12f) || !(d2 > 1.0e-12f))
		return;
	off_x = (middle[0] * right[0] + middle[1] * right[1] + middle[2] * right[2]) / r2;
	off_y = (middle[0] * down[0] + middle[1] * down[1] + middle[2] * down[2]) / d2;
	for (k = 0; k < 3; k++)
		axis[k] = middle[k] - right[k] * off_x - down[k] * off_y;
	a2 = axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2];
	if (!(a2 > 1.0e-12f))
		return;
	for (k = 0; k < 3; k++)
	{
		float ax = axis[k] / a2;
		float rx = right[k] / r2;
		float dx = down[k] / d2;

		f->fwd[k] = axis[k];
		f->planes[0][k] = axis[k];
		f->planes[1][k] = (1.0f + off_x) * ax - rx; /* right */
		f->planes[2][k] = (1.0f - off_x) * ax + rx; /* left */
		f->planes[3][k] = (1.0f + off_y) * ax - dx; /* bottom */
		f->planes[4][k] = (1.0f - off_y) * ax + dx; /* top */
	}
	if (!volume_normalize(f->fwd))
		return;
	for (k = 0; k < 5; k++)
		if (!volume_normalize(f->planes[k]))
			return;
	f->valid = 1;
}

static int volume_frustum_sphere(const struct volume_frustum *f, const float center[3], float radius)
{
	float wx, wy, wz;
	int p;

	if (!f->valid)
		return 1;
	wx = center[0] - f->eye[0];
	wy = center[1] - f->eye[1];
	wz = center[2] - f->eye[2];
	for (p = 0; p < 5; p++)
		if (wx * f->planes[p][0] + wy * f->planes[p][1] + wz * f->planes[p][2] < -radius)
			return 0;
	return 1;
}

/* Conservative bounding sphere matching lt2_volume_sun.comp:volume_cull_tile. */
static float volume_spot_bounds(const struct xgpu_vulkan_lt2_volume_spot *s, float center[3])
{
	float range = s->range < 64.0f ? s->range : 64.0f;

	if ((s->meta & 0x40000u) != 0u)
	{
		center[0] = s->pos[0];
		center[1] = s->pos[1];
		center[2] = s->pos[2];
		return range + 0.5f;
	}
	else
	{
		float half_r = range * 0.5f;
		float oc = s->outer_cos - 0.015f;
		float rad2;

		if (oc < 0.0f)
			oc = 0.0f;
		rad2 = 1.25f - oc;
		if (rad2 < 0.25f)
			rad2 = 0.25f;
		center[0] = s->pos[0] + s->axis[0] * half_r;
		center[1] = s->pos[1] + s->axis[1] * half_r;
		center[2] = s->pos[2] + s->axis[2] * half_r;
		return range * sqrtf(rad2) + 0.5f;
	}
}

static int volume_pvs_bit(const uint32_t pvs[PT_PVS_MASK_WORDS], int cl)
{
	return cl >= 0 && cl < (int)PT_PVS_MAX_CLUSTERS &&
		((pvs[(uint32_t)cl >> 5u] & (1u << ((uint32_t)cl & 31u))) != 0u);
}

static void volume_refresh_static_spot_clusters(const struct xgpu_vulkan_lt2_volume_spot *statics, int static_count)
{
	uint32_t gen = pt_cluster_pvs_generation();
	int i, n;

	if (static_count > 256)
		static_count = 256;
	if (volume.spot_pvs_gen == gen && volume.spot_pvs_ptr == statics && volume.spot_pvs_count == static_count)
		return;
	n = static_count;
	for (i = 0; i < n; i++)
	{
		const struct xgpu_vulkan_lt2_volume_spot *s = &statics[i];
		float range = s->range < 64.0f ? s->range : 64.0f;
		float far_d = range * 0.85f;
		float mid[3], far_pt[3];

		if (far_d > 12.0f)
			far_d = 12.0f;
		mid[0] = s->pos[0] + s->axis[0] * (range * 0.5f);
		mid[1] = s->pos[1] + s->axis[1] * (range * 0.5f);
		mid[2] = s->pos[2] + s->axis[2] * (range * 0.5f);
		far_pt[0] = s->pos[0] + s->axis[0] * far_d;
		far_pt[1] = s->pos[1] + s->axis[1] * far_d;
		far_pt[2] = s->pos[2] + s->axis[2] * far_d;
		volume.spot_pvs_cl[i][0] = (int16_t)pt_cluster_at_lamp(s->pos, s->axis);
		volume.spot_pvs_cl[i][1] = (int16_t)pt_cluster_at_point(mid);
		volume.spot_pvs_cl[i][2] = (int16_t)pt_cluster_at_point(far_pt);
	}
	volume.spot_pvs_gen = gen;
	volume.spot_pvs_ptr = statics;
	volume.spot_pvs_count = n;
}

/* Gather frustum-visible & BSP-PVS-visible volumetric spotlight cones (dynamic gel beams + static
 * emissive/fixture cones) and dynamic combat point-light air glows (plasma bolts, explosions, muzzle flashes). */
static int volume_gather_beams(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_lt2_volume_spot *out,
	int max_static_total, int *out_has_dynamic)
{
	int count = xgpu_vulkan_lt2_lights_changing_beams(out, VOLUME_BEAMS_MOST);
	const struct xgpu_vulkan_lt2_volume_spot *statics = NULL;
	struct volume_frustum frustum;
	uint32_t cam_pvs[PT_PVS_MASK_WORDS];
	int have_pvs = 0;
	int static_count, i;
	int cap = max_static_total > 0 && max_static_total < VOLUME_BEAMS_MOST ? max_static_total : VOLUME_BEAMS_MOST;
	float scores[VOLUME_BEAMS_MOST];

	if (out_has_dynamic)
		*out_has_dynamic = 0;

	memset(&frustum, 0, sizeof(frustum));
	if (frame->pass)
	{
		volume_frustum_init(&frustum, frame->pass->camera);
		if (pt_cluster_pvs_ready())
		{
			int cam_cl = pt_cluster_at_point(frame->pass->camera[0]);

			if (cam_cl >= 0)
			{
				pt_cluster_pvs_mask_for_cluster(cam_cl, cam_pvs);
				have_pvs = 1;
			}
		}
	}

	/* Frustum + conservative BSP PVS cull dynamic spotlight beams (e.g. off-screen or behind-wall
	 * Warthog headlights/sirens) so occluded beams do not keep lt2_volume_sun.comp active. */
	if ((frustum.valid || have_pvs) && count > 0)
	{
		int kept = 0;

		for (i = 0; i < count; i++)
		{
			float center[3];
			float bound_r = volume_spot_bounds(&out[i], center);
			int is_fp = (out[i].meta & 0x20000u) != 0u;

			if (!is_fp)
			{
				if (frustum.valid && !volume_frustum_sphere(&frustum, center, bound_r))
					continue;
				if (have_pvs)
				{
					int c0 = pt_cluster_at_lamp(out[i].pos, out[i].axis);
					int c1 = pt_cluster_at_point(center);

					if (c0 >= 0 && !volume_pvs_bit(cam_pvs, c0) &&
						(c1 < 0 || !volume_pvs_bit(cam_pvs, c1)))
						continue;
				}
			}
			if (kept != i)
				out[kept] = out[i];
			kept++;
		}
		count = kept;
	}

	if (!xgpu_vulkan_pt_on() || !volume.spots_on || !frame->pass)
	{
		if (out_has_dynamic)
			*out_has_dynamic = (count > 0) ? 1 : 0;
		return count;
	}

	const float *eye = frame->pass->camera[0];
	const float *fwd = frame->pass->camera[1];
	float flen = sqrtf(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);
	float fx = frustum.valid ? frustum.fwd[0] : (flen > 1.0e-6f ? fwd[0] / flen : 1.0f);
	float fy = frustum.valid ? frustum.fwd[1] : (flen > 1.0e-6f ? fwd[1] / flen : 0.0f);
	float fz = frustum.valid ? frustum.fwd[2] : (flen > 1.0e-6f ? fwd[2] / flen : 0.0f);
	float fwd_unit[3] = { fx, fy, fz };

	for (i = 0; i < count; i++)
		scores[i] = 1.0e9f; /* always keep visible dynamic gel headlights/sirens */

	/* Add up to 24 strongest frustum- & PVS-visible active combat point glows. */
	if (count < VOLUME_BEAMS_MOST)
	{
		int room = VOLUME_BEAMS_MOST - count;
		int glows = xgpu_vulkan_lt2_lights_changing_point_glows(eye, fwd_unit, out + count,
			room < 24 ? room : 24);
		int kept = 0;

		for (i = 0; i < glows; i++)
		{
			const struct xgpu_vulkan_lt2_volume_spot *g = &out[count + i];
			float center[3];
			float bound_r = volume_spot_bounds(g, center);
			int is_fp = (g->meta & 0x20000u) != 0u;
			float dx = center[0] - eye[0];
			float dy = center[1] - eye[1];
			float dz = center[2] - eye[2];
			float d2 = dx * dx + dy * dy + dz * dz;

			/* Non-flashlight point glows taper to zero past 78 wu in lt2_volume_sun.comp. */
			if (!is_fp)
			{
				if (d2 > (78.0f + bound_r) * (78.0f + bound_r) ||
					!volume_frustum_sphere(&frustum, center, bound_r))
					continue;
				if (have_pvs)
				{
					int gcl = pt_cluster_at_point(g->pos);

					if (gcl >= 0 && !volume_pvs_bit(cam_pvs, gcl))
						continue;
				}
			}
			if (kept != i)
				out[count + kept] = *g;
			scores[count + kept] = 1.0e8f; /* keep active combat glows ahead of static ceiling spots */
			kept++;
		}
		count += kept;
	}

	if (out_has_dynamic)
		*out_has_dynamic = (count > 0) ? 1 : 0;

	static_count = xgpu_vulkan_lt2_bake_volume_spots(&statics);
	if (static_count <= 0 || !statics || count >= cap)
		return count;
	if (have_pvs)
		volume_refresh_static_spot_clusters(statics, static_count);

	{
		int static_start = count;

		for (i = 0; i < static_count; i++)
		{
			const struct xgpu_vulkan_lt2_volume_spot *s = &statics[i];
			float center[3];
			float bound_r;
			float cx, cy, cz, along, d2, lum, score;

			/* Conservative BSP cluster PVS cull: reject occluded fixtures in adjacent/parallel rooms
			 * behind solid BSP walls before uploading or tile-marching in lt2_volume_sun.comp@2. */
			if (have_pvs && i < volume.spot_pvs_count)
			{
				int c0 = volume.spot_pvs_cl[i][0];
				int c1 = volume.spot_pvs_cl[i][1];
				int c2 = volume.spot_pvs_cl[i][2];

				if (c0 >= 0 && !volume_pvs_bit(cam_pvs, c0) &&
					(c1 < 0 || !volume_pvs_bit(cam_pvs, c1)) &&
					(c2 < 0 || !volume_pvs_bit(cam_pvs, c2)))
					continue;
			}
			bound_r = volume_spot_bounds(s, center);
			cx = center[0] - eye[0];
			cy = center[1] - eye[1];
			cz = center[2] - eye[2];
			along = cx * fx + cy * fy + cz * fz;
			d2 = cx * cx + cy * cy + cz * cz;

			/* Behind camera, outside view frustum, or too far to contribute visibly. */
			if (along + bound_r < 0.0f || d2 > (120.0f + bound_r) * (120.0f + bound_r) ||
				!volume_frustum_sphere(&frustum, center, bound_r))
				continue;
			lum = 0.2126f * s->color[0] + 0.7152f * s->color[1] + 0.0722f * s->color[2];
			score = lum / (d2 + 4.0f);
			if (count < cap)
			{
				out[count] = *s;
				scores[count] = score;
				count++;
			}
			else
			{
				int worst = static_start, j;
				for (j = static_start + 1; j < cap; j++)
					if (scores[j] < scores[worst])
						worst = j;
				if (score > scores[worst])
				{
					out[worst] = *s;
					scores[worst] = score;
				}
			}
		}

		/* Sort gathered static spots by descending score so highest-impact beams are always prioritized. */
		for (i = static_start + 1; i < count; i++)
		{
			struct xgpu_vulkan_lt2_volume_spot key_spot = out[i];
			float key_score = scores[i];
			int j = i - 1;

			while (j >= static_start && scores[j] < key_score)
			{
				out[j + 1] = out[j];
				scores[j + 1] = scores[j];
				j--;
			}
			out[j + 1] = key_spot;
			scores[j + 1] = key_score;
		}
	}
	return count;
}

void xgpu_vulkan_lt2_volume_set_sky_drawn(int drawn);

void xgpu_vulkan_lt2_volume_set_sky_drawn(int drawn)
{
	volume.sky_drawn_hint = drawn ? 1 : 0;
}

/* the pixel kernel (lt/lt2_volume_sun.comp): the first sun in the fog where
the grid's cells do not agree, and the unified volumetric spotlight beams
(dynamic gel spots + static emissive/fixture cones), whether or not the window has fog; 1 dispatched */
static int volume_pixels(struct xgpu_vulkan_lt2_frame *frame, struct volume_own *own)
{
	struct xgpu_vulkan_lt2_volume_spot beams[VOLUME_BEAMS_MOST];
	struct xgpu_vulkan_capabilities vcaps;
	uint32_t groups[3], vol_w, vol_h;
	int32_t rx0, ry0, rx1, ry1;
	int vol_scale, beam_count, has_dynamic = 0, integrated_tier;
	int written[1] = { VOLUME_SUN };

	uint32_t beam_count_u32;

	xgpu_vulkan_capabilities(&vcaps);
	integrated_tier = !vcaps.pt_recommended && !xgpu_vulkan_lt2_photo_mode_active() &&
		!xgpu_vulkan_lt2_pt_unbiased();
	beam_count = volume_gather_beams(frame, beams, integrated_tier ? 40 : VOLUME_BEAMS_MOST, &has_dynamic);
	beam_count_u32 = (uint32_t)beam_count;
	/* Pass beam_count via own->mode[3] push constant (common uniforms were already uploaded earlier). */
	memcpy(&own->mode[3], &beam_count_u32, sizeof(beam_count_u32));
	own->sun[1] = frame->beam_first;
	own->sun[2] = frame->beam_end;
	if ((own->sun[0] == 0 || frame->common->lane[LT2_LANE_LIGHTS][0] == 0) &&
		!beam_count && (xgpu_vulkan_pt_on() || frame->beam_first >= frame->beam_end))
		return 0;

	if (beam_count > 0)
	{
		if (!volume.beams)
			volume.beams = xgpu_vulkan_lt2_buffer(VOLUME_BEAMS_MOST * sizeof(beams[0]));
		if (!volume.beams)
		{
			beam_count_u32 = 0u;
			memcpy(&own->mode[3], &beam_count_u32, sizeof(beam_count_u32));
			if (own->sun[0] == 0 || frame->common->lane[LT2_LANE_LIGHTS][0] == 0)
				return 0;
		}
		else
		{
			xgpu_vulkan_lt2_buffer_write(frame, volume.beams, 0, beams, (uint32_t)beam_count * (uint32_t)sizeof(beams[0]));
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_FRAME, volume.beams);
		}
	}

	/* Pure PT runs at scale 1 (full render res). When sun-in-fog edge refinement is active
	   (vol_spec & 1), keep pixel-locked vol_scale = 1 at <= 720p internal render res (e.g.
	   1080p FSR Quality 1114x627) and vol_scale = 2 up to 1080p native so diagonal sun-shadow
	   edges cancel 160x90 froxels algebraically with zero coarse-grid stair-steps or cliff-edge
	   depth-upsample notches (and wf_compose_air_surface takes its 1-tap direct fast path).
	   Indoor beam-only passes (vol_spec == 2, e.g. c40_hall) keep the existing coarse vol_scale.
	   HALO_LT2_VOLUME_SCALE=1|2|3|4 overrides for A/B comparison. */
	{
		const char *sun_env = getenv("HALO_LT2_VOLUME_SUN");
		int allow_sun_refine = (sun_env && *sun_env) ? (atoi(sun_env) != 0) : 1;
		uint32_t vol_spec = ((allow_sun_refine && own->sun[0] > 0 && frame->common->lane[LT2_LANE_LIGHTS][0] != 0 &&
			!xgpu_vulkan_lt2_sky_pvs_culled() && !xgpu_vulkan_lt2_sun_absent() &&
			!xgpu_vulkan_lt2_lights_sun_absent_steady()) ? 1u : 0u) |
			(beam_count_u32 > 0u ? 2u : 0u) |
			((beam_count_u32 > 0u && !has_dynamic) ? 4u : 0u) |
			((beam_count_u32 > 0u && integrated_tier) ? 8u : 0u);
		char key[40];

		if (!vol_spec)
			return 0;
		if (frame->scale == 1)
		{
			if (volume.vol_scale >= 1 && volume.vol_scale <= 4)
				vol_scale = volume.vol_scale;
			else
			{
				uint64_t px_area = (uint64_t)frame->width * frame->height;
				if ((vol_spec & 1u) != 0u)
				{
					/* Keep sun-edge refinement density consistent across resolutions:
					 *   - <= 540p:      vol_scale=1
					 *   - 720p..1080p:  vol_scale=2 (640x360..960x540)
					 *   - 1440p native: vol_scale=3 (854x480, 2.25x fewer threads than 1280x720)
					 *   - 4K native:    vol_scale=4 (960x540)
					 * On iGPUs (!pt_recommended), use vol_scale=3 at 720p+ internal res (still
					 * 2.7-5.3x denser per axis than the 160x90 froxel grid so bilateral upsampling
					 * stays crisp while cutting ray count 2.25x); desktop dGPUs stay unchanged. */
					vol_scale = (px_area >= 3840u * 2160u) ? 4 :
						(px_area >= 2560u * 1440u) ? 3 :
						(px_area >= 960u * 540u) ? 2 : 1;
					if (!vcaps.pt_recommended && vol_scale < 3 && px_area >= 1280u * 720u)
						vol_scale = 3;
				}
				else
				{
					vol_scale = (px_area >= 3840u * 2160u) ? 4 :
						(px_area >= 1600u * 900u) ? 3 :
						(px_area >= 960u * 540u) ? 2 : 1;
					if (!vcaps.pt_recommended && vol_scale < 3 && px_area >= 960u * 540u)
						vol_scale = 3;
				}
			}
		}
		else
			vol_scale = 1;
		vol_w = (frame->width + (uint32_t)vol_scale - 1u) / (uint32_t)vol_scale;
		vol_h = (frame->height + (uint32_t)vol_scale - 1u) / (uint32_t)vol_scale;
		rx0 = frame->rectangle[0] / vol_scale;
		ry0 = frame->rectangle[1] / vol_scale;
		rx1 = (frame->rectangle[2] + vol_scale - 1) / vol_scale;
		ry1 = (frame->rectangle[3] + vol_scale - 1) / vol_scale;
		own->sun[3] = vol_scale;
		own->sky[3] = volume.sky_drawn_hint ? 1.0f : 0.0f;

		volume.edges = xgpu_vulkan_lt2_image(volume.edges, XGPU_VULKAN_FORMAT_RGBA32_UINT, XGPU_LT_GRID_WIDTH,
			XGPU_LT_GRID_HEIGHT);
		volume.sun = xgpu_vulkan_lt2_image(volume.sun, XGPU_VULKAN_FORMAT_RGBA16F, vol_w, vol_h);
		if (!volume.edges || !volume.sun)
			return 0;
		xgpu_vulkan_lt2_set_image(frame, VOLUME_EDGES, volume.edges);
		xgpu_vulkan_lt2_set_image(frame, VOLUME_SUN, volume.sun);
		groups[0] = (uint32_t)(rx1 - rx0 + 7) / 8;
		groups[1] = (uint32_t)(ry1 - ry0 + 7) / 8;
		groups[2] = 1;
		snprintf(key, sizeof(key), "lt2_volume_sun.comp@%x", vol_spec);
		return xgpu_vulkan_lt2_dispatch(frame, key, groups, own, sizeof(*own), written, 1);
	}
}

void xgpu_vulkan_lt2_volume_prebind(struct xgpu_vulkan_lt2_frame *frame)
{
	if (!frame)
		return;
	if (volume.grid)
		xgpu_vulkan_lt2_set_image(frame, VOLUME_GRID, volume.grid);
	if (volume.edges)
		xgpu_vulkan_lt2_set_image(frame, VOLUME_EDGES, volume.edges);
	if (volume.sun)
		xgpu_vulkan_lt2_set_image(frame, VOLUME_SUN, volume.sun);
	if (volume.fog_sim_active && volume.fog_sim[volume.fog_sim_parity])
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_FOG_SIM, volume.fog_sim[volume.fog_sim_parity]);
	if (volume.pt_volume_drawn && volume.pt_volume)
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_VOLUME, volume.pt_volume);
	if (volume.surface_sim_active && volume.surface_sim_valid && volume.surface_sim[volume.surface_sim_parity])
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SURFACE_SIM, volume.surface_sim[volume.surface_sim_parity]);
	if (volume.water_sim_active && volume.water_sim_valid && volume.water_sim[volume.water_sim_parity])
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_WATER_SIM, volume.water_sim[volume.water_sim_parity]);
}

static void fog_sim_free_resources(void)
{
	int k;

	for (k = 0; k < 2; k++)
	{
		if (volume.fog_sim[k])
		{
			xgpu_vulkan_lt2_image_free(volume.fog_sim[k]);
			volume.fog_sim[k] = NULL;
		}
	}
	if (volume.fog_sim_injectors)
	{
		xgpu_vulkan_lt2_buffer_free(volume.fog_sim_injectors);
		volume.fog_sim_injectors = NULL;
	}
	volume.fog_sim_active = 0;
	volume.fog_sim_valid = 0;
	volume.fog_sim_parity = 0;
	volume.fog_sim_prev_eye_valid = 0;
	volume.proxy_prev_count = 0;
	volume.light_prev_count = 0;
}

void xgpu_vulkan_lt2_fog_sim_shutdown(void)
{
	fog_sim_free_resources();
	if (volume.pt_volume)
	{
		xgpu_vulkan_lt2_image_free(volume.pt_volume);
		volume.pt_volume = NULL;
	}
	volume.pt_volume_drawn = 0;
	volume.fog_sim_said = 0;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_fog_sim_image(void)
{
	return (volume.fog_sim_active && volume.fog_sim_valid) ? volume.fog_sim[volume.fog_sim_parity] : NULL;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_pt_volume_image(void)
{
	return (volume.pt_volume_drawn && volume.pt_volume) ? volume.pt_volume : NULL;
}

int xgpu_vulkan_lt2_pt_volume_drawn(void)
{
	return volume.pt_volume_drawn;
}

static void fog_sim_decode_color(float packed, float out[3])
{
	uint32_t v = packed > 0.0f ? (uint32_t)(packed + 0.5f) : 0u;

	out[0] = powf((float)((v >> 16) & 255u) / 255.0f, 2.2f);
	out[1] = powf((float)((v >> 8) & 255u) / 255.0f, 2.2f);
	out[2] = powf((float)(v & 255u) / 255.0f, 2.2f);
}

static float fog_sim_clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static int fog_sim_add_injector(struct fog_sim_injector *list, int count,
	const float pos[3], float radius, const float vel[3], float strength,
	float kind, float swirl_up, float cavity, float rim_comp)
{
	struct fog_sim_injector *inj;

	if (count >= FOG_SIM_INJECTORS_MAX)
		return count;
	inj = &list[count];
	inj->pos[0] = pos[0];
	inj->pos[1] = pos[1];
	inj->pos[2] = pos[2];
	inj->radius = radius;
	inj->vel[0] = vel[0];
	inj->vel[1] = vel[1];
	inj->vel[2] = vel[2];
	inj->strength = strength;
	inj->extra[0] = kind;
	inj->extra[1] = swirl_up;
	inj->extra[2] = cavity;
	inj->extra[3] = rim_comp;
	return count + 1;
}

static int fog_sim_gather_injectors(const struct xgpu_vulkan_lt2_frame *frame,
	const float origin[3], float ext_xy, float ext_z, float dt,
	struct fog_sim_injector *out)
{
	const float *eye = frame->pass->camera[0];
	float center_x = origin[0] + 0.5f * ext_xy;
	float center_y = origin[1] + 0.5f * ext_xy;
	float z_min = origin[2] - 1.5f;
	float z_max = origin[2] + ext_z + 1.8f;
	float inv_dt = 1.0f / (dt > 1.0e-3f ? dt : (1.0f / 60.0f));
	struct xgpu_world_rt_sim_agent sim_agents[XGPU_WORLD_RT_SIM_AGENTS];
	uint32_t sim_count = xgpu_vulkan_sim_world_get(sim_agents, XGPU_WORLD_RT_SIM_AGENTS);
	int count = 0;
	int have_local_player = 0;

	/* 0. Exact physics-driven agents from unified sim_world (Phase 1A):
	 *    boots, Warthog wheels, Ghost/Wraith hover-jets, hulls, blasts, projectiles. */
	if (sim_count > 0u)
	{
		uint32_t i;

		for (i = 0u; i < sim_count && count < FOG_SIM_INJECTORS_MAX; i++)
		{
			const struct xgpu_world_rt_sim_agent *a = &sim_agents[i];
			float r = fog_sim_clampf(a->radius > 0.1f ? a->radius : 0.45f, 0.18f, 6.5f);
			float dx = a->pos[0] - center_x;
			float dy = a->pos[1] - center_y;
			float max_h = 0.5f * ext_xy + r + 2.0f;
			float speed2, speed, str;
			float vel[3];

			if (dx * dx + dy * dy > max_h * max_h)
				continue;
			if (a->pos[2] < z_min - r || a->pos[2] > z_max + r)
				continue;

			if ((a->flags & XGPU_WORLD_RT_SIM_AGENT_FLAG_LOCAL_PLAYER) != 0u)
				have_local_player = 1;

			vel[0] = a->vel[0];
			vel[1] = a->vel[1];
			vel[2] = a->vel[2];
			speed2 = vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2];
			if (speed2 > 22.0f * 22.0f)
			{
				float sc = 22.0f / sqrtf(speed2);
				vel[0] *= sc;
				vel[1] *= sc;
				vel[2] *= sc;
				speed2 = 22.0f * 22.0f;
			}
			speed = sqrtf(speed2);
			str = fog_sim_clampf(a->strength > 0.0f ? a->strength : 1.0f, 0.25f, 2.2f);

			if (a->kind == XGPU_WORLD_RT_SIM_AGENT_BLAST)
			{
				float br = fog_sim_clampf(r, 1.2f, 6.5f);
				float v_blast = fog_sim_clampf(10.0f + 8.0f * str + 1.5f * br, 7.0f, 22.0f);
				float zero_vel[3] = { 0.0f, 0.0f, 0.0f };

				count = fog_sim_add_injector(out, count, a->pos, br, zero_vel, v_blast,
					1.0f, 4.4f + 0.80f * br, 0.96f, 1.50f);
				if (count < FOG_SIM_INJECTORS_MAX)
					count = fog_sim_add_injector(out, count, a->pos, br * 0.88f, zero_vel,
						2.6f * str, 3.0f, 2.5f * str, 0.0f, 0.0f);
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_HOVER_JET)
			{
				/* Ghost / Wraith anti-grav downwash carves dramatic billowing fog trenches. */
				float hr = fog_sim_clampf(r * 1.35f, 0.85f, 2.4f);
				float jet_vel[3] = { vel[0], vel[1], vel[2] - 2.4f };

				count = fog_sim_add_injector(out, count, a->pos, hr, jet_vel,
					fog_sim_clampf(str * 1.40f, 1.1f, 2.2f), 0.0f, 1.85f, 0.98f, 1.35f);
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_WHEEL)
			{
				float wr = fog_sim_clampf(r * 1.55f, 0.42f, 1.10f);

				count = fog_sim_add_injector(out, count, a->pos, wr, vel,
					fog_sim_clampf(str * 1.15f, 0.90f, 1.65f), 0.0f, 1.25f, 0.92f, 0.95f);
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_PROJECTILE)
			{
				float pr = fog_sim_clampf(r * 1.45f, 0.42f, 1.05f);

				count = fog_sim_add_injector(out, count, a->pos, pr, vel,
					fog_sim_clampf(str * 1.20f, 0.90f, 1.80f), 2.0f, 0.72f, 0.78f, 0.40f);
			}
			else if (a->kind == XGPU_WORLD_RT_SIM_AGENT_CHASSIS)
			{
				float cr = fog_sim_clampf(r, 0.48f, 2.3f);

				count = fog_sim_add_injector(out, count, a->pos, cr, vel,
					fog_sim_clampf(str, 0.95f, 1.55f), 0.0f, 1.10f, 0.88f, 0.85f);
			}
			else
			{
				/* FOOT: Spartan / Elite / Grunt boots parting floor mist */
				float fr = fog_sim_clampf(r * 1.45f, 0.40f, 0.88f);
				float cav = speed > 0.25f ? 0.94f : 0.48f;

				count = fog_sim_add_injector(out, count, a->pos, fr, vel, str,
					0.0f, 0.90f, cav, 0.80f);
			}
		}
	}

	/* 1. Local player body & feet wake (exact camera eye minus 0.55 wu down into floor fog).
	 *    Always track prev_eye cleanly; inject when sim_world did not already provide local player. */
	{
		float pvel[3] = { 0.0f, 0.0f, 0.0f };
		float ppos[3] = { eye[0], eye[1], eye[2] - 0.55f };
		float speed2 = 0.0f;

		if (volume.fog_sim_prev_eye_valid && !frame->cut)
		{
			float dx = eye[0] - volume.fog_sim_prev_eye[0];
			float dy = eye[1] - volume.fog_sim_prev_eye[1];
			float dz = eye[2] - volume.fog_sim_prev_eye[2];
			float d2 = dx * dx + dy * dy + dz * dz;

			if (d2 < 2.5f * 2.5f)
			{
				pvel[0] = dx * inv_dt;
				pvel[1] = dy * inv_dt;
				pvel[2] = dz * inv_dt;
				speed2 = pvel[0] * pvel[0] + pvel[1] * pvel[1] + pvel[2] * pvel[2];
				if (speed2 > 14.0f * 14.0f)
				{
					float sc = 14.0f / sqrtf(speed2);
					pvel[0] *= sc;
					pvel[1] *= sc;
					pvel[2] *= sc;
				}
			}
		}
		volume.fog_sim_prev_eye[0] = eye[0];
		volume.fog_sim_prev_eye[1] = eye[1];
		volume.fog_sim_prev_eye[2] = eye[2];
		volume.fog_sim_prev_eye_valid = 1;

		if (!have_local_player && ppos[2] >= z_min && ppos[2] <= z_max)
		{
			float moving = speed2 > 0.08f ? 1.0f : 0.0f;
			float body_r = moving > 0.5f ? 0.72f : 0.55f;
			float cavity = moving > 0.5f ? 0.94f : 0.42f;

			count = fog_sim_add_injector(out, count, ppos, body_r, pvel, 1.0f,
				0.0f, 0.85f, cavity, 0.75f);
		}
	}

	/* 2. Grenade explosions, rockets, plasma detonations & vehicle blasts (xgpu_vulkan_lt2_blasts_get). */
	{
		struct xgpu_world_rt_blast blasts[XGPU_WORLD_RT_BLASTS];
		uint32_t blast_count = xgpu_vulkan_lt2_blasts_get(blasts);
		uint32_t i;

		for (i = 0; i < blast_count && count < FOG_SIM_INJECTORS_MAX; i++)
		{
			float dur = blasts[i].duration > 0.15f ? blasts[i].duration : 0.65f;
			float norm_age = blasts[i].age / dur;
			float max_r, dx, dy, max_h;

			if (norm_age < 0.0f || norm_age >= 1.0f)
				continue;
			max_r = fog_sim_clampf(blasts[i].radius > 0.4f ? blasts[i].radius : 2.2f, 1.2f, 6.5f);
			dx = blasts[i].pos[0] - center_x;
			dy = blasts[i].pos[1] - center_y;
			max_h = 0.5f * ext_xy + max_r + 2.0f;
			if (dx * dx + dy * dy > max_h * max_h)
				continue;
			if (blasts[i].pos[2] < z_min - max_r || blasts[i].pos[2] > z_max + max_r)
				continue;

			if (norm_age < 0.45f)
			{
				float t_exp = norm_age / 0.45f;
				float r_shock = max_r * (0.28f + 1.05f * sqrtf(t_exp));
				float v_blast = fog_sim_clampf((1.0f - 0.62f * t_exp) * (14.5f + 2.4f * max_r), 6.0f, 22.0f);
				float zero_vel[3] = { 0.0f, 0.0f, 0.0f };

				count = fog_sim_add_injector(out, count, blasts[i].pos, r_shock, zero_vel, v_blast,
					1.0f, 4.4f + 0.85f * max_r, 0.96f * (1.0f - 0.30f * t_exp),
					1.50f * (1.0f - 0.38f * t_exp));
			}
			if (norm_age >= 0.18f && norm_age < 0.96f && count < FOG_SIM_INJECTORS_MAX)
			{
				float fade = 1.0f - (norm_age - 0.18f) / 0.78f;
				float zero_vel[3] = { 0.0f, 0.0f, 0.0f };

				count = fog_sim_add_injector(out, count, blasts[i].pos, max_r * 0.90f, zero_vel,
					3.0f * fade, 3.0f, 2.8f * fade, 0.0f, 0.0f);
			}
		}
	}

	/* 3. Moving actors & vehicles fallback from live world AO dynamic proxies when sim_world has none. */
	if (sim_count == 0u)
	{
		const struct xgpu_world_ao_block *ao = xgpu_vulkan_world_ao_current();
		struct fog_sim_track next_proxies[FOG_SIM_TRACK_PROXIES];
		int next_count = 0;

		if (ao)
		{
			int total = (int)(ao->parameters[0][3] + 0.5f);
			int dynamic_n = (int)(ao->parameters[1][1] + 0.5f);
			int moving_n = (ao->parameters[1][3] > 0.5f) ? (int)(ao->parameters[1][2] + 0.5f) : dynamic_n;
			int i;

			if (total > XGPU_WORLD_AO_PROXIES_MAXIMUM)
				total = XGPU_WORLD_AO_PROXIES_MAXIMUM;
			if (moving_n > total)
				moving_n = total;
			if (moving_n > FOG_SIM_TRACK_PROXIES)
				moving_n = FOG_SIM_TRACK_PROXIES;

			for (i = 0; i < moving_n; i++)
			{
				int kind = (int)(ao->proxies[i][0][3] + 0.5f);
				int owner = (int)(ao->proxies[i][1][3] + 0.5f);
				float pos[3], r, dx, dy, ex, ey;

				if (kind == 1) /* sphere */
				{
					pos[0] = ao->proxies[i][0][0];
					pos[1] = ao->proxies[i][0][1];
					pos[2] = ao->proxies[i][0][2];
					r = ao->proxies[i][2][0];
				}
				else if (kind == 2) /* capsule */
				{
					float bx = ao->proxies[i][1][0] - ao->proxies[i][0][0];
					float by = ao->proxies[i][1][1] - ao->proxies[i][0][1];
					float bz = ao->proxies[i][1][2] - ao->proxies[i][0][2];

					pos[0] = 0.5f * (ao->proxies[i][0][0] + ao->proxies[i][1][0]);
					pos[1] = 0.5f * (ao->proxies[i][0][1] + ao->proxies[i][1][1]);
					pos[2] = 0.5f * (ao->proxies[i][0][2] + ao->proxies[i][1][2]);
					r = ao->proxies[i][2][0] + 0.30f * sqrtf(bx * bx + by * by + bz * bz);
				}
				else if (kind == 3) /* box */
				{
					float hx = sqrtf(ao->proxies[i][1][0] * ao->proxies[i][1][0] +
						ao->proxies[i][1][1] * ao->proxies[i][1][1] +
						ao->proxies[i][1][2] * ao->proxies[i][1][2]);
					float hy = sqrtf(ao->proxies[i][2][0] * ao->proxies[i][2][0] +
						ao->proxies[i][2][1] * ao->proxies[i][2][1] +
						ao->proxies[i][2][2] * ao->proxies[i][2][2]);

					pos[0] = ao->proxies[i][0][0];
					pos[1] = ao->proxies[i][0][1];
					pos[2] = ao->proxies[i][0][2];
					r = 0.65f * (hx + hy);
				}
				else
					continue;

				r = fog_sim_clampf(r, 0.35f, 2.2f);
				dx = pos[0] - center_x;
				dy = pos[1] - center_y;
				if (dx * dx + dy * dy > (0.5f * ext_xy + r) * (0.5f * ext_xy + r))
					continue;
				if (pos[2] < z_min - r || pos[2] > z_max + r)
					continue;

				/* Skip local player's own proxy if right on top of eye (already injected above). */
				ex = pos[0] - eye[0];
				ey = pos[1] - eye[1];
				if (ex * ex + ey * ey < 0.42f * 0.42f && fabsf(pos[2] - (eye[2] - 0.55f)) < 0.75f)
					continue;

				if (next_count < FOG_SIM_TRACK_PROXIES)
				{
					next_proxies[next_count].pos[0] = pos[0];
					next_proxies[next_count].pos[1] = pos[1];
					next_proxies[next_count].pos[2] = pos[2];
					next_proxies[next_count].owner = owner;
					next_count++;
				}

				if (count < FOG_SIM_INJECTORS_MAX)
				{
					float vel[3] = { 0.0f, 0.0f, 0.0f };
					float best_d2 = 1.6f * 1.6f;
					int best = -1, j;

					for (j = 0; j < volume.proxy_prev_count; j++)
					{
						float px = pos[0] - volume.proxy_prev[j].pos[0];
						float py = pos[1] - volume.proxy_prev[j].pos[1];
						float pz = pos[2] - volume.proxy_prev[j].pos[2];
						float d2 = px * px + py * py + pz * pz;

						if (volume.proxy_prev[j].owner == owner && d2 < best_d2)
						{
							best_d2 = d2;
							best = j;
						}
					}
					if (best < 0)
					{
						for (j = 0; j < volume.proxy_prev_count; j++)
						{
							float px = pos[0] - volume.proxy_prev[j].pos[0];
							float py = pos[1] - volume.proxy_prev[j].pos[1];
							float pz = pos[2] - volume.proxy_prev[j].pos[2];
							float d2 = px * px + py * py + pz * pz;

							if (d2 < 0.85f * 0.85f && d2 < best_d2)
							{
								best_d2 = d2;
								best = j;
							}
						}
					}
					if (best >= 0 && !frame->cut)
					{
						float speed2;

						vel[0] = (pos[0] - volume.proxy_prev[best].pos[0]) * inv_dt;
						vel[1] = (pos[1] - volume.proxy_prev[best].pos[1]) * inv_dt;
						vel[2] = (pos[2] - volume.proxy_prev[best].pos[2]) * inv_dt;
						speed2 = vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2];
						if (speed2 > 18.0f * 18.0f)
						{
							float sc = 18.0f / sqrtf(speed2);
							vel[0] *= sc;
							vel[1] *= sc;
							vel[2] *= sc;
						}
					}
					count = fog_sim_add_injector(out, count, pos, r, vel, r > 0.95f ? 1.25f : 0.95f,
						0.0f, r > 0.95f ? 1.15f : 0.80f, 0.85f, 0.70f);
				}
			}
		}
		volume.proxy_prev_count = next_count;
		if (next_count > 0)
			memcpy(volume.proxy_prev, next_proxies, (size_t)next_count * sizeof(next_proxies[0]));
	}

	/* 4. Live plasma bolts / projectiles & transient bright explosive flashes fallback from lane D lights. */
	if (sim_count == 0u)
	{
		struct xgpu_vulkan_lt2_fog_light lights[FOG_SIM_TRACK_LIGHTS];
		struct fog_sim_track next_lights[FOG_SIM_TRACK_LIGHTS];
		float center[3] = { center_x, center_y, origin[2] + 0.5f * ext_z };
		int nlights = xgpu_vulkan_lt2_lights_fog_impulses(center, 0.5f * ext_xy + 1.5f, z_min, z_max,
			lights, FOG_SIM_TRACK_LIGHTS);
		int next_lcount = 0, i;

		for (i = 0; i < nlights && count < FOG_SIM_INJECTORS_MAX; i++)
		{
			int is_proj = (lights[i].flags & 1u) != 0u;

			if (is_proj)
			{
				float vel[3] = { 0.0f, 0.0f, 0.0f };
				float best_d2 = 3.8f * 3.8f;
				int best = -1, j;

				if (next_lcount < FOG_SIM_TRACK_LIGHTS)
				{
					next_lights[next_lcount].pos[0] = lights[i].pos[0];
					next_lights[next_lcount].pos[1] = lights[i].pos[1];
					next_lights[next_lcount].pos[2] = lights[i].pos[2];
					next_lights[next_lcount].owner = 1;
					next_lcount++;
				}
				for (j = 0; j < volume.light_prev_count; j++)
				{
					float px = lights[i].pos[0] - volume.light_prev[j].pos[0];
					float py = lights[i].pos[1] - volume.light_prev[j].pos[1];
					float pz = lights[i].pos[2] - volume.light_prev[j].pos[2];
					float d2 = px * px + py * py + pz * pz;

					if (d2 < best_d2)
					{
						best_d2 = d2;
						best = j;
					}
				}
				if (best >= 0 && !frame->cut)
				{
					float speed2;

					vel[0] = (lights[i].pos[0] - volume.light_prev[best].pos[0]) * inv_dt;
					vel[1] = (lights[i].pos[1] - volume.light_prev[best].pos[1]) * inv_dt;
					vel[2] = (lights[i].pos[2] - volume.light_prev[best].pos[2]) * inv_dt;
					speed2 = vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2];
					if (speed2 > 20.0f * 20.0f)
					{
						float sc = 20.0f / sqrtf(speed2);
						vel[0] *= sc;
						vel[1] *= sc;
						vel[2] *= sc;
					}
				}
				count = fog_sim_add_injector(out, count, lights[i].pos,
					fog_sim_clampf(0.45f + 0.08f * lights[i].lum, 0.45f, 0.90f),
					vel, 1.15f, 2.0f, 0.65f, 0.72f, 0.35f);
			}
			else if (lights[i].lum >= 1.5f)
			{
				/* Fallback radial blast pulse for transient bright explosions not already in blasts[]. */
				int dup = 0, j;
				float zero_vel[3] = { 0.0f, 0.0f, 0.0f };

				for (j = 0; j < count; j++)
				{
					if (out[j].extra[0] > 0.5f && out[j].extra[0] < 1.5f)
					{
						float dx = out[j].pos[0] - lights[i].pos[0];
						float dy = out[j].pos[1] - lights[i].pos[1];
						float dz = out[j].pos[2] - lights[i].pos[2];

						if (dx * dx + dy * dy + dz * dz < 2.6f * 2.6f)
						{
							dup = 1;
							break;
						}
					}
				}
				if (!dup)
				{
					float br = fog_sim_clampf(lights[i].radius * 0.45f, 1.2f, 3.6f);
					float bs = fog_sim_clampf(6.5f + 1.8f * lights[i].lum, 7.5f, 18.0f);

					count = fog_sim_add_injector(out, count, lights[i].pos, br, zero_vel, bs,
						1.0f, 3.2f, 0.84f, 1.15f);
				}
			}
		}
		volume.light_prev_count = next_lcount;
		if (next_lcount > 0)
			memcpy(volume.light_prev, next_lights, (size_t)next_lcount * sizeof(next_lights[0]));
	}

	return count;
}

int xgpu_vulkan_lt2_fog_sim_step(struct xgpu_vulkan_lt2_frame *frame)
{
	float fog[4][4];
	int fogged, has_planar = 0;
	float plane_len = 0.0f;

	volume_settings();
	volume.pt_volume_drawn = 0;
	if (!frame || !frame->pass || !volume.fog_sim_on || !xgpu_vulkan_lt2_bake_lattice() ||
		xgpu_vulkan_lt2_bake_holding())
	{
		if (frame)
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_FOG_SIM, NULL);
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_VOLUME, NULL);
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_VOLUME, NULL);
		}
		volume.fog_sim_active = 0;
		return 0;
	}

	fogged = xgpu_vulkan_lt_fog_now(frame->pass->camera[0], fog);
	if (fogged)
	{
		plane_len = sqrtf(fog[0][0] * fog[0][0] + fog[0][1] * fog[0][1] + fog[0][2] * fog[0][2]);
		/* Only engage the bounded 3D floor-fog fluid sim on upward-facing floor planes
		 * with bounded depth (<= 20 wu); upside-down ceiling blizzards (b40/c40 snowyfog,
		 * nz = -1, opaque_depth = 120) and deep chasm voids use Halo's analytic fog.glsl. */
		has_planar = (fog[2][1] > 1.0e-4f) && (fog[2][0] > 1.0e-4f) && (fog[1][3] > 1.0e-4f) &&
			(fog[1][3] <= 20.0f) && (plane_len > 0.5f) && ((fog[0][2] / plane_len) > 0.25f);
		/* On b30 (beach biome), the planar fog plane at z=0 (depth ~0.35) is the ocean's
		 * underwater absorption plane handled by lt2_pt_water_under.comp, not air floor fog. */
		if (has_planar)
		{
			uint32_t cb = UINT32_MAX;
			if (xgpu_vulkan_terrain_clutter_ready(&cb) && cb == XGPU_SCENERY_ROCK_BEACH &&
				fabsf(fog[0][3] / plane_len) < 0.15f && fog[1][3] < 0.45f)
				has_planar = 0;
		}
	}
	if (!has_planar)
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_FOG_SIM, NULL);
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_VOLUME, NULL);
		if (volume.fog_sim[0] || volume.fog_sim[1])
			fog_sim_free_resources();
		volume.fog_sim_active = 0;
		return 0;
	}

	/* Allocate double-buffered 512x513 RGBA16F 3D fluid atlas (EXCLUSIVE: never read on vk.async_queue). */
	if (!volume.fog_sim[0] || !volume.fog_sim[1])
	{
		volume.fog_sim[0] = xgpu_vulkan_lt2_image(volume.fog_sim[0], XGPU_VULKAN_FORMAT_RGBA16F,
			FOG_SIM_ATLAS_W, FOG_SIM_TEX_H);
		volume.fog_sim[1] = xgpu_vulkan_lt2_image(volume.fog_sim[1], XGPU_VULKAN_FORMAT_RGBA16F,
			FOG_SIM_ATLAS_W, FOG_SIM_TEX_H);
		volume.fog_sim_valid = 0;
	}
	if (!volume.fog_sim_injectors)
		volume.fog_sim_injectors = xgpu_vulkan_lt2_buffer(16u + FOG_SIM_INJECTORS_MAX * (uint32_t)sizeof(struct fog_sim_injector));
	if (!volume.fog_sim[0] || !volume.fog_sim[1] || !volume.fog_sim_injectors)
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_FOG_SIM, NULL);
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_VOLUME, NULL);
		volume.fog_sim_active = 0;
		return 0;
	}

	{
		const float *eye = frame->pass->camera[0];
		float nx = fog[0][0] / plane_len;
		float ny = fog[0][1] / plane_len;
		float nz = fog[0][2] / plane_len;
		float pd = fog[0][3] / plane_len;
		float fog_depth = fog_sim_clampf(fog[1][3], 0.35f, 6.0f);
		float z_below = fog_sim_clampf(fog_depth * 1.15f, 0.90f, 4.5f);
		float z_above = fog_sim_clampf(fog_depth * 0.70f, 0.55f, 2.0f);
		float ext_z = z_below + z_above;
		float cell_z = ext_z / (float)FOG_SIM_NZ;
		float orig_x = floorf(eye[0] / FOG_SIM_CELL_XY + 0.5f) * FOG_SIM_CELL_XY - 0.5f * FOG_SIM_EXTENT_XY;
		float orig_y = floorf(eye[1] / FOG_SIM_CELL_XY + 0.5f) * FOG_SIM_CELL_XY - 0.5f * FOG_SIM_EXTENT_XY;
		float cx = orig_x + 0.5f * FOG_SIM_EXTENT_XY;
		float cy = orig_y + 0.5f * FOG_SIM_EXTENT_XY;
		float z_plane = (pd - nx * cx - ny * cy) / (fabsf(nz) > 0.25f ? nz : 1.0f);
		float orig_z = z_plane - z_below;
		float origin[3] = { orig_x, orig_y, orig_z };
		float dt = fog_sim_clampf(frame->delta > 0.0f ? frame->delta : (1.0f / 60.0f), 1.0f / 240.0f, 1.0f / 20.0f);
		int reset = !volume.fog_sim_valid || frame->cut;
		struct fog_sim_injector injectors[FOG_SIM_INJECTORS_MAX];
		uint8_t upload_buf[16 + FOG_SIM_INJECTORS_MAX * sizeof(struct fog_sim_injector)];
		uint32_t inj_hdr[4] = { 0u, 0u, 0u, 0u };
		int inj_count;
		struct fog_sim_own own;
		int next = volume.fog_sim_parity ^ 1;
		int written[1] = { LT2_IMAGE_FOG_SIM };
		uint32_t groups[3] = { FOG_SIM_NX / 8u, FOG_SIM_NY / 8u, FOG_SIM_NZ / 2u };

		if (!reset)
		{
			float dx = origin[0] - volume.fog_sim_origin[0];
			float dy = origin[1] - volume.fog_sim_origin[1];
			float dz = origin[2] - volume.fog_sim_origin[2];

			if (dx * dx + dy * dy > 14.0f * 14.0f || fabsf(dz) > 1.5f)
				reset = 1;
		}
		if (reset)
		{
			volume.fog_sim_origin[0] = origin[0];
			volume.fog_sim_origin[1] = origin[1];
			volume.fog_sim_origin[2] = origin[2];
		}

		volume.fog_sim_time += dt;
		inj_count = fog_sim_gather_injectors(frame, origin, FOG_SIM_EXTENT_XY, ext_z, dt, injectors);
		inj_hdr[0] = (uint32_t)inj_count;
		memcpy(upload_buf, inj_hdr, sizeof(inj_hdr));
		if (inj_count > 0)
			memcpy(upload_buf + 16, injectors, (size_t)inj_count * sizeof(injectors[0]));
		xgpu_vulkan_lt2_buffer_write(frame, volume.fog_sim_injectors, 0, upload_buf,
			16u + (uint32_t)inj_count * (uint32_t)sizeof(injectors[0]));
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_FRAME, volume.fog_sim_injectors);

		memset(&own, 0, sizeof(own));
		own.origin_dt[0] = origin[0];
		own.origin_dt[1] = origin[1];
		own.origin_dt[2] = origin[2];
		own.origin_dt[3] = dt;
		own.prev_origin[0] = volume.fog_sim_origin[0];
		own.prev_origin[1] = volume.fog_sim_origin[1];
		own.prev_origin[2] = volume.fog_sim_origin[2];
		own.prev_origin[3] = volume.fog_sim_time;
		own.extent_cell[0] = FOG_SIM_EXTENT_XY;
		own.extent_cell[1] = ext_z;
		own.extent_cell[2] = FOG_SIM_CELL_XY;
		own.extent_cell[3] = cell_z;
		own.plane[0] = nx;
		own.plane[1] = ny;
		own.plane[2] = nz;
		own.plane[3] = pd;
		own.fog_params[0] = fog_depth;
		own.fog_params[1] = z_above;
		own.fog_params[2] = fog[2][1];
		own.fog_params[3] = fog[2][0];
		own.meta[0] = (uint32_t)inj_count;
		own.meta[1] = (uint32_t)(reset ? 1u : 0u);
		own.meta[2] = volume.fog_sim_frames++;
		own.meta[3] = 0u;

		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_VOLUME, reset ? NULL : volume.fog_sim[volume.fog_sim_parity]);
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_FOG_SIM, volume.fog_sim[next]);
		if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_fog_sim.comp", groups, &own, sizeof(own), written, 1))
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_VOLUME, NULL);
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_FOG_SIM, NULL);
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_FRAME, NULL);
			volume.fog_sim_active = 0;
			return 0;
		}
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_VOLUME, NULL);
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_FRAME, NULL);
		volume.fog_sim_parity = next;
		volume.fog_sim_origin[0] = origin[0];
		volume.fog_sim_origin[1] = origin[1];
		volume.fog_sim_origin[2] = origin[2];
		volume.fog_sim_plane[0] = nx;
		volume.fog_sim_plane[1] = ny;
		volume.fog_sim_plane[2] = nz;
		volume.fog_sim_plane[3] = pd;
		volume.fog_sim_params[0] = fog_depth;
		volume.fog_sim_params[1] = fog[2][0];
		volume.fog_sim_params[2] = fog[2][1];
		volume.fog_sim_params[3] = z_above;
		fog_sim_decode_color(fog[2][3], volume.fog_sim_planar_col);
		volume.fog_sim_valid = 1;
		volume.fog_sim_active = 1;
		if (!volume.fog_sim_said)
		{
			host_logf(HOST_LOG_INFO, "vulkan: lt2: interactive 3D floor fog active (%ux%ux%u RGBA16F wall-aware, %.1fx%.1fx%.2f wu, plane z=%.2f, depth=%.2f)",
				FOG_SIM_NX, FOG_SIM_NY, FOG_SIM_NZ, FOG_SIM_EXTENT_XY, FOG_SIM_EXTENT_XY, ext_z, z_plane, fog_depth);
			volume.fog_sim_said = 1;
		}
	}
	return 1;
}

/* ---------- Wave 51C: Data-Driven Outdoor Biome Participating Media Profiles ---------- */

struct volume_biome_profile
{
	float grid_g;           /* first-order froxel/volume_sun anisotropy (0..0.32) */
	float mie_g;            /* forward Mie Henyey-Greenstein anisotropy (0.65..0.82) */
	float rayleigh_tint[3]; /* subtle cool/biome Rayleigh sky in-scatter hue multiplier */
	float mie_tint[3];      /* subtle forward-scattered Mie sun-shaft hue multiplier */
	float shaft_gain;       /* calibrated sun-shaft scattering gain (auto-scaled by day_factor) */
	float cone_min;         /* forward Mie cone cosine threshold for tile culling */
	float strat_ground;     /* extra ground-layer density fraction rho_ground / rho_base */
	float strat_scale_h;    /* exponential scale height H (world units, 1 wu ~ 3 m) */
	float atmo_floor_da;    /* subtle vacuum-air outdoor D_a floor when sky tag leaves fog near zero */
	float atmo_floor_start; /* start distance s (wu) for vacuum-air outdoor floor */
	float atmo_floor_end;   /* opaque distance o (wu) for vacuum-air outdoor floor */
	float aerial_lift;      /* directional physical sky-view horizon aerial perspective blend */
};

static uint16_t volume_float_to_f16(float value)
{
	uint32_t bits, sign, exp, mant;

	memcpy(&bits, &value, sizeof(bits));
	sign = (bits >> 16) & 0x8000u;
	exp = (bits >> 23) & 0xFFu;
	mant = bits & 0x7FFFFFu;
	if (exp == 0u)
		return (uint16_t)sign;
	if (exp == 0xFFu)
		return (uint16_t)(sign | 0x7C00u | (mant ? 1u : 0u));
	if (exp > 142u)
		return (uint16_t)(sign | 0x7BFFu);
	if (exp < 113u)
		return (uint16_t)sign;
	return (uint16_t)(sign | ((exp - 112u) << 10) | ((mant + 0x1000u) >> 13));
}

static uint32_t volume_pack_half2x16(float a, float b)
{
	return (uint32_t)volume_float_to_f16(a) | ((uint32_t)volume_float_to_f16(b) << 16u);
}

static uint32_t volume_pack_unorm4x8(float r, float g, float b, float a)
{
	uint32_t cr = (uint32_t)(fog_sim_clampf(r, 0.0f, 1.0f) * 255.0f + 0.5f);
	uint32_t cg = (uint32_t)(fog_sim_clampf(g, 0.0f, 1.0f) * 255.0f + 0.5f);
	uint32_t cb = (uint32_t)(fog_sim_clampf(b, 0.0f, 1.0f) * 255.0f + 0.5f);
	uint32_t ca = (uint32_t)(fog_sim_clampf(a, 0.0f, 1.0f) * 255.0f + 0.5f);

	return cr | (cg << 8u) | (cb << 16u) | (ca << 24u);
}

static float volume_pack_fog_color(const float lin[3])
{
	uint32_t packed = 0u;
	int k;

	for (k = 0; k < 3; k++)
	{
		float c = fog_sim_clampf(lin[k], 0.0f, 1.0f);
		float srgb = c > 0.0f ? powf(c, 1.0f / 2.2f) : 0.0f;
		uint32_t byte_v = (uint32_t)(fog_sim_clampf(srgb, 0.0f, 1.0f) * 255.0f + 0.5f);

		packed = (packed << 8u) | (byte_v & 255u);
	}
	return (float)packed;
}

static uint32_t volume_detect_biome(void)
{
	uint32_t biome = UINT32_MAX;
	uint32_t gen;

	if (xgpu_vulkan_terrain_clutter_ready(&biome))
		return biome;
	gen = xgpu_vulkan_lt2_materials_scenery_gen();
	if (gen != 0u && gen == volume.biome_gen)
		return volume.biome_cached;
	if (gen != 0u)
	{
		const char *names[XGPU_WORLD_RT_MATERIALS];
		uint32_t m;

		for (m = 0u; m < XGPU_WORLD_RT_MATERIALS; m++)
			names[m] = xgpu_vulkan_lt2_material_name(m);
		biome = xgpu_vulkan_scenery_detect_map_biome(names, XGPU_WORLD_RT_MATERIALS);
		volume.biome_gen = gen;
		volume.biome_cached = biome;
	}
	return biome;
}

static const char *volume_biome_name(uint32_t biome)
{
	switch (biome)
	{
	case XGPU_SCENERY_ROCK_BEACH:    return "beach";
	case XGPU_SCENERY_ROCK_DESERT:   return "desert";
	case XGPU_SCENERY_ROCK_FOREST:   return "forest";
	case XGPU_SCENERY_ROCK_SNOW:     return "snow";
	case XGPU_SCENERY_ROCK_VOLCANIC: return "volcanic";
	default:                         return "generic";
	}
}

/* Auto-detect day vs starlit night purely from Halo's actual sky radiance, fog color,
 * and physical sky night_factor — zero hardcoded map names. */
static float volume_day_factor(const float sky_mean[3], const float atmo_rgb[3], int has_atmo)
{
	float sky_lum = 0.2126f * sky_mean[0] + 0.7152f * sky_mean[1] + 0.0722f * sky_mean[2];
	float lum_day = fog_sim_clampf((sky_lum - 0.06f) / 0.28f, 0.0f, 1.0f);

	if (has_atmo)
	{
		float atm_lum = 0.2126f * atmo_rgb[0] + 0.7152f * atmo_rgb[1] + 0.0722f * atmo_rgb[2];
		float atm_day = fog_sim_clampf((atm_lum - 0.08f) / 0.28f, 0.0f, 1.0f);

		if (atm_day > lum_day)
			lum_day = 0.5f * (lum_day + atm_day);
	}
	if (xgpu_vulkan_lt_sky_atmo_active())
	{
		float sky_day = fog_sim_clampf(1.0f - xgpu_vulkan_lt_sky_atmo_night_factor(), 0.0f, 1.0f);

		return 0.70f * sky_day + 0.30f * lum_day;
	}
	return lum_day;
}

static float volume_floor_z(const float eye[3], const float fog[4][4], uint32_t biome)
{
	float plen = sqrtf(fog[0][0] * fog[0][0] + fog[0][1] * fog[0][1] + fog[0][2] * fog[0][2]);

	/* Coastal/island maps (b30, deathisland): anchor the marine-layer haze directly at water_z
	 * so sea-level mist hugs the ocean horizon seamlessly into the physical sky dome. */
	if (biome == XGPU_SCENERY_ROCK_BEACH && volume.water_sim_z_valid)
		return fog_sim_clampf(volume.water_sim_z, eye[2] - 32.0f, eye[2] + 4.0f);
	if (fog[2][1] > 1.0e-4f && plen > 0.5f && (fog[0][2] / plen) > 0.25f)
	{
		float z_pl = (fog[0][3] - fog[0][0] * eye[0] - fog[0][1] * eye[1]) / fog[0][2];

		return fog_sim_clampf(z_pl, eye[2] - 24.0f, eye[2] + 8.0f);
	}
	return eye[2] - 2.0f;
}

static int volume_fog_is_dense(const float eye[3], const float fog[4][4], float z_floor)
{
	float span = fog[1][1] - fog[1][0];
	float sigma_atmo = (fog[1][2] > 1.0e-4f && span > 1.0f) ? (fog[1][2] / span) : 0.0f;
	int near_floor_mist = (fog[2][1] >= 0.35f) && (fog[1][3] > 1.0e-4f) && (fog[1][3] <= 3.5f) &&
		(fabsf(eye[2] - z_floor) <= 6.0f);

	return (sigma_atmo >= 0.018f) || near_floor_mist;
}

static void volume_biome_profile_get(uint32_t biome, float day_factor, int dense_fog,
	struct volume_biome_profile *out)
{
	static const struct volume_biome_profile base_profiles[6] = {
		/* BEACH (b30, deathisland): tightly stratified sunlit marine-layer sea-mist hugging water_z
		 * with tight sky-view horizon coupling so the distant ocean dissolves seamlessly into sea haze */
		{
			0.25f, 0.78f,
			{ 0.84f, 0.99f, 1.18f }, { 1.14f, 1.04f, 0.88f },
			0.42f, 0.24f, 0.85f, 8.0f, 0.18f, 22.0f, 260.0f, 0.54f
		},
		/* DESERT / CANYON (bloodgulch sunlit, a50 night auto-adapted below): higher warm dust scale
		 * height & golden aerial perspective separating foreground, midground, and canyon ridges */
		{
			0.26f, 0.79f,
			{ 1.06f, 0.97f, 0.92f }, { 1.22f, 1.03f, 0.80f },
			0.44f, 0.24f, 0.65f, 18.0f, 0.20f, 18.0f, 250.0f, 0.48f
		},
		/* FOREST / VALLEY (a30, timberland, beavercreek; c10 dense swamp auto-adapted below):
		 * crisp temperate Rayleigh zenith with soft humid valley mist for distant Forerunner monoliths */
		{
			0.24f, 0.75f,
			{ 0.86f, 0.99f, 1.15f }, { 1.12f, 1.02f, 0.86f },
			0.40f, 0.26f, 0.72f, 14.0f, 0.19f, 20.0f, 260.0f, 0.44f
		},
		/* SNOW (b40, c40 outdoor, sidewinder, icefields): crisp high-altitude cold-azure aerial
		 * perspective (dense chasm snow fog auto-preserved conservatively below for b40 BSP 0) */
		{
			0.24f, 0.74f,
			{ 0.82f, 0.95f, 1.22f }, { 0.90f, 0.98f, 1.14f },
			0.26f, 0.28f, 0.75f, 14.0f, 0.18f, 18.0f, 250.0f, 0.44f
		},
		/* VOLCANIC (d20): smoky warm-ash aerial haze with cohesive horizon fade */
		{
			0.22f, 0.70f,
			{ 1.08f, 0.96f, 0.88f }, { 1.18f, 0.96f, 0.78f },
			0.26f, 0.28f, 0.80f, 14.0f, 0.16f, 18.0f, 240.0f, 0.36f
		},
		/* GENERIC / CUSTOM EDITION fallback */
		{
			0.22f, 0.72f,
			{ 0.92f, 0.98f, 1.10f }, { 1.08f, 1.02f, 0.92f },
			0.24f, 0.28f, 0.50f, 16.0f, 0.14f, 24.0f, 300.0f, 0.36f
		}
	};
	uint32_t idx = biome <= XGPU_SCENERY_ROCK_VOLCANIC ? biome : 5u;
	float night = 1.0f - fog_sim_clampf(day_factor, 0.0f, 1.0f);

	*out = base_profiles[idx];

	/* Dense alpine/chasm snow fog (e.g. b40 BSP 0 chasm blizzard): keep exact conservative
	 * Wave 51 parameters so authored chasm mist stays silky and artifact-free. */
	if (biome == XGPU_SCENERY_ROCK_SNOW && dense_fog)
	{
		out->mie_g = 0.72f;
		out->rayleigh_tint[0] = 0.88f;
		out->rayleigh_tint[1] = 0.96f;
		out->rayleigh_tint[2] = 1.16f;
		out->mie_tint[0] = 0.92f;
		out->mie_tint[1] = 0.98f;
		out->mie_tint[2] = 1.12f;
		out->atmo_floor_da = 0.16f;
		out->atmo_floor_end = 260.0f;
		out->aerial_lift = 0.30f;
	}

	/* Nighttime snow canyons (e.g. c40 Two Betrayals): smoothly relax floor-hugging stratification
	 * so deep dark snow chasms stay crisp without over-weighting occluded floor slices; b40 daytime
	 * snow (day_factor ~ 1.0, night < 0.15) stays 100% untouched. */
	if (biome == XGPU_SCENERY_ROCK_SNOW && night > 0.15f)
	{
		float nw = fog_sim_clampf((night - 0.15f) / 0.65f, 0.0f, 1.0f);

		out->strat_ground *= (1.0f - 0.45f * nw);
		out->aerial_lift *= (1.0f - 0.40f * nw);
	}

	/* Forest biome with dense authored BSP fog/planar swamp mist (e.g. c10):
	 * daytime dense forests deepen height-stratified ground mist & forward canopy shaft anisotropy;
	 * dark overcast night swamps (c10, day_factor = 0) smoothly preserve Bungie's cool blue-violet
	 * mist chromaticity (instead of emerald-green shift) and avoid 2.15x dark floor over-weighting. */
	if (biome == XGPU_SCENERY_ROCK_FOREST && dense_fog)
	{
		float nw = fog_sim_clampf((night - 0.15f) / 0.65f, 0.0f, 1.0f);

		out->grid_g = 0.27f * (1.0f - nw) + 0.20f * nw;
		out->mie_g = 0.78f * (1.0f - nw) + 0.68f * nw;
		out->rayleigh_tint[0] = 0.86f * (1.0f - nw) + 0.98f * nw;
		out->rayleigh_tint[1] = 1.02f * (1.0f - nw) + 0.97f * nw;
		out->rayleigh_tint[2] = 1.06f * (1.0f - nw) + 1.05f * nw;
		out->mie_tint[0] = 0.96f * (1.0f - nw) + 0.98f * nw;
		out->mie_tint[1] = 1.04f * (1.0f - nw) + 0.98f * nw;
		out->mie_tint[2] = 0.96f * (1.0f - nw) + 1.04f * nw;
		out->shaft_gain = 0.34f;
		out->cone_min = 0.22f;
		out->strat_ground = 1.15f * (1.0f - nw) + 0.45f * nw;
		out->strat_scale_h = 10.0f;
		out->aerial_lift = 0.34f * (1.0f - nw) + 0.18f * nw;
	}

	/* Desert/canyon biome on dark starlit night skies (e.g. a50): transition smoothly from warm
	 * daytime canyon dust to cool starlit night clarity so dark night contrast stays razor-sharp. */
	if (biome == XGPU_SCENERY_ROCK_DESERT && night > 0.15f)
	{
		float nw = fog_sim_clampf((night - 0.15f) / 0.65f, 0.0f, 1.0f);

		out->grid_g = out->grid_g * (1.0f - nw) + 0.20f * nw;
		out->mie_g = out->mie_g * (1.0f - nw) + 0.68f * nw;
		out->rayleigh_tint[0] = out->rayleigh_tint[0] * (1.0f - nw) + 0.86f * nw;
		out->rayleigh_tint[1] = out->rayleigh_tint[1] * (1.0f - nw) + 0.94f * nw;
		out->rayleigh_tint[2] = out->rayleigh_tint[2] * (1.0f - nw) + 1.18f * nw;
		out->mie_tint[0] = out->mie_tint[0] * (1.0f - nw) + 0.92f * nw;
		out->mie_tint[1] = out->mie_tint[1] * (1.0f - nw) + 0.96f * nw;
		out->mie_tint[2] = out->mie_tint[2] * (1.0f - nw) + 1.12f * nw;
		out->strat_ground *= (1.0f - 0.55f * nw);
		out->atmo_floor_da = out->atmo_floor_da * (1.0f - nw) + 0.08f * nw;
		out->aerial_lift *= (1.0f - 0.45f * nw);
	}
}

/* Pre-DLSS-RR Stochastic Path-Traced Participating Media pass (lt/lt2_pt_volume.comp).
 * Runs in PT mode for interactive planar floor fog (Chill Out, c10, a50, d20) AND/OR
 * outdoor shadowed atmospheric sun shafts (a30, b30, c10, b40, Blood Gulch; controlled by
 * HALO_PT_SUN_SHAFTS, default ON unless "0"). Zero GPU cost (0.00 ms) indoors without planar fog. */
int xgpu_vulkan_lt2_pt_volume_draw(struct xgpu_vulkan_lt2_frame *frame, int has_sharc)
{
	struct pt_volume_own own;
	struct xgpu_vulkan_capabilities vcaps;
	struct volume_biome_profile prof;
	float fog[4][4];
	float sky_mean[3] = { 0.0f, 0.0f, 0.0f };
	float atmo_rgb[3] = { 0.0f, 0.0f, 0.0f };
	uint32_t lamp_count = 0u, flags = 0u, groups[3], biome = UINT32_MAX;
	int written[1] = { LT2_IMAGE_PT_VOLUME };
	int has_planar = 0, has_sun_shafts = 0, has_sun = 0, indoor_only = 0, fogged = 0;
	int dense_fog = 0;
	float atmo_lit = 0.0f, day_factor = 1.0f, z_floor = 0.0f;

	volume_settings();
	volume.pt_volume_drawn = 0;
	if (!frame || !frame->pass || !xgpu_vulkan_pt_on())
	{
		if (frame)
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_VOLUME, NULL);
		return 0;
	}
	if (frame->rectangle[2] <= frame->rectangle[0] || frame->rectangle[3] <= frame->rectangle[1])
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_VOLUME, NULL);
		return 0;
	}

	memset(fog, 0, sizeof(fog));
	fogged = xgpu_vulkan_lt_fog_now(frame->pass->camera[0], fog);
	indoor_only = (xgpu_vulkan_lt2_sky_pvs_culled() != 0) || xgpu_vulkan_lt2_lights_sun_absent_steady();
	has_planar = volume.fog_sim_active && volume.fog_sim_valid && volume.fog_sim[volume.fog_sim_parity] != NULL;
	has_sun = frame->common && frame->common->lane[LT2_LANE_LIGHTS][0] > 0u &&
		!indoor_only && !xgpu_vulkan_lt2_sun_absent();
	xgpu_vulkan_lt2_sky_tag_mean(sky_mean);
	if (fogged && fog[1][2] > 1.0e-4f)
		fog_sim_decode_color(fog[2][2], atmo_rgb);
	biome = volume_detect_biome();
	z_floor = volume_floor_z(frame->pass->camera[0], fog, biome);
	dense_fog = volume_fog_is_dense(frame->pass->camera[0], fog, z_floor);
	day_factor = volume_day_factor(sky_mean, atmo_rgb, fogged && fog[1][2] > 1.0e-4f);
	volume_biome_profile_get(biome, day_factor, dense_fog, &prof);

	if (volume.sun_shafts_on && has_sun && xgpu_vulkan_lt2_bake_lattice() && !xgpu_vulkan_lt2_bake_holding())
	{
		xgpu_vulkan_capabilities(&vcaps);
		if (vcaps.pt_recommended || volume.sun_shafts_forced)
		{
			float floor_da = prof.atmo_floor_da * (0.45f + 0.55f * day_factor);

			atmo_lit = fogged ? (volume.lit >= 0.0f ? volume.lit : fog[3][1])
				: (volume.lit >= 0.0f ? volume.lit : 1.0f);
			if (fogged && fog[1][2] > 0.02f && fog[1][1] > fog[1][0] + 1.0f && atmo_lit > 0.05f)
			{
				if (fog[1][2] < floor_da)
					fog[1][2] = floor_da;
				has_sun_shafts = 1;
			}
			else if (floor_da > 0.02f && atmo_lit > 0.05f)
			{
				/* Vacuum-air outdoor map: synthesize gentle far-ranged outdoor shaft medium. */
				fog[1][0] = prof.atmo_floor_start;
				fog[1][1] = prof.atmo_floor_end;
				fog[1][2] = floor_da;
				atmo_rgb[0] = sky_mean[0] > 1.0e-4f ? sky_mean[0] : 0.45f;
				atmo_rgb[1] = sky_mean[1] > 1.0e-4f ? sky_mean[1] : 0.52f;
				atmo_rgb[2] = sky_mean[2] > 1.0e-4f ? sky_mean[2] : 0.62f;
				has_sun_shafts = 1;
			}
		}
	}

	if (!has_planar && !has_sun_shafts)
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_VOLUME, NULL);
		if (volume.pt_volume)
		{
			xgpu_vulkan_lt2_image_free(volume.pt_volume);
			volume.pt_volume = NULL;
		}
		return 0;
	}

	volume.pt_volume = xgpu_vulkan_lt2_image(volume.pt_volume, XGPU_VULKAN_FORMAT_RGBA16F,
		frame->width, frame->height);
	if (!volume.pt_volume)
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_VOLUME, NULL);
		return 0;
	}

	memset(&own, 0, sizeof(own));
	if (has_sun)
		flags |= 16u; /* VOL_FLAG_SUN */

	if (has_planar)
	{
		struct xgpu_vulkan_buffer *lamps = xgpu_vulkan_lt2_bake_lamps();
		struct xgpu_vulkan_buffer *lamp_bvh = xgpu_vulkan_lt2_bake_lamp_bvh();
		struct xgpu_vulkan_buffer *regir = xgpu_vulkan_lt2_pt_regir();

		lamp_count = xgpu_vulkan_lt2_bake_lamp_count();
		flags |= 32u; /* VOL_FLAG_PLANAR */
		if (lamps && lamp_count > 0u)
		{
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, lamps);
			if (regir)
			{
				xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_VIS, regir);
				flags |= 1u; /* VOL_FLAG_REGIR */
			}
			if (lamp_bvh)
			{
				xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_MOVERS + 0, lamp_bvh);
				flags |= 2u; /* VOL_FLAG_BVH */
			}
		}
		if (has_sharc)
			flags |= 4u; /* VOL_FLAG_SHARC */
		if (frame->common && frame->common->lane[LT2_LANE_LIGHTS][1] > 0u)
			flags |= 8u; /* VOL_FLAG_DYN_LIGHTS */

		memcpy(own.plane, volume.fog_sim_plane, sizeof(own.plane));
		memcpy(own.fog_params, volume.fog_sim_params, sizeof(own.fog_params));
		own.planar_col[0] = volume.fog_sim_planar_col[0];
		own.planar_col[1] = volume.fog_sim_planar_col[1];
		own.planar_col[2] = volume.fog_sim_planar_col[2];
		own.planar_col[3] = indoor_only ? 1.0f : 0.0f;
		own.sky_open[0] = sky_mean[0];
		own.sky_open[1] = sky_mean[1];
		own.sky_open[2] = sky_mean[2];
		if (!indoor_only && !(own.sky_open[0] > 1.0e-5f || own.sky_open[1] > 1.0e-5f || own.sky_open[2] > 1.0e-5f) &&
			(flags & 16u) == 0u)
		{
			indoor_only = 1;
			own.planar_col[3] = 1.0f;
		}
		/* Sunless dense outdoor planar mist (e.g. c10 swamp fog): lt2_pt_volume.comp weights the
		 * diffuse sky hemisphere by 0.45 * sky_vis assuming a narrow sun carries the remaining 0.55.
		 * With no narrow sun (suns=0), open sky loses 55% and canopy-shaded mist loses 90% of Halo's
		 * authored planar mist radiance; compensate cleanly (planar_albedo stays scale-invariant for
		 * local lamps since max_ch(pln_col) >> open_lum on c10). */
		if (!indoor_only && !has_sun && dense_fog)
		{
			own.planar_col[0] *= 1.85f;
			own.planar_col[1] *= 1.85f;
			own.planar_col[2] *= 1.85f;
		}
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_FOG_SIM, volume.fog_sim[volume.fog_sim_parity]);
	}

	if (has_sun_shafts)
	{
		float lit_clamped = atmo_lit > 1.0f ? 1.0f : atmo_lit;
		float day_gain = dense_fog ? (0.45f + 0.55f * day_factor) : (0.28f + 0.72f * day_factor);
		float tinted[3] = {
			atmo_rgb[0] * prof.mie_tint[0],
			atmo_rgb[1] * prof.mie_tint[1],
			atmo_rgb[2] * prof.mie_tint[2]
		};
		float raw_lum = 0.2126f * atmo_rgb[0] + 0.7152f * atmo_rgb[1] + 0.0722f * atmo_rgb[2];
		float tint_lum = 0.2126f * tinted[0] + 0.7152f * tinted[1] + 0.0722f * tinted[2];
		float norm = (raw_lum > 1.0e-4f && tint_lum > 1.0e-4f) ? (raw_lum / tint_lum) : 1.0f;

		flags |= 64u; /* VOL_FLAG_SUN_SHAFTS */
		own.atmo_params[0] = fog[1][0]; /* atmospheric start distance */
		own.atmo_params[1] = fog[1][1]; /* atmospheric opaque distance */
		own.atmo_params[2] = fog[1][2]; /* atmospheric max density D_a */
		own.atmo_params[3] = prof.shaft_gain * lit_clamped * day_gain;
		own.atmo_col[0] = tinted[0] * norm;
		own.atmo_col[1] = tinted[1] * norm;
		own.atmo_col[2] = tinted[2] * norm;
		own.atmo_col[3] = prof.cone_min;
	}

	own.strata[0] = indoor_only ? 0.72f : prof.mie_g;
	own.strata[1] = indoor_only ? 0.0f : prof.strat_ground;
	own.strata[2] = (indoor_only || !(prof.strat_scale_h > 0.5f)) ? 0.0f : (1.0f / prof.strat_scale_h);
	own.strata[3] = z_floor;

	own.seed[0] = (uint32_t)xgpu_vulkan_frame_number();
	own.seed[1] = flags;
	own.seed[2] = lamp_count;
	own.seed[3] = 0u;

	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_VOLUME, volume.pt_volume);
	{
		int integrated_tier;
		uint32_t pt_vol_spec;
		int rect_w = frame->rectangle[2] - frame->rectangle[0];
		int rect_h = frame->rectangle[3] - frame->rectangle[1];
		char key[40];

		xgpu_vulkan_capabilities(&vcaps);
		integrated_tier = !vcaps.pt_recommended && !xgpu_vulkan_lt2_photo_mode_active() &&
			!xgpu_vulkan_lt2_pt_unbiased();
		pt_vol_spec = (has_planar ? 1u : 0u) | (has_sun_shafts ? 2u : 0u) | (integrated_tier ? 4u : 0u);
		groups[0] = integrated_tier
			? (uint32_t)(((rect_w + 1) / 2) + 7) / 8u
			: (uint32_t)(rect_w + 7) / 8u;
		groups[1] = (uint32_t)(rect_h + 7) / 8u;
		groups[2] = 1u;

		snprintf(key, sizeof(key), "lt2_pt_volume.comp@%x", pt_vol_spec);
		if (!xgpu_vulkan_lt2_dispatch(frame, key, groups, &own, sizeof(own), written, 1))
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PT_VOLUME, NULL);
			return 0;
		}
	}
	volume.pt_volume_drawn = 1;
	return 1;
}

int xgpu_vulkan_lt2_volume_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	struct volume_own own;
	struct volume_biome_profile prof;
	float fog[4][4];
	float atmo_rgb[3] = { 0.0f, 0.0f, 0.0f };
	uint32_t groups[3], biome = UINT32_MAX;
	int written[3] = { VOLUME_GRID, VOLUME_EDGES, LT2_IMAGE_OWN_LIGHTS + 3 }, fogged, reproj;
	int indoor_only, sun_absent_steady, dense_fog = 0;
	float lit, grid_g, day_factor = 1.0f, z_floor = 0.0f;

	volume.sun_now = 0;
	volume_settings();
	if (!frame->pass)
		return 0;
	memset(&own, 0, sizeof(own));
	memset(fog, 0, sizeof(fog));
	fogged = xgpu_vulkan_lt_fog_now(frame->pass->camera[0], fog);
	xgpu_vulkan_lt_fog_screen_now(own.screen);
	memcpy(own.corners, frame->pass->corners, sizeof(own.corners));
	xgpu_vulkan_lt2_sky_tag_mean(own.sky);
	sun_absent_steady = xgpu_vulkan_lt2_lights_sun_absent_steady();
	/* Treat enclosed indoor rooms whose BSP PVS leaks a distant sky cluster (0 sky & 0 sun rays
	 * for >= 3 frames, e.g. c40 BSP 2 Control Room & hallway) as indoor_only so authored indoor
	 * fog uses indoor_ref=0.22 + ambient floor instead of dividing by phantom outdoor sky/sun
	 * and turning into black extinction. */
	indoor_only = (xgpu_vulkan_lt2_sky_pvs_culled() != 0) || sun_absent_steady;
	own.sky[3] = indoor_only ? 1.0f : 0.0f;

	if (!indoor_only)
	{
		float sky_lum = 0.2126f * own.sky[0] + 0.7152f * own.sky[1] + 0.0722f * own.sky[2];
		float floor_da;

		if (fogged && fog[1][2] > 1.0e-4f)
			fog_sim_decode_color(fog[2][2], atmo_rgb);
		biome = volume_detect_biome();
		z_floor = volume_floor_z(frame->pass->camera[0], fog, biome);
		dense_fog = volume_fog_is_dense(frame->pass->camera[0], fog, z_floor);
		day_factor = volume_day_factor(own.sky, atmo_rgb, fogged && fog[1][2] > 1.0e-4f);
		volume_biome_profile_get(biome, day_factor, dense_fog, &prof);
		floor_da = prof.atmo_floor_da * (0.45f + 0.55f * day_factor);

		if (xgpu_vulkan_lt2_bake_lattice() && (sky_lum > 0.01f || xgpu_vulkan_lt_sky_atmo_active()))
		{
			/* Never synthesize fake outdoor aerial perspective inside enclosed indoor rooms
			 * where Halo's BSP PVS leaks a far sky cluster (sun_absent_steady == 1, e.g. c40_hall). */
			if (!fogged && floor_da > 0.02f && !sun_absent_steady)
			{
				/* Vacuum-air outdoor map: synthesize subtle far-ranged biome aerial perspective
				 * derived from the map's own sky luminance (zero near washout, zero indoor leak). */
				float synth_col[3];
				float base_s = sky_lum > 0.02f ? 1.0f : 0.28f;

				synth_col[0] = (sky_lum > 0.02f ? own.sky[0] : base_s) * prof.rayleigh_tint[0];
				synth_col[1] = (sky_lum > 0.02f ? own.sky[1] : base_s) * prof.rayleigh_tint[1];
				synth_col[2] = (sky_lum > 0.02f ? own.sky[2] : base_s) * prof.rayleigh_tint[2];
				fog[1][0] = prof.atmo_floor_start;
				fog[1][1] = prof.atmo_floor_end;
				fog[1][2] = floor_da;
				fog[2][2] = volume_pack_fog_color(synth_col);
				fog[3][1] = 1.0f;
				fogged = 1;
			}
			else if (fogged && fog[1][2] > 1.0e-4f && fog[1][2] < floor_da)
			{
				fog[1][2] = floor_da;
			}
		}
		grid_g = volume.g_override ? volume.g : prof.grid_g;
	}
	else
	{
		memset(&prof, 0, sizeof(prof));
		prof.mie_g = 0.72f;
		prof.rayleigh_tint[0] = 1.0f;
		prof.rayleigh_tint[1] = 1.0f;
		prof.rayleigh_tint[2] = 1.0f;
		grid_g = volume.g;
	}
	own.mode[2] = grid_g;

	if (!fogged && !(own.screen[2] > 0.0f || own.screen[1] > own.screen[0]))
	{
		/* (no fog: not this lane's grid left bound from a frame before,
		where lane D binds none of its own; the beams in the air still
		drawn, in clear air) */
		volume.grid_fresh = 1;
		volume.grid_cache_valid = 0;
		if (xgpu_vulkan_lt_grid_bound(volume.grid))
			xgpu_vulkan_lt_grid_set(NULL);
		volume.sun_now = volume_pixels(frame, &own);
		volume.sky_drawn_hint = 0;
		return 0;
	}
	/* Wave 61B: RGBA16F halves volume.grid VRAM & write bandwidth (59 MB -> 29.5 MB/frame);
	 * linearized fog colours live in row-last texels 7..9 so no RGB8 uint overflows FP16. */
	{
		struct xgpu_vulkan_image *prev_grid = volume.grid;
		struct xgpu_vulkan_image *prev_edges = volume.edges;

		volume.grid = xgpu_vulkan_lt2_image(volume.grid, XGPU_VULKAN_FORMAT_RGBA16F, 4 * XGPU_LT_GRID_WIDTH,
			XGPU_LT_GRID_ROWS);
		volume.edges = xgpu_vulkan_lt2_image(volume.edges, XGPU_VULKAN_FORMAT_RGBA32_UINT, XGPU_LT_GRID_WIDTH,
			XGPU_LT_GRID_HEIGHT);
		if (!volume.grid || !volume.edges)
			return 0;
		if (volume.grid != prev_grid || volume.edges != prev_edges || frame->cut)
		{
			volume.grid_fresh = 1;
			volume.grid_cache_valid = 0;
		}
	}
	xgpu_vulkan_lt2_set_image(frame, VOLUME_GRID, volume.grid);
	xgpu_vulkan_lt2_set_image(frame, VOLUME_EDGES, volume.edges);
	if (fogged)
	{
		memcpy(own.plane, fog[0], sizeof(own.plane));
		memcpy(own.atmospheric, fog[1], sizeof(own.atmospheric));
		memcpy(own.planar, fog[2], sizeof(own.planar));
	}
	/* (the level's share, as the game sent it with the fog, or the setting's) */
	lit = volume.lit >= 0.0f ? volume.lit : fog[3][1];
	own.mode[0] = lit;
	own.mode[1] = fog[3][0];
	/* Pack height-stratification & biome aerial metadata into lt2_volume_grid.comp's unused slots
	 * (volume_pixels overwrites own.mode[3] and own.sun[1..2] afterwards for lt2_volume_sun.comp). */
	{
		float inv_h = (!indoor_only && prof.strat_scale_h > 0.5f) ? (1.0f / prof.strat_scale_h) : 0.0f;
		uint32_t strat_bits = indoor_only ? 0u : volume_pack_half2x16(prof.strat_ground, inv_h);
		uint32_t tint_bits = indoor_only
			? volume_pack_unorm4x8(0.5f, 0.5f, 0.5f, 0.72f)
			: volume_pack_unorm4x8(prof.rayleigh_tint[0] * 0.5f, prof.rayleigh_tint[1] * 0.5f,
				prof.rayleigh_tint[2] * 0.5f, prof.mie_g);
		int32_t z_bits = 0;

		memcpy(&own.mode[3], &strat_bits, sizeof(strat_bits));
		memcpy(&z_bits, &z_floor, sizeof(z_bits));
		own.sun[1] = z_bits;
		own.sun[2] = (int32_t)tint_bits;
		own.sky[3] = indoor_only ? 1.0f : -prof.aerial_lift;
	}
	own.sun[0] = (fogged && lit > 0.0f && volume.sun_on && frame->common->lane[LT2_LANE_LIGHTS][0] != 0 &&
		!indoor_only && !xgpu_vulkan_lt2_sun_absent() && !sun_absent_steady) ?
		(int32_t)xgpu_vulkan_lt2_lights_air_stamp() : 0;
	reproj = xgpu_vulkan_lt2_lights_air_reprojected();
	{
		uint32_t air_gen = xgpu_vulkan_lt2_lights_air_generation();
		uint32_t emit_gen = xgpu_vulkan_lt2_lights_emitters_generation();
		struct volume_own own_key = own;
		int reuse_grid;

		own_key.sun[3] = 0;
		reuse_grid = volume.grid_cache_valid && !volume.grid_fresh && !frame->cut &&
			!reproj && frame->common &&
			air_gen == volume.grid_cache_air_gen &&
			emit_gen == volume.grid_cache_emit_gen &&
			frame->common->lane[LT2_LANE_LIGHTS][0] == volume.grid_cache_suns &&
			volume.grid_cache_age < 7 &&
			frame->seconds >= volume.grid_cache_seconds &&
			(frame->seconds - volume.grid_cache_seconds) < 0.18f &&
			pt_camera_unjittered_equal(frame->pass->camera, volume.grid_cache_camera) &&
			memcmp(frame->pass->corners, volume.grid_cache_corners, sizeof(volume.grid_cache_corners)) == 0 &&
			memcmp(&own_key, &volume.grid_cache_own, sizeof(own_key)) == 0;
		if (reuse_grid)
		{
			volume.grid_cache_age++;
		}
		else
		{
			uint32_t grid_spec = (!indoor_only ? 1u : 0u) | (reproj ? 2u : 0u) |
				((own.screen[2] > 0.0f || own.screen[1] > own.screen[0]) ? 4u : 0u);
			char grid_key[40];

			own.sun[3] = (reproj ? 1 : 0) | (volume.grid_fresh ? 2 : 0);
			groups[0] = (XGPU_LT_GRID_WIDTH + 7) / 8;
			groups[1] = (XGPU_LT_GRID_HEIGHT + 1 + 7) / 8;
			groups[2] = 1;
			snprintf(grid_key, sizeof(grid_key), "lt2_volume_grid.comp@%x", grid_spec);
			if (!xgpu_vulkan_lt2_dispatch(frame, grid_key, groups, &own, sizeof(own), written,
				(reproj && own.sun[0] > 0) ? 3 : 2))
			{
				volume.grid_fresh = 1;
				volume.grid_cache_valid = 0;
				if (xgpu_vulkan_lt_grid_bound(volume.grid))
					xgpu_vulkan_lt_grid_set(NULL);
				return 0;
			}
			volume.grid_fresh = 0;
			volume.grid_cache_valid = 1;
			volume.grid_cache_age = 0;
			volume.grid_cache_air_gen = air_gen;
			volume.grid_cache_emit_gen = emit_gen;
			volume.grid_cache_suns = frame->common ? frame->common->lane[LT2_LANE_LIGHTS][0] : 0u;
			volume.grid_cache_seconds = frame->seconds;
			memcpy(volume.grid_cache_camera, frame->pass->camera, sizeof(volume.grid_cache_camera));
			memcpy(volume.grid_cache_corners, frame->pass->corners, sizeof(volume.grid_cache_corners));
			volume.grid_cache_own = own_key;
		}
	}
	/* (the first sun at the lighting's resolution where the cells do not
	agree, with fog to light and the sun's visibility lane D wrote (own.sun's
	stamp, 0 none), and the beams) */
	volume.sun_now = volume_pixels(frame, &own);
	volume.sky_drawn_hint = 0;
	xgpu_vulkan_lt_grid_set(volume.grid);
	if (!volume.said || lit != volume.said_lit)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the lit air drawn (biome %s, %s, g %.2f, mie %.2f, strat %.2f/%.0fwu, "
			"atmo %.2f [%.0f..%.0f], day %.2f, lit %.2f%s)",
			volume_biome_name(biome), indoor_only ? "indoor" : "outdoor",
			grid_g, prof.mie_g, indoor_only ? 0.0f : prof.strat_ground, indoor_only ? 0.0f : prof.strat_scale_h,
			fog[1][2], fog[1][0], fog[1][1], day_factor, lit,
			volume.lit >= 0.0f ? ", HALO_LT2_VOLUME_LIT" : lit < 1.0f ? ", the level's" : "");
	volume.said = 1;
	volume.said_lit = lit;
	return 1;
}

void xgpu_vulkan_lt2_volume_prepare(void)
{
	struct xgpu_vulkan_capabilities vcaps;

	xgpu_vulkan_capabilities(&vcaps);
	xgpu_vulkan_lt2_kernel_prepare("lt2_fog_sim.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_surface_sim.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_water_sim.comp");
	if (vcaps.pt_recommended)
	{
		xgpu_vulkan_lt2_kernel_prepare("lt2_pt_volume.comp@1");
		xgpu_vulkan_lt2_kernel_prepare("lt2_pt_volume.comp@2");
		xgpu_vulkan_lt2_kernel_prepare("lt2_pt_volume.comp@3");
		xgpu_vulkan_lt2_kernel_prepare("lt2_volume_sun.comp@2");
		xgpu_vulkan_lt2_kernel_prepare("lt2_volume_sun.comp@3");
		xgpu_vulkan_lt2_kernel_prepare("lt2_volume_sun.comp@6");
		xgpu_vulkan_lt2_kernel_prepare("lt2_volume_sun.comp@7");
	}
	else
	{
		xgpu_vulkan_lt2_kernel_prepare("lt2_pt_volume.comp@5");
		xgpu_vulkan_lt2_kernel_prepare("lt2_pt_volume.comp@6");
		xgpu_vulkan_lt2_kernel_prepare("lt2_pt_volume.comp@7");
		xgpu_vulkan_lt2_kernel_prepare("lt2_volume_sun.comp@a");
		xgpu_vulkan_lt2_kernel_prepare("lt2_volume_sun.comp@b");
		xgpu_vulkan_lt2_kernel_prepare("lt2_volume_sun.comp@e");
		xgpu_vulkan_lt2_kernel_prepare("lt2_volume_sun.comp@f");
	}
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume_sun.comp@1");
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume_grid.comp@0");
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume_grid.comp@1");
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume_grid.comp@3");
	xgpu_vulkan_lt2_kernel_prepare("lt2_weather_precip_upsample.comp");
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_volume_sun(void)
{
	return volume.sun_now ? volume.sun : NULL;
}

void xgpu_vulkan_lt2_volume_set_corners(const int32_t corners[4])
{
	uint16_t data[4];

	if (!corners || !volume.grid || !xgpu_vulkan_lt_grid_bound(volume.grid))
		return;
	data[0] = volume_float_to_f16((float)corners[0]);
	data[1] = volume_float_to_f16((float)corners[1]);
	data[2] = volume_float_to_f16((float)corners[2]);
	data[3] = volume_float_to_f16((float)corners[3]);
	xgpu_vulkan_image_upload(volume.grid, 0, 0, 0, XGPU_LT_GRID_ROWS - 1, 0, 1, 1, 1, data, sizeof(data),
		sizeof(data));
}

/* ---------- Unified GPU Surface Interaction Clipmaps (Grass/Snow trails + 2D Wave-Equation Water) */

static void surface_sim_free_surface_resources(void)
{
	int k;

	for (k = 0; k < 2; k++)
	{
		if (volume.surface_sim[k])
		{
			xgpu_vulkan_lt2_image_free(volume.surface_sim[k]);
			volume.surface_sim[k] = NULL;
		}
	}
	volume.surface_sim_active = 0;
	volume.surface_sim_valid = 0;
	volume.surface_sim_parity = 0;
}

static void surface_sim_free_water_resources(void)
{
	int k;

	for (k = 0; k < 2; k++)
	{
		if (volume.water_sim[k])
		{
			xgpu_vulkan_lt2_image_free(volume.water_sim[k]);
			volume.water_sim[k] = NULL;
		}
	}
	volume.water_sim_active = 0;
	volume.water_sim_valid = 0;
	volume.water_sim_parity = 0;
	volume.water_sim_z_valid = 0;
}

void xgpu_vulkan_lt2_surface_sim_shutdown(void)
{
	surface_sim_free_surface_resources();
	surface_sim_free_water_resources();
	if (volume.sim_agents_buf)
	{
		xgpu_vulkan_lt2_buffer_free(volume.sim_agents_buf);
		volume.sim_agents_buf = NULL;
	}
	volume.surface_sim_said = 0;
	volume.water_sim_said = 0;
	volume.surface_prev_eye_valid = 0;
	volume.surface_map_gen = 0u;
	volume.surface_map_mode = 0;
	volume.surface_map_has_water = 0;
	volume.surface_map_has_water_shader = 0;
	volume.water_sim_agent_latch = 0u;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_surface_sim_image(void)
{
	return (volume.surface_sim_active && volume.surface_sim_valid) ?
		volume.surface_sim[volume.surface_sim_parity] : NULL;
}

void xgpu_vulkan_lt2_surface_sim_meta(float origin_xy[2], float *out_inv_extent, float *out_active)
{
	if (origin_xy)
	{
		origin_xy[0] = volume.surface_sim_origin[0];
		origin_xy[1] = volume.surface_sim_origin[1];
	}
	if (out_inv_extent)
		*out_inv_extent = SURFACE_SIM_INV_EXTENT;
	if (out_active)
		*out_active = (volume.surface_sim_active && volume.surface_sim_valid) ?
			(float)volume.surface_map_mode : 0.0f;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_water_sim_image(void)
{
	return (volume.water_sim_active && volume.water_sim_valid) ?
		volume.water_sim[volume.water_sim_parity] : NULL;
}

static int surface_sim_name_is_water(const char *name)
{
	char folded[256];
	const char *slash, *leaf;
	size_t i = 0;

	if (!name || !name[0])
		return 0;
	for (; name[i] && i + 1u < sizeof(folded); i++)
	{
		char c = name[i];
		folded[i] = (c == '\\') ? '/' : (char)tolower((unsigned char)c);
	}
	folded[i] = '\0';

	if (strstr(folded, "sky") || strstr(folded, "weapons/") || strstr(folded, "vehicles/") ||
		strstr(folded, "scenery/") || strstr(folded, "ui/") || strstr(folded, "effects/"))
		return 0;

	slash = strrchr(folded, '/');
	leaf = slash ? (slash + 1) : folded;
	if (strstr(leaf, "boulder") || strstr(leaf, "rock") || strstr(leaf, "cliff") ||
		strstr(leaf, "ground") || strstr(leaf, "sand") || strstr(leaf, "dirt") ||
		strstr(leaf, "grass") || strstr(leaf, "wall") || strstr(leaf, "underwater") ||
		strstr(leaf, "waterfall") || strstr(leaf, "water_fall") ||
		strstr(leaf, "water simple") || strstr(leaf, "water_simple") ||
		strstr(leaf, "water_edge") || strstr(leaf, "pipe") ||
		strstr(leaf, "steam") || strstr(leaf, "decal") || strstr(leaf, "effect"))
		return 0;

	return (strstr(leaf, "water") != NULL || strstr(leaf, "ocean") != NULL ||
		strstr(leaf, "creek") != NULL || strstr(leaf, "river") != NULL ||
		strstr(leaf, "pond") != NULL || strstr(leaf, "puddle") != NULL);
}

static void surface_sim_detect_map(void)
{
	uint32_t gen = xgpu_vulkan_lt2_materials_scenery_gen();
	uint32_t clutter_biome = 0u;
	int clutter_ok = xgpu_vulkan_terrain_clutter_ready(&clutter_biome);
	uint32_t m;
	int grass_hits = 0, snow_hits = 0, has_water_shader = 0;
	int new_mode = 0;

	if (gen != 0u && gen == volume.surface_map_gen && (!clutter_ok || volume.surface_map_mode != 0))
		return;

	for (m = 0u; m < XGPU_WORLD_RT_MATERIALS; m++)
	{
		uint32_t profile = 0u;
		uint32_t fam = xgpu_vulkan_lt2_material_scenery(m, &profile);

		if (fam == XGPU_SCENERY_FAMILY_TERRAIN)
		{
			if (profile == XGPU_SCENERY_ROCK_SNOW)
				snow_hits++;
			else if (profile == XGPU_SCENERY_ROCK_DESERT || profile == XGPU_SCENERY_ROCK_FOREST ||
				profile == XGPU_SCENERY_ROCK_BEACH)
				grass_hits++;
		}
		if (!has_water_shader)
		{
			const char *name = xgpu_vulkan_lt2_material_name(m);
			if (name && name[0] && surface_sim_name_is_water(name))
				has_water_shader = 1;
		}
	}

	if (clutter_ok)
	{
		if (clutter_biome == XGPU_SCENERY_ROCK_SNOW)
			snow_hits += 4;
		else if (clutter_biome == XGPU_SCENERY_ROCK_DESERT || clutter_biome == XGPU_SCENERY_ROCK_FOREST ||
			clutter_biome == XGPU_SCENERY_ROCK_BEACH)
			grass_hits += 4;
	}

	if (snow_hits > grass_hits)
		new_mode = 2; /* Snow */
	else if (grass_hits > 0)
		new_mode = 1; /* Grass */

	if (new_mode != volume.surface_map_mode)
	{
		volume.surface_sim_valid = 0;
		volume.surface_sim_said = 0;
	}
	if (gen != volume.surface_map_gen)
		volume.water_sim_agent_latch = 0u;
	volume.surface_map_mode = new_mode;
	volume.surface_map_has_water_shader = has_water_shader;
	volume.surface_map_gen = gen;
}

static uint32_t surface_sim_gather_agents(const struct xgpu_vulkan_lt2_frame *frame, float dt,
	struct xgpu_world_rt_sim_agent *out, int *out_has_in_water, float *out_water_z)
{
	const float *eye = frame->pass->camera[0];
	float inv_dt = 1.0f / (dt > 1.0e-3f ? dt : (1.0f / 60.0f));
	uint32_t count = xgpu_vulkan_sim_world_get(out, XGPU_WORLD_RT_SIM_AGENTS);
	int has_in_water = 0;
	float best_w_dist2 = 1.0e18f;
	float best_w_z = 0.0f;
	float eye_vel[3] = { 0.0f, 0.0f, 0.0f };
	uint32_t i;

	if (volume.surface_prev_eye_valid && !frame->cut)
	{
		float dx = eye[0] - volume.surface_prev_eye[0];
		float dy = eye[1] - volume.surface_prev_eye[1];
		float dz = eye[2] - volume.surface_prev_eye[2];
		float d2 = dx * dx + dy * dy + dz * dz;

		if (d2 < 3.0f * 3.0f)
		{
			float s2;

			eye_vel[0] = dx * inv_dt;
			eye_vel[1] = dy * inv_dt;
			eye_vel[2] = dz * inv_dt;
			s2 = eye_vel[0] * eye_vel[0] + eye_vel[1] * eye_vel[1] + eye_vel[2] * eye_vel[2];
			if (s2 > 16.0f * 16.0f)
			{
				float sc = 16.0f / sqrtf(s2);
				eye_vel[0] *= sc;
				eye_vel[1] *= sc;
				eye_vel[2] *= sc;
			}
		}
	}
	volume.surface_prev_eye[0] = eye[0];
	volume.surface_prev_eye[1] = eye[1];
	volume.surface_prev_eye[2] = eye[2];
	volume.surface_prev_eye_valid = 1;

	/* Scan live sim_world agents for IN_WATER contact height */
	for (i = 0u; i < count; i++)
	{
		if ((out[i].flags & XGPU_WORLD_RT_SIM_AGENT_FLAG_IN_WATER) != 0u)
		{
			float dx = out[i].pos[0] - eye[0];
			float dy = out[i].pos[1] - eye[1];
			float d2 = dx * dx + dy * dy;
			float wz = out[i].pos[2];

			if (out[i].kind == XGPU_WORLD_RT_SIM_AGENT_HOVER_JET && out[i].height > 0.0f)
				wz -= out[i].height;
			if (!has_in_water || d2 < best_w_dist2)
			{
				has_in_water = 1;
				best_w_dist2 = d2;
				best_w_z = wz;
			}
		}
	}

	/* Fallback when sim_world has 0 agents (e.g. legacy replays): synthesize local player & blasts */
	if (count == 0u)
	{
		struct xgpu_world_rt_sim_agent *a = &out[count++];
		memset(a, 0, sizeof(*a));
		a->pos[0] = eye[0];
		a->pos[1] = eye[1];
		a->pos[2] = eye[2] - 0.58f;
		a->radius = 0.28f;
		a->vel[0] = eye_vel[0];
		a->vel[1] = eye_vel[1];
		a->vel[2] = eye_vel[2];
		a->strength = 1.0f;
		a->kind = XGPU_WORLD_RT_SIM_AGENT_FOOT;
		a->flags = XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED | XGPU_WORLD_RT_SIM_AGENT_FLAG_LOCAL_PLAYER;
		a->height = 0.0f;
		a->param = 0.0f;
	}

	/* Append fresh explosions from xgpu_vulkan_lt2_blasts_get if not already in sim_world */
	if (count < XGPU_WORLD_RT_SIM_AGENTS)
	{
		struct xgpu_world_rt_blast blasts[XGPU_WORLD_RT_BLASTS];
		uint32_t bcount = xgpu_vulkan_lt2_blasts_get(blasts);

		for (i = 0u; i < bcount && count < XGPU_WORLD_RT_SIM_AGENTS; i++)
		{
			float dur = blasts[i].duration > 0.15f ? blasts[i].duration : 0.65f;
			float norm_age = blasts[i].age / dur;
			int dup = 0;
			uint32_t j;

			if (norm_age < 0.0f || norm_age > 0.45f)
				continue;
			for (j = 0u; j < count; j++)
			{
				if (out[j].kind == XGPU_WORLD_RT_SIM_AGENT_BLAST)
				{
					float dx = out[j].pos[0] - blasts[i].pos[0];
					float dy = out[j].pos[1] - blasts[i].pos[1];
					if (dx * dx + dy * dy < 1.5f * 1.5f)
					{
						dup = 1;
						break;
					}
				}
			}
			if (!dup)
			{
				struct xgpu_world_rt_sim_agent *a = &out[count++];
				memset(a, 0, sizeof(*a));
				a->pos[0] = blasts[i].pos[0];
				a->pos[1] = blasts[i].pos[1];
				a->pos[2] = blasts[i].pos[2];
				a->radius = fog_sim_clampf(blasts[i].radius > 0.4f ? blasts[i].radius : 2.0f, 1.0f, 4.5f);
				a->strength = fog_sim_clampf(1.4f * (1.0f - norm_age / 0.45f), 0.2f, 1.8f);
				a->kind = XGPU_WORLD_RT_SIM_AGENT_BLAST;
				a->flags = XGPU_WORLD_RT_SIM_AGENT_FLAG_GROUNDED;
				a->param = norm_age;
			}
		}
	}

	if (out_has_in_water)
		*out_has_in_water = has_in_water;
	if (out_water_z)
		*out_water_z = best_w_z;
	return count;
}

int xgpu_vulkan_lt2_surface_sim_step(struct xgpu_vulkan_lt2_frame *frame)
{
	struct xgpu_world_rt_sim_agent agents[XGPU_WORLD_RT_SIM_AGENTS];
	uint32_t agent_count = 0u;
	int has_in_water = 0;
	float in_water_z = 0.0f;
	float scenery_water_z = 0.0f;
	int has_bsp_water;
	int want_surface, want_water;
	float dt;
	int ran = 0;

	volume_settings();
	if (!frame || !frame->pass || !xgpu_vulkan_lt2_bake_lattice() || xgpu_vulkan_lt2_bake_holding())
	{
		if (frame)
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SURFACE_SIM, NULL);
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_WATER_SIM, NULL);
		}
		volume.surface_sim_active = 0;
		volume.water_sim_active = 0;
		return 0;
	}

	dt = fog_sim_clampf(frame->delta > 0.0f ? frame->delta : (1.0f / 60.0f), 1.0f / 240.0f, 1.0f / 20.0f);
	surface_sim_detect_map();

	if (frame->cut)
		volume.water_sim_agent_latch = 0u;

	/* Exact active-BSP water detection (horizontal water triangles in the current BSP).
	 * Eliminates false positives from map-wide tag path substrings such as "beavercreek boulder"
	 * on dry maps (bloodgulch) and skips dry indoor BSPs on multi-BSP water maps. */
	has_bsp_water = xgpu_vulkan_scenery_water_z(&scenery_water_z);
	if (has_bsp_water != volume.surface_map_has_water)
	{
		volume.surface_map_has_water = has_bsp_water;
		volume.water_sim_valid = 0;
		volume.water_sim_z_valid = 0;
		volume.water_sim_said = 0;
	}

	/* Only SNOW mode (2) has a live GPU consumer (terrain_pbr.glsl -> lt2_surface_sim_snow()).
	 * Grass clutter uses HitTable trail_meta + bend_spheres directly (mode 1 has zero readers).
	 * Gate further on active-BSP PVS/proximity so indoor corridors on snow maps (c40_hall) skip it. */
	want_surface = volume.surface_sim_on && (volume.surface_map_mode == 2) &&
		xgpu_vulkan_terrain_surface_sim_visible(frame->pass->camera[0]);
	want_water = volume.water_sim_on && (has_bsp_water || volume.water_sim_agent_latch > 0u);

	if (want_surface || want_water || volume.water_sim_on)
	{
		int water_activity = 0;

		agent_count = surface_sim_gather_agents(frame, dt, agents, &has_in_water, &in_water_z);
		if (has_in_water)
			water_activity = 1;
		else if (volume.surface_map_has_water_shader && agent_count > 0u)
		{
			/* On water maps (b30, a30, c10, beavercreek, deathisland, ...), wake the wave sim
			 * on grenades, projectiles, hovering Ghosts, or moving agents near the camera even
			 * if the water surface is transparent (outside scenery's opaque BSP mesh) and the
			 * thrower stands on dry sand. Calm/empty water sleeps at 0.000 ms. */
			const float *eye = frame->pass->camera[0];
			uint32_t ai;

			for (ai = 0u; ai < agent_count; ai++)
			{
				float dx = agents[ai].pos[0] - eye[0];
				float dy = agents[ai].pos[1] - eye[1];
				float speed2;

				if (dx * dx + dy * dy > 22.0f * 22.0f)
					continue;
				if (agents[ai].kind == XGPU_WORLD_RT_SIM_AGENT_BLAST ||
					agents[ai].kind == XGPU_WORLD_RT_SIM_AGENT_PROJECTILE ||
					agents[ai].kind == XGPU_WORLD_RT_SIM_AGENT_HOVER_JET)
				{
					water_activity = 1;
					break;
				}
				speed2 = agents[ai].vel[0] * agents[ai].vel[0] + agents[ai].vel[1] * agents[ai].vel[1];
				if (speed2 > 0.04f)
				{
					water_activity = 1;
					break;
				}
			}
		}

		if (volume.water_sim_on)
		{
			if (water_activity)
			{
				volume.water_sim_agent_latch = 180u;
				want_water = 1;
			}
			else if (!has_bsp_water && volume.water_sim_agent_latch > 0u)
			{
				volume.water_sim_agent_latch--;
				if (volume.water_sim_agent_latch == 0u)
					want_water = 0;
			}
		}
	}

	if (!want_surface)
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SURFACE_SIM, NULL);
		if (volume.surface_map_mode != 2 && (volume.surface_sim[0] || volume.surface_sim[1]))
			surface_sim_free_surface_resources();
		volume.surface_sim_active = 0;
	}
	if (!want_water)
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_WATER_SIM, NULL);
		if (volume.water_sim[0] || volume.water_sim[1])
			surface_sim_free_water_resources();
		volume.water_sim_active = 0;
	}
	if (!want_surface && !want_water)
	{
		if (volume.sim_agents_buf)
		{
			xgpu_vulkan_lt2_buffer_free(volume.sim_agents_buf);
			volume.sim_agents_buf = NULL;
		}
		return 0;
	}

	/* Upload shared 48-byte physics agent list once for both clipmaps (16 + N * 48 bytes). */
	if (!volume.sim_agents_buf)
		volume.sim_agents_buf = xgpu_vulkan_lt2_buffer(16u + XGPU_WORLD_RT_SIM_AGENTS * (uint32_t)sizeof(agents[0]));
	if (!volume.sim_agents_buf)
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SURFACE_SIM, NULL);
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_WATER_SIM, NULL);
		volume.surface_sim_active = 0;
		volume.water_sim_active = 0;
		return 0;
	}
	{
		uint8_t upload_buf[16 + XGPU_WORLD_RT_SIM_AGENTS * sizeof(struct xgpu_world_rt_sim_agent)];
		uint32_t hdr[4] = { agent_count, 0u, 0u, 0u };

		memcpy(upload_buf, hdr, sizeof(hdr));
		if (agent_count > 0u)
			memcpy(upload_buf + 16, agents, (size_t)agent_count * sizeof(agents[0]));
		xgpu_vulkan_lt2_buffer_write(frame, volume.sim_agents_buf, 0, upload_buf,
			16u + agent_count * (uint32_t)sizeof(agents[0]));
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_FRAME, volume.sim_agents_buf);
	}

	/* 1. Persistent Surface Trail Clipmap (Grass Bend/Flatten or Snow Tracks/Rims) */
	if (want_surface)
	{
		if (!volume.surface_sim[0] || !volume.surface_sim[1])
		{
			volume.surface_sim[0] = xgpu_vulkan_lt2_image(volume.surface_sim[0], XGPU_VULKAN_FORMAT_RGBA16F,
				SURFACE_SIM_N, SURFACE_SIM_TEX_H);
			volume.surface_sim[1] = xgpu_vulkan_lt2_image(volume.surface_sim[1], XGPU_VULKAN_FORMAT_RGBA16F,
				SURFACE_SIM_N, SURFACE_SIM_TEX_H);
			volume.surface_sim_valid = 0;
		}
		if (volume.surface_sim[0] && volume.surface_sim[1])
		{
			const float *eye = frame->pass->camera[0];
			float orig_x = floorf(eye[0] / SURFACE_SIM_CELL_XY + 0.5f) * SURFACE_SIM_CELL_XY - 0.5f * SURFACE_SIM_EXTENT_XY;
			float orig_y = floorf(eye[1] / SURFACE_SIM_CELL_XY + 0.5f) * SURFACE_SIM_CELL_XY - 0.5f * SURFACE_SIM_EXTENT_XY;
			int reset = !volume.surface_sim_valid || frame->cut;
			struct surface_sim_own own;
			int next = volume.surface_sim_parity ^ 1;
			int written[1] = { LT2_IMAGE_SURFACE_SIM };
			uint32_t groups[3] = { SURFACE_SIM_N / 8u, SURFACE_SIM_N / 8u, 1u };

			if (!reset)
			{
				float dx = orig_x - volume.surface_sim_origin[0];
				float dy = orig_y - volume.surface_sim_origin[1];
				if (dx * dx + dy * dy > 28.0f * 28.0f)
					reset = 1;
			}
			if (reset)
			{
				volume.surface_sim_origin[0] = orig_x;
				volume.surface_sim_origin[1] = orig_y;
			}
			volume.surface_sim_time += dt;

			memset(&own, 0, sizeof(own));
			own.origin_dt[0] = orig_x;
			own.origin_dt[1] = orig_y;
			own.origin_dt[2] = eye[2];
			own.origin_dt[3] = dt;
			own.prev_origin[0] = volume.surface_sim_origin[0];
			own.prev_origin[1] = volume.surface_sim_origin[1];
			own.prev_origin[2] = volume.surface_sim_time;
			own.prev_origin[3] = SURFACE_SIM_CELL_XY;
			own.params[0] = SURFACE_SIM_INV_EXTENT;
			own.params[1] = SURFACE_SIM_EXTENT_XY;
			own.params[2] = (float)volume.surface_map_mode;
			own.params[3] = 0.0f;
			own.meta[0] = agent_count;
			own.meta[1] = reset ? 1u : 0u;
			own.meta[2] = volume.surface_sim_frames++;
			own.meta[3] = (uint32_t)volume.surface_map_mode;

			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_VOLUME,
				reset ? NULL : volume.surface_sim[volume.surface_sim_parity]);
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SURFACE_SIM, volume.surface_sim[next]);
			if (xgpu_vulkan_lt2_dispatch(frame, "lt2_surface_sim.comp", groups, &own, sizeof(own), written, 1))
			{
				volume.surface_sim_parity = next;
				volume.surface_sim_origin[0] = orig_x;
				volume.surface_sim_origin[1] = orig_y;
				volume.surface_sim_valid = 1;
				volume.surface_sim_active = 1;
				ran = 1;
				if (!volume.surface_sim_said)
				{
					host_logf(HOST_LOG_INFO, "vulkan: lt2: persistent surface interaction clipmap active (%s, %ux%u RGBA16F, %.1fx%.1f wu)",
						volume.surface_map_mode == 2 ? "snow tracks" : "grass trails",
						SURFACE_SIM_N, SURFACE_SIM_N, SURFACE_SIM_EXTENT_XY, SURFACE_SIM_EXTENT_XY);
					volume.surface_sim_said = 1;
				}
			}
			else
			{
				xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SURFACE_SIM, NULL);
				volume.surface_sim_active = 0;
			}
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_VOLUME, NULL);
		}
	}

	/* 2. Interactive 2D Damped Wave-Equation Water & Seafloor Caustics Clipmap */
	if (want_water)
	{
		if (!volume.water_sim[0] || !volume.water_sim[1])
		{
			volume.water_sim[0] = xgpu_vulkan_lt2_image(volume.water_sim[0], XGPU_VULKAN_FORMAT_RGBA16F,
				SURFACE_SIM_N, SURFACE_SIM_TEX_H);
			volume.water_sim[1] = xgpu_vulkan_lt2_image(volume.water_sim[1], XGPU_VULKAN_FORMAT_RGBA16F,
				SURFACE_SIM_N, SURFACE_SIM_TEX_H);
			volume.water_sim_valid = 0;
		}
		if (volume.water_sim[0] && volume.water_sim[1])
		{
			const float *eye = frame->pass->camera[0];
			float orig_x = floorf(eye[0] / SURFACE_SIM_CELL_XY + 0.5f) * SURFACE_SIM_CELL_XY - 0.5f * SURFACE_SIM_EXTENT_XY;
			float orig_y = floorf(eye[1] / SURFACE_SIM_CELL_XY + 0.5f) * SURFACE_SIM_CELL_XY - 0.5f * SURFACE_SIM_EXTENT_XY;
			int reset = !volume.water_sim_valid || frame->cut;
			float water_z = volume.water_sim_z;
			int substeps = (dt > 0.018f) ? 2 : 1;
			float sub_dt = dt / (float)substeps;
			uint32_t groups[3] = { SURFACE_SIM_N / 8u, SURFACE_SIM_N / 8u, 1u };
			int written[1] = { LT2_IMAGE_WATER_SIM };
			int s, ok = 1;

			if (has_in_water)
			{
				if (volume.water_sim_z_valid && fabsf(in_water_z - volume.water_sim_z) > 1.8f)
					reset = 1;
				water_z = in_water_z;
				volume.water_sim_z = water_z;
				volume.water_sim_z_valid = 1;
			}
			else if (has_bsp_water)
			{
				if (volume.water_sim_z_valid && fabsf(scenery_water_z - volume.water_sim_z) > 1.8f)
					reset = 1;
				water_z = scenery_water_z;
				volume.water_sim_z = water_z;
				volume.water_sim_z_valid = 1;
			}
			else if (!volume.water_sim_z_valid)
			{
				float fog[4][4];
				float z_est = eye[2] - 0.65f;

				if (xgpu_vulkan_lt_fog_now(eye, fog))
				{
					float plen = sqrtf(fog[0][0] * fog[0][0] + fog[0][1] * fog[0][1] + fog[0][2] * fog[0][2]);
					if (plen > 0.5f && fabsf(fog[0][2] / plen) > 0.5f && fog[2][1] > 1.0e-4f)
					{
						float z_pl = (fog[0][3] - fog[0][0] * eye[0] - fog[0][1] * eye[1]) / fog[0][2];
						if (z_pl >= eye[2] - 12.0f && z_pl <= eye[2] + 3.0f)
							z_est = z_pl;
					}
				}
				water_z = z_est;
				volume.water_sim_z = water_z;
			}

			if (!reset)
			{
				float dx = orig_x - volume.water_sim_origin[0];
				float dy = orig_y - volume.water_sim_origin[1];
				if (dx * dx + dy * dy > 28.0f * 28.0f)
					reset = 1;
			}
			if (reset)
			{
				volume.water_sim_origin[0] = orig_x;
				volume.water_sim_origin[1] = orig_y;
			}

			for (s = 0; s < substeps && ok; s++)
			{
				struct surface_sim_own own;
				int next = volume.water_sim_parity ^ 1;
				int step_reset = (s == 0) ? reset : 0;

				volume.water_sim_time += sub_dt;
				memset(&own, 0, sizeof(own));
				own.origin_dt[0] = orig_x;
				own.origin_dt[1] = orig_y;
				own.origin_dt[2] = water_z;
				own.origin_dt[3] = sub_dt;
				own.prev_origin[0] = (s == 0) ? volume.water_sim_origin[0] : orig_x;
				own.prev_origin[1] = (s == 0) ? volume.water_sim_origin[1] : orig_y;
				own.prev_origin[2] = volume.water_sim_time;
				own.prev_origin[3] = SURFACE_SIM_CELL_XY;
				own.params[0] = SURFACE_SIM_INV_EXTENT;
				own.params[1] = SURFACE_SIM_EXTENT_XY;
				own.params[2] = SURFACE_SIM_WAVE_C;
				own.params[3] = 0.0f;
				own.meta[0] = agent_count;
				own.meta[1] = step_reset ? 1u : 0u;
				own.meta[2] = volume.water_sim_frames++;
				own.meta[3] = (s == 0) ? 1u : 0u; /* inject agents on substep 0 */

				xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_VOLUME,
					step_reset ? NULL : volume.water_sim[volume.water_sim_parity]);
				xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_WATER_SIM, volume.water_sim[next]);
				ok = xgpu_vulkan_lt2_dispatch(frame, "lt2_water_sim.comp", groups, &own, sizeof(own), written, 1);
				if (ok)
					volume.water_sim_parity = next;
			}

			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_VOLUME, NULL);
			if (ok)
			{
				volume.water_sim_origin[0] = orig_x;
				volume.water_sim_origin[1] = orig_y;
				volume.water_sim_valid = 1;
				volume.water_sim_active = 1;
				ran = 1;
				if (!volume.water_sim_said)
				{
					host_logf(HOST_LOG_INFO, "vulkan: lt2: interactive 2D wave-equation water & caustics clipmap active (%ux%u RGBA16F, %.1fx%.1f wu, water_z=%.2f)",
						SURFACE_SIM_N, SURFACE_SIM_N, SURFACE_SIM_EXTENT_XY, SURFACE_SIM_EXTENT_XY, water_z);
					volume.water_sim_said = 1;
				}
			}
			else
			{
				xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_WATER_SIM, NULL);
				volume.water_sim_active = 0;
			}
		}
	}

	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_FRAME, NULL);
	return ran;
}
