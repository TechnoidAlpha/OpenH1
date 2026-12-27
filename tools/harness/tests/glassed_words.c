/*
GLASSED_WORDS.C (test)

The words Glassed, Royale and Duel put on the HUD, as they are drawn: the
top line of the lobby and the drop (royale.c), the gulag's (royale_gulag.c),
a player's out of the fight and the counts (royale_hud.c), the title, the
victory screen and the carnage report (royale_cinema.c), and Duel's two
(duel.c). Glassed's are its own, one player's in solos; Royale's are as they
were; and each is inside the view it is drawn in, split screens too.
test_glassed_words.py takes the code (rules.inc, generated.inc).
*/

#include "harness.h"
#include <math.h>
#include <wchar.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define PIN(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))
#define NUMBEROF(array) ((long)(sizeof(array) / sizeof((array)[0])))
#define TICKS_PER_SECOND 30
#define csmemset memset

typedef unsigned int pixel32;
typedef struct { short x0, y0, x1, y1; } rectangle2d;
typedef struct { short x, y; } point2d;
typedef struct { real alpha, red, green, blue; } real_argb_color;
struct font_header { short ascending_height, descending_height, leading_height; };
struct hud_color_definition { long unused; };
struct player_datum { wchar_t name[12]; long unit_index; struct { short kills[1]; } statistics; };
struct royale_map_config { char map_name[64]; };

#include "rules.inc"

/* ---------- the match */
static boolean fake_glassed, fake_may_jump, fake_returning, fake_may_return, fake_none_left, fake_drawn;
static short fake_winners, fake_squads, fake_phase;
static long fake_phase_time;
static enum royale_player_state fake_state;
static char const *fake_door;
static struct player_datum fake_players[4] = { { L"SAM" }, { L"MASTERCHIEF" }, { L"CORTANA" }, { L"JOHNSON" } };

static struct { struct { rectangle2d viewport_bounds, window_bounds; } camera; short local_player_index; } render;
static struct
{
	struct royale_rules rules;
	struct { long lobby_ticks; short squad_size; } settings;
} royale;
static struct { struct { long fighter[2]; long fight_ticks; } queue; } royale_gulag;
static short fake_side, fake_place, fake_opponent;
/* the fights before the player's place (NONE: nobody to fight), the seconds
the host gives their wait (NONE: it has not said), and the ticks since the
gulag closed (NONE: open) */
static short fake_fights;
static long fake_wait = NONE, fake_closed = NONE;
#define ROYALE_MAXIMUM_PLAYERS 128
struct royale_beam_hud_state { long gulag_closed_ticks; real ticks_per_second; };
static struct
{
	struct duel_rules rules;
	struct duel_rules_timing timing;
	struct duel_rules_event last_end;
	boolean state_taken;
} duel;

static boolean royale_glassed(void) { return fake_glassed; }
static boolean fake_gulag = TRUE;
static boolean royale_gulag_played(void) { return fake_gulag; }
static boolean royale_active(void) { return TRUE; }
static enum royale_player_state royale_player_state(long player_index) { return fake_state; }
static char const *royale_map_door_line(long player_index) { return fake_door; }
static boolean royale_insertion_may_jump(long player_index) { return fake_may_jump; }
static boolean royale_beacon_returning(long player_index) { return fake_returning; }
static boolean royale_beacon_may_return(long player_index) { return fake_may_return; }
static short royale_phase(void) { return fake_phase; }
static long royale_phase_time(void) { return fake_phase_time; }
static long royale_match_time(void) { return 125 * TICKS_PER_SECOND; }
static short royale_squad_count(void) { return fake_squads; }
static short royale_squads_alive(void) { return 3; }
static short royale_hud_players_left(void) { return 5; }
static short royale_player_kills(long player_index) { return 2; }
static short royale_winning_squad(void) { return fake_winners; }
static boolean royale_round_none_left(void) { return fake_none_left; }
static boolean royale_round_drawn(void) { return fake_drawn; }
static boolean royale_squad_drew(short squad) { return fake_drawn && (squad == 0 || squad == 1); }
static short royale_squad_placement(short squad) { return squad == NONE ? 0 : (short)(squad + 1); }
static boolean royale_game_over(void) { return FALSE; }
static long royale_seconds_to_ticks(real seconds) { return (long)(seconds * TICKS_PER_SECOND); }
static enum royale_reclaimer_result royale_player_reclaimer(long player_index) { return ROYALE_RECLAIMER_WON; }
static boolean fake_pairs(void) { return !fake_glassed || royale.settings.squad_size != 1; }
static long royale_squad_member(short squad, short seat) { return fake_pairs() ? squad * 2 + seat : seat ? NONE : squad; }
static short royale_squad_of(long player_index) { return (short)(fake_pairs() ? player_index / 2 : player_index); }
static long royale_squadmate_of(long player_index) { return fake_pairs() ? player_index ^ 1 : NONE; }
static struct player_datum *player_try_and_get(long player_index) { return player_index == NONE ? NULL : &fake_players[player_index & 3]; }
static long local_player_get_player_index(short local_player_index) { return local_player_index; }
static short royale_gulag_queue_side(void const *queue, long player_index) { return fake_side; }
static short royale_gulag_queue_place(void const *queue, long player_index) { return fake_place; }
static short royale_gulag_queue_opponent_place(void const *queue) { return fake_opponent; }
static void royale_gulag_queue_plan(void const *queue, short *fights_before) { fights_before[fake_place] = fake_fights; }
static long royale_gulag_wait_seconds(long player_index) { return fake_wait; }
static boolean royale_beam_gulag_closed(void) { return fake_closed != NONE; }
static boolean royale_beam_hud_state(real_point3d const *point, struct royale_beam_hud_state *state)
{
	state->gulag_closed_ticks = fake_closed;
	state->ticks_per_second = TICKS_PER_SECOND;
	return TRUE;
}
static real_argb_color royale_hud_alarm_color(void) { real_argb_color red = { 1.0f, 1.0f, 0.2f, 0.2f }; return red; }
#define duel_rules_fighter_side(rules, slot) fake_side
#define duel_rules_waiting_place(rules, slot) fake_place
static boolean duel_host(void) { return TRUE; }
static boolean duel_active(void) { return TRUE; }
static boolean game_engine_in_play(void) { return TRUE; }
static long duel_slot(long player_index) { return player_index; }
static long duel_player_of_slot(long slot) { return slot; }
static long duel_score(long slot) { return slot + 1; }

/* ---------- the screen: what is drawn, where and how large, a letter as
wide as the longest lines' are on average (11.2 units in the whole screen's
font, 8.4 in the split screen's) */
#define FONT_LARGE 1
#define FONT_SMALL 2
static struct { wchar_t words[160]; real x0, x1, y, scale, over; } fake_text[96];
static short fake_count, fake_numbers;
static struct { real scale, x; short justification; long font_index; } fake_pen = { 1.0f };
static struct font_header fake_font = { 12, 3, 1 };

static real fake_width(wchar_t const *text) { return (real)wcslen(text) * (fake_pen.font_index == FONT_LARGE ? 11.2f : 8.4f); }
static long hud_get_font_index(void)
{
	return render.camera.window_bounds.x1 - render.camera.window_bounds.x0 < 600 ? FONT_SMALL : FONT_LARGE;
}
static boolean royale_hud_font(long *font_index, short *line) { *font_index = hud_get_font_index(); *line = 16; return TRUE; }
static struct font_header *font_definition_get(long font_index) { return &fake_font; }
static long tag_loaded(long group, char const *name) { return strstr(name, "large") ? FONT_LARGE : FONT_SMALL; }
static void set_rectangle2d(rectangle2d *box, short x0, short y0, short x1, short y1)
{
	box->x0 = x0;
	box->y0 = y0;
	box->x1 = x1;
	box->y1 = y1;
}
static void offset_rectangle2d(rectangle2d *box, short dx, short dy)
{
	set_rectangle2d(box, (short)(box->x0 + dx), (short)(box->y0 + dy), (short)(box->x1 + dx), (short)(box->y1 + dy));
}
static void draw_string_set_draw_mode(long font_index, long style, short justification, long flags, real_argb_color const *color)
{
	fake_pen.font_index = font_index;
	fake_pen.justification = justification;
}
static void draw_unicode_string_compute_bounds(rectangle2d const *bounds, wchar_t const *text, rectangle2d *letters,
	rectangle2d *cursor)
{
	set_rectangle2d(letters, 0, 0, (short)ceilf(fake_width(text)), 16);
	*cursor = *letters;
}
static void rasterizer_text_set_scale(real scale, real x, real y) { fake_pen.scale = scale; fake_pen.x = x; }
static void rasterizer_draw_unicode_string(rectangle2d const *bounds, rectangle2d const *clip, void *out, long flags,
	wchar_t const *text)
{
	real width = fake_width(text);
	real x = fake_pen.justification == 2 ? 0.5f * ((real)(bounds->x0 + bounds->x1) - width) :
		fake_pen.justification == 1 ? (real)bounds->x1 - width : (real)bounds->x0;

	CHECK(fake_count < NUMBEROF(fake_text), "too much drawn");
	wcsncpy(fake_text[fake_count].words, text, 159);
	/* (past its box: the line would wrap) */
	fake_text[fake_count].over = width - (real)(bounds->x1 - bounds->x0);
	fake_text[fake_count].x0 = fake_pen.x + (x - fake_pen.x) * fake_pen.scale;
	fake_text[fake_count].x1 = fake_pen.x + (x + width - fake_pen.x) * fake_pen.scale;
	fake_text[fake_count].y = bounds->y0;
	fake_text[fake_count++].scale = fake_pen.scale;
}
static void draw_quad(rectangle2d const *box, pixel32 color) { }
static real_argb_color royale_hud_text_color(real alpha) { real_argb_color white = { alpha, 1.0f, 1.0f, 1.0f }; return white; }
static struct hud_color_definition const *royale_hud_timer_colors(boolean up) { return NULL; }
static real_argb_color royale_hud_flash_color(struct hud_color_definition const *colors, boolean flash, long start)
{
	return royale_hud_text_color(1.0f);
}
static void royale_hud_digit_size(short *width, short *height) { *width = 12; *height = 16; }
static void royale_hud_bar(rectangle2d const *bar, real progress, real_argb_color const *color) { }
static void royale_hud_number_at(short local_player_index, short x, short y, short value, short digits, long flags,
	struct hud_color_definition const *colors, boolean flash, long start, real scale) { fake_numbers++; }
static void royale_hud_number(short local_player_index, short anchor, short x, short y, short value, short digits, long flags,
	struct hud_color_definition const *colors, boolean flash, long start, real scale) { fake_numbers++; }
static point2d royale_hud_point(short local_player_index, short anchor, short x, short y)
{
	point2d point = { (short)(640 - x), (short)(480 - y) };

	return point;
}
static long royale_downed_ticks_left(long player_index) { return 90; }
static real royale_revive_progress(long player_index) { return 0.0f; }
static long royale_bleed_out_ticks(void) { return 900; }
static boolean royale_hud_action_words(long player_index, wchar_t *text, short count, real *progress) { return FALSE; }
static void royale_hud_player_name(long player_index, wchar_t *name, short count) { wcscpy(name, L"-"); }

/* (the game's %s is a wide string: the C library's %ls) */
static void fake_print(wchar_t *text, long count, wchar_t const *format, va_list list)
{
	wchar_t wide[256];
	long at = 0, index;

	for (index = 0; format[index]; index++)
	{
		if (index && format[index] == L's' && format[index - 1] == L'%')
			wide[at++] = L'l';
		wide[at++] = format[index];
	}
	wide[at] = 0;
	vswprintf(text, (size_t)count, wide, list);
}
static void usnprintf(wchar_t *text, long count, wchar_t const *format, ...)
{
	va_list list;

	va_start(list, format);
	fake_print(text, count, format, list);
	va_end(list);
}
static void usprintf(wchar_t *text, wchar_t const *format, ...)
{
	va_list list;

	va_start(list, format);
	fake_print(text, 64, format, list);
	va_end(list);
}

void royale_hud_row(short row, short *top, short *bottom);

#include "generated.inc"

/* ---------- the checks */
static struct { short width, height; } const views[] =
	{ { 640, 480 }, { 853, 480 }, { 320, 240 }, { 426, 240 }, { 426, 480 } };

static void fake_view(short index)
{
	/* (a split screen's, not at the screen's corner) */
	set_rectangle2d(&render.camera.viewport_bounds, 100, 50, (short)(100 + views[index].width), (short)(50 + views[index].height));
	render.camera.window_bounds = render.camera.viewport_bounds;
	fake_count = fake_numbers = 0;
}

static void fake_match(boolean glassed, short squad_size)
{
	short slot;

	memset(&royale, 0, sizeof(royale));
	for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SLOTS; slot++)
	{
		royale.rules.slots[slot].state = slot < 4 ? ROYALE_RULES_ALIVE : ROYALE_RULES_NONE;
		royale.rules.slots[slot].squad = slot < 4 ? (byte)(slot / squad_size) : 0xFF;
	}
	royale.rules.phase = ROYALE_RULES_PHASE_PLAY;
	royale.rules.squads_alive = 4 / squad_size;
	royale.settings.squad_size = squad_size;
	royale.settings.lobby_ticks = 20 * TICKS_PER_SECOND;
	fake_glassed = glassed;
	fake_squads = 4 / squad_size;
	fake_winners = 0;
	fake_phase = ROYALE_PHASE_PLAY;
	fake_phase_time = 3 * TICKS_PER_SECOND;
	fake_state = ROYALE_PLAYER_ALIVE;
	fake_door = NULL;
	fake_side = fake_place = fake_opponent = NONE;
	fake_may_jump = fake_returning = fake_may_return = fake_none_left = fake_drawn = FALSE;
}

static short said(wchar_t const *words)
{
	short index, times = 0;

	for (index = 0; index < fake_count; index++)
		times += !wcscmp(fake_text[index].words, words) ? 1 : 0;
	return times;
}

#define DRAWN(times, words) \
	CHECK(said(words) == (times), "\"%ls\" said %d times, not %d", words, said(words), (int)(times))

/* every line drawn (but the large titles, over the font's own size) is inside
the view, on one line */
static void inside(char const *what)
{
	real width = (real)(render.camera.window_bounds.x1 - render.camera.window_bounds.x0);
	short index;

	for (index = 0; index < fake_count; index++)
	{
		CHECK(fake_text[index].scale > 1.0f || (fake_text[index].x0 >= -1.0f && fake_text[index].x1 <= width + 1.0f &&
			fake_text[index].over <= 1.0f), "%s: \"%ls\" does not fit a view %.0f wide (%.0f to %.0f)", what,
			fake_text[index].words, width, fake_text[index].x0, fake_text[index].x1);
	}
}

static void banner(short view, short phase, enum royale_player_state state)
{
	fake_view(view);
	royale.rules.phase = (byte)phase;
	fake_state = state;
	royale_draw_banner(0);
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	short view;

	fake_match(TRUE, 2);
	CASE("banner")
	{
		for (view = 0; view < NUMBEROF(views); view++)
		{
			fake_match(TRUE, 2);
			banner(view, ROYALE_RULES_PHASE_LOBBY, ROYALE_PLAYER_ALIVE);
			DRAWN(1, L"GLASSED  -  SQUADS DRAWN IN 21");
			/* (the Pelican out over the sea: no jump yet; over the island: how) */
			banner(view, ROYALE_RULES_PHASE_INSERTION, ROYALE_PLAYER_IN_PELICAN);
			DRAWN(1, L"DROP  -  2 SQUADS");
			fake_may_jump = TRUE;
			banner(view, ROYALE_RULES_PHASE_INSERTION, ROYALE_PLAYER_IN_PELICAN);
			DRAWN(1, L"PRESS JUMP TO DROP");
			banner(view, ROYALE_RULES_PHASE_PLAY, ROYALE_PLAYER_IN_PELICAN);
			DRAWN(1, L"BACK FROM THE GULAG  -  JUMP WHEN READY");
			inside("the ride back");
			banner(view, ROYALE_RULES_PHASE_PLAY, ROYALE_PLAYER_FALLING);
			DRAWN(1, L"BACK FROM THE GULAG  -  DROPPING IN");
			inside("the fall back");
			/* (a beacon's call back, as it was) */
			fake_returning = TRUE;
			banner(view, ROYALE_RULES_PHASE_PLAY, ROYALE_PLAYER_IN_PELICAN);
			DRAWN(1, L"CALLED BACK  -  JUMP WHEN READY");
			banner(view, ROYALE_RULES_PHASE_PLAY, ROYALE_PLAYER_FALLING);
			DRAWN(1, L"CALLED BACK  -  DROPPING IN");
			inside("the call back");
		}
		return 0;
	}
	CASE("royale")
	{
		wchar_t text[64];
		short slot;

		/* Royale's own words, each as it was */
		fake_match(FALSE, 2);
		fake_may_jump = TRUE;
		banner(0, ROYALE_RULES_PHASE_LOBBY, ROYALE_PLAYER_ALIVE);
		DRAWN(1, L"ROYALE  -  SQUADS DRAWN IN 21");
		banner(0, ROYALE_RULES_PHASE_INSERTION, ROYALE_PLAYER_IN_PELICAN);
		DRAWN(1, L"DROP  -  2 SQUADS");
		banner(0, ROYALE_RULES_PHASE_PLAY, ROYALE_PLAYER_FALLING);
		DRAWN(1, L"RECLAIMED  -  REDEPLOYING");
		fake_view(0);
		fake_side = 0;
		royale_gulag.queue.fighter[0] = 0;
		royale_gulag.queue.fighter[1] = 1;
		royale_gulag.queue.fight_ticks = 10 * TICKS_PER_SECOND;
		royale_gulag_draw();
		DRAWN(1, L"RECLAIMER: WIN TO REDEPLOY   50");
		DRAWN(1, L"VS MASTERCHIEF");
		CHECK(fake_count == 2, "%d lines in Royale's fight", fake_count);
		fake_view(0);
		fake_side = NONE;
		fake_place = 0;
		royale_gulag_draw();
		DRAWN(1, L"RECLAIMER: YOU FIGHT NEXT");
		DRAWN(1, L"WATCHING SAM VS MASTERCHIEF");
		/* (no squads in its line: the second is always the first's) */
		fake_opponent = 1;
		fake_place = 2;
		royale_gulag_draw();
		DRAWN(1, L"RECLAIMER: YOU FIGHT SOON");
		fake_view(0);
		fake_place = 1;
		royale_gulag_draw();
		DRAWN(1, L"RECLAIMER: YOU FIGHT NEXT");
		fake_view(0);
		fake_opponent = NONE;
		fake_place = 0;
		royale_gulag.queue.fighter[0] = royale_gulag.queue.fighter[1] = NONE;
		royale_gulag_draw();
		DRAWN(1, L"RECLAIMER: WAITING FOR AN OPPONENT");
		CHECK(fake_count == 1, "%d lines in Royale's wait", fake_count);
		fake_view(0);
		fake_state = ROYALE_PLAYER_SPECTATING;
		royale_hud_draw_state(0, 0);
		DRAWN(1, L"ELIMINATED");
		fake_state = ROYALE_PLAYER_ELIMINATED;
		royale_hud_draw_state(0, 0);
		DRAWN(1, L"ELIMINATED  -  YOUR SQUAD PLACED #1");
		/* (each player alone in their squad: the words stay a squad's) */
		royale.settings.squad_size = 1;
		for (slot = 0; slot < 4; slot++)
			royale.rules.slots[slot].squad = (byte)slot;
		fake_view(0);
		cinema_draw_flyover(0);
		DRAWN(1, L"YOUR SQUAD  -  2 SQUADS DROP");
		DRAWN(0, L"PRESS JUMP TO DROP");
		fake_view(0);
		cinema_draw_victory(0);
		DRAWN(1, L"LAST SQUAD STANDING");
		DRAWN(1, L"WINNERS");
		fake_view(0);
		cinema_draw_victory(2);
		DRAWN(1, L"YOUR SQUAD PLACED #2 OF 2");
		fake_view(0);
		fake_phase_time = 9 * TICKS_PER_SECOND;
		cinema_draw_report(2);
		DRAWN(2, L"RECLAIMER");
		DRAWN(0, L"GULAG");
		DRAWN(1, L"SQUAD KILLS");
		DRAWN(1, L"SAM  &  MASTERCHIEF WIN");
		CHECK(said(L"ROYALE   \x00B7   THE SILENT CARTOGRAPHER   \x00B7   2:05   \x00B7   2 SQUADS") == 1,
			"Royale's report's line changed");
		fake_view(0);
		royale_hud_draw_counts(0, 0);
		DRAWN(1, L"SQUADS");
		royale_format_score_name(text);
		CHECK(!wcscmp(text, L"Squad kills"), "Royale's score is %ls", text);
		return 0;
	}
	CASE("gulag")
	{
		for (view = 0; view < NUMBEROF(views); view++)
		{
			fake_view(view);
			fake_side = 0;
			fake_place = NONE;
			royale_gulag.queue.fighter[0] = 0;
			royale_gulag.queue.fighter[1] = 1;
			royale_gulag.queue.fight_ticks = 10 * TICKS_PER_SECOND;
			royale_gulag_draw();
			DRAWN(1, L"GULAG: WIN TO GO BACK   50");
			DRAWN(1, L"VS MASTERCHIEF");
			DRAWN(1, L"AT TIME UP, MOST HEALTH AND SHIELDS WINS");
			CHECK(fake_text[0].y < fake_text[1].y && fake_text[1].y < fake_text[2].y, "two lines in one row");
			inside("the fight");
			/* (next, a fight on with 23 s left: the longest before theirs, and the
			fight to watch under it) */
			fake_view(view);
			fake_side = NONE;
			fake_place = 0;
			fake_fights = 0;
			royale_gulag.queue.fight_ticks = 37 * TICKS_PER_SECOND;
			royale_gulag_draw();
			DRAWN(1, L"GULAG: YOU FIGHT NEXT");
			DRAWN(1, L"YOUR FIGHT STARTS IN 23 OR SOONER");
			DRAWN(1, L"WATCHING SAM VS MASTERCHIEF");
			CHECK(fake_count == 3, "%d lines in line", fake_count);
			CHECK(fake_text[0].y < fake_text[1].y && fake_text[1].y < fake_text[2].y, "two lines in one row");
			inside("next");
			/* (a fight between: past a minute, in minutes) */
			fake_view(view);
			fake_fights = 1;
			fake_place = 2;
			royale_gulag_draw();
			DRAWN(1, L"GULAG: YOU FIGHT SOON");
			DRAWN(1, L"YOUR FIGHT STARTS IN 1:23 OR SOONER");
			inside("soon");
			/* (nobody to fight, behind a fight) */
			fake_view(view);
			fake_fights = NONE;
			fake_wait = 38;
			royale_gulag_draw();
			DRAWN(1, L"GULAG: WAITING FOR AN OPPONENT");
			DRAWN(1, L"IF NO ONE COMES, YOU GO BACK IN 38");
			DRAWN(1, L"WATCHING SAM VS MASTERCHIEF");
			DRAWN(0, L"GULAG: YOU FIGHT NEXT");
			CHECK(fake_count == 3 && fake_text[1].y < fake_text[2].y, "two lines in one row");
			inside("odd behind a fight");
			/* (the host's word that they wait holds over the line's) */
			fake_view(view);
			fake_fights = 0;
			royale_gulag_draw();
			CHECK(said(L"IF NO ONE COMES, YOU GO BACK IN 38") == 1 && !said(L"GULAG: YOU FIGHT NEXT"),
				"the host's word passed over");
			/* (nobody to fight, and the host not yet heard) */
			fake_view(view);
			fake_fights = NONE;
			fake_wait = NONE;
			royale_gulag_draw();
			DRAWN(1, L"GULAG: WAITING FOR AN OPPONENT");
			CHECK(fake_count == 1, "%d lines before the host has said", fake_count);
			/* (no fight on: the count, as it goes down) */
			royale_gulag.queue.fighter[0] = royale_gulag.queue.fighter[1] = NONE;
			fake_view(view);
			fake_place = 0;
			fake_wait = 17;
			royale_gulag_draw();
			DRAWN(1, L"IF NO ONE COMES, YOU GO BACK IN 17");
			CHECK(fake_count == 2, "%d lines in the wait", fake_count);
			inside("the wait");
			fake_view(view);
			fake_wait = 3;
			royale_gulag_draw();
			DRAWN(1, L"IF NO ONE COMES, YOU GO BACK IN 3");
			/* (the gulag closing: said for 5 s, each their own) */
			fake_view(view);
			fake_wait = 4;
			fake_closed = 0;
			royale_gulag_draw();
			DRAWN(1, L"YOU GO BACK IN 4");
			DRAWN(1, L"THE GULAG IS CLOSED  -  YOU STILL GO BACK");
			inside("closed, nobody to fight");
			fake_view(view);
			fake_wait = NONE;
			fake_fights = 0;
			royale_gulag_draw();
			DRAWN(1, L"THE GULAG IS CLOSED  -  YOU STILL FIGHT");
			DRAWN(0, L"THE GULAG IS CLOSED  -  YOU STILL GO BACK");
			fake_view(view);
			fake_side = 0;
			fake_place = NONE;
			royale_gulag.queue.fighter[0] = 0;
			royale_gulag.queue.fighter[1] = 1;
			royale_gulag_draw();
			DRAWN(1, L"THE GULAG IS CLOSED  -  YOU STILL FIGHT");
			DRAWN(0, L"THE GULAG IS CLOSED  -  YOU STILL GO BACK");
			inside("closed, a fighter");
			/* (after its 5 s, only the count says it) */
			fake_view(view);
			fake_side = NONE;
			fake_place = 0;
			fake_fights = NONE;
			fake_wait = 4;
			fake_closed = 5 * TICKS_PER_SECOND;
			royale_gulag.queue.fighter[0] = royale_gulag.queue.fighter[1] = NONE;
			royale_gulag_draw();
			DRAWN(1, L"YOU GO BACK IN 4");
			DRAWN(0, L"THE GULAG IS CLOSED  -  YOU STILL GO BACK");
			fake_closed = NONE;
			fake_wait = NONE;
		}
		return 0;
	}
	CASE("out")
	{
		for (view = 0; view < NUMBEROF(views); view++)
		{
			fake_match(TRUE, 2);
			fake_view(view);
			fake_state = ROYALE_PLAYER_SPECTATING;
			fake_may_return = TRUE;
			royale_hud_draw_state(0, 0);
			DRAWN(1, L"OUT  -  YOUR SQUAD-MATE CAN CALL YOU BACK");
			inside("out, with a call left");
			fake_view(view);
			fake_may_return = FALSE;
			royale_hud_draw_state(0, 0);
			DRAWN(1, L"ELIMINATED");
			fake_state = ROYALE_PLAYER_ELIMINATED;
			royale_hud_draw_state(0, 0);
			DRAWN(1, L"ELIMINATED  -  YOUR SQUAD PLACED #1");
			fake_state = ROYALE_PLAYER_NONE;
			royale_hud_draw_state(0, 0);
			DRAWN(1, L"SPECTATING  -  THE NEXT GLASSED STARTS AFTER THIS ONE");
			inside("out");
		}
		return 0;
	}
	CASE("fitted")
	{
		rectangle2d bounds = { 0, 0, 640, 16 };
		real_argb_color white = { 1.0f, 1.0f, 1.0f, 1.0f };

		/* (a line with room is as the font has it; one without is smaller,
		in the middle still, and the next one's size is its own) */
		fake_view(0);
		royale_hud_fitted_text(&bounds, L"ELIMINATED", &white);
		CHECK(fake_text[0].scale == 1.0f, "a short line at %.2f", fake_text[0].scale);
		bounds.x0 = 20;
		bounds.x1 = 220;
		royale_hud_fitted_text(&bounds, L"OUT  -  YOUR SQUAD-MATE CAN CALL YOU BACK", &white);
		CHECK(fake_text[1].x0 >= 19.0f && fake_text[1].x1 <= 221.0f, "a long line from %.0f to %.0f", fake_text[1].x0,
			fake_text[1].x1);
		CHECK(fabsf(0.5f * (fake_text[1].x0 + fake_text[1].x1) - 120.0f) < 1.5f, "a long line off the middle");
		CHECK(fake_pen.scale == 1.0f, "the size kept for the next line");
		return 0;
	}
	CASE("solos")
	{
		wchar_t text[64];
		short slot;

		fake_match(TRUE, 1);
		CHECK(royale_solos(), "squads of one not solos");
		banner(0, ROYALE_RULES_PHASE_LOBBY, ROYALE_PLAYER_ALIVE);
		DRAWN(1, L"GLASSED  -  THE DROP IS IN 21");
		banner(0, ROYALE_RULES_PHASE_INSERTION, ROYALE_PLAYER_IN_PELICAN);
		DRAWN(1, L"DROP  -  4 PLAYERS");
		royale.rules.phase = ROYALE_RULES_PHASE_PLAY;
		fake_view(0);
		royale_hud_draw_counts(0, 0);
		CHECK(said(L"SQUADS") == 0 && said(L"PLAYERS") == 1 && said(L"KILLS") == 1 && fake_numbers == 2,
			"the counts: SQUADS %d, PLAYERS %d, %d numbers", said(L"SQUADS"), said(L"PLAYERS"), fake_numbers);
		fake_view(0);
		fake_state = ROYALE_PLAYER_ELIMINATED;
		royale_hud_draw_state(0, 2);
		DRAWN(1, L"ELIMINATED  -  YOU PLACED #3");
		royale_format_score_name(text);
		CHECK(!wcscmp(text, L"Kills"), "the score is %ls", text);
		fake_none_left = TRUE;
		royale_winners_label(text, NUMBEROF(text));
		CHECK(!wcscmp(text, L"NO ONE LEFT"), "no one left is %ls", text);
		/* (two in a squad after the draw, or more players than squads before
		it, who will be paired: not solos) */
		royale.rules.slots[1].squad = 0;
		CHECK(!royale_solos(), "two players in a squad read as solos");
		fake_match(TRUE, 1);
		royale.rules.phase = ROYALE_RULES_PHASE_LOBBY;
		for (slot = 0; slot < ROYALE_RULES_MAXIMUM_SQUADS + 1; slot++)
		{
			royale.rules.slots[slot].state = ROYALE_RULES_ALIVE;
			royale.rules.slots[slot].squad = 0xFF;
		}
		CHECK(!royale_solos(), "a lobby too full for solos read as solos");
		royale.rules.slots[0].state = ROYALE_RULES_NONE;
		CHECK(royale_solos(), "a lobby with a squad for each not solos");
		/* (squads of two, each with one player left in it: still squads) */
		royale.settings.squad_size = 2;
		CHECK(!royale_solos(), "squads of two read as solos");
		return 0;
	}
	CASE("title")
	{
		for (view = 0; view < NUMBEROF(views); view++)
		{
			fake_match(TRUE, 2);
			fake_view(view);
			cinema_draw_flyover(0);
			DRAWN(1, L"YOUR SQUAD  -  2 SQUADS DROP");
			fake_view(view);
			fake_may_jump = TRUE;
			cinema_draw_flyover(0);
			DRAWN(1, L"PRESS JUMP TO DROP");
			DRAWN(0, L"YOUR SQUAD  -  2 SQUADS DROP");
			inside("the title");
			/* (said to the title's last frame, its other words faded) */
			fake_view(view);
			fake_phase_time = (long)(6.4f * TICKS_PER_SECOND);
			cinema_draw_flyover(0);
			DRAWN(1, L"PRESS JUMP TO DROP");
			CHECK(fake_count == 1, "%d lines as the title ends", fake_count);
			fake_match(TRUE, 1);
			fake_view(view);
			cinema_draw_flyover(0);
			DRAWN(1, L"4 PLAYERS DROP");
		}
		return 0;
	}
	CASE("victory")
	{
		for (view = 0; view < NUMBEROF(views); view++)
		{
			fake_match(TRUE, 2);
			fake_view(view);
			cinema_draw_victory(0);
			DRAWN(1, L"LAST SQUAD STANDING");
			DRAWN(1, L"WINNERS");
			fake_match(TRUE, 1);
			fake_view(view);
			cinema_draw_victory(0);
			DRAWN(1, L"LAST PLAYER STANDING");
			DRAWN(1, L"WINNER");
			fake_view(view);
			cinema_draw_victory(2);
			DRAWN(1, L"YOU PLACED #3 OF 4");
			fake_view(view);
			fake_drawn = TRUE;
			fake_winners = NONE;
			cinema_draw_victory(0);
			DRAWN(1, L"THE LAST PLAYERS FELL TOGETHER");
			cinema_draw_victory(2);
			DRAWN(1, L"YOU PLACED #3 OF 4");
			inside("the victory screen");
		}
		return 0;
	}
	CASE("report")
	{
		fake_match(TRUE, 2);
		fake_phase_time = 9 * TICKS_PER_SECOND;
		fake_view(0);
		cinema_draw_report(2);
		DRAWN(2, L"GULAG");
		DRAWN(0, L"RECLAIMER");
		DRAWN(1, L"SQUAD KILLS");
		DRAWN(1, L"SAM  &  MASTERCHIEF WIN");
		CHECK(said(L"GLASSED   \x00B7   THE SILENT CARTOGRAPHER   \x00B7   2:05   \x00B7   2 SQUADS") == 1,
			"the report's line of squads");
		fake_match(TRUE, 1);
		fake_phase_time = 9 * TICKS_PER_SECOND;
		fake_view(0);
		cinema_draw_report(2);
		DRAWN(1, L"SAM WINS");
		DRAWN(1, L"GULAG");
		DRAWN(1, L"PLAYER");
		DRAWN(1, L"KILLS");
		DRAWN(0, L"SQUAD KILLS");
		/* (a row's kills once: four rows, no totals) */
		DRAWN(4, L"0");
		CHECK(said(L"GLASSED   \x00B7   THE SILENT CARTOGRAPHER   \x00B7   2:05   \x00B7   4 PLAYERS") == 1,
			"the report's line of players");
		fake_view(0);
		fake_winners = NONE;
		fake_none_left = TRUE;
		cinema_draw_report(2);
		DRAWN(1, L"NO ONE LEFT");
		/* (the gametype's GULAG off: no heading for one; Royale's report as
		it was, whatever its option) */
		fake_gulag = FALSE;
		fake_view(0);
		cinema_draw_report(2);
		DRAWN(0, L"GULAG");
		DRAWN(1, L"PLAYER");
		fake_match(TRUE, 2);
		fake_phase_time = 9 * TICKS_PER_SECOND;
		fake_view(0);
		cinema_draw_report(2);
		DRAWN(0, L"GULAG");
		DRAWN(2, L"PLAYER");
		fake_match(FALSE, 2);
		fake_phase_time = 9 * TICKS_PER_SECOND;
		fake_view(0);
		cinema_draw_report(2);
		DRAWN(2, L"RECLAIMER");
		return 0;
	}
	CASE("duel")
	{
		for (view = 0; view < NUMBEROF(views); view++)
		{
			memset(&duel, 0, sizeof(duel));
			duel.timing.countdown_ticks = 3 * TICKS_PER_SECOND;
			duel.timing.fight_ticks = 60 * TICKS_PER_SECOND;
			duel.rules.round = 2;
			duel.rules.fighter[1] = 1;
			fake_side = 0;
			fake_place = NONE;
			/* (the clock as a clock, not a number beside the round's) */
			duel.rules.phase = DUEL_RULES_PHASE_FIGHT;
			fake_view(view);
			duel_draw(0);
			DRAWN(1, L"DUEL  ROUND 2   1:00");
			DRAWN(1, L"VS MASTERCHIEF");
			duel.rules.clock_started = TRUE;
			duel.rules.clock_ticks = 51 * TICKS_PER_SECOND;
			duel_draw(0);
			DRAWN(1, L"DUEL  ROUND 2   0:09");
			duel.rules.phase = DUEL_RULES_PHASE_ROUND_OVER;
			duel.last_end.cause = DUEL_RULES_CAUSE_TIME_UP;
			duel.last_end.winner = 1;
			fake_view(view);
			duel_draw(0);
			DRAWN(1, L"TIME UP");
			DRAWN(1, L"MASTERCHIEF WINS ON HEALTH");
			duel.last_end.tie = TRUE;
			duel_draw(0);
			DRAWN(1, L"A TIE: MASTERCHIEF STAYS ON AND TAKES THE POINT");
			inside("time up");
			duel.last_end.cause = DUEL_RULES_CAUSE_BOTH_DIED;
			duel.last_end.winner = NONE;
			fake_view(view);
			duel_draw(0);
			DRAWN(1, L"NO POINT");
			DRAWN(1, L"BOTH FIGHTERS DIED");
			/* (a fighter left: mid-fight the round is the other's, and why is said) */
			duel.last_end.cause = DUEL_RULES_CAUSE_LEFT;
			duel.last_end.winner = 1;
			duel.last_end.loser = 0;
			duel.last_end.tie = FALSE;
			fake_view(view);
			duel_draw(0);
			DRAWN(1, L"MASTERCHIEF WINS THE ROUND");
			DRAWN(1, L"THE OTHER FIGHTER LEFT");
			inside("a fighter left");
			duel.last_end.winner = NONE;
			duel.last_end.loser = NONE;
			fake_view(view);
			duel_draw(0);
			DRAWN(1, L"NO POINT");
			DRAWN(1, L"A FIGHTER LEFT");
		}
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
