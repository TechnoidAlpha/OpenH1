/* glassed_ai.h: the level's own AI in a Glassed game: the Covenant's squads,
and a test on one machine (port/linux/game/glassed_ai.c)

A campaign level played as a multiplayer map has no AI (royale_map.h). A
Glassed game whose gametype's COVENANT is on (the default) opens the AI's
update again on every machine, and puts every player on a team of their
own past the AI's; its host places three of the island file's squads at
the drop. Every machine reads the gametype alike, so they agree. A Glassed
game in a network test with HALO_GLASSED_AI_TEST set to none or an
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

#endif
