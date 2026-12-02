#ifndef __HUD_WEAPON_H
#define __HUD_WEAPON_H
#pragma once

struct player_datum;

void hud_initialize_weapon_interface(
	void);
void hud_initialize_weapon_interface_for_new_map(
	void);

void hud_dispose_weapon_interface_from_old_map(
	void);
void hud_dispose_weapon_interface(
	void);

/* port: network co-op (port/linux/game/network_coop.c) */
long hud_weapon_port_script_flags(
	void);
void hud_weapon_port_set_script_flags(
	long flags);
void scripted_hud_show_crosshair(
	boolean show);
/* port: every weapon's and grenade's HUD drawn
(port/linux/game/render_enumerate.c) */
void hud_weapon_port_enumerate(
	short local_player_index);
/* port: the crosshairs also have draws in each VR eye */
void hud_weapon_port_enumerate_crosshairs(void);

void hud_fix_weapon_data(
	short old_local_player_index,
	short new_local_player_index);

void hud_update_weapon(
	void);
/* port: the weapon HUD's flash times and the crosshairs' flashes let go
of, a frame's step of them once a tick (hud.c's hud_tick_begin) */
void hud_weapon_interface_tick(
	struct player_datum *player);
void hud_render_weapon_interface(
	struct player_datum *player);
/* port: a unit's weapon's crosshairs, the aim's and the zoom's, each piece
handed to piece (port/linux/game/spartan_link.c's feeds of teammates):
hud_weapon.c's hud_weapon_unit_crosshairs */
struct bitmap_data;
typedef void (*hud_weapon_crosshair_piece_proc)(void *context, struct bitmap_data const *bitmap,
	real_rectangle2d const *clip, real_rectangle2d const *bounds, pixel32 color, boolean hide_outside_area);
boolean hud_weapon_unit_crosshairs(
	long unit_index,
	boolean on_enemy,
	hud_weapon_crosshair_piece_proc piece,
	void *context);
#ifdef HALO_VR
void hud_render_weapon_crosshairs(
	struct player_datum *player);
void hud_render_weapon_zoomed(
	struct player_datum *player);
#endif

#endif // __HUD_WEAPON_H
