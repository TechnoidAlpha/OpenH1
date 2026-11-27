/*
SKY_PLANET.C

The menu sky's planet as a sphere lit by real lights (sky_planet.h), in place
of the sprite with its lighting painted in.

The sphere is at infinity, so it looks the same from every turn of the
camera, as the sprite does, and is baked once. Its surface's colour (albedo)
comes from the sprite itself, as the game has loaded it: the sprite divided by
the lighting fitted to it (a key light from behind the planet's lower left, a
faint fill light from behind its upper right, an ambient light; Lambert's,
with a little limb darkening), where those lights reach it well. Where they
barely do (the night side's middle), the colour is the well lit surface's
spread inward, with the sprite's own relative detail. That surface becomes a
map of the whole sphere (longitude and latitude, in the planet's own frame):
the side the original never shows is filled with the front's mirror image
through the limb, so it joins the front without a seam. The baked picture is
that sphere, turned by its spin, lit again per pixel by the same lights (their
directions are parameters: moving them or spinning the planet needs no new
art), which at no spin is the original's look. With a bump (0, the original's
look, to 2) its normals are tilted by the surface's relief, read from the
map's own fine brightness (high-passed and relative, so the broad colour is
not read as relief); the glow
around it is an effect of the limb: an atmosphere whose colour leans toward
each light, fading out over 7% of the radius.

The constants are fitted offline to the look of the map's planet sprite.
Nothing of the sprite is stored or shipped.
*/

#include "sky_planet.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* the disc in the sprite: its centre is the picture's, its radius 246 of 512 */
#define PLANET_RADIUS (246.0f / 512.0f)
/* the albedo is read no nearer the limb than this, where the sprite's edge is */
#define PLANET_READ_LIMIT 0.985f
/* the baked picture is twice the sprite's side, for a sharper limb */
#define PLANET_SCALE 2
/* the sphere's map is this many times the sprite's side across (and half that
high): at its equator, a little finer than the sprite at the disc's middle */
#define PLANET_MAP_SCALE 4

/* the lights, in the sprite's view (x right, y up, z toward the viewer):
directions toward each, and their colours */
static float const key_direction[3] = { -0.6350f, -0.6910f, -0.3450f };
static float const fill_direction[3] = { 0.6470f, 0.6410f, -0.4120f };
static float const ambient_colour[3] = { 0.0330f, 0.0246f, 0.0209f };
static float const key_colour[3] = { 1.6415f, 1.3760f, 1.2998f };
static float const fill_colour[3] = { 0.1859f, 0.1496f, 0.1489f };
#define LIMB_DARKENING 0.12f

/* the albedo where the lights barely reach (their direct light's mean) */
#define CONFIDENT_LOW 0.01f
#define CONFIDENT_HIGH 0.06f
#define FILL_SIGMA 40.0f
#define DETAIL_FINE 1.2f
#define DETAIL_COARSE 8.0f
#define DETAIL_GAIN 0.8f

/* the relief: the map's brightness relative to its blur over this many
texels is the height, and a bump of 1 tilts the normal by this much per unit
of the height's slope (per radian) */
#define RELIEF_FINE 0.8f
#define RELIEF_COARSE 6.0f
#define RELIEF_TILT 0.012f
#define RELIEF_MOST 0.6f
/* the height's largest size, and the band about the terminator (the key
light's direct shade, as the albedo's confidence reads it) where the relief
fades out: there the albedo steps from the sprite to its fill */
#define RELIEF_HEIGHT 0.06f
#define RELIEF_BAND_LOW 0.0f
#define RELIEF_BAND_HIGH 0.16f

/* the atmosphere: its colour, toward the key light and toward the fill */
static float const glow_base[3] = { 0.0926f, 0.0882f, 0.1740f };
static float const glow_key[3] = { 0.5995f, 0.4931f, 0.4506f };
static float const glow_fill[3] = { 0.0397f, 0.0753f, 0.1693f };
#define GLOW_KEY_POWER 1.135f
#define GLOW_FILL_POWER 10.08f
/* the key's colour fades by this much to its outer edge */
#define GLOW_KEY_FADE 0.62f
#define GLOW_ALPHA 0.502f
#define GLOW_WIDTH 0.0712f
#define GLOW_ALPHA_POWER 3.07f
/* the surface fades into it over this much of the radius */
#define LIMB_EDGE 0.0041f

struct planet_frame
{
	float key[3], fill[3];
	/* the lights' directions in the view's plane, for the glow */
	float key_plane[2], fill_plane[2];
	/* the planet's turn about its axis */
	float spin_cos, spin_sin;
	/* the relief's tilt per unit of slope (0: none) */
	float bump;
};

static float clampf(float value, float low, float high)
{
	return value < low ? low : value > high ? high : value;
}

static void normalize3(float const in[3], float out[3])
{
	float length = sqrtf(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]);

	out[0] = in[0] / length;
	out[1] = in[1] / length;
	out[2] = in[2] / length;
}

static void normalize2(float const in[3], float out[2])
{
	float length = sqrtf(in[0] * in[0] + in[1] * in[1]);

	out[0] = in[0] / length;
	out[1] = in[1] / length;
}

/* the lights' colour on a normal, at a point of the sphere whose view
direction's z is facing (>= 0: the limb darkening) */
static void planet_shade(struct planet_frame const *frame, float const n[3], float facing, float shade[3])
{
	float limb = powf(facing > 0.001f ? facing : 0.001f, LIMB_DARKENING);
	float key = n[0] * frame->key[0] + n[1] * frame->key[1] + n[2] * frame->key[2];
	float fill = n[0] * frame->fill[0] + n[1] * frame->fill[1] + n[2] * frame->fill[2];
	int c;

	key = key > 0.0f ? key * limb : 0.0f;
	fill = fill > 0.0f ? fill * limb : 0.0f;
	for (c = 0; c < 3; c++)
		shade[c] = ambient_colour[c] + key * key_colour[c] + fill * fill_colour[c];
}

/* a Gaussian blur of a width by height plane, as three box blurs (in place,
tmp of the same size); wrap: its rows wrap around (longitude) */
static void blur_rect(float *plane, long width, long height, float sigma, float *tmp, int wrap)
{
	long radius = (long)floorf(0.5f * (sqrtf(4.0f * sigma * sigma + 1.0f) - 1.0f) + 0.5f), pass, x, y, k;

	if (radius < 1)
		return;
	for (pass = 0; pass < 6; pass++)
	{
		/* (even passes along the rows, odd along the columns) */
		int rows = !(pass & 1), wraps = rows && wrap;
		float *from = (pass & 1) ? tmp : plane, *to = (pass & 1) ? plane : tmp;
		float scale = 1.0f / (float)(2 * radius + 1);
		long lines = rows ? height : width, length = rows ? width : height, step = rows ? 1 : width;

		for (y = 0; y < lines; y++)
		{
			float sum = 0.0f;
			float *in = rows ? from + y * width : from + y, *out = rows ? to + y * width : to + y;

#define BLUR_AT(i) in[(wraps ? (((i) % length) + length) % length : (i) < 0 ? 0 : (i) >= length ? length - 1 : (i)) * step]
			for (k = -radius; k <= radius; k++)
				sum += BLUR_AT(k);
			for (x = 0; x < length; x++)
			{
				out[x * step] = sum * scale;
				sum += BLUR_AT(x + radius + 1) - BLUR_AT(x - radius);
			}
#undef BLUR_AT
		}
	}
}

static void blur_plane(float *plane, long size, float sigma, float *tmp)
{
	blur_rect(plane, size, size, sigma, tmp, 0);
}

/* a plane's value at a point of the sphere's front (x, y), bilinear */
static float sample_plane(float const *plane, long size, float x, float y)
{
	float half = 0.5f * (float)size, radius = PLANET_RADIUS * (float)size;
	float r = sqrtf(x * x + y * y), f = r > PLANET_READ_LIMIT ? PLANET_READ_LIMIT / r : 1.0f;
	float px = x * f * radius + half - 0.5f, py = half - y * f * radius - 0.5f, fx, fy;
	long x0, y0, x1, y1;

	px = clampf(px, 0.0f, (float)(size - 1));
	py = clampf(py, 0.0f, (float)(size - 1));
	x0 = (long)px;
	y0 = (long)py;
	x1 = x0 + 1 < size ? x0 + 1 : x0;
	y1 = y0 + 1 < size ? y0 + 1 : y0;
	fx = px - (float)x0;
	fy = py - (float)y0;
	return (plane[y0 * size + x0] * (1.0f - fx) + plane[y0 * size + x1] * fx) * (1.0f - fy) +
		(plane[y1 * size + x0] * (1.0f - fx) + plane[y1 * size + x1] * fx) * fy;
}

/* the albedo's three planes from the sprite, at its size */
static int planet_albedo(struct planet_frame const *frame, const uint32_t *argb, long size, float *albedo)
{
	long count = size * size, i, x, y;
	float half = 0.5f * (float)size, radius = PLANET_RADIUS * (float)size;
	/* raw albedo (3), confidence, the confident colour (3) and its weight, the
	fine and coarse brightness, a blur's scratch */
	float *work = malloc((size_t)count * 11 * sizeof(float));
	float *raw, *confident, *colour, *weight, *fine, *coarse, *tmp;
	int c;

	if (!work)
		return 0;
	raw = work;
	confident = work + count * 3;
	colour = work + count * 4;
	weight = work + count * 7;
	fine = work + count * 8;
	coarse = work + count * 9;
	tmp = work + count * 10;
	for (y = 0; y < size; y++)
		for (x = 0; x < size; x++)
		{
			float px = ((float)x + 0.5f - half) / radius, py = (half - ((float)y + 0.5f)) / radius;
			float r2 = px * px + py * py, n[3], shade[3], rgb[3], direct, t;
			uint32_t word = argb[y * size + x];

			i = y * size + x;
			rgb[0] = (float)((word >> 16) & 0xff) / 255.0f;
			rgb[1] = (float)((word >> 8) & 0xff) / 255.0f;
			rgb[2] = (float)(word & 0xff) / 255.0f;
			n[0] = px;
			n[1] = py;
			n[2] = sqrtf(r2 < 1.0f ? 1.0f - r2 : 0.0f);
			planet_shade(frame, n, n[2], shade);
			direct = 0.0f;
			for (c = 0; c < 3; c++)
			{
				raw[c * count + i] = rgb[c] / (shade[c] > 1e-4f ? shade[c] : 1e-4f);
				direct += (shade[c] - ambient_colour[c]) / 3.0f;
			}
			t = clampf((direct - CONFIDENT_LOW) / (CONFIDENT_HIGH - CONFIDENT_LOW), 0.0f, 1.0f);
			confident[i] = r2 < 1.0f ? t * t * (3.0f - 2.0f * t) : 0.0f;
			weight[i] = confident[i] * confident[i] + 1e-6f;
			for (c = 0; c < 3; c++)
				colour[c * count + i] = raw[c * count + i] * weight[i];
			fine[i] = coarse[i] = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
		}
	/* (the confident colour spread: a normalized convolution) */
	for (c = 0; c < 3; c++)
		blur_plane(colour + c * count, size, FILL_SIGMA, tmp);
	blur_plane(weight, size, FILL_SIGMA, tmp);
	blur_plane(fine, size, DETAIL_FINE, tmp);
	blur_plane(coarse, size, DETAIL_COARSE, tmp);
	for (i = 0; i < count; i++)
	{
		float detail = powf(clampf(fine[i] / (coarse[i] > 1e-4f ? coarse[i] : 1e-4f), 0.4f, 2.5f), DETAIL_GAIN);
		float w = weight[i] > 1e-6f ? weight[i] : 1e-6f;

		for (c = 0; c < 3; c++)
		{
			float fill = colour[c * count + i] / w * detail;

			albedo[c * count + i] = clampf(confident[i] * raw[c * count + i] + (1.0f - confident[i]) * fill,
				0.0f, 1.5f);
		}
	}
	free(work);
	return 1;
}

/* the atmosphere at a point of the picture outside the surface: colour and alpha */
static float planet_glow(struct planet_frame const *frame, float x, float y, float r, float rgb[3])
{
	float dx = x / (r > 1e-6f ? r : 1e-6f), dy = y / (r > 1e-6f ? r : 1e-6f);
	float t = clampf((r - 1.0f) / GLOW_WIDTH, 0.0f, 1.0f);
	float key = dx * frame->key_plane[0] + dy * frame->key_plane[1];
	float fill = dx * frame->fill_plane[0] + dy * frame->fill_plane[1];
	int c;

	key = key > 0.0f ? powf(key, GLOW_KEY_POWER) * (1.0f - GLOW_KEY_FADE * t) : 0.0f;
	fill = fill > 0.0f ? powf(fill, GLOW_FILL_POWER) : 0.0f;
	for (c = 0; c < 3; c++)
		rgb[c] = glow_base[c] + key * glow_key[c] + fill * glow_fill[c];
	return GLOW_ALPHA * powf(1.0f - t, GLOW_ALPHA_POWER);
}

/* the albedo of the whole sphere as a longitude and latitude map (width 2 *
height, its three planes), from the front's planes: the back is the front's
mirror image through the limb */
static void planet_map(float const *front, long size, float *map, long width, long height)
{
	long count = size * size, x, y;
	int c;

	for (y = 0; y < height; y++)
	{
		float latitude = 1.5707963f - ((float)y + 0.5f) / (float)height * 3.14159265f;

		for (x = 0; x < width; x++)
		{
			float longitude = ((float)x + 0.5f) / (float)width * 6.28318531f - 3.14159265f;

			/* (longitude 0 faces the viewer; x right, y up) */
			for (c = 0; c < 3; c++)
				map[(c * height + y) * width + x] = sample_plane(front + c * count, size,
					cosf(latitude) * sinf(longitude), sinf(latitude));
		}
	}
}

/* the map's value at a direction in the planet's frame (its first planes of
them), bilinear, wrapping in longitude */
static void sample_map(float const *map, long width, long height, int planes, float const n[3], float *rgb)
{
	float longitude = atan2f(n[0], n[2]), latitude = asinf(clampf(n[1], -1.0f, 1.0f));
	float px = (longitude + 3.14159265f) / 6.28318531f * (float)width - 0.5f;
	float py = (1.5707963f - latitude) / 3.14159265f * (float)height - 0.5f, fx, fy;
	long x0, x1, y0, y1;
	int c;

	py = clampf(py, 0.0f, (float)(height - 1));
	fx = px - floorf(px);
	x0 = ((long)floorf(px) % width + width) % width;
	x1 = (x0 + 1) % width;
	y0 = (long)py;
	y1 = y0 + 1 < height ? y0 + 1 : y0;
	fy = py - (float)y0;
	for (c = 0; c < planes; c++)
	{
		float const *plane = map + c * height * width;

		rgb[c] = (plane[y0 * width + x0] * (1.0f - fx) + plane[y0 * width + x1] * fx) * (1.0f - fy) +
			(plane[y1 * width + x0] * (1.0f - fx) + plane[y1 * width + x1] * fx) * fy;
	}
}

/* the relief's slope from the albedo map (width by height, three planes):
two planes, east and north, per radian; 0 if out of memory */
static float *planet_relief(struct planet_frame const *frame, float const *map, long width, long height)
{
	long count = width * height, x, y;
	float *slope = malloc((size_t)count * 2 * sizeof(float)), *work = malloc((size_t)count * 3 * sizeof(float));
	float *fine, *coarse, *tmp, step_x = 6.28318531f / (float)width, step_y = 3.14159265f / (float)height;

	if (!slope || !work)
	{
		free(slope);
		free(work);
		return NULL;
	}
	fine = work;
	coarse = work + count;
	tmp = work + count * 2;
	for (x = 0; x < count; x++)
		fine[x] = coarse[x] = 0.2126f * map[x] + 0.7152f * map[count + x] + 0.0722f * map[count * 2 + x];
	blur_rect(fine, width, height, RELIEF_FINE, tmp, 1);
	blur_rect(coarse, width, height, RELIEF_COARSE, tmp, 1);
	/* (the height: the fine brightness relative to the coarse, faded out about
	the terminator, read on the front the map's texel comes from) */
	for (y = 0; y < height; y++)
	{
		float latitude = 1.5707963f - ((float)y + 0.5f) / (float)height * 3.14159265f;

		for (x = 0; x < width; x++)
		{
			float longitude = ((float)x + 0.5f) / (float)width * 6.28318531f - 3.14159265f;
			float n[3], shade[3], direct = 0.0f, t;
			long i = y * width + x;
			int c;

			n[0] = cosf(latitude) * sinf(longitude);
			n[1] = sinf(latitude);
			n[2] = fabsf(cosf(latitude) * cosf(longitude));
			planet_shade(frame, n, n[2], shade);
			for (c = 0; c < 3; c++)
				direct += (shade[c] - ambient_colour[c]) / 3.0f;
			t = clampf((direct - RELIEF_BAND_LOW) / (RELIEF_BAND_HIGH - RELIEF_BAND_LOW), 0.0f, 1.0f);
			fine[i] = t * t * (3.0f - 2.0f * t) *
				clampf(fine[i] / (coarse[i] > 0.02f ? coarse[i] : 0.02f) - 1.0f, -RELIEF_HEIGHT, RELIEF_HEIGHT);
		}
	}
	for (y = 0; y < height; y++)
	{
		float latitude = 1.5707963f - ((float)y + 0.5f) / (float)height * 3.14159265f;
		float across = cosf(latitude) > 0.05f ? cosf(latitude) : 0.05f;
		long up = y > 0 ? y - 1 : y, down = y + 1 < height ? y + 1 : y;

		for (x = 0; x < width; x++)
		{
			long east = (x + 1) % width, west = (x + width - 1) % width;

			slope[y * width + x] = (fine[y * width + east] - fine[y * width + west]) / (2.0f * step_x * across);
			slope[count + y * width + x] = (fine[up * width + x] - fine[down * width + x]) /
				((float)(down - up) * step_y);
		}
	}
	free(work);
	return slope;
}

/* one sample of the picture at sphere coordinates x, y: premultiplied RGB and alpha */
static void planet_sample(struct planet_frame const *frame, float const *map, float const *slope, long width,
	long height, float x, float y, float out[4])
{
	float r = sqrtf(x * x + y * y), glow[3], alpha = planet_glow(frame, x, y, r, glow), surface;
	int c;

	surface = clampf((1.0f - r) / LIMB_EDGE, 0.0f, 1.0f);
	surface = surface * surface * (3.0f - 2.0f * surface);
	alpha = surface + (1.0f - surface) * alpha;
	for (c = 0; c < 3; c++)
		out[c] = glow[c];
	if (surface > 0.0f)
	{
		float n[3], body[3], shade[3], albedo[3];

		n[0] = x;
		n[1] = y;
		n[2] = sqrtf(1.0f - (r < 1.0f ? r * r : 1.0f));
		/* (the view's normal in the planet's frame: turned back by its spin about its axis, y) */
		body[0] = n[0] * frame->spin_cos - n[2] * frame->spin_sin;
		body[1] = n[1];
		body[2] = n[0] * frame->spin_sin + n[2] * frame->spin_cos;
		sample_map(map, width, height, 3, body, albedo);
		if (slope)
		{
			/* (the normal tilted down the relief's slope, along the surface's east and north) */
			float grade[2], longitude = atan2f(body[0], body[2]), latitude = asinf(clampf(body[1], -1.0f, 1.0f));
			float east[3], north[3], tilted[3], length;

			sample_map(slope, width, height, 2, body, grade);
			grade[0] = clampf(grade[0] * frame->bump, -RELIEF_MOST, RELIEF_MOST);
			grade[1] = clampf(grade[1] * frame->bump, -RELIEF_MOST, RELIEF_MOST);
			east[0] = cosf(longitude);
			east[1] = 0.0f;
			east[2] = -sinf(longitude);
			north[0] = -sinf(latitude) * sinf(longitude);
			north[1] = cosf(latitude);
			north[2] = -sinf(latitude) * cosf(longitude);
			for (c = 0; c < 3; c++)
				tilted[c] = body[c] - grade[0] * east[c] - grade[1] * north[c];
			length = sqrtf(tilted[0] * tilted[0] + tilted[1] * tilted[1] + tilted[2] * tilted[2]);
			/* (back to the view's frame) */
			n[0] = (tilted[0] * frame->spin_cos + tilted[2] * frame->spin_sin) / length;
			n[1] = tilted[1] / length;
			n[2] = (tilted[2] * frame->spin_cos - tilted[0] * frame->spin_sin) / length;
		}
		planet_shade(frame, n, sqrtf(1.0f - (r < 1.0f ? r * r : 1.0f)), shade);
		for (c = 0; c < 3; c++)
		{
			float lit = albedo[c] * shade[c];

			out[c] = surface * lit + (1.0f - surface) * glow[c];
		}
	}
	out[3] = alpha;
}

static unsigned char planet_byte(float value, uint32_t noise)
{
	/* (dithered: the glow's gradients stay smooth) */
	value = value * 255.0f + (float)(noise & 0xffff) / 65536.0f;
	return value <= 0.0f ? 0 : value >= 255.0f ? 255 : (unsigned char)value;
}

unsigned long sky_planet_size(unsigned long source_size)
{
	return source_size * PLANET_SCALE;
}

int sky_planet_bake(const uint32_t *argb, unsigned long source_size, float spin, float bump, unsigned char *rgba)
{
	long size = (long)source_size, out_size = (long)sky_planet_size(source_size), x, y;
	long map_width = size * PLANET_MAP_SCALE, map_height = map_width / 2;
	float *albedo = malloc((size_t)(size * size) * 3 * sizeof(float));
	float *map = malloc((size_t)(map_width * map_height) * 3 * sizeof(float)), *slope = NULL;
	float half = 0.5f * (float)out_size, radius = PLANET_RADIUS * (float)out_size, pixel = 1.0f / radius;
	struct planet_frame frame;

	if (!albedo || !map)
	{
		free(albedo);
		free(map);
		return 0;
	}
	normalize3(key_direction, frame.key);
	normalize3(fill_direction, frame.fill);
	normalize2(key_direction, frame.key_plane);
	normalize2(fill_direction, frame.fill_plane);
	frame.spin_cos = cosf(spin);
	frame.spin_sin = sinf(spin);
	frame.bump = RELIEF_TILT * (bump > 0.0f ? (bump < 2.0f ? bump : 2.0f) : 0.0f);
	if (!planet_albedo(&frame, argb, size, albedo))
	{
		free(albedo);
		free(map);
		return 0;
	}
	planet_map(albedo, size, map, map_width, map_height);
	free(albedo);
	if (frame.bump > 0.0f && !(slope = planet_relief(&frame, map, map_width, map_height)))
	{
		free(map);
		return 0;
	}
	for (y = 0; y < out_size; y++)
		for (x = 0; x < out_size; x++)
		{
			float px = ((float)x + 0.5f - half) / radius, py = (half - ((float)y + 0.5f)) / radius;
			float r = sqrtf(px * px + py * py), sum[4] = { 0.0f, 0.0f, 0.0f, 0.0f }, sample[4];
			/* (4x4 samples across the limb, one elsewhere) */
			int grid = fabsf(r - 1.0f) < 3.0f * pixel ? 4 : 1, i, j, c;
			unsigned char *out = rgba + (y * out_size + x) * 4;
			uint32_t noise = (uint32_t)(x * 73856093u) ^ (uint32_t)(y * 19349663u);

			for (j = 0; j < grid; j++)
				for (i = 0; i < grid; i++)
				{
					float sx = px + ((float)i + 0.5f - 0.5f * (float)grid) / (float)grid * pixel;
					float sy = py - ((float)j + 0.5f - 0.5f * (float)grid) / (float)grid * pixel;

					planet_sample(&frame, map, slope, map_width, map_height, sx, sy, sample);
					/* (the colour averaged as it is blended: weighted by alpha) */
					for (c = 0; c < 3; c++)
						sum[c] += sample[c] * sample[3];
					sum[3] += sample[3];
				}
			for (c = 0; c < 3; c++)
			{
				noise = noise * 1664525u + 1013904223u;
				out[c] = planet_byte(sum[3] > 0.0f ? sum[c] / sum[3] : sample[c], noise >> 8);
			}
			noise = noise * 1664525u + 1013904223u;
			out[3] = planet_byte(sum[3] / (float)(grid * grid), noise >> 8);
		}
	free(map);
	free(slope);
	return 1;
}
