/*
RENDER_INTERPOLATION.H

Public declarations for port/linux/game/render_interpolation.c shared with the
game's sources (HUD continuous meter interpolation).
*/

#ifndef RENDER_INTERPOLATION_H
#define RENDER_INTERPOLATION_H

/* ---------- constants */

enum
{
	RENDER_INTERPOLATION_METER_SHIELD = 0,
	RENDER_INTERPOLATION_METER_FLASHLIGHT,
	RENDER_INTERPOLATION_METER_WEAPON_HEAT,
	RENDER_INTERPOLATION_METER_WEAPON_AGE
};

/* ---------- prototypes/RENDER_INTERPOLATION.C */

real render_interpolation_hud_meter(
	short local_player_index,
	short kind,
	real latest_value);

#endif
