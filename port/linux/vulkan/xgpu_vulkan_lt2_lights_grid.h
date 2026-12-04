/*
XGPU_VULKAN_LT2_LIGHTS_GRID.H

lt2, lane D's core (xgpu_vulkan_lt2_lights.c is its Vulkan side; docs/lt2.md):
the frame's lights read once from the game's (the light list,
xgpu_vulkan_lt_lights.h, and the dynamic lights' block), classified, and the
world grid of the changing lights that can reach each place. Plain C, no
Vulkan: tools/test_lt2_lights.py builds it alone. Render thread.

THE LIGHTS. Each a row of LT2_LIGHT_TEXELS RGBA32F texels in the lights'
image (LT2_IMAGE_LIGHTS), the first four the contract's record
(xgpu_vulkan_lt2.h's struct xgpu_vulkan_lt2_light, lt/lt2_lights.glsl's
Lt2Light), the rest lt2_lights.glsl's Lt2LightMore:
  0  the emitter's middle xyz; w the range (the reach: the range window
     (1 - (d / range)^4)^2 is 0 past it; 0 none: no window). A sun: xyz its
     unit direction toward it, w 0
  1  the power, linear rgb, the old pass's own (xgpu_vulkan_lt.c's lt_table:
     the list's flux, lt_lights_build.c; the block's colour where the list has
     no record): power x profile x cosine x window is the light's E / pi at a
     point (a sun's: power x cosine); w the cone's outer cosine (a spot's; -1
     none; a sun's: the cosine of its disk's half angle)
  2  the axis (forward: a spot's or panel's, a sun's direction again); w the
     shape (LT2_SHAPE_*)
  3  x the emitter's radius (the disk the old pass samples; a sun: its angular
     diameter, radians), y the gel: 0 none, -1 the flashlight's cookie, k > 0
     the hit set's gel cube k - 1 (xgpu_vulkan_rt_gels' entries, set 1
     binding 4), z the gel's half width (tan; 0 none), w the cone's inner
     cosine (-1 none; a hard edge where it is no more than the outer)
  4  up xyz (the gel's and the disk's frame); w the LT2_LIGHT_* flags (a
     float's bits)
  5  left xyz; w the instance the light leaves unlit (0 none: a projectile's
     or a "don't light own object" light's owner, the old pass's texel 5 w)
  6  the gel's origin xyz (the record's position: behind the eye for the
     view's flashlight, whose emitter is its lamp); w the owner its shadow
     rays leave out (the top parent's instance, the old pass's texel 5 x)
  7  x the instance it is on (0 none: its shadow rays leave it out too, the
     old pass's texel 7 w), y its id's hash (20 bits), z, w 0
The rows: the suns (LT2_LIGHTS_SUNS), then the changing lights' slots
(LT2_LIGHTS_MOST: a light keeps its slot while it is listed, by its id), then
the still lights (LT2_LIGHTS_STILL_MOST: the bake's, for lane C's kernels).

THE GRID. Cells LT2_CELL world units on a side, fixed in the world (cell c
spans c * LT2_CELL to (c + 1) * LT2_CELL), kept for a window of
LT2_GRID_X x _Y x _Z cells about the camera (256 x 256 x 128 world units: the
dynamic lights' block's reach), each cell at its coordinates modulo the
window, so a cell's entry stays where it is as the window moves. An entry is
LT2_CELL_TEXELS RGBA32_UINT texels: x its cell's key (0 none), y the count,
then LT2_CELL_CAP light slots, a byte each, from the entry's ninth byte. A
point whose cell's key is not the entry's has no light (the window moved past
it, or nothing reaches it). A light is listed in a cell where its sphere
(range) meets the cell's box and its cone (a spot's outer cone, a panel's
front, a gel's pyramid) meets the cell's bounding sphere. Past the cap, the
cell keeps the LT2_CELL_CAP strongest at its box (power x the old pass's
falloff at the nearest point), strongest first. Only the cells a light's
change touches are made again: a light new, gone, or moved (its place, range,
cone, gel); a change of its power alone keeps its cells (their order past the
cap a frame old until it moves). The window moves (by a quarter) where the
camera leaves its middle half: then every light's cells in it are made again.
After the grid, LT2_COOKIE_ROWS rows hold the flashlight's cookie (80 x 80
bytes, the dynamic lights' cells' XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_COOKIE).
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_LT2_LIGHTS_GRID_H
#define __HALO_LINUX_XGPU_VULKAN_LT2_LIGHTS_GRID_H

#include <stdint.h>
#include "xgpu_stream.h"

#define LT2_LIGHTS_SUNS 8
#define LT2_LIGHTS_MOST 256
#define LT2_LIGHTS_STILL_MOST 512
#define LT2_LIGHT_TEXELS 8
#define LT2_LIGHT_ROW_CHANGING LT2_LIGHTS_SUNS
#define LT2_LIGHT_ROW_STILL (LT2_LIGHT_ROW_CHANGING + LT2_LIGHTS_MOST)
#define LT2_LIGHT_ROWS (LT2_LIGHT_ROW_STILL + LT2_LIGHTS_STILL_MOST)

#define LT2_CELL 4.0f
#define LT2_GRID_X 64
#define LT2_GRID_Y 64
#define LT2_GRID_Z 32
#define LT2_CELL_TEXELS 2
#define LT2_CELL_CAP 24
#define LT2_GRID_WIDTH (LT2_GRID_X * LT2_CELL_TEXELS)
#define LT2_GRID_ROWS (LT2_GRID_Y * LT2_GRID_Z)
#define LT2_COOKIE_SIZE 80
#define LT2_COOKIE_ROW LT2_GRID_ROWS
#define LT2_COOKIE_ROWS ((LT2_COOKIE_SIZE * LT2_COOKIE_SIZE / 16 + LT2_GRID_WIDTH - 1) / LT2_GRID_WIDTH)
#define LT2_GRID_HEIGHT (LT2_GRID_ROWS + LT2_COOKIE_ROWS)
/* the cells' coordinates kept to (the key's 11, 11 and 10 bits) */
#define LT2_CELL_LOW_XY (-1023)
#define LT2_CELL_HIGH_XY 1022
#define LT2_CELL_LOW_Z (-511)
#define LT2_CELL_HIGH_Z 510
/* a light listed no farther than this (world units): a light of no range, or
a longer one, is listed to it alone (its light past it not reached) */
#define LT2_RANGE_MOST 48.0f
/* the boxes of changes a frame (more: one box of them all) */
#define LT2_CHANGED_MOST 128

/* the shapes (xgpu_vulkan_lt2.h's LT2_LIGHT_POINT ...) */
enum { LT2_SHAPE_POINT, LT2_SHAPE_SPOT, LT2_SHAPE_PANEL, LT2_SHAPE_SUN };
/* texel 4's w */
enum
{
	LT2_LIGHT_FIRST_PERSON = 1,  /* the list's XGPU_LT_LIGHT_FIRST_PERSON */
	LT2_LIGHT_FLASHLIGHT = 2,    /* a flashlight (its lamp the emitter, its gel from behind the eye) */
	LT2_LIGHT_NO_SPECULAR = 4,
	LT2_LIGHT_PROJECTILE = 8,    /* the glowing thing is the light: a ray that meets its owner met it */
	LT2_LIGHT_MODELS_ONLY = 16,  /* the game lit the structure with it by its gel pass alone */
	LT2_LIGHT_STILL = 32,        /* a still light (the bake's row) */
	LT2_LIGHT_BLOCK_ONLY = 64,   /* the block's light alone, the list has no record of it */
	LT2_LIGHT_SKY = 128          /* a sun of a level lit live */
};

/* an object's self-illuminated triangle this frame (the light list's
XGPU_LT_LIGHT_OBJECT_EMITTER records, xgpu_vulkan_lt_object_lamps): its
corners (wound to glow toward their normal), its radiance (linear, lt2's
units), its object's ray-traced owner and whether it glows toward both sides
(two-sided or an additive glow) */
struct lt2_lamp_in
{
	float corners[9], radiance[3];
	uint32_t owner;
	int both_sides;
};
/* an object's glow summed on the GPU (lt/lt2_lights_glow.comp, a frame or
two late): its owner, its power (sum of L A k / pi), the light-weighted
middle of its glowing triangles and that weight (sum of luminance(L) A),
its glowing area */
struct lt2_glow_in
{
	uint32_t owner;
	float power[3], middle[3], weight, area;
};
/* the objects' glows taken as changing lights a frame, at most (the
strongest at the view), and the least light (E / pi) a glow's reach goes
to: the display's least step in linear light, (1 / 255)^2.2, past which its
light is not seen */
#define LT2_LAMP_LIGHTS 16
#define LT2_LAMP_LEAST 5.0773e-6f

/* a frame's inputs: the window's light list (its records, xgpu_vulkan_lt_lights;
its change bits, xgpu_vulkan_lt_light_changes: SCENE_LIGHT_*, NULL none; the
game's count of lists), the dynamic lights' block's rows (count of them; the
panels' mask, NULL none), the flashlight's cookie (NULL none), the camera, the
frame a cut, the level's light sources made whole again (a new BSP) */
struct lt2_lights_input
{
	const struct xgpu_stream_lt_light *list;
	int listed;
	const uint32_t *bits;
	uint32_t list_frame;
	int rows;
	const float (*position)[4], (*color)[4], (*cone)[4];
	const uint32_t *panels;
	const unsigned char *cookie;
	float camera[3];
	int cut, emitters_new;
	/* a gel cube's scene texture slot found (its cube map made): the light
	waits for it, dark */
	int (*gel_found)(void *context, uint32_t texture);
	void *context;
	/* the objects' self-illuminated triangles (count of them; NULL none) */
	const struct lt2_lamp_in *lamps;
	int lamp_count;
	/* the objects' glows summed on the GPU (count of them; NULL none) */
	const struct lt2_glow_in *glows;
	int glow_count;
};

/* an upload: texels x to x + width of rows y to y + height */
struct lt2_lights_region
{
	uint32_t x, y, width, height;
};
#define LT2_REGIONS_MOST 256

struct lt2_lights_slot
{
	int used, identified;
	uint32_t id[2];
	/* its cells (inclusive, kept to the keys' range) and whether it has any */
	int box[2][3], boxed;
};

struct lt2_lights
{
	/* the lights' image as the GPU has it after this frame's uploads */
	float rows[LT2_LIGHT_ROWS][LT2_LIGHT_TEXELS][4];
	int suns, top, still_count;
	struct lt2_lights_slot slots[LT2_LIGHTS_MOST];
	/* the still lights: their ids and their records (the suns' first, then the
	lights': xgpu_vulkan_lt2_lights_still's) */
	uint32_t still_ids[LT2_LIGHTS_STILL_MOST][2];
	float still_records[LT2_LIGHTS_SUNS + LT2_LIGHTS_STILL_MOST][4][4];
	int still_records_count;
	/* ids seen demoted this map (a power of two, open addressing; id[1] 0 empty) */
	uint32_t demoted[1024][2];
	int demoted_count;
	/* this frame's changes for the bake */
	float changed[LT2_CHANGED_MOST][2][3];
	int changed_count, changed_read;
	/* the grid */
	uint32_t grid[LT2_GRID_HEIGHT][LT2_GRID_WIDTH][4];
	uint32_t stamps[LT2_GRID_ROWS * LT2_GRID_X];
	int origin[3], origin_set;
	uint32_t serial, list_frame;
	int list_seen;
	/* rows of the grid this frame changed (low, high texel + 1; high 0 none) */
	uint16_t dirty[LT2_GRID_HEIGHT][2];
	/* the lights' rows this frame changed (low, high + 1) */
	int light_rows[2];
	/* the gel cubes' entries (their scene texture slots, 0 none) and when named */
	uint32_t gels[8], gel_named[8];
	uint32_t gel_frame;
	int gels_full_said, range_said;
	/* (this frame's counts: lights listed, cells made, cells past the cap, the
	longest list) */
	int changing, cells_made, cells_over, longest;
	/* the objects' glows taken this frame and the strongest one's power's
	luminance (E / pi units) */
	int lamps_taken;
	float lamps_strongest;
	/* the whole grid uploaded (the image made again) */
	int all_dirty;
};

void lt2_lights_reset(struct lt2_lights *lights);
/* the frame's lights from its inputs: rows, still set, changes, grid */
void lt2_lights_frame(struct lt2_lights *lights, const struct lt2_lights_input *input);
/* the grid's uploads this frame (count; at most most), then the dirty marks
cleared */
int lt2_lights_regions(struct lt2_lights *lights, struct lt2_lights_region *regions, int most);
/* the still set forgotten (a map let go of): its lights' boxes changed */
void lt2_lights_forget(struct lt2_lights *lights);
/* a point's cell's light slots (count; at most LT2_CELL_CAP), as
lt2_lights.glsl's lt2_lights_at reads them (tests) */
int lt2_lights_at(const struct lt2_lights *lights, const float p[3], int slots[LT2_CELL_CAP]);

/* (xgpu_vulkan_lt2_lights.c) the stream's effects for the light in the air:
an effect group's quads as it is drawn (xgpu_stream.h's LT_EFFECTS), and the
frame's end, after which they are the next lt2 frame's (the cells they can
touch are lit, lt/lt2_lights_air_mark.comp). Until a frame's end is given,
every cell in front of the surfaces is lit, as before */
struct xgpu_lt_effect;
void xgpu_vulkan_lt2_lights_effects(const struct xgpu_lt_effect *quads, uint32_t count);
void xgpu_vulkan_lt2_lights_effects_end(void);

#endif
