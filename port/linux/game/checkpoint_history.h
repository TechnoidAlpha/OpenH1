/*
CHECKPOINT_HISTORY.H

Every campaign checkpoint kept (#1443): each one a solo game or a network
co-op host saves is also written to player 1's profile's checkpoints folder,
the same bytes the game saves (the checkpoint's image, as coopsave.bin is; the
co-op host's vehicle homes, as coophomes.bin; a solo game's BIGGER BATTLES, as
bigbattles.bin) and a small label beside them: its level, chapter title,
difficulty, date and time, the players' names, the BSPs visited and a small
screenshot. The last CHECKPOINT_HISTORY_KEPT_PER_LEVEL of each level are kept,
and those pinned for good. Choose Mission's CONTINUE FROM... (the menus'
checkpoint_menu.inc) lists them, and one chosen loads as its map starts, as
co-op HOST's CONTINUE loads coopsave.bin: game_state.c's
game_state_port_kept_load, from the solo map's start
(game_state_try_and_load_from_persistent_storage) or the co-op host's
(network_coop.c's network_coop_game_started). A label of another build's
layout, or one whose image is missing, is listed as unavailable, with why,
and never loaded.

The files, for a checkpoint of a30 saved at 13:30:12 on 29 November 2026 at
tick 4512 (port/linux/README.md, "Kept checkpoints"):

	<profile>\checkpoints\a30_20261129_133012_4512.label
	<profile>\checkpoints\a30_20261129_133012_4512.bin
	<profile>\checkpoints\a30_20261129_133012_4512.homes    (a co-op host's)
	<profile>\checkpoints\a30_20261129_133012_4512.battles  (a solo game's)
*/

#ifndef CHECKPOINT_HISTORY_H
#define CHECKPOINT_HISTORY_H

/* ---------- constants */

#define CHECKPOINT_LABEL_MAGIC "GH1KEPT"
#define CHECKPOINT_LABEL_VERSION 1
#define CHECKPOINT_HISTORY_KEPT_PER_LEVEL 20
/* the most a listing has (each level's last 20, and the pinned) */
#define CHECKPOINT_HISTORY_MAXIMUM 400
#define CHECKPOINT_LABEL_PLAYERS 16
#define CHECKPOINT_LABEL_NAME_LENGTH 12
#define CHECKPOINT_LABEL_CHAPTER_LENGTH 64
/* the screenshot: the menus' pictures' shape (140 by 114: menu_pictures.h),
twice as large, the frame's middle cut to it */
#define CHECKPOINT_SHOT_WIDTH 280
#define CHECKPOINT_SHOT_HEIGHT 228
/* a kept checkpoint's files' path without its extension, an Xbox path */
#define CHECKPOINT_BASE_LENGTH 192

/* the label's flags */
enum
{
	/* kept for good: never one of a level's oldest let go */
	_checkpoint_label_pinned_bit,
	/* saved by a network co-op host (its vehicle homes beside it) */
	_checkpoint_label_coop_bit,
};

/* whether a kept checkpoint can be loaded (checkpoint_label_check), and why
not */
enum
{
	_checkpoint_available,
	/* its label is not one this build reads */
	_checkpoint_unreadable,
	/* saved by a build whose saved games are of another layout */
	_checkpoint_other_build,
	/* its image is not there whole (never written, or cut short) */
	_checkpoint_image_missing,
	NUMBER_OF_CHECKPOINT_AVAILABILITIES
};

/* ---------- structures */

/* a kept checkpoint's label (its .label file: this, then the screenshot's
shot_width by shot_height texels, red, green and blue, rows from the top).
Little-endian, of fixed-size fields: the same file in every build */
struct checkpoint_label
{
	char magic[8]; /* 0x00 CHECKPOINT_LABEL_MAGIC */
	unsigned int version; /* 0x08 CHECKPOINT_LABEL_VERSION */
	/* the saved game's layout and map (its header's: game_state.h) */
	unsigned int allocation_size_checksum; /* 0x0C */
	unsigned int cache_file_checksum; /* 0x10 */
	/* the image's size in bytes (its .bin file's) */
	unsigned int image_size; /* 0x14 */
	unsigned int flags; /* 0x18 _checkpoint_label_*_bit */
	/* the structure BSPs the co-op team had been in (players.c's) */
	unsigned int visited_structure_bsps; /* 0x1C */
	/* when it was saved: seconds since 1970 (UTC), and the game's tick */
	long long saved_time; /* 0x20 */
	int tick; /* 0x28 */
	/* the campaign's level (0 to 9), its difficulty, how many players were
	in the game, the chapter title shown last (NONE: none yet) */
	short level; /* 0x2C */
	short difficulty; /* 0x2E */
	short player_count; /* 0x30 */
	short chapter_title_index; /* 0x32 */
	char map_name[64]; /* 0x34 levels\a30\a30 */
	char build[32]; /* 0x74 build-1442 (...) */
	unsigned short chapter[CHECKPOINT_LABEL_CHAPTER_LENGTH]; /* 0x94 UTF-16 */
	unsigned short players[CHECKPOINT_LABEL_PLAYERS][CHECKPOINT_LABEL_NAME_LENGTH]; /* 0x114 UTF-16 */
	unsigned short shot_width; /* 0x294 0: no screenshot */
	unsigned short shot_height; /* 0x296 */
};

#define CHECKPOINT_LABEL_SIZE 0x298

/* a kept checkpoint, as the menus list it */
struct checkpoint_entry
{
	char base[CHECKPOINT_BASE_LENGTH];
	struct checkpoint_label label;
	short availability;
};

/* ---------- prototypes (checkpoint_history.c) */

/* the label's own check: whether it is one this build reads, and of its
saved games' layout (allocation_size_checksum: game_state.c's); size is the
label file's */
short checkpoint_label_check(struct checkpoint_label const *label, long size, unsigned int allocation_size_checksum);
/* which of a level's kept checkpoints are let go (remove), given newest
first: past the newest keep, every one not pinned; how many */
long checkpoint_history_prune_choose(struct checkpoint_label const *const *labels, long count, long keep,
	unsigned char *remove);

/* game_state.c, a checkpoint saved (game_state_save): whether it is kept
(a campaign level's, of a solo game or a network co-op host, with a
profile, not a demo's playback, not the checkpoint a load itself saved), and
its files' base (CHECKPOINT_BASE_LENGTH) */
boolean checkpoint_history_wanted(char const *map_name, boolean *coop, char *base);
/* ...and its label written, its screenshot taken from the next frame drawn
(checkpoint_history_frame_drawn), the level's oldest let go past the last
CHECKPOINT_HISTORY_KEPT_PER_LEVEL */
void checkpoint_history_saved(char const *base, char const *map_name, short difficulty, boolean coop,
	unsigned int allocation_size_checksum, unsigned int cache_file_checksum, unsigned int image_size);
/* the next checkpoint saved is the one a load just made of its state (a
continue, a saved game taken): not kept again */
void checkpoint_history_skip_next(void);
/* d3d8_device.c, each frame presented: a checkpoint's screenshot taken */
void checkpoint_history_frame_drawn(void);

/* game_state.c: a map started (no chapter title yet), a checkpoint saved
(its chapter's the one shown now), a revert (the checkpoint's again) */
void checkpoint_history_new_map(void);
void checkpoint_history_checkpoint_saved(void);
void checkpoint_history_after_load(void);
/* network_coop.c: a chapter title shown (cinematics.c) */
void checkpoint_history_note_title(short title_index);

/* the menus' CONTINUE FROM...: the kept checkpoints of player 1's profile,
by level (the campaign's order), newest first; how many (at most maximum) */
long checkpoint_history_list(struct checkpoint_entry *entries, long maximum);
/* whether the profile has any kept checkpoint */
boolean checkpoint_history_any(void);
/* a kept checkpoint's screenshot (RGBA, the C library's malloc's, not the
game's: the menus' texture takes it), NULL if it has none */
unsigned char *checkpoint_history_shot(char const *base, unsigned long *width, unsigned long *height);
/* a kept checkpoint pinned or not (its label written again) */
boolean checkpoint_history_pin(char const *base, boolean pinned);
/* why a kept checkpoint cannot be loaded, in a player's words (NULL: it can) */
char const *checkpoint_history_unavailable_reason(short availability);
/* the next game of this map (map_name) goes on from the kept checkpoint
(NULL: none): a solo game's start, or the co-op host's */
void checkpoint_history_request(char const *base, char const *map_name);
/* the request taken as the map starts (game_state.c, network_coop.c): FALSE
if there is none for this map; its label read into label */
boolean checkpoint_history_take(char const *map_name, char *base, struct checkpoint_label *label);
/* a kept checkpoint loaded in a solo game: the players not of this machine
(a co-op game's) leave, as a saved partner who is absent leaves a co-op
game (network_coop.c's network_coop_restore_players) */
void checkpoint_history_solo_players(void);
/* a kept checkpoint loaded: its chapter title the one shown last */
void checkpoint_history_loaded(struct checkpoint_label const *label);

/* a kept checkpoint's image file: the image deflated, after a head of
CHECKPOINT_PACKED_HEAD bytes (CHECKPOINT_PACKED_MAGIC, the image's size, the
deflated bytes' size, all little-endian), about 1/70 of the image */
#define CHECKPOINT_PACKED_MAGIC "GHK1"
#define CHECKPOINT_PACKED_HEAD 12
/* the image packed for its file (saved_game_writer_copy_packed's, on the
writer's thread: the C library's allocation), NULL if it could not be */
void *checkpoint_image_pack(void const *image, unsigned long size, unsigned long *packed_size);
/* the image's size a packed file's head gives (its first
CHECKPOINT_PACKED_HEAD bytes, head_size of them read): FALSE if it is not
one */
boolean checkpoint_image_packed_size(void const *head, long head_size, unsigned long *image_size);
/* a packed file (file_size bytes) inflated into image (image_size bytes,
checkpoint_image_packed_size's): FALSE if it is not whole */
boolean checkpoint_image_unpack(void const *file, long file_size, void *image, unsigned long image_size);

#endif
