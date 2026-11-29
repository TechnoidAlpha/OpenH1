/*
LICENSES_PAGE.H

Settings' LICENSES (PROFILES > ABOUT > LICENSES ›, port/assets/menus/
screens/licenses.xml and license_text.xml, licenses_page.c): GOAT H1's own
license and those of what this build carries, the list, and the chosen one's
text, scrolled.
*/

#ifndef LICENSES_PAGE_H
#define LICENSES_PAGE_H

struct menu_table_source;

/* the platforms whose builds carry a license (tools/license_texts.py's
PLATFORM_*) */
enum
{
	LICENSES_PLATFORM_WINDOWS = 1,
	LICENSES_PLATFORM_LINUX = 2,
	LICENSES_PLATFORM_APPLE = 4,
	LICENSES_PLATFORM_ANDROID = 8,
};

/* each license (tools/embed_assets.py writes the table, from tools/
license_texts.py): its name, its kind, what it is for, the platforms whose
builds carry it, and its text in the embedded assets (ASCII, its lines
reflowed to the text's column, a line feed after each but the last) */
struct license_embedded
{
	char const *label;
	char const *kind;
	char const *about;
	unsigned int platforms;
	unsigned int data_offset;
	unsigned int size;
	unsigned int lines;
};

extern const struct license_embedded licenses_embedded[];
extern const unsigned int licenses_embedded_count;

/* the screens' bindings' values ("licenses.<name>", UTF-8: nonzero if it
has one), their actions ("licenses open", "licenses page up", "licenses
page down"; row: the list's row it is for, or -1 for the chosen one:
nonzero if done), and their tables' rows: the licenses, and the chosen
one's lines */
int licenses_page_value(const char *name, char *value, unsigned long size);
int licenses_page_action(const char *name, short row);
extern struct menu_table_source const licenses_list_source;
extern struct menu_table_source const licenses_text_source;

#endif
