/*
FIRST_PERSON_LEGS_WANTED.C

Whose legs are drawn in first person: the real first_person_legs_wanted with
first_person_legs_local_player and first_person_legs_enabled
(port/linux/game/first_person_legs.c), the setting on for every player and
for none, as its default is:

- own: a local player's own unit: wanted;
- mate: a unit of no local player, as a squad-mate's watched: not wanted;
- off: the player's setting off: not wanted;
- dead, hidden: their own unit dead, or not seen: not wanted.

test_first_person_legs_wanted.py takes the code (slots.inc, under_test.inc).
*/

#include "harness.h"

#define MAXIMUM_LOCAL_PLAYERS 4
enum { _object_type_biped };
enum { _object_dead_bit };
enum { _object_invisible_bit };

struct object_datum { struct { short type; unsigned damage_flags, flags; long parent_object_index; } object; };
struct player_datum { long unit_index; };

#include "slots.inc"

enum { OWN_UNIT = 10, MATE_UNIT = 11 };

static struct object_datum objects[2];
static struct player_datum player = { OWN_UNIT };
static boolean setting = TRUE;
static unsigned long changes;

static struct object_datum *object_try_and_get(long index) { return &objects[index - OWN_UNIT]; }
static long local_player_get_player_index(short local_player_index) { return local_player_index == 0 ? 0 : NONE; }
static struct player_datum *player_get(long index) { return &player; }
static unsigned long config_changes(void) { return changes; }
static int config_player_boolean(short local_player_index, char const *name)
{
	return local_player_index == NONE ? TRUE : setting;
}

#include "under_test.inc"

static void start(void)
{
	int index;

	for (index = 0; index < 2; index++)
	{
		memset(&objects[index], 0, sizeof(objects[index]));
		objects[index].object.parent_object_index = NONE;
	}
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	start();
	CASE("own")
		CHECK(first_person_legs_wanted(OWN_UNIT), "the player's own legs are not drawn");
	CASE("mate")
		CHECK(!first_person_legs_wanted(MATE_UNIT), "a watched mate's body is drawn about the camera");
	CASE("off")
	{
		setting = FALSE;
		changes++;
		CHECK(!first_person_legs_wanted(OWN_UNIT), "legs drawn with the setting off");
	}
	CASE("dead")
	{
		objects[0].object.damage_flags = FLAG(_object_dead_bit);
		CHECK(!first_person_legs_wanted(OWN_UNIT), "a dead body's legs drawn");
	}
	CASE("hidden")
	{
		objects[0].object.flags = FLAG(_object_invisible_bit);
		CHECK(!first_person_legs_wanted(OWN_UNIT), "a hidden body's legs drawn");
	}
	return 0;
}
