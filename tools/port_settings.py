"""The port's settings screens, which tools/ce_menus.py writes in place of the
PC version's (port/assets/menus/ce): laid out as its are (rows of a label and
a spinner over its row backgrounds, a line of help for the row chosen,
Defaults, OK and Cancel), with what this port has to set instead of what the
PC version had (no connection speed or texture quality: a window or the full
screen, the frame rate, the keyboard's own controls).

A row's spinner sets one of config.toml's settings (setting=, values=), or of
the profile being edited ("profile.<field>": the controller's settings), by
port/linux/game/menu_functions.c: "port setting load" shows its value,
"port settings save" (OK) writes those changed and applies them, "port
settings defaults" shows the defaults. Controls Setup binds the keyboard and
mouse's controls, by the functions the PC version names for it.
"""

import contextlib
import math
import re
import sys
import xml.etree.ElementTree as ElementTree
from pathlib import Path
from typing import NamedTuple
from xml.sax.saxutils import escape, quoteattr

PE = "main_menu/settings_select/player_setup/player_profile_edit"
# the mods' screen, and its rows (_mods), which Settings' MODS tab opens
MODS = "main_menu/mods"
MOD_ROWS = 11
# the main menu's items (ce/main_menu.xml): CAMPAIGN, MULTIPLAYER, SETTINGS
# and QUIT, a row apart (Profile and Credits are left out: tools/ce_menus.py's
# LEFT_OUT; its CHILD_OFFSETS move Settings and Quit up into their rows)
# (the main menu's items: CAMPAIGN, MULTIPLAYER, PRO 2V2 (_doubles), SETTINGS
# and QUIT, 36 apart, as the PC version's)
DOUBLES_ITEM_PLACE = (192, 319)
SETTINGS_ITEM_PLACE = (192, 355)
QUIT_ITEM_PLACE = (192, 391)
# The main menu's PRO 2V2 (port/linux/game/matchmaking_menu.inc): its screen of
# kinds, CLASSIC and CRISPY, each a matchmaking playlist
# (matchmaking.c's matchmaking_doubles_playlist), whose browser it opens
DOUBLES = "main_menu/doubles"
DOUBLES_ROWS = 2
# the 2V2 browser's (_doubles_browser): its rows of games (the server
# browser's), HOST GAME and FIND GAME under them, and the friends' rows in
# its panel, their height and step, and where in the panel they begin
DOUBLES_BROWSER_ROWS = 12
DOUBLES_FRIEND_ROWS = 6
DOUBLES_FRIEND_HEIGHT, DOUBLES_FRIEND_STEP, DOUBLES_FRIENDS_TOP = 18, 20, 166
# the profile manager (the PC version's, which the main menu's Profile
# opened): the profiles listed, the one chosen made player 1's, NEW and
# DELETE; Settings' PROFILES tab opens it (MANAGE PROFILES)
PROFILE_MANAGER = "main_menu/profile_manager/player_profile_manager"
# The VR Tutorial (the VR build's, port/linux/game/basic_training.c): its main
# menu item, in the headset only, a row above the first (_training), and its
# screen of chapters
TRAINING = "main_menu/training"
TRAINING_ITEM_PLACE = (192, 211)
TRAINING_CHAPTERS = 8
# the update question (the Steam Frame's, gamescope's), over the main menu (_update)
UPDATE = "main_menu/update"
# the crash question (the last run closed unexpectedly: report.c), over the
# main menu (_crash)
CRASH = "main_menu/crash"
# the safe graphics question (the last run lost the graphics device, the one
# after it played safe: port/linux/src/safe_graphics.c), over the main menu (_safe)
SAFE = "main_menu/safe"
YES_NO = [("YES", "true"), ("NO", "false")]
ON_OFF = [("ON", "true"), ("OFF", "false")]
# audio.propagation's: the audio modes (port/linux/game/acoustic_game.c)
AUDIO_MODES = [("XBOX", "xbox"), ("ENHANCED", "enhanced"), ("IN-HOUSE", "inhouse")]
# the multiplayer armor colors, in the profile's order (player_profile.c)
SHIELD_COLORS = ["white", "black", "red", "blue", "gray", "yellow", "green", "pink", "purple", "cyan", "cobalt",
                 "orange", "teal", "sage", "brown", "tan", "maroon", "salmon"]
# input.mouse_vertical_sensitivity's: a multiplier of the horizontal
VERTICAL_SENSITIVITIES = [(f"{value:g}X", f"{value:g}") for value in (0.25, 0.5, 0.6, 0.7, 0.75, 0.8, 0.9, 1, 1.1, 1.25,
                                                                       1.5, 2)]
# the platforms a menu element's platform attribute names (menu_files.c's
# MENU_PLATFORM, "vr": the VR build, playing in the headset, and "hdr": a
# renderer that draws display.hdr)
MENU_PLATFORMS = ("desktop", "android", "vr", "hdr", "touch", "pointer", "computer")
# display.benchmark_bots's: the bots in the built-in benchmark's match (at most its map's most: benchmark.c's
# benchmark_maps)
BENCHMARK_BOTS = [(str(count), str(count)) for count in (4, 8, 12, 16, 24, 32, 40)]
# display.hdr_paper_white_nits's values: the system's SDR white, or nits
PAPER_WHITES = [("SYSTEM", "0")] + [(f"{nits} NITS", str(nits)) for nits in range(80, 501, 20)]
# display.hdr_ui_nits's: paper white's, or nits
# (0's name the shortest that fits the spinner: "same as paper white" is too wide)
UI_WHITES = [("PAPER WHITE", "0")] + [(f"{nits} NITS", str(nits)) for nits in range(80, 501, 20)]
# display.hdr_peak_nits's: the system's, or nits (#1122)
PEAKS = [("SYSTEM", "0")] + [(f"{nits} NITS", str(nits)) for nits in
                             [*range(200, 1001, 100), 1250, 1500, 1750, 2000, 2500, 3000, 4000]]

# the old settings screens' layout (rows of a label and a spinner over their
# row backgrounds, a line of help for the row chosen, Defaults, OK and Cancel),
# which VR Setup keeps: each its folder below PE, its screen's widget, its
# header (widget, bitmap), the row spacing, and its rows (label, setting,
# [(shown, value)], help, platform[, key])
SCREENS = {}

# ---------- VR Setup (the VR build's, HALO_VR: port/linux/src/vr.c), its
# item in the profile menu only while the game runs in VR (platform "vr").
# Two screens: what the hands do, then where things are. Its settings are
# read again as config.toml changes (vr.c, settings_read), but those marked
# RESTART, which open the headset's session. A row with a screen in place
# of a setting opens it (VR_LINK), after saving this screen's.
# (A value added to a setting is one more (shown, value) pair here, then
# python3 tools/port_settings.py writes the screens' files.)

RESTART = "(RESTART)"
VR_HANDS = [("ARMS", "arms"), ("FLOATING HANDS", "floating"), ("GAME ARMS", "game")]
VR_AIM = [("CONTROLLER", "controller"), ("HEAD", "head"), ("GAMEPAD", "gamepad")]
VR_DISPLAY = f"{PE}/vr_display/vr_display_screen"
VR_VISOR = f"{PE}/vr_visor/vr_visor_screen"
VR_SCREENS = {
    "vr_controls": {
        "screen": "vr_controls_screen",
        "header": ("header_vr_controls", f"{PE}/vr_controls/header_vr_controls"),
        # (sixteen rows: closer than the others' 28px, the help line lower)
        "spacing": 18,
        "help_top": 366,
        "rows": [
            ("HANDS:", "vr.hands", VR_HANDS,
             "Aiming with the controller, your hands: with arms\nfrom the shoulders, floating, or the game's arms.",
             None),
            ("AIM:", "vr.aim", VR_AIM,
             "What aims: the right controller, which holds the\nweapon, your head, or a gamepad's right stick.", None),
            ("GAMEPAD VIEW:", "vr.gamepad_view", [("CAMERA", "camera"), ("LEVEL", "level"), ("SNAP", "snap")],
             "With a gamepad, the right stick turns and\npitches the view, only turns it, or in steps.", None),
            ("TWO-HANDED AIM:", "vr.two_handed", ON_OFF,
             "The left grip holds a long gun by its foregrip:\nit aims along the line between your hands.", None),
            ("AIM ASSIST:", "vr.aim_assist", [("OFF", "0"), ("WEAK", "0.5"), ("ON", "1"), ("STRONG", "1.5")],
             "Near an enemy your aim is slow to leave it, and\nzoomed, it is drawn gently toward it.", None),
            ("SWING TO MELEE:", "vr.melee_gesture", ON_OFF,
             "A hard swing of the right controller melees, as\nB does; with its grip held, a softer one does.", None),
            ("HOLSTERS:", "vr.holsters", ON_OFF,
             "Reach over your right shoulder for a long gun, or\nto your right hip for a pistol, and grip to draw it.",
             None),
            ("PHYSICAL CROUCH:", "vr.physical_crouch", ON_OFF,
             "Crouch in the room and you crouch in the game;\nstand up and you stand.", None),
            ("SCOPES:", "vr.scope_view", [("OFF", "off"), ("SMART-LINK", "smartlink"), ("AT THE EYE", "eye")],
             "Smart-link: the right stick's click zooms on your\nvisor. At the eye: raise the scope to your eye.", None),
            ("RELOAD BY HAND:", "vr.manual_reload", ON_OFF,
             "Take a magazine from your left hip and push it\nin: loaded at once. X still reloads.", None),
            ("TURNING:", "vr.turn", [("SNAP", "snap"), ("SMOOTH", "smooth")],
             "How the right stick turns you: in steps, or\ncontinuously.", None),
            ("SNAP TURN ANGLE:", "vr.snap_turn_angle",
             [(f"{angle} DEGREES", str(angle)) for angle in (15, 22.5, 30, 45, 60, 90)],
             "How far each snap turn turns you.", None),
            ("SMOOTH TURN SPEED:", "vr.smooth_turn_speed",
             [(f"{speed} DEG/S", str(speed)) for speed in (60, 90, 120, 150, 180, 240, 300, 360)],
             "How fast smooth turning turns you, the stick\npushed all the way: degrees a second.", None),
            ("VEHICLE VIEW:", "vr.vehicle_view", [("FIRST PERSON", "first_person"), ("THIRD PERSON", "third_person")],
             "In a vehicle's seat, the view from your head, or\nthe game's camera following the vehicle.", None),
            ("DEATH VIEW:", "vr.death_view", [("FACE YOUR BODY", "face"), ("STILL", "still"), ("GAME'S CAMERA", "game")],
             "As you die, the view stays where your head was\n(turned to your body in a blink), or the game's.",
             None),
            ("HAND, HEIGHT, HUD...", None, VR_DISPLAY,
             "The hand that holds the weapon, your height, the\nworld's scale, the HUD, the menus, the resolution.",
             None),
        ],
    },
    "vr_display": {
        "screen": "vr_display_screen",
        "header": ("header_vr_display", f"{PE}/vr_display/header_vr_display"),
        # (twelve rows: closer than the others' 28px, the help line lower)
        "spacing": 24,
        "help_top": 366,
        "rows": [
            ("DOMINANT HAND:", "vr.dominant_hand", [("RIGHT", "right"), ("LEFT", "left")],
             "The hand that holds the weapon. Left: mirrored,\nthe holsters at your left, the magazines at your right.",
             None),
            ("SWAP STICKS:", "vr.swap_sticks", [("AS THE HAND", "auto"), ("NO", "no"), ("YES", "yes")],
             "Move with the right stick and turn with the left:\nby default, with the left hand dominant.", None),
            (f"POSITION {RESTART}:", "vr.height", [("SEATED", "seated"), ("STANDING", "standing")],
             "Seated: your eyes where they are when you\nrecentre. From the next time the game starts.", None),
            ("EYE HEIGHT:", "vr.player_height",
             [(f"{height / 100:.2f} M", f"{height / 100:g}") for height in range(140, 205, 5)],
             "Standing, the height of your eyes above the\nfloor.", None),
            ("WORLD SCALE:", "vr.world_scale",
             [(f"{scale:g}X", f"{scale:g}") for scale in (0.75, 0.8, 0.9, 1, 1.1, 1.2, 1.25, 1.5)],
             "How large the world looks: more than 1 makes it\nlarger, and you smaller in it.", None),
            ("HUD DISTANCE:", "vr.hud_distance",
             [(f"{distance:.1f} M", f"{distance:g}") for distance in (1, 1.5, 2, 2.5, 3, 4, 5)],
             "How far in front of your eyes the HUD is.", None),
            ("HUD SIZE:", "vr.hud_size",
             [(f"{size} DEGREES", str(size)) for size in (40, 50, 60, 70, 80, 90, 100)],
             "How wide the HUD is, in degrees of your view.", None),
            ("MENU DISTANCE:", "vr.menu_distance",
             [(f"{distance:.1f} M", f"{distance:g}") for distance in (1.5, 2, 2.5, 3, 3.5, 4)],
             "How far in front of you the menus are.", None),
            ("MENU WIDTH:", "vr.menu_width",
             [(f"{width:.1f} M", f"{width:g}") for width in (1.6, 2, 2.3, 2.6, 3, 3.5, 4)],
             "How wide the menus are.", None),
            (f"RESOLUTION {RESTART}:", "vr.resolution_scale",
             [(f"{round(scale * 100)}%", f"{scale:g}") for scale in (0.5, 0.6, 0.75, 0.9, 1, 1.1, 1.25, 1.5)],
             "Of the size the headset recommends: less is\nfaster, more sharper. From the next start.", None),
            (f"REFRESH RATE {RESTART}:", "vr.refresh_rate",
             [("HEADSET'S", "0"), *((f"{rate} HZ", str(rate)) for rate in (72, 80, 90, 120, 144))],
             "The headset's rate, if it offers it; the game\ndraws a frame each refresh. From the next start.",
             None),
            ("HUD AND VISOR...", None, VR_VISOR,
             "The HUD on your helmet's visor: its depths, its\nglass and glow, the helmet's rim, the shields' energy.",
             None),
        ],
    },
}
# the visor's page of VR Display (titled as it is: its title's picture is
# VR Display's), every value of it read again as it changes (vr_visor.c)
VR_SCREENS["vr_visor"] = {
    "screen": "vr_visor_screen",
    "header": ("header_vr_display", f"{PE}/vr_display/header_vr_display"),
    # (twelve rows: closer than VR Display's 28px, the help line lower)
    "spacing": 24,
    "help_top": 366,
    "rows": [
        ("HUD:", "vr.hud", [("VISOR", "visor"), ("FLAT", "flat")],
         "On your helmet's visor, curved about your eyes,\nor a flat screen before them.", None),
        ("HUD DEPTH:", "vr.hud_depth",
         [("NONE", "0"), *((f"{depth:g}X", f"{depth:g}") for depth in (0.5, 0.75, 1, 1.25, 1.5, 2))],
         "How far apart in depth the HUD's parts are: the\ntracker nearest, the waypoints farthest.", None),
        ("HUD WRAP:", "vr.hud_wrap",
         [("NONE", "0"), *((f"{round(wrap * 100)}%", f"{wrap:g}") for wrap in (0.5, 1, 1.5, 2))],
         "The HUD's corners turned out along the visor's\ncurve, toward the edges of your view.", None),
        ("HUD LAG:", "vr.hud_lag",
         [("NONE", "0"), *((f"{round(lag * 1000)} MS", f"{lag:g}") for lag in (0.02, 0.03, 0.05, 0.08, 0.12))],
         "How far the HUD trails your head's turns.", None),
        ("HUD GLOW:", "vr.hud_glow",
         [("NONE", "0"), *((f"{round(glow * 100)}%", f"{glow:g}") for glow in (0.25, 0.5, 0.75, 1))],
         "The HUD's glow on the visor's glass.", None),
        ("HUD ON GLASS:", "vr.hud_glass",
         [("NONE", "0"), *((f"{round(glass * 100)}%", f"{glass:g}") for glass in (0.25, 0.5, 0.75, 1))],
         "The HUD as light on the glass: the world through\nit, the glass's tint, its bloom and reflection.", None),
        ("HUD REACTS:", "vr.hud_react",
         [("NONE", "0"), *((f"{round(react * 100)}%", f"{react:g}") for react in (0.25, 0.5, 0.75, 1))],
         "More contrast in bright light, dimmer in the dark,\na flicker as your shields are hit.", None),
        ("HELMET RIM:", "vr.helmet_rim",
         [("NONE", "0"), *((f"{round(rim * 100)}%", f"{rim:g}") for rim in (0.25, 0.5, 0.75, 1))],
         "The helmet's faceplate about the visor, at the\nedges of your view, in depth.", None),
        ("RIM DEPTH:", "vr.helmet_rim_depth",
         [(f"{round(depth * 100)} CM", f"{depth:g}") for depth in (0.06, 0.08, 0.1, 0.12, 0.15, 0.2)],
         "How far before your eyes the helmet's rim is.", None),
        ("VISOR SHADE:", "vr.visor_frame",
         [("NONE", "0"), *((f"{round(frame * 100)}%", f"{frame:g}") for frame in (0.2, 0.4, 0.6, 0.8, 1))],
         "The helmet's shadow on the glass at the edges of\nyour view, and the glass's faint gold.", None),
        ("SHIELD EFFECTS:", "vr.visor_effects", ON_OFF,
         "The shields on the glass: their energy, the red\nwarning, the HUD's flicker as they break.", None),
        ("SHIELD ENERGY:", "vr.visor_energy",
         [(f"{round(energy * 100)}%", f"{energy:g}") for energy in (0.25, 0.5, 0.75, 1, 1.5, 2)],
         "How strong the shields' energy across the glass\nis, as they are hit and as they recharge.", None),
    ],
}
# The VR Tutorial's fit check (chapter 0: basic_training.c opens it in the
# game): the comfort settings, in VR Controls' layout and under its title
VR_SCREENS["vr_fit_check"] = {
    "screen": "vr_fit_check_screen",
    "header": ("header_vr_controls", f"{PE}/vr_controls/header_vr_controls"),
    "spacing": 28,
    "help_top": 366,
    "rows": [
        *(row for row in VR_SCREENS["vr_controls"]["rows"]
          if row[1] in ("vr.turn", "vr.snap_turn_angle", "vr.smooth_turn_speed")),
        ("COMFORT VIGNETTE:", "vr.comfort_vignette", ON_OFF,
         "The edges of your view dim a little as a vehicle\nturns you fast, speeds up or slows hard.", None),
        *(row for row in VR_SCREENS["vr_display"]["rows"] if row[1] in ("vr.height", "vr.player_height")),
    ],
}
SCREENS.update(VR_SCREENS)
# the profile menu's VR Setup item (in VR only), below About, its
# description and picture the list's tenth (the video settings' picture)
VR_ITEM = f"{PE}/vr_setup_profile_item"
FRAMES_ADDED = {
    f"{PE}/profile_options": [
        '<frame png="ce/shell/main_menu/settings_select/player_setup/player_profile_edit/profile_options__5.png" '
        'width="512" height="256"/>'],
}

# ---------- Settings: its tabs and their pages (port/linux/game/menu_functions.c's
# "port settings ..." functions)
#
# Settings opens straight to its tabs, VIDEO to MODS across the top (LB and
# RB, Q and E, or a click switch them), each a page of rows under section
# headers, and on the right a panel saying what the row chosen does: its name,
# its value in large type and plain words. A row ending in "›" opens a page of
# its own (Advanced Graphics, Controller...), laid out the same, with its own
# title, OK and Cancel. A change is kept, on every tab and page, until an OK
# (Settings' or a page's) writes them all (config.toml's, and the profile's
# controller settings, name and colour, saved), or Settings' Cancel forgets
# them all; a page's Cancel forgets its own.
#
# Only the controller's settings, the name and the colour are the profile's
# ("profile.<field>"): their page and the PROFILES tab, with no profile, offer
# to make one there (CREATE PROFILE), and Settings opens without one.
#
# Each page is generated laid out for every row (its rows and section headers
# a step apart, the tabs' from SETTINGS_TOP, the pages' from PAGE_TOP), and
# menu_functions.c packs the rows shown each frame at the same steps: a row of
# another platform (left out as the menus load), or one hidden (in a game, with
# no profile, a row that follows another's value), leaves no gap, and a
# section with no row shown is hidden. A tab's page keeps the folder and the
# screen's name of the settings screen it replaces, which the PC version's
# profile menu (still generated, no longer opened) names.
#
# A row: (label, setting, [(shown, value)], help, platform[, key]); a link: (label,
# None, the screen it opens, help, platform[, key, function]); a section:
# (SECTION, title). platform is None for every platform, else the platforms
# (MENU_PLATFORMS) separated by spaces; key names the row's widgets where two
# rows set one setting, else the setting's name does. A help is plain words,
# wrapped to the panel by menu_functions.c; after a "|", a note in smaller
# words. (A value added to a setting is one more (shown, value) pair here,
# then python3 tools/port_settings.py writes the pages' files.)

SECTION = "section"


class Slider(NamedTuple):
    """a slider row's choices, in place of [(shown, value)]: its track runs
    from least to most, left and right step it by step (holding them steps
    on), a click on the track or the mouse dragged along it sets it, and A, or
    a click on its number, types a value (Enter keeps it) from typed_least to
    typed_most (whole: rounded to a whole number). With stops, [(shown,
    value)], the track is the stops, evenly spaced, and left, right and a
    click go from stop to stop; a stop shown as a word (AUTO) is that value,
    which may be typed as the word or the number. The model has it
    (port/assets/menus/model), which menu_functions.c makes its sliders
    from"""
    least: float
    most: float
    step: float
    typed_least: float
    typed_most: float
    whole: bool = False
    stops: tuple = ()
    # "volume": the slider is a percentage, its setting the amplitude
    # (menu_functions.c's settings_volume_amplitude)
    curve: str = ""
    # its number's unit (R648: menu_readout.c's, "°" and "%" after the
    # number, another a space apart), the stock pages' and GOAT H1's alike
    unit: str = ""


# a slider's track, its thumb and its number, in the value's column
SLIDER_TRACK_WIDTH, SLIDER_THUMB_WIDTH, SLIDER_TRACK_HEIGHT = 62, 8, 14
SLIDER_VALUE_X, SLIDER_VALUE_WIDTH, SLIDER_VALUE_HEIGHT = 64, 76, 20
# input.mouse_sensitivity's: CS2's sensitivity (port/linux/include/mouse_sensitivity.h)
MOUSE_SENSITIVITY = Slider(0.1, 10.0, 0.05, 0.01, 100.0)
# the volumes' (audio.*volume): 0 to 100%, evenly loud along the track, each
# setting keeping the amplitude (an old 0 to 1 value shows where it plays)
VOLUMES = Slider(0, 100, 1, 0, 100, whole=True, curve="volume")
# audio.volume's: past 100% (the Xbox's level) to 200%, an amplitude of 2.0, as
# loud as before the Xbox's level was matched (dsound_sdl.c's limiter keeps it
# under full scale). Its places, 0 to 110, are the track's: past 100 each step
# is as loud a step as below, its percentage shown the amplitude's
# (menu_functions.c's settings_volume_shown: 105 is 141%, 110 is 200%)
MASTER_VOLUMES = Slider(0, 110, 1, 0, 110, whole=True, curve="volume")
# audio.stereo_spread's: 0 (mixed to one) to 1
STEREO_SPREADS = Slider(0.0, 1.0, 0.05, 0.0, 1.0)
# display.menu_cursor_scale's: times Halo PC's cursor, 0.25 to 4 along the
# track, 0.1 to 64 typed (sdl_platform.c's menu_cursor_size)
MENU_CURSOR_SCALES = Slider(0.25, 4.0, 0.025, 0.1, 64.0)
# the geometry, in the 640x480 menu units (menu_functions.c's SETTINGS_*
# have the same): the rows' column and the panel beside it
SETTINGS_ROW_X, SETTINGS_ROW_WIDTH, SETTINGS_ROW_HEIGHT, SETTINGS_ROW_STEP = 28, 344, 20, 21
# (a section after rows has SETTINGS_SECTION_GAP more above it)
SETTINGS_SECTION_HEIGHT, SETTINGS_SECTION_STEP, SETTINGS_SECTION_GAP = 18, 20, 6
SETTINGS_TOP, PAGE_TOP = 104, 80
SETTINGS_TABS_TOP = 76
# (the tabs from SETTINGS_TABS_X, LB and RB, or Q and E, either side)
# (SETTINGS_TAB_WIDTH the tab's picture's; laid out SETTINGS_TAB_LAID wide,
# its picture's ends kept (keep_ends), so that LB's and RB's prompts keep
# WIDE_MARGIN from the screen's edges)
SETTINGS_TAB_WIDTH, SETTINGS_TAB_HEIGHT, SETTINGS_TAB_STEP, SETTINGS_TABS_X = 90, 22, 88, 56
SETTINGS_TAB_LAID = 86
# Settings' own tabs (seven: SETTINGS_TAB_PAGES) are each as wide as its name
# and the same room either side of it, filling the row from SETTINGS_TABS_X to
# RB's prompt (settings_tab_places); a name's width reckoned as small_ui's
# capitals' (Overpass 750's advances at their height, which the high-res
# text drew them with until Cyborg Interface Gothic, its glyphs centred on
# the tag's: INTERFACE, the widest name, 79 units of the room its tab has)
SETTINGS_TABS_RIGHT = SETTINGS_TABS_X + 5 * SETTINGS_TAB_STEP + SETTINGS_TAB_LAID
SETTINGS_TAB_GAP = SETTINGS_TAB_STEP - SETTINGS_TAB_LAID
SMALL_UI_CAPITALS = {"A": 10.33, "B": 9.94, "C": 9.10, "D": 10.21, "E": 8.98, "F": 8.24, "G": 9.72, "H": 10.35,
                     "I": 4.25, "J": 7.99, "K": 10.23, "L": 8.11, "M": 11.58, "N": 10.29, "O": 10.30, "P": 9.14,
                     "Q": 10.31, "R": 9.91, "S": 8.80, "T": 8.65, "U": 10.22, "V": 9.81, "W": 12.13, "X": 9.86,
                     "Y": 9.86, "Z": 9.11}
# (the tab keys' prompts: LB's at the margin, RB's after the last tab)
SETTINGS_TAB_PROMPT_WIDTH = 30
SETTINGS_PANEL_X, SETTINGS_PANEL_WIDTH, SETTINGS_PANEL_BOTTOM = 388, 224, 400
# (its words SETTINGS_PANEL_INSET in from its sides)
SETTINGS_PANEL_INSET = 12
SETTINGS_PANEL_WORDS = SETTINGS_PANEL_WIDTH - 2 * SETTINGS_PANEL_INSET
# (the room under the panel's name and value for their lines past the first,
# wrapped: the name's one more of small_ui's 20, the value's six more of
# large_ui's 26, a device's longest name; menu_functions.c's
# SETTINGS_PANEL_NAME_LINES, _VALUE_LINES)
SETTINGS_PANEL_NAME_MORE, SETTINGS_PANEL_VALUE_MORE = 1 * 20, 6 * 26
# the footer's band (bitmaps/gradient's line, at 409, over Defaults, OK and
# Cancel): a page's rows, packed for any platform, end above it
# (test_port_settings.py's test_settings_rows_fit). The list does not scroll
SETTINGS_ROWS_BOTTOM = 408
# the value's column in a row, and the arrows either side of it
SETTINGS_SPINNER_X, SETTINGS_SPINNER_WIDTH = 188, 140
# small_ui's measures (ui.map's tag): draw_string puts the baseline its ascent
# below a text box's top and text_y, and the capitals (the labels are all
# capitals) rise its cap height above it; the ascent has room for accents
# above the capitals, so a text_y that centres the ascent leaves them low
SMALL_UI_ASCENT, SMALL_UI_CAPS = 14, 10
# (large_ui's, the same way)
LARGE_UI_ASCENT, LARGE_UI_CAPS = 17, 13
# the spinner's arrows' pictures (bitmaps/arrow_sm_*: drawn at their size from
# their bounds' corner, not fitted to them): the arrow is the top 11 and a
# quarter rows of the 16 and 6 wide, its point 5.5 down
ARROW_SM_WIDTH, ARROW_SM_HEIGHT, ARROW_SM_MIDDLE = 6, 12, 5.5


def caps_text_y(height: int, top: int = 0, large: bool = False) -> int:
    """the text_y that centres small_ui's capitals (large_ui's if large) in a
    box height tall, for a text box top below the box's top (half a unit
    high where whole units cannot centre them)"""
    ascent, caps = (LARGE_UI_ASCENT, LARGE_UI_CAPS) if large else (SMALL_UI_ASCENT, SMALL_UI_CAPS)
    return int((height - caps) // 2) - top - ascent + caps


# (the spinner's box inside the row, from its top and bottom: a spinner
# draws its value at its box's top, without a text_y, so its top is the
# value's text_y)
SETTINGS_SPINNER_TOP = caps_text_y(SETTINGS_ROW_HEIGHT)


def arrows_bounds(height: int, left: int, right: int) -> tuple:
    """a spinner's header_bounds and footer_bounds: its arrows outside its
    sides left and right, their points at the middle of the row height tall
    it is placed at the top of (the bounds are from the spinner's place, not
    its box's top; a whole unit, so half a unit above the middle)"""
    y = int(height / 2 - ARROW_SM_MIDDLE)
    return (f"{y} {left - ARROW_SM_WIDTH} {y + ARROW_SM_HEIGHT} {left}",
            f"{y} {right} {y + ARROW_SM_HEIGHT} {right + ARROW_SM_WIDTH}")
# the Quality row's pictures in the panel (its stills: SETTINGS_STILLS)
# (side by side, SETTINGS_STILL_GAP apart, in the middle of the panel at its
# narrowest, a wide screen's)
SETTINGS_STILL_WIDTH, SETTINGS_STILL_HEIGHT, SETTINGS_STILL_GAP = 88, 55, 6
# (the panel's pictures' corners, rounded as their frames are: still_frame's
# rim, SETTINGS_STILL_RIM wide, is drawn this far in, its outer edge at the
# picture's; tools/ce_menus.py's Art.still cuts each picture's corners to
# it, and draws a value's picture its rim, SETTINGS_PICTURE_RIM: #786)
SETTINGS_STILL_RADIUS, SETTINGS_STILL_RIM = 4.75, 1.5
SETTINGS_PICTURE_RIM = "#2995ff"
SETTINGS_BLUE = "#FF2896FF"
SETTINGS_DIM = "#FF6F9CD0"
# the profile Settings edits, in its title's band: its words' box, at the band's right (as the hand-written
# screens' <header detail=>: menu_screen_tall.inc's TALL_DETAIL_X and _Y)
SETTINGS_PROFILE_X, SETTINGS_PROFILE_Y, SETTINGS_PROFILE_WIDTH = 372, 11, 240
SETTINGS = "main_menu/settings"
SETTINGS_TITLE = f"{SETTINGS}/header_settings"
# (Settings' tabs' prompts, its own: _settings_shared)
SETTINGS_TAB_PROMPTS = f"{SETTINGS}/tabs"
SETTINGS_FUNCTIONS = "port settings page"

# ---------- the wide layout of the port's own screens (menu_tags.c's
# ui_widget_port_wide_layout): a widget's wide attribute, "dx dw", moves it
# (and what is in it) dx and makes it dw wider on a 16:9 screen, WIDE_WIDTH
# of the menus' units at 480 lines, and by a part of that on a narrower one,
# none at the menus' 640 (4:3); a wider screen has 16:9's layout, centred. A
# widget with none stays in the centred 640, as the game's own menus do.
# Settings, the server browser, Multiplayer and the lobby use it
WIDE_WIDTH = 852
WIDE_EXTRA = WIDE_WIDTH - 640
WIDE_HALF = WIDE_EXTRA // 2
# the space kept between the screen's edges and what is nearest them (the
# carnage report's CARNAGE_LEFT): the rows', panels', tabs' and buttons'
WIDE_MARGIN = 24
# the screens' widths the layout is checked at (menu units at 480 lines, as
# d3d8_device.c's screen_mode_choose has them): 4:3, 16:10 (the Steam Deck),
# 16:9 and 21:9
WIDE_SCREENS = {"4:3": 640, "16:10": 768, "16:9": 852, "21:9": 1138}


def wide(dx: float = 0, dw: float = 0):
    """a widget's wide attribute: moved dx, dw wider, on a 16:9 screen (None:
    neither, the widget where the 640 have it)"""
    return f"{round(dx)} {round(dw)}" if round(dx) or round(dw) else None


# a widget as far from the screen's left edge as the 640 have it from
# theirs, and from its right
WIDE_LEFT = wide(-WIDE_HALF)
WIDE_RIGHT = wide(WIDE_HALF)


def wide_extra_of(width: int) -> int:
    """the extra width a view this wide lays the screens out in
    (menu_tags.c's ui_widget_port_wide_extra_of)"""
    return 0 if width <= 640 else WIDE_EXTRA if width >= WIDE_WIDTH else width - 640


def wide_scale(value: int, extra: int) -> int:
    """a wide attribute's move or growth at an extra width, rounded as
    menu_tags.c's ui_widget_port_wide_scale (half away from 0)"""
    scaled = value * extra
    rounded = abs(scaled) + WIDE_EXTRA // 2
    return rounded // WIDE_EXTRA * (-1 if scaled < 0 else 1)


def wide_spread(index: int, count: int) -> int:
    """the move of the index'th of count things spread from the screen's
    left edge to its right (tabs)"""
    return round(-WIDE_HALF + index * WIDE_EXTRA / max(count - 1, 1))


def past_spread(index: int, count: int) -> int:
    """the same past 16:9 (a past attribute's move), to a 21:9 screen's edges"""
    return round(-PAST_HALF + index * PAST_EXTRA / max(count - 1, 1))


# Settings on a wide screen: the panel at the screen's right, SETTINGS_WIDE_PANEL_LESS
# narrower than the 640 have it (about a quarter of a 16:10 screen, a little
# less of 16:9's; its help wraps to more lines: test_port_settings.py's
# test_settings_help_fits), the rows from the screen's left to it, wider by
# the extra width and what the panel gave up: SETTINGS_WIDE_LABELS of it the
# labels' column's, the rest the values' (about a third and two thirds of a
# 16:9 screen's rows); the tabs spread across it
SETTINGS_WIDE_PANEL_LESS = 32
SETTINGS_WIDE_ROWS = WIDE_EXTRA + SETTINGS_WIDE_PANEL_LESS
SETTINGS_WIDE_LABELS = 20
SETTINGS_WIDE_VALUES = SETTINGS_WIDE_ROWS - SETTINGS_WIDE_LABELS
SETTINGS_WIDE_PANEL = (WIDE_HALF + SETTINGS_WIDE_PANEL_LESS, -SETTINGS_WIDE_PANEL_LESS)
# a spinner at the values' column's left, SETTINGS_WIDE_SPINNER wider (not
# the whole column: its value and arrows kept together); a slider's track the
# whole column, its number at the column's end
SETTINGS_WIDE_SPINNER = 120
# a setting of two or three choices (SEGMENTED_MOST), segmented: each choice
# a segment at the values' column's left, the one chosen lit (Settings'
# current tab's frame), one click choosing it; left and right step them as
# its spinner's, which holds the choice, hidden while the segments show
# (menu_functions.c's settings_segments_show: wherever they fit in the row,
# else the spinner). Each SEGMENT_PAD either side of the longest choice,
# SEGMENT_LEAST wide at least, SEGMENT_GAP apart; not the settings whose
# choices the game adds to or rewrites (menu_tags.c's spinner_expand)
SEGMENTED_MOST = 3
SEGMENT_PAD, SEGMENT_LEAST, SEGMENT_GAP, SEGMENT_HEIGHT = 8, 48, 4, 18
SEGMENT_NOT = {"display.vrr", "display.resolution", "display.window_size", "display.refresh_rate",
               "audio.output_device", "audio.input_device", "display.benchmark_map", "display.gpu",
               "display.monitor", "vr.death_view", "vr.hands"}

# ---------- the tall layout (the menu engine's: docs/menu_engine.md, "Deliberate differences")
#
# A screen the menu engine draws (display.menu_engine "new") may be laid out in a geometry of its own, which the
# classic engine's widgets (ce/) have not: the generators write its widgets a second time in it (tall_widgets),
# and tools/menu_look.py writes their looks from those in place of ce/'s, by the widgets' names. Its parts, for
# any screen to use:
# - the slim header: the top TALL_BAND units a dark band with its line under it, and the footer's line
#   TALL_FOOTER above the bottom (TALL_BACKGROUND, in place of bitmaps/gradient, whose lines are at 70 and 409);
#   the title in it as words (tall_title): the heading font, TALL_TITLE_SCALE larger
# - past 16:9: a widget's past, "dx dw", moves it dx and widens it dw on a 21:9 screen past what its wide does at
#   16:9, by its part of that on a screen between them and by more on a wider one (menu_tags.c's
#   ui_widget_port_past_scale), so that the screen is used edge to edge; one without keeps 16:9's place, centred
# - a text's scale, "least most" (text_scale): drawn so many times its font's size at the menus' 640 (4:3) and
#   at 16:9 and wider, in between on a screen between them (menu_tags.c's pc_menu_text_scale); laid out in its
#   font and drawn larger by the high-res text's distance fields (rasterizer_text_set_scale), about its box's
#   middle
# - on a touchscreen, the footer raised TALL_FOOT_LIFT (tall_foot): its line (TALL_BACKGROUND's _touch picture), what
#   is placed in its band (flagged foot) and the panels that reach down to it (flagged above_foot, the lift shorter,
#   their pictures' _touch), so that its prompts' words clear a phone's safe area at the screen's foot
# Settings' tabs and pages are laid out in it (SETTINGS_TALL); another screen opts in by writing its widgets in
# it too (tall_widgets).
TALL_BAND, TALL_FOOTER = 40, 37
# (the footer's prompts' words end 11 units above the screen's foot, a phone's safe area there 25.6: menu_tags.c's
# TALL_FOOT_LIFT, menu_layout.c's MENU_LAYOUT_PHONE_FOOT)
TALL_FOOT_LIFT = 16
TALL_BACKGROUND = "main_menu/parts/background_tall"
TALL_TITLE_SCALE = 1.4
# (the words of the titles that are the PC version's pictures, not TITLES')
TALL_TITLE_WORDS = {"main_menu/multiplayer_type_select/join_game/filters/header_filters": "FILTERS"}
# (the extra width of a 21:9 screen past 16:9's)
PAST_EXTRA = WIDE_SCREENS["21:9"] - WIDE_WIDTH
PAST_HALF = PAST_EXTRA // 2


def past(dx: float = 0, dw: float = 0):
    """a widget's past attribute: moved dx, dw wider, on a 21:9 screen past 16:9 (None: neither)"""
    return f"{round(dx)} {round(dw)}" if round(dx) or round(dw) else None


def touch_picture(name: str) -> str:
    """the picture a look's picture is on a touchscreen, where the menus have it (menu_tags.c's look_make): the
    tall layout's drawn for its footer's lift"""
    return f"{name}_touch"


def _flagged(element, flag: str) -> None:
    flags = (element.get("flags") or "").split()
    if flag not in flags:
        element.set("flags", " ".join([*flags, flag]))


def tall_foot(widgets: dict) -> None:
    """the tall layout's footer raised on a touchscreen (TALL_FOOT_LIFT), in widgets (<widget> elements by name, all
    in the tall layout): the bars placed in its band (a list placed at or below its line, 480 - TALL_FOOTER: not
    the rows the engine lays out past it, scrolled) flagged foot, moved up by the lift there (and what is in it: menu_tags.c's ui_widget_port_foot_offset); a panel that reaches
    down to its line (its foot within the lift above it) flagged above_foot, the lift shorter there, its picture's
    _touch (tall_foot_pictures)"""
    line = 480 - TALL_FOOTER
    for element in widgets.values():
        for child in element.iter("child"):
            if int(child.get("y", 0)) >= line and child.get("widget") in widgets and \
                    widgets[child.get("widget")].get("type") == "column_list":
                _flagged(widgets[child.get("widget")], "foot")
    for element in widgets.values():
        if element.get("bitmap") and int(element.get("height", 480)) >= TALL_PANEL_LEAST and \
                line - TALL_FOOT_LIFT < int(element.get("top", 0)) + int(element.get("height", 480)) <= line:
            _flagged(element, "above_foot")


# (a panel, not a row: tall_foot's above_foot)
TALL_PANEL_LEAST = 100


def tall_title(name: str, strings: str, index: int) -> list:
    """a screen's title in the slim header: its words (the index'th of a <strings>: a look's text is the strings
    its widget in ce/ has, and a title's widget there has none) in the heading font (OpenCE, as the titles'
    pictures set them, in their colour), TALL_TITLE_SCALE larger, from the screen's left margin at every width"""
    return _widget(name, [("type", "text"), ("left", WIDE_MARGIN), ("top", 0), ("width", 640 - 2 * WIDE_MARGIN),
                          ("height", TALL_BAND), ("string_list", strings), ("string_index", index or None),
                          ("font", "heading"),
                          ("color", "#FF%02X%02X%02X" % TITLE_COLOR[:3]),
                          ("text_y", caps_text_y(TALL_BAND, large=True)),
                          ("text_scale", f"{TALL_TITLE_SCALE:g} {TALL_TITLE_SCALE:g}"),
                          ("wide", WIDE_LEFT), ("past", past(-PAST_HALF))], [])


class SettingsLayout(NamedTuple):
    """the geometry Settings' tabs and pages are laid out in: the rows' tops (a tab's, under its tabs, and a
    page's), the tabs', a row's height and step, a section's, where the rows and the panel end, the button bar's
    top, a segment's height; the screen's background, the rows', sections', panels' (by kind) and segments'
    pictures; the rows' text scale (None: their font's size); whether it is laid out past 16:9; and whether its
    titles are words (the slim header's) or pictures"""
    name: str
    tab_top: int
    page_top: int
    tabs_top: int
    row_height: int
    row_step: int
    section_height: int
    section_step: int
    section_gap: int
    rows_bottom: int
    panel_bottom: int
    bar_y: int
    segment_height: int
    background: str
    row_picture: str
    section_picture: str
    panel_picture: str
    segment_picture: str
    text_scale: str = None
    past: bool = False
    words_title: bool = False
    # (the labels' column's part of the rows' growth at 16:9: SETTINGS_WIDE_LABELS)
    wide_labels: int = 20
    # (the room either side of a segment's words: SEGMENT_PAD)
    segment_pad: int = SEGMENT_PAD


# (the rows' bottom the footer's band's line, bitmaps/gradient's at 409; the
# list does not scroll)
SETTINGS_CLASSIC = SettingsLayout("classic", 104, 80, 76, 20, 21, 18, 20, 6, 408, 400, 414, 18, "bitmaps/gradient",
                                  "main_menu/settings/row", "main_menu/settings/section",
                                  "main_menu/settings/{kind}_panel", "main_menu/settings/segment")
# (the band, the tabs under it, the rows from under them to above the
# footer's line, scrolled where they do not fit (menu_engine.c); a row
# TALL_ROW_HEIGHT high, its words SETTINGS_TALL_TEXT larger, at 16:9 as tall
# against it as small_ui's against the classic's 20, and its labels' column
# the wider for them)
TALL_ROW_HEIGHT = 24
SETTINGS_TALL_TEXT = "1 1.2"
SETTINGS_TALL = SettingsLayout("tall", TALL_BAND + 38, TALL_BAND + 10, TALL_BAND + 6, TALL_ROW_HEIGHT,
                               TALL_ROW_HEIGHT + 1, 20, 22, 6, 480 - TALL_FOOTER - 5, 480 - TALL_FOOTER - 5,
                               480 - TALL_FOOTER + 5, 20, TALL_BACKGROUND,
                               "main_menu/settings/row_tall", "main_menu/settings/section_tall",
                               "main_menu/settings/{kind}_panel_tall", "main_menu/settings/segment_tall",
                               SETTINGS_TALL_TEXT, True, True, 40, 5)
# Settings past 16:9 (SETTINGS_TALL's): the panel SETTINGS_PAST_PANEL wider (about a quarter of a 21:9 screen),
# the rows the rest; SETTINGS_PAST_LABELS of the rows' the labels' column's, the rest the values'
SETTINGS_PAST_PANEL = 93
SETTINGS_PAST_ROWS = PAST_EXTRA - SETTINGS_PAST_PANEL
SETTINGS_PAST_LABELS = 60
SETTINGS_PAST_VALUES = SETTINGS_PAST_ROWS - SETTINGS_PAST_LABELS

DISPLAY_MODES = [("FULLSCREEN", "fullscreen"), ("BORDERLESS", "borderless"), ("WINDOWED", "windowed")]
# input.left_stick_dead_zone's and right's: the game's own (-1), or a part of
# the stick's travel
# Modern aim's acceleration zone (input.aim_style "modern"): its angle from
# side to side, in degrees, and the push that starts it, in percent of the
# stick's travel (-1 the game's own)
MODERN_AIM_ANGLES = [(str(degrees), str(degrees)) for degrees in range(0, 46, 5)]
# input.look_acceleration_strength's and _time's: times the map's own ramp
# (player_control.c's LOOK_ACCELERATION_STRENGTH_MAXIMUM and _TIME_'s)
LOOK_ACCELERATION_STRENGTHS = [("OFF", "0")] + [(f"{value:g}X", f"{value:g}") for value in
                                                (0.25, 0.5, 0.75, 1, 1.25, 1.5, 1.75, 2)]
LOOK_ACCELERATION_TIMES = [(f"{value:g}X", f"{value:g}") for value in (0.25, 0.5, 0.75, 1, 1.25, 1.5, 1.75, 2)]
MODERN_AIM_THRESHOLDS = [("DEFAULT", "-1")] + [(f"{percent}%", str(percent)) for percent in range(50, 101, 5)]
# input.keyboard_layout's: the on-screen keyboard's layouts (port/linux/game/keyboard_core.c's keyboard_layouts)
KEYBOARD_LAYOUTS = [("AUTO", "auto"), ("QWERTY", "qwerty"), ("AZERTY", "azerty"), ("QWERTZ", "qwertz"),
                    ("SWEDISH/FINNISH", "swedish"), ("NORWEGIAN", "norwegian"), ("DANISH", "danish"),
                    ("SPANISH", "spanish"), ("PORTUGUESE", "portuguese")]
# display.menu_language's: the maps' Custom Edition's, or English (port/linux/game/menu_tags.c)
MENU_LANGUAGES = [("CUSTOM EDITION'S", "maps"), ("ENGLISH", "english")]
# input.rumble_strength's: the motors' strength, in percent
RUMBLE_STRENGTHS = [(f"{percent}%", str(percent)) for percent in range(0, 101, 10)]
STICK_DEAD_ZONES = [("DEFAULT (27%)", "-1")] + [(f"{percent}%", str(percent)) for percent in range(0, 51, 5)]
# (with the GOAT menus, STICK TEST, -2: the stick's own, kept by the Stick Test
# from its drift at rest; port/linux/src/stick_dead_zone.inc)
STICK_DEAD_ZONES_TESTED = STICK_DEAD_ZONES[:1] + [("STICK TEST", "-2")] + STICK_DEAD_ZONES[1:]
# input.left_stick_outer_dead_zone's and right's: the part of the travel at
# the rim read as full (none, the game's own: full only at the rim)
STICK_OUTER_DEAD_ZONES = [("NONE", "0")] + [(f"{percent}%", str(percent)) for percent in range(5, 31, 5)]
# display.fov's stops: the game's own (0), or degrees; any of 20 to 160
# typed, above 150 drawn only with Panini Projection on (panini_projection.h's
# PANINI_FIELD_OF_VIEW_MOST: why 160)
FIELDS_OF_VIEW = Slider(80, 160, 5, 20, 160, unit="°",
                        stops=(("DEFAULT", "0"),) + tuple((str(n), str(n)) for n in range(80, 161, 5)))
# display.safe_area's: 85% to 100% of the screen, a monitor's whole screen and a TV's usual 90% named
# (CE-STYLE C30); a slider along them (user 2026-11-24 item 6), 85 to 100 typed
SAFE_AREAS = Slider(85, 100, 1, 85, 100, whole=True,
                    stops=tuple((f"{n}%" + {90: " TV", 100: " MONITOR"}.get(n, ""), str(n)) for n in range(85, 101)))
# display.viewmodel_fov's: to 150, the widest rectilinear view (menu_functions.c's
# settings_viewmodel_fov_stops)
WEAPON_FIELDS_OF_VIEW = Slider(80, 150, 5, 20, 150, unit="°", stops=FIELDS_OF_VIEW.stops[:-2])
# display.viewmodel_offset_x's, _y's and _z's: centimeters, 0 the game's own
# place; the track goes the whole range (the depth's closer end is about
# where the right hand reaches the eye), any of -20 to 20 typed
VIEWMODEL_OFFSETS = Slider(-20, 20, 0.5, -20, 20, unit="cm")
# display.viewmodel_pitch's, _yaw's and _roll's: degrees, 0 the game's own
# (view_fov.c's VIEWMODEL_ROTATION_MAXIMUM_DEGREES), any of -15 to 15 typed
VIEWMODEL_ROTATIONS = Slider(-15, 15, 0.5, -15, 15, unit="°")
# display.lowered_reticle_amount's: percent of the view's height below its
# middle; any of 0 to 30 typed
LOWERED_RETICLE_AMOUNTS = Slider(1, 25, 1, 0, 30, whole=True, unit="%")
# display.vehicle_fov's: the game's own view ("default"), display.fov's
# ("match"), or degrees; any of 20 to 160 typed, as display.fov's
VEHICLE_FIELDS_OF_VIEW = FIELDS_OF_VIEW._replace(
    stops=(("DEFAULT", "default"), ("MATCH", "match")) + FIELDS_OF_VIEW.stops[1:])
# display.max_fps's stops: twice the display's refresh rate (0), the
# displays' common rates, or no limit (-1); any of 10 to 1000 typed
FRAME_RATE_LIMITS = Slider(30, 540, 1, 10, 1000, whole=True,
                           stops=(("AUTO", "0"),) + tuple((str(n), str(n)) for n in (
                               30, 60, 75, 90, 100, 120, 144, 165, 200, 240, 280, 360, 480, 540)) + (("UNLIMITED", "-1"),))
# display.menu_max_fps's: the display's refresh rate (0), common rates, or
# display.max_fps's alone (-1)
MENU_FRAME_RATE_LIMITS = [("REFRESH", "0")] + [(str(n), str(n)) for n in (30, 60, 120, 144, 240)] + [("OFF", "-1")]
# display.gamma's: Halo PC's gamma, past 1 brighter; 1 none (d3d8_device.c's
# GAMMA_LEAST and GAMMA_MOST)
GAMMA = Slider(0.5, 2.0, 0.05, 0.5, 2.0)
# display.color_filter's: the color-blind correction filters
# (port/linux/src/xgpu_hdr.h), and display.color_filter_strength's:
# how far, 0 to 100 percent
COLOR_FILTERS = [("OFF", "off"), ("PROTAN", "protan"), ("DEUTAN", "deutan"), ("TRITAN", "tritan")]
COLOR_FILTER_STRENGTHS = Slider(0, 100, 5, 0, 100, whole=True, unit="%")
# display.panini's: its strength, off (0) to 1; any of 0 to 1 typed; and
# display.panini_vertical's, 0 to 1
PANINI_STRENGTHS = Slider(0.0, 1.0, 0.25, 0.0, 1.0,
                          stops=(("OFF", "0"), ("0.25", "0.25"), ("0.5", "0.5"), ("0.75", "0.75"), ("1", "1")))
PANINI_VERTICAL = Slider(0.0, 1.0, 0.05, 0.0, 1.0)
# display.temporal_aa_sharpness's: FSR's RCAS (FSR's, and MetalFX's with
# it), off (0) to 1; any of 0 to 1 typed
UPSCALER_SHARPNESS = Slider(0.0, 1.0, 0.05, 0.0, 1.0, stops=(("OFF", "0"),) + tuple(
    (f"{n / 10:g}", f"{n / 10:g}") for n in range(1, 11)))
# display.draw_distance's: the far clip plane in world units, the game's own
# 1024 to ChupathingyCE's farthest (port/linux/game/far_clip.c); any of 1024
# to 10000 typed
DRAW_DISTANCES = Slider(1024, 10000, 1, 1024, 10000, whole=True,
                        stops=(("DEFAULT", "1024"),) + tuple((str(n), str(n)) for n in (
                            1536, 2048, 3072, 4096, 6144, 8192, 10000)))
# Render Resolution's: display.resolution_scaling's Xbox 640x480, or Full at
# display.render_scale's fractions (below 1) or display.supersampling's
# factors (above) each way (d3d8_device.c: 0.25 to 2), as a percentage
# (menu_functions.c's render_resolution_text)
RENDER_RESOLUTIONS = [("XBOX 640X480", "original")] + \
    [(f"{round(factor * 100)}%", f"{factor:g}") for factor in (0.25, 0.5, 0.75)] + [("FULL", "1")] + \
    [(f"{round(factor * 100)}%", f"{factor:g}") for factor in (1.25, 1.5, 1.75, 2)]
# (Vulkan with NVIDIA DLSS: AUTO first, display.render_scale's 0, a
# computer's default: NVIDIA's DLSS Auto mode while DLSS upscales the
# ray-traced lighting, else Full; and NVIDIA's quality modes' ratios, named
# (Ultra Performance 1/3, Performance 1/2, Balanced 0.58, Quality 2/3;
# DLAA is Full): d3d8_device.c's render_scale_dlss_auto)
RENDER_RESOLUTIONS_DLSS = [("AUTO", "0"), ("XBOX 640X480", "original"), ("25%", "0.25"),
                           ("ULTRA PERF 33%", "0.333"), ("PERF 50%", "0.5"), ("BALANCED 58%", "0.58"),
                           ("QUALITY 67%", "0.667"), ("75%", "0.75"), ("FULL", "1")] + \
    [(f"{round(factor * 100)}%", f"{factor:g}") for factor in (1.25, 1.5, 1.75, 2)]
# (Best: a computer's SMAA, as good as MSAA's samples at a fraction of their
# cost there, and its Upscaler's better still; MSAA 2x on a phone's tile GPU,
# and in the headset, whose eyes have no pass over the view: port_config.c's
# GRAPHICS_ANTI_ALIASING)
ANTI_ALIASING_HELP = ("Smooths jagged edges. On a computer SMAA looks as good as MSAA for much less of the graphics "
                      "card, and an Upscaler (Frame Rate & Sync) can look better still. MSAA is best on phones and "
                      "in VR.")
# (STRONG & WORSE: its row's spinner's 140 units, STRONG AND WORSE did not fit)
STREAMER_LEVELS = [("OFF", "off"), ("SEVERE", "severe"), ("STRONG & WORSE", "strong"), ("MILD & WORSE", "mild")]
# (display.subtitles_language: MCC's eleven, and the game's; short for the
# spinner's 140 units)
SUBTITLE_LANGUAGES = [("GAME'S", "game"), ("ENGLISH", "english"), ("FRENCH", "french"), ("GERMAN", "german"),
                      ("ITALIAN", "italian"), ("SPANISH", "spanish"), ("LATAM SPANISH", "latam_spanish"),
                      ("PORTUGUESE", "portuguese"), ("JAPANESE", "japanese"), ("KOREAN", "korean"),
                      ("TRAD. CHINESE", "chinese"), ("SIMP. CHINESE", "chinese_simplified")]
SEED_UPLOADS = (64, 128, 256, 512, 1024, 2048, 4096, 8192, 10240)
VR_CONTROLS = f"{PE}/vr_controls/vr_controls_screen"


def _page_screen(folder: str, screen: str) -> str:
    return f"{PE}/{folder}/{screen}"


# the pages that rows open (and the tabs'): folder below PE, screen, title
# (a <bitmap> name: TITLES), and for a tab its name
ADVANCED = ("video_settings/advanced", "advanced_graphics_screen")
FIRST_PERSON = ("video_settings/first_person", "first_person_screen")
# (display.vsync, display.vrr and its margin, display.max_fps and
# display.low_latency: how the frames meet the display)
FRAME_RATE = ("video_settings/frame_rate", "frame_rate_screen")
# (Frame Rate & Sync's PERFORMANCE TOOLS: the performance overlay, the
# developers' timings and logs and the benchmark, their own page as Frame
# Rate's is full)
PERFORMANCE_TOOLS = ("video_settings/frame_rate/performance_tools", "performance_tools_screen")
# (Video's EXPERIMENTAL: the features still in progress, off by default
# (display.ray_traced_lighting); shown where one of them can be)
EXPERIMENTAL = ("video_settings/frame_rate/experimental", "experimental_screen")
# (display.gamma, and display.hdr's settings and the display's peak on the
# renderers that draw it)
BRIGHTNESS_PAGE = ("video_settings/brightness", "brightness_screen")
# (Android's: the picture on a tall screen, and portrait's frame)
SCREEN_LAYOUT = ("video_settings/screen_layout", "screen_layout_screen")
# (First Person's WEAPON & BODY: what of you is drawn in first person, the
# weapon and hands (their field of view, their place), the legs, and the
# shields on the arms, their colors and the overshield's; their own page, so
# that First Person's view rows fit, #776)
WEAPON_BODY = ("video_settings/first_person/weapon_body", "weapon_body_screen")
# (Weapon & Body's weapon position: every weapon's offsets and turns, and in a
# game the held weapon's own: menu_functions.c's viewmodel_weapon_rows_show)
WEAPON_POSITION = ("video_settings/first_person/weapon_position", "weapon_position_screen")
CONTROLLER = ("gamepad_setup", "gamepad_setup_screen")
# (the controller's own button layout, each player's: controller_remap_menu.inl)
BUTTON_REMAPPING = ("gamepad_setup/button_remapping", "button_remapping_screen")
DEAD_ZONES = ("gamepad_setup/dead_zones", "dead_zones_screen")
# (aiming with a controller's gyroscope, and the flick stick: port/linux/src/xinput_sdl.c;
# menu_functions.c's gyro_rows_show)
GYRO = ("gamepad_setup/gyro", "gyro_screen")
# (opened from Advanced Stick Settings: each stick's reading and its circle,
# a hand-written screen's, port/assets/menus/screens/stick_test.xml)
STICK_TEST = "screens/stick_test"
# the NVIDIA DLSS add-on's screen (a hand-written screen's,
# port/assets/menus/screens/dlss_addon.xml), which Frame Rate & Sync opens
DLSS_ADDON = "screens/dlss_addon"
# Mods' GAME DATA (#1216: port/linux/src/game_data_page.c, port/assets/menus/
# screens/game_data.xml): the maps' sources, each its state, ADD and OPEN
# FOLDER, the copies run in the game
GAME_DATA = "screens/game_data"
# Settings' LICENSES (port/linux/src/licenses_page.c, port/assets/menus/
# screens/licenses.xml)
LICENSES = "screens/licenses"
# input.gyro_sensitivity's: the view's degrees for each degree the controller turns
GYRO_SENSITIVITY = Slider(0.25, 8.0, 0.05, 0.05, 20.0)
# input.gyro_smoothing's strengths (gyro_aim.c's gyro_aim_smoothing)
GYRO_SMOOTHING = [("OFF", "off"), ("LOW", "low"), ("MEDIUM", "medium"), ("HIGH", "high")]
GYRO_BUTTONS = [("TOUCHPAD", "touchpad"), ("LEFT PADDLE", "left_paddle"), ("RIGHT PADDLE", "right_paddle"),
                ("CAPTURE / SHARE", "misc"), ("LEFT BUMPER", "left_bumper"), ("RIGHT BUMPER", "right_bumper"),
                ("LEFT TRIGGER", "left_trigger"), ("RIGHT TRIGGER", "right_trigger"), ("LEFT STICK", "left_stick"),
                ("RIGHT STICK", "right_stick")]
KEY_BINDINGS = ("controls_setup", "controls_settings_screen")
# Key Bindings: the keyboard and mouse's actions, in groups (the order of
# port/linux/game/menu_functions.c's table of them), and its rows for a
# group's actions (the most a group has), each its action's two bindings
CONTROL_GROUPS = ["MOVEMENT", "WEAPONS", "ACTIONS", "COMMUNICATION", "VEHICLES"]
CONTROL_ROWS = 9
CONTROL_COMMAND_ROWS = {f"command_{n}" for n in range(1, CONTROL_ROWS + 1)}
# (an action's row: its name, then its two bindings' columns, to the row's end)
CONTROL_BINDINGS_X, CONTROL_BINDING_WIDTH = (136, 240), 104
STREAMER = ("interface_settings/streamer_mode", "streamer_mode_screen")
# (Interface's STREAMING & SPEEDRUN: display.state_file (port/linux/game/
# stream_state.c), display.input_display (input_display.c) and
# game.practice_keys (practice.c))
STREAMING = ("interface_settings/streaming", "streaming_screen")
# (Interface's SPARTAN LINK: display.spartan_link_shown and display.spartan_link,
# port/linux/game/spartan_link.c)
SPARTAN_LINK = ("interface_settings/spartan_link", "spartan_link_screen")
# (Mouse's menu cursor: port/linux/src/sdl_platform.c's menu_cursor_size;
# a page of its own once Mouse had no room for its size)
MENU_CURSOR_PAGE = ("mouse_settings/menu_cursor", "menu_cursor_screen")
# (Interface's CAMPAIGN: campaign.bigger_battles, port/linux/game/coop_enemies.c;
# the campaign's gameplay, a page of its own outside Online)
CAMPAIGN_PAGE = ("interface_settings/campaign", "campaign_screen")
# (Online's multiplayer rules, the host's choice in a network game, a page of
# their own once Online had no room for VEHICLE HIJACKING)
GAMEPLAY = ("network_setup/gameplay", "gameplay_screen")
# (Audio's voice chat, a page of its own)
VOICE_CHAT = ("audio_settings/voice_chat", "voice_chat_screen")
# (Audio's stereo spread and resampler, a page of their own once Audio had no
# room for BACKGROUND VOLUME)
ADVANCED_AUDIO = ("audio_settings/advanced_audio", "advanced_audio_screen")
# (Online's Discord account: port/linux/src/player_link.c)
DISCORD_ACCOUNT = ("network_setup/discord_account", "discord_account_screen")
# (the server browsers' Filters, which their FILTERS opens too: menu_functions.c's
# browser_filters_read; its title the PC version's Filters')
BROWSER_FILTERS = ("network_setup/browser_filters", "browser_filters_screen")
# Mods' MCC PACKAGES (port/linux/game/mcc_maps.c): the MCC maps installed,
# their campaign missions and collections; its MCC DOWNLOADS opens the copies
# received from hosts (_mcc_downloads), and a host's MCC map asks before it
# downloads (_mcc_download, which mcc_share.c opens by its name)
MCC_PACKAGES = ("network_setup/mcc_packages", "mcc_packages_screen")
# Button Remapping's CONTROLLER BUTTONS (port/linux/game/controller_glyphs.c,
# hud_hires_tags.c): the HUD's buttons drawn as the controller playing has
# them, Xbox, PlayStation or Switch, in the style chosen for each
CONTROLLER_BUTTONS = ("gamepad_setup/button_remapping/controller_buttons", "controller_buttons_screen")
# Button Remapping's CONTROLLER LAYOUTS (#1143: port/linux/include/controller_layouts.h): a controller's extra
# buttons named and drawn as symbols in the prompts; its EDIT BUTTONS › opens a hand-written screen,
# port/assets/menus/screens/controller_layout.xml (menu_functions.c's controller_layout_menu.inc)
CONTROLLER_LAYOUTS = ("gamepad_setup/button_remapping/controller_layouts", "controller_layouts_screen")
CONTROLLER_LAYOUT = "screens/controller_layout"
# (#1144: the question whether to use an imported layout's bindings, a hand-written pop-up)
LAYOUT_BINDINGS = "screens/layout_bindings"
MCC_DOWNLOADS = f"{PE}/network_setup/mcc_downloads"
MCC_DOWNLOAD = f"{PE}/network_setup/mcc_download"
BROWSER_FILTERS_TITLE = "main_menu/multiplayer_type_select/join_game/filters/header_filters"
BROWSER_PINGS = [("ANY", "0")] + [(f"UNDER {ms} MS", str(ms)) for ms in (300, 250, 150, 100, 50)]
# the Filters page's TICK RATE and GAME TYPE (network.browser_tick and
# network.browser_game_type: menu_functions.c's browser_tick_words and
# browser_type_words, in their order)
BROWSER_TICKS = [("ANY", "any"), ("GOAT H1 30", "30"), ("GOAT H1 60", "60"), ("GOAT H1 120", "120"),
                 ("LEGACY", "legacy")]
BROWSER_GAME_TYPES = [("ANY", "any"), ("SLAYER", "slayer"), ("TEAM SLAYER", "team_slayer"),
                      ("CAPTURE THE FLAG", "ctf"), ("ODDBALL", "oddball"), ("KING OF THE HILL", "king"),
                      ("RACE", "race"), ("SWAT", "swat"), ("INFECTION", "infection"), ("GUN GAME", "gun_game"),
                      ("CO-OP", "coop"), ("PRO 2V2", "pro_2v2")]
# Button Remapping's rows for a group's actions (the most a group has:
# controller_remap_menu.inl's pad_action_groups), and what each row does: A
# (or a click) takes the next button pressed, left and right step through
# the buttons, X leaves the action without one; its player's and group's rows
# step through them
REMAP_ROWS = 6
REMAP_HANDLERS = ['<on event="x" run="port controller clear"/>',
                  '<on event="left" run="port controller left"/>',
                  '<on event="right" run="port controller right"/>']
# the rows with a value of their own in the spinners' column, which
# menu_functions.c's discord_account_show fills in each frame: a link's (what
# the page it opens is at), an action's (what it does, its state); and
# hdr_display_show's, the display's peak
SETTINGS_STATUS_ROWS = {"discord_account", "link_status", "link_unlink",
                        *(f"link_master_{n}" for n in range(1, 5)), "hdr_display",
                        "viewmodel_weapon_reset", "gyro_found", "gyro_calibrate", "clear_caches", "mcc_import_now", "mcc_import_remove",
                        "layout_controller", "layout_export", "layout_files", "layout_bindings",
                        "remap_player", "remap_group", *(f"pad_{n}" for n in range(1, REMAP_ROWS + 1))}
# the rows whose labels menu_functions.c writes (a master server's host): the
# label's text its own, not its list's; their values the narrower column at
# the spinners' column's right end ("CODE ABC-DEF")
SETTINGS_NAMED_ROWS = {*(f"link_master_{n}" for n in range(1, 5)), *(f"pad_{n}" for n in range(1, REMAP_ROWS + 1))}
# the status rows whose values left and right step through (Button
# Remapping's player and group): a spinner's arrows either side of them
SETTINGS_STEPPED_ROWS = {"remap_player", "remap_group"}
SETTINGS_NAMED_VALUE_WIDTH = 110
# (making a profile: as the main menu's items do, its name asked, then the
# profile made and edited, menu_functions.c's settings_profile_new)
# display.movies's help: where the movies come from (xiso.c's
# xiso_extract_bink, with the maps; bink_import.c's, for a data root without)
# (the note of the older ray-traced rows the ray-traced lighting supersedes,
# dimmed while it is on: SETTINGS_ROW_ENABLED's rt_lighting_on)
RT_LIGHTING_SUPERSEDES = "Off while Ray-Traced Lighting is on: it traces its own shadows and occlusion."
MOVIES_HELP = ("Plays the Xbox's intro movie as the game starts, and its attract movies on an idle main menu. Any "
               "button skips the intro.|They are the bink folder of your Xbox disc image, copied with the maps. "
               "Without them, put the disc's bink folder beside your maps folder.")

# game.map_cache_megabytes's: every stock map kept unpacked (the disk's
# room), or the Xbox's six cache files' room (730 MB, the least it takes)
MAP_STORAGE = [("INSTANT LOADING", "0"), ("DISK SPACE SAVER", "730")]
MAP_STORAGE_HELP = ("Instant Loading keeps every map unpacked, about 3.0 GB, so loads never wait. Disk Space Saver "
                    "keeps at most 730 MB, saving 2.3 GB or more, little on most drives. A map it has not kept loads "
                    "a second or more slower.|Switching back unpacks them in the background.")

CREATE_PROFILE = ("CREATE PROFILE ›", None, None,
                  "Your name, color and controller layout are kept in a player profile. Make one to set them; the "
                  "rest of Settings works without one.", None, "create_profile", "port settings new profile")

# (#1731's C4: the rows pre-PR Settings had for settings config.toml alone set before; each GOAT H1's menus' alone,
# SETTINGS_ROW_WHEN) audio.buffer_frames's: automatic, or the frames the sound device takes at a time (48 kHz)
AUDIO_BUFFERS = [("AUTO", "0")] + [(f"{frames} ({frames / 48:.0f} MS)", str(frames))
                                   for frames in (128, 256, 512, 1024, 2048, 4096, 8192)]
# demo.keep_count's, demo.keep_megabytes's and demo.clip_seconds's
DEMO_COUNTS = [(str(count), str(count)) for count in (5, 10, 20, 50, 100)]
DEMO_MEGABYTES = [("512 MB", "512")] + [(f"{size} GB", str(size * 1024)) for size in (1, 2, 4, 8, 16)]
DEMO_CLIPS = [(f"{seconds} SECONDS", str(seconds)) for seconds in (10, 15, 30, 60, 120)]
# game.language's: the language the game asks the Xbox for ("" English)
GAME_LANGUAGES = [("ENGLISH", ""), ("JAPANESE", "ja"), ("GERMAN", "de"), ("FRENCH", "fr"), ("SPANISH", "es"),
                  ("ITALIAN", "it")]

# GOAT Settings' VR tab's page (#1731's C1, as pre-PR Settings' VR tab): every VR setting on one page, VR Setup's
# rows by their settings and those config.toml alone set before, in pre-PR's sections; GOAT H1's menus' alone
# (SETTINGS_ROW_WHEN) and in the headset alone (platform "vr"), the tab itself shown only there (goat_settings.inc's
# goat.vr). A row's key is "vr_" and its setting's name, as one key may be another page's (audio.enabled's
# "enabled"). vr.shoulders and vr.weapon_offset (three numbers each) and vr.vehicle_zoom (a list) stay
# config.toml's.
VR_SETTINGS = ("vr_settings", "vr_settings_screen")
_VR_SETUP_ROWS = {row[1]: row for screen in VR_SCREENS.values() for row in screen["rows"] if row[1]}


def _vr_row(label: str, setting: str, choices=None, help_text: str = None) -> tuple:
    """a VR page's row: VR Setup's choices and help for its setting where it has a row, the help's line breaks
    gone"""
    stock = _VR_SETUP_ROWS.get(setting)
    return (label, setting, stock[2] if choices is None else choices, " ".join((help_text or stock[3]).split()),
            "vr", "vr_" + setting.split(".", 1)[1])


VR_HUD_DEPTHS = Slider(-1, 2, 0.05, -1, 2, unit="m")
VR_SETTINGS_ROWS = [
    (SECTION, "HEADSET"),
    _vr_row("VR MODE", "vr.enabled", ON_OFF, "Plays in the headset. Off plays flat, in the window. From the next "
            "start."),
    _vr_row("HEADSET RESOLUTION", "vr.resolution_scale"),
    _vr_row("HEADSET REFRESH", "vr.refresh_rate"),
    _vr_row("FOVEATION", "vr.foveation", [("EYE", "eye"), ("FIXED", "fixed"), ("OFF", "off")],
            "Full detail where you look and less around it, which is faster. Eye follows your eyes where the headset "
            "tracks them; Fixed keeps it in the middle of each eye's view. From the next start."),
    _vr_row("FOVEATION INSET", "vr.foveation_inset", Slider(0.3, 0.8, 0.05, 0.3, 0.8),
            "How much of each eye's view is drawn at full detail: smaller is faster. From the next start."),
    (SECTION, "COMFORT"),
    _vr_row("TURNING", "vr.turn"),
    _vr_row("SNAP TURN ANGLE", "vr.snap_turn_angle"),
    _vr_row("SMOOTH TURN SPEED", "vr.smooth_turn_speed"),
    _vr_row("COMFORT VIGNETTE", "vr.comfort_vignette"),
    _vr_row("PHYSICAL CROUCH", "vr.physical_crouch"),
    _vr_row("VEHICLE VIEW", "vr.vehicle_view"),
    _vr_row("DEATH VIEW", "vr.death_view"),
    _vr_row("SEAT MOTION", "vr.seat_motion", [("STILL", "still"), ("BLINK", "blink"), ("FOLLOW HEAD", "head")],
            "Getting in and out of a vehicle's seat in the first person: Still smooths the climb and keeps your eye "
            "put in the seat; Blink jumps between places; Follow Head follows the seated body's head."),
    _vr_row("HEAD IN WALL", "vr.head_in_wall", [("OFF", "off"), ("FADE", "fade")],
            "Your head leaned into a wall or a pillar: Fade darkens the view until you step back; Off lets you see "
            "through it."),
    (SECTION, "BODY AND FIT"),
    _vr_row("DOMINANT HAND", "vr.dominant_hand"),
    _vr_row("PLAY POSITION", "vr.height"),
    _vr_row("EYE HEIGHT", "vr.player_height"),
    _vr_row("WORLD SCALE", "vr.world_scale"),
    (SECTION, "HANDS AND AIM"),
    _vr_row("HANDS", "vr.hands"),
    _vr_row("AIM", "vr.aim"),
    _vr_row("TWO-HANDED AIM", "vr.two_handed"),
    _vr_row("AIM ASSIST", "vr.aim_assist"),
    _vr_row("GAMEPAD VIEW", "vr.gamepad_view"),
    _vr_row("SWAP STICKS", "vr.swap_sticks"),
    (SECTION, "WEAPONS"),
    _vr_row("SWING TO MELEE", "vr.melee_gesture"),
    _vr_row("HOLSTERS", "vr.holsters"),
    _vr_row("SCOPE VIEW", "vr.scope_view"),
    _vr_row("SCOPES", "vr.scopes", ON_OFF,
            "Aiming with the controller, zooming magnifies a view of its own and leaves the rest as it was. Off "
            "uses the game's zoom, which magnifies nothing in the headset."),
    _vr_row("SCOPE GUN", "vr.scope_gun", [("HIDDEN", "hidden"), ("GHOST", "ghost"), ("VISIBLE", "visible")],
            "With the smart-link scope, how your weapon shows where it crosses the zoom's window: behind it, "
            "faintly through it, or in front of it."),
    _vr_row("RELOAD BY HAND", "vr.manual_reload"),
    _vr_row("GRENADE THROW", "vr.grenade_throw", [("GESTURE", "gesture"), ("BOTH", "both"), ("BUTTON", "button")],
            "Gesture: hold the left grip, draw your hand back, swing and let go. Button: the left trigger. Both: "
            "either."),
    _vr_row("RECOIL", "vr.recoil", Slider(0, 1, 0.05, 0, 1),
            "How far the weapon in your hand kicks as it fires. Your aim and the shots stay where you point."),
    _vr_row("WEAPON HAPTICS", "vr.weapon_haptics", Slider(0, 1, 0.05, 0, 1),
            "How strongly the controllers feel each weapon firing, and the hits on you."),
    _vr_row("GRAB WORLD", "vr.grab_world", ON_OFF,
            "Reach down and grip to pick up a weapon; push a hand into a door's panel or a switch to press it. X "
            "works either way."),
    _vr_row("SMARTLINK SIZE", "vr.smartlink_size", Slider(30, 100, 5, 30, 100, whole=True, unit="°"),
            "How wide the smart-link zoom's window is, in degrees of your view."),
    _vr_row("SMARTLINK PLACE", "vr.smartlink_place", [("RETICLE", "reticle"), ("VISOR", "visor")],
            "Where the smart-link zoom's window is: around the reticle, moving with your hand, or on your visor "
            "where the HUD is."),
    (SECTION, "VEHICLES"),
    _vr_row("VEHICLE CLIMB", "vr.vehicle_climb", ON_OFF,
            "Climb into and out of vehicles with your hands: grip a hold and pull. X works as ever."),
    _vr_row("VEHICLE FLIP", "vr.vehicle_flip", [("LIFT", "lift"), ("BUTTON", "button"), ("BOTH", "both")],
            "How an overturned vehicle is flipped: gripping low beside it with both hands and lifting, by X, or "
            "either."),
    _vr_row("GHOST STEERING", "vr.ghost_steering", [("HANDLEBARS", "handlebars"), ("LOOK", "look")],
            "Handlebars: grip both handles and turn them, the guns aiming where they point. Look: it steers where "
            "the right controller points."),
    _vr_row("WARTHOG STEERING", "vr.warthog_steering", [("WHEEL", "wheel"), ("LOOK", "look")],
            "Wheel: grip the wheel with both hands and turn it. Look: it steers where the right controller points."),
    _vr_row("SCORPION VIEW", "vr.scorpion_view", [("FEED", "feed"), ("HATCH", "hatch"), ("INSIDE", "inside")],
            "Driving a Scorpion in the first person: a cockpit with the world on a display all around you, standing "
            "in the turret's hatch, or inside the hull at its vision blocks."),
    (SECTION, "HUD"),
    _vr_row("HUD", "vr.hud"),
    _vr_row("HUD DISTANCE", "vr.hud_distance"),
    _vr_row("HUD SIZE", "vr.hud_size"),
    _vr_row("HUD DEPTH", "vr.hud_depth"),
    _vr_row("HUD WRAP", "vr.hud_wrap"),
    _vr_row("HUD LAG", "vr.hud_lag"),
    _vr_row("HUD GLOW", "vr.hud_glow"),
    _vr_row("HUD ON GLASS", "vr.hud_glass"),
    _vr_row("HUD REACTS", "vr.hud_react"),
    _vr_row("HUD DEPTH TRACKER", "vr.hud_depth_tracker", VR_HUD_DEPTHS,
            "With the visor HUD, how far the motion tracker is from the HUD at depth 1X, in meters: less than 0 is "
            "nearer."),
    _vr_row("HUD DEPTH STATUS", "vr.hud_depth_status", VR_HUD_DEPTHS,
            "With the visor HUD, how far the shields and health are from the HUD at depth 1X, in meters."),
    _vr_row("HUD DEPTH WEAPON", "vr.hud_depth_weapon", VR_HUD_DEPTHS,
            "With the visor HUD, how far the weapon, its ammunition and the grenades are from the HUD at depth 1X, "
            "in meters."),
    _vr_row("HUD DEPTH WORLD", "vr.hud_depth_world", VR_HUD_DEPTHS,
            "With the visor HUD, how far the waypoints and the players' names are from the HUD at depth 1X, in "
            "meters."),
    _vr_row("HUD TRACKER TILT", "vr.hud_tracker_tilt", Slider(-45, 45, 5, -45, 45, whole=True, unit="°"),
            "With the visor HUD in depth, how far the motion tracker tilts back."),
    (SECTION, "VISOR"),
    _vr_row("HELMET RIM", "vr.helmet_rim"),
    _vr_row("RIM DEPTH", "vr.helmet_rim_depth"),
    _vr_row("HELMET RIM REACH", "vr.helmet_rim_reach", Slider(0, 0.2, 0.01, 0, 0.2),
            "How far in from the edges of your view the helmet's rim begins, a fraction of them."),
    _vr_row("VISOR SHADE", "vr.visor_frame"),
    _vr_row("SHIELD EFFECTS", "vr.visor_effects"),
    _vr_row("SHIELD ENERGY", "vr.visor_energy"),
    (SECTION, "MENUS"),
    _vr_row("MENU DISTANCE", "vr.menu_distance"),
    _vr_row("MENU WIDTH", "vr.menu_width"),
]

PAGES = {
    # ---- the tabs
    "video_settings": {
        "screen": "video_settings_screen", "tab": "VIDEO",
        "about": "The window, the frame rate and the graphics.",
        "rows": [
            (SECTION, "DISPLAY"),
            ("WINDOW", "display.mode", DISPLAY_MODES,
             "How the game takes the screen. Fullscreen sets the display to the game's resolution. Borderless "
             "covers it with a window that others open over. Windowed is a window to move and resize. F11 "
             "switches between the two.", "computer"),
            # (in Window Size's place, the one the display mode shown uses:
            # SETTINGS_ROW_WHEN; port/linux/game/menu_tags.c
            # adds the display's resolutions, and puts the sizes that fit the
            # desktop in place of Window Size's own)
            ("RESOLUTION", "display.resolution", [("NATIVE", "native")],
             "What fullscreen and borderless draw at. Native is the display's own, the sharpest; a lower one is "
             "lighter on a slow computer, and softer. Fullscreen sets the display to it; borderless scales it.",
             "computer"),
            ("WINDOW SIZE", "display.window_size", [("1280 x 960", "1280x960")],
             "The window's size: 4:3 first, then 16:10, 16:9 and 21:9. Its edges can also be dragged.", "computer"),
            # (shown while Window shows FULLSCREEN where fullscreen can set
            # the display's rate: SETTINGS_ROW_WHEN;
            # port/linux/game/menu_tags.c adds the display's rates)
            ("REFRESH RATE", "display.refresh_rate", [("AUTO", "0")],
             "How many times a second the display shows a picture while the game is fullscreen. Auto keeps the "
             "display's own. VSync and Max FPS's Auto follow it.", "computer"),
            ("FRAME RATE & SYNC ›", None, _page_screen(*FRAME_RATE),
             "VSync, variable refresh (G-SYNC, FreeSync), the most frames a second and low latency.", None),
            ("FIELD OF VIEW", "display.fov", FIELDS_OF_VIEW,
             "How wide you see on foot, in degrees across 16:9. Default is the Xbox's. Above 150 needs Panini "
             "Projection. Passengers use it too; driver and gunner: First Person.|Click the number (or press A) "
             "to type 20 to 160. Capped at 110 in Pro 2v2 games.", None),
            ("ORIENTATION", "display.orientation",
             [("LANDSCAPE", "landscape"), ("PORTRAIT", "portrait"), ("AUTO", "auto")],
             "Which way up you hold the device. Portrait has a strip of buttons along the top, the picture under "
             "it and the touch controls below it. Auto turns with the device.", "android"),
            ("SCREEN LAYOUT ›", None, _page_screen(*SCREEN_LAYOUT),
             "Where the picture sits on a screen taller than it, its shape, and the frame around it in portrait.",
             "android"),
            ("FIRST PERSON ›", None, _page_screen(*FIRST_PERSON),
             "The vehicles' and scopes' fields of view, the Panini projection, how far you see, the reticle, a "
             "passenger's view, and your weapon, body and shields.", None),
            # (display.safe_area: the menus fitted and the HUD's corners moved into it,
            # port/linux/game/safe_area.inc)
            ("SAFE AREA", "display.safe_area", SAFE_AREAS,
             "How much of the screen the menus and the HUD keep inside. Lower it if they are cut off at your "
             "TV's edges. 100% suits a monitor, about 90% a TV.", None),
            (SECTION, "GRAPHICS"),
            # (Classic or Enhanced, CUSTOM while any setting it chooses is
            # another value: menu_functions.c's graphics_preset_show; choosing
            # either sets them all again, as config_write does)
            ("QUALITY", "display.graphics", [("ENHANCED", "enhanced"), ("CLASSIC", "classic"), ("CUSTOM", "custom")],
             "Enhanced: smoother edges, sharper textures and shadows, smoother lighting. Classic looks as the "
             "Xbox did.|Changing one shows CUSTOM.", None),
            # (display.battery_saver: port/linux/src/battery_saver.c)
            # (from Interface: port/linux/game/spartan_link.c's row took its place)
            ("HIGH-RES TEXT", "display.high_res_text", ON_OFF,
             "Draws text and titles with sharp high-resolution fonts. Off draws the game's own.", None),
            ("BATTERY SAVER", "display.battery_saver", [("OFF", "off"), ("ON", "on"), ("AUTO", "auto")],
             "Up to 60 frames a second and Classic graphics, for a longer battery and a cooler device. Auto turns "
             "it on while the device runs on its battery. Your own settings come back as it turns off.", None),
            # (display.gamma's page, and display.hdr's rows on the renderers
            # that draw it: menu_files.c's "hdr")
            ("BRIGHTNESS ›", None, _page_screen(*BRIGHTNESS_PAGE),
             "How bright the picture is: its gamma, soft particles, and on an HDR display, HDR's look, how bright "
             "white and the HUD are, and the display's peak.", None, "brightness_settings"),
            ("ADVANCED GRAPHICS ›", None, _page_screen(*ADVANCED),
             "Render resolution, anti-aliasing, texture filtering, model detail, shadows, the lighting and the "
             "shields' glow, and smooth motion.", None),
            # (the features still in progress, their own page, EXPERIMENTAL;
            # shown while one of them can be: SETTINGS_ROW_WHEN)
            ("EXPERIMENTAL ›", None, _page_screen(*EXPERIMENTAL),
             "Features still in progress, off by default: expect visual bugs and a lower frame rate.",
             "desktop android", "experimental"),
        ],
    },
    "audio_settings": {
        "screen": "audio_settings_screen", "tab": "AUDIO",
        "about": "The sound and its devices, 3D audio, the volumes and voice chat.",
        "rows": [
            # (the devices' rows: port/linux/game/menu_tags.c adds the devices
            # SDL finds; 3D audio, the reverb and the resampler:
            # port/linux/src/dsound_sdl.c)
            (SECTION, "SOUND"),
            ("OUTPUT DEVICE", "audio.output_device", [("SYSTEM DEFAULT", "default")],
             "Where the game's sound and the other players' voices play.", "desktop"),
            # (audio.channels: the speakers mixed for, read when the game starts: port/linux/src/dsound_sdl.c)
            (f"SPEAKERS {RESTART}", "audio.channels",
             [("AUTO", "auto"), ("STEREO", "stereo"), ("2.1", "2.1"), ("5.1", "5.1"), ("7.1", "7.1")],
             "The speakers the sound is mixed for. Auto follows the system's. 2.1 puts the bass on a subwoofer; "
             "7.1 needs Speaker Render's Panned. Takes effect when the game restarts.", "desktop"),
            ("3D AUDIO", "audio.spatial", [("AUTO", "auto"), ("HEADPHONES", "headphones"), ("SPEAKERS", "speakers")],
             "Where the sounds around you come from. Auto and Headphones place each ahead, behind, above or below "
             "you, as the Xbox's 3D audio did on speakers and headphones alike; Speakers pans them left and right.",
             None),
            ("REVERB", "audio.reverb", ON_OFF,
             "Echoes sounds as the place you are in would, and muffles those behind walls, as the Xbox did. It "
             "costs a little of the processor.", None),
            # (the subtitles' rows on its page: this one had no room)
            ("SUBTITLES & MORE ›", None, _page_screen(*ADVANCED_AUDIO),
             "Subtitles for the campaign's dialogue, the resampler, and how wide stereo sounds from mods and "
             "custom maps are heard.", None),
            ("SOUND", "audio.enabled", ON_OFF,
             "Turns all sound off or on, at once.", None),
            # (voice chat: this machine's own, port/linux/game/network_voice.c;
            # its page has the hit sounds' rows too, leaving the volumes room)
            ("MULTIPLAYER ›", None, _page_screen(*VOICE_CHAT),
             "Voice chat in network games (your microphone and the other players' voices' volume) and hit "
             "sounds.", None, "voice_chat_settings"),
            (SECTION, "VOLUME"),
            ("MASTER VOLUME", "audio.volume", MASTER_VOLUMES,
             "The volume of everything the game plays. 100% is the Xbox's level; up to 200% is louder.", None),
            ("MUSIC VOLUME", "audio.music_volume", VOLUMES, "The music's volume.", None),
            ("DIALOGUE VOLUME", "audio.dialogue_volume", VOLUMES,
             "The characters' speech: Cortana, the Marines and the cutscenes' lines.", None),
            ("EFFECTS VOLUME", "audio.effects_volume", VOLUMES,
             "Every other sound: weapons, vehicles and the world.", None),
            # (port/linux/src/dsound_sdl.c's sound_target)
            ("BACKGROUND VOLUME", "audio.background_volume", VOLUMES,
             "The volume while the game's window is in the background or minimized. 0% mutes it; 100% keeps it "
             "as it is.", "desktop"),
            # (port/linux/src/dsound_sdl.c's night_compress)
            # (audio.propagation: port/linux/game/acoustic_game.c)
            ("AUDIO MODE", "audio.propagation", AUDIO_MODES,
             "How sounds reach you past walls and doors. Xbox as the Xbox did; Enhanced follows the level's "
             "shape; In-house adds the air and edges.", None),
            ("LISTENING MODE", "audio.listening_mode", [("DEFAULT", "default"), ("NIGHT", "night")],
             "Default plays the sound as it is. Night evens it out for playing quietly: speech and quiet sounds "
             "come up, explosions and gunfire come down.", None),
        ],
    },
    ADVANCED_AUDIO[0]: {
        "screen": ADVANCED_AUDIO[1], "title": "SUBTITLES & ADVANCED AUDIO",
        "rows": [
            # (port/linux/game/subtitles.c: MCC's lines, read from the player's
            # own install; dimmed without it: SETTINGS_ROW_ENABLED)
            (SECTION, "SUBTITLES"),
            ("SUBTITLES", "display.subtitles", ON_OFF,
             "Shows the campaign's dialogue at the bottom of the screen as it plays, with its speaker.|Read from "
             "your own Halo: The Master Chief Collection (its install or mcc_maps): without it, this is off.", None),
            ("SUBTITLE LANGUAGE", "display.subtitles_language", SUBTITLE_LANGUAGES,
             "The subtitles' language. Game's follows the game's language. A line the game's font cannot draw "
             "is shown in English.", None),
            (SECTION, "COLOR FILTER"),
            # (display.color_filter: one 3x3 matrix over the whole
            # frame in its last pass, xgpu_hdr.c's xgpu_hdr_color_filter_rows; not the VR
            # build's: SETTINGS_ROW_WHEN)
            ("COLOR FILTER", "display.color_filter", COLOR_FILTERS,
             "Shifts the colours the game, the HUD and the menus show, so that reds and greens (Protan, Deutan) "
             "or blues and yellows (Tritan) that look alike stand apart. Whites and greys stay as they are.",
             None),
            # (dimmed while the filter is off: SETTINGS_ROW_ENABLED)
            ("FILTER STRENGTH", "display.color_filter_strength", COLOR_FILTER_STRENGTHS,
             "How far the color filter shifts the colours: 100% fully, lower a little. Off shows the game as it is "
             "drawn.|Click the number (or press A) to type any from 0 to 100.", None),
            # (port/linux/game/subtitles.c's plate)
            ("SUBTITLE PLATE", "display.subtitles_plate", [("STANDARD", "standard"), ("SOLID", "solid"), ("NONE", "none")],
             "The dark plate behind a subtitle. Standard is see-through; Solid is opaque for the clearest reading; "
             "None draws only the text and its outline.", None),
            (SECTION, "ADVANCED AUDIO"),
            # (port/linux/src/dsound_sdl.c's stereo spread)
            ("STEREO SPREAD", "audio.stereo_spread", STEREO_SPREADS,
             "How wide stereo sounds from mods and custom maps are heard: left and right from either side, "
             "narrowing with distance. 0 makes each one point. The game's own sounds play as on the Xbox.", None),
            ("RESAMPLER", "audio.resampler", [("XBOX", "xbox"), ("CLEAN", "sinc"), ("CLASSIC", "linear")],
             "How sounds are converted to your speakers' rate. Xbox sounds as the Xbox did; Clean is clearer; "
             "Classic is brighter but harsher. Xbox and Classic cost a little less.", None),
            # (audio.doppler and audio.buffer_frames: port/linux/src/dsound_sdl.c's; GOAT H1's menus' alone:
            # SETTINGS_ROW_WHEN)
            ("DOPPLER", "audio.doppler", ON_OFF,
             "Shifts the pitch of sounds moving toward or away from you, as the Xbox did (a Banshee passing "
             "by).|Off keeps their pitch.", None),
            ("AUDIO BUFFER", "audio.buffer_frames", AUDIO_BUFFERS,
             "How much sound the device takes at a time. Smaller is heard sooner; larger rides out stalls that "
             "would cut the sound out. From the next start.|Auto starts small and grows each time the sound runs dry.", "desktop"),
            # (audio.menu_sounds: source/interface/ui_widget.c's ui_play_audio_feedback_sound; the VOLUME
            # page has no room left)
            ("MENU SOUNDS", "audio.menu_sounds", ON_OFF,
             "The menus' clicks and beeps as you move, choose and go back. Off keeps them quiet; the game's own "
             "sounds play as set.", None),
            # (port/linux/game/acoustic_game.c's prebake; dimmed unless
            # audio.propagation is "inhouse": settings_condition_term's
            # inhouse_heard)
            ("PRE-BAKE BEFORE PLAY", "audio.inhouse_prebake", ON_OFF,
             "In-house 3D audio (a test) works out each area's echoes as it loads, so every room sounds right "
             "from the first second.|The load waits for it the first time: seconds on a fast processor, up to "
             "two minutes on a slow one. After that it is read from disk.", None),
            # (port/linux/src/dsound_sdl.c's panned render and bass management;
            # both read when the game starts)
            ("SPEAKER RENDER", "audio.speaker_render", [("XBOX", "xbox"), ("PANNED", "panned")],
             "On 5.1 and 7.1, how the sounds around you are placed. Xbox plays them from the front and back "
             "pairs, as the Xbox did; Panned places each on every speaker around you, the center and sides too. "
             "Takes effect when the game restarts.", "desktop"),
            ("CROSSOVER", "audio.crossover_hz",
             [("OFF", "0"), ("60 HZ", "60"), ("80 HZ", "80"), ("100 HZ", "100"), ("120 HZ", "120")],
             "With Panned on 5.1 and 7.1, moves the bass of every speaker below this to the subwoofer, for "
             "speakers too small for it. 80 Hz suits most. Takes effect when the game restarts.", "desktop"),
        ],
    },
    VOICE_CHAT[0]: {
        "screen": VOICE_CHAT[1], "title": "MULTIPLAYER AUDIO",
        "rows": [
            # voice chat: this machine's own (port/linux/game/network_voice.c)
            (SECTION, "VOICE CHAT"),
            ("VOICE CHAT", "audio.voice_chat",
             [("PUSH TO TALK", "push_to_talk"), ("OPEN MIC", "open_mic"), ("OFF", "off")],
             "Talk to the other players in network games: while Push to Talk is held (Key Bindings sets its key), "
             "whenever you speak, or never.", None),
            ("INPUT DEVICE", "audio.input_device", [("SYSTEM DEFAULT", "default")],
             "The microphone voice chat listens to.", "desktop"),
            ("VOICE VOLUME", "audio.voice_volume", VOLUMES, "How loud the other players' voices are.", None),
            # (port/linux/game/hit_sounds.c, and the host's rule for its
            # games: network_standard.c's network_standard_hit_sounds_allowed)
            (SECTION, "HIT SOUNDS"),
            ("HIT SOUNDS", "audio.hit_sounds", ON_OFF,
             "A short beep each time you damage another player, as the host dealt it. A host may forbid them in "
             "its games.|The beep is a placeholder for now.", None),
            ("ALLOW HIT SOUNDS", "network.allow_hit_sounds", YES_NO,
             "In the games you host, whether the players may hear their hit sounds. A Legacy game's players "
             "cannot be told.", None),
        ],
    },
    # (CONTROLS: the mouse's rows, in Mouse Setup's place)
    "mouse_settings": {
        "screen": "mouse_settings_screen", "tab": "CONTROLS",
        "about": "The mouse, the controller and the keys.",
        # (two sections: with VR Setup's row, the VR build's rows fill the
        # page to the footer, as test_settings_rows_fit checks)
        "rows": [
            (SECTION, "MOUSE AND KEYBOARD"),
            ("SENSITIVITY", "input.mouse_sensitivity", MOUSE_SENSITIVITY,
             "How far the view turns as the mouse moves, on Counter-Strike 2's scale: your CS2 number turns the "
             "same here. Drag the slider, or press left and right. Click the number (or press A) to type an exact "
             "value, e.g. 1.7, then press Enter.|No acceleration.",
             None),
            ("VERTICAL SENSITIVITY", "input.mouse_vertical_sensitivity", VERTICAL_SENSITIVITIES,
             "How far the view turns up and down, of how far it turns side to side. 1X turns it as far.", None),
            ("ZOOM AIM SPEED", "input.zoom_sensitivity", [("CS2", "cs2"), ("ORIGINAL", "halo")],
             "How fast you turn while zoomed in. CS2 matches Counter-Strike 2's scoped feel; Original is how Halo "
             "felt.|Mouse only: controllers always turn as Halo did.", None),
            ("INVERT MOUSE", "input.invert_mouse", YES_NO,
             "Moving the mouse forward looks down, as a flight stick does.", None),
            ("MOUSE AIM ASSIST", "input.mouse_aim_assist", ON_OFF,
             "Slows and drags your aim along with a target while you aim with the mouse, as it does with a "
             "controller.|Off in Pro 2v2 games, for everyone.", None),
            # (off, dimmed, in a 2V2 Classic game: menu_functions.c's
            # direct_camera_row_show)
            ("INSTANT AIM", "display.direct_camera", ON_OFF,
             "Turns the view the moment the mouse moves, not up to two of the game's updates later. Off feels as "
             "the original did.|Off for everyone in a Pro 2v2 Classic game; yours again after it.", "computer"),
            # (its own page once Mouse had no room for MENU CURSOR SIZE; hidden in
            # the headset, where VR Setup's row takes its room and the menus have
            # no desktop pointer: SETTINGS_ROW_WHEN)
            ("MENU CURSOR ›", None, _page_screen(*MENU_CURSOR_PAGE),
             "The menus' blue arrow for the mouse, on or off, and its size.", "computer",
             "menu_cursor"),
            # (display.menu_scroll_speed: GOAT Settings' table's wheel=, its
            # goat.menu.wheel binding; GOAT H1's menus' alone: SETTINGS_ROW_WHEN)
            ("MENU SCROLL SPEED", "display.menu_scroll_speed", Slider(1, 5, 1, 1, 5, whole=True),
             "How many rows the list moves for each notch of the mouse wheel.", "computer"),
            # (display.menu_smooth_scroll: GOAT H1's menus' lists and tabs glide; theirs alone: SETTINGS_ROW_WHEN)
            ("SMOOTH SCROLLING", "display.menu_smooth_scroll", [("ON", "true"), ("OFF", "false")],
             "The lists and tabs glide as they scroll.|Off moves them at once, for less motion.", "computer"),
            # (display.menus, display.menu_pictures and display.menu_fade: GOAT H1's menus' alone:
            # SETTINGS_ROW_WHEN)
            ("MENU STYLE", "display.menus", [("PC", "pc"), ("XBOX", "xbox")],
             "The main menu: the PC version's, or the Xbox's.", None),
            ("MENU PICTURES", "display.menu_pictures", ON_OFF,
             "Draws the menus' pictures of the missions and multiplayer maps again, sharp, from your own maps, once "
             "as the main menu first shows.|Off keeps the originals.", "desktop"),
            ("MENU ANIMATIONS", "display.menu_fade", [("OFF", "false"), ("ON", "true")],
             "Choosing a level fades the menus to black over a second before it loads, as on the Xbox.|Off loads "
             "it at once.", None),
            ("KEY BINDINGS ›", None, _page_screen(*KEY_BINDINGS),
             "The keys and mouse buttons for each action, two for each.", None),
            ("BUTTON PROMPTS", "input.button_prompts",
             [("AUTO", "auto"), ("CONTROLLER", "controller"), ("KEYBOARD", "keyboard")],
             "The buttons the HUD's prompts show. Auto shows the keys or the controller's buttons, as you last "
             "played with.", None),
            (SECTION, "CONTROLLER"),
            ("CONTROLLER ›", None, _page_screen(*CONTROLLER),
             "The look sensitivity and inversion, the button and stick layouts, and vibration, kept in your player "
             "profile.", None),
            # (VR Setup, the VR build's, while it plays in the headset)
            ("VR SETUP ›", None, VR_CONTROLS,
             "Your hands, aiming, turning, your height, the HUD and the menus in VR.", "vr"),
            # (every VR setting on one page, GOAT Settings' VR tab's: VR_SETTINGS; GOAT H1's menus' alone:
            # SETTINGS_ROW_WHEN)
            ("VR SETTINGS ›", None, _page_screen(*VR_SETTINGS),
             "The headset, comfort, your body and hands, weapons, vehicles, the HUD, the visor and the menus in VR.",
             "vr", "vr_settings"),
            # (input.crouch: the controller's and the keys'; input.touch_crouch: the touch controls')
            ("CROUCH", "input.crouch", [("HOLD", "hold"), ("TOGGLE", "toggle")],
             "Hold crouches while the button is held, as Halo did. Toggle crouches at a tap until you press it "
             "again, jump, take a seat or die; holding it still crouches while held.", None),
            ("CROUCH WALK", "input.crouch_walk", [("OFF", "false"), ("ON", "true")],
             "Off: a full push of the stick stands you up from a crouch, as Halo did. On: you stay crouched "
             "and walk at a crouch's speed.|The touch controls always stay crouched.", None),
            ("TOUCH CROUCH", "input.touch_crouch", [("TOGGLE", "toggle"), ("HOLD", "hold")],
             "The touch controls' Crouch. Toggle crouches at a tap until the next tap, a jump, a seat or death; "
             "Hold crouches while your finger is on it.", "touch"),
            # (the touch controls' own: GOAT H1's menus' alone, SETTINGS_ROW_WHEN)
            ("TOUCH CONTROLS", "input.touch_controls", [("AUTO", "auto"), ("ON", "on"), ("OFF", "off")],
             "The on-screen controls in a game. Auto shows them while no controller is connected, On with one too, "
             "Off never.|The menus take taps in any case.", "touch"),
            ("TOUCH CAPTIONS", "input.touch_captions", ON_OFF,
             "Writes what each touch button does (JUMP, MELEE, FIRE) under it.|Off shows the buttons alone.",
             "touch"),
            ("TOUCH AIM ASSIST", "input.touch_aim_assist", ON_OFF,
             "Swipe aiming gets a controller's aim assist: the aim slows over a target and follows a moving "
             "one.|Off aims as a mouse does.", "touch"),
        ],
    },
    "network_setup": {
        "screen": "network_settings_screen", "tab": "ONLINE",
        "about": "Internet play, sharing maps and updates.",
        "rows": [
            # (in a game, the rows that would drop it or are the main menu's
            # are hidden: SETTINGS_ROW_WHEN)
            (SECTION, "INTERNET"),
            ("INTERNET PLAY", "network.online", ON_OFF,
             "Host and join games over the internet with invite links, and find public games. Off keeps to the "
             "local network.", "desktop android"),
            ("OPEN ROUTER PORT", "network.allow_upnp", ON_OFF,
             "Asks your router to open the game's port (UPnP), so that players can reach the games you host.",
             "desktop android"),
            ("JOIN FROM CLIPBOARD", "network.join_from_clipboard", ON_OFF,
             "Joins a game when you switch to the game with its invite link copied.", "desktop android"),
            # (its value the account's state: menu_functions.c's
            # discord_account_show)
            ("DISCORD ACCOUNT ›", None, _page_screen(*DISCORD_ACCOUNT),
             "Link your Discord account, so that servers that block VPNs let you in while you use one.", None,
             "discord_account"),
            ("SERVER BROWSER FILTERS ›", None, _page_screen(*BROWSER_FILTERS),
             "Which games the server browser and the local network's list show: full and empty games, a "
             "password, the ping, the game types, and words to search for.", None),
            # (Interface's until its page had no room for SHOW FRAME RATE: what
            # other players send, so Online's; its files keep their names)
            ("STREAMER MODE ›", None, _page_screen(*STREAMER),
             "Hides offensive words in names and text from other players, maps and mods, as stars.", None),
            ("GAMEPLAY ›", None, _page_screen(*GAMEPLAY),
             "The game's rules: how weapons are picked up, vehicle hijacking, the view while dead, the tick rate "
             "and the animations.", None),
            # (port/linux/game/map_share.c: this machine's part in another's
            # game)
            (SECTION, "MAP SHARING"),
            ("DOWNLOAD MAPS", "network.map_download", ON_OFF,
             "Joining a game on a map you do not have downloads it, if it is shared: a Custom Edition map from "
             "the players, an MCC map from the host, after asking.", "desktop android"),
            ("HELP SEND MAPS", "network.map_seed", ON_OFF,
             "In another player's game, sends its map to the players who join without it, as a torrent's peers "
             "do.", "desktop android"),
            ("UPLOAD LIMIT", "network.map_seed_upload",
             [(f"{kb} KB/S" if kb < 1024 else f"{kb // 1024} MB/S", str(kb)) for kb in SEED_UPLOADS],
             "The most of your upload that sending maps takes, so that the game keeps the rest.",
             "desktop android"),
            (SECTION, "UPDATES"),
            ("CHECK FOR UPDATES", "update.auto", ON_OFF,
             "Looks for a new version when the game starts.", "desktop android"),
        ],
    },
    "interface_settings": {
        "screen": "interface_settings_screen", "tab": "INTERFACE",
        "about": "The HUD, the players' names, the scoreboard, the chat and the campaign.",
        "rows": [
            (SECTION, "HUD"),
            ("HIGH-RES HUD", "display.high_res_hud", ON_OFF,
             "Draws the HUD from sharp high-resolution redraws. Off draws the game's own pictures.", None),
            # (shown while HIGH-RES HUD is: SETTINGS_ROW_WHEN)
            ("BUTTON STYLE", "display.hud_button_style",
             [("CLASSIC", "classic"), ("GEMS", "gems"), ("DARK GEMS", "menu_gems")],
             "The buttons the HUD draws. Classic: plain Xbox buttons. Gems: shaded Xbox buttons. Dark Gems: the "
             "menus' button artwork.", None),
            # (display.hide_hud: the HUD's state as the game starts, which the Hide HUD key switches; GOAT H1's
            # menus' alone: SETTINGS_ROW_WHEN)
            ("HIDE HUD", "display.hide_hud", [("OFF", "false"), ("ON", "true")],
             "Hides the HUD, the reticle, the clock and the names over the players, for clean footage and "
             "screenshots. The Hide HUD key switches it in a game.|Scripts still hide the HUD in cutscenes.", None),
            # (port/linux/game/spartan_link.c: co-op and team games; HIGH-RES
            # TEXT moved to Video's GRAPHICS to make room; its rows a page of
            # their own once it had two)
            ("SPARTAN LINK ›", None, _page_screen(*SPARTAN_LINK),
             "Your teammates' views beside the motion tracker in co-op and team games: on or off (B or D-pad Down "
             "in a game), and their size.", None),
            # (the streamers' and runners' tools: a state file, the input
            # display, the match timer, the practice keys; MATCH TIMER moved
            # there to make room for the row)
            ("STREAMING & SPEEDRUN ›", None, _page_screen(*STREAMING),
             "A state file for stream overlays, an on-screen input display, the match timer, and practice keys "
             "for speedrunners.", None),
            # (the campaign's own gameplay, outside Online: BIGGER BATTLES)
            ("CAMPAIGN ›", None, _page_screen(*CAMPAIGN_PAGE),
             "The campaign's battles: every enemy squad two or three times as large.", None),
            (SECTION, "MULTIPLAYER"),
            ("PLAYER NAMES", "display.player_names",
             [("ALL", "all"), ("ALLIES", "allies"), ("ENEMIES", "enemies"), ("NONE", "none")],
             "In multiplayer, whose names are drawn above their heads.", None),
            ("NAME SIZE", "display.player_name_scale",
             [(f"{value:g}x", f"{value:g}") for value in (0.5, 0.75, 1, 1.25, 1.5, 2)],
             "How large the players' names are drawn.", None),
            ("SCOREBOARD", "display.scoreboard_team_layout", [("TEAMS", "teams"), ("BY SCORE", "score")],
             "A team game's scoreboard: a column for each team, or every player in order of score.", None),
            ("SCOREBOARD PANEL", "display.scoreboard_background", ON_OFF,
             "Draws a dark panel behind the scoreboard, for clearer text.", None),
            # (the text chat's: port/linux/game/network_chat.c)
            (SECTION, "CHAT"),
            ("TEXT CHAT", "display.text_chat", [("SHOW", "true"), ("HIDE", "false")],
             "Shows the text chat. Hide draws none of its lines, and its keys and D-pad Up open nothing.", None),
            ("CHAT TEXT", "display.chat_style", [("COLORS", "colors"), ("WHITE", "white")],
             "Colors draws the names in their team's color; White draws it all white, as Custom Edition does.",
             None),
        ],
    },
    "profile_settings": {
        "screen": "profile_settings_screen", "tab": "PROFILES",
        "about": "Your player profiles, your name and color, and the disk space the maps and caches take.",
        "rows": [
            # (with no profile, NAME, COLOR and MANAGE PROFILES are hidden and
            # CREATE PROFILE shown; in a game, those whose screens are
            # ui.map's: the name's keyboard, the colours' pictures, and those
            # that are the main menu's: the profiles: SETTINGS_ROW_WHEN)
            (SECTION, "PLAYER"),
            ("NAME ›", None, f"{PE}/name_edit/profile_name_screen",
             "The name the other players see, kept in your player profile.", None, "name",
             "player profile change name"),
            ("COLOR ›", None, f"{PE}/color_edit/color_select_screen",
             "Your armor's color in free-for-all multiplayer games, kept in your player profile.", None, "color"),
            CREATE_PROFILE,
            # (the changes kept first, and on its way back the profile
            # chosen edited: menu_functions.c's settings_profiles)
            ("MANAGE PROFILES ›", None, PROFILE_MANAGER,
             "Switch to another player profile, make a new one or delete one. Your changes so far are kept.", None,
             "profiles", "port settings profiles"),
            # (display.menu_language: the PC menus' text, read as the menus load: menu_tags.c)
            ("MENU LANGUAGE", "display.menu_language", MENU_LANGUAGES,
             "The language of the menus' text: your Custom Edition's, from its loc.map, or English. The port's "
             "own words are English.|Shows after a restart.", None),
            # (game.language: the language the game asks the Xbox for, its data deciding what is translated;
            # GOAT H1's menus' alone: SETTINGS_ROW_WHEN)
            ("GAME LANGUAGE", "game.language", GAME_LANGUAGES,
             "The language the game asks for. The game's data decides what is translated.", None, "game_language"),
            # (input.keyboard_layout: the on-screen keyboard's letters, keyboard_core.c's layouts)
            ("ON-SCREEN KEYBOARD", "input.keyboard_layout", KEYBOARD_LAYOUTS,
             "The letters of the on-screen keyboard that names and chat are typed with. Auto follows your system's "
             "language.|Where a text can't take a letter with a mark (the chat), it types the plain letter.", None),
            # (game.map_cache_megabytes: 0 keeps every stock map unpacked, 730
            # the Xbox's room, the least it takes; another number shows the
            # nearer: port/linux/src/map_cache.c, port/linux/game/map_cache_prefill.c)
            (SECTION, "STORAGE"),
            ("MAP STORAGE", "game.map_cache_megabytes", MAP_STORAGE, MAP_STORAGE_HELP, None),
            # (game.custom_edition: Custom Edition's maps in custom_maps; GOAT H1's menus' alone:
            # SETTINGS_ROW_WHEN)
            ("CUSTOM EDITION MAPS", "game.custom_edition", ON_OFF,
             "Loads Halo Custom Edition maps from the custom_maps folder, checked as the game's own are. The map "
             "lists show them as Custom Singleplayer and Custom Multiplayer. From the next start.|Off refuses them.", None),
            # (the caches cleared at the next start: their size its value,
            # menu_functions.c's clear_caches_show; port/linux/src/game_caches.c)
            ("CLEAR CACHES", None, None,
             "Deletes what the game keeps only to start and load faster: the unpacked maps, their prepared "
             "draws, the menus' pictures, the ambient occlusion's volumes and the GPU's pipelines, made again "
             "as you play.|Select it twice: the first asks, the second clears.",
             None, "clear_caches", "port settings clear caches"),
            # (port/linux/src/report.c: saved at the next frame, and a GitHub
            # issue opened in the browser, filled in; the game sends nothing)
            (SECTION, "HELP"),
            ("REPORT A PROBLEM", None, None,
             "Saves a report (the log, your settings and GPU, the frame rate and a screenshot) and opens a "
             "GitHub issue filled in with it: say what happened, drag in the report's file, submit. F8 does the "
             "same in a game, its screenshot that moment.", None, "report", "port settings report"),
            # (port/linux/src/safe_graphics.c: after a lost graphics device, one
            # safe session and the KEEP SAFE / RESTORE question)
            ("SAFE GRAPHICS", "display.safe_graphics_offer", [("ASK", "ask"), ("OFF", "off")],
             "After a graphics driver crash, the next session plays windowed at native "
             "resolution, with HDR, upscaling and anti-aliasing off at 60 FPS; the start after it asks whether to "
             "keep them.|Off never changes your graphics.", "computer"),
            # (game.console_log: what the console shows of the log; GOAT H1's menus' alone: SETTINGS_ROW_WHEN)
            ("CONSOLE LOG", "game.console_log", [("IMPORTANT", "important"), ("ALL", "all"), ("NONE", "none")],
             "What the game's console shows on screen of what it logs. Important: bans, refused commands and the "
             "errors that stop the game. All: every line. None: only the errors that stop the game.|debug.txt has "
             "every line.", None),
            (SECTION, "ABOUT"),
            ("GOAT H1", None, None,
             "Halo: Combat Evolved, the Xbox game, on this computer, played from your own copy of its maps. GOAT H1 "
             "is a free fan project.", None, "about"),
            # (with the GOAT menus, in its place: a press copies this build's and
            # the computer's details, menu_functions.c's about_press)
            ("GOAT H1", None, None,
             "Halo: Combat Evolved, the Xbox game, on this computer, played from your own copy of its maps. GOAT H1 "
             "is a free fan project.|Select it to copy this build's and your computer's details in one line, to paste "
             "into a problem report.", None, "about_copy", "port settings about"),
            # (port/linux/src/licenses_page.c: this build's)
            ("LICENSES ›", None, LICENSES,
             "GOAT H1's license and those of the software and fonts this build carries, each to read in full.",
             None, "licenses"),
        ],
    },
    # (port/linux/game/mods.c: this machine's, every profile's; MANAGE MODS
    # is the main menu's, hidden in a game: SETTINGS_ROW_WHEN)
    "mods_settings": {
        "screen": "mods_settings_screen", "tab": "MODS",
        "about": "Texture, sound, text and model packs from the mods folder.",
        "rows": [
            (SECTION, "MODS"),
            ("MANAGE MODS ›", None, f"{MODS}/mods_screen",
             "Texture, sound, text and model packs from the mods folder: turn each on or off, and choose which "
             "plays over which. They are this computer's, for every profile.", None, "mods"),
            ("MODS FOLDER", None, None,
             "Each mod is a folder in the mods folder, beside the maps folder, with its mod.toml and its tags. "
             "Mods are turned on and off from the main menu's Settings, not in a game.", None, "mods_folder"),
            # (its screen, screens/game_data.xml: each source, its state, ADD
            # and OPEN FOLDER, the copies run in the game; the main menu's,
            # hidden in a game: SETTINGS_ROW_WHEN)
            (SECTION, "GAME MAPS"),
            ("GAME DATA ›", None, GAME_DATA,
             "Where your maps come from: your Xbox disc image, which the game needs, Custom Edition's installer "
             "(halocesetup_en_1.00.exe) and MCC's packages. Add maps, repair them or open their folders, with no "
             "restart.", "computer", "game_data"),
            # (Online's MAP SHARING has no room for it: MCC_PACKAGES)
            (SECTION, "MASTER CHIEF COLLECTION"),
            ("MCC PACKAGES ›", None, _page_screen(*MCC_PACKAGES),
             "The Master Chief Collection's maps: finding them, their campaign missions and collections, and "
             "the copies downloaded from hosts.", None),
            # (NVIDIA DLSS's add-on, once it is installed (port/linux/src/
            # dlss_addon.c, downloaded from Frame Rate & Sync's Upscaler): its
            # screen, screens/dlss_addon.xml, which removes it:
            # SETTINGS_ROW_WHEN)
            (SECTION, "ADD-ONS"),
            ("NVIDIA DLSS ADD-ON ›", None, DLSS_ADDON,
             "NVIDIA DLSS, installed from its own download under NVIDIA's license, in your own folder. Open it to "
             "see whether it runs, or to remove it.", "desktop", "dlss_addon"),
        ],
    },
    # ---- the pages the rows open
    ADVANCED[0]: {
        "screen": ADVANCED[1], "title": "ADVANCED GRAPHICS",
        "rows": [
            # (the image's rows under the page's title, with no section of
            # their own: GAME's ANIMATIONS took its line)
            # (display.resolution_scaling and display.supersampling as one
            # row: menu_functions.c's render_resolution_text; Full's factors,
            # with any anti-aliasing, drawn at their resolution:
            # d3d8_device.c's screen_mode_choose; not iOS's)
            ("RENDER RESOLUTION", "display.render_resolution", RENDER_RESOLUTIONS,
             "Full draws at your screen's resolution. Below 100% draws fewer pixels, scaled up sharply: a "
             "steadier frame rate. Above 100% draws more, scaled down: smoother, for over twice the work at 150%. "
             "Xbox draws 640x480.",
             "computer"),
            # (Metal with MetalFX: its own row in the same place, AUTO first,
            # display.render_scale's 0, the Mac's default: 67% while MetalFX
            # upscales, else Full; menu_functions.c's render_resolution_text)
            ("RENDER RESOLUTION", "display.render_resolution", [("AUTO", "0")] + RENDER_RESOLUTIONS,
             "Auto draws 67% while Apple MetalFX upscales, and Full without it. Full draws at your screen's "
             "resolution. Below 100% draws fewer pixels, scaled up: a steadier frame rate. Above 100% draws more, "
             "scaled down. Xbox draws 640x480. The HUD and menus are always sharp.",
             "computer", "render_resolution_metalfx"),
            # (Vulkan with NVIDIA DLSS: its own row in the same place, AUTO
            # first and NVIDIA's modes named: RENDER_RESOLUTIONS_DLSS)
            ("RENDER RESOLUTION", "display.render_resolution", RENDER_RESOLUTIONS_DLSS,
             "Auto: with DLSS and ray-traced lighting, NVIDIA's pick for your screen (Quality to 1440p, "
             "Performance to 4K), else Full. Full draws at your screen's resolution. Xbox draws 640x480.",
             "computer", "render_resolution_dlss"),
            # (the best choice marked: a computer's SMAA; MSAA 2x on the
            # phones and in the headset, a row of its own in the same place:
            # SETTINGS_ROW_WHEN; ANTI_ALIASING_HELP)
            ("ANTI-ALIASING", "display.anti_aliasing",
             [("OFF", "off"), ("FXAA", "fxaa"), ("SMAA (BEST)", "smaa"), ("MSAA 2X", "msaa2x"), ("MSAA 4X", "msaa4x")],
             ANTI_ALIASING_HELP, "desktop"),
            ("ANTI-ALIASING", "display.anti_aliasing",
             [("OFF", "off"), ("FXAA", "fxaa"), ("SMAA", "smaa"), ("MSAA 2X (BEST)", "msaa2x"), ("MSAA 4X", "msaa4x")],
             ANTI_ALIASING_HELP, "desktop", "anti_aliasing_msaa"),
            # (Android's Vulkan draws SMAA, but no supersampling)
            ("ANTI-ALIASING", "display.anti_aliasing",
             [("OFF", "off"), ("FXAA", "fxaa"), ("SMAA", "smaa"), ("MSAA 2X (BEST)", "msaa2x"), ("MSAA 4X", "msaa4x")],
             ANTI_ALIASING_HELP, "android", "anti_aliasing_android"),
            # (display.gpu: port/linux/game/menu_tags.c adds the devices the
            # renderer found as it started, each set by its name, or its index
            # beside an identical card; dimmed where the game has no choice:
            # SETTINGS_ROW_ENABLED)
            (f"GPU {RESTART}", "display.gpu", [("AUTO", "auto")],
             "The graphics card that draws the game, from the next start. Auto prefers a separate graphics card "
             "over built-in graphics.|Not on Mac or in VR.", "computer"),
            ("TEXTURE FILTERING", "display.anisotropic_filtering",
             [("OFF", "0"), ("2X", "2"), ("4X", "4"), ("8X", "8"), ("16X", "16")],
             "Keeps floors and walls sharp into the distance, at a small cost. Off looks as the Xbox did: surfaces "
             "blur a few steps away.", None),
            # (port/linux/src/hd_effects.c: the stock effects redrawn from the
            # player's own maps, once; beside the textures' filtering)
            ("HD EFFECTS", "display.hd_effects", ON_OFF,
             "Draws the Assault Rifle's muzzle flash and the blood sharper, redrawn from your own maps. Off draws the game's "
             "own.", None),
            # (display.alpha_coverage: a cut-out texture's smaller versions keep their density, made as it is
            # read; GOAT H1's menus' alone: SETTINGS_ROW_WHEN)
            ("FOLIAGE SMOOTHING", "display.alpha_coverage", ON_OFF,
             "Distant fences, grates and leaves keep their density instead of thinning out and shimmering.|Off draws "
             "them as the Xbox did.", None),
            ("MODEL DETAIL", "display.model_detail",
             [("AUTO", "auto"), ("XBOX", "stock"), ("FULL", "native"), ("HIGHEST", "highest")],
             "How detailed characters and vehicles stay in the distance. Xbox simplifies them as on a TV; Full keeps "
             "their detail for your screen; Highest always draws the most. Auto is Full.", None),
            ("SMOOTH MOTION", "display.interpolation", ON_OFF,
             "Draws movement smoothly between the game's 30 updates a second, so that it looks fluid at any frame "
             "rate. Off shows each update as it is.", None),
            # (display.prepare_shaders: a map's shaders and pipelines made as it loads; GOAT H1's menus' alone:
            # SETTINGS_ROW_WHEN)
            ("PREPARE SHADERS", "display.prepare_shaders", ON_OFF,
             "Makes a map's shaders while it loads, so that none is made in play and the game never stops to make "
             "one.|Off makes each the first time it is drawn, which that frame waits for.", None),
            (SECTION, "LIGHTING"),
            # (here, not on Video's tab: Refresh Rate took its row there)
            ("SHADOW QUALITY", "display.shadow_resolution",
             [("XBOX", "128"), ("MEDIUM", "256"), ("HIGH", "512"), ("ULTRA", "1024")],
             "How sharp the shadows of characters, vehicles and weapons are. Xbox is the original's soft, blocky "
             "shadow; each step up is crisper, and costs a little more of the graphics card.", None),
            # (display.contact_shadows: where the renderer draws it, Vulkan's,
            # not in the headset: SETTINGS_ROW_WHEN, settings_condition_term's
            # contact_drawn)
            ("CONTACT SHADOWS", "display.contact_shadows", ON_OFF,
             "Adds fine shadows where characters and vehicles touch the ground and walls. Does nothing where "
             "Ray Traced Shadows are on, which already trace them.", "desktop android"),
            ("SMOOTH LIGHTING", "display.per_pixel_lighting", ON_OFF,
             "Lights characters and weapons smoothly, without the flat facets of the Xbox's lighting, at a small "
             "cost.", None),
            # (display.smooth_lightmaps: GOAT H1's menus' alone: SETTINGS_ROW_WHEN)
            ("SMOOTH LIGHTMAPS", "display.smooth_lightmaps", ON_OFF,
             "Filters the level's baked lighting smoothly, so that its coarse texels don't show as stair steps on "
             "walls and floors at high resolutions.|Off filters it as the Xbox did.", None),
            ("DYNAMIC LIGHTS", "display.dynamic_lights", [("CLASSIC", "classic"), ("ENHANCED", "enhanced")],
             "Enhanced: plasma bolts, muzzle flashes and blasts light their surroundings smoothly, with a glow. "
             "Classic lights them as the Xbox did.|Classic for everyone in a Pro 2v2 game; yours again after it.",
             "desktop android"),
            ("AMBIENT OCCLUSION", "display.ambient_occlusion",
             [("OFF", "off"), ("WORLD", "world"), ("RAY TRACED", "ray_traced")],
             "World: soft shade where characters, vehicles and scenery meet the level and each other, from the "
             "level's shape; the levels keep their own lighting. Ray Traced: the shade of characters and vehicles "
             "traced by the graphics card, where it can (else World).|" + RT_LIGHTING_SUPERSEDES, "desktop android"),
            ("SHIELD GLOW", "display.shield_glow", ON_OFF,
             "Shields light their surroundings as they flare, in the shield's own color. Online: the host's "
             "choice.|Off in Pro 2v2 games, for everyone.", None),
            ("GLOW INTENSITY", "display.shield_glow_intensity", [("DEFAULT", "default"), ("LIGHT SHOW", "light_show")],
             "Light Show: the shields' glow reaches three times as far, and is brighter. Online: the host's choice."
             "|Default in Pro 2v2 games, for everyone.", None),
        ],
    },
    BRIGHTNESS_PAGE[0]: {
        "screen": BRIGHTNESS_PAGE[1], "title": "BRIGHTNESS",
        "rows": [
            (SECTION, "PICTURE"),
            # (not the VR build's: SETTINGS_ROW_WHEN)
            ("GAMMA", "display.gamma", GAMMA,
             "How bright the picture is, the HUD and menus too, as Halo PC's gamma. Higher brightens the dark "
             "parts; lower darkens them. 1.0 shows the game as it is drawn. With HDR on an HDR display, Paper "
             "White sets the brightness instead.|Click the number (or press A) to type any from 0.5 to 2.0.",
             None),
            # (display.output_depth, #1152: a computer's, not the VR build's,
            # dimmed while the frame is drawn in HDR: SETTINGS_ROW_WHEN,
            # SETTINGS_ROW_ENABLED)
            ("COLOR DEPTH", "display.output_depth", [("AUTO", "auto"), ("8-BIT", "8"), ("10-BIT", "10")],
             "10-Bit draws finer shades, so fog and skies show no bands: a 10-bit display shows them all, others "
             "a fine grain. 8-Bit draws as before, lighter on the graphics card. Auto picks for you: 10-Bit, or "
             "8-Bit with battery saver.|HDR has its own depth: this applies with HDR off.",
             "computer"),
            # (display.soft_particles: shown where the renderer draws it,
            # not in the headset, whose eyes draw them soft already:
            # SETTINGS_ROW_WHEN; Advanced
            # Graphics and Video have no room)
            ("SOFT PARTICLES", "display.soft_particles", ON_OFF,
             "Smoke, dust, steam and weather fade softly where they meet walls and floors, at a small cost. Off "
             "draws them as the Xbox did: a hard line where they cut in.", "desktop"),
            (SECTION, "HDR"),
            ("HDR", "display.hdr", [("AUTO", "auto"), ("ON", "on"), ("OFF", "off")],
             "Brighter highlights on an HDR display. Auto turns it on while the display shows HDR; a display "
             "without HDR shows the game as it was.", "hdr"),
            ("HDR MODE", "display.hdr_mode", [("FAITHFUL", "faithful"), ("PUNCHY", "punchy")],
             "Faithful keeps the picture and brightens its highlights. Punchy lifts the whole scene, as a remaster "
             "would.|The pictures are approximate: SDR cannot show HDR.", "hdr"),
            ("PAPER WHITE", "display.hdr_paper_white_nits", PAPER_WHITES,
             "With HDR, how bright white surfaces and the HUD are, in nits. System matches your system's SDR "
             "brightness. Raise it in a bright room.", "hdr"),
            ("UI BRIGHTNESS", "display.hdr_ui_nits", UI_WHITES,
             "With HDR, how bright the HUD and the menus are, in nits, apart from the picture. Paper White keeps "
             "them where paper white is. The HUD's glows stay as far above it.", "hdr"),
            ("SDR CURVE", "display.hdr_sdr_curve", [("AUTO", "auto"), ("SRGB", "srgb"), ("2.2", "2.2")],
             "With HDR, how dark the darkest shadows are: the curve an SDR display shows them by. 2.2 is most PC "
             "monitors' and TVs', darker; sRGB is a Mac's. Auto picks sRGB on a Mac, 2.2 elsewhere.", "hdr"),
            ("PEAK BRIGHTNESS", "display.hdr_peak_nits", PEAKS,
             "With HDR, the brightest your display shows, in nits, for a display that reports a wrong peak. "
             "System uses the one it reports. Only the highlights change.", "hdr"),
            ("HIGHLIGHT COLORS", "display.hdr_gamut", [("SRGB", "srgb"), ("EXPANDED", "expanded")],
             "With HDR, Expanded lets the brightest colors, like plasma and needler shards, grow more vivid than "
             "sRGB, keeping their hue. sRGB keeps the picture as it is.", "hdr"),
            ("HIGHLIGHT BOOST", "display.hdr_highlight_boost",
             [("OFF", "0"), ("LOW", "1"), ("MEDIUM", "2"), ("HIGH", "3"), ("MAX", "4")],
             "With HDR, brighter lights of the game's own: the sun's flares, glows, glowing particles, vehicle "
             "lights and panels. Off keeps the picture as it is. The HUD and menus stay as they are.", "hdr"),
            (SECTION, "DISPLAY"),
            # (the display's peak and SDR white as the system reports them:
            # menu_functions.c's hdr_display_show)
            ("DISPLAY PEAK", None, None,
             "The brightest the display shows, and its SDR white, as the system reports them.", "hdr",
             "hdr_display"),
            # (OpenCE's HDR DISPLAY row is left out: HDR output is display.hdr's
            # own, port/linux/README.md; its OVERSHIELD row is First Person's)
        ],
    },
    FRAME_RATE[0]: {
        "screen": FRAME_RATE[1], "title": "FRAME RATE & SYNC",
        "rows": [
            # (port/linux/game/menu_tags.c adds the connected displays by
            # name, and display.monitor's while it names one not connected)
            ("DISPLAY", "display.monitor", [("MAIN DISPLAY", "main")],
             "Which display the game opens on, centred. Main display is the system's own main one. A display "
             "unplugged stays chosen; until it is back, the game opens on the main one.", "computer"),
            ("VSYNC", "display.vsync", ON_OFF,
             "Shows each frame at a refresh of the display: even motion that never tears. With Low Latency it adds "
             "almost no input lag. It is on in the Steam Deck's Game Mode.", None),
            # (display.vrr: sdl_platform.c's platform_vrr; on every build, its
            # AUTO and its words what the system says, dimmed on the Mac:
            # menu_tags.c's spinner_split, SETTINGS_ROW_ENABLED and
            # menu_functions.c's vrr_panel, which has the words shown)
            ("VARIABLE REFRESH", "display.vrr", [("AUTO", "auto"), ("ON", "on"), ("OFF", "off")],
             "For a G-SYNC or FreeSync display: VSync on and the frame rate held just under the refresh rate, so "
             "each frame shows as soon as it is ready, without tearing. Auto turns it on where the system says VRR "
             "is on.",
             "desktop"),
            # (dimmed while VRR is not on: SETTINGS_ROW_ENABLED)
            ("VRR FRAME CAP", "display.vrr_cap_margin", [(str(n), str(n)) for n in range(1, 11)],
             "Frames a second kept under the refresh rate, so the game stays in the screen's VRR range and never "
             "falls back to VSync. Lower is closer to the most frames; higher is safer on a screen with a narrow "
             "range.|Used while Variable Refresh is on.",
             "desktop"),
            # (shown while VSync shows OFF: SETTINGS_ROW_WHEN)
            ("MAX FPS", "display.max_fps", FRAME_RATE_LIMITS,
             "The most frames drawn a second with VSync off. Auto is twice the display's refresh rate. More feels "
             "smoother and uses more power; Unlimited draws as fast as it can.|Click the number (or press A) to type 10 "
             "to 1000.", "desktop"),
            # (display.menu_max_fps: sdl_platform.c's frame_interval_ns, while
            # the main menu's map is up; with VSync on too)
            ("MENU MAX FPS", "display.menu_max_fps", MENU_FRAME_RATE_LIMITS,
             "The most frames drawn a second in the main menu and the lobby, so the graphics card rests there "
             "instead of drawing hundreds. Refresh is the display's refresh rate; Off keeps Max FPS. Games are not "
             "changed.", "desktop"),
            ("LOW LATENCY", "display.low_latency", [("AUTO", "auto"), ("ON", "on"), ("OFF", "off")],
             "With VSync on, starts each frame just in time for the refresh it is shown at, so a press reaches the "
             "screen sooner. Off starts each frame as soon as the one before is waiting. Auto is on.", None),
            # (the performance overlay and the developers' timings: their own
            # page, PERFORMANCE_TOOLS, with the benchmark)
            ("PERFORMANCE TOOLS ›", None, _page_screen(*PERFORMANCE_TOOLS),
             "The performance overlay, the benchmark, and timings and logs of where each frame's time goes, for "
             "finding what slows the game down.", None),
            # (display.temporal_aa: shown where the renderer has a technique,
            # Vulkan's AMD FSR, and NVIDIA DLSS where its module and an NVIDIA
            # GPU are, and Metal's MetalFX (a row of its own each in the same
            # place: SETTINGS_ROW_WHEN). Advanced Graphics, beside Render
            # Resolution, has no room)
            (SECTION, "UPSCALING"),
            ("UPSCALER", "display.temporal_aa", [("OFF", "off"), ("AMD FSR", "fsr")],
             "AMD FSR builds each frame from the frames before it: smooth edges, and a sharp picture at a Render "
             "Resolution below 100% for more frames. While it is on, it replaces Anti-Aliasing.", "desktop android"),
            ("UPSCALER", "display.temporal_aa", [("OFF", "off"), ("AMD FSR", "fsr"), ("NVIDIA DLSS", "dlss")],
             "AMD FSR and NVIDIA DLSS build each frame from the frames before it: smooth edges, and a sharp picture "
             "at a Render Resolution below 100% for more frames (DLSS at 100% is DLAA). While one is on, it replaces "
             "Anti-Aliasing.", "desktop", "temporal_aa_dlss"),
            ("UPSCALER", "display.temporal_aa", [("OFF", "off"), ("APPLE METALFX", "metalfx")],
             "Apple MetalFX builds each frame from the frames before it: smooth edges, and a sharp picture at a "
             "Render Resolution below 100% for more frames. While it is on, it replaces Anti-Aliasing.", "desktop",
             "temporal_aa_metalfx"),
            # (on an NVIDIA GPU with Vulkan while NVIDIA DLSS's add-on is not
            # installed (port/linux/src/dlss_addon.c): its choice opens
            # screens/dlss_addon.xml, NVIDIA's license and the download, as
            # it is selected (menu_functions.c's dlss_addon_segment); its own
            # row in the same place: SETTINGS_ROW_WHEN)
            ("UPSCALER", "display.temporal_aa",
             [("OFF", "off"), ("AMD FSR", "fsr"), ("GET DLSS", "dlss")],
             "AMD FSR builds each frame from the frames before it: smooth edges, and a sharp picture at a Render "
             "Resolution below 100%. Get DLSS is NVIDIA DLSS, NVIDIA's own download (about 30 MB): select it to "
             "read its license and install it, for the next start.", "desktop", "temporal_aa_dlss_get"),
            # (display.temporal_aa_sharpness: FSR's RCAS, after FSR's and
            # MetalFX's upscale; where either is, as the Upscaler rows:
            # SETTINGS_ROW_WHEN; DLSS sharpens its own)
            ("SHARPNESS", "display.temporal_aa_sharpness", UPSCALER_SHARPNESS,
             "How much AMD FSR or Apple MetalFX sharpens its picture, which offsets the softness of a Render "
             "Resolution below 100%. Higher is crisper; too high outlines edges. Off adds no sharpening.",
             "desktop android"),
            # (display.frame_generation: where NVIDIA DLSS Frame Generation can
            # run, an RTX 40 or later with the DLSS add-on: SETTINGS_ROW_WHEN,
            # settings_condition_term's frame_generation_dlss)
            ("FRAME GENERATION", "display.frame_generation", [("OFF", "off"), ("NVIDIA DLSS", "dlss")],
             "NVIDIA DLSS Frame Generation draws a frame between each two the game draws, for up to twice the "
             "frames on screen. Input stays at the game's own frame rate, plus about half a frame. Needs an "
             "Upscaler on; best at 60 frames a second or more.", "desktop"),
            # (display.dynamic_resolution: d3d8_device.c's
            # dynamic_resolution_update, port/linux/src/dynamic_resolution.h)
            ("DYNAMIC RESOLUTION", "display.dynamic_resolution", ON_OFF,
             "Lowers the Render Resolution for a moment when the graphics card cannot keep up with the display, "
             "down to 50%, instead of dropping frames, and raises it again as it can. Best with an Upscaler.",
             "desktop"),
            (SECTION, "RAY TRACING"),
            # (display.shadows: where the graphics card has ray queries alone,
            # SETTINGS_ROW_WHEN; Advanced Graphics and Brightness
            # have no room: the processor's shadows' work taken off it)
            ("RAY TRACED SHADOWS", "display.shadows", [("OFF", "classic"), ("ON", "ray_traced")],
             "The shadows of characters and vehicles traced by the graphics card from their own shapes, soft at "
             "the edges, in the same place and darkness as the game's, which frees the processor's shadow work. Off "
             "draws them as the Xbox did.|" + RT_LIGHTING_SUPERSEDES,
             "desktop android"),
            # (port/linux/src/bink_movie.c; the help says where the movies go:
            # MOVIES_HELP. Here, not on Video's list, which EXPERIMENTAL took
            # the room of)
            ("STARTUP MOVIES", "display.movies", ON_OFF, MOVIES_HELP, None),
        ],
    },
    EXPERIMENTAL[0]: {
        "screen": EXPERIMENTAL[1], "title": "EXPERIMENTAL",
        "rows": [
            (SECTION, "STILL IN PROGRESS"),
            # (display.ray_traced_lighting: the light-transport pass, off by
            # default; where the graphics card has ray queries alone,
            # SETTINGS_ROW_WHEN: port/linux/game/lt_lights.h)
            ("RAY-TRACED LIGHTING", "display.ray_traced_lighting", ON_OFF,
             "Experimental: lighting traced from the level's own lights, the flashlight and the sun. Still in "
             "progress: expect visual bugs and a lower frame rate.",
             "desktop android"),
        ],
    },
    PERFORMANCE_TOOLS[0]: {
        "screen": PERFORMANCE_TOOLS[1], "title": "PERFORMANCE TOOLS",
        "rows": [
            # (main.c's main_framerate_render, as the console's
            # display_framerate draws it, and port/linux/game/perf_overlay.c)
            ("PERFORMANCE OVERLAY", "display.perf_overlay",
             [("OFF", "off"), ("SIMPLE", "simple"), ("DETAILED", "detailed")],
             "Shows how the game runs, at the bottom right. Simple is the frame rate, green at 30 or more. Detailed adds "
             "the frame time, the 1% low (the rate of the slowest 1% of 10 seconds' frames) and the milliseconds "
             "spent on the GPU, render thread and game.",
             None),
            # (display.perf_overlay_corner: perf_overlay.c's
            # perf_overlay_place_corner)
            ("OVERLAY CORNER", "display.perf_overlay_corner",
             [("BOTTOM RIGHT", "bottom_right"), ("BOTTOM LEFT", "bottom_left"), ("TOP RIGHT", "top_right"),
              ("TOP LEFT", "top_left")],
             "The corner the performance overlay sits in: the frame rate in the corner, the Detailed times "
             "beside it. Bottom right is where the console drew it.",
             None),
            # (debug.timings: profile.c's sections, perf_overlay.c's lines,
            # the Vulkan passes' owners)
            ("DEVELOPER TIMINGS", "debug.timings", ON_OFF,
             "Times the game's own work (AI, objects, effects, scripts...) and, with Vulkan, each graphics "
             "setting's passes on the GPU, shown in the Detailed overlay with counts of objects and effects. Off "
             "times nothing.", None),
            # (debug.demo_perf_log: report.c's log beside each demo, told by
            # demo.c's listener)
            ("DEMO FRAME TIMES", "debug.demo_perf_log", ON_OFF,
             "Saves a log of each frame's times beside every demo recorded, lined up with the demo's ticks, so a "
             "hitch seen in play can be found in the demo. The demo itself is unchanged.", None),
            # (port/linux/game/benchmark.c: from the main menu only, its match
            # taking the place of the game: SETTINGS_ROW_WHEN; its results
            # the new menus' screens/benchmark.xml. Its own section here, as
            # Frame Rate & Sync has no room for its map, bots and player)
            (SECTION, "BENCHMARK"),
            ("BENCHMARK PACING", "display.benchmark_pacing", [("UNCAPPED", "uncapped"), ("YOUR SETTINGS", "settings")],
             "What the benchmark measures. Uncapped turns VSync, Variable Refresh and the frame cap off for the run: "
             "what your computer can draw. Your Settings keeps them: what you see as you play.", None),
            # (display.benchmark_map: port/linux/game/menu_tags.c adds the
            # stock multiplayer maps in the maps folder after Blood Gulch,
            # benchmark.c's benchmark_map_choices; the bots at most the map's
            # most, benchmark.c's benchmark_maps)
            ("BENCHMARK MAP", "display.benchmark_map", [("BLOOD GULCH", "bloodgulch")],
             "The map the benchmark plays, of the multiplayer maps you have. Compare results only from the same map, "
             "bots and player: the results name all three.", None),
            ("BENCHMARK BOTS", "display.benchmark_bots", BENCHMARK_BOTS,
             "How many bots fight in the benchmark's match. A map takes only as many as suit it: 40 on the big "
             "maps, 16 on Hang 'Em High, 8 on Longest. The results say how many played.", None),
            ("BENCHMARK PLAYER", "display.benchmark_player", [("BOT", "bot"), ("SCRIPTED", "scripted")],
             "Who plays the view measured. Bot plays as the other bots do, the same match every run. Scripted is "
             "the walker of earlier results, to compare with them; it differs a little from run to run.", None),
            ("RUN BENCHMARK", None, None,
             "Plays a fixed minute of the Benchmark Map with its bots, then shows the average frame rate, the 1% low, "
             "the frame times, the GPU and CPU time and your settings, and saves them in the benchmarks "
             "folder.|From the main menu only.", None, "benchmark", "port settings benchmark"),
            # (benchmark.c's stress test: Halo's second half, hosted for
            # co-op, its enemies multiplied; at the Benchmark Pacing above,
            # its results the benchmark's screen)
            ("STRESS TEST", None, None,
             "Plays 90 seconds of Halo's second half, where dropships keep landing, with four times the enemies, "
             "then shows the same results as the benchmark. Needs the campaign's maps.|From the main menu only.",
             None, "stress_test", "port settings stress test"),
        ],
    },
    FIRST_PERSON[0]: {
        "screen": FIRST_PERSON[1], "title": "FIRST PERSON",
        "rows": [
            (SECTION, "VIEW"),
            ("VEHICLE FIELD OF VIEW", "display.vehicle_fov", VEHICLE_FIELDS_OF_VIEW,
             "How wide you see from a vehicle's third-person seats (driver, gunner), in degrees across a 16:9 "
             "screen. Passenger seats use your Field of View. Default keeps the game's view; Match uses your Field "
             "of View. Above 150 needs Panini Projection.|Click the number (or press A) to type "
             "any from 20 to 160.", None),
            # (display.scale_scoped_fov: view_fov.c, port/linux/include/zoom_fov.h)
            ("SCOPED FIELD OF VIEW", "display.scale_scoped_fov", [("XBOX", "false"), ("SCALED", "true")],
             "How far a scope zooms at your Field of View. Xbox zooms to the same view whatever yours is, as the "
             "Xbox did. Scaled zooms your own view by the same magnification, so a wider view stays wider zoomed.",
             None),
            # (display.panini, port/linux/game/panini.c, and its vertical
            # compression; none in the VR build: SETTINGS_ROW_WHEN)
            ("PANINI PROJECTION", "display.panini", PANINI_STRENGTHS,
             "Stops a wide field of view from stretching what is at the sides; you still see as far, and the "
             "middle is drawn larger. 1 keeps their shapes true. The HUD stays flat. Fields of view up to 160 "
             "need it.|Click the number (or press A) to type 0 to 1.", None),
            ("PANINI VERTICAL", "display.panini_vertical", PANINI_VERTICAL,
             "With Panini Projection on: straightens floors and ceilings above and below the middle, and "
             "stretches the sides taller. 0 keeps their shapes true.|Click the number (or press A) to type 0 to 1.",
             None),
            # (port/linux/game/far_clip.c: the far clip plane, drawing alone)
            ("DRAW DISTANCE", "display.draw_distance", DRAW_DISTANCES,
             "How far the world is drawn (the far clip), in world units of about 3 meters. Default is the game's "
             "1024, which the stock maps fit in; farther shows more of a large custom map.|Click the number (or "
             "press A) to type any from 1024 to 10000.", None),
            ("LOWERED RETICLE", "display.lowered_reticle", ON_OFF,
             "Puts the reticle below the middle of the screen, as Halo 2 and 3 do. Your view tilts up a little, so "
             "shots still go where the reticle points. Zooming centers it.", None),
            ("RETICLE LOWERED BY", "display.lowered_reticle_amount", LOWERED_RETICLE_AMOUNTS,
             "How far below the middle the lowered reticle sits, in percent of the screen's height. 10 is about "
             "Halo 2's and 3's.|Click the number (or press A) to type any from 0 to 30.", None),
            ("HEADSHOT INDICATOR", "display.headshot_indicator", ON_OFF,
             "A red dot in the pistol's and the sniper rifle's reticle when the shot would hit the head, as "
             "later Halo games show it. Only the stock weapons on the stock maps, with the High-Res HUD on (Interface "
             "› HUD).|Aiming is not changed: the dot only shows what the shot already does. Only your screen "
             "changes. In network games, only where the host allows it.", None),
            # (the host's rule for its games: network_standard.c's
            # network_standard_headshot_indicator_allowed, as hit sounds')
            ("ALLOW HEADSHOT DOT", "network.allow_headshot_indicator", YES_NO,
             "In the games you host, whether the players may see their headshot indicator. Off unless you turn "
             "it on. Players in a Legacy game never see it.", None),
            ("PASSENGER VIEW", "display.passenger_third_person", [("BEHIND", "true"), ("SEAT", "false")],
             "Riding in a Warthog or a Scorpion in the campaign and co-op: the view from behind the vehicle, or "
             "from your seat. Behind, the weapon cannot zoom.", None),
            ("WEAPON & BODY ›", None, _page_screen(*WEAPON_BODY),
             "Your weapon and hands: whether they are drawn, their field of view and their place. Your legs, and "
             "your shield's flare on your arms, its color and an overshield's.", None),
        ],
    },
    WEAPON_POSITION[0]: {
        "screen": WEAPON_POSITION[1], "title": "WEAPON POSITION",
        "rows": [
            (SECTION, "ALL WEAPONS"),
            ("HORIZONTAL", "display.viewmodel_offset_x", VIEWMODEL_OFFSETS,
             "Moves your weapon and hands right, or left below 0, in centimeters, for every weapon, the same at "
             "any weapon field of view. 0 keeps them where the game puts them. In a game, Settings from the pause menu sets the held weapon's alone.|Click "
             "the number (or press A) to type any from -20 to 20.", None),
            ("VERTICAL", "display.viewmodel_offset_y", VIEWMODEL_OFFSETS,
             "Moves your weapon and hands up, or down below 0, in centimeters. Lower it to see more of the "
             "screen. In a game, Settings from the pause menu also sets the weapon you hold on its own.|Click the number (or press A) to type any from -20 to 20.", None),
            ("DEPTH", "display.viewmodel_offset_z", VIEWMODEL_OFFSETS,
             "Pushes your weapon and hands away from you, or closer below 0, in centimeters. Too close and they "
             "cut off. In a game, Settings from the pause menu also sets the weapon you hold on its own.|Click the number (or press A) to type any from -20 to 20.", None),
            ("PITCH", "display.viewmodel_pitch", VIEWMODEL_ROTATIONS,
             "Tilts your weapon's muzzle up, or down below 0, in degrees, turning it in place. Your shots still "
             "go where the reticle points. In a game, Settings from the pause menu also sets the weapon you hold on its own.|Click the number (or press A) to type any from -15 to "
             "15.", None),
            ("YAW", "display.viewmodel_yaw", VIEWMODEL_ROTATIONS,
             "Turns your weapon's muzzle right, or left below 0, in degrees. Your shots still go where the "
             "reticle points. In a game, Settings from the pause menu also sets the weapon you hold on its own.|Click the number (or press A) to type any from -15 to 15.", None),
            ("ROLL", "display.viewmodel_roll", VIEWMODEL_ROTATIONS,
             "Tilts the top of your weapon right, or left below 0, in degrees. Your shots still go where the "
             "reticle points. In a game, Settings from the pause menu also sets the weapon you hold on its own.|Click the number (or press A) to type any from -15 to 15.", None),
            # (the held weapon's own, added to those above, kept in
            # config.toml by its tag's path; in a game only:
            # menu_functions.c's viewmodel_weapon_rows_show)
            (SECTION, "THIS WEAPON"),
            ("HORIZONTAL", "weapon.x", VIEWMODEL_OFFSETS,
             "Moves the weapon you hold right, or left below 0, in centimeters, added to All Weapons'. Each "
             "weapon keeps its own, a modded map's too.|Click the number (or press A) to type any from -20 to 20.",
             None, "viewmodel_weapon_x"),
            ("VERTICAL", "weapon.y", VIEWMODEL_OFFSETS,
             "Moves the weapon you hold up, or down below 0, in centimeters, added to All Weapons'.|Click the "
             "number (or press A) to type any from -20 to 20.", None, "viewmodel_weapon_y"),
            ("DEPTH", "weapon.z", VIEWMODEL_OFFSETS,
             "Pushes the weapon you hold away, or closer below 0, in centimeters, added to All Weapons'.|Click "
             "the number (or press A) to type any from -20 to 20.", None, "viewmodel_weapon_z"),
            ("PITCH", "weapon.pitch", VIEWMODEL_ROTATIONS,
             "Tilts the muzzle of the weapon you hold up, or down below 0, in degrees, added to All Weapons'."
             "|Click the number (or press A) to type any from -15 to 15.", None, "viewmodel_weapon_pitch"),
            ("YAW", "weapon.yaw", VIEWMODEL_ROTATIONS,
             "Turns the muzzle of the weapon you hold right, or left below 0, in degrees, added to All "
             "Weapons'.|Click the number (or press A) to type any from -15 to 15.", None, "viewmodel_weapon_yaw"),
            ("ROLL", "weapon.roll", VIEWMODEL_ROTATIONS,
             "Tilts the top of the weapon you hold right, or left below 0, in degrees, added to All Weapons'."
             "|Click the number (or press A) to type any from -15 to 15.", None, "viewmodel_weapon_roll"),
            ("RESET THIS WEAPON", None, None,
             "Puts the weapon you hold back to All Weapons' place: its own offsets go back to 0 when you press "
             "OK.", None, "viewmodel_weapon_reset", "port settings weapon reset"),
        ],
    },
    WEAPON_BODY[0]: {
        "screen": WEAPON_BODY[1], "title": "WEAPON & BODY",
        "rows": [
            (SECTION, "WEAPON"),
            ("WEAPON AND HANDS", "display.viewmodel_visible", [("SHOW", "true"), ("HIDE", "false")],
             "Draws your weapon, your hands and what they hold. Hide clears the view; you still fire, reload and "
             "hear them.", None),
            ("WEAPON FIELD OF VIEW", "display.viewmodel_fov", WEAPON_FIELDS_OF_VIEW,
             "How wide your weapon and hands are drawn, in degrees across a 16:9 screen: wider draws them "
             "smaller. Default keeps the weapon's own view.|Click the number (or press A) to type any from 20 to 150.", None),
            ("WEAPON POSITION ›", None, _page_screen(*WEAPON_POSITION),
             "Moves and turns your weapon and hands on the screen, for every weapon and, in a game, for the one "
             "you hold.", None),
            (SECTION, "BODY"),
            ("LEGS", "display.first_person_legs", ON_OFF,
             "Your legs when you look down, moving as you run: your body as the others see it.", None),
            (SECTION, "SHIELDS"),
            ("ARM SHIELDS", "display.viewmodel_shield", ON_OFF,
             "When your shield takes a hit, its flare shows on your first-person arms too, as on your body, "
             "and fades as it does there. A full, untouched shield shows nothing.|An overshield stays lit on "
             "them with Overshield on, below.", None),
            ("SHIELD COLOR", "display.shield_color", [("DEFAULT", "default")] + [(c.upper(), c) for c in SHIELD_COLORS],
             "Your shield's flare in an armor color, whatever your armor. Only you see it. Default keeps its "
             "own.", None),
            ("OVERSHIELD", "display.overshield_effect", ON_OFF,
             "An overshield stays lit for as long as it lasts, in its own color, on your body and, with Arm "
             "Shields, your arms. Off draws it as the original did. Online: the host's choice.|Off in Pro 2v2 "
             "games, for everyone.", None),
            ("OVERSHIELD COLOR", "display.overshield_layer_color", [("LAYERS", "true"), ("RED", "false")],
             "The overshield's color as its layers drain, as your shield meter shows them: green while the green "
             "layer lasts, then red. Red keeps it red throughout.", None),
        ],
    },
    CONTROLLER[0]: {
        "screen": CONTROLLER[1], "title": "CONTROLLER", "profile": True,
        "rows": [
            (SECTION, "LOOK"),
            ("LOOK SENSITIVITY", "profile.look_sensitivity", [(str(step), str(step)) for step in range(1, 11)],
             "How fast the right stick turns the view.", None),
            ("VERTICAL SENSITIVITY", "input.look_vertical_sensitivity", VERTICAL_SENSITIVITIES,
             "How fast the right stick looks up and down, times LOOK SENSITIVITY's. 1X is the game's own, half as "
             "fast as it turns side to side.", None),
            ("INVERT LOOK", "profile.invert_look", YES_NO, "Pushing the right stick up looks down.", None),
            ("GYRO & FLICK STICK ›", None, _page_screen(*GYRO),
             "Aim by turning a controller that has a gyroscope; the right stick's aim style (Classic or "
             "Modern) and turning direction, the right stick as a flick stick, and a DualSense's trigger "
             "resistance.", None),
            ("INVERT FLIGHT", "profile.flight_inversion", YES_NO,
             "Flying vehicles pitch as aircraft do: pushing up flies down.", None),
            ("AUTO-CENTER LOOK", "profile.autocenter", YES_NO, "Levels the view while you walk.", None),
            (SECTION, "LAYOUT & FEEDBACK"),
            ("BUTTON LAYOUT", "profile.button_preset",
             [("DEFAULT", "0"), ("SWAP TRIGGERS", "1"), ("SWAP A, L TRIGGER", "2"), ("SWAP B, L TRIGGER", "3"),
              ("SWAP B, R STICK", "4"), ("BUMPER JUMPER", "5"),
              ("FISHSTICKS", "6"), ("RECON", "7")],
             "Which of the controller's buttons does what. Button Remapping sets them one by one; the "
             "keyboard's keys are Key Bindings'.", None),
            ("STICK LAYOUT", "profile.joystick_preset",
             [("DEFAULT", "0"), ("SOUTHPAW", "1"), ("LEGACY", "2"), ("LEGACY SOUTHPAW", "3")],
             "Which stick moves and which looks. Southpaw swaps them.", None),
            ("BUTTON REMAPPING ›", None, _page_screen(*BUTTON_REMAPPING),
             "Put any action on any button, each player their own layout, the D-pad and Back too: chat, push to "
             "talk, the scoreboard, a screenshot.", None),
            ("STICK SETTINGS ›", None, _page_screen(*DEAD_ZONES),
             "Each stick's dead zones, the look stick's shape and zoomed speed, and Modern aim's acceleration: "
             "for a worn stick, or finer aim.", None),
            # (one section with the layout's: the page has no room for
            # another section's title)
            ("VIBRATION", "profile.vibration", ON_OFF, "Rumbles the controller.", None),
            ("RUMBLE STRENGTH", "input.rumble_strength", RUMBLE_STRENGTHS,
             "How strongly the controller rumbles. 100% is the game's own; Vibration Off turns it off.", None),
            ("IN-GAME HELP", "profile.ingame_help", ON_OFF, "Shows the game's hints about its controls.", None),
            (SECTION, "PROFILE"),
            CREATE_PROFILE,
        ],
    },
    BUTTON_REMAPPING[0]: {
        "screen": BUTTON_REMAPPING[1], "title": "BUTTON REMAPPING",
        "rows": [
            # (the rows' values, and the actions' names, are
            # controller_remap_menu.inl's, each frame: pad_editor_update)
            (SECTION, "LAYOUT"),
            ("PLAYER", None, None,
             "Whose buttons to edit. Each player's layout is kept apart, and named for the controller they play "
             "with. OK saves every player's.", None, "remap_player", "port controller right", REMAP_HANDLERS),
            ("SHOW", None, None,
             "Which of the actions to show: movement, combat, general, chat and voice, or the debug camera's.",
             None, "remap_group", "port controller right", REMAP_HANDLERS),
            (SECTION, "ACTIONS"),
            # (an action's: its name, button and words controller_remap_menu.inl's)
            *[("", None, None, "", None, f"pad_{n}", "port controller bind", REMAP_HANDLERS)
              for n in range(1, REMAP_ROWS + 1)],
            # (the Controller page has no room for it: CONTROLLER_BUTTONS)
            (SECTION, "BUTTON PICTURES"),
            ("CONTROLLER BUTTONS ›", None, _page_screen(*CONTROLLER_BUTTONS),
             "The HUD's buttons drawn as your controller has them, Xbox, PlayStation or Switch, and the style "
             "of each.", None),
            ("CONTROLLER LAYOUTS ›", None, _page_screen(*CONTROLLER_LAYOUTS),
             "Name your controller's paddles and extra buttons and give each a symbol, which the prompts then "
             "draw in place of words like P3.", None),
        ],
    },
    KEY_BINDINGS[0]: {
        # (its title the one the screen had: SETTINGS_TITLES)
        "screen": KEY_BINDINGS[1], "header": f"{PE}/{KEY_BINDINGS[0]}/header_key_bindings",
        "rows": [
            # (the group shown, a spinner of no setting: menu_functions.c's
            # controls_group reads it; the actions' rows, their names and
            # keys, are its controls_update's, each frame)
            (SECTION, "KEYBOARD AND MOUSE"),
            ("SHOW", None, [(group, str(index)) for index, group in enumerate(CONTROL_GROUPS)],
             "Which of the actions to show: movement, weapons, actions, communication or vehicles.", None, "group"),
            (SECTION, "ACTIONS"),
            *[("", None, None, "", None, f"command_{n}") for n in range(1, CONTROL_ROWS + 1)],
            # (the keys' Walk, controls.walk: port/linux/game/keyboard_walk.c;
            # the Controls tab has no room left for them)
            (SECTION, "WALK"),
            ("WALK", "input.walk", [("HOLD", "hold"), ("TOGGLE", "toggle")],
             "Hold walks while the Walk key is held; Toggle walks from one press to the next. Walking, the "
             "movement keys move you slowly, as a stick pushed a little does.", None),
            ("WALK SPEED", "input.walk_speed",
             [("TRACKER", "tracker")] + [(f"{percent}%", str(percent)) for percent in range(10, 100, 10)],
             "How fast you walk, as a part of your full speed (50% by default). Tracker: as fast as you can and "
             "still stay off the enemies' motion trackers.", None),
        ],
    },
    GYRO[0]: {
        "screen": GYRO[1], "title": "GYRO & FLICK STICK",
        "rows": [
            # (with no controller that has a gyroscope connected, only the
            # first row and the flick stick's: menu_functions.c's
            # gyro_rows_show, which writes the first's value and
            # Calibrate's; Gyro Button's only while Gyro Aiming holds)
            (SECTION, "GYRO AIMING & TRIGGERS"),
            ("GYRO", None, None,
             "Whether a controller with a gyroscope is connected: a DualSense, a DualShock 4, a Switch Pro "
             "Controller or Joy-Cons, a Steam Deck.|With Steam Input, turn it off for GOAT H1.", None, "gyro_found"),
            ("GYRO AIMING", "input.gyro_aim",
             [("OFF", "off"), ("ALWAYS ON", "on"), ("HOLD TO AIM", "hold"), ("HOLD TO PAUSE", "pause"),
              ("THUMB ON STICK", "touch")],
             "Aim by turning the controller, as a mouse; the stick still works. Hold to Aim: only while the "
             "gyro button is held. Hold to Pause: except while it is held, to re-center. Thumb on Stick: while "
             "your thumb is on the right stick (Steam Deck, Steam Controller).|No aim assist "
             "on the gyro's aim.", None),
            ("GYRO BUTTON", "input.gyro_button", GYRO_BUTTONS,
             "The button that Hold to Aim and Hold to Pause hold. It still does its own action too: Button "
             "Remapping can move that.", None),
            ("SENSITIVITY", "input.gyro_sensitivity", GYRO_SENSITIVITY,
             "How far the view turns for each degree you turn the controller: 1 as far, 2 twice as far. Press A, "
             "or click the number, to type a value.|Zoomed in: as Zoom Aim Speed sets.", None),
            # (the touch controls' gyroscope, the device's own, in the
            # controller's rows' place while no controller with a gyroscope
            # is connected: SETTINGS_SAME_PLACE, SETTINGS_ROW_WHEN)
            ("SENSITIVITY", "input.touch_gyro_sensitivity", GYRO_SENSITIVITY,
             "How far the view turns for each degree you turn this device, with the touch controls' Gyroscope "
             "aiming on: 1 as far, 2 twice as far. Press A, or tap the number, to type a value.|A controller's "
             "gyro has its own, shown while one is connected.", "touch"),
            ("VERTICAL SENSITIVITY", "input.gyro_vertical_sensitivity", VERTICAL_SENSITIVITIES,
             "How far the view turns up and down, of how far it turns side to side. 1X turns it as far.", None),
            ("VERTICAL SENSITIVITY", "input.touch_gyro_vertical_sensitivity", VERTICAL_SENSITIVITIES,
             "How far the view turns up and down as you tilt this device, of how far it turns side to side. 1X "
             "turns it as far.", "touch"),
            ("TURN AXIS", "input.gyro_space", [("PLAYER SPACE", "player"), ("LOCAL SPACE", "local")],
             "Player Space turns you as you turn the controller about the up direction, however you hold it: "
             "flat, upright or between. Local Space turns you about the controller's own axis, as if held flat.",
             None),
            ("SMOOTHING", "input.gyro_smoothing", GYRO_SMOOTHING,
             "Steadies the smallest motions, your hand's tremor, but never a real turn. Higher steadies faster "
             "motions, over a little longer. Off: every motion as it comes.", None),
            ("SMOOTHING", "input.touch_gyro_smoothing", GYRO_SMOOTHING,
             "Steadies this device's smallest motions, your hand's tremor, but never a real turn. Higher steadies "
             "faster motions, over a little longer. Off: every motion as it comes.", "touch"),
            ("CALIBRATE", None, None,
             "Put the controller down on something still, then select this: it measures the gyroscope at rest "
             "for a second and a half.|It also does so whenever it is held still.", None,
             "gyro_calibrate", "port settings gyro calibrate"),
            # (a DualSense's own, beside its gyro: the Controller page has no
            # room for another row, nor this page for another section)
            ("TRIGGER RESISTANCE", "input.trigger_resistance", ON_OFF,
             "A DualSense's fire trigger pushes back while you play: whichever trigger fires in your layout. Never "
             "in menus, on pause or while dead.", None),
            (SECTION, "RIGHT STICK"),
            # (the Controller page has no room for it: its VERTICAL
            # SENSITIVITY took its place)
            ("INVERT TURNING", "input.invert_look_horizontal", YES_NO,
             "Pushing the right stick right turns the view left. For every controller on this device.", None),
            ("AIM STYLE", "input.aim_style", [("CLASSIC", "classic"), ("MODERN", "modern")],
             "Classic aims as the original: a diagonal turns faster, and can speed up the turn as a full push "
             "does. Modern aims as MCC's: the same speed whichever way you push, and only a push straight to the "
             "side speeds up the turn.|The mouse and touch controls are not changed.", None),
            ("FLICK STICK", "input.flick_stick", ON_OFF,
             "Point the right stick and you turn at once to face that way: right, a quarter turn; down, about "
             "face. Turn it round its rim and you turn with it. Aim up and down with the gyro.|With the default "
             "stick layout.", None),
            # (dimmed while the flick stick is off: SETTINGS_ROW_ENABLED)
            ("FLICK TIME", "input.flick_stick_time",
             [("INSTANT", "0"), ("0.05 S", "0.05"), ("0.1 S", "0.1"), ("0.15 S", "0.15"), ("0.2 S", "0.2"),
              ("0.25 S", "0.25")],
             "How long a flick takes to turn you: shorter is snappier, longer smoother. You turn as far either "
             "way.", None),
        ],
    },
    DEAD_ZONES[0]: {
        "screen": DEAD_ZONES[1], "title": "ADVANCED STICK SETTINGS",
        "rows": [
            (SECTION, "DEAD ZONES"),
            ("LEFT STICK", "input.left_stick_dead_zone", STICK_DEAD_ZONES,
             "How far the left stick moves before you move. Raise it for a stick that drifts; lower it to start "
             "walking sooner. Default is the game's own, 27%.|The touch controls' stick too.", None),
            # (with the GOAT menus, in its place: STICK TEST among the choices)
            ("LEFT STICK", "input.left_stick_dead_zone", STICK_DEAD_ZONES_TESTED,
             "How far the left stick moves before you move. Raise it for a stick that drifts; lower it to start "
             "walking sooner. Default is the game's own, 27%. STICK TEST takes the dead zone the Stick Test kept from "
             "the stick's drift (24% before it has).|The touch controls' stick too.", None, "left_stick_dead_zone_tested"),
            ("RIGHT STICK", "input.right_stick_dead_zone", STICK_DEAD_ZONES,
             "How far the right stick moves before the view turns. Raise it for a stick that drifts; lower it for "
             "finer aim. Default is the game's own, 27%.", None),
            ("RIGHT STICK", "input.right_stick_dead_zone", STICK_DEAD_ZONES_TESTED,
             "How far the right stick moves before the view turns. Raise it for a stick that drifts; lower it for "
             "finer aim. Default is the game's own, 27%. STICK TEST takes the dead zone the Stick Test kept from the "
             "stick's drift (27% before it has).", None, "right_stick_dead_zone_tested"),
            ("STICK TEST ›", None, STICK_TEST,
             "See what each stick reads, and what the game takes from it with the dead zones and shape set here: "
             "find a stick's drift, then set its dead zone just past it.", None, "stick_test"),
            ("STICK TEST ›", None, STICK_TEST,
             "See what each stick reads, and what the game takes from it with the dead zones and shape set here: "
             "find a stick's drift, then set its dead zone just past it, or to STICK TEST, which keeps it. Turn a stick "
             "round its edge to see how far its middle is off.", None, "stick_test_tested"),
            (SECTION, "OUTER DEAD ZONES"),
            ("LEFT STICK", "input.left_stick_outer_dead_zone", STICK_OUTER_DEAD_ZONES,
             "How much of the left stick's travel at its edge counts as a full push. Raise it for a worn stick "
             "that stops short of its edge and never reaches full speed. None is the game's own.", None),
            ("RIGHT STICK", "input.right_stick_outer_dead_zone", STICK_OUTER_DEAD_ZONES,
             "How much of the right stick's travel at its edge counts as a full push, so a worn stick still turns "
             "at full speed and speeds up the turn. None is the game's own.", None),
            (SECTION, "LOOK STICK"),
            ("SHAPE", "input.look_dead_zone_shape", [("AUTO", "auto"), ("AXIAL", "axial"), ("ROUND", "round")],
             "The shape of the look stick's dead zone. Axial: each direction its own, a square in the middle, as "
             "Classic aim. Round: the same whichever way you push, as Modern aim. Auto follows your Aim Style.",
             None),
            ("ZOOM SENSITIVITY", "input.stick_zoom_sensitivity", VERTICAL_SENSITIVITIES,
             "How fast the right stick turns the view while zoomed in, as with a sniper rifle's scope. 1X is the "
             "game's own.", None),
            # (the look acceleration, either aim style's: how much and how
            # fast (player_control.c's player_control_look_acceleration);
            # then Modern aim's tuning of when, with the sticks' other tuning:
            # the aim style itself is on Gyro & Flick Stick. One section with
            # the look stick's, for the rows to fit above the footer)
            ("ACCELERATION", "input.look_acceleration_strength", LOOK_ACCELERATION_STRENGTHS,
             "How much the turn speeds up while you hold the right stick at its edge, times the map's own: 1X "
             "is the game's own, Off never speeds it up, 2X twice the extra speed.|Both aim styles. The mouse "
             "and gyro are not changed.", None),
            ("ACCELERATION TIME", "input.look_acceleration_time", LOOK_ACCELERATION_TIMES,
             "How long the turn takes to reach its full speed while you hold the right stick at its edge, times "
             "the map's own (1 second on every stock map): 0.5X is twice as quick.", None),
            ("ACCELERATION ANGLE", "input.modern_aim_acceleration_angle", MODERN_AIM_ANGLES,
             "Modern aim: how far from straight to the side, in degrees, a full push still speeds up the turn. "
             "Lower keeps more diagonals from speeding it up.", None),
            ("ACCELERATION START", "input.modern_aim_acceleration_threshold", MODERN_AIM_THRESHOLDS,
             "Modern aim: how far you push the stick before the turn speeds up. Default is the game's own, as "
             "Classic's.", None),
        ],
    },
    SCREEN_LAYOUT[0]: {
        "screen": SCREEN_LAYOUT[1], "title": "SCREEN LAYOUT",
        "rows": [
            (SECTION, "PICTURE"),
            # (display.picture_position: Android's, on a screen taller than the
            # picture; d3d8_device.c's picture_top, the backend's present)
            ("PICTURE POSITION", "display.picture_position",
             [("CENTER", "center"), ("TOP", "top"), ("BOTTOM", "bottom")],
             "Where the picture sits on a screen taller than it, such as a folding phone's inner screen or a "
             "tablet. Top puts the black space below it, where the touch controls are; Bottom puts it "
             "above. Portrait always has it "
             "near the top, under the strip of buttons.", "android"),
            ("PICTURE SHAPE", "display.picture_shape", [("4:3", "4:3"), ("16:9", "16:9")],
             "The picture's shape on a screen taller than it. 4:3 is the Xbox's; 16:9 sees more to the sides and "
             "leaves more of the screen to the touch controls.", "android"),
            (SECTION, "PORTRAIT"),
            # (display.frame_style: Android's, around the picture in portrait;
            # TouchControls.java's drawFrame)
            ("PORTRAIT FRAME", "display.frame_style", [("PLAIN", "plain"), ("HALO", "halo"), ("XBOX", "xbox")],
             "The look of the screen around the picture when you play in portrait: plain black, Halo's blue lines "
             "and rings, or Xbox green. It is never drawn over the picture.", "android"),
        ],
    },
    GAMEPLAY[0]: {
        "screen": GAMEPLAY[1], "title": "GAMEPLAY",
        "rows": [
            (SECTION, "MULTIPLAYER"),
            # (players.c's unit_should_autopick_weapon: a network game's
            # host's, network_standard.c's network_standard_walk_over_pickup)
            ("WEAPON PICKUP", "game.auto_pickup", [("HOLD (XBOX)", "false"), ("WALK OVER (CE)", "true")],
             "Multiplayer, with a weapon slot empty: Hold picks up a weapon as you hold the action button, as on "
             "the Xbox; Walk Over as you walk over it, as in Custom Edition. Online: the host's choice.", None),
            # (port/linux/game/vehicle_hijack.c: a network game's host's,
            # network_standard.c's network_standard_vehicle_hijack)
            ("VEHICLE HIJACKING", "game.vehicle_hijack", ON_OFF,
             "Hold the action button beside an enemy's Ghost, Warthog or landed Banshee to throw the rider out "
             "and take it. Online: the host's choice.", None),
            # (port/linux/game/spartan_link.c: a team game's host's,
            # network_standard.c's network_standard_spartan_link_allowed)
            ("SPARTAN LINK", "game.spartan_link", ON_OFF,
             "Team games you host: players may show their teammates' views beside the motion tracker. Co-op "
             "always has it. Online: the host's choice.", None),
            # (port/linux/game/dead_spectate.c: co-op and team games; Interface's
            # until its page had no room)
            ("WHILE DEAD", "game.spectate_on_death", [("TEAMMATE'S VIEW", "teammates"), ("DEATH CAMERA", "off")],
             "While you wait to respawn in co-op or a team game: watch a living teammate through their eyes "
             "(A or Jump for the next), or the game's death camera.", None),
            # (Advanced Graphics' until its page had no room for CONTACT
            # SHADOWS: the game's own rules, on this computer and as a host)
            (SECTION, "GAME"),
            # (locked at ORIGINAL (30) in a game that plays at 30 whatever it
            # says, a network game of other machines, a film's playback:
            # menu_functions.c's sim_rate_row_show)
            ("TICK RATE", "game.sim_rate", [("ORIGINAL (30)", "30"), ("60", "60"), ("120", "120")],
             "How often the world updates each second, in games on this device (campaign, split screen, bots). "
             "60 and 120 respond faster and take more of the processor. Online games play at their host's tick "
             "rate: a GOAT H1 game's (GOAT H1 60 Tick), a Legacy game's 30.", None),
            # (game.enhanced_animations: the preset's, Classic's off, as the
            # Xbox played; a network game's turning is its host's:
            # network_standard_turns_with_aim)
            ("ANIMATIONS", "game.enhanced_animations", [("CLASSIC", "false"), ("ENHANCED", "true")],
             "Enhanced: you turn with your aim in a jump and a grenade throw, and your legs keep moving as you "
             "throw. Classic moves as the Xbox did, so the AI plays as it did. Online: the host's choice.", None),
            # (port/linux/game/ragdolls.c: the builds whose host runs Jolt
            # Physics, HALO_PORT_RAGDOLLS, the computers'; drawing only, each
            # machine its own, not the host's. Beside ANIMATIONS: Advanced
            # Graphics has no room)
            ("RAGDOLLS", "display.ragdolls", ON_OFF,
             "A character killed plays its death animation, then falls limp and comes to rest where it lands, "
             "thrown by the blow that killed it. Off: the death animation alone, as on the Xbox. Only the "
             "picture: the game plays the same.", "computer"),
        ],
    },
    CAMPAIGN_PAGE[0]: {
        "screen": CAMPAIGN_PAGE[1], "title": "CAMPAIGN",
        "rows": [
            # (game.unlock_all_levels: a profile made from now on; GOAT H1's menus' alone: SETTINGS_ROW_WHEN)
            (SECTION, "LEVELS"),
            ("UNLOCK ALL LEVELS", "game.unlock_all_levels", [("OFF", "false"), ("ON", "true")],
             "A profile made from now on starts with every level finished on every difficulty, so any level can be "
             "played. Off opens each level as the one before it is finished, as on the Xbox.|Profiles already made "
             "keep their progress.", None),
            # (port/linux/game/coop_enemies.c: solo, split screen and a co-op
            # game this computer hosts (the lobby's BATTLE too), read as a
            # level begins; a saved game keeps its own)
            (SECTION, "BATTLES"),
            ("BIGGER BATTLES", "campaign.bigger_battles", [("OFF", "off"), ("2X", "2x"), ("3X", "3x")],
             "Every enemy squad in the campaign is two or three times as large, solo, split screen and co-op you "
             "host (on top of co-op's Extra Enemies). Legendary gets half as many extras. Starts with the next "
             "level; a saved game keeps its own.", None),
            # (port/linux/game/campaign_score.c: solo, split screen and a
            # co-op game this computer hosts (the lobby's SCORING too); its
            # pop-ups each player's own: campaign_score_hud.c)
            # (port/linux/game/ally_weapon_swap.c: a co-op game's host's,
            # network_standard.c's network_standard_ally_weapon_swap)
            (SECTION, "ALLIES"),
            ("SWAP WEAPONS", "game.ally_weapon_swap", ON_OFF,
             "On foot, facing an armed marine or other ally, hold the action button to trade the weapon in your "
             "hand for theirs, as in Halo 2. Online: the host's choice.", None),
            (SECTION, "SCORING"),
            ("SCORING", "campaign.scoring", ON_OFF,
             "Points for your kills in the campaign, solo, split screen and co-op you host: Tab shows each "
             "player's score and the team's, and each level ends with a summary and your best. Online: the "
             "host's choice.", None),
            ("SCORE POP-UPS", "display.score_popups", ON_OFF,
             "The small points that come up at the right of the screen as you score, such as "
             "+150 Triple Kill. Off hides them; Tab still shows the scores.", None),
            ("SCORE CORNER", "display.score_corner", ON_OFF,
             "Your score and the leader's at the bottom right of the HUD, as in multiplayer, counting up as "
             "you score. Off hides them; Tab still shows the scores.", None),
        ],
    },
    MENU_CURSOR_PAGE[0]: {
        "screen": MENU_CURSOR_PAGE[1], "title": "MENU CURSOR",
        "rows": [
            (SECTION, "MENU CURSOR"),
            ("MENU CURSOR", "display.menu_cursor", [("ON", "on"), ("OFF", "off")],
             "The menus' blue arrow for the mouse, as tall a share of the screen as Halo PC's at any "
             "resolution.|Off shows the system's pointer.", "computer"),
            # (display.menu_cursor_scale: menu_cursor_size's scale, typed to
            # three places)
            ("SIZE", "display.menu_cursor_scale", MENU_CURSOR_SCALES,
             "The menus' blue arrow this many times Halo PC's size. 1 keeps its share of the screen at any "
             "resolution.|Type a size from 0.1 to 64; it is at most 2048 pixels tall.", "computer"),
        ],
    },
    SPARTAN_LINK[0]: {
        "screen": SPARTAN_LINK[1], "title": "SPARTAN LINK",
        "rows": [
            (SECTION, "SPARTAN LINK"),
            # (each player's own, remembered from game to game; the key turns
            # it over in a game and writes it)
            ("SPARTAN LINK", "display.spartan_link_shown", ON_OFF,
             "Your living teammates' views beside the motion tracker, with their names, shields and distances, in "
             "co-op and team games. In a game the SPARTAN LINK key (B) or D-pad Down turns it on and off, and it "
             "stays as you left it.", None),
            ("FEED SIZE", "display.spartan_link",
             [("SMALL", "small"), ("MEDIUM", "medium"), ("LARGE", "large"), ("OFF", "off")],
             "How large the teammates' views are. Off turns the Spartan link off altogether: its key and D-pad "
             "Down do nothing.", None),
            ("POSITION", "display.spartan_link_position", [("BOTTOM", "bottom"), ("TOP", "top")],
             "Where the teammates' views are: Bottom in a row beside the motion tracker, Top along the top of the "
             "screen between the HUD's panels.", None),
            ("TEAMMATE STATS", "display.spartan_link_stats", ON_OFF,
             "Shows each teammate's name, shield and health under their view. Off shows the views alone.", None),
        ],
    },
    STREAMING[0]: {
        "screen": STREAMING[1], "title": "STREAMING & SPEEDRUN",
        "rows": [
            (SECTION, "STREAMING"),
            ("STATE FILE", "display.state_file", ON_OFF,
             "Writes the game's state (map, mode, score, kills, deaths, loading, cutscene, pause) to "
             "game_state.json in the game's folder, for stream overlays and scene switchers.", None),
            ("INPUT DISPLAY", "display.input_display", ON_OFF,
             "Draws each player's sticks, trigger and buttons (or keys and mouse) at the bottom right, in demos "
             "too. Hide HUD hides it.", None),
            (SECTION, "SPEEDRUN"),
            # (source/interface/hud.c: the mission's timer in the campaign and co-op)
            ("MATCH TIMER", "display.match_timer", ON_OFF,
             "Draws a clock at the bottom right: in multiplayer the game's, counting up from its start; in the "
             "campaign and co-op the mission's, which stops while the game is paused.", None),
            ("PRACTICE KEYS", "game.practice_keys", ON_OFF,
             "Keys that save and load a state and restart the level (game.practice_save_key, _load_key and "
             "_restart_key in config.toml). They, a cheat or game_speed show PRACTICE until a fresh start.",
             None),
            # (demo.*: every game recorded as a demo in the data folder's demos; GOAT H1's menus' alone:
            # SETTINGS_ROW_WHEN)
            (SECTION, "REPLAYS"),
            ("RECORD REPLAYS", "demo.record", [("OFF", "false"), ("ON", "true")],
             "Records every game this computer plays or hosts as a demo in the demos folder, which plays back "
             "exactly.", None, "demo_record"),
            ("REPLAYS KEPT", "demo.keep_count", DEMO_COUNTS,
             "The most replays kept: the oldest is deleted as a new one begins.|Pinned replays (demos/kept) are "
             "never deleted.", None),
            ("REPLAY SPACE", "demo.keep_megabytes", DEMO_MEGABYTES,
             "The most disk space the replays kept may take: the oldest are deleted as a new one begins.", None),
            ("CLIP LENGTH", "demo.clip_seconds", DEMO_CLIPS,
             "How much of the replay before it the clip key marks.", None),
        ],
    },
    VR_SETTINGS[0]: {
        "screen": VR_SETTINGS[1], "title": "VR SETTINGS",
        "rows": VR_SETTINGS_ROWS,
    },
    STREAMER[0]: {
        "screen": STREAMER[1], "title": "STREAMER MODE",
        "rows": [
            # (port/linux/game/text_filter.c: words hidden in what other
            # players, maps and mods show, each group from a severity of Surge
            # AI's on, port/assets/text_filter)
            (SECTION, "STREAMER MODE"),
            ("STREAMER MODE", "streamer.enabled", ON_OFF,
             "Hides offensive words in names and text from other players, maps and mods, as stars.", None),
            (SECTION, "WORDS HIDDEN"),
            ("SLURS", "streamer.slurs", STREAMER_LEVELS,
             "Slurs about race, sexuality, gender and disability.", None),
            ("SWEARING", "streamer.swearing", STREAMER_LEVELS,
             "Swearing and sexual words. Strong and Worse leaves the mildest showing.", None),
            ("INSULTS", "streamer.insults", STREAMER_LEVELS,
             "Name-calling and insults that are not slurs.", None),
        ],
    },
    BROWSER_FILTERS[0]: {
        "screen": BROWSER_FILTERS[1], "header": BROWSER_FILTERS_TITLE,
        "rows": [
            # (the network.browser_* settings, which the server browser and
            # the local network's list read as they open, not Join by
            # Link's: menu_functions.c's browser_filters_show)
            (SECTION, "GAMES"),
            ("SHOW FULL GAMES", "network.browser_show_full", YES_NO,
             "Lists the games that have no room left.", None),
            ("SHOW EMPTY GAMES", "network.browser_show_empty", YES_NO,
             "Lists the games that no one is playing yet.", None),
            ("SHOW PASSWORD GAMES", "network.browser_show_password", YES_NO,
             "Lists the games that need a password to join.", None),
            ("PING", "network.browser_ping", BROWSER_PINGS,
             "Lists only the games whose ping is under this.|A game whose ping is not known is listed: a local "
             "network game's, a dedicated server's, one still being timed.", None),
            (SECTION, "GAME"),
            ("TICK RATE", "network.browser_tick", BROWSER_TICKS,
             "Lists only the games of this tick rate.|GOAT H1 games play at 30, 60 or 120 ticks a second; Legacy "
             "games are OpenCE's netcode.", None),
            ("GAME TYPE", "network.browser_game_type", BROWSER_GAME_TYPES,
             "Lists only the games of this type.|Slayer is free for all; SWAT, Infection and Gun Game are "
             "GOAT H1's. Pro 2v2 is PRO 2V2's games.", None),
        ],
    },
    CONTROLLER_BUTTONS[0]: {
        "screen": CONTROLLER_BUTTONS[1], "title": "CONTROLLER BUTTONS",
        "rows": [
            (SECTION, "DETECTION"),
            ("AUTO DETECTION", "input.auto_button_detection", ON_OFF,
             "Draws the HUD's buttons as the controller you play with has them: Xbox, PlayStation or Switch, in "
             "the styles below. Off: Interface's BUTTON STYLE for every controller.|Needs HIGH-RES HUD.", None),
            # (input.playstation_kernel_driver: Linux's, read as the game starts; GOAT H1's menus' alone:
            # SETTINGS_ROW_WHEN's linux+goat_menus)
            ("PLAYSTATION DRIVER", "input.playstation_kernel_driver", [("SDL", "false"), ("KERNEL", "true")],
             "How a DualSense or DualShock 4 is read. SDL needs Steam's udev rules to open it; Kernel uses Linux's "
             "own driver, which needs no setup. From the next start.", "desktop"),
            (SECTION, "STYLES"),
            ("XBOX", "display.hud_button_style_xbox",
             [("CLASSIC", "classic"), ("GEMS", "gems"), ("DARK GEMS", "menu_gems"), ("MODERN", "xbox_modern")],
             "An Xbox controller's buttons. Modern: today's Xbox controller's.", None),
            ("PLAYSTATION", "display.hud_button_style_ps",
             [("CLASSIC", "ps_classic"), ("GEMS", "ps_gems"), ("DARK GEMS", "ps_dark_gems"), ("MODERN", "ps_modern")],
             "A PlayStation controller's buttons.", None),
            ("SWITCH", "display.hud_button_style_switch",
             [("CLASSIC", "switch_classic"), ("GEMS", "switch_gems"), ("MODERN", "switch_modern")],
             "A Switch controller's buttons.", None),
            ("BUMPERS", "display.hud_bumper_style", [("ORIGINAL XBOX", "original"), ("MODERN XBOX", "modern")],
             "The Xbox's bumpers as the original controller's black and white buttons, or as LB and RB.", None),
        ],
    },
    CONTROLLER_LAYOUTS[0]: {
        "screen": CONTROLLER_LAYOUTS[1], "title": "CONTROLLER LAYOUTS",
        "rows": [
            # (its value menu_functions.c's layout_rows_show, each frame)
            (SECTION, "THIS CONTROLLER"),
            ("CONTROLLER", None, None,
             "The controller of the player whose settings these are, and how many of its paddles and extra "
             "buttons its layout describes. Each controller keeps its own layout.", None, "layout_controller"),
            ("EDIT BUTTONS ›", None, CONTROLLER_LAYOUT,
             "Name each paddle and extra button, and pick its symbol: a legend of up to 3 characters, a shape "
             "and a color. Button Remapping's prompts draw it.", None),
            # (#1144: EXPORT's, FILES' and ITS BINDINGS' values layout_rows_show's)
            (SECTION, "SHARE"),
            ("INCLUDE MY BINDINGS", "input.controller_layout_bindings", YES_NO,
             "Export adds your Button Remapping buttons to the file. Whoever imports it still keeps theirs unless "
             "they choose yours.", None),
            ("EXPORT", None, None,
             "Saves this controller's layout as a file in the data folder's controller_layouts/shared, to give "
             "to another player.", None, "layout_export", "port settings layout export"),
            ("FILES", None, None,
             "To import a layout, copy its file into the data folder's controller_layouts: it is read when Edit "
             "Buttons opens. A file with a mistake is refused whole.", None, "layout_files"),
            ("ITS BINDINGS ›", None, LAYOUT_BINDINGS,
             "This controller's layout came with its owner's Button Remapping buttons. Yours stay unless you "
             "choose to use them.", None, "layout_bindings"),
        ],
    },
    MCC_PACKAGES[0]: {
        "screen": MCC_PACKAGES[1], "title": "MCC PACKAGES",
        "rows": [
            # (port/linux/src/steam_workshop.c and port/linux/game/mcc_maps.c)
            (SECTION, "MCC MAPS"),
            ("STEAM DISCOVERY", "game.workshop_maps", ON_OFF,
             "Finds the Halo CE Workshop maps Steam has installed on this computer. The MCC packages in the "
             "game's own folder come first.", "desktop"),
            ("CAMPAIGN MISSIONS", "game.mcc_campaigns", ON_OFF,
             "Uses a package's campaign details for its missions' order and progress. Online, the host chooses "
             "the next map.", None),
            ("COLLECTION FOLDERS", "game.mcc_collections", ON_OFF,
             "Groups the installed MCC packages into folders, by the collection list the game comes with. Works "
             "without Steam.", None),
            (SECTION, "DOWNLOADED"),
            ("MCC DOWNLOADS ›", None, f"{MCC_DOWNLOADS}/screen",
             "The MCC maps downloaded from hosts: their space, and removing them. The original packages and "
             "saved games are kept.", None),
            # (port/linux/src/mcc_import.c: built from the player's own MCC
            # install, at a press, into the data folder; the switch, the import
            # and its removal. Here, beside the MCC maps, not on Advanced
            # Graphics or Profiles, which have no room left for them:
            # test_port_settings.py's test_settings_rows_fit)
            (SECTION, "IMPORT FROM MCC"),
            ("MCC IMPORT", "display.mcc_import", ON_OFF,
             "Draws and plays what was imported from your MCC install: sharper weapon, vehicle and Spartan textures and "
             "MCC's clearer dialogue. A mod of the same thing wins. Off uses the game's own.", "desktop"),
            ("IMPORT FROM MCC", None, None,
             "If you own Halo MCC, builds sharper weapon, vehicle and Spartan textures and clearer English dialogue from "
             "your own install. Nothing is downloaded or shared.", "desktop", "mcc_import_now",
             "port settings mcc import"),
            ("REMOVE MCC IMPORT", None, None,
             "Deletes what was imported from MCC.|Select it twice: the first asks, the second deletes.",
             "desktop", "mcc_import_remove", "port settings mcc import remove"),
        ],
    },
    DISCORD_ACCOUNT[0]: {
        "screen": DISCORD_ACCOUNT[1], "title": "DISCORD ACCOUNT",
        "rows": [
            # (a dedicated server that blocks VPNs lets a player in from one
            # with a Discord account linked at a master server it publishes
            # to: port/linux/src/player_link.c. The rows' values, the masters'
            # hosts and the panel's words for them are menu_functions.c's
            # discord_account_show and discord_account_panel)
            (SECTION, "ACCOUNT"),
            ("DISCORD", None, None,
             "The Discord account linked to this game, and how many of the master servers it is linked with.",
             None, "link_status"),
            ("UNLINK", None, None,
             "Forgets the linked account on this device. Select it twice: the first asks, the second unlinks.",
             None, "link_unlink", "port discord unlink"),
            # (a row for each master server of masters.txt, up to 4: its host,
            # and the account's state with it; A or a click opens its link
            # page in the browser at once)
            (SECTION, "MASTER SERVERS"),
            *[(f"MASTER {n}", None, None,
               "A master server lists dedicated servers. Select it to link your Discord account with it in your "
               "browser.", None, f"link_master_{n}", "port discord link") for n in range(1, 5)],
            (SECTION, "PRIVACY"),
            ("SHOW TO SERVERS", "network.link_share",
             [("WHEN ASKED", "when_needed"), ("ALWAYS", "always"), ("NEVER", "never")],
             "Which servers see your Discord name. When Asked: only a server that blocks VPNs, when you join it "
             "from one. Never: such a server refuses you on a VPN.", None),
        ],
    },
}
SETTINGS_TAB_PAGES = [folder for folder, page in PAGES.items() if "tab" in page]


def tab_name_width(name: str) -> float:
    """a tab's name's width in small_ui (SMALL_UI_CAPITALS)"""
    return sum(SMALL_UI_CAPITALS[letter] for letter in name)


def settings_tab_places(left: int = SETTINGS_TABS_X) -> list:
    """each of Settings' tabs' left and width at 4:3: as wide as its name and
    the same room either side of it, SETTINGS_TAB_GAP apart, filling the row
    from left (SETTINGS_TABS_X; the search's tabs', SETTINGS_SEARCH_TABS_X)
    to SETTINGS_TABS_RIGHT"""
    names = [PAGES[folder]["tab"] for folder in SETTINGS_TAB_PAGES]
    room = (SETTINGS_TABS_RIGHT - left - SETTINGS_TAB_GAP * (len(names) - 1) -
            sum(map(tab_name_width, names))) / (2 * len(names))
    places, x = [], float(left)
    for name in names:
        right = x + tab_name_width(name) + 2 * room
        places.append((round(x), round(right) - round(x)))
        x = right + SETTINGS_TAB_GAP
    return places
# the panel's words for the buttons, on a tab and on a page the rows open
SETTINGS_BUTTON_HELP = {
    "tab": ["Puts this tab's settings back to their defaults. Nothing changes until OK.",
            "Keeps your changes, on every tab, and applies them.",
            "Leaves Settings without keeping any change."],
    "page": ["Puts this page's settings back to their defaults.",
             "Saves your changes, on this page and every tab, and applies them.",
             "Goes back without these changes."],
}
# the pages' titles (TITLES): Settings', over every tab, and each page's
SETTINGS_TITLES = {SETTINGS_TITLE: "SETTINGS"}
SETTINGS_TITLES.update({f"{PE}/{folder}/header_{page['screen'][:-len('_screen')]}": page["title"]
                        for folder, page in PAGES.items() if "title" in page})
SETTINGS_TITLES[f"{PE}/controls_setup/header_key_bindings"] = "KEY BINDINGS"


# ---------- Settings' search, the menu engine's alone (docs/menu_engine.md,
# "Deliberate differences"; port/linux/game/menu_search.c ranks the rows,
# menu_engine.c makes and lays out the rows found, menu_functions.c's
# settings_search_* takes what is typed). A field at the left end of the
# tabs (its magnifying glass alone at 4:3, its word too from 16:10; a
# controller's Y in the glass's place), the tabs after it (each tab's
# tabs_search, which the new engine shows in the place of its tabs); typing on
# any Settings screen (or Y, Ctrl+F, /) opens a screen of the rows that match,
# from every tab and page, each group under the way to it (its crumb), real
# rows that change their settings there. Esc (B) clears it and goes back to
# the row it was opened from.
SETTINGS_SEARCH = f"{PE}/settings_search"
SETTINGS_SEARCH_SCREEN = f"{SETTINGS_SEARCH}/settings_search_screen"
# the field in the tabs' row: SEARCH_FIELD_WIDTH wide at 4:3, its magnifying
# glass in it; SEARCH_FIELD_GROWTH wider at 16:9 (the tabs after it spread
# over the rest), its word shown where it fits (SEARCH_WORD_EXTRA, the least
# extra width that has room for it: 16:10's and wider)
SEARCH_FIELD_WIDTH, SEARCH_FIELD_GROWTH = 20, 110
SEARCH_ICON_X, SEARCH_WORD_X = 2, 20
SETTINGS_SEARCH_TABS_X = SETTINGS_TABS_X + SEARCH_FIELD_WIDTH + SETTINGS_TAB_GAP
SEARCH_WORD_EXTRA = math.ceil((SEARCH_WORD_X + tab_name_width("SEARCH") + 6 - SEARCH_FIELD_WIDTH) * WIDE_EXTRA /
                              SEARCH_FIELD_GROWTH)
# the most rows found that are made (those past the list's bottom are not
# shown: the words under the last say how many more), and the most groups
SEARCH_RESULTS, SEARCH_CRUMBS = 14, 8
SEARCH_ABOUT = ("Finds a setting on any tab or page by its name, the words that explain it or one of its choices: "
                "VSYNC, FOV, BORDERLESS. Change it right there. Esc, or B, goes back to where you were.|Start typing "
                "on any Settings screen, or press Ctrl+F, / or a controller's Y.")
SEARCH_BUTTON_HELP = ["Saves your changes, on every tab, and applies them.",
                      "Clears the search and goes back to where you were. Your changes stay until OK."]
# other words for rows (a search for one finds them as for their names): each
# word's rows, by their keys ("<folder>:<key>" where two pages have the key)
SETTINGS_SEARCH_WORDS = {
    "fov": ["video_settings:fov", "vehicle_fov", "scale_scoped_fov", "viewmodel_fov"],
    "sens": ["mouse_sensitivity", "mouse_vertical_sensitivity", "zoom_sensitivity", "look_sensitivity",
             "look_vertical_sensitivity", "stick_zoom_sensitivity", "gyro_sensitivity",
             "gyro_vertical_sensitivity", "touch_gyro_sensitivity", "touch_gyro_vertical_sensitivity"],
    "dpi": ["mouse_sensitivity"],
    "fps": ["max_fps", "menu_max_fps", "perf_overlay", "frame_rate_sync"],
    "framerate": ["frame_rate_sync", "max_fps", "menu_max_fps", "perf_overlay"],
    "frametime": ["perf_overlay"], "gpu": ["perf_overlay", "gpu"], "stats": ["perf_overlay"],
    "nvidia": ["gpu"], "radeon": ["gpu"], "vulkan": ["gpu"], "card": ["gpu"], "graphics": ["gpu"],
    "gsync": ["vrr", "vrr_cap_margin"], "freesync": ["vrr", "vrr_cap_margin"], "vrr": ["vrr"],
    "aa": ["anti_aliasing", "anti_aliasing_msaa", "anti_aliasing_android"],
    "shadows": ["shadow_resolution", "shadows", "contact_shadows"],
    "ao": ["ambient_occlusion"], "ssao": ["ambient_occlusion"],
    "anisotropic": ["anisotropic_filtering"], "af": ["anisotropic_filtering"],
    "lod": ["model_detail"],
    "interpolation": ["interpolation"],
    "hz": ["refresh_rate", "sim_rate"], "tickrate": ["sim_rate"],
    "crosshair": ["lowered_reticle", "lowered_reticle_amount", "headshot_indicator"],
    "headshot": ["headshot_indicator"],
    "viewmodel": ["viewmodel_visible", "viewmodel_fov", "weapon_position"],
    "gun": ["viewmodel_visible", "viewmodel_fov", "weapon_position"],
    "aim": ["aim_style", "modern_aim_acceleration_angle", "modern_aim_acceleration_threshold",
            "look_dead_zone_shape"],
    "acceleration": ["look_acceleration_strength", "look_acceleration_time", "aim_style",
                     "modern_aim_acceleration_angle", "modern_aim_acceleration_threshold"],
    "deadzone": ["stick_settings", "left_stick_dead_zone", "right_stick_dead_zone", "left_stick_dead_zone_tested",
                 "right_stick_dead_zone_tested", "left_stick_outer_dead_zone",
                 "right_stick_outer_dead_zone", "look_dead_zone_shape", "stick_test", "stick_test_tested"],
    "drift": ["stick_test", "left_stick_dead_zone", "right_stick_dead_zone", "stick_test_tested",
              "left_stick_dead_zone_tested", "right_stick_dead_zone_tested"],
    "rumble": ["vibration", "rumble_strength"], "haptics": ["rumble_strength", "trigger_resistance"],
    "dualsense": ["trigger_resistance"], "adaptive": ["trigger_resistance"],
    "keybinds": ["key_bindings"], "keys": ["key_bindings"],
    "mic": ["input_device", "voice_chat"], "microphone": ["input_device", "voice_chat"],
    "upnp": ["allow_upnp"],
    "censor": ["streamer_mode", "slurs", "swearing", "insults"],
    "profanity": ["streamer_mode", "swearing"],
    "colour": ["color", "shield_color", "overshield_layer_color"],
    "gamertag": ["name"], "nickname": ["name"],
    "cache": ["map_cache_megabytes", "clear_caches"], "disk": ["map_cache_megabytes"],
    "mcc": ["mcc_import", "mcc_import_now", "mcc_import_remove"], "textures": ["mcc_import_now"],
    "voices": ["mcc_import_now"], "dialogue": ["mcc_import_now"],
    "iso": ["game_data"], "ce": ["game_data"], "installer": ["game_data"], "extract": ["game_data"],
    "repair": ["game_data"],
    "bug": ["report"], "crash": ["report"],
    "intro": ["movies"],
    "lag": ["low_latency"],
    "monitor": ["monitor", "mode", "resolution", "refresh_rate"],
    "preset": ["graphics"],
}
# words that find no row but a place in the game that is not Settings': the
# words, and what the search says for them under "No settings match"
SETTINGS_SEARCH_ELSEWHERE = [
    ("radar tracker motion", "The motion tracker is set for each game you host: Server Setup's INDICATOR OPTIONS."),
]
# a choice's words too common to find a row by (ON, OFF, a number)
SEARCH_COMMON_CHOICES = {"on", "off", "yes", "no", "auto", "show", "hide", "default", "none", "system", "classic",
                         "enhanced", "x", "nits", "ms", "kb", "s", "mb", "and", "worse", "to"}


def _search_words(text: str) -> list:
    """the words a search compares of a text, lower case: letters and digits"""
    return [word for word in re.split(r"[^a-z0-9]+", text.lower()) if word]


def settings_search_rows() -> dict:
    """each Settings row's key, by "<folder>:<key>" (SETTINGS_SEARCH_WORDS' references)"""
    rows = {}
    for folder, page in PAGES.items():
        for entry in page["rows"]:
            if entry[0] == SECTION:
                continue
            label, setting, choices, _, _, *named = entry
            key = named[0] if named else setting.split(".", 1)[1] if setting else \
                re.sub(r"[^a-z0-9]+", "_", label.lower()).strip("_")
            rows[f"{folder}:{key}"] = key
    return rows


def settings_search_synonyms() -> dict:
    """SETTINGS_SEARCH_WORDS by row: {"<folder>:<key>": [words]}, each reference found once (a key two pages
    have needs its folder)"""
    rows = settings_search_rows()
    found = {}
    for word, references in SETTINGS_SEARCH_WORDS.items():
        for reference in references:
            matches = [place for place in rows if place == reference or place.split(":", 1)[1] == reference]
            if len(matches) != 1:
                raise ValueError(f"SETTINGS_SEARCH_WORDS: {word}'s {reference} is {len(matches)} rows, not one")
            found.setdefault(matches[0], []).append(word)
    return found


def settings_search_choices(choices) -> str:
    """a row's choices' words a search finds it by (not the common ones, nor numbers), or None"""
    if isinstance(choices, Slider):
        shown = [stop for stop, _ in choices.stops]
    elif isinstance(choices, list):
        shown = [stop for stop, _ in choices]
    else:
        return None
    words = []
    for text in shown:
        for word in _search_words(text):
            if word not in SEARCH_COMMON_CHOICES and not word.isdigit() and word not in words and \
                    not re.fullmatch(r"\d+(x|ms|kb|mb|s)?", word):
                words.append(word)
    return " ".join(words) or None


def settings_crumbs() -> dict:
    """the way to each Settings page, by its folder: its tab's name, then each page's link's name ("VIDEO › FRAME
    RATE & SYNC"), as a row that opens it names it"""
    opener = {}
    for folder, page in PAGES.items():
        for entry in page["rows"]:
            if entry[0] != SECTION and entry[1] is None and isinstance(entry[2], str):
                for other, other_page in PAGES.items():
                    if entry[2] == _page_screen(other, other_page["screen"]) and other not in opener:
                        opener[other] = (folder, entry[0].replace("›", "").strip())
    crumbs = {}

    def crumb(folder):
        if folder not in crumbs:
            page = PAGES[folder]
            if "tab" in page:
                crumbs[folder] = page["tab"]
            elif folder in opener:
                parent, name = opener[folder]
                crumbs[folder] = f"{crumb(parent)} › {name}"
            else:
                raise ValueError(f"no row opens the Settings page {folder}")
        return crumbs[folder]

    for folder in PAGES:
        crumb(folder)
    # (no more than three names: the tab's, then the page's own, the way
    # between them elided, so that it fits over a row at 4:3)
    for folder, way in crumbs.items():
        parts = way.split(" › ")
        if len(parts) > 3:
            crumbs[folder] = " › ".join([parts[0], "…", parts[-1]])
    return crumbs


# the settings whose rows have the wider spinner (a device's or display's name; a GPU's
# short: menu_tags.c's pc_menu_gpu_short_name)
WIDE_SETTINGS = {"audio.output_device", "audio.input_device", "display.gpu", "display.monitor", "streamer.slurs",
                 "streamer.swearing", "streamer.insults"}

# Teamplay Options' rows of the port's (_teamplay_options_extras): the
# gametype's FORCE TEAM SPAWNS, then the host's voice chat and vote kicks;
# each row's key, its label, its choices' words (SETUP_ROW_SETTINGS gives
# the host's settings' values, menu_functions.c's gametype_options the
# gametype's) and their helps
TEAMPLAY_EDIT = "main_menu/settings_select/multiplayer_setup/teamplay_options_edit"
VOICE_QUALITIES = (8, 12, 16, 24, 32, 48, 64)
# (the rows' step: closer than the PC's 30px, so that all of Server Setup's
# fit above the help text, which moves down to TEAMPLAY_HELP_TOP)
TEAMPLAY_STEP = 25
TEAMPLAY_HELP_TOP = 366
# (game_engine.c's game_engine_force_team_spawns: the gametype's own, so
# shown in Edit Gametypes' copy too, and not on Server Setup's VOICE OPTIONS)
TEAMPLAY_GAMETYPE_ROWS = [
    ("force_team_spawns", "FORCE TEAM SPAWNS:", ["OFF", "ON"], [
        "Players will spawn at any spawn point the\\ngametype allows.",
        "Players will only spawn at their own team's\\nCapture the Flag spawn points.",
    ]),
]
TEAMPLAY_ROWS = [
    ("voice_mode", "VOICE CHAT:", ["OFF", "TEAM NEAR", "ANYONE NEAR", "TEAM", "TEAM, ENEMIES NEAR"], [
        "No voice chat during the game.",
        "Players hear their teammates who are near them.",
        "Players hear everyone who is near them.",
        "Players hear all their teammates, wherever they\\nare.",
        "Players hear all their teammates, and the enemies\\nwho are near them.",
    ]),
    ("voice_lobby", "LOBBY VOICE CHAT:", ["ON", "OFF"], [
        "Everyone hears everyone in the lobby, before and\\nafter the game.",
        "No voice chat in the lobby.",
    ]),
    ("voice_kbps", "VOICE QUALITY:", [f"{kbps} KBPS" for kbps in VOICE_QUALITIES],
     [f"Voices at {kbps} kilobits a second, in the lobby\\nand in the game." for kbps in VOICE_QUALITIES]),
    ("voice_proximity", "VOICE NEAR DISTANCE:", ["15 M", "30 M", "45 M", "60 M", "90 M", "150 M"],
     [f"Players {metres} meters apart or less are near\\nfor voice chat." for metres in (15, 30, 45, 60, 90, 150)]),
    # (network_votekick.c)
    ("votekick", "VOTE KICK:", ["ON", "OFF"], [
        "Players can vote to kick a player, from the\\nscoreboard.",
        "Players cannot vote to kick anyone.",
    ]),
    # (network_chat.c: one row for the chat and its links, as Teamplay
    # Options has room for one more)
    ("text_chat", "TEXT CHAT:", ["ON", "WITH LINKS", "OFF"], [
        "Players can type to each other; lines with links\\nare refused. Off in a public internet game.",
        "Players can type to each other, links too. Off\\nin a public internet game.",
        "No text chat in the game.",
    ]),
    # (network_markers.c: in co-op and games with teams)
    ("pings", "PINGS:", ["ON", "OFF"], [
        "Players can mark what they aim at for their\\nallies, with a nav point and its distance.",
        "Players cannot ping.",
    ]),
]
# (Teamplay Options' rows of the port's, in order)
TEAMPLAY_EXTRA_ROWS = TEAMPLAY_GAMETYPE_ROWS + TEAMPLAY_ROWS

# the profile menu's words for what its items now open
STRING_OVERRIDES = {
    f"{PE}/profile_edit_descriptions": [
        "Rename this profile.\\n\\n\\nProfile:",
        "Choose the keys and mouse\\nbuttons for each action.\\n\\nProfile:",
        "Set this profile's controller\\nsensitivity and layouts.\\n\\nProfile:",
        "Adjust the mouse's sensitivity\\nand aiming.\\n\\nProfile:",
        "Adjust the volume of the music\\nand of everything else.\\n\\nProfile:",
        "Choose a window or the full\\nscreen, the frame rate and more.\\n\\nProfile:",
        "Internet play, updates and the\\nmultiplayer HUD.\\n\\nProfile:",
        "Change the current profile's\\nfree-for-all multiplayer color.\\n\\nProfile:",
        "Halo: Combat Evolved, the Xbox\\ngame, on this computer.\\n\\nProfile:",
        # (VR Setup's, in VR only)
        "Your hands, aiming, turning,\\nthe HUD and the menus in VR.\\n\\nProfile:",
    ],
}


def attributes(pairs: list) -> str:
    return "".join(f" {key}={quoteattr(str(value))}" for key, value in pairs if value is not None)


# the functions that are not where a widget comes from: the module's own
# running of them
_NOT_SOURCES = {"<module>", "main", "<listcomp>", "<genexpr>", "<lambda>", "<dictcomp>", "<setcomp>"}


def _source() -> str:
    """where a widget comes from (its source attribute, which the game
    ignores and the menu review tools read: tools/menu_review.py): this
    file and the functions that made it, as a path of calls, the outermost
    first, three at most ("multiplayer_files/_browser/_prompts"); names,
    not lines, so that the files do not change where nothing about them
    did"""
    names = []
    frame = sys._getframe(2)
    while frame is not None and len(names) < 3:
        code = frame.f_code
        if code.co_filename == __file__ and code.co_name not in _NOT_SOURCES:
            # the function's own name: co_qualname (Python 3.11) would make
            # the files differ by the Python that wrote them
            if code.co_name not in names:
                names.append(code.co_name)
        frame = frame.f_back
    return "tools/port_settings.py " + "/".join(reversed(names))


def _with_stick(inner: list) -> list:
    """a widget's handlers, its d-pad's left and right taken by the left stick
    too where it has none of its own: the engine steps its lists, spinners and
    tabs with either, but a handler names one event, so a row that steps
    through its values itself (a slider, Button Remapping's rows) took only
    the d-pad (issue 890)"""
    lines = list(inner)
    for direction in ("left", "right"):
        if any(f'<on event="stick_{direction}"' in line for line in inner):
            continue
        lines += [line.replace(f'<on event="{direction}"', f'<on event="stick_{direction}"', 1)
                  for line in inner if line.startswith(f'<on event="{direction}"')]
    return lines


def _widget(name: str, pairs: list, inner: list) -> list:
    inner = _with_stick(inner)
    return [f"\t<widget{attributes([('name', name)] + pairs + [('source', _source())])}>",
            *[f"\t\t{line}" for line in inner], "\t</widget>"]


def _strings(name: str, texts: list) -> list:
    return [f"\t<strings{attributes([('name', name)])}>",
            *[f"\t\t<string{attributes([('text', text)])}/>" for text in texts], "\t</strings>"]


def _button(name: str, caption: int, handlers: list, wide_layout=None, past_layout=None) -> list:
    pairs = [("type", "text"), ("width", 128), ("height", 24), ("bitmap", "bitmaps/text_button_background"),
             ("string_list", "strings/common_button_captions"), ("string_index", caption), ("font", "ui\\small_ui"),
             ("color", "#FFFFFFFF"), ("align", "center"), ("text_y", 2), ("wide", wide_layout),
             ("past", past_layout)]
    return _widget(name, pairs, handlers + ['<on event="left_mouse" run="mouse emit accept event"/>'])


# ---------- the rows of the port's screens of a list of rows (_screen, the
# setup options' screens): each OPTION_ROW_WIDTH wide, as tall as its list's
# pitch leaves room for between it and the next (option_row_height), its
# picture that tall (part_option_row: a dark bar, framed while it has the
# focus), its label's capitals and its value's on its middle; the values in
# one column (OPTION_VALUE_X, OPTION_VALUE_WIDTH: the spinners' and the
# typed values', their words on its middle)
OPTION_ROW_WIDTH = 512
OPTION_ROW_PITCH = 28
OPTION_ROW_GAP = 2
OPTION_VALUE_X, OPTION_VALUE_WIDTH = 286, 206
# (a spinner's arrows that far outside its sides)
OPTION_ARROW_GAP = 7


def option_row_height(pitch: int) -> int:
    """a row's height in a list of rows pitch apart: OPTION_ROW_GAP clear of
    the next, and no taller than at the screens' usual pitch"""
    return min(pitch, OPTION_ROW_PITCH) - OPTION_ROW_GAP


def part_option_row(height: int) -> str:
    """a row's picture, height tall (option_row_height)"""
    return f"{PARTS}/option_row_{OPTION_ROW_WIDTH}x{height}"


def option_row_heights() -> list:
    """the rows' heights the screens have (their pictures': parts_pictures)"""
    pitches = {OPTION_ROW_PITCH, SERVER_SETTINGS_SPACING, SETUP_OPTION_PITCH}
    pitches |= {spec.get("spacing", OPTION_ROW_PITCH) for spec in [*SCREENS.values(), *VR_SCREENS.values()]}
    # (co-op's options' screens and map sharing's, fitted: _server_settings)
    pitches |= {setup_option_pitch(rows, True) for _, _, _, rows in [*COOP_SETUP_SCREENS, MAP_SHARE_SETUP]}
    return sorted({option_row_height(pitch) for pitch in pitches})


def _option_row(name: str, pitch: int, handlers: list, platform=None) -> list:
    return _widget(name, [("width", OPTION_ROW_WIDTH), ("height", option_row_height(pitch)),
                          ("flags", "pass_unhandled_to_focused_child"), ("bitmap", part_option_row(option_row_height(pitch))),
                          ("color", "#FF2896FF"), ("platform", platform)], handlers)


def _option_label(name: str, pitch: int, width: int, pairs: list) -> list:
    """a row's label (pairs: its words), large_ui's capitals on the row's
    middle"""
    height = option_row_height(pitch)
    return _widget(name, [("type", "text"), ("controller", 1), ("width", width), ("height", height), *pairs,
                          ("font", "ui\\large_ui"), ("color", "#FF2896FF"), ("text_x", 13),
                          ("text_y", caps_text_y(height, large=True))], [])


def _option_value(name: str, pitch: int, small: bool = False) -> list:
    """a row's value the game writes (a typed name, a gametype), in the
    value column, its capitals on the row's middle (small_ui's for a long
    one: an invite link)"""
    height = option_row_height(pitch)
    return _widget(name, [("type", "text"), ("controller", 1), ("width", OPTION_VALUE_WIDTH), ("height", height),
                          ("font", "ui\\small_ui" if small else "ui\\large_ui"), ("color", "#FF2896FF"),
                          ("align", "center"), ("text_y", caps_text_y(height, large=not small)),
                          ("text_flags", "no_focus_test")], [])


def option_spinner_pairs(pitch: int) -> list:
    """a row's spinner's pairs, placed at OPTION_VALUE_X in it: the value
    column, its box from the row's top as far as its value's capitals' top
    is (a spinner draws its value at its box's top), its arrows outside its
    sides on the row's middle"""
    height = option_row_height(pitch)
    top = caps_text_y(height, large=True)
    left, right = arrows_bounds(height, -OPTION_ARROW_GAP, OPTION_VALUE_WIDTH + OPTION_ARROW_GAP)
    return [("top", top), ("width", OPTION_VALUE_WIDTH), ("height", height - 2 * top),
            ("flags", "pass_unhandled_to_focused_child left_right_tabs_items"), ("font", "ui\\large_ui"),
            ("color", "#FF2896FF"), ("align", "center"), ("text_y", 0),
            ("header_bitmap", "bitmaps/arrow_sm_left"), ("footer_bitmap", "bitmaps/arrow_sm_right"),
            ("header_bounds", left), ("footer_bounds", right)]


def _screen(folder: str, spec: dict, rows: list, list_inputs: list, list_handlers: list, extra: list) -> list:
    """a screen: its header, the list of rows (with the help line as its
    description), and the buttons"""
    base = folder if folder.startswith("main_menu/") else f"{PE}/{folder}"
    header, header_bitmap = spec["header"]
    lines = []
    lines += _widget(f"{base}/{spec['screen']}",
                     [("width", 640), ("height", 480), ("flags", "pass_unhandled_to_focused_child pause_game"),
                      ("bitmap", "bitmaps/gradient")],
                     ['<on event="b" back="true"/>', '<on event="back" back="true"/>',
                      f'<child{attributes([("widget", f"{base}/{header}")])}/>',
                      f'<child{attributes([("widget", f"{base}/options_menu")])}/>'])
    lines += _widget(f"{base}/{header}", [("controller", 1), ("left", 35), ("top", 11), ("width", 605), ("height", 59),
                                          ("bitmap", header_bitmap)], [])
    lines += _widget(f"{base}/help", [("type", "text"), ("controller", 1), ("left", 68),
                                      ("top", spec.get("help_top", 350)), ("width", 482),
                                      ("height", 60), ("string_list", f"{base}/help_strings"),
                                      ("font", "ui\\large_ui"), ("color", "#FFFFFFFF")], [])
    children = [f'<data input="{name}"/>' for name in list_inputs] + list_handlers
    # (each row: its widget, platform, and the place it is in, else the next)
    for index, (row, platform, *place) in enumerate(rows):
        y = 73 + (place[0] if place else index) * spec["spacing"]
        children.append(f'<child{attributes([("widget", row), ("x", 54), ("y", y), ("platform", platform)])}/>')
    children.append(f'<child{attributes([("widget", f"{base}/button_bar"), ("y", 414)])}/>')
    lines += _widget(f"{base}/options_menu",
                     [("type", "column_list"), ("width", 640), ("height", 480),
                      ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                      ("description", f"{base}/help")], children)
    lines += _widget(f"{base}/button_bar",
                     [("type", "column_list"), ("width", 640), ("height", 28),
                      ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                     [f'<child{attributes([("widget", f"{base}/button_defaults"), ("y", 1)])}/>',
                      f'<child{attributes([("widget", f"{base}/button_ok"), ("x", 380), ("y", 1)])}/>',
                      '<child widget="common_button_cancel" x="510" y="1"/>'])
    lines += extra
    return lines


def _placed(row: str, platform, members: list, places: dict) -> list:
    """a row's children (row, platform, place): one for its platforms where
    they have it in the same place, else one for each place, with the
    platforms whose place it is"""
    groups = {}
    for name in members:
        groups.setdefault(places[name], []).append(name)
    if len(groups) == 1:
        return [(row, platform, places[members[0]])]
    return [(row, " ".join(names) if len(names) < len(places) else None, place) for place, names in groups.items()]


def _setting_screen(folder: str, spec: dict) -> list:
    base = f"{PE}/{folder}"
    rows, extra = [], []
    pitch = spec.get("spacing", OPTION_ROW_PITCH)
    place = -1
    # (platform_places: each platform's rows in places of their own, with
    # no gap where the others' are; a row in one place for all its
    # platforms, else a child for each place)
    places = {"desktop": -1, "android": -1}
    for index, (label, setting, choices, _, platform, *named) in enumerate(spec["rows"]):
        if setting is None:
            # (a row that opens another screen, choices: its widget)
            key = choices.rsplit("/", 1)[1]
            row = f"{base}/op_{key}"
            place += 1
            rows.append((row, platform, place))
            extra += _option_row(row, pitch, [f'<on event="a" run="port settings save" open="{choices}"/>',
                                              f'<on event="start" run="port settings save" open="{choices}"/>',
                                              '<on event="left_mouse" run="mouse emit accept event"/>',
                                              f'<child{attributes([("widget", f"{base}/{key}_label")])}/>'], platform)
            extra += _option_label(f"{base}/{key}_label", pitch, 480,
                                   [("string_list", f"{base}/labels"), ("string_index", index)])
            continue
        key = named[0] if named else setting.split(".", 1)[1]
        row = f"{base}/op_{key}"
        shares = setting in spec.get("same_place", ()) or key in spec.get("same_place", ())
        if spec.get("platform_places"):
            members = platform.split() if platform else list(places)
            for name in members:
                if not shares:
                    places[name] += 1
            rows += _placed(row, platform, members, places)
        else:
            if setting not in spec.get("same_place", ()) and key not in spec.get("same_place", ()):
                place += 1
            rows.append((row, platform, place))
        # (each in the value column, wide enough for a device's name)
        extra += _option_row(row, pitch, [f'<child{attributes([("widget", f"{base}/{key}_label")])}/>',
                                          f'<child{attributes([("widget", f"{base}/{key}_spinner"), ("x", OPTION_VALUE_X)])}/>'],
                             platform)
        extra += _option_label(f"{base}/{key}_label", pitch, OPTION_VALUE_X - 6,
                               [("string_list", f"{base}/labels"), ("string_index", index)])
        extra += _widget(f"{base}/{key}_spinner",
                         [("type", "spinner"), *option_spinner_pairs(pitch),
                          ("strings", "|".join(shown for shown, _ in choices)), ("setting", setting),
                          ("values", "|".join(value for _, value in choices))],
                         ['<on event="created" run="port setting load"/>'])
    # (each category's row: its label, the screen it opens, its help, and the
    # platforms it is for, as a row's: every one's when it names none)
    for index, (label, category_folder, _, *category_platform) in enumerate(spec.get("categories", ())):
        key = category_folder.rsplit("/", 1)[-1]
        row = f"{base}/op_{key}"
        target = f"{PE}/{category_folder}/{SCREENS[category_folder]['screen']}"
        platform = category_platform[0] if category_platform else None
        if spec.get("platform_places"):
            members = platform.split() if platform else list(places)
            for name in members:
                places[name] += 1
            rows += _placed(row, platform, members, places)
        else:
            rows.append((row, platform, place + 1 + index))
        extra += _option_row(row, pitch, [f'<on event="a" open="{target}"/>', f'<on event="start" open="{target}"/>',
                                          '<on event="left_mouse" run="mouse emit accept event"/>',
                                          f'<child widget="{base}/{key}_label"/>'], platform)
        extra += _option_label(f"{base}/{key}_label", pitch, OPTION_ROW_WIDTH,
                               [("string_list", f"{base}/labels"), ("string_index", len(spec["rows"]) + index)])
    extra += _button(f"{base}/button_defaults", 3, ['<on event="a" run="port settings defaults"/>',
                                                    '<on event="start" run="port settings defaults"/>'])
    extra += _button(f"{base}/button_ok", 1, ['<on event="a" run="port settings save" back="true"/>',
                                              '<on event="start" run="port settings save" back="true"/>'])
    extra += _strings(f"{base}/labels", [label for label, *_ in spec["rows"]] +
                      [label for label, *_ in spec.get("categories", ())])
    # (the help of the row whose label is string n is n + 1: the buttons' is 0)
    extra += _strings(f"{base}/help_strings",
                      [""] + [help_text.replace("\n", "\\n") for _, _, _, help_text, *_ in spec["rows"]] +
                      [help_text.replace("\n", "\\n") for _, _, help_text, *_ in spec.get("categories", ())])
    return _screen(folder, spec, rows, ["port settings help"], [], extra)


def _vr_item() -> list:
    """the profile menu's VR Setup item, below About (as its items are)"""
    return _widget(VR_ITEM, [("type", "text"), ("left", 51), ("top", 375), ("width", 232), ("height", 32),
                             ("bitmap", "bitmaps/list_item_bkd"), ("text", "VR SETUP"), ("font", "ui\\large_ui"),
                             ("color", "#FF2896FF"), ("text_x", 13), ("text_y", 5)],
                   [f'<on event="a" open="{PE}/vr_controls/vr_controls_screen"/>',
                    f'<on event="start" open="{PE}/vr_controls/vr_controls_screen"/>',
                    '<on event="left_mouse" run="mouse emit accept event"/>'])


def _settings_text(name: str, pairs: list, inner: list = ()) -> list:
    """a text widget of Settings' (the small font, unless pairs say)"""
    pairs = [("type", "text"), ("controller", 1)] + pairs
    if not any(key == "font" for key, _ in pairs):
        pairs.append(("font", "ui\\small_ui"))
    return _widget(name, pairs, list(inner))


def _settings_platform(rows: list, start: int):
    """a section's platforms: those of its rows (None: every platform)"""
    platforms = set()
    for entry in rows[start + 1:]:
        if entry[0] == SECTION:
            break
        if entry[4] is None:
            return None
        platforms.update(entry[4].split())
    return " ".join(name for name in MENU_PLATFORMS if name in platforms) or None


# the rows in the place of the row before them, each platform having one of
# them at most, or the model's conditions showing one (SETTINGS_ROW_WHEN):
# Window Size in Resolution's, Android's anti-aliasing in the desktop's
SETTINGS_SAME_PLACE = {"window_size", "about_copy", "left_stick_dead_zone_tested", "right_stick_dead_zone_tested", "stick_test_tested", "render_resolution_metalfx", "render_resolution_dlss", "anti_aliasing_msaa", "anti_aliasing_android", "temporal_aa_dlss", "temporal_aa_metalfx", "temporal_aa_dlss_get",
"touch_gyro_sensitivity",
                       "touch_gyro_vertical_sensitivity", "touch_gyro_smoothing"}
# the rows hidden while VR Setup's row is shown (the game in the headset),
# which takes their room: Mouse's Menu Cursor; and Brightness's Gamma, which
# the VR build hides always (their conditions: SETTINGS_ROW_WHEN)
SETTINGS_NOT_IN_VR = {"menu_cursor", "gamma"}
# the settings that take effect when the game starts again, not as they are
# applied (each row's help says so: restart_said); in the model a row of
# one has restart="true", and GOAT Settings shows RESTART by a change waiting
# to it (goat_settings.inc). By setting, as one key may be two settings'.
# (The headset's screens are not model rows: their labels say RESTART.)
SETTINGS_RESTART = {"audio.speaker_render", "audio.crossover_hz", "audio.channels", "audio.buffer_frames",
                    "display.gpu", "game.custom_edition", "input.playstation_kernel_driver", "vr.enabled", "vr.height", "vr.resolution_scale",
                    "vr.refresh_rate", "vr.foveation", "vr.foveation_inset"}


def restart_said(help_text) -> bool:
    """whether a row's help says its setting takes effect when the game
    starts again ("From the next start.", "Takes effect when the game
    restarts."), not a row about something done as the game starts"""
    words = " ".join((help_text or "").split()).lower()
    return bool(re.search(r"\bfrom the next (time the game )?starts?\b|\bwhen the game restarts\b", words))


# a Settings row's conditions, in the model (docs/menu_engine.md), which
# menu_functions.c tests each frame as the page is shown, on either engine
# (settings_rows_conditions): when the row is there, beside its platforms,
# and when it is enabled (else dimmed, its value held where it was, its panel
# still saying why). Their terms: "<key>=<value>", another row's value shown
# (its spinner's); in_game, profile (one being edited), vr (the game in the
# headset), vr_build, linux (a Linux build, not Android's), refresh_rates (fullscreen can set the display's rate),
# displays (more than one display connected),
# vrr_found and vrr_system (platform_vrr_detected's), gyro (a controller's
# gyroscope connected), weapon_held (in a game, a weapon held: Weapon
# Position's THIS WEAPON rows); "!" not, "+" and, a space or.
SETTINGS_ROW_WHEN = {
    # (ABOUT's copy with the GOAT menus, in the stock row's place)
    "about": "!goat_menus", "about_copy": "goat_menus",
    # (a row a GOAT feature adds to a stock page: shown only with the GOAT
    # menus, settings_condition_term's goat_menus)
    "safe_graphics_offer": "goat_menus",
    "perf_overlay_corner": "goat_menus",
    "safe_area": "goat_menus",
    "licenses": "goat_menus",
    # (a row a GOAT feature adds to a stock page: shown only with the GOAT
    # menus, settings_condition_term's goat_menus)
    "menu_sounds": "goat_menus",
    # (a row a GOAT feature adds to a stock page: shown only with the GOAT
    # menus, settings_condition_term's goat_menus)
    "monitor": "goat_menus",
    # (a row a GOAT feature adds to a stock page: shown only with the GOAT
    # menus, settings_condition_term's goat_menus; the stock row, in the same
    # place, without them)
    "left_stick_dead_zone": "!goat_menus", "left_stick_dead_zone_tested": "goat_menus",
    "right_stick_dead_zone": "!goat_menus", "right_stick_dead_zone_tested": "goat_menus",
    "stick_test": "!goat_menus", "stick_test_tested": "goat_menus",
    # (a row a GOAT feature adds to a stock page: shown only with the GOAT
    # menus, settings_condition_term's goat_menus)
    "subtitles_plate": "goat_menus",
    # (#1731's C4: rows pre-PR Settings had for settings config.toml alone set before, GOAT features' on stock
    # pages, shown only with the GOAT menus; the PlayStation driver's on Linux alone, settings_condition_term's linux)
    **{key: "goat_menus" for key in ("alpha_coverage", "smooth_lightmaps", "prepare_shaders", "doppler",
                                     "buffer_frames", "touch_controls", "touch_captions", "touch_aim_assist",
                                     "hide_hud", "unlock_all_levels", "demo_record", "keep_count", "keep_megabytes",
                                     "clip_seconds", "menus", "menu_pictures", "menu_fade", "game_language",
                                     "custom_edition", "console_log")},
    "playstation_kernel_driver": "linux+goat_menus",
    # (#1731's C1: VR's page, GOAT Settings' VR tab's, its link and its rows, the GOAT menus' alone)
    "vr_settings": "goat_menus",
    **{entry[5]: "goat_menus" for entry in VR_SETTINGS_ROWS if entry[0] != SECTION},
    # (Window Size the window's, Resolution fullscreen's and borderless's, in
    # one place; Refresh Rate fullscreen's. GOAT Settings shows all three,
    # those the mode does not use dimmed: GOAT_ROW_ENABLED)
    "resolution": "!mode=windowed goat_menus", "window_size": "mode=windowed goat_menus",
    # (Render Resolution's AUTO where Metal has MetalFX: settings_condition_term's temporal_metalfx)
    # (... and AUTO with NVIDIA's modes where Vulkan has DLSS: temporal_dlss)
    "render_resolution": "!temporal_metalfx+!temporal_dlss", "render_resolution_metalfx": "temporal_metalfx",
    "render_resolution_dlss": "temporal_dlss+!temporal_metalfx",
    "refresh_rate": "mode=fullscreen+refresh_rates goat_menus+refresh_rates",
    "hud_button_style": "high_res_hud=true",
    # (with vsync on the display paces the frames)
    "max_fps": "vsync=false",
    # (the audio mode's row: a GOAT feature on a stock page)
    "propagation": "goat_menus",
    # (the speakers' and the menus' language's rows: settings GOAT Settings shows, on stock pages)
    "channels": "goat_menus", "menu_language": "goat_menus", "menu_scroll_speed": "goat_menus",
    "menu_smooth_scroll": "goat_menus",
    # (the panned render's rows: GOAT features on a stock page)
    "speaker_render": "goat_menus", "crossover_hz": "goat_menus",
    # (the headset's menus have no desktop pointer; the VR build never curves
    # its frames, nor draws through the Panini projection)
    "menu_cursor": "!vr", "gamma": "!vr_build", "color_filter": "!vr_build+goat_menus",
    "color_filter_strength": "!vr_build+goat_menus",
    "panini": "!vr_build", "panini_vertical": "!vr_build",
    # (the VR build draws its eyes in 8 bits)
    "output_depth": "!vr_build",
    # (display.soft_particles: where the renderer draws it, Vulkan's;
    # settings_condition_term's soft_effects)
    "soft_particles": "soft_effects+!vr",
    # (display.temporal_aa: where the renderer upscales, Vulkan's AMD FSR;
    # with NVIDIA DLSS too where the renderer has it, its own row:
    # settings_condition_term's temporal_upscale and temporal_dlss; Metal's
    # MetalFX, temporal_metalfx; not in the headset)
    "temporal_aa": "temporal_upscale+!temporal_dlss+!dlss_addon_offer+!vr", "temporal_aa_dlss": "temporal_dlss+!vr",
    "temporal_aa_metalfx": "temporal_metalfx+!vr",
    # (display.anti_aliasing's best choice marked: a computer's SMAA, the
    # phone's (iOS's) and the headset's MSAA 2x; Android's row its own)
    "anti_aliasing": "computer+!vr", "anti_aliasing_msaa": "!computer vr",
    # (the DLSS add-on's download offered in the Upscaler row, and the add-on
    # on Mods' page once it is installed: settings_condition_term's
    # dlss_addon_offer and dlss_addon_installed)
    "temporal_aa_dlss_get": "temporal_upscale+dlss_addon_offer+!temporal_dlss+!vr",
    "dlss_addon": "dlss_addon_installed+!vr",
    "temporal_aa_sharpness": "temporal_upscale+!vr temporal_metalfx+!vr",
    # (display.frame_generation: where DLSS Frame Generation can run,
    # settings_condition_term's frame_generation_dlss; not in the headset)
    "frame_generation": "frame_generation_dlss+!vr",
    # (the renderer has ray queries: settings_condition_term's ray_queries)
    "shadows": "ray_queries", "ray_traced_lighting": "ray_queries", "experimental": "ray_queries",
    # (the renderer draws display.contact_shadows: settings_condition_term's contact_drawn)
    "contact_shadows": "contact_drawn+!vr",
    # (the Mac's display paces its frames already)
    "low_latency": "!vrr_system",
    # (in a game: not those that would drop it or are the main menu's, nor
    # those whose screens are ui.map's or make a profile)
    "online": "!in_game", "allow_upnp": "!in_game", "join_from_clipboard": "!in_game", "auto": "!in_game",
    "mods": "!in_game", "game_data": "!in_game", "benchmark": "!in_game", "stress_test": "!in_game", "benchmark_pacing": "!in_game",
    "benchmark_map": "!in_game", "benchmark_bots": "!in_game", "benchmark_player": "!in_game",
    "name": "profile+!in_game", "color": "profile+!in_game", "profiles": "profile+!in_game",
    "create_profile": "!profile+!in_game",
    **{key: "gyro" for key in ("gyro_aim", "gyro_sensitivity", "gyro_vertical_sensitivity", "gyro_space",
                               "gyro_smoothing", "gyro_calibrate")},
    "gyro_button": "gyro+gyro_aim=hold gyro+gyro_aim=pause",
    # (the touch controls' gyroscope's, in the controller's rows' place)
    **{key: "!gyro" for key in ("touch_gyro_sensitivity", "touch_gyro_vertical_sensitivity", "touch_gyro_smoothing")},
    **{f"viewmodel_weapon_{name}": "weapon_held" for name in ("x", "y", "z", "pitch", "yaw", "roll", "reset")},
    # (Discord's UNLINK an account linked, or waiting for its code)
    "link_unlink": "discord_linked",
    # (Controller Layouts' ITS BINDINGS: the controller's layout came with them, #1144)
    "layout_bindings": "layout_bindings",
}
SETTINGS_ROW_ENABLED = {
    # (display.shadows "ray_traced" and display.ambient_occlusion's: dimmed
    # while the ray-traced lighting is on, which traces its own shadows and
    # occlusion and draws them as "classic" and "off", their values kept:
    # settings_condition_term's rt_lighting_on, lt_lights.c's
    # lt_lights_pass_chosen)
    "shadows": "!rt_lighting_on", "ambient_occlusion": "!rt_lighting_on",
    # (the flick's time while the flick stick is on)
    "flick_stick_time": "flick_stick=true",
    # (the color filter's strength while a filter is chosen)
    "color_filter_strength": "!color_filter=off",
    # (Low Latency paces frames to the refresh VSync waits for: GOAT Settings
    # dims it while VSync is off, "Only with VSYNC ON."; the stock screen
    # keeps it lit)
    "low_latency": "vsync=true !goat_menus",
    # (macOS's Metal and ProMotion set it: SET BY MACOS; its frame cap only
    # while it is on)
    "vrr": "!vrr_system",
    # (Frame Rate & Sync's Display while more than one display is connected)
    "monitor": "displays",
    "vrr_cap_margin": "vrr=on+!vrr_system vrr=auto+vrr_found+!vrr_system",
    # (Modern aim's tunables only while it aims: input.aim_style, on the
    # Gyro & Flick Stick page: menu_functions.c's aim_modern)
    "modern_aim_acceleration_angle": "aim_modern",
    "modern_aim_acceleration_threshold": "aim_modern",
    # (display.output_depth: the SDR frame's; dimmed while the frame is drawn
    # in HDR, whose half floats are its own: settings_condition_term's
    # hdr_drawn)
    "output_depth": "!hdr_drawn",
    # (display.temporal_aa's AMD FSR, NVIDIA DLSS or MetalFX antialiases in its place,
    # its row on Frame Rate & Sync: d3d8_device.c's anti_aliasing_read,
    # settings_condition_term's temporal_on)
    "anti_aliasing": "!temporal_on", "anti_aliasing_msaa": "!temporal_on", "anti_aliasing_android": "!temporal_on",
    # (the subtitles: MCC's install found, its pack's; the language while
    # they are on: subtitles.c's subtitles_available)
    "subtitles": "mcc_subtitles", "subtitles_language": "mcc_subtitles+subtitles=true",
    # (display.gpu: the renderer found devices to choose from, Vulkan's
    # outside VR, whose headset's runtime gives its own; not the Mac's:
    # settings_condition_term's gpu_choice)
    "gpu": "gpu_choice+!vr",
    # (the headshot indicator's dot is in the high-res reticles: Interface's
    # HIGH-RES HUD, menu_functions.c's high_res_hud_on)
    "headshot_indicator": "high_res_hud_on",
    # (audio.inhouse_prebake: only "inhouse" bakes: settings_condition_term's inhouse_heard;
    # a GOAT feature on a stock page)
    "inhouse_prebake": "inhouse_heard+goat_menus",
}
# Rows GOAT Settings dims while the row they depend on (on the same page) turns them off, the stock pages showing them
# as before: each SETTINGS_ROW_ENABLED's "!goat_menus <condition>"
GOAT_ROW_ENABLED = {
    # (Resolution with the screen fullscreen or borderless, Window Size with
    # it windowed, Refresh Rate fullscreen: all shown, those the mode does not
    # use dimmed)
    "resolution": "!mode=windowed", "window_size": "mode=windowed", "refresh_rate": "mode=fullscreen",
    # (the volumes while the sound is on)
    **{key: "!enabled=false" for key in ("volume", "music_volume", "effects_volume", "dialogue_volume",
                                         "background_volume")},
    # (the gyro's tunables while it aims)
    **{key: "!gyro_aim=off" for key in ("gyro_sensitivity", "gyro_vertical_sensitivity", "gyro_space",
                                        "gyro_smoothing")},
    # (HDR's calibration while HDR is on)
    **{key: "!hdr=off" for key in ("hdr_mode", "hdr_paper_white_nits", "hdr_ui_nits", "hdr_sdr_curve", "hdr_peak_nits",
                                   "hdr_gamut", "hdr_highlight_boost")},
    # (streamer mode's filters while it is on)
    **{key: "!enabled=false" for key in ("slurs", "swearing", "insults")},
    "look_acceleration_time": "!look_acceleration_strength=0",
    "lowered_reticle_amount": "!lowered_reticle=false",
    "overshield_layer_color": "!overshield_effect=false",
    "player_name_scale": "!player_names=none",
    "rumble_strength": "!vibration=false",
    "shield_glow_intensity": "!shield_glow=false",
    "subtitles_plate": "mcc_subtitles+subtitles=true",
    "temporal_aa_sharpness": "!temporal_aa=off",
    # (the weapon's own rows while it is shown)
    **{key: "!viewmodel_visible=false" for key in ("viewmodel_fov", "viewmodel_shield", "weapon_position")},
}
SETTINGS_ROW_ENABLED.update({key: f"!goat_menus {condition}" for key, condition in GOAT_ROW_ENABLED.items()})


def goat_enabled_problems(enabled: dict) -> list:
    """the conditions of GOAT_ROW_ENABLED's kind that a page cannot test: for each row, on each page that has it,
    each term's row (row=value) missing from that page or not a row of choices, or its value none of that row's"""
    problems = []
    for key, condition in enabled.items():
        pages = [page for page in PAGES.values()
                 if any(entry[0] != SECTION and _page_row_key(entry) == key for entry in page["rows"])]
        if not pages:
            problems.append(f"{key}: no page has it")
        for term in (term for alternative in condition.split() for term in alternative.split("+")):
            if "=" not in term:
                continue
            row, value = term.lstrip("!").split("=", 1)
            for page in pages:
                rows = {_page_row_key(entry): entry for entry in page["rows"] if entry[0] != SECTION}
                # (a row of choices: a slider's value is not tested)
                choices = rows[row][2] if row in rows else None
                if not isinstance(choices, list):
                    problems.append(f"{key}: {page['screen']} has no {row} of choices")
                elif value not in {choice[1] for choice in choices}:
                    problems.append(f"{key}: {row} has no {value}")
    return problems


def _settings_row_when(key: str, setting, platform):
    """a Settings row's condition in the model: its platforms, and its
    SETTINGS_ROW_WHEN (a profile's setting's: a profile edited), both"""
    condition = SETTINGS_ROW_WHEN.get(key) or ("profile" if setting and setting.startswith("profile.") else None)
    if not condition:
        return platform
    if not platform:
        return condition
    return " ".join(f"{name}+{term}" for name in platform.split() for term in condition.split())


def goat_only(key: str) -> bool:
    """whether a row is shown only with the GOAT menus (each term of its
    SETTINGS_ROW_WHEN has goat_menus): a row a GOAT feature adds to a stock
    page. The classic engine never shows the GOAT menus, so its pages do not
    place the row (_settings_page), and a page fits without it
    (test_port_settings.py's test_settings_rows_fit)"""
    condition = SETTINGS_ROW_WHEN.get(key)
    return bool(condition) and all("goat_menus" in term.split("+") for term in condition.split())


def _goat_only_section(rows: list, start: int) -> bool:
    """whether a section's rows are all shown only with the GOAT menus
    (goat_only): the classic engine's pages leave it out with them"""
    keys = []
    for entry in rows[start + 1:]:
        if entry[0] == SECTION:
            break
        label, setting, _choices, _help, _platform, *named = entry
        keys.append(named[0] if named else setting.split(".", 1)[1] if setting else
                    re.sub(r"[^a-z0-9]+", "_", label.lower()).strip("_"))
    return bool(keys) and all(goat_only(key) for key in keys)


def segmented(setting, choices) -> bool:
    """whether a row's setting is segmented (SEGMENTED_MOST)"""
    return bool(setting) and isinstance(choices, list) and 2 <= len(choices) <= SEGMENTED_MOST and \
        setting not in SEGMENT_NOT


def segments_width(choices, scale: float = 1, pad: int = SEGMENT_PAD) -> int:
    """the width of each of a segmented row's segments (their words drawn scale times their size: the tall
    layout's text scale at its most; pad either side of them)"""
    return max(SEGMENT_LEAST, math.ceil(max(small_ui_width(shown) for shown, _ in choices) * scale) + 2 * pad)


def text_scale_most(text_scale) -> float:
    """a text scale's ("least most") most, 1 for None"""
    return float(text_scale.split()[1]) if text_scale else 1.0


def _settings_page(folder: str, page: dict, g: SettingsLayout = SETTINGS_CLASSIC) -> list:
    """a tab of Settings, or a page a row opens: the title, the tabs (a
    tab's), the rows under their sections, the panel (the list's
    description), and Defaults, OK and Cancel"""
    base = f"{PE}/{folder}"
    tab = "tab" in page
    kind = "tab" if tab else "page"
    y = g.tab_top if tab else g.page_top
    # (past 16:9: the tall layout's, past; the classic's none)
    gp = past if g.past else (lambda dx=0, dw=0: None)
    # (a tab's title is Settings'; a page's, its own: its widget named as
    # its picture)
    header = SETTINGS_TITLE if tab else f"{base}/header_{page['screen'][:-len('_screen')]}"
    cancel = "port settings cancel" if tab else "port settings page cancel"
    labels, helps, children, extra = [], [page.get("about", "")], [], []
    for index, entry in enumerate(page["rows"]):
        if entry[0] == SECTION:
            # (not placed on the classic engine's page: goat_only; its widgets
            # kept, the tall layout's looks taken from them)
            placed = not (g is SETTINGS_CLASSIC and _goat_only_section(page["rows"], index))
            # (a section's title over its line, which the list passes over:
            # menu_functions.c's settings_rows_pack disables it)
            platform = _settings_platform(page["rows"], index)
            name = f"{base}/section_{index}"
            if labels and placed:
                y += g.section_gap
            if placed:
                children.append(f'<child{attributes([("widget", name), ("x", SETTINGS_ROW_X), ("y", y), ("platform", platform)])}/>')
            extra += _widget(name, [("width", SETTINGS_ROW_WIDTH), ("height", g.section_height),
                                    ("bitmap", g.section_picture), ("platform", platform),
                                    ("wide", wide(-WIDE_HALF, SETTINGS_WIDE_ROWS)),
                                    ("past", gp(-PAST_HALF, SETTINGS_PAST_ROWS))],
                             [f'<child widget="{name}_title"/>'])
            extra += _settings_text(f"{name}_title", [("width", SETTINGS_ROW_WIDTH), ("height", g.section_height),
                                                      ("wide", wide(0, SETTINGS_WIDE_ROWS)),
                                                      ("past", gp(0, SETTINGS_PAST_ROWS)),
                                                      ("string_list", f"{base}/labels"),
                                                      ("string_index", len(labels) or None), ("color", SETTINGS_DIM),
                                                      ("text_x", 2), ("text_y", 1 + (g.section_height - SETTINGS_SECTION_HEIGHT) // 2),
                                                      ("text_scale", g.text_scale)])
            labels.append(entry[1])
            helps.append("")
            y += g.section_step if placed else 0
            continue
        label, setting, choices, help_text, platform, *named = entry
        # (a link's by its label: "ADVANCED GRAPHICS ›", advanced_graphics)
        key = named[0] if named else setting.split(".", 1)[1] if setting else \
            re.sub(r"[^a-z0-9]+", "_", label.lower()).strip("_")
        row = f"{base}/op_{key}"
        # (not placed on the classic engine's page: goat_only; its widgets
        # kept, the tall layout's looks taken from them)
        if not (g is SETTINGS_CLASSIC and goat_only(key)):
            if key in SETTINGS_SAME_PLACE or setting == "display.window_size":
                y -= g.row_step
            children.append(f'<child{attributes([("widget", row), ("x", SETTINGS_ROW_X), ("y", y), ("platform", platform)])}/>')
            y += g.row_step
        status = key in SETTINGS_STATUS_ROWS
        # (a label menu_functions.c writes: no text of a list's, which a text
        # box draws in place of its own; wider, its value narrower and at the
        # values' right end: a host is longer than a label)
        named_row = key in SETTINGS_NAMED_ROWS
        value_x = SETTINGS_SPINNER_X + SETTINGS_SPINNER_WIDTH - SETTINGS_NAMED_VALUE_WIDTH if named_row else \
            SETTINGS_SPINNER_X
        label_text = [] if named_row else \
            [("string_list", f"{base}/labels"), ("string_index", len(labels) or None)]
        # (a spinner of a setting, or of none: a list of choices menu_functions.c
        # reads, Key Bindings' group)
        spun = bool(setting) or isinstance(choices, list)
        label_widget = _settings_text(f"{base}/{key}_label",
                                      [("width", value_x - 4 if spun or status else SETTINGS_ROW_WIDTH - 12),
                                       ("height", g.row_height), *label_text, ("color", SETTINGS_BLUE),
                                       ("text_x", 10), ("text_y", caps_text_y(g.row_height)),
                                       ("wide", wide(0, g.wide_labels if (spun or status) and not named_row
                                                     else SETTINGS_WIDE_ROWS)),
                                       ("past", gp(0, SETTINGS_PAST_LABELS if (spun or status) and not named_row
                                                   else SETTINGS_PAST_ROWS)),
                                       ("text_scale", g.text_scale)])
        row_pairs = [("width", SETTINGS_ROW_WIDTH), ("height", g.row_height),
                     ("flags", "pass_unhandled_to_focused_child"), ("bitmap", g.row_picture),
                     ("color", SETTINGS_BLUE), ("platform", platform),
                     ("wide", wide(-WIDE_HALF, SETTINGS_WIDE_ROWS)), ("past", gp(-PAST_HALF, SETTINGS_PAST_ROWS))]
        if key in CONTROL_COMMAND_ROWS:
            # (Key Bindings' action: its name and its two bindings, in the
            # values' column's halves, menu_functions.c's controls_update
            # writes; A, or a click, takes the next key or button for the
            # binding left and right choose, or the one clicked)
            first, second = CONTROL_BINDINGS_X
            grown = SETTINGS_WIDE_ROWS // 3
            grown_past = SETTINGS_PAST_ROWS // 3
            extra += _widget(row, row_pairs,
                             ['<on event="a" run="controls begin binding"/>',
                              '<on event="start" run="controls begin binding"/>',
                              '<on event="left" run="controls binding slot"/>',
                              '<on event="right" run="controls binding slot"/>',
                              '<on event="left_mouse" run="mouse emit accept event"/>',
                              f'<child widget="{base}/command_label"/>',
                              f'<child widget="{base}/command_binding" x="{first}"/>',
                              f'<child widget="{base}/command_binding_second" x="{second}"/>'])
            if key == "command_1":
                # (on a wide screen the row's extra width shared by the
                # name and the two bindings)
                extra += _settings_text(f"{base}/command_label",
                                        [("width", first - 4), ("height", g.row_height),
                                         ("color", SETTINGS_BLUE), ("text_x", 10),
                                         ("text_y", caps_text_y(g.row_height)), ("wide", wide(0, grown)),
                                         ("past", gp(0, grown_past)), ("text_scale", g.text_scale)])
                for name, moved, moved_past in (("command_binding", grown, grown_past),
                                                ("command_binding_second", 2 * grown, 2 * grown_past)):
                    extra += _settings_text(f"{base}/{name}",
                                            [("width", CONTROL_BINDING_WIDTH), ("height", g.row_height),
                                             ("color", SETTINGS_BLUE), ("align", "center"),
                                             ("text_y", caps_text_y(g.row_height)),
                                             ("text_flags", "no_focus_test"), ("wide", wide(moved, grown)),
                                             ("past", gp(moved_past, grown_past)), ("text_scale", g.text_scale)])
        elif setting and isinstance(choices, Slider):
            # (a slider: its track, the thumb on it, and its number, which
            # menu_functions.c's "port slider ..." set and its page update
            # places and shows; while its number is typed into, Enter is
            # Start and Escape B)
            run = "port slider"
            extra += _widget(row, row_pairs,
                             [f'<on event="left" run="{run} left"/>', f'<on event="right" run="{run} right"/>',
                              f'<on event="a" run="{run} edit"/>', f'<on event="start" run="{run} edit"/>',
                              '<on event="left_mouse" run="mouse emit accept event"/>',
                              f'<child widget="{base}/{key}_label"/>',
                              f'<child widget="{base}/{key}_track" x="{SETTINGS_SPINNER_X}" '
                              f'y="{(g.row_height - SLIDER_TRACK_HEIGHT) // 2}"/>',
                              f'<child widget="{base}/{key}_value" x="{SETTINGS_SPINNER_X + SLIDER_VALUE_X}" '
                              f'y="{(g.row_height - SLIDER_VALUE_HEIGHT) // 2}"/>'])
            extra += label_widget
            extra += _widget(f"{base}/{key}_track", [("controller", 1), ("width", SLIDER_TRACK_WIDTH),
                                                     ("height", SLIDER_TRACK_HEIGHT),
                                                     ("bitmap", f"{SETTINGS}/slider_track"),
                                                     ("wide", wide(g.wide_labels, (SETTINGS_WIDE_ROWS - g.wide_labels))),
                                                     ("past", gp(SETTINGS_PAST_LABELS, SETTINGS_PAST_VALUES))],
                             [f'<child widget="{base}/{key}_thumb"/>'])
            extra += _widget(f"{base}/{key}_thumb", [("controller", 1), ("width", SLIDER_THUMB_WIDTH),
                                                     ("height", SLIDER_TRACK_HEIGHT),
                                                     ("bitmap", f"{SETTINGS}/slider_thumb")], [])
            # (its number in a field's frame, lit while typed into:
            # menu_functions.c's settings_sliders_show)
            extra += _settings_text(f"{base}/{key}_value", [("width", SLIDER_VALUE_WIDTH),
                                                            ("height", SLIDER_VALUE_HEIGHT),
                                                            ("bitmap", f"{SETTINGS}/slider_field"),
                                                            ("color", SETTINGS_BLUE), ("align", "center"),
                                                            ("text_y", caps_text_y(SLIDER_VALUE_HEIGHT)),
                                                            ("text_flags", "no_focus_test"),
                                                            ("wide", wide(SETTINGS_WIDE_ROWS)),
                                                            ("past", gp(SETTINGS_PAST_ROWS))])
        elif spun:
            spinner_arrows = arrows_bounds(g.row_height, 0, SETTINGS_SPINNER_WIDTH)
            segments = segmented(setting, choices)
            # (each segment as wide as the widest; in the tall layout, whose
            # words are larger, each as wide as its own, so that they fit a
            # 16:9 screen's row)
            if not segments:
                segment_widths = []
            elif g.text_scale:
                segment_widths = [segments_width([choice], text_scale_most(g.text_scale), g.segment_pad)
                                  for choice in choices]
            else:
                segment_widths = [segments_width(choices)] * len(choices)
            segment_xs = [SETTINGS_SPINNER_X + sum(segment_widths[:index]) + index * SEGMENT_GAP
                          for index in range(len(segment_widths))]
            extra += _widget(row, row_pairs, [
                f'<child widget="{base}/{key}_label"/>',
                f'<child widget="{base}/{key}_spinner" x="{SETTINGS_SPINNER_X}"/>',
                *(f'<child widget="{base}/{key}_seg{index}" '
                  f'x="{segment_xs[index]}" '
                  f'y="{(g.row_height - g.segment_height) // 2}"/>' for index in range(len(choices) if segments else 0))])
            extra += label_widget
            for index, (shown, _) in enumerate(choices if segments else []):
                extra += _settings_text(f"{base}/{key}_seg{index}",
                                        [("width", segment_widths[index]), ("height", g.segment_height),
                                         ("flags", "keep_ends"), ("bitmap", g.segment_picture),
                                         ("text", shown), ("color", SETTINGS_BLUE), ("align", "center"),
                                         ("text_y", caps_text_y(g.segment_height)), ("text_flags", "no_focus_test"),
                                         ("wide", wide(g.wide_labels)), ("past", gp(SETTINGS_PAST_LABELS)),
                                         ("text_scale", g.text_scale)])
            extra += _widget(f"{base}/{key}_spinner",
                             [("type", "spinner"), ("top", SETTINGS_SPINNER_TOP), ("width", SETTINGS_SPINNER_WIDTH),
                              ("height", g.row_height - 2 * SETTINGS_SPINNER_TOP),
                              ("flags", "pass_unhandled_to_focused_child left_right_tabs_items"),
                              ("strings", "|".join(shown for shown, _ in choices)), ("setting", setting),
                              ("values", "|".join(value for _, value in choices) if setting else None),
                              ("font", "ui\\small_ui"), ("color", SETTINGS_BLUE), ("align", "center"), ("text_y", 0),
                              ("header_bitmap", "bitmaps/arrow_sm_left"), ("footer_bitmap", "bitmaps/arrow_sm_right"),
                              ("header_bounds", spinner_arrows[0]), ("footer_bounds", spinner_arrows[1]),
                              ("wide", wide(g.wide_labels, SETTINGS_WIDE_SPINNER)),
                              ("past", gp(SETTINGS_PAST_LABELS, SETTINGS_PAST_LABELS)), ("text_scale", g.text_scale)],
                             (['<on event="created" run="port setting load"/>'] if setting else []) +
                             # (a segmented row's A, and a click on the row, as its
                             # spinner is hidden: a segment chosen)
                             (['<on event="a" run="port setting segment"/>'] if segments else []))
        else:
            # (a row that opens a page, choices: its screen; run: a function
            # first; none: nothing to open)
            run = named[1] if len(named) > 1 else None
            handlers = list(named[2]) if len(named) > 2 else []
            if choices or run:
                branch = "true" if run == "port settings new profile" else None
                handlers = [f'<on{attributes([("event", event), ("run", run), ("open", choices), ("branch", branch)])}/>'
                            for event in ("a", "start")] + handlers
                handlers.append('<on event="left_mouse" run="mouse emit accept event"/>')
                if branch:
                    handlers.append(f'<conditional widget="{SETTINGS}/settings_creating_profile" if_failed="true"/>')
            # (a status row's value where a spinner's would be)
            value = [f'<child widget="{base}/{key}_value" x="{value_x}" y="2"/>'] if status else []
            # (one left and right step through: a spinner's arrows either
            # side of its value, where a spinner's are)
            arrows = []
            if key in SETTINGS_STEPPED_ROWS:
                arrow_y = int(g.row_height / 2 - ARROW_SM_MIDDLE)
                arrows = [f'<child widget="{SETTINGS}/stepped_left" x="{SETTINGS_SPINNER_X - ARROW_SM_WIDTH}" '
                          f'y="{arrow_y}"/>',
                          f'<child widget="{SETTINGS}/stepped_right" x="{SETTINGS_SPINNER_X + SETTINGS_SPINNER_WIDTH}" '
                          f'y="{arrow_y}"/>']
            extra += _widget(row, row_pairs, handlers + [f'<child widget="{base}/{key}_label"/>'] + value + arrows)
            extra += label_widget
            if status:
                # (as tall as the row below its place, 2 down: a box shorter
                # than its text's line, at the tall rows' text scale, draws
                # nothing of it)
                extra += _settings_text(f"{base}/{key}_value", [("width", SETTINGS_SPINNER_X + SETTINGS_SPINNER_WIDTH -
                                                                 value_x), ("height", g.row_height - 2),
                                                                ("color", SETTINGS_BLUE),
                                                                ("align", "right" if named_row else "center"),
                                                                ("text_y", caps_text_y(g.row_height, 2)),
                                                                ("text_flags", "no_focus_test"),
                                                                ("wide", wide(SETTINGS_WIDE_ROWS) if named_row else
                                                                 wide(g.wide_labels, SETTINGS_WIDE_SPINNER)),
                                                                ("past", gp(SETTINGS_PAST_ROWS) if named_row else
                                                                 gp(SETTINGS_PAST_LABELS, SETTINGS_PAST_LABELS)),
                                                                ("text_scale", g.text_scale)])
        labels.append(label)
        helps.append(help_text)
    lines = []
    lines += _widget(f"{base}/{page['screen']}",
                     [("width", 640), ("height", 480), ("flags", "pass_unhandled_to_focused_child pause_game"),
                      ("bitmap", g.background)],
                     [f'<on event="b" run="{cancel}" back="true"/>',
                      f'<on event="back" run="{cancel}" back="true"/>',
                      *(['<on event="white" run="port settings tab previous"/>',
                         '<on event="black" run="port settings tab next"/>'] if tab else []),
                      # (the search, the menu engine's: SETTINGS_SEARCH)
                      '<on event="y" run="port settings search"/>',
                      f'<child widget="{header}"/>',
                      # (the profile it edits, at the title's right: SETTINGS_PROFILE)
                      f'<child widget="{SETTINGS}/profile"/>',
                      *([f'<child widget="{SETTINGS_TAB_PROMPTS}/tab_prompt_previous" x="{WIDE_MARGIN}" '
                         f'y="{g.tabs_top}"/>',
                         f'<child widget="{SETTINGS_TAB_PROMPTS}/tab_prompt_next" '
                         f'x="{SETTINGS_TABS_RIGHT + 4}" '
                         f'y="{g.tabs_top}"/>'] if tab else []),
                      f'<child widget="{base}/options_menu"/>'])
    if not tab and g.words_title:
        # (its title's words, its picture's: TITLES, or the PC version's
        # picture's)
        lines += tall_title(header, SETTINGS_TALL_TITLES, settings_tall_titles().index(page.get("header", header)))
    elif not tab:
        # (its title's picture its own, or one the PC version has: "header")
        lines += _widget(header, [("controller", 1), ("left", 35), ("top", 11), ("width", 605), ("height", 59),
                                  ("bitmap", page.get("header", header)), ("wide", WIDE_LEFT)], [])
    # (the tabs last: up from the first row, down from the buttons)
    lines += _widget(f"{base}/options_menu",
                     [("type", "column_list"), ("width", 640), ("height", 480),
                      ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                      ("description", f"{SETTINGS}/{kind}_panel")],
                     [f'<data input="{SETTINGS_FUNCTIONS}"/>', *children,
                      f'<child widget="{base}/button_bar" y="{g.bar_y}"/>',
                      *([f'<child widget="{base}/tabs" y="{g.tabs_top}"/>',
                         f'<child widget="{base}/tabs_search" y="{g.tabs_top}"/>'] if tab else [])])
    lines += _widget(f"{base}/button_bar",
                     [("type", "column_list"), ("width", 640), ("height", 28),
                      ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                     [f'<child widget="{base}/button_defaults" x="{WIDE_MARGIN}" y="1"/>',
                      f'<child widget="{base}/button_ok" x="{640 - WIDE_MARGIN - 2 * 128 - 2}" y="1"/>',
                      f'<child widget="{base}/button_cancel" x="{640 - WIDE_MARGIN - 128}" y="1"/>'])
    if tab:
        # (each tab: its name, the current one framed; A or a click opens it)
        items = []
        for index, (other, (tab_x, tab_width)) in enumerate(zip(SETTINGS_TAB_PAGES, settings_tab_places())):
            current = other == folder
            name = f"{base}/tab_{PAGES[other]['screen'][:-len('_screen')]}"
            items.append(f'<child widget="{name}" x="{tab_x}"/>')
            lines += _settings_text(name, [("width", tab_width), ("height", SETTINGS_TAB_HEIGHT),
                                           ("flags", "keep_ends"),
                                           ("wide", wide(wide_spread(index, len(SETTINGS_TAB_PAGES)))),
                                           ("past", gp(past_spread(index, len(SETTINGS_TAB_PAGES)))),
                                           ("bitmap", f"{SETTINGS}/{'tab_current' if current else 'tab'}"),
                                           ("string_list", f"{SETTINGS}/tab_names"), ("string_index", index or None),
                                           ("color", "#FFFFFFFF" if current else SETTINGS_BLUE),
                                           ("align", "center"), ("text_y", caps_text_y(SETTINGS_TAB_HEIGHT))],
                                    ['<on event="a" run="port settings tab"/>',
                                     '<on event="start" run="port settings tab"/>',
                                     '<on event="left_mouse" run="mouse emit accept event"/>'])
        lines += _widget(f"{base}/tabs", [("type", "column_list"), ("width", 640), ("height", SETTINGS_TAB_HEIGHT),
                                          ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")], items)
        # (the same tabs after the search's field, which the menu engine shows
        # in their place: SETTINGS_SEARCH; the field first, at the tabs' left,
        # SEARCH_FIELD_GROWTH wider at 16:9 and the tabs spread over the rest)
        items = [f'<child widget="{SETTINGS}/search_field" x="{SETTINGS_TABS_X}"/>']
        spread = (WIDE_EXTRA - SEARCH_FIELD_GROWTH) / (len(SETTINGS_TAB_PAGES) - 1)
        for index, (other, (tab_x, tab_width)) in enumerate(zip(SETTINGS_TAB_PAGES,
                                                                settings_tab_places(SETTINGS_SEARCH_TABS_X))):
            current = other == folder
            name = f"{base}/search_tab_{PAGES[other]['screen'][:-len('_screen')]}"
            items.append(f'<child widget="{name}" x="{tab_x}"/>')
            lines += _settings_text(name, [("width", tab_width), ("height", SETTINGS_TAB_HEIGHT),
                                           ("flags", "keep_ends"),
                                           ("wide", wide(SEARCH_FIELD_GROWTH - WIDE_HALF + index * spread)),
                                           ("past", gp(past_spread(index, len(SETTINGS_TAB_PAGES)))),
                                           ("bitmap", f"{SETTINGS}/{'tab_current' if current else 'tab'}"),
                                           ("string_list", f"{SETTINGS}/tab_names"), ("string_index", index or None),
                                           ("color", "#FFFFFFFF" if current else SETTINGS_BLUE),
                                           ("align", "center"), ("text_y", caps_text_y(SETTINGS_TAB_HEIGHT))],
                                    ['<on event="a" run="port settings tab"/>',
                                     '<on event="start" run="port settings tab"/>',
                                     '<on event="left_mouse" run="mouse emit accept event"/>'])
        lines += _widget(f"{base}/tabs_search", [("type", "column_list"), ("width", 640),
                                                 ("height", SETTINGS_TAB_HEIGHT),
                                                 ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                         items)
    lines += _button(f"{base}/button_defaults", 3, ['<on event="a" run="port settings defaults"/>',
                                                     '<on event="start" run="port settings defaults"/>'], WIDE_LEFT,
                     gp(-PAST_HALF))
    ok = "port settings ok" if tab else "port settings keep"
    lines += _button(f"{base}/button_ok", 1, [f'<on event="a" run="{ok}" back="true"/>',
                                               f'<on event="start" run="{ok}" back="true"/>'], WIDE_RIGHT,
                     gp(PAST_HALF))
    lines += _button(f"{base}/button_cancel", 2, [f'<on event="a" run="{cancel}" back="true"/>',
                                                   f'<on event="start" run="{cancel}" back="true"/>'], WIDE_RIGHT,
                     gp(PAST_HALF))
    lines += extra
    lines += _strings(f"{base}/labels", labels)
    lines += _strings(f"{base}/help_strings", helps)
    return lines


def _settings_shared(g: SettingsLayout = SETTINGS_CLASSIC) -> list:
    """what every page of Settings shares: its title, the panels, the tabs'
    names, the buttons' words, and the screens that make a profile"""
    gp = past if g.past else (lambda dx=0, dw=0: None)
    if g.words_title:
        lines = tall_title(SETTINGS_TITLE, SETTINGS_TALL_TITLES, settings_tall_titles().index(SETTINGS_TITLE))
    else:
        lines = _widget(SETTINGS_TITLE, [("controller", 1), ("left", 35), ("top", 11), ("width", 605), ("height", 59),
                                         ("bitmap", SETTINGS_TITLE), ("wide", WIDE_LEFT)], [])
    # the profile Settings edits, at the right of its title's band, as Select Profile's band has player 1's
    # (menu_functions.c's settings_profile_text: PROFILE: and its name; a split screen game's player's,
    # PLAYER 2 and its name), past 16:9 at the screen's right as the title is at its left
    lines += _settings_text(f"{SETTINGS}/profile", [("left", SETTINGS_PROFILE_X), ("top", SETTINGS_PROFILE_Y),
                                                    ("width", SETTINGS_PROFILE_WIDTH), ("height", 18),
                                                    ("color", SETTINGS_DIM), ("align", "right"),
                                                    ("text_flags", "no_focus_test"), ("wide", WIDE_RIGHT),
                                                    ("past", gp(PAST_HALF))],
                            ['<data input="port settings profile"/>'])
    for kind, top in (("tab", g.tab_top), ("page", g.page_top)):
        # (menu_functions.c's settings_panel_show fills it in, and shows the
        # Quality row's pictures)
        height = g.panel_bottom - top
        # (a description's children are placed on the screen, not in it)
        left, still_y = SETTINGS_PANEL_X + SETTINGS_PANEL_INSET, top + 52
        children = [f'<child widget="{SETTINGS}/panel_name" x="{left}" y="{top + 12}"/>',
                    f'<child widget="{SETTINGS}/panel_value" x="{left}" y="{top + 26}"/>']
        for index, still in enumerate(("classic", "enhanced")):
            x = SETTINGS_PANEL_X + (SETTINGS_PANEL_WIDTH - 2 * SETTINGS_STILL_WIDTH - SETTINGS_STILL_GAP) // 2 + \
                index * (SETTINGS_STILL_WIDTH + SETTINGS_STILL_GAP)
            children += [f'<child widget="{SETTINGS}/panel_{still}" x="{x}" y="{still_y}"/>',
                         f'<child widget="{SETTINGS}/panel_{still}_frame" x="{x}" y="{still_y}"/>',
                         f'<child widget="{SETTINGS}/panel_{still}_caption" x="{x}" y="{still_y + SETTINGS_STILL_HEIGHT + 2}"/>']
        children += [f'<child widget="{SETTINGS}/panel_picture_{key}" '
                     f'x="{SETTINGS_PANEL_X + (SETTINGS_PANEL_WIDTH - SETTINGS_PICTURE_WIDTH) // 2}" y="{still_y}"/>'
                     for key in SETTINGS_VALUE_PICTURES]
        children += [f'<child widget="{SETTINGS}/panel_text" x="{left}" y="{top + 52}"/>',
                     f'<child widget="{SETTINGS}/panel_note" x="{left}" y="{top + height - 40}"/>',
                     f'<child widget="{SETTINGS}/panel_facts" x="{left}" y="{top + height - 40}"/>',
                     f'<child widget="{SETTINGS}/panel_facts_values" x="{left}" y="{top + height - 40}"/>']
        lines += _widget(f"{SETTINGS}/{kind}_panel",
                         [("controller", 1), ("left", SETTINGS_PANEL_X), ("top", top),
                          ("width", SETTINGS_PANEL_WIDTH), ("height", height), ("flags", "keep_ends"),
                          ("bitmap", g.panel_picture.format(kind=kind)), ("wide", wide(*SETTINGS_WIDE_PANEL)),
                          ("past", gp(PAST_HALF - SETTINGS_PAST_PANEL, SETTINGS_PAST_PANEL))], children)
    # (in a wider panel: its words wider, its pictures in its middle)
    grown, middle = wide(0, SETTINGS_WIDE_PANEL[1]), wide(SETTINGS_WIDE_PANEL[1] / 2)
    grown_past, middle_past = gp(0, SETTINGS_PAST_PANEL), gp(SETTINGS_PAST_PANEL / 2)
    # (the words' box as tall as the panel's room for them: settings_panel_show
    # cuts them to it)
    text_height = 220 if g is SETTINGS_CLASSIC else g.panel_bottom - g.tab_top - 52 - 6
    # (the name and the value wrapped, as many lines as settings_panel_show
    # gives them, SETTINGS_PANEL_NAME_LINES and _VALUE_LINES: a long device's
    # name whole, issue 899; the value SETTINGS_PANEL_VALUE_UNDER_NAME under
    # the name)
    lines += _settings_text(f"{SETTINGS}/panel_name", [("width", SETTINGS_PANEL_WORDS),
                                                      ("height", 18 + SETTINGS_PANEL_NAME_MORE), ("color", SETTINGS_DIM),
                                                      ("wide", grown), ("past", grown_past)])
    lines += _settings_text(f"{SETTINGS}/panel_value", [("width", SETTINGS_PANEL_WORDS),
                                                       ("height", 24 + SETTINGS_PANEL_VALUE_MORE), ("font", "ui\\large_ui"),
                                                       ("color", "#FFFFFFFF"), ("wide", grown), ("past", grown_past)])
    lines += _settings_text(f"{SETTINGS}/panel_text", [("width", SETTINGS_PANEL_WORDS), ("height", text_height), ("color", SETTINGS_BLUE),
                                                      ("wide", grown), ("past", grown_past)])
    lines += _settings_text(f"{SETTINGS}/panel_note", [("width", SETTINGS_PANEL_WORDS), ("height", 40), ("color", SETTINGS_DIM),
                                                      ("wide", grown), ("past", grown_past)])
    # (what the panel's row is: its default, and whether the host decides it
    # online; each fact's name, and its value at the panel's right:
    # menu_functions.c's settings_facts)
    lines += _settings_text(f"{SETTINGS}/panel_facts", [("width", SETTINGS_PANEL_WORDS), ("height", 40),
                                                       ("color", SETTINGS_DIM), ("wide", grown), ("past", grown_past)])
    lines += _settings_text(f"{SETTINGS}/panel_facts_values", [("width", SETTINGS_PANEL_WORDS), ("height", 40),
                                                              ("color", "#FFFFFFFF"), ("align", "right"),
                                                              ("wide", grown), ("past", grown_past)])
    for index, still in enumerate(("classic", "enhanced")):
        lines += _widget(f"{SETTINGS}/panel_{still}", [("controller", 1), ("width", SETTINGS_STILL_WIDTH),
                                                       ("height", SETTINGS_STILL_HEIGHT),
                                                       ("bitmap", f"{SETTINGS}/graphics_{still}"), ("wide", middle), ("past", middle_past)],
                         [])
        lines += _widget(f"{SETTINGS}/panel_{still}_frame", [("controller", 1), ("width", SETTINGS_STILL_WIDTH),
                                                             ("height", SETTINGS_STILL_HEIGHT),
                                                             ("bitmap", f"{SETTINGS}/still_frame"), ("wide", middle), ("past", middle_past)],
                         [])
        lines += _settings_text(f"{SETTINGS}/panel_{still}_caption",
                                [("width", SETTINGS_STILL_WIDTH), ("height", 18),
                                 ("string_list", f"{SETTINGS}/still_captions"), ("string_index", index or None),
                                 ("color", SETTINGS_BLUE), ("align", "center"), ("wide", middle), ("past", middle_past)])
    for key in SETTINGS_VALUE_PICTURES:
        lines += _widget(f"{SETTINGS}/panel_picture_{key}",
                         [("controller", 1), ("width", SETTINGS_PICTURE_WIDTH), ("height", SETTINGS_PICTURE_HEIGHT),
                          ("bitmap", f"{SETTINGS}/pictures_{key}"), ("wide", middle), ("past", middle_past)], [])
    # (making a profile, from CREATE PROFILE: its name asked, as the main
    # menu's items ask it ("new campaign chosen", settings_profile_new), the
    # profile made and edited ("new campaign decision", which edits it for
    # a screen of this name), then back to the page, which shows its rows)
    lines += _widget(f"{SETTINGS}/settings_creating_profile",
                     [("width", 640), ("height", 480), ("flags", "pass_unhandled_to_focused_child no_history"),
                      ("auto_close", 1)],
                     [f'<on event="deleted" run="new campaign decision" open="{SETTINGS}/settings_saving_profile"/>'])
    lines += _widget(f"{SETTINGS}/settings_saving_profile",
                     [("width", 640), ("height", 480), ("flags", "pass_unhandled_to_focused_child no_history"),
                      ("auto_close", 1000), ("auto_close_fade", 500)],
                     ['<on event="b" run="NULL"/>', '<on event="back" run="NULL"/>',
                      '<on event="deleted" run="NULL" back="true"/>',
                      '<child widget="error/warning_creating_player_profile_screen"/>'])
    # (LB and RB, or Q and E while the keyboard and mouse play, either side
    # of the tabs: the HUD's button pictures, display.hud_button_style, or
    # its key caps, ui_widget.c and hud_key_prompts.c; the server browser's
    # and Host Controls' the same, but Settings' its own, which the tall
    # layout moves to a 21:9 screen's edges: SETTINGS_TAB_PROMPTS)
    for folder, moved in ((SETTINGS, False), (SETTINGS_TAB_PROMPTS, True)):
        for name, icon in (("previous", "white"), ("next", "black")):
            lines += _settings_text(f"{folder}/tab_prompt_{name}",
                                    [("width", SETTINGS_TAB_PROMPT_WIDTH), ("height", SETTINGS_TAB_HEIGHT),
                                     ("wide", WIDE_RIGHT if name == "next" else WIDE_LEFT),
                                     ("past", gp(PAST_HALF if name == "next" else -PAST_HALF) if moved else None),
                                     ("text", f"%{icon}-button"), ("color", SETTINGS_BLUE), ("text_x", 2),
                                     ("text_y", caps_text_y(SETTINGS_TAB_HEIGHT))])
    lines += _strings(f"{SETTINGS}/tab_names", [PAGES[folder]["tab"] for folder in SETTINGS_TAB_PAGES])
    lines += _strings(f"{SETTINGS}/tab_about", [PAGES[folder]["about"] for folder in SETTINGS_TAB_PAGES])
    lines += _strings(f"{SETTINGS}/button_help", SETTINGS_BUTTON_HELP["tab"] + SETTINGS_BUTTON_HELP["page"])
    lines += _strings(f"{SETTINGS}/still_captions", ["CLASSIC", "ENHANCED"])
    # (the search's field at the left end of the tabs, the menu engine's
    # (SETTINGS_SEARCH): its magnifying glass, or a controller's Y in its place,
    # and its word where the field is wide enough for it, shown by
    # menu_functions.c's settings_search_field_show; A, or a click, searches)
    search = ['<on event="a" run="port settings search"/>', '<on event="start" run="port settings search"/>',
              '<on event="left_mouse" run="mouse emit accept event"/>']
    lines += _widget(f"{SETTINGS}/search_field",
                     [("controller", 1), ("width", SEARCH_FIELD_WIDTH), ("height", SETTINGS_TAB_HEIGHT),
                      ("flags", "keep_ends"), ("bitmap", f"{SETTINGS}/search_field"),
                      ("wide", wide(-WIDE_HALF, SEARCH_FIELD_GROWTH)), ("past", gp(-PAST_HALF))],
                     search + [f'<child widget="{SETTINGS}/search_icon" x="{SEARCH_ICON_X}" '
                               f'y="{(SETTINGS_TAB_HEIGHT - 16) // 2}"/>',
                               f'<child widget="{SETTINGS}/search_prompt"/>',
                               f'<child widget="{SETTINGS}/search_word"/>'])
    lines += _widget(f"{SETTINGS}/search_icon", [("controller", 1), ("width", 16), ("height", 16),
                                                 ("bitmap", BROWSER_SEARCH_ICON)], [])
    lines += _settings_text(f"{SETTINGS}/search_prompt", [("width", SEARCH_FIELD_WIDTH), ("height", SETTINGS_TAB_HEIGHT),
                                                         ("text", "%y-button"), ("color", SETTINGS_BLUE),
                                                         ("text_x", 3), ("text_y", caps_text_y(SETTINGS_TAB_HEIGHT)),
                                                         ("text_flags", "no_focus_test")])
    lines += _settings_text(f"{SETTINGS}/search_word", [("width", SEARCH_FIELD_WIDTH), ("height", SETTINGS_TAB_HEIGHT),
                                                       ("text", "SEARCH"), ("color", SETTINGS_BLUE),
                                                       ("text_x", SEARCH_WORD_X),
                                                       ("text_y", caps_text_y(SETTINGS_TAB_HEIGHT)),
                                                       ("text_flags", "no_focus_test"),
                                                       ("wide", wide(0, SEARCH_FIELD_GROWTH))])
    # (the titles' words, for the tall layout's slim header)
    lines += _strings(SETTINGS_TALL_TITLES, [TITLES.get(picture) or TALL_TITLE_WORDS[picture]
                                             for picture in settings_tall_titles()])
    # (a stepped row's arrows: SETTINGS_STEPPED_ROWS; their pictures' frames
    # are 16 units square, the arrow at the top left, as a spinner draws them)
    for side in ("left", "right"):
        lines += _widget(f"{SETTINGS}/stepped_{side}", [("controller", 1), ("width", 16),
                                                        ("height", 16), ("bitmap", f"bitmaps/arrow_sm_{side}"),
                                                        ("wide", wide(g.wide_labels if side == "left"
                                                                      else g.wide_labels +
                                                                      SETTINGS_WIDE_SPINNER)),
                                                        ("past", gp(SETTINGS_PAST_LABELS if side == "left"
                                                                    else 2 * SETTINGS_PAST_LABELS))], [])
    return lines


def _settings_search(g: SettingsLayout = SETTINGS_CLASSIC) -> list:
    """Settings' search's screen (SETTINGS_SEARCH): the title, the field typed
    into across the tabs' row, the rows found (made by the menu engine, from
    their own pages' widgets: none here), the groups' crumbs over them, the
    words for none or for more, the panel, and OK and BACK (in a layout's
    geometry: the tall one's, as its rows found are)"""
    base = SETTINGS_SEARCH
    gp = past if g.past else (lambda dx=0, dw=0: None)
    back = "port settings search back"
    lines = _widget(SETTINGS_SEARCH_SCREEN,
                    [("width", 640), ("height", 480), ("flags", "pass_unhandled_to_focused_child pause_game"),
                     ("bitmap", g.background)],
                    [f'<on event="b" run="{back}" back="true"/>', f'<on event="back" run="{back}" back="true"/>',
                     '<on event="y" run="port settings search"/>',
                     f'<child widget="{SETTINGS_TITLE}"/>', f'<child widget="{base}/options_menu"/>'])
    # (the crumbs and the words placed by the engine, menu_engine.c's
    # engine_search_layout; the rows found go before the buttons)
    children = [f'<child widget="{base}/search_field" x="{WIDE_MARGIN}" y="{g.tabs_top}"/>',
                *(f'<child widget="{base}/crumb_{number}" x="{SETTINGS_ROW_X}" y="{g.tab_top}"/>'
                  for number in range(1, SEARCH_CRUMBS + 1)),
                f'<child widget="{base}/search_note" x="{SETTINGS_ROW_X}" y="{g.tab_top}"/>',
                f'<child widget="{base}/button_bar" y="{g.bar_y}"/>']
    lines += _widget(f"{base}/options_menu",
                     [("type", "column_list"), ("width", 640), ("height", 480),
                      ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                      ("description", f"{SETTINGS}/tab_panel")],
                     [f'<data input="{SETTINGS_FUNCTIONS}"/>', *children])
    # (what is typed, after the magnifying glass, across the tabs' row; A, or
    # a click, types into it again)
    edit = ['<on event="a" run="port settings search edit"/>', '<on event="start" run="port settings search edit"/>',
            '<on event="left_mouse" run="mouse emit accept event"/>']
    lines += _settings_text(f"{base}/search_field",
                            [("width", 640 - 2 * WIDE_MARGIN), ("height", SETTINGS_TAB_HEIGHT), ("flags", "keep_ends"),
                             ("bitmap", f"{SETTINGS}/search_field"), ("color", "#FFFFFFFF"),
                             ("text_x", SEARCH_WORD_X), ("text_y", caps_text_y(SETTINGS_TAB_HEIGHT)),
                             ("text_flags", "no_focus_test"), ("wide", wide(-WIDE_HALF, WIDE_EXTRA)),
                             ("past", gp(-PAST_HALF, PAST_EXTRA))],
                            edit + [f'<child widget="{SETTINGS}/search_icon" x="{SEARCH_ICON_X}" '
                                    f'y="{(SETTINGS_TAB_HEIGHT - 16) // 2}"/>'])
    for number in range(1, SEARCH_CRUMBS + 1):
        lines += _widget(f"{base}/crumb_{number}",
                         [("width", SETTINGS_ROW_WIDTH), ("height", g.section_height),
                          ("bitmap", g.section_picture), ("wide", wide(-WIDE_HALF, SETTINGS_WIDE_ROWS)),
                          ("past", gp(-PAST_HALF, SETTINGS_PAST_ROWS))],
                         [f'<child widget="{base}/crumb_title"/>'])
    lines += _settings_text(f"{base}/crumb_title", [("width", SETTINGS_ROW_WIDTH), ("height", g.section_height),
                                                   ("color", SETTINGS_DIM), ("text_x", 2),
                                                   ("text_y", 1 + (g.section_height - SETTINGS_SECTION_HEIGHT) // 2),
                                                   ("text_flags", "no_focus_test"),
                                                   ("wide", wide(0, SETTINGS_WIDE_ROWS)),
                                                   ("past", gp(0, SETTINGS_PAST_ROWS)),
                                                   ("text_scale", g.text_scale)])
    lines += _settings_text(f"{base}/search_note", [("width", SETTINGS_ROW_WIDTH), ("height", g.row_height),
                                                   ("color", SETTINGS_DIM), ("text_x", 10),
                                                   ("text_y", caps_text_y(g.row_height)),
                                                   ("text_flags", "no_focus_test"),
                                                   ("wide", wide(-WIDE_HALF, SETTINGS_WIDE_ROWS)),
                                                   ("past", gp(-PAST_HALF, SETTINGS_PAST_ROWS)),
                                                   ("text_scale", g.text_scale)])
    lines += _widget(f"{base}/button_bar",
                     [("type", "column_list"), ("width", 640), ("height", 28),
                      ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                     [f'<child widget="{base}/button_ok" x="{640 - WIDE_MARGIN - 2 * 128 - 2}" y="1"/>',
                      f'<child widget="{base}/button_back" x="{640 - WIDE_MARGIN - 128}" y="1"/>'])
    lines += _button(f"{base}/button_ok", 1, ['<on event="a" run="port settings keep" back="true"/>',
                                               '<on event="start" run="port settings keep" back="true"/>'], WIDE_RIGHT,
                     gp(PAST_HALF))
    lines += _widget(f"{base}/button_back",
                     [("type", "text"), ("width", 128), ("height", 24), ("bitmap", "bitmaps/text_button_background"),
                      ("text", "BACK"), ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"), ("align", "center"),
                      ("text_y", 2), ("wide", WIDE_RIGHT), ("past", gp(PAST_HALF))],
                     [f'<on event="a" run="{back}" back="true"/>', f'<on event="start" run="{back}" back="true"/>',
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    return lines


SETTINGS_TALL_TITLES = f"{SETTINGS}/tall_titles"


def settings_tall_titles() -> list:
    """the titles' pictures of Settings' tabs and pages, in the order of their words in SETTINGS_TALL_TITLES"""
    pictures = [SETTINGS_TITLE]
    for folder, page in PAGES.items():
        if "tab" not in page:
            picture = page.get("header", f"{PE}/{folder}/header_{page['screen'][:-len('_screen')]}")
            pictures += [picture] if picture not in pictures else []
    return pictures


def tall_widgets() -> list:
    """the widgets of the screens laid out in the tall layout, as they are there (<widget> elements, without a
    <menus>): Settings' tabs and pages (SETTINGS_TALL) and the browsers' (BROWSER_TALL). tools/menu_look.py
    writes their looks in place of ce/'s widgets' of the same names (docs/menu_engine.md, "The tall layout")"""
    lines = []
    for folder, page in PAGES.items():
        lines += _settings_page(folder, page, SETTINGS_TALL)
    # (Settings' footer raised on a touchscreen: tall_foot)
    root = ElementTree.fromstring("<menus>" + "\n".join(lines + _settings_shared(SETTINGS_TALL) +
                                                       _settings_search(SETTINGS_TALL)) + "</menus>")
    tall_foot({element.get("name"): element for element in root.iter("widget")})
    settings = []
    for element in root:
        element.tail = None
        settings.append(ElementTree.tostring(element, encoding="unicode"))
    return settings + _browser_tall_widgets() + _missions_tall_widgets()


def settings_files() -> dict:
    """the files of the port's screens, by their names in ce/"""
    files = {}
    for folder, spec in SCREENS.items():
        files[f"{PE}/{folder}".replace("/", ".") + ".xml"] = _setting_screen(folder, spec)
    for folder, page in PAGES.items():
        files[f"{PE}/{folder}".replace("/", ".") + ".xml"] = _settings_page(folder, page)
    files[SETTINGS.replace("/", ".") + ".xml"] = _settings_shared()
    files[SETTINGS_SEARCH.replace("/", ".") + ".xml"] = _settings_search()
    files[f"{PE}/vr_controls".replace("/", ".") + ".xml"] += _vr_item()
    files[MCC_DOWNLOADS.replace("/", ".") + ".xml"] = _mcc_downloads()
    files[MCC_DOWNLOAD.replace("/", ".") + ".xml"] = _mcc_download()
    return {name: ['<?xml version="1.0" encoding="UTF-8"?>',
                   "<!-- The port's settings screen, in the PC version's style (tools/port_settings.py) -->",
                   "<menus>", *lines, "</menus>", ""] for name, lines in files.items()}


def _mcc_screen(base: str, title: str, text: str, handlers: list, rows: list) -> list:
    """an MCC screen of words and a column of choices (MCC DOWNLOADS, a host's
    MCC map's question): its title, its words (the game's, its input text
    each frame, wrapped to the box), and its choices (name, words, what A
    does, place), each a row of the menus' lists; menu_functions.c's "port
    mcc ... update" shows those that can be chosen and puts the focus on one,
    by its place among the list's children (the words first)"""
    children = [f'<child widget="{base}/description" x="40" y="80"/>'] + \
        [f'<child widget="{base}/{name}" x="{x}" y="{y}"/>' for name, _, _, (x, y) in rows] + \
        [f'<child widget="{base}/title" x="40" y="24"/>']
    lines = _widget(f"{base}/screen", [("type", "column_list"), ("width", 640), ("height", 480),
                                       ("bitmap", "bitmaps/gradient"),
                                       ("flags", "pass_unhandled_to_focused_child up_down_tabs_children")],
                    handlers + children)
    lines += _widget(f"{base}/title", [("type", "text"), ("width", 560), ("height", 40), ("text", title),
                                       ("font", "ui\\large_ui"), ("color", "#FFFFFFFF"),
                                       ("text_flags", "no_focus_test")], [])
    lines += _widget(f"{base}/description", [("type", "text"), ("controller", 1), ("width", 560), ("height", 200),
                                             ("font", "ui\\small_ui"), ("color", "#FFFFFFFF")],
                     [f'<data input="{text}"/>'])
    for name, words, handler, _ in rows:
        lines += _widget(f"{base}/{name}", [("type", "text"), ("width", 250), ("height", 28),
                                            ("bitmap", "bitmaps/list_item_bkd"), ("text", words or None),
                                            ("font", "ui\\large_ui"), ("color", SETTINGS_BLUE), ("align", "center"),
                                            ("text_y", 4)],
                         [f'<on event="a" {handler}/>', f'<on event="start" {handler}/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>'])
    return lines


def _mcc_download() -> list:
    """a host's MCC map this machine does not have (mcc_share.c opens it by its
    name, over the game's join, which goes on behind it): what it is and its
    size, DOWNLOAD FROM HOST, OPEN IN STEAM (its Workshop page, where Steam
    is), OPEN IN BROWSER, and CANCEL (and B)"""
    return _mcc_screen(MCC_DOWNLOAD, "MCC MAP DOWNLOAD", "port mcc share text",
                       ['<on event="b" run="port mcc share cancel"/>',
                        '<on event="back" run="port mcc share cancel"/>',
                        '<on event="deleted" run="port mcc share closed"/>',
                        '<data input="port mcc share update"/>'],
                       [("download", "DOWNLOAD FROM HOST", 'run="port mcc share download"', (195, 300)),
                        ("workshop", "OPEN IN STEAM", 'run="port mcc share workshop"', (195, 334)),
                        ("browser", "OPEN IN BROWSER", 'run="port mcc share browser"', (195, 368)),
                        ("cancel", "CANCEL", 'run="port mcc share cancel"', (195, 402))])


def _mcc_downloads() -> list:
    """Online's MCC PACKAGES' MCC DOWNLOADS: the MCC maps downloaded from
    hosts, one at a time (its name, its size and the space they all take),
    PREVIOUS and NEXT through them, REMOVE SELECTED (asking again first: its
    words are menu_functions.c's, which a text of its own would take the
    place of each frame), and BACK (and B)"""
    return _mcc_screen(MCC_DOWNLOADS, "MCC DOWNLOADS", "port mcc downloads text",
                       ['<on event="created" run="port mcc downloads open"/>',
                        '<on event="b" back="true"/>', '<on event="back" back="true"/>',
                        '<data input="port mcc downloads update"/>'],
                       [("previous", "PREVIOUS", 'run="port mcc downloads previous"', (60, 300)),
                        ("next", "NEXT", 'run="port mcc downloads next"', (330, 300)),
                        ("remove", None, 'run="port mcc downloads remove"', (195, 340)),
                        ("back", "BACK", 'back="true"', (195, 390))])


def replaced(folder: str) -> bool:
    """whether the PC version's folder of widgets is replaced by ours (and
    those below it: the controls' advanced screen, the video test)"""
    return any(folder == path or folder.startswith(f"{path}/")
               for path in [*(f"{PE}/{name}" for name in [*SCREENS, *PAGES]), *REPLACED_FOLDERS])


# ---------- Settings' pictures (tools/ce_menus.py draws them, with the
# titles): the rows' highlight, a section's line, the tabs, the panel, the
# frames of the Quality row's stills, in the redraws' blue and navy

def _rounded(width: float, height: float, inset: float, radius: float, fill: str = "none",
             fill_opacity: float = 1.0, stroke: str = "none", stroke_width: float = 0) -> str:
    return (f'  <rect x="{inset:g}" y="{inset:g}" width="{width - 2 * inset:g}" height="{height - 2 * inset:g}" '
            f'rx="{radius:g}" fill="{fill}" fill-opacity="{fill_opacity:g}" stroke="{stroke}" '
            f'stroke-width="{stroke_width:g}"/>')


def _svg(width: int, height: int, body: list) -> str:
    return "\n".join([f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" '
                      f'viewBox="0 0 {width} {height}">', *body, "</svg>", ""])


def tall_background_svg(footer_height: int = TALL_FOOTER) -> str:
    """the tall layout's background (TALL_BACKGROUND), as bitmaps/gradient is drawn (4 wide, repeated across;
    its 512 rows the screen's 480 and room under them): the slim header's band, dark, its line under it, the
    gradient's body to the footer's line, and the footer's band, as bitmaps/gradient's are (footer_height: the
    footer's, its touch picture's raised by TALL_FOOT_LIFT)"""
    footer = 480 - footer_height
    return "\n".join([
        '<svg xmlns="http://www.w3.org/2000/svg" width="4" height="512" viewBox="0 0 4 512">', "<defs>",
        f'<linearGradient id="g0" gradientUnits="userSpaceOnUse" x1="0" y1="{TALL_BAND + 1}" x2="0" y2="{footer}">',
        '  <stop offset="0.00000" stop-color="#072852" stop-opacity="0.69"/>',
        '  <stop offset="0.20562" stop-color="#062247" stop-opacity="0.69"/>',
        '  <stop offset="0.70562" stop-color="#030e1b" stop-opacity="0.69"/>',
        '  <stop offset="1.00000" stop-color="#02060c" stop-opacity="0.689"/>', "</linearGradient>", "</defs>",
        f'<rect x="0" y="0" width="4" height="{TALL_BAND}" fill="#020a16" fill-opacity="0.82"/>',
        f'<rect x="0" y="{TALL_BAND}" width="4" height="1" fill="#36afff"/>',
        f'<rect x="0" y="{TALL_BAND + 1}" width="4" height="{footer - TALL_BAND - 1}" fill="url(#g0)"/>',
        f'<rect x="0" y="{footer}" width="4" height="1" fill="#2896ff"/>',
        f'<rect x="0" y="{footer + 1}" width="4" height="{480 - footer - 1}" fill="#000000" fill-opacity="0.696"/>',
        "</svg>", ""])


def settings_pictures() -> list:
    """(bitmap name, [(SVG, width, height)] for its frames) of Settings'
    pictures"""
    row_w, row_h = SETTINGS_ROW_WIDTH, SETTINGS_ROW_HEIGHT
    tab_w, tab_h = SETTINGS_TAB_WIDTH, SETTINGS_TAB_HEIGHT
    still_w, still_h = SETTINGS_STILL_WIDTH, SETTINGS_STILL_HEIGHT
    radius, rim = SETTINGS_STILL_RADIUS, SETTINGS_STILL_RIM
    pictures = [
        # (a row: nothing, and while chosen the option_bkds redraw's framed
        # bar)
        (f"{SETTINGS}/row", [(_svg(row_w, row_h, []), row_w, row_h),
                             (_svg(row_w, row_h, [_rounded(row_w, row_h, 1, 8, "#002244", 0.9, "#2299ff", 2)]),
                              row_w, row_h)]),
        (f"{SETTINGS}/section", [(_svg(row_w, SETTINGS_SECTION_HEIGHT, [
            f'  <rect x="0" y="{SETTINGS_SECTION_HEIGHT - 1.5:g}" width="{row_w}" height="1" fill="#2995ff" '
            'fill-opacity="0.45"/>']), row_w, SETTINGS_SECTION_HEIGHT)]),
        (f"{SETTINGS}/tab", [(_svg(tab_w, tab_h, []), tab_w, tab_h),
                             (_svg(tab_w, tab_h, [_rounded(tab_w, tab_h, 1, 8, "#002244", 0.9, "#2299ff", 2)]),
                              tab_w, tab_h)]),
        (f"{SETTINGS}/tab_current",
         [(_svg(tab_w, tab_h, [_rounded(tab_w, tab_h, 1, 8, "#0a2a5a", 0.75, "#2299ff", 2)]), tab_w, tab_h),
          (_svg(tab_w, tab_h, [_rounded(tab_w, tab_h, 1, 8, "#0d3a7a", 0.9, "#8cc8ff", 2)]), tab_w, tab_h)]),
        # (a segmented row's segment: nothing, and the one chosen framed as the
        # current tab is; its ends kept at the segment's width)
        (f"{SETTINGS}/segment",
         [(_svg(SEGMENT_LEAST, SEGMENT_HEIGHT, []), SEGMENT_LEAST, SEGMENT_HEIGHT),
          (_svg(SEGMENT_LEAST, SEGMENT_HEIGHT, [_rounded(SEGMENT_LEAST, SEGMENT_HEIGHT, 1, 8, "#0a2a5a", 0.75,
                                                         "#2299ff", 2)]), SEGMENT_LEAST, SEGMENT_HEIGHT)]),
    ]
    # (the search's field: a navy field in a blue rim, as the slider's number's
    # and the browsers' searches' are; lit while it has the focus. Its ends
    # kept as it is drawn wider: keep_ends)
    search_w = SEARCH_FIELD_WIDTH
    pictures.append((f"{SETTINGS}/search_field", [
        (_svg(search_w, tab_h, [_rounded(search_w, tab_h, 1, 8, "#000e23", 0.9, "#2995ff", 1.5)]), search_w, tab_h),
        (_svg(search_w, tab_h, [_rounded(search_w, tab_h, 1, 8, "#0d3a7a", 0.95, "#8cc8ff", 2)]), search_w, tab_h)]))
    # (a slider's track, a groove in the redraws' navy and blue rim, and its
    # thumb, a blue tab)
    track_w, track_h, thumb_w = SLIDER_TRACK_WIDTH, SLIDER_TRACK_HEIGHT, SLIDER_THUMB_WIDTH
    pictures.append((f"{SETTINGS}/slider_track", [(_svg(track_w, track_h, [
        f'  <rect x="1" y="{track_h / 2 - 2.5:g}" width="{track_w - 2}" height="5" rx="2.5" fill="#000e23" '
        'fill-opacity="0.9" stroke="#2995ff" stroke-width="1"/>']), track_w, track_h)]))
    pictures.append((f"{SETTINGS}/slider_thumb", [(_svg(thumb_w, track_h, [
        _rounded(thumb_w, track_h, 1, 2.5, "#8cc8ff", 1.0, "#2299ff", 1.5)]), thumb_w, track_h)]))
    # (its number's field, as the CE text fields are framed: a navy box with
    # a blue rim; typed into, a brighter rim and field. No line under the
    # number: the field is too short for one clear of the rim, which it
    # thickened into a step along the bottom)
    field_w, field_h = SLIDER_VALUE_WIDTH, SLIDER_VALUE_HEIGHT
    pictures.append((f"{SETTINGS}/slider_field", [
        (_svg(field_w, field_h, [_rounded(field_w, field_h, 2, 3, "#000e23", 0.9, "#2995ff", 1.5)]),
         field_w, field_h),
        (_svg(field_w, field_h, [_rounded(field_w, field_h, 2, 3, "#0d3a7a", 0.95, "#8cc8ff", 1.5)]),
         field_w, field_h)]))
    for kind, top in (("tab", SETTINGS_TOP), ("page", PAGE_TOP)):
        height = SETTINGS_PANEL_BOTTOM - top
        # (list_field's framed panel: a navy field, a blue rim)
        pictures.append((f"{SETTINGS}/{kind}_panel", [(_svg(SETTINGS_PANEL_WIDTH, height, [
            _rounded(SETTINGS_PANEL_WIDTH, height, 1, 9.5, "#000e23", 0.88, "#2995ff", 2)]),
            SETTINGS_PANEL_WIDTH, height)]))
    # (the tall layout's: its rows', sections', segments' and panels' at its
    # sizes; its background, TALL_BACKGROUND, is with the browsers' pictures)
    tall = SETTINGS_TALL
    tall_row, tall_section, tall_segment = tall.row_height, tall.section_height, tall.segment_height
    pictures += [
        (tall.row_picture, [(_svg(row_w, tall_row, []), row_w, tall_row),
                            (_svg(row_w, tall_row, [_rounded(row_w, tall_row, 1, 8, "#002244", 0.9, "#2299ff", 2)]),
                             row_w, tall_row)]),
        (tall.section_picture, [(_svg(row_w, tall_section, [
            f'  <rect x="0" y="{tall_section - 1.5:g}" width="{row_w}" height="1" fill="#2995ff" '
            'fill-opacity="0.45"/>']), row_w, tall_section)]),
        (tall.segment_picture,
         [(_svg(SEGMENT_LEAST, tall_segment, []), SEGMENT_LEAST, tall_segment),
          (_svg(SEGMENT_LEAST, tall_segment, [_rounded(SEGMENT_LEAST, tall_segment, 1, 8, "#0a2a5a", 0.75,
                                                       "#2299ff", 2)]), SEGMENT_LEAST, tall_segment)]),
    ]
    for kind, top in (("tab", tall.tab_top), ("page", tall.page_top)):
        # (and on a touchscreen the footer's lift shorter: tall_foot)
        for name, height in ((tall.panel_picture.format(kind=kind), tall.panel_bottom - top),
                             (touch_picture(tall.panel_picture.format(kind=kind)),
                              tall.panel_bottom - top - TALL_FOOT_LIFT)):
            pictures.append((name, [(_svg(SETTINGS_PANEL_WIDTH, height, [
                _rounded(SETTINGS_PANEL_WIDTH, height, 1, 9.5, "#000e23", 0.88, "#2995ff", 2)]),
                SETTINGS_PANEL_WIDTH, height)]))
    pictures.append((f"{SETTINGS}/still_frame", [
        (_svg(still_w, still_h, [_rounded(still_w, still_h, rim / 2, radius - rim / 2, stroke="#1d4f8a",
                                          stroke_width=rim)]), still_w, still_h),
        (_svg(still_w, still_h, [_rounded(still_w, still_h, 1, radius - 1, stroke="#2995ff", stroke_width=2)]),
         still_w, still_h)]))
    return pictures


# the stills the Quality row's panel shows (port/assets/menus/stills, made as
# NON_HANDDRAWN.md says): bitmap name, file, width and height in the menu's
# units, and what it is
SETTINGS_STILLS = [
    (f"{SETTINGS}/graphics_classic", "stills/graphics_classic.png", SETTINGS_STILL_WIDTH, SETTINGS_STILL_HEIGHT,
     "Quality CLASSIC (`display.graphics = \"classic\"`)"),
    (f"{SETTINGS}/graphics_enhanced", "stills/graphics_enhanced.png", SETTINGS_STILL_WIDTH, SETTINGS_STILL_HEIGHT,
     "Quality ENHANCED (`display.graphics = \"enhanced\"`)"),
]
# a picture for each value of these rows (by their keys), in the panel as
# their row is chosen (menu_functions.c's settings_panel_show): each value's
# file (port/assets/menus/stills), in the row's order, and what each file is
SETTINGS_PICTURE_WIDTH, SETTINGS_PICTURE_HEIGHT = 160, 100
_FOV_PICTURES = (["stills/fov_default.png"] * 4 + ["stills/fov_100.png"] * 5 + ["stills/fov_130.png"] * 9)
SETTINGS_VALUE_PICTURES = {
    "fov": _FOV_PICTURES,
    "viewmodel_fov": None,
    "anti_aliasing": ["stills/aa_off.png", "stills/aa_smaa.png", "stills/aa_smaa.png"] + ["stills/aa_msaa.png"] * 2,
    "anti_aliasing_msaa": ["stills/aa_off.png", "stills/aa_smaa.png", "stills/aa_smaa.png"] + ["stills/aa_msaa.png"] * 2,
    "anti_aliasing_android": ["stills/aa_off.png", "stills/aa_smaa.png", "stills/aa_smaa.png",
                              "stills/aa_msaa.png", "stills/aa_msaa.png"],
    "render_resolution": ["stills/render_xbox.png", "stills/aa_smaa.png"] + ["stills/aa_msaa.png"] * 4,
    "high_res_hud": ["stills/hud_high_res.png", "stills/hud_game.png"],
    "hud_button_style": ["stills/buttons_classic.png", "stills/buttons_gems.png", "stills/buttons_dark_gems.png"],
    "hdr_mode": ["stills/fov_default.png", "stills/hdr_punchy.png"],
}
del SETTINGS_VALUE_PICTURES["viewmodel_fov"]
SETTINGS_PICTURE_FILES = {
    "stills/fov_default.png": "Field of view DEFAULT (`display.fov = 0`); HDR mode FAITHFUL",
    "stills/fov_100.png": "Field of view 100, for 95 to 115",
    "stills/fov_130.png": "Field of view 130, for 120 to 160",
    "stills/aa_off.png": "Anti-aliasing OFF, close on an edge (each pixel twice its size)",
    "stills/aa_smaa.png": "Anti-aliasing SMAA (and FXAA), the same; render resolution FULL",
    "stills/aa_msaa.png": "Anti-aliasing MSAA 4X (and MSAA's others, and render resolution above 100%), the same",
    "stills/render_xbox.png": "Render resolution XBOX 640X480, the same edge, its pixels as drawn",
    "stills/hud_high_res.png": "High-res HUD ON: the health and shields meters, close",
    "stills/hud_game.png": "High-res HUD OFF, the same",
    "stills/hdr_punchy.png": "HDR mode PUNCHY, approximately: the DEFAULT scene lifted in SDR, as no SDR picture can "
                             "show HDR",
    "stills/buttons_classic.png": "Button style CLASSIC: A, B, X and Y, the HUD's own pictures "
                                  "(port/assets/buttons), not a screenshot",
    "stills/buttons_gems.png": "Button style GEMS, the same",
    "stills/buttons_dark_gems.png": "Button style DARK GEMS, the same",
}
# NON_HANDDRAWN.md's words for them (tools/ce_menus.py)
SETTINGS_STILLS_MADE = [
    "Settings' Quality row shows these two small screenshots of the game, the same view drawn by each preset",
    "(`port/assets/menus/stills`). They are this port's own drawing of the game: a local",
    "Slayer game on Blood Gulch (`debug.network_test = \"local:bloodgulch:slayer\"`, `debug.random_seed = 7`,",
    "four bots), the same frame of each run captured offscreen by the macOS build at 1600x1200",
    "(`debug.screenshot_every`), cropped to 16:10, scaled to 288x180 (the menus' copies 264x165, three times their",
    "size in the menu) and",
    "reduced to 96 colors for size. The pictures of other rows' values are made the same way at the frame 12 s",
    "into the game with the setting set, 320x200 (twice their size in the menu), reduced to 64 colors: the whole",
    "view, or a part of it at 1:1 or larger. The menus ship them with their corners cut round, and the others'",
    "framed (`ce/port/stills`, tools/ce_menus.py's `rounded_still`).",
]


# ---------- multiplayer (PLAN.md section 11)

MT = "main_menu/multiplayer_type_select"
# (the campaign's screens: _campaign_menu)
CAMPAIGN = "main_menu/campaign"

# strings added to the PC version's lists: (at, strings) of each list. Slayer's
# kills to win goes up to 500, for big games (the Xbox editor's are
# source/interface/ui_widget.c's kills_to_win_extra_strings): the values,
# and their helps after the five of its own (its helps are the rows' values'
# in turn: menu_functions.c's gametype_option_help)
SLAYER_EDIT = "main_menu/settings_select/multiplayer_setup/playlist_edit/slayer_edit"
PLAYER_EDIT = "main_menu/settings_select/multiplayer_setup/player_options_edit"
# (its rows, the PC version's, in order: ce_menus.py moves them 27 apart)
PLAYER_OPTIONS_ROWS = ['number_of_lives', 'maximum_health', 'shields', 'respawn_time', 'respawn_time_growth', 'odd_man_out', 'invisible_players', 'suicide_penalty']
# the vehicle sets' PC set (game_engine.h's VARIANT_VEHICLE_SET_PC), between
# GUN TURRETS and CUSTOM (menu_functions.c's VEHICLE_PRESET_PC), and its help
# among the sets' (its rows' values' in turn: gametype_option_help)
VEHICLE_EDIT = "main_menu/settings_select/multiplayer_setup/vehicle_options_edit"
# the gametype's VEHICLE RIDING (vehicle_riding.c), a row of the vehicle
# options (_vehicle_options_extras), and its help (its values' in turn:
# gametype_option_help)
VEHICLE_RIDING_HELP = "Players standing on a vehicle are carried by it.\\nOff: as the original game, riders slide off."
AIM_ASSIST_HELP = [
    "Players keep their current mouse aim assist setting.",
    "Disable mouse aim assist for mouse/keyboard players.\\nController and touch aim assist are unchanged.",
]
# the host's shield effects, for every player of a network game
# (network_shield_effects.c): their words, then their helps
SHIELD_EFFECTS = ['STOCK', 'GLOW', 'LIGHT SHOW', 'OVERSHIELD', 'GLOW+OVERSHIELD', 'SHOW+OVERSHIELD',
                  "PLAYERS' OWN"]
SHIELD_EFFECTS_HELP = [
    "Everyone sees the stock game's shields and\\novershield, whatever their own settings.",
    "Everyone's shields light their surroundings as\\nthey flare.",
    "Everyone's shields light their surroundings as\\nthey flare, three times as far (Light Show).",
    "For everyone, the overshield rises up the body\\nand stays lit, in its own color.",
    "For everyone, shields light their surroundings,\\nand the overshield rises and stays lit.",
    "For everyone, Light Show's shield glow, and the\\novershield rising and staying lit.",
    "Not synced: each player sees the shield effects\\nof their own Video Setup settings.",
]

# OpenCE's gametypes' options (port/linux/game/game_modes.c), a screen of the
# gametype editor's (menu_functions.c's "mp profile init opence options"): the
# mode and Hardcore, then the mode's own rows, which menu_functions.c's
# gametype_option_help shows (op_inf_ for Infection, op_gg_ for Gun Game)
# below them; a row's values are menu_functions.c's gametype_options'
PLAYLIST_EDIT = "main_menu/settings_select/multiplayer_setup/playlist_edit"
OPENCE_EDIT = "main_menu/settings_select/multiplayer_setup/opence_options_edit"
OPENCE_ROWS = [
    ("oce_mode", "MODE:", ["NONE", "SWAT", "INFECTION", "GUN GAME", "ROYALE"], [
        "The game type's own rules.",
        "No shields, and a shot to the head kills. Slayer only.",
        "Humans killed join the zombies, who win when\\nno human is left. Team Slayer only.",
        "Each kill gives the next weapon; a kill with the\\nlast wins. Free for all Slayer only.",
        "Squads of two, no respawns: the last squad alive\\nwins. Free for all Slayer, GOAT H1 games only."]),
    ("oce_hardcore", "HARDCORE:", ["OFF", "ON"], [
        "The motion sensor and aim assist as the game\\ntype has them.",
        "No motion sensor, no aim assist, and a kill\\nrestores the killer's health and shields."]),
    ("inf_zombies", "FIRST ZOMBIES:", ["1", "2", "3", "4", "8", "16"],
     ["The zombies chosen when the round starts\\n(a human is always left)."] * 6),
    ("inf_speed", "ZOMBIE SPEED:", ["100%", "110%", "125%", "150%", "175%", "200%"],
     ["How fast zombies move, of a human's speed."] * 6),
    ("inf_damage", "SKULL DAMAGE:", ["100%", "150%", "200%", "250%"],
     ["The damage of a zombie's skull's melee."] * 4),
    ("inf_respawn", "ZOMBIE RESPAWN:", ["1 SECOND", "3 SECONDS", "5 SECONDS", "10 SECONDS", "15 SECONDS",
                                        "30 SECONDS"],
     ["How long a dead zombie waits to respawn."] * 6),
    ("inf_countdown", "COUNTDOWN:", ["NONE", "5 SECONDS", "10 SECONDS", "15 SECONDS", "30 SECONDS"],
     ["How long the round waits, once two players are\\nalive, before the first zombies are chosen."] * 5),
    ("inf_shields", "ZOMBIE SHIELDS:", ["OFF", "ON"],
     ["Zombies have no shields.", "Zombies have shields, as humans do."]),
    ("gg_order", "WEAPON ORDER:", ["STRONGEST FIRST", "WEAKEST FIRST", "RANDOM"], [
        "From the rocket launcher to the pistol.", "From the pistol to the rocket launcher.",
        "In an order the host draws for each game."]),
    ("gg_melee", "MELEE DEMOTES:", ["OFF", "ON"], [
        "A melee kill takes nothing from the victim.",
        "A melee kill takes the victim back a weapon."]),
    ("br_bleed", "BLEED OUT:", ["10 SECONDS", "20 SECONDS", "30 SECONDS", "45 SECONDS", "60 SECONDS"],
     ["How long a downed player crawls before they are\\nout, unless their squadmate revives them."] * 5),
    ("br_revive", "REVIVE TIME:", ["1 SECOND", "2 SECONDS", "3 SECONDS", "5 SECONDS"],
     ["How long a squadmate holds Action beside a\\ndowned player to revive them."] * 4),
    ("br_gulag", "RECLAIMER:", ["OFF", "ON"], [
        "A player who dies is out.",
        "A player who dies fights a 1v1 in the Reclaimer,\\nonce, to come back."]),
]
OPENCE_ITEM = f"{PLAYLIST_EDIT}/playlist_edit_opence_item"
# the game's name, as players read it (#1031), and the editor's row and
# header for these rules (its widgets keep their opence_ names)
GOAT_H1 = "GOAT H1"
OPENCE_OPTIONS = f"{GOAT_H1} OPTIONS"

# Capture the Flag's KILLS SCORE and KILLS PER CAPTURE (game_engine_ctf.c)
# and King of the Hill's MULTI-HILL (game_engine_king.c), OpenCE's (#467):
# rows after each editor's own (_gametype_rules_extras), with their labels
# after the PC version's and their helps before TIME LIMIT's (STRING_INSERTS),
# and TIME LIMIT moved below them (ce_menus.py's CHILD_OFFSETS). Each screen:
# its rows (each its key, its label, its spinner's words and their helps;
# menu_functions.c's gametype_options give their values), its list, where
# the first row goes, the index of its first label and of TIME LIMIT's first
# help, and the PC version's look of its rows, which differs: the prefix of
# its labels' and spinners' names (op_ and var_ have the key alone), its
# labels' width and its spinners' words' offset
CTF_EDIT = f"{PLAYLIST_EDIT}/ctf_edit"
KOTH_EDIT = f"{PLAYLIST_EDIT}/koth_edit"
CTF_KILLS_PER_CAPTURE = (5, 10, 15, 20, 25, 30, 40, 50, 75, 100)
GAMETYPE_RULES_EXTRAS = {
    CTF_EDIT: {"list": "ctf_options_menu", "labels": "ctf_labels", "helps": "cap_ctf", "y": 223,
               "label_index": 6, "help_index": 17, "prefix": "", "label_width": 320, "text_y": 4, "rows": [
        ("kills_score", "KILLS SCORE:", ["YES", "NO"], [
            "Each kill scores a point for the killer's team (a\\nbetrayal takes one away), and each capture is "
            "worth\\nKills per Capture. The limit is in captures.",
            "Only flag captures score."]),
        ("kills_per_capture", "KILLS PER CAPTURE:", [str(points) for points in CTF_KILLS_PER_CAPTURE], [
            f"With Kills Score on, each flag capture is worth\\n{points} points (a kill is worth 1)."
            for points in CTF_KILLS_PER_CAPTURE]),
    ]},
    KOTH_EDIT: {"list": "koth_options_menu", "labels": "koth_labels", "helps": "cap_koth", "y": 163,
                "label_index": 3, "help_index": 9, "prefix": "koth_", "label_width": 300, "text_y": None, "rows": [
        ("multi_hill", "MULTI-HILL:", ["OFF", "2", "3", "4", "5"], [
            "There will be only one Hill at a time.",
            "There will be two Hills at once. Holding either one\\nscores.",
            "There will be three Hills at once. Holding any of\\nthem scores.",
            "There will be four Hills at once. Holding any of\\nthem scores.",
            "There will be five Hills at once. Holding any of\\nthem scores."]),
    ]},
}
# (the rows' step, the PC version's)
GAMETYPE_RULES_STEP = 30

STRING_INSERTS = {
    # (the gametype editor's GOAT H1 OPTIONS' words, after the PC version's:
    # menu_functions.c's playlist_edit_description)
    f"{PLAYLIST_EDIT}/playlist_edit_list_extended_dsc_text": [(8, [
        f"Choose the rules of {GOAT_H1}'s\\ngametypes: SWAT, Infection,\\nGun Game and Hardcore.\\nThis gametype:"])],
    f"{PLAYER_EDIT}/player_options_labels": [(8, ["AIM ASSIST:", "SHIELD EFFECTS:"])],
    f"{PLAYER_EDIT}/cap_player_options": [(28, AIM_ASSIST_HELP + SHIELD_EFFECTS_HELP)],
    # (Teamplay Options' voice chat and vote kick rows, after its own:
    # TEAMPLAY_ROWS)
    f"{TEAMPLAY_EDIT}/teamplay_options_labels": [(3, [label for _, label, *_ in TEAMPLAY_EXTRA_ROWS])],
    f"{TEAMPLAY_EDIT}/cap_teamplay_options": [(10, [text for *_, helps in TEAMPLAY_EXTRA_ROWS for text in helps])],
    f"{SLAYER_EDIT}/var_kills_to_win": [(5, ["75", "100", "150", "200", "250", "500"])],
    # (Capture the Flag's and King of the Hill's rows: GAMETYPE_RULES_EXTRAS)
    **{f"{folder}/{screen['labels']}": [(screen["label_index"], [label for _, label, *_ in screen["rows"]])]
       for folder, screen in GAMETYPE_RULES_EXTRAS.items()},
    **{f"{folder}/{screen['helps']}": [(screen["help_index"], [text for *_, helps in screen["rows"]
                                                               for text in helps])]
       for folder, screen in GAMETYPE_RULES_EXTRAS.items()},
    f"{VEHICLE_EDIT}/var_vehicle_set": [(8, ["PC"])],
    f"{VEHICLE_EDIT}/vehicle_options_labels": [(9, ["VEHICLE RIDING:"])],
    f"{VEHICLE_EDIT}/cap_vehicle_options": [(17, [
        "Every vehicle the map places will spawn, as in\\nHalo PC.",
    ]), (7, [VEHICLE_RIDING_HELP] * 2)],
    f"{SLAYER_EDIT}/cap_slayer": [(11, [
        "Seventy-five kills to win. Settle in for a long\\nfight.",
        "A hundred kills to win. Made for big games.",
        "A hundred and fifty kills to win. Only a crowded\\nserver gets there.",
        "Two hundred kills to win. Bring friends. Lots of\\nthem.",
        "Two hundred and fifty kills to win.",
        "Five hundred kills to win. You'll be here a while.",
    ])],
}


# a custom loadout's weapons (game_engine.h's _loadout_weapon_*)
LOADOUT_WEAPONS = ["NONE", "RANDOM", "ASSAULT RIFLE", "PISTOL", "SHOTGUN", "SNIPER RIFLE", "ROCKET LAUNCHER",
                   "PLASMA PISTOL", "PLASMA RIFLE", "NEEDLER"]


def LOADOUT_HELPS(slot: str) -> list:
    """the helps of a custom loadout's weapon's values"""
    helps = [f"No {slot} weapon.", f"A random {slot} weapon, of those the map has,\\neach time you spawn."]
    for weapon in LOADOUT_WEAPONS[2:]:
        helps.append(f"Everyone spawns with a {weapon.lower()} as their {slot}\\nweapon (where the map has one).")
    return helps


STRING_OVERRIDES.update({
    # (plain names: LOCAL NETWORK for the PC version's LAN, JOIN BY LINK,
    # the two co-ops by how they are played, and the bots' game: _bots)
    f"{MT}/multiplayer_options": ["JOIN GAME", "CREATE GAME", "INTERNET", "LOCAL NETWORK", "JOIN BY LINK",
                                  "EDIT GAMETYPES", "SERVER BROWSER", "SPLIT-SCREEN CO-OP", "ONLINE CO-OP",
                                  "PLAY WITH BOTS"],
    # (the items' in the list's order: menu_functions.c's description of
    # the item chosen)
    f"{MT}/multiplayer_option_descriptions": [
        "Every public game on the\\nInternet. Press A to see\\nthem all.",
        "Games on your Wi-Fi or local\\nnetwork.",
        "Join a friend's game with the\\ninvite link they send you, or\\na Discord invite.",
        "Host a game on the Internet.\\nFriends join with your invite\\nlink.",
        "Host a game for players on\\nyour Wi-Fi or local network.",
        "Play the campaign together\\nover the Internet: friends\\njoin with your invite link.",
        "Play the campaign with a\\nfriend on this screen.\\nPlayer 2 uses a controller.",
        "Play Slayer against computer\\nplayers, alone or with\\nfriends on this screen.",
        "Make your own gametypes:\\nthe rules, weapons and\\nvehicles, kept for next time.",
    ],
    # (and the port's own gametypes, port/linux/game/game_modes.c, by the
    # game's name: GOAT_H1)
    "main_menu/gametype_select/var_gametype_banks": ["STANDARD", GOAT_H1, "CUSTOM"],
    # (the PC's weapon sets, then the Xbox's NO GRENADES: menu_functions.c's
    # gametype_options maps them to the engine's)
    "main_menu/settings_select/multiplayer_setup/item_options_edit/item_options_labels": ["INFINITE GRENADES:", "WEAPON SET:", "VEHICLE SET:", "STARTING EQUIPMENT:",
                                  "VEHICLE RESPAWN TIME:", "LOADOUT:", "PRIMARY WEAPON:", "SECONDARY WEAPON:",
                                  "MAP WEAPONS:"],
    # (the helps of each option's values in turn: menu_functions.c's
    # gametype_option_help)
    "main_menu/settings_select/multiplayer_setup/item_options_edit/cap_item_options": [
        "Everyone has a limitless supply of grenades, which\\nmakes for loud, explosive and occasionally messy fun.",
        "Each player can only carry up to 4 grenades of each\\ntype at any given time.",
        "The map will contain whatever weapons the designers\\nplaced on it.",
        "All the weapons on the map will be replaced by\\npistols.",
        "All the weapons on the map will be replaced by\\nassault rifles and plasma rifles.",
        "All the weapons on the map will be replaced by\\nplasma weapons.",
        "The guns on the map will be replaced by weapons\\nwith sniper scopes.",
        "Sniper rifles and pistols will not appear on the map.",
        "All the weapons on the map will be replaced by\\nrocket launchers.",
        "All the weapons on the map will be replaced by\\nshotguns.",
        "All the weapons on the map are only effective at\\nshort ranges.",
        "There are no weapons on the map that were made in\\nCovenant sweat shops.",
        "Only weapons made by the Covenant will appear\\nin the map.",
        "The flamethrower and fuel rod gun will not appear\\nin the map.",
        "Only the most devastating and dangerous of weapons\\nwill appear in the map.",
        "The map's weapons, without any grenades.",
        "You will start the game with the weapon set that the \\nmap designers custom tailored for it.",
        "Use the generic starting weapons across all maps.",
        "The map's weapons appear where its designers\\nplaced them.",
        "No weapons appear on the map: with a loadout of\\nNONE and NONE, melee and grenades only.",
        "The weapons follow the weapon set above.",
        "Everyone starts with the primary and secondary\\nweapons below; the map's weapons are its own.",
        *LOADOUT_HELPS("primary"),
        *LOADOUT_HELPS("secondary"),
    ],
    "main_menu/settings_select/multiplayer_setup/item_options_edit/var_weapon_set": [
        "NORMAL", "PISTOLS", "RIFLES", "PLASMA WEAPONS", "SNIPER", "NO SNIPING", "ROCKET LAUNCHERS", "SHOTGUNS",
        "SHORT RANGE", "HUMAN", "COVENANT", "CLASSIC", "HEAVY WEAPONS", "NO GRENADES"],
})

# which of STRING_OVERRIDES' strings say what one of the PC version's own
# says: its index in the PC version's list, or None (the port's own). A map
# in another language than English has those in its language (map=,
# menu_tags.c's map_strings); the inserted strings (STRING_INSERTS) are the
# port's own, the rest of their lists the PC version's
OVERRIDE_ORIGINALS = {
    f"{PE}/profile_edit_descriptions": [0, None, None, None, None, None, None, 7, None, None],
    f"{MT}/multiplayer_options": [0, 1, 2, None, None, 5, None, None, None, None],
    f"{MT}/multiplayer_option_descriptions": [None] * 9,
    "main_menu/gametype_select/var_gametype_banks": [0, None, 2],
    "main_menu/settings_select/multiplayer_setup/item_options_edit/item_options_labels": [0, 1, 2, 3, 4] + [None] * 4,
    # (the first's note that infinite grenades work only with 4 players or
    # fewer is left out: not so here)
    "main_menu/settings_select/multiplayer_setup/item_options_edit/cap_item_options":
        [None] + list(range(1, 15)) + [None, 15, 16] + [None] * 24,
    "main_menu/settings_select/multiplayer_setup/item_options_edit/var_weapon_set": list(range(13)) + [None],
}

# the map lists' first row: SINGLEPLAYER, MULTIPLAYER, CUSTOM SINGLEPLAYER or
# CUSTOM MULTIPLAYER maps (_map_kind)
MAP_KIND_CHOOSER = "main_menu/new_select/list_item_0_map_kind"

# Multiplayer's panel's counts: the digits' bitmap (tools/ce_menus.py's
# Art.digits), a frame's size in units and the digits' height, white
STATUS_DIGITS = f"{MT}/status_digits"
DIGIT_SIZE = (26, 36)
DIGIT_CAP = 28
# (the space either side of a digit in its frame, which it is made smaller to keep)
DIGIT_MARGIN = 0.5
DIGIT_COLOR = (0xFF, 0xFF, 0xFF, 255)
# a game's ping as bars, a frame each: not measured (grey), poor (one, red),
# fair (two, yellow), good (three, green): menu_functions.c's PING_GOOD and
# PING_FAIR
PING_BARS = f"{MT}/ping_bars"
# the browsers' rows' star (menu_functions.c's browser_row_star): its widget
# and bitmap, whose frames are none, a favorite (gold), a favorite offline
# (grey) and the outline a click on the row focused stars (Lucide's star,
# port/assets/icons/lucide)
LUCIDE = Path(__file__).resolve().parent.parent / "port/assets/icons/lucide"
FAVORITE_STAR_WIDGET = f"{MT}/join_game/server_item_favorite"
FAVORITE_STAR = f"{MT}/join_game/favorite_star"
FAVORITE_STAR_STYLES = [None, ("#E8C547", "#E8C547"), ("#7F8A99", "#7F8A99"), ("none", "#2896FF")]
# the digits of a count (to 999), and the games BEST FOR YOU names
STATUS_DIGIT_PLACES = 3
BEST_GAMES = 3
PING_BAR_COLORS = [None, "#E86A5A", "#E8C547", "#5ED38C"]


# Multiplayer's rows, closer than the PC version's 33 units for Create
# Game's ONLINE CO-OP, SPLIT-SCREEN CO-OP and PLAY WITH BOTS: each item's
# and header's place (x, y) in the list, then the line and EDIT GAMETYPES
# below them, the highlight inside the description panel's bottom curve
# (tools/ce_menus.py's CHILD_OFFSETS)
MULTIPLAYER_ROW_STEP = 28
MULTIPLAYER_ROWS = {
    name: (-32 if name in ("multiplayer_type_join_item", "multiplayer_type_create_item") else 0,
           78 + MULTIPLAYER_ROW_STEP * index)
    for index, name in enumerate([
        "multiplayer_type_join_item", "multiplayer_type_join_internet_item", "multiplayer_type_join_lan_item",
        "multiplayer_type_join_direct_item", "multiplayer_type_create_item", "multiplayer_type_create_internet_item",
        "multiplayer_type_create_lan_item", "multiplayer_type_online_coop_item", "multiplayer_type_coop_item",
        "multiplayer_type_create_bots_item"])}
# (the screen's line, in the PC version's line's place: the hub's, over
# EDIT GAMETYPES, _hub: its list's items HUB_LIST_STEP apart, its sections
# HUB_SECTION_GAP, EDIT GAMETYPES HUB_GAMETYPES_GAP under the line, to keep
# clear of the footer)
MULTIPLAYER_LINE_PLACE = (28, 375)
HUB_LIST_STEP = 27
HUB_SECTION_GAP = 6
HUB_GAMETYPES_GAP = 6
# the screen's children for one platform only (tools/ce_menus.py): the
# computer's list and its line (the hub's, in the PC version's places:
# WIDGET_PATCHES' swap), the touchscreen's tiles in their place (_touch_hub)
CHILD_PLATFORMS = {
    (f"{MT}/multiplayer_type_select_screen", f"{MT}/hub/hub_list"): "pointer",
    (f"{MT}/multiplayer_type_select_screen", f"{MT}/hub/hub_divider"): "pointer",
}
MULTIPLAYER_GAMETYPES_PLACE = (0, 370)

# changes to the PC version's widgets (by our names): attributes set, all
# their handlers replaced, children added, game data inputs added
WIDGET_PATCHES = {
    # The host returns here after a round with no menu history. Back must
    # reopen the main menu when it closes the last screen, as the lobby does.
    f"{MT}/connected/connected_map_select_wrapper": {"set": {
        "flags": "pass_unhandled_to_focused_child pause_game main_menu_if_no_history tag_controller_index force_handle_mouse",
    }, "handlers": [
        # (B goes up out of an MCC collection's folder first: menu_functions.c's mcc_host_back)
        '<on event="b" run="port mcc host folder back"/>',
        '<on event="back" run="port mcc host folder back"/>',
    ]},
    # (CAMPAIGN opens the port's Campaign menu, CONTINUE, CHOOSE MISSION and
    # CO-OP, and a new profile's campaign its difficulties, of the first
    # mission: _campaign_menu, _difficulties)
    "main_menu/main_menu_item_load_camp": {"handlers": [
        f'<on event="{event}" run="new game if no plyr profiles" label="load_campaign" '
        f'open="{CAMPAIGN}/campaign_screen" branch="true"/>' for event in ("a", "start")] +
        ['<on event="left_mouse" run="mouse emit accept event"/>']},
    "main_menu/new_campaign_saving_profile": {"handlers": [
        '<on event="b" run="NULL"/>', '<on event="back" run="NULL"/>',
        f'<on event="deleted" run="NULL" open="{CAMPAIGN}/difficulty_screen"/>']},
    # (Settings opens its first tab at once, with a profile or without one:
    # menu_functions.c's settings_begin)
    "main_menu/main_menu_item_settings": {"handlers": [
        f'<on event="{event}" run="port settings begin" open="{PE}/video_settings/video_settings_screen"/>'
        for event in ("a", "start")] + ['<on event="left_mouse" run="mouse emit accept event"/>']},
    # (in the headset, VR TUTORIAL above the first: _training; 2V2 after
    # MULTIPLAYER: _doubles)
    "main_menu/main_menu_select_list": {"insert_before": {
        "main_menu/main_menu_item_load_camp": [
            f'<child widget="main_menu/main_menu_item_training" x="{TRAINING_ITEM_PLACE[0]}" '
            f'y="{TRAINING_ITEM_PLACE[1]}" platform="vr"/>'],
        "main_menu/main_menu_item_settings": [
            f'<child widget="main_menu/main_menu_item_doubles" x="{DOUBLES_ITEM_PLACE[0]}" '
            f'y="{DOUBLES_ITEM_PLACE[1]}"/>']}},
    # (Quit's game data input notes the main menu shown, over which the
    # update question opens: _update)
    "main_menu/main_menu_item_quit_game": {"inputs": ["port update question"]},
    # (the gametype's VEHICLE RIDING, under RESPAWN TIME: _vehicle_options_extras)
    f"{VEHICLE_EDIT}/vehicle_options_menu": {"insert_before": {
        f"{VEHICLE_EDIT}/op_team": [f'<child widget="{VEHICLE_EDIT}/op_vehicle_riding" x="54" y="100"/>']}},
    f"{PLAYER_EDIT}/player_options_menu": {"insert_before": {
        f"{PLAYER_EDIT}/player_button_bar": [
            f'<child widget="{PLAYER_EDIT}/op_aim_assist" x="54" y="289"/>',
            f'<child widget="{PLAYER_EDIT}/op_shield_effects" x="54" y="316"/>']}},
    # (its rows 27 apart, not 30, so that ten fit above the help, which keeps
    # the three lines some have: ce_menus.py's CHILD_OFFSETS)
    f"{PLAYER_EDIT}/player_options_help": {"set": {"top": 345, "height": 60}},
    # (the gametype editor's OPENCE OPTIONS, after its own rows: _opence_options)
    f"{PLAYLIST_EDIT}/edit_playlist_select_list": {
        "insert_before": {f"{PLAYLIST_EDIT}/playlist_edit_button_bar": [f'<child widget="{OPENCE_ITEM}"/>']},
        "inputs": ["port playlist edit desc"]},
    # (the gametype editor left with changes not saved: B, Back and CANCEL ask
    # first, the hand-written question, screens/save_changes.xml; with
    # nothing changed they go back as before: menu_functions.c's
    # edit_leave_ask)
    f"{PLAYLIST_EDIT}/gametype_edit_screen": {"handlers": [
        '<on event="created" run="close if not editing profile"/>',
        '<on event="b back" run="port edit leave" open="screens/save_changes"/>']},
    # (Step 1's BACK: the gametype's type's words and picture, not the PC
    # version's SAVE CHANGES question's: gametype_select_description)
    f"{PLAYLIST_EDIT}/game_type_select/gametype_select_list": {"inputs": ["port gametype select desc"]},
    # (its panel's picture: the gametype's own, as Game Options' list shows
    # it (game_type_select's rules_options, a frame for each game type),
    # whichever row has the focus; the PC version's pictures of the rows
    # have no redraw. Its icon (up to 172 units wide and high, from the
    # frame's top) in the middle of the panel, above the words:
    # menu_functions.c's playlist_edit_description)
    f"{PLAYLIST_EDIT}/playlist_edit_ext_desc_pic": {"set": {
        "bitmap": f"{PLAYLIST_EDIT}/game_type_select/rules_options",
        "left": 307, "top": 82, "width": 256, "height": 190}},
    # (the profile settings' picture: on Gamepad Setup's row, the profile's
    # button settings, BITMAP_FRAMES; menu_functions.c's
    # profile_gamepad_layout)
    f"{PE}/profile_edit_extended_desc_pic": {"inputs": ["port gamepad layout preview"]},
    # (straight to their screens: no "checking for updates" dialog, which
    # asked the PC version's servers)
    f"{MT}/multiplayer_type_join_internet_item": {"set": {"string_index": 6}, "handlers": [
        f'<on event="a" run="mp type set mode" open="{MT}/join_game/join_game_screen"/>',
        f'<on event="start" run="mp type set mode" open="{MT}/join_game/join_game_screen"/>',
        '<on event="left_mouse" run="mouse emit accept event"/>',
    ]},
    f"{MT}/multiplayer_type_create_internet_item": {"handlers": [
        '<on event="a" run="join controller to mp game"/>',
        f'<on event="a" run="mp type set mode" open="{MT}/connected/connected_map_select_wrapper"/>',
        '<on event="left_mouse" run="mouse emit accept event"/>',
    ]},
    f"{MT}/multiplayer_type_join_direct_item": {"children": [f'<child widget="{MT}/invite_note"/>'], "handlers": [
        f'<on event="a" run="mp type set mode" open="{MT}/join_game/join_game_screen"/>',
        f'<on event="start" run="mp type set mode" open="{MT}/join_game/join_game_screen"/>',
        '<on event="left_mouse" run="mouse emit accept event"/>',
    ]},
    # (Multiplayer's panel: _multiplayer_status, filled each frame; the menu
    # stops its own looking for games as it closes)
    f"{MT}/multiplayer_type_list_ext_desc": {"children": [
        f'<child widget="{MT}/{name}"/>' for name in [
            "multiplayer_status", "multiplayer_status_detail", "online_now_label",
            *[f"online_{count}_{digit}" for count in ("games", "players") for digit in range(STATUS_DIGIT_PLACES)],
            "online_games_label", "online_players_label", "best_label",
            *[f"best_{row}_{part}" for row in range(BEST_GAMES) for part in ("name", "about", "players", "ping")]]]},
    f"{MT}/multiplayer_type_join_lan_item": {"children": [f'<child widget="{MT}/item_note"/>']},
    # (PARTY, then REFRESH, beside Back: _party, _multiplayer_status)
    f"{MT}/multiplayer_type_button_bar": {"set": {"flags": "pass_unhandled_to_focused_child left_right_tabs_items "
                                                           "anchor_right"}, "insert_before": {
        "common_button_back": [f'<child widget="{MT}/multiplayer_button_party" x="250" y="1"/>',
                               f'<child widget="{MT}/multiplayer_button_refresh" x="380" y="1"/>']}},
    # (the computer's list Multiplayer's own, in Settings' look, and its
    # line over EDIT GAMETYPES: _hub; the right trigger, R on the keyboard,
    # looks for the games again)
    f"{MT}/multiplayer_type_select_screen": {"handlers": [
        '<on event="created" run="mp type menu initialize"/>',
        '<on event="deleted" run="port multiplayer status end"/>',
        '<on event="right_trigger" run="port multiplayer refresh"/>'], "swap": {
        f"{MT}/multiplayer_type_select_list": f"{MT}/hub/hub_list", "main_menu/blueline": f"{MT}/hub/hub_divider",
    }, "children": [f'<child widget="{MT}/hub/touch/hub_list" platform="touch"/>']},
    f"{MT}/header_multiplayer": {"set": {"flags": "anchor_left", "wide": WIDE_LEFT}},
    # (the list's headers, which the touchscreen's list shows too, at its rows'
    # left edge)
    f"{MT}/multiplayer_type_join_item": {"set": {"flags": "anchor_left"}},
    f"{MT}/multiplayer_type_create_item": {"set": {"flags": "anchor_left"}},
    # (Co-op, after Create Game's: _coop; then PLAY WITH BOTS: _bots)
    f"{MT}/multiplayer_type_select_list": {"inputs": ["port multiplayer status"], "insert_before": {
        f"{MT}/multiplayer_type_gametypes_item": [
            f'<child widget="{MT}/{name}" y="{MULTIPLAYER_ROWS[name][1]}"/>'
            for name in ("multiplayer_type_online_coop_item", "multiplayer_type_coop_item",
                         "multiplayer_type_create_bots_item")],
    }},
    # (the Map screen's and New Game's lists: SINGLEPLAYER or MULTIPLAYER
    # maps, the first row's chooser's (_map_kind); B on the Map screen goes
    # from a co-op level's difficulties back to the level, else out of the
    # screen: menu_functions.c's map list)
    f"{MT}/mp_map_select/mp_map_select_list_2": {"swap": {"main_menu/new_select/list_item_0": MAP_KIND_CHOOSER},
                                                 "handlers": [
        '<on event="created" run="mp level list initialize"/>',
        '<on event="deleted" run="mp level list dispose"/>',
        f'<on event="custom_activation" run="mp level select" open="{MT}/connected/gametype_select_screen_wrapper"/>',
        '<on event="b" run="port map list back"/>',
        '<on event="back" run="port map list back"/>',
    ]},
    # (B goes up out of an MCC collection's folder first, on either list's
    # screen: menu_functions.c's mcc_solo_back and mcc_host_back)
    "main_menu/solo_level_select/solo_level_select_list": {
        "swap": {"main_menu/new_select/list_item_0": MAP_KIND_CHOOSER}, "handlers": [
            '<on event="created" run="initialize sp level list solo"/>',
            '<on event="deleted" run="dispose sp level list"/>',
            '<on event="custom_activation" run="solo level set map" '
            'open="main_menu/difficulty_select/difficulty_select_list_screen"/>',
            '<on event="b" run="port mcc solo folder back"/>',
            '<on event="back" run="port mcc solo folder back"/>',
        ]},
    "main_menu/solo_level_select/solo_level_select_screen": {"handlers": [
        '<on event="b" run="port mcc solo folder back"/>',
        '<on event="back" run="port mcc solo folder back"/>',
    ]},
    f"{MT}/mp_map_select/mp_map_select_screen": {"handlers": [
        '<on event="created" run="net server defer start"/>',
        '<on event="b" run="port mcc host folder back"/>',
        '<on event="back" run="port mcc host folder back"/>',
    ]},
    # (their descriptions: the port's, _map_description)
    # (Item Options' loadout rows, over its buttons)
    "main_menu/settings_select/multiplayer_setup/item_options_edit/item_options_menu": {"insert_before": {
        "main_menu/settings_select/multiplayer_setup/item_options_edit/item_button_bar": [
            f'<child widget="main_menu/settings_select/multiplayer_setup/item_options_edit/op_map_weapons" x="54" y="163"/>',
            f'<child widget="main_menu/settings_select/multiplayer_setup/item_options_edit/op_loadout" x="54" y="193"/>',
            f'<child widget="main_menu/settings_select/multiplayer_setup/item_options_edit/op_primary_weapon" x="54" y="223"/>',
            f'<child widget="main_menu/settings_select/multiplayer_setup/item_options_edit/op_secondary_weapon" x="54" y="253"/>',
        ]}},
    # (Teamplay Options' FORCE TEAM SPAWNS, then its voice chat and vote kick
    # rows, Server Setup's only, over its buttons: _teamplay_options_extras)
    f"{TEAMPLAY_EDIT}/teamplay_options_menu": {"insert_before": {
        f"{TEAMPLAY_EDIT}/teamplay_button_bar": [
            f'<child widget="{TEAMPLAY_EDIT}/op_{key}" x="54" y="{163 + TEAMPLAY_STEP * index}"/>'
            for index, (key, *_) in enumerate(TEAMPLAY_EXTRA_ROWS)]}},
    f"{TEAMPLAY_EDIT}/teamplay_options_help": {"set": {"top": TEAMPLAY_HELP_TOP,
                                                       "height": 414 - TEAMPLAY_HELP_TOP}},
    # (Capture the Flag's and King of the Hill's rows, before TIME LIMIT,
    # which King of the Hill's list has of Capture the Flag's:
    # _gametype_rules_extras)
    **{f"{folder}/{screen['list']}": {"insert_before": {f"{CTF_EDIT}/op_time_limit": [
        f'<child widget="{folder}/op_{key}" x="54" y="{screen["y"] + GAMETYPE_RULES_STEP * index}"/>'
        for index, (key, *_) in enumerate(screen["rows"])]}}
       for folder, screen in GAMETYPE_RULES_EXTRAS.items()},

    # (VR Setup, below About, in VR only: _vr_item)
    f"{PE}/profile_edit_select_list": {"insert_before": {
        f"{PE}/profile_edit_button_bar": [f'<child widget="{VR_ITEM}" platform="vr"/>']}},
    # (the PC's Vehicles row's Start opened Item Options)
    "main_menu/settings_select/multiplayer_setup/playlist_edit/playlist_edit_vehicles_list_item": {"handlers": [
        '<on event="a" open="main_menu/settings_select/multiplayer_setup/vehicle_options_edit/vehicle_options_screen"/>',
        '<on event="start" open="main_menu/settings_select/multiplayer_setup/vehicle_options_edit/vehicle_options_screen"/>',
        '<on event="left_mouse" run="mouse emit accept event"/>',
    ]},
}

# frames added after a PC bitmap's (by our names): (the Xbox map's bitmap,
# its frame, the size drawn at, where in the widget). The profile settings'
# picture gets the Xbox's Controller Setup's pictures of its five button
# settings (its first four frames are the thumbstick settings'), which show
# 512 by 235 of their 512 by 512: drawn at 279 wide, in the middle of the
# picture's 279 by 202
XBOX_CONTROLLER_PICTURES = f"ui\\shell\\{PE.replace('/', chr(92))}\\controller_edit\\config_controller"
BITMAP_FRAMES = {
    f"{PE}/profile_options": [(XBOX_CONTROLLER_PICTURES, 4 + preset, 279, 279, 0, 34) for preset in range(5)],
}

# the titles this port has that the PC version has not, set as its headers
# are (port/assets/menus/port_svg): bitmap name, text
TITLES = {
    f"{PE}/vr_controls/header_vr_controls": "VR CONTROLS",
    f"{PE}/vr_display/header_vr_display": "VR DISPLAY",
    "main_menu/mods/header_mods": "MODS",
    f"{TRAINING}/header_training": "VR TUTORIAL",
    f"{MT}/join_game/header_server_browser": "SERVER BROWSER",
    f"{MT}/join_game/header_direct_link": "JOIN BY LINK",
    f"{MT}/join_game/header_local_network": "LOCAL NETWORK",
    f"{MT}/join_game/header_password": "PASSWORD",
    f"{MT}/lobby/header_lobby": "GAME LOBBY",
    f"{MT}/coop/header_player_2": "PLAYER 2 PROFILE",
    f"{MT}/lobby/header_add_player": "ADD PLAYER",
    "main_menu/campaign/header_campaign": "CAMPAIGN",
    "main_menu/campaign/header_missions": "CHOOSE MISSION",
    **SETTINGS_TITLES,
}


def title_backdrop(width: float) -> str:
    """a header's dark backdrop, as the PC headers' redraws have it, for text
    width units wide (the text is set over it in OpenCE: ce_menus.py)"""
    return "\n".join([
        '<svg xmlns="http://www.w3.org/2000/svg" width="512" height="64" viewBox="0 0 512 64">',
        "  <defs>",
        '    <filter id="soft" filterUnits="userSpaceOnUse" x="-60" y="-60" width="632" height="184">',
        '      <feGaussianBlur stdDeviation="14.23 13.06"/>', "    </filter>",
        '    <mask id="cut" maskUnits="userSpaceOnUse" x="0" y="0" width="512" height="64">',
        '      <rect width="512" height="59" fill="#fff"/>', "    </mask>", "  </defs>",
        '  <g mask="url(#cut)">',
        f'    <rect x="29.08" y="28.05" width="{width + 28:.2f}" height="40.95" fill="#021931" fill-opacity="0.893" '
        'filter="url(#soft)"/>',
        "  </g>", "</svg>", ""])


# the in-game pause menu's box, taller for the buttons this port adds
# (menu_tags.c's pause_patch: SETTINGS, and the host's END GAME): the
# pausebox5 redraw's rounded box (ui-svg-handmade/shell/bitmaps), drawn to
# hold each number of rows, one frame each. The rows are the campaign's
# pause menu's (issue 690): the first PAUSE_BOX_ROWS_TOP below the box's
# top, 27 high at the PC version's pitch (30), the legends
# PAUSE_BOX_LEGENDS_GAP under the last and PAUSE_BOX_LEGENDS_BOTTOM above the
# box's bottom, as the Xbox's campaign box of four rows (159 high) has them
# (menu_tags.c's pause_box_height)
PAUSE_BOX_BUTTONS = [3, 4]
PAUSE_BOX_ROWS_TOP, PAUSE_BOX_ROW_PITCH, PAUSE_BOX_ROW_HEIGHT = 9, 30, 27
PAUSE_BOX_LEGENDS_GAP, PAUSE_BOX_LEGENDS_BOTTOM = 14, 25
# the line over the footer the legends are in, and the header's under it
PAUSE_BOX_DIVIDER = 0.75


def pause_box_height(rows: int) -> int:
    return (PAUSE_BOX_ROWS_TOP + (rows - 1) * PAUSE_BOX_ROW_PITCH + PAUSE_BOX_ROW_HEIGHT + PAUSE_BOX_LEGENDS_GAP +
            PAUSE_BOX_LEGENDS_BOTTOM)


# the campaign pause box, tall enough for five rows (SETTINGS added), six
# (network co-op's FRIENDLY FIRE too) or seven (its host's HOST CONTROLS
# too), with the prompts still under the last row: the stock box is 159, and
# those rows need 36, 66 and 96 more (menu_tags.c's pause_campaign_patch);
# the mission objectives' box beside it grows with it
PAUSE_BOX_EXTRA_HEIGHTS = [pause_box_height(5), pause_box_height(6), pause_box_height(7)]


def pause_box_svg(piece: str, height: int, header: bool = False) -> str:
    """a piece of the pause box (left cap, centre strip, right cap; 9-slice:
    the strip tiles across), height units high in its 256-high texture"""
    width = 4 if piece == "center" else 16
    lines = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="256" viewBox="0 0 {width} 256">']
    fill = "#0a2649"
    body_clip = ""
    if not header:
        # Keep the translucent footer clear of the body: blending two
        # 75%-opaque fills would make it nearly opaque and tint it blue.
        lines += [f'  <defs><clipPath id="body-area"><rect x="-16" y="0" width="48" height="{height - 28}"/></clipPath></defs>']
        body_clip = ' clip-path="url(#body-area)"'
    if height in PAUSE_BOX_EXTRA_HEIGHTS or height in map(pause_box_height, PAUSE_BOX_BUTTONS):
        # The stock campaign body fades from blue to dark navy at 75% opacity.
        # Scale it within the body, excluding the objective header or key footer.
        top, bottom = (29, height - 2) if header else (2, height - 28)
        lines += [f'  <defs><linearGradient id="body" gradientUnits="userSpaceOnUse" x1="0" y1="{top}" x2="0" y2="{bottom}">',
                  '    <stop offset="0" stop-color="#0a2649"/>',
                  '    <stop offset="1" stop-color="#050d1c"/>',
                  '  </linearGradient></defs>']
        fill = "url(#body)"
    if piece == "center":
        lines += [f'  <rect x="0" y="2" width="4" height="{height - 4}" fill="{fill}" fill-opacity="0.75"{body_clip}/>',
                  '  <rect x="0" y="0" width="4" height="2" fill="#2896ff"/>',
                  f'  <rect x="0" y="{height - 2}" width="4" height="2" fill="#2896ff"/>']
    else:
        bottom, corner = height - 1, height - 9.5
        cap = [f'    <path d="M9.5,1 H17 V{bottom} H9.5 A8.5,8.5 0 0 1 1,{corner} V9.5 A8.5,8.5 0 0 1 9.5,1 Z" '
               f'fill="{fill}" fill-opacity="0.75" fill-rule="evenodd"{body_clip}/>',
               f'    <path d="M17,1 H9.5 A8.5,8.5 0 0 0 1,9.5 V{corner} A8.5,8.5 0 0 0 9.5,{bottom} H17" fill="none" '
               'stroke="#2896ff" stroke-width="2"/>']
        lines += (['  <g transform="matrix(-1 0 0 1 16 0)">'] + cap + ['  </g>']) if piece == "right" else \
            [line[2:] for line in cap]
    # The stock objectives have a 28-unit header; the button key has a
    # 28-unit footer. Clip the black fill to the rounded panel interior. The
    # footer's line is above its band, so that the band's middle is its
    # legends' (PAUSE_BOX_LEGENDS_BOTTOM up, 20 high: issue 596)
    top = 2 if header else height - 28
    divider = 28 if header else height - 28 - PAUSE_BOX_DIVIDER
    if piece == "left":
        lines += [f'  <defs><clipPath id="strip"><rect x="2" y="2" width="{width + 16}" height="{height - 4}" rx="7.5"/></clipPath></defs>']
    if piece == "right":
        lines += [f'  <defs><clipPath id="strip"><rect x="-16" y="2" width="{width + 14}" height="{height - 4}" rx="7.5"/></clipPath></defs>']
    clip = ' clip-path="url(#strip)"' if piece != "center" else ""
    opacity = ' fill-opacity="0.75"' if not header else ""
    lines += [f'  <g{clip}>',
              f'    <rect x="0" y="{top}" width="{width}" height="26" fill="black"{opacity}/>',
              f'    <rect x="0" y="{divider:g}" width="{width}" height="{PAUSE_BOX_DIVIDER:g}" fill="#2896ff"/>',
              '  </g>']
    lines += ["</svg>", ""]
    return "\n".join(lines)


def pause_pictures() -> list:
    """(bitmap name, [(SVG, width, height)] for its frames) of the pause
    boxes' pieces: the box's, a frame for each number of rows
    (PAUSE_BOX_BUTTONS, then the campaign's PAUSE_BOX_EXTRA_HEIGHTS), and
    the campaign's mission objectives' box's (tools/ce_menus.py draws
    them)"""
    heights = [pause_box_height(rows) for rows in PAUSE_BOX_BUTTONS] + list(PAUSE_BOX_EXTRA_HEIGHTS)
    pictures = [(f"pause/pausebox_{piece}", [(pause_box_svg(piece, height), 4 if piece == "center" else 16, 256)
                                             for height in heights]) for piece in ("left", "center", "right")]
    pictures += [(f"pause/objectives_{piece}", [(pause_box_svg(piece, height, header=True),
                                                 4 if piece == "center" else 16, 256)
                                                for height in PAUSE_BOX_EXTRA_HEIGHTS])
                 for piece in ("left", "center", "right")]
    pictures += [("dialog/dialog_foot", [(dialog_foot_svg(), 256, DIALOG_FOOT)])]
    return pictures


# a pop-up's box (the hand-written screens' <dialog>, menu_screen.c): the
# Quit question's alert_bkd, cut above its bottom band, and its foot, this
# tall from this row of it (the bottom band's line 2 rows down), drawn
# under the cut so that the box is as tall as its words need
DIALOG_FOOT = 32
DIALOG_FOOT_ROW = 128


def dialog_foot_svg() -> str:
    """the foot of the Quit question's box (alert_bkd's redraw): its bottom
    band, its border's bottom and corners"""
    svg = (Path(__file__).resolve().parent.parent / "port/assets/menus/svg/shell/bitmaps/alert_bkd.svg").read_text()
    head = svg[:svg.index(">") + 1]
    return (f'<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="256" '
            f'height="{DIALOG_FOOT}" viewBox="0 {DIALOG_FOOT_ROW} 256 {DIALOG_FOOT}">' + svg[len(head):])


# the button bars' buttons (bitmaps/text_button_background: the PC version's
# OK, CANCEL, BACK and the port's questions' buttons), drawn by the port in
# the redraw's look (ui-svg-handmade's text_button_background): resting, and
# with the focus. The redraw's focus ring stood past the resting button, to
# the widget's edges, and so touched the box a question's buttons are in
# (issue 696); here both are the same pill, TEXT_BUTTON_PILL in the 128 by 32
# picture (the widget 24 high): the ring inside it, and a margin round it
TEXT_BUTTON = "bitmaps/text_button_background"
TEXT_BUTTON_SIZE = (128, 32)
TEXT_BUTTON_PILL = (4, 2, 124, 20)


def _pill(x0: float, y0: float, x1: float, y1: float, radius: float) -> str:
    """a rounded box's path"""
    r = radius
    return (f"M{x0 + r:g},{y0:g}H{x1 - r:g}A{r:g},{r:g} 0 0 1 {x1:g},{y0 + r:g}V{y1 - r:g}"
            f"A{r:g},{r:g} 0 0 1 {x1 - r:g},{y1:g}H{x0 + r:g}A{r:g},{r:g} 0 0 1 {x0:g},{y1 - r:g}V{y0 + r:g}"
            f"A{r:g},{r:g} 0 0 1 {x0 + r:g},{y0:g}Z")


def text_button_pictures() -> list:
    """(bitmap name, [(SVG, width, height)]) of the button bars' buttons:
    resting (an edge of the accent round a dark fill) and with the focus (a
    wider, lighter edge, a soft white ring inside it), the redraw's colours
    and edges, each within TEXT_BUTTON_PILL"""
    width, height = TEXT_BUTTON_SIZE
    x0, y0, x1, y1 = TEXT_BUTTON_PILL
    radius = (y1 - y0) / 2 - 1.3

    def inset(by):
        return _pill(x0 + by, y0 + by, x1 - by, y1 - by, max(radius - by, 0.5))

    resting = _svg(width, height, [
        f'  <path d="{inset(0)}{inset(1.32)}" fill="#2299ff" fill-rule="evenodd"/>',
        f'  <path d="{inset(1.32)}" fill="#002244"/>'])
    focused = _svg(width, height, [
        "  <defs>",
        '    <filter id="b" x="-5%" y="-30%" width="110%" height="160%"><feGaussianBlur stdDeviation="0.74"/>'
        "</filter>",
        f'    <mask id="m" maskUnits="userSpaceOnUse" x="0" y="0" width="{width}" height="{height}">'
        f'<path d="{inset(0)}" fill="#fff"/></mask>',
        "  </defs>",
        f'  <path d="{inset(2.6)}" fill="#004488" fill-opacity="0.6"/>',
        f'  <path d="{inset(0)}{inset(2.6)}" fill="#3399ff" fill-rule="evenodd"/>',
        f'  <g mask="url(#m)"><path d="{inset(1)}" fill="none" stroke="#eeeeff" stroke-width="2.02" '
        'filter="url(#b)"/></g>',
        f'  <path d="{inset(0)}{inset(0.27)}" fill="#2299ff" fill-rule="evenodd"/>'])
    return [(TEXT_BUTTON, [(resting, width, height), (focused, width, height)])]


# where the PC headers' text is (units of their 512x64), and its colour
TITLE_LEFT, TITLE_TOP, TITLE_CAP = 30.68, 33.5, 21.5
TITLE_COLOR = (0x29, 0x95, 0xFD, 255)


def _header(name: str, bitmap: str, platform=None, box=(35, 11, 363, 59)) -> list:
    """a screen's title: its picture in the PC version's titles' place (box:
    left, top, width, height), or the browsers' (BROWSER_TITLE)"""
    left, top, width, height = box
    return _widget(name, [("controller", 1), ("left", left), ("top", top), ("width", width), ("height", height),
                          ("bitmap", bitmap), ("platform", platform)], [])


# a text field's B and Back do nothing of their own (the engine would go
# back from the field): its screen's (SCREEN_BACK) cancel the edit, else
# leave
FIELD_BACK = ['<on event="b"/>', '<on event="back"/>']
SCREEN_BACK = ['<on event="b" run="gamespy back handler"/>', '<on event="back" run="gamespy back handler"/>']


def _value_row(base: str, key: str, label_index: int, run: str, pitch: int = OPTION_ROW_PITCH,
               small: bool = False) -> list:
    """a row of a label and a value the player sets (A edits it), the value
    in the value column (small: in small_ui, a long one)"""
    lines = _option_row(f"{base}/op_{key}", pitch,
                        [f'<on event="a" run="{run}"/>', f'<on event="start" run="{run}"/>', *FIELD_BACK,
                         '<on event="left_mouse" run="mouse emit accept event"/>',
                         f'<child widget="{base}/{key}_label"/>',
                         f'<child widget="{base}/{key}_value" x="{OPTION_VALUE_X}"/>'])
    lines += _option_label(f"{base}/{key}_label", pitch, OPTION_VALUE_X - 6,
                           [("string_list", f"{base}/labels"), ("string_index", label_index or None)])
    lines += _option_value(f"{base}/{key}_value", pitch, small)
    return lines


def _connect_screen() -> list:
    """internet play's connecting box, laid out as the PC version's Quit is
    (ce/main_menu.quit_select.xml): opened over the browser as a game is
    joined (menu_functions.c's connect_dialog), it names the step the join
    is at (finding the host, opening a path to it, joining), and once it
    gives up (about 10 seconds) why, and what to do; RETRY (shown then)
    asks again, BACK (and B) gives the join up. Its header and its text are
    the game's ("port connect update")"""
    base = f"{MT}/join_game/connect"
    lines = _widget(f"{base}/connect_screen",
                    [("type", "text"), ("controller", 1), ("left", 180), ("top", 160), ("width", 280), ("height", 160),
                     ("flags", "pass_unhandled_to_focused_child"), ("bitmap", "bitmaps/alert_bkd"),
                     ("font", "ui\\small_ui"), ("color", "#FF2896FF"), ("align", "center"), ("text_x", -10),
                     ("text_y", 36)],
                    ['<data input="port connect update"/>',
                     '<on event="b" run="port connect back"/>', '<on event="back" run="port connect back"/>',
                     f'<child widget="{base}/button_bar" x="182" y="293"/>',
                     f'<child widget="{base}/header_connect" x="182" y="164"/>'])
    lines += _widget(f"{base}/header_connect",
                     [("type", "text"), ("controller", 1), ("width", 270), ("height", 20),
                      ("font", "ui\\large_ui"), ("color", "#FF2896FF")], [])
    # (BACK first, with the focus: RETRY is shown only once the join failed)
    lines += _widget(f"{base}/button_bar",
                     [("type", "column_list"), ("width", 256), ("height", 20),
                      ("flags", "pass_unhandled_to_focused_child up_down_tabs_items left_right_tabs_items")],
                     [f'<child widget="{base}/button_back" x="128"/>', f'<child widget="{base}/button_retry"/>'])
    lines += _text_button(f"{base}/button_retry", "RETRY", ['<on event="a" run="port connect retry"/>',
                                                           '<on event="start" run="port connect retry"/>'])
    lines += _text_button(f"{base}/button_back", "BACK", ['<on event="a" run="port connect back"/>',
                                                         '<on event="start" run="port connect back"/>'])
    return lines


def _join_game_extras() -> list:
    """the browser's titles, its connecting box, its rows' star, and the
    password screen"""
    base = f"{MT}/join_game"
    lines = _password_screen()
    lines += _browser_title(f"{base}/header_server_browser", f"{base}/header_server_browser")
    lines += _browser_title(f"{base}/header_direct_link", f"{base}/header_direct_link")
    lines += _connect_screen()
    # (each row's star: _browser puts it in the rows)
    lines += _widget(FAVORITE_STAR_WIDGET, [("width", 16), ("height", 18), ("bitmap", FAVORITE_STAR)], [])
    return lines


def _password_screen() -> list:
    """the server browser's password screen: a game with a password chosen
    (menu_functions.c's lobby_browser_select), its password typed (shown as
    stars), JOIN GAME joins it if it is the game's; else its help says so"""
    base = f"{MT}/join_game/password"
    spec = {"screen": "password_screen", "spacing": 28, "help_top": 120,
            "header": ("header_password", f"{MT}/join_game/header_password")}
    extra = _value_row(base, "password", 0, "port password edit")
    extra += _button(f"{base}/button_defaults", 3, [])
    extra += _widget(f"{base}/button_ok", [("type", "text"), ("width", 128), ("height", 24),
                                           ("bitmap", "bitmaps/text_button_background"), ("text", "JOIN GAME"),
                                           ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"), ("align", "center"),
                                           ("text_y", 2)],
                     ['<on event="a" run="port password join"/>', '<on event="start" run="port password join"/>',
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    extra += _strings(f"{base}/labels", ["PASSWORD:"])
    # (by its state: menu_functions.c's password_screen_update)
    extra += _strings(f"{base}/help_strings", [
        "",
        "This game has a password. Type it, then press\\nEnter to join.",
        "That is not the game's password. Try again.",
        "Couldn't join this game. Refresh the list, then\\ntry again.",
    ])
    lines = _screen(base, spec, [(f"{base}/op_password", None)], ["port password update"],
                    ['<on event="created" run="port password init"/>'], extra)
    # (no Defaults: the bar is JOIN GAME and CANCEL; B goes back at once,
    # even while typing, which the screen starts with)
    lines = [line.replace(f'<child widget="{base}/button_defaults" y="1"/>', "") for line in lines]
    lines = [line.replace('<on event="b" back="true"/>', '<on event="b" run="port password back"/>')
             .replace('<on event="back" back="true"/>', '<on event="back" run="port password back"/>')
             for line in lines]
    return lines


# Server Setup's GAME: the kind of game hosted and its tick rate
# (network.game_mode and network.sim_rate: menu_functions.c's
# server_settings_game_modes, in this order), each choice's help
GAME_MODES = [
    ("GOAT H1 30 TICK", "GOAT H1 and OpenCE players, all at 30 ticks."),
    ("GOAT H1 60 TICK", "GOAT H1 players at 60 ticks, OpenCE players at 30."),
    ("GOAT H1 120 TICK", "GOAT H1 players at 120 ticks, OpenCE players at 30."),
    ("LEGACY", "OpenCE's own netcode for everyone, at 30 ticks."),
]
# (each one line: the help shows one)


def _server_settings() -> list:
    """Create Game's server settings (in the PC version's place): the game's
    name, the most players (up to the port's 128), the kind of game (OpenH1
    at a tick rate, or Legacy), its invite link, and whether the server
    browser lists it (PUBLIC or PRIVATE: an internet game's)"""
    base = f"{MT}/server_settings"
    # (fourteen rows: closer together, the help lower)
    spec = {"screen": "server_settings_screen", "spacing": SERVER_SETTINGS_SPACING, "help_top": 364,
            "header": ("header_server_settings", f"{base}/header_server_settings")}
    rows, extra = [], []
    pitch = SERVER_SETTINGS_SPACING

    def spinner_row(key, label_index, strings, handlers=()):
        """a row of a label and a spinner of strings"""
        row = _option_row(f"{base}/op_{key}", pitch, [f'<child widget="{base}/{key}_label"/>',
                                                      f'<child widget="{base}/{key}_spinner" x="{OPTION_VALUE_X}"/>'])
        row += _option_label(f"{base}/{key}_label", pitch, OPTION_VALUE_X - 6,
                             [("string_list", f"{base}/labels"), ("string_index", label_index)])
        row += _widget(f"{base}/{key}_spinner", [("type", "spinner"), *option_spinner_pairs(pitch),
                                                 ("strings", "|".join(strings))], list(handlers))
        return row

    def opening_row(key, label_index, handlers, value=False):
        """a row that opens a screen (and its value, the game's words)"""
        children = [f'<child widget="{base}/{key}_label"/>']
        if value:
            children.append(f'<child widget="{base}/{key}_value" x="{OPTION_VALUE_X}"/>')
        row = _option_row(f"{base}/op_{key}", pitch, handlers + ['<on event="left_mouse" run="mouse emit accept event"/>']
                          + children)
        row += _option_label(f"{base}/{key}_label", pitch, (OPTION_VALUE_X if value else OPTION_ROW_WIDTH) - 6,
                             [("string_list", f"{base}/labels"), ("string_index", label_index)])
        if value:
            row += _option_value(f"{base}/{key}_value", pitch, small=True)
        return row

    extra += _value_row(base, "server_name", 0, "ss edit server name", pitch)
    rows.append((f"{base}/op_server_name", None))
    extra += spinner_row("max_players", 1, [str(count) for count in MAXIMUM_PLAYERS])
    rows.append((f"{base}/op_max_players", None))
    # GAME: OpenH1 at its tick rate, or Legacy (menu_functions.c's
    # server_settings_update), each choice its help
    extra += spinner_row("game_mode", 12 + len(COOP_SETUP_SCREENS), [name for name, _ in GAME_MODES],
                         ['<on event="left_mouse" run="mouse spinner 1wide click"/>'])
    rows.append((f"{base}/op_game_mode", None))
    # (the invite link, long: small_ui)
    extra += _value_row(base, "invite", 2, "ss copy invite", pitch, small=True)
    rows.append((f"{base}/op_invite", None))
    # (PUBLIC or PRIVATE: menu_functions.c's server_settings_update)
    extra += spinner_row("listing", 9, ["PUBLIC", "PRIVATE"],
                         ['<on event="left_mouse" run="mouse spinner 1wide click"/>'])
    rows.append((f"{base}/op_listing", None))
    # PASSWORD (a public internet game's: menu_functions.c's server_settings_update),
    # which players from the server browser must type
    extra += _value_row(base, "password", 10 + len(COOP_SETUP_SCREENS), "ss edit server password", pitch)
    rows.append((f"{base}/op_password", None))
    # (a game of this machine alone's line, in the network's rows' places,
    # which it hides: menu_functions.c's server_settings_local)
    extra += _widget(f"{base}/local_note", [("type", "text"), ("controller", 1), ("left", 67),
                                            ("top", 73 + SERVER_SETTINGS_SPACING * LOCAL_NOTE_PLACE + 4),
                                            ("width", 480), ("height", 44), ("text", LOCAL_NOTE),
                                            ("font", "ui\\small_ui"), ("color", "#FF2896FF"),
                                            ("text_flags", "no_focus_test")], [])
    # MAP SHARING (map_share.c), a screen of its own as co-op's options are,
    # for any game: SETUP_OPTIONS_PLACE below it
    key, _, _, _ = MAP_SHARE_SETUP
    target = f"{base}/{key}/{key}_screen"
    extra += opening_row(key, 11 + len(COOP_SETUP_SCREENS),
                         [f'<on event="a" open="{target}"/>', f'<on event="start" open="{target}"/>'])
    rows.append((f"{base}/op_{key}", None, SETUP_OPTIONS_PLACE - 1))
    # co-op's options, in the place of the gametype's rows, which co-op hides
    # as multiplayer hides co-op's (menu_functions.c's server_settings_update):
    # rows opening their screens, as the gametype's options' do
    # (_setup_option_screen; COOP_SETUP_SCREENS)
    for index, (key, title, _, _) in enumerate(COOP_SETUP_SCREENS):
        target = f"{base}/{key}/{key}_screen"
        extra += opening_row(key, 10 + index, [f'<on event="a" open="{target}"/>', f'<on event="start" open="{target}"/>'])
        rows.append((f"{base}/op_{key}", None, SETUP_OPTIONS_PLACE + index))
    # the gametype's options for this game (the gametype editor's screens,
    # editing a copy of the gametype chosen: "port setup edit")
    for index, (key, screen) in enumerate(SETUP_OPTION_SCREENS):
        target = f"main_menu/settings_select/multiplayer_setup/{screen}"
        extra += opening_row(key, 3 + index, [f'<on event="a" run="port setup edit" open="{target}"/>',
                                              f'<on event="start" run="port setup edit" open="{target}"/>'], value=True)
        rows.append((f"{base}/op_{key}", None, SETUP_OPTIONS_PLACE + index))
    extra += _button(f"{base}/button_defaults", 3, [])
    extra += _widget(f"{base}/button_ok", [("type", "text"), ("width", 128), ("height", 24),
                                           ("bitmap", "bitmaps/text_button_background"), ("text", "START GAME"),
                                           ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"), ("align", "center"),
                                           ("text_y", 2)],
                     [f'<on event="a" run="ss start game" open="{MT}/lobby/lobby_screen"/>',
                      f'<on event="start" run="ss start game" open="{MT}/lobby/lobby_screen"/>',
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    extra += _strings(f"{base}/labels", ["GAME NAME:", "MAXIMUM PLAYERS:", "INVITE LINK:", "GAME TYPE:",
                                         "PLAYER OPTIONS:", "ITEM OPTIONS:", "VEHICLE OPTIONS:", "INDICATOR OPTIONS:",
                                         "TEAMPLAY OPTIONS:", "LISTING:",
                                         *(f"{title}:" for _, title, _, _ in COOP_SETUP_SCREENS), "PASSWORD:",
                                         f"{MAP_SHARE_SETUP[1]}:", "GAME:"])
    extra += _strings(f"{base}/help_strings", [text for _, texts in SERVER_SETTINGS_HELP for text in texts])
    lines = _screen(base, spec, rows, ["server settings update"],
                    ['<on event="created" run="server settings init"/>'], extra)
    # (a game of this machine alone's line: server_settings_local)
    lines = [line.replace(f'<child widget="{base}/options_menu"/>',
                          f'<child widget="{base}/options_menu"/>\n\t\t<child widget="{base}/local_note"/>')
             for line in lines]
    # (co-op's options' screens and map sharing's)
    for key, title, _, screen_rows in [*COOP_SETUP_SCREENS, MAP_SHARE_SETUP]:
        lines += _setup_option_screen(f"{base}/{key}", key, screen_rows, fit=True)
    # (no Defaults: the bar is START and CANCEL; B cancels the name's edit
    # first)
    lines = [line.replace(f'<child widget="{base}/button_defaults" y="1"/>', "") for line in lines]
    lines = [line.replace('<on event="b" back="true"/>', SCREEN_BACK[0])
             .replace('<on event="back" back="true"/>', SCREEN_BACK[1]) for line in lines]
    # (Start is START GAME on the whole screen: the screen's own handler, which takes it before the focused row
    # does, never a row's A (GAME NAME's rename, a setting's screen); A still edits the row)
    start = f'<on event="start" run="ss start game" open="{MT}/lobby/lobby_screen"/>'
    started, widget = [], None
    for line in lines:
        named = re.match(r'\t<widget name="([^"]+)"', line)
        if named:
            widget = named.group(1)
        if widget and widget.startswith(f"{base}/op_") and line.strip().startswith('<on event="start"'):
            continue
        started.append(line)
        if named and widget == f"{base}/server_settings_screen":
            started.append(f"\t\t{start}")
    return started


MAXIMUM_PLAYERS = [2, 4, 8, 12, 16, 24, 32, 48, 64, 96, 128]
# CO-OP OPTIONS' amounts of PER PLAYER (network.coop_enemies, percentages)
# and STATIC MULTIPLIER (network.coop_enemies_multiplier), as
# SETUP_ROW_SETTINGS has their values
COOP_ENEMIES_PERCENTAGES = [25, 50, 100, 150, 200]
COOP_ENEMIES_MULTIPLIERS = [2, 4, 8, 16, 32]
# co-op's Server Setup options, in screens of their own as the gametype's
# are (its rows: _server_settings), each its key, its title, its row's help
# and its rows (as TEAMPLAY_ROWS: each spinner's key, label, words and the
# help of each of them; SETUP_ROW_SETTINGS gives their settings' values)
COOP_SETUP_SCREENS = [
    ("coop_options", "CO-OP OPTIONS", "Team wipes, friendly fire, enemies and collisions,\\nfor this game.", [
        ("coop_friendly_fire", "FRIENDLY FIRE:", ["OFF", "ON", "SHIELD ONLY", "EXPLOSIVES ONLY"], [
            "Players can not be hurt by weapons and explosives\\nfired by the other players.",
            "Players can be hurt by weapons or explosives\\nfired by the other players.",
            "Damage from the other players will only reduce\\nshields. Health will be unaffected.",
            "Players can be hurt by damage from explosives\\nfired by the other players.",
        ]),
        # (network.coop_team_wipe: network_coop.c's checkpoint revert after a
        # team wipe)
        ("coop_team_wipe", "TEAM WIPE:", ["AUTO", "REVERT CHECKPOINT", "RESPAWN ONLY"], [
            "Private games revert the checkpoint; public games\\nonly respawn. A changed team or missing save\\nalways uses respawn only.",
            "Revert the checkpoint after everyone dies. A changed\\nteam or missing save uses respawn only.",
            "Respawn at checkpoint positions after everyone dies.\\nThe world keeps its progress.",
        ]),
        ("coop_extra_enemies", "EXTRA ENEMIES:", ["PER PLAYER", "STATIC MULTIPLIER", "NONE"], [
            "Enemy squads grow with the players: by the value of\\n'Per Player' for each player past the first.",
            "Enemy squads use 'Multiplier', however many players\\nthere are.",
            "Enemy squads are as the campaign has them.",
        ]),
        ("coop_extra_pickups", "EXTRA PICKUPS:", ["PER PLAYER", "STATIC MULTIPLIER", "NONE"], [
            "Pickups grow with the players: by the value of\\n'Per Player' for each player past the first.",
            "Pickups use 'Multiplier', up to eight times as many,\\nhowever many players there are.",
            "Pickups are as the campaign has them.",
        ]),
        ("coop_extra_vehicles", "EXTRA VEHICLES:", ["PER PLAYER", "STATIC MULTIPLIER", "NONE"], [
            "Vehicles respawn after being driven a short distance\\nbased on the number of players: by two thirds the value of\\n'Per Player' for each player past the first.",
            "Vehicles respawn after being driven a short distance,\\nwith extra copies equal to ('Multiplier' - 1) * 2/3,\\nrounded down, however many players there are.",
            "Vehicles are as the campaign has them.",
        ]),
        ("coop_enemies_multiplier", "MULTIPLIER:", [f"{value}X" for value in COOP_ENEMIES_MULTIPLIERS],
         ["Static amounts for the options set to this mode.\\nPickups are capped at eight times as many."] * len(COOP_ENEMIES_MULTIPLIERS)),
        ("coop_enemies_per_player", "PER PLAYER:", [f"{value}%" for value in COOP_ENEMIES_PERCENTAGES],
         ["For each player past the first, options set to Per\\nPlayer get this much more (100%: as many again)."] *
         len(COOP_ENEMIES_PERCENTAGES)),
        ("coop_player_collisions", "PLAYER COLLISIONS:", ["ON", "OFF"], [
            "Players bump into each other, as in the campaign.",
            "Players walk through each other, so that no one\\nblocks a doorway. The AI's characters still block.",
        ]),
        # (network.coop_ally_friendly_fire: game_engine.c's
        # game_engine_friendly_damage)
        ("coop_ally_friendly_fire", "ALLY FRIENDLY FIRE:", ["ON", "OFF"], [
            "Players can hurt and kill their AI allies, as in\\nthe campaign.",
            "Players can not hurt their AI allies, so that no\\none can kill Keyes or the Marines a level needs.",
        ]),
        # (network.vehicle_riding: vehicle_riding.c, as the gametype's VEHICLE
        # RIDING is for multiplayer)
        ("coop_vehicle_riding", "VEHICLE RIDING:", ["ON", "OFF"], [VEHICLE_RIDING_HELP] * 2),
    ]),
    ("voice_options", "VOICE AND VOTING", "Voice chat, text chat, pings and votes to kick a\\nplayer, for this game.",
     TEAMPLAY_ROWS),
]
# Server Setup's map sharing (port/linux/game/map_share.c), for any game,
# laid out as co-op's options are (its key, its title, its row's help and
# its rows: SETUP_ROW_SETTINGS gives their settings' values)
MAP_SHARE_UPLOADS = (256, 512, 1024, 2048, 4096, 8192, 16384, 20480, 51200, 102400, 256000)
MAP_SHARE_SETUP = ("map_share_options", "MAP SHARING",
                   "Sending players who join without the game's\\nCustom Edition map the map, and how fast.", [
    ("map_share", "SHARE MAPS:", ["ON", "OFF"], [
        "Players who join without the map download it\\nfrom you and the other players.",
        "Players who join without the map cannot play.",
    ]),
    ("map_share_upload", "UPLOAD LIMIT:", [f"{kb} KB/S" if kb < 1024 else f"{kb // 1024} MB/S"
                                           for kb in MAP_SHARE_UPLOADS],
     ["The most you send of maps, so that the game\\nkeeps the rest of your upload."] * len(MAP_SHARE_UPLOADS)),
])
# (Server Setup's place of its options' rows, co-op's or the gametype's: after
# MAP SHARING's)
SETUP_OPTIONS_PLACE = 7
# (their screens' titles)
TITLES.update({f"{MT}/server_settings/{key}/header_{key}": title
               for key, title, _, _ in [*COOP_SETUP_SCREENS, MAP_SHARE_SETUP]})
# (the rows of a co-op options screen in one place, the one shown: PER
# PLAYER's and MULTIPLIER's, by EXTRA ENEMIES')
SETUP_OPTION_SAME_PLACE = set()


def setup_option_pitch(rows: list, fit: bool) -> int:
    """a setup options screen's step between its rows: with fit, closer than
    SETUP_OPTION_PITCH for more rows than fit at it, the last clear of the
    help at 341 (_setup_option_screen)"""
    places = len([row_key for row_key, *_ in rows if row_key not in SETUP_OPTION_SAME_PLACE])
    return min(SETUP_OPTION_PITCH, (341 - 1 - 73 - 28) // max(1, places - 1)) if fit else SETUP_OPTION_PITCH


def _setup_option_screen(base: str, key: str, rows: list, fit: bool = False) -> list:
    """a screen of options laid out as the gametype's are (Teamplay
    Options'), its spinners setting config.toml's settings (menu_functions.c's
    "port setup options init" and "port setup options save", OK), each
    choice's help shown as the gametype's are ("game settings lists text
    update": the help strings, each spinner's choices' in turn)"""
    lines = _widget(f"{base}/{key}_screen", [("width", 640), ("height", 480),
                                            ("flags", "pass_unhandled_to_focused_child"),
                                            ("bitmap", "bitmaps/gradient")],
                    [f'<child widget="{base}/header_{key}"/>', f'<child widget="{base}/{key}_menu"/>'])
    lines += _header(f"{base}/header_{key}", f"{base}/header_{key}")
    lines += _widget(f"{base}/{key}_help", [("type", "text"), ("controller", 1), ("left", 68), ("top", 341),
                                           ("width", 482), ("height", 79), ("string_list", f"{base}/cap_{key}"),
                                           ("font", "ui\\large_ui"), ("color", "#FFFFFFFF")], [])
    children = ['<data input="game settings lists text update"/>',
                '<on event="created" run="port setup options init"/>']
    # (with fit, closer than SETUP_OPTION_PITCH for more rows than fit at it, the last clear of the help at
    # 341: CO-OP OPTIONS', all shown at once, which menu_functions.c packs at the same step)
    pitch = setup_option_pitch(rows, fit)
    place = -1
    for row_key, *_ in rows:
        if row_key not in SETUP_OPTION_SAME_PLACE:
            place += 1
        children.append(f'<child widget="{base}/op_{row_key}" x="54" y="{73 + pitch * place}"/>')
    children.append(f'<child widget="{base}/{key}_button_bar" y="414"/>')
    lines += _widget(f"{base}/{key}_menu", [("type", "column_list"), ("width", 640), ("height", 480),
                                           ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                                           ("description", f"{base}/{key}_help")], children)
    lines += _widget(f"{base}/{key}_button_bar", [("type", "column_list"), ("width", 640), ("height", 28),
                                                 ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                     ['<data input="common button bar update"/>', f'<child widget="{base}/{key}_button_ok" x="380" y="1"/>',
                      '<child widget="common_button_cancel" x="510" y="1"/>'])
    lines += _button(f"{base}/{key}_button_ok", 1, ['<on event="a" run="port setup options save" back="true"/>',
                                                     '<on event="start" run="port setup options save" back="true"/>'])
    for index, (row_key, label, strings, _) in enumerate(rows):
        lines += _option_row(f"{base}/op_{row_key}", pitch,
                             [f'<child widget="{base}/{row_key}_label"/>',
                              f'<child widget="{base}/{row_key}_spinner" x="{OPTION_VALUE_X}"/>'])
        lines += _option_label(f"{base}/{row_key}_label", pitch, OPTION_VALUE_X - 6,
                               [("string_list", f"{base}/{key}_labels"), ("string_index", index)])
        lines += _widget(f"{base}/{row_key}_spinner",
                         [("type", "spinner"), *option_spinner_pairs(pitch),
                          ("string_list", f"{base}/var_{row_key}"), ("list_flags", "items_from_strings")],
                         ['<on event="left_mouse" run="mouse spinner 1wide click"/>'])
        lines += _strings(f"{base}/var_{row_key}", strings)
    lines += _strings(f"{base}/{key}_labels", [label for _, label, *_ in rows])
    lines += _strings(f"{base}/cap_{key}", [text for *_, helps in rows for text in helps])
    return lines
# Server Setup's rows of the gametype's options: the gametype editor's
# screens
SETUP_OPTION_SCREENS = [
    ("game_type", "playlist_edit/game_type_select/gametype_select_screen"),
    ("player_options", "player_options_edit/player_options_screen"),
    ("item_options", "item_options_edit/item_options_screen"),
    ("vehicle_options", "vehicle_options_edit/vehicle_options_screen"),
    ("indicator_options", "indicator_options_edit/indicator_options_screen"),
    ("team_options", "teamplay_options_edit/teamplay_options_screen"),
]


# ---------- the setup screens' model (docs/menu_engine.md): Server Setup,
# its co-op options' screen, and the gametype editor's Item Options and
# OpenCE Options, as screens of nodes (tools/menu_nodes.py writes them from
# ce/'s widgets, model/nodes.xml), and each node's condition here, by its
# widget's name: the terms of a Settings row's condition
# (SETTINGS_ROW_WHEN), and Server Setup's states (cooperative: a co-op game
# hosted; local: a game of this machine alone; internet_host: an internet
# game hosted; online: network.online; public_lobby: network.public_lobby;
# private: the game PRIVATE), and "<key>=<n>" for a spinner of the game's
# (its <key>_spinner) at its nth word. menu_functions.c tests them each frame
# as the screen is shown (setup_nodes_conditions), in place of the row-name
# predicates of server_settings_update and gametype_option_help.
SS = f"{MT}/server_settings"
ITEM_EDIT = "main_menu/settings_select/multiplayer_setup/item_options_edit"
SETUP_NODE_WHEN = {
    f"{SS}/server_settings_screen": {
        # (a game of this machine alone: none of the network's rows, a line
        # saying what the game is in their place: LOCAL_NOTE)
        **{f"{SS}/{name}": "!local" for name in ("op_game_mode", "op_invite", "op_map_share_options")},
        f"{SS}/local_note": "local",
        # (co-op's options in the place of the gametype's)
        **{f"{SS}/op_{key}": "!cooperative" for key, _ in SETUP_OPTION_SCREENS},
        **{f"{SS}/op_{key}": "cooperative" for key, _, _, _ in COOP_SETUP_SCREENS},
        # (LISTING an internet game's, with the public lobby on; PASSWORD a
        # public one's)
        f"{SS}/op_listing": "internet_host+online+public_lobby",
        f"{SS}/op_password": "internet_host+online+public_lobby+!private",
    },
    # (CO-OP OPTIONS: PER PLAYER's amount while one of the extras is per
    # player, MULTIPLIER's while one is a multiplier)
    f"{SS}/coop_options/coop_options_screen": {
        f"{SS}/coop_options/op_coop_enemies_{row}": " ".join(
            f"{key}={words.index(word)}" for key, _, words, _ in COOP_SETUP_SCREENS[0][3]
            if key.startswith("coop_extra_"))
        for row, word in (("per_player", "PER PLAYER"), ("multiplier", "STATIC MULTIPLIER"))
    },
    # (Item Options: the weapon set's row for a category loadout, the two
    # weapons' for a custom one)
    f"{ITEM_EDIT}/item_options_screen": {
        f"{ITEM_EDIT}/op_weapon_set": "loadout=0",
        f"{ITEM_EDIT}/op_primary_weapon": "loadout=1",
        f"{ITEM_EDIT}/op_secondary_weapon": "loadout=1",
    },
    # (OPENCE OPTIONS: Infection's rows and Gun Game's, by MODE)
    f"{OPENCE_EDIT}/opence_screen": {
        f"{OPENCE_EDIT}/op_{key}": f"oce_mode={OPENCE_ROWS[0][2].index(mode)}"
        for key, _, _, _ in OPENCE_ROWS
        for prefix, mode in (("inf_", "INFECTION"), ("gg_", "GUN GAME"), ("br_", "ROYALE"))
        if key.startswith(prefix)
    },
}

# the setup screens' spinners of the host's own settings (config.toml's, not
# the gametype's: Server Setup's copy of the gametype's screens alone, its
# co-op options, voice and voting, and map sharing), each by its key (its
# <key>_spinner), its setting and its values in its words' order: written
# into the setup screens' nodes (tools/menu_nodes.py), which menu_functions.c's
# gametype_option_setting reads them from
SETUP_ROW_SETTINGS = {
    "voice_mode": ("network.voice_mode",
                   ["off", "team_proximity", "team_enemy_proximity", "team_global", "team_global_enemy_proximity"]),
    "voice_lobby": ("network.voice_lobby", ["true", "false"]),
    "voice_kbps": ("network.voice_kbps", [str(kbps) for kbps in VOICE_QUALITIES]),
    "voice_proximity": ("network.voice_proximity", ["5", "10", "15", "20", "30", "50"]),
    "votekick": ("network.votekick", ["true", "false"]),
    "text_chat": ("network.text_chat", ["on", "links", "off"]),
    "pings": ("network.pings", ["true", "false"]),
    "aim_assist": ("network.block_mouse_aim_assist", ["false", "true"]),
    "shield_effects": ("network.shield_effects",
                       ["stock", "glow", "light_show", "overshield", "glow_overshield", "light_show_overshield",
                        "players"]),
    "coop_friendly_fire": ("network.coop_friendly_fire", ["off", "on", "shields_only", "explosives_only"]),
    "coop_extra_enemies": ("network.coop_enemies_mode", ["per_player", "multiplier", "none"]),
    "coop_extra_pickups": ("network.coop_pickups", ["per_player", "multiplier", "none"]),
    "coop_extra_vehicles": ("network.coop_vehicles", ["per_player", "multiplier", "none"]),
    "coop_enemies_per_player": ("network.coop_enemies", [str(percent) for percent in COOP_ENEMIES_PERCENTAGES]),
    "coop_enemies_multiplier": ("network.coop_enemies_multiplier",
                                [str(multiplier) for multiplier in COOP_ENEMIES_MULTIPLIERS]),
    "coop_player_collisions": ("network.coop_player_collisions", ["true", "false"]),
    "coop_ally_friendly_fire": ("network.coop_ally_friendly_fire", ["true", "false"]),
    "coop_team_wipe": ("network.coop_team_wipe", ["auto", "revert", "respawn"]),
    "coop_vehicle_riding": ("network.vehicle_riding", ["true", "false"]),
    "map_share": ("network.map_share", ["true", "false"]),
    "map_share_upload": ("network.map_share_upload", [str(kb) for kb in MAP_SHARE_UPLOADS]),
}
# the setup screens in the model as nodes: those with conditions
# (SETUP_NODE_WHEN), and those with spinners of the host's settings
SETUP_NODE_SCREENS = [*SETUP_NODE_WHEN, f"{SS}/voice_options/voice_options_screen",
                      f"{SS}/map_share_options/map_share_options_screen", f"{PLAYER_EDIT}/player_options_screen",
                      f"{TEAMPLAY_EDIT}/teamplay_options_screen"]


def settings_look_roles() -> dict:
    """the Settings screens' widgets that menu_functions.c finds by what they are, their role in their look
    (model/look's role=, written by tools/menu_look.py), by their names: each tab's or page's tabs and button bar,
    and the panel's name, value, words, note, facts and Quality's two stills (each with its frame and caption)"""
    roles = {f"{SETTINGS}/panel_{part}": f"panel {part}" for part in ("name", "value", "text", "note")}
    roles[f"{SETTINGS}/panel_facts"] = "panel facts"
    roles[f"{SETTINGS}/panel_facts_values"] = "panel facts values"
    for still in ("classic", "enhanced"):
        roles[f"{SETTINGS}/panel_{still}"] = f"still {still}"
        for part in ("frame", "caption"):
            roles[f"{SETTINGS}/panel_{still}_{part}"] = f"still {still} {part}"
    for folder, page in [*PAGES.items(), *SCREENS.items()]:
        if "tab" in page:
            roles[f"{PE}/{folder}/tabs"] = "tabs"
            roles[f"{PE}/{folder}/tabs_search"] = "search tabs"
        roles[f"{PE}/{folder}/button_bar"] = "buttons"
    # (the search's: SETTINGS_SEARCH)
    roles[f"{SETTINGS}/search_field"] = "search field"
    roles[f"{SETTINGS}/search_icon"] = "search icon"
    roles[f"{SETTINGS}/search_prompt"] = "search prompt"
    roles[f"{SETTINGS}/search_word"] = "search word"
    roles[f"{SETTINGS_SEARCH}/search_field"] = "search field"
    roles[f"{SETTINGS_SEARCH}/search_note"] = "search note"
    roles[f"{SETTINGS_SEARCH}/button_bar"] = "buttons"
    for number in range(1, SEARCH_CRUMBS + 1):
        roles[f"{SETTINGS_SEARCH}/crumb_{number}"] = "search crumb"
    return roles


# Server Setup's help, in its help_strings' order: each row's (its key, op_<key>), or each of its choices' (LISTING's
# and GAME's), the first none's; a row's button as its icon ("%a-button"), drawn as the controller's button or, while
# the keyboard plays, its key (Enter); the setup screens' nodes have each row's place in it (tools/menu_nodes.py's help,
# help_choices), which menu_functions.c's setup_help shows
SERVER_SETTINGS_HELP = [
    (None, [""]),
    ("server_name", ["The name the game shows in the lists of games.\\nPress %a-button to change it."]),
    ("max_players", ["The most players the game takes (up to 128)."]),
    ("invite", ["Players join this game by its invite link, or your\\nDiscord invite. Press %a-button to copy it again."]),
    ("game_type", ["The gametype and its rules, for this game."]),
    ("player_options", ["Lives, health, shields and respawning, for this game."]),
    ("item_options", ["Weapons, grenades and starting equipment, for\\nthis game."]),
    ("vehicle_options", ["Each team's vehicles and their respawn time, for\\nthis game."]),
    ("indicator_options", ["The motion tracker and nav points, for this game."]),
    ("team_options", ["Friendly fire and team balance, for this game."]),
    ("listing", ["Anyone can see and join your game: it is listed\\nin everyone's Server Browser.",
                 "Only players with your invite link can join."]),
    *((key, [help_text]) for key, _, help_text, _ in COOP_SETUP_SCREENS),
    ("password", ["Players from the Server Browser must type it to\\njoin (an invite link needs none). Press %a-button\\nto set it."]),
    (MAP_SHARE_SETUP[0], [MAP_SHARE_SETUP[2]]),
    ("game_mode", [help_text for _, help_text in GAME_MODES]),
]


def server_settings_help() -> dict:
    """Server Setup's rows' places in its help (SERVER_SETTINGS_HELP), by their widgets' names: (the first, whether
    each choice has its own)"""
    places, index = {}, 0
    for key, texts in SERVER_SETTINGS_HELP:
        if key:
            places[f"{SS}/op_{key}"] = (index, len(texts) > 1)
        index += len(texts)
    return places


def lobby_column_x(column: int) -> int:
    """a team's column's left (red's, blue's)"""
    return LOBBY_LIST_X + column * (LOBBY_COLUMN_WIDTH + LOBBY_COLUMN_GAP)


def lobby_column_wide(column: int, dx: int = 0, dw=None):
    """a team's column's part (or a part of it, dx along) on a wide screen:
    each column half of the players' growth, blue's moved by red's"""
    return wide(-WIDE_HALF + column * (LOBBY_WIDE_PLAYERS // 2) + dx, LOBBY_WIDE_PLAYERS // 2 if dw is None else dw)


def _lobby_board(base: str) -> tuple:
    """the lobby on the computer (lobby_menu.inc's lobby_board_update), in
    Multiplayer's look (the menus' shared parts): the game's name, where it
    is and its players over the panels; the players from the screen's left,
    in a column for each team (one list, both columns', in a game without
    teams), each a row of its dot, name and tag, this machine's own framed;
    the details panel beside them to its right: the next game (its gametype,
    map and limits; OPENH1 or LEGACY, its tick rate, whether OpenCE's
    players join), a game of this machine alone's bots (Server Setup's
    BOTS_ROWS, here too), how the game is (the countdown, how another
    player joins), and the host's GAME SETTINGS (Server Setup) and START
    GAME, or WAITING FOR THE HOST; the footer's key prompts. Left and right
    (and a click on a column) change this player's team. Returns the
    screen's children and the widgets (the players' the touchscreen's too)"""
    top, height = LOBBY_TOP, LOBBY_HEIGHT
    panel_left, _, panel_width, _ = LOBBY_PANEL
    inner_left, inner = panel_left + 14, LOBBY_PANEL_INNER
    players_width = 2 * LOBBY_COLUMN_WIDTH + LOBBY_COLUMN_GAP
    panel_moved, panel_grown = LOBBY_WIDE_PANEL
    row_w, row_h = LOBBY_ROW
    pointer = ' platform="pointer"'
    children = [f'<child widget="{base}/board_header"/>', f'<child widget="{base}/board_subtitle"/>']
    lines = _widget(f"{base}/board_header", [("controller", 1), ("left", 35), ("top", 11), ("width", 363),
                                             ("height", 59), ("bitmap", f"{base}/header_lobby"), ("wide", WIDE_LEFT)],
                    [])
    lines += _part_text(f"{base}/board_subtitle", [("left", 300), ("top", 50), ("width", 312), ("height", 18),
                                                   ("font", "ui\\small_ui"), ("color", PART_DIM), ("align", "right"),
                                                   ("wide", WIDE_RIGHT)])
    # (the teams' panels, or one for a game without teams, each its title
    # and how many it has)
    for column, (words, (color, _)) in enumerate(zip(("RED", "BLUE"), LOBBY_TEAM_COLORS)):
        x = lobby_column_x(column)
        children += [f'<child widget="{base}/board_team_{column}" x="{x}" y="{top}"/>',
                     f'<child widget="{base}/board_title_{column}" x="{x + 12}" y="{top + 8}"/>']
        lines += _widget(f"{base}/board_team_{column}", [("controller", 1), ("width", LOBBY_COLUMN_WIDTH),
                                                         ("height", height),
                                                         ("bitmap", part_team_panel(LOBBY_COLUMN_WIDTH, height)),
                                                         ("wide", lobby_column_wide(column))], [])
        lines += _widget(f"{base}/board_title_{column}", [("type", "text"), ("controller", 1), ("width", 100),
                                                          ("height", 22), ("text", words), ("font", "ui\\large_ui"),
                                                          ("color", "#FF" + color[1:]),
                                                          ("wide", lobby_column_wide(column, dw=0)),
                                                          ("text_flags", "no_focus_test")], [])
    children += [f'<child widget="{base}/board_all" x="{LOBBY_LIST_X}" y="{top}"/>',
                 f'<child widget="{base}/board_title_all" x="{LOBBY_LIST_X + 12}" y="{top + 8}"/>']
    lines += _widget(f"{base}/board_all", [("controller", 1), ("width", players_width), ("height", height),
                                           ("bitmap", part_panel(players_width, height)),
                                           ("wide", wide(-WIDE_HALF, LOBBY_WIDE_PLAYERS))], [])
    lines += _widget(f"{base}/board_title_all", [("type", "text"), ("controller", 1), ("width", 100), ("height", 22),
                                                 ("text", "PLAYERS"), ("font", "ui\\large_ui"),
                                                 ("color", SETTINGS_BLUE), ("wide", WIDE_LEFT),
                                                 ("text_flags", "no_focus_test")], [])
    # (the counts at the columns' right; a game without teams' at blue's,
    # its panel's)
    for column in range(2):
        count_x = lobby_column_x(column) + LOBBY_COLUMN_WIDTH - 12 - 90
        children.append(f'<child widget="{base}/board_count_{column}" x="{count_x}" y="{top + 12}"/>')
        lines += _part_text(f"{base}/board_count_{column}", [("width", 90), ("height", 16), ("font", "ui\\small_ui"),
                                                            ("color", PART_DIM), ("align", "right"),
                                                            ("wide", lobby_column_wide(column, LOBBY_WIDE_PLAYERS // 2,
                                                                                       0))])
    # (each column's rows: a player's dot, name and tag, or how many more
    # there are than the rows)
    name_w = row_w - 22 - LOBBY_TAG_WIDTH - LOBBY_TAG_INSET
    for column in range(2):
        for row in range(LOBBY_ROWS):
            key = f"{column}_{row}"
            children.append(f'<child widget="{base}/board_row_{key}" x="{lobby_column_x(column) + 8}" '
                            f'y="{top + LOBBY_ROWS_TOP + LOBBY_ROW_STEP * row}"/>')
            lines += _widget(f"{base}/board_row_{key}", [("controller", 1), ("width", row_w), ("height", row_h),
                                                         ("bitmap", part_player_row(row_w, row_h)),
                                                         ("wide", lobby_column_wide(column))],
                             [f'<child widget="{base}/board_dot_{key}" x="8" y="{(row_h - LOBBY_DOT) // 2}"/>',
                              f'<child widget="{base}/board_name_{key}" x="22"/>',
                              f'<child widget="{base}/board_tag_{key}" '
                              f'x="{row_w - LOBBY_BOT_TAG_WIDTH - LOBBY_TAG_INSET}"/>'])
            lines += _widget(f"{base}/board_dot_{key}", [("controller", 1), ("width", LOBBY_DOT),
                                                         ("height", LOBBY_DOT), ("bitmap", part_dot(LOBBY_DOT))], [])
            lines += _part_text(f"{base}/board_name_{key}", [("width", name_w), ("height", row_h),
                                                             ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"),
                                                             ("text_y", caps_text_y(row_h)),
                                                             ("wide", wide(0, LOBBY_WIDE_PLAYERS // 2))])
            lines += _part_text(f"{base}/board_tag_{key}", [("width", LOBBY_BOT_TAG_WIDTH), ("height", row_h),
                                                            ("font", "ui\\small_ui"), ("color", PART_DIM),
                                                            ("align", "right"), ("text_y", caps_text_y(row_h)),
                                                            ("wide", wide(LOBBY_WIDE_PLAYERS // 2))])
    # (the details panel: its words as much wider as it, moved with it)
    grown = wide(0, panel_grown)
    panel = []

    def text(name, y, h, font, color, words=None, width=inner, align=None, wide_layout=grown):
        panel.append(f'<child widget="{base}/{name}" x="{inner_left}" y="{top + y}"/>')
        pairs = [("width", width), ("height", h), ("font", font), ("color", color), ("align", align),
                 ("wide", wide_layout)]
        return (_widget(f"{base}/{name}", [("type", "text"), ("controller", 1), *pairs, ("text", words),
                                           ("text_flags", "no_focus_test")], [])
                if words else _part_text(f"{base}/{name}", pairs))

    lines += text("board_next_label", 10, 16, "ui\\small_ui", PART_DIM, "NEXT GAME", wide_layout=None)
    lines += text("board_gametype", 24, 22, "ui\\large_ui", "#FFFFFFFF")
    lines += text("board_map", 46, 16, "ui\\small_ui", SETTINGS_BLUE)
    lines += text("board_limits", 62, 16, "ui\\small_ui", SETTINGS_BLUE)
    for name, x, y, width in (("board_kind", 0, 82, BROWSER_PILL), ("board_tick", BROWSER_PILL + 4, 82, BROWSER_PILL),
                              ("board_opence", 0, 100, BROWSER_WIDE_PILL)):
        panel.append(f'<child widget="{base}/{name}" x="{inner_left + x}" y="{top + y}"/>')
        lines += _widget(f"{base}/{name}", [("type", "text"), ("controller", 1), ("width", width),
                                           ("height", PART_PILL_HEIGHT), ("bitmap", part_pill(width)),
                                           ("text_y", PILL_TEXT_Y),
                                           ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"), ("align", "center"),
                                           ("text_flags", "no_focus_test")], [])
    # (a network game's host: the game after it, its playlist's or a change
    # asked for, on a line: lobby_board_update)
    lines += text("board_after_label", LOBBY_THEN, 16, "ui\\small_ui", PART_DIM, "THEN", width=42, wide_layout=None)
    panel.append(f'<child widget="{base}/board_after" x="{inner_left + 44}" y="{top + LOBBY_THEN}"/>')
    lines += _part_text(f"{base}/board_after", [("width", inner - 44), ("height", 16), ("font", "ui\\small_ui"),
                                                ("color", SETTINGS_BLUE), ("wide", grown)])
    # (how the game is: the countdown, waiting for players, how another
    # player joins, why the bots do not play: lobby_board_update)
    lines += text("board_status", LOBBY_STATUS, LOBBY_HOST - LOBBY_STATUS - 2, "ui\\small_ui", SETTINGS_BLUE)
    lines += text("board_waiting", LOBBY_HOST + 2 * LOBBY_BUTTON_STEP, LOBBY_START[1], "ui\\large_ui", SETTINGS_BLUE,
                  align="center")
    children.append(f'<child widget="{base}/board_panel"{pointer}/>')
    lines += _widget(f"{base}/board_panel", [("controller", 1), ("left", panel_left), ("top", top),
                                             ("width", panel_width), ("height", height),
                                             ("bitmap", part_panel(*LOBBY_PANEL[2:])),
                                             ("wide", wide(*LOBBY_WIDE_PANEL))], panel)
    # (what takes the focus: the players (left and right their team, a
    # click a column's; A or Start the host's start), the bots' rows, GAME
    # SETTINGS, START GAME and the footer's prompts)
    controls = wide(panel_moved, panel_grown)
    start = '<on event="start" run="port lobby start"/>'
    items = [f'<child widget="{base}/board_players" x="{LOBBY_LIST_X}" y="{top}"/>']
    lines += _widget(f"{base}/board_players", [("width", players_width), ("height", height),
                                               ("wide", wide(-WIDE_HALF, LOBBY_WIDE_PLAYERS))],
                     ['<on event="left" run="port lobby team red"/>', '<on event="right" run="port lobby team blue"/>',
                      '<on event="a" run="port lobby team click"/>', start,
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    # (the host's bots, any game's but co-op's: _bot_spinner)
    for index, (key, label, choices) in enumerate(BOTS_ROWS):
        spinner_pairs, load = _bot_spinner(key, choices)
        items.append(f'<child widget="{base}/board_{key}" x="{inner_left}" '
                     f'y="{top + LOBBY_BOTS + LOBBY_CONTROL_HEIGHT * index}"/>')
        spinner_x, spinner_w = 70, 84
        lines += _widget(f"{base}/board_{key}", [("width", inner), ("height", LOBBY_CONTROL_HEIGHT),
                                                 ("flags", "pass_unhandled_to_focused_child"),
                                                 ("bitmap", part_highlight(inner, LOBBY_CONTROL_HEIGHT)),
                                                 ("wide", controls)],
                         [f'<child widget="{base}/board_{key}_label" x="8"/>',
                          f'<child widget="{base}/board_{key}_spinner" x="{spinner_x}"/>'])
        lines += _widget(f"{base}/board_{key}_label", [("type", "text"), ("controller", 1), ("width", 60),
                                                       ("height", LOBBY_CONTROL_HEIGHT), ("text", label),
                                                       ("font", "ui\\small_ui"), ("color", SETTINGS_BLUE),
                                                       ("text_y", caps_text_y(LOBBY_CONTROL_HEIGHT))], [])
        lines += _widget(f"{base}/board_{key}_spinner",
                         [("type", "spinner"), ("top", caps_text_y(LOBBY_CONTROL_HEIGHT)), ("width", spinner_w),
                          ("height", LOBBY_CONTROL_HEIGHT - 2 * caps_text_y(LOBBY_CONTROL_HEIGHT)),
                          ("flags", "pass_unhandled_to_focused_child left_right_tabs_items"),
                          *spinner_pairs, ("font", "ui\\small_ui"),
                          ("color", "#FFFFFFFF"), ("align", "center"), ("text_y", 0),
                          ("header_bitmap", "bitmaps/arrow_sm_left"), ("footer_bitmap", "bitmaps/arrow_sm_right"),
                          ("header_bounds", arrows_bounds(LOBBY_CONTROL_HEIGHT, 0, spinner_w + 3)[0]),
                          ("footer_bounds", arrows_bounds(LOBBY_CONTROL_HEIGHT, 0, spinner_w + 3)[1]),
                          ("wide", wide(panel_grown))],
                         [load, start, '<on event="left_mouse" run="mouse spinner 1wide click"/>'])
    items += [f'<child widget="{base}/board_host" x="{inner_left}" y="{top + LOBBY_HOST}"/>',
              f'<child widget="{base}/board_settings" x="{inner_left}" y="{top + LOBBY_HOST + LOBBY_BUTTON_STEP}"/>',
              f'<child widget="{base}/board_start" x="{inner_left}" y="{top + LOBBY_HOST + 2 * LOBBY_BUTTON_STEP}"/>',
              f'<child widget="{base}/board_prompts" y="414"/>']
    # (a network game's host: Host Controls over the lobby, its players,
    # map and gametype, playlist and bans before the game starts)
    lines += _widget(f"{base}/board_host", [("type", "text"), ("width", inner), ("height", LOBBY_CONTROL_HEIGHT),
                                            ("bitmap", part_outline(inner, LOBBY_CONTROL_HEIGHT)),
                                            ("wide", controls), ("text", "HOST CONTROLS"),
                                            ("font", "ui\\small_ui"), ("color", "#FFCFE3FF"), ("align", "center"),
                                            ("text_y", caps_text_y(LOBBY_CONTROL_HEIGHT))],
                     [f'<on event="a" run="port host open" open="{HOST_CONTROLS}/host_controls_screen" '
                      'branch="true"/>', start, '<on event="left_mouse" run="mouse emit accept event"/>'])
    lines += _widget(f"{base}/board_settings", [("type", "text"), ("width", inner), ("height", LOBBY_CONTROL_HEIGHT),
                                                ("bitmap", part_outline(inner, LOBBY_CONTROL_HEIGHT)),
                                                ("wide", controls), ("text", "GAME SETTINGS"),
                                                ("font", "ui\\small_ui"), ("color", "#FFCFE3FF"), ("align", "center"),
                                                ("text_y", caps_text_y(LOBBY_CONTROL_HEIGHT))],
                     ['<on event="a" run="port lobby settings"/>', start,
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    # (its words the game's: START GAME, or the countdown; from the left, as
    # a key's picture in them is not measured with them)
    lines += _widget(f"{base}/board_start", [("type", "text"), ("width", LOBBY_START[0]), ("height", LOBBY_START[1]),
                                             ("bitmap", part_button(*LOBBY_START)), ("wide", controls),
                                             ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"), ("text_x", 12),
                                             ("text_y", caps_text_y(LOBBY_START[1]))],
                     ['<on event="a" run="port lobby start"/>', start,
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    children.append(f'<child widget="{base}/board_list"{pointer}/>')
    lines += _widget(f"{base}/board_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                            ("flags", "pass_unhandled_to_focused_child up_down_tabs_items")],
                     ['<data input="net splitscreen prejoin players"/>', '<data input="port lobby board update"/>',
                      *items])
    # (CHANGE TEAM's keys the arrows, the keyboard's and the D-pad's alike:
    # the spinners' arrows before its words)
    team_prompt = LOBBY_PROMPTS[0]
    lines += _prompts(base, "board_prompts", LOBBY_PROMPTS, defined=(team_prompt[0],), lingering=True)
    _, words, x, width, handler = team_prompt
    lines += _widget(f"{base}/{team_prompt[0]}", [("type", "text"), ("width", width), ("height", PART_PROMPT_HEIGHT),
                                                  ("wide", prompt_wide(x, width)),
                                                  ("bitmap", part_highlight(width, PART_PROMPT_HEIGHT)),
                                                  ("text", words), ("font", "ui\\small_ui"), ("color", PART_TEXT),
                                                  ("text_x", 30), ("text_y", caps_text_y(PART_PROMPT_HEIGHT))],
                     [handler, handler.replace('event="a"', 'event="start"'),
                      '<on event="left_mouse" run="mouse emit accept event"/>',
                      f'<child widget="{base}/prompt_team_left" x="8" y="5"/>',
                      f'<child widget="{base}/prompt_team_right" x="18" y="5"/>'])
    for way in ("left", "right"):
        lines += _widget(f"{base}/prompt_team_{way}", [("width", 6), ("height", 12),
                                                      ("bitmap", f"bitmaps/arrow_sm_{way}")], [])
    return children, lines


def _lobby() -> list:
    """the lobby the host's and the joining players wait in (the Xbox's
    pregame's functions, which need no widget of theirs): up to the port's
    128 players, scrolling; the game's map and gametype; the countdown"""
    base = f"{MT}/lobby"
    # (split screen: another controller's START joins it, its B leaves alone:
    # menu_functions.c's lobby_join. After a game it is the only screen,
    # network_game_reset_to_pregame_ui opening it in place of the Xbox's
    # pregame: leaving it goes to the main menu, as the PC version's postgame
    # screens do)
    # (its players in a column for each team and the details panel,
    # _lobby_board; the touchscreen's panel and buttons, _touch_lobby_board)
    board_children, board = _lobby_board(base)
    lines = _widget(f"{base}/lobby_screen", [("width", 640), ("height", 480),
                                             ("flags", "pass_unhandled_to_focused_child main_menu_if_no_history"),
                                             ("bitmap", "bitmaps/gradient")],
                    ['<on event="created" run="port lobby open"/>',
                     '<on event="created" run="net server accept conx"/>',
                     '<on event="created" run="net server allow start"/>',
                     '<on event="b" run="port lobby leave" back="true"/>',
                     '<on event="back" run="port lobby leave" back="true"/>',
                     f'<on event="start" run="port lobby join" open="{base}/player_profile_screen" branch="true"/>',
                     '<on event="x" run="port lobby add player"/>',
                     # (a dedicated server's map vote: its screen, opened as
                     # the vote begins by a posted Y, and again with Y while
                     # it runs: menu_functions.c's map_vote_lobby_check; the
                     # invite's Y otherwise, the handler after it)
                     f'<on event="y" run="port map vote open" open="{base}/map_vote/map_vote_screen" branch="true"/>',
                     '<on event="y" run="port lobby invite"/>',
                     *board_children, *_touch_lobby_board(base)[0]])
    lines += board
    lines += _header(f"{base}/header_lobby", f"{base}/header_lobby")
    lines += _widget(f"{base}/lobby_join_help", [("type", "text"), ("controller", 1), ("left", 355), ("top", 446),
                                                 ("width", 275), ("height", 24), ("font", "ui\\small_ui"),
                                                 ("color", "#FF2896FF"), ("align", "right"), ("text_y", 5),
                                                 ("text_flags", "no_focus_test")], [])
    # (the panel of a game under way's lobby, before joining it: below)
    lines += _widget(f"{base}/lobby_desc", [("width", 640), ("height", 480)],
                     ['<child widget="main_menu/current_profile_name"/>',
                      f'<child widget="{base}/lobby_right_item" x="22" y="2"/>'])
    lines += _widget(f"{base}/lobby_right_item", [("controller", 1), ("left", 406), ("top", 75), ("width", 162),
                                                  ("height", 326),
                                                  ("bitmap", "bitmaps/spinner_list_3_wide_item_background")],
                     # (a campaign level's picture and name in place of the
                     # map's, for network co-op: menu_functions.c's
                     # lobby_map_show)
                     [f'<child widget="{base}/lobby_map_pic"/>', f'<child widget="{base}/lobby_map_name"/>',
                      '<child widget="main_menu/solo_level_select/replay_level_right_pic"/>',
                      '<child widget="main_menu/solo_level_select/replay_level_right_name"/>',
                      f'<child widget="{base}/lobby_game_data"/>'])
    lines += _widget(f"{base}/lobby_map_pic", [("controller", 1), ("left", 419), ("top", 87), ("width", 140),
                                               ("height", 114), ("bitmap", "ui\\shell\\bitmaps\\mp_map_grafix")], [])
    lines += _widget(f"{base}/lobby_map_name", [("type", "text"), ("controller", 1), ("left", 417), ("top", 204),
                                                ("width", 146), ("height", 43), ("string_list", "main_menu/mp_map_list"),
                                                ("font", "ui\\large_ui"), ("color", "#FF2896FF")], [])
    lines += _widget(f"{base}/lobby_game_data", [("type", "text"), ("controller", 1), ("left", 417), ("top", 250),
                                                 ("width", 146), ("height", 144), ("font", "ui\\small_ui"),
                                                 ("color", "#FF2896FF")], [])
    # a dedicated server's map vote (network_map_vote.c, OpenCE's screen):
    # its choices a row each (A votes), the focused one's map at the right
    # with the time left; B (or the vote's end) goes back to the lobby
    vote = f"{base}/map_vote"
    lines += _widget(f"{vote}/map_vote_screen", [("width", 640), ("height", 480),
                                                 ("flags", "pass_unhandled_to_focused_child"),
                                                 ("bitmap", "bitmaps/gradient")],
                     ['<on event="b" back="true"/>', '<on event="back" back="true"/>',
                      '<child widget="main_menu/new_select/sel_list_desc_bkd"/>',
                      f'<child widget="{vote}/map_vote_list"/>',
                      f'<child widget="{vote}/map_vote_title"/>'])
    lines += _widget(f"{vote}/map_vote_title", [("type", "text"), ("controller", 1), ("left", 30), ("top", 30),
                                                ("width", 580), ("height", 36), ("text", "VOTE FOR THE NEXT GAME"),
                                                ("font", "ui\\large_ui"), ("color", "#FFFFFFFF"),
                                                ("text_flags", "no_focus_test")], [])
    vote_rows = [f'<child widget="{vote}/list_item_{index}" x="20" y="{73 + 30 * index}"/>' for index in range(8)]
    lines += _widget(f"{vote}/map_vote_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                               ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                                               ("description", f"{vote}/map_vote_desc")],
                     ['<data input="port map vote update"/>', *vote_rows,
                      f'<child widget="{vote}/map_vote_button_bar" y="414"/>'])
    for index in range(8):
        lines += _widget(f"{vote}/list_item_{index}",
                         [("width", 390), ("height", 28),
                          ("bitmap", "bitmaps/sel_list_item_bkd_top" if index == 0 else "bitmaps/sel_list_item_bkd"),
                          ("font", "ui\\large_ui"), ("color", "#FF2896FF"), ("align", "center"), ("text_y", 3)],
                         ['<on event="a" run="port map vote choose"/>',
                          '<on event="start" run="port map vote choose"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>',
                          '<child widget="main_menu/new_select/list_item_text" x="25"/>',
                          '<child widget="main_menu/new_select/list_item_arrows"/>'])
    lines += _widget(f"{vote}/map_vote_desc", [("width", 640), ("height", 480)],
                     ['<child widget="main_menu/current_profile_name"/>',
                      f'<child widget="{base}/lobby_right_item" x="22" y="2"/>'])
    lines += _widget(f"{vote}/map_vote_button_bar", [("type", "column_list"), ("width", 640), ("height", 28),
                                                     ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                     [f'<child widget="{vote}/map_vote_button_lobby" x="510" y="1"/>'])
    lines += _widget(f"{vote}/map_vote_button_lobby", [("type", "text"), ("width", 128), ("height", 24),
                                                       ("bitmap", "bitmaps/text_button_background"),
                                                       ("text", "LOBBY"), ("font", "ui\\small_ui"),
                                                       ("color", "#FFFFFFFF"), ("align", "center"), ("text_y", 2)],
                     ['<on event="a" run="mouse emit back event"/>', '<on event="start" run="mouse emit back event"/>',
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    # a split screen player's profile, chosen as they join the lobby (any
    # controller's presses: Co-op's rows; the host's countdown waits)
    lines += _widget(f"{base}/player_profile_screen", [("width", 640), ("height", 480),
                                                       ("flags", "pass_unhandled_to_focused_child"),
                                                       ("bitmap", "bitmaps/gradient")],
                     ['<on event="created" run="net server defer start"/>',
                      '<child widget="main_menu/new_select/sel_list_desc_bkd"/>',
                      f'<child widget="{base}/player_profile_list"/>',
                      f'<child widget="{base}/header_add_player"/>',
                      f'<child widget="{base}/player_profile_help" x="20" y="416"/>'])
    lines += _header(f"{base}/header_add_player", f"{base}/header_add_player")
    lines += _widget(f"{base}/player_profile_list",
                     [("type", "column_list"), ("width", 640), ("height", 480),
                      ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                      ("description", "main_menu/profile_manager/player_profile_extended_desc")],
                     ['<data input="3wide player profile list update"/>',
                      '<on event="created" run="port lobby player list initialize"/>',
                      '<on event="deleted" run="player profile list dispose"/>',
                      '<on event="custom_activation" run="port lobby player choose" back="true" branch="true"/>',
                      *[f'<child widget="{MT}/coop/list_item_{index}" x="20" y="{73 + 30 * index}"/>'
                        for index in range(11)],
                      f'<child widget="{MT}/coop/player_2_button_bar" y="414"/>'])
    lines += _widget(f"{base}/player_profile_help", [("type", "text"), ("width", 350), ("height", 24),
                                                     ("text", "The new player's profile."),
                                                     ("font", "ui\\small_ui"), ("color", "#FF2896FF"), ("text_y", 5),
                                                     ("text_flags", "no_focus_test")], [])
    # a game under way's lobby, before joining it (the browser's rows of
    # games in progress): what its advertisement tells, JOIN GAME. Split
    # screen players join here, as in the lobby, before JOIN GAME: the game
    # starts at once for the machine, with the players it brings
    lines += _widget(f"{base}/preview_screen", [("width", 640), ("height", 480),
                                                ("flags", "pass_unhandled_to_focused_child"),
                                                ("bitmap", "bitmaps/gradient")],
                     ['<on event="created" run="port lobby open"/>',
                      '<on event="b" run="port lobby preview leave" back="true"/>',
                      '<on event="back" run="port lobby preview leave" back="true"/>',
                      f'<on event="start" run="port lobby preview add" open="{base}/player_profile_screen" branch="true"/>',
                      '<child widget="main_menu/new_select/sel_list_desc_bkd"/>',
                      f'<child widget="{base}/preview_list"/>',
                      f'<child widget="{base}/header_lobby"/>',
                      f'<child widget="{base}/lobby_join_help"/>'])
    lines += _widget(f"{base}/preview_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                              ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                                              ("description", f"{base}/lobby_desc")],
                     ['<data input="port lobby preview update"/>',
                      f'<child widget="{base}/preview_status" x="30" y="75"/>',
                      f'<child widget="{base}/preview_button_bar" y="414"/>'])
    lines += _widget(f"{base}/preview_status", [("type", "text"), ("controller", 1), ("width", 360), ("height", 300),
                                                ("font", "ui\\large_ui"), ("color", "#FF2896FF")], [])
    lines += _widget(f"{base}/preview_button_bar", [("type", "column_list"), ("width", 640), ("height", 28),
                                                    ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                     [f'<child widget="{base}/preview_button_join" x="250" y="1"/>',
                      f'<child widget="{base}/preview_button_add" x="380" y="1"/>',
                      f'<child widget="{base}/preview_button_back" x="510" y="1"/>'])
    for key, caption, run in (("join", "JOIN GAME", "port lobby preview join"),
                              ("add", "ADD PLAYER", "port lobby add player"),
                              ("back", "BACK", "mouse emit back event")):
        lines += _widget(f"{base}/preview_button_{key}", [("type", "text"), ("width", 128), ("height", 24),
                                                         ("bitmap", "bitmaps/text_button_background"),
                                                         ("text", caption), ("font", "ui\\small_ui"),
                                                         ("color", "#FFFFFFFF"), ("align", "center"), ("text_y", 2)],
                         [f'<on event="a" run="{run}"/>', f'<on event="start" run="{run}"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>'])
    return lines


def _coop() -> list:
    """Co-op, the campaign for two players on this machine in split screen
    (the Xbox's Cooperative Play): Multiplayer's CO-OP CAMPAIGN, then player
    2's profile, chosen with player 2's controller (its rows take any
    controller's presses, as the shared rows do only controller 1's), then
    New Game's levels and difficulty, which either player's controller uses
    (ui_widget.c's widget_takes_events_of_controller; menu_functions.c's
    coop_begin)"""
    base = f"{MT}/coop"
    lines = _widget(f"{MT}/multiplayer_type_coop_item",
                    [("type", "text"), ("left", 51), ("width", 232), ("height", 32), ("bitmap", "bitmaps/list_item_bkd"),
                     ("string_list", f"{MT}/multiplayer_options"), ("string_index", 7), ("font", "ui\\large_ui"),
                     ("color", "#FF2896FF"), ("text_x", 13), ("text_y", 5)],
                    [f'<on event="a" run="port coop begin" open="{base}/player_2_profile_screen"/>',
                     f'<on event="start" run="port coop begin" open="{base}/player_2_profile_screen"/>',
                     '<on event="left_mouse" run="mouse emit accept event"/>'])
    # (ONLINE CO-OP, under Create Game: hosting over the Internet, the map
    # list opening on the campaign's levels, menu_functions.c's
    # multiplayer_mode_set and map_list_initialize)
    lines += _widget(f"{MT}/multiplayer_type_online_coop_item",
                     [("type", "text"), ("left", 51), ("width", 232), ("height", 32), ("bitmap", "bitmaps/list_item_bkd"),
                      ("string_list", f"{MT}/multiplayer_options"), ("string_index", 8), ("font", "ui\\large_ui"),
                      ("color", "#FF2896FF"), ("text_x", 13), ("text_y", 5)],
                     ['<on event="a" run="join controller to mp game"/>',
                      f'<on event="a" run="mp type set mode" open="{MT}/connected/connected_map_select_wrapper"/>',
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    lines += _widget(f"{base}/player_2_profile_screen", [("width", 640), ("height", 480),
                                                         ("flags", "pass_unhandled_to_focused_child"),
                                                         ("bitmap", "bitmaps/gradient")],
                     ['<child widget="main_menu/new_select/sel_list_desc_bkd"/>',
                      f'<child widget="{base}/player_2_profile_list"/>',
                      f'<child widget="{base}/header_player_2"/>',
                      f'<child widget="{base}/player_2_help" x="20" y="416"/>'])
    lines += _header(f"{base}/header_player_2", f"{base}/header_player_2")
    rows = [f'<child widget="{base}/list_item_{index}" x="20" y="{73 + 30 * index}"/>' for index in range(11)]
    lines += _widget(f"{base}/player_2_profile_list",
                     [("type", "column_list"), ("width", 640), ("height", 480),
                      ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                      ("description", "main_menu/profile_manager/player_profile_extended_desc")],
                     ['<data input="3wide player profile list update"/>',
                      '<on event="created" run="port coop player 2 list initialize"/>',
                      '<on event="deleted" run="player profile list dispose"/>',
                      '<on event="custom_activation" run="port coop player 2" '
                      f'open="{CAMPAIGN}/mission_screen" branch="true"/>',
                      *rows, f'<child widget="{base}/player_2_button_bar" y="414"/>'])
    for index in range(11):
        lines += _widget(f"{base}/list_item_{index}",
                         [("width", 390), ("height", 28),
                          ("bitmap", "bitmaps/sel_list_item_bkd_top" if index == 0 else "bitmaps/sel_list_item_bkd"),
                          ("font", "ui\\large_ui"), ("color", "#FF2896FF"), ("align", "center"), ("text_y", 3)],
                         ['<on event="a" run="single prev cl item activated"/>',
                          '<on event="start" run="single prev cl item activated"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>',
                          '<child widget="main_menu/new_select/list_item_text" x="25"/>',
                          '<child widget="main_menu/new_select/list_item_arrows"/>'])
    lines += _widget(f"{base}/player_2_help", [("type", "text"), ("width", 350), ("height", 24),
                                               ("text", "Player 2: choose with your controller."),
                                               ("font", "ui\\small_ui"), ("color", "#FF2896FF"), ("text_y", 5),
                                               ("text_flags", "no_focus_test")], [])
    lines += _widget(f"{base}/player_2_button_bar", [("type", "column_list"), ("width", 640), ("height", 28),
                                                     ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                     ['<data input="common button bar update"/>',
                      '<child widget="main_menu/profile_manager/profile_manager_button_ok" x="380" y="1"/>',
                      '<child widget="common_button_back" x="510" y="1"/>'])
    return lines


# ---------- the bots (port/linux/game/bots.c): every lobby but co-op's has
# the host's bots' rows (lobby_menu.inc's lobby_board_bots_rows), BOTS's
# spinner the choices (network_host_controls.c's, in this order: NONE, ADD
# n, FILL TO n; n one at a time to 16, then by 4s to bots.h's BOTS_MAXIMUM;
# FILL TO from 2), which lobby_menu.inc writes, and BOT SKILL's and BOT
# TEAMS' their settings'. Each row's key, its label and its [(shown, value)]
BOTS_MAXIMUM = 64


def _bot_numbers(least: int) -> list:
    return [*range(least, 17), *range(20, BOTS_MAXIMUM + 1, 4)]


BOT_CHOICES = ["NONE", *(f"ADD {n}" for n in _bot_numbers(1)), *(f"FILL TO {n}" for n in _bot_numbers(2))]
BOTS_ROWS = [
    ("bots_count", "BOTS", [(choice, None) for choice in BOT_CHOICES]),
    ("bots_skill", "SKILL", [("EASY", "easy"), ("NORMAL", "normal"), ("HEROIC", "heroic"),
                                 ("LEGENDARY", "legendary")]),
    ("bots_teams", "TEAMS", [("EVEN", "even"), ("AGAINST YOU", "against")]),
]
# (Server Setup's rows' step)
SERVER_SETTINGS_SPACING = 20
# the setup options' screens' (co-op's, map sharing's, OpenCE's options:
# _setup_option_screen)
SETUP_OPTION_PITCH = 30
# Server Setup in a game of this machine alone: its line in the places of
# the network's rows (GAME, INVITE LINK), which it hides
LOCAL_NOTE_PLACE = 2
LOCAL_NOTE = ("OFFLINE: this computer alone, no network. Add bots in the\\nlobby; more players join there with "
              "another controller.")


def _bot_spinner(key: str, choices: list) -> tuple:
    """a bots' row's spinner's strings, and its setting and values
    (bots.skill's, bots.teams'), or none (BOTS: lobby_menu.inc's), with how
    it loads"""
    pairs = [("strings", "|".join(shown for shown, _ in choices))]
    if choices[0][1] is None:
        return pairs, '<on event="created" run="port lobby bots load"/>'
    pairs += [("setting", f"bots.{key.split('_', 1)[1]}"), ("values", "|".join(value for _, value in choices))]
    return pairs, '<on event="created" run="port setting load"/>'


def _bots() -> list:
    """Multiplayer's PLAY WITH BOTS, under Create Game: a game of this
    machine alone, the map list then on (multiplayer maps only), as Create
    Game's others"""
    return _widget(f"{MT}/multiplayer_type_create_bots_item",
                   [("type", "text"), ("left", 51), ("width", 232), ("height", 32), ("bitmap", "bitmaps/list_item_bkd"),
                    ("string_list", f"{MT}/multiplayer_options"), ("string_index", 9), ("font", "ui\\large_ui"),
                    ("color", "#FF2896FF"), ("text_x", 13), ("text_y", 5)],
                   ['<on event="a" run="join controller to mp game"/>',
                    f'<on event="a" run="mp type set mode" open="{MT}/connected/connected_map_select_wrapper"/>',
                    '<on event="left_mouse" run="mouse emit accept event"/>'])


def _item_options_extras() -> list:
    """Item Options' rows of the port's: the map's weapons (YES or NO), and
    the loadout, CATEGORY (the weapon set) or CUSTOM (each player's primary
    and secondary weapons)"""
    base = "main_menu/settings_select/multiplayer_setup/item_options_edit"
    lines = []
    for key, strings, label in (("map_weapons", "var_map_weapons", 8), ("loadout", "var_loadout", 5),
                                ("primary_weapon", "var_loadout_weapon", 6),
                                ("secondary_weapon", "var_loadout_weapon", 7)):
        lines += _widget(f"{base}/op_{key}", [("width", 512), ("height", 28),
                                               ("flags", "pass_unhandled_to_focused_child"),
                                               ("bitmap", "bitmaps/option_bkds"), ("color", "#FF2896FF")],
                         [f'<child widget="{base}/{key}_label"/>',
                          f'<child widget="{base}/{key}_spinner" x="286" y="1"/>'])
        lines += _widget(f"{base}/{key}_label", [("type", "text"), ("controller", 1), ("width", 300), ("height", 22),
                                                   ("string_list", f"{base}/item_options_labels"),
                                                   ("string_index", label), ("font", "ui\\large_ui"),
                                                   ("color", "#FF2896FF"), ("text_x", 13), ("text_y", 4)], [])
        lines += _widget(f"{base}/{key}_spinner",
                         [("type", "spinner"), ("top", 2), ("width", 206), ("height", 20),
                          ("flags", "pass_unhandled_to_focused_child left_right_tabs_items"),
                          ("string_list", f"{base}/{strings}"), ("font", "ui\\large_ui"), ("color", "#FF2896FF"),
                          ("align", "center"), ("text_y", 4), ("list_flags", "items_from_strings"),
                          ("header_bitmap", "bitmaps/arrow_sm_left"), ("footer_bitmap", "bitmaps/arrow_sm_right"),
                          ("header_bounds", "7 -13 19 -7"), ("footer_bounds", "7 208 19 214")],
                         ['<on event="left_mouse" run="mouse spinner 1wide click"/>'])
    lines += _strings(f"{base}/var_map_weapons", ["YES", "NO"])
    lines += _strings(f"{base}/var_loadout", ["CATEGORY", "CUSTOM"])
    lines += _strings(f"{base}/var_loadout_weapon", LOADOUT_WEAPONS)
    return lines


def _vehicle_options_extras() -> list:
    """the gametype's VEHICLE RIDING, a row of the vehicle options, under
    RESPAWN TIME (WIDGET_PATCHES)"""
    base = VEHICLE_EDIT
    key = "vehicle_riding"
    lines = _widget(f"{base}/op_{key}", [("width", 512), ("height", 28),
        ("flags", "pass_unhandled_to_focused_child"), ("bitmap", "bitmaps/option_bkds"),
        ("color", "#FF2896FF")], [f'<child widget="{base}/{key}_label"/>',
        f'<child widget="{base}/{key}_spinner" x="286" y="1"/>'])
    lines += _widget(f"{base}/{key}_label", [("type", "text"), ("controller", 1),
        ("width", 280), ("height", 22), ("string_list", f"{base}/vehicle_options_labels"),
        ("string_index", 9), ("font", "ui\\large_ui"), ("color", "#FF2896FF"),
        ("text_x", 13), ("text_y", 4)], [])
    lines += _widget(f"{base}/{key}_spinner", [("type", "spinner"), ("top", 2),
        ("width", 206), ("height", 20), ("flags", "pass_unhandled_to_focused_child left_right_tabs_items"),
        ("string_list", f"{base}/var_{key}"), ("font", "ui\\large_ui"),
        ("color", "#FF2896FF"), ("align", "center"), ("text_y", 4),
        ("list_flags", "items_from_strings"), ("header_bitmap", "bitmaps/arrow_sm_left"),
        ("footer_bitmap", "bitmaps/arrow_sm_right"), ("header_bounds", "7 -13 19 -7"),
        ("footer_bounds", "7 208 19 214")], ['<on event="left_mouse" run="mouse spinner 1wide click"/>'])
    return lines + _strings(f"{base}/var_{key}", ["ON", "OFF"])


def _player_options_extras() -> list:
    """The host's aim-assist policy and shield effects, hidden while editing
    saved gametypes."""
    base = PLAYER_EDIT
    lines = []
    for key, label_index, words in (("aim_assist", 8, ["ALLOWED", "BLOCK M+KB"]),
                                    ("shield_effects", 9, SHIELD_EFFECTS)):
        lines += _widget(f"{base}/op_{key}", [("width", 512), ("height", 28),
            ("flags", "pass_unhandled_to_focused_child"), ("bitmap", "bitmaps/option_bkds"),
            ("color", "#FF2896FF")], [f'<child widget="{base}/{key}_label"/>',
            f'<child widget="{base}/{key}_spinner" x="286" y="1"/>'])
        lines += _widget(f"{base}/{key}_label", [("type", "text"), ("controller", 1),
            ("width", 280), ("height", 22), ("string_list", f"{base}/player_options_labels"),
            ("string_index", label_index), ("font", "ui\\large_ui"), ("color", "#FF2896FF"),
            ("text_x", 13), ("text_y", 4)], [])
        lines += _widget(f"{base}/{key}_spinner", [("type", "spinner"), ("top", 2),
            ("width", 206), ("height", 20), ("flags", "pass_unhandled_to_focused_child left_right_tabs_items"),
            ("string_list", f"{base}/var_{key}"), ("font", "ui\\large_ui"),
            ("color", "#FF2896FF"), ("align", "center"), ("text_y", 4),
            ("list_flags", "items_from_strings"), ("header_bitmap", "bitmaps/arrow_sm_left"),
            ("footer_bitmap", "bitmaps/arrow_sm_right"), ("header_bounds", "7 -13 19 -7"),
            ("footer_bounds", "7 208 19 214")], ['<on event="left_mouse" run="mouse spinner 1wide click"/>'])
    return lines + _strings(f"{base}/var_aim_assist", ["ALLOWED", "BLOCK M+KB"]) + \
        _strings(f"{base}/var_shield_effects", SHIELD_EFFECTS)


def _opence_options() -> list:
    """the gametype editor's GOAT H1 OPTIONS (OPENCE_OPTIONS): its row, after the editor's own
    (as they are laid out), and its screen, as the gametype's options' are
    (_setup_option_screen), its spinners the gametype's (menu_functions.c's
    gametype_options), its header its words (no picture of its own)"""
    lines = _setup_option_screen(OPENCE_EDIT, "opence", OPENCE_ROWS)
    lines = [line.replace("port setup options init", "mp profile init opence options")
             .replace("port setup options save", "mp profile set opence options")
             .replace(f'bitmap="{OPENCE_EDIT}/header_opence"',
                      f'type="text" text="{OPENCE_OPTIONS}" font="ui\\large_ui" color="#FFFFFFFF" text_x="13" text_y="16"')
             for line in lines]
    lines += _widget(OPENCE_ITEM, [("type", "text"), ("left", 51), ("top", 309), ("width", 232), ("height", 32),
                                   ("bitmap", "bitmaps/list_item_bkd"), ("text", OPENCE_OPTIONS),
                                   ("font", "ui\\large_ui"), ("color", "#FF2896FF"), ("text_x", 13), ("text_y", 5)],
                     [f'<on event="a" open="{OPENCE_EDIT}/opence_screen"/>',
                      f'<on event="start" open="{OPENCE_EDIT}/opence_screen"/>',
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    return lines


def _gametype_rules_extras(folder: str) -> list:
    """Capture the Flag's or King of the Hill's rows of the port's
    (GAMETYPE_RULES_EXTRAS), as the PC version's rows of the screen are"""
    screen = GAMETYPE_RULES_EXTRAS[folder]
    lines = []
    for index, (key, _, strings, _) in enumerate(screen["rows"]):
        name = f"{folder}/{screen['prefix']}{key}"
        lines += _widget(f"{name}_label", [("type", "text"), ("controller", 1), ("width", screen["label_width"]),
                                           ("height", 22), ("string_list", f"{folder}/{screen['labels']}"),
                                           ("string_index", screen["label_index"] + index),
                                           ("font", "ui\\large_ui"), ("color", "#FF2896FF"), ("text_x", 13),
                                           ("text_y", 4)], [])
        lines += _widget(f"{name}_spinner",
                         [("type", "spinner"), ("left", 2), ("top", 2), ("width", 148), ("height", 20),
                          ("flags", "pass_unhandled_to_focused_child left_right_tabs_items"),
                          ("string_list", f"{folder}/var_{key}"), ("font", "ui\\large_ui"), ("color", "#FF2896FF"),
                          ("align", "center"), ("text_y", screen["text_y"]), ("list_flags", "items_from_strings"),
                          ("header_bitmap", "bitmaps/arrow_sm_left"), ("footer_bitmap", "bitmaps/arrow_sm_right"),
                          ("header_bounds", "7 -6 19 0"), ("footer_bounds", "7 150 19 156")],
                         ['<on event="left_mouse" run="mouse spinner 1wide click"/>'])
        lines += _widget(f"{folder}/op_{key}", [("width", 512), ("height", 28),
                                                ("flags", "pass_unhandled_to_focused_child"),
                                                ("bitmap", "bitmaps/option_bkds"), ("color", "#FF2896FF")],
                         [f'<child widget="{name}_label"/>', f'<child widget="{name}_spinner" x="320" y="1"/>'])
        lines += _strings(f"{folder}/var_{key}", strings)
    return lines


def _teamplay_options_extras() -> list:
    """Teamplay Options' rows of the port's: the gametype's FORCE TEAM
    SPAWNS (game_engine.c), in both copies, then the host's voice chat
    (port/linux/game/network_voice.c) and vote kicks (network_votekick.c),
    in Server Setup's copy only (menu_functions.c's gametype_options_init),
    kept in config.toml"""
    lines = []
    for index, (key, label, strings, _) in enumerate(TEAMPLAY_EXTRA_ROWS):
        lines += _widget(f"{TEAMPLAY_EDIT}/op_{key}", [("width", 512), ("height", 28),
                                                       ("flags", "pass_unhandled_to_focused_child"),
                                                       ("bitmap", "bitmaps/option_bkds"), ("color", "#FF2896FF")],
                         [f'<child widget="{TEAMPLAY_EDIT}/{key}_label"/>',
                          f'<child widget="{TEAMPLAY_EDIT}/{key}_spinner" x="286" y="1"/>'])
        lines += _widget(f"{TEAMPLAY_EDIT}/{key}_label", [("type", "text"), ("controller", 1), ("width", 300),
                                                          ("height", 22),
                                                          ("string_list", f"{TEAMPLAY_EDIT}/teamplay_options_labels"),
                                                          ("string_index", 3 + index), ("font", "ui\\large_ui"),
                                                          ("color", "#FF2896FF"), ("text_x", 13), ("text_y", 4)], [])
        lines += _widget(f"{TEAMPLAY_EDIT}/{key}_spinner",
                         [("type", "spinner"), ("top", 2), ("width", 206), ("height", 20),
                          ("flags", "pass_unhandled_to_focused_child left_right_tabs_items"),
                          ("string_list", f"{TEAMPLAY_EDIT}/var_{key}"), ("font", "ui\\large_ui"),
                          ("color", "#FF2896FF"), ("align", "center"), ("text_y", 4),
                          ("list_flags", "items_from_strings"),
                          ("header_bitmap", "bitmaps/arrow_sm_left"), ("footer_bitmap", "bitmaps/arrow_sm_right"),
                          ("header_bounds", "7 -13 19 -7"), ("footer_bounds", "7 208 19 214")],
                         ['<on event="left_mouse" run="mouse spinner 1wide click"/>'])
        lines += _strings(f"{TEAMPLAY_EDIT}/var_{key}", strings)
    return lines


# the map lists' chooser (MAP_KIND_CHOOSER): its row (bitmaps/option_bkds_sm),
# its spinner's place and width in it (its words' capitals on the row's
# middle, half a unit high: a spinner draws its value from its box's top,
# large_ui's capitals LARGE_UI_ASCENT down), and its arrows' inset from the
# row's ends (issue 687: they were 3 units from them, against its curve)
MAP_KIND_ROW = (256, 28)
MAP_KIND_SPINNER = (9, (MAP_KIND_ROW[1] - LARGE_UI_CAPS) // 2 - LARGE_UI_ASCENT + LARGE_UI_CAPS, 238)
MAP_KIND_ARROW_INSET = 8


def map_kind_arrow_top() -> int:
    """the chooser's arrows' top in its spinner: their points (ARROW_SM_MIDDLE down the picture) where its
    words' capitals' middle is"""
    caps_middle = MAP_KIND_SPINNER[1] + LARGE_UI_ASCENT - LARGE_UI_CAPS / 2
    return int(caps_middle - ARROW_SM_MIDDLE) - MAP_KIND_SPINNER[1]


def _map_kind() -> list:
    """the map lists' first row (New Game's and the Map screen's), as the
    gametype list's chooser: a spinner of SINGLEPLAYER or MULTIPLAYER maps,
    or the Custom Edition maps of the custom_maps folder of either kind
    (menu_functions.c's map lists), for either controller (split screen
    co-op's New Game takes both)"""
    left, top, width = MAP_KIND_SPINNER
    lines = _widget(MAP_KIND_CHOOSER, [("width", MAP_KIND_ROW[0]), ("height", MAP_KIND_ROW[1]),
                                       ("flags", "pass_unhandled_to_focused_child"),
                                       ("bitmap", "bitmaps/option_bkds_sm"), ("font", "ui\\large_ui"),
                                       ("color", "#FF2896FF"), ("align", "center"), ("text_y", 3)],
                    [f'<child widget="{MAP_KIND_CHOOSER}_spinner" x="{left}" y="{top}"/>'])
    # (wider than the gametype chooser's, for CUSTOM SINGLEPLAYER, its
    # arrows MAP_KIND_ARROW_INSET in from the row's ends, their points on the
    # row's middle as its words' capitals are)
    arrow_top = map_kind_arrow_top()
    lines += _widget(f"{MAP_KIND_CHOOSER}_spinner",
                     [("type", "spinner"), ("width", width), ("height", 22), ("flags", "left_right_tabs_items"),
                      ("string_list", "main_menu/new_select/var_map_kinds"), ("font", "ui\\large_ui"),
                      ("color", "#FF2896FF"), ("align", "center"), ("text_y", 1), ("list_flags", "items_from_strings"),
                      ("header_bitmap", "bitmaps/arrow_sm_left"), ("footer_bitmap", "bitmaps/arrow_sm_right"),
                      ("header_bounds", f"{arrow_top} {MAP_KIND_ARROW_INSET - left} {arrow_top + 12} "
                                        f"{MAP_KIND_ARROW_INSET - left + ARROW_SM_WIDTH}"),
                      ("footer_bounds", f"{arrow_top} {MAP_KIND_ROW[0] - MAP_KIND_ARROW_INSET - left - ARROW_SM_WIDTH} "
                                        f"{arrow_top + 12} {MAP_KIND_ROW[0] - MAP_KIND_ARROW_INSET - left}")],
                     ['<on event="left_mouse" run="mouse spinner 1wide click"/>'])
    # (and the MCC maps installed, of either kind: menu_functions.c's MCC
    # browsers, mcc_maps.c)
    lines += _strings("main_menu/new_select/var_map_kinds",
                      ["SINGLEPLAYER", "MULTIPLAYER", "CUSTOM SINGLEPLAYER", "CUSTOM MULTIPLAYER", "MCC SINGLEPLAYER",
                       "MCC MULTIPLAYER"])
    return lines


# the map lists' description (the Map screen's and New Game's: the box beside
# the list, main_menu/new_select/sel_list_desc_bkd, whose picture is drawn at
# its size from the widget's corner, a frame MAP_DESC_FRAME with an edge
# MAP_DESC_EDGE wide). The port lays it out, not the PC version's tags: its
# picture, name and words in a column across the box, MAP_DESC_ROOM in from
# its edge either side, centred in it, the words wrapped to the column (text
# flags "wrap unbreak": the PC version's line breaks, written for its 146-unit
# column at the box's left, made spaces), so that the box's right is not left
# empty (issue 704). The widgets keep the PC version's names, which
# menu_functions.c's level_description finds them by
MAP_DESC_FRAME = (400, 73, 220, 335)
MAP_DESC_EDGE, MAP_DESC_ROOM = 2, 10
# (the picture at its size, ui.map's 140 by 114: CAMPAIGN_PICTURE; the name
# under it, room for two lines of large_ui; New Game's difficulty badges, the
# Xbox's small ones, at the column's foot; the gap between each and the next)
MAP_DESC_NAME_HEIGHT = 46
MAP_DESC_BADGE, MAP_DESC_BADGE_STEP = (44, 48), 50
MAP_DESC_GAP = 6
# (the two lists' descriptions: their folder, their widgets' names' start,
# the list of the names, the picture, and the description's own name)
MAP_DESCRIPTIONS = {
    "mp": (f"{MT}/mp_map_select", "mp_map", "main_menu/mp_map_list", "ui\\shell\\bitmaps\\mp_map_grafix",
           "mp_map_extended_desc"),
    "solo": ("main_menu/solo_level_select", "replay_level", "main_menu/map_list", "ui\\shell\\bitmaps\\sp_levels",
             "solo_level_extended_desc"),
}


def map_desc_column() -> tuple:
    """the description's column: its left and width (MAP_DESC_ROOM in from the box's edge either side), its top
    and bottom"""
    left, top, width, height = MAP_DESC_FRAME
    inset = MAP_DESC_EDGE + MAP_DESC_ROOM
    return left + inset, width - 2 * inset, top + inset, top + height - inset


def _map_description(kind: str) -> list:
    """a map list's description (MAP_DESCRIPTIONS): the picture, name and words of its own kind's map, and of the
    other's (each list shows either kind's maps: menu_functions.c's map lists), and on New Game's its difficulty
    badges"""
    folder, prefix, names, pictures, description = MAP_DESCRIPTIONS[kind]
    x, width, top, bottom = map_desc_column()
    picture_width, picture_height = CAMPAIGN_PICTURE
    name_top = top + picture_height + MAP_DESC_GAP
    words_top = name_top + MAP_DESC_NAME_HEIGHT + MAP_DESC_GAP
    badge_width, badge_height = MAP_DESC_BADGE
    badges_top = bottom - badge_height
    badges_left = x + (width - badge_width - 2 * MAP_DESC_BADGE_STEP) // 2
    other = MAP_DESCRIPTIONS["solo" if kind == "mp" else "mp"]
    item = f"{folder}/{prefix}_right_item"
    children = [f'<child widget="{folder}/{prefix}_right_{part}"/>' for part in ("name", "pic", "data")]
    if kind == "solo":
        children += [f'<child widget="{folder}/difficulty_indicator" x="{badges_left + MAP_DESC_BADGE_STEP * index}" '
                     f'y="{badges_top}"/>' for index in range(3)]
    children += [f'<child widget="{other[0]}/{other[1]}_right_{part}"/>' for part in ("name", "pic", "data")]
    children += [f'<child widget="main_menu/new_select/mcc_folder_{part}"/>' for part in ("name", "help")]
    lines = _widget(f"{folder}/{description}", [("width", 640), ("height", 480)],
                    ['<child widget="main_menu/current_profile_name"/>', f'<child widget="{item}"/>'])
    lines += _widget(item, [("controller", 1), ("left", x), ("top", top), ("width", width), ("height", bottom - top)],
                     children)

    def words(part, words_top, height, strings, font):
        return _widget(f"{folder}/{prefix}_right_{part}",
                       [("type", "text"), ("controller", 1), ("left", x), ("top", words_top), ("width", width),
                        ("height", height), ("string_list", strings), ("string_index", 2), ("font", font),
                        ("color", SETTINGS_BLUE), ("align", "center"), ("text_flags", "wrap unbreak")], [])

    lines += words("name", name_top, MAP_DESC_NAME_HEIGHT, names, "ui\\large_ui")
    lines += _widget(f"{folder}/{prefix}_right_pic",
                     [("controller", 1), ("left", x + (width - picture_width) // 2), ("top", top),
                      ("width", picture_width), ("height", picture_height), ("bitmap", pictures),
                      ("radius", ART_CORNER_RADIUS)], [])
    # (New Game's words end above its badges; the Map screen's, which has none, at the column's foot)
    words_bottom = badges_top - MAP_DESC_GAP if kind == "solo" else bottom
    lines += words("data", words_top, words_bottom - words_top, f"{folder}/map_data", "ui\\small_ui")
    # (an MCC collection's folder, in the place of a map: its name and what
    # to do, menu_functions.c's mcc_browser_description; the solo list's
    # description has them, which the Map screen's shows too)
    if kind == "solo":
        for part, part_top, part_bottom, font in (("name", name_top, words_top, "ui\\large_ui"),
                                                  ("help", words_top, words_bottom, "ui\\small_ui")):
            lines += _widget(f"main_menu/new_select/mcc_folder_{part}",
                             [("type", "text"), ("controller", 1), ("left", x), ("top", part_top), ("width", width),
                              ("height", part_bottom - part_top), ("font", font), ("color", SETTINGS_BLUE),
                              ("align", "center"), ("text_flags", "wrap")], [])
    return lines


# (the PC version's widgets the port writes its own of: tools/ce_menus.py
# leaves them out of their folders' files)
REPLACED_WIDGETS = {f"{folder}/{name}" for folder, prefix, _, _, description in MAP_DESCRIPTIONS.values()
                    for name in [description, *(f"{prefix}_right_{part}" for part in ("item", "name", "pic", "data"))]}


def favorite_star_frames(icons: Path) -> list:
    """the browsers' star's frames, 16 pixels square (FAVORITE_STAR_STYLES):
    Lucide's star filled and stroked in each frame's colours, the first
    frame empty"""
    blank = '<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" viewBox="0 0 24 24"/>\n'
    star = (icons / "star.svg").read_text()
    return [(blank, 16, 16)] + [
        (star.replace('fill="none"', f'fill="{fill}"').replace('stroke="currentColor"', f'stroke="{stroke}"')
         .replace('width="24"', 'width="16"').replace('height="24"', 'height="16"'), 16, 16)
        for fill, stroke in FAVORITE_STAR_STYLES[1:]]


def ping_bars_frames() -> list:
    """the ping bars' frames: three bars rising, those lit in the frame's
    colour, the rest dim"""
    frames = []
    for lit, color in enumerate(PING_BAR_COLORS):
        bars = []
        for bar in range(3):
            height = 6 + 4 * bar
            fill = color if color and bar < lit else "#2A4A6A"
            bars.append(f'<rect x="{3 + 7 * bar}" y="{16 - height}" width="5" height="{height}" rx="1" '
                        f'fill="{fill}"/>')
        frames.append(('<svg xmlns="http://www.w3.org/2000/svg" width="24" height="16" viewBox="0 0 24 16">'
                       + "".join(bars) + "</svg>\n", 24, 16))
    return frames


def _multiplayer_status() -> list:
    """Multiplayer's panel: in the place of the PC version's pictures, what
    is live for the item chosen, a headline and a line below it (the games
    online, an invite link copied, the campaign's next level:
    menu_functions.c's multiplayer_status_update), over the item's
    description"""
    lines = _widget(f"{MT}/multiplayer_status", [("type", "text"), ("controller", 1), ("left", 290), ("top", 96),
                                                 ("width", 295), ("height", 30), ("font", "ui\\large_ui"),
                                                 ("color", "#FFFFFFFF"), ("text_flags", "no_focus_test")], [])
    lines += _widget(f"{MT}/multiplayer_status_detail", [("type", "text"), ("controller", 1), ("left", 290),
                                                         ("top", 128), ("width", 295), ("height", 150),
                                                         ("font", "ui\\large_ui"), ("color", "#FF2896FF"),
                                                         ("text_flags", "no_focus_test")], [])
    # (the Server Browser's: ONLINE NOW, its games and players in the
    # titles' type, and BEST FOR YOU, the games most worth joining)
    def text(name, left, top, width, height, font, color, align=None, value=None):
        return _widget(f"{MT}/{name}", [("type", "text"), ("controller", 1), ("left", left), ("top", top),
                                        ("width", width), ("height", height), ("text", value),
                                        ("font", font), ("color", color), ("align", align),
                                        ("text_flags", "no_focus_test")], [])
    lines += text("online_now_label", 290, 84, 200, 18, "ui\\small_ui", "#FF2896FF", value="ONLINE NOW")
    for count, left in (("games", 290), ("players", 436)):
        for digit in range(STATUS_DIGIT_PLACES):
            lines += _widget(f"{MT}/online_{count}_{digit}",
                             [("controller", 1), ("left", left + DIGIT_SIZE[0] * digit), ("top", 102),
                              ("width", DIGIT_SIZE[0]), ("height", DIGIT_SIZE[1]), ("bitmap", STATUS_DIGITS)], [])
    lines += text("online_games_label", 290, 120, 140, 20, "ui\\large_ui", "#FF2896FF")
    lines += text("online_players_label", 436, 120, 150, 20, "ui\\large_ui", "#FF2896FF")
    lines += text("best_label", 290, 146, 200, 18, "ui\\small_ui", "#FF2896FF", value="BEST FOR YOU")
    for row in range(BEST_GAMES):
        top = 164 + 38 * row
        lines += text(f"best_{row}_name", 290, top, 195, 20, "ui\\large_ui", "#FFFFFFFF")
        lines += text(f"best_{row}_about", 290, top + 18, 195, 18, "ui\\small_ui", "#FF2896FF")
        lines += text(f"best_{row}_players", 486, top + 6, 72, 20, "ui\\large_ui", "#FFFFFFFF", "right")
        lines += _widget(f"{MT}/best_{row}_ping", [("controller", 1), ("left", 564), ("top", top + 9), ("width", 24),
                                                   ("height", 16), ("bitmap", PING_BARS)], [])
    # (at the end of the items, beside their names, what is live for them:
    # the local games found, an invite link copied, in green; SERVER
    # BROWSER's name leaves no room, and the panel counts its games)
    for name, color in (("item_note", "#FF7FB2FF"), ("invite_note", "#FF5ED38C")):
        lines += _widget(f"{MT}/{name}", [("type", "text"), ("width", 226), ("height", 32),
                                          ("font", "ui\\small_ui"), ("color", color), ("align", "right"),
                                          ("text_y", 8), ("text_flags", "no_focus_test")], [])
    lines += _text_button(f"{MT}/multiplayer_button_refresh", "REFRESH",
                          ['<on event="a" run="port multiplayer refresh"/>',
                           '<on event="start" run="port multiplayer refresh"/>'])
    return lines


# ---------- the menus' shared parts, in Settings' look (its pictures' shapes
# and colours: settings_pictures): a strip of tabs (the current one framed,
# LB and RB, or Q and E, either side), a list's rows' highlight, the line
# under a section's or a list's column titles, a details panel of any size,
# pills (a game's kind, its tick rate), a large button, and a footer of key
# prompts (the HUD's button pictures, or the keyboard's keys while it plays:
# ui_widget.c's ui_widget_port_menu_key), each prompt a button the pointer
# clicks too. menu_functions.c's menu parts fill them in (menu_tabs_show,
# menu_text_fit, menu_text_box_wrap, menu_prompts_show). On a wide screen
# (wide: the wide layout) the tabs spread from its left edge to its right,
# a footer's prompts keep to its edges (those left of the middle to its
# left, the others to its right), and a section's title and line, a list's
# rows and its panel take the wide attribute their screen gives them. The
# server browser and Multiplayer use them; another screen can, by the same
# names
PARTS = "main_menu/parts"
PARTS_TAB = f"{PARTS}/tab"
PART_TEXT = "#FFCFE3FF"
PART_DIM = SETTINGS_DIM
# (a prompt's highlight: tall enough for its key cap, hud_key_prompts.c's,
# 19 units about the capitals' middle, inside the highlight's edges)
PART_PROMPT_HEIGHT = 24
PART_PILL_HEIGHT = 16
# (a pill's words: their capitals on its middle)
PILL_TEXT_Y = caps_text_y(PART_PILL_HEIGHT)


def part_highlight(width: int, height: int) -> str:
    """a list item's highlight (nothing, and Settings' framed row while it
    has the focus: two frames, which the engine shows by the focus)"""
    return f"{PARTS}/item_{width}x{height}"


def part_row(width: int, height: int) -> str:
    """a row of a list whose functions choose its frame: nothing, focused,
    and the row chosen (brighter, as the current tab)"""
    return f"{PARTS}/row_{width}x{height}"


def part_line(width: int) -> str:
    return f"{PARTS}/line_{width}"


def part_section(width: int) -> str:
    """a section's title's picture: its line along its foot, under the
    title, as Settings' section"""
    return f"{PARTS}/section_{width}"


PART_SECTION_HEIGHT = 20


def part_panel(width: int, height: int) -> str:
    return f"{PARTS}/panel_{width}x{height}"


def part_pill(width: int) -> str:
    """a pill: an OpenH1 game's (blue), a Legacy game's (grey), and an
    outline, by the frame"""
    return f"{PARTS}/pill_{width}"


def part_button(width: int, height: int) -> str:
    return f"{PARTS}/button_{width}x{height}"


def part_button_set(width: int, height: int) -> str:
    """a button whose lit frame the game sets, not the engine (three frames:
    plain, lit, lit; the engine lights only a picture of two by the focus):
    the 2V2 browser's HOST GAME and FIND GAME, lit only while their bar has
    the list's focus (doubles_browser.inc's doubles_actions_focus)"""
    return f"{PARTS}/button_set_{width}x{height}"


def part_outline(width: int, height: int) -> str:
    """a button drawn as its outline (the lobby's GAME SETTINGS), filled
    while it has the focus"""
    return f"{PARTS}/outline_{width}x{height}"


def part_team_panel(width: int, height: int) -> str:
    """a team's panel (the lobby's columns): red's edge, then blue's, by the
    frame"""
    return f"{PARTS}/team_panel_{width}x{height}"


def part_player_row(width: int, height: int) -> str:
    """a player's row (the lobby's): a player's, then this machine's own
    (framed), then its own while the players have the focus (brighter)"""
    return f"{PARTS}/player_row_{width}x{height}"


def part_dot(size: int) -> str:
    """a player's dot: red's, blue's, and a game without teams', by the
    frame"""
    return f"{PARTS}/dot_{size}"


# the browser's geometry, in the 640x480 menu units: the tabs (Settings'),
# the list's left and width, its rows, the details panel beside it, and each
# column's place and width in a row (menu_functions.c's browser_row_show
# places the tick badge and the lock after the name)
BROWSER_TABS = [("tab_all", "ALL"), ("tab_dedicated", "DEDICATED"), ("tab_openh1", "GOAT H1"),
                ("tab_legacy", "LEGACY"), ("tab_coop", "CO-OP"), ("tab_favorites", "FAVORITES")]
BROWSER_LIST_X, BROWSER_LIST_WIDTH = 28, 404
BROWSER_HEADERS_TOP = 104
# (a row as tall as its step: the chosen row's frame clear of the
# descenders of its words, centred on their capitals)
BROWSER_ROWS_TOP, BROWSER_ROW_HEIGHT, BROWSER_ROW_STEP, BROWSER_ROWS = 124, 19, 19, 14
BROWSER_PANEL = (440, 104, 172, 296)
# the rest of the browsers' places down the screen: their title's (left,
# top, width, height: the PC version's titles' place, _header's), the
# counts', the tabs', the words for none's and the footer's
BROWSER_TITLE = (35, 11, 363, 59)
# (and their background, and whether their titles are words in the slim
# header, tall_title, rather than the PC version's pictures)
BROWSER_BACKGROUND = "bitmaps/gradient"
BROWSER_TITLE_WORDS = False
BROWSER_COUNTS_TOP = 46
BROWSER_TABS_TOP = SETTINGS_TABS_TOP
BROWSER_EMPTY_TOP = 200
BROWSER_FOOTER_TOP = 414
# The menu engine's own layout of the server browser and PRO 2V2's browser
# (display.menu_engine "new" alone; the classic engine keeps the places
# above: docs/menu_engine.md, "Deliberate differences"), the tall layout's
# parts (TALL_BAND...): the screen's whole height, the slim header (its
# band, the title in words and the counts in it) and the tabs under it,
# the footer at the very bottom, the list and the panel filling what is
# between, each row taller (BROWSER_ROWS of them, scrolling beyond); and
# on a screen wider than 16:9 the list, the panel, the title and the counts
# to its edges (their past, "dx dw" at 21:9 past 16:9's: menu_tags.c), the
# tabs and the footer as 16:9 has them. The same generator writes them, its
# places these (_browser_geometry), and tools/menu_look.py writes the looks
# of the widgets they change (tall_widgets) in place of ce/'s
# (the tall layout's parts, Settings' and the browsers': TALL_BAND, past,
# tall_title and TALL_BACKGROUND, with Settings' geometry)


BROWSER_TALL = {
    "BROWSER_TITLE": (0, 0, 640, TALL_BAND), "BROWSER_TITLE_WORDS": True, "BROWSER_BACKGROUND": TALL_BACKGROUND,
    "BROWSER_COUNTS_TOP": (TALL_BAND - 18) // 2, "BROWSER_TABS_TOP": TALL_BAND + 6, "BROWSER_HEADERS_TOP": 74,
    "BROWSER_ROWS_TOP": 92, "BROWSER_ROW_HEIGHT": 24, "BROWSER_ROW_STEP": 24, "BROWSER_PANEL": (440, 74, 172, 362),
    "BROWSER_EMPTY_TOP": 220, "BROWSER_CLEAR_TOP": 308, "BROWSER_FOOTER_TOP": 480 - TALL_FOOTER + 5,
}
# the browsers' titles' words in the slim header (tall_title), by their
# titles' widgets
BROWSER_TALL_TITLES = f"{MT}/join_game/tall_titles"
BROWSER_TITLE_NAMES = {"header_lan": "LOCAL NETWORK", "header_direct_link": "JOIN BY LINK",
                       "header_server_browser": "SERVER BROWSER", "header_doubles_browser": "PRO 2V2"}


def _browser_title(name: str, bitmap: str) -> list:
    """a browser's title (header_lan, ...): the PC version's picture in its
    place (BROWSER_TITLE), or the tall layout's words (BROWSER_TITLE_WORDS)"""
    short = name.rsplit("/", 1)[1]
    if BROWSER_TITLE_WORDS:
        return tall_title(name, BROWSER_TALL_TITLES, list(BROWSER_TITLE_NAMES).index(short))
    return _header(name, bitmap, box=BROWSER_TITLE)
BROWSER_COLUMNS = {
    "favorite": (6, 16), "server_name": (26, 110), "map": (140, 78), "type": (222, 60), "players": (284, 56),
    "ping": (344, 54),
}
# on a wide screen (wide): the list from the screen's left, BROWSER_WIDE_LIST
# wider, the Server, Map and Mode columns taking the room (each column's move
# and growth in a row), the panel beside it to the screen's right, wider by
# the rest
BROWSER_WIDE_LIST = 144
BROWSER_WIDE_COLUMNS = {
    "favorite": (0, 0), "server_name": (0, 64), "map": (64, 44), "type": (108, 36), "players": (144, 0),
    "ping": (144, 0),
}
BROWSER_WIDE_PANEL = (-WIDE_HALF + BROWSER_WIDE_LIST, WIDE_EXTRA - BROWSER_WIDE_LIST)
# (the star in a place of its own, in from the highlight's rounded end, and
# the ping's number as far in from its other end)
# the ping's column: its bars, then its milliseconds at its right (the bars
# left out for a number too wide for both: menu_functions.c's browser_row_show)
BROWSER_PING_BARS = 24
# (a title wider or narrower than its column: Players' ends where its
# column ends, with its numbers; Server's and Map's as wide as their words
# and sort arrow, their search's magnifying glass after them)
BROWSER_HEADER_WIDTHS = {"type": 40, "players": 70, "server_name": 76, "map": 50}
# the columns searched (menu_functions.c's browser_searches): each title's
# magnifying glass (op_search_<column>, after it), the field typed into in
# its place (op_search_field_<column>, its column's width but the X's) and
# its X (op_search_clear_<column>, at the column's right), each 16 units
# square but the field
BROWSER_SEARCHED = ("server_name", "map")
BROWSER_SEARCH_ICON = f"{MT}/join_game/search_icon"
BROWSER_SEARCH_CLEAR = f"{MT}/join_game/search_clear"
BROWSER_SEARCH_X_GAP = 2
# (the list's CLEAR SEARCH, under the words for no games, while the searches
# hide every game: menu_functions.c's browser_clear_show)
BROWSER_CLEAR = (164, 24)
# the column titles: (widget, words, column)
BROWSER_HEADERS = [("op_sort_header_server_name", "SERVER", "server_name"), ("op_sort_header_map", "MAP", "map"),
                   ("op_sort_header_type", "MODE", "type"), ("op_sort_header_players", "PLAYERS", "players"),
                   ("op_sort_header_ping", "PING", "ping")]
BROWSER_TICK_BADGE = 30
# the panel's pills: a game's kind and tick rate, and OpenCE's
BROWSER_PILL, BROWSER_WIDE_PILL = 64, 132
BROWSER_JOIN = (148, 24)
# (the list's CLEAR SEARCH: under the words for no games)
BROWSER_CLEAR_TOP = 288
# the footer's prompts: (widget, words, x, width, its function); the
# browser shows those of its list (menu_functions.c's browser_prompts_show)
BROWSER_PROMPTS = [
    ("prompt_favorite", "%y-button FAVORITE", 24, 108, '<on event="a" run="port browser favorite"/>'),
    ("prompt_refresh", "%right-trigger REFRESH", 134, 102, '<on event="a" run="port browser refresh"/>'),
    ("prompt_paste", "%right-trigger PASTE LINK", 134, 124, '<on event="a" run="port browser refresh"/>'),
    # (the searches, but Join by Link's: the server's, then the map's, then
    # the server's again: menu_functions.c's browser_search_next)
    ("prompt_search", "%right-thumb SEARCH", 238, 97, '<on event="a" run="port browser search next"/>'),
    # (the next column's title sorts: menu_functions.c's browser_sort_choose)
    ("prompt_sort", "%x-button SORT", 337, 90, '<on event="a" run="port browser sort"/>'),
    # (the Filters page, but Join by Link's: menu_functions.c's browser_filters_open)
    ("prompt_filters", "%left-trigger FILTERS", 429, 97,
     f'<on event="a" run="port browser filters" open="{_page_screen(*BROWSER_FILTERS)}"/>'),
    ("prompt_back", "%b-button BACK", 528, 88, '<on event="a" run="mouse emit back event"/>'),
]
# (six prompts across 4:3: their words closer to their highlights' left)
BROWSER_PROMPT_TEXT_X = 5
# Multiplayer's: its list's items (and its two pages': CREATE GAME's and
# CO-OP CAMPAIGN's), the panel beside them, the line over EDIT GAMETYPES
HUB = f"{MT}/hub"
HUB_ITEM = (280, 26)
HUB_LIST_X = 28
HUB_PANEL = (316, 80, 296, 320)
# on a wide screen (wide): the items from its left, HUB_WIDE_ITEMS wider, the
# panel beside them to its right, wider by the rest
HUB_WIDE_ITEMS = 80
HUB_WIDE_PANEL = (-WIDE_HALF + HUB_WIDE_ITEMS, WIDE_EXTRA - HUB_WIDE_ITEMS)
HUB_PROMPTS = [
    ("prompt_refresh", "%right-trigger REFRESH", 28, 124, '<on event="a" run="port multiplayer refresh"/>'),
    ("prompt_back", "%b-button BACK", 516, 96, '<on event="a" run="mouse emit back event"/>'),
]
HUB_PAGE_PROMPTS = [HUB_PROMPTS[1]]
# the Party screen's (_party): a row for each member (its most,
# p2p.h's P2P_PARTY_MAXIMUM_MEMBERS), and its footer's prompts, those of a
# place shown one at a time (menu_functions.c's party_screen_update)
PARTY_ROWS, PARTY_ROW_STEP = 16, 19
PARTY_PROMPTS = [
    ("prompt_make", "%a-button MAKE PARTY", 28, 144, '<on event="a" run="port party button"/>'),
    ("prompt_copy", "%a-button COPY INVITE", 28, 144, '<on event="a" run="port party button"/>'),
    ("prompt_paste", "%x-button PASTE LINK", 176, 144, '<on event="a" run="port party button"/>'),
    ("prompt_follow", "%x-button JOIN LEADER", 176, 144, '<on event="a" run="port party button"/>'),
    ("prompt_end", "%x-button END PARTY", 176, 144, '<on event="a" run="port party button"/>'),
    ("prompt_leave", "%y-button LEAVE PARTY", 324, 144, '<on event="a" run="port party button"/>'),
    ("prompt_back", "%b-button BACK", 516, 96, '<on event="a" run="port party button"/>'),
]
# the lobby's (_lobby_board, menu_functions.c's lobby_menu.inc): its players
# from the screen's left, in a column for each team (one list, both
# columns', in a game without teams), the details panel beside them to its
# right; on a wide screen the players LOBBY_WIDE_PLAYERS wider (each column
# half of it), the panel to the screen's right, wider by the rest
LOBBY_TOP, LOBBY_HEIGHT = 80, 320
LOBBY_LIST_X, LOBBY_COLUMN_WIDTH, LOBBY_COLUMN_GAP = 28, 186, 12
LOBBY_PANEL = (420, LOBBY_TOP, 192, LOBBY_HEIGHT)
LOBBY_WIDE_PLAYERS = 140
LOBBY_WIDE_PANEL = (-WIDE_HALF + LOBBY_WIDE_PLAYERS, WIDE_EXTRA - LOBBY_WIDE_PLAYERS)
# a column's rows (lobby_menu.inc's LOBBY_BOARD_ROWS), under its title: each
# its player's dot, name and tag (HOST, PARTY, OPENH1, OPENCE, BOT)
LOBBY_ROWS, LOBBY_ROWS_TOP, LOBBY_ROW_STEP = 13, 36, 20
LOBBY_ROW = (LOBBY_COLUMN_WIDTH - 16, 18)
LOBBY_DOT, LOBBY_TAG_WIDTH = 8, 58
# (a bot's tag, BOT and the bots' skill, wider than the name leaves room
# for: lobby_menu.inc's lobby_board_bot_tag gives it what the name leaves)
LOBBY_BOT_TAG_WIDTH = 100
# (the tag kept in from its row's end, clear of your own row's frame)
LOBBY_TAG_INSET = 10
# the panel's words, controls and buttons, LOBBY_PANEL_INNER wide
LOBBY_PANEL_INNER = LOBBY_PANEL[2] - 28
LOBBY_CONTROL_HEIGHT = 22
LOBBY_START = (LOBBY_PANEL_INNER, 26)
# the details panel's places under its next game: THEN, the bots' rows
# (LOBBY_CONTROL_HEIGHT apart), the status, then HOST CONTROLS, GAME
# SETTINGS and START GAME each under the last
LOBBY_THEN, LOBBY_BOTS, LOBBY_STATUS, LOBBY_HOST = 118, 136, 202, 242
LOBBY_BUTTON_STEP = 23
# the team colors: red's and blue's, their columns' edges, and a game
# without teams' dot
LOBBY_TEAM_COLORS = [("#FF6B5E", "#7A2A2A"), ("#5AA9FF", "#1F4F9A")]
LOBBY_FREE_DOT = "#9CBBE6"
# the footer's prompts, each shown when it applies (lobby_menu.inc's
# lobby_board_controls)
LOBBY_PROMPTS = [
    ("prompt_team", "CHANGE TEAM", 28, 144, '<on event="a" run="port lobby team toggle"/>'),
    ("prompt_invite", "%y-button COPY INVITE", 176, 124, '<on event="a" run="port lobby invite"/>'),
    ("prompt_add", "%x-button ADD PLAYER", 324, 124, '<on event="a" run="port lobby add player"/>'),
    ("prompt_leave", "%b-button LEAVE", 516, 96, '<on event="a" run="mouse emit back event"/>'),
]
# the items' descriptions, in menu_functions.c's _multiplayer_item_* order
HUB_DESCRIPTIONS = [
    "Every public game on the Internet, GOAT H1 and Legacy. Press %a-button to see them all.",
    "Games hosted on your Wi-Fi or local network appear here as they open.",
    "Join a friend's game with the invite link they sent you.",
    "Host a game on the Internet: friends join with your invite link.",
    "Host a game for players on your Wi-Fi or local network.",
    "Play the campaign together over the Internet: friends join with your invite link.",
    "Play the campaign with a friend on this screen. Player 2 uses a controller.",
    "Play on this computer, without the network: against bots, and with friends on this screen.",
    "Make your own gametypes: the rules, weapons and vehicles, kept for next time.",
    "Host a game on the Internet, or for players on your local network only.",
    "Play the campaign together: online, or split screen on this computer.",
    "Group up with friends: they join with your party's link, and come with you to every game you host or join.",
    "Your friends, who's online and where, with your friend code. Join them, invite them, or add someone you played.",
]


def parts_pictures() -> list:
    """(bitmap name, [(SVG, width, height)] for its frames) of the parts the
    multiplayer screens use, at their sizes"""
    tab_w, tab_h = SETTINGS_TAB_WIDTH, SETTINGS_TAB_HEIGHT

    def framed(width, height, fill, opacity, stroke, radius=8):
        return _svg(width, height, [_rounded(width, height, 1, radius, fill, opacity, stroke, 2)])

    def highlight(width, height):
        return [(_svg(width, height, []), width, height),
                (framed(width, height, "#002244", 0.9, "#2299ff"), width, height)]

    def line(width):
        return [(_svg(width, 4, [f'  <rect x="0" y="2.5" width="{width}" height="1" fill="#2995ff" '
                                 'fill-opacity="0.45"/>']), width, 4)]

    def pill(width):
        height = PART_PILL_HEIGHT
        return [(_svg(width, height, [_rounded(width, height, 0.5, 3, "#1e5fd1", 1.0)]), width, height),
                (_svg(width, height, [_rounded(width, height, 0.5, 3, "#4a5a78", 1.0)]), width, height),
                (_svg(width, height, [_rounded(width, height, 0.75, 3, stroke="#2f7fff", stroke_width=1.5)]),
                 width, height)]

    # (the browsers' rows and panel, and the menu engine's tall layout's:
    # BROWSER_TALL)
    rows = [(part_row(BROWSER_LIST_WIDTH, height), highlight(BROWSER_LIST_WIDTH, height) +
             [(framed(BROWSER_LIST_WIDTH, height, "#0d3a7a", 0.9, "#8cc8ff"), BROWSER_LIST_WIDTH, height)])
            for height in (BROWSER_ROW_HEIGHT, BROWSER_TALL["BROWSER_ROW_HEIGHT"])]
    prompt_widths = sorted(set(prompt_picture_widths()) | {BROWSER_CLEAR[0]})
    join_w, join_h = BROWSER_JOIN
    return [
        # (Settings' tab, then its current one: menu_functions.c's
        # menu_tabs_show chooses the frame)
        (PARTS_TAB, [(_svg(tab_w, tab_h, []), tab_w, tab_h),
                     (framed(tab_w, tab_h, "#002244", 0.9, "#2299ff"), tab_w, tab_h),
                     (framed(tab_w, tab_h, "#0a2a5a", 0.75, "#2299ff"), tab_w, tab_h),
                     (framed(tab_w, tab_h, "#0d3a7a", 0.9, "#8cc8ff"), tab_w, tab_h)]),
        *rows,
        (part_highlight(*HUB_ITEM), highlight(*HUB_ITEM)),
        # (the 2V2 browser's friends' rows: _doubles_browser)
        (part_highlight(BROWSER_PANEL[2] - 24, DOUBLES_FRIEND_HEIGHT),
         highlight(BROWSER_PANEL[2] - 24, DOUBLES_FRIEND_HEIGHT)),
        *((part_highlight(width, PART_PROMPT_HEIGHT), highlight(width, PART_PROMPT_HEIGHT))
          for width in prompt_widths),
        (part_line(BROWSER_LIST_WIDTH), line(BROWSER_LIST_WIDTH)),
        (part_line(HUB_ITEM[0]), line(HUB_ITEM[0])),
        (part_section(HUB_ITEM[0]), [(_svg(HUB_ITEM[0], PART_SECTION_HEIGHT, [
            f'  <rect x="0" y="{PART_SECTION_HEIGHT - 1.5:g}" width="{HUB_ITEM[0]}" height="1" fill="#2995ff" '
            'fill-opacity="0.45"/>']), HUB_ITEM[0], PART_SECTION_HEIGHT)]),
        *((part_panel(*panel[2:]), [(framed(*panel[2:], "#000e23", 0.88, "#2995ff", 9.5), *panel[2:])])
          for panel in (BROWSER_PANEL, BROWSER_TALL["BROWSER_PANEL"])),
        # (and on a touchscreen the tall panel the footer's lift shorter: tall_foot)
        (touch_picture(part_panel(*BROWSER_TALL["BROWSER_PANEL"][2:])),
         [(framed(BROWSER_TALL["BROWSER_PANEL"][2], BROWSER_TALL["BROWSER_PANEL"][3] - TALL_FOOT_LIFT, "#000e23",
                  0.88, "#2995ff", 9.5),
           BROWSER_TALL["BROWSER_PANEL"][2], BROWSER_TALL["BROWSER_PANEL"][3] - TALL_FOOT_LIFT)]),
        # (the tall layout's background: BROWSER_TALL's; and on a touchscreen its footer raised: tall_foot)
        (TALL_BACKGROUND, [(tall_background_svg(), 4, 512)]),
        (touch_picture(TALL_BACKGROUND), [(tall_background_svg(TALL_FOOTER + TALL_FOOT_LIFT), 4, 512)]),
        (part_panel(*HUB_PANEL[2:]), [(framed(*HUB_PANEL[2:], "#000e23", 0.88, "#2995ff", 9.5), *HUB_PANEL[2:])]),
        *((part_pill(width), pill(width)) for width in (BROWSER_TICK_BADGE, BROWSER_PILL, BROWSER_WIDE_PILL)),
        (part_button(join_w, join_h), [(framed(join_w, join_h, "#1e5fd1", 0.9, "#5aa9ff"), join_w, join_h),
                                       (framed(join_w, join_h, "#2a6fe0", 1.0, "#b8dbff"), join_w, join_h)]),
        (part_button_set(join_w, join_h), [(framed(join_w, join_h, "#1e5fd1", 0.9, "#5aa9ff"), join_w, join_h),
                                           (framed(join_w, join_h, "#2a6fe0", 1.0, "#b8dbff"), join_w, join_h),
                                           (framed(join_w, join_h, "#2a6fe0", 1.0, "#b8dbff"), join_w, join_h)]),
        *lobby_pictures(framed, highlight),
        *screen_pictures(framed, highlight),
        *touch_pictures(),
        # (the searches' fields, magnifying glass and X: Lucide's,
        # port/assets/icons/lucide)
        *((part_outline(width, 16), [(framed(width, 16, "#000e23", 0.9, "#2f7fff", 4), width, 16),
                                     (framed(width, 16, "#0d3a7a", 0.9, "#b8dbff", 4), width, 16)])
          for width in sorted({place[2] for column in BROWSER_SEARCHED for place in _search_places(column)
                               if place[0] == "op_search_field"})),
        (BROWSER_SEARCH_ICON, browser_search_frames(LUCIDE, "search")),
        (BROWSER_SEARCH_CLEAR, browser_search_frames(LUCIDE, "x")),
        # (the rows of the screens of a list of rows, at each height their
        # pitches give them: option_row_height; a dark bar, as the PC
        # version's option_bkds, framed while it has the focus)
        *((part_option_row(height), option_row_frames(height)) for height in option_row_heights()),
    ]


def option_row_frames(height: int) -> list:
    """part_option_row's frames: the redraws' option_bkds, height tall"""
    width = OPTION_ROW_WIDTH
    radius = min(8, (height - 2) / 2)
    return [(_svg(width, height, [_rounded(width, height, 1, radius, "#001122", 0.6)]), width, height),
            (_svg(width, height, [_rounded(width, height, 1, radius, "#002244", 1.0, "#2299ff", 2)]), width, height)]


def lobby_pictures(framed, highlight) -> list:
    """the lobby's own parts (_lobby_board): its teams' panels, the panel of
    a game without teams and the details panel, a player's row and dot, the
    panel's section, controls and buttons"""
    column_w, height = LOBBY_COLUMN_WIDTH, LOBBY_HEIGHT
    players_w = 2 * LOBBY_COLUMN_WIDTH + LOBBY_COLUMN_GAP
    row_w, row_h = LOBBY_ROW
    inner, control_h = LOBBY_PANEL_INNER, LOBBY_CONTROL_HEIGHT
    start_w, start_h = LOBBY_START
    dot = LOBBY_DOT

    def disc(color):
        return (_svg(dot, dot, [f'  <circle cx="{dot / 2:g}" cy="{dot / 2:g}" r="{dot / 2 - 0.5:g}" '
                                f'fill="{color}"/>']), dot, dot)

    return [
        (part_team_panel(column_w, height), [(framed(column_w, height, "#081a40", 0.9, edge, 9.5), column_w, height)
                                             for _, edge in LOBBY_TEAM_COLORS]),
        (part_panel(players_w, height), [(framed(players_w, height, "#081a40", 0.9, "#1f4f9a", 9.5), players_w,
                                          height)]),
        (part_panel(*LOBBY_PANEL[2:]), [(framed(*LOBBY_PANEL[2:], "#000e23", 0.88, "#2995ff", 9.5),
                                         *LOBBY_PANEL[2:])]),
        (part_player_row(row_w, row_h), [(framed(row_w, row_h, "#0b2252", 0.9, "none", 5), row_w, row_h),
                                         (framed(row_w, row_h, "#0e2a63", 1.0, "#3d8bff", 5), row_w, row_h),
                                         (framed(row_w, row_h, "#0d3a7a", 1.0, "#b8dbff", 5), row_w, row_h)]),
        (part_dot(dot), [disc(color) for color, _ in LOBBY_TEAM_COLORS] + [disc(LOBBY_FREE_DOT)]),
        (part_section(inner), [(_svg(inner, PART_SECTION_HEIGHT, [
            f'  <rect x="0" y="{PART_SECTION_HEIGHT - 1.5:g}" width="{inner}" height="1" fill="#2995ff" '
            'fill-opacity="0.45"/>']), inner, PART_SECTION_HEIGHT)]),
        (part_highlight(inner, control_h), highlight(inner, control_h)),
        (part_outline(inner, control_h), [(framed(inner, control_h, "none", 1.0, "#2f7fff"), inner, control_h),
                                          (framed(inner, control_h, "#0d3a7a", 0.9, "#b8dbff"), inner, control_h)]),
        (part_button(start_w, start_h), [(framed(start_w, start_h, "#1e5fd1", 0.9, "#5aa9ff"), start_w, start_h),
                                         (framed(start_w, start_h, "#2a6fe0", 1.0, "#b8dbff"), start_w, start_h)]),
    ]


# the hand-written screens' tall layout's parts (port/linux/game/menu_screen_tall.inc): a table of lanes' (the
# lobby's teams, screens/lobby.xml) width, its lanes' top and bottom, the gap between two lanes and their rows'
# inset and height, on the computer and on a touchscreen; a panel's choice's size (its width the panel's inside)
# and an outlined button's
SCREEN_LANES = {"computer": (404, 74, 436), "touch": (364, 76, 410)}
# (under a lineup, a tall screen's own <spartan>: the lobby's, on the computer, 80 tall and 4 over the lanes)
SCREEN_LANES_LINEUP = {"computer": (404, 74 + 80 + 4, 436)}
SCREEN_LANE_GAP, SCREEN_LANE_INSET, SCREEN_LANE_ROW = 12, 8, 18
SCREEN_CHOICE_HEIGHTS = {"computer": (148, 22), "touch": (188, 32)}
SCREEN_PANEL_BUTTON = (148, 24)
# a chat under a table (<chat>: the lobby's, 3 lines), on the computer and on a touchscreen: its line's and its line
# typed's heights, its inner margin and the gap over it (the table's foot over it)
SCREEN_CHAT_LINES = (3,)
SCREEN_CHAT = {"computer": (15, 20), "touch": (16, 40)}
SCREEN_CHAT_INSET, SCREEN_CHAT_GAP = 6, 8


def screen_chat_sizes() -> list:
    """(layout, width, height) of each chat's panel, and (width, height) of its line typed, each layout's"""
    sizes = []
    for layout, (width, _, _) in SCREEN_LANES.items():
        line, typed = SCREEN_CHAT[layout]
        for lines in SCREEN_CHAT_LINES:
            sizes.append((layout, width, 2 * SCREEN_CHAT_INSET + lines * line + typed + 2,
                          (width - 2 * SCREEN_CHAT_INSET, typed)))
    return sizes


def screen_lane_sizes(lanes: int = 2) -> list:
    """(table width, lane width, lanes' height, a lane's row's width) of a table of lanes, each layout's: alone,
    over a chat, and under a lineup"""
    sizes = []
    for layout, (width, top, bottom) in [*SCREEN_LANES.items(), *SCREEN_LANES_LINEUP.items()]:
        lane = (width - (lanes - 1) * SCREEN_LANE_GAP) // lanes
        feet = [bottom] + [bottom - height - SCREEN_CHAT_GAP for chat_layout, _, height, _ in screen_chat_sizes()
                           if chat_layout == layout]
        for foot in feet:
            sizes.append((width, lane, foot - top, lane - 2 * SCREEN_LANE_INSET))
    return sizes


def screen_pictures(framed, highlight) -> list:
    """the hand-written screens' parts at their sizes: a table of lanes' panels (each a team's, red's edge then
    blue's by the frame, and the panel across them), its rows (a player's, focused, marked as its own (framed),
    and its own focused: the generated lobby's rows'), a panel's choices' rows (lit with the focus) and its
    outlined buttons, and a touchscreen's panel beside the lanes"""
    pictures = []
    for _, width, height, (typed_w, typed_h) in screen_chat_sizes():
        pictures.append((part_panel(width, height), [(framed(width, height, "#000e23", 0.88, "#2995ff", 9.5), width,
                                                      height)]))
        pictures.append((part_highlight(typed_w, typed_h), highlight(typed_w, typed_h)))
    for width, lane, height, row in screen_lane_sizes():
        pictures.append((part_team_panel(lane, height), [(framed(lane, height, "#081a40", 0.9, edge, 9.5), lane, height)
                                                         for _, edge in LOBBY_TEAM_COLORS]))
        pictures.append((part_panel(width, height), [(framed(width, height, "#081a40", 0.9, "#1f4f9a", 9.5), width,
                                                      height)]))
        if any(name == f"{PARTS}/lane_row_{row}x{SCREEN_LANE_ROW}" for name, _ in pictures):
            continue
        pictures.append((f"{PARTS}/lane_row_{row}x{SCREEN_LANE_ROW}", [
            (framed(row, SCREEN_LANE_ROW, "#0b2252", 0.9, "none", 5), row, SCREEN_LANE_ROW),
            (framed(row, SCREEN_LANE_ROW, "#002244", 0.9, "#2299ff", 5), row, SCREEN_LANE_ROW),
            # (marked as its own: a dim edge, so that only the focus lights a row)
            (framed(row, SCREEN_LANE_ROW, "#0e2a63", 1.0, "#1f4f9a", 5), row, SCREEN_LANE_ROW),
            (framed(row, SCREEN_LANE_ROW, "#0d3a7a", 1.0, "#b8dbff", 5), row, SCREEN_LANE_ROW)]))
    for width, height in SCREEN_CHOICE_HEIGHTS.values():
        pictures.append((part_highlight(width, height), highlight(width, height)))
    button_w, button_h = SCREEN_PANEL_BUTTON
    pictures.append((part_outline(button_w, button_h), [
        (framed(button_w, button_h, "none", 1.0, "#2f7fff"), button_w, button_h),
        (framed(button_w, button_h, "#0d3a7a", 0.9, "#b8dbff"), button_w, button_h)]))
    # (a profile color's swatch, Profile Color's rows' (screens/cell_swatch): the colors' in their list's order, then
    # random's, the colors in quarters)
    pictures.append((part_swatch(SCREEN_SWATCH), swatch_frames(SCREEN_SWATCH)))
    # (a touchscreen's panel beside the lanes, from their top: the touch layouts' own size, touch_pictures')
    return pictures


# the player profiles' colors (source/saved games/player_profile.c's profile_color_table), in the color picker's
# order, and a swatch's size
PROFILE_COLORS = ["#FFFFFF", "#000000", "#FE0000", "#0201E3", "#707E71", "#FFFF01", "#00FF01", "#FF56B9", "#AB10F4",
                  "#01FFFF", "#6493ED", "#FF7F00", "#1ECC91", "#006401", "#603814", "#C69C6C", "#9D0B0E", "#F5999E"]
SCREEN_SWATCH = 16


def part_swatch(size: int) -> str:
    """a profile color's swatch: each color's by the frame, then random's"""
    return f"{PARTS}/swatch_{size}"


def swatch_frames(size: int) -> list:
    """part_swatch's frames: a rounded square of each profile color, edged so black's shows on the menus' blue; and
    random's, four of the colors in its quarters"""
    edge = '  <rect x="1" y="1" width="{0:g}" height="{0:g}" rx="3" fill="none" stroke="#C9DCF7" stroke-opacity="0.7" ' \
        'stroke-width="1"/>'.format(size - 2)
    frames = [(_svg(size, size, [_rounded(size, size, 1, 3, color), edge]), size, size) for color in PROFILE_COLORS]
    half = size / 2
    quarters = [f'  <rect x="{x:g}" y="{y:g}" width="{half:g}" height="{half:g}" fill="{color}" '
                f'clip-path="url(#swatch)"/>' for (x, y), color in
                zip(((0, 0), (half, 0), (0, half), (half, half)), ("#FE0000", "#FFFF01", "#0201E3", "#00FF01"))]
    clip = (f'  <clipPath id="swatch"><rect x="1" y="1" width="{size - 2:g}" height="{size - 2:g}" rx="3"/>'
            '</clipPath>')
    frames.append((_svg(size, size, [clip, *quarters, edge]), size, size))
    return frames


def _part_text(name: str, pairs: list) -> list:
    """a text the game fills in (no words of its own, which would be drawn
    over the game's: a text given here is fixed)"""
    return _widget(name, [("type", "text"), ("controller", 1), *pairs, ("text_flags", "no_focus_test")], [])


def _tab_strip(base: str, strip: str, tabs: list, handlers: list) -> list:
    """a strip of tabs, a column list (menu_functions.c's menu_tabs_show
    knows it by its name's end, "_tabs"): each tab's words, its picture
    Settings' tab (menu_tabs_show frames the current one), spread across a
    wide screen; A or a click runs the handlers"""
    lines = _widget(f"{base}/{strip}", [("type", "column_list"), ("width", 640), ("height", SETTINGS_TAB_HEIGHT),
                                       ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                    [f'<child widget="{base}/{name}" x="{SETTINGS_TABS_X + index * SETTINGS_TAB_STEP}"/>'
                     for index, (name, _) in enumerate(tabs)])
    for index, (name, words) in enumerate(tabs):
        lines += _widget(f"{base}/{name}", [("type", "text"), ("controller", 1), ("width", SETTINGS_TAB_LAID),
                                           ("height", SETTINGS_TAB_HEIGHT), ("flags", "keep_ends"),
                                           ("wide", wide(wide_spread(index, len(tabs)))),
                                           ("bitmap", PARTS_TAB), ("text", words),
                                           ("font", "ui\\small_ui"), ("color", SETTINGS_BLUE), ("align", "center"),
                                           ("text_y", caps_text_y(SETTINGS_TAB_HEIGHT))],
                         handlers + ['<on event="left_mouse" run="mouse emit accept event"/>'])
    return lines


# the prompts' widths, as fitted (_prompts): their pictures' (parts_pictures)
_PROMPT_WIDTHS = set()


def _prompt_fitted(prompt: tuple, text_x: int, browser: bool, lingering: bool = False) -> tuple:
    """a prompt as wide as its words need (prompt_fit_width): grown away
    from the screen's edge it is at, its other end where it was"""
    name, words, x, width, handler = prompt
    fitted = prompt_fit_width(words, width, text_x, browser, lingering)
    if fitted > width and x + width / 2 >= 320:
        x -= fitted - width
    _PROMPT_WIDTHS.add(fitted)
    return name, words, x, fitted, handler


def prompt_picture_widths() -> list:
    """the widths of the prompts the screens have (their pictures')"""
    if not _PROMPT_WIDTHS:
        multiplayer_files()
        campaign_files()
    return sorted(_PROMPT_WIDTHS)


def _prompts(base: str, bar: str, prompts: list, defined: tuple = (), text_x: int = 8, browser: bool = False,
             lingering: bool = False) -> list:
    """a footer of key prompts, a bar of buttons: each its button's picture
    in its words (the device's, menu_functions.c's), as wide as they need
    (_prompt_fitted; browser: a server browser's keys; lingering: a screen a
    browser opens, prompt_words_end's), highlighted while it
    has the focus, and its function run by A or a click (those another
    footer has, by their names in defined, its)"""
    prompts = [_prompt_fitted(prompt, text_x, browser, lingering) for prompt in prompts]
    wides = prompts_wide(prompts, text_x)
    lines = _widget(f"{base}/{bar}", [("type", "column_list"), ("width", 640), ("height", PART_PROMPT_HEIGHT + 4),
                                     ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                    [f'<child widget="{base}/{name}" x="{x}" y="1"/>' for name, _, x, _, _ in prompts])
    for name, words, x, width, handler in (prompt for prompt in prompts if prompt[0] not in defined):
        lines += _widget(f"{base}/{name}", [("type", "text"), ("width", width), ("height", PART_PROMPT_HEIGHT),
                                           ("wide", wides[name]),
                                           ("bitmap", part_highlight(width, PART_PROMPT_HEIGHT)), ("text", words),
                                           ("font", "ui\\small_ui"), ("color", PART_TEXT), ("text_x", text_x),
                                           ("text_y", caps_text_y(PART_PROMPT_HEIGHT))],
                         [handler, handler.replace('event="a"', 'event="start"'),
                          '<on event="left_mouse" run="mouse emit accept event"/>'])
    return lines


# small_ui's letters' advances (ui.map's font tag, which the high-res text
# keeps: its glyphs are centred on them), printable ASCII from the space
SMALL_UI_ADVANCES = dict(zip((chr(code) for code in range(32, 127)), (4,3,7,10,8,13,9,6,5,5,7,8,3,5,3,6,9,6,9,9,10,9,9,8,9,9,3,3,6,7,6,8,11,10,10,9,10,8,7,10,10,4,9,9,8,11,10,10,9,10,10,9,9,11,9,12,9,10,9,5,6,4,8,7,5,8,8,7,9,7,5,9,9,4,5,7,4,12,8,8,8,9,6,8,6,9,7,11,7,8,7,6,4,5,8)))
# a key's cap before the words of a prompt (hud_key_prompts.c's
# key_cap_metrics and key_cap_layout at full size): how far past the cursor
# its box starts, the room either side of its name, the gap after it, and
# its least width (as wide as it is tall)
KEY_CAP_INSET, KEY_CAP_MARGIN, KEY_CAP_GAP, KEY_CAP_LEAST = 4, 3, 3, 19
# the keys the keyboard presses the menus' buttons with (ui_widget.c's
# ui_widget_port_menu_key), by the prompts' names of the buttons, and in a
# server browser (BROWSER_KEYS) those it has of its own
MENU_KEYS = {"a-button": "Enter", "b-button": "Esc", "x-button": "E", "y-button": "F", "black-button": "E",
             "white-button": "Q", "right-trigger": "R", "left-trigger": "L", "back-button": "F1"}
BROWSER_KEYS = {**MENU_KEYS, "x-button": "Tab", "right-thumb": "/"}
# the room a prompt keeps between its words' end and its picture's right
# (its frame's edge, and a unit clear of it)
PROMPT_RIGHT_ROOM = 4


def small_ui_width(text: str) -> int:
    """text's advance in small_ui"""
    return sum(SMALL_UI_ADVANCES.get(letter, SMALL_UI_ADVANCES["W"]) for letter in text)


def key_cap_advance(name: str) -> int:
    """how far past the cursor the words after a key's cap start (its box
    about its name, and the gap)"""
    letters = small_ui_width(name)
    width = max(letters + 2 * KEY_CAP_MARGIN, KEY_CAP_LEAST)
    width += (width - letters) % 2
    return KEY_CAP_INSET + width + KEY_CAP_GAP


def prompt_words_end(words: str, browser: bool = False, lingering: bool = False) -> int:
    """where a prompt's words ("%b-button BACK") end, from its text's left:
    its button as the key the keyboard presses it with (a server browser's:
    BROWSER_KEYS), its words after it (a button the keyboard has no key for
    is the controller's picture, narrower than a key's cap: as a letter's).
    lingering: a screen a browser opens (the lobby, a game joined), whose
    prompts are drawn with the browser's keys for a quarter of a second after
    it was last drawn (xinput_sdl.c's BROWSER_KEYS_MILLISECONDS: X's Tab, not
    E), the wider of the two keys (fitted to E alone, the lobby's ADD PLAYER
    was cut to ADD PLAYEI by Tab's cap)"""
    if words.startswith("%"):
        button, _, rest = words[1:].partition(" ")
        keys = [(BROWSER_KEYS if browser else MENU_KEYS).get(button, "E")]
        if lingering:
            keys.append(BROWSER_KEYS.get(button, "E"))
        return max(key_cap_advance(key) for key in keys) + small_ui_width(" " + rest)
    return small_ui_width(words)


# the controller's pictures of the buttons in a prompt, as the game draws
# them in the classic style (measured from its layout, debug.menu_layout:
# the triggers and sticks are a word, RIGHT or LEFT, and a picture); the
# other buttons' are as wide as a letter
CONTROLLER_PROMPT_ADVANCES = {"right-trigger": 69, "left-trigger": 62, "right-thumb": 65, "left-thumb": 62}
CONTROLLER_PROMPT_ADVANCE = 9
# the gap kept between two prompts laid out again for the controller's
PROMPT_GAP = 2


def controller_prompt_end(words: str) -> int:
    """where a prompt's words end with the controller's picture of its button"""
    if words.startswith("%"):
        button, _, rest = words[1:].partition(" ")
        return CONTROLLER_PROMPT_ADVANCES.get(button, CONTROLLER_PROMPT_ADVANCE) + small_ui_width(" " + rest)
    return small_ui_width(words)


def prompts_wide(prompts: list, text_x: int) -> dict:
    """each prompt's wide attribute: at the screen's edge it is nearest
    (prompt_wide), and, in a footer whose prompts with a controller's
    pictures are wider than with the keyboard's keys (a trigger's or a
    stick's: RIGHT and its picture), wider by as much on the Steam Deck's
    16:10 (and more on 16:9), laid out again from the edges so that none
    reaches the next: at 4:3 they keep the keyboard's widths"""
    deck = (768 - 640) / WIDE_EXTRA
    grown = {}
    for name, words, x, width, _ in prompts:
        needed = text_x + controller_prompt_end(words) + PROMPT_RIGHT_ROOM
        grown[name] = width + (math.ceil((needed - width) / deck) if needed > width else 0)
    if all(grown[name] == width for name, _, _, width, _ in prompts):
        return {name: prompt_wide(x, width) for name, _, x, width, _ in prompts}
    # (the prompts at one place are each other's, shown one at a time)
    slots = {}
    for name, _, x, width, _ in prompts:
        slots.setdefault(x, []).append(name)
    widths = {name: width for name, _, _, width, _ in prompts}
    left = sorted(x for x in slots if x + max(widths[name] for name in slots[x]) / 2 < 320)
    right = sorted((x for x in slots if x not in left), reverse=True)
    placed = {}
    cursor = left[0] - WIDE_HALF if left else 0
    for x in left:
        for name in slots[x]:
            placed[name] = cursor
        cursor += max(grown[name] for name in slots[x]) + PROMPT_GAP
    left_end = cursor - PROMPT_GAP
    cursor = max(x + max(widths[name] for name in slots[x]) for x in right) + WIDE_HALF if right else 0
    for x in right:
        cursor -= max(grown[name] for name in slots[x])
        for name in slots[x]:
            placed[name] = cursor
        cursor -= PROMPT_GAP
    if right and left and cursor + PROMPT_GAP < left_end:
        raise ValueError(f"the prompts {', '.join(placed)} do not fit a 16:9 screen with a controller's pictures")
    return {name: wide(placed[name] - x, grown[name] - width) for name, _, x, width, _ in prompts}


def prompt_fit_width(words: str, width: int, text_x: int, browser: bool = False, lingering: bool = False) -> int:
    """a prompt's width: as wide as it was laid out, or as its words need"""
    return max(width, text_x + prompt_words_end(words, browser, lingering) + PROMPT_RIGHT_ROOM)


def prompt_wide(x: int, width: int):
    """a footer's prompt on a wide screen: at its left edge if left of the
    middle, else at its right"""
    return WIDE_LEFT if x + width / 2 < 320 else WIDE_RIGHT


def _section(name: str, words: str, width: int, wide_layout=None) -> list:
    """a section's title over its line, which a list passes over (it takes
    no events)"""
    return _widget(name, [("type", "text"), ("width", width), ("height", PART_SECTION_HEIGHT), ("wide", wide_layout),
                          ("bitmap", part_section(width)),
                          ("text", words), ("font", "ui\\small_ui"), ("color", PART_DIM), ("text_x", 4)], [])


def _header_x(column: str) -> int:
    """a column title's place in a row: its column's left, or for Players'
    and Ping's (their numbers at their right) where it ends where they do"""
    x, width = BROWSER_COLUMNS[column]
    return x + width - BROWSER_HEADER_WIDTHS.get(column, width) if column in ("players", "ping") else x


def _browser() -> list:
    """Join Game's list of games (the server browser's, the local network's
    and Join by Link's, by the mode Multiplayer chose: menu_functions.c's
    browser_initialize), in Settings' look: its tabs (every game, OpenH1's,
    Legacy ones, co-op, the favorites: LB and RB, Q and E, or a click), the
    games' rows under their columns (a long name, map or mode cut short with
    "...": menu_functions.c's menu_text_fit), the game chosen's details in
    the panel beside them with JOIN GAME, words in the list's place while it
    has none, and the footer's key prompts"""
    base = f"{MT}/join_game"
    list_name = f"{base}/join_game_items_list"
    panel_left, panel_top, panel_width, panel_height = BROWSER_PANEL
    inner_left, inner_width = panel_left + 12, panel_width - 24
    lines = _widget(f"{base}/join_game_screen",
                    [("width", 640), ("height", 480), ("flags", "pass_unhandled_to_focused_child"),
                     ("bitmap", BROWSER_BACKGROUND)],
                    ['<on event="created" run="gamespy screen init"/>',
                     '<on event="deleted" run="gamespy screen dispose"/>',
                     '<on event="b" run="gamespy back handler"/>', '<on event="back" run="gamespy back handler"/>',
                     '<on event="white" run="port browser tab previous"/>',
                     '<on event="black" run="port browser tab next"/>',
                     '<on event="x" run="port browser sort"/>', '<on event="y" run="port browser favorite"/>',
                     '<on event="right_trigger" run="port browser refresh"/>',
                     f'<on event="left_trigger" run="port browser filters" open="{_page_screen(*BROWSER_FILTERS)}"/>',
                     '<on event="right_thumb" run="port browser search next"/>',
                     f'<child widget="{base}/header_join_game"/>',
                     f'<child widget="{base}/browser_counts" platform="pointer"/>',
                     f'<child widget="{SETTINGS}/tab_prompt_previous" x="{WIDE_MARGIN}" y="{BROWSER_TABS_TOP}" '
                     'platform="pointer"/>',
                     f'<child widget="{SETTINGS}/tab_prompt_next" '
                     f'x="{SETTINGS_TABS_X + (len(BROWSER_TABS) - 1) * SETTINGS_TAB_STEP + SETTINGS_TAB_LAID + 4}" '
                     f'y="{BROWSER_TABS_TOP}" platform="pointer"/>',
                     f'<child widget="{base}/browser_columns_line" platform="pointer"/>',
                     f'<child widget="{base}/browser_empty" platform="pointer"/>',
                     f'<child widget="{list_name}" platform="pointer"/>',
                     *_touch_browser()[0]])
    # (the title of the mode chosen: menu_functions.c's browser_initialize)
    lines += _widget(f"{base}/header_join_game", [("controller", 1), ("left", BROWSER_TITLE[0]),
                                                  ("top", BROWSER_TITLE[1]), ("width", BROWSER_TITLE[2]),
                                                  ("height", BROWSER_TITLE[3]),
                                                  ("wide", None if BROWSER_TITLE_WORDS else WIDE_LEFT)],
                     [f'<child widget="{base}/{name}"/>' for name in
                      ("header_server_browser", "header_lan", "header_direct_link")])
    lines += _browser_title(f"{base}/header_lan", f"{base}/header_local_network")
    lines += _strings(BROWSER_TALL_TITLES, list(BROWSER_TITLE_NAMES.values()))
    lines += _part_text(f"{base}/browser_counts", [("left", 372), ("top", BROWSER_COUNTS_TOP), ("width", 240),
                                                  ("height", 18),
                                                  ("font", "ui\\small_ui"), ("color", PART_DIM), ("align", "right"),
                                                  ("wide", WIDE_RIGHT)])
    lines += _widget(f"{base}/browser_columns_line", [("controller", 1), ("left", BROWSER_LIST_X),
                                                      ("top", BROWSER_HEADERS_TOP + 14), ("width", BROWSER_LIST_WIDTH),
                                                      ("height", 4), ("bitmap", part_line(BROWSER_LIST_WIDTH)),
                                                      ("wide", wide(-WIDE_HALF, BROWSER_WIDE_LIST))], [])
    # (the list's words while it has no rows: menu_functions.c's
    # browser_empty_text)
    lines += _part_text(f"{base}/browser_empty", [("left", BROWSER_LIST_X + 24), ("top", BROWSER_EMPTY_TOP),
                                                 ("width", BROWSER_LIST_WIDTH - 48), ("height", 80),
                                                 ("font", "ui\\large_ui"), ("color", SETTINGS_BLUE),
                                                 ("align", "center"), ("wide", wide(-WIDE_HALF, BROWSER_WIDE_LIST))])
    # (the list: the tabs, the column titles (up from the first row), the
    # rows, JOIN GAME, the footer; the panel is its description)
    rows = [f'<child widget="{base}/server_item_{row}" x="{BROWSER_LIST_X}" '
            f'y="{BROWSER_ROWS_TOP + BROWSER_ROW_STEP * (row - 1)}"/>' for row in range(1, BROWSER_ROWS + 1)]
    lines += _widget(list_name, [("type", "column_list"), ("width", 640), ("height", 480),
                                 ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                                 ("description", f"{base}/browser_panel")],
                     ['<data input="gamespy screen update"/>',
                      f'<child widget="{base}/browser_tabs" y="{BROWSER_TABS_TOP}"/>',
                      f'<child widget="{base}/join_game_header" y="{BROWSER_HEADERS_TOP}"/>',
                      *rows,
                      f'<child widget="{base}/browser_join_bar" y="{panel_top + panel_height - BROWSER_JOIN[1] - 10}"/>',
                      f'<child widget="{base}/browser_clear_bar" y="{BROWSER_CLEAR_TOP}"/>',
                      f'<child widget="{base}/join_game_button_bar" y="{BROWSER_FOOTER_TOP}"/>'])
    lines += _tab_strip(base, "browser_tabs", BROWSER_TABS, ['<on event="a" run="port browser tab"/>',
                                                             '<on event="start" run="port browser tab"/>'])
    # (the column titles: A or a click sorts by one, again the other way;
    # its arrow says which way: menu_functions.c's browser_sort_headers_show)
    # (and after Server's and Map's, their searches: the magnifying glass,
    # or the field typed into and its X, which A, Start or a click begin,
    # menu_functions.c's browser_search_edit and browser_search_clear)
    headers = []
    for name, _, column in BROWSER_HEADERS:
        headers.append(f'<child widget="{base}/{name}" x="{BROWSER_LIST_X + _header_x(column)}"/>')
        if column in BROWSER_SEARCHED:
            headers += [f'<child widget="{base}/{part}_{column}" x="{BROWSER_LIST_X + x}"/>'
                        for part, x, _ in _search_places(column)]
    lines += _widget(f"{base}/join_game_header", [("type", "column_list"), ("width", 640), ("height", 16),
                                                  ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                     headers)
    for name, words, column in BROWSER_HEADERS:
        width = BROWSER_HEADER_WIDTHS.get(column, BROWSER_COLUMNS[column][1])
        right = column in ("players", "ping")
        # (over its column, on a wide screen too: the list's move and the
        # column's, its growth; a searched column's as wide as its words, its
        # magnifying glass after it)
        moved, grown = BROWSER_WIDE_COLUMNS[column]
        lines += _widget(f"{base}/{name}", [("type", "text"), ("width", width), ("height", 16), ("text", words),
                                           ("font", "ui\\small_ui"), ("color", PART_DIM),
                                           ("align", "right" if right else None),
                                           ("wide", wide(-WIDE_HALF + moved,
                                                         0 if column in BROWSER_SEARCHED else grown))],
                         ['<on event="a" run="gamespy select header"/>',
                          '<on event="start" run="gamespy select header"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>',
                          f'<child widget="{base}/header_sort_arrows"/>'])
    search = ['<on event="a" run="port browser search"/>', '<on event="start" run="port browser search"/>',
              '<on event="left_mouse" run="mouse emit accept event"/>']
    clear = [line.replace('"port browser search"', '"port browser search clear"') for line in search]
    for column in BROWSER_SEARCHED:
        moved, grown = BROWSER_WIDE_COLUMNS[column]
        (_, _, field_width), = [place for place in _search_places(column) if place[0] == "op_search_field"]
        lines += _widget(f"{base}/op_search_{column}", [("width", 16), ("height", 16),
                                                        ("bitmap", BROWSER_SEARCH_ICON),
                                                        ("wide", wide(-WIDE_HALF + moved))], search)
        lines += _widget(f"{base}/op_search_field_{column}",
                         [("type", "text"), ("width", field_width), ("height", 16),
                          ("bitmap", part_outline(field_width, 16)), ("font", "ui\\small_ui"),
                          ("color", "#FFFFFFFF"), ("text_x", 4), ("text_y", caps_text_y(16)),
                          ("text_flags", "no_focus_test"), ("wide", wide(-WIDE_HALF + moved, grown))], search)
        lines += _widget(f"{base}/op_search_clear_{column}", [("width", 16), ("height", 16),
                                                              ("bitmap", BROWSER_SEARCH_CLEAR),
                                                              ("wide", wide(-WIDE_HALF + moved + grown))], clear)
    lines += _widget(f"{base}/header_sort_arrows", [("width", 16), ("height", 16)],
                     [f'<child widget="{base}/header_sort_up_arrow"/>',
                      f'<child widget="{base}/header_sort_down_arrow"/>'])
    for way in ("up", "down"):
        lines += _widget(f"{base}/header_sort_{way}_arrow", [("width", 16), ("height", 16),
                                                            ("bitmap", f"bitmaps/arrow_sm_{way}")], [])
    # (a row: its game's star, its name with its tick rate's badge (OpenH1's
    # games) and its lock (a password) after it, its map, its mode, its
    # players and its ping's bars; or, the server browser's group's heading,
    # its words across the row: menu_functions.c's browser_heading_show; the
    # star, badge, lock and bars, 16 tall, in its middle)
    icon_y = (BROWSER_ROW_HEIGHT - 16) // 2
    for row in range(1, BROWSER_ROWS + 1):
        lines += _widget(f"{base}/server_item_{row}",
                         [("width", BROWSER_LIST_WIDTH), ("height", BROWSER_ROW_HEIGHT),
                          ("bitmap", part_row(BROWSER_LIST_WIDTH, BROWSER_ROW_HEIGHT)),
                          ("wide", wide(-WIDE_HALF, BROWSER_WIDE_LIST))],
                         ['<on event="a" run="gamespy select item"/>', '<on event="start" run="gamespy select item"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>',
                          '<on event="double_click" run="gamespy select item"/>',
                          f'<child widget="{FAVORITE_STAR_WIDGET}" x="{BROWSER_COLUMNS["favorite"][0]}" '
                          f'y="{icon_y}"/>',
                          *(f'<child widget="{base}/server_item_{column}" x="{BROWSER_COLUMNS[column][0]}"/>'
                            for column in ("server_name", "map", "type", "players")),
                          f'<child widget="{base}/server_item_tick" y="{icon_y}"/>',
                          f'<child widget="{base}/server_item_locked" y="{icon_y}"/>',
                          f'<child widget="{base}/server_item_ping" x="{BROWSER_COLUMNS["ping"][0]}" y="{icon_y}"/>',
                          f'<child widget="{base}/server_item_ping_ms" x="{BROWSER_COLUMNS["ping"][0]}"/>',
                          f'<child widget="{base}/server_item_heading" x="{BROWSER_COLUMNS["server_name"][0]}"/>'])
    lines += _widget(f"{base}/server_item_heading",
                     [("type", "text"), ("width", sum(BROWSER_COLUMNS["ping"]) - BROWSER_COLUMNS["server_name"][0]),
                      ("height", BROWSER_ROW_HEIGHT), ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"),
                      ("text_y", caps_text_y(BROWSER_ROW_HEIGHT)), ("text_flags", "no_focus_test"),
                      ("wide", wide(0, BROWSER_WIDE_LIST))], [])
    for column in ("server_name", "map", "type", "players"):
        lines += _widget(f"{base}/server_item_{column}",
                         [("type", "text"), ("width", BROWSER_COLUMNS[column][1]), ("height", BROWSER_ROW_HEIGHT),
                          ("font", "ui\\small_ui"),
                          ("color", "#FFFFFFFF" if column == "server_name" else "#FFC9DCF7"),
                          ("align", "right" if column == "players" else None),
                          ("text_y", caps_text_y(BROWSER_ROW_HEIGHT)),
                          ("wide", wide(*BROWSER_WIDE_COLUMNS[column]))], [])
    lines += _widget(f"{base}/server_item_tick", [("type", "text"), ("width", BROWSER_TICK_BADGE),
                                                  ("height", PART_PILL_HEIGHT),
                                                  ("bitmap", part_pill(BROWSER_TICK_BADGE)),
                                                  ("text_y", PILL_TEXT_Y), ("font", "ui\\small_ui"),
                                                  ("color", "#FFFFFFFF"), ("align", "center"),
                                                  ("text_flags", "no_focus_test")], [])
    lines += _widget(f"{base}/server_item_locked", [("width", 16), ("height", 16),
                                                    ("bitmap", f"{base}/locked_icon")], [])
    lines += _widget(f"{base}/server_item_ping", [("width", BROWSER_PING_BARS), ("height", 16),
                                                  ("bitmap", PING_BARS), ("wide", wide(*BROWSER_WIDE_COLUMNS["ping"]))],
                     [])
    # (its milliseconds, coloured by how good, "..." faded while measured:
    # menu_functions.c's pc_menu_text_color)
    lines += _widget(f"{base}/server_item_ping_ms", [("type", "text"), ("width", BROWSER_COLUMNS["ping"][1]),
                                                     ("height", BROWSER_ROW_HEIGHT), ("font", "ui\\small_ui"),
                                                     ("color", "#FFC9DCF7"), ("align", "right"),
                                                     ("text_y", caps_text_y(BROWSER_ROW_HEIGHT)),
                                                     ("text_flags", "no_focus_test"),
                                                     ("wide", wide(*BROWSER_WIDE_COLUMNS["ping"]))], [])
    # (the panel: the game chosen's name, map and mode, its kind, tick rate
    # and whether OpenCE's players join it, its players and ping, a line of
    # how it is (under way, a password, joining), and JOIN GAME over it:
    # menu_functions.c's browser_panel_show)
    # (PLAYERS and PING each a line: its title, and its value at its right)
    children = [("panel_title", 12, inner_width, 48, "ui\\large_ui", "#FFFFFFFF", None),
                ("panel_where", 60, inner_width, 44, "ui\\small_ui", SETTINGS_BLUE, None),
                ("panel_players_label", 154, 70, 20, "ui\\small_ui", PART_DIM, None),
                ("panel_players", 151, inner_width, 24, "ui\\large_ui", "#FFFFFFFF", "right"),
                ("panel_ping_label", 176, 70, 20, "ui\\small_ui", PART_DIM, None),
                ("panel_ping", 173, inner_width, 24, "ui\\large_ui", "#FFFFFFFF", "right"),
                ("panel_status", 202, inner_width, 60, "ui\\small_ui", SETTINGS_BLUE, None)]
    panel_children = []
    # (in a wider panel, the words as much wider as it, moved with it)
    panel_moved, panel_grown = BROWSER_WIDE_PANEL
    for name, y, width, height, font, color, align in children:
        panel_children.append(f'<child widget="{base}/{name}" x="{inner_left}" y="{panel_top + y}"/>')
        lines += _part_text(f"{base}/{name}", [("width", width), ("height", height), ("font", font),
                                               ("color", color), ("align", align),
                                               ("wide", wide(0, panel_grown) if width == inner_width else None)])
    for name, x, y, width in (("panel_kind", 0, 108, BROWSER_PILL), ("panel_tick", BROWSER_PILL + 4, 108, BROWSER_PILL),
                              ("panel_opence", 0, 128, BROWSER_WIDE_PILL)):
        panel_children.append(f'<child widget="{base}/{name}" x="{inner_left + x}" y="{panel_top + y}"/>')
        lines += _widget(f"{base}/{name}", [("type", "text"), ("controller", 1), ("width", width),
                                           ("height", PART_PILL_HEIGHT), ("bitmap", part_pill(width)),
                                           ("text_y", PILL_TEXT_Y),
                                           ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"), ("align", "center"),
                                           ("text_flags", "no_focus_test")], [])
    lines += _widget(f"{base}/browser_panel", [("controller", 1), ("left", panel_left), ("top", panel_top),
                                               ("width", panel_width), ("height", panel_height),
                                               ("bitmap", part_panel(panel_width, panel_height)),
                                               ("wide", wide(*BROWSER_WIDE_PANEL))], panel_children)
    join_w, join_h = BROWSER_JOIN
    lines += _widget(f"{base}/browser_join_bar", [("type", "column_list"), ("width", 640), ("height", join_h),
                                                  ("flags", "pass_unhandled_to_focused_child")],
                     [f'<child widget="{base}/button_join" x="{inner_left}"/>'])
    lines += _widget(f"{base}/button_join", [("type", "text"), ("width", join_w), ("height", join_h),
                                             ("bitmap", part_button(join_w, join_h)),
                                             ("wide", wide(panel_moved, panel_grown)),
                                             ("text", "%a-button JOIN GAME"), ("font", "ui\\small_ui"),
                                             ("color", "#FFFFFFFF"), ("text_x", 12), ("text_y", caps_text_y(join_h))],
                     ['<on event="a" run="gamespy select button"/>', '<on event="start" run="gamespy select button"/>',
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    # (CLEAR SEARCH, under the words for no games while the searches hide
    # every game: menu_functions.c's browser_clear_show)
    clear_w, clear_h = BROWSER_CLEAR
    lines += _widget(f"{base}/browser_clear_bar", [("type", "column_list"), ("width", 640), ("height", clear_h),
                                                   ("flags", "pass_unhandled_to_focused_child")],
                     [f'<child widget="{base}/button_clear_search" '
                      f'x="{BROWSER_LIST_X + (BROWSER_LIST_WIDTH - clear_w) // 2}"/>'])
    lines += _widget(f"{base}/button_clear_search", [("type", "text"), ("width", clear_w), ("height", clear_h),
                                                     ("bitmap", part_highlight(clear_w, clear_h)),
                                                     ("wide", wide(-WIDE_HALF + BROWSER_WIDE_LIST // 2)),
                                                     ("text", "%a-button CLEAR SEARCH"), ("font", "ui\\small_ui"),
                                                     ("color", PART_TEXT), ("text_x", 8),
                                                     ("text_y", caps_text_y(clear_h))],
                     ['<on event="a" run="port browser search clear"/>',
                      '<on event="start" run="port browser search clear"/>',
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    lines += _prompts(base, "join_game_button_bar", BROWSER_PROMPTS, text_x=BROWSER_PROMPT_TEXT_X, browser=True)
    return lines


@contextlib.contextmanager
def _browser_geometry(places: dict):
    """the browsers written with these places (BROWSER_TALL's names and
    values) in place of the module's own, which are back afterwards"""
    saved = {name: globals()[name] for name in places}
    globals().update(places)
    try:
        yield
    finally:
        globals().update(saved)


def _browsers() -> list:
    """the widgets the browsers' layout places: the server browser's (and
    the local network's and Join by Link's, its screen), its titles, PRO
    2V2's browser"""
    return _browser() + _join_game_extras() + _doubles_browser()


# the widgets of the tall layout that keep 16:9's places on a wider screen
# (no past): the tabs, whose LB and RB prompts are Settings',
# and the footer's prompts, spread for 16:9 (wider, they would meet)
BROWSER_TALL_CENTRED = re.compile(r"/(browser_tabs|tab_\w+|prompt_\w+)$")


def _past(wide_layout: str) -> str:
    """a widget's past (menu_tags.c's: its move and growth at 21:9 past
    16:9's) that takes its wide layout on to a wider screen's edges: as much
    again for each unit past 16:9 as for each past the 640"""
    dx, dw = (int(value) for value in wide_layout.split())
    return past(dx * PAST_EXTRA / WIDE_EXTRA, dw * PAST_EXTRA / WIDE_EXTRA)


def _browser_tall_widgets() -> list:
    """the browsers' widgets in the tall layout (BROWSER_TALL), each that it
    places otherwise, as <widget> elements' lines (tall_widgets)"""
    def parsed(lines):
        root = ElementTree.fromstring("<menus>" + "\n".join(lines) + "</menus>")
        return {element.get("name"): element for element in root.iter("widget")}

    classic = parsed(_browsers())
    with _browser_geometry(BROWSER_TALL):
        tall = parsed(_browsers())
    tall_foot(tall)
    lines = []
    for name, element in tall.items():
        if element.get("wide") and not element.get("past") and not BROWSER_TALL_CENTRED.search(name) and \
                _past(element.get("wide")):
            element.set("past", _past(element.get("wide")))
        if ElementTree.tostring(element) != ElementTree.tostring(classic[name]):
            element.tail = None
            lines.append(ElementTree.tostring(element, encoding="unicode"))
    return lines


def _search_places(column: str) -> list:
    """a searched column's parts in a row's places: (name, x, width) of its
    magnifying glass (after its title), its field (from the column's left
    to its X) and its X (at the column's right)"""
    x, width = BROWSER_COLUMNS[column]
    clear_x = x + width - 16
    return [("op_search", _header_x(column) + BROWSER_HEADER_WIDTHS[column], 16),
            ("op_search_field", x, clear_x - BROWSER_SEARCH_X_GAP - x), ("op_search_clear", clear_x, 16)]


def browser_search_frames(icons: Path, name: str, size: int = 16, colors: tuple = ("#2896FF", "#FFFFFF")) -> list:
    """a search's icon (Lucide's search or x), size pixels square: blue, and
    white while it has the focus (or a frame each of colors)"""
    svg = (icons / f"{name}.svg").read_text()
    return [(svg.replace('stroke="currentColor"', f'stroke="{color}"').replace('width="24"', f'width="{size}"')
             .replace('height="24"', f'height="{size}"'), size, size) for color in colors]


def _hub_panel(folder: str, place: tuple, wide_panel: tuple) -> list:
    """Multiplayer's panel (its list's description), in folder, at place (left, top, width, height),
    moved and widened on a wide screen by wide_panel: what is live for the item chosen, and its
    description (menu_functions.c's multiplayer_status_update finds them by their names: the
    computer's _hub, the touchscreen's _touch_hub, narrower)"""
    left, top, width, height = place
    x, inner = left + 14, width - 28
    panel, lines = [], []
    # (a narrow panel's best games: each its players and ping on its second line)
    compact = inner < 240

    # (each placed by its own left and top, which the panel's functions move
    # it from: menu_functions.c's multiplayer_status_number, the badges)
    def text(name, tx, ty, w, h, font, color, align=None, words=None, wide_layout=None):
        panel.append(f'<child widget="{folder}/{name}"/>')
        pairs = [("left", tx), ("top", ty), ("width", w), ("height", h), ("font", font), ("color", color),
                 ("align", align), ("wide", wide_layout)]
        return (_widget(f"{folder}/{name}", [("type", "text"), ("controller", 1), *pairs, ("text", words),
                                         ("text_flags", "no_focus_test")], [])
                if words else _part_text(f"{folder}/{name}", pairs))

    # (in a wider panel, moved with it: its words wider, the players counted
    # and each best game's players and ping at its right)
    grown, players_moved, right = wide(0, wide_panel[1]), wide_panel[1] // 2, wide(wide_panel[1])
    lines += text("multiplayer_status", x, top + 14, inner, 24, "ui\\small_ui" if compact else "ui\\large_ui",
                  "#FFFFFFFF", wide_layout=grown)
    lines += text("multiplayer_status_detail", x, top + 42, inner, 120, "ui\\large_ui", SETTINGS_BLUE,
                  wide_layout=grown)
    lines += text("online_now_label", x, top + 12, 200, 16, "ui\\small_ui", PART_DIM, words="ONLINE NOW")
    players_x = x + min(124, inner - 84)
    for count, count_x in (("games", x), ("players", players_x)):
        for digit in range(STATUS_DIGIT_PLACES):
            panel.append(f'<child widget="{folder}/online_{count}_{digit}"/>')
            lines += _widget(f"{folder}/online_{count}_{digit}", [("controller", 1),
                                                               ("left", count_x + DIGIT_SIZE[0] * digit),
                                                               ("top", top + 28), ("width", DIGIT_SIZE[0]),
                                                               ("height", DIGIT_SIZE[1]), ("bitmap", STATUS_DIGITS),
                                                               ("wide", wide(players_moved if count == "players"
                                                                             else 0))],
                             [])
    lines += text("online_games_label", x, top + 46, 80, 18, "ui\\small_ui", SETTINGS_BLUE)
    lines += text("online_players_label", players_x, top + 46, 90, 18, "ui\\small_ui", SETTINGS_BLUE,
                  wide_layout=wide(players_moved))
    lines += text("best_label", x, top + 76, 200, 16, "ui\\small_ui", PART_DIM, words="BEST FOR YOU")
    for row in range(BEST_GAMES):
        row_top = top + 94 + 40 * row
        lines += text(f"best_{row}_name", x, row_top, inner - 4 if compact else 166, 20, "ui\\large_ui", "#FFFFFFFF",
                      wide_layout=wide(0, wide_panel[1]))
        panel.append(f'<child widget="{folder}/best_{row}_badge"/>')
        lines += _widget(f"{folder}/best_{row}_badge", [("type", "text"), ("controller", 1), ("left", x),
                                                     ("top", row_top + 3), ("width", BROWSER_PILL),
                                                     ("height", PART_PILL_HEIGHT),
                                                     ("bitmap", part_pill(BROWSER_PILL)), ("text_y", PILL_TEXT_Y),
                                                     ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"),
                                                     ("align", "center"), ("text_flags", "no_focus_test")], [])
        lines += text(f"best_{row}_about", x, row_top + 19, inner - 104 if compact else 176, 18, "ui\\small_ui",
                      SETTINGS_BLUE,
                      wide_layout=wide(0, wide_panel[1]))
        lines += text(f"best_{row}_players", x + inner - 100, row_top + (19 if compact else 6), 70, 20,
                      "ui\\large_ui", "#FFFFFFFF",
                      "right", wide_layout=right)
        panel.append(f'<child widget="{folder}/best_{row}_ping"/>')
        lines += _widget(f"{folder}/best_{row}_ping", [("controller", 1), ("left", x + inner - 24),
                                                    ("top", row_top + (21 if compact else 9)), ("width", 24),
                                                    ("height", 16),
                                                    ("bitmap", PING_BARS), ("wide", right)], [])
    lines += text("multiplayer_options_txt", x, top + height - (96 if compact else 76), inner, 84 if compact else 64,
                  "ui\\small_ui", SETTINGS_BLUE,
                  wide_layout=grown)
    lines += _widget(f"{folder}/hub_panel", [("controller", 1), ("left", left), ("top", top), ("width", width),
                                            ("height", height), ("bitmap", part_panel(width, height)),
                                            ("wide", wide(*wide_panel))], panel)
    return lines


def _hub() -> list:
    """Multiplayer, in Settings' look: PLAY ONLINE's items (the server
    browser, its games counted; the local network, its games found; a
    friend's link; the party, its players: _party), HOST's (CREATE GAME and
    CO-OP CAMPAIGN, each a page: INTERNET, LOCAL NETWORK and OFFLINE, and
    the two co-ops), EDIT GAMETYPES under a line, the panel beside
    them (menu_functions.c's multiplayer_status_update: the games online
    and the best of them for the server browser, else what is live for the
    item, and its description), and the footer's key prompts. Each item
    opens what the PC version's (and the port's) did; the touchscreen has
    them as tiles (_touch_hub)"""
    left, top, width, height = HUB_PANEL
    item_w, item_h = HUB_ITEM
    joins = lambda screen: [f'<on event="a" run="mp type set mode" open="{screen}"/>',  # noqa: E731
                            f'<on event="start" run="mp type set mode" open="{screen}"/>']
    creates = ['<on event="a" run="join controller to mp game"/>',
               f'<on event="a" run="mp type set mode" open="{MT}/connected/connected_map_select_wrapper"/>']
    browser = f"{MT}/join_game/join_game_screen"
    # (each item's name tells menu_functions.c's multiplayer_mode_set what
    # it is, and multiplayer_items its panel)
    items = {
        "hub_join_internet": ("SERVER BROWSER", joins(browser), "browser_note"),
        "hub_join_lan_item": ("LOCAL NETWORK", joins(browser), "item_note"),
        "hub_join_direct": ("JOIN BY LINK", joins(browser), "invite_note"),
        # (the party's screen: _party)
        "hub_party": ("PARTY", [f'<on event="{event}" open="{MT}/party/party_screen"/>' for event in ("a", "start")],
                      "party_note"),
        # (the friends' screen: _friends)
        "hub_friends": ("FRIENDS", [f'<on event="{event}" open="{MT}/friends/friends_screen"/>'
                                    for event in ("a", "start")], "friends_note"),
        "hub_create": ("CREATE GAME ›", [f'<on event="{event}" open="{HUB}/create_screen"/>'
                                              for event in ("a", "start")], None),
        "hub_coop": ("CO-OP CAMPAIGN ›", [f'<on event="{event}" open="{HUB}/coop_screen"/>'
                                               for event in ("a", "start")], None),
        "hub_gametypes": ("EDIT GAMETYPES", [
            f'<on event="{event}" open="main_menu/settings_select/multiplayer_setup/playlist_select/'
            'gametype_select_screen"/>' for event in ("a", "start")], None),
        "hub_create_inter": ("INTERNET", creates, None),
        "hub_create_lan_item": ("LOCAL NETWORK", creates, None),
        # (a game of this computer alone, split screen, with bots as any
        # game's: menu_functions.c's multiplayer_mode_set)
        "hub_create_offline": ("OFFLINE", creates, None),
        "hub_online_coop": ("ONLINE CO-OP", creates, None),
        "hub_split_coop": ("SPLIT-SCREEN CO-OP", [
            f'<on event="{event}" run="port coop begin" open="{MT}/coop/player_2_profile_screen"/>'
            for event in ("a", "start")], None),
    }
    def page_list(name, sections, prompts, step=item_h + 2, gap=8):
        children, y = [], top
        for section, words, names in sections:
            if section:
                children.append(f'<child widget="{HUB}/{section}" x="{HUB_LIST_X}" y="{y}"/>')
                y += PART_SECTION_HEIGHT + 2
            for item in names:
                if item == "hub_gametypes":
                    y = MULTIPLAYER_LINE_PLACE[1] + HUB_GAMETYPES_GAP
                children.append(f'<child widget="{HUB}/{item}" x="{HUB_LIST_X}" y="{y}"/>')
                y += step
            y += gap
        children.append(f'<child widget="{HUB}/{prompts}" y="414"/>')
        return _widget(f"{HUB}/{name}", [("type", "column_list"), ("width", 640), ("height", 480),
                                         ("flags", "pass_unhandled_to_focused_child up_down_tabs_items"),
                                         ("description", f"{HUB}/hub_panel")],
                       ['<data input="port multiplayer status"/>', *children])

    # (Multiplayer's own list a unit closer, its sections closer, for its
    # ten items: HUB_LIST_STEP)
    online = ["hub_join_internet", "hub_join_lan_item", "hub_join_direct", "hub_party", "hub_friends"]
    lines = page_list("hub_list", [("section_online", "PLAY ONLINE", online),
                                   ("section_host", "HOST", ["hub_create", "hub_coop"]),
                                   (None, None, ["hub_gametypes"])], "hub_prompts", HUB_LIST_STEP, HUB_SECTION_GAP)
    lines += _section(f"{HUB}/section_online", "PLAY ONLINE", item_w, wide(-WIDE_HALF, HUB_WIDE_ITEMS))
    lines += _section(f"{HUB}/section_host", "HOST", item_w, wide(-WIDE_HALF, HUB_WIDE_ITEMS))
    lines += _widget(f"{HUB}/hub_divider", [("width", item_w), ("height", 4), ("bitmap", part_line(item_w)),
                                            ("wide", wide(-WIDE_HALF, HUB_WIDE_ITEMS))], [])
    # (CREATE GAME's page and CO-OP CAMPAIGN's: their two items, the same
    # panel, B back to Multiplayer)
    for page, words, names in (("create", "CREATE GAME", ["hub_create_inter", "hub_create_lan_item",
                                                          "hub_create_offline"]),
                               ("coop", "CO-OP CAMPAIGN", ["hub_online_coop", "hub_split_coop"])):
        lines += _widget(f"{HUB}/{page}_screen", [("width", 640), ("height", 480),
                                                  ("flags", "pass_unhandled_to_focused_child"),
                                                  ("bitmap", "bitmaps/gradient")],
                         ['<on event="created" run="mp type menu initialize"/>',
                          '<on event="deleted" run="port multiplayer status end"/>',
                          f'<child widget="{MT}/header_multiplayer"/>',
                          f'<child widget="{HUB}/{page}_list" platform="pointer"/>',
                          f'<child widget="{HUB}/touch/{page}_list" platform="touch"/>'])
        lines += page_list(f"{page}_list", [(f"section_{page}", words, names)], "page_prompts")
        lines += _section(f"{HUB}/section_{page}", words, item_w, wide(-WIDE_HALF, HUB_WIDE_ITEMS))
    for name, (words, handlers, note) in items.items():
        lines += _widget(f"{HUB}/{name}", [("type", "text"), ("width", item_w), ("height", item_h),
                                           ("wide", wide(-WIDE_HALF, HUB_WIDE_ITEMS)),
                                           ("bitmap", part_highlight(item_w, item_h)), ("text", words),
                                           ("font", "ui\\large_ui"), ("color", SETTINGS_BLUE), ("text_x", 10),
                                           ("text_y", caps_text_y(item_h, large=True))],
                         [*handlers, '<on event="left_mouse" run="mouse emit accept event"/>',
                          *([f'<child widget="{HUB}/{note}"/>'] if note else [])])
    # (at the items' ends: the server browser's games, the local network's
    # found, an invite link copied, in green, the party's players:
    # menu_functions.c's multiplayer_status_notes)
    # (right-aligned in from the highlight's end, clear of the items' words)
    for name, color in (("browser_note", "#FF7FB2FF"), ("item_note", "#FF7FB2FF"), ("invite_note", "#FF5ED38C"),
                        ("party_note", "#FF7FB2FF"),
                        ("friends_note", "#FF5ED38C")):
        lines += _widget(f"{HUB}/{name}", [("type", "text"), ("width", item_w - 16), ("height", item_h),
                                           ("wide", wide(0, HUB_WIDE_ITEMS)),
                                           ("font", "ui\\small_ui"), ("color", color), ("align", "right"),
                                           ("text_y", caps_text_y(item_h)), ("text_flags", "no_focus_test")], [])
    lines += _prompts(HUB, "hub_prompts", HUB_PROMPTS)
    lines += _prompts(HUB, "page_prompts", HUB_PAGE_PROMPTS, defined=tuple(name for name, *_ in HUB_PROMPTS))
    lines += _hub_panel(HUB, HUB_PANEL, HUB_WIDE_PANEL)
    lines += _strings(f"{HUB}/descriptions", HUB_DESCRIPTIONS)
    return lines


def _party() -> list:
    """the Party screen (port/linux/game/party_menu.inc), in Multiplayer's
    look (_hub's parts): PARTY's section over its members, a row each (its
    name, the leader's pill, and where it is: with the leader, or why not),
    words in their place out of a party; the panel beside them (the party's
    size, its link, where the leader is and the follow, what just happened,
    and what a party is); the footer's key prompts, each shown when it
    applies: MAKE PARTY or COPY INVITE (A), PASTE LINK, JOIN LEADER or END
    PARTY (X), LEAVE PARTY (Y), BACK. Every prompt runs "port party button"
    ("port party x" and "y" the screen's X and Y), which joins the leader's
    game first once it is found (an A press posted). The touchscreen opens it
    from PARTY on Multiplayer's bar (WIDGET_PATCHES). On a wide screen it is
    laid out as Multiplayer is (HUB_WIDE_ITEMS, HUB_WIDE_PANEL)"""
    base = f"{MT}/party"
    left, top, width, height = HUB_PANEL
    item_w = HUB_ITEM[0]
    # (the members' column as wide as Multiplayer's items, its names and
    # where they are each half the room)
    items_wide, half = wide(-WIDE_HALF, HUB_WIDE_ITEMS), HUB_WIDE_ITEMS // 2
    lines = _text_button(f"{MT}/multiplayer_button_party", "PARTY",
                         [f'<on event="{event}" open="{base}/party_screen"/>' for event in ("a", "start")])
    rows = [f'<child widget="{base}/party_{part}_{row}"/>' for row in range(PARTY_ROWS)
            for part in ("name", "where", "leader")]
    lines += _widget(f"{base}/party_screen", [("width", 640), ("height", 480),
                                              ("flags", "pass_unhandled_to_focused_child"),
                                              ("bitmap", "bitmaps/gradient")],
                     ['<on event="created" run="port party open"/>', '<on event="b" back="true"/>',
                      '<on event="back" back="true"/>', '<on event="x" run="port party x"/>',
                      '<on event="y" run="port party y"/>', f'<child widget="{MT}/header_multiplayer"/>',
                      f'<child widget="{base}/section_party" x="{HUB_LIST_X}" y="{top}"/>',
                      f'<child widget="{base}/party_count"/>', f'<child widget="{base}/party_empty"/>', *rows,
                      f'<child widget="{base}/party_panel"/>',
                      f'<child widget="{base}/party_list" platform="pointer"/>',
                      f'<child widget="{base}/touch/party_list" platform="touch"/>'])
    lines += _section(f"{base}/section_party", "PARTY", item_w, items_wide)
    lines += _part_text(f"{base}/party_count", [("left", HUB_LIST_X), ("top", top + 2), ("width", item_w - 4),
                                               ("height", 16), ("font", "ui\\small_ui"), ("color", PART_DIM),
                                               ("align", "right"), ("wide", items_wide)])
    # (the list's words out of a party: menu_functions.c's browser_empty's)
    lines += _part_text(f"{base}/party_empty", [("left", HUB_LIST_X + 16), ("top", 180), ("width", item_w - 32),
                                               ("height", 100), ("font", "ui\\large_ui"), ("color", SETTINGS_BLUE),
                                               ("align", "center"), ("wide", items_wide)])
    # (a member's row: its name, the leader's pill in its place's, else where
    # it is)
    for row in range(PARTY_ROWS):
        y = top + PART_SECTION_HEIGHT + 4 + PARTY_ROW_STEP * row
        lines += _part_text(f"{base}/party_name_{row}", [("left", HUB_LIST_X + 6), ("top", y), ("width", 150),
                                                        ("height", PARTY_ROW_STEP), ("font", "ui\\small_ui"),
                                                        ("color", "#FFFFFFFF"), ("wide", wide(-WIDE_HALF, half))])
        lines += _part_text(f"{base}/party_where_{row}", [("left", HUB_LIST_X + 156), ("top", y),
                                                         ("width", item_w - 160), ("height", PARTY_ROW_STEP),
                                                         ("font", "ui\\small_ui"), ("color", SETTINGS_BLUE),
                                                         ("align", "right"), ("wide", wide(-WIDE_HALF + half, half))])
        lines += _widget(f"{base}/party_leader_{row}", [("type", "text"), ("controller", 1),
                                                         ("left", HUB_LIST_X + item_w - BROWSER_PILL - 4),
                                                         ("top", y + 1), ("width", BROWSER_PILL),
                                                         ("height", PART_PILL_HEIGHT),
                                                         ("bitmap", part_pill(BROWSER_PILL)),
                                                         ("text_y", PILL_TEXT_Y), ("text", "LEADER"),
                                                         ("wide", wide(-WIDE_HALF + HUB_WIDE_ITEMS)),
                                                         ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"),
                                                         ("align", "center"), ("text_flags", "no_focus_test")], [])
    # (the panel, Multiplayer's: menu_functions.c's party_screen_update)
    x, inner = left + 14, width - 28
    panel = []

    def text(name, ty, h, font, color, words=None):
        panel.append(f'<child widget="{base}/{name}"/>')
        pairs = [("left", x), ("top", top + ty), ("width", inner), ("height", h), ("font", font), ("color", color),
                 ("wide", wide(0, HUB_WIDE_PANEL[1]))]
        return (_widget(f"{base}/{name}", [("type", "text"), ("controller", 1), *pairs, ("text", words),
                                           ("text_flags", "no_focus_test")], [])
                if words else _part_text(f"{base}/{name}", pairs))

    lines += text("panel_title", 14, 24, "ui\\large_ui", "#FFFFFFFF")
    lines += text("panel_link_label", 44, 16, "ui\\small_ui", PART_DIM, words="PARTY LINK")
    lines += text("panel_link", 60, 18, "ui\\small_ui", "#FFFFFFFF")
    lines += text("panel_status", 86, 66, "ui\\large_ui", SETTINGS_BLUE)
    lines += text("panel_notice", 160, 66, "ui\\small_ui", "#FFFFFFFF")
    lines += text("panel_about", height - 76, 64, "ui\\small_ui", SETTINGS_BLUE)
    lines += _widget(f"{base}/party_panel", [("controller", 1), ("left", left), ("top", top), ("width", width),
                                             ("height", height), ("bitmap", part_panel(width, height)),
                                             ("wide", wide(*HUB_WIDE_PANEL))], panel)
    lines += _widget(f"{base}/party_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                            ("flags", "pass_unhandled_to_focused_child up_down_tabs_children")],
                     ['<data input="port party update"/>', f'<child widget="{base}/party_prompts" y="414"/>'])
    lines += _prompts(base, "party_prompts", PARTY_PROMPTS)
    return lines


# the PRO 2V2 screen's footer prompts (menu_functions.c's
# matchmaking_screen_update shows CHOOSE or, while FIND GAME searches,
# CANCEL)
DOUBLES_PROMPTS = [
    ("prompt_search", "%a-button CHOOSE", 28, 124, '<on event="a" run="port matchmaking button"/>'),
    ("prompt_cancel", "%x-button CANCEL", 28, 124, '<on event="a" run="port matchmaking button"/>'),
    ("prompt_back", "%b-button BACK", 516, 96, '<on event="a" run="port matchmaking button"/>'),
]


def _doubles() -> list:
    """the main menu's PRO 2V2 (main_menu_item_doubles, in the redraws' letters:
    menu_item_frames) and its screen (_matchmaking_screen), a row for each
    kind, CLASSIC and CRISPY: A on one opens the PRO 2V2 browser of
    its playlist (matchmaking_menu.inc), and the panel says why it cannot be
    searched (internet play off, no maps for it)"""
    lines = _widget("main_menu/main_menu_item_doubles",
                    [("type", "text"), ("width", 256), ("height", 33), ("bitmap", "main_menu/menu_doubles")],
                    [f'<on event="a" open="{DOUBLES}/doubles_screen"/>',
                     f'<on event="start" open="{DOUBLES}/doubles_screen"/>',
                     '<on event="left_mouse" run="mouse emit accept event"/>'])
    lines += _header(f"{DOUBLES}/header_doubles", f"{DOUBLES}/header_doubles")
    return lines + _matchmaking_screen(DOUBLES, "doubles", f"{DOUBLES}/header_doubles", "2 AGAINST 2", DOUBLES_ROWS,
                                       "Pro settings on the 2v2 maps, 120 ticks. Classic: Instant Aim off, lead "
                                       "your shots. Crispy: Instant Aim on. Each lists only its own games.",
                                       DOUBLES_PROMPTS) + _doubles_browser()


def _doubles_browser() -> list:
    """the 2V2 browser (port/linux/game/doubles_browser.inc): a kind's games
    in the server browser's own column titles and rows (join_game's widgets,
    filled by the server browser's code, kept to the kind's games), HOST
    GAME and FIND GAME under them, and the panel on the right: the game
    chosen (the server browser's panel's words) over the friends online,
    those in a 2v2 of the kind first; the friends' rows are the list's, after
    the buttons. Its title is 2V2's, the kind and its rules on the line
    under it"""
    base = f"{DOUBLES}/browser"
    browser = f"{MT}/join_game"
    list_name = f"{base}/doubles_browser_list"
    panel_left, panel_top, panel_width, panel_height = BROWSER_PANEL
    inner_left, inner_width = panel_left + 12, panel_width - 24
    panel_moved, panel_grown = BROWSER_WIDE_PANEL
    lines = _widget(f"{base}/doubles_browser_screen",
                    [("width", 640), ("height", 480), ("flags", "pass_unhandled_to_focused_child"),
                     ("bitmap", BROWSER_BACKGROUND)],
                    ['<on event="created" run="port doubles init"/>',
                     '<on event="deleted" run="port doubles dispose"/>',
                     '<on event="b" run="gamespy back handler"/>', '<on event="back" run="gamespy back handler"/>',
                     '<on event="x" run="port doubles x"/>',
                     '<on event="right_trigger" run="port browser refresh"/>',
                     '<on event="right_thumb" run="port browser search next"/>',
                     f'<child widget="{base}/header_doubles_browser"/>',
                     f'<child widget="{base}/doubles_kind"/>',
                     f'<child widget="{browser}/browser_counts"/>',
                     f'<child widget="{browser}/browser_columns_line"/>',
                     f'<child widget="{browser}/browser_empty"/>',
                     f'<child widget="{list_name}"/>'])
    # (the kind and its rules, under the title where the server browser has
    # its tabs: doubles_browser.inc fills it in)
    # (its title PRO 2V2's picture, a widget of its own: the browsers' place
    # for it, BROWSER_TITLE)
    lines += _browser_title(f"{base}/header_doubles_browser", f"{DOUBLES}/header_doubles")
    lines += _part_text(f"{base}/doubles_kind", [("left", BROWSER_LIST_X + 4), ("top", BROWSER_TABS_TOP + 2),
                                                ("width", BROWSER_LIST_WIDTH), ("height", 20), ("font", "ui\\large_ui"),
                                                ("color", "#FFFFFFFF"), ("wide", wide(-WIDE_HALF, BROWSER_WIDE_LIST))])
    rows = [f'<child widget="{browser}/server_item_{row}" x="{BROWSER_LIST_X}" '
            f'y="{BROWSER_ROWS_TOP + BROWSER_ROW_STEP * (row - 1)}"/>' for row in range(1, DOUBLES_BROWSER_ROWS + 1)]
    friends = [f'<child widget="{base}/doubles_friend_{row}" x="{inner_left}" '
               f'y="{panel_top + DOUBLES_FRIENDS_TOP + DOUBLES_FRIEND_STEP * (row - 1)}"/>'
               for row in range(1, DOUBLES_FRIEND_ROWS + 1)]
    lines += _widget(list_name, [("type", "column_list"), ("width", 640), ("height", 480),
                                 ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                                 ("description", f"{base}/doubles_panel")],
                     ['<data input="port doubles update"/>',
                      f'<child widget="{browser}/join_game_header" y="{BROWSER_HEADERS_TOP}"/>',
                      *rows,
                      f'<child widget="{base}/doubles_actions" '
                      f'y="{BROWSER_ROWS_TOP + BROWSER_ROW_STEP * DOUBLES_BROWSER_ROWS + 8}"/>',
                      *friends,
                      f'<child widget="{browser}/browser_clear_bar" y="{BROWSER_CLEAR_TOP}"/>',
                      f'<child widget="{base}/doubles_prompts" y="{BROWSER_FOOTER_TOP}"/>'])
    # (HOST GAME and FIND GAME, under the rows: left and right between them)
    join_w, join_h = BROWSER_JOIN
    lines += _widget(f"{base}/doubles_actions", [("type", "column_list"), ("width", 640), ("height", join_h),
                                                 ("flags", "pass_unhandled_to_focused_child left_right_tabs_children")],
                     [f'<child widget="{base}/button_doubles_host" x="{BROWSER_LIST_X}"/>',
                      f'<child widget="{base}/button_doubles_find" x="{BROWSER_LIST_X + join_w + 8}"/>'])
    for name, words, run in (("button_doubles_host", "HOST GAME", "port doubles host"),
                             ("button_doubles_find", "FIND GAME", "port doubles find")):
        lines += _widget(f"{base}/{name}", [("type", "text"), ("width", join_w), ("height", join_h),
                                           ("bitmap", part_button_set(join_w, join_h)), ("wide", wide(-WIDE_HALF)),
                                           ("text", words), ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"),
                                           ("align", "center"), ("text_y", caps_text_y(join_h))],
                         [f'<on event="a" run="{run}"/>', f'<on event="start" run="{run}"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>'])
    # (a friend's row: their name, and at its end where they are: green in
    # a 2v2 of this kind, blue otherwise)
    for row in range(1, DOUBLES_FRIEND_ROWS + 1):
        lines += _widget(f"{base}/doubles_friend_{row}",
                         [("type", "text"), ("width", inner_width), ("height", DOUBLES_FRIEND_HEIGHT),
                          ("wide", wide(panel_moved, panel_grown)),
                          ("bitmap", part_highlight(inner_width, DOUBLES_FRIEND_HEIGHT)),
                          ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"), ("text_x", 4),
                          ("text_y", caps_text_y(DOUBLES_FRIEND_HEIGHT))],
                         ['<on event="a" run="port doubles friend"/>', '<on event="start" run="port doubles friend"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>',
                          f'<child widget="{base}/df_note_{row}"/>', f'<child widget="{base}/df_live_{row}"/>'])
        for note, color in ((f"df_note_{row}", "#FF7FB2FF"), (f"df_live_{row}", "#FF5ED38C")):
            lines += _widget(f"{base}/{note}", [("type", "text"), ("width", inner_width - 6),
                                                ("height", DOUBLES_FRIEND_HEIGHT), ("wide", wide(0, panel_grown)),
                                                ("font", "ui\\small_ui"), ("color", color), ("align", "right"),
                                                ("text_y", caps_text_y(DOUBLES_FRIEND_HEIGHT)),
                                                ("text_flags", "no_focus_test")], [])
    # (the panel: the game chosen in the server browser's panel's words,
    # its own widgets, then FRIENDS ONLINE over the friends' rows)
    panel = [f'<child widget="{browser}/panel_title" x="{inner_left}" y="{panel_top + 10}"/>',
             f'<child widget="{browser}/panel_where" x="{inner_left}" y="{panel_top + 40}"/>',
             f'<child widget="{browser}/panel_status" x="{inner_left}" y="{panel_top + 80}"/>',
             f'<child widget="{base}/doubles_friends_title" x="{inner_left}" y="{panel_top + DOUBLES_FRIENDS_TOP - 20}"/>',
             f'<child widget="{base}/doubles_friends_empty" x="{inner_left}" y="{panel_top + DOUBLES_FRIENDS_TOP}"/>']
    lines += _widget(f"{base}/doubles_friends_title",
                     [("type", "text"), ("controller", 1), ("width", inner_width), ("height", 18),
                      ("text", "FRIENDS ONLINE"), ("font", "ui\\small_ui"),
                      ("color", PART_DIM), ("text_x", 4), ("wide", wide(0, panel_grown)),
                      ("text_flags", "no_focus_test")], [])
    lines += _part_text(f"{base}/doubles_friends_empty", [("width", inner_width), ("height", 40),
                                                         ("font", "ui\\small_ui"), ("color", SETTINGS_BLUE),
                                                         ("wide", wide(0, panel_grown))])
    lines += _widget(f"{base}/doubles_panel", [("controller", 1), ("left", panel_left), ("top", panel_top),
                                               ("width", panel_width), ("height", panel_height),
                                               ("bitmap", part_panel(panel_width, panel_height)),
                                               ("wide", wide(*BROWSER_WIDE_PANEL))], panel)
    lines += _prompts(base, "doubles_prompts", DOUBLES_BROWSER_PROMPTS, browser=True)
    return lines


# the 2V2 browser's footer: the server browser's REFRESH, SEARCH and SORT,
# and BACK; for the friend chosen, in REFRESH's place what A does (JOIN, else
# INVITE), and X INVITE in SORT's where JOIN and INVITE both are offered
# (doubles_browser.inc's doubles_friend_prompts_show)
DOUBLES_BROWSER_PROMPTS = [
    ("prompt_refresh", "%right-trigger REFRESH", 24, 102, '<on event="a" run="port browser refresh"/>'),
    ("prompt_join", "%a-button JOIN", 24, 102, '<on event="a" run="port doubles join"/>'),
    ("prompt_invite", "%a-button INVITE", 24, 102, '<on event="a" run="port doubles invite"/>'),
    ("prompt_search", "%right-thumb SEARCH", 238, 97, '<on event="a" run="port browser search next"/>'),
    ("prompt_sort", "%x-button SORT", 337, 90, '<on event="a" run="port browser sort"/>'),
    ("prompt_invite_x", "%x-button INVITE", 337, 90, '<on event="a" run="port doubles invite"/>'),
    ("prompt_back", "%b-button BACK", 528, 88, '<on event="a" run="mouse emit back event"/>'),
]


def _matchmaking_screen(base: str, name: str, header: str, section: str, row_count: int, help_text: str,
                        prompts: list) -> list:
    """matchmaking's screen (PRO 2V2's, _doubles): its rows under section,
    the panel, the prompts; its list <name>_list"""
    left, top, width, height = HUB_PANEL
    item_w, item_h = HUB_ITEM
    step = item_h + 2
    items_wide = wide(-WIDE_HALF, HUB_WIDE_ITEMS)
    rows = [f'<child widget="{base}/mm_row_{row}" x="{HUB_LIST_X}" y="{top + PART_SECTION_HEIGHT + 2 + step * row}"/>'
            for row in range(row_count)]
    lines = _widget(f"{base}/{name}_screen", [("width", 640), ("height", 480),
                                              ("flags", "pass_unhandled_to_focused_child"),
                                              ("bitmap", "bitmaps/gradient")],
                    ['<on event="b" back="true"/>', '<on event="back" back="true"/>',
                     '<on event="x" run="port matchmaking x"/>', f'<child widget="{header}"/>',
                     f'<child widget="{base}/section_matchmaking" x="{HUB_LIST_X}" y="{top}"/>',
                     f'<child widget="{base}/matchmaking_panel"/>', f'<child widget="{base}/{name}_list"/>'])
    lines += _section(f"{base}/section_matchmaking", section, item_w, items_wide)
    lines += _widget(f"{base}/{name}_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                             ("flags", "pass_unhandled_to_focused_child up_down_tabs_items")],
                     ['<data input="port matchmaking update"/>', *rows,
                      f'<child widget="{base}/matchmaking_prompts" y="414"/>'])
    # (a playlist's row: its name, filled in, and what its search does at
    # its end)
    for row in range(row_count):
        lines += _widget(f"{base}/mm_row_{row}", [("type", "text"), ("width", item_w), ("height", item_h),
                                                  ("wide", items_wide), ("bitmap", part_highlight(item_w, item_h)),
                                                  ("font", "ui\\large_ui"), ("color", SETTINGS_BLUE), ("text_x", 10),
                                                  ("text_y", caps_text_y(item_h, large=True))],
                         ['<on event="a" run="port matchmaking button"/>',
                          '<on event="start" run="port matchmaking button"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>',
                          f'<child widget="{base}/mm_note_{row}"/>'])
        lines += _widget(f"{base}/mm_note_{row}", [("type", "text"), ("width", item_w - 16), ("height", item_h),
                                                   ("wide", wide(0, HUB_WIDE_ITEMS)), ("font", "ui\\small_ui"),
                                                   ("color", "#FF5ED38C"), ("align", "right"),
                                                   ("text_y", caps_text_y(item_h)),
                                                   ("text_flags", "no_focus_test")], [])
    # (the panel, Multiplayer's: menu_functions.c's matchmaking_screen_update)
    x, inner = left + 14, width - 28
    panel = []

    def text(name, ty, h, font, color, words=None, flags=None):
        panel.append(f'<child widget="{base}/{name}"/>')
        pairs = [("left", x), ("top", top + ty), ("width", inner), ("height", h), ("font", font), ("color", color),
                 ("wide", wide(0, HUB_WIDE_PANEL[1]))]
        return (_widget(f"{base}/{name}", [("type", "text"), ("controller", 1), *pairs, ("text", words),
                                           ("text_flags", "no_focus_test" + (f" {flags}" if flags else ""))], [])
                if words else _part_text(f"{base}/{name}", pairs))

    lines += text("panel_title", 14, 24, "ui\\large_ui", "#FFFFFFFF")
    lines += text("panel_about", 40, 36, "ui\\small_ui", SETTINGS_BLUE)
    lines += text("panel_status_label", 84, 16, "ui\\small_ui", PART_DIM, words="SEARCH")
    lines += text("panel_status", 100, 24, "ui\\large_ui", "#FFFFFFFF")
    lines += text("panel_detail", 126, 84, "ui\\small_ui", SETTINGS_BLUE)
    # (wrapped in its box, as a dialog's message is: one line it ran past the
    # panel's edge; four lines tall for 4:3's narrower panel)
    lines += text("panel_help", height - 90, 78, "ui\\small_ui", SETTINGS_BLUE, words=help_text, flags="wrap")
    lines += _widget(f"{base}/matchmaking_panel", [("controller", 1), ("left", left), ("top", top),
                                                   ("width", width), ("height", height),
                                                   ("bitmap", part_panel(width, height)),
                                                   ("wide", wide(*HUB_WIDE_PANEL))], panel)
    lines += _prompts(base, "matchmaking_prompts", prompts)
    return lines


# the Friends screen's (_friends, menu_functions.c's friends_menu.inc): its
# rows (the first this profile's own code, then the list:
# port/linux/src/p2p_friends.c's order), and its footer's prompts, those of
# the row chosen shown (friends_screen_update): its first action (A), its
# second (X), its third (Y: REMOVE, BLOCK, or the own row's APPEAR OFFLINE
# or ONLINE), each wide enough for the keyboard's keys' names ("Enter")
FRIENDS_ROWS = 10
FRIENDS_PROMPTS = [
    ("prompt_copy", "%a-button COPY CODE", 28, 144, '<on event="a" run="port friends button"/>'),
    ("prompt_join", "%a-button JOIN", 28, 144, '<on event="a" run="port friends button"/>'),
    ("prompt_accept", "%a-button ACCEPT", 28, 144, '<on event="a" run="port friends button"/>'),
    ("prompt_add", "%a-button ADD FRIEND", 28, 144, '<on event="a" run="port friends button"/>'),
    ("prompt_unblock", "%a-button UNBLOCK", 28, 144, '<on event="a" run="port friends button"/>'),
    ("prompt_code", "%x-button ADD BY CODE", 176, 144, '<on event="a" run="port friends button"/>'),
    ("prompt_invite", "%x-button INVITE", 176, 144, '<on event="a" run="port friends button"/>'),
    ("prompt_ignore", "%x-button IGNORE", 176, 144, '<on event="a" run="port friends button"/>'),
    ("prompt_cancel", "%x-button CANCEL", 176, 144, '<on event="a" run="port friends button"/>'),
    ("prompt_remove", "%y-button REMOVE", 324, 164, '<on event="a" run="port friends button"/>'),
    ("prompt_block", "%y-button BLOCK", 324, 164, '<on event="a" run="port friends button"/>'),
    ("prompt_hide", "%y-button APPEAR OFFLINE", 324, 164, '<on event="a" run="port friends button"/>'),
    ("prompt_show", "%y-button APPEAR ONLINE", 324, 164, '<on event="a" run="port friends button"/>'),
    ("prompt_back", "%b-button BACK", 516, 96, '<on event="a" run="port friends button"/>'),
]
# (the touchscreen's: buttons, their words alone)
TOUCH_FRIENDS_PROMPTS = [
    (name, words.split(" ", 1)[1], x, width, handler) for name, words, x, width, handler in [
        ("prompt_copy", "% COPY CODE", 28, 120, '<on event="a" run="port friends button"/>'),
        ("prompt_join", "% JOIN", 28, 120, '<on event="a" run="port friends button"/>'),
        ("prompt_accept", "% ACCEPT", 28, 120, '<on event="a" run="port friends button"/>'),
        ("prompt_add", "% ADD FRIEND", 28, 120, '<on event="a" run="port friends button"/>'),
        ("prompt_unblock", "% UNBLOCK", 28, 120, '<on event="a" run="port friends button"/>'),
        ("prompt_code", "% ADD BY CODE", 152, 120, '<on event="a" run="port friends button"/>'),
        ("prompt_invite", "% INVITE", 152, 120, '<on event="a" run="port friends button"/>'),
        ("prompt_ignore", "% IGNORE", 152, 120, '<on event="a" run="port friends button"/>'),
        ("prompt_cancel", "% CANCEL", 152, 120, '<on event="a" run="port friends button"/>'),
        ("prompt_remove", "% REMOVE", 276, 106, '<on event="a" run="port friends button"/>'),
        ("prompt_block", "% BLOCK", 276, 106, '<on event="a" run="port friends button"/>'),
        ("prompt_hide", "% HIDE ME", 276, 106, '<on event="a" run="port friends button"/>'),
        ("prompt_show", "% SHOW ME", 276, 106, '<on event="a" run="port friends button"/>'),
        ("prompt_back", "% BACK", 502, 110, '<on event="a" run="port friends button"/>'),
    ]]


def _friends_panel(base: str, place: tuple, wide_panel: tuple, folder: str) -> list:
    """the Friends screen's panel, at place (left, top, width, height), wider
    on a wide screen by wide_panel: the row chosen's kind, name, where it is
    and what it does (menu_functions.c's friends_screen_update), and this
    profile's code at its foot"""
    left, top, width, height = place
    x, inner = left + 14, width - 28
    narrow = inner < 240
    panel, lines = [], []

    def text(name, ty, h, font, color, words=None):
        panel.append(f'<child widget="{folder}/{name}"/>')
        pairs = [("left", x), ("top", top + ty), ("width", inner), ("height", h), ("font", font), ("color", color),
                 ("wide", wide(0, wide_panel[1]))]
        return (_widget(f"{folder}/{name}", [("type", "text"), ("controller", 1), *pairs, ("text", words),
                                             ("text_flags", "no_focus_test")], [])
                if words else _part_text(f"{folder}/{name}", pairs))

    lines += text("panel_kind", 12, 16, "ui\\small_ui", PART_DIM)
    lines += text("panel_title", 28, 24, "ui\\large_ui", "#FFFFFFFF")
    lines += text("panel_status", 56, 44, "ui\\large_ui", SETTINGS_BLUE)
    lines += text("panel_detail", 104, 100 if narrow else 84, "ui\\small_ui", SETTINGS_BLUE)
    lines += text("panel_code_label", height - 96, 16, "ui\\small_ui", PART_DIM, words="YOUR FRIEND CODE")
    lines += text("panel_code", height - 80, 24, "ui\\large_ui", "#FFFFFFFF")
    lines += text("panel_help", height - 54, 44, "ui\\small_ui", SETTINGS_BLUE)
    lines += _widget(f"{folder}/friends_panel", [("controller", 1), ("left", left), ("top", top), ("width", width),
                                                ("height", height), ("bitmap", part_panel(width, height)),
                                                ("wide", wide(*wide_panel))], panel)
    return lines


def _friends() -> list:
    """the Friends screen (port/linux/game/friends_menu.inc), in
    Multiplayer's look (_hub's parts): FRIENDS's section (how many are
    online at its end) over its rows: this profile's code first (COPY CODE,
    ADD BY CODE), then the friends online, the friend requests, the friends
    offline, the requests sent, the recent players and the codes blocked,
    each its name and, at its end, where it is or what it is; the panel
    beside them (the row chosen: its kind, name, where it is and its game,
    and this profile's code); the footer's prompts of the row chosen: COPY
    CODE, JOIN, ACCEPT, ADD FRIEND or UNBLOCK (A), ADD BY CODE, INVITE,
    IGNORE or CANCEL (X), APPEAR OFFLINE or ONLINE, REMOVE or BLOCK (Y),
    BACK. The list scrolls
    at its ends. On a wide screen it is laid out as Multiplayer is
    (HUB_WIDE_ITEMS, HUB_WIDE_PANEL); the touchscreen's is _touch_friends"""
    base = f"{MT}/friends"
    top = HUB_PANEL[1]
    item_w, item_h = HUB_ITEM
    step = item_h + 2
    items_wide = wide(-WIDE_HALF, HUB_WIDE_ITEMS)
    lines = _widget(f"{base}/friends_screen", [("width", 640), ("height", 480),
                                               ("flags", "pass_unhandled_to_focused_child"),
                                               ("bitmap", "bitmaps/gradient")],
                    ['<on event="created" run="port friends open"/>', '<on event="b" back="true"/>',
                     '<on event="back" back="true"/>', '<on event="x" run="port friends x"/>',
                     '<on event="y" run="port friends y"/>',
                     f'<child widget="{MT}/header_multiplayer"/>',
                     f'<child widget="{base}/section_friends" x="{HUB_LIST_X}" y="{top}" platform="pointer"/>',
                     f'<child widget="{base}/friends_count" platform="pointer"/>',
                     f'<child widget="{base}/touch/section_friends" x="{BROWSER_LIST_X}" y="{top}" '
                     'platform="touch"/>',
                     f'<child widget="{base}/touch/friends_count" platform="touch"/>',
                     f'<child widget="{base}/friends_panel" platform="pointer"/>',
                     f'<child widget="{base}/friends_list" platform="pointer"/>',
                     f'<child widget="{base}/touch/friends_panel" platform="touch"/>',
                     f'<child widget="{base}/touch/friends_list" platform="touch"/>'])
    lines += _section(f"{base}/section_friends", "FRIENDS", item_w, items_wide)
    lines += _part_text(f"{base}/friends_count", [("left", HUB_LIST_X), ("top", top + 2), ("width", item_w - 4),
                                                 ("height", 16), ("font", "ui\\small_ui"), ("color", PART_DIM),
                                                 ("align", "right"), ("wide", items_wide)])
    rows = [f'<child widget="{base}/fr_row_{row}" x="{HUB_LIST_X}" y="{top + PART_SECTION_HEIGHT + 2 + step * row}"/>'
            for row in range(FRIENDS_ROWS)]
    lines += _widget(f"{base}/friends_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                              ("flags", "pass_unhandled_to_focused_child up_down_tabs_items")],
                     ['<data input="port friends update"/>', *rows,
                      f'<child widget="{base}/friends_prompts" y="414"/>'])
    # (a row: its name, filled in, and at its end where it is: green for a
    # friend online or a request, blue otherwise)
    for row in range(FRIENDS_ROWS):
        lines += _widget(f"{base}/fr_row_{row}", [("type", "text"), ("width", item_w), ("height", item_h),
                                                  ("wide", items_wide), ("bitmap", part_highlight(item_w, item_h)),
                                                  ("font", "ui\\large_ui"), ("color", SETTINGS_BLUE), ("text_x", 10),
                                                  ("text_y", caps_text_y(item_h, large=True))],
                         ['<on event="a" run="port friends button"/>',
                          '<on event="start" run="port friends button"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>',
                          f'<child widget="{base}/fr_note_{row}"/>', f'<child widget="{base}/fr_live_{row}"/>'])
        for note, color in ((f"fr_note_{row}", "#FF7FB2FF"), (f"fr_live_{row}", "#FF5ED38C")):
            lines += _widget(f"{base}/{note}", [("type", "text"), ("width", item_w - 16), ("height", item_h),
                                                ("wide", wide(0, HUB_WIDE_ITEMS)), ("font", "ui\\small_ui"),
                                                ("color", color), ("align", "right"), ("text_y", caps_text_y(item_h)),
                                                ("text_flags", "no_focus_test")], [])
    lines += _friends_panel(base, HUB_PANEL, HUB_WIDE_PANEL, base)
    lines += _prompts(base, "friends_prompts", FRIENDS_PROMPTS)
    lines += _friends_add()
    return lines


def _friends_add() -> list:
    """the Friends screen's ADD BY CODE: a friend's code typed (a code on the
    clipboard first, if there is one), SEND REQUEST sends it a friend request
    if it is a code (its check character right); else its help says so"""
    base = f"{MT}/friends/add"
    spec = {"screen": "add_screen", "spacing": 28, "help_top": 120,
            "header": ("header_add_friend", f"{MT}/header_multiplayer")}
    extra = _value_row(base, "code", 0, "port friends code edit")
    extra += _button(f"{base}/button_defaults", 3, [])
    extra += _widget(f"{base}/button_ok", [("type", "text"), ("width", 128), ("height", 24),
                                           ("bitmap", "bitmaps/text_button_background"), ("text", "SEND REQUEST"),
                                           ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"), ("align", "center"),
                                           ("text_y", 2)],
                     ['<on event="a" run="port friends code send"/>', '<on event="start" run="port friends code send"/>',
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    extra += _strings(f"{base}/labels", ["FRIEND CODE:"])
    # (by its state: friends_menu.inc's friends_add_update)
    extra += _strings(f"{base}/help_strings", [
        "",
        "Type your friend's code (like K7QM-2XPA-9DTR), then\\npress Enter to send them a friend request.",
        "That code has a typo: check it and try again.",
        "That is not a friend code: it has 12 letters and digits.",
        "That is your own code. Send it to your friends.",
        "Already your friend, or a request is waiting.",
        "Too many friends or requests. Remove some first.",
        "Make a player profile first (Settings).",
    ])
    lines = _screen(base, spec, [(f"{base}/op_code", None)], ["port friends code update"],
                    ['<on event="created" run="port friends code init"/>'], extra)
    lines = [line.replace(f'<child widget="{base}/button_defaults" y="1"/>', "") for line in lines]
    lines = [line.replace('<on event="b" back="true"/>', '<on event="b" run="port friends code back"/>')
             .replace('<on event="back" back="true"/>', '<on event="back" run="port friends code back"/>')
             for line in lines]
    return lines


# ---------- Host Controls (port/linux/game/host_controls_menu.inc,
# network_host_controls.c): the pause menu's HOST CONTROLS, the host's of a
# network game alone (menu_tags.c's pause_patch), laid out as the server
# browser is (its rows, columns, panel and button: the menus' shared parts)
HOST_CONTROLS = "main_menu/host_controls"
# (BOTS last: host_controls_menu.inc hides it in co-op, leaving no gap)
HOST_TABS = [("tab_players", "PLAYERS"), ("tab_game", "GAME"), ("tab_maps", "MAPS"), ("tab_playlist", "PLAYLIST"),
             ("tab_bans", "BANS"), ("tab_bots", "BOTS")]
# the rows (the browser's), and each column's place and width in a row, with
# its move and growth on a wide screen (the list BROWSER_WIDE_LIST wider): a
# player's name, team, score, ping and tag (a pill: HOST, BOT, OPENH1,
# OPENCE), or Game's and Bans' label and value (at the row's right)
HOST_ROWS = BROWSER_ROWS
HOST_COLUMNS = {
    "label": (6, 150, 0, 84), "team": (160, 66, 84, 20), "score": (230, 50, 104, 20), "ping": (284, 44, 124, 20),
    "tag": (336, BROWSER_PILL, BROWSER_WIDE_LIST, 0), "value": (190, 208, 0, BROWSER_WIDE_LIST),
}
# the panel's buttons (a player's Kick, Ban, Move and Mute; a ban's Unban),
# the browser's JOIN GAME's size, a step apart up from the panel's foot
HOST_ACTIONS, HOST_ACTION_STEP = 4, 28
HOST_PROMPTS = [
    ("prompt_back", "%b-button BACK", 516, 96, '<on event="a" run="mouse emit back event"/>'),
]
TITLES[f"{HOST_CONTROLS}/header_host_controls"] = "HOST CONTROLS"
TITLES[f"{DOUBLES}/header_doubles"] = "PRO 2V2"


def _host_controls() -> list:
    """Host Controls (port/linux/game/host_controls_menu.inc), in the server
    browser's look: its tabs (PLAYERS, GAME, MAPS, PLAYLIST, BANS, BOTS: LB
    and RB, Q and E, or a click), the counts of the game's players and its kind, the column titles
    over the rows (each tab's own: menu_functions.c fills them), the rows
    (the players, the game's settings, the bans), the row chosen's details in
    the panel beside them with its buttons, words in the rows' place while
    there are none, and the footer's BACK. A or a click on a row chooses it
    (a player's or a ban's: the focus to its buttons; a game's row: it
    changes, or for End game and Restart round asks again), left and right
    step a game's row's value"""
    base = HOST_CONTROLS
    list_name = f"{base}/host_list"
    panel_left, panel_top, panel_width, panel_height = BROWSER_PANEL
    inner_left, inner_width = panel_left + 12, panel_width - 24
    panel_moved, panel_grown = BROWSER_WIDE_PANEL
    list_wide = wide(-WIDE_HALF, BROWSER_WIDE_LIST)
    lines = _widget(f"{base}/host_controls_screen",
                    [("width", 640), ("height", 480), ("flags", "pass_unhandled_to_focused_child"),
                     ("bitmap", "bitmaps/gradient")],
                    ['<on event="b" run="port host back" back="true"/>',
                     '<on event="back" run="port host back" back="true"/>',
                     '<on event="white" run="port host tab previous"/>',
                     '<on event="black" run="port host tab next"/>',
                     f'<child widget="{base}/header_host_controls"/>',
                     f'<child widget="{base}/host_counts"/>',
                     f'<child widget="{SETTINGS}/tab_prompt_previous" x="{WIDE_MARGIN}" y="{SETTINGS_TABS_TOP}" '
                     'platform="pointer"/>',
                     f'<child widget="{SETTINGS}/tab_prompt_next" '
                     f'x="{SETTINGS_TABS_X + (len(HOST_TABS) - 1) * SETTINGS_TAB_STEP + SETTINGS_TAB_LAID + 4}" '
                     f'y="{SETTINGS_TABS_TOP}" platform="pointer"/>',
                     *(f'<child widget="{base}/header_{column}" platform="pointer"/>' for column in HOST_COLUMNS
                       if column != "tag"),
                     f'<child widget="{base}/host_columns_line" platform="pointer"/>',
                     f'<child widget="{base}/host_empty" platform="pointer"/>',
                     f'<child widget="{list_name}" platform="pointer"/>',
                     *_touch_host_controls()[0]])
    lines += _widget(f"{base}/header_host_controls", [("controller", 1), ("left", 35), ("top", 11), ("width", 363),
                                                      ("height", 59), ("bitmap", f"{base}/header_host_controls"),
                                                      ("wide", WIDE_LEFT)], [])
    # (wide enough for "12 PLAYERS   120 TICK   LOBBY" past the title's art, which ends at 398)
    lines += _part_text(f"{base}/host_counts", [("left", 404), ("top", 46), ("width", 208), ("height", 18),
                                               ("font", "ui\\small_ui"), ("color", PART_DIM), ("align", "right"),
                                               ("wide", WIDE_RIGHT)])
    # (the column titles, each tab's: menu_functions.c's host_controls_headers)
    for column, (x, width, moved, grown) in HOST_COLUMNS.items():
        if column == "tag":
            continue
        lines += _part_text(f"{base}/header_{column}",
                            [("left", BROWSER_LIST_X + x), ("top", BROWSER_HEADERS_TOP), ("width", width),
                             ("height", 16), ("font", "ui\\small_ui"), ("color", PART_DIM),
                             ("align", "right" if column in ("score", "ping", "value") else None),
                             ("wide", wide(-WIDE_HALF + moved, grown))])
    lines += _widget(f"{base}/host_columns_line", [("controller", 1), ("left", BROWSER_LIST_X),
                                                   ("top", BROWSER_HEADERS_TOP + 14), ("width", BROWSER_LIST_WIDTH),
                                                   ("height", 4), ("bitmap", part_line(BROWSER_LIST_WIDTH)),
                                                   ("wide", list_wide)], [])
    lines += _part_text(f"{base}/host_empty", [("left", BROWSER_LIST_X + 24), ("top", 200),
                                              ("width", BROWSER_LIST_WIDTH - 48), ("height", 80),
                                              ("font", "ui\\large_ui"), ("color", SETTINGS_BLUE),
                                              ("align", "center"), ("wide", list_wide)])
    # (the list: the tabs, the rows, the panel's buttons, the footer; the
    # panel is its description)
    rows = [f'<child widget="{base}/host_item_{row}" x="{BROWSER_LIST_X}" '
            f'y="{BROWSER_ROWS_TOP + BROWSER_ROW_STEP * (row - 1)}"/>' for row in range(1, HOST_ROWS + 1)]
    actions_top = panel_top + panel_height - 10 - BROWSER_JOIN[1] - (HOST_ACTIONS - 1) * HOST_ACTION_STEP
    actions = [f'<child widget="{base}/host_action_{index}" x="{inner_left}" '
               f'y="{actions_top + index * HOST_ACTION_STEP}"/>' for index in range(HOST_ACTIONS)]
    lines += _widget(list_name, [("type", "column_list"), ("width", 640), ("height", 480),
                                 ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                                 ("description", f"{base}/host_panel")],
                     ['<data input="port host update"/>', '<on event="created" run="port host init"/>',
                      f'<child widget="{base}/host_tabs" y="{SETTINGS_TABS_TOP}"/>', *rows, *actions,
                      f'<child widget="{base}/host_prompts" y="414"/>'])
    lines += _tab_strip(base, "host_tabs", HOST_TABS, ['<on event="a" run="port host tab"/>',
                                                       '<on event="start" run="port host tab"/>'])
    for row in range(1, HOST_ROWS + 1):
        lines += _widget(f"{base}/host_item_{row}",
                         [("width", BROWSER_LIST_WIDTH), ("height", BROWSER_ROW_HEIGHT),
                          ("bitmap", part_row(BROWSER_LIST_WIDTH, BROWSER_ROW_HEIGHT)), ("wide", list_wide)],
                         ['<on event="a" run="port host row"/>', '<on event="start" run="port host row"/>',
                          '<on event="left" run="port host left"/>', '<on event="right" run="port host right"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>',
                          *(f'<child widget="{base}/host_item_{column}" x="{x}"' + (' y="1"/>' if column == "tag" else "/>")
                            for column, (x, *_) in HOST_COLUMNS.items())])
    for column, (x, width, moved, grown) in HOST_COLUMNS.items():
        if column == "tag":
            lines += _widget(f"{base}/host_item_tag", [("type", "text"), ("width", width),
                                                       ("height", PART_PILL_HEIGHT), ("bitmap", part_pill(width)),
                                                       ("text_y", PILL_TEXT_Y),
                                                       ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"),
                                                       ("align", "center"), ("text_flags", "no_focus_test"),
                                                       ("wide", wide(moved, grown))], [])
            continue
        lines += _widget(f"{base}/host_item_{column}",
                         [("type", "text"), ("width", width), ("height", BROWSER_ROW_HEIGHT), ("font", "ui\\small_ui"),
                          ("color", "#FFFFFFFF" if column == "label" else "#FFC9DCF7"),
                          ("align", "right" if column in ("score", "ping", "value") else None),
                           ("text_y", caps_text_y(BROWSER_ROW_HEIGHT)),
                          ("text_flags", None if column == "label" else "no_focus_test"),
                          ("wide", wide(moved, grown))], [])
    # (the panel: the row chosen's name, what it is, and what its buttons
    # do or what was done: menu_functions.c's host_controls_panel)
    children = [("panel_title", 12, 48, "ui\\large_ui", "#FFFFFFFF"),
                ("panel_where", 60, 44, "ui\\small_ui", SETTINGS_BLUE),
                ("panel_status", 106, 160, "ui\\small_ui", "#FFFFFFFF")]
    panel_children = []
    for name, y, height, font, color in children:
        panel_children.append(f'<child widget="{base}/{name}" x="{inner_left}" y="{panel_top + y}"/>')
        lines += _part_text(f"{base}/{name}", [("width", inner_width), ("height", height), ("font", font),
                                               ("color", color), ("wide", wide(0, panel_grown))])
    lines += _widget(f"{base}/host_panel", [("controller", 1), ("left", panel_left), ("top", panel_top),
                                            ("width", panel_width), ("height", panel_height),
                                            ("bitmap", part_panel(panel_width, panel_height)),
                                            ("wide", wide(*BROWSER_WIDE_PANEL))], panel_children)
    join_w, join_h = BROWSER_JOIN
    for index in range(HOST_ACTIONS):
        lines += _widget(f"{base}/host_action_{index}", [("type", "text"), ("width", join_w), ("height", join_h),
                                                         ("bitmap", part_button(join_w, join_h)),
                                                         ("wide", wide(panel_moved, panel_grown)),
                                                         ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"),
                                                         ("text_x", 12), ("text_y", caps_text_y(join_h))],
                         ['<on event="a" run="port host action"/>', '<on event="start" run="port host action"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>'])
    lines += _prompts(base, "host_prompts", HOST_PROMPTS)
    return lines


# ---------- the touchscreen's layouts of the redesigned multiplayer screens
# (the menus' "touch" platform: the Android and iOS apps, debug.touch_menus):
# the server browser and Multiplayer, the lobby, Host Controls and the Party
# screen, each in the same look as the computer's (the menus' shared parts),
# by the same widgets' names (menu_functions.c finds them by their names'
# last part: each screen's own are in a "touch" folder beside its own), laid
# out for a finger: every tap target TOUCH_TAP tall, the tabs a row of chips,
# the footer's key prompts buttons (their words alone: a tap names no key),
# the details panel beside the list as on the computer, and the wide layout
# the computer's (to 16:9's, centred on a wider phone). A tap on a row of a
# list with a panel chooses it and shows it there, a second tap uses it
# (ui_widget.c's ui_mouse_tap_chooses_first): TOUCH_HINT says so

# the least height of a tap target: 44 points on a phone 1080 pixels tall at
# 420 dots an inch (its 480 lines 411 points: 0.86 points a unit), more on any
# taller or less dense display (tools/harness/tests/test_touch_screens.py's
# TOUCH_DISPLAYS)
TOUCH_TAP = 52
# the space between two targets, and the rows' step
TOUCH_GAP = 4
TOUCH_STEP = TOUCH_TAP + TOUCH_GAP
# the chips' row (under the title), the rows under it, the footer's buttons
TOUCH_CHIPS_TOP = 76
TOUCH_ROWS_TOP = TOUCH_CHIPS_TOP + TOUCH_TAP + 6
TOUCH_FOOTER_TOP = 414
# the footer's band (bitmaps/gradient's line across the screens): rows and
# panels end over it, the footer's buttons are under it
TOUCH_FOOTER_BAND = 410
TOUCH_HINT = "Tap to choose, tap again to open."
# the browser's and Host Controls' list (its rows TOUCH_LIST_WIDTH wide,
# BROWSER_WIDE_LIST wider on a wide screen) and the panel beside it
TOUCH_LIST_WIDTH = 364
TOUCH_PANEL_X = BROWSER_LIST_X + TOUCH_LIST_WIDTH + 8
TOUCH_PANEL_WIDTH = 640 - BROWSER_LIST_X - TOUCH_PANEL_X
TOUCH_BROWSER_ROWS = 5
TOUCH_BROWSER_PANEL = (TOUCH_PANEL_X, TOUCH_ROWS_TOP, TOUCH_PANEL_WIDTH,
                       TOUCH_ROWS_TOP + (TOUCH_BROWSER_ROWS - 1) * TOUCH_STEP + TOUCH_TAP - TOUCH_ROWS_TOP)
# a browser row's parts: (x, y, width, wide move, wide growth) in the row; its
# name and players on its first line, its map, mode and ping under them
TOUCH_BROWSER_CELLS = {
    "server_name": (32, 7, 220, 0, BROWSER_WIDE_LIST), "players": (272, 7, 80, BROWSER_WIDE_LIST, 0),
    "map": (32, 30, 120, 0, BROWSER_WIDE_LIST // 2),
    "type": (158, 30, 100, BROWSER_WIDE_LIST // 2, BROWSER_WIDE_LIST // 2),
    "ping": (272, 30, 80, BROWSER_WIDE_LIST, 0),
}
# the footer's buttons: (widget, words, x, width, its function); SORT's words
# are the game's (the sort: menu_functions.c's browser_header_show)
TOUCH_BROWSER_PROMPTS = [
    ("prompt_favorite", "FAVORITE", 28, 136, '<on event="a" run="port browser favorite"/>'),
    ("prompt_refresh", "REFRESH", 170, 136, '<on event="a" run="port browser refresh"/>'),
    ("prompt_paste", "PASTE LINK", 170, 136, '<on event="a" run="port browser refresh"/>'),
    ("prompt_sort", None, 312, 136, '<on event="a" run="port browser sort"/>'),
    ("prompt_back", "BACK", 502, 110, '<on event="a" run="mouse emit back event"/>'),
]
# the browser's search, which has no column titles to be in: one field at
# the top, beside the title (SERVER BROWSER's ends at 369) and over the tabs,
# above a phone's keyboard, for a word of the server's name or of its map
# (menu_functions.c's "any" search), as a phone's search finds them; its X
# beside it. (x, y, width) of the field and its X together, at 4:3; a wide
# screen's wider to its left by TOUCH_SEARCH_GROWN (to the title's end), its
# right edge at the screen's. The counts (the computer's beside the title,
# where the search is) are over the title's left
TOUCH_SEARCHED = "any"
TOUCH_SEARCH = (380, 18, 232)
TOUCH_SEARCH_GROWN = 2 * WIDE_HALF - 4
TOUCH_SEARCH_WORDS = "SEARCH"
TOUCH_COUNTS = (66, 4, 300)
TOUCH_SEARCH_ICON = f"{MT}/join_game/touch/search_icon"
TOUCH_SEARCH_CLEAR = f"{MT}/join_game/touch/search_clear"
# (the icons' size, and their place in the field and in the X)
TOUCH_ICON = 20
# (the list's CLEAR SEARCH under the words for no games, while the search
# hides every game: menu_functions.c's browser_clear_show; its width)
TOUCH_CLEAR_WIDTH = 200
TOUCH_CLEAR_TOP = 316
# Multiplayer's tiles: two columns TOUCH_HUB_WIDTH wide in all (HUB_WIDE_ITEMS
# wider, between them, on a wide screen) under PLAY ONLINE's and HOST's
# titles, each its name over what is live for it (its note), their words
# short enough for a tile; the panel beside them (_hub_panel's, narrower)
TOUCH_HUB_WIDTH = 368
TOUCH_TILE = ((TOUCH_HUB_WIDTH - TOUCH_GAP) // 2, TOUCH_TAP)
TOUCH_HUB_PANEL = (HUB_LIST_X + TOUCH_HUB_WIDTH + 8, HUB_PANEL[1],
                   640 - HUB_LIST_X - (HUB_LIST_X + TOUCH_HUB_WIDTH + 8), HUB_PANEL[3])
TOUCH_TILES = [
    ("section_online", "PLAY ONLINE", [("hub_join_internet", "BROWSE GAMES", "browser_note"),
                                       ("hub_join_lan_item", "LOCAL GAMES", "item_note"),
                                       ("hub_join_direct", "JOIN BY LINK", "invite_note"),
                                       ("hub_party", "PARTY", "party_note"),
                                       ("hub_friends", "FRIENDS", "friends_note")]),
    ("section_host", "HOST", [("hub_create", "CREATE GAME ›", None), ("hub_coop", "CO-OP ›", None),
                              ("hub_gametypes", "GAMETYPES", None)]),
]
# (the hint's place, width: beside the title, over the panel)
TOUCH_HUB_HINT = (330, 46, 640 - 28 - 330)
TOUCH_HUB_PROMPTS = [
    ("prompt_refresh", "REFRESH", 28, 136, '<on event="a" run="port multiplayer refresh"/>'),
    ("prompt_back", "BACK", 502, 110, '<on event="a" run="mouse emit back event"/>'),
]
# the lobby's footer: the computer's prompts and its panel's GAME SETTINGS and
# START GAME (whose words are the game's: the countdown), a row of buttons
# under the players and the panel; the panel's bots' rows TOUCH_TAP tall
TOUCH_LOBBY_PROMPTS = [
    ("prompt_team", "CHANGE TEAM", 28, 120, '<on event="a" run="port lobby team toggle"/>'),
    ("prompt_invite", "INVITE", 154, 66, '<on event="a" run="port lobby invite"/>'),
    ("prompt_add", "ADD PLAYER", 226, 106, '<on event="a" run="port lobby add player"/>'),
    ("board_settings", "SETTINGS", 338, 84, '<on event="a" run="port lobby settings"/>'),
    ("board_start", None, 428, 118, '<on event="a" run="port lobby start"/>'),
    ("prompt_leave", "LEAVE", 552, 60, '<on event="a" run="mouse emit back event"/>'),
]
TOUCH_LOBBY_PANEL = (LOBBY_PANEL[0], LOBBY_TOP, LOBBY_PANEL[2], 324)
# (BOT SKILL's and BOT TEAMS' tiles, beside each other across the panel: a
# touch button's size)
TOUCH_LOBBY_HALF = 84
# Host Controls': the chips over the list alone, the column titles under
# them, its rows (TOUCH_HOST_ROWS, TOUCH_HOST_STEP apart to end over the
# footer's band), each a player's name with its tag under it and its team,
# score and ping at its right (or a setting's or a ban's words and value);
# the panel beside them from the chips' top to the band, its four buttons
# stacked up from its foot under its words; BACK in the footer
TOUCH_HOST_ROWS = 5
TOUCH_HOST_STEP = TOUCH_TAP + 2
TOUCH_HOST_HEADERS_TOP = TOUCH_CHIPS_TOP + TOUCH_TAP
TOUCH_HOST_ROWS_TOP = TOUCH_FOOTER_BAND - (TOUCH_HOST_ROWS - 1) * TOUCH_HOST_STEP - TOUCH_TAP
TOUCH_HOST_PANEL = (TOUCH_PANEL_X, TOUCH_CHIPS_TOP, TOUCH_PANEL_WIDTH, TOUCH_FOOTER_BAND - TOUCH_CHIPS_TOP)
# (x, y, width, height, wide move, wide growth) in a row; the column titles over
# the team, score, ping and value
TOUCH_HOST_CELLS = {
    "label": (12, 9, 164, 20, 0, 84), "team": (180, 16, 48, 20, 84, 20), "score": (230, 16, 50, 20, 104, 20),
    "ping": (284, 16, 66, 20, 124, 20), "tag": (12, 31, BROWSER_PILL, PART_PILL_HEIGHT, 0, 0),
    "value": (180, 16, 170, 20, 84, BROWSER_WIDE_LIST - 84),
}
TOUCH_HOST_BACK = (502, 110)
# the Friends screen's (_touch_friends): its rows under FRIENDS's title
# (each TOUCH_TAP tall, to end over the footer's band), and its panel beside
# them, as Host Controls' is
TOUCH_FRIENDS_ROWS = 5
TOUCH_FRIENDS_TOP = HUB_PANEL[1] + PART_SECTION_HEIGHT + 4
TOUCH_FRIENDS_PANEL = TOUCH_HOST_PANEL
TOUCH_PARTY_PROMPTS = [
    ("prompt_make", "MAKE PARTY", 28, 140, '<on event="a" run="port party button"/>'),
    ("prompt_copy", "COPY LINK", 28, 140, '<on event="a" run="port party button"/>'),
    ("prompt_paste", "PASTE LINK", 172, 140, '<on event="a" run="port party button"/>'),
    ("prompt_follow", "JOIN LEADER", 172, 140, '<on event="a" run="port party button"/>'),
    ("prompt_end", "END PARTY", 172, 140, '<on event="a" run="port party button"/>'),
    ("prompt_leave", "LEAVE PARTY", 316, 140, '<on event="a" run="port party button"/>'),
    ("prompt_back", "BACK", 502, 110, '<on event="a" run="port party button"/>'),
]


def touch_chip(width: int, height: int) -> str:
    """a tab as a chip: an outline, filled while it has the focus, the
    current one filled brighter (menu_tabs_show's four frames)"""
    return f"{PARTS}/chip_{width}x{height}"


def touch_row(width: int, height: int) -> str:
    """a row of a list whose functions choose its frame, for a finger: faintly
    filled (a target), focused, and chosen"""
    return f"{PARTS}/touch_row_{width}x{height}"


def touch_tile(width: int, height: int) -> str:
    """a tile of a list (Multiplayer's items): faintly filled, and focused
    (two frames, which the engine shows by the focus)"""
    return f"{PARTS}/tile_{width}x{height}"


def touch_button(width: int, height: int) -> str:
    """a footer's button: outlined, and filled while it has the focus"""
    return f"{PARTS}/touch_button_{width}x{height}"


def touch_field(width: int, height: int) -> str:
    """a field typed into (the browser's search): outlined, and brighter
    while it has the focus or is typed into (menu_functions.c chooses)"""
    return f"{PARTS}/touch_field_{width}x{height}"


def touch_search_places() -> list:
    """the browser's search's parts: (name, x, width) of the bar saying what
    it finds (op_search_any), the field typed into in its place and its X"""
    x, _, width = TOUCH_SEARCH
    field_width = width - TOUCH_TAP - TOUCH_GAP
    return [(f"op_search_{TOUCH_SEARCHED}", x, field_width), (f"op_search_field_{TOUCH_SEARCHED}", x, field_width),
            (f"op_search_clear_{TOUCH_SEARCHED}", x + field_width + TOUCH_GAP, TOUCH_TAP)]


def touch_sizes() -> dict:
    """each touch part's sizes, as the layouts use them"""
    panel_inner = TOUCH_PANEL_WIDTH - 24
    buttons = {(width, TOUCH_TAP) for prompts in (TOUCH_BROWSER_PROMPTS, TOUCH_HUB_PROMPTS, TOUCH_LOBBY_PROMPTS,
                                                  TOUCH_PARTY_PROMPTS, TOUCH_FRIENDS_PROMPTS)
               for *_, width, _ in prompts}
    buttons |= {(panel_inner, TOUCH_TAP), (TOUCH_HOST_BACK[1], TOUCH_TAP), (TOUCH_TAP, TOUCH_TAP),
                (TOUCH_CLEAR_WIDTH, TOUCH_TAP)}
    return {
        "chip": sorted({(TOUCH_CHIP_WIDTHS[count], TOUCH_TAP) for count in TOUCH_CHIP_WIDTHS} |
                       {(width, TOUCH_TAP) for width in TOUCH_HOST_CHIP_WIDTHS}),
        "row": [(TOUCH_LIST_WIDTH, TOUCH_TAP)],
        "tile": sorted({TOUCH_TILE, (TOUCH_HUB_WIDTH, TOUCH_TAP), (TOUCH_LOBBY_PANEL[2] - 28, TOUCH_TAP)}),
        "button": sorted(buttons),
        "panel": sorted({TOUCH_BROWSER_PANEL[2:], TOUCH_HOST_PANEL[2:], TOUCH_LOBBY_PANEL[2:],
                         TOUCH_HUB_PANEL[2:]}),
        "section": [TOUCH_HUB_WIDTH],
        "field": [(touch_search_places()[1][2], TOUCH_TAP)],
    }


def touch_pictures() -> list:
    """(bitmap name, [(SVG, width, height)] for its frames) of the touch
    layouts' parts, in the shared parts' look"""
    def framed(width, height, fill, opacity, stroke, radius=8, stroke_width=2):
        return (_svg(width, height, [_rounded(width, height, stroke_width / 2, radius, fill, opacity, stroke,
                                              stroke_width)]), width, height)

    sizes = touch_sizes()
    pictures = []
    for width, height in sizes["chip"]:
        radius = height / 2 - 4
        pictures.append((touch_chip(width, height), [
            framed(width, height, "#000e23", 0.6, "#1f5fb0", radius),
            framed(width, height, "#002244", 0.9, "#2299ff", radius),
            framed(width, height, "#0d3a7a", 0.9, "#5aa9ff", radius),
            framed(width, height, "#1e5fd1", 1.0, "#b8dbff", radius)]))
    for width, height in sizes["row"]:
        pictures.append((touch_row(width, height), [
            framed(width, height, "#081a40", 0.55, "none", 8, 0),
            framed(width, height, "#002244", 0.9, "#2299ff"),
            framed(width, height, "#0d3a7a", 0.9, "#8cc8ff")]))
    for width, height in sizes["tile"]:
        pictures.append((touch_tile(width, height), [
            framed(width, height, "#081a40", 0.75, "#1f4f9a"),
            framed(width, height, "#0d3a7a", 0.95, "#8cc8ff")]))
    for width, height in sizes["button"]:
        pictures.append((touch_button(width, height), [
            framed(width, height, "#0a2a5a", 0.8, "#2f7fff"),
            framed(width, height, "#1e5fd1", 1.0, "#b8dbff")]))
    # (three frames, which the engine leaves to the game, whose functions
    # light it while the list's focus is on it or it is typed into: a column
    # list's item of two frames is lit while it is the list's own focus)
    for width, height in sizes["field"]:
        lit = framed(width, height, "#0d3a7a", 0.95, "#b8dbff")
        pictures.append((touch_field(width, height), [framed(width, height, "#000e23", 0.9, "#2f7fff"), lit, lit]))
    # (the search's magnifying glass and X: Lucide's, port/assets/icons/lucide)
    pictures.append((TOUCH_SEARCH_ICON, browser_search_frames(LUCIDE, "search", TOUCH_ICON, ("#2896FF",))))
    pictures.append((TOUCH_SEARCH_CLEAR, browser_search_frames(LUCIDE, "x", TOUCH_ICON, ("#FFFFFF",))))
    # (Multiplayer's sections' titles, as wide as its tiles)
    for width in sizes["section"]:
        pictures.append((part_section(width), [(_svg(width, PART_SECTION_HEIGHT, [
            f'  <rect x="0" y="{PART_SECTION_HEIGHT - 1.5:g}" width="{width}" height="1" fill="#2995ff" '
            'fill-opacity="0.45"/>']), width, PART_SECTION_HEIGHT)]))
    # (the details panels, the shared parts' panel at the touch layouts' sizes)
    for width, height in sizes["panel"]:
        pictures.append((part_panel(width, height), [framed(width, height, "#000e23", 0.88, "#2995ff", 9.5)]))
    return pictures


# the chips' widths for a strip of so many (the browser's five), TOUCH_GAP + 2
# apart; Host Controls' six over its list alone, each as wide as its words
# need (PLAYERS, GAME, MAPS, NEXT, BANS, BOTS: TOUCH_LIST_WIDTH in all)
TOUCH_CHIP_WIDTHS = {6: 92, 5: 112}
TOUCH_HOST_CHIP_WIDTHS = [74, 52, 52, 52, 52, 52]


def _touch_chips(base: str, strip: str, tabs: list, handlers: list, span: int, width: int = None) -> list:
    """a strip of tabs as chips (a column list whose name ends "_tabs", as
    menu_tabs_show knows it): each its words, TOUCH_TAP tall, spread over
    span of the 640's width and each its part wider on a wide screen; a tap
    runs the handlers (width: each chip's, or a list of them, one a chip)"""
    width = width or TOUCH_CHIP_WIDTHS[len(tabs)]
    widths = width if isinstance(width, list) else [width] * len(tabs)
    lefts = [BROWSER_LIST_X + sum(widths[:index]) + index * (TOUCH_GAP + 2) for index in range(len(tabs))]
    grown = span * WIDE_EXTRA // 584 // len(tabs)
    lines = _widget(f"{base}/{strip}", [("type", "column_list"), ("width", 640), ("height", TOUCH_TAP),
                                       ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                    [f'<child widget="{base}/{name}" x="{lefts[index]}"/>'
                     for index, (name, _) in enumerate(tabs)])
    for index, (name, words) in enumerate(tabs):
        width = widths[index]
        lines += _widget(f"{base}/{name}", [("type", "text"), ("controller", 1), ("width", width),
                                           ("height", TOUCH_TAP), ("wide", wide(-WIDE_HALF + index * grown, grown)),
                                           ("bitmap", touch_chip(width, TOUCH_TAP)), ("text", words),
                                           ("font", "ui\\small_ui"), ("color", SETTINGS_BLUE), ("align", "center"),
                                           ("text_y", 19)],
                         handlers + ['<on event="left_mouse" run="mouse emit accept event"/>'])
    return lines


def _touch_prompts(base: str, bar: str, prompts: list, defined: tuple = (), start: str = None) -> list:
    """a footer of buttons, TOUCH_TAP tall: each its words (None: the
    game's), its function run by a tap (or A, with a controller; Start runs
    start if given, else the same); those left of the middle keep to a wide
    screen's left edge, the others to its right (those another footer has,
    by their names in defined, its)"""
    lines = _widget(f"{base}/{bar}", [("type", "column_list"), ("width", 640), ("height", TOUCH_TAP),
                                     ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                    [f'<child widget="{base}/{name}" x="{x}"/>' for name, _, x, _, _ in prompts])
    for name, words, x, width, handler in (prompt for prompt in prompts if prompt[0] not in defined):
        lines += _widget(f"{base}/{name}", [("type", "text"), ("width", width), ("height", TOUCH_TAP),
                                           ("wide", prompt_wide(x, width)),
                                           ("bitmap", touch_button(width, TOUCH_TAP)), ("text", words),
                                           ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"), ("align", "center"),
                                           ("text_y", 19)],
                         [handler, start or handler.replace('event="a"', 'event="start"'),
                          '<on event="left_mouse" run="mouse emit accept event"/>'])
    return lines


def _touch_hint(name: str, y: int) -> list:
    return _widget(name, [("type", "text"), ("controller", 1), ("left", BROWSER_LIST_X), ("top", y),
                          ("width", 300), ("height", 18), ("text", TOUCH_HINT), ("font", "ui\\small_ui"),
                          ("color", PART_DIM), ("wide", WIDE_LEFT), ("text_flags", "no_focus_test")], [])


def _touch_browser() -> tuple:
    """the server browser on a touchscreen (_browser's widgets by the same
    names, its own in join_game/touch): its tabs a row of chips, TOUCH_BROWSER_ROWS
    rows each a game's name and players over its map, mode and ping (the
    columns' titles left out: SORT says the sort), the panel beside them
    with JOIN GAME, and the footer's buttons; the search, a field at the
    top's right for the server's name or its map (touch_search_places),
    the counts over the title, and CLEAR SEARCH under the words for no games
    while it hides every game. Returns the screen's children and the
    widgets"""
    base = f"{MT}/join_game"
    touch = f"{base}/touch"
    left, top, width, height = TOUCH_BROWSER_PANEL
    inner_left, inner_width = left + 12, width - 24
    panel_moved, panel_grown = BROWSER_WIDE_PANEL
    list_wide = wide(-WIDE_HALF, BROWSER_WIDE_LIST)
    _, search_y, _ = TOUCH_SEARCH
    # (the search's move and growth on a wide screen: its right edge at the
    # screen's, TOUCH_SEARCH_GROWN wider)
    search_wide = wide(WIDE_HALF - TOUCH_SEARCH_GROWN, TOUCH_SEARCH_GROWN)
    children = [f'<child widget="{touch}/browser_empty" platform="touch"/>',
                f'<child widget="{touch}/browser_counts" platform="touch"/>',
                f'<child widget="{touch}/join_game_items_list" platform="touch"/>']
    lines = _part_text(f"{touch}/browser_empty", [("left", BROWSER_LIST_X + 24), ("top", 230),
                                                 ("width", TOUCH_LIST_WIDTH - 48), ("height", 80),
                                                 ("font", "ui\\large_ui"), ("color", SETTINGS_BLUE),
                                                 ("align", "center"), ("wide", list_wide)])
    counts_x, counts_y, counts_width = TOUCH_COUNTS
    lines += _part_text(f"{touch}/browser_counts", [("left", counts_x), ("top", counts_y), ("width", counts_width),
                                                   ("height", 16), ("font", "ui\\small_ui"), ("color", PART_DIM),
                                                   ("wide", WIDE_LEFT)])
    rows = [f'<child widget="{touch}/server_item_{row}" x="{BROWSER_LIST_X}" '
            f'y="{TOUCH_ROWS_TOP + TOUCH_STEP * (row - 1)}"/>' for row in range(1, TOUCH_BROWSER_ROWS + 1)]
    join_y = top + height - TOUCH_TAP - 10
    lines += _widget(f"{touch}/join_game_items_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                                      ("flags", "pass_unhandled_to_focused_child "
                                                                "up_down_tabs_children"),
                                                      ("description", f"{touch}/browser_panel")],
                     ['<data input="gamespy screen update"/>',
                      f'<child widget="{touch}/join_game_header" y="{search_y}"/>',
                      f'<child widget="{touch}/browser_tabs" y="{TOUCH_CHIPS_TOP}"/>', *rows,
                      f'<child widget="{touch}/browser_join_bar" y="{join_y}"/>',
                      f'<child widget="{touch}/browser_clear_bar" y="{TOUCH_CLEAR_TOP}"/>',
                      f'<child widget="{touch}/join_game_button_bar" y="{TOUCH_FOOTER_TOP}"/>'])
    # (the search: a tap on its bar, or R3, types into it (the system's
    # keyboard up), the list filtered as each letter is typed; its X clears
    # it: menu_functions.c's browser_search_edit and browser_search_clear)
    search = ['<on event="a" run="port browser search"/>', '<on event="start" run="port browser search"/>',
              '<on event="left_mouse" run="mouse emit accept event"/>']
    clear = [line.replace('"port browser search"', '"port browser search clear"') for line in search]
    places = touch_search_places()
    lines += _widget(f"{touch}/join_game_header", [("type", "column_list"), ("width", 640), ("height", TOUCH_TAP),
                                                  ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                     [f'<child widget="{touch}/{name}" x="{x}"/>' for name, x, _ in places])
    icon_y = (TOUCH_TAP - TOUCH_ICON) // 2
    (bar, _, field_width), (field, _, _), (cross, _, _) = places
    lines += _widget(f"{touch}/{bar}", [("type", "text"), ("width", field_width), ("height", TOUCH_TAP),
                                       ("wide", search_wide), ("bitmap", touch_field(field_width, TOUCH_TAP)),
                                       ("text", TOUCH_SEARCH_WORDS), ("font", "ui\\small_ui"), ("color", PART_DIM),
                                       ("text_x", 2 * icon_y + TOUCH_ICON), ("text_y", 19)],
                     [*search, f'<child widget="{touch}/search_glass" x="{icon_y}" y="{icon_y}"/>'])
    lines += _widget(f"{touch}/{field}", [("type", "text"), ("width", field_width), ("height", TOUCH_TAP),
                                         ("wide", search_wide), ("bitmap", touch_field(field_width, TOUCH_TAP)),
                                         ("font", "ui\\large_ui"), ("color", "#FFFFFFFF"),
                                         ("text_x", 2 * icon_y + TOUCH_ICON), ("text_y", 16),
                                         ("text_flags", "no_focus_test")],
                     [*search, f'<child widget="{touch}/search_glass" x="{icon_y}" y="{icon_y}"/>'])
    lines += _widget(f"{touch}/{cross}", [("width", TOUCH_TAP), ("height", TOUCH_TAP), ("wide", wide(WIDE_HALF)),
                                         ("bitmap", touch_button(TOUCH_TAP, TOUCH_TAP))],
                     [*clear, f'<child widget="{touch}/search_cross" x="{icon_y}" y="{icon_y}"/>'])
    lines += _widget(f"{touch}/search_glass", [("width", TOUCH_ICON), ("height", TOUCH_ICON),
                                               ("bitmap", TOUCH_SEARCH_ICON)], [])
    lines += _widget(f"{touch}/search_cross", [("width", TOUCH_ICON), ("height", TOUCH_ICON),
                                               ("bitmap", TOUCH_SEARCH_CLEAR)], [])
    lines += _widget(f"{touch}/browser_clear_bar", [("type", "column_list"), ("width", 640), ("height", TOUCH_TAP),
                                                    ("flags", "pass_unhandled_to_focused_child")],
                     [f'<child widget="{touch}/button_clear_search" '
                      f'x="{BROWSER_LIST_X + (TOUCH_LIST_WIDTH - TOUCH_CLEAR_WIDTH) // 2}"/>'])
    lines += _widget(f"{touch}/button_clear_search", [("type", "text"), ("width", TOUCH_CLEAR_WIDTH),
                                                      ("height", TOUCH_TAP),
                                                      ("wide", wide(-WIDE_HALF + BROWSER_WIDE_LIST // 2)),
                                                      ("bitmap", touch_button(TOUCH_CLEAR_WIDTH, TOUCH_TAP)),
                                                      ("text", "CLEAR SEARCH"), ("font", "ui\\small_ui"),
                                                      ("color", "#FFFFFFFF"), ("align", "center"), ("text_y", 19)],
                     clear)
    lines += _touch_chips(touch, "browser_tabs", BROWSER_TABS, ['<on event="a" run="port browser tab"/>',
                                                                '<on event="start" run="port browser tab"/>'], 584)
    row_w = TOUCH_LIST_WIDTH
    for row in range(1, TOUCH_BROWSER_ROWS + 1):
        lines += _widget(f"{touch}/server_item_{row}",
                         [("width", row_w), ("height", TOUCH_TAP), ("bitmap", touch_row(row_w, TOUCH_TAP)),
                          ("wide", list_wide)],
                         ['<on event="a" run="gamespy select item"/>', '<on event="start" run="gamespy select item"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>',
                          f'<child widget="{FAVORITE_STAR_WIDGET}" x="10" y="18"/>',
                          *(f'<child widget="{touch}/server_item_{column}" x="{TOUCH_BROWSER_CELLS[column][0]}" '
                            f'y="{TOUCH_BROWSER_CELLS[column][1]}"/>' for column in ("server_name", "map", "type",
                                                                                      "players")),
                          f'<child widget="{touch}/server_item_tick" y="{TOUCH_BROWSER_CELLS["server_name"][1] + 2}"/>',
                          f'<child widget="{touch}/server_item_locked" y="{TOUCH_BROWSER_CELLS["server_name"][1] + 2}"/>',
                          f'<child widget="{touch}/server_item_ping" x="{TOUCH_BROWSER_CELLS["ping"][0]}" '
                          f'y="{TOUCH_BROWSER_CELLS["ping"][1] - 1}"/>',
                          f'<child widget="{touch}/server_item_ping_ms" x="{TOUCH_BROWSER_CELLS["ping"][0]}" '
                          f'y="{TOUCH_BROWSER_CELLS["ping"][1]}"/>',
                          f'<child widget="{touch}/server_item_heading" x="{TOUCH_BROWSER_CELLS["server_name"][0]}" '
                          f'y="{TOUCH_BROWSER_CELLS["server_name"][1]}"/>'])
    lines += _widget(f"{touch}/server_item_heading",
                     [("type", "text"), ("width", row_w - 2 * TOUCH_BROWSER_CELLS["server_name"][0]), ("height", 20),
                      ("font", "ui\\large_ui"), ("color", "#FFFFFFFF"), ("text_flags", "no_focus_test"),
                      ("wide", wide(0, BROWSER_WIDE_LIST))], [])
    for column in ("server_name", "map", "type", "players"):
        _, _, cell_w, moved, grown = TOUCH_BROWSER_CELLS[column]
        large = column in ("server_name", "players")
        lines += _widget(f"{touch}/server_item_{column}",
                         [("type", "text"), ("width", cell_w), ("height", 20 if large else 16),
                          ("font", "ui\\large_ui" if large else "ui\\small_ui"),
                          ("color", "#FFFFFFFF" if column == "server_name" else "#FFC9DCF7"),
                          ("align", "right" if column == "players" else None), ("wide", wide(moved, grown))], [])
    lines += _widget(f"{touch}/server_item_tick", [("type", "text"), ("width", BROWSER_TICK_BADGE),
                                                   ("height", PART_PILL_HEIGHT),
                                                   ("bitmap", part_pill(BROWSER_TICK_BADGE)),
                                                   ("text_y", PILL_TEXT_Y), ("font", "ui\\small_ui"),
                                                   ("color", "#FFFFFFFF"), ("align", "center"),
                                                   ("text_flags", "no_focus_test")], [])
    lines += _widget(f"{touch}/server_item_locked", [("width", 16), ("height", 16),
                                                     ("bitmap", f"{base}/locked_icon")], [])
    _, _, ping_w, ping_moved, _ = TOUCH_BROWSER_CELLS["ping"]
    lines += _widget(f"{touch}/server_item_ping", [("width", BROWSER_PING_BARS), ("height", 16),
                                                   ("bitmap", PING_BARS), ("wide", wide(ping_moved))], [])
    lines += _widget(f"{touch}/server_item_ping_ms", [("type", "text"), ("width", ping_w), ("height", 16),
                                                      ("font", "ui\\small_ui"), ("color", "#FFC9DCF7"),
                                                      ("align", "right"), ("text_flags", "no_focus_test"),
                                                      ("wide", wide(ping_moved))], [])
    # (the panel: _browser's words but its players and ping, which the row
    # has; its status four lines, as menu_functions.c's browser_panel_show
    # wraps it on a touchscreen: the party's room, why it is closed, its
    # password; JOIN GAME at its foot)
    panel_children = []
    for name, y, text_h, font, color, align in (
            ("panel_title", 10, 44, "ui\\large_ui", "#FFFFFFFF", None),
            ("panel_where", 54, 30, "ui\\small_ui", SETTINGS_BLUE, None),
            ("panel_status", 126, 84, "ui\\small_ui", SETTINGS_BLUE, None)):
        text_w = 70 if name.endswith("_label") else inner_width
        panel_children.append(f'<child widget="{touch}/{name}" x="{inner_left}" y="{top + y}"/>')
        lines += _part_text(f"{touch}/{name}", [("width", text_w), ("height", text_h), ("font", font),
                                                ("color", color), ("align", align),
                                                ("wide", wide(0, panel_grown) if text_w == inner_width else None)])
    for name, x, y, pill_w in (("panel_kind", 0, 86, BROWSER_PILL), ("panel_tick", BROWSER_PILL + 4, 86, BROWSER_PILL),
                               ("panel_opence", 0, 106, BROWSER_WIDE_PILL)):
        panel_children.append(f'<child widget="{base}/{name}" x="{inner_left + x}" y="{top + y}"/>')
    lines += _widget(f"{touch}/browser_panel", [("controller", 1), ("left", left), ("top", top), ("width", width),
                                                ("height", height), ("bitmap", part_panel(width, height)),
                                                ("wide", wide(*BROWSER_WIDE_PANEL))], panel_children)
    lines += _widget(f"{touch}/browser_join_bar", [("type", "column_list"), ("width", 640), ("height", TOUCH_TAP),
                                                   ("flags", "pass_unhandled_to_focused_child")],
                     [f'<child widget="{touch}/button_join" x="{inner_left}"/>'])
    lines += _widget(f"{touch}/button_join", [("type", "text"), ("width", inner_width), ("height", TOUCH_TAP),
                                              ("bitmap", touch_button(inner_width, TOUCH_TAP)),
                                              ("wide", wide(panel_moved, panel_grown)), ("text", "JOIN GAME"),
                                              ("font", "ui\\large_ui"), ("color", "#FFFFFFFF"), ("align", "center"),
                                              ("text_y", 16)],
                     ['<on event="a" run="gamespy select button"/>', '<on event="start" run="gamespy select button"/>',
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    lines += _touch_prompts(touch, "join_game_button_bar", TOUCH_BROWSER_PROMPTS)
    return children, lines


def _touch_hub() -> tuple:
    """Multiplayer on a touchscreen (_hub's items, by the same names, in
    hub/touch): PLAY ONLINE's and HOST's items as two columns of tiles, each
    its name over what is live for it, the panel beside them (the
    computer's), REFRESH and BACK under them; CREATE GAME's and CO-OP
    CAMPAIGN's pages their two items as wide tiles"""
    touch = f"{HUB}/touch"
    tile_w, tile_h = TOUCH_TILE
    half = HUB_WIDE_ITEMS // 2
    lines = []
    handlers = {}
    joins = lambda screen: [f'<on event="a" run="mp type set mode" open="{screen}"/>',  # noqa: E731
                            f'<on event="start" run="mp type set mode" open="{screen}"/>']
    creates = ['<on event="a" run="join controller to mp game"/>',
               f'<on event="a" run="mp type set mode" open="{MT}/connected/connected_map_select_wrapper"/>']
    browser = f"{MT}/join_game/join_game_screen"
    handlers.update({
        "hub_join_internet": joins(browser), "hub_join_lan_item": joins(browser), "hub_join_direct": joins(browser),
        "hub_party": [f'<on event="{event}" open="{MT}/party/party_screen"/>' for event in ("a", "start")],
        "hub_friends": [f'<on event="{event}" open="{MT}/friends/friends_screen"/>' for event in ("a", "start")],
        "hub_create": [f'<on event="{event}" open="{HUB}/create_screen"/>' for event in ("a", "start")],
        "hub_coop": [f'<on event="{event}" open="{HUB}/coop_screen"/>' for event in ("a", "start")],
        "hub_gametypes": [f'<on event="{event}" open="main_menu/settings_select/multiplayer_setup/playlist_select/'
                          'gametype_select_screen"/>' for event in ("a", "start")],
        "hub_create_inter": creates, "hub_create_lan_item": creates, "hub_create_offline": creates,
        "hub_online_coop": creates,
        "hub_split_coop": [f'<on event="{event}" run="port coop begin" open="{MT}/coop/player_2_profile_screen"/>'
                           for event in ("a", "start")],
    })

    def tile(name, words, note, width, wide_layout):
        inner = [*handlers[name], '<on event="left_mouse" run="mouse emit accept event"/>']
        if note:
            inner.append(f'<child widget="{touch}/{note}" x="10" y="31"/>')
        return _widget(f"{touch}/{name}", [("type", "text"), ("width", width), ("height", tile_h),
                                           ("wide", wide_layout), ("bitmap", touch_tile(width, tile_h)),
                                           ("text", words), ("font", "ui\\large_ui"), ("color", SETTINGS_BLUE),
                                           ("text_x", 10), ("text_y", 9 if note else 17)], inner)

    # (PLAY ONLINE's three rows and HOST's two, each title just over its
    # tiles, to end over the footer's band; the hint beside the title)
    children, y = [], HUB_PANEL[1]
    for section, words, items in TOUCH_TILES:
        children.append(f'<child widget="{touch}/{section}" x="{HUB_LIST_X}" y="{y}"/>')
        lines += _section(f"{touch}/{section}", words, TOUCH_HUB_WIDTH, wide(-WIDE_HALF, HUB_WIDE_ITEMS))
        y += PART_SECTION_HEIGHT + 4
        for index, (name, label, note) in enumerate(items):
            column = index % 2
            children.append(f'<child widget="{touch}/{name}" x="{HUB_LIST_X + column * (tile_w + TOUCH_GAP)}" '
                            f'y="{y + index // 2 * TOUCH_STEP}"/>')
            lines += tile(name, label, note, tile_w, wide(-WIDE_HALF + column * half, half))
        y += (len(items) + 1) // 2 * TOUCH_STEP - TOUCH_GAP + 6
    children.append(f'<child widget="{touch}/hub_hint"/>')
    lines += _widget(f"{touch}/hub_hint", [("type", "text"), ("controller", 1), ("left", TOUCH_HUB_HINT[0]),
                                          ("top", TOUCH_HUB_HINT[1]), ("width", TOUCH_HUB_HINT[2]), ("height", 18),
                                          ("text", TOUCH_HINT), ("font", "ui\\small_ui"), ("color", PART_DIM),
                                          ("align", "right"), ("wide", WIDE_RIGHT),
                                          ("text_flags", "no_focus_test")], [])
    children.append(f'<child widget="{touch}/hub_prompts" y="{TOUCH_FOOTER_TOP}"/>')
    lines += _widget(f"{touch}/hub_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                          ("flags", "pass_unhandled_to_focused_child up_down_tabs_items"),
                                          ("description", f"{touch}/hub_panel")],
                     ['<data input="port multiplayer status"/>', *children])
    lines += _hub_panel(touch, TOUCH_HUB_PANEL, HUB_WIDE_PANEL)
    for note, color in (("browser_note", "#FF7FB2FF"), ("item_note", "#FF7FB2FF"), ("invite_note", "#FF5ED38C"),
                        ("party_note", "#FF7FB2FF"),
                        ("friends_note", "#FF5ED38C")):
        lines += _widget(f"{touch}/{note}", [("type", "text"), ("width", tile_w - 20), ("height", 16),
                                            ("wide", wide(0, half)), ("font", "ui\\small_ui"), ("color", color),
                                            ("text_flags", "no_focus_test")], [])
    lines += _touch_prompts(touch, "hub_prompts", TOUCH_HUB_PROMPTS)
    lines += _touch_prompts(touch, "page_prompts", [TOUCH_HUB_PROMPTS[1]],
                            defined=tuple(name for name, *_ in TOUCH_HUB_PROMPTS))
    # (the pages: their two items as wide tiles under their title)
    for page, words, names in (("create", "CREATE GAME", [("hub_create_inter", "INTERNET"),
                                                          ("hub_create_lan_item", "LOCAL NETWORK"),
                                                          ("hub_create_offline", "OFFLINE")]),
                               ("coop", "CO-OP CAMPAIGN", [("hub_online_coop", "ONLINE CO-OP"),
                                                           ("hub_split_coop", "SPLIT-SCREEN CO-OP")])):
        y = HUB_PANEL[1]
        page_children = [f'<child widget="{touch}/section_{page}" x="{HUB_LIST_X}" y="{y}"/>']
        lines += _section(f"{touch}/section_{page}", words, TOUCH_HUB_WIDTH, wide(-WIDE_HALF, HUB_WIDE_ITEMS))
        y += PART_SECTION_HEIGHT + 6
        for index, (name, label) in enumerate(names):
            page_children.append(f'<child widget="{touch}/{name}" x="{HUB_LIST_X}" y="{y + index * TOUCH_STEP}"/>')
            lines += tile(name, label, None, TOUCH_HUB_WIDTH, wide(-WIDE_HALF, HUB_WIDE_ITEMS))
        page_children.append(f'<child widget="{touch}/page_prompts" y="{TOUCH_FOOTER_TOP}"/>')
        lines += _widget(f"{touch}/{page}_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                                 ("flags", "pass_unhandled_to_focused_child up_down_tabs_items"),
                                                 ("description", f"{touch}/hub_panel")],
                         ['<data input="port multiplayer status"/>', *page_children])
    return lines


def _touch_party() -> list:
    """the Party screen on a touchscreen: the computer's (_party), its footer
    a row of buttons (party/touch's party_list, by the same names)"""
    base = f"{MT}/party"
    touch = f"{base}/touch"
    lines = _widget(f"{touch}/party_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                           ("flags", "pass_unhandled_to_focused_child up_down_tabs_children")],
                    ['<data input="port party update"/>', f'<child widget="{touch}/party_prompts" '
                                                          f'y="{TOUCH_FOOTER_TOP}"/>'])
    return lines + _touch_prompts(touch, "party_prompts", TOUCH_PARTY_PROMPTS)


def _touch_friends() -> list:
    """the Friends screen on a touchscreen (_friends's widgets by the same
    names, its own in friends/touch): TOUCH_FRIENDS_ROWS rows TOUCH_TAP tall
    under FRIENDS's title, each its name over where it is, the panel beside
    them (_friends_panel's, narrower), and the footer's buttons, those of the
    row chosen shown"""
    base = f"{MT}/friends"
    touch = f"{base}/touch"
    row_w = TOUCH_LIST_WIDTH
    list_wide = wide(-WIDE_HALF, BROWSER_WIDE_LIST)
    rows = [f'<child widget="{touch}/fr_row_{row}" x="{BROWSER_LIST_X}" y="{TOUCH_FRIENDS_TOP + TOUCH_STEP * row}"/>'
            for row in range(TOUCH_FRIENDS_ROWS)]
    lines = _widget(f"{touch}/friends_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                              ("flags", "pass_unhandled_to_focused_child up_down_tabs_children")],
                    ['<data input="port friends update"/>', *rows,
                     f'<child widget="{touch}/friends_prompts" y="{TOUCH_FOOTER_TOP}"/>'])
    lines += _section(f"{touch}/section_friends", "FRIENDS", TOUCH_HUB_WIDTH, list_wide)
    lines += _part_text(f"{touch}/friends_count", [("left", BROWSER_LIST_X), ("top", HUB_PANEL[1] + 2),
                                                  ("width", row_w - 4), ("height", 16), ("font", "ui\\small_ui"),
                                                  ("color", PART_DIM), ("align", "right"), ("wide", list_wide)])
    for row in range(TOUCH_FRIENDS_ROWS):
        lines += _widget(f"{touch}/fr_row_{row}", [("type", "text"), ("width", row_w), ("height", TOUCH_TAP),
                                                   ("bitmap", touch_row(row_w, TOUCH_TAP)), ("wide", list_wide),
                                                   ("font", "ui\\large_ui"), ("color", "#FFFFFFFF"), ("text_x", 12),
                                                   ("text_y", 7)],
                         ['<on event="a" run="port friends button"/>', '<on event="start" run="port friends button"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>',
                          f'<child widget="{touch}/fr_note_{row}" x="12" y="30"/>',
                          f'<child widget="{touch}/fr_live_{row}" x="12" y="30"/>'])
        for note, color in ((f"fr_note_{row}", "#FF7FB2FF"), (f"fr_live_{row}", "#FF5ED38C")):
            lines += _widget(f"{touch}/{note}", [("type", "text"), ("width", row_w - 24), ("height", 16),
                                                 ("wide", wide(0, BROWSER_WIDE_LIST)), ("font", "ui\\small_ui"),
                                                 ("color", color), ("text_flags", "no_focus_test")], [])
    lines += _friends_panel(touch, TOUCH_FRIENDS_PANEL, BROWSER_WIDE_PANEL, touch)
    lines += _touch_prompts(touch, "friends_prompts", TOUCH_FRIENDS_PROMPTS)
    return lines


def _touch_lobby_board(base: str) -> tuple:
    """the lobby on a touchscreen (_lobby_board's players and panel, by the
    same names, in lobby/touch): the computer's players' columns; the panel
    beside them its next game and the bots' rows, each TOUCH_TAP tall; the
    footer a row of buttons under both, GAME SETTINGS and START GAME among
    them. Returns the screen's children and the widgets"""
    touch = f"{base}/touch"
    left, top, width, height = TOUCH_LOBBY_PANEL
    inner_left, inner = left + 14, width - 28
    panel_moved, panel_grown = LOBBY_WIDE_PANEL
    grown = wide(0, panel_grown)
    children = [f'<child widget="{touch}/board_panel" platform="touch"/>',
                f'<child widget="{touch}/board_list" platform="touch"/>']
    panel = []

    def text(name, y, h, font, color, words=None, align=None):
        panel.append(f'<child widget="{touch}/{name}" x="{inner_left}" y="{top + y}"/>')
        pairs = [("width", inner), ("height", h), ("font", font), ("color", color), ("align", align),
                 ("wide", grown)]
        return (_widget(f"{touch}/{name}", [("type", "text"), ("controller", 1), *pairs, ("text", words),
                                            ("text_flags", "no_focus_test")], [])
                if words else _part_text(f"{touch}/{name}", pairs))

    lines = text("board_next_label", 8, 16, "ui\\small_ui", PART_DIM, "NEXT GAME")
    lines += text("board_gametype", 24, 22, "ui\\large_ui", "#FFFFFFFF")
    lines += text("board_map", 46, 16, "ui\\small_ui", SETTINGS_BLUE)
    lines += text("board_limits", 62, 16, "ui\\small_ui", SETTINGS_BLUE)
    for name, x, y in (("board_kind", 0, 82), ("board_tick", BROWSER_PILL + 4, 82), ("board_opence", 0, 100)):
        panel.append(f'<child widget="{base}/{name}" x="{inner_left + x}" y="{top + y}"/>')
    # (THEN on a line, as the computer's)
    panel.append(f'<child widget="{touch}/board_after_label" x="{inner_left}" y="{top + 116}"/>')
    lines += _widget(f"{touch}/board_after_label", [("type", "text"), ("controller", 1), ("width", 42),
                                                    ("height", 16), ("font", "ui\\small_ui"), ("color", PART_DIM),
                                                    ("text", "THEN"), ("text_flags", "no_focus_test")], [])
    panel.append(f'<child widget="{touch}/board_after" x="{inner_left + 44}" y="{top + 116}"/>')
    lines += _part_text(f"{touch}/board_after", [("width", inner - 44), ("height", 16), ("font", "ui\\small_ui"),
                                                 ("color", SETTINGS_BLUE), ("wide", grown)])
    lines += text("board_status", height - 24, 24, "ui\\small_ui", SETTINGS_BLUE)
    lines += text("board_waiting", 140, LOBBY_START[1], "ui\\large_ui", SETTINGS_BLUE, align="center")
    lines += _widget(f"{touch}/board_panel", [("controller", 1), ("left", left), ("top", top), ("width", width),
                                              ("height", height), ("bitmap", part_panel(width, height)),
                                              ("wide", wide(*LOBBY_WIDE_PANEL))], panel)
    controls = wide(panel_moved, panel_grown)
    start = '<on event="start" run="port lobby start"/>'
    items = [f'<child widget="{base}/board_players" x="{LOBBY_LIST_X}" y="{top}"/>']
    # (each bots' row its value between its arrows over its label (the
    # spinner draws its value at its top): a tap on either half steps it;
    # BOTS across the panel, SKILL and TEAMS beside each other under it,
    # their words shorter)
    places = [(0, 136, inner, touch_tile(inner, TOUCH_TAP))] + [
        (column * (TOUCH_LOBBY_HALF + 1) - 3, 136 + TOUCH_TAP + 2, TOUCH_LOBBY_HALF,
         touch_button(TOUCH_LOBBY_HALF, TOUCH_TAP)) for column in range(2)]
    for (key, label, choices), (x, y, row_w, bitmap) in zip(BOTS_ROWS, places):
        if key == "bots_teams":
            choices = [("EVEN", "even"), ("VS YOU", "against")]
        spinner_pairs, load = _bot_spinner(key, choices)
        grow = panel_grown if row_w == inner else panel_grown // 2
        row_wide = controls if row_w == inner else wide(panel_moved + (panel_grown // 2 if x > 0 else 0),
                                                        panel_grown // 2)
        items.append(f'<child widget="{touch}/board_{key}" x="{inner_left + x}" y="{top + y}"/>')
        lines += _widget(f"{touch}/board_{key}", [("width", row_w), ("height", TOUCH_TAP),
                                                  ("flags", "pass_unhandled_to_focused_child"),
                                                  ("bitmap", bitmap), ("wide", row_wide)],
                         [f'<child widget="{touch}/board_{key}_spinner"/>',
                          f'<child widget="{touch}/board_{key}_label" x="10" y="30"/>'])
        lines += _widget(f"{touch}/board_{key}_label", [("type", "text"), ("controller", 1), ("width", row_w - 20),
                                                        ("height", 16), ("text", label), ("font", "ui\\small_ui"),
                                                        ("color", PART_DIM), ("align", "center"),
                                                        ("wide", wide(0, grow)),
                                                        ("text_flags", "no_focus_test")], [])
        lines += _widget(f"{touch}/board_{key}_spinner",
                         [("type", "spinner"), ("width", row_w), ("height", TOUCH_TAP),
                          ("flags", "pass_unhandled_to_focused_child left_right_tabs_items"),
                          *spinner_pairs, ("font", "ui\\small_ui"),
                          ("color", "#FFFFFFFF"), ("align", "center"),
                          ("header_bitmap", "bitmaps/arrow_sm_left"), ("footer_bitmap", "bitmaps/arrow_sm_right"),
                          ("header_bounds", "8 4 20 10" if row_w < inner else "8 8 20 14"),
                          ("footer_bounds", f"8 {row_w - 10} 20 {row_w - 4}" if row_w < inner
                           else f"8 {inner - 14} 20 {inner - 8}"),
                          ("wide", wide(0, grow))],
                         [load, start, '<on event="left_mouse" run="mouse spinner 1wide click"/>'])
    items.append(f'<child widget="{touch}/board_host" x="{inner_left}" y="{top + 136 + 2 * (TOUCH_TAP + 2)}"/>')
    lines += _widget(f"{touch}/board_host", [("type", "text"), ("width", inner), ("height", TOUCH_TAP),
                                             ("bitmap", touch_tile(inner, TOUCH_TAP)), ("wide", controls),
                                             ("text", "HOST CONTROLS"), ("font", "ui\\small_ui"),
                                             ("color", "#FFFFFFFF"), ("align", "center"), ("text_y", 19)],
                     [f'<on event="a" run="port host open" open="{HOST_CONTROLS}/host_controls_screen" '
                      'branch="true"/>', start, '<on event="left_mouse" run="mouse emit accept event"/>'])
    items.append(f'<child widget="{touch}/board_prompts" y="{TOUCH_FOOTER_TOP}"/>')
    lines += _widget(f"{touch}/board_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                             ("flags", "pass_unhandled_to_focused_child up_down_tabs_items")],
                     ['<data input="net splitscreen prejoin players"/>', '<data input="port lobby board update"/>',
                      *items])
    lines += _touch_prompts(touch, "board_prompts", TOUCH_LOBBY_PROMPTS, start=start)
    return children, lines


def _touch_host_controls() -> tuple:
    """Host Controls on a touchscreen (_host_controls' widgets by the same
    names, in host_controls/touch): its tabs a row of chips with BACK beside
    them over the list, the column titles over TOUCH_HOST_ROWS rows, the panel
    beside them with its buttons stacked from its foot, BACK in the footer.
    Returns the screen's children and the widgets"""
    base = HOST_CONTROLS
    touch = f"{base}/touch"
    left, top, width, height = TOUCH_HOST_PANEL
    inner_left, inner_width = left + 12, width - 24
    panel_moved, panel_grown = BROWSER_WIDE_PANEL
    list_wide = wide(-WIDE_HALF, BROWSER_WIDE_LIST)
    children = [*(f'<child widget="{touch}/header_{column}" platform="touch"/>'
                  for column in TOUCH_HOST_CELLS if column != "tag"),
                f'<child widget="{touch}/host_empty" platform="touch"/>',
                f'<child widget="{touch}/host_list" platform="touch"/>']
    lines = []
    for column, (x, _, cell_w, _, moved, grown) in TOUCH_HOST_CELLS.items():
        if column == "tag":
            continue
        lines += _part_text(f"{touch}/header_{column}",
                            [("left", BROWSER_LIST_X + x), ("top", TOUCH_HOST_HEADERS_TOP), ("width", cell_w),
                             ("height", 16), ("font", "ui\\small_ui"), ("color", PART_DIM),
                             ("align", "right" if column in ("score", "ping", "value") else None),
                             ("wide", wide(-WIDE_HALF + moved, grown))])
    lines += _part_text(f"{touch}/host_empty", [("left", BROWSER_LIST_X + 24), ("top", 230),
                                               ("width", TOUCH_LIST_WIDTH - 48), ("height", 80),
                                               ("font", "ui\\large_ui"), ("color", SETTINGS_BLUE),
                                               ("align", "center"), ("wide", list_wide)])
    rows = [f'<child widget="{touch}/host_item_{row}" x="{BROWSER_LIST_X}" '
            f'y="{TOUCH_HOST_ROWS_TOP + TOUCH_HOST_STEP * (row - 1)}"/>' for row in range(1, TOUCH_HOST_ROWS + 1)]
    actions_top = top + height - 8 - TOUCH_TAP - (HOST_ACTIONS - 1) * TOUCH_HOST_STEP
    actions = [f'<child widget="{touch}/host_action_{index}" x="{inner_left}" '
               f'y="{actions_top + index * TOUCH_HOST_STEP}"/>' for index in range(HOST_ACTIONS)]
    back_x, back_w = TOUCH_HOST_BACK
    lines += _widget(f"{touch}/host_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                           ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                                           ("description", f"{touch}/host_panel")],
                     ['<data input="port host update"/>', '<on event="created" run="port host init"/>',
                      f'<child widget="{touch}/host_tabs" y="{TOUCH_CHIPS_TOP}"/>', *rows, *actions,
                      f'<child widget="{touch}/host_prompts" y="{TOUCH_FOOTER_TOP}"/>'])
    # (PLAYLIST as NEXT: six chips over the list, PLAYERS's the widest)
    tabs = [(name, "NEXT" if name == "tab_playlist" else words) for name, words in HOST_TABS]
    lines += _touch_chips(touch, "host_tabs", tabs, ['<on event="a" run="port host tab"/>',
                                                          '<on event="start" run="port host tab"/>'],
                          TOUCH_LIST_WIDTH, TOUCH_HOST_CHIP_WIDTHS)
    lines += _touch_prompts(touch, "host_prompts", [("prompt_back", "BACK", back_x, back_w,
                                                     '<on event="a" run="mouse emit back event"/>')])
    for row in range(1, TOUCH_HOST_ROWS + 1):
        lines += _widget(f"{touch}/host_item_{row}",
                         [("width", TOUCH_LIST_WIDTH), ("height", TOUCH_TAP),
                          ("bitmap", touch_row(TOUCH_LIST_WIDTH, TOUCH_TAP)), ("wide", list_wide)],
                         ['<on event="a" run="port host row"/>', '<on event="start" run="port host row"/>',
                          '<on event="left" run="port host left"/>', '<on event="right" run="port host right"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>',
                          *(f'<child widget="{touch}/host_item_{column}" x="{x}" y="{y}"/>'
                            for column, (x, y, *_) in TOUCH_HOST_CELLS.items())])
    for column, (_, _, cell_w, cell_h, moved, grown) in TOUCH_HOST_CELLS.items():
        if column == "tag":
            lines += _widget(f"{touch}/host_item_tag", [("type", "text"), ("width", cell_w), ("height", cell_h),
                                                        ("bitmap", part_pill(cell_w)),
                                                        ("text_y", PILL_TEXT_Y), ("font", "ui\\small_ui"),
                                                        ("color", "#FFFFFFFF"), ("align", "center"),
                                                        ("text_flags", "no_focus_test")], [])
            continue
        lines += _widget(f"{touch}/host_item_{column}",
                         [("type", "text"), ("width", cell_w), ("height", cell_h),
                          ("font", "ui\\large_ui" if column == "label" else "ui\\small_ui"),
                          ("color", "#FFFFFFFF" if column == "label" else "#FFC9DCF7"),
                          ("align", "right" if column in ("score", "ping", "value") else None),
                          ("text_y", 0 if column == "label" else 3),
                          ("text_flags", None if column == "label" else "no_focus_test"),
                          ("wide", wide(moved, grown))], [])
    panel_children = []
    for name, y, text_h, font, color in (("panel_title", 8, 22, "ui\\large_ui", "#FFFFFFFF"),
                                         ("panel_where", 32, 28, "ui\\small_ui", SETTINGS_BLUE),
                                         ("panel_status", 62, 48, "ui\\small_ui", "#FFFFFFFF")):
        panel_children.append(f'<child widget="{touch}/{name}" x="{inner_left}" y="{top + y}"/>')
        lines += _part_text(f"{touch}/{name}", [("width", inner_width), ("height", text_h), ("font", font),
                                                ("color", color), ("wide", wide(0, panel_grown))])
    lines += _widget(f"{touch}/host_panel", [("controller", 1), ("left", left), ("top", top), ("width", width),
                                             ("height", height), ("bitmap", part_panel(width, height)),
                                             ("wide", wide(*BROWSER_WIDE_PANEL))], panel_children)
    for index in range(HOST_ACTIONS):
        lines += _widget(f"{touch}/host_action_{index}", [("type", "text"), ("width", inner_width),
                                                          ("height", TOUCH_TAP),
                                                          ("bitmap", touch_button(inner_width, TOUCH_TAP)),
                                                          ("wide", wide(panel_moved, panel_grown)),
                                                          ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"),
                                                          ("align", "center"), ("text_y", 19)],
                         ['<on event="a" run="port host action"/>', '<on event="start" run="port host action"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>'])
    return children, lines



# ---------- the campaign (menu_functions.c's campaign_menu.inc): the main
# menu's CAMPAIGN opens the Campaign menu (CONTINUE, shown while player 1's
# profile has a saved game, CHOOSE MISSION, CO-OP and BACK, beside a panel of
# the mission it would play), CHOOSE MISSION the missions as cards in a row
# (the Xbox's level select, modernized: three shown, the one chosen larger and
# outlined, arrows and a dot for each mission, the mission's details under
# them; HALO's missions, the custom_maps folder's or the mcc_maps folder's campaign maps, LB and RB
# or a click), and a mission chosen the difficulties as four cards. Their
# pictures are the player's ui.map's (sp_levels, difficulty_options and
# difficulty_options_small, drawn scaled: <frame map=...>); nothing of the
# game's art is shipped
CAMPAIGN_ACCENT = "#FF4FB3FF"
CAMPAIGN_TEXT = "#FFD6E9FF"
CAMPAIGN_DIM = "#FF8FB3D3"
CAMPAIGN_NEW = "#FFF2B34A"
# the missions' names: the interface's font, as the cards beside the chosen
# one have them (large_ui's: issue 681; not the titles' face, OpenCE, which
# the menus' heading font, pc\\heading, draws)
CAMPAIGN_TITLE_FONT = "ui\\large_ui"
# CONTINUE's picture of the saved game's mission, at its left, as far in
# from the item's left, top and bottom (issue 687: it touched its top)
CONTINUE_ART_WIDTH, CONTINUE_ART_INSET = 44, 5
# the levels' pictures (ui.map's sp_levels: the ten levels', then a level
# not reached), 2:1
CAMPAIGN_PICTURES = "ui\\shell\\bitmaps\\sp_levels"
CAMPAIGN_PICTURE_FRAMES = 11
# (each level's picture is the top left 140 by 114 of its 256 by 128 frame,
# as the PC version's 140 by 114 box shows it: drawn at a box's size, the
# frame is scaled so that the picture fills the box)
CAMPAIGN_PICTURE, CAMPAIGN_PICTURE_FRAME = (140, 114), (256, 128)


def campaign_art_size(width: int) -> tuple:
    """a level's picture's box at a width (the picture's shape)"""
    return width, round(width * CAMPAIGN_PICTURE[1] / CAMPAIGN_PICTURE[0])


def _level_pictures(name: str, width: int, height: int) -> list:
    """sp_levels' frames scaled for their pictures to fill a box"""
    return _map_frames(name, CAMPAIGN_PICTURES, CAMPAIGN_PICTURE_FRAMES,
                       round(width * CAMPAIGN_PICTURE_FRAME[0] / CAMPAIGN_PICTURE[0]),
                       round(height * CAMPAIGN_PICTURE_FRAME[1] / CAMPAIGN_PICTURE[1]))

# a Custom Edition map's picture, drawn by the game in place of a frame of
# this one (custom_edition_maps.c's LEVEL_PICTURES_TAG_NAME)
CAMPAIGN_CUSTOM_PICTURES = "ui\\shell\\bitmaps\\mp_map_grafix"
CAMPAIGN_BADGES_SMALL = "ui\\shell\\main_menu\\difficulty_select\\difficulty_options_small"
CAMPAIGN_BADGES = "ui\\shell\\main_menu\\difficulty_select\\difficulty_options"
# the Xbox's badges' frames are textures of a power of two (256 and 64 texels
# square) with the badge at their top left, not in their middle (the big
# ones' picture is the PC version's 200x211, as its difficulty screen drew
# it): each one's texture size and the middle of its badges (the shield,
# its swords either side of it), in texels, as ui.map's frames' opaque
# texels lie (the big: 3 to 195 across, 4 to 214 down; the small: 0 to 43
# and 1 to 47), so that a badge is drawn in the middle of its widget
CAMPAIGN_BADGE_ART = {CAMPAIGN_BADGES: (256, 99, 109), CAMPAIGN_BADGES_SMALL: (64, 22, 24)}
# the Campaign menu's items (Multiplayer's: HUB_ITEM), CONTINUE taller for
# its mission under its name, and its panel (Multiplayer's: HUB_PANEL)
CAMPAIGN_CONTINUE = (HUB_ITEM[0], 46)
CAMPAIGN_ITEMS_TOP = 92
CAMPAIGN_ART = campaign_art_size(176)
# the mission cards: the one chosen and the others, (width, height), their
# pictures' size in them (4 in from the edges), the badges' size and step
MISSION_BIG, MISSION_SMALL = (158, 240), (132, 211)
MISSION_ART_INSET = 6
# a picture's corners: cut round (its widget's radius: ui_widget.c draws it
# with menu_shapes.c's rounded picture), so that its square corners never
# cross the card's curve, and nothing of the picture shows past them (issue
# 687: a picture of what was around the corners, drawn over them, let the
# picture show through, and missed it where it moved)
ART_CORNER_RADIUS = 5
MISSION_BADGE = {MISSION_BIG: (36, 38), MISSION_SMALL: (28, 31)}
MISSION_CARDS_TOP = 84
# the tall layout's cards (the new engine's: _MISSIONS_TALL): three of one size, the chosen one outlined, as tall as
# the room between the band and the footer lets them, the mission's objective in each and, at its foot, the hardest
# difficulty it has been beaten on (campaign_menu.inc's MISSION_TALL_*)
MISSION_TALL, MISSION_TALL_TOP = (158, 326), 78
# Choose Mission's CONTINUE (the tall layout's, with a saved game): a bar across the row of cards over them, the
# saved game's picture, mission and difficulty; the cards under it, lower (campaign_menu.inc's MISSION_RESUME_*)
MISSION_RESUME = (3 * 158 + 2 * 10, 52)
MISSION_RESUME_TOP, MISSION_RESUME_CARDS_TOP = 48, 108
# (its picture inset from its frame as the cards' are, MISSION_ART_INSET, its corners round: as tall as the bar
# leaves it, at the pictures' shape)
MISSION_RESUME_ART = campaign_art_size(48)
MISSION_TALL_BLUE = "#FF2890F8"
MISSION_TALL_DIM = "#FF6F9CD0"
MISSION_CARD_GAP = 10
MISSION_ARROW = (24, 64)
# the arrows: as far from the row's cards beside the chosen one at any width
# (the row wider apart on a wide screen: campaign_menu.inc's
# mission_cards_place, the gap an eighth of the extra width more)
MISSION_ARROW_GAP = 32
# NOT YET BEATEN, in the badges' place: across the card, inside its edge
# (the words are 119 units of small_ui's advances, and its letters' bitmaps
# start SMALL_UI_LEAD past their pen: 122 wide as menu_text_box_fit measures)
MISSION_UNBEATEN_INSET = 4
SMALL_UI_LEAD = 3
# the chosen mission's objective under its name: lines of small_ui
# (campaign_menu.inc's MISSION_OBJECTIVE_LINES), SMALL_UI_LINE units apart
MISSION_OBJECTIVE_LINES = 2
SMALL_UI_LINE, SMALL_UI_DESCENT = 20, 3


def mission_arrow_place(side: str, tall: bool = False) -> tuple:
    """an arrow's place at 4:3 and its move on a wide screen (x, dx):
    MISSION_ARROW_GAP from the row of three cards, as mission_cards_place
    lays it out (tall: the tall layout's three cards of one size)"""
    row = (3 * MISSION_TALL[0] if tall else MISSION_BIG[0] + 2 * MISSION_SMALL[0]) + 2 * MISSION_CARD_GAP
    left = 320 - row // 2
    if side == "left":
        return left - MISSION_ARROW_GAP - MISSION_ARROW[0], -(WIDE_EXTRA // 8)
    return left + row + MISSION_ARROW_GAP, WIDE_EXTRA // 8
MISSION_DOTS, MISSION_DOT, MISSION_DOT_STEP, MISSION_DOTS_TOP = 16, (16, 8), 20, 328
# the details' panel under the cards, across a wide screen
MISSION_PANEL = (28, 340, 584, 68)
MISSION_PANEL_BADGE, MISSION_PANEL_BADGE_STEP = 30, 66
# (the room the objective keeps before the panel's first badge)
MISSION_PANEL_TEXT_ROOM = 10
# the difficulty cards: four across, each its big badge in a box at its top
DIFFICULTY_CARD = (138, 300)
DIFFICULTY_CARDS = (28, 96, 148)
DIFFICULTY_BADGE_BOX, DIFFICULTY_BADGE = 122, 100
# (the big badges' texels across a badge: its shield and swords with a little
# room round them), and BEATEN's mark under the badge, in its box
DIFFICULTY_BADGE_SPAN = 224
DIFFICULTY_BEATEN = (68, 14)
DIFFICULTY_BLURBS = ["Fewer, weaker enemies.\\nFor learning the ropes.",
                     "The challenge as\\nintended for most\\nplayers.",
                     "Smarter, tougher\\nenemies who punish\\nmistakes.",
                     "Brutal. Every fight\\nis a puzzle."]
CAMPAIGN_PROMPT_BACK = ("prompt_back", "%b-button BACK", 516, 96, '<on event="a" run="mouse emit back event"/>')
CAMPAIGN_HINTS = ["Pick up where you left off: no mission or difficulty to choose.",
                  "Play any mission, on any difficulty.",
                  "",
                  "",
                  "Play the mission in progress again from its start."]
# Choose Mission's CONTINUE FROM... (the kept checkpoints: port/assets/menus/screens/checkpoints.xml,
# checkpoint_menu.inc), beside BACK, shown while the profile has some
CAMPAIGN_PROMPT_HISTORY = ("prompt_history", "%left-trigger CONTINUE FROM...", 132, 124,
                           '<on event="a" run="port campaign history" open="screens/checkpoints"/>')
# Choose Mission's RESTART (on the saved game's mission), beside SELECT
CAMPAIGN_PROMPT_RESTART = ("prompt_restart", "%y-button RESTART", 260, 124,
                           '<on event="a" run="port campaign missions restart" open="main_menu/campaign/restart_screen"/>')


def mission_card(size: tuple) -> str:
    """a mission card's picture: resting, chosen (outlined in the accent),
    and a mission not reached (fainter), by the frame menu_functions.c sets"""
    return f"{CAMPAIGN}/card_{size[0]}x{size[1]}"


def campaign_pictures() -> list:
    """(bitmap name, [(SVG, width, height)] for its frames) of the campaign's
    own parts, in the shared parts' look (tools/ce_menus.py draws them)"""
    def framed(width, height, fill, opacity, stroke, radius=10, stroke_width=2):
        return (_svg(width, height, [_rounded(width, height, stroke_width / 2, radius, fill, opacity, stroke,
                                              stroke_width)]), width, height)

    def chevron(width, height, left, color):
        x0, x1 = (width / 2 + 3, width / 2 - 4) if left else (width / 2 - 3, width / 2 + 4)
        return (f'  <path d="M{x0:g} {height / 2 - 7:g} L{x1:g} {height / 2:g} L{x0:g} {height / 2 + 7:g}" '
                f'fill="none" stroke="{color}" stroke-width="2.5" stroke-linecap="round" stroke-linejoin="round"/>')

    def shield(size, color):
        scale = size / 32
        return _svg(size, size, [f'  <g transform="scale({scale:g})" fill="none" stroke="{color}" stroke-width="1.8" '
                                 'stroke-linejoin="round"><path d="M16 3l11 4v8c0 7-5 12-11 14C10 27 5 22 5 15V7z"/>'
                                 '<path d="M11 15l4 4 7-8"/></g>'])

    pictures = []
    width, height = CAMPAIGN_CONTINUE
    pictures.append((f"{CAMPAIGN}/continue_{width}x{height}", [
        framed(width, height, "#0a1b2e", 0.9, "#1e3f5e", 8),
        framed(width, height, "#0f2a44", 0.95, "#4fb3ff", 8)]))
    for size in (MISSION_BIG, MISSION_SMALL, MISSION_TALL):
        pictures.append((mission_card(size), [framed(*size, "#0a1b2e", 0.85, "#1e3f5e"),
                                              framed(*size, "#0f2a44", 0.95, "#4fb3ff", 10, 2.5),
                                              framed(*size, "#08131f", 0.7, "#16324d")]))
        if size == MISSION_TALL:
            continue
        art = campaign_art_size(size[0] - 2 * MISSION_ART_INSET)
        pictures.append((f"{CAMPAIGN}/art_back_{art[0]}x{art[1]}",
                         [framed(*art, "#12304a", 1.0, "none", ART_CORNER_RADIUS, 0)]))
    width, height = MISSION_RESUME
    pictures.append((f"{CAMPAIGN}/continue_{width}x{height}", [
        framed(width, height, "#0a1b2e", 0.85, "#1e3f5e"),
        framed(width, height, "#0f2a44", 0.95, "#4fb3ff", 10, 2.5)]))
    pictures.append((f"{CAMPAIGN}/art_back_{CAMPAIGN_ART[0]}x{CAMPAIGN_ART[1]}",
                     [framed(*CAMPAIGN_ART, "#12304a", 1.0, "none", ART_CORNER_RADIUS, 0)]))
    arrow_w, arrow_h = MISSION_ARROW
    for side in ("left", "right"):
        pictures.append((f"{CAMPAIGN}/arrow_{side}", [
            (_svg(arrow_w, arrow_h, [_rounded(arrow_w, arrow_h, 0.5, 6, "#0a1b2e", 0.9, "#24486b", 1),
                                     chevron(arrow_w, arrow_h, side == "left", "#a9c6e0")]), arrow_w, arrow_h),
            (_svg(arrow_w, arrow_h, [_rounded(arrow_w, arrow_h, 0.75, 6, "#0f2a44", 1.0, "#4fb3ff", 1.5),
                                     chevron(arrow_w, arrow_h, side == "left", "#eaf5ff")]), arrow_w, arrow_h)]))
    dot_w, dot_h = MISSION_DOT
    pictures.append((f"{CAMPAIGN}/dot", [
        (_svg(dot_w, dot_h, [f'  <circle cx="{dot_w / 2:g}" cy="{dot_h / 2:g}" r="{dot_h / 2 - 0.5:g}" '
                             'fill="#2e5478"/>']), dot_w, dot_h),
        (_svg(dot_w, dot_h, [_rounded(dot_w, dot_h, 0, dot_h / 2, "#4fb3ff", 1.0)]), dot_w, dot_h)]))
    pictures.append((f"{CAMPAIGN}/panel", [framed(*MISSION_PANEL[2:], "#000e23", 0.88, "#2995ff", 9.5)]))
    pictures.append((f"{CAMPAIGN}/difficulty_card", [framed(*DIFFICULTY_CARD, "#0a1b2e", 0.85, "#1e3f5e", 12),
                                                     framed(*DIFFICULTY_CARD, "#0f2a44", 0.95, "#4fb3ff", 12, 2.5)]))
    box = DIFFICULTY_BADGE_BOX
    pictures.append((f"{CAMPAIGN}/badge_box", [framed(box, box, "#0b2238", 1.0, "none", 10, 0)]))
    # (BEATEN's mark under a difficulty's badge: a slim outlined pill, lighter
    # than the browser's filled ones)
    pictures.append((f"{CAMPAIGN}/beaten", [framed(*DIFFICULTY_BEATEN, "#0f2a44", 1.0, "#4fb3ff",
                                                   DIFFICULTY_BEATEN[1] / 2, 1.25)]))
    # (a badge where the player's ui.map has none: a shield, lit and not)
    for size in (*{badge for badge, _ in MISSION_BADGE.values()}, MISSION_PANEL_BADGE, DIFFICULTY_BADGE):
        pictures.append((f"{CAMPAIGN}/badge_shape_{size}", [(shield(size, "#2e5478"), size, size),
                                                            (shield(size, "#4fb3ff"), size, size)]))
    return pictures


def _map_frames(name: str, tag: str, count: int, width: int, height: int, x: int = 0, y: int = 0) -> list:
    """a bitmap of a ui.map bitmap's frames, each drawn scaled to width by
    height from x and y in its widget"""
    return [f"\t<bitmap{attributes([('name', name)])}>",
            *(f"\t\t<frame{attributes([('map', tag), ('index', index), ('width', width), ('height', height), ('x', x or None), ('y', y or None)])}/>"
              for index in range(count)),
            "\t</bitmap>"]


def _badge_frames(name: str, tag: str, size: int, span: int = 0) -> list:
    """a bitmap of the four badges of one of ui.map's badge bitmaps, each in
    the middle of a widget size square (CAMPAIGN_BADGE_ART), span texels
    across it (its texture's width, if none): the texture laid out from x
    and y at its scaled size, so that the badge's middle is the widget's"""
    texture, middle_x, middle_y = CAMPAIGN_BADGE_ART[tag]
    scaled = round(texture * size / (span or texture))
    return _map_frames(name, tag, 4, scaled, scaled, round(size / 2 - middle_x * scaled / texture),
                       round(size / 2 - middle_y * scaled / texture))


def _campaign_text(name: str, x: int, y: int, width: int, height: int, font: str, color: str, words=None,
                   align=None, wide_layout=None, text_y=None) -> list:
    """a text of the campaign's screens, filled by menu_functions.c (or, with
    words, its own)"""
    pairs = [("left", x), ("top", y), ("width", width), ("height", height), ("font", font), ("color", color),
             ("align", align), ("wide", wide_layout), ("text_y", text_y)]
    if words is None:
        return _part_text(name, pairs)
    return _widget(name, [("type", "text"), ("controller", 1), *pairs, ("text", words),
                          ("text_flags", "no_focus_test")], [])


def _campaign_menu() -> list:
    """the Campaign menu: its items in Multiplayer's look down the left, the
    panel beside them the mission CONTINUE plays (its picture, number, name,
    difficulty and objective), or the one CHOOSE MISSION opens on, and what
    the item chosen does"""
    left, top, width, height = HUB_PANEL
    item_w, item_h = HUB_ITEM
    items_wide = wide(-WIDE_HALF, HUB_WIDE_ITEMS)
    lines = _widget(f"{CAMPAIGN}/campaign_screen", [("width", 640), ("height", 480),
                                                    ("flags", "pass_unhandled_to_focused_child"),
                                                    ("bitmap", "bitmaps/gradient")],
                    ['<on event="created" run="port campaign init"/>',
                     '<on event="b" back="true"/>', '<on event="back" back="true"/>',
                     f'<child widget="{CAMPAIGN}/header_campaign"/>',
                     f'<child widget="{CAMPAIGN}/campaign_list"/>'])
    lines += _widget(f"{CAMPAIGN}/header_campaign", [("controller", 1), ("left", 35), ("top", 11), ("width", 363),
                                                     ("height", 59), ("bitmap", f"{CAMPAIGN}/header_campaign"),
                                                     ("wide", WIDE_LEFT)], [])
    y = CAMPAIGN_ITEMS_TOP
    children = [f'<child widget="{CAMPAIGN}/item_continue" x="{HUB_LIST_X}" y="{y}"/>']
    y += CAMPAIGN_CONTINUE[1] + 4
    # (RESTART MISSION shown with CONTINUE, the items under it moved down:
    # campaign_menu.inc's campaign_screen_update)
    for name in ("item_restart", "item_missions", "item_coop", "item_back"):
        children.append(f'<child widget="{CAMPAIGN}/{name}" x="{HUB_LIST_X}" y="{y}"/>')
        y += item_h + 2
    lines += _widget(f"{CAMPAIGN}/campaign_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                                   ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                                                   ("description", f"{CAMPAIGN}/campaign_panel")],
                     ['<data input="port campaign update"/>', *children,
                      f'<child widget="{CAMPAIGN}/campaign_prompts" y="414"/>'])
    cw, ch = CAMPAIGN_CONTINUE
    continue_text_x = CONTINUE_ART_INSET + CONTINUE_ART_WIDTH + 9
    lines += _widget(f"{CAMPAIGN}/item_continue", [("type", "text"), ("width", cw), ("height", ch),
                                                   ("wide", items_wide), ("bitmap", f"{CAMPAIGN}/continue_{cw}x{ch}"),
                                                   ("text", "CONTINUE"), ("font", "ui\\large_ui"),
                                                   ("color", "#FFFFFFFF"), ("text_x", continue_text_x),
                                                   ("text_y", 2)],
                     [*(f'<on event="{event}" run="port campaign continue"/>' for event in ("a", "start")),
                      '<on event="left_mouse" run="mouse emit accept event"/>',
                      f'<child widget="{CAMPAIGN}/continue_art"/>', f'<child widget="{CAMPAIGN}/continue_note"/>'])
    art_w, art_h = campaign_art_size(CONTINUE_ART_WIDTH)
    lines += _widget(f"{CAMPAIGN}/continue_art", [("controller", 1), ("left", CONTINUE_ART_INSET),
                                                  ("top", (ch - art_h) // 2), ("width", art_w), ("height", art_h),
                                                  ("bitmap", f"{CAMPAIGN}/art_{art_w}x{art_h}"),
                                                  ("radius", ART_CORNER_RADIUS)], [])
    lines += _level_pictures(f"{CAMPAIGN}/art_{art_w}x{art_h}", art_w, art_h)
    lines += _campaign_text(f"{CAMPAIGN}/continue_note", continue_text_x, 24, cw - continue_text_x - 8, 18,
                            "ui\\small_ui", CAMPAIGN_TEXT, wide_layout=wide(0, HUB_WIDE_ITEMS))
    for name, words, handlers in (
            ("item_restart", "RESTART MISSION", [f'<on event="{event}" run="port campaign restart ask" '
                                                 f'open="{CAMPAIGN}/restart_screen"/>' for event in ("a", "start")]),
            ("item_missions", "CHOOSE MISSION", [f'<on event="{event}" run="port campaign missions" '
                                                 f'open="{CAMPAIGN}/mission_screen"/>' for event in ("a", "start")]),
            ("item_coop", "CO-OP", [f'<on event="{event}" open="{HUB}/coop_screen"/>' for event in ("a", "start")]),
            ("item_back", "BACK", [f'<on event="{event}" back="true"/>' for event in ("a", "start")])):
        lines += _widget(f"{CAMPAIGN}/{name}", [("type", "text"), ("width", item_w), ("height", item_h),
                                                ("wide", items_wide), ("bitmap", part_highlight(item_w, item_h)),
                                                ("text", words), ("font", "ui\\large_ui"), ("color", SETTINGS_BLUE),
                                                ("text_x", 10), ("text_y", caps_text_y(item_h, large=True))],
                         [*handlers, '<on event="left_mouse" run="mouse emit accept event"/>'])
    # (the panel: Multiplayer's, its picture in the middle of a wider one)
    art_w, art_h = CAMPAIGN_ART
    x, inner = left + 14, width - 28
    grown, middle = wide(0, HUB_WIDE_PANEL[1]), wide(HUB_WIDE_PANEL[1] // 2)
    panel = []

    def add(widget_lines, name):
        panel.append(f'<child widget="{CAMPAIGN}/{name}"/>')
        return widget_lines

    lines += add(_widget(f"{CAMPAIGN}/panel_art_back", [("controller", 1), ("left", x + (inner - art_w) // 2), ("top", top + 12),
                                                        ("width", art_w), ("height", art_h),
                                                        ("bitmap", f"{CAMPAIGN}/art_back_{art_w}x{art_h}"),
                                                        ("wide", middle)], []), "panel_art_back")
    lines += add(_widget(f"{CAMPAIGN}/panel_art", [("controller", 1), ("left", x + (inner - art_w) // 2), ("top", top + 12),
                                                   ("width", art_w), ("height", art_h),
                                                   ("bitmap", f"{CAMPAIGN}/art_{art_w}x{art_h}"), ("wide", middle),
                                                   ("radius", ART_CORNER_RADIUS)], []), "panel_art")
    # (its words in its middle, under the picture, as wide as it is: on a
    # wide screen a line as long as a panel there, not one at its left with
    # the panel's right empty, issue 687)
    lines += add(_campaign_text(f"{CAMPAIGN}/panel_number", x, top + 158, inner, 16, "ui\\small_ui", CAMPAIGN_DIM,
                                align="center", wide_layout=grown), "panel_number")
    lines += add(_campaign_text(f"{CAMPAIGN}/panel_title", x, top + 173, inner, 24, CAMPAIGN_TITLE_FONT, "#FFFFFFFF",
                                align="center", wide_layout=grown), "panel_title")
    lines += add(_campaign_text(f"{CAMPAIGN}/panel_status", x, top + 197, inner, 18, "ui\\small_ui", CAMPAIGN_ACCENT,
                                align="center", wide_layout=grown), "panel_status")
    lines += add(_campaign_text(f"{CAMPAIGN}/panel_objective", x, top + 216, inner, 50, "ui\\small_ui",
                                SETTINGS_BLUE, align="center", wide_layout=grown), "panel_objective")
    lines += add(_campaign_text(f"{CAMPAIGN}/panel_hint", x, top + 270, inner, 44, "ui\\small_ui",
                                CAMPAIGN_DIM, align="center", wide_layout=grown), "panel_hint")
    lines += _widget(f"{CAMPAIGN}/campaign_panel", [("controller", 1), ("left", left), ("top", top), ("width", width),
                                                    ("height", height), ("bitmap", part_panel(width, height)),
                                                    ("wide", wide(*HUB_WIDE_PANEL))], panel)
    lines += _prompts(CAMPAIGN, "campaign_prompts", [CAMPAIGN_PROMPT_BACK])
    lines += _level_pictures(f"{CAMPAIGN}/art_{art_w}x{art_h}", art_w, art_h)
    lines += _strings(f"{CAMPAIGN}/hints", CAMPAIGN_HINTS)
    lines += _restart_question()
    return lines


# the port's questions in the PC version's Quit's box (bitmaps/alert_bkd,
# ce/main_menu.quit_select.xml: its 239-unit picture drawn 280 wide, from
# 180 across and 160 down, its body from 29 to 130 down it): their message's
# text box, in the body, DIALOG_MESSAGE_MARGIN in from the box's sides (so
# that its middle is the box's), the text fitted to it (text_flags wrap:
# ui_widget.c's ui_widget_port_text_fit)
DIALOG_LEFT, DIALOG_TOP, DIALOG_WIDTH, DIALOG_HEIGHT = 180, 160, 280, 160
DIALOG_BOX_WIDTH = round(DIALOG_WIDTH * 239 / 256)
DIALOG_MESSAGE_MARGIN = 14
DIALOG_MESSAGE = (DIALOG_LEFT + DIALOG_MESSAGE_MARGIN, DIALOG_TOP + 34,
                  DIALOG_BOX_WIDTH - 2 * DIALOG_MESSAGE_MARGIN, 94)


def _dialog_message(name: str, pairs: list, inner: list = ()) -> list:
    """a question's message, centred in its box's body, its text fitted to
    it, white (as the Quit box's question is drawn: its box has the
    focus)"""
    left, top, width, height = DIALOG_MESSAGE
    return _widget(name, [("type", "text"), ("controller", 1), ("left", left), ("top", top), ("width", width),
                          ("height", height), *pairs, ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"),
                          ("align", "center"), ("text_flags", "wrap")], list(inner))


def _restart_question() -> list:
    """the question before a mission in progress starts again (the Campaign
    menu's RESTART MISSION, Choose Mission's RESTART on its card), laid out
    as the PC version's Quit is (ce/main_menu.quit_select.xml), as internet
    play's connecting box is: "Restart <mission>? Your progress in it will
    be lost." (its text the game's: "port campaign restart update", fitted
    to the box: a long mission's name wraps), CANCEL (with the focus, and B)
    back to the screen it was asked from, RESTART the mission from its start
    at the saved game's difficulty"""
    base = CAMPAIGN
    lines = _widget(f"{base}/restart_screen",
                    [("controller", 1), ("left", DIALOG_LEFT), ("top", DIALOG_TOP), ("width", DIALOG_WIDTH),
                     ("height", DIALOG_HEIGHT), ("flags", "pass_unhandled_to_focused_child"),
                     ("bitmap", "bitmaps/alert_bkd")],
                    ['<on event="b" run="port campaign restart cancel" back="true"/>',
                     '<on event="back" run="port campaign restart cancel" back="true"/>',
                     f'<child widget="{base}/restart_message"/>',
                     f'<child widget="{base}/restart_button_bar" x="182" y="293"/>',
                     f'<child widget="{base}/header_restart" x="182" y="164"/>'])
    lines += _dialog_message(f"{base}/restart_message", [], ['<data input="port campaign restart update"/>'])
    lines += _widget(f"{base}/header_restart",
                     [("type", "text"), ("controller", 1), ("width", 270), ("height", 20), ("text", "RESTART MISSION"),
                      ("font", "ui\\large_ui"), ("color", "#FF2896FF")], [])
    # (CANCEL first, with the focus: nothing is lost by a press too many)
    lines += _widget(f"{base}/restart_button_bar",
                     [("type", "column_list"), ("width", 256), ("height", 20),
                      ("flags", "pass_unhandled_to_focused_child up_down_tabs_items left_right_tabs_items")],
                     [f'<child widget="{base}/restart_button_cancel" x="128"/>',
                      f'<child widget="{base}/restart_button_confirm"/>'])
    lines += _text_button(f"{base}/restart_button_confirm", "RESTART",
                          [f'<on event="{event}" run="port campaign restart"/>' for event in ("a", "start")])
    lines += _text_button(f"{base}/restart_button_cancel", "CANCEL",
                          [f'<on event="{event}" run="port campaign restart cancel" back="true"/>'
                           for event in ("a", "start")])
    return lines


def _mission_card(size: tuple, slot: int, kind: str = None) -> list:
    """a mission card in a slot of the row, at its size: its picture (a
    level's, a Custom Edition map's, or a title card drawn for a map with
    none), MISSION 0N, its name, the four difficulties' badges (lit: finished
    on it), RESUME on the picture of the saved game's mission"""
    width, height = size
    tall = size == MISSION_TALL
    kind = kind or ("big" if size == MISSION_BIG else "small")
    base = f"{CAMPAIGN}/card_{kind}_{slot}"
    art_w, art_h = campaign_art_size(width - 2 * MISSION_ART_INSET)
    inset = MISSION_ART_INSET
    # (the tall layout's in a row at the card's foot, smaller: each lit where the mission is beaten on it,
    # campaign_menu.inc's mission_card_foot_show)
    badge, step = MISSION_BADGE[MISSION_SMALL if tall else size]
    text_top = inset + art_h + 6
    # (the missions' names in the menus' heading font: OpenCE, the titles' face; the tall layout's every card's)
    font = CAMPAIGN_TITLE_FONT if size == MISSION_BIG or tall else "ui\\small_ui"
    children = [f'<child widget="{CAMPAIGN}/{name}_{kind}"/>' for name in
                ("card_art_back", "card_art", "card_custom_art", "card_card_tag",
                 "card_card_title", "card_resume",
                 "card_number", "card_title", "card_objective")]
    # (the badges in a row under the name, across the card; the tall layout's at its foot)
    badges_x = (width - 3 * step - badge) // 2
    places = [badges_x + step * index for index in range(4)]
    children += [f'<child widget="{CAMPAIGN}/card_badge_shape_{kind}" x="{x}"/>' for x in places]
    children += [f'<child widget="{CAMPAIGN}/card_badge_{kind}" x="{x}"/>' for x in places]
    children.append(f'<child widget="{CAMPAIGN}/card_unbeaten_{kind}"/>')
    lines = _widget(base, [("width", width), ("height", height), ("bitmap", mission_card(size))],
                    [*(f'<on event="{event}" run="port campaign choose" open="{CAMPAIGN}/difficulty_screen"/>'
                       for event in ("a", "start")),
                     '<on event="left_mouse" run="mouse emit accept event"/>', *children])
    if slot:
        return lines
    # (the cards' parts, shared by the three slots of a size)
    lines += _widget(f"{CAMPAIGN}/card_art_back_{kind}", [("controller", 1), ("left", inset), ("top", inset),
                                                          ("width", art_w), ("height", art_h),
                                                          ("bitmap", f"{CAMPAIGN}/art_back_{art_w}x{art_h}")], [])
    lines += _widget(f"{CAMPAIGN}/card_art_{kind}", [("controller", 1), ("left", inset), ("top", inset),
                                                     ("width", art_w), ("height", art_h),
                                                     ("bitmap", f"{CAMPAIGN}/art_{art_w}x{art_h}"),
                                                     ("radius", ART_CORNER_RADIUS)], [])
    lines += _widget(f"{CAMPAIGN}/card_custom_art_{kind}", [("controller", 1), ("left", inset), ("top", inset),
                                                            ("width", art_w), ("height", art_h),
                                                            ("bitmap", CAMPAIGN_CUSTOM_PICTURES),
                                                            ("radius", ART_CORNER_RADIUS)], [])
    # (a map's title card, without a picture: CUSTOM over its name)
    lines += _widget(f"{CAMPAIGN}/card_card_tag_{kind}", [("type", "text"), ("controller", 1), ("left", inset + 10),
                                                          ("top", inset + art_h - 48), ("width", BROWSER_PILL),
                                                          ("height", PART_PILL_HEIGHT),
                                                          ("bitmap", part_pill(BROWSER_PILL)), ("text", "CUSTOM"),
                                                          ("text_y", PILL_TEXT_Y), ("font", "ui\\small_ui"),
                                                          ("color", "#FFFFFFFF"), ("align", "center"),
                                                          ("text_flags", "no_focus_test")], [])
    lines += _campaign_text(f"{CAMPAIGN}/card_card_title_{kind}", inset + 10, inset + art_h - 30, art_w - 20, 26,
                            font, "#FFFFFFFF")
    lines += _widget(f"{CAMPAIGN}/card_resume_{kind}", [("type", "text"), ("controller", 1), ("left", inset + 8),
                                                        ("top", inset + 8), ("width", BROWSER_PILL),
                                                        ("height", PART_PILL_HEIGHT),
                                                        ("bitmap", part_pill(BROWSER_PILL)), ("text", "RESUME"),
                                                        ("text_y", PILL_TEXT_Y), ("font", "ui\\small_ui"),
                                                        ("color", "#FFFFFFFF"), ("align", "center"),
                                                        ("text_flags", "no_focus_test")], [])
    lines += _campaign_text(f"{CAMPAIGN}/card_number_{kind}", 10, text_top, width - 20, 16, "ui\\small_ui",
                            MISSION_TALL_DIM if tall else CAMPAIGN_DIM)
    lines += _campaign_text(f"{CAMPAIGN}/card_title_{kind}", 10, text_top + 16, width - 20, 46, font,
                            MISSION_TALL_BLUE if tall else "#FFFFFFFF")
    # (the tall layout's: the objective under the name, as the Xbox's level cards have it; elsewhere none)
    objective_top = text_top + 64
    lines += _campaign_text(f"{CAMPAIGN}/card_objective_{kind}", 10, objective_top, width - 20,
                            max(height - objective_top - 30, 16), "ui\\small_ui", MISSION_TALL_BLUE)
    for name, bitmap in (("card_badge_shape", f"{CAMPAIGN}/badge_shape_{badge}"),
                         ("card_badge", f"{CAMPAIGN}/badges_{badge}")):
        lines += _widget(f"{CAMPAIGN}/{name}_{kind}", [("controller", 1),
                                                        ("top", height - 8 - badge if tall else text_top + 62),
                                                        ("width", badge), ("height", badge), ("bitmap", bitmap)], [])
    # (a mission not beaten on any difficulty says so, in the badges' place,
    # across the card, in the middle as the badges are; in the tall layout,
    # the hardest difficulty it is beaten on, at the card's foot, and nothing
    # where it is beaten on none)
    if tall:
        # (without the map's badges: the hardest it is beaten on in words, over the badges' outlines)
        lines += _campaign_text(f"{CAMPAIGN}/card_unbeaten_{kind}", 10, height - 8 - badge - 20, width - 20, 18,
                                "ui\\small_ui", MISSION_TALL_DIM, align="center")
    else:
        lines += _campaign_text(f"{CAMPAIGN}/card_unbeaten_{kind}", MISSION_UNBEATEN_INSET,
                                text_top + 62 + (badge - 16) // 2, width - 2 * MISSION_UNBEATEN_INSET, 18,
                                "ui\\small_ui", CAMPAIGN_NEW, align="center")
    lines += _level_pictures(f"{CAMPAIGN}/art_{art_w}x{art_h}", art_w, art_h)
    lines += _badge_frames(f"{CAMPAIGN}/badges_{badge}", CAMPAIGN_BADGES_SMALL, badge)
    return lines


# Choose Mission in the tall layout (docs/menu_engine.md, "The tall layout"): the new engine's alone, written by
# _missions_tall_widgets with _MISSIONS_TALL set; its title's words, a <strings> of their own
MISSIONS_TALL_TITLES = f"{CAMPAIGN}/tall_titles"
_MISSIONS_TALL = False
# Choose Mission's sources, a tab each, in campaign_menu.inc's order (CAMPAIGN_SOURCE_HALO, _CUSTOM, _MCC): the
# game's missions, the custom_maps folder's campaign maps, the mcc_maps folder's (its packages' too)
MISSION_SOURCE_TABS = (("tab_halo", "HALO"), ("tab_custom", "CUSTOM"), ("tab_mcc", "MCC"))
MISSION_SOURCES = len(MISSION_SOURCE_TABS)


def _missions_tall_widgets() -> list:
    """Choose Mission's widgets in the tall layout, each that it has otherwise, as <widget> elements' lines
    (tall_widgets): the tall background (its band and footer line edge to edge), its title as words in the band,
    the HALO, CUSTOM and MCC tabs in the band at the right, and the footer's prompts on the bottom line, BACK at the
    left and SELECT (and RESTART beside it) at the right"""
    global _MISSIONS_TALL

    def parsed(lines):
        root = ElementTree.fromstring("<menus>" + "\n".join(lines) + "</menus>")
        return {element.get("name"): element for element in root.iter("widget")}

    classic = parsed(_missions() + _difficulties() + _prompts(CAMPAIGN, "campaign_prompts", [CAMPAIGN_PROMPT_BACK]))
    _MISSIONS_TALL = True
    try:
        # (BACK at the left: its wide layout the left's; the Campaign menu's footer, whose BACK it is too, kept)
        tall = parsed(_missions() + _difficulties() + _prompts(CAMPAIGN, "campaign_prompts",
                                             [(CAMPAIGN_PROMPT_BACK[0], CAMPAIGN_PROMPT_BACK[1], WIDE_MARGIN,
                                               *CAMPAIGN_PROMPT_BACK[3:])]))
    finally:
        _MISSIONS_TALL = False
    tall_foot(tall)
    # (past 16:9, the footer's prompts and the band's tabs to the screen's edges, as the title is)
    for name, dx in ((f"{CAMPAIGN}/prompt_back", -PAST_HALF), (f"{CAMPAIGN}/prompt_play", PAST_HALF),
                     *((f"{CAMPAIGN}/{name}", PAST_HALF) for name, _ in MISSION_SOURCE_TABS),
                     (f"{CAMPAIGN}/source_prompt_previous", PAST_HALF), (f"{CAMPAIGN}/source_prompt_next", PAST_HALF),
                     (f"{CAMPAIGN}/difficulty_mission", -PAST_HALF)):
        if name in tall:
            tall[name].set("past", past(dx))
    lines = []
    for name, element in tall.items():
        if name == f"{CAMPAIGN}/campaign_prompts":
            continue
        if name not in classic or ElementTree.tostring(element) != ElementTree.tostring(classic[name]):
            element.tail = None
            lines.append(ElementTree.tostring(element, encoding="unicode"))
    return lines


def _mission_resume() -> list:
    """Choose Mission's CONTINUE: the saved game's level's picture, CONTINUE over its mission's number and name,
    and its difficulty's badge and name at the right, in the cards' blue; A (or a click) goes on with it, as the
    Campaign menu's CONTINUE did. Shown in the tall layout alone, with a saved game (campaign_menu.inc)"""
    base = CAMPAIGN
    width, height = MISSION_RESUME
    art_w, art_h = MISSION_RESUME_ART
    badge = MISSION_BADGE[MISSION_SMALL][0]
    inset = MISSION_ART_INSET
    # (the words as far from the picture as the badge is from the frame's right)
    margin = 12
    text_x = inset + art_w + margin
    # (in a list of its own, as the cards are in theirs: the pointer over it gives it the focus, lit, and a click
    # presses A on it, as on a card)
    lines = _widget(f"{base}/mission_resume_row", [("type", "column_list"), ("width", width), ("height", height),
                                                   ("flags", "pass_unhandled_to_focused_child")],
                    [f'<child widget="{base}/mission_resume"/>'])
    lines += _widget(f"{base}/mission_resume", [("width", width), ("height", height),
                                               ("bitmap", f"{base}/continue_{width}x{height}")],
                    [*(f'<on event="{event}" run="port campaign continue"/>' for event in ("a", "start")),
                     '<on event="left_mouse" run="mouse emit accept event"/>',
                     *(f'<child widget="{base}/resume_{part}"/>'
                       for part in ("art", "label", "title", "difficulty", "badge"))])
    lines += _widget(f"{base}/resume_art", [("controller", 1), ("left", inset), ("top", (height - art_h) // 2),
                                            ("width", art_w), ("height", art_h),
                                            ("bitmap", f"{base}/art_{art_w}x{art_h}"), ("radius", ART_CORNER_RADIUS)],
                     [])
    lines += _level_pictures(f"{base}/art_{art_w}x{art_h}", art_w, art_h)
    # (CONTINUE and the mission's number over its name; its difficulty's name and badge at the right)
    difficulty_w = 84
    lines += _campaign_text(f"{base}/resume_label", text_x, 6, 240, 16, "ui\\small_ui", MISSION_TALL_DIM,
                            words="CONTINUE")
    lines += _campaign_text(f"{base}/resume_title", text_x, 22,
                            width - text_x - margin - badge - 6 - difficulty_w - 6, 24, CAMPAIGN_TITLE_FONT,
                            MISSION_TALL_BLUE)
    lines += _campaign_text(f"{base}/resume_difficulty", width - margin - badge - 6 - difficulty_w,
                            (height - 18) // 2, difficulty_w, 18, "ui\\small_ui", MISSION_TALL_BLUE, align="right")
    lines += _widget(f"{base}/resume_badge", [("controller", 1), ("left", width - margin - badge),
                                              ("top", (height - badge) // 2), ("width", badge), ("height", badge),
                                              ("bitmap", f"{base}/badges_{badge}")], [])
    return lines


def _missions() -> list:
    """Choose Mission: HALO's, CUSTOM's or MCC's missions (LB and RB, Q and E, or a
    click on its chip), three cards of them in a row between their arrows
    (left and right, the stick, A and D, the arrows, the mouse's wheel, a card
    a notch, or a pointer over a card choose one: menu_functions.c lays the row out, the one chosen larger), a
    dot for each, the panel of the one chosen under them (its name,
    objective, where the player is with it, and the difficulties it has been
    finished on), and the footer's key prompts; A on a card (or SELECT)
    opens the difficulties, or goes on with the saved game in it (RESUME)"""
    base = CAMPAIGN
    tall = _MISSIONS_TALL
    tabs_y = (TALL_BAND - SETTINGS_TAB_HEIGHT) // 2 if tall else 44
    prompts_y = 480 - TALL_FOOTER + (TALL_FOOTER - PART_PROMPT_HEIGHT) // 2 - 1 if tall else 414
    # (the tall layout's footer: BACK at the left margin, SELECT at the right, RESTART beside it)
    select_x = 640 - WIDE_MARGIN - 124 if tall else 388
    back_x = WIDE_MARGIN if tall else 516
    restart_x = select_x - 8 - CAMPAIGN_PROMPT_RESTART[3] if tall else CAMPAIGN_PROMPT_RESTART[2]
    # (CONTINUE FROM... beside BACK, at the left)
    history_x = back_x + 96 + 8 if tall else CAMPAIGN_PROMPT_HISTORY[2]
    lines = _widget(f"{base}/mission_screen", [("width", 640), ("height", 480),
                                               ("flags", "pass_unhandled_to_focused_child"),
                                               ("bitmap", TALL_BACKGROUND if tall else "bitmaps/gradient")],
                    # (B: out of MCC's open mod to its mods first, campaign_menu.inc's campaign_missions_back)
                    ['<on event="b" run="port campaign missions back"/>',
                     '<on event="back" run="port campaign missions back"/>',
                     # (left and right, the arrows, A and D, the stick: the row's, whatever has the focus, the
                     # footer's prompts or the tabs the pointer passed over; up and down none)
                     *(f'<on event="{event}" run="port campaign previous"/>' for event in ("left", "stick_left")),
                     *(f'<on event="{event}" run="port campaign next"/>' for event in ("right", "stick_right")),
                     # (up and down: CONTINUE, the tall layout's with a saved game, and the cards under it)
                     *(f'<on event="{event}" run="port campaign up"/>' for event in ("up", "stick_up")),
                     *(f'<on event="{event}" run="port campaign down"/>' for event in ("down", "stick_down")),
                     '<on event="white" run="port campaign tab previous"/>',
                     '<on event="black" run="port campaign tab next"/>',
                     f'<on event="y" run="port campaign missions restart" open="{base}/restart_screen"/>',
                     '<on event="left_trigger" run="port campaign history" open="screens/checkpoints"/>',
                     f'<child widget="{base}/mission_cards"/>',
                     f'<child widget="{base}/header_missions"/>',
                     f'<child widget="{base}/source_prompt_previous"/>',
                     f'<child widget="{base}/source_prompt_next"/>',
                     f'<child widget="{base}/source_tabs" x="{640 - 28 - MISSION_SOURCES * SETTINGS_TAB_STEP - 26}" '
                     f'y="{tabs_y}"/>',
                     *(f'<child widget="{base}/mission_dot_{index}"/>' for index in range(MISSION_DOTS)),
                     f'<child widget="{base}/mission_empty"/>',
                     f'<child widget="{base}/mission_resume_row" x="{(640 - MISSION_RESUME[0]) // 2}" '
                     f'y="{MISSION_RESUME_TOP}"/>',
                     f'<child widget="{base}/mission_prompts" y="{prompts_y}"/>'])
    lines += _mission_resume()
    if tall:
        lines += tall_title(f"{base}/header_missions", MISSIONS_TALL_TITLES, 0)
    else:
        lines += _widget(f"{base}/header_missions", [("controller", 1), ("left", 35), ("top", 11), ("width", 363),
                                                     ("height", 59), ("bitmap", f"{base}/header_missions"),
                                                     ("wide", WIDE_LEFT)], [])
        lines += _strings(MISSIONS_TALL_TITLES, [TITLES[f"{base}/header_missions"], "CHOOSE DIFFICULTY"])
    tabs_x = 640 - 28 - MISSION_SOURCES * SETTINGS_TAB_STEP - 26
    for name, icon, x in (("previous", "white", tabs_x - SETTINGS_TAB_PROMPT_WIDTH),
                          ("next", "black", tabs_x + (MISSION_SOURCES - 1) * SETTINGS_TAB_STEP + SETTINGS_TAB_LAID + 4)):
        lines += _campaign_text(f"{base}/source_prompt_{name}", x, tabs_y, SETTINGS_TAB_PROMPT_WIDTH, SETTINGS_TAB_HEIGHT,
                                "ui\\small_ui", SETTINGS_BLUE, words=f"%{icon}-button", wide_layout=WIDE_RIGHT,
                                text_y=caps_text_y(SETTINGS_TAB_HEIGHT))
    lines += _widget(f"{base}/source_tabs", [("type", "column_list"), ("width", MISSION_SOURCES * SETTINGS_TAB_STEP),
                                             ("height", SETTINGS_TAB_HEIGHT),
                                             ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                     [f'<child widget="{base}/{name}" x="{index * SETTINGS_TAB_STEP}"/>'
                      for index, name in enumerate(name for name, _ in MISSION_SOURCE_TABS)])
    for name, words in MISSION_SOURCE_TABS:
        lines += _widget(f"{base}/{name}", [("type", "text"), ("controller", 1), ("width", SETTINGS_TAB_LAID),
                                            ("height", SETTINGS_TAB_HEIGHT), ("flags", "keep_ends"),
                                            ("wide", WIDE_RIGHT), ("bitmap", PARTS_TAB), ("text", words),
                                            ("font", "ui\\small_ui"), ("color", SETTINGS_BLUE), ("align", "center"),
                                            ("text_y", caps_text_y(SETTINGS_TAB_HEIGHT))],
                         ['<on event="a" run="port campaign tab"/>', '<on event="start" run="port campaign tab"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>'])
    # (the row: the arrows, then a card of each size in each of its three
    # slots, menu_functions.c showing one of each slot's and placing them)
    arrow_w, arrow_h = MISSION_ARROW
    cards_top = MISSION_TALL_TOP if tall else MISSION_CARDS_TOP
    arrow_y = cards_top + (MISSION_TALL if tall else MISSION_BIG)[1] // 2 - arrow_h // 2
    cards = [f'<child widget="{base}/card_{kind}_{slot}" y="{cards_top}"/>'
             for slot in range(3) for kind in ("big", "small")]
    # (the mouse's wheel steps the row as left and right do, a card a notch:
    # wheel_sideways, ui_widget.c's ui_mouse_wheel_widget)
    lines += _widget(f"{base}/mission_cards", [("type", "column_list"), ("width", 640), ("height", 480),
                                               ("flags", "pass_unhandled_to_focused_child wheel_sideways"),
                                               ("description", f"{base}/mission_panel")],
                     ['<data input="port campaign missions update"/>',
                      '<on event="created" run="port campaign missions init"/>',
                      *(f'<on event="{event}" run="port campaign previous"/>' for event in ("left", "stick_left")),
                      *(f'<on event="{event}" run="port campaign next"/>' for event in ("right", "stick_right")),
                      *cards,
                      f'<child widget="{base}/arrow_previous" x="{mission_arrow_place("left", tall)[0]}" '
                      f'y="{arrow_y}"/>',
                      f'<child widget="{base}/arrow_next" x="{mission_arrow_place("right", tall)[0]}" y="{arrow_y}"/>'])
    for name, side in (("arrow_previous", "left"), ("arrow_next", "right")):
        lines += _widget(f"{base}/{name}", [("width", arrow_w), ("height", arrow_h),
                                            ("bitmap", f"{base}/arrow_{side}"),
                                            ("wide", wide(mission_arrow_place(side, tall)[1]))],
                         [f'<on event="{event}" run="port campaign {name[6:]}"/>' for event in ("a", "start")] +
                         ['<on event="left_mouse" run="mouse emit accept event"/>'])
    for slot in range(3):
        for size, kind in ((MISSION_BIG, "big"), (MISSION_SMALL, "small")):
            lines += _mission_card(MISSION_TALL if tall else size, slot, kind)
    dots_x = 320 - (MISSION_DOTS * MISSION_DOT_STEP) // 2
    for index in range(MISSION_DOTS):
        lines += _widget(f"{base}/mission_dot_{index}", [("controller", 1), ("left", dots_x + MISSION_DOT_STEP * index),
                                                         ("top", MISSION_DOTS_TOP), ("width", MISSION_DOT[0]),
                                                         ("height", MISSION_DOT[1]), ("bitmap", f"{base}/dot")], [])
    # (the panel: the mission's words at its left, BEATEN ON's badges at its
    # right, across a wide screen)
    left, top, width, height = MISSION_PANEL
    spread = wide(-WIDE_HALF, WIDE_EXTRA)
    badge = MISSION_PANEL_BADGE
    step = MISSION_PANEL_BADGE_STEP
    badges_x = left + width - 24 - 4 * step
    panel = [f'<child widget="{base}/{name}"/>' for name in
             ("detail_title", "detail_objective", "detail_status", "detail_status_new")]
    panel += [f'<child widget="{base}/detail_{part}" x="{step * index}"/>' for index in range(4)
              for part in ("badge_shape", "badge", "badge_name")]
    lines += _campaign_text(f"{base}/detail_title", left + 14, top + 4, 276, 22, CAMPAIGN_TITLE_FONT, "#FFFFFFFF",
                            wide_layout=wide(0, WIDE_EXTRA))
    # (the objective under the name on as many lines as it takes, to
    # MISSION_OBJECTIVE_LINES; where the player is with the mission over
    # the badges, which it is about: "Beaten on Heroic.", "Not yet beaten.",
    # a saved game's difficulty)
    # (as wide as there is room before the badges, MISSION_PANEL_TEXT_ROOM
    # short of the first: Keyes's on two lines at 4:3)
    objective_height = (MISSION_OBJECTIVE_LINES - 1) * SMALL_UI_LINE + SMALL_UI_ASCENT + SMALL_UI_DESCENT
    objective_width = badges_x + (step - badge) // 2 - MISSION_PANEL_TEXT_ROOM - (left + 14)
    lines += _campaign_text(f"{base}/detail_objective", left + 14, top + 24, objective_width, objective_height,
                            "ui\\small_ui", SETTINGS_BLUE, wide_layout=wide(0, WIDE_EXTRA))
    lines += _campaign_text(f"{base}/detail_status", badges_x, top + 2, 4 * step, 16, "ui\\small_ui",
                            CAMPAIGN_ACCENT, align="center", wide_layout=wide(WIDE_EXTRA))
    lines += _campaign_text(f"{base}/detail_status_new", badges_x, top + 2, 4 * step, 16, "ui\\small_ui",
                            CAMPAIGN_NEW, align="center", wide_layout=wide(WIDE_EXTRA))
    badge_x = badges_x + (step - badge) // 2
    for name, bitmap in (("detail_badge_shape", f"{base}/badge_shape_{badge}"),
                         ("detail_badge", f"{base}/badges_{badge}")):
        lines += _widget(f"{base}/{name}", [("controller", 1), ("left", badge_x), ("top", top + 18), ("width", badge),
                                            ("height", badge), ("bitmap", bitmap), ("wide", wide(WIDE_EXTRA))], [])
    lines += _campaign_text(f"{base}/detail_badge_name", badges_x - 8, top + 47, step + 16, 16, "ui\\small_ui", CAMPAIGN_DIM,
                            align="center", wide_layout=wide(WIDE_EXTRA))
    lines += _widget(f"{base}/mission_panel", [("controller", 1), ("left", left), ("top", top), ("width", width),
                                               ("height", height), ("bitmap", f"{base}/panel"),
                                               ("wide", spread)], panel)
    lines += _badge_frames(f"{base}/badges_{badge}", CAMPAIGN_BADGES_SMALL, badge)
    # (the row's words while it has no missions: CUSTOM with no maps)
    lines += _campaign_text(f"{base}/mission_empty", 80, 170, 480, 80, "ui\\large_ui", SETTINGS_BLUE, align="center")
    # (the footer: SELECT, or RESUME on the saved game's mission, and BACK)
    lines += _widget(f"{base}/mission_prompts", [("type", "column_list"), ("width", 640),
                                                 ("height", PART_PROMPT_HEIGHT + 4),
                                                 ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                     [f'<child widget="{base}/prompt_select" x="{select_x}" y="1"/>',
                      f'<child widget="{base}/prompt_back" x="{back_x}" y="1"/>',
                      f'<child widget="{base}/{CAMPAIGN_PROMPT_RESTART[0]}" x="{restart_x}" y="1"/>',
                      f'<child widget="{base}/{CAMPAIGN_PROMPT_HISTORY[0]}" x="{history_x}" y="1"/>'])
    lines += _widget(f"{base}/prompt_select", [("type", "text"), ("width", 124), ("height", PART_PROMPT_HEIGHT),
                                               ("wide", prompt_wide(select_x, 124)),
                                               ("past", past(PAST_HALF) if tall else None),
                                               ("bitmap", part_highlight(124, PART_PROMPT_HEIGHT)),
                                               ("font", "ui\\small_ui"), ("color", PART_TEXT), ("text_x", 8),
                                               ("text_y", caps_text_y(PART_PROMPT_HEIGHT))],
                     [*(f'<on event="{event}" run="port campaign choose" open="{base}/difficulty_screen"/>'
                        for event in ("a", "start")),
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    # (RESTART, shown on the saved game's mission: a footer's prompt, as
    # _prompts makes one)
    name, words, x, width, handler = _prompt_fitted(CAMPAIGN_PROMPT_RESTART, 8, False)
    lines += _widget(f"{base}/{name}", [("type", "text"), ("width", width), ("height", PART_PROMPT_HEIGHT),
                                        ("wide", prompt_wide(restart_x if tall else x, width)),
                                        ("past", past(PAST_HALF) if tall else None),
                                        ("bitmap", part_highlight(width, PART_PROMPT_HEIGHT)), ("text", words),
                                        ("font", "ui\\small_ui"), ("color", PART_TEXT), ("text_x", 8),
                                        ("text_y", caps_text_y(PART_PROMPT_HEIGHT))],
                     [handler, handler.replace('event="a"', 'event="start"'),
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    # (CONTINUE FROM..., shown while the profile has kept checkpoints: as RESTART is made, at the left)
    name, words, x, width, handler = _prompt_fitted(CAMPAIGN_PROMPT_HISTORY, 8, False)
    lines += _widget(f"{base}/{name}", [("type", "text"), ("width", width), ("height", PART_PROMPT_HEIGHT),
                                        ("wide", prompt_wide(history_x if tall else x, width)),
                                        ("past", past(-PAST_HALF) if tall else None),
                                        ("bitmap", part_highlight(width, PART_PROMPT_HEIGHT)), ("text", words),
                                        ("font", "ui\\small_ui"), ("color", PART_TEXT), ("text_x", 8),
                                        ("text_y", caps_text_y(PART_PROMPT_HEIGHT))],
                     [handler, handler.replace('event="a"', 'event="start"'),
                      '<on event="left_mouse" run="mouse emit accept event"/>'])
    return lines


def _difficulties() -> list:
    """Choose Difficulty, as the Xbox's: the mission's number and name over
    four cards, each the difficulty's big badge, its name, a line about it
    and BEATEN where the mission has been finished on it; A on one (or PLAY)
    plays the mission on it (the old saved game, if it had another
    difficulty, gone as the Xbox's warned)"""
    base = CAMPAIGN
    tall = _MISSIONS_TALL
    x0, top, step = DIFFICULTY_CARDS
    width, height = DIFFICULTY_CARD
    box, badge = DIFFICULTY_BADGE_BOX, DIFFICULTY_BADGE
    # (the tall layout's, as Choose Mission's: its title's words in the band, the mission's under it, the names in
    # the Xbox's blue, BACK at the left and PLAY at the right on the bottom line)
    prompts_y = 480 - TALL_FOOTER + (TALL_FOOTER - PART_PROMPT_HEIGHT) // 2 - 1 if tall else 414
    lines = _widget(f"{base}/difficulty_screen", [("width", 640), ("height", 480),
                                                  ("flags", "pass_unhandled_to_focused_child"),
                                                  ("bitmap", TALL_BACKGROUND if tall else "bitmaps/gradient")],
                    ['<on event="b" back="true"/>', '<on event="back" back="true"/>',
                     # (left and right, the stick: the cards', whatever has the focus, as Choose Mission's)
                     *(f'<on event="{event}" run="port campaign difficulty previous"/>'
                       for event in ("left", "stick_left")),
                     *(f'<on event="{event}" run="port campaign difficulty next"/>'
                       for event in ("right", "stick_right")),
                     f'<child widget="{base}/difficulty_list"/>',
                     '<child widget="main_menu/difficulty_select/header_choose_difficulty"/>',
                     f'<child widget="{base}/difficulty_mission"/>'])
    lines += _campaign_text(f"{base}/difficulty_mission", WIDE_MARGIN if tall else 44, 52 if tall else 74, 560, 18,
                            "ui\\small_ui", MISSION_TALL_DIM if tall else CAMPAIGN_DIM, wide_layout=WIDE_LEFT)
    if tall:
        lines += tall_title("main_menu/difficulty_select/header_choose_difficulty", MISSIONS_TALL_TITLES, 1)
    cards = [f'<child widget="{base}/difficulty_{index}" x="{x0 + step * index}" y="{top}"/>' for index in range(4)]
    lines += _widget(f"{base}/difficulty_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                                 ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                     ['<data input="port campaign difficulty update"/>',
                      '<on event="created" run="port campaign difficulty init"/>', *cards,
                      f'<child widget="{base}/difficulty_prompts" y="{prompts_y}"/>'])
    grown = (WIDE_EXTRA // 4)
    for index in range(4):
        lines += _widget(f"{base}/difficulty_{index}", [("width", width), ("height", height),
                                                        ("bitmap", f"{base}/difficulty_card"),
                                                        ("wide", wide(-WIDE_HALF + index * grown, grown))],
                         [*(f'<on event="{event}" run="port campaign play"/>' for event in ("a", "start")),
                          '<on event="left_mouse" run="mouse emit accept event"/>',
                          *(f'<child widget="{base}/difficulty_{part}"/>'
                            for part in ("badge_box", "badge_shape", "badge", "name", "blurb", "beaten"))])
    inset = (width - box) // 2
    lines += _widget(f"{base}/difficulty_badge_box", [("controller", 1), ("left", inset), ("top", inset),
                                                      ("width", box), ("height", box),
                                                      ("bitmap", f"{base}/badge_box"), ("wide", wide(grown // 2))], [])
    # (the badge in the middle of its box, across, and over BEATEN's mark,
    # the two in the middle of it, down)
    beaten_w, beaten_h = DIFFICULTY_BEATEN
    badge_at, badge_top = inset + (box - badge) // 2, inset + (box - badge - beaten_h - 2) // 2
    beaten_top = badge_top + badge + 2
    lines += _widget(f"{base}/difficulty_badge_shape", [("controller", 1), ("left", badge_at), ("top", badge_top),
                                                        ("width", badge), ("height", badge),
                                                        ("bitmap", f"{base}/badge_shape_{badge}"),
                                                        ("wide", wide(grown // 2))], [])
    # (each card's badge its own frame of ui.map's difficulty_options: x is
    # the card's index, which menu_functions.c reads back as the frame)
    lines += _widget(f"{base}/difficulty_badge", [("controller", 1), ("left", badge_at), ("top", badge_top),
                                                  ("width", badge), ("height", badge),
                                                  ("bitmap", f"{base}/difficulty_badges"),
                                                  ("wide", wide(grown // 2))], [])
    lines += _widget(f"{base}/difficulty_name", [("type", "text"), ("controller", 1), ("left", 10),
                                                 ("top", inset + box + 10), ("width", width - 20), ("height", 24),
                                                 ("string_list", "main_menu/difficulty_select/difficulty_options"),
                                                 ("font", "ui\\large_ui"),
                                                 ("color", MISSION_TALL_BLUE if tall else "#FFFFFFFF"),
                                                 ("wide", wide(0, grown)), ("text_flags", "no_focus_test")], [])
    lines += _campaign_text(f"{base}/difficulty_blurb", 10, inset + box + 36, width - 14, height - inset - box - 44,
                            "ui\\small_ui", SETTINGS_BLUE, wide_layout=wide(0, grown))
    lines += _widget(f"{base}/difficulty_beaten", [("type", "text"), ("controller", 1),
                                                   ("left", inset + (box - beaten_w) // 2), ("top", beaten_top),
                                                   ("width", beaten_w), ("wide", wide(grown // 2)),
                                                   ("height", beaten_h), ("bitmap", f"{base}/beaten"),
                                                   ("text", "BEATEN"), ("text_y", caps_text_y(beaten_h)),
                                                   ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"),
                                                   ("align", "center"), ("text_flags", "no_focus_test")], [])
    lines += _badge_frames(f"{base}/difficulty_badges", CAMPAIGN_BADGES, badge, DIFFICULTY_BADGE_SPAN)
    lines += _strings(f"{base}/difficulty_blurbs", DIFFICULTY_BLURBS)
    lines += _prompts(base, "difficulty_prompts",
                      [("prompt_play", "%a-button PLAY", 640 - WIDE_MARGIN - 124 if tall else 388, 124,
                        '<on event="a" run="port campaign play"/>'),
                       (CAMPAIGN_PROMPT_BACK[0], CAMPAIGN_PROMPT_BACK[1], WIDE_MARGIN if tall else CAMPAIGN_PROMPT_BACK[2],
                        *CAMPAIGN_PROMPT_BACK[3:])], defined=("prompt_back",))
    return lines


# ---------- the model (docs/menu_engine.md): the settings screens as what
# they mean, for the menu engine (display.menu_engine "new"), beside the
# widgets the files above flatten them into. Each row by its key (its
# widgets op_<key>, <key>_label, ...), its kind, label, help and note, its
# choices or slider, and when it is there; and the geometry the rows are
# laid out by. Written to port/assets/menus/model/settings.xml.
MODEL_FILE = "model/settings.xml"


def _model_row_kind(key: str, setting, choices) -> str:
    """a Settings row's kind, as _settings_page builds its widgets"""
    if key in CONTROL_COMMAND_ROWS:
        return "binding"
    if setting and isinstance(choices, Slider):
        return "slider"
    if setting or isinstance(choices, list):
        return "choice"
    if key in SETTINGS_STEPPED_ROWS:
        return "stepped"
    if key in SETTINGS_STATUS_ROWS:
        return "status"
    return "link"


def _model_element(name: str, pairs: list, inner: list = (), depth: int = 2) -> list:
    tabs = "\t" * depth
    if not inner:
        return [f"{tabs}<{name}{attributes(pairs)}/>"]
    return [f"{tabs}<{name}{attributes(pairs)}>", *inner, f"{tabs}</{name}>"]


def _model_row_inner(help_text, choices) -> list:
    """a row's help and its note (after a "|"), and its choices or stops"""
    words, _, note = (help_text or "").partition("|")
    lines = [f"\t\t\t<help>{escape(words)}</help>"] if words else []
    lines += [f"\t\t\t<note>{escape(note)}</note>"] if note else []
    if isinstance(choices, Slider):
        lines += [f"\t\t\t<stop{attributes([('shown', shown), ('value', value)])}/>" for shown, value in choices.stops]
    elif isinstance(choices, list):
        lines += [f"\t\t\t<choice{attributes([('shown', shown), ('value', value)])}/>" for shown, value in choices]
    return lines


def _model_slider(choices) -> list:
    if not isinstance(choices, Slider):
        return []
    return [("least", f"{choices.least:g}"), ("most", f"{choices.most:g}"), ("step", f"{choices.step:g}"),
            ("typed_least", f"{choices.typed_least:g}"), ("typed_most", f"{choices.typed_most:g}"),
            ("whole", "true" if choices.whole else None), ("curve", choices.curve or None),
            ("unit", choices.unit or None)]


def _model_page(folder: str, page: dict) -> list:
    """a tab's or a page's screen: its rows under their sections, its buttons;
    each row with the way to it (its crumb: a tab's section's, a page's own)
    and the other words a search finds it by (SETTINGS_SEARCH)"""
    base = f"{PE}/{folder}"
    tab = "tab" in page
    kind = "tab" if tab else "page"
    inner = [f"\t\t<about>{escape(page['about'])}</about>"] if page.get("about") else []
    crumbs, synonyms = settings_crumbs(), settings_search_synonyms()
    crumb = crumbs[folder]
    for index, entry in enumerate(page["rows"]):
        if entry[0] == SECTION:
            inner += _model_element("section", [("key", f"section_{index}"), ("title", entry[1]),
                                                ("when", _settings_platform(page["rows"], index))])
            crumb = f"{crumbs[folder]} › {entry[1]}" if tab else crumbs[folder]
            continue
        label, setting, choices, help_text, platform, *named = entry
        key = named[0] if named else setting.split(".", 1)[1] if setting else \
            re.sub(r"[^a-z0-9]+", "_", label.lower()).strip("_")
        row_kind = _model_row_kind(key, setting, choices)
        pairs = [("key", key), ("kind", row_kind), ("setting", setting), ("label", label),
                 ("crumb", crumb), ("search", " ".join(synonyms.get(f"{folder}:{key}", [])) or None),
                 ("search_choices", settings_search_choices(choices)),
                 ("when", _settings_row_when(key, setting, platform)), ("enabled", SETTINGS_ROW_ENABLED.get(key)),
                 ("open", choices if isinstance(choices, str) else None),
                 ("run", named[1] if len(named) > 1 else None),
                 ("same_place", "true" if key in SETTINGS_SAME_PLACE or setting == "display.window_size" else None),
                 ("not_in_vr", "true" if key in SETTINGS_NOT_IN_VR else None),
                 ("restart", "true" if setting in SETTINGS_RESTART else None),
                 ("named", "true" if key in SETTINGS_NAMED_ROWS else None),
                 ("status", "true" if key in SETTINGS_STATUS_ROWS and row_kind != "status" else None),
                 *_model_slider(choices)]
        inner += _model_element("row", pairs, _model_row_inner(help_text, choices))
    runs = (("defaults", "port settings defaults"), ("ok", "port settings ok" if tab else "port settings keep"),
            ("cancel", "port settings cancel" if tab else "port settings page cancel"))
    for index, (button, run) in enumerate(runs):
        inner += _model_element("button", [("key", f"button_{button}"), ("kind", button), ("run", run),
                                           ("help", SETTINGS_BUTTON_HELP[kind][index])])
    return _model_element("screen", [("name", f"{base}/{page['screen']}"), ("kind", "settings"), ("layout", kind),
                                     ("geometry", SETTINGS_TALL.name),
                                     ("tab", page.get("tab")), ("title", page.get("title")),
                                     ("profile", "true" if page.get("profile") else None)], inner, 1)


def _model_option_screen(folder: str, spec: dict) -> list:
    """a screen of option rows (VR Setup's): its rows, the spacing apart"""
    base = f"{PE}/{folder}"
    same_place = spec.get("same_place", ())
    inner = []
    for label, setting, choices, help_text, platform, *named in spec["rows"]:
        if setting is None:
            key, row_kind, opens = choices.rsplit("/", 1)[1], "link", choices
        else:
            key, row_kind, opens = named[0] if named else setting.split(".", 1)[1], "choice", None
        inner += _model_element("row", [("key", key), ("kind", row_kind), ("setting", setting), ("label", label),
                                        ("when", platform), ("open", opens),
                                        ("same_place", "true" if setting in same_place or key in same_place else None)],
                                _model_row_inner(help_text, choices))
    for label, category_folder, help_text, *category_platform in spec.get("categories", ()):
        target = f"{PE}/{category_folder}/{SCREENS[category_folder]['screen']}"
        inner += _model_element("row", [("key", category_folder.rsplit("/", 1)[-1]), ("kind", "link"),
                                        ("label", label),
                                        ("when", category_platform[0] if category_platform else None),
                                        ("open", target)], _model_row_inner(help_text, None))
    return _model_element("screen", [("name", f"{base}/{spec['screen']}"), ("kind", "settings"),
                                     ("layout", "options"), ("spacing", spec.get("spacing", OPTION_ROW_PITCH)),
                                     ("platform_places", "true" if spec.get("platform_places") else None)], inner, 1)


def _model_search() -> list:
    """the search's screen (SETTINGS_SEARCH): its words for the panel, the
    places that are not Settings' that words find (each a hint row: its words,
    and what the search says for them), and its buttons"""
    inner = [f"\t\t<about>{escape(SEARCH_ABOUT)}</about>"]
    for index, (words, text) in enumerate(SETTINGS_SEARCH_ELSEWHERE):
        inner += _model_element("row", [("key", f"hint_{index}"), ("kind", "hint"), ("label", words)],
                                [f"\t\t\t<help>{escape(text)}</help>"])
    for index, button in enumerate(("ok", "back")):
        inner += _model_element("button", [("key", f"button_{button}"), ("kind", button),
                                           ("run", "port settings keep" if button == "ok" else
                                            "port settings search back"),
                                           ("help", SEARCH_BUTTON_HELP[index])])
    return _model_element("screen", [("name", SETTINGS_SEARCH_SCREEN), ("kind", "settings"), ("layout", "search"),
                                     ("geometry", SETTINGS_TALL.name), ("title", "SEARCH")], inner, 1)


# ---------- the GOAT Settings screen's tabs (display.goat_menus; screens/goat_settings.xml, menu_functions.c's
# goat_settings.inc): each tab Settings' own rows, gathered from its pages' sections (a page's folder in PAGES, its
# section's title or None for all of them), each row by its page's screen and its key, its label, help, choices and
# conditions the page's own (its row in model/settings.xml). A row that opens a page whose rows the tab lists is
# left out; a link of a tab's own (its words and the screen it opens) follows them. Or a section listed: its title
# and its rows in order, each (page's folder, row's key) or (folder, key, the tab's own label for it). Written to
# port/assets/menus/model/goat_settings.xml
GOAT_MODEL_FILE = "model/goat_settings.xml"
GOAT_TABS = [
    ("DISPLAY", [("SCREEN", [("video_settings", "mode", "DISPLAY MODE"), ("video_settings/frame_rate", "monitor"),
                             ("video_settings", "resolution"), ("video_settings", "window_size"),
                             ("video_settings", "refresh_rate"), ("video_settings", "orientation"),
                             ("video_settings/screen_layout", "picture_position"),
                             ("video_settings/screen_layout", "picture_shape"),
                             ("video_settings/screen_layout", "frame_style"), ("video_settings", "safe_area")]),
                 ("PICTURE", [("video_settings/brightness", "gamma", "BRIGHTNESS"),
                              ("video_settings/brightness", "output_depth"), ("video_settings/brightness", "hdr")]),
                 ("HDR CALIBRATION", [("video_settings/brightness", "hdr_display"), ("video_settings/brightness", "hdr_mode"),
                          ("video_settings/brightness", "hdr_paper_white_nits"),
                          ("video_settings/brightness", "hdr_ui_nits"), ("video_settings/brightness", "hdr_sdr_curve"),
                          ("video_settings/brightness", "hdr_peak_nits"), ("video_settings/brightness", "hdr_gamut"),
                          ("video_settings/brightness", "hdr_highlight_boost")]),
                 ("FRAME RATE", [("video_settings/frame_rate", "vsync"), ("video_settings/frame_rate", "vrr"),
                                 ("video_settings/frame_rate", "vrr_cap_margin"),
                                 ("video_settings/frame_rate", "max_fps", "FRAME RATE LIMIT"),
                                 ("video_settings/frame_rate", "menu_max_fps", "MENU FRAME LIMIT"),
                                 ("video_settings/frame_rate", "low_latency")])], []),
    ("GRAPHICS", [("QUALITY", [("video_settings", "graphics", "GRAPHICS PRESET"),
                               ("video_settings/advanced", "render_resolution"),
                               ("video_settings/advanced", "render_resolution_metalfx"),
                               ("video_settings/advanced", "render_resolution_dlss"),
                               ("video_settings/frame_rate", "temporal_aa"),
                               ("video_settings/frame_rate", "temporal_aa_dlss"),
                               ("video_settings/frame_rate", "temporal_aa_metalfx"),
                               ("video_settings/frame_rate", "temporal_aa_dlss_get"),
                               ("video_settings/frame_rate", "temporal_aa_sharpness", "UPSCALER SHARPNESS"),
                               ("video_settings/frame_rate", "frame_generation"),
                               ("video_settings/frame_rate", "dynamic_resolution"),
                               ("video_settings", "battery_saver"), ("video_settings/advanced", "gpu"),
                               ("video_settings", "experimental")]),
                  ("DETAIL", [("video_settings/advanced", "anti_aliasing"),
                              ("video_settings/advanced", "anti_aliasing_android"),
                              ("video_settings/advanced", "anti_aliasing_msaa"),
                              ("video_settings/advanced", "anisotropic_filtering"),
                              ("video_settings/advanced", "model_detail"),
                              ("video_settings/first_person", "draw_distance"),
                              ("video_settings/brightness", "soft_particles"),
                              ("video_settings/advanced", "hd_effects"),
                              ("video_settings/advanced", "alpha_coverage")]),
                  ("LIGHTING", [("video_settings/advanced", "shadow_resolution"),
                                ("video_settings/frame_rate", "shadows"),
                                ("video_settings/advanced", "contact_shadows"),
                                ("video_settings/advanced", "per_pixel_lighting", "PER-PIXEL LIGHTING"),
                                ("video_settings/advanced", "smooth_lightmaps"),
                                ("video_settings/advanced", "dynamic_lights"),
                                ("video_settings/advanced", "ambient_occlusion")]),
                  ("MOTION", [("video_settings/advanced", "interpolation"),
                              ("network_setup/gameplay", "sim_rate", "GAME TICK RATE"),
                              ("network_setup/gameplay", "enhanced_animations", "ENHANCED ANIMATIONS"),
                              ("network_setup/gameplay", "ragdolls")]),
                  ("LOADING", [("video_settings/advanced", "prepare_shaders")]),
                  ("PERFORMANCE", [("video_settings/frame_rate/performance_tools", "perf_overlay"),
                                   ("video_settings/frame_rate/performance_tools", "perf_overlay_corner")]),
                  ("TIMINGS", [("video_settings/frame_rate/performance_tools", "timings"),
                               ("video_settings/frame_rate/performance_tools", "demo_perf_log")]),
                  ("BENCHMARK", [("video_settings/frame_rate/performance_tools", "benchmark_pacing"),
                                 ("video_settings/frame_rate/performance_tools", "benchmark_map"),
                                 ("video_settings/frame_rate/performance_tools", "benchmark_bots"),
                                 ("video_settings/frame_rate/performance_tools", "benchmark_player"),
                                 ("video_settings/frame_rate/performance_tools", "benchmark"),
                                 ("video_settings/frame_rate/performance_tools", "stress_test")]),
                  # (then the rest of the pages' rows, under their own headings)
                  ("video_settings", None), ("video_settings/advanced", None), ("video_settings/frame_rate", None)],
     []),
    ("AUDIO", [("VOLUME", [("audio_settings", "enabled", "ALL SOUND"), ("audio_settings", "volume"),
                           ("audio_settings", "music_volume"), ("audio_settings", "dialogue_volume"),
                           ("audio_settings", "effects_volume"),
                           ("audio_settings/voice_chat", "voice_volume", "VOICE CHAT VOLUME"),
                           ("audio_settings", "background_volume", "UNFOCUSED VOLUME"),
                           ("audio_settings/advanced_audio", "menu_sounds"), ("audio_settings", "propagation"),
                           ("audio_settings", "listening_mode")]),
               ("OUTPUT", [("audio_settings", "output_device"), ("audio_settings", "channels", "SPEAKERS"),
                           ("audio_settings", "spatial"),
                           ("audio_settings", "reverb")]),
               ("SOUND ENGINE", [("audio_settings/advanced_audio", "stereo_spread"),
                                 ("audio_settings/advanced_audio", "resampler"),
                                 ("audio_settings/advanced_audio", "doppler"),
                                 ("audio_settings/advanced_audio", "buffer_frames")]),
               ("MULTIPLAYER", [("audio_settings/voice_chat", "voice_chat"),
                                ("audio_settings/voice_chat", "input_device", "MICROPHONE"),
                                ("audio_settings/voice_chat", "hit_sounds"),
                                ("audio_settings/voice_chat", "allow_hit_sounds")]),
               ("audio_settings", None), ("audio_settings/advanced_audio", None)], []),
    ("CONTROLS", [("MOUSE", [("mouse_settings", "mouse_sensitivity", "MOUSE SENSITIVITY"),
                             ("mouse_settings", "mouse_vertical_sensitivity"),
                             ("mouse_settings", "zoom_sensitivity", "ZOOM SENSITIVITY"),
                             ("mouse_settings", "invert_mouse"), ("mouse_settings", "mouse_aim_assist", "AIM ASSIST"),
                             ("mouse_settings", "direct_camera")]),
                  ("CONTROLLER", [("gamepad_setup", "look_sensitivity"), ("gamepad_setup", "look_vertical_sensitivity"),
                                  ("gamepad_setup", "invert_look"), ("gamepad_setup/gyro", "invert_look_horizontal"),
                                  ("gamepad_setup", "flight_inversion"), ("gamepad_setup", "autocenter"),
                                  ("gamepad_setup/gyro", "aim_style"), ("gamepad_setup", "vibration"),
                                  ("gamepad_setup", "rumble_strength", "VIBRATION STRENGTH"),
                                  ("gamepad_setup/gyro", "trigger_resistance")]),
                  ("MOVEMENT", [("mouse_settings", "crouch"), ("mouse_settings", "crouch_walk"),
                                ("controls_setup", "walk"), ("controls_setup", "walk_speed")]),
                  ("TOUCH", [("mouse_settings", "touch_crouch"), ("mouse_settings", "touch_controls"),
                             ("mouse_settings", "touch_captions"), ("mouse_settings", "touch_aim_assist")]),
                  ("KEYS", [("mouse_settings", "key_bindings")]),
                  ("PRESETS", [("gamepad_setup", "button_preset"), ("gamepad_setup", "joystick_preset")]),
                  ("ACTIONS", [("gamepad_setup", "button_remapping")]),
                  ("SHARE", [("gamepad_setup/button_remapping/controller_layouts", "controller_layout_bindings"),
                             ("gamepad_setup/button_remapping/controller_layouts", "layout_export")]),
                  ("BUTTON PICTURES", [("gamepad_setup/button_remapping", "controller_buttons"),
                                       ("gamepad_setup/button_remapping", "controller_layouts")]),
                  ("DEAD ZONES", [("gamepad_setup/dead_zones", "left_stick_dead_zone", "LEFT INNER"),
                                  ("gamepad_setup/dead_zones", "right_stick_dead_zone", "RIGHT INNER"),
                                  ("gamepad_setup/dead_zones", "left_stick_outer_dead_zone", "LEFT OUTER"),
                                  ("gamepad_setup/dead_zones", "right_stick_outer_dead_zone", "RIGHT OUTER"),
                                  ("gamepad_setup/dead_zones", "look_dead_zone_shape", "LOOK STICK SHAPE")]),
                  ("LOOK RESPONSE", [("gamepad_setup/dead_zones", "stick_zoom_sensitivity"),
                                     ("gamepad_setup/dead_zones", "look_acceleration_strength"),
                                     ("gamepad_setup/dead_zones", "look_acceleration_time"),
                                     ("gamepad_setup/dead_zones", "modern_aim_acceleration_angle"),
                                     ("gamepad_setup/dead_zones", "modern_aim_acceleration_threshold"),
                                     ("gamepad_setup/gyro", "flick_stick"),
                                     ("gamepad_setup/gyro", "flick_stick_time")]),
                  ("GYRO", [("gamepad_setup/gyro", "gyro_found"), ("gamepad_setup/gyro", "gyro_aim"),
                            ("gamepad_setup/gyro", "gyro_button"), ("gamepad_setup/gyro", "gyro_sensitivity"),
                            ("gamepad_setup/gyro", "touch_gyro_sensitivity"),
                            ("gamepad_setup/gyro", "gyro_vertical_sensitivity"),
                            ("gamepad_setup/gyro", "touch_gyro_vertical_sensitivity"),
                            ("gamepad_setup/gyro", "gyro_space"), ("gamepad_setup/gyro", "gyro_smoothing"),
                            ("gamepad_setup/gyro", "touch_gyro_smoothing"), ("gamepad_setup/gyro", "gyro_calibrate")]),
                  ("BUTTON ICONS", [("mouse_settings", "button_prompts"),
                                    ("gamepad_setup/button_remapping/controller_buttons", "auto_button_detection",
                                     "AUTO-DETECT ICONS"),
                                    ("interface_settings", "hud_button_style", "ICON STYLE"),
                                    ("gamepad_setup/button_remapping/controller_buttons", "hud_button_style_xbox",
                                     "XBOX ICONS"),
                                    ("gamepad_setup/button_remapping/controller_buttons", "hud_button_style_ps",
                                     "PLAYSTATION ICONS"),
                                    ("gamepad_setup/button_remapping/controller_buttons", "hud_button_style_switch",
                                     "SWITCH ICONS"),
                                    ("gamepad_setup/button_remapping/controller_buttons", "hud_bumper_style",
                                     "BUMPER ICONS")]),
                  ("DEVICES", [("gamepad_setup/button_remapping/controller_buttons", "playstation_kernel_driver")]),
                  ("mouse_settings", None), ("gamepad_setup", None), ("gamepad_setup/dead_zones", None),
                  ("gamepad_setup/button_remapping/controller_layouts", "SHARE")], []),
    ("GAMEPLAY", [("VIEW", [("video_settings", "fov"),
                            ("video_settings/first_person", "vehicle_fov", "VEHICLE FOV"),
                            ("video_settings/first_person", "scale_scoped_fov", "SCOPED FOV SCALING"),
                            ("video_settings/first_person", "panini"),
                            ("video_settings/first_person", "panini_vertical"),
                            ("video_settings/first_person", "passenger_third_person"),
                            ("video_settings/first_person/weapon_body", "first_person_legs", "SHOW LEGS"),
                            ("video_settings/first_person/weapon_body", "viewmodel_visible", "SHOW WEAPON"),
                            ("video_settings/first_person/weapon_body", "viewmodel_fov", "WEAPON FOV")]),
                  ("ALL WEAPONS", [("video_settings/first_person/weapon_position", key) for key in
                                   ("viewmodel_offset_x", "viewmodel_offset_y", "viewmodel_offset_z", "viewmodel_pitch",
                                    "viewmodel_yaw", "viewmodel_roll")]),
                  ("THIS WEAPON", [("video_settings/first_person/weapon_position", key) for key in
                                   ("viewmodel_weapon_x", "viewmodel_weapon_y", "viewmodel_weapon_z",
                                    "viewmodel_weapon_pitch", "viewmodel_weapon_yaw", "viewmodel_weapon_roll",
                                    "viewmodel_weapon_reset")]),
                  ("SHIELDS", [("video_settings/first_person/weapon_body", "viewmodel_shield"),
                               ("video_settings/first_person/weapon_body", "shield_color"),
                               ("video_settings/first_person/weapon_body", "overshield_effect", "OVERSHIELD EFFECT"),
                               ("video_settings/first_person/weapon_body", "overshield_layer_color"),
                               ("video_settings/advanced", "shield_glow"),
                               ("video_settings/advanced", "shield_glow_intensity", "SHIELD GLOW LEVEL")]),
                  ("HUD", [("interface_settings", "high_res_hud"), ("video_settings", "high_res_text"),
                           ("video_settings/first_person", "lowered_reticle"),
                           ("video_settings/first_person", "lowered_reticle_amount", "RETICLE HEIGHT"),
                           ("video_settings/first_person", "headshot_indicator"),
                           ("video_settings/first_person", "allow_headshot_indicator"),
                           ("gamepad_setup", "ingame_help"), ("interface_settings", "hide_hud")]),
                  ("RULES", [("network_setup/gameplay", "auto_pickup"), ("network_setup/gameplay", "vehicle_hijack"),
                             ("network_setup/gameplay", "spartan_link"),
                             ("network_setup/gameplay", "spectate_on_death", "DEATH CAMERA")]),
                  ("NAMES AND SCORES", [("interface_settings", "player_names"),
                                        ("interface_settings", "player_name_scale"),
                                        ("interface_settings", "scoreboard_team_layout", "SCOREBOARD LAYOUT"),
                                        ("interface_settings", "scoreboard_background")]),
                  ("CHAT AND FEED", [("interface_settings", "text_chat"),
                                     ("interface_settings", "chat_style", "CHAT STYLE"),
                                     ("interface_settings/spartan_link", "spartan_link_shown", "LINK FEED"),
                                     ("interface_settings/spartan_link", "spartan_link", "LINK FEED SIZE"),
                                     ("interface_settings/spartan_link", "spartan_link_position"),
                                     ("interface_settings/spartan_link", "spartan_link_stats")]),
                  ("STREAMER MODE", [("interface_settings/streamer_mode", key) for key in
                                     ("enabled", "slurs", "swearing", "insults")]),
                  ("SPEEDRUN", [("interface_settings/streaming", key) for key in
                                ("match_timer", "practice_keys", "state_file", "input_display")]),
                  ("REPLAYS", [("interface_settings/streaming", key) for key in
                               ("demo_record", "keep_count", "keep_megabytes", "clip_seconds")]),
                  ("video_settings/first_person", None), ("interface_settings", None),
                  ("interface_settings/campaign", None)], []),
    ("ACCESS", [("SUBTITLES", [("audio_settings/advanced_audio", "subtitles"),
                               ("audio_settings/advanced_audio", "subtitles_language"),
                               ("audio_settings/advanced_audio", "subtitles_plate")]),
                ("VISION", [("audio_settings/advanced_audio", "color_filter"),
                            ("audio_settings/advanced_audio", "color_filter_strength")]),
                ("MOTION", [("mouse_settings", "menu_fade")])], []),
    ("SYSTEM", [("LANGUAGE", [("profile_settings", "menu_language"), ("profile_settings", "keyboard_layout"),
                              ("profile_settings", "game_language")]),
                ("MENUS", [("mouse_settings", "menu_cursor"), ("mouse_settings", "menu_scroll_speed"),
                           ("mouse_settings", "menu_smooth_scroll"), ("mouse_settings", "menus", "MENU STYLE"),
                           ("mouse_settings", "menu_pictures"),
                           ("video_settings/frame_rate", "movies")]),
                ("MAPS AND MODS", [("network_setup/mcc_packages", "workshop_maps", "STEAM WORKSHOP MAPS"),
                                   ("network_setup/mcc_packages", "mcc_campaigns", "MCC CAMPAIGNS"),
                                   ("network_setup/mcc_packages", "mcc_collections"),
                                   ("profile_settings", "custom_edition"),
                                   ("profile_settings", "map_cache_megabytes", "MAP CACHE SIZE"),
                                   ("profile_settings", "clear_caches")]),
                ("ABOUT", [("profile_settings", "about"), ("profile_settings", "licenses"),
                           ("profile_settings", "report"),
                           ("profile_settings", "safe_graphics_offer", "SAFE GRAPHICS OFFER")]),
                ("CONSOLE", [("profile_settings", "console_log")]),
                ("profile_settings", None), ("network_setup/mcc_packages", None), ("mods_settings", None)],
     [("ONLINE", "network_setup")]),
    # (#1731's C1: pre-PR Settings' VR tab, VR's page whole; goat_settings.inc shows it only in the headset)
    ("VR", [("vr_settings", None)], []),
]
# (a tab's bind rows, after a section's rows (by its title): every action of Key Bindings' page, or of Button
# Remapping's, a row of its own under its group's heading, beside the row that opens that page, which stays. Each
# is one row of kind "bind" here, its key saying which (goat_settings.inc's goat_bind_list), opening that page)
# A GOAT tab's own help for a row (folder, key), where the stock page's would mislead on the tab (it names a page the
# tab does not have) or leaves out what the tab's layout no longer shows beside it; the ref row's help=, which GOAT
# Settings shows in place of the page row's
GOAT_HELP = {
    ("video_settings", "mode"):
        "How the game takes the screen. Fullscreen sets the display to the game's resolution. Borderless is a window as "
        "big as the screen that other windows can open over. Windowed is a window you move and resize. F11 switches "
        "between the window and the fullscreen kind set here.",
    ("video_settings/frame_rate", "vsync"):
        "Waits for the display's next refresh before showing each frame. The picture never tears, and the frame rate "
        "stays at or under the refresh rate. With Low Latency it adds almost no input lag. It is on in the Steam Deck's "
        "Game Mode.",
    ("video_settings/frame_rate", "max_fps"):
        "The most frames the game draws each second while VSync is off. Auto is twice the display's refresh rate. More "
        "frames feel smoother and use more power; Unlimited draws as fast as it can.",
    ("video_settings/advanced", "anti_aliasing"):
        "Smooths jagged edges. FXAA and SMAA cost little; MSAA is sharper and costs more of the graphics card.",
    ("video_settings/advanced", "anti_aliasing_android"):
        "Smooths jagged edges. FXAA and SMAA cost little; MSAA is sharper and costs more of the graphics card.",
}


# (a section a GOAT tab shows as one row opening a page of its rows, as pre-PR Settings' HDR CALIBRATION
# sub-page under PICTURE: page="true" on its model section, which menu_model.c's model_row must know)
GOAT_SECTION_PAGES = {"HDR CALIBRATION"}

# (sections a GOAT tab shows on one page, opened from one row, as pre-PR Settings' sub-pages (its settings_spec rows'
# submenu): by tab, the page's title and its sections, which must follow each other; the page a section of its own
# (page="true") before them, each of them inside="true", which menu_model.c's model_row must know)
GOAT_SECTION_GROUPS = {"GRAPHICS": {"ADVANCED GRAPHICS": ("DETAIL", "LIGHTING", "MOTION", "LOADING"),
                                    "PERFORMANCE TOOLS": ("TIMINGS", "BENCHMARK")},
                       "CONTROLS": {"KEY BINDINGS": ("KEYS",),
                                    "BUTTON MAPPING": ("PRESETS", "ACTIONS", "SHARE", "BUTTON PICTURES"),
                                    "STICK TUNING": ("DEAD ZONES", "LOOK RESPONSE"),
                                    "GYRO AIM": ("GYRO",),
                                    "CONTROLLERS": ("BUTTON ICONS", "DEVICES")},
                       "VR": {"HANDLING": ("WEAPONS", "VEHICLES"), "HUD AND VISOR": ("HUD", "VISOR", "MENUS")}}


def goat_help(folder: str, key: str):
    """a row's help as a GOAT tab gives it (GOAT_HELP), else None: the page row's is shown"""
    return GOAT_HELP.get((folder, key))


GOAT_BINDS = {
    "CONTROLS": {"KEYS": ("keys", "KEY BINDINGS", KEY_BINDINGS),
                 "ACTIONS": ("buttons", "BUTTON REMAPPING", BUTTON_REMAPPING)},
}


def _page_row_key(entry) -> str:
    """a PAGES row's key, as _model_page names it"""
    label, setting, _choices, _help, _platform, *named = entry
    return named[0] if named else setting.split(".", 1)[1] if setting else \
        re.sub(r"[^a-z0-9]+", "_", label.lower()).strip("_")


def _goat_page_title(folder: str) -> str:
    """a page's title, as the link to it is labelled ("ADVANCED GRAPHICS", its " ›" dropped)"""
    screen = f"{PE}/{folder}/{PAGES[folder]['screen']}"
    for page in PAGES.values():
        for entry in page["rows"]:
            if entry[0] != SECTION and entry[1] is None and entry[2] == screen:
                return entry[0].replace("›", "").strip()
    return folder.rsplit("/", 1)[-1].replace("_", " ").upper()


def goat_listed(section) -> bool:
    """whether a GOAT tab's section lists its rows (its title, then its rows), not a page's gathered"""
    return isinstance(section[1], list)


def goat_section_folders(section) -> list:
    """the pages' folders a GOAT tab's section takes rows from"""
    return [row[0] for row in section[1]] if goat_listed(section) else [section[0]]


def goat_tab_rows(sections: list) -> list:
    """a GOAT tab's sections, each its title and its rows' (screen, key, label: the tab's own or None) in the order
    their pages have them, or a listed section's in its own (a title two sections share one section)"""
    screens = {f"{PE}/{folder}/{PAGES[folder]['screen']}" for _, tab_sections, _ in GOAT_TABS
               for section in tab_sections for folder in goat_section_folders(section)}
    # (a row a section lists, on any tab, is not gathered again)
    taken = {(folder, row[1]) for _, tab_sections, _ in GOAT_TABS for section in tab_sections
             if goat_listed(section) for row in section[1] for folder in row[:1]}
    out = {}
    for section in sections:
        if goat_listed(section):
            rows = out.setdefault(section[0], [])
            for folder, key, *label in section[1]:
                rows.append((f"{PE}/{folder}/{PAGES[folder]['screen']}", key, label[0] if label else None))
            continue
        folder, wanted = section
        screen = f"{PE}/{folder}/{PAGES[folder]['screen']}"
        # (a page gathered whole: its rows before its first heading go under one named for the page, as the link to
        # it is labelled, so that none is left off)
        rows = out.setdefault(_goat_page_title(folder), []) if wanted is None else None
        seen = set()
        for entry in PAGES[folder]["rows"]:
            if entry[0] == SECTION:
                rows = out.setdefault(entry[1], []) if wanted in (None, entry[1]) else None
                continue
            key = _page_row_key(entry)
            opens = entry[2] if isinstance(entry[2], str) else None
            if rows is None or key in seen or (opens and opens in screens) or (folder, key) in taken:
                continue
            seen.add(key)
            rows.append((screen, key, None))
    return [(title, rows) for title, rows in out.items() if rows]


def goat_bind_rows(tab: str) -> set:
    """the rows a GOAT tab's bind rows stand for (GOAT_BINDS): on each bind's page, its rows that neither set a
    setting nor open a page (its actions, its SHOW and PLAYER), each (screen, key)"""
    out = set()
    for _key, _label, (folder, screen) in GOAT_BINDS.get(tab, {}).values():
        out |= {(f"{PE}/{folder}/{screen}", _page_row_key(entry)) for entry in PAGES[folder]["rows"]
                if entry[0] != SECTION and entry[1] is None and not isinstance(entry[2], str)}
    return out


# a page's headings whose rows no GOAT tab has, by folder: the CONTROLLER LAYOUTS page's THIS CONTROLLER (its
# CONTROLLER and EDIT BUTTONS ›), not on the pre-split tabs
GOAT_OFF_TABS = {"gamepad_setup/button_remapping/controller_layouts": ("THIS CONTROLLER",)}


def goat_rows_left_out(tabs: list) -> list:
    """the rows of the pages GOAT tabs take rows from that are on no tab, each "TAB: folder's LABEL" (TAB the first
    tab naming its page); only a link to a page whose rows a tab takes may be left out"""
    named = {}
    for tab, sections, _ in tabs:
        for section in sections:
            for folder in goat_section_folders(section):
                named.setdefault(folder, tab)
    screens = {f"{PE}/{folder}/{PAGES[folder]['screen']}" for folder in named}
    on_tabs = {(screen, key) for _, sections, _ in tabs for _, rows in goat_tab_rows(sections)
               for screen, key, _ in rows} | {row for tab, _, _ in tabs for row in goat_bind_rows(tab)}
    out = []
    for folder, tab in named.items():
        screen = f"{PE}/{folder}/{PAGES[folder]['screen']}"
        heading = None
        for entry in PAGES[folder]["rows"]:
            if entry[0] == SECTION:
                heading = entry[1]
                continue
            if heading in GOAT_OFF_TABS.get(folder, ()) or (
                    entry[1] is None and isinstance(entry[2], str) and entry[2] in screens):
                continue
            if (screen, _page_row_key(entry)) not in on_tabs:
                out.append(f"{tab}: {folder}'s {entry[0]}")
    return out


def _model_goat() -> list:
    lines = ['<?xml version="1.0" encoding="UTF-8"?>',
             "<!-- The GOAT Settings screen's tabs (display.goat_menus; docs/menu_screens.md, \"GOAT Settings\"; "
             "tools/port_settings.py's GOAT_TABS): Settings' own rows by their pages' screens and keys -->",
             "<model>"]
    folders = {f"{PE}/{folder}/{page['screen']}": folder for folder, page in PAGES.items()}
    for tab, sections, links in GOAT_TABS:
        inner = []
        binds = GOAT_BINDS.get(tab, {})
        grouped = {title: page for page, titles in GOAT_SECTION_GROUPS.get(tab, {}).items() for title in titles}
        opened = set()
        for index, (title, rows) in enumerate(goat_tab_rows(sections)):
            page = grouped.get(title)
            if page and page not in opened:
                opened.add(page)
                inner += _model_element("section", [("key", f"page_{index}"), ("title", page), ("page", "true")])
            inner += _model_element("section", [("key", f"section_{index}"), ("title", title),
                                                ("page", "true" if title in GOAT_SECTION_PAGES else None),
                                                ("inside", "true" if page else None)])
            inner += ["\t\t<row" + attributes([('key', key), ('kind', 'ref'), ('open', screen), ('label', label),
                                                 ('help', goat_help(folders[screen], key))]) + "/>"
                      for screen, key, label in rows]
            if title in binds:
                key, label, (folder, screen) = binds[title]
                inner += _model_element("row", [("key", key), ("kind", "bind"), ("label", label),
                                                ("open", f"{PE}/{folder}/{screen}")])
        for label, folder in links:
            inner += _model_element("row", [("key", folder.rsplit("/", 1)[-1]), ("kind", "link"), ("label", label),
                                            ("open", f"{PE}/{folder}/{PAGES[folder]['screen']}")])
        lines += _model_element("screen", [("name", f"goat/{tab.lower()}"), ("kind", "goat"), ("tab", tab)],
                                inner, 1)
    return lines + ["</model>", ""]


def model_files() -> dict:
    """the model's files, by their paths in port/assets/menus"""
    geometry = [("row_x", SETTINGS_ROW_X), ("row_width", SETTINGS_ROW_WIDTH), ("row_height", SETTINGS_ROW_HEIGHT),
                ("row_step", SETTINGS_ROW_STEP), ("section_height", SETTINGS_SECTION_HEIGHT),
                ("section_step", SETTINGS_SECTION_STEP), ("section_gap", SETTINGS_SECTION_GAP),
                ("tab_top", SETTINGS_TOP), ("page_top", PAGE_TOP), ("rows_bottom", SETTINGS_ROWS_BOTTOM),
                ("spinner_x", SETTINGS_SPINNER_X), ("spinner_width", SETTINGS_SPINNER_WIDTH),
                ("search_word_extra", SEARCH_WORD_EXTRA), ("search_results", SEARCH_RESULTS),
                ("search_crumbs", SEARCH_CRUMBS),
                ("panel_bottom", SETTINGS_PANEL_BOTTOM)]
    # (and the tall layout's, by its name, which the screens laid out in it
    # name: SETTINGS_TALL)
    tall = SETTINGS_TALL
    tall_geometry = [("name", tall.name), ("row_x", SETTINGS_ROW_X), ("row_width", SETTINGS_ROW_WIDTH),
                     ("row_height", tall.row_height), ("row_step", tall.row_step),
                     ("section_height", tall.section_height), ("section_step", tall.section_step),
                     ("section_gap", tall.section_gap), ("tab_top", tall.tab_top), ("page_top", tall.page_top),
                     ("rows_bottom", tall.rows_bottom), ("spinner_x", SETTINGS_SPINNER_X),
                     ("spinner_width", SETTINGS_SPINNER_WIDTH), ("panel_bottom", tall.panel_bottom),
                     ("scrolls", "true"), ("search_word_extra", SEARCH_WORD_EXTRA), ("search_results", SEARCH_RESULTS),
                     ("search_crumbs", SEARCH_CRUMBS)]
    lines = ['<?xml version="1.0" encoding="UTF-8"?>',
             "<!-- The settings screens' model, for the menu engine (docs/menu_engine.md; tools/port_settings.py) -->",
             "<model>", f"\t<geometry{attributes(geometry)}/>", f"\t<geometry{attributes(tall_geometry)}/>"]
    for folder, page in PAGES.items():
        lines += _model_page(folder, page)
    for folder, spec in SCREENS.items():
        lines += _model_option_screen(folder, spec)
    lines += _model_search()
    return {MODEL_FILE: lines + ["</model>", ""], GOAT_MODEL_FILE: _model_goat()}


def _solo_new_profile() -> list:
    """the new engine's SOLO with no profile (port/linux/game/menu_screen.c's "open solo"): the profile's name
    asked, as the main menu's CAMPAIGN asks it ("new game if no plyr profiles"), then the profile made ("new campaign
    decision") and Choose Mission opened at once, where SOLO goes with a profile. The classic engine's CAMPAIGN goes on
    to the first mission's difficulties instead (main_menu/new_campaign_creating_profile)"""
    return _widget(f"{CAMPAIGN}/solo_creating_profile",
                   [("width", 640), ("height", 480), ("flags", "pass_unhandled_to_focused_child no_history"),
                    ("auto_close", 1)],
                   [f'<on event="deleted" run="new campaign decision" open="{CAMPAIGN}/mission_screen"/>'])


def _coop_join_new_profile() -> list:
    """co-op's JOIN with no profile (port/linux/game/menu_screen.c's "coop join"): the profile's name asked, then the
    profile made ("new campaign decision") and the co-op list opened at once, as JOIN with a profile, and as HOST goes
    on to Choose Mission (_solo_new_profile). Select Profile's own (pm_empty_creating_profile) came back to co-op's
    screen, JOIN to be chosen again"""
    return _widget(f"{CAMPAIGN}/coop_join_creating_profile",
                   [("width", 640), ("height", 480), ("flags", "pass_unhandled_to_focused_child no_history"),
                    ("auto_close", 1)],
                   ['<on event="deleted" run="new campaign decision" open="screens/coop_join"/>'])


def campaign_files() -> dict:
    head = ['<?xml version="1.0" encoding="UTF-8"?>',
            "<!-- The campaign's screens: the Campaign menu, Choose Mission and Choose Difficulty "
            "(tools/port_settings.py) -->", "<menus>"]
    return {CAMPAIGN.replace("/", ".") + ".xml": head + _campaign_menu() + _missions() + _difficulties() +
            _solo_new_profile() + _coop_join_new_profile() + ["</menus>", ""]}


def multiplayer_files() -> dict:
    """the port's multiplayer widgets: the browser's additions, the server
    settings, the lobby, and the touchscreen's layouts of them (each folder's
    touch folder's file)"""
    head = ['<?xml version="1.0" encoding="UTF-8"?>',
            "<!-- The port's multiplayer screens, in the PC version's style (tools/port_settings.py) -->", "<menus>"]
    return {
        f"{MT}/join_game".replace("/", ".") + ".xml": head + _browser() + ["</menus>", ""],
        f"{MT}/join_game/touch".replace("/", ".") + ".xml": head + _touch_browser()[1] + ["</menus>", ""],
        f"{MT}/join_game".replace("/", ".") + ".port.xml": head + _join_game_extras() + ["</menus>", ""],
        f"{HUB}".replace("/", ".") + ".xml": head + _hub() + ["</menus>", ""],
        f"{HUB}/touch".replace("/", ".") + ".xml": head + _touch_hub() + ["</menus>", ""],
        f"{MT}/server_settings".replace("/", ".") + ".xml": head + _server_settings() + ["</menus>", ""],
        f"{MT}/lobby".replace("/", ".") + ".xml": head + _lobby() + ["</menus>", ""],
        f"{MT}/lobby/touch".replace("/", ".") + ".xml": head + _touch_lobby_board(f"{MT}/lobby")[1] +
        ["</menus>", ""],
        f"{MT}/coop".replace("/", ".") + ".xml": head + _coop() + ["</menus>", ""],
        f"{MT}/bots".replace("/", ".") + ".xml": head + _bots() + ["</menus>", ""],
        f"{MT}/party".replace("/", ".") + ".xml": head + _party() + ["</menus>", ""],
        DOUBLES.replace("/", ".") + ".xml": head + _doubles() + ["</menus>", ""],
        f"{MT}/party/touch".replace("/", ".") + ".xml": head + _touch_party() + ["</menus>", ""],
        f"{MT}/friends".replace("/", ".") + ".xml": head + _friends() + ["</menus>", ""],
        f"{MT}/friends/touch".replace("/", ".") + ".xml": head + _touch_friends() + ["</menus>", ""],
        HOST_CONTROLS.replace("/", ".") + ".xml": head + _host_controls() + ["</menus>", ""],
        f"{HOST_CONTROLS}/touch".replace("/", ".") + ".xml": head + _touch_host_controls()[1] + ["</menus>", ""],
        MT.replace("/", ".") + ".port.xml": head + _multiplayer_status() + ["</menus>", ""],
        "main_menu/new_select".replace("/", ".") + ".port.xml": head + _map_kind() + ["</menus>", ""],
        **{MAP_DESCRIPTIONS[kind][0].replace("/", ".") + ".port.xml":
           [head[0], "<!-- The map lists' description, laid out by the port (tools/port_settings.py) -->", head[2]] +
           _map_description(kind) + ["</menus>", ""] for kind in MAP_DESCRIPTIONS},
        "main_menu/settings_select/multiplayer_setup/item_options_edit".replace("/", ".") + ".port.xml": head + _item_options_extras() + ["</menus>", ""],
        PLAYER_EDIT.replace("/", ".") + ".port.xml": head + _player_options_extras() + ["</menus>", ""],
        VEHICLE_EDIT.replace("/", ".") + ".port.xml": head + _vehicle_options_extras() + ["</menus>", ""],
        TEAMPLAY_EDIT.replace("/", ".") + ".port.xml": head + _teamplay_options_extras() + ["</menus>", ""],
        **{folder.replace("/", ".") + ".port.xml": head + _gametype_rules_extras(folder) + ["</menus>", ""]
           for folder in GAMETYPE_RULES_EXTRAS},
        OPENCE_EDIT.replace("/", ".") + ".port.xml": head + _opence_options() + ["</menus>", ""],
        MODS.replace("/", ".") + ".xml": [head[0], "<!-- The port's Mods screen, in the PC version's style "
                                          "(tools/port_settings.py) -->", head[2]] + _mods() + ["</menus>", ""],
        TRAINING.replace("/", ".") + ".xml": [head[0], "<!-- The VR build's VR Tutorial, in the PC version's style "
                                              "(tools/port_settings.py) -->", head[2]] + _training() + ["</menus>", ""],
        UPDATE.replace("/", ".") + ".xml": [head[0], "<!-- The update question (the Steam Frame's, gamescope's), in "
                                            "the style of the PC version's Quit (tools/port_settings.py) -->",
                                            head[2]]
        + _update() + ["</menus>", ""],
        CRASH.replace("/", ".") + ".xml": [head[0], "<!-- The crash question (the last run closed unexpectedly), in "
                                           "the style of the PC version's Quit (tools/port_settings.py) -->",
                                           head[2]]
        + _crash() + ["</menus>", ""],
        SAFE.replace("/", ".") + ".xml": [head[0], "<!-- The safe graphics question (KEEP SAFE / RESTORE, after a "
                                          "lost graphics device), in the style of the PC version's Quit "
                                          "(tools/port_settings.py) -->", head[2]]
        + _safe() + ["</menus>", ""],
    }


# (the server browser's folder, and with it its filters, which it no longer
# has: _browser)
REPLACED_FOLDERS = [f"{MT}/server_settings", f"{MT}/join_game"]


# ---------- the mods (port/linux/game/mods.c, docs/mods.md): Settings'
# PROFILES tab's MODS, which opens the list of the mods folder's mods, in
# their load order, each turned on or off and moved up or down
# (menu_functions.c's "port mods" functions)

# the redraws' main menu items (svg/shell/main_menu/menu_*.svg): their
# letters' top and scale, and where their middle is
MENU_ITEM_TOP, MENU_ITEM_SCALE, MENU_ITEM_MIDDLE = 6.57, 0.9037, 130.0
# the space between two of the redraws' letters, in their units (their
# capitals are 21.5 high), for the pairs the port's items have: no redraw has
# these pairs, so each is the sum of a space after the first letter and one
# before the second, fitted (least squares) to the 53 pairs the redraws' items
# and headers have. VR TUTORIAL's: those the redraws have (TU, TO, OR), the
# others as their neighbours are (VR between VE and VI, UT as NT, RI as RN and
# RU, IA as EA and NA, AL as AD and AI), and a word's space as LOAD GAME's D
# to G, less D's side
MENU_ITEM_SPACES = {"VR": 0.3, "R ": 6.0, " T": 6.0, "TU": 2.12, "UT": 1.66, "TO": 0.75, "OR": 3.0, "RI": 3.25,
                    "IA": 1.3, "AL": 1.58, "2V": 1.2, "V2": 1.2,
                    "PR": 3.16, "RO": 1.85, "O ": 6.0, " 2": 6.0,
                    "VE": 1.2, "ER": 3.0, "RS": 3.0, "SU": 2.0, "US": 1.7,
                    "SO": 2.0, "OL": 2.2, "LO": 0.9, "CO": 2.0, "OO": 2.0, "OP": 2.4, "O-": 2.0, "-O": 2.0}
# a space's own width (none: the spaces about it are its pairs')
MENU_ITEM_SPACE_WIDTH = 0.0
# the mods' status icons (port/assets/icons/lucide): a mod out of the order it
# asks for, and one that cannot be played (another mod says it cannot be
# played with it, or this build cannot play it): menu_functions.c's
# mods_update shows frame 1 or 2
MOD_STATUS_ICONS = [("triangle-alert", "#FFB020"), ("circle-x", "#FF4040")]


def redraw_letters(redraws: Path) -> dict:
    """the redraws' letters (their <path id="gA">s, one drawing of each
    letter in every item and header), by letter"""
    letters = {}
    digits = {name: str(digit) for digit, name in enumerate(
        ["zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine"])}
    for svg in sorted(redraws.rglob("*.svg")):
        if any(part.startswith("_") for part in svg.relative_to(redraws).parts):
            continue
        # (and their digits, named: a header's "gtwo")
        for letter, path in re.findall(r'<path id="g([A-Z]|zero|one|two|three|four|five|six|seven|eight|nine)" '
                                       r'd="([^"]+)"', svg.read_text()):
            letter = digits.get(letter, letter)
            if letters.setdefault(letter, path) != path:
                sys.exit(f"{svg}: the redraws draw {letter} two ways")
    return letters


def menu_item_frames(text: str, redraws: Path) -> list:
    """the frames (svg, width, height) of a main menu item of the port's: its
    text in the redraws' own letters (redraw_letters), spaced, placed and
    coloured as their items are, dim, then white with their blue glow"""
    from fontTools.pens.boundsPen import BoundsPen
    from fontTools.svgLib.path import parse_path

    letters = dict(redraw_letters(redraws))
    # (a hyphen, which the redraws have none of: E's middle bar's height and thickness, half its width)
    letters.setdefault("-", "M0,8.82L9,8.82L9,12.53L0,12.53Z")
    widths = []
    for letter in text:
        if letter == " ":
            widths.append(MENU_ITEM_SPACE_WIDTH)
            continue
        pen = BoundsPen(None)
        parse_path(letters[letter], pen)
        widths.append(pen.bounds[2])
    spaces = [MENU_ITEM_SPACES[first + second] for first, second in zip(text, text[1:])]
    x = MENU_ITEM_MIDDLE - (sum(widths) + sum(spaces)) * MENU_ITEM_SCALE / 2
    uses = []
    for index, letter in enumerate(text):
        if letter != " ":
            uses.append(f'<use href="#g{letter}" transform="translate({x:.2f},{MENU_ITEM_TOP}) '
                        f'scale({MENU_ITEM_SCALE})"/>')
        x += (widths[index] + (spaces[index] if index < len(spaces) else 0)) * MENU_ITEM_SCALE
    paths = [f'    <path id="g{letter}" d="{letters[letter]}"/>' for letter in sorted(set(text) - {" "})]
    head = ['<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="256" '
            'height="64" viewBox="0 0 256 64">', "  <defs>", *paths]
    dim = [*head, "  </defs>", f'  <!-- "{text}" (normal state: dim blue) -->',
           '  <g id="text" fill="#2895ff" fill-opacity="0.467">', *[f"    {use}" for use in uses], "  </g>", "</svg>", ""]
    glow = [*head, '    <filter id="glow" filterUnits="userSpaceOnUse" x="0" y="0" width="256" height="64">',
            '      <feGaussianBlur stdDeviation="2.19"/>', "    </filter>", "  </defs>",
            f'  <!-- "{text}" (highlighted: white with blue glow) -->',
            '  <g fill="#2895ff" stroke="#2895ff" stroke-width="6.3" stroke-linejoin="round" opacity="0.650" '
            'filter="url(#glow)">', *[f"    {use}" for use in uses], "  </g>",
            '  <g id="text" fill="#fff">', *[f"    {use}" for use in uses], "  </g>", "</svg>", ""]
    return [("\n".join(dim), 256, 64), ("\n".join(glow), 256, 64)]


def mod_status_frames(icons: Path, size: int = 24) -> list:
    """the frames of the mods' status icon, `size` pixels square (the menus
    draw a bitmap at its size): none, out of order, incompatible"""
    blank = f'<svg xmlns="http://www.w3.org/2000/svg" width="{size}" height="{size}" viewBox="0 0 24 24"/>\n'
    return [(blank, size, size)] + [
        ((icons / f"{icon}.svg").read_text().replace('stroke="currentColor"', f'stroke="{color}"')
         .replace('width="24"', f'width="{size}"').replace('height="24"', f'height="{size}"'), size, size)
        for icon, color in MOD_STATUS_ICONS]


def _words_button(name: str, words: list, handlers: list) -> list:
    """a button of the button bar whose words change: its string list's, the
    one shown chosen by its string_list_index (menu_functions.c), as a text
    set on a button of fixed words is drawn over by them"""
    pairs = [("type", "text"), ("width", 128), ("height", 24), ("bitmap", "bitmaps/text_button_background"),
             ("string_list", f"{name}_words"), ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"), ("align", "center"),
             ("text_y", 2)]
    return (_widget(name, pairs, handlers + ['<on event="left_mouse" run="mouse emit accept event"/>']) +
            _strings(f"{name}_words", words))


def _text_button(name: str, text: str, handlers: list) -> list:
    """a button of the button bar with its own words"""
    pairs = [("type", "text"), ("width", 128), ("height", 24), ("bitmap", "bitmaps/text_button_background"),
             ("text", text), ("font", "ui\\small_ui"), ("color", "#FFFFFFFF"), ("align", "center"), ("text_y", 2)]
    return _widget(name, pairs, handlers + ['<on event="left_mouse" run="mouse emit accept event"/>'])


def _mods() -> list:
    """the Mods screen, which Settings' PROFILES tab's MODS opens (OK, Cancel
    and B go back to Settings), laid out as the lobby is: on the left two
    thirds the mods as a resource pack list has them (the one at the top
    playing over those below it: the load order upside down), a row each
    with its status icon, name and ON or OFF; on the right third, in the
    lobby's frame, the mod chosen: its name, what is wrong with it, whether it
    is on and its priority, and what its mod.toml says. A turns the mod chosen
    on or off, left and right (and MOVE UP and MOVE DOWN, for the mouse) move
    it; OK keeps it all (load_order.toml) and plays them, Cancel forgets it
    (menu_functions.c)"""
    base = MODS
    lines = _widget(f"{base}/mods_screen", [("width", 640), ("height", 480),
                                             ("flags", "pass_unhandled_to_focused_child pause_game"),
                                             ("bitmap", "bitmaps/gradient")],
                     ['<on event="b" back="true"/>', '<on event="back" back="true"/>',
                      '<child widget="main_menu/new_select/sel_list_desc_bkd"/>',
                      f'<child widget="{base}/mods_list"/>',
                      f'<child widget="{base}/header_mods"/>'])
    lines += _header(f"{base}/header_mods", f"{base}/header_mods")
    # (the lobby's rows, MOD_ROWS of them, scrolling over more mods)
    rows = [f'<child widget="{base}/op_mod_{index + 1}" x="20" y="{73 + 30 * index}"/>' for index in range(MOD_ROWS)]
    lines += _widget(f"{base}/mods_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                           ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                                           ("description", f"{base}/mod_details")],
                     ['<data input="port mods update"/>', '<on event="created" run="port mods init"/>',
                      '<on event="deleted" run="port mods close"/>', *rows,
                      f'<child widget="{base}/button_bar" y="414"/>'])
    for index in range(MOD_ROWS):
        lines += _widget(f"{base}/op_mod_{index + 1}",
                         [("width", 390), ("height", 28), ("flags", "pass_unhandled_to_focused_child"),
                          ("bitmap", "bitmaps/sel_list_item_bkd_top" if index == 0 else "bitmaps/sel_list_item_bkd"),
                          ("color", "#FF2896FF")],
                         ['<on event="a" run="port mods toggle"/>', '<on event="start" run="port mods toggle"/>',
                          '<on event="left" run="port mods move up"/>', '<on event="right" run="port mods move down"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>',
                          f'<child widget="{base}/mod_status" x="8" y="2"/>',
                          f'<child widget="{base}/mod_name" x="34"/>',
                          f'<child widget="{base}/mod_state" x="318"/>'])
    lines += _widget(f"{base}/mod_status", [("controller", 1), ("width", 24), ("height", 24),
                                            ("bitmap", "mods/status")], [])
    lines += _widget(f"{base}/mod_name",
                     [("type", "text"), ("controller", 1), ("width", 284), ("height", 22), ("font", "ui\\large_ui"),
                      ("color", "#FF2896FF"), ("text_y", 4)], [])
    lines += _widget(f"{base}/mod_state",
                     [("type", "text"), ("controller", 1), ("width", 66), ("height", 22), ("font", "ui\\large_ui"),
                      ("color", "#FF2896FF"), ("align", "center"), ("text_y", 4), ("text_flags", "no_focus_test")], [])
    # (in the lobby's frame, sel_list_desc_bkd's: the mod chosen's name, the
    # icon of what is wrong with it, and the rest)
    lines += _widget(f"{base}/mod_details", [("width", 640), ("height", 480)],
                     [f'<child widget="{base}/mod_details_name"/>', f'<child widget="{base}/mod_details_status"/>',
                      f'<child widget="{base}/mod_details_text"/>'])
    lines += _widget(f"{base}/mod_details_name",
                     [("type", "text"), ("controller", 1), ("left", 412), ("top", 84), ("width", 200), ("height", 44),
                      ("font", "ui\\large_ui"), ("color", "#FFFFFFFF")], [])
    lines += _widget(f"{base}/mod_details_status", [("controller", 1), ("left", 411), ("top", 132), ("width", 16),
                                                    ("height", 16), ("bitmap", "mods/status_small")], [])
    lines += _widget(f"{base}/mod_details_text",
                     [("type", "text"), ("controller", 1), ("left", 412), ("top", 130), ("width", 200),
                      ("height", 272), ("font", "ui\\small_ui"), ("color", "#FF2896FF")], [])
    lines += _widget(f"{base}/button_bar",
                     [("type", "column_list"), ("width", 640), ("height", 28),
                      ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                     [f'<child widget="{base}/button_up" y="1"/>', f'<child widget="{base}/button_down" x="130" y="1"/>',
                      f'<child widget="{base}/button_ok" x="380" y="1"/>',
                      '<child widget="common_button_cancel" x="510" y="1"/>'])
    lines += _text_button(f"{base}/button_up", "MOVE UP", ['<on event="a" run="port mods move up"/>',
                                                          '<on event="start" run="port mods move up"/>'])
    lines += _text_button(f"{base}/button_down", "MOVE DOWN", ['<on event="a" run="port mods move down"/>',
                                                              '<on event="start" run="port mods move down"/>'])
    lines += _button(f"{base}/button_ok", 1, ['<on event="a" run="port mods save" back="true"/>',
                                              '<on event="start" run="port mods save" back="true"/>'])
    return lines


def _training() -> list:
    """the VR build's VR TUTORIAL (port/linux/game/basic_training.c): the
    main menu's item (in the headset only: its child's platform, WIDGET_PATCHES)
    and the screen of its chapters, laid out as the Mods screen is: a row
    each, its number and name, and DONE once finished (or SOON, a chapter not
    made yet); in the lobby's frame, the chapter chosen's name and what it
    teaches and ends with. A on a chapter plays it: from the main menu a
    training game starts there, in one (the pause menu's CHAPTERS) it is
    jumped to, set up as if those before it had been played
    (menu_functions.c's "port training" functions)"""
    base = TRAINING
    lines = _widget("main_menu/main_menu_item_training",
                    [("type", "text"), ("width", 256), ("height", 33), ("bitmap", "main_menu/menu_training")],
                    [f'<on event="a" open="{base}/training_screen"/>', f'<on event="start" open="{base}/training_screen"/>',
                     '<on event="left_mouse" run="mouse emit accept event"/>'])
    lines += _widget(f"{base}/training_screen", [("width", 640), ("height", 480),
                                                 ("flags", "pass_unhandled_to_focused_child pause_game"),
                                                 ("bitmap", "bitmaps/gradient")],
                     ['<on event="b" back="true"/>', '<on event="back" back="true"/>',
                      '<child widget="main_menu/new_select/sel_list_desc_bkd"/>',
                      f'<child widget="{base}/chapters_list"/>',
                      f'<child widget="{base}/header_training"/>'])
    lines += _header(f"{base}/header_training", f"{base}/header_training")
    rows = [f'<child widget="{base}/op_chapter_{index + 1}" x="20" y="{73 + 30 * index}"/>'
            for index in range(TRAINING_CHAPTERS)]
    lines += _widget(f"{base}/chapters_list", [("type", "column_list"), ("width", 640), ("height", 480),
                                               ("flags", "pass_unhandled_to_focused_child up_down_tabs_children"),
                                               ("description", f"{base}/chapter_details")],
                     ['<data input="port training update"/>', *rows,
                      f'<child widget="{base}/button_bar" y="414"/>'])
    for index in range(TRAINING_CHAPTERS):
        lines += _widget(f"{base}/op_chapter_{index + 1}",
                         [("width", 390), ("height", 28), ("flags", "pass_unhandled_to_focused_child"),
                          ("bitmap", "bitmaps/sel_list_item_bkd_top" if index == 0 else "bitmaps/sel_list_item_bkd"),
                          ("color", "#FF2896FF")],
                         ['<on event="a" run="port training chapter"/>',
                          '<on event="start" run="port training chapter"/>',
                          '<on event="left_mouse" run="mouse emit accept event"/>',
                          f'<child widget="{base}/chapter_name" x="12"/>',
                          f'<child widget="{base}/chapter_state" x="318"/>'])
    lines += _widget(f"{base}/chapter_name",
                     [("type", "text"), ("controller", 1), ("width", 300), ("height", 22), ("font", "ui\\large_ui"),
                      ("color", "#FF2896FF"), ("text_y", 4)], [])
    lines += _widget(f"{base}/chapter_state",
                     [("type", "text"), ("controller", 1), ("width", 66), ("height", 22), ("font", "ui\\large_ui"),
                      ("color", "#FF2896FF"), ("align", "center"), ("text_y", 4), ("text_flags", "no_focus_test")], [])
    lines += _widget(f"{base}/chapter_details", [("width", 640), ("height", 480)],
                     [f'<child widget="{base}/chapter_details_name"/>',
                      f'<child widget="{base}/chapter_details_text"/>'])
    lines += _widget(f"{base}/chapter_details_name",
                     [("type", "text"), ("controller", 1), ("left", 412), ("top", 84), ("width", 200), ("height", 44),
                      ("font", "ui\\large_ui"), ("color", "#FFFFFFFF")], [])
    lines += _widget(f"{base}/chapter_details_text",
                     [("type", "text"), ("controller", 1), ("left", 412), ("top", 130), ("width", 200),
                      ("height", 272), ("font", "ui\\small_ui"), ("color", "#FF2896FF")], [])
    lines += _widget(f"{base}/button_bar",
                     [("type", "column_list"), ("width", 640), ("height", 28),
                      ("flags", "pass_unhandled_to_focused_child left_right_tabs_items")],
                     ['<child widget="common_button_cancel" x="510" y="1"/>'])
    return lines


def _update() -> list:
    """the update question of the Steam Frame and of gamescope (the Steam
    Deck's Game Mode: port/linux/src/updater.c, where a system dialog would
    not show), laid out as the PC version's Quit is
    (ce/main_menu.quit_select.xml): its box, its header, and its two
    buttons, UPDATE ("port update now": the game closes, and its launcher,
    or the game itself under gamescope, puts the update in place and starts
    it) and NOT NOW (back to
    the main menu, which menu_functions.c's pc_menu_update_question_open
    opened it over); B is NOT NOW. To stop the questions: Network Setup's
    CHECK FOR UPDATES"""
    base = UPDATE
    lines = _widget(f"{base}/update_screen",
                    [("controller", 1), ("left", DIALOG_LEFT), ("top", DIALOG_TOP), ("width", DIALOG_WIDTH),
                     ("height", DIALOG_HEIGHT), ("flags", "pass_unhandled_to_focused_child"),
                     ("bitmap", "bitmaps/alert_bkd")],
                    ['<on event="b" back="true"/>', '<on event="back" back="true"/>',
                     f'<child widget="{base}/update_message"/>',
                     f'<child widget="{base}/button_bar" x="182" y="293"/>',
                     f'<child widget="{base}/header_update" x="182" y="164"/>'])
    lines += _dialog_message(f"{base}/update_message", [("string_list", f"{base}/update_prompt")])
    lines += _widget(f"{base}/header_update",
                     [("type", "text"), ("controller", 1), ("width", 200), ("height", 20), ("text", "NEW VERSION"),
                      ("font", "ui\\large_ui"), ("color", "#FF2896FF")], [])
    lines += _widget(f"{base}/button_bar",
                     [("type", "column_list"), ("width", 256), ("height", 20),
                      ("flags", "pass_unhandled_to_focused_child up_down_tabs_items left_right_tabs_items")],
                     [f'<child widget="{base}/button_update"/>', f'<child widget="{base}/button_later" x="128"/>'])
    lines += _text_button(f"{base}/button_update", "UPDATE", ['<on event="a" run="port update now"/>',
                                                             '<on event="start" run="port update now"/>'])
    lines += _text_button(f"{base}/button_later", "NOT NOW", ['<on event="a" back="true"/>',
                                                              '<on event="start" back="true"/>'])
    lines += _strings(f"{base}/update_prompt",
                      ["A new version is ready. Update now? The game will close, update and start again."])
    return lines


def _crash() -> list:
    """the crash question (port/linux/src/report.c: the last run closed
    unexpectedly, which the next start finds), laid out as the update
    question is (_update), over the main menu (menu_functions.c's
    pc_menu_crash_question_open opens it, once for each crash): REPORT
    ("port crash report": a report of the crash saved and its GitHub issue
    opened, as REPORT A PROBLEM does) and SKIP ("port crash dismiss": that
    crash never asked of again); B is SKIP"""
    base = CRASH
    dismiss = 'run="port crash dismiss" back="true"'
    lines = _widget(f"{base}/crash_screen",
                    [("controller", 1), ("left", DIALOG_LEFT), ("top", DIALOG_TOP), ("width", DIALOG_WIDTH),
                     ("height", DIALOG_HEIGHT), ("flags", "pass_unhandled_to_focused_child"),
                     ("bitmap", "bitmaps/alert_bkd")],
                    [f'<on event="b" {dismiss}/>', f'<on event="back" {dismiss}/>',
                     f'<child widget="{base}/crash_message"/>',
                     f'<child widget="{base}/button_bar" x="182" y="293"/>',
                     f'<child widget="{base}/header_crash" x="182" y="164"/>'])
    lines += _dialog_message(f"{base}/crash_message", [("string_list", f"{base}/crash_prompt")])
    lines += _widget(f"{base}/header_crash",
                     [("type", "text"), ("controller", 1), ("width", 200), ("height", 20), ("text", "CRASH REPORT"),
                      ("font", "ui\\large_ui"), ("color", "#FF2896FF")], [])
    lines += _widget(f"{base}/button_bar",
                     [("type", "column_list"), ("width", 256), ("height", 20),
                      ("flags", "pass_unhandled_to_focused_child up_down_tabs_items left_right_tabs_items")],
                     [f'<child widget="{base}/button_report"/>', f'<child widget="{base}/button_skip" x="128"/>'])
    lines += _text_button(f"{base}/button_report", "REPORT",
                          ['<on event="a" run="port crash report" back="true"/>',
                           '<on event="start" run="port crash report" back="true"/>'])
    lines += _text_button(f"{base}/button_skip", "SKIP", [f'<on event="a" {dismiss}/>',
                                                          f'<on event="start" {dismiss}/>'])
    lines += _strings(f"{base}/crash_prompt",
                      ["GOAT H1 closed unexpectedly last time. Report it? A report is saved, and its GitHub issue "
                       "opens for you to send."])
    return lines


def _safe() -> list:
    """the safe graphics question (port/linux/src/safe_graphics.c: the run
    before the last lost the graphics device, the last one played with safe
    graphics and ended well), laid out as the crash question is (_crash), over
    the main menu (menu_functions.c's pc_menu_safe_question_open): KEEP SAFE
    ("port safe keep": the safe graphics saved as the player's settings) and
    RESTORE ("port safe restore": the player's own back); B keeps them, the
    safer answer"""
    base = SAFE
    keep = 'run="port safe keep" back="true"'
    lines = _widget(f"{base}/safe_screen",
                    [("controller", 1), ("left", DIALOG_LEFT), ("top", DIALOG_TOP), ("width", DIALOG_WIDTH),
                     ("height", DIALOG_HEIGHT), ("flags", "pass_unhandled_to_focused_child"),
                     ("bitmap", "bitmaps/alert_bkd")],
                    [f'<on event="b" {keep}/>', f'<on event="back" {keep}/>',
                     f'<child widget="{base}/safe_message"/>',
                     f'<child widget="{base}/button_bar" x="182" y="293"/>',
                     f'<child widget="{base}/header_safe" x="182" y="164"/>'])
    lines += _dialog_message(f"{base}/safe_message", [("string_list", f"{base}/safe_prompt")])
    lines += _widget(f"{base}/header_safe",
                     [("type", "text"), ("controller", 1), ("width", 200), ("height", 20), ("text", "SAFE GRAPHICS"),
                      ("font", "ui\\large_ui"), ("color", "#FF2896FF")], [])
    lines += _widget(f"{base}/button_bar",
                     [("type", "column_list"), ("width", 256), ("height", 20),
                      ("flags", "pass_unhandled_to_focused_child up_down_tabs_items left_right_tabs_items")],
                     [f'<child widget="{base}/button_keep"/>', f'<child widget="{base}/button_restore" x="128"/>'])
    lines += _text_button(f"{base}/button_keep", "KEEP SAFE", [f'<on event="a" {keep}/>', f'<on event="start" {keep}/>'])
    lines += _text_button(f"{base}/button_restore", "RESTORE",
                          ['<on event="a" run="port safe restore" back="true"/>',
                           '<on event="start" run="port safe restore" back="true"/>'])
    lines += _strings(f"{base}/safe_prompt",
                      ["The graphics driver crashed, so GOAT H1 last played with safe graphics. Keep them, or restore "
                       "your own settings?"])
    return lines


def main() -> None:
    """writes the port's own screens' files (port/assets/menus/ce), as
    tools/ce_menus.py does with the rest, which needs the PC version's tags:
    for a change to them alone (a value added to a setting's spinner).
    A new file is listed in menus.json by hand, a new title drawn by
    ce_menus.py"""
    from pathlib import Path

    folder = Path(__file__).resolve().parent.parent / "port/assets/menus/ce"
    for name, lines in [*settings_files().items(), *multiplayer_files().items(), *campaign_files().items()]:
        (folder / name).write_text("\n".join(lines))
    for name, lines in model_files().items():
        (folder.parent / name).parent.mkdir(exist_ok=True)
        (folder.parent / name).write_text("\n".join(lines))
    # (and the widgets' look and behaviour, and the setup screens' nodes, from those files: tools/menu_look.py,
    # tools/menu_behaviour.py, tools/menu_nodes.py)
    import menu_behaviour
    import menu_look
    import menu_nodes
    menu_look.write(folder.parent)
    menu_behaviour.write(folder.parent)
    menu_nodes.write(folder.parent)


if __name__ == "__main__":
    main()
