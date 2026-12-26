/*
DEMO.C

Demos (docs/demos.md): every game this machine plays, recorded as it plays,
and played again exactly, tick for tick, as the game state was.

The game's simulation is a function of its game state (one block of
memory: game_state.c), the two random seeds the ticks take (random_math.c)
and the players' input of each tick ("Determinism", port/linux/README.md).
A demo is then:

- the state it starts from: a snapshot of the game state and the seeds at
  its first tick (the map's first, a game's first), and one every
  demo.snapshot_seconds after it, for seeking;
- each tick's players' input, as the tick takes it (players.c), every
  player's: this machine's, the bots', and the other machines' that the
  netcode gave it; and each later sub-step's controls of the players' units
  (player_control.c's slot of the fast phase: game.sim_rate's 60 and 120);
- the frames' input that the ticks read: the player control globals (the
  scripts test the players' actions), whole at each tick's start they
  changed by;
- what reached the game state from outside the ticks: at each tick's start,
  and each sub-step's of a tick left open across frames, what differs from
  the state the tick (or sub-step) before left (a player joined or left, a
  host's decision, a console command, an effect a particle made) as the
  bytes that changed; and when the game state was rewritten as a whole (a
  checkpoint reverted to, a saved game loaded, the map started over) or the
  game's code made or deleted an object there, the whole of it. The frames'
  own allocations (the particles, the decals, the lights and the rest
  determinism_compare.py names FRAME_ALLOCATIONS) are not compared: the
  ticks do not read them;
- inside a tick, what a host's netcode put in from its clients (their
  predictions of their units) and the choices it made by which machines are
  there (whose hits are their reports');
- a hash of the game state three times a second, and of each allocation, which the
  playback compares with its own, and says where the two first part.

Playing a demo loads its map (a multiplayer game's as a game of this
machine, with its variant), takes its first snapshot, and runs the ticks
with the recorded input in place of the players' (this machine's input,
the bots and the other machines play no part). At each tick's start what
its own frames wrote into the allocations the ticks keep is put back as the
tick before left them, and the recording's differences are written in. Its
sub-steps' controls are put on the units as the recording's were. Nothing
of the machine's own saved games is read or written meanwhile.

The file (demo_files.c writes it on a thread of its own): a header
(DEMO_HEADER_SIZE bytes: the build, the map, the connection, the rate),
then blocks, each packed (zlib): a second of records ('R'), a snapshot that
the playback takes ('K': the start, a reload) or may skip ('k': a seek's).
A record is its type (a byte), its length (4 bytes) and its bytes:

    T <tick> <rate>                    a tick begins (its number as the clock had
                                       it, and the rate it runs at)
    K <tick> <flags> <seeds> {<offset> <size> <bytes>}...
                                       the game state (each allocation's part in
                                       use) and the seeds
    P {<offset> <size> <bytes>}...     what changed in the game state since the
                                       tick before ended
    M <sub-step> {<offset> <size> <bytes>}...
                                       ... before a sub-step of an open tick
    C <offset> <size> <bytes>          the player control globals
    S <global seed> <local seed>       the seeds as they then are
    A {<player> <action>}...           the tick's players' input (players.h's
                                       struct player_action, each in use)
    F {<offset> <size> <bytes>}...     what the netcode put in, inside the tick
    D <choice>                         a choice the netcode made
    U <sub-step> <count> {<player> <unit> <controls>}...
                                       a later sub-step's units' controls
    H <tick> <hash> <hash>...          the game state's hash as the tick ended,
                                       and each allocation's
    V <variant> <options>              the game's variant (a multiplayer game's)
    B <tick> <milliseconds>            a bookmark (the clip key)
    W <tick> <line>                    a line of the host's to its bots, as the
                                       tick applied it (bots_command.c: before
                                       the tick's A; the playback logs it, its
                                       bots' input being the A's)
    E <tick>                           the end

Everything a demo holds is checked before the playback takes it, as the
netcode checks what another machine sends: a demo is a file anyone may
send. Its snapshots and differences go only into the game state's
allocations, and the game state is checked as a saved game is
(game_state.c) after each; an input is a controller's.

A demo of another build is refused, with the reason: the simulation is
the code, and another's may part from it at the first tick.
*/

#include "cseries.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "game/players.h"
#include "main/main.h"
#include "memory/data.h"
#include "networking/network_game_globals.h"
#include "networking/network_game_manager.h"
#include "memory/memory_pool.h"
#include "objects/objects.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "tag_files/tag_groups.h"
#include "units/units.h"
#include "camera/observer.h"
#include "structures/structure_bsp_definitions.h"

#include "sound/sound_manager.h"
#include "benchmark.h"
#include "demo.h"
#include "network_coop.h"
#include "halo_keyboard.h"
#include "sim_rate.h"
#include "practice.h"
#include "photo_mode.h"
#include "../src/demo_files.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* port/linux/src/port_config.c */
char const *config_string(char const *name);
long config_integer(char const *name);
int config_boolean(char const *name);
double config_real(char const *name);
int config_command_line_value(char const *name, char *value, unsigned long size);
void platform_log(char const *format, ...);
/* source/math/random_math.c */
void random_math_port_seeds(unsigned long *global_seed, unsigned long *local_seed);
void random_math_port_set_seeds(unsigned long global_seed, unsigned long local_seed);
unsigned long random_math_port_frame_seed(void);
void random_math_port_set_frame_seed(unsigned long seed);
/* source/saved games/game_state.c */
void *game_state_port_base(long *size, unsigned long *checksum);
boolean game_state_port_demo_load(void (*write)(void *context), void *context, boolean procedures);
void *game_state_port_demo_state(long *size);
/* source/main/main.c */
void main_disallow_persistent_storage(void);
/* port/linux/src/xbox_kernel.c */
unsigned long long platform_shared_clock_microseconds(void);
/* source/structures/cluster_partitions.c, port/linux/game/object_bounds_cache.c */
void cluster_partitions_port_forget(void);
void object_bounds_cache_invalidate(void);
/* source/game/player_control.c */
unsigned long player_control_substep_pressed_flags(long unit_index);
struct player_control *player_control_get(short local_player_index);
/* source/game/game_time.c */
boolean game_time_menu_scene(void);
/* source/main/console.c */
void console_printf(boolean clear, const char *format, ...);

void network_damage_deal_recorded(void const *bytes, unsigned long size);
void damage_kill_object_for_player(long object_index, long player_index);
void *game_engine_port_demo_state(short part, long *size);
void *game_sound_port_demo_state(short part, long *size);
void *wind_port_demo_state(long *size);
void *network_standard_port_demo_state(long *size);
void *main_port_demo_state(short part, long *size);
void *main_port_demo_saving_state(long *size);
void *scripted_camera_port_demo_state(long *size);
unsigned long network_standard_demo_rules(void);
long network_standard_max_bodies(void);
extern struct game_variant game_variant_global;
void main_build_identity(long *number, char *flavor, size_t flavor_size, char *repository, size_t repository_size,
	char *version, size_t version_size);

/* ---------- constants */

#define DEMO_MAGIC "OH1DEMO"

/* the build's platform: a snapshot holds the guest's code's addresses (the
caches' procedures, the objects' types' functions), each build's own */
#if defined(HALO_ANDROID)
#define DEMO_PLATFORM "android"
#elif defined(HALO_IOS)
#define DEMO_PLATFORM "ios"
#elif defined(HALO_MACOS)
#define DEMO_PLATFORM "macos"
#elif defined(HALO_WINDOWS)
#define DEMO_PLATFORM "windows"
#elif defined(__aarch64__)
#define DEMO_PLATFORM "linux-arm64"
#else
#define DEMO_PLATFORM "linux-x86_64"
#endif
#ifdef HALO_VR
#define DEMO_PLATFORM_VARIANT "-vr"
#else
#define DEMO_PLATFORM_VARIANT ""
#endif

enum
{
	/* 3: every sub-step's U and every tick's Z, which bound the records
	the tick's code takes as it runs (D, F, I, L); the wind in G; the
	game's rules in the header; 4: G the runs of bytes that changed, with
	the network game and the co-op host's parts (network_coop.c) */
	DEMO_FORMAT_VERSION = 4,
	DEMO_HEADER_SIZE = 512,
	DEMO_BUILD_SIZE = 64,
	DEMO_MAP_NAME_SIZE = 128,

	MAXIMUM_DEMO_ALLOCATIONS = 512,
	/* the ticks of a block of records */
	DEMO_BLOCK_TICKS = TICKS_PER_SECOND,
	/* the hash's ticks: a third of a second, the playback's differences
	written no more once it has parted (demo_playback_patch) */
	DEMO_HASH_TICKS = TICKS_PER_SECOND / 3,
	/* the objects' fields left out of the comparison and the hash (the
	frames' as much as the ticks'): a magic number, the attachments'
	indices, a render state's */
	MAXIMUM_DEMO_SKIPS = 65536,
	/* two differences this near are one */
	DEMO_PATCH_JOIN_BYTES = 32,
	/* the largest record */
	DEMO_RECORD_MAXIMUM_SIZE = DEMO_BLOCK_MAXIMUM_SIZE,
	/* the most of the game engine's state outside the game state (G) */
	DEMO_ENGINE_STATE_SIZE = 1024 * 1024,
	/* the whole game states taken one after another for what the game's
	code made or deleted outside the ticks, and the ticks that give one
	more (a snapshot's), past which the recording warns that they come too
	often (demo_structural_whole) */
	DEMO_STRUCTURAL_BURST = 4,
	/* ... at most this often */
	DEMO_STRUCTURAL_WARNING_TICKS = 60 * TICKS_PER_SECOND,
};

/* a block's kind */
enum
{
	_demo_block_records = 'R',
	_demo_block_snapshot = 'K',
	_demo_block_seek_snapshot = 'k',
};

/* a snapshot's flags */
enum
{
	_demo_snapshot_start_bit,
	_demo_snapshot_loaded_bit,
	_demo_snapshot_reset_bit,
	_demo_snapshot_seek_bit,
};

/* ---------- structures */

struct demo_allocation
{
	char name[32];
	unsigned long offset;
	unsigned long size;
	/* whether the frames move it (determinism_compare.py's
	FRAME_ALLOCATIONS): not compared, nor hashed */
	boolean frames;
	/* whether it is the frames' input that the ticks read (the player
	control globals: the scripts' tests of the players' actions), recorded
	whole at each tick's start that it changed by */
	boolean input;
};

struct demo_buffer
{
	unsigned char *data;
	unsigned long size;
	unsigned long capacity;
	boolean failed;
	/* (memory not its own, the writer's: never grown) */
	boolean fixed;
};

/* what a unit was given in a sub-step */
struct demo_unit_controls
{
	unsigned long control_flags;
	real_vector3d throttle;
	real primary_trigger;
	real_vector3d desired_facing_vector;
	real_vector3d desired_aiming_vector;
	real_vector3d desired_looking_vector;
	unsigned long pressed_flags;
};

/* a block of the demo being played, as its index has it */
struct demo_block_entry
{
	unsigned long offset;
	unsigned long kind;
	unsigned long first_tick;
	unsigned long size;
	unsigned long packed_size;
	/* the ticks the demo ran before it (its records' T, counted at the
	playback's start), where a seek to a snapshot puts the playback */
	unsigned long position;
};

/* ---------- globals */

static struct
{
	boolean read;
	boolean record;
	long keep_count;
	long keep_megabytes;
	long snapshot_ticks;
	real clip_seconds;
} demo_settings;

static struct
{
	unsigned char *base;
	long size;
	unsigned long checksum;
	long count;
	struct demo_allocation list[MAXIMUM_DEMO_ALLOCATIONS];
} demo_allocations;

/* the network game a host's ticks read (G records: demo_outside_part) */
static struct network_game demo_network_game;

/* the objects' fields left out (absolute addresses, in order) */
static unsigned long demo_skips[MAXIMUM_DEMO_SKIPS];
static long demo_skip_count;

static struct
{
	boolean recording;
	struct demo_writer *writer;
	char name[DEMO_FILE_NAME_SIZE];
	unsigned char *shadow;
	boolean shadow_valid;
	/* (the recording's) its two copies, shadow the one compared with: the
	other takes the next copy while the hasher reads one (demo_hasher) */
	unsigned char *shadows[2];
	short shadow_index;
	/* the machine's players' cameras as they were last recorded (O records) */
	struct observer_result cameras[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];
	boolean cameras_valid;
	/* the frames' input as it was last recorded (C records) */
	unsigned char *input;
	boolean input_valid;
	struct demo_buffer records;
	/* a snapshot that could not be had (no memory for it) */
	boolean snapshot_failed;
	long block_first_tick;
	long block_ticks;
	long ticks;
	long last_snapshot_tick;
	boolean loaded;
	boolean stopped;
	unsigned long end_seeds[2];
	unsigned long bots_seeds[2];
	/* the seeds as the open tick was left (demo_tick_pause) */
	unsigned long pause_seeds[2];
	/* the game engine's state as it was last recorded (G records) */
	unsigned char *engine_state;
	unsigned long engine_state_size;
	/* the sub-step's units' controls as it began, by player */
	struct demo_unit_controls substep_before[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	long substep_units[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	long patches;
	unsigned long patch_bytes;
	long last_tick;
	/* the PRACTICE mark as the demo's Q records last had it */
	boolean practice;
	boolean in_tick;
	boolean foreign;
	boolean paused;
	long structural_snapshots;
	/* the whole game states that may yet be taken for what the game's code
	made or deleted outside the ticks before the recording warns, as of a
	tick; those taken past them, and when it last warned
	(demo_structural_whole) */
	long structural_allowance;
	long structural_allowance_tick;
	long structural_too_often;
	long structural_warning_tick;
	/* (the host) the netcode's work after a tick is being recorded
	(demo_netcode_begin) */
	boolean netcode;
	/* the bytes the demo took, once it ended */
	unsigned long long written;
	/* the microseconds the recording took of the game's thread, at the
	ticks' starts and ends; and between them (an open tick's sub-steps, the
	netcode's work and events) */
	unsigned long long work_microseconds;
	unsigned long long between_microseconds;
	/* (inside the timed work of a tick's start or end) */
	boolean timed;
	/* an open tick's copy not yet taken (demo_steps_end) */
	boolean pause_copy_due;
} demo_recorder;

/* told as a recording starts and stops, in the order added
(demo_add_recording_listener); NULL past the last */
static demo_recording_listener demo_listeners[DEMO_RECORDING_LISTENERS];

static struct
{
	boolean requested;
	boolean playing;
	boolean started;
	boolean ended;
	boolean quit_at_end;
	struct demo_reader *file;
	unsigned long file_size;
	char path[512];
	unsigned char header[DEMO_HEADER_SIZE];
	char map_name[DEMO_MAP_NAME_SIZE];
	long connection;
	long difficulty;
	long rate;
	/* the recorded game's rules (_demo_rule_*: the header's) */
	unsigned long rules;
	/* ... and the dead bodies it kept (game.max_bodies: the header's) */
	long max_bodies;
	/* the records of a tick's code (D, F, I, L) the playback's code did not
	take, left at a sub-step's or the tick's end: its code ran otherwise
	than the recording's (it has parted, or is about to) */
	long records_left;
	boolean records_left_logged;
	/* the machine's players' cameras as the recording's last O records had
	them, put back wherever the tick's code may read them after the frames
	moved them (a sub-step of an open tick, an event between ticks) */
	struct observer_result cameras[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];
	boolean cameras_valid[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];
	boolean variant_read;
	struct game_variant variant;
	struct game_variant_options variant_options;
	struct demo_block_entry *blocks;
	long block_count;
	long next_block;
	unsigned char *block;
	unsigned long block_size;
	unsigned long cursor;
	unsigned long pressed_units[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	unsigned long pressed_flags[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	long pressed_count;
	long ticks;
	long last_tick;
	boolean diverged;
	long hashes_matched;
	/* the ticks the demo runs, its seek asked for (a block's index, NONE),
	and the playback's controls held last */
	unsigned long length_ticks;
	long seek_block;
	unsigned long controls_held;
	real speed;
	boolean seek_tested;
	boolean at_end;
	long step_ticks;
	long bookmark_count;
	long bookmarks[DEMO_MAXIMUM_BOOKMARKS];
	/* exact-tick sub-snapshot seeking */
	long seek_target_tick;
	boolean seek_exact_active;
	boolean seek_restore_paused;
	/* auto-detected timeline highlights (static block scan + live tick-end stat tracking) */
	long highlight_count;
	struct demo_highlight highlights[DEMO_MAXIMUM_HIGHLIGHTS];
	boolean stat_tracker_valid;
	long stat_prev_player_ids[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	long stat_prev_kills[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	short stat_prev_deaths[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	short stat_prev_objectives[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	long stat_last_kill_tick[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	long stat_multikill_streak[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	/* whether the demo's G records hold their later parts (the revert's
	stamp, the map's save: demo_outside_later_part): one recorded before
	has not */
	boolean later_parts_recorded;
} demo_player;

/* ---------- the settings */

void demo_settings_reload(
	void)
{
	demo_settings.read = FALSE;
}

static void demo_settings_read(
	void)
{
	if (demo_settings.read)
		return;
	demo_settings.read = TRUE;
	demo_settings.record = config_boolean("demo.record") != 0;
	demo_settings.keep_count = config_integer("demo.keep_count");
	demo_settings.keep_megabytes = config_integer("demo.keep_megabytes");
	demo_settings.snapshot_ticks = (long)(config_real("demo.snapshot_seconds") * TICKS_PER_SECOND);
	if (demo_settings.snapshot_ticks < TICKS_PER_SECOND)
		demo_settings.snapshot_ticks = TICKS_PER_SECOND;
	demo_settings.clip_seconds = config_real("demo.clip_seconds");
}

/* ---------- the buffers */

static boolean demo_buffer_reserve(
	struct demo_buffer *buffer,
	unsigned long size)
{
	unsigned long capacity;
	unsigned char *data;

	if (buffer->failed)
		return FALSE;
	if (buffer->size + size <= buffer->capacity)
		return TRUE;
	if (buffer->fixed)
	{
		buffer->failed = TRUE;
		return FALSE;
	}
	capacity = buffer->capacity ? buffer->capacity : 65536;
	while (capacity < buffer->size + size)
		capacity *= 2;
	data = demo_files_realloc(buffer->data, capacity);
	if (!data)
	{
		buffer->failed = TRUE;
		return FALSE;
	}
	buffer->data = data;
	buffer->capacity = capacity;
	return TRUE;
}

static void demo_buffer_bytes(
	struct demo_buffer *buffer,
	void const *bytes,
	unsigned long size)
{
	if (!demo_buffer_reserve(buffer, size))
		return;
	memcpy(buffer->data + buffer->size, bytes, size);
	buffer->size += size;
}

static void demo_buffer_u8(
	struct demo_buffer *buffer,
	unsigned long value)
{
	unsigned char byte_value = (unsigned char)value;

	demo_buffer_bytes(buffer, &byte_value, 1);
}

static void demo_buffer_u32(
	struct demo_buffer *buffer,
	unsigned long value)
{
	unsigned char bytes[4];

	bytes[0] = (unsigned char)value;
	bytes[1] = (unsigned char)(value >> 8);
	bytes[2] = (unsigned char)(value >> 16);
	bytes[3] = (unsigned char)(value >> 24);
	demo_buffer_bytes(buffer, bytes, 4);
}

/* a record begun: its type, and room for its length (demo_record_end) */
static unsigned long demo_record_begin(
	struct demo_buffer *buffer,
	char type)
{
	unsigned long start;

	demo_buffer_u8(buffer, (unsigned char)type);
	start = buffer->size;
	demo_buffer_u32(buffer, 0);
	return start;
}

static void demo_record_end(
	struct demo_buffer *buffer,
	unsigned long start)
{
	unsigned long length;

	if (buffer->failed || start + 4 > buffer->size)
		return;
	length = buffer->size - start - 4;
	buffer->data[start] = (unsigned char)length;
	buffer->data[start + 1] = (unsigned char)(length >> 8);
	buffer->data[start + 2] = (unsigned char)(length >> 16);
	buffer->data[start + 3] = (unsigned char)(length >> 24);
}

static unsigned long demo_read_u32(
	unsigned char const *bytes)
{
	return (unsigned long)bytes[0] | (unsigned long)bytes[1] << 8 | (unsigned long)bytes[2] << 16 |
		(unsigned long)bytes[3] << 24;
}

/* ---------- the game state's allocations */

void demo_game_state_allocation(
	char const *name,
	void const *address,
	long size)
{
	static char const *const frames[] = {
		"game time globals", "lights", "decals", "decal globals", "decal vertices",
		"decal vertex cache", "particle systems", "particle system particles", "particle", "contrail",
		"contrail point", "game sound globals", "cached object render states", "motion sensor (radar)",
		"object looping sounds", "scenario globals", "player control globals", "first person weapons",
		/* (the lights' cluster references, and their globals, go with the
		lights: a difference written into them would not be the lights'
		here) */
		"lights globals", "light", "cluster light reference", "light cluster reference",
	};
	struct demo_allocation *allocation;
	long index;

	if (!demo_allocations.base)
		demo_allocations.base = game_state_port_base(&demo_allocations.size, &demo_allocations.checksum);
	if (demo_allocations.count >= MAXIMUM_DEMO_ALLOCATIONS || !demo_allocations.base ||
		(unsigned char const *)address < demo_allocations.base ||
		(unsigned char const *)address + size > demo_allocations.base + demo_allocations.size)
	{
		return;
	}
	allocation = &demo_allocations.list[demo_allocations.count++];
	snprintf(allocation->name, sizeof(allocation->name), "%s", name ? name : "?");
	allocation->offset = (unsigned long)((unsigned char const *)address - demo_allocations.base);
	allocation->size = (unsigned long)size;
	allocation->frames = FALSE;
	for (index = 0; index < (long)NUMBEROF(frames); index++)
	{
		if (!strcmp(allocation->name, frames[index]))
			allocation->frames = TRUE;
	}
	allocation->input = !strcmp(allocation->name, "player control globals");
}

/* the allocations' checksum as the game state has it now (game_state.c's:
each allocation's size, summed as it is made) */
static unsigned long demo_allocation_checksum(
	void)
{
	long size;

	game_state_port_base(&size, &demo_allocations.checksum);
	return demo_allocations.checksum;
}

/* the part of an allocation that is in use, from its start: a data
array's header and its elements up to its count, a memory pool's header
and its blocks up to the end of its last; anything else whole */
static unsigned long demo_allocation_used(
	struct demo_allocation const *allocation)
{
	unsigned char const *address = demo_allocations.base + allocation->offset;
	unsigned long used = allocation->size;

	if (allocation->size >= sizeof(struct data_array) &&
		((struct data_array const *)address)->signature == 'd@t@' &&
		((struct data_array const *)address)->data == (struct data_array const *)address + 1)
	{
		struct data_array const *data = (struct data_array const *)address;

		if (data->count >= 0 && data->size > 0)
			used = sizeof(*data) + (unsigned long)data->count * (unsigned long)data->size;
	}
	else if (allocation->size >= sizeof(struct memory_pool) &&
		((struct memory_pool const *)address)->signature == 'pool' &&
		((struct memory_pool const *)address)->base_address == (struct memory_pool const *)address + 1)
	{
		struct memory_pool const *pool = (struct memory_pool const *)address;
		unsigned char const *last = (unsigned char const *)pool->last_block;

		used = sizeof(*pool);
		if (last && last >= address + sizeof(*pool) && last + sizeof(struct memory_pool_block) <= address + allocation->size)
		{
			long block_size = ((struct memory_pool_block const *)last)->size;

			if (block_size > 0)
				used = (unsigned long)(last - address) + (unsigned long)block_size;
		}
	}
	return used < allocation->size ? used : allocation->size;
}

/* whether an object's attachment of this type is a datum of the frames'
allocations (determinism_log.c's determinism_frames_attachment) */
static boolean demo_frames_attachment(
	char type)
{
	return type == _object_attachment_type_light ||
		type == _object_attachment_type_looping_sound ||
		type == _object_attachment_type_contrail ||
		type == _object_attachment_type_particle_system;
}

static void demo_skip_add(
	void const *address)
{
	if (demo_skip_count < MAXIMUM_DEMO_SKIPS)
		demo_skips[demo_skip_count++] = (unsigned long)address;
}

/* the objects' fields the frames write as well as the ticks (each
object's magic number, the collision tests' mark; its attachments' indices
that are the frames' datums; its render state's index: determinism_log.c's
determinism_hash_objects), in order */
static void demo_skips_find(
	void)
{
	long index;

	demo_skip_count = 0;
	for (index = 0; index < demo_allocations.count; index++)
	{
		struct demo_allocation const *allocation = &demo_allocations.list[index];
		unsigned char const *start = demo_allocations.base + allocation->offset;
		unsigned char const *end = start + allocation->size;
		struct memory_pool const *pool = (struct memory_pool const *)start;
		struct memory_pool_block const *block;
		long blocks = 0;

		if (strcmp(allocation->name, "objects") || allocation->size < sizeof(*pool) || pool->signature != 'pool')
			continue;
		for (block = pool->first_block;
			block && (unsigned char const *)block >= start && (unsigned char const *)(block + 1) <= end &&
				blocks++ < (long)allocation->size;
			block = block->next_block)
		{
			struct object_datum const *object = (struct object_datum const *)(block + 1);
			unsigned char const *block_end = (unsigned char const *)block + block->size;
			short attachment;

			if (block->size < (long)sizeof(*block) || block_end > end ||
				(unsigned char const *)(&object->object.cached_render_state_index + 1) > block_end)
			{
				break;
			}
			demo_skip_add(&object->object.magic_number);
			if ((unsigned char const *)&object->object.attachment_indices[MAXIMUM_NUMBER_OF_ATTACHMENTS_PER_OBJECT] <=
				block_end && object_definition_get(object->definition_index))
			{
				short attachment_count = (short)MIN(
					object_definition_get(object->definition_index)->object.attachments.count,
					MAXIMUM_NUMBER_OF_ATTACHMENTS_PER_OBJECT);

				for (attachment = 0; attachment < attachment_count; attachment++)
				{
					if (demo_frames_attachment(object->object.attachment_types[attachment]))
						demo_skip_add(&object->object.attachment_indices[attachment]);
				}
			}
			demo_skip_add(&object->object.cached_render_state_index);
		}
	}
	/* (in order: the blocks are, and each one's fields; but sorted to be
	sure, as the comparison walks them) */
	for (index = 1; index < demo_skip_count; index++)
	{
		unsigned long value = demo_skips[index];
		long other = index - 1;

		while (other >= 0 && demo_skips[other] > value)
		{
			demo_skips[other + 1] = demo_skips[other];
			other--;
		}
		demo_skips[other + 1] = value;
	}
}

/* ---------- the parts the ticks can read

What the recording compares, copies and hashes is, of each allocation the
ticks keep, only what the game's code can read there: a data array's header
and its datums in use, a memory pool's header and its blocks (the objects'),
anything else up to its part in use. A pool's holes (blocks freed, which
memory_pool_block_free clears and nothing reads until memory_pool_compact
moves blocks over them) and a data array's free datums (datum_initialize
clears one as it is taken again) are left out. The objects' pool is
compacted only when nearly full (objects.c), so the extent of its blocks
climbs through a match toward its 8 MB as projectiles are made and freed:
the comparisons over that extent took longer the longer a game ran. */

/* a run of the game state's bytes, as offsets into it */
struct demo_span
{
	unsigned long start;
	unsigned long end;
};

/* the parts of every allocation, in order: allocation index's from
first[index] to first[index + 1] */
struct demo_spans
{
	struct demo_span *list;
	long count;
	long capacity;
	long first[MAXIMUM_DEMO_ALLOCATIONS + 1];
	boolean failed;
};

static void demo_spans_add(
	struct demo_spans *spans,
	long allocation_index,
	unsigned long start,
	unsigned long end)
{
	if (end <= start || spans->failed)
		return;
	if (spans->count > spans->first[allocation_index] && spans->list[spans->count - 1].end == start)
	{
		spans->list[spans->count - 1].end = end;
		return;
	}
	if (spans->count >= spans->capacity)
	{
		long capacity = spans->capacity ? spans->capacity * 2 : 4096;
		struct demo_span *list = demo_files_realloc(spans->list, (unsigned long)capacity * sizeof(*list));

		if (!list)
		{
			spans->failed = TRUE;
			return;
		}
		spans->list = list;
		spans->capacity = capacity;
	}
	spans->list[spans->count].start = start;
	spans->list[spans->count].end = end;
	spans->count++;
}

/* ... of one allocation, as the game state now has it */
static void demo_spans_allocation(
	struct demo_spans *spans,
	long index)
{
	struct demo_allocation const *allocation = &demo_allocations.list[index];
	unsigned char const *address = demo_allocations.base + allocation->offset;
	unsigned long offset = allocation->offset;

	if (allocation->size >= sizeof(struct data_array) &&
		((struct data_array const *)address)->signature == 'd@t@' &&
		((struct data_array const *)address)->data == (struct data_array const *)address + 1)
	{
		struct data_array const *data = (struct data_array const *)address;
		unsigned long size = (unsigned long)data->size;

		/* (a datum's words, if its size is words) */
		if (data->size >= (short)sizeof(long) && size % 4 == 0 && data->count >= 0 &&
			sizeof(*data) + (unsigned long)data->count * size <= allocation->size)
		{
			unsigned char const *datum = address + sizeof(*data);
			short datum_index;

			demo_spans_add(spans, index, offset, offset + sizeof(*data));
			for (datum_index = 0; datum_index < data->count; datum_index++, datum += size)
			{
				if (((struct datum_header const *)datum)->identifier)
				{
					unsigned long start = offset + (unsigned long)(datum - address);

					demo_spans_add(spans, index, start, start + size);
				}
			}
			return;
		}
	}
	else if (allocation->size >= sizeof(struct memory_pool) &&
		((struct memory_pool const *)address)->signature == 'pool' &&
		((struct memory_pool const *)address)->base_address == (struct memory_pool const *)address + 1)
	{
		/* (its blocks, in the order of their addresses, as the pool keeps
		them) */
		struct memory_pool const *pool = (struct memory_pool const *)address;
		unsigned char const *end = address + allocation->size;
		unsigned char const *previous_end = address + sizeof(*pool);
		struct memory_pool_block const *block = pool->first_block;
		long first = spans->count;
		long blocks = 0;

		demo_spans_add(spans, index, offset, offset + sizeof(*pool));
		while (block)
		{
			unsigned char const *start = (unsigned char const *)block;

			if (start < previous_end || start + sizeof(*block) > end || block->size < (long)sizeof(*block) ||
				(unsigned long)block->size > (unsigned long)(end - start) ||
				blocks++ > (long)(allocation->size / sizeof(*block)))
			{
				break;
			}
			demo_spans_add(spans, index, (unsigned long)(start - demo_allocations.base),
				(unsigned long)(start - demo_allocations.base) + (unsigned long)block->size);
			previous_end = start + block->size;
			block = block->next_block;
		}
		if (!block)
			return;
		/* (a list that is not a pool's: all of it, as far as it is used) */
		spans->count = first;
	}
	demo_spans_add(spans, index, offset, offset + demo_allocation_used(allocation));
}

/* ... of every allocation the ticks keep (none of the frames') */
static void demo_spans_find(
	struct demo_spans *spans)
{
	long index;

	spans->count = 0;
	spans->failed = FALSE;
	for (index = 0; index < demo_allocations.count; index++)
	{
		spans->first[index] = spans->count;
		if (!demo_allocations.list[index].frames)
			demo_spans_allocation(spans, index);
	}
	spans->first[demo_allocations.count] = spans->count;
}

/* the hash of the game state the ticks keep, of the live game state or a
copy of it (base), by its parts as they were found (demo_spans_find): each
allocation's but the frames', the objects' fields left out (skips: the live
game state's addresses, in order; FNV-1a over words) */
static unsigned long demo_spans_hash(
	unsigned char const *base,
	struct demo_spans const *spans,
	unsigned long const *skips,
	long skip_count,
	unsigned long *allocation_hashes)
{
	unsigned long hash = 2166136261UL;
	unsigned long live = (unsigned long)demo_allocations.base;
	long skip = 0;
	long index;

	for (index = 0; index < demo_allocations.count; index++)
	{
		unsigned long allocation_hash = 2166136261UL;
		long span;

		if (demo_allocations.list[index].frames)
		{
			if (allocation_hashes)
				allocation_hashes[index] = 0;
			continue;
		}
		for (span = spans->first[index]; span < spans->first[index + 1]; span++)
		{
			unsigned long const *word = (unsigned long const *)(base + spans->list[span].start);
			unsigned long const *end = word + (spans->list[span].end - spans->list[span].start) / 4;
			unsigned long address = live + spans->list[span].start;

			while (skip < skip_count && skips[skip] < address)
				skip++;
			/* (no field left out in the run: its words straight) */
			if (skip >= skip_count || skips[skip] >= live + spans->list[span].end)
			{
				for (; word < end; word++)
					allocation_hash = (allocation_hash ^ *word) * 16777619UL;
				continue;
			}
			for (; word < end; word++, address += 4)
			{
				while (skip < skip_count && skips[skip] < address)
					skip++;
				if (skip < skip_count && skips[skip] == address)
					continue;
				allocation_hash = (allocation_hash ^ *word) * 16777619UL;
			}
		}
		if (allocation_hashes)
			allocation_hashes[index] = allocation_hash;
		hash = (hash ^ allocation_hash) * 16777619UL;
	}
	return hash;
}

/* the live game state's parts (the comparisons', the playback's hash's) */
static struct demo_spans demo_live_spans;

/* the hash of the game state the ticks keep as it now is: the parts its
code can read (a data array's free datums and a pool's holes left out:
what the frames made and deleted again left there, which no tick reads,
determinism_log.c's u line) and the objects' fields left out */
static unsigned long demo_state_hash(
	unsigned long *allocation_hashes)
{
	demo_skips_find();
	demo_spans_find(&demo_live_spans);
	return demo_spans_hash(demo_allocations.base, &demo_live_spans, demo_skips, demo_skip_count, allocation_hashes);
}

/* ---------- recording */

/* the machine's players (players_globals' count is the last tick's: none
before a network game's first, whose players were added outside it) */
static unsigned long demo_local_player_count(
	void)
{
	unsigned long count = 0;
	short local_player_index;

	for (local_player_index = 0; local_player_index < MAXIMUM_LOCAL_PLAYERS; local_player_index++)
	{
		if (players_globals->local_players[local_player_index] != NONE)
			count++;
	}
	return count;
}

static void demo_header_write(
	unsigned char *header)
{
	long number;
	char flavor[32], repository[128], version[128];

	memset(header, 0, DEMO_HEADER_SIZE);
	memcpy(header, DEMO_MAGIC, sizeof(DEMO_MAGIC));
	header[8] = DEMO_FORMAT_VERSION;
	header[12] = (unsigned char)(DEMO_HEADER_SIZE & 0xFF);
	header[13] = (unsigned char)(DEMO_HEADER_SIZE >> 8);
	main_build_identity(&number, flavor, sizeof(flavor), repository, sizeof(repository), version, sizeof(version));
	snprintf((char *)header + 16, DEMO_BUILD_SIZE, "%ld/%s/%s%s", number, flavor, DEMO_PLATFORM, DEMO_PLATFORM_VARIANT);
	{
		unsigned long values[] = {
			HALO_PORT_NETWORK_VERSION,
			demo_allocation_checksum(),
			(unsigned long)demo_allocations.size,
			(unsigned long)game_connection(),
			(unsigned long)sim_rate_next(),
			(unsigned long)game_difficulty_level_get(),
			(unsigned long)game_time_get(),
			0,
			demo_local_player_count(),
			(unsigned long)halo_server_mode(),
			/* (the game's rules this machine's settings would give a game
			of the playback's machine otherwise: network_standard.c) */
			network_standard_demo_rules(),
			/* (the dead bodies the game keeps: garbage_bodies.c) */
			(unsigned long)network_standard_max_bodies(),
		};
		long index;

		for (index = 0; index < (long)NUMBEROF(values); index++)
		{
			unsigned char *out = header + 80 + index * 4;

			out[0] = (unsigned char)values[index];
			out[1] = (unsigned char)(values[index] >> 8);
			out[2] = (unsigned char)(values[index] >> 16);
			out[3] = (unsigned char)(values[index] >> 24);
		}
	}
	snprintf((char *)header + 128, DEMO_MAP_NAME_SIZE, "%s", tag_get_name(global_scenario_index));
}

/* a K record's bytes: its type and length, its tick, flags and seeds, and
each allocation's offset and size in use (used, demo_allocation_used's) */
static unsigned long demo_snapshot_size(
	unsigned long const *used)
{
	unsigned long size = 1 + 4 + 4 * 4;
	long index;

	for (index = 0; index < demo_allocations.count; index++)
		size += 8 + used[index];
	return size;
}

/* the game state's allocations in use, as a K record holds them (used:
each one's part in use) */
static void demo_snapshot_write(
	struct demo_buffer *buffer,
	long tick,
	unsigned long flags,
	unsigned long const *used)
{
	unsigned long seeds[2];
	unsigned long start = demo_record_begin(buffer, 'K');
	long index;

	random_math_port_seeds(&seeds[0], &seeds[1]);
	demo_buffer_u32(buffer, (unsigned long)tick);
	demo_buffer_u32(buffer, flags);
	demo_buffer_u32(buffer, seeds[0]);
	demo_buffer_u32(buffer, seeds[1]);
	for (index = 0; index < demo_allocations.count; index++)
	{
		struct demo_allocation const *allocation = &demo_allocations.list[index];

		demo_buffer_u32(buffer, allocation->offset);
		demo_buffer_u32(buffer, used[index]);
		demo_buffer_bytes(buffer, demo_allocations.base + allocation->offset, used[index]);
	}
	demo_record_end(buffer, start);
}

/* the records of the ticks so far handed to the writer */
static void demo_hasher_join(void);

static void demo_records_flush(
	void)
{
	/* (the hash they hold, if it is not had yet) */
	demo_hasher_join();
	if (!demo_recorder.writer || !demo_recorder.records.size)
		return;
	demo_writer_block(demo_recorder.writer, _demo_block_records, (unsigned long)demo_recorder.block_first_tick,
		demo_recorder.records.data, demo_recorder.records.size, FALSE);
	demo_recorder.records.size = 0;
	demo_recorder.block_ticks = 0;
}

/* a snapshot handed to the writer, written straight into its memory: the
game state copied once on the game's thread (its packing is the writer's
thread's). A seek's is dropped when the writer is behind; another, never */
static void demo_snapshot_block(
	long tick,
	unsigned long flags)
{
	static unsigned long used[MAXIMUM_DEMO_ALLOCATIONS];
	boolean seek = TEST_FLAG(flags, _demo_snapshot_seek_bit);
	struct demo_buffer buffer;
	unsigned long size;
	long index;

	demo_records_flush();
	demo_recorder.last_snapshot_tick = tick;
	if (!demo_recorder.writer)
		return;
	for (index = 0; index < demo_allocations.count; index++)
		used[index] = demo_allocation_used(&demo_allocations.list[index]);
	size = demo_snapshot_size(used);
	memset(&buffer, 0, sizeof(buffer));
	buffer.data = demo_writer_reserve(demo_recorder.writer, size, seek);
	if (!buffer.data)
	{
		if (!seek)
			demo_recorder.snapshot_failed = TRUE;
		return;
	}
	buffer.capacity = size;
	buffer.fixed = TRUE;
	demo_snapshot_write(&buffer, tick, flags, used);
	if (buffer.failed && !seek)
		demo_recorder.snapshot_failed = TRUE;
	demo_writer_commit(demo_recorder.writer, buffer.data, seek ? _demo_block_seek_snapshot : _demo_block_snapshot,
		(unsigned long)tick, buffer.failed ? 0 : buffer.size);
}

/* the allocations the ticks keep copied as the tick left them, to find
what changes before the next */
static unsigned long demo_shadow_used[MAXIMUM_DEMO_ALLOCATIONS];

/* (the recording's) each copy's parts, as it was taken */
static struct demo_spans demo_shadow_spans[2];

/* the hash of a tick's end (an H record), taken on a thread of its own from
the copy of the game state the tick's end took (which stays as it is until
the hash is had: the next copy goes into the other), and written into the
record left for it before its block is handed to the writer, or the next
hash is taken; at worst a block's ticks later (DEMO_BLOCK_TICKS) */
static struct
{
	boolean started;
	boolean failed;
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t changed;
	/* a hash asked for and not yet written into its record; whether the
	thread has it, and has done it */
	boolean busy;
	boolean queued;
	boolean done;
	short buffer;
	/* where its values go in demo_recorder.records */
	unsigned long record_offset;
	unsigned long *skips;
	long skip_count;
	unsigned long hash;
	unsigned long allocation_hashes[MAXIMUM_DEMO_ALLOCATIONS];
} demo_hasher;

static void demo_hasher_run(
	void)
{
	demo_hasher.hash = demo_spans_hash(demo_recorder.shadows[demo_hasher.buffer],
		&demo_shadow_spans[demo_hasher.buffer], demo_hasher.skips, demo_hasher.skip_count,
		demo_hasher.allocation_hashes);
}

static void *demo_hasher_main(
	void *context)
{
	(void)context;
	pthread_mutex_lock(&demo_hasher.lock);
	for (;;)
	{
		while (!demo_hasher.queued)
			pthread_cond_wait(&demo_hasher.changed, &demo_hasher.lock);
		demo_hasher.queued = FALSE;
		pthread_mutex_unlock(&demo_hasher.lock);
		demo_hasher_run();
		pthread_mutex_lock(&demo_hasher.lock);
		demo_hasher.done = TRUE;
		pthread_cond_broadcast(&demo_hasher.changed);
	}
	return NULL;
}

/* the hash asked for, if any, waited for and written into its record */
static void demo_hasher_join(
	void)
{
	long index;
	unsigned char *out;

	if (!demo_hasher.busy)
		return;
	if (demo_hasher.started)
	{
		pthread_mutex_lock(&demo_hasher.lock);
		while (!demo_hasher.done)
			pthread_cond_wait(&demo_hasher.changed, &demo_hasher.lock);
		pthread_mutex_unlock(&demo_hasher.lock);
	}
	demo_hasher.busy = FALSE;
	if (demo_recorder.records.failed ||
		demo_hasher.record_offset + 4 + (unsigned long)demo_allocations.count * 4 > demo_recorder.records.size)
	{
		return;
	}
	out = demo_recorder.records.data + demo_hasher.record_offset;
	for (index = -1; index < demo_allocations.count; index++, out += 4)
	{
		unsigned long value = index < 0 ? demo_hasher.hash : demo_hasher.allocation_hashes[index];

		out[0] = (unsigned char)value;
		out[1] = (unsigned char)(value >> 8);
		out[2] = (unsigned char)(value >> 16);
		out[3] = (unsigned char)(value >> 24);
	}
}

/* the hash of the copy just taken asked for, its values to go at
record_offset (on this thread, if the hasher's cannot be had) */
static void demo_hasher_ask(
	unsigned long record_offset)
{
	demo_hasher_join();
	if (!demo_hasher.skips)
	{
		demo_hasher.skips = demo_files_alloc((unsigned long)MAXIMUM_DEMO_SKIPS * sizeof(*demo_hasher.skips));
		if (!demo_hasher.skips)
		{
			demo_recorder.records.failed = TRUE;
			return;
		}
	}
	memcpy(demo_hasher.skips, demo_skips, (size_t)demo_skip_count * sizeof(*demo_skips));
	demo_hasher.skip_count = demo_skip_count;
	demo_hasher.buffer = demo_recorder.shadow_index;
	demo_hasher.record_offset = record_offset;
	demo_hasher.busy = TRUE;
	if (!demo_hasher.started && !demo_hasher.failed)
	{
		if (pthread_mutex_init(&demo_hasher.lock, NULL) || pthread_cond_init(&demo_hasher.changed, NULL) ||
			pthread_create(&demo_hasher.thread, NULL, demo_hasher_main, NULL))
		{
			demo_hasher.failed = TRUE;
			platform_log("demos: the hashes are taken on the game's thread (no thread for them)");
		}
		else
		{
			pthread_detach(demo_hasher.thread);
			demo_hasher.started = TRUE;
		}
	}
	if (!demo_hasher.started)
	{
		demo_hasher_run();
		return;
	}
	pthread_mutex_lock(&demo_hasher.lock);
	demo_hasher.done = FALSE;
	demo_hasher.queued = TRUE;
	pthread_cond_broadcast(&demo_hasher.changed);
	pthread_mutex_unlock(&demo_hasher.lock);
}

/* (the recording's) the parts of the allocations the ticks keep that the
code can read, copied as they now are, into the copy the hasher is not
reading */
static void demo_shadow_record_take(
	void)
{
	struct demo_spans *spans;
	long span;

	if (demo_hasher.busy && demo_hasher.buffer == demo_recorder.shadow_index)
	{
		short other = (short)(demo_recorder.shadow_index ^ 1);

		if (!demo_recorder.shadows[other])
			demo_recorder.shadows[other] = demo_files_alloc((unsigned long)demo_allocations.size);
		if (demo_recorder.shadows[other])
		{
			demo_recorder.shadow_index = other;
			demo_recorder.shadow = demo_recorder.shadows[other];
		}
		else
			demo_hasher_join();
	}
	spans = &demo_shadow_spans[demo_recorder.shadow_index];
	demo_spans_find(spans);
	if (spans->failed)
	{
		demo_recorder.records.failed = TRUE;
		demo_recorder.shadow_valid = FALSE;
		return;
	}
	for (span = 0; span < spans->count; span++)
	{
		memcpy(demo_recorder.shadow + spans->list[span].start, demo_allocations.base + spans->list[span].start,
			spans->list[span].end - spans->list[span].start);
	}
	demo_recorder.shadow_valid = TRUE;
}

static void demo_shadow_take(
	void)
{
	long index;

	if (!demo_recorder.shadow)
		return;
	if (!demo_player.playing)
	{
		unsigned long long start = demo_recorder.timed ? 0 : platform_shared_clock_microseconds();

		demo_shadow_record_take();
		if (!demo_recorder.timed)
			demo_recorder.between_microseconds += platform_shared_clock_microseconds() - start;
		return;
	}
	for (index = 0; index < demo_allocations.count; index++)
	{
		struct demo_allocation const *allocation = &demo_allocations.list[index];

		if (!allocation->frames)
		{
			demo_shadow_used[index] = demo_allocation_used(allocation);
			memcpy(demo_recorder.shadow + allocation->offset, demo_allocations.base + allocation->offset,
				demo_shadow_used[index]);
		}
	}
	demo_recorder.shadow_valid = TRUE;
}

/* (the playback's) the allocations the ticks keep put back as the tick
before left them, but the objects' fields the frames write: what the
playback's own frames wrote there since is not the recording's frames'
(an object's function a frame evaluates), whose own come in its records */
static void demo_shadow_restore(
	void)
{
	long skip = 0;
	long index;

	if (!demo_recorder.shadow || !demo_recorder.shadow_valid)
		return;
	demo_skips_find();
	for (index = 0; index < demo_allocations.count; index++)
	{
		struct demo_allocation const *allocation = &demo_allocations.list[index];
		unsigned char *live = demo_allocations.base + allocation->offset;
		unsigned char const *shadow = demo_recorder.shadow + allocation->offset;
		unsigned long used = demo_shadow_used[index];
		unsigned long position = 0;
		struct data_array *data = (struct data_array *)live;
		short live_count = NONE;

		if (allocation->frames || !used || !memcmp(live, shadow, used))
			continue;
		if (used >= sizeof(*data) && data->signature == 'd@t@' && data->data == data + 1 && data->size >= (short)sizeof(short) &&
			data->count >= 0 && data->count <= data->maximum_count &&
			sizeof(*data) + (unsigned long)data->maximum_count * (unsigned long)data->size <= allocation->size)
		{
			live_count = data->count;
		}
		while (skip < demo_skip_count && demo_skips[skip] < (unsigned long)live)
			skip++;
		while (position < used)
		{
			unsigned long end = used;

			if (skip < demo_skip_count && demo_skips[skip] < (unsigned long)(live + used))
				end = demo_skips[skip] - (unsigned long)live;
			if (end > position)
				memcpy(live + position, shadow + position, end - position);
			if (end >= used)
				break;
			position = end + 4;
			skip++;
		}
		/* (a data array's datums the frames made past the count it is put
		back to: free again, their identifiers none, as datum_delete leaves
		them, which datum_new looks for) */
		if (live_count != NONE && data->count >= 0 && data->count < live_count)
		{
			short datum_index;

			for (datum_index = data->count; datum_index < live_count; datum_index++)
				((struct datum_header *)((unsigned char *)data->data + (long)data->size * datum_index))->identifier = 0;
		}
	}
}

/* what changed in the game state's allocations since the tick before
ended, as a P record (none if nothing did): word by word where a run of
them differs, the objects' fields the frames write left out. Whether an
object or an element was made or deleted (a P record then taken back: the
whole game state is recorded instead).

Only the parts the code can read are compared (demo_spans_find): those of
the game state as it now is, and those the copy has (a datum or an object
there deleted since). A part the copy does not have (an object or a datum
made since, over a hole or a free datum) is written whole, as the copy's
bytes there are not the game state's as it was. */
struct demo_patch
{
	char type;
	unsigned long start;
	boolean begun;
	boolean structural;
	long skip;
};

/* ... a run of differing bytes (offsets in the allocation) */
static void demo_patch_run(
	struct demo_patch *patch,
	struct demo_allocation const *allocation,
	unsigned long run_start,
	unsigned long run_end)
{
	unsigned char const *live = demo_allocations.base + allocation->offset;

	if (!patch->begun)
	{
		patch->start = demo_record_begin(&demo_recorder.records, patch->type);
		patch->begun = TRUE;
	}
	/* (an object, or an element of any array, made or deleted, or the
	objects changed: by the game's code, whose work outside the game state
	these bytes are not; demo_record_tick_begin takes the whole game state
	instead) */
	/* (but the effects, which the frames make too, a particle striking: only
	data, which the ticks then update) */
	if (!strcmp(allocation->name, "objects") || !strcmp(allocation->name, "object") ||
		(run_start < sizeof(struct data_array) && allocation->size >= sizeof(struct data_array) &&
			((struct data_array const *)live)->signature == 'd@t@' && strcmp(allocation->name, "effect") &&
			strcmp(allocation->name, "effect location")))
	{
		if (!patch->structural && config_boolean("debug.demo_log"))
			platform_log("demos: %s changed outside the ticks (+%lu, %lu bytes)", allocation->name, run_start,
				run_end - run_start);
		patch->structural = TRUE;
	}
	demo_buffer_u32(&demo_recorder.records, allocation->offset + run_start);
	demo_buffer_u32(&demo_recorder.records, run_end - run_start);
	demo_buffer_bytes(&demo_recorder.records, live + run_start, run_end - run_start);
	demo_recorder.patch_bytes += run_end - run_start;
}

/* ... the differing runs of a part both have (offsets in the allocation):
word by word where a run of them differs, joined across short gaps */
static void demo_patch_compare(
	struct demo_patch *patch,
	struct demo_allocation const *allocation,
	unsigned long position,
	unsigned long used)
{
	unsigned char const *live = demo_allocations.base + allocation->offset;
	unsigned char const *shadow = demo_recorder.shadow + allocation->offset;

	while (position < used)
	{
		unsigned long chunk = used - position < 256 ? used - position : 256;
		unsigned long run_start, run_end, word;

		if (!memcmp(live + position, shadow + position, chunk))
		{
			position += chunk;
			continue;
		}
		run_start = run_end = 0;
		for (word = position; word + 4 <= used; word += 4)
		{
			unsigned long address = (unsigned long)(live + word);
			boolean differs;

			while (patch->skip < demo_skip_count && demo_skips[patch->skip] < address)
				patch->skip++;
			differs = memcmp(live + word, shadow + word, 4) != 0 &&
				!(patch->skip < demo_skip_count && demo_skips[patch->skip] == address);
			if (differs)
			{
				if (run_end == 0)
					run_start = word;
				run_end = word + 4;
			}
			else if (run_end && word >= run_end + DEMO_PATCH_JOIN_BYTES)
				break;
			else if (!run_end && word >= position + chunk)
				break;
		}
		if (!run_end)
		{
			position = word > position + chunk ? word : position + chunk;
			continue;
		}
		demo_patch_run(patch, allocation, run_start, run_end);
		position = run_end;
	}
}

static boolean demo_patch_find(
	char type);

static boolean demo_patch_write(
	char type)
{
	unsigned long long start = demo_recorder.timed ? 0 : platform_shared_clock_microseconds();
	boolean structural = demo_patch_find(type);

	if (!demo_recorder.timed)
		demo_recorder.between_microseconds += platform_shared_clock_microseconds() - start;
	return structural;
}

static boolean demo_patch_find(
	char type)
{
	struct demo_spans const *had = &demo_shadow_spans[demo_recorder.shadow_index];
	struct demo_patch patch;
	long index;

	if (!demo_recorder.shadow_valid)
		return FALSE;
	patch.type = type;
	patch.start = 0;
	patch.begun = FALSE;
	patch.structural = FALSE;
	patch.skip = 0;
	demo_skips_find();
	demo_spans_find(&demo_live_spans);
	if (demo_live_spans.failed)
	{
		demo_recorder.records.failed = TRUE;
		return FALSE;
	}
	for (index = 0; index < demo_allocations.count; index++)
	{
		struct demo_allocation const *allocation = &demo_allocations.list[index];
		struct demo_span const *now = demo_live_spans.list;
		struct demo_span const *then = had->list;
		long now_index = demo_live_spans.first[index], now_end = demo_live_spans.first[index + 1];
		long then_index = had->first[index], then_end = had->first[index + 1];
		unsigned long cursor = 0;

		if (allocation->frames)
			continue;
		/* (the parts of either, in order: each piece both have compared, one
		only the game state has written whole) */
		for (;;)
		{
			unsigned long now_start, then_start, piece_start, piece_end;
			boolean in_now, in_then;

			while (now_index < now_end && now[now_index].end <= cursor)
				now_index++;
			while (then_index < then_end && then[then_index].end <= cursor)
				then_index++;
			if (now_index >= now_end && then_index >= then_end)
				break;
			now_start = now_index < now_end ? MAX(now[now_index].start, cursor) : (unsigned long)-1;
			then_start = then_index < then_end ? MAX(then[then_index].start, cursor) : (unsigned long)-1;
			piece_start = MIN(now_start, then_start);
			in_now = now_start == piece_start;
			in_then = then_start == piece_start;
			piece_end = MIN(in_now ? now[now_index].end : now_start, in_then ? then[then_index].end : then_start);
			if (in_then)
			{
				demo_patch_compare(&patch, allocation, piece_start - allocation->offset,
					piece_end - allocation->offset);
			}
			else
			{
				demo_patch_run(&patch, allocation, piece_start - allocation->offset, piece_end - allocation->offset);
			}
			cursor = piece_end;
		}
	}
	if (!patch.begun && type == 'F')
	{
		/* (an F record each time, though nothing changed: the playback's
		windows match the recording's one for one) */
		patch.start = demo_record_begin(&demo_recorder.records, type);
		patch.begun = TRUE;
	}
	if (patch.begun && type == 'P' && patch.structural)
	{
		/* (the record taken back) */
		demo_recorder.records.size = patch.start - 1;
		return TRUE;
	}
	if (patch.begun)
	{
		demo_record_end(&demo_recorder.records, patch.start);
		if (type == 'P')
			demo_recorder.patches++;
	}
	return patch.structural;
}

/* the whole game states taken for what the game's code made or deleted
outside the ticks, as of the tick, against a rate: a few one after
another, and one more each snapshot's ticks (demo.snapshot_seconds). Each
is taken, whatever the rate (the playback stays exact), but past it the
recording warns, once a minute at most: a game whose code does that every
tick takes a whole game state a tick, 1 to 2 GB a minute (a host's OpenCE
players' moves did, before demo_netcode_begin) */
static void demo_structural_refill(
	long tick)
{
	long elapsed = tick - demo_recorder.structural_allowance_tick;

	if (elapsed < 0)
	{
		demo_recorder.structural_allowance = DEMO_STRUCTURAL_BURST;
		demo_recorder.structural_allowance_tick = tick;
	}
	else if (elapsed >= demo_settings.snapshot_ticks)
	{
		long more = elapsed / demo_settings.snapshot_ticks;

		demo_recorder.structural_allowance = MIN(DEMO_STRUCTURAL_BURST, demo_recorder.structural_allowance + more);
		demo_recorder.structural_allowance_tick += more * demo_settings.snapshot_ticks;
	}
}

/* ... one counted (always TRUE: it is taken) */
static boolean demo_structural_whole(
	long tick)
{
	demo_structural_refill(tick);
	if (demo_recorder.structural_allowance > 0)
	{
		demo_recorder.structural_allowance--;
		return TRUE;
	}
	demo_recorder.structural_too_often++;
	if (demo_recorder.structural_warning_tick == NONE ||
		tick - demo_recorder.structural_warning_tick >= DEMO_STRUCTURAL_WARNING_TICKS ||
		tick < demo_recorder.structural_warning_tick)
	{
		demo_recorder.structural_warning_tick = tick;
		platform_log("warning: demos: %s: a whole game state at tick %ld for what the game's code made or deleted "
			"outside the ticks, %ld more often than %d and one each %ld ticks so far (%.2f MB written): the "
			"demo grows by about 1 MB each; demo.c's records miss what made them (debug.demo_log names it)",
			demo_recorder.name, tick, demo_recorder.structural_too_often, DEMO_STRUCTURAL_BURST,
			demo_settings.snapshot_ticks, (double)demo_writer_bytes(demo_recorder.writer) / 1e6);
	}
	return TRUE;
}

/* the frames' input the ticks read, whole, where it changed since it was
last recorded (a C record) */
static void demo_input_write(
	void)
{
	long index;

	if (!demo_recorder.input)
		demo_recorder.input = demo_files_alloc((unsigned long)demo_allocations.size);
	if (!demo_recorder.input)
		return;
	for (index = 0; index < demo_allocations.count; index++)
	{
		struct demo_allocation const *allocation = &demo_allocations.list[index];
		unsigned char const *live = demo_allocations.base + allocation->offset;
		unsigned long start;

		if (!allocation->input ||
			(demo_recorder.input_valid && !memcmp(demo_recorder.input + allocation->offset, live, allocation->size)))
		{
			continue;
		}
		start = demo_record_begin(&demo_recorder.records, 'C');
		demo_buffer_u32(&demo_recorder.records, allocation->offset);
		demo_buffer_u32(&demo_recorder.records, allocation->size);
		demo_buffer_bytes(&demo_recorder.records, live, allocation->size);
		demo_record_end(&demo_recorder.records, start);
		memcpy(demo_recorder.input + allocation->offset, live, allocation->size);
	}
	demo_recorder.input_valid = TRUE;
}

/* the machine's players' cameras as the tick begins, where they changed
since they were last recorded (an O record): the frames move them, and the
ticks read them (material_effects.c's effects by the camera's distance,
players.c's view of the level without a unit) */
static void demo_cameras_write(
	void)
{
	short local_player_index;

	for (local_player_index = 0; local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		struct observer_result const *camera;
		unsigned long start;

		if (local_player_get_player_index(local_player_index) == NONE)
			continue;
		camera = observer_get_camera(local_player_index);
		if (demo_recorder.cameras_valid &&
			!memcmp(&demo_recorder.cameras[local_player_index], camera, sizeof(*camera)))
		{
			continue;
		}
		demo_recorder.cameras[local_player_index] = *camera;
		start = demo_record_begin(&demo_recorder.records, 'O');
		demo_buffer_u8(&demo_recorder.records, (unsigned long)local_player_index);
		demo_buffer_bytes(&demo_recorder.records, camera, sizeof(*camera));
		demo_record_end(&demo_recorder.records, start);
	}
	demo_recorder.cameras_valid = TRUE;
}

static void demo_seeds_write(
	struct demo_buffer *buffer,
	unsigned long global_seed,
	unsigned long local_seed)
{
	unsigned long start = demo_record_begin(buffer, 'S');

	demo_buffer_u32(buffer, global_seed);
	demo_buffer_u32(buffer, local_seed);
	demo_record_end(buffer, start);
}

/* a part of what the game keeps outside the game state and the ticks read:
the game engine's (game_engine_port_demo_state: its flags, by the players
the game began with; its goals, the vehicles' homes, a game type's scores),
then the speakers' mouths (game_sound_port_demo_state), then the wind
(wind.c: its random walk, which the ticks step and an antenna's or a flag's
points are blown by); NULL past the last */
/* the last parts of what the game keeps outside the game state, which a
demo recorded before them has not (demo_engine_state_set): the revert's
stamp, which the scripts' game_reverted compares with the clock
(game_state.c), whether the map is being saved, which the scripts'
game_saving reads and the main loop's frames clear as they save it
(main.c), and the scripted camera's time left, which the frames count down
by their own time and the scripts' camera_time reads (camera_scripting.c);
then a co-op host's measure of how far along each player is, which a team
wipe's respawn regroups by (players.c's players_coop_progress). A part is
only ever added after the last, so that a demo recorded before it holds the
ones before it (demo_later_parts_held); NULL past the last */
static void *demo_outside_later_part(
	short part,
	long *size)
{
	switch (part)
	{
	case 0: return game_state_port_demo_state(size);
	case 1: return main_port_demo_saving_state(size);
	case 2: return scripted_camera_port_demo_state(size);
	case 3: return players_coop_progress_port_demo_state(size);
	}
	return NULL;
}

/* how many of the later parts a G record of recorded_size holds, the
state's size with all of them being whole_size: each one this build has, a
demo recorded before none of them, or before the later ones (the first
three, before the co-op host's measure of progress); NONE where no count
fits */
static short demo_later_parts_held(
	unsigned long recorded_size,
	unsigned long whole_size)
{
	unsigned long size = whole_size;
	long part_size;
	short count = 0;

	while (demo_outside_later_part(count, &part_size))
		count++;
	for (; count >= 0; count--)
	{
		if (recorded_size == size)
			return count;
		if (count > 0)
		{
			demo_outside_later_part((short)(count - 1), &part_size);
			if ((unsigned long)part_size > size)
				return NONE;
			size -= (unsigned long)part_size;
		}
	}
	return NONE;
}

static void *demo_outside_part(
	short part,
	long *size)
{
	short count = 0;
	long part_size;
	void *address;

	address = game_engine_port_demo_state(part, size);
	if (address)
		return address;
	while (game_engine_port_demo_state(count, &part_size))
		count++;
	part = (short)(part - count);
	address = game_sound_port_demo_state(part, size);
	if (address)
		return address;
	count = 0;
	while (game_sound_port_demo_state(count, &part_size))
		count++;
	if (part == count)
		return wind_port_demo_state(size);
	/* (and which players are OpenCE machines', whose units a mixed game
	moves once a tick: network_standard.c) */
	if (part == count + 1)
		return network_standard_port_demo_state(size);
	/* (and the network game a host's ticks read: its players, its co-op
	switches; a playback's is the recording's) */
	if (part == count + 2)
	{
		if (!demo_player.playing)
		{
			struct network_game *game = game_connection() == _game_connection_network_server ?
				network_game_get_game() : NULL;

			if (game)
				memcpy(&demo_network_game, game, sizeof(demo_network_game));
			else
				memset(&demo_network_game, 0, sizeof(demo_network_game));
		}
		*size = sizeof(demo_network_game);
		return &demo_network_game;
	}
	/* (and what the ticks asked of the main loop, with its timers: main.c;
	then what the co-op host's ticks read from outside the game state:
	network_coop.c; then the later parts, which a demo recorded before them
	has not: demo_outside_later_part) */
	part = (short)(part - count - 3);
	address = main_port_demo_state(part, size);
	if (address)
		return address;
	count = 0;
	while (main_port_demo_state(count, &part_size))
		count++;
	if (part < count)
		return NULL;
	part = (short)(part - count);
	address = network_coop_port_demo_state(part, size);
	if (address)
		return address;
	count = 0;
	while (network_coop_port_demo_state(count, &part_size))
		count++;
	return part >= count ? demo_outside_later_part((short)(part - count), size) : NULL;
}

/* ... its parts one after another into state: its size, 0 if it cannot be
had */
static unsigned long demo_engine_state_get(
	unsigned char *state)
{
	unsigned long size = 0;
	short part;
	long part_size;
	void *address;

	for (part = 0; (address = demo_outside_part(part, &part_size)) != NULL; part++)
	{
		if (part_size < 0 || (unsigned long)part_size > DEMO_ENGINE_STATE_SIZE - size)
			return 0;
		memcpy(state + size, address, (size_t)part_size);
		size += (unsigned long)part_size;
	}
	return size;
}

/* ... where it changed since it was last recorded (a G record: its size,
then the runs of bytes that changed, each its offset, its size and its
bytes), or always (a snapshot's, whole: one run of it all): the game
engine's code run outside the ticks (a kill dealt there) changes it, the
game's start set it by its players, and a co-op host's netcode after each
tick changes its parts (network_coop.c) */
static void demo_engine_state_write(
	boolean whole)
{
	static unsigned char *state;
	unsigned long size;
	unsigned long start;

	if (!state)
		state = demo_files_alloc(DEMO_ENGINE_STATE_SIZE);
	if (!demo_recorder.engine_state)
		demo_recorder.engine_state = demo_files_alloc(DEMO_ENGINE_STATE_SIZE);
	if (!state || !demo_recorder.engine_state)
		return;
	size = demo_engine_state_get(state);
	if (!size || (!whole && size == demo_recorder.engine_state_size &&
		!memcmp(state, demo_recorder.engine_state, size)))
	{
		return;
	}
	start = demo_record_begin(&demo_recorder.records, 'G');
	demo_buffer_u32(&demo_recorder.records, size);
	if (whole || size != demo_recorder.engine_state_size)
	{
		demo_buffer_u32(&demo_recorder.records, 0);
		demo_buffer_u32(&demo_recorder.records, size);
		demo_buffer_bytes(&demo_recorder.records, state, size);
	}
	else
	{
		unsigned long position = 0;

		while (position < size)
		{
			unsigned long run_end;

			if (state[position] == demo_recorder.engine_state[position])
			{
				position++;
				continue;
			}
			/* (a run, two this near joined) */
			for (run_end = position + 1; run_end < size; run_end++)
			{
				unsigned long next;

				if (state[run_end] != demo_recorder.engine_state[run_end])
					continue;
				for (next = run_end; next < size && next < run_end + DEMO_PATCH_JOIN_BYTES &&
					state[next] == demo_recorder.engine_state[next]; next++)
				{
				}
				if (next == size || next == run_end + DEMO_PATCH_JOIN_BYTES)
					break;
				run_end = next;
			}
			demo_buffer_u32(&demo_recorder.records, position);
			demo_buffer_u32(&demo_recorder.records, run_end - position);
			demo_buffer_bytes(&demo_recorder.records, state + position, run_end - position);
			position = run_end;
		}
	}
	demo_record_end(&demo_recorder.records, start);
	memcpy(demo_recorder.engine_state, state, size);
	demo_recorder.engine_state_size = size;
}

/* (the recording's) the game engine's state as the tick left it */
static void demo_engine_state_take(
	void)
{
	if (!demo_recorder.engine_state)
		demo_recorder.engine_state = demo_files_alloc(DEMO_ENGINE_STATE_SIZE);
	if (demo_recorder.engine_state)
		demo_recorder.engine_state_size = demo_engine_state_get(demo_recorder.engine_state);
}

/* (the playback's) a G record's runs written over the state as the
playback has it, which is then put back, part by part, if its size is this
build's and each run is in it */
static void demo_engine_state_set(
	unsigned char const *bytes,
	unsigned long length)
{
	static unsigned char *state;
	unsigned long position = 4;
	unsigned long size;
	short part;
	long part_size;
	short later_held;
	void *address;

	if (!state)
		state = demo_files_alloc(DEMO_ENGINE_STATE_SIZE);
	if (!state || length < 4)
		return;
	size = demo_engine_state_get(state);
	/* (a demo recorded before some of the later parts holds those before
	them: the rest are then the playback's own, demo_playback_revert_stamp's,
	the main loop's, the playback's ticks' measure of progress) */
	later_held = size ? demo_later_parts_held(demo_read_u32(bytes), size) : NONE;
	if (later_held == NONE)
		return;
	if (later_held > 0)
		demo_player.later_parts_recorded = TRUE;
	size = demo_read_u32(bytes);
	while (position < length)
	{
		unsigned long offset, run;

		if (length - position < 8)
			return;
		offset = demo_read_u32(bytes + position);
		run = demo_read_u32(bytes + position + 4);
		position += 8;
		if (run > length - position || offset > size || run > size - offset)
			return;
		memcpy(state + offset, bytes + position, run);
		position += run;
	}
	position = 0;
	for (part = 0; (address = demo_outside_part(part, &part_size)) != NULL; part++)
	{
		memcpy(address, state + position, (size_t)part_size);
		position += (unsigned long)part_size;
	}
}

/* the listener, if any, told that a recording started or stopped */
static void demo_recording_tell(
	int started,
	char const *name,
	long tick)
{
	short index;

	for (index = 0; index < DEMO_RECORDING_LISTENERS && demo_listeners[index]; index++)
		demo_listeners[index](started, name, tick);
}

static void demo_record_stop(
	char const *reason)
{
	if (!demo_recorder.recording)
		return;
	if (demo_recorder.writer)
	{
		unsigned long start = demo_record_begin(&demo_recorder.records, 'E');

		demo_buffer_u32(&demo_recorder.records, (unsigned long)demo_recorder.last_tick);
		demo_record_end(&demo_recorder.records, start);
		demo_records_flush();
		demo_recorder.written = demo_writer_close(demo_recorder.writer);
		demo_recorder.writer = NULL;
	}
	platform_log("demos: %s ended (%s): %ld ticks, %ld differences from outside the ticks (%lu bytes), %ld "
		"whole game states for what the game's code made or deleted there (%ld more often than allowed); %.2f MB; the "
		"recording took %.3f ms a tick of the game's thread (and %.3f ms between the ticks' starts and ends)",
		demo_recorder.name, reason, demo_recorder.ticks, demo_recorder.patches, demo_recorder.patch_bytes,
		demo_recorder.structural_snapshots, demo_recorder.structural_too_often, (double)demo_recorder.written / 1e6,
		demo_recorder.ticks ? (double)demo_recorder.work_microseconds / 1000.0 / (double)demo_recorder.ticks : 0.0,
		demo_recorder.ticks ? (double)demo_recorder.between_microseconds / 1000.0 / (double)demo_recorder.ticks : 0.0);
	demo_recorder.recording = FALSE;
	demo_recorder.shadow_valid = FALSE;
	demo_settings.read = FALSE;
	demo_recording_tell(0, NULL, demo_recorder.last_tick);
}

/* whether this tick's game is one to record: a game of a map (not the main
menu's scene, nor the menus' pictures' pass), this machine's own or its
host's, not a demo playing */
static boolean demo_record_wanted(
	void)
{
	demo_settings_read();
	return demo_settings.record && !demo_player.playing && !demo_player.requested && !game_time_menu_scene() &&
		!menu_pictures_preparing() && !benchmark_active() && game_connection() != _game_connection_network_client &&
		global_scenario_index != NONE && !demo_recorder.stopped;
}

/* the demo being recorded ended as the game quits: its last blocks written */
static void demo_record_at_exit(
	void)
{
	demo_record_stop("the game quit");
}

static void demo_record_start(
	long tick)
{
	static boolean at_exit;

	unsigned char header[DEMO_HEADER_SIZE];
	char folder[512], path[768];
	char const *map = tag_get_name(global_scenario_index);
	char const *short_name = strrchr(map, '\\');
	unsigned long stamp = (unsigned long)time(NULL);

	short_name = short_name ? short_name + 1 : map;
	if (!demo_recorder.shadow)
		demo_recorder.shadow = demo_files_alloc((size_t)demo_allocations.size);
	demo_recorder.shadows[demo_recorder.shadow_index] = demo_recorder.shadow;
	if (!demo_recorder.shadow || !demo_files_folder(folder, sizeof(folder), FALSE))
	{
		demo_recorder.stopped = TRUE;
		return;
	}
	{
		time_t now = (time_t)stamp;
		struct tm const *moment = localtime(&now);

		if (moment)
		{
			snprintf(demo_recorder.name, sizeof(demo_recorder.name), "%04d%02d%02d-%02d%02d%02d-%.40s.demo",
				moment->tm_year + 1900, moment->tm_mon + 1, moment->tm_mday, moment->tm_hour, moment->tm_min,
				moment->tm_sec, short_name);
		}
		else
			snprintf(demo_recorder.name, sizeof(demo_recorder.name), "%lu-%.40s.demo", stamp, short_name);
	}
	snprintf(path, sizeof(path), "%s/%s", folder, demo_recorder.name);
	demo_files_retain(demo_settings.keep_count > 0 ? demo_settings.keep_count - 1 : 0, demo_settings.keep_megabytes,
		NULL);
	demo_header_write(header);
	header[80 + 7 * 4] = (unsigned char)stamp;
	header[80 + 7 * 4 + 1] = (unsigned char)(stamp >> 8);
	header[80 + 7 * 4 + 2] = (unsigned char)(stamp >> 16);
	header[80 + 7 * 4 + 3] = (unsigned char)(stamp >> 24);
	demo_recorder.writer = demo_writer_open(path, header, sizeof(header));
	if (!demo_recorder.writer)
	{
		demo_recorder.stopped = TRUE;
		return;
	}
	if (!at_exit)
		at_exit = atexit(demo_record_at_exit) == 0;
	demo_recorder.recording = TRUE;
	demo_recorder.records.size = 0;
	demo_recorder.records.failed = FALSE;
	demo_recorder.snapshot_failed = FALSE;
	demo_recorder.block_first_tick = tick;
	demo_recorder.block_ticks = 0;
	demo_recorder.ticks = 0;
	demo_recorder.patches = 0;
	demo_recorder.patch_bytes = 0;
	demo_recorder.structural_snapshots = 0;
	demo_recorder.structural_allowance = DEMO_STRUCTURAL_BURST;
	demo_recorder.structural_allowance_tick = tick;
	demo_recorder.structural_too_often = 0;
	demo_recorder.structural_warning_tick = NONE;
	demo_recorder.netcode = FALSE;
	demo_recorder.written = 0;
	demo_recorder.work_microseconds = 0;
	demo_recorder.between_microseconds = 0;
	demo_recorder.pause_copy_due = FALSE;
	demo_recorder.loaded = FALSE;
	demo_recorder.input_valid = FALSE;
	demo_recorder.cameras_valid = FALSE;
	demo_recorder.practice = FALSE;
	/* (a multiplayer game's variant, for its playback's game) */
	{
		unsigned long start = demo_record_begin(&demo_recorder.records, 'V');

		demo_buffer_u32(&demo_recorder.records, sizeof(game_variant_global));
		demo_buffer_bytes(&demo_recorder.records, &game_variant_global, sizeof(game_variant_global));
		demo_buffer_u32(&demo_recorder.records, (unsigned long)sizeof(struct game_variant_options));
		demo_buffer_bytes(&demo_recorder.records, game_variant_options_get(), (unsigned long)sizeof(struct game_variant_options));
		demo_record_end(&demo_recorder.records, start);
	}
	platform_log("demos: recording %s", demo_recorder.name);
	demo_recording_tell(1, demo_recorder.name, tick);
}

/* the PRACTICE mark as it changed since the demo's last Q (practice.c), a
Q record after the tick's T: its tick, whether it is on, and why */
static void demo_record_practice(
	long tick)
{
	boolean marked = practice_marked();
	unsigned char on = marked ? 1 : 0;
	char const *reason = marked ? practice_reason() : "";
	unsigned long start;

	if (marked == demo_recorder.practice)
		return;
	demo_recorder.practice = marked;
	start = demo_record_begin(&demo_recorder.records, 'Q');
	demo_buffer_u32(&demo_recorder.records, (unsigned long)tick);
	demo_buffer_bytes(&demo_recorder.records, &on, 1);
	demo_buffer_bytes(&demo_recorder.records, reason, (unsigned long)strlen(reason));
	demo_record_end(&demo_recorder.records, start);
	platform_log("demos: the PRACTICE mark %s at tick %ld%s%s", marked ? "on" : "off", tick, marked ? ": " : "",
		reason);
}

static void demo_record_tick_begin(
	long tick)
{
	unsigned long seeds[2];
	unsigned long start;
	boolean structural;

	if (!demo_recorder.recording)
	{
		if (!demo_record_wanted())
			return;
		demo_record_start(tick);
		if (!demo_recorder.recording)
			return;
		start = demo_record_begin(&demo_recorder.records, 'T');
		demo_buffer_u32(&demo_recorder.records, (unsigned long)tick);
		demo_buffer_u32(&demo_recorder.records, (unsigned long)sim_rate_next());
		demo_record_end(&demo_recorder.records, start);
		demo_record_practice(tick);
		demo_snapshot_block(tick, FLAG(_demo_snapshot_start_bit));
	}
	else
	{
		start = demo_record_begin(&demo_recorder.records, 'T');
		demo_buffer_u32(&demo_recorder.records, (unsigned long)tick);
		demo_buffer_u32(&demo_recorder.records, (unsigned long)sim_rate_next());
		demo_record_end(&demo_recorder.records, start);
		demo_record_practice(tick);
		structural = FALSE;
		if (!demo_recorder.loaded)
		{
			if (demo_patch_write('P') && demo_structural_whole(tick))
			{
				demo_recorder.loaded = TRUE;
				structural = TRUE;
				demo_recorder.structural_snapshots++;
			}
		}
		/* (a whole game state for a reload too, a death's revert to the last
		checkpoint as much as the pause menu's: the checkpoint the playback's
		own revert takes was saved as the frames had left the game state, and
		the frames are not the recording's) */
		if (demo_recorder.loaded)
		{
			if (config_boolean("debug.demo_log"))
				platform_log("demos: the whole game state at tick %ld (%s)", tick,
					structural ? "made or deleted outside the ticks" : "a saved game or checkpoint loaded");
			demo_snapshot_block(tick, FLAG(_demo_snapshot_loaded_bit));
		}
		else
		{
			demo_input_write();
			random_math_port_seeds(&seeds[0], &seeds[1]);
			if (seeds[0] != demo_recorder.end_seeds[0] || seeds[1] != demo_recorder.end_seeds[1])
				demo_seeds_write(&demo_recorder.records, seeds[0], seeds[1]);
			if (tick - demo_recorder.last_snapshot_tick >= demo_settings.snapshot_ticks ||
				tick < demo_recorder.last_snapshot_tick)
			{
				demo_snapshot_block(tick, FLAG(_demo_snapshot_seek_bit));
			}
		}
	}
	demo_cameras_write();
	demo_engine_state_write(demo_recorder.last_snapshot_tick == tick);
	demo_recorder.loaded = FALSE;
	demo_recorder.in_tick = TRUE;
	/* (a K's input is the input as it then was) */
	if (demo_recorder.input && demo_recorder.last_snapshot_tick == tick)
	{
		long index;

		for (index = 0; index < demo_allocations.count; index++)
		{
			if (demo_allocations.list[index].input)
			{
				memcpy(demo_recorder.input + demo_allocations.list[index].offset,
					demo_allocations.base + demo_allocations.list[index].offset, demo_allocations.list[index].size);
			}
		}
	}
	if (!demo_recorder.block_ticks)
		demo_recorder.block_first_tick = tick;
}

static void demo_record_tick_end(
	long tick)
{
	unsigned long start;

	demo_recorder.in_tick = FALSE;
	if (!demo_recorder.recording)
		return;
	/* (the tick's end, after every record its code made: its T's number,
	the clock's before it counts the tick) */
	start = demo_record_begin(&demo_recorder.records, 'Z');
	demo_buffer_u32(&demo_recorder.records, (unsigned long)(tick - 1));
	demo_record_end(&demo_recorder.records, start);
	demo_shadow_take();
	if (tick % DEMO_HASH_TICKS == 0 && demo_recorder.shadow_valid)
	{
		unsigned long values;

		/* (the whole's, then each allocation's, to name where a playback
		parts from it: of the copy just taken, on the hasher's thread, the
		record's values written once it has them) */
		start = demo_record_begin(&demo_recorder.records, 'H');
		demo_buffer_u32(&demo_recorder.records, (unsigned long)tick);
		values = demo_recorder.records.size;
		demo_buffer_reserve(&demo_recorder.records, 4 + (unsigned long)demo_allocations.count * 4);
		if (!demo_recorder.records.failed)
		{
			memset(demo_recorder.records.data + values, 0, 4 + (unsigned long)demo_allocations.count * 4);
			demo_recorder.records.size += 4 + (unsigned long)demo_allocations.count * 4;
		}
		demo_record_end(&demo_recorder.records, start);
		demo_skips_find();
		demo_hasher_ask(values);
	}
	demo_engine_state_take();
	random_math_port_seeds(&demo_recorder.end_seeds[0], &demo_recorder.end_seeds[1]);
	demo_recorder.ticks++;
	demo_recorder.last_tick = tick;
	/* (each 5 minutes, how the recording goes) */
	if (demo_recorder.ticks % (5 * 60 * TICKS_PER_SECOND) == 0)
	{
		platform_log("demos: %s: %ld minutes, %.2f MB written, %.3f ms a tick of the game's thread (and %.3f ms "
			"between the ticks' starts and ends: an open tick's sub-steps, the netcode's work)", demo_recorder.name,
			demo_recorder.ticks / (60 * TICKS_PER_SECOND), (double)demo_writer_bytes(demo_recorder.writer) / 1e6,
			(double)demo_recorder.work_microseconds / 1000.0 / (double)demo_recorder.ticks,
			(double)demo_recorder.between_microseconds / 1000.0 / (double)demo_recorder.ticks);
	}
	if (++demo_recorder.block_ticks >= DEMO_BLOCK_TICKS)
		demo_records_flush();
	if (demo_recorder.records.failed || demo_recorder.snapshot_failed)
	{
		demo_record_stop("out of memory");
		demo_recorder.stopped = TRUE;
	}
}

void demo_record_tick_actions_begin(
	void)
{
	random_math_port_seeds(&demo_recorder.bots_seeds[0], &demo_recorder.bots_seeds[1]);
}

void demo_record_tick_actions(
	struct player_action const *actions)
{
	struct data_iterator iterator;
	unsigned long seeds[2];
	unsigned long start;

	if (!demo_recorder.recording)
		return;
	start = demo_record_begin(&demo_recorder.records, 'A');
	data_iterator_new(&iterator, player_data);
	while (data_iterator_next(&iterator))
	{
		short index = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);

		demo_buffer_u8(&demo_recorder.records, (unsigned long)index);
		demo_buffer_bytes(&demo_recorder.records, &actions[index], sizeof(actions[index]));
	}
	demo_record_end(&demo_recorder.records, start);
	/* (the seeds the bots took: their playback has no bots) */
	random_math_port_seeds(&seeds[0], &seeds[1]);
	if (seeds[0] != demo_recorder.bots_seeds[0] || seeds[1] != demo_recorder.bots_seeds[1])
		demo_seeds_write(&demo_recorder.records, seeds[0], seeds[1]);
}

static void demo_unit_controls_get(
	long unit_index,
	struct demo_unit_controls *controls)
{
	struct unit_datum *unit = unit_get(unit_index);

	controls->control_flags = unit->unit.control_flags;
	controls->throttle = unit->unit.throttle;
	controls->primary_trigger = unit->unit.primary_trigger;
	controls->desired_facing_vector = unit->unit.desired_facing_vector;
	controls->desired_aiming_vector = unit->unit.desired_aiming_vector;
	controls->desired_looking_vector = unit->unit.desired_looking_vector;
	controls->pressed_flags = 0;
}

void demo_substep_begin(
	short substep_index)
{
	struct data_iterator iterator;
	struct player_datum *player;

	if (substep_index == 0)
		return;
	if (demo_player.playing)
	{
		demo_player.pressed_count = 0;
		return;
	}
	if (!demo_recorder.recording)
		return;
	data_iterator_new(&iterator, player_data);
	while ((player = data_iterator_next(&iterator)) != NULL)
	{
		short index = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);

		demo_recorder.substep_units[index] = player->unit_index;
		if (player->unit_index != NONE && unit_try_and_get(player->unit_index))
			demo_unit_controls_get(player->unit_index, &demo_recorder.substep_before[index]);
		else
			demo_recorder.substep_units[index] = NONE;
	}
}

static void demo_record_substep_end(
	short substep_index,
	short substep_count)
{
	struct data_iterator iterator;
	struct player_datum *player;
	unsigned long start;

	start = demo_record_begin(&demo_recorder.records, 'U');
	demo_buffer_u32(&demo_recorder.records, (unsigned long)game_time_get());
	demo_buffer_u8(&demo_recorder.records, (unsigned long)substep_index);
	demo_buffer_u8(&demo_recorder.records, (unsigned long)substep_count);
	data_iterator_new(&iterator, player_data);
	/* (the first sub-step's controls are the tick's own, its A) */
	while (substep_index > 0 && (player = data_iterator_next(&iterator)) != NULL)
	{
		short index = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);
		struct demo_unit_controls after;

		if (player->unit_index == NONE || player->unit_index != demo_recorder.substep_units[index] ||
			!unit_try_and_get(player->unit_index))
		{
			continue;
		}
		demo_unit_controls_get(player->unit_index, &after);
		after.pressed_flags = player_control_substep_pressed_flags(player->unit_index);
		if (!after.pressed_flags && !memcmp(&after, &demo_recorder.substep_before[index], sizeof(after)))
			continue;
		demo_buffer_u8(&demo_recorder.records, (unsigned long)index);
		demo_buffer_u32(&demo_recorder.records, (unsigned long)player->unit_index);
		demo_buffer_bytes(&demo_recorder.records, &after, sizeof(after));
	}
	demo_record_end(&demo_recorder.records, start);
}

void demo_note_state_loaded(
	void)
{
	demo_recorder.loaded = TRUE;
}

void demo_note_new_map(
	void)
{
	demo_record_stop("a new map");
	demo_recorder.stopped = FALSE;
	/* (a demo's map as it loads: its game's variant, for its game engine;
	a multiplayer game's plays as a game of this machine's own) */
	if (demo_player.playing && !demo_player.started && demo_player.variant_read)
	{
		game_set_game_variant(&demo_player.variant);
		game_set_game_variant_options(&demo_player.variant_options);
	}
	if (demo_player.playing && demo_player.started)
		demo_player.ended = TRUE;
}

/* the clip key pressed (xinput_sdl.c, as it reads the keys): marked at the
next frame's start, on the game's thread */
static volatile long demo_clip_requests;

void demo_clip_request(
	void)
{
	__sync_fetch_and_add(&demo_clip_requests, 1);
}

void demo_bookmark(
	void)
{
	unsigned long start;

	if (!demo_recorder.recording)
		return;
	demo_settings_read();
	start = demo_record_begin(&demo_recorder.records, 'B');
	demo_buffer_u32(&demo_recorder.records, (unsigned long)game_time_get());
	demo_buffer_u32(&demo_recorder.records, (unsigned long)(demo_settings.clip_seconds * 1000.f));
	demo_record_end(&demo_recorder.records, start);
	platform_log("demos: the last %.0f s of %s marked as a clip", demo_settings.clip_seconds, demo_recorder.name);
}

void demo_record_bot_command(
	char const *line)
{
	unsigned long start;

	if (!demo_recorder.recording)
		return;
	start = demo_record_begin(&demo_recorder.records, 'W');
	demo_buffer_u32(&demo_recorder.records, (unsigned long)game_time_get());
	demo_buffer_bytes(&demo_recorder.records, line, (unsigned long)strlen(line));
	demo_record_end(&demo_recorder.records, start);
}

/* ---------- what the frames put in while a tick is open */

/* what changed since the shadow was taken, as an M record of the sub-step
it comes before (none if nothing did), written as the bytes are, whatever
made them: the open tick cannot take a whole game state. (Of sub-step 0:
what came between two ticks before a netcode event, demo_event_begin.)
Whether an object or an element was made or deleted */
static boolean demo_open_patch_write(
	short substep_index)
{
	unsigned long start = demo_record_begin(&demo_recorder.records, 'M');
	unsigned long size_before;
	boolean structural;

	demo_buffer_u8(&demo_recorder.records, (unsigned long)substep_index);
	size_before = demo_recorder.records.size;
	structural = demo_patch_write('F');
	/* (the F record's own type and length dropped, its ranges kept) */
	if (demo_recorder.records.size >= size_before + 5)
	{
		memmove(demo_recorder.records.data + size_before, demo_recorder.records.data + size_before + 5,
			demo_recorder.records.size - size_before - 5);
		demo_recorder.records.size -= 5;
	}
	if (demo_recorder.records.size == size_before)
		demo_recorder.records.size = start - 1;
	else
		demo_record_end(&demo_recorder.records, start);
	return structural;
}

void demo_tick_pause(
	void)
{
	demo_recorder.in_tick = FALSE;
	demo_recorder.paused = FALSE;
	/* (the playback's: as the sub-step left it, for the next's start) */
	if (demo_player.playing && demo_player.started && demo_recorder.shadow)
	{
		demo_shadow_take();
		demo_recorder.paused = TRUE;
		return;
	}
	if (demo_player.playing || !demo_recorder.recording)
		return;
	/* (the copy taken once the frame's steps are run, demo_steps_end: none
	if the next sub-step runs straight after this one, nothing between) */
	random_math_port_seeds(&demo_recorder.pause_seeds[0], &demo_recorder.pause_seeds[1]);
	demo_recorder.paused = TRUE;
	demo_recorder.pause_copy_due = TRUE;
}

void demo_steps_end(
	void)
{
	if (!demo_recorder.pause_copy_due)
		return;
	demo_recorder.pause_copy_due = FALSE;
	if (demo_recorder.recording && !demo_player.playing)
		demo_shadow_take();
}

static void demo_playback_resume(short substep_index);
static void demo_playback_open_records(short substep_index);

void demo_substep_resume(
	short substep_index)
{
	if (demo_player.playing)
	{
		if (demo_player.started && demo_recorder.paused)
			demo_shadow_restore();
		demo_recorder.paused = FALSE;
		if (demo_player.started)
			demo_playback_resume(substep_index);
		demo_recorder.in_tick = TRUE;
		return;
	}
	if (!demo_recorder.recording)
		return;
	demo_recorder.in_tick = TRUE;
	if (!demo_recorder.paused)
		return;
	demo_recorder.paused = FALSE;
	/* (run straight after the sub-step before: nothing came between) */
	if (demo_recorder.pause_copy_due)
	{
		demo_recorder.pause_copy_due = FALSE;
		return;
	}
	demo_open_patch_write(substep_index);
	/* (and the frames' input, which they moved meanwhile and the sub-step
	reads: the HUD's crosshair by the aim assist's level; the cameras, by
	which a hit's damage indicator points; and the seeds, an event's code
	took) */
	demo_cameras_write();
	demo_input_write();
	{
		unsigned long seeds[2];

		random_math_port_seeds(&seeds[0], &seeds[1]);
		if (seeds[0] != demo_recorder.pause_seeds[0] || seeds[1] != demo_recorder.pause_seeds[1])
			demo_seeds_write(&demo_recorder.records, seeds[0], seeds[1]);
	}
	demo_engine_state_write(FALSE);
}

/* ---------- what the netcode puts in, inside a tick */

void demo_foreign_begin(
	void)
{
	demo_recorder.foreign = FALSE;
	if (!demo_recorder.recording || !demo_recorder.in_tick || game_connection() != _game_connection_network_server)
		return;
	/* (the shadow, the tick's start's baseline already taken, is free until
	the tick's end) */
	demo_shadow_take();
	demo_recorder.foreign = TRUE;
}

static void demo_playback_foreign(void);

void demo_foreign_end(
	void)
{
	if (demo_player.playing && demo_player.started)
	{
		if (demo_recorder.in_tick)
			demo_playback_foreign();
		return;
	}
	if (!demo_recorder.foreign)
		return;
	demo_recorder.foreign = FALSE;
	demo_patch_write('F');
}

static boolean demo_playback_decide(boolean decision);

boolean demo_decide(
	boolean decision)
{
	unsigned long start;

	if (demo_player.playing && demo_player.started)
		return demo_recorder.in_tick ? demo_playback_decide(decision) : decision;
	if (!demo_recorder.recording || !demo_recorder.in_tick || game_connection() != _game_connection_network_server)
		return decision;
	start = demo_record_begin(&demo_recorder.records, 'D');
	demo_buffer_u8(&demo_recorder.records, decision ? 1 : 0);
	demo_record_end(&demo_recorder.records, start);
	return decision;
}

static char demo_playback_record(unsigned char const **bytes, unsigned long *length, boolean take);

boolean demo_decide_frames(
	boolean decision)
{
	unsigned char const *bytes;
	unsigned long length;
	unsigned long start;

	if (demo_player.playing && demo_player.started)
	{
		if (!demo_recorder.in_tick || demo_playback_record(&bytes, &length, FALSE) != 'L' || length < 1)
			return decision;
		demo_playback_record(&bytes, &length, TRUE);
		return bytes[0] != 0;
	}
	if (!demo_recorder.recording || !demo_recorder.in_tick)
		return decision;
	start = demo_record_begin(&demo_recorder.records, 'L');
	demo_buffer_u8(&demo_recorder.records, decision ? 1 : 0);
	demo_record_end(&demo_recorder.records, start);
	return decision;
}

void demo_decide_reals(
	long object_index,
	real *values,
	short count)
{
	unsigned char const *bytes;
	unsigned long length;
	unsigned long start;
	short index;

	if (count <= 0 || count > 8)
		return;
	if (demo_player.playing && demo_player.started)
	{
		real played[8];

		if (!demo_recorder.in_tick || demo_playback_record(&bytes, &length, FALSE) != 'I' ||
			length != 4 + count * sizeof(real) || demo_read_u32(bytes) != (unsigned long)object_index)
		{
			static long reported;

			if (config_boolean("debug.demo_verify") && reported++ < 10)
			{
				char type = demo_playback_record(&bytes, &length, FALSE);

				platform_log("demos: verify: tick %ld, object %lx's numbers not the next record (a %c, of %lx)",
					demo_player.last_tick, (unsigned long)object_index, type ? type : '0',
					type == 'I' && length >= 4 ? demo_read_u32(bytes) : 0);
			}
			return;
		}
		demo_playback_record(&bytes, &length, TRUE);
		memcpy(played, bytes + 4, length - 4);
		for (index = 0; index < count; index++)
		{
			if (!valid_real(played[index]))
				return;
		}
		memcpy(values, played, length - 4);
		return;
	}
	if (!demo_recorder.recording || !demo_recorder.in_tick)
		return;
	start = demo_record_begin(&demo_recorder.records, 'I');
	demo_buffer_u32(&demo_recorder.records, (unsigned long)object_index);
	demo_buffer_bytes(&demo_recorder.records, values, (unsigned long)count * sizeof(real));
	demo_record_end(&demo_recorder.records, start);
}

/* ---------- what the netcode does outside the ticks */

boolean demo_event_begin(
	char type,
	void const *bytes,
	unsigned long size)
{
	unsigned long seeds[2];
	unsigned long start;

	if (demo_player.playing || !demo_recorder.recording || demo_recorder.in_tick || !demo_recorder.shadow_valid ||
		game_connection() != _game_connection_network_server)
	{
		return FALSE;
	}
	/* (what reached the game state before it, as the difference it comes
	after: of the open tick's next sub-step, else before the next tick; one
	of the game's code there is the whole game state at the next tick's
	start) */
	if (demo_recorder.paused)
		demo_open_patch_write(sim_substep_next());
	else if (demo_open_patch_write(0) && demo_structural_whole(game_time_get()))
		demo_recorder.loaded = TRUE;
	/* (the cameras as the frames left them, which the event's code reads:
	a hit's damage indicator points from its player's camera) */
	demo_cameras_write();
	/* (the seeds as the event's code takes them: the game's global seed,
	the frames' local seed, which its effects take) */
	random_math_port_seeds(&seeds[0], &seeds[1]);
	start = demo_record_begin(&demo_recorder.records, type);
	demo_buffer_u32(&demo_recorder.records, seeds[0]);
	demo_buffer_u32(&demo_recorder.records, random_math_port_frame_seed());
	demo_buffer_bytes(&demo_recorder.records, bytes, size);
	demo_record_end(&demo_recorder.records, start);
	return TRUE;
}

void demo_event_end(
	void)
{
	/* (what the event's code did is the playback's code's to do again: the
	differences after it are from where it left the game state) */
	if (!demo_player.playing && demo_recorder.recording && !demo_recorder.in_tick)
		demo_shadow_take();
}

/* ---------- what the netcode puts in after a tick */

void demo_netcode_begin(
	void)
{
	unsigned long size;

	demo_recorder.netcode = FALSE;
	if (demo_player.playing || !demo_recorder.recording || demo_recorder.in_tick || demo_recorder.paused ||
		!demo_recorder.shadow_valid || game_connection() != _game_connection_network_server)
	{
		return;
	}
	/* (what reached the game state before it, as a difference of its own:
	one of the game's code there is the whole game state at the next
	tick's start, as before an event) */
	size = demo_recorder.records.size;
	if (demo_open_patch_write(0) && demo_structural_whole(game_time_get()))
		demo_recorder.loaded = TRUE;
	if (demo_recorder.records.size != size)
		demo_shadow_take();
	demo_recorder.netcode = TRUE;
}

void demo_netcode_end(
	void)
{
	unsigned long size;

	if (!demo_recorder.netcode)
		return;
	demo_recorder.netcode = FALSE;
	if (!demo_recorder.recording || demo_recorder.in_tick)
		return;
	/* (what it changed, as the bytes are: the units it moved, with their
	cluster references, as the clients' predictions taken at a tick's
	start are, F) */
	size = demo_recorder.records.size;
	demo_open_patch_write(0);
	if (demo_recorder.records.size != size)
		demo_shadow_take();
}

/* ---------- playback */

boolean demo_playing(
	void)
{
	return demo_player.playing;
}

long demo_playback_sim_rate(
	void)
{
	return demo_player.playing && demo_player.started ? demo_player.rate : 0;
}

boolean demo_playback_rules(
	unsigned long *rules)
{
	if (!demo_player.playing)
		return FALSE;
	*rules = demo_player.rules;
	return TRUE;
}

boolean demo_playback_max_bodies(
	long *bodies)
{
	if (!demo_player.playing)
		return FALSE;
	*bodies = demo_player.max_bodies;
	return TRUE;
}

/* (only inside the ticks: the frames, the menus and the netcode stay
those of a game of this machine's own. A multiplayer game's ticks run as
this machine's, as they always did: what the host decided by its machines
in them is recorded, D and F) */
static boolean demo_playback_as_host(
	void)
{
	return demo_player.playing && demo_recorder.in_tick && demo_player.connection == _game_connection_network_server &&
		global_scenario && global_scenario->type == _scenario_type_solo && !game_engine_running();
}

boolean demo_playback_connection(
	short *connection)
{
	if (!demo_playback_as_host())
		return FALSE;
	*connection = (short)demo_player.connection;
	return TRUE;
}

struct network_game *demo_playback_network_game(
	void)
{
	return demo_playback_as_host() ? &demo_network_game : NULL;
}

struct network_game *demo_playback_recorded_game(
	void)
{
	return demo_player.playing && demo_player.connection == _game_connection_network_server ? &demo_network_game :
		NULL;
}

/* a playback over: the game quits (debug.demo_quit, or a demo that cannot be
played), or goes back to the main menu */
static void demo_playback_end(
	boolean quit)
{
	if (quit)
	{
		platform_log("exiting after the demo (debug.demo_quit)");
		exit(0);
	}
	main_goto_main_menu();
}

static void demo_playback_stop(
	char const *reason,
	boolean failed)
{
	if (!demo_player.playing)
		return;
	platform_log("demos: the playback of %s ended at tick %ld (%s): %ld ticks played, %ld hashes as recorded%s; "
		"%ld of the recording's records of the ticks' code left untaken", demo_player.path, demo_player.last_tick,
		reason, demo_player.ticks, demo_player.hashes_matched,
		demo_player.diverged ? ", but it parted from the recording" : "", demo_player.records_left);
	demo_reader_close(demo_player.file);
	demo_player.file = NULL;
	demo_files_free(demo_player.blocks);
	demo_player.blocks = NULL;
	demo_files_free(demo_player.block);
	demo_player.block = NULL;
	demo_player.playing = FALSE;
	demo_player.started = FALSE;
	demo_player.at_end = FALSE;
	demo_player.step_ticks = 0;
	demo_player.seek_exact_active = FALSE;
	demo_player.seek_target_tick = 0;
	demo_player.seek_restore_paused = FALSE;
	demo_player.highlight_count = 0;
	demo_player.stat_tracker_valid = FALSE;
	if (game_time_initialized())
	{
		game_time_set_speed(1.f);
		game_time_set_paused(FALSE);
	}
	sound_pause(FALSE);
	/* Never hard-exit interactive Theater playback on end/record-mismatch unless
	debug.demo_quit was explicitly requested; return cleanly to the main menu. */
	demo_playback_end(demo_player.quit_at_end);
}

/* the next block the playback takes (a seek's snapshot skipped) read and
unpacked: whether there was one */
/* a block read and unpacked into the playback's block: whether it was */
static boolean demo_playback_read_block(
	struct demo_block_entry const *entry)
{
	unsigned char *packed;
	boolean unpacked;

	{
		packed = demo_files_alloc(entry->packed_size ? entry->packed_size : 1);
		demo_files_free(demo_player.block);
		demo_player.block = demo_files_alloc(entry->size ? entry->size : 1);
		demo_player.block_size = 0;
		demo_player.cursor = 0;
		if (!packed || !demo_player.block)
		{
			demo_files_free(packed);
			return FALSE;
		}
		unpacked = demo_reader_read(demo_player.file, entry->offset + DEMO_BLOCK_HEADER_SIZE, packed,
				entry->packed_size) &&
			demo_files_unpack(packed, entry->packed_size, demo_player.block, entry->size);
		demo_files_free(packed);
		if (!unpacked)
			return FALSE;
		demo_player.block_size = entry->size;
		return TRUE;
	}
}

static struct demo_allocation const *demo_allocation_holding(unsigned long offset, unsigned long size);

/* (debug.demo_verify) a seek's snapshot, as the playback reaches its tick,
compared with the playback's game state: the first bytes apart in each
allocation the ticks keep logged (the objects' by object), to find where a
playback parts */
/* whether the game state's offset is in a part the ticks can read (one of
spans', which are in order) */
static boolean demo_spans_hold(
	struct demo_spans const *spans,
	unsigned long offset)
{
	long low = 0;
	long high = spans->count;

	while (low < high)
	{
		long middle = low + (high - low) / 2;

		if (spans->list[middle].end <= offset)
			low = middle + 1;
		else
			high = middle;
	}
	return low < spans->count && spans->list[low].start <= offset;
}

static void demo_playback_verify(
	struct demo_block_entry const *entry)
{
	unsigned char *packed = demo_files_alloc(entry->packed_size);
	unsigned char *data = demo_files_alloc(entry->size);
	unsigned long position = 21;
	long logged = 0;

	if (packed && data && demo_reader_read(demo_player.file, entry->offset + DEMO_BLOCK_HEADER_SIZE, packed,
		entry->packed_size) && demo_files_unpack(packed, entry->packed_size, data, entry->size) && entry->size > 21)
	{
		demo_skips_find();
		/* (as the hash: a data array's free datums and a pool's holes, which
		no tick reads, left out) */
		demo_spans_find(&demo_live_spans);
		while (position + 8 <= entry->size && logged < 40)
		{
			unsigned long offset = demo_read_u32(data + position);
			unsigned long size = demo_read_u32(data + position + 4);
			struct demo_allocation const *allocation;
			unsigned long index;

			position += 8;
			if (size > entry->size - position)
				break;
			allocation = demo_allocation_holding(offset, size);
			if (allocation && !allocation->frames)
			{
				for (index = 0; index + 4 <= size && logged < 40; index += 4)
				{
					unsigned long address = (unsigned long)(demo_allocations.base + offset + index);
					long skip;
					boolean skipped = FALSE;

					if (!memcmp(data + position + index, demo_allocations.base + offset + index, 4) ||
						(!demo_live_spans.failed && !demo_spans_hold(&demo_live_spans, offset + index)))
					{
						continue;
					}
					for (skip = 0; skip < demo_skip_count; skip++)
						skipped |= demo_skips[skip] == address;
					if (skipped)
						continue;
					{
						char where[160];

						where[0] = 0;
						/* (in the objects: which object, and where in it) */
						if (!strcmp(allocation->name, "objects"))
						{
							struct memory_pool const *pool = (struct memory_pool const *)(demo_allocations.base + offset);
							struct memory_pool_block const *block;
							long blocks = 0;

							for (block = pool->first_block; block && blocks++ < 100000; block = block->next_block)
							{
								unsigned char const *start = (unsigned char const *)block;

								if ((unsigned long)address >= (unsigned long)start &&
									(unsigned long)address < (unsigned long)start + (unsigned long)block->size)
								{
									struct object_datum const *object = (struct object_datum const *)(block + 1);

									snprintf(where, sizeof(where), " (object %s, type %d, +0x%lx, parent %lx)",
										tag_get_name(object->definition_index), object->object.type,
										(unsigned long)address - (unsigned long)object,
										(unsigned long)object->object.parent_object_index);
									break;
								}
							}
						}
						platform_log("demos: verify tick %lu: %s +%lu%s: recorded %08lx, played %08lx", entry->first_tick,
							allocation->name, index, where, demo_read_u32(data + position + index),
							demo_read_u32(demo_allocations.base + offset + index));
					}
					logged++;
				}
			}
			position += size;
		}
		if (!logged)
			platform_log("demos: verify tick %lu: as recorded", entry->first_tick);
	}
	demo_files_free(packed);
	demo_files_free(data);
}

static boolean demo_playback_next_block(
	void)
{
	while (demo_player.next_block < demo_player.block_count)
	{
		struct demo_block_entry const *entry = &demo_player.blocks[demo_player.next_block++];

		if (entry->kind == _demo_block_seek_snapshot)
		{
			if (config_boolean("debug.demo_verify"))
				demo_playback_verify(entry);
			continue;
		}
		return demo_playback_read_block(entry);
	}
	return FALSE;
}

/* the next record (peeked, or taken): its type, its bytes and its length;
0 at the demo's end or a damaged record */
static char demo_playback_record(
	unsigned char const **bytes,
	unsigned long *length,
	boolean take)
{
	unsigned long size;

	while (demo_player.cursor >= demo_player.block_size)
	{
		if (!demo_playback_next_block())
			return 0;
	}
	if (demo_player.block_size - demo_player.cursor < 5)
		return 0;
	size = demo_read_u32(demo_player.block + demo_player.cursor + 1);
	if (size > demo_player.block_size - demo_player.cursor - 5)
		return 0;
	*bytes = demo_player.block + demo_player.cursor + 5;
	*length = size;
	{
		char type = (char)demo_player.block[demo_player.cursor];

		if (take)
			demo_player.cursor += 5 + size;
		return type;
	}
}

/* the allocation that holds [offset, offset+size) wholly, or NULL */
static struct demo_allocation const *demo_allocation_holding(
	unsigned long offset,
	unsigned long size)
{
	long index;

	for (index = 0; index < demo_allocations.count; index++)
	{
		struct demo_allocation const *allocation = &demo_allocations.list[index];

		if (offset >= allocation->offset && size <= allocation->size &&
			offset - allocation->offset <= allocation->size - size)
		{
			return allocation;
		}
	}
	return NULL;
}

/* a P record's or a K record's ranges checked (each wholly in one
allocation; a K's each an allocation from its start), then written into
the game state if write */
static boolean demo_ranges_apply(
	unsigned char const *bytes,
	unsigned long length,
	boolean whole_allocations,
	boolean write)
{
	unsigned long position = 0;

	while (position < length)
	{
		struct demo_allocation const *allocation;
		unsigned long offset, size;

		if (length - position < 8)
			return FALSE;
		offset = demo_read_u32(bytes + position);
		size = demo_read_u32(bytes + position + 4);
		position += 8;
		if (size > length - position)
			return FALSE;
		allocation = demo_allocation_holding(offset, size);
		if (!allocation || (whole_allocations && allocation->offset != offset))
			return FALSE;
		if (write)
		{
			memcpy(demo_allocations.base + offset, bytes + position, size);
			/* (a K's data array past its count as the game leaves one: its free
			elements' identifiers none, which datum_new looks for; what else
			they hold is never read) */
			if (whole_allocations && size >= sizeof(struct data_array))
			{
				struct data_array *data = (struct data_array *)(demo_allocations.base + offset);

				if (data->signature == 'd@t@' && data->data == data + 1 && data->size >= (short)sizeof(short) &&
					data->count >= 0 && data->count <= data->maximum_count &&
					sizeof(*data) + (unsigned long)data->maximum_count * (unsigned long)data->size <= allocation->size)
				{
					short index;

					for (index = data->count; index < data->maximum_count; index++)
						((struct datum_header *)((unsigned char *)data->data + (long)data->size * index))->identifier = 0;
				}
			}
		}
		position += size;
	}
	return TRUE;
}

/* a K record taken: the game state as the snapshot has it, through the
saved games' loading (the caches outside the game state put right, the
state checked), the procedures' changes to it then written over */
/* (game_state_port_demo_load's writer) a record's ranges written */
struct demo_ranges
{
	unsigned char const *bytes;
	unsigned long length;
	boolean whole_allocations;
};

static void demo_ranges_write(
	void *context)
{
	struct demo_ranges const *ranges = context;

	demo_ranges_apply(ranges->bytes, ranges->length, ranges->whole_allocations, TRUE);
}

/* the revert's stamp (game_state.c's: the scripts' game_reverted compares
it with the clock) after a whole game state the playback took, as it was
before it and the objects' next identifier then, where the demo's G records
do not hold the recording's (one recorded before they did). The loading's
procedures stamp every load at its tick; the recording's stamp was a load's
(a checkpoint's revert, a saved game: stamped so, a co-op host's restamped
at the same tick), not a whole game state taken for what the game's code
made outside the ticks (a co-op host's players spawned and pickups placed
as its game began), nor the start's or a seek's. The code's is told by its
objects: it made some since the tick before, where a load took the
identifier back (deleting alone, it is taken as a load) */
static void demo_playback_revert_stamp(
	unsigned long flags,
	boolean seek,
	long stamp_before,
	short identifier_before)
{
	long size;
	long *stamp = (long *)game_state_port_demo_state(&size);
	unsigned short ahead;

	if (demo_player.later_parts_recorded)
		return;
	if (seek || TEST_FLAG(flags, _demo_snapshot_start_bit))
	{
		*stamp = NONE;
		return;
	}
	ahead = (unsigned short)((unsigned short)object_header_data->next_identifier -
		(unsigned short)identifier_before) & 0x7FFF;
	if (ahead && ahead < 0x4000)
		*stamp = stamp_before;
}

/* Clear stale/deleted unit handles in player_control during demo/Theater playback
 * (where player_control_update() is skipped) so director/camera code never hits
 * datum_get() on a recycled corpse or detached player unit. */
static void demo_playback_sanitize_player_control(
	void)
{
	short local_player_index;

	for (local_player_index = 0; local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		struct player_control *control = player_control_get(local_player_index);

		if (!control)
			continue;
		if (control->unit_index != NONE &&
			!object_try_and_get_and_verify_type(control->unit_index, _object_mask_unit))
			control->unit_index = NONE;
		if (control->target_object_index != NONE && !object_try_and_get(control->target_object_index))
			control->target_object_index = NONE;
	}
}

static boolean demo_playback_snapshot(
	unsigned char const *bytes,
	unsigned long length,
	boolean seek)
{
	struct demo_ranges ranges;
	unsigned long flags;
	long stamp_size;
	long stamp_before = *(long *)game_state_port_demo_state(&stamp_size);
	short identifier_before = object_header_data->next_identifier;

	if (length < 16 || !demo_ranges_apply(bytes + 16, length - 16, TRUE, FALSE))
		return FALSE;
	flags = demo_read_u32(bytes + 4);
	ranges.bytes = bytes + 16;
	ranges.length = length - 16;
	ranges.whole_allocations = TRUE;
	/* (the start's at the map's first tick: the map just loaded here as it
	was there, the game state written over as it is, as nothing outside it
	differs; else as a saved game, the loading's procedures' changes then
	written over. A recording that began later, after a saved game or a
	checkpoint was loaded (Continue: a50's from tick 850), starts from a game
	state the loading's procedures made there: written over as it is, what
	they keep outside the game state stayed the fresh map's here, and the
	playback held at its first tick, in the map's opening cutscene) */
	if (TEST_FLAG(flags, _demo_snapshot_start_bit) && demo_player.connection == _game_connection_local && !seek &&
		demo_player.last_tick == 0)
	{
		if (!game_state_port_demo_load(demo_ranges_write, &ranges, FALSE))
			return FALSE;
	}
	else
	{
		if (!game_state_port_demo_load(demo_ranges_write, &ranges, TRUE))
			return FALSE;
		/* (written over again through game_state.c, which puts right what
		is kept outside the game state for its sake) */
		if (!game_state_port_demo_load(demo_ranges_write, &ranges, FALSE))
			return FALSE;
	}
	random_math_port_set_seeds(demo_read_u32(bytes + 8), demo_read_u32(bytes + 12));
	demo_playback_revert_stamp(flags, seek, stamp_before, identifier_before);
	demo_playback_sanitize_player_control();
	return TRUE;
}

static boolean demo_playback_patch(
	unsigned char const *bytes,
	unsigned long length)
{
	struct demo_ranges ranges;

	if (!demo_ranges_apply(bytes, length, FALSE, FALSE))
		return FALSE;
	/* (once the playback has parted from the recording, the bytes of the
	recording's game state no longer fit its own: an object's place with
	another's cluster references. It plays on as its own game, with the
	recorded input and whole game states) */
	if (demo_player.diverged && !config_boolean("debug.demo_verify"))
		return TRUE;
	ranges.bytes = bytes;
	ranges.length = length;
	ranges.whole_allocations = FALSE;
	/* (what was made outside the code here, an object's place and its
	cluster references: the objects' caches outside the game state
	forgotten, as a loaded game state's are) */
	if (length)
	{
		cluster_partitions_port_forget();
		object_bounds_cache_invalidate();
	}
	return game_state_port_demo_load(demo_ranges_write, &ranges, FALSE);
}

/* an O record taken: the machine's player's camera as the recording's tick
began, for this tick to read (the frames' next sets it again for the
picture), its place checked to be in the level */
static void demo_playback_camera(
	short local_player_index,
	unsigned char const *bytes)
{
	struct observer_result camera;
	struct structure_bsp *structure_bsp = global_structure_bsp_get();

	memcpy(&camera, bytes, sizeof(camera));
	if (local_player_index < 0 || local_player_index >= MAXIMUM_NUMBER_OF_LOCAL_PLAYERS ||
		local_player_get_player_index(local_player_index) == NONE || !structure_bsp ||
		!valid_real_point3d(&camera.position) || !valid_real_vector3d(&camera.velocity) ||
		!valid_real_vector3d(&camera.forward) || !valid_real_vector3d(&camera.up) || !valid_real(camera.field_of_view) ||
		(camera.location.cluster_index != NONE &&
			(camera.location.cluster_index < 0 || camera.location.cluster_index >= structure_bsp->clusters.count)) ||
		(camera.location.leaf_index != NONE &&
			(camera.location.leaf_index < 0 || camera.location.leaf_index >= structure_bsp->leaves.count)))
	{
		return;
	}
	*(struct observer_result *)observer_get_camera(local_player_index) = camera;
	demo_player.cameras[local_player_index] = camera;
	demo_player.cameras_valid[local_player_index] = TRUE;
}

/* the cameras as the recording last had them, put back (the playback's own
frames moved them since) */
static void demo_playback_cameras_again(
	void)
{
	short local_player_index;

	for (local_player_index = 0; local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		if (demo_player.cameras_valid[local_player_index] && local_player_get_player_index(local_player_index) != NONE)
			*(struct observer_result *)observer_get_camera(local_player_index) = demo_player.cameras[local_player_index];
	}
}

/* ---------- timeline highlights & exact-tick seek helpers */

static void demo_playback_add_highlight(
	long tick,
	short kind,
	char const *label)
{
	long index;
	long insert_at;

	if (tick < 0)
		tick = 0;
	/* Deduplicate and handle in-place upgrade from kill -> multikill at the same tick. */
	for (index = 0; index < demo_player.highlight_count; index++)
	{
		struct demo_highlight *existing = &demo_player.highlights[index];

		if (existing->tick != tick)
			continue;
		if (existing->kind == kind)
			return;
		if (existing->kind == _demo_highlight_kill && kind == _demo_highlight_multikill)
		{
			existing->kind = _demo_highlight_multikill;
			snprintf(existing->label, sizeof(existing->label), "%s", label ? label : "Multikill");
			return;
		}
		if (existing->kind == _demo_highlight_multikill && kind == _demo_highlight_kill)
			return;
	}
	if (demo_player.highlight_count >= DEMO_MAXIMUM_HIGHLIGHTS)
		return;
	insert_at = demo_player.highlight_count;
	while (insert_at > 0 && demo_player.highlights[insert_at - 1].tick > tick)
		insert_at--;
	if (insert_at < demo_player.highlight_count)
	{
		memmove(&demo_player.highlights[insert_at + 1], &demo_player.highlights[insert_at],
			(size_t)(demo_player.highlight_count - insert_at) * sizeof(demo_player.highlights[0]));
	}
	demo_player.highlights[insert_at].tick = tick;
	demo_player.highlights[insert_at].kind = kind;
	snprintf(demo_player.highlights[insert_at].label, sizeof(demo_player.highlights[insert_at].label),
		"%s", label ? label : "");
	demo_player.highlight_count++;
}

static void demo_playback_stat_tracker_reset(
	void)
{
	long slot;

	demo_player.stat_tracker_valid = FALSE;
	for (slot = 0; slot < HALO_PORT_MAXIMUM_NETWORK_PLAYERS; slot++)
	{
		demo_player.stat_prev_player_ids[slot] = NONE;
		demo_player.stat_prev_kills[slot] = 0;
		demo_player.stat_prev_deaths[slot] = 0;
		demo_player.stat_prev_objectives[slot] = 0;
		demo_player.stat_last_kill_tick[slot] = NONE;
		demo_player.stat_multikill_streak[slot] = 0;
	}
}

static void demo_playback_track_highlights(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	boolean seen[HALO_PORT_MAXIMUM_NETWORK_PLAYERS];
	long game_type;
	long slot;

	if (!player_data)
		return;
	game_type = demo_player.variant_read ? demo_player.variant.game_engine_index : game_engine_none;
	memset(seen, 0, sizeof(seen));

	if (!demo_player.stat_tracker_valid)
	{
		demo_playback_stat_tracker_reset();
		data_iterator_new(&iterator, player_data);
		while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		{
			long kills;
			short objectives = 0;

			slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);
			if (slot < 0 || slot >= HALO_PORT_MAXIMUM_NETWORK_PLAYERS)
				continue;
			kills = (long)player->statistics.kills[0] + (long)player->statistics.kills[1] +
				(long)player->statistics.kills[2] + (long)player->statistics.kills[3];
			if (game_type == game_engine_ctf)
				objectives = player->statistics.multiplayer_statistics.ctf_statistics.flag_scores;
			else if (game_type == game_engine_race)
				objectives = player->statistics.multiplayer_statistics.race_statistics.laps;
			demo_player.stat_prev_player_ids[slot] = iterator.datum_index;
			demo_player.stat_prev_kills[slot] = kills;
			demo_player.stat_prev_deaths[slot] = player->statistics.deaths;
			demo_player.stat_prev_objectives[slot] = objectives;
		}
		demo_player.stat_tracker_valid = TRUE;
		return;
	}

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		long kills;
		short deaths;
		short objectives = 0;

		slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);
		if (slot < 0 || slot >= HALO_PORT_MAXIMUM_NETWORK_PLAYERS)
			continue;
		seen[slot] = TRUE;
		kills = (long)player->statistics.kills[0] + (long)player->statistics.kills[1] +
			(long)player->statistics.kills[2] + (long)player->statistics.kills[3];
		deaths = player->statistics.deaths;
		if (game_type == game_engine_ctf)
			objectives = player->statistics.multiplayer_statistics.ctf_statistics.flag_scores;
		else if (game_type == game_engine_race)
			objectives = player->statistics.multiplayer_statistics.race_statistics.laps;

		if (demo_player.stat_prev_player_ids[slot] == iterator.datum_index)
		{
			if (kills > demo_player.stat_prev_kills[slot])
			{
				long delta_kills = kills - demo_player.stat_prev_kills[slot];

				if (demo_player.stat_last_kill_tick[slot] != NONE &&
					demo_player.ticks >= demo_player.stat_last_kill_tick[slot] &&
					demo_player.ticks - demo_player.stat_last_kill_tick[slot] <= 4 * TICKS_PER_SECOND)
				{
					demo_player.stat_multikill_streak[slot] += delta_kills;
				}
				else
				{
					demo_player.stat_multikill_streak[slot] = delta_kills;
				}
				demo_player.stat_last_kill_tick[slot] = demo_player.ticks;
				if (demo_player.stat_multikill_streak[slot] >= 2)
				{
					demo_playback_add_highlight(demo_player.ticks, _demo_highlight_multikill,
						demo_player.stat_multikill_streak[slot] == 2 ? "Double Kill" : "Multikill");
				}
				else
				{
					demo_playback_add_highlight(demo_player.ticks, _demo_highlight_kill, "Kill");
				}
			}
			if (player->local_player_index == 0 && deaths > demo_player.stat_prev_deaths[slot])
				demo_playback_add_highlight(demo_player.ticks, _demo_highlight_death, "Death");
			if (objectives > demo_player.stat_prev_objectives[slot])
			{
				demo_playback_add_highlight(demo_player.ticks, _demo_highlight_objective,
					game_type == game_engine_ctf ? "Flag Capture" : "Lap Completed");
			}
		}
		else
		{
			demo_player.stat_last_kill_tick[slot] = NONE;
			demo_player.stat_multikill_streak[slot] = 0;
		}
		demo_player.stat_prev_player_ids[slot] = iterator.datum_index;
		demo_player.stat_prev_kills[slot] = kills;
		demo_player.stat_prev_deaths[slot] = deaths;
		demo_player.stat_prev_objectives[slot] = objectives;
	}
	for (slot = 0; slot < HALO_PORT_MAXIMUM_NETWORK_PLAYERS; slot++)
	{
		if (!seen[slot])
		{
			demo_player.stat_prev_player_ids[slot] = NONE;
			demo_player.stat_last_kill_tick[slot] = NONE;
			demo_player.stat_multikill_streak[slot] = 0;
		}
	}
}

static void demo_playback_apply_seek_speed(
	void)
{
	if (!demo_player.seek_exact_active || !game_time_initialized())
		return;
	/* main.c drives exact 1-tick steps up to 45/frame while demo_playback_seeking()
	is TRUE; keeping game_time speed at 1.0 prevents multi-tick overshoots. */
	game_time_set_speed(1.0f);
}

static void demo_playback_seek_finish(
	boolean hit_end)
{
	boolean pause_after;

	demo_player.seek_exact_active = FALSE;
	pause_after = hit_end ? TRUE : demo_player.seek_restore_paused;
	if (game_time_initialized())
	{
		game_time_set_speed(demo_player.speed);
		game_time_set_paused(pause_after);
	}
	/* Flush impulses queued during silent fast-forward so resuming playback
	never triggers a burst of simultaneous gunshots/explosions. */
	sound_stop_all();
	sound_pause(pause_after);
}

/* the records before a tick's own (its T, then what came from outside it) */
static void demo_playback_tick_begin(
	long tick)
{
	unsigned char const *bytes;
	unsigned long length;
	char type;

	if (demo_player.ended)
	{
		demo_playback_stop("the map changed", FALSE);
		return;
	}
	/* (the start: the demo's map loaded, and nothing taken yet) */
	if (!demo_player.started)
	{
		if (global_scenario_index == NONE || csstrcasecmp(tag_get_name(global_scenario_index), demo_player.map_name))
			return;
		demo_player.started = TRUE;
		/* (the variant, for the record) */
		if (demo_playback_record(&bytes, &length, FALSE) == 'V')
			demo_playback_record(&bytes, &length, TRUE);
	}
	/* (a seek: the snapshot's tick begins here, its T before it taken
	already; then what its tick took from outside it after the snapshot, as
	any tick's: the whole of what the game keeps outside the game state (G),
	the input, the seeds, the cameras) */
	if (demo_player.seek_block != NONE)
	{
		struct demo_block_entry const *entry = &demo_player.blocks[demo_player.seek_block];

		demo_player.seek_block = NONE;
		demo_player.at_end = FALSE;
		if (!demo_playback_read_block(entry) ||
			demo_playback_record(&bytes, &length, TRUE) != 'K' || !demo_playback_snapshot(bytes, length, TRUE))
		{
			demo_playback_stop("a damaged snapshot (the seek's)", TRUE);
			return;
		}
		demo_player.next_block = (long)(entry - demo_player.blocks) + 1;
		demo_player.cursor = demo_player.block_size;
		demo_player.ticks = (long)entry->position;
		demo_player.last_tick = (long)entry->first_tick;
		/* (the recording's game state again: a playback that had parted
		before the seek writes the recording's differences in from here,
		and its hash says whether it parts again) */
		demo_player.diverged = FALSE;
		demo_player.records_left_logged = FALSE;
		demo_playback_stat_tracker_reset();
	}
	else if (demo_player.at_end)
	{
		game_time_set_paused(TRUE);
		return;
	}
	else
	{
		demo_shadow_restore();
		/* (what the netcode did between the ticks) */
		demo_playback_open_records(0);
		if (!demo_player.playing)
			return;
		type = demo_playback_record(&bytes, &length, TRUE);
		if (type == 'E' || type == 0)
		{
			if (!demo_player.quit_at_end)
			{
				demo_player.at_end = TRUE;
				demo_player.step_ticks = 0;
				if (demo_player.seek_exact_active)
					demo_playback_seek_finish(TRUE);
				else
				{
					game_time_set_paused(TRUE);
					sound_pause(TRUE);
				}
				return;
			}
			demo_playback_stop(type == 'E' ? "its end" : "the file ends there", FALSE);
			return;
		}
		if (type != 'T' || length < 8)
		{
			demo_playback_stop("a damaged record", TRUE);
			return;
		}
		demo_player.rate = (long)demo_read_u32(bytes + 4);
		if (!sim_rate_supported(demo_player.rate))
		{
			demo_playback_stop("a damaged record (its rate)", TRUE);
			return;
		}
		demo_player.last_tick = (long)demo_read_u32(bytes);
	}
	for (;;)
	{
		type = demo_playback_record(&bytes, &length, FALSE);
		if (type == 'K')
		{
			demo_playback_record(&bytes, &length, TRUE);
			if (!demo_playback_snapshot(bytes, length, FALSE))
			{
				demo_playback_stop("a damaged snapshot", TRUE);
				return;
			}
			demo_playback_stat_tracker_reset();
		}
		else if (type == 'P')
		{
			demo_playback_record(&bytes, &length, TRUE);
			if (!demo_playback_patch(bytes, length))
			{
				demo_playback_stop("a damaged difference", TRUE);
				return;
			}
		}
		else if (type == 'C')
		{
			demo_playback_record(&bytes, &length, TRUE);
			if (!demo_ranges_apply(bytes, length, FALSE, FALSE))
			{
				demo_playback_stop("a damaged record (of the input)", TRUE);
				return;
			}
			demo_ranges_apply(bytes, length, FALSE, TRUE);
			demo_playback_sanitize_player_control();
		}
		else if (type == 'S' && length >= 8)
		{
			demo_playback_record(&bytes, &length, TRUE);
			random_math_port_set_seeds(demo_read_u32(bytes), demo_read_u32(bytes + 4));
		}
		else if (type == 'O' && length == 1 + sizeof(struct observer_result))
		{
			demo_playback_record(&bytes, &length, TRUE);
			demo_playback_camera(bytes[0], bytes + 1);
		}
		else if (type == 'G')
		{
			demo_playback_record(&bytes, &length, TRUE);
			demo_engine_state_set(bytes, length);
		}
		/* (the recording's PRACTICE mark as it changed: practice.c) */
		else if (type == 'Q' && length >= 5)
		{
			char reason[32];

			demo_playback_record(&bytes, &length, TRUE);
			snprintf(reason, sizeof(reason), "%.*s", (int)MIN(length - 5, (unsigned long)sizeof(reason) - 1),
				(char const *)bytes + 5);
			practice_playback_mark(bytes[4] != 0, reason);
		}
		else if (type == 'B' || type == 'V' || type == 'W')
		{
			demo_playback_record(&bytes, &length, TRUE);
			/* (the host's line to its bots, which the A's input plays) */
			if (type == 'W' && length >= 4)
			{
				platform_log("demos: tick %lu, the host's bots: %.*s", demo_read_u32(bytes), (int)MIN(length - 4, 200UL),
					(char const *)bytes + 4);
			}
		}
		else
			break;
	}
	if (game_time_get() != demo_player.last_tick && !demo_player.diverged)
	{
		platform_log("demos: the playback's tick is %ld where the recording's was %ld", game_time_get(),
			demo_player.last_tick);
	}
}

boolean demo_playback_tick_actions(
	struct player_action *actions)
{
	unsigned char const *bytes;
	unsigned long length;
	unsigned long position = 0;
	char type;

	if (!demo_player.playing || !demo_player.started || demo_player.at_end)
		return FALSE;
	/* (a later sub-step's presses are its own: none are the tick's) */
	demo_player.pressed_count = 0;
	/* (a seek's snapshot's tick: its cameras and the game engine's state
	come after the snapshot) */
	for (;;)
	{
		type = demo_playback_record(&bytes, &length, FALSE);
		if (type == 'O' && length == 1 + sizeof(struct observer_result))
		{
			demo_playback_record(&bytes, &length, TRUE);
			demo_playback_camera(bytes[0], bytes + 1);
		}
		else if (type == 'G')
		{
			demo_playback_record(&bytes, &length, TRUE);
			demo_engine_state_set(bytes, length);
		}
		/* (the host's line to its bots, which the A's input plays) */
		else if (type == 'W' && length >= 4)
		{
			demo_playback_record(&bytes, &length, TRUE);
			platform_log("demos: tick %lu, the host's bots: %.*s", demo_read_u32(bytes), (int)MIN(length - 4, 200UL),
				(char const *)bytes + 4);
		}
		else
			break;
	}
	type = demo_playback_record(&bytes, &length, TRUE);
	if (type != 'A')
	{
		/* (a recording cut short in its last tick ends there) */
		demo_playback_stop(type ? "a damaged record (no input where a tick's was)" : "the file ends there", type != 0);
		return FALSE;
	}
	while (position + 1 + sizeof(struct player_action) <= length)
	{
		short index = bytes[position];
		struct player_action action;

		memcpy(&action, bytes + position + 1, sizeof(action));
		position += 1 + sizeof(action);
		if (index >= HALO_PORT_MAXIMUM_NETWORK_PLAYERS)
			continue;
		/* (a controller's: as the netcode checks another machine's) */
		if (!valid_real(action.desired_facing.yaw) || !valid_real(action.desired_facing.pitch) ||
			!valid_real(action.throttle.i) || !valid_real(action.throttle.j) || !valid_real(action.primary_trigger) ||
			(action.desired_weapon_index != NONE &&
				(action.desired_weapon_index < 0 || action.desired_weapon_index >= MAXIMUM_WEAPONS_PER_UNIT)) ||
			(action.desired_grenade_index != NONE &&
				(action.desired_grenade_index < 0 || action.desired_grenade_index >= NUMBER_OF_UNIT_GRENADE_TYPES)) ||
			(action.desired_zoom_level != NONE && action.desired_zoom_level < 0))
		{
			continue;
		}
		actions[index] = action;
	}
	/* (the seeds the bots left) */
	if (demo_playback_record(&bytes, &length, FALSE) == 'S' && length >= 8)
	{
		demo_playback_record(&bytes, &length, TRUE);
		random_math_port_set_seeds(demo_read_u32(bytes), demo_read_u32(bytes + 4));
	}
	return TRUE;
}

/* the records of the tick's code that the playback's code left untaken
(a choice of the netcode's, D; what it put in, F; a unit's illumination, I;
a particle held for a later frame, L), up to the record that bounds them (a
sub-step's U, the tick's Z): the recording's code made them, and the
playback's ran otherwise (it has parted from the recording, or is about
to; its hash says where). Each sub-step's and each tick's records are
bounded so, so that what one left never stands where the next looks */
static void demo_playback_records_left(
	char const *where)
{
	unsigned char const *bytes;
	unsigned long length;
	long left = 0;
	char first = 0;
	char type;

	while ((type = demo_playback_record(&bytes, &length, FALSE)) == 'D' || type == 'F' || type == 'I' || type == 'L')
	{
		if (!left)
			first = type;
		demo_playback_record(&bytes, &length, TRUE);
		left++;
	}
	if (!left)
		return;
	demo_player.records_left += left;
	if (!demo_player.records_left_logged)
	{
		demo_player.records_left_logged = TRUE;
		platform_log("demos: the playback's tick %ld left %ld of the recording's records of its code untaken at %s "
			"(the first a %c): its code ran otherwise than the recording's", demo_player.last_tick, left, where,
			first);
	}
}

/* a record where a bound was looked for that is not it: the demo's end (an
E: a recorder stopped in the middle of a tick; or the file's), or else a
damaged demo */
static void demo_playback_bound_missing(
	char type,
	char const *what)
{
	if (type == 'E' || type == 0)
	{
		if (!demo_player.quit_at_end)
		{
			demo_player.at_end = TRUE;
			demo_player.step_ticks = 0;
			if (demo_player.seek_exact_active)
				demo_playback_seek_finish(TRUE);
			else
			{
				game_time_set_paused(TRUE);
				sound_pause(TRUE);
			}
			return;
		}
		demo_playback_stop(type == 'E' ? "its end" : "the file ends there", FALSE);
		return;
	}
	platform_log("demos: a %c record where %s was looked for", type, what);
	demo_playback_stop("a damaged record (no sub-step or tick's end where the recording's was)", TRUE);
}

static void demo_playback_substep_end(
	short substep_index,
	short substep_count)
{
	unsigned char const *bytes;
	unsigned long length;
	unsigned long position = 6;
	struct demo_unit_controls controls;
	unsigned long const entry_size = 1 + 4 + sizeof(controls);
	char type;

	if (demo_player.at_end)
		return;
	demo_playback_records_left("a sub-step's start");
	type = demo_playback_record(&bytes, &length, FALSE);
	if (type != 'U' || length < 6 || demo_read_u32(bytes) != (unsigned long)demo_player.last_tick ||
		bytes[4] != substep_index || bytes[5] != substep_count)
	{
		char what[64];

		snprintf(what, sizeof(what), "the sub-step %d of %d of tick %ld", substep_index, substep_count,
			demo_player.last_tick);
		demo_playback_bound_missing(type, what);
		return;
	}
	demo_playback_record(&bytes, &length, TRUE);
	demo_player.pressed_count = 0;
	while (position + entry_size <= length)
	{
		short index = bytes[position];
		long unit_index = (long)demo_read_u32(bytes + position + 1);
		struct player_datum *player;
		struct unit_datum *unit;

		memcpy(&controls, bytes + position + 5, sizeof(controls));
		position += entry_size;
		if (index >= HALO_PORT_MAXIMUM_NETWORK_PLAYERS)
			continue;
		player = player_try_and_get(index);
		if (!player || player->unit_index != unit_index || !unit_try_and_get(unit_index) ||
			!valid_real(controls.primary_trigger) || !valid_real_vector3d(&controls.throttle) ||
			!valid_real_vector3d(&controls.desired_facing_vector) ||
			!valid_real_vector3d(&controls.desired_aiming_vector) ||
			!valid_real_vector3d(&controls.desired_looking_vector))
		{
			continue;
		}
		unit = unit_get(unit_index);
		unit->unit.control_flags = controls.control_flags;
		unit->unit.throttle = controls.throttle;
		unit->unit.primary_trigger = controls.primary_trigger;
		unit->unit.desired_facing_vector = controls.desired_facing_vector;
		unit->unit.desired_aiming_vector = controls.desired_aiming_vector;
		unit->unit.desired_looking_vector = controls.desired_looking_vector;
		if (controls.pressed_flags && demo_player.pressed_count < HALO_PORT_MAXIMUM_NETWORK_PLAYERS)
		{
			demo_player.pressed_units[demo_player.pressed_count] = (unsigned long)unit_index;
			demo_player.pressed_flags[demo_player.pressed_count] = controls.pressed_flags;
			demo_player.pressed_count++;
		}
	}
}

unsigned long demo_playback_pressed_flags(
	long unit_index)
{
	long index;

	for (index = 0; index < demo_player.pressed_count; index++)
	{
		if (demo_player.pressed_units[index] == (unsigned long)unit_index)
			return demo_player.pressed_flags[index];
	}
	return 0;
}

static void demo_playback_foreign(
	void)
{
	unsigned char const *bytes;
	unsigned long length;

	if (demo_playback_record(&bytes, &length, FALSE) != 'F')
		return;
	demo_playback_record(&bytes, &length, TRUE);
	if (!demo_playback_patch(bytes, length))
		demo_playback_stop("a damaged record (of what another machine put in)", TRUE);
}

/* the records of what came before a sub-step of an open tick (or, of
sub-step 0, before a tick), in their order: the differences (M), and the
netcode's events between them, done again by their code (X: a hit the
host dealt, a client's reported; Y: a kill it made for a player, the
network test's), with the frames' input and the seeds the sub-step takes
(C, S) */
static void demo_playback_open_records(
	short substep_index)
{
	unsigned char const *bytes;
	unsigned long length;
	char type;

	demo_playback_cameras_again();
	while (demo_player.playing)
	{
		type = demo_playback_record(&bytes, &length, FALSE);
		if (type == 'O' && length == 1 + sizeof(struct observer_result))
		{
			demo_playback_record(&bytes, &length, TRUE);
			demo_playback_camera(bytes[0], bytes + 1);
		}
		else if (type == 'M' && length >= 1 && bytes[0] == substep_index)
		{
			demo_playback_record(&bytes, &length, TRUE);
			if (!demo_playback_patch(bytes + 1, length - 1))
				demo_playback_stop("a damaged record (of what came while a tick was open)", TRUE);
		}
		else if ((type == 'X' || type == 'Y') && length >= 8)
		{
			unsigned long seeds[2];

			demo_playback_record(&bytes, &length, TRUE);
			random_math_port_seeds(&seeds[0], &seeds[1]);
			random_math_port_set_seeds(demo_read_u32(bytes), seeds[1]);
			random_math_port_set_frame_seed(demo_read_u32(bytes + 4));
			if (type == 'X')
				network_damage_deal_recorded(bytes + 8, length - 8);
			/* (a kill the host made for a player: the network test's) */
			else if (length == 16 && object_try_and_get((long)demo_read_u32(bytes + 8)) &&
				player_try_and_get((long)demo_read_u32(bytes + 12)))
			{
				damage_kill_object_for_player((long)demo_read_u32(bytes + 8), (long)demo_read_u32(bytes + 12));
			}
		}
		else if (type == 'S' && length >= 8 && substep_index > 0)
		{
			demo_playback_record(&bytes, &length, TRUE);
			random_math_port_set_seeds(demo_read_u32(bytes), demo_read_u32(bytes + 4));
		}
		else if (type == 'G' && substep_index > 0)
		{
			demo_playback_record(&bytes, &length, TRUE);
			demo_engine_state_set(bytes, length);
		}
		else if (type == 'C' && substep_index > 0)
		{
			demo_playback_record(&bytes, &length, TRUE);
			if (!demo_ranges_apply(bytes, length, FALSE, FALSE))
			{
				demo_playback_stop("a damaged record (of the input)", TRUE);
				return;
			}
			demo_ranges_apply(bytes, length, FALSE, TRUE);
			demo_playback_sanitize_player_control();
		}
		else
			break;
	}
}

static void demo_playback_resume(
	short substep_index)
{
	/* (what the sub-step before left, ahead of what the frames put in
	since) */
	if (demo_player.at_end)
		return;
	demo_playback_records_left("a sub-step's start");
	demo_playback_open_records(substep_index);
}

static boolean demo_playback_decide(
	boolean decision)
{
	unsigned char const *bytes;
	unsigned long length;

	if (demo_playback_record(&bytes, &length, FALSE) != 'D' || length < 1)
		return decision;
	demo_playback_record(&bytes, &length, TRUE);
	return bytes[0] != 0;
}

static void demo_playback_tick_end(
	long tick)
{
	unsigned char const *bytes;
	unsigned long length;

	static unsigned long allocation_hashes[MAXIMUM_DEMO_ALLOCATIONS];
	unsigned long hash;
	long index;

	if (demo_player.at_end)
		return;
	demo_player.ticks++;
	demo_playback_track_highlights();
	/* (as the tick left it, for its next's start) */
	if (!demo_recorder.shadow)
		demo_recorder.shadow = demo_files_alloc((unsigned long)demo_allocations.size);
	demo_shadow_take();
	/* (the tick's end: what its code left of the recording's records, then
	the bound) */
	demo_playback_records_left("the tick's end");
	{
		char type = demo_playback_record(&bytes, &length, FALSE);

		if (type != 'Z' || length < 4 || demo_read_u32(bytes) != (unsigned long)demo_player.last_tick)
		{
			char what[48];

			snprintf(what, sizeof(what), "the end of tick %ld", demo_player.last_tick);
			demo_playback_bound_missing(type, what);
			return;
		}
		demo_playback_record(&bytes, &length, TRUE);
	}
	if (demo_playback_record(&bytes, &length, FALSE) != 'H' || length < 8)
		return;
	demo_playback_record(&bytes, &length, TRUE);
	hash = demo_state_hash(allocation_hashes);
	if (demo_read_u32(bytes + 4) == hash)
	{
		demo_player.hashes_matched++;
		return;
	}
	if (!demo_player.diverged)
	{
		char names[512];
		unsigned long written = 0;

		names[0] = 0;
		for (index = 0; index < demo_allocations.count && 8 + (unsigned long)index * 4 + 4 <= length; index++)
		{
			if (demo_read_u32(bytes + 8 + index * 4) != allocation_hashes[index] && written + 40 < sizeof(names))
				written += snprintf(names + written, sizeof(names) - written, "%s%s", written ? ", " : "",
					demo_allocations.list[index].name);
		}
		demo_player.diverged = TRUE;
		platform_log("demos: the playback of %s parted from the recording by tick %ld (its hash %08lx, the "
			"recording's %08lx: %s); it plays on as its own game", demo_player.path, tick, hash,
			demo_read_u32(bytes + 4), names[0] ? names : "?");
	}
}

/* a demo opened and checked, its blocks indexed: whether it can be played
(its reason logged otherwise) */
static boolean demo_playback_open(
	char const *path)
{
	unsigned char *header = demo_player.header;
	long number;
	char flavor[32], repository[128], version[128], build[DEMO_BUILD_SIZE];
	long capacity = 0;
	unsigned long offset = DEMO_HEADER_SIZE;

	snprintf(demo_player.path, sizeof(demo_player.path), "%s", path);
	demo_player.file = demo_reader_open(path, &demo_player.file_size);
	if (!demo_player.file)
	{
		platform_log("demos: cannot open %s", path);
		return FALSE;
	}
	if (!demo_reader_read(demo_player.file, 0, header, DEMO_HEADER_SIZE) ||
		memcmp(header, DEMO_MAGIC, sizeof(DEMO_MAGIC)))
	{
		platform_log("demos: %s is not a demo", path);
		return FALSE;
	}
	if (header[8] != DEMO_FORMAT_VERSION)
	{
		platform_log("demos: %s is a demo of format %d, which this build does not play (its format is %d)%s", path,
			header[8], DEMO_FORMAT_VERSION,
			header[8] < DEMO_FORMAT_VERSION ? ": it was recorded by an earlier build, whose demos played back otherwise" : "");
		return FALSE;
	}
	main_build_identity(&number, flavor, sizeof(flavor), repository, sizeof(repository), version, sizeof(version));
	snprintf(build, sizeof(build), "%ld/%s/%s%s", number, flavor, DEMO_PLATFORM, DEMO_PLATFORM_VARIANT);
	header[16 + DEMO_BUILD_SIZE - 1] = 0;
	if (strcmp((char const *)header + 16, build) || demo_read_u32(header + 80) != HALO_PORT_NETWORK_VERSION ||
		demo_read_u32(header + 84) != demo_allocation_checksum() ||
		demo_read_u32(header + 88) != (unsigned long)demo_allocations.size)
	{
		platform_log("demos: %s was recorded by another build of OpenH1 (%s, network version %lu), not this one "
			"(%s, network version %d): its game would not play the same here", path, (char const *)header + 16,
			demo_read_u32(header + 80), build, HALO_PORT_NETWORK_VERSION);
		return FALSE;
	}
	demo_player.connection = (long)demo_read_u32(header + 92);
	demo_player.rate = (long)demo_read_u32(header + 96);
	demo_player.difficulty = (long)demo_read_u32(header + 100);
	demo_player.rules = demo_read_u32(header + 120);
	demo_player.max_bodies = (long)demo_read_u32(header + 124);
	header[128 + DEMO_MAP_NAME_SIZE - 1] = 0;
	snprintf(demo_player.map_name, sizeof(demo_player.map_name), "%s", (char const *)header + 128);
	if (demo_player.connection != _game_connection_local && demo_player.connection != _game_connection_network_server)
	{
		platform_log("demos: %s is of a game another machine hosted, which this build does not play back yet", path);
		return FALSE;
	}
	if (!demo_player.map_name[0] || demo_player.difficulty < 0 ||
		demo_player.difficulty >= NUMBER_OF_GAME_DIFFICULTY_LEVELS)
	{
		platform_log("demos: %s has a damaged header", path);
		return FALSE;
	}
	/* (the blocks' index: a block cut short, a crash's, ends it) */
	for (;;)
	{
		unsigned char block[DEMO_BLOCK_HEADER_SIZE];
		struct demo_block_entry entry;

		if (!demo_reader_read(demo_player.file, offset, block, sizeof(block)) ||
			demo_read_u32(block) != DEMO_BLOCK_MAGIC)
		{
			break;
		}
		entry.offset = offset;
		entry.kind = demo_read_u32(block + 4);
		entry.first_tick = demo_read_u32(block + 8);
		entry.size = demo_read_u32(block + 12);
		entry.packed_size = demo_read_u32(block + 16);
		if (entry.size > DEMO_BLOCK_MAXIMUM_SIZE || entry.packed_size > DEMO_BLOCK_MAXIMUM_SIZE ||
			(entry.kind != _demo_block_records && entry.kind != _demo_block_snapshot &&
				entry.kind != _demo_block_seek_snapshot))
		{
			break;
		}
		if (entry.packed_size > demo_player.file_size - offset - DEMO_BLOCK_HEADER_SIZE)
			break;
		if (demo_player.block_count >= capacity)
		{
			struct demo_block_entry *blocks;

			capacity = capacity ? capacity * 2 : 256;
			blocks = demo_files_realloc(demo_player.blocks, (size_t)capacity * sizeof(*blocks));
			if (!blocks)
				break;
			demo_player.blocks = blocks;
		}
		demo_player.blocks[demo_player.block_count++] = entry;
		offset += DEMO_BLOCK_HEADER_SIZE + entry.packed_size;
	}
	if (demo_player.block_count < 2)
	{
		platform_log("demos: %s holds no game", path);
		return FALSE;
	}
	/* (each block's place in the demo's ticks, for seeking: its records'
	ticks counted) */
	{
		long index;
		unsigned long position = 0;

		for (index = 0; index < demo_player.block_count; index++)
		{
			struct demo_block_entry *entry = &demo_player.blocks[index];

			entry->position = position;
			if (entry->kind == _demo_block_records && demo_playback_read_block(entry))
			{
				unsigned long cursor = 0;

				while (cursor + 5 <= demo_player.block_size)
				{
					char rtype = (char)demo_player.block[cursor];
					unsigned long size = demo_read_u32(demo_player.block + cursor + 1);

					if (size > demo_player.block_size - cursor - 5)
						break;
					if (rtype == 'T')
						position++;
					else if (rtype == 'B' && size >= 4)
					{
						if (demo_player.bookmark_count < DEMO_MAXIMUM_BOOKMARKS)
							demo_player.bookmarks[demo_player.bookmark_count++] = (long)position;
						demo_playback_add_highlight((long)position, _demo_highlight_bookmark, "Bookmark");
					}
					else if (rtype == 'K' && position > 30)
					{
						demo_playback_add_highlight((long)position, _demo_highlight_revert, "Revert / Reload");
					}
					else if (rtype == 'Y' && size >= 8)
					{
						demo_playback_add_highlight((long)position, _demo_highlight_kill, "Kill");
					}
					cursor += 5 + size;
				}
			}
			/* (a snapshot comes after its tick's T, in the block before it:
			the tick it begins is the one before the count) */
			if (entry->kind != _demo_block_records && entry->position)
				entry->position--;
			/* Whole-state snapshot block ('K') after tick 30 (revert / saved game load,
			not a periodic '_demo_block_seek_snapshot' 'k' block). */
			if (entry->kind == _demo_block_snapshot && entry->position > 30)
				demo_playback_add_highlight((long)entry->position, _demo_highlight_revert, "Revert / Reload");
		}
		demo_player.length_ticks = position;
		demo_player.block_size = 0;
		demo_player.cursor = 0;
	}
	/* (the game's variant, the first records', for the map's game engine as
	it loads: demo_note_new_map) */
	{
		unsigned char const *bytes;
		unsigned long length;

		if (demo_playback_record(&bytes, &length, FALSE) == 'V' && length >= 8 &&
			demo_read_u32(bytes) == sizeof(demo_player.variant) &&
			length == 8 + sizeof(demo_player.variant) + sizeof(demo_player.variant_options) &&
			demo_read_u32(bytes + 4 + sizeof(demo_player.variant)) == sizeof(demo_player.variant_options))
		{
			memcpy(&demo_player.variant, bytes + 4, sizeof(demo_player.variant));
			memcpy(&demo_player.variant_options, bytes + 8 + sizeof(demo_player.variant),
				sizeof(demo_player.variant_options));
			demo_player.variant_read = TRUE;
		}
		if (demo_player.connection != _game_connection_local && !demo_player.variant_read)
		{
			platform_log("demos: %s has no game variant", path);
			return FALSE;
		}
	}
	platform_log("demos: playing %s (%s, %ld blocks)", path, demo_player.map_name, demo_player.block_count);
	return TRUE;
}

/* a demo asked for played: its map loaded at its difficulty, the playback
taking it from its first tick */
static boolean demo_playback_begin(
	char const *path)
{
	demo_settings_read();
	demo_record_stop("a demo plays");
	memset(&demo_player, 0, sizeof(demo_player));
	demo_player.quit_at_end = config_boolean("debug.demo_quit") != 0;
	if (!demo_playback_open(path))
	{
		demo_reader_close(demo_player.file);
		demo_files_free(demo_player.blocks);
		memset(&demo_player, 0, sizeof(demo_player));
		if (config_boolean("debug.demo_quit"))
			demo_playback_end(TRUE);
		return FALSE;
	}
	demo_player.playing = TRUE;
	demo_player.seek_block = NONE;
	demo_player.speed = 1.f;
	demo_player.at_end = FALSE;
	demo_player.step_ticks = 0;
	demo_player.seek_exact_active = FALSE;
	demo_player.seek_target_tick = 0;
	demo_player.seek_restore_paused = FALSE;
	demo_playback_stat_tracker_reset();
	demo_recorder.shadow_valid = FALSE;
	/* (as map_name loads one, at the demo's difficulty, nothing of the
	player's saved game read or written) */
	main_set_map_name(demo_player.map_name);
	main_disallow_persistent_storage();
	main_set_difficulty((short)demo_player.difficulty);
	return TRUE;
}

static void demo_playback_seek_snapshot(
	long target,
	int direction)
{
	long found = NONE;
	long prev_found = NONE;
	long next_after = NONE;
	long index;

	if (!demo_player.playing || !demo_player.started || !demo_player.blocks || demo_player.block_count <= 0)
		return;
	if (target < 0)
		target = 0;
	if (target > (long)demo_player.length_ticks)
		target = (long)demo_player.length_ticks;
	for (index = 0; index < demo_player.block_count; index++)
	{
		struct demo_block_entry const *entry = &demo_player.blocks[index];

		if (entry->kind == _demo_block_records)
			continue;
		if ((long)entry->position <= target)
		{
			prev_found = found;
			found = index;
		}
		if (next_after == NONE && (long)entry->position > demo_player.ticks)
			next_after = index;
	}
	/* Forward seek: if no snapshot <= target is ahead of the playhead (e.g. snapshots
	spaced slightly > 10s apart), advance to the first snapshot strictly past current ticks. */
	if (direction > 0)
	{
		if (found == NONE || (long)demo_player.blocks[found].position <= demo_player.ticks)
			found = next_after;
	}
	/* Backward seek: if the chosen snapshot is essentially where we already are (< 2s back),
	step to the snapshot before it so consecutive rewinds always make progress. */
	else if (direction < 0 && found != NONE && prev_found != NONE &&
		demo_player.ticks - (long)demo_player.blocks[found].position < 2 * TICKS_PER_SECOND)
	{
		found = prev_found;
	}
	if (found == NONE)
		return;
	demo_player.seek_exact_active = FALSE;
	demo_player.seek_block = found;
	demo_player.at_end = FALSE;
	demo_playback_stat_tracker_reset();
	if (game_time_get_paused())
	{
		demo_player.step_ticks = 1;
		game_time_set_paused(FALSE);
		game_time_set_speed(1.f);
	}
}

void demo_playback_seek_exact(
	long target_tick)
{
	long found = NONE;
	long index;
	boolean already_paused;
	boolean keep_position;

	if (!demo_player.playing || !demo_player.started || !demo_player.blocks || demo_player.block_count <= 0)
		return;
	if (target_tick < 0)
		target_tick = 0;
	if (target_tick > (long)demo_player.length_ticks)
		target_tick = (long)demo_player.length_ticks;

	for (index = 0; index < demo_player.block_count; index++)
	{
		struct demo_block_entry const *entry = &demo_player.blocks[index];

		if (entry->kind == _demo_block_records)
			continue;
		if ((long)entry->position <= target_tick)
			found = index;
	}
	if (found == NONE)
		return;

	already_paused = demo_player.seek_exact_active ? demo_player.seek_restore_paused :
		(game_time_initialized() ? game_time_get_paused() : FALSE);

	/* If the playhead is already between the chosen snapshot and target_tick,
	fast-forward from here instead of reloading the earlier snapshot. */
	keep_position = (demo_player.seek_block == NONE && !demo_player.at_end && !demo_player.diverged &&
		demo_player.ticks >= (long)demo_player.blocks[found].position &&
		demo_player.ticks <= target_tick);

	if (keep_position && demo_player.ticks == target_tick)
	{
		demo_player.seek_exact_active = FALSE;
		demo_player.seek_target_tick = target_tick;
		demo_player.step_ticks = 0;
		if (game_time_initialized())
		{
			game_time_set_speed(demo_player.speed);
			game_time_set_paused(already_paused);
		}
		sound_pause(already_paused);
		return;
	}

	demo_player.seek_restore_paused = already_paused;
	demo_player.seek_target_tick = target_tick;
	demo_player.seek_exact_active = TRUE;
	demo_player.step_ticks = 0;
	demo_player.at_end = FALSE;
	if (!keep_position)
	{
		demo_player.seek_block = found;
		demo_playback_stat_tracker_reset();
	}

	if (game_time_initialized())
	{
		game_time_set_paused(FALSE);
		sound_pause(TRUE);
		demo_playback_apply_seek_speed();
	}
}

boolean demo_playback_seeking(
	void)
{
	return demo_player.playing && demo_player.started && demo_player.seek_exact_active;
}

boolean demo_playback_stepping(
	void)
{
	return demo_player.playing && demo_player.started && demo_player.step_ticks > 0;
}

int demo_playback_fast_forward_ticks(
	void)
{
	long current_tick;
	long remaining;

	if (!demo_player.playing || !demo_player.started || !demo_player.seek_exact_active)
		return 0;
	if (demo_player.seek_block != NONE)
	{
		current_tick = (long)demo_player.blocks[demo_player.seek_block].position;
		remaining = demo_player.seek_target_tick - current_tick;
		if (remaining < 1)
			remaining = 1;
	}
	else
	{
		remaining = demo_player.seek_target_tick - demo_player.ticks;
		if (remaining <= 0)
			return 0;
	}
	if (remaining > 45)
		remaining = 45;
	return (int)remaining;
}

/* a seek of seconds from where the playback is: to the snapshot nearest
before that point (the demo's start's, its reloads', one each
demo.snapshot_seconds), at the next tick's start */
static void demo_playback_seek(
	long seconds)
{
	long target = demo_player.ticks + seconds * TICKS_PER_SECOND;

	demo_playback_seek_snapshot(target, seconds > 0 ? 1 : seconds < 0 ? -1 : 0);
}

static void demo_wchar_to_utf8(
	wchar_t const *src,
	long src_count,
	char *dst,
	unsigned long dst_size)
{
	unsigned long out = 0;
	long i;

	if (!dst || !dst_size)
		return;
	for (i = 0; i < src_count && src[i] && out + 1 < dst_size; i++)
	{
		unsigned int ch = (unsigned int)src[i];

		if (ch >= 32 && ch < 127)
			dst[out++] = (char)ch;
		else if (ch >= 127)
			dst[out++] = '?';
	}
	dst[out] = '\0';
}

boolean demo_inspect_file(
	char const *path,
	struct demo_file_info *info)
{
	struct demo_reader *reader;
	unsigned long file_size = 0;
	unsigned char header[DEMO_HEADER_SIZE];
	long number;
	char flavor[32], repository[128], version[128], build[DEMO_BUILD_SIZE];
	unsigned long offset = DEMO_HEADER_SIZE;
	unsigned long records_blocks = 0;
	unsigned long first_records_offset = 0;
	unsigned long first_records_size = 0;
	unsigned long first_records_packed = 0;

	if (!path || !info)
		return FALSE;
	memset(info, 0, sizeof(*info));
	info->game_type = NONE;
	reader = demo_reader_open(path, &file_size);
	if (!reader)
	{
		snprintf(info->incompatible_reason, sizeof(info->incompatible_reason), "Could not open film file.");
		return FALSE;
	}
	if (!demo_reader_read(reader, 0, header, DEMO_HEADER_SIZE) ||
		memcmp(header, DEMO_MAGIC, sizeof(DEMO_MAGIC)))
	{
		demo_reader_close(reader);
		snprintf(info->incompatible_reason, sizeof(info->incompatible_reason), "Not a valid film file.");
		return FALSE;
	}
	header[16 + DEMO_BUILD_SIZE - 1] = 0;
	header[128 + DEMO_MAP_NAME_SIZE - 1] = 0;
	snprintf(info->build, sizeof(info->build), "%s", (char const *)header + 16);
	snprintf(info->map_name, sizeof(info->map_name), "%s", (char const *)header + 128);
	info->connection = (long)demo_read_u32(header + 92);
	info->rate = (long)demo_read_u32(header + 96);
	info->difficulty = (long)demo_read_u32(header + 100);
	info->local_players = (long)demo_read_u32(header + 112);

	main_build_identity(&number, flavor, sizeof(flavor), repository, sizeof(repository), version, sizeof(version));
	snprintf(build, sizeof(build), "%ld/%s/%s%s", number, flavor, DEMO_PLATFORM, DEMO_PLATFORM_VARIANT);
	if (header[8] != DEMO_FORMAT_VERSION)
	{
		snprintf(info->incompatible_reason, sizeof(info->incompatible_reason),
			"Older film format %d (this build uses %d). Theater is in beta — films are not compatible across version updates yet.",
			(int)header[8], DEMO_FORMAT_VERSION);
	}
	else if (strcmp(info->build, build) || demo_read_u32(header + 80) != HALO_PORT_NETWORK_VERSION ||
		demo_read_u32(header + 84) != demo_allocation_checksum() ||
		demo_read_u32(header + 88) != (unsigned long)demo_allocations.size)
	{
		snprintf(info->incompatible_reason, sizeof(info->incompatible_reason),
			"Recorded on build %s. Theater is in beta — films are not compatible across version updates yet.",
			info->build[0] ? info->build : "unknown");
	}
	else if (info->connection != _game_connection_local && info->connection != _game_connection_network_server)
	{
		snprintf(info->incompatible_reason, sizeof(info->incompatible_reason),
			"Recorded as a network client (host films only in Theater v1).");
	}
	else if (!info->map_name[0] || info->difficulty < 0 || info->difficulty >= NUMBER_OF_GAME_DIFFICULTY_LEVELS)
	{
		snprintf(info->incompatible_reason, sizeof(info->incompatible_reason), "Damaged film header.");
	}
	else
	{
		info->compatible = TRUE;
	}

	/* Walk only 20-byte block headers (no full-file decompression) for instant menu listing. */
	while (offset + DEMO_BLOCK_HEADER_SIZE <= file_size)
	{
		unsigned char block[DEMO_BLOCK_HEADER_SIZE];
		unsigned long kind, size, packed_size;

		if (!demo_reader_read(reader, offset, block, sizeof(block)) ||
			demo_read_u32(block) != DEMO_BLOCK_MAGIC)
		{
			break;
		}
		kind = demo_read_u32(block + 4);
		size = demo_read_u32(block + 12);
		packed_size = demo_read_u32(block + 16);
		if (size > DEMO_BLOCK_MAXIMUM_SIZE || packed_size > DEMO_BLOCK_MAXIMUM_SIZE ||
			packed_size > file_size - offset - DEMO_BLOCK_HEADER_SIZE)
		{
			break;
		}
		if (kind == _demo_block_records)
		{
			records_blocks++;
			if (!first_records_offset)
			{
				first_records_offset = offset + DEMO_BLOCK_HEADER_SIZE;
				first_records_size = size;
				first_records_packed = packed_size;
			}
		}
		info->block_count++;
		offset += DEMO_BLOCK_HEADER_SIZE + packed_size;
	}
	if (info->block_count < 2)
	{
		info->compatible = FALSE;
		if (!info->incompatible_reason[0])
			snprintf(info->incompatible_reason, sizeof(info->incompatible_reason), "Film contains no recorded ticks.");
	}
	/* Each records block holds ~1 second of ticks (revert-proof, monotonic across checkpoint reloads). */
	info->length_ticks = records_blocks * TICKS_PER_SECOND;

	/* Unpack only the first records block (typically a few KB) to extract the game variant if present. */
	if (first_records_offset && first_records_size >= 5 && first_records_size <= (4UL << 20))
	{
		unsigned char *packed = demo_files_alloc(first_records_packed ? first_records_packed : 1);
		unsigned char *unpacked = demo_files_alloc(first_records_size);

		if (packed && unpacked &&
			demo_reader_read(reader, first_records_offset, packed, first_records_packed) &&
			demo_files_unpack(packed, first_records_packed, unpacked, first_records_size))
		{
			unsigned long cursor = 0;

			while (cursor + 5 <= first_records_size)
			{
				char rtype = (char)unpacked[cursor];
				unsigned long rlen = demo_read_u32(unpacked + cursor + 1);
				unsigned char const *rbytes = unpacked + cursor + 5;

				if (rlen > first_records_size - cursor - 5)
					break;
				if (rtype == 'V' && rlen >= 8 + sizeof(struct game_variant) &&
					demo_read_u32(rbytes) == sizeof(struct game_variant))
				{
					struct game_variant variant;

					memcpy(&variant, rbytes + 4, sizeof(variant));
					info->has_variant = TRUE;
					info->game_type = variant.game_engine_index;
					info->is_multiplayer = variant.game_engine_index > 0;
					demo_wchar_to_utf8(variant.human_readable_game_description, 12,
						info->variant_name, sizeof(info->variant_name));
					break;
				}
				if (rtype == 'T')
					break;
				cursor += 5 + rlen;
			}
		}
		demo_files_free(packed);
		demo_files_free(unpacked);
	}
	if (!info->has_variant && strstr(info->map_name, "levels\\test\\"))
		info->is_multiplayer = TRUE;
	demo_reader_close(reader);
	return TRUE;
}

boolean demo_play_file(
	char const *path)
{
	if (!path || !path[0])
		return FALSE;
	return demo_playback_begin(path);
}

void demo_playback_restart(
	void)
{
	if (!demo_player.playing || !demo_player.started)
		return;
	demo_playback_seek_exact(0);
}

void demo_playback_cancel(
	void)
{
	if (!demo_player.playing)
		return;
	demo_player.quit_at_end = FALSE;
	demo_playback_stop("theater exit", FALSE);
}

boolean demo_playback_get_status(
	struct demo_playback_status *status)
{
	if (!status || !demo_player.playing)
		return FALSE;
	memset(status, 0, sizeof(*status));
	snprintf(status->path, sizeof(status->path), "%s", demo_player.path);
	snprintf(status->map_name, sizeof(status->map_name), "%s", demo_player.map_name);
	if (demo_player.variant_read)
	{
		demo_wchar_to_utf8(demo_player.variant.human_readable_game_description, 12,
			status->variant_name, sizeof(status->variant_name));
		status->is_multiplayer = demo_player.variant.game_engine_index > 0;
	}
	status->ticks = demo_player.ticks;
	status->length_ticks = demo_player.length_ticks;
	status->rate = demo_player.rate;
	status->difficulty = demo_player.difficulty;
	status->connection = demo_player.connection;
	status->speed = demo_player.speed;
	status->started = demo_player.started;
	status->paused = demo_player.seek_exact_active ? demo_player.seek_restore_paused :
		(game_time_initialized() ? game_time_get_paused() : FALSE);
	status->at_end = demo_player.at_end;
	status->diverged = demo_player.diverged;
	status->bookmark_count = demo_player.bookmark_count;
	if (status->bookmark_count > 0)
		memcpy(status->bookmarks, demo_player.bookmarks, (size_t)status->bookmark_count * sizeof(status->bookmarks[0]));
	return TRUE;
}

long demo_playback_get_highlights(
	struct demo_highlight *out,
	long maximum)
{
	long count;

	if (!demo_player.playing)
		return 0;
	count = demo_player.highlight_count;
	if (!out)
		return count;
	if (maximum <= 0)
		return 0;
	if (count > maximum)
		count = maximum;
	if (count > 0)
		memcpy(out, demo_player.highlights, (size_t)count * sizeof(out[0]));
	return count;
}

void demo_playback_seek_delta(
	long seconds)
{
	long base_tick;
	long target;

	if (!demo_player.playing || !demo_player.started || seconds == 0)
		return;
	base_tick = demo_player.seek_exact_active ? demo_player.seek_target_tick : demo_player.ticks;
	target = base_tick + seconds * TICKS_PER_SECOND;
	if (target < 0)
		target = 0;
	if (target > (long)demo_player.length_ticks)
		target = (long)demo_player.length_ticks;
	demo_playback_seek_exact(target);
}

void demo_playback_seek_to_tick(
	long target_tick)
{
	if (!demo_player.playing || !demo_player.started)
		return;
	demo_playback_seek_exact(target_tick);
}

void demo_playback_set_speed(
	real speed)
{
	if (!demo_player.playing || !demo_player.started)
		return;
	if (speed < 0.1f)
		speed = 0.1f;
	if (speed > 8.0f)
		speed = 8.0f;
	demo_player.speed = speed;
	if (game_time_initialized() && demo_player.step_ticks <= 0 && !demo_player.seek_exact_active)
		game_time_set_speed(demo_player.speed);
}

void demo_playback_set_paused(
	boolean paused)
{
	if (!demo_player.playing || !demo_player.started || !game_time_initialized())
		return;
	demo_player.step_ticks = 0;
	if (demo_player.seek_exact_active)
	{
		demo_player.seek_restore_paused = paused;
		return;
	}
	if (!paused && demo_player.at_end)
	{
		/* Pressing Play at the end of the film restarts from the beginning. */
		demo_playback_seek_snapshot(0, 0);
	}
	game_time_set_paused(paused);
	sound_pause(paused);
	if (!paused)
		game_time_set_speed(demo_player.speed);
}

void demo_playback_step_tick(
	void)
{
	if (!demo_player.playing || !demo_player.started || !game_time_initialized() ||
		demo_player.at_end || demo_player.seek_exact_active)
	{
		return;
	}
	demo_player.step_ticks = 1;
	game_time_set_paused(FALSE);
	game_time_set_speed(1.f);
}

static void demo_playback_controls(
	void)
{
	/* Playback controls and HUD are handled by Theater mode (port/linux/game/theater.c). */
	if (!demo_player.started || !game_time_initialized())
		return;
	if (demo_player.seek_exact_active)
	{
		game_time_set_paused(FALSE);
		sound_pause(TRUE);
		demo_playback_apply_seek_speed();
		return;
	}
	if (demo_player.step_ticks <= 0 && !game_time_get_paused())
		game_time_set_speed(demo_player.speed);
}

void demo_frame(
	boolean main_menu_loaded,
	real seconds)
{
	static boolean asked;

	(void)seconds;
	if (!asked)
	{
		char path[512];

		asked = TRUE;
		if (!config_command_line_value("--demo", path, sizeof(path)))
			snprintf(path, sizeof(path), "%s", config_string("demo.play"));
		if (path[0])
			demo_playback_begin(path);
	}
	if (demo_player.playing && demo_player.started)
	{
		demo_playback_controls();
		/* (debug.demo_seek "<at>,<by>": a seek of by seconds once the playback
		reaches at seconds, for tests) */
		if (!demo_player.seek_tested && config_string("debug.demo_seek")[0])
		{
			long at = 0, by = 0;

			if (sscanf(config_string("debug.demo_seek"), "%ld,%ld", &at, &by) == 2 &&
				demo_player.ticks >= at * TICKS_PER_SECOND)
			{
				demo_player.seek_tested = TRUE;
				platform_log("demos: seeking %ld seconds from %ld (debug.demo_seek)", by, demo_player.ticks / TICKS_PER_SECOND);
				demo_playback_seek(by);
			}
		}
		/* (debug.demo_stop: the game quits at that second of the demo, so a
		recording made of a playback, HALO_RENDER_RECORD, ends there) */
		if (config_real("debug.demo_stop") > 0.0 &&
			demo_player.ticks >= (long)(config_real("debug.demo_stop") * TICKS_PER_SECOND))
		{
			platform_log("demos: stopping at %.2f s (debug.demo_stop)", (double)demo_player.ticks / TICKS_PER_SECOND);
			demo_playback_end(TRUE);
		}
	}
	if (demo_clip_requests)
	{
		__sync_lock_test_and_set(&demo_clip_requests, 0);
		demo_bookmark();
	}
	/* (the main menu reached: a recording's game over, a playback's too) */
	if (main_menu_loaded)
	{
		if (demo_recorder.recording)
			demo_record_stop("the main menu");
		if (demo_player.playing && demo_player.started)
			demo_playback_stop("the main menu", FALSE);
	}
}

/* ---------- the clock's ticks */

/* whether a demo's playback has the recording's save of the map (its G
records' later part): its main loop then makes none of its own (main.c) */
boolean demo_playback_saves_recorded(
	void)
{
	return demo_player.playing && demo_player.later_parts_recorded;
}

void demo_tick_begin(
	long tick)
{
	if (demo_player.playing)
	{
		demo_playback_tick_begin(tick);
		demo_recorder.in_tick = TRUE;
	}
	else
	{
		unsigned long long start = platform_shared_clock_microseconds();

		demo_recorder.timed = TRUE;
		demo_record_tick_begin(tick);
		demo_recorder.timed = FALSE;
		demo_recorder.work_microseconds += platform_shared_clock_microseconds() - start;
	}
}

void demo_tick_end(
	long tick)
{
	demo_recorder.in_tick = FALSE;
	if (demo_player.playing && demo_player.started)
	{
		demo_playback_tick_end(tick);
		if (demo_player.playing)
			demo_playback_sanitize_player_control();
		if (demo_player.playing && demo_player.seek_exact_active)
		{
			if (demo_player.at_end)
				demo_playback_seek_finish(TRUE);
			else if (demo_player.seek_block == NONE && demo_player.ticks >= demo_player.seek_target_tick)
				demo_playback_seek_finish(FALSE);
			else
				demo_playback_apply_seek_speed();
		}
		else if (demo_player.playing && demo_player.step_ticks > 0)
		{
			demo_player.step_ticks--;
			if (demo_player.step_ticks <= 0 && game_time_initialized())
				game_time_set_paused(TRUE);
		}
	}
	else if (!demo_player.playing)
	{
		unsigned long long start = platform_shared_clock_microseconds();

		demo_recorder.timed = TRUE;
		demo_record_tick_end(tick);
		demo_recorder.timed = FALSE;
		demo_recorder.work_microseconds += platform_shared_clock_microseconds() - start;
	}
}

void demo_substep_end(
	short substep_index,
	short substep_count)
{
	if (demo_player.playing && demo_player.started)
		demo_playback_substep_end(substep_index, substep_count);
	else if (demo_recorder.recording)
		demo_record_substep_end(substep_index, substep_count);
}

boolean demo_add_recording_listener(
	demo_recording_listener listener)
{
	short index;

	if (!listener)
		return TRUE;
	for (index = 0; index < DEMO_RECORDING_LISTENERS; index++)
	{
		if (demo_listeners[index] == listener)
			return TRUE;
		if (!demo_listeners[index])
		{
			demo_listeners[index] = listener;
			return TRUE;
		}
	}
	return FALSE;
}

void demo_remove_recording_listener(
	demo_recording_listener listener)
{
	short index, kept = 0;

	for (index = 0; index < DEMO_RECORDING_LISTENERS; index++)
	{
		if (demo_listeners[index] != listener)
			demo_listeners[kept++] = demo_listeners[index];
	}
	for (; kept < DEMO_RECORDING_LISTENERS; kept++)
		demo_listeners[kept] = NULL;
}

void demo_set_recording_listener(
	demo_recording_listener listener)
{
	demo_add_recording_listener(listener);
}
