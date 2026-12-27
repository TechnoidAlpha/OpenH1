/*
FIRST_PERSON_WEAPONS.C

symbols in this file:
000CBC60 0020:
	_animation_update_render_only (0000)
000CBC80 0040:
	_first_person_weapons_initialize (0000)
000CBCC0 0010:
	_first_person_weapons_dispose (0000)
000CBCD0 0050:
	_first_person_weapons_initialize_for_new_map (0000)
000CBD20 0010:
	_first_person_weapons_dispose_from_old_map (0000)
000CBD30 00c0:
	_code_000cbd30 (0000)
000CBDF0 0110:
	_code_000cbdf0 (0000)
000CBF00 0120:
	_code_000cbf00 (0000)
000CC020 0040:
	_code_000cc020 (0000)
000CC060 00a0:
	_code_000cc060 (0000)
000CC100 00b0:
	_code_000cc100 (0000)
000CC1B0 00e0:
	_code_000cc1b0 (0000)
000CC290 0060:
	_code_000cc290 (0000)
000CC2F0 0040:
	_code_000cc2f0 (0000)
000CC330 0080:
	_code_000cc330 (0000)
000CC3B0 0290:
	_first_person_weapon_draw (0000)
000CC640 0080:
	_first_person_weapon_get_local_index (0000)
000CC6C0 00d0:
	_first_person_weapon_get_marker_by_name (0000)
000CC790 00e0:
	_first_person_weapon_center_flashlight (0000)
000CC870 00d0:
	_first_person_weapon_adjust_light (0000)
000CC940 00c0:
	_first_person_weapon_get_node_matrix (0000)
000CCA00 00b0:
	_code_000cca00 (0000)
000CCAB0 0560:
	_code_000ccab0 (0000)
000CD010 00b0:
	_first_person_weapon_render_update (0000)
000CD0C0 0040:
	_first_person_weapon_get_marker_by_name_render (0000)
000CD100 02b0:
	_code_000cd100 (0000)
000CD3B0 0260:
	_code_000cd3b0 (0000)
000CD610 0060:
	_code_000cd610 (0000)
000CD670 0220:
	_code_000cd670 (0000)
000CD890 0050:
	_first_person_weapon_message_from_unit (0000)
000CD8E0 0040:
	_first_person_weapon_message_from_weapon (0000)
000CD920 0170:
	_code_000cd920 (0000)
000CDA90 0600:
	_code_000cda90 (0000)
000CE090 00f0:
	_first_person_weapons_update (0000)
0027076C 0015:
	??_C@_0BF@MEAEHHHF@first_person_weapons?$AA@ (0000)
00270784 0030:
	??_C@_0DA@LGOECHKB@c?3?2halo?2SOURCE?2interface?2first_p@ (0000)
002707B4 0015:
	??_C@_0BF@LKJCKPFC@first?5person?5weapons?$AA@ (0000)
002707CC 0028:
	??_C@_0CI@FFNKKBPO@first_person_weapon?9?$DOweapon_inde@ (0000)
002707F8 0059:
	??_C@_0FJ@DFINBDBK@animation_graph_node_index?$DO?$DN0?5?$CG?$CG@ (0000)
00270854 000b:
	??_C@_0L@HGCOMEEN@flashlight?$AA@ (0000)
00270860 0039:
	??_C@_0DJ@KDPHKICA@node_index?$DO?$DN0?5?$CG?$CG?5node_index?$DManim@ (0000)
0027089C 0035:
	??_C@_0DF@COECBIGL@local?5player?5?$CFd?0?5weapon?5?$CI0x?$CFx?$CJ?0?5@ (0000)
002708D8 00a5:
	??_C@_0KF@OCJNMLNK@first_person_weapon?9?$DOshotgun_rel@ (0000)
00270980 0004:
	__real@c1f00000 (0000)
00453CC8 0004:
	_bss_00453cc8 (0000)
*/

/* ---------- headers */

#define REAL_MATH_EXTERNAL_SIGNED_ANGULAR_DIFFERENCE
#define REAL_MATH_EXTERNAL_REAL_LOCAL_RANDOM
#define REAL_MATH_EXTERNAL_REAL_LOCAL_RANDOM_RANGE
#include "interface/first_person_weapons.h"

#include "cache/predicted_resources.h"
#include "camera/director.h"
#include "camera/first_person_camera.h" /* port: (a feed's aim, first_person_weapon_feeds_update) */
#include "camera/static_camera.h"
#include "cseries/cseries.h"
#include "cseries/errors.h"
#include "effects/effects.h"
#include "effects/particles.h"
#include "game/game_globals.h"
#include "game/players.h"
#include "items/weapon_datum_flags.h"
#include "items/weapon_definitions.h"
#include "items/weapons.h"
#include "models/model_animation_definitions.h"
#include "models/model_definitions.h"
#include "models/models.h"
#include "networking/network_connection.h"
#include "objects/objects.h"
#include "objects/object_lights.h" /* port: (the flashlight's helmet marker) */
#include "physics/collisions.h" /* port: (the flashlight's lamp kept out of the walls) */
#include "rasterizer/rasterizer_model_types.h"
#include "render/render.h"
#include "saved games/game_state.h"
#include "scenario/scenario.h"
#include "sound/game_sound.h"
#include "sound/sound_manager.h"
#include "units/units.h"
#include "view_fov.h" /* port: port/linux/game/view_fov.c */
#include "lowered_reticle.h" /* port: port/linux/game/lowered_reticle.c */
#include "motion_vectors.h" /* port: port/linux/game/motion_vectors.c */
#include "halo_keyboard.h" /* port: port/linux/src/xinput_sdl.c (controls.inspect) */
/* port: port/linux/game/demo.c (ignore live inspect input during demo playback) */
extern boolean demo_playing(void);
/* port: source/objects/object_lights.c (the enhanced flashlight) */
#include "shaders/shader_definitions.h" /* port: (the shield's flare on the arms) */
#include "shaders/shaders.h"
/* port: port/linux/game/shield_color.c */
real_rgb_color const *shield_color_colors(long unit_index, real_rgb_color const *colors);
/* port: port/linux/game/overshield_effect.c */
real const *overshield_effect_values(long unit_index, real const *values, boolean arms);

/* ---------- constants */

enum
{
	_render_model_first_person_bit = 3,
};

enum
{
	NUMBER_OF_FIRST_PERSON_WEAPON_OVERLAY_FRAMES = 9,
	FIRST_PERSON_WEAPON_RELOAD_SETTLE_TICKS = 44,
};

#define FIRST_PERSON_WEAPON_FIRING_PUSH_BACK_VELOCITY 0.05f
/* port: the firing push back's spring (first_person_weapon_update's
accelerate_to_position, a step a tick): the most a step changes its
velocity by, and its top speed, named for the frames drawn between its steps
too (first_person_weapon_springs_at) */
#define FIRST_PERSON_WEAPON_FIRING_PUSH_BACK_ACCELERATION 0.01f
#define FIRST_PERSON_WEAPON_FIRING_PUSH_BACK_SPEED 0.2f

enum first_person_weapon_state
{
	_first_person_weapon_state_idle = 0,
	_first_person_weapon_state_overheating,
	_first_person_weapon_state_overheating_again,
	_first_person_weapon_state_overheated,
	_first_person_weapon_state_charged,
	_first_person_weapon_state_posing,
	_first_person_weapon_state_primary_fire,
	_first_person_weapon_state_secondary_fire,
	_first_person_weapon_state_primary_misfire,
	_first_person_weapon_state_secondary_misfire,
	_first_person_weapon_state_melee,
	_first_person_weapon_state_light_on,
	_first_person_weapon_state_light_off,
	_first_person_weapon_state_reload_while_empty,
	_first_person_weapon_state_reload_while_full,
	_first_person_weapon_state_shotgun_enter_reload,
	_first_person_weapon_state_shotgun_exit_reload_empty,
	_first_person_weapon_state_shotgun_exit_reload_full,
	_first_person_weapon_state_put_away,
	_first_person_weapon_state_ready,
	_first_person_weapon_state_throw_grenade,
	_first_person_weapon_state_throw_grenade_overheated,
	_first_person_weapon_state_overheated_exit,
	_first_person_weapon_state_overheating_super_recoil,
	NUMBER_OF_FIRST_PERSON_WEAPON_STATES,
};

enum
{
	_render_model_effect_type_none = 0,
	_render_model_effect_type_active_camouflage,
};

enum
{
	animation_update_kind_render_only = 0,
};

enum animation_update_result
{
	_animation_no_key_frame = 0,
	_animation_key_frame,
	_animation_will_restart_on_next_frame,
};

/* ---------- macros */

/* ---------- structures */

struct shader;

/* Kept TU-private because moving this recovered layout into a shared header perturbs VC7 output. */
struct animation_state_continuous
{
	short index;
	word pad;
	real frame_index;
};

/* Recovered animation-graph block layouts used only by this translation unit. */
struct animation_graph_sound_reference
{
	struct tag_reference sound;
	long unused;
};

typedef char verify_animation_graph_sound_reference_size[
	sizeof(struct animation_graph_sound_reference) == 0x14 ? 1 : -1];

struct animation_graph_first_person_weapon_animations
{
	long unused[4];
	struct tag_block animations;		// animation_graph_animation_index
};

typedef char verify_animation_graph_first_person_weapon_animations_size[
	sizeof(struct animation_graph_first_person_weapon_animations) == 0x1C ? 1 : -1];

/* Only the leading name is consumed here; the remaining bytes preserve the January layout. */
struct animation_graph_node
{
	char name[TAG_STRING_LENGTH+1];
	byte reserved0020[0x20];
};

typedef char verify_animation_graph_node_size[
	sizeof(struct animation_graph_node) == 0x40 ? 1 : -1];

typedef char verify_render_model_effect_size[
	sizeof(struct render_model_effect) == 0x28 ? 1 : -1];

struct first_person_weapon
{
	boolean visible;
	byte reserved0001[3];
	long unit_index;
	long weapon_index;
	short state;
	short ticks_until_pose;
	short ticks_idle;
	short ticks_until_predict;
	short overlay_animation_index;
	struct animation_state state_animation;
	struct animation_state moving_animation;
	short reserved001e;
	struct animation_state_continuous overcharged_jitter_animation;
	real firing_push_back;
	real firing_push_back_velocity;
	real_vector2d position;
	real_vector2d position_velocity;
	real_vector2d turning;
	real_vector2d turning_velocity;
	boolean rendered;
	byte reserved0051[3];
	real_vector3d render_forward;
	real_euler_angles2d render_facing;
	real_euler_angles2d last_render_facing;
	real_point3d render_position;
	real_point3d last_render_position;
	short interpolation_frame_index;
	short interpolation_frame_count;
	real_orientation node_orientations[MAXIMUM_NODES_PER_ANIMATION];
	real_orientation original_node_orientations[MAXIMUM_NODES_PER_ANIMATION];
	struct real_matrix4x3 node_matrices[MAXIMUM_NODES_PER_ANIMATION];
	boolean weapon_node_remapping_table_valid;
	byte reserved1d8d;
	short weapon_node_remapping_table[MAXIMUM_NODES_PER_ANIMATION];
	boolean hands_node_remapping_table_valid;
	byte reserved1e0f;
	short hands_node_remapping_table[MAXIMUM_NODES_PER_ANIMATION];
	boolean shotgun_empty;
	byte reserved1e91;
	short shotgun_shells_to_reload;
	short shotgun_reload_type;
	short reserved1e96;
	long current_sound_index;
	short current_sound_state;
	byte reserved1e9e[2];
};

typedef char verify_first_person_weapon_size[
	sizeof(struct first_person_weapon) == 0x1EA0 ? 1 : -1];
typedef char verify_first_person_weapon_node_matrices_offset[
	offsetof(struct first_person_weapon, node_matrices) == 0x108C ? 1 : -1];
typedef char verify_first_person_weapon_rendered_offset[
	offsetof(struct first_person_weapon, rendered) == 0x50 ? 1 : -1];
typedef char verify_first_person_weapon_node_orientations_offset[
	offsetof(struct first_person_weapon, node_orientations) == 0x8C ? 1 : -1];
typedef char verify_first_person_weapon_node_remapping_table_offset[
	offsetof(struct first_person_weapon, weapon_node_remapping_table) == 0x1D8E ? 1 : -1];
typedef char verify_first_person_weapon_shotgun_empty_offset[
	offsetof(struct first_person_weapon, shotgun_empty) == 0x1E90 ? 1 : -1];
typedef char verify_first_person_weapon_current_sound_index_offset[
	offsetof(struct first_person_weapon, current_sound_index) == 0x1E98 ? 1 : -1];
typedef char verify_first_person_weapon_current_sound_state_offset[
	offsetof(struct first_person_weapon, current_sound_state) == 0x1E9C ? 1 : -1];
typedef char verify_weapon_first_person_animations_index_offset[
	offsetof(
		struct weapon_definition,
		weapon.interface_definition.first_person_animations.index) == 0x478 ? 1 : -1];
typedef char verify_weapon_flags_offset[
	offsetof(struct weapon_datum, weapon.flags) == 0x1DC ? 1 : -1];
typedef char verify_weapon_type_offset[
	offsetof(struct weapon_definition, weapon.weapon_type) == 0x4E2 ? 1 : -1];
typedef char verify_animation_graph_first_person_weapon_animations_offset[
	offsetof(struct animation_graph, first_person_weapon_animations) == 0x48 ? 1 : -1];
typedef char verify_unit_flags_offset[
	offsetof(struct unit_datum, unit.flags) == 0x1B4 ? 1 : -1];
typedef char verify_unit_active_camouflage_offset[
	offsetof(struct unit_datum, unit.active_camouflage) == 0x32C ? 1 : -1];
typedef char verify_object_outgoing_function_values_offset[
	offsetof(struct object_datum, object.outgoing_function_values) == 0xE4 ? 1 : -1];
typedef char verify_object_outgoing_change_colors_offset[
	offsetof(struct object_datum, object.outgoing_change_colors) == 0x168 ? 1 : -1];
typedef char verify_game_globals_first_person_interface_offset[
	offsetof(struct game_globals, first_person_interface) == 0x17C ? 1 : -1];
typedef char verify_animation_graph_nodes_offset[
	offsetof(struct animation_graph, nodes) == 0x68 ? 1 : -1];

/* port: the sways of the position (the unit's throttle) and of the turning */
struct first_person_weapon_sways
{
	real_vector2d position;
	real_vector2d turning;
};

/* ---------- prototypes */

static void first_person_weapon_set_visibility(
	short local_player_index,
	boolean visible);
static void first_person_weapon_build_node_matrices(
	short local_player_index);
static boolean first_person_weapon_animation_fits(
	struct animation_graph const *animation_graph,
	struct animation const *animation);
static void first_person_weapon_predict(
	short local_player_index);
static void first_person_weapon_start_interpolation(
	short local_player_index,
	short frame_count);
static void first_person_weapon_pose(
	short local_player_index,
	real phase,
	real_orientation *node_orientations);
static void first_person_weapon_set_state(
	short local_player_index,
	short new_state,
	boolean reset_sounds);
static void first_person_weapon_switch_weapons(
	short local_player_index);
static void first_person_weapon_forget_weapon(
	short local_player_index);
static void first_person_weapon_new_unit(
	short local_player_index,
	long unit_index);
static void first_person_weapon_message(
	short local_player_index,
	short message_type);
static void first_person_weapon_next_state(
	short local_player_index);
static void first_person_weapon_update(
	short local_player_index);
static boolean model_build_remapping_table_for_animation_graph(
	long model_index,
	long animation_graph_index,
	short *node_remapping_table);
static void weapon_play_first_person_weapon_sound(
	long weapon_index,
	short message_type);
static long first_person_weapon_state_from_weapon_message(
	short message_type);
static long first_person_animation_type_from_weapon_state(
	short state);
static void model_remap_node_matrices_to_match_animation_graph(
	long model_index,
	struct real_matrix4x3 *model_node_matrices,
	long animation_graph_index,
	struct real_matrix4x3 const *node_matrices,
	short const *node_remapping_table);
static struct first_person_weapon *first_person_weapon_get(
	short local_player_index);
static short first_person_weapon_index_from_weapon_index(
	long weapon_index);
static short first_person_weapon_index_from_unit_index(
	long unit_index);
/* port: the Spartan link's feeds (first_person_weapon_feeds) */
static void first_person_weapon_feeds_update(
	void);
static void first_person_weapon_feeds_message(
	long unit_index,
	long weapon_index,
	short message_type);
static short first_person_weapon_feed_from_unit_index(
	long unit_index);
static void first_person_weapon_build_feed_node_matrices(
	short local_player_index);
static void first_person_weapon_draw_slot(
	short local_player_index,
	long unit_index);
static real first_person_weapon_random(
	short local_player_index);
static real first_person_weapon_random_range(
	short local_player_index,
	real lower_bound,
	real upper_bound);

/* port: a dead player looking out of a teammate's eyes shows their
first-person weapon (port/linux/game/dead_spectate.c) */
long dead_spectate_first_person_weapon_unit(short local_player_index, long unit_index);
long dead_spectate_eyes_unit(short local_player_index);

/* port: whether a local player's view is in the first person: its own
unit's, or a teammate's eyes while it is dead */
static boolean first_person_weapon_port_first_person(
	short local_player_index)
{
	return director_get_perspective(local_player_index)==_director_perspective_first_person ||
		dead_spectate_eyes_unit(local_player_index)!=NONE;
}

/* port: and the zoom it looks through: its own, or that teammate's */
static short first_person_weapon_port_zoom_level(
	short local_player_index)
{
	long unit_index= dead_spectate_eyes_unit(local_player_index);

	return unit_index!=NONE ? (short)unit_get(unit_index)->unit.current_zoom_level :
		player_control_get_zoom_level(local_player_index);
}

/* port/linux/game/pal_tags.c's */
boolean pal_tags_first_person_advance(short local_player_index, long graph_index, short animation_index,
	short frame_index);
real pal_tags_first_person_fraction(short local_player_index, long graph_index, short animation_index,
	short frame_index);
/* port: (port/linux/game/world_rt_game.c) the first-person weapon's and
hands' models as drawn, for the ray-traced scene */
void world_rt_source_first_person_drawn(short local_player_index, int which, long model_index, long unit_index,
	struct real_matrix4x3 const *nodes);
#ifdef HALO_VR
/* port/linux/game/vr_grenade.c's */
boolean vr_grenade_throw_advance(long unit_index, short *frame_index, short key_frame_index, boolean first_person);
void vr_grenade_draw(unsigned long flags);
/* port/linux/game/vr_holster.c's */
void vr_holster_draw(unsigned long flags);
/* port/linux/game/vr_render.c's: the view in a scope is drawn (from it, the
weapon not drawn), and the eye pass, which zooming does not magnify */
boolean vr_render_scope_pass(void);
boolean vr_render_eye_pass(void);
/* and the hands on a vehicle's handlebars, without the weapon, from its
seat (port/linux/game/vr_vehicle.c) */
boolean vr_render_handlebar_hands(void);
/* port/linux/game/vr_climb.c's: a hand holds a vehicle's hold, climbing
it */
boolean vr_climb_hands_hold(void);
/* port/linux/game/vr_reload.c's */
void vr_reload_weapon_nodes(long model_index, long weapon_index, struct real_matrix4x3 *node_matrices);
void vr_reload_draw(unsigned long flags);
boolean vr_reload_first_person_reload(long weapon_index);
/* port/linux/game/vr_trigger.c's */
void vr_trigger_draw(long model_index, struct real_matrix4x3 const *node_matrices,
	union real_rgb_color const *change_colors, real const *function_values, struct render_lighting const *lighting,
	struct render_model_effect const *model_effect, long unique_identifier, unsigned long flags);
#endif

/* ---------- globals */

static struct first_person_weapon *first_person_weapons;
/* port: the Spartan link's feeds' slots (FIRST_PERSON_WEAPON_FEEDS), after
the local players' (first_person_weapon_get): a teammate's weapon and arms in
their feed animated as on their own screen, from the same messages of their
weapon and unit (first_person_weapon_message_from_weapon and _unit) and
their unit's state each tick (first_person_weapon_feeds_update). Drawing
only, beside the game state: no effect, particle or sound of theirs is made,
nothing of the game is changed, and no seed is taken (the idle poses' times
are this generator's) */
static struct first_person_weapon first_person_weapon_feeds[FIRST_PERSON_WEAPON_FEEDS];
static unsigned long first_person_weapon_feed_seed= 1;
typedef char verify_first_person_weapon_slots[
	FIRST_PERSON_WEAPON_SLOTS==MAXIMUM_NUMBER_OF_LOCAL_PLAYERS+FIRST_PERSON_WEAPON_FEEDS ? 1 : -1];
/* (a slot is a feed's) */
#define FIRST_PERSON_WEAPON_FEED_SLOT(slot) ((slot)>=MAXIMUM_NUMBER_OF_LOCAL_PLAYERS)
/* port: the sound manager's index of each first-person weapon's sound, kept
beside the game state: it is the mixer's (none when the sound cannot be
heard or has no channel, by the clock), and the weapon's state went on
differently with none. The state's current_sound_index holds the sound's
definition, that the sound was begun. (A stale index, after a saved game is
loaded, stops nothing: an index names its sound only.) */
static long first_person_weapon_sound_indices[FIRST_PERSON_WEAPON_SLOTS];
/* port: the position's and the turning's sway as they were before their last
step (first_person_weapon_update), which the frames drawn from the newest
step blend from (first_person_weapon_springs_at): drawing only, beside the
game state */
static struct first_person_weapon_sways first_person_weapon_sways_before[FIRST_PERSON_WEAPON_SLOTS];
/* port: a state's blend (interpolation_frame_index of interpolation_frame_count)
as the frames drawn from the newest step draw it, drawing only, beside the
game state. Its clock is the index and the phase of the frame
(render_interpolation_first_person_phase) together, which runs on smoothly
through each tick's advance of the index; the blend goes from none at the
clock's value when the state changed to all of it when the index reaches the
count, and starts from the pose drawn at that time (first_person_weapon_pose).
It took the index plus one and the phase over the count, which at the change
was a third of the way (two frames of six, one of three) on from the frame
drawn just before: the gun jumped as a shot or a reload ended, a pop that 30
frames a second hid in the step they take anyway. And it started from that
frame, drawn at any time in the tick before, not the pose at the change */
static struct first_person_weapon_blend
{
	/* the clock when the blend started, and its count then (none: a blend
	started while the frames were drawn between the ticks, drawn as the
	original drew it) */
	real start;
	short frame_count;
	/* while first_person_weapon_update runs: the phase that a state changed
	now is at, 1 until the update advances the blend's index and 0 after;
	-1 otherwise */
	real update_phase;
	/* the phase the last frame was drawn at (-1: between the ticks) */
	real drawn_phase;
	/* the pose at the update's start, at a phase of 1 of the state before it
	(the time every state changed in the update changes at), and the weapon
	it was posed for (NONE: none) */
	long update_pose_weapon_index;
	real_orientation update_pose[MAXIMUM_NODES_PER_ANIMATION];
} first_person_weapon_blends[FIRST_PERSON_WEAPON_SLOTS];
/* port: CS2-style manual weapon inspect (controls.inspect): active while
the player triggered _first_person_weapon_state_posing via the inspect key,
allowing walking/strafing/looking around without cancelling while any combat,
zoom, weapon-switch, vehicle, or death input cancels immediately. Kept beside
the game state so it never perturbs saved games, demos, or network sync. */
static boolean first_person_weapon_inspect_active[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];

/* ---------- public code */

short animation_update_render_only(
	long animation_graph_index,
	struct animation_state *state,
	long *sound_index)
{
	return animation_update_internal(
		0,
		animation_graph_index,
		state,
		sound_index);
}

void first_person_weapons_initialize(
	void)
{
	first_person_weapons = (struct first_person_weapon *)game_state_malloc(
		"first person weapons",
		NULL,
		sizeof(*first_person_weapons) * MAXIMUM_NUMBER_OF_LOCAL_PLAYERS);
	match_assert(
		"c:\\halo\\SOURCE\\interface\\first_person_weapons.c",
		240,
		first_person_weapons);

	return;
}

void first_person_weapons_dispose(
	void)
{
	return;
}

void first_person_weapons_initialize_for_new_map(
	void)
{
	short local_player_index;

	/* port: (and the feeds' slots) */
	for (local_player_index=0; local_player_index<FIRST_PERSON_WEAPON_SLOTS; local_player_index++)
	{
		struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);

		csmemset(
			first_person_weapon,
			0,
			sizeof(*first_person_weapon));
		first_person_weapon->unit_index= NONE;
		first_person_weapon->current_sound_index= NONE;
		first_person_weapon->current_sound_state= NONE;
		first_person_weapon_sound_indices[local_player_index]= NONE;
		first_person_weapon_blends[local_player_index].frame_count= 0;
		first_person_weapon_blends[local_player_index].update_phase= -1.0f;
		first_person_weapon_blends[local_player_index].drawn_phase= -1.0f;
		first_person_weapon_blends[local_player_index].update_pose_weapon_index= NONE;
		if (!FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index))
		{
			first_person_weapon_inspect_active[local_player_index]= FALSE;
		}
	}

	return;
}

void first_person_weapons_dispose_from_old_map(
	void)
{
	return;
}

/* port: a teammate's weapon and arms drawn in their feed (the HUD's Spartan
link, port/linux/game/spartan_link.c): the unit the feed being drawn looks
out of, else NONE; and the units its feeds show, each animated in a feed's
slot (first_person_weapon_feeds) */
long spartan_link_posed_unit(void);
short spartan_link_linked_units(long *unit_indices, short maximum_count);
void spartan_link_feed_state_log(long unit_index, char const *state, real firing_push_back_velocity);
/* (the states' names, for that log) */
static char const *const first_person_weapon_state_names[NUMBER_OF_FIRST_PERSON_WEAPON_STATES]=
{
	"idle", "overheating", "overheating_again", "overheated", "charged", "posing", "primary_fire",
	"secondary_fire", "primary_misfire", "secondary_misfire", "melee", "light_on", "light_off",
	"reload_while_empty", "reload_while_full", "shotgun_enter_reload", "shotgun_exit_reload_empty",
	"shotgun_exit_reload_full", "put_away", "ready", "throw_grenade", "throw_grenade_overheated",
	"overheated_exit", "overheating_super_recoil",
};

long first_person_weapon_get_local_index(
	long weapon_index)
{
	short local_player_index;

	for (local_player_index=0; local_player_index<MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);

		/* port: not a dead player's slot showing a teammate's weapon
		(dead_spectate.c): the effects the weapon makes are the game
		state's, built at its own markers as without the spectating */
		if (first_person_weapon->weapon_index==weapon_index && first_person_weapon->visible &&
			dead_spectate_eyes_unit(local_player_index)==NONE)
		{
			break;
		}
	}

	return (local_player_index==MAXIMUM_NUMBER_OF_LOCAL_PLAYERS) ? NONE : local_player_index;
}

/* port: the game state written over as a whole (effects_port_game_state_rewritten):
the effects' first-person locations are outside it, and freed; a weapon
the state has shown already is not shown again by its next frame
(first_person_weapon_set_visibility), so its effects are started on it
here, as showing it starts them (the players first_person_weapon_get_local_index
gives: not a feed's slot, nor a dead player's showing a teammate's) */
void first_person_weapons_port_effects_restart(
	void)
{
	short local_player_index;

	if (!first_person_weapons)
		return;
	for (local_player_index=0; local_player_index<MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);

		first_person_weapon_inspect_active[local_player_index]= FALSE;
		if (first_person_weapon->visible && first_person_weapon->weapon_index!=NONE &&
			dead_spectate_eyes_unit(local_player_index)==NONE)
		{
			effects_start_on_first_person_weapon(local_player_index, first_person_weapon->weapon_index);
		}
	}
}

void first_person_weapon_draw(
	void)
{
	/* port: not drawn with display.viewmodel_visible off (view_fov.c) */
	if (!viewmodel_is_visible())
		return;
#ifdef HALO_VR
	if (vr_render_scope_pass())
		return;
#endif
	/* port: a feed's: its teammate's slot (spartan_link_posed_unit) */
	if (render.local_player_index==NONE)
	{
		long posed_unit_index= spartan_link_posed_unit();
		short feed_index= first_person_weapon_feed_from_unit_index(posed_unit_index);

		if (posed_unit_index!=NONE && feed_index!=NONE)
		{
			first_person_weapon_draw_slot(feed_index, posed_unit_index);
		}
		return;
	}
	if (render.local_player_index!=NONE)
	{
		if (local_player_get_player_index(render.local_player_index)!=NONE)
		{
			/* port: (dead_spectate_first_person_weapon_unit) */
			long unit_index= dead_spectate_first_person_weapon_unit(render.local_player_index, player_get(
				local_player_get_player_index(render.local_player_index))->unit_index);

			first_person_weapon_draw_slot(render.local_player_index, unit_index);
		}
#ifdef HALO_VR
		/* port: the grenade the VR mode's left hand holds, to throw it
		(port/linux/game/vr_grenade.c) */
		if (render.local_player_index==0)
		{
			vr_grenade_draw(FLAG(_render_model_first_person_bit));
			/* and the weapon not in hand, in its holster on the body */
			vr_holster_draw(FLAG(_render_model_first_person_bit));
			/* and the magazine the hand reloads with, its pouch, and where
			it goes */
			vr_reload_draw(FLAG(_render_model_first_person_bit));
		}
#endif
	}

	return;
}

/* port: a slot's weapon and arms (first_person_weapon_draw's own, a local
player's or a feed's), of the unit it animates */
static void first_person_weapon_draw_slot(
	short local_player_index,
	long unit_index)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);

	if (unit_index!=NONE &&
		first_person_weapon->visible &&
		first_person_weapon->unit_index!=NONE &&
		first_person_weapon->weapon_index!=NONE)
	{
		struct unit_datum *unit= unit_get(unit_index);
		struct weapon_datum *weapon= weapon_get(first_person_weapon->weapon_index);
		struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);

		if (weapon_definition->weapon.interface_definition.first_person_animations.index!=NONE)
		{
			struct real_matrix4x3 model_node_matrices[MAXIMUM_NODES_PER_ANIMATION];
			struct render_model_effect model_effect;
			struct game_globals_first_person_interface *first_person_interface=
				TAG_BLOCK_GET_ELEMENT(
					&scenario_get_game_globals()->first_person_interface,
					0,
					struct game_globals_first_person_interface);
			struct animation_graph *animation_graph= animation_graph_definition_get(
				weapon_definition->weapon.interface_definition.first_person_animations.index);
			struct render_lighting *lighting= object_get_cached_render_lighting(unit_index, FLT_MAX);
			/* port: (kept past the draws, which may be drawn later than
			here; lit by the unit's own flashlight as the game lights it:
			port/linux/game/dynamic_lights.c) */
			static struct render_lighting first_person_lighting;
			/* port: the weapon's and the arms' function values and
			change colors, and the camouflage, between the last two
			ticks', as the world's objects are drawn
			(port/linux/game/render_interpolation.c) */
			real const *weapon_function_values= render_interpolation_object_function_values(first_person_weapon->weapon_index);
			real_rgb_color const *weapon_change_colors= render_interpolation_object_change_colors(first_person_weapon->weapon_index);
			real const *unit_function_values= render_interpolation_object_function_values(unit_index);
			real_rgb_color const *unit_change_colors= render_interpolation_object_change_colors(unit_index);
			real camouflage_super_amount;
			real active_camouflage= render_interpolation_unit_camouflage(unit_index, &camouflage_super_amount);

			if (lighting)
			{
				first_person_lighting= *lighting;
				lighting= &first_person_lighting;
			}
			model_effect.modifier_shader= NULL;
			if (TEST_FLAG(unit->unit.flags, _unit_active_camouflaged_bit) ||
				active_camouflage>0.0f)
			{
				model_effect.type= _render_model_effect_type_active_camouflage;
				model_effect.intensity= active_camouflage;
				model_effect.parameter= camouflage_super_amount;
				model_effect.source_object_index= unit_index;
				model_effect.source_object_centroid= render.camera.position;
			}
			else
			{
				model_effect.type= _render_model_effect_type_none;
			}

			if (first_person_weapon->weapon_node_remapping_table_valid &&
#ifdef HALO_VR
				/* port: on a vehicle's handlebars, the hands alone; and
				climbing a vehicle by its holds */
				!(render.local_player_index==0 && vr_render_handlebar_hands()) &&
				!(render.local_player_index==0 && vr_climb_hands_hold()) &&
#endif
				weapon_definition->weapon.interface_definition.first_person_model.index!=NONE)
			{
				model_remap_node_matrices_to_match_animation_graph(
					weapon_definition->weapon.interface_definition.first_person_model.index,
					model_node_matrices,
					weapon_definition->weapon.interface_definition.first_person_animations.index,
					first_person_weapon->node_matrices,
					first_person_weapon->weapon_node_remapping_table);
#ifdef HALO_VR
				/* port: the VR mode's reload by hand: where the magazine
				goes, and not drawn in it while it is out
				(port/linux/game/vr_reload.c) */
				if (render.local_player_index==0)
				{
					vr_reload_weapon_nodes(
						weapon_definition->weapon.interface_definition.first_person_model.index,
						first_person_weapon->weapon_index,
						model_node_matrices);
				}
#endif
				/* port: display.temporal_aa: its nodes, kept for its motion
				(port/linux/game/motion_vectors.c) */
				motion_vectors_object(first_person_weapon->weapon_index, (short)(local_player_index + 1),
					model_node_matrices);
				/* port: (the ray-traced scene's first-person weapon: world_rt_game.c) */
				world_rt_source_first_person_drawn(local_player_index, 0, weapon_definition->weapon.interface_definition.first_person_model.index, unit_index, model_node_matrices);
				render_model(
					weapon_definition->weapon.interface_definition.first_person_model.index,
					0.0f,
					model_node_matrices,
					NULL,
					weapon_change_colors,
					weapon_function_values,
					lighting,
					&render.camera.position,
					0.0f,
					&model_effect,
					first_person_weapon->weapon_index,
					0,
					FLAG(_render_model_first_person_bit));
#ifdef HALO_VR
				/* port: the VR mode's trigger on a first-person model
				that has none, the assault rifle's, drawn as the model
				was (port/linux/game/vr_trigger.c) */
				if (render.local_player_index==0)
				{
					vr_trigger_draw(
						weapon_definition->weapon.interface_definition.first_person_model.index,
						model_node_matrices,
						weapon_change_colors,
						weapon_function_values,
						lighting,
						&model_effect,
						first_person_weapon->weapon_index,
						FLAG(_render_model_first_person_bit));
				}
#endif
			}

			/* port: the shield's flare on the arms as on the body, the
			unit's own modifier shader (display.viewmodel_shield,
			view_fov.c), in the color chosen for it as on the body
			(display.shield_color, shield_color.c); the weapon above is
			drawn without it */
			if (viewmodel_shield_is_visible())
			{
				struct object_definition *unit_definition= object_definition_get(object_get(unit_index)->definition_index);

				if (unit_definition->object.modifier_shader.index!=NONE)
				{
					struct shader *modifier_shader= shader_definition_get(unit_definition->object.modifier_shader.index);

					if (shader_type_is_valid_for_modifier(modifier_shader->base.type))
					{
						model_effect.modifier_shader= modifier_shader;
						model_effect.modifier_animation.colors= shield_color_colors(unit_index,
							unit_change_colors);
						model_effect.modifier_animation.values= overshield_effect_values(unit_index,
							unit_function_values, TRUE);
					}
				}
			}

			if (first_person_weapon->hands_node_remapping_table_valid &&
				first_person_interface->hands.index!=NONE)
			{
				model_remap_node_matrices_to_match_animation_graph(
					first_person_interface->hands.index,
					model_node_matrices,
					weapon_definition->weapon.interface_definition.first_person_animations.index,
					first_person_weapon->node_matrices,
					first_person_weapon->hands_node_remapping_table);
				/* port: (and the arms': motion_vectors.c) */
				motion_vectors_object(first_person_weapon->weapon_index, (short)(local_player_index + 5),
					model_node_matrices);
				/* port: (and hands) */
				world_rt_source_first_person_drawn(local_player_index, 1, first_person_interface->hands.index, unit_index, model_node_matrices);
				render_model(
					first_person_interface->hands.index,
					0.0f,
					model_node_matrices,
					NULL,
					unit_change_colors,
					unit_function_values,
					lighting,
					&render.camera.position,
					0.0f,
					&model_effect,
					first_person_weapon->weapon_index,
					0,
					FLAG(_render_model_first_person_bit));
			}
		}
	}

	return;
}

short first_person_weapon_get_marker_by_name(
	long weapon_index,
	char const *name,
	struct object_marker *markers,
	short maximum_marker_count)
{
	short marker_count= 0;
	struct weapon_datum *weapon= weapon_try_and_get(weapon_index);

	if (weapon)
	{
		short local_player_index= first_person_weapon_index_from_weapon_index(weapon_index);

		if (local_player_index!=NONE &&
			first_person_weapon_port_first_person(local_player_index))
		{
			struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);
			struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);

			if (first_person_weapon->weapon_node_remapping_table_valid &&
				weapon_definition->weapon.interface_definition.first_person_model.index!=NONE &&
				weapon_definition->weapon.interface_definition.first_person_animations.index!=NONE)
			{
				marker_count= model_get_marker_by_name(
					weapon_definition->weapon.interface_definition.first_person_model.index,
					name,
					NULL,
					first_person_weapon->weapon_node_remapping_table,
					(short)animation_graph_definition_get(
						weapon_definition->weapon.interface_definition.first_person_animations.index)->nodes.count,
					first_person_weapon->node_matrices,
					FALSE,
					markers,
					maximum_marker_count);
			}
		}
	}

	return marker_count;
}

/* port: interpolate_node_orientations (model_animations.c) at a fraction of
the blend (at most 1), not a whole frame of it: a frame drawn from the
newest step blends at its time (render_interpolation_first_person_phase) */
static void first_person_weapon_interpolate_continuous(
	short node_count,
	struct real_orientation const *original_node_orientations,
	struct real_orientation *target_node_orientations,
	real fraction)
{
	real inverse_fraction;
	short node_index;

	if (fraction>1.0f)
	{
		fraction= 1.0f;
	}
	inverse_fraction= 1.0f-fraction;
	if (node_count>MAXIMUM_NODES_PER_ANIMATION)
	{
		node_count= MAXIMUM_NODES_PER_ANIMATION;
	}
	for (node_index= 0; node_index<node_count; node_index++)
	{
		struct real_orientation *target= &target_node_orientations[node_index];
		struct real_orientation const *original= &original_node_orientations[node_index];

		target->scale= original->scale*inverse_fraction+target->scale*fraction;
		quaternions_interpolate_and_normalize(&original->rotation, &target->rotation, fraction, &target->rotation);
		target->translation.x= original->translation.x*inverse_fraction+target->translation.x*fraction;
		target->translation.y= original->translation.y*inverse_fraction+target->translation.y*fraction;
		target->translation.z= original->translation.z*inverse_fraction+target->translation.z*fraction;
	}

	return;
}

void first_person_weapon_render_update(
	void)
{
	/* port: a feed's (spartan_link_posed_unit): its teammate's slot, posed
	at the feed's camera, not through a zoom, as its player sees none then */
	if (render.local_player_index==NONE)
	{
		long posed_unit_index= spartan_link_posed_unit();
		short feed_index= first_person_weapon_feed_from_unit_index(posed_unit_index);

		if (posed_unit_index!=NONE && feed_index!=NONE)
		{
			struct first_person_weapon *first_person_weapon= first_person_weapon_get(feed_index);

			first_person_weapon_set_visibility(feed_index, first_person_weapon->weapon_index!=NONE &&
				unit_get(posed_unit_index)->unit.current_zoom_level==NONE);
			if (first_person_weapon->visible)
			{
				first_person_weapon_build_feed_node_matrices(feed_index);
			}
		}
	}
	if (render.local_player_index!=NONE)
	{
		struct first_person_weapon *first_person_weapon= first_person_weapon_get(render.local_player_index);

		if (first_person_weapon->unit_index!=NONE &&
			first_person_weapon->weapon_index!=NONE)
		{
			boolean visible= first_person_weapon_port_first_person(render.local_player_index) &&
				(first_person_weapon_port_zoom_level(render.local_player_index)==NONE
#ifdef HALO_VR
				/* port: the VR mode's eyes are not magnified as the game zooms (a
				raised scope magnifies its own view: port/linux/game/vr_scope.c),
				so the weapon stays in the hand */
				|| vr_render_eye_pass()
#endif
				);
#ifdef HALO_VR
			/* port: the VR mode's hands on a vehicle's handlebars, from a
			seat whose camera is the game's following the vehicle (the
			Ghost's: port/linux/game/vr_vehicle.c), without the weapon */
			if (render.local_player_index==0 && vr_render_handlebar_hands())
				visible= TRUE;
#endif

			first_person_weapon_set_visibility(render.local_player_index, visible);
			if (first_person_weapon->visible)
			{
				first_person_weapon_build_node_matrices(render.local_player_index);
			}
		}
	}

	return;
}

short first_person_weapon_get_marker_by_name_render(
	long weapon_index,
	char const *name,
	struct object_marker *markers,
	short maximum_marker_count)
{
	if (render.local_player_index==first_person_weapon_index_from_weapon_index(weapon_index))
	{
		return first_person_weapon_get_marker_by_name(
			weapon_index,
			name,
			markers,
			maximum_marker_count);
	}

	return 0;
}

boolean first_person_weapon_center_flashlight(
	long unit_index,
	real_point3d *position,
	real_vector3d *forward,
	real_vector3d *up)
{
	short local_player_index= first_person_weapon_index_from_unit_index(unit_index);
	boolean centered= FALSE; /* port: returned */

	if (local_player_index!=NONE)
	{
		struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);

		if (first_person_weapon->visible)
		{
			struct object_marker marker;

			if (first_person_weapon_get_marker_by_name(
				first_person_weapon->weapon_index,
				"flashlight",
				&marker,
				1)>0)
			{
				position->x= marker.matrix.position.x - marker.matrix.forward.i*0.5f;
				position->y= marker.matrix.position.y - marker.matrix.forward.j*0.5f;
				position->z= marker.matrix.position.z - marker.matrix.forward.k*0.5f;
				*forward= marker.matrix.forward;
				*up= marker.matrix.up;
				centered= TRUE;
			}
		}
	}

	return centered;
}

/* port: the enhanced flashlight's lamp (port/linux/game/dynamic_lights.c,
lt_lights.c): where its light comes from and its shadows are cast from;
FALSE where the unit's first-person weapon is not drawn (the view's frame
is its). The game shines it from the view's own axis, behind the eye (its
gel's projection, first_person_weapon_center_flashlight, which still aims
the beam at the crosshair), from which no shadow is ever seen beside what
casts it. The lamp is the helmet light: the unit's own flashlight's marker
on its body (object_port_flashlight_marker: where the third-person view and
the other players see it), as it stands off the head marker in the head's
looking frame, set off the eye by as much in the view's frame, so it turns
and crouches with the view. Where the unit's model has no such marker (or
its marker is not on the head: more than LAMP_HEAD_REACH from it), at the
weapon in hand's barrel (its primary trigger marker, else its flashlight
marker) brought back to the eye's depth, below and beside the view's axis */
#define LAMP_HEAD_REACH 0.3f
/* (the lamp set out from the eye by at least this much to the marker's side
and above it: the helmet's own lamp, a few centimeters off the eye, hid
every shadow it cast behind what cast it (a grunt in the beam cast none
the player could see); out here a character's shadow falls beside it on the
floor and the walls, the beam still aimed at the crosshair) */
#define LAMP_SHADOW_SIDE 0.2f
#define LAMP_SHADOW_ABOVE 0.24f
/* (how far short of a surface about the head the lamp stays) */
#define LAMP_WALL_MARGIN 0.02f

static boolean first_person_weapon_helmet_lamp(
	long unit_index,
	struct first_person_weapon const *first_person_weapon,
	real_point3d *position)
{
	struct unit_datum *unit= unit_get(unit_index);
	char const *marker_name= object_port_flashlight_marker(unit_index);
	struct object_marker head, lamp;
	real_vector3d look, up, left, view_up, view_left, offset;
	real_vector3d const world_up= {0.0f, 0.0f, 1.0f};
	real ahead, side, above;
	static boolean said= FALSE;

	if (!marker_name || !marker_name[0] ||
		object_get_marker_by_name(unit_index, "head", &head, 1)<1 ||
		object_get_marker_by_name(unit_index, marker_name, &lamp, 1)<1)
	{
		return FALSE;
	}
	vector_from_points3d(&head.matrix.position, &lamp.matrix.position, &offset);
	if (magnitude_squared3d(&offset)>LAMP_HEAD_REACH*LAMP_HEAD_REACH)
		return FALSE;
	/* (the head's looking frame: its look, the world's up made square to it) */
	look= unit->unit.looking_vector;
	if (normalize3d(&look)==0.0f || look.k>0.999f || look.k<-0.999f)
		return FALSE;
	up= world_up;
	scale_vector3d(&look, dot_product3d(&up, &look), &offset);
	up.i-= offset.i; up.j-= offset.j; up.k-= offset.k;
	normalize3d(&up);
	cross_product3d(&up, &look, &left);
	vector_from_points3d(&head.matrix.position, &lamp.matrix.position, &offset);
	ahead= dot_product3d(&offset, &look);
	side= dot_product3d(&offset, &left);
	above= dot_product3d(&offset, &up);
	if ((side<0.0f ? -side : side)<LAMP_SHADOW_SIDE)
		side= side<0.0f ? -LAMP_SHADOW_SIDE : LAMP_SHADOW_SIDE;
	if (above<LAMP_SHADOW_ABOVE)
		above= LAMP_SHADOW_ABOVE;
	/* (the view's frame alike) */
	view_up= world_up;
	scale_vector3d(&first_person_weapon->render_forward, dot_product3d(&view_up, &first_person_weapon->render_forward),
		&offset);
	view_up.i-= offset.i; view_up.j-= offset.j; view_up.k-= offset.k;
	if (normalize3d(&view_up)==0.0f)
		return FALSE;
	cross_product3d(&view_up, &first_person_weapon->render_forward, &view_left);
	position->x= first_person_weapon->render_position.x + ahead * first_person_weapon->render_forward.i +
		side * view_left.i + above * view_up.i;
	position->y= first_person_weapon->render_position.y + ahead * first_person_weapon->render_forward.j +
		side * view_left.j + above * view_up.j;
	position->z= first_person_weapon->render_position.z + ahead * first_person_weapon->render_forward.k +
		side * view_left.k + above * view_up.k;
	/* (never inside what is about the head: a low ceiling, a vent's sides,
	the wall beside it; the lamp drawn back along its way out from the eye
	short of anything there. Read only, no game state touched) */
	{
		struct collision_result collision;
		real_vector3d out;

		vector_from_points3d(&first_person_weapon->render_position, position, &out);
		if (collision_test_vector(FLAG(_collision_test_front_facing_surfaces_bit) |
				FLAG(_collision_test_back_facing_surfaces_bit) | FLAG(_collision_test_structure_bit) |
				FLAG(_collision_test_objects_bit) | _collision_test_objects_sight_blocking_flags,
				&first_person_weapon->render_position, &out, unit_index, &collision))
		{
			real length= magnitude3d(&out);
			real keep= length>0.0f ? collision.t - LAMP_WALL_MARGIN / length : 0.0f;

			keep= keep<0.0f ? 0.0f : keep;
			position->x= first_person_weapon->render_position.x + out.i * keep;
			position->y= first_person_weapon->render_position.y + out.j * keep;
			position->z= first_person_weapon->render_position.z + out.k * keep;
		}
	}
	if (!said)
	{
		void platform_log(char const *format, ...);

		said= TRUE;
		platform_log("flashlight: its lamp by the helmet's marker \"%s\", %.3f ahead of the eye, %.3f to its left, %.3f above",
			marker_name, ahead, side, above);
	}
	return TRUE;
}

boolean first_person_weapon_flashlight_lamp(
	long unit_index,
	real_point3d *position)
{
	short local_player_index= first_person_weapon_index_from_unit_index(unit_index);
	struct object_marker marker;
	struct first_person_weapon *first_person_weapon;
	real ahead;

	if (local_player_index==NONE)
		return FALSE;
	first_person_weapon= first_person_weapon_get(local_player_index);
	if (!first_person_weapon->visible)
		return FALSE;
	if (first_person_weapon_helmet_lamp(unit_index, first_person_weapon, position))
		return TRUE;
	if (first_person_weapon_get_marker_by_name(first_person_weapon->weapon_index, "primary trigger", &marker, 1)<1 &&
		first_person_weapon_get_marker_by_name(first_person_weapon->weapon_index, "flashlight", &marker, 1)<1)
	{
		return FALSE;
	}
	/* (along the view's axis, the eye's depth) */
	ahead= (marker.matrix.position.x - first_person_weapon->render_position.x) * first_person_weapon->render_forward.i +
		(marker.matrix.position.y - first_person_weapon->render_position.y) * first_person_weapon->render_forward.j +
		(marker.matrix.position.z - first_person_weapon->render_position.z) * first_person_weapon->render_forward.k;
	position->x= marker.matrix.position.x - ahead * first_person_weapon->render_forward.i;
	position->y= marker.matrix.position.y - ahead * first_person_weapon->render_forward.j;
	position->z= marker.matrix.position.z - ahead * first_person_weapon->render_forward.k;
	return TRUE;
}

boolean first_person_weapon_adjust_light(
	long weapon_index,
	char const *marker_name,
	real_point3d *position,
	real_vector3d *forward,
	real_vector3d *up)
{
	struct weapon_datum *weapon= weapon_get(weapon_index);
	struct unit_datum *unit= unit_get(weapon->object.parent_object_index);
	long player_index= unit->unit.player_index;
	boolean adjusted= FALSE;

	if (player_index!=NONE)
	{
		struct player_datum *player= player_get(player_index);
		short local_player_index= player->local_player_index;
		struct object_marker marker;

		if (local_player_index!=NONE &&
			local_player_index==render.local_player_index &&
			first_person_weapon_get(local_player_index)->visible &&
			first_person_weapon_get_marker_by_name(weapon_index, marker_name, &marker, 1)>0)
		{
			*position= marker.matrix.position;
			*forward= marker.matrix.forward;
			*up= marker.matrix.up;
			adjusted= TRUE;
		}
	}

	return adjusted;
}

void first_person_weapon_message_from_unit(
	long unit_index,
	short message_type)
{
	short local_player_index= first_person_weapon_index_from_unit_index(unit_index);

	first_person_weapon_message(local_player_index, message_type);
	/* port: and the feeds' slots of the unit (first_person_weapon_feeds) */
	first_person_weapon_feeds_message(unit_index, NONE, message_type);
	if (local_player_index==NONE)
	{
		struct unit_datum *unit= unit_get(unit_index);

		/* port: the weapon in hand's object (not its slot's number, which
		played some other object's sound) */
		if (unit->unit.current_weapon_index>=0 &&
			unit->unit.current_weapon_index<MAXIMUM_WEAPONS_PER_UNIT)
		{
			weapon_play_first_person_weapon_sound(
				unit->unit.weapon_object_indices[unit->unit.current_weapon_index],
				message_type);
		}
	}

	return;
}

void first_person_weapon_message_from_weapon(
	long weapon_index,
	short message_type)
{
	short local_player_index= first_person_weapon_index_from_weapon_index(weapon_index);

	first_person_weapon_message(local_player_index, message_type);
	/* port: and the feeds' slots of the unit holding it (first_person_weapon_feeds) */
	first_person_weapon_feeds_message(NONE, weapon_index, message_type);
	if (local_player_index==NONE)
	{
		weapon_play_first_person_weapon_sound(weapon_index, message_type);
	}

	return;
}

struct real_matrix4x3 *first_person_weapon_get_node_matrix(
	short local_player_index,
	short node_index)
{
	struct first_person_weapon *first_person_weapon;
	struct weapon_datum *weapon;
	struct weapon_definition *weapon_definition;
	struct animation_graph *animation_graph;

	match_assert(
		"c:\\halo\\SOURCE\\interface\\first_person_weapons.c",
		1433,
		local_player_index>=0 && local_player_index<MAXIMUM_NUMBER_OF_LOCAL_PLAYERS);
	first_person_weapon = &first_person_weapons[local_player_index];
	/* port: the last matrices built when the weapon is gone (an effect or
	particle on it asking before first_person_weapon_forget_weapon stopped
	them was a NULL weapon, and a crash) */
	weapon = first_person_weapon->weapon_index!=NONE ? weapon_try_and_get(first_person_weapon->weapon_index) : NULL;
	if (!weapon)
	{
		return &first_person_weapon->node_matrices[
			node_index>=0 && node_index<MAXIMUM_NODES_PER_ANIMATION ? node_index : 0];
	}
	weapon_definition = weapon_definition_get(weapon->definition_index);
	animation_graph = animation_graph_definition_get(
		weapon_definition->weapon.interface_definition.first_person_animations.index);
	match_assert(
		"c:\\halo\\SOURCE\\interface\\first_person_weapons.c",
		718,
		node_index>=0 && node_index<animation_graph->nodes.count);

	return &first_person_weapon->node_matrices[node_index];
}

/* port: the pose a state changed in first_person_weapon_update blends from
(first_person_weapon_blends): the frames' at the end of the tick before,
drawn from the newest step, the state before the update at a phase of 1 */
static void first_person_weapon_blend_update_begin(
	short local_player_index)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);
	struct first_person_weapon_blend *blend= &first_person_weapon_blends[local_player_index];

	blend->update_phase= 1.0f;
	blend->update_pose_weapon_index= NONE;
	if (blend->drawn_phase>=0.0f &&
		first_person_weapon->unit_index!=NONE &&
		first_person_weapon->weapon_index!=NONE &&
		weapon_try_and_get(first_person_weapon->weapon_index) &&
		first_person_weapon->state_animation.index!=NONE)
	{
		first_person_weapon_pose(local_player_index, 1.0f, blend->update_pose);
		blend->update_pose_weapon_index= first_person_weapon->weapon_index;
	}

	return;
}

void first_person_weapons_update(
	void)
{
	short local_player_index;

	for (local_player_index=0; local_player_index<MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		long player_index= local_player_get_player_index(local_player_index);

		if (player_index!=NONE)
		{
			struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);
			/* port: or, dead, the teammate whose eyes it looks out of */
			long unit_index= dead_spectate_first_person_weapon_unit(local_player_index,
				player_get(player_index)->unit_index);

			first_person_weapon_blend_update_begin(local_player_index);
			if (first_person_weapon->unit_index!=unit_index)
			{
				first_person_weapon_new_unit(local_player_index, unit_index);
			}
			if (first_person_weapon->weapon_index==NONE)
			{
				first_person_weapon_switch_weapons(local_player_index);
			}
			first_person_weapon_update(local_player_index);
			first_person_weapon_blends[local_player_index].update_phase= -1.0f;
		}
		else
		{
			/* port: drain any queued inspect edge when this local slot has no player */
			halo_weapon_inspect_consume(local_player_index);
			first_person_weapon_inspect_active[local_player_index]= FALSE;
		}
	}
	/* port: and the Spartan link's feeds' (first_person_weapon_feeds) */
	first_person_weapon_feeds_update();
	/* port: when the animations advanced: a frame drawn from the newest step
	samples them where they are at its time (port/linux/game/render_interpolation.c) */
	render_interpolation_first_person_updated();

	return;
}

#ifdef HALO_VR
/* the VR mode's hands (port/linux/game/vr_hands.c): the first-person
animation graph of the local player's weapon in hand, or NONE */
long first_person_weapon_vr_graph(
	short local_player_index)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);
	struct weapon_datum *weapon;

	if (first_person_weapon->weapon_index==NONE ||
		!(weapon= weapon_try_and_get(first_person_weapon->weapon_index)))
	{
		return NONE;
	}

	return weapon_definition_get(weapon->definition_index)->weapon.interface_definition.first_person_animations.index;
}

/* its idle pose: the idle animation's first frame about a camera at the
origin looking along x, z up (node_matrices), and which models draw each
node (node_models: 1 the weapon's, 2 the arms'); the graph's node count, or
0 */
short first_person_weapon_vr_idle_pose(
	short local_player_index,
	struct real_matrix4x3 *node_matrices,
	byte *node_models)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);
	long animation_graph_index= first_person_weapon_vr_graph(local_player_index);
	struct weapon_definition *weapon_definition;
	struct animation_graph *animation_graph;
	struct animation_graph_first_person_weapon_animations *first_person_weapon_animations;
	struct game_globals_first_person_interface *first_person_interface;
	real_orientation node_orientations[MAXIMUM_NODES_PER_ANIMATION];
	short idle_animation_index;
	short node_index;

	if (animation_graph_index==NONE)
	{
		return 0;
	}
	weapon_definition= weapon_definition_get(weapon_get(first_person_weapon->weapon_index)->definition_index);
	animation_graph= animation_graph_definition_get(animation_graph_index);
	if (!animation_graph->first_person_weapon_animations.count ||
		animation_graph->nodes.count<=0 ||
		animation_graph->nodes.count>MAXIMUM_NODES_PER_ANIMATION)
	{
		return 0;
	}
	first_person_weapon_animations= TAG_BLOCK_GET_ELEMENT(
		&animation_graph->first_person_weapon_animations,
		0,
		struct animation_graph_first_person_weapon_animations);
	idle_animation_index= VALID_INDEX(
		_first_person_weapon_animation_idle,
		first_person_weapon_animations->animations.count) ?
		animation_graph_animation_index_get(
			&first_person_weapon_animations->animations)
				[_first_person_weapon_animation_idle].animation_index :
		(short)NONE;
	if (idle_animation_index==NONE)
	{
		return 0;
	}
	animation_get_node_orientations(
		NULL,
		TAG_BLOCK_GET_ELEMENT(&animation_graph->animations, idle_animation_index, struct animation),
		0,
		node_orientations);
	animation_graph_node_matrices_from_orientations(
		animation_graph_index,
		node_matrices,
		node_orientations,
		global_origin3d,
		global_forward3d,
		global_up3d);

	csmemset(node_models, 0, MAXIMUM_NODES_PER_ANIMATION);
	if (first_person_weapon->weapon_node_remapping_table_valid &&
		weapon_definition->weapon.interface_definition.first_person_model.index!=NONE)
	{
		struct model *model= model_definition_get(weapon_definition->weapon.interface_definition.first_person_model.index);

		for (node_index= 0; node_index<model->nodes.count; node_index++)
		{
			short graph_node_index= first_person_weapon->weapon_node_remapping_table[node_index];

			if (graph_node_index>=0 && graph_node_index<MAXIMUM_NODES_PER_ANIMATION)
			{
				node_models[graph_node_index]|= 1;
			}
		}
	}
	first_person_interface= TAG_BLOCK_GET_ELEMENT(
		&scenario_get_game_globals()->first_person_interface,
		0,
		struct game_globals_first_person_interface);
	if (first_person_weapon->hands_node_remapping_table_valid &&
		first_person_interface && first_person_interface->hands.index!=NONE)
	{
		struct model *hands_model= model_definition_get(first_person_interface->hands.index);

		for (node_index= 0; node_index<hands_model->nodes.count; node_index++)
		{
			short graph_node_index= first_person_weapon->hands_node_remapping_table[node_index];

			if (graph_node_index>=0 && graph_node_index<MAXIMUM_NODES_PER_ANIMATION)
			{
				node_models[graph_node_index]|= 2;
			}
		}
	}

	return (short)animation_graph->nodes.count;
}
#endif

/* ---------- private code */

static void first_person_weapon_set_visibility(
	short local_player_index,
	boolean visible)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);

	/* port: a dead player's slot showing a teammate's weapon (dead_spectate.c),
	or a feed's, moves none of the weapon's effects to it: they are the game
	state's, and stay as they are without the spectating */
	if (visible!=first_person_weapon->visible &&
		(FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index) || dead_spectate_eyes_unit(local_player_index)!=NONE))
	{
		/* port: (a feed's, in debug.spartan_link_log: hidden as its teammate
		zooms) */
		if (FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index))
		{
			spartan_link_feed_state_log(first_person_weapon->unit_index, visible ? "shown" : "hidden", 0.0f);
		}
		first_person_weapon->visible= visible;
	}
	else if (visible!=first_person_weapon->visible)
	{
		if (visible)
		{
			match_assert(
				"c:\\halo\\SOURCE\\interface\\first_person_weapons.c",
				1555,
				first_person_weapon->weapon_index!=NONE);
			effects_start_on_first_person_weapon(local_player_index, first_person_weapon->weapon_index);
		}
		else
		{
			effects_stop_on_first_person_weapon(local_player_index);
			particles_stop_on_first_person_weapon(local_player_index);
		}
		first_person_weapon->visible= visible;
	}

	return;
}

/* port: the weapon dropped or deleted: hidden first, which stops the effects
and particles that follow it in first person (they asked for the weapon's
nodes, and found none, until the next update switched weapons; the
renderer shows the next weapon again) */
static void first_person_weapon_forget_weapon(
	short local_player_index)
{
	if (!FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index))
	{
		first_person_weapon_inspect_active[local_player_index]= FALSE;
	}
	first_person_weapon_set_visibility(local_player_index, FALSE);
	first_person_weapon_get(local_player_index)->weapon_index= NONE;

	return;
}

/* port: MCC equipment replacement invalidates the cached weapon before deletion. */
#include "mcc_first_person.inl" /* port: port/linux/game/mcc_first_person.inl */

static void first_person_weapon_predict(
	short local_player_index)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);

	/* port: not a feed's: its loads (the texture cache's, reading the clock)
	would be the tick's, which the link's being open must not change; the
	feed's drawing loads what it draws, as every other object's does */
	if (first_person_weapon->weapon_index!=NONE && !FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index))
	{
		struct weapon_datum *weapon= weapon_get(first_person_weapon->weapon_index);
		struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);

		predicted_resources_precache(&weapon_definition->weapon.predicted_resources);
	}
	first_person_weapon->ticks_until_predict= TICKS_PER_SECOND;

	return;
}

static void first_person_weapon_start_interpolation(
	short local_player_index,
	short frame_count)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);
	struct weapon_datum *weapon= weapon_get(first_person_weapon->weapon_index);
	struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);
	struct animation_graph *animation_graph= animation_graph_definition_get(
		weapon_definition->weapon.interface_definition.first_person_animations.index);
	struct first_person_weapon_blend *blend= &first_person_weapon_blends[local_player_index];
	/* port: the pose the blend starts from: the last frame drawn, as the
	original; drawn from the newest step, the pose at the time of the change
	(first_person_weapon_blends): in the update, its start's; otherwise (a
	sub-step's shot, a message before the update) at the step's time */
	real_orientation const *original_node_orientations= first_person_weapon->node_orientations;
	real_orientation step_node_orientations[MAXIMUM_NODES_PER_ANIMATION];
	real phase= -1.0f;

	if (blend->drawn_phase>=0.0f)
	{
		if (blend->update_phase>=0.0f)
		{
			if (blend->update_pose_weapon_index==first_person_weapon->weapon_index)
			{
				original_node_orientations= blend->update_pose;
				phase= blend->update_phase;
			}
		}
		else if (first_person_weapon->state_animation.index!=NONE)
		{
			phase= render_interpolation_first_person_step_phase();
			first_person_weapon_pose(local_player_index, phase, step_node_orientations);
			original_node_orientations= step_node_orientations;
		}
	}

	/* port: no more nodes than the weapon's orientations hold (a map's count) */
	csmemcpy(
		first_person_weapon->original_node_orientations,
		original_node_orientations,
		PIN(animation_graph->nodes.count, 0, MAXIMUM_NODES_PER_ANIMATION)*sizeof(real_orientation));
	if (frame_count>=first_person_weapon->interpolation_frame_count-
		first_person_weapon->interpolation_frame_index)
	{
		first_person_weapon->interpolation_frame_index= 0;
		first_person_weapon->interpolation_frame_count= frame_count;
	}
	blend->frame_count= phase>=0.0f ? first_person_weapon->interpolation_frame_count : 0;
	blend->start= (real)first_person_weapon->interpolation_frame_index+phase;

	return;
}

static void first_person_weapon_set_state(
	short local_player_index,
	short new_state,
	boolean reset_sounds)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);

	if (first_person_weapon->weapon_index!=NONE)
	{
		struct weapon_datum *weapon= weapon_get(first_person_weapon->weapon_index);

		if (TEST_FLAG(weapon->weapon.flags, _weapon_overheated_bit))
		{
			switch (new_state)
			{
				case _first_person_weapon_state_ready:
					new_state= _first_person_weapon_state_overheating_again;
					break;

				case _first_person_weapon_state_throw_grenade:
					new_state= _first_person_weapon_state_throw_grenade_overheated;
					break;
			}
		}
	}

	switch (new_state)
	{
		case _first_person_weapon_state_ready:
			if (first_person_weapon->state==_first_person_weapon_state_ready)
			{
				new_state= NONE;
			}
			break;

		case _first_person_weapon_state_light_off:
		case _first_person_weapon_state_light_on:
			if (first_person_weapon->state!=_first_person_weapon_state_idle &&
				first_person_weapon->state!=_first_person_weapon_state_posing)
			{
				new_state= NONE;
			}
			break;

		case _first_person_weapon_state_primary_fire:
		case _first_person_weapon_state_secondary_fire:
		case _first_person_weapon_state_primary_misfire:
		case _first_person_weapon_state_secondary_misfire:
			if (first_person_weapon->state!=_first_person_weapon_state_idle &&
				first_person_weapon->state!=_first_person_weapon_state_posing &&
				first_person_weapon->state!=_first_person_weapon_state_primary_fire &&
				first_person_weapon->state!=_first_person_weapon_state_charged &&
				first_person_weapon->state!=_first_person_weapon_state_shotgun_enter_reload &&
				first_person_weapon->state!=_first_person_weapon_state_overheated_exit &&
				first_person_weapon->state!=_first_person_weapon_state_shotgun_exit_reload_empty &&
				first_person_weapon->state!=_first_person_weapon_state_shotgun_exit_reload_full &&
				first_person_weapon->state!=_first_person_weapon_state_reload_while_empty &&
				first_person_weapon->state!=_first_person_weapon_state_reload_while_full)
			{
				new_state= NONE;
			}
			break;
	}

	if (new_state!=NONE && first_person_weapon->weapon_index!=NONE)
	{
		struct weapon_datum *weapon= weapon_get(first_person_weapon->weapon_index);
		struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);
		short animation_type;
		short interpolation_frame_count;

		if (weapon_definition->weapon.weapon_type==_weapon_type_plasma_pistol &&
			new_state==_first_person_weapon_state_overheated &&
			!TEST_FLAG(weapon->weapon.flags, _weapon_overheated_bit))
		{
			new_state= _first_person_weapon_state_idle;
		}
		animation_type= (short)first_person_animation_type_from_weapon_state(new_state);
		if (weapon_definition->weapon.weapon_type==_weapon_type_shotgun &&
			first_person_weapon->state==_first_person_weapon_state_shotgun_exit_reload_empty)
		{
			interpolation_frame_count= 0;
		}
		else
		{
			switch (new_state)
			{
				case _first_person_weapon_state_overheated:
				case _first_person_weapon_state_melee:
				case _first_person_weapon_state_ready:
					interpolation_frame_count= 0;
					break;

				case _first_person_weapon_state_primary_fire:
				case _first_person_weapon_state_secondary_fire:
				case _first_person_weapon_state_primary_misfire:
				case _first_person_weapon_state_secondary_misfire:
					interpolation_frame_count= 3;
					break;

				case _first_person_weapon_state_idle:
					/* port: crisp CS2-style cancel out of manual inspect */
					if (!FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index) &&
						first_person_weapon->state==_first_person_weapon_state_posing &&
						first_person_weapon_inspect_active[local_player_index])
					{
						interpolation_frame_count= 3;
					}
					else
					{
						interpolation_frame_count= 6;
					}
					break;

				default:
					interpolation_frame_count= 6;
					break;
			}
		}

		if (first_person_weapon->unit_index!=NONE &&
			first_person_weapon->weapon_index!=NONE)
		{
			struct weapon_datum *weapon= weapon_get(first_person_weapon->weapon_index);
			struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);
			struct animation_graph *animation_graph= animation_graph_definition_get(
				weapon_definition->weapon.interface_definition.first_person_animations.index);

			if (animation_graph->first_person_weapon_animations.count)
			{
				struct animation_graph_first_person_weapon_animations *first_person_weapon_animations=
					TAG_BLOCK_GET_ELEMENT(
						&animation_graph->first_person_weapon_animations,
						0,
						struct animation_graph_first_person_weapon_animations);

				if (first_person_weapon_animations &&
					animation_type>=0 &&
					animation_type<first_person_weapon_animations->animations.count)
				{
					short animation_index= animation_graph_animation_index_get(
						&first_person_weapon_animations->animations)[animation_type].animation_index;

					if (animation_index!=NONE)
					{
						if (reset_sounds &&
							first_person_weapon->current_sound_index!=NONE &&
							first_person_weapon->current_sound_state!=_first_person_weapon_state_overheating)
						{
							/* port: the sound manager's index (above) */
							sound_stop_impulse(first_person_weapon_sound_indices[local_player_index]);
							first_person_weapon_sound_indices[local_player_index]= NONE;
							first_person_weapon->current_sound_index= NONE;
							first_person_weapon->current_sound_state= NONE;
						}
						if (interpolation_frame_count>0)
						{
							first_person_weapon_start_interpolation(
								local_player_index,
								interpolation_frame_count);
						}
						first_person_weapon->state= new_state;
						first_person_weapon->state_animation.index= animation_index;
						first_person_weapon->state_animation.frame_index= 0;
						if (!FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index) &&
							new_state!=_first_person_weapon_state_posing)
						{
							first_person_weapon_inspect_active[local_player_index]= FALSE;
						}
						/* port: (a feed's, in debug.spartan_link_log) */
						if (FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index))
						{
							spartan_link_feed_state_log(first_person_weapon->unit_index,
								first_person_weapon_state_names[new_state], first_person_weapon->firing_push_back_velocity);
						}
					}
				}
			}
		}
	}

	return;
}

/* port: the overlays' springs (first_person_weapon_update's position, turning
and firing push back, a step a tick) as a frame drawn from the newest step
has them, a phase of a tick (0 to 1, render_interpolation_first_person_phase)
past their last step. The sways of the position (the unit's throttle:
strafing, walking) and of the turning go toward targets the next step reads:
each is drawn between where it was before its last step (before) and where
that left it, a step behind, as the frames between the ticks draw the rest
of the world. The push back's target stays at rest: it is drawn on the way
to where its next step takes it, and a shot's kick at once. (Moved on by
their velocity alone, they left out the step's change of it: while the sway
sped up or slowed down, as it does all the way through a strafe one way and
the other, the gun jumped at every tick.) Drawing only: the game state is
not changed */
static void first_person_weapon_springs_at(
	struct first_person_weapon const *first_person_weapon,
	struct first_person_weapon_sways const *before,
	real phase,
	real_vector2d *position,
	real_vector2d *turning,
	real *firing_push_back)
{
	real next_firing_push_back= first_person_weapon->firing_push_back;
	real next_firing_push_back_velocity= first_person_weapon->firing_push_back_velocity;

	position->i= before->position.i+(first_person_weapon->position.i-before->position.i)*phase;
	position->j= before->position.j+(first_person_weapon->position.j-before->position.j)*phase;
	turning->i= before->turning.i+(first_person_weapon->turning.i-before->turning.i)*phase;
	turning->j= before->turning.j+(first_person_weapon->turning.j-before->turning.j)*phase;
	accelerate_to_position(
		&next_firing_push_back,
		&next_firing_push_back_velocity,
		0.0f,
		FIRST_PERSON_WEAPON_FIRING_PUSH_BACK_ACCELERATION,
		FIRST_PERSON_WEAPON_FIRING_PUSH_BACK_SPEED,
		0.0f,
		1.0f,
		FALSE);
	*firing_push_back= first_person_weapon->firing_push_back+
		(next_firing_push_back-first_person_weapon->firing_push_back)*phase;

	return;
}

/* port: the weapon's orientations are the animation graph's nodes (64 at
most, the weapon's arrays): an animation of more nodes than the graph has,
or than the arrays hold (the map's counts), is not applied, said once. Every
retail first-person animation has the graph's count (up to 54). That is not
the first-person model's count (up to 17, the weapon without the hands),
which every retail animation is above. */
static boolean first_person_weapon_animation_fits(
	struct animation_graph const *animation_graph,
	struct animation const *animation)
{
	static boolean too_many_nodes_reported = FALSE;

	if (animation->node_count>=0 &&
		animation->node_count<=animation_graph->nodes.count &&
		animation->node_count<=MAXIMUM_NODES_PER_ANIMATION)
	{
		return TRUE;
	}

	if (!too_many_nodes_reported)
	{
		too_many_nodes_reported= TRUE;
		error(
			_error_silent,
			"first person animation %.32s of %d nodes (the graph has %d) not applied",
			animation->name,
			animation->node_count,
			animation_graph->nodes.count);
	}

	return FALSE;
}

/* port: how far a state's blend is at a frame drawn from the newest step at
a phase (0 to 1, first_person_weapon_blends) */
static real first_person_weapon_blend_fraction(
	short local_player_index,
	real phase)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);
	struct first_person_weapon_blend const *blend= &first_person_weapon_blends[local_player_index];
	real clock= (real)first_person_weapon->interpolation_frame_index+phase;
	real end= (real)first_person_weapon->interpolation_frame_count;
	real start= 0.0f;
	real fraction;

	/* (a blend started while the frames were drawn between the ticks, or one
	of a game state loaded since: from the index's start) */
	if (blend->frame_count==first_person_weapon->interpolation_frame_count &&
		blend->start<end)
	{
		start= blend->start;
	}
	fraction= (clock-start)/(end-start);

	return PIN(fraction, 0.0f, 1.0f);
}

/* port: the weapon's pose (its nodes' orientations: the state's animation,
the overlays, the blend from the state before) at a phase of a tick past the
animations' last advance (render_interpolation_first_person_phase: -1 for a
view drawn between the ticks, as the original), into node_orientations. What
first_person_weapon_build_node_matrices draws, and, at the phase a state
changes, the pose its blend starts from (first_person_weapon_start_interpolation).
Drawing only: the game state is not changed */
static void first_person_weapon_pose(
	short local_player_index,
	real phase,
	real_orientation *node_orientations)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);
	struct weapon_datum *weapon= weapon_get(first_person_weapon->weapon_index);
	struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);
	struct model *model= model_definition_get(
		weapon_definition->weapon.interface_definition.first_person_model.index);
	struct animation_graph *animation_graph= animation_graph_definition_get(
		weapon_definition->weapon.interface_definition.first_person_animations.index);

	if (animation_graph->first_person_weapon_animations.count)
	{
		struct animation_graph_first_person_weapon_animations *first_person_weapon_animations=
			TAG_BLOCK_GET_ELEMENT(
				&animation_graph->first_person_weapon_animations,
				0,
				struct animation_graph_first_person_weapon_animations);

		if (first_person_weapon_animations)
		{
			short firing_animation_index;
			short overlay_animation_index;
			/* port: the overlays' springs (position, turning, firing push
			back) at that time (first_person_weapon_springs_at) */
			real_vector2d position= first_person_weapon->position;
			real_vector2d turning= first_person_weapon->turning;
			real firing_push_back= first_person_weapon->firing_push_back;

			/* port: (at a phase of 0 too: where they were before their step,
			not where it took them) */
			if (phase>=0.0f)
			{
				first_person_weapon_springs_at(
					first_person_weapon,
					&first_person_weapon_sways_before[local_player_index],
					phase,
					&position,
					&turning,
					&firing_push_back);
			}

			if (first_person_weapon->state_animation.index!=NONE)
			{
				struct animation *state_animation= TAG_BLOCK_GET_ELEMENT(
					&animation_graph->animations,
					first_person_weapon->state_animation.index,
					struct animation);

				animation_get_node_orientations(
					NULL,
					state_animation,
					first_person_weapon->state_animation.frame_index,
					node_orientations);
				/* port: a PAL map's animation, slowed to the NTSC maps' pace,
				between the frame it is on and the next: held on the frame, it
				stood still for that tick, and a reload moved in fits and starts
				(port/linux/game/pal_tags.c) */
				{
					real fraction= pal_tags_first_person_fraction(
						local_player_index,
						weapon_definition->weapon.interface_definition.first_person_animations.index,
						first_person_weapon->state_animation.index,
						first_person_weapon->state_animation.frame_index);
					short next_frame_index= (short)(first_person_weapon->state_animation.frame_index+1);

					/* port: ... and the player's own view drawn from the newest
					step, at the frame's time (phase, above) */
					if (fraction<=0.0f && phase>0.0f)
					{
						fraction= phase;
					}
					/* port: past a looping animation's last frame, the frame it
					loops back to (animation_update_internal): held on the last
					frame, the loop stood still for that tick and then jumped */
					if (next_frame_index>=state_animation->frame_count &&
						state_animation->private_loop_frame_index>0)
					{
						next_frame_index= MIN(state_animation->private_loop_frame_index, state_animation->frame_count-1);
					}
					if (fraction>0.0f &&
						next_frame_index<state_animation->frame_count &&
						next_frame_index!=first_person_weapon->state_animation.frame_index)
					{
						real_orientation next_node_orientations[MAXIMUM_NODES_PER_ANIMATION];
						short node_index;

						animation_get_node_orientations(
							NULL,
							state_animation,
							next_frame_index,
							next_node_orientations);
						/* port: no more nodes than the orientations hold (a
						map's count) */
						for (node_index= 0; node_index<MIN(state_animation->node_count, MAXIMUM_NODES_PER_ANIMATION); node_index++)
						{
							orientations_interpolate(
								&node_orientations[node_index],
								&next_node_orientations[node_index],
								fraction,
								&node_orientations[node_index]);
						}
					}
				}
			}
			else
			{
				match_vassert(
					"c:\\halo\\SOURCE\\interface\\first_person_weapons.c",
					1294,
					FALSE,
					NULL);
				model_get_node_orientations(model, node_orientations);
			}

			firing_animation_index= VALID_INDEX(
				_first_person_weapon_animation_ammunition,
				first_person_weapon_animations->animations.count) ?
				animation_graph_animation_index_get(
					&first_person_weapon_animations->animations)
						[_first_person_weapon_animation_ammunition].animation_index :
				(short)NONE;
			if (firing_animation_index!=NONE)
			{
				struct animation *firing_animation= TAG_BLOCK_GET_ELEMENT(
					&animation_graph->animations,
					firing_animation_index,
					struct animation);

				/* port: and one of the graph's nodes (see first_person_weapon_animation_fits) */
				if (!first_person_weapon_animation_fits(animation_graph, firing_animation))
				{
					/* (not applied) */
				}
				/* port: (the original reads the first local player's state
				here, whatever slot it poses; a feed's, its own) */
				else if (weapon_definition->weapon.weapon_type==_weapon_type_needler &&
					((FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index) ? first_person_weapon : first_person_weapons)->state==
						_first_person_weapon_state_reload_while_empty ||
					(FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index) ? first_person_weapon : first_person_weapons)->state==
						_first_person_weapon_state_reload_while_full))
				{
					short frame_index= weapon->weapon.magazines[0].rounds_loaded;
					short settle_ticks= weapon->weapon.magazines[0].original_time-
						weapon->weapon.magazines[0].state_timer;

					if (settle_ticks>=FIRST_PERSON_WEAPON_RELOAD_SETTLE_TICKS)
					{
						struct weapon_magazine_definition *magazine_definition= TAG_BLOCK_GET_ELEMENT(
							&weapon_definition->weapon.magazines,
							0,
							struct weapon_magazine_definition);
						real settle_fraction= (settle_ticks-FIRST_PERSON_WEAPON_RELOAD_SETTLE_TICKS)*0.2f;
						short predicted_frame_index;

						if (settle_fraction>1.0f)
						{
							settle_fraction= 1.0f;
						}
						/* port: BUG (original): the needles the reload ends with
						are the rounds loaded and the rounds left to load, not
						those left alone: with fewer than a magazine left, the
						needles went down to that many as the gun was raised, then
						grew all at once to the full count as the reload ended */
						predicted_frame_index= (short)MIN(
							weapon->weapon.magazines[0].rounds_loaded+weapon->weapon.magazines[0].rounds_total,
							magazine_definition->rounds_loaded_maximum);
						frame_index= (short)((predicted_frame_index-frame_index)*settle_fraction)+
							frame_index;
					}
					overlay_animation_apply(
						firing_animation,
						frame_index,
						node_orientations);
				}
				else if (weapon->weapon.magazines[0].rounds_loaded<firing_animation->frame_count)
				{
					overlay_animation_apply(
						firing_animation,
						weapon->weapon.magazines[0].rounds_loaded,
						node_orientations);
				}
			}

			if (first_person_weapon->moving_animation.index!=NONE)
			{
				struct animation *moving_animation= TAG_BLOCK_GET_ELEMENT(
					&animation_graph->animations,
					first_person_weapon->moving_animation.index,
					struct animation);

				/* port: and one of the graph's nodes */
				if (!first_person_weapon_animation_fits(animation_graph, moving_animation))
				{
					/* (not applied) */
				}
				/* port: at the frame's time, between its frame and the next
				(phase, above) */
				else if (phase>0.0f)
				{
					overlay_animation_apply_continuous_scaled(
						moving_animation,
						first_person_weapon->moving_animation.frame_index+phase,
						1.0f,
						node_orientations);
				}
				else
				{
					overlay_animation_apply(
						moving_animation,
						first_person_weapon->moving_animation.frame_index,
						node_orientations);
				}
			}

			if (first_person_weapon->overcharged_jitter_animation.index!=NONE)
			{
				struct animation *overcharged_jitter_animation= TAG_BLOCK_GET_ELEMENT(
					&animation_graph->animations,
					first_person_weapon->overcharged_jitter_animation.index,
					struct animation);

				/* port: and one of the graph's nodes */
				if (first_person_weapon_animation_fits(animation_graph, overcharged_jitter_animation))
				{
					real jitter_frame_index= first_person_weapon->overcharged_jitter_animation.frame_index;

					/* port: at the frame's time (phase, above), as far on as the
					tick's advance (first_person_weapon_update: 2 to 4 frames a
					tick, by the weapon's overcharge) takes it by then: held on
					the tick's frame, the overcharged shake jumped once a tick,
					whatever the frame rate */
					if (phase>0.0f)
					{
						jitter_frame_index= (real)fmod(
							jitter_frame_index+phase*(weapon->weapon.overcharged+1.0f)*2.0f,
							(real)overcharged_jitter_animation->frame_count);
					}
					overlay_animation_apply_continuous_scaled(
						overcharged_jitter_animation,
						jitter_frame_index,
						weapon->weapon.overcharged+0.5f,
						node_orientations);
				}
			}

			overlay_animation_index= VALID_INDEX(
				_first_person_weapon_animation_overlays,
				first_person_weapon_animations->animations.count) ?
				animation_graph_animation_index_get(
					&first_person_weapon_animations->animations)
						[_first_person_weapon_animation_overlays].animation_index :
				(short)NONE;
			if (overlay_animation_index!=NONE)
			{
				struct animation *overlay_animation= TAG_BLOCK_GET_ELEMENT(
					&animation_graph->animations,
					overlay_animation_index,
					struct animation);

				/* port: and one of the graph's nodes */
				if (overlay_animation->frame_count>=NUMBER_OF_FIRST_PERSON_WEAPON_OVERLAY_FRAMES &&
					first_person_weapon_animation_fits(animation_graph, overlay_animation))
				{
					if (position.i>0.0f)
					{
						overlay_animation_apply_scaled(
							overlay_animation,
							0,
							position.i,
							node_orientations);
					}
					else if (position.i<0.0f)
					{
						overlay_animation_apply_scaled(
							overlay_animation,
							1,
							-position.i,
							node_orientations);
					}

					if (position.j>0.0f)
					{
						overlay_animation_apply_scaled(
							overlay_animation,
							3,
							position.j,
							node_orientations);
					}
					else if (position.j<0.0f)
					{
						overlay_animation_apply_scaled(
							overlay_animation,
							2,
							-position.j,
							node_orientations);
					}

					if (turning.i>0.0f)
					{
						overlay_animation_apply_scaled(
							overlay_animation,
							4,
							turning.i,
							node_orientations);
					}
					else if (turning.i<0.0f)
					{
						overlay_animation_apply_scaled(
							overlay_animation,
							5,
							-turning.i,
							node_orientations);
					}

					if (turning.j>0.0f)
					{
						overlay_animation_apply_scaled(
							overlay_animation,
							7,
							turning.j,
							node_orientations);
					}
					else if (turning.j<0.0f)
					{
						overlay_animation_apply_scaled(
							overlay_animation,
							6,
							-turning.j,
							node_orientations);
					}

					if (firing_push_back>0.0f)
					{
						overlay_animation_apply_scaled(
							overlay_animation,
							8,
							firing_push_back,
							node_orientations);
					}
				}
			}

			/* port: at the frame's time (phase, above), from the state's change
			(first_person_weapon_blends) */
			if (first_person_weapon->interpolation_frame_count>0 && phase>=0.0f)
			{
				first_person_weapon_interpolate_continuous(
					(short)animation_graph->nodes.count,
					first_person_weapon->original_node_orientations,
					node_orientations,
					first_person_weapon_blend_fraction(local_player_index, phase));
			}
			else if (first_person_weapon->interpolation_frame_count>0)
			{
				interpolate_node_orientations(
					(short)animation_graph->nodes.count,
					first_person_weapon->original_node_orientations,
					node_orientations,
					first_person_weapon->interpolation_frame_index,
					first_person_weapon->interpolation_frame_count);
			}
		}
	}

	return;
}

static void first_person_weapon_build_node_matrices(
	short local_player_index)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);
	/* port: posed along the aim, which is below the view's middle with
	display.lowered_reticle (lowered_reticle.c): render.camera turned back
	down to it, so the weapon points at the reticle and sways as the aim
	turns; render.camera itself when the reticle is in the middle */
	struct render_camera const *pose_camera= lowered_reticle_aim_camera(
		local_player_index,
		&render.camera);

	if (!first_person_weapon->rendered)
	{
		euler_angles2d_from_vector3d(&first_person_weapon->render_facing, &pose_camera->forward);
		first_person_weapon->render_position= render.camera.position;
	}
	/* The native ports draw several frames per tick. The turning sway
	(first_person_weapon_update) takes the facing change since the last
	frame as a tick's worth: move the last facing on once a tick. */
	{
		static long last_render_ticks[MAXIMUM_LOCAL_PLAYERS] = { NONE, NONE, NONE, NONE };

		if (!halo_interpolation_enabled() || last_render_ticks[local_player_index] != game_time_get())
		{
			first_person_weapon->last_render_facing= first_person_weapon->render_facing;
			first_person_weapon->last_render_position= first_person_weapon->render_position;
			last_render_ticks[local_player_index]= game_time_get();
		}
	}
	euler_angles2d_from_vector3d(&first_person_weapon->render_facing, &pose_camera->forward);
	first_person_weapon->render_position= render.camera.position;
	first_person_weapon->render_forward= pose_camera->forward;
	first_person_weapon->rendered= TRUE;

	if (first_person_weapon->weapon_index!=NONE &&
		!weapon_try_and_get(first_person_weapon->weapon_index))
	{
		error(
			_error_log,
			"local player %d, weapon (0x%x), deleted unexpectedly",
			local_player_index,
			first_person_weapon->weapon_index);
		first_person_weapon_forget_weapon(local_player_index);
	}

	if (first_person_weapon->weapon_index!=NONE)
	{
		struct weapon_datum *weapon= weapon_get(first_person_weapon->weapon_index);
		struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);
		struct animation_graph *animation_graph= animation_graph_definition_get(
			weapon_definition->weapon.interface_definition.first_person_animations.index);

		/* port: the player's own view drawn from the newest step: how far
		the frame is past the tick that advanced the animations (0 to 1), at
		which each is sampled between its frame and the next, so that the
		weapon moves every frame, at the frame's time; -1 for a view drawn
		between the ticks (port/linux/game/render_interpolation.c) */
		real phase= render_interpolation_first_person_phase(local_player_index);

		first_person_weapon_pose(local_player_index, phase, first_person_weapon->node_orientations);
		first_person_weapon_blends[local_player_index].drawn_phase= phase;

		animation_graph_node_matrices_from_orientations(
			weapon_definition->weapon.interface_definition.first_person_animations.index,
			first_person_weapon->node_matrices,
			first_person_weapon->node_orientations,
			&pose_camera->position,
			&pose_camera->forward,
			&pose_camera->up);
		/* the pose between the last two ticks (render_interpolation.c) */
		/* port: no more nodes than the weapon's matrices hold (a map's count) */
		render_interpolation_first_person(
			local_player_index,
			first_person_weapon->node_matrices,
			(short)MIN(animation_graph->nodes.count, MAXIMUM_NODES_PER_ANIMATION),
			pose_camera);
		/* port: the view as drawn (debug.trace, port/linux/game/sim_trace.c) */
		SIM_TRACE(sim_trace_frame(local_player_index, &render.camera.position, &render.camera.forward,
			&render.camera.up, first_person_weapon->node_matrices,
			(short)MIN(animation_graph->nodes.count, MAXIMUM_NODES_PER_ANIMATION)));
#ifndef HALO_VR
		/* port: moved along the view's right, up and forward
		(display.viewmodel_offset_x, _y and _z, view_fov.c), after the
		interpolation, which keeps the pose at the camera: the weapon, the
		hands and their markers together. Not the VR mode's, whose hands are
		the controllers'. (The camera posed at: with a lowered reticle the
		aim's right, up and forward) */
		viewmodel_offset_apply(
			local_player_index,
			first_person_weapon->weapon_index,
			first_person_weapon->node_matrices,
			(short)MIN(animation_graph->nodes.count, MAXIMUM_NODES_PER_ANIMATION),
			pose_camera);
#endif
#ifdef HALO_VR
		{
			/* the VR mode: the hands and arms follow the controllers
			(vr.hands, port/linux/game/vr_hands.c), and a left-hander's
			weapon and hands are mirrored (vr.dominant_hand) */
			extern void vr_hands_pose(short local_player_index, long animation_graph_index,
				struct real_matrix4x3 *node_matrices, short node_count);
			extern void vr_hands_mirror(short local_player_index, struct real_matrix4x3 *node_matrices,
				short node_count);

			vr_hands_pose(
				local_player_index,
				weapon_definition->weapon.interface_definition.first_person_animations.index,
				first_person_weapon->node_matrices,
				(short)animation_graph->nodes.count);
			vr_hands_mirror(
				local_player_index,
				first_person_weapon->node_matrices,
				(short)MIN(animation_graph->nodes.count, MAXIMUM_NODES_PER_ANIMATION));
		}
#endif
	}

	return;
}

static void first_person_weapon_message(
	short local_player_index,
	short message_type)
{
	if (local_player_index!=NONE)
	{
		struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);
		short state= NONE;

#ifdef HALO_VR
		/* port: the VR mode's reload by hand plays no first-person reload:
		the magazine went in by hand, and the weapon stays in it, idle, while
		the game reloads (port/linux/game/vr_reload.c) */
		if ((message_type==_first_person_weapon_message_reload_while_empty ||
			message_type==_first_person_weapon_message_reload_while_full) &&
			local_player_index==0 &&
			first_person_weapon->weapon_index!=NONE &&
			!vr_reload_first_person_reload(first_person_weapon->weapon_index))
		{
			player_control_unzoom(first_person_weapon->unit_index);
			return;
		}
#endif
		switch (message_type)
		{
			case _first_person_weapon_message_drop:
				first_person_weapon_forget_weapon(local_player_index);
				break;

			case _first_person_weapon_message_ready:
				first_person_weapon_switch_weapons(local_player_index);
				break;

			case _first_person_weapon_message_primary_fire:
				first_person_weapon->firing_push_back_velocity+=
					FIRST_PERSON_WEAPON_FIRING_PUSH_BACK_VELOCITY;
				/* port: (a feed's shot's kick, in debug.spartan_link_log: a
				weapon without a firing animation, the assault rifle's, kicks
				with it alone) */
				if (FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index))
				{
					spartan_link_feed_state_log(first_person_weapon->unit_index, "kick",
						first_person_weapon->firing_push_back_velocity);
				}
				break;

			case _first_person_weapon_message_reload_while_empty:
			case _first_person_weapon_message_reload_while_full:
				/* port: (a feed's changes nothing of the game: its teammate's
				own machine unzooms them) */
				if (!FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index))
				{
					player_control_unzoom(first_person_weapon->unit_index);
				}
				break;
		}

		if (first_person_weapon->weapon_index!=NONE)
		{
			struct weapon_datum *weapon= weapon_get(first_person_weapon->weapon_index);

			if (weapon->definition_index!=NONE)
			{
				struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);

				switch (weapon_definition->weapon.weapon_type)
				{
					case _weapon_type_shotgun:
						if (message_type==_first_person_weapon_message_reload_while_empty ||
							message_type==_first_person_weapon_message_reload_while_full)
						{
							struct weapon_magazine_definition *magazine_definition= TAG_BLOCK_GET_ELEMENT(
								&weapon_definition->weapon.magazines,
								0,
								struct weapon_magazine_definition);
							short rounds_loaded= weapon->weapon.magazines[0].rounds_loaded;
							short rounds_total= weapon->weapon.magazines[0].rounds_total;

							if (first_person_weapon->state==_first_person_weapon_state_shotgun_enter_reload ||
								first_person_weapon->state==_first_person_weapon_state_overheated_exit ||
								first_person_weapon->state==_first_person_weapon_state_shotgun_exit_reload_empty ||
								first_person_weapon->state==_first_person_weapon_state_shotgun_exit_reload_full ||
								first_person_weapon->state==_first_person_weapon_state_reload_while_empty ||
								first_person_weapon->state==_first_person_weapon_state_reload_while_full ||
								weapon->weapon.magazines[0].state)
							{
								if (MIN(magazine_definition->rounds_loaded_maximum-rounds_loaded, rounds_total)==1)
								{
									first_person_weapon->shotgun_reload_type= _shotgun_reload_type_last_round;
								}
								else
								{
									first_person_weapon->shotgun_reload_type= NONE;
								}
							}
							else
							{
								short shells_to_reload= (short)MIN(
									magazine_definition->rounds_loaded_maximum-rounds_loaded,
									rounds_total);

								first_person_weapon->shotgun_shells_to_reload= shells_to_reload;
								first_person_weapon->shotgun_empty= rounds_loaded==0;
								first_person_weapon->shotgun_reload_type= (shells_to_reload!=1) ?
									_shotgun_reload_type_first_round :
									_shotgun_reload_type_first_and_last_round;
							}

							switch (first_person_weapon->shotgun_reload_type)
							{
								case _shotgun_reload_type_first_round:
								case _shotgun_reload_type_first_and_last_round:
									state= _first_person_weapon_state_shotgun_enter_reload;
									break;

								case NONE:
									state= _first_person_weapon_state_reload_while_empty;
									break;
							}
						}
						break;
				}
			}
		}

		if (state==NONE)
		{
			state= (short)first_person_weapon_state_from_weapon_message(message_type);
		}
		if (state!=NONE)
		{
			first_person_weapon_set_state(local_player_index, state, TRUE);
			/* port: CS2-style zero-delay cancel when a combat/action message arrives
			for a weapon whose action animation slot is NONE (e.g. Assault Rifle
			primary_fire): snap immediately out of posing into idle on this tick. */
			if (first_person_weapon->state==_first_person_weapon_state_posing &&
				state!=_first_person_weapon_state_posing)
			{
				first_person_weapon_set_state(local_player_index, _first_person_weapon_state_idle, TRUE);
			}
		}
		switch (message_type)
		{
			case _first_person_weapon_message_ready:
				first_person_weapon->interpolation_frame_count= 0;
				break;
		}
	}

	return;
}

static void first_person_weapon_switch_weapons(
	short local_player_index)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);
	boolean visible= first_person_weapon->visible;

	if (!FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index))
	{
		first_person_weapon_inspect_active[local_player_index]= FALSE;
	}
	first_person_weapon->weapon_index= NONE;
	if (visible)
	{
		first_person_weapon_set_visibility(local_player_index, FALSE);
	}

	if (first_person_weapon->unit_index!=NONE)
	{
		struct unit_datum *unit= unit_get(first_person_weapon->unit_index);
		long weapon_index= unit_inventory_get_weapon(
			first_person_weapon->unit_index,
			unit->unit.current_weapon_index);

		if (weapon_index!=NONE)
		{
			struct weapon_datum *weapon= weapon_get(weapon_index);
			struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);

			if (weapon_definition->weapon.interface_definition.first_person_model.index!=NONE &&
				weapon_definition->weapon.interface_definition.first_person_animations.index!=NONE)
			{
				struct animation_graph *animation_graph= animation_graph_definition_get(
					weapon_definition->weapon.interface_definition.first_person_animations.index);

				if (animation_graph->first_person_weapon_animations.count)
				{
					struct animation_graph_first_person_weapon_animations *first_person_weapon_animations=
						TAG_BLOCK_GET_ELEMENT(
							&animation_graph->first_person_weapon_animations,
							0,
							struct animation_graph_first_person_weapon_animations);

					if (first_person_weapon_animations)
					{
						struct game_globals_first_person_interface *first_person_interface;

						first_person_weapon->overlay_animation_index= NONE;
						if (VALID_INDEX(
							_first_person_weapon_animation_overlays,
							first_person_weapon_animations->animations.count))
						{
							short overlay_animation_index= animation_graph_animation_index_get(
								&first_person_weapon_animations->animations)
									[_first_person_weapon_animation_overlays].animation_index;

							if (overlay_animation_index!=NONE &&
								TAG_BLOCK_GET_ELEMENT(
									&animation_graph->animations,
									overlay_animation_index,
									struct animation)->frame_count>=
										NUMBER_OF_FIRST_PERSON_WEAPON_OVERLAY_FRAMES)
							{
								first_person_weapon->overlay_animation_index= overlay_animation_index;
							}
						}

						first_person_interface= TAG_BLOCK_GET_ELEMENT(
							&scenario_get_game_globals()->first_person_interface,
							0,
							struct game_globals_first_person_interface);
						if (first_person_interface->hands.index!=NONE)
						{
							first_person_weapon->hands_node_remapping_table_valid=
								model_build_remapping_table_for_animation_graph(
									first_person_interface->hands.index,
									weapon_definition->weapon.interface_definition.first_person_animations.index,
									first_person_weapon->hands_node_remapping_table);
						}
						first_person_weapon->weapon_node_remapping_table_valid=
							model_build_remapping_table_for_animation_graph(
								weapon_definition->weapon.interface_definition.first_person_model.index,
								weapon_definition->weapon.interface_definition.first_person_animations.index,
								first_person_weapon->weapon_node_remapping_table);

						if (first_person_weapon->weapon_node_remapping_table_valid &&
							first_person_weapon->hands_node_remapping_table_valid)
						{
							first_person_weapon->weapon_index= weapon_index;
							first_person_weapon->state= NONE;
							first_person_weapon->state_animation.index= NONE;
							first_person_weapon->moving_animation.index= NONE;
							first_person_weapon->overcharged_jitter_animation.index= NONE;
							first_person_weapon->firing_push_back= 0.0f;
							first_person_weapon->firing_push_back_velocity= 0.0f;
							first_person_weapon->ticks_idle= 0;
							first_person_weapon->current_sound_index= NONE;
							first_person_weapon->current_sound_state= NONE;
							first_person_weapon_set_state(
								local_player_index,
								_first_person_weapon_state_idle,
								TRUE);
							first_person_weapon->interpolation_frame_count= 0;
							if (visible)
							{
								first_person_weapon_set_visibility(local_player_index, TRUE);
							}
						}
					}
				}
			}
		}
	}
	first_person_weapon_predict(local_player_index);

	return;
}

static void first_person_weapon_new_unit(
	short local_player_index,
	long unit_index)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);

	first_person_weapon->rendered= FALSE;
	first_person_weapon->unit_index= unit_index;
	first_person_weapon_switch_weapons(local_player_index);

	return;
}

static void first_person_weapon_next_state(
	short local_player_index)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);
	short new_state= NONE;

	switch (first_person_weapon->state)
	{
		case _first_person_weapon_state_idle:
		case _first_person_weapon_state_posing:
		case _first_person_weapon_state_primary_fire:
		case _first_person_weapon_state_secondary_fire:
		case _first_person_weapon_state_primary_misfire:
		case _first_person_weapon_state_secondary_misfire:
		case _first_person_weapon_state_melee:
		case _first_person_weapon_state_light_off:
		case _first_person_weapon_state_light_on:
		case _first_person_weapon_state_shotgun_exit_reload_empty:
		case _first_person_weapon_state_shotgun_exit_reload_full:
		case _first_person_weapon_state_ready:
		case _first_person_weapon_state_throw_grenade:
		case _first_person_weapon_state_overheated_exit:
			new_state= _first_person_weapon_state_idle;
			break;

		case _first_person_weapon_state_overheating:
		case _first_person_weapon_state_overheating_again:
		case _first_person_weapon_state_throw_grenade_overheated:
		case _first_person_weapon_state_overheating_super_recoil:
			new_state= _first_person_weapon_state_overheated;
			break;

		case _first_person_weapon_state_put_away:
			first_person_weapon->state_animation.frame_index--;
			break;

		case _first_person_weapon_state_shotgun_enter_reload:
		{
			struct weapon_datum *weapon= weapon_get(first_person_weapon->weapon_index);
			struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);

			if (weapon_definition->weapon.weapon_type==_weapon_type_shotgun &&
				first_person_weapon->shotgun_reload_type==_shotgun_reload_type_first_and_last_round)
			{
				new_state= first_person_weapon->shotgun_empty ?
					_first_person_weapon_state_shotgun_exit_reload_empty :
					_first_person_weapon_state_shotgun_exit_reload_full;
			}
			else
			{
				new_state= _first_person_weapon_state_idle;
			}
			break;
		}

		case _first_person_weapon_state_reload_while_empty:
		case _first_person_weapon_state_reload_while_full:
		{
			struct weapon_datum *weapon= weapon_get(first_person_weapon->weapon_index);
			struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);

			if (weapon_definition->weapon.weapon_type!=_weapon_type_shotgun ||
				!first_person_weapon->shotgun_reload_type ||
				first_person_weapon->shotgun_reload_type==NONE)
			{
				new_state= _first_person_weapon_state_idle;
			}
			else
			{
				match_assert(
					"c:\\halo\\SOURCE\\interface\\first_person_weapons.c",
					799,
					first_person_weapon->shotgun_reload_type == _shotgun_reload_type_first_and_last_round ||
						first_person_weapon->shotgun_reload_type == _shotgun_reload_type_last_round);
				new_state= first_person_weapon->shotgun_empty ?
					_first_person_weapon_state_shotgun_exit_reload_empty :
					_first_person_weapon_state_shotgun_exit_reload_full;
			}
			break;
		}
	}

	if (new_state!=NONE)
	{
		first_person_weapon_set_state(local_player_index, new_state, FALSE);
	}

	return;
}

static void first_person_weapon_update(
	short local_player_index)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);
	boolean inspect_pressed= FALSE;

	/* port: consume any pending inspect edge every tick for local players so a
	press while dead, in a vehicle, or reloading never fires later */
	if (!FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index))
	{
		inspect_pressed= halo_weapon_inspect_consume(local_player_index)!=0 && !demo_playing();
	}

	if (first_person_weapon->weapon_index!=NONE &&
		!weapon_try_and_get(first_person_weapon->weapon_index))
	{
		error(
			_error_log,
			"local player %d, weapon (0x%x), deleted unexpectedly",
			local_player_index,
			first_person_weapon->weapon_index);
		first_person_weapon_forget_weapon(local_player_index);
	}

	if (first_person_weapon->unit_index!=NONE && first_person_weapon->weapon_index!=NONE)
	{
		struct unit_datum *unit= unit_get(first_person_weapon->unit_index);
		struct weapon_datum *weapon= weapon_get(first_person_weapon->weapon_index);
		struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);
		struct animation_graph *animation_graph;
		long sound_definition_index;
		short animation_update_result;
		boolean moving;

		model_definition_get(weapon_definition->weapon.interface_definition.first_person_model.index);
		animation_graph= animation_graph_definition_get(
			weapon_definition->weapon.interface_definition.first_person_animations.index);

		if (first_person_weapon->state==_first_person_weapon_state_overheated ||
			first_person_weapon->state==_first_person_weapon_state_overheating)
		{
			if (TEST_FLAG(weapon->weapon.flags, _weapon_overheated_exit_bit))
			{
				first_person_weapon_set_state(
					local_player_index,
					_first_person_weapon_state_overheated_exit,
					TRUE);
			}
			if (!TEST_FLAG(weapon->weapon.flags, _weapon_overheated_bit))
			{
				first_person_weapon_set_state(
					local_player_index,
					_first_person_weapon_state_idle,
					TRUE);
			}
		}

#ifdef HALO_VR
		/* port: the VR mode's grenade thrown with the left hand: the throw's
		first-person animation, as the unit's (units.c), waits a frame
		before its release while the hand holds the grenade, and goes on to
		it at once when the hand lets go sooner (port/linux/game/vr_grenade.c) */
		if ((first_person_weapon->state==_first_person_weapon_state_throw_grenade ||
			first_person_weapon->state==_first_person_weapon_state_throw_grenade_overheated) &&
			first_person_weapon->state_animation.index!=NONE &&
			!vr_grenade_throw_advance(first_person_weapon->unit_index,
				&first_person_weapon->state_animation.frame_index,
				TAG_BLOCK_GET_ELEMENT(&animation_graph->animations, first_person_weapon->state_animation.index,
					struct animation)->private_key_frame_index,
				TRUE))
		{
			animation_update_result= _animation_no_key_frame;
			sound_definition_index= NONE;
		}
		else
#endif
		/* port: a PAL map's first-person animation at the NTSC maps' pace,
		which the weapon's timing keeps (port/linux/game/pal_tags.c) */
		if (!pal_tags_first_person_advance(local_player_index,
			weapon_definition->weapon.interface_definition.first_person_animations.index,
			first_person_weapon->state_animation.index, first_person_weapon->state_animation.frame_index))
		{
			animation_update_result= _animation_no_key_frame;
			sound_definition_index= NONE;
		}
		else
		animation_update_result= animation_update_render_only(
			weapon_definition->weapon.interface_definition.first_person_animations.index,
			&first_person_weapon->state_animation,
			&sound_definition_index);
		if (animation_update_result==_animation_key_frame)
		{
			/* a key frame does not advance the first-person weapon state */
		}
		else if (animation_update_result==_animation_will_restart_on_next_frame)
		{
			first_person_weapon_next_state(local_player_index);
		}

		/* port: (none of a feed's: the teammate's weapon is heard as the
		game's, first_person_weapon_message_from_weapon) */
		if (sound_definition_index!=NONE &&
			!FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index) &&
			director_get_perspective(local_player_index)==_director_perspective_first_person)
		{
			/* port: the sound manager's index beside the game state, the
			sound's definition in it (above); local first-person weapon
			handling sounds play relative to the listener so quick turns do
			not leave reloads behind in world space */
			first_person_weapon_sound_indices[local_player_index]= first_person_impulse_sound_new(
				sound_definition_index,
				1.0f);
			first_person_weapon->current_sound_index= sound_definition_index;
			first_person_weapon->current_sound_state= first_person_weapon->state;
		}

		moving= magnitude3d(&unit->unit.throttle)>0.1f;
		if (unit_flying_through_air(first_person_weapon->unit_index))
		{
			moving= FALSE;
		}

		if (first_person_weapon->moving_animation.index!=NONE)
		{
			animation_update_render_only(
				weapon_definition->weapon.interface_definition.first_person_animations.index,
				&first_person_weapon->moving_animation,
				NULL);
			if (!moving)
			{
				if (first_person_weapon->state==_first_person_weapon_state_idle)
				{
					first_person_weapon_start_interpolation(local_player_index, 6);
				}
				first_person_weapon->moving_animation.index= NONE;
			}
		}
		else if (moving)
		{
			struct animation_graph_first_person_weapon_animations *first_person_weapon_animations=
				!animation_graph->first_person_weapon_animations.count ?
					NULL :
					TAG_BLOCK_GET_ELEMENT(
						&animation_graph->first_person_weapon_animations,
						0,
						struct animation_graph_first_person_weapon_animations);

			first_person_weapon->moving_animation.frame_index= 0;
			/* no NULL test (January, and the later first-party build at /Od 0x61fcea): a non-NONE
			 * weapon_index is only committed by first_person_weapon_switch_weapons inside
			 * `if (animation_graph->first_person_weapon_animations.count)` for this same graph. The
			 * new-map reset leaves weapon_index 0 but unit_index NONE, and first_person_weapon_new_unit
			 * runs switch_weapons (which stores NONE first) as soon as it sets unit_index, so the NULL
			 * arm above cannot reach this read. */
			first_person_weapon->moving_animation.index=
				VALID_INDEX(
					_first_person_weapon_animation_moving,
					first_person_weapon_animations->animations.count) ?
					animation_graph_animation_index_get(
						&first_person_weapon_animations->animations)
							[_first_person_weapon_animation_moving].animation_index :
					(short)NONE;
		}

		if (first_person_weapon->overcharged_jitter_animation.index==NONE)
		{
			if (first_person_weapon->state==_first_person_weapon_state_charged)
			{
				struct animation_graph_first_person_weapon_animations *first_person_weapon_animations=
					!animation_graph->first_person_weapon_animations.count ?
						NULL :
						TAG_BLOCK_GET_ELEMENT(
							&animation_graph->first_person_weapon_animations,
							0,
							struct animation_graph_first_person_weapon_animations);

				first_person_weapon->overcharged_jitter_animation.frame_index= 0.0f;
				/* no NULL test: the same switch_weapons invariant as the moving animation above
				 * (January and /Od 0x61fd96). */
				first_person_weapon->overcharged_jitter_animation.index=
					VALID_INDEX(
						_first_person_weapon_animation_overcharged_jitter,
						first_person_weapon_animations->animations.count) ?
						animation_graph_animation_index_get(
							&first_person_weapon_animations->animations)
								[_first_person_weapon_animation_overcharged_jitter].animation_index :
						(short)NONE;
			}
		}
		else if (first_person_weapon->state==_first_person_weapon_state_charged)
		{
			struct animation *animation= TAG_BLOCK_GET_ELEMENT(
				&animation_graph->animations,
				first_person_weapon->overcharged_jitter_animation.index,
				struct animation);

			first_person_weapon->overcharged_jitter_animation.frame_index= (real)fmod(
				(weapon->weapon.overcharged+1.0f)*2.0f+
					first_person_weapon->overcharged_jitter_animation.frame_index,
				(real)animation->frame_count);
		}
		else
		{
			first_person_weapon->overcharged_jitter_animation.index= NONE;
		}

		/* port: (where the frames until the next step draw the sways from:
		first_person_weapon_springs_at) */
		first_person_weapon_sways_before[local_player_index].position= first_person_weapon->position;
		first_person_weapon_sways_before[local_player_index].turning= first_person_weapon->turning;
		if (first_person_weapon->rendered)
		{
			real_vector2d turning;

			accelerate_to_position(
				&first_person_weapon->position.i,
				&first_person_weapon->position_velocity.i,
				unit->unit.throttle.i,
				0.08f,
				0.5f,
				-1.0f,
				1.0f,
				FALSE);
			accelerate_to_position(
				&first_person_weapon->position.j,
				&first_person_weapon->position_velocity.j,
				unit->unit.throttle.j,
				0.08f,
				0.5f,
				-1.0f,
				1.0f,
				FALSE);

			turning.i= signed_angular_difference(
				first_person_weapon->last_render_facing.yaw,
				first_person_weapon->render_facing.yaw)*30.0f;
			turning.j= signed_angular_difference(
				first_person_weapon->last_render_facing.pitch,
				first_person_weapon->render_facing.pitch)*-30.0f;

			turning.i= PIN(turning.i, -1.0f, 1.0f);
			turning.j= PIN(turning.j, -1.0f, 1.0f);

			accelerate_to_position(
				&first_person_weapon->turning.i,
				&first_person_weapon->turning_velocity.i,
				turning.i,
				0.03f,
				0.2f,
				-1.0f,
				1.0f,
				FALSE);
			accelerate_to_position(
				&first_person_weapon->turning.j,
				&first_person_weapon->turning_velocity.j,
				turning.j,
				0.03f,
				0.2f,
				-1.0f,
				1.0f,
				FALSE);
		}

		accelerate_to_position(
			&first_person_weapon->firing_push_back,
			&first_person_weapon->firing_push_back_velocity,
			0.0f,
			FIRST_PERSON_WEAPON_FIRING_PUSH_BACK_ACCELERATION,
			FIRST_PERSON_WEAPON_FIRING_PUSH_BACK_SPEED,
			0.0f,
			1.0f,
			FALSE);
		if (first_person_weapon->firing_push_back==1.0f)
		{
			first_person_weapon->firing_push_back_velocity= 0.0f;
		}

		if (first_person_weapon->interpolation_frame_count>0)
		{
			first_person_weapon->interpolation_frame_index++;
			if (first_person_weapon->interpolation_frame_index>=
				first_person_weapon->interpolation_frame_count)
			{
				first_person_weapon->interpolation_frame_count= 0;
			}
		}
		/* port: (a state changed from here on starts its blend at the index
		just advanced: first_person_weapon_blends) */
		first_person_weapon_blends[local_player_index].update_phase= 0.0f;

		/* port: CS2-style manual weapon inspect (controls.inspect): trigger or
		restart posing on press; allow walking, strafing, and looking around while
		inspecting; immediately cancel on zoom, fire, overheat, vehicle, or death. */
		{
			/* (a feed's slot is past the local players, and the director knows
			only them: ask for the slot first) */
			boolean in_first_person= !FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index) &&
				first_person_weapon_port_first_person(local_player_index) &&
				dead_spectate_eyes_unit(local_player_index)==NONE;
			boolean zoomed= FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index) ?
				unit->unit.current_zoom_level!=NONE :
				player_control_get_zoom_level(local_player_index)!=NONE;
			boolean firing= first_person_weapon->firing_push_back!=0.0f ||
				first_person_weapon->firing_push_back_velocity!=0.0f;
			boolean overheated= TEST_FLAG(weapon->weapon.flags, _weapon_overheated_bit)!=0;
			boolean inspect_active= !FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index) &&
				first_person_weapon_inspect_active[local_player_index];

			if (inspect_active &&
				(zoomed || firing || overheated || !in_first_person || !first_person_weapon->visible ||
					first_person_weapon->state!=_first_person_weapon_state_posing))
			{
				if (first_person_weapon->state==_first_person_weapon_state_posing)
				{
					first_person_weapon_set_state(
						local_player_index,
						_first_person_weapon_state_idle,
						TRUE);
				}
				first_person_weapon_inspect_active[local_player_index]= FALSE;
				inspect_active= FALSE;
			}

			if (inspect_pressed &&
				in_first_person &&
				first_person_weapon->visible &&
				!zoomed &&
				!firing &&
				!overheated &&
				(first_person_weapon->state==_first_person_weapon_state_idle ||
					first_person_weapon->state==_first_person_weapon_state_posing))
			{
				first_person_weapon->ticks_idle= 0;
				first_person_weapon->ticks_until_pose= 0;
				first_person_weapon_set_state(
					local_player_index,
					_first_person_weapon_state_posing,
					TRUE);
				if (first_person_weapon->state==_first_person_weapon_state_posing)
				{
					first_person_weapon_inspect_active[local_player_index]= TRUE;
					inspect_active= TRUE;
				}
			}

			if (inspect_active)
			{
				first_person_weapon->ticks_idle= 0;
			}
			else if ((FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index) ?
					unit->unit.current_zoom_level!=NONE :
					(player_control_get_autoaim_level(local_player_index)!=0.0f ||
					player_control_get_zoom_level(local_player_index)!=NONE)) ||
				first_person_weapon->firing_push_back!=0.0f ||
				first_person_weapon->position.i!=0.0f ||
				first_person_weapon->position.j!=0.0f ||
				first_person_weapon->turning.i!=0.0f ||
				first_person_weapon->turning.j!=0.0f)
			{
				first_person_weapon->ticks_idle= 0;
				if (first_person_weapon->state==_first_person_weapon_state_posing)
				{
					first_person_weapon_set_state(
						local_player_index,
						_first_person_weapon_state_idle,
						TRUE);
				}
			}
			else if (first_person_weapon->state==_first_person_weapon_state_idle)
			{
				struct game_globals_player_information *player_information= TAG_BLOCK_GET_ELEMENT(
					&scenario_get_game_globals()->player_information,
					0,
					struct game_globals_player_information);

				if (!first_person_weapon->ticks_until_pose)
				{
					first_person_weapon->ticks_until_pose= (short)(first_person_weapon_random_range(
						local_player_index,
						player_information->first_person_idle_time_lower_bound,
						player_information->first_person_idle_time_upper_bound)*TICKS_PER_SECOND);
				}
				first_person_weapon->ticks_idle++;
				if (first_person_weapon->ticks_idle>first_person_weapon->ticks_until_pose)
				{
					first_person_weapon->ticks_until_pose= 0;
					if (first_person_weapon_random(local_player_index)>=player_information->first_person_idle_skip_fraction)
					{
						first_person_weapon_set_state(
							local_player_index,
							_first_person_weapon_state_posing,
							TRUE);
					}
				}
			}
			else
			{
				first_person_weapon->ticks_idle= 0;
			}
		}
	}

	first_person_weapon->ticks_until_predict--;
	if (first_person_weapon->ticks_until_predict<=0)
	{
		first_person_weapon_predict(local_player_index);
	}

	return;
}

static boolean model_build_remapping_table_for_animation_graph(
	long model_index,
	long animation_graph_index,
	short *node_remapping_table)
{
	struct model *model= model_definition_get(model_index);
	struct animation_graph *animation_graph= animation_graph_definition_get(animation_graph_index);
	boolean valid= TRUE;
	short model_node_index;

	/* port: no more model nodes than the table holds, and only graph nodes
	the weapon's matrices hold (a map's counts) */
	for (model_node_index=0; model_node_index<MIN(model->nodes.count, MAXIMUM_NODES_PER_ANIMATION); model_node_index++)
	{
		struct model_node *model_node= TAG_BLOCK_GET_ELEMENT(
			&model->nodes,
			model_node_index,
			struct model_node);
		short animation_graph_node_index= NONE;
		short node_index;

		for (node_index=0; node_index<MIN(animation_graph->nodes.count, MAXIMUM_NODES_PER_ANIMATION); node_index++)
		{
			struct animation_graph_node *animation_graph_node= TAG_BLOCK_GET_ELEMENT(
				&animation_graph->nodes,
				node_index,
				struct animation_graph_node);

			if (!csstrcmp(model_node->name, animation_graph_node->name))
			{
				animation_graph_node_index= node_index;
				break;
			}
		}

		if (animation_graph_node_index!=NONE)
		{
			node_remapping_table[model_node_index]= animation_graph_node_index;
		}
		else
		{
			valid= FALSE;
		}
	}

	return valid;
}

static void weapon_play_first_person_weapon_sound(
	long weapon_index,
	short message_type)
{
	if (weapon_index!=NONE && message_type!=NONE && weapon_try_and_get(weapon_index))
	{
		struct weapon_datum *weapon= weapon_get(weapon_index);
		struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);

		if (weapon_definition->weapon.interface_definition.first_person_animations.index!=NONE)
		{
			short state= (short)first_person_weapon_state_from_weapon_message(message_type);

			if (state!=NONE)
			{
				short animation_type= (short)first_person_animation_type_from_weapon_state(state);

				if (animation_type!=NONE)
				{
					struct animation_graph *animation_graph= animation_graph_definition_get(
						weapon_definition->weapon.interface_definition.first_person_animations.index);
					struct animation_graph_first_person_weapon_animations *first_person_weapon_animations=
						!animation_graph->first_person_weapon_animations.count ?
							NULL :
							TAG_BLOCK_GET_ELEMENT(
								&animation_graph->first_person_weapon_animations,
								0,
								struct animation_graph_first_person_weapon_animations);
					/* port: and the graph has first-person animations (a map's
					graph without them was a NULL read) */
					short animation_index= (first_person_weapon_animations &&
						animation_type>=0 &&
						animation_type<first_person_weapon_animations->animations.count) ?
							animation_graph_animation_index_get(
								&first_person_weapon_animations->animations)
									[animation_type].animation_index :
							(short)NONE;

					if (animation_index!=NONE)
					{
						short sound_index= TAG_BLOCK_GET_ELEMENT(
							&animation_graph->animations,
							animation_index,
							struct animation)->sound_index;

						/* port: a sound the graph has (a map's index) */
						if (VALID_INDEX(sound_index, animation_graph->sound_references.count))
						{
							long definition_index= TAG_BLOCK_GET_ELEMENT(
								&animation_graph->sound_references,
								sound_index,
								struct animation_graph_sound_reference)->sound.index;

							if (definition_index!=NONE)
							{
								object_impulse_sound_new(
									weapon_index,
									definition_index,
									NONE,
									global_origin3d,
									global_forward3d,
									1.0f);
							}
						}
					}
				}
			}
		}
	}

	return;
}

static long first_person_weapon_state_from_weapon_message(
	short message_type)
{
	switch (message_type)
	{
		case _first_person_weapon_message_primary_fire:
			return _first_person_weapon_state_primary_fire;
		case _first_person_weapon_message_secondary_fire:
			return _first_person_weapon_state_secondary_fire;
		case _first_person_weapon_message_primary_misfire:
			return _first_person_weapon_state_primary_misfire;
		case _first_person_weapon_message_secondary_misfire:
			return _first_person_weapon_state_secondary_misfire;
		case _first_person_weapon_message_melee:
			return _first_person_weapon_state_melee;
		case _first_person_weapon_message_light_on:
			return _first_person_weapon_state_light_on;
		case _first_person_weapon_message_light_off:
			return _first_person_weapon_state_light_off;
		case _first_person_weapon_message_reload_while_empty:
			return _first_person_weapon_state_reload_while_empty;
		case _first_person_weapon_message_reload_while_full:
			return _first_person_weapon_state_reload_while_full;
		case _first_person_weapon_message_put_away:
			return _first_person_weapon_state_put_away;
		case _first_person_weapon_message_ready:
			return _first_person_weapon_state_ready;
		case _first_person_weapon_message_charged:
			return _first_person_weapon_state_charged;
		case _first_person_weapon_message_overheating:
			return _first_person_weapon_state_overheating;
		case _first_person_weapon_message_throw_grenade:
			return _first_person_weapon_state_throw_grenade;
		case _first_person_weapon_message_overheating_super_recoil:
			return _first_person_weapon_state_overheating_super_recoil;
	}

	return NONE;
}

static long first_person_animation_type_from_weapon_state(
	short state)
{
	switch (state)
	{
		case _first_person_weapon_state_idle:
			return _first_person_weapon_animation_idle;
		case _first_person_weapon_state_overheated:
			return _first_person_weapon_animation_overheated;
		case _first_person_weapon_state_charged:
			return _first_person_weapon_animation_overcharged;
		case _first_person_weapon_state_posing:
			return _first_person_weapon_animation_posing;
		case _first_person_weapon_state_primary_fire:
			return _first_person_weapon_animation_primary_fire;
		case _first_person_weapon_state_secondary_fire:
			return _first_person_weapon_animation_secondary_fire;
		case _first_person_weapon_state_primary_misfire:
			return _first_person_weapon_animation_primary_misfire;
		case _first_person_weapon_state_secondary_misfire:
			return _first_person_weapon_animation_secondary_misfire;
		case _first_person_weapon_state_melee:
			return _first_person_weapon_animation_melee;
		case _first_person_weapon_state_light_on:
			return _first_person_weapon_animation_light_on;
		case _first_person_weapon_state_light_off:
			return _first_person_weapon_animation_light_off;
		case _first_person_weapon_state_reload_while_empty:
			return _first_person_weapon_animation_reload_while_empty;
		case _first_person_weapon_state_reload_while_full:
			return _first_person_weapon_animation_reload_while_full;
		case _first_person_weapon_state_put_away:
			return _first_person_weapon_animation_put_away;
		case _first_person_weapon_state_ready:
			return _first_person_weapon_animation_ready;
		case _first_person_weapon_state_throw_grenade:
			return _first_person_weapon_animation_throw_grenade;
		case _first_person_weapon_state_throw_grenade_overheated:
			return _first_person_weapon_animation_throw_grenade_overheated;
		case _first_person_weapon_state_overheating:
			return _first_person_weapon_animation_overheating;
		case _first_person_weapon_state_overheating_again:
			return _first_person_weapon_animation_overheating_again;
		case _first_person_weapon_state_shotgun_enter_reload:
			return _first_person_weapon_animation_shotgun_enter;
		case _first_person_weapon_state_shotgun_exit_reload_empty:
			return _first_person_weapon_animation_shotgun_exit_empty;
		case _first_person_weapon_state_shotgun_exit_reload_full:
			return _first_person_weapon_animation_shotgun_exit_full;
		case _first_person_weapon_state_overheated_exit:
			return _first_person_weapon_animation_overheated_exit;
		case _first_person_weapon_state_overheating_super_recoil:
			return _first_person_weapon_animation_overheated_supercharge_enter;
	}

	return NONE;
}

static void model_remap_node_matrices_to_match_animation_graph(
	long model_index,
	struct real_matrix4x3 *model_node_matrices,
	long animation_graph_index,
	struct real_matrix4x3 const *node_matrices,
	short const *node_remapping_table)
{
	struct model *model= model_definition_get(model_index);
	struct animation_graph *animation_graph= animation_graph_definition_get(animation_graph_index);
	short node_index;

	/* port: no more nodes than the table and model_node_matrices hold (a
	map's count) */
	for (node_index=0; node_index<MIN(model->nodes.count, MAXIMUM_NODES_PER_ANIMATION); node_index++)
	{
		short animation_graph_node_index= node_remapping_table[node_index];

		match_assert(
			"c:\\halo\\SOURCE\\interface\\first_person_weapons.c",
			1587,
			animation_graph_node_index>=0 && animation_graph_node_index<animation_graph->nodes.count);
		model_node_matrices[node_index]= node_matrices[animation_graph_node_index];
	}

	return;
}

static struct first_person_weapon *first_person_weapon_get(
	short local_player_index)
{
	/* port: (a feed's slot, after the local players') */
	if (FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index) && local_player_index<FIRST_PERSON_WEAPON_SLOTS)
	{
		return &first_person_weapon_feeds[local_player_index-MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];
	}
	match_assert(
		"c:\\halo\\SOURCE\\interface\\first_person_weapons.c",
		1433,
		local_player_index>=0 && local_player_index<MAXIMUM_NUMBER_OF_LOCAL_PLAYERS);

	return &first_person_weapons[local_player_index];
}

static short first_person_weapon_index_from_weapon_index(
	long weapon_index)
{
	short local_player_index;
	/* port: a local player's own unit first, then a dead player's watched
	teammate's (dead_spectate_first_person_weapon_unit): a split screen's
	player watched by another keeps its own weapon's messages */
	short pass;

	for (pass=0; pass<2; pass++)
	{
		for (local_player_index=0; local_player_index<MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
		{
			long player_index= local_player_get_player_index(local_player_index);

			if (player_index!=NONE)
			{
				long unit_index= pass==0 ? player_get(player_index)->unit_index :
					dead_spectate_first_person_weapon_unit(local_player_index, player_get(player_index)->unit_index);

				if (unit_index!=NONE)
				{
					struct unit_datum *unit= unit_get(unit_index);

					if (unit->unit.current_weapon_index!=NONE &&
						weapon_index==unit->unit.weapon_object_indices[unit->unit.current_weapon_index])
					{
						return local_player_index;
					}
				}
			}
		}
	}

	return NONE;
}

static short first_person_weapon_index_from_unit_index(
	long unit_index)
{
	short local_player_index;
	/* port: (first_person_weapon_index_from_weapon_index) */
	short pass;

	for (pass=0; pass<2; pass++)
	{
		for (local_player_index=0; local_player_index<MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
		{
			long player_index= local_player_get_player_index(local_player_index);

			if (player_index!=NONE && unit_index!=NONE &&
				(pass==0 ? player_get(player_index)->unit_index :
					dead_spectate_first_person_weapon_unit(local_player_index,
						player_get(player_index)->unit_index))==unit_index)
			{
				return local_player_index;
			}
		}
	}

	return NONE;
}

/* port: the idle poses' times (first_person_weapon_update): a local
player's from the game's local seed, as the original; a feed's from its own
generator, which no game state holds */
static real first_person_weapon_random(
	short local_player_index)
{
	return FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index) ?
		real_seed_random(&first_person_weapon_feed_seed) :
		real_local_random();
}

static real first_person_weapon_random_range(
	short local_player_index,
	real lower_bound,
	real upper_bound)
{
	return FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index) ?
		real_seed_random_range(&first_person_weapon_feed_seed, lower_bound, upper_bound) :
		real_local_random_range(lower_bound, upper_bound);
}

/* port: the feed's slot animating a unit (first_person_weapon_feeds), or
NONE */
static short first_person_weapon_feed_from_unit_index(
	long unit_index)
{
	short feed;

	if (unit_index==NONE)
	{
		return NONE;
	}
	for (feed= 0; feed<FIRST_PERSON_WEAPON_FEEDS; feed++)
	{
		if (first_person_weapon_feeds[feed].unit_index==unit_index)
		{
			return (short)(MAXIMUM_NUMBER_OF_LOCAL_PLAYERS+feed);
		}
	}

	return NONE;
}

/* port: a message of a unit's (unit_index) or of the weapon in a unit's
hand (weapon_index) to the feeds' slots animating that unit, as
first_person_weapon_message_from_unit and _from_weapon give a local
player's (first_person_weapon_index_from_weapon_index: the unit's weapon in
hand, which a weapon readied already is). Every machine plays its
teammates' units from their inputs, so each shot, reload, melee, throw and
switch comes here as on their own machine (port/linux/NETCODE.md) */
static void first_person_weapon_feeds_message(
	long unit_index,
	long weapon_index,
	short message_type)
{
	short feed;

	for (feed= 0; feed<FIRST_PERSON_WEAPON_FEEDS; feed++)
	{
		short slot= (short)(MAXIMUM_NUMBER_OF_LOCAL_PLAYERS+feed);
		struct first_person_weapon *first_person_weapon= first_person_weapon_get(slot);
		struct unit_datum *unit;

		if (first_person_weapon->unit_index==NONE ||
			!object_try_and_get_and_verify_type(first_person_weapon->unit_index, _object_mask_unit))
		{
			continue;
		}
		unit= unit_get(first_person_weapon->unit_index);
		if (unit_index!=NONE ?
			first_person_weapon->unit_index!=unit_index :
			(unit->unit.current_weapon_index<0 || unit->unit.current_weapon_index>=MAXIMUM_WEAPONS_PER_UNIT ||
				unit->unit.weapon_object_indices[unit->unit.current_weapon_index]!=weapon_index))
		{
			continue;
		}
		/* (the weapon it had gone: a drop's or a deletion's) */
		if (first_person_weapon->weapon_index!=NONE && !weapon_try_and_get(first_person_weapon->weapon_index))
		{
			first_person_weapon_forget_weapon(slot);
		}
		first_person_weapon_message(slot, message_type);
	}

	return;
}

/* port: the feeds' slots, a tick on (first_person_weapons_update, after the
local players'): one for each teammate the Spartan link shows
(spartan_link_linked_units), freed as its feed goes; its weapon the one in
the unit's hand as the game has it (readied at once where no message said
so: one put in their hand by the host's word of what they carry), the
turning's sway from their aim's turn in the tick, and the moving overlay
from their throttle, as first_person_weapon_update has a local player's */
static void first_person_weapon_feeds_update(
	void)
{
	long unit_indices[FIRST_PERSON_WEAPON_FEEDS];
	short count= spartan_link_linked_units(unit_indices, FIRST_PERSON_WEAPON_FEEDS);
	short feed;
	short index;

	for (feed= 0; feed<FIRST_PERSON_WEAPON_FEEDS; feed++)
	{
		struct first_person_weapon *first_person_weapon= &first_person_weapon_feeds[feed];
		boolean linked= FALSE;

		if (first_person_weapon->unit_index==NONE)
		{
			continue;
		}
		for (index= 0; index<count; index++)
		{
			if (unit_indices[index]==first_person_weapon->unit_index)
			{
				linked= TRUE;
			}
		}
		if (!linked || !object_try_and_get_and_verify_type(first_person_weapon->unit_index, _object_mask_unit))
		{
			first_person_weapon->visible= FALSE;
			first_person_weapon->unit_index= NONE;
			first_person_weapon->weapon_index= NONE;
		}
	}
	for (index= 0; index<count; index++)
	{
		if (first_person_weapon_feed_from_unit_index(unit_indices[index])!=NONE ||
			!object_try_and_get_and_verify_type(unit_indices[index], _object_mask_unit))
		{
			continue;
		}
		for (feed= 0; feed<FIRST_PERSON_WEAPON_FEEDS; feed++)
		{
			if (first_person_weapon_feeds[feed].unit_index==NONE)
			{
				short slot= (short)(MAXIMUM_NUMBER_OF_LOCAL_PLAYERS+feed);
				struct first_person_weapon *first_person_weapon= first_person_weapon_get(slot);
				struct first_person_weapon_blend *blend= &first_person_weapon_blends[slot];

				csmemset(first_person_weapon, 0, sizeof(*first_person_weapon));
				first_person_weapon->unit_index= NONE;
				first_person_weapon->weapon_index= NONE;
				first_person_weapon->current_sound_index= NONE;
				first_person_weapon->current_sound_state= NONE;
				first_person_weapon_sound_indices[slot]= NONE;
				csmemset(&first_person_weapon_sways_before[slot], 0, sizeof(first_person_weapon_sways_before[slot]));
				blend->frame_count= 0;
				blend->update_phase= -1.0f;
				/* (drawn from its newest step, as every feed's frame is:
				render_interpolation_first_person_feed_phase) */
				blend->drawn_phase= 0.0f;
				blend->update_pose_weapon_index= NONE;
				first_person_weapon_new_unit(slot, unit_indices[index]);
				break;
			}
		}
	}

	for (feed= 0; feed<FIRST_PERSON_WEAPON_FEEDS; feed++)
	{
		short slot= (short)(MAXIMUM_NUMBER_OF_LOCAL_PLAYERS+feed);
		struct first_person_weapon *first_person_weapon= first_person_weapon_get(slot);
		struct unit_datum *unit;
		struct camera_command command;
		long weapon_index;

		if (first_person_weapon->unit_index==NONE)
		{
			continue;
		}
		unit= unit_get(first_person_weapon->unit_index);
		first_person_weapon_blend_update_begin(slot);
		/* (the facing a local player's frames take, a tick apart: its turn
		in the tick is the turning's sway) */
		first_person_camera_fake(first_person_weapon->unit_index, &command);
		first_person_weapon->last_render_facing= first_person_weapon->render_facing;
		euler_angles2d_from_vector3d(&first_person_weapon->render_facing, &command.forward);
		if (!first_person_weapon->rendered)
		{
			first_person_weapon->last_render_facing= first_person_weapon->render_facing;
			first_person_weapon->rendered= TRUE;
		}
		if (first_person_weapon->weapon_index!=NONE && !weapon_try_and_get(first_person_weapon->weapon_index))
		{
			first_person_weapon_forget_weapon(slot);
		}
		weapon_index= unit_inventory_get_weapon(first_person_weapon->unit_index, unit->unit.current_weapon_index);
		if (weapon_index!=first_person_weapon->weapon_index)
		{
			if (weapon_index!=NONE)
			{
				first_person_weapon_message(slot, _first_person_weapon_message_ready);
			}
			else
			{
				first_person_weapon_switch_weapons(slot);
			}
		}
		first_person_weapon_update(slot);
		first_person_weapon_blends[slot].update_phase= -1.0f;
	}

	return;
}

/* port: a feed's slot's weapon and arms posed at the feed's camera
(render.camera), at the frame's time (render_interpolation_first_person_feed_phase),
as first_person_weapon_build_node_matrices poses a local player's: the
state's animation, the overlays (the ammunition's, moving, turning, the
firing push back) and the blend from the state before. Not moved by this
machine's display.viewmodel_offset, nor turned to a lowered reticle: the
teammate's own are their machine's */
static void first_person_weapon_build_feed_node_matrices(
	short local_player_index)
{
	struct first_person_weapon *first_person_weapon= first_person_weapon_get(local_player_index);

	first_person_weapon->render_position= render.camera.position;
	first_person_weapon->render_forward= render.camera.forward;
	if (first_person_weapon->weapon_index!=NONE &&
		!weapon_try_and_get(first_person_weapon->weapon_index))
	{
		first_person_weapon_forget_weapon(local_player_index);
	}
	if (first_person_weapon->weapon_index!=NONE &&
		first_person_weapon->state_animation.index!=NONE)
	{
		struct weapon_datum *weapon= weapon_get(first_person_weapon->weapon_index);
		struct weapon_definition *weapon_definition= weapon_definition_get(weapon->definition_index);
		real phase= render_interpolation_first_person_feed_phase();

		first_person_weapon_pose(local_player_index, phase, first_person_weapon->node_orientations);
		first_person_weapon_blends[local_player_index].drawn_phase= phase;
		animation_graph_node_matrices_from_orientations(
			weapon_definition->weapon.interface_definition.first_person_animations.index,
			first_person_weapon->node_matrices,
			first_person_weapon->node_orientations,
			&render.camera.position,
			&render.camera.forward,
			&render.camera.up);
	}
	else
	{
		first_person_weapon->visible= FALSE;
	}

	return;
}
