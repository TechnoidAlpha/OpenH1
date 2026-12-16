/*
LT2_BAKE_HOLD.C

The ray-traced lighting's bake behind the loading screen: a level is never
played on a bake under way (port/linux/vulkan/xgpu_vulkan_lt2_bake.c, "THE
LOADING SCREEN'S HOLD"). The bake takes what only a drawn level gives (its
light lists, its sky map, the ray-traced scene of its structure and placed
objects), so it begins with the level's first picture; where it is not read
from its file then, the loading screen stays up until the bake is whole:

- with the lighting on, the screen is not given back as the level's first
  picture is drawn (halo_loading_ready waits on lt2_bake_hold_deferring);
  once it is, the renderer is asked whether to hold (main.c,
  lt2_bake_hold_frame: xgpu_backend_lt2_bake_hold, after the picture's
  lighting is drawn); while it says so, the screen stays and the game goes
  on drawing its frames, which the host draws and does not show, the bake
  taking most of their GPU time; then the screen is given back as before,
  once the renderer has drawn the light whole again for a few frames (the
  frame given back is the one drawn before the question, and a frame of the
  hold has no light: xgpu_vulkan_lt2_bake.c's lt2_bake_hold_light);
- in a game of this machine alone (or a film's playback) the game's clock
  does not run meanwhile, from the level's first tick (its scripts' start,
  which may place lights or switch its BSP, run first) (lt2_bake_hold_seconds: no tick, no script, no AI;
  the players' controls read no time): the first tick after the hold is the
  one that came next, so a demo and the determinism gates play the same
  ticks as a run whose bake was read from its file (nor a cinematic's skipped
  ticks, main.c's main_skip_private: debug.skip_cinematics, game_skip_ticks);
- in a network game the clock runs as before: this machine's bake never
  holds the host or the other players. The level plays on while this
  player's screen holds, as for a slow map load: their player is in the
  game, idle unless they press something, until their screen comes up;
- the loading screen's line says "BAKING LIGHT n%" and the seconds left at
  the bake's pace so far (halo_loading_bake); the log says when it holds
  and when it lets go;
- it never hangs: the renderer lets the hold go after HALO_LT2_BAKE_HOLD
  seconds (300) or 20 s with no progress, and says so, the bake then going
  on as the level plays.

A BSP switched to mid-level (scenario.c's scenario_switch_structure_bsp,
a load zone: no loading screen of its own) waits the same way, with the
same clock rules (lt2_bake_hold_bsp_switched): from its third picture the
renderer is asked (with no screen: BAKE_ASK); a bake read from its file
is waited for with the last picture up (a moment), one made from nothing
(or a wait past LT2_BAKE_HOLD_SWITCH_SECONDS) puts the loading screen up
with its line, until the bake is whole.

None where nothing is drawn or the lighting is off, no ray queries, the
bake read from its file (the renderer says no hold), a dedicated server,
or runs whose frames run fixed times (debug.frame_time, debug.fixed_step:
the tools' staged moments, whose frames are counted, which bake as they
play, as before).
*/

#include "cseries.h"
#include "game/game.h"
#include "main/main.h"
#include "scenario/scenario.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the platform layer's (port/linux/src/sdl_platform.c, xgpu_backend.h,
port_config.h) */
int halo_loading_map_shown(void);
void halo_loading_bake(float progress, unsigned long seconds_left);
void halo_loading_bake_end(void);
int xgpu_backend_lt2_bake_hold(int screen, float *progress, unsigned long *seconds_left);
/* (xgpu_backend.h's) */
#define XGPU_BAKE_WAIT 1
#define XGPU_BAKE_WHOLE 2
#define XGPU_BAKE_FRESH 4
double config_real(const char *name);
void platform_log(const char *format, ...);
int halo_server_mode(void);
void halo_loading_screen_begin(int follow_progress);
void halo_loading_screen_progress(float progress, char const *caption);
void halo_loading_screen_end(void);
int lt_lights_pass_on(void);
int halo_fixed_step(void);
unsigned long long SDL_GetTicksNS(void);

/* (the pictures after a BSP switch before the renderer is asked: its
structure comes into the scene a frame or two after; and how long it waits
with the last picture up before the loading screen comes up) */
#define LT2_BAKE_HOLD_SWITCH_FRAMES 3
#define LT2_BAKE_HOLD_SWITCH_SECONDS 1.5
/* (the tick the clock stops at, at the latest: the first runs) */
#define LT2_BAKE_HOLD_FIRST_TICK 1

static struct
{
	/* (whether this load's first picture has asked yet; whether it holds) */
	boolean decided, held;
	unsigned long long began;
	short connection;
	/* (a BSP switched to mid-level: waited for; its pictures since; the
	loading screen up for it) */
	boolean switched, switch_screen;
	int switch_frames;
} lt2_bake_hold;

/* whether this frame's picture may hold the screen: a level's load (not
the menus' map), with the ray-traced lighting on, drawn by a run whose
frames are real time */
static boolean lt2_bake_hold_possible(
	void)
{
	static int fixed = -1;

	if (fixed < 0)
		fixed = config_real("debug.frame_time") > 0.0 || halo_fixed_step();
	return !fixed && !halo_server_mode() && halo_loading_map_shown() && lt_lights_pass_on() && !main_menu_is_loaded();
}

int lt2_bake_hold_deferring(
	void)
{
	if (!lt2_bake_hold_possible())
	{
		lt2_bake_hold.decided = lt2_bake_hold.held = FALSE;
		return FALSE;
	}
	return lt2_bake_hold.held || !lt2_bake_hold.decided;
}

/* whether the renderer runs source-lit path tracing alone (xgpu_vulkan_lt2.c's
xgpu_vulkan_pt_sources_only, xgpu_vulkan_lt2_bake.c's bake.sources_only): no
static radiosity bake is needed on a mid-level BSP switch */
static boolean lt2_bake_hold_sources_only(
	void)
{
	static int cached = -1;

	if (cached < 0)
	{
		char const *pt = getenv("HALO_PT");
		char const *views = getenv("HALO_LT2_VIEWS");
		char const *audit = getenv("HALO_LT2_AUDIT");

		cached = (!pt || strcmp(pt, "0") != 0) &&
			!(views && !strcmp(views, "1")) &&
			!(audit && *audit);
	}
	return cached != 0;
}

/* whether a BSP switched to mid-level may wait for its bake */
static boolean lt2_bake_hold_switch_possible(
	void)
{
	static int fixed = -1;

	if (fixed < 0)
		fixed = config_real("debug.frame_time") > 0.0 || halo_fixed_step();
	return !fixed && !halo_server_mode() && !halo_loading_map_shown() && lt_lights_pass_on() &&
		!lt2_bake_hold_sources_only() && !main_menu_is_loaded() && game_in_progress();
}

void lt2_bake_hold_bsp_switched(
	void)
{
	if (!lt2_bake_hold_switch_possible())
		return;
	lt2_bake_hold.switched = TRUE;
	lt2_bake_hold.switch_screen = FALSE;
	lt2_bake_hold.switch_frames = 0;
	lt2_bake_hold.began = SDL_GetTicksNS();
	lt2_bake_hold.connection = game_connection();
}

static void lt2_bake_hold_switch_end(
	char const *why)
{
	if (lt2_bake_hold.switch_screen)
	{
		halo_loading_screen_progress(1.0f, NULL);
		halo_loading_screen_end();
	}
	platform_log("lt2 bake hold: a BSP switched to (%d): its bake %s after %.1f s%s, at tick %ld",
		global_structure_bsp_index, why, (double)(SDL_GetTicksNS() - lt2_bake_hold.began) * 1.0e-9,
		lt2_bake_hold.switch_screen ? " of the loading screen" : "", game_time_get());
	lt2_bake_hold.switched = lt2_bake_hold.switch_screen = FALSE;
}

/* a picture drawn while a BSP switched to waits for its bake */
static void lt2_bake_hold_switch_frame(
	void)
{
	float progress;
	unsigned long seconds_left;
	int wait;

	if (!lt2_bake_hold_switch_possible())
	{
		lt2_bake_hold_switch_end("not waited for");
		return;
	}
	if (++lt2_bake_hold.switch_frames < LT2_BAKE_HOLD_SWITCH_FRAMES)
		return;
	wait = xgpu_backend_lt2_bake_hold(lt2_bake_hold.switch_screen, &progress, &seconds_left);
	if (!wait || (wait & XGPU_BAKE_WHOLE))
	{
		lt2_bake_hold_switch_end(wait ? "whole (made, or read from its file)" : "settled");
		return;
	}
	if (!lt2_bake_hold.switch_screen && ((wait & XGPU_BAKE_FRESH) ||
		(double)(SDL_GetTicksNS() - lt2_bake_hold.began) * 1.0e-9 > LT2_BAKE_HOLD_SWITCH_SECONDS))
	{
		lt2_bake_hold.switch_screen = TRUE;
		halo_loading_screen_begin(TRUE);
		platform_log("lt2 bake hold: a BSP switched to (%d) has no bake: the loading screen held for it at tick %ld "
			"(%s)", global_structure_bsp_index, game_time_get(), lt2_bake_hold.connection == _game_connection_local ||
			lt2_bake_hold.connection == _game_connection_film_playback ? "the game's clock stopped meanwhile" :
			"a network game: its clock runs on");
	}
	if (lt2_bake_hold.switch_screen)
	{
		char caption[96];
		int percent = (int)(progress * 100.0f);

		percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
		if (seconds_left > 0)
			snprintf(caption, sizeof(caption), "PREPARING LIGHTING %d%% (ONE TIME), ABOUT %lu SECONDS LEFT", percent, seconds_left);
		else if (percent > 0)
			snprintf(caption, sizeof(caption), "PREPARING LIGHTING %d%% (ONE TIME)", percent);
		else
			snprintf(caption, sizeof(caption), "PREPARING LIGHTING");
		halo_loading_screen_progress(progress < 0.99f ? progress : 0.99f, caption);
	}
}

int lt2_bake_hold_frame(
	void)
{
	float progress;
	unsigned long seconds_left;

	if (lt2_bake_hold.switched)
	{
		lt2_bake_hold_switch_frame();
		return FALSE;
	}

	/* (the map's screen gone meanwhile: a new load, the game left) */
	if (!lt2_bake_hold_possible())
	{
		lt2_bake_hold.decided = lt2_bake_hold.held = FALSE;
		return FALSE;
	}
	lt2_bake_hold.decided = TRUE;
	if (xgpu_backend_lt2_bake_hold(TRUE, &progress, &seconds_left))
	{
		if (!lt2_bake_hold.held)
		{
			lt2_bake_hold.held = TRUE;
			lt2_bake_hold.began = SDL_GetTicksNS();
			lt2_bake_hold.connection = game_connection();
			platform_log("lt2 bake hold: the loading screen held for the lighting's bake at tick %ld (%s)",
				game_time_get(), lt2_bake_hold.connection == _game_connection_local ||
				lt2_bake_hold.connection == _game_connection_film_playback ?
				"the game's clock stopped meanwhile" : "a network game: its clock runs on");
		}
		if (lt2_bake_hold_sources_only())
		{
			if (SDL_GetTicksNS() - lt2_bake_hold.began >= 500000000ULL)
				halo_loading_bake(-1.0f, 0);
		}
		else
		{
			halo_loading_bake(progress, seconds_left);
		}
		return TRUE;
	}
	if (lt2_bake_hold.held)
	{
		lt2_bake_hold.held = FALSE;
		halo_loading_bake_end();
		platform_log("lt2 bake hold: the screen given back after %.1f s, at tick %ld",
			(double)(SDL_GetTicksNS() - lt2_bake_hold.began) * 1.0e-9, game_time_get());
	}
	return FALSE;
}

float lt2_bake_hold_seconds(
	float seconds)
{
	/* (from the level's first tick on: a campaign level's first tick runs
	its scripts' start, which may place lights and switch its BSP, and the
	bake is the level's as it plays; a multiplayer map's first picture comes
	at its third) */
	if ((lt2_bake_hold.held || lt2_bake_hold.switched) && game_time_get() >= LT2_BAKE_HOLD_FIRST_TICK &&
		(game_connection() == _game_connection_local || game_connection() == _game_connection_film_playback))
	{
		return 0.0f;
	}
	return seconds;
}

int lt2_bake_hold_active(
	void)
{
	return lt2_bake_hold.held || lt2_bake_hold.switched;
}
