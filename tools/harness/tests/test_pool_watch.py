"""The pool watch (port/linux/game/pool_watch.c) over the game's real data arrays, the real effect_allocate and the
real making of an object's header: a full pool told at once and then every ten seconds, the most it held, an exact
effect lost counted apart, the objects' memory, off outside Glassed, and no change to what the arrays answer or hold.
Every name on its list is one the game makes."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, ROOT, build, function, mutated, read, run, structure  # noqa: E402

CASES = ["fifth-of-four", "hundreds", "free-path", "same-results", "most", "not-on-the-list", "effect-pushed-out",
         "object-memory", "off", "thrown-away", "match-log", "match-log-unopened"]

WATCH = "port/linux/game/pool_watch.c"
DATA = "source/memory/data.c"
EFFECTS = "source/effects/effects.c"
OBJECTS = "source/objects/objects.c"

# a fault, the file it is in, and the case that must catch it
NEGATIVE_CONTROLS = {
    "never-told": (WATCH, "\tif (pool_watch_due(pool))\n\t\tpool_watch_tell(pool);\n}", "}", "fifth-of-four"),
    "every-refusal-told": (WATCH, "\tif (pool_watch_due(pool))\n\t\tpool_watch_tell(pool);\n}",
                           "\tpool_watch_tell(pool);\n}", "hundreds"),
    "rest-forgotten": (WATCH, "\t\tif (pool->since > 0 && pool_watch_due(pool))\n\t\t\tpool_watch_tell(pool);\n", "", "hundreds"),
    "called-with-room": (DATA, "\tif (result == NONE)\n\t{\n\t\tdata->first_free_absolute_index = data->maximum_count;\n",
                         "\tpool_watch_full(data);\n\tif (result == NONE)\n\t{\n\t\tdata->first_free_absolute_index = data->maximum_count;\n",
                         "free-path"),
    "watch-writes": (WATCH, "\tpool->most = data->maximum_count;\n",
                     "\tpool->most = data->maximum_count;\n\tdata->first_free_absolute_index = 0;\n", "same-results"),
    "most-is-now": (WATCH, "pool->most = used > pool->most ? used : pool->most;\n\t\t/*", "pool->most = used;\n\t\t/*", "most"),
    "every-pool": (WATCH, "if (!pool_watch.on || !(pool = pool_watch_of(data)))",
                   "if (!pool_watch.on || !(pool = pool_watch_of(data) ? pool_watch_of(data) : &pool_watch_pools[0]))",
                   "not-on-the-list"),
    "push-out-is-damage": (EFFECTS, "\t\t\t\t\t\tdatum_delete(effect_data, effect_index);\n",
                           "\t\t\t\t\t\tpool_watch_effect_lost();\n\t\t\t\t\t\tdatum_delete(effect_data, effect_index);\n",
                           "effect-pushed-out"),
    "memory-unsaid": (OBJECTS, "\t\t\tpool_watch_object_memory(size); /* port */\n\t\t\tdatum_delete(data, index);\n",
                      "\t\t\tdatum_delete(data, index);\n", "object-memory"),
    "always-on": (WATCH, "pool_watch.on = royale_glassed() && !demo_playing();", "pool_watch.on = TRUE;", "off"),
    "not-forgotten": (DATA, "\tpool_watch_forget(data); /* port */\n", "", "thrown-away"),
    # the file begun again with each line, so a second match loses the first
    "match-log-cleared": (WATCH, 'fopen(path, "a")', 'fopen(path, "w")', "match-log"),
    "match-log-unwritten": (WATCH, 'fprintf(file, "%s\\n", line);', ";", "match-log"),
    # a file that cannot be opened passed over in silence, as it was
    "match-log-unsaid": (WATCH, "\tif (pool_watch.on)\n\t\tpool_watch_log_try();\n", "", "match-log-unopened"),
    # every start says the file is being added to
    "match-log-always-good": (WATCH, "\topened = file != NULL;\n", "\topened = TRUE;\n", "match-log-unopened"),
    # the file tried when none is named
    "match-log-unnamed-tried": (WATCH, "\tif (!name || !name[0])\n\t\treturn;\n", "", "match-log-unopened"),
    # and outside Glassed
    "match-log-said-in-royale": (WATCH, "\tif (pool_watch.on)\n\t\tpool_watch_log_try();\n",
                                 "\tpool_watch_log_try();\n", "match-log-unopened"),
}


def without_includes(source):
    return re.sub(r"^#include .*$", "", source, flags=re.M)


def generated(fault=None):
    sources = {path: read(path) for path in (WATCH, DATA, EFFECTS, OBJECTS)}
    if fault:
        path, before, after = fault
        sources[path] = mutated(sources[path], before, after)
    header = read("source/memory/data.h")
    types = "\n".join(structure(header, name) for name in ("data_array", "datum_header"))
    data = sources[DATA]
    taken = "\n".join(function(data, name) for name in (
        "data_allocation_size", "data_initialize", "data_verify", "data_new", "data_dispose", "datum_new_at_index", "datum_new",
        "data_make_valid", "datum_delete", "data_delete_all", "data_next_index", "data_usable", "datum_initialize"))
    taken = taken.replace("datum_get(data, index)", "((byte *)data->data + data->size * (short)index)")
    objects = "\n".join(function(sources[OBJECTS], name) for name in ("object_header_new", "object_header_block_allocate"))
    objects = objects.replace("datum_get(data, index)", "object_header_get(index)")
    return (("types.inc", types), ("watch.inc", without_includes(sources[WATCH])), ("data.inc", taken),
            ("effects.inc", function(sources[EFFECTS], "effect_allocate")), ("objects.inc", objects))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("pool_watch", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    path, before, after, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("pool_watch", generated((path, before, after))), case)
    assert status == CHECK_FAILED, f"pool_watch with a fault ({control}) passed '{case}': the test cannot see it ({output})"


def listed(watch):
    """the names on the watch's list"""
    table = watch[watch.index("pool_watch_pools[] ="):watch.index("#define POOL_WATCH_POOLS ")]
    memory = re.search(r'#define POOL_WATCH_OBJECT_MEMORY "(\w+)"', watch).group(1)
    return re.findall(r'\{ "([^"]+)", "\w+" \}', table) + [memory]


def made():
    """every name a data array or a memory pool is made under in the game's sources"""
    names = set()
    clusters = []
    formats = []
    for path in (ROOT / "source").rglob("*.c"):
        source = path.read_text(encoding="latin-1")
        names.update(re.findall(r'\b(?:data_new|game_state_data_new|game_state_memory_pool_new)\(\s*"([^"]+)"', source))
        clusters.extend(re.findall(r'cluster_partition_new\(&\w+, "([^"]+)"\)', source))
        if path.name == "cluster_partitions.c":
            # (the two lists' names are put together there)
            formats = re.findall(r'sprintf\(cluster_name, "([^"]*%s[^"]*)", name\)', source)
    # (and reference_list_new adds its own word to each list's name)
    added = re.search(r'sprintf\(buffer, "([^"]*%s[^"]*)", name\)', read("source/objects/reference_lists.h")).group(1)
    names.update(added % (form % name) for form in formats for name in clusters)
    return names


def unmade(watch):
    return [name for name in listed(watch) if name not in made()]


def test_every_name_is_one_the_game_makes():
    assert len(listed(read(WATCH))) == 31
    assert unmade(read(WATCH)) == []


def test_a_name_misspelt_is_seen():
    assert unmade(mutated(read(WATCH), '{ "light volumes", "picture" }', '{ "light volume", "picture" }')) == ["light volume"]


def test_a_list_named_without_its_added_word_is_seen():
    watch = mutated(read(WATCH), '{ "light cluster reference", "picture" }', '{ "light cluster", "picture" }')
    assert unmade(watch) == ["light cluster"]
