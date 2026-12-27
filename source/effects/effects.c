/*
EFFECTS.C

symbols in this file:
0008ACC0 0050:
	_effects_initialize (0000)
0008AD10 0020:
	_effects_initialize_for_new_map (0000)
0008AD30 0020:
	_effects_dispose_from_old_map (0000)
0008AD50 0020:
	_effects_dispose (0000)
0008AD70 0050:
	_effects_object_is_corpse (0000)
0008ADC0 00c0:
	_effect_delete (0000)
0008AE80 0100:
	_effects_stop_on_first_person_weapon (0000)
0008AF80 0080:
	_effects_information_get (0000)
0008B000 0010:
	_effects_disconnect_from_structure_bsp (0000)
0008B010 0030:
	_effect_scale (0000)
0008B040 0020:
	_effect_get_random_seed (0000)
0008B060 0080:
	_effect_real_random_range (0000)
0008B0E0 0080:
	_effect_random_angular_velocity (0000)
0008B160 0080:
	_effect_allowed_by_environment (0000)
0008B1E0 0020:
	_effect_part_allowed_by_disposition (0000)
0008B200 0090:
	_effect_set_event (0000)
0008B290 0080:
	_effect_build_location (0000)
0008B310 00e0:
	_effect_location_get_next_instance (0000)
0008B3F0 0050:
	_effect_get_node_matrix (0000)
0008B440 00b0:
	_effect_evaluate_function_integral (0000)
0008B4F0 0010:
	_real_local_random (0000)
0008B500 0020:
	_local_random_direction3d (0000)
0008B520 0090:
	_effect_stop (0000)
0008B5B0 00c0:
	_effects_reconnect_to_structure_bsp (0000)
0008B670 01f0:
	_dangerous_effects_near_player (0000)
0008B860 00e0:
	_effect_random_translational_velocity (0000)
0008B940 0160:
	_effect_allocate (0000)
0008BAA0 00b0:
	_impulse_effect_initialize (0000)
0008BB50 00b0:
	_effect_build_locations (0000)
0008BC00 0760:
	_effect_generate_particles (0000)
0008C360 03e0:
	_effect_generate_part (0000)
0008C740 00b0:
	_effects_start_on_first_person_weapon (0000)
0008C7F0 0190:
	_effect_marker_list_get_marker (0000)
0008C980 0250:
	_effect_generate_parts (0000)
0008CBD0 00b0:
	_effect_marker_list_get_markers_by_name (0000)
0008CC80 0530:
	_effect_update (0000)
0008D1B0 00f0:
	_effect_new_looping (0000)
0008D2A0 0210:
	_effect_new_from_object (0000)
0008D4B0 02a0:
	_effect_new_attached_from_markers (0000)
0008D750 0240:
	_effect_new_unattached_from_markers (0000)
0008D990 0090:
	_effects_update (0000)
0025A424 000f:
	??_C@_0P@FBPJPKBN@effects_update?$AA@ (0000)
0025A434 0021:
	??_C@_0CB@HMDGHGFM@couldn?8t?5allocate?5effect?5globals@ (0000)
0025A458 0010:
	??_C@_0BA@DBNCDKDD@effect?5location?$AA@ (0000)
0025A468 0007:
	??_C@_06HOPIODND@effect?$AA@ (0000)
0025A470 0021:
	??_C@_0CB@KCIIEPGL@c?3?2halo?2SOURCE?2effects?2effects?4c@ (0000)
0025A494 0015:
	??_C@_0BF@IACBPFOC@location_datum_index?$AA@ (0000)
0025A4AC 0013:
	??_C@_0BD@IEHBIGCF@effect_index?$CB?$DNNONE?$AA@ (0000)
0025A4C0 004e:
	??_C@_0EO@BKJIDONM@cannot?5create?5objects?0?5lights?0?5o@ (0000)
0025A510 000f:
	??_C@_0P@HFFHMHLJ@?$CGeffect?9?$DOcolor?$AA@ (0000)
0025A520 000f:
	??_C@_0P@MDAIOCAG@count_delta?$DO?$DN0?$AA@ (0000)
0025A530 001c:
	??_C@_0BM@HEALEJFA@effect?5?$CFs?5has?5a?5bad?5part?5?$CFs?$AA@ (0000)
0025A54C 0021:
	??_C@_0CB@LPDGPLO@effect?9?$DOlocal_player_index?$DN?$DNNONE@ (0000)
0025A570 0009:
	??_C@_08FLABJHKG@?$CGforward?$AA@ (0000)
0025A57C 002c:
	??_C@_0CM@MOGGIEEI@?$CGmarker_list?9?$DOforwards?$FLeffect_ma@ (0000)
0025A5A8 0041:
	??_C@_0EB@KCJAOKOI@effect_marker_index?$DO?$DN0?5?$CG?$CG?5effect@ (0000)
0025A5EC 001b:
	??_C@_0BL@MLPMKFCB@created?5?$CFsviolent?5?$CFs?5on?5?$CFs?$AA@ (0000)
0025A608 0004:
	??_C@_03LNLHGKOH@non?$AA@ (0000)
0025A60C 0018:
	??_C@_0BI@JECIIDID@scale_b?5?$CFf?5not?5in?5?$FL0?01?$FN?$AA@ (0000)
0025A624 0018:
	??_C@_0BI@HOKOFOOB@scale_a?5?$CFf?5not?5in?5?$FL0?01?$FN?$AA@ (0000)
0025A63C 0010:
	??_C@_0BA@BNLBDOE@marker_forwards?$AA@ (0000)
0025A64C 000e:
	??_C@_0O@BFOEKDJK@marker_points?$AA@ (0000)
0025A65C 000f:
	??_C@_0P@DBOLECLB@marker_count?$DO0?$AA@ (0000)
0025A670 0047:
	??_C@_0EH@MLPNNEFC@?$CBtranslational_velocity?5?$HM?$HM?5valid@ (0000)
002DD1A0 0600:
	_effects_corpse_nonviolent (0000)
0043D584 0005:
	_global_effect_marker_list (0000)
	_debug_effects_nonviolent (0004)
*/

/* ---------- headers */

#define real_local_random real_local_random_inline
#include "cseries/cseries.h"
#include "cseries/errors.h"
#include "bitmaps/bitmaps.h"
#include "cseries/profile.h"
#include "editor/editor_stubs.h"
#include "effects/decal_definitions.h"
#include "effects/decals.h"
#include "effects/effect_definitions.h"
#include "effects/effects.h"
#include "effects/particle_system_definitions.h"
#include "effects/particle_systems.h"
#include "effects/particles.h"
#include "game/game.h"
#include "game/players.h"
#include "interface/first_person_weapons.h"
#include "memory/data.h"
#include "math/real_math.h"
#include "game/game_globals.h"
#include "objects/damage.h"
#include "objects/damage_effect_definitions.h"
#include "objects/light_definitions.h"
#include "objects/object_definitions.h"
#include "objects/object_lights.h"
#include "lt_lights.h" /* port: port/linux/game/lt_lights.c, the effects' lights' emitters */
#include "objects/objects.h"
#include "saved games/game_state.h"
#include "scenario/scenario.h"
#include "sound/game_sound.h"
#include "sound/sound_definitions.h"
#include "tag_files/tag_files.h"
#include "tag_files/tag_groups.h"
#include "sim_rate.h" /* port: port/linux/game/sim_rate.c */
#include "pool_watch.h" /* port: port/linux/game/pool_watch.c */
#include "units/bipeds.h"
#include "units/units.h"
#undef real_local_random

/* ---------- constants */

enum effect_flags
{
	_effect_in_duration_bit = 0,
	_effect_loop_bit,
	_effect_stopping_bit,
	_effect_stopped_bit,
	_effect_invisible_bit,
	_effect_delete_on_stop_bit,
	_effect_nonviolent_bit,
	NUMBER_OF_EFFECT_FLAGS
};

enum
{
	MAXIMUM_EFFECT_INSTANCES = 16,
	MAXIMUM_EFFECT_EVENTS_PER_UPDATE = 8,
	CORPSE_SETTLING_TIME = 30,
	MAXIMUM_SPLIT_SCREEN_PARTICLE_COUNT = 6
};

/* an effect location's node designator packs the object's node index in its low bits
and sets this bit when the location lives on the first person weapon */
enum
{
	_effect_location_first_person_bit = 15
};

enum effect_camera_mode
{
	_effect_camera_mode_independent_of_camera_mode = 0,
	_effect_camera_mode_first_person_only,
	_effect_camera_mode_third_person_only,
	_effect_camera_mode_both,
	NUMBER_OF_EFFECT_CAMERA_MODES
};

enum effect_part_definition_flags
{
	_effect_part_definition_world_down_bit = 0,
	NUMBER_OF_EFFECT_PART_DEFINITION_FLAGS
};

enum effect_part_type_scale_flags
{
	_effect_part_type_scale_bit = 5,
	NUMBER_OF_EFFECT_PART_SCALEABLE_VALUES
};

enum effect_particle_definition_flags
{
	_effect_particle_attached_bit = 0,
	_effect_particle_random_orientation_bit,
	_effect_particle_tint_from_change_color_bit,
	_effect_particle_tint_interpolate_hsv_bit,
	_effect_particle_tint_do_it_the_hard_way_bit,
	NUMBER_OF_EFFECT_PARTICLE_DEFINITION_FLAGS
};

enum effect_particle_scale_flags
{
	_effect_particle_count_bit = 5,
	_effect_particle_count_delta_bit,
	_effect_particle_distribution_radius_bit,
	_effect_particle_distribution_radius_delta_bit,
	_effect_particle_radius_bit,
	_effect_particle_radius_delta_bit,
	_effect_particle_tint_bit,
	NUMBER_OF_EFFECT_PARTICLES_SCALEABLE_VALUES
};

enum effect_environment
{
	_effect_environment_anywhere = 0,
	_effect_environment_air,
	_effect_environment_water,
	_effect_environment_vacuum,
	NUMBER_OF_EFFECT_ENVIRONMENTS
};

enum effect_disposition
{
	_effect_disposition_agnostic = 0,
	_effect_disposition_violent,
	_effect_disposition_nonviolent,
	NUMBER_OF_EFFECT_DISPOSITIONS
};

enum effect_particle_distribution_function
{
	_effect_particle_distribution_function_start = 0,
	_effect_particle_distribution_function_end,
	_effect_particle_distribution_function_constant,
	_effect_particle_distribution_function_buildup,
	_effect_particle_distribution_function_falloff,
	_effect_particle_distribution_function_quadratic,
	NUMBER_OF_EFFECT_PARTICLE_DISTRIBUTION_FUNCTIONS
};

enum effect_velocity_scaleable_values_flags
{
	_effect_velocity_bit = 0,
	_effect_velocity_delta_bit,
	_effect_velocity_cone_bit,
	_effect_angular_velocity_bit,
	_effect_angular_velocity_delta_bit,
	NUMBER_OF_EFFECT_VELOCITY_SCALEABLE_VALUES
};

enum effect_definition_flags
{
	_effect_definition_deleted_when_inactive_bit = 0,
	_effect_definition_must_be_deterministic_bit,
	NUMBER_OF_EFFECT_DEFINITION_FLAGS
};

/* ---------- macros */

#define match_assert_valid_real_rgb_color(file, line, rgb) \
	match_vassert( \
		file, \
		line, \
		valid_real_rgb_color(rgb), \
		csprintf( \
			temporary, \
			"%s: assert_valid_real_rgb_color(%f, %f, %f)", \
			#rgb, \
			(*rgb).red, \
			(*rgb).green, \
			(*rgb).blue))

#define effect_get(index) ((struct effect_datum *)datum_get(effect_data, (index)))
#define effect_try_and_get(index) ((struct effect_datum *)datum_try_and_get(effect_data, (index)))
#define effect_location_get(index) ((struct effect_location_datum *)datum_get(effect_location_data, (index)))
#define effect_definition_get(index) ((struct effect_definition *)tag_get(EFFECT_DEFINITION_TAG, (index)))

/* ---------- structures */

struct effect_datum_header
{
	short identifier;
	word flags;
};

struct effect_vector_field
{
	void *user_data;
	void (*translational_function)(
		real_vector3d *velocity,
		real_point3d const *position,
		void *user_data);
	void (*angular_function)(
		real_vector3d *velocity,
		real_point3d const *position,
		void *user_data);
};

struct effect_datum
{
	struct effect_datum_header header;
	long definition_index;
	short scale_a_function_index;
	short scale_b_function_index;
	short change_color_index;
	short unused0e;
	struct location location;
	real_rgb_color color;
	real_vector3d velocity;
	struct effect_vector_field impulse_field;
	long object_index;
	long owner_object_index;
	real scale_a;
	real scale_b;
	short local_player_index;
	short event_index;
	real event_time;
	real event_duration;
	real last_event_fraction;
	long location_datum_indices[MAXIMUM_EFFECT_LOCATIONS];
	byte particle_counts[MAXIMUM_EFFECT_EVENTS];
};

struct effect_marker_list
{
	short node_index;
	real_matrix4x3 const *node_matrix;
	short count;
	char const **names;
	real_point3d const *points;
	real_vector3d const *forwards;
};

typedef char effect_marker_list_size_assert[
	sizeof(struct effect_marker_list) == 0x18 ? 1 : -1];
typedef char effect_marker_list_names_offset_assert[
	offsetof(struct effect_marker_list, names) == 0x0C ? 1 : -1];


struct effect_particles_definition
{
	short environment;
	short disposition;
	short camera_mode;
	short unused006;
	short location_index;
	short unused00a;
	real_euler_angles2d direction;
	real_vector3d offset;
	real_vector3d runtime_direction;
	long unused02c[10];
	struct tag_reference particle;
	unsigned long flags;
	short distribution_function;
	short unused06a;
	short count_lower_bound;
	short count_upper_bound;
	real distribution_radius_lower_bound;
	real distribution_radius_upper_bound;
	long unused078[3];
	real velocity_lower_bound;
	real velocity_upper_bound;
	real velocity_cone_angle;
	real angular_velocity_lower_bound;
	real angular_velocity_upper_bound;
	long unused098[2];
	real radius_lower_bound;
	real radius_upper_bound;
	long unused0a8[2];
	real_argb_color tint_lower_bound;
	real_argb_color tint_upper_bound;
	long unused0d0[4];
	unsigned long scale_a_flags;
	unsigned long scale_b_flags;
};

typedef char effect_particles_definition_size_assert[
	sizeof(struct effect_particles_definition) == 0xE8 ? 1 : -1];
typedef char effect_particles_definition_count_offset_assert[
	offsetof(struct effect_particles_definition, count_lower_bound) == 0x6C ? 1 : -1];
typedef char effect_particles_definition_scales_offset_assert[
	offsetof(struct effect_particles_definition, scale_a_flags) == 0xE0 ? 1 : -1];

struct effect_location_definition
{
	char marker_name[32];
};

struct effect_location_datum
{
	short identifier;
	short node_designator;
	long next_instance_location_index;
	real_matrix4x3 matrix;
};

typedef char effect_datum_header_size_assert[
	sizeof(struct effect_datum_header) == 0x4 ? 1 : -1];
typedef char effects_information_size_assert[
	sizeof(struct effects_information) == 0x6 ? 1 : -1];
typedef char effect_datum_location_offset_assert[
	offsetof(struct effect_datum, location) == 0x10 ? 1 : -1];
typedef char effect_datum_object_index_offset_assert[
	offsetof(struct effect_datum, object_index) == 0x3C ? 1 : -1];
typedef char effect_datum_location_indices_offset_assert[
	offsetof(struct effect_datum, location_datum_indices) == 0x5C ? 1 : -1];
typedef char effect_datum_size_assert[
	sizeof(struct effect_datum) == 0xFC ? 1 : -1];
typedef char effect_location_datum_matrix_offset_assert[
	offsetof(struct effect_location_datum, matrix) == 0x08 ? 1 : -1];
typedef char effect_location_datum_size_assert[
	sizeof(struct effect_location_datum) == 0x3C ? 1 : -1];
typedef char effect_definition_size_assert[
	sizeof(struct effect_definition) == 0x40 ? 1 : -1];
typedef char effect_definition_locations_offset_assert[
	offsetof(struct effect_definition, locations) == 0x28 ? 1 : -1];
typedef char effect_definition_events_offset_assert[
	offsetof(struct effect_definition, events) == 0x34 ? 1 : -1];
typedef char effect_event_definition_size_assert[
	sizeof(struct effect_event_definition) == 0x44 ? 1 : -1];

/* ---------- prototypes */

static struct effect_location_datum *effect_location_get_next_instance(
	struct effect_datum const *effect,
	long *location_datum_index,
	short camera_mode);
// effect_marker_list_get_marker: the marker list is passed in ebx and the index in ax
static void effect_marker_list_get_marker(
	struct object_marker *marker,
	struct effect_marker_list const *marker_list,
	short effect_marker_index);

static short effect_marker_list_get_markers_by_name(
	long object_index,
	char const *name,
	struct object_marker *markers,
	short maximum_marker_count);

// effects_object_is_corpse: object_index is passed in eax
static boolean effects_object_is_corpse(
	long object_index);

// effect_allocate: definition_index is passed in ebx
static long effect_allocate(
	long definition_index,
	long owner_object_index,
	boolean can_be_deterministic);

// impulse_effect_initialize: effect is passed in ecx, color in eax, impulse_field in ebx
static void impulse_effect_initialize(
	struct effect_datum *effect,
	real scale_a,
	real scale_b,
	real_rgb_color const *color,
	struct effect_vector_field const *impulse_field);

// effect_generate_part: the part definition and the location instance are passed in registers
static void effect_generate_part(
	struct effect_datum const *effect,
	struct effect_part_definition const *part_definition,
	struct effect_location_datum const *instance,
	real_point3d const *world_point,
	real_vector3d const *world_forward,
	real_vector3d const *world_up,
	real scale);

// effect_generate_parts: effect is passed in ebx
static void effect_generate_parts(
	struct effect_datum *effect);

// effect_generate_particles: effect is passed in edi
static void effect_generate_particles(
	struct effect_datum *effect);

static void effect_update(
	long effect_index,
	real dt);

/* port: (effect_update's body, the effect it makes parts for told
port/linux/game/lt_lights.c around it) */
static void effect_update_body(
	long effect_index,
	real dt);

// effect_scale: effect is passed in edx
static real effect_scale(
	struct effect_datum const *effect,
	real value,
	unsigned long scale_a_flags,
	unsigned long scale_b_flags,
	short bit_index);

// effect_real_random_range: effect, both scale masks and the bit index are passed in registers
static real effect_real_random_range(
	unsigned long *seed,
	struct effect_datum const *effect,
	real lower_bound,
	real upper_bound,
	unsigned long scale_a_flags,
	unsigned long scale_b_flags,
	short first_bit_index);

// effect_random_translational_velocity: effect is passed in eax
static void effect_random_translational_velocity(
	unsigned long *seed,
	struct effect_datum const *effect,
	real_vector3d const *forward,
	real_vector3d *direction,
	real_vector3d *velocity,
	real lower_bound,
	real upper_bound,
	real cone_angle,
	unsigned long scale_a_flags,
	unsigned long scale_b_flags);

// effect_random_angular_velocity: effect and the b scale mask are passed in registers
static void effect_random_angular_velocity(
	unsigned long *seed,
	struct effect_datum const *effect,
	real_vector3d *velocity,
	real lower_bound,
	real upper_bound,
	unsigned long scale_a_flags,
	unsigned long scale_b_flags);

// effect_allowed_by_environment: all three arguments are passed in registers
static boolean effect_allowed_by_environment(
	short environment,
	struct location const *location,
	real_point3d const *world_point);

// effect_part_allowed_by_disposition: both arguments are passed in registers
static boolean effect_part_allowed_by_disposition(
	boolean nonviolent,
	short disposition);

// effect_get_node_matrix: effect is passed in ecx and the designator in ax
static real_matrix4x3 *effect_get_node_matrix(
	struct effect_datum const *effect,
	short node_designator);

static real effect_evaluate_function_integral(
	short function_index,
	real fraction);

// effect_build_location: marker is passed in eax
static long effect_build_location(
	struct effect_datum *effect,
	struct object_marker const *marker,
	short location_index,
	boolean first_person_weapon);

// effect_build_locations: effect is passed in ebx
static void effect_build_locations(
	struct effect_datum *effect,
	short (*get_markers_by_name)(
		long object_index,
		char const *name,
		struct object_marker *markers,
		short maximum_marker_count));

static unsigned long *effect_get_random_seed(
	long definition_index);
static void effect_set_event(
	long effect_index,
	short event_index);

/* ---------- globals */

extern struct data_array *effect_data;
struct data_array *effect_location_data;

/* port: an effect's locations on a first-person weapon, and the local
player whose weapon it is, kept apart from the effect's: they are made and
deleted as the renderer shows or hides the weapon (first_person_weapon_draw),
and only the particles drawn from that player's eyes are placed at them
(effect_location_get_next_instance). In the effect's own locations they
took identifiers of its array, which the ticks keep, so the game state
parted with whether a frame was drawn (a demo recorded with the renderer
on, played back without it). The effects, their locations and their
parts are the same whether the weapon is drawn or not; these two are
outside the game state (the process's memory: a saved game's layout, size
and allocations' checksum as before them), the ticks never read them but
to place those particles, and a game state written over as a whole puts
them right (effects_port_game_state_rewritten). */
#ifdef HALO_PORT_MAXIMUM_EFFECT_FIRST_PERSON_LOCATIONS
#define MAXIMUM_EFFECT_FIRST_PERSON_LOCATIONS HALO_PORT_MAXIMUM_EFFECT_FIRST_PERSON_LOCATIONS
#else
#define MAXIMUM_EFFECT_FIRST_PERSON_LOCATIONS 512
#endif

struct effect_first_person
{
	/* the effect's identifier (its datum's), 0 when the slot is free */
	short identifier;
	short local_player_index;
	long location_datum_indices[MAXIMUM_EFFECT_LOCATIONS];
};

static struct effect_first_person effect_first_person_slots[HALO_PORT_MAXIMUM_EFFECTS];
static struct effect_first_person *effect_first_persons;
static struct data_array *effect_first_person_location_data;

/* port: the particles' effects (one a particle makes as it dies or strikes:
particles.c's particle_effect_new and its material effects), and their
locations. The particles move by the frames (game_frame), so the effects
they made in the game state's array took its slots and identifiers as the
frames went: at another frame rate, another count of them, and the ticks'
own effects after them in other slots, so the game played at another frame
rate was another game (OpenH1 #1233). They are the frames' now: arrays of
the process's, outside the game state (a saved game's layout and size as
before), which effect_data and effect_location_data point at while a
particle makes one (effects_port_particles_begin) and while the frames move
them (effects_port_particles_update), with the frame's time as the
particles. Such an effect makes no objects, damage or lights (effect_allocate
refuses one that must be deterministic), nor first-person locations. */
#ifdef HALO_PORT_MAXIMUM_PARTICLE_EFFECTS
#define MAXIMUM_PARTICLE_EFFECTS HALO_PORT_MAXIMUM_PARTICLE_EFFECTS
#else
#define MAXIMUM_PARTICLE_EFFECTS 512
#endif
#ifdef HALO_PORT_MAXIMUM_PARTICLE_EFFECT_LOCATIONS
#define MAXIMUM_PARTICLE_EFFECT_LOCATIONS HALO_PORT_MAXIMUM_PARTICLE_EFFECT_LOCATIONS
#else
#define MAXIMUM_PARTICLE_EFFECT_LOCATIONS 1024
#endif

static struct data_array *effect_particle_data;
static struct data_array *effect_particle_location_data;
/* the game state's two, while the particles' stand in for them */
static struct data_array *effect_game_state_data;
static struct data_array *effect_game_state_location_data;
static boolean effects_particles_active = FALSE;

boolean effects_corpse_nonviolent = TRUE;

boolean debug_effects_nonviolent = FALSE;

/* the effect marker list the effect_new_*_from_markers entry points hand to
effect_marker_list_get_markers_by_name (January's own name for this static is unrecovered) */
static struct effect_marker_list const *global_effect_marker_list;

static struct profile_section effects_update_section = {"effects_update", NONE, TRUE};

/* ---------- public code */

void effects_initialize(
	void)
{
	/* the native builds' larger effect pools (halo_port_capacity.h); a full
	pool drops deterministic effects, damage included */
	effect_data = game_state_data_new("effect", HALO_PORT_MAXIMUM_EFFECTS, 0xFC);
	effect_location_data = game_state_data_new("effect location", HALO_PORT_MAXIMUM_EFFECT_LOCATIONS, 0x3C);
	/* port: (the first-person weapons' locations, the frames': not the
	game state's, data_new's and an array of the process's) */
	effect_first_persons = effect_first_person_slots;
	effect_first_person_location_data = data_new(
		"effect first person location", MAXIMUM_EFFECT_FIRST_PERSON_LOCATIONS, 0x3C);
	/* port: (the particles' effects, the frames': effect_particle_data) */
	effect_particle_data = data_new("particle effect", MAXIMUM_PARTICLE_EFFECTS, 0xFC);
	effect_particle_location_data = data_new(
		"particle effect location", MAXIMUM_PARTICLE_EFFECT_LOCATIONS, 0x3C);
	if (!effect_data || !effect_location_data || !effect_first_persons || !effect_first_person_location_data ||
		!effect_particle_data || !effect_particle_location_data)
		error(_error_immediate, "couldn't allocate effect globals");

	return;
}

void effects_initialize_for_new_map(
	void)
{
	long index;

	data_make_valid(effect_data);
	data_make_valid(effect_location_data);
	data_make_valid(effect_first_person_location_data);
	data_make_valid(effect_particle_data);
	data_make_valid(effect_particle_location_data);
	for (index = 0; index < HALO_PORT_MAXIMUM_EFFECTS; index++)
	{
		effect_first_persons[index].identifier = 0;
		effect_first_persons[index].local_player_index = NONE;
	}

	return;
}

void effects_dispose_from_old_map(
	void)
{
	data_make_invalid(effect_data);
	data_make_invalid(effect_location_data);
	data_make_invalid(effect_first_person_location_data);
	data_make_invalid(effect_particle_data);
	data_make_invalid(effect_particle_location_data);

	return;
}

void effects_dispose(
	void)
{
	if (effect_data)
		effect_data = NULL;
	if (effect_location_data)
		effect_location_data = NULL;
	effect_first_persons = NULL;
	if (effect_first_person_location_data)
		data_dispose(effect_first_person_location_data);
	effect_first_person_location_data = NULL;
	if (effect_particle_data)
		data_dispose(effect_particle_data);
	effect_particle_data = NULL;
	if (effect_particle_location_data)
		data_dispose(effect_particle_location_data);
	effect_particle_location_data = NULL;

	return;
}

/* port: the game state written over as a whole (a saved game, a
checkpoint's revert, a core, a demo's snapshot or tick: game_state.c's
game_state_port_rewritten): the first-person slots, outside it, were the
state's before it, whatever its effects' identifiers are now. All of them
freed, never walked again, and each first-person weapon the state now has
shown given its effects' locations again, as showing it does
(first_person_weapons_port_effects_restart): the weapon's own state says
it is shown already, so its next frame would not */
void effects_port_game_state_rewritten(
	void)
{
	long index;

	if (!effect_first_persons || !effect_first_person_location_data)
		return;
	for (index = 0; index < HALO_PORT_MAXIMUM_EFFECTS; index++)
	{
		effect_first_persons[index].identifier = 0;
		effect_first_persons[index].local_player_index = NONE;
	}
	data_delete_all(effect_first_person_location_data);
	first_person_weapons_port_effects_restart();

	return;
}

/* port: an effect's first-person slot (effect_first_person, above): its
own, or NULL when it has none (another effect's, before it, in that slot) */
static struct effect_first_person *effect_first_person_try_and_get(
	long effect_index)
{
	struct effect_first_person *first_person;
	short identifier = (short)(effect_index >> 16);

	/* (a particle's effect has none: effect_particle_data) */
	if (effect_index == NONE || !effect_first_persons || !identifier || effects_particles_active)
		return NULL;
	first_person = &effect_first_persons[(short)effect_index];
	return first_person->identifier == identifier ? first_person : NULL;
}

/* ... the slot of an effect's datum */
static struct effect_first_person *effect_first_person_of(
	struct effect_datum const *effect)
{
	long absolute_index = (long)(((char const *)effect - (char const *)effect_data->data) / effect_data->size);
	struct effect_first_person *first_person;

	if (!effect_first_persons || !effect->header.identifier || effects_particles_active)
		return NULL;
	first_person = &effect_first_persons[absolute_index];
	return first_person->identifier == effect->header.identifier ? first_person : NULL;
}

/* the local player whose first-person weapon an effect's particles are
also drawn at, or NONE */
static short effect_local_player_index(
	struct effect_datum const *effect)
{
	struct effect_first_person const *first_person =
		effect_first_person_of(effect);

	return first_person ? first_person->local_player_index : NONE;
}

/* the first-person locations of a slot deleted, and the slot freed (an
effect deleted, or one new in its slot: an effect the frames' slot outlived,
its game state put back or rewritten) */
static void effect_first_person_free(
	short absolute_index)
{
	struct effect_first_person *first_person = &effect_first_persons[absolute_index];
	short location_index;

	/* (a particle's effect's slot is another's: effect_particle_data) */
	if (!first_person->identifier || effects_particles_active)
		return;
	for (location_index = 0; location_index < MAXIMUM_EFFECT_LOCATIONS; location_index++)
	{
		long location_datum_index = first_person->location_datum_indices[location_index];
		struct effect_location_datum *location;

		while (location_datum_index != NONE &&
			(location = (struct effect_location_datum *)datum_try_and_get(
				effect_first_person_location_data, location_datum_index)) != NULL)
		{
			long next = location->next_instance_location_index;

			datum_delete(effect_first_person_location_data, location_datum_index);
			location_datum_index = next;
		}
		first_person->location_datum_indices[location_index] = NONE;
	}
	first_person->identifier = 0;
	first_person->local_player_index = NONE;
}

/* an effect's slot, taken for it (empty, its player's) */
static struct effect_first_person *effect_first_person_new(
	long effect_index,
	short local_player_index)
{
	struct effect_first_person *first_person = effect_first_person_try_and_get(effect_index);
	short location_index;

	if (!first_person)
	{
		effect_first_person_free((short)effect_index);
		first_person = &effect_first_persons[(short)effect_index];
		first_person->identifier = (short)(effect_index >> 16);
		for (location_index = 0; location_index < MAXIMUM_EFFECT_LOCATIONS; location_index++)
			first_person->location_datum_indices[location_index] = NONE;
	}
	first_person->local_player_index = local_player_index;
	return first_person;
}

void effect_delete(
	long effect_index)
{
	struct effect_datum *effect = effect_try_and_get(effect_index);

	if (effect)
	{
		struct effect_definition *definition =
			effect_definition_get(effect->definition_index);
		short location_index;
		/* port: no more locations than the effect holds (the map's count) */
		short location_count = (short)MIN(
			definition->locations.count,
			(long)NUMBEROF(effect->location_datum_indices));

		for (location_index = 0;
			location_index < location_count;
			location_index++)
		{
			struct effect_location_datum *location;
			long location_datum_index;

			/* datum_delete only clears the header identifier in the fixed data array;
			January therefore reads the still-backed link while advancing the loop. */
			for (location_datum_index = effect->location_datum_indices[location_index];
				location_datum_index != NONE;
				location_datum_index = location->next_instance_location_index)
			{
				location = effect_location_get(location_datum_index);
				datum_delete(effect_location_data, location_datum_index);
			}
		}

		/* port: (and its first-person locations) */
		if (effect_first_person_try_and_get(effect_index))
			effect_first_person_free((short)effect_index);
		datum_delete(effect_data, effect_index);
	}

	return;
}

/* port: a client checkpoint boundary retires delayed damage and object
creation from its discarded prediction. Use the same validated part classes
as effect_generate_part; the deterministic flag also covers harmless lights. */
void effects_discard_gameplay(void)
{
	long effect_index;

	if (!effect_data || !effect_data->valid)
		return;
	for (effect_index = data_next_index(effect_data, NONE);
		effect_index != NONE;
		effect_index = data_next_index(effect_data, effect_index))
	{
		struct effect_definition *definition = effect_definition_get(effect_get(effect_index)->definition_index);
		boolean gameplay = FALSE;
		short event_index;

		for (event_index = 0; event_index < definition->events.count && !gameplay; event_index++)
		{
			struct effect_event_definition *event = TAG_BLOCK_GET_ELEMENT(
				&definition->events, event_index, struct effect_event_definition);
			short part_index;

			for (part_index = 0; part_index < event->parts.count; part_index++)
			{
				struct effect_part_definition *part = TAG_BLOCK_GET_ELEMENT(
					&event->parts, part_index, struct effect_part_definition);

				if (part->reference.index != NONE && (part->runtime_base_class_tag == OBJECT_DEFINITION_TAG ||
					part->runtime_base_class_tag == DAMAGE_EFFECT_DEFINITION_TAG))
				{
					gameplay = TRUE;
					break;
				}
			}
		}
		if (gameplay)
			effect_delete(effect_index);
	}
}

long effect_new_attached_from_markers(
	long definition_index,
	long owner_object_index,
	long object_index,
	short node_index,
	short marker_count,
	char const **marker_names,
	real_point3d const *marker_points,
	real_vector3d const *marker_forwards,
	real scale_a,
	real scale_b,
	real_rgb_color const *color,
	struct effect_vector_field const *impulse_field)
{
	long effect_index;

	match_assert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		375,
		object_index!=NONE);
	match_assert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		377,
		marker_count>0);
	match_assert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		379,
		marker_points);
	match_assert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		380,
		marker_forwards);
	match_vassert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		381,
		scale_a>=0.f && scale_a<=1.f,
		csprintf(temporary, "scale_a %f not in [0,1]", scale_a));
	match_vassert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		382,
		scale_b>=0.f && scale_b<=1.f,
		csprintf(temporary, "scale_b %f not in [0,1]", scale_b));

	effect_index = effect_allocate(definition_index, owner_object_index, TRUE);
	if (effect_index != NONE)
	{
		struct effect_datum *effect = effect_get(effect_index);
		struct effect_marker_list marker_list;

		impulse_effect_initialize(effect, scale_a, scale_b, color, impulse_field);

		effect->object_index = object_index;

		if (effects_corpse_nonviolent &&
			effects_object_is_corpse(effect->object_index))
		{
			SET_FLAG(effect->header.flags, _effect_nonviolent_bit, TRUE);
		}

		if (debug_effects_nonviolent)
		{
			struct object_datum *object = object_try_and_get(object_index);

			error(
				_error_silent,
				"created %sviolent %s on %s",
				TEST_FLAG(effect->header.flags, _effect_nonviolent_bit) ? "non" : "",
				tag_name_strip_path(tag_get_name(definition_index)),
				object == NULL
					? "<none>"
					: tag_name_strip_path(
						tag_get_name(object->definition_index)));
		}

		marker_list.count = marker_count;
		marker_list.names = marker_names;
		marker_list.points = marker_points;
		marker_list.forwards = marker_forwards;
		marker_list.node_index = node_index != NONE ? node_index : 0;
		marker_list.node_matrix =
			object_get_node_matrix(object_index, marker_list.node_index);

		global_effect_marker_list = &marker_list;
		csmemset(
			effect->location_datum_indices,
			NONE,
			sizeof(effect->location_datum_indices));
		effect_build_locations(effect, effect_marker_list_get_markers_by_name);

		effect_update(effect_index, 0.0f);
	}

	return effect_index;
}

long effect_new_unattached_from_markers(
	long definition_index,
	long owner_object_index,
	real_vector3d const *translational_velocity,
	short marker_count,
	char const **marker_names,
	real_point3d const *marker_points,
	real_vector3d const *marker_forwards,
	real scale_a,
	real scale_b,
	real_rgb_color const *color,
	struct effect_vector_field const *impulse_field,
	boolean can_be_deterministic)
{
	long effect_index;

	match_assert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		448,
		!translational_velocity || valid_real_vector3d(translational_velocity));
	match_assert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		449,
		marker_count>0);
	match_assert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		451,
		marker_points);
	match_assert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		452,
		marker_forwards);
	match_vassert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		453,
		scale_a>=0.f && scale_a<=1.f,
		csprintf(temporary, "scale_a %f not in [0,1]", scale_a));
	match_vassert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		454,
		scale_b>=0.f && scale_b<=1.f,
		csprintf(temporary, "scale_b %f not in [0,1]", scale_b));

	effect_index = effect_allocate(
		definition_index,
		owner_object_index,
		can_be_deterministic);
	if (effect_index != NONE)
	{
		struct effect_datum *effect = effect_get(effect_index);
		struct effect_marker_list marker_list;

		impulse_effect_initialize(effect, scale_a, scale_b, color, impulse_field);

		effect->object_index = NONE;

		marker_list.count = marker_count;
		marker_list.names = marker_names;
		marker_list.points = marker_points;
		marker_list.forwards = marker_forwards;
		marker_list.node_index = NONE;
		marker_list.node_matrix = NULL;

		scenario_location_from_point(&effect->location, marker_points);

		effect->velocity = translational_velocity
			? *translational_velocity
			: *global_zero_vector3d;

		global_effect_marker_list = &marker_list;
		csmemset(
			effect->location_datum_indices,
			NONE,
			sizeof(effect->location_datum_indices));
		effect_build_locations(effect, effect_marker_list_get_markers_by_name);

		effect_update(effect_index, 0.0f);
	}

	return effect_index;
}

long effect_new_from_object(
	long definition_index,
	long owner_object_index,
	long object_index,
	short force_local_player_index,
	real scale_a,
	real scale_b,
	real_rgb_color const *color,
	struct effect_vector_field const *impulse_field)
{
	long effect_index;

	match_assert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		305,
		object_index!=NONE);
	match_vassert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		306,
		scale_a>=0.f && scale_a<=1.f,
		csprintf(temporary, "scale_a %f not in [0,1]", scale_a));
	match_vassert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		307,
		scale_b>=0.f && scale_b<=1.f,
		csprintf(temporary, "scale_b %f not in [0,1]", scale_b));

	effect_index = effect_allocate(definition_index, owner_object_index, TRUE);
	if (effect_index != NONE)
	{
		struct effect_datum *effect = effect_get(effect_index);
		short local_player_index;

		impulse_effect_initialize(effect, scale_a, scale_b, color, impulse_field);

		effect->object_index = object_index;
		/* port: the weapon's player kept with its first-person locations,
		the frames' (effect_first_person): the effect's own is NONE */
		local_player_index = (short)first_person_weapon_get_local_index(object_index);

		if (effects_corpse_nonviolent &&
			effects_object_is_corpse(effect->object_index))
		{
			SET_FLAG(effect->header.flags, _effect_nonviolent_bit, TRUE);
		}

		if (debug_effects_nonviolent)
		{
			struct object_datum *object = object_try_and_get(object_index);

			error(
				_error_silent,
				"created %sviolent %s on %s",
				TEST_FLAG(effect->header.flags, _effect_nonviolent_bit) ? "non" : "",
				tag_name_strip_path(tag_get_name(definition_index)),
				object == NULL
					? "<none>"
					: tag_name_strip_path(
						tag_get_name(object->definition_index)));
		}

		csmemset(
			effect->location_datum_indices,
			NONE,
			sizeof(effect->location_datum_indices));

		effect_build_locations(effect, object_get_marker_by_name);
		if (local_player_index != NONE)
		{
			effect_first_person_new(effect_index, local_player_index);
			effect_build_locations(effect, first_person_weapon_get_marker_by_name);
		}

		if (force_local_player_index != NONE)
			effect_first_person_new(effect_index, force_local_player_index);

		effect_update(effect_index, 0.0f);
	}

	return effect_index;
}

long effect_new_looping(
	long definition_index,
	long object_index,
	short scale_a_function_index,
	short scale_b_function_index,
	short change_color_index)
{
	long effect_index;

	match_assert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		249,
		object_index!=NONE);

	effect_index = effect_allocate(definition_index, object_index, TRUE);
	if (effect_index != NONE)
	{
		struct effect_datum *effect = effect_get(effect_index);
		/* port: (the frames', as in effect_new_from_object) */
		short local_player_index = (short)first_person_weapon_get_local_index(object_index);

		effect->object_index = object_index;
		effect->scale_a_function_index = scale_a_function_index;
		effect->scale_b_function_index = scale_b_function_index;
		/* port: the index is the map's attachment's (its change color less
		one): one the object has no change color for is none (white), and
		said once */
		if (change_color_index != NONE &&
			!VALID_INDEX(change_color_index, NUMBER_OF_OBJECT_CHANGE_COLORS))
		{
			static boolean bad_change_color_reported = FALSE;

			if (!bad_change_color_reported)
			{
				bad_change_color_reported = TRUE;
				error(
					_error_silent,
					"effect %s is attached with change color %d (of %d)",
					tag_get_name(definition_index),
					change_color_index,
					NUMBER_OF_OBJECT_CHANGE_COLORS);
			}
			change_color_index = NONE;
		}
		effect->change_color_index = change_color_index;
		effect->impulse_field.translational_function = NULL;
		effect->impulse_field.angular_function = NULL;

		if (change_color_index == NONE)
			effect->color = *global_real_rgb_white;

		SET_FLAG(effect->header.flags, _effect_loop_bit, TRUE);
		csmemset(
			effect->location_datum_indices,
			NONE,
			sizeof(effect->location_datum_indices));

		effect_build_locations(effect, object_get_marker_by_name);
		if (local_player_index != NONE)
		{
			effect_first_person_new(effect_index, local_player_index);
			effect_build_locations(effect, first_person_weapon_get_marker_by_name);
		}

		effect_update(effect_index, 0.0f);
	}

	return effect_index;
}

void effects_update(
	real dt)
{
	long effect_index;

	profile_enter(effects_update_section);

	for (effect_index = data_next_index(effect_data, NONE);
		effect_index != NONE;
		effect_index = data_next_index(effect_data, effect_index))
	{
		effect_update(effect_index, dt);
	}

	profile_exit(effects_update_section);

	return;
}

/* port: the particles' effects' arrays stand in for the game state's
(effect_particle_data, above), until effects_port_particles_end; FALSE when
they already did */
boolean effects_port_particles_begin(
	void)
{
	if (effects_particles_active || !effect_particle_data || !effect_particle_data->valid)
		return FALSE;
	effect_game_state_data = effect_data;
	effect_game_state_location_data = effect_location_data;
	effect_data = effect_particle_data;
	effect_location_data = effect_particle_location_data;
	effects_particles_active = TRUE;

	return TRUE;
}

void effects_port_particles_end(
	boolean began)
{
	if (!began)
		return;
	effect_data = effect_game_state_data;
	effect_location_data = effect_game_state_location_data;
	effects_particles_active = FALSE;

	return;
}

/* port: the particles' effects moved by a frame's time, as the particles
(game_frame), never by the ticks */
void effects_port_particles_update(
	real dt)
{
	boolean began = effects_port_particles_begin();
	long effect_index;

	if (!began)
		return;
	for (effect_index = data_next_index(effect_data, NONE);
		effect_index != NONE;
		effect_index = data_next_index(effect_data, effect_index))
	{
		effect_update(effect_index, dt);
	}
	effects_port_particles_end(began);

	return;
}

void effects_start_on_first_person_weapon(
	short local_player_index,
	long object_index)
{
	long effect_index;

	for (effect_index = data_next_index(effect_data, NONE);
		effect_index != NONE;
		effect_index = data_next_index(effect_data, effect_index))
	{
		struct effect_datum *effect = effect_get(effect_index);

		if (effect->object_index == object_index)
		{
			match_assert(
				"c:\\halo\\SOURCE\\effects\\effects.c",
				585,
				effect_local_player_index(effect)==NONE);

			/* port: in the effect's first-person slot (effect_first_person),
			the frames': the effect itself is as it was */
			effect_first_person_new(effect_index, local_player_index);
			effect_build_locations(
				effect,
				first_person_weapon_get_marker_by_name);
		}
	}

	return;
}

void effects_stop_on_first_person_weapon(
	short local_player_index)
{
	long effect_index;

	for (effect_index = data_next_index(effect_data, NONE);
		effect_index != NONE;
		effect_index = data_next_index(effect_data, effect_index))
	{
		/* port: its first-person locations, and its player, are its
		first-person slot's (effect_first_person): only they go */
		if (effect_local_player_index(effect_get(effect_index)) == local_player_index)
			effect_first_person_free((short)effect_index);
	}

	return;
}

void effects_information_get(
	struct effects_information *information)
{
	long effect_index;

	information->effect_count = effect_data->actual_count;
	information->location_count = effect_location_data->actual_count;
	information->active_effect_count = 0;

	for (effect_index = data_next_index(effect_data, NONE);
		effect_index != NONE;
		effect_index = data_next_index(effect_data, effect_index))
	{
		short flags = ((struct effect_datum_header *)datum_get(
			effect_data,
			effect_index))->flags;
		if (!TEST_FLAG(flags, _effect_stopped_bit) &&
			!TEST_FLAG(flags, _effect_invisible_bit))
		{
			information->active_effect_count++;
		}
	}

	return;
}

void effects_disconnect_from_structure_bsp(
	void)
{
	return;
}

void effects_reconnect_to_structure_bsp(
	void)
{
	long effect_index;

	for (effect_index = data_next_index(effect_data, NONE);
		effect_index != NONE;
		effect_index = data_next_index(effect_data, effect_index))
	{
		struct effect_datum *effect = effect_get(effect_index);

		if (effect->object_index == NONE)
		{
			long location_datum_index = effect->location_datum_indices[0];
			struct effect_location_datum *instance = NULL;

			if (location_datum_index != NONE)
			{
				instance = effect_location_get(location_datum_index);
				location_datum_index = instance->next_instance_location_index;
				if (instance->node_designator != NONE &&
					TEST_FLAG(instance->node_designator, _effect_location_first_person_bit))
				{
					instance = effect_location_get_next_instance(
						effect,
						&location_datum_index,
						0);
				}
			}

			if (instance)
			{
				scenario_location_from_point(
					&effect->location,
					&instance->matrix.position);
			}
			else
			{
				effect_delete(effect_index);
			}
		}
	}

	return;
}

/* port: whether an effect's particles of this camera mode go at its
first-person weapon's locations (the player's eyes it is drawn from)
rather than the object's */
static boolean effect_camera_mode_first_person(
	struct effect_datum const *effect,
	short camera_mode)
{
	return camera_mode == _effect_camera_mode_first_person_only ||
		(camera_mode == _effect_camera_mode_both &&
		effect_local_player_index(effect) != NONE &&
		local_player_count() == 1);
}

/* port: the first instance of an effect's location that
effect_location_get_next_instance walks for this camera mode: the
object's, or the first-person weapon's (effect_first_person) */
static long effect_location_first_instance(
	struct effect_datum const *effect,
	short location_index,
	short camera_mode)
{
	if (effect_camera_mode_first_person(effect, camera_mode))
	{
		struct effect_first_person const *first_person =
			effect_first_person_of(effect);

		return first_person ? first_person->location_datum_indices[location_index] : NONE;
	}
	return effect->location_datum_indices[location_index];
}

static struct effect_location_datum *effect_location_get_next_instance(
	struct effect_datum const *effect,
	long *location_datum_index,
	short camera_mode)
{
	struct effect_location_datum *location = NULL;

	match_assert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		1766,
		effect);
	match_assert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		1767,
		location_datum_index);

	if (*location_datum_index != NONE)
	{
		/* port: a first-person camera mode walks the effect's first-person
		locations (effect_first_person), the frames', which
		effect_location_first_instance began it on */
		boolean first_person = effect_camera_mode_first_person(effect, camera_mode);

		location = first_person
			? (struct effect_location_datum *)datum_try_and_get(
				effect_first_person_location_data, *location_datum_index)
			: effect_location_get(*location_datum_index);
		if (!location)
		{
			*location_datum_index = NONE;
			return NULL;
		}
		*location_datum_index = location->next_instance_location_index;

		if (first_person)
		{
			if (location->node_designator == NONE ||
				!TEST_FLAG(location->node_designator, _effect_location_first_person_bit))
			{
				location = effect_location_get_next_instance(
					effect,
					location_datum_index,
					camera_mode);
			}
		}
		else
		{
			if (location->node_designator != NONE &&
				TEST_FLAG(location->node_designator, _effect_location_first_person_bit))
			{
				location = effect_location_get_next_instance(
					effect,
					location_datum_index,
					camera_mode);
			}
		}
	}

	return location;
}

void effect_stop(
	long effect_index,
	boolean and_delete)
{
	struct effect_datum *effect = effect_try_and_get(effect_index);

	if (effect)
	{
		struct effect_definition *definition =
			effect_definition_get(effect->definition_index);

		if (TEST_FLAG(effect->header.flags, _effect_loop_bit))
		{
			short stop_event_index;

			SET_FLAG(effect->header.flags, _effect_delete_on_stop_bit, and_delete);

			stop_event_index = definition->loop_stop_index;
			if (stop_event_index < 0 ||
				stop_event_index + 1 >= definition->events.count)
			{
				SET_FLAG(effect->header.flags, _effect_stopped_bit, TRUE);
			}
			else
			{
				effect_set_event(effect_index, (short)(stop_event_index + 1));
				SET_FLAG(effect->header.flags, _effect_stopping_bit, TRUE);
			}
		}
		else
		{
			effect_delete(effect_index);
		}
	}

	return;
}

boolean dangerous_effects_near_player(
	void)
{
	long effect_index;

	for (effect_index = data_next_index(effect_data, NONE);
		effect_index != NONE;
		effect_index = data_next_index(effect_data, effect_index))
	{
		struct effect_datum *effect = effect_get(effect_index);
		struct effect_definition *definition =
			effect_definition_get(effect->definition_index);

		if (!TEST_FLAG(effect->header.flags, _effect_stopped_bit) &&
			definition->runtime_danger_radius != 0.0f)
		{
			struct data_iterator iterator;
			struct player_datum *player;

			data_iterator_new(&iterator, player_data);
			while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
			{
				if (player->unit_index != NONE)
				{
					struct object_datum *unit = object_get(player->unit_index);
					long location_datum_index = effect->location_datum_indices[0];
					struct effect_location_datum *instance;

					while ((instance = effect_location_get_next_instance(
						effect,
						&location_datum_index,
						_effect_camera_mode_independent_of_camera_mode)) != NULL)
					{
						real_point3d position;

						if (instance->node_designator != NONE)
						{
							real_matrix4x3 *node_matrix;

							if (TEST_FLAG(
								instance->node_designator,
								_effect_location_first_person_bit))
							{
								node_matrix = first_person_weapon_get_node_matrix(
									effect_local_player_index(effect),
									(short)(instance->node_designator &
										(FLAG(_effect_location_first_person_bit) - 1)));
							}
							else
							{
								node_matrix = object_get_node_matrix(
									effect->object_index,
									(short)(instance->node_designator &
										(FLAG(_effect_location_first_person_bit) - 1)));
							}

							matrix4x3_transform_point(
								node_matrix,
								&instance->matrix.position,
								&position);
						}
						else
						{
							position = instance->matrix.position;
						}

						if (point_in_sphere(
							&unit->object.bounding_sphere_center,
							&position,
							unit->object.bounding_sphere_radius +
								definition->runtime_danger_radius))
						{
							return TRUE;
						}
					}
				}
			}
		}
	}

	return FALSE;
}

real real_local_random(
	void)
{
	real result = real_seed_random(get_global_local_random_seed_address());

	return result;
}

/* ---------- private code */


static void effect_marker_list_get_marker(
	struct object_marker *marker,
	struct effect_marker_list const *marker_list,
	short effect_marker_index)
{
	real_point3d point;
	real_vector3d forward;
	real_vector3d up;

	match_assert(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		1120,
		effect_marker_index>=0 && effect_marker_index<marker_list->count);
	match_assert_valid_real_normal3d(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		1121,
		&marker_list->forwards[effect_marker_index]);

	marker->node_index = marker_list->node_index;

	if (marker_list->node_matrix)
	{
		matrix4x3_inverse_transform_point(
			marker_list->node_matrix,
			&marker_list->points[effect_marker_index],
			&point);
		matrix4x3_inverse_transform_normal(
			marker_list->node_matrix,
			&marker_list->forwards[effect_marker_index],
			&forward);
	}
	else
	{
		point = marker_list->points[effect_marker_index];
		forward = marker_list->forwards[effect_marker_index];
	}

	match_assert_valid_real_normal3d(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		1136,
		&forward);

	perpendicular3d(&forward, &up);
	normalize3d(&up);
	matrix4x3_from_point_and_vectors(&marker->node_matrix, &point, &forward, &up);

	return;
}

static short effect_marker_list_get_markers_by_name(
	long object_index,
	char const *name,
	struct object_marker *markers,
	short maximum_marker_count)
{
	short marker_count = 0;

	if (global_effect_marker_list->names && csstrlen(name))
	{
		short marker_index;

		for (marker_index = 0;
			marker_count < maximum_marker_count;
			marker_index++)
		{
			if (marker_index >= global_effect_marker_list->count)
				break;

			if (csstrcmp(name, global_effect_marker_list->names[marker_index]) == 0)
			{
				struct object_marker *marker = &markers[marker_count++];

				effect_marker_list_get_marker(
					marker,
					global_effect_marker_list,
					marker_index);
			}
		}
	}

	if (marker_count == 0)
	{
		effect_marker_list_get_marker(markers, global_effect_marker_list, 0);
		marker_count = 1;
	}

	return marker_count;
}

static boolean effects_object_is_corpse(
	long object_index)
{
	boolean is_corpse = FALSE;
	struct biped_datum *unit = biped_try_and_get(object_index);

	if (unit && TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
	{
		is_corpse = unit->unit.time_of_death != NONE &&
			unit->unit.time_of_death + CORPSE_SETTLING_TIME < game_time_get();
	}

	return is_corpse;
}

static long effect_allocate(
	long definition_index,
	long owner_object_index,
	boolean can_be_deterministic)
{
	long effect_index = NONE;

	if (!game_in_editor() && definition_index != NONE)
	{
		struct effect_definition *definition =
			effect_definition_get(definition_index);

		if (!can_be_deterministic && TEST_FLAG(
			definition->flags,
			_effect_definition_must_be_deterministic_bit))
		{
			error(
				_error_silent,
				"cannot create objects, lights, or damage from an effect created by particles.");
		}
		else if (definition->events.count > 0)
		{
			effect_index = datum_new(effect_data);

			if (effect_index == NONE && TEST_FLAG(
				definition->flags,
				_effect_definition_must_be_deterministic_bit))
			{
				for (effect_index = data_next_index(effect_data, NONE);
					effect_index != NONE;
					effect_index = data_next_index(effect_data, effect_index))
				{
					if (!TEST_FLAG(
						effect_definition_get(
							effect_get(effect_index)->definition_index)->flags,
						_effect_definition_must_be_deterministic_bit))
					{
						datum_delete(effect_data, effect_index);
						effect_index = datum_new(effect_data);
						match_assert(
							"c:\\halo\\SOURCE\\effects\\effects.c",
							941,
							effect_index!=NONE);
						break;
					}
				}
				/* port: nothing to push out: an exact effect is lost, which is
				counted apart (port/linux/game/pool_watch.c) */
				if (effect_index == NONE)
					pool_watch_effect_lost();
			}

			if (effect_index != NONE)
			{
				struct effect_datum *effect = effect_get(effect_index);

				effect->definition_index = definition_index;
				effect->owner_object_index = owner_object_index;
				effect->local_player_index = NONE;
				/* port: (an effect before it in its first-person slot, which
				the frames' slots outlived) */
				effect_first_person_free((short)effect_index);
				effect->header.flags = 0;

				effect_set_event(effect_index, 0);
			}
		}
	}

	return effect_index;
}

static void impulse_effect_initialize(
	struct effect_datum *effect,
	real scale_a,
	real scale_b,
	real_rgb_color const *color,
	struct effect_vector_field const *impulse_field)
{
	effect->scale_a = scale_a;
	effect->scale_b = scale_b;
	effect->color = color ? *color : *global_real_rgb_white;
	match_assert_valid_real_rgb_color(
		"c:\\halo\\SOURCE\\effects\\effects.c",
		980,
		&effect->color);

	if (impulse_field)
	{
		effect->impulse_field = *impulse_field;
	}
	else
	{
		effect->impulse_field.translational_function = NULL;
		effect->impulse_field.angular_function = NULL;
	}

	return;
}

static void effect_generate_part(
	struct effect_datum const *effect,
	struct effect_part_definition const *part_definition,
	struct effect_location_datum const *instance,
	real_point3d const *world_point,
	real_vector3d const *world_forward,
	real_vector3d const *world_up,
	real scale)
{
	real_vector3d direction;
	real_vector3d velocity;

	/* port: a particle's effect (the frames': effect_particle_data) makes no
	objects, damage or lights, which the game has as its own: its tag says it
	makes none (effect_allocate refuses one whose tag says it must be
	deterministic), and a map whose tag says otherwise has them skipped here
	rather than made by the frames */
	if (effects_particles_active &&
		(part_definition->runtime_base_class_tag == OBJECT_DEFINITION_TAG ||
			part_definition->runtime_base_class_tag == DAMAGE_EFFECT_DEFINITION_TAG ||
			part_definition->runtime_base_class_tag == LIGHT_DEFINITION_TAG))
	{
		return;
	}

	switch (part_definition->runtime_base_class_tag)
	{
		case PARTICLE_SYSTEM_DEFINITION_TAG:
		{
			real_argb_color tint;

			tint.alpha = 1.0f;
			tint.rgb = effect->color;

			effect_random_translational_velocity(
				get_global_local_random_seed_address(),
				effect,
				world_forward,
				&direction,
				&velocity,
				part_definition->velocity_lower_bound,
				part_definition->velocity_upper_bound,
				part_definition->velocity_cone_angle,
				part_definition->scale_a_flags,
				part_definition->scale_b_flags);

			velocity.i += effect->velocity.i;
			velocity.j += effect->velocity.j;
			velocity.k += effect->velocity.k;

			particle_system_new_unattached(
				part_definition->reference.index,
				world_point,
				&velocity,
				&tint,
				scale);
			break;
		}

		case SOUND_DEFINITION_TAG:
			if (effect->object_index != NONE)
			{
				short node_index = instance->node_designator;

				if (node_index != NONE)
					node_index &= (short)(FLAG(_effect_location_first_person_bit) - 1);

				object_impulse_sound_new(
					effect->object_index,
					part_definition->reference.index,
					node_index,
					&instance->matrix.position,
					&instance->matrix.forward,
					scale);
			}
			else
			{
				struct sound_location location;

				location.position = *world_point;
				location.forward = *world_forward;
				location.translational_velocity = *global_zero_vector3d;
				location.game_location = effect->location;

				unattached_impulse_sound_new(
					part_definition->reference.index,
					&location,
					scale);
			}
			break;

		case OBJECT_DEFINITION_TAG:
		{
			struct object_placement_data data;
			unsigned long *seed;

			object_placement_data_new(
				&data,
				part_definition->reference.index,
				effect->owner_object_index);

			data.position = *world_point;
			data.forward = *world_forward;
			data.up = *world_up;

			effect_random_translational_velocity(
				get_global_random_seed_address(),
				effect,
				world_forward,
				&direction,
				&data.translational_velocity,
				part_definition->velocity_lower_bound,
				part_definition->velocity_upper_bound,
				part_definition->velocity_cone_angle,
				part_definition->scale_a_flags,
				part_definition->scale_b_flags);

			data.translational_velocity.i += effect->velocity.i;
			data.translational_velocity.j += effect->velocity.j;
			data.translational_velocity.k += effect->velocity.k;

			seed = get_global_random_seed_address();
			effect_random_angular_velocity(
				seed,
				effect,
				&data.angular_velocity,
				part_definition->angular_velocity_lower_bound,
				part_definition->angular_velocity_upper_bound,
				part_definition->scale_a_flags,
				part_definition->scale_b_flags);

			object_new(&data);
			break;
		}

		case DECAL_GROUP_TAG:
		{
			real radius_modifier;

			effect_random_translational_velocity(
				get_global_local_random_seed_address(),
				effect,
				world_forward,
				&direction,
				&velocity,
				part_definition->velocity_lower_bound,
				part_definition->velocity_upper_bound,
				part_definition->velocity_cone_angle,
				part_definition->scale_a_flags,
				part_definition->scale_b_flags);

			radius_modifier = real_seed_random_range(
				get_global_local_random_seed_address(),
				part_definition->radius_modifier_lower_bound,
				part_definition->radius_modifier_upper_bound);

			decal_new(
				part_definition->reference.index,
				world_point,
				&velocity,
				radius_modifier,
				FALSE,
				NONE,
				NULL);
			break;
		}

		case DAMAGE_EFFECT_DEFINITION_TAG:
		{
			struct damage_data damage;
			struct object_datum *owner =
				object_try_and_get(effect->owner_object_index);

			damage_data_new(&damage, part_definition->reference.index);

			if (owner)
			{
				damage.owner_player_index = owner->object.owner_player_index;
				damage.owner_object_index = effect->owner_object_index;
				damage.owner_team_index = owner->object.owner_team_index;
			}

			damage.scale = scale;
			damage.location = effect->location;
			damage.origin = *world_point;
			damage.epicenter = *world_point;
			damage.direction = *world_forward;

			area_of_effect_cause_damage(&damage, NONE);

			/* port: AOE explosions near or in water emit an expanding RT shockwave
			ripple (world_rt_game.c; render-only) */
			if (damage.definition_index != NONE)
			{
				struct damage_effect_definition const *damage_def =
					damage_effect_definition_get(damage.definition_index);

				if (damage_def && damage_def->cutoff_radius > 0.35f &&
					(damage_def->damage.damage_upper_bound > 1.0f ||
						damage_def->damage.instantaneous_acceleration > 0.05f))
				{
					struct location water_loc;
					real reach;
					real water_depth;
					char const *effect_name = effect->definition_index != NONE ?
						tag_get_name(effect->definition_index) : NULL;
					char const *damage_name = tag_get_name(damage.definition_index);

					/* port: AOE detonations emit a live procedural 3D volumetric
					explosion & refractive shockwave on land, air, and water
					(world_rt_game.c; render-only) */
					halo_world_rt_blast(
						world_point->x,
						world_point->y,
						world_point->z,
						damage_def->cutoff_radius,
						damage_def->damage.damage_upper_bound,
						effect_name,
						damage_name);

					water_loc = damage.location;
					if (water_loc.cluster_index == NONE)
						scenario_location_from_point(&water_loc, world_point);
					reach = PIN(damage_def->cutoff_radius * 0.85f, 1.0f, 3.5f);
					water_depth = scenario_location_water_depth(&water_loc, world_point);
					if (water_depth > -reach && water_depth < reach)
					{
						real abs_depth = water_depth < 0.0f ? -water_depth : water_depth;
						real atten = 1.0f - abs_depth / reach;
						real radius = PIN(1.15f + 0.38f * damage_def->cutoff_radius, 1.60f, 2.50f);
						real strength = PIN(0.95f + 0.16f * damage_def->cutoff_radius, 1.00f, 1.50f) *
							(0.35f + 0.65f * atten);

						halo_world_rt_water_impact(
							world_point->x,
							world_point->y,
							world_point->z + water_depth,
							strength,
							radius);
					}
				}
			}
			break;
		}

		case LIGHT_DEFINITION_TAG:
		{
			short node_index = instance->node_designator;

			if (node_index != NONE)
				node_index &= (short)(FLAG(_effect_location_first_person_bit) - 1);

			/* port: the light's effect noted (lt_lights.c) */
			lt_lights_effect_light(light_new_unattached(
				part_definition->reference.index,
				effect->object_index,
				node_index,
				&instance->matrix.position,
				&instance->matrix.forward,
				scale));
			break;
		}

		default:
			match_vassert(
				"c:\\halo\\SOURCE\\effects\\effects.c",
				1753,
				FALSE,
				csprintf(
					temporary,
					"effect %s has a bad part %s",
					tag_get_name(effect->definition_index),
					part_definition->reference.name));
			break;
	}

	return;
}

static void effect_generate_parts(
	struct effect_datum *effect)
{
	struct effect_definition *definition =
		effect_definition_get(effect->definition_index);
	struct effect_event_definition *event = TAG_BLOCK_GET_ELEMENT(
		&definition->events,
		effect->event_index,
		struct effect_event_definition);
	short part_index;

	for (part_index = 0; part_index < event->parts.count; part_index++)
	{
		struct effect_part_definition *part = TAG_BLOCK_GET_ELEMENT(
			&event->parts,
			part_index,
			struct effect_part_definition);
		long location_datum_index;
		struct effect_location_datum *instance;

		/* port: and a location the effect holds */
		if (part->location_index < 0 ||
			part->location_index >= definition->locations.count ||
			part->location_index >= (short)NUMBEROF(effect->location_datum_indices) ||
			part->reference.index == NONE)
		{
			continue;
		}

		if (!effect_part_allowed_by_disposition(
			TEST_FLAG(effect->header.flags, _effect_nonviolent_bit),
			part->disposition))
		{
			continue;
		}

		location_datum_index = effect->location_datum_indices[part->location_index];

		while ((instance = effect_location_get_next_instance(
			effect,
			&location_datum_index,
			_effect_camera_mode_independent_of_camera_mode)) != NULL)
		{
			real_point3d world_point;
			real_vector3d world_forward;
			real_vector3d world_up;

			if (instance->node_designator != NONE)
			{
				real_matrix4x3 *node_matrix = effect_get_node_matrix(
					effect,
					instance->node_designator);

				matrix4x3_transform_point(
					node_matrix,
					&instance->matrix.position,
					&world_point);
				matrix4x3_transform_normal(
					node_matrix,
					&instance->matrix.forward,
					&world_forward);
				matrix4x3_transform_normal(
					node_matrix,
					&instance->matrix.up,
					&world_up);
			}
			else
			{
				world_point = instance->matrix.position;
				world_forward = instance->matrix.forward;
				world_up = instance->matrix.up;
			}

			if (TEST_FLAG(part->flags, _effect_part_definition_world_down_bit))
			{
				world_forward = *global_down3d;
				world_up = *global_forward3d;
			}

			if (effect_allowed_by_environment(
				part->environment,
				&effect->location,
				&world_point))
			{
				effect_generate_part(
					effect,
					part,
					instance,
					&world_point,
					&world_forward,
					&world_up,
					effect_scale(
						effect,
						1.0f,
						part->scale_a_flags,
						part->scale_b_flags,
						_effect_part_type_scale_bit));
			}
		}
	}

	return;
}

static void effect_generate_particles(
	struct effect_datum *effect)
{
	struct effect_definition *definition =
		effect_definition_get(effect->definition_index);
	struct effect_event_definition *event = TAG_BLOCK_GET_ELEMENT(
		&definition->events,
		effect->event_index,
		struct effect_event_definition);
	real last_event_fraction = effect->last_event_fraction;
	real event_fraction;
	short particle_index;

	if (effect->event_duration > 0.0f)
		event_fraction = effect->event_time / effect->event_duration;
	else
		event_fraction = 1.0f;

	/* port: no more particles than the effect counts (the map's count) */
	for (particle_index = 0;
		particle_index < event->particles.count &&
			particle_index < (short)NUMBEROF(effect->particle_counts);
		particle_index++)
	{
		struct effect_particles_definition *particles = TAG_BLOCK_GET_ELEMENT(
			&event->particles,
			particle_index,
			struct effect_particles_definition);
		short count_delta;
		long last_particle_count;
		long location_datum_index;
		struct effect_location_datum *instance;

		/* port: and a location the effect holds */
		if (particles->location_index < 0 ||
			particles->location_index >= definition->locations.count ||
			particles->location_index >= (short)NUMBEROF(effect->location_datum_indices))
		{
			continue;
		}

		if (!effect_part_allowed_by_disposition(
			TEST_FLAG(effect->header.flags, _effect_nonviolent_bit),
			particles->disposition))
		{
			continue;
		}

		last_particle_count = (long)(effect_evaluate_function_integral(
				particles->distribution_function,
				last_event_fraction) *
			effect->particle_counts[particle_index]);
		count_delta = (short)((long)(effect_evaluate_function_integral(
				particles->distribution_function,
				event_fraction) *
			effect->particle_counts[particle_index]) -
			last_particle_count);

		match_assert(
			"c:\\halo\\SOURCE\\effects\\effects.c",
			1411,
			count_delta>=0);

		if (count_delta <= 0)
			continue;

		location_datum_index = effect_location_first_instance(
			effect,
			particles->location_index,
			particles->camera_mode);
		instance = effect_location_get_next_instance(
			effect,
			&location_datum_index,
			particles->camera_mode);

		while (instance)
		{
			short instance_particle_index;

			for (instance_particle_index = 0;
				instance_particle_index < count_delta;
				instance_particle_index++)
			{
				struct new_particle_data data;
				real_vector3d random_offset;
				real_vector3d relative_offset;
				real_point3d world_point;
				real_vector3d world_direction;
				real_vector3d world_velocity;
				real emission_radius = effect_real_random_range(
					get_global_local_random_seed_address(),
					effect,
					particles->distribution_radius_lower_bound,
					particles->distribution_radius_upper_bound,
					particles->scale_a_flags,
					particles->scale_b_flags,
					_effect_particle_distribution_radius_bit);

				/* port: zeroed: a particle not attached to the object has no
				node, which was whatever the stack held, kept in its datum
				(particle_new) */
				csmemset(&data, 0, sizeof(data));
				local_random_direction3d(&random_offset);
				matrix4x3_transform_vector(
					&instance->matrix,
					&particles->offset,
					&relative_offset);

				data.position.x = instance->matrix.position.x +
					random_offset.i * emission_radius + relative_offset.i;
				data.position.y = instance->matrix.position.y +
					random_offset.j * emission_radius + relative_offset.j;
				data.position.z = instance->matrix.position.z +
					random_offset.k * emission_radius + relative_offset.k;

				effect_random_translational_velocity(
					get_global_local_random_seed_address(),
					effect,
					&particles->runtime_direction,
					&data.direction,
					&data.velocity,
					particles->velocity_lower_bound,
					particles->velocity_upper_bound,
					particles->velocity_cone_angle,
					particles->scale_a_flags,
					particles->scale_b_flags);

				matrix4x3_transform_normal(
					&instance->matrix,
					&data.direction,
					&data.direction);
				matrix4x3_transform_vector(
					&instance->matrix,
					&data.velocity,
					&data.velocity);

				if (instance->node_designator != NONE)
				{
					real_matrix4x3 *node_matrix = effect_get_node_matrix(
						effect,
						instance->node_designator);

					matrix4x3_transform_point(
						node_matrix,
						&data.position,
						&world_point);
					matrix4x3_transform_normal(
						node_matrix,
						&data.direction,
						&world_direction);
					matrix4x3_transform_vector(
						node_matrix,
						&data.velocity,
						&world_velocity);
				}
				else
				{
					world_point = data.position;
					world_direction = data.direction;
					world_velocity = data.velocity;
				}

				if (effect_allowed_by_environment(
					particles->environment,
					&effect->location,
					&world_point))
				{
					data.definition_index = particles->particle.index;

					if (TEST_FLAG(particles->flags, _effect_particle_attached_bit))
					{
						short node_index = instance->node_designator;

						if (node_index != NONE)
							node_index &= (short)(FLAG(_effect_location_first_person_bit) - 1);

						data.object_index = effect->object_index;
						data.node_index = node_index;
						data.initial_impulse = *global_zero_vector3d;
					}
					else
					{
						if (effect->impulse_field.translational_function)
						{
							effect->impulse_field.translational_function(
								&data.initial_impulse,
								&world_point,
								effect->impulse_field.user_data);
						}
						else
						{
							data.initial_impulse = *global_zero_vector3d;
						}

						data.object_index = NONE;
						data.position = world_point;
						data.direction = world_direction;
						data.velocity.i = world_velocity.i + effect->velocity.i * 30.0f;
						data.velocity.j = world_velocity.j + effect->velocity.j * 30.0f;
						data.velocity.k = world_velocity.k + effect->velocity.k * 30.0f;
					}

					data.radius = effect_real_random_range(
						get_global_local_random_seed_address(),
						effect,
						particles->radius_lower_bound,
						particles->radius_upper_bound,
						particles->scale_a_flags,
						particles->scale_b_flags,
						_effect_particle_radius_bit);
					data.angular_velocity = effect_real_random_range(
						get_global_local_random_seed_address(),
						effect,
						particles->angular_velocity_lower_bound,
						particles->angular_velocity_upper_bound,
						particles->scale_a_flags,
						particles->scale_b_flags,
						_effect_angular_velocity_bit);
					data.rotation = TEST_FLAG(
						particles->flags,
						_effect_particle_random_orientation_bit)
						? real_seed_random_range(
							get_global_local_random_seed_address(),
							0.0f,
							2.f*_pi)
						: 0.0f;

					if (TEST_FLAG(particles->scale_a_flags, _effect_particle_tint_bit) ||
						TEST_FLAG(particles->scale_b_flags, _effect_particle_tint_bit))
					{
						data.color.alpha = effect_scale(
							effect,
							1.0f,
							particles->scale_a_flags,
							particles->scale_b_flags,
							_effect_particle_tint_bit);
					}
					else
					{
						data.color.alpha = real_seed_random(
							get_global_local_random_seed_address());
					}

					rgb_colors_interpolate(
						&data.color.rgb,
						(particles->flags >> _effect_particle_tint_interpolate_hsv_bit) & 3,
						&particles->tint_lower_bound.rgb,
						&particles->tint_upper_bound.rgb,
						data.color.alpha);
					data.color.alpha =
						(1.0f - data.color.alpha) * particles->tint_lower_bound.alpha +
						particles->tint_upper_bound.alpha * data.color.alpha;

					if (TEST_FLAG(
						particles->flags,
						_effect_particle_tint_from_change_color_bit))
					{
						data.color.rgb.red *= effect->color.red;
						data.color.rgb.green *= effect->color.green;
						data.color.rgb.blue *= effect->color.blue;
					}

					data.local_player_index = effect_local_player_index(effect);
					data.attached_to_local_player = instance->node_designator != NONE &&
						TEST_FLAG(
							instance->node_designator,
							_effect_location_first_person_bit);
					data.dont_draw_first_person =
						particles->camera_mode == _effect_camera_mode_third_person_only;
					data.dont_draw_third_person =
						particles->camera_mode == _effect_camera_mode_first_person_only;

					/* port: a stream of particles left in the world by an
					object's node (a looping effect's, whose events come one
					after another, or an event's spread over its time, not the
					burst at a one-time effect's start or end): the nth of the
					tick's count made that part of the way into the frames
					drawn between this tick and the next, where the node is
					drawn then, not all at the tick's place
					(port/linux/game/render_interpolation.c) */
					if (TEST_FLAG(particles->flags, _effect_particle_attached_bit) ||
						instance->node_designator == NONE ||
						TEST_FLAG(instance->node_designator, _effect_location_first_person_bit) ||
						(!TEST_FLAG(effect->header.flags, _effect_loop_bit) &&
							(last_event_fraction < 0.0f ||
								particles->distribution_function == _effect_particle_distribution_function_start ||
								particles->distribution_function == _effect_particle_distribution_function_end)) ||
						!render_interpolation_particle_later(
							&data,
							effect->object_index,
							instance->node_designator,
							(real)instance_particle_index / count_delta))
					{
						particle_new(&data);
					}
				}
			}

			instance = effect_location_get_next_instance(
				effect,
				&location_datum_index,
				particles->camera_mode);
		}
	}

	effect->last_event_fraction = event_fraction;

	return;
}

/* port: the effect whose parts are being made told the ray-traced
lighting's light list (port/linux/game/lt_lights.c): its lights' emitter
is what the effect is seen as (its particles), render-only */
static void effect_update(
	long effect_index,
	real dt)
{
	long making = lt_lights_effect_making(effect_index);

	effect_update_body(effect_index, dt);
	lt_lights_effect_making(making);
	return;
}

static void effect_update_body(
	long effect_index,
	real dt)
{
	struct effect_datum *effect = effect_get(effect_index);
	struct effect_definition *definition =
		effect_definition_get(effect->definition_index);
	boolean visible;
	short iteration_index;

	if (effect->object_index != NONE)
	{
		struct object_datum *object =
			object_try_and_get(effect->object_index);
		struct object_datum *parent;
		long parent_object_index;

		if (!object)
		{
			effect_delete(effect_index);

			return;
		}

		parent_object_index = object_get_ultimate_parent(effect->object_index);
		parent = object_get(parent_object_index);
		if (TEST_FLAG(parent->object.flags, _object_connected_to_map_bit))
		{
			effect->location = parent->object.location;
			effect->velocity = parent->object.translational_velocity;
		}
		else
		{
			effect->location.cluster_index = NONE;
		}

		if (TEST_FLAG(effect->header.flags, _effect_loop_bit))
		{
			if (!object_get_function_value(
				effect->object_index,
				effect->scale_a_function_index,
				&effect->scale_a))
			{
				if (TEST_FLAG(
					definition->flags,
					_effect_definition_deleted_when_inactive_bit))
				{
					struct object_definition *object_definition =
						object_definition_get(object->definition_index);
					short attachment_index;
					/* port: no more than the object holds (the map's count;
					objects.c makes no more than that) */
					short attachment_count = (short)MIN(
						object_definition->object.attachments.count,
						MAXIMUM_NUMBER_OF_ATTACHMENTS_PER_OBJECT);

					for (attachment_index = 0;
						attachment_index < attachment_count;
						attachment_index++)
					{
						/* port: only an effect's slot: another type's
						index is of another array (a light's, a contrail's:
						the frames'), and may be the same number */
						if (object->object.attachment_types[attachment_index] ==
								_object_attachment_type_effect &&
							object->object.attachment_indices[attachment_index] ==
								effect_index)
						{
							object->object.attachment_indices[attachment_index] =
								NONE;
							break;
						}
					}

					effect_delete(effect_index);

					return;
				}
				else if (!TEST_FLAG(effect->header.flags, _effect_stopping_bit) &&
					!TEST_FLAG(effect->header.flags, _effect_stopped_bit))
				{
					effect_stop(effect_index, FALSE);
				}
			}
			else
			{
				word flags = effect->header.flags;

				if (TEST_FLAG(flags, _effect_stopped_bit))
				{
					if (TEST_FLAG(flags, _effect_delete_on_stop_bit))
					{
						effect_delete(effect_index);
					}
					else
					{
						effect->header.flags =
							(word)(flags & ~FLAG(_effect_stopped_bit));
						effect_set_event(effect_index, 0);
					}
				}
			}

			object_get_function_value(
				effect->object_index,
				effect->scale_b_function_index,
				&effect->scale_b);

			if (effect->change_color_index != NONE)
			{
				effect->color =
					object->object.outgoing_change_colors[effect->change_color_index];
				match_assert_valid_real_rgb_color(
					"c:\\halo\\SOURCE\\effects\\effects.c",
					1227,
					&effect->color);
			}
		}
	}

	visible = FALSE;
	if (effect->location.cluster_index != NONE)
	{
		visible = TEST_FLAG(
			definition->flags,
			_effect_definition_must_be_deterministic_bit)
			? scenario_location_potentially_visible(&effect->location)
			: scenario_location_potentially_visible_local(&effect->location);
	}

	if (!visible)
	{
		word flags = effect->header.flags;

		if (!TEST_FLAG(flags, _effect_invisible_bit))
		{
			if (TEST_FLAG(flags, _effect_loop_bit))
			{
				effect->header.flags = (word)(flags | FLAG(_effect_invisible_bit));
			}
			else
			{
				effect_delete(effect_index);

				return;
			}
		}
	}
	else
	{
		word flags = effect->header.flags;

		if (TEST_FLAG(flags, _effect_invisible_bit))
			effect->header.flags = (word)(flags & ~FLAG(_effect_invisible_bit));
	}

	for (iteration_index = 0;
		dt >= 0.0f;
		iteration_index++)
	{
		word flags = effect->header.flags;
		boolean event_completed;

		if (TEST_FLAG(flags, _effect_stopped_bit) ||
			iteration_index >= MAXIMUM_EFFECT_EVENTS_PER_UPDATE)
		{
			break;
		}

		if (effect->event_duration - effect->event_time <= dt)
		{
			dt -= effect->event_duration - effect->event_time;
			event_completed = TRUE;
			effect->event_time = effect->event_duration;
		}
		else
		{
			effect->event_time += dt;
			event_completed = FALSE;
			dt = -1.0f;
		}

		if (TEST_FLAG(flags, _effect_in_duration_bit))
		{
			short next_event_index;

			if (!TEST_FLAG(flags, _effect_invisible_bit))
			{
				/* port: at game.sim_rate 60 and 120 the particles' places and
				motion take the frames' local seed in a tick too, as the
				particles themselves do (particles.c's particle_new,
				random_math_port_begin_cosmetic): how many an effect makes at
				its locations is the frames' (a first-person weapon's are where
				the frames posed it), and the game's local seed would move
				with them. At 30 the tick's, as the original's */
				if (sim_rate_get() > TICKS_PER_SECOND)
				{
					boolean ticking = random_math_port_begin_cosmetic();

					effect_generate_particles(effect);
					random_math_port_end_cosmetic(ticking);
				}
				else
				{
					effect_generate_particles(effect);
				}
			}

			if (!event_completed)
				continue;

			if (TEST_FLAG(effect->header.flags, _effect_loop_bit) &&
				effect->event_index == definition->loop_stop_index &&
				definition->loop_start_index != NONE)
			{
				next_event_index = definition->loop_start_index;
			}
			else
			{
				next_event_index = (short)(effect->event_index + 1);
			}

			while (next_event_index < definition->events.count &&
				real_seed_random(
					effect_get_random_seed(effect->definition_index)) <
				TAG_BLOCK_GET_ELEMENT(
					&definition->events,
					next_event_index,
					struct effect_event_definition)->skip_fraction)
			{
				next_event_index++;
			}

			if (next_event_index >= definition->events.count)
			{
				word end_flags = effect->header.flags;

				if (TEST_FLAG(end_flags, _effect_loop_bit))
					effect->header.flags = (word)(end_flags | FLAG(_effect_stopped_bit));
				else
					effect_delete(effect_index);

				return;
			}

			effect_set_event(effect_index, next_event_index);
		}
		else if (event_completed)
		{
			struct effect_event_definition *event = TAG_BLOCK_GET_ELEMENT(
				&definition->events,
				effect->event_index,
				struct effect_event_definition);
			short particle_index;

			SET_FLAG(effect->header.flags, _effect_in_duration_bit, TRUE);
			effect->event_time = 0.0f;
			effect->last_event_fraction = -1.0f;
			effect->event_duration = real_seed_random_range(
				effect_get_random_seed(effect->definition_index),
				event->duration_lower_bound,
				event->duration_upper_bound);

			/* port: no more particles than the effect counts. A tag with more
			is cut to that, and said once. */
			if (event->particles.count > (long)NUMBEROF(effect->particle_counts))
			{
				error(
					_error_silent,
					"effect %s has an event with %d particles (only %d are made)",
					tag_get_name(effect->definition_index),
					event->particles.count,
					(long)NUMBEROF(effect->particle_counts));
				event->particles.count = NUMBEROF(effect->particle_counts);
			}

			for (particle_index = 0;
				particle_index < event->particles.count;
				particle_index++)
			{
				struct effect_particles_definition *particles = TAG_BLOCK_GET_ELEMENT(
					&event->particles,
					particle_index,
					struct effect_particles_definition);
				byte count = (byte)(long)effect_real_random_range(
					get_global_local_random_seed_address(),
					effect,
					particles->count_lower_bound,
					particles->count_upper_bound,
					particles->scale_a_flags,
					particles->scale_b_flags,
					_effect_particle_count_bit);

				effect->particle_counts[particle_index] = count;

				if (count > MAXIMUM_SPLIT_SCREEN_PARTICLE_COUNT)
				{
					effect->particle_counts[particle_index] = (byte)(long)
						(((real)count - MAXIMUM_SPLIT_SCREEN_PARTICLE_COUNT) /
						local_player_count() +
						MAXIMUM_SPLIT_SCREEN_PARTICLE_COUNT);
				}
			}

			if (!TEST_FLAG(effect->header.flags, _effect_invisible_bit))
				effect_generate_parts(effect);
		}
	}

	return;
}

static real effect_scale(
	struct effect_datum const *effect,
	real value,
	unsigned long scale_a_flags,
	unsigned long scale_b_flags,
	short bit_index)
{
	real scaled_value = value;

	if (TEST_FLAG(scale_a_flags, bit_index))
		scaled_value *= effect->scale_a;
	if (TEST_FLAG(scale_b_flags, bit_index))
		scaled_value *= effect->scale_b;

	return scaled_value;
}

static real effect_real_random_range(
	unsigned long *seed,
	struct effect_datum const *effect,
	real lower_bound,
	real upper_bound,
	unsigned long scale_a_flags,
	unsigned long scale_b_flags,
	short first_bit_index)
{
	real base = effect_scale(
		effect,
		lower_bound,
		scale_a_flags,
		scale_b_flags,
		first_bit_index);
	real range = effect_scale(
		effect,
		upper_bound - lower_bound,
		scale_a_flags,
		scale_b_flags,
		(short)(first_bit_index + 1));

	return real_seed_random_range(seed, 0.0f, range) + base;
}

static void effect_random_translational_velocity(
	unsigned long *seed,
	struct effect_datum const *effect,
	real_vector3d const *forward,
	real_vector3d *direction,
	real_vector3d *velocity,
	real lower_bound,
	real upper_bound,
	real cone_angle,
	unsigned long scale_a_flags,
	unsigned long scale_b_flags)
{
	real magnitude = effect_real_random_range(
		seed,
		effect,
		lower_bound,
		upper_bound,
		scale_a_flags,
		scale_b_flags,
		_effect_velocity_bit);
	real angle;

	cone_angle = effect_scale(
		effect,
		cone_angle,
		scale_a_flags,
		scale_b_flags,
		_effect_velocity_cone_bit);
	angle = real_seed_random(seed) * cone_angle;

	*direction = *forward;

	if (angle != 0.0f)
	{
		real_vector3d axis;

		rotate_vector_about_axis(
			direction,
			seed_random_direction3d(seed, &axis),
			(real)sin(angle),
			(real)cos(angle));
	}

	velocity->i = magnitude * direction->i;
	velocity->j = magnitude * direction->j;
	velocity->k = magnitude * direction->k;

	return;
}

static void effect_random_angular_velocity(
	unsigned long *seed,
	struct effect_datum const *effect,
	real_vector3d *velocity,
	real lower_bound,
	real upper_bound,
	unsigned long scale_a_flags,
	unsigned long scale_b_flags)
{
	real magnitude = effect_real_random_range(
		seed,
		effect,
		lower_bound,
		upper_bound,
		scale_a_flags,
		scale_b_flags,
		_effect_angular_velocity_bit);

	if (magnitude != 0.0f)
	{
		seed_random_direction3d(seed, velocity);
		velocity->i *= magnitude;
		velocity->j *= magnitude;
		velocity->k *= magnitude;
	}
	else
	{
		*velocity = *global_zero_vector3d;
	}

	return;
}

static boolean effect_allowed_by_environment(
	short environment,
	struct location const *location,
	real_point3d const *world_point)
{
	boolean allowed;

	switch (environment)
	{
		case _effect_environment_anywhere:
			allowed = TRUE;
			break;

		case _effect_environment_air:
			allowed = !scenario_location_underwater(location, world_point, NULL);
			break;

		case _effect_environment_water:
			allowed = scenario_location_underwater(location, world_point, NULL);
			break;

		case _effect_environment_vacuum:
			allowed = FALSE;
			break;

		default:
			match_vassert(
				"c:\\halo\\SOURCE\\effects\\effects.c",
				888,
				FALSE,
				NULL);
			allowed = FALSE;
			break;
	}

	return allowed;
}

static boolean effect_part_allowed_by_disposition(
	boolean nonviolent,
	short disposition)
{
	if (nonviolent)
		return disposition != _effect_disposition_violent;

	return disposition != _effect_disposition_nonviolent;
}

static real_matrix4x3 *effect_get_node_matrix(
	struct effect_datum const *effect,
	short node_designator)
{
	short node_index;

	if (node_designator != NONE &&
		TEST_FLAG(node_designator, _effect_location_first_person_bit))
	{
		return first_person_weapon_get_node_matrix(
			effect_local_player_index(effect),
			(short)(node_designator &
				(FLAG(_effect_location_first_person_bit) - 1)));
	}

	if (node_designator == NONE)
		node_index = NONE;
	else
		node_index = (short)(node_designator & (FLAG(_effect_location_first_person_bit) - 1));

	return object_get_node_matrix(effect->object_index, node_index);
}

static real effect_evaluate_function_integral(
	short function_index,
	real fraction)
{
	real integral;

	if (fraction == -1.0f)
		return 0.0f;

	switch (function_index)
	{
		case _effect_particle_distribution_function_start:
			integral = 1.0f;
			break;

		case _effect_particle_distribution_function_end:
			if (fraction < 1.0f)
				integral = 0.0f;
			else
				integral = 1.0f;
			break;

		case _effect_particle_distribution_function_constant:
			integral = fraction;
			break;

		case _effect_particle_distribution_function_buildup:
			integral = fraction * fraction;
			break;

		case _effect_particle_distribution_function_falloff:
			integral = (2.0f - fraction) * fraction;
			break;

		case _effect_particle_distribution_function_quadratic:
			integral = (3.0f - (fraction + fraction)) * fraction * fraction;
			break;

		default:
			match_vassert(
				"c:\\halo\\SOURCE\\effects\\effects.c",
				1886,
				FALSE,
				NULL);
			integral = fraction;
			break;
	}

	return integral;
}

static long effect_build_location(
	struct effect_datum *effect,
	struct object_marker const *marker,
	short location_index,
	boolean first_person_weapon)
{
	/* port: a first-person weapon's in the effect's first-person slot
	(effect_first_person), the frames', which effect_first_person_new took */
	struct effect_first_person *first_person = first_person_weapon
		? effect_first_person_of(effect)
		: NULL;
	struct data_array *data = first_person ? effect_first_person_location_data : effect_location_data;
	long *first_instance = first_person
		? &first_person->location_datum_indices[location_index]
		: &effect->location_datum_indices[location_index];
	long location_datum_index = first_person_weapon && !first_person ? NONE : datum_new(data);

	if (location_datum_index != NONE)
	{
		struct effect_location_datum *location =
			(struct effect_location_datum *)datum_get(data, location_datum_index);
		long node_designator;

		if (marker->node_index == NONE)
			node_designator = NONE;
		else if (first_person_weapon)
			node_designator = marker->node_index | FLAG(_effect_location_first_person_bit);
		else
			node_designator = marker->node_index & (FLAG(_effect_location_first_person_bit) - 1);

		location->node_designator = (short)node_designator;
		location->matrix = marker->node_matrix;
		location->next_instance_location_index = *first_instance;
		*first_instance = location_datum_index;
	}

	return location_datum_index;
}

static void effect_build_locations(
	struct effect_datum *effect,
	short (*get_markers_by_name)(
		long object_index,
		char const *name,
		struct object_marker *markers,
		short maximum_marker_count))
{
	struct effect_definition *definition =
		effect_definition_get(effect->definition_index);
	struct object_marker markers[MAXIMUM_EFFECT_INSTANCES];
	short location_index;

	/* port: no more locations than the effect holds. A tag with more is
	cut to that, and said once. */
	if (definition->locations.count > (long)NUMBEROF(effect->location_datum_indices))
	{
		error(
			_error_silent,
			"effect %s has %d locations (only %d are used)",
			tag_get_name(effect->definition_index),
			definition->locations.count,
			(long)NUMBEROF(effect->location_datum_indices));
		definition->locations.count = NUMBEROF(effect->location_datum_indices);
	}

	for (location_index = 0;
		location_index < definition->locations.count;
		location_index++)
	{
		struct effect_location_definition *location = TAG_BLOCK_GET_ELEMENT(
			&definition->locations,
			location_index,
			struct effect_location_definition);
		short marker_count = get_markers_by_name(
			effect->object_index,
			location->marker_name,
			markers,
			NUMBEROF(markers));
		short marker_index;

		for (marker_index = 0; marker_index < marker_count; marker_index++)
		{
			if (effect_build_location(
				effect,
				&markers[marker_index],
				location_index,
				get_markers_by_name == first_person_weapon_get_marker_by_name) == NONE)
			{
				break;
			}
		}
	}

	return;
}

static unsigned long *effect_get_random_seed(
	long definition_index)
{
	struct effect_definition *definition = effect_definition_get(definition_index);

	if (TEST_FLAG(definition->flags, _effect_definition_must_be_deterministic_bit))
		return get_global_random_seed_address();

	return get_global_local_random_seed_address();
}

static void effect_set_event(
	long effect_index,
	short event_index)
{
	struct effect_datum *effect = effect_try_and_get(effect_index);

	if (effect)
	{
		struct effect_definition *definition =
			effect_definition_get(effect->definition_index);

		if (event_index >= 0 && event_index < definition->events.count)
		{
			struct effect_event_definition *event = TAG_BLOCK_GET_ELEMENT(
				&definition->events,
				event_index,
				struct effect_event_definition);

			effect->header.flags &= ~FLAG(_effect_in_duration_bit);
			effect->event_index = event_index;
			effect->event_time = 0.0f;
			effect->event_duration = real_seed_random_range(
				effect_get_random_seed(effect->definition_index),
				event->delay_lower_bound,
				event->delay_upper_bound);
		}
	}

	return;
}

/* port: port/linux/game/light_sources.c (the enhanced dynamic lights'
lights for the effects whose tags have none): the effect after
effect_index (NONE: the first), its definition, the object it is on (NONE:
none), whether it is going (not stopped or hidden from view) and where its
first location is at the tick (the object's origin where it has none);
NONE after the last. It only reads */
/* (one effect's: FALSE where it has no place) */
static boolean effects_port_place(
	long effect_index,
	long *definition_index,
	long *object_index,
	boolean *going,
	real_point3d *position)
{
	struct effect_datum const *effect = effect_get(effect_index);
	struct effect_location_datum const *instance = effect->location_datum_indices[0] != NONE
		? (struct effect_location_datum const *)datum_try_and_get(effect_location_data,
			effect->location_datum_indices[0])
		: NULL;

	*definition_index = effect->definition_index;
	*object_index = effect->object_index;
	*going = !TEST_FLAG(effect->header.flags, _effect_stopped_bit) &&
		!TEST_FLAG(effect->header.flags, _effect_stopping_bit) &&
		!TEST_FLAG(effect->header.flags, _effect_invisible_bit);
	if (instance && instance->node_designator == NONE)
	{
		*position = instance->matrix.position;
	}
	else if (effect->object_index != NONE && object_try_and_get(effect->object_index))
	{
		if (instance)
		{
			matrix4x3_transform_point(object_get_node_matrix(effect->object_index, instance->node_designator),
				&instance->matrix.position, position);
		}
		else
		{
			object_get_origin(effect->object_index, position);
		}
	}
	else
	{
		return FALSE;
	}
	return TRUE;
}

long effects_port_next(
	long effect_index,
	long *definition_index,
	long *object_index,
	boolean *going,
	real_point3d *position)
{
	if (!effect_data || !effect_data->valid || !effect_location_data || !effect_location_data->valid)
		return NONE;
	while ((effect_index = data_next_index(effect_data, effect_index)) != NONE)
	{
		if (effects_port_place(effect_index, definition_index, object_index, going, position))
			return effect_index;
	}
	return NONE;
}

/* port: port/linux/game/lt_lights.c: one effect's as effects_port_next
gives it, and whether it plays once (not a looping one an object carries);
FALSE where it is not one or has no place. It only reads */
boolean effects_port_get(
	long effect_index,
	long *definition_index,
	real_point3d *position,
	boolean *one_time)
{
	struct effect_datum const *effect;
	long object_index;
	boolean going;

	if (!effect_data || !effect_data->valid || !effect_location_data || !effect_location_data->valid ||
		effect_index == NONE || !(effect = (struct effect_datum const *)datum_try_and_get(effect_data, effect_index)))
		return FALSE;
	*one_time = !TEST_FLAG(effect->header.flags, _effect_loop_bit);
	return effects_port_place(effect_index, definition_index, &object_index, &going, position);
}

/* port: port/linux/game/lt_lights.c (the ray-traced lighting's lights for
the effects that glow but have no light part): an effect that plays once,
not a looping one an object carries. It only reads */
boolean effects_port_one_time(
	long effect_index)
{
	struct effect_datum const *effect;

	if (!effect_data || !effect_data->valid || effect_index == NONE ||
		!(effect = (struct effect_datum const *)datum_try_and_get(effect_data, effect_index)))
		return FALSE;
	return !TEST_FLAG(effect->header.flags, _effect_loop_bit);
}
