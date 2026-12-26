/*
RASTERIZER_LIGHTS.C

symbols in this file:
00170840 0030:
	_screenshot_in_progress (0000)
00170870 0040:
	_lens_flare_parameters_get (0000)
001708B0 00f0:
	_lens_flare_occlusion_test_results_get (0000)
001709A0 0030:
	_rasterizer_lights_reset_for_new_map (0000)
001709D0 0130:
	_rasterizer_lights_begin_for_new_frame (0000)
00170B00 0010:
	_rasterizer_lights_begin (0000)
00170B10 0150:
	_rasterizer_light_submit (0000)
00170C60 0010:
	_rasterizer_lights_end (0000)
00170C70 0250:
	_lens_flare_evaluate_corona_rotation_function (0000)
00170EC0 0290:
	_rasterizer_lens_flare_submit (0000)
00171150 0190:
	_rasterizer_lens_flare_submit_for_cluster (0000)
001712E0 0190:
	_rasterizer_lens_flares_submit_occlusion_tests (0000)
00171470 08c0:
	_rasterizer_lens_flares_draw (0000)
0029E6A4 003f:
	??_C@_0DP@MMPMMAFC@lens_flare_index?$DO?$DN0?5?$CG?$CG?5lens_flar@ (0000)
0029E6E4 002e:
	??_C@_0CO@MGBADAON@c?3?2halo?2SOURCE?2rasterizer?2raster@ (0000)
0029E718 0063:
	??_C@_0GD@JPCGFHAO@lens_flare_parameters?9?$DOlight_ind@ (0000)
0029E780 0082:
	??_C@_0IC@IBFAKJOH@structure_lens_flare_index?$DO?$DN0?5?$CG?$CG@ (0000)
0029E804 0016:
	??_C@_0BG@JFBJFIEK@lens_flare_parameters?$AA@ (0000)
0029E81C 002e:
	??_C@_0CO@FCEOCGFK@?$CD?$CD?$CD?5ERROR?5too?5many?5lights?5submit@ (0000)
0029E84C 003f:
	??_C@_0DP@CJDDDBGK@parameters?9?$DOcolor?4blue?5?$DO?$DN0?40f?5?$CG?$CG@ (0000)
0029E88C 003f:
	??_C@_0DP@IFBCMKNP@parameters?9?$DOcolor?4green?$DO?$DN0?40f?5?$CG?$CG@ (0000)
0029E8CC 003d:
	??_C@_0DN@IFBOCEFD@parameters?9?$DOcolor?4red?5?$DO?$DN0?40f?5?$CG?$CG?5@ (0000)
0029E90C 003a:
	??_C@_0DK@NODNGFKL@?$CD?$CD?$CD?5ERROR?5unsupported?5lens?5flare@ (0000)
0029E948 0032:
	??_C@_0DC@BJJPKDMH@?$CD?$CD?$CD?5ERROR?5too?5many?5lens?5flares?5s@ (0000)
0029E980 004d:
	??_C@_0EN@OMGAKMEG@parameters?9?$DOlight_index?$DO?$DN0?5?$CG?$CG?5pa@ (0000)
0029E9D0 0065:
	??_C@_0GF@CKCJNIMD@structure_lens_flare_index?$DO?$DN0?5?$CG?$CG@ (0000)
0029EA38 005b:
	??_C@_0FL@ECFOOILG@parameters?9?$DOlens_flare_index?$DO?$DN0?5@ (0000)
0029EA98 006b:
	??_C@_0GL@HCLLBKGN@?$CIparameters?9?$DOcompressed_window_i@ (0000)
0029EB04 0017:
	??_C@_0BH@FDNIDAHL@parameters?9?$DOdefinition?$AA@ (0000)
0029EB1C 003c:
	??_C@_0DM@DJHNIOGP@?$CD?$CD?$CD?5ERROR?5unsupported?5lens?5flare@ (0000)
0029EB58 003b:
	??_C@_0DL@EPCOBKHO@animation_color?4blue?5?$DO?$DN0?40f?5?$CG?$CG?5a@ (0000)
0029EB94 003b:
	??_C@_0DL@CLPEFPIB@animation_color?4green?$DO?$DN0?40f?5?$CG?$CG?5a@ (0000)
0029EBD0 0039:
	??_C@_0DJ@NIJDHHFP@animation_color?4red?5?$DO?$DN0?40f?5?$CG?$CG?5an@ (0000)
0029EC0C 003b:
	??_C@_0DL@HIJLAENC@animation_color?4alpha?$DO?$DN0?40f?5?$CG?$CG?5a@ (0000)
0029EC48 0023:
	??_C@_0CD@LGKNCBJE@reflection?9?$DOanimation_period?$CB?$DN0?4@ (0000)
0029EC6C 0004:
	__real@42652ee1 (0000)
00466B80 51725:
	_bss_00466b80 (0000)
*/

/* ---------- headers */

#include "cseries.h"
#include "errors.h"
#include "bitmaps/bitmaps.h"
#include "interface/hud_draw.h"
#include "bitmaps/bitmap_color_conversion.h"
#include "math/periodic_functions.h"
#include "objects/widgets/widget_types.h"
#include "render.h"
#include "render/render_cameras_internal.h" /* port: render_frustum_sphere_visible */
#include "scenario/scenario.h"
#include <stdlib.h> /* port: getenv (rasterizer_lights_port_window) */
#include "tag_files/tag_groups.h"
#include "rasterizer_widgets.h"
#include "rasterizer.h"
#include "rasterizer_lights.h"
#include "rasterizer_geometry.h"
#include "rasterizer_geometry_compression.h"
#include "rasterizer_console_vars.h"
#include "objects/widgets/widget_types.h"
#include "main/main.h"
#include <xtl.h>
#include "rasterizer/xbox/rasterizer_xbox.h"
#include "main/main.h"
#include "view_fov.h" /* port: port/linux/game/view_fov.c */
#include "cache/cache_files.h" /* port: (rasterizer_lens_flares_port_enumerate) */

/* ---------- constants */

enum
{
	_rasterizer_target_render_primary = 0
};

enum
{
	_rasterizer_statistics_mode_none = 0,
	_rasterizer_statistics_mode_framerate,
	_rasterizer_statistics_mode_geometry
};

enum
{
	_lens_flare_first_person_weapon_flag = FLAG(7),
	_lens_flare_window_index_mask = ~_lens_flare_first_person_weapon_flag
};

enum
{
	_lens_flare_dynamic_light_flag = FLAG(15),
	_lens_flare_dynamic_light_index_mask = FLAG(15)-1
};

enum
{
	_lens_flare_corona_rotation_function_none = 0,
	_lens_flare_corona_rotation_function_eye_in_light_space,
	_lens_flare_corona_rotation_function_light_in_eye_space,
	_lens_flare_corona_rotation_function_eye_to_light_in_light_space,
	_lens_flare_corona_rotation_function_eye_to_light_in_eye_space,
	NUMBER_OF_LENS_FLARE_CORONA_ROTATION_FUNCTIONS
};

enum
{
	_lens_flare_occlusion_offset_direction_toward_viewer = 0,
	_lens_flare_occlusion_offset_direction_marker_forward,
	_lens_flare_occlusion_offset_direction_none,
	NUMBER_OF_LENS_FLARE_OCCLUSION_OFFSET_DIRECTIONS
};

enum
{
	_widget_type_internal_occlusion_test = 6
};

enum
{
	_lens_flare_reflection_scale_function_none = 0,
	_lens_flare_reflection_scale_function_light_direction,
	_lens_flare_reflection_scale_function_light_to_camera,
	_lens_flare_reflection_scale_function_camera_direction,
	NUMBER_OF_LENS_FLARE_REFLECTION_SCALE_FUNCTIONS
};

enum
{
	_lens_flare_reflection_rotate_from_center_of_screen_bit = 0,
	_lens_flare_reflection_radius_not_scaled_by_distance_bit,
	_lens_flare_reflection_radius_scaled_by_occlusion_bit,
	_lens_flare_reflection_zbuffer_bit,
	NUMBER_OF_LENS_FLARE_REFLECTION_FLAGS
};

enum
{
	_lens_flare_reflection_animation_color_interpolate_in_hsv_bit = 0,
	_lens_flare_reflection_animation_color_interpolate_along_farthest_hue_path_bit,
	NUMBER_OF_LENS_FLARE_REFLECTION_ANIMATION_FLAGS
};

enum
{
	_lens_flare_sun_bit = 0,
	NUMBER_OF_LENS_FLARE_DEFINITION_FLAGS
};

enum
{
	_periodic_function_one = 0,
	_periodic_function_zero
};

enum
{
	RASTERIZER_STENCIL_MODE_NONE = 0,
	RASTERIZER_STENCIL_MODE_REJECT = 2
};

/* ---------- macros */

#define LENS_FLARE_LIGHT_COLOR_ALPHA(color) ((color)>>24)
#define LENS_FLARE_LIGHT_COLOR_ALPHA_MASK 0xff000000

#define LENS_FLARE_DEFINITION_TAG 'lens'
#define lens_flare_definition_get(index) ((struct lens_flare_definition *)tag_get(LENS_FLARE_DEFINITION_TAG, (index)))

/* ---------- structures */

struct lens_flare_definition
{
	real falloff_angle;
	real cutoff_angle;
	real runtime_cosine_falloff_angle;
	real runtime_cosine_cutoff_angle;
	real occlusion_radius;
	short occlusion_offset_direction;
	word pad16;
	real near_fade_distance;
	real far_fade_distance;
	struct tag_reference primary_map;
	word flags;
	word pad32;
	byte reserved34[0x4C];
	short corona_rotation_function;
	word pad82;
	real corona_rotation_function_scale;
	byte reserved88[0x18];
	real_vector2d corona_radius_scale;
	byte reservedA8[0x1C];
	struct tag_block reflections;
	byte reservedD0[0x20];
};

struct lens_flare_reflection
{
	word flags;
	short type;
	short bitmap_index;
	word pad06;
	byte reserved08[0x14];
	real offset;
	real rotation_offset;
	byte reserved24[0x4];
	real radius_lower_bounds;
	real radius_upper_bounds;
	short radius_scale_function;
	word pad32;
	real brightness_lower_bounds;
	real brightness_upper_bounds;
	short brightness_scale_function;
	word pad3E;
	real_argb_color tint_color;
	real_argb_color animation_color_lower_bound;
	real_argb_color animation_color_upper_bound;
	word animation_flags;
	short animation_function;
	real animation_period;
	real animation_phase;
	byte reserved7C[0x4];
};

typedef char verify_lens_flare_definition_size[
	sizeof(struct lens_flare_definition) == 0xF0 ? 1 : -1];
typedef char verify_lens_flare_reflection_size[
	sizeof(struct lens_flare_reflection) == 0x80 ? 1 : -1];

struct structure_bsp
{
	byte reserved000[0x11C];
	struct tag_block lens_flares;
	struct tag_block lens_flare_markers;
	struct tag_block clusters;
};

struct structure_cluster
{
	byte reserved00[0x40];
	word first_lens_flare_marker_index;
	word lens_flare_marker_count;
	byte reserved44[0x24];
};

struct structure_lens_flare
{
	struct tag_reference lens_flare;
};

struct structure_lens_flare_marker
{
	real_point3d position;
	char i_direction;
	char j_direction;
	char k_direction;
	byte lens_flare_index;
};

struct lens_flare_occlusion_test_results
{
	short light_identifier;
	byte data[MAXIMUM_LENS_FLARES_PER_LIGHT][MAXIMUM_WINDOWS];
};

struct rasterizer_lens_flare_submit_parameters
{
	struct lens_flare_definition *definition;
	real_point3d position;
	unsigned long compressed_direction;
	unsigned long compressed_up;
	unsigned long compressed_light_color;
	short light_identifier;
	short light_index;
	short lens_flare_index;
	byte compressed_window_index;
	byte compressed_light_scale;
	long internal__occlusion_pixels;
};

typedef char verify_structure_cluster_size[
	sizeof(struct structure_cluster) == 0x68 ? 1 : -1];
typedef char verify_structure_cluster_lens_flare_marker_count_offset[
	offsetof(
		struct structure_cluster,
		lens_flare_marker_count) == 0x42 ? 1 : -1];
typedef char verify_structure_lens_flare_marker_size[
	sizeof(struct structure_lens_flare_marker) == 0x10 ? 1 : -1];
typedef char verify_lens_flare_definition_far_fade_distance_offset[
	offsetof(
		struct lens_flare_definition,
		far_fade_distance) == 0x1C ? 1 : -1];
typedef char verify_rasterizer_light_submit_parameters_size[
	sizeof(struct rasterizer_light_submit_parameters) == 0x38 ? 1 : -1];
typedef char verify_rasterizer_lights_frame_statistics_dynamic_light_count_offset[
	offsetof(
		struct rasterizer_frame_statistics_globals,
		dynamic_light_count) == 0x148 ? 1 : -1];
typedef char verify_rasterizer_lights_frame_statistics_lens_flare_count_offset[
	offsetof(
		struct rasterizer_frame_statistics_globals,
		lens_flare_count) == 0x14C ? 1 : -1];

/* ---------- prototypes */

static boolean screenshot_in_progress(
	void);
static struct rasterizer_lens_flare_submit_parameters *lens_flare_parameters_get(
	short lens_flare_index);
static byte *lens_flare_occlusion_test_results_get(
	struct rasterizer_lens_flare_submit_parameters *lens_flare_parameters);
static real *lens_flare_occlusion_smooth_get(
	struct rasterizer_lens_flare_submit_parameters *lens_flare_parameters);
static real lens_flare_evaluate_corona_rotation_function(
	short corona_rotation_function,
	struct rasterizer_lens_flare_submit_parameters const *lens_flare_parameters);
static void lens_flare_data_error(
	char const *problem);

/* ---------- globals */

static struct lens_flare_occlusion_test_results local_lens_flare_occlusion_test_results[MAXIMUM_LIGHTS_PER_MAP] = {0};
static byte local_lens_flare_occlusion_test_results2[MAXIMUM_LENS_FLARE_MARKERS_PER_STRUCTURE+MAXIMUM_QUEUED_LENS_FLARES][MAXIMUM_WINDOWS];
/* port: floating-point smoothed [0, 1] visibility parallel to the byte arrays above */
static real local_lens_flare_occlusion_smooth[MAXIMUM_LIGHTS_PER_MAP][MAXIMUM_LENS_FLARES_PER_LIGHT][MAXIMUM_WINDOWS];
static real local_lens_flare_occlusion_smooth2[MAXIMUM_LENS_FLARE_MARKERS_PER_STRUCTURE+MAXIMUM_QUEUED_LENS_FLARES][MAXIMUM_WINDOWS];
static struct rasterizer_lens_flare_submit_parameters local_lens_flare_parameters[MAXIMUM_LENS_FLARES_PER_FRAME] = {0};
static long local_lens_flare_count = 0;

/* port: each lens flare's visibility test in a slot of its own.

The Xbox read a flare's test back at the start of the next frame, waiting
for it, from the slot of the flare's index in the frame's list: the list
read was the one tested, so the index named the same flare. Here a slot's
count reaches the game frames after its test (the GPU's, xgpu_backend.h:
three with Vulkan), and by then the list's index was often another flare's
(a flare come into view or gone out of it, the clusters seen in another
order, a light ranked elsewhere): a flare in the open read another's 0 and
went out, one behind a wall read another's count and shone through it,
for as many frames (issue 526: door lights, a vehicle's, a weapon's, every
light's flare).

So a flare (its storage, lens_flare_occlusion_test_results_get, its light's
identifier, its window, and whether it is tested in the first-person
weapon's view) is given a slot it keeps while it is tested, and its count
is taken only once it is of a test of its own in the slot (the tests'
numbers, d3d8_visibility_test_number): until then it is left as it was.
The count is divided by the pixels of that test, not this frame's. */
enum
{
	/* the slots: all but 0xfff, the transparent geometry's counter
	(rasterizer_xbox_transparent_geometry.c) */
	LENS_FLARE_TEST_SLOTS = 0xfff,
	LENS_FLARE_TEST_BUCKETS = 4096,
	/* the latest tests of a slot whose pixels are kept, for the test a
	count is of (counts come back within a few frames) */
	LENS_FLARE_TEST_HISTORY = 8,
	/* the frames a slot not tested stays its flare's (one out of view a
	moment comes back to its own) before another may be given it */
	LENS_FLARE_TEST_IDLE_FRAMES = 30
};

struct lens_flare_test_slot
{
	boolean owned;
	short identifier;
	long key;
	/* the next slot of its bucket, plus one (0: none) */
	short next;
	/* the frame it was last given out in */
	unsigned long frame;
	/* its flare's first test in it (0: none yet) */
	unsigned long first_test;
	unsigned long tests[LENS_FLARE_TEST_HISTORY];
	long pixels[LENS_FLARE_TEST_HISTORY];
};

static struct lens_flare_test_slot lens_flare_test_slots[LENS_FLARE_TEST_SLOTS];
/* each bucket's first slot, plus one (0: none) */
static short lens_flare_test_buckets[LENS_FLARE_TEST_BUCKETS];
static short lens_flare_test_cursor = 0;
static unsigned long lens_flare_test_frame = 0;
/* the frame's flares' slots (NONE: none) and tests' numbers (0: none) */
static short local_lens_flare_test_slots[MAXIMUM_LENS_FLARES_PER_FRAME];
static unsigned long local_lens_flare_tests[MAXIMUM_LENS_FLARES_PER_FRAME];
/* the part of the frame's flares' tests' pixels that they can count (1
where untested: rasterizer_widget_port_occlusion_test_on_screen) */
static real local_lens_flare_test_on_screen[MAXIMUM_LENS_FLARES_PER_FRAME];
extern short global_screenshot_count;
#ifdef HALO_VR
/* port: the flares of the frame not tested, drawn as wholly visible (the VR
mode's first-person weapon's: rasterizer_lens_flares_submit_occlusion_tests) */
static boolean local_lens_flare_untested[MAXIMUM_LENS_FLARES_PER_FRAME];
/* port/linux/game/vr_render.c's */
boolean vr_render_eye_pass(void);
#endif
/* port: the part of the lens flares rasterizer_lens_flares_draw draws
(rasterizer_lens_flares_port_draw: all of them, outside it) */
static short lens_flares_port_part = RASTERIZER_LENS_FLARES_PORT_ALL;

/* ---------- private code */

/* port: a map's BSP lens flare marker past what the BSP has; said once */
static void lens_flare_data_error(
	char const *problem)
{
	static boolean reported= FALSE;

	if (!reported)
	{
		error(_error_silent, "### ERROR a BSP lens flare marker has a bad %s index; it is skipped", problem);
		reported= TRUE;
	}

	return;
}

static boolean screenshot_in_progress(
	void)
{
	return global_screenshot_count>1 || (global_screenshot_count==1 && global_screenshot_size>1);
}

/* port: a flare's test, as the slots know it (above): where its occlusion
result is kept, its window and whether it is tested in the first-person
weapon's view (its light's identifier aside) */
static long lens_flare_test_key(
	struct rasterizer_lens_flare_submit_parameters const *parameters)
{
	long window = parameters->compressed_window_index & _lens_flare_window_index_mask;
	long first_person = (parameters->compressed_window_index & _lens_flare_first_person_weapon_flag) != 0;
	long location;

	if (parameters->light_index & _lens_flare_dynamic_light_flag)
	{
		location = ((((long)parameters->light_index & _lens_flare_dynamic_light_index_mask) << 16) |
			(unsigned short)parameters->lens_flare_index) * 2 + 1;
	}
	else
	{
		location = ((long)parameters->light_index * MAXIMUM_LENS_FLARES_PER_LIGHT + parameters->lens_flare_index) * 2;
	}

	return (location * MAXIMUM_WINDOWS + window) * 2 + first_person;
}

static long lens_flare_test_bucket(
	long key)
{
	return (long)((((unsigned long)key * 2654435761UL) & 0xffffffffUL) >> 20) & (LENS_FLARE_TEST_BUCKETS - 1);
}

/* port: the flare's slot, given it if it has none: in turn, one not given
out for LENS_FLARE_TEST_IDLE_FRAMES, or failing that any not given out
this frame */
static short lens_flare_test_slot_take(
	long key,
	short identifier,
	unsigned long frame)
{
	long bucket = lens_flare_test_bucket(key);
	short slot_index = NONE;
	short index;
	short pass;
	struct lens_flare_test_slot *slot;

	for (index = lens_flare_test_buckets[bucket]; index; index = lens_flare_test_slots[index - 1].next)
	{
		slot = &lens_flare_test_slots[index - 1];
		if (slot->key == key && slot->identifier == identifier)
		{
			slot->frame = frame;
			return (short)(index - 1);
		}
	}

	for (pass = 0; pass < 2 && slot_index == NONE; pass++)
	{
		for (index = 0; index < LENS_FLARE_TEST_SLOTS; index++)
		{
			short candidate = lens_flare_test_cursor;

			lens_flare_test_cursor = (short)((lens_flare_test_cursor + 1) % LENS_FLARE_TEST_SLOTS);
			slot = &lens_flare_test_slots[candidate];
			if (!slot->owned || (pass == 0 ? frame - slot->frame > LENS_FLARE_TEST_IDLE_FRAMES : slot->frame != frame))
			{
				slot_index = candidate;
				break;
			}
		}
	}
	if (slot_index == NONE)
		return NONE;

	slot = &lens_flare_test_slots[slot_index];
	if (slot->owned)
	{
		short *link = &lens_flare_test_buckets[lens_flare_test_bucket(slot->key)];

		while (*link && *link != slot_index + 1)
			link = &lens_flare_test_slots[*link - 1].next;
		if (*link)
			*link = slot->next;
	}
	memset(slot, 0, sizeof(*slot));
	slot->owned = TRUE;
	slot->key = key;
	slot->identifier = identifier;
	slot->frame = frame;
	slot->next = lens_flare_test_buckets[bucket];
	lens_flare_test_buckets[bucket] = (short)(slot_index + 1);

	return slot_index;
}

/* port: a test of the slot's flare made (test: its number; 0, none: the
device made none), of so many pixels */
static void lens_flare_test_slot_tested(
	short slot_index,
	unsigned long test,
	long pixels)
{
	struct lens_flare_test_slot *slot = &lens_flare_test_slots[slot_index];

	if (test)
	{
		if (!slot->first_test)
			slot->first_test = test;
		slot->tests[test % LENS_FLARE_TEST_HISTORY] = test;
		slot->pixels[test % LENS_FLARE_TEST_HISTORY] = pixels;
	}

	return;
}

/* port: the slot's count, if it is of a test of the slot's flare (FALSE:
none of its own has come back), and the pixels of that test where they are
kept (occlusion_pixels left as it is otherwise) */
static boolean lens_flare_test_slot_count(
	short slot_index,
	long *visible_pixels,
	long *occlusion_pixels)
{
	struct lens_flare_test_slot *slot = &lens_flare_test_slots[slot_index];
	unsigned long test;
	long count = rasterizer_widget_port_occlusion_test_count(slot_index, &test);

	/* (the numbers wrap: a test at or after the flare's first) */
	if (!slot->first_test || !test || (((test - slot->first_test) & 0xffffffffUL) & 0x80000000UL))
		return FALSE;
	*visible_pixels = count;
	if (slot->tests[test % LENS_FLARE_TEST_HISTORY] == test && slot->pixels[test % LENS_FLARE_TEST_HISTORY] > 0)
		*occlusion_pixels = slot->pixels[test % LENS_FLARE_TEST_HISTORY];

	return TRUE;
}

static struct rasterizer_lens_flare_submit_parameters *lens_flare_parameters_get(
	short lens_flare_index)
{
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
		67,
		lens_flare_index>=0 && lens_flare_index<local_lens_flare_count);

	return &local_lens_flare_parameters[lens_flare_index];
}

static byte *lens_flare_occlusion_test_results_get(
	struct rasterizer_lens_flare_submit_parameters *lens_flare_parameters)
{
	word light_index;

	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
		76,
		lens_flare_parameters);

	light_index= lens_flare_parameters->light_index;

	if (light_index & _lens_flare_dynamic_light_flag)
	{
		long window_index= lens_flare_parameters->compressed_window_index & _lens_flare_window_index_mask;
		long structure_lens_flare_index= ((light_index & _lens_flare_dynamic_light_index_mask)<<16) |
			lens_flare_parameters->lens_flare_index;

		match_assert(
			"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
			87,
			window_index>=0 && window_index<MAXIMUM_WINDOWS);
		match_assert(
			"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
			88,
			structure_lens_flare_index>=0 && structure_lens_flare_index<(MAXIMUM_LENS_FLARE_MARKERS_PER_STRUCTURE+MAXIMUM_QUEUED_LENS_FLARES));

		return &local_lens_flare_occlusion_test_results2[structure_lens_flare_index][window_index];
	}

	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
		94,
		lens_flare_parameters->light_index>=0 && lens_flare_parameters->light_index<MAXIMUM_LIGHTS_PER_MAP);

	return &local_lens_flare_occlusion_test_results[lens_flare_parameters->light_index].
		data[lens_flare_parameters->lens_flare_index]
		[lens_flare_parameters->compressed_window_index & _lens_flare_window_index_mask];
}

static real *lens_flare_occlusion_smooth_get(
	struct rasterizer_lens_flare_submit_parameters *lens_flare_parameters)
{
	word light_index;

	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
		76,
		lens_flare_parameters);

	light_index = lens_flare_parameters->light_index;

	if (light_index & _lens_flare_dynamic_light_flag)
	{
		long window_index = lens_flare_parameters->compressed_window_index & _lens_flare_window_index_mask;
		long structure_lens_flare_index = ((light_index & _lens_flare_dynamic_light_index_mask)<<16) |
			lens_flare_parameters->lens_flare_index;

		return &local_lens_flare_occlusion_smooth2[structure_lens_flare_index][window_index];
	}

	return &local_lens_flare_occlusion_smooth[lens_flare_parameters->light_index]
		[lens_flare_parameters->lens_flare_index]
		[lens_flare_parameters->compressed_window_index & _lens_flare_window_index_mask];
}

static real lens_flare_evaluate_corona_rotation_function(
	short corona_rotation_function,
	struct rasterizer_lens_flare_submit_parameters const *lens_flare_parameters)
{
	real cosine = 1.0f;
	real sine = 0.0f;
	real rotation = 0.0f;
	real_vector3d direction;
	real_vector3d offset;

#line 118 "c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c"
	assert(lens_flare_parameters);

	direction = uncompress_int32_to_real_vector3d(lens_flare_parameters->compressed_direction);

	switch (corona_rotation_function)
	{
		case _lens_flare_corona_rotation_function_none:
			break;

		case _lens_flare_corona_rotation_function_eye_in_light_space:
		{
			real_vector3d plane;

			cross_product3d(&direction, &global_window_parameters.frustum.view_to_world.forward, &plane);
			cross_product3d(&plane, &direction, &plane);
			offset.i = global_window_parameters.camera.forward.i;
			offset.j = global_window_parameters.camera.forward.j;
			offset.k = global_window_parameters.camera.forward.k;
			sine = dot_product3d(&plane, &offset);
			cosine = -dot_product3d(&direction, &offset);
			break;
		}

		case _lens_flare_corona_rotation_function_light_in_eye_space:
			offset.i = -direction.i;
			offset.j = -direction.j;
			offset.k = -direction.k;
			sine = dot_product3d(&global_window_parameters.frustum.view_to_world.forward, &offset);
			cosine = -dot_product3d(&global_window_parameters.frustum.view_to_world.up, &offset);
			break;

		case _lens_flare_corona_rotation_function_eye_to_light_in_light_space:
		{
			real_vector3d plane;

			cross_product3d(&direction, &global_window_parameters.frustum.view_to_world.forward, &plane);
			cross_product3d(&plane, &direction, &plane);
			vector_from_points3d(
				&global_window_parameters.camera.position,
				&lens_flare_parameters->position,
				&offset);
			sine = dot_product3d(&plane, &offset);
			cosine = -dot_product3d(&direction, &offset);
			break;
		}

		case _lens_flare_corona_rotation_function_eye_to_light_in_eye_space:
			vector_from_points3d(
				&global_window_parameters.camera.position,
				&lens_flare_parameters->position,
				&offset);
			sine = dot_product3d(&global_window_parameters.frustum.view_to_world.forward, &offset);
			cosine = -dot_product3d(&global_window_parameters.frustum.view_to_world.up, &offset);
			break;

		default:
#line 151 "c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c"
			vassert(FALSE, "### ERROR unsupported lens flare corona rotation function");
			break;
	}

	if (corona_rotation_function != _lens_flare_corona_rotation_function_none && sine != 0.0f)
	{
		rotation = (real)atan2(sine, cosine)*(1.0f/(2.0f*_pi));
	}

	return rotation;
}

/* ---------- public code */

void rasterizer_lights_reset_for_new_map(
	void)
{
	memset(
		local_lens_flare_occlusion_test_results,
		0,
		sizeof(local_lens_flare_occlusion_test_results));
	memset(local_lens_flare_occlusion_test_results2, 0, sizeof(local_lens_flare_occlusion_test_results2));
	memset(local_lens_flare_occlusion_smooth, 0, sizeof(local_lens_flare_occlusion_smooth));
	memset(local_lens_flare_occlusion_smooth2, 0, sizeof(local_lens_flare_occlusion_smooth2));
	local_lens_flare_count = 0;
	/* port: (the slots: a new map's flares are other flares) */
	memset(lens_flare_test_slots, 0, sizeof(lens_flare_test_slots));
	memset(lens_flare_test_buckets, 0, sizeof(lens_flare_test_buckets));
	lens_flare_test_cursor = 0;

	return;
}

/* port: how bright a lens flare draws at a light's scale (its reflections'
brightness between their bounds by the scale, as rasterizer_lens_flares_draw
has it), of the brightest it draws at any scale: 0 for a flare that is out
there (an empty Ghost's), 1 for one as bright at every scale (a plasma
rifle's) or of no known brightness. The enhanced dynamic lights light a
lens-flare-only light as brightly as its flare draws (object_lights.c) */
real rasterizer_lens_flare_port_brightness(
	long lens_flare_index,
	real light_scale)
{
	struct lens_flare_definition *definition;
	real brightness = 0.0f;
	real brightest = 0.0f;
	long reflection_index;

	if (lens_flare_index == NONE)
		return 1.0f;
	definition = lens_flare_definition_get(lens_flare_index);
	light_scale = PIN(light_scale, 0.0f, 1.0f);
	for (reflection_index = 0; reflection_index < definition->reflections.count; reflection_index++)
	{
		struct lens_flare_reflection const *reflection = TAG_BLOCK_GET_ELEMENT(
			&definition->reflections,
			reflection_index,
			struct lens_flare_reflection);
		real lower = reflection->brightness_lower_bounds;
		real upper = reflection->brightness_upper_bounds;
		real drawn = lower + (upper - lower) * light_scale;

		if (drawn > brightness)
			brightness = drawn;
		if (lower > brightest)
			brightest = lower;
		if (upper > brightest)
			brightest = upper;
	}
	if (!(brightest > 0.0f))
		return 1.0f;
	return PIN(brightness / brightest, 0.0f, 1.0f);
}

/* port: the color a lens flare draws in at a light's color and scale, as
rasterizer_lens_flares_draw has it: a reflection of no tint in the light's
color, a tinted one in its tint (at the light's strength, its brightest
component), the reflections mixed by how bright each draws at the scale.
The enhanced dynamic lights light a lens-flare-only light in it
(object_lights.c): the Banshee's cockpit light is white in its tag, and its
flare, tinted, draws purple (#1856) */
void rasterizer_lens_flare_port_color(
	long lens_flare_index,
	real light_scale,
	real_rgb_color *color)
{
	struct lens_flare_definition *definition;
	real strength = MAX(color->red, MAX(color->green, color->blue));
	real_rgb_color mixed = { 0.0f, 0.0f, 0.0f };
	real total = 0.0f;
	long reflection_index;

	if (lens_flare_index == NONE)
		return;
	definition = lens_flare_definition_get(lens_flare_index);
	light_scale = PIN(light_scale, 0.0f, 1.0f);
	for (reflection_index = 0; reflection_index < definition->reflections.count; reflection_index++)
	{
		struct lens_flare_reflection const *reflection = TAG_BLOCK_GET_ELEMENT(
			&definition->reflections,
			reflection_index,
			struct lens_flare_reflection);
		real drawn = reflection->brightness_lower_bounds +
			(reflection->brightness_upper_bounds - reflection->brightness_lower_bounds) * light_scale;
		boolean tinted = reflection->tint_color.alpha != 0.0f || reflection->tint_color.red != 0.0f ||
			reflection->tint_color.green != 0.0f || reflection->tint_color.blue != 0.0f;

		if (!(drawn > 0.0f))
			continue;
		mixed.red += drawn * (tinted ? PIN(reflection->tint_color.red, 0.0f, 1.0f) * strength : color->red);
		mixed.green += drawn * (tinted ? PIN(reflection->tint_color.green, 0.0f, 1.0f) * strength : color->green);
		mixed.blue += drawn * (tinted ? PIN(reflection->tint_color.blue, 0.0f, 1.0f) * strength : color->blue);
		total += drawn;
	}
	if (total > 0.0f)
	{
		color->red = mixed.red / total;
		color->green = mixed.green / total;
		color->blue = mixed.blue / total;
	}
}

/* port: how much of a flare's light is seen, 0 to 1: its occlusion tests'
result (which its reflections are drawn by, rasterizer_lens_flares_draw),
of the part of its test that could be counted. A test drawn counts only
its pixels on the screen, so a light at the screen's edge is as seen as
the part of it on the screen is, not taken as half hidden */
real rasterizer_lens_flare_port_visibility(
	struct rasterizer_lens_flare_submit_parameters const *flare)
{
	long lens_flare_index = (long)(flare - local_lens_flare_parameters);
	real visibility = *lens_flare_occlusion_smooth_get(
		(struct rasterizer_lens_flare_submit_parameters *)flare);
	real on_screen;

	if (lens_flare_index < 0 || lens_flare_index >= local_lens_flare_count)
		return visibility;
	on_screen = local_lens_flare_test_on_screen[lens_flare_index];
	return on_screen > 0.0f ? MIN(1.0f, visibility/on_screen) : 0.0f;
}

void rasterizer_lens_flare_submit(
	struct rasterizer_lens_flare_submit_parameters const *parameters)
{
	static boolean warned = FALSE;

	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
		266,
		parameters);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
		267,
		parameters->definition);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
		268,
		(parameters->compressed_window_index&_lens_flare_window_index_mask)==global_window_parameters.window_index);

	/* port: not the first-person weapon's with it hidden (view_fov.c) */
	if (!viewmodel_draws_geometry((parameters->compressed_window_index & _lens_flare_first_person_weapon_flag) != 0))
		return;
	if (rasterizer_debug_options.draw_lens_flares && !screenshot_in_progress() &&
		global_window_parameters.rasterizer_target==_rasterizer_target_render_primary)
	{
		if (local_lens_flare_count<MAXIMUM_LENS_FLARES_PER_FRAME)
		{
			real_vector3d camera_offset;
			real camera_distance;

			vector_from_points3d(
				&global_window_parameters.camera.position,
				&parameters->position,
				&camera_offset);
			camera_distance= dot_product3d(&global_window_parameters.camera.forward, &camera_offset);

			/* port: none out of view either (behind the camera, off the
			screen): its occlusion test would count no pixels, so it would not
			be drawn, and a level of many lights (Halo PC's maps) tested
			hundreds a frame, each a draw of its own (the sphere takes in the
			test's offset point and size, rasterizer_lens_flares_submit_occlusion_tests).
			Not the first-person weapon's: it is drawn at the weapon's own
			projection (display.viewmodel_fov, view_fov.c), not this frustum's */
			if ((parameters->definition->far_fade_distance==0.0f ||
				camera_distance<parameters->definition->far_fade_distance) &&
				(parameters->compressed_light_color&LENS_FLARE_LIGHT_COLOR_ALPHA_MASK)>0 &&
				((parameters->compressed_window_index&_lens_flare_first_person_weapon_flag) ||
				render_frustum_sphere_visible(&global_window_parameters.frustum, &parameters->position,
					3.0f * parameters->definition->occlusion_radius)))
			{
				struct rasterizer_lens_flare_submit_parameters *lens_flare_parameters=
					lens_flare_parameters_get((short)local_lens_flare_count++);

				memcpy(lens_flare_parameters, parameters, sizeof(*lens_flare_parameters));
				/* port: (no test yet: rasterizer_lens_flares_submit_occlusion_tests) */
				local_lens_flare_test_slots[local_lens_flare_count-1]= NONE;
				local_lens_flare_tests[local_lens_flare_count-1]= 0;
				local_lens_flare_test_on_screen[local_lens_flare_count-1]= 1.0f;
#ifdef HALO_VR
				local_lens_flare_untested[local_lens_flare_count-1]= FALSE;
#endif

				if (parameters->light_identifier==NONE)
				{
					if (parameters->light_index==NONE)
					{
						lens_flare_parameters->light_index= _lens_flare_dynamic_light_flag;

						match_assert(
							"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
							310,
							parameters->lens_flare_index>=0 && parameters->lens_flare_index<MAXIMUM_QUEUED_LENS_FLARES);
					}
					else
					{
						long structure_lens_flare_index= (parameters->light_index<<16)|parameters->lens_flare_index;

						match_assert(
							"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
							321,
							structure_lens_flare_index>=0 && structure_lens_flare_index<MAXIMUM_LENS_FLARE_MARKERS_PER_STRUCTURE);

						lens_flare_parameters->lens_flare_index= (short)(structure_lens_flare_index+MAXIMUM_QUEUED_LENS_FLARES);
						lens_flare_parameters->light_index= (short)((structure_lens_flare_index>>16)|(short)_lens_flare_dynamic_light_flag);
					}
				}
				else
				{
					struct lens_flare_occlusion_test_results *occlusion_test_results=
						&local_lens_flare_occlusion_test_results[lens_flare_parameters->light_index];

					match_assert(
						"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
						338,
						parameters->light_index>=0 && parameters->light_index<MAXIMUM_LIGHTS_PER_MAP);

					if (parameters->light_identifier!=occlusion_test_results->light_identifier)
					{
						memset(occlusion_test_results->data, 0, sizeof(occlusion_test_results->data));
						memset(
							local_lens_flare_occlusion_smooth[lens_flare_parameters->light_index],
							0,
							sizeof(local_lens_flare_occlusion_smooth[lens_flare_parameters->light_index]));
						occlusion_test_results->light_identifier= lens_flare_parameters->light_identifier;
					}
				}

				if (rasterizer_debug_options.statistics_mode==_rasterizer_statistics_mode_geometry)
				{
					rasterizer_frame_statistics.lens_flare_count++;
				}
			}
		}
		else
		{
			if (!warned)
			{
				error(2, "### ERROR too many lens flares submitted to frame");
				warned= TRUE;
			}
		}
	}

	return;
}

void rasterizer_lights_begin_for_new_frame(
	void)
{
	rasterizer_profile_begin(_rasterizer_profile_lens_flare_occlusion_query);

	if (rasterizer_debug_options.draw_lens_flares && !screenshot_in_progress())
	{
		short lens_flare_index;

		for (lens_flare_index= 0; lens_flare_index<local_lens_flare_count; lens_flare_index++)
		{
			struct rasterizer_lens_flare_submit_parameters *lens_flare_parameters= lens_flare_parameters_get(lens_flare_index);
			byte *occlusion_test_result= lens_flare_occlusion_test_results_get(lens_flare_parameters);
			byte latest_visibility;
			boolean counted= TRUE;

#ifdef HALO_VR
			/* port: (not tested: rasterizer_lens_flares_submit_occlusion_tests) */
			if (local_lens_flare_untested[lens_flare_index])
			{
				latest_visibility= 255;
				local_lens_flare_untested[lens_flare_index]= FALSE;
			}
			else
#endif
			if (lens_flare_parameters->internal__occlusion_pixels>0)
			{
				long visible_pixels= 0;
				long occlusion_pixels= lens_flare_parameters->internal__occlusion_pixels;
				short slot= local_lens_flare_test_slots[lens_flare_index];

				/* port: the count of the flare's own slot, once it is of the
				flare's own test (frames late: until then its visibility is
				left as it was); of a test the device did not number (no
				renderer; the tests turned off, which count 1) the slot's
				count as it is */
				if (slot==NONE)
				{
					counted= FALSE;
				}
				else if (local_lens_flare_tests[lens_flare_index])
				{
					counted= lens_flare_test_slot_count(slot, &visible_pixels, &occlusion_pixels);
				}
				else
				{
					visible_pixels= rasterizer_widget_get_occlusion_test_result(slot);
				}
				latest_visibility= counted ?
					(byte)MIN(255, (255*visible_pixels + (occlusion_pixels>>1))/occlusion_pixels) :
					0;
			}
			else
			{
				latest_visibility= 0;
			}

			if (!counted)
			{
				/* port: (left as it was) */
			}
			else
			{
				/* port: frame-rate-independent exponential smoothing for all
				transitions (including fade-out to 0) so flares never snap off
				abruptly behind thin geometry */
				real *smooth = lens_flare_occlusion_smooth_get(lens_flare_parameters);
				real target = (real)latest_visibility * (1.0f / 255.0f);
				real dt = main_get_seconds_elapsed();
				real tau = target > *smooth ? 0.065f : 0.055f;
				real alpha;
				real next_visibility;

				if (dt < 0.0f)
				{
					dt = 0.0f;
				}
				alpha = 1.0f - (real)exp((double)(-dt / tau));
				next_visibility = *smooth + (target - *smooth) * alpha;
				if (target == 0.0f && next_visibility < 1.0e-3f)
				{
					next_visibility = 0.0f;
				}
				else if (target == 1.0f && next_visibility > 1.0f - 1.0e-3f)
				{
					next_visibility = 1.0f;
				}
				*smooth = PIN(next_visibility, 0.0f, 1.0f);
				*occlusion_test_result = (byte)PIN((long)(*smooth * 255.0f + 0.5f), 0, 255);
			}
		}

		local_lens_flare_count= 0;
	}
	/* port: (the slots' frames) */
	lens_flare_test_frame++;

	rasterizer_profile_end(_rasterizer_profile_lens_flare_occlusion_query);

	return;
}

void rasterizer_lights_begin(
	void)
{
	rasterizer_lights.light_count = 0;

	return;
}

/* port: the window's room for lights: MAXIMUM_LIGHTS_PER_WINDOW, or fewer
with HALO_LIGHTS_WINDOW=N (checking: classic draws N, and the ray-traced
lighting, which is not held to the window, every light still:
port/linux/game/dynamic_lights.c's dynamic_lights_beyond) */
long rasterizer_lights_port_window(
	void)
{
	static long window = -1;

	if (window < 0)
	{
		char const *given = getenv("HALO_LIGHTS_WINDOW");

		window = given && atol(given) > 0 && atol(given) < MAXIMUM_LIGHTS_PER_WINDOW ? atol(given) :
			MAXIMUM_LIGHTS_PER_WINDOW;
	}
	return window;
}

long rasterizer_light_submit(
	struct rasterizer_light_submit_parameters const *parameters)
{
	long light_index= NONE;

	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
		240,
		parameters);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
		241,
		parameters->color.red >=0.0f && parameters->color.red <=1.0f);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
		242,
		parameters->color.green>=0.0f && parameters->color.green<=1.0f);
	match_assert(
		"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
		243,
		parameters->color.blue >=0.0f && parameters->color.blue <=1.0f);

	/* port: no light whose place, direction, reach or colour is not a number (or
	is infinite) is drawn: the passes over the level and the models would draw
	what it reaches with that colour, and its reach and place size them
	(lights_preprocess_scene's 0/0 of a light of no transition was one) */
	if (!valid_real(parameters->radius) ||
		!valid_real(parameters->position.x) || !valid_real(parameters->position.y) || !valid_real(parameters->position.z) ||
		!valid_real(parameters->forward.i) || !valid_real(parameters->forward.j) || !valid_real(parameters->forward.k) ||
		!valid_real(parameters->up.i) || !valid_real(parameters->up.j) || !valid_real(parameters->up.k) ||
		!valid_real(parameters->color.red) || !valid_real(parameters->color.green) || !valid_real(parameters->color.blue))
	{
		static long refused_invalid;

		if (refused_invalid++ % 1000 == 0)
			error(2, "### ERROR a light not a number submitted to window (%ld refused so far)", refused_invalid);
		return NONE;
	}

	if (rasterizer_lights.light_count<rasterizer_lights_port_window())
	{
		light_index= rasterizer_lights.light_count++;
		rasterizer_lights.lights[light_index]= *parameters;

		if (rasterizer_debug_options.statistics_mode==_rasterizer_statistics_mode_geometry)
		{
			rasterizer_frame_statistics.dynamic_light_count++;
		}
	}
	else
	{
		/* port: said once in a while, not for each light past the most of
		each frame: the lights past them are only not drawn */
		static long refused;

		if (refused++ % 1000 == 0)
			error(2, "### ERROR too many lights submitted to window (%ld refused so far)", refused);
	}

	return light_index;
}

void rasterizer_lights_end(
	void)
{
	return;
}

void rasterizer_lens_flare_submit_for_cluster(
	short cluster_index)
{
	if (rasterizer_debug_options.draw_lens_flares && !screenshot_in_progress())
	{
		struct structure_bsp *structure_bsp= global_structure_bsp_get();
		struct structure_cluster *cluster= TAG_BLOCK_GET_ELEMENT(&structure_bsp->clusters, cluster_index, struct structure_cluster);
		long lens_flare_marker_index;
		/* port: only markers the BSP has, and no more than the occlusion
		results hold: a marker's index goes into a short, read back sign
		extended (rasterizer_lens_flare_submit), with the queued flares'
		after it (a map's range: past it the index wrapped negative) */
		long marker_count= MIN(
			structure_bsp->lens_flare_markers.count,
			SHORT_MAX+1-MAXIMUM_QUEUED_LENS_FLARES);

		for (lens_flare_marker_index= 0; lens_flare_marker_index<cluster->lens_flare_marker_count; lens_flare_marker_index++)
		{
			long structure_lens_flare_marker_index= cluster->first_lens_flare_marker_index+lens_flare_marker_index;
			struct structure_lens_flare_marker *marker;
			struct structure_lens_flare *structure_lens_flare;
			struct rasterizer_lens_flare_submit_parameters parameters;

			if (structure_lens_flare_marker_index>=marker_count)
			{
				lens_flare_data_error("marker");
				break;
			}
			marker= TAG_BLOCK_GET_ELEMENT(&structure_bsp->lens_flare_markers, structure_lens_flare_marker_index, struct structure_lens_flare_marker);
			/* port: and a lens flare the BSP has (a map's index) */
			if (marker->lens_flare_index>=structure_bsp->lens_flares.count)
			{
				lens_flare_data_error("lens flare");
				continue;
			}
			structure_lens_flare= TAG_BLOCK_GET_ELEMENT(&structure_bsp->lens_flares, marker->lens_flare_index, struct structure_lens_flare);

			{
				real_vector3d direction;
				real_vector3d up;

				set_real_vector3d(
					&direction,
					marker->i_direction*(1.0f/127.0f),
					marker->j_direction*(1.0f/127.0f),
					marker->k_direction*(1.0f/127.0f));

				perpendicular3d(&direction, &up);
				normalize3d(&direction);
				normalize3d(&up);

				parameters.compressed_direction= compress_real_vector3d_to_int32_clamp(&direction);
				parameters.compressed_up= compress_real_vector3d_to_int32_clamp(&up);
			}

			parameters.definition= lens_flare_definition_get(structure_lens_flare->lens_flare.index);
			parameters.position= marker->position;
			parameters.compressed_light_color= NONE;
			parameters.light_identifier= NONE;
			parameters.compressed_light_scale= 0;
			parameters.light_index= (short)(structure_lens_flare_marker_index>>16);
			parameters.lens_flare_index= (short)structure_lens_flare_marker_index;
			parameters.compressed_window_index= (byte)render.window_index;

			rasterizer_lens_flare_submit(&parameters);
		}
	}

	return;
}

static boolean pt_sun_flare_replaces_classic(void);
static boolean pt_bloom_replaces_world_flares(void);
static boolean lens_flare_is_sun(struct lens_flare_definition const *definition);

void rasterizer_lens_flares_submit_occlusion_tests(
	void)
{
	rasterizer_profile_begin(_rasterizer_profile_lens_flare_occlusion_submit);

	if (rasterizer_debug_options.draw_lens_flares && !screenshot_in_progress() &&
		global_window_parameters.rasterizer_target == _rasterizer_target_render_primary &&
		local_lens_flare_count > 0)
	{
		short lens_flare_index;

		rasterizer_widget_begin(
			_widget_type_internal_occlusion_test,
			FLAG(_rasterizer_widget_z_enable_bit));

		for (lens_flare_index = 0; lens_flare_index < local_lens_flare_count; lens_flare_index++)
		{
			struct rasterizer_lens_flare_submit_parameters *lens_flare_parameters =
				lens_flare_parameters_get(lens_flare_index);
			struct lens_flare_definition *definition = lens_flare_parameters->definition;
			real_vector3d direction = uncompress_int32_to_real_vector3d(lens_flare_parameters->compressed_direction);

			if ((lens_flare_parameters->compressed_window_index & _lens_flare_window_index_mask) ==
				global_window_parameters.window_index)
			{
				boolean first_person = (lens_flare_parameters->compressed_window_index &
					_lens_flare_first_person_weapon_flag) != 0;
				real occlusion_radius = definition->occlusion_radius;
				real_point3d occlusion_point;

				/* port: skip visibility rays and raster occlusion tests for flares suppressed by PT */
				if ((pt_sun_flare_replaces_classic() && lens_flare_is_sun(definition)) ||
					(!first_person && pt_bloom_replaces_world_flares()))
				{
					local_lens_flare_test_slots[lens_flare_index] = NONE;
					local_lens_flare_tests[lens_flare_index] = 0;
					lens_flare_parameters->internal__occlusion_pixels = 0;
					continue;
				}

#ifdef HALO_VR
				/* port: the VR mode's first-person weapon's own glows (the
				plasma pistol's charge at its muzzle, the plasma rifle's vents,
				a muzzle flash's) are not tested: drawn wholly visible. The
				weapon is drawn over the world, which hides neither it nor them,
				and over the weapon itself they are masked where they are drawn
				(the stencil, rasterizer_lens_flares_draw). The test is of a
				point a centimetre or two across at the marker: on the flat
				screen, the weapon posed the same way before the eye, it was in
				the clear; held in the hand and seen from any side, the weapon
				covers it from many (aimed with the eye behind the pistol, its
				charge was a faint sliver at the muzzle, the glow's size and
				brightness being how much of the point is seen), and the glow
				rested on the eyes' visibility tests on the GPU besides */
				if (first_person && vr_render_eye_pass())
				{
					local_lens_flare_untested[lens_flare_index] = TRUE;
					local_lens_flare_test_slots[lens_flare_index] = NONE;
					local_lens_flare_tests[lens_flare_index] = 0;
					lens_flare_parameters->internal__occlusion_pixels = 1;
					continue;
				}
#endif

				/* port: the first-person weapon's projection (view_fov.c) */
				if (first_person)
					viewmodel_projection_begin();

				switch (definition->occlusion_offset_direction)
				{
				case _lens_flare_occlusion_offset_direction_toward_viewer:
					point_from_line3d(
						&lens_flare_parameters->position,
						&global_window_parameters.camera.forward,
						-definition->occlusion_radius,
						&occlusion_point);
					break;

				case _lens_flare_occlusion_offset_direction_marker_forward:
					point_from_line3d(
						&lens_flare_parameters->position,
						&direction,
						definition->occlusion_radius * 1.41421356f,
						&occlusion_point);
					break;

				case _lens_flare_occlusion_offset_direction_none:
					occlusion_point = lens_flare_parameters->position;
					break;

				default:
#line 482 "c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c"
					vassert(FALSE, "### ERROR unsupported lens flare occlusion offset direction");
					break;
				}

				/* port: in the flare's own slot, numbered (above) */
				{
					short slot = lens_flare_test_slot_take(lens_flare_test_key(lens_flare_parameters),
						lens_flare_parameters->light_identifier, lens_flare_test_frame);
					unsigned long test = d3d8_visibility_test_number();

					local_lens_flare_test_slots[lens_flare_index] = slot;
					local_lens_flare_tests[lens_flare_index] = 0;
					lens_flare_parameters->internal__occlusion_pixels = 0;
					if (slot != NONE)
					{
						/* port: with the ray-traced lighting, counted by rays from
						the eye (seen through glass, which the scene leaves out);
						not the first-person weapon's, drawn in a view of its own */
						rasterizer_widget_port_occlusion_rays = !first_person && lt_lights_pass_on();
#ifdef HALO_VR
						/* (the VR mode's eyes: drawn, in both at once) */
						if (vr_render_eye_pass())
							rasterizer_widget_port_occlusion_rays = FALSE;
#endif
						lens_flare_parameters->internal__occlusion_pixels =
							rasterizer_widget_submit_occlusion_test(
								&occlusion_point,
								occlusion_radius,
								slot);
						rasterizer_widget_port_occlusion_rays = FALSE;
						local_lens_flare_test_on_screen[lens_flare_index] = rasterizer_widget_port_occlusion_test_on_screen;
						if (d3d8_visibility_test_number() != test)
							local_lens_flare_tests[lens_flare_index] = d3d8_visibility_test_number();
						lens_flare_test_slot_tested(slot, local_lens_flare_tests[lens_flare_index],
							lens_flare_parameters->internal__occlusion_pixels);
					}
				}

				if (first_person)
					viewmodel_projection_end();
			}
		}

		rasterizer_widget_end();
	}

	rasterizer_profile_end(_rasterizer_profile_lens_flare_occlusion_submit);

	return;
}

/* port: in pure PT (HALO_PT=1), replace Halo's low-res 2001 sun BMP lens flare and glow
 * with the Vulkan host's procedural native-resolution HDR optical sun corona & lens flare,
 * while leaving all non-sun lamp/weapon flares intact. */
static boolean pt_sun_flare_replaces_classic(void)
{
	static int state = 0;

	if (!lt_lights_pass_on())
		return FALSE;
	if (!state)
	{
		char const *pt = getenv("HALO_PT");
		char const *sun = getenv("HALO_PT_SUN_FLARE");

		state = ((!pt || strcmp(pt, "0") != 0) && (!sun || sun[0] != '0')) ? 1 : -1;
	}
	return state > 0;
}

static boolean pt_bloom_replaces_world_flares(void)
{
	static int state = 0;

	if (!lt_lights_pass_on())
		return FALSE;
	if (!state)
	{
		char const *pt = getenv("HALO_PT");
		char const *bloom = getenv("HALO_PT_BLOOM");
		char const *classic = getenv("HALO_PT_CLASSIC_FLARES");

		state = ((!pt || strcmp(pt, "0") != 0) &&
			(!bloom || bloom[0] != '0') && (!classic || classic[0] == '0')) ? 1 : -1;
	}
	return state > 0;
}

static boolean lens_flare_is_sun(struct lens_flare_definition const *definition)
{
	return definition && (definition->occlusion_radius == 50.0f ||
		TEST_FLAG(definition->flags, _lens_flare_sun_bit));
}

void rasterizer_lens_flares_draw(
	void)
{
	rasterizer_profile_begin(_rasterizer_profile_lens_flares);

	if (rasterizer_debug_options.draw_lens_flares &&
		global_window_parameters.rasterizer_target == _rasterizer_target_render_primary &&
		local_lens_flare_count > 0)
	{
		short lens_flare_index;

		rasterizer_widget_begin(_widget_type_internal_sprite, 0);
		/* port: a lens flare (the sun's among them) and the sun's glow are
		light: display.hdr_highlight_boost's (xgpu_hdr.h, #1123; the
		widgets' sprites are drawn in batches, so the kind is the block's) */
		halo_hdr_draw_kind(HALO_HDR_KIND_EMITTER);

		for (lens_flare_index = 0; lens_flare_index < local_lens_flare_count; lens_flare_index++)
		{
			struct rasterizer_lens_flare_submit_parameters *lens_flare_parameters =
				lens_flare_parameters_get(lens_flare_index);
			real *occlusion_smooth = lens_flare_occlusion_smooth_get(lens_flare_parameters);
			real_vector3d direction = uncompress_int32_to_real_vector3d(lens_flare_parameters->compressed_direction);

			if ((lens_flare_parameters->compressed_window_index & _lens_flare_window_index_mask) ==
				global_window_parameters.window_index)
			{
				boolean first_person = (lens_flare_parameters->compressed_window_index &
					_lens_flare_first_person_weapon_flag) != 0;
				struct lens_flare_definition *definition = lens_flare_parameters->definition;

				/* port: the first-person weapon's projection (view_fov.c) */
				if (first_person)
					viewmodel_projection_begin();

				if (lens_flare_parameters->internal__occlusion_pixels > 0 &&
					LENS_FLARE_LIGHT_COLOR_ALPHA(lens_flare_parameters->compressed_light_color) > 0 &&
					definition->reflections.count > 0 &&
					!(pt_sun_flare_replaces_classic() && lens_flare_is_sun(definition)) &&
					!(!first_person && pt_bloom_replaces_world_flares()))
				{
					real_point3d corona_position = lens_flare_parameters->position;
					real_vector3d eye_to_corona_vector;
					real_vector3d corona_axis;
					real depth;
					real occlusion_fraction;
					real light_brightness;
					real corona_rotation;
					real screen_rotation;
					real cosine_scale;
					real cosine_offset;
					real scale_functions[NUMBER_OF_LENS_FLARE_REFLECTION_SCALE_FUNCTIONS];
					real light_scale;
					short reflection_index;

					vector_from_points3d(
						&global_window_parameters.camera.position,
						&corona_position,
						&eye_to_corona_vector);
					depth = dot_product3d(&global_window_parameters.camera.forward, &eye_to_corona_vector);

					scale_vector3d(&global_window_parameters.camera.forward, depth, &corona_axis);
					subtract_vectors3d(&corona_axis, &eye_to_corona_vector, &corona_axis);
					scale_vector3d(&corona_axis, 2.0f, &corona_axis);

					occlusion_fraction = *occlusion_smooth;

					if (definition->far_fade_distance > 0.0f)
					{
						light_brightness = PIN(
							(depth-definition->far_fade_distance)/
								(definition->near_fade_distance-definition->far_fade_distance),
							0.0f,
							1.0f);
					}
					else
					{
						light_brightness = 1.0f;
					}

					light_brightness *= occlusion_fraction;
					light_brightness *= uncompress_int8_to_real(
						(byte)LENS_FLARE_LIGHT_COLOR_ALPHA(lens_flare_parameters->compressed_light_color));
					corona_rotation = lens_flare_evaluate_corona_rotation_function(
						definition->corona_rotation_function,
						lens_flare_parameters)*definition->corona_rotation_function_scale;
					screen_rotation = (real)atan2(
						dot_product3d(&global_window_parameters.frustum.view_to_world.forward, &eye_to_corona_vector),
						dot_product3d(&global_window_parameters.frustum.view_to_world.left, &eye_to_corona_vector))*(180.0f/((real)M_PI));

					cosine_scale = 1.0f/
						(definition->runtime_cosine_falloff_angle-definition->runtime_cosine_cutoff_angle);
					cosine_offset = -(definition->runtime_cosine_cutoff_angle*cosine_scale);

					normalize3d(&eye_to_corona_vector);

					scale_functions[_lens_flare_reflection_scale_function_none] = 1.0f;
					scale_functions[_lens_flare_reflection_scale_function_light_direction] = PIN(
						-dot_product3d(&global_window_parameters.camera.forward, &direction)*cosine_scale+cosine_offset,
						0.0f,
						1.0f);
					scale_functions[_lens_flare_reflection_scale_function_light_to_camera] = PIN(
						-dot_product3d(&direction, &eye_to_corona_vector)*cosine_scale+cosine_offset,
						0.0f,
						1.0f);
					scale_functions[_lens_flare_reflection_scale_function_camera_direction] = PIN(
						dot_product3d(&global_window_parameters.camera.forward, &eye_to_corona_vector)*cosine_scale+cosine_offset,
						0.0f,
						1.0f);

					if (light_brightness > 0.0f)
					{
						light_scale = uncompress_int8_to_real(lens_flare_parameters->compressed_light_scale);

						for (reflection_index = 0; reflection_index < definition->reflections.count; reflection_index++)
						{
							struct lens_flare_reflection *reflection = TAG_BLOCK_GET_ELEMENT(
								&definition->reflections,
								reflection_index,
								struct lens_flare_reflection);
							real brightness_lower_bound = reflection->brightness_lower_bounds;
							/* port: a scale function the table doesn't have (a map's)
							scales it to nothing */
							real brightness = (brightness_lower_bound+
								(reflection->brightness_upper_bounds-brightness_lower_bound)*light_scale)*
								(VALID_INDEX(reflection->brightness_scale_function, NUMBER_OF_LENS_FLARE_REFLECTION_SCALE_FUNCTIONS) ?
									scale_functions[reflection->brightness_scale_function] :
									0.0f)*
								light_brightness;

							if (reflection_index == 0)
							{
								light_brightness = brightness;
							}

							if (brightness > 0.0f)
							{
								real radius_lower_bound = reflection->radius_lower_bounds;
								real radius = radius_lower_bound+
									(reflection->radius_upper_bounds-radius_lower_bound)*light_scale;
								real_argb_color color;
								real_vector2d scale;
								real rotation;
								pixel32 pixel;
								real tint_factor;

								if (reflection->tint_color.alpha == 0.0f &&
									reflection->tint_color.red == 0.0f &&
									reflection->tint_color.green == 0.0f &&
									reflection->tint_color.blue == 0.0f)
								{
									pixel = (compress_real_to_int8(brightness)<<24) |
										(lens_flare_parameters->compressed_light_color & ~LENS_FLARE_LIGHT_COLOR_ALPHA_MASK);
									tint_factor = 1.0f;
								}
								else
								{
									color.rgb = reflection->tint_color.rgb;
									color.alpha = brightness;

									if (reflection->animation_function > _periodic_function_zero)
									{
										real_argb_color animation_color;
										real animation_time;

										match_assert(
											"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
											651,
											reflection->animation_period!=0.0f);

										animation_time = periodic_function_evaluate(
											reflection->animation_function,
											(global_frame_parameters.game_time_sec+reflection->animation_phase)/
												reflection->animation_period);

										rgb_colors_interpolate(
											&animation_color.rgb,
											reflection->animation_flags &
												(FLAG(_lens_flare_reflection_animation_color_interpolate_in_hsv_bit) |
												 FLAG(_lens_flare_reflection_animation_color_interpolate_along_farthest_hue_path_bit)),
											&reflection->animation_color_lower_bound.rgb,
											&reflection->animation_color_upper_bound.rgb,
											animation_time);
										scalars_interpolate(
											reflection->animation_color_lower_bound.alpha,
											reflection->animation_color_upper_bound.alpha,
											animation_time,
											&animation_color.alpha);

										match_assert(
											"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
											667,
											animation_color.alpha>=0.0f && animation_color.alpha<=1.0f);
										match_assert(
											"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
											668,
											animation_color.red >=0.0f && animation_color.red <=1.0f);
										match_assert(
											"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
											669,
											animation_color.green>=0.0f && animation_color.green<=1.0f);
										match_assert(
											"c:\\halo\\SOURCE\\rasterizer\\rasterizer_lights.c",
											670,
											animation_color.blue >=0.0f && animation_color.blue <=1.0f);

										color.alpha *= animation_color.alpha;
										color.red *= animation_color.red;
										color.green *= animation_color.green;
										color.blue *= animation_color.blue;
									}

									pixel = real_argb_color_to_pixel32(&color);
									tint_factor = reflection->tint_color.alpha;
								}

								if (reflection_index == 0)
								{
									rotation = corona_rotation+reflection->rotation_offset;
									scale = definition->corona_radius_scale;
								}
								else
								{
									rotation = reflection->rotation_offset;
									scale.i = scale.j = 1.0f;
								}

								if (TEST_FLAG(reflection->flags, _lens_flare_reflection_rotate_from_center_of_screen_bit))
								{
									rotation += screen_rotation;
								}
								if (TEST_FLAG(reflection->flags, _lens_flare_reflection_radius_scaled_by_occlusion_bit))
								{
									radius = (occlusion_fraction+1.0f)*radius*0.5f;
								}
								if (TEST_FLAG(reflection->flags, _lens_flare_reflection_radius_not_scaled_by_distance_bit))
								{
									radius *= depth;
								}

								{
									real offset = reflection->offset;
									real_point3d point;

									point.x = offset*corona_axis.i + corona_position.x;
									point.y = offset*corona_axis.j + corona_position.y;
									point.z = offset*corona_axis.k + corona_position.z;

									if (rasterizer_widget_set_texture(
										0,
										definition->primary_map.index,
										reflection->bitmap_index))
									{
										break;
									}

									/* port: drawn in its part alone
									(rasterizer_lens_flares_port_draw) */
									if (lens_flares_port_part != RASTERIZER_LENS_FLARES_PORT_ALL &&
										(lens_flares_port_part == RASTERIZER_LENS_FLARES_PORT_VIEW) !=
										(TEST_FLAG(reflection->flags, _lens_flare_reflection_zbuffer_bit) && first_person))
									{
										continue;
									}

									rasterizer_widget_set_tint_factor(tint_factor);
									if (TEST_FLAG(reflection->flags, _lens_flare_reflection_zbuffer_bit) &&
										(lens_flare_parameters->compressed_window_index & _lens_flare_first_person_weapon_flag))
									{
										rasterizer_set_stencil_mode(RASTERIZER_STENCIL_MODE_REJECT);
									}
									else
									{
										rasterizer_set_stencil_mode(RASTERIZER_STENCIL_MODE_NONE);
									}
									rasterizer_widget_draw_sprite3d(
										&point,
										radius,
										&scale,
										rotation*(_pi/180.0f),
										pixel);
								}
							}
						}
					}
				}

				if (first_person)
					viewmodel_projection_end();
			}
		}

		rasterizer_set_stencil_mode(RASTERIZER_STENCIL_MODE_NONE);
		rasterizer_widget_end();

		/* port: (the sun's glow, depth tested, in the view) */
		if (rasterizer_debug_options.lens_flare_sun_glow_enabled &&
			lens_flares_port_part != RASTERIZER_LENS_FLARES_PORT_OVER_VIEW &&
			!pt_sun_flare_replaces_classic())
		{
			for (lens_flare_index = 0; lens_flare_index < local_lens_flare_count; lens_flare_index++)
			{
				struct rasterizer_lens_flare_submit_parameters *lens_flare_parameters =
					lens_flare_parameters_get(lens_flare_index);

				if (lens_flare_parameters->internal__occlusion_pixels > 0 &&
					(lens_flare_parameters->compressed_window_index & _lens_flare_window_index_mask) ==
						global_window_parameters.window_index &&
					(lens_flare_parameters->definition->occlusion_radius == 50.0f ||
						TEST_FLAG(lens_flare_parameters->definition->flags, _lens_flare_sun_bit)))
				{
					rasterizer_sun_glow_draw(lens_flare_parameters);
				}
			}
		}
		halo_hdr_draw_kind(HALO_HDR_KIND_NONE); /* port: (drawn) */
	}

	rasterizer_profile_end(_rasterizer_profile_lens_flares);

	return;
}

/* port: the lens flares in two parts (source/render/render.c). Their
reflections are added light, which the Xbox added to its 8-bit frame, where
they clipped to white over a bright surface (the white-hot core of b40's
floor spotlights). The view is drawn in HDR and tone mapped now (display.hdr,
the ray-traced lighting), so most of them are drawn over the tone mapped
view, where they add and clip as the Xbox's did, at the display's white
(xgpu_hdr.h's XGPU_HDR_FLARE: paper white on an SDR display, past it on an
HDR one). They test no depth (their occlusion tests, in the view, say
how much is seen), so they can be drawn there whatever the view's scale.
The sun's glow, which tests the depth and blurs the view, and a first-person
reflection that tests the depth (the weapon's stencil rejects it) stay in
the view, before its tone map: RASTERIZER_LENS_FLARES_PORT_VIEW, then
_OVER_VIEW */
void rasterizer_lens_flares_port_draw(
	short part)
{
	lens_flares_port_part = part;
	rasterizer_lens_flares_draw();
	lens_flares_port_part = RASTERIZER_LENS_FLARES_PORT_ALL;

	return;
}

/* port: a map's first frame, drawn through every shader
(port/linux/game/render_enumerate.c): the frame's lens flares counted, and
put back to as many (none of the enumeration's left to be drawn in the
frame's own window); a flare of every lens flare tag submitted before the
camera, then made visible, as its occlusion test would make it, before the
lens flares are drawn */
static long port_enumerated_lens_flare_first = 0;
static long port_enumerated_lens_flare_count = 0;

long rasterizer_lens_flares_port_count(
	void)
{
	return local_lens_flare_count;
}

void rasterizer_lens_flares_port_truncate(
	long count)
{
	if (count >= 0 && count < local_lens_flare_count)
		local_lens_flare_count = count;
	port_enumerated_lens_flare_count = 0;

	return;
}

void rasterizer_lens_flares_port_enumerate(
	boolean submit)
{
	long index;

	if (submit)
	{
		struct tag_iterator iterator;
		long tag_index;
		short queued_index = 0;
		short first_person;
		port_enumerated_lens_flare_first = local_lens_flare_count;
		/* (each also as the first-person weapon's: its reflections that
		test the depth are drawn with the stencil rejecting the weapon's
		pixels instead, rasterizer_lens_flares_draw) */
		for (first_person = 0; first_person < 2; first_person++)
		{
		tag_iterator_new(&iterator, LENS_FLARE_DEFINITION_TAG);
		while ((tag_index = tag_iterator_next(&iterator)) != NONE)
		{
			struct rasterizer_lens_flare_submit_parameters parameters;

			memset(&parameters, 0, sizeof(parameters));
			parameters.definition = tag_get(LENS_FLARE_DEFINITION_TAG, tag_index);
			point_from_line3d(&global_window_parameters.camera.position, &global_window_parameters.camera.forward,
				2.0f, &parameters.position);
			/* (facing away: a sun's glow is tested and drawn about a point
			beyond it, rasterizer_sun_glow_draw) */
			parameters.compressed_direction = compress_real_vector3d_to_int32_clamp(
				&global_window_parameters.camera.forward);
			parameters.compressed_up = compress_real_vector3d_to_int32_clamp(&global_window_parameters.camera.up);
			parameters.compressed_light_color = 0xffffffff;
			parameters.light_identifier = NONE;
			parameters.light_index = NONE;
			parameters.lens_flare_index = queued_index;
			parameters.compressed_window_index = (byte)(global_window_parameters.window_index |
				(first_person ? _lens_flare_first_person_weapon_flag : 0));
			parameters.compressed_light_scale = 0xff;
			queued_index = (short)((queued_index + 1) % MAXIMUM_QUEUED_LENS_FLARES);
			rasterizer_lens_flare_submit(&parameters);
		}
		}
		port_enumerated_lens_flare_count = local_lens_flare_count - port_enumerated_lens_flare_first;
	}
	else
	{
		for (index = port_enumerated_lens_flare_first;
			index < port_enumerated_lens_flare_first + port_enumerated_lens_flare_count && index < local_lens_flare_count;
			index++)
		{
			struct rasterizer_lens_flare_submit_parameters *parameters = lens_flare_parameters_get((short)index);

			if (parameters->internal__occlusion_pixels <= 0)
				parameters->internal__occlusion_pixels = 1;
			*lens_flare_occlusion_test_results_get(parameters) = 0xff;
			*lens_flare_occlusion_smooth_get(parameters) = 1.0f;
		}
	}

	return;
}
