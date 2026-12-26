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
     the hit set's gel cube k - 1 (the cube of scene texture slot k - 1,
     set 1 binding 4: one entry a slot), z the gel's half width (tan; 0 none), w the cone's inner
     cosine (-1 none; a hard edge where it is no more than the outer)
  4  up xyz (the gel's and the disk's frame); w the LT2_LIGHT_* flags (a
     float's bits)
  5  left xyz; w the instance the light leaves unlit (0 none: a projectile's
     or a "don't light own object" light's owner, the old pass's texel 5 w)
  6  the gel's origin xyz (the record's position: behind the eye for the
     view's flashlight, whose emitter is its lamp); w the owner its shadow
     rays leave out (its object's instance, a held weapon's holder's: the
     old pass's texel 5 x)
  7  x the instance it is on (0 none: its shadow rays leave it out too, the
     old pass's texel 7 w), y its id's hash (20 bits), z the scale that
     takes its power back to the colour the game draws it with (a point's
     or spot's whose power is that colour's, c^2.2, by lt_lights_build.c's
     lt_power_scale: 1 over that scale, so c = (power z)^(1 / 2.2); -1 a
     block row's, whose power is c itself; 0 none: a panel, a fixture, an
     object's glow, a sun; lt/lt2_direct_classic.glsl reads it), w the
     radius of the spot specular pass the game draws it with, where z is a
     scale (the record's spot_specular_radius: its highlight that pass's
     term, lt/lt2_direct_classic.glsl's lt2_light_spot_shine), 0 none
The rows: the suns (LT2_LIGHTS_SUNS), then the still lights (the bake's,
for lane C's kernels: every one the BSP has, their room still_capacity,
doubling from LT2_LIGHTS_STILL_FIRST, the changing lights' rows moved up
after it when it grows), then from changing_row (the lane's w over 2,
lt/lt2_lights.glsl) the changing lights' slots (a light keeps its slot while it is listed, by its id), as many
as the frame has: the rows and the slots grow (doubling, from
LT2_LIGHTS_FIRST) when a frame's lights need more, and the image with them
(rows_capacity). No light is left out for want of a slot.

THE GRID. Cells LT2_CELL world units on a side, fixed in the world (cell c
spans c * LT2_CELL to (c + 1) * LT2_CELL), kept for a window of
LT2_GRID_X x _Y x _Z cells about the camera (256 x 256 x 128 world units: the
dynamic lights' block's reach), each cell at its coordinates modulo the
window, so a cell's entry stays where it is as the window moves. An entry is
one RGBA32_UINT texel: x its cell's key (0 none), y the count, z its list's
first word in the lists' buffer (LT2_BUFFER_OWN_LIGHTS + 2), w the room its
list has there (the CPU's). The first count words are light slots. In PT
these are followed by count cumulative masses in [0, 2^31] for the changing
light sampler, then its explicitly lit flashlight's slot (UINT32_MAX if
absent). A point whose cell's
key is not the entry's has no light (the window moved past it, or nothing
reaches it). A light is listed in a cell where its sphere (range) meets the
cell's box and its cone (a spot's outer cone, a panel's front, a gel's
pyramid) meets the cell's bounding sphere. EVERY light that reaches a cell is
in its list, strongest at its box first (power x the old pass's falloff at
the nearest point; the slot breaks a tie): a list is as long as its cell's
lights, its room taken from the buffer in powers of two (LT2_LIST_LEAST
words at least), a list that outgrows its room moved to a larger one, the
room let go of reused; the buffer grows (doubling) when it is full. Only the
cells a light's
change touches are made again: a light new, gone, or moved (its place, range,
cone, gel), and in PT a change of its power so the proposals track it.
The window moves (by a quarter) where the
camera leaves its middle half: then every light's cells in it are made again.
After the grid, LT2_COOKIE_ROWS rows hold the flashlight's cookie (80 x 80
bytes, the dynamic lights' cells' XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_COOKIE), and
after the cookie, from its texel LT2_FALLOFF_TEXEL of those rows, the game's
distance attenuation (the cells' XGPU_DYNAMIC_LIGHTS_ATTENUATION: 32 floats'
bits, gamma, from the light to its radius), which every light the game draws
on the structure is multiplied by (classic's term, lane F's
lt/lt2_direct_classic.glsl).
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_LT2_LIGHTS_GRID_H
#define __HALO_LINUX_XGPU_VULKAN_LT2_LIGHTS_GRID_H

#include <stdint.h>
#include "xgpu_stream.h"

#define LT2_LIGHTS_SUNS 8
/* the still lights' room at first (more as the BSP has them) */
#define LT2_LIGHTS_STILL_FIRST 512
#define LT2_LIGHT_TEXELS 8
#define LT2_LIGHT_ROW_STILL LT2_LIGHTS_SUNS
/* the changing lights' slots at first (more as a frame needs them) */
#define LT2_LIGHTS_FIRST 256
/* a cell's list's least room (words), and the lists' buffer's first size */
#define LT2_LIST_LEAST 4u
#define LT2_LISTS_FIRST (64u * 1024u)
/* the lists' buffer's words a dirty mark covers */
#define LT2_LIST_PAGE 256u

#define LT2_CELL 4.0f
#define LT2_GRID_X 128
#define LT2_GRID_Y 128
#define LT2_GRID_Z 64
#define LT2_GRID_CELLS (LT2_GRID_X * LT2_GRID_Y * LT2_GRID_Z)
#define LT2_CELL_TEXELS 1
#define LT2_GRID_WIDTH (LT2_GRID_X * LT2_CELL_TEXELS)
#define LT2_GRID_ROWS (LT2_GRID_Y * LT2_GRID_Z)
#define LT2_COOKIE_SIZE 80
#define LT2_COOKIE_ROW LT2_GRID_ROWS
#define LT2_COOKIE_ROWS ((LT2_COOKIE_SIZE * LT2_COOKIE_SIZE / 16 + LT2_GRID_WIDTH - 1) / LT2_GRID_WIDTH)
#define LT2_GRID_HEIGHT (LT2_GRID_ROWS + LT2_COOKIE_ROWS)
/* the falloff: its first texel (of the cookie's rows, counted from their
start) and its values */
#define LT2_FALLOFF_TEXEL (LT2_COOKIE_SIZE * LT2_COOKIE_SIZE / 16)
#define LT2_FALLOFF_VALUES 32
/* the cells' coordinates kept to (the key's 11, 11 and 10 bits) */
#define LT2_CELL_LOW_XY (-1023)
#define LT2_CELL_HIGH_XY 1022
#define LT2_CELL_LOW_Z (-511)
#define LT2_CELL_HIGH_Z 510
/* a light listed no farther than this (world units): a light of no range, or
a longer one, is listed to it alone (its light past it not reached) */
#define LT2_RANGE_MOST 64.0f
/* PT dynamic non-flashlight/headlight lights and object glows bin up to this
reach (32 wu = 17x17x17 cells vs 33x33x32 at 64 wu = 7x smaller grid footprint,
while still lighting an entire Halo room/corridor without cutoff) */
#define LT2_DYNAMIC_RANGE_MOST 32.0f
#define LT2_GLOW_RANGE_MOST 32.0f
/* the boxes of changes a frame (more: one box of them all) */
#define LT2_CHANGED_MOST 128

/* the shapes (xgpu_vulkan_lt2.h's LT2_LIGHT_POINT ...) */
enum { LT2_SHAPE_POINT, LT2_SHAPE_SPOT, LT2_SHAPE_PANEL, LT2_SHAPE_SUN, LT2_SHAPE_LINE, LT2_SHAPE_RECTANGLE, LT2_SHAPE_CAPSULE };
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
	LT2_LIGHT_SKY = 128,         /* a sun of a level lit live */
	LT2_LIGHT_GLOWING = 512,     /* its emitter glows whole: a sphere of its radius (texel 3's x), the list's
	                                XGPU_LT_LIGHT_GLOWING_EMITTER (lt/lt2_direct_classic.glsl) */
	LT2_LIGHT_LIGHTMAP = 256,    /* the lightmap holds its light (a fixture's the tool baked, lit live; a glow
	                                standing where the lightmap lights): none where the still light is anchored */
	LT2_LIGHT_HEADLIGHT = 2048,  /* a vehicle's headlight, the list's XGPU_LT_LIGHT_HEADLIGHT (its gain:
	                                lt/lt2_lights.glsl's LT2_HEADLIGHT_GAIN) */
	LT2_LIGHT_STILL_COPY = 4096, /* a fixture also present in the still source list */
	LT2_LIGHT_AREA_MRP = 16384,  /* optional Karis MRP GGX comparison mode (HALO_PT_AREA_MRP=1, default 0) */
	LT2_LIGHT_NO_VOLUME = 32768, /* surface-only micro-emitter excluded from volumetric air grid & beams
	                                (the list's XGPU_LT_LIGHT_NO_VOLUME) */
	LT2_LIGHT_INSTANCES = 1024   /* an object's glow named by its emitter: texel 5's w its glowing instance's id
	                                plus one (the ray-traced scene's; 0 none, its emitters a GLOW instance's no
	                                ray meets), which its shadow rays pass and it leaves unlit, not its owner's
	                                whole (a held weapon's owner is its holder's, who is lit by it and shadows
	                                it; a vehicle's legs are its owner's too); its rays end at its middle */
};

/* Sampling priority includes lt2_light_unshadowed's gain. Keep the stored
power unchanged so shading applies the gain exactly once. */
#include "lt/lt2_light_gain.h"
static inline float lt2_grid_luminance(const float rgb[4], uint32_t flags)
{
	float gain = (flags & LT2_LIGHT_FLASHLIGHT) ? (float)LT2_FLASHLIGHT_GAIN :
		(flags & LT2_LIGHT_HEADLIGHT) ? (float)LT2_HEADLIGHT_GAIN :
		(flags & LT2_LIGHT_GLOWING) && !(flags & LT2_LIGHT_PROJECTILE) ? (float)LT2_GLOWING_GAIN : 1.0f;

	return (0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2]) * gain;
}

/* Effective near-field softening radius squared (world units^2), matching
lt2_light_unshadowed's smooth 1 / (d^2 + r_eff^2) denominator. */
static inline float lt2_grid_floor2(int shape, float radius, uint32_t flags)
{
	float r = radius > 0.0f ? radius : 0.0f;
	float r2 = r * r;

	if (shape == LT2_SHAPE_SPOT)
	{
		float r_min = (flags & LT2_LIGHT_HEADLIGHT) ? (float)LT2_HEADLIGHT_MIN_RADIUS :
			(flags & LT2_LIGHT_FLASHLIGHT) ? (float)LT2_FLASHLIGHT_MIN_RADIUS :
			(float)LT2_SPOT_MIN_RADIUS;
		float r_eff = r > r_min ? r : r_min;
		return r_eff * r_eff;
	}
	if (shape == LT2_SHAPE_PANEL)
		return r2 > 1.0e-4f ? r2 : 1.0e-4f;
	if (shape == LT2_SHAPE_RECTANGLE)
		return 2.25e-4f;
	if (shape == LT2_SHAPE_CAPSULE)
		return r2 > 4.0e-4f ? r2 : 4.0e-4f;
	if (flags & LT2_LIGHT_PROJECTILE)
	{
		if (r2 < (float)LT2_PROJECTILE_MIN_RADIUS2)
			r2 = (float)LT2_PROJECTILE_MIN_RADIUS2;
		if (r2 > (float)LT2_GLOWING_MAX_RADIUS2)
			r2 = (float)LT2_GLOWING_MAX_RADIUS2;
		return r2;
	}
	if (flags & LT2_LIGHT_GLOWING)
	{
		if (r2 < (float)LT2_GLOWING_MIN_RADIUS2)
			r2 = (float)LT2_GLOWING_MIN_RADIUS2;
		if (r2 > (float)LT2_GLOWING_MAX_RADIUS2)
			r2 = (float)LT2_GLOWING_MAX_RADIUS2;
		return r2;
	}
	return r2 > (float)LT2_POINT_MIN_RADIUS2 ? r2 : (float)LT2_POINT_MIN_RADIUS2;
}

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
its glowing area, that area's own middle (its shape's, by area alone) and
its spread about it (the covariance: xx, yy, zz, xy, xz, yz; all 0 none
known), whose long axis makes a long glow a line light (lt2_lamps) */
#define LT2_GLOW_UNMET 0xfffffffeu
struct lt2_glow_in
{
	uint32_t owner;
	float power[3], middle[3], weight, area, shape[3], spread[6];
	/* its instance's id in the frame's ray-traced scene (as a ray query
	names it: xgpu_vulkan_rt.c's built id), a GLOW instance's (which no ray
	meets) its carrier's, the part it rides, whose body holds its light's
	middle; LT2_GLOW_UNMET a GLOW instance with none; 0xffffffff not known */
	uint32_t instance;
	/* its mesh's id, the same from frame to frame (an instance's id is
	this frame's): its light's identity with its owner */
	uint32_t mesh;
	/* its material (its logs' name), XGPU_VULKAN_RT_GLOW_ALL a GLOW
	instance's every triangle (first_material its first glow's) */
	uint32_t material, first_material;
	/* nonzero when emitted by the local player's first-person / held weapon instance */
	uint32_t first_person;
};
/* the objects' glows (their emitters): every one is taken as a changing
light, the strongest at the view first; and the least light (E / pi) a glow's reach goes
to, its range window's end: 1e-3, (11 / 255)^2.2 on a white surface lit
by it alone, and its window already near 0 there; on a surface the level
lights too, under the display's step. Its light seen to
the least step on black, (1 / 255)^2.2 (5.1e-6), took a needler's reach
out to 150 to 190 world units once its light was scene-referred
(xgpu_vulkan_lt2_lights.c's LT2_GLOW_EMISSION): every cell of a50's valley
listed 16 glows, 900 past the cells' cap, for light no one sees */
#define LT2_LAMP_LEAST 1.0e-3f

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
	/* the cookie's half width in the gel's projection (tan; the cells'
	XGPU_DYNAMIC_LIGHTS_FLASHLIGHT + 1's second word), 0 none */
	float cookie_width;
	/* the game's distance attenuation (LT2_FALLOFF_VALUES floats, gamma;
	NULL none) */
	const float *falloff;
	float camera[3];
	/* the view's pyramid from the eye (camera): its middle's, right's and
	down's vectors, a ray at the screen's (x, y) in -1 to 1 along middle +
	x right + y down (lt/camera.glsl's camera_ray), and whether given (the
	objects' glows no pixel can show are left out: lt2_lamps) */
	float view[3][3];
	int view_on;
	int path_traced; /* use a fixture's scenario placement power where present */
	/* the effects' and contrails' glows (XGPU_LT_LIGHT_SOURCE_EFFECT records)
	left out (HALO_LT2_EFFECT_GLOWS=0: checking) */
	int effect_glows_off;
	/* (checking: HALO_LT2_LIGHTS_COPIES) each changing light made this many
	lights at its place (a hair apart), each with its share of its light:
	the same light in all, from many more lights than a frame has (0 or 1:
	none) */
	int copies;
	int cut, emitters_new;
	/* the BSP's still lights, every one whatever is in view
	(xgpu_vulkan_lt_still_set: count of them, NULL while the set is not
	whole), the set's number (counted up each time one is whole), and
	whether the stream sends such a set (a
	recording made before it does not: the list's still lights are then
	taken as they are drawn) */
	const struct xgpu_stream_lt_light *still_set;
	int still_set_count, still_set_version, still_set_sent;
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
	/* skip CPU grid binning (GPU compute builds the grid instead) */
	int skip_grid;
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
	/* exact light record, reach and luminance as last binned into the grid
	(for deadband checks and exact sphere/cone dirty-region culling) */
	float grid_t[8][4], grid_reach, grid_lum;
};

/* a list's run of the lists' buffer to upload: words first to first + count */
struct lt2_lights_words
{
	uint32_t first, count;
};

/* a frame's light as it is slotted (xgpu_vulkan_lt2_lights_grid.c's) */
struct lt2_frame_light;

struct lt2_lights
{
	/* the lights' image as the GPU has it after this frame's uploads: its
	rows (rows_capacity of them: the suns', still_capacity still lights',
	then from changing_row slot_capacity changing lights') */
	float (*rows)[LT2_LIGHT_TEXELS][4];
	int rows_capacity, slot_capacity, still_capacity, changing_row;
	int suns, top, still_count;
	struct lt2_lights_slot *slots;
	/* the still lights' ids (still_capacity of room) */
	uint32_t (*still_ids)[2];
	/* ids seen demoted this map (demoted_capacity, a power of two, open
	addressing, no more than three quarters full: it doubles; id[1] 0
	empty) */
	uint32_t (*demoted)[2];
	int demoted_count, demoted_capacity;
	/* this frame's changes for the bake */
	float changed[LT2_CHANGED_MOST][2][3];
	int changed_count, changed_read;
	/* the grid */
	uint32_t grid[LT2_GRID_HEIGHT][LT2_GRID_WIDTH][4];
	/* deduplication bitset for cells rebuilt this frame */
	uint64_t cell_done[LT2_GRID_CELLS / 64];
	int origin[3], origin_set;
	/* 1 if the changing-light grid needs a rebuild this frame (for GPU grid) */
	int grid_dirty;
	uint32_t serial, list_frame;
	int list_seen, path_traced;
	/* the BSP's still set's number the still set was last made from */
	int still_set_version;
	/* the last list's still lights not in the set yet for want of their gel
	(its texture not in the scene yet): the bake waits for them
	(xgpu_vulkan_lt2_lights_still_whole) */
	int still_waiting;
	/* rows of the grid this frame changed (low, high texel + 1; high 0 none) */
	uint16_t dirty[LT2_GRID_HEIGHT][2];
	/* the lights' rows this frame changed (low, high + 1) */
	int light_rows[2];
	/* the gel cubes' entries (their scene texture slots, 0 none) and when named */
	int range_said;
	/* the cells' lists (lists_capacity words; lists_top the words ever
	given out), each room's words free by its size's class (a power of two
	times LT2_LIST_LEAST: free[class] of them, free_capacity[class] room),
	the pages written this frame (LT2_LIST_PAGE words each), and whether the
	buffer grew (the whole uploaded) */
	uint32_t *lists, lists_capacity, lists_top, lists_used;
	uint32_t *free[32];
	int free_count[32], free_capacity[32];
	unsigned char *list_dirty;
	int lists_grown;
	/* the frame's work space (grown as needed): its lights, the gone slots,
	the boxes of cells to make, a cell's candidates and their strengths,
	the slots taken */
	struct lt2_frame_light *frame;
	int frame_capacity;
	int *gone;
	void *regions;
	int regions_capacity;
	int *cell_slots, *box_slots, *z_slots, *y_slots;
	void *fast_lights, *fast_z, *fast_y, *cell_entries;
	float *cell_strengths;
	unsigned char *taken;
	/* (this frame's counts: lights listed, cells made, the longest list; and
	the peaks since the map's start: lights, the longest list, the lists'
	words) */
	int changing, cells_made, longest;
	int peak_changing, peak_longest;
	uint32_t peak_words;
	/* the objects' glows taken this frame and the strongest one's power's
	luminance (E / pi units) */
	int lamps_taken;
	float lamps_strongest;
	/* the emitters whose glows were taken this frame (their owners and
	meshes; lamp_capacity room) */
	uint32_t *lamp_owners, *lamp_meshes;
	int lamp_owner_count, lamp_capacity;
	/* the glows' groups' work space (lt2_lamps) */
	void *lamp_groups;
	float *lamp_rank;
	int *lamp_chosen;
	/* scratch flags for matching input->list entries in PT mode */
	unsigned char *list_matched;
	uint32_t list_matched_cap;
	/* the whole grid uploaded (the image made again) */
	int all_dirty;
};

/* made empty (what it holds let go of first: a struct zeroed or reset before) */
void lt2_lights_reset(struct lt2_lights *lights);
/* what it holds let go of (reset again to use it) */
void lt2_lights_free(struct lt2_lights *lights);
/* the frame's lights from its inputs: rows, still set, changes, grid */
void lt2_lights_frame(struct lt2_lights *lights, const struct lt2_lights_input *input);
/* rebuild the CPU grid from current active slots (used when falling back from GPU grid) */
void lt2_lights_rebuild_cpu(struct lt2_lights *lights);
/* the grid's uploads this frame (count; at most most), then the dirty marks
cleared */
int lt2_lights_regions(struct lt2_lights *lights, struct lt2_lights_region *regions, int most);
/* the still set forgotten (a map let go of): its lights' boxes changed */
void lt2_lights_forget(struct lt2_lights *lights);
/* the lists' buffer's runs to upload this frame (count; at most most: past
it, the rest in the last), then the marks cleared; lists_grown: the whole
(0 to lists_top), cleared by the caller */
int lt2_lights_list_regions(struct lt2_lights *lights, struct lt2_lights_words *runs, int most);
/* a point's cell's light slots (count; at most most written), as
lt2_lights.glsl's lt2_lights_at reads them (tests) */
int lt2_lights_at(const struct lt2_lights *lights, const float p[3], int *slots, int most);

#endif
