# Menus

The game's menus are the PC version's (Halo Custom Edition's): its main menu
and every screen it leads to. They are XML files in this folder, which the
game builds into its own widget tags when the menus' map (`ui.map`) loads
(`port/linux/game/menu_tags.c`). They then work like the Xbox's menus: with a
controller, the keyboard and the mouse, on every port.

| Path | Contents |
| --- | --- |
| `ce/*.xml` | The PC version's screens, one file for each folder of its tags, laid out as it has them; `ce/strings.xml` their text, `ce/bitmaps.xml` their pictures |
| `ce/shell/...png` | The pictures, drawn from the high-res redraws in `svg/` (up to 4x), or a painted redraw's PNG as it is (`ce_menus.py`'s `PAINTED_BITMAPS`: the title art, 6x), else empty (no picture shows) |
| `vector/elements/*.svg` | Vector elements the game draws (a `<frame svg=...>`, `port/linux/src/menu_vector.c`), from the menu vector rebuilds' element library (AGPL-3.0; the redraws' own SVGs, no captures or decoded game data): the light ones (frames and panels, nine-sliced by `slice=`; none yet) at the size they are shown, the heavy ones (filters, hundreds of paths; none now) when the game is built, at 4K's size (`tools/embed_assets.py`; the picture is never committed). `ce_menus.py`'s `VECTOR_BITMAPS` and `VECTOR_PORT_BITMAPS` name them |
| `NON_HANDDRAWN.md` | The pictures that are not redraws: those drawn from the Xbox's map (the player's own), and the empty frames, to be redrawn |
| `UNWIRED.md` | The menus' functions that do nothing yet: the lists they fill are empty, and the settings they change do not change |
| `model/` | The menu engine's model of the generated screens (`docs/menu_engine.md`): `settings.xml`, the settings screens' rows and geometries (`tools/port_settings.py`), `look/`, every widget's look (`tools/menu_look.py`; Settings' in its tall layout), `behaviour/`, every widget's behaviour (`tools/menu_behaviour.py`), and `nodes.xml`, the setup screens' nodes and their rows' conditions (`tools/menu_nodes.py`) |
| `menus.json` | The files the game embeds |

`tools/ce_menus.py` writes all of them from the PC version's tags and the
redraws, but the settings screens (Controls Setup, Gamepads, Mouse, Audio,
Video and Network Setup), which `tools/port_settings.py` writes in their
style with what this port has to set: config.toml's settings (a window or
the full screen, the frame rate, the volumes, internet play, the
multiplayer HUD), the profile's controller settings, and the keyboard and
mouse's controls; and the VR build's VR Setup (VR Controls and VR
Display, from an item of the profile menu with `platform="vr"`).
`python3 tools/port_settings.py` writes those screens alone, which need
none of the PC version's tags: a value added to a setting's spinner is one
more pair in its row there.

To change the menus without building the game, put files in a `menus` folder
next to `config.toml`. A file with the same path as one here replaces it. On
the desktop, any other `.xml` file there is added too. A PNG or SVG that a
`<frame>` names is found there first. If any file has a problem, the log names the
file, the line and the problem, and the game uses the Xbox's menus. The
setting `display.menus = "xbox"` also uses them. `debug.menu_open` starts on
one screen (by its name, `main_menu/settings_select/...`), for looking at it.

## Writing them again

`tools/ce_menus.py` writes every file in `ce/` and `menus.json` again,
the settings screens too (it runs `tools/port_settings.py`'s).
`tools/menus_regen.sh` runs it with its inputs, kept in a folder outside the
repository (`$MENU_INPUTS`, else `~/dev/menu-inputs`; the tags are the
game's data, never committed):

```sh
tools/menus_regen.sh --fetch   # gets the inputs, once
tools/menus_regen.sh           # writes the menus again
git status                     # only the screens meant to change
```

`--fetch` needs `git` and `python3`; the run needs `rsvg-convert`
(`librsvg2-bin`, Homebrew's `librsvg`). The inputs, as ce_menus.py's
options:

- `--tags`: the PC version's tags (its `ui\shell` widgets, strings and
  bitmaps): `tags/` of [halopc-restored](https://github.com/Aerocatia/halopc-restored)
  at the commit `HALOPC_RESTORED_COMMIT` in `menus_regen.sh`.
- `--definitions`: Invader's tag definitions, which say how the tags are
  laid out: `src/tag/hek/definition` of
  [Invader](https://github.com/SnowyMouse/invader) at `INVADER_COMMIT`.
- `--redraws`: the hand-made SVG redraws (ui-svg-handmade), copied to
  `svg/`. `svg/` has every redraw the menus draw, so `menus_regen.sh` copies
  it into the inputs' `redraws/` before each run; a new redraw goes there.

ce_menus.py needs Pillow, NumPy, SciPy and fontTools (`--fetch` puts them in
the inputs' `venv/`). Its output does not depend on the computer: the titles
are laid out by FreeType alone (not Raqm, which some Pillows have), and a
picture drawn the same as before keeps its file (zlib's builds compress it
differently). It writes every file; then `ninja linux_x86_64` (or
`ninja linux_arm64`, `ninja android`) embeds them in the game.

A settings screen (Controls Setup, Gamepads, Mouse, Audio, Video or Network
Setup) is changed in `tools/port_settings.py`, not in its XML, and written
with the command above.

`python3 tools/ce_menus.py --port-pictures` writes the port's own screens and
the pictures `tools/port_settings.py` draws (Settings', the shared parts,
the campaign's) without the PC version's tags: their entries in
`ce/bitmaps.xml`, each frame drawn again only where its SVG changed, the
files of those no screen names any more removed, and `menus.json`. The
rest of `ce/bitmaps.xml` stays as it is. It needs `rsvg-convert`, Pillow and
NumPy.

## Merging

The files `tools/ce_menus.py` writes (`ce/`, `port_svg/`, `model/`,
`menus.json`, `NON_HANDDRAWN.md`, `UNWIRED.md`) stay committed, so that no
build (Android, iOS, Windows, the releases) needs the PC version's tags, and
are never merged by hand. Once per clone:

```sh
tools/git_setup.sh
```

sets up the `menus-generated` merge driver (`.gitattributes`): a merge takes
our side of a generated file without a conflict, and its post-merge hook
writes the menus again from the merged sources when both sides changed
them, folded into the merge commit. A merge stopped by a conflict in a
source (`tools/port_settings.py`, say): resolve that, then the one command

```sh
tools/menus_regen.sh --resolve
```

writes the menus again, fetching the inputs if needed, and stages them,
whatever their conflicts; `git commit` finishes. CI's merge checks run
`tools/menus_regen.sh --check`, which fails when the committed files are not
what the generator writes (a merge or a change made without it).

## Elements

A file holds one `<menus>` element (`root` names the main menu's widget, in
one file; `main_menu` if none does). It holds `<bitmap>`, `<strings>` and
`<widget>` elements. All files share one set of names. Wherever a name is
asked for, one with a backslash is a tag of the map instead
(`ui\shell\bitmaps\white`).

### `<bitmap>`

```xml
<bitmap name="bitmaps/list_item_bkd">
	<frame png="ce/shell/bitmaps/list_item_bkd__0.png" width="256" height="32"/>
	<frame png="ce/shell/bitmaps/list_item_bkd__1.png" width="256" height="32"/>
</bitmap>
```

A picture for widgets. Each `<frame>` is an 8-bit RGBA PNG and its size in
the 640x480 menu screen (the PNG is a whole multiple of it), or a frame of a
bitmap of the map: `<frame map="ui\shell\...\profile_options" index="1"/>`. (Or
`frames="a.png b.png"` with one `width` and `height` for all.) A widget draws
its bitmap from the top left, one unit to a texel, cut to the widget's size.
A map's frame with a `width` and `height` is drawn scaled to that size
instead, from `x` and `y` in the widget (0 if not given).
A list's item shows frame 1 while it has the focus and frame 0 otherwise, if
the bitmap has exactly two frames; the game's functions choose others.

### `<strings>`

```xml
<strings name="main_menu/main_menu_options">
	<string text="NEW CAMPAIGN"/>
	<string text="LOAD CAMPAIGN"/>
</strings>
```

A list of texts, which widgets show by number. `\n` starts a new line.

A list may name the PC version's list of the same texts with `map=` (its tag,
`ui\shell\main_menu\main_menu_options`), and each of its texts that is one
of that list's its number there (`<string text="NEW CAMPAIGN" map="0"/>`).
Each Custom Edition has that list in its language in its `loc.map`: with
`display.menu_language = "maps"`, a text with a number is the list's from
the `loc.map` in `custom_maps`, when it has the list and the number. A text
without one (the port's own) is always the file's.

### `<widget>`

A screen, or a part of one. Its children are `<widget>` elements in it, or
`<child widget="name" x="" y=""/>` for one defined elsewhere (a widget can
be a child of many).

| Attribute | Value |
| --- | --- |
| `name` | Its name, unique (the game knows it as `pc\<name>`, and shows the last part) |
| `type` | `container` (the default), `text`, `spinner` or `column_list` |
| `x`, `y` | Where it is in its parent (a `<widget>` inside another) |
| `left`, `top`, `width`, `height` | Its area; 0, 0, 640 and 480 if not given |
| `flags` | Widget flags (below), separated by spaces |
| `bitmap` | Its background: a `<bitmap>` |
| `string_list`, `string_index` | Its text: a `<strings>` and the number in it |
| `text` | Its text, given here |
| `font` | `large`, `small`, `terminal`, `heading` (the port's: `large`'s measures, drawn in OpenCE by the high-res text; `large` where the map has no `large_ui`), or a font tag of the map |
| `color` | The text's colour, `#RRGGBB` or `#AARRGGBB`. Focused text is white. |
| `align`, `text_x`, `text_y` | `left`, `right` or `center`, and where the text starts in it |
| `text_flags` | `editable`, `password`, `flashing`, `no_focus_test`, or the port's `wrap`: its text wrapped to its width less `text_x` each side (its written line breaks kept; with the port's `unbreak` too, made spaces, a word broken with a hyphen whole again), in the smaller font or drawn smaller where it would be taller than its height less `text_y` above and below |
| `list_flags` | `items_in_code`, `items_from_strings` (a spinner showing its strings), `one_tooltip`, `single_preview` |
| `strings`, `setting`, `values` | A spinner's values as shown, separated by `\|`; its `config.toml` setting and the values written for each (`port setting load` and `port setting save`) |
| `header_bitmap`, `footer_bitmap`, `header_bounds`, `footer_bounds` | A list's header and footer: a `<bitmap>` and "top left bottom right" |
| `description` | A column list's extended description: a widget |
| `controller` | `1` to `4`, or `any` (the default); a `<child>`'s or `child_controller`: the one it is for |
| `auto_close`, `auto_close_fade` | It closes itself after this many milliseconds, fading for this many |
| `wide` | "dx dw": on a 16:9 screen the widget (and what is in it) moves dx and is dw wider, and on a narrower one by its part of that (none at 4:3); a wider one has 16:9's. Below |
| `radius` | Its picture's corners cut round by this many units (1 to 64), drawn at the display's resolution: nothing of the picture past them (the campaign's mission pictures) |
| `platform` | `desktop`, `android` or `web`, or several separated by spaces: it is only there; `vr`: only in the VR build while it plays in the headset; `touch`: the touchscreen's builds (Android, iOS, or `debug.touch_menus`), `pointer`: the others; `computer`: the desktop's builds but iOS's. Every element takes this. |

Widget flags: `pass_unhandled_to_focused_child` (an event it does not handle
goes to its focused child: a screen needs it for its list to get events),
`pass_unhandled_to_all_children`, `pass_handled_to_all_children`,
`up_down_tabs_items`, `left_right_tabs_items`, `up_down_tabs_children`,
`left_right_tabs_children`, `no_focused_child`, `pause_game`, `flash_bitmap`,
`render_any_controller`, `main_menu_if_no_history`, `tag_controller_index`,
`nifty_fx`, `no_history`, and the PC version's `force_handle_mouse` and
`no_widescreen_fill`, which this engine has no use for. The port's, for the
touchscreen's wide screens (where the menus are laid out for touch: the
`touch` platform), which elsewhere do nothing: `anchor_left` and
`anchor_right` move the widget (and what is in it) to the screen's left or
right edge, by as much as the screen is wider than the menus' 640 on that
side; `stretch` draws its picture wider by both sides' width, from its left
(a panel that reaches from the menus' middle to the right edge); `foot` moves
the widget (and what is in it) up by the tall layout's footer's lift (16
units, `tools/port_settings.py`'s `TALL_FOOT_LIFT`), above a phone's safe area
at the screen's foot, and `above_foot` makes it that much shorter (a panel that
reaches down to the footer; its picture there the menus' `<picture>_touch`,
which a look's picture is on a touchscreen wherever the menus have one). And
everywhere, `keep_ends`: the widget's picture drawn at the widget's width
with its ends as they are, its middle stretched or shortened (a tab laid out
narrower than its picture).

The port's own screens (Settings, the server browser, Multiplayer, the
lobby) use a wide screen's width up to 16:9 (852 of the menus' units at 480
lines; 21:9 and wider have 16:9's, in the middle): a widget's `wide`, "dx
dw", moves it dx and widens it dw at 16:9, and by its part of the screen's
extra width on a narrower one (16:10's 128 of 212), none at 4:3. A move
carries what is in the widget, as an anchor does; a widened picture keeps
its ends and stretches its middle. `-106 0` keeps a widget as far from the
screen's left edge as the 640 have it from theirs, `106 0` from the right;
`-106 212` stretches it across (each of dx and dw within -424 to 424: a
widget may grow by more than the extra width, Settings' rows by what the
panel beside them gives up). `tools/port_settings.py`'s `wide`,
`WIDE_LEFT`, `WIDE_RIGHT` and `wide_spread` (tabs) write them, and
`tools/harness/menu_layout.py` lays a screen out at a width for its tests.
Their rows, panels, tabs and buttons keep `WIDE_MARGIN` (24 units) from the
screen's edges at every width. Widgets anchored on a touchscreen keep their anchors; the game's own menus
have no `wide`, and stay in the middle 640.

The menu engine (`display.menu_engine = "new"`) draws Settings' tabs and
pages in a tall layout of their own, full screen and edge to edge past 16:9,
which these files do not have: `tools/port_settings.py` writes their widgets
a second time in it (`tall_widgets`), and `tools/menu_look.py` writes the
looks in `model/look` from those. Its looks may have a `past` ("dx dw" at
21:9 past 16:9's) and a text `scale`; `docs/menu_engine.md` ("The tall
layout") says how another screen opts in.

On a touchscreen a tap on an item of a list with an extended description
(the Multiplayer menu, the settings) chooses it, showing what the
description says of it, and a second tap uses it; a list without one (the
button bars) uses its item at the first tap.

The redesigned multiplayer screens (Multiplayer, the server browser, the
lobby, Host Controls, the Party screen) have a touchscreen's layout of
their own beside the computer's, in the same look and by the same widgets'
names (each folder's `touch` folder, `*.touch.xml`; the screen's children
`platform="touch"` and `"pointer"`): every tap target `TOUCH_TAP` units
tall (44 points on a phone), the tabs a row of chips, the footer's key
prompts buttons that name no key, the details panel beside the list, laid
out as the computer's is on a wide screen (`tools/port_settings.py`'s
`_touch_*`; `tools/harness/tests/test_touch_screens.py` checks them at each
display's width).

A widget takes the focus if it has an `<on>` or is a list; a screen gives it
to its first such child.

### `<on>`

What a widget does for an event: `event` (one or more, separated by spaces)
and what to do.

| Attribute | Value |
| --- | --- |
| `event` | `a`, `b`, `x`, `y`, `black`, `white`, `left_trigger`, `right_trigger`, `up`, `down`, `left`, `right`, `start`, `back`, `left_thumb`, `right_thumb`, `stick_up`, `stick_down`, `stick_left`, `stick_right`, `right_stick_up`, `right_stick_down`, `right_stick_left`, `right_stick_right`, `created`, `deleted`; the PC version's `get_focus`, `lose_focus`, `left_mouse`, `middle_mouse`, `right_mouse`, `double_click`, `custom_activation` and `post_render`, which this engine never sends (but `custom_activation`: `emit custom activation event` and `single prev cl item activated` send it) |
| `run` | A function: the game's, as its tags name them; the PC version's; the port's (below); or `unwired <name>`, which does nothing (`UNWIRED.md`) |
| `open`, `replace`, `focus` | A widget to open, to open in its place, to give the focus |
| `back` | `true`: back to the screen before |
| `close` | `current`, `all`, or `other` (with `widget`) |
| `reload` | `self`, or `other` (with `widget`) |
| `branch` | `true`: if `run` fails, open its `<conditional>` widget |
| `otherwise` | A widget to open if `run` fails (a `<conditional>` and `branch` in one) |
| `script` | A script of the menus' scenario to run |
| `label` | Kept as the script's name, not run (as the tags keep it) |
| `sound` | A sound tag of the map to play |

On the keyboard, A is Enter or Space, B is Backspace or F, Start is Escape and
Back is F1. The mouse picks the item under it, clicks A, right-clicks B and
scrolls lists.

The port's functions: `port quit game` quits; `port setting load` (on a
spinner's `created`) shows its setting's value and `port setting save` (on
its `deleted`) writes the value shown to `config.toml`, if it changed. Of
the PC version's: `main menu quit game` quits, `profile set edit begin`
begins editing the first player profile (with none it fails, and the main
menu's asks for a new one's name first, as `new game if no plyr profiles`
does, for its `<conditional>` to make the profile, which the port's `new
campaign decision` then has Settings edit), `mouse emit back event` and
`mouse emit x event` push B and X, `emit custom activation event` and
`single prev cl item activated` run the screen's or the list's
`custom_activation` handlers, and its back handlers go back. Its
campaign's play: `campaign menu continue` (the saved game), New Game's list
of levels and the difficulty menu (`difficulty item select`, and `set
difficulty` on its OK button: the difficulty shown), and Load Game's list of
the profiles' saved games (with `load game menu delete finish`). For our
widgets, `initialize sp level list solo`, `solo level set map` and `set
difficulty` are the port's, as the Xbox's take the Xbox's widgets (the main
menu's CAMPAIGN no longer opens these screens). The campaign's own screens
(`tools/port_settings.py`'s `campaign_files`: the Campaign menu, Choose
Mission's cards and Choose Difficulty) run `port campaign ...`
(`port/linux/game/campaign_menu.inc`), and draw the player's ui.map's
pictures (`sp_levels`, `difficulty_options`, `difficulty_options_small`)
scaled, as `<frame map=...>`s. The
settings screens': `port settings save` (OK) writes the settings changed
(config.toml's, or `profile.<field>`: the profile being edited) and applies
them, `port settings defaults` shows the defaults, `port settings help` the
help of the row chosen; a slider row's (`tools/port_settings.py`'s `Slider`)
`port slider left` and `right` step its value, and `port slider edit` sets
it where a click on its track is (the mouse held drags it) or types a value
into its number (Enter keeps it, Escape forgets it); Controls Setup's `controls ...` bind the keyboard
and mouse's controls (Enter takes the next key or button pressed; left and
right choose which of two; Escape cancels, Delete clears); Change Color's
`color picker ...` (the Xbox's names) set the profile's colour. The others
do nothing yet.

### `<data>`, `<conditional>`, `<replace>`

`<data input="..."/>`: a game data function, which fills in the widget every
frame (`get edit plyr profile name`). `<conditional widget="..."
if_failed="true"/>`: a widget for a `branch` handler. `<replace search="..."
function="controller"/>`: text replaced in the widget's (the controller's
number).

## The art

`tools/ce_menus.py` draws each frame from its redraw in `svg/` (copied from
ui-svg-handmade) at up to 4x its size. A picture with no redraw is the
Xbox's map's, where it has the same one (a whole bitmap, or a `<frame
map=...>`), else nothing: the frame is drawn empty, so that a screen shows no
picture there rather than a stand-in's words; `NON_HANDDRAWN.md` lists both. It needs `rsvg-convert`, Pillow, NumPy and
SciPy.
