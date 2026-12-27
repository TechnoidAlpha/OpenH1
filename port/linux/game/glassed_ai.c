/*
GLASSED_AI.C

The level's own AI in a Glassed game (glassed_ai.h): the Covenant's squads
the gametype's COVENANT puts on the island, on by default, and a test on
one machine. A campaign level played as a multiplayer map has no AI:
game.c's gate keeps ai_update (the host) and network_actors_drive (a
client) off in the Royale map mode (royale_map.c). Here that gate,
royale_map_ai_off, opens for a Glassed game whose Covenant or test is on,
and only then. The level's scripts and its own placement (ai_place) stay
off in every game.

The Covenant (the gametype's COVENANT, glassed_left_out's Covenant flag
clear): every machine reads the gametype at the new map, so every machine
opens the gate and puts each player on team 10 + slot (below) alike, with
one line. At the drop (INSERTION's first tick) the host draws three, four
or five of the island file's [[covenant]] squads (more in a game of more
than 8 players: glassed_ai_squads_wanted) by the match's seed on a seed of
their own (glassed_ai_squads_draw), and places each as the test places its
encounter (below), each with its actors' lines. Every machine logs each
unit each match second (a client finds them as they reach it: bipeds no
player has on the Covenant's team), and counts them at second 60 and at
RESULTS; the host tells each unit's death, each player's death and each
hit as the test does. Bots fight the units (bots.c, glassed_ai_covenant_units).
The Covenant's sight (the host's, each second): a squad whose guard has a
player on the ground within 20 in its clear sight (no wall, rock or scenery
between their eyes), in front of it, not in active camouflage and not yet
acknowledged, is told of that player as b30's
scripts tell an encounter: an actor took a player keeping still in plain
view as unseen and never fired.
The fire (the host's, glassed_ai_fire): the glassing beam burns the squads
and the Marines behind its front as it burns players, and the boss much more
slowly (glassed_ai_fire_share), awake or asleep, each once a second on a tick
of its own, and each death by it is told.

The boss (the island file's [[boss]], with the Covenant on): the host
places its encounter (b30's two Hunters at the valley lid) after the squads
and the Marines, on the Covenant's team, and follows its units as the
boss's (all of them, or it is no boss: they stay as a squad). Each tick it notes each one's death (its match tick, and the
player whose hit came last, within half a second of it); when every one is
dead it places, once, one item of Glassed's loot of the file's prize tier
at the last one's body (royale_loot_place_prize), loot as any other from
then on, and puts one line in the feed on each local player's screen, "<the
killer> KILLED THE HUNTERS" or "The Hunters died" (no player's hit: a fall,
the AI). When the fire's hit ends the last of them, whoever hurt it before,
there is no killer and no prize, and the line is "THE FIRE TOOK THE HUNTERS".
The prize is marked on every machine's map while it lies there
(glassed_ai_prize_place), and a second after it lands "THE HUNTERS' PRIZE IS
ON THE GROUND" goes to each local player, if it still lies there. Once taken
it is marked no more, dropped again or not: the host's taking is in its
state.
The host's state carries the units, their deaths, the killer and the prize
(royale.c), so a client shows the same line (a fall with neither killer nor
prize is the fire's: glassed_ai_boss_fire_took) and logs the same deaths.
Every machine tells the prize seen and
taken. HALO_GLASSED_BOSS_TEST=<slot>:<second> has the host stand that player
beside the boss a second before, deal each living unit of it a killing hit
as that player's (the damage path, not a delete) at the second, retried for
two seconds, and stand the player on the prize three seconds after.

The Marines (the gametype's MARINES, glassed_left_out's Marines flag clear,
with the Covenant on): every machine reads it at the new map. The host's
draw then takes the squad the island file's [[marines]] fight first, and
after the squads places the Marines on the Marines' team (2), taking the
two groups' middle from their units. Who is whose enemy
(glassed_ai_team_is_enemy, game_allegiance.c): the Marines and the Covenant
not until their fight starts, two seconds into the drop
(at once if the drop is over), for the rest of the match. The fight is held
until a player is near: on the ground (not aboard a Pelican or falling, not
in the gulag or watching), within the file's start_radius of that middle,
and a person (with no people at all in the match, a bot counts). It is real
then and for ten seconds after the last one leaves. While held, no AI's hit
hurts a unit of either group, its own side's neither, and no Marine's hurts
another AI: the shots and the grenades are real and nobody falls to them.
Players' hits, the AI's on players, the fire and the fall are never held.
After five seconds with no hit either way, with both sides alive, each side
is told of the other again. The Marines and a player (either way round) not until that player
has hurt a Marine (the host reads the Marines' attackers each tick), for
the rest of the match. Each change refreshes every actor's knowledge of its
enemies (ai_update_team_status), and the host tells the Marines of the
other side at the start, and of each player they turn on, as b30's scripts
tell an encounter (an actor does not notice by itself a unit in its sight
that turns enemy). The host's fight and turned bits ride in Royale's
network state (royale.c), so every machine answers alike. A hit by either
side's AI on the other's does the file's ai_damage of its damage (none while
held), and a Marine's stray hit on what is not its enemy (a player it has not turned on,
in the line of its fire) none (glassed_ai_damage, damage.c, the host's).
Bots fight a Marine only once the Marines have turned on that bot. Lines: the placement and the middle,
the start, each change between held and real (and every ten seconds while
held, the nearest person and bot), each side told again, each player
turned on, each second's hits between the sides, the second the last of
either group died and the players near; a client the host's changes.
HALO_GLASSED_MARINES_TEST=off leaves them out with no line (on every machine
of a run); <slot>:<watch>:<step>[:<provoke>] (match seconds) has the host
stand that player outside the start radius, looking on, from watch, inside
it at step, and beside the nearest Marine a second before provoke, when the
player's own machine hits that Marine with its weapon's damage (a client's
hit reported to the host as any).

Tests (a network test's run alone: royale_test_setting, read at the new
map in a Glassed game only, so a Royale game reads neither):
HALO_GLASSED_AI_TEST=off keeps the AI off whatever the gametype says, with
no line (a run with it logs as a Glassed game did before the Covenant; on
every machine of a run, or their teams differ).
HALO_GLASSED_AI_TEST=none|<encounter>[:<delay>] turns the test on in place
of the Covenant (none: the gate opens and nothing is placed);
HALO_GLASSED_AI_KILL=<seconds> has the host kill one placed unit that many
seconds after the placement (below). A value glassed_ai_rules.c refuses
logs one line and leaves the test off. The test is one machine's: a client
of a distributed game refuses its own switch, and so does a host with
another machine in its game, each with one line, and plays as the gametype
says (glassed_ai.h).
HALO_GLASSED_SIGHT_TEST=<slot>:<second>:open|cover (with the Covenant on):
from that match second, for 30 seconds, the host stands that player 10
units from the first guard of the drawn squads that has such a spot on the
ground, in its plain view (open) or seen by no guard within 30 (cover), and
logs each second the line between them, the guard's combat status, its prop
of the player, and the Covenant's hits on the player, then their sum.

With an encounter named, the host places it once, <delay> seconds after
PLAY begins, as a script's ai_place would (encounter_create, which needs
only the AI initialized for the map, as it is with ai_place off), on the
Covenant's team (3) and only if it is on the loaded BSP. Its actors are
found in the actor array by their encounter, at most
GLASSED_AI_MAXIMUM_TRACKED units, and only those units are followed. A
client places nothing.

The players' teams: a free-for-all puts each player on their slot
(game_engine.c), so the player in slot 3 would be the Covenant's ally.
While the AI is on, game_engine.c takes each player's team from here
instead: 10 + slot (glassed_ai_rules.h), past the allegiance table's ten
teams, where a team is every other's enemy and its own friend, so each
player is still every other player's enemy, and every AI's. The gametype
and the test's switch are read at the new map, before the players are added and before
any of their units exists, so a unit takes the team when it is made and no
actor's knowledge of a team is left stale. Slots 118 and up (a game of
more than 118 players at once) keep their slot's team, told once.

The test's log, each line starting "glassed ai: ": the test at the new
map; the placement (encounter, BSP, team before and after, the difficulty that sets
the count, the count, the match and game ticks), each living player's place
and distance to the encounter's first starting location, and each actor
with its unit's tag; then each second each followed unit (place, body and
shield, team, and its actor's active, dormant, combat status and action),
their sum, and each player one of them hit in the second just gone; each
unit's death once, on its tick; each player's death once, with the object
that did the most damage and the last hit, and whether each is a placed
unit; the count alive and dead when RESULTS starts. With none, the
number of actors each second from PLAY's start, so a match with the gate
open and nothing placed shows it made none. Every line comes from the
game's ticks and state, nothing from a clock, so two runs of one seed log
the same.

The test kill: no bot shoots the test's AI (bots fight the Covenant's
units alone), so a death of one needs a push. From HALO_GLASSED_AI_KILL seconds after the placement,
once a second, the host calls unit_kill (as the gulag does) on the first
living followed unit whose actor is awake, until one is; unit_kill only
marks it, and the death comes in its object's damage update. The kill is
logged with the actor's state and the weapon held; a second later, whether
the body is still there and where the weapon is and who holds it; two
seconds after, once, if the unit has still not died. None holds a Royale
lane's own prefix, so the lines the Royale logs are compared by stay as
they are.
*/

#include "cseries.h"
#include "ai/ai.h"
#include "ai/ai_script.h"
#include "ai/actors.h"
#include "ai/ai_scenario_definitions.h"
#include "ai/encounters.h"
#include "ai/props.h"
#include "game/game.h"
#include "game/game_allegiance.h"
#include "game/game_engine.h"
#include "game/players.h"
#include "interface/hud_messaging.h"
#include "items/projectile_definitions.h"
#include "items/weapons.h"
#include "items/weapon_definitions.h"
#include "math/real_math.h"
#include "memory/data.h"
#include "networking/network_game_globals.h"
#include "networking/network_server_manager.h"
#include "objects/damage.h"
#include "objects/objects.h"
#include "physics/collisions.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "tag_files/tag_files.h"
#include "tag_files/tag_groups.h"
#include "text/unicode.h"
#include "units/units.h"
#include "bots.h"
#include "royale.h"
#include "royale_beam.h"
#include "royale_map.h"
#include "glassed_ai_rules.h"
#include "glassed_ai.h"
#include "glassed_events.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* (network_test.c) the run is a network test's */
boolean network_test_hooks(void);

void platform_log(char const *format, ...);
/* port/linux/game/network_damage.c's */
void network_damage_deal_as_report(struct damage_data *damage, long object_index);

/* the most of a refused value a log line shows */
#define GLASSED_AI_SHOWN_MAXIMUM 40
/* the units of the placed encounters followed */
#define GLASSED_AI_MAXIMUM_TRACKED 64
/* the match second every machine counts its Covenant's units at */
#define GLASSED_AI_COUNT_SECOND 60
/* the boss's units the host follows and sends (b30's Hunters: two) */
#define GLASSED_AI_BOSS_UNITS 2
/* the boss's part of the host's state: its fall (and its prize once
taken), the killer's slot + 1, the prize, and each unit and its death's match
tick (4 bytes each) */
#define GLASSED_AI_BOSS_STATE_BYTES (2 + 4 + GLASSED_AI_BOSS_UNITS * 8)
/* the bits of the first of those bytes: the boss has fallen; its prize has
been taken (only of a fall that left one) */
#define GLASSED_AI_BOSS_STATE_FELL 1
#define GLASSED_AI_BOSS_STATE_TAKEN 2
/* the seed the prize is drawn from, with the match's ('boss') */
#define GLASSED_AI_BOSS_PRIZE_SEED 0x626f7373UL
/* (the boss test) how far from the boss the player is stood, and how much
its killing hit is multiplied */
#define GLASSED_AI_BOSS_TEST_DISTANCE 4.0f
#define GLASSED_AI_BOSS_TEST_MULTIPLIER 1000.0f
/* how often (match seconds) the host tells how near the boss the players are */
#define GLASSED_AI_BOSS_NEAR_SECONDS 30
/* how often (seconds) the host tells the nearest person and bot while the
Marines' fight is held */
#define GLASSED_AI_WAIT_TOLD_SECONDS 10
/* (the Marines' test) how far outside the start radius the watcher stands,
and how far inside it the step is */
#define GLASSED_AI_TEST_WATCH_OUTSIDE 12.0f
#define GLASSED_AI_TEST_STEP_INSIDE 5.0f
/* (the sight test) how far from its guard the player stands, how long it is
held there, how near a guard may be to be checked for a covered spot, and
how high above its feet an eye is taken for a spot with no unit on it */
#define GLASSED_AI_SIGHT_TEST_DISTANCE 10.0f
#define GLASSED_AI_SIGHT_TEST_SECONDS 30
#define GLASSED_AI_SIGHT_TEST_NEAR 30.0f
#define GLASSED_AI_EYE_HEIGHT 0.6f

static struct
{
	/* the AI's gate open: the gametype's Covenant, or the test's switch
	taken at the new map */
	boolean on;
	/* (every machine's) the gametype's Covenant: the squads drawn and
	placed (the host's, at the drop), the match second last logged, the
	count at second 60 logged, and each followed unit's end shown by its
	second's line */
	boolean covenant;
	boolean squads_drawn;
	long last_second;
	boolean counted;
	boolean tracked_shown[GLASSED_AI_MAXIMUM_TRACKED];
	struct glassed_ai_test test;
	/* seconds from the placement to the test kill, 0 for none */
	long kill_seconds;
	/* the placement tried (once), and made (actors created) */
	boolean tried;
	boolean placed;
	long placed_time;
	long encounter_index;
	boolean results_logged;
	/* the placed encounter's units (datum indices, so a reused index is
	not taken for one), their death or loss logged */
	short tracked_count;
	long tracked_unit[GLASSED_AI_MAXIMUM_TRACKED];
	boolean tracked_ended[GLASSED_AI_MAXIMUM_TRACKED];
	/* (the host's) the fire's hit ended it */
	boolean tracked_fire[GLASSED_AI_MAXIMUM_TRACKED];
	/* the test kill: made (on kill_time), the unit and the weapon it held,
	the wait for an awake unit told, the late death told */
	boolean killed;
	long kill_time;
	long kill_unit;
	long kill_weapon;
	boolean kill_wait_told;
	boolean kill_late_told;
	/* a slot past the test's teams told */
	boolean team_slots_told;
	/* each player's living unit, by slot, until its death is logged */
	long player_unit[ROYALE_MAXIMUM_PLAYERS];
	/* each followed unit's group (_glassed_ai_group_*) */
	char tracked_group[GLASSED_AI_MAXIMUM_TRACKED];
	/* (the host's) a Marine's hits read once after its death: the killing
	hit turns them, a hit on the body after it does not */
	boolean tracked_body_read[GLASSED_AI_MAXIMUM_TRACKED];
	/* (every machine's) the gametype's Marines, with its Covenant: their
	fight with the squad they fight started, and each player's slot they
	have turned on (the host's, which a client takes from its state) */
	boolean marines;
	boolean fight;
	unsigned char provoked[GLASSED_AI_PROVOKED_BYTES];
	/* (a client's) the host's last state of them, taken once its whole
	state is */
	boolean state_read;
	boolean state_fight;
	unsigned char state_provoked[GLASSED_AI_PROVOKED_BYTES];
	/* (the host's) the island file's Marines, placed, the two groups' middle
	at the placement, the fight's second, its end told, the last held line */
	struct royale_glassed_marines const *marines_config;
	boolean marines_placed;
	/* the Marines' encounter and the squad's they fight (scenario indexes) */
	long marines_encounter;
	long fought_encounter;
	real_point3d middle;
	long fight_second;
	boolean fight_end_told;
	long wait_told_second;
	/* (the host's) the last tick a player was near the fight (NONE: none
	yet), whether it was real at the last tick, and the last tick the sides
	hit each other or were told again */
	long near_time;
	boolean fight_real;
	long hit_time;
	/* (the host's) the hits between the two sides in the second just gone:
	the Marines' on the Covenant, then the Covenant's on the Marines */
	long side_hits[2];
	real side_damage[2];
	/* the Marines' test (HALO_GLASSED_MARINES_TEST), its steps done */
	boolean marines_test_on;
	struct glassed_ai_marines_test marines_test;
	boolean test_watch_told;
	boolean test_stepped;
	boolean test_provoked;
	/* the sight test (HALO_GLASSED_SIGHT_TEST): its guard and spot, found
	once, its hits on the player counted, its end told */
	boolean sight_test_on;
	struct glassed_ai_sight_test sight_test;
	boolean sight_spot_tried;
	long sight_guard;
	real_point3d sight_spot;
	long sight_hits;
	boolean sight_done;
	/* the boss (every machine's: a client's from the host's state): its
	units, each one's last place and death (match tick, NONE while it
	lives), its fall (the feed's line shown), the killer (a slot, NONE for
	none), whether the fire took the last of it (then no killer and no
	prize), the prize (the object, NONE for none; where it was placed; seen
	and taken told), and a unit's walk into a blocked box told */
	struct royale_glassed_boss const *boss_config;
	short boss_count;
	long boss_unit[GLASSED_AI_BOSS_UNITS];
	real_point3d boss_point[GLASSED_AI_BOSS_UNITS];
	long boss_death[GLASSED_AI_BOSS_UNITS];
	boolean boss_in_box[GLASSED_AI_BOSS_UNITS];
	boolean boss_down;
	long boss_killer;
	boolean boss_fire;
	boolean prize_placed;
	long prize;
	real_point3d prize_point;
	boolean prize_seen;
	boolean prize_taken;
	/* (a client's) the host's word that the prize has been taken */
	boolean host_prize_taken;
	/* (every machine's) the tick this machine first had the prize's number,
	for its line (NONE: no line to come), the line told, and the mark's on
	and off told */
	long prize_since;
	boolean prize_line_told;
	boolean mark_on_told;
	boolean mark_off_told;
	/* (a client's) the host's last state of it, and a state of it taken
	before (none yet: the next is this machine's first) */
	boolean state_boss_down;
	boolean state_boss_taken;
	long state_boss_killer;
	long state_prize;
	boolean state_prize_taken;
	long state_boss_unit[GLASSED_AI_BOSS_UNITS];
	long state_boss_death[GLASSED_AI_BOSS_UNITS];
	/* the boss test (HALO_GLASSED_BOSS_TEST) */
	boolean boss_test_on;
	struct glassed_ai_boss_test boss_test;
} glassed_ai;

static void glassed_ai_boss_place(void);
static void glassed_ai_boss_death(long unit_index, struct unit_datum *unit, boolean fire);
static short glassed_ai_boss_index(long unit_index);

static void glassed_ai_clear(
	void)
{
	short slot;

	csmemset(&glassed_ai, 0, sizeof(glassed_ai));
	glassed_ai.last_second = NONE;
	glassed_ai.kill_unit = NONE;
	glassed_ai.kill_weapon = NONE;
	glassed_ai.fight_second = NONE;
	glassed_ai.wait_told_second = NONE;
	glassed_ai.near_time = NONE;
	glassed_ai.marines_encounter = NONE;
	glassed_ai.fought_encounter = NONE;
	glassed_ai.sight_guard = NONE;
	for (slot = 0; slot < ROYALE_MAXIMUM_PLAYERS; slot++)
		glassed_ai.player_unit[slot] = NONE;
	glassed_ai.boss_killer = NONE;
	glassed_ai.prize = NONE;
	glassed_ai.prize_since = NONE;
	for (slot = 0; slot < GLASSED_AI_BOSS_UNITS; slot++)
	{
		glassed_ai.boss_unit[slot] = NONE;
		glassed_ai.boss_death[slot] = NONE;
	}
}

/* a refused value as a log line shows it: letters, digits, _ and : as they
are, anything else as ?, so no line can hold another lane's prefix; TRUE
when it was cut short */
static boolean glassed_ai_shown(
	char const *value,
	char *shown)
{
	short length;

	for (length = 0; value[length] && length < GLASSED_AI_SHOWN_MAXIMUM; length++)
	{
		char character = value[length];

		shown[length] = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
			(character >= '0' && character <= '9') || character == '_' || character == ':' ? character : '?';
	}
	shown[length] = 0;
	return value[length] != 0;
}

static long glassed_ai_absolute(
	long datum_index)
{
	return datum_index == NONE ? NONE : (long)DATUM_INDEX_TO_ABSOLUTE_INDEX(datum_index);
}

/* a followed unit, while it is still a biped: NULL once its index names
something else */
static struct unit_datum *glassed_ai_tracked_unit(
	short tracked)
{
	return (struct unit_datum *)object_try_and_get_and_verify_type(glassed_ai.tracked_unit[tracked],
		_object_mask_biped);
}

/* the object one of the followed units (whole handles, salt and all: an
object made later in a followed unit's freed slot is not one) */
static boolean glassed_ai_is_tracked(
	long object_index)
{
	short tracked;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		if (glassed_ai.tracked_unit[tracked] == object_index)
			return TRUE;
	}
	return FALSE;
}

/* the object one of the followed Marines */
static boolean glassed_ai_is_marine(
	long object_index)
{
	short tracked;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		if (glassed_ai.tracked_unit[tracked] == object_index)
			return glassed_ai.tracked_group[tracked] == _glassed_ai_group_marines;
	}
	return FALSE;
}

short glassed_ai_unit_group(
	long object_index)
{
	short tracked;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		if (glassed_ai.tracked_unit[tracked] == object_index)
			return glassed_ai.tracked_group[tracked];
	}
	return NONE;
}

/* a player's unit, if it lives */
static struct unit_datum *glassed_ai_living_player_unit(
	struct player_datum const *player)
{
	struct unit_datum *unit = player->unit_index != NONE ? unit_try_and_get(player->unit_index) : NULL;

	return unit && !TEST_FLAG(unit->object.damage_flags, _object_dead_bit) ? unit : NULL;
}

/* the nearest living player's distance to the point, -1 for none */
static real glassed_ai_nearest_player(
	real_point3d const *point)
{
	struct data_iterator iterator;
	struct player_datum *player;
	real nearest = -1.0f;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		real_point3d origin;
		real distance;

		if (!glassed_ai_living_player_unit(player))
			continue;
		object_get_origin(player->unit_index, &origin);
		distance = distance3d(&origin, point);
		if (nearest < 0.0f || distance < nearest)
			nearest = distance;
	}
	return nearest;
}

/* the encounter's first starting location (its first squad that has one) */
static boolean glassed_ai_encounter_point(
	struct encounter_definition *encounter,
	real_point3d *point)
{
	short squad_index;

	for (squad_index = 0; squad_index < encounter->squads.count; squad_index++)
	{
		struct squad_definition *squad = TAG_BLOCK_GET_ELEMENT(&encounter->squads, squad_index,
			struct squad_definition);

		if (squad->starting_locations.count > 0)
		{
			*point = TAG_BLOCK_GET_ELEMENT(&squad->starting_locations, 0, struct actor_starting_location)->position;
			return TRUE;
		}
	}
	return FALSE;
}

/* (the host's) an encounter placed by name as a script's ai_place would
(encounter_create) on a team (the Covenant's, or the Marines'), if it is on
the loaded BSP, and its actors' units followed (up to
GLASSED_AI_MAXIMUM_TRACKED in all) in a group: its index, or NONE when it
placed none (told). Its team before, the count of its actors and their
encounter index (a datum index) returned */
static long glassed_ai_create(
	char const *name,
	short team,
	char group,
	short *team_before,
	short *count,
	long *actors_encounter_index)
{
	struct scenario *scenario = global_scenario_get();
	long index = encounter_get_by_name(name);
	struct encounter_definition *encounter;
	struct encounter_datum *datum;
	struct data_iterator iterator;
	struct actor_datum *actor;

	*count = 0;
	*actors_encounter_index = NONE;
	if (index == NONE)
	{
		platform_log("glassed ai: encounter %s not found at match tick %ld: nothing placed", name, royale_match_time());
		return NONE;
	}
	encounter = TAG_BLOCK_GET_ELEMENT(&scenario->ai_encounters, index, struct encounter_definition);
	if (encounter->runtime_structure_bsp_reference_index != NONE &&
		encounter->runtime_structure_bsp_reference_index != global_structure_bsp_index)
	{
		platform_log("glassed ai: encounter %ld %s is on bsp %d, bsp %d is loaded: nothing placed", index,
			encounter->name, (int)encounter->runtime_structure_bsp_reference_index, (int)global_structure_bsp_index);
		return NONE;
	}
	datum = encounter_get(index);
	*team_before = datum->team_index;
	datum->team_index = team;
	encounter_create(index, NONE, NONE);
	data_iterator_new(&iterator, actor_data);
	while ((actor = (struct actor_datum *)data_iterator_next(&iterator)) != NULL)
	{
		if (actor->meta.encounter_index == NONE || glassed_ai_absolute(actor->meta.encounter_index) != index)
			continue;
		if (*actors_encounter_index == NONE)
			*actors_encounter_index = actor->meta.encounter_index;
		(*count)++;
		if (actor->meta.unit_index != NONE && glassed_ai.tracked_count < GLASSED_AI_MAXIMUM_TRACKED)
		{
			glassed_ai.tracked_group[glassed_ai.tracked_count] = group;
			glassed_ai.tracked_unit[glassed_ai.tracked_count++] = actor->meta.unit_index;
		}
	}
	if (*count == 0)
	{
		platform_log("glassed ai: encounter %ld %s created no actors at match tick %ld (difficulty %d)", index,
			encounter->name, royale_match_time(), (int)game_difficulty_level_get());
		return NONE;
	}
	return index;
}

/* each actor of a placed encounter, with its unit's place, team and tag */
static void glassed_ai_log_actors(
	long index)
{
	struct data_iterator iterator;
	struct actor_datum *actor;

	data_iterator_new(&iterator, actor_data);
	while ((actor = (struct actor_datum *)data_iterator_next(&iterator)) != NULL)
	{
		real_point3d origin = { 0.0f, 0.0f, 0.0f };
		struct unit_datum *unit;

		if (actor->meta.encounter_index == NONE || glassed_ai_absolute(actor->meta.encounter_index) != index)
			continue;
		unit = actor->meta.unit_index != NONE ? unit_try_and_get(actor->meta.unit_index) : NULL;
		if (unit)
			object_get_origin(actor->meta.unit_index, &origin);
		platform_log("glassed ai: actor %ld unit %ld type %d team %d (unit team %d) squad %d at (%.2f %.2f %.2f), %s",
			glassed_ai_absolute(iterator.datum_index), glassed_ai_absolute(actor->meta.unit_index),
			(int)actor->meta.type, (int)actor->meta.team_index, unit ? (int)unit->object.owner_team_index : -1,
			(int)actor->meta.squad_index, origin.x, origin.y, origin.z,
			unit ? tag_get_name(unit->definition_index) : "(no unit)");
	}
}

/* the host's placement of the test's encounter (glassed_ai_create), and its
actors found and logged */
static void glassed_ai_place(
	void)
{
	struct scenario *scenario = global_scenario_get();
	struct encounter_definition *encounter;
	struct data_iterator iterator;
	struct player_datum *player;
	real_point3d point = { 0.0f, 0.0f, 0.0f };
	boolean located;
	short team_before;
	long actors_encounter_index;
	short count;
	long index = glassed_ai_create(glassed_ai.test.encounter, GLASSED_AI_TEAM_COVENANT, _glassed_ai_group_squad,
		&team_before, &count, &actors_encounter_index);

	if (index == NONE)
		return;
	encounter = TAG_BLOCK_GET_ELEMENT(&scenario->ai_encounters, index, struct encounter_definition);
	glassed_ai.placed = TRUE;
	glassed_ai.placed_time = royale_match_time();
	glassed_ai.encounter_index = index;
	located = glassed_ai_encounter_point(encounter, &point);
	platform_log("glassed ai: placed encounter %ld %s, bsp %d, team %d then %d, difficulty %d, %d actors (%d units"
		" followed), at match tick %ld game tick %ld; the nearest living player %.1f from its first starting location"
		" (%.1f %.1f %.1f); the actors' encounter index 0x%lx, absolute %ld", index, encounter->name,
		(int)encounter->runtime_structure_bsp_reference_index, (int)team_before, (int)encounter_get(index)->team_index,
		(int)game_difficulty_level_get(), (int)count, (int)glassed_ai.tracked_count, royale_match_time(),
		(long)game_time_get(), located ? glassed_ai_nearest_player(&point) : -1.0f, point.x, point.y, point.z,
		(unsigned long)actors_encounter_index, glassed_ai_absolute(actors_encounter_index));
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		struct unit_datum *unit = glassed_ai_living_player_unit(player);
		real_point3d origin;

		if (!unit)
			continue;
		object_get_origin(player->unit_index, &origin);
		platform_log("glassed ai: player %ld team %ld (unit team %d) at (%.2f %.2f %.2f), %.1f from the encounter's"
			" point", glassed_ai_absolute(iterator.datum_index), player->team_index, (int)unit->object.owner_team_index,
			origin.x, origin.y, origin.z, located ? distance3d(&origin, &point) : -1.0f);
	}
	glassed_ai_log_actors(index);
}

/* (the host's, each tick) the fire over the followed units, as over players:
each behind the front is hit once a second, on a tick of its own, with a
second's damage, the boss's units with their share of it. So a unit is not
made to flinch thirty times a second, and a front that passes them all at once
ends three of them in a tick at the most, never a whole squad's deaths and
drops together */
static void glassed_ai_fire(
	void)
{
	long time = royale_match_time();
	short tracked;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		if ((time + tracked) % TICKS_PER_SECOND != 0 || glassed_ai.tracked_ended[tracked])
			continue;
		if (royale_beam_burn_unit(glassed_ai.tracked_unit[tracked],
			glassed_ai_fire_share(glassed_ai_boss_index(glassed_ai.tracked_unit[tracked]) != NONE)))
		{
			glassed_ai.tracked_fire[tracked] = TRUE;
			platform_log("glassed ai: t%ld the fire took unit %ld", time,
				glassed_ai_absolute(glassed_ai.tracked_unit[tracked]));
		}
	}
}

/* each followed unit's death, or its loss as a biped, once, on its tick */
static void glassed_ai_deaths(
	void)
{
	short tracked;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit;
		short attacker;
		short most = NONE;

		if (glassed_ai.tracked_ended[tracked])
			continue;
		unit = glassed_ai_tracked_unit(tracked);
		if (!unit)
		{
			glassed_ai.tracked_ended[tracked] = TRUE;
			platform_log("glassed ai: unit %ld no longer a biped at match tick %ld",
				glassed_ai_absolute(glassed_ai.tracked_unit[tracked]), royale_match_time());
			glassed_ai_boss_death(glassed_ai.tracked_unit[tracked], NULL, glassed_ai.tracked_fire[tracked]);
			continue;
		}
		if (!TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
			continue;
		glassed_ai.tracked_ended[tracked] = TRUE;
		glassed_ai_boss_death(glassed_ai.tracked_unit[tracked], unit, glassed_ai.tracked_fire[tracked]);
		for (attacker = 0; attacker < MAXIMUM_ATTACKERS_PER_UNIT; attacker++)
		{
			if (unit->unit.attackers[attacker].damage_inflicted > 0.0f && (most == NONE ||
				unit->unit.attackers[attacker].damage_inflicted > unit->unit.attackers[most].damage_inflicted))
			{
				most = attacker;
			}
		}
		platform_log("glassed ai: unit %ld died at match tick %ld game tick %ld, most damage by object %ld player %ld"
			" (%.2f)", glassed_ai_absolute(glassed_ai.tracked_unit[tracked]), royale_match_time(),
			(long)game_time_get(), most == NONE ? NONE : glassed_ai_absolute(unit->unit.attackers[most].object_index),
			most == NONE ? NONE : glassed_ai_absolute(unit->unit.attackers[most].player_index),
			most == NONE ? 0.0f : unit->unit.attackers[most].damage_inflicted);
	}
}

/* from the placement, each player's death once, on its tick or the next:
the object that did that unit the most damage and the one that hit it last,
each told as a placed unit or not. Royale's own line of a death to no
player says "to slot -1" and cannot name the unit. */
static void glassed_ai_player_deaths(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	short slot;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		long index = glassed_ai_absolute(iterator.datum_index);

		if (index >= 0 && index < ROYALE_MAXIMUM_PLAYERS && glassed_ai_living_player_unit(player))
			glassed_ai.player_unit[index] = player->unit_index;
	}
	for (slot = 0; slot < ROYALE_MAXIMUM_PLAYERS; slot++)
	{
		struct unit_datum *unit;
		short attacker;
		short most = NONE;
		short last = NONE;

		if (glassed_ai.player_unit[slot] == NONE)
			continue;
		unit = (struct unit_datum *)object_try_and_get_and_verify_type(glassed_ai.player_unit[slot],
			_object_mask_biped);
		if (unit && !TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
			continue;
		glassed_ai.player_unit[slot] = NONE;
		if (!unit)
			continue;
		for (attacker = 0; attacker < MAXIMUM_ATTACKERS_PER_UNIT; attacker++)
		{
			struct unit_attacker const *hit = &unit->unit.attackers[attacker];

			if (hit->object_index == NONE || hit->damage_inflicted <= 0.0f)
				continue;
			if (most == NONE || hit->damage_inflicted > unit->unit.attackers[most].damage_inflicted)
				most = attacker;
			if (last == NONE || hit->game_time_stamp > unit->unit.attackers[last].game_time_stamp)
				last = attacker;
		}
		platform_log("glassed ai: t%ld player %d team %d died: most damage by object %ld (%s, %.2f), last hit by"
			" object %ld (%s)", royale_match_time(), (int)slot, (int)unit->object.owner_team_index,
			most == NONE ? NONE : glassed_ai_absolute(unit->unit.attackers[most].object_index),
			most == NONE ? "none" : glassed_ai_is_tracked(unit->unit.attackers[most].object_index) ? "a placed unit" :
				"not a placed unit", most == NONE ? 0.0f : unit->unit.attackers[most].damage_inflicted,
			last == NONE ? NONE : glassed_ai_absolute(unit->unit.attackers[last].object_index),
			last == NONE ? "none" : glassed_ai_is_tracked(unit->unit.attackers[last].object_index) ? "a placed unit" :
				"not a placed unit");
	}
}

/* each player a followed unit hit in the second just gone */
static void glassed_ai_hits(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	long now = game_time_get();

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		struct unit_datum *target = player->unit_index != NONE ? unit_try_and_get(player->unit_index) : NULL;
		short attacker;

		if (!target)
			continue;
		for (attacker = 0; attacker < MAXIMUM_ATTACKERS_PER_UNIT; attacker++)
		{
			struct unit_attacker const *hit = &target->unit.attackers[attacker];

			if (hit->object_index == NONE || hit->damage_inflicted <= 0.0f ||
				now - (long)hit->game_time_stamp >= TICKS_PER_SECOND || !glassed_ai_is_tracked(hit->object_index))
			{
				continue;
			}
			if (glassed_ai_is_marine(hit->object_index))
			{
				platform_log("glassed ai: t%ld player %ld team %ld hit by Marine unit %ld (%.2f so far), h%.2f/%.2f; the"
					" Marines %s turned on this player", royale_match_time(), glassed_ai_absolute(iterator.datum_index),
					player->team_index, glassed_ai_absolute(hit->object_index), hit->damage_inflicted,
					target->object.body_vitality, target->object.shield_vitality,
					glassed_ai_provoked(glassed_ai.provoked, glassed_ai_absolute(iterator.datum_index)) ? "have" : "have NOT");
				continue;
			}
			platform_log("glassed ai: t%ld player %ld team %ld hit by unit %ld (%.2f so far), h%.2f/%.2f",
				royale_match_time(), glassed_ai_absolute(iterator.datum_index), player->team_index,
				glassed_ai_absolute(hit->object_index), hit->damage_inflicted, target->object.body_vitality,
				target->object.shield_vitality);
		}
	}
}

/* once a second from the placement: each living followed unit, the sum,
and each player a followed unit hit in the second just gone */
static void glassed_ai_second(
	void)
{
	short tracked;
	short alive = 0;
	real nearest = -1.0f;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit;
		struct actor_datum *actor;
		real_point3d origin;
		real distance;

		if (glassed_ai.tracked_ended[tracked] || (unit = glassed_ai_tracked_unit(tracked)) == NULL)
			continue;
		alive++;
		object_get_origin(glassed_ai.tracked_unit[tracked], &origin);
		distance = glassed_ai_nearest_player(&origin);
		if (distance >= 0.0f && (nearest < 0.0f || distance < nearest))
			nearest = distance;
		actor = unit->unit.actor_index != NONE ? actor_try_and_get(unit->unit.actor_index) : NULL;
		if (actor)
		{
			platform_log("glassed ai: t%ld unit %ld (%.2f %.2f %.2f) h%.2f/%.2f team %d | actor %ld active %d dormant %d"
				" combat %d action %d", royale_match_time(), glassed_ai_absolute(glassed_ai.tracked_unit[tracked]),
				origin.x, origin.y, origin.z, unit->object.body_vitality, unit->object.shield_vitality,
				(int)unit->object.owner_team_index, glassed_ai_absolute(unit->unit.actor_index), (int)actor->meta.active,
				(int)actor->meta.dormant, (int)actor->state.combat_status, (int)actor->state.action);
		}
		else
		{
			platform_log("glassed ai: t%ld unit %ld (%.2f %.2f %.2f) h%.2f/%.2f team %d | no actor", royale_match_time(),
				glassed_ai_absolute(glassed_ai.tracked_unit[tracked]), origin.x, origin.y, origin.z,
				unit->object.body_vitality, unit->object.shield_vitality, (int)unit->object.owner_team_index);
		}
	}
	platform_log("glassed ai: t%ld %d alive %d dead, the nearest living player %.1f from a living unit",
		royale_match_time(), (int)alive, (int)(glassed_ai.tracked_count - alive), nearest);
	glassed_ai_hits();
}

/* the test kill, tried once a second from its time: the first living
followed unit whose actor is awake */
static void glassed_ai_kill(
	void)
{
	short tracked;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit;
		struct actor_datum *actor;
		short weapon_slot;

		if (glassed_ai.tracked_ended[tracked] || (unit = glassed_ai_tracked_unit(tracked)) == NULL ||
			TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
		{
			continue;
		}
		actor = unit->unit.actor_index != NONE ? actor_try_and_get(unit->unit.actor_index) : NULL;
		if (!actor || actor->meta.dormant)
			continue;
		weapon_slot = unit->unit.current_weapon_index;
		glassed_ai.killed = TRUE;
		glassed_ai.kill_time = royale_match_time();
		glassed_ai.kill_unit = glassed_ai.tracked_unit[tracked];
		glassed_ai.kill_weapon = weapon_slot >= 0 && weapon_slot < MAXIMUM_WEAPONS_PER_UNIT ?
			unit->unit.weapon_object_indices[weapon_slot] : NONE;
		platform_log("glassed ai: test kill of unit %ld at match tick %ld: h%.2f/%.2f, actor %ld active %d dormant %d"
			" combat %d action %d, weapon %ld %s", glassed_ai_absolute(glassed_ai.kill_unit), glassed_ai.kill_time,
			unit->object.body_vitality, unit->object.shield_vitality, glassed_ai_absolute(unit->unit.actor_index),
			(int)actor->meta.active, (int)actor->meta.dormant, (int)actor->state.combat_status,
			(int)actor->state.action, glassed_ai_absolute(glassed_ai.kill_weapon),
			glassed_ai.kill_weapon != NONE && object_try_and_get(glassed_ai.kill_weapon) ?
				tag_get_name(object_try_and_get(glassed_ai.kill_weapon)->definition_index) : "(none held)");
		unit_kill(glassed_ai.kill_unit);
		return;
	}
	if (!glassed_ai.kill_wait_told)
	{
		glassed_ai.kill_wait_told = TRUE;
		platform_log("glassed ai: test kill due at match tick %ld: no living unit awake, trying each second",
			royale_match_time());
	}
}

/* a second after the test kill: the body and the weapon; two seconds
after, a unit not yet dead, once */
static void glassed_ai_kill_after(
	long time)
{
	struct unit_datum *unit = (struct unit_datum *)object_try_and_get_and_verify_type(glassed_ai.kill_unit,
		_object_mask_biped);

	if (time == glassed_ai.kill_time + TICKS_PER_SECOND)
	{
		struct object_datum *weapon = glassed_ai.kill_weapon != NONE ? object_try_and_get(glassed_ai.kill_weapon) : NULL;
		real_point3d origin = { 0.0f, 0.0f, 0.0f };

		if (weapon)
			object_get_origin(glassed_ai.kill_weapon, &origin);
		platform_log("glassed ai: a second after the test kill: unit %ld body %s (dead %d), weapon %ld %s at"
			" (%.2f %.2f %.2f), held by %ld%s", glassed_ai_absolute(glassed_ai.kill_unit), unit ? "still there" : "gone",
			unit ? (int)TEST_FLAG(unit->object.damage_flags, _object_dead_bit) : -1,
			glassed_ai_absolute(glassed_ai.kill_weapon), weapon ? "there" : "gone", origin.x, origin.y, origin.z,
			weapon ? glassed_ai_absolute(weapon->object.parent_object_index) : NONE,
			weapon && weapon->object.parent_object_index == NONE ? " (none held)" : "");
	}
	if (!glassed_ai.kill_late_told && time >= glassed_ai.kill_time + 2 * TICKS_PER_SECOND && unit &&
		!TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
	{
		glassed_ai.kill_late_told = TRUE;
		platform_log("glassed ai: unit %ld not dead 2 seconds after the test kill (match tick %ld)",
			glassed_ai_absolute(glassed_ai.kill_unit), time);
	}
}

/* with none: the actors in the actor array, once a second from PLAY */
static void glassed_ai_count_actors(
	void)
{
	struct data_iterator iterator;
	long count = 0;

	data_iterator_new(&iterator, actor_data);
	while (data_iterator_next(&iterator))
		count++;
	platform_log("glassed ai: t%ld %ld actors", royale_match_time(), count);
}

/* ---- the Covenant for real (the gametype's COVENANT) */

/* (the host's, at the drop) the Marines placed (glassed_ai_create, on
their team), and the two groups' middle taken from their units' and the
fought squad's: the fight's start is measured from it */
static void glassed_ai_marines_place(
	void)
{
	struct royale_glassed_marines const *marines = glassed_ai.marines_config;
	short team_before = NONE;
	short actors;
	long actors_encounter_index;
	short followed = glassed_ai.tracked_count;
	long encounter_index = glassed_ai_create(marines->encounter, GLASSED_AI_TEAM_MARINES, _glassed_ai_group_marines,
		&team_before, &actors, &actors_encounter_index);
	short tracked;
	short counted[NUMBER_OF_GLASSED_AI_GROUPS] = { 0, 0, 0, 0 };
	real_point3d sum;

	if (encounter_index == NONE)
		return;
	glassed_ai.marines_encounter = encounter_index;
	sum.x = sum.y = sum.z = 0.0f;
	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		real_point3d origin;

		if (glassed_ai.tracked_group[tracked] == _glassed_ai_group_squad || !glassed_ai_tracked_unit(tracked))
			continue;
		object_get_origin(glassed_ai.tracked_unit[tracked], &origin);
		sum.x += origin.x;
		sum.y += origin.y;
		sum.z += origin.z;
		counted[(short)glassed_ai.tracked_group[tracked]]++;
	}
	glassed_ai.marines_placed = counted[_glassed_ai_group_marines] > 0;
	if (counted[_glassed_ai_group_marines] + counted[_glassed_ai_group_fought] > 0)
	{
		real share = 1.0f / (real)(counted[_glassed_ai_group_marines] + counted[_glassed_ai_group_fought]);

		glassed_ai.middle.x = sum.x * share;
		glassed_ai.middle.y = sum.y * share;
		glassed_ai.middle.z = sum.z * share;
	}
	platform_log("glassed ai: placed the Marines %s (encounter %ld), team %d then %d, difficulty %d, %d actors (%d units"
		" followed), fighting squad %s (%d units followed); the two groups' middle (%.2f %.2f %.2f), the fight starts"
		" within %.1f of it, the AI's hits on each other %.2f of their damage, at match tick %ld", marines->encounter,
		encounter_index, (int)team_before, GLASSED_AI_TEAM_MARINES, (int)game_difficulty_level_get(), (int)actors,
		(int)(glassed_ai.tracked_count - followed), marines->covenant, (int)counted[_glassed_ai_group_fought],
		glassed_ai.middle.x, glassed_ai.middle.y, glassed_ai.middle.z, marines->start_radius, marines->ai_damage,
		royale_match_time());
	glassed_ai_log_actors(encounter_index);
}

/* the players in the match: every one but those only watching */
static short glassed_ai_players(
	void)
{
	struct data_iterator iterator;
	short count = 0;

	data_iterator_new(&iterator, player_data);
	while (data_iterator_next(&iterator))
	{
		enum royale_player_state state = royale_player_state(iterator.datum_index);

		count += state != ROYALE_PLAYER_NONE && state != ROYALE_PLAYER_SPECTATING && state != ROYALE_PLAYER_ELIMINATED;
	}
	return count;
}

/* (the host's, at the drop) the match's squads drawn from the island
file's (glassed_ai_squads_draw: with the Marines, their squad first) and each
placed (glassed_ai_create), then the Marines */
static void glassed_ai_squads_place(
	void)
{
	struct royale_glassed_config const *glassed = royale_glassed_config_get();
	short drawn[GLASSED_AI_SQUADS_LISTED_MAXIMUM];
	char text[GLASSED_AI_SQUADS_LISTED_MAXIMUM * (ROYALE_GLASSED_ENCOUNTER_NAME_LENGTH + 8)];
	short length = 0;
	short players = glassed_ai_players();
	short count;
	short index;
	short forced = NONE;

	glassed_ai.squads_drawn = TRUE;
	if (!glassed || glassed->covenant_count == 0)
	{
		platform_log("glassed ai: the island file lists no Covenant squads: none placed");
		return;
	}
	if (glassed_ai.marines)
	{
		if (glassed->marines_count > 0)
		{
			glassed_ai.marines_config = &glassed->marines[0];
			for (index = 0; index < glassed->covenant_count; index++)
			{
				if (!strcmp(glassed->covenant[index].encounter, glassed_ai.marines_config->covenant))
					forced = index;
			}
		}
		else
			platform_log("glassed ai: the island file lists no Marines: none placed");
	}
	count = glassed_ai_squads_draw(royale_match_seed(), glassed->covenant_count, glassed_ai_squads_wanted(players), forced,
		drawn);
	text[0] = 0;
	for (index = 0; index < count; index++)
	{
		snprintf(text + length, sizeof(text) - (size_t)length, " %s:%d", glassed->covenant[drawn[index]].encounter,
			drawn[index]);
		length = (short)strlen(text);
	}
	platform_log("glassed ai: drew %d of %d squads for %d players by the match's seed %08lx at match tick %ld:%s", count,
		glassed->covenant_count, players, royale_match_seed(), royale_match_time(), text);
	for (index = 0; index < count; index++)
	{
		struct royale_glassed_covenant const *squad = &glassed->covenant[drawn[index]];
		short team_before = NONE;
		short actors;
		long actors_encounter_index;
		short followed = glassed_ai.tracked_count;
		long encounter_index = glassed_ai_create(squad->encounter, GLASSED_AI_TEAM_COVENANT,
			drawn[index] == forced ? _glassed_ai_group_fought : _glassed_ai_group_squad, &team_before, &actors,
			&actors_encounter_index);

		if (encounter_index == NONE)
			continue;
		glassed_ai.placed = TRUE;
		if (drawn[index] == forced)
			glassed_ai.fought_encounter = encounter_index;
		platform_log("glassed ai: placed squad %d %s (encounter %ld), team %d then %d, difficulty %d, %d actors (%d units"
			" followed), guarding the loot at (%.2f %.2f %.2f), at match tick %ld", drawn[index], squad->encounter,
			encounter_index, (int)team_before, GLASSED_AI_TEAM_COVENANT, (int)game_difficulty_level_get(), (int)actors,
			(int)(glassed_ai.tracked_count - followed), squad->loot.x, squad->loot.y, squad->loot.z,
			royale_match_time());
		glassed_ai_log_actors(encounter_index);
	}
	if (glassed_ai.marines_config)
		glassed_ai_marines_place();
	if (glassed->boss_count > 0)
	{
		glassed_ai.boss_config = &glassed->boss[0];
		glassed_ai_boss_place();
	}
}

/* (a client's) the Covenant's units it has not found yet: bipeds no player
has on the Covenant's team (and the Marines' with the Marines on), in the
order its objects are held */
static void glassed_ai_find(
	void)
{
	struct object_iterator iterator;

	object_iterator_new(&iterator, _object_mask_biped, 0);
	while (object_iterator_next(&iterator) && glassed_ai.tracked_count < GLASSED_AI_MAXIMUM_TRACKED)
	{
		struct unit_datum *unit = unit_get(iterator.index);

		boolean marine = glassed_ai.marines && unit->object.owner_team_index == GLASSED_AI_TEAM_MARINES;

		if (unit->unit.player_index != NONE || (unit->object.owner_team_index != GLASSED_AI_TEAM_COVENANT && !marine) ||
			glassed_ai_is_tracked(iterator.index))
		{
			continue;
		}
		glassed_ai.tracked_group[glassed_ai.tracked_count] = marine ? _glassed_ai_group_marines : _glassed_ai_group_squad;
		glassed_ai.tracked_unit[glassed_ai.tracked_count++] = iterator.index;
	}
}

/* (a network test's) each match second, every machine: each followed unit while it lives, and
on the second its death or its loss shows, once (an object's index is the
same on every machine, so two machines' lines can be set side by side) */
static void glassed_ai_units_second(
	long second)
{
	short tracked;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit;
		real_point3d origin;
		boolean dead;

		if (glassed_ai.tracked_shown[tracked])
			continue;
		unit = glassed_ai_tracked_unit(tracked);
		if (!unit)
		{
			glassed_ai.tracked_shown[tracked] = TRUE;
			platform_log("glassed ai: unit %ld second %ld gone", glassed_ai_absolute(glassed_ai.tracked_unit[tracked]),
				second);
			continue;
		}
		dead = TEST_FLAG(unit->object.damage_flags, _object_dead_bit);
		glassed_ai.tracked_shown[tracked] = dead;
		object_get_origin(glassed_ai.tracked_unit[tracked], &origin);
		platform_log("glassed ai: unit %ld second %ld at (%.2f, %.2f, %.2f) h%.2f/%.2f team %d dead %d",
			glassed_ai_absolute(glassed_ai.tracked_unit[tracked]), second, origin.x, origin.y, origin.z,
			unit->object.body_vitality, unit->object.shield_vitality, (int)unit->object.owner_team_index, (int)dead);
	}
}

/* every machine's count of the Covenant's units it follows, and of the
Marines' with them on */
static void glassed_ai_count_line(
	char const *when)
{
	short tracked;
	short count[2] = { 0, 0 };
	short alive[2] = { 0, 0 };

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit = glassed_ai_tracked_unit(tracked);
		short marine = glassed_ai.tracked_group[tracked] == _glassed_ai_group_marines;

		count[marine]++;
		alive[marine] += unit && !TEST_FLAG(unit->object.damage_flags, _object_dead_bit);
	}
	platform_log("glassed ai: %s: this machine follows %d Covenant units, %d alive, %d dead or gone", when,
		(int)count[0], (int)alive[0], (int)(count[0] - alive[0]));
	if (glassed_ai.marines)
	{
		platform_log("glassed ai: %s: this machine follows %d Marines, %d alive, %d dead or gone; the fight %s", when,
			(int)count[1], (int)alive[1], (int)(count[1] - alive[1]), glassed_ai.fight ? "on" : "not started");
	}
}

/* ---- the Marines (the gametype's MARINES, with its Covenant) */

/* a player on the ground (alive or downed, neither aboard a Pelican nor
falling from one, nor in the gulag or watching), and where */
static boolean glassed_ai_player_on_ground(
	long player_index,
	struct player_datum const *player,
	real_point3d *origin)
{
	enum royale_player_state state = royale_player_state(player_index);

	if (!glassed_ai_living_player_unit(player) || (state != ROYALE_PLAYER_ALIVE && state != ROYALE_PLAYER_DOWNED) ||
		!royale_insertion_on_ground(player_index))
	{
		return FALSE;
	}
	object_get_origin(player->unit_index, origin);
	return TRUE;
}

/* the players on the ground within the start radius of the two groups'
middle, as " slot (distance)" each, into text */
static void glassed_ai_players_near(
	char *text,
	size_t size)
{
	struct data_iterator iterator;
	struct player_datum *player;
	size_t length = 0;

	text[0] = 0;
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL && length + 24 < size)
	{
		real_point3d origin;
		real distance;

		if (!glassed_ai_player_on_ground(iterator.datum_index, player, &origin))
			continue;
		distance = distance3d(&origin, &glassed_ai.middle);
		/* (everyone near, bots and people alike) */
		if (!glassed_ai_marines_near(TRUE, TRUE, FALSE, distance, glassed_ai.marines_config->start_radius))
			continue;
		snprintf(text + length, size - length, " %ld (%.1f)", glassed_ai_absolute(iterator.datum_index), distance);
		length = strlen(text);
	}
	if (!length)
		snprintf(text, size, " none");
}

/* (the host's) each side told of the other, as b30's own scripts tell an
encounter: an actor takes a unit that turns enemy in its sight as unseen
until something stirs it */
static void glassed_ai_fight_tell(
	void)
{
	if (glassed_ai.marines_encounter != NONE && glassed_ai.fought_encounter != NONE)
	{
		ai_scripting_magically_see_encounter(glassed_ai.marines_encounter, glassed_ai.fought_encounter);
		ai_scripting_magically_see_encounter(glassed_ai.fought_encounter, glassed_ai.marines_encounter);
	}
}

/* (the host's, each tick until it starts) the fight's start, two seconds
into the drop: the Marines and the Covenant enemies for the rest of the
match, and every actor learns it */
static void glassed_ai_fight_start(
	long second)
{
	if (!glassed_ai_marines_drop_start(royale_phase() == ROYALE_PHASE_INSERTION, royale_phase_time(),
		GLASSED_AI_FIGHT_START_SECONDS * TICKS_PER_SECOND))
	{
		return;
	}
	glassed_ai.fight = TRUE;
	glassed_ai.fight_second = second;
	glassed_ai.hit_time = royale_match_time();
	glassed_ai.wait_told_second = second;
	platform_log("glassed ai: t%ld second %ld the Marines' fight starts at the drop, held until a player is within %.1f"
		" of the middle", royale_match_time(), second, glassed_ai.marines_config->start_radius);
	glassed_events_fight(royale_rules_now(), "start", NONE);
	ai_update_team_status();
	glassed_ai_fight_tell();
}

/* (the host's, each tick from the start) whether a player is near the two
groups' middle (only people count, bots too in a match with no people), and
so whether the fight is real or held: a line at each change, and while held,
every few seconds, the nearest person and the nearest bot on the ground */
static void glassed_ai_fight_near(
	long second)
{
	struct data_iterator iterator;
	struct player_datum *player;
	boolean any_people = FALSE;
	long near_player = NONE;
	boolean near_person = FALSE;
	real near_distance = 0.0f;
	real nearest_person = -1.0f;
	real nearest_bot = -1.0f;
	boolean real_fight;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		any_people |= !player->quit_out_of_game && !bots_player_is_bot(iterator.datum_index);
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		real_point3d origin;
		real distance;
		boolean person;
		real *nearest;

		if (!glassed_ai_player_on_ground(iterator.datum_index, player, &origin))
			continue;
		distance = distance3d(&origin, &glassed_ai.middle);
		person = !bots_player_is_bot(iterator.datum_index);
		nearest = person ? &nearest_person : &nearest_bot;
		if (*nearest < 0.0f || distance < *nearest)
			*nearest = distance;
		if (near_player == NONE && glassed_ai_marines_near(TRUE, person, any_people, distance,
			glassed_ai.marines_config->start_radius))
		{
			near_player = glassed_ai_absolute(iterator.datum_index);
			near_person = person;
			near_distance = distance;
			glassed_ai.near_time = royale_match_time();
		}
	}
	real_fight = !glassed_ai_marines_held(royale_match_time(), glassed_ai.near_time,
		GLASSED_AI_FIGHT_LINGER_SECONDS * TICKS_PER_SECOND);
	if (real_fight != glassed_ai.fight_real)
	{
		glassed_ai.fight_real = real_fight;
		glassed_ai.wait_told_second = second;
		glassed_events_fight(royale_rules_now(), real_fight ? "real" : "held", real_fight ? near_player : NONE);
		if (real_fight)
			platform_log("glassed ai: t%ld second %ld the Marines' fight real: player %ld (%s) on the ground %.1f from the"
				" middle", royale_match_time(), second, near_player, near_person ? "a person" : "a bot", near_distance);
		else
			platform_log("glassed ai: t%ld second %ld the Marines' fight held: nobody near for %d s; the nearest person"
				" on the ground %.1f from the middle, the nearest bot %.1f (-1: none)", royale_match_time(), second,
				GLASSED_AI_FIGHT_LINGER_SECONDS, nearest_person, nearest_bot);
	}
	else if (!real_fight && second - glassed_ai.wait_told_second >= GLASSED_AI_WAIT_TOLD_SECONDS)
	{
		glassed_ai.wait_told_second = second;
		platform_log("glassed ai: t%ld second %ld the Marines' fight still held: the nearest person on the ground %.1f"
			" from the middle, the nearest bot %.1f (-1: none)", royale_match_time(), second, nearest_person, nearest_bot);
	}
}

/* (the host's, each tick) a player who has hurt a Marine (the Marines'
units' attackers: a hit by the player's own unit, a vehicle they drove or a
grenade they threw is the player's; the Covenant's and the fire's are no
player's): the Marines turn on that player for the rest of the match, and
every actor learns it */
static void glassed_ai_provoke_scan(
	void)
{
	boolean changed = FALSE;
	unsigned char turned[GLASSED_AI_PROVOKED_BYTES];
	struct data_iterator iterator;
	struct player_datum *player;
	short tracked;

	csmemset(turned, 0, sizeof(turned));

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit;
		short attacker;

		if (glassed_ai.tracked_group[tracked] != _glassed_ai_group_marines || glassed_ai.tracked_body_read[tracked] ||
			(unit = glassed_ai_tracked_unit(tracked)) == NULL)
		{
			continue;
		}
		/* (a body: this scan reads the hit that killed it, and none after) */
		if (TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
			glassed_ai.tracked_body_read[tracked] = TRUE;
		for (attacker = 0; attacker < MAXIMUM_ATTACKERS_PER_UNIT; attacker++)
		{
			struct unit_attacker const *hit = &unit->unit.attackers[attacker];
			long slot;

			if (hit->player_index == NONE || hit->damage_inflicted <= 0.0f)
				continue;
			slot = glassed_ai_absolute(hit->player_index);
			if (slot < 0 || slot >= GLASSED_AI_TEAM_SLOTS || glassed_ai_provoked(glassed_ai.provoked, slot))
				continue;
			glassed_ai.provoked[slot >> 3] |= (unsigned char)(1 << (slot & 7));
			turned[slot >> 3] |= (unsigned char)(1 << (slot & 7));
			changed = TRUE;
			platform_log("glassed ai: t%ld player %ld hurt Marine unit %ld (%.2f by them, h%.2f/%.2f): the Marines turn on"
				" player %ld for the rest of the match", royale_match_time(), slot,
				glassed_ai_absolute(glassed_ai.tracked_unit[tracked]), hit->damage_inflicted, unit->object.body_vitality,
				unit->object.shield_vitality, slot);
		}
	}
	if (!changed)
		return;
	ai_update_team_status();
	/* (the Marines told of each player they turned on, as of the other side
	at the fight's start: a player who hit them from afar is not seen
	otherwise) */
	if (glassed_ai.marines_encounter == NONE)
		return;
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		if (glassed_ai_provoked(turned, glassed_ai_absolute(iterator.datum_index)) && glassed_ai_living_player_unit(player))
			ai_scripting_magically_see_unit(glassed_ai.marines_encounter, player->unit_index);
	}
}

/* (the host's) the second the last unit of either group dies, once: who is
left, and the players near */
static void glassed_ai_fight_end(
	long second)
{
	short alive[NUMBER_OF_GLASSED_AI_GROUPS] = { 0, 0, 0, 0 };
	short tracked;
	char near[256];

	if (glassed_ai.fight_end_told)
		return;
	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit = glassed_ai_tracked_unit(tracked);

		if (unit && !TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
			alive[(short)glassed_ai.tracked_group[tracked]]++;
	}
	if (alive[_glassed_ai_group_marines] > 0 && alive[_glassed_ai_group_fought] > 0)
		return;
	glassed_ai.fight_end_told = TRUE;
	glassed_ai_players_near(near, sizeof(near));
	platform_log("glassed ai: t%ld second %ld the last of the %s died: %d Marines and %d of squad %s alive; the fight %s"
		" (from second %ld); players on the ground within %.1f of the middle:%s", royale_match_time(), second,
		alive[_glassed_ai_group_marines] == 0 ? "Marines" : "squad they fight", (int)alive[_glassed_ai_group_marines],
		(int)alive[_glassed_ai_group_fought], glassed_ai.marines_config->covenant, glassed_ai.fight ? "on" : "never started",
		glassed_ai.fight_second, glassed_ai.marines_config->start_radius, near);
}

/* the ground under a point, from a height down (FALSE for none) */
static boolean glassed_ai_ground(
	real x,
	real y,
	real height,
	real_point3d *point)
{
	struct collision_result collision;
	real_point3d top;
	real_vector3d down;

	top.x = x;
	top.y = y;
	top.z = height;
	down.i = 0.0f;
	down.j = 0.0f;
	down.k = -200.0f;
	if (!collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit),
		&top, &down, NONE, &collision))
	{
		return FALSE;
	}
	*point = collision.point;
	point->z += 0.3f;
	return TRUE;
}

/* the nearest living Marine to a point but the one left out, NONE for
none */
static long glassed_ai_nearest_marine(
	real_point3d const *point,
	long excluded)
{
	long nearest = NONE;
	real nearest_distance = 0.0f;
	short tracked;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit;
		real_point3d origin;
		real distance;

		if (glassed_ai.tracked_group[tracked] != _glassed_ai_group_marines ||
			glassed_ai.tracked_unit[tracked] == excluded ||
			(unit = glassed_ai_tracked_unit(tracked)) == NULL || TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
		{
			continue;
		}
		object_get_origin(glassed_ai.tracked_unit[tracked], &origin);
		distance = distance3d(&origin, point);
		if (nearest == NONE || distance < nearest_distance)
		{
			nearest = glassed_ai.tracked_unit[tracked];
			nearest_distance = distance;
		}
	}
	return nearest;
}

/* (the Marines' test, the host's) a player stood at a point, as a teleporter
stands one; TRUE when moved */
static boolean glassed_ai_test_stand(
	struct player_datum const *player,
	real_point3d const *point)
{
	real_point3d origin;

	object_get_origin(player->unit_index, &origin);
	if (distance3d(&origin, point) <= 1.5f)
		return FALSE;
	object_set_position(player->unit_index, point, NULL, NULL);
	return TRUE;
}

/* (the Marines' test) the awake actors of the Marines and of the squad they
fight, as "a of b" each */
static void glassed_ai_test_awake(
	short *awake,
	short *count)
{
	short tracked;

	awake[0] = awake[1] = count[0] = count[1] = 0;
	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit;
		struct actor_datum *actor;
		short side = glassed_ai.tracked_group[tracked] == _glassed_ai_group_marines ? 0 : 1;

		if (glassed_ai.tracked_group[tracked] == _glassed_ai_group_squad ||
			glassed_ai.tracked_group[tracked] == _glassed_ai_group_boss || (unit = glassed_ai_tracked_unit(tracked)) == NULL ||
			TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
		{
			continue;
		}
		count[side]++;
		actor = unit->unit.actor_index != NONE ? actor_try_and_get(unit->unit.actor_index) : NULL;
		awake[side] += actor && !actor->meta.dormant;
	}
}

/* (the Marines' test) the player's own machine hits the nearest living
Marine with its weapon's projectile (or its melee), as its impact would:
the host deals it, a client reports it to the host, which checks it as any
hit of its players. TRUE when a hit was made */
static boolean glassed_ai_test_hit(
	long player_index,
	struct player_datum const *player)
{
	struct unit_datum *unit = unit_get(player->unit_index);
	struct object_datum *target_object;
	struct weapon_definition *weapon;
	struct damage_data damage;
	real_vector3d direction;
	long target;
	long weapon_index;
	long damage_index = NONE;

	target = glassed_ai_nearest_marine(&unit->object.position, NONE);
	if (target == NONE || unit->unit.current_weapon_index == NONE)
		return FALSE;
	weapon_index = unit->unit.weapon_object_indices[unit->unit.current_weapon_index];
	if (weapon_index == NONE)
		return FALSE;
	weapon = weapon_definition_get(object_get(weapon_index)->definition_index);
	if (weapon->weapon.triggers.count > 0)
	{
		struct weapon_trigger_definition *trigger = TAG_BLOCK_GET_ELEMENT(&weapon->weapon.triggers, 0,
			struct weapon_trigger_definition);

		if (trigger->projectile.index != NONE)
			damage_index = projectile_definition_get(trigger->projectile.index)->projectile.impact_damage.index;
	}
	if (damage_index == NONE)
		damage_index = weapon->weapon.melee_attack_damage.index;
	if (damage_index == NONE)
		return FALSE;
	target_object = object_get(target);
	platform_log("glassed ai: t%ld the test: player %ld hits Marine unit %ld (h%.2f/%.2f, %.1f away) with %s",
		royale_match_time(), glassed_ai_absolute(player_index), glassed_ai_absolute(target),
		target_object->object.body_vitality, target_object->object.shield_vitality,
		distance3d(&unit->object.position, &target_object->object.position), tag_get_name(damage_index));
	damage_data_new(&damage, damage_index);
	damage.owner_player_index = player_index;
	damage.owner_object_index = player->unit_index;
	damage.owner_team_index = unit->object.owner_team_index;
	damage.origin = target_object->object.position;
	damage.epicenter = target_object->object.position;
	direction.i = target_object->object.position.x - unit->object.position.x;
	direction.j = target_object->object.position.y - unit->object.position.y;
	direction.k = target_object->object.position.z - unit->object.position.z;
	normalize3d(&direction);
	damage.direction = direction;
	damage.scale = 1.0f;
	scenario_location_from_point(&damage.location, &damage.epicenter);
	object_cause_damage(&damage, target, NONE, NONE, NONE, NULL);
	return TRUE;
}

/* (the Marines' test, each match second) the host stands the test's player
outside the start radius from its watch second, looking on (its distance and
how many of each group are awake told every ten seconds), inside it at its
step second, and beside the nearest Marine a second before its provoke
second; at that second the player's own machine hits that Marine */
static void glassed_ai_marines_test_second(
	long second)
{
	struct glassed_ai_marines_test const *test = &glassed_ai.marines_test;
	struct data_iterator iterator;
	struct player_datum *player;
	real radius = glassed_ai.marines_config ? glassed_ai.marines_config->start_radius : 0.0f;

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		real_point3d origin;
		real_point3d point;

		if (glassed_ai_absolute(iterator.datum_index) != test->slot)
			continue;
		if (!glassed_ai_living_player_unit(player))
			return;
		/* (the host stands a player on the ground; a client knows no
		player's drop and stands none) */
		if (!network_game_distributed_client() && glassed_ai.marines_placed &&
			glassed_ai_player_on_ground(iterator.datum_index, player, &origin))
		{
			if (second >= test->watch_second && second < test->step_second)
			{
				short awake[2], count[2];

				if (glassed_ai_ground(glassed_ai.middle.x - (radius + GLASSED_AI_TEST_WATCH_OUTSIDE), glassed_ai.middle.y,
					100.0f, &point) && glassed_ai_test_stand(player, &point) && !glassed_ai.test_watch_told)
				{
					platform_log("glassed ai: t%ld the test stands player %ld at (%.2f %.2f %.2f), %.1f from the middle,"
						" outside the radius", royale_match_time(), test->slot, point.x, point.y, point.z,
						distance3d(&point, &glassed_ai.middle));
				}
				glassed_ai.test_watch_told = TRUE;
				if ((second - test->watch_second) % 10 == 0)
				{
					glassed_ai_test_awake(awake, count);
					platform_log("glassed ai: t%ld the test: player %ld watching, %.1f from the middle; awake: %d of %d"
						" Marines, %d of %d of the squad they fight; the fight %s", royale_match_time(), test->slot,
						distance3d(&origin, &glassed_ai.middle), (int)awake[0], (int)count[0], (int)awake[1], (int)count[1],
						glassed_ai.fight ? "on" : "not started");
				}
			}
			if (second >= test->step_second && !glassed_ai.test_stepped &&
				glassed_ai_ground(glassed_ai.middle.x - (radius - GLASSED_AI_TEST_STEP_INSIDE), glassed_ai.middle.y, 100.0f,
					&point))
			{
				glassed_ai.test_stepped = TRUE;
				glassed_ai_test_stand(player, &point);
				platform_log("glassed ai: t%ld the test steps player %ld in, to (%.2f %.2f %.2f), %.1f from the middle",
					royale_match_time(), test->slot, point.x, point.y, point.z, distance3d(&point, &glassed_ai.middle));
			}
			if (test->provoke_second != NONE && second == test->provoke_second - 1)
			{
				long marine = glassed_ai_nearest_marine(&origin, NONE);

				if (marine != NONE)
				{
					long other;

					object_get_origin(marine, &point);
					other = glassed_ai_nearest_marine(&point, marine);
					if (other != NONE)
					{
						real_point3d beside;

						/* (halfway to the next Marine: ground the Marines
						stand on) */
						object_get_origin(other, &beside);
						point.x += 0.5f * (beside.x - point.x);
						point.y += 0.5f * (beside.y - point.y);
					}
					else
					{
						point.x -= 3.0f;
					}
					/* (from just above the Marine: not onto the wreck or a
					rock above it; at the Marine's own height when that finds
					nothing) */
					if (!glassed_ai_ground(point.x, point.y, point.z + 2.0f, &point))
						point.z += 0.3f;
					glassed_ai_test_stand(player, &point);
					platform_log("glassed ai: t%ld the test stands player %ld beside Marine unit %ld, at (%.2f %.2f %.2f)",
						royale_match_time(), test->slot, glassed_ai_absolute(marine), point.x, point.y, point.z);
				}
			}
		}
		if (test->provoke_second != NONE && second >= test->provoke_second && !glassed_ai.test_provoked &&
			player->local_player_index != NONE)
		{
			glassed_ai.test_provoked = glassed_ai_test_hit(iterator.datum_index, player);
			if (!glassed_ai.test_provoked)
				platform_log("glassed ai: t%ld the test: player %ld has no Marine or no weapon to hit with",
					royale_match_time(), test->slot);
		}
		return;
	}
}

/* (the host's, each second) the hits between the two sides' AI in the
second just gone */
static void glassed_ai_side_hits(
	void)
{
	if (!glassed_ai.side_hits[0] && !glassed_ai.side_hits[1])
		return;
	platform_log("glassed ai: t%ld the Marines hit the Covenant %ld times (%.3f dealt, after the share), the Covenant"
		" hit the Marines %ld times (%.3f)", royale_match_time(), glassed_ai.side_hits[0], glassed_ai.side_damage[0],
		glassed_ai.side_hits[1], glassed_ai.side_damage[1]);
	glassed_ai.side_hits[0] = glassed_ai.side_hits[1] = 0;
	glassed_ai.hit_time = royale_match_time();
	glassed_ai.side_damage[0] = glassed_ai.side_damage[1] = 0.0f;
}

/* ---- the Covenant's sight */

/* a line from one point to another clear of the level and its scenery
(bipeds, vehicles and the rest do not hide what is behind them) */
static boolean glassed_ai_clear_line(
	real_point3d const *from,
	real_point3d const *to)
{
	struct collision_result collision;
	real_vector3d vector;

	vector.i = to->x - from->x;
	vector.j = to->y - from->y;
	vector.k = to->z - from->z;
	return !collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit) |
		FLAG(_collision_test_objects_bit) | FLAG(_collision_test_objects_scenery_bit), from, &vector, NONE, &collision);
}

/* a point inside the gulag's box or a blocked box (where a player is
pushed out) */
static boolean glassed_ai_in_a_box(
	real_point3d const *point)
{
	struct royale_map_config const *config = royale_map_config_get();
	struct royale_bounds const *bounds;
	short index;

	if (!config)
		return FALSE;
	for (index = -1; index < config->blocked_entrance_count; index++)
	{
		bounds = index < 0 ? &config->gulag.bounds : &config->blocked_entrances[index].bounds;
		if (point->x >= bounds->minimum.x && point->x <= bounds->maximum.x && point->y >= bounds->minimum.y &&
			point->y <= bounds->maximum.y && point->z >= bounds->minimum.z && point->z <= bounds->maximum.z)
		{
			return TRUE;
		}
	}
	return FALSE;
}

/* a living Covenant unit followed (a drawn squad's, the fought squad's or
the boss's: not a Marine) */
static struct unit_datum *glassed_ai_living_covenant(
	short tracked)
{
	struct unit_datum *unit;

	if (glassed_ai.tracked_group[tracked] == _glassed_ai_group_marines || glassed_ai.tracked_ended[tracked] ||
		(unit = glassed_ai_tracked_unit(tracked)) == NULL || TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
	{
		return NULL;
	}
	return unit;
}

/* (the host's, each match second) the Covenant's sight: a squad whose
guard has a player on the ground near it in its clear sight, in front of
it and not camouflaged, unacknowledged, is told of that player as b30's scripts tell an encounter (an actor takes a
player who keeps still in its sight as unseen until something stirs it, the
blind spot the Marines' fight had too); a player behind cover is not told
of. Each squad told of each player once a second at most, with a line */
static void glassed_ai_covenant_sight(
	void)
{
	long told_encounter[GLASSED_AI_MAXIMUM_TRACKED];
	long told_player[GLASSED_AI_MAXIMUM_TRACKED];
	short told_count = 0;
	short tracked;

	for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
	{
		struct unit_datum *unit = glassed_ai_living_covenant(tracked);
		struct actor_datum *actor;
		struct data_iterator iterator;
		struct player_datum *player;
		real_point3d eye;
		long encounter;

		if (!unit || unit->unit.actor_index == NONE || (actor = actor_try_and_get(unit->unit.actor_index)) == NULL ||
			actor->meta.encounter_index == NONE)
		{
			continue;
		}
		encounter = glassed_ai_absolute(actor->meta.encounter_index);
		unit_get_camera_position(glassed_ai.tracked_unit[tracked], &eye);
		data_iterator_new(&iterator, player_data);
		while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		{
			struct unit_datum *player_unit;
			real_point3d origin;
			real_point3d player_eye;
			real_vector3d looking;
			real distance;
			long prop_index;
			struct prop_datum *prop;
			boolean acknowledged;
			boolean clear;
			short told;

			if (!glassed_ai_player_on_ground(iterator.datum_index, player, &origin))
				continue;
			distance = distance3d(&unit->object.position, &origin);
			if (distance > GLASSED_AI_SIGHT_RADIUS)
				continue;
			player_unit = unit_get(player->unit_index);
			prop_index = prop_get_base_by_unit_index(unit->unit.actor_index, player->unit_index, FALSE, FALSE);
			prop = prop_index != NONE ? prop_try_and_get(prop_index) : NULL;
			acknowledged = prop && prop->state == _prop_state_acknowledged;
			unit_get_camera_position(player->unit_index, &player_eye);
			clear = glassed_ai_clear_line(&eye, &player_eye);
			unit_get_looking_vector(glassed_ai.tracked_unit[tracked], &looking);
			if (!glassed_ai_sight_tell(game_team_is_enemy(unit->object.owner_team_index, player_unit->object.owner_team_index),
				TRUE, distance, GLASSED_AI_SIGHT_RADIUS, clear, acknowledged,
				glassed_ai_sight_in_front(looking.i, looking.j, origin.x - unit->object.position.x,
					origin.y - unit->object.position.y), player_unit->unit.active_camouflage))
			{
				continue;
			}
			for (told = 0; told < told_count; told++)
			{
				if (told_encounter[told] == encounter && told_player[told] == iterator.datum_index)
					break;
			}
			if (told < told_count || told_count >= GLASSED_AI_MAXIMUM_TRACKED)
				continue;
			told_encounter[told_count] = encounter;
			told_player[told_count++] = iterator.datum_index;
			platform_log("glassed ai: t%ld the Covenant's sight: unit %ld sees player %ld %.1f away (its prop %s), squad"
				" %ld told", royale_match_time(), glassed_ai_absolute(glassed_ai.tracked_unit[tracked]),
				glassed_ai_absolute(iterator.datum_index), distance, !prop ? "none" : "not acknowledged", encounter);
			ai_scripting_magically_see_unit(encounter, player->unit_index);
		}
	}
}

/* (the sight test, the host's) a spot on the ground the test distance from
the guard, at about its height, in no box, in its plain view in front of it
(open: tried outward from the way it looks, either side in turn), or seen by
no living Covenant unit near it (cover: tried all round); FALSE for none */
static boolean glassed_ai_sight_spot(
	long guard,
	boolean cover,
	real_point3d *spot)
{
	real_point3d origin;
	real_vector3d looking;
	real ahead = 0.0f;
	short step;

	object_get_origin(guard, &origin);
	unit_get_looking_vector(guard, &looking);
	if (looking.i != 0.0f || looking.j != 0.0f)
		ahead = atan2f(looking.j, looking.i);
	for (step = 0; step < 36; step++)
	{
		short turn = (short)((step + 1) / 2);
		real angle = ahead + (real)((step & 1) ? turn : -turn) * (2.0f * _pi / 36.0f);
		real_point3d point;
		real_point3d eye;
		real_point3d guard_eye;
		boolean seen = FALSE;
		short tracked;

		/* (open: within 80 degrees of the way it looks) */
		if (!cover && turn > 8)
			continue;
		if (!glassed_ai_ground(origin.x + GLASSED_AI_SIGHT_TEST_DISTANCE * cosf(angle),
			origin.y + GLASSED_AI_SIGHT_TEST_DISTANCE * sinf(angle), origin.z + 4.0f, &point) ||
			fabsf(point.z - origin.z) > 3.0f || glassed_ai_in_a_box(&point))
		{
			continue;
		}
		eye = point;
		eye.z += GLASSED_AI_EYE_HEIGHT;
		if (!cover)
		{
			unit_get_camera_position(guard, &guard_eye);
			if (glassed_ai_clear_line(&guard_eye, &eye))
			{
				*spot = point;
				return TRUE;
			}
			continue;
		}
		for (tracked = 0; tracked < glassed_ai.tracked_count && !seen; tracked++)
		{
			real_point3d unit_origin;

			if (!glassed_ai_living_covenant(tracked))
				continue;
			object_get_origin(glassed_ai.tracked_unit[tracked], &unit_origin);
			if (distance3d(&unit_origin, &point) > GLASSED_AI_SIGHT_TEST_NEAR)
				continue;
			unit_get_camera_position(glassed_ai.tracked_unit[tracked], &guard_eye);
			seen = glassed_ai_clear_line(&guard_eye, &eye);
		}
		if (!seen)
		{
			*spot = point;
			return TRUE;
		}
	}
	return FALSE;
}

/* (the sight test, the host's, each match second from its second for its
seconds) the player stood near a guard of the drawn squads (the first living
one with a spot), in its plain view or behind cover, held there, and each
second: the distance, whether the guard's line to the player is clear, the
guard's actor's combat status and its prop of the player, and the Covenant's
hits on the player in the second just gone; at the end their sum */
static void glassed_ai_sight_test_second(
	long second)
{
	struct glassed_ai_sight_test const *test = &glassed_ai.sight_test;
	struct data_iterator iterator;
	struct player_datum *player;
	long now = game_time_get();

	if (glassed_ai.sight_done || second < test->second || network_game_distributed_client() || !glassed_ai.placed)
		return;
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		struct unit_datum *unit;
		struct unit_datum *guard;
		struct actor_datum *actor;
		real_point3d origin;
		real_point3d guard_eye;
		real_point3d eye;
		long prop_index = NONE;
		struct prop_datum *prop = NULL;
		short attacker;
		short hits = 0;
		short tracked;

		if (glassed_ai_absolute(iterator.datum_index) != test->slot)
			continue;
		if (!glassed_ai_player_on_ground(iterator.datum_index, player, &origin))
			return;
		if (!glassed_ai.sight_spot_tried)
		{
			glassed_ai.sight_spot_tried = TRUE;
			for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
			{
				if (glassed_ai.tracked_group[tracked] != _glassed_ai_group_squad || !glassed_ai_living_covenant(tracked) ||
					!glassed_ai_sight_spot(glassed_ai.tracked_unit[tracked], test->cover, &glassed_ai.sight_spot))
				{
					continue;
				}
				glassed_ai.sight_guard = glassed_ai.tracked_unit[tracked];
				break;
			}
			if (glassed_ai.sight_guard == NONE)
			{
				glassed_ai.sight_done = TRUE;
				platform_log("glassed ai: t%ld the sight test: no guard of the drawn squads with a spot %s: not run",
					royale_match_time(), test->cover ? "behind cover" : "in its plain view");
				return;
			}
			platform_log("glassed ai: t%ld the sight test: player %ld stood at (%.2f %.2f %.2f), %.1f from guard unit %ld,"
				" %s, for %d seconds", royale_match_time(), test->slot, glassed_ai.sight_spot.x, glassed_ai.sight_spot.y,
				glassed_ai.sight_spot.z, GLASSED_AI_SIGHT_TEST_DISTANCE, glassed_ai_absolute(glassed_ai.sight_guard),
				test->cover ? "behind cover from every guard within 30" : "in its plain view", GLASSED_AI_SIGHT_TEST_SECONDS);
		}
		if (second >= test->second + GLASSED_AI_SIGHT_TEST_SECONDS)
		{
			glassed_ai.sight_done = TRUE;
			platform_log("glassed ai: t%ld the sight test over: player %ld %s, hit by the Covenant %ld times in %d seconds",
				royale_match_time(), test->slot, test->cover ? "behind cover" : "in plain view", glassed_ai.sight_hits,
				GLASSED_AI_SIGHT_TEST_SECONDS);
			return;
		}
		glassed_ai_test_stand(player, &glassed_ai.sight_spot);
		unit = unit_get(player->unit_index);
		for (attacker = 0; attacker < MAXIMUM_ATTACKERS_PER_UNIT; attacker++)
		{
			struct unit_attacker const *hit = &unit->unit.attackers[attacker];

			if (hit->object_index != NONE && hit->damage_inflicted > 0.0f &&
				now - (long)hit->game_time_stamp < TICKS_PER_SECOND && glassed_ai_is_tracked(hit->object_index) &&
				!glassed_ai_is_marine(hit->object_index))
			{
				hits++;
			}
		}
		glassed_ai.sight_hits += hits;
		guard = (struct unit_datum *)object_try_and_get_and_verify_type(glassed_ai.sight_guard, _object_mask_biped);
		if (!guard || TEST_FLAG(guard->object.damage_flags, _object_dead_bit))
		{
			platform_log("glassed ai: t%ld the sight test: player %ld, guard unit %ld dead or gone; %d Covenant hits on"
				" the player this second", royale_match_time(), test->slot, glassed_ai_absolute(glassed_ai.sight_guard),
				(int)hits);
			return;
		}
		actor = guard->unit.actor_index != NONE ? actor_try_and_get(guard->unit.actor_index) : NULL;
		if (actor)
		{
			prop_index = prop_get_base_by_unit_index(guard->unit.actor_index, player->unit_index, FALSE, FALSE);
			prop = prop_index != NONE ? prop_try_and_get(prop_index) : NULL;
		}
		unit_get_camera_position(glassed_ai.sight_guard, &guard_eye);
		unit_get_camera_position(player->unit_index, &eye);
		platform_log("glassed ai: t%ld the sight test: player %ld %.1f from guard unit %ld, the line %s; actor %ld"
			" combat %d dormant %d; its prop of the player %s state %d perception %d; %d Covenant hits on the player"
			" this second", royale_match_time(), test->slot, distance3d(&guard->object.position, &unit->object.position),
			glassed_ai_absolute(glassed_ai.sight_guard), glassed_ai_clear_line(&guard_eye, &eye) ? "clear" : "blocked",
			actor ? glassed_ai_absolute(guard->unit.actor_index) : NONE, actor ? (int)actor->state.combat_status : -1,
			actor ? (int)actor->meta.dormant : -1, prop ? "held" : "none", prop ? (int)prop->state : -1,
			prop ? (int)prop->perception : -1, (int)hits);
		return;
	}
}

/* ---- the boss (the island file's [[boss]], with the Covenant) */

static char const *const glassed_ai_tier_names[] = { "common", "rare", "epic", "legendary" };

/* a point inside the gulag's box or a blocked box put out of them
(glassed_ai_boxes_out: the boxes keep players out, not the AI's units or
what they leave): how many times it moved, NONE if still in one */
static short glassed_ai_out_of_boxes(
	real_point3d *point)
{
	struct royale_map_config const *config = royale_map_config_get();
	real boxes[1 + ROYALE_MAXIMUM_BLOCKED_ENTRANCES][6];
	short count = 0;
	short index;

	if (!config)
		return 0;
	for (index = -1; index < config->blocked_entrance_count && count < (short)NUMBEROF(boxes); index++)
	{
		struct royale_bounds const *bounds = index < 0 ? &config->gulag.bounds : &config->blocked_entrances[index].bounds;

		boxes[count][0] = bounds->minimum.x;
		boxes[count][1] = bounds->minimum.y;
		boxes[count][2] = bounds->minimum.z;
		boxes[count][3] = bounds->maximum.x;
		boxes[count][4] = bounds->maximum.y;
		boxes[count][5] = bounds->maximum.z;
		count++;
	}
	return glassed_ai_boxes_out((real const (*)[6])boxes, count, &point->x, &point->y, point->z);
}

/* the boss's unit's index in the boss's, NONE for none */
static short glassed_ai_boss_index(
	long unit_index)
{
	short index;

	for (index = 0; index < glassed_ai.boss_count; index++)
	{
		if (glassed_ai.boss_unit[index] == unit_index)
			return index;
	}
	return NONE;
}

/* how many of the boss's units are dead (a death noted) */
static short glassed_ai_boss_dead(
	void)
{
	short index;
	short dead = 0;

	for (index = 0; index < glassed_ai.boss_count; index++)
		dead += glassed_ai.boss_death[index] != NONE;
	return dead;
}

/* the boss's unit that died last, NONE for none */
static short glassed_ai_boss_last(
	void)
{
	short index;
	short last = NONE;

	for (index = 0; index < glassed_ai.boss_count; index++)
	{
		if (glassed_ai.boss_death[index] != NONE && (last == NONE || glassed_ai.boss_death[index] >= glassed_ai.boss_death[last]))
			last = index;
	}
	return last;
}

/* (the host's, at the drop, after the Marines) the boss placed
(glassed_ai_create, on the Covenant's team), its units followed as the
boss's, each with its place and whether it stands in a box */
static void glassed_ai_boss_place(
	void)
{
	struct royale_glassed_boss const *boss = glassed_ai.boss_config;
	short team_before = NONE;
	short actors;
	long actors_encounter_index;
	short followed = glassed_ai.tracked_count;
	long encounter_index = glassed_ai_create(boss->encounter, GLASSED_AI_TEAM_COVENANT, _glassed_ai_group_boss,
		&team_before, &actors, &actors_encounter_index);
	short tracked;

	if (encounter_index == NONE)
		return;
	glassed_ai.placed = TRUE;
	/* (every actor of the boss followed, or no boss: with one unfollowed
	the prize would come while it lived) */
	if (actors > GLASSED_AI_BOSS_UNITS || glassed_ai.tracked_count - followed != actors)
	{
		platform_log("glassed ai: the boss %s has %d actors, %d followed (at most %d): they stay as a squad, with no"
			" prize and no line when they fall", boss->encounter, (int)actors, (int)(glassed_ai.tracked_count - followed),
			GLASSED_AI_BOSS_UNITS);
		return;
	}
	for (tracked = followed; tracked < glassed_ai.tracked_count && glassed_ai.boss_count < GLASSED_AI_BOSS_UNITS;
		tracked++)
	{
		short index = glassed_ai.boss_count++;

		glassed_ai.boss_unit[index] = glassed_ai.tracked_unit[tracked];
		object_get_origin(glassed_ai.boss_unit[index], &glassed_ai.boss_point[index]);
		glassed_ai.boss_in_box[index] = glassed_ai_in_a_box(&glassed_ai.boss_point[index]);
		platform_log("glassed ai: the boss's unit %ld at (%.2f %.2f %.2f), %s", glassed_ai_absolute(glassed_ai.boss_unit[index]),
			glassed_ai.boss_point[index].x, glassed_ai.boss_point[index].y, glassed_ai.boss_point[index].z,
			glassed_ai.boss_in_box[index] ? "INSIDE a blocked box (players are pushed out of it, the AI is not)" :
				"in no box");
	}
	platform_log("glassed ai: placed the boss %s (encounter %ld), team %d then %d, difficulty %d, %d actors (%d units"
		" followed, %d as the boss), its prize %s loot, at match tick %ld", boss->encounter, encounter_index,
		(int)team_before, GLASSED_AI_TEAM_COVENANT, (int)game_difficulty_level_get(), (int)actors,
		(int)(glassed_ai.tracked_count - followed), (int)glassed_ai.boss_count,
		glassed_ai_tier_names[PIN(boss->prize_tier, 0, (short)NUMBEROF(glassed_ai_tier_names) - 1)], royale_match_time());
	glassed_ai_log_actors(encounter_index);
}

/* the feed's line on every local player's screen, and in the log, when the
boss falls: the fire that took its last unit, or who killed it (a slot), or
none */
static void glassed_ai_boss_feed(
	long unit_index,
	long killer,
	boolean fire)
{
	struct data_iterator iterator;
	struct player_datum *player;
	wchar_t name[16];
	wchar_t text[64];
	char shown[64];
	short local_player_index;
	short index;

	name[0] = 0;
	data_iterator_new(&iterator, player_data);
	while (killer != NONE && (player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		if (glassed_ai_absolute(iterator.datum_index) != killer)
			continue;
		for (index = 0; index < (short)NUMBEROF(player->name) && index < (short)NUMBEROF(name) - 1 && player->name[index];
			index++)
		{
			name[index] = player->name[index];
		}
		name[index] = 0;
		break;
	}
	if (fire)
		usnprintf(text, NUMBEROF(text) - 1, L"THE FIRE TOOK THE HUNTERS");
	else if (name[0])
		usnprintf(text, NUMBEROF(text) - 1, L"%s KILLED THE HUNTERS", name);
	else
		usnprintf(text, NUMBEROF(text) - 1, L"The Hunters died");
	text[NUMBEROF(text) - 1] = 0;
	for (local_player_index = 0; local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		if (local_player_get_player_index(local_player_index) != NONE)
			hud_print_message(local_player_index, text);
	}
	for (index = 0; index < (short)sizeof(shown) - 1 && text[index]; index++)
		shown[index] = text[index] >= 32 && text[index] < 127 ? (char)text[index] : '?';
	shown[index] = 0;
	/* (the log never holds a player's name: their slot in its place) */
	if (!fire && name[0])
	{
		platform_log("glassed ai: t%ld the feed, for unit %ld: slot %ld KILLED THE HUNTERS", royale_match_time(),
			glassed_ai_absolute(unit_index), killer);
	}
	else
	{
		platform_log("glassed ai: t%ld the feed, for unit %ld: %s", royale_match_time(), glassed_ai_absolute(unit_index),
			shown);
	}
}

/* (the host's, the tick a followed unit's death or loss shows) a unit of
the boss's: its death's match tick, the player whose hit killed it
(glassed_ai_boss_killer; none when the fire's did, however lately a player
hit it), and, the last of them, the boss's fall in the feed
(glassed_ai_boss_feed_due) */
static void glassed_ai_boss_death(
	long unit_index,
	struct unit_datum *unit,
	boolean fire)
{
	long players[MAXIMUM_ATTACKERS_PER_UNIT];
	long times[MAXIMUM_ATTACKERS_PER_UNIT];
	real damages[MAXIMUM_ATTACKERS_PER_UNIT];
	short index = glassed_ai_boss_index(unit_index);
	short attacker;
	short killer = NONE;
	long slot = NONE;

	if (index != NONE && glassed_ai.boss_death[index] == NONE)
	{
		glassed_ai.boss_death[index] = royale_match_time();
		if (unit)
		{
			object_get_origin(unit_index, &glassed_ai.boss_point[index]);
			for (attacker = 0; attacker < MAXIMUM_ATTACKERS_PER_UNIT; attacker++)
			{
				players[attacker] = unit->unit.attackers[attacker].object_index == NONE ? NONE :
					unit->unit.attackers[attacker].player_index;
				times[attacker] = (long)unit->unit.attackers[attacker].game_time_stamp;
				damages[attacker] = unit->unit.attackers[attacker].damage_inflicted;
			}
			killer = glassed_ai_boss_killer(players, times, damages, MAXIMUM_ATTACKERS_PER_UNIT,
				(long)unit->unit.time_of_death);
			slot = fire || killer == NONE ? NONE : glassed_ai_absolute(players[killer]);
		}
		platform_log("glassed ai: t%ld the boss: Hunter unit %ld died at match tick %ld, second %ld, killed by %s %ld;"
			" its body at (%.2f %.2f %.2f)%s; %d of %d dead", royale_match_time(), glassed_ai_absolute(unit_index),
			glassed_ai.boss_death[index], glassed_ai.boss_death[index] / TICKS_PER_SECOND,
			fire ? "the fire, player" : slot == NONE ? "no player" : "player", slot, glassed_ai.boss_point[index].x,
			glassed_ai.boss_point[index].y,
			glassed_ai.boss_point[index].z, glassed_ai_in_a_box(&glassed_ai.boss_point[index]) ? ", INSIDE a blocked box" :
				"", (int)glassed_ai_boss_dead(), (int)glassed_ai.boss_count);
		glassed_events_hunter(royale_rules_now(), glassed_ai_boss_dead(), glassed_ai.boss_count,
			fire ? "fire" : slot == NONE ? "other" : "player", slot, &glassed_ai.boss_point[index]);
	}
	if (glassed_ai_boss_feed_due(index != NONE, glassed_ai.boss_count, glassed_ai_boss_dead(), glassed_ai.boss_down))
	{
		glassed_ai.boss_down = TRUE;
		glassed_ai.boss_killer = slot;
		glassed_ai.boss_fire = fire;
		glassed_ai_boss_feed(unit_index, slot, fire);
		if (fire)
			glassed_events_prize(royale_rules_now(), "none", NULL, NONE, -1, &glassed_ai.boss_point[index]);
	}
}

/* (the host's, each tick) the boss's living units' places (and a walk into
a box, once), and once every one is dead the prize placed
(glassed_ai_boss_prize_due: none when the fire took the last) at the last
one's body, put out of any box */
static void glassed_ai_boss_tick(
	void)
{
	short index;
	short last;
	real_point3d point;
	real_point3d ground;
	char const *name;
	short moved;

	for (index = 0; index < glassed_ai.boss_count; index++)
	{
		struct unit_datum *unit = (struct unit_datum *)object_try_and_get_and_verify_type(glassed_ai.boss_unit[index],
			_object_mask_biped);

		if (glassed_ai.boss_death[index] != NONE || !unit || TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
			continue;
		object_get_origin(glassed_ai.boss_unit[index], &glassed_ai.boss_point[index]);
		if (!glassed_ai.boss_in_box[index] && glassed_ai_in_a_box(&glassed_ai.boss_point[index]))
		{
			glassed_ai.boss_in_box[index] = TRUE;
			platform_log("glassed ai: t%ld the boss's unit %ld walked into a blocked box at (%.2f %.2f %.2f) (players are"
				" pushed out of it, the AI is not)", royale_match_time(), glassed_ai_absolute(glassed_ai.boss_unit[index]),
				glassed_ai.boss_point[index].x, glassed_ai.boss_point[index].y, glassed_ai.boss_point[index].z);
		}
	}
	if (!glassed_ai_boss_prize_due(glassed_ai.boss_count, glassed_ai_boss_dead(), glassed_ai.prize_placed,
		glassed_ai.boss_fire))
	{
		return;
	}
	glassed_ai.prize_placed = TRUE;
	last = glassed_ai_boss_last();
	point = glassed_ai.boss_point[last == NONE ? 0 : last];
	moved = glassed_ai_out_of_boxes(&point);
	if (glassed_ai_ground(point.x, point.y, point.z + 1.0f, &ground) && fabsf(ground.z - point.z) < 3.0f)
		point = ground;
	glassed_ai.prize_point = point;
	glassed_ai.prize = royale_loot_place_prize(glassed_ai.boss_config->prize_tier,
		royale_match_seed() ^ GLASSED_AI_BOSS_PRIZE_SEED, &point, &name);
	if (glassed_ai.prize != NONE)
		glassed_ai.prize_since = royale_match_time();
	glassed_events_prize(royale_rules_now(), glassed_ai.prize != NONE ? "placed" : "none", name, NONE, 0, &point);
	platform_log("glassed ai: t%ld the boss's prize placed: object %ld %s (%s loot) at (%.2f %.2f %.2f)%s, at the body of"
		" unit %ld", royale_match_time(), glassed_ai_absolute(glassed_ai.prize), name,
		glassed_ai_tier_names[PIN(glassed_ai.boss_config->prize_tier, 0, (short)NUMBEROF(glassed_ai_tier_names) - 1)],
		point.x, point.y, point.z,
		moved == NONE ? " (STILL in a blocked box)" : moved > 0 ? " (put out of a blocked box)" : "",
		last == NONE ? NONE : glassed_ai_absolute(glassed_ai.boss_unit[last]));
}

/* (the host's, every 30 match seconds while the boss lives) the player on
the ground nearest a living unit of it, and how far, so a match whose
players never came near shows it */
static void glassed_ai_boss_second(
	long second)
{
	struct data_iterator iterator;
	struct player_datum *player;
	long nearest = NONE;
	real nearest_distance = 0.0f;
	short alive = 0;
	short index;

	if (second % GLASSED_AI_BOSS_NEAR_SECONDS != 0 || glassed_ai.boss_down)
		return;
	for (index = 0; index < glassed_ai.boss_count; index++)
	{
		if (glassed_ai.boss_death[index] != NONE)
			continue;
		alive++;
		data_iterator_new(&iterator, player_data);
		while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		{
			real_point3d origin;
			real distance;

			if (!glassed_ai_player_on_ground(iterator.datum_index, player, &origin))
				continue;
			distance = distance3d(&origin, &glassed_ai.boss_point[index]);
			if (nearest == NONE || distance < nearest_distance)
			{
				nearest = glassed_ai_absolute(iterator.datum_index);
				nearest_distance = distance;
			}
		}
	}
	if (nearest == NONE)
		platform_log("glassed ai: t%ld the boss near: %d alive, no player on the ground", royale_match_time(), (int)alive);
	else
		platform_log("glassed ai: t%ld the boss near: %d alive, the nearest player on the ground %ld, %.1f away",
			royale_match_time(), (int)alive, nearest, nearest_distance);
}

boolean glassed_ai_prize_place(
	real_point3d *place)
{
	struct object_datum *object = glassed_ai.prize != NONE ? object_try_and_get(glassed_ai.prize) : NULL;
	boolean taken = network_game_distributed_client() ? glassed_ai.host_prize_taken : glassed_ai.prize_taken;

	if (!glassed_ai_prize_marked(glassed_ai.prize != NONE, taken, object != NULL,
		object && object->object.parent_object_index != NONE))
	{
		return FALSE;
	}
	object_get_origin(glassed_ai.prize, place);
	return TRUE;
}

/* (every machine's, each tick) the prize's mark told on and off, once each,
and its line to each local player when it is due
(glassed_ai_prize_line_due) */
static void glassed_ai_prize_mark(
	void)
{
	real_point3d place;
	boolean marked = glassed_ai_prize_place(&place);
	short local_player_index;

	if (marked && !glassed_ai.mark_on_told)
	{
		glassed_ai.mark_on_told = TRUE;
		platform_log("glassed ai: t%ld the prize's mark on, at (%.2f %.2f %.2f)", royale_match_time(), place.x, place.y,
			place.z);
	}
	if (!marked && glassed_ai.mark_on_told && !glassed_ai.mark_off_told)
	{
		glassed_ai.mark_off_told = TRUE;
		platform_log("glassed ai: t%ld the prize's mark off", royale_match_time());
	}
	if (!glassed_ai_prize_line_due(royale_match_time(), glassed_ai.prize_since, marked, glassed_ai.prize_line_told))
		return;
	glassed_ai.prize_line_told = TRUE;
	for (local_player_index = 0; local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		if (local_player_get_player_index(local_player_index) != NONE)
			hud_print_message(local_player_index, L"THE HUNTERS' PRIZE IS ON THE GROUND");
	}
	platform_log("glassed ai: t%ld the prize's line: the Hunters' prize is on the ground", royale_match_time());
}

/* (every machine's, each tick) the prize: seen (a client's first sight of
it), and taken: held by a unit (its player told), or gone (the player
nearest where it lay, within 2, told as taking it) */
static void glassed_ai_prize_watch(
	void)
{
	struct object_datum *object;
	struct data_iterator iterator;
	struct player_datum *player;
	long nearest = NONE;
	real nearest_distance = 0.0f;

	if (glassed_ai.prize == NONE || glassed_ai.prize_taken)
		return;
	object = object_try_and_get(glassed_ai.prize);
	if (object && !glassed_ai.prize_seen)
	{
		glassed_ai.prize_seen = TRUE;
		if (network_game_distributed_client())
		{
			object_get_origin(glassed_ai.prize, &glassed_ai.prize_point);
			platform_log("glassed ai: t%ld the boss's prize seen: object %ld %s at (%.2f %.2f %.2f)", royale_match_time(),
				glassed_ai_absolute(glassed_ai.prize), tag_get_name(object->definition_index), glassed_ai.prize_point.x,
				glassed_ai.prize_point.y, glassed_ai.prize_point.z);
		}
	}
	if (object && object->object.parent_object_index == NONE)
		return;
	if (!object && !glassed_ai.prize_seen)
		return;
	glassed_ai.prize_taken = TRUE;
	if (object)
	{
		struct unit_datum *unit = (struct unit_datum *)object_try_and_get_and_verify_type(object->object.parent_object_index,
			_object_mask_unit);

		platform_log("glassed ai: t%ld the boss's prize taken: object %ld held by unit %ld, player %ld",
			royale_match_time(), glassed_ai_absolute(glassed_ai.prize), glassed_ai_absolute(object->object.parent_object_index),
			unit ? glassed_ai_absolute(unit->unit.player_index) : NONE);
		glassed_events_prize(royale_rules_now(), "taken", tag_get_name(object->definition_index),
			unit ? glassed_ai_absolute(unit->unit.player_index) : NONE, royale_match_time() - glassed_ai.prize_since,
			&glassed_ai.prize_point);
		return;
	}
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		real_point3d origin;
		real distance;

		if (!glassed_ai_living_player_unit(player))
			continue;
		object_get_origin(player->unit_index, &origin);
		distance = distance3d(&origin, &glassed_ai.prize_point);
		if (nearest == NONE || distance < nearest_distance)
		{
			nearest = glassed_ai_absolute(iterator.datum_index);
			nearest_distance = distance;
		}
	}
	if (nearest != NONE && nearest_distance <= 2.0f)
		platform_log("glassed ai: t%ld the boss's prize taken: object %ld used up, player %ld %.1f from it",
			royale_match_time(), glassed_ai_absolute(glassed_ai.prize), nearest, nearest_distance);
	else
		platform_log("glassed ai: t%ld the boss's prize gone: object %ld, no player within 2", royale_match_time(),
			glassed_ai_absolute(glassed_ai.prize));
	glassed_events_prize(royale_rules_now(), nearest != NONE && nearest_distance <= 2.0f ? "taken" : "gone", NULL,
		nearest != NONE && nearest_distance <= 2.0f ? nearest : NONE, royale_match_time() - glassed_ai.prize_since,
		&glassed_ai.prize_point);
}

/* (a client's, taking the host's state) the boss's units, each death the
host has noted (its match tick, the host's), the prize, and the fall in
the feed, unless it was already in the first state this machine took (a
late joiner's: old news, glassed_ai_boss_feed_taken) */
static void glassed_ai_boss_take(
	void)
{
	short index;

	glassed_ai.boss_count = 0;
	for (index = 0; index < GLASSED_AI_BOSS_UNITS; index++)
	{
		if (glassed_ai.state_boss_unit[index] == NONE)
			continue;
		glassed_ai.boss_unit[glassed_ai.boss_count] = glassed_ai.state_boss_unit[index];
		if (glassed_ai.boss_death[glassed_ai.boss_count] == NONE && glassed_ai.state_boss_death[index] != NONE)
		{
			glassed_ai.boss_death[glassed_ai.boss_count] = glassed_ai.state_boss_death[index];
			platform_log("glassed ai: t%ld the boss: Hunter unit %ld died at match tick %ld (the host's), second %ld",
				royale_match_time(), glassed_ai_absolute(glassed_ai.state_boss_unit[index]), glassed_ai.state_boss_death[index],
				glassed_ai.state_boss_death[index] / TICKS_PER_SECOND);
		}
		glassed_ai.boss_count++;
	}
	if (glassed_ai.prize == NONE && glassed_ai.state_prize != NONE)
	{
		glassed_ai.prize = glassed_ai.state_prize;
		glassed_ai.prize_placed = TRUE;
		/* (a number in this machine's first state is old news: no line) */
		if (glassed_ai.state_boss_taken)
			glassed_ai.prize_since = royale_match_time();
	}
	glassed_ai.host_prize_taken |= glassed_ai.state_prize_taken;
	if (glassed_ai.state_boss_down && !glassed_ai.boss_down)
	{
		short last = glassed_ai_boss_last();
		boolean news = glassed_ai_boss_feed_taken(glassed_ai.state_boss_down, glassed_ai.boss_down,
			glassed_ai.state_boss_taken);

		glassed_ai.boss_down = TRUE;
		glassed_ai.boss_killer = glassed_ai.state_boss_killer;
		glassed_ai.boss_fire = glassed_ai_boss_fire_took(glassed_ai.state_boss_down, glassed_ai.state_boss_killer,
			glassed_ai.state_prize);
		if (news)
			glassed_ai_boss_feed(last == NONE ? NONE : glassed_ai.boss_unit[last], glassed_ai.boss_killer,
				glassed_ai.boss_fire);
		else
		{
			platform_log("glassed ai: t%ld the boss fell before this machine's first state of it: no feed line",
				royale_match_time());
		}
	}
	glassed_ai.state_boss_taken = TRUE;
}

/* (the boss test, the host's, each match second) the test's player stood
beside the first living unit of the boss a second before its second; at it,
and for two seconds after while one lives, each living unit dealt a killing
hit as that player's; three seconds after, the player stood on the prize */
static void glassed_ai_boss_test_second(
	long second)
{
	struct glassed_ai_boss_test const *test = &glassed_ai.boss_test;
	struct data_iterator iterator;
	struct player_datum *player;
	short index;

	if (network_game_distributed_client() || second < test->second - 1 || second > test->second + 3)
		return;
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		if (glassed_ai_absolute(iterator.datum_index) == test->slot)
			break;
	}
	if (!player || !glassed_ai_living_player_unit(player))
	{
		platform_log("glassed ai: t%ld the boss test: player %ld not alive at second %ld", royale_match_time(), test->slot,
			second);
		return;
	}
	if (second == test->second - 1)
	{
		for (index = 0; index < glassed_ai.boss_count; index++)
		{
			struct unit_datum *unit = (struct unit_datum *)object_try_and_get_and_verify_type(glassed_ai.boss_unit[index],
				_object_mask_biped);
			short step;

			if (!unit || TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
				continue;
			for (step = 0; step < 36; step++)
			{
				real angle = (real)step * (2.0f * _pi / 36.0f);
				real_point3d spot;

				if (!glassed_ai_ground(unit->object.position.x + GLASSED_AI_BOSS_TEST_DISTANCE * cosf(angle),
					unit->object.position.y + GLASSED_AI_BOSS_TEST_DISTANCE * sinf(angle), unit->object.position.z + 4.0f,
					&spot) || fabsf(spot.z - unit->object.position.z) > 2.0f || glassed_ai_in_a_box(&spot))
				{
					continue;
				}
				glassed_ai_test_stand(player, &spot);
				platform_log("glassed ai: t%ld the boss test: player %ld stood at (%.2f %.2f %.2f), %.1f from Hunter unit %ld",
					royale_match_time(), test->slot, spot.x, spot.y, spot.z, GLASSED_AI_BOSS_TEST_DISTANCE,
					glassed_ai_absolute(glassed_ai.boss_unit[index]));
				return;
			}
		}
		platform_log("glassed ai: t%ld the boss test: no living Hunter with a spot beside it", royale_match_time());
		return;
	}
	if (second <= test->second + 2)
	{
		struct unit_datum *player_unit = unit_get(player->unit_index);

		for (index = 0; index < glassed_ai.boss_count; index++)
		{
			struct unit_datum *unit = (struct unit_datum *)object_try_and_get_and_verify_type(glassed_ai.boss_unit[index],
				_object_mask_biped);
			struct weapon_definition *weapon;
			struct damage_data damage;
			long weapon_index;
			long damage_index = NONE;
			real_vector3d direction;

			if (!unit || TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
				continue;
			weapon_index = player_unit->unit.current_weapon_index == NONE ? NONE :
				player_unit->unit.weapon_object_indices[player_unit->unit.current_weapon_index];
			if (weapon_index != NONE)
			{
				weapon = weapon_definition_get(object_get(weapon_index)->definition_index);
				damage_index = weapon->weapon.melee_attack_damage.index;
			}
			if (damage_index == NONE)
			{
				platform_log("glassed ai: t%ld the boss test: player %ld holds no weapon with a melee damage",
					royale_match_time(), test->slot);
				return;
			}
			damage_data_new(&damage, damage_index);
			damage.owner_player_index = iterator.datum_index;
			damage.owner_object_index = player->unit_index;
			damage.owner_team_index = player_unit->object.owner_team_index;
			damage.origin = unit->object.position;
			damage.epicenter = unit->object.position;
			direction.i = unit->object.position.x - player_unit->object.position.x;
			direction.j = unit->object.position.y - player_unit->object.position.y;
			direction.k = unit->object.position.z - player_unit->object.position.z;
			normalize3d(&direction);
			damage.direction = direction;
			damage.multiplier = GLASSED_AI_BOSS_TEST_MULTIPLIER;
			scenario_location_from_point(&damage.location, &damage.epicenter);
			/* (as a client's player's report is dealt: the host deals none of
			a client's player's hits but its reports) */
			network_damage_deal_as_report(&damage, glassed_ai.boss_unit[index]);
			platform_log("glassed ai: t%ld the boss test: player %ld hits Hunter unit %ld with %s x%.0f: h%.2f/%.2f dead %d",
				royale_match_time(), test->slot, glassed_ai_absolute(glassed_ai.boss_unit[index]), tag_get_name(damage_index),
				GLASSED_AI_BOSS_TEST_MULTIPLIER, unit->object.body_vitality, unit->object.shield_vitality,
				(int)TEST_FLAG(unit->object.damage_flags, _object_dead_bit));
		}
		return;
	}
	if (glassed_ai.prize != NONE && object_try_and_get(glassed_ai.prize))
	{
		glassed_ai_test_stand(player, &glassed_ai.prize_point);
		platform_log("glassed ai: t%ld the boss test: player %ld stood on the prize at (%.2f %.2f %.2f)", royale_match_time(),
			test->slot, glassed_ai.prize_point.x, glassed_ai.prize_point.y, glassed_ai.prize_point.z);
	}
	else
		platform_log("glassed ai: t%ld the boss test: no prize lying to stand on", royale_match_time());
}

/* the gametype's Covenant, each tick from the drop: the host draws and
places the squads, burns those behind the fire, and tells each unit's death
and each player's; every
machine (a client finding the units as they reach it) counts them at second
60 and at RESULTS, and in a network test logs each unit each second */
static void glassed_ai_covenant_tick(
	void)
{
	enum royale_phase phase = royale_phase();
	long second;

	if (phase < ROYALE_PHASE_INSERTION)
		return;
	second = royale_match_time() / TICKS_PER_SECOND;
	if (!network_game_distributed_client())
	{
		if (!glassed_ai.squads_drawn)
			glassed_ai_squads_place();
		if (glassed_ai.placed)
		{
			glassed_ai_fire();
			glassed_ai_deaths();
			glassed_ai_player_deaths();
		}
		if (glassed_ai.boss_count > 0)
			glassed_ai_boss_tick();
		if (glassed_ai.marines_placed)
		{
			glassed_ai_provoke_scan();
			if (!glassed_ai.fight)
				glassed_ai_fight_start(second);
			if (glassed_ai.fight)
				glassed_ai_fight_near(second);
			glassed_ai_fight_end(second);
			/* (a quiet fight with both sides alive: each told again) */
			if (glassed_ai.fight && glassed_ai_marines_retell(royale_match_time() - glassed_ai.hit_time,
				GLASSED_AI_FIGHT_QUIET_SECONDS * TICKS_PER_SECOND, !glassed_ai.fight_end_told))
			{
				glassed_ai.hit_time = royale_match_time();
				platform_log("glassed ai: t%ld second %ld the Marines' fight quiet for %d s: each side told of the other"
					" again", royale_match_time(), second, GLASSED_AI_FIGHT_QUIET_SECONDS);
				glassed_ai_fight_tell();
			}
		}
	}
	else if (second != glassed_ai.last_second)
		glassed_ai_find();
	if (second != glassed_ai.last_second)
	{
		if (network_test_hooks())
			glassed_ai_units_second(second);
		if (!network_game_distributed_client() && glassed_ai.placed)
			glassed_ai_hits();
		if (!network_game_distributed_client() && glassed_ai.marines_placed)
			glassed_ai_side_hits();
		if (!network_game_distributed_client() && glassed_ai.placed)
			glassed_ai_covenant_sight();
		if (glassed_ai.marines_test_on)
			glassed_ai_marines_test_second(second);
		if (glassed_ai.sight_test_on)
			glassed_ai_sight_test_second(second);
		if (glassed_ai.boss_test_on)
			glassed_ai_boss_test_second(second);
		if (!network_game_distributed_client() && glassed_ai.boss_count > 0)
			glassed_ai_boss_second(second);
		glassed_ai.last_second = second;
	}
	glassed_ai_prize_watch();
	glassed_ai_prize_mark();
	if (!glassed_ai.counted && second >= GLASSED_AI_COUNT_SECOND)
	{
		glassed_ai.counted = TRUE;
		glassed_ai_count_line("at second 60");
	}
	if (!glassed_ai.results_logged && phase == ROYALE_PHASE_RESULTS)
	{
		glassed_ai.results_logged = TRUE;
		glassed_ai_count_line("at results");
	}
}

short glassed_ai_covenant_units(
	long const **units)
{
	*units = glassed_ai.tracked_unit;
	return glassed_ai.covenant ? glassed_ai.tracked_count : 0;
}

short glassed_ai_boss_places(
	real_point3d *places,
	boolean *living,
	short maximum)
{
	short count = 0;
	short index;

	for (index = 0; royale_glassed() && index < glassed_ai.boss_count && index < GLASSED_AI_BOSS_UNITS &&
		index < maximum; index++)
	{
		struct unit_datum *unit = NULL;

		places[index].x = places[index].y = places[index].z = 0.0f;
		living[index] = FALSE;
		count = (short)(index + 1);
		if (glassed_ai.boss_unit[index] != NONE && glassed_ai.boss_death[index] == NONE)
			unit = (struct unit_datum *)object_try_and_get_and_verify_type(glassed_ai.boss_unit[index], _object_mask_unit);
		if (!unit || TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
			continue;
		object_get_origin(glassed_ai.boss_unit[index], &places[index]);
		living[index] = TRUE;
	}
	return count;
}

boolean glassed_ai_marines_turned_on(
	long player_index)
{
	return glassed_ai.marines && player_index != NONE &&
		glassed_ai_provoked(glassed_ai.provoked, glassed_ai_absolute(player_index));
}

short glassed_ai_team_is_enemy(
	short our_team_index,
	short other_team_index)
{
	if (!glassed_ai.marines)
		return NONE;
	return glassed_ai_marines_enemy(our_team_index, other_team_index, glassed_ai.fight, glassed_ai.provoked);
}

void glassed_ai_damage(
	short attacker_team_index,
	long object_index,
	real *damage)
{
	struct object_datum *object;
	real share;
	short group;
	boolean held;

	if (!glassed_ai.marines || !glassed_ai.marines_config || attacker_team_index == NONE ||
		(object = object_try_and_get(object_index)) == NULL)
	{
		return;
	}
	/* (a hit on what a unit holds hurts the unit: it is judged by the unit) */
	while (object->object.parent_object_index != NONE && !unit_try_and_get(object_index))
	{
		object_index = object->object.parent_object_index;
		object = object_get(object_index);
	}
	/* (held: with no player near, the AI's hits on the two groups do nothing) */
	group = glassed_ai_unit_group(object_index);
	held = glassed_ai_marines_hit_held(glassed_ai.marines_placed && glassed_ai_marines_held(royale_match_time(),
		glassed_ai.near_time, GLASSED_AI_FIGHT_LINGER_SECONDS * TICKS_PER_SECOND), attacker_team_index,
		object->object.owner_team_index, group == _glassed_ai_group_marines || group == _glassed_ai_group_fought);
	share = glassed_ai_marines_damage(attacker_team_index, object->object.owner_team_index,
		glassed_ai_marines_enemy(attacker_team_index, object->object.owner_team_index, glassed_ai.fight, glassed_ai.provoked),
		glassed_ai.marines_config->ai_damage, held);
	*damage *= share;
	if ((attacker_team_index == GLASSED_AI_TEAM_MARINES && object->object.owner_team_index == GLASSED_AI_TEAM_COVENANT) ||
		(attacker_team_index == GLASSED_AI_TEAM_COVENANT && object->object.owner_team_index == GLASSED_AI_TEAM_MARINES))
	{
		short side = attacker_team_index == GLASSED_AI_TEAM_MARINES ? 0 : 1;

		glassed_ai.side_hits[side]++;
		glassed_ai.side_damage[side] += *damage;
	}
}

void glassed_ai_unit_drops(
	long unit_index)
{
	struct unit_datum *unit;
	short slot;
	short type;

	if (!glassed_ai.covenant || network_game_distributed_client() || !glassed_ai_is_tracked(unit_index) ||
		(unit = unit_try_and_get(unit_index)) == NULL)
	{
		return;
	}
	for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
	{
		long weapon_index = unit->unit.weapon_object_indices[slot];
		struct weapon_datum *weapon = weapon_index != NONE ? weapon_try_and_get(weapon_index) : NULL;
		struct weapon_definition *definition;
		short loot_loaded;
		short loot_total;
		short magazine;
		boolean battery = TRUE;

		if (!weapon)
			continue;
		if (!royale_loot_weapon_rounds(weapon->definition_index, &loot_loaded, &loot_total))
		{
			platform_log("glassed ai: t%ld unit %ld drops %s: not one of the loot's weapons, left as it is",
				royale_match_time(), glassed_ai_absolute(unit_index), tag_get_name(weapon->definition_index));
			continue;
		}
		definition = weapon_definition_get(weapon->definition_index);
		for (magazine = 0; magazine < MIN(definition->weapon.magazines.count, NUMBEROF(weapon->weapon.magazines)); magazine++)
		{
			struct weapon_magazine_definition const *magazine_definition =
				TAG_BLOCK_GET_ELEMENT(&definition->weapon.magazines, magazine, struct weapon_magazine_definition);
			short loaded = weapon->weapon.magazines[magazine].rounds_loaded;
			short total = weapon->weapon.magazines[magazine].rounds_total;

			if (magazine_definition->rounds_loaded_maximum <= 0 && magazine_definition->rounds_total_maximum <= 0)
				continue;
			battery = FALSE;
			weapon->weapon.magazines[magazine].rounds_loaded = glassed_ai_drop_rounds(loaded, loot_loaded);
			weapon->weapon.magazines[magazine].rounds_total = glassed_ai_drop_rounds(total, loot_total);
			platform_log("glassed ai: t%ld unit %ld drops %s: rationed to the loot's, loaded %d to %d (the loot's %d), in"
				" reserve %d to %d (the loot's %d)%s", royale_match_time(), glassed_ai_absolute(unit_index),
				tag_get_name(weapon->definition_index), (int)loaded, (int)weapon->weapon.magazines[magazine].rounds_loaded,
				(int)loot_loaded, (int)total, (int)weapon->weapon.magazines[magazine].rounds_total, (int)loot_total,
				weapon->weapon.magazines[magazine].rounds_loaded > loot_loaded ||
					weapon->weapon.magazines[magazine].rounds_total > loot_total ? ", over the loot's" : "");
		}
		if (battery)
		{
			real age = weapon->weapon.age;

			weapon->weapon.age = glassed_ai_drop_age(age);
			platform_log("glassed ai: t%ld unit %ld drops %s: rationed to the loot's, charge used %.2f to %.2f (the loot's"
				" %.2f)%s", royale_match_time(), glassed_ai_absolute(unit_index), tag_get_name(weapon->definition_index),
				age, weapon->weapon.age, GLASSED_AI_DROP_AGE, weapon->weapon.age < GLASSED_AI_DROP_AGE ? ", over the loot's" :
				"");
		}
	}
	for (type = 0; type < NUMBER_OF_UNIT_GRENADE_TYPES; type++)
	{
		short held = unit->unit.grenade_counts[type];

		if (held <= 0)
			continue;
		unit->unit.grenade_counts[type] = (char)glassed_ai_drop_grenades(held);
		platform_log("glassed ai: t%ld unit %ld drops grenades of type %d: rationed to the loot's, %d to %d (the loot's"
			" %d)%s", royale_match_time(), glassed_ai_absolute(unit_index), (int)type, (int)held,
			(int)unit->unit.grenade_counts[type], GLASSED_AI_DROP_GRENADES,
			unit->unit.grenade_counts[type] > GLASSED_AI_DROP_GRENADES ? ", over the loot's" : "");
	}
}

/* a value of four bytes in the state (low byte first; NONE as all ones) */
static void glassed_ai_write_four(
	byte *buffer,
	long value)
{
	unsigned long bits = (unsigned long)value;

	buffer[0] = (byte)(bits & 0xFF);
	buffer[1] = (byte)((bits >> 8) & 0xFF);
	buffer[2] = (byte)((bits >> 16) & 0xFF);
	buffer[3] = (byte)((bits >> 24) & 0xFF);
}

static long glassed_ai_read_four(
	byte const *buffer)
{
	unsigned long bits = (unsigned long)buffer[0] | ((unsigned long)buffer[1] << 8) | ((unsigned long)buffer[2] << 16) |
		((unsigned long)buffer[3] << 24);

	return bits == 0xFFFFFFFFUL ? NONE : (long)bits;
}

long glassed_ai_write_network_state(
	byte *buffer,
	long size)
{
	byte *boss = buffer + 1 + GLASSED_AI_PROVOKED_BYTES;
	short index;

	if (size < 1 + GLASSED_AI_PROVOKED_BYTES + GLASSED_AI_BOSS_STATE_BYTES)
		return 0;
	buffer[0] = glassed_ai.fight ? 1 : 0;
	csmemcpy(buffer + 1, glassed_ai.provoked, GLASSED_AI_PROVOKED_BYTES);
	/* (the boss's: its fall, the killer, the prize, its units and deaths) */
	boss[0] = (byte)((glassed_ai.boss_down ? GLASSED_AI_BOSS_STATE_FELL : 0) |
		(glassed_ai.boss_down && glassed_ai.prize != NONE && glassed_ai.prize_taken ? GLASSED_AI_BOSS_STATE_TAKEN : 0));
	boss[1] = (byte)(glassed_ai.boss_killer == NONE ? 0 : glassed_ai.boss_killer + 1);
	glassed_ai_write_four(boss + 2, glassed_ai.prize);
	for (index = 0; index < GLASSED_AI_BOSS_UNITS; index++)
	{
		glassed_ai_write_four(boss + 6 + index * 8, index < glassed_ai.boss_count ? glassed_ai.boss_unit[index] : NONE);
		glassed_ai_write_four(boss + 10 + index * 8, index < glassed_ai.boss_count ? glassed_ai.boss_death[index] : NONE);
	}
	return 1 + GLASSED_AI_PROVOKED_BYTES + GLASSED_AI_BOSS_STATE_BYTES;
}

long glassed_ai_read_network_state(
	byte const *buffer,
	long size)
{
	byte const *boss = buffer + 1 + GLASSED_AI_PROVOKED_BYTES;
	short index;

	if (size < 1 + GLASSED_AI_PROVOKED_BYTES + GLASSED_AI_BOSS_STATE_BYTES || buffer[0] > 1 ||
		boss[0] > (GLASSED_AI_BOSS_STATE_FELL | GLASSED_AI_BOSS_STATE_TAKEN) || boss[1] > ROYALE_MAXIMUM_PLAYERS)
	{
		return NONE;
	}
	/* (a prize is taken only of a fall that left one) */
	if ((boss[0] & GLASSED_AI_BOSS_STATE_TAKEN) &&
		(!(boss[0] & GLASSED_AI_BOSS_STATE_FELL) || glassed_ai_read_four(boss + 2) == NONE))
	{
		return NONE;
	}
	glassed_ai.state_read = TRUE;
	glassed_ai.state_fight = buffer[0] != 0;
	csmemcpy(glassed_ai.state_provoked, buffer + 1, GLASSED_AI_PROVOKED_BYTES);
	glassed_ai.state_boss_down = (boss[0] & GLASSED_AI_BOSS_STATE_FELL) != 0;
	glassed_ai.state_prize_taken = (boss[0] & GLASSED_AI_BOSS_STATE_TAKEN) != 0;
	glassed_ai.state_boss_killer = boss[1] == 0 ? NONE : (long)boss[1] - 1;
	glassed_ai.state_prize = glassed_ai_read_four(boss + 2);
	for (index = 0; index < GLASSED_AI_BOSS_UNITS; index++)
	{
		glassed_ai.state_boss_unit[index] = glassed_ai_read_four(boss + 6 + index * 8);
		glassed_ai.state_boss_death[index] = glassed_ai_read_four(boss + 10 + index * 8);
	}
	return 1 + GLASSED_AI_PROVOKED_BYTES + GLASSED_AI_BOSS_STATE_BYTES;
}

void glassed_ai_take_network_state(
	void)
{
	boolean changed = FALSE;
	long slot;

	if (!glassed_ai.state_read)
		return;
	glassed_ai.state_read = FALSE;
	if (glassed_ai.covenant)
		glassed_ai_boss_take();
	if (!glassed_ai.marines)
		return;
	if (glassed_ai.state_fight && !glassed_ai.fight)
	{
		glassed_ai.fight = TRUE;
		changed = TRUE;
		platform_log("glassed ai: t%ld the host's state: the Marines' fight on", royale_match_time());
	}
	for (slot = 0; slot < GLASSED_AI_TEAM_SLOTS; slot++)
	{
		if (glassed_ai_provoked(glassed_ai.state_provoked, slot) && !glassed_ai_provoked(glassed_ai.provoked, slot))
		{
			glassed_ai.provoked[slot >> 3] |= (unsigned char)(1 << (slot & 7));
			changed = TRUE;
			platform_log("glassed ai: t%ld the host's state: the Marines turned on player %ld", royale_match_time(), slot);
		}
	}
	if (changed)
		ai_update_team_status();
}

boolean royale_map_ai_off(
	void)
{
	return royale_map_mode() && !(royale_glassed() && glassed_ai.on);
}

long glassed_ai_free_for_all_team(
	long slot)
{
	long team;

	if (!(royale_glassed() && glassed_ai.on))
		return slot;
	team = glassed_ai_player_team(slot);
	if (team != NONE)
		return team;
	if (!glassed_ai.team_slots_told)
	{
		glassed_ai.team_slots_told = TRUE;
		platform_log("glassed ai: slot %ld refused a team past the AI's: the test's teams (%d + slot) stop at slot %d,"
			" so it keeps team %ld, which slot %ld's may be too", slot, GLASSED_AI_PLAYER_TEAM_FIRST,
			GLASSED_AI_TEAM_SLOTS - 1, slot, slot - GLASSED_AI_PLAYER_TEAM_FIRST);
	}
	return slot;
}

/* the test's switches at the new map: TRUE when the test is taken (on, on
this one machine), FALSE when it is refused (told: then the gametype
decides) */
static boolean glassed_ai_test_take(
	char const *test_value,
	char const *kill_value,
	boolean covenant)
{
	struct glassed_ai_test test;
	long kill_seconds = 0;
	char shown[GLASSED_AI_SHOWN_MAXIMUM + 1];
	boolean cut;
	struct network_game_server *server;
	long remote;
	/* (what a refused test leaves: the gametype's) */
	char const *left = covenant ? "this machine plays the gametype's Covenant, as the other machines do" :
		"this machine keeps the AI off and each player on its slot's team";

	if (network_game_distributed_client())
	{
		platform_log("glassed ai: HALO_GLASSED_AI_TEST ignored on a client of a distributed game: the test is the host's"
			" alone; %s", left);
		return FALSE;
	}
	/* (and a host with a client: a client cannot learn the host's switch, so
	the host keeps the teams the client puts its players on) */
	server = global_network_game_server_get();
	remote = server ? network_game_server_port_remote_machine_count(server, FALSE) : 0;
	if (remote > 0)
	{
		platform_log("glassed ai: HALO_GLASSED_AI_TEST ignored: %ld other machine%s in this game, and the test is one"
			" machine's; %s", remote, remote == 1 ? "" : "s", covenant ? left :
			"the AI stays off and each player on its slot's team, as on the other machines");
		return FALSE;
	}
	if (!glassed_ai_test_parse(test_value, &test))
	{
		cut = glassed_ai_shown(test_value, shown);
		platform_log("glassed ai: HALO_GLASSED_AI_TEST refused (%s%s): off, none, or a name of 1 to %d letters, digits"
			" and _ with :<0 to %d seconds> if wanted; %s", shown, cut ? "..." : "", GLASSED_AI_TEST_NAME_MAXIMUM,
			GLASSED_AI_TEST_MAXIMUM_DELAY, covenant ? "the gametype's Covenant is played" : "the test is off");
		return FALSE;
	}
	if (kill_value && !glassed_ai_kill_parse(kill_value, &kill_seconds))
	{
		cut = glassed_ai_shown(kill_value, shown);
		platform_log("glassed ai: HALO_GLASSED_AI_KILL refused (%s%s): whole seconds %d to %d; %s", shown,
			cut ? "..." : "", GLASSED_AI_KILL_MINIMUM, GLASSED_AI_KILL_MAXIMUM,
			covenant ? "the gametype's Covenant is played" : "the test is off");
		return FALSE;
	}
	glassed_ai.on = TRUE;
	glassed_ai.test = test;
	glassed_ai.kill_seconds = kill_seconds;
	if (test.place && kill_seconds)
	{
		platform_log("glassed ai: test on: encounter %s %ld s into play, kill %ld s after the placement",
			test.encounter, test.delay_seconds, kill_seconds);
	}
	else if (test.place)
		platform_log("glassed ai: test on: encounter %s %ld s into play, kill off", test.encounter, test.delay_seconds);
	else
	{
		platform_log("glassed ai: test on: none (the gate open, nothing placed), kill %s",
			kill_seconds ? "set, unused" : "off");
	}
	return TRUE;
}

void glassed_ai_new_map(
	void)
{
	char const *test_value;
	char const *kill_value;
	char const *marines_value;
	char const *sight_value;
	char const *boss_value;
	struct glassed_ai_test test;
	struct glassed_ai_marines_test marines_test;
	boolean covenant;
	boolean marines;
	char shown[GLASSED_AI_SHOWN_MAXIMUM + 1];

	glassed_ai_clear();
	if (!royale_glassed())
		return;
	test_value = royale_test_setting("HALO_GLASSED_AI_TEST");
	kill_value = royale_test_setting("HALO_GLASSED_AI_KILL");
	covenant = !TEST_FLAG(game_variant_options_get()->glassed_left_out, _glassed_left_out_covenant_bit);
	/* (a test's off: no AI at all, whatever the gametype says, and not a
	line, so a game with it logs as a Glassed game did before the
	Covenant) */
	if (test_value && glassed_ai_test_parse(test_value, &test) && test.off)
		return;
	if (test_value && glassed_ai_test_take(test_value, kill_value, covenant))
		return;
	if (!covenant)
		return;
	glassed_ai.on = TRUE;
	glassed_ai.covenant = TRUE;
	/* (royale.c reads the island file just after this: the squads it lists
	are counted at the drop) */
	platform_log("glassed ai: the Covenant on (the gametype's COVENANT): the AI's gate open, each player on team %d +"
		" slot; %s %d or more of the island file's squads at the drop", GLASSED_AI_PLAYER_TEAM_FIRST,
		network_game_distributed_client() ? "the host draws and places" : "this machine draws and places",
		GLASSED_AI_SQUADS_DRAWN);
	/* (the sight test, with the Covenant: the host stands its player, on
	every machine of a run) */
	sight_value = royale_test_setting("HALO_GLASSED_SIGHT_TEST");
	if (sight_value && glassed_ai_sight_test_parse(sight_value, &glassed_ai.sight_test))
	{
		glassed_ai.sight_test_on = TRUE;
		platform_log("glassed ai: the sight test on: player %ld stood near a guard %s from second %ld",
			glassed_ai.sight_test.slot, glassed_ai.sight_test.cover ? "behind cover" : "in its plain view",
			glassed_ai.sight_test.second);
	}
	else if (sight_value)
	{
		boolean cut = glassed_ai_shown(sight_value, shown);

		platform_log("glassed ai: HALO_GLASSED_SIGHT_TEST refused (%s%s): <slot>:<second>:open or"
			" <slot>:<second>:cover; no sight test", shown, cut ? "..." : "");
	}
	/* (the boss test, with the Covenant: the host deals its hits, on every
	machine of a run) */
	boss_value = royale_test_setting("HALO_GLASSED_BOSS_TEST");
	if (boss_value && glassed_ai_boss_test_parse(boss_value, &glassed_ai.boss_test))
	{
		glassed_ai.boss_test_on = TRUE;
		platform_log("glassed ai: the boss test on: player %ld kills the boss at second %ld", glassed_ai.boss_test.slot,
			glassed_ai.boss_test.second);
	}
	else if (boss_value)
	{
		boolean cut = glassed_ai_shown(boss_value, shown);

		platform_log("glassed ai: HALO_GLASSED_BOSS_TEST refused (%s%s): <slot>:<second>; no boss test", shown,
			cut ? "..." : "");
	}
	/* (the Marines, with the Covenant alone: HALO_GLASSED_MARINES_TEST=off
	leaves them out whatever the gametype says, with no line, on every
	machine of a run, so it logs as a Glassed game did before them) */
	marines = !TEST_FLAG(game_variant_options_get()->glassed_left_out, _glassed_left_out_marines_bit);
	marines_value = royale_test_setting("HALO_GLASSED_MARINES_TEST");
	if (marines_value && !glassed_ai_marines_test_parse(marines_value, &marines_test))
	{
		boolean cut = glassed_ai_shown(marines_value, shown);

		platform_log("glassed ai: HALO_GLASSED_MARINES_TEST refused (%s%s): off, or <slot>:<watch>:<step>[:<provoke>]"
			" match seconds; the gametype's Marines are played", shown, cut ? "..." : "");
	}
	else if (marines_value && marines_test.off)
		marines = FALSE;
	else if (marines_value && marines)
	{
		glassed_ai.marines_test_on = TRUE;
		glassed_ai.marines_test = marines_test;
		platform_log("glassed ai: the Marines' test on: player %ld watches from second %ld, steps in at %ld, hits a"
			" Marine at %ld", marines_test.slot, marines_test.watch_second, marines_test.step_second,
			marines_test.provoke_second);
	}
	if (!marines)
		return;
	glassed_ai.marines = TRUE;
	platform_log("glassed ai: the Marines on (the gametype's MARINES): %s the island file's Marines and the squad they"
		" fight at the drop; enemies of that squad from two seconds into it, the fight held until a person is near, and"
		" of a player only once that player hurts one",
		network_game_distributed_client() ? "the host places" : "this machine places");
	platform_log("glassed ai: the Marines' fight starts at the drop and is held until a person is near (bots count only"
		" in a match with no people)");
}

void glassed_ai_reset(
	void)
{
	glassed_ai_clear();
}

void glassed_ai_tick(
	void)
{
	long time = royale_match_time();

	if (glassed_ai.covenant)
	{
		glassed_ai_covenant_tick();
		return;
	}
	if (!glassed_ai.on || network_game_distributed_client() || royale_phase() < ROYALE_PHASE_PLAY)
		return;
	if (!glassed_ai.test.place)
	{
		if ((time - royale_play_start_time()) % TICKS_PER_SECOND == 0)
			glassed_ai_count_actors();
		return;
	}
	if (!glassed_ai.tried && time >= royale_play_start_time() + glassed_ai.test.delay_seconds * TICKS_PER_SECOND)
	{
		glassed_ai.tried = TRUE;
		glassed_ai_place();
	}
	if (!glassed_ai.placed)
		return;
	glassed_ai_deaths();
	glassed_ai_player_deaths();
	if (glassed_ai.kill_seconds && !glassed_ai.killed &&
		time >= glassed_ai.placed_time + glassed_ai.kill_seconds * TICKS_PER_SECOND &&
		(time - glassed_ai.placed_time) % TICKS_PER_SECOND == 0)
	{
		glassed_ai_kill();
	}
	if (glassed_ai.killed)
		glassed_ai_kill_after(time);
	if (time > glassed_ai.placed_time && (time - glassed_ai.placed_time) % TICKS_PER_SECOND == 0)
		glassed_ai_second();
	if (!glassed_ai.results_logged && royale_phase() >= ROYALE_PHASE_RESULTS)
	{
		short tracked;
		short alive = 0;

		glassed_ai.results_logged = TRUE;
		for (tracked = 0; tracked < glassed_ai.tracked_count; tracked++)
			alive += !glassed_ai.tracked_ended[tracked];
		platform_log("glassed ai: results at match tick %ld: %d alive %d dead", time, (int)alive,
			(int)(glassed_ai.tracked_count - alive));
	}
}
