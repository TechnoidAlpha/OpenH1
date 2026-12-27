/*
GLASSED_MAP.C (test)

Glassed's map screen (port/linux/game/glassed_map.c, glassed_map_screen.c):
the world's places on the map (the island's texture, the markers' and the
places' names' agree), where they fall in the picture from above, the
contour lines' heights as the texture's rows are made, the glassed ground's
red, the rings, the screen's layout in each view, and the scoreboard's
control (source/game/game_engine.c): the map while it is held in a Glassed
game, the scores after a tap and in every other. test_glassed_map.py takes the code
(generated.inc).
*/

#include "harness.h"
#include <math.h>
#include <string.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define NUMBEROF(array) ((long)(sizeof(array) / sizeof((array)[0])))
#define TICKS_PER_SECOND 30
#define MAXIMUM_LOCAL_PLAYERS 4

typedef unsigned int pixel32;
typedef struct { short x0, y0, x1, y1; } rectangle2d;
struct bitmap_data { short width; short height; void *base_address; void *hardware_format; };
struct render_camera { rectangle2d viewport_bounds; };

#include "structures.inc"

/* ---------- the machine, the textures given to its GPU, and its log */
static long fake_rebuilt;
static void bitmap_rebuild(struct bitmap_data *bitmap) { fake_rebuilt++; bitmap->hardware_format = bitmap; }
static unsigned long fake_milliseconds;
static unsigned long system_milliseconds(void) { return fake_milliseconds; }
static unsigned long long fake_microseconds;
static unsigned long long platform_shared_clock_microseconds(void) { return fake_microseconds += 10; }
static void platform_log(char const *format, ...) { }
static real *glassed_map_heights;
static unsigned char *glassed_map_picture, *glassed_map_glow, *glassed_map_land;
void glassed_map_picture_place(real camera_x, real camera_y, real camera_z, real half_x, real half_y, real x, real y,
	real z, real *across, real *down);
void glassed_map_layout_make(real view_width, real view_height, real box_width, real box_height,
	struct glassed_map_layout *layout);

/* ---------- the lines drawn */
static long fake_line_count;
static real fake_line[4096][4];
static void glassed_map_line(struct glassed_map_view const *view, real x0, real y0, real x1, real y1, pixel32 color)
{
	if (fake_line_count < 4096)
	{
		fake_line[fake_line_count][0] = x0;
		fake_line[fake_line_count][1] = y0;
		fake_line[fake_line_count][2] = x1;
		fake_line[fake_line_count][3] = y1;
	}
	fake_line_count++;
}
static real fake_lines_length(void)
{
	real length = 0.0f;
	long index;

	for (index = 0; index < MIN(fake_line_count, 4096); index++)
	{
		length += sqrtf((fake_line[index][2] - fake_line[index][0]) * (fake_line[index][2] - fake_line[index][0]) +
			(fake_line[index][3] - fake_line[index][1]) * (fake_line[index][3] - fake_line[index][1]));
	}
	return length;
}

/* ---------- the game: one local player, the scoreboard's control, and what its frame draws */
enum { _gamepad_binary_button_back = 0 };
enum { game_engine_mode_postgame_delay = 1 };
struct gamepad_state { unsigned char buttons[4]; };
struct player_datum { long unit_index; };
struct royale_glassed_config { real land_minimum[2]; real land_maximum[2]; };
struct glassed_screen_model { short count; };
struct scoreboard_view { boolean pinned; };
static struct { short local_player_index; struct render_camera camera; long frame_index; } render = { 0, { { 0, 0, 853, 480 } } };
static struct { real hud_message_timers[MAXIMUM_LOCAL_PLAYERS]; short postgame_state; } game_engine_globals;
static struct gamepad_state fake_pads[MAXIMUM_LOCAL_PLAYERS];
static struct player_datum fake_player;
static struct scoreboard_view fake_scoreboards[MAXIMUM_LOCAL_PLAYERS];
static real fake_elapsed = 1.0f / 30.0f;
static struct royale_glassed_config fake_config = { { -80.5f, -80.0f }, { 102.5f, 76.5f } };
static int fake_engine_there, *game_engine = &fake_engine_there, *hud_globals = &fake_engine_there;
static boolean fake_glassed;
static short fake_phase;
static long fake_maps, fake_scores;
static long fake_maps_of[MAXIMUM_LOCAL_PLAYERS], fake_scores_of[MAXIMUM_LOCAL_PLAYERS];
static real fake_map_alpha, fake_first_alpha;
static long local_player_get_player_index(short local_player_index) { return 0x12340000L + local_player_index; }
static long local_player_get_next(long after) { return after == NONE ? 0 : NONE; }
static struct player_datum *player_get(long player_index) { return &fake_player; }
static boolean network_coop_active(void) { return FALSE; }
static boolean campaign_score_hud_active(void) { return FALSE; }
static void internal_rasterize_target_name(long player_index) { }
static struct gamepad_state const *input_get_gamepad_state(long index) { return &fake_pads[index]; }
static struct scoreboard_view *scoreboard_view_get(long local_player_index) { return &fake_scoreboards[local_player_index]; }
static real main_get_seconds_elapsed(void) { return fake_elapsed; }
static real linear_to_non_linear_alpha(real alpha) { return alpha; }
static void game_engine_rasterize_in_game_score(long player_index, real alpha)
{
	fake_scores++;
	fake_scores_of[player_index - 0x12340000L]++;
}
static void game_engine_scoreboard_closed(long local_player_index) { }
static long fake_speakers;
static void game_engine_rasterize_voice_speakers(void) { fake_speakers++; }
static boolean royale_active(void) { return TRUE; }
static boolean royale_glassed(void) { return fake_glassed; }
static short royale_phase(void) { return fake_phase; }
static long royale_match_time(void) { return 0; }
static boolean glassed_map_logs(void) { return TRUE; }
static struct royale_glassed_config const *royale_glassed_config_get(void) { return &fake_config; }
static long hud_get_font_index(void) { return 0; }
static boolean glassed_screen_model_build(short local_player_index, struct glassed_screen_model *model) { return TRUE; }
static struct bitmap_data *glassed_map_island(struct glassed_map_box *box, real *across, real *down)
{
	box->width = 193.0f;
	box->height = 166.5f;
	*across = *down = 1.0f;
	return NULL;
}
static void glassed_map_screen(struct glassed_map_view *view, struct glassed_screen_model const *model, real across,
	real down)
{
	fake_maps++;
	fake_maps_of[view->local_player_index]++;
	fake_map_alpha = view->alpha;
	if (fake_maps == 1)
		fake_first_alpha = view->alpha;
}

/* ---------- the markers drawn */
enum { GLASSED_SCREEN_MARKER_YOU = 0, GLASSED_SCREEN_MARKER_SQUAD, GLASSED_SCREEN_MARKER_BEACON,
	GLASSED_SCREEN_MARKER_GULAG, GLASSED_SCREEN_MARKER_POD, GLASSED_SCREEN_MARKER_HUNTERS,
	GLASSED_SCREEN_MARKER_PRIZE };
enum { GLASSED_SCREEN_SQUAD_DOWNED_BIT = 0 };
enum { GLASSED_SCREEN_BEACON_TAKEN_BIT = 0, GLASSED_SCREEN_BEACON_CALLED_BIT };
enum { GLASSED_SCREEN_GULAG_CLOSED_BIT = 0 };
struct glassed_map_sprite { int unused; };
struct glassed_screen_marker { short kind; real facing; short flags; };
static struct glassed_map_sprite const glassed_map_arrow, glassed_map_beacon, glassed_map_skull, glassed_map_crown,
	glassed_map_pod;
static struct glassed_map_sprite const *fake_sprite;
static real fake_turn;
static pixel32 fake_color;
static pixel32 glassed_map_color(struct glassed_map_view const *view, pixel32 color, real alpha) { return color; }
static void glassed_map_triangle(struct glassed_map_view const *view, real x, real y, real size) { }
static void glassed_map_sprite_draw(struct glassed_map_sprite const *sprite, real x, real y, real size, real turn,
	pixel32 color)
{
	fake_sprite = sprite;
	fake_turn = turn;
	fake_color = color;
}

#include "generated.inc"

static void fake_game(boolean glassed, short phase)
{
	memset(&game_engine_globals, 0, sizeof(game_engine_globals));
	memset(glassed_map_held, 0, sizeof(glassed_map_held));
	memset(glassed_map_presses, 0, sizeof(glassed_map_presses));
	memset(fake_maps_of, 0, sizeof(fake_maps_of));
	memset(fake_scores_of, 0, sizeof(fake_scores_of));
	fake_glassed = glassed;
	fake_phase = phase;
	fake_maps = fake_scores = 0;
}

/* so many frames, the scoreboard's control held in them or not */
static void fake_frames(short count, boolean held)
{
	fake_pads[0].buttons[_gamepad_binary_button_back] = (unsigned char)held;
	while (count-- > 0)
		game_engine_post_rasterize_in_game();
}

/* ... for so long, at the frame rate set, forgetting what was drawn before */
static void fake_seconds(real seconds, boolean held)
{
	fake_maps = fake_scores = 0;
	fake_frames((short)(seconds / fake_elapsed + 0.5f), held);
}

/* b30's land box (port/assets/glassed/b30.toml) */
static real const land_minimum[2] = { -80.5f, -80.0f };
static real const land_maximum[2] = { 102.5f, 76.5f };

static unsigned int fake_island[GLASSED_MAP_TEXTURE * GLASSED_MAP_TEXTURE];
static unsigned int fake_wash[GLASSED_MAP_WASH_TEXTURE * GLASSED_MAP_WASH_TEXTURE];
static struct bitmap_data fake_island_bitmap = { GLASSED_MAP_TEXTURE, GLASSED_MAP_TEXTURE, fake_island };
static struct bitmap_data fake_wash_bitmap = { GLASSED_MAP_WASH_TEXTURE, GLASSED_MAP_WASH_TEXTURE, fake_wash };
static real fake_heights[GLASSED_MAP_GROUND_MOST * GLASSED_MAP_GROUND_MOST];
static unsigned char fake_glow[GLASSED_MAP_HALF * GLASSED_MAP_HALF];
static unsigned char fake_land[GLASSED_MAP_HALF * GLASSED_MAP_HALF];

/* a map with no picture, its ground sampled every unit */
static void fake_map(void)
{
	memset(&glassed_map, 0, sizeof(glassed_map));
	glassed_map_box_make(land_minimum, land_maximum, GLASSED_MAP_MARGIN, GLASSED_MAP_TEXELS, &glassed_map.box);
	glassed_map.ground_step = 1.0f;
	glassed_map.ground_x = (short)ceilf(glassed_map.box.width);
	glassed_map.ground_y = (short)ceilf(glassed_map.box.height);
	glassed_map.height_top = 25.0f;
	glassed_map.island = &fake_island_bitmap;
	glassed_map.wash = &fake_wash_bitmap;
	glassed_map.stage = _glassed_map_ready;
	glassed_map.land_made = TRUE;
	glassed_map_heights = fake_heights;
	glassed_map_glow = fake_glow;
	glassed_map_land = fake_land;
	memset(fake_land, 255, sizeof(fake_land));
	fake_rebuilt = 0;
	fake_milliseconds = 5000;
}

/* the red asked for in so many frames */
static struct bitmap_data *fake_wash_frames(short count, boolean everything, real radius)
{
	struct bitmap_data *wash = NULL;

	while (count-- > 0)
		wash = glassed_map_wash(everything, 0.0f, 0.5f, radius);
	return wash;
}

/* the view the screen is drawn in, as glassed_map_draw makes it */
static void fake_view(struct glassed_map_view *view, real width, real height)
{
	memset(view, 0, sizeof(*view));
	view->alpha = 1.0f;
	view->box = glassed_map.box;
	view->land_minimum[0] = land_minimum[0];
	view->land_minimum[1] = land_minimum[1];
	view->land_maximum[0] = land_maximum[0];
	view->land_maximum[1] = land_maximum[1];
	glassed_map_layout_make(width, height, view->box.width, view->box.height, &view->layout);
}

static boolean near_to(real a, real b, real within) { return fabsf(a - b) <= within; }

/* a shade row's kept bytes: the minor lines in the cyan's, the major, the coast */
static unsigned char const *kept(short x, short y)
{
	return (unsigned char const *)&fake_island[(long)y * GLASSED_MAP_TEXTURE + x];
}

/* the most of a line at a texel or the one to each side of it: where its
middle falls */
static short line_at(short x, short y, short byte_index)
{
	return (short)MAX(MAX(kept(x - 1, y)[byte_index], kept(x, y)[byte_index]), kept(x + 1, y)[byte_index]);
}

/* the texel over a world x */
static short texel_at(real world_x)
{
	return (short)((world_x - glassed_map.box.x0) * glassed_map.box.texels_per_unit);
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";

	CASE("box")
	{
		struct glassed_map_box box;
		real none[2] = { 0.0f, 0.0f };

		CHECK(glassed_map_box_make(land_minimum, land_maximum, 5.0f, 1000, &box), "b30's land box refused");
		CHECK(near_to(box.x0, -85.5f, 0.001f) && near_to(box.y1, 81.5f, 0.001f), "the box's north-west corner %f %f",
			box.x0, box.y1);
		CHECK(near_to(box.width, 193.0f, 0.001f) && near_to(box.height, 166.5f, 0.001f), "the box's size %f %f",
			box.width, box.height);
		CHECK(box.texels_x == 1000 && box.texels_y == 863, "the texels %d %d", box.texels_x, box.texels_y);
		CHECK(!glassed_map_box_make(none, none, 5.0f, 1000, &box), "a land box of no size taken");
		return 0;
	}
	CASE("place")
	{
		/* a world point through the map's model, onto the map's box, and
		into the view: the same place as the world's own (the names'), and
		as the texel of the island's texture made for it */
		static real const points[][2] = { { -80.5f, 76.5f }, { 102.5f, -80.0f }, { 11.0f, -1.75f }, { -53.5f, 42.9f },
			{ 65.7f, 45.1f }, { -49.4f, -64.3f } };
		struct glassed_map_view view;
		short index;

		fake_map();
		fake_view(&view, 853.0f, 480.0f);
		for (index = 0; index < NUMBEROF(points); index++)
		{
			real u, v, across, down, model_x, model_y, world_x, world_y;

			CHECK(glassed_screen_map_point(land_minimum, land_maximum, points[index][0], points[index][1], &u, &v),
				"the model's point");
			glassed_map_place(land_minimum, land_maximum, &view.box, u, v, &across, &down);
			CHECK(near_to(across * view.box.width + view.box.x0, points[index][0], 0.01f) &&
				near_to(view.box.y1 - down * view.box.height, points[index][1], 0.01f),
				"the world's %.1f %.1f on the map at %.4f %.4f", points[index][0], points[index][1], across, down);
			glassed_map_model_point(&view, u, v, &model_x, &model_y);
			glassed_map_world_point(&view, points[index][0], points[index][1], &world_x, &world_y);
			CHECK(near_to(model_x, world_x, 0.05f) && near_to(model_y, world_y, 0.05f),
				"a marker at %.2f %.2f, the same place's name at %.2f %.2f", model_x, model_y, world_x, world_y);
			CHECK(near_to((model_x - view.layout.map_x0) / (view.layout.map_x1 - view.layout.map_x0) *
				(real)view.box.texels_x, (points[index][0] - view.box.x0) * view.box.texels_per_unit, 1.0f),
				"a marker off the island's texture's texel");
		}
		/* (the north-west corner's is up and to the left of the south-east's) */
		{
			real west, north, east, south;

			glassed_map_world_point(&view, -80.5f, 76.5f, &west, &north);
			glassed_map_world_point(&view, 102.5f, -80.0f, &east, &south);
			CHECK(west < east && north < south, "the north not up");
		}
		return 0;
	}
	CASE("off-map")
	{
		/* a player riding in from over the sea: at the map's edge, not over the words beside it */
		struct glassed_map_view view;
		real x, y;

		fake_map();
		fake_view(&view, 853.0f, 480.0f);
		glassed_map_world_point(&view, 160.0f, -40.0f, &x, &y);
		CHECK(x > view.layout.map_x1, "the place was to be off the map");
		glassed_map_keep(&view, &x, &y);
		CHECK(x < view.layout.map_x1 && x > view.layout.map_x1 - 20.0f, "a marker off the map at %.1f", x);
		return 0;
	}
	CASE("picture")
	{
		/* the camera 190 up over the middle, the map's box just in view at the sea's level */
		real across, down;

		glassed_map_picture_place(11.0f, -1.75f, 190.0f, 0.5f, 0.4f, 11.0f, -1.75f, 12.0f, &across, &down);
		CHECK(near_to(across, 0.5f, 0.0001f) && near_to(down, 0.5f, 0.0001f), "under the camera not the middle");
		glassed_map_picture_place(11.0f, -1.75f, 190.0f, 0.5f, 0.4f, 11.0f + 95.0f, -1.75f + 76.0f, 0.0f, &across, &down);
		CHECK(near_to(across, 1.0f, 0.0001f) && near_to(down, 0.0f, 0.0001f), "the north-east corner at %f %f", across,
			down);
		/* (the same place 20 up is nearer, so farther out) */
		glassed_map_picture_place(11.0f, -1.75f, 190.0f, 0.5f, 0.4f, 11.0f + 85.0f, -1.75f, 20.0f, &across, &down);
		CHECK(near_to(across, 1.0f, 0.0001f), "high ground not farther out: %f", across);
		return 0;
	}
	CASE("contours")
	{
		/* a ramp rising a fifth of a unit a unit to the east, from 2 under
		the sea at the box's west edge: the row the game makes has its minor
		lines every 6 from 1.5, half as strong as its major ones every 15,
		and its coast at the sea's level */
		long column, row;
		short level, y = 400;
		short between;

		fake_map();
		for (row = 0; row < glassed_map.ground_y; row++)
		{
			for (column = 0; column < glassed_map.ground_x; column++)
				fake_heights[row * glassed_map.ground_x + column] = -2.0f + 0.2f * ((real)column + 0.5f);
		}
		glassed_map_shade_lines_row(y);
#define RAMP_X(height) (glassed_map.box.x0 + ((height) + 2.0f) / 0.2f)
		for (level = 0; level < 5; level++)
		{
			real height = 1.5f + 6.0f * (real)level;
			short on = line_at(texel_at(RAMP_X(height)), y, 0);

			between = kept(texel_at(RAMP_X(height + 2.0f)), y)[0];
			CHECK(on > between + 30, "no minor line at height %.1f: %d on it, %d beside it", height, on, between);
		}
		for (level = 0; level < 3; level++)
		{
			real height = 1.5f + 15.0f * (real)level;

			CHECK(line_at(texel_at(RAMP_X(height)), y, 2) > 180, "no major line at height %.1f: %d", height,
				line_at(texel_at(RAMP_X(height)), y, 2));
		}
		CHECK(kept(texel_at(RAMP_X(7.5f)), y)[2] == 0 && kept(texel_at(RAMP_X(13.5f)), y)[2] == 0,
			"a major line at a minor one's height");
		CHECK(kept(texel_at(RAMP_X(10.5f)), y)[0] < kept(texel_at(RAMP_X(7.5f)), y)[0], "a minor line at height 10.5");
		CHECK(kept(texel_at(RAMP_X(0.0f)), y)[3] > 200, "the coast not lit at the sea's level: %d",
			kept(texel_at(RAMP_X(0.0f)), y)[3]);
		CHECK(kept(texel_at(RAMP_X(1.5f)), y)[3] == 0, "the coast lit inland");
		CHECK(kept(texel_at(RAMP_X(-1.0f)), y)[1] == 0, "the sea filled");
		/* (the strengths: a minor line over the fill beside it, against a whole one) */
		{
			real fill = (real)kept(texel_at(RAMP_X(10.5f)), y)[1] / 255.0f;
			real line = (real)line_at(texel_at(RAMP_X(7.5f)), y, 1) / 255.0f;
			real strength = (line - fill) / (1.0f - fill) / ((real)line_at(texel_at(RAMP_X(16.5f)), y, 2) / 255.0f);

			CHECK(strength > 0.3f && strength < 0.65f, "a minor line %.2f as strong as a major one", strength);
		}
		return 0;
	}
	CASE("wash")
	{
		/* a ring about the box's west edge's middle, 60 units of reach */
		struct glassed_map_box const *box;
		short y;

		fake_map();
		box = &glassed_map.box;
		y = (short)(0.5f * box->texels_y / 2.0f);
#define WASH(world) (fake_wash[(long)y * GLASSED_MAP_WASH_TEXTURE + (short)((world) * box->texels_per_unit / 2.0f)] >> 24)
		CHECK(!fake_wash_frames(1, FALSE, 60.0f) && !fake_rebuilt, "the red made in one frame");
		CHECK(fake_wash_frames(19, FALSE, 60.0f) == &fake_wash_bitmap && fake_rebuilt == 1, "no red made");
		CHECK(WASH(58.0f) == 60, "ground 2 inside the fire not red: %u", (unsigned)WASH(58.0f));
		CHECK(WASH(62.0f) == 0, "ground 2 ahead of the fire red: %u", (unsigned)WASH(62.0f));
		/* made again once a second, no sooner */
		fake_milliseconds += 999;
		fake_wash_frames(20, FALSE, 80.0f);
		CHECK(fake_rebuilt == 1 && WASH(70.0f) == 0, "made again within the second");
		fake_milliseconds += 1;
		fake_wash_frames(20, FALSE, 80.0f);
		CHECK(fake_rebuilt == 2 && WASH(70.0f) == 60, "not made again after a second");
		fake_milliseconds += 1000;
		fake_wash_frames(20, TRUE, 0.0f);
		CHECK(WASH(180.0f) == 60, "everything glassed, and not all red");
		/* (the sea is never red) */
		memset(fake_land, 0, sizeof(fake_land));
		fake_milliseconds += 1000;
		fake_wash_frames(20, TRUE, 0.0f);
		CHECK(WASH(180.0f) == 0, "the sea red");
		return 0;
	}
	CASE("ring")
	{
		/* a ring across the map past a marker: each piece on the ring, on
		the map and clear of the marker; dashed, with its gaps */
		struct glassed_map_view view;
		struct glassed_map_layout const *layout = &view.layout;
		real whole, dashed, center_x, center_y, radius = 300.0f;
		long index;

		fake_map();
		fake_view(&view, 853.0f, 480.0f);
		center_x = layout->map_x0 - 100.0f;
		center_y = 0.5f * (layout->map_y0 + layout->map_y1);
		glassed_map_gap_add(&view, center_x + radius, center_y, 17.0f);
		fake_line_count = 0;
		glassed_map_ring(&view, center_x, center_y, radius, FALSE, 0);
		whole = fake_lines_length();
		CHECK(fake_line_count > 4 && whole > 300.0f, "no ring drawn: %ld pieces, %.1f long", fake_line_count, whole);
		for (index = 0; index < fake_line_count; index++)
		{
			real x = fake_line[index][0], y = fake_line[index][1];
			real from = sqrtf((x - center_x) * (x - center_x) + (y - center_y) * (y - center_y));
			real middle_x = 0.5f * (x + fake_line[index][2]), middle_y = 0.5f * (y + fake_line[index][3]);
			real gap_x = middle_x - (center_x + radius), gap_y = middle_y - center_y;

			CHECK(near_to(from, radius, 0.5f), "a piece %.2f from the ring's point", from);
			CHECK(x >= layout->map_x0 && x <= layout->map_x1 && y >= layout->map_y0 && y <= layout->map_y1,
				"a piece off the map at %.1f %.1f", x, y);
			CHECK(sqrtf(gap_x * gap_x + gap_y * gap_y) > 8.0f, "a piece through a marker");
		}
		CHECK(fake_line_count < 60, "the ring in %ld pieces", fake_line_count);
		fake_line_count = 0;
		glassed_map_ring(&view, center_x, center_y, radius, TRUE, 0);
		dashed = fake_lines_length();
		CHECK(dashed > 0.4f * whole && dashed < 0.7f * whole, "dashed, %.1f long of %.1f", dashed, whole);
		return 0;
	}
	CASE("names")
	{
		/* a name moved clear of a standing marker, left where it is as the
		marker goes by a little or leaves, and under a player's marker not
		moved at all */
		struct glassed_map_view view;
		struct glassed_map_label *label = &view.labels[0];
		real home_x = 400.0f, home_y = 200.0f, x, y;
		short at = 0, then;

		fake_map();
		fake_view(&view, 853.0f, 480.0f);
		x = home_x;
		y = home_y;
		at = glassed_map_name_place(&view, at, &x, &y, 40.0f, 8.0f);
		CHECK(at == 0 && x == home_x && y == home_y, "a name with nothing about it moved");
		glassed_map_label_add(&view, home_x - 10.0f, home_y - 8.0f, home_x + 10.0f, home_y + 8.0f, FALSE);
		at = glassed_map_name_place(&view, at, &x, &y, 40.0f, 8.0f);
		CHECK(glassed_map_name_room(&view, x, y, 40.0f, 8.0f, FALSE) >= 3.0f, "a name left on a standing marker");
		CHECK(fabsf(x - home_x) < 30.0f && fabsf(y - home_y) < 30.0f, "a name moved %.1f %.1f away", x - home_x, y - home_y);
		then = at;
		label->y0 -= 2.0f;
		label->y1 += 2.0f;
		x = home_x;
		y = home_y;
		at = glassed_map_name_place(&view, at, &x, &y, 40.0f, 8.0f);
		CHECK(at == then, "a name moved again before it was touched");
		view.label_count = 0;
		x = home_x;
		y = home_y;
		at = glassed_map_name_place(&view, at, &x, &y, 40.0f, 8.0f);
		CHECK(at == then, "a name moved back as the marker left");
		glassed_map_label_add(&view, x - 10.0f, y - 8.0f, x + 10.0f, y + 8.0f, TRUE);
		x = home_x;
		y = home_y;
		at = glassed_map_name_place(&view, at, &x, &y, 40.0f, 8.0f);
		CHECK(at == then, "a name moved for a player passing");
		CHECK(glassed_map_name_room(&view, x, y, 40.0f, 8.0f, TRUE) < 0.0f, "the player passing over it not seen");
		/* (by the map's edge: never off it) */
		view.label_count = 0;
		x = view.layout.map_x0 + 41.0f;
		y = view.layout.map_y0 + 9.0f;
		glassed_map_label_add(&view, x - 10.0f, y - 8.0f, x + 10.0f, y + 8.0f, FALSE);
		glassed_map_name_place(&view, 0, &x, &y, 40.0f, 8.0f);
		CHECK(x - 40.0f >= view.layout.map_x0 && y - 8.0f >= view.layout.map_y0, "a name moved off the map");
		return 0;
	}
	CASE("facing")
	{
		/* the viewer's arrow: the way its point goes (it points down with
		no turn, and is turned clockwise) is the way the same step in the
		world goes over the map, the north up */
		short degrees;

		fake_map();
		for (degrees = 0; degrees < 360; degrees += 15)
		{
			struct glassed_map_view view;
			struct glassed_screen_marker marker;
			real from_x, from_y, to_x, to_y, facing = (real)degrees * 0.017453293f;

			fake_view(&view, 853.0f, 480.0f);
			memset(&marker, 0, sizeof(marker));
			marker.kind = GLASSED_SCREEN_MARKER_YOU;
			marker.facing = facing;
			fake_sprite = NULL;
			glassed_map_marker(&view, &marker, 100.0f, 100.0f);
			CHECK(fake_sprite == &glassed_map_arrow, "the viewer's marker not the arrow");
			glassed_map_world_point(&view, 0.0f, 0.0f, &from_x, &from_y);
			glassed_map_world_point(&view, 10.0f * cosf(facing), 10.0f * sinf(facing), &to_x, &to_y);
			to_x = (to_x - from_x) / (10.0f * view.layout.units_per_world);
			to_y = (to_y - from_y) / (10.0f * view.layout.units_per_world);
			CHECK(near_to(-sinf(fake_turn), to_x, 0.01f) && near_to(cosf(fake_turn), to_y, 0.01f),
				"facing %d degrees the arrow points %.2f %.2f, the way is %.2f %.2f", degrees, -sinf(fake_turn),
				cosf(fake_turn), to_x, to_y);
			if (degrees == 90)
				CHECK(to_y < -0.99f, "the north not up");
		}
		return 0;
	}
	CASE("fire-metres")
	{
		/* b30's ring at its start, and a player on the east beach: far from
		the fire, however near the island's bounds are */
		CHECK(glassed_map_fire_metres(-140.0f, 42.7f, 60.3f, 62.0f, -6.0f) == 450, "the fire %ldm away",
			glassed_map_fire_metres(-140.0f, 42.7f, 60.3f, 62.0f, -6.0f));
		CHECK(glassed_map_fire_metres(-140.0f, 42.7f, 60.3f, -69.7f, 42.7f) == 30, "10 units ahead of the fire %ldm",
			glassed_map_fire_metres(-140.0f, 42.7f, 60.3f, -69.7f, 42.7f));
		CHECK(glassed_map_fire_metres(-140.0f, 42.7f, 60.3f, -100.0f, 42.7f) == 0, "inside the fire, and some way off it");
		return 0;
	}
	CASE("layout")
	{
		/* the views: 1080p, 1440 by 900, a phone's 2400 by 1080, 4:3, and
		split screen's halves and quarters */
		static struct { real width, height; boolean compact; } const views[] =
		{
			{ 853.0f, 480.0f, FALSE }, { 768.0f, 480.0f, FALSE }, { 1067.0f, 480.0f, FALSE }, { 640.0f, 480.0f, FALSE },
			{ 853.0f, 240.0f, TRUE }, { 1067.0f, 240.0f, TRUE }, { 426.0f, 240.0f, TRUE }, { 426.0f, 480.0f, TRUE },
			{ 320.0f, 240.0f, TRUE }
		};
		short index;

		for (index = 0; index < NUMBEROF(views); index++)
		{
			struct glassed_map_layout layout;
			real width = views[index].width, height = views[index].height;

			glassed_map_layout_make(width, height, 193.0f, 166.5f, &layout);
			CHECK(layout.compact == views[index].compact, "%.0f x %.0f compact %d", width, height, layout.compact);
			CHECK(layout.x0 >= 0.0f && layout.y0 >= 0.0f && layout.x1 <= width && layout.y1 <= height,
				"%.0f x %.0f: the panel %.1f %.1f to %.1f %.1f", width, height, layout.x0, layout.y0, layout.x1, layout.y1);
			CHECK(layout.map_x0 > layout.x0 && layout.map_y0 > layout.y0 && layout.map_x1 < layout.x1 &&
				layout.map_y1 < layout.y1, "%.0f x %.0f: the map outside the panel", width, height);
			CHECK(near_to((layout.map_x1 - layout.map_x0) / (layout.map_y1 - layout.map_y0), 193.0f / 166.5f, 0.001f),
				"%.0f x %.0f: the map out of shape", width, height);
			CHECK(layout.column_x0 > layout.map_x1 && layout.column_x1 <= layout.x1, "%.0f x %.0f: the words over the map",
				width, height);
			CHECK(layout.text >= 0.59f, "%.0f x %.0f: words %.2f the HUD's", width, height, layout.text);
		}
		return 0;
	}
	CASE("shown")
	{
		short phase;

		for (phase = ROYALE_PHASE_NONE; phase <= ROYALE_PHASE_RESULTS; phase++)
		{
			CHECK(!glassed_map_shown(FALSE, phase), "shown in Royale, phase %d", phase);
			CHECK(glassed_map_shown(TRUE, phase) == (phase != ROYALE_PHASE_NONE && phase != ROYALE_PHASE_RESULTS),
				"shown in phase %d: %d", phase, glassed_map_shown(TRUE, phase));
		}
		return 0;
	}
	CASE("held-glassed")
	{
		/* the scoreboard's control through the game's own frame: nothing, then held (the map, never the scores), then let go */
		fake_game(TRUE, ROYALE_PHASE_PLAY);
		fake_frames(30, FALSE);
		CHECK(!fake_maps && !fake_scores, "something shown with the control let go: %ld maps, %ld scores", fake_maps,
			fake_scores);
		fake_frames(60, TRUE);
		CHECK(fake_maps >= 53 && fake_maps <= 54, "held for 60 frames, the map drawn in %ld", fake_maps);
		CHECK(!fake_scores, "the scores drawn over the map: %ld", fake_scores);
		CHECK(fake_first_alpha < 0.1f, "the map at %.2f in its first frame", fake_first_alpha);
		CHECK(near_to(fake_map_alpha, 1.0f, 0.001f), "held for two seconds, the map at %.2f", fake_map_alpha);
		fake_frames(60, FALSE);
		CHECK(fake_maps > 60 && fake_maps < 84, "the map not faded out in a second: drawn in %ld frames", fake_maps);
		CHECK(glassed_map_held[0].frames == 0, "the map's cost not written once it is let go");
		return 0;
	}
	CASE("tap-hold")
	{
		/* a quick tap, then held: the scores from its first frame to the last, never the map; then a plain hold is the map
		again. The same at any frame rate */
		static real const rates[] = { 20.0f, 30.0f, 60.0f, 144.0f, 500.0f };
		short index;

		for (index = 0; index < NUMBEROF(rates); index++)
		{
			real rate = rates[index];

			fake_game(TRUE, ROYALE_PHASE_PLAY);
			fake_elapsed = 1.0f / rate;
			fake_seconds(0.1f, TRUE);
			CHECK(!fake_maps && !fake_scores, "%.0f a second: a tap has %ld maps, %ld scores up", rate, fake_maps,
				fake_scores);
			fake_seconds(0.2f, FALSE);
			CHECK(!fake_maps && !fake_scores, "%.0f a second: after a tap, %ld maps, %ld scores", rate, fake_maps,
				fake_scores);
			/* (a frame of no time, the fade not begun) */
			fake_elapsed = 0.0f;
			fake_frames(1, TRUE);
			fake_elapsed = 1.0f / rate;
			fake_seconds(1.0f, TRUE);
			CHECK(!fake_maps && fake_scores >= (long)rate - 1, "%.0f a second: held after a tap, %ld maps, %ld scores", rate,
				fake_maps, fake_scores);
			fake_seconds(1.0f, FALSE);
			CHECK(!fake_maps && fake_scores > 0 && fake_scores < (long)(0.6f * rate),
				"%.0f a second: let go of, %ld maps, %ld scores", rate, fake_maps, fake_scores);
			fake_seconds(1.0f, TRUE);
			CHECK(!fake_scores && fake_maps > (long)(0.75f * rate), "%.0f a second: the next hold, %ld maps, %ld scores", rate,
				fake_maps, fake_scores);
		}
		return 0;
	}
	CASE("tap-alone")
	{
		/* a tap with nothing after it shows nothing; a hold too long after one, or after another hold, is the map */
		fake_game(TRUE, ROYALE_PHASE_PLAY);
		fake_seconds(0.1f, TRUE);
		fake_seconds(0.4f, FALSE);
		CHECK(!fake_maps && !fake_scores, "a tap alone: %ld maps, %ld scores", fake_maps, fake_scores);
		fake_seconds(1.0f, TRUE);
		CHECK(fake_maps && !fake_scores, "long after a tap: %ld maps, %ld scores", fake_maps, fake_scores);
		fake_seconds(0.2f, FALSE);
		fake_seconds(0.5f, TRUE);
		CHECK(fake_maps == 15 && !fake_scores, "a hold soon after a hold: %ld maps of 15, %ld scores", fake_maps, fake_scores);
		fake_seconds(1.0f, FALSE);
		fake_seconds(0.1f, TRUE);
		CHECK(!fake_maps && !fake_scores, "a tap after the map has gone: %ld maps, %ld scores", fake_maps, fake_scores);
		return 0;
	}
	CASE("tap-quiet")
	{
		/* a press that may be a tap fades nothing in: the players' names stay (game_engine_scoreboard_alpha) and so does
		the list of who is talking, drawn every frame; and after the scores the next hold's map begins at its start */
		short frame;

		fake_game(TRUE, ROYALE_PHASE_PLAY);
		fake_speakers = 0;
		for (frame = 0; frame < 12; frame++)
		{
			fake_frames(1, frame < 4);
			CHECK(game_engine_globals.hud_message_timers[0] == 0.0f, "a tap fades the names out: %.2f",
				game_engine_globals.hud_message_timers[0]);
		}
		CHECK(fake_speakers == 12, "a tap takes the list of who is talking away for %ld frames", 12 - fake_speakers);
		fake_frames(30, TRUE);
		fake_frames(3, FALSE);
		fake_frames(3, TRUE);
		fake_frames(3, FALSE);
		fake_seconds(1.0f, TRUE);
		CHECK(fake_scores && !fake_maps, "held after a tap: %ld maps, %ld scores", fake_maps, fake_scores);
		fake_frames(5, FALSE);
		fake_seconds(1.0f, TRUE);
		CHECK(fake_maps && !fake_scores && fake_first_alpha < 0.1f, "soon after the scores the map at %.2f in its first frame, "
			"%ld scores", fake_first_alpha, fake_scores);
		return 0;
	}
	CASE("tap-split")
	{
		/* two players' own controls: one taps and holds while the other holds */
		short frame;

		fake_game(TRUE, ROYALE_PHASE_PLAY);
		for (frame = 0; frame < 60; frame++)
		{
			fake_pads[0].buttons[_gamepad_binary_button_back] = frame >= 10;
			fake_pads[1].buttons[_gamepad_binary_button_back] = frame < 3 || frame >= 7;
			for (render.local_player_index = 0; render.local_player_index < 2; render.local_player_index++)
				game_engine_post_rasterize_in_game();
		}
		CHECK(fake_maps_of[0] > 40 && !fake_scores_of[0], "the first, who held: %ld maps, %ld scores", fake_maps_of[0],
			fake_scores_of[0]);
		CHECK(!fake_maps_of[1] && fake_scores_of[1] == 53, "the second, who tapped first: %ld maps, %ld scores of 53",
			fake_maps_of[1], fake_scores_of[1]);
		return 0;
	}
	CASE("held-royale")
	{
		fake_game(FALSE, ROYALE_PHASE_PLAY);
		fake_frames(60, TRUE);
		CHECK(!fake_maps, "the map drawn in Royale in %ld frames", fake_maps);
		CHECK(fake_scores == 60, "Royale's scores drawn in %ld of 60 frames", fake_scores);
		CHECK(!glassed_map_presses[0].held, "Royale's control kept for the map");
		return 0;
	}
	CASE("held-results")
	{
		fake_game(TRUE, ROYALE_PHASE_RESULTS);
		fake_frames(60, TRUE);
		CHECK(!fake_maps && fake_scores == 60, "the results: %ld maps, %ld scores", fake_maps, fake_scores);
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
