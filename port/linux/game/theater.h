/*
THEATER.H

Halo 3-style Theater playback mode built on top of GOAT H1's deterministic
demo recording/playback system (port/linux/game/demo.c, docs/demos.md):
- Main Menu -> Theater browser (theater_menu.c, screens/theater.xml)
- In-game Theater HUD, timeline scrubber, speed/step controls, player POV
  switching, 3-mode camera (1st Person, 3rd Person Orbit, Free Cam), and
  seamless Photo Mode handoff (theater.c).
*/

#ifndef __HALO_PORT_THEATER_H
#define __HALO_PORT_THEATER_H

#ifdef __cplusplus
extern "C" {
#endif

struct render_window;
struct widget_instance;
struct event_record;
struct menu_table_source;

/* ---------- Theater browser menu (theater_menu.c, screens/theater.xml) */

extern struct menu_table_source const theater_menu_source;

int theater_menu_value(char const *name, char *value, unsigned long size);
int theater_menu_action(struct widget_instance *widget, struct event_record *event,
	char const *name, short row, int *deleted);
void theater_menu_request_reopen(void);
void theater_menu_on_main_menu(boolean main_menu_loaded);

/* ---------- In-game Theater playback controller & HUD (theater.c) */

int theater_active(void);
int theater_hud_hidden(void);
int theater_suppress_game_hud(void);
int theater_wants_neutral_perspective(void);
int theater_wants_paused(void);
int theater_camera_override_active(void);
int theater_cursor_active(void);
int theater_exporting(void);

void theater_toggle_hud(void);
void theater_update(boolean main_menu_loaded);
void theater_apply_camera(struct render_window *window);
void theater_draw_overlay(void);

void theater_exit_to_browser(void);
void theater_exit_to_main_menu(void);

#ifdef __cplusplus
}
#endif

#endif
