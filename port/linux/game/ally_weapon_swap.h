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
/* the label a unit's animations hold the weapon by in the seat (units.c,
where it asks weapon_get_label's): the weapon's own, but for a swap's weapon
in an ally's hands that the seat has none for, a stand-in's the seat has */
char const *ally_weapon_swap_weapon_label(long unit_index, long weapon_index, char const *label, char const *seat_label);
/* (a test: the console's "ally_swap_test") the first player stood beside
the nearest armed AI ally, facing it, in a game of this computer's;
"ally_swap_test check" logs what the player is offered and what each holds,
"ally_swap_test swap" swaps as the held button does, "ally_swap_test give
<name>" gives the player the weapon whose tag's name has it, and
"ally_swap_test look" stands the player back from that ally, facing it */
boolean ally_weapon_swap_test(char const *arguments);

#endif
