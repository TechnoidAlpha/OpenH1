/* duel.h: Duel, a mode of free for all Slayer (port/linux/game/duel.c) */
#ifndef HALO_DUEL_H
#define HALO_DUEL_H

/* Duel is offered here: game.duel, an experimental setting (off by
default), on. Off, no menu or gametype list has it */
boolean duel_enabled(void);
/* a Duel game may be played here: a GOAT H1 Standard game (or a game of
this machine alone) whose host has game.duel on (a client and a film take
the host's game as it is) */
boolean duel_allowed(void);

#endif
