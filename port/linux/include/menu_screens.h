/*
MENU_SCREENS.H

The menus' hand-written screens (port/assets/menus/screens,
docs/menu_screens.md): one file a screen, its building blocks and what each
does, read by the platform layer (port/linux/src/menu_screens.c) and made
into widgets by the menu engine (port/linux/game/menu_screen.c). Plain C89
types, for both.

A screen file holds <screen> (name, back), and in it, from the top of the
screen down: <title-art/>, <header> (title, picture, detail, a <button>),
<list> (focus) holding <item>s (id, label, hint or <hint>s, do, when, picture, backdrop),
<cards> holding <card>s, <tabs> (current, style, marked) holding <tab>s (each its if), <table> (source,
sorted, do, empty, lanes, left, right) holding <lane>s, <column>s (each a <search> in its title) and a
<button>, <search>, <panel>s (each its if) holding <heading>, <text>, <pills> of <pill>s,
<pair>, <choice>, <picture>, <spartan> and <button>s, <chat> (source, lines, do, if), <space/>, <box> (x, y, width, align) holding a
<list> and a <legend> (x), <objectives> (title), <dialog> (title, text) holding a <list> of its
choices, <stick> (id, label, value, detail, hint, x, y, radius), <keyboard/>, and <buttons> holding
<button>s (key, label, do, width, if). Texts may hold bindings, {name}, filled from C; a do and the
screen's back are actions, a table's source a row source, an if, a current,
a sorted and a search's value bindings: names the game knows. All are
checked as the file is read against the names the game gave
(menu_screens_names).
*/

#ifndef MENU_SCREENS_H
#define MENU_SCREENS_H

/* the most a screen has of each, and the longest of its texts */
#define MENU_SCREEN_MAXIMUM_BLOCKS 96
#define MENU_SCREEN_MAXIMUM_HINTS 4
#define MENU_SCREEN_MAXIMUM_STRINGS 640
#define MENU_SCREEN_MAXIMUM_TEXT 256
#define MENU_SCREEN_MAXIMUM_SCREENS 48
/* a screen's <panel>s (each its if: the first whose if has a value shown),
and its <spartan>s (one of its own, one in each panel) */
#define MENU_SCREEN_MAXIMUM_PANELS 4
#define MENU_SCREEN_MAXIMUM_SPARTANS (MENU_SCREEN_MAXIMUM_PANELS + 1)

enum menu_screen_block_kind
{
	MENU_SCREEN_TITLE_ART,
	MENU_SCREEN_LIST,
	MENU_SCREEN_ITEM,
	MENU_SCREEN_SPACE,
	/* (a centered footer/status line on a simple screen, e.g. main.xml's beta note) */
	MENU_SCREEN_NOTE,
	MENU_SCREEN_BUTTONS,
	MENU_SCREEN_BUTTON,
	/* (cards side by side: each its picture, title and subtitle) */
	MENU_SCREEN_CARDS,
	MENU_SCREEN_CARD,
	/* (an inner screen's header: its lettered picture, its title the words) */
	MENU_SCREEN_HEADER,
	/* (the player profile's colors, one item each, and random: the screen's
	list) */
	MENU_SCREEN_COLORS,
	/* (the Spartan, drawn in the menus' scene where it is: menu_spartan.h) */
	MENU_SCREEN_SPARTAN,
	/* (a strip of tabs, the current one framed; each tab its label and do) */
	MENU_SCREEN_TABS,
	MENU_SCREEN_TAB,
	/* (a live table: its rows from a source of C's, its columns' titles
	sorting it; a column's search typed into in its title's place) */
	MENU_SCREEN_TABLE,
	MENU_SCREEN_COLUMN,
	MENU_SCREEN_SEARCH,
	/* (the details of a table's chosen row, beside it: its heading, lines
	of text, pills, label and value pairs, a button) */
	MENU_SCREEN_PANEL,
	MENU_SCREEN_PANEL_HEADING,
	MENU_SCREEN_PANEL_TEXT,
	MENU_SCREEN_PILLS,
	MENU_SCREEN_PILL,
	MENU_SCREEN_PAIR,
	/* (a table's lane: its rows side by side with the other lanes', each
	lane its panel, title and detail) */
	MENU_SCREEN_LANE,
	/* (a panel's choice: its label, its value between arrows, stepped) */
	MENU_SCREEN_CHOICE,
	/* (a chat's lines, under a tall screen's table, and the line typed) */
	MENU_SCREEN_CHAT,
	/* (a framed box, the pause menu's: its <list> in it, its rows as many
	as are shown, and its <legend> under them; the box as tall as they need,
	from the top or about its middle (align: side), its x and width the
	menus' (box_x, box_width), its top or middle box_y) */
	MENU_SCREEN_BOX,
	/* (a box's legend row: B = CANCEL, A = SELECT, as the Xbox's pause menu
	has it under its rows, its left box_x into the box) */
	MENU_SCREEN_LEGEND,
	/* (a framed box beside the box before it, as tall: its title (label)
	and the mission's objectives, a line each) */
	MENU_SCREEN_OBJECTIVES,
	/* (a panel's picture of one of the menus' sets: a map's, a mission's,
	its frame a binding's; as tall as its height, or the room the panel's
	other lines leave) */
	MENU_SCREEN_PICTURE,
	/* (a pop-up's box in the middle of the screen, the Quit question's: its
	title (label) in its band, its words (text) under it, and its <list>'s
	items its choices, side by side at its foot) */
	MENU_SCREEN_DIALOG,
	/* (a stick's reading, Stick Test's: its label, its words (text), its
	detail and hint under them, and its circle, which the engine draws
	(menu_screen.c); its id the stick, left or right, its box_x the middle of
	it, box_y its top, box_width the circle's radius, in the menus' 640 by
	480; it takes no room in the layout) */
	MENU_SCREEN_STICK,
	/* (the on-screen keyboard: its block, which the game draws and whose
	input it reads (port/linux/game/keyboard.c); a screen with one is a pop-up,
	opened over the screen it is typed for; it takes no room in the layout) */
	MENU_SCREEN_KEYBOARD,
	/* (a vector picture, an SVG of the menus' folder drawn whole at its
	box's size (art its src, box_x box_y its place in the screen or its
	panel, box_width box_height its size, in the menus' units); behind the
	screen's other blocks, it takes no room in the layout) */
	MENU_SCREEN_ART
};

/* a <dialog>'s choices, at most */
#define MENU_SCREEN_MAXIMUM_CHOICES 4

/* how a block is drawn (its style): stock's (its pictures, as the stock
screens draw it); a <table>'s rows as plates, or as plates in a pop-up's box
in the middle of the screen; <tabs> as folders (the current one's outline
open into a line across the strip, the others their words, a marked one with
a dot after them); a <dialog>'s alert (the stock alert's box: 159 tall at
least, its words at its top from the left in the title's blue); or
<buttons>' frames (each button in a rounded frame, no picture) */
enum menu_screen_style
{
	MENU_SCREEN_STYLE_STOCK,
	MENU_SCREEN_STYLE_PLATE,
	MENU_SCREEN_STYLE_LIST,
	MENU_SCREEN_STYLE_FOLDER,
	MENU_SCREEN_STYLE_ALERT,
	MENU_SCREEN_STYLE_FRAME
};

/* how a <table>'s rows scroll (its scroll): a row at a time, as the stock
rows, or by the pixel, eased, a thumb at their right (a table of plates or a
list whose source steps its rows itself: menu_table.h's step) */
enum menu_screen_scroll
{
	MENU_SCREEN_SCROLL_ROWS,
	MENU_SCREEN_SCROLL_PIXEL
};

/* a table of plates' rows not focused (its rest): each on its plate (the
default), or their words alone, the focused row's plate the only one */
enum menu_screen_rest
{
	MENU_SCREEN_REST_FILL,
	MENU_SCREEN_REST_NONE
};

/* a plate's fill (a table of plates' focused row's, a panel of plates'): flat
(the default), or with the menus' plasma over it, as the engine's focused list
item has (a flat fill where the map has no plasma map) */
enum menu_screen_fill
{
	MENU_SCREEN_FILL_FLAT,
	MENU_SCREEN_FILL_PLASMA
};

/* a table of plates' focused row's plate: its own (the default), or as one
shape with the panel of plates beside it, the plate's tab running into the
panel's left edge (the tall layout's alone; not on touchscreens) */
enum menu_screen_join
{
	MENU_SCREEN_JOIN_NONE,
	MENU_SCREEN_JOIN_PANEL
};

/* a <header>'s title's glow (its glow): none, or Custom Edition's (its
navy about the title's words, its falloff measured on CE's SETTINGS) */
enum menu_screen_glow
{
	MENU_SCREEN_GLOW_NONE,
	MENU_SCREEN_GLOW_CE
};

/* a <table>'s cells' badges (its badge): the stock pill picture, or a
capsule drawn as wide as each badge's words */
enum menu_screen_badge
{
	MENU_SCREEN_BADGE_STOCK,
	MENU_SCREEN_BADGE_CAPSULE
};

/* a <cards>' size (its size attribute): normal (158 by 240, as Campaign's),
or large (scaled up to showcase preview pictures) */
enum menu_screen_cards_size
{
	MENU_SCREEN_CARDS_NORMAL,
	MENU_SCREEN_CARDS_LARGE
};

/* a <spartan>'s color: the focused <colors> item's, the profile's, or a
binding's (its value, the block's value: a color's number, random, or none
for no Spartan) */
enum menu_screen_spartan_color
{
	MENU_SCREEN_SPARTAN_FOCUS,
	MENU_SCREEN_SPARTAN_PROFILE,
	MENU_SCREEN_SPARTAN_BINDING
};

/* a column's cells: words, words in white (the row's name), a ping (its
bars and its number), a star (a favorite) */
enum menu_screen_cell_kind
{
	MENU_SCREEN_CELL_TEXT,
	MENU_SCREEN_CELL_STRONG,
	MENU_SCREEN_CELL_PING,
	MENU_SCREEN_CELL_STAR,
	/* (a dot of a colour, by its frame: a team's) */
	MENU_SCREEN_CELL_DOT,
	/* (a swatch of a profile color, by its frame: the colors', then
	random's) */
	MENU_SCREEN_CELL_SWATCH,
	/* (a controller layout's symbol: its legend, the cell's words, in a
	cap of the cell's fill, round or square by its frame; Controller
	Layout's) */
	MENU_SCREEN_CELL_SYMBOL,
	/* (a value as its row source's control for it: segments, a bar or a
	pip, else its words alone; menu_table.h's control) */
	MENU_SCREEN_CELL_CONTROL
};

/* a building block: its kind, the block it is in (-1: the screen), and what
its kind has (NULL where it has none). An item's hints are alternatives: it
shows the first whose bindings all have values */
struct menu_screen_block
{
	int kind;
	int parent;
	char const *id;
	char const *label;
	char const *action;
	char const *when;
	char const *key;
	/* (an item drawn as a picture of the menus' files: its bitmap's name,
	"main_menu/menu_versus"; its label then the words it stands for) */
	char const *picture;
	/* (an item's picture behind its words, as the frame of a button: its
	bitmap's name, its second frame while focused) */
	char const *backdrop;
	/* (a button's side of the bar: "left" or "right"; NULL, back's left
	and the others' right) */
	char const *side;
	/* (a card's picture's frame: the campaign's stills by level; -1, none) */
	long frame;
	/* (a list's item focused first, by its id) */
	char const *focus;
	char const *hints[MENU_SCREEN_MAXIMUM_HINTS];
	int hint_count;
	/* (a <spartan>'s box in the menus' 640 by 480 (in a <panel>, its
	height alone: its width and place the panel's), its color's source and
	how many side by side) */
	long box_x, box_y, box_width, box_height;
	/* (a <spartan>'s or a <picture>'s height on a touchscreen) */
	long touch_box_height;
	int color;
	int players;
	/* (a binding named: a tabs' current, a table's sorted, a search's
	value, a <spartan>'s color; NULL, none) */
	char const *value;
	/* (a lineup's <spartan>'s names: the binding giving its places' names,
	a line each, under its Spartans; NULL, none) */
	char const *names;
	/* (the binding whose value must not be empty for the block to be
	shown, checked each frame: its if; NULL, always) */
	char const *condition;
	/* (a table's row source, and its words while it has no rows; a
	header's detail, at the band's right, and its fallback in source: its
	shorter forms, a line each, shown where the detail does not fit) */
	char const *source;
	char const *empty;
	/* (a column's title's action: sorts by it) */
	char const *sort;
	/* (a column's: its kind of cell, menu_screen_cell_kind; its width, how
	much wider it grows on a wide screen and the room before it (after the
	column before), in the menus' units; its
	words at its right; and on a touchscreen its place in a row of two
	lines, x y width and its wide move and growth, its touch_width 0 if it
	has none there) */
	int cell;
	short width, grow, gap;
	/* (its title's width, 0: as its words need) */
	short title_width;
	/* (a control column's arrows: the menus' picture of its left arrow,
	dim and lit, drawn at a value's ends, its words centred between them;
	folder tabs' keys="...": the picture drawn as their keys; NULL, none) */
	char const *arrows;
	int right;
	short touch_x, touch_y, touch_width, touch_move, touch_grow;
	/* (a <button>'s key-only="true": its key works while its if holds, but
	it is never drawn) */
	int key_only;
	/* (a panel's text: the lines it wraps to, and on a touchscreen) */
	short lines, touch_lines;
	/* (a pill's frame, a number, or a binding's name giving one; a lane's) */
	char const *tone;
	/* (a table's wheel: the rows a notch of the desktop wheel steps over its
	rows, 1 to 5, a number or a binding's name giving one; NULL: 1) */
	char const *wheel;
	/* (a table's lanes, 1 for none; the actions of left and right on its
	rows, and on a choice (right also A); a choice's binding whose value
	dims it, its steps then refused) */
	short lanes;
	char const *left_action;
	char const *right_action;
	char const *dim;
	/* (a block's style, MENU_SCREEN_STYLE_*: a <table>'s, a <tabs>', a
	<dialog>'s, <buttons>' or a <panel>'s (stock or plate); and a table's action of a click on a row's pin mark, NULL for
	none) */
	short style;
	char const *pin_action;
	/* (a table's scroll, MENU_SCREEN_SCROLL_*) */
	short scroll;
	/* (a table of plates' rows not focused, MENU_SCREEN_REST_*) */
	short rest;
	/* (a table of plates' focused row's or a panel of plates' fill,
	MENU_SCREEN_FILL_*) */
	short fill;
	/* (a table of plates' focused row's plate with the panel, MENU_SCREEN_JOIN_*) */
	short join;
	/* (a <header>'s title's glow, MENU_SCREEN_GLOW_*, and its indent: how
	far right of its place its title stands, in the menus' units; a
	<table>'s indent: how far in its rows' labels under a heading stand) */
	short glow;
	short indent;
	/* (a <panel>'s text's size, in thousandths of its own: 0, as it is) */
	short scale;
	/* (a table's badges, MENU_SCREEN_BADGE_*) */
	short badge;
	/* (a <cards>' size, MENU_SCREEN_CARDS_*) */
	short cards_size;
	/* (a <tabs>' marked: the binding naming its marked tabs, their ids split
	by spaces; NULL, none) */
	char const *marked;
	/* (a <dialog>'s words, under its title; a <stick>'s reading) */
	char const *text;
	/* (a <stick>'s line under its reading; a <card>'s optional badge text) */
	char const *detail;
	/* (an <art>'s SVG) */
	char const *art;
	long line;
};

/* a <screen>'s sky (its sky attribute) */
enum
{
	MENU_SCREEN_SKY_UNSET,
	MENU_SCREEN_SKY_STOCK,
	MENU_SCREEN_SKY_GALAXY
};

struct menu_screen
{
	char const *name;
	/* (B and Back: an action, NULL for the screen before; Start anywhere on
	the screen: an action, NULL for its widgets') */
	char const *back;
	char const *start;
	/* (a tall screen's background: the tall layout's over the generated
	screen's own, background="tall"; else the generated screen's, the tall
	layout's where it has none) */
	int tall_background;
	/* (a tall screen's frame drawn as vectors, its band's line at band and
	its footer's at foot: band="70" foot="409", CE's; 0 where unset, the
	tall layout's own, 40 and 443) */
	short band, foot;
	/* (the keyboard's own keys on a tall screen's tabs and table besides the
	controller's: Ctrl+Tab, Ctrl+Page Up and Down and Ctrl+1 to 9 its tabs,
	Tab and Shift+Tab its rows' groups, Page Up and Down a page of its rows,
	Home and End its first row and its last; keys="extended") */
	int keys_extended;
	/* (the menus' scene's sky from when the screen opens: MENU_SCREEN_SKY_*,
	sky="stock|galaxy"; unset leaves it as the screens before set it) */
	int sky;
	/* (the baked layers under the galaxy sky from when the screen opens:
	MENU_SCREEN_SKY_*, sky-layers="stock|baked" (baked as GALAXY); unset
	leaves them as the screens before set them) */
	int sky_layers;
	char const *file;
	struct menu_screen_block blocks[MENU_SCREEN_MAXIMUM_BLOCKS];
	int block_count;
	/* (the strings it owns) */
	char *strings[MENU_SCREEN_MAXIMUM_STRINGS];
	int string_count;
};

/* the names the game gives the files: its actions (a block's do, a screen's
back), its bindings ({name} in a text, an if, a current...) and its row
sources (a table's); a name not among them is a
problem in the file. NULL tables: any name passes */
struct menu_screen_names
{
	char const *const *actions;
	long action_count;
	char const *const *bindings;
	long binding_count;
	char const *const *sources;
	long source_count;
	/* (a <chat>'s sources) */
	char const *const *chats;
	long chat_count;
};

/* a binding's value as text (UTF-8) for menu_screen_text: nonzero if it has
one */
typedef int (*menu_screen_value)(void *context, char const *name, char *value, unsigned long size);

/* ---------- reading (menu_screens.c) */

/* the game's names, checked against as the files are read from now */
void menu_screens_names(struct menu_screen_names const *names);
/* a file read into *screen (nonzero), else its problem written to problem
("<file>:<line>: <what>") and nothing kept (zero) */
int menu_screen_read(char const *file, unsigned char const *data, unsigned long size, struct menu_screen *screen,
	char *problem, unsigned long problem_size);
/* what a screen read owns let go of */
void menu_screen_free(struct menu_screen *screen);
/* text with its bindings filled, in UTF-8 (nonzero if every binding had a
value; else out is as far as it got) */
int menu_screen_text(char const *text, menu_screen_value value, void *context, char *out, unsigned long size);
/* whether a when (platforms, separated by spaces: any of them) holds here
(halo_menus_platform's names); NULL holds */
int menu_screen_when(char const *when);

/* ---------- the screens (menu_screens.c) */

/* the screen of the name, its last good reading: NULL if no file has it */
struct menu_screen const *menu_screens_find(char const *name);

/* the screens read, one by one from 0 (NULL past the last): the menus'
build finds their art there (menu_tags.c) */
struct menu_screen const *menu_screens_at(int index);
/* the number of the screen's reading (it changes when its file is read
again), 0 for none */
unsigned long menu_screens_generation(char const *name);
/* the watched folder looked at, at most twice a second (now: a clock in
milliseconds), and each file changed in it read again: a file with a problem
is logged and its screen keeps its last good reading */
void menu_screens_poll(unsigned long now);
/* the folder watched (debug.menu_screens, else debug.menu_files'
screens/), empty for none */
char const *menu_screens_folder(void);

#endif
