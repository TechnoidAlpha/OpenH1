/* royale_hud.h: Royale's HUD in Halo's own style: squads and players left, the teammate on the tracker and nav marker, the beam warning (port/linux/game/royale_hud.c)

Core (royale.c) calls these once each; this module owns everything inside
them. Presentation only: read synced Royale state, never change it, so every
screen shows the same thing. */
#ifndef HALO_ROYALE_HUD_H
#define HALO_ROYALE_HUD_H

#include "cseries.h"
#include "math/real_math.h"

struct royale_map_config;

void royale_hud_start(struct royale_map_config const *config);
void royale_hud_reset(void);
void royale_hud_tick(void);
/* the screen's drawing for this local player (after the world) */
void royale_hud_draw(short local_player_index);

/* (Glassed's and Duel's) a line centered in bounds, in the HUD's font at its
own size, or smaller where the view is too narrow for it (a split screen's) */
void royale_hud_fitted_text(rectangle2d const *bounds, wchar_t const *text, real_argb_color const *color);
/* (the gulag's) the colour of a line that flashes as THE GULAG IS CLOSED does,
this frame */
real_argb_color royale_hud_alarm_color(void);
/* (Glassed's) how to leave the Pelican, once jump does: the title's and the
banner's */
#define ROYALE_PRESS_JUMP_LINE L"PRESS JUMP TO DROP"
/* (a ring's) THE GULAG IS CLOSED shows this long once its surge starts */
#define ROYALE_HUD_GULAG_CLOSED_SECONDS 5.0f

/* the HUD's hooks (hud_unit.c, motion_sensor.c): the motion tracker is
shown in Royale (its squadmate alone on it: the game type draws no other
units); the squadmate's blip (where the view's player's mate is drawn,
relative to the view's camera in world units), FALSE if none */
boolean royale_hud_motion_sensor_shown(long player_index);
boolean royale_hud_tracker_mate(short local_player_index, real_point2d *offset, boolean *downed);
/* (glassed_map_screen.c's) a player's name, "-" for none; a number under a
hundred in the timer's two digits, their right edge at x and their top at
y in the view, scale times the counter's size, flashing as the timer does
at its end; those digits' width and height at a scale of 1 */
void royale_hud_player_name(long player_index, wchar_t *name, short count);
void royale_hud_timer_digits(short local_player_index, short right, short top, short value, boolean flash, real scale);
void royale_hud_digit_size(short *width, short *height);
/* (the same) what holding action would do for the player now, or does: a
Pelican called at a beacon, their mate revived; the progress of it, under 0
while it is not held. FALSE for nothing to say */
boolean royale_hud_action_words(long player_index, wchar_t *text, short count, real *progress);
/* the player is the viewer's squadmate */
boolean royale_hud_squadmate(long viewer_player_index, long player_index);

#endif
