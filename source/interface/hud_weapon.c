/*
HUD_WEAPON.C

symbols in this file:
000C7E70 0040:
	_hud_initialize_weapon_interface (0000)
000C7EB0 0040:
	_hud_initialize_weapon_interface_for_new_map (0000)
000C7EF0 0010:
	_hud_dispose_weapon_interface_from_old_map (0000)
000C7F00 0010:
	_hud_dispose_weapon_interface (0000)
000C7F10 0030:
	_scripted_hud_show_crosshair (0000)
000C7F40 0070:
	_get_hud_state (0000)
000C7FB0 0070:
	_get_crosshair_state (0000)
000C8020 0050:
	_code_000c8020 (0000)
000C8070 02e0:
	_code_000c8070 (0000)
000C8350 0020:
	_strip_path_name (0000)
000C8370 08d0:
	_code_000c8370 (0000)
000C8C40 00a0:
	_hud_fix_weapon_data (0000)
000C8CE0 05c0:
	_code_000c8ce0 (0000)
000C92A0 0a60:
	_code_000c92a0 (0000)
000C9D00 0270:
	_hud_update_weapon (0000)
000C9F70 01f0:
	_hud_render_weapon_interface (0000)
002702F8 0013:
	??_C@_0BD@NOPIHEPB@weapon_hud_globals?$AA@ (0000)
0027030C 0026:
	??_C@_0CG@DOLNIFA@c?3?2halo?2SOURCE?2interface?2hud_wea@ (0000)
00270334 0015:
	??_C@_0BF@HCPMNCNB@hud?5weapon?5interface?$AA@ (0000)
00270350 0008:
	__real@3ff4000000000000 (0000)
00270358 0052:
	??_C@_0FC@PHPDNACJ@frame?5index?5NONE?5when?5drawing?5cr@ (0000)
002703AC 0030:
	??_C@_0DA@GANDHJMM@too?5many?5levels?5in?5current?5weapo@ (0000)
00453AC4 0004:
	_weapon_hud_globals (0000)
*/

/* ---------- headers */

#include "cseries/cseries.h"
#include "passenger_camera.h" /* port: port/linux/game/passenger_camera.c */
#include "cseries/errors.h"
#include "bitmaps/bitmap_group.h"
#include "cache/texture_cache.h"
#include "game/game.h"
#include "game/game_globals.h"
#include "game/players.h"
#include "cache/cache_files.h" /* port: (hud_weapon_port_enumerate) */
#include "interface/hud_draw.h"
#include "interface/hud.h"
#include "interface/hud_definitions.h"
#include "interface/hud_weapon.h"
#include "interface/unit_hud_interface_definition.h"
#include "interface/weapon_hud_interface_definition.h"
#include "mcc_grenades.h" /* port: port/linux/game/mcc_grenades.h */
#include "items/weapon_definitions.h"
#include "items/weapons.h"
#include "objects/objects.h"
#include "render/render.h"
#include "saved games/game_state.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "tag_files/tag_files.h"
#include "tag_files/tag_groups.h"
#include "units/unit_definitions.h"
#include "units/units.h"
#include "custom_edition_hud.h" /* port: CE warning placement and reticle classification */
#include "view_fov.h" /* port: port/linux/game/view_fov.c (the zoomed reticle's scale) */
#include "mcc_hud_draw.h" /* port: port/linux/game/mcc_hud_draw.c */
#include "headshot_indicator.h" /* port: port/linux/game/headshot_indicator.c */
#include "render_interpolation.h" /* port: port/linux/game/render_interpolation.c */

#include <math.h>
#include <string.h>

/* port: the high-res HUD's texture of some of a bitmap's sprites (the
reticle's warnings), port/linux/game/hud_hires_tags.c */
struct bitmap_data const *hud_hires_sprite_bitmap(struct bitmap_data const *bitmap, short sequence_index);

#ifdef HALO_VR
/* port/linux/game/vr_scope.c: a scope's view is shown in the VR mode,
raised to an eye or smart-linked (a window about the reticle), showing
the zoom (port/linux/src/d3d8_device.c): the zoomed view's
elements (the zoom's crosshairs, the readout with its arc and the side
panel's waveform; the range ticks; the sniper's target distance and
elevation at the reticle) are not drawn, which would float beside it. The
smart-link's window draws them over its own view instead, they alone
(hud_render_weapon_zoomed) */
boolean vr_scope_shown(void);
static boolean hud_weapon_zoomed_only;
/* port/linux/game/vr_death.c: the HUD booting as the player is back from
the death cam (the ammo counting up) */
real vr_death_hud_boot(short part);
#define HUD_WEAPON_ZOOMED_HIDDEN(zoomed_layout) \
	((zoomed_layout) ? vr_scope_shown() && !hud_weapon_zoomed_only : hud_weapon_zoomed_only)
#define HUD_WEAPON_ZOOMED_ONLY hud_weapon_zoomed_only
#else
#define HUD_WEAPON_ZOOMED_HIDDEN(zoomed_layout) FALSE
#define HUD_WEAPON_ZOOMED_ONLY FALSE
#endif

/* ---------- constants */

enum hud_crosshair_show_flags
{
	_hud_crosshair_show_bit = 0
};

enum
{
	GRENADE_HUD_INTERFACE_TAG = 'grhi',
	WEAPON_HUD_INTERFACE_TAG = 'wphi',
	MAXIMUM_WEAPON_HUD_DEFINITION_DEPTH = 16,
	NUMBER_OF_WEAPON_HUD_FLASH_REFERENCES = 8,
	NUMBER_OF_WEAPON_HUD_CROSSHAIR_STATES = 19,
};

enum weapon_crosshair_type
{
	_crosshair_state_aim = 0,
	_crosshair_state_zoom,
	_crosshair_state_charge,
	_crosshair_state_flash_ammo,
	_crosshair_state_flash_heat,
	_crosshair_state_flash_total_ammo,
	_crosshair_state_flash_total_battery,
	_crosshair_state_reload,
	_crosshair_state_fired_with_no_ammo,
	_crosshair_state_threw_with_no_grenade,
	_crosshair_state_flash_ammo_none_for_reload,
	_crosshair_state_flash_secondary_ammo,
	_crosshair_state_flash_secondary_total_ammo,
	_crosshair_state_secondary_reload,
	_crosshair_state_fired_secondary_with_no_ammo,
	_crosshair_state_flash_secondary_ammo_none_for_reload,
	_crosshair_state_primary_trigger_ready,
	_crosshair_state_secondary_trigger_ready,
	_crosshair_state_flash_fired_battery_depleted,
	NUMBER_OF_CROSSHAIR_STATES,
};

enum hud_scaling_flags
{
	_hud_dont_scale_offset_bit = 0,
	_hud_dont_scale_size_bit,
	_hud_use_high_resolution_scale_bit,
};

enum hud_crosshair_flags
{
	_hud_crosshair_flashes_bit = 0,
	_hud_crosshair_not_a_sprite_bit,
	_hud_crosshair_not_on_default_zoom_bit,
	_hud_crosshair_show_sniper_data_bit,
	_hud_crosshair_hide_outside_area_bit,
	_hud_crosshair_one_zoom_level_bit,
	_hud_crosshair_only_on_default_zoom_bit,
	_hud_crosshair_runtime_invalid_bit,
};

/* TU-local copy: bitmap_group.h does not own the bitmap group type enum; the existing
   copies are in bitmaps/bitmap_extract.c (complete), bitmaps/bitmap_group.c and
   interface/hud_draw.c. */
enum bitmap_group_type
{
	_bitmap_group_type_2d_textures = 0,
	_bitmap_group_type_3d_textures,
	_bitmap_group_type_cube_maps,
	_bitmap_group_type_sprites,
	_bitmap_group_type_interface_bitmaps,
	NUMBER_OF_BITMAP_GROUP_TYPES
};

enum weapon_overlay_on_flags
{
	_weapon_overlay_on_flashing_bit = 0,
	_weapon_overlay_on_empty_bit,
	_weapon_overlay_on_reload_bit,
	_weapon_overlay_on_default_bit,
	_weapon_overlay_on_always_bit,
};

enum grenade_overlay_on_flags
{
	_grenade_overlay_on_flashing_bit = 0,
	_grenade_overlay_on_empty_bit,
	_grenade_overlay_on_default_bit,
	_grenade_overlay_on_always_bit,
};

enum
{
	_hud_use_parent_flash_parameters_bit = 0,
	_hud_element_runtime_invalid_bit = 0,
	_weapon_number_divide_by_clip_size_bit = 0,
};

/* ---------- macros */

#define grenade_hud_interface_definition_get(index) \
	((struct grenade_hud_interface_definition *)tag_get( \
		GRENADE_HUD_INTERFACE_TAG, \
		(index)))
#define weapon_hud_interface_definition_get(index) \
	((struct weapon_hud_interface_definition *)tag_get( \
		WEAPON_HUD_INTERFACE_TAG, \
		(index)))

/* ---------- structures */

struct weapon_hud_state
{
	long last_weapon_flash_time[NUMBER_OF_WEAPON_HUD_FLASH_REFERENCES];
	long last_weapon_index;
	long last_grenade_flash_time;
};

union crosshair_state_value
{
	long reference_data;
	real frame_index;
};

struct crosshair_state
{
	union crosshair_state_value value;
};

struct crosshair_hud_state
{
	struct crosshair_state states[NUMBER_OF_WEAPON_HUD_CROSSHAIR_STATES];
	unsigned long render_flags;
};

struct weapon_hud_globals
{
	struct weapon_hud_state hud_states[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];
	struct crosshair_hud_state crosshair_states[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];
	long script_flags;
};

struct weapon_interface_magazine_state
{
	boolean reloading;
	boolean can_fire;
	short rounds_loaded;
	short rounds_loaded_maximum;
	short rounds_remaining;
	short rounds_remaining_maximum;
};

struct weapon_interface_state
{
	real heat;
	real age;
	boolean overheated;
	byte pad09;
	short magazine_count;
	struct weapon_interface_magazine_state magazines[2];
};

struct number_hud_element_definition
{
	struct hud_placement_definition placement;
	struct hud_color_definition colors;
	char digits;
	byte number_flags;
	char fractional_digits;
	byte pad;
	long unused[3];
};

struct weapon_hud_overlay_definition
{
	struct tag_reference bitmap;
	struct tag_block items;
};

struct grenade_count_panel_definition
{
	struct static_hud_element_definition background;
	struct number_hud_element_definition numbers;
	short flash_cutoff;
	short pad;
};

struct grenade_hud_interface_definition
{
	struct hud_absolute_placement_definition absolute_placement;
	struct static_hud_element_definition background;
	struct grenade_count_panel_definition grenade_count_panel;
	struct weapon_hud_overlay_definition overlays;
	struct tag_block warning_sounds;
	long unused0[17];
	struct tag_reference messaging_icon_bitmap;
	long unused1[12];
};

struct weapon_hud_element_header
{
	short state_type;
	short runtime_flags;
	short use_on_map_type;
	short pad;
	long unused[7];
};

struct weapon_hud_static_element
{
	struct weapon_hud_element_header header;
	struct static_hud_element_definition static_element;
	long unused[10];
};

struct weapon_hud_meter_element
{
	struct weapon_hud_element_header header;
	struct meter_hud_element_definition meter_element;
	long unused[10];
};

struct weapon_hud_number_element
{
	struct weapon_hud_element_header header;
	struct number_hud_element_definition number_element;
	word weapon_flags;
	short pad;
	long unused[9];
};

struct weapon_hud_overlays_element
{
	short state_type;
	short runtime_flags;
	short use_on_map_type;
	short pad;
	long unused[7];
	struct weapon_hud_overlay_definition overlays;
	long unused2[10];
};

struct weapon_hud_crosshair_definition
{
	struct tag_reference bitmap;
	struct tag_block items;
};

struct weapon_hud_crosshairs_element
{
	short crosshair_type;
	short runtime_flags;
	short use_on_map_type;
	short pad;
	long unused[7];
	struct weapon_hud_crosshair_definition crosshairs;
	long unused2[10];
};

struct weapon_hud_crosshair_item
{
	struct hud_placement_definition placement;
	struct hud_color_definition colors;
	short frame_rate;
	short sequence_index;
	unsigned long flags;
	long unused[8];
};

typedef char weapon_hud_state_size_assert[
	sizeof(struct weapon_hud_state) == 0x28 ? 1 : -1];
typedef char crosshair_state_size_assert[
	sizeof(struct crosshair_state) == 0x4 ? 1 : -1];
typedef char crosshair_hud_state_size_assert[
	sizeof(struct crosshair_hud_state) == 0x50 ? 1 : -1];
typedef char weapon_hud_globals_script_flags_offset_assert[
	offsetof(struct weapon_hud_globals, script_flags) == 0x1E0 ? 1 : -1];
typedef char weapon_hud_globals_size_assert[
	sizeof(struct weapon_hud_globals) == 0x1E4 ? 1 : -1];
typedef char weapon_interface_state_size_assert[
	sizeof(struct weapon_interface_state) == 0x20 ? 1 : -1];
typedef char number_hud_element_definition_size_assert[
	sizeof(struct number_hud_element_definition) == 0x54 ? 1 : -1];
typedef char grenade_hud_interface_definition_size_assert[
	sizeof(struct grenade_hud_interface_definition) == 0x1F8 ? 1 : -1];
typedef char weapon_hud_interface_definition_size_assert[
	sizeof(struct weapon_hud_interface_definition) == 0x17C ? 1 : -1];
typedef char weapon_hud_crosshairs_element_size_assert[
	sizeof(struct weapon_hud_crosshairs_element) == 0x68 ? 1 : -1];
typedef char weapon_hud_crosshair_item_size_assert[
	sizeof(struct weapon_hud_crosshair_item) == 0x6C ? 1 : -1];
typedef char hud_weapon_globals_default_weapon_hud_index_offset_assert[
	offsetof(struct hud_globals_definition, defaults.default_weapon_hud.index) == 0x2CC ? 1 : -1];

/* ---------- prototypes */

static struct weapon_hud_state *get_hud_state(
	short local_player_index);
char *strip_path_name(
	char *path);
static struct crosshair_hud_state *get_crosshair_state(
	short local_player_index);
static void play_weapon_hud_sounds(
	short local_player_index,
	long hud_index,
	struct weapon_interface_state *weapon_state);
static void render_grenade_hud(
	short local_player_index,
	long unit_index);
static void crosshairs_draw(
	struct player_datum *player,
	long weapon_index,
	long hud_index,
	struct weapon_interface_state *weapon_state);
static void hud_update_weapon_local_player(
	short local_player_index,
	long weapon_index,
	long hud_index,
	struct weapon_interface_state *weapon_state);
static void render_weapon_hud(
	long hud_index,
	short local_player_index,
	struct weapon_definition const *weapon_definition,
	struct weapon_interface_state const *weapon_state,
	short const *new_state_flags,
	short const *new_overlay_flags,
	short const *new_numbers);
static boolean weapon_hud_state_index_valid(
	short state_index,
	short state_count);
static void weapon_hud_state_flags(
	struct weapon_flash_state_definition const *cutoffs,
	struct weapon_interface_state const *weapon_state,
	short *state_flags);

/* ---------- globals */

static struct weapon_hud_globals *weapon_hud_globals = NULL;
/* port: a crosshair's bad sequence or bitmap was reported (once) */
static boolean crosshair_bad_bitmap_reported = FALSE;

/* ---------- public code */

void hud_initialize_weapon_interface(
	void)
{
	weapon_hud_globals = game_state_malloc(
		"hud weapon interface",
		NULL,
		sizeof(*weapon_hud_globals));

	match_assert(
		"c:\\halo\\SOURCE\\interface\\hud_weapon.c",
		0x6B,
		weapon_hud_globals);

	return;
}

void hud_initialize_weapon_interface_for_new_map(
	void)
{
	match_assert(
		"c:\\halo\\SOURCE\\interface\\hud_weapon.c",
		0x73,
		weapon_hud_globals);

	csmemset(
		weapon_hud_globals,
		NONE,
		sizeof(*weapon_hud_globals));
	/* port: no crosshair drawn until hud_update_weapon has worked out its
	states (each tick). Drawn from the states above, all NONE, the default
	weapon HUD's aim crosshair has frame NONE (crosshairs_draw's assertion,
	and a sprite before the first in a release build): a distributed client's
	player takes its unit when the host's word of it arrives, between ticks,
	and without its weapons until the next word of what it carries, so a
	frame could draw that crosshair before the next tick updated it. */
	{
		short local_player_index;

		for (local_player_index = 0; local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
			weapon_hud_globals->crosshair_states[local_player_index].render_flags = 0;
	}

	return;
}

void hud_dispose_weapon_interface_from_old_map(
	void)
{
	return;
}

void hud_dispose_weapon_interface(
	void)
{
	return;
}

void scripted_hud_show_crosshair(
	boolean show)
{
	SET_FLAG(
		weapon_hud_globals->script_flags,
		_hud_crosshair_show_bit,
		show);

	return;
}

/* port: the scripts' crosshair flag, for network co-op
(port/linux/game/network_coop.c) */
long hud_weapon_port_script_flags(
	void)
{
	return weapon_hud_globals->script_flags;
}

void hud_weapon_port_set_script_flags(
	long flags)
{
	weapon_hud_globals->script_flags = flags;
}

static struct weapon_hud_state *get_hud_state(
	short local_player_index)
{
	match_assert(
		"c:\\halo\\SOURCE\\interface\\hud_weapon.c",
		0x1AE,
		local_player_index>=0 &&
			local_player_index<MAXIMUM_NUMBER_OF_LOCAL_PLAYERS);
	match_assert(
		"c:\\halo\\SOURCE\\interface\\hud_weapon.c",
		0x1AF,
		weapon_hud_globals);

	return &weapon_hud_globals->hud_states[local_player_index];
}

static struct crosshair_hud_state *get_crosshair_state(
	short local_player_index)
{
	match_assert(
		"c:\\halo\\SOURCE\\interface\\hud_weapon.c",
		0x1B7,
		local_player_index>=0 &&
			local_player_index<MAXIMUM_NUMBER_OF_LOCAL_PLAYERS);
	match_assert(
		"c:\\halo\\SOURCE\\interface\\hud_weapon.c",
		0x1B8,
		weapon_hud_globals);

	return &weapon_hud_globals->crosshair_states[local_player_index];
}

static void play_weapon_hud_sounds(
	short local_player_index,
	long hud_index,
	struct weapon_interface_state *weapon_state)
{
	(void)weapon_state;

	if (hud_index != NONE)
	{
		unit_try_and_get(
			local_player_get_player_index(local_player_index) == NONE ?
				NONE :
				player_get(
					local_player_get_player_index(local_player_index))->unit_index);
	}

	return;
}

/* port: the grenades' HUD a unit shows, and its draw flags (flashing,
disabled, in multiplayer); NULL when it shows none (render_grenade_hud's
tests, which hud_weapon_interface_tick keeps its flash time by too) */
static struct grenade_hud_interface_definition *grenade_hud_shown(
	long unit_index,
	short *draw_flags)
{
	struct unit_datum *unit = unit_get(unit_index);
	long weapon_index = unit_inventory_get_weapon(
		unit_index,
		unit->unit.current_weapon_index);
	struct unit_datum *parent_unit;
	short grenade_type;
	struct game_globals_grenade *grenade;
	long hud_index;
	struct grenade_hud_interface_definition *definition;

	if (weapon_prevents_grenade_throwing(weapon_index) ||
		unit->unit.current_grenade_index == NONE)
	{
		return NULL;
	}

	parent_unit = unit_try_and_get(unit->object.parent_object_index);
	if (parent_unit &&
		(parent_unit->unit.driver_object_index == unit_index ||
			parent_unit->unit.gunner_object_index == unit_index))
	{
		return NULL;
	}

	grenade_type = unit_get_current_grenade_type(unit_index);
	if (grenade_type == NONE)
		return NULL;

	grenade = TAG_BLOCK_GET_ELEMENT(
		&scenario_get_game_globals()->grenades,
		grenade_type,
		struct game_globals_grenade);
	hud_index = grenade->hud_interface.index;
	if (hud_index == NONE)
		return NULL;

	definition = grenade_hud_interface_definition_get(hud_index);
	*draw_flags = unit->unit.grenade_counts[unit->unit.current_grenade_index] <=
		definition->grenade_count_panel.flash_cutoff;
	SET_FLAG(
		*draw_flags,
		_hud_draw_disabled_bit,
		unit->unit.grenade_counts[unit->unit.current_grenade_index] == 0);
	SET_FLAG(*draw_flags, _hud_draw_in_multiplayer_bit, local_player_count() > 1);

	return definition;
}

static void render_grenade_hud(
	short local_player_index,
	long unit_index)
{
	long return_eip = get_return_eip();
	long stack_buffer[STACK_BUFFER_LENGTH];
	struct unit_datum *unit;
	struct weapon_hud_state *hud_state;
	struct grenade_hud_interface_definition *definition;
	short draw_flags = 0;

	/* port: MCC's expanded grenade types have their own HUD (mcc_grenades.c) */
	if (mcc_grenades_active())
	{
		mcc_grenades_hud(local_player_index, unit_index);
		return;
	}
	csmemset(
		stack_buffer,
		0x62,
		sizeof(stack_buffer));

	unit = unit_get(unit_index);
	hud_state = get_hud_state(local_player_index);
	definition = grenade_hud_shown(unit_index, &draw_flags);
	if (!definition)
		goto finished;
	/* port: (its flash time the ticks', hud_weapon_interface_tick: the frames
	set it, game state) */

	if (definition->background.interface_bitmap.index != NONE)
	{
		hud_draw_static_element(
			local_player_index,
			&definition->absolute_placement,
			&definition->background,
			draw_flags,
			hud_state->last_grenade_flash_time);
	}

	if (definition->grenade_count_panel.background.interface_bitmap.index != NONE)
	{
		hud_draw_static_element(
			local_player_index,
			&definition->absolute_placement,
			&definition->grenade_count_panel.background,
			draw_flags,
			hud_state->last_grenade_flash_time);
	}

	if (definition->grenade_count_panel.numbers.digits)
	{
		hud_draw_numbers(
			local_player_index,
			&definition->absolute_placement,
			&definition->grenade_count_panel.numbers,
			unit_get_grenade_count(
				unit_index,
				unit_get_current_grenade_type(unit_index)),
			NONE,
			draw_flags,
			hud_state->last_grenade_flash_time,
			0.0f);
	}

	if (definition->overlays.bitmap.index != NONE)
	{
		short overlay_flags =
			unit->unit.grenade_counts[unit->unit.current_grenade_index] <=
			definition->grenade_count_panel.flash_cutoff;

		SET_FLAG(
			overlay_flags,
			_grenade_overlay_on_empty_bit,
			unit->unit.grenade_counts[unit->unit.current_grenade_index] == 0);
		SET_FLAG(overlay_flags, _grenade_overlay_on_default_bit, overlay_flags == 0);
		SET_FLAG(overlay_flags, _grenade_overlay_on_always_bit, TRUE);
		hud_draw_weapon_overlays(
			local_player_index,
			&definition->absolute_placement,
			&definition->overlays,
			overlay_flags,
			hud_state->last_grenade_flash_time,
			draw_flags,
			local_player_count() > 1);
	}

finished:
	match_assert_stack_frame("c:\\halo\\SOURCE\\interface\\hud_weapon.c", 0x3A2);
	return;
}

static void hud_update_weapon_local_player(
	short local_player_index,
	long weapon_index,
	long hud_index,
	struct weapon_interface_state *weapon_state)
{
	long return_eip = get_return_eip();
	long stack_buffer[STACK_BUFFER_LENGTH];
	struct player_datum *player;
	long unit_index;
	struct unit_datum *unit;
	struct crosshair_hud_state *crosshair;
	struct weapon_hud_interface_definition *root_definition;

	csmemset(
		stack_buffer,
		0x62,
		sizeof(stack_buffer));
	player = player_get(local_player_get_player_index(local_player_index));
	unit_index = player->unit_index;
	unit = unit_try_and_get(unit_index);
	if (!unit)
		goto finished;

	crosshair = get_crosshair_state(player->local_player_index);
	root_definition = weapon_hud_interface_definition_get(hud_index);
	if (weapon_index != NONE)
	{
		struct weapon_datum *weapon = weapon_get(weapon_index);
		(void)weapon_definition_get(weapon->definition_index);
	}

	{
		struct weapon_hud_interface_definition *weapon_hud_hierarchy[MAXIMUM_WEAPON_HUD_DEFINITION_DEPTH] =
			{ root_definition };
		long weapon_hud_indices[MAXIMUM_WEAPON_HUD_DEFINITION_DEPTH] = { hud_index };
		unsigned long valid_crosshair_types = weapon_hud_hierarchy[0]->valid_crosshair_types_flags;
		long render_flags = 0;
		short definition_count = 1;
		short crosshair_index;
		/* port: a weapon of one magazine has no secondary ammunition to warn
		of. Its second magazine (empty) set the secondary states off: "fired
		secondary with no ammo" at every pull of the trigger, coldsnap's
		master HUD's NO FUEL beside the weapon's own NO AMMO */
		boolean const secondary_magazine = weapon_state->magazine_count > 1;

		if (weapon_index != get_hud_state(local_player_index)->last_weapon_index &&
			weapon_index == NONE)
		{
			csmemset(crosshair, 0, sizeof(*crosshair));
		}

		do
		{
			if (weapon_hud_hierarchy[definition_count - 1]->parent_hud.index == NONE)
				break;
			weapon_hud_indices[definition_count] =
				weapon_hud_hierarchy[definition_count - 1]->parent_hud.index;
			weapon_hud_hierarchy[definition_count] = weapon_hud_interface_definition_get(
				weapon_hud_indices[definition_count]);
			valid_crosshair_types |= weapon_hud_hierarchy[definition_count]->valid_crosshair_types_flags;
			definition_count++;
		}
		while (definition_count < MAXIMUM_WEAPON_HUD_DEFINITION_DEPTH);

		if (definition_count == MAXIMUM_WEAPON_HUD_DEFINITION_DEPTH)
		{
			error(
				_error_silent,
				"too many levels in current weapon hud hierarchy");
		}

		for (crosshair_index = 0;
			crosshair_index < NUMBER_OF_CROSSHAIR_STATES;
			crosshair_index++)
		{
			if (TEST_FLAG(valid_crosshair_types, crosshair_index))
			{
				struct crosshair_state *state = &crosshair->states[crosshair_index];
				short result;

				switch (crosshair_index)
				{
				case _crosshair_state_primary_trigger_ready:
					result = weapon_state->magazines[0].can_fire;
					break;

				/* port: (secondary_magazine) */
				case _crosshair_state_secondary_trigger_ready:
					result = secondary_magazine && weapon_state->magazines[1].can_fire;
					break;

				case _crosshair_state_aim:
					result = weapon_index == NONE ?
						FALSE :
						player_control_get_autoaim_level(player->local_player_index) == 1.0f;
					break;

				case _crosshair_state_zoom:
					result = player_control_get_zoom_level(player->local_player_index) != NONE ?
						player_control_get_zoom_level(player->local_player_index) + 2 :
						1;
					break;

				case _crosshair_state_reload:
					result = weapon_state->magazines[0].reloading;
					break;

				case _crosshair_state_flash_ammo:
					/* The redundant (remaining || loaded) && remaining tests of the four ammo states are first-party:
					   January tests rounds_remaining twice (T+0x205..0x21b) and the later /Od build spells them the
					   same way (0x638534..0x638599). */
					result = (weapon_state->magazines[0].rounds_remaining || weapon_state->magazines[0].rounds_loaded) &&
						weapon_state->magazines[0].rounds_remaining &&
						weapon_state->magazines[0].rounds_loaded <= root_definition->flash_cutoffs.loaded_ammo;
					break;

				case _crosshair_state_flash_heat:
					result = weapon_state->heat * 100.0f >=
						(real)root_definition->flash_cutoffs.heat;
					break;

				case _crosshair_state_flash_total_ammo:
					result = weapon_state->magazines[0].rounds_remaining <=
							root_definition->flash_cutoffs.total_ammo &&
						!weapon_state->magazines[0].reloading;
					break;

				case _crosshair_state_flash_total_battery:
					result = weapon_state->age < 1.0f &&
						(1.0f - weapon_state->age) * 100.0f <=
							(real)root_definition->flash_cutoffs.age;
					break;

				case _crosshair_state_charge:
					result = FALSE;
					break;

				case _crosshair_state_flash_fired_battery_depleted:
					result = (weapon_state->age == 1.0f &&
							TEST_FLAG(unit->unit.control_flags, _unit_control_weapon_primary_trigger_bit)) ||
						state->value.reference_data != NONE;
					break;

				case _crosshair_state_fired_with_no_ammo:
					result = (!weapon_state->magazines[0].rounds_loaded &&
							!weapon_state->magazines[0].rounds_remaining &&
							TEST_FLAG(unit->unit.control_flags, _unit_control_weapon_primary_trigger_bit)) ||
						state->value.reference_data != NONE;
					break;

				case _crosshair_state_threw_with_no_grenade:
				{
					boolean no_grenades = TRUE;
					short grenade_type;

					for (grenade_type = 0; grenade_type < NUMBER_OF_UNIT_GRENADE_TYPES; grenade_type++)
					{
						no_grenades = no_grenades && !unit->unit.grenade_counts[grenade_type];
					}
					/* port: and MCC's expanded grenade types */
					if (mcc_grenades_active() && mcc_grenades_total(unit_index)) no_grenades = FALSE;
					result = (no_grenades &&
							!unit->unit.grenade_throw_state &&
							TEST_FLAG(unit->unit.control_flags, _unit_control_throw_grenade_bit)) ||
						state->value.reference_data != NONE;
					break;
				}

				case _crosshair_state_flash_ammo_none_for_reload:
					result = (weapon_state->magazines[0].rounds_remaining || weapon_state->magazines[0].rounds_loaded) &&
						!weapon_state->magazines[0].rounds_remaining &&
						weapon_state->magazines[0].rounds_loaded <= root_definition->flash_cutoffs.loaded_ammo;
					break;

				/* port: (secondary_magazine) */
				case _crosshair_state_flash_secondary_ammo:
					result = secondary_magazine &&
						(weapon_state->magazines[1].rounds_remaining || weapon_state->magazines[1].rounds_loaded) &&
						weapon_state->magazines[1].rounds_remaining &&
						weapon_state->magazines[1].rounds_loaded <= root_definition->flash_cutoffs.loaded_ammo;
					break;

				/* port: these two read a weapon of one magazine's missing second
				as empty, flashing it and showing it fired empty at each pull */
				case _crosshair_state_flash_secondary_total_ammo:
					result = weapon_state->magazine_count > 1 &&
						weapon_state->magazines[1].rounds_remaining <=
							root_definition->flash_cutoffs.total_ammo &&
						!weapon_state->magazines[1].reloading;
					break;

				/* port: (secondary_magazine) */
				case _crosshair_state_secondary_reload:
					result = secondary_magazine && weapon_state->magazines[1].reloading;
					break;

				case _crosshair_state_fired_secondary_with_no_ammo:
					/* January (T+0x3b7 shared tail `test ch,8`) and the later /Od build (0x638a07
					   `and edx,0x800`) both test the primary trigger for this secondary state. */
					result = weapon_state->magazine_count > 1 &&
						((!weapon_state->magazines[1].rounds_loaded &&
							!weapon_state->magazines[1].rounds_remaining &&
							TEST_FLAG(unit->unit.control_flags, _unit_control_weapon_primary_trigger_bit)) ||
						state->value.reference_data != NONE);
					break;

				/* port: (secondary_magazine) */
				case _crosshair_state_flash_secondary_ammo_none_for_reload:
					result = secondary_magazine &&
						(weapon_state->magazines[1].rounds_remaining || weapon_state->magazines[1].rounds_loaded) &&
						!weapon_state->magazines[1].rounds_remaining &&
						weapon_state->magazines[1].rounds_loaded <= root_definition->flash_cutoffs.loaded_ammo;
					break;

				default:
					match_assert(
						"c:\\halo\\SOURCE\\interface\\hud_weapon.c",
						0x16E,
						!"unreachable");
					result = 0;
					break;
				}

				SET_FLAG(
					render_flags,
					crosshair_index,
					result > 0 || crosshair_index == _crosshair_state_aim);
				switch (crosshair_index)
				{
				case _crosshair_state_aim:
					state->value.reference_data = result;
					break;

				case _crosshair_state_zoom:
					state->value.reference_data = result - 1;
					break;

				case _crosshair_state_charge:
				case _crosshair_state_flash_ammo:
				case _crosshair_state_flash_heat:
				case _crosshair_state_flash_total_ammo:
				case _crosshair_state_flash_total_battery:
				case _crosshair_state_reload:
				case _crosshair_state_fired_with_no_ammo:
				case _crosshair_state_threw_with_no_grenade:
				case _crosshair_state_flash_ammo_none_for_reload:
				case _crosshair_state_flash_secondary_ammo:
				case _crosshair_state_flash_secondary_total_ammo:
				case _crosshair_state_secondary_reload:
				case _crosshair_state_fired_secondary_with_no_ammo:
				case _crosshair_state_flash_secondary_ammo_none_for_reload:
				case _crosshair_state_primary_trigger_ready:
				case _crosshair_state_secondary_trigger_ready:
				case _crosshair_state_flash_fired_battery_depleted:
					if (!result)
					{
						state->value.reference_data = NONE;
					}
					else if (state->value.reference_data == NONE)
					{
						state->value.reference_data = game_time_get();
					}
					break;

				default:
					match_assert(
						"c:\\halo\\SOURCE\\interface\\hud_weapon.c",
						0x197,
						!"unreachable");
					break;
				}
			}
		}

		crosshair->render_flags = render_flags;
	}

finished:
	match_assert_stack_frame("c:\\halo\\SOURCE\\interface\\hud_weapon.c", 0x19E);
	return;
}

static void crosshairs_draw(
	struct player_datum *player,
	long weapon_index,
	long hud_index,
	struct weapon_interface_state *weapon_state)
{
	long return_eip = get_return_eip();
	long stack_buffer[STACK_BUFFER_LENGTH];

	/* port: project the passenger's shot once for all pieces of its reticle */
	if (!passenger_camera_reticle_begin(player->local_player_index, weapon_index))
		return;
	csmemset(
		stack_buffer,
		0x62,
		sizeof(stack_buffer));
	if (TEST_FLAG(weapon_hud_globals->script_flags, _hud_crosshair_show_bit) &&
		hud_index != NONE)
	{
		long unit_index = player->unit_index;
		struct crosshair_hud_state *crosshair = get_crosshair_state(player->local_player_index);
		struct weapon_hud_interface_definition *root_definition = weapon_hud_interface_definition_get(hud_index);
		short map_type_flags = global_scenario_get()->type != _scenario_type_main_menu;

		SET_FLAG(map_type_flags, 1, local_player_count() == 1);
		SET_FLAG(map_type_flags, 2, local_player_count() > 1);
		if (unit_index != NONE)
		{
			struct weapon_definition *weapon_definition = weapon_index == NONE ?
				NULL :
				weapon_definition_get(weapon_get(weapon_index)->definition_index);
			struct weapon_hud_interface_definition *weapon_hud_hierarchy[MAXIMUM_WEAPON_HUD_DEFINITION_DEPTH] = { root_definition };
			long definition_indices[MAXIMUM_WEAPON_HUD_DEFINITION_DEPTH] = { hud_index };
			long render_flags = crosshair->render_flags;
			short definition_count = 1;
			short definition_index;

			do
			{
				if (weapon_hud_hierarchy[definition_count - 1]->parent_hud.index == NONE)
					break;
				definition_indices[definition_count] = weapon_hud_hierarchy[definition_count - 1]->parent_hud.index;
				weapon_hud_hierarchy[definition_count] = weapon_hud_interface_definition_get(definition_indices[definition_count]);
				definition_count++;
			}
			while (definition_count < MAXIMUM_WEAPON_HUD_DEFINITION_DEPTH);

			if (definition_count == MAXIMUM_WEAPON_HUD_DEFINITION_DEPTH)
			{
				error(
					_error_silent,
					"too many levels in current weapon hud hierarchy");
			}

			for (definition_index = 0;
				definition_index < definition_count;
				definition_index++)
			{
				struct weapon_hud_interface_definition *definition = weapon_hud_hierarchy[definition_index];
				struct hud_absolute_placement_definition absolute_placement = { _hud_anchor_center };
				boolean in_multiplayer = local_player_count() > 1;
				short crosshair_index;

				for (crosshair_index = 0;
					crosshair_index < definition->crosshairs.count;
					crosshair_index++)
				{
					struct weapon_hud_crosshairs_element *element = TAG_BLOCK_GET_ELEMENT(
						&definition->crosshairs,
						crosshair_index,
						struct weapon_hud_crosshairs_element);
					short state_index = element->crosshair_type;

					if (weapon_hud_state_index_valid(state_index, NUMBER_OF_WEAPON_HUD_CROSSHAIR_STATES) &&
						TEST_FLAG(render_flags, state_index) &&
						TEST_FLAG(map_type_flags, element->use_on_map_type) &&
						(HUD_WEAPON_ZOOMED_ONLY || !HUD_WEAPON_ZOOMED_HIDDEN(state_index == _crosshair_state_zoom)))
					{
						struct crosshair_state *state = &crosshair->states[state_index];
						short item_index;

						for (item_index = 0;
							item_index < element->crosshairs.items.count;
							item_index++)
						{
							struct weapon_hud_crosshair_item *item = TAG_BLOCK_GET_ELEMENT(
								&element->crosshairs.items,
								item_index,
								struct weapon_hud_crosshair_item);

							if (!TEST_FLAG(item->flags, _hud_crosshair_runtime_invalid_bit) &&
								(HUD_WEAPON_ZOOMED_ONLY || !HUD_WEAPON_ZOOMED_HIDDEN(
									TEST_FLAG(item->flags, _hud_crosshair_not_on_default_zoom_bit) ||
									TEST_FLAG(item->flags, _hud_crosshair_show_sniper_data_bit))) &&
								(!TEST_FLAG(item->flags, _hud_crosshair_not_on_default_zoom_bit) ||
									crosshair->states[_crosshair_state_zoom].value.reference_data > 0) &&
								(!TEST_FLAG(item->flags, _hud_crosshair_only_on_default_zoom_bit) ||
									crosshair->states[_crosshair_state_zoom].value.reference_data == 0))
							{
								real scale = local_player_count() > 1 &&
									!TEST_FLAG(item->placement.multiplayer_scaling_flags, _hud_dont_scale_size_bit) ?
									0.5f :
									1.0f;
								struct bitmap_group_sequence *sequence = NULL;
								short frame_index;
								pixel32 color;

								/* port: a sprite item's sequence is the map's. Only one the
								bitmap has is used, and the item isn't drawn otherwise (its
								state still runs, below) */
								if (!TEST_FLAG(item->flags, _hud_crosshair_not_a_sprite_bit))
								{
									struct bitmap_group *sequence_group = bitmap_group_get(verify_tag_reference(&element->crosshairs.bitmap));

									if (item->sequence_index >= 0 && item->sequence_index < sequence_group->sequences.count)
									{
										sequence = TAG_BLOCK_GET_ELEMENT(
											&sequence_group->sequences,
											item->sequence_index,
											struct bitmap_group_sequence);
									}
								}

								switch (state_index)
								{
								case _crosshair_state_aim:
									if (TEST_FLAG(item->flags, _hud_crosshair_flashes_bit))
									{
										frame_index = 0;
										if (state->value.reference_data > 0)
										{
											color = get_flash_color(&item->colors, 0);
											goto draw_crosshair;
										}
									}
									else
									{
										frame_index = (short)state->value.reference_data;
									}
									goto use_flat_color;

								case _crosshair_state_zoom:
									if (TEST_FLAG(item->flags, _hud_crosshair_one_zoom_level_bit))
									{
										if (!state->value.reference_data)
											continue;
										frame_index = 0;
									}
									else
									{
										frame_index = (short)state->value.reference_data -
											TEST_FLAG(item->flags, _hud_crosshair_not_on_default_zoom_bit);
									}
									if (TEST_FLAG(item->flags, _hud_crosshair_flashes_bit) &&
										crosshair->states[_crosshair_state_aim].value.reference_data > 0)
									{
										color = get_flash_color(&item->colors, 0);
										goto draw_crosshair;
									}
									goto use_flat_color;

								case _crosshair_state_fired_with_no_ammo:
								case _crosshair_state_threw_with_no_grenade:
								case _crosshair_state_fired_secondary_with_no_ammo:
								case _crosshair_state_flash_fired_battery_depleted:
									/* port: let go of once a tick, when the
									first item drawn has flashed its time
									(weapon_hud_crosshairs_tick): the frames
									let go of it, game state */
									if (state->value.reference_data == NONE)
										continue;
									/* fall through */

								case _crosshair_state_charge:
								case _crosshair_state_flash_ammo:
								case _crosshair_state_flash_heat:
								case _crosshair_state_flash_total_ammo:
								case _crosshair_state_flash_total_battery:
								case _crosshair_state_reload:
								case _crosshair_state_flash_ammo_none_for_reload:
								case _crosshair_state_flash_secondary_ammo:
								case _crosshair_state_flash_secondary_total_ammo:
								case _crosshair_state_secondary_reload:
								case _crosshair_state_flash_secondary_ammo_none_for_reload:
								case _crosshair_state_primary_trigger_ready:
								case _crosshair_state_secondary_trigger_ready:
									/* port: a sequence with no sprites (or none) stays on frame 0
									rather than dividing by zero */
									if (item->frame_rate > 0 && sequence && sequence->sprites.count > 0)
									{
										frame_index = (short)(((game_time_get() - state->value.reference_data) /
											item->frame_rate / TICKS_PER_SECOND) % sequence->sprites.count);
									}
									else
									{
										frame_index = 0;
									}
									if (TEST_FLAG(item->flags, _hud_crosshair_flashes_bit) &&
										state->value.reference_data != NONE)
									{
										color = get_flash_color(&item->colors, state->value.reference_data);
										goto draw_crosshair;
									}
								use_flat_color:
									color = item->colors.color;
									break;

								default:
									match_vassert(
										"c:\\halo\\SOURCE\\interface\\hud_weapon.c",
										0x4A2,
										FALSE,
										NULL);
									break;
								}

							draw_crosshair:
								/* port: a frame that is not one of the item's sprites draws
								nothing, rather than a sprite outside its sequence: a state not
								yet worked out has none, and the states are worked out each tick
								for the weapon then held, while a distributed client's weapons
								change when the host's word arrives, between ticks, so a frame
								can draw one weapon's crosshairs from another's states (the aim
								state's 1 on the no-weapon crosshair's single sprite) */
								if (frame_index < 0 ||
									(sequence && frame_index >= sequence->sprites.count))
								{
									continue;
								}
								/* port: nor does a sprite item whose sequence isn't there */
								if (!sequence && !TEST_FLAG(item->flags, _hud_crosshair_not_a_sprite_bit))
								{
									if (!crosshair_bad_bitmap_reported)
									{
										crosshair_bad_bitmap_reported = TRUE;
										error(_error_silent, "crosshair %d item %d has no sequence #%d (not drawn)",
											crosshair_index, item_index, item->sequence_index);
									}
									continue;
								}
								match_vassert(
									"c:\\halo\\SOURCE\\interface\\hud_weapon.c",
									0x4A5,
									frame_index != NONE,
									csprintf(
										temporary,
										"frame index NONE when drawing crosshair %d, element %d, for weapon interface '%s'",
										crosshair_index,
										item_index,
										strip_path_name(tag_get_name(definition_indices[definition_index]))));
								{
									struct bitmap_group *bitmap_group = bitmap_group_get(verify_tag_reference(&element->crosshairs.bitmap));
									short bitmap_index = sequence ?
										TAG_BLOCK_GET_ELEMENT(&sequence->sprites, frame_index, struct bitmap_group_sprite)->bitmap_index :
										item->sequence_index;
									/* port: the bitmap (the sprite's, or the item's own) must be
									one the group has, or the item isn't drawn */
									struct bitmap_data *bitmap = bitmap_index >= 0 && bitmap_index < bitmap_group->bitmaps.count ?
										TAG_BLOCK_GET_ELEMENT(
											&bitmap_group->bitmaps,
											bitmap_index,
											struct bitmap_data) :
										NULL;

									if (!bitmap && !crosshair_bad_bitmap_reported)
									{
										crosshair_bad_bitmap_reported = TRUE;
										error(_error_silent, "crosshair %d item %d has no bitmap #%d (not drawn)",
											crosshair_index, item_index, bitmap_index);
									}
									if (bitmap && _texture_cache_bitmap_get_hardware_format(bitmap, FALSE, TRUE))
									{
										if (TEST_FLAG(item->flags, _hud_crosshair_hide_outside_area_bit))
										{
											real texel_scale_u = 1.0f;
											real texel_scale_v = 1.0f;
											boolean interface_bitmap = bitmap_group->type == _bitmap_group_type_interface_bitmaps;
											real_rectangle2d clip;
											real inverse_scale;
											real expand_u;
											real expand_v;

											if (sequence)
											{
												clip = TAG_BLOCK_GET_ELEMENT(&sequence->sprites, frame_index, struct bitmap_group_sprite)->bounds;
											}
											else
											{
												clip.x0 = 0.0f;
												clip.x1 = (real)(interface_bitmap ? bitmap->width : 1);
												clip.y0 = 0.0f;
												clip.y1 = (real)(interface_bitmap ? bitmap->height : 1);
												texel_scale_u = interface_bitmap ? 1.0 : (1.0f / bitmap->width) * 1.25;
												texel_scale_v = interface_bitmap ? 1.0 : (1.0f / bitmap->height) * 1.25;
											}

											inverse_scale = 1.0f / scale;
											expand_u = (bitmap->width - (render.camera.viewport_bounds.x1 - render.camera.viewport_bounds.x0) * inverse_scale) *
												texel_scale_u * -0.5f;
											expand_v = (bitmap->height - (render.camera.viewport_bounds.y1 - render.camera.viewport_bounds.y0) * inverse_scale) *
												texel_scale_v * -0.5f;
											clip.x0 -= expand_u;
											clip.x1 += expand_u;
											clip.y0 -= expand_v;
											clip.y1 += expand_v;
											hud_draw_bitmap(
												bitmap,
												&absolute_placement,
												&item->placement,
												&clip,
												scale,
												0.0f,
												color,
												in_multiplayer,
												interface_bitmap,
												/* port: not scaled with display.fov (view_fov.c) */
												FALSE);
										}
										else
										{
											/* port: CE warnings retain HUD coordinates, independent
											of the aiming reticle's FOV and passenger projection. */
											struct hud_placement_definition placement = item->placement;
											custom_edition_hud_warning_placement(state_index,
												(short)(render.camera.window_bounds.x1 - render.camera.window_bounds.x0),
												(short)(render.camera.window_bounds.y1 - render.camera.window_bounds.y0),
												&placement);
											hud_draw_bitmap(
												/* port: drawn from the high-res HUD's texture of its
												sprite where there is one; the stock pistol's and
												sniper rifle's middle item from the headshot
												indicator's (headshot_indicator.c) */
												sequence ?
													headshot_indicator_item_bitmap(player->local_player_index, weapon_index,
														definition_indices[definition_index], crosshair_index, item_index,
														hud_hires_sprite_bitmap(bitmap, item->sequence_index)) :
													bitmap,
												&absolute_placement,
												&placement,
												sequence ?
													&TAG_BLOCK_GET_ELEMENT(&sequence->sprites, frame_index, struct bitmap_group_sprite)->bounds :
													NULL,
												scale,
												0.0f,
												color,
												in_multiplayer,
												bitmap_group->type == _bitmap_group_type_interface_bitmaps,
												/* port: a reticle, scaled with display.fov
												(view_fov.c), but a piece of a scope's own
												picture (drawn zoomed only) keeps to the view
												as the picture does; the zoom's own picture
												keeps its place. Zoomed, the reticle is one of
												the scope's pieces too: the tag draws it with
												them (the pistol's circle under its range and
												target diamond), so it takes their scale, not
												the unzoomed view's (#738), with the Xbox's
												zoom; display.scale_scoped_fov's keeps
												the unzoomed size (#594). Let go, the view eases
												back out after the zoom level has gone, and the
												reticle with it, as it eased in (#747).
												Warnings (RELOAD and the like) are not
												the reticle: they keep the view's scale
												on every map */
												state_index == _crosshair_state_zoom ||
													hud_crosshair_state_warning(state_index) ? FALSE :
												TEST_FLAG(item->flags, _hud_crosshair_not_on_default_zoom_bit) ||
													TEST_FLAG(item->flags, _hud_crosshair_show_sniper_data_bit) ||
													(crosshair->states[_crosshair_state_zoom].value.reference_data > 0 ||
														render_fov_zoom_easing(render.local_player_index)) &&
													render_fov_zoomed_reticle_with_scope(render.local_player_index) ?
													HUD_CROSSHAIR_SCOPE_PIECE : TRUE);
										}
									}
								}
							}
						}
					}
				}
			}
		}
	}

	/* port: other HUD elements keep their ordinary anchors */
	passenger_camera_reticle_end();
	match_assert_stack_frame("c:\\halo\\SOURCE\\interface\\hud_weapon.c", 0x4E2);
	return;
}

/* port: a hud element's state (or crosshair) type is the map's, and indexes
the state tables (8 states, 19 crosshair states; retail elements use up to 7
and 18): an element of any other is not drawn, and that is said once */
static boolean weapon_hud_state_index_valid(
	short state_index,
	short state_count)
{
	static boolean bad_state_reported = FALSE;

	if (VALID_INDEX(state_index, state_count))
		return TRUE;

	if (!bad_state_reported)
	{
		bad_state_reported = TRUE;
		error(
			_error_silent,
			"weapon hud element of state %d (of %d) not drawn",
			state_index,
			state_count);
	}

	return FALSE;
}

static void render_weapon_hud(
	long hud_index,
	short local_player_index,
	struct weapon_definition const *weapon_definition,
	struct weapon_interface_state const *weapon_state,
	short const *new_state_flags,
	short const *new_overlay_flags,
	short const *new_numbers)
{
	long return_eip = get_return_eip();
	long stack_buffer[STACK_BUFFER_LENGTH];
	struct weapon_hud_interface_definition *definition;
	struct weapon_hud_state *hud_state;
	short state_flags[NUMBER_OF_WEAPON_HUD_FLASH_REFERENCES] = { 0 };
	short overlay_flags[NUMBER_OF_WEAPON_HUD_FLASH_REFERENCES] = { 0 };
	short number_values[NUMBER_OF_WEAPON_HUD_FLASH_REFERENCES] = { 0 };
	real numbers_real[NUMBER_OF_WEAPON_HUD_FLASH_REFERENCES] = { 0.0f };
	short state_index;
	short map_type_flags;
	short element_index;

	csmemset(
		stack_buffer,
		0x62,
		sizeof(stack_buffer));
	definition = weapon_hud_interface_definition_get(hud_index);
	hud_state = get_hud_state(local_player_index);

	if (TEST_FLAG(
		definition->flash_cutoffs.flags,
		_hud_use_parent_flash_parameters_bit) &&
		new_state_flags &&
		new_overlay_flags &&
		new_numbers)
	{
		csmemcpy(
			state_flags,
			new_state_flags,
			sizeof(state_flags));
		csmemcpy(
			overlay_flags,
			new_overlay_flags,
			sizeof(overlay_flags));
		csmemcpy(
			number_values,
			new_numbers,
			sizeof(number_values));
	}
	else
	{
		struct weapon_flash_state_definition const *cutoffs =
			&definition->flash_cutoffs;
		short flags;
		long age_percentage;

		/* port: (the state flags, weapon_hud_state_flags; their flash times
		the ticks', hud_weapon_interface_tick: the frames set them, game
		state) */
		weapon_hud_state_flags(cutoffs, weapon_state, state_flags);

		flags = overlay_flags[0];
		SET_FLAG(
			flags,
			_weapon_overlay_on_flashing_bit,
			weapon_state->magazines[0].rounds_remaining <= cutoffs->total_ammo &&
				!weapon_state->magazines[0].reloading);
		SET_FLAG(
			flags,
			_weapon_overlay_on_reload_bit,
			weapon_state->magazines[0].reloading);
		SET_FLAG(
			flags,
			_weapon_overlay_on_empty_bit,
			weapon_state->magazines[0].rounds_remaining == 0);
		SET_FLAG(
			flags,
			_weapon_overlay_on_default_bit,
			flags == 0);
		SET_FLAG(flags, _weapon_overlay_on_always_bit, TRUE);
		overlay_flags[0] = flags;

		flags = overlay_flags[1];
		SET_FLAG(
			flags,
			_weapon_overlay_on_flashing_bit,
			weapon_state->magazines[0].rounds_loaded <= cutoffs->loaded_ammo);
		SET_FLAG(
			flags,
			_weapon_overlay_on_reload_bit,
			weapon_state->magazines[0].reloading);
		SET_FLAG(
			flags,
			_weapon_overlay_on_empty_bit,
			weapon_state->magazines[0].rounds_loaded == 0);
		SET_FLAG(
			flags,
			_weapon_overlay_on_default_bit,
			flags == 0);
		SET_FLAG(flags, _weapon_overlay_on_always_bit, TRUE);
		overlay_flags[1] = flags;

		flags = overlay_flags[2];
		SET_FLAG(
			flags,
			_weapon_overlay_on_flashing_bit,
			weapon_state->heat * 100.0f >= cutoffs->heat);
		SET_FLAG(
			flags,
			_weapon_overlay_on_reload_bit,
			weapon_state->overheated);
		age_percentage = PIN(
			fast_ftol_C(weapon_state->age * 100.0f),
			0,
			100);
		SET_FLAG(
			flags,
			_weapon_overlay_on_empty_bit,
			100 - age_percentage == 0);
		SET_FLAG(
			flags,
			_weapon_overlay_on_default_bit,
			flags == 0);
		SET_FLAG(flags, _weapon_overlay_on_always_bit, TRUE);
		overlay_flags[2] = flags;

		flags = overlay_flags[3];
		SET_FLAG(
			flags,
			_weapon_overlay_on_flashing_bit,
			(1.0f - weapon_state->age) * 100.0f <= cutoffs->age);
		SET_FLAG(
			flags,
			_weapon_overlay_on_reload_bit,
			weapon_state->overheated);
		age_percentage = PIN(
			fast_ftol_C(weapon_state->age * 100.0f),
			0,
			100);
		SET_FLAG(
			flags,
			_weapon_overlay_on_empty_bit,
			100 - age_percentage == 0);
		SET_FLAG(
			flags,
			_weapon_overlay_on_default_bit,
			flags == 0);
		SET_FLAG(flags, _weapon_overlay_on_always_bit, TRUE);
		overlay_flags[3] = flags;

		/* port: the secondary magazine's overlays are 4 and 5, as its states
		and numbers are: these wrote over the primary's 0 and 1 */
		flags = overlay_flags[4];
		SET_FLAG(
			flags,
			_weapon_overlay_on_flashing_bit,
			weapon_state->magazines[1].rounds_remaining <= cutoffs->total_ammo &&
				!weapon_state->magazines[1].reloading);
		SET_FLAG(
			flags,
			_weapon_overlay_on_reload_bit,
			weapon_state->magazines[1].reloading);
		SET_FLAG(
			flags,
			_weapon_overlay_on_empty_bit,
			weapon_state->magazines[1].rounds_remaining == 0);
		SET_FLAG(
			flags,
			_weapon_overlay_on_default_bit,
			flags == 0);
		SET_FLAG(flags, _weapon_overlay_on_always_bit, TRUE);
		overlay_flags[4] = flags;

		flags = overlay_flags[5];
		SET_FLAG(
			flags,
			_weapon_overlay_on_flashing_bit,
			weapon_state->magazines[1].rounds_loaded <= cutoffs->loaded_ammo);
		SET_FLAG(
			flags,
			_weapon_overlay_on_reload_bit,
			weapon_state->magazines[1].reloading);
		SET_FLAG(
			flags,
			_weapon_overlay_on_empty_bit,
			weapon_state->magazines[1].rounds_loaded == 0);
		SET_FLAG(
			flags,
			_weapon_overlay_on_default_bit,
			flags == 0);
		SET_FLAG(flags, _weapon_overlay_on_always_bit, TRUE);
		overlay_flags[5] = flags;
		/* port: a weapon without a second magazine draws none of its overlays,
		as the Xbox never set these (its states above none either) */
		if (weapon_state->magazine_count < 2)
			overlay_flags[4] = overlay_flags[5] = 0;

		number_values[0] = weapon_state->magazines[0].rounds_remaining;
		number_values[1] = weapon_state->magazines[0].rounds_loaded;
#ifdef HALO_VR
		/* (back from the VR mode's death cam: the ammo counts up as the HUD
		boots, port/linux/game/vr_death.c) */
		number_values[0] = (short)(number_values[0] * vr_death_hud_boot(2) + 0.5f);
		number_values[1] = (short)(number_values[1] * vr_death_hud_boot(2) + 0.5f);
#endif
		number_values[2] = (short)(weapon_state->heat * 255.0f);
		number_values[3] = (short)((1.0f - weapon_state->age) * 100.0f);
		number_values[4] = weapon_state->magazines[1].rounds_remaining;
		number_values[5] = weapon_state->magazines[1].rounds_loaded;

		{
			long target_object_index =
				player_control_get_target_object_index(local_player_index);

			if (player_control_get_autoaim_level(local_player_index) == 1.0f &&
				target_object_index != NONE)
			{
				long player_index = local_player_get_player_index(local_player_index);
				long unit_index = player_index == NONE ?
					NONE :
					player_get(local_player_get_player_index(local_player_index))->unit_index;
				real_point3d position;
				real_point3d target_position;
				real delta_x;
				real delta_y;
				real delta_z;

				/* port: both where they are drawn
				(port/linux/game/render_interpolation.c), the numbers
				moving with the view, not a tick's step at a time */
				render_interpolation_unit_camera_position(unit_index, &position);
				render_interpolation_object_origin(target_object_index, &target_position);
				delta_x = position.x - target_position.x;
				delta_y = position.y - target_position.y;
				delta_z = position.z - target_position.z;
				numbers_real[6] = square_root(
					delta_x * delta_x +
					delta_y * delta_y +
					delta_z * delta_z) * 3.0480001f;
				numbers_real[7] =
					(target_position.z - position.z) * 3.0480001f;
			}
			else
			{
				union
				{
					unsigned long bits;
					real value;
				} no_target_value;

				no_target_value.bits = 0xFFC00000;
				numbers_real[6] = no_target_value.value;
				numbers_real[7] = no_target_value.value;
			}
		}
	}

	if (definition->parent_hud.index != NONE)
	{
		render_weapon_hud(
			definition->parent_hud.index,
			local_player_index,
			weapon_definition,
			weapon_state,
			state_flags,
			overlay_flags,
			number_values);
	}

	map_type_flags = global_scenario_get()->type != _scenario_type_main_menu;
	SET_FLAG(map_type_flags, 1, local_player_count() == 1);
	SET_FLAG(map_type_flags, 2, local_player_count() > 1);

	for (element_index = 0;
		element_index < definition->statics.count;
		element_index++)
	{
		struct weapon_hud_static_element *element = TAG_BLOCK_GET_ELEMENT(
			&definition->statics,
			element_index,
			struct weapon_hud_static_element);
		/* port: MCC child anchors; other formats retain their parent pointer. */
		struct hud_absolute_placement_definition mcc_placement;
		struct hud_absolute_placement_definition const *placement = mcc_hud_child_placement(
			&definition->absolute_placement, element, &mcc_placement);

		if (!TEST_FLAG(element->header.runtime_flags, _hud_element_runtime_invalid_bit) &&
			TEST_FLAG(map_type_flags, element->header.use_on_map_type) &&
			weapon_hud_state_index_valid(element->header.state_type, NUMBER_OF_WEAPON_HUD_FLASH_REFERENCES))
		{
			/* (the zoomed view's, at the middle: hud_zoomed_layout_begin) */
			rectangle2d window_bounds;
			boolean zoomed_layout = hud_multitexture_overlays_follow_zoom(&element->static_element.multitexture_overlays);

			if (HUD_WEAPON_ZOOMED_HIDDEN(zoomed_layout))
				continue;
			if (zoomed_layout)
				hud_zoomed_layout_begin(&window_bounds);
			state_index = element->header.state_type;
			hud_draw_static_element(
				local_player_index,
				placement, /* port: honor the resolved MCC child anchor */
				&element->static_element,
				state_flags[state_index],
				hud_state->last_weapon_flash_time[state_index]);
			if (zoomed_layout)
				hud_zoomed_layout_end(&window_bounds);
		}
	}

	for (element_index = 0;
		element_index < definition->meters.count;
		element_index++)
	{
		struct weapon_hud_meter_element *element = TAG_BLOCK_GET_ELEMENT(
			&definition->meters,
			element_index,
			struct weapon_hud_meter_element);
		/* port: MCC child anchors; other formats retain their parent pointer. */
		struct hud_absolute_placement_definition mcc_placement;
		struct hud_absolute_placement_definition const *placement = mcc_hud_child_placement(
			&definition->absolute_placement, element, &mcc_placement);

		if (!TEST_FLAG(element->header.runtime_flags, _hud_element_runtime_invalid_bit) &&
			TEST_FLAG(map_type_flags, element->header.use_on_map_type) &&
			weapon_hud_state_index_valid(element->header.state_type, NUMBER_OF_WEAPON_HUD_FLASH_REFERENCES))
		{
			byte value;
			rectangle2d window_bounds;
			boolean zoomed_layout = hud_multitexture_overlays_follow_zoom(&element->meter_element.multitexture_overlays);

			if (HUD_WEAPON_ZOOMED_HIDDEN(zoomed_layout))
				continue;
			if (zoomed_layout)
				hud_zoomed_layout_begin(&window_bounds);

			state_index = element->header.state_type;
			if (state_index == 2 && weapon_state)
			{
				real heat = render_interpolation_hud_meter(
					local_player_index,
					RENDER_INTERPOLATION_METER_WEAPON_HEAT,
					weapon_state->heat);

				value = (byte)PIN((short)(heat * 255.0f), 0, UNSIGNED_CHAR_MAX);
			}
			else if (state_index == 3 && weapon_state)
			{
				real age = render_interpolation_hud_meter(
					local_player_index,
					RENDER_INTERPOLATION_METER_WEAPON_AGE,
					weapon_state->age);

				value = (byte)PIN((short)((1.0f - age) * 100.0f), 0, UNSIGNED_CHAR_MAX);
			}
			else
			{
				value = (byte)number_values[state_index];
			}
			hud_draw_meter(
				local_player_index,
				placement, /* port: honor the resolved MCC child anchor */
				&element->meter_element,
				value,
				value,
				state_flags[state_index],
				(real)hud_state->last_weapon_flash_time[state_index],
				0.0f);
			if (zoomed_layout)
				hud_zoomed_layout_end(&window_bounds);
		}
	}

	for (element_index = 0;
		element_index < definition->numbers.count;
		element_index++)
	{
		struct weapon_hud_number_element *element = TAG_BLOCK_GET_ELEMENT(
			&definition->numbers,
			element_index,
			struct weapon_hud_number_element);
		/* port: MCC child anchors; other formats retain their parent pointer. */
		struct hud_absolute_placement_definition mcc_placement;
		struct hud_absolute_placement_definition const *placement = mcc_hud_child_placement(
			&definition->absolute_placement, element, &mcc_placement);

		if (!TEST_FLAG(element->header.runtime_flags, _hud_element_runtime_invalid_bit) &&
			TEST_FLAG(map_type_flags, element->header.use_on_map_type) &&
			weapon_hud_state_index_valid(element->header.state_type, NUMBER_OF_WEAPON_HUD_FLASH_REFERENCES))
		{
			short magazine_size = 1;
			short value;
			short decimal_value;
			rectangle2d window_bounds;
			boolean zoomed_layout = hud_number_shows_only_when_zoomed(&element->number_element);

			if (HUD_WEAPON_ZOOMED_HIDDEN(zoomed_layout))
				continue;
			if (TEST_FLAG(
				element->weapon_flags,
				_weapon_number_divide_by_clip_size_bit))
			{
				struct weapon_magazine_definition const *magazine =
					TAG_BLOCK_GET_ELEMENT(
						&weapon_definition->weapon.magazines,
						0,
						struct weapon_magazine_definition);

				magazine_size = magazine->rounds_loaded_maximum;
				/* port: the map's; a magazine of none divides by one (an
				integer divide by zero halts) */
				if (magazine_size == 0)
					magazine_size = 1;
			}

			state_index = element->header.state_type;
			if (element->number_element.fractional_digits)
			{
				union
				{
					unsigned long bits;
					real value;
				} fraction;
				real scale;

				fraction.value = numbers_real[state_index];
				if (fraction.bits == 0xFFC00000)
					continue;
				scale = power(10.0f, 4.0f);
				decimal_value = (short)fmod(
					fabs(numbers_real[state_index] * scale),
					scale);
				value = (short)fast_ftol_C(
					numbers_real[state_index] / magazine_size);
			}
			else
			{
				value = number_values[state_index] / magazine_size;
				decimal_value = NONE;
			}

			if (zoomed_layout)
				hud_zoomed_layout_begin(&window_bounds);
			hud_draw_numbers(
				local_player_index,
				placement, /* port: honor the resolved MCC child anchor */
				&element->number_element,
				value,
				decimal_value,
				state_flags[state_index],
				hud_state->last_weapon_flash_time[state_index],
				0.0f);
			if (zoomed_layout)
				hud_zoomed_layout_end(&window_bounds);
		}
	}

	for (element_index = 0;
		element_index < definition->overlays.count;
		element_index++)
	{
		struct weapon_hud_overlays_element *element = TAG_BLOCK_GET_ELEMENT(
			&definition->overlays,
			element_index,
			struct weapon_hud_overlays_element);
		/* port: MCC child anchors; other formats retain their parent pointer. */
		struct hud_absolute_placement_definition mcc_placement;
		struct hud_absolute_placement_definition const *placement = mcc_hud_child_placement(
			&definition->absolute_placement, element, &mcc_placement);

		if (!TEST_FLAG(element->runtime_flags, _hud_element_runtime_invalid_bit) &&
			TEST_FLAG(map_type_flags, element->use_on_map_type) &&
			weapon_hud_state_index_valid(element->state_type, NUMBER_OF_WEAPON_HUD_FLASH_REFERENCES) &&
			!HUD_WEAPON_ZOOMED_HIDDEN(FALSE)) /* port: (none are the zoomed view's) */
		{
			state_index = element->state_type;
			hud_draw_weapon_overlays(
				local_player_index,
				placement, /* port: honor the resolved MCC child anchor */
				&element->overlays,
				overlay_flags[state_index],
				hud_state->last_weapon_flash_time[state_index],
				state_flags[state_index],
				local_player_count() > 1);
		}
	}

	match_assert_stack_frame("c:\\halo\\SOURCE\\interface\\hud_weapon.c", 0x308);
	return;
}

void hud_fix_weapon_data(
	short old_local_player_index,
	short new_local_player_index)
{
	match_assert(
		"c:\\halo\\SOURCE\\interface\\hud_weapon.c",
		0x89,
		old_local_player_index!=NONE);
	match_assert(
		"c:\\halo\\SOURCE\\interface\\hud_weapon.c",
		0x8A,
		new_local_player_index!=NONE);

	*get_hud_state(new_local_player_index) =
		*get_hud_state(old_local_player_index);
	*get_crosshair_state(new_local_player_index) =
		*get_crosshair_state(old_local_player_index);

	return;
}

/* port: a weapon HUD's state flags (flashing, disabled, in multiplayer) by
its flash cutoffs, the first six of state_flags (render_weapon_hud's, which
hud_weapon_interface_tick keeps the flash times by too) */
static void weapon_hud_state_flags(
	struct weapon_flash_state_definition const *cutoffs,
	struct weapon_interface_state const *weapon_state,
	short *state_flags)
{
	short flags = state_flags[0];
	long age_percentage;

	SET_FLAG(
		flags,
		_hud_draw_flashing_bit,
		weapon_state->magazines[0].rounds_remaining <= cutoffs->total_ammo);
	SET_FLAG(
		flags,
		_hud_draw_disabled_bit,
		weapon_state->magazines[0].rounds_remaining == 0);
	SET_FLAG(
		flags,
		_hud_draw_in_multiplayer_bit,
		local_player_count() > 1);
	state_flags[0] = flags;

	flags = state_flags[1];
	SET_FLAG(
		flags,
		_hud_draw_flashing_bit,
		weapon_state->magazines[0].rounds_loaded <= cutoffs->loaded_ammo &&
			!weapon_state->magazines[0].reloading);
	SET_FLAG(flags, _hud_draw_disabled_bit, FALSE);
	SET_FLAG(
		flags,
		_hud_draw_in_multiplayer_bit,
		local_player_count() > 1);
	state_flags[1] = flags;

	flags = state_flags[2];
	SET_FLAG(
		flags,
		_hud_draw_flashing_bit,
		weapon_state->heat * 100.0f >= cutoffs->heat);
	SET_FLAG(flags, _hud_draw_disabled_bit, FALSE);
	SET_FLAG(
		flags,
		_hud_draw_in_multiplayer_bit,
		local_player_count() > 1);
	state_flags[2] = flags;

	flags = state_flags[3];
	SET_FLAG(
		flags,
		_hud_draw_flashing_bit,
		(1.0f - weapon_state->age) * 100.0f <= cutoffs->age);
	age_percentage = PIN(
		fast_ftol_C(weapon_state->age * 100.0f),
		0,
		100);
	SET_FLAG(
		flags,
		_hud_draw_disabled_bit,
		100 - age_percentage == 0);
	SET_FLAG(
		flags,
		_hud_draw_in_multiplayer_bit,
		local_player_count() > 1);
	state_flags[3] = flags;

	/* port: a weapon of one magazine has no secondary ammunition, so
	nothing of it flashes or shows empty (the overlays below likewise) */
	if (weapon_state->magazine_count > 1)
	{
		flags = state_flags[4];
		SET_FLAG(
			flags,
			_hud_draw_flashing_bit,
			weapon_state->magazines[1].rounds_remaining <= cutoffs->total_ammo);
		SET_FLAG(
			flags,
			_hud_draw_disabled_bit,
			weapon_state->magazines[1].rounds_remaining == 0);
		SET_FLAG(
			flags,
			_hud_draw_in_multiplayer_bit,
			local_player_count() > 1);
		state_flags[4] = flags;

		flags = state_flags[5];
		SET_FLAG(
			flags,
			_hud_draw_flashing_bit,
			weapon_state->magazines[1].rounds_loaded <= cutoffs->loaded_ammo &&
				!weapon_state->magazines[1].reloading);
		SET_FLAG(flags, _hud_draw_disabled_bit, FALSE);
		SET_FLAG(
			flags,
			_hud_draw_in_multiplayer_bit,
			local_player_count() > 1);
		state_flags[5] = flags;
	}
	else
	{
		state_flags[4] = local_player_count() > 1 ? FLAG(_hud_draw_in_multiplayer_bit) : 0;
		state_flags[5] = state_flags[4];
	}

	return;
}

/* port: the weapon HUD's game state, a frame's step of it, once a tick as
it begins (hud_tick_begin: the time and the state the frames after the last
tick saw), for a player the HUD is drawn for. The frames drawing it set it
(render_weapon_hud's flash times, render_grenade_hud's, crosshairs_draw's
flashes let go of, the last weapon), as often as they were drawn: between
two frames several ticks (a cutscene's skip, sixteen times its speed), so
the game played at another frame rate was another game (OpenH1 #1233). The
frames only read it now. */
static void weapon_hud_flash_times_tick(
	long hud_index,
	short local_player_index,
	struct weapon_interface_state const *weapon_state)
{
	struct weapon_hud_state *hud_state = get_hud_state(local_player_index);
	short depth;

	/* (the weapon's HUD, then each parent's that keeps its own flash cutoffs,
	as render_weapon_hud draws them: the last such sets them) */
	for (depth = 0;
		hud_index != NONE && depth < MAXIMUM_WEAPON_HUD_DEFINITION_DEPTH;
		depth++)
	{
		struct weapon_hud_interface_definition *definition =
			weapon_hud_interface_definition_get(hud_index);

		if (depth == 0 || !TEST_FLAG(
			definition->flash_cutoffs.flags,
			_hud_use_parent_flash_parameters_bit))
		{
			short state_flags[NUMBER_OF_WEAPON_HUD_FLASH_REFERENCES] = { 0 };
			short state_index;

			weapon_hud_state_flags(&definition->flash_cutoffs, weapon_state, state_flags);
			for (state_index = 0;
				state_index < NUMBER_OF_WEAPON_HUD_FLASH_REFERENCES;
				state_index++)
			{
				if (TEST_FLAG(state_flags[state_index], _hud_draw_flashing_bit))
				{
					if (hud_state->last_weapon_flash_time[state_index] == NONE)
						hud_state->last_weapon_flash_time[state_index] = game_time_get();
				}
				else
				{
					hud_state->last_weapon_flash_time[state_index] = NONE;
				}
			}
		}
		hud_index = definition->parent_hud.index;
	}

	return;
}

/* ... and the crosshairs' flashes that hold on after what set them (fired
or thrown with nothing to, fired with the battery spent), let go of when
the first of their items drawn has flashed its time, as crosshairs_draw let
go of them */
static void weapon_hud_crosshairs_tick(
	struct player_datum *player,
	long hud_index,
	struct weapon_interface_state const *weapon_state)
{
	struct crosshair_hud_state *crosshair = get_crosshair_state(player->local_player_index);
	long unit_index = player->unit_index;
	struct unit_datum *unit = unit_get(unit_index);
	short map_type_flags = global_scenario_get()->type != _scenario_type_main_menu;
	short depth;

	if (!TEST_FLAG(weapon_hud_globals->script_flags, _hud_crosshair_show_bit))
		return;
	SET_FLAG(map_type_flags, 1, local_player_count() == 1);
	SET_FLAG(map_type_flags, 2, local_player_count() > 1);

	for (depth = 0;
		hud_index != NONE && depth < MAXIMUM_WEAPON_HUD_DEFINITION_DEPTH;
		depth++)
	{
		struct weapon_hud_interface_definition *definition =
			weapon_hud_interface_definition_get(hud_index);
		short crosshair_index;

		for (crosshair_index = 0;
			crosshair_index < definition->crosshairs.count;
			crosshair_index++)
		{
			struct weapon_hud_crosshairs_element *element = TAG_BLOCK_GET_ELEMENT(
				&definition->crosshairs,
				crosshair_index,
				struct weapon_hud_crosshairs_element);
			short state_index = element->crosshair_type;
			struct crosshair_state *state;
			boolean firing_active;
			short item_index;

			if (!VALID_INDEX(state_index, NUMBER_OF_WEAPON_HUD_CROSSHAIR_STATES) ||
				!TEST_FLAG(crosshair->render_flags, state_index) ||
				!TEST_FLAG(map_type_flags, element->use_on_map_type))
			{
				continue;
			}
			state = &crosshair->states[state_index];
			if (state->value.reference_data == NONE)
				continue;

			switch (state_index)
			{
			case _crosshair_state_flash_fired_battery_depleted:
				firing_active = weapon_state->age == 0.0f &&
					TEST_FLAG(unit->unit.control_flags, _unit_control_weapon_primary_trigger_bit);
				break;

			case _crosshair_state_fired_with_no_ammo:
				firing_active = !weapon_state->magazines[0].rounds_loaded &&
					!weapon_state->magazines[0].rounds_remaining &&
					TEST_FLAG(unit->unit.control_flags, _unit_control_weapon_primary_trigger_bit);
				break;

			case _crosshair_state_threw_with_no_grenade:
			{
				boolean no_grenades = TRUE;
				short grenade_type;

				for (grenade_type = 0; grenade_type < NUMBER_OF_UNIT_GRENADE_TYPES; grenade_type++)
					no_grenades = no_grenades && !unit->unit.grenade_counts[grenade_type];
				if (mcc_grenades_active() && mcc_grenades_total(unit_index))
					no_grenades = FALSE;
				firing_active = no_grenades &&
					!unit->unit.grenade_throw_state &&
					TEST_FLAG(unit->unit.control_flags, _unit_control_throw_grenade_bit);
				break;
			}

			case _crosshair_state_fired_secondary_with_no_ammo:
				firing_active = FALSE;
				break;

			default:
				continue;
			}
			if (firing_active)
				continue;

			for (item_index = 0;
				item_index < element->crosshairs.items.count;
				item_index++)
			{
				struct weapon_hud_crosshair_item *item = TAG_BLOCK_GET_ELEMENT(
					&element->crosshairs.items,
					item_index,
					struct weapon_hud_crosshair_item);

				if (!TEST_FLAG(item->flags, _hud_crosshair_runtime_invalid_bit) &&
					(!TEST_FLAG(item->flags, _hud_crosshair_not_on_default_zoom_bit) ||
						crosshair->states[_crosshair_state_zoom].value.reference_data > 0) &&
					(!TEST_FLAG(item->flags, _hud_crosshair_only_on_default_zoom_bit) ||
						crosshair->states[_crosshair_state_zoom].value.reference_data == 0) &&
					game_time_get() - state->value.reference_data >= get_flash_duration(&item->colors))
				{
					state->value.reference_data = NONE;
					break;
				}
			}
		}
		hud_index = definition->parent_hud.index;
	}

	return;
}

/* port: the weapon HUD's frame step, once a tick (weapon_hud_flash_times_tick) */
void hud_weapon_interface_tick(
	struct player_datum *player)
{
	long weapon_index = unit_inventory_get_weapon(
		player->unit_index,
		unit_get(player->unit_index)->unit.current_weapon_index);
	boolean seat_disallows_hud = FALSE;
	short draw_flags = 0;

	if (weapon_index == NONE)
	{
		struct unit_datum *unit = unit_get(player->unit_index);

		if (unit->object.parent_object_index != NONE && unit->unit.parent_seat_index != NONE)
		{
			struct unit_datum *parent = unit_get(unit->object.parent_object_index);
			struct unit_seat *seat = TAG_BLOCK_GET_ELEMENT(
				&unit_definition_get(parent->definition_index)->unit.seats,
				unit->unit.parent_seat_index,
				struct unit_seat);

			if (TEST_FLAG(seat->flags, _unit_seat_gunner_bit))
			{
				weapon_index = unit_inventory_get_weapon(
					unit->object.parent_object_index,
					unit_get(unit->object.parent_object_index)->unit.current_weapon_index);
			}
			else
			{
				seat_disallows_hud = TRUE;
			}
		}
	}

	if (weapon_index != NONE)
	{
		struct weapon_definition *definition = weapon_definition_get(
			weapon_get(weapon_index)->definition_index);
		long hud_index = definition->weapon.interface_definition.hud_interface.index;
		struct weapon_interface_state weapon_state;

		weapon_build_weapon_interface_state(weapon_index, &weapon_state);
		if (hud_index != NONE)
		{
			weapon_hud_crosshairs_tick(player, hud_index, &weapon_state);
			weapon_hud_flash_times_tick(hud_index, player->local_player_index, &weapon_state);
		}
	}
	else if (!seat_disallows_hud && !unit_get_weapon_count(player->unit_index))
	{
		struct weapon_interface_state weapon_state = { 0 };

		if (hud_globals->defaults.default_weapon_hud.index != NONE)
			weapon_hud_crosshairs_tick(player, hud_globals->defaults.default_weapon_hud.index, &weapon_state);
	}

	/* (none when the grenades' HUD is not shown, or MCC's is: as it was) */
	if (!mcc_grenades_active() && grenade_hud_shown(player->unit_index, &draw_flags))
	{
		struct weapon_hud_state *hud_state = get_hud_state(player->local_player_index);

		if (TEST_FLAG(draw_flags, _hud_draw_flashing_bit))
		{
			if (hud_state->last_grenade_flash_time == NONE)
				hud_state->last_grenade_flash_time = game_time_get();
		}
		else
		{
			hud_state->last_grenade_flash_time = NONE;
		}
	}

	return;
}

void hud_update_weapon(
	void)
{
	long return_eip = get_return_eip();
	long stack_buffer[STACK_BUFFER_LENGTH];
	short local_player_index;

	csmemset(
		stack_buffer,
		0x62,
		sizeof(stack_buffer));

	for (local_player_index = local_player_get_next(NONE);
		local_player_index != NONE;
		local_player_index = local_player_get_next(local_player_index))
	{
		long unit_index = local_player_get_player_index(local_player_index) == NONE ?
			NONE :
			player_get(local_player_get_player_index(local_player_index))->unit_index;

		if (unit_index != NONE)
		{
			long weapon_index = unit_inventory_get_weapon(
				unit_index,
				unit_get(unit_index)->unit.current_weapon_index);
			boolean clear_to_default = FALSE;

			if (weapon_index == NONE)
			{
				struct unit_datum *unit = unit_get(unit_index);

				if (unit->object.parent_object_index != NONE &&
					unit->unit.parent_seat_index != NONE)
				{
					struct unit_datum *parent = unit_get(
						unit->object.parent_object_index);
					struct unit_seat *seat = TAG_BLOCK_GET_ELEMENT(
						&unit_definition_get(parent->definition_index)->unit.seats,
						unit->unit.parent_seat_index,
						struct unit_seat);

					if (TEST_FLAG(seat->flags, _unit_seat_gunner_bit))
					{
						weapon_index = unit_inventory_get_weapon(
							unit->object.parent_object_index,
							unit_get(unit->object.parent_object_index)->unit.current_weapon_index);
					}
					else
					{
						clear_to_default = TRUE;
					}
				}
			}

			if (weapon_index != NONE)
			{
				struct weapon_datum *weapon = weapon_get(weapon_index);
				struct weapon_definition *definition = weapon_definition_get(
					weapon->definition_index);
				struct weapon_interface_state weapon_state;

				weapon_build_weapon_interface_state(
					weapon_index,
					&weapon_state);
				if (definition->weapon.interface_definition.hud_interface.index != NONE)
				{
					long hud_index =
						definition->weapon.interface_definition.hud_interface.index;

					hud_update_weapon_local_player(
						local_player_index,
						weapon_index,
						hud_index,
						&weapon_state);
				}
			}
			else if (!clear_to_default && !unit_get_weapon_count(unit_index))
			{
				struct weapon_interface_state weapon_state = { 0 };
				long hud_index = hud_globals->defaults.default_weapon_hud.index;

				hud_update_weapon_local_player(
					local_player_index,
					NONE,
					hud_index,
					&weapon_state);
			}

			get_hud_state(local_player_index)->last_weapon_index = weapon_index;
		}
	}

	match_assert_stack_frame("c:\\halo\\SOURCE\\interface\\hud_weapon.c", 0xD4);

	return;
}

void hud_render_weapon_interface(
	struct player_datum *player)
{
	long weapon_index = unit_inventory_get_weapon(
		player->unit_index,
		unit_get(player->unit_index)->unit.current_weapon_index);
	boolean seat_disallows_hud = FALSE;

	if (weapon_index == NONE)
	{
		struct unit_datum *unit = unit_get(player->unit_index);

		if (unit->object.parent_object_index != NONE && unit->unit.parent_seat_index != NONE)
		{
			struct unit_datum *parent = unit_get(unit->object.parent_object_index);
			struct unit_seat *seat = TAG_BLOCK_GET_ELEMENT(
				&unit_definition_get(parent->definition_index)->unit.seats,
				unit->unit.parent_seat_index,
				struct unit_seat);

			if (TEST_FLAG(seat->flags, _unit_seat_gunner_bit))
			{
				weapon_index = unit_inventory_get_weapon(
					unit->object.parent_object_index,
					unit_get(unit->object.parent_object_index)->unit.current_weapon_index);
			}
			else
			{
				seat_disallows_hud = TRUE;
			}
		}
	}

	match_assert(
		"c:\\halo\\SOURCE\\interface\\hud_weapon.c",
		0x1D8,
		player->local_player_index==render.local_player_index);

	if (weapon_index != NONE)
	{
		struct weapon_datum *weapon = weapon_get(weapon_index);
		struct weapon_definition *definition = weapon_definition_get(
			weapon->definition_index);
		struct weapon_interface_state weapon_state;
		long hud_index;

		weapon_build_weapon_interface_state(
			weapon_index,
			&weapon_state);
		hud_index = definition->weapon.interface_definition.hud_interface.index;
		render_marks_hud(hud_index, "weapon interface"); /* port: debug.render_marks */
		if (hud_index != NONE)
		{
			crosshairs_draw(
				player,
				weapon_index,
				hud_index,
				&weapon_state);
			/* port: keep MCC child and inherited HUD components in one safe frame. */
			mcc_hud_weapon_frame_begin(hud_index);
			render_weapon_hud(
				hud_index,
				player->local_player_index,
				definition,
				&weapon_state,
				NULL,
				NULL,
				NULL);
			mcc_hud_weapon_frame_end(); /* port: do not affect later HUD draws. */
			play_weapon_hud_sounds(
				player->local_player_index,
				hud_index,
				&weapon_state);
		}
	}
	else if (!seat_disallows_hud && !unit_get_weapon_count(player->unit_index))
	{
		struct weapon_interface_state weapon_state = { 0 };

		crosshairs_draw(
			player,
			NONE,
			hud_globals->defaults.default_weapon_hud.index,
			&weapon_state);
	}

	render_grenade_hud(
		player->local_player_index,
		player->unit_index);
	/* port: (the last weapon the ticks', hud_update_weapon: the frames set
	it too, game state) */

	return;
}

/* port: the crosshairs a unit's weapon shows, as crosshairs_draw draws
them for a player of this machine (the weapon in their hands, their gunner
seat's, or none at all on foot: the default reticle; none in a seat without
a weapon), for port/linux/game/spartan_link.c's feeds of teammates, whose
HUD this machine does not run. Of the states, the aim's (on_enemy: the
reticle's enemy frame, as an autoaim of 1 gives it) and the zoom's (the
unit's zoom level: a scope's pieces, its dark about the view) alone; the
warnings (reload, no ammo) are their own HUD's. Each piece is handed to piece
with its bitmap, its texture's rectangle (clip, as hud_draw_bitmap takes it),
its rectangle about the reticle's middle in the HUD's units (its placement's
scale and offset), its colour, and whether the view about it is to be
filled with the piece's dark (hide outside area: a scope's). FALSE where
there is none to draw. Nothing of the game is touched */
boolean hud_weapon_unit_crosshairs(
	long unit_index,
	boolean on_enemy,
	hud_weapon_crosshair_piece_proc piece,
	void *context)
{
	struct unit_datum *unit = unit_try_and_get(unit_index);
	long weapon_index;
	long hud_index;
	short zoom_level;
	long zoom_value;
	long aim_value;
	short map_type_flags;
	struct weapon_hud_interface_definition *hierarchy[MAXIMUM_WEAPON_HUD_DEFINITION_DEPTH];
	short definition_count = 0;
	short definition_index;
	boolean drawn = FALSE;

	if (!unit || !weapon_hud_globals || !hud_globals ||
		!TEST_FLAG(weapon_hud_globals->script_flags, _hud_crosshair_show_bit))
	{
		return FALSE;
	}
	weapon_index = unit_inventory_get_weapon(unit_index, unit->unit.current_weapon_index);
	if (weapon_index == NONE && unit->object.parent_object_index != NONE && unit->unit.parent_seat_index != NONE)
	{
		struct unit_datum *parent = unit_try_and_get(unit->object.parent_object_index);
		struct unit_definition *parent_definition = parent ? unit_definition_get(parent->definition_index) : NULL;
		struct unit_seat *seat;

		if (!parent_definition || unit->unit.parent_seat_index < 0 ||
			unit->unit.parent_seat_index >= parent_definition->unit.seats.count)
		{
			return FALSE;
		}
		seat = TAG_BLOCK_GET_ELEMENT(&parent_definition->unit.seats, unit->unit.parent_seat_index, struct unit_seat);
		if (!TEST_FLAG(seat->flags, _unit_seat_gunner_bit))
			return FALSE;
		weapon_index = unit_inventory_get_weapon(unit->object.parent_object_index, parent->unit.current_weapon_index);
		if (weapon_index == NONE)
			return FALSE;
	}
	if (weapon_index != NONE)
		hud_index = weapon_definition_get(weapon_get(weapon_index)->definition_index)->weapon.interface_definition.hud_interface.index;
	else if (!unit_get_weapon_count(unit_index))
		hud_index = hud_globals->defaults.default_weapon_hud.index;
	else
		return FALSE;
	if (hud_index == NONE)
		return FALSE;
	/* (as hud_update_weapon_local_player has them: the aim's 1 on an enemy
	with a weapon; the zoom's 0 unzoomed, else its level and 1) */
	aim_value = weapon_index != NONE && on_enemy;
	zoom_level = unit_get_zoom_level(unit_index);
	zoom_value = zoom_level != NONE ? zoom_level + 1 : 0;
	/* (as on a screen of one player alone, the teammate's own) */
	map_type_flags = global_scenario_get()->type != _scenario_type_main_menu;
	SET_FLAG(map_type_flags, 1, TRUE);
	while (hud_index != NONE && definition_count < MAXIMUM_WEAPON_HUD_DEFINITION_DEPTH)
	{
		hierarchy[definition_count++] = weapon_hud_interface_definition_get(hud_index);
		hud_index = hierarchy[definition_count - 1]->parent_hud.index;
	}
	for (definition_index = 0; definition_index < definition_count; definition_index++)
	{
		struct weapon_hud_interface_definition *definition = hierarchy[definition_index];
		short crosshair_index;

		for (crosshair_index = 0; crosshair_index < definition->crosshairs.count; crosshair_index++)
		{
			struct weapon_hud_crosshairs_element *element = TAG_BLOCK_GET_ELEMENT(&definition->crosshairs,
				crosshair_index, struct weapon_hud_crosshairs_element);
			short state_index = element->crosshair_type;
			struct bitmap_group *bitmap_group;
			short item_index;

			if ((state_index != _crosshair_state_aim && state_index != _crosshair_state_zoom) ||
				element->use_on_map_type < 0 || element->use_on_map_type > 15 ||
				!TEST_FLAG(map_type_flags, element->use_on_map_type) || element->crosshairs.bitmap.index == NONE)
			{
				continue;
			}
			bitmap_group = bitmap_group_get(element->crosshairs.bitmap.index);
			for (item_index = 0; item_index < element->crosshairs.items.count; item_index++)
			{
				struct weapon_hud_crosshair_item *item = TAG_BLOCK_GET_ELEMENT(&element->crosshairs.items,
					item_index, struct weapon_hud_crosshair_item);
				struct bitmap_group_sequence *sequence = NULL;
				struct bitmap_data *bitmap;
				boolean interface_bitmap = bitmap_group->type == _bitmap_group_type_interface_bitmaps;
				real_rectangle2d clip;
				real_rectangle2d bounds;
				real width, height;
				short frame_index;
				short bitmap_index;
				pixel32 color = item->colors.color;

				if (TEST_FLAG(item->flags, _hud_crosshair_runtime_invalid_bit) ||
					(TEST_FLAG(item->flags, _hud_crosshair_not_on_default_zoom_bit) && zoom_value <= 0) ||
					(TEST_FLAG(item->flags, _hud_crosshair_only_on_default_zoom_bit) && zoom_value != 0))
				{
					continue;
				}
				if (!TEST_FLAG(item->flags, _hud_crosshair_not_a_sprite_bit))
				{
					if (item->sequence_index < 0 || item->sequence_index >= bitmap_group->sequences.count)
						continue;
					sequence = TAG_BLOCK_GET_ELEMENT(&bitmap_group->sequences, item->sequence_index,
						struct bitmap_group_sequence);
				}
				if (state_index == _crosshair_state_aim)
				{
					frame_index = TEST_FLAG(item->flags, _hud_crosshair_flashes_bit) ? 0 : (short)aim_value;
					if (TEST_FLAG(item->flags, _hud_crosshair_flashes_bit) && aim_value > 0)
						color = get_flash_color(&item->colors, 0);
				}
				else
				{
					if (TEST_FLAG(item->flags, _hud_crosshair_one_zoom_level_bit))
					{
						if (!zoom_value)
							continue;
						frame_index = 0;
					}
					else
					{
						frame_index = (short)(zoom_value - TEST_FLAG(item->flags, _hud_crosshair_not_on_default_zoom_bit));
					}
					if (TEST_FLAG(item->flags, _hud_crosshair_flashes_bit) && aim_value > 0)
						color = get_flash_color(&item->colors, 0);
				}
				if (frame_index < 0 || (sequence && frame_index >= sequence->sprites.count))
					continue;
				bitmap_index = sequence ?
					TAG_BLOCK_GET_ELEMENT(&sequence->sprites, frame_index, struct bitmap_group_sprite)->bitmap_index :
					item->sequence_index;
				if (bitmap_index < 0 || bitmap_index >= bitmap_group->bitmaps.count)
					continue;
				bitmap = TAG_BLOCK_GET_ELEMENT(&bitmap_group->bitmaps, bitmap_index, struct bitmap_data);
				if (!_texture_cache_bitmap_get_hardware_format(bitmap, FALSE, TRUE))
					continue;
				if (sequence)
				{
					clip = TAG_BLOCK_GET_ELEMENT(&sequence->sprites, frame_index, struct bitmap_group_sprite)->bounds;
				}
				else
				{
					clip.x0 = 0.0f;
					clip.y0 = 0.0f;
					clip.x1 = interface_bitmap ? (real)bitmap->width : 1.0f;
					clip.y1 = interface_bitmap ? (real)bitmap->height : 1.0f;
				}
				/* (hud_calculate_bitmap_bounds' about the middle, by the
				placement's scale, at its offset) */
				width = (clip.x1 - clip.x0) * (interface_bitmap ? 1.0f : (real)bitmap->width) * item->placement.scale.i;
				height = (clip.y1 - clip.y0) * (interface_bitmap ? 1.0f : (real)bitmap->height) * item->placement.scale.j;
				bounds.x0 = item->placement.offset.x - width * 0.5f;
				bounds.x1 = item->placement.offset.x + width * 0.5f;
				bounds.y0 = item->placement.offset.y - height * 0.5f;
				bounds.y1 = item->placement.offset.y + height * 0.5f;
				piece(context, bitmap, &clip, &bounds, color,
					TEST_FLAG(item->flags, _hud_crosshair_hide_outside_area_bit));
				drawn = TRUE;
			}
		}
	}
	return drawn;
}

#ifdef HALO_VR
/* the VR mode's crosshairs alone (the weapon's, as
hud_render_weapon_interface finds it), which port/linux/game/vr_render.c
draws in the eyes where the aim meets the world: in the HUD's layer, in
front of the head, they swam as the head moved */
void hud_render_weapon_crosshairs(
	struct player_datum *player)
{
	struct unit_datum *unit = unit_get(player->unit_index);
	long weapon_index = unit_inventory_get_weapon(
		player->unit_index,
		unit->unit.current_weapon_index);
	boolean seat_disallows_hud = FALSE;

	if (weapon_index == NONE &&
		unit->object.parent_object_index != NONE &&
		unit->unit.parent_seat_index != NONE)
	{
		struct unit_datum *parent = unit_get(unit->object.parent_object_index);
		struct unit_seat *seat = TAG_BLOCK_GET_ELEMENT(
			&unit_definition_get(parent->definition_index)->unit.seats,
			unit->unit.parent_seat_index,
			struct unit_seat);

		if (TEST_FLAG(seat->flags, _unit_seat_gunner_bit))
		{
			weapon_index = unit_inventory_get_weapon(
				unit->object.parent_object_index,
				parent->unit.current_weapon_index);
		}
		else
		{
			seat_disallows_hud = TRUE;
		}
	}
	if (weapon_index != NONE)
	{
		struct weapon_definition *definition = weapon_definition_get(
			weapon_get(weapon_index)->definition_index);
		long hud_index = definition->weapon.interface_definition.hud_interface.index;
		struct weapon_interface_state weapon_state;

		if (hud_index != NONE)
		{
			weapon_build_weapon_interface_state(weapon_index, &weapon_state);
			crosshairs_draw(player, weapon_index, hud_index, &weapon_state);
		}
	}
	else if (!seat_disallows_hud && !unit_get_weapon_count(player->unit_index))
	{
		struct weapon_interface_state weapon_state = { 0 };

		crosshairs_draw(
			player,
			NONE,
			hud_globals->defaults.default_weapon_hud.index,
			&weapon_state);
	}

	return;
}

/* the VR mode's smart-link window (port/linux/game/vr_scope.c): the
weapon's zoomed view alone, as hud_render_weapon_interface draws it while
zoomed (all its crosshairs, as the flat screen shows them zoomed: the
reticle, the scope's brackets and ticks, the zoom's label; and the elements
that follow the zoom), over the window's own view, drawn into the scope's
image */
void hud_render_weapon_zoomed(
	struct player_datum *player)
{
	long weapon_index = unit_inventory_get_weapon(
		player->unit_index,
		unit_get(player->unit_index)->unit.current_weapon_index);

	if (weapon_index != NONE)
	{
		struct weapon_definition *definition = weapon_definition_get(
			weapon_get(weapon_index)->definition_index);
		long hud_index = definition->weapon.interface_definition.hud_interface.index;
		struct weapon_interface_state weapon_state;

		if (hud_index != NONE)
		{
			hud_weapon_zoomed_only = TRUE;
			weapon_build_weapon_interface_state(weapon_index, &weapon_state);
			crosshairs_draw(player, weapon_index, hud_index, &weapon_state);
			render_weapon_hud(hud_index, player->local_player_index, definition, &weapon_state, NULL, NULL, NULL);
			hud_weapon_zoomed_only = FALSE;
		}
	}

	return;
}
#endif

/* ---------- private code */

char *strip_path_name(
	char *path)
{
	char *name = strrchr(path, '\\');

	if (name)
		return name + 1;

	return path;
}

/* port: shared by the HUD layer and each eye during map preparation. */
static void crosshairs_enumerate(
	struct weapon_hud_interface_definition *definition)
{
	long element_index;

	for (element_index = 0; element_index < definition->crosshairs.count; element_index++)
	{
		struct weapon_hud_crosshairs_element *element = TAG_BLOCK_GET_ELEMENT(
			&definition->crosshairs, element_index, struct weapon_hud_crosshairs_element);
		long item_index;

		if (element->crosshairs.bitmap.index == NONE)
			continue;
		for (item_index = 0; item_index < element->crosshairs.items.count; item_index++)
		{
			struct weapon_hud_crosshair_item *item = TAG_BLOCK_GET_ELEMENT(
				&element->crosshairs.items, item_index, struct weapon_hud_crosshair_item);
			struct bitmap_group *bitmap_group = bitmap_group_get(element->crosshairs.bitmap.index);
			struct bitmap_data *bitmap = bitmap_group_get_bitmap_from_sequence(
				element->crosshairs.bitmap.index, item->sequence_index, 0);

			if (bitmap)
			{
				hud_draw_bitmap(bitmap, &definition->absolute_placement, &item->placement, NULL, 1.0f, 0.0f,
					item->colors.color, FALSE, bitmap_group->type == _bitmap_group_type_interface_bitmaps,
					FALSE);
			}
		}
	}
}

/* port: the VR eye pass prepares only the crosshairs in its view masks. */
void hud_weapon_port_enumerate_crosshairs(void)
{
	struct tag_iterator iterator;
	long hud_index;

	tag_iterator_new(&iterator, WEAPON_HUD_INTERFACE_TAG);
	while ((hud_index = tag_iterator_next(&iterator)) != NONE)
		crosshairs_enumerate(weapon_hud_interface_definition_get(hud_index));
}

/* port: every weapon's and grenade's HUD element drawn, each as
render_weapon_hud and render_grenade_hud draw it, in every state: a map's
first frame drawn through every shader (port/linux/game/render_enumerate.c) */
void hud_weapon_port_enumerate(
	short local_player_index)
{
	struct tag_iterator iterator;
	long hud_index;
	long element_index;

	tag_iterator_new(&iterator, WEAPON_HUD_INTERFACE_TAG);
	while ((hud_index = tag_iterator_next(&iterator)) != NONE)
	{
		struct weapon_hud_interface_definition *definition = weapon_hud_interface_definition_get(hud_index);

		for (element_index = 0; element_index < definition->statics.count; element_index++)
		{
			struct weapon_hud_static_element *element = TAG_BLOCK_GET_ELEMENT(
				&definition->statics, element_index, struct weapon_hud_static_element);

			if (element->static_element.interface_bitmap.index != NONE)
			{
				hud_draw_static_element(local_player_index, &definition->absolute_placement,
					&element->static_element, 0, 0);
			}
		}
		for (element_index = 0; element_index < definition->meters.count; element_index++)
		{
			struct weapon_hud_meter_element *element = TAG_BLOCK_GET_ELEMENT(
				&definition->meters, element_index, struct weapon_hud_meter_element);

			if (element->meter_element.meter_bitmap.index != NONE)
			{
				hud_draw_meter(local_player_index, &definition->absolute_placement, &element->meter_element,
					128, 128, 0, 0.0f, 0.0f);
				hud_draw_meter(local_player_index, &definition->absolute_placement, &element->meter_element,
					128, 128, FLAG(_hud_draw_flashing_bit), 0.0f, 0.0f);
			}
		}
		for (element_index = 0; element_index < definition->numbers.count; element_index++)
		{
			struct weapon_hud_number_element *element = TAG_BLOCK_GET_ELEMENT(
				&definition->numbers, element_index, struct weapon_hud_number_element);

			if (element->number_element.digits)
			{
				hud_draw_numbers(local_player_index, &definition->absolute_placement, &element->number_element,
					12, NONE, 0, 0, 0.0f);
			}
		}
		for (element_index = 0; element_index < definition->overlays.count; element_index++)
		{
			struct weapon_hud_overlays_element *element = TAG_BLOCK_GET_ELEMENT(
				&definition->overlays, element_index, struct weapon_hud_overlays_element);

			if (element->overlays.bitmap.index != NONE)
			{
				hud_draw_weapon_overlays(local_player_index, &definition->absolute_placement, &element->overlays,
					0xffff, 0, 0, FALSE);
			}
		}
		crosshairs_enumerate(definition);
	}

	tag_iterator_new(&iterator, GRENADE_HUD_INTERFACE_TAG);
	while ((hud_index = tag_iterator_next(&iterator)) != NONE)
	{
		struct grenade_hud_interface_definition *definition = grenade_hud_interface_definition_get(hud_index);

		if (definition->background.interface_bitmap.index != NONE)
			hud_draw_static_element(local_player_index, &definition->absolute_placement, &definition->background, 0, 0);
		if (definition->grenade_count_panel.background.interface_bitmap.index != NONE)
		{
			hud_draw_static_element(local_player_index, &definition->absolute_placement,
				&definition->grenade_count_panel.background, 0, 0);
		}
		if (definition->grenade_count_panel.numbers.digits)
		{
			hud_draw_numbers(local_player_index, &definition->absolute_placement,
				&definition->grenade_count_panel.numbers, 2, NONE, 0, 0, 0.0f);
		}
		if (definition->overlays.bitmap.index != NONE)
		{
			hud_draw_weapon_overlays(local_player_index, &definition->absolute_placement, &definition->overlays,
				0xffff, 0, 0, FALSE);
		}
	}

	return;
}

/* port: a grenade type's icon in the HUD's messages, its HUD interface's
messaging information (where this file's grenade_hud_interface_definition
has messaging_icon_bitmap: the 16 bytes are an icon_hud_element_definition),
as a ping of the grenade draws it (port/linux/game/network_markers.c): NULL
for none */
typedef char grenade_hud_messaging_icon_size_assert[
	sizeof(struct icon_hud_element_definition) == sizeof(struct tag_reference) ? 1 : -1];

struct icon_hud_element_definition const *hud_grenade_messaging_icon(
	short grenade_type)
{
	struct game_globals *globals = scenario_get_game_globals();
	struct game_globals_grenade *grenade;
	struct icon_hud_element_definition const *icon;

	if (!globals || grenade_type < 0 || grenade_type >= globals->grenades.count)
		return NULL;
	grenade = TAG_BLOCK_GET_ELEMENT(&globals->grenades, grenade_type, struct game_globals_grenade);
	if (grenade->hud_interface.index == NONE)
		return NULL;
	icon = (struct icon_hud_element_definition const *)
		&grenade_hud_interface_definition_get(grenade->hud_interface.index)->messaging_icon_bitmap;

	return icon->sequence_index != NONE ? icon : NULL;
}
