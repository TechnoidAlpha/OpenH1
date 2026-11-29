/*
GAME_STATE.H

header included in hcex build.
*/

#ifndef __GAME_STATE_H
#define __GAME_STATE_H
#pragma once

/* ---------- constants */

/* ---------- macros */

/* ---------- structures */

struct game_state_header
{
	unsigned long allocation_size_checksum; // 0x0
	char map_name[256]; // 0x4
	char build_number[32]; // 0x104 TAG_STRING_LENGTH+1
	short player_count; // 0x124
	short difficulty; // 0x126
	unsigned long cache_file_checksum; // 0x128
	/* port: no simulation rate either: a game saved loads at the rate the
	player's setting or the connection gives (port/linux/game/sim_rate.c) */
	long unused[7]; // 0x12C
	unsigned long checksum; // 0x148
};

/* ---------- prototypes/GAME_STATE.C */

void game_state_dispose(
	void);
void game_state_initialize_for_new_map(
	void);
void game_state_dispose_from_old_map(
	void);
void game_state_save(
	void);
void game_state_revert(
	void);
/* port: network co-op's (game_state.c) */
boolean game_state_port_saved_game_valid(
	void);
void game_state_port_restamp_revert_time(
	void);
void game_state_save_to_persistent_storage(
	void);
boolean game_state_test_persistent_storage(
	char *map_name,
	short *difficulty,
	boolean *corrupted);
/* port: takes an image of the game state read from a file, if it is one of
this build's (game_state.c): of the part in use (game_state_image_size), or
of the whole game state */
boolean game_state_image_accept(
	void *image,
	long size);
/* port: the size of an image of the part of the game state in use, and the
image taken (game_state.c): a checkpoint's (game_state_xbox.c) */
long game_state_image_size(
	void);
void game_state_image_take(
	void *image);
void game_state_save_core(
	const char *name);
boolean game_state_reverted(
	void);
/* port: checked MCC sidecar storage uses the otherwise-unused CPU tail. */
void *game_state_port_cpu_region(unsigned long *used, unsigned long *capacity);
void *game_state_malloc(
	const char *name,
	const char *type,
	long size);
void *game_state_gpu_malloc(
	const char *name,
	const char *type,
	long size);
struct data_array *game_state_data_new(
	const char *name,
	short maximum_count,
	short size);
struct memory_pool *game_state_memory_pool_new(
	const char *name,
	long size);
/* needs lruv_cache types? */
struct lruv_cache *game_state_lruv_cache_new(
	const char *name,
	long page_count,
	long page_size_bits,
	long maximum_block_count,
	void (*delete_block_proc)(long),
	boolean (*locked_block_proc)(long));
/* port: reports a data array gone wrong since its last tick in order
(game_state.c), each game tick */
void game_state_check_data_arrays(
	void);
void game_state_try_and_load_from_persistent_storage(
	void);
/* port: a network co-op host's own saved game (game_state.c): written at
its checkpoints; its mission and difficulty, for the co-op HOST's CONTINUE
(FALSE: none); and loaded over the game state as a map starts (FALSE: none
taken, the map starts from its beginning) */
boolean game_state_port_coop_saved_game(
	char *map_name,
	short *difficulty);
boolean game_state_port_coop_load(
	void);
/* port: a kept checkpoint (port/linux/game/checkpoint_history.c: its
files' base, its label) loaded as its map starts, a network co-op host's
(coop: network_coop.c makes it the checkpoint) or a solo game's (made the
checkpoint here); FALSE if it is not taken. And the build's saved games'
layout, which a kept checkpoint's label names */
struct checkpoint_label;
boolean game_state_port_kept_load(
	char const *base,
	struct checkpoint_label const *label,
	boolean coop);
unsigned int game_state_port_allocation_size_checksum(
	void);
void game_state_load_core(
	const char *name);
void game_state_initialize(
	void);

/* ---------- prototypes/GAME_STATE_XBOX.C */

void *game_state_allocate_buffer(
	unsigned long address,
	unsigned long cpu_size,
	unsigned long gpu_size);
void game_state_free_buffer(
	void);
void game_state_create_or_open_file(
	void);
void game_state_close_file(
	void);
boolean game_state_write_to_file(
	void);
boolean game_state_read_from_file(
	void);
/* port: (game_state_xbox.c) */
boolean game_state_write_wait(
	void);
boolean game_state_write_core(
	const char *name,
	void *buffer,
	long buffer_size);
boolean game_state_read_core_header(
	const char *name,
	void *header,
	long header_size);
void game_state_read_core(
	const char *name,
	void *buffer,
	long buffer_size);
const char *game_state_get_persistent_storage_filename(
	void);
/* port: the persistent storage's file, and its check begun ahead (on a
thread: port/linux/src/saved_game_check.c) for the menus that ask for it */
boolean game_state_persistent_storage_file(
	char *path);
boolean game_state_persistent_storage_file_expected(
	char *path);
void game_state_persistent_storage_ahead(
	void);
boolean game_state_read_header_from_persistent_storage(
	void *header,
	unsigned long *header_checksum,
	long header_size,
	long buffer_size,
	boolean *corrupted);
void game_state_write_to_persistent_storage(
	void *buffer,
	unsigned long *header_checksum,
	long header_size,
	long buffer_size);
void game_state_read_from_persistent_storage(
	void *buffer,
	long buffer_size);
/* port: a network co-op host's own saved game (game_state.c): its files in
player 1's profile, and files read and written whole */
boolean game_state_port_coop_storage_file(
	char *path,
	char const *name);
void *game_state_port_file_read(
	char const *path,
	long *size);
boolean game_state_port_file_write(
	char const *path,
	void const *data,
	long size);
boolean game_state_port_file_read_head(
	char const *path,
	void *buffer,
	long size,
	long *file_size);
void game_state_create_persistent_storage(
	const char *path);

/* ---------- globals */

extern boolean recover_saved_games_hack;

/* ---------- public code */

#endif // __GAME_STATE_H
