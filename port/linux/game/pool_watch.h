/* pool_watch.h: says in the log when a pool is full
(port/linux/game/pool_watch.c)

The game's data arrays have a fixed size. When one is full, datum_new gives
NONE and the effect, object or sound is just not there. In a Glassed game
every machine watches its own: the first refusal is told at once, then each
pool's at most every ten seconds, and as the results begin the most each
pool held. The watch keeps its counts of its own, outside the game's state,
and writes to no pool. */
#ifndef HALO_POOL_WATCH_H
#define HALO_POOL_WATCH_H

#include "cseries.h"

struct data_array;

/* data.c's: a pool made or thrown away, and a datum_new with none free */
void pool_watch_array(struct data_array *data);
void pool_watch_forget(struct data_array *data);
void pool_watch_full(struct data_array *data);
/* effects.c's: an effect that had to be exact, with nothing to push out */
void pool_watch_effect_lost(void);
/* objects.c's: the objects' memory had no room for this many bytes */
void pool_watch_object_memory(long size);
/* objects.c: the bytes of the objects' memory in use, and its size */
long objects_port_memory_in_use(long *size);

/* a "glassed event:" or "glassed pool:" line: to the log, and with
debug.match_log to the end of that file too, which is never cleared */
void pool_watch_log(char const *line);

/* royale.c's: on (a Glassed game's, not a film's), a tick (the match time and
when play began, NONE before), the lines as the results begin, and off */
void pool_watch_start(void);
void pool_watch_tick(long match_time, long play_start);
void pool_watch_end(void);
void pool_watch_reset(void);

#endif
