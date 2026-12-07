/*
GOAT_ROW_CONDITION.C (test)

A row's condition (when=, enabled=) as GOAT Settings reads it: with no
page's widgets (settings_condition's list NULL), a term "<key>=<value>"
reads that row's setting's value, as Settings' search does. The generated
under_test.inc supplies settings_condition_term (its "<key>=<value>" part,
its other terms here only goat_menus) and settings_condition from
menu_functions.c.
*/

#include "harness.h"

struct widget_instance
{
	struct widget_instance *parent;
	struct
	{
		struct
		{
			short selected_index;
		} list;
	} parameters;
};

struct pc_menu_setting
{
	short value_count;
	char const *values[4];
};

/* (the settings' values as stored: config.toml's, the changes kept) */
static char const *const stored[][2] = { { "mode", "windowed" }, { "enabled", "false" } };
static boolean on_search_screen;

static int halo_menus_platform(char const *term, unsigned long length)
{
	(void)term;
	(void)length;
	return -1;
}

static struct widget_instance *named(struct widget_instance *list, char const *name, int index)
{
	(void)list;
	(void)name;
	(void)index;
	return NULL;
}

static boolean menu_engine_search_screen(struct widget_instance const *list)
{
	return list && on_search_screen;
}

static boolean settings_search_term(char const *key, unsigned long key_length, char const *value,
	unsigned long value_length)
{
	unsigned long index;

	for (index = 0; index < sizeof(stored) / sizeof(stored[0]); index++)
	{
		if (strlen(stored[index][0]) == key_length && !strncmp(stored[index][0], key, key_length))
			return strlen(stored[index][1]) == value_length && !strncmp(stored[index][1], value, value_length);
	}
	return FALSE;
}

static struct pc_menu_setting *settings_setting_of(struct widget_instance *spinner)
{
	(void)spinner;
	return NULL;
}

#include "under_test.inc"

static void goat(void)
{
	CHECK(settings_condition(NULL, "mode=windowed"), "GOAT Settings does not read the display mode stored");
	CHECK(!settings_condition(NULL, "mode=fullscreen"), "GOAT Settings reads another display mode");
	CHECK(!settings_condition(NULL, "!mode=windowed"), "a NOT term reads as its term");
	CHECK(settings_condition(NULL, "!enabled=true"), "the sound off reads as on");
}

static void dims(void)
{
	/* (port_settings.py's SETTINGS_ROW_ENABLED: "!goat_menus " GOAT_ROW_ENABLED's) */
	CHECK(!settings_condition(NULL, "!goat_menus !mode=windowed"), "Resolution is live in WINDOWED");
	CHECK(settings_condition(NULL, "!goat_menus mode=windowed"), "Window Size is dimmed in WINDOWED");
	CHECK(!settings_condition(NULL, "!goat_menus !enabled=false"), "a volume is live with the sound off");
}

static void and(void)
{
	CHECK(settings_condition(NULL, "goat_menus+mode=windowed"), "two terms that hold do not");
	CHECK(!settings_condition(NULL, "goat_menus+mode=fullscreen"), "two terms, one not holding, hold");
	CHECK(settings_condition(NULL, "mode=fullscreen goat_menus"), "one term of two that holds does not");
}

static void search(void)
{
	struct widget_instance list = { NULL, { { NONE } } };

	on_search_screen = TRUE;
	CHECK(settings_condition(&list, "mode=windowed"), "the search's row does not read its setting");
	on_search_screen = FALSE;
	CHECK(!settings_condition(&list, "mode=windowed"), "a page without the row reads another page's setting");
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "goat"))
		goat();
	else if (!strcmp(name, "dims"))
		dims();
	else if (!strcmp(name, "and"))
		and();
	else if (!strcmp(name, "search"))
		search();
	else
		return 2;
	return 0;
}
