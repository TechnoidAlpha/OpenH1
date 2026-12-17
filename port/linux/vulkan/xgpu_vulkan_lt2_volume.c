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
#include "xgpu_vulkan_lt.h"
#include "host.h"
#include "xgpu.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* (lt/lt2_volume.glsl's) */
#define VOLUME_GRID (LT2_IMAGE_OWN_VOLUME + 0)
/* (lt/lt2_volume_grid.comp's sun edges, lt/lt2_volume_sun.comp's output) */
#define VOLUME_EDGES (LT2_IMAGE_OWN_VOLUME + 1)
#define VOLUME_SUN (LT2_IMAGE_OWN_VOLUME + 2)
/* the phase function's g: a subtle forward lobe so looking toward the sun
keeps natural atmospheric bloom without bleaching outdoor valleys milky beige */
#define VOLUME_G 0.15f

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
	int read, sun_on;
	/* HALO_LT2_VOLUME_LIT's share, over the level's (-1 none given) */
	float lit;
	float g;
	/* the share last said in the log (-1 none yet) */
	float said_lit;
	struct xgpu_vulkan_image *grid, *edges, *sun;
	/* unified per-frame volumetric spotlight beams buffer (LT2_BUFFER_FRAME, up to 64 beams) */
	struct xgpu_vulkan_buffer *beams;
	int spots_on;
	/* HALO_LT2_VOLUME_SCALE override (0 auto, 1 force full-res, 2 force half-res, 4 force quarter-res) */
	int vol_scale;
	/* the sun's image made this frame */
	int sun_now;
	int said;
} volume;

static void volume_settings(void)
{
	const char *lit = getenv("HALO_LT2_VOLUME_LIT"), *g = getenv("HALO_LT2_VOLUME_G");
	const char *sun = getenv("HALO_LT2_VOLUME_SUN"), *spots = getenv("HALO_PT_VOLUME_SPOTS");
	const char *vscale = getenv("HALO_LT2_VOLUME_SCALE");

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
	volume.vol_scale = (vscale && *vscale) ? atoi(vscale) : 0;
	if (volume.vol_scale != 1 && volume.vol_scale != 2 && volume.vol_scale != 4)
		volume.vol_scale = 0;
	volume.g = g ? (float)atof(g) : VOLUME_G;
	if (!(volume.g >= 0.0f && volume.g <= 1.0f / 3.0f))
		volume.g = VOLUME_G;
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

/* Gather frustum-visible volumetric spotlight cones (dynamic gel beams + static emissive/fixture cones)
 * and dynamic combat point-light air glows (plasma bolts, explosions, muzzle flashes). */
static int volume_gather_beams(struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_lt2_volume_spot *out)
{
	int count = xgpu_vulkan_lt2_lights_changing_beams(out, VOLUME_BEAMS_MOST);
	const struct xgpu_vulkan_lt2_volume_spot *statics = NULL;
	struct volume_frustum frustum;
	int static_count, i;
	float scores[VOLUME_BEAMS_MOST];

	memset(&frustum, 0, sizeof(frustum));
	if (frame->pass)
		volume_frustum_init(&frustum, frame->pass->camera);

	/* Frustum-cull dynamic spotlight beams (e.g. off-screen Warthog headlights/sirens)
	 * so out-of-view beams do not keep lt2_volume_sun.comp active or burn tile/cone work. */
	if (frustum.valid && count > 0)
	{
		int kept = 0;

		for (i = 0; i < count; i++)
		{
			float center[3];
			float bound_r = volume_spot_bounds(&out[i], center);

			if ((out[i].meta & 0x20000u) != 0u || volume_frustum_sphere(&frustum, center, bound_r))
			{
				if (kept != i)
					out[kept] = out[i];
				kept++;
			}
		}
		count = kept;
	}

	if (!xgpu_vulkan_pt_on() || !volume.spots_on || !frame->pass)
		return count;

	const float *eye = frame->pass->camera[0];
	const float *fwd = frame->pass->camera[1];
	float flen = sqrtf(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);
	float fx = frustum.valid ? frustum.fwd[0] : (flen > 1.0e-6f ? fwd[0] / flen : 1.0f);
	float fy = frustum.valid ? frustum.fwd[1] : (flen > 1.0e-6f ? fwd[1] / flen : 0.0f);
	float fz = frustum.valid ? frustum.fwd[2] : (flen > 1.0e-6f ? fwd[2] / flen : 0.0f);
	float fwd_unit[3] = { fx, fy, fz };

	for (i = 0; i < count; i++)
		scores[i] = 1.0e9f; /* always keep visible dynamic gel headlights/sirens */

	/* Add up to 24 strongest frustum-visible active combat point glows (plasma bolts, grenades, explosions, muzzle flashes). */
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
			if (!is_fp && (d2 > (78.0f + bound_r) * (78.0f + bound_r) ||
				!volume_frustum_sphere(&frustum, center, bound_r)))
				continue;
			if (kept != i)
				out[count + kept] = *g;
			scores[count + kept] = 1.0e8f; /* keep active combat glows ahead of static ceiling spots */
			kept++;
		}
		count += kept;
	}

	static_count = xgpu_vulkan_lt2_bake_volume_spots(&statics);
	if (static_count <= 0 || !statics || count >= VOLUME_BEAMS_MOST)
		return count;

	{
		int static_start = count;

		for (i = 0; i < static_count; i++)
		{
			const struct xgpu_vulkan_lt2_volume_spot *s = &statics[i];
			float center[3];
			float bound_r = volume_spot_bounds(s, center);
			float cx = center[0] - eye[0];
			float cy = center[1] - eye[1];
			float cz = center[2] - eye[2];
			float along = cx * fx + cy * fy + cz * fz;
			float d2 = cx * cx + cy * cy + cz * cz;
			float lum, score;

			/* Behind camera, outside view frustum, or too far to contribute visibly. */
			if (along + bound_r < 0.0f || d2 > (120.0f + bound_r) * (120.0f + bound_r) ||
				!volume_frustum_sphere(&frustum, center, bound_r))
				continue;
			lum = 0.2126f * s->color[0] + 0.7152f * s->color[1] + 0.0722f * s->color[2];
			score = lum / (d2 + 4.0f);
			if (count < VOLUME_BEAMS_MOST)
			{
				out[count] = *s;
				scores[count] = score;
				count++;
			}
			else
			{
				int worst = static_start, j;
				for (j = static_start + 1; j < VOLUME_BEAMS_MOST; j++)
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

/* the pixel kernel (lt/lt2_volume_sun.comp): the first sun in the fog where
the grid's cells do not agree, and the unified volumetric spotlight beams
(dynamic gel spots + static emissive/fixture cones), whether or not the window has fog; 1 dispatched */
static int volume_pixels(struct xgpu_vulkan_lt2_frame *frame, struct volume_own *own)
{
	struct xgpu_vulkan_lt2_volume_spot beams[VOLUME_BEAMS_MOST];
	uint32_t groups[3], vol_w, vol_h;
	int32_t rx0, ry0, rx1, ry1;
	int vol_scale, beam_count;
	int written[1] = { VOLUME_SUN };

	uint32_t beam_count_u32;

	beam_count = volume_gather_beams(frame, beams);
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

	/* Pure PT runs at scale 1 (full render res); trace sun-in-fog / volumetric beams at
	   half-res (>= 540p), third-res (>= 900p / 1440p FSR, 569x320), or quarter-res (>= 4K, 960x540)
	   so lower resolutions never dispatch MORE volumetric rays than 1440p/4K.
	   HALO_LT2_VOLUME_SCALE=1|2|3|4 overrides for A/B comparison. */
	{
		struct xgpu_vulkan_capabilities vcaps;

		xgpu_vulkan_capabilities(&vcaps);
		if (frame->scale == 1)
		{
			if (volume.vol_scale >= 1 && volume.vol_scale <= 4)
				vol_scale = volume.vol_scale;
			else
			{
				uint64_t px_area = (uint64_t)frame->width * frame->height;
				vol_scale = (px_area >= 3840u * 2160u) ? 4 :
					(px_area >= 1600u * 900u) ? 3 :
					(px_area >= 960u * 540u) ? 2 : 1;
				if (!vcaps.pt_recommended && vol_scale < 3 && px_area >= 960u * 540u)
					vol_scale = 3;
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

		{
			const char *sun_env = getenv("HALO_LT2_VOLUME_SUN");
			int allow_sun_refine = (sun_env && *sun_env) ? (atoi(sun_env) != 0) : vcaps.pt_recommended;
			uint32_t vol_spec = ((allow_sun_refine && own->sun[0] > 0 && frame->common->lane[LT2_LANE_LIGHTS][0] != 0 &&
				!xgpu_vulkan_lt2_sky_pvs_culled() && !xgpu_vulkan_lt2_sun_absent()) ? 1u : 0u) |
				(beam_count_u32 > 0u ? 2u : 0u);
			char key[40];

			if (!vol_spec)
				return 0;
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
}

int xgpu_vulkan_lt2_volume_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	struct volume_own own;
	float fog[4][4];
	uint32_t groups[3];
	int written[3] = { VOLUME_GRID, VOLUME_EDGES, LT2_IMAGE_OWN_LIGHTS + 3 }, fogged, reproj;
	float lit;

	volume.sun_now = 0;
	volume_settings();
	if (!frame->pass)
		return 0;
	memset(&own, 0, sizeof(own));
	fogged = xgpu_vulkan_lt_fog_now(frame->pass->camera[0], fog);
	xgpu_vulkan_lt_fog_screen_now(own.screen);
	own.mode[2] = volume.g;
	memcpy(own.corners, frame->pass->corners, sizeof(own.corners));
	xgpu_vulkan_lt2_sky_tag_mean(own.sky);
	own.sky[3] = xgpu_vulkan_lt2_sky_pvs_culled() ? 1.0f : 0.0f;
	if (!fogged && !(own.screen[2] > 0.0f || own.screen[1] > own.screen[0]))
	{
		/* (no fog: not this lane's grid left bound from a frame before,
		where lane D binds none of its own; the beams in the air still
		drawn, in clear air) */
		if (xgpu_vulkan_lt_grid_bound(volume.grid))
			xgpu_vulkan_lt_grid_set(NULL);
		volume.sun_now = volume_pixels(frame, &own);
		return 0;
	}
	/* Wave 61B: RGBA16F halves volume.grid VRAM & write bandwidth (59 MB -> 29.5 MB/frame);
	 * linearized fog colours live in row-last texels 7..9 so no RGB8 uint overflows FP16. */
	volume.grid = xgpu_vulkan_lt2_image(volume.grid, XGPU_VULKAN_FORMAT_RGBA16F, 4 * XGPU_LT_GRID_WIDTH,
		XGPU_LT_GRID_ROWS);
	volume.edges = xgpu_vulkan_lt2_image(volume.edges, XGPU_VULKAN_FORMAT_RGBA32_UINT, XGPU_LT_GRID_WIDTH,
		XGPU_LT_GRID_HEIGHT);
	if (!volume.grid || !volume.edges)
		return 0;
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
	own.sun[0] = (fogged && lit > 0.0f && volume.sun_on && frame->common->lane[LT2_LANE_LIGHTS][0] != 0 &&
		!xgpu_vulkan_lt2_sky_pvs_culled() && !xgpu_vulkan_lt2_sun_absent()) ? (int32_t)xgpu_vulkan_lt2_lights_air_stamp() : 0;
	reproj = xgpu_vulkan_lt2_lights_air_reprojected();
	own.sun[3] = reproj ? 1 : 0;
	groups[0] = (XGPU_LT_GRID_WIDTH + 7) / 8;
	groups[1] = (XGPU_LT_GRID_HEIGHT + 1 + 7) / 8;
	groups[2] = 1;
	if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_volume_grid.comp", groups, &own, sizeof(own), written,
		(reproj && own.sun[0] > 0) ? 3 : 2))
	{
		if (xgpu_vulkan_lt_grid_bound(volume.grid))
			xgpu_vulkan_lt_grid_set(NULL);
		return 0;
	}
	/* (the first sun at the lighting's resolution where the cells do not
	agree, with fog to light and the sun's visibility lane D wrote (own.sun's
	stamp, 0 none), and the beams) */
	volume.sun_now = volume_pixels(frame, &own);
	xgpu_vulkan_lt_grid_set(volume.grid);
	if (!volume.said || lit != volume.said_lit)
		host_logf(HOST_LOG_INFO, "vulkan: lt2: the lit air drawn (the light grid's fog layers, g %.2f, the fog %.2f "
			"lit%s)", volume.g, lit, volume.lit >= 0.0f ? ", HALO_LT2_VOLUME_LIT" : lit < 1.0f ? ", the level's" : "");
	volume.said = 1;
	volume.said_lit = lit;
	return 1;
}

void xgpu_vulkan_lt2_volume_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume_grid.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume_sun.comp@1");
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume_sun.comp@2");
	xgpu_vulkan_lt2_kernel_prepare("lt2_volume_sun.comp@3");
	xgpu_vulkan_lt2_kernel_prepare("lt2_weather_precip_upsample.comp");
}

struct xgpu_vulkan_image *xgpu_vulkan_lt2_volume_sun(void)
{
	return volume.sun_now ? volume.sun : NULL;
}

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
