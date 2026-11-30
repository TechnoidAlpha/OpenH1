/* Kept checkpoints (#1443): the label's format and its check (port/linux/game/checkpoint_history.c), a level's
   oldest let go, and a kept checkpoint saved by host A with partner B loaded by host A with C and D
   (network_coop.c's network_coop_game_started, network_coop_restore_players): the roster is the current one and a
   team wipe right after reverts (checkpoint_players_match). */
#include "harness.h"

typedef unsigned short wchar16;
#define MAXIMUM_LOCAL_PLAYERS 4
#define HALO_PORT_MAXIMUM_NETWORK_MACHINES 4
#define MAXIMUM_NETWORK_MACHINE_COUNT 4
#define HALO_PORT_MAXIMUM_NETWORK_PLAYERS 8
#define MAXIMUM_TRACKED_PLAYERS 8
#define VALID_INDEX(i, n) ((i) >= 0 && (i) < (n))
#define csmemset memset
#define csmemcpy memcpy
#define _error_silent 0
#define OFFSET(t, m) __builtin_offsetof(t, m)

#include "checkpoint_history.h"

struct network_player { short name[12]; long machine_index, controller_index, player_list_index; };
struct player_datum { long identifier; short name[12]; long local_player_index, unit_index; boolean quit_out_of_game;
	long quit_out_of_game_time; struct network_player network_player_data; };
struct network_game { struct network_player players[8]; };
struct data_iterator { long datum_index, next; };
struct player_data_array { boolean valid; };

/* the world: the players' data, the session (game), the machines' tables, this machine's players */
static struct player_datum players[8];
static struct player_data_array player_data_array = { TRUE }, *player_data = &player_data_array;
static struct network_game game;
static long machines[4][4], locals[4];
static boolean hosting = TRUE;
static int spawned, deleted, saves;
/* the kept checkpoint's players, as it was saved: A (machine 0) and B (machine 1) */
static struct player_datum saved[8];

static boolean coop_host(void) { return hosting; }
static struct network_game *network_game_get_game(void) { return &game; }
static long *machine_get_player_list(long machine) { return machines[machine]; }
static boolean network_game_player_is_local(struct network_player const *player) { return player->machine_index == 0; }
static void local_player_set_player_index(long local, long index)
{
	locals[local] = index;
	if (index != NONE)
		players[index & 0xFFFF].local_player_index = local;
}
static void data_iterator_new(struct data_iterator *iterator, void *data) { (void)data; iterator->next = 0; }
static struct player_datum *data_iterator_next(struct data_iterator *iterator)
{
	while (iterator->next < 8)
	{
		long index = iterator->next++;

		if (players[index].identifier)
		{
			iterator->datum_index = (players[index].identifier << 16) | index;
			return &players[index];
		}
	}
	return NULL;
}
static struct player_datum *distributed_player(short index) { return players[index].identifier ? &players[index] : NULL; }
static long distributed_player_from_byte(byte index) { return (players[index].identifier << 16) | index; }
static void network_player_detach_unit(long index) { players[index & 0xFFFF].unit_index = NONE; }
static void object_delete(long index) { (void)index; deleted++; }
static boolean network_game_spawn_player(struct network_player const *member)
{
	struct player_datum *player = &players[member->player_list_index];
	long local;

	memset(player, 0, sizeof(*player));
	player->identifier = 2;
	player->unit_index = NONE;
	player->local_player_index = NONE;
	player->quit_out_of_game_time = NONE;
	player->network_player_data = *member;
	for (local = 0; local < 4; local++)
	{
		if (machines[member->machine_index][local] == NONE)
		{
			machines[member->machine_index][local] = distributed_player_from_byte((byte)member->player_list_index);
			break;
		}
	}
	spawned++;
	return TRUE;
}
static void error(int level, char const *format, ...) { (void)level; (void)format; }

/* the load (game_state.c's game_state_port_kept_load): the saved players over the game's, then its after_load's
   roster (network_coop_restore_players), as the game's */
static void network_coop_restore_players(void);
static boolean game_state_port_kept_load(char const *base, struct checkpoint_label const *label, boolean coop)
{
	(void)base; (void)label; (void)coop;
	memcpy(players, saved, sizeof(players));
	network_coop_restore_players();
	return TRUE;
}
static boolean game_state_port_coop_load(void) { return FALSE; }
static void network_coop_checkpoint_saved(void);
static void game_state_save(void) { saves++; network_coop_checkpoint_saved(); }
static long game_time_get(void) { return 1611; }
static void network_coop_reverted(long now) { (void)now; }
static void players_note_checkpoint(void) {}
static void players_coop_visit_structure_bsps(unsigned long visited) { (void)visited; }
static void players_coop_progress_forget(void) {}
void checkpoint_history_loaded(struct checkpoint_label const *label) { (void)label; }
void checkpoint_history_skip_next(void) {}
static char const *tag_get_name(long index) { (void)index; return "levels\\a30\\a30"; }
static long global_scenario_index;
boolean checkpoint_history_take(char const *map_name, char *base, struct checkpoint_label *label)
{
	(void)map_name;
	memset(label, 0, sizeof(*label));
	snprintf(base, CHECKPOINT_BASE_LENGTH, "kept");
	return TRUE;
}

#include "under_test.inc"

static void label_new(struct checkpoint_label *label)
{
	memset(label, 0, sizeof(*label));
	memcpy(label->magic, CHECKPOINT_LABEL_MAGIC, sizeof(label->magic));
	label->version = CHECKPOINT_LABEL_VERSION;
	label->allocation_size_checksum = 0x1234;
	label->level = 2;
	label->difficulty = 3;
	snprintf(label->map_name, sizeof(label->map_name), "levels\\a30\\a30");
	label->shot_width = CHECKPOINT_SHOT_WIDTH;
	label->shot_height = CHECKPOINT_SHOT_HEIGHT;
}

/* the label's bytes are the same in every build: its fields' places, its size */
static void case_label(void)
{
	struct checkpoint_label label;

	CHECK(sizeof(label) == CHECKPOINT_LABEL_SIZE && CHECKPOINT_LABEL_SIZE == 0x298, "the label's size %d",
		(int)sizeof(label));
	CHECK(OFFSET(struct checkpoint_label, allocation_size_checksum) == 0x0C &&
		OFFSET(struct checkpoint_label, image_size) == 0x14 && OFFSET(struct checkpoint_label, saved_time) == 0x20 &&
		OFFSET(struct checkpoint_label, level) == 0x2C && OFFSET(struct checkpoint_label, map_name) == 0x34 &&
		OFFSET(struct checkpoint_label, chapter) == 0x94 && OFFSET(struct checkpoint_label, players) == 0x114 &&
		OFFSET(struct checkpoint_label, shot_width) == 0x294, "the label's fields moved");
	label_new(&label);
	CHECK(checkpoint_label_check(&label, sizeof(label), 0x1234) == _checkpoint_available, "a good label");
	CHECK(checkpoint_label_check(&label, sizeof(label) - 1, 0x1234) == _checkpoint_unreadable, "a label cut short");
	label.magic[0] = 'X';
	CHECK(checkpoint_label_check(&label, sizeof(label), 0x1234) == _checkpoint_unreadable, "another file");
	label_new(&label);
	label.version = CHECKPOINT_LABEL_VERSION + 1;
	CHECK(checkpoint_label_check(&label, sizeof(label), 0x1234) == _checkpoint_unreadable, "a later label");
	label_new(&label);
	label.shot_width = 7;
	CHECK(checkpoint_label_check(&label, sizeof(label), 0x1234) == _checkpoint_unreadable, "a screenshot's size");
}

/* a build of another layout's saved games: listed as unavailable, never loaded */
static void case_other_build(void)
{
	struct checkpoint_label label;

	label_new(&label);
	CHECK(checkpoint_label_check(&label, sizeof(label), 0x9999) == _checkpoint_other_build, "another build's");
}

/* a level's last 20 kept, and the pinned ones */
static void case_prune(void)
{
	struct checkpoint_label labels[30];
	struct checkpoint_label const *list[30];
	unsigned char remove[30];
	long index, removed;

	for (index = 0; index < 30; index++)
	{
		label_new(&labels[index]);
		list[index] = &labels[index];
	}
	labels[25].flags = FLAG(_checkpoint_label_pinned_bit);
	labels[2].flags = FLAG(_checkpoint_label_pinned_bit);
	removed = checkpoint_history_prune_choose(list, 30, CHECKPOINT_HISTORY_KEPT_PER_LEVEL, remove);
	CHECK(removed == 8, "%ld let go", removed);
	for (index = 0; index < 30; index++)
	{
		boolean pinned = index == 2 || index == 25;

		CHECK(remove[index] == (!pinned && index >= 21), "the checkpoint %ld %s", index,
			remove[index] ? "let go" : "kept");
	}
}

/* saved by A with B; loaded by A with C and D: C takes B's player, D joins, and a team wipe reverts at once */
static void case_other_roster(void)
{
	long index;

	memset(players, 0, sizeof(players));
	memset(&game, 0xFF, sizeof(game));
	memset(machines, 0xFF, sizeof(machines));
	memset(locals, 0xFF, sizeof(locals));
	/* the saved game's: A (slot 0, machine 0) and B (slot 1, machine 1) */
	for (index = 0; index < 2; index++)
	{
		saved[index].identifier = 1;
		saved[index].unit_index = 10 + index;
		saved[index].local_player_index = NONE;
		saved[index].quit_out_of_game_time = NONE;
		saved[index].network_player_data.machine_index = index;
		saved[index].network_player_data.controller_index = 0;
		saved[index].network_player_data.player_list_index = index;
		saved[index].name[0] = index ? 'B' : 'A';
	}
	/* the session now: A, C (machine 1, slot 1) and D (machine 2, slot 2) */
	for (index = 0; index < 3; index++)
	{
		game.players[index].machine_index = index;
		game.players[index].controller_index = 0;
		game.players[index].player_list_index = index;
		game.players[index].name[0] = "ACD"[index];
	}
	/* (the fresh map's own players, before the load) */
	for (index = 0; index < 3; index++)
		network_game_spawn_player(&game.players[index]);
	spawned = 0;
	network_coop_continue_request(TRUE);
	network_coop_game_started();
	CHECK(saves == 1, "the loaded state is not the checkpoint (%d saves)", saves);
	CHECK(players[0].name[0] == 'A' && players[0].unit_index == 10 && !players[0].quit_out_of_game, "A's player");
	CHECK(players[1].name[0] == 'C' && players[1].unit_index == 11 && !players[1].quit_out_of_game,
		"C did not take B's player");
	CHECK(players[2].identifier && !players[2].quit_out_of_game && spawned == 1, "D did not join");
	CHECK(checkpoint_players_match(), "a team wipe right after the load would not revert");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "label"))
		case_label();
	else if (!strcmp(name, "other-build"))
		case_other_build();
	else if (!strcmp(name, "prune"))
		case_prune();
	else if (!strcmp(name, "other-roster"))
		case_other_roster();
	else
		return 2;
	return 0;
}
