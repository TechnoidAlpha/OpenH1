/*
MENU_SCREEN_TALL.INC

A hand-written screen of the tall layout (docs/menu_screens.md): one with a
<table>, laid out as Settings' and the browsers' screens are, the screen's
whole height (tools/port_settings.py's BROWSER_TALL): its <header>'s title in
the band at the top (its detail at the band's right, its button in it), its
<tabs> under the band, the <table> under them at the left (its columns'
titles, the line, its rows; its words for no rows, and its button, in their
place) and its <panel> beside it at the right, a <search> of its own at the
top's right, and the <buttons> at the foot. On a touchscreen, its touch
layout: the tabs chips, a row two lines of its cells (each column's touch
place), no columns' titles (a <search> of the screen's at the top's right,
SORT naming the sort), the buttons a touchscreen's.

Each block's widgets are made once, as the screen is made (menu_screen.c's
screen_build), their places, widths and pictures kept here (screen_box): each
frame they are moved and made wider on a wide screen (16:9's layout: each
box's "dx dw", and past 16:9 the tall layout's past), and the table's rows,
the panel's lines and the rest are shown from the bindings and the table's
row source. Included by menu_screen.c.
*/

/* ---------- the layout, in the menus' 640 by 480 units (tools/port_settings.py's
BROWSER_TALL, _browser and _touch_browser) */

/* the band, its title's detail at its right, a button in it */
#define TALL_BAND 40
/* (and its footer's line, its band under it to the screen's foot) */
#define TALL_FOOT 443
/* a screen's frame drawn as vectors, its lines where its band= and foot= put
them (docs/menu_screens.md): the top band to the band's line, the line, the
body shaded down to the footer's line, the line, and the footer's band, this
tall under its line where foot= moves it (a prompt's height and its gap each
side), to the screen's foot where not; the band and everything under it
lower by the band's line's move, the bar and the rows' and the panel's foot
higher by the footer's; in the colours of the PC version's gradient as CE
draws it (bitmaps\gradient, the name keyboard's backdrop) */
#define TALL_FRAME_PIECES 5
#define TALL_FRAME_FOOT_BAND 34
#define TALL_FRAME_TOP 0xB2000000UL
#define TALL_FRAME_BAND_LINE 0xFF36AFFFUL
#define TALL_FRAME_BODY_TOP 0xB0072954UL
#define TALL_FRAME_BODY_BOTTOM 0xB0020408UL
#define TALL_FRAME_FOOT_LINE 0xFF2896FFUL
#define TALL_FRAME_FOOTER 0xB2000000UL
#define TALL_DETAIL_X 300
#define TALL_DETAIL_Y 11
#define TALL_DETAIL_WIDTH 312
/* (<header detail-do>: its detail a link, a chevron pointing down before its
words, this wide and tall, this far from them, in their blue; while the
pointer is over it or the d-pad has it, its words white, the chevron too, and
<buttons style="frame">'s frame round chevron and words, this far past them;
this tall, the detail's box's) */
#define TALL_DETAIL_CHEVRON_WIDTH 7.0f
#define TALL_DETAIL_CHEVRON_HEIGHT 4.0f
#define TALL_DETAIL_CHEVRON_GAP 4.0f
#define TALL_DETAIL_FRAME_PAD 6.0f
#define TALL_DETAIL_HEIGHT 18.0f
#define TALL_DETAIL_BLUE 0xFF6F9CD0UL
#define TALL_DETAIL_LIT 0xFFFFFFFFUL
/* (the band's button's left: 172 wide (blocks.xml) for the controller's View
cap, wider than the keyboard's F1, clear of the title at 4:3) */
#define TALL_BUTTON_X 270
#define TALL_BUTTON_Y 8
#define TALL_BUTTON_WIDTH 172
/* the tabs: their strip's top, the first's left, each's step and width;
their keys' prompts at the screen's margin and after the last */
#define TALL_TABS_Y 46
#define TALL_TABS_X 56
#define TALL_TAB_STEP 88
#define TALL_TAB_WIDTH 86
#define TALL_TAB_KEY_X 24
/* tabs drawn as folders (style="folder"): a tab's height; the current
one's outline, taller than its words' tab and about them, its top corners'
radius and its edge, open at its foot into a line across the strip that
reaches past the first and last tabs; its fill while the tabs have the
focus; the others' words' blue; a marked tab's dot (its radius, its gap
after the words, its color); each folder as wide as its words and a pad
each side, wider by the dot's room while marked, at least a gap apart */
#define TALL_TAB_HEIGHT 22
#define TALL_FOLDER_HEIGHT 29
#define TALL_FOLDER_RADIUS 9.0f
#define TALL_FOLDER_LINE 2.0f
#define TALL_FOLDER_REACH 8.0f
#define TALL_FOLDER_RING 0xFF2896FFUL
#define TALL_FOLDER_FOCUSED 0xFF002244UL
#define TALL_FOLDER_WORDS 0x2896FFFFUL
#define TALL_FOLDER_DOT 2.0f
#define TALL_FOLDER_DOT_GAP 4.0f
#define TALL_FOLDER_DOT_COLOR 0xFF2996FFUL
#define TALL_FOLDER_PAD 12
#define TALL_FOLDER_GAP 2
/* (a table of plates of rest="none" under folders: its rows under the
folders' line by a gap of their own, as Custom Edition's lists are) */
#define TALL_FOLDER_ROWS_GAP 9
#define TALL_FOLDER_DOT_ROOM ((short)(TALL_FOLDER_DOT_GAP + 2.0f * TALL_FOLDER_DOT))
/* folders' keys of a picture (<tabs keys="...">): each arrow's place in its
key from the key's left, and how long the folders take to glide most of the
way to where they are shown from (as a table's rows, MENU_SCROLL_EASE_MS) */
#define TALL_TAB_ARROW_LEFT 10.0f
#define TALL_TAB_ARROW_RIGHT 14.0f
#define TALL_TABS_GLIDE_MS 60.0f
/* the table: its left and width, its titles' top, the line under them, the
rows' top, height and step, the bottom they end over (the panel's) */
#define TALL_TABLE_X 28
#define TALL_TABLE_WIDTH 404
#define TALL_TITLES_Y 74
#define TALL_LINE_Y 88
#define TALL_ROWS_Y 92
#define TALL_ROW_HEIGHT 24
/* (a symbol cell's: its legend this far into its column and its cap,
which is from this far below the row's top to this far) */
#define TALL_SYMBOL_INSET 6
#define TALL_SYMBOL_TOP 3
#define TALL_SYMBOL_BOTTOM 21
/* a cell's swatch (menu_table_cell's swatch): a rounded square before its
words, a little shorter than a symbol's cap, the words in past it by its
width and a gap (pre-PR af62ba7bd's) */
#define TALL_SWATCH_SIZE (TALL_SYMBOL_BOTTOM - TALL_SYMBOL_TOP - 4)
#define TALL_SWATCH_RADIUS 4.0f
#define TALL_SWATCH_ROOM (TALL_SWATCH_SIZE + 6)
#define TALL_ROWS_BOTTOM 436
/* a group's heading among the rows (the server browser's, the co-op list's):
the blocks' dim blue (blocks.xml's card subtitle's), 0xRRGGBBAA */
#define TALL_HEADING_COLOR 0x6F9CD0FFUL
#define TALL_TABLE_GROW 144
/* a row's cells: the first's left, the cells'
pictures' top in a row (16 units tall, in its middle; the gap between two
columns is theirs, <column gap>), the gap before a
pill or a lock after a cell's words, a lock's room, a ping's bars' width
and the gap before its number */
#define TALL_CELLS_X 6
/* a table of plates (style="plate"): each row a rounded plate in the place
of its picture, a step apart from where the column titles would be (it has
none), its cells from in its left; its fill, the focused one's fill and
ring; a row with a change waiting's bar at its left; the color under a
plate, which a row not enabled's words are taken two thirds of the way to;
a row's pin mark: its radius, its room before the cells, its hollow ring
and its fill */
#define TALL_PLATE_STEP 29
/* a table of scroll="pixel"'s (its rows scrolled by the pixel): its rows'
cut past their window (room for the focused plate's ring), how far a row
scrolled part past an end fades in from nothing there, and its thumb: its
gap from the rows, its width, its least height and its colour (ARGB) */
#define TALL_ROWS_CUT_OVER 2
#define TALL_ROWS_FADE 8.0f
#define TALL_THUMB_GAP 3.0f
#define TALL_THUMB_WIDTH 4.0f
#define TALL_THUMB_LEAST 24.0f
#define TALL_THUMB_COLOR 0xEE3AA8FFUL
/* (its track, the window's height under it, so that a tab's rows past its
foot read at a glance: the thumb's width, dim) */
#define TALL_TRACK_COLOR 0x442299FFUL
/* (the thumb's grip: past its drawn width, this much more to its right that
a press takes it in; its width while the pointer is on it or its grip, or
it is held, so that it reads as one to take, grown and shrunk over
TALL_THUMB_GROW_MS) */
#define TALL_THUMB_GRIP 6.0f
#define TALL_THUMB_WIDE 7.0f
#define TALL_THUMB_GROW_MS 90.0f
/* (the middle button's autoscroll: no run within TALL_AUTO_DEAD of its
anchor, then TALL_AUTO_RATE units a second for each unit past it, up to
TALL_AUTO_MOST; its mark's radius) */
#define TALL_AUTO_DEAD 8
#define TALL_AUTO_RATE 6.0f
#define TALL_AUTO_MOST 1800.0f
#define TALL_AUTO_MARK 7.0f
#define TALL_PLATE_CELLS_X 14
#define TALL_PLATE_RADIUS 10.0f
#define TALL_PLATE_FILL 0x99000021UL
#define TALL_PLATE_FOCUSED 0xFF000C21UL
#define TALL_PLATE_RING 0xFF2896FFUL
#define TALL_PLATE_EDGE 2.0f
#define TALL_PLATE_BAR_X 5.0f
#define TALL_PLATE_BAR_WIDTH 2.0f
#define TALL_PLATE_BAR_INSET 5.0f
#define TALL_PLATE_SEEN 0x020A29UL
#define TALL_PLATE_PIN_RADIUS 3.0f
#define TALL_PLATE_PIN_ROOM 14
#define TALL_PLATE_PIN_HOLLOW 0xB0FFFFFFUL
#define TALL_PLATE_PIN_FILLED 0xFFFFFFFFUL
/* a panel of style="plate": no picture, a rounded box in its place, its
corners' radius, ringed and filled as the focused plate is (CE's
list-detail-panel: corners 9, a 2 ring of #2896FF round #000C21) */
#define TALL_PANEL_PLATE_RADIUS 9.0f
/* a <header glow="ce">'s glow behind its title (CE's navy behind its
SETTINGS): its colour, and its alpha at each distance out from the title's
words' box (in from it below 0), as measured on CE's; the box from the left
the title's words are drawn at, as wide as they are, its top and foot under
the title's top. CE's own glow is cut off at its band's line (y 70), an
error of CE's: not drawn so here */
#define TALL_TITLE_GLOW 0x00192EUL
#define TALL_TITLE_GLOW_TOP 14.0f
#define TALL_TITLE_GLOW_FOOT 33.0f
#define TALL_TITLE_GLOW_STEPS 12
static real const tall_title_glow_outset[TALL_TITLE_GLOW_STEPS] =
	{ -8.0f, 0.0f, 10.0f, 15.0f, 19.0f, 21.0f, 24.0f, 27.6f, 31.0f, 37.0f, 43.0f, 50.0f };
static real const tall_title_glow_alpha[TALL_TITLE_GLOW_STEPS] =
	{ 0.81f, 0.454f, 0.25f, 0.164f, 0.126f, 0.10f, 0.076f, 0.05f, 0.038f, 0.025f, 0.013f, 0.0f };
/* a cell's words' own color (blocks.xml's screens/cell), 0xRRGGBBAA */
#define TALL_CELL_COLOR 0xC9DCF7FFUL
/* a pop-up's table (style="list"): its least width, the most rows it shows
at once, its box's room round its rows and its buttons, the gap over its
buttons, its box's corners and its fill, shaded down */
#define TALL_LIST_LEAST 200
#define TALL_LIST_MOST 10
#define TALL_LIST_PAD 8.0f
#define TALL_LIST_BAR_GAP 8
#define TALL_LIST_RADIUS 8.75f
#define TALL_LIST_TOP 0xBF092549UL
#define TALL_LIST_FOOT 0xBF050D1CUL
#define TALL_CELL_ICON_Y 4
#define TALL_BADGE_GAP 4
#define TALL_BADGE_WIDTH 30
/* a <table badge="capsule">'s badge: a capsule its words' width and a pad
each side wide (the stock pill's width at least), as tall as the pill, its
fill and ring the controls' blue (a focused control's fill, opaque ring) */
#define TALL_BADGE_PAD 5
#define TALL_BADGE_HEIGHT 16
#define TALL_LOCK_WIDTH 14
/* a control cell's (kind="control"): its bar's and segments' height and
corners, an arrow's room at each end of a bar, a pip's size and its gap
from its words, a segment's words' inset at least, and a segment's width
at least on a touchscreen (a tap's); its blue at the alphas of its fill and
its ring (focused, then not), a third of them for a control not enabled,
the chosen segment filled dark and ringed bright; its words, the chosen
segment's and a bar's value's light, the others' blue */
#define TALL_CONTROL_HEIGHT 17
#define TALL_CONTROL_RADIUS 6.0f
#define TALL_CONTROL_ARROW 12
#define TALL_CONTROL_PIP_WIDTH 18
#define TALL_CONTROL_PIP_HEIGHT 10
#define TALL_CONTROL_PIP_GAP 6
#define TALL_CONTROL_INSET 3
#define TALL_CONTROL_TAP 48
#define TALL_CONTROL_BLUE 0x2996FFUL
#define TALL_CONTROL_FILL 102
#define TALL_CONTROL_FILL_FOCUSED 153
#define TALL_CONTROL_RING 110
#define TALL_CONTROL_RING_FOCUSED 140
#define TALL_CONTROL_NOTCH 85
#define TALL_CONTROL_CHOSEN 0x002244UL
#define TALL_CONTROL_CHOSEN_RING 0x2299FFUL
#define TALL_CONTROL_WORDS 0xCCCCCCFFUL
/* a control column's arrows (arrows="..."): each picture's width and height,
and the room each end of the value keeps for its arrow */
#define TALL_ARROWS_WIDTH 6.0f
#define TALL_ARROWS_HEIGHT 11.0f
#define TALL_ARROWS_ROOM 10
/* a bar between a column's arrows, Custom Edition's slider: its fill's end
square up to this much of the way along, rounded as the track's end over the
rest; its grip at the value, a light blue tab in the chosen ring's blue, its
width, its corners and its reach past the bar above and below */
#define TALL_BAR_ROUND_FROM 0.95f
#define TALL_BAR_GRIP 0x8CC8FFUL
#define TALL_BAR_GRIP_WIDTH 8.0f
#define TALL_BAR_GRIP_RADIUS 2.5f
#define TALL_BAR_GRIP_REACH 1.0f
/* (a row's mark in the place of its arrows, menu_table_cell's opens: a
list's burger, three bars as tall as the arrows; the revert loop's line) */
#define TALL_MARK_BURGER_WIDTH 12.0f
#define TALL_MARK_BURGER_BAR 2.0f
#define TALL_MARK_REVERT_LINE 1.5f
#define TALL_CONTROL_WORDS_BLUE 0x2895FFFFUL
#define TALL_BARS_WIDTH 24
#define TALL_BARS_GAP 2
/* (a title's arrow's room, and the gap before a search's glass) */
#define TALL_TITLE_ROOM 20
#define TALL_TITLE_RIGHT_ROOM 6
#define TALL_ARROW_GAP 2
#define TALL_SEARCH_GAP 2
/* a search of the screen's own off a touchscreen (GOAT Settings'): in the
band at its right, where the detail's right is, its word SEARCH and its glass,
or its field this wide and its X; the detail's room left of it, the same gap
between them */
#define TALL_BAND_SEARCH_Y 12
#define TALL_BAND_SEARCH_WIDTH 140
#define TALL_BAND_SEARCH_WORD 76
#define TALL_BAND_SEARCH_GAP 12
#define TALL_BAND_SEARCH_ROOM (TALL_BAND_SEARCH_WIDTH + TALL_SEARCH_GAP + 16 + TALL_BAND_SEARCH_GAP)
/* the words for no rows, the button under them */
#define TALL_EMPTY_Y 220
#define TALL_EMPTY_HEIGHT 80
#define TALL_EMPTY_INSET 24
#define TALL_TABLE_BUTTON_Y 308
#define TALL_TABLE_BUTTON_WIDTH 164
/* the panel, its inner margin, its button's room at its foot */
#define TALL_PANEL_X 440
#define TALL_PANEL_Y 74
#define TALL_PANEL_WIDTH 172
#define TALL_PANEL_HEIGHT 362
#define TALL_PANEL_MOVE 38
#define TALL_PANEL_GROW 68
#define TALL_PANEL_INSET 12
#define TALL_PANEL_BUTTON_FOOT 10
#define TALL_PILL_HEIGHT 16
#define TALL_PILL_GAP 4
/* the bar: its top (the tall layout's footer: TALL_FOOTER from the foot),
its prompts' margin and the gap between them, their height and words' left */
#define TALL_BAR_Y 448
#define TALL_PROMPT_MARGIN 24
#define TALL_PROMPT_GAP 2
#define TALL_PROMPT_HEIGHT 24
#define TALL_PROMPT_TEXT_X 5
#define TALL_PROMPT_RIGHT_ROOM 4
/* <buttons style="frame">: each button in a rounded frame (CE's PC button
frame, 126 by 20): its glow (radius 8), and inset 1.5 its navy fill edged a
unit wide; each in a 128 wide slot (wider only for words it cannot hold,
TALL_BUTTON_FRAME_PAD each side), the frame inset a unit each side and in
its height's middle, the slots TALL_PROMPT_GAP apart and 2 from the screen's
edges, the words in its middle (screens/prompt_frame); while the pointer is
over it, outlined */
#define TALL_BUTTON_FRAME_HEIGHT 20.0f
#define TALL_BUTTON_FRAME_RADIUS 8.0f
#define TALL_BUTTON_FRAME_INSET 1.5f
#define TALL_BUTTON_FRAME_SIDE 1.0f
#define TALL_BUTTON_FRAME_SLOT 128
#define TALL_BUTTON_FRAME_PAD 7
#define TALL_BUTTON_FRAME_MARGIN 2
#define TALL_BUTTON_FRAME_GLOW 0x552299FFUL
#define TALL_BUTTON_FRAME_FILL 0xFF002244UL
#define TALL_BUTTON_FRAME_RING 0xFF2288FFUL
#define TALL_BUTTON_FRAME_FOCUS_OUT 0xFFBBDDFFUL
#define TALL_BUTTON_FRAME_FOCUS_EDGE 0xFFEEFFFFUL
#define TALL_BUTTON_FRAME_FOCUS_IN 0xFA3192F3UL

/* a touchscreen's (_touch_browser's): a tap target's size, the gap between
two, the chips' top and left, the rows' top and width, the panel beside
them, the search at the top's right, the bar's top and its buttons' widths */
#define TOUCH_TAP 52
#define TOUCH_GAP 4
#define TOUCH_CHIPS_Y 76
#define TOUCH_CHIP_WIDTH 92
#define TOUCH_CHIP_STEP 98
#define TOUCH_CHIP_GROW 35
#define TOUCH_ROWS_Y 134
#define TOUCH_ROW_STEP 56
#define TOUCH_TABLE_WIDTH 364
#define TOUCH_ROWS_BOTTOM 410
#define TOUCH_DETAIL_X 66
#define TOUCH_DETAIL_Y 46
#define TOUCH_EMPTY_Y 230
#define TOUCH_TABLE_BUTTON_Y 316
#define TOUCH_TABLE_BUTTON_WIDTH 200
#define TOUCH_PANEL_X 400
#define TOUCH_PANEL_WIDTH 212
#define TOUCH_PANEL_HEIGHT 276
#define TOUCH_SEARCH_X 380
#define TOUCH_SEARCH_Y 18
#define TOUCH_SEARCH_WIDTH 176
#define TOUCH_SEARCH_MOVE (-102)
#define TOUCH_SEARCH_GROW 208
#define TOUCH_SEARCH_ICON 20
#define TOUCH_BAR_Y 414
#define TOUCH_PROMPT_WIDTH 136
#define TOUCH_BACK_WIDTH 110
#define TOUCH_PROMPT_GAP 6
#define TOUCH_MARGIN 28
/* (a heading's words in a touchscreen's row, on its first line) */
#define TOUCH_ROW_HEADING_Y 7

/* the panel's lines, one after another from its top (desktop, touch): the
first's gap, a heading's line, a text's line (a short text's and a long
text's), the gaps before pills (after a text), a pair (after
pills) and a text after a pair, a pill row's step, a pair's step */
#define PANEL_FIRST_GAP 12
#define TOUCH_PANEL_FIRST_GAP 10
#define PANEL_HEADING_LINE 24
#define TOUCH_PANEL_HEADING_LINE 22
#define PANEL_TEXT_LINE 22
#define PANEL_LONG_LINE 20
#define TOUCH_PANEL_TEXT_LINE 15
#define TOUCH_PANEL_LONG_LINE 21
#define PANEL_PILLS_GAP 4
#define TOUCH_PANEL_PILLS_GAP 2
#define PANEL_PAIR_GAP 3
#define PANEL_AFTER_PAIR_GAP 7
#define PANEL_PILL_STEP 20
#define PANEL_PAIR_STEP 22
#define PANEL_PAIR_LABEL_Y 3
#define PANEL_PAIR_LABEL_WIDTH 70
/* a table's lanes (lanes="2", the lobby's teams), side by side, as the
generated lobby's columns (tools/port_settings.py's LOBBY_*): the gap
between two, each its panel from the titles' top (a touchscreen's, the
chips') to the rows' bottom, its title and detail at its top, its rows under
them, each 8 in from its sides; a row's cells' words and dot in it */
#define TALL_LANE_GAP 12
#define TALL_LANE_TITLE_X 12
#define TALL_LANE_TITLE_Y 8
#define TALL_LANE_DETAIL_Y 12
#define TALL_LANE_DETAIL_WIDTH 90
#define TALL_LANE_ROWS_TOP 36
#define TALL_LANE_ROW_STEP 20
#define TALL_LANE_ROW_HEIGHT 18
#define TALL_LANE_ROW_INSET 8
#define TALL_LANE_CELL_Y (-3)
#define TALL_LANE_DOT 8
/* (a lane's title's colour, by its tone: red's, blue's; the third, its
own) */
#define TALL_LANE_RED 0xFF6B5EFFUL
#define TALL_LANE_BLUE 0x5AA9FFFFUL
#define TALL_MAXIMUM_LANES 4
/* a panel's choice: its height, its label's width, its value's place
between the arrows from its left (past the label and a gap, so that its
words never run into the left arrow), the
arrows' size; a touchscreen's height; the panel's buttons' gap one over
another */
#define PANEL_CHOICE_HEIGHT 22
#define TOUCH_PANEL_CHOICE_HEIGHT 32
#define PANEL_CHOICE_LABEL_X 8
#define PANEL_CHOICE_LABEL_WIDTH 56
#define PANEL_CHOICE_LABEL_GAP 4
#define PANEL_CHOICE_VALUE_X (PANEL_CHOICE_LABEL_X + PANEL_CHOICE_LABEL_WIDTH + PANEL_CHOICE_LABEL_GAP)
#define PANEL_CHOICE_ARROW 6
#define PANEL_CHOICE_GAP 0
#define PANEL_BUTTON_GAP 4
#define TALL_MAXIMUM_PANEL_BUTTONS 4
/* a chat (<chat>, the lobby's) under the table, across it: its line's
height, the line typed's (a touchscreen's), its inner margin, the gap over
it; the on-screen keyboard's rows' height over the panel's foot */
#define TALL_CHAT_LINE 15
#define TOUCH_CHAT_LINE 16
#define TALL_CHAT_INPUT 20
#define TOUCH_CHAT_INPUT 40
#define TALL_CHAT_INSET 6
#define TALL_CHAT_GAP 8
#define TALL_CHAT_NAME_GAP 6
#define TALL_CHAT_KEYBOARD_ROW 30
#define TALL_MAXIMUM_CHAT_LINES 12
#define TALL_MAXIMUM_PANELS MENU_SCREEN_MAXIMUM_PANELS
/* a panel's <picture>: its least height (less room left, it is gone), its
shape (the menus' pictures', 140 by 114: menu_pictures.h) */
#define PANEL_PICTURE_LEAST 40
#define PANEL_PICTURE_WIDTH 140
#define PANEL_PICTURE_HEIGHT 114
#define PANEL_PICTURE_GAP 6
/* a tall screen's own <spartan>, a lineup over its table's lanes: its most
height, and the gap under it */
#define TALL_LINEUP_MOST 160
#define TALL_LINEUP_GAP 4
/* (its places' names: the line under the Spartans' feet, in its height,
and the gap between two places' names) */
#define TALL_LINEUP_NAME 14
#define TALL_LINEUP_NAME_GAP 4
/* (a <spartan>'s line: the gap before and after it) */
#define PANEL_SPARTAN_GAP 6
#define PANEL_SPARTAN_FEET 25

/* (the menus' sounds: menu_functions.c's) */
#define TALL_SOUND_CURSOR 1
#define TALL_SOUND_FORWARD 2
#define TALL_SOUND_BACK 3

/* (16:9's width past the 640, and 21:9's past 16:9's: menu_tags.c's) */
#define TALL_PAST_EXTRA 286
/* (a ping's colours by how good: menu_functions.c's) */
#define TALL_MAXIMUM_ROWS 40
#define TALL_MAXIMUM_COLUMNS 8
#define TALL_MAXIMUM_SEARCHES 4
#define TALL_MAXIMUM_TABS 12
#define TALL_MAXIMUM_LINES 48
#define TALL_MAXIMUM_BOXES 760
#define TALL_MAXIMUM_TARGETS 128
#define TALL_MAXIMUM_PROMPTS 10
/* (an arrow's width in a key's cap, < or >: small_ui's) */
#define TALL_ARROW_LETTERS 6

/* small_ui's letters' advances (tools/port_settings.py's SMALL_UI_ADVANCES:
ui.map's font tag's), printable ASCII from the space, for the layout's
widths as the generator works them out */
static unsigned char const tall_small_advances[95] =
{
	4,3,7,10,8,13,9,6,5,5,7,8,3,5,3,6,9,6,9,9,10,9,9,8,9,9,3,3,6,7,6,8,11,10,10,9,10,8,7,10,10,4,9,9,8,11,10,10,9,
	10,10,9,9,11,9,12,9,10,9,5,6,4,8,7,5,8,8,7,9,7,5,9,9,4,5,7,4,12,8,8,8,9,6,8,6,9,7,11,7,8,7,6,4,5,8
};

static short tall_small_width(char const *text)
{
	short width = 0;

	for (; text && *text; text++)
	{
		unsigned char letter = (unsigned char)*text;

		width = (short)(width + (letter >= 32 && letter < 127 ? tall_small_advances[letter - 32] :
			tall_small_advances['W' - 32]));
	}
	return width;
}

/* ---------- the boxes: each widget's place and size, moved and grown on a
wide screen */

struct screen_box
{
	struct widget_instance *widget;
	/* its place at 4:3, and its move and growth at 16:9 (past it, as much
	again for each unit, the tall layout's past, unless centred) */
	short x, y;
	short dx, dw;
	boolean centred;
	/* its box (0: its definition's), its picture (NONE: its definition's) */
	short width, height;
	long picture;
	/* its words' colour, 0xRRGGBBAA (0: its own) */
	unsigned long color;
	/* (the box it is in, NONE: the screen; and where it is now, on the
	screen: a widget's offsets are from its parent's) */
	long parent;
	short at_x, at_y;
};

/* what a widget of the screen does when A, Start, a click or a tap is on it */
enum
{
	_target_tab,
	_target_title,
	_target_search_icon,
	_target_search_field,
	_target_search_clear,
	_target_row,
	_target_button,
	_target_choice,
	_target_chat,
};

struct screen_target
{
	struct widget_instance *widget;
	short kind;
	short index;
	char const *action;
};

struct screen_column
{
	struct menu_screen_block const *block;
	/* its place in a row and its title's, at 4:3, and their moves and
	growth at 16:9 */
	short x, width, move, grow;
	short title_x, title_width;
	struct widget_instance *title, *arrow_up, *arrow_down;
	/* (its search's: NONE for none) */
	short search;
	/* (a control column's arrows' picture, arrows="...": NONE for none) */
	long arrows;
};

struct screen_row_widgets
{
	/* (its lane, 0 for a table without) */
	short lane;
	struct widget_instance *row, *heading;
	struct widget_instance *text[TALL_MAXIMUM_COLUMNS], *badge[TALL_MAXIMUM_COLUMNS], *lock[TALL_MAXIMUM_COLUMNS],
		*picture[TALL_MAXIMUM_COLUMNS];
	/* (a symbol cell's cap, drawn under its words: its fill, 0xRRGGBBAA,
	0 for none; its shape; its words' width, this frame's) */
	unsigned long symbol_fill[TALL_MAXIMUM_COLUMNS];
	short symbol_shape[TALL_MAXIMUM_COLUMNS];
	/* (its cell's swatch before its words, 0 for none; this frame's) */
	unsigned long swatch[TALL_MAXIMUM_COLUMNS];
	short symbol_width[TALL_MAXIMUM_COLUMNS];
	/* (a plate's marks, this frame's: a change waiting, its pin mark as
	tall_plate_pin_mark gives it, and whether it is a heading, no plate) */
	short edited, pin;
	boolean headed, pinnable;
	/* (a heading that is the way back, its source's heading_click, this
	frame's: a click on its words goes back, tall_heading_back_at) */
	boolean back;
	/* (a row under a heading, this frame's, and how far its labels (a
	heading's words) move from their column's place: tall_row_in,
	tall_rows_indent; its pin mark that far in too) */
	boolean under;
	short in;
	/* (a control cell's, kind="control": its choices' words, placed each
	frame (a segment's each, a bar's value and its two arrows); its place
	as made and its line's height; this frame's control as drawn, NONE
	where it falls back to its words, with its count, value, mark and
	limit, whether it is dimmed or focused, and its words' width) */
	struct widget_instance *choice[TALL_MAXIMUM_COLUMNS][MENU_TABLE_CHOICES];
	short control_x[TALL_MAXIMUM_COLUMNS], control_move[TALL_MAXIMUM_COLUMNS],
		control_width[TALL_MAXIMUM_COLUMNS], control_grow[TALL_MAXIMUM_COLUMNS],
		control_line[TALL_MAXIMUM_COLUMNS];
	short control[TALL_MAXIMUM_COLUMNS], control_count[TALL_MAXIMUM_COLUMNS],
		control_value[TALL_MAXIMUM_COLUMNS], control_mark[TALL_MAXIMUM_COLUMNS],
		control_limit[TALL_MAXIMUM_COLUMNS], control_disabled[TALL_MAXIMUM_COLUMNS],
		control_focused[TALL_MAXIMUM_COLUMNS], control_words[TALL_MAXIMUM_COLUMNS];
	/* (this frame's: whether its value is between its column's arrows,
	tall_control_spins), and the mark in the place of its arrows
	(MENU_TABLE_OPENS_*: none, the arrows) */
	short control_spin[TALL_MAXIMUM_COLUMNS], control_opens[TALL_MAXIMUM_COLUMNS];
};

struct screen_search
{
	struct menu_screen_block const *block;
	/* its parts: the glass (or the touchscreen's bar), the field typed
	into, its X; the title it takes the place of (NULL: none) */
	struct widget_instance *icon, *field, *clear, *title;
	/* the list its parts are in */
	struct widget_instance *list;
	short field_width_base, field_grow;
	/* (a band's: the key a key-only button of the bar's that runs "search
	next" is, its picture before its word, NULL for none) */
	struct widget_instance *key;
	char const *key_name;
};

struct screen_line
{
	struct menu_screen_block const *block;
	struct widget_instance *widget, *label;
	/* (a choice's: its value and arrows, in its row) */
	struct widget_instance *value, *arrows[2];
	short width, grow;
	/* (a panel's line: its top as made, and its room, which the lines
	after it take while its if has no value; its panel; a picture's most
	height, its room as made, and a <spartan>'s, its screen's <spartan>) */
	short y, room;
	short panel;
	short most;
	long spartan;
	/* (a text's lines it does not fill now, in a panel with a picture: the
	picture's room, the lines after it moved up into it) */
	short spare;
};


struct screen_prompt
{
	struct menu_screen_block const *block;
	struct widget_instance *widget;
	char key[8];
	/* (the bar's: its width, and with the controller's pictures) */
	short width, grown;
	/* (a panel's last: filled, with its key, always, as the action A on
	the table's rows does too; else outlined, filled with its key only
	while it has the focus: tall_build_panel) */
	boolean filled;
};

/* a <panel> (one of a screen's, the first whose if has a value shown): its
block, its picture, its buttons, where its lines end and its buttons begin
as made */
struct screen_panel
{
	struct menu_screen_block const *block;
	struct widget_instance *widget;
	struct widget_instance *bars[TALL_MAXIMUM_PANEL_BUTTONS];
	struct screen_prompt buttons[TALL_MAXIMUM_PANEL_BUTTONS];
	long button_count;
	short lines_bottom;
};

struct screen_tall
{
	struct screen_box boxes[TALL_MAXIMUM_BOXES];
	long box_count;
	struct screen_target targets[TALL_MAXIMUM_TARGETS];
	long target_count;
	/* the values of the bindings, read once as the screen is made (the
	campaign's), and the rest each frame */
	struct screen_values values;
	/* the screen (the parts that take no focus), and its body (the rest) */
	struct widget_instance *owner, *body;
	/* (its frame drawn as vectors, band= or foot= off a touchscreen: the
	widget it is drawn on, the band and all under it this much lower
	(tall_frame_drop), the bar and the rows' and the panel's foot this much
	higher (tall_frame_lift); its lines, the file's) */
	struct widget_instance *frame;
	short drop, lift;
	short band, foot;
	/* the header's detail and the band's button (in a bar of its own, the
	body's first: the d-pad's and the stick's, up from the tabs, as well as
	the pointer's and its key's) */
	struct menu_screen_block const *header;
	struct widget_instance *detail;
	/* (<header detail-do>'s: the detail in a bar of its own, as the band's
	button) */
	struct widget_instance *detail_bar;
	/* (its View key's cap, left of its words while the pointer does not
	have the menus: tall_detail_key_frame) */
	struct widget_instance *detail_key;
	struct widget_instance *header_bar;
	struct screen_prompt header_button;
	/* the tabs */
	struct menu_screen_block const *tabs;
	struct widget_instance *strip;
	struct menu_screen_block const *tab_blocks[TALL_MAXIMUM_TABS];
	struct widget_instance *tab_widgets[TALL_MAXIMUM_TABS];
	long tab_count;
	short tab_shown;
	struct widget_instance *tab_keys[2];
	/* (each tab hidden, its if's binding empty: not shown, never stepped
	to, a folder taking no room; this frame's) */
	boolean tab_hidden[TALL_MAXIMUM_TABS];
	/* (drawn as folders, style="folder", not on a touchscreen: each tab
	marked (its id in the tabs' marked binding), its words' width, its span
	and its place along the strip from the first's, this frame's; the first
	shown where they are wider than the room between the keys) */
	boolean folders;
	boolean tab_marked[TALL_MAXIMUM_TABS];
	short tab_words[TALL_MAXIMUM_TABS];
	short tab_span[TALL_MAXIMUM_TABS];
	long tab_along[TALL_MAXIMUM_TABS];
	short tab_first;
	/* (the strip's focused tab last frame, NONE none: a tab newly focused by
	a key is kept in sight, tall_tabs_keep) */
	short tab_focus_was;
	/* (folders' keys of a picture, keys="...": its tag, NONE: the buttons'
	prompts. The folders then glide to where they are shown from (tab_glide,
	where they were drawn from last at tab_glide_at), are cut between the
	keys while wider than the room (tab_over) and are white while the pointer
	is over them) */
	long tab_arrows;
	real tab_glide;
	unsigned long tab_glide_at;
	boolean tab_over;
	/* the table */
	struct menu_screen_block const *table;
	struct menu_table_source const *source;
	struct widget_instance *titles, *line, *empty;
	struct screen_column columns[TALL_MAXIMUM_COLUMNS];
	long column_count;
	struct screen_row_widgets rows[TALL_MAXIMUM_ROWS];
	short row_count;
	short row_height, row_step, rows_y;
	/* (a table of plates, style="plate" or "list" off a touchscreen; a
	pop-up's, "list": its rows' left and width, from its columns, its rows'
	top and height and its bar's place now, from how many it lists) */
	boolean plates, listing;
	/* (<buttons style="frame">'s, not on a touchscreen) */
	boolean framed;
	short list_x, list_width, list_top, list_rows_height, list_bar_y;
	/* (a pop-up's buttons' width in all, side by side in the middle:
	tall_bar_lay_out; 0 for none) */
	short list_buttons;
	struct widget_instance *table_bar;
	struct screen_prompt table_button;
	struct menu_table_view view;
	/* (a table of scroll="pixel" whose source steps its rows: a row slot
	more than fit, partly in view at the foot as it scrolls; its rows drawn
	up by shift; the last frame's time; its thumb held, and the pointer's y
	and the thumb's top at the press) */
	boolean scrolls;
	short shift;
	unsigned long frame_at;
	boolean thumb_held, pointer_was_held;
	short thumb_y0;
	/* (a control bar pressed (tall_slider_drag): its row (the source's, NONE
	none), the column, the pointer's x at the press, whether it has moved
	past the slop, and whether the pointer was held last frame) */
	short drag_index, drag_column, drag_x0;
	boolean drag_moved, drag_was_held;
	real thumb_top0;
	/* (how wide its thumb is grown: 0 its own width, 1 TALL_THUMB_WIDE) */
	real thumb_wide;
	/* (its bars' clicks, a second soon and close by its number typed:
	MENU_TABLE_CONTROL_TYPED) */
	struct menu_slider_drag slider_clicks;
	/* (the middle button's autoscroll running, and its anchor, the
	screen's: tall_autoscroll_frame) */
	boolean auto_on;
	short auto_x, auto_y;
	/* its lanes: how many, the rows each has, and each one's block, panel,
	title and detail; the panel across them all, while a lane's label has
	no value (one lane then) */
	short lanes, lane_rows;
	struct menu_screen_block const *lane_blocks[TALL_MAXIMUM_LANES];
	struct widget_instance *lane_panels[TALL_MAXIMUM_LANES], *lane_titles[TALL_MAXIMUM_LANES],
		*lane_details[TALL_MAXIMUM_LANES];
	struct widget_instance *lane_span;
	/* (the focus put on the bar for want of a row: back on the first row
	that comes, unless it has been moved since) */
	boolean focus_waiting;
	/* (the body's focus last frame: which way the d-pad moved it onto the
	column titles, tall_titles_passed) */
	struct widget_instance *focus_last;
	/* its chat: its block and source, its height (the table's foot over it),
	its panel, each line's name and words, the line typed's place, and the
	layer its on-screen keyboard is drawn on, over the rest */
	struct menu_screen_block const *chat;
	struct menu_chat_source const *chat_source;
	short chat_height;
	struct widget_instance *chat_panel, *chat_names[TALL_MAXIMUM_CHAT_LINES], *chat_texts[TALL_MAXIMUM_CHAT_LINES];
	struct widget_instance *chat_input, *chat_keyboard;
	/* the searches (a column's, or the screen's), the one typed into */
	struct screen_search searches[TALL_MAXIMUM_SEARCHES];
	long search_count;
	short search_editing;
	/* (a controller's: the search the on-screen keyboard types for, + 1; 0
	none) */
	short search_keyboard;
	/* the panels, their lines; the one shown (NONE before the first frame)
	and its picture; the focus before another than the first was shown */
	struct screen_line lines[TALL_MAXIMUM_LINES];
	long line_count;
	struct screen_panel panels[TALL_MAXIMUM_PANELS];
	long panel_count;
	short panel_shown;
	struct widget_instance *panel_widget;
	struct widget_instance *panel_focus_before;
	/* (the shown panel's text's size, its scale: 0 at its own, and the
	tag its lines are of; menu_screen_text_scale, tall_text_scale) */
	real panel_scale;
	long panel_text_tag;
	/* its own <spartan>, a lineup over the table's lanes: the widget its
	Spartans are drawn at, its height, its screen's <spartan> (NONE: none) */
	struct widget_instance *lineup;
	short lineup_height;
	long lineup_spartan;
	/* (its places' names, under their Spartans: its names' binding, NULL
	for none) */
	char const *lineup_names_binding;
	struct widget_instance *lineup_names[MAXIMUM_MENU_SPARTAN_PLACES];
	/* the bar's prompts */
	struct widget_instance *bar;
	struct screen_prompt prompts[TALL_MAXIMUM_PROMPTS];
	long prompt_count;
	/* (the bar's prompts shown as it was last laid out, a bit of each) */
	unsigned long bar_shown;
	/* the keyboard's own keys (keys="extended"): whether it takes them, the
	tab a key chose (NONE: none; run as RB's, tall_key) and the move of the
	focus among the rows a key asked for (_tall_keys_*: tall_rows_frame) */
	boolean keys;
	short keys_tab;
	short keys_move;
};

/* the tall screens open, by their screen_open's place */
static struct screen_tall *tall_screens[SCREEN_MAXIMUM_OPEN];
static struct screen_tall tall_storage[2];

static struct screen_tall *tall_of(struct screen_open const *open)
{
	return tall_screens[open - screens.open];
}

/* a move or growth of dx at 16:9 now (and past 16:9 as much again for each
unit, the tall layout's past: by the screen's edges' move for a move alone,
grows: by its whole width), none for a centred box */
static short tall_wide(short dx, boolean grows, boolean centred)
{
	short moved = ui_widget_port_wide_scale(dx, ui_widget_port_wide_extra());
	long past = (long)dx * TALL_PAST_EXTRA;

	if (centred || ui_widget_port_touch_menus())
		return moved;
	past = (past + (past < 0 ? -WIDE_LAYOUT_EXTRA / 2 : WIDE_LAYOUT_EXTRA / 2)) / WIDE_LAYOUT_EXTRA;
	return (short)(moved + ui_widget_port_past_scale((short)past, grows ? ui_widget_port_past_extra() :
		ui_widget_port_past_move()));
}

static struct screen_box *tall_box_of(struct screen_tall *tall, struct widget_instance const *widget)
{
	long index;

	for (index = 0; widget && index < tall->box_count; index++)
	{
		if (tall->boxes[index].widget == widget)
			return &tall->boxes[index];
	}
	return NULL;
}

/* a block's widget made in the parent at x, y (moved dx and dw wider at
16:9), as wide and tall as width and height (0: its own), kept as a box */
static struct widget_instance *tall_add(struct screen_tall *tall, struct widget_instance *parent, long tag, short x,
	short y, short dx, short dw, short width, short height)
{
	struct widget_instance *widget;
	struct screen_box *box;

	if (tag == NONE || !parent || tall->box_count >= TALL_MAXIMUM_BOXES)
		return NULL;
	widget = ui_widget_port_add_child(parent, tag, NULL);
	if (!widget)
		return NULL;
	box = &tall->boxes[tall->box_count++];
	memset(box, 0, sizeof(*box));
	box->widget = widget;
	box->x = x;
	box->y = y;
	box->dx = dx;
	box->dw = dw;
	box->width = width;
	box->height = height;
	box->picture = NONE;
	box->parent = NONE;
	{
		long index;

		for (index = 0; index < tall->box_count - 1; index++)
		{
			if (tall->boxes[index].widget == parent)
				box->parent = index;
		}
	}
	widget->horizontal_offset = x;
	widget->vertical_offset = y;
	return widget;
}

static void tall_target(struct screen_tall *tall, struct widget_instance *widget, short kind, short index,
	char const *action)
{
	if (!widget || tall->target_count >= TALL_MAXIMUM_TARGETS)
		return;
	tall->targets[tall->target_count].widget = widget;
	tall->targets[tall->target_count].kind = kind;
	tall->targets[tall->target_count].index = index;
	tall->targets[tall->target_count].action = action;
	tall->target_count++;
}

/* a picture of the menus' parts by its name and size ("main_menu/parts/
row_%dx%d"), NONE if there is none (the widget's own then) */
static long tall_picture(char const *format, short width, short height)
{
	char name[128];
	char tag_name[160];
	long index;

	snprintf(name, sizeof(name), format, width, height);
	snprintf(tag_name, sizeof(tag_name), "pc\\%s", name);
	for (index = 0; tag_name[index]; index++)
	{
		if (tag_name[index] == '/')
			tag_name[index] = '\\';
	}
	return tag_loaded(BITMAP_GROUP_TAG, tag_name);
}

static void tall_box_picture(struct screen_tall *tall, struct widget_instance *widget, char const *format, short width,
	short height)
{
	struct screen_box *box = tall_box_of(tall, widget);

	if (box)
		box->picture = tall_picture(format, width, height);
}

static void tall_centred(struct screen_tall *tall, struct widget_instance *widget)
{
	struct screen_box *box = tall_box_of(tall, widget);

	if (box)
		box->centred = TRUE;
}

/* a text's value now (UTF-8): its bindings filled; FALSE (empty) if one has
none */
static boolean tall_text(struct screen_tall *tall, char const *text, char *out, unsigned long size)
{
	if (!text)
	{
		out[0] = 0;
		return FALSE;
	}
	if (!menu_screen_text(text, screen_value, &tall->values, out, size))
	{
		out[0] = 0;
		return FALSE;
	}
	return TRUE;
}

/* a binding's value now ("" for none) */
static char const *tall_binding(struct screen_tall *tall, char const *name, char *out, unsigned long size)
{
	out[0] = 0;
	if (name && !screen_value(&tall->values, name, out, size))
		out[0] = 0;
	return out;
}

/* whether a block is shown now: its when holds, its if has a value */
static boolean tall_shown(struct screen_tall *tall, struct menu_screen_block const *block)
{
	char value[MENU_SCREEN_MAXIMUM_TEXT];

	if (!menu_screen_when(block->when))
		return FALSE;
	return !block->condition || tall_binding(tall, block->condition, value, sizeof(value))[0];
}

static void tall_text_set(struct widget_instance *widget, char const *utf8)
{
	if (widget)
		screen_text_set(widget, utf8);
}

static void visible_set_safe(struct widget_instance *widget, boolean visible)
{
	if (widget)
		widget->visible = visible;
}

/* the key's picture's name in a prompt's words ("%a-button") */
static char const *tall_key_picture(char const *key)
{
	static struct
	{
		char const *key;
		char const *picture;
	} const pictures[] =
	{
		{ "accept", "%a-button" }, { "back", "%b-button" }, { "x", "%x-button" }, { "y", "%y-button" },
		{ "lb", "%white-button" }, { "rb", "%black-button" }, { "lt", "%left-trigger" },
		{ "rt", "%right-trigger" }, { "r3", "%right-thumb" }, { "view", "%back-button" },
		{ "dpad", "%dpad-left%dpad-right" },
	};
	long index;

	/* (the D-pad's left and right: on the keyboard, its arrows' keys,
	ui_widget_port_menu_key) */
	for (index = 0; index < NUMBEROF(pictures); index++)
	{
		if (!strcmp(pictures[index].key, key))
			return pictures[index].picture;
	}
	return "%a-button";
}

/* the button a key is (input.h's gamepad buttons) */
static short tall_key_button(char const *key)
{
	static struct
	{
		char const *key;
		short button;
	} const buttons[] =
	{
		{ "accept", _gamepad_analog_button_a }, { "back", _gamepad_analog_button_b },
		{ "x", _gamepad_analog_button_x }, { "y", _gamepad_analog_button_y },
		{ "lb", _gamepad_analog_button_white }, { "rb", _gamepad_analog_button_black },
		{ "lt", _gamepad_analog_button_left_trigger }, { "rt", _gamepad_analog_button_right_trigger },
		{ "r3", _gamepad_binary_button_right_thumb }, { "view", _gamepad_binary_button_back },
	};
	long index;

	for (index = 0; key && index < NUMBEROF(buttons); index++)
	{
		if (!strcmp(buttons[index].key, key))
			return buttons[index].button;
	}
	return NONE;
}

/* the keyboard's key a prompt's button is drawn as (tools/port_settings.py's
BROWSER_KEYS: a screen with a table has the browsers' keys), for its width */
static char const *tall_keyboard_key(char const *key)
{
	static struct
	{
		char const *key;
		char const *name;
	} const names[] =
	{
		{ "accept", "Enter" }, { "back", "Esc" }, { "x", "Tab" }, { "y", "F" }, { "lb", "Q" }, { "rb", "E" },
		{ "lt", "L" }, { "rt", "R" }, { "r3", "/" }, { "view", "F1" },
	};
	long index;

	for (index = 0; index < NUMBEROF(names); index++)
	{
		if (!strcmp(names[index].key, key))
			return names[index].name;
	}
	return "E";
}

/* where a prompt's words end with the keyboard's key (port_settings.py's
prompt_words_end) and with the controller's picture (controller_prompt_end) */
static short tall_prompt_end(char const *key, char const *label, boolean controller)
{
	char spaced[MENU_SCREEN_MAXIMUM_TEXT];
	short advance;

	snprintf(spaced, sizeof(spaced), " %s", label);
	if (controller)
	{
		advance = !strcmp(key, "rt") ? 69 : !strcmp(key, "lt") ? 62 : !strcmp(key, "r3") ? 65 : !strcmp(key, "dpad") ?
			2 * 9 : 9;
	}
	else if (!strcmp(key, "dpad"))
	{
		/* (two keys' caps, the left arrow's and the right's, < and >:
		TALL_ARROW_LETTERS) */
		short width = (short)MAX(TALL_ARROW_LETTERS + 2 * 3, 19);

		width = (short)(width + (width - TALL_ARROW_LETTERS) % 2);
		advance = (short)(2 * (4 + width + 3));
	}
	else
	{
		short letters = tall_small_width(tall_keyboard_key(key));
		short width = (short)MAX(letters + 2 * 3, 19);

		width = (short)(width + (width - letters) % 2);
		advance = (short)(4 + width + 3);
	}
	return (short)(advance + tall_small_width(spaced));
}

/* ---------- the frame (band= and foot=) */

/* how much lower a screen's band and all under it are: its band's line's
move down from the tall layout's (0 where it has none) */
static short tall_frame_drop(short band)
{
	return band > TALL_BAND ? (short)(band - TALL_BAND) : 0;
}

/* how much higher its bar and its rows' and panel's foot are: its footer's
line's move up from the tall layout's (0 where it has none) */
static short tall_frame_lift(short foot)
{
	return foot > 0 && foot < TALL_FOOT ? (short)(TALL_FOOT - foot) : 0;
}

/* the frame's pieces down the screen (band and foot its lines, 0 the tall
layout's): each's top and bottom, its colours there; how many */
static short tall_frame_pieces(short band, short foot, real top[TALL_FRAME_PIECES],
	real bottom[TALL_FRAME_PIECES], pixel32 from[TALL_FRAME_PIECES], pixel32 to[TALL_FRAME_PIECES])
{
	real band_line = (real)(band > 0 ? band : TALL_BAND);
	real foot_line = (real)(foot > 0 ? foot : TALL_FOOT);
	real footer = foot > 0 ? foot_line + 1.0f + TALL_FRAME_FOOT_BAND : (real)SCREEN_HEIGHT;
	real edges[TALL_FRAME_PIECES + 1];
	static pixel32 const colours[TALL_FRAME_PIECES][2] = {
		{ TALL_FRAME_TOP, TALL_FRAME_TOP },
		{ TALL_FRAME_BAND_LINE, TALL_FRAME_BAND_LINE },
		{ TALL_FRAME_BODY_TOP, TALL_FRAME_BODY_BOTTOM },
		{ TALL_FRAME_FOOT_LINE, TALL_FRAME_FOOT_LINE },
		{ TALL_FRAME_FOOTER, TALL_FRAME_FOOTER },
	};
	short index, count = 0;

	edges[0] = 0.0f;
	edges[1] = band_line;
	edges[2] = band_line + 1.0f;
	edges[3] = foot_line;
	edges[4] = foot_line + 1.0f;
	edges[5] = footer;
	for (index = 0; index < TALL_FRAME_PIECES; index++)
	{
		if (edges[index + 1] <= edges[index])
			continue;
		top[count] = edges[index];
		bottom[count] = edges[index + 1];
		from[count] = colours[index][0];
		to[count] = colours[index][1];
		count++;
	}
	return count;
}

/* ---------- making the screen */

static long tall_tag(char const *name)
{
	char tag_name[96];

	snprintf(tag_name, sizeof(tag_name), "pc\\screens\\%s", name);
	return tag_loaded(UI_WIDGET_DEFINITION_TAG, tag_name);
}

/* a panel's widget (blocks.xml's): a style="plate" panel's has no picture,
its shape drawn (tall_plate_draw), the stock one its picture's */
static char const *tall_panel_widget(boolean plate)
{
	return plate ? "plate_panel" : "panel";
}

/* a table's row's widget (blocks.xml's): a lane's, a touchscreen's, a
plate's (a table of plates', any: no picture, its plate drawn, the focused
one's its focus; its left and right the table's, the menu's where it has
none), one that steps (its table's left and right reach it:
tall_table_steps) or the plain one, which leaves left and right to the
menu */
static char const *tall_row_widget(boolean laned, boolean touch, boolean plates, boolean steps)
{
	return laned ? "lane_row" : touch ? "touch_row" : plates ? "plate_row" : steps ? "step_row" : "row";
}

/* whether a table's rows take left and right (its left and right
actions; with display.goat_menus only: off, rows leave them to the menu as
stock does) */
static boolean tall_table_steps(struct screen_tall const *tall)
{
	return tall->table && (tall->table->left_action || tall->table->right_action) &&
		config_boolean("display.goat_menus");
}

/* the band: its detail, its button */
static void tall_build_header(struct screen_tall *tall, struct widget_instance *screen,
	struct menu_screen const *file, long header_index)
{
	struct menu_screen_block const *header = &file->blocks[header_index];
	boolean touch = ui_widget_port_touch_menus() != 0;
	long index;
	/* (the detail's room: left of a search of the screen's own in the band,
	tall_build_search's, off a touchscreen) */
	short room = TALL_DETAIL_WIDTH;

	for (index = 0; !touch && index < file->block_count; index++)
	{
		if (file->blocks[index].kind == MENU_SCREEN_SEARCH && file->blocks[index].parent < 0 &&
			menu_screen_when(file->blocks[index].when))
			room = (short)(TALL_DETAIL_WIDTH - TALL_BAND_SEARCH_ROOM);
	}
	tall->header = header;
	if (header->empty)
	{
		/* (detail-do's: a link, in a bar of its own in the body, so that the
		pointer clicks it and the d-pad reaches it, as the band's button) */
		if (!touch && header->action)
		{
			tall->detail_bar = tall_add(tall, tall->body, tall_tag("bar"), 0, (short)(TALL_DETAIL_Y + tall->drop), 0, 0, 0, 0);
			tall->detail = tall_add(tall, tall->detail_bar, tall_tag("header_detail_do"),
				TALL_DETAIL_X, (short)(TALL_DETAIL_Y + tall->drop), 106, 0, room, 0);
			if (tall->detail_bar && tall->detail)
			{
				tall->detail_bar->focused_child = tall->detail;
				tall_target(tall, tall->detail, _target_button, NONE, header->action);
			}
			/* (the key's cap in a text of its own, drawn from its left: a
			cap in the right-aligned words is measured as its token's letters,
			which cut them short) */
			tall->detail_key = tall_add(tall, screen, tall_tag("header_detail_left"),
				TALL_DETAIL_X, (short)(TALL_DETAIL_Y + tall->drop), 106, 0, 0, 0);
			tall_text_set(tall->detail_key, "%back-button");
			visible_set_safe(tall->detail_key, FALSE);
		}
		else
			tall->detail = touch ?
				tall_add(tall, screen, tall_tag("header_detail_left"), TOUCH_DETAIL_X, TOUCH_DETAIL_Y, -106, 0, 0, 0) :
				tall_add(tall, screen, tall_tag("header_detail"), TALL_DETAIL_X,
					(short)(TALL_DETAIL_Y + tall->drop), 106, 0, room, 0);
	}
	for (index = 0; index < file->block_count; index++)
	{
		struct menu_screen_block const *button = &file->blocks[index];
		struct widget_instance *made;

		if (button->kind != MENU_SCREEN_BUTTON || button->parent != header_index || !menu_screen_when(button->when))
			continue;
		/* (in a bar, as the table's and the panel's buttons: the pointer
		clicks and taps only a list's items, and the screen is none; the
		body's first, so that the d-pad and the stick reach it as they reach
		every other focusable block, up from the tabs (or the first row), and
		A presses it) */
		tall->header_bar = tall_add(tall, tall->body, tall_tag("bar"), 0, (short)(TALL_BUTTON_Y + tall->drop), 0, 0, 0,
			0);
		made = tall_add(tall, tall->header_bar, screens.button_tag, TALL_BUTTON_X, (short)(TALL_BUTTON_Y + tall->drop),
			0, 0, 0, 0);
		tall_centred(tall, made);
		if (made)
			tall->header_bar->focused_child = made;
		tall->header_button.block = button;
		tall->header_button.widget = made;
		snprintf(tall->header_button.key, sizeof(tall->header_button.key), "%s", button->key);
		if (button->action)
			tall_target(tall, made, _target_button, NONE, button->action);
		break;
	}
}

/* the tabs: a strip of them (a touchscreen's chips), spread on a wide
screen, and their keys' prompts at either end */
static void tall_build_tabs(struct screen_tall *tall, struct widget_instance *screen, struct menu_screen const *file,
	long tabs_index)
{
	boolean touch = ui_widget_port_touch_menus() != 0;
	long index, count = 0, made_index = 0;
	short y = touch ? TOUCH_CHIPS_Y : (short)(TALL_TABS_Y + tall->drop);

	tall->tabs = &file->blocks[tabs_index];
	tall->folders = !touch && tall->tabs->style == MENU_SCREEN_STYLE_FOLDER;
	tall->tab_shown = NONE;
	tall->tab_focus_was = NONE;
	tall->tab_first = 0;
	tall->tab_arrows = tall->folders && tall->tabs->arrows ? screen_picture_tag(tall->tabs->arrows) : NONE;
	tall->tab_glide = 0.0f;
	tall->tab_glide_at = 0;
	tall->tab_over = FALSE;
	tall->strip = tall_add(tall, tall->body, tall_tag("tabs"), 0, y, 0, 0, 0, touch ? TOUCH_TAP : 0);
	for (index = 0; index < file->block_count; index++)
		count += file->blocks[index].kind == MENU_SCREEN_TAB && file->blocks[index].parent == tabs_index &&
			menu_screen_when(file->blocks[index].when);
	for (index = 0; tall->strip && index < file->block_count && made_index < TALL_MAXIMUM_TABS; index++)
	{
		struct menu_screen_block const *tab = &file->blocks[index];
		struct widget_instance *made;
		char label[MENU_SCREEN_MAXIMUM_TEXT];

		if (tab->kind != MENU_SCREEN_TAB || tab->parent != tabs_index || !menu_screen_when(tab->when))
			continue;
		if (touch)
		{
			made = tall_add(tall, tall->strip, tall_tag("chip"), (short)(TOUCH_MARGIN + made_index * TOUCH_CHIP_STEP), y,
				(short)(-106 + made_index * TOUCH_CHIP_GROW), TOUCH_CHIP_GROW, 0, 0);
		}
		else
		{
			made = tall_add(tall, tall->strip, tall_tag(tall->folders ? "folder_tab" : "tab"),
				(short)(TALL_TABS_X + made_index * TALL_TAB_STEP), y, 0, 0, 0, 0);
			/* (each moved by its part of 16:9's room, as Settings' tabs:
			rounded as the generator rounds them) */
			if (made)
			{
				double exact = -106.0 + 212.0 * (double)made_index / (double)(count > 1 ? count - 1 : 1);

				tall_box_of(tall, made)->dx = (short)(exact < 0 ? -(long)(-exact + 0.5) : (long)(exact + 0.5));
			}
			tall_centred(tall, made);
		}
		if (!made)
			break;
		tall_text(tall, tab->label, label, sizeof(label));
		tall_text_set(made, label);
		tall->tab_blocks[made_index] = tab;
		tall->tab_widgets[made_index] = made;
		tall_target(tall, made, _target_tab, (short)made_index, tab->action);
		made_index++;
	}
	tall->tab_count = made_index;
	/* (the keys that step them: the computer's, beside them) */
	if (!touch && made_index)
	{
		struct widget_instance *key;

		boolean pictured = tall->tab_arrows != NONE;

		/* (keys of a picture, keys="...": pictures of LB and RB to the
		engine, a click on one pressing it (ui_mouse_key_button), drawn by
		tall_tabs_draw) */
		key = tall_add(tall, screen, tall_tag(pictured ? "white_butn_tab_key" : "tab_key"), TALL_TAB_KEY_X, y, -106, 0,
			0, 0);
		tall_centred(tall, key);
		tall_text_set(key, pictured ? "" : "%white-button");
		tall->tab_keys[0] = key;
		/* (folders': the last at the room's right, as the first is at its
		left: tall_folders_layout spreads them between) */
		key = tall_add(tall, screen, tall_tag(pictured ? "black_butn_tab_key" : "tab_key"), tall->folders ?
			(short)(SCREEN_WIDTH - TALL_TABS_X + 2) : (short)(TALL_TABS_X + (made_index - 1) * TALL_TAB_STEP +
			TALL_TAB_WIDTH + 4), y, 106, 0, 0, 0);
		tall_centred(tall, key);
		tall_text_set(key, pictured ? "" : "%black-button");
		tall->tab_keys[1] = key;
	}
}

/* a search's parts: in a column's title (the glass after the title's
words, the field in the column's place, its X at the column's right), or
the screen's own at the top's right (a touchscreen's: its bar, its field,
its X beside them) */
static void tall_build_search(struct screen_tall *tall, struct menu_screen const *file,
	struct menu_screen_block const *block, struct screen_column *column)
{
	struct screen_search *search;
	short index;

	if (tall->search_count >= TALL_MAXIMUM_SEARCHES || !menu_screen_when(block->when))
		return;
	index = (short)tall->search_count++;
	search = &tall->searches[index];
	memset(search, 0, sizeof(*search));
	search->block = block;
	if (column)
	{
		short y = (short)(TALL_TITLES_Y + tall->drop);
		short field_width = (short)(column->width - 16 - TALL_SEARCH_GAP);

		search->list = tall->titles;
		search->title = column->title;
		search->icon = tall_add(tall, tall->titles, tall_tag("search_icon"),
			(short)(TALL_TABLE_X + column->title_x + column->title_width), y, (short)(-106 + column->move), 0, 0, 0);
		search->field = tall_add(tall, tall->titles, tall_tag("search_field"), (short)(TALL_TABLE_X + column->x), y,
			(short)(-106 + column->move), column->grow, field_width, 0);
		tall_box_picture(tall, search->field, "main_menu/parts/outline_%dx%d", field_width, 16);
		search->clear = tall_add(tall, tall->titles, tall_tag("search_clear"),
			(short)(TALL_TABLE_X + column->x + column->width - 16), y, (short)(-106 + column->move + column->grow), 0,
			0, 0);
		search->field_width_base = field_width;
		search->field_grow = column->grow;
		column->search = index;
	}
	else if (!ui_widget_port_touch_menus())
	{
		/* (off a touchscreen: in the band at its right, its word and glass
		in a bar of their own in the body, reached as the band's other
		blocks are, up from the tabs) */
		char label[MENU_SCREEN_MAXIMUM_TEXT];
		short right = (short)(TALL_DETAIL_X + TALL_DETAIL_WIDTH);
		short y = (short)(TALL_BAND_SEARCH_Y + tall->drop);

		search->list = tall_add(tall, tall->body, tall_tag("titles"), 0, y, 0, 0, 0, 0);
		search->title = tall_add(tall, search->list, tall_tag("title_right"),
			(short)(right - 16 - TALL_SEARCH_GAP - TALL_BAND_SEARCH_WORD), y, 106, 0, TALL_BAND_SEARCH_WORD, 0);
		tall_text(tall, block->label ? block->label : "SEARCH", label, sizeof(label));
		tall_text_set(search->title, label);
		search->icon = tall_add(tall, search->list, tall_tag("search_icon"), (short)(right - 16), y, 106, 0, 0, 0);
		search->field = tall_add(tall, search->list, tall_tag("search_field"),
			(short)(right - 16 - TALL_SEARCH_GAP - TALL_BAND_SEARCH_WIDTH), y, 106, 0, TALL_BAND_SEARCH_WIDTH, 0);
		search->clear = tall_add(tall, search->list, tall_tag("search_clear"), (short)(right - 16), y, 106, 0, 0, 0);
		search->field_width_base = TALL_BAND_SEARCH_WIDTH;
		search->field_grow = 0;
		/* (its word a click's way in too, as its glass) */
		tall_target(tall, search->title, _target_search_icon, index, NULL);
		/* (the key that types into it, a button of the bar's running
		"search next": its picture before its word, the active input's,
		tall_search_key_frame) */
		{
			long other;

			for (other = 0; file && other < file->block_count && !search->key_name; other++)
			{
				struct menu_screen_block const *button = &file->blocks[other];

				if (button->kind == MENU_SCREEN_BUTTON && button->action && button->key &&
					!strcmp(button->action, "search next") && menu_screen_when(button->when))
				{
					search->key_name = button->key;
					/* Parent to screen (like tall->detail_key), not search->list:
					 * header_detail_left is 300px wide, so placing it in a column_list
					 * turned it into a mouse item that swallowed clicks on SEARCH and
					 * its magnifying glass. */
					search->key = tall_add(tall, tall->body->parent, tall_tag("header_detail_left"),
						(short)(right - 16 - TALL_SEARCH_GAP - TALL_BAND_SEARCH_WORD), y, 106, 0, 0, 0);
					tall_text_set(search->key, tall_key_picture(button->key));
				}
			}
		}
		if (search->list)
			search->list->focused_child = search->icon;
	}
	else
	{
		char label[MENU_SCREEN_MAXIMUM_TEXT];
		short icon_y = (TOUCH_TAP - TOUCH_SEARCH_ICON) / 2;

		search->list = tall_add(tall, tall->body, tall_tag("titles"), 0, TOUCH_SEARCH_Y, 0, 0, 0, TOUCH_TAP);
		search->icon = tall_add(tall, search->list, tall_tag("touch_search"), TOUCH_SEARCH_X, TOUCH_SEARCH_Y,
			TOUCH_SEARCH_MOVE, TOUCH_SEARCH_GROW, 0, 0);
		tall_add(tall, search->icon, tall_tag("touch_search_glass"), (short)(TOUCH_SEARCH_X + icon_y),
			(short)(TOUCH_SEARCH_Y + icon_y), TOUCH_SEARCH_MOVE, 0, 0, 0);
		tall_text(tall, block->label ? block->label : "SEARCH", label, sizeof(label));
		tall_text_set(search->icon, label);
		search->field = tall_add(tall, search->list, tall_tag("touch_search_field"), TOUCH_SEARCH_X, TOUCH_SEARCH_Y,
			TOUCH_SEARCH_MOVE, TOUCH_SEARCH_GROW, 0, 0);
		tall_add(tall, search->field, tall_tag("touch_search_glass"), (short)(TOUCH_SEARCH_X + icon_y),
			(short)(TOUCH_SEARCH_Y + icon_y), TOUCH_SEARCH_MOVE, 0, 0, 0);
		search->clear = tall_add(tall, search->list, tall_tag("touch_search_clear"),
			(short)(TOUCH_SEARCH_X + TOUCH_SEARCH_WIDTH + TOUCH_GAP), TOUCH_SEARCH_Y, 106, 0, 0, 0);
		tall_add(tall, search->clear, tall_tag("touch_search_cross"),
			(short)(TOUCH_SEARCH_X + TOUCH_SEARCH_WIDTH + TOUCH_GAP + icon_y), (short)(TOUCH_SEARCH_Y + icon_y), 106, 0,
			0, 0);
		search->field_width_base = TOUCH_SEARCH_WIDTH;
		search->field_grow = TOUCH_SEARCH_GROW;
	}
	tall_target(tall, search->icon, _target_search_icon, index, NULL);
	tall_target(tall, search->field, _target_search_field, index, NULL);
	tall_target(tall, search->clear, _target_search_clear, index, NULL);
	if (search->field)
		search->field->visible = FALSE;
	if (search->clear)
		search->clear->visible = FALSE;
}

static void tall_lanes_frame(struct screen_tall *tall);

/* the table's rows' foot: over its chat, if it has one */
static short tall_rows_bottom(struct screen_tall const *tall)
{
	short bottom = ui_widget_port_touch_menus() ? TOUCH_ROWS_BOTTOM : (short)(TALL_ROWS_BOTTOM - tall->lift);

	return (short)(tall->chat ? bottom - tall->chat_height - TALL_CHAT_GAP : bottom);
}

/* a table's lanes: their top (under the lineup, if the screen has one),
each one's width */
static short tall_lanes_base(struct screen_tall const *tall)
{
	return ui_widget_port_touch_menus() ? TOUCH_CHIPS_Y : (short)(TALL_TITLES_Y + tall->drop);
}

static short tall_lanes_top(struct screen_tall const *tall)
{
	return (short)(tall_lanes_base(tall) + (tall->lineup_height ? tall->lineup_height + TALL_LINEUP_GAP : 0));
}

static short tall_lane_width(short table_width, short lanes)
{
	return (short)((table_width - (lanes - 1) * TALL_LANE_GAP) / lanes);
}

/* a table's lanes (its <lane>s, in order): each its panel (a team's, by
its tone), its title at its top's left and its detail at its right; and
the panel across them all, shown while a lane's label has no value */
static void tall_build_lanes(struct screen_tall *tall, struct menu_screen const *file, long table_index)
{
	boolean touch = ui_widget_port_touch_menus() != 0;
	short table_width = touch ? TOUCH_TABLE_WIDTH : TALL_TABLE_WIDTH;
	short lanes = tall->lanes, lane_width = tall_lane_width(table_width, lanes);
	short top = tall_lanes_top(tall), bottom = tall_rows_bottom(tall);
	short grow = (short)(TALL_TABLE_GROW / lanes);
	long index, lane = 0;

	tall->lane_span = tall_add(tall, tall->owner, tall_tag("lane"), TALL_TABLE_X, top, -106, TALL_TABLE_GROW,
		table_width, (short)(bottom - top));
	tall_box_picture(tall, tall->lane_span, "main_menu/parts/panel_%dx%d", table_width, (short)(bottom - top));
	visible_set_safe(tall->lane_span, FALSE);
	for (index = 0; index < file->block_count && lane < lanes; index++)
	{
		struct menu_screen_block const *block = &file->blocks[index];

		if (block->kind == MENU_SCREEN_LANE && block->parent == table_index)
			tall->lane_blocks[lane++] = block;
	}
	for (lane = 0; lane < lanes; lane++)
	{
		short x = (short)(TALL_TABLE_X + lane * (lane_width + TALL_LANE_GAP)), move = (short)(-106 + lane * grow);

		tall->lane_panels[lane] = tall_add(tall, tall->owner, tall_tag("lane"), x, top, move, grow, lane_width,
			(short)(bottom - top));
		tall_box_picture(tall, tall->lane_panels[lane], "main_menu/parts/team_panel_%dx%d", lane_width,
			(short)(bottom - top));
		tall->lane_titles[lane] = tall_add(tall, tall->owner, tall_tag("lane_title"), (short)(x + TALL_LANE_TITLE_X),
			(short)(top + TALL_LANE_TITLE_Y), move, 0, 0, 0);
		tall->lane_details[lane] = tall_add(tall, tall->owner, tall_tag("lane_detail"),
			(short)(x + lane_width - TALL_LANE_TITLE_X - TALL_LANE_DETAIL_WIDTH), (short)(top + TALL_LANE_DETAIL_Y),
			(short)(move + grow), 0, TALL_LANE_DETAIL_WIDTH, 0);
	}
}

/* the table: its columns' titles (the computer's), the line under them, its
rows (as many as fit over the panel's foot), each its cells, its words for
no rows and its button */
/* a row not enabled's words' color on its plate (0xRRGGBBAA): each of its
red, green and blue two thirds of the way to the color under the plate,
its alpha kept */
static unsigned long tall_plate_dimmed(unsigned long rgba)
{
	unsigned long dimmed = rgba & 0xFFUL;
	int shift;

	for (shift = 8; shift <= 24; shift += 8)
		dimmed |= ((((rgba >> shift) & 0xFFUL) + 2 * ((TALL_PLATE_SEEN >> (shift - 8)) & 0xFFUL)) / 3) << shift;
	return dimmed;
}

/* a plate's look as it is drawn: FALSE, none (a row not focused in a table
of rest="none", its words alone); else its fill, and its ring's edge (the
focused one's ringed, the others' none) */
static boolean tall_plate_look(short rest, boolean focused, unsigned long *fill, real *edge)
{
	if (!focused && rest == MENU_SCREEN_REST_NONE)
		return FALSE;
	*fill = focused ? TALL_PLATE_FOCUSED : TALL_PLATE_FILL;
	*edge = focused ? TALL_PLATE_EDGE : 0.0f;
	return TRUE;
}

/* a plate's box as it is drawn: grown by its ring's edge on every side
(the focused plate's, TALL_PLATE_EDGE: Custom Edition's focused tab stands
out of the rows, 28 units tall on rows of 24); a plate of no ring (edge 0)
its row's own */
static void tall_plate_grow(real edge, real *x0, real *y0, real *x1, real *y1)
{
	*x0 -= edge;
	*y0 -= edge;
	*x1 += edge;
	*y1 += edge;
}

/* where a table of plates' rows start: from where the titles would be
(titles_top), or, rest="none" under folders, TALL_FOLDER_ROWS_GAP under the
folders' line (the strip from tabs_top) */
static short tall_plate_rows_top(short rest, boolean folders, short titles_top, short tabs_top)
{
	if (rest == MENU_SCREEN_REST_NONE && folders)
		return (short)(tabs_top + (TALL_TAB_HEIGHT + TALL_FOLDER_HEIGHT + 1) / 2 + TALL_FOLDER_ROWS_GAP);
	return titles_top;
}

/* a table of plates' cell's words' color as Custom Edition's lists have
them in a table of rest="none": a strong cell's blue on a row at rest
(frame 0), light grey (TALL_CONTROL_WORDS) on the focused or the chosen;
else the cell's own color (0 none) or a strong cell's white */
static unsigned long tall_plate_words(short rest, boolean strong, short frame, unsigned long color)
{
	if (color)
		return color;
	if (!strong)
		return 0;
	if (rest == MENU_SCREEN_REST_NONE)
		return frame == 0 ? TALL_CONTROL_WORDS_BLUE : TALL_CONTROL_WORDS;
	return 0xFFFFFFFFUL;
}

/* a table of plates' heading's color: Custom Edition's blue in a table of
rest="none", else dimmer than the rows under it */
static unsigned long tall_plate_heading(short rest)
{
	return rest == MENU_SCREEN_REST_NONE ? TALL_CONTROL_WORDS_BLUE : TALL_HEADING_COLOR;
}

/* whether a plate has the menus' plasma over its fill (fill="plasma"): a
table's focused row's alone, its resting rows' flat; a panel's (focused TRUE) */
static boolean tall_plate_plasma(short fill, boolean focused)
{
	return focused && fill == MENU_SCREEN_FILL_PLASMA;
}

/* a row's pin mark as it is drawn: 0 none, 1 hollow (unpinned, while its
row is focused), 2 filled (pinned) */
static short tall_plate_pin_mark(short pin, int focused)
{
	if (pin == 2)
		return 2;
	return (short)(pin == 1 && focused ? 1 : 0);
}

/* a list pop-up's width: the value that opened it (anchor, 0 none), its
columns or its least, the widest */
static short tall_list_width(short anchor, short columns)
{
	short width = (short)(anchor > columns ? anchor : columns);

	return (short)(width > TALL_LIST_LEAST ? width : TALL_LIST_LEAST);
}

/* a pop-up's table's place in the middle of the screen: as wide as its
columns or its least, as many rows as it lists up to its most (one at
least), its bar's room under them where it has one */
static void tall_list_place(short columns, short listed, int bar, short *x, short *width, short *top,
	short *rows_height)
{
	short fit = (short)(listed < 1 ? 1 : listed > TALL_LIST_MOST ? TALL_LIST_MOST : listed);
	short whole;

	*width = (short)(columns > TALL_LIST_LEAST ? columns : TALL_LIST_LEAST);
	*rows_height = (short)(fit * TALL_PLATE_STEP - (TALL_PLATE_STEP - TALL_ROW_HEIGHT));
	whole = (short)(*rows_height + (bar ? TALL_LIST_BAR_GAP + PROMPT_TOP + TALL_PROMPT_HEIGHT : 0));
	*x = (short)(320 - *width / 2);
	*top = (short)(240 - whole / 2);
}

static void tall_build_table(struct screen_tall *tall, struct menu_screen const *file, long table_index)
{
	boolean touch = ui_widget_port_touch_menus() != 0;
	long index, column_index;
	short x = TALL_CELLS_X, move = 0;
	boolean first = TRUE;
	short table_width = touch ? TOUCH_TABLE_WIDTH : TALL_TABLE_WIDTH;

	tall->table = &file->blocks[table_index];
	/* (a table of plates': its cells from in its plates' left, with no
	titles, its labels past a pin mark's room where it has a pin
	(tall_row_in); a touchscreen's are the stock rows) */
	tall->plates = !touch && tall->table->style != MENU_SCREEN_STYLE_STOCK && tall->table->lanes < 2;
	tall->listing = tall->plates && tall->table->style == MENU_SCREEN_STYLE_LIST;
	if (tall->plates)
		x = TALL_PLATE_CELLS_X;
	/* (a table of lanes': its columns from its rows' left (in from its
	rounded end), with no titles) */
	if (tall->table->lanes > 1)
		x = TALL_LANE_ROW_INSET;
	for (index = 0; index < NUMBEROF(screen_source_names); index++)
	{
		if (tall->table->source && !strcmp(tall->table->source, screen_source_names[index]))
			tall->source = screen_sources[index];
	}
	/* (the columns' places: one after another, each moved by the growth of
	those before it; a column whose if has no value takes none) */
	for (index = 0; index < file->block_count && tall->column_count < TALL_MAXIMUM_COLUMNS; index++)
	{
		struct menu_screen_block const *block = &file->blocks[index];
		struct screen_column *column;
		short words;

		if (block->kind != MENU_SCREEN_COLUMN || block->parent != table_index || !tall_shown(tall, block))
			continue;
		column = &tall->columns[tall->column_count++];
		memset(column, 0, sizeof(*column));
		if (!first)
			x = (short)(x + block->gap);
		first = FALSE;
		column->block = block;
		column->search = NONE;
		column->arrows = block->arrows ? screen_picture_tag(block->arrows) : NONE;
		column->x = x;
		column->width = block->width;
		column->move = move;
		column->grow = block->grow;
		words = (short)(tall_small_width(block->label) + tall_small_width(block->label) % 2);
		if (block->right)
		{
			column->title_width = (short)MAX(block->width, words + TALL_TITLE_RIGHT_ROOM);
			column->title_x = (short)(x + block->width - column->title_width);
		}
		else
		{
			column->title_width = words;
			column->title_x = x;
		}
		x = (short)(x + block->width);
		move = (short)(move + block->grow);
	}
	/* (the titles, a searched column's with room for its glass) */
	if (!touch && tall->table->lanes < 2 && !tall->plates)
	{
		tall->titles = tall_add(tall, tall->body, tall_tag("titles"), 0, (short)(TALL_TITLES_Y + tall->drop), 0, 0, 0,
			0);
		for (column_index = 0; column_index < tall->column_count; column_index++)
		{
			struct screen_column *column = &tall->columns[column_index];
			struct menu_screen_block const *block = column->block;
			long child;
			boolean searched = FALSE;
			char label[MENU_SCREEN_MAXIMUM_TEXT];

			for (child = 0; child < file->block_count; child++)
				searched |= file->blocks[child].kind == MENU_SCREEN_SEARCH && file->blocks[child].parent ==
					column->block - file->blocks && menu_screen_when(file->blocks[child].when);
			if (searched)
				column->title_width = (short)(column->title_width + TALL_TITLE_ROOM);
			if (block->title_width)
			{
				column->title_width = block->title_width;
				if (block->right)
					column->title_x = (short)(column->x + block->width - column->title_width);
			}
			if (!block->label || !block->label[0])
				continue;
			column->title = tall_add(tall, tall->titles, tall_tag(block->right ? "title_right" : "title"),
				(short)(TALL_TABLE_X + column->title_x), (short)(TALL_TITLES_Y + tall->drop),
				(short)(-106 + column->move), searched || block->right ? 0 : column->grow, column->title_width, 0);
			tall_text(tall, block->label, label, sizeof(label));
			tall_text_set(column->title, label);
			if (block->sort)
				tall_target(tall, column->title, _target_title, (short)column_index, block->sort);
			column->arrow_up = tall_add(tall, column->title, tall_tag("sort_up"), (short)(TALL_TABLE_X + column->title_x),
				(short)(TALL_TITLES_Y + tall->drop), (short)(-106 + column->move), 0, 0, 0);
			column->arrow_down = tall_add(tall, column->title, tall_tag("sort_down"),
				(short)(TALL_TABLE_X + column->title_x), (short)(TALL_TITLES_Y + tall->drop), (short)(-106 + column->move),
				0, 0, 0);
			for (child = 0; child < file->block_count; child++)
			{
				if (file->blocks[child].kind == MENU_SCREEN_SEARCH && file->blocks[child].parent ==
					column->block - file->blocks)
				{
					tall_build_search(tall, file, &file->blocks[child], column);
				}
			}
		}
		/* (titles that sort nothing and hold no search: words alone, which
		the focus passes over) */
		if (tall->titles)
		{
			boolean takes = tall->search_count > 0;

			for (column_index = 0; column_index < tall->column_count; column_index++)
				takes |= tall->columns[column_index].title && tall->columns[column_index].block->sort;
			tall->titles->disabled = !takes;
		}
		tall->line = tall_add(tall, tall->owner, tall_tag("table_line"), TALL_TABLE_X, (short)(TALL_LINE_Y + tall->drop), -106,
			TALL_TABLE_GROW, TALL_TABLE_WIDTH, 0);
		tall_box_picture(tall, tall->line, "main_menu/parts/line_%d", TALL_TABLE_WIDTH, 0);
	}
	/* (the rows: a table of lanes', each lane's under its title, as many
	as fit over its foot) */
	tall->lanes = (short)MAX(1, MIN(tall->table->lanes, TALL_MAXIMUM_LANES));
	if (tall->lanes > 1)
		tall_build_lanes(tall, file, table_index);
	tall->rows_y = touch ? TOUCH_ROWS_Y : (short)(TALL_ROWS_Y + tall->drop);
	tall->row_height = touch ? TOUCH_TAP : TALL_ROW_HEIGHT;
	tall->row_step = touch ? TOUCH_ROW_STEP : TALL_ROW_HEIGHT;
	tall->row_count = (short)MIN(TALL_MAXIMUM_ROWS, (tall_rows_bottom(tall) - tall->rows_y +
		tall->row_step - tall->row_height) / tall->row_step);
	if (tall->lanes > 1)
	{
		tall->rows_y = (short)(tall_lanes_top(tall) + TALL_LANE_ROWS_TOP);
		tall->row_height = TALL_LANE_ROW_HEIGHT;
		tall->row_step = TALL_LANE_ROW_STEP;
		tall->lane_rows = (short)MIN(TALL_MAXIMUM_ROWS / tall->lanes, (tall_rows_bottom(tall) -
			tall->rows_y + tall->row_step - tall->row_height) / tall->row_step);
		tall->row_count = (short)(tall->lane_rows * tall->lanes);
	}
	/* (plates from where the titles would be, a step apart) */
	if (tall->plates)
	{
		tall->rows_y = tall_plate_rows_top(tall->table->rest, tall->folders, (short)(TALL_TITLES_Y + tall->drop),
			(short)(TALL_TABS_Y + tall->drop));
		tall->row_step = TALL_PLATE_STEP;
		tall->row_count = (short)MIN(TALL_MAXIMUM_ROWS, (tall_rows_bottom(tall) - tall->rows_y +
			tall->row_step - tall->row_height) / tall->row_step);
	}
	/* (a table of scroll="pixel" whose source steps its rows: a slot more
	than fit, partly in view at the foot as the rows scroll) */
	tall->scrolls = tall->plates && !tall->listing && tall->table->scroll == MENU_SCREEN_SCROLL_PIXEL &&
		tall->source && tall->source->step;
	tall->shift = 0;
	tall->frame_at = 0;
	tall->thumb_held = FALSE;
	tall->thumb_wide = 0.0f;
	tall->auto_on = FALSE;
	tall->drag_index = NONE;
	tall->drag_was_held = FALSE;
	if (tall->scrolls)
		tall->row_count = (short)MIN(TALL_MAXIMUM_ROWS, tall->row_count + 1);
	/* (a pop-up's: its most rows, in the middle; tall_list_frame moves them
	and its bar by how many it lists) */
	if (tall->listing)
	{
		short columns = (short)(tall->column_count ? tall->columns[tall->column_count - 1].x +
			tall->columns[tall->column_count - 1].width + TALL_PLATE_CELLS_X : 0);

		tall_list_place(tall_list_width(menu_table_list_anchor, columns), TALL_LIST_MOST, FALSE, &tall->list_x,
			&tall->list_width, &tall->list_top, &tall->list_rows_height);
		tall->rows_y = tall->list_top;
		tall->row_count = (short)MIN(TALL_MAXIMUM_ROWS, TALL_LIST_MOST);
		tall->list_bar_y = (short)(tall->list_top + tall->list_rows_height + TALL_LIST_BAR_GAP);
	}
	for (index = 0; index < tall->row_count; index++)
	{
		struct screen_row_widgets *row = &tall->rows[index];
		short lane = (short)(tall->lanes > 1 ? index / tall->lane_rows : 0);
		short y = (short)(tall->rows_y + (tall->lanes > 1 ? index % tall->lane_rows : index) * tall->row_step);
		short row_x = TALL_TABLE_X, row_width = table_width, row_move = -106, row_grow = TALL_TABLE_GROW;
		boolean laned = tall->lanes > 1;

		memset(row, 0, sizeof(*row));
		row->lane = lane;
		if (laned)
		{
			short lane_width = tall_lane_width(table_width, tall->lanes);

			row_x = (short)(TALL_TABLE_X + lane * (lane_width + TALL_LANE_GAP) + TALL_LANE_ROW_INSET);
			row_width = (short)(lane_width - 2 * TALL_LANE_ROW_INSET);
			row_grow = (short)(TALL_TABLE_GROW / tall->lanes);
			row_move = (short)(-106 + lane * row_grow);
		}
		else if (tall->listing)
		{
			row_x = tall->list_x;
			row_width = tall->list_width;
			row_move = 0;
			row_grow = 0;
		}
		/* (a table of plates' rows no picture: the focused one's plate is its
		focus, run into the panel with join="panel", tall_join) */
		row->row = tall_add(tall, tall->body, tall_tag(tall_row_widget(laned, touch, tall->plates,
			tall_table_steps(tall))), row_x, y, row_move, row_grow, row_width, laned ? tall->row_height : 0);
		if (!row->row)
			break;
		/* (a plate no picture: tall_plate_draw) */
		if (!tall->plates)
			tall_box_picture(tall, row->row, laned ? "main_menu/parts/lane_row_%dx%d" : touch ?
				"main_menu/parts/touch_row_%dx%d" : "main_menu/parts/row_%dx%d", row_width, tall->row_height);
		tall_target(tall, row->row, _target_row, (short)index, tall->table->action);
		row->row->visible = FALSE;
		for (column_index = 0; column_index < tall->column_count; column_index++)
		{
			struct screen_column const *column = &tall->columns[column_index];
			struct menu_screen_block const *block = column->block;
			short cx = (short)(TALL_TABLE_X + column->x), cy = y, cw = column->width;
			short cmove = (short)(-106 + column->move), cgrow = column->grow;
			short icon_y = TALL_CELL_ICON_Y;
			boolean large = FALSE;

			if (laned)
			{
				/* (in its lane's row, from the row's left: its columns' moves
				and growth the lane's; on a touchscreen, its touch place's x,
				width, move and growth, where it has one) */
				cx = (short)(row_x + column->x);
				cy = (short)(y + TALL_LANE_CELL_Y);
				cmove = (short)(row_move + column->move);
				icon_y = (short)(-TALL_LANE_CELL_Y + (tall->row_height - TALL_LANE_DOT) / 2);
				if (touch && block->touch_width)
				{
					cx = (short)(row_x + block->touch_x);
					cw = block->touch_width;
					cmove = (short)(row_move + block->touch_move);
					cgrow = block->touch_grow;
				}
			}
			else if (touch)
			{
				if (!block->touch_width)
					continue;
				cx = (short)(TALL_TABLE_X + block->touch_x);
				cy = (short)(y + block->touch_y);
				cw = block->touch_width;
				cmove = (short)(-106 + block->touch_move);
				cgrow = block->touch_grow;
				icon_y = 0;
				large = block->touch_y < 20 && block->cell != MENU_SCREEN_CELL_STAR;
			}
			else if (tall->listing)
			{
				/* (a pop-up's: from its row's left, which stays in the middle) */
				cx = (short)(row_x + column->x);
				cmove = 0;
				cgrow = 0;
			}
			switch (block->cell)
			{
			case MENU_SCREEN_CELL_STAR:
				row->picture[column_index] = tall_add(tall, row->row, tall_tag("cell_star"), cx, (short)(cy + icon_y),
					cmove, 0, 0, 0);
				break;
			case MENU_SCREEN_CELL_DOT:
				row->picture[column_index] = tall_add(tall, row->row, tall_tag("cell_dot"), cx, (short)(cy + icon_y),
					cmove, 0, 0, 0);
				break;
			case MENU_SCREEN_CELL_SWATCH:
				row->picture[column_index] = tall_add(tall, row->row, tall_tag("cell_swatch"), cx,
					(short)(cy + icon_y), cmove, 0, 0, 0);
				break;
			case MENU_SCREEN_CELL_SYMBOL:
				/* (its words, the legend, inside its cap: tall_symbol_draw) */
				row->text[column_index] = tall_add(tall, row->row, tall_tag("cell"), (short)(cx + TALL_SYMBOL_INSET),
					cy, cmove, 0, (short)MAX(cw - 2 * TALL_SYMBOL_INSET, 8), 0);
				break;
			case MENU_SCREEN_CELL_PING:
				row->picture[column_index] = tall_add(tall, row->row, tall_tag("cell_bars"), cx,
					(short)(cy + icon_y - (touch && !laned ? 1 : 0)), cmove, 0, 0, 0);
				row->text[column_index] = tall_add(tall, row->row, tall_tag(touch && !laned ? "touch_cell_right" :
					"cell_right"), cx, cy, cmove, cgrow, cw, 0);
				break;
			default:
				row->text[column_index] = tall_add(tall, row->row, tall_tag(touch && !laned ? (large ? (block->right ?
					"touch_cell_large_right" : "touch_cell_large") : (block->right ? "touch_cell_right" : "touch_cell")) :
					block->right ? "cell_right" : "cell"), cx, cy, cmove, cgrow, cw, 0);
				row->badge[column_index] = tall_add(tall, row->row, tall_tag(tall->table->badge ==
					MENU_SCREEN_BADGE_CAPSULE ? "cell_badge_capsule" : "cell_badge"), cx,
					(short)(cy + (touch && !laned ? 2 : icon_y)), cmove, 0, 0, 0);
				row->lock[column_index] = tall_add(tall, row->row, tall_tag("cell_lock"), cx,
					(short)(cy + (touch && !laned ? 2 : icon_y)), cmove, 0, 0, 0);
				/* (a control cell's: its words as a column of words' are, its
				choices' words over its place, placed each frame) */
				if (block->cell == MENU_SCREEN_CELL_CONTROL)
				{
					short choice;

					for (choice = 0; choice < MENU_TABLE_CHOICES; choice++)
					{
						row->choice[column_index][choice] = tall_add(tall, row->row, tall_tag(touch && !laned &&
							large ? "touch_cell_large_centred" : "cell_centred"), cx, cy, cmove, 0, cw, 0);
						visible_set_safe(row->choice[column_index][choice], FALSE);
					}
					row->control_x[column_index] = cx;
					row->control_move[column_index] = cmove;
					row->control_width[column_index] = cw;
					row->control_grow[column_index] = cgrow;
					row->control_line[column_index] = (short)(touch && !laned ? (large ? 20 : 16) : 24);
				}
				break;
			}
		}
		/* (a heading's words, across the row from the first column of
		words; a table of lanes has none) */
		if (laned)
			continue;
		{
			short from = 0, to = table_width;

			for (column_index = 0; column_index < tall->column_count; column_index++)
			{
				if (tall->columns[column_index].block->cell != MENU_SCREEN_CELL_STAR)
				{
					from = touch ? tall->columns[column_index].block->touch_x : tall->columns[column_index].x;
					break;
				}
			}
			if (tall->column_count && !touch)
				to = (short)(tall->columns[tall->column_count - 1].x + tall->columns[tall->column_count - 1].width);
			row->heading = touch ?
				tall_add(tall, row->row, tall_tag("touch_cell_large"), (short)(TALL_TABLE_X + from),
					(short)(y + TOUCH_ROW_HEADING_Y), -106, TALL_TABLE_GROW, (short)(table_width - 2 * from), 0) :
				tall_add(tall, row->row, tall_tag("cell"), (short)((tall->listing ? row_x : TALL_TABLE_X) + from), y,
					(short)(tall->listing ? 0 : -106), (short)(tall->listing ? 0 : TALL_TABLE_GROW), (short)(to - from), 0);
			if (row->heading)
				row->heading->visible = FALSE;
		}
	}
	/* (its words for none, its button under them) */
	tall->empty = tall_add(tall, tall->owner, tall_tag("table_empty"), TALL_TABLE_X + TALL_EMPTY_INSET,
		touch ? TOUCH_EMPTY_Y : TALL_EMPTY_Y, -106, TALL_TABLE_GROW, (short)(table_width - 2 * TALL_EMPTY_INSET),
		TALL_EMPTY_HEIGHT);
	if (tall->empty)
		tall->empty->visible = FALSE;
	/* (a pop-up's: in its box, where its first row would be) */
	if (tall->empty && tall->listing)
	{
		struct screen_box *box = tall_box_of(tall, tall->empty);

		box->x = tall->list_x;
		box->y = tall->list_top;
		box->dx = 0;
		box->dw = 0;
		box->width = tall->list_width;
		box->height = TALL_ROW_HEIGHT;
	}
}

/* the table's button (under its words for none: CLEAR SEARCH), in a bar of
its own in the body */
static void tall_build_table_button(struct screen_tall *tall, struct menu_screen const *file, long table_index)
{
	boolean touch = ui_widget_port_touch_menus() != 0;
	short table_width = touch ? TOUCH_TABLE_WIDTH : TALL_TABLE_WIDTH;
	long index;

	for (index = 0; index < file->block_count; index++)
	{
		struct menu_screen_block const *button = &file->blocks[index];
		short width = touch ? TOUCH_TABLE_BUTTON_WIDTH : TALL_TABLE_BUTTON_WIDTH;
		short y = touch ? TOUCH_TABLE_BUTTON_Y : TALL_TABLE_BUTTON_Y;
		short x = (short)(TALL_TABLE_X + (table_width - width) / 2);
		char label[MENU_SCREEN_MAXIMUM_TEXT];
		char text[MENU_SCREEN_MAXIMUM_TEXT];

		if (button->kind != MENU_SCREEN_BUTTON || button->parent != table_index || !menu_screen_when(button->when))
			continue;
		tall->table_bar = tall_add(tall, tall->body, tall_tag("bar"), 0, y, 0, 0, 0, touch ? TOUCH_TAP : 0);
		tall->table_button.widget = tall_add(tall, tall->table_bar, tall_tag(touch ? "touch_button_do" : "table_button"),
			x, y, (short)(-106 + TALL_TABLE_GROW / 2), 0, width, 0);
		tall->table_button.block = button;
		snprintf(tall->table_button.key, sizeof(tall->table_button.key), "%s", button->key);
		tall_box_picture(tall, tall->table_button.widget, touch ? "main_menu/parts/touch_button_%dx%d" :
			"main_menu/parts/item_%dx%d", width, touch ? TOUCH_TAP : TALL_PROMPT_HEIGHT);
		tall_text(tall, button->label, label, sizeof(label));
		snprintf(text, sizeof(text), touch ? "%s%s" : "%s %s", touch ? "" : tall_key_picture(button->key), label);
		tall_text_set(tall->table_button.widget, text);
		if (button->action)
			tall_target(tall, tall->table_button.widget, _target_button, NONE, button->action);
		if (tall->table_bar)
		{
			tall->table_bar->visible = FALSE;
			tall->table_bar->focused_child = tall->table_button.widget;
		}
		break;
	}
}

/* a panel: its picture beside the table, its lines from its top, its
buttons at its foot. A screen's panels are in one place, each its own
lines, the first whose if has a value shown (tall_panel_frame) */
static void tall_build_panel(struct screen_tall *tall, struct screen_open *open, struct menu_screen const *file,
	long panel_index)
{
	boolean touch = ui_widget_port_touch_menus() != 0;
	short left = touch ? TOUCH_PANEL_X : TALL_PANEL_X;
	short top = touch ? TOUCH_ROWS_Y : (short)(TALL_PANEL_Y + tall->drop);
	short width = touch ? TOUCH_PANEL_WIDTH : TALL_PANEL_WIDTH;
	short height = touch ? TOUCH_PANEL_HEIGHT : (short)(TALL_PANEL_HEIGHT - tall->drop - tall->lift);
	short inner_x, inner_width = (short)(width - 2 * TALL_PANEL_INSET);
	short y, previous = NONE;
	short button_height = touch ? TOUCH_TAP : TALL_PROMPT_HEIGHT, buttons = 0;
	struct screen_panel *made_panel;
	struct widget_instance *panel;
	long index;

	if (tall->panel_count >= TALL_MAXIMUM_PANELS)
		return;
	made_panel = &tall->panels[tall->panel_count];
	memset(made_panel, 0, sizeof(*made_panel));
	/* (beside a table of lanes on a touchscreen, from the lanes' top, which
	have no chips over them) */
	if (touch && tall->lanes > 1)
	{
		height = (short)(height + top - tall_lanes_base(tall));
		top = tall_lanes_base(tall);
	}
	inner_x = (short)(left + TALL_PANEL_INSET);
	y = top;
	for (index = 0; index < file->block_count; index++)
		buttons += file->blocks[index].kind == MENU_SCREEN_BUTTON && file->blocks[index].parent == panel_index &&
			menu_screen_when(file->blocks[index].when);
	buttons = (short)MIN(buttons, TALL_MAXIMUM_PANEL_BUTTONS);
	made_panel->block = &file->blocks[panel_index];
	panel = tall_add(tall, tall->owner, tall_tag(tall_panel_widget(made_panel->block->style == MENU_SCREEN_STYLE_PLATE)),
		left, top, TALL_PANEL_MOVE, TALL_PANEL_GROW, width, height);
	/* (of style="plate", no picture: its shape drawn, tall_plate_draw) */
	if (made_panel->block->style != MENU_SCREEN_STYLE_PLATE)
		tall_box_picture(tall, panel, "main_menu/parts/panel_%dx%d", width, height);
	made_panel->widget = panel;
	visible_set_safe(panel, FALSE);
	if (!tall->panel_widget)
		tall->panel_widget = panel;
	tall->panel_count++;
	/* (its <art>, over its plate, behind its lines) */
	if (panel)
		screen_art_add(open, panel, file, panel_index);
	for (index = 0; panel && index < file->block_count; index++)
	{
		struct menu_screen_block const *block = &file->blocks[index];
		struct screen_line *line;
		short gap = 0;

		if (block->parent != panel_index || !menu_screen_when(block->when) || block->kind == MENU_SCREEN_ART)
			continue;
		if (block->kind == MENU_SCREEN_BUTTON)
		{
			/* (its buttons one over another up from its foot, the last at
			the foot: the panel's action, filled with its key while it is
			not other than what A on the table's rows does (the browser's
			JOIN GAME); else (the lobby's START GAME, whose rows' A opens a
			player's card), and those over it, outlined, filled only while it
			has the focus, so that one thing looks focused) */
			long made = made_panel->button_count;
			boolean last = made == buttons - 1;
			char const *rows_action = NULL;
			long table;

			for (table = 0; table < file->block_count; table++)
			{
				if (file->blocks[table].kind == MENU_SCREEN_TABLE && menu_screen_when(file->blocks[table].when))
					rows_action = file->blocks[table].action;
			}
			last = last && !(rows_action && block->action && strcmp(rows_action, block->action));
			short button_y = (short)(top + height - TALL_PANEL_BUTTON_FOOT - (buttons - made) * button_height -
				(buttons - made - 1) * PANEL_BUTTON_GAP);
			struct screen_prompt *button = &made_panel->buttons[made];
			char label[MENU_SCREEN_MAXIMUM_TEXT];
			char text[MENU_SCREEN_MAXIMUM_TEXT];

			if (made >= buttons)
				continue;
			made_panel->bars[made] = tall_add(tall, tall->body, tall_tag("bar"), 0, button_y, 0, 0, 0, button_height);
			button->widget = tall_add(tall, made_panel->bars[made], tall_tag(touch ? "touch_button_large" : last ?
				"panel_button" : "panel_button_outline"), inner_x, button_y, TALL_PANEL_MOVE, TALL_PANEL_GROW,
				inner_width, 0);
			tall_box_picture(tall, button->widget, touch ? "main_menu/parts/touch_button_%dx%d" : last ?
				"main_menu/parts/button_%dx%d" : "main_menu/parts/outline_%dx%d", inner_width, button_height);
			button->block = block;
			button->filled = last;
			snprintf(button->key, sizeof(button->key), "%s", block->key);
			tall_text(tall, block->label, label, sizeof(label));
			/* (an outlined one its words alone) */
			snprintf(text, sizeof(text), touch || !last ? "%s%s" : "%s %s", touch || !last ? "" :
				tall_key_picture(block->key), label);
			tall_text_set(button->widget, text);
			if (block->action)
				tall_target(tall, button->widget, _target_button, NONE, block->action);
			if (made_panel->bars[made])
			{
				made_panel->bars[made]->visible = FALSE;
				made_panel->bars[made]->focused_child = button->widget;
			}
			made_panel->button_count++;
			continue;
		}
		if (tall->line_count >= TALL_MAXIMUM_LINES)
			break;
		/* (a choice: a row of its own in the body (the focus steps to it),
		its label at its left, its value between its arrows) */
		if (block->kind == MENU_SCREEN_CHOICE)
		{
			short choice_height = touch ? TOUCH_PANEL_CHOICE_HEIGHT : PANEL_CHOICE_HEIGHT;
			short value_x = (short)(inner_x + PANEL_CHOICE_VALUE_X), value_width = (short)(inner_width - PANEL_CHOICE_VALUE_X);
			char label[MENU_SCREEN_MAXIMUM_TEXT];

			y = (short)(y + (previous == NONE ? (touch ? TOUCH_PANEL_FIRST_GAP : PANEL_FIRST_GAP) : PANEL_CHOICE_GAP));
			line = &tall->lines[tall->line_count++];
			memset(line, 0, sizeof(*line));
			line->block = block;
			line->panel = (short)(tall->panel_count - 1);
			line->spartan = NONE;
			line->y = y;
			line->room = choice_height;
			line->width = inner_width;
			line->grow = TALL_PANEL_GROW;
			line->widget = tall_add(tall, tall->body, tall_tag("choice"), inner_x, y, TALL_PANEL_MOVE, TALL_PANEL_GROW,
				inner_width, choice_height);
			tall_box_picture(tall, line->widget, "main_menu/parts/item_%dx%d", inner_width, choice_height);
			line->label = tall_add(tall, line->widget, tall_tag("choice_label"), (short)(inner_x + PANEL_CHOICE_LABEL_X),
				(short)(y + (choice_height - 16) / 2), TALL_PANEL_MOVE, 0, PANEL_CHOICE_LABEL_WIDTH, 0);
			tall_text(tall, block->label, label, sizeof(label));
			tall_text_set(line->label, label);
			line->arrows[0] = tall_add(tall, line->widget, tall_tag("choice_left"), value_x,
				(short)(y + (choice_height - 12) / 2), TALL_PANEL_MOVE, 0, 0, 0);
			line->value = tall_add(tall, line->widget, tall_tag("choice_value"), value_x, (short)(y + (choice_height - 16) / 2),
				TALL_PANEL_MOVE, TALL_PANEL_GROW, value_width, 0);
			line->arrows[1] = tall_add(tall, line->widget, tall_tag("choice_right"),
				(short)(value_x + value_width - PANEL_CHOICE_ARROW - 4), (short)(y + (choice_height - 12) / 2),
				(short)(TALL_PANEL_MOVE + TALL_PANEL_GROW), 0, 0, 0);
			visible_set_safe(line->widget, FALSE);
			if (line->widget)
				line->widget->disabled = TRUE;
			tall_target(tall, line->widget, _target_choice, (short)(tall->line_count - 1), block->right_action);
			y = (short)(y + choice_height);
			previous = MENU_SCREEN_CHOICE;
			continue;
		}
		/* (the Spartan: a line as tall as it, the original picture in its
		place, centred each frame (tall_panel_frame); a picture: a line as tall
		as its height at most, as wide as its shape, centred too) */
		if (block->kind == MENU_SCREEN_SPARTAN || block->kind == MENU_SCREEN_PICTURE)
		{
			boolean spartan = block->kind == MENU_SCREEN_SPARTAN;
			short line_height = (short)(touch ? block->touch_box_height : block->box_height);
			short line_width = (short)(line_height * (spartan ? SCREEN_SPARTAN_PICTURE_WIDTH : PANEL_PICTURE_WIDTH) /
				(spartan ? SCREEN_SPARTAN_PICTURE_HEIGHT : PANEL_PICTURE_HEIGHT));

			y = (short)(y + (previous == NONE ? (touch ? TOUCH_PANEL_FIRST_GAP : PANEL_FIRST_GAP) :
				spartan ? PANEL_SPARTAN_GAP : 0));
			line = &tall->lines[tall->line_count++];
			memset(line, 0, sizeof(*line));
			line->block = block;
			line->panel = (short)(tall->panel_count - 1);
			line->spartan = NONE;
			line->y = y;
			line->most = line_height;
			line->width = line_width;
			line->widget = tall_add(tall, tall->owner, spartan ? screens.spartan_tag : tall_tag("picture"),
				(short)(left + (width - line_width) / 2), y, TALL_PANEL_MOVE, 0, line_width, line_height);
			if (spartan)
			{
				/* (its feet drawn about a 25th of its height under its line's
				foot: the line after it that much lower) */
				line->room = (short)(line_height + line_height / PANEL_SPARTAN_FEET + PANEL_SPARTAN_GAP);
				if (screen_spartan_add(open, block, line->widget))
					line->spartan = open->spartan_count - 1;
			}
			else
			{
				struct screen_box *box = tall_box_of(tall, line->widget);

				line->room = (short)(line_height + PANEL_PICTURE_GAP);
				/* (a kept checkpoint's screenshot: the menus' bitmap whose
				texture checkpoint_menu.inc makes it) */
				if (box)
					box->picture = tag_loaded(BITMAP_GROUP_TAG, !strcmp(block->picture, "missions") ?
						"ui\\shell\\bitmaps\\sp_levels" : !strcmp(block->picture, "checkpoint") ?
						"pc\\screens\\checkpoint_shot" : !strcmp(block->picture, "gametypes") ?
						"ui\\shell\\bitmaps\\game_type_grafix" : "ui\\shell\\bitmaps\\mp_map_grafix");
			}
			visible_set_safe(line->widget, FALSE);
			y = (short)(y + line->room);
			previous = (short)block->kind;
			continue;
		}
		/* (the gap before it, by what is before it) */
		if (previous == NONE)
			gap = touch ? TOUCH_PANEL_FIRST_GAP : PANEL_FIRST_GAP;
		else if (block->kind == MENU_SCREEN_PILLS)
			gap = previous == MENU_SCREEN_PANEL_TEXT ? (touch ? TOUCH_PANEL_PILLS_GAP : PANEL_PILLS_GAP) : 0;
		else if (block->kind == MENU_SCREEN_PAIR)
			gap = previous == MENU_SCREEN_PILLS ? PANEL_PAIR_GAP : 0;
		else if (previous == MENU_SCREEN_PAIR)
			gap = PANEL_AFTER_PAIR_GAP;
		y = (short)(y + gap);
		if (block->kind == MENU_SCREEN_PILLS)
		{
			long pill_index;
			short x = 0, row = 0;
			boolean row_first = TRUE;

			for (pill_index = 0; pill_index < file->block_count && tall->line_count < TALL_MAXIMUM_LINES; pill_index++)
			{
				struct menu_screen_block const *pill = &file->blocks[pill_index];

				if (pill->kind != MENU_SCREEN_PILL || pill->parent != index)
					continue;
				if (x && x + pill->width > inner_width)
				{
					x = 0;
					y = (short)(y + PANEL_PILL_STEP);
					row++;
					row_first = TRUE;
				}
				line = &tall->lines[tall->line_count++];
				memset(line, 0, sizeof(*line));
				line->block = pill;
				/* (a row's room its first pill's: gone with a row whose pills
				all have no words) */
				line->most = row;
				line->room = (short)(row_first ? PANEL_PILL_STEP : 0);
				row_first = FALSE;
				line->panel = (short)(tall->panel_count - 1);
				line->spartan = NONE;
				line->y = y;
				line->widget = tall_add(tall, tall->owner, tall_tag("pill"), (short)(inner_x + x), y, TALL_PANEL_MOVE, 0,
					pill->width, 0);
				tall_box_picture(tall, line->widget, "main_menu/parts/pill_%d", pill->width, 0);
				visible_set_safe(line->widget, FALSE);
				x = (short)(x + pill->width + TALL_PILL_GAP);
			}
			y = (short)(y + PANEL_PILL_STEP);
			previous = MENU_SCREEN_PILLS;
			continue;
		}
		line = &tall->lines[tall->line_count++];
		memset(line, 0, sizeof(*line));
		line->block = block;
		line->panel = (short)(tall->panel_count - 1);
		line->spartan = NONE;
		line->width = inner_width;
		line->grow = TALL_PANEL_GROW;
		line->y = y;
		if (block->kind == MENU_SCREEN_PAIR)
		{
			line->widget = tall_add(tall, tall->owner, tall_tag("pair_value"), inner_x, y, TALL_PANEL_MOVE,
				TALL_PANEL_GROW, inner_width, 0);
			line->label = tall_add(tall, tall->owner, tall_tag("pair_label"), inner_x, (short)(y + PANEL_PAIR_LABEL_Y),
				TALL_PANEL_MOVE, 0, PANEL_PAIR_LABEL_WIDTH, 0);
			if (line->label)
			{
				char label[MENU_SCREEN_MAXIMUM_TEXT];

				tall_text(tall, block->label, label, sizeof(label));
				tall_text_set(line->label, label);
			}
			line->room = PANEL_PAIR_STEP;
			y = (short)(y + PANEL_PAIR_STEP);
		}
		else
		{
			boolean heading = block->kind == MENU_SCREEN_PANEL_HEADING;
			short lines = touch ? block->touch_lines : block->lines;
			short line_height = heading ? (touch ? TOUCH_PANEL_HEADING_LINE : PANEL_HEADING_LINE) :
				touch ? (lines > 2 ? TOUCH_PANEL_LONG_LINE : TOUCH_PANEL_TEXT_LINE) :
				lines > 2 ? PANEL_LONG_LINE : PANEL_TEXT_LINE;

			line->widget = tall_add(tall, tall->owner, tall_tag(heading ? "panel_heading" : "panel_text"), inner_x, y,
				TALL_PANEL_MOVE, TALL_PANEL_GROW, inner_width, (short)(lines * line_height));
			line->room = (short)(lines * line_height);
			y = (short)(y + lines * line_height);
		}
		visible_set_safe(line->widget, FALSE);
		visible_set_safe(line->label, FALSE);
		previous = (short)block->kind;
	}
	made_panel->lines_bottom = y;
}

static boolean tall_detail_lit(struct screen_tall *tall);
static void tall_detail_key_frame(struct screen_tall *tall);

/* <header detail-do>: its link's chevron's left and its frame's box (x0,
y0, x1, y1), its words words wide ending at right, its box's middle at
middle; FALSE while it has no words (nothing to click) */
/* <header detail-do>'s words' colour (0xRRGGBBAA): white while lit, else
the chevron's blue (TALL_DETAIL_BLUE, 0xAARRGGBB) */
static unsigned long tall_detail_words_color(boolean lit)
{
	unsigned long argb = lit ? TALL_DETAIL_LIT : TALL_DETAIL_BLUE;

	return ((argb & 0xFFFFFFUL) << 8) | ((argb >> 24) & 0xFFUL);
}

static boolean tall_detail_link_box(real right, real middle, real words, real *chevron, real box[4])
{
	if (words <= 0.0f)
		return FALSE;
	*chevron = right - words - TALL_DETAIL_CHEVRON_GAP - TALL_DETAIL_CHEVRON_WIDTH;
	box[0] = *chevron - TALL_DETAIL_FRAME_PAD;
	box[1] = middle - TALL_BUTTON_FRAME_HEIGHT * 0.5f;
	box[2] = right + TALL_DETAIL_FRAME_PAD;
	box[3] = box[1] + TALL_BUTTON_FRAME_HEIGHT;
	return TRUE;
}

/* <header detail-do>: its View key's cap's left, the cap advance wide
(its width and its gap: hud_key_prompt_cap_advance), ending where the
detail's words begin, words wide ending at right */
static short tall_detail_key_left(short right, real words, short advance)
{
	return (short)(right - (short)(words + 0.5f) - advance);
}

/* <buttons style="frame">: a button's slot's width (words: its words'
width), the bar's margin, and its frame's box in a slot at x, y of width
(x0, y0, x1, y1) */
static short tall_button_frame_width(short words)
{
	return (short)MAX(TALL_BUTTON_FRAME_SLOT, words + 2 * TALL_BUTTON_FRAME_PAD + 2);
}

static short tall_bar_margin(boolean framed)
{
	return framed ? TALL_BUTTON_FRAME_MARGIN : TALL_PROMPT_MARGIN;
}

static void tall_button_frame_box(real x, real y, real width, real box[4])
{
	box[0] = x + TALL_BUTTON_FRAME_SIDE;
	box[1] = y + ((real)TALL_PROMPT_HEIGHT - TALL_BUTTON_FRAME_HEIGHT) * 0.5f;
	box[2] = x + width - TALL_BUTTON_FRAME_SIDE;
	box[3] = box[1] + TALL_BUTTON_FRAME_HEIGHT;
}

/* a computer's prompt's width: as wide as its words, or its width (in a
frame, its slot's) */
static short tall_prompt_width(struct screen_tall *tall, struct menu_screen_block const *button)
{
	char label[MENU_SCREEN_MAXIMUM_TEXT];

	tall_text(tall, button->label, label, sizeof(label));
	if (tall->framed)
		return tall_button_frame_width(tall_small_width(label));
	return (short)MAX(button->width,
		TALL_PROMPT_TEXT_X + tall_prompt_end(button->key, label, FALSE) + TALL_PROMPT_RIGHT_ROOM);
}

/* whether a computer's prompt is at the bar's right end (side="right") */
static boolean tall_prompt_right(struct menu_screen_block const *button)
{
	return button->side && !strcmp(button->side, "right") && !ui_widget_port_touch_menus();
}

/* the bar's prompts laid out, those shown alone (shown: a bit of each
prompt's): the computer's one after another from the screen's margin, those
of side="right" (after the rest) ending at its right margin, those of one
key in one place, so that a prompt hidden by its if leaves no gap (the
lobby's CHANGE TEAM with the other actions at the right, whether INVITE
FRIENDS is there or not); a touchscreen's in a row from the left, BACK at
the right. On a wide screen each at the edge it is nearest, or laid out again
from the edges, each as wide as the controller's pictures need */
static void tall_bar_lay_out(struct screen_tall *tall, unsigned long shown)
{
	boolean touch = ui_widget_port_touch_menus() != 0;
	short x = touch ? TOUCH_MARGIN : tall_bar_margin(tall->framed), place;
	short slot_x[TALL_MAXIMUM_PROMPTS], widths[TALL_MAXIMUM_PROMPTS], grown[TALL_MAXIMUM_PROMPTS];
	struct screen_prompt *prompts[TALL_MAXIMUM_PROMPTS];
	boolean on_left[TALL_MAXIMUM_PROMPTS];
	short right_width = 0;
	char const *previous_key = NULL;
	long index, count = 0;
	boolean any_grown = FALSE, right_begun = FALSE;

	tall->bar_shown = shown;
	/* (the right end's room: its prompts', and the gaps between them) */
	for (index = 0; index < tall->prompt_count; index++)
	{
		struct screen_prompt const *prompt = &tall->prompts[index];

		if (!(shown & (1UL << index)))
			continue;
		if (tall_prompt_right(prompt->block) && !(previous_key && !strcmp(previous_key, prompt->key)))
			right_width = (short)(right_width + (right_width ? TALL_PROMPT_GAP : 0) + prompt->width);
		previous_key = prompt->key;
	}
	previous_key = NULL;
	for (index = 0; index < tall->prompt_count; index++)
	{
		struct screen_prompt *prompt = &tall->prompts[index];
		struct screen_box *box = tall_box_of(tall, prompt->widget);
		boolean shared;

		if (!(shown & (1UL << index)))
			continue;
		/* (a button of the key before's shares its place: shown one at a
		time, by their ifs) */
		shared = previous_key && !strcmp(previous_key, prompt->key);
		/* (the right end's first: from where they end at the right margin) */
		if (tall_prompt_right(prompt->block) && !right_begun)
		{
			right_begun = TRUE;
			x = (short)MAX(x, 640 - tall_bar_margin(tall->framed) - right_width);
			shared = FALSE;
		}
		place = shared && count ? slot_x[count - 1] : x;
		if (touch && !strcmp(prompt->key, "back"))
			place = (short)(640 - TOUCH_MARGIN - prompt->width);
		prompts[count] = prompt;
		slot_x[count] = place;
		widths[count] = prompt->width;
		grown[count] = prompt->grown;
		any_grown |= prompt->grown > prompt->width;
		if (box)
		{
			box->x = place;
			box->dw = 0;
		}
		if (!shared)
			x = (short)(x + prompt->width + (touch ? TOUCH_PROMPT_GAP : TALL_PROMPT_GAP));
		previous_key = prompt->key;
		count++;
	}
	for (index = 0; index < count; index++)
	{
		struct screen_box *box = tall_box_of(tall, prompts[index]->widget);

		/* (side="right"'s at the right edge, wherever their place; on a
		touchscreen, BACK at the right edge, the rest in a row from the
		left) */
		on_left[index] = touch ? strcmp(prompts[index]->key, "back") != 0 :
			slot_x[index] + widths[index] / 2 < 320 && !tall_prompt_right(prompts[index]->block);
		if (!box)
			continue;
		box->centred = TRUE;
		box->dx = (short)(on_left[index] ? -106 : 106);
	}
	if (any_grown)
	{
		short cursor = (short)(slot_x[0] - 106);
		short right_end = 0;

		/* (the left ones from the left edge, the right ones from the right) */
		for (index = 0; index < count; index++)
		{
			short slot_grown = 0;
			long other;

			if (index && slot_x[index] == slot_x[index - 1])
				continue;
			if (!on_left[index])
				continue;
			for (other = index; other < count && slot_x[other] == slot_x[index]; other++)
				slot_grown = (short)MAX(slot_grown, grown[other]);
			for (other = index; other < count && slot_x[other] == slot_x[index]; other++)
			{
				struct screen_box *box = tall_box_of(tall, prompts[other]->widget);

				if (box)
				{
					box->dx = (short)(cursor - slot_x[other]);
					box->dw = (short)(grown[other] - widths[other]);
				}
			}
			cursor = (short)(cursor + slot_grown + TALL_PROMPT_GAP);
		}
		for (index = 0; index < count; index++)
		{
			long other;
			short most = 0;

			if (on_left[index])
				continue;
			for (other = 0; other < count; other++)
			{
				if (slot_x[other] == slot_x[index])
					most = (short)MAX(most, widths[other]);
			}
			right_end = (short)MAX(right_end, slot_x[index] + most);
		}
		cursor = (short)(right_end + 106);
		for (place = (short)(count - 1); place >= 0; place--)
		{
			short slot_grown = 0;
			long other;

			if (on_left[place] || (place && slot_x[place] == slot_x[place - 1]))
				continue;
			for (other = place; other < count && slot_x[other] == slot_x[place]; other++)
				slot_grown = (short)MAX(slot_grown, grown[other]);
			cursor = (short)(cursor - slot_grown);
			for (other = place; other < count && slot_x[other] == slot_x[place]; other++)
			{
				struct screen_box *box = tall_box_of(tall, prompts[other]->widget);

				if (box)
				{
					box->dx = (short)(cursor - slot_x[other]);
					box->dw = (short)(grown[other] - widths[other]);
				}
			}
			cursor = (short)(cursor - TALL_PROMPT_GAP);
		}
	}
	/* (a pop-up's: side by side in the middle, under its rows, as wide at
	every shape so as to stay there) */
	if (tall->listing && !touch)
	{
		short total = 0;

		for (index = 0; index < count; index++)
			total = (short)(total + (index ? TALL_PROMPT_GAP : 0) + widths[index]);
		tall->list_buttons = total;
		place = (short)(320 - total / 2);
		for (index = 0; index < count; index++)
		{
			struct screen_box *box = tall_box_of(tall, prompts[index]->widget);

			if (box)
			{
				box->x = place;
				box->dx = 0;
				box->dw = 0;
			}
			place = (short)(place + widths[index] + TALL_PROMPT_GAP);
		}
	}
}

/* the shown prompts of the bar now (a bit of each), and laid out again as
they change */
static void tall_bar_arrange(struct screen_tall *tall)
{
	unsigned long shown = 0;
	long index;

	for (index = 0; tall->bar && index < tall->prompt_count; index++)
	{
		if (tall->prompts[index].widget && !tall->prompts[index].block->key_only &&
			tall_shown(tall, tall->prompts[index].block))
			shown |= 1UL << index;
	}
	if (tall->bar && shown != tall->bar_shown)
		tall_bar_lay_out(tall, shown);
}

/* the bar: its buttons as prompts (the computer's, each as wide as its
words or its width; a touchscreen's, its buttons), laid out by
tall_bar_lay_out */
static void tall_build_bar(struct screen_tall *tall, struct menu_screen const *file, long bar_index)
{
	boolean touch = ui_widget_port_touch_menus() != 0;
	short y = touch ? TOUCH_BAR_Y : tall->listing ? tall->list_bar_y : (short)(TALL_BAR_Y - tall->lift);
	long index, count = 0, last_right = NONE;

	tall->framed = !touch && bar_index >= 0 && file->blocks[bar_index].style == MENU_SCREEN_STYLE_FRAME;
	tall->bar = tall_add(tall, tall->body, tall_tag(touch ? "bar" : "prompts"), 0, y, 0, 0, 0, touch ? TOUCH_TAP : 0);
	if (!tall->bar)
		return;
	for (index = 0; index < file->block_count && count < TALL_MAXIMUM_PROMPTS; index++)
	{
		struct menu_screen_block const *button = &file->blocks[index];
		struct screen_prompt *prompt = &tall->prompts[count];
		char label[MENU_SCREEN_MAXIMUM_TEXT];
		short width;

		if (button->kind != MENU_SCREEN_BUTTON || button->parent != bar_index || !menu_screen_when(button->when))
			continue;
		tall_text(tall, button->label, label, sizeof(label));
		if (touch)
			width = button->touch_width ? button->touch_width : !strcmp(button->key, "back") ? TOUCH_BACK_WIDTH :
				TOUCH_PROMPT_WIDTH;
		else
			width = tall_prompt_width(tall, button);
		prompt->width = width;
		/* (with the controller's pictures, wider on the Steam Deck's 16:10
		and on: port_settings.py's prompts_wide) */
		{
			short controller = (short)(TALL_PROMPT_TEXT_X + tall_prompt_end(button->key, label, TRUE) +
				TALL_PROMPT_RIGHT_ROOM);

			prompt->grown = width;
			if (!touch && controller > width)
			{
				double deck = (768.0 - 640.0) / 212.0;
				long extra = (long)((controller - width) / deck);

				if ((double)extra < (controller - width) / deck)
					extra++;
				prompt->grown = (short)(width + extra);
			}
		}
		prompt->block = button;
		snprintf(prompt->key, sizeof(prompt->key), "%s", button->key);
		prompt->widget = tall_add(tall, tall->bar, tall_tag(touch ? "touch_button" : tall->framed ? "prompt_frame" :
			"prompt_spread"), 0, (short)(y + (touch ? 0 : PROMPT_TOP)), 0, 0, width, 0);
		/* (a frame's drawn as vectors: tall_button_frame_draw) */
		if (!tall->framed)
			tall_box_picture(tall, prompt->widget, touch ? "main_menu/parts/touch_button_%dx%d" :
				"main_menu/parts/item_%dx%d", width, touch ? TOUCH_TAP : TALL_PROMPT_HEIGHT);
		if (button->action)
			tall_target(tall, prompt->widget, _target_button, NONE, button->action);
		if (tall_prompt_right(button) && !button->key_only)
			last_right = count;
		count++;
	}
	tall->prompt_count = count;
	/* (the bar's focus on its first, as a list's: A on the bar presses it;
	on the right end's last, the action, where BACK is at the left) */
	if (count)
		tall->bar->focused_child = tall->prompts[last_right != NONE ? last_right : 0].widget;
	/* (laid out with them all, then again by those shown each frame) */
	tall_bar_lay_out(tall, (1UL << count) - 1);
}

/* a chat: its panel across the table's foot, its lines (each its name,
then its words after it), the line typed's place (the focus steps to it: A,
a click or a tap its do), and the layer its on-screen keyboard is drawn on */
static void tall_build_chat(struct screen_tall *tall)
{
	boolean touch = ui_widget_port_touch_menus() != 0;
	short width = touch ? TOUCH_TABLE_WIDTH : TALL_TABLE_WIDTH;
	short bottom = touch ? TOUCH_ROWS_BOTTOM : (short)(TALL_ROWS_BOTTOM - tall->lift);
	short top = (short)(bottom - tall->chat_height), y;
	short line_height = touch ? TOUCH_CHAT_LINE : TALL_CHAT_LINE;
	short input_height = touch ? TOUCH_CHAT_INPUT : TALL_CHAT_INPUT;
	short line;

	tall->chat_panel = tall_add(tall, tall->owner, tall_tag("chat"), TALL_TABLE_X, top, -106, TALL_TABLE_GROW, width,
		tall->chat_height);
	tall_box_picture(tall, tall->chat_panel, "main_menu/parts/panel_%dx%d", width, tall->chat_height);
	y = (short)(top + TALL_CHAT_INSET);
	for (line = 0; line < tall->chat->lines && line < TALL_MAXIMUM_CHAT_LINES; line++)
	{
		tall->chat_names[line] = tall_add(tall, tall->owner, tall_tag("chat_name"), TALL_TABLE_X + 2 * TALL_CHAT_INSET,
			y, -106, 0, 0, line_height);
		tall->chat_texts[line] = tall_add(tall, tall->owner, tall_tag("chat_text"), TALL_TABLE_X + 2 * TALL_CHAT_INSET,
			y, -106, TALL_TABLE_GROW, (short)(width - 4 * TALL_CHAT_INSET), line_height);
		visible_set_safe(tall->chat_names[line], FALSE);
		visible_set_safe(tall->chat_texts[line], FALSE);
		y = (short)(y + line_height);
	}
	tall->chat_input = tall_add(tall, tall->body, tall_tag(touch ? "chat_input_touch" : "chat_input"),
		TALL_TABLE_X + TALL_CHAT_INSET, (short)(bottom - TALL_CHAT_INSET - input_height), -106, TALL_TABLE_GROW,
		(short)(width - 2 * TALL_CHAT_INSET), input_height);
	tall_box_picture(tall, tall->chat_input, "main_menu/parts/item_%dx%d", (short)(width - 2 * TALL_CHAT_INSET),
		input_height);
	tall_target(tall, tall->chat_input, _target_chat, NONE, tall->chat->action);
}

/* whether the tall layout adds its own background to a screen: where the
screen has none of its own; a pop-up's (a list's table: menu_screen_popup)
too, the screen under it veiled in the frame's blue with the band's line,
as Custom Edition's, in place of a dialog's grey dim */
static boolean tall_background_own(boolean popup, long background)
{
	(void)popup;
	return background == NONE;
}

/* the screen made: the tall layout's blocks in their places */
static boolean tall_build(struct screen_open *open, struct menu_screen const *screen)
{
	struct widget_instance *widget = open->widget;
	struct screen_tall *tall = NULL;
	long index, table_index = NONE, open_index = open - screens.open;

	for (index = 0; index < NUMBEROF(tall_storage) && !tall; index++)
	{
		long other;
		boolean used = FALSE;

		for (other = 0; other < SCREEN_MAXIMUM_OPEN; other++)
			used |= other != open_index && tall_screens[other] == &tall_storage[index];
		if (!used)
			tall = &tall_storage[index];
	}
	if (!tall)
		return FALSE;
	/* (a search typed into ends with the screen it was on) */
	if (pc_menu_text_field_editing(NULL))
		pc_menu_text_field_end(TRUE);
	memset(tall, 0, sizeof(*tall));
	tall->values.local_player_index = widget->local_player_index;
	tall->search_editing = NONE;
	tall->search_keyboard = 0;
	tall->keys = screen->keys_extended != 0;
	tall->keys_tab = NONE;
	tall_screens[open_index] = tall;
	widget->focused_child = NULL;
	while (widget->child)
		ui_widget_delete(widget->child);
	open->list = NULL;
	open->item_count = 0;
	open->prompt_count = 0;
	open->header = NULL;
	open->spartan_count = 0;
	tall->panel_shown = NONE;
	tall->lineup_spartan = NONE;
	/* (the tall layout's background, its band's and footer's lines, where
	the screen it takes the place of has none of its own (Select Profile's,
	whose generated screen's was its inner screen's); or in place of that
	screen's own where the file asks for it (Profile Color's, whose
	generated screen's is the PC version's gradient, its band's line lower:
	drawn over it, both lines would show); or, where the file puts its
	lines, band= or foot= (off a touchscreen: there the tall layout's), its
	frame drawn as vectors in place of either (tall_frame_draw), on a
	picture of none */
	if (!ui_widget_port_touch_menus() && (screen->band || screen->foot))
	{
		tall->band = screen->band;
		tall->foot = screen->foot;
		tall->drop = tall_frame_drop(screen->band);
		tall->lift = tall_frame_lift(screen->foot);
		menu_tags_background_set(widget->definition_tag_index, tall_tag("frame"));
		if (menu_tags_background(widget->definition_tag_index) == NONE)
			tall->frame = tall_add(tall, widget, tall_tag("frame"), 0, 0, 0, 0, 0, 0);
	}
	else
	{
		if (screen->tall_background)
			menu_tags_background_set(widget->definition_tag_index, tall_tag("background"));
		/* (a pop-up's (a list's table: menu_screen_popup) too: the tall
		layout's background over the screen under it, a veil of the frame's
		blue with the band's line, as Custom Edition's) */
		if (tall_background_own(menu_screen_popup(widget->definition_tag_index),
				menu_tags_background(widget->definition_tag_index)))
			tall_add(tall, widget, tall_tag("background"), 0, 0, 0, 0, 0, 0);
	}
	/* (its <art>, over its background, behind the rest) */
	screen_art_add(open, widget, screen, NONE);
	/* (the parts that take no focus are the screen's, the rest the body's,
	in the order the focus steps through them) */
	tall->owner = tall_add(tall, widget, tall_tag("layer"), 0, 0, 0, 0, 0, 0);
	tall->body = tall_add(tall, widget, tall_tag("body"), 0, 0, 0, 0, 0, 0);
	if (!tall->owner || !tall->body)
		return FALSE;
	/* (its chat first found: the table ends over it) */
	for (index = 0; index < screen->block_count; index++)
	{
		struct menu_screen_block const *block = &screen->blocks[index];
		long source;

		if (block->kind != MENU_SCREEN_CHAT || !menu_screen_when(block->when))
			continue;
		for (source = 0; source < NUMBEROF(screen_chat_names); source++)
		{
			if (block->source && !strcmp(block->source, screen_chat_names[source]))
				tall->chat_source = screen_chats[source];
		}
		tall->chat = block;
		tall->chat_height = (short)(2 * TALL_CHAT_INSET + MIN(block->lines, TALL_MAXIMUM_CHAT_LINES) *
			(ui_widget_port_touch_menus() ? TOUCH_CHAT_LINE : TALL_CHAT_LINE) +
			(ui_widget_port_touch_menus() ? TOUCH_CHAT_INPUT : TALL_CHAT_INPUT) + 2);
	}
	/* (its own <spartan> first found, over a table of lanes: the lanes begin
	under it) */
	for (index = 0; index < screen->block_count; index++)
	{
		struct menu_screen_block const *block = &screen->blocks[index];

		if (block->kind == MENU_SCREEN_SPARTAN && block->parent < 0 && menu_screen_when(block->when))
		{
			tall->lineup_height = (short)MIN(ui_widget_port_touch_menus() ? block->touch_box_height : block->box_height,
				TALL_LINEUP_MOST);
		}
		if (block->kind == MENU_SCREEN_TABLE && block->lanes < 2)
			tall->lineup_height = 0;
	}
	for (index = 0; index < screen->block_count; index++)
	{
		struct menu_screen_block const *block = &screen->blocks[index];

		if (block->parent >= 0)
			continue;
		switch (block->kind)
		{
		case MENU_SCREEN_HEADER:
		{
			char label[MENU_SCREEN_MAXIMUM_TEXT];

			open->header = screen_widget_add(widget, screens.header_text_tag, 0, tall->drop);
			open->header_picture = NONE;
			tall_text(tall, block->label, label, sizeof(label));
			tall_text_set(open->header, label);
			tall_build_header(tall, widget, screen, index);
			break;
		}
		case MENU_SCREEN_TABS:
			if (menu_screen_when(block->when))
				tall_build_tabs(tall, widget, screen, index);
			break;
		case MENU_SCREEN_SEARCH:
			tall_build_search(tall, screen, block, NULL);
			break;
		case MENU_SCREEN_TABLE:
			table_index = index;
			tall_build_table(tall, screen, index);
			break;
		case MENU_SCREEN_PANEL:
			tall_build_panel(tall, open, screen, index);
			break;
		case MENU_SCREEN_SPARTAN:
		{
			/* (the lineup: as wide as the table, its Spartans drawn where its
			widget is, under the body) */
			boolean touch = ui_widget_port_touch_menus() != 0;
			short table_width = touch ? TOUCH_TABLE_WIDTH : TALL_TABLE_WIDTH;

			if (!tall->lineup_height || !menu_screen_when(block->when))
				break;
			tall->lineup = tall_add(tall, tall->owner, screens.spartan_tag, TALL_TABLE_X, tall_lanes_base(tall), -106,
				TALL_TABLE_GROW, table_width, tall->lineup_height);
			visible_set_safe(tall->lineup, FALSE);
			if (tall->lineup && screen_spartan_add(open, block, tall->lineup))
				tall->lineup_spartan = open->spartan_count - 1;
			/* (its places' names, over it: placed each frame under their
			Spartans) */
			if (tall->lineup_spartan != NONE && block->names)
			{
				short place;

				tall->lineup_names_binding = block->names;
				for (place = 0; place < MAXIMUM_MENU_SPARTAN_PLACES; place++)
				{
					tall->lineup_names[place] = tall_add(tall, tall->owner, tall_tag("lineup_name"), TALL_TABLE_X,
						tall_lanes_base(tall), 0, 0, 0, TALL_LINEUP_NAME);
					visible_set_safe(tall->lineup_names[place], FALSE);
				}
			}
			break;
		}
		}
	}
	/* (the chat's line typed after the panel's, the table's button, the bar
last) */
	if (tall->chat)
		tall_build_chat(tall);
	if (table_index != NONE)
		tall_build_table_button(tall, screen, table_index);
	for (index = 0; index < screen->block_count; index++)
	{
		if (screen->blocks[index].kind == MENU_SCREEN_BUTTONS)
			tall_build_bar(tall, screen, index);
	}
	/* (the chat's on-screen keyboard's layer, over everything) */
	if (tall->chat)
		tall->chat_keyboard = tall_add(tall, widget, tall_tag("layer"), 0, 0, 0, 0, 0, 0);
	/* (the focus: the tabs, else the first row; the rows' source then
	moves it) */
	widget->focused_child = tall->body;
	tall->body->focused_child = tall->strip ? tall->strip : tall->rows[0].row;
	if (tall->strip && tall->tab_count)
		tall->strip->focused_child = tall->tab_widgets[0];
	if (tall->titles)
		tall->titles->focused_child = tall->titles->child;
	for (index = 0; index < tall->search_count; index++)
	{
		if (tall->searches[index].list && !tall->searches[index].list->focused_child)
			tall->searches[index].list->focused_child = tall->searches[index].icon;
	}
	snprintf(open->back, sizeof(open->back), "%s", screen->back ? screen->back : "");
	snprintf(open->start, sizeof(open->start), "%s", screen->start ? screen->start : "");
	open->generation = menu_screens_generation(screen->name);
	return TRUE;
}

/* ---------- each frame */

/* a list's focus on its child (its index chosen too) */
static void tall_focus(struct widget_instance *list, struct widget_instance *child)
{
	struct widget_instance *each;
	short index = 0;

	for (each = list ? list->child : NULL; each; each = each->next, index++)
	{
		if (each == child)
		{
			list->focused_child = child;
			list->parameters.list.selected_index = index;
			return;
		}
	}
}

/* a bar's focus off a button hidden: on its first one shown */
static void tall_focus_off_hidden(struct widget_instance *bar)
{
	struct widget_instance *child;

	if (!bar || !bar->focused_child || bar->focused_child->visible)
		return;
	for (child = bar->child; child; child = child->next)
	{
		if (child->visible)
		{
			tall_focus(bar, child);
			return;
		}
	}
}

/* the boxes moved and grown for the layout now */
static void tall_place(struct screen_tall *tall, struct widget_instance *screen)
{
	long index;

	for (index = 0; index < tall->box_count; index++)
	{
		struct screen_box *box = &tall->boxes[index];
		struct screen_box const *parent = box->parent != NONE ? &tall->boxes[box->parent] : NULL;

		box->at_x = (short)(box->x + tall_wide(box->dx, box->dw != 0, box->centred));
		box->at_y = box->y;
		box->widget->horizontal_offset = (short)(box->at_x - (parent ? parent->at_x : 0));
		box->widget->vertical_offset = (short)(box->at_y - (parent ? parent->at_y : 0));
	}
}

/* a badge's width: the stock pill's, or a capsule's (badge="capsule") its
words' (words, their width) and a pad each side, the pill's at least */
static short tall_badge_width(short badge, short words)
{
	if (badge != MENU_SCREEN_BADGE_CAPSULE)
		return TALL_BADGE_WIDTH;
	return (short)MAX(TALL_BADGE_WIDTH, words + 2 * TALL_BADGE_PAD);
}

/* a box's width now (its growth too) */
static short tall_width(struct screen_tall *tall, struct widget_instance *widget);

/* a row's value's width as its action runs, where a list pop-up it opens
takes its width from (menu_table_list_anchor): its last cell of words, its
plate's room each side; 0, a row with none */
static short tall_anchor_width(struct screen_tall *tall, short slot)
{
	short column_index;

	if (slot < 0 || slot >= tall->row_count)
		return 0;
	for (column_index = (short)(tall->column_count - 1); column_index >= 0; column_index--)
	{
		struct widget_instance *text = tall->rows[slot].text[column_index];

		if (text && tall_box_of(tall, text))
			return (short)(tall_width(tall, text) + 2 * TALL_PLATE_CELLS_X);
	}
	return 0;
}

static short tall_width(struct screen_tall *tall, struct widget_instance *widget)
{
	struct screen_box *box = tall_box_of(tall, widget);
	short width;

	if (!box)
		return 0;
	width = box->width;
	if (!width)
		ui_widget_port_text_box_font(widget, &width);
	return (short)(width + tall_wide(box->dw, TRUE, box->centred));
}

static void tall_color(struct screen_tall *tall, struct widget_instance *widget, unsigned long color)
{
	struct screen_box *box = tall_box_of(tall, widget);

	if (box)
		box->color = color;
}

static void tall_utf16(char const *utf8, unsigned short *text, long size)
{
	halo_menus_utf16(utf8, text, size);
}

/* a panel's heading's or text's paragraph marks ('|', as the settings'
help has them) as line breaks, for the wrapping to keep: only in the
screen's own words (label, with no binding), never in what a binding gives,
which can be another player's name or a map's */
static void tall_text_breaks(char const *label, unsigned short *text)
{
	if (!label || strchr(label, 0x7B)) /* (a binding's opening brace) */
		return;
	for (; *text; text++)
	{
		if (*text == '|')
			*text = '\n';
	}
}

/* whether a word is one of words (each after a space, or the first) */
static boolean tall_word_in(char const *words, char const *word)
{
	unsigned long length = word ? strlen(word) : 0;
	char const *at = words;

	while (length && (at = strstr(at, word)) != NULL)
	{
		if ((at == words || at[-1] == ' ') && (at[length] == 0 || at[length] == ' '))
			return TRUE;
		at += length;
	}
	return FALSE;
}

/* a folder's width: its words, a pad either side of them, and the dot's
room after them while it is marked */
static short tall_folder_width(short words, boolean marked)
{
	return (short)(MAX(words, 0) + 2 * TALL_FOLDER_PAD + (marked ? TALL_FOLDER_DOT_ROOM : 0));
}

/* folders along a room: each one's span (none while hidden) and its place
from the first's, spread over the room with the gaps alike where they fit,
else side by side TALL_FOLDER_GAP apart; the last shown one's right */
static long tall_folders_along(short count, short const *words, boolean const *marked, boolean const *hidden,
	long room, short *span, long *along)
{
	long total = 0, shown = 0;
	real spread = 0.0f, at = 0.0f;
	short index;

	for (index = 0; index < count; index++)
	{
		span[index] = hidden[index] ? 0 : tall_folder_width(words[index], marked[index]);
		if (hidden[index])
			continue;
		total += span[index] + (shown ? TALL_FOLDER_GAP : 0);
		shown++;
	}
	if (total <= room && shown > 1)
		spread = (real)(room - total) / (real)(shown - 1);
	total = 0;
	for (index = 0; index < count; index++)
	{
		along[index] = (long)(at + 0.5f);
		if (hidden[index])
			continue;
		total = along[index] + span[index];
		at += (real)(span[index] + TALL_FOLDER_GAP) + spread;
	}
	return total;
}

/* whether the pointer, while it has the focus (not the keyboard or a
controller), is over a place on the screen (left, top in it; right, bottom
past it) */
static boolean tall_pointer_in(real left, real top, real right, real bottom)
{
	short x, y;
	boolean held = FALSE;

	return ui_widget_port_pointer_focused() && ui_widget_port_pointer_place(&x, &y, &held) && (real)x >= left &&
		(real)x < right && (real)y >= top && (real)y < bottom;
}

/* where folders wider than their room are shown from (0 where they fit):
first moved along to keep the tab keep (NONE: none) and one beside it each
side in sight, the last's right at the room's right at most */
static long tall_folders_start(short count, short const *span, long const *along, long total, long room, short keep,
	short *first)
{
	short last_first;

	for (last_first = 0; last_first < count - 1 && total - along[last_first] > room; last_first++)
		;
	if (keep != NONE && last_first > 0)
	{
		short before = (short)MAX(keep - 1, 0), after = (short)MIN(keep + 1, count - 1);

		if (*first > before)
			*first = before;
		while (*first < after && along[after] + span[after] - MIN(along[*first], MAX(total - room, 0)) > room)
			(*first)++;
	}
	*first = (short)MAX(0, MIN(*first, last_first));
	return MIN(along[*first], MAX(total - room, 0));
}

/* where gliding folders are shown from after elapsed milliseconds (less
than 0: at once, the first frame's): most of the way from at to target in
TALL_TABS_GLIDE_MS, there once within half a unit */
static real tall_tabs_glide(real at, real target, long elapsed)
{
	real left;

	if (elapsed < 0)
		return target;
	at += (target - at) * (real)elapsed / ((real)elapsed + TALL_TABS_GLIDE_MS);
	left = target - at;
	return left < 0.5f && left > -0.5f ? target : at;
}

/* whether a folder span wide at x along a room is shown: whole in it, or
(cut, tall_tabs_cut) any part of it in it */
static boolean tall_folder_in(real x, short span, long room, boolean cut)
{
	if (cut)
		return x + (real)span > 0.0f && x < (real)room;
	return x > -0.5f && x + (real)span < (real)room + 0.5f;
}

/* folders laid out between the keys (tall_folders_along), each a box as
wide as its span (a click on its dot is on it), those past the room not
shown; with keys of a picture gliding to their place, cut between the keys
while wider than the room */
static void tall_folders_layout(struct screen_tall *tall, short keep)
{
	long room = (long)(SCREEN_WIDTH - 2 * TALL_TABS_X) + tall_wide(106, FALSE, TRUE) - tall_wide(-106, FALSE, TRUE);
	long total, start;
	real offset;
	short index, count = (short)tall->tab_count;

	if (count <= 0)
		return;
	total = tall_folders_along(count, tall->tab_words, tall->tab_marked, tall->tab_hidden, room, tall->tab_span,
		tall->tab_along);
	start = tall_folders_start(count, tall->tab_span, tall->tab_along, total, room, keep, &tall->tab_first);
	offset = (real)start;
	tall->tab_over = tall->tab_arrows != NONE && total > room;
	if (tall->tab_arrows != NONE)
	{
		unsigned long now = ui_widget_port_milliseconds();

		tall->tab_glide = tall_tabs_glide(tall->tab_glide, (real)start,
			tall->tab_glide_at && config_boolean("display.menu_smooth_scroll") ?
			(long)MIN(now - tall->tab_glide_at, 1000UL) : -1);
		tall->tab_glide_at = now;
		offset = tall->tab_glide;
	}
	for (index = 0; index < count; index++)
	{
		struct screen_box *box = tall_box_of(tall, tall->tab_widgets[index]);
		real x = (real)tall->tab_along[index] - offset;

		tall->tab_widgets[index]->visible = !tall->tab_hidden[index] &&
			tall_folder_in(x, tall->tab_span[index], room, tall->tab_over);
		if (!box)
			continue;
		box->x = (short)(TALL_TABS_X + (x < 0.0f ? -(long)(-x + 0.5f) : (long)(x + 0.5f)));
		box->dx = -106;
		box->width = tall->tab_span[index];
	}
}

/* folders wider than their room, keys="...": the room between the keys
they are cut to (on the screen), FALSE while they fit */
static boolean tall_tabs_window(struct screen_tall *tall, short *from, short *to)
{
	struct screen_box *left, *right;

	if (!tall->tab_over || !tall->strip || !tall->tab_keys[0] || !tall->tab_keys[1] ||
		!(left = tall_box_of(tall, tall->tab_keys[0])) || !(right = tall_box_of(tall, tall->tab_keys[1])))
		return FALSE;
	*from = (short)(left->at_x + tall_width(tall, tall->tab_keys[0]));
	*to = right->at_x;
	return *to > *from;
}

/* a folder about to be drawn (at offset, its parent's place) while they are
cut (tall_tabs_window): its words, its pictures and a click on it cut to
the room between the keys */
static boolean tall_tabs_cut(struct screen_tall *tall, struct widget_instance const *widget, point2d offset,
	rectangle2d *cut)
{
	struct screen_box *box, *parent;
	short index, from, to;

	if (!tall->tab_over || !widget)
		return FALSE;
	for (index = 0; index < tall->tab_count && tall->tab_widgets[index] != widget; index++)
		;
	if (index >= tall->tab_count || !(box = tall_box_of(tall, widget)) || !tall_tabs_window(tall, &from, &to))
		return FALSE;
	parent = box->parent != NONE ? &tall->boxes[box->parent] : NULL;
	cut->x0 = (short)(offset.x + from - (parent ? parent->at_x : 0));
	cut->x1 = (short)(offset.x + to - (parent ? parent->at_x : 0));
	cut->y0 = SHORT_MIN;
	cut->y1 = SHORT_MAX;
	return TRUE;
}

/* the tab a strip of folders keeps in sight this frame (NONE: none, the
strip left where the wheel put it, tall_tabs_turn): the current one when it
has just changed, else the focused one when a key has just moved the focus
to it (a pointer's hover moves none) */
static short tall_tabs_keep(short shown, short shown_was, short focus, short focus_was, boolean pointer)
{
	if (shown != shown_was)
		return shown;
	if (focus != NONE && focus != focus_was && !pointer)
		return focus;
	return NONE;
}

/* the desktop wheel's notches (down positive) over a strip of folders:
the strip turned that many tabs along, no further than its ends
(tall_folders_start holds it to the last that can be first) */
static void tall_tabs_turn(struct screen_tall *tall, long notches)
{
	tall->tab_first = (short)PIN(tall->tab_first + notches, 0, MAX(tall->tab_count - 1, 0));
}

/* the tabs: the current one framed and white, the one with the focus
outlined (a tab chosen by a key takes the strip's focus); a tab hidden
while its if has no value; folders laid out, the current one's words and
the focused one's white, the others blue */
static void tall_tabs_frame(struct screen_tall *tall)
{
	char current[MENU_SCREEN_MAXIMUM_TEXT];
	short shown = NONE, shown_was;
	boolean strip_focused;
	long index;

	if (!tall->strip)
		return;
	tall->strip->visible = tall_shown(tall, tall->tabs);
	visible_set_safe(tall->tab_keys[0], tall->strip->visible);
	visible_set_safe(tall->tab_keys[1], tall->strip->visible);
	tall_binding(tall, tall->tabs->value, current, sizeof(current));
	for (index = 0; index < tall->tab_count; index++)
	{
		tall->tab_hidden[index] = !tall_shown(tall, tall->tab_blocks[index]);
		if (tall->tab_blocks[index]->id && !strcmp(tall->tab_blocks[index]->id, current))
			shown = (short)index;
	}
	if (shown != NONE && shown != tall->tab_shown)
		tall_focus(tall->strip, tall->tab_widgets[shown]);
	shown_was = tall->tab_shown;
	tall->tab_shown = shown;
	strip_focused = tall->body->focused_child == tall->strip;
	if (tall->folders)
	{
		char marked[MENU_SCREEN_MAXIMUM_TEXT];
		short keep, focus = NONE;

		tall_binding(tall, tall->tabs->marked, marked, sizeof(marked));
		for (index = 0; index < tall->tab_count; index++)
		{
			struct widget_instance *tab = tall->tab_widgets[index];

			tall->tab_marked[index] = tall_word_in(marked, tall->tab_blocks[index]->id);
			tall->tab_words[index] = pc_menu_text_width(tab, tab->parameters.text_box.text ?
				(unsigned short const *)tab->parameters.text_box.text : NULL);
			if (strip_focused && tall->tab_widgets[index] == tall->strip->focused_child)
				focus = (short)index;
		}
		keep = tall_tabs_keep(shown, shown_was, focus, tall->tab_focus_was, ui_widget_port_pointer_focused());
		tall->tab_focus_was = focus;
		tall_folders_layout(tall, keep);
	}
	for (index = 0; index < tall->tab_count; index++)
	{
		struct widget_instance *tab = tall->tab_widgets[index];

		if (!tall->folders)
			tab->visible = !tall->tab_hidden[index];
		if (tall->folders)
		{
			/* (keys of a picture: a folder the pointer is over white while it
			is) */
			struct screen_box const *box = tall_box_of(tall, tab);
			boolean over = tall->tab_arrows != NONE && tab->visible && box && tall_pointer_in(box->at_x, box->at_y,
				(short)(box->at_x + tall_width(tall, tab)), (short)(box->at_y + TALL_TAB_HEIGHT));

			tall_color(tall, tab, index == shown || over || (strip_focused && tab == tall->strip->focused_child &&
				!ui_widget_port_pointer_focused()) ? 0xFFFFFFFFUL : TALL_FOLDER_WORDS);
			continue;
		}

		/* (the tab shown outlined while the tabs have the focus; else, with
		a controller's prompts, its words white alone, as the column sorted
		by, so that its outline is not taken for the focus on another
		block) */
		tab->animation.current_frame_index = (short)((index == shown && (strip_focused || halo_keyboard_prompts() ||
			ui_widget_port_pointer_focused()) ? 2 : 0) + (strip_focused && tab == tall->strip->focused_child ? 1 : 0));
		tall_color(tall, tab, index == shown ? 0xFFFFFFFFUL : 0);
	}
}

/* the columns' titles: the one sorted by white, its arrow after its words
(past the end of a title whose words end at its right), its way */
static void tall_titles_frame(struct screen_tall *tall)
{
	char sorted[MENU_SCREEN_MAXIMUM_TEXT];
	long index;

	tall_binding(tall, tall->table->value, sorted, sizeof(sorted));
	for (index = 0; index < tall->column_count; index++)
	{
		struct screen_column *column = &tall->columns[index];
		size_t length = column->block->id ? strlen(column->block->id) : 0;
		boolean current = length && !strncmp(sorted, column->block->id, length) &&
			(sorted[length] == ' ' || !sorted[length]);
		boolean down = current && strstr(sorted + length, "down") != NULL;
		short x;

		if (!column->title)
			continue;
		tall_color(tall, column->title, current ? 0xFFFFFFFFUL : 0);
		visible_set_safe(column->arrow_up, current && !down && column->title->visible);
		visible_set_safe(column->arrow_down, current && down && column->title->visible);
		if (column->block->right)
			x = (short)(column->title_width - TALL_ARROW_GAP);
		else
			x = pc_menu_text_width(column->title, column->title->parameters.text_box.text ?
				(unsigned short const *)column->title->parameters.text_box.text : NULL);
		tall_box_of(tall, column->arrow_up)->x = (short)(TALL_TABLE_X + column->title_x + x);
		tall_box_of(tall, column->arrow_down)->x = (short)(TALL_TABLE_X + column->title_x + x);
	}
}

/* the searches: each its glass (or bar), or its field and X while it has
words or is typed into (the words typed so far its value's, at once; the
field left, its words kept, once the d-pad or a click, not the pointer
passing, took the focus off it) */
static struct screen_tall *tall_search_screen;
/* (the on-screen keyboard's words for a search, its letters at most) */
#define TALL_SEARCH_KEYS 32
static wchar_t tall_search_keys[TALL_SEARCH_KEYS];

/* whether a search is typed on the on-screen keyboard: with a controller's
prompts (not the keyboard's, not a touchscreen's, whose own keyboard comes
up for the field), while it is not up already */
static boolean tall_search_keyboard_takes(boolean keyboard_prompts, boolean touch, boolean keyboard_up)
{
	return !keyboard_prompts && !touch && !keyboard_up;
}

static void tall_search_done(char const *text)
{
	struct screen_tall *tall = tall_search_screen;

	if (tall && tall->search_editing != NONE)
		screen_value_set(tall->searches[tall->search_editing].block->value, text);
	if (tall)
		tall->search_editing = NONE;
}

static boolean tall_search_editing(struct screen_tall *tall)
{
	if (tall->search_editing != NONE && !pc_menu_text_field_editing(tall->searches[tall->search_editing].field))
		tall->search_editing = NONE;
	return tall->search_editing != NONE;
}

static void tall_search_end(struct screen_tall *tall)
{
	if (tall_search_editing(tall))
		pc_menu_text_field_end(TRUE);
	tall->search_editing = NONE;
}

static void tall_search_begin(struct screen_tall *tall, short index)
{
	struct screen_search *search = &tall->searches[index];
	char words[MENU_SCREEN_MAXIMUM_TEXT];

	platform_log("GMSDEBUG search begin %d shown %d", (int)index, (int)tall_shown(tall, search->block));
	if (!tall_shown(tall, search->block))
		return;
	tall_search_end(tall);
	if (pc_menu_text_field_editing(NULL))
		pc_menu_text_field_end(FALSE);
	search->field->visible = TRUE;
	tall_focus(search->list, search->field);
	tall_focus(tall->body, search->list);
	tall_search_screen = tall;
	tall_binding(tall, search->block->value, words, sizeof(words));
	ui_play_audio_feedback_sound(TALL_SOUND_FORWARD);
	/* (a controller's prompts: the on-screen keyboard, as Settings' search
	brings it up, its words the value as it closes with DONE,
	tall_search_keyboard_frame) */
	if (tall_search_keyboard_takes(halo_keyboard_prompts() != 0, ui_widget_port_touch_menus() != 0,
		keyboard_active() != 0))
	{
		long at;

		for (at = 0; words[at] && at < (long)NUMBEROF(tall_search_keys) - 1; at++)
			tall_search_keys[at] = (wchar_t)(unsigned char)words[at];
		tall_search_keys[at] = 0;
		boolean launched = keyboard_field_launch(tall_search_keys, (word)sizeof(tall_search_keys), L"SEARCH",
			L"Type the words to find");
		platform_log("GMSDEBUG keyboard launched %d active %d", (int)launched, (int)keyboard_active());
		if (launched)
		{
			tall->search_keyboard = (short)(index + 1);
			return;
		}
	}
	tall->search_editing = index;
	pc_menu_text_field_begin(search->field, words, 31, tall_search_done);
}

/* each frame: the on-screen keyboard a search brought up closed, its words
(DONE's; B's leave the value as it was) the search's value */
static void tall_search_keyboard_frame(struct screen_tall *tall)
{
	char words[TALL_SEARCH_KEYS];
	long at;

	if (!tall->search_keyboard || keyboard_active())
		return;
	platform_log("GMSDEBUG keyboard closed kept %d", (int)keyboard_last_kept());
	if (keyboard_last_kept() && tall->search_keyboard <= tall->search_count)
	{
		for (at = 0; tall_search_keys[at] && at < (long)sizeof(words) - 1; at++)
			words[at] = tall_search_keys[at] >= ' ' && tall_search_keys[at] <= '~' ? (char)tall_search_keys[at] : ' ';
		words[at] = 0;
		screen_value_set(tall->searches[tall->search_keyboard - 1].block->value, words);
	}
	tall->search_keyboard = 0;
}

/* a search's words cleared (left if typed into), its glass with the focus
again if its field had it */
static void tall_search_clear(struct screen_tall *tall, short index)
{
	struct screen_search *search = &tall->searches[index];

	if (tall_search_editing(tall) && tall->search_editing == index)
	{
		pc_menu_text_field_end(FALSE);
		tall->search_editing = NONE;
	}
	screen_value_set(search->block->value, "");
	if (search->list && (search->list->focused_child == search->field || search->list->focused_child == search->clear))
	{
		search->icon->visible = TRUE;
		tall_focus(search->list, search->icon);
	}
}

/* a band's search's key's picture: left of its word, the cap's or the
picture's advance before it (the keyboard's key, else the controller's
picture: tall_prompt_end's), while its word is shown */
static void tall_search_key_frame(struct screen_tall *tall, struct screen_search const *search, boolean shown)
{
	struct screen_box *box = tall_box_of(tall, search->key), *title = tall_box_of(tall, search->title);
	unsigned short words[MENU_SCREEN_MAXIMUM_TEXT];
	short word, advance;

	if (!search->key || !box || !title)
		return;
	search->key->visible = shown && search->title && search->title->parameters.text_box.text;
	if (!search->key->visible)
		return;
	for (word = 0; search->title->parameters.text_box.text[word] && word < (short)NUMBEROF(words) - 1; word++)
		words[word] = (unsigned short)search->title->parameters.text_box.text[word];
	words[word] = 0;
	word = pc_menu_text_width(search->title, words);
	/* (a controller's picture with a gap of its own after it: its trigger's
	reaches past tall_prompt_end's advance) */
	advance = (short)(tall_prompt_end(search->key_name, "", !halo_keyboard_prompts()) - tall_small_width(" ") +
		(halo_keyboard_prompts() ? 0 : TALL_SEARCH_GAP + 4));
	box->x = (short)(title->x + tall_width(tall, search->title) - word - advance);
	box->at_x = (short)(box->x + (title->at_x - title->x));
	search->key->horizontal_offset = box->at_x;
}

static void tall_searches_frame(struct screen_tall *tall)
{
	long index;

	tall_search_keyboard_frame(tall);

	if (tall_search_editing(tall))
	{
		struct screen_search *search = &tall->searches[tall->search_editing];

		if (!ui_widget_port_hover_focused() &&
			(tall->body->focused_child != search->list || search->list->focused_child != search->field))
		{
			tall_search_end(tall);
		}
	}
	for (index = 0; index < tall->search_count; index++)
	{
		struct screen_search *search = &tall->searches[index];
		char words[MENU_SCREEN_MAXIMUM_TEXT];
		boolean editing = tall->search_editing == index;
		boolean shown;

		boolean usable = tall_shown(tall, search->block);

		tall_binding(tall, search->block->value, words, sizeof(words));
		shown = usable && (editing || words[0]);
		visible_set_safe(search->title, !shown);
		visible_set_safe(search->icon, usable && !shown);
		if (search->list && search->list != tall->titles)
			search->list->visible = usable;
		/* (a touchscreen's bar, lit while the focus is on it) */
		if (search->icon && search->icon->animation.number_of_sprite_frames > 2)
			search->icon->animation.current_frame_index = (short)(tall->body->focused_child == search->list &&
				search->list->focused_child == search->icon);
		visible_set_safe(search->field, shown);
		visible_set_safe(search->clear, shown);
		tall_search_key_frame(tall, search, usable && !shown);
		if (!search->field || !shown)
			continue;
		pc_menu_text_field_show(search->field, words, editing);
		/* (the words typed so far: its value's, filtering as each is typed) */
		if (editing && tall_search_editing(tall))
			screen_value_set(search->block->value, pc_menu_text_field_words());
		/* (words longer than the field: their end shown) */
		{
			wchar_t *text = search->field->parameters.text_box.text;
			short width = (short)(search->field_width_base + tall_wide(search->field_grow, TRUE, FALSE) - 8);

			while (text && text[0] && text[1] && pc_menu_text_width(search->field, (unsigned short const *)text) > width)
				{
				long length = 0;

				while (text[length])
					length++;
				memmove(text, text + 1, length * sizeof(wchar_t));
			}
			search->field->animation.current_frame_index = (short)editing;
		}
	}
	tall_focus_off_hidden(tall->titles);
	for (index = 0; index < tall->search_count; index++)
		tall_focus_off_hidden(tall->searches[index].list);
}

/* whether a box is a widget's or in it */
static boolean tall_box_in(struct screen_tall const *tall, long index, struct widget_instance const *widget)
{
	for (; index != NONE; index = tall->boxes[index].parent)
	{
		if (tall->boxes[index].widget == widget)
			return TRUE;
	}
	return FALSE;
}

/* a pop-up's table in the middle of the screen for as many rows as it
lists: its rows, and its bar under them, moved there as that changes */
static void tall_list_frame(struct screen_tall *tall)
{
	short x, width, top, rows_height, rows_by, bar_by;
	long index, row_index;

	if (!tall->listing)
		return;
	tall_list_place(tall->list_width, tall->view.count, tall->bar && tall->bar_shown, &x, &width, &top,
		&rows_height);
	rows_by = (short)(top - tall->list_top);
	bar_by = (short)(top + rows_height + TALL_LIST_BAR_GAP - tall->list_bar_y);
	tall->list_rows_height = rows_height;
	if (!rows_by && !bar_by)
		return;
	for (index = 0; index < tall->box_count; index++)
	{
		struct screen_box *box = &tall->boxes[index];

		if (tall->empty && box->widget == tall->empty)
		{
			box->y = (short)(box->y + rows_by);
			continue;
		}
		if (tall->bar && tall_box_in(tall, index, tall->bar))
		{
			box->y = (short)(box->y + bar_by);
			continue;
		}
		for (row_index = 0; row_index < tall->row_count; row_index++)
		{
			if (tall->rows[row_index].row && tall_box_in(tall, index, tall->rows[row_index].row))
			{
				box->y = (short)(box->y + rows_by);
				break;
			}
		}
	}
	tall->list_top = top;
	tall->list_bar_y = (short)(tall->list_bar_y + bar_by);
	tall->rows_y = top;
}

/* ---------- the keyboard's own keys (a screen's keys="extended") */

/* (a key stroke's modifiers, as input_xbox.c has them: shift, control, alt) */
#define TALL_KEY_SHIFT_BIT 0
#define TALL_KEY_CONTROL_BIT 1
#define TALL_KEY_ALT_BIT 2
/* (the rows read for a key's move at most: a source's past them passed over) */
#define TALL_KEYS_MAXIMUM_ROWS 512

/* (a key's move of the focus among the rows) */
enum
{
	_tall_keys_none,
	_tall_keys_group_on,
	_tall_keys_group_back,
	_tall_keys_page_on,
	_tall_keys_page_back,
	_tall_keys_first,
	_tall_keys_last
};

/* (a key's code as menu_nav.c names it) */
static int tall_nav_key(short key_code)
{
	if (key_code == _key_tab)
		return MENU_NAV_KEY_TAB;
	if (key_code == _key_page_up)
		return MENU_NAV_KEY_PAGE_UP;
	if (key_code == _key_page_down)
		return MENU_NAV_KEY_PAGE_DOWN;
	if (key_code >= _key_1 && key_code <= _key_9)
		return MENU_NAV_KEY_DIGIT_1 + (key_code - _key_1);
	return MENU_NAV_KEY_OTHER;
}

/* each frame of a screen of the keyboard's own keys while it is the top
screen and nothing is typed into (the console, a chat's line, the on-screen
keyboard, a text field, a search, the screen's chat; its keys passed to it
then: halo_keyboard_menu_keys): Ctrl+Tab and Ctrl+Shift+Tab, Ctrl+Page Down and
Ctrl+Page Up, and Ctrl+1 to 9 (9 the last) its tabs, the tab's do run as
RB's (tall_key); Ctrl+F its first search typed into; Tab and Shift+Tab the next heading's group of its rows or
back, Page Down and Page Up a page of them, Home and End its first row and
its last (tall_rows_frame moves the focus) */
static void tall_keys_poll(struct screen_tall *tall, struct widget_instance *screen)
{
	struct key_stroke key;
	int keyboard = FALSE;

	if (!tall->keys || console_is_active() || network_chat_typing() || keyboard_active() ||
		ui_widget_port_active_screen(screen->local_player_index) != screen ||
		pc_menu_text_field_editing(NULL) || tall_search_editing(tall) ||
		(tall->chat_source && tall->chat_source->typed(&keyboard)))
	{
		return;
	}
	halo_keyboard_menu_keys();
	while (input_get_key(&key))
	{
		int modifiers = (TEST_FLAG(key.modifier_flags, TALL_KEY_SHIFT_BIT) ? MENU_NAV_SHIFT : 0) |
			(TEST_FLAG(key.modifier_flags, TALL_KEY_CONTROL_BIT) ? MENU_NAV_CTRL : 0) |
			(TEST_FLAG(key.modifier_flags, TALL_KEY_ALT_BIT) ? MENU_NAV_ALT : 0);
		int nav = tall_nav_key(key.key_code);
		boolean tabs = tall->strip && tall->strip->visible && tall->tab_count > 0;
		int tab = tabs ? menu_nav_tab_key(nav, modifiers, tall->tab_shown, (int)tall->tab_count) : MENU_NAV_NONE;

		if (modifiers & MENU_NAV_ALT)
			continue;
		/* (Ctrl+F: the screen's first search typed into, as "search next") */
		if ((modifiers & MENU_NAV_CTRL) && key.key_code == _key_f && tall->search_count > 0)
		{
			tall_search_begin(tall, 0);
			break;
		}
		if (tab != MENU_NAV_NONE)
		{
			/* (the keyboard's RB: the first controller's, as its keys'
			buttons are) */
			if (tab != tall->tab_shown)
			{
				tall->keys_tab = (short)tab;
				event_manager_post_button(0, _gamepad_analog_button_black);
			}
			continue;
		}
		if ((modifiers & MENU_NAV_CTRL) || !tall->table)
			continue;
		if (nav == MENU_NAV_KEY_TAB)
			tall->keys_move = (short)(modifiers & MENU_NAV_SHIFT ? _tall_keys_group_back : _tall_keys_group_on);
		else if (nav == MENU_NAV_KEY_PAGE_UP || nav == MENU_NAV_KEY_PAGE_DOWN)
			tall->keys_move = (short)(nav == MENU_NAV_KEY_PAGE_UP ? _tall_keys_page_back : _tall_keys_page_on);
		else if (key.key_code == _key_home || key.key_code == _key_end)
			tall->keys_move = (short)(key.key_code == _key_home ? _tall_keys_first : _tall_keys_last);
	}
}

/* the row (of all, 0 up) a key's move takes the focus to from a row (NONE:
the focus not on the rows), of count the source had: a heading passed over
(each one begins a group), and a row not shown; NONE for none, or in a table
of lanes (its rows' places are the lanes', not a list's) */
static short tall_keys_target(struct screen_tall *tall, short move, short from, short count)
{
	static struct menu_nav_row rows[TALL_KEYS_MAXIMUM_ROWS];
	unsigned short words[MENU_TABLE_TEXT_LENGTH];
	int page = MAX(1, tall->row_count);
	short index, group = 0;

	if (!tall->source || tall->lanes > 1 || count <= 0)
		return NONE;
	count = (short)MIN(count, TALL_KEYS_MAXIMUM_ROWS);
	for (index = 0; index < count; index++)
	{
		boolean heading = tall->source->heading(index, words, MENU_TABLE_TEXT_LENGTH) != 0;
		int state = tall->source->state ? tall->source->state(index) : MENU_TABLE_ROW_PLAIN;

		if (heading && index)
			group++;
		rows[index].kind = heading ? MENU_NAV_HEADING : state == MENU_TABLE_ROW_NONE ? MENU_NAV_HIDDEN : MENU_NAV_ROW;
		rows[index].group = group;
	}
	if (from >= count)
		from = NONE;
	switch (move)
	{
	case _tall_keys_group_on: return (short)menu_nav_group(rows, count, from, 1, FALSE);
	case _tall_keys_group_back: return (short)menu_nav_group(rows, count, from, -1, FALSE);
	case _tall_keys_page_on: return (short)menu_nav_page(rows, count, from, 1, page);
	case _tall_keys_page_back: return (short)menu_nav_page(rows, count, from, -1, page);
	case _tall_keys_first: return (short)menu_nav_first(rows, count);
	case _tall_keys_last: return (short)menu_nav_last(rows, count);
	}
	return NONE;
}

/* the rows: the source's, from its first, each its cells or a heading;
each row's picture normal, focused or chosen */
/* a control cell's place (kind="control") as it is on the screen now
(tall_place's): its left and its width */
static void tall_control_span(struct screen_row_widgets const *row, short column_index, short *left, short *width)
{
	short grow = row->control_grow[column_index];

	*left = (short)(row->control_x[column_index] + tall_wide(row->control_move[column_index], grow != 0, FALSE));
	*width = (short)(row->control_width[column_index] + tall_wide(grow, TRUE, FALSE));
}

/* a control cell's words placed over a part of its place: from x to x +
width (0 up, out of its width at 4:3), growing with it (fixed: none, it
keeps its width, moved as far as the place's right is when it is at the
right) */
static void tall_control_place(struct screen_tall *tall, struct screen_row_widgets const *row, short column_index,
	struct widget_instance *widget, short from, short width, boolean fixed)
{
	struct screen_box *box = tall_box_of(tall, widget);
	short whole = row->control_width[column_index];
	short grow = row->control_grow[column_index];

	if (!box || whole <= 0)
		return;
	box->x = (short)(row->control_x[column_index] + from);
	box->width = width;
	box->dx = (short)(row->control_move[column_index] + (fixed ? (from > 0 ? grow : 0) : (long)grow * from / whole));
	box->dw = (short)(fixed ? 0 : (long)grow * width / whole);
	widget->visible = TRUE;
}

/* whether count segments go in a control's place whole wide: 2 to
MENU_TABLE_CHOICES of them, on a touchscreen each a tap wide at least */
static boolean tall_control_segments_fit(short count, short whole, boolean touch)
{
	if (count < 2 || count > MENU_TABLE_CHOICES)
		return FALSE;
	return !touch || whole / count >= TALL_CONTROL_TAP;
}

/* where x is along a place from left, width wide, in thousandths (0 to
999): NONE, off it */
static short tall_control_thousandths(short x, short left, short width)
{
	if (width <= 0 || x < left || x >= left + width)
		return NONE;
	return (short)PIN((long)(x - left) * 1000 / width, 0, 999);
}

/* where along a row's control cell's segments or bar (between its arrows)
a click or a tap at x (the screen's) is, in thousandths: NONE, not on them */
static short tall_control_at(struct screen_row_widgets const *row, short column_index, short x)
{
	short control = row->control[column_index], left, width;
	short room = (short)(row->control_spin[column_index] ? TALL_ARROWS_ROOM : TALL_CONTROL_ARROW);

	if (control != MENU_TABLE_CONTROL_SEGMENTS && control != MENU_TABLE_CONTROL_BAR)
		return NONE;
	tall_control_span(row, column_index, &left, &width);
	if (control == MENU_TABLE_CONTROL_BAR)
	{
		left = (short)(left + room);
		width = (short)(width - 2 * room);
	}
	return tall_control_thousandths(x, left, width);
}

/* where along a control bar (left, width: between its arrows) a press
from x0 now at x drags its value, in thousandths: NONE until it has moved
MENU_SLIDER_DOUBLE_SLOP from x0 (moved: it has), then held to the bar's ends
past them (a click that wavers a little is the click's, not a drag) */
static short tall_drag_along(short x, short x0, boolean moved, short left, short width)
{
	if (width <= 0 || (!moved && (real)ABS(x - x0) < MENU_SLIDER_DOUBLE_SLOP))
		return NONE;
	return (short)PIN((long)(x - left) * 1000 / width, 0, 999);
}

/* whether a click on a row with a control cell only focuses the row, its
action not run: a bar's (a slider's, or a choice's of numbers) off the bar
and its arrows (side 0, pick NONE), as on its label */
static boolean tall_control_click_focuses(short control, short side, short pick)
{
	return control == MENU_TABLE_CONTROL_BAR && !side && pick == NONE;
}

/* which of a row's control cell's bar's arrows x (the screen's) is on: -1
its left, 1 its right, 0 neither (or no bar); each as wide as the room the
bar keeps for it at its end. A value between its column's arrows
(tall_control_spins) with no bar: its left half its left arrow's, its right
half its right's; one with a mark in their place (menu_table_cell's opens)
none, a click on it its row's */
static short tall_control_arrow(struct screen_row_widgets const *row, short column_index, short x)
{
	short left, width;
	short room = (short)(row->control_spin[column_index] ? TALL_ARROWS_ROOM : TALL_CONTROL_ARROW);

	if (row->control[column_index] != MENU_TABLE_CONTROL_BAR && !row->control_spin[column_index])
		return 0;
	if (row->control_spin[column_index] && row->control_opens[column_index] != MENU_TABLE_OPENS_NONE)
		return 0;
	tall_control_span(row, column_index, &left, &width);
	if (width < 2 * room)
		return 0;
	if (row->control[column_index] != MENU_TABLE_CONTROL_BAR)
		return (short)(x < left || x >= left + width ? 0 : x < left + width / 2 ? -1 : 1);
	if (x >= left && x < left + room)
		return -1;
	if (x >= left + width - room && x < left + width)
		return 1;
	return 0;
}

/* whether a control cell's value is drawn between its column's arrows
(arrows="..."): a bar, or words (a pip's too), in a place wider than the
arrows' room at both ends; never segments, which keep their own look. In a
column without arrows, words with a mark at the right (opens: a list's
burger, a change's revert loop), the mark in the right arrow's place, the
words centred between the arrows' rooms as a spinner's (tall_spin_words_room) */
static boolean tall_control_spins(short control, boolean arrows, boolean words, short whole, short opens)
{
	if (control == MENU_TABLE_CONTROL_SEGMENTS || whole <= 2 * TALL_ARROWS_ROOM)
		return FALSE;
	if (!arrows)
		return control == MENU_TABLE_CONTROL_NONE && words &&
			(opens == MENU_TABLE_OPENS_LIST || opens == MENU_TABLE_OPENS_REVERT);
	return control == MENU_TABLE_CONTROL_BAR || words;
}

/* how wide a spinning control's words' place is in a place whole wide
(tall_control_spins), arrows or a mark at its ends or not: the arrows'
room kept at both, the words centred between them; none in a place
narrower than the two */
static short tall_spin_words_room(short whole)
{
	return (short)MAX(whole - 2 * TALL_ARROWS_ROOM, 0);
}

/* a bar between a column's arrows (tall_control_spins): its fill's end's
corners' radius at value (thousandths), radius the track's: none up to
TALL_BAR_ROUND_FROM of the way along, radius at its end, eased between
(smoothstep, so that the corner starts and ends its change gently) */
static real tall_bar_end_radius(short value, real radius)
{
	real along = (real)value / 1000.0f;

	if (!(radius > 0.0f) || !(along > TALL_BAR_ROUND_FROM))
		return 0.0f;
	if (along >= 1.0f)
		return radius;
	along = (along - TALL_BAR_ROUND_FROM) / (1.0f - TALL_BAR_ROUND_FROM);
	return radius * along * along * (3.0f - 2.0f * along);
}

/* the same bar's grip's left (width wide) about filled, the fill's end,
kept inside the track from x0 to x1 */
static real tall_bar_grip_left(real filled, real x0, real x1, real width)
{
	real half = width * 0.5f;

	if (x1 - x0 < width)
		return (x0 + x1) * 0.5f - half;
	return MIN(MAX(filled, x0 + half), x1 - half) - half;
}

/* whether that grip (from left, width wide) is under the bar's words (half
wide each side of the middle, 0 for none): then its ring alone is drawn,
the words on the bar's own dark */
static boolean tall_bar_grip_hollow(real left, real width, real middle, real half)
{
	return half > 0.0f && left + width > middle - half && left < middle + half;
}

/* a column's arrow's look (side: -1 the left, 1 the right): its picture's
frame, lit (1) on the focused row or under the pointer, dim (0) while the
pointer is on the other (hover, the side a click takes, 0 none); its alpha,
a third at the value's limit on its side and while the pointer is on the
other, a third again for a control not enabled */
static unsigned long tall_arrows_look(short side, short limit, short hover, boolean focused, boolean disabled,
	short *frame)
{
	unsigned long shown = disabled ? 0x55UL : 0xFFUL;

	*frame = (short)(hover ? hover == side : focused);
	return limit == side || hover == -side ? shown / 3 : shown;
}

/* a control cell's frame (kind="control"): the control its source gives
it, segments whose words each fit theirs (on a touchscreen each a tap wide
at least), a bar between its arrows, a pip by its words; FALSE where it has
none or none fits, its words then drawn as a column of words' are. In a
column with arrows (arrows="...", tall_control_spins) a bar, or its words
(a pip's too), centred between the column's arrows, drawn as pictures */
static boolean tall_control_frame(struct screen_tall *tall, struct screen_row_widgets *row, short column_index,
	struct menu_table_cell *cell, boolean focused, boolean disabled)
{
	struct widget_instance *text = row->text[column_index];
	struct widget_instance *const *choices = row->choice[column_index];
	short control = cell->control, count = cell->control_count;
	short width = tall_width(tall, text), choice;
	unsigned short none[1] = { 0 };
	boolean spin;

	if (control == MENU_TABLE_CONTROL_SEGMENTS)
	{
		short each = (short)(count > 0 ? width / count : 0);

		if (!tall_control_segments_fit(count, width, ui_widget_port_touch_menus() != 0))
			control = MENU_TABLE_CONTROL_NONE;
		for (choice = 0; control != MENU_TABLE_CONTROL_NONE && choice < count; choice++)
		{
			if (!choices[choice] ||
				pc_menu_text_width(choices[choice], cell->choices[choice]) > each - 2 * TALL_CONTROL_INSET)
			{
				control = MENU_TABLE_CONTROL_NONE;
			}
		}
	}
	else if (control == MENU_TABLE_CONTROL_BAR)
	{
		if (!choices[2] || width < 4 * TALL_CONTROL_ARROW)
			control = MENU_TABLE_CONTROL_NONE;
	}
	else if (control != MENU_TABLE_CONTROL_PIP)
		control = MENU_TABLE_CONTROL_NONE;
	spin = cell->opens != MENU_TABLE_OPENS_PLAIN && choices[0] && tall_control_spins(control,
		tall->columns[column_index].arrows != NONE,
		cell->text[0] != 0 || cell->opens != MENU_TABLE_OPENS_NONE, width, cell->opens);
	if (spin && control == MENU_TABLE_CONTROL_PIP)
		control = MENU_TABLE_CONTROL_NONE;
	row->control_spin[column_index] = spin;
	row->control_opens[column_index] = (short)(spin ? cell->opens : MENU_TABLE_OPENS_NONE);
	row->control[column_index] = control;
	row->control_count[column_index] = count;
	row->control_value[column_index] = cell->control_value;
	row->control_mark[column_index] = cell->control_mark;
	row->control_limit[column_index] = cell->control_limit;
	row->control_disabled[column_index] = disabled;
	row->control_focused[column_index] = focused;
	for (choice = 0; choice < MENU_TABLE_CHOICES; choice++)
		visible_set_safe(choices[choice], FALSE);
	if (control == MENU_TABLE_CONTROL_NONE && !spin)
		return FALSE;
	/* (no pill or lock by a control) */
	visible_set_safe(row->badge[column_index], FALSE);
	visible_set_safe(row->lock[column_index], FALSE);
	text->visible = TRUE;
	/* (a pip's words by it; none in the place of segments or a bar, whose
	own words are their choices') */
	if (control == MENU_TABLE_CONTROL_PIP)
	{
		short room = (short)(width - TALL_CONTROL_PIP_WIDTH - TALL_CONTROL_PIP_GAP);

		if (cell->fallback[0] && pc_menu_text_width(text, cell->text) > room)
			csmemcpy(cell->text, cell->fallback, sizeof(cell->text));
		row->control_words[column_index] = pc_menu_text_fit(text, cell->text, room);
		tall_color(tall, text, disabled ? tall_plate_dimmed(cell->color ? cell->color : TALL_CELL_COLOR) :
			cell->color);
		return TRUE;
	}
	row->control_words[column_index] = pc_menu_text_fit(text, none, width);
	/* (segments' words, each centred in its own, the chosen one's light) */
	if (control == MENU_TABLE_CONTROL_SEGMENTS)
	{
		for (choice = 0; choice < count; choice++)
		{
			short from = (short)((long)width * choice / count);
			short to = (short)((long)width * (choice + 1) / count);
			unsigned long color = choice == cell->control_value ? TALL_CONTROL_WORDS : TALL_CONTROL_WORDS_BLUE;

			tall_control_place(tall, row, column_index, choices[choice], from, (short)(to - from), FALSE);
			pc_menu_text_fit(choices[choice], cell->choices[choice], (short)((to - from) - 2 * TALL_CONTROL_INSET));
			tall_color(tall, choices[choice], disabled ? tall_plate_dimmed(color) : color);
		}
		return TRUE;
	}
	/* (words between the column's arrows, centred; its shorter words where
	its own would be cut short; a page's none, its mark alone saying it
	opens one) */
	if (control == MENU_TABLE_CONTROL_NONE)
	{
		/* (a mark at the right with no arrows: the words centred between
		the arrows' rooms all the same, as a spinner's) */
		short room = tall_spin_words_room(width);

		if (cell->opens == MENU_TABLE_OPENS_PAGE)
			cell->text[0] = 0;
		if (cell->fallback[0] && pc_menu_text_width(choices[0], cell->text) > room)
			csmemcpy(cell->text, cell->fallback, sizeof(cell->text));
		tall_control_place(tall, row, column_index, choices[0], TALL_ARROWS_ROOM,
			tall_spin_words_room(row->control_width[column_index]), FALSE);
		pc_menu_text_fit(choices[0], cell->text, room);
		tall_color(tall, choices[0], disabled ? tall_plate_dimmed(TALL_CONTROL_WORDS) : TALL_CONTROL_WORDS);
		return TRUE;
	}
	/* (a bar's value centred on it, its arrows at its ends, an end's a
	third as bright at its limit: the column's arrows' pictures, else
	words' arrows) */
	{
		short base = row->control_width[column_index];
		short room = (short)(spin ? TALL_ARROWS_ROOM : TALL_CONTROL_ARROW);
		unsigned short arrow[2] = { 0, 0 };

		tall_control_place(tall, row, column_index, choices[0], room, (short)(base - 2 * room), FALSE);
		pc_menu_text_fit(choices[0], cell->text, (short)(width - 2 * room - 2 * TALL_CONTROL_INSET));
		tall_color(tall, choices[0], disabled ? tall_plate_dimmed(TALL_CONTROL_WORDS) : TALL_CONTROL_WORDS);
		for (choice = 1; choice <= 2 && !spin; choice++)
		{
			unsigned long color = cell->control_limit == (choice == 1 ? -1 : 1) ?
				tall_plate_dimmed(TALL_CONTROL_WORDS_BLUE) : TALL_CONTROL_WORDS_BLUE;

			arrow[0] = (unsigned short)(choice == 1 ? 0x2039 : 0x203A);
			tall_control_place(tall, row, column_index, choices[choice], (short)(choice == 1 ? 0 :
				base - TALL_CONTROL_ARROW), TALL_CONTROL_ARROW, TRUE);
			pc_menu_text_fit(choices[choice], arrow, TALL_CONTROL_ARROW);
			tall_color(tall, choices[choice], disabled ? tall_plate_dimmed(color) : color);
		}
	}
	return TRUE;
}

/* whether a place on the screen is over a table of scroll="pixel"'s rows
window: across its first row, from the window's top to its foot */
static boolean tall_rows_over(struct screen_tall *tall, short x, short y)
{
	struct screen_box *box = tall->row_count ? tall_box_of(tall, tall->rows[0].row) : NULL;

	return box && x >= box->at_x && x < box->at_x + tall_width(tall, tall->rows[0].row) && y >= tall->rows_y &&
		y < tall_rows_bottom(tall);
}

/* whether a place on the screen is over a heading row's words where that
heading is the way back (its back): its row's height, its words' width and
the detail's frame's pad either side */
static boolean tall_heading_back_at(struct screen_tall *tall, struct screen_row_widgets const *row, short x, short y)
{
	struct screen_box const *band, *words;
	real left, top, width;

	if (!row->back || !row->row || !row->row->visible || !row->heading || !row->heading->visible ||
		!row->heading->parameters.text_box.text)
		return FALSE;
	band = tall_box_of(tall, row->row);
	words = tall_box_of(tall, row->heading);
	if (!band || !words)
		return FALSE;
	if (tall->scrolls && !tall_rows_over(tall, x, y))
		return FALSE;
	width = (real)pc_menu_text_width(row->heading, (unsigned short const *)row->heading->parameters.text_box.text);
	left = (real)words->at_x;
	top = (real)(band->at_y - tall->shift);
	return (real)x >= left - TALL_DETAIL_FRAME_PAD && (real)x < left + width + TALL_DETAIL_FRAME_PAD &&
		(real)y >= top && (real)y < top + (real)tall->row_height;
}

#define TALL_WHEEL_MOST_ROWS 5

/* a desktop wheel's notches (down positive) over a table of
scroll="pixel"'s rows, as its source's wheel takes them: each notch its
wheel=""'s rows (1 to TALL_WHEEL_MOST_ROWS; under 1, 1) */
static float tall_wheel_rows(float notches, long rows)
{
	return notches * (float)MIN(MAX(rows, 1), TALL_WHEEL_MOST_ROWS);
}

/* whether a place on the screen is over a table's tab strip's tabs (cut
to the room between its keys where they are: tall_tabs_window): the wheel
there is the strip's, scrolling no rows */
static boolean tall_tabs_over(struct screen_tall *tall, short x, short y)
{
	short left = 0, right = 0, top = 0, from, to;
	boolean any = FALSE;
	long index;

	if (!tall->strip || !tall->strip->visible)
		return FALSE;
	for (index = 0; index < tall->tab_count; index++)
	{
		struct screen_box *box = tall_box_of(tall, tall->tab_widgets[index]);

		if (!box || !tall->tab_widgets[index]->visible)
			continue;
		if (!any || box->at_x < left)
			left = box->at_x;
		if (!any || box->at_x + tall_width(tall, tall->tab_widgets[index]) > right)
			right = (short)(box->at_x + tall_width(tall, tall->tab_widgets[index]));
		top = box->at_y;
		any = TRUE;
	}
	if (any && tall_tabs_window(tall, &from, &to))
	{
		left = MAX(left, from);
		right = MIN(right, to);
	}
	return any && x >= left && x < right && y >= top && y < top + TALL_TAB_HEIGHT;
}

/* whether the desktop wheel at a place scrolls a table of scroll="pixel"'s
view: over its rows; a table with a wheel="", anywhere on its screen but its
tabs (tall_tabs_over), as Custom Edition parity's GOAT Settings' list did */
static boolean tall_wheel_scrolls(boolean over_rows, boolean over_tabs, char const *wheel)
{
	return over_rows || (wheel != NULL && !over_tabs);
}

/* a table row's frame: none a heading's; 2 the chosen row's while marked;
1 the engine's focus on a table that does not scroll (one of
scroll="pixel" keeps its focus on the chosen row's slot, or on the nearest
end's while the wheel has it out of sight, no row to mark then); else 0 */
static short tall_row_frame(boolean heading, boolean marked, boolean focused, boolean scrolls)
{
	return (short)(heading ? 0 : marked ? 2 : focused && !scrolls ? 1 : 0);
}

/* whether a table's row (its slot on the table, the engine's focus on it or
not) has the focused plate: the engine's focus's, but on a table of
scroll="pixel" only while that slot holds the chosen row (first: the row
in the first slot), none while the wheel has the chosen row out of sight */
static boolean tall_plate_focus(boolean focus_here, short slot, short first, short chosen, boolean scrolls)
{
	return focus_here && (!scrolls || (short)(first + slot) == chosen);
}

/* a table of scroll="pixel"'s thumb, in the screen's units: its x, its top
along its track (the rows window, from its top), its height and the
track's; FALSE while its rows fit in the window (no thumb) */
static boolean tall_thumb_place(struct screen_tall *tall, real *x, real *top, real *height, real *track)
{
	struct menu_table_view const *view = &tall->view;
	struct screen_box *box = tall->row_count ? tall_box_of(tall, tall->rows[0].row) : NULL;
	real most = view->content - view->window;

	if (!tall->scrolls || !box || view->step <= 0.0f || most <= 0.0f)
		return FALSE;
	*track = view->window;
	*height = MAX(TALL_THUMB_LEAST, *track * view->window / view->content);
	*top = (*track - *height) * PIN(view->offset / most, 0.0f, 1.0f);
	*x = (real)(box->at_x + tall_width(tall, tall->rows[0].row)) + TALL_THUMB_GAP;
	return TRUE;
}

/* whether the pointer (pointer_x, and along: its y from the track's top) is
on a table of scroll="pixel"'s thumb at x or its grip: from TALL_THUMB_GAP
left of it to TALL_THUMB_GRIP right of its drawn width, along its track */
static boolean tall_thumb_on(real x, real track, real pointer_x, real along)
{
	return pointer_x >= x - TALL_THUMB_GAP && pointer_x < x + TALL_THUMB_WIDTH + TALL_THUMB_GRIP &&
		along >= 0.0f && along < track;
}

/* a thumb's growth (wide, 0 to 1) a frame on, toward 1 while it is on
(wanted) and 0 while not, elapsed milliseconds after the last: the whole
way in TALL_THUMB_GROW_MS, at once for no time known */
static real tall_thumb_grow(real wide, boolean wanted, long elapsed)
{
	real want = wanted ? 1.0f : 0.0f;
	real step = elapsed > 0 ? (real)elapsed / TALL_THUMB_GROW_MS : 1.0f;

	return want > wide ? MIN(want, wide + step) : MAX(want, wide - step);
}

/* the autoscroll's speed, units a second (+ down), for the pointer from
units away from its anchor (+ below): none within TALL_AUTO_DEAD */
static real tall_auto_speed(short from)
{
	real past = (real)(from > TALL_AUTO_DEAD ? from - TALL_AUTO_DEAD : from < -TALL_AUTO_DEAD ?
		from + TALL_AUTO_DEAD : 0);

	return PIN(past * TALL_AUTO_RATE, -TALL_AUTO_MOST, TALL_AUTO_MOST);
}

/* a table of scroll="pixel"'s autoscroll, as a browser's: the middle button
pressed over its rows or its thumb starts it, the view running toward the
pointer's side of the anchor the press left, faster further from it, until
the middle button or the left is pressed again (that press taken) or the
rows fit. Before tall_thumb_frame and tall_slider_drag, whose presses a
left press that stops it is not */
static void tall_autoscroll_frame(struct screen_tall *tall, struct menu_table_view const *view)
{
	short pointer_x, pointer_y, click_x, click_y;
	boolean held = FALSE;
	boolean read = ui_widget_port_pointer_place(&pointer_x, &pointer_y, &held);
	real x, top, height, track;

	if (!tall_thumb_place(tall, &x, &top, &height, &track))
	{
		tall->auto_on = FALSE;
		(void)ui_widget_port_take_middle();
		return;
	}
	if (ui_widget_port_take_middle())
	{
		if (tall->auto_on)
			tall->auto_on = FALSE;
		else if (read && (tall_rows_over(tall, pointer_x, pointer_y) ||
			tall_thumb_on(x, track, (real)pointer_x, (real)(pointer_y - tall->rows_y))))
		{
			tall->auto_on = TRUE;
			tall->auto_x = pointer_x;
			tall->auto_y = pointer_y;
		}
	}
	if (tall->auto_on && (ui_widget_port_take_click(&click_x, &click_y) | (read && held)))
	{
		tall->auto_on = FALSE;
		tall->pointer_was_held = TRUE;
		tall->drag_was_held = TRUE;
		return;
	}
	if (tall->auto_on && view->elapsed > 0)
	{
		real speed = tall_auto_speed((short)(pointer_y - tall->auto_y));

		if (speed != 0.0f)
			tall->source->scroll_to(view->offset + speed * (real)view->elapsed / 1000.0f);
	}
}

/* a table of scroll="pixel"'s thumb taken by a left press on it or on its
track (the thumb's middle then under the pointer), then dragged until let
go: the view put where the thumb is (its source's scroll_to) */
static void tall_thumb_frame(struct screen_tall *tall, struct menu_table_view const *view)
{
	short pointer_x, pointer_y;
	boolean held = FALSE;
	boolean read = ui_widget_port_pointer_place(&pointer_x, &pointer_y, &held);
	boolean pressed = read && held && !tall->pointer_was_held;
	real x, top, height, track, range;

	tall->pointer_was_held = read && held;
	if (!tall_thumb_place(tall, &x, &top, &height, &track))
	{
		tall->thumb_held = FALSE;
		tall->thumb_wide = 0.0f;
		return;
	}
	/* (wider while the pointer is on it or its grip, or it is held) */
	tall->thumb_wide = tall_thumb_grow(tall->thumb_wide, tall->thumb_held || (read &&
		tall_thumb_on(x, track, (real)pointer_x, (real)(pointer_y - tall->rows_y))), view->elapsed);
	if (!read || !held)
	{
		tall->thumb_held = FALSE;
		return;
	}
	if (!tall->thumb_held)
	{
		real along = (real)(pointer_y - tall->rows_y);

		/* (pressed there: not a press that began elsewhere and came) */
		if (!pressed || !tall_thumb_on(x, track, (real)pointer_x, along))
			return;
		tall->thumb_held = TRUE;
		tall->thumb_y0 = pointer_y;
		tall->thumb_top0 = along >= top && along < top + height ? top : along - height / 2.0f;
	}
	range = track - height;
	if (range > 0.0f)
		tall->source->scroll_to(PIN(tall->thumb_top0 + (real)(pointer_y - tall->thumb_y0), 0.0f, range) / range *
			(view->content - view->window));
}

/* a table of scroll="pixel"'s control bar (a slider's, a choice's of
numbers) pressed on the bar and held: its value follows the pointer along
the bar, past its ends too, until the button is let go (its source's drag);
a press anywhere else, or on the thumb, drags nothing; nor while a pop-up
is over the screen (on_top FALSE: the bar under it is not the player's to
see) */
static void tall_slider_drag(struct screen_tall *tall, struct menu_table_view const *view, boolean on_top)
{
	short x, y, slot, left, width, pick;
	boolean held = FALSE;
	boolean read = ui_widget_port_pointer_place(&x, &y, &held);
	boolean pressed = read && held && !tall->drag_was_held;

	tall->drag_was_held = read && held;
	if (!read || !held || tall->thumb_held || !on_top)
	{
		tall->drag_index = NONE;
		return;
	}
	if (pressed)
	{
		tall->drag_index = NONE;
		tall->drag_x0 = x;
		tall->drag_moved = FALSE;
		for (slot = 0; tall_rows_over(tall, x, y) && slot < tall->row_count; slot++)
		{
			struct screen_row_widgets const *row = &tall->rows[slot];
			struct screen_box *box = row->row ? tall_box_of(tall, row->row) : NULL;
			short column_index;

			if (!box || !row->row->visible || y < box->at_y - tall->shift ||
				y >= box->at_y - tall->shift + tall->row_height)
			{
				continue;
			}
			for (column_index = 0; column_index < tall->column_count; column_index++)
			{
				if (row->control[column_index] == MENU_TABLE_CONTROL_BAR &&
					tall_control_at(row, column_index, x) != NONE)
				{
					tall->drag_index = (short)(view->first + slot);
					tall->drag_column = column_index;
				}
			}
			break;
		}
	}
	slot = (short)(tall->drag_index - view->first);
	if (tall->drag_index == NONE || slot < 0 || slot >= tall->row_count)
		return;
	{
		struct screen_row_widgets const *row = &tall->rows[slot];
		short room = (short)(row->control_spin[tall->drag_column] ? TALL_ARROWS_ROOM : TALL_CONTROL_ARROW);

		tall_control_span(row, tall->drag_column, &left, &width);
		pick = tall_drag_along(x, tall->drag_x0, tall->drag_moved, (short)(left + room), (short)(width - 2 * room));
	}
	if (pick == NONE)
		return;
	tall->drag_moved = TRUE;
	tall->source->drag(tall->drag_index, pick);
}

/* a table of scroll="pixel"'s thumb, drawn with its body, under its rows */
static void tall_thumb_draw(struct screen_tall *tall, struct widget_instance const *body, point2d offset)
{
	struct screen_box *box = tall_box_of(tall, body);
	real x, top, height, track, base;

	if (!box || !tall_thumb_place(tall, &x, &top, &height, &track))
		return;
	base = (real)(offset.y + body->vertical_offset - box->at_y + tall->rows_y);
	menu_shape_caret((real)(offset.x + body->horizontal_offset - box->at_x) + x, base, base + track, TALL_THUMB_WIDTH,
		TALL_TRACK_COLOR);
	menu_shape_caret((real)(offset.x + body->horizontal_offset - box->at_x) + x, base + top, base + top + height,
		TALL_THUMB_WIDTH + (TALL_THUMB_WIDE - TALL_THUMB_WIDTH) * tall->thumb_wide, TALL_THUMB_COLOR);
}

/* a table of scroll="pixel"'s rows after they are placed: drawn up by the
view's shift, and each row's words and pictures faded by how much of it is
past the window's top or foot (its plate and controls fade by their band,
tall_rounded) */
/* a widget moved right by in, if any */
static void tall_indent_by(struct widget_instance *widget, short in)
{
	if (widget)
		widget->horizontal_offset = (short)(widget->horizontal_offset + in);
}

/* how far a row's labels move from their column's place, the plates'
cells' left (a table's columns start there, pins or not): a heading's
words none; a label under a heading in a table of indent the indent, its
pin mark in the indent's room; any other label past its pin marks' room
(pin_room, none without pins), so the labels stay in line */
static short tall_row_in(short indent, short pin_room, boolean heading, boolean under)
{
	if (heading)
		return 0;
	return (short)(under && indent ? indent : pin_room);
}

/* a plate's pin mark's place past the plates' cells' left: its label's in
(tall_row_in) less the pins' room, the mark in that room before the words */
static short tall_pin_in(short in)
{
	return (short)(in - TALL_PLATE_PIN_ROOM);
}

/* a table's rows moved from where tall_place put them this frame, each by
its in (tall_row_in): a heading's words, and a label's (a strong cell's
words, its pill and its lock); and any cell's words with a swatch past it */
static void tall_rows_indent(struct screen_tall *tall)
{
	long index, column_index;

	for (index = 0; tall->table && index < tall->row_count; index++)
	{
		struct screen_row_widgets *row = &tall->rows[index];

		if (!row->row || !row->row->visible)
			continue;
		for (column_index = 0; column_index < tall->column_count; column_index++)
		{
			if (row->swatch[column_index])
				tall_indent_by(row->text[column_index], TALL_SWATCH_ROOM);
		}
		if (!row->in)
			continue;
		/* (a heading's words stay at the cells' left, its in none) */
		if (row->headed)
			continue;
		for (column_index = 0; column_index < tall->column_count; column_index++)
		{
			if (tall->columns[column_index].block->cell != MENU_SCREEN_CELL_STRONG)
				continue;
			tall_indent_by(row->text[column_index], row->in);
			tall_indent_by(row->badge[column_index], row->in);
			tall_indent_by(row->lock[column_index], row->in);
		}
	}
}

static void tall_rows_scroll(struct screen_tall *tall)
{
	short index;
	short low = tall->rows_y, high = tall_rows_bottom(tall);

	tall->shift = (short)(tall->view.shift + 0.5f);
	for (index = 0; index < tall->row_count; index++)
	{
		struct widget_instance *row = tall->rows[index].row;
		struct screen_box *box = row ? tall_box_of(tall, row) : NULL;
		short top, past;

		if (!box)
			continue;
		row->vertical_offset = (short)(row->vertical_offset - tall->shift);
		top = (short)(box->at_y - tall->shift);
		past = (short)MAX(MAX(low - top, top + tall->row_height - high), 0);
		row->alpha_modifier = PIN(1.0f - (real)past / (real)MAX(tall->row_height, 1), 0.0f, 1.0f);
	}
}

/* a row of a table of scroll="pixel" about to be drawn (at offset, its
parent's place): its cut to the rows window, with the window's place kept
for its shapes' band (tall_rounded) until it is drawn */
static struct
{
	boolean on;
	real low, high;
} tall_band;

static boolean tall_rows_cut(struct screen_tall *tall, struct widget_instance const *widget, point2d offset,
	rectangle2d *cut)
{
	struct screen_box *box, *parent;
	short index, top;

	if (!tall->scrolls || !widget)
		return FALSE;
	for (index = 0; index < tall->row_count && tall->rows[index].row != widget; index++)
		;
	if (index >= tall->row_count || !(box = tall_box_of(tall, widget)))
		return FALSE;
	parent = box->parent != NONE ? &tall->boxes[box->parent] : NULL;
	top = (short)(offset.y + tall->rows_y - (parent ? parent->at_y : 0));
	cut->x0 = SHORT_MIN;
	cut->x1 = SHORT_MAX;
	cut->y0 = (short)(top - TALL_ROWS_CUT_OVER);
	cut->y1 = (short)(top + tall_rows_bottom(tall) - tall->rows_y + TALL_ROWS_CUT_OVER);
	tall_band.on = TRUE;
	tall_band.low = (real)cut->y0;
	tall_band.high = (real)cut->y1;
	return TRUE;
}

static void tall_rows_frame(struct screen_tall *tall, struct widget_instance *screen)
{
	struct menu_table_view *view = &tall->view;
	boolean touch = ui_widget_port_touch_menus() != 0;
	long index, column_index;
	short focused = NONE;
	short headed = NONE;

	short want = NONE, first_was = view->first, listed_was = 0;

	for (index = 0; index < tall->row_count; index++)
	{
		if (tall->rows[index].row && tall->body->focused_child == tall->rows[index].row)
			focused = (short)index;
	}
	/* (a key's move, from the row focused last frame among the rows the
	source had then: tall_keys_poll) */
	if (tall->keys_move != _tall_keys_none)
	{
		listed_was = (short)MIN(tall->row_count, MAX(0, view->count - first_was));
		want = tall_keys_target(tall, tall->keys_move, focused == NONE ? NONE : (short)(first_was + focused),
			view->count);
		tall->keys_move = _tall_keys_none;
	}
	memset(view, 0, sizeof(*view));
	view->screen = screen;
	view->shown = tall->row_count;
	view->focused = focused;
	view->hover = ui_widget_port_hover_focused();
	view->titles = tall->titles && tall->titles->visible;
	view->lanes = tall->lanes;
	view->chosen = NONE;
	view->focus = NONE;
	view->pointer = -1.0f;
	/* (a table of scroll="pixel": its pitch, its window, the time since the
	last frame, and the pointer's y in the window while the pointer moved
	the focus last) */
	if (tall->scrolls)
	{
		unsigned long now = ui_widget_port_milliseconds();
		short pointer_x, pointer_y;
		boolean held;

		view->step = (float)tall->row_step;
		view->window = (float)(tall_rows_bottom(tall) - tall->rows_y);
		view->elapsed = tall->frame_at ? (long)MIN(now - tall->frame_at, 1000UL) : 0;
		tall->frame_at = now;
		if (ui_widget_port_pointer_place(&pointer_x, &pointer_y, &held) && ui_widget_port_pointer_focused() &&
			!tall->thumb_held && tall_rows_over(tall, pointer_x, pointer_y))
		{
			view->pointer = (float)(pointer_y - tall->rows_y);
		}
	}
	view->want = NONE;
	/* (the row a key moved to: focused, on the table; else asked of the
	source, the row at the table's end that way focused for one that does
	not scroll to it) */
	if (want != NONE && listed_was > 0)
	{
		if (want < first_was || want >= first_was + listed_was)
		{
			view->want = want;
			focused = want < first_was ? 0 : (short)(listed_was - 1);
		}
		else
			focused = (short)(want - first_was);
		if (tall->rows[focused].row)
		{
			if (focused != view->focused)
				ui_play_audio_feedback_sound(TALL_SOUND_CURSOR);
			view->focused = focused;
			tall_focus(tall->body, tall->rows[focused].row);
		}
	}
	if (tall->source)
		tall->source->update(view);
	if (tall->scrolls && tall->source->scroll_to)
	{
		tall_autoscroll_frame(tall, view);
		tall_thumb_frame(tall, view);
	}
	if (tall->scrolls && tall->source->drag)
		tall_slider_drag(tall, view, ui_widget_port_active_screen(screen->local_player_index) == screen);
	if (view->focus != NONE && view->focus >= 0 && view->focus < tall->row_count && tall->rows[view->focus].row)
	{
		tall->rows[view->focus].row->visible = TRUE;
		tall_focus(tall->body, tall->rows[view->focus].row);
	}
	if (view->focus_titles && tall->titles && tall->titles->visible)
		tall_focus(tall->body, tall->titles);
	if (tall->lanes > 1)
		tall_lanes_frame(tall);
	/* (a table of indent's first heading: the rows after it are under it) */
	if (tall->table && tall->table->indent && tall->lanes < 2 && tall->source)
	{
		unsigned short heading_words[MENU_TABLE_TEXT_LENGTH];
		short row_index;

		for (row_index = 0; row_index < view->count && headed == NONE; row_index++)
		{
			if (tall->source->heading(row_index, heading_words, MENU_TABLE_TEXT_LENGTH))
				headed = row_index;
		}
	}
	for (index = 0; index < tall->row_count; index++)
	{
		struct screen_row_widgets *row = &tall->rows[index];
		short row_index = (short)(view->first + index);
		unsigned short words[MENU_TABLE_TEXT_LENGTH];
		boolean heading;
		boolean row_focused = tall_plate_focus(tall->body->focused_child == row->row, (short)index, view->first,
			view->chosen, tall->scrolls && tall->lanes < 2);
		boolean disabled = FALSE;
		int state = MENU_TABLE_ROW_PLAIN;

		if (!row->row)
			continue;
		/* (a table of lanes': every place its own row, shown while the
		source has a row there; a row marked framed, the brighter with the
		focus) */
		if (tall->lanes > 1)
			row_index = (short)index;
		if (tall->source && tall->source->state && row_index < view->count)
			state = tall->source->state(row_index);
		row->row->visible = row_index < view->count && state != MENU_TABLE_ROW_NONE;
		row->row->disabled = !row->row->visible;
		if (!row->row->visible)
			continue;
		heading = tall->lanes < 2 && tall->source && tall->source->heading(row_index, words, MENU_TABLE_TEXT_LENGTH);
		visible_set_safe(row->heading, heading);
		row->headed = heading;
		row->back = heading && tall->source->heading_click && tall->source->heading_click(row_index, 0);
		row->under = !heading && headed != NONE && row_index > headed;
		row->in = tall->table ? tall_row_in(tall->table->indent, (short)(tall->plates && tall->table->pin_action ?
			TALL_PLATE_PIN_ROOM : 0), heading, row->under) : 0;
		row->edited = 0;
		row->pin = 0;
		row->pinnable = FALSE;
		disabled = FALSE;
		/* (the game chosen marked while the focus is on the rows, the
		pointer's or the keyboard's; with a controller's prompts not while
		it is on another block, which alone looks focused then) */
		row->row->animation.current_frame_index = tall_row_frame(heading, row_index == view->chosen &&
			(focused != NONE || view->hover || halo_keyboard_prompts() || ui_widget_port_pointer_focused()),
			row_focused, tall->scrolls);
		if (tall->lanes > 1)
			row->row->animation.current_frame_index = (short)((state == MENU_TABLE_ROW_MARKED ? 2 : 0) + row_focused);
		if (heading)
		{
			pc_menu_text_fit(row->heading, words, tall_width(tall, row->heading));
			/* (dimmer than the rows under it, a section's label, not a row) */
			tall_color(tall, row->heading, tall->plates ? tall_plate_heading(tall->table->rest) : TALL_HEADING_COLOR);
			/* (the way back's words white while the pointer is over them:
			a click there goes back) */
			if (row->back)
			{
				short pointer_x, pointer_y;
				boolean held;

				if (ui_widget_port_pointer_place(&pointer_x, &pointer_y, &held) && ui_widget_port_pointer_focused() &&
					tall_heading_back_at(tall, row, pointer_x, pointer_y))
					tall_color(tall, row->heading, 0xFFFFFFFFUL);
			}
		}
		for (column_index = 0; column_index < tall->column_count; column_index++)
		{
			struct screen_column const *column = &tall->columns[column_index];
			struct menu_table_cell cell;
			short width, drawn, room = 0, pill = 0, x;
			struct screen_box *box;

			row->symbol_fill[column_index] = 0;
			row->swatch[column_index] = 0;
			row->control[column_index] = MENU_TABLE_CONTROL_NONE;
			row->control_spin[column_index] = FALSE;
			row->control_opens[column_index] = MENU_TABLE_OPENS_NONE;
			if (heading)
			{
				short choice;

				visible_set_safe(row->text[column_index], FALSE);
				visible_set_safe(row->badge[column_index], FALSE);
				visible_set_safe(row->lock[column_index], FALSE);
				visible_set_safe(row->picture[column_index], FALSE);
				for (choice = 0; choice < MENU_TABLE_CHOICES; choice++)
					visible_set_safe(row->choice[column_index][choice], FALSE);
				continue;
			}
			memset(&cell, 0, sizeof(cell));
			cell.frame = NONE;
			cell.speaker = NONE;
			cell.control_value = NONE;
			cell.control_mark = NONE;
			if (tall->source)
				tall->source->cell(row_index, column->block->id, row_focused, &cell);
			/* (a row's marks, its first cell's) */
			if (column_index == 0)
			{
				row->edited = cell.edited;
				row->pin = tall->table->pin_action ? tall_plate_pin_mark(cell.pin, row_focused) : 0;
				row->pinnable = tall->table->pin_action && cell.pin != 0;
				disabled = cell.disabled != 0;
			}
			if (row->picture[column_index])
			{
				row->picture[column_index]->visible = cell.frame != NONE;
				row->picture[column_index]->animation.current_frame_index = (short)MAX(cell.frame, 0);
			}
			if (!row->text[column_index])
				continue;
			/* (its words a field being typed into: its row's, drawn directly in
			place of any control or arrows) */
			if (cell.editing && pc_menu_text_field_editing(NULL))
			{
				short choice;

				row->control[column_index] = MENU_TABLE_CONTROL_NONE;
				row->control_spin[column_index] = FALSE;
				row->control_opens[column_index] = MENU_TABLE_OPENS_NONE;
				for (choice = 0; choice < MENU_TABLE_CHOICES; choice++)
					visible_set_safe(row->choice[column_index][choice], FALSE);
				visible_set_safe(row->badge[column_index], FALSE);
				visible_set_safe(row->lock[column_index], FALSE);
				row->text[column_index]->visible = TRUE;
				pc_menu_text_field_show(row->text[column_index], "", TRUE);
				tall_color(tall, row->text[column_index], 0xFFFFFFFFUL);
				continue;
			}
			/* (a control cell's control; where it has none or none fits, its
			words, as a column of words') */
			if (column->block->cell == MENU_SCREEN_CELL_CONTROL &&
				tall_control_frame(tall, row, column_index, &cell, row_focused,
					cell.disabled != 0 || (tall->plates && disabled)))
			{
				continue;
			}
			row->text[column_index]->visible = TRUE;
			width = tall_width(tall, row->text[column_index]);
			/* (a label under a heading: in by its row's in) */
			if (row->in > 0 && column->block->cell == MENU_SCREEN_CELL_STRONG)
				width = (short)(width - row->in);
			/* (a swatch's room before the words: tall_rows_indent) */
			row->swatch[column_index] = cell.swatch;
			if (cell.swatch)
				width = (short)(width - TALL_SWATCH_ROOM);
			/* (room after the words for its pill and its lock) */
			if (row->badge[column_index] && cell.badge[0])
			{
				pill = tall_badge_width(tall->table->badge, (short)pc_menu_text_width(row->badge[column_index],
					cell.badge));
				room = (short)(pill + TALL_BADGE_GAP);
			}
			if (cell.lock)
				room = (short)(room + TALL_LOCK_WIDTH + TALL_BADGE_GAP);
			/* (its shorter words where its own would be cut short) */
			if (cell.fallback[0] && pc_menu_text_width(row->text[column_index], cell.text) > width - room)
				csmemcpy(cell.text, cell.fallback, sizeof(cell.text));
			drawn = pc_menu_text_fit(row->text[column_index], cell.text, (short)(width - room));
			if (column->block->cell == MENU_SCREEN_CELL_SYMBOL)
			{
				row->symbol_fill[column_index] = cell.fill;
				row->symbol_shape[column_index] = cell.frame;
				row->symbol_width[column_index] = drawn;
			}
			if (cell.speaker != NONE)
				pc_menu_speaker_note(row->text[column_index], cell.speaker);
			{
				unsigned long color = cell.color ? cell.color :
					column->block->cell == MENU_SCREEN_CELL_STRONG ? 0xFFFFFFFFUL : 0;

				/* (a table of plates of rest="none"'s, Custom Edition's
				blue at rest) */
				if (tall->plates)
					color = tall_plate_words(tall->table->rest, column->block->cell == MENU_SCREEN_CELL_STRONG,
						row->row->animation.current_frame_index, cell.color);

				/* (a row not enabled's words, toward its plate) */
				if (tall->plates && disabled)
					color = tall_plate_dimmed(color ? color : TALL_CELL_COLOR);
				tall_color(tall, row->text[column_index], color);
			}
			box = tall_box_of(tall, row->text[column_index]);
			x = (short)(box->x + drawn + TALL_BADGE_GAP);
			if (row->badge[column_index])
			{
				char badge[MENU_TABLE_BADGE_LENGTH * 3];
				long letter;

				for (letter = 0; letter < MENU_TABLE_BADGE_LENGTH - 1 && cell.badge[letter]; letter++)
					badge[letter] = (char)cell.badge[letter];
				badge[letter] = 0;
				row->badge[column_index]->visible = room && cell.badge[0];
				tall_text_set(row->badge[column_index], badge);
				tall_box_of(tall, row->badge[column_index])->x = x;
				if (tall->table->badge == MENU_SCREEN_BADGE_CAPSULE && pill)
					tall_box_of(tall, row->badge[column_index])->width = pill;
				row->badge[column_index]->animation.current_frame_index = 0;
				if (cell.badge[0])
					x = (short)(x + pill + TALL_BADGE_GAP);
			}
			if (row->lock[column_index])
			{
				row->lock[column_index]->visible = cell.lock != 0;
				tall_box_of(tall, row->lock[column_index])->x = (short)(x - 2);
				row->lock[column_index]->animation.current_frame_index = 1;
			}
			/* (a ping's bars before its number, if both fit) */
			if (column->block->cell == MENU_SCREEN_CELL_PING && row->picture[column_index])
				row->picture[column_index]->visible = cell.frame != NONE &&
					drawn + TALL_BARS_GAP + TALL_BARS_WIDTH <= width;
		}
		(void)touch;
	}
	/* (the words for no rows) */
	if (tall->empty)
	{
		char text[MENU_SCREEN_MAXIMUM_TEXT * 2];
		unsigned short wide_text[MENU_SCREEN_MAXIMUM_TEXT * 2];

		tall->empty->visible = view->count == 0;
		if (!view->count)
		{
			tall_text(tall, tall->table->empty, text, sizeof(text));
			tall_utf16(text, wide_text, NUMBEROF(wide_text));
			pc_menu_text_wrap(tall->empty, wide_text, tall_width(tall, tall->empty), 3);
		}
	}
	/* (its button: shown as its if says, the focus on it as it comes, as
	there is no row, but for the titles' while a search is typed into) */
	if (tall->table_bar)
	{
		boolean shown = tall_shown(tall, tall->table_button.block);
		struct widget_instance *bar = tall->table_bar;

		if (shown && !bar->visible && tall->body->focused_child != tall->titles &&
			!(tall->search_count && tall->body->focused_child == tall->searches[0].list))
			tall_focus(tall->body, bar);
		bar->visible = shown;
		bar->disabled = !shown;
		if (!shown && tall->body->focused_child == bar)
			tall->body->focused_child = NULL;
		/* (its words again, a binding's that may change: the co-op list's
		fix, which follows why it is empty) */
		if (shown && tall->table_button.widget && tall->table_button.block->label &&
			strchr(tall->table_button.block->label, '{'))
		{
			char label[MENU_SCREEN_MAXIMUM_TEXT];
			char text[MENU_SCREEN_MAXIMUM_TEXT];
			boolean touch = ui_widget_port_touch_menus() != 0;

			tall_text(tall, tall->table_button.block->label, label, sizeof(label));
			snprintf(text, sizeof(text), touch ? "%s%s" : "%s %s", touch ? "" :
				tall_key_picture(tall->table_button.block->key), label);
			tall_text_set(tall->table_button.widget, text);
		}
		if (bar->child)
			bar->child->animation.current_frame_index = (short)(tall->body->focused_child == bar);
	}
}

/* a table's lanes: each its title (its label's words, in its tone's
colour) and its detail; a lane whose label has no value gone, its panel's
place the lane's before it's (the panel across them all for one lane) */
static void tall_lanes_frame(struct screen_tall *tall)
{
	short lane, shown = 0;

	for (lane = 0; lane < tall->lanes; lane++)
	{
		struct menu_screen_block const *block = tall->lane_blocks[lane];
		char text[MENU_SCREEN_MAXIMUM_TEXT];
		char tone_text[16];
		boolean titled = block && tall_text(tall, block->label, text, sizeof(text));
		short tone = (short)lane;

		if (block && block->tone)
			tone = (short)atoi(block->tone[0] >= '0' && block->tone[0] <= '9' ? block->tone :
				tall_binding(tall, block->tone, tone_text, sizeof(tone_text)));
		shown += titled;
		visible_set_safe(tall->lane_titles[lane], titled);
		visible_set_safe(tall->lane_panels[lane], titled && tone < 2);
		if (tall->lane_panels[lane])
			tall->lane_panels[lane]->animation.current_frame_index = (short)MIN(MAX(tone, 0), 1);
		if (titled)
		{
			tall_text_set(tall->lane_titles[lane], text);
			tall_color(tall, tall->lane_titles[lane], tone == 0 ? TALL_LANE_RED : tone == 1 ? TALL_LANE_BLUE : 0);
		}
		if (tall->lane_details[lane])
		{
			boolean detailed = block && block->empty && tall_text(tall, block->empty, text, sizeof(text)) && text[0];

			tall->lane_details[lane]->visible = detailed;
			if (detailed)
				tall_text_set(tall->lane_details[lane], text);
		}
	}
	/* (one lane titled, or a lane of no team's: the panel across them) */
	{
		boolean span = shown < tall->lanes;

		for (lane = 0; lane < tall->lanes && !span; lane++)
			span = tall->lane_panels[lane] && !tall->lane_panels[lane]->visible;
		visible_set_safe(tall->lane_span, span);
		for (lane = 0; lane < tall->lanes && span; lane++)
			visible_set_safe(tall->lane_panels[lane], FALSE);
	}
}

/* a panel's choice: moved up by the lines gone before it, its value's
words, dimmed (and passed over by the focus) while its dim has a value */
static void tall_choice_frame(struct screen_tall *tall, struct screen_line *line, short lift)
{
	struct menu_screen_block const *block = line->block;
	struct widget_instance *parts[4];
	char text[MENU_SCREEN_MAXIMUM_TEXT * 2];
	char dim[MENU_SCREEN_MAXIMUM_TEXT];
	boolean dimmed = block->dim && tall_binding(tall, block->dim, dim, sizeof(dim))[0];
	short index;

	parts[0] = line->label;
	parts[1] = line->value;
	parts[2] = line->arrows[0];
	parts[3] = line->arrows[1];
	{
		struct screen_box *box = tall_box_of(tall, line->widget);
		short moved = (short)(line->y - lift - (box ? box->y : 0));

		if (box)
			box->y = (short)(box->y + moved);
		for (index = 0; index < 4; index++)
		{
			struct screen_box *part = tall_box_of(tall, parts[index]);

			if (part)
				part->y = (short)(part->y + moved);
		}
	}
	line->widget->visible = TRUE;
	visible_set_safe(line->label, TRUE);
	line->widget->disabled = dimmed;
	line->widget->alpha_modifier = dimmed ? 0.4f : 1.0f;
	for (index = 0; index < 4; index++)
	{
		if (parts[index])
			parts[index]->alpha_modifier = dimmed ? 0.4f : 1.0f;
	}
	if (line->value && tall_text(tall, block->hints[0], text, sizeof(text)))
	{
		unsigned short wide_text[MENU_SCREEN_MAXIMUM_TEXT * 2];

		tall_utf16(text, wide_text, NUMBEROF(wide_text));
		pc_menu_text_fit(line->value, wide_text, (short)(tall_width(tall, line->value) - 2 * (PANEL_CHOICE_ARROW + 2)));
	}
	if (dimmed && tall->body->focused_child == line->widget)
		tall->body->focused_child = NULL;
}

/* the chat: its newest lines (as many as it has places), each its name in
its colour and its words after it; the line typed in its place with the
caret (or the source's prompt), lit while it has the focus */
static void tall_chat_frame(struct screen_tall *tall)
{
	struct menu_chat_line lines[TALL_MAXIMUM_CHAT_LINES];
	short shown = tall->chat ? (short)MIN(tall->chat->lines, TALL_MAXIMUM_CHAT_LINES) : 0;
	short count = 0, line, first;
	boolean visible = tall->chat && tall_shown(tall, tall->chat);
	int keyboard = FALSE;
	char const *typed = NULL;

	if (!tall->chat)
		return;
	visible_set_safe(tall->chat_panel, visible);
	visible_set_safe(tall->chat_input, visible);
	if (tall->chat_input)
		tall->chat_input->disabled = !visible;
	if (visible && tall->chat_source)
	{
		count = tall->chat_source->lines(lines, TALL_MAXIMUM_CHAT_LINES);
		typed = tall->chat_source->typed(&keyboard);
	}
	first = (short)MAX(0, count - shown);
	for (line = 0; line < shown; line++)
	{
		struct menu_chat_line const *said = first + line < count ? &lines[first + line] : NULL;
		struct widget_instance *name = tall->chat_names[line], *words = tall->chat_texts[line];
		short name_width = 0;

		visible_set_safe(name, visible && said && said->name[0]);
		visible_set_safe(words, visible && said);
		if (!said || !words)
			continue;
		if (name && said->name[0])
		{
			unsigned short spoken[MENU_TABLE_BADGE_LENGTH * 2 + 2];
			short letter;

			for (letter = 0; said->name[letter] && letter < MENU_TABLE_BADGE_LENGTH * 2; letter++)
				spoken[letter] = said->name[letter];
			spoken[letter++] = ':';
			spoken[letter] = 0;
			name_width = pc_menu_text_fit(name, spoken, 0);
			tall_color(tall, name, said->color);
		}
		{
			struct screen_box *box = tall_box_of(tall, words), *name_box = tall_box_of(tall, name);

			if (box && name_box)
				box->x = (short)(name_box->x + (name_width ? name_width + TALL_CHAT_NAME_GAP : 0));
			pc_menu_text_fit(words, said->text, (short)(tall_width(tall, words) - (name_width ? name_width +
				TALL_CHAT_NAME_GAP : 0)));
			if (!said->name[0])
				tall_color(tall, words, said->color);
			else
				tall_color(tall, words, 0);
		}
	}
	if (tall->chat_input && visible)
	{
		boolean focused = tall->body->focused_child == tall->chat_input;
		char text[MENU_SCREEN_MAXIMUM_TEXT];

		if (typed)
			pc_menu_text_field_show(tall->chat_input, typed, TRUE);
		else
		{
			char const *prompt = tall->chat_source && tall->chat_source->prompt ? tall->chat_source->prompt() : "";

			snprintf(text, sizeof(text), "%s", prompt ? prompt : "");
			tall_text_set(tall->chat_input, text);
		}
		tall->chat_input->animation.current_frame_index = (short)(focused || typed);
	}
}

/* whether a panel's line is shown now: its if (a picture's frame too) has
a value */
static boolean tall_line_shown(struct screen_tall *tall, struct screen_line const *line)
{
	char value[MENU_SCREEN_MAXIMUM_TEXT];

	if (line->block->condition && !tall_shown(tall, line->block))
		return FALSE;
	/* (a pill: while a pill of its row has words) */
	if (line->block->kind == MENU_SCREEN_PILL)
	{
		long index;

		for (index = 0; index < tall->line_count; index++)
		{
			struct screen_line const *other = &tall->lines[index];

			if (other->panel == line->panel && other->block->kind == MENU_SCREEN_PILL &&
				other->block->parent == line->block->parent && other->most == line->most &&
				tall_text(tall, other->block->label, value, sizeof(value)) && value[0])
			{
				return TRUE;
			}
		}
		return FALSE;
	}
	return line->block->kind != MENU_SCREEN_PICTURE || tall_binding(tall, line->block->value, value, sizeof(value))[0];
}

/* the first of a panel's (a choice, else a button) the focus can take,
NULL if none */
static struct widget_instance *tall_panel_first(struct screen_tall *tall, short panel)
{
	long index;

	for (index = 0; index < tall->line_count; index++)
	{
		struct screen_line const *line = &tall->lines[index];

		if (line->panel == panel && line->block->kind == MENU_SCREEN_CHOICE && line->widget && line->widget->visible &&
			!line->widget->disabled)
		{
			return line->widget;
		}
	}
	for (index = 0; index < tall->panels[panel].button_count; index++)
	{
		if (tall->panels[panel].bars[index] && tall->panels[panel].bars[index]->visible)
			return tall->panels[panel].bars[index];
	}
	return NULL;
}

/* a <panel> of scale's <text> line's size, 0 for its own */
static real tall_panel_text_scale(struct screen_tall const *tall, struct screen_line const *line)
{
	if (line->block->kind != MENU_SCREEN_PANEL_TEXT || line->panel < 0 || line->panel >= tall->panel_count ||
		!tall->panels[line->panel].block->scale)
	{
		return 0.0f;
	}
	return (real)tall->panels[line->panel].block->scale / 1000.0f;
}

/* the room a panel's texts leave now (each line's spare): their lines
they do not fill, where the panel has a picture to take it (the lobby's
next game: a host's with bots, whose panel is full, has its map's picture
where its status is a line); else none, the panel as made */
static short tall_panel_spare(struct screen_tall *tall, short shown_panel)
{
	boolean touch = ui_widget_port_touch_menus() != 0;
	boolean picture = FALSE;
	short spare = 0;
	long index;

	for (index = 0; index < tall->line_count; index++)
	{
		struct screen_line const *line = &tall->lines[index];

		picture |= line->panel == shown_panel && line->block->kind == MENU_SCREEN_PICTURE &&
			tall_line_shown(tall, line);
	}
	for (index = 0; index < tall->line_count; index++)
	{
		struct screen_line *line = &tall->lines[index];
		struct menu_screen_block const *block = line->block;
		short lines = touch ? block->touch_lines : block->lines;
		char text[MENU_SCREEN_MAXIMUM_TEXT * 2];
		unsigned short wide_text[MENU_SCREEN_MAXIMUM_TEXT * 2];
		short used, width;
		real scale;

		line->spare = 0;
		if (!picture || line->panel != shown_panel || !line->widget || lines <= 1 ||
			(block->kind != MENU_SCREEN_PANEL_TEXT && block->kind != MENU_SCREEN_PANEL_HEADING) ||
			!tall_line_shown(tall, line) || !tall_text(tall, block->label, text, sizeof(text)) || !text[0])
		{
			continue;
		}
		tall_utf16(text, wide_text, NUMBEROF(wide_text));
		tall_text_breaks(block->label, wide_text);
		width = tall_width(tall, line->widget);
		/* (a <panel> of scale's text: its lines at that size, tall_panel_frame) */
		scale = tall_panel_text_scale(tall, line);
		if (scale > 0.0f)
		{
			lines = (short)((real)lines / scale);
			width = (short)((real)width / scale);
		}
		used = pc_menu_text_lines(line->widget, wide_text, width, lines);
		if (used > 0 && used < lines)
			line->spare = (short)(line->room / lines * (lines - used));
		spare = (short)(spare + line->spare);
	}
	return spare;
}

/* the panels: the first whose if has a value shown (its picture, lines,
buttons and Spartan), the others' hidden. Its lines: each its binding's
words (a heading's and a text's wrapped to their lines), shown while they
have some; one whose if has none gone, those after it moved up into its
room; a picture as tall as the room the panel's lines and buttons leave
it, at most its height (gone below PANEL_PICTURE_LEAST). As another panel
than the first is shown, the focus goes to its first choice or button, and
back where it was as the first comes again */
/* the shown panel of scale's text's size (menu_screen_text_scale): its
<text> lines' tag at its scale */
static boolean tall_text_scale(long definition_index, real *scale)
{
	long open_index;

	for (open_index = 0; definition_index != NONE && open_index < SCREEN_MAXIMUM_OPEN; open_index++)
	{
		struct screen_tall const *tall = screens.open[open_index].widget ? tall_screens[open_index] : NULL;

		if (tall && tall->panel_scale > 0.0f && definition_index == tall->panel_text_tag)
		{
			*scale = tall->panel_scale;
			return TRUE;
		}
	}
	return FALSE;
}

static void tall_panel_frame(struct screen_tall *tall, struct screen_open *open)
{
	boolean touch = ui_widget_port_touch_menus() != 0;
	short lift = 0, shown_panel = NONE, room = 0;
	long index;

	for (index = 0; index < tall->panel_count && shown_panel == NONE; index++)
	{
		if (!tall->panels[index].block->condition || tall_shown(tall, tall->panels[index].block))
			shown_panel = (short)index;
	}
	for (index = 0; index < tall->panel_count; index++)
		visible_set_safe(tall->panels[index].widget, index == shown_panel);
	if (shown_panel != NONE)
		tall->panel_widget = tall->panels[shown_panel].widget;
	tall->panel_scale = 0.0f;
	/* (the room the shown panel's lines leave over its buttons shown: its
	pictures' to take) */
	if (shown_panel != NONE)
	{
		struct screen_panel const *panel = &tall->panels[shown_panel];
		short buttons_top = NONE, gone = 0;

		for (index = 0; index < panel->button_count; index++)
		{
			if (panel->bars[index] && tall_shown(tall, panel->buttons[index].block))
			{
				struct screen_box const *bar = tall_box_of(tall, panel->bars[index]);

				buttons_top = (short)(buttons_top == NONE ? bar->y : MIN(buttons_top, bar->y));
			}
		}
		if (buttons_top == NONE)
		{
			struct screen_box const *box = tall_box_of(tall, panel->widget);

			buttons_top = (short)(box->y + box->height - TALL_PANEL_BUTTON_FOOT + PANEL_BUTTON_GAP);
		}
		for (index = 0; index < tall->line_count; index++)
		{
			if (tall->lines[index].panel == shown_panel && !tall_line_shown(tall, &tall->lines[index]))
				gone = (short)(gone + tall->lines[index].room);
		}
		gone = (short)(gone + tall_panel_spare(tall, shown_panel));
		room = (short)(buttons_top - PANEL_BUTTON_GAP - (panel->lines_bottom - gone));
	}
	for (index = 0; index < open->spartan_count; index++)
	{
		if (index != tall->lineup_spartan)
			open->spartans[index].shown = FALSE;
	}
	for (index = 0; index < tall->line_count; index++)
	{
		struct screen_line *line = &tall->lines[index];
		struct menu_screen_block const *block = line->block;
		char text[MENU_SCREEN_MAXIMUM_TEXT * 2];
		unsigned short wide_text[MENU_SCREEN_MAXIMUM_TEXT * 2];
		boolean shown;

		if (!line->widget)
			continue;
		/* (another panel's: hidden) */
		if (line->panel != shown_panel)
		{
			line->widget->visible = FALSE;
			visible_set_safe(line->label, FALSE);
			if (block->kind == MENU_SCREEN_CHOICE)
				line->widget->disabled = TRUE;
			continue;
		}
		/* (a line whose if has no value is gone, the lines after it moved
		up into its room; one whose text has none keeps its room) */
		if (!tall_line_shown(tall, line))
		{
			line->widget->visible = FALSE;
			if (block->kind == MENU_SCREEN_CHOICE)
				line->widget->disabled = TRUE;
			lift = (short)(lift + line->room);
			continue;
		}
		if (block->kind == MENU_SCREEN_CHOICE)
		{
			tall_choice_frame(tall, line, lift);
			continue;
		}
		/* (a picture: as tall as its room, at most its height; a Spartan's
		line: shown, its Spartan placed in the middle of the panel by
		tall_frame) */
		if (block->kind == MENU_SCREEN_PICTURE || block->kind == MENU_SCREEN_SPARTAN)
		{
			struct screen_box *box = tall_box_of(tall, line->widget);
			short height = line->most;

			if (block->kind == MENU_SCREEN_PICTURE)
			{
				char frame[16];

				height = (short)MIN(line->most, line->most + MIN(room, 0));
				if (height < PANEL_PICTURE_LEAST)
				{
					line->widget->visible = FALSE;
					lift = (short)(lift + line->room);
					continue;
				}
				line->widget->animation.current_frame_index =
					(short)atoi(tall_binding(tall, block->value, frame, sizeof(frame)));
				line->widget->visible = TRUE;
			}
			else if (line->spartan != NONE)
				open->spartans[line->spartan].shown = TRUE;
			if (box)
			{
				box->y = (short)(line->y - lift);
				box->height = height;
				box->width = (short)(height * line->width / MAX(line->most, 1));
			}
			lift = (short)(lift + line->most - height);
			continue;
		}
		{
			struct screen_box *box = tall_box_of(tall, line->widget);
			struct screen_box *label = line->label ? tall_box_of(tall, line->label) : NULL;

			if (box)
				box->y = (short)(line->y - lift);
			if (label)
				label->y = (short)(line->y + PANEL_PAIR_LABEL_Y - lift);
		}
		shown = tall_text(tall, block->kind == MENU_SCREEN_PAIR ? block->hints[0] : block->label, text, sizeof(text)) &&
			text[0];
		line->widget->visible = shown;
		if (line->label)
			line->label->visible = shown;
		if (!shown)
			continue;
		tall_utf16(text, wide_text, NUMBEROF(wide_text));
		switch (block->kind)
		{
		case MENU_SCREEN_PANEL_HEADING:
		case MENU_SCREEN_PANEL_TEXT:
		{
			short width = tall_width(tall, line->widget), lines = touch ? block->touch_lines : block->lines;
			real scale = tall_panel_text_scale(tall, line);

			/* (a <panel> of scale's text: drawn the smaller, as many lines
			as its room holds at that size, each as much the wider) */
			if (scale > 0.0f)
			{
				lines = (short)((real)lines / scale);
				width = (short)((real)width / scale);
				tall->panel_scale = scale;
				tall->panel_text_tag = line->widget->definition_tag_index;
			}
			tall_text_breaks(block->label, wide_text);
			pc_menu_text_wrap(line->widget, wide_text, width, lines);
			lift = (short)(lift + line->spare);
			break;
		}
		case MENU_SCREEN_PAIR:
			pc_menu_text_fit(line->widget, wide_text, (short)(tall_width(tall, line->widget) - PANEL_PAIR_LABEL_WIDTH));
			break;
		case MENU_SCREEN_PILL:
		{
			char tone[16];

			tall_text_set(line->widget, text);
			line->widget->animation.current_frame_index = 0;
			if (block->tone && block->tone[0] >= '0' && block->tone[0] <= '9')
				line->widget->animation.current_frame_index = (short)atoi(block->tone);
			else if (block->tone)
				line->widget->animation.current_frame_index = (short)atoi(tall_binding(tall, block->tone, tone,
					sizeof(tone)));
			break;
		}
		default:
			tall_text_set(line->widget, text);
			break;
		}
	}
	for (index = 0; index < tall->panel_count; index++)
	{
		struct screen_panel *panel = &tall->panels[index];
		long button;

		for (button = 0; button < panel->button_count; button++)
		{
			struct screen_prompt *prompt = &panel->buttons[button];
			boolean shown = index == shown_panel && tall_shown(tall, prompt->block);

			if (!panel->bars[button])
				continue;
			panel->bars[button]->visible = shown;
			panel->bars[button]->disabled = !shown;
			/* (its words again: they may have bindings, START GAME's countdown) */
			if (shown && prompt->widget)
			{
				if (pc_menu_text_field_editing(prompt->widget))
					pc_menu_text_field_show(prompt->widget, "", TRUE);
				else
				{
					char label[MENU_SCREEN_MAXIMUM_TEXT];
					char text[MENU_SCREEN_MAXIMUM_TEXT];
					/* (outlined buttons keep plain centered text without injecting a
					keycap glyph on hover/focus, avoiding horizontal label jump) */
					boolean plain = touch || !prompt->filled;

					tall_text(tall, prompt->block->label, label, sizeof(label));
					snprintf(text, sizeof(text), plain ? "%s%s" : "%s %s", plain ? "" : tall_key_picture(prompt->key), label);
					tall_text_set(prompt->widget, text);
				}
			}
		}
	}
	/* (another panel shown: the focus to it, and back) */
	if (shown_panel != tall->panel_shown)
	{
		struct widget_instance *focused = tall->body->focused_child;

		if (tall->panel_shown == NONE && shown_panel == 0 && tall->lanes > 1)
		{
			struct widget_instance *first = tall_panel_first(tall, 0);

			if (first)
				tall_focus(tall->body, first);
		}
		else if (tall->panel_shown != NONE && shown_panel > 0)
		{
			struct widget_instance *first = tall_panel_first(tall, shown_panel);

			if (tall->panel_shown == 0)
				tall->panel_focus_before = focused;
			if (first)
				tall_focus(tall->body, first);
		}
		else if (tall->panel_shown > 0 && shown_panel == 0 && tall->panel_focus_before &&
			tall->panel_focus_before->visible && !tall->panel_focus_before->disabled)
		{
			tall_focus(tall->body, tall->panel_focus_before);
		}
		tall->panel_shown = shown_panel;
	}
}

/* the bar's prompts: shown as their ifs say (their words again, which may
have bindings) */
static void tall_bar_frame(struct screen_tall *tall)
{
	boolean touch = ui_widget_port_touch_menus() != 0;
	long index;

	for (index = 0; index < tall->prompt_count; index++)
	{
		struct screen_prompt *prompt = &tall->prompts[index];
		char label[MENU_SCREEN_MAXIMUM_TEXT];
		char text[MENU_SCREEN_MAXIMUM_TEXT];

		if (!prompt->widget)
			continue;
		/* (a key-only button's key works, but it is never drawn) */
		prompt->widget->visible = !prompt->block->key_only && tall_shown(tall, prompt->block);
		tall_text(tall, prompt->block->label, label, sizeof(label));
		snprintf(text, sizeof(text), touch ? "%s%s" : "%s %s", touch ? "" : tall_key_picture(prompt->key), label);
		/* (in a frame with the keyboard's prompts, its words alone, as CE's;
		its key still works) */
		if (tall->framed && halo_keyboard_prompts())
			snprintf(text, sizeof(text), "%s", label);
		tall_text_set(prompt->widget, text);
	}
	tall_focus_off_hidden(tall->bar);
	/* (no prompt lit while the focus is not on the bar: a column list lights
	its focused child as it updates, ui_widget.c's column_list_update, which
	it does on the focus's path alone, so the one lit last stayed lit as the
	focus left the bar) */
	if (tall->bar && tall->body->focused_child != tall->bar)
	{
		struct widget_instance *child;

		for (child = tall->bar->child; child; child = child->next)
		{
			if (child->animation.number_of_sprite_frames == 2)
				child->animation.current_frame_index = 0;
		}
	}
	if (tall->header_button.widget)
	{
		char label[MENU_SCREEN_MAXIMUM_TEXT];
		char text[MENU_SCREEN_MAXIMUM_TEXT];
		boolean shown = tall_shown(tall, tall->header_button.block);

		tall->header_button.widget->visible = shown;
		tall->header_bar->visible = shown;
		tall->header_bar->disabled = !shown;
		tall_text(tall, tall->header_button.block->label, label, sizeof(label));
		snprintf(text, sizeof(text), "%s %s", tall_key_picture(tall->header_button.key), label);
		tall_text_set(tall->header_button.widget, text);
		/* (lit while the d-pad, the stick or the pointer has it, as the
		table's button) */
		tall->header_button.widget->animation.current_frame_index = (short)(tall->body->focused_child == tall->header_bar);
		if (!shown && tall->body->focused_child == tall->header_bar)
			tall->body->focused_child = NULL;
	}
}

/* the lineup's places' names: each place's (its names' binding's line)
under its Spartan, centred under its feet (lower or higher as its place
stands: menu_spartan_feet_lower) in the line under the Spartans, as wide as
its place (cut short where it is wider), in its team's colour (red's,
blue's; white without teams); an empty place's ("-", or no name) none, nor
any where no Spartan is drawn */
static void tall_lineup_names_frame(struct screen_tall *tall, struct screen_open *open)
{
	struct screen_spartan const *spartan;
	struct menu_screen_block const *block;
	char colors[MENU_SCREEN_MAXIMUM_TEXT], names[MENU_SCREEN_MAXIMUM_TEXT];
	char const *color = colors, *name = names;
	short place;

	if (tall->lineup_spartan == NONE || !tall->lineup_names_binding)
		return;
	spartan = &open->spartans[tall->lineup_spartan];
	block = &spartan->block;
	tall_binding(tall, block->value, colors, sizeof(colors));
	tall_binding(tall, tall->lineup_names_binding, names, sizeof(names));
	/* (the places as screen_spartan_frame counts them: its colors' words) */
	{
		short places = 0;
		char const *word = colors;

		while (*word && places < spartan->places)
		{
			while (*word == ' ')
				word++;
			if (!*word)
				break;
			while (*word && *word != ' ')
				word++;
			places++;
		}
		for (place = 0; place < MAXIMUM_MENU_SPARTAN_PLACES; place++)
		{
			struct widget_instance *widget = tall->lineup_names[place];
			struct screen_box *box = tall_box_of(tall, widget);
			char line[MENU_SCREEN_MAXIMUM_TEXT];
			unsigned short text[MENU_SCREEN_MAXIMUM_TEXT];
			long length = 0, word_length = 0;
			boolean shown;

			/* (this place's color's word and name's line, and on to the next's) */
			while (*color == ' ')
				color++;
			while (color[word_length] && color[word_length] != ' ')
				word_length++;
			while (name[length] && name[length] != '\n')
				length++;
			length = MIN(length, (long)sizeof(line) - 1);
			memcpy(line, name, (size_t)length);
			line[length] = 0;
			shown = box && place < places && spartan->shown && menu_spartan_available() && line[0] &&
				!(word_length == 1 && color[0] == '-');
			visible_set_safe(widget, shown);
			if (shown)
			{
				real width = (real)block->box_width / (real)places;
				real middle = (real)block->box_x + width * ((real)place + 0.5f);
				real feet = (real)(block->box_y + block->box_height) +
					(real)block->box_height * menu_spartan_feet_lower((short)(spartan->first + place), spartan->places > 1);

				box->width = (short)MAX(width - TALL_LINEUP_NAME_GAP, 8.0f);
				box->at_x = (short)(middle - (real)box->width * 0.5f);
				box->at_y = (short)(feet + 0.5f);
				widget->horizontal_offset = (short)(box->at_x - (box->parent != NONE ? tall->boxes[box->parent].at_x : 0));
				widget->vertical_offset = (short)(box->at_y - (box->parent != NONE ? tall->boxes[box->parent].at_y : 0));
				tall_utf16(line, text, NUMBEROF(text));
				pc_menu_text_fit(widget, text, box->width);
				tall_color(tall, widget, word_length == 3 && !strncmp(color, "red", 3) ? TALL_LANE_RED :
					word_length == 4 && !strncmp(color, "blue", 4) ? TALL_LANE_BLUE : 0);
			}
			color += word_length;
			name += length;
			if (*name == '\n')
				name++;
		}
	}
}

static void tall_titles_passed(struct screen_tall *tall);

static void tall_frame(struct screen_open *open)
{
	struct screen_tall *tall = tall_of(open);
	struct widget_instance *screen = open->widget;
	struct widget_instance *focused;

	if (!tall)
		return;
	tall_bar_arrange(tall);
	tall_place(tall, screen);
	if (tall->detail)
	{
		char text[MENU_SCREEN_MAXIMUM_TEXT];
		char shorter[MENU_SCREEN_MAXIMUM_TEXT];
		char forms[2 * MENU_SCREEN_MAXIMUM_TEXT];
		unsigned short wide_forms[2 * MENU_SCREEN_MAXIMUM_TEXT];
		short width = tall_width(tall, tall->detail);
		unsigned short *form;

		/* (its words, then its fallback's shorter forms, each on a line of
		its own: the first that fits its place shown, else the last cut
		short with "...") */
		tall_text(tall, tall->header->empty, text, sizeof(text));
		if (tall_text(tall, tall->header->source, shorter, sizeof(shorter)) && shorter[0])
			snprintf(forms, sizeof(forms), "%s\n%s", text, shorter);
		else
			snprintf(forms, sizeof(forms), "%s", text);
		tall_utf16(forms, wide_forms, NUMBEROF(wide_forms));
		form = wide_forms;
		for (;;)
		{
			unsigned short *end = form;

			while (*end && *end != '\n')
				end++;
			if (!*end)
				break;
			*end = 0;
			if (pc_menu_text_width(tall->detail, form) <= width)
				break;
			form = end + 1;
		}
		pc_menu_text_fit(tall->detail, form, width);
		/* (detail-do's link: reached and clicked only while it has words;
		white while lit, tall_detail_draw) */
		if (tall->detail_bar)
		{
			boolean live = form[0] != 0;

			tall->detail_bar->disabled = !live;
			if (!live && tall->body->focused_child == tall->detail_bar)
				tall->body->focused_child = NULL;
			tall_color(tall, tall->detail, tall_detail_words_color(tall_detail_lit(tall)));
			tall_detail_key_frame(tall);
		}
	}
	if (open->header)
	{
		char text[MENU_SCREEN_MAXIMUM_TEXT];

		tall_text(tall, tall->header->label, text, sizeof(text));
		tall_text_set(open->header, text);
		open->header->horizontal_offset = (short)(screen->horizontal_offset - ui_widget_port_past_move() / 2 +
			tall->header->indent);
	}
	tall_keys_poll(tall, screen);
	tall_tabs_frame(tall);
	tall_searches_frame(tall);
	if (tall->table)
	{
		tall_titles_frame(tall);
		tall_rows_frame(tall, screen);
		tall_list_frame(tall);
	}
	tall_panel_frame(tall, open);
	tall_chat_frame(tall);
	tall_bar_frame(tall);
	/* (the focus back to the body once the pointer is not what gave another
	part it: the d-pad steps the body, the band's button among its blocks) */
	if (screen->focused_child != tall->body && !ui_widget_port_pointer_focused())
		screen->focused_child = tall->body;
	tall_titles_passed(tall);
	/* (the focus off what cannot have it: the first row, else the bar) */
	focused = tall->body->focused_child;
	if (tall->focus_waiting && focused != tall->bar)
		tall->focus_waiting = FALSE;
	if (!focused || !focused->visible || focused->disabled || tall->focus_waiting)
	{
		short row;

		for (row = 0; row < tall->row_count && !(tall->rows[row].row && tall->rows[row].row->visible); row++)
			;
		if (row < tall->row_count && (row == 0 || tall->lanes > 1))
		{
			tall_focus(tall->body, tall->rows[row].row);
			tall->focus_waiting = FALSE;
		}
		else if (tall->bar && focused != tall->bar)
		{
			tall_focus(tall->body, tall->bar);
			tall->focus_waiting = tall->lanes > 1;
		}
	}
	tall_place(tall, screen);
	/* (a table of scroll="pixel"'s rows: drawn up by its view's shift,
	faded past its window) */
	if (tall->scrolls)
		tall_rows_scroll(tall);
	tall_rows_indent(tall);
	/* (the panel's Spartan and pictures: in the middle of the panel as wide
	as it is now, at their lines' places; the Spartan in its color now) */
	if (tall->panel_widget)
	{
		struct screen_box *panel = tall_box_of(tall, tall->panel_widget);
		long index;

		for (index = 0; panel && index < tall->line_count; index++)
		{
			struct screen_line const *line = &tall->lines[index];
			struct screen_box *picture = line->widget ? tall_box_of(tall, line->widget) : NULL;

			if (!picture || line->panel != tall->panel_shown || (line->block->kind != MENU_SCREEN_SPARTAN &&
				line->block->kind != MENU_SCREEN_PICTURE))
			{
				continue;
			}
			picture->at_x = (short)(panel->at_x + (tall_width(tall, tall->panel_widget) - picture->width) / 2);
			line->widget->horizontal_offset = (short)(picture->at_x -
				(picture->parent != NONE ? tall->boxes[picture->parent].at_x : 0));
			if (line->spartan != NONE)
			{
				struct menu_screen_block *block = &open->spartans[line->spartan].block;

				block->box_x = picture->at_x;
				block->box_y = picture->at_y;
				block->box_width = picture->width;
				block->box_height = picture->height;
			}
		}
	}
	/* (the lineup: across the table as wide as it is now, its feet at its
	foot) */
	if (tall->lineup_spartan != NONE && tall->lineup)
	{
		struct screen_box *lineup = tall_box_of(tall, tall->lineup);
		struct menu_screen_block *block = &open->spartans[tall->lineup_spartan].block;

		block->box_x = lineup->at_x;
		block->box_y = lineup->at_y;
		block->box_width = tall_width(tall, tall->lineup);
		/* (with names, the Spartans over their line: the lineup's height
		theirs and their names' together) */
		block->box_height = (short)(tall->lineup_height - (tall->lineup_names_binding ? TALL_LINEUP_NAME : 0));
		open->spartans[tall->lineup_spartan].shown = TRUE;
	}
	if (open->spartan_count)
		screen_spartan_frame(open, NONE);
	tall_lineup_names_frame(tall, open);
}

/* the chat's on-screen keyboard, where it is up: over the panel's lower
part (on a touchscreen, across the screen's foot over the bar), its keys'
place noted for taps (the screen's units: menu_spartan.c's) */
long halo_screen_width(void);

/* (port/linux/game/menu_shapes.c) */
void menu_shape_triangle(real x0, real y0, real x1, real y1, real x2, real y2, pixel32 color);
void menu_shape_rounded_box(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 fill,
	pixel32 color);
void menu_shape_rounded_box_band(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 fill,
	pixel32 color, real band_y0, real band_y1, real fade_low, real fade_high);
void menu_shape_bar_fill(real x0, real y0, real x1, real y1, real radius, real end_radius, pixel32 fill);
void menu_shape_glow(real x0, real y0, real x1, real y1, pixel32 color, real const *outset, real const *alpha,
	short count);
void menu_shape_shaded_box(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 top, pixel32 bottom,
	pixel32 color);
void menu_shape_band(real x0, real y0, real x1, real y1, pixel32 top, pixel32 bottom);
void menu_shape_plasma_set(boolean on);
boolean menu_shape_tab_panel(real tab_x0, real tab_y0, real tab_y1, real x0, real y0, real x1, real y1,
	real tab_radius, real panel_radius, real edge, pixel32 fill, pixel32 color, boolean draw);
void menu_shape_pin(real cx, real cy, real radius, real line, pixel32 fill, pixel32 color);

/* a table of scroll="pixel"'s autoscroll's anchor, while it runs: a ring,
an arrow above it and one below, the thumb's colour, with its body */
static void tall_auto_mark_draw(struct screen_tall *tall, struct widget_instance const *body, point2d offset)
{
	struct screen_box *box = tall_box_of(tall, body);
	real ax, ay, r = TALL_AUTO_MARK;

	if (!box || !tall->auto_on)
		return;
	ax = (real)(offset.x + body->horizontal_offset - box->at_x + tall->auto_x);
	ay = (real)(offset.y + body->vertical_offset - box->at_y + tall->auto_y);
	menu_shape_rounded_box(ax - r, ay - r, ax + r, ay + r, r, 1.5f, (pixel32)0x00000000UL, (pixel32)TALL_THUMB_COLOR);
	menu_shape_triangle(ax, ay - r - 6.0f, ax - 4.0f, ay - r - 2.0f, ax + 4.0f, ay - r - 2.0f,
		(pixel32)TALL_THUMB_COLOR);
	menu_shape_triangle(ax, ay + r + 6.0f, ax + 4.0f, ay + r + 2.0f, ax - 4.0f, ay + r + 2.0f,
		(pixel32)TALL_THUMB_COLOR);
}

/* its frame, band= or foot= (tall_frame_pieces): on the widget made for it,
under everything, across the screen's whole width */
static void tall_frame_draw(struct screen_tall *tall, struct widget_instance const *widget, point2d offset)
{
	real top[TALL_FRAME_PIECES], bottom[TALL_FRAME_PIECES];
	pixel32 from[TALL_FRAME_PIECES], to[TALL_FRAME_PIECES];
	real side = (real)MAX((halo_screen_width() - SCREEN_WIDTH) / 2, 0);
	real left = (real)offset.x - side, right = (real)(offset.x + SCREEN_WIDTH) + side;
	short index, count;

	if (!tall->frame || widget != tall->frame)
		return;
	count = tall_frame_pieces(tall->band, tall->foot, top, bottom, from, to);
	for (index = 0; index < count; index++)
		menu_shape_band(left, (real)offset.y + top[index], right, (real)offset.y + bottom[index], from[index], to[index]);
}

/* a pop-up's box across: its rows (from x0 to x1, placed at list_x of the
640 wide screen) and its buttons (buttons wide in all, about the screen's
middle), whichever is wider at each side */
static void tall_list_across(real x0, real x1, short list_x, short buttons, real *left, real *right)
{
	real middle = x0 - (real)list_x + 320.0f;

	*left = MIN(x0, middle - (real)(buttons / 2));
	*right = MAX(x1, middle + (real)((buttons + 1) / 2));
}

/* a pop-up's box (left, top, right, foot): round its rows (from x0 to x1,
its first's top y0, rows_height tall), its bar's room under them while it
shows a prompt (bar) and its buttons (buttons wide), a pad past each side */
static void tall_list_box_place(real x0, real y0, real x1, short list_x, short buttons, real rows_height,
	boolean bar, real box[4])
{
	real foot = y0 + rows_height + (bar ? (real)(TALL_LIST_BAR_GAP + PROMPT_TOP + TALL_PROMPT_HEIGHT) : 0.0f);

	tall_list_across(x0, x1, list_x, (short)(bar ? buttons : 0), &x0, &x1);
	box[0] = x0 - TALL_LIST_PAD;
	box[1] = y0 - TALL_LIST_PAD;
	box[2] = x1 + TALL_LIST_PAD;
	box[3] = foot + TALL_LIST_PAD;
}

/* whether a place is outside a box (left, top, right, foot) */
static boolean tall_place_outside(real x, real y, real const box[4])
{
	return x < box[0] || x >= box[2] || y < box[1] || y >= box[3];
}

/* a list pop-up's thumb, by rows: its top and height along a track
(track: its rows' height) while it lists more rows (count) than it shows
(fit), first the first shown; FALSE while all show (no thumb) */
static boolean tall_list_thumb(short first, short count, short fit, real track, real *top, real *height)
{
	if (fit <= 0 || count <= fit)
		return FALSE;
	*height = MAX(TALL_THUMB_LEAST, track * (real)fit / (real)count);
	*top = (track - *height) * PIN((real)first / (real)(count - fit), 0.0f, 1.0f);
	return TRUE;
}

/* a list pop-up's room at its rows' right for its thumb (0: all show) */
static real tall_list_thumb_room(struct screen_tall const *tall)
{
	return tall->view.count > TALL_LIST_MOST ? TALL_THUMB_GAP + TALL_THUMB_WIDTH : 0.0f;
}

/* a pop-up's box behind its rows (from x0 to x1, its first's top y0) and
its bar's room under them while it shows a prompt, across its buttons too:
one shaded box; its thumb in it, at its rows' right, while it lists more
rows than it shows */
static void tall_list_box_draw(struct screen_tall const *tall, real x0, real y0, real x1)
{
	real box[4], top, height;

	tall_list_box_place(x0, y0, x1 + tall_list_thumb_room(tall), tall->list_x, tall->list_buttons,
		(real)tall->list_rows_height, tall->bar && tall->bar_shown, box);
	menu_shape_shaded_box(box[0], box[1], box[2], box[3], TALL_LIST_RADIUS, TALL_PLATE_EDGE, TALL_LIST_TOP,
		TALL_LIST_FOOT, TALL_PLATE_RING);
	if (tall_list_thumb(tall->view.first, tall->view.count, TALL_LIST_MOST, (real)tall->list_rows_height, &top,
		&height))
	{
		menu_shape_caret(x1 + TALL_THUMB_GAP, y0 + top, y0 + top + height, TALL_THUMB_WIDTH, TALL_THUMB_COLOR);
	}
}

/* whether a place (the pointer's) is outside a pop-up's box as it is drawn
(FALSE on a screen with none) */
static boolean tall_list_outside(struct screen_tall *tall, short x, short y)
{
	struct widget_instance *first = tall->row_count && tall->rows[0].row && tall->rows[0].row->visible ?
		tall->rows[0].row : tall->empty;
	struct screen_box *at = tall->listing && first ? tall_box_of(tall, first) : NULL;
	real box[4];

	if (!at)
		return FALSE;
	tall_list_box_place((real)at->at_x, (real)at->at_y, (real)(at->at_x + tall_width(tall, first)) +
		tall_list_thumb_room(tall), tall->list_x, tall->list_buttons, (real)tall->list_rows_height,
		tall->bar && tall->bar_shown, box);
	return tall_place_outside((real)x, (real)y, box);
}

/* a table of plates' plates, each drawn as its row's widget is, under its
cells: one rounded box, the focused one's ringed, the others' none in a
table of rest="none" (tall_plate_look); a change waiting's bar at its left,
its pin mark before its cells; a heading none. A pop-up's box behind them
all, with its first row. A panel of style="plate", as it is drawn: its
rounded box, ringed, under its lines. Of fill="plasma", the focused row's
plate's fill and the panel's with the menus' plasma over it (tall_plate_plasma).
A table of join="panel"'s focused plate and the panel, one shape (tall_join) */
/* a rounded box of a table's row (menu_shape_rounded_box): while a row of a
table of scroll="pixel" is drawn, cut to its rows window and faded in from
nothing at an end of the window the box is past (tall_rows_cut) */
static void tall_rounded(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 fill, pixel32 color)
{
	if (!tall_band.on)
	{
		menu_shape_rounded_box(x0, y0, x1, y1, radius, edge, fill, color);
		return;
	}
	menu_shape_rounded_box_band(x0, y0, x1, y1, radius, edge, fill, color, tall_band.low, tall_band.high,
		y0 < tall_band.low ? TALL_ROWS_FADE : 0.0f, y1 > tall_band.high ? TALL_ROWS_FADE : 0.0f);
}

/* <buttons style="frame">'s frame (x0, y0, x1, y1, the screen's units): its
glow, and inset its fill edged a unit wide; outlined, its focus's rings */
static void tall_button_frame_shape(real const frame[4], boolean outlined)
{
	menu_shape_rounded_box(frame[0], frame[1], frame[2], frame[3], TALL_BUTTON_FRAME_RADIUS, 0.0f,
		(pixel32)TALL_BUTTON_FRAME_GLOW, 0);
	menu_shape_rounded_box(frame[0] + TALL_BUTTON_FRAME_INSET, frame[1] + TALL_BUTTON_FRAME_INSET,
		frame[2] - TALL_BUTTON_FRAME_INSET, frame[3] - TALL_BUTTON_FRAME_INSET,
		TALL_BUTTON_FRAME_RADIUS - TALL_BUTTON_FRAME_INSET, 1.0f, (pixel32)TALL_BUTTON_FRAME_FILL,
		(pixel32)TALL_BUTTON_FRAME_RING);
	if (!outlined)
		return;
	menu_shape_rounded_box(frame[0] - 1.0f, frame[1] - 1.0f, frame[2] + 1.0f, frame[3] + 1.0f,
		TALL_BUTTON_FRAME_RADIUS + 1.0f, 1.0f, 0, (pixel32)TALL_BUTTON_FRAME_FOCUS_OUT);
	menu_shape_rounded_box(frame[0], frame[1], frame[2], frame[3], TALL_BUTTON_FRAME_RADIUS, 1.0f, 0,
		(pixel32)TALL_BUTTON_FRAME_FOCUS_EDGE);
	menu_shape_rounded_box(frame[0] + 1.0f, frame[1] + 1.0f, frame[2] - 1.0f, frame[3] - 1.0f,
		TALL_BUTTON_FRAME_RADIUS - 1.0f, 1.0f, 0, (pixel32)TALL_BUTTON_FRAME_FOCUS_IN);
}

/* <buttons style="frame">: a button's frame, under its words; outlined while
the pointer is over it (not the keyboard's or a controller's focus) */
static void tall_button_frame_draw(struct screen_tall *tall, struct widget_instance const *widget, point2d offset)
{
	struct screen_box const *box;
	real frame[4], place[4];
	real width;
	long index;

	if (!tall->framed || !widget || !widget->visible)
		return;
	for (index = 0; index < tall->prompt_count && tall->prompts[index].widget != widget; index++)
	{
	}
	if (index >= tall->prompt_count)
		return;
	width = (real)tall_width(tall, tall->prompts[index].widget);
	box = tall_box_of(tall, widget);
	tall_button_frame_box((real)(offset.x + widget->horizontal_offset), (real)(offset.y + widget->vertical_offset),
		width, frame);
	if (box)
		tall_button_frame_box((real)box->at_x, (real)box->at_y, width, place);
	tall_button_frame_shape(frame, box && tall_pointer_in(place[0], place[1], place[2], place[3]));
}

/* <header detail-do>: its detail's words' width and its link's frame's
place (the layout's units), FALSE while it has no words */
static boolean tall_detail_place(struct screen_tall *tall, real *words, real *chevron, real place[4])
{
	struct widget_instance *detail = tall->detail;
	struct screen_box const *box = detail ? tall_box_of(tall, detail) : NULL;

	*words = 0.0f;
	if (!tall->detail_bar || tall->detail_bar->disabled || !box || detail->disabled || !detail->visible || !detail->parameters.text_box.text)
		return FALSE;
	*words = (real)pc_menu_text_width(detail, (unsigned short const *)detail->parameters.text_box.text);
	return tall_detail_link_box((real)(box->at_x + tall_width(tall, detail)), (real)box->at_y + TALL_DETAIL_HEIGHT * 0.5f,
		*words, chevron, place);
}

/* whether the pointer giving a widget the focus leaves who moved the focus
last as it was (menu_screen_pointer_keeps_cue): <header detail-do>'s link
or its bar, as the pre-split band's detail, which took no focus; so after
the d-pad the View key's cap stays the link's cue (tall_detail_key_frame),
also under what a click on it opens */
static boolean tall_pointer_keeps_cue(void const *widget, void const *detail, void const *bar)
{
	return widget != NULL && bar != NULL && (widget == detail || widget == bar);
}

/* <header detail-do>'s View key's cap, while the pointer does not have
the menus (with it, the chevron: tall_detail_draw): the key the footer's
prompts name, the keyboard's F1 or the pad's View (hud_key_prompts.c's cap
of its name), left of the detail's words (tall_detail_key_left) */
static void tall_detail_key_frame(struct screen_tall *tall)
{
	struct widget_instance *key = tall->detail_key;
	struct screen_box *box = tall_box_of(tall, key), *detail = tall_box_of(tall, tall->detail);
	real words, chevron, place[4];
	unsigned short name[16];
	short advance;

	if (!key || !box || !detail)
		return;
	key->visible = tall_detail_place(tall, &words, &chevron, place) && !ui_widget_port_pointer_focused();
	if (!key->visible)
		return;
	tall_utf16(halo_keyboard_prompts() ? tall_keyboard_key("view") :
		hud_key_prompt_back_name(controller_button_style_family(controller_button_style_for_port(0))), name,
		NUMBEROF(name));
	advance = hud_key_prompt_cap_advance(0, pc_menu_text_width(key, name));
	box->x = tall_detail_key_left((short)(detail->x + tall_width(tall, tall->detail)), words, advance);
	box->at_x = (short)(box->x + (detail->at_x - detail->x));
	key->horizontal_offset = box->at_x;
}

/* whether <header detail-do>'s link is lit: the pointer over it, or the
d-pad's or the stick's focus on it */
static boolean tall_detail_lit(struct screen_tall *tall)
{
	real words, chevron, place[4];

	if (!tall_detail_place(tall, &words, &chevron, place))
		return FALSE;
	return tall_pointer_in(place[0], place[1], place[2], place[3]) ||
		(!ui_widget_port_pointer_focused() && tall->body && tall->body->focused_child == tall->detail_bar);
}

/* <header detail-do>: its link's chevron before its words, and while lit
its frame round them */
static void tall_detail_draw(struct screen_tall *tall, struct widget_instance const *widget, point2d offset)
{
	real words, chevron, place[4], frame[4], right, middle;
	boolean lit;

	if (!tall->detail_bar || !widget || widget != tall->detail || !widget->visible)
		return;
	if (!tall_detail_place(tall, &words, &chevron, place))
		return;
	lit = tall_detail_lit(tall);
	right = (real)(offset.x + widget->horizontal_offset) + (real)tall_width(tall, tall->detail);
	middle = (real)(offset.y + widget->vertical_offset) + TALL_DETAIL_HEIGHT * 0.5f;
	tall_detail_link_box(right, middle, words, &chevron, frame);
	if (lit)
		tall_button_frame_shape(frame, TRUE);
	/* (the chevron while the pointer has the menus; else the View key's
	cap is the cue: tall_detail_key_frame) */
	if (tall->detail_key && tall->detail_key->visible)
		return;
	menu_shape_triangle(chevron, middle - TALL_DETAIL_CHEVRON_HEIGHT * 0.5f,
		chevron + TALL_DETAIL_CHEVRON_WIDTH, middle - TALL_DETAIL_CHEVRON_HEIGHT * 0.5f,
		chevron + TALL_DETAIL_CHEVRON_WIDTH * 0.5f, middle + TALL_DETAIL_CHEVRON_HEIGHT * 0.5f,
		(pixel32)(lit ? TALL_DETAIL_LIT : TALL_DETAIL_BLUE));
}

/* whether a table's focused plate is drawn with the panel as one shape: a
table of join="panel" (of plates, so no lanes), a panel of plates shown, in
the tall layout, not on a touchscreen (its rows' own places there) */
static boolean tall_join_ready(short join, boolean plates, boolean panel, boolean touch, short lanes)
{
	return join == MENU_SCREEN_JOIN_PANEL && plates && panel && !touch && lanes < 2;
}

/* whether one widget is drawn before another (menu_engine.c's
engine_draw_node: a widget before its children, its children in turn) */
static boolean tall_drawn_before(struct widget_instance const *first, struct widget_instance const *second)
{
	struct widget_instance const *a, *b, *a_under = NULL, *b_under = NULL;

	for (b = second; b; b_under = b, b = b->parent)
	{
		for (a = first, a_under = NULL; a && a != b; a_under = a, a = a->parent)
			;
		if (a)
			break;
	}
	/* (one inside the other: the outer first; neither of one screen: no) */
	if (!b || !a_under || !b_under)
		return b && !a_under && b_under;
	for (a = a_under->next; a; a = a->next)
	{
		if (a == b_under)
			return TRUE;
	}
	return FALSE;
}

/* the panel of plates a table of join="panel"'s focused plate runs into:
the first shown (NULL, none, or the join not ready) */
static struct screen_panel const *tall_join_panel(struct screen_tall const *tall)
{
	short index;

	if (!tall->table || !tall->body)
		return NULL;
	for (index = 0; index < tall->panel_count; index++)
	{
		struct screen_panel const *panel = &tall->panels[index];

		if (panel->widget && panel->widget->visible && panel->block->style == MENU_SCREEN_STYLE_PLATE)
		{
			return tall_join_ready(tall->table->join, tall->plates, TRUE, ui_widget_port_touch_menus(), tall->lanes) ?
				panel : NULL;
		}
	}
	return NULL;
}

/* whether the focused plate and the panel are drawn as one shape
(menu_shape_tab_panel), drawing it if draw: from either's place (widget, the
panel or the focused row, drawn at x, y), the other's where its own draw puts
it (the rows scrolled by tall->shift, the panel not), so that both agree;
while the plate is wholly inside the rows' window, left of the panel and
within its height */
static boolean tall_join(struct screen_tall *tall, struct widget_instance const *widget, real x, real y,
	boolean draw)
{
	struct screen_panel const *panel = tall_join_panel(tall);
	struct widget_instance *focused = tall->body ? tall->body->focused_child : NULL;
	struct screen_box *box, *row_box, *panel_box;
	real base_x, base_y, tab_x0, tab_x1, tab_y0, tab_y1, x0, y0, joined_x1;
	short index;

	if (!panel || !focused || !focused->visible || !(box = tall_box_of(tall, widget)) ||
		!(row_box = tall_box_of(tall, focused)) || !(panel_box = tall_box_of(tall, panel->widget)))
	{
		return FALSE;
	}
	for (index = 0; index < tall->row_count && tall->rows[index].row != focused; index++)
		;
	if (index >= tall->row_count || tall->rows[index].headed ||
		!tall_plate_focus(TRUE, index, tall->view.first, tall->view.chosen, tall->scrolls && tall->lanes < 2))
	{
		return FALSE;
	}
	base_x = x - (real)box->at_x;
	base_y = y - (real)box->at_y + (widget == panel->widget ? 0.0f : (real)tall->shift);
	tab_x0 = base_x + (real)row_box->at_x;
	tab_x1 = tab_x0 + (real)tall_width(tall, focused);
	tab_y0 = base_y + (real)(row_box->at_y - tall->shift);
	tab_y1 = tab_y0 + (real)tall->row_height;
	/* (grown as a focused plate is, but at its right, run into the panel) */
	joined_x1 = tab_x1;
	tall_plate_grow(TALL_PLATE_EDGE, &tab_x0, &tab_y0, &joined_x1, &tab_y1);
	x0 = base_x + (real)panel_box->at_x;
	y0 = base_y + (real)panel_box->at_y;
	if (tab_x1 > x0)
		return FALSE;
	if (tall->scrolls && (tab_y0 < base_y + (real)(tall->rows_y - TALL_ROWS_CUT_OVER) ||
		tab_y1 > base_y + (real)(tall_rows_bottom(tall) + TALL_ROWS_CUT_OVER)))
	{
		return FALSE;
	}
	menu_shape_plasma_set(draw && (tall_plate_plasma(tall->table->fill, TRUE) ||
		tall_plate_plasma(panel->block->fill, TRUE)));
	draw = menu_shape_tab_panel(tab_x0, tab_y0, tab_y1, x0, y0, x0 + (real)tall_width(tall, panel->widget),
		y0 + (real)panel_box->height, TALL_PLATE_RADIUS, TALL_PANEL_PLATE_RADIUS, TALL_PLATE_EDGE,
		(pixel32)TALL_PLATE_FOCUSED, (pixel32)TALL_PLATE_RING, draw);
	menu_shape_plasma_set(FALSE);
	return draw;
}

/* a <header glow>'s title's glow's box (TALL_TITLE_GLOW): from the left its
words are drawn at (left, top the title's place on the screen), as wide as
they are at the title's scale (width, unscaled); FALSE for no words */
static boolean tall_title_glow_box(real left, real top, short width, real scale, real box[4])
{
	if (width <= 0 || scale <= 0.0f)
		return FALSE;
	box[0] = left;
	box[1] = top + TALL_TITLE_GLOW_TOP;
	box[2] = left + (real)width * scale;
	box[3] = top + TALL_TITLE_GLOW_FOOT;
	return TRUE;
}

/* a <header glow="ce">'s glow, behind its title's words (widget, the
header's title, at offset: its parent's place) */
static void tall_title_draw(struct screen_tall *tall, struct widget_instance const *widget, point2d offset)
{
	unsigned short const *text = (unsigned short const *)widget->parameters.text_box.text;
	real box[4];

	if (!tall->header || tall->header->glow != MENU_SCREEN_GLOW_CE || !widget->visible || !text ||
		ui_widget_port_touch_menus())
	{
		return;
	}
	if (!tall_title_glow_box((real)(offset.x + ui_widget_port_left_in_parent((struct widget_instance *)widget)),
			(real)(offset.y + widget->vertical_offset), pc_menu_text_width((struct widget_instance *)widget, text), HEADER_TITLE_SCALE, box))
		return;
	menu_shape_glow(box[0], box[1], box[2], box[3], (pixel32)TALL_TITLE_GLOW, tall_title_glow_outset,
		tall_title_glow_alpha, TALL_TITLE_GLOW_STEPS);
}

static void tall_plate_draw(struct screen_tall *tall, struct widget_instance const *widget, point2d offset)
{
	short index;

	if (!widget)
		return;
	for (index = 0; index < tall->panel_count; index++)
	{
		struct screen_panel const *panel = &tall->panels[index];
		real x0, y0;

		if (panel->widget != widget || !widget->visible || panel->block->style != MENU_SCREEN_STYLE_PLATE)
			continue;
		x0 = (real)(offset.x + widget->horizontal_offset);
		y0 = (real)(offset.y + widget->vertical_offset);
		/* (with a table of join="panel"'s focused plate, one shape, drawn by
		whichever of the two is drawn first: under the panel's lines and the
		row's words alike; tall_join) */
		if (tall_join(tall, widget, x0, y0, FALSE))
		{
			if (tall_drawn_before(widget, tall->body->focused_child))
				tall_join(tall, widget, x0, y0, TRUE);
			return;
		}
		menu_shape_plasma_set(tall_plate_plasma(panel->block->fill, TRUE));
		menu_shape_rounded_box(x0, y0, x0 + (real)tall_width(tall, panel->widget),
			y0 + (real)tall_box_of(tall, panel->widget)->height, TALL_PANEL_PLATE_RADIUS, TALL_PLATE_EDGE,
			(pixel32)TALL_PLATE_FOCUSED, (pixel32)TALL_PLATE_RING);
		menu_shape_plasma_set(FALSE);
		return;
	}
	if (!tall->plates)
		return;
	/* (a table of scroll="pixel"'s thumb, with its body, under its rows) */
	if (widget == tall->body && tall->scrolls)
	{
		tall_thumb_draw(tall, widget, offset);
		tall_auto_mark_draw(tall, widget, offset);
	}
	if (tall->listing && widget == tall->empty && widget->visible)
	{
		real x0 = (real)(offset.x + widget->horizontal_offset), y0 = (real)(offset.y + widget->vertical_offset);

		tall_list_box_draw(tall, x0, y0, x0 + (real)tall_width(tall, (struct widget_instance *)widget));
		return;
	}
	for (index = 0; index < tall->row_count; index++)
	{
		struct screen_row_widgets const *row = &tall->rows[index];
		real x0, y0, x1, y1, middle, edge;
		unsigned long fill;
		boolean focused;

		if (row->row != widget || !widget->visible)
			continue;
		x0 = (real)(offset.x + widget->horizontal_offset);
		y0 = (real)(offset.y + widget->vertical_offset);
		x1 = x0 + (real)tall_width(tall, row->row);
		y1 = y0 + (real)tall->row_height;
		if (tall->listing && index == 0)
			tall_list_box_draw(tall, x0, y0, x1);
		if (row->headed)
			return;
		focused = tall_plate_focus(tall->body->focused_child == row->row, index, tall->view.first, tall->view.chosen,
			tall->scrolls && tall->lanes < 2);
		if (focused && tall_join(tall, widget, x0, y0, FALSE))
		{
			if (tall_drawn_before(widget, tall_join_panel(tall)->widget))
				tall_join(tall, widget, x0, y0, TRUE);
		}
		else if (tall_plate_look(tall->table->rest, focused, &fill, &edge))
		{
			real plate_x0 = x0, plate_y0 = y0, plate_x1 = x1, plate_y1 = y1;

			tall_plate_grow(edge, &plate_x0, &plate_y0, &plate_x1, &plate_y1);
			menu_shape_plasma_set(tall_plate_plasma(tall->table->fill, focused));
			tall_rounded(plate_x0, plate_y0, plate_x1, plate_y1, TALL_PLATE_RADIUS, edge, (pixel32)fill,
				TALL_PLATE_RING);
			menu_shape_plasma_set(FALSE);
		}
		if (row->edited)
			tall_rounded(x0 + TALL_PLATE_BAR_X, y0 + TALL_PLATE_BAR_INSET,
				x0 + TALL_PLATE_BAR_X + TALL_PLATE_BAR_WIDTH, y1 - TALL_PLATE_BAR_INSET, 1.0f, 0.0f, TALL_PLATE_RING,
				TALL_PLATE_RING);
		middle = (y0 + y1) * 0.5f;
		/* (its pin mark the pins' room before its labels: under a heading,
		in the indent's room) */
		x0 += (real)tall_pin_in(row->in);
		/* (its pin mark, a map pin: filled pinned, edged on the row focused;
		its head and point, three radii tall, about the row's middle) */
		if (row->pin)
			menu_shape_pin(x0 + TALL_PLATE_CELLS_X + TALL_PLATE_PIN_RADIUS, middle - 0.5f * TALL_PLATE_PIN_RADIUS,
				TALL_PLATE_PIN_RADIUS, row->pin == 2 ? 0.0f : 1.0f, row->pin == 2 ? TALL_PLATE_PIN_FILLED : 0,
				row->pin == 2 ? 0 : TALL_PLATE_PIN_HOLLOW);
		return;
	}
}

void menu_shape_folder(real x0, real y0, real x1, real y1, real left, real right, real radius, real edge, pixel32 fill,
	pixel32 color);

/* tabs drawn as folders (style="folder"), under their words: as the strip
is drawn, a line across it from before the first shown tab to after the
last, the current tab's outline rising from it, open at its foot, its top
corners rounded, filled while the tabs have the focus (one shape,
menu_shape_folder); as a marked tab is, a dot after its words */
void menu_shape_rounded_picture(struct bitmap_data *bitmap, real x0, real y0, real x1, real y1, real u0, real v0,
	real u1, real v1, real radius, pixel32 color);
static struct bitmap_data *tall_arrows_picture(long tag_index, short frame);

static void tall_tabs_draw(struct screen_tall *tall, struct widget_instance const *widget, point2d offset)
{
	short index, window_from = 0, window_to = 0;
	boolean window;

	if (!tall->folders || !tall->strip || !widget->visible)
		return;
	window = tall_tabs_window(tall, &window_from, &window_to);
	/* (keys of a picture, keys="...": the picture's arrow in each, the
	right one turned over, lit while the pointer is over its key) */
	for (index = 0; index < 2 && tall->tab_arrows != NONE; index++)
	{
		struct screen_box const *box = tall_box_of(tall, tall->tab_keys[index]);
		real x, y, half = TALL_ARROWS_HEIGHT * 0.5f;
		struct bitmap_data *picture;

		if (tall->tab_keys[index] != widget || !box)
			continue;
		x = (real)(offset.x + widget->horizontal_offset) + (index ? TALL_TAB_ARROW_RIGHT : TALL_TAB_ARROW_LEFT);
		y = (real)(offset.y + widget->vertical_offset) + (real)TALL_TAB_HEIGHT * 0.5f;
		picture = tall_arrows_picture(tall->tab_arrows, (short)(tall_pointer_in(box->at_x, box->at_y,
			(short)(box->at_x + tall_width(tall, tall->tab_keys[index])), (short)(box->at_y + TALL_TAB_HEIGHT)) ? 1 : 0));
		if (picture)
			menu_shape_rounded_picture(picture, x, y - half, x + TALL_ARROWS_WIDTH, y + half, index ? 1.0f : 0.0f, 0.0f,
				index ? 0.0f : 1.0f, 1.0f, 0.0f, (pixel32)0xFFFFFFFFUL);
		return;
	}
	if (widget == tall->strip)
	{
		real sx = (real)(offset.x + widget->horizontal_offset), sy = (real)(offset.y + widget->vertical_offset);
		real left = 0.0f, right = 0.0f, foot = 0.0f, from = 0.0f, to = 0.0f, shift = 0.0f;
		boolean any = FALSE, current = FALSE;

		for (index = 0; index < tall->tab_count; index++)
		{
			struct widget_instance const *tab = tall->tab_widgets[index];
			real x0 = sx + (real)tab->horizontal_offset, x1 = x0 + (real)tall->tab_span[index];

			if (!tab->visible)
				continue;
			/* (cut: where the screen's units are drawn, from the folder's) */
			if (window && tall_box_of(tall, tab))
				shift = x0 - (real)tall_box_of(tall, tab)->at_x;
			left = any ? MIN(left, x0) : x0;
			right = any ? MAX(right, x1) : x1;
			foot = sy + (real)tab->vertical_offset + (real)(TALL_TAB_HEIGHT + TALL_FOLDER_HEIGHT) * 0.5f;
			any = TRUE;
			if (index == tall->tab_shown)
			{
				from = x0;
				to = x1;
				current = TRUE;
			}
		}
		if (!any)
			return;
		/* (cut: the line and the current folder between the keys) */
		if (window)
		{
			left = MAX(left, shift + (real)window_from);
			right = MIN(right, shift + (real)window_to);
			from = MAX(from, left);
			to = MIN(to, right);
			current = current && to > from;
		}
		left -= TALL_FOLDER_REACH;
		right += TALL_FOLDER_REACH;
		if (current)
		{
			menu_shape_folder(from, foot - (real)TALL_FOLDER_HEIGHT, to, foot, left, right, TALL_FOLDER_RADIUS,
				TALL_FOLDER_LINE, (pixel32)(tall->body->focused_child == tall->strip ? TALL_FOLDER_FOCUSED : 0),
				(pixel32)TALL_FOLDER_RING);
		}
		else
			menu_shape_rounded_box(left, foot - TALL_FOLDER_LINE, right, foot, 0.0f, 0.0f, (pixel32)TALL_FOLDER_RING, 0);
		return;
	}
	for (index = 0; index < tall->tab_count; index++)
	{
		real x, y;

		if (tall->tab_widgets[index] != widget || !tall->tab_marked[index])
			continue;
		x = (real)(offset.x + widget->horizontal_offset) + (real)(TALL_FOLDER_PAD + tall->tab_words[index]) +
			TALL_FOLDER_DOT_GAP;
		y = (real)(offset.y + widget->vertical_offset) + (real)TALL_TAB_HEIGHT * 0.5f;
		/* (cut: a dot past the keys not drawn, as its words are cut there) */
		if (window && tall_box_of(tall, widget))
		{
			real shift = (real)(offset.x + widget->horizontal_offset) - (real)tall_box_of(tall, widget)->at_x;

			if (x < shift + (real)window_from || x + 2.0f * TALL_FOLDER_DOT > shift + (real)window_to)
				continue;
		}
		menu_shape_rounded_box(x, y - TALL_FOLDER_DOT, x + 2.0f * TALL_FOLDER_DOT, y + TALL_FOLDER_DOT, TALL_FOLDER_DOT,
			0.0f, (pixel32)TALL_FOLDER_DOT_COLOR, 0);
	}
}

/* a symbol cell's cap (Controller Layout's), drawn as its words' widget is,
under them: about its legend, as wide as it is tall or wider, round or
square, filled and edged in its fill; and a cell's swatch, before its words,
ringed a shade lighter so a dark one shows on the dark plate */
static void tall_symbol_draw(struct screen_tall *tall, struct widget_instance const *widget, point2d offset)
{
	short row_index, column_index;

	for (row_index = 0; row_index < tall->row_count; row_index++)
	{
		struct screen_row_widgets const *row = &tall->rows[row_index];

		if (!row->row || !row->row->visible)
			continue;
		for (column_index = 0; column_index < tall->column_count; column_index++)
		{
			unsigned long fill = row->symbol_fill[column_index];
			real x, y, width, height;
			pixel32 argb;

			if (row->text[column_index] == widget && row->swatch[column_index] && widget->visible)
			{
				unsigned long swatch = row->swatch[column_index];

				x = (real)(offset.x + widget->horizontal_offset - TALL_SWATCH_ROOM);
				y = (real)(offset.y + widget->vertical_offset) + 0.5f * (real)(TALL_SYMBOL_TOP + TALL_SYMBOL_BOTTOM -
					TALL_SWATCH_SIZE);
				argb = (pixel32)((swatch & 0xFFUL) << 24 | swatch >> 8);
				tall_rounded(x, y, x + (real)TALL_SWATCH_SIZE, y + (real)TALL_SWATCH_SIZE, TALL_SWATCH_RADIUS, 1.0f,
					argb, (pixel32)0xB0FFFFFFUL);
			}
			if (row->text[column_index] != widget || !fill || !widget->visible)
				continue;
			x = (real)(offset.x + widget->horizontal_offset);
			y = (real)(offset.y + widget->vertical_offset);
			height = (real)(TALL_SYMBOL_BOTTOM - TALL_SYMBOL_TOP);
			width = MAX((real)row->symbol_width[column_index] + 2.0f * TALL_SYMBOL_INSET, height);
			argb = (pixel32)((fill & 0xFFUL) << 24 | fill >> 8);
			tall_rounded(x - TALL_SYMBOL_INSET, y + TALL_SYMBOL_TOP, x - TALL_SYMBOL_INSET + width,
				y + TALL_SYMBOL_BOTTOM, row->symbol_shape[column_index] ? 3.0f : height * 0.5f, 1.0f, argb, argb);
		}
	}
}

void menu_shape_rounded_picture(struct bitmap_data *bitmap, real x0, real y0, real x1, real y1, real u0, real v0,
	real u1, real v1, real radius, pixel32 color);
void menu_shape_triangle(real x0, real y0, real x1, real y1, real x2, real y2, pixel32 color);
void menu_shape_revert(real cx, real cy, real radius, real line, pixel32 color);

/* a frame of a control column's arrows' picture (arrows="..."): its last
where it has fewer; NULL, none */
static struct bitmap_data *tall_arrows_picture(long tag_index, short frame)
{
	struct bitmap_group *group = tag_index == NONE ? NULL : bitmap_group_get(tag_index);

	if (!group || group->bitmaps.count < 1)
		return NULL;
	return (struct bitmap_data *)group->bitmaps.address + MIN(frame, (short)(group->bitmaps.count - 1));
}

/* the box of a row's mark in the place of its arrows (menu_table_cell's
opens) between x0 and x1 about middle (the screen's units): a page's
triangle where the left arrow is, a list's burger and a change's revert
loop at the right, each as tall as the arrows; FALSE for none */
static boolean tall_mark_box(short opens, real x0, real x1, real middle, real *left, real *top, real *right,
	real *bottom)
{
	real half = TALL_ARROWS_HEIGHT * 0.5f;

	*top = middle - half;
	*bottom = middle + half;
	if (opens == MENU_TABLE_OPENS_PAGE)
	{
		*left = x0;
		*right = x0 + TALL_ARROWS_WIDTH;
		return TRUE;
	}
	if (opens == MENU_TABLE_OPENS_LIST)
	{
		*left = x1 - TALL_MARK_BURGER_WIDTH;
		*right = x1;
		return TRUE;
	}
	if (opens == MENU_TABLE_OPENS_REVERT)
	{
		*left = x1 - TALL_ARROWS_HEIGHT;
		*right = x1;
		return TRUE;
	}
	return FALSE;
}

/* how much of a picture from y0 to y1 shows in the rows' band, low to high
(tall_rows_cut), 0 to 1: none wholly past an end; one partly past fades out
over fade units of what is past, as the band's boxes fade at its ends */
static real tall_band_shown(real y0, real y1, real low, real high, real fade)
{
	real past = 0.0f;

	if (y1 <= low || y0 >= high)
		return 0.0f;
	if (low - y0 > past)
		past = low - y0;
	if (y1 - high > past)
		past = y1 - high;
	if (past <= 0.0f)
		return 1.0f;
	return past >= fade ? 0.0f : 1.0f - past / fade;
}

/* a row's mark in the place of its arrows (tall_mark_box), white, a third
as strong not enabled: a triangle pointing right, three rounded bars, an
anticlockwise open loop its head at its top pointing left; each one path */
static void tall_mark_draw(short opens, real x0, real x1, real middle, boolean disabled, real shown)
{
	pixel32 color = (pixel32)((unsigned long)((disabled ? 85.0f : 255.0f) * shown) << 24 | 0xFFFFFFUL);
	real left, top, right, bottom;

	if (!tall_mark_box(opens, x0, x1, middle, &left, &top, &right, &bottom))
		return;
	if (opens == MENU_TABLE_OPENS_PAGE)
		menu_shape_triangle(right, middle, left, top, left, bottom, color);
	else if (opens == MENU_TABLE_OPENS_LIST)
	{
		real bar = TALL_MARK_BURGER_BAR, gap = (bottom - top - 3.0f * bar) * 0.5f;
		short line;

		for (line = 0; line < 3; line++)
		{
			real at = top + (real)line * (bar + gap);

			menu_shape_rounded_box(left, at, right, at + bar, bar * 0.5f, 0.0f, color, 0);
		}
	}
	else
	{
		real line = TALL_MARK_REVERT_LINE, radius = (bottom - top) * 0.5f - 1.4f * line;

		menu_shape_revert(right - radius - 0.5f * line - 0.5f, middle, radius, line, color);
	}
}

/* a value's arrows (its column's arrows="...", tall_control_spins), from x0
to x1 about middle (the screen's units): the left one's picture at x0, the
right one's turned over at x1, each lit, dim or faint as tall_arrows_look
gives it. On the focused row the one a click would take (the pointer over
it, tall_control_arrow) is lit, the other dim */
static void tall_arrows_draw(struct screen_tall *tall, struct screen_row_widgets const *row, short column_index,
	real x0, real x1, real middle)
{
	long tag_index = tall->columns[column_index].arrows;
	boolean focused = row->control_focused[column_index] != 0;
	boolean disabled = row->control_disabled[column_index] != 0;
	real half = TALL_ARROWS_HEIGHT * 0.5f;
	short hover = 0, side, pointer_x, pointer_y;
	boolean held = FALSE;
	/* (in the rows' band, as its boxes are: tall_band_shown) */
	real shown = tall_band.on ?
		tall_band_shown(middle - half, middle + half, tall_band.low, tall_band.high, TALL_ROWS_FADE) : 1.0f;

	if (shown <= 0.0f)
		return;
	if (row->control_opens[column_index] != MENU_TABLE_OPENS_NONE)
	{
		tall_mark_draw(row->control_opens[column_index], x0, x1, middle, disabled, shown);
		return;
	}
	if (focused && !disabled && ui_widget_port_pointer_focused() &&
		ui_widget_port_pointer_place(&pointer_x, &pointer_y, &held) && tall_rows_over(tall, pointer_x, pointer_y))
	{
		hover = tall_control_arrow(row, column_index, pointer_x);
	}
	for (side = -1; side <= 1; side += 2)
	{
		short frame;
		unsigned long alpha = tall_arrows_look(side, row->control_limit[column_index], hover, focused, disabled, &frame);
		struct bitmap_data *picture = tall_arrows_picture(tag_index, frame);
		real left = side < 0 ? x0 : x1 - TALL_ARROWS_WIDTH;

		if (picture)
			menu_shape_rounded_picture(picture, left, middle - half, left + TALL_ARROWS_WIDTH, middle + half,
				side < 0 ? 0.0f : 1.0f, 0.0f, side < 0 ? 1.0f : 0.0f, 1.0f, 0.0f,
				(pixel32)((unsigned long)((real)alpha * shown) << 24 | 0xFFFFFFUL));
	}
}

/* a <table badge="capsule">'s badge's capsule's box: from its box's left
and top (left, top), as wide as its box (width), as tall as the pill;
FALSE for none */
static boolean tall_badge_box(real left, real top, short width, real box[4])
{
	if (width <= 0)
		return FALSE;
	box[0] = left;
	box[1] = top;
	box[2] = left + (real)width;
	box[3] = top + (real)TALL_BADGE_HEIGHT;
	return TRUE;
}

/* a <table badge="capsule">'s badge's capsule, under its words (widget, a
row's badge, at offset: its row's place), round at its ends */
static void tall_badge_draw(struct screen_tall *tall, struct widget_instance const *widget, point2d offset)
{
	short row_index, column_index;
	struct screen_box const *box;
	real at[4];

	if (!tall->table || tall->table->badge != MENU_SCREEN_BADGE_CAPSULE || !widget->visible)
		return;
	for (row_index = 0; row_index < tall->row_count; row_index++)
	{
		struct screen_row_widgets const *row = &tall->rows[row_index];

		if (!row->row || !row->row->visible)
			continue;
		for (column_index = 0; column_index < tall->column_count; column_index++)
		{
			if (row->badge[column_index] != widget)
				continue;
			box = tall_box_of(tall, widget);
			if (box && tall_badge_box((real)(offset.x + widget->horizontal_offset),
					(real)(offset.y + widget->vertical_offset), box->width, at))
			{
				tall_rounded(at[0], at[1], at[2], at[3], (real)TALL_BADGE_HEIGHT * 0.5f, 1.0f,
					(pixel32)((unsigned long)TALL_CONTROL_FILL_FOCUSED << 24 | TALL_CONTROL_BLUE),
					(pixel32)(0xFFUL << 24 | TALL_CONTROL_BLUE));
			}
			return;
		}
	}
}

/* a control cell's control (kind="control"), drawn as its words' widget
is, under its choices' words: segments in one ring split by rules, the
chosen one filled and ringed; a bar's track ringed between its arrows,
filled to its value, a notch at its mark; a pip's capsule, filled when on.
Each shape one rounded box; a third as strong for a control not enabled */
static void tall_control_draw(struct screen_tall *tall, struct widget_instance const *widget, point2d offset)
{
	short row_index, column_index;

	for (row_index = 0; row_index < tall->row_count; row_index++)
	{
		struct screen_row_widgets const *row = &tall->rows[row_index];

		if (!row->row || !row->row->visible)
			continue;
		for (column_index = 0; column_index < tall->column_count; column_index++)
		{
			short control = row->control[column_index];
			boolean focused = row->control_focused[column_index] != 0;
			boolean disabled = row->control_disabled[column_index] != 0;
			unsigned long alpha = disabled ? 0x55UL : 0xFFUL;
			struct screen_box const *box;
			short left, width;
			real x0, x1, y0, y1;
			pixel32 ring, fill;

			if (row->text[column_index] != widget || !widget->visible ||
				(control == MENU_TABLE_CONTROL_NONE && !row->control_spin[column_index]))
			{
				continue;
			}
			box = tall_box_of(tall, widget);
			if (!box)
				continue;
			if (control == MENU_TABLE_CONTROL_PIP)
			{
				/* (after left words, before right ones) */
				short words = row->control_words[column_index];
				real at = !tall->columns[column_index].block->right ?
					(real)(offset.x + widget->horizontal_offset + words + TALL_CONTROL_PIP_GAP) :
					(real)(offset.x + widget->horizontal_offset + tall_width(tall, row->text[column_index]) - words -
						TALL_CONTROL_PIP_GAP - TALL_CONTROL_PIP_WIDTH);
				real top = (real)(offset.y + widget->vertical_offset) +
					(real)(row->control_line[column_index] - TALL_CONTROL_PIP_HEIGHT) * 0.5f;

				tall_rounded(at, top, at + TALL_CONTROL_PIP_WIDTH, top + TALL_CONTROL_PIP_HEIGHT,
					TALL_CONTROL_PIP_HEIGHT * 0.5f, 1.0f, row->control_value[column_index] > 0 ?
					(pixel32)(alpha << 24 | TALL_CONTROL_BLUE) : 0, (pixel32)(alpha << 24 | TALL_CONTROL_BLUE));
				continue;
			}
			tall_control_span(row, column_index, &left, &width);
			x0 = (real)(offset.x + widget->horizontal_offset + left - box->at_x);
			x1 = x0 + (real)width;
			y0 = (real)(offset.y + widget->vertical_offset) +
				(real)(row->control_line[column_index] - TALL_CONTROL_HEIGHT) * 0.5f;
			y1 = y0 + (real)TALL_CONTROL_HEIGHT;
			ring = (pixel32)((unsigned long)((focused ? TALL_CONTROL_RING_FOCUSED : TALL_CONTROL_RING) /
				(disabled ? 3 : 1)) << 24 | TALL_CONTROL_BLUE);
			fill = (pixel32)((unsigned long)((focused ? TALL_CONTROL_FILL_FOCUSED : TALL_CONTROL_FILL) /
				(disabled ? 3 : 1)) << 24 | TALL_CONTROL_BLUE);
			/* (its column's arrows at its ends, a bar between them) */
			if (row->control_spin[column_index])
			{
				tall_arrows_draw(tall, row, (short)column_index, x0, x1, (y0 + y1) * 0.5f);
				x0 += (real)(TALL_ARROWS_ROOM - TALL_CONTROL_ARROW);
				x1 -= (real)(TALL_ARROWS_ROOM - TALL_CONTROL_ARROW);
				if (control == MENU_TABLE_CONTROL_NONE)
					continue;
			}
			if (control == MENU_TABLE_CONTROL_BAR)
			{
				short value = (short)PIN(row->control_value[column_index], 0, 1000);
				short mark = row->control_mark[column_index];
				real filled;

				x0 += (real)TALL_CONTROL_ARROW;
				x1 -= (real)TALL_CONTROL_ARROW;
				filled = x0 + (x1 - x0) * (real)value / 1000.0f;
				/* (filled to its value, none at its least: one box, its
				corners no rounder than half its length; between its column's
				arrows, Custom Edition's slider's fill: rounded at its start,
				its end square but over the last of the way, one path,
				tall_bar_end_radius; cut to a scrolled table's window, the
				box) */
				if (value > 0 && row->control_spin[column_index] && !tall_band.on)
					menu_shape_bar_fill(x0, y0, MAX(filled, x0 + 2.0f * TALL_CONTROL_RADIUS), y1, TALL_CONTROL_RADIUS,
						tall_bar_end_radius(value, TALL_CONTROL_RADIUS), fill);
				else if (value > 0)
					tall_rounded(x0, y0, filled, y1, MIN(TALL_CONTROL_RADIUS, (filled - x0) * 0.5f), 0.0f,
						fill, 0);
				tall_rounded(x0, y0, x1, y1, TALL_CONTROL_RADIUS, 2.0f, 0, ring);
				/* (between its column's arrows: its grip at the value, as
				Custom Edition's sliders have it; under the value's words its
				ring alone; no notch at its mark) */
				if (row->control_spin[column_index])
				{
					struct widget_instance *words = row->choice[column_index][0];
					real left = tall_bar_grip_left(filled, x0, x1, TALL_BAR_GRIP_WIDTH);
					real half = words && words->visible && words->parameters.text_box.text ?
						(real)pc_menu_text_width(words, (unsigned short const *)words->parameters.text_box.text) * 0.5f +
						TALL_CONTROL_INSET : 0.0f;
					unsigned long alpha = disabled ? 0x55UL : 0xFFUL;

					tall_rounded(left, y0 - TALL_BAR_GRIP_REACH, left + TALL_BAR_GRIP_WIDTH, y1 + TALL_BAR_GRIP_REACH,
						TALL_BAR_GRIP_RADIUS, 1.5f, tall_bar_grip_hollow(left, TALL_BAR_GRIP_WIDTH, (x0 + x1) * 0.5f,
						half) ? 0 : (pixel32)(alpha << 24 | TALL_BAR_GRIP), (pixel32)(alpha << 24 | TALL_CONTROL_CHOSEN_RING));
				}
				else if (mark != NONE)
				{
					real at = x0 + (x1 - x0) * (real)PIN(mark, 0, 1000) / 1000.0f;
					pixel32 notch = (pixel32)((unsigned long)(TALL_CONTROL_NOTCH / (disabled ? 3 : 1)) << 24 |
						TALL_CONTROL_BLUE);

					at = PIN(at, x0 + 2.0f, x1 - 3.0f);
					tall_rounded(at, y0 + 5.0f, at + 1.0f, y0 + 12.0f, 0.0f, 0.0f, notch, 0);
				}
			}
			else if (control == MENU_TABLE_CONTROL_SEGMENTS)
			{
				short count = row->control_count[column_index];
				short chosen = row->control_value[column_index];
				short segment;

				/* (the chosen one filled and ringed inside the ring; an end's
				with the ring's corners) */
				if (chosen >= 0 && chosen < count)
				{
					real from = x0 + (x1 - x0) * (real)chosen / (real)count;
					real to = x0 + (x1 - x0) * (real)(chosen + 1) / (real)count;

					tall_rounded(from, y0, to, y1, chosen == 0 || chosen == count - 1 ?
						TALL_CONTROL_RADIUS : 0.0f, 2.0f, (pixel32)(alpha << 24 | TALL_CONTROL_CHOSEN),
						(pixel32)(alpha << 24 | TALL_CONTROL_CHOSEN_RING));
				}
				tall_rounded(x0, y0, x1, y1, TALL_CONTROL_RADIUS, 1.0f, 0, ring);
				for (segment = 1; segment < count; segment++)
				{
					real at = x0 + (x1 - x0) * (real)segment / (real)count;

					tall_rounded(at, y0 + 1.0f, at + 1.0f, y1 - 1.0f, 0.0f, 0.0f, ring, 0);
				}
			}
		}
	}
}

static void tall_chat_keyboard_draw(struct screen_tall *tall, point2d offset)
{
	int keyboard = FALSE;
	short screen_width = (short)halo_screen_width();
	short ui_offset = (short)((screen_width - SCREEN_WIDTH) / 2);
	struct screen_box const *panel = tall->panel_widget ? tall_box_of(tall, tall->panel_widget) : NULL;
	short x0, x1, y1, y0;

	if (!tall->chat_source || !tall->chat_source->keyboard || !tall->chat_source->typed(&keyboard) || !keyboard)
		return;
	if (ui_widget_port_touch_menus() || !panel)
	{
		x0 = (short)(SCREEN_WIDTH / 2 - 260);
		x1 = (short)(SCREEN_WIDTH / 2 + 260);
		y1 = (short)(SCREEN_HEIGHT - 8);
	}
	else
	{
		x0 = panel->at_x;
		x1 = (short)(panel->at_x + tall_width(tall, tall->panel_widget));
		y1 = (short)(TALL_PANEL_Y + TALL_PANEL_HEIGHT - tall->lift - 4);
	}
	y0 = (short)(y1 - 5 * TALL_CHAT_KEYBOARD_ROW);
	{
		short font_width;
		long font = tall->chat_input ? ui_widget_port_text_box_font(tall->chat_input, &font_width) : NONE;

		tall->chat_source->keyboard(font, (short)(offset.x + x0), (short)(offset.y + y0), (short)(offset.x + x1),
			(short)(offset.y + y1), screen_width, (short)SCREEN_HEIGHT);
	}
	(void)ui_offset;
}

/* the column titles passed over by the d-pad and the stick with a
controller's prompts (the pointer's alone then: X sorts, R3 searches, and
their row lit nothing, so a press of A there sorted the list in place of
joining the game the row and the panel showed): the focus moved onto them
goes on the way it came, down from the tabs to the first row (or the next
block below), up from the rows to the tabs (or the next block above). With
the keyboard's prompts they stay a stop of the arrows, as they were (Enter
sorts); the pointer still focuses and clicks them */
static void tall_titles_passed(struct screen_tall *tall)
{
	struct widget_instance *focused = tall->body->focused_child;
	struct widget_instance *each, *tail;
	boolean down = FALSE;

	if (focused && focused == tall->titles && focused != tall->focus_last && !ui_widget_port_pointer_focused() &&
		!halo_keyboard_prompts() && !tall_search_editing(tall))
	{
		/* (down: it came from a block before the titles in the body) */
		for (each = tall->titles->previous; each; each = each->previous)
			down |= each == tall->focus_last;
		for (tail = tall->body->child; tail && tail->next; tail = tail->next)
			;
		each = down ? tall->titles->next : tall->titles->previous;
		while (each != tall->titles)
		{
			if (!each)
				each = down ? tall->body->child : tail;
			else if (each->visible && !each->disabled)
				break;
			else
				each = down ? each->next : each->previous;
		}
		if (each && each != tall->titles)
			tall_focus(tall->body, each);
	}
	tall->focus_last = tall->body->focused_child;
}

/* ---------- events */

/* a target's action run: a row's (the table's do, or a cell's of a column
with its own do, clicked), a title's (its sort), a tab's, a button's; a
search's part begun, ended or cleared */
static boolean tall_do(struct screen_open *open, struct widget_instance *widget, struct event_record *event,
	boolean *deleted)
{
	struct screen_tall *tall = tall_of(open);
	long index;

	*deleted = FALSE;
	for (index = 0; tall && index < tall->target_count; index++)
	{
		struct screen_target const *target = &tall->targets[index];
		boolean result;

		if (target->widget != widget)
			continue;
		switch (target->kind)
		{
		case _target_search_icon:
		case _target_search_field:
			/* (typed into, or if it is, left with its words; a touchscreen's
			typed into again, its keyboard back) */
			if (target->kind == _target_search_field && tall_search_editing(tall) &&
				tall->search_editing == target->index && !ui_widget_port_touch_menus())
			{
				tall_search_end(tall);
				return TRUE;
			}
			tall_search_begin(tall, target->index);
			return TRUE;
		case _target_search_clear:
			tall_search_clear(tall, target->index);
			ui_play_audio_feedback_sound(TALL_SOUND_BACK);
			return TRUE;
		case _target_row:
		{
			long column_index;
			short x, y;
			boolean clicked = FALSE;

			/* (a click or a tap on a heading's words where it is the way
			back: gone back, as B, not the chosen row's A) */
			if (tall->source && tall->source->heading_click && (clicked = ui_widget_port_take_click(&x, &y)) != FALSE)
			{
				short slot;

				for (slot = 0; slot < tall->row_count; slot++)
				{
					if (tall_heading_back_at(tall, &tall->rows[slot], x, y))
						return tall->source->heading_click((short)(tall->view.first + slot), 1) != 0;
				}
			}
			/* (a click on a plate's pin mark, where it shows one, from the
			plate's left to its cells: the table's pin) */
			if (tall->plates && tall->rows[target->index].pinnable &&
				(clicked || (clicked = ui_widget_port_take_click(&x, &y)) != FALSE))
			{
				short left = tall_box_of(tall, tall->rows[target->index].row)->at_x;

				clicked = TRUE;
				if (x >= left && x < left + TALL_PLATE_CELLS_X + TALL_PLATE_PIN_ROOM +
					MAX(tall_pin_in(tall->rows[target->index].in), 0))
				{
					screen_action_row = target->index;
					result = screen_action_run(widget, event, tall->table->pin_action, deleted);
					screen_action_row = NONE;
					return result;
				}
			}
			/* (a click on a cell of a column of its own do: that) */
			for (column_index = 0; column_index < tall->column_count; column_index++)
			{
				struct widget_instance *cell = tall->rows[target->index].picture[column_index];

				if (!tall->columns[column_index].block->action || !cell || !cell->visible)
					continue;
				if (clicked || (clicked = ui_widget_port_take_click(&x, &y)) != FALSE)
				{
					short left = tall_box_of(tall, cell)->at_x;

					if (x >= left - 4 && x < left + 20)
					{
						screen_action_row = target->index;
						result = screen_action_run(widget, event, tall->columns[column_index].block->action, deleted);
						screen_action_row = NONE;
						return result;
					}
				}
				break;
			}
			/* (a click or a tap on a control cell's bar's arrow: the table's
			left or right, as the keys; on its segments or its bar: where along
			them, for its column's do, else the table's; on words between its
			column's arrows, its left half or its right, as an arrow) */
			for (column_index = 0; column_index < tall->column_count; column_index++)
			{
				struct screen_row_widgets const *row = &tall->rows[target->index];
				char const *action = target->action;
				short side;

				if (row->control[column_index] != MENU_TABLE_CONTROL_SEGMENTS &&
					row->control[column_index] != MENU_TABLE_CONTROL_BAR && !row->control_spin[column_index])
				{
					continue;
				}
				if (!clicked && !(clicked = ui_widget_port_take_click(&x, &y)))
					break;
				side = tall_control_arrow(row, (short)column_index, x);
				if (side)
					action = side < 0 ? tall->table->left_action : tall->table->right_action;
				else
				{
					menu_table_control_pick = tall_control_at(row, (short)column_index, x);
					/* (a second click on a slider's bar of a table scrolling
					by the pixel, soon and close by: its number typed) */
					if (tall->scrolls && menu_table_control_pick != NONE &&
						row->control[column_index] == MENU_TABLE_CONTROL_BAR &&
						menu_slider_press(&tall->slider_clicks, (float)x, (float)y, 0.0f, 1.0f,
							(long)ui_widget_port_milliseconds()) == MENU_SLIDER_DOUBLE)
					{
						menu_table_control_pick = MENU_TABLE_CONTROL_TYPED;
					}
					if (menu_table_control_pick != NONE && tall->columns[column_index].block->action)
						action = tall->columns[column_index].block->action;
				}
				/* (a click off a bar and its arrows: the row focused, its
				value as it was) */
				if (tall_control_click_focuses(row->control[column_index], side, menu_table_control_pick))
					return TRUE;
				if (!action)
				{
					menu_table_control_pick = NONE;
					return FALSE;
				}
				if (tall->plates)
					menu_table_list_anchor = tall_anchor_width(tall, target->index);
				screen_action_row = target->index;
				result = screen_action_run(widget, event, action, deleted);
				screen_action_row = NONE;
				menu_table_control_pick = NONE;
				return result;
			}
			if (!target->action)
				return FALSE;
			if (tall->plates)
				menu_table_list_anchor = tall_anchor_width(tall, target->index);
			screen_action_row = target->index;
			result = screen_action_run(widget, event, target->action, deleted);
			screen_action_row = NONE;
			return result;
		}
		case _target_chat:
			return target->action && screen_action_run(widget, event, target->action, deleted);
		case _target_choice:
		{
			/* (if the choice has a do action (e.g. MAP/MODE picker), clicking
			the left/right arrow cycles it while clicking the center or pressing
			A/Enter runs do; otherwise left half steps left, right half right) */
			struct screen_line const *line = &tall->lines[target->index];
			short x, y;
			char const *action = line->block->action ? line->block->action : line->block->right_action;

			if (line->widget->disabled)
				return FALSE;
			if (ui_widget_port_take_click(&x, &y))
			{
				struct screen_box const *box = tall_box_of(tall, line->widget);
				short width = tall_width(tall, line->widget);

				if (box && line->block->action)
				{
					if (x >= box->at_x + PANEL_CHOICE_VALUE_X - 4 && x < box->at_x + PANEL_CHOICE_VALUE_X + 18)
						action = line->block->left_action;
					else if (x > box->at_x + width - 22)
						action = line->block->right_action;
				}
				else if (box && x < box->at_x + width / 2 + PANEL_CHOICE_VALUE_X / 2)
					action = line->block->left_action;
			}
			result = screen_action_run(widget, event, action, deleted);
			if (result && !*deleted)
				ui_play_audio_feedback_sound(TALL_SOUND_FORWARD);
			return result;
		}
		default:
			return target->action && screen_action_run(widget, event, target->action, deleted);
		}
	}
	return FALSE;
}

/* left or right (step -1 or 1) on a widget of the screen: a choice's left
or right, a row's its table's (its row given), FALSE for what it leaves */
static boolean tall_step(struct screen_open *open, struct widget_instance *widget, struct event_record *event,
	boolean *deleted, short step)
{
	struct screen_tall *tall = tall_of(open);
	long index;

	*deleted = FALSE;
	for (index = 0; tall && index < tall->target_count; index++)
	{
		struct screen_target const *target = &tall->targets[index];
		char const *action = NULL;
		boolean result;

		if (target->widget != widget)
			continue;
		if (target->kind == _target_choice)
		{
			struct screen_line const *line = &tall->lines[target->index];

			if (line->widget->disabled)
				return FALSE;
			action = step < 0 ? line->block->left_action : line->block->right_action;
		}
		else if (target->kind == _target_row)
			action = step < 0 ? tall->table->left_action : tall->table->right_action;
		if (!action)
			return FALSE;
		screen_action_row = target->kind == _target_row ? target->index : NONE;
		result = screen_action_run(widget, event, action, deleted);
		screen_action_row = NONE;
		if (result && !*deleted && target->kind == _target_choice)
			ui_play_audio_feedback_sound(TALL_SOUND_FORWARD);
		return result;
	}
	return FALSE;
}

/* a key pressed on the screen: a button's of its own do (the bar's, the
band's, a panel's or a table's: the key whose button is shown), LB and RB
the tabs either side (their do), B while a search is typed into its words
cleared; FALSE for what the screen leaves to its widgets */
static boolean tall_key(struct screen_open *open, struct widget_instance *screen, struct event_record *event,
	boolean *deleted)
{
	struct screen_tall *tall = tall_of(open);
	short button, keys_tab;
	long index;

	*deleted = FALSE;
	if (!tall || event->type != SCREEN_EVENT_BUTTON || event->data.button.value != 1)
		return FALSE;
	button = event->data.button.index;
	/* (the tab a key chose, its RB's: tall_keys_poll) */
	keys_tab = button == _gamepad_analog_button_black ? tall->keys_tab : NONE;
	if (button == _gamepad_analog_button_black)
		tall->keys_tab = NONE;
	if (tall_search_editing(tall) && (button == _gamepad_analog_button_b || button == _gamepad_binary_button_back))
	{
		tall_search_clear(tall, tall->search_editing);
		ui_play_audio_feedback_sound(TALL_SOUND_BACK);
		return TRUE;
	}
	if (tall->strip && tall->strip->visible && tall->tab_count &&
		(button == _gamepad_analog_button_white || button == _gamepad_analog_button_black))
	{
		short step = button == _gamepad_analog_button_black ? 1 : -1;
		short at = (short)(tall->tab_shown == NONE ? 0 : tall->tab_shown), tries;

		/* (RB a key posted: the tab it chose, tall_keys_poll; else the next tab
		that way, past a hidden tab, tab_hidden) */
		if (keys_tab != NONE && step > 0)
			at = (short)((keys_tab + tall->tab_count) % tall->tab_count);
		else
		{
			for (tries = 0; tries < tall->tab_count; tries++)
			{
				at = (short)((at + step + tall->tab_count) % tall->tab_count);
				if (!tall->tab_hidden[at])
					break;
			}
		}
		return screen_action_run(screen, event, tall->tab_blocks[at]->action, deleted);
	}
	{
		struct screen_prompt *prompts[TALL_MAXIMUM_PROMPTS + TALL_MAXIMUM_PANELS * TALL_MAXIMUM_PANEL_BUTTONS + 2];
		long count = 0, made;

		for (index = 0; index < tall->prompt_count; index++)
			prompts[count++] = &tall->prompts[index];
		prompts[count++] = &tall->header_button;
		for (index = 0; index < tall->panel_count; index++)
		{
			for (made = 0; made < tall->panels[index].button_count; made++)
				prompts[count++] = &tall->panels[index].buttons[made];
		}
		prompts[count++] = &tall->table_button;
		for (index = 0; index < count; index++)
		{
			struct screen_prompt *prompt = prompts[index];

			if (!prompt->widget || !prompt->block || !prompt->block->action ||
				!(prompt->widget->visible || (prompt->block->key_only && tall_shown(tall, prompt->block))) ||
				(prompt->widget->parent && !prompt->widget->parent->visible) ||
				tall_key_button(prompt->key) != button || !strcmp(prompt->key, "accept"))
			{
				continue;
			}
			return screen_action_run(screen, event, prompt->block->action, deleted);
		}
	}
	return FALSE;
}

/* a prompt of the bar chosen (A, a click or a tap on it): its do, else its
key pressed */
static boolean tall_prompt(struct screen_open *open, struct widget_instance *widget, struct event_record *event,
	boolean *deleted, short controller)
{
	struct screen_tall *tall = tall_of(open);
	long index;

	*deleted = FALSE;
	for (index = 0; tall && index < tall->prompt_count; index++)
	{
		struct screen_prompt *prompt = &tall->prompts[index];

		if (prompt->widget != widget)
			continue;
		if (prompt->block->action)
			return screen_action_run(widget, event, prompt->block->action, deleted);
		if (!strcmp(prompt->key, "accept"))
		{
			struct widget_instance *focused = tall->body->focused_child;

			return focused && focused != tall->bar && tall_do(open, focused, event, deleted);
		}
		event_manager_post_button(controller, tall_key_button(prompt->key));
		return TRUE;
	}
	return FALSE;
}

/* "search next" (the next of the screen's searches typed into, from the
first) and "search clear" (every one's words cleared, the focus on the
first row) */
static boolean screen_call_search(struct widget_instance *widget, struct event_record *event, char const *name,
	boolean *deleted)
{
	struct screen_open *open = screen_open_of(widget_instance_get_topmost_parent(widget));
	struct screen_tall *tall = open ? tall_of(open) : NULL;
	short index;

	(void)event;
	*deleted = FALSE;
	if (!tall || !tall->search_count)
		return FALSE;
	if (!strcmp(name, "search next"))
	{
		short next = tall_search_editing(tall) ? (short)((tall->search_editing + 1) % tall->search_count) : 0;

		tall_search_begin(tall, next);
		return TRUE;
	}
	for (index = 0; index < tall->search_count; index++)
		tall_search_clear(tall, index);
	ui_play_audio_feedback_sound(TALL_SOUND_BACK);
	return TRUE;
}

/* a panel's Spartan's original picture and a panel's <picture>: drawn
whole, shrunk or grown to their boxes (menu_screen_picture_stretched) */
static boolean tall_stretched(struct widget_instance const *widget)
{
	long open_index, index;

	for (open_index = 0; open_index < SCREEN_MAXIMUM_OPEN; open_index++)
	{
		struct screen_tall *tall = tall_screens[open_index];

		for (index = 0; tall && screens.open[open_index].widget && index < tall->line_count; index++)
		{
			if (tall->lines[index].widget == widget && (tall->lines[index].block->kind == MENU_SCREEN_SPARTAN ||
				tall->lines[index].block->kind == MENU_SCREEN_PICTURE))
			{
				return TRUE;
			}
		}
	}
	return FALSE;
}

/* the hooks' boxes: a block's width and picture where its screen says */
static boolean tall_picture_of(struct widget_instance const *widget, long *bitmap_tag, rectangle2d *bounds)
{
	long open_index;

	for (open_index = 0; open_index < SCREEN_MAXIMUM_OPEN; open_index++)
	{
		struct screen_tall *tall = tall_screens[open_index];
		struct screen_box const *box;

		if (!tall || !screens.open[open_index].widget)
			continue;
		box = tall_box_of(tall, widget);
		if (!box)
			continue;
		*bitmap_tag = box->picture;
		if (box->width)
			bounds->x1 = (short)(bounds->x0 + box->width);
		bounds->x1 = (short)(bounds->x1 + tall_wide(box->dw, TRUE, box->centred));
		if (box->height)
			bounds->y1 = (short)(bounds->y0 + box->height);
		return box->width || box->height || box->dw || box->picture != NONE;
	}
	return FALSE;
}

static boolean tall_color_of(struct widget_instance const *widget, real_argb_color *color)
{
	long open_index;

	for (open_index = 0; open_index < SCREEN_MAXIMUM_OPEN; open_index++)
	{
		struct screen_tall *tall = tall_screens[open_index];
		struct screen_box const *box;

		if (!tall || !screens.open[open_index].widget)
			continue;
		box = tall_box_of(tall, widget);
		if (!box || !box->color)
			continue;
		color->red = (real)((box->color >> 24) & 0xFF) / 255.0f;
		color->green = (real)((box->color >> 16) & 0xFF) / 255.0f;
		color->blue = (real)((box->color >> 8) & 0xFF) / 255.0f;
		return TRUE;
	}
	return FALSE;
}
