/* duel.h: Duel, a mode of free for all Slayer (port/linux/game/duel.c) */
#ifndef HALO_DUEL_H
#define HALO_DUEL_H

struct game_engine;
struct dead_camera;

/* Duel is offered here: game.duel, an experimental setting (off by
default), on. Off, no menu or gametype list has it */
boolean duel_enabled(void);
/* a Duel game may be played here: a GOAT H1 Standard game (or a game of
this machine alone) whose host has game.duel on (a client and a film take
the host's game as it is) */
boolean duel_allowed(void);
/* the game being played is Duel's */
boolean duel_active(void);
/* Slayer's engine with Duel's rules (game_modes_engine) */
struct game_engine *duel_engine_get(struct game_engine const *slayer);
/* whether the host spawns a player now (game_engine_should_spawn_player):
only a round's two fighters, once each, in the fight */
boolean duel_should_spawn(long player_index);
/* a Duel game still has a player: the one left alone waits for the next
opponent, so the others' quitting does not end the game
(game_engine_should_end_game) */
boolean duel_waits_for_opponent(void);
/* a player of a Duel game with no unit, waiting or out of the round, who
watches (director.c's dead camera, dead_spectate.c) */
boolean duel_player_waiting(long player_index);
/* one of the two of a round in its countdown or its fight, whose leaving would
void it (the server's bots, network_server_manager.c). FALSE in every other
game */
boolean duel_player_in_round(long player_index);
/* the dead camera of a player who watches with no unit to watch (director.c):
in a Duel game, if it has no body to look at either, it looks at the
round's first start (the host's) or the map's first Slayer start, at the
height of a standing body's middle, not at the world's origin */
void duel_dead_camera(struct dead_camera *camera);
/* the message a death prints on the dead player's HUD
(game_engine_player_killed): none for Duel's own end of a unit between
rounds or at a time up, which the game would print as a suicide; else
message */
long duel_death_message(long dead_player_index, long killing_player_index, long killing_object_index, long message);
/* each local player's HUD (hud.c): the round, the opponent, the place in
line, the round's end */
void duel_draw(short local_player_index);
/* the distributed netcode (game_engine_write_network_state): Slayer's state,
then the rounds and the line, then their clock, which is no change */
long duel_write_network_state(byte *buffer, long size);
long duel_network_state_clock_size(void);
boolean duel_read_network_state(byte const *buffer, long size, boolean first);

#endif
