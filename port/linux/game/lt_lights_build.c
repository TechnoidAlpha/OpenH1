/*
LT_LIGHTS_BUILD.C

The light list built from its inputs (lt_lights_inputs.h): lt_lights.c's
rules for each record (lt_lights.c's comment says what each member is), the
suns, and the object lamps a view takes, with nothing of the game's state
read here but what lt_lights.c gathered into the inputs. So the same code
runs in the game (lt_lights.c: gather, build, send) and in the replay, built
alone as the light-list unit (LT_LIGHTS_UNIT: lt_lights_unit.so, with musl's
powf and qsort, the game's own, so it computes the game's numbers bit for
bit) and reloaded without recording again (HALO_LT_UNIT; tools/rt2_bench.py
run --unit).

Plain C (gnu89, as the game's), no game headers: what it needs of the game's
math (normalize3d, cross_product3d) is here, the same operations in the same
order.
*/

/* (lt_lights.h's declarations of the game's side; no game headers here) */
typedef int boolean;

#include "lt_lights.h"
#include "lt_lights_inputs.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef LT_LIGHTS_UNIT
/* (the game's C library's, musl's, built into the unit: the host's would
round some powers otherwise and order equal lamps otherwise) */
float lt_musl_powf(float x, float y);
void lt_musl_qsort(void *base, size_t count, size_t width, int (*compare)(void const *, void const *));
#define powf lt_musl_powf
#define qsort lt_musl_qsort
#endif

/* (the one colour rule and the tool's unit, with the unit's powf) */
#include "lt_light_colour.h"
/* (a sky light's sun or fill bound, the pass's too) */
#include "lt_sky_fill.h"

#ifndef NONE
#define NONE -1
#endif

/* (the suns' and the sky's power: the radiosity tool's units, lt_light_colour.h's
LT_TOOL_K, a level lit live or not (HALO_LT_REAL_SKY=0, checking): the sky
tag's, never a share fitted to the lightmap; the sky's own lights (the narrow
sun, a wide fill, the dome) by their own readings below) */

/* LT_SKY_SUN_K: the narrow sun's power in the pass's unit, 1, not
LT_TOOL_K's 1 / pi. Measured per texel on b30's bake (BSP0, 235k texels, the
tag's sun traced): the lightmap pages are display-encoded, so the bake's light
is page^2.2. The sun's k by cosine bin, (lit median - blocked median) /
(luminance x power x cos), below the clip (at most 16% of texels clipped):
read as page^2.2, 0.88 / 0.88 / 1.00 at cos 0.10 / 0.20 / 0.30, a line
through the origin with slope about 1; read as page^1, 2.17 / 1.42 / 1.37, no
line. Above cos 0.45, 66-87% of the sunlit texels clip, which is why the older
whole-map fits came out near 0.6. So a white surface facing the sun shows
1 x the tag's power x colour x cos: the tool's sun power is already the light
it shows, and 1 / pi left the sun about 3x too dark (1747's sunlit sand 0.41x
the bake). Per-texel R^2 below the clip is weak (the bounce varies under each
texel); the bin medians carry the decision.
The wide fill and the dome: their tool powers are RADIANCES, measured on two
maps' bakes (b30 and a30, the same per-texel method). A fill's power is the
radiance of its disk, so a white surface facing it shows power x
sin^2(diameter / 2) (the irradiance of a uniform disk of that half angle,
over pi): its scale is sin^2(diameter / 2), 0.179 at b30's 50 degrees (b30's
shade texels fit 0.195 x the fill's power), where 1 / pi was 1.78x too
bright. The dome's power is the uniform sky's radiance, which the old light pass's
dome_radiance takes as it is: scale 1, where 1 / pi was about 3.1x too dark.
The split between the two readings is measured, not tuned: on the bakes, a
sky light 20 degrees wide or wider reads as its cone's radiance (c10's 20
degrees, b30's and a30's 50), a narrower one as an irradiance like the sun
(d20's 10 and 15 degree lights, k about 1; the 0.2-0.4 degree suns). So the
bound is 20 degrees (lt_sky_fill.h's LT_SKY_FILL_NARROWEST, which the pass's
kinds share), less 0.1 degree so that a tag's
20 degrees stored a float's hair under it still counts as a fill; anywhere
between 15 and 20 degrees fits every bake measured. (Not the old light pass's
SUN_SPEC_WIDEST, 11.5 degrees, the reflections' split: it would read d20's
15 degree lights as radiances, about 25x too dark.) (In lt_sky_fill.h, not
lt_light_colour.h: both its readers are the replay's side, so the
recordings keep their key.) */
#define LT_SKY_SUN_K 1.0f
#define LT_SKY_DOME_K 1.0f

/* a sky light's power in the pass's unit: the narrow sun's an irradiance
(LT_SKY_SUN_K), a wide fill's its disk's radiance (sin^2 of its half angle:
above) */
static float lt_sky_light_scale(float diameter)
{
	double half = 0.5 * diameter, square, sine;

	if (diameter < LT_SKY_FILL_NARROWEST)
		return LT_SKY_SUN_K;
	/* (sin by its series to x^17 on [0, pi / 2], exact to the float: plain
	arithmetic, so the game and the replay's unit agree bit for bit without
	a C library's sin) */
	if (half > 1.57079632679489662)
		half = 1.57079632679489662;
	square = half * half;
	sine = half * (1.0 - square / 6.0 * (1.0 - square / 20.0 * (1.0 - square / 42.0 * (1.0 - square / 72.0 *
		(1.0 - square / 110.0 * (1.0 - square / 156.0 * (1.0 - square / 210.0 * (1.0 - square / 272.0))))))));
	return (float)(sine * sine);
}

/* the steps of each piece of the integrals below (Simpson's rule, even):
the integrands are smooth on each piece, so this is exact to the float */
#define LT_INTEGRAL_STEPS 64
/* the light tag's flags (lt_lights.c's lt_light_definition) */
#define LT_DEFINITION_NO_SPECULAR_BIT 1
#define LT_DEFINITION_DONT_LIGHT_OWN_OBJECT_BIT 2
/* (world_rt.h's WORLD_RT_LAMP_ADDITIVE: a lamp's sides' bit) */
#define LT_LAMP_SIDE_ADDITIVE 4
/* (halo_dynamic_lights.h's HALO_DYNAMIC_LIGHTS_FLASHLIGHTS: the backend's
flashlight table's slots) */
#define LT_FLASHLIGHT_SLOTS 4

/* ---------- the game's math, as real_math.h has it */

struct lt_vector
{
	float i, j, k;
};

static float lt_normalize(struct lt_vector *v)
{
	float magnitude = (float)sqrt(v->i * v->i + v->j * v->j + v->k * v->k);

	if (!(0.0001f > fabs(magnitude - 0.f)))
	{
		float c = 1.f / magnitude;

		v->i = c * v->i;
		v->j = c * v->j;
		v->k = c * v->k;
	}
	else
		magnitude = 0.f;
	return magnitude;
}

static void lt_cross(struct lt_vector const *a, struct lt_vector const *b, struct lt_vector *result)
{
	float k = a->i * b->j - a->j * b->i;
	float j = a->k * b->i - a->i * b->k;
	float i = a->j * b->k - a->k * b->j;

	result->i = i;
	result->j = j;
	result->k = k;
}

/* ---------- the list */

static void lt_copy3(float out[3], float x, float y, float z)
{
	out[0] = x;
	out[1] = y;
	out[2] = z;
}

/* left = forward x up, normalized */
static void lt_left(struct xgpu_stream_lt_light *out)
{
	struct lt_vector forward, up, left;

	forward.i = out->forward[0];
	forward.j = out->forward[1];
	forward.k = out->forward[2];
	up.i = out->up[0];
	up.j = out->up[1];
	up.k = out->up[2];
	lt_cross(&forward, &up, &left);
	lt_normalize(&left);
	lt_copy3(out->left, left.i, left.j, left.k);
}

/* the suns after count records; the count of all */
static int lt_suns(struct lt_inputs const *in, struct xgpu_stream_lt_light *lights, int count, int maximum)
{
	int live = in->live, index;
	short sky_index = (short)in->sky_index;

	if (!in->has_sky)
		return count;
	for (index = 0; index < in->sky_light_count && count < maximum; index++)
	{
		struct lt_input_sky_light const *light = &in->sky_lights[index];
		struct xgpu_stream_lt_light *out = &lights[count];
		float colour[3];

		memset(out, 0, sizeof(*out));
		out->id[0] = ((unsigned int)sky_index << 8) | (unsigned int)(index & 0xff);
		out->id[1] = (unsigned int)XGPU_LT_LIGHT_SOURCE_SUN << 24;
		out->kind = XGPU_LT_LIGHT_DIRECTIONAL;
		/* (the sky tag's: never changes, #1699) */
		out->flags = XGPU_LT_LIGHT_LIGHTMAP_DIRECT | XGPU_LT_LIGHT_STILL;
		out->object = 0xffffffffu;
		out->gel_slot = -1;
		out->gel_tag = -1;
		lt_copy3(out->forward, light->direction[0], light->direction[1], light->direction[2]);
		lt_copy3(out->up, light->up[0], light->up[1], light->up[2]);
		lt_left(out);
		out->cone_inner = out->cone_outer = -1.0f;
		/* (the colour linearized keeping the tool's luminance: lt_light_colour.h;
		the tool's irradiance, colour x power, in the pass's unit: the narrow
		sun's by LT_SKY_SUN_K (1: the bake's pages, display-encoded, show it
		so), a wide fill's by sin^2 of its half angle (a radiance); above) */
		lt_light_colour_tool(light->color, colour);
		out->power_scale = lt_sky_light_scale(light->diameter);
		if (live)
			out->flags |= XGPU_LT_LIGHT_REAL_SKY;
		if (light->flags & LT_INPUT_SKY_LIGHT_SUN_FLARE)
			out->flags |= XGPU_LT_LIGHT_SUN_FLARE;
		lt_copy3(out->color, light->color[0], light->color[1], light->color[2]);
		lt_copy3(out->power, colour[0] * light->power * out->power_scale, colour[1] * light->power * out->power_scale,
			colour[2] * light->power * out->power_scale);
		out->angular_diameter = light->diameter;
		/* (a sun's range: how far its shadow rays reach, the tag's test
		distance, as the lightmap tool traced them; 0 not said) */
		out->range = light->test_distance;
		count++;
	}
	/* (lit live: the sky's outdoor ambient radiosity, a dome of that
	radiance over the whole sphere (the lightmap tool's uniform sky; below
	the horizon the ground stands in front of it), forward up, its angular
	diameter the whole turn) */
	if (live && count < maximum)
	{
		struct xgpu_stream_lt_light *out = &lights[count];
		float const *color = in->ambient_color;
		float power = in->ambient_power, colour[3];

		if (power > 0.0f && power < 1.0e6f)
		{
			memset(out, 0, sizeof(*out));
			out->id[0] = ((unsigned int)sky_index << 8) | 0xffu;
			out->id[1] = (unsigned int)XGPU_LT_LIGHT_SOURCE_SUN << 24;
			out->kind = XGPU_LT_LIGHT_DIRECTIONAL;
			out->flags = XGPU_LT_LIGHT_LIGHTMAP_DIRECT | XGPU_LT_LIGHT_REAL_SKY | XGPU_LT_LIGHT_SKY_DOME |
				XGPU_LT_LIGHT_STILL;
			out->object = 0xffffffffu;
			out->gel_slot = -1;
			out->gel_tag = -1;
			lt_copy3(out->forward, 0.0f, 0.0f, 1.0f);
			lt_copy3(out->up, 1.0f, 0.0f, 0.0f);
			lt_left(out);
			out->cone_inner = out->cone_outer = -1.0f;
			/* (the sky's radiance as it is: LT_SKY_DOME_K, above) */
			out->power_scale = LT_SKY_DOME_K;
			lt_copy3(out->color, color[0], color[1], color[2]);
			lt_light_colour_tool(color, colour);
			lt_copy3(out->power, colour[0] * power * LT_SKY_DOME_K, colour[1] * power * LT_SKY_DOME_K,
				colour[2] * power * LT_SKY_DOME_K);
			out->angular_diameter = 3.14159265358979323846f * 2.0f;
			count++;
		}
	}
	return count;
}

/* ---------- a light's power: its flux from the game's own light

The game's light (rasterizer_xbox_environment.c's diffuse light pass) adds,
at a surface d from it facing it, its colour c times the game's distance
attenuation A(d / r) (globals' rasterizer data: one volume texture every
light samples at d / its radius r) to the framebuffer, in gamma: the light
it shows there, taken to linear, is c^2.2 A(d / r)^2.2. That is a display
rule, not a light's power (no inverse square; a fixed shape over the
reach). The physical light that is the same light is the point source
whose light inside the reach holds the same radiant energy. A light's
energy in a volume is the integral of its energy density, the irradiance
over the speed of light, u = E / c0, for a point source (its light one way
at each place). The game's: U = (4 pi / c0) c^2.2 integral_0^r d^2
A(d / r)^2.2 dd = (4 pi r^3 / c0) c^2.2 J, J = integral_0^1 x^2 A(x)^2.2
dx. The pass lights a point source of intensity I as I / d^2 times its
range window W(d / r) = (1 - (d / r)^4)^2 (the old light pass's range_window: the
light ends at the game's reach, smoothly), so the energy it holds inside the
reach is U = (4 pi / c0) I integral_0^r W(d / r) dd = (4 pi / c0) I r w,
w = integral_0^1 W(x) dx = 1 - 2/5 + 1/9 = 32/45 = 0.711. So I = r^2 c^2.2 J / w: the
light as the pass draws it holds the game's light's energy, none lost to the
window. Its flux is 4 pi I, in the pass's unit (the light a
white surface shows, as the game's: nothing converts). J is the texture's
own (about 0.024 for the retail one), from the samples d3d8_device.c reads
of it (lt_lights_inputs.h's falloff), A linear between them; w the
window's own, integrated here as the pass has it.

A spot: the game's cone ramps its light by the cosine e at the light,
ramp(e) between its tag's cutoff and falloff cosines (the pass's
cone_ramp), its intensity I0 ramp(e) each way; the pass's spot is a disk
facing forward, I ramp(e) max(e, 0). The same flux: I = I0 R, R =
integral ramp(e) de over integral ramp(e) max(e, 0) de (the solid angle
2 pi de). A cone of every way is a point.

What has a physical unit already keeps it: a lit display (a panel) is a
Lambertian disk whose colour as drawn is its radiance (lt_light_colour.h),
which is its power here; a fixture's colour is its tag's radiosity
intensity in the tool's unit (dynamic_lights.c), its intensity on its axis,
its cone the same ratio R. The suns' and the sky's are the sky tag's
(lt_suns). */

/* J = integral_0^1 x^2 A(x)^2.2 dx (above), A linear on each span (a texture value, to linear by lt_image_linear)
between samples, Simpson's rule on each span; 0 where the falloff was not
read (the dynamic lights then have no power) */
static float lt_reach_energy(struct lt_inputs const *in)
{
	float sum = 0.0f, span = 1.0f / (float)(LT_INPUTS_FALLOFF - 1);
	int piece, step;

	if (!in->has_falloff)
		return 0.0f;
	for (piece = 0; piece < LT_INPUTS_FALLOFF - 1; piece++)
	{
		float part = 0.0f;

		for (step = 0; step <= LT_INTEGRAL_STEPS; step++)
		{
			float weight = step == 0 || step == LT_INTEGRAL_STEPS ? 1.0f : (step & 1) ? 4.0f : 2.0f;
			float t = (float)step / (float)LT_INTEGRAL_STEPS, x = ((float)piece + t) * span;
			float a = in->falloff[piece] + (in->falloff[piece + 1] - in->falloff[piece]) * t;

			part += weight * x * x * lt_image_linear(a);
		}
		sum += part * span / (3.0f * (float)LT_INTEGRAL_STEPS);
	}
	return sum;
}

/* w = integral_0^1 W(x) dx, W the pass's range window (the old light pass's
range_window, (1 - x^4)^2), Simpson's rule (above) */
static float lt_window_energy(void)
{
	float sum = 0.0f;
	int step;

	for (step = 0; step <= LT_INTEGRAL_STEPS; step++)
	{
		float weight = step == 0 || step == LT_INTEGRAL_STEPS ? 1.0f : (step & 1) ? 4.0f : 2.0f;
		float x = (float)step / (float)LT_INTEGRAL_STEPS, w = 1.0f - x * x * x * x;

		sum += weight * w * w;
	}
	return sum / (3.0f * (float)LT_INTEGRAL_STEPS);
}

/* the pass's cone ramp (the old light pass's cone_ramp) */
static float lt_cone_ramp(float e, float inner, float outer)
{
	if (inner <= outer)
		return e > outer ? 1.0f : 0.0f;
	e = (e - outer) / (inner - outer);
	return e < 0.0f ? 0.0f : e > 1.0f ? 1.0f : e;
}

/* integral over [a, b] of ramp(e), with_cosine times max(e, 0) */
static float lt_cone_integral(float a, float b, float inner, float outer, int with_cosine)
{
	float h = (b - a) / (float)LT_INTEGRAL_STEPS, sum = 0.0f;
	int step;

	if (!(b > a))
		return 0.0f;
	for (step = 0; step <= LT_INTEGRAL_STEPS; step++)
	{
		float e = a + h * (float)step, weight = step == 0 || step == LT_INTEGRAL_STEPS ? 1.0f : (step & 1) ? 4.0f : 2.0f;
		float f = lt_cone_ramp(e, inner, outer);

		sum += weight * (with_cosine ? f * (e > 0.0f ? e : 0.0f) : f);
	}
	return sum * h / 3.0f;
}

/* R, a spot's ratio (above): the integrals in pieces between the cone's
cutoff, 0 and its falloff, where the integrands bend */
static float lt_cone_ratio(float inner, float outer)
{
	float cuts[5], game = 0.0f, pass = 0.0f, low = outer, high = inner > outer ? (inner < 1.0f ? inner : 1.0f) : outer;
	int count = 0, index;

	cuts[count++] = low;
	if (low < 0.0f && high > 0.0f)
		cuts[count++] = 0.0f;
	cuts[count++] = high;
	if (high < 0.0f)
		cuts[count++] = 0.0f;
	cuts[count++] = 1.0f;
	for (index = 0; index + 1 < count; index++)
	{
		game += lt_cone_integral(cuts[index], cuts[index + 1], inner, outer, 0);
		pass += lt_cone_integral(cuts[index], cuts[index + 1], inner, outer, 1);
	}
	return pass > 0.0f ? game / pass : 0.0f;
}

/* a light's power over its colour taken to linear (c^2.2), once its kind
is known (above): a panel's 1, a fixture's its cone's R (both physical
already: their light is their own, the window only where it ends), else
r^2 J / w (a spot's times R); reach_energy J / w */
static float lt_power_scale(struct xgpu_stream_lt_light const *light, unsigned int source, float reach_energy)
{
	float cone = light->kind == XGPU_LT_LIGHT_SPOT ? lt_cone_ratio(light->cone_inner, light->cone_outer) : 1.0f;

	if (light->kind == XGPU_LT_LIGHT_PANEL)
		return 1.0f;
	if (source == XGPU_LT_LIGHT_SOURCE_FIXTURE)
		return cone;
	return light->range * light->range * reach_energy * cone;
}

static unsigned long long lt_key(struct lt_input_light const *light)
{
	return ((unsigned long long)light->key[1] << 32) | (unsigned long long)light->key[0];
}

/* the rasterizer light a copy (key) is of: its index, or NONE */
static long lt_copy_parent(struct lt_input_light const *lights, long game_count, unsigned long long key)
{
	long index;

	for (index = 0; index < game_count; index++)
	{
		unsigned long long other = lt_key(&lights[index]);

		if ((other >> 56) == XGPU_LT_LIGHT_SOURCE_GAME && (other & 0xffffffffull) == (key & 0xffffffffull))
			return index;
	}
	return NONE;
}

/* exact upper bound on records lt_lights_build_cached() can emit, including
multi-lamp vehicle headlight copies so suns, the sky dome, and default lighting
are never truncated */
int lt_lights_build_most(struct lt_inputs const *in, struct lt_input_light const *lights)
{
	int extra = 0, index;

	if (!in)
		return 0;
	for (index = 0; lights && index < in->light_count; index++)
	{
		unsigned int lamps = lights[index].lamp_count;

		if (lamps > 1u)
		{
			if (lamps > LT_HEADLIGHT_LAMPS_MOST)
				lamps = LT_HEADLIGHT_LAMPS_MOST;
			extra += (int)(lamps - 1u);
		}
	}
	return in->light_count + extra + in->sky_light_count + 2;
}

/* the lights' records and the suns', every float finite: the count */
int lt_lights_build_cached(struct lt_inputs const *in, struct lt_input_light const *lights,
	struct xgpu_stream_lt_light *records, int maximum, struct lt_falloff_cache *cache)
{
	long index, game_count = in->game_count, count = in->light_count;
	int sky_reserve = (in->has_sky ? in->sky_light_count + (in->live ? 1 : 0) : 0) +
		(in->has_default ? 1 : 0);
	int light_limit = maximum > sky_reserve ? maximum - sky_reserve : 0;
	int written = 0, flashlights = 0;
	float reach_energy = 0.0f;

	/* The Xbox attenuation texture usually lasts the whole map. Only
	reintegrate its 31 spans when the sampled curve actually changes. */
	if (in->has_falloff)
	{
		if (cache && cache->valid && !memcmp(cache->falloff, in->falloff, sizeof(in->falloff)))
			reach_energy = cache->energy;
		else
		{
			reach_energy = lt_reach_energy(in) / lt_window_energy();
			if (cache)
			{
				memcpy(cache->falloff, in->falloff, sizeof(in->falloff));
				cache->energy = reach_energy;
				cache->valid = 1;
			}
		}
	}

	for (index = 0; index < count && written < light_limit; index++)
	{
		struct lt_input_light const *light = &lights[index];
		struct xgpu_stream_lt_light *out = &records[written];
		unsigned long long key = lt_key(light);
		unsigned int source = (unsigned int)(key >> 56);
		long drawn_index = index < game_count ? index :
			source == XGPU_LT_LIGHT_SOURCE_COPY ? lt_copy_parent(lights, game_count, key) : NONE;
		struct lt_input_light const *drawn = drawn_index != NONE && lights[drawn_index].has_drawn ?
			&lights[drawn_index] : NULL;
		struct lt_input_light const *definition = drawn && drawn->has_definition ? drawn : NULL;
		int channel;

		if (!(light->radius > 0.0f) || !(light->color[0] > 0.0f || light->color[1] > 0.0f || light->color[2] > 0.0f))
			continue;
		memset(out, 0, sizeof(*out));
		if (!key)
		{
			key = ((unsigned long long)XGPU_LT_LIGHT_SOURCE_FRAME << 56) | (unsigned long long)index;
			out->flags |= XGPU_LT_LIGHT_UNSTABLE_ID;
		}
		out->id[0] = (unsigned int)(key & 0xffffffffull);
		out->id[1] = (unsigned int)(key >> 32);
		/* (a copy numbered among its own light's copies, in their markers'
		order: dynamic_lights.c's key numbers it among all the frame's copies,
		which shift as other lights' copies come and go) */
		if (source == XGPU_LT_LIGHT_SOURCE_COPY)
		{
			int other;
			unsigned int number = 1;

			for (other = 0; other < written; other++)
			{
				if (records[other].id[0] == out->id[0] && (records[other].id[1] >> 24) == XGPU_LT_LIGHT_SOURCE_COPY)
					number++;
			}
			out->id[1] = ((unsigned int)XGPU_LT_LIGHT_SOURCE_COPY << 24) | number;
		}
		out->flags |= light->flags & 0x1fu;
		/* (from its tags: lt_lights.c's lt_light_still, #1699) */
		if (light->still)
			out->flags |= XGPU_LT_LIGHT_STILL;
		if (light->baked)
			out->flags |= XGPU_LT_LIGHT_BAKED;
		out->object = light->object != NONE ? (unsigned int)light->object : 0xffffffffu;
		/* (one of the port's own lights (light_sources.c) on an object, its
		key's kind 2, or a firer's flames, 3: that object's, its handle in the
		key; it is a light on an object (a bolt's, a thruster's glow), whose k
		is a point's on an object, not an explosion's: lt_power_scale) */
		if ((source == 2 || source == 3) && out->object == 0xffffffffu)
		{
			out->object = (unsigned int)(key & 0xffffffffull);
			/* (a projectile's own light, a needle's: a projectile's light, as
			the game's own projectiles' are flagged) */
			if (light->carrier_exists && light->carrier_projectile)
				out->flags |= XGPU_LT_LIGHT_PROJECTILE;
		}
		/* (its owner in every mode: the object it is on as the ray-traced
		scene has it, a held weapon's holder, not its top parent, which
		on a vehicle's rider is the vehicle (world_proxies_source_rays_object;
		world_rt_owner is the handle's arithmetic alone). dynamic_lights.c
		records one only with ray-traced shadows,
		and none for its own lights, the ammo counter's in its holder's
		hands among them. The pass's rays leave the owner out, and its
		lights never light the owner's own surfaces (the old light pass's
		direct_one): a light on its carrier's model would light that model
		from a few centimetres) */
		out->owner = light->owner;
		if (!out->owner && out->object != 0xffffffffu && light->carrier_exists)
			out->owner = light->carrier_owner;
		out->gel_slot = -1;
		out->gel_tag = -1;
		lt_copy3(out->position, light->position[0], light->position[1], light->position[2]);
		lt_copy3(out->emitter, light->position[0], light->position[1], light->position[2]);
		lt_copy3(out->forward, light->axis[0], light->axis[1], light->axis[2]);
		if (drawn)
			lt_copy3(out->up, drawn->drawn_up[0], drawn->drawn_up[1], drawn->drawn_up[2]);
		else
			lt_copy3(out->up, 0.0f, 0.0f, 1.0f);
		out->range = light->radius;
		lt_copy3(out->color, light->color[0], light->color[1], light->color[2]);
		out->cone_inner = out->cone_outer = -1.0f;
		out->kind = XGPU_LT_LIGHT_POINT;
		if (definition)
		{
			if (definition->falloff_cosine != -1.0f)
			{
				out->kind = XGPU_LT_LIGHT_SPOT;
				out->cone_inner = definition->falloff_cosine;
				out->cone_outer = definition->cutoff_cosine;
			}
			if (definition->definition_flags & (1u << LT_DEFINITION_NO_SPECULAR_BIT))
				out->flags |= XGPU_LT_LIGHT_NO_SPECULAR;
			if (definition->definition_flags & (1u << LT_DEFINITION_DONT_LIGHT_OWN_OBJECT_BIT))
				out->flags |= XGPU_LT_LIGHT_NOT_OWN_OBJECT;
			if (definition->gel_index != NONE)
			{
				out->flags |= XGPU_LT_LIGHT_GEL;
				out->gel_tag = definition->gel_index;
			}
			/* (the game draws a spot with a gel and a highlight in a specular
			pass of its own, out to the specular radius along its beam:
			rasterizer_xbox_environment.c's _specular_light_begin. The lane's
			highlight takes that pass's term: lt/lt2_direct_classic.glsl) */
			if (definition->falloff_cosine != -1.0f && definition->gel_index != NONE &&
				!(definition->definition_flags & (1u << LT_DEFINITION_NO_SPECULAR_BIT)) &&
				definition->specular_radius_multiplier > 0.0f)
				out->spot_specular_radius = definition->specular_radius_multiplier * light->radius;
		}
		else if (light->flags & XGPU_LT_LIGHT_PANEL_FLAG)
			out->kind = XGPU_LT_LIGHT_PANEL;
		else if (light->cone_scale > 0.0f)
		{
			/* (an own light's cone: scale (cos - outer), offset -scale outer) */
			out->kind = XGPU_LT_LIGHT_SPOT;
			out->cone_outer = -light->cone_offset / light->cone_scale;
			out->cone_inner = out->cone_outer + 1.0f / light->cone_scale;
		}
		/* (the light datum's own flag: on the first-person weapon) */
		if (source == XGPU_LT_LIGHT_SOURCE_GAME && light->first_person)
			out->flags |= XGPU_LT_LIGHT_FIRST_PERSON;
		/* (a gel's frame as the gel pass turns it; the flashlights' slots in
		the order dynamic_lights_flashlights gives them) */
		if (index < game_count && light->has_gel)
		{
			lt_copy3(out->forward, light->gel_forward[0], light->gel_forward[1], light->gel_forward[2]);
			lt_copy3(out->up, light->gel_up[0], light->gel_up[1], light->gel_up[2]);
			lt_copy3(out->left, light->gel_left[0], light->gel_left[1], light->gel_left[2]);
			if ((light->flags & XGPU_LT_LIGHT_FLASHLIGHT) && !(light->flags & XGPU_LT_LIGHT_MODELS_ONLY) &&
				flashlights < LT_FLASHLIGHT_SLOTS)
			{
				/* (its gel cube itself where the scene has it, its texels whole,
				projected per pixel as the game does: the table's cookie, 80
				texels square and warped, lost the gel's rings) */
				out->gel_slot = light->gel_texture_slot ? (int)(XGPU_LT_GEL_TEXTURE + light->gel_texture_slot) :
					flashlights;
				flashlights++;
				if (light->object != NONE && light->has_lamp)
					lt_copy3(out->emitter, light->lamp[0], light->lamp[1], light->lamp[2]);
			}
			/* (every other gel, a lamp's, an alarm's turning beams: its cube
			map itself, in this frame) */
			else if (light->gel_texture_slot)
				out->gel_slot = (int)(XGPU_LT_GEL_TEXTURE + light->gel_texture_slot);
		}
		else
			lt_left(out);
		/* (a cone of every way: a point) */
		if (out->kind == XGPU_LT_LIGHT_SPOT && !(out->cone_outer > -1.0f))
		{
			out->kind = XGPU_LT_LIGHT_POINT;
			out->cone_inner = out->cone_outer = -1.0f;
		}
		/* (a vehicle's headlight: a spot through a gel on a vehicle, the
		Warthog's "headlights light", lit while it has a driver; the
		ray-traced lighting gives it a gain of its own, lt/lt2_lights.glsl's
		LT2_HEADLIGHT_GAIN) */
		if (out->kind == XGPU_LT_LIGHT_SPOT && (out->flags & XGPU_LT_LIGHT_GEL) &&
			!(out->flags & XGPU_LT_LIGHT_FLASHLIGHT) && light->carrier_exists)
		{
			if (light->carrier_vehicle & 1u)
				out->flags |= XGPU_LT_LIGHT_HEADLIGHT;
			else if (light->carrier_vehicle & 2u)
			{
				/* Third-person / AI handheld flashlights (e.g. Marine Assault Rifle
				flashlight_marine, co-op players): promote to full path-traced
				shadow-casting gel spotlights with specular & physical reach. */
				out->flags |= XGPU_LT_LIGHT_FLASHLIGHT;
				out->flags &= ~(XGPU_LT_LIGHT_NO_SPECULAR | XGPU_LT_LIGHT_MODELS_ONLY);
				if (out->range < 5.2f)
					out->range = 5.2f;
			}
		}
		/* (the emitter's size: what is seen to glow there, lt_lights_inputs.h's
		visible_radius; a panel's its own area (light_sources.c: radius
		squared in its cone offset); nothing seen, a point) */
		out->emitter_radius = out->kind == XGPU_LT_LIGHT_PANEL ? (light->cone_offset > 0.0f ?
			sqrtf(light->cone_offset) : 0.0f) : light->visible_radius > 0.0f ? light->visible_radius : 0.0f;
		/* (the thing that glows is about the light, whole: the object it is
		on (a projectile's light, a powerup's own: lt_lights.c gave them its
		bounding sphere), or its effect's glowing particles (an explosion's
		fireball, a bolt's impact flash: their spread about it)) */
		if (out->kind != XGPU_LT_LIGHT_PANEL && out->emitter_radius > 0.0f && light->glowing)
		{
			out->flags |= XGPU_LT_LIGHT_GLOWING_EMITTER;
			/* Cap expanding fireball softening radius so near-field 1/max(d2, r2)
			irradiance is not crushed by 4-10x on large plasma/frag explosions. */
			if (out->emitter_radius > 0.50f)
				out->emitter_radius = 0.50f;
		}
		/* (the power: its flux from the game's light, once its kind is
		known, above) */
		out->power_scale = lt_power_scale(out, source, reach_energy);
		lt_light_colour_drawn(light->color, out->power);
		for (channel = 0; channel < 3; channel++)
			out->power[channel] *= out->power_scale;
		/* (under RT lighting, the 2001 Xbox light tag radii were clamped tight
		because unshadowed lights bled through walls. Keep power_scale and
		power computed from light->radius so near-field brightness stays exact,
		then expand range to the physical 1e-3 cutoff for physical 1/d^2 lights
		-- flashlights, headlights, baked physical glows, and glowing explosion
		emitters -- without distorting hybrid-classic dynamic lights whose
		lt2_light_classic reads range directly) */
		if (out->kind != XGPU_LT_LIGHT_PANEL && source != XGPU_LT_LIGHT_SOURCE_FIXTURE &&
			(out->flags & (XGPU_LT_LIGHT_FLASHLIGHT | XGPU_LT_LIGHT_HEADLIGHT | XGPU_LT_LIGHT_BAKED |
				XGPU_LT_LIGHT_GLOWING_EMITTER)))
		{
			float peak = out->power[0];
			float max_reach = 64.0f;

			if (out->power[1] > peak)
				peak = out->power[1];
			if (out->power[2] > peak)
				peak = out->power[2];
			if (out->flags & XGPU_LT_LIGHT_FLASHLIGHT)
				peak *= 4.0f;
			else if (out->flags & XGPU_LT_LIGHT_HEADLIGHT)
				peak *= 16.0f / (float)(light->lamp_count > 0 ? light->lamp_count : 1u);
			else if ((out->flags & XGPU_LT_LIGHT_GLOWING_EMITTER) && !(out->flags & XGPU_LT_LIGHT_PROJECTILE))
			{
				peak *= 4.5f;
				max_reach = 28.0f;
			}
			else if (out->flags & XGPU_LT_LIGHT_GLOWING_EMITTER)
				max_reach = 18.0f;
			if (peak > 0.0f)
			{
				float phys_reach = sqrtf(peak / 1.0e-3f);

				if (phys_reach > max_reach)
					phys_reach = max_reach;
				if (phys_reach > out->range)
					out->range = phys_reach;
			}
		}
		/* Use the same radiosity units as the source light tag. B30 has coloured
		placements on a shared white lamp. A50 and C10 leave these fields zero. */
		if (source == XGPU_LT_LIGHT_SOURCE_FIXTURE && (out->kind == XGPU_LT_LIGHT_POINT ||
			out->kind == XGPU_LT_LIGHT_SPOT) && !(out->flags & XGPU_LT_LIGHT_GEL) &&
			light->fixture.intensity > 0.0f && light->fixture.intensity < 1.0e6f)
		{
			float const *colour = light->fixture.color;

			if (colour[0] >= 0.0f && colour[0] <= 1.0f && colour[1] >= 0.0f && colour[1] <= 1.0f &&
				colour[2] >= 0.0f && colour[2] <= 1.0f && lt_light_luminance(colour) > 0.0f)
			{
				float linear[3], scale = light->fixture.intensity * LT_TOOL_K;

				lt_light_colour_tool(colour, linear);
				out->flags |= XGPU_LT_LIGHT_FIXTURE_PLACEMENT;
				out->fixture_power_r = linear[0] * scale;
				out->fixture_power_g = linear[1] * scale;
				out->fixture_power_b = linear[2] * scale;
			}
		}
		/* (a level lit live, every record says so (xgpu_stream.h's
		XGPU_LT_LIGHT_REAL_SKY): the backend drops the lightmap by it, a level
		with no sky lights too) */
		if (in->live)
			out->flags |= XGPU_LT_LIGHT_REAL_SKY;
		written++;
		/* (a vehicle's headlight from its lamps, its light shared among them
		(lt_lights.c's lt_headlight_lamps): each lamp its emitter, where its
		light and its beam leave from, its gel projected from there in the
		gel's frame (lt2_lights.glsl's lt2_light_gel), the lamps a few inches
		apart, their pools on the ground the tags' all but exactly. Its
		position stays the game's, the projector's on the hood, as the
		game's light block has it (xgpu_vulkan_lt2_lights_grid.c's
		lt2_record finds a record by it; its copies are added after it,
		lt2_changing). The first lamp this record, the rest its copies,
		numbered among its copies as the game's lights' are) */
		if ((out->flags & XGPU_LT_LIGHT_HEADLIGHT) && light->lamp_count > 0)
		{
			unsigned int lamp, lamps = light->lamp_count;

			if (lamps > LT_HEADLIGHT_LAMPS_MOST)
				lamps = LT_HEADLIGHT_LAMPS_MOST;
			/* (and its classic term shared too: the game's draws its lights
			added in its gamma, so each lamp's colour as drawn a lamps'th of
			the light's, its power a lamps'th of the power: the scale back to
			that colour (xgpu_vulkan_lt2_lights_grid.c's lt2_classic_scale, 1
			over power_scale) lamps^-1.2 of the light's) */
			for (channel = 0; channel < 3; channel++)
				out->power[channel] /= (float)lamps;
			out->power_scale *= powf((float)lamps, 1.2f);
			lt_copy3(out->emitter, light->lamps[0][0], light->lamps[0][1], light->lamps[0][2]);
			for (lamp = 1; lamp < lamps && written < light_limit; lamp++)
			{
				struct xgpu_stream_lt_light *copy = &records[written];
				unsigned int number = 1;
				int other;

				*copy = *out;
				lt_copy3(copy->emitter, light->lamps[lamp][0], light->lamps[lamp][1], light->lamps[lamp][2]);
				for (other = 0; other < written; other++)
				{
					if (records[other].id[0] == copy->id[0] && (records[other].id[1] >> 24) == XGPU_LT_LIGHT_SOURCE_COPY)
						number++;
				}
				copy->id[1] = ((unsigned int)XGPU_LT_LIGHT_SOURCE_COPY << 24) | number;
				written++;
			}
		}
	}
	written = lt_suns(in, records, written, maximum);
	/* (the BSP's default lighting, as the tag stores it: lt_lights.h's
	XGPU_LT_LIGHT_DEFAULT_LIGHTING) */
	if (in->has_default && written < maximum)
	{
		struct xgpu_stream_lt_light *out = &records[written];

		memset(out, 0, sizeof(*out));
		out->id[1] = (unsigned int)XGPU_LT_LIGHT_SOURCE_SUN << 24;
		out->id[0] = 0xfffffffeu;
		out->kind = XGPU_LT_LIGHT_DEFAULT_LIGHTING;
		out->object = 0xffffffffu;
		out->gel_slot = -1;
		out->gel_tag = -1;
		lt_copy3(out->position, in->default_ambient[0], in->default_ambient[1], in->default_ambient[2]);
		lt_copy3(out->color, in->default_color[0][0], in->default_color[0][1], in->default_color[0][2]);
		lt_copy3(out->forward, in->default_direction[0][0], in->default_direction[0][1], in->default_direction[0][2]);
		lt_copy3(out->power, in->default_color[1][0], in->default_color[1][1], in->default_color[1][2]);
		lt_copy3(out->up, in->default_direction[1][0], in->default_direction[1][1], in->default_direction[1][2]);
		written++;
	}
	/* (every float finite: none not a number or infinite reaches the pass) */
	{
		int word;

		for (index = 0; index < written; index++)
		{
			float *values = &records[index].position[0];

			for (word = 0; word < 28; word++)
			{
				if (!isfinite(values[word]))
					values[word] = 0.0f;
			}
		}
	}
	return written;
}

int lt_lights_build_list(struct lt_inputs const *in, struct lt_input_light const *lights,
	struct xgpu_stream_lt_light *records, int maximum)
{
	return lt_lights_build_cached(in, lights, records, maximum, NULL);
}

/* ---------- the object lamps */

/* the frame's object lamps after the list: records of kind
XGPU_LT_LIGHT_OBJECT_EMITTER, every one the inputs took (the caller's room
holds them all: maximum), in the order taken; the count with them */
int lt_lights_build_lamps(struct lt_inputs const *in, struct lt_input_lamp const *taken_lamps,
	struct xgpu_stream_lt_light *lights, int count, int maximum)
{
	long lamps = in->lamp_count, index, taken;
	int sides = in->has_sides;

	for (taken = 0; taken < lamps && count < maximum; taken++)
	{
		struct xgpu_stream_lt_light *out = &lights[count++];
		struct lt_input_lamp const *lamp;

		index = taken;
		lamp = &taken_lamps[index];
		memset(out, 0, sizeof(*out));
		out->id[0] = (unsigned int)index;
		out->kind = XGPU_LT_LIGHT_OBJECT_EMITTER;
		out->flags = (sides && (lamp->sides & 3) == 2 ? XGPU_LT_LAMP_TWO_SIDED : 0) |
			(sides && (lamp->sides & LT_LAMP_SIDE_ADDITIVE) ? XGPU_LT_LAMP_ADDITIVE : 0) |
			(in->live ? XGPU_LT_LIGHT_REAL_SKY : 0);
		out->object = (unsigned int)in->lamps_in_world;
		out->owner = lamp->owner;
		out->gel_slot = -1;
		out->gel_tag = -1;
		memcpy(out->position, lamp->corners, sizeof(float) * 3);
		memcpy(out->forward, lamp->corners + 3, sizeof(float) * 3);
		memcpy(out->up, lamp->corners + 6, sizeof(float) * 3);
		memcpy(out->power, lamp->radiance, sizeof(float) * 3);
		out->cone_inner = out->cone_outer = -1.0f;
		out->power_scale = 1.0f;
	}
	return count;
}

#ifdef LT_LIGHTS_UNIT
/* ---------- the replay's unit (lt_lights_unit.so)

A frame's LT_INPUTS record (its header, lights and lamps) and the LT_LIGHTS
table the game sent with it: the table built again by this code, the level's
light sources' triangles (lt_emitters.c's, kind XGPU_LT_LIGHT_EMITTER: a
share of its set each frame, not built here) and the BSP's still lights'
share (lt_lights.c's still survey: XGPU_LT_LIGHT_STILL_SET and the records
flagged XGPU_LT_LIGHT_SURVEYED after it) taken from the recorded table in
their place, after the lights. The count, or -1 where the inputs are not
this layout's */
__attribute__((visibility("default"))) int lt_lights_unit_version = LT_INPUTS_VERSION;

__attribute__((visibility("default"))) int lt_lights_unit_build(void const *record, unsigned int bytes,
	struct xgpu_stream_lt_light const *recorded, int recorded_count, struct xgpu_stream_lt_light *out, int maximum)
{
	struct lt_inputs const *in = record;
	struct lt_input_light const *lights;
	struct lt_input_lamp const *lamps;
	int count, index;

	if (bytes < sizeof(*in) || in->version != LT_INPUTS_VERSION || in->bytes != bytes || in->light_count < 0 ||
		in->lamp_count < 0 || in->sky_light_count < 0 || in->sky_light_count > LT_INPUTS_SKY_LIGHTS ||
		sizeof(*in) + (unsigned long)in->light_count * sizeof(*lights) + (unsigned long)in->lamp_count * sizeof(*lamps) !=
			bytes)
		return -1;
	lights = (struct lt_input_light const *)(in + 1);
	if (maximum < lt_lights_build_most(in, lights) + recorded_count)
		return -1;
	lamps = (struct lt_input_lamp const *)(lights + in->light_count);
	count = lt_lights_build_list(in, lights, out, maximum);
	for (index = 0; index < recorded_count && count < maximum; index++)
	{
		/* (and the effects' and contrails' glows and node-attached emitters,
		lt_lights.c's, of no input) */
		if (recorded[index].kind == XGPU_LT_LIGHT_EMITTER || recorded[index].kind == XGPU_LT_LIGHT_STILL_SET ||
			(recorded[index].flags & XGPU_LT_LIGHT_SURVEYED) ||
			(recorded[index].id[1] >> 24) == XGPU_LT_LIGHT_SOURCE_EFFECT ||
			(recorded[index].id[1] >> 24) == XGPU_LT_LIGHT_SOURCE_ATTACHED)
			out[count++] = recorded[index];
	}
	return lt_lights_build_lamps(in, lamps, out, count, maximum);
}
#endif
