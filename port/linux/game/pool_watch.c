/*
POOL_WATCH.C

Says in the log when a pool is full (pool_watch.h). The pools watched are
the ones whose loss a player can notice. The cached object render states are
left out, since being full is normal there (the oldest is thrown out), and so
are the arrays asked for a set place (datum_new_at_index), where NONE means
taken and not full.
*/

#include "cseries.h"
#include "memory/data.h"
#include "networking/network_game_globals.h"
#include "demo.h"
#include "pool_watch.h"
#include "royale.h"

#include <string.h>

void platform_log(char const *format, ...);
char const *config_string(char const *name);

#define POOL_WATCH_SECONDS 10
/* the objects' memory has no data array of its own: the last on the list */
#define POOL_WATCH_OBJECT_MEMORY "objects"

struct pool_watch_pool
{
	char const *name;
	/* what is lost when it is full */
	char const *loses;
	struct data_array *data;
	long refused;
	/* refused since the last line */
	long since;
	/* (effect's) exact effects lost outright */
	long damage;
	long most;
	/* the match time of its last line, NONE before one */
	long told;
};

static struct pool_watch_pool pool_watch_pools[] =
{
	{ "effect", "damage" },
	{ "effect location", "damage" },
	{ "object", "object" },
	{ "actor", "ai" },
	{ "prop", "ai" },
	{ "swarm", "ai" },
	{ "swarm component", "ai" },
	{ "particle effect", "picture" },
	{ "particle effect location", "picture" },
	{ "effect first person location", "picture" },
	{ "particle", "picture" },
	{ "particle systems", "picture" },
	{ "particle system particles", "picture" },
	{ "contrail", "picture" },
	{ "contrail point", "picture" },
	{ "lights", "picture" },
	{ "widget", "picture" },
	{ "light volumes", "picture" },
	{ "antenna", "picture" },
	{ "glow", "picture" },
	{ "glow particles", "picture" },
	{ "sounds", "sound" },
	{ "looping sounds", "sound" },
	{ "object looping sounds", "sound" },
	{ "cluster collideable object reference", "picture" },
	{ "collideable object cluster reference", "picture" },
	{ "cluster noncollideable object reference", "picture" },
	{ "noncollideable object cluster reference", "picture" },
	{ "cluster light reference", "picture" },
	{ "light cluster reference", "picture" },
	{ POOL_WATCH_OBJECT_MEMORY, "object" }
};

#define POOL_WATCH_POOLS ((long)(sizeof(pool_watch_pools) / sizeof(pool_watch_pools[0])))

static struct
{
	boolean on;
	long now;
	long play_start;
} pool_watch = { FALSE, 0, NONE };

static struct pool_watch_pool *pool_watch_of(
	struct data_array const *data)
{
	long index;

	for (index = 0; index < POOL_WATCH_POOLS; index++)
	{
		if (pool_watch_pools[index].data == data && data)
			return &pool_watch_pools[index];
	}
	return NULL;
}

void pool_watch_array(
	struct data_array *data)
{
	long index;

	for (index = 0; index < POOL_WATCH_POOLS; index++)
	{
		/* (the objects' memory is no data array, whatever one is called) */
		if (strcmp(pool_watch_pools[index].name, POOL_WATCH_OBJECT_MEMORY) &&
			!strncmp(pool_watch_pools[index].name, data->name, sizeof(data->name) - 1))
		{
			pool_watch_pools[index].data = data;
		}
	}
}

void pool_watch_forget(
	struct data_array *data)
{
	struct pool_watch_pool *pool = pool_watch_of(data);

	if (pool)
		pool->data = NULL;
}

/* a pool's name as one word */
static char const *pool_watch_word(
	char const *name,
	char *word,
	long size)
{
	long index;

	for (index = 0; name[index] && index < size - 1; index++)
		word[index] = name[index] == ' ' ? '_' : name[index];
	word[index] = 0;
	return word;
}

static long pool_watch_play_time(
	void)
{
	return pool_watch.play_start == NONE ? NONE : pool_watch.now - pool_watch.play_start;
}

/* the pool's size: its array's, or the objects' memory's in bytes */
static long pool_watch_size(
	struct pool_watch_pool const *pool)
{
	long size = 0;

	if (pool->data)
		return pool->data->maximum_count;
	if (pool == &pool_watch_pools[POOL_WATCH_POOLS - 1])
		objects_port_memory_in_use(&size);
	return size;
}

void pool_watch_log(
	char const *line)
{
	char const *path = config_string("debug.match_log");
	FILE *file;

	platform_log("%s", line);
	if (!path || !path[0] || !(file = fopen(path, "a")))
		return;
	fprintf(file, "%s\n", line);
	fclose(file);
}

static void pool_watch_tell(
	struct pool_watch_pool *pool)
{
	char word[40];
	char line[256];

	snprintf(line, sizeof(line), "glassed pool: v=1 t=%ld p=%ld do=full pool=%s of=%ld refused=%ld since=%ld damage=%ld loses=%s host=%d",
		pool_watch.now, pool_watch_play_time(), pool_watch_word(pool->name, word, sizeof(word)), pool_watch_size(pool),
		pool->refused, pool->since, pool->damage, pool->loses, !network_game_distributed_client());
	pool_watch_log(line);
	pool->since = 0;
	pool->told = pool_watch.now;
}

/* whether the pool's last line is far enough back for another */
static boolean pool_watch_due(
	struct pool_watch_pool const *pool)
{
	return pool->told == NONE || pool_watch.now - pool->told >= POOL_WATCH_SECONDS * TICKS_PER_SECOND;
}

static void pool_watch_refuse(
	struct pool_watch_pool *pool)
{
	pool->refused++;
	pool->since++;
	if (pool_watch_due(pool))
		pool_watch_tell(pool);
}

void pool_watch_full(
	struct data_array *data)
{
	struct pool_watch_pool *pool;

	if (!pool_watch.on || !(pool = pool_watch_of(data)))
		return;
	pool->most = data->maximum_count;
	pool_watch_refuse(pool);
}

void pool_watch_effect_lost(
	void)
{
	if (pool_watch.on)
		pool_watch_pools[0].damage++;
}

void pool_watch_object_memory(
	long size)
{
	struct pool_watch_pool *pool = &pool_watch_pools[POOL_WATCH_POOLS - 1];
	long total = 0;
	long used;

	(void)size;
	if (!pool_watch.on)
		return;
	used = objects_port_memory_in_use(&total);
	pool->most = used > pool->most ? used : pool->most;
	pool_watch_refuse(pool);
}

/* the match's own file is tried once as a match starts, and the log told
how it went: a line that cannot be added to it is dropped without a word.
(The file's name is kept out of the log: it may hold a person's.) */
static void pool_watch_log_try(
	void)
{
	char const *name = config_string("debug.match_log");
	boolean opened;
	FILE *file;

	if (!name || !name[0])
		return;
	file = fopen(name, "a");
	opened = file != NULL;
	if (file)
		fclose(file);
	platform_log(opened ? "match log: adding to the file debug.match_log names" :
		"match log: could not open the file debug.match_log names");
}

void pool_watch_start(
	void)
{
	pool_watch_reset();
	pool_watch.on = royale_glassed() && !demo_playing();
	if (pool_watch.on)
		pool_watch_log_try();
}

void pool_watch_tick(
	long match_time,
	long play_start)
{
	long index;

	if (!pool_watch.on)
		return;
	pool_watch.now = match_time;
	pool_watch.play_start = play_start;
	for (index = 0; index < POOL_WATCH_POOLS; index++)
	{
		struct pool_watch_pool *pool = &pool_watch_pools[index];
		long total = 0;
		long used = pool->data ? pool->data->actual_count :
			index == POOL_WATCH_POOLS - 1 ? objects_port_memory_in_use(&total) : 0;

		pool->most = used > pool->most ? used : pool->most;
		/* (the last of a burst, once its ten seconds are up) */
		if (pool->since > 0 && pool_watch_due(pool))
			pool_watch_tell(pool);
	}
}

void pool_watch_end(
	void)
{
	long index;

	if (!pool_watch.on)
		return;
	for (index = 0; index < POOL_WATCH_POOLS; index++)
	{
		struct pool_watch_pool const *pool = &pool_watch_pools[index];
		long size = pool_watch_size(pool);
		char word[40];
		char line[256];

		if (size <= 0)
			continue;
		snprintf(line, sizeof(line), "glassed pool: v=1 t=%ld p=%ld do=most pool=%s most=%ld of=%ld refused=%ld damage=%ld loses=%s host=%d",
			pool_watch.now, pool_watch_play_time(), pool_watch_word(pool->name, word, sizeof(word)), pool->most, size,
			pool->refused, pool->damage, pool->loses, !network_game_distributed_client());
		pool_watch_log(line);
	}
}

void pool_watch_reset(
	void)
{
	long index;

	pool_watch.on = FALSE;
	pool_watch.now = 0;
	pool_watch.play_start = NONE;
	/* (the arrays' places stand: they are not made again for a new map) */
	for (index = 0; index < POOL_WATCH_POOLS; index++)
	{
		pool_watch_pools[index].refused = 0;
		pool_watch_pools[index].since = 0;
		pool_watch_pools[index].damage = 0;
		pool_watch_pools[index].most = 0;
		pool_watch_pools[index].told = NONE;
	}
}
