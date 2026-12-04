/*
ALLY_WEAPON_SWAP.H

Halo 2's weapon swap with an ally in the campaign (ally_weapon_swap.c): a
player on foot facing an armed ally holds the action button, and the two
trade the weapons in their hands.
*/

#ifndef ALLY_WEAPON_SWAP_H
#define ALLY_WEAPON_SWAP_H

/* ---------- prototypes/ALLY_WEAPON_SWAP.C */

/* whether the player can swap weapons with the unit beside them (players.c's
examination of a nearby biped): the rule on, the campaign, both on foot and
armed, the unit an AI ally the player faces, their weapons not the same */
boolean ally_weapon_swap_offered(long player_index, long unit_index);
/* the action button held out on the ally (players.c's
player_handle_weapon_swap), where this machine decides the game: the swap;
the weapon the player took, NONE if none */
long ally_weapon_swap_held(long player_index, long unit_index);
/* (a test: the console's "ally_swap_test") the first player stood beside
the nearest armed AI ally, facing it, in a game of this computer's;
"ally_swap_test check" logs what the player is offered */
boolean ally_weapon_swap_test(char const *arguments);

#endif
