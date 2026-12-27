/*
POOL_WATCH.C (test)

The real pool watch (port/linux/game/pool_watch.c) over the game's real
data arrays (source/memory/data.c), the real effect_allocate
(source/effects/effects.c) and the real making of an object's header
(source/objects/objects.c). The log, the game's mode and the objects' memory
are stand-ins. test_pool_watch.py takes the code (types.inc, watch.inc,
data.inc, effects.inc, objects.inc). It does not take harness.h, whose data
arrays are stand-ins.
*/

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef float real;
typedef int boolean;
typedef unsigned char byte;
#define TRUE 1
#define FALSE 0
#define NONE (-1)
#define FLAG(b) (1<<(b))
#define TEST_FLAG(flags, bit) (((flags)&(unsigned)FLAG(bit))!=0)
#define NUMBEROF(a) (sizeof(a)/sizeof((a)[0]))
#define TICKS_PER_SECOND 30
#define TAG_STRING_LENGTH 31
#define SHORT_MAX 32767
#define match_assert(file, line, expr) ((void)0)
#define match_vassert(file, line, expr, string) ((void)0)
#define match_malloc(file, line, size) malloc(size)
#define match_free(file, line, pointer) ((void)(pointer))
#define csmemset memset
#define csmemcpy memcpy
#define csstrncpy strncpy

#define CHECK(condition, ...) \
	do \
	{ \
		if (!(condition)) \
		{ \
			fprintf(stderr, "%s:%d: check failed: %s: ", __FILE__, __LINE__, #condition); \
			fprintf(stderr, __VA_ARGS__); \
			fputc('\n', stderr); \
			exit(1); \
		} \
	} while (0)

#include "types.inc"

/* ---------- the log and the game */

#define LINES 256
static char lines[LINES][600];
static long line_count;

void platform_log(char const *format, ...)
{
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(lines[line_count % LINES], sizeof(lines[0]), format, arguments);
	va_end(arguments);
	line_count++;
}

static boolean fake_glassed = TRUE;
static boolean fake_client;
static boolean fake_film;
static long fake_object_used;
static boolean royale_glassed(void) { return fake_glassed; }
static boolean network_game_distributed_client(void) { return fake_client; }
static boolean demo_playing(void) { return fake_film; }
long objects_port_memory_in_use(long *size)
{
	*size = 1000;
	return fake_object_used;
}

struct data_array;
void pool_watch_reset(void);
static long data_allocation_size(short maximum_count, short size);
void data_delete_all(struct data_array *data);
static void datum_delete(struct data_array *data, long index);
static void data_dispose(struct data_array *data);
static void datum_initialize(struct data_array *data, struct datum_header *header);
static boolean data_usable(struct data_array *data, void const *caller);

/* (debug.match_log) empty but in its case */
static char fake_match_log[512];
char const *config_string(char const *name) { return strcmp(name, "debug.match_log") ? "" : fake_match_log; }

#include "watch.inc"

/* (how often the watch is asked: a datum_new that finds room asks nothing) */
static long full_calls;
#define pool_watch_full(data) (full_calls++, pool_watch_full(data))
#include "data.inc"
#undef pool_watch_full

/* ---------- the effects */

#define _effect_definition_must_be_deterministic_bit 0
#define _error_silent 0

struct effect_definition { unsigned long flags; struct { long count; } events; };
struct effect_datum
{
	struct { short identifier; unsigned short flags; } header;
	long definition_index;
	long owner_object_index;
	short local_player_index;
};

static struct data_array *effect_data;
/* (definition 0 is a picture only, 1 must be exact) */
static struct effect_definition fake_definitions[2] = { { 0, { 1 } }, { 1, { 1 } } };

static boolean game_in_editor(void) { return FALSE; }
static struct effect_definition *effect_definition_get(long index) { return &fake_definitions[index]; }
static struct effect_datum *effect_get(long index)
{
	return (struct effect_datum *)((byte *)effect_data->data + effect_data->size * (short)index);
}
static void effect_first_person_free(short index) { }
static void effect_set_event(long index, short event) { }
static void error(short priority, char const *format, ...) { }

#include "effects.inc"

/* ---------- the objects */

struct object_header_datum { short identifier; unsigned char flags, type; short cluster_index, data_size; void *datum; };
struct object_header_block_reference { short size, offset; };
static void *object_memory_pool;
static boolean memory_room;
static struct data_array *object_header_data;

static struct object_header_datum *object_header_get(long index)
{
	return (struct object_header_datum *)((byte *)object_header_data->data + object_header_data->size * (short)index);
}
static void *object_get(long index) { return object_header_get(index)->datum; }
static boolean memory_pool_block_allocate(void *pool, void **datum, long size)
{
	if (memory_room)
		*datum = calloc(1, size);
	return memory_room;
}
static boolean memory_pool_block_reallocate(void *pool, void **datum, long size) { return memory_room; }

#include "objects.inc"

/* ---------- the cases */

static struct data_array *array_new(char const *name, short maximum, short size)
{
	struct data_array *data = data_new(name, maximum, size);

	data_make_valid(data);
	return data;
}

static void tick(long time)
{
	pool_watch_tick(time, 0);
}

static long count_lines(char const *words)
{
	long count = 0;
	long index;

	for (index = 0; index < line_count && index < LINES; index++)
		count += strstr(lines[index], words) != NULL;
	return count;
}

static char const *line_with(char const *words)
{
	long index;

	for (index = 0; index < line_count && index < LINES; index++)
	{
		if (strstr(lines[index], words))
			return lines[index];
	}
	return "";
}

#define CASE(name) if (!strcmp(case_name, name))

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";
	long index;

	CASE("fifth-of-four")
	{
		struct data_array *data = array_new("particle", 4, 16);

		pool_watch_start();
		tick(120);
		for (index = 0; index < 4; index++)
			CHECK(datum_new(data) != NONE, "room for %ld", index);
		CHECK(line_count == 0, "a line with room");
		CHECK(datum_new(data) == NONE, "a full pool gives none");
		CHECK(line_count == 1, "a fifth of four: %ld lines", line_count);
		CHECK(!strcmp(lines[0], "glassed pool: v=1 t=120 p=120 do=full pool=particle of=4 refused=1 since=1 damage=0 "
			"loses=picture host=1"), "the line: %s", lines[0]);
		return 0;
	}
	CASE("hundreds")
	{
		struct data_array *data = array_new("particle", 4, 16);

		pool_watch_start();
		tick(30);
		for (index = 0; index < 4; index++)
			datum_new(data);
		for (index = 0; index < 1000; index++)
			datum_new(data);
		CHECK(line_count == 1, "a thousand refusals in a tick: %ld lines", line_count);
		tick(329);
		CHECK(line_count == 1, "one before the ten seconds are up");
		tick(330);
		CHECK(line_count == 2, "after ten seconds, the rest: %ld lines", line_count);
		CHECK(strstr(lines[1], "refused=1000 since=999 "), "the rest: %s", lines[1]);
		tick(700);
		CHECK(line_count == 2, "nothing more to tell");
		return 0;
	}
	CASE("free-path")
	{
		struct data_array *data = array_new("particle", 4, 16);

		pool_watch_start();
		for (index = 0; index < 4; index++)
			datum_new(data);
		CHECK(full_calls == 0, "the watch asked with room: %ld times", full_calls);
		datum_new(data);
		CHECK(full_calls == 1, "a full array asks once: %ld", full_calls);
		return 0;
	}
	CASE("same-results")
	{
		static byte first[2][64 * 16 + 128];
		static long results[2][10000];
		long pass;
		long held[64];
		long count;
		unsigned long seed;

		for (pass = 0; pass < 2; pass++)
		{
			struct data_array *data = array_new("particle", 64, 16);

			pool_watch_reset();
			if (pass)
				pool_watch_start();
			count = 0;
			seed = 12345;
			for (index = 0; index < 10000; index++)
			{
				seed = seed * 1103515245UL + 12345UL;
				if ((seed >> 16) % 3 || !count)
				{
					results[pass][index] = datum_new(data);
					if (results[pass][index] != NONE)
						held[count++] = results[pass][index];
				}
				else
				{
					long which = (long)((seed >> 8) % (unsigned long)count);

					results[pass][index] = held[which];
					datum_delete(data, held[which]);
					held[which] = held[--count];
				}
				tick(index);
			}
			memcpy(first[pass], data, sizeof(*data));
			memcpy(first[pass] + sizeof(*data), data->data, 64 * 16);
			/* (the array's own address of its elements differs) */
			((struct data_array *)first[pass])->data = NULL;
		}
		CHECK(line_count > 0, "the run filled the array");
		CHECK(!memcmp(results[0], results[1], sizeof(results[0])), "the watch changed an answer");
		CHECK(!memcmp(first[0], first[1], sizeof(first[0])), "the watch changed the array's bytes");
		return 0;
	}
	CASE("most")
	{
		struct data_array *data = array_new("particle", 4, 16);
		long made[3];

		pool_watch_start();
		for (index = 0; index < 3; index++)
			made[index] = datum_new(data);
		tick(1);
		for (index = 1; index < 3; index++)
			datum_delete(data, made[index]);
		tick(2);
		pool_watch_end();
		CHECK(strstr(line_with("pool=particle "), "do=most pool=particle most=3 of=4 refused=0 "), "up to 3, down to 1: %s",
			line_with("pool=particle "));
		line_count = 0;
		for (index = 0; index < 4; index++)
			datum_new(data);
		pool_watch_end();
		CHECK(strstr(line_with("do=most pool=particle "), "most=4 of=4 refused=1 "), "after a refusal: %s",
			line_with("do=most pool=particle "));
		return 0;
	}
	CASE("not-on-the-list")
	{
		struct data_array *states = array_new("cached object render states", 2, 16);
		struct data_array *particles = array_new("particle", 2, 16);
		long taken;

		pool_watch_start();
		for (index = 0; index < 3; index++)
			datum_new(states);
		taken = datum_new(particles);
		CHECK(datum_new_at_index(particles, taken) == NONE, "the place is taken");
		CHECK(line_count == 0, "a pool left out, or a taken place, told: %s", lines[0]);
		return 0;
	}
	CASE("effect-pushed-out")
	{
		effect_data = array_new("effect", 4, sizeof(struct effect_datum));
		pool_watch_start();
		for (index = 0; index < 4; index++)
			CHECK(effect_allocate(0, NONE, TRUE) != NONE, "a picture effect");
		for (index = 0; index < 4; index++)
			CHECK(effect_allocate(1, NONE, TRUE) != NONE, "an exact effect pushes a picture out");
		pool_watch_end();
		CHECK(strstr(line_with("do=most pool=effect "), "refused=4 damage=0 "), "pushed out is not damage: %s",
			line_with("do=most pool=effect "));
		line_count = 0;
		CHECK(effect_allocate(1, NONE, TRUE) == NONE, "nothing to push out");
		pool_watch_end();
		CHECK(strstr(line_with("do=most pool=effect "), "refused=5 damage=1 "), "an exact effect lost: %s",
			line_with("do=most pool=effect "));
		return 0;
	}
	CASE("object-memory")
	{
		object_header_data = array_new("object", 4, sizeof(struct object_header_datum));
		pool_watch_start();
		fake_object_used = 990;
		memory_room = TRUE;
		index = object_header_new(object_header_data, NONE, 16);
		CHECK(index != NONE && line_count == 0, "an object with room");
		memory_room = FALSE;
		CHECK(object_header_new(object_header_data, NONE, 16) == NONE, "no memory, no object");
		CHECK(line_count == 1 && strstr(lines[0], "do=full pool=objects of=1000 refused=1 "), "told: %s", lines[0]);
		tick(400);
		CHECK(!object_header_block_allocate(index, 0, 8), "no memory, no block");
		CHECK(line_count == 2 && strstr(lines[1], "pool=objects of=1000 refused=2 "), "the block told: %s", lines[1]);
		return 0;
	}
	CASE("off")
	{
		struct data_array *data = array_new("particle", 1, 16);

		fake_glassed = FALSE;
		pool_watch_start();
		datum_new(data);
		datum_new(data);
		tick(400);
		pool_watch_end();
		CHECK(line_count == 0, "outside Glassed: %s", lines[0]);
		fake_glassed = TRUE;
		fake_film = TRUE;
		pool_watch_start();
		datum_new(data);
		pool_watch_end();
		CHECK(line_count == 0, "a film: %s", lines[0]);
		fake_film = FALSE;
		fake_client = TRUE;
		pool_watch_start();
		datum_new(data);
		CHECK(line_count == 1 && strstr(lines[0], "host=0"), "a client watches its own: %s", lines[0]);
		return 0;
	}
	CASE("thrown-away")
	{
		struct data_array *data = array_new("particle", 4, 16);

		pool_watch_start();
		data_dispose(data);
		/* (the same memory made something else) */
		data_initialize(data, "scratch", 2, 16);
		pool_watch_end();
		CHECK(!count_lines("pool=particle "), "a pool thrown away read again: %s", line_with("pool=particle "));
		return 0;
	}
	CASE("match-log")
	{
		struct data_array *data = array_new("particle", 4, 16);
		static char text[8192];
		long match, full = 0, most = 0;
		char const *at;
		size_t length;
		FILE *file;

		snprintf(fake_match_log, sizeof(fake_match_log), "%s.match.log", argv[0]);
		remove(fake_match_log);
		/* two matches in a row */
		for (match = 0; match < 2; match++)
		{
			pool_watch_start();
			tick(30);
			for (index = 0; index < 5; index++)
				datum_new(data);
			pool_watch_end();
		}
		file = fopen(fake_match_log, "r");
		CHECK(file, "no file");
		length = fread(text, 1, sizeof(text) - 1, file);
		fclose(file);
		text[length] = 0;
		for (at = text; (at = strstr(at, "do=full pool=particle")) != NULL; at++)
			full++;
		for (at = text; (at = strstr(at, "do=most pool=particle")) != NULL; at++)
			most++;
		CHECK(full == 2 && most == 2, "two matches in the file: %ld full, %ld most\n%s", full, most, text);
		CHECK(!strncmp(text, "glassed pool: ", 14) && text[length - 1] == '\n', "not a line each: %s", text);
		/* and the log has them too */
		CHECK(line_count >= 4, "the log has %ld", line_count);
		/* each start said the file could be added to */
		CHECK(count_lines("match log: adding to ") == 2 && !count_lines("match log: could not open "),
			"the file's opening said %ld times", count_lines("match log: adding to "));
		return 0;
	}
	CASE("match-log-unopened")
	{
		/* a file in a folder that is not there: said once at the start, and the
		lines still reach the log */
		struct data_array *data = array_new("particle", 4, 16);

		snprintf(fake_match_log, sizeof(fake_match_log), "%s.no-such-folder/match.log", argv[0]);
		pool_watch_start();
		CHECK(count_lines("match log: could not open ") == 1 && !count_lines("match log: adding to "),
			"a file that cannot be opened said %ld times", count_lines("match log: could not open "));
		CHECK(!strstr(line_with("match log: "), "no-such-folder"), "the file's name is in the log: %s",
			line_with("match log: "));
		tick(30);
		for (index = 0; index < 5; index++)
			datum_new(data);
		pool_watch_end();
		CHECK(count_lines("do=full pool=particle") == 1, "the line is lost with the file: %ld",
			count_lines("do=full pool=particle"));
		/* and with no file named, nothing is said of one */
		fake_match_log[0] = 0;
		pool_watch_start();
		CHECK(count_lines("match log: ") == 1, "a file not asked for is spoken of: %ld", count_lines("match log: "));
		fake_glassed = FALSE;
		snprintf(fake_match_log, sizeof(fake_match_log), "%s.no-such-folder/match.log", argv[0]);
		pool_watch_start();
		CHECK(count_lines("match log: ") == 1, "said outside Glassed: %ld", count_lines("match log: "));
		return 0;
	}
	fprintf(stderr, "no case '%s'\n", case_name);
	return 2;
}
