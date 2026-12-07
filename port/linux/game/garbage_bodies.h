/*
GARBAGE_BODIES.H

The dead bodies a multiplayer game keeps (game.max_bodies): garbage_bodies.c.
*/

#ifndef __GARBAGE_BODIES_H
#define __GARBAGE_BODIES_H

/* objects.c's objects_garbage_collection, each tick: a multiplayer game's
dead bodies past game.max_bodies collected, the oldest nobody sees first */
void garbage_bodies_collect(void);

/* port_config.c's game.max_bodies, read as the map begins
(network_standard.c) */
long garbage_bodies_setting(void);

#endif // __GARBAGE_BODIES_H
