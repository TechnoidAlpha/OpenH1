/* glassed_map.h: Glassed's map screen, held to look (port/linux/game/glassed_map.c, glassed_map_screen.c)

While a player of a Glassed game holds the scoreboard's control (Tab, the
controller's Back, the touch controls' Back) their view shows the island's
map in the scoreboard's place, the game going on under it. The markers are
the map model's (glassed_screen.h). The island's picture is made on this
machine as the match starts, from the player's own map: one view of the
island from above and the level's ground heights, nothing shipped and
nothing sent. Every rule a test needs is a plain function of plain values
(tools/harness/tests/test_glassed_map.py). */
#ifndef HALO_GLASSED_MAP_H
#define HALO_GLASSED_MAP_H

#include "cseries.h"
#include "math/real_math.h"

struct render_camera;

/* ---------- the map's box: the land box with a margin of sea about it,
the north up, as a texture (texels from its top left) */

struct glassed_map_box
{
	real x0; /* its west edge */
	real y1; /* its north edge */
	real width; /* world units, west to east */
	real height; /* ... north to south */
	short texels_x; /* the texture's part it fills */
	short texels_y;
	real texels_per_unit;
};

/* FALSE (and nothing set) for a land box with no size */
boolean glassed_map_box_make(real const *land_minimum, real const *land_maximum, real margin, short most_texels,
	struct glassed_map_box *box);
/* a place of the map model's (0 to 1 over the land box, glassed_screen.h)
in the map's box (0 to 1 across it and down it) */
void glassed_map_place(real const *land_minimum, real const *land_maximum, struct glassed_map_box const *box, real u,
	real v, real *across, real *down);
/* where a world point falls in the picture taken from above (0 to 1 across
and down it), the camera at (camera_x, camera_y, camera_z) looking straight
down, the north up, half_x and half_y the tangents of half its angles */
void glassed_map_picture_place(real camera_x, real camera_y, real camera_z, real half_x, real half_y, real x, real y,
	real z, real *across, real *down);
/* how much of a texel (0 to 1) a contour line covers: the lines every step
of height, the first at offset, width texels wide, the ground at height
rising slope (world units a texel) there */
real glassed_map_contour(real height, real slope, real step, real offset, real width);

/* ---------- the screen's rules */

/* the map is what the scoreboard's control shows: a Glassed game, from its
lobby to its end, before the results (phase: enum royale_phase) */
boolean glassed_map_shown(boolean glassed, short phase);

/* a beacon's colour, the HUD's blue, and a supply pod's and the next
surge's, pale; on the map and in the world (royale_hud.c) */
#define GLASSED_MAP_BLUE 0x002896FFUL
#define GLASSED_MAP_NEXT 0x00FFE6E6UL

/* what is said of safe ground, to a player on the island: everything glassed
already, the part of the fire's sweep (0 to 1) its next surge ends at, and
how deep the player is behind the front and behind that surge's (world
units, under 0 ahead of it) */
enum glassed_map_safety
{
	_glassed_map_safety_glassed, /* the whole island is */
	_glassed_map_safety_nowhere, /* the next surge, or the one running, takes the rest */
	_glassed_map_safety_away, /* the way to it */
	_glassed_map_safety_here,
};
short glassed_map_safety(boolean everything, real target, real depth, real target_depth);

/* the way from a local player's place to safe ground, the map's words' and
the HUD's arrow's (royale_hud.c): the fire's own (royale_beam_hud_state: its
way and how far) turned to the nearest land the next surge leaves, where
straight away from the beam may be land that burns as well. FALSE, and
nothing changed, when none is left */
struct royale_beam_hud_state;
boolean glassed_map_safe_way(short local_player_index, real_point3d const *point, struct royale_beam_hud_state *beam);

/* how far (metres) a place is from the fire's front, a ring of a radius
about its point; 0 inside it (the beam's own depth is the nearer of this
and the island's bounds, which glass as well: royale_beam.c) */
long glassed_map_fire_metres(real ring_x, real ring_y, real radius, real x, real y);

/* where the screen's parts are in a view (the HUD's units) */
struct glassed_map_layout
{
	/* (a view with no room for the whole panel at a size to read, split
	screen's: the map alone, the lines of words beside it) */
	boolean compact;
	real scale; /* the panel's units (the whole panel 640 by 480 in a view of that size) */
	real text; /* the words' size (1 the HUD's own) */
	real x0, y0, x1, y1; /* the panel */
	real map_x0, map_y0, map_x1, map_y1; /* the map, its box's shape */
	real units_per_world;
	real column_x0, column_x1, column_y; /* the words beside it */
};
void glassed_map_layout_make(real view_width, real view_height, real box_width, real box_height,
	struct glassed_map_layout *layout);

/* ---------- the module (royale.c's) */

void glassed_map_start(void);
void glassed_map_reset(void);

/* (render.c's render_frame, before a player's window) the island's picture
from above to be drawn now, into an image of its own: its camera, then
glassed_map_view_end once it is drawn; FALSE when none is (nearly always).
A frame's share of the map's making is done here too, or, in a frame that
has no such views (the VR mode's), by glassed_map_frame_without_views */
boolean glassed_map_view_begin(short local_player_index, struct render_camera *camera);
void glassed_map_view_end(void);
void glassed_map_frame_without_views(void);
/* the picture's view is being drawn: no fog, no fire, nothing that moves
(render.c), and no state of the game's moved by it, as a Spartan link feed
(spartan_link_drawing) */
boolean glassed_map_drawing(void);
/* (render_objects.c) ... and leaves this object out: a player, a vehicle, an
item, a supply pod; whatever is not the level's scenery or its devices */
boolean glassed_map_hides_object(long object_index);
/* (xbox_texture_cache.c) ... and was drawn without this texture, still being
read: it is drawn again */
void glassed_map_texture_missing(void);
/* debug.network_test: what the map did and cost goes to the log */
boolean glassed_map_logs(void);

/* the scoreboard's control, a player's own: held, it has the map up; a quick
tap and then a press that is held, the scores, for as long as it is */
enum glassed_map_shows
{
	_glassed_map_shows_nothing, /* (a press that may yet be a tap, or was one) */
	_glassed_map_shows_map,
	_glassed_map_shows_scores,
};
struct glassed_map_press
{
	boolean held;
	boolean tapped; /* the last press was a tap */
	short shows; /* enum glassed_map_shows */
	real seconds; /* since it was pressed, or let go */
};
/* ... as of this frame, seconds after the last */
void glassed_map_press_update(struct glassed_map_press *press, boolean held, real seconds);

/* (game_engine.c's, every frame of a local player's view) the control, for
glassed_map_draw: whether it has something up, as it does in every other
game while it is held; while it has nothing the fade is at its start */
boolean glassed_map_control(short local_player_index, boolean held, real seconds, real *fade);
/* (game_engine.c's, the scoreboard's control held or let go a moment ago)
the map drawn over a local player's view, faded to alpha, or nothing while
the press may be a tap: FALSE, and nothing drawn, when the scores are to
show as ever (every other game, a Glassed game's results, and the press
after a tap) */
boolean glassed_map_draw(short local_player_index, real alpha);
/* (the same, while the control is not held) */
void glassed_map_let_go(short local_player_index);
/* the map is up over a local player's view, as of its last frame: the HUD's
words under it give way (royale_hud.c), never under the scores shown in its
place */
boolean glassed_map_up(short local_player_index);
/* (glassed_map_reset's) nothing of a match's screens kept */
void glassed_map_screen_reset(void);

/* ---------- the island's textures (glassed_map_screen.c's) */

/* the island's texture, NULL until it is made (or in no Glassed game, box
left as it was then), its box, and how far across and down it the island
goes (0 to 1) */
struct bitmap_data *glassed_map_island(struct glassed_map_box *box, real *across, real *down);
/* a soft line's own, clear at its two edges: the rows of it (0 to 1 down it)
between them; NULL before a match's first frame */
struct bitmap_data *glassed_map_line_cut(real *top, real *bottom);
/* the glassed ground's, over the island's as it lies, made again once a
second, over a few frames of being asked for: everything, or what is within
radius (world units) of a place in the map's box (0 to 1 across and down
it); NULL until it is made, which waits for nothing of the island's */
struct bitmap_data *glassed_map_wash(boolean everything, real across, real down, real radius);

#endif
