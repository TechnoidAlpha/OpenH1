/*
SKY_LAYERS.C

Our own replacements for ui.map's sky layers under the menu's particle
galaxy (sky_layers.h): the nebula in place of sky\sky_x10\bitmaps\space, the
stars in place of sky\space\bitmaps\stars and the mask in place of
sky\space\bitmaps\star mask, each baked once into an image (never evaluated
per pixel per frame), in the sky's own mapping.

The stars and the mask are procedural tiles, the Galaxy-3D prototype's
(layers.frag), fitted to the retail layers' statistics, not their pixels.

The nebula keeps the original's colours: it is baked when the sky first
draws it, from the map's own nebula bitmap as the game has loaded it, which
gives the broad colour, times our finer cloud detail, a brightness of mean 1
that leaves the colours alone. Nothing of the bitmap is stored or shipped.
If the bitmap cannot be read, the nebula is our own cloud alone, in the same
palette. Like the original, it wraps around the sky but is not repeated up
and down: it fades to black at its top and bottom edges, which the sky
stretches.

display.menu_stars_brightness brightens the stars (and the galaxy's point
stars, galaxy_image.c) past the original's.

The planet in place of sky\planets\threshold space is a sphere lit by real
lights, baked like the nebula when the sky first draws it, from the sprite as
the game has loaded it (sky_planet.c), with display.menu_planet_bump's relief
(baked again when it changes).
*/

#include "sky_layers.h"
#include "sky_planet.h"
#include "../game/galaxy_sky.h" /* port: port/linux/game/galaxy_sky.c */
#include "platform.h"
#include "port_config.h"
#include "xgpu.h"
#include "xgpu_images.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef HALO_VULKAN

/* the tiles' sizes: finer than the originals' (128, 256 and 64), as the sky
magnifies them (1024 stars and 512 nebula stay crisp at 4K) */
#define NEBULA_SIZE 512
#define STARS_SIZE 1024
#define MASK_SIZE 256

/* the prototype's fitted values (Galaxy-3D runs/layers-u.json) */
#define STAR_CELLS 48
#define STAR_PROBABILITY 0.85f
#define STAR_B0 0.055f
#define STAR_ALPHA 1.3f
#define STAR_CORE 0.0021f
#define STAR_HALO 0.005f
#define STAR_HALO_GAIN 0.6f
#define STAR_HALO_THRESHOLD 4.0f
#define MASK_PERIOD 7
#define MASK_MEAN 0.365f
#define MASK_GAIN 1.3f
#define MASK_MAX 0.8f
#define NEBULA_PERIOD 2
#define NEBULA_WARP 1.0f
/* the detail over the bitmap's colours: 0 none, 1 all of it */
#define NEBULA_DETAIL 0.7f
/* our own cloud, when the bitmap cannot be read */
#define NEBULA_GAIN 0.19f
#define NEBULA_CONTRAST 1.6f
#define NEBULA_BASE 0.15f
#define NEBULA_FADE_IN 0.16f, 0.34f
#define NEBULA_FADE_OUT 0.72f, 0.94f
/* display.menu_stars_brightness's range */
#define STARS_BRIGHTNESS_MOST 4.0f
/* display.menu_planet_bump's range */
#define PLANET_BUMP_MOST 2.0f

static struct
{
	/* baked once, kept, as a deleted image's last frames may still read its
	pixels (the stars baked again for another brightness) */
	unsigned char *pixels[SKY_LAYER_COUNT];
	unsigned long size[SKY_LAYER_COUNT];
	unsigned long levels[SKY_LAYER_COUNT];
	unsigned int image[SKY_LAYER_COUNT];
	int chosen_said[SKY_LAYER_COUNT];
	/* the stars' bake's brightness */
	float stars_gain;
	/* the planet's bake's bump */
	float planet_bump;
	/* the registered layers: the nebula and the planet are made when first
	drawn (the planet baked, or not to be tried again) */
	int registered, nebula_baked, planet_baked, planet_failed;
} layers;

static uint32_t layer_hash(uint32_t x, uint32_t y, uint32_t z)
{
	x = x * 1664525u + 1013904223u;
	y = y * 1664525u + 1013904223u;
	z = z * 1664525u + 1013904223u;
	x += y * z; y += z * x; z += x * y;
	x ^= x >> 16; y ^= y >> 16; z ^= z >> 16;
	x += y * z; y += z * x; z += x * y;
	return x ^ y ^ z;
}

static float h1(int cx, int cy, int period, uint32_t seed)
{
	int wx = ((cx % period) + period) % period, wy = ((cy % period) + period) % period;

	return (float)(layer_hash((uint32_t)wx, (uint32_t)wy, seed) & 0xffffffu) / 16777216.0f;
}

static float mixf(float a, float b, float t)
{
	return a + (b - a) * t;
}

static float smoothstepf(float e0, float e1, float x)
{
	float t = (x - e0) / (e1 - e0);

	t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
	return t * t * (3.0f - 2.0f * t);
}

/* periodic value noise, quintic fade */
static float vnoise(float x, float y, int period, uint32_t seed)
{
	float ix = floorf(x), iy = floorf(y), fx = x - ix, fy = y - iy;
	int cx = (int)ix, cy = (int)iy;
	float wx = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f);
	float wy = fy * fy * fy * (fy * (fy * 6.0f - 15.0f) + 10.0f);
	float a = h1(cx, cy, period, seed), b = h1(cx + 1, cy, period, seed);
	float d = h1(cx, cy + 1, period, seed), e = h1(cx + 1, cy + 1, period, seed);

	return mixf(mixf(a, b, wx), mixf(d, e, wx), wy);
}

static float fbm(float u, float v, int period, uint32_t seed, int octaves)
{
	float value = 0.0f, amplitude = 0.5f, sum = 0.0f;
	int k;

	for (k = 0; k < octaves; k++)
	{
		value += amplitude * vnoise(u * (float)period, v * (float)period, period, seed + (uint32_t)k * 77u);
		sum += amplitude;
		amplitude *= 0.5f;
		period *= 2;
	}
	return value / sum;
}

static float layer_mask(float u, float v)
{
	float f = fbm(u, v, MASK_PERIOD, 11u, 4), m = MASK_MEAN + (f - 0.5f) * MASK_GAIN;

	return m < 0.0f ? 0.0f : m > MASK_MAX ? MASK_MAX : m;
}

/* our own cloud, when the bitmap cannot be read */
static void layer_nebula(float u, float v, float rgb[3])
{
	int p = NEBULA_PERIOD;
	uint32_t s = 31u;
	float qx = fbm(u, v, p, s, 4), qy = fbm(u + 0.37f, v + 0.37f, p, s + 5u, 4);
	float wu = u + NEBULA_WARP * (qx - 0.5f) / (float)p, wv = v + NEBULA_WARP * (qy - 0.5f) / (float)p;
	float d = fbm(wu, wv, p, s + 9u, 6);
	float hue = fbm(wu + 0.11f, wv + 0.11f, p, s + 13u, 3);
	float fil = 1.0f - fabsf(2.0f * fbm(wu * 2.0f + 0.5f, wv * 2.0f + 0.5f, p, s + 17u, 4) - 1.0f);
	float dens = powf(smoothstepf(0.45f, 0.75f, d) * (0.1f + 0.9f * fbm(wu * 3.0f, wv * 3.0f, p, s + 23u, 4)) * 1.6f,
		NEBULA_CONTRAST);
	float fade = smoothstepf(NEBULA_FADE_IN, v) * (1.0f - smoothstepf(NEBULA_FADE_OUT, v));
	static float const blue[3] = { 0.36f, 0.48f, 1.0f }, mag[3] = { 0.62f, 0.16f, 0.55f }, org[3] = { 0.95f, 0.5f, 0.15f };
	float t = smoothstepf(0.25f, 0.55f, hue);
	float f10 = powf(fil, 10.0f) * smoothstepf(0.45f, 0.6f, d) * (1.0f - smoothstepf(0.3f, 0.6f, hue));
	int c;

	dens = NEBULA_BASE * smoothstepf(0.2f, 0.6f, d) + (1.0f - NEBULA_BASE) * dens;
	for (c = 0; c < 3; c++)
		rgb[c] = NEBULA_GAIN * fade * dens * (mixf(mag[c], blue[c], t) + 0.6f * org[c] * f10);
}

static float layer_stars(float u, float v, float gain)
{
	float n = (float)STAR_CELLS, x = u * n, y = v * n, sum = 0.0f;
	int cx0 = (int)floorf(x), cy0 = (int)floorf(y), i, j;
	uint32_t s = 101u;

	for (j = -1; j <= 1; j++)
		for (i = -1; i <= 1; i++)
		{
			int cx = cx0 + i, cy = cy0 + j;
			float px, py, braw, b, dx, dy, r2;

			if (h1(cx, cy, STAR_CELLS, s) > STAR_PROBABILITY)
				continue;
			px = (float)cx + h1(cx, cy, STAR_CELLS, s + 1u);
			py = (float)cy + h1(cx, cy, STAR_CELLS, s + 2u);
			braw = STAR_B0 * powf(fmaxf(h1(cx, cy, STAR_CELLS, s + 3u), 1e-6f), -1.0f / STAR_ALPHA);
			b = braw < 1.0f ? braw : 1.0f;
			dx = (x - px) / n;
			dy = (y - py) / n;
			r2 = dx * dx + dy * dy;
			sum += b * expf(-0.5f * r2 / (STAR_CORE * STAR_CORE));
			if (braw > STAR_HALO_THRESHOLD)
				sum += STAR_HALO_GAIN * b * expf(-0.5f * r2 / (STAR_HALO * STAR_HALO));
		}
	sum *= gain;
	return sum < 1.0f ? sum : 1.0f;
}

static unsigned char layer_byte(float value)
{
	value = value * 255.0f + 0.5f;
	return value <= 0.0f ? 0 : value >= 255.0f ? 255 : (unsigned char)value;
}

static float stars_brightness(void)
{
	float gain = (float)config_real("display.menu_stars_brightness");

	return gain >= 1.0f ? (gain <= STARS_BRIGHTNESS_MOST ? gain : STARS_BRIGHTNESS_MOST) : 1.0f;
}

static float planet_bump(void)
{
	float bump = (float)config_real("display.menu_planet_bump");

	return bump > 0.0f ? (bump <= PLANET_BUMP_MOST ? bump : PLANET_BUMP_MOST) : 0.0f;
}

static unsigned char *layer_pixels(int which, unsigned long size)
{
	unsigned long largest;

	if (!layers.pixels[which])
		layers.pixels[which] = malloc(size * size * 4);
	layers.size[which] = size;
	layers.levels[which] = 1;
	for (largest = size; largest > 1; largest >>= 1)
		layers.levels[which]++;
	return layers.pixels[which];
}

/* the stars or the mask */
static int layer_bake(int which)
{
	unsigned long size = which == SKY_LAYER_STARS ? STARS_SIZE : MASK_SIZE, x, y;
	unsigned char *pixels = layer_pixels(which, size);
	float gain = stars_brightness();

	if (!pixels)
		return 0;
	for (y = 0; y < size; y++)
		for (x = 0; x < size; x++)
		{
			float u = ((float)x + 0.5f) / (float)size, v = ((float)y + 0.5f) / (float)size;
			float value = which == SKY_LAYER_STARS ? layer_stars(u, v, gain) : layer_mask(u, v);
			unsigned char *out = pixels + (y * size + x) * 4;

			out[0] = out[1] = out[2] = layer_byte(value);
			out[3] = 255;
		}
	if (which == SKY_LAYER_STARS)
		layers.stars_gain = gain;
	return 1;
}

/* a bitmap's first level, as ARGB words (malloc's), or NULL */
static DWORD *layer_words_read(unsigned long data, const struct xgpu_texture_description *description)
{
	unsigned long width = description->width, height = description->height;
	unsigned char const *texels = (unsigned char const *)PLATFORM_PHYSICAL_TO_VIRTUAL(data);
	DWORD *words;

	if (!data || description->cube_map || description->depth > 1 || !width || !height || width > 1024 ||
		height > 1024 || description->format == 0x0b)
	{
		return NULL;
	}
	words = malloc(width * height * sizeof(DWORD));
	if (!words)
		return NULL;
	if (description->compressed)
		xgpu_texture_decode_dxt(description, 0, texels, words);
	else if (!xgpu_texture_decode_level(description, 0, texels, NULL, words))
	{
		free(words);
		return NULL;
	}
	return words;
}

/* the bitmap's first level, as RGB floats (malloc's), or NULL */
static float *nebula_guide_read(unsigned long data, const struct xgpu_texture_description *description)
{
	unsigned long count = description->width * description->height, index;
	DWORD *words = layer_words_read(data, description);
	float *guide;

	if (!words)
		return NULL;
	guide = malloc(count * 3 * sizeof(float));
	if (!guide)
	{
		free(words);
		return NULL;
	}
	/* (ARGB words) */
	for (index = 0; index < count; index++)
	{
		guide[index * 3 + 0] = (float)((words[index] >> 16) & 0xff) / 255.0f;
		guide[index * 3 + 1] = (float)((words[index] >> 8) & 0xff) / 255.0f;
		guide[index * 3 + 2] = (float)(words[index] & 0xff) / 255.0f;
	}
	free(words);
	return guide;
}

/* the bitmap's colour at u, v as the sky reads it: bilinear, around in u,
its edge stretched in v */
static void nebula_guide_sample(float const *guide, unsigned long width, unsigned long height, float u, float v,
	float rgb[3])
{
	float x = u * (float)width - 0.5f, y = v * (float)height - 0.5f, fx, fy;
	long x0, y0, x1, y1;
	int c;

	y = y < 0.0f ? 0.0f : y > (float)(height - 1) ? (float)(height - 1) : y;
	x0 = (long)floorf(x);
	y0 = (long)floorf(y);
	fx = x - (float)x0;
	fy = y - (float)y0;
	x1 = ((x0 + 1) % (long)width + (long)width) % (long)width;
	x0 = (x0 % (long)width + (long)width) % (long)width;
	y1 = y0 + 1 < (long)height ? y0 + 1 : y0;
	for (c = 0; c < 3; c++)
	{
		float a = guide[(y0 * width + x0) * 3 + c], b = guide[(y0 * width + x1) * 3 + c];
		float d = guide[(y1 * width + x0) * 3 + c], e = guide[(y1 * width + x1) * 3 + c];

		rgb[c] = mixf(mixf(a, b, fx), mixf(d, e, fx), fy);
	}
}

/* our cloud's fine detail, its brightness before it is made mean 1 */
static float nebula_detail(float u, float v)
{
	int p = NEBULA_PERIOD;
	uint32_t s = 31u;
	float qx = fbm(u, v, p, s, 4), qy = fbm(u + 0.37f, v + 0.37f, p, s + 5u, 4);
	float wu = u + NEBULA_WARP * (qx - 0.5f) / (float)p, wv = v + NEBULA_WARP * (qy - 0.5f) / (float)p;
	float fil = 1.0f - fabsf(2.0f * fbm(wu + 0.5f, wv + 0.5f, 12, s + 17u, 4) - 1.0f);
	float grain = fbm(wu, wv, 24, s + 23u, 3);

	return (0.6f + 0.4f * fil * fil) * (0.7f + 0.6f * grain);
}

static int nebula_bake(unsigned long data, const struct xgpu_texture_description *description)
{
	unsigned long started = GetTickCount(), size = NEBULA_SIZE, x, y;
	unsigned char *pixels = layer_pixels(SKY_LAYER_NEBULA, size);
	float *guide = description ? nebula_guide_read(data, description) : NULL;
	float *detail = NULL;
	double sum = 0.0;
	float mean = 1.0f;

	if (!pixels)
	{
		free(guide);
		return 0;
	}
	/* (texels not there yet: the original drawn, and chosen again later) */
	if (guide)
	{
		unsigned long index, count = description->width * description->height * 3;
		float most = 0.0f;

		for (index = 0; index < count; index++)
			most = guide[index] > most ? guide[index] : most;
		if (most <= 0.0f)
		{
			free(guide);
			xgpu_texture_replacements_changed();
			return 0;
		}
		detail = malloc(size * size * sizeof(float));
	}
	if (detail)
	{
		for (y = 0; y < size; y++)
			for (x = 0; x < size; x++)
			{
				float value = nebula_detail(((float)x + 0.5f) / (float)size, ((float)y + 0.5f) / (float)size);

				detail[y * size + x] = value;
				sum += value;
			}
		mean = (float)(sum / (double)(size * size));
	}
	for (y = 0; y < size; y++)
		for (x = 0; x < size; x++)
		{
			float u = ((float)x + 0.5f) / (float)size, v = ((float)y + 0.5f) / (float)size, rgb[3];
			unsigned char *out = pixels + (y * size + x) * 4;

			if (detail)
			{
				float gain = 1.0f + NEBULA_DETAIL * (detail[y * size + x] / mean - 1.0f);

				nebula_guide_sample(guide, description->width, description->height, u, v, rgb);
				rgb[0] *= gain;
				rgb[1] *= gain;
				rgb[2] *= gain;
			}
			else
				layer_nebula(u, v, rgb);
			out[0] = layer_byte(rgb[0]);
			out[1] = layer_byte(rgb[1]);
			out[2] = layer_byte(rgb[2]);
			out[3] = 255;
		}
	platform_log("sky layers: the nebula baked in %lu ms, %s", GetTickCount() - started,
		detail ? "the bitmap's colours with our detail" : "our own cloud (the bitmap could not be read)");
	free(detail);
	free(guide);
	layers.nebula_baked = 1;
	return 1;
}

/* the planet from the sprite as loaded: 1 baked, 0 not now (its texels not
there yet: chosen again), -1 never (the original drawn) */
static int planet_bake(unsigned long data, const struct xgpu_texture_description *description)
{
	unsigned long started = GetTickCount(), width = description->width, index;
	DWORD *words;
	unsigned char *pixels;
	DWORD any = 0;
	float bump = planet_bump();

	if (description->width != description->height || width < 64)
		return -1;
	words = layer_words_read(data, description);
	if (!words)
		return -1;
	for (index = 0; index < width * width; index++)
		any |= words[index];
	if (!any)
	{
		free(words);
		xgpu_texture_replacements_changed();
		return 0;
	}
	pixels = layer_pixels(SKY_LAYER_PLANET, sky_planet_size(width));
	if (!pixels || !sky_planet_bake((const uint32_t *)words, width, 0.0f, bump, pixels))
	{
		free(words);
		platform_log("sky layers: no memory for the planet: the original sprite is drawn");
		return -1;
	}
	free(words);
	platform_log("sky layers: the planet baked as a lit sphere (%lu, bump %.2f) in %lu ms", sky_planet_size(width),
		(double)bump, GetTickCount() - started);
	layers.planet_baked = 1;
	layers.planet_bump = bump;
	return 1;
}

#endif

void sky_layers_forget(void)
{
#ifdef HALO_VULKAN
	int which, changed = 0;

	for (which = 0; which < SKY_LAYER_COUNT; which++)
	{
		if (layers.image[which])
		{
			xgpu_image_delete(layers.image[which]);
			changed = 1;
		}
		layers.image[which] = 0;
		layers.chosen_said[which] = 0;
	}
	layers.registered = 0;
	if (changed)
		xgpu_texture_replacements_changed();
#endif
}

void sky_layers_register(void)
{
#ifdef HALO_VULKAN
	unsigned long started = GetTickCount();
	int which;

	sky_layers_forget();
	if (!strcmp(config_string("display.menu_galaxy"), "off"))
		return;
	/* (baked once; the stars again for another brightness) */
	if ((!layers.pixels[SKY_LAYER_STARS] || layers.stars_gain != stars_brightness()) &&
		!layer_bake(SKY_LAYER_STARS))
	{
		platform_log("sky layers: no memory for the baked layers: the original bitmaps are drawn");
		return;
	}
	if (!layers.pixels[SKY_LAYER_MASK] && !layer_bake(SKY_LAYER_MASK))
	{
		platform_log("sky layers: no memory for the baked layers: the original bitmaps are drawn");
		return;
	}
	platform_log("sky layers: stars %d (brightness %.2f) and mask %d ready in %lu ms", STARS_SIZE,
		(double)layers.stars_gain, MASK_SIZE, GetTickCount() - started);
	/* (the planet baked again, when next drawn, for another bump) */
	if (layers.planet_baked && layers.planet_bump != planet_bump())
		layers.planet_baked = 0;
	for (which = 0; which < SKY_LAYER_COUNT; which++)
		if (layers.pixels[which] && (which != SKY_LAYER_NEBULA || layers.nebula_baked) &&
			(which != SKY_LAYER_PLANET || layers.planet_baked))
			layers.image[which] = xgpu_image_create(layers.pixels[which], layers.size[which], layers.size[which],
				layers.levels[which], XGPU_IMAGE_RGBA, FALSE);
	layers.registered = 1;
	xgpu_texture_replacements_changed();
#endif
}

unsigned int sky_layers_texture(unsigned long data, const struct xgpu_texture_description *description,
	unsigned long *levels)
{
#ifdef HALO_VULKAN
	int which;

	if (!layers.registered)
		return 0;
	for (which = 0; which < SKY_LAYER_COUNT; which++)
	{
		unsigned long source = sky_layer_data(which);

		if (source && (unsigned long)PLATFORM_PHYSICAL_TO_VIRTUAL(data) == source)
		{
			/* (the nebula from the bitmap as loaded, the first time it is drawn) */
			if (which == SKY_LAYER_NEBULA && !layers.image[which])
			{
				if (!layers.nebula_baked && !nebula_bake(data, description))
					return 0;
				layers.image[which] = xgpu_image_create(layers.pixels[which], layers.size[which],
					layers.size[which], layers.levels[which], XGPU_IMAGE_RGBA, FALSE);
			}
			/* (the planet from the sprite as loaded, the first time it is drawn:
			skipped while sky_planets.c / lt/sky_planet.frag renders the 4K
			procedural atmospheric planet directly from the stock bitmap) */
			if (which == SKY_LAYER_PLANET)
			{
				char const *sp_env = getenv("HALO_SKY_PLANETS");

				if (!sp_env || sp_env[0] != '0')
					return 0;
			}
			if (which == SKY_LAYER_PLANET && !layers.image[which])
			{
				int baked = layers.planet_baked;

				if (!baked && !layers.planet_failed)
				{
					baked = planet_bake(data, description);
					layers.planet_failed = baked < 0;
				}
				if (baked <= 0)
					return 0;
				layers.image[which] = xgpu_image_create(layers.pixels[which], layers.size[which],
					layers.size[which], layers.levels[which], XGPU_IMAGE_RGBA, FALSE);
			}
			if (!layers.image[which])
				return 0;
			if (!layers.chosen_said[which])
				platform_log("sky layers: the baked %s is drawn in the bitmap's place",
					which == SKY_LAYER_NEBULA ? "nebula" : which == SKY_LAYER_STARS ? "stars" :
					which == SKY_LAYER_MASK ? "star mask" : "planet");
			layers.chosen_said[which] = 1;
			*levels = layers.levels[which];
			return layers.image[which];
		}
	}
#else
	(void)data;
	(void)description;
	(void)levels;
#endif
	return 0;
}

int sky_layers_stars_bound(void *const *textures, unsigned long count)
{
#ifdef HALO_VULKAN
	unsigned long stage, source;

	if (!layers.registered || !layers.image[SKY_LAYER_STARS] || !(source = sky_layer_data(SKY_LAYER_STARS)))
		return 0;
	for (stage = 0; stage < count; stage++)
		if (textures[stage] &&
			(unsigned long)PLATFORM_PHYSICAL_TO_VIRTUAL(((unsigned long const *)textures[stage])[1]) == source)
			return 1;
#else
	(void)textures;
	(void)count;
#endif
	return 0;
}
