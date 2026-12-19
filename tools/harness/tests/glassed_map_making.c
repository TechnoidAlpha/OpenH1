/*
GLASSED_MAP_MAKING.C (test)

Glassed's map's island as it is made while a match starts
(port/linux/game/glassed_map.c, whole, and render.c's render_glassed_map):
the picture's view begun and ended as a frame draws it, and everything it
set put back; its draws apart in time, again for textures still to come,
the last one kept; given up after a limit; read back whole where the host
makes none; a match left while it is made, and the next one; the frames of
the VR mode, which have no such view; nothing made before a first frame; the
island's texture refused by the GPU. The game it draws in is stood in for
below. test_glassed_map_making.py takes the code (generated.inc).
*/

#include "harness.h"
#include <math.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define NUMBEROF(array) ((long)(sizeof(array) / sizeof((array)[0])))

typedef unsigned int pixel32;
typedef struct { short y0, x0, y1, x1; } rectangle2d;
struct bitmap_data { short width; short height; void *base_address; void *hardware_format; };
struct render_camera { real_point3d position; real_vector3d forward, up; rectangle2d viewport_bounds, window_bounds;
	real vertical_field_of_view, z_near, z_far; };
struct render_window { short local_player_index; struct render_camera render_camera, rasterizer_camera; };
struct structure_bsp { struct { real x0, x1, y0, y1, z0, z1; } world_bounds; };
struct collision_result { real_point3d point; };
struct royale_glassed_config { real land_minimum[2]; real land_maximum[2]; };
enum { _collision_test_structure_bit, _collision_test_front_facing_surfaces_bit, _collision_test_back_facing_surfaces_bit,
	_collision_test_ignore_invisible_surfaces_bit };
enum { _object_type_biped, _object_type_vehicle, _object_type_weapon, _object_type_equipment, _object_type_garbage,
	_object_type_projectile, _object_type_scenery, _object_type_machine, _object_type_control, _object_type_light_fixture };
#define _object_mask_scenery FLAG(_object_type_scenery)
#define _object_mask_device (FLAG(_object_type_machine) | FLAG(_object_type_control) | FLAG(_object_type_light_fixture))

/* ---------- the machine */
static struct { long frame_index; } render;
static struct { real near_clip_distance; } rasterizer_globals = { 0.0625f };
static unsigned long fake_milliseconds;
static unsigned long system_milliseconds(void) { return fake_milliseconds; }
static long fake_clocks, fake_logs;
static char fake_log[512];
unsigned long long platform_shared_clock_microseconds(void) { return (unsigned long long)++fake_clocks * 10; }
void platform_log(char const *format, ...)
{
	va_list list;

	va_start(list, format);
	vsnprintf(fake_log, sizeof(fake_log), format, list);
	va_end(list);
	fake_logs++;
}
static char const *fake_test = "";
char const *config_string(char const *name) { return strcmp(name, "debug.network_test") ? "" : fake_test; }

static long fake_bitmaps, fake_bitmaps_made;
static boolean fake_gpu_full;
static struct bitmap_data *bitmap_2d_new(short width, short height, short levels, short format)
{
	struct bitmap_data *bitmap = calloc(1, sizeof(*bitmap));

	bitmap->width = width;
	bitmap->height = height;
	bitmap->base_address = malloc((size_t)width * height * 4);
	fake_bitmaps++;
	fake_bitmaps_made++;
	return bitmap;
}
static void bitmap_delete(struct bitmap_data *bitmap)
{
	if (!bitmap)
		return;
	free(bitmap->base_address);
	free(bitmap);
	fake_bitmaps--;
}
static void bitmap_rebuild(struct bitmap_data *bitmap) { bitmap->hardware_format = fake_gpu_full ? NULL : bitmap; }

/* ---------- the level: a ramp up to the east out of the sea; its sky's box */
static struct structure_bsp fake_structure = { { -100.0f, 100.0f, -100.0f, 100.0f, -10.0f, 100.0f } };
static struct structure_bsp *global_structure_bsp_get(void) { return &fake_structure; }
static long fake_samples;
static boolean collision_test_vector(unsigned long flags, real_point3d const *point, real_vector3d const *vector,
	long object_index, struct collision_result *collision)
{
	collision->point = *point;
	if (vector->k > 0.0f)
	{
		collision->point.z = 200.0f;
		return TRUE;
	}
	fake_samples++;
	collision->point.z = 0.1f * (point->x + 60.0f);
	return collision->point.z > -2.0f;
}

/* ---------- the game */
static struct royale_glassed_config fake_config = { { -80.5f, -80.0f }, { 102.5f, 76.5f } };
static boolean fake_glassed = TRUE;
static boolean royale_glassed(void) { return fake_glassed; }
static struct royale_glassed_config const *royale_glassed_config_get(void) { return fake_glassed ? &fake_config : NULL; }
static long royale_match_time(void) { return 0; }
static real render_far_clip_distance(short local_player_index) { return 1024.0f; }
static short fake_object_type;
static long fake_object;
static void *object_try_and_get_and_verify_type(long object_index, unsigned long mask)
{
	return mask & FLAG(fake_object_type) ? &fake_object : NULL;
}
/* (royale_loot.c's) three pods, the second's crate on its way down, the third's landed */
#define FAKE_POD_CRATE 77
#define FAKE_LANDED_CRATE 78
static struct { struct { long crate_index; } pods[3]; } royale_loot = { { { NONE }, { FAKE_POD_CRATE }, { FAKE_LANDED_CRATE } } };
static long fake_screen_resets;

/* ---------- the renderer: the view begun, what is kept, what is read back */
static int fake_view; /* the one being drawn into, 0 the screen's */
static long fake_releases, fake_releases_while_drawn;
static boolean fake_lights_kept, fake_fog_kept;
static boolean render_link_pass;
static short fake_textures_missing; /* those the next draw is without */
static unsigned char *fake_thumbnail;
static volatile unsigned int *fake_thumbnail_done;
static long fake_thumbnails, fake_thumbnail_size;
static boolean fake_no_thumbnail;
static long fake_reads, fake_reads_of_screen;
void halo_view_begin(int view, unsigned long width, unsigned long height) { fake_view = view; }
void halo_view_end(void) { fake_view = 0; }
void halo_view_release(int view)
{
	fake_releases++;
	fake_releases_while_drawn += fake_view == view;
}
long halo_screen_width(void) { return 853; }
void lights_port_keep(boolean keep) { fake_lights_kept = keep; }
void fog_screen_port_keep(boolean keep) { fake_fog_kept = keep; }
int d3d8_back_buffer_thumbnail(unsigned char *rgb, unsigned long width, unsigned long height, unsigned long samples,
	volatile unsigned int *done)
{
	CHECK(fake_view, "the screen taken for the picture");
	if (fake_no_thumbnail)
		return 0;
	fake_thumbnails++;
	fake_thumbnail = rgb;
	fake_thumbnail_size = (long)(width * height * 3);
	fake_thumbnail_done = done;
	return 1;
}
unsigned char *d3d8_back_buffer_read(unsigned long *width, unsigned long *height)
{
	unsigned char *pixels = malloc(64 * 48 * 4);

	fake_reads++;
	fake_reads_of_screen += !fake_view;
	memset(pixels, 99, 64 * 48 * 4);
	*width = 64;
	*height = 48;
	return pixels;
}
void xgpu_write_bmp(const char *name, const unsigned char *pixels, unsigned long width, unsigned long height,
	int bottom_up) { }
/* (the host's thread writes the picture, some time after it was asked for) */
static void fake_host_writes(unsigned int done)
{
	if (done == 1)
		memset(fake_thumbnail, 50, (size_t)fake_thumbnail_size);
	*fake_thumbnail_done = done;
}
static void fake_window_drawn(struct render_window const *window);
#define render_player_frame(window, screenshot) fake_window_drawn(window)

#include "generated.inc"

void glassed_map_screen_reset(void) { fake_screen_resets++; }

/* ---------- the frames */
static long fake_views;
static unsigned long fake_view_at[256];
static boolean fake_leaves; /* the match is left while its view is drawn */
static void fake_window_drawn(struct render_window const *window)
{
	CHECK(fake_view == 17 && glassed_map_drawing(), "the island drawn into the player's own view");
	CHECK(fake_lights_kept && fake_fog_kept, "the player's lights or fog not kept from the picture's");
	CHECK(render_link_pass, "the picture drawn as a player's whole frame");
	CHECK(window->local_player_index == NONE, "the picture drawn as player %d's", window->local_player_index);
	CHECK(window->render_camera.forward.k == -1.0f && !memcmp(&window->render_camera, &window->rasterizer_camera,
		sizeof(window->render_camera)), "the picture not from above");
	if (fake_views < NUMBEROF(fake_view_at))
		fake_view_at[fake_views] = fake_milliseconds;
	fake_views++;
	for (; fake_textures_missing > 0; fake_textures_missing--)
		glassed_map_texture_missing();
}

/* a frame so long after the last (milliseconds), with these players' windows */
static void fake_frame_of(unsigned long after, short first_player, short players)
{
	short index;

	fake_milliseconds += after;
	render.frame_index++;
	for (index = first_player; index < first_player + players; index++)
	{
		struct render_window window;

		memset(&window, 0, sizeof(window));
		window.local_player_index = index;
		window.render_camera.forward.i = 1.0f;
		render_glassed_map(&window);
		/* (the player's own window next: all as it was) */
		CHECK(window.local_player_index == index && window.render_camera.forward.i == 1.0f, "the player's window changed");
		CHECK(!fake_view, "the player's view drawn into the picture");
		CHECK(!glassed_map_drawing(), "the picture still said to be drawn");
		CHECK(!fake_lights_kept, "the lights still kept");
		CHECK(!fake_fog_kept, "the fog still kept");
		CHECK(!render_link_pass, "the player's frame drawn as a link's");
	}
}
static void fake_frames(short count, unsigned long after)
{
	while (count-- > 0)
		fake_frame_of(after, 0, 1);
}
/* frames until the first view is drawn */
static void fake_frames_to_view(void)
{
	short index;

	for (index = 0; index < 200 && !fake_views; index++)
		fake_frames(1, 16);
	CHECK(fake_views == 1, "the island never drawn");
}
static void fake_start(void)
{
	fake_views = fake_thumbnails = fake_reads = 0;
	glassed_map_start();
}
static boolean fake_ready(void)
{
	struct glassed_map_box box;
	real across, down;

	return glassed_map_island(&box, &across, &down) != NULL;
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";

	fake_milliseconds = 100000;
	CASE("restored")
	{
		/* (each frame checks it: fake_frame_of) every way the view ends:
		drawn and drawn again, the last, and read back whole */
		fake_start();
		fake_frames_to_view();
		fake_frames(60, 16);
		CHECK(fake_thumbnails == 1, "the picture never taken");
		fake_host_writes(2);
		fake_frames(60, 16);
		CHECK(fake_reads == 1 && !fake_reads_of_screen, "not read back whole: %ld, %ld of the screen", fake_reads,
			fake_reads_of_screen);
		CHECK(!fake_releases_while_drawn, "the view given back while it is drawn into");
		return 0;
	}
	CASE("draws")
	{
		/* two draws, so long apart in time, however many frames that is */
		fake_start();
		fake_frames_to_view();
		fake_frames(100, 2);
		CHECK(fake_views == 1 && !fake_thumbnails, "drawn %ld times in 0.2 s", fake_views);
		fake_frames(101, 2);
		CHECK(fake_views == 2 && fake_thumbnails == 1, "drawn %ld times in 0.4 s, taken %ld", fake_views, fake_thumbnails);
		fake_frames(300, 2);
		CHECK(fake_views == 2, "drawn again while the host has it");
		fake_host_writes(1);
		fake_frames(200, 2);
		CHECK(fake_ready() && glassed_map.picture_made, "not made");
		return 0;
	}
	CASE("textures")
	{
		/* a draw without some of its textures is not the last, until it has
		been waited for so long */
		short index;

		fake_start();
		fake_textures_missing = 3;
		fake_frames_to_view();
		for (index = 0; index < 250; index++)
		{
			fake_textures_missing = 3;
			fake_frames(1, 20);
		}
		CHECK(!fake_thumbnails && fake_views > 8, "a picture without its textures taken after %ld draws", fake_views);
		for (index = 1; index < fake_views; index++)
			CHECK(fake_view_at[index] - fake_view_at[index - 1] >= 400, "drawn again after %lu ms",
				fake_view_at[index] - fake_view_at[index - 1]);
		fake_textures_missing = 0;
		fake_frames(25, 20);
		CHECK(fake_thumbnails == 1, "not taken once every texture is there");
		/* (one never to be had: the picture all the same) */
		fake_host_writes(1);
		glassed_map_reset();
		fake_start();
		for (index = 0; index < 500; index++)
		{
			fake_textures_missing = 1;
			fake_frames(1, 20);
		}
		CHECK(fake_thumbnails == 1, "a texture never to be had waited for for ever");
		return 0;
	}
	CASE("limit")
	{
		/* the host never writes it: the lines without it, the host's own
		left alone; and a long frame is not waiting */
		fake_start();
		fake_frames_to_view();
		fake_frames(1, 60000);
		CHECK(!fake_ready() && glassed_map.stage == _glassed_map_picture, "given up after one long frame");
		fake_frames(400, 16);
		CHECK(fake_thumbnails == 1 && glassed_map.stage == _glassed_map_picture, "given up early");
		fake_frames(1300, 16);
		CHECK(fake_ready() && !glassed_map.picture_made, "the lines not made without a picture");
		return 0;
	}
	CASE("retry")
	{
		/* the host makes none: drawn once more, and read back whole */
		fake_start();
		fake_frames_to_view();
		fake_frames(30, 16);
		CHECK(fake_thumbnails == 1, "not taken");
		fake_host_writes(2);
		fake_frames(1, 16);
		CHECK(!glassed_map.picture_made, "a picture the host did not make taken");
		fake_frames(30, 16);
		CHECK(fake_reads == 1 && fake_views == 3, "read back %ld times, drawn %ld", fake_reads, fake_views);
		CHECK(glassed_map.picture_made && glassed_map_picture[0] == 99, "what was read back not the picture");
		/* (and where there is no such thread at all) */
		glassed_map_reset();
		fake_no_thumbnail = TRUE;
		fake_start();
		fake_frames(200, 16);
		CHECK(fake_reads == 1 && glassed_map.picture_made, "no picture without the host's thread");
		return 0;
	}
	CASE("leave")
	{
		/* a match left while the host has its picture, and the next one
		begun: the view given back, and the late picture never the new
		match's */
		long releases;

		fake_start();
		fake_frames_to_view();
		fake_frames(30, 16);
		CHECK(fake_thumbnails == 1, "not taken");
		releases = fake_releases;
		glassed_map_reset();
		CHECK(fake_releases > releases, "the view kept after the match");
		CHECK(!fake_bitmaps, "%ld textures kept after the match", fake_bitmaps);
		CHECK(fake_screen_resets > 0, "the screen's own kept after the match");
		fake_start();
		fake_frames(100, 16);
		CHECK(!fake_views, "drawn while the host still writes the match before's");
		fake_host_writes(1);
		fake_frames(1, 16);
		CHECK(!glassed_map.picture_made && glassed_map.stage == _glassed_map_picture,
			"the match before's picture taken for this one's");
		fake_frames(60, 16);
		CHECK(fake_thumbnails == 1 && fake_views >= 2, "this match's own never taken");
		fake_host_writes(1);
		fake_frames(150, 16);
		CHECK(fake_ready() && glassed_map.picture_made, "this match's own not made");
		glassed_map_reset();
		CHECK(!fake_bitmaps && !fake_ready(), "kept after the match");
		return 0;
	}
	CASE("vr")
	{
		/* the VR mode's frames: the ground and the lines, no picture */
		short index;

		fake_start();
		for (index = 0; index < 200; index++)
		{
			render.frame_index++;
			fake_milliseconds += 11;
			glassed_map_frame_without_views();
			glassed_map_frame_without_views();
		}
		CHECK(fake_ready(), "nothing made in the VR mode's frames");
		CHECK(!fake_views && !glassed_map.picture_made, "a picture in the VR mode");
		return 0;
	}
	CASE("no-frames")
	{
		/* a dedicated server: the module started, no frame ever drawn */
		fake_start();
		CHECK(!fake_bitmaps_made && !glassed_map_heights && !glassed_map_picture && !fake_samples,
			"%ld textures made with no frame drawn", fake_bitmaps_made);
		glassed_map_reset();
		/* and every other game: no frame makes anything */
		fake_glassed = FALSE;
		fake_start();
		fake_frames(50, 16);
		CHECK(!fake_bitmaps_made && !glassed_map_heights && !fake_samples, "made in a game that is not Glassed");
		return 0;
	}
	CASE("windows")
	{
		/* one share a frame however many windows it has, and any of them
		takes it: a player who leaves takes nothing with them */
		long samples;

		fake_start();
		fake_frame_of(16, 0, 4);
		CHECK(fake_samples == 0 && glassed_map.stage == _glassed_map_ground, "more than a frame's share");
		fake_frame_of(16, 0, 4);
		samples = fake_samples;
		fake_frame_of(16, 0, 1);
		CHECK(samples > 0 && fake_samples == 2 * samples, "four windows took %ld samples, one %ld", samples,
			fake_samples - samples);
		fake_frame_of(16, 3, 1);
		CHECK(fake_samples == 3 * samples, "the making stopped as its window left");
		return 0;
	}
	CASE("upload")
	{
		/* the GPU has no room for the island: said not to be made */
		fake_gpu_full = TRUE;
		fake_start();
		fake_frames_to_view();
		fake_frames(30, 16);
		fake_host_writes(1);
		fake_frames(200, 16);
		CHECK(glassed_map.stage == _glassed_map_none && !fake_ready(), "a texture the GPU does not have given to be drawn");
		return 0;
	}
	CASE("no-island")
	{
		/* the lines' cut and the glassed ground from the first frame on, the
		island still to come; the sea's part known once the ground is */
		struct glassed_map_box box;
		real across, down;
		pixel32 const *texels;
		short index;

		fake_start();
		CHECK(!glassed_map_line_cut(&across, &down), "a cut before anything is made");
		fake_frames(1, 16);
		CHECK(!glassed_map_island(&box, &across, &down) && box.width > 190.0f && across > 0.9f, "the map's box not known");
		CHECK(glassed_map_line_cut(&across, &down) && across < down, "no lines before the island is made");
		for (index = 0; index < 20 && !glassed_map_wash(TRUE, 0.5f, 0.5f, 0.0f); index++)
			;
		CHECK(index < 20, "no glassed ground before the island is made");
		texels = glassed_map_wash(TRUE, 0.5f, 0.5f, 0.0f)->base_address;
#define AT(world_x) (texels[200 * GLASSED_MAP_WASH_TEXTURE + (short)(((world_x) - glassed_map.box.x0) * \
	glassed_map.box.texels_per_unit / 2.0f)] >> 24)
		CHECK(AT(50.0f) == 60 && AT(-80.0f) == 60, "the ground not taken for land before it is known");
		fake_frames(22, 16);
		CHECK(glassed_map_land_known() == 1, "the ground not known");
		for (index = 0; index < 20; index++)
			glassed_map_wash(TRUE, 0.5f, 0.5f, 0.0f);
		CHECK(AT(50.0f) == 60 && AT(-80.0f) == 0, "the sea red once the ground is known: %u", AT(-80.0f));
		CHECK(!fake_ready(), "the island was not to be made yet");
		return 0;
	}
	CASE("hides")
	{
		/* what the picture has: the level's scenery and its devices, never a
		player, a vehicle, what they carry or shoot, nor a pod's crate */
		for (fake_object_type = 0; fake_object_type <= _object_type_light_fixture; fake_object_type++)
		{
			CHECK(!glassed_map_hides_object(5), "type %d left out of the player's own view", fake_object_type);
			glassed_map.drawing = TRUE;
			CHECK(glassed_map_hides_object(5) == (fake_object_type < _object_type_scenery), "type %d in the picture: %d",
				fake_object_type, !glassed_map_hides_object(5));
			glassed_map.drawing = FALSE;
		}
		fake_object_type = _object_type_scenery;
		glassed_map.drawing = TRUE;
		CHECK(glassed_map_hides_object(FAKE_POD_CRATE), "a supply pod in the picture");
		CHECK(glassed_map_hides_object(FAKE_LANDED_CRATE), "the last supply pod in the picture");
		CHECK(!royale_loot_pod_crate(NONE), "a pod with no crate taken for one");
		return 0;
	}
	CASE("log")
	{
		/* nothing timed and nothing in the log but in a network test */
		fake_start();
		fake_frames_to_view();
		fake_frames(30, 16);
		fake_host_writes(1);
		fake_frames(200, 16);
		CHECK(fake_ready() && !fake_logs && !fake_clocks, "%ld lines in the log, the clock read %ld times", fake_logs,
			fake_clocks);
		glassed_map_reset();
		fake_test = "local:b30";
		fake_start();
		fake_frames_to_view();
		fake_frames(30, 16);
		fake_host_writes(1);
		fake_frames(200, 16);
		CHECK(glassed_map_logs() && fake_logs == 2, "%ld lines in a network test's log", fake_logs);
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
