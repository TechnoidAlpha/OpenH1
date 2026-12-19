/* glassed_map.c: Glassed's map screen, its island: the picture and the lines made on this machine as a match starts

The island's picture (GLASSED_MAP_TEXELS across) is made once as a match
starts, a little each frame, from the player's own map, never shipped:

- the ground's heights, a collision test straight down every world unit of
  the land box and a margin of sea about it (the level's structure alone,
  its invisible surfaces passed: the sky's box is one);
- the island from above, one view drawn into an image of its own before the
  player's (halo_view_begin, the way of the Spartan link's feeds:
  spartan_link.c), without the fog and the glassing's haze, nor anything
  that moves (nothing of where anyone is), drawn again until it has every
  texture, sampled down on the host's thread (d3d8_back_buffer_thumbnail, a
  checkpoint's way); where there is none (the VR mode's frames, or none had
  in GLASSED_MAP_PICTURE_LIMIT) the lines are made without it;
- the two made one texture: the picture turned to the map room's cyan and
  dimmed, a fill brighter with height with a light static, contour lines
  every GLASSED_MAP_MINOR units at half strength and every
  GLASSED_MAP_MAJOR at full, the coast lit white with a soft glow.

Over it goes a second, smaller texture, the glassed ground's red, made
again once a second while the map is held (glassed_map_wash); that and the
lines' own (glassed_map_line_cut) wait for nothing of the island's. The
screen itself is glassed_map_screen.c's. Nothing is allocated until a frame
is drawn: a dedicated server makes none of it.

Presentation only: nothing is sent, the game state is read and never
changed (the collision tests make nothing and take no seed), and the static
is this file's own sum, not the game's random numbers. Off in every other
game. */
#include "cseries.h"
#include "cseries_windows.h"
#include "bitmaps/bitmap_group.h"
#include "bitmaps/bitmaps.h"
#include "math/real_math.h"
#include "objects/objects.h"
#include "physics/collisions.h"
#include "physics/collision_usage.h"
#include "rasterizer/rasterizer.h"
#include "render/render.h"
#include "render/render_cameras.h"
#include "scenario/scenario.h"
#include "structures/structure_bsp_definitions.h"
#include "far_clip.h"
#include "glassed_map.h"
#include "royale.h"
#include "royale_loot.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

void platform_log(char const *format, ...);
unsigned long long platform_shared_clock_microseconds(void);
char const *config_string(char const *name);

/* port/linux/src/d3d8_device.c: the extra views, the frame's pixels read
back (the extra view's, while one is drawn), a picture saved */
void halo_view_begin(int view, unsigned long width, unsigned long height);
void halo_view_end(void);
void halo_view_release(int view);
long halo_screen_width(void);
unsigned char *d3d8_back_buffer_read(unsigned long *width, unsigned long *height);
int d3d8_back_buffer_thumbnail(unsigned char *rgb, unsigned long width, unsigned long height, unsigned long samples,
	volatile unsigned int *done);
void xgpu_write_bmp(const char *name, const unsigned char *pixels, unsigned long width, unsigned long height,
	int bottom_up);

/* (what a view's drawing sets of the lights and the fog screen, put back
after it: as the Spartan link's) */
void lights_port_keep(boolean keep);
void fog_screen_port_keep(boolean keep);

/* ---------- constants */

/* the extra view the picture is drawn into (the Spartan link's are 1 to 16) */
#define GLASSED_MAP_VIEW 17
/* the sea shown about the land box (world units) */
#define GLASSED_MAP_MARGIN 5.0f
/* the island's longer side, in texels, in a texture GLASSED_MAP_TEXTURE
square */
#define GLASSED_MAP_TEXELS 1000
#define GLASSED_MAP_TEXTURE 1024
/* a soft line's cut, a texture so large each way, which the screen draws
its lines with */
#define GLASSED_MAP_LINE_TEXTURE 8
/* the ground's samples (world units apart, or more for a larger box), and
the most of them each way */
#define GLASSED_MAP_GROUND_STEP 1.0f
#define GLASSED_MAP_GROUND_MOST 256
/* the rows of them taken a frame */
#define GLASSED_MAP_GROUND_ROWS 8
/* (the sea's level: b30's; and the lowest a sample is taken as: the sea
bed, and the shafts that go down under the island) */
#define GLASSED_MAP_SEA 0.0f
#define GLASSED_MAP_SEA_BED -2.0f
/* the picture: its longer side as it is sampled down, the samples each way
a pixel; and the camera's height under the level's top (b30's sky's box is
open inside to z 200) */
#define GLASSED_MAP_PICTURE 768
#define GLASSED_MAP_PICTURE_SAMPLES 2
#define GLASSED_MAP_CAMERA_UNDER_TOP 10.0f
#define GLASSED_MAP_SKY 300.0f
/* the view drawn at least this many times, so long apart (milliseconds),
the last one kept: the textures it needs come from the disk as it is first
drawn, and one drawn without some of them is not kept until it has been
waited for so long; none had after the limit, the lines are made without
it. (A frame counts for GLASSED_MAP_FRAME_MOST at the most: none drawn for a
while is not waiting) */
#define GLASSED_MAP_PICTURE_DRAWS 2
#define GLASSED_MAP_PICTURE_EVERY 400
#define GLASSED_MAP_PICTURE_SETTLE 6000
#define GLASSED_MAP_PICTURE_LIMIT 20000
#define GLASSED_MAP_FRAME_MOST 250
/* the texture's rows made a frame, in each of its two passes */
#define GLASSED_MAP_SHADE_ROWS 24

/* the contour lines (world units): a minor one every 6, at half strength,
a major one every 15, the first of each GLASSED_MAP_CONTOUR_OFFSET up */
#define GLASSED_MAP_MINOR 6.0f
#define GLASSED_MAP_MINOR_STRENGTH 0.5f
#define GLASSED_MAP_MAJOR 15.0f
#define GLASSED_MAP_CONTOUR_OFFSET 1.5f
#define GLASSED_MAP_LINE_STRENGTH 0.8f
/* the look's own scale: its widths are in texels at so many a world unit */
#define GLASSED_MAP_LOOK_TEXELS 4.6f
#define GLASSED_MAP_MINOR_WIDTH 1.3f
#define GLASSED_MAP_MAJOR_WIDTH 1.9f
#define GLASSED_MAP_COAST_WIDTH 1.6f
/* the picture under the lines: how much of it shows */
#define GLASSED_MAP_PICTURE_ALPHA 0.4f

/* the map room's cyan, its bright one, and the coast's white */
#define GLASSED_MAP_HOLO 0x0078BFCFUL
#define GLASSED_MAP_HOLO_BRIGHT 0x00A3DBE9UL
#define GLASSED_MAP_WHITE 0x00E6F6FFUL

/* the glassed ground's red and its strength; made again so often
(milliseconds) while the map is held */
#define GLASSED_MAP_WASH_RED 0x00FF552BUL
#define GLASSED_MAP_WASH_ALPHA 60.0f
#define GLASSED_MAP_WASH_EVERY 1000
#define GLASSED_MAP_WASH_TEXTURE 512
/* (so many of its rows a frame) */
#define GLASSED_MAP_WASH_ROWS 36

/* (bitmaps.c's: 32-bit colour with alpha) */
#define GLASSED_MAP_BITMAP_A8R8G8B8 11

/* ---------- globals */

enum glassed_map_stage
{
	_glassed_map_off,
	_glassed_map_waiting, /* for a first frame to be drawn */
	_glassed_map_none, /* no room for the island's: the rest without it */
	_glassed_map_ground,
	_glassed_map_picture,
	_glassed_map_shade,
	_glassed_map_ready,
};

/* the shade's parts, in order: each row's fill and lines, the glow blurred
(one box a frame), each row's colours, the texture given to the GPU */
enum glassed_map_shade_part
{
	_glassed_map_shade_lines,
	_glassed_map_shade_glow,
	_glassed_map_shade_colors,
	_glassed_map_shade_upload,
};

static struct
{
	short stage;
	struct glassed_map_box box;
	/* the ground's samples: how many, how far apart, the next row */
	short ground_x, ground_y;
	real ground_step;
	short ground_row;
	/* the picture: its size, the camera and the tangents of half its
	angles; how long it has been waited for, the frame before's time and
	the last draw's (milliseconds), the times it was drawn, and the
	textures the last one was drawn without */
	short picture_x, picture_y;
	real_point3d camera;
	real half_x, half_y;
	unsigned long picture_waited;
	unsigned long picture_frame_at;
	unsigned long picture_drawn_at;
	short picture_draws;
	short picture_missing;
	boolean picture_pending;
	boolean picture_read; /* (the host makes none: read back whole) */
	boolean picture_made;
	boolean drawing;
	/* the frame it was last given a share of (render.frame_index) */
	long frame_index;
	/* (debug.network_test, off: the log has what each part took of the
	game's thread, microseconds) */
	boolean log;
	unsigned long ground_time, view_time, shade_time, shade_most;
	unsigned long long drawing_began;
	/* the shade: its part and that part's next row (or box) */
	short shade_part;
	short shade_row;
	real height_top; /* (the height the fill is brightest at) */
	short grey_low, grey_high; /* the picture's darkest and lightest on the land */
	boolean land_made; /* glassed_map_land is the island's */
	/* the textures: the lines' cut, the island's, and the glassed ground's:
	begun at wash_at (milliseconds), its next row (none being made, 0), the
	fire it is made for (its texels) and how well the land was known; made
	once, wash_made */
	struct bitmap_data *line;
	struct bitmap_data *island;
	struct bitmap_data *wash;
	boolean wash_made;
	short wash_known;
	unsigned long wash_at;
	short wash_row;
	boolean wash_everything;
	real wash_x, wash_y, wash_reach;
} glassed_map;

/* (kept from match to match, made at a Glassed game's first: the picture's
the host's until it is done, so never given back) */
static real *glassed_map_heights;
static unsigned char *glassed_map_picture;
static volatile unsigned int glassed_map_picture_done;
/* (the host is still to write one, and it is no longer wanted: a match
left or begun again while it was made, as checkpoint_history.c's) */
static boolean glassed_map_picture_busy;
static boolean glassed_map_picture_stale;
/* (half the texture each way) the lit lines, blurred to the glow; the land */
static unsigned char *glassed_map_glow;
static unsigned char *glassed_map_land;
#define GLASSED_MAP_HALF (GLASSED_MAP_TEXTURE / 2)

/* the C library's, not the game's (cseries.h's): at the file's end */
static void *glassed_map_platform_malloc(unsigned long size);
static void glassed_map_platform_free(void *pointer);

/* ---------- the rules (pure) */

boolean glassed_map_box_make(
	real const *land_minimum,
	real const *land_maximum,
	real margin,
	short most_texels,
	struct glassed_map_box *box)
{
	real width = land_maximum[0] - land_minimum[0];
	real height = land_maximum[1] - land_minimum[1];

	if (width <= 0.0f || height <= 0.0f)
		return FALSE;
	box->x0 = land_minimum[0] - margin;
	box->y1 = land_maximum[1] + margin;
	box->width = width + 2.0f * margin;
	box->height = height + 2.0f * margin;
	box->texels_per_unit = (real)most_texels / MAX(box->width, box->height);
	box->texels_x = (short)(box->width * box->texels_per_unit + 0.5f);
	box->texels_y = (short)(box->height * box->texels_per_unit + 0.5f);
	return TRUE;
}

void glassed_map_place(
	real const *land_minimum,
	real const *land_maximum,
	struct glassed_map_box const *box,
	real u,
	real v,
	real *across,
	real *down)
{
	*across = (land_minimum[0] + u * (land_maximum[0] - land_minimum[0]) - box->x0) / box->width;
	*down = (box->y1 - (land_maximum[1] - v * (land_maximum[1] - land_minimum[1]))) / box->height;
}

void glassed_map_picture_place(
	real camera_x,
	real camera_y,
	real camera_z,
	real half_x,
	real half_y,
	real x,
	real y,
	real z,
	real *across,
	real *down)
{
	real depth = MAX(camera_z - z, 1.0f);

	*across = 0.5f + 0.5f * (x - camera_x) / (depth * half_x);
	*down = 0.5f - 0.5f * (y - camera_y) / (depth * half_y);
}

real glassed_map_contour(
	real height,
	real slope,
	real step,
	real offset,
	real width)
{
	real along = (height - offset) / step;
	real cover;

	along -= floorf(along);
	/* (the texels to the nearest line, the ground rising slope a texel) */
	cover = MIN(along, 1.0f - along) * step / MAX(slope, 1.0e-6f);
	cover = (0.5f * width + 0.6f - cover) / 1.2f;
	return PIN(cover, 0.0f, 1.0f);
}

/* ---------- the ground */

/* the ground's height from above: the level's alone, its invisible surfaces
passed (the sky's box, the blocked edges); the sea bed's where there is none */
static real glassed_map_ground(
	real x,
	real y)
{
	struct structure_bsp const *structure = global_structure_bsp_get();
	struct collision_result collision;
	real_point3d top;
	real_vector3d down;

	top.x = x;
	top.y = y;
	top.z = structure->world_bounds.z1 + 1.0f;
	down.i = 0.0f;
	down.j = 0.0f;
	down.k = structure->world_bounds.z0 - 1.0f - top.z;
	if (!collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit) |
		FLAG(_collision_test_ignore_invisible_surfaces_bit), &top, &down, NONE, &collision))
	{
		return GLASSED_MAP_SEA_BED;
	}
	return MAX(collision.point.z, GLASSED_MAP_SEA_BED);
}

/* the next rows of samples (rows from the north) */
static void glassed_map_ground_rows(
	void)
{
	unsigned long long began = glassed_map.log ? platform_shared_clock_microseconds() : 0;
	short row, column;

	for (row = 0; row < GLASSED_MAP_GROUND_ROWS && glassed_map.ground_row < glassed_map.ground_y; row++)
	{
		real *heights = &glassed_map_heights[glassed_map.ground_row * glassed_map.ground_x];
		real y = glassed_map.box.y1 - ((real)glassed_map.ground_row + 0.5f) * glassed_map.ground_step;

		for (column = 0; column < glassed_map.ground_x; column++)
			heights[column] = glassed_map_ground(glassed_map.box.x0 + ((real)column + 0.5f) * glassed_map.ground_step, y);
		glassed_map.ground_row++;
	}
	if (glassed_map.log)
		glassed_map.ground_time += (unsigned long)(platform_shared_clock_microseconds() - began);
}

/* ---------- the shade: the picture and the lines made one texture */

/* a cubic B-spline's weights for the four samples about a place t (0 to 1)
of the way from the second to the third, and their slopes */
static void glassed_map_spline(
	real t,
	real weights[4],
	real slopes[4])
{
	real s = 1.0f - t;

	weights[0] = s * s * s / 6.0f;
	weights[1] = (3.0f * t * t * t - 6.0f * t * t + 4.0f) / 6.0f;
	weights[2] = (-3.0f * t * t * t + 3.0f * t * t + 3.0f * t + 1.0f) / 6.0f;
	weights[3] = t * t * t / 6.0f;
	slopes[0] = -0.5f * s * s;
	slopes[1] = 1.5f * t * t - 2.0f * t;
	slopes[2] = -1.5f * t * t + t + 0.5f;
	slopes[3] = 0.5f * t * t;
}

static short glassed_map_grey(
	unsigned char const *rgb)
{
	return (short)((rgb[0] * 77 + rgb[1] * 150 + rgb[2] * 29) >> 8);
}

/* the picture's texel over a world place, its grey (0 to 255) */
static real glassed_map_picture_grey(
	real x,
	real y,
	real z)
{
	real across, down;
	short column, row;
	unsigned char const *texel;
	long stride = (long)glassed_map.picture_x * 3;

	glassed_map_picture_place(glassed_map.camera.x, glassed_map.camera.y, glassed_map.camera.z, glassed_map.half_x,
		glassed_map.half_y, x, y, z, &across, &down);
	across = across * (real)glassed_map.picture_x - 0.5f;
	down = down * (real)glassed_map.picture_y - 0.5f;
	across = PIN(across, 0.0f, (real)glassed_map.picture_x - 1.01f);
	down = PIN(down, 0.0f, (real)glassed_map.picture_y - 1.01f);
	column = (short)across;
	row = (short)down;
	across -= (real)column;
	down -= (real)row;
	texel = &glassed_map_picture[row * stride + column * 3];
	return (1.0f - down) * ((1.0f - across) * glassed_map_grey(texel) + across * glassed_map_grey(texel + 3)) +
		down * ((1.0f - across) * glassed_map_grey(texel + stride) + across * glassed_map_grey(texel + stride + 3));
}

/* the value under which so much (0 to 1) of a histogram's 256 steps lies */
static short glassed_map_histogram_at(
	unsigned long const histogram[256],
	unsigned long total,
	real part)
{
	unsigned long sum = 0;
	short index;

	for (index = 0; index < 255; index++)
	{
		sum += histogram[index];
		if ((real)sum >= part * (real)total)
			break;
	}
	return index;
}

/* what the whole island's fill and picture are stretched between, from the
ground's samples */
static void glassed_map_shade_begin(
	void)
{
	unsigned long heights[256];
	unsigned long greys[256];
	unsigned long total = 0;
	real top = 1.0f;
	long index, count = (long)glassed_map.ground_x * glassed_map.ground_y;

	memset(heights, 0, sizeof(heights));
	memset(greys, 0, sizeof(greys));
	for (index = 0; index < count; index++)
		top = MAX(top, glassed_map_heights[index]);
	for (index = 0; index < count; index++)
	{
		real height = glassed_map_heights[index];

		if (height <= GLASSED_MAP_SEA)
			continue;
		total++;
		heights[(short)(height * 255.0f / top)]++;
		if (glassed_map.picture_made)
		{
			greys[(short)glassed_map_picture_grey(
				glassed_map.box.x0 + ((real)(index % glassed_map.ground_x) + 0.5f) * glassed_map.ground_step,
				glassed_map.box.y1 - ((real)(index / glassed_map.ground_x) + 0.5f) * glassed_map.ground_step, height)]++;
		}
	}
	glassed_map.height_top = MAX(glassed_map_histogram_at(heights, total, 0.99f) * top / 255.0f, 1.0f);
	glassed_map.grey_low = glassed_map_histogram_at(greys, total, 0.01f);
	glassed_map.grey_high = (short)MAX(glassed_map_histogram_at(greys, total, 0.995f), glassed_map.grey_low + 1);
	glassed_map.shade_part = _glassed_map_shade_lines;
	glassed_map.shade_row = 0;
	memset(glassed_map_glow, 0, GLASSED_MAP_HALF * GLASSED_MAP_HALF);
	memset(glassed_map_land, 0, GLASSED_MAP_HALF * GLASSED_MAP_HALF);
}

/* a texel's static, -0.5 to 0.5, the same for each two by two */
static real glassed_map_static(
	short x,
	short y)
{
	unsigned long sum = (unsigned long)(x / 2) * 374761393UL + (unsigned long)(y / 2) * 668265263UL;

	sum = (sum ^ (sum >> 13)) * 1274126177UL;
	return (real)((sum ^ (sum >> 16)) & 0xFF) / 255.0f - 0.5f;
}

/* a row's fill and lines, kept in the texture's own texels until its
colours are made: the cyan (the picture, dimmed, and the fill over it, and
the minor lines), its alpha, the major lines and the coast, a byte each */
static void glassed_map_shade_lines_row(
	short y)
{
	unsigned char *texel = (unsigned char *)glassed_map.island->base_address + (long)y * GLASSED_MAP_TEXTURE * 4;
	real line[GLASSED_MAP_GROUND_MOST];
	real line_down[GLASSED_MAP_GROUND_MOST];
	real weights[4], slopes[4];
	real texels = glassed_map.box.texels_per_unit;
	real look = texels / GLASSED_MAP_LOOK_TEXELS;
	real texels_per_sample = glassed_map.ground_step * texels;
	real world_y = glassed_map.box.y1 - ((real)y + 0.5f) / texels;
	real place = ((real)y + 0.5f) / texels_per_sample - 0.5f;
	short first = (short)floorf(place);
	short column, index, x;

	glassed_map_spline(place - (real)first, weights, slopes);
	for (column = 0; column < glassed_map.ground_x; column++)
	{
		line[column] = 0.0f;
		line_down[column] = 0.0f;
		for (index = 0; index < 4; index++)
		{
			real height = glassed_map_heights[PIN(first - 1 + index, 0, glassed_map.ground_y - 1) * glassed_map.ground_x +
				column];

			line[column] += weights[index] * height;
			line_down[column] += slopes[index] * height;
		}
	}
	for (x = 0; x < glassed_map.box.texels_x; x++, texel += 4)
	{
		real height = 0.0f, across = 0.0f, down = 0.0f;
		real slope, look_slope, land, coast, major, minor, high, shade, fill, cyan, alpha;
		/* (PIN's arguments are read more than once: each worked out first) */

		place = ((real)x + 0.5f) / texels_per_sample - 0.5f;
		first = (short)floorf(place);
		glassed_map_spline(place - (real)first, weights, slopes);
		for (index = 0; index < 4; index++)
		{
			column = (short)PIN(first - 1 + index, 0, glassed_map.ground_x - 1);
			height += weights[index] * line[column];
			across += slopes[index] * line[column];
			down += weights[index] * line_down[column];
		}
		/* (the ground's rise a texel, and a texel of the look's own) */
		across /= texels_per_sample;
		down /= texels_per_sample;
		slope = MAX(sqrtf(across * across + down * down), 1.0e-4f);
		look_slope = slope * look;
		coast = (height - GLASSED_MAP_SEA) / slope;
		land = PIN(coast + 0.5f, 0.0f, 1.0f);
		coast = (0.5f * GLASSED_MAP_COAST_WIDTH * look + 0.6f - fabsf(coast)) / 1.2f;
		coast = PIN(coast, 0.0f, 1.0f);
		if (land <= 0.0f && coast <= 0.0f)
		{
			/* (open sea) */
			texel[0] = texel[1] = texel[2] = texel[3] = 0;
			continue;
		}
		/* (no line where the ground is flat: it would be as wide as the flat) */
		high = look_slope / 0.02f;
		high = MIN(high, 1.0f) * land;
		minor = glassed_map_contour(height, slope, GLASSED_MAP_MINOR, GLASSED_MAP_CONTOUR_OFFSET,
			GLASSED_MAP_MINOR_WIDTH * look) * high * GLASSED_MAP_LINE_STRENGTH * GLASSED_MAP_MINOR_STRENGTH;
		major = glassed_map_contour(height, slope, GLASSED_MAP_MAJOR, GLASSED_MAP_CONTOUR_OFFSET,
			GLASSED_MAP_MAJOR_WIDTH * look) * high * GLASSED_MAP_LINE_STRENGTH;
		shade = look_slope / 0.05f;
		shade = (across - down) * look / (look_slope + 0.03f) * MIN(shade, 1.0f);
		fill = height / glassed_map.height_top;
		fill = land * (20.0f + 54.0f * PIN(fill, 0.0f, 1.0f) + 16.0f * PIN(shade, -1.0f, 1.0f) +
			12.0f * glassed_map_static(x, y)) / 255.0f;
		fill = MAX(fill, 0.0f);
		cyan = 0.0f;
		alpha = 0.0f;
		if (glassed_map.picture_made && land > 0.0f)
		{
			real grey = glassed_map_picture_grey(glassed_map.box.x0 + ((real)x + 0.5f) / texels, world_y, height);

			grey = (grey - (real)glassed_map.grey_low) / (real)(glassed_map.grey_high - glassed_map.grey_low);
			alpha = GLASSED_MAP_PICTURE_ALPHA * land;
			cyan = (0.15f + 0.7f * PIN(grey, 0.0f, 1.0f)) * alpha;
		}
		cyan = cyan * (1.0f - fill) + fill;
		alpha = alpha * (1.0f - fill) + fill;
		cyan = cyan * (1.0f - minor) + minor;
		alpha = alpha * (1.0f - minor) + minor;
		texel[0] = (unsigned char)(cyan * 255.0f + 0.5f);
		texel[1] = (unsigned char)(alpha * 255.0f + 0.5f);
		texel[2] = (unsigned char)(major * 255.0f + 0.5f);
		texel[3] = (unsigned char)(coast * 255.0f + 0.5f);
		index = (short)(MAX(coast, major * 0.6f) * 255.0f);
		if (glassed_map_glow[(y / 2) * GLASSED_MAP_HALF + x / 2] < index)
			glassed_map_glow[(y / 2) * GLASSED_MAP_HALF + x / 2] = (unsigned char)index;
		if (!(x & 1) && !(y & 1))
			glassed_map_land[(y / 2) * GLASSED_MAP_HALF + x / 2] = (unsigned char)(land * 255.0f);
	}
}

/* a line of bytes, stride apart, each made the mean of the width about it */
static void glassed_map_box_blur(
	unsigned char *bytes,
	long stride,
	short count,
	short width)
{
	unsigned char line[GLASSED_MAP_HALF];
	long sum = 0;
	short half = width / 2;
	short index;

	for (index = 0; index < count; index++)
		line[index] = bytes[index * stride];
	for (index = 0; index < half && index < count; index++)
		sum += line[index];
	for (index = 0; index < count; index++)
	{
		if (index + half < count)
			sum += line[index + half];
		if (index - half - 1 >= 0)
			sum -= line[index - half - 1];
		bytes[index * stride] = (unsigned char)(sum / width);
	}
}

/* one color laid over another, both already times their alpha */
static void glassed_map_over(
	real color[3],
	real *alpha,
	pixel32 over,
	real over_alpha)
{
	short index;

	for (index = 0; index < 3; index++)
		color[index] = color[index] * (1.0f - over_alpha) + (real)((over >> (16 - 8 * index)) & 0xFF) * over_alpha;
	*alpha = *alpha * (1.0f - over_alpha) + over_alpha;
}

/* a row's colours from what glassed_map_shade_lines_row kept, the glow
under the major lines and the coast */
static void glassed_map_shade_colors_row(
	short y)
{
	pixel32 *texels = (pixel32 *)glassed_map.island->base_address + (long)y * GLASSED_MAP_TEXTURE;
	short x, index;

	for (x = 0; x < glassed_map.box.texels_x; x++)
	{
		unsigned char const *kept = (unsigned char const *)&texels[x];
		real cyan = (real)kept[0] / 255.0f;
		real alpha = (real)kept[1] / 255.0f;
		real major = (real)kept[2] / 255.0f;
		real coast = (real)kept[3] / 255.0f;
		real glow = (real)glassed_map_glow[(y / 2) * GLASSED_MAP_HALF + x / 2] / 255.0f;
		real color[3];
		pixel32 result;

		for (index = 0; index < 3; index++)
			color[index] = (real)((GLASSED_MAP_HOLO >> (16 - 8 * index)) & 0xFF) * cyan;
		glassed_map_over(color, &alpha, GLASSED_MAP_HOLO_BRIGHT, MIN(glow * 1.3f, 0.55f));
		glassed_map_over(color, &alpha, GLASSED_MAP_HOLO_BRIGHT, MAX(major, coast));
		glassed_map_over(color, &alpha, GLASSED_MAP_WHITE, coast * 0.55f);
		if (alpha < 1.0f / 255.0f)
		{
			/* (a clear texel of the glow's color: no dark edge where the
			texture is sampled between it and the next) */
			texels[x] = GLASSED_MAP_HOLO_BRIGHT;
			continue;
		}
		result = (pixel32)(alpha * 255.0f + 0.5f) << 24;
		for (index = 0; index < 3; index++)
		{
			real part = color[index] / alpha + 0.5f;

			result |= (pixel32)MIN(part, 255.0f) << (16 - 8 * index);
		}
		texels[x] = result;
	}
}

/* a frame's share of the shade */
static void glassed_map_shade_step(
	void)
{
	static short const boxes[3] = { 5, 5, 7 };
	unsigned long long began = glassed_map.log ? platform_shared_clock_microseconds() : 0;
	unsigned long took;
	short half_x = (short)((glassed_map.box.texels_x + 1) / 2);
	short half_y = (short)((glassed_map.box.texels_y + 1) / 2);
	short row, index;

	switch (glassed_map.shade_part)
	{
	case _glassed_map_shade_lines:
	case _glassed_map_shade_colors:
		for (row = 0; row < GLASSED_MAP_SHADE_ROWS && glassed_map.shade_row < glassed_map.box.texels_y; row++)
		{
			if (glassed_map.shade_part == _glassed_map_shade_lines)
				glassed_map_shade_lines_row(glassed_map.shade_row);
			else
				glassed_map_shade_colors_row(glassed_map.shade_row);
			glassed_map.shade_row++;
		}
		if (glassed_map.shade_row < glassed_map.box.texels_y)
			break;
		glassed_map.land_made = TRUE;
		glassed_map.shade_part++;
		glassed_map.shade_row = 0;
		break;
	case _glassed_map_shade_glow:
		for (index = 0; index < half_y; index++)
			glassed_map_box_blur(&glassed_map_glow[index * GLASSED_MAP_HALF], 1, half_x, boxes[glassed_map.shade_row]);
		for (index = 0; index < half_x; index++)
			glassed_map_box_blur(&glassed_map_glow[index], GLASSED_MAP_HALF, half_y, boxes[glassed_map.shade_row]);
		if (++glassed_map.shade_row < (short)NUMBEROF(boxes))
			break;
		glassed_map.shade_part++;
		glassed_map.shade_row = 0;
		break;
	default:
		/* (no hardware format: the GPU would not have it) */
		bitmap_rebuild(glassed_map.island);
		glassed_map.stage = glassed_map.island->hardware_format ? _glassed_map_ready : _glassed_map_none;
		break;
	}
	if (!glassed_map.log)
		return;
	took = (unsigned long)(platform_shared_clock_microseconds() - began);
	glassed_map.shade_time += took;
	glassed_map.shade_most = MAX(glassed_map.shade_most, took);
	if (glassed_map.stage == _glassed_map_ready)
	{
		platform_log("glassed map: ready at match tick %ld: the texture %lu us in all, %lu us the most in a frame",
			royale_match_time(), glassed_map.shade_time, glassed_map.shade_most);
	}
}

/* a texture so large each way, clear: NULL where there is no memory for it */
static struct bitmap_data *glassed_map_texture_new(
	short size)
{
	struct bitmap_data *bitmap = bitmap_2d_new(size, size, 0, GLASSED_MAP_BITMAP_A8R8G8B8);

	if (!bitmap || !bitmap->base_address)
	{
		bitmap_delete(bitmap);
		return NULL;
	}
	memset(bitmap->base_address, 0, (long)size * size * sizeof(pixel32));
	return bitmap;
}

/* a match's textures and buffers, at its first frame: the lines' cut made
and given to the GPU here; FALSE where there is no memory for the island's */
static boolean glassed_map_make(
	void)
{
	short x, y;

	glassed_map.line = glassed_map_texture_new(GLASSED_MAP_LINE_TEXTURE);
	if (glassed_map.line)
	{
		pixel32 *texels = (pixel32 *)glassed_map.line->base_address;

		/* (white, its first row and its last clear) */
		for (y = 0; y < GLASSED_MAP_LINE_TEXTURE; y++)
		{
			for (x = 0; x < GLASSED_MAP_LINE_TEXTURE; x++)
				*texels++ = y > 0 && y < GLASSED_MAP_LINE_TEXTURE - 1 ? 0xFFFFFFFFUL : 0x00FFFFFFUL;
		}
		bitmap_rebuild(glassed_map.line);
	}
	glassed_map.wash = glassed_map_texture_new(GLASSED_MAP_WASH_TEXTURE);
	glassed_map.island = glassed_map_texture_new(GLASSED_MAP_TEXTURE);
	if (!glassed_map_heights)
		glassed_map_heights = glassed_map_platform_malloc(GLASSED_MAP_GROUND_MOST * GLASSED_MAP_GROUND_MOST * sizeof(real));
	if (!glassed_map_picture)
		glassed_map_picture = glassed_map_platform_malloc(GLASSED_MAP_PICTURE * GLASSED_MAP_PICTURE * 3);
	if (!glassed_map_glow)
		glassed_map_glow = glassed_map_platform_malloc(GLASSED_MAP_HALF * GLASSED_MAP_HALF);
	if (!glassed_map_land)
		glassed_map_land = glassed_map_platform_malloc(GLASSED_MAP_HALF * GLASSED_MAP_HALF);
	return glassed_map.island && glassed_map_heights && glassed_map_picture && glassed_map_glow && glassed_map_land;
}

/* ---------- the screen's */

struct bitmap_data *glassed_map_island(
	struct glassed_map_box *box,
	real *across,
	real *down)
{
	if (glassed_map.stage == _glassed_map_off)
		return NULL;
	*box = glassed_map.box;
	*across = (real)glassed_map.box.texels_x / (real)GLASSED_MAP_TEXTURE;
	*down = (real)glassed_map.box.texels_y / (real)GLASSED_MAP_TEXTURE;
	return glassed_map.stage == _glassed_map_ready ? glassed_map.island : NULL;
}

struct bitmap_data *glassed_map_line_cut(
	real *top,
	real *bottom)
{
	*top = 0.5f / (real)GLASSED_MAP_LINE_TEXTURE;
	*bottom = 1.0f - *top;
	return glassed_map.line && glassed_map.line->hardware_format ? glassed_map.line : NULL;
}

/* how well the land is known: as the island's texture has it (2), from the
ground's samples (1), not yet (0: all of it is taken for land) */
static short glassed_map_land_known(
	void)
{
	if (glassed_map.land_made)
		return 2;
	return glassed_map.ground_row > 0 && glassed_map.ground_row >= glassed_map.ground_y ? 1 : 0;
}

/* how much of a texel (of half the island's) is land, so known */
static unsigned char glassed_map_land_at(
	short x,
	short y,
	short known)
{
	real units;
	short column, row;

	if (known == 2)
		return glassed_map_land[y * GLASSED_MAP_HALF + x];
	if (!known)
		return 255;
	units = 1.0f / (glassed_map.box.texels_per_unit * glassed_map.ground_step);
	column = (short)((real)(2 * x + 1) * units);
	row = (short)((real)(2 * y + 1) * units);
	return glassed_map_heights[MIN(row, glassed_map.ground_y - 1) * glassed_map.ground_x +
		MIN(column, glassed_map.ground_x - 1)] > GLASSED_MAP_SEA ? 255 : 0;
}

struct bitmap_data *glassed_map_wash(
	boolean everything,
	real across,
	real down,
	real radius)
{
	pixel32 *texels;
	real scale = (real)GLASSED_MAP_WASH_TEXTURE / (real)GLASSED_MAP_TEXTURE * glassed_map.box.texels_per_unit;
	short half_x = (short)((glassed_map.box.texels_x + 1) / 2);
	short half_y = (short)((glassed_map.box.texels_y + 1) / 2);
	unsigned long now = system_milliseconds();
	short known = glassed_map_land_known();
	short x, y, end;

	if (!glassed_map.wash)
		return NULL;
	if (!glassed_map.wash_row)
	{
		if (glassed_map.wash_made && known == glassed_map.wash_known && now - glassed_map.wash_at < GLASSED_MAP_WASH_EVERY)
			return glassed_map.wash;
		glassed_map.wash_at = now;
		glassed_map.wash_known = known;
		glassed_map.wash_everything = everything;
		glassed_map.wash_x = across * glassed_map.box.width * scale;
		glassed_map.wash_y = down * glassed_map.box.height * scale;
		glassed_map.wash_reach = radius * scale;
	}
	texels = (pixel32 *)glassed_map.wash->base_address;
	end = (short)MIN(glassed_map.wash_row + GLASSED_MAP_WASH_ROWS, half_y);
	for (y = glassed_map.wash_row; y < end; y++)
	{
		real from_y = (real)y + 0.5f - glassed_map.wash_y;

		for (x = 0; x < half_x; x++)
		{
			unsigned char land = glassed_map_land_at(x, y, glassed_map.wash_known);
			real from_x = (real)x + 0.5f - glassed_map.wash_x;
			real glassed = 0.0f;

			if (land && glassed_map.wash_everything)
				glassed = 1.0f;
			else if (land)
			{
				glassed = glassed_map.wash_reach - sqrtf(from_x * from_x + from_y * from_y) + 0.5f;
				glassed = PIN(glassed, 0.0f, 1.0f);
			}
			texels[y * GLASSED_MAP_WASH_TEXTURE + x] =
				((pixel32)(glassed * (real)land / 255.0f * GLASSED_MAP_WASH_ALPHA + 0.5f) << 24) | GLASSED_MAP_WASH_RED;
		}
	}
	glassed_map.wash_row = end;
	if (end >= half_y)
	{
		bitmap_rebuild(glassed_map.wash);
		glassed_map.wash_made = glassed_map.wash->hardware_format != NULL;
		glassed_map.wash_row = 0;
	}
	/* (the last one, until this one is whole) */
	return glassed_map.wash_made ? glassed_map.wash : NULL;
}

/* ---------- the picture from above */

/* the top of the open level over a place: the invisible box round the sky
(b30's is at z 200), or GLASSED_MAP_SKY over the ground's top without one */
static real glassed_map_sky(
	real x,
	real y)
{
	struct structure_bsp const *structure = global_structure_bsp_get();
	struct collision_result collision;
	real_point3d bottom;
	real_vector3d up;

	bottom.x = x;
	bottom.y = y;
	bottom.z = structure->world_bounds.z1 + 1.0f;
	up.i = 0.0f;
	up.j = 0.0f;
	up.k = GLASSED_MAP_SKY;
	if (!collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit) |
		FLAG(_collision_test_back_facing_surfaces_bit), &bottom, &up, NONE, &collision))
	{
		return bottom.z + up.k;
	}
	return collision.point.z;
}

/* the camera over the land box's middle, high enough in the level, its view
the map's box (and what stands on its edge, by a little) */
static void glassed_map_camera(
	void)
{
	real depth;

	glassed_map.camera.x = glassed_map.box.x0 + 0.5f * glassed_map.box.width;
	glassed_map.camera.y = glassed_map.box.y1 - 0.5f * glassed_map.box.height;
	glassed_map.camera.z = glassed_map_sky(glassed_map.camera.x, glassed_map.camera.y) - GLASSED_MAP_CAMERA_UNDER_TOP;
	depth = MAX(glassed_map.camera.z - GLASSED_MAP_SEA, 1.0f);
	glassed_map.half_x = 0.5f * glassed_map.box.width / depth;
	glassed_map.half_y = 0.5f * glassed_map.box.height / depth;
}

/* the picture's done, or none is to be had */
static void glassed_map_picture_end(
	boolean made)
{
	glassed_map.picture_made = made;
	glassed_map.picture_pending = FALSE;
	halo_view_release(GLASSED_MAP_VIEW);
	glassed_map.stage = _glassed_map_shade;
	glassed_map_shade_begin();
	if (glassed_map.log)
	{
		platform_log("glassed map: the island from above: %s; ground %dx%d in %lu us, the view drawn %d times in %lu us, "
			"the last without %d textures, %lu ms after the ground", made ? "made" : "NONE", glassed_map.ground_x,
			glassed_map.ground_y, glassed_map.ground_time, glassed_map.picture_draws, glassed_map.view_time,
			glassed_map.picture_missing, glassed_map.picture_waited);
	}
	if (made && config_string("debug.screenshot_directory")[0])
	{
		/* (debug: the picture as it came) */
		unsigned char *bgra = glassed_map_platform_malloc((unsigned long)glassed_map.picture_x * glassed_map.picture_y * 4);
		long index;

		for (index = 0; bgra && index < (long)glassed_map.picture_x * glassed_map.picture_y; index++)
		{
			bgra[index * 4] = glassed_map_picture[index * 3 + 2];
			bgra[index * 4 + 1] = glassed_map_picture[index * 3 + 1];
			bgra[index * 4 + 2] = glassed_map_picture[index * 3];
			bgra[index * 4 + 3] = 255;
		}
		if (bgra)
			xgpu_write_bmp("=glassed-map-above", bgra, glassed_map.picture_x, glassed_map.picture_y, FALSE);
		glassed_map_platform_free(bgra);
	}
}

/* the view read back whole sampled down here (where the host's thread makes
none) */
static void glassed_map_picture_sample(
	unsigned char const *bgra,
	unsigned long width,
	unsigned long height)
{
	long x, y;

	for (y = 0; y < glassed_map.picture_y; y++)
	{
		for (x = 0; x < glassed_map.picture_x; x++)
		{
			unsigned char const *texel = bgra + ((unsigned long)(y * 2 + 1) * height / (2 * glassed_map.picture_y) * width +
				(unsigned long)(x * 2 + 1) * width / (2 * glassed_map.picture_x)) * 4;
			unsigned char *rgb = &glassed_map_picture[(y * glassed_map.picture_x + x) * 3];

			rgb[0] = texel[2];
			rgb[1] = texel[1];
			rgb[2] = texel[0];
		}
	}
}

/* whether the picture is to be drawn now: so long after the last, and not
while the host has the one before (this match's, or one no longer wanted) */
static boolean glassed_map_picture_due(
	void)
{
	unsigned long now = system_milliseconds();

	if (glassed_map.picture_frame_at)
		glassed_map.picture_waited += MIN(now - glassed_map.picture_frame_at, GLASSED_MAP_FRAME_MOST);
	glassed_map.picture_frame_at = now;
	if (glassed_map_picture_busy)
	{
		unsigned int done = __atomic_load_n(&glassed_map_picture_done, __ATOMIC_ACQUIRE);

		if (done)
		{
			boolean wanted = glassed_map.picture_pending && !glassed_map_picture_stale;

			glassed_map_picture_busy = FALSE;
			glassed_map_picture_stale = FALSE;
			if (wanted && done == 1)
			{
				glassed_map_picture_end(TRUE);
				return FALSE;
			}
			/* (none made: drawn once more, and read whole) */
			if (wanted)
				glassed_map.picture_read = TRUE;
			glassed_map.picture_pending = FALSE;
		}
	}
	if (glassed_map.picture_waited >= GLASSED_MAP_PICTURE_LIMIT)
	{
		glassed_map_picture_stale = glassed_map_picture_busy;
		glassed_map_picture_end(FALSE);
		return FALSE;
	}
	return !glassed_map_picture_busy &&
		(!glassed_map.picture_draws || now - glassed_map.picture_drawn_at >= GLASSED_MAP_PICTURE_EVERY);
}

/* a frame's share of the making, once a frame however many views it has;
whether the picture is to be drawn (never where the frame's views cannot
have it: the lines are made without it) */
static boolean glassed_map_step(
	boolean views)
{
	if (glassed_map.stage == _glassed_map_off || glassed_map.drawing || glassed_map.frame_index == render.frame_index)
		return FALSE;
	glassed_map.frame_index = render.frame_index;
	switch (glassed_map.stage)
	{
	case _glassed_map_waiting:
		glassed_map.stage = _glassed_map_none;
		if (glassed_map_make())
		{
			glassed_map_camera();
			glassed_map.stage = _glassed_map_ground;
		}
		return FALSE;
	case _glassed_map_ground:
		glassed_map_ground_rows();
		if (glassed_map.ground_row >= glassed_map.ground_y)
			glassed_map.stage = _glassed_map_picture;
		return FALSE;
	case _glassed_map_picture:
		if (views)
			return glassed_map_picture_due();
		glassed_map_picture_stale = glassed_map_picture_busy;
		glassed_map_picture_end(FALSE);
		return FALSE;
	case _glassed_map_shade:
		glassed_map_shade_step();
		return FALSE;
	default:
		return FALSE;
	}
}

void glassed_map_frame_without_views(
	void)
{
	glassed_map_step(FALSE);
}

boolean glassed_map_view_begin(
	short local_player_index,
	struct render_camera *camera)
{
	unsigned long width, height;
	real scale;

	if (!glassed_map_step(TRUE))
		return FALSE;
	/* (the picture's shape, as large as the screen's 480 lines allow) */
	scale = MIN(480.0f / (real)glassed_map.picture_y, (real)halo_screen_width() / (real)glassed_map.picture_x);
	width = (unsigned long)(glassed_map.picture_x * scale);
	height = (unsigned long)(glassed_map.picture_y * scale);
	memset(camera, 0, sizeof(*camera));
	camera->position = glassed_map.camera;
	camera->forward.k = -1.0f;
	camera->up.j = 1.0f;
	camera->vertical_field_of_view = 2.0f * atanf(glassed_map.half_y);
	camera->viewport_bounds.x1 = (short)width;
	camera->viewport_bounds.y1 = (short)height;
	camera->window_bounds = camera->viewport_bounds;
	camera->z_near = rasterizer_globals.near_clip_distance;
	camera->z_far = render_far_clip_distance(local_player_index);
	glassed_map.drawing = TRUE;
	glassed_map.picture_draws++;
	glassed_map.picture_missing = 0;
	glassed_map.picture_drawn_at = glassed_map.picture_frame_at;
	if (glassed_map.log)
		glassed_map.drawing_began = platform_shared_clock_microseconds();
	halo_view_begin(GLASSED_MAP_VIEW, width, height);
	lights_port_keep(TRUE);
	fog_screen_port_keep(TRUE);
	return TRUE;
}

void glassed_map_view_end(
	void)
{
	/* (drawn with every texture it has, or waited for long enough) */
	boolean last = glassed_map.picture_draws >= GLASSED_MAP_PICTURE_DRAWS &&
		(!glassed_map.picture_missing || glassed_map.picture_waited >= GLASSED_MAP_PICTURE_SETTLE);
	unsigned long width = 0, height = 0;
	unsigned char *bgra = NULL;

	if (last && !glassed_map.picture_read)
	{
		/* (begun here, sampled on the host's thread once the GPU has drawn
		it: nothing waits) */
		glassed_map_picture_done = 0;
		glassed_map.picture_pending = d3d8_back_buffer_thumbnail(glassed_map_picture, glassed_map.picture_x,
			glassed_map.picture_y, GLASSED_MAP_PICTURE_SAMPLES, &glassed_map_picture_done) != 0;
		glassed_map_picture_busy = glassed_map.picture_pending;
		glassed_map.picture_read = !glassed_map.picture_pending;
	}
	last = last && glassed_map.picture_read;
	if (last)
		bgra = d3d8_back_buffer_read(&width, &height);
	halo_view_end();
	lights_port_keep(FALSE);
	fog_screen_port_keep(FALSE);
	glassed_map.drawing = FALSE;
	if (glassed_map.log)
		glassed_map.view_time += (unsigned long)(platform_shared_clock_microseconds() - glassed_map.drawing_began);
	if (last)
	{
		if (bgra && width && height)
			glassed_map_picture_sample(bgra, width, height);
		glassed_map_picture_end(bgra && width && height);
		glassed_map_platform_free(bgra);
	}
}

boolean glassed_map_drawing(
	void)
{
	return glassed_map.drawing;
}

void glassed_map_texture_missing(
	void)
{
	if (glassed_map.drawing)
		glassed_map.picture_missing++;
}

boolean glassed_map_hides_object(
	long object_index)
{
	/* (what the level stands there itself: its scenery and its devices,
	never a supply pod's crate) */
	return glassed_map.drawing && (!object_try_and_get_and_verify_type(object_index, _object_mask_scenery |
		_object_mask_device) || royale_loot_pod_crate(object_index));
}

/* ---------- the module */

void glassed_map_start(
	void)
{
	struct royale_glassed_config const *glassed = royale_glassed_config_get();
	real scale;

	glassed_map_reset();
	if (!royale_glassed() || !glassed || !global_structure_bsp_get() ||
		!glassed_map_box_make(glassed->land_minimum, glassed->land_maximum, GLASSED_MAP_MARGIN, GLASSED_MAP_TEXELS,
			&glassed_map.box))
	{
		return;
	}
	glassed_map.ground_step = MAX(GLASSED_MAP_GROUND_STEP,
		MAX(glassed_map.box.width, glassed_map.box.height) / (real)GLASSED_MAP_GROUND_MOST);
	glassed_map.ground_x = (short)MIN(ceilf(glassed_map.box.width / glassed_map.ground_step), GLASSED_MAP_GROUND_MOST);
	glassed_map.ground_y = (short)MIN(ceilf(glassed_map.box.height / glassed_map.ground_step), GLASSED_MAP_GROUND_MOST);
	scale = (real)GLASSED_MAP_PICTURE / (real)GLASSED_MAP_TEXELS;
	glassed_map.picture_x = (short)(glassed_map.box.texels_x * scale);
	glassed_map.picture_y = (short)(glassed_map.box.texels_y * scale);
	glassed_map.log = config_string("debug.network_test")[0] != 0;
	glassed_map.stage = _glassed_map_waiting;
}

void glassed_map_reset(
	void)
{
	/* (left while it was made: the view's images given back, and a picture
	the host is still to write not taken for the next match's) */
	halo_view_release(GLASSED_MAP_VIEW);
	if (glassed_map_picture_busy)
		glassed_map_picture_stale = TRUE;
	bitmap_delete(glassed_map.line);
	bitmap_delete(glassed_map.island);
	bitmap_delete(glassed_map.wash);
	memset(&glassed_map, 0, sizeof(glassed_map));
	glassed_map.frame_index = NONE;
	glassed_map_screen_reset();
}

boolean glassed_map_logs(
	void)
{
	return glassed_map.log;
}

/* ---------- the C library's allocations */

#undef malloc
#undef free

static void *glassed_map_platform_malloc(
	unsigned long size)
{
	return malloc(size);
}

static void glassed_map_platform_free(
	void *pointer)
{
	free(pointer);
}
