/* glassed_ai.h: the level's own AI in a Glassed game: the Covenant's squads,
and a test on one machine (port/linux/game/glassed_ai.c)

A campaign level played as a multiplayer map has no AI (royale_map.h). A
Glassed game whose gametype's COVENANT is on (the default) opens the AI's
update again on every machine, and puts every player on a team of their
own past the AI's; its host places three to five of the island file's
squads (more in a game of more than 8 players) at the drop. Every machine
reads the gametype alike, so they agree. A Glassed game in a network test with HALO_GLASSED_AI_TEST set to none or an
encounter does the same on that machine alone, its host placing that
encounter in place of the squads; set to off, no AI at all. Every other
game keeps the AI off and the players' teams as before.

The test's rule: the test is one machine's, so host and client never
disagree on a player's team. A client of a distributed game refuses its own
HALO_GLASSED_AI_TEST (one log line): its switch never sets a team the host
did not. Nothing on the wire carries the host's switch to a client, so a
host with another machine in its game at the new map refuses the test too
(one line), and every machine plays as the gametype says. A machine that
joins after the new map is not looked for: the test's runs have no such
join. */
#ifndef HALO_GLASSED_AI_H
#define HALO_GLASSED_AI_H

#include "cseries.h"
#include "math/real_math.h"

/* game.c's gate of the AI's update (the host) and of the drive of the
host's actors' units (a client): TRUE in the Royale map mode, unless the
game is Glassed and its Covenant or the AI test is on */
boolean royale_map_ai_off(void);
/* royale.c's new map, after its settings: the gametype's Covenant and the
test's switches read, in a Glassed game alone */
void glassed_ai_new_map(void);
/* royale_reset: no later game keeps the test */
void glassed_ai_reset(void);
/* the end of royale_update, each tick: nothing unless the Covenant or the
test is on */
void glassed_ai_tick(void);
/* game_engine.c's free-for-all team of a player's slot: the slot, but
10 + slot in a Glassed game whose Covenant or test is on, so no player is
on the Covenant's team (glassed_ai_rules.h); a slot past those teams keeps
its own, told once */
long glassed_ai_free_for_all_team(long slot);
/* bots.c's: the Covenant's units this machine follows in a Glassed game
whose Covenant is on (dead ones too: bots check), and how many; none in any
other game, the test's included */
short glassed_ai_covenant_units(long const **units);
/* (glassed_screen.c's map) the boss's units, each one's place and whether
it lives now (every machine's: a client's from the host's state), by the
unit's own index (0 the first Hunter), at most maximum; how many */
short glassed_ai_boss_places(real_point3d *places, boolean *living, short maximum);
/* (glassed_screen.c's map) where the boss's prize lies, while it is marked
(glassed_ai_prize_marked: on every machine, a client's by the host's word of
its taking); FALSE (nothing set) when it is not */
boolean glassed_ai_prize_place(real_point3d *place);
/* the followed units' groups: a Covenant squad, the squad the Marines fight,
the Marines, the boss */
enum
{
	_glassed_ai_group_squad = 0,
	_glassed_ai_group_fought,
	_glassed_ai_group_marines,
	_glassed_ai_group_boss,
	NUMBER_OF_GLASSED_AI_GROUPS
};
/* the group of one of the followed units (dead ones too), NONE for any other
object */
short glassed_ai_unit_group(long object_index);
/* bots.c's: the Marines have turned on the player (a Glassed game's Marines
on, and the player has hurt one) */
boolean glassed_ai_marines_turned_on(long player_index);
/* game_allegiance.c's game_team_is_enemy: the Marines' say, NONE for none
(none outside a Glassed game whose Marines are on): the Marines and the
Covenant not enemies until their fight starts (two seconds into the drop), nor the Marines and a player
until that player hurts one */
short glassed_ai_team_is_enemy(short our_team_index, short other_team_index);
/* damage.c's (the host's, which deals all damage): a hit by either side's
AI on the other's scaled to the island file's share, and counted; a
Marine's stray hit on what is not its enemy none; and, while the fight is
held (no person near), any AI's hit on either group none (counted still) */
void glassed_ai_damage(short attacker_team_index, long object_index, real *damage);
/* royale.c's network state, a Glassed game's: the Marines' fight and the
players they have turned on, the host's written (the bytes, 0 if size is
too small), a client's read (the bytes, NONE if not valid), and taken once
the whole state is */
/* (units.c's unit_died, before the unit drops what it holds: the host's)
a followed unit's weapons and grenades rationed as Glassed's loot is, with
a line each; nothing for any other unit, nor outside a Glassed game's
Covenant */
void glassed_ai_unit_drops(long unit_index);
long glassed_ai_write_network_state(byte *buffer, long size);
long glassed_ai_read_network_state(byte const *buffer, long size);
void glassed_ai_take_network_state(void);

#endif
