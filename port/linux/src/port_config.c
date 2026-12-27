/*
PORT_CONFIG.C

The native ports' settings (port_config.h), parsed with tomlc17
(port/third_party/tomlc17). Every setting is in the table below with its
type, default, the HALO_* environment variable that overrides it and the
comment written into a new file. The file is read once, on the first
question; unknown keys and values of the wrong type are reported in the log
and the defaults used instead. A setting the player has not set is written
commented out at its default ("# vsync = true", CONFIG_DEFAULTS_NOTE), so
that a newer default reaches it; otherwise the file only gains the settings
it lacks (config_add_missing) and the lines config_write sets, so that the
player's edits and comments stay. display.graphics chooses the drawing's
settings the player has not set (config_graphics), and battery saver reads
them at their "classic" values while it is on (config_battery_saver_set).
*/

#include "platform.h"
#include "install_layout.h"
#include "port_config.h"
#ifndef HALO_ANDROID
/* (the command line: --config, --server, --probe...) */
#include "posix.h"
#include "posix_server.h"
#endif
#include "tomlc17.h"

#include <SDL3/SDL.h>
#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef HALO_WINDOWS
#include <unistd.h>
#endif

/* ---------- the settings */

enum config_type
{
	_config_boolean,
	_config_integer,
	_config_real,
	_config_string,
};

/* how the setting's environment variable sets it */
enum config_environment
{
	/* the variable's text is the value ("0", "false", "no" and "off" are
	false for a boolean) */
	_environment_value,
	/* the variable being set (not empty, "0", "false", "no" or "off") makes it true */
	_environment_set_is_true,
	/* the variable being set (not empty, "0", "false", "no" or "off") makes it false */
	_environment_set_is_false,
};

/* the builds a setting means something in, and is written for */
enum
{
	_platform_desktop = 1,
	_platform_android = 2,
	_platform_all = _platform_desktop | _platform_android,
	/* (of the desktop builds, only Windows) */
	_platform_windows = 4,
	/* (the Linux builds whose game runs as a guest of the Android port's
	host, port/linux/host, which have the desktop's settings, and the
	host's own) */
	_platform_guest = 16,
	/* (the iOS app, a guest build with the desktop's settings, and the
	touch controls': port/ios) */
	_platform_ios = 32,
	/* (a dedicated server's, of the desktop builds: written into config.toml
	only in server mode) */
	_platform_server = 64,
};

/* Whose a setting is. The machine's (_scope_machine, the table's default,
left out) are config.toml's alone, the same for every player on it: what
one screen cannot have two of (the window, the resolution, VSync and the
frame rate, HDR, anti-aliasing and the rest of the drawing's quality), the
sound, the network, the server's, and what the simulation's own effects
follow (display.overshield_effect: a hit on an overshield plays an Elite's
shield's effect). Settings sets them whoever opened it, as player 1's are. A player's own (_scope_player) may differ between the
players of one split screen: each player profile can keep a value of its
own (its settings.toml, beside its blam.sav: config_player_profile), which
that profile's player sees and plays with (config_player_boolean and the
rest); a profile without one, or a player without a profile, has
config.toml's. So an older config.toml's values are every profile's until
a profile is given one of its own, and nothing changes as a player
upgrades. */
enum config_scope
{
	_scope_machine,
	_scope_player,
	/* (a player's own, of the keyboard and mouse, which drive only player 1:
	player 1's profile's, whoever opens Settings) */
	_scope_keyboard,
	/* (a player profile's alone, which config.toml never has: a profile's
	own controller layout, input.controller, in place of the machine's
	input.controller_p<n> its player would have otherwise) */
	_scope_profile,
};

struct config_setting
{
	const char *name;
	enum config_type type;
	/* as it is written in the file */
	const char *default_value;
	/* NULL: none, for a setting the Android app reads from the file itself */
	const char *environment;
	enum config_environment environment_style;
	unsigned platforms;
	const char *comment;
	/* whose it is (left out: the machine's) */
	enum config_scope scope;
};

/* crouching's keys */
#define CROUCH_KEYS "\"Left Ctrl, C\""

/* display.graphics = "enhanced": the values it gives the settings it
chooses (config_graphics), which are their defaults, the same on every
build: SMAA (on the phones MSAA 2x), 16x anisotropic filtering, 512 shadow maps,
the models' detail by the display's lines and lit for each pixel, the
enhanced dynamic lights; ambient occlusion off (below) */
#if defined(HALO_IOS) || defined(HALO_ANDROID)
/* (an iPhone's tile-based GPU resolves MSAA in its tile memory, the 3D view
drawn in one pass, port/macos/xgpu_metal.m: about the cost of SMAA's
passes over the screen there, and smoother edges; 2x keeps a 16-player
fight on an iPhone 15 Pro Max inside 120 Hz's 8.3 ms, 4 to 5.4 ms of GPU a
frame where 4x took up to 10. Android's phones are tile GPUs too) */
#define GRAPHICS_ANTI_ALIASING "\"msaa2x\""
#else
#define GRAPHICS_ANTI_ALIASING "\"smaa\""
#endif
#define GRAPHICS_ANISOTROPIC_FILTERING "16"
/* (on the phones 256, half the desktop's: the shadow atlas at 512 is two
2048x2048 targets, and drawing them took a Pixel 11 Pro from 94 to 79 frames
a second, its GPU's 7.6 ms a frame to 8.9; 256 is still twice the Xbox's
128 each way) */
#if defined(HALO_ANDROID) || defined(HALO_IOS)
#define GRAPHICS_SHADOW_RESOLUTION "256"
#else
#define GRAPHICS_SHADOW_RESOLUTION "512"
#endif
#define GRAPHICS_PER_PIXEL_LIGHTING "true"
/* (desktop builds match RT by defaulting to "highest" to eliminate 2001 LOD
popping; mobile and non-macOS ARM64 handhelds keep "native") */
#if !defined(HALO_ANDROID) && !defined(HALO_IOS) && !(defined(HALO_ARM64_GUEST) && !defined(HALO_MACOS))
#define GRAPHICS_MODEL_DETAIL "\"highest\""
#else
#define GRAPHICS_MODEL_DETAIL "\"native\""
#endif
/* (classic on the phones: on a Pixel 11 Pro at 120 Hz the enhanced lights
were most of the 3D view's GPU time, and a 3-minute game with 7 bots went
from 90 to 102 frames a second, its 1% low from 18 to 28 and its frames of
50 ms or more from 25 to the loading's few, with them classic) */
#if defined(HALO_ANDROID) || defined(HALO_IOS)
#define GRAPHICS_DYNAMIC_LIGHTS "\"classic\""
#else
#define GRAPHICS_DYNAMIC_LIGHTS "\"enhanced\""
#endif
/* (off in Enhanced too, for now: "world" is opt-in, Video Setup > Advanced
Graphics > Ambient Occlusion, while its cost on the slower GPUs is measured
and brought down, #671) */
#define GRAPHICS_AMBIENT_OCCLUSION "\"off\""
/* display.soft_particles: the effects soft against the scene's depth, as
the VR mode's eyes draw them (#1116) */
#define GRAPHICS_SOFT_PARTICLES "true"
/* display.alpha_coverage: an alpha-tested texture's levels keep its first's
coverage (#1223) */
#define GRAPHICS_ALPHA_COVERAGE "true"
/* display.smooth_lightmaps: the level's baked light filtered by a cubic
B-spline in the lightmap pass (#1225) */
#define GRAPHICS_SMOOTH_LIGHTMAPS "true"
/* display.astc_textures: "auto" everywhere (iPhones, through Metal; Android
phones without BC, through Vulkan: seen right on a Pixel 11 Pro's PowerVR) */
#define ASTC_TEXTURES_DEFAULT "\"auto\""
/* display.structure_culling's tests: all of them (in VR too, where the game
culls once from the head's centre and the tests allow for the eyes beside it:
structure_culling_set_camera_radius) */
#define STRUCTURE_CULLING_DEFAULT "31"
/* display.vsync: off on the Linux builds, Windows and macOS, whose players
want the most frames and the least latency (display.max_fps still limits
them, at twice the display's rate; the Mac presents each as it comes,
host_metal_vsync); on the phones, for their batteries. Under gamescope (the
Steam Deck's Game Mode) on, with display.low_latency's pacing; and on a
Mac whose display's refresh is variable (ProMotion, an adaptive sync
display), whose rate then follows the frames (config_default_of) */
#if defined(HALO_WINDOWS) || (defined(HALO_VULKAN) && !defined(HALO_ANDROID)) || \
	(defined(HALO_MACOS) && !defined(HALO_IOS))
#define VSYNC_DEFAULT "false"
#else
#define VSYNC_DEFAULT "true"
#endif
/* display.render_scale's: 0, the device's on the phones and tablets
(port/android/host/host_main.c, port/ios/host_app.m), the Mac's (lower
while MetalFX upscales) and another computer's (NVIDIA DLSS's Auto mode
while DLSS upscales the ray-traced lighting, else all the display's pixels:
d3d8_device.c's render_scale_configured) */
#define RENDER_SCALE_DEFAULT "0.0"
/* display.temporal_aa's: off; "metalfx" on a Mac or an iPhone or iPad
whose GPU has MetalFX's temporal scaler (config_default_of) */
#define TEMPORAL_AA_DEFAULT "\"off\""
/* (in the comment of each setting it chooses) */
#define GRAPHICS_CHOOSES "\nCommented out, display.graphics chooses it."
/* (in the comment of each setting display.ray_tracing chooses) */
#define RAY_TRACING_CHOOSES "\nCommented out, display.ray_tracing chooses it."
/* in input.mouse_sensitivity's comment: a file with it has the mouse's
settings in CS2's units; one without, the older versions' (config_migrate_mouse) */
#define CONFIG_MOUSE_MARK "Counter-Strike 2's"
/* the older versions' input.mouse_sensitivity times this is CS2's: 0.0022
radians a count over CS2's 0.022 degrees (port/linux/include/mouse_sensitivity.h) */
#define CONFIG_MOUSE_FROM_OLD (0.0022 * 180.0 / 3.14159265358979323846 / 0.022)

static const struct config_setting config_settings[] =
{
	{ "display.fullscreen", _config_boolean, "true", "HALO_FULLSCREEN", _environment_value, _platform_desktop,
		"Where display.mode is empty: start borderless over the whole display;\n"
		"false starts in a window. F11 switches." },
	{ "display.mode", _config_string, "\"\"", "HALO_DISPLAY_MODE", _environment_value, _platform_desktop,
		"\"fullscreen\" takes the display (at display.resolution's mode),\n"
		"\"borderless\" is a window over the whole desktop, \"windowed\" a window\n"
		"(display.window_size). Empty: display.fullscreen's (true: borderless).\n"
		"On a Mac with a camera housing, borderless covers the whole screen, the\n"
		"strip beside the housing too (not a fullscreen Space, which sits below it).\n"
		"F11 switches to the window and back." },
	{ "display.monitor", _config_string, "\"main\"", "HALO_MONITOR", _environment_value, _platform_desktop,
		"The display the window opens on, centered, by its name as Frame Rate & Sync's Display\n"
		"row lists it (a name two displays share followed by \" (2)\"); \"main\" (or\n"
		"one not connected) the system's main display." },
	{ "display.resolution", _config_string, "\"native\"", "HALO_RESOLUTION", _environment_value, _platform_desktop,
		"What fullscreen and borderless draw at: \"native\", the display's own, or\n"
		"\"<width>x<height>\" (\"1920x1080\"), 640x480 or more. Fullscreen sets the\n"
		"display to it; borderless draws it scaled to the display." },
	{ "display.refresh_rate", _config_real, "0.0", "HALO_REFRESH_RATE", _environment_value, _platform_desktop,
		"Fullscreen's refresh rate, in Hz (the nearest the display has at the\n"
		"resolution); 0 keeps the display's own. Windows and an X server's own\n"
		"display only: Wayland, XWayland, gamescope and macOS keep theirs." },
	{ "display.resolution_scaling", _config_string, "\"native\"", "HALO_RESOLUTION_SCALING", _environment_value,
		_platform_desktop,
		"\"native\" draws at the window's resolution (fullscreen, the display's or\n"
		"display.resolution); \"original\" draws the Xbox's 640x480 and scales it\n"
		"up." },
	{ "display.render_scale", _config_real, RENDER_SCALE_DEFAULT, "HALO_RENDER_SCALE", _environment_value,
		_platform_all,
		"The fraction of the screen's pixels the game's 3D view draws, each way\n"
		"(0.25 to 1.0), which is scaled up to the display: 0.67 draws less than\n"
		"half the pixels, for a steadier frame rate and a cooler phone. 0: the\n"
		"device's. While Apple MetalFX upscales (display.temporal_aa \"metalfx\"):\n"
		"0.67 on a Mac, 0.5 on an iPhone of 3x pixels, 0.67 on another iPhone or\n"
		"an iPad. Without it: 1.0 on a Mac, 0.67 on an iPhone of 3x pixels, 0.8\n"
		"on another iPhone, 1.0 on an iPad; on Android 0.8, or about 1080 rows\n"
		"where 0.8 would draw more. Read at start on a phone or tablet. On a\n"
		"computer 1.0 draws all the display's pixels, and so does 0 but on a Mac\n"
		"and while NVIDIA DLSS or AMD FSR upscales Path Tracing\n"
		"(display.temporal_aa \"dlss\" or \"fsr\"): then 0 chooses the scale\n"
		"automatically by the output's resolution: 1.0 below 1920x1080, 0.67\n"
		"(Quality) to 2560x1440, 0.5 (Performance) to 3840x2160, 0.33 (Ultra\n"
		"Performance) above. The\n"
		"HUD and menus are drawn at the display's always. Vulkan scales up\n"
		"sharply (whole multiples of the pixels, then smoothed), and it\n"
		"multiplies display.supersampling." },
	{ "display.dynamic_resolution", _config_boolean, "false", "HALO_DYNAMIC_RESOLUTION", _environment_value,
		_platform_desktop,
		"On a computer: lower the render scale, in steps of 0.05 down to 0.5,\n"
		"while the graphics card cannot keep to the display's refresh rate (or\n"
		"display.max_fps where that is lower), and raise it again up to\n"
		"display.render_scale as it can, checked each second. Best with\n"
		"display.temporal_aa. The game plays the same." },
	{ "display.window_size", _config_string, "\"\"", "HALO_WINDOW_SIZE", _environment_value, _platform_desktop,
		"The window's size, \"<width>x<height>\" (\"1920x1080\"), 640x480 or more (it\n"
		"can be resized). Empty: display.window_scale's." },
	{ "display.window_scale", _config_integer, "2", "HALO_WINDOW_SCALE", _environment_value, _platform_desktop,
		"Where display.window_size is empty: the window's size as a multiple of\n"
		"640x480." },
	{ "display.vsync", _config_boolean, VSYNC_DEFAULT, "HALO_NO_VSYNC", _environment_set_is_false, _platform_all,
		"Wait for the display between frames; false draws as fast as possible\n"
		"(up to display.max_fps). Commented out under gamescope (the Steam Deck's\n"
		"Game Mode), true: each frame shown at a refresh, started just in time\n"
		"for it (display.low_latency), the smoothest and least latency there.\n"
		"On a Mac with a ProMotion or adaptive sync display, true: the display's\n"
		"rate follows the frames." },
	{ "display.low_latency", _config_string, "\"auto\"", "HALO_LOW_LATENCY", _environment_value, _platform_all,
		"With vsync on (Vulkan: Linux, the Steam Deck, Windows, Android), start\n"
		"each frame just in time for the refresh it is shown at, its input read\n"
		"then, with no frames queued ahead: \"on\" or \"auto\". \"off\" starts each\n"
		"frame as soon as at most one waits for the display. Either way the game\n"
		"is never more than a frame ahead of the display. On the Mac \"on\" and\n"
		"\"auto\" also start each frame with vsync off just in time for the GPU,\n"
		"with at most one frame before it still on the GPU." },
	{ "display.vrr", _config_string, "\"auto\"", "HALO_VRR", _environment_value, _platform_desktop,
		"For a display of variable refresh (G-SYNC, FreeSync): \"on\" presents\n"
		"with vsync and holds the frames display.vrr_cap_margin a second under\n"
		"the refresh rate (117 at 120 Hz; display.max_fps where it is lower), so\n"
		"the display refreshes as each frame is ready, without tearing or vsync's\n"
		"lag.\n"
		"\"auto\": on where the system says VRR is active (gamescope: the Steam\n"
		"Deck, the Steam Frame; a Linux desktop whose display has it on; a Mac\n"
		"screen with ProMotion or a variable Adaptive-Sync rate), else off\n"
		"(Windows says nothing of it: turn it on here). \"off\": never. Not\n"
		"with battery saver on." },
	{ "display.vrr_cap_margin", _config_integer, "3", "HALO_VRR_CAP_MARGIN", _environment_value, _platform_desktop,
		"With display.vrr on, how many frames a second under the refresh rate\n"
		"the game holds its frames (1 to 10), so that they stay inside the\n"
		"display's VRR range and never reach the refresh rate, where vsync takes\n"
		"over. Lower is closer to the most frames; higher is safer on a display\n"
		"with a narrow range." },
	{ "display.max_fps", _config_integer, "0", "HALO_MAX_FPS", _environment_value, _platform_desktop,
		"With vsync off, the most frames a second: 0 for twice the display's\n"
		"refresh rate, -1 for no limit (which can hang some Intel graphics). On\n"
		"Linux, the display's refresh rate or a whole fraction of it (60 at\n"
		"60 Hz, 30) shows the frames in step with the display, as vsync does." },
	{ "display.step_in_wait", _config_boolean, "false", "HALO_STEP_IN_WAIT", _environment_value, _platform_all,
		"Run a tick of the game that falls due while a frame waits for its time\n"
		"(display.max_fps, display.vrr's cap, or with vsync and display.low_latency\n"
		"the display) in that wait, in every game, so that the frame after it\n"
		"does not carry the tick and starts later, its input fresher. Its input\n"
		"is read no earlier than the frame would have read it. false: only in an\n"
		"OpenH1 network game, and only in display.max_fps's wait, as before." },
	{ "display.menu_max_fps", _config_integer, "0", "HALO_MENU_MAX_FPS", _environment_value, _platform_desktop,
		"While the main menu's map is up (the main menu, its menus and the\n"
		"lobby, over no game), the most frames a second, with vsync on or off:\n"
		"0 for the display's refresh rate (60 where it is unknown), -1 for\n"
		"display.max_fps's alone. A cap below the game's keeps the menus from\n"
		"drawing hundreds of frames a second (a GPU's coil whine, the power).\n"
		"Not in a game, nor its pause menu, nor the loading screens." },
	{ "display.stats_log", _config_boolean, "false", "HALO_STATS_LOG", _environment_value, _platform_all,
		"A line a second in the log with the frame rate, the mode, the map, the\n"
		"renderer and the size of the 3D view, so a graphics bug's report or two\n"
		"builds compared say which of them was running and at what frame rate\n"
		"(with frame generation, the frames shown a second too: shown=). Nothing\n"
		"is sent anywhere; off by default." },
	{ "display.mcc_texture_prepare_mb", _config_integer, "0", "HALO_MCC_TEXTURE_PREPARE_MB", _environment_value, _platform_desktop,
		"MCC only: prepare large non-paletted textures during loading, within\n"
		"this estimated GPU memory budget in MiB (0 disables, maximum 512).\n"
		"Does not change texture quality or the Xbox/Custom Edition caches." },
	{ "display.battery_saver", _config_string, "\"off\"", "HALO_BATTERY_SAVER", _environment_value, _platform_all,
		"Draw less, for a longer battery and a cooler machine: \"on\", \"off\", or\n"
		"\"auto\", on while the machine runs on its battery. On, each frame stays\n"
		"for a whole number of the display's refreshes, 30 to 60 frames a second\n"
		"(60 at 60 or 120 Hz, 45 at 90), and the settings display.graphics chooses\n"
		"that are not set here are drawn as \"classic\" draws them. The game\n"
		"plays the same. Not in VR, whose headset paces its frames." },
	{ "display.graphics", _config_string, "\"enhanced\"", "HALO_GRAPHICS", _environment_value, _platform_all,
		"The 3D view's look: \"classic\" as the Xbox drew it; \"enhanced\" with this\n"
		"port's improvements together (anti-aliasing, sharper textures and\n"
		"shadows, models' detail and lighting for each pixel, the enhanced\n"
		"dynamic lights), the same on every machine (a renderer that lacks one\n"
		"draws without it). Each of those settings, set here, wins over it." },
	{ "display.anti_aliasing", _config_string, GRAPHICS_ANTI_ALIASING, "HALO_ANTI_ALIASING", _environment_value,
		_platform_all,
		"Smoothing of jagged edges, which the Xbox did not have: \"off\"; \"fxaa\"\n"
		"or \"smaa\" smooth the 3D view once it is drawn (the HUD and menus stay\n"
		"sharp); \"msaa2x\" or \"msaa4x\" draw with that many samples a pixel.\n"
		"On a computer \"smaa\" looks as good as MSAA for much less of the GPU,\n"
		"and display.temporal_aa better still; MSAA is best on phones and in VR.\n"
		"An older version's \"msaa8x\" is read as \"msaa4x\". Each combines with\n"
		"display.supersampling." GRAPHICS_CHOOSES },
	{ "display.temporal_aa", _config_string, TEMPORAL_AA_DEFAULT, "HALO_TEMPORAL_AA", _environment_value, _platform_all,
		"A temporal technique over the 3D view, at any render scale (the native\n"
		"one too): \"off\"; \"fsr\", AMD FSR 4's upscaler (Vulkan: Linux,\n"
		"Windows, on eligible AMD GPUs), which takes display.anti_aliasing's\n"
		"place and draws the HUD at the display's resolution; \"dlss\", NVIDIA\n"
		"DLSS (DLAA at render scale 1), the same way, on Vulkan with an NVIDIA\n"
		"GPU where the game has its DLSS module (else off); \"metalfx\", Apple\n"
		"MetalFX's temporal scaler, the same way, on Metal (macOS, iOS; else\n"
		"off). Not in VR (docs/temporal-aa.md). Commented out: \"metalfx\" where\n"
		"the GPU has MetalFX's temporal scaler (Apple silicon, an A14 or later),\n"
		"else \"off\"." },
	{ "display.frame_generation", _config_string, "\"off\"", "HALO_FRAME_GENERATION", _environment_value,
		_platform_desktop,
		"A frame generated between each two the game draws, shown between them,\n"
		"for up to twice the frames on screen: \"off\", or \"dlss\", NVIDIA DLSS\n"
		"Frame Generation (Vulkan, an RTX 40 or later, with the DLSS add-on).\n"
		"It needs display.temporal_aa on (its motion). The game's own frames,\n"
		"their input and their latency stay as they were, plus about half a\n"
		"frame; best where the game already runs at 60 or more. With\n"
		"display.hdr too (HDR10). Not in split screen or VR\n"
		"(docs/temporal-aa.md)." },
	{ "display.temporal_aa_sharpness", _config_real, "0.8", "HALO_TEMPORAL_AA_SHARPNESS", _environment_value,
		_platform_all,
		"How much display.temporal_aa \"fsr\" or \"metalfx\" sharpens its\n"
		"picture, 0.0 to 1.0: AMD FSR's own sharpening (RCAS; MetalFX's output\n"
		"through the same), which offsets the softness of a render scale below\n"
		"1. 0.0 none. DLSS ignores it." },
	{ "display.supersampling", _config_real, "1.0", "HALO_SUPERSAMPLING", _environment_value, _platform_desktop,
		"Draw the game at this many times the display's resolution each way, 1.0\n"
		"to 2.0, and scale it down to the display: smoother edges and finer\n"
		"detail, for 1.56 (1.25) to 4 (2.0) times the graphics card's work. 1.0\n"
		"draws the display's pixels. display.anti_aliasing's smoothing is drawn\n"
		"at the larger resolution. Not with display.resolution_scaling =\n"
		"\"original\", nor on iOS." },
	{ "display.interpolation", _config_boolean, "true", "HALO_INTERPOLATION", _environment_value, _platform_all,
		"Draw a frame for every display refresh, blending between the game's 30\n"
		"ticks a second; false keeps the original 30 frames a second." },
	{ "display.menu_cursor", _config_string, "\"on\"", "HALO_MENU_CURSOR", _environment_value, _platform_desktop,
		"The menus' pointer for the mouse: \"on\", the game's blue arrow, as tall\n"
		"a share of the screen's lines as Halo PC's at any resolution, times\n"
		"display.menu_cursor_scale; or \"off\" for the system's pointer. The\n"
		"older sizes \"small\", \"large\" and \"extra_large\" (18, 32 or 40 of the\n"
		"menus' 480 lines) still apply while the scale is 1.0; \"medium\" is \"on\"." },
	{ "display.menu_cursor_scale", _config_real, "1.0", "HALO_MENU_CURSOR_SCALE", _environment_value,
		_platform_desktop,
		"The menus' blue arrow this many times Halo PC's size, 0.1 to 64.0\n"
		"(1.0: the same share of the screen's lines as Halo PC's); at most\n"
		"2048 pixels tall." },
	{ "display.menu_scroll_speed", _config_integer, "1", "HALO_MENU_SCROLL_SPEED", _environment_value, _platform_desktop,
		"With GOAT H1's menus (display.goat_menus): the rows GOAT Settings' list\n"
		"moves for each notch of the mouse wheel, 1 to 5; 1 as before." },
	{ "display.menu_smooth_scroll", _config_boolean, "true", "HALO_MENU_SMOOTH_SCROLL", _environment_value, _platform_all,
		"With GOAT H1's menus (display.goat_menus): their lists and tabs glide\n"
		"as the wheel or the d-pad scrolls them; false moves them at once (less\n"
		"motion)." },
	{ "display.direct_camera", _config_boolean, "true", "HALO_DIRECT_CAMERA", _environment_value, _platform_all,
		"Point the view where the player aims now instead of where the last\n"
		"tick left it: the view turns the frame the mouse, the touch swipe or\n"
		"the gyroscope moves, not up to two ticks (66 ms) later. In first\n"
		"person on foot (not in the VR mode) the view also stands where the\n"
		"newest step left the player, and the gun and hands show the newest\n"
		"step's pose; in a vehicle's seat (first or third person, not in the\n"
		"VR mode) the vehicle and the view from it are drawn as its newest\n"
		"step left it: not a tick (33 ms) behind." },
	{ "display.fov", _config_real, "0.0", "HALO_FOV", _environment_value, _platform_all,
		"The view's field of view on foot and in a passenger's seat seen in\n"
		"first person, in degrees across at 16:9 (20 to 150, or to 160 with\n"
		"display.panini on); 0 keeps the stock view. The third-person seats\n"
		"take display.vehicle_fov's. Cinematics and scripted cameras keep\n"
		"their own.", _scope_player },
	{ "display.vehicle_fov", _config_string, "\"default\"", "HALO_VEHICLE_FOV", _environment_value, _platform_all,
		"The view's field of view in a vehicle's seat seen in third person (a\n"
		"driver's, a gunner's), getting in and out too: \"default\" keeps the\n"
		"stock view, \"match\" takes display.fov's, and a number is degrees\n"
		"across at 16:9 (20 to 150, or to 160 with display.panini on). A seat\n"
		"seen in first person (a passenger's) takes display.fov's.", _scope_player },
	{ "display.scale_scoped_fov", _config_boolean, "false", "HALO_SCALE_SCOPED_FOV", _environment_value, _platform_all,
		"Zoom a scope from the view's own field of view (display.fov,\n"
		"display.vehicle_fov): each zoom level magnifies it as much as the\n"
		"Xbox's magnifies the stock view (the tangent of half the angle\n"
		"scaled by the player's over the stock one's). false keeps the\n"
		"Xbox's: every zoom level is the weapon's own, whatever the view.", _scope_player },
	{ "display.panini", _config_real, "0.0", "HALO_PANINI", _environment_value, _platform_all,
		"Draw the 3D view through the Panini projection, at this strength\n"
		"(Panini's d), 0 to 1; 0 off. At a wide field of view what is at the\n"
		"sides keeps its shape instead of stretching: 1 keeps it true along\n"
		"the horizon. The view sees as far to the sides; its middle is drawn\n"
		"larger. The HUD and the menus are not curved. Not in the VR build.", _scope_player },
	{ "display.panini_vertical", _config_real, "0.0", "HALO_PANINI_VERTICAL", _environment_value, _platform_all,
		"With display.panini, its vertical compression (Panini's s), 0 to 1:\n"
		"0 keeps the shapes at the sides; more straightens the floors and\n"
		"ceilings above and below the middle, stretching the sides taller.", _scope_player },
	{ "display.draw_distance", _config_real, "1024.0", "HALO_DRAW_DISTANCE", _environment_value, _platform_all,
		"How far the world is drawn: the far clip plane, in world units\n"
		"(about 3 m each), 1024 (the game's own) to 10000. Drawing alone: the\n"
		"game plays the same. A script's nearer far clip is kept.", _scope_player },
	{ "display.viewmodel_fov", _config_real, "0.0", "HALO_VIEWMODEL_FOV", _environment_value, _platform_all,
		"The first-person weapon's and hands' field of view, in degrees across\n"
		"at 16:9 (20 to 150); 0 keeps the weapon's stock view, also when\n"
		"display.fov widens the world.", _scope_player },
	{ "display.viewmodel_offset_x", _config_real, "0.0", "HALO_VIEWMODEL_OFFSET_X", _environment_value, _platform_all,
		"The first-person weapon and hands moved right (negative: left) on\n"
		"the screen, in centimeters (-20 to 20), for every weapon; 0 keeps them\n"
		"where the game draws them. With display.viewmodel_fov, as far on the\n"
		"screen as at the weapon's stock view. Not in VR.", _scope_player },
	{ "display.viewmodel_offset_y", _config_real, "0.0", "HALO_VIEWMODEL_OFFSET_Y", _environment_value, _platform_all,
		"The first-person weapon and hands moved up (negative: down), in\n"
		"centimeters (-20 to 20), as far on the screen at any\n"
		"display.viewmodel_fov; 0 keeps them where the game draws them.", _scope_player },
	{ "display.viewmodel_offset_z", _config_real, "0.0", "HALO_VIEWMODEL_OFFSET_Z", _environment_value, _platform_all,
		"The first-person weapon and hands moved forward, away from the view\n"
		"(negative: closer), in centimeters (-20 to 20); 0 keeps them where\n"
		"the game draws them.", _scope_player },
	{ "display.viewmodel_pitch", _config_real, "0.0", "HALO_VIEWMODEL_PITCH", _environment_value, _platform_all,
		"The first-person weapon and hands turned, muzzle up (negative: down),\n"
		"in degrees (-15 to 15), about their middle, for every weapon; 0 keeps\n"
		"them as the game draws them. The aim does not move. Not in VR.\n"
		"Each weapon's own offsets, added to these: [display.viewmodel_weapon.\n"
		"\"<tag path>\"] tables of x, y, z, pitch, yaw and roll (Settings, in a\n"
		"game: First Person's WEAPON POSITION, THIS WEAPON).", _scope_player },
	{ "display.viewmodel_yaw", _config_real, "0.0", "HALO_VIEWMODEL_YAW", _environment_value, _platform_all,
		"The first-person weapon and hands turned, muzzle right (negative:\n"
		"left), in degrees (-15 to 15); 0 keeps them as the game draws them.", _scope_player },
	{ "display.viewmodel_roll", _config_real, "0.0", "HALO_VIEWMODEL_ROLL", _environment_value, _platform_all,
		"The first-person weapon and hands tilted, top to the right (negative:\n"
		"left), in degrees (-15 to 15); 0 keeps them as the game draws them.", _scope_player },
	{ "display.lowered_reticle", _config_boolean, "false", "HALO_LOWERED_RETICLE", _environment_value, _platform_all,
		"Draw the reticle below the middle of the view, as Halo 2 and 3 do\n"
		"(display.lowered_reticle_amount: how far). The view looks a little\n"
		"above the aim, so shots go where the reticle points; a scope's zoom\n"
		"brings it back to the middle. Only this machine's view changes. Not\n"
		"in VR.", _scope_player },
	{ "display.lowered_reticle_amount", _config_real, "10.0", "HALO_LOWERED_RETICLE_AMOUNT", _environment_value,
		_platform_all,
		"With display.lowered_reticle, how far below the middle the reticle\n"
		"is, in percent of the view's height (0 to 30); 10 is about Halo 2's\n"
		"and Halo 3's.", _scope_player },
	{ "display.headshot_indicator", _config_boolean, "false", "HALO_HEADSHOT_INDICATOR", _environment_value,
		_platform_all,
		"A red dot in the stock pistol's and sniper rifle's reticle when the\n"
		"shot, bent by the game's autoaim, would hit the aim assist's target's\n"
		"head (red reticle or not), as later Halo games draw it,\n"
		"in place of the sniper rifle's own; only with display.high_res_hud,\n"
		"whose reticles have it. Not on a map's own weapons or reticles. Only\n"
		"this machine's view changes. A network game's host may forbid it\n"
		"(network.allow_headshot_indicator).", _scope_player },
	{ "display.viewmodel_visible", _config_boolean, "true", "HALO_VIEWMODEL_VISIBLE", _environment_value, _platform_all,
		"Draw the first-person weapon, hands and what is attached to them.\n"
		"Off, they are not drawn; firing, animation, sound and lights go on.", _scope_player },
	{ "display.passenger_third_person", _config_boolean, "false", "HALO_PASSENGER_THIRD_PERSON", _environment_value, _platform_all,
		"Third-person Warthog and Scorpion passengers. Weapon zoom is disabled.", _scope_player },
	{ "display.high_res_hud", _config_boolean, "true", "HALO_HIGH_RES_HUD", _environment_value, _platform_all,
		"Draw the HUD (meters, counters, panels, motion sensor, reticles,\n"
		"waypoints, scopes, message icons) from the high-res assets: Aerocatia's\n"
		"and Jessie's art from Halo PC Restored, 4x the maps' bitmaps;\n"
		"false draws the maps' own bitmaps." },
	{ "display.hd_effects", _config_boolean, "true", "HALO_HD_EFFECTS", _environment_value, _platform_all,
		"Draw stock effects sharper (for now the Assault Rifle's first-person\n"
		"muzzle flash): redrawn at 4x from your own maps' bitmaps, once, and\n"
		"kept in the data folder's hd_effects (port/linux/src/hd_effects.h).\n"
		"A mod's bitmap of the same effect is drawn instead; a map's own or\n"
		"modded effect is left as it is. false draws the maps' own bitmaps." },
	{ "display.mcc_import", _config_boolean, "false", "HALO_MCC_IMPORT_ON", _environment_value, _platform_desktop,
		"Draw and play what Import from MCC built from your own MCC install\n"
		"(sharper weapon and vehicle textures, their material maps, MCC's\n"
		"clearer English dialogue), kept in the data folder's mcc_import. A\n"
		"mod's file of the same tag wins. false plays the maps' own." },
	{ "display.spartan_link", _config_string, "\"medium\"", "HALO_SPARTAN_LINK", _environment_value, _platform_all,
		"The Spartan link: live feeds of your living teammates' views beside\n"
		"the motion tracker, each with their name, shield and distance, shown\n"
		"and hidden with controls.spartan_link (a controller's D-pad Down).\n"
		"Co-op and team games only (not Pro 2v2, nor a team game whose host\n"
		"turned it off: game.spartan_link). \"small\", \"medium\" or \"large\"\n"
		"feeds; \"off\": the key does nothing." },
	{ "display.spartan_link_position", _config_string, "\"bottom\"", "HALO_SPARTAN_LINK_POSITION", _environment_value,
		_platform_all,
		"Where the Spartan link's feeds are (display.spartan_link): \"bottom\",\n"
		"in a row beside the motion tracker; \"top\", hung from the view's top\n"
		"edge between the HUD's panels." },
	{ "display.spartan_link_stats", _config_boolean, "true", "HALO_SPARTAN_LINK_STATS", _environment_value, _platform_all,
		"The teammate's name, shield and health under each Spartan link feed\n"
		"(display.spartan_link); false, the feeds alone." },
	{ "display.score_popups", _config_boolean, "true", "HALO_SCORE_POPUPS", _environment_value, _platform_all,
		"Campaign scoring's pop-ups (campaign.scoring): the points of each kill,\n"
		"grouped (one \"+150 Triple Kill\"), small at the view's right for a\n"
		"moment (campaign_score_hud.c); false: none, the scoreboard still has the\n"
		"scores. Each player profile's own.", _scope_player },
	{ "display.score_corner", _config_boolean, "true", "HALO_SCORE_CORNER", _environment_value, _platform_all,
		"Campaign scoring's score corner (campaign.scoring): at the HUD's bottom\n"
		"right, as a multiplayer HUD shows scores, your score and the leader's\n"
		"(or the next's, if you lead) over bars, counting up as points land\n"
		"(campaign_score_hud.c); false: none. Each player profile's own.", _scope_player },
	{ "display.spartan_link_shown", _config_boolean, "false", "HALO_SPARTAN_LINK_SHOWN", _environment_value, _platform_all,
		"Whether the Spartan link is shown (display.spartan_link): the key\n"
		"turns it on and off and it stays so from game to game, each player\n"
		"profile's own.", _scope_player },
	{ "display.spartan_link_hint", _config_boolean, "false", "HALO_SPARTAN_LINK_HINT", _environment_value, _platform_all,
		"Whether the Spartan link's key has been shown to this player (once,\n"
		"in their first co-op or team game that has the link).", _scope_player },
	{ "display.hud_button_style", _config_string, "\"classic\"", "HALO_HUD_BUTTON_STYLE", _environment_value, _platform_all,
		"High-res gameplay controller buttons: classic uses the Xbox's stencils;\n"
		"gems uses shaded Xbox faces; menu_gems uses the menu's button art.\n"
		"Requires display.high_res_hud.", _scope_player },
	/* (OpenCE's button glyphs: port/linux/game/controller_glyphs.c) */
	{ "display.hud_button_style_xbox", _config_string, "\"classic\"", "HALO_HUD_BUTTON_STYLE_XBOX", _environment_value, _platform_all,
		"Remembered automatic Xbox style: classic, gems, menu_gems, xbox_modern." },
	{ "display.hud_button_style_ps", _config_string, "\"ps_classic\"", "HALO_HUD_BUTTON_STYLE_PS", _environment_value, _platform_all,
		"Remembered automatic PlayStation style: ps_classic, ps_gems, ps_dark_gems, ps_modern." },
	{ "display.hud_button_style_switch", _config_string, "\"switch_classic\"", "HALO_HUD_BUTTON_STYLE_SWITCH", _environment_value, _platform_all,
		"Remembered automatic Switch style: switch_classic, switch_gems, switch_modern." },
	{ "display.hud_bumper_style", _config_string, "\"original\"", "HALO_HUD_BUMPER_STYLE", _environment_value, _platform_all,
		"Xbox Classic, Gems and Dark Gems bumpers: original (black/white) or modern\n"
		"(LB/RB). Shared by local players, including automatic button detection.\n"
		"Requires high_res_hud; other button styles keep their own artwork." },
	{ "input.auto_button_detection", _config_boolean, "true", "HALO_AUTO_BUTTON_DETECTION", _environment_value, _platform_all,
		"Limit Button Style to the assigned controller's family. Unknown devices\n"
		"keep the manual choice. Device detection itself is always available." },
	{ "display.menu_pictures", _config_boolean, "true", "HALO_MENU_PICTURES", _environment_value, _platform_desktop,
		"Draw the menus' pictures of the missions and the multiplayer maps again,\n"
		"sharp, from your own maps: once, as the main menu first shows (\"Preparing\n"
		"menu pictures\", about a second each), kept in the data folder's\n"
		"menu_pictures; false keeps the originals." },
	{ "display.high_res_text", _config_boolean, "true", "HALO_HIGH_RES_TEXT", _environment_value, _platform_all,
		"Draw the menus', HUD's and console's text with the fonts in\n"
		"port/assets/fonts (Cyborg Interface Gothic, Hack) at the resolution\n"
		"the game draws at, and the menus' titles from port/assets/titles;\n"
		"false draws the maps' bitmap fonts and titles." },
	{ "display.high_res_text_fit", _config_boolean, "false", "HALO_HIGH_RES_TEXT_FIT", _environment_value,
		_platform_all,
		"With the high-res text, a run of text the font sets much wider than the\n"
		"map's font tag (more than a tenth of the font's ascent closer each\n"
		"character would take) has its characters that much closer, then its\n"
		"widest gaps between letters narrowed, down to its narrowest, until it\n"
		"fits the room the game gives it; false (the default) lays such a run\n"
		"with the font's own spacing, centered, over the space either side." },
	{ "display.shadow_resolution", _config_integer, GRAPHICS_SHADOW_RESOLUTION, "HALO_SHADOW_RESOLUTION",
		_environment_value, _platform_all,
		"The size the objects' shadows are drawn at, in pixels each way: 128 as\n"
		"on the Xbox, or 256, 512 or 1024 for smoother edges, as soft." GRAPHICS_CHOOSES },
	{ "display.ray_tracing", _config_string, "\"off\"", "HALO_RAY_TRACING", _environment_value, _platform_all,
		"Ray tracing together (work in progress, off by default): \"auto\", \"on\"\n"
		"or \"off\". On, display.shadows and display.ambient_occlusion are\n"
		"\"ray_traced\", and display.rt_reflections and display.rt_bounce on, each\n"
		"set here winning over it; off, they are as before. \"auto\" is on where\n"
		"the GPU and its Vulkan driver have ray queries and display.graphics is\n"
		"\"enhanced\", off elsewhere (Metal, Android, older GPUs, the VR mode)." },
	{ "display.ray_traced_lighting", _config_boolean, "false", "HALO_RAY_TRACED_LIGHTING", _environment_value,
		_platform_all,
		"Path Tracing: full real-time path-traced lighting, shadows, and\n"
		"reflections on the GPU (wavefront path tracing with ReSTIR DI/GI,\n"
		"SHaRC radiance cache, and DLSS Ray Reconstruction where available).\n"
		"Requires a Vulkan GPU with hardware ray queries and\n"
		"display.dynamic_lights \"enhanced\"; off elsewhere." },
	{ "display.time_of_day", _config_string, "\"default\"", "HALO_TIME_OF_DAY", _environment_value, _platform_all,
		"Path Tracing Time of Day: overrides outdoor sun elevation, warmth,\n"
		"and physical sky atmosphere offline (or online when the host picks\n"
		"\"players\"): \"default\", \"dawn\", \"morning\", \"noon\",\n"
		"\"golden_hour\", \"sunset\", \"twilight\", or \"cycle\" (live sun sweep)." },
	{ "display.setup_completed", _config_boolean, "false", "HALO_SETUP_COMPLETED", _environment_value,
		_platform_all,
		"Whether the first-run visual experience setup has been completed." },
	{ "display.shadows", _config_string, "\"classic\"", "HALO_SHADOWS", _environment_value, _platform_all,
		"The objects' shadows on the level: \"classic\" as the game draws them\n"
		"(each drawn into a map, blurred and laid over the ground under it), or\n"
		"\"ray_traced\": each traced by the GPU's ray queries through the\n"
		"objects' own shapes, in the same direction and darkness, soft at their\n"
		"edges, with none of the classic shadows' work on the processor; where\n"
		"the GPU and its Vulkan driver have ray queries (\"classic\" elsewhere,\n"
		"Metal included). docs/world-ao.md, \"Ray-traced shadows\"." RAY_TRACING_CHOOSES },
	{ "display.contact_shadows", _config_boolean, "true", "HALO_CONTACT_SHADOWS", _environment_value, _platform_all,
		"Small, sharp shadows where the objects meet the level (under their\n"
		"feet, against a wall), found from the depth on the GPU, beside the\n"
		"classic shadows; not drawn where display.shadows \"ray_traced\" is\n"
		"(its rays find the same contact). Vulkan; Metal draws none yet." },
	{ "display.rt_reflections", _config_boolean, "false", "HALO_RT_REFLECTIONS", _environment_value, _platform_all,
		"Reflections traced by the GPU's ray queries through the level and\n"
		"the objects, in place of the shiny surfaces' fixed cube maps (the\n"
		"polished floors, glass, water, the Covenant's metals), through the\n"
		"game's own reflection masks, at the same strength and tint; the cube\n"
		"map where a ray leaves the scene. Mirror-like only for now. Vulkan\n"
		"where the device has ray queries (the cube maps elsewhere); best with\n"
		"debug.rt_render_geometry. docs/rt-plan/2-reflections.md." RAY_TRACING_CHOOSES },
	{ "display.menus", _config_string, "\"pc\"", "HALO_MENUS", _environment_value, _platform_all,
		"The menus: \"pc\" for the PC version's main menu (port/assets/menus,\n"
		"and a menus folder here for your own), \"xbox\" for the Xbox's." },
	{ "display.menu_engine", _config_string, "\"new\"", "HALO_MENU_ENGINE", _environment_value, _platform_all,
		"What runs the PC menus' generated screens: \"classic\" the game's\n"
		"widgets, built from the menus' files; \"new\" the port's menu engine,\n"
		"from the menus' model (docs/menu_engine.md), drawn the same way." },
	{ "display.goat_menus", _config_boolean, "true", "HALO_GOAT_MENUS", _environment_value, _platform_all,
		"Settings in the GOAT layout (with display.menu_engine \"new\"): one\n"
		"screen of tabs, each its rows of Settings' pages, changed in place and\n"
		"kept with APPLY. Off: Settings' own tabs and pages." },
	{ "input.menu_repeat_delay", _config_integer, "500", "HALO_MENU_REPEAT_DELAY", _environment_value,
		_platform_all,
		"With GOAT H1's menus (display.goat_menus): how long a held stick, or\n"
		"a held D-pad on the stock-drawn screens, waits, in milliseconds (150\n"
		"to 2000), before it repeats in the menus. Off, the stock repeats." },
	{ "input.menu_repeat_speed", _config_integer, "10", "HALO_MENU_REPEAT_SPEED", _environment_value,
		_platform_all,
		"With GOAT H1's menus (display.goat_menus): how many times a second a\n"
		"held stick, or a held D-pad on the stock-drawn screens, repeats after\n"
		"input.menu_repeat_delay (2 to 30). Off, the stock repeats." },
	{ "display.safe_area", _config_integer, "100", "HALO_SAFE_AREA", _environment_value, _platform_all,
		"The part of the screen, in percent of its width and height (85 to 100), that the menus and\n"
		"the HUD keep inside, for a TV that cuts off its picture's edges\n"
		"(overscan). 100 (the default) is the whole screen; 90 a TV's usual\n"
		"safe area." },
	{ "display.menu_galaxy", _config_string, "\"auto\"", "HALO_MENU_GALAXY", _environment_value, _platform_all,
		"The menus' galaxy sky (a screen's sky=\"galaxy\", docs/menu_screens.md),\n"
		"Vulkan only: \"auto\" (or \"live\"/\"stored\") draws the smooth live\n"
		"particle sky; \"off\" keeps ui.map's original bitmap. Other renderers\n"
		"keep it." GRAPHICS_CHOOSES },
	{ "display.menu_stars_brightness", _config_real, "1.0", "HALO_MENU_STARS_BRIGHTNESS", _environment_value,
		_platform_all,
		"With display.menu_galaxy: the menu sky's baked stars and the galaxy's\n"
		"point stars this many times as bright, 1.0 (as the original) to 4.0." },
	{ "display.menu_planet_bump", _config_real, "0.0", "HALO_MENU_PLANET_BUMP", _environment_value,
		_platform_all,
		"With display.menu_galaxy: the menu planet's surface relief, from its\n"
		"own texture's fine detail, 0.0 (none, as the original) to 2.0." },
	{ "display.menu_pins", _config_string, "\"\"", "HALO_MENU_PINS", _environment_value, _platform_all,
		"The rows pinned in GOAT Settings (display.goat_menus), its PINNED tab's:\n"
		"their ids (\"<page>:<key>\") split by spaces, in the order pinned. R3,\n"
		"or a click on a row's pin mark, pins it or unpins it." },
	{ "display.menu_language", _config_string, "\"maps\"", "HALO_MENU_LANGUAGE", _environment_value, _platform_all,
		"The PC menus' language: \"maps\" for the language of the Custom Edition\n"
		"whose loc.map is in custom_maps (as that edition shows them; English\n"
		"without one), \"english\" for English. The port's own lines are English." },
	{ "display.player_names", _config_string, "\"all\"", "HALO_PLAYER_NAMES", _environment_value, _platform_all,
		"In multiplayer, whose names are drawn above their heads: \"all\",\n"
		"\"allies\", \"enemies\" or \"none\". An enemy's shows only within the\n"
		"motion sensor's reach, in sight and not camouflaged; none show if the\n"
		"gametype's motion tracker shows no players, only allies' if it shows\n"
		"only friends." },
	{ "display.player_name_scale", _config_real, "0.75", "HALO_PLAYER_NAME_SCALE", _environment_value, _platform_all,
		"How large the players' names are drawn: 1.0 three quarters of the size of\n"
		"the HUD's text, 0.25 to 4." },
	{ "display.hide_hud", _config_boolean, "false", "HALO_HIDE_HUD", _environment_value, _platform_all,
		"Hide the HUD, the reticle, the clock, the teammates' marks and the names\n"
		"over the players, for clean footage and screenshots. The Hide HUD key\n"
		"(controls.hide_hud) shows and hides them in a game, over map loads; this\n"
		"is their state as the game starts. Scripts still hide the HUD in\n"
		"cutscenes." },
	{ "display.match_timer", _config_boolean, "false", "HALO_MATCH_TIMER", _environment_value, _platform_all,
		"Draw the match clock at the bottom right in multiplayer. It counts up\n"
		"from the game's first tick, which the items' respawn periods count from\n"
		"too: a weapon is back on the map at every multiple of its period on the\n"
		"clock. In the campaign and co-op it is the mission's timer: the level's\n"
		"game time, which stops while the game is paused." },
	{ "display.state_file", _config_boolean, "false", "HALO_STATE_FILE", _environment_value, _platform_all,
		"Write the game's state to game_state.json in the data root, for stream\n"
		"overlays and scene switchers: state (loading, menu, cutscene, paused,\n"
		"playing), map, mode, clock (seconds), and the first player's score,\n"
		"kills and deaths. Written only when it changes, at most four times a\n"
		"second, and replaced whole (never half written)." },
	{ "display.input_display", _config_boolean, "false", "HALO_INPUT_DISPLAY", _environment_value, _platform_all,
		"Draw each player's input at the bottom right of their view: the move\n"
		"stick (or W, A, S, D), the look, the fire trigger and the actions held\n"
		"(grenade, melee, jump, crouch, reload, action, swap, flashlight). In a\n"
		"demo's playback, the recorded input. Hide HUD hides it." },
	{ "display.subtitles", _config_boolean, "false", "HALO_SUBTITLES", _environment_value, _platform_all,
		"Show the campaign's dialogue (the radio, the cutscenes, the Marines'\n"
		"conversations) as subtitles at the bottom of the screen while each line\n"
		"plays, with its speaker where the sound's name gives it. The lines are\n"
		"read from your own copy of Halo: The Master Chief Collection: its\n"
		"halo1/prebuild/paks/initial_textures.s3dpak, found in the install\n"
		"paths.mcc names, in the mcc_maps folder's prebuild/paks, or in Steam's\n"
		"libraries (paths.steam's first); without it none are shown. Nothing\n"
		"of MCC's comes with the game." },
	{ "display.subtitles_language", _config_string, "\"game\"", "HALO_SUBTITLES_LANGUAGE", _environment_value,
		_platform_all,
		"The subtitles' language: \"game\" (game.language's, English for\n"
		"none) or one of MCC's: \"english\", \"french\", \"german\", \"italian\",\n"
		"\"spanish\", \"latam_spanish\", \"portuguese\", \"japanese\", \"korean\",\n"
		"\"chinese\" or \"chinese_simplified\". A line with letters the game's\n"
		"font cannot draw is shown in English." },
	{ "display.subtitles_plate", _config_string, "\"standard\"", "HALO_SUBTITLES_PLATE", _environment_value,
		_platform_all,
		"The dark plate behind each subtitle: \"standard\" (see-through, as\n"
		"before), \"solid\" (opaque) or \"none\" (the text and its outline only)." },
	{ "display.perf_overlay", _config_string, "\"off\"", "HALO_PERF_OVERLAY", _environment_value, _platform_all,
		"The performance overlay, in display.perf_overlay_corner's corner: \"off\";\n"
		"\"simple\", the frame rate averaged over half a second, green at 30 and\n"
		"over (the console's display_framerate draws it too), and with frame\n"
		"generation the frames shown as well (\"54 drawn / 108 shown\"); or\n"
		"\"detailed\", with the frame's time, the 1% low over the last 10\n"
		"seconds, and a frame's milliseconds on the GPU (as the backend measures\n"
		"it), the renderer's thread, waiting for the display and on the game's\n"
		"thread. An older version's display.show_fps or display.show_frame_rate\n"
		"= true reads as \"simple\"." },
	{ "display.perf_overlay_corner", _config_string, "\"bottom_right\"", "HALO_PERF_OVERLAY_CORNER",
		_environment_value, _platform_all,
		"The performance overlay's corner: \"bottom_right\" (the console's\n"
		"place), \"bottom_left\", \"top_right\" or \"top_left\". The frame rate\n"
		"sits in the corner and the detailed view's times beside it, toward\n"
		"the middle." },
	{ "display.benchmark_pacing", _config_string, "\"uncapped\"", "HALO_BENCHMARK_PACING", _environment_value,
		_platform_all,
		"The built-in benchmark's frame pacing (Settings > Video > Frame Rate &\n"
		"Sync > Performance Tools' RUN BENCHMARK, halo --benchmark:\n"
		"port/linux/game/benchmark.c):\n"
		"\"uncapped\", vsync, variable refresh and the frame cap off for the run,\n"
		"what the computer can draw; \"settings\", as they are set, what you see\n"
		"as you play. The results say which, and how much of the time the\n"
		"frames waited for the display." },
	{ "display.benchmark_map", _config_string, "\"bloodgulch\"", "HALO_BENCHMARK_MAP", _environment_value,
		_platform_all,
		"The map the built-in benchmark plays: a stock multiplayer map's name\n"
		"(bloodgulch, hangemhigh, longest...); another plays bloodgulch. The\n"
		"results' file is named after it." },
	{ "display.benchmark_bots", _config_integer, "40", "HALO_BENCHMARK_BOTS", _environment_value, _platform_all,
		"The bots in the built-in benchmark's match, at most as many as its\n"
		"map takes (40 on the big maps, 16 on Hang 'Em High, 8 on Longest); the\n"
		"results say how many played." },
	{ "display.benchmark_player", _config_string, "\"bot\"", "HALO_BENCHMARK_PLAYER", _environment_value,
		_platform_all,
		"The player the built-in benchmark measures: \"bot\", a bot of its own\n"
		"that plays as the others do (debug.bot_player at bots.skill), the\n"
		"same each run at any frame rate; or \"scripted\", the scripted walker\n"
		"of earlier results (it turns by each frame's time, so it is not the\n"
		"same each run), to compare with them." },
	{ "display.movies", _config_boolean, "false", "HALO_MOVIES", _environment_value, _platform_all,
		"Play the Xbox's Bink movies from the game data's bink folder: the intro\n"
		"as the game starts, the attract movies on an idle main menu and the\n"
		"credits. Any button or key skips the intro. Off goes straight to the\n"
		"menus." },
	{ "display.scoreboard_team_layout", _config_string, "\"teams\"", "HALO_SCOREBOARD_TEAM_LAYOUT", _environment_value,
		_platform_all,
		"How the scoreboard lists a team game's players: \"teams\" in a column for\n"
		"each team (red on the left, blue on the right), \"score\" all in order of\n"
		"score." },
	{ "display.scoreboard_background", _config_boolean, "true", "HALO_SCOREBOARD_BACKGROUND", _environment_value,
		_platform_all,
		"Draw a panel behind the multiplayer scoreboard, for clearer text." },
	{ "display.scoreboard_background_color", _config_string, "\"6, 20, 48, 190\"", "HALO_SCOREBOARD_BACKGROUND_COLOR",
		_environment_value, _platform_all,
		"The scoreboard panel's color: \"red, green, blue, alpha\", each 0 to 255\n"
		"(alpha 0 is see-through, 255 solid)." },
	{ "display.anisotropic_filtering", _config_integer, GRAPHICS_ANISOTROPIC_FILTERING, "HALO_ANISOTROPIC_FILTERING",
		_environment_value, _platform_all,
		"Sharpen textures seen at a grazing angle (floors, walls, terrain), which\n"
		"the Xbox did not: 2, 4, 8 or 16 times; 0 filters as the Xbox did. 4 keeps\n"
		"most of 16's sharpness at less cost on slower GPUs." GRAPHICS_CHOOSES },
	{ "display.latency_meter", _config_boolean, "false", "HALO_LATENCY_METER", _environment_value, _platform_all,
		"In a network game, your round trip to the host in milliseconds at the\n"
		"screen's top right, with bars (the host: its slowest player's), and\n"
		"\"Connection problem\" when the host has sent nothing for two seconds;\n"
		"the scoreboard's pings in the same colors, as this machine times them." },
	{ "display.per_pixel_lighting", _config_boolean, GRAPHICS_PER_PIXEL_LIGHTING, "HALO_PER_PIXEL_LIGHTING",
		_environment_value, _platform_all,
		"Light the models (characters, weapons, vehicles, scenery) for each\n"
		"pixel by the lights the game gives them, without the facets the light\n"
		"of each vertex shows across curved surfaces; false lights each vertex,\n"
		"as the Xbox does." GRAPHICS_CHOOSES },
	{ "display.structure_culling", _config_integer, STRUCTURE_CULLING_DEFAULT, "HALO_STRUCTURE_CULLING", _environment_value,
		_platform_all,
		"Which tests skip the level's triangles the camera cannot see, as bits\n"
		"added together: 1 outside the view, 2 groups facing away, 4 triangles\n"
		"facing away, 8 smaller groups, 16 nearer rooms first; 0 walks them as\n"
		"the Xbox does. The console's structure_culling changes it until the\n"
		"game quits." },
	{ "display.model_detail", _config_string, GRAPHICS_MODEL_DETAIL, "HALO_MODEL_DETAIL", _environment_value,
		_platform_all,
		"Which of their levels of detail models are drawn at: \"stock\" chooses by\n"
		"their size on the Xbox's 480 lines, at any resolution; \"native\" by their\n"
		"size on the display's, so that more detail is kept at a distance at high\n"
		"resolutions; \"highest\" draws the models \"native\" does, each at its most\n"
		"detailed level; \"auto\" is \"native\" in VR and \"stock\" on a display.\n"
		"Commented out, display.graphics and display.ray_tracing choose it." },
	{ "display.safe_graphics_offer", _config_string, "\"off\"", "HALO_SAFE_GRAPHICS_OFFER", _environment_value,
		_platform_desktop,
		"After the graphics device was lost (a GPU driver crash, safe_graphics.c):\n"
		"\"ask\" plays the next session windowed at the default size, at native\n"
		"resolution, with HDR, the upscaler and anti-aliasing off and 60 FPS, for\n"
		"that session alone, and the clean start after it asks whether to keep\n"
		"them; \"off\" (the default) never does." },
	{ "display.hdr", _config_string, "\"auto\"", "HALO_HDR", _environment_value, _platform_all,
		"High dynamic range: \"auto\" draws in HDR while the window's display shows\n"
		"it (an XDR or HDR display: macOS's EDR), \"on\" always (on an SDR display\n"
		"the highlights are rolled off under its white), \"off\" never. The frame\n"
		"is drawn in half floats, which keep the light the game's additive\n"
		"effects (plasma, explosions, muzzle flashes, lights, the sun) add past\n"
		"white, and an HDR display shows it brighter than paper white, the\n"
		"display's SDR white; surfaces, the HUD and the menus stay as they are.\n"
		"Off draws 8 bits a channel, as the Xbox did. Metal only for now (the\n"
		"Vulkan renderer draws SDR, and the VR mode does)." },
	{ "display.hdr_mode", _config_string, "\"faithful\"", "HALO_HDR_MODE", _environment_value, _platform_all,
		"With HDR: \"faithful\" keeps the picture as the game draws it, only its\n"
		"highlights brighter; \"punchy\" lifts the whole scene and its bright\n"
		"parts, keeping each color's hue, for a brighter, remastered look." },
	{ "display.hdr_paper_white_nits", _config_integer, "0", "HALO_HDR_PAPER_WHITE_NITS", _environment_value,
		_platform_all,
		"With HDR, how bright paper white (white surfaces, the HUD, the menus) is,\n"
		"in nits, 80 to 500; 0 is the system's SDR white (its SDR content\n"
		"brightness; 203 nits where the system gives none). macOS and iOS give\n"
		"no nits: their SDR white is taken as 100. The highlights keep the rest\n"
		"of the display's headroom." },
	{ "display.hdr_paper_white", _config_integer, "100", "HALO_HDR_PAPER_WHITE", _environment_value, _platform_all,
		"Deprecated: paper white in percent of the system's SDR white, 50 to 250,\n"
		"before hdr_paper_white_nits; still read while that is 0." },
	{ "display.hdr_ui_nits", _config_integer, "0", "HALO_HDR_UI_NITS", _environment_value, _platform_all,
		"With HDR, how bright the HUD, the menus and the screen flashes are, in\n"
		"nits, 80 to 500, apart from the game's picture; 0 keeps them at paper\n"
		"white. The HUD's glows stay as far above it as they are above paper\n"
		"white; the weapon's displays stay with the scene. No brighter than the\n"
		"display's peak." },
	{ "display.hdr_sdr_curve", _config_string, "\"auto\"", "HALO_HDR_SDR_CURVE", _environment_value, _platform_all,
		"With HDR, the curve the picture's SDR colors are shown by, as an SDR\n"
		"display would: \"2.2\" (most PC monitors and TVs: the darkest shadows\n"
		"darker), \"srgb\" (a Mac's), or \"auto\": sRGB on macOS and iOS, 2.2\n"
		"elsewhere. Only the shadows differ: colors from code 51 up are the\n"
		"same in both." },
	{ "display.gpu", _config_string, "\"auto\"", "HALO_GPU", _environment_value, _platform_desktop,
		"Which GPU the game draws with (Vulkan: Windows, Linux). \"auto\" takes a\n"
		"discrete GPU before an integrated one, then the one the window's monitor\n"
		"is plugged into, then the one with the most video memory. Else a number\n"
		"(0 is the first GPU halo.log lists as \"vulkan: GPU 0 of ...\") or a part\n"
		"of a GPU's name, such as \"nvidia\" or \"RTX 5070\". The game uses it\n"
		"the next time it starts. Not in VR, whose headset's software chooses." },
	{ "display.output_depth", _config_string, "\"auto\"", "HALO_OUTPUT_DEPTH", _environment_value, _platform_all,
		"The SDR picture's depth: \"10\" draws it in 16 bits a channel and shows it\n"
		"on a 10-bit display at 10 bits, else at 8 with a fine dither, so fog\n"
		"and dusk skies show no steps; \"8\" draws it in 8 bits, as before (half\n"
		"the memory and bandwidth); \"auto\" is 10 on a computer and 8 on a phone\n"
		"or tablet, or with battery saver on." },
	{ "display.hdr_peak_nits", _config_integer, "0", "HALO_HDR_PEAK_NITS", _environment_value, _platform_all,
		"With HDR, the display's peak in nits, 200 to 10000, for a display that\n"
		"reports a wrong one; 0 is the system's. Only the highlights change.\n"
		"With a peak of your own, the display's full-frame peak and black,\n"
		"where Windows reports them, shape the highlights and the shadows too." },
	{ "display.hdr_gamut", _config_string, "\"srgb\"", "HALO_HDR_GAMUT", _environment_value, _platform_all,
		"With HDR, \"expanded\" lets the brightest colors (plasma, needler\n"
		"shards) grow more vivid than sRGB, toward the display's own gamut (P3\n"
		"where it says none, never past BT.2020), keeping their hue; \"srgb\"\n"
		"keeps the picture as it is. Colors at or under paper white never change." },
	{ "display.hdr_highlight_boost", _config_integer, "0", "HALO_HDR_HIGHLIGHT_BOOST", _environment_value,
		_platform_all,
		"With HDR, how much brighter the game's own lights are, 0 to 4: the\n"
		"sun's lens flares and glow, glows, self-illuminated particles and\n"
		"surfaces (vehicle lights, panels). 0 keeps the picture as it is. Never\n"
		"past the ceilings the lights already have; the HUD, the menus, fog and\n"
		"screen flashes stay at paper white." },
	{ "display.gamma", _config_real, "1.0", "HALO_GAMMA", _environment_value, _platform_all,
		"The picture's gamma, 0.5 to 2.0, as Halo PC's: above 1 brighter (the\n"
		"dark parts lifted most), below 1 darker; white and black stay. The\n"
		"whole picture, the HUD and the menus with it, each color channel\n"
		"raised to one over it as the frame is shown. 1.0 changes nothing and\n"
		"costs nothing. Not with HDR on an HDR display (paper white is its\n"
		"brightness), nor in the VR build." },
	{ "display.color_filter", _config_string, "\"off\"", "HALO_COLOR_FILTER", _environment_value, _platform_all,
		"A color-blind correction over the whole picture, the HUD and the menus\n"
		"with it: \"protan\", \"deutan\" (reds and greens told apart) or \"tritan\"\n"
		"(blues and yellows), one 3x3 matrix over each pixel's light as the frame\n"
		"is shown; whites and greys stay. \"off\" changes nothing. Not in the VR\n"
		"build." },
	{ "display.color_filter_strength", _config_integer, "100", "HALO_COLOR_FILTER_STRENGTH", _environment_value,
		_platform_all,
		"How far display.color_filter shifts the colors, in percent: 0 (none) to\n"
		"100 (fully)." },
	{ "display.astc_textures", _config_string, ASTC_TEXTURES_DEFAULT, "HALO_ASTC_TEXTURES", _environment_value,
		_platform_android | _platform_guest,
		"The maps' DXT textures on a GPU that cannot sample them (iPhones, most\n"
		"Android phones): \"auto\" transcodes them to ASTC, a quarter of the memory\n"
		"and bandwidth of the decoded textures the GPU drew before and the same\n"
		"picture, where the GPU samples ASTC and not DXT; \"always\" wherever it\n"
		"samples ASTC (to try it on a Mac); \"off\" decodes them. The few blocks\n"
		"that cannot be transcoded exactly are encoded on a worker thread the\n"
		"first time a texture is drawn, the texture drawn decoded meanwhile, and\n"
		"kept in the app's caches folder. \"auto\" by default (seen right on a\n"
		"Pixel's PowerVR and on iPhones). Read by the host from the file, at\n"
		"the start (port/linux/astc/xgpu_astc.h)." },
	{ "display.picture_position", _config_string, "\"center\"", "HALO_PICTURE_POSITION", _environment_value,
		_platform_android,
		"Where the game's picture sits on a screen taller than it (a folding\n"
		"phone's inner screen, a tablet, a window in split screen): \"center\",\n"
		"with black above and below, \"top\", with all the black below it,\n"
		"where the touch controls under the thumbs are, or \"bottom\", with all\n"
		"the black above it. A window taller than it\n"
		"is wide (portrait) has the picture under the touch controls' top strip\n"
		"(lowered into the space above the controls when there is room)." },
	{ "display.orientation", _config_string, "\"landscape\"", "HALO_ORIENTATION", _environment_value,
		_platform_android,
		"Which way up the game is held, changing at once: \"landscape\",\n"
		"\"portrait\", with a strip along the top for back, pause and the touch\n"
		"toolbar, the picture under it and the touch controls in the space\n"
		"below it (display.picture_shape, display.frame_style), or \"auto\",\n"
		"whichever way the device is held (as its own rotation lock allows)." },
	{ "display.picture_shape", _config_string, "\"4:3\"", "HALO_PICTURE_SHAPE", _environment_value,
		_platform_android,
		"The picture's shape on a screen taller than it (portrait, a folding\n"
		"phone's inner screen, a tablet): \"4:3\", the Xbox's, or \"16:9\", wider\n"
		"and shorter, which sees more to the sides and leaves more of the screen\n"
		"to the touch controls." },
	{ "display.frame_style", _config_string, "\"plain\"", "HALO_FRAME_STYLE", _environment_value,
		_platform_android,
		"The look of the screen around the picture in portrait: \"plain\" black,\n"
		"\"halo\" (navy, with the HUD's cyan lines and rings) or \"xbox\" (ribbed\n"
		"black, with green). It is never drawn over the picture." },

	{ "audio.enabled", _config_boolean, "true", "HALO_NO_AUDIO", _environment_set_is_false, _platform_all,
		"Play sound. Changed while the game runs, the sound fades out or in at\n"
		"once (a game started without sound opens its audio device then)." },
	{ "audio.volume", _config_real, "1.0", "HALO_VOLUME", _environment_value, _platform_all,
		"The volume of everything, 0.0 to 1.0; 1.0 is the Xbox's level. Up to\n"
		"2.0 is louder (2.0 as loud as before the Xbox's level was matched)." },
	{ "audio.music_volume", _config_real, "1.0", "HALO_MUSIC_VOLUME", _environment_value, _platform_all,
		"The music's volume, 0.0 to 1.0 (of audio.volume)." },
	{ "audio.dialogue_volume", _config_real, "1.0", "HALO_DIALOGUE_VOLUME", _environment_value, _platform_all,
		"The characters' speech's volume (the units' lines and the scripts'\n"
		"dialogue), 0.0 to 1.0 (of audio.volume)." },
	{ "audio.effects_volume", _config_real, "1.0", "HALO_EFFECTS_VOLUME", _environment_value, _platform_all,
		"The volume of every other sound, 0.0 to 1.0 (of audio.volume)." },
	{ "audio.background_volume", _config_real, "1.0", "HALO_BACKGROUND_VOLUME", _environment_value,
		_platform_desktop,
		"The volume while the game's window is in the background (another window\n"
		"in front of it, or minimized), 0.0 to 1.0 of what it plays; 0.0 mutes\n"
		"it. It fades there and back in 10 ms. 1.0 keeps it as it is." },
	{ "audio.buffer_frames", _config_integer, "0", "HALO_AUDIO_BUFFER_FRAMES", _environment_value,
		_platform_desktop,
		"The frames the sound device asks for at a time, at 48 kHz (64 to 8192):\n"
		"smaller is heard sooner, larger rides out stalls that would cut the\n"
		"sound out (256 is 5.3 ms, 1024 is 21 ms). 0: automatic, 256 to start\n"
		"(512 on Windows), doubled up to 2048 each time the device runs dry,\n"
		"which the log says." },
	{ "audio.channels", _config_string, "\"auto\"", "HALO_AUDIO_CHANNELS", _environment_value, _platform_desktop,
		"\"stereo\", \"2.1\" (stereo with a subwoofer: the bass below\n"
		"audio.crossover_hz, else 80 Hz, on it; never \"auto\"'s choice), \"5.1\"\n"
		"(surround, as the Xbox's Dolby Digital), \"7.1\"\n"
		"(with audio.speaker_render \"panned\"; 5.1 with \"xbox\"), or \"auto\"\n"
		"for 5.1 when the sound device has six or more channels (a 5.1 or 7.1\n"
		"receiver or headset), 7.1 on eight when panned, and stereo otherwise.\n"
		"Read when the game starts." },
	{ "audio.speaker_render", _config_string, "\"xbox\"", "HALO_AUDIO_SPEAKER_RENDER", _environment_value,
		_platform_desktop,
		"On 5.1 and 7.1: \"xbox\" plays the world's sounds from the front and\n"
		"back pairs of speakers, as the Xbox's Dolby Digital did (5.1 only);\n"
		"\"panned\" from each sound's direction over every speaker round you,\n"
		"the center and the sides too (7.1 as well). Read when the game starts." },
	{ "audio.crossover_hz", _config_real, "0", "HALO_AUDIO_CROSSOVER_HZ", _environment_value, _platform_desktop,
		"With audio.speaker_render \"panned\" on 5.1 and 7.1: the bass of every\n"
		"speaker below this many Hz (40 to 200; 80 suits most small speakers)\n"
		"played by the subwoofer instead, for speakers too small for it where\n"
		"the receiver does not do so itself; the subwoofer's own limiter keeps\n"
		"their summed bass under -3 dBFS. 0: off (on audio.channels \"2.1\": 80).\n"
		"Read when the game starts." },
	{ "audio.reverb", _config_boolean, "true", "HALO_REVERB", _environment_value, _platform_all,
		"Reverberate the world's sounds as the place the player is in does (the\n"
		"maps' sound environments, as the Xbox's I3DL2 reverb did); false keeps\n"
		"them dry." },
	{ "audio.doppler", _config_boolean, "true", "HALO_DOPPLER", _environment_value, _platform_all,
		"Shift the pitch of the world's sounds as they move towards or away\n"
		"from the player, as the Xbox's DirectSound did (a Banshee passing by);\n"
		"false keeps their pitch." },
	{ "audio.stereo_spread", _config_real, "0.5", "HALO_AUDIO_STEREO_SPREAD", _environment_value, _platform_all,
		"How wide a mod's stereo sound in place of a map's sound is heard, 0.0\n"
		"to 1.0: its left and right channels from either side of where it is,\n"
		"narrowing to one point as it goes away; 0.0 mixes them to one. The\n"
		"game's own stereo sounds play as the Xbox played them, at any value." },
	{ "audio.spatial", _config_string, "\"auto\"", "HALO_AUDIO_SPATIAL", _environment_value, _platform_all,
		"How the world's sounds are placed around you: \"auto\" and\n"
		"\"headphones\" through a model of a head (HRTF), each from its\n"
		"direction, ahead, behind, above or below, as the Xbox's 3D audio was on\n"
		"any stereo output, speakers or headphones; \"speakers\" panned left and\n"
		"right. The menus, music and HUD are not placed. On 5.1 the same, on\n"
		"the front and back pairs of speakers, as the Xbox's Dolby Digital.\n"
		"\"transaural\" for two speakers 30 degrees either side of you, with\n"
		"you seated centred between them: the HRTF with each speaker's sound\n"
		"to the far ear cancelled, so sounds are heard from beyond and behind\n"
		"the speakers. Moving off centre loses the effect. Stereo only.\n"
		"The VR mode keeps vr.hrtf." },
	{ "audio.hrtf_file", _config_string, "\"\"", "HALO_AUDIO_HRTF_FILE", _environment_value, _platform_all,
		"A SOFA file of measured head-related impulse responses (AES69,\n"
		"SimpleFreeFieldHRIR) to hear the world's sounds through, in place of\n"
		"the Xbox's HRTF: fitted when the game starts into the same nine bands\n"
		"and one delay a direction, so it costs the same. Empty: the Xbox's.\n"
		"A file that cannot be read is logged, and the Xbox's used." },
	{ "audio.resampler", _config_string, "\"xbox\"", "HALO_AUDIO_RESAMPLER", _environment_value, _platform_all,
		"How sounds are converted to the output's rate: \"xbox\" as the\n"
		"Xbox did, through its short low pass, which lets a little of the\n"
		"images above a sound's own rate through; \"sinc\" with a band-limited low\n"
		"pass, which keeps them out; \"linear\" between neighbouring samples,\n"
		"brighter for the aliasing it lets through." },
	{ "audio.propagation", _config_string, "\"xbox\"", "HALO_AUDIO_PROPAGATION", _environment_value, _platform_all,
		"How the world's sounds reach you past walls and doors: \"xbox\" as the\n"
		"Xbox did, muffled whenever one line from the sound to you is blocked;\n"
		"\"enhanced\" through the level's shape, heard through a doorway from\n"
		"the doorway, through a thin wall or glass less muffled than through\n"
		"rock, and fading smoothly as a corner comes between you; \"inhouse\"\n"
		"(a test) \"enhanced\" with the in-tree\n"
		"engine's newer parts: the air's absorption over distance, and what\n"
		"stands in the way graded by the share of the sound it hides." },
	{ "audio.inhouse_sound_reach", _config_real, "1.0", "HALO_AUDIO_INHOUSE_SOUND_REACH", _environment_value,
		_platform_all,
		"How far the world's loud sounds carry in \"inhouse\" (audio.propagation),\n"
		"1.0 to 4.0 times their own reach: gunfire, explosions and vehicles\n"
		"heard that much farther off (voices half as much farther), fading and\n"
		"dulling with the distance rather than stopping. 1.0 is the Xbox's\n"
		"reach; other modes always keep it." },
	{ "audio.inhouse_rain_level", _config_real, "0.25", "HALO_AUDIO_INHOUSE_RAIN_LEVEL", _environment_value,
		_platform_all,
		"How loud rain is heard in \"inhouse\" (audio.propagation) where the\n"
		"game's rain falls on the player, 0.0 (none) to 1.0: a soft hiss, and far\n"
		"sounds' highs a little masked by it. Not under shelter or indoors, nor in\n"
		"snow; other modes never hear it." },
	{ "audio.inhouse_prebake", _config_boolean, "false", "HALO_AUDIO_INHOUSE_PREBAKE", _environment_value,
		_platform_all,
		"Whether \"inhouse\" (audio.propagation) works out every room's echoes\n"
		"and the listening points before play, the level's load and each area\n"
		"change waiting for it (seconds on many cores, up to two minutes on two;\n"
		"a few milliseconds once kept on disk), rather than while you play, its\n"
		"sounds estimated until then. Other modes never bake." },
	{ "audio.listening_mode", _config_string, "\"default\"", "HALO_AUDIO_LISTENING_MODE", _environment_value,
		_platform_all,
		"How wide the sound's range of loudness is: \"default\" plays the mix as\n"
		"it is; \"night\" evens it out for quiet play, bringing quiet sounds and\n"
		"speech up and loud ones (explosions, gunfire) down." },
	{ "audio.voice_chat", _config_string, "\"push_to_talk\"", "HALO_VOICE_CHAT", _environment_value, _platform_all,
		"Talking in network games' voice chat: \"push_to_talk\" (while\n"
		"controls.push_to_talk is held; the microphone opens the first time),\n"
		"\"open_mic\" (whenever the microphone hears speech), or \"off\". Others'\n"
		"voices play whatever this is (audio.voice_volume 0 silences them)." },
	{ "audio.voice_volume", _config_real, "1.0", "HALO_VOICE_VOLUME", _environment_value, _platform_all,
		"The volume of the other players' voices (0 to 2)." },
	{ "audio.menu_sounds", _config_boolean, "true", "HALO_MENU_SOUNDS", _environment_value, _platform_all,
		"The menus' sounds as a choice moves, is made or goes back (the\n"
		"Xbox's cursor, forward, back and failure): false plays none." },
	{ "audio.hit_sounds", _config_boolean, "false", "HALO_HIT_SOUNDS", _environment_value, _platform_all,
		"Multiplayer: a short beep each time you damage another player, as Halo\n"
		"PC played one: only for damage the host dealt (none for hitting\n"
		"yourself, nor teammates whom friendly fire spares), at the effects\n"
		"volume. A network game's host may forbid them\n"
		"(network.allow_hit_sounds). Each player's own: in a split screen, a\n"
		"player's hits beep if that player's is on. The beep is a placeholder\n"
		"for now.", _scope_player },
	{ "audio.output_device", _config_string, "\"default\"", "HALO_AUDIO_OUTPUT_DEVICE", _environment_value,
		_platform_desktop,
		"Where the game's sound and the voices play: a device's name as Settings >\n"
		"Audio lists it, or \"default\" for the system's (also if it is not found)." },
	{ "audio.input_device", _config_string, "\"default\"", "HALO_AUDIO_INPUT_DEVICE", _environment_value,
		_platform_desktop,
		"The microphone voice chat listens to: a device's name as Settings >\n"
		"Audio lists it, or \"default\" for the system's (also if it is not found)." },

	{ "audio.loose_sounds", _config_boolean, "false", "HALO_LOOSE_SOUNDS", _environment_value, _platform_all,
		"For those making sounds: play each of a map's sounds that has a Halo PC\n"
		"sound tag file of its name under the data root's tags folder\n"
		"(tags/sound/.../name.sound) from that file. At the console,\n"
		"loose_sounds_reload reads the files again and loose_sounds false gives\n"
		"the mod packs' or map's sounds back. Loose files take priority over mods." },

#ifdef HALO_VR
	/* the VR build's (configure.py --vr; vr.c) */
	{ "vr.enabled", _config_boolean, "true", "HALO_VR", _environment_value, _platform_desktop,
		"Play in the VR headset (OpenXR); false plays flat, in the window." },
	{ "vr.resolution_scale", _config_real, "1.0", "HALO_VR_RESOLUTION_SCALE", _environment_value, _platform_desktop,
		"The eyes' images, as a multiple of the size the headset recommends\n"
		"(0.25 to 2): smaller is faster, larger sharper." },
	{ "vr.refresh_rate", _config_real, "90.0", "HALO_VR_REFRESH_RATE", _environment_value, _platform_desktop,
		"The headset's refresh rate to ask for, in Hz (the game draws a frame for\n"
		"each refresh); 0 leaves the runtime's." },
	{ "vr.aim", _config_string, "\"controller\"", "HALO_VR_AIM", _environment_value, _platform_desktop,
		"What aims: \"controller\" the right controller, which holds the weapon\n"
		"(the reticle shows where it points), \"head\" the head (the reticle in\n"
		"the middle of the view, the weapon before the eyes), \"gamepad\" a\n"
		"gamepad, as on the flat screen (the stick turns the view, and the head\n"
		"looks about from it: vr.gamepad_view)." },
	{ "vr.gamepad_view", _config_string, "\"camera\"", "HALO_VR_GAMEPAD_VIEW", _environment_value,
		_platform_desktop,
		"With vr.aim = \"gamepad\", how the stick moves the view: \"camera\" turns\n"
		"and pitches it, as the flat screen's camera (the reticle in the middle\n"
		"with your head straight; the most like the Xbox game, and the most\n"
		"likely to make you sick), \"level\" turns it smoothly but never pitches\n"
		"it (the stick's pitch moves the reticle), \"snap\" turns it a step of\n"
		"vr.snap_turn_angle each time the aim is that far from it." },
	{ "vr.dominant_hand", _config_string, "\"right\"", "HALO_VR_DOMINANT_HAND", _environment_value,
		_platform_desktop,
		"The hand that holds the weapon: \"right\", or \"left\" (the weapon and the\n"
		"hands drawn mirrored; the left trigger fires, the right hand holds the\n"
		"foregrip and throws, the holsters on your left, the magazines at your\n"
		"right hip). Not with vr.aim = \"gamepad\"." },
	{ "vr.swap_sticks", _config_string, "\"auto\"", "HALO_VR_SWAP_STICKS", _environment_value, _platform_desktop,
		"\"yes\": the right stick moves and the left turns (and zooms, its click;\n"
		"pushed down, ejects the magazine), \"no\": as they are; \"auto\": swapped\n"
		"with vr.dominant_hand = \"left\". Not with vr.aim = \"gamepad\"." },
	{ "vr.weapon_offset", _config_string, "\"0.15, -0.22, 0.30\"", "HALO_VR_WEAPON_OFFSET", _environment_value,
		_platform_desktop,
		"With vr.aim = \"controller\" and vr.hands = \"game\", where the weapon's\n"
		"grip is from the eye it is drawn for, in meters: \"right, up, forward\"." },
	{ "vr.depth", _config_boolean, "false", "HALO_VR_DEPTH", _environment_value, _platform_desktop,
		"Give the runtime the eyes' depth too, for its reprojection (SteamVR on\n"
		"the Steam Frame cannot take it yet)." },
	{ "vr.foveation", _config_string, "\"eye\"", "HALO_VR_FOVEATION", _environment_value, _platform_desktop,
		"Foveated rendering: full detail where you look, half (vr.foveation_inset)\n"
		"about it, which is faster: \"eye\" the inset follows the eyes where the\n"
		"headset tracks them (else as \"fixed\"), \"fixed\" it stays in the\n"
		"middle of each eye's view, \"off\" all at full detail. From the next start." },
	{ "vr.foveation_inset", _config_real, "0.5", "HALO_VR_FOVEATION_INSET", _environment_value,
		_platform_desktop,
		"With vr.foveation: how much of each eye's image across (and up) is at full\n"
		"detail, from 0.3 to 0.8, which is also the detail about it (0.5: half).\n"
		"Smaller is faster. From the next start." },
	{ "vr.late_latch", _config_boolean, "true", "HALO_VR_LATE_LATCH", _environment_value, _platform_desktop,
		"Draw each frame from where your head and the weapon's controller are\n"
		"just before it goes to the headset, not where they were as the game\n"
		"began it: less lag between a turn of the head and the view." },
	{ "vr.melee_gesture", _config_boolean, "true", "HALO_VR_MELEE_GESTURE", _environment_value, _platform_desktop,
		"A swing of the right controller melees, as B does: a hard one in any\n"
		"direction, or a softer one with the right grip held." },
	{ "vr.grenade_throw", _config_string, "\"gesture\"", "HALO_VR_GRENADE_THROW", _environment_value,
		_platform_desktop,
		"With vr.aim = \"controller\", how a grenade is thrown: \"gesture\" by\n"
		"throwing it with the left hand alone (hold the left grip, draw the hand\n"
		"back, swing and let go: it flies where the hand threw it, as hard as it\n"
		"did; the left trigger throws nothing on foot); \"both\" with the hand or\n"
		"the left trigger; \"button\" with the left trigger alone." },
	{ "vr.holsters", _config_boolean, "true", "HALO_VR_HOLSTERS", _environment_value, _platform_desktop,
		"With vr.aim = \"controller\", the weapon you carry but do not hold is on\n"
		"your body: a long gun over your right shoulder, a pistol or the needler\n"
		"at your right hip. Reach there with your right hand and grip to draw it\n"
		"(it lights up as your hand comes, and the controller ticks)." },
	{ "vr.physical_crouch", _config_boolean, "true", "HALO_VR_PHYSICAL_CROUCH", _environment_value,
		_platform_desktop,
		"Crouch in the room and the game crouches (on foot, from about 35 cm\n"
		"below your standing eyes, or 25 cm seated); stand and it stands. The\n"
		"view follows your head alone." },
	{ "vr.scopes", _config_boolean, "true", "HALO_VR_SCOPES", _environment_value, _platform_desktop,
		"With vr.aim = \"controller\", zooming magnifies a view of its own (as\n"
		"vr.scope_view says), the rest of the view as it was. false: the game's\n"
		"zoom, which magnifies nothing in the headset." },
	{ "vr.scope_view", _config_string, "\"smartlink\"", "HALO_VR_SCOPE_VIEW", _environment_value,
		_platform_desktop,
		"With vr.scopes: \"smartlink\", the right stick's click zooms as the game\n"
		"does, whatever the weapon's place, and the zoom shows as a wide window\n"
		"about the reticle, at its depth, magnifying where the weapon aims\n"
		"(vr.smartlink_size wide);\n"
		"\"eye\", the sniper rifle's and the pistol's scopes magnify the view\n"
		"within their lens as you raise them to an eye, and only then (the\n"
		"click changes the magnification); \"off\", as vr.scopes = false." },
	{ "vr.smartlink_size", _config_real, "60.0", "HALO_VR_SMARTLINK_SIZE", _environment_value, _platform_desktop,
		"With vr.scope_view = \"smartlink\", how wide the zoom's window about\n"
		"the reticle is, in degrees of your view (30 to 100; it is 16:9). The\n"
		"sniper rifle's and the pistol's are the flat screen's zoomed view: this\n"
		"is the sniper rifle's scope's frame in it, the pistol's to its scale,\n"
		"the zoomed view about them as large as the HUD (vr.hud_size) or a\n"
		"fifth wider than the sniper rifle's frame." },
	{ "vr.smartlink_place", _config_string, "\"reticle\"", "HALO_VR_SMARTLINK_PLACE", _environment_value,
		_platform_desktop,
		"With vr.scope_view = \"smartlink\", where the zoom's window is:\n"
		"\"reticle\" about the reticle, at its depth, where the weapon aims (it\n"
		"moves with your hand); \"visor\" on your visor where the HUD is (it\n"
		"stays before your eyes, as the flat screen does, and the weapon aims\n"
		"what it shows)." },
	{ "vr.scope_gun", _config_string, "\"hidden\"", "HALO_VR_SCOPE_GUN", _environment_value, _platform_desktop,
		"With vr.scope_view = \"smartlink\", how the weapon in your hand shows\n"
		"where it crosses the zoom's window: \"hidden\" the window is over it,\n"
		"\"ghost\" it shows faintly through the window, \"visible\" it is in\n"
		"front of the window." },
	{ "vr.vehicle_climb", _config_boolean, "true", "HALO_VR_VEHICLE_CLIMB", _environment_value, _platform_desktop,
		"With vr.aim = \"controller\", a vehicle with holds (the Scorpion, the\n"
		"Warthog, the Ghost, the Banshee, the Shade) is climbed with the hands:\n"
		"grip a hold and pull, the view moving as the hands pull it; lowered\n"
		"into a hatch by its rim, pulled to a seat by its holds, or both hands\n"
		"on a gun's handles, you are in the seat, and pulled or pushed out by\n"
		"its holds (the Ghost: off its handlebars), out. X works as ever." },
	{ "vr.vehicle_zoom", _config_string, "\"2 4\"", "HALO_VR_VEHICLE_ZOOM", _environment_value, _platform_desktop,
		"With vr.scope_view = \"smartlink\", in a vehicle's seat that aims its\n"
		"weapon (the Scorpion's driver, a turret's gunner), seen from the seat:\n"
		"the magnifications the right stick's click steps through, in the\n"
		"zoom's window about the reticle, then none (up to 4; \"\": none). A\n"
		"vehicle's weapon with zoom levels of its own has those." },
	{ "vr.aim_assist", _config_real, "1.0", "HALO_VR_AIM_ASSIST", _environment_value, _platform_desktop,
		"With vr.aim = \"controller\", the aim assist: near an enemy the game's\n"
		"magnetism would be drawn to, the aim's turn across it slows, and zoomed,\n"
		"the aim is drawn gently toward it; how strongly, from 0 (none) to 2 (1:\n"
		"the default). The bullets' own autoaim is the game's whatever this is." },
	{ "vr.weapon_haptics", _config_real, "1.0", "HALO_VR_WEAPON_HAPTICS", _environment_value, _platform_desktop,
		"With vr.aim = \"controller\", how strongly the controllers feel each\n"
		"weapon firing, each its own way (the pistol's sharp tap, the assault\n"
		"rifle's buzz, the shotgun's thump...), and the hits on you, in the hand\n"
		"on the side they came from, in place of the gamepad's rumble for them:\n"
		"from 0 (none) to 1 (the default)." },
	{ "vr.recoil", _config_real, "1.0", "HALO_VR_RECOIL", _environment_value, _platform_desktop,
		"With vr.aim = \"controller\", how far the weapon in your hand kicks as\n"
		"it fires, each its own way (drawn alone: the aim and the shots stay\n"
		"where you point): from 0 (none) to 1 (the default)." },
	{ "vr.manual_reload", _config_boolean, "true", "HALO_VR_MANUAL_RELOAD", _environment_value, _platform_desktop,
		"With vr.aim = \"controller\", reload by hand: take another magazine from\n"
		"your left hip with the left grip (the one in the weapon ejects itself,\n"
		"or push the right stick down to eject it) and push it into the weapon,\n"
		"loaded at once (the rocket launcher's tubes from behind your left\n"
		"shoulder; the shotgun's shells one at a time, without ejecting). An\n"
		"empty weapon does not reload itself; X reloads as ever." },
	{ "vr.vehicle_flip", _config_string, "\"lift\"", "HALO_VR_VEHICLE_FLIP", _environment_value, _platform_desktop,
		"How an overturned vehicle the game offers to flip is flipped: \"lift\"\n"
		"by both hands, gripping low beside it (below the waist, out toward it,\n"
		"as a bumper) and lifting together, fast (X reloads there); \"button\" by\n"
		"X, as ever; \"both\" by either. With vr.aim = \"gamepad\", by X." },
	{ "vr.grab_world", _config_boolean, "true", "HALO_VR_GRAB_WORLD", _environment_value, _platform_desktop,
		"With vr.aim = \"controller\", the hands take hold of the world: a weapon\n"
		"on the ground the game offers to pick up is taken by reaching down to it\n"
		"with your right hand and gripping (it lights up as your hand comes, and\n"
		"the controller ticks); a control the game offers to activate (a door's\n"
		"panel, a switch) is pressed by pushing either hand into it. false: X\n"
		"alone, which works either way." },
	{ "vr.two_handed", _config_boolean, "true", "HALO_VR_TWO_HANDED", _environment_value, _platform_desktop,
		"With vr.aim = \"controller\", a long gun (not a pistol or the needler)\n"
		"is aimed with both hands while the left grip holds it by the foregrip:\n"
		"along the line from the right hand to the left." },
	{ "vr.hands", _config_string, "\"arms\"", "HALO_VR_HANDS", _environment_value, _platform_desktop,
		"With vr.aim = \"controller\", the first-person hands: each where its\n"
		"controller is (the left on a long gun's foregrip while it holds it),\n"
		"with \"arms\" the arms reaching them from the shoulders (vr.shoulders),\n"
		"with \"floating\" no arms; \"game\" the game's arms, posed from the\n"
		"weapon in the right hand." },
	{ "vr.shoulders", _config_string, "\"0.19, -0.20, -0.07\"", "HALO_VR_SHOULDERS", _environment_value,
		_platform_desktop,
		"With vr.hands = \"arms\", where each shoulder is from your eyes, in\n"
		"meters: \"out to its side, up, forward\" (turned with your body)." },
	{ "vr.vehicle_view", _config_string, "\"first_person\"", "HALO_VR_VEHICLE_VIEW", _environment_value, _platform_desktop,
		"The view in a vehicle's seat: \"first_person\" from your head where you\n"
		"sit, level with the horizon; \"third_person\" the game's camera following\n"
		"the vehicle." },
	{ "vr.seat_motion", _config_string, "\"still\"", "HALO_VR_SEAT_MOTION", _environment_value, _platform_desktop,
		"With vr.vehicle_view = \"first_person\": \"still\" you stay in the first\n"
		"person all the way in and out, the eye following the body's climb\n"
		"smoothed, then staying put in the vehicle, riding with it but not with\n"
		"a turret's turning or flinches; \"blink\" the eye stays put as the body\n"
		"climbs in and out, and blinks between its places; \"head\" it follows\n"
		"the seated body's head as the game animates it." },
	{ "vr.ghost_steering", _config_string, "\"handlebars\"", "HALO_VR_GHOST_STEERING", _environment_value,
		_platform_desktop,
		"Driving a Ghost with vr.aim = \"controller\": \"handlebars\" grip its\n"
		"handles with both hands and turn them as a bike's, the view turning with\n"
		"the Ghost and its guns aiming where the bars point; \"look\" it steers and\n"
		"aims where the right controller points, the view turned by the stick." },
	{ "vr.warthog_steering", _config_string, "\"wheel\"", "HALO_VR_WARTHOG_STEERING", _environment_value,
		_platform_desktop,
		"Driving a Warthog with vr.aim = \"controller\": \"wheel\" grip its wheel\n"
		"with both hands and turn it, the view turning with the Warthog;\n"
		"\"look\" it steers where the right controller points, the view turned\n"
		"by the stick." },
	{ "vr.scorpion_view", _config_string, "\"feed\"", "HALO_VR_SCORPION_VIEW", _environment_value,
		_platform_desktop,
		"Driving a Scorpion with vr.vehicle_view = \"first_person\": \"feed\" you\n"
		"climb in, in the first person, to a round cockpit inside the hull, the\n"
		"world on a display all the way round you (the tank's feed: true to size,\n"
		"the zoom within its front) and the tank's hologram on the dash; \"hatch\" you\n"
		"stand in the turret's hatch, seeing all about over the hull, the turret\n"
		"aiming where you aim; \"inside\" you sit in the driver's compartment at\n"
		"the front of the hull, seeing out through its vision blocks." },
	{ "vr.comfort_vignette", _config_boolean, "true", "HALO_VR_COMFORT_VIGNETTE", _environment_value, _platform_desktop,
		"The edges of your view dim a little while the view turns fast with a\n"
		"vehicle you steer by its handlebars (vr.ghost_steering), or it speeds\n"
		"up or slows hard." },
	{ "vr.death_view", _config_string, "\"crt\"", "HALO_VR_DEATH_VIEW", _environment_value, _platform_desktop,
		"As you die: \"crt\" the helmet's view switches off as a CRT does and\n"
		"cuts to a death cam, a feed from beside your body (the right stick\n"
		"moves it about the body), until the game brings you back and the HUD\n"
		"boots; \"face\" the view stays where your head was, the world\n"
		"dimmed and reddened, your body falling before you, and turns to it\n"
		"in a blink if it lands out of sight, until the game brings you back\n"
		"from the dark; \"still\" the same, never turned; \"game\" the game's\n"
		"camera pulling away from the body." },
	{ "vr.head_in_wall", _config_string, "\"off\"", "HALO_VR_HEAD_IN_WALL", _environment_value, _platform_desktop,
		"Your head leaned or stepped into a wall or a pillar, or through it:\n"
		"\"fade\" the view fades to black as your eyes go in, and back as\n"
		"they come out, the HUD saying to step back; \"off\" you see through\n"
		"it." },
	{ "vr.training_finished", _config_string, "\"\"", "HALO_VR_TRAINING_FINISHED", _environment_value,
		_platform_all,
		"The chapters of the VR Tutorial you have finished (their numbers,\n"
		"\"0,1,2\"), ticked on its list; the game writes it." },
	{ "vr.turn", _config_string, "\"snap\"", "HALO_VR_TURN", _environment_value, _platform_desktop,
		"How the right stick turns: \"snap\" in steps (vr.snap_turn_angle),\n"
		"\"smooth\" continuously (vr.smooth_turn_speed); with vr.aim = \"gamepad\",\n"
		"vr.gamepad_view instead." },
	{ "vr.snap_turn_angle", _config_real, "30.0", "HALO_VR_SNAP_TURN_ANGLE", _environment_value, _platform_desktop,
		"Degrees of each snap turn." },
	{ "vr.smooth_turn_speed", _config_real, "150.0", "HALO_VR_SMOOTH_TURN_SPEED", _environment_value, _platform_desktop,
		"Degrees a second of smooth turning, the stick pushed all the way." },
	{ "vr.height", _config_string, "\"seated\"", "HALO_VR_HEIGHT", _environment_value, _platform_desktop,
		"\"seated\": the head where it is when recentred (both grips, or a\n"
		"gamepad's Back, held) is the player's eye. \"standing\": the head\n"
		"vr.player_height above the floor is." },
	{ "vr.player_height", _config_real, "1.65", "HALO_VR_PLAYER_HEIGHT", _environment_value, _platform_desktop,
		"Standing, the height of your eyes in meters." },
	{ "vr.world_scale", _config_real, "1.0", "HALO_VR_WORLD_SCALE", _environment_value, _platform_desktop,
		"How large the world looks: more than 1 makes it larger (and your\n"
		"movements and eyes smaller in it)." },
	{ "vr.hud", _config_string, "\"visor\"", "HALO_VR_HUD", _environment_value, _platform_desktop,
		"The HUD: \"visor\" on your helmet's visor, curved about your eyes, its\n"
		"parts at depths of their own, with its glow, the helmet's rim and the\n"
		"shields' effects on the glass (vr.hud_depth, vr.hud_wrap, vr.hud_lag,\n"
		"vr.hud_glow, vr.hud_glass, vr.hud_react, vr.helmet_rim, vr.visor_frame,\n"
		"vr.visor_effects); \"flat\" a flat screen before your eyes." },
	{ "vr.hud_distance", _config_real, "2.0", "HALO_VR_HUD_DISTANCE", _environment_value, _platform_desktop,
		"How far in front of your eyes the HUD is, in meters." },
	{ "vr.hud_size", _config_real, "60.0", "HALO_VR_HUD_SIZE", _environment_value, _platform_desktop,
		"How wide the HUD is, in degrees of your view (20 to 120)." },
	{ "vr.hud_lag", _config_real, "0.03", "HALO_VR_HUD_LAG", _environment_value, _platform_desktop,
		"With vr.hud = \"visor\", how far the HUD trails your head's turns, in\n"
		"seconds (smoothed, never more than 1.5 degrees behind; 0 none, up to 0.2)." },
	{ "vr.hud_depth", _config_real, "1.0", "HALO_VR_HUD_DEPTH", _environment_value, _platform_desktop,
		"With vr.hud = \"visor\", how far apart in depth the HUD's parts are, times\n"
		"their own (vr.hud_depth_*): 0 all at vr.hud_distance, to 2 (never nearer\n"
		"than 1 m)." },
	{ "vr.hud_depth_tracker", _config_real, "-0.55", "HALO_VR_HUD_DEPTH_TRACKER", _environment_value,
		_platform_desktop,
		"With vr.hud = \"visor\", the motion tracker's distance from the HUD's at\n"
		"vr.hud_depth 1, in meters (before it less than 0)." },
	{ "vr.hud_depth_status", _config_real, "-0.35", "HALO_VR_HUD_DEPTH_STATUS", _environment_value,
		_platform_desktop,
		"With vr.hud = \"visor\", the shields' and health's distance from the HUD's\n"
		"at vr.hud_depth 1, in meters." },
	{ "vr.hud_depth_weapon", _config_real, "-0.25", "HALO_VR_HUD_DEPTH_WEAPON", _environment_value,
		_platform_desktop,
		"With vr.hud = \"visor\", the weapon's, its ammunition's and the grenades'\n"
		"distance from the HUD's at vr.hud_depth 1, in meters." },
	{ "vr.hud_depth_world", _config_real, "0.5", "HALO_VR_HUD_DEPTH_WORLD", _environment_value,
		_platform_desktop,
		"With vr.hud = \"visor\", the waypoints' and the players' names' distance\n"
		"from the HUD's at vr.hud_depth 1, in meters." },
	{ "vr.hud_tracker_tilt", _config_real, "20.0", "HALO_VR_HUD_TRACKER_TILT", _environment_value,
		_platform_desktop,
		"With vr.hud = \"visor\" and vr.hud_depth, how far the motion tracker\n"
		"tilts back, in degrees (-45 to 45)." },
	{ "vr.hud_wrap", _config_real, "1.0", "HALO_VR_HUD_WRAP", _environment_value, _platform_desktop,
		"With vr.hud = \"visor\" and vr.hud_depth, the HUD's corners along the\n"
		"visor's curve: the weapon's, the shields' and the motion tracker's panels\n"
		"turned out toward the edges of your view, bending as the visor does (0\n"
		"where the game puts them, to 2)." },
	{ "vr.hud_glow", _config_real, "0.5", "HALO_VR_HUD_GLOW", _environment_value, _platform_desktop,
		"With vr.hud = \"visor\", the HUD's glow on the visor (0 none to 1)." },
	{ "vr.hud_glass", _config_real, "1.0", "HALO_VR_HUD_GLASS", _environment_value, _platform_desktop,
		"With vr.hud = \"visor\", the HUD as light on the visor's glass: the world\n"
		"seen through it, the glass's tint in it and its bloom, and its faint\n"
		"reflection (0 none, as an opaque screen, to 1)." },
	{ "vr.hud_react", _config_real, "1.0", "HALO_VR_HUD_REACT", _environment_value, _platform_desktop,
		"With vr.hud = \"visor\", the HUD reacting to the world: more contrast\n"
		"before bright light (the glass darkening behind it), dimmer in the dark,\n"
		"and with vr.visor_effects disturbed for a moment as the shields are hit,\n"
		"its bloom pulsing red while they are low (0 none to 1)." },
	{ "vr.helmet_rim", _config_real, "1.0", "HALO_VR_HELMET_RIM", _environment_value, _platform_desktop,
		"With vr.hud = \"visor\", the helmet's faceplate about the visor, at the\n"
		"edges of your view, in depth (0 none to 1)." },
	{ "vr.helmet_rim_depth", _config_real, "0.10", "HALO_VR_HELMET_RIM_DEPTH", _environment_value,
		_platform_desktop,
		"The helmet's rim's lip: how far before your eyes it is, in meters (0.05\n"
		"to 0.25)." },
	{ "vr.helmet_rim_reach", _config_real, "0.07", "HALO_VR_HELMET_RIM_REACH", _environment_value,
		_platform_desktop,
		"The helmet's rim's lip: how far in from the edges of your view it begins,\n"
		"a fraction of them (0 to 0.2)." },
	{ "vr.visor_frame", _config_real, "0.4", "HALO_VR_VISOR_FRAME", _environment_value, _platform_desktop,
		"With vr.hud = \"visor\", the visor's glass: the edges of your view\n"
		"darkened, and its faint tint (0 none to 1)." },
	{ "vr.visor_effects", _config_boolean, "true", "HALO_VR_VISOR_EFFECTS", _environment_value, _platform_desktop,
		"With vr.hud = \"visor\", the shields on the visor's glass: their energy\n"
		"across it, the armor's own, as they are hit and as they recharge; its\n"
		"rim pulses red while they are low, and the HUD flickers as they break." },
	{ "vr.visor_energy", _config_real, "1.0", "HALO_VR_VISOR_ENERGY", _environment_value, _platform_desktop,
		"With vr.visor_effects, how strong the shields' energy on the glass is (0\n"
		"none to 2)." },
	{ "vr.menu_distance", _config_real, "2.5", "HALO_VR_MENU_DISTANCE", _environment_value, _platform_desktop,
		"How far in front of you the menus are, in meters." },
	{ "vr.menu_width", _config_real, "2.6", "HALO_VR_MENU_WIDTH", _environment_value, _platform_desktop,
		"How wide the menus are, in meters." },
	{ "vr.hrtf", _config_boolean, "true", "HALO_VR_HRTF", _environment_value, _platform_desktop,
		"Hear the world's sounds as your ears would, on headphones or the\n"
		"headset's speakers: each from its direction by the time and the\n"
		"shadow of your head between your ears, and the tones your ears give\n"
		"a sound from above, below and behind (a model of a head's, HRTF);\n"
		"false pans them left and right, as on the flat screen." },

#endif
	{ "input.touch_controls", _config_string, "\"auto\"", "HALO_TOUCH_CONTROLS", _environment_value,
		_platform_android | _platform_ios,
		"The on-screen touch controls in a game: \"auto\" shows them on a\n"
		"touchscreen while no controller is connected, \"on\" also with a\n"
		"controller, \"off\" never. A device without a touchscreen never shows\n"
		"them. The menus take taps in any case." },
	{ "input.touch_captions", _config_boolean, "true", "HALO_TOUCH_CAPTIONS", _environment_value,
		_platform_android | _platform_ios,
		"The touch controls write what each controller button does in the\n"
		"profile (JUMP, MELEE, FIRE) under it, in the HUD's font and color.\n"
		"false: the buttons alone, drawn in display.hud_button_style." },
	{ "input.touch_aim_assist", _config_boolean, "true", "HALO_TOUCH_AIM_ASSIST", _environment_value,
		_platform_android | _platform_ios,
		"The touch controls' swipe aiming gets a controller's aim assist: the\n"
		"aim slows over a target and follows a moving one. false: none, as a\n"
		"mouse (the bullets' own autoaim stays)." },
	{ "input.touch_gyro_sensitivity", _config_real, "1.0", "HALO_TOUCH_GYRO_SENSITIVITY", _environment_value,
		_platform_android | _platform_ios,
		"The touch controls' gyroscope aiming (the phone's or the tablet's\n"
		"own, switched on in the touch controls' settings): how far the view\n"
		"turns side to side for each degree the device turns, 1 as far. A\n"
		"controller's gyroscope has input.gyro_sensitivity." },
	{ "input.touch_gyro_vertical_sensitivity", _config_real, "1.0", "HALO_TOUCH_GYRO_VERTICAL_SENSITIVITY",
		_environment_value, _platform_android | _platform_ios,
		"How far the view turns up and down for the device's gyroscope, times\n"
		"input.touch_gyro_sensitivity: 1 the same as side to side." },
	{ "input.touch_gyro_smoothing", _config_string, "\"off\"", "HALO_TOUCH_GYRO_SMOOTHING", _environment_value,
		_platform_android | _platform_ios,
		"Steadies the device's gyroscope's smallest motions, as\n"
		"input.gyro_smoothing does a controller's: \"off\", \"low\", \"medium\" or\n"
		"\"high\"." },
	{ "input.touch_crouch", _config_string, "\"toggle\"", "HALO_TOUCH_CROUCH", _environment_value,
		_platform_android | _platform_ios,
		"The touch controls' Crouch: \"toggle\" crouches at a tap until Crouch\n"
		"is tapped again, Jump is pressed, a vehicle's seat is taken or the\n"
		"player dies; \"hold\" crouches while it is held." },
	{ "input.crouch", _config_string, "\"hold\"", "HALO_CROUCH", _environment_value, _platform_all,
		"A controller's or the keys' Crouch: \"hold\" crouches while it is held,\n"
		"as Halo did; \"toggle\" crouches at a tap until Crouch is pressed again,\n"
		"Jump is pressed, a vehicle's seat is taken or the player dies, and still\n"
		"crouches while held.", _scope_player },
	{ "input.crouch_walk", _config_boolean, "false", "HALO_CROUCH_WALK", _environment_value, _platform_all,
		"true: a crouched player stays crouched at a full push of a controller's\n"
		"stick, walking at a crouch's speed; false: a full push stands them up,\n"
		"as Halo did. The touch controls always stay crouched, and the keys walk\n"
		"crouched as before.", _scope_player },
	{ "input.walk", _config_string, "\"hold\"", "HALO_WALK", _environment_value, _platform_all,
		"The keys' Walk (controls.walk): \"hold\" walks while it is held;\n"
		"\"toggle\" walks from one press to the next. Walking, the movement keys\n"
		"move the player at input.walk_speed, as a stick pushed part of the way\n"
		"does: the same input as a controller's, in every game. Crouched, the\n"
		"slower of the two. On foot only; controllers and the touch controls\n"
		"have their sticks.", _scope_keyboard },
	{ "input.walk_speed", _config_string, "\"50\"", "HALO_WALK_SPEED", _environment_value, _platform_all,
		"How fast the keys walk: a percentage of the full speed, 10 to 90 (50\n"
		"by default: half a run, faster than a crouch); or \"tracker\", as fast\n"
		"as a player can go and stay off the enemies' motion trackers (the\n"
		"map's threshold, the player's speeds: about 14% of a run).", _scope_keyboard },
	{ "input.mouse_sensitivity", _config_real, "5.73", "HALO_MOUSE_SENSITIVITY", _environment_value, _platform_desktop,
		"How far the view turns for the mouse's movement, on " CONFIG_MOUSE_MARK " scale:\n"
		"0.022 degrees a count of the mouse times this, with no acceleration,\n"
		"whatever the field of view or the frame rate. The same number as in\n"
		"CS2 turns the same. (Older versions' scale, 0.0022 radians a count,\n"
		"was converted once: times 5.7296.)", _scope_keyboard },
	{ "input.zoom_sensitivity", _config_string, "\"cs2\"", "HALO_ZOOM_SENSITIVITY", _environment_value,
		_platform_desktop,
		"How the mouse turns while zoomed: \"cs2\", by the zoomed field of view\n"
		"over the unzoomed one (CS2's zoom_sensitivity_ratio 1), at every zoom\n"
		"of every weapon; \"halo\", by one over the zoom's magnification, as the\n"
		"game turns. Controllers and the touch controls keep the game's.", _scope_keyboard },
	{ "input.playstation_kernel_driver", _config_boolean, "false", "HALO_PLAYSTATION_KERNEL_DRIVER",
		_environment_value, _platform_desktop,
		"Linux: a PlayStation controller (DualSense, DualShock 4) through the\n"
		"kernel's driver of it (hid-playstation, hid-sony), which needs no setup;\n"
		"false: through SDL's own, which needs Steam's udev rules to open it. Read\n"
		"at start-up." },
	{ "input.invert_mouse", _config_boolean, "false", "HALO_MOUSE_INVERT", _environment_set_is_true, _platform_desktop,
		"Moving the mouse forward looks down.", _scope_keyboard },
	{ "network.block_mouse_aim_assist", _config_boolean, "false", "HALO_NET_BLOCK_MOUSE_AIM_ASSIST", _environment_value,
		_platform_all, "Host: disable optional mouse magnetism for mouse/keyboard players. Controllers and touch keep their own assist." },
	{ "network.shield_effects", _config_string, "\"overshield\"", "HALO_NET_SHIELD_EFFECTS", _environment_value, _platform_all,
		"Host: the shield effects every player of a network game sees, whatever\n"
		"their own: \"stock\", \"glow\", \"light_show\", \"overshield\" (the\n"
		"default), \"glow_overshield\" or \"light_show_overshield\"\n"
		"(display.shield_glow, its light_show intensity,\n"
		"display.overshield_effect); \"players\": not synced, each player sees\n"
		"their own settings'. An online co-op game is always each player's own.\n"
		"SHIELD EFFECTS in Server Setup > Player Options writes its choice here." },
	{ "network.time_of_day", _config_string, "\"default\"", "HALO_NET_TIME_OF_DAY", _environment_value, _platform_all,
		"Host: Path-Traced Time of Day for every player in the match:\n"
		"\"default\" (map's own sun), \"dawn\", \"morning\", \"noon\",\n"
		"\"golden_hour\", \"sunset\", \"twilight\", \"cycle\" (synced live sun\n"
		"sweep), or \"players\" (each player's own display.time_of_day).\n"
		"Locked to \"default\" in Pro 2v2 games. Changed live in Host Controls." },
	{ "network.fire_origins", _config_boolean, "true", "HALO_NET_FIRE_ORIGINS", _environment_value, _platform_all,
		"Host: whether a reported hit the shooter's camera had no line of sight\n"
		"to may still count from where their machine says the shot left, when\n"
		"that is not the camera (a VR build's hand: past a corner the camera is\n"
		"behind), no further than a player leaning out and an arm, and in front\n"
		"of the eye. false: from the camera and vehicles' guns only." },
	{ "network.allow_hit_sounds", _config_boolean, "true", "HALO_NET_ALLOW_HIT_SOUNDS", _environment_value,
		_platform_all,
		"Host: whether the players of your games may hear their hit sounds\n"
		"(audio.hit_sounds, each player's own). false forbids them, for your\n"
		"players and an OpenH1 game's clients (the game's settings carry it,\n"
		"read in the lobby); a Legacy game's clients cannot be told." },
	{ "network.allow_headshot_indicator", _config_boolean, "false", "HALO_NET_ALLOW_HEADSHOT_INDICATOR",
		_environment_value, _platform_all,
		"Host: whether the players of your games may see their headshot\n"
		"indicator (display.headshot_indicator, each player's own). Off unless\n"
		"the host turns it on. true allows it, for\n"
		"your players and an OpenH1 game's clients (the game's settings carry\n"
		"it, read in the lobby). A Legacy host cannot say, so its clients\n"
		"show none." },
	{ "network.predict_hits", _config_boolean, "true", "HALO_NET_PREDICT_HITS", _environment_value, _platform_all,
		"Client of a GOAT H1 game: show your hits on other players at once\n"
		"(the shield's flare and break, the flinch, the death), before the\n"
		"host's word on them comes a round trip later. The host still decides:\n"
		"the kill is announced when its word comes, and a hit it refuses is\n"
		"undone (a player shown dead stands again). false: everything a hit\n"
		"does is shown when the host's word comes." },
	{ "input.mouse_aim_assist", _config_boolean, "false", "HALO_MOUSE_AIM_ASSIST", _environment_value, _platform_desktop,
		"Magnetism while aiming with the mouse, as with a controller: the view\n"
		"slowed and dragged along by a target. The last of the mouse and the\n"
		"right stick to move decides. The bullets' autoaim (bent toward the\n"
		"target) stays either way.", _scope_keyboard },
	{ "input.mouse_vertical_sensitivity", _config_real, "1.0", "HALO_MOUSE_VERTICAL_SENSITIVITY", _environment_value,
		_platform_desktop,
		"How far the view turns up and down for the mouse's movement, times\n"
		"input.mouse_sensitivity (as CS2's m_pitch is of m_yaw): 1 the same as\n"
		"side to side, 0.5 half as far.", _scope_keyboard },

	{ "input.button_prompts", _config_string, "\"auto\"", "HALO_BUTTON_PROMPTS", _environment_value, _platform_all,
		"The HUD's button prompts (\"Hold [X] to pick up\", \"Press [flashlight]\"):\n"
		"\"auto\" names the key or mouse button bound to the action (\"E\", \"Left\n"
		"Click\") while the keyboard and mouse were played with last, as Halo\n"
		"PC did, and draws the controller's button while a controller (or the\n"
		"touch controls) was; \"controller\" always the controller's buttons, as\n"
		"the Xbox; \"keyboard\" always the keys. In VR (but \"controller\"):\n"
		"what presses it on the controllers in the hands, as the runtime names\n"
		"it (\"A Button\", \"Right Hand Trigger\"), or the gesture that does.", _scope_player },
	{ "input.keyboard_layout", _config_string, "\"auto\"", "HALO_KEYBOARD_LAYOUT", _environment_value, _platform_all,
		"The on-screen keyboard's letters: \"qwerty\", \"azerty\", \"qwertz\",\n"
		"\"swedish\" (Finnish too), \"norwegian\", \"danish\", \"spanish\",\n"
		"\"portuguese\" or \"auto\", the\n"
		"system's language's (else game.language's, else QWERTY)." },
	{ "input.controller_p1", _config_string, "\"\"", "HALO_CONTROLLER_P1", _environment_value, _platform_all,
		"P1 custom controller layout; empty uses the profile's preset. Edit in\n"
		"Settings > Controls > Controller > Button Remapping. v4: 27 physical\n"
		"button names (the back paddles, touchpad and misc1-6 too), unbound\n"
		"among them; gameplay and the debug camera have separate bindings.\n"
		"Old ten-action, v2 and v3 layouts are accepted. See\n"
		"docs/controller_remapping.md for the full order." },
	{ "input.controller_p2", _config_string, "\"\"", "HALO_CONTROLLER_P2", _environment_value, _platform_all,
		"P2 custom controller buttons, same format as controller_p1. Empty uses the profile." },
	{ "input.controller_p3", _config_string, "\"\"", "HALO_CONTROLLER_P3", _environment_value, _platform_all,
		"P3 custom controller buttons, same format as controller_p1. Empty uses the profile." },
	{ "input.controller_p4", _config_string, "\"\"", "HALO_CONTROLLER_P4", _environment_value, _platform_all,
		"P4 custom controller buttons, same format as controller_p1. Empty uses the profile." },
	{ "input.controller", _config_string, "\"\"", NULL, _environment_value, _platform_all,
		"A player profile's own controller layout, in its settings.toml (Button\n"
		"Remapping sets it), as input.controller_p1's; empty: the profile's\n"
		"preset. A player whose profile has none has input.controller_p<n>'s.", _scope_profile },
	{ "input.left_stick_dead_zone", _config_integer, "-1", "HALO_LEFT_STICK_DEAD_ZONE", _environment_value, _platform_all,
		"How far the controller's left stick moves before it moves the player,\n"
		"in percent of its travel (0 to 50): lower for finer control, higher for\n"
		"a worn stick that drifts; -1 for the game's own (27%); -2, STICK TEST,\n"
		"the stick's tested dead zone (input.left_stick_tested_dead_zone), 24%\n"
		"before the Stick Test has measured it. On Android, the touch controls'\n"
		"stick too.", _scope_player },
	{ "input.right_stick_dead_zone", _config_integer, "-1", "HALO_RIGHT_STICK_DEAD_ZONE", _environment_value, _platform_all,
		"How far the controller's right stick moves before it turns the view, in\n"
		"percent of its travel (0 to 50); -1 for the game's own (27%); -2, STICK\n"
		"TEST, the stick's tested dead zone (27% untested).", _scope_player },
	{ "input.left_stick_tested_dead_zone", _config_integer, "-1", NULL, _environment_value, _platform_all,
		"The left stick's own dead zone, in percent (0 to 50), which the Stick\n"
		"Test keeps from its drift at rest: input.left_stick_dead_zone's -2,\n"
		"STICK TEST; -1 not tested yet.", _scope_player },
	{ "input.right_stick_tested_dead_zone", _config_integer, "-1", NULL, _environment_value, _platform_all,
		"The same for the right stick (input.right_stick_dead_zone's -2).", _scope_player },
	{ "input.left_stick_outer_dead_zone", _config_integer, "0", "HALO_LEFT_STICK_OUTER_DEAD_ZONE", _environment_value,
		_platform_all,
		"How much of the controller's left stick's travel at its rim reads as a\n"
		"full push, in percent (0 to 30): raise it for a worn stick that never\n"
		"reaches its rim; 0, the game's own, full only at the rim.", _scope_player },
	{ "input.right_stick_outer_dead_zone", _config_integer, "0", "HALO_RIGHT_STICK_OUTER_DEAD_ZONE",
		_environment_value, _platform_all,
		"The same for the right stick, which turns the view.", _scope_player },
	{ "input.look_dead_zone_shape", _config_string, "\"auto\"", "HALO_LOOK_DEAD_ZONE_SHAPE", _environment_value,
		_platform_all,
		"The shape of the look stick's dead zone: \"auto\", the aim style's\n"
		"(input.aim_style: Classic's each direction's own, a square in the\n"
		"middle; Modern's round); \"axial\", each direction's own; \"round\", none\n"
		"within the dead zone whichever way the stick points.", _scope_player },
	{ "input.stick_zoom_sensitivity", _config_real, "1.0", "HALO_STICK_ZOOM_SENSITIVITY", _environment_value,
		_platform_all,
		"How fast a controller's look stick turns the view zoomed in, times the\n"
		"original's (which the zoom's magnification divides): 1 the original's,\n"
		"2 twice as fast. The mouse's is input.zoom_sensitivity.", _scope_player },
	{ "input.look_vertical_sensitivity", _config_real, "1.0", "HALO_LOOK_VERTICAL_SENSITIVITY", _environment_value,
		_platform_all,
		"How fast a controller's look stick turns the view up and down, times\n"
		"what the profile's LOOK SENSITIVITY gives (half its side to side): 1\n"
		"the original's, 2 twice as fast. The mouse and the gyroscope have\n"
		"their own.", _scope_player },
	{ "input.controller_layout_bindings", _config_boolean, "false", "HALO_CONTROLLER_LAYOUT_BINDINGS",
		_environment_value, _platform_all,
		"Settings > Controls > Controller > Button Remapping > Controller Layouts'\n"
		"EXPORT adds the player's Button Remapping buttons to the layout's file\n"
		"([bindings]). Off by default." },
	{ "input.invert_look_horizontal", _config_boolean, "false", "HALO_INVERT_LOOK_HORIZONTAL", _environment_value,
		_platform_all,
		"A controller's look turns the other way: pushing the stick that looks to\n"
		"the right turns the view left. The profile's INVERT LOOK is the up and\n"
		"down; this is the side to side, for every controller.", _scope_player },
	{ "input.rumble_strength", _config_integer, "100", "HALO_RUMBLE_STRENGTH", _environment_value, _platform_all,
		"How strongly the controller rumbles, in percent (0 to 100): 100 the\n"
		"game's own. The profile's VIBRATION still turns it off.", _scope_player },
	{ "input.trigger_resistance", _config_boolean, "false", "HALO_TRIGGER_RESISTANCE", _environment_value,
		_platform_all,
		"A DualSense's trigger that fires (the player's layout's) stiffens while\n"
		"they play: never in a menu, on pause or dead. Off by default.", _scope_player },
	{ "input.aim_style", _config_string, "\"classic\"", "HALO_AIM_STYLE", _environment_value, _platform_all,
		"How a controller's look stick aims: \"classic\", the original's (each\n"
		"direction curved on its own, so a diagonal turns faster, and pushed far\n"
		"enough it accelerates the turn); \"modern\", as MCC's Modern aiming:\n"
		"the push curved as one, the same speed whichever way it points, and the\n"
		"turn accelerated only near side to side. The mouse and the touch\n"
		"controls are not changed.", _scope_player },
	{ "input.modern_aim_acceleration_angle", _config_integer, "20", "HALO_MODERN_AIM_ACCELERATION_ANGLE",
		_environment_value, _platform_all,
		"Modern aim: how far from side to side, in degrees (0 to 45), the look\n"
		"stick can point and still accelerate the turn when pushed fully.", _scope_player },
	{ "input.modern_aim_acceleration_threshold", _config_integer, "-1", "HALO_MODERN_AIM_ACCELERATION_THRESHOLD",
		_environment_value, _platform_all,
		"Modern aim: how far the look stick is pushed, in percent of its travel\n"
		"(0 to 100), before the turn accelerates; -1 for the game's own.", _scope_player },
	{ "input.look_acceleration_strength", _config_real, "1.0", "HALO_LOOK_ACCELERATION_STRENGTH",
		_environment_value, _platform_all,
		"How much a controller's look stick speeds up the turn when held at its\n"
		"edge, times the map's own extra speed (every stock map's: up to 3X over\n"
		"1 s): 1 the map's own, 0 no speeding up, 2 twice the extra speed. For\n"
		"both aim styles; the mouse and the gyroscope are not changed.", _scope_player },
	{ "input.look_acceleration_time", _config_real, "1.0", "HALO_LOOK_ACCELERATION_TIME",
		_environment_value, _platform_all,
		"How long a controller's look stick takes to reach its full sped-up\n"
		"turn, times the map's own time (0.25 to 2): 1 the map's own, 0.5 twice\n"
		"as quickly.", _scope_player },
	{ "input.gyro_aim", _config_string, "\"off\"", "HALO_GYRO_AIM", _environment_value, _platform_all,
		"Aiming by turning a controller that has a gyroscope (a DualSense, a\n"
		"DualShock 4, a Switch Pro Controller or Joy-Cons, a Steam Deck with\n"
		"Steam Input off for the game): \"off\"; \"on\", always; \"hold\", while\n"
		"input.gyro_button is held; \"pause\", always but while it is held (to\n"
		"bring the controller back to the middle); \"touch\", while the thumb is\n"
		"on the right stick (a Steam Deck's or a Steam Controller's, whose sticks\n"
		"sense touch). It turns the view as the mouse does, with no aim assist;\n"
		"the stick keeps its own." },
	{ "input.gyro_button", _config_string, "\"touchpad\"", "HALO_GYRO_BUTTON", _environment_value, _platform_all,
		"The button of input.gyro_aim's \"hold\" and \"pause\": \"touchpad\" (its\n"
		"click), \"left_paddle\", \"right_paddle\" (the back buttons),\n"
		"\"misc\" (Capture, Share or the microphone button), \"left_bumper\",\n"
		"\"right_bumper\", \"left_trigger\", \"right_trigger\", \"left_stick\",\n"
		"\"right_stick\" (their clicks). It still does its own action too." },
	{ "input.gyro_sensitivity", _config_real, "2.0", "HALO_GYRO_SENSITIVITY", _environment_value, _platform_all,
		"How far the view turns side to side for each degree the controller\n"
		"turns: 1 as far, 2 twice as far. Zoomed in, it turns as the mouse does\n"
		"(input.zoom_sensitivity)." },
	{ "input.gyro_vertical_sensitivity", _config_real, "1.0", "HALO_GYRO_VERTICAL_SENSITIVITY", _environment_value,
		_platform_all,
		"How far the view turns up and down for the gyroscope, times\n"
		"input.gyro_sensitivity: 1 the same as side to side." },
	{ "input.gyro_space", _config_string, "\"player\"", "HALO_GYRO_SPACE", _environment_value, _platform_all,
		"Which turn of the controller turns the view side to side: \"player\",\n"
		"a turn about the up direction, however the controller is held (flat,\n"
		"upright or between); \"local\", a turn about the controller's own\n"
		"vertical axis, as if it were held flat." },
	{ "input.gyro_smoothing", _config_string, "\"medium\"", "HALO_GYRO_SMOOTHING", _environment_value,
		_platform_all,
		"Steadies the gyroscope's smallest motions (the hand's tremor), never a\n"
		"real turn's; nothing is lost, only spread over a few hundredths of a\n"
		"second: \"off\", \"low\", \"medium\" or \"high\" (a stronger one steadies\n"
		"faster motions, over a longer time)." },
	{ "input.flick_stick", _config_boolean, "false", "HALO_FLICK_STICK", _environment_value, _platform_all,
		"The right stick as a flick stick, with the default stick layout: pushed\n"
		"to its rim, you turn at once to face where it points (pushed right, a\n"
		"quarter turn right; down, about face); turned round the rim, you turn\n"
		"with it. It does not look up or down: the gyroscope does." },
	{ "input.flick_stick_time", _config_real, "0.1", "HALO_FLICK_STICK_TIME", _environment_value, _platform_all,
		"How long a flick of input.flick_stick takes to turn you, in seconds,\n"
		"0 (at once) to 0.25; it turns as far either way." },

	/* the keyboard and mouse's own controls (port/linux/src/xinput_sdl.c) */
	{ "controls.move_forward", _config_string, "\"W\"", "HALO_KEY_MOVE_FORWARD", _environment_value, _platform_all,
		"The keyboard and mouse's controls, which Settings > Controls Setup\n"
		"changes: up to two keys or buttons each, separated by a comma. Keys by\n"
		"their names on a US keyboard (\"W\", \"Space\", \"Left Ctrl\", \"F1\"): a key\n"
		"is the one in that place on any keyboard, which the menus show by its\n"
		"own label. Buttons: \"Mouse Left\", \"Mouse Right\", \"Mouse Middle\",\n"
		"\"Mouse 4\", \"Mouse 5\", \"Wheel\" (either way), \"Wheel Up\" and \"Wheel\n"
		"Down\"; empty for none. Moving forward:", _scope_keyboard },
	{ "controls.move_backward", _config_string, "\"S\"", "HALO_KEY_MOVE_BACKWARD", _environment_value, _platform_all,
		"Moving backward.", _scope_keyboard },
	{ "controls.strafe_left", _config_string, "\"A\"", "HALO_KEY_STRAFE_LEFT", _environment_value, _platform_all,
		"Moving left.", _scope_keyboard },
	{ "controls.strafe_right", _config_string, "\"D\"", "HALO_KEY_STRAFE_RIGHT", _environment_value, _platform_all,
		"Moving right.", _scope_keyboard },
	{ "controls.jump", _config_string, "\"Space\"", "HALO_KEY_JUMP", _environment_value, _platform_all,
		"Jumping (and skipping cutscenes).", _scope_keyboard },
	{ "controls.crouch", _config_string, CROUCH_KEYS, "HALO_KEY_CROUCH", _environment_value, _platform_all,
		"Crouching.", _scope_keyboard },
	{ "controls.fire", _config_string, "\"Mouse Left\"", "HALO_KEY_FIRE", _environment_value, _platform_all,
		"Firing.", _scope_keyboard },
	{ "controls.throw_grenade", _config_string, "\"G\"", "HALO_KEY_THROW_GRENADE", _environment_value,
		_platform_all,
		"Throwing a grenade.", _scope_keyboard },
	{ "controls.melee", _config_string, "\"F, Mouse 4\"", "HALO_KEY_MELEE", _environment_value, _platform_all,
		"Melee attack.", _scope_keyboard },
	{ "controls.reload", _config_string, "\"R\"", "HALO_KEY_RELOAD", _environment_value, _platform_all,
		"Reloading.", _scope_keyboard },
	{ "controls.zoom", _config_string, "\"Mouse Right, Z\"", "HALO_KEY_ZOOM", _environment_value, _platform_all,
		"Zooming the scope.", _scope_keyboard },
	{ "controls.zoom_in", _config_string, "\"\"", "HALO_KEY_ZOOM_IN", _environment_value, _platform_all,
		"Zooming the scope in a step, as MCC does, to its closest and no further\n"
		"(Zoom cycles back out). \"Wheel Up\" zooms with the mouse's wheel.\n"
		"Unbound by default.", _scope_keyboard },
	{ "controls.zoom_out", _config_string, "\"\"", "HALO_KEY_ZOOM_OUT", _environment_value, _platform_all,
		"Zooming the scope out a step, as MCC does, to no zoom at all. \"Wheel\n"
		"Down\" zooms out with the mouse's wheel. Unbound by default.", _scope_keyboard },
	{ "controls.vehicle_secondary", _config_string, "\"Mouse Right\"", "HALO_KEY_VEHICLE_SECONDARY",
		_environment_value, _platform_all,
		"Firing a vehicle's second weapon (the Scorpion's machine gun, the\n"
		"Banshee's fuel rod), as Halo PC's right click did, and a controller's\n"
		"left trigger does. In such a seat these keys do only this; elsewhere\n"
		"what else they are bound to (Zoom's right click). Throw Grenade fires\n"
		"it too.", _scope_keyboard },
	{ "controls.switch_weapon", _config_string, "\"Wheel, 1\"", "HALO_KEY_SWITCH_WEAPON", _environment_value,
		_platform_all,
		"Switching weapons.", _scope_keyboard },
	{ "controls.switch_grenade", _config_string, "\"X\"", "HALO_KEY_SWITCH_GRENADE", _environment_value, _platform_all,
		"Switching grenades.", _scope_keyboard },
	{ "controls.action", _config_string, "\"E\"", "HALO_KEY_ACTION", _environment_value, _platform_all,
		"The action: picking up (held: swapping weapons), entering and leaving\n"
		"vehicles, pressing switches; never reloading (the controller's X does\n"
		"when there is nothing to act on).", _scope_keyboard },
	{ "controls.flashlight", _config_string, "\"Q\"", "HALO_KEY_FLASHLIGHT", _environment_value, _platform_all,
		"The flashlight.", _scope_keyboard },
	{ "controls.scoreboard", _config_string, "\"Tab\"", "HALO_KEY_SCOREBOARD", _environment_value, _platform_all,
		"Showing the scores (the controller's Back).", _scope_keyboard },
	{ "controls.pause", _config_string, "\"Escape\"", "HALO_KEY_PAUSE", _environment_value, _platform_all,
		"The pause menu (the controller's Start).", _scope_keyboard },
	{ "controls.screenshot", _config_string, "\"F10\"", "HALO_KEY_SCREENSHOT", _environment_value, _platform_all,
		"Save a PNG screenshot in screenshots/ beside maps/ (press once per capture).", _scope_keyboard },
	{ "controls.report", _config_string, "\"F8\"", "HALO_KEY_REPORT", _environment_value, _platform_all,
		"Report a problem: a zip in reports/ beside maps/ (the log, the settings,\n"
		"the GPU, the frame times and a screenshot of that moment), and a GitHub\n"
		"issue opened in the browser, filled in, for it to be dragged into.", _scope_keyboard },
	{ "controls.clip", _config_string, "\"F9\"", "HALO_KEY_CLIP", _environment_value, _platform_all,
		"Clip: mark the demo being recorded at this moment, its last\n"
		"demo.clip_seconds (docs/demos.md).", _scope_keyboard },
	{ "controls.push_to_talk", _config_string, "\"V\"", "HALO_KEY_PUSH_TO_TALK", _environment_value, _platform_all,
		"Voice chat: talk while it is held (audio.voice_chat \"push_to_talk\").", _scope_keyboard },
	{ "controls.chat", _config_string, "\"T\"", "HALO_KEY_CHAT", _environment_value, _platform_all,
		"Network games' text chat: type a line to everyone (Enter sends it,\n"
		"Escape lets it go).", _scope_keyboard },
	{ "controls.team_chat", _config_string, "\"Y\"", "HALO_KEY_TEAM_CHAT", _environment_value, _platform_all,
		"Network games' text chat: type a line to your team.", _scope_keyboard },
	{ "controls.party_accept", _config_string, "\"J\"", "HALO_KEY_PARTY_ACCEPT", _environment_value, _platform_all,
		"Network games: accept the party invite a player sent you (the\n"
		"controller's D-pad Down).", _scope_keyboard },
	{ "controls.vote_yes", _config_string, "\"F1\"", "HALO_KEY_VOTE_YES", _environment_value, _platform_all,
		"Network games' votes (to kick a player, to end the game): vote yes in\n"
		"the vote running, whose box shows at the left.", _scope_keyboard },
	{ "controls.vote_no", _config_string, "\"F2\"", "HALO_KEY_VOTE_NO", _environment_value, _platform_all,
		"Network games' votes: vote no in the vote running.", _scope_keyboard },
	{ "controls.ping", _config_string, "\"Mouse Middle\"", "HALO_KEY_PING", _environment_value, _platform_all,
		"Ping: mark what you aim at (a spot, an enemy, a vehicle, a weapon) for\n"
		"your allies, with a nav point and its distance; again on the same spot\n"
		"takes it away (the controller's D-pad Right).", _scope_keyboard },
	{ "controls.walk", _config_string, "\"Left Shift\"", "HALO_KEY_WALK", _environment_value, _platform_all,
		"Walking: the movement keys move the player slowly while it is held\n"
		"(input.walk, input.walk_speed).", _scope_keyboard },
	{ "controls.spartan_link", _config_string, "\"B\"", "HALO_KEY_SPARTAN_LINK", _environment_value, _platform_all,
		"The Spartan link: your teammates' feeds in the HUD shown or hidden\n"
		"(display.spartan_link).", _scope_keyboard },
	{ "controls.hide_hud", _config_string, "\"F3\"", "HALO_KEY_HIDE_HUD", _environment_value, _platform_all,
		"Hide HUD: the HUD, the reticle and the clock hidden or shown again, for\n"
		"clean footage and screenshots (display.hide_hud). Not while the menu\n"
		"studio is on (debug.menu_studio), whose F3 is its own.", _scope_keyboard },
	{ "controls.photo_mode", _config_string, "\"F4\"", "HALO_KEY_PHOTO_MODE", _environment_value, _platform_all,
		"Path Tracing Photo Mode: freeze the world and fly a free camera with\n"
		"progressive unbiased path tracing (campaign solo and demo playback only).", _scope_keyboard },
	{ "controls.inspect", _config_string, "\"I\"", "HALO_KEY_INSPECT", _environment_value, _platform_all,
		"Inspect weapon: play the weapon's first-person inspect (posing) animation;\n"
		"press again to restart, or fire, melee, reload, zoom or switch weapons to\n"
		"cancel immediately.", _scope_keyboard },

	{ "game.console_log", _config_string, "\"important\"", "HALO_CONSOLE_LOG", _environment_value, _platform_all,
		"What the game's console shows on screen of what it logs: \"important\"\n"
		"(bans, players dropped for cheating, what refuses a command, and the\n"
		"asserts that stop the game), \"all\" (every line, the game's own\n"
		"chatter too), or \"none\" (the asserts that stop the game only). What\n"
		"a command prints shows whatever this is, and debug.txt has every line." },

	{ "game.language", _config_string, "\"\"", "HALO_LANGUAGE", _environment_value, _platform_all,
		"The language the game asks the Xbox for: \"ja\", \"de\", \"fr\", \"es\" or \"it\";\n"
		"empty for English. The game data decides what is translated." },
	{ "display.text_chat", _config_boolean, "true", "HALO_TEXT_CHAT", _environment_value, _platform_all,
		"Show the text chat of network games: false hides its lines and keeps\n"
		"its keys (and a controller's D-pad Up) from opening it, as for purists\n"
		"and streamers." },
	{ "display.chat_style", _config_string, "\"colors\"", "HALO_CHAT_STYLE", _environment_value, _platform_all,
		"The text chat's colors: \"colors\" (names in their team's color, the\n"
		"text a pale blue) or \"white\" (all white, as Custom Edition)." },
	{ "display.menu_fade", _config_boolean, "false", "HALO_MENU_FADE", _environment_value, _platform_all,
		"Choosing a level in the menus fades them to black over a second before\n"
		"the level loads, as on the Xbox; false: the level loads at once." GRAPHICS_CHOOSES },
	{ "game.enhanced_animations", _config_boolean, "true", "HALO_ENHANCED_ANIMATIONS", _environment_value, _platform_all,
		"The player bipeds' grenade throws keep their legs moving (crouched,\n"
		"in the air and in a vehicle's seat too), riders' hands leave the grips\n"
		"to throw and reload, and a player turns with the aim while throwing\n"
		"and in the air (so shots after a turn in a jump go to the crosshair);\n"
		"false: the original animations, which freeze the legs and stand a\n"
		"rider up, and the body, so the campaign's AI plays as on the Xbox. A\n"
		"rule of the game, read as its map begins: in a GOAT H1 network game the\n"
		"host's, on every machine (a Legacy game's players turn)." GRAPHICS_CHOOSES },
	/* (port/linux/game/ragdolls.c, in the builds whose host runs Jolt:
	HALO_PORT_RAGDOLLS; Video Setup's Ragdolls. Live) */
	{ "display.ragdolls", _config_boolean, "true", "HALO_RAGDOLLS", _environment_value, _platform_desktop,
		"true: a character killed plays its death animation and falls limp\n"
		"partway through it, as in Halo 2 and 3 (one thrown into the air by an\n"
		"explosion or a melee blow flies in its airborne death animation and\n"
		"goes limp where it lands; one a vehicle hits goes limp at once and\n"
		"rolls over the hood or off the side), and comes to rest where it\n"
		"lands (Jolt Physics), staying where the game has the body, so it is\n"
		"hit where it is drawn; the default. false: its death\n"
		"animation, as on the Xbox. Drawing only: the body, hit boxes, saved\n"
		"games and the network are as before, and each machine of a network\n"
		"game has its own. The idea is from jojoxdk's Halo 1 MCC Box3D Physics\n"
		"Mod; the code from Chupathingy (ChupathingyCE)." },
	{ "game.campaign_difficulty", _config_integer, "1", "HALO_CAMPAIGN_DIFFICULTY", _environment_value, _platform_all,
		"The difficulty Choose Difficulty opens on: the one chosen last (0 Easy,\n"
		"1 Normal, 2 Heroic, 3 Legendary). The campaign's menus write it." },
	{ "game.sim_rate", _config_integer, "60", "HALO_SIM_RATE", _environment_value, _platform_all,
		"The steps a second of what a player feels in their hands: their own\n"
		"movement and aim, projectiles and thrown items: 30 (as the game was\n"
		"made), 60 or 120, in steps inside the game's 30 ticks a second, which\n"
		"everything else keeps. Aim and shots are taken each step, so a moving\n"
		"target can be hit more often at 60 and 120; a hit's damage is the same.\n"
		"For games of this computer alone: the campaign,\n"
		"split screen and games with bots. Network games play at the rate they\n"
		"agreed on (a Legacy game's 30, a GOAT H1 game's network.sim_rate), and\n"
		"saved films at 30, whatever this is." },
	{ "game.priority", _config_string, "\"normal\"", "HALO_PRIORITY", _environment_value, _platform_guest,
		"Linux: \"normal\" runs the game at the normal priority whatever its\n"
		"launcher's (a launcher run at a low one, as CachyOS runs Steam, left the\n"
		"game behind every other program's work); \"inherit\" keeps the\n"
		"launcher's. Read by the host as it starts (port/android/host/host_common.c)." },
	{ "game.map_cache_megabytes", _config_integer, "0", "HALO_MAP_CACHE_MEGABYTES", _environment_value, _platform_all,
		"The most the decompressed maps the game keeps (the save folder's z/)\n"
		"may take of the disk, in MB. 0 (Settings' Instant Loading): every\n"
		"stock map, 3.0 GB, unpacked once, in the background, and then loaded\n"
		"without waiting, short of a twentieth of the disk (at least 2 GB, at\n"
		"most 5 GB), which it always keeps free. 730 (Disk Space Saver): the Xbox's\n"
		"six cache files' room, the least it takes; a map is unpacked as it is\n"
		"played, and none ahead. A change gives maps up at once." },
	{ "game.practice_keys", _config_boolean, "false", "HALO_PRACTICE_KEYS", _environment_value, _platform_all,
		"Practice keys for speedrunners: game.practice_save_key, _load_key and\n"
		"_restart_key save and load the game's state (core_save, core_load)\n"
		"and start the level over, in a game of this computer's.\n"
		"Using one, a cheat, game_speed or a core's load shows a PRACTICE mark\n"
		"until the level's next fresh start, whatever this is; the speedrun\n"
		"state block and demos record it too." },
	{ "game.practice_save_key", _config_string, "\"\"", "HALO_PRACTICE_SAVE_KEY", _environment_value, _platform_all,
		"Practice: the key (as controls.* name one, \"F5\") that saves the game's\n"
		"state, as the console's core_save does (game.practice_keys). Unbound\n"
		"by default." },
	{ "game.practice_load_key", _config_string, "\"\"", "HALO_PRACTICE_LOAD_KEY", _environment_value, _platform_all,
		"Practice: the key that loads the state saved, as the console's\n"
		"core_load does (game.practice_keys). Unbound by default." },
	{ "game.practice_restart_key", _config_string, "\"\"", "HALO_PRACTICE_RESTART_KEY", _environment_value,
		_platform_all,
		"Practice: the key that starts the level over, as the pause menu's\n"
		"restart does (game.practice_keys). Unbound by default." },
	{ "game.auto_pickup", _config_boolean, "false", "HALO_AUTO_PICKUP", _environment_value, _platform_all,
		"Multiplayer: a player with an empty weapon slot picks up a weapon by\n"
		"walking over it, as Custom Edition does. false (the Xbox's way): they\n"
		"hold the action button for it. The campaign always picks it up. A game\n"
		"of this computer's reads it as its map begins; in a network game the\n"
		"host's decides, read in the lobby; a Legacy game, and OpenCE's\n"
		"players, always walk over (OpenCE's way)." },
	{ "game.scenario_help", _config_boolean, "false", "HALO_SCENARIO_HELP", _environment_value, _platform_all,
		"The campaign's help screens, which pause the game the first time a\n"
		"player drives a Scorpion or a Banshee on Normal (the levels' scripts'\n"
		"display_scenario_help). false: not shown, the scripts going on as if\n"
		"they had been and closed; true: shown, as the Xbox and Halo PC did." },
	{ "campaign.bigger_battles", _config_string, "\"off\"", "HALO_BIGGER_BATTLES", _environment_value, _platform_all,
		"The campaign's battles, solo, split screen and co-op this computer\n"
		"hosts: \"2x\" or \"3x\" makes each squad of enemies a level places that\n"
		"many times as large, after co-op's EXTRA ENEMIES grew it (the two\n"
		"multiply; on Legendary half as many of these extras); \"off\": the\n"
		"original's. Read as a level begins; a loaded save keeps the size it was\n"
		"played at. Settings > Interface > Campaign, and BATTLE in the co-op\n"
		"host's lobby." },
	{ "campaign.scoring", _config_boolean, "true", "HALO_CAMPAIGN_SCORING", _environment_value, _platform_all,
		"Campaign scoring, solo, split screen and co-op this computer hosts:\n"
		"points for each kill (more for tougher enemies, headshots, melee,\n"
		"sticks, multi-kills and streaks), times the difficulty, and a bonus\n"
		"as a level ends, with personal bests per level, difficulty and\n"
		"player count (campaign_scores.txt). false: no score is kept. Read as\n"
		"a level begins; a co-op host sends its word to the players. The\n"
		"score never changes the game." },
	{ "game.spartan_link", _config_boolean, "true", "HALO_GAME_SPARTAN_LINK", _environment_value, _platform_all,
		"Hosting a team game: whether its players may show their Spartan link\n"
		"(display.spartan_link); false, nobody's shows in it. Co-op always\n"
		"has it. A network game's host's decides, read in the lobby (the\n"
		"lobby's and Host Controls' SPARTAN LINK change it); a Legacy game's\n"
		"OpenCE players have none." },
	{ "game.vehicle_hijack", _config_boolean, "true", "HALO_VEHICLE_HIJACK", _environment_value, _platform_all,
		"Halo 2's boarding: a player near an enemy's Ghost, Warthog or low or\n"
		"hovering Banshee, standing or passing them, holds the action button to\n"
		"leap at the seat, throw the rider out and take it; on the Scorpion they\n"
		"ride its top and beat on the hatch (melee) until the driver dies (never\n"
		"a turret or a passenger's seat; never an ally; never a vehicle coming\n"
		"at them). The campaign and multiplayer alike. A game of this\n"
		"computer's reads it as its map begins; in a network game the host's\n"
		"decides, read in the lobby (Host Controls' VEHICLE HIJACKING changes\n"
		"it during a game); a Legacy game never hijacks (OpenCE's way). On by\n"
		"default; false turns it off." },
	{ "game.ally_weapon_swap", _config_boolean, "true", "HALO_ALLY_WEAPON_SWAP", _environment_value, _platform_all,
		"Halo 2's weapon swap with an ally, in the campaign: on foot, facing an\n"
		"armed ally (a marine, the crew, Sergeant Johnson), hold the action\n"
		"button to trade the weapon in your hand for theirs, rounds and all\n"
		"(never an unarmed ally, one in a vehicle, or a flag or ball). A game of\n"
		"this computer's reads it as its map begins; in a co-op game the host's\n"
		"decides, read in the lobby; a Legacy game never swaps (OpenCE's way).\n"
		"false turns it off." },
	{ "game.max_bodies", _config_integer, "12", "HALO_MAX_BODIES", _environment_value, _platform_all,
		"The most dead bodies a multiplayer game keeps on the ground: past it,\n"
		"the oldest that no person sees goes (a bot's view does not count, nor\n"
		"does anyone see one go). 12, the ragdolls' budget, so every body is drawn\n"
		"as it fell. 0: the game's own garbage collection (50 per 16 players).\n"
		"The campaign keeps the game's own. Hosting: the host's decides, read as\n"
		"the map begins." },
	{ "game.royale", _config_boolean, "false", "HALO_ROYALE", _environment_value, _platform_all,
		"Experimental and unfinished, for testing: an extra game type in the\n"
		"menus. Leave it false." },
	{ "game.glassed", _config_boolean, "false", "HALO_GLASSED", _environment_value, _platform_all,
		"Glassed, for testing: a battle royale on The Silent Cartographer, for\n"
		"squads of two or solos. Fire takes the island, a first death is fought\n"
		"out in the gulag, and the last squad wins. true: adds its game type to\n"
		"the menus. The host's counts." },
	{ "game.duel", _config_boolean, "false", "HALO_DUEL", _environment_value, _platform_all,
		"Duel, for testing: two players fight with one life a round, the winner\n"
		"stays on and the rest wait in line. true: adds its game type to the\n"
		"menus. The host's counts." },
	{ "game.spectate_on_death", _config_string, "\"off\"", "HALO_SPECTATE_ON_DEATH", _environment_value,
		_platform_all,
		"While you are dead in co-op or a team game, waiting to respawn:\n"
		"\"teammates\" shows a living teammate's view through their eyes (their\n"
		"aim, their zoom, their weapon in hand), drawn from this computer's copy\n"
		"of the game; A (or the jump key) goes to the next teammate. A\n"
		"free-for-all game shows nobody's. \"off\": the game's death camera\n"
		"(network co-op follows a teammate from behind, as before)." },
	{ "game.custom_edition", _config_boolean, "true", "HALO_CUSTOM_EDITION", _environment_value, _platform_all,
		"Load and run Halo Custom Edition maps (not those that need OpenSauce):\n"
		"put them and Custom Edition's bitmaps.map, sounds.map and loc.map in\n"
		"the custom_maps folder beside the maps folder; the map lists show them\n"
		"as CUSTOM SINGLEPLAYER and CUSTOM MULTIPLAYER. Their tags are checked\n"
		"as the game's own maps' are before they run; false refuses them\n"
		"(docs/custom_edition_caches.md)." },
	{ "bots.count", _config_integer, "0", "HALO_BOTS", _environment_value, _platform_all,
		"Computer players (bots) in a game this computer hosts (any gametype\n"
		"but Race): 0 to 64\n"
		"join its lobby with the players, as far as the game has room: a local\n"
		"(split screen) game, or a system link or internet one, where the host\n"
		"plays them and the other machines see them as players (bots.make_room).\n"
		"0: none, as in the stock game." },
	{ "bots.skill", _config_string, "\"normal\"", "HALO_BOT_SKILL", _environment_value, _platform_all,
		"How well the bots play: \"easy\", \"normal\", \"heroic\" or \"legendary\"\n"
		"(how soon they react, how well they aim, how far they see)." },
	{ "bots.teams", _config_string, "\"even\"", "HALO_BOT_TEAMS", _environment_value, _platform_all,
		"In team games: \"even\" puts the bots on both teams, evening them with\n"
		"the players; \"against\" puts them all on the team the players are not on." },
	{ "bots.make_room", _config_boolean, "true", "HALO_BOTS_MAKE_ROOM", _environment_value, _platform_all,
		"With bots (bots.count): a bot leaves as a player joins, so that the\n"
		"game has no more than bots.fill_to players and bots, and comes back as\n"
		"a player leaves (the lobby's FILL TO). false: the bots stay, and a\n"
		"network game's most players are its players' alone (the lobby's ADD)." },
	{ "bots.fill_to", _config_integer, "16", "HALO_BOTS_FILL_TO", _environment_value, _platform_all,
		"With bots.make_room, the players and bots a game is filled to (2 to\n"
		"128; no more than its most players)." },
	{ "bots.tactics", _config_boolean, "false", "HALO_BOTS_TACTICS", _environment_value, _platform_all,
		"In team games, a team's bots play together: they keep apart and within\n"
		"reach of each other, fire at the enemy a teammate hurts and take angles\n"
		"apart on one enemy, go after a teammate's killer, close in after a kill\n"
		"and fall back together, and share out the power weapons and the escort\n"
		"of a human teammate. false: each bot plays on its own (measured, the\n"
		"team play slows the fights and wins no more)." },
	{ "bots.share_sightings", _config_boolean, "true", "HALO_BOTS_SHARE_SIGHTINGS", _environment_value, _platform_all,
		"A team's bots share the enemies they see, each sighting reaching the\n"
		"team's other bots bots.share_delay after it, as a callout would; it\n"
		"counts for where they go and look, never their aim (a bot fires only\n"
		"at what it sees). false: a bot knows only what it saw itself." },
	{ "bots.share_delay", _config_real, "1.0", "HALO_BOTS_SHARE_DELAY", _environment_value, _platform_all,
		"With bots.share_sightings: the seconds from a bot's sighting of an\n"
		"enemy to its teammates' knowing of it (0 to 5)." },
	{ "bots.control", _config_boolean, "false", "HALO_BOT_CONTROL", _environment_value, _platform_all,
		"The host's control of its bots from outside the game (scripts, agents,\n"
		"`halo bots <command>`): orders, traits, adding and removing bots. true:\n"
		"a game this computer runs listens on 127.0.0.1 alone, with a token it\n"
		"writes to bot_control.txt next to config.toml, new each time. Also\n"
		"`halo --bot-control`. A dedicated server takes the same commands from its\n"
		"admins (RCON, HTTP: \"bots <command>\") whatever this says\n"
		"(docs/bot_control.md)." },
	{ "bots.control_port", _config_integer, "25190", "HALO_BOT_CONTROL_PORT", _environment_value, _platform_all,
		"With bots.control: the TCP port of 127.0.0.1 it listens on (the next\n"
		"nine if that one is taken)." },
	{ "bots.vehicles", _config_boolean, "true", "HALO_BOTS_VEHICLES", _environment_value, _platform_all,
		"On maps with open ground, the bots use the vehicles as people do: they\n"
		"ride a teammate's Warthog (the gun first), drive a Warthog, a Ghost or\n"
		"a Scorpion and fly a Banshee they find near, run players down, circle a\n"
		"fight for their gunner, make strafing runs in a Banshee, put an\n"
		"overturned vehicle back on its wheels and get out of one stuck or\n"
		"overturned. false: the bots stay on foot." },
	{ "display.viewmodel_shield", _config_boolean, "false", "HALO_VIEWMODEL_SHIELD", _environment_value, _platform_all,
		"The energy shield's flare on the first-person arms too, as on the body\n"
		"(the stock game draws it on the body only): it shows as the shield\n"
		"takes hits and fades after them; a full shield untouched shows none.\n"
		"An overshield stays lit on the arms with display.overshield_effect.", _scope_player },
	{ "display.first_person_legs", _config_boolean, "true", "HALO_FIRST_PERSON_LEGS", _environment_value, _platform_all,
		"Your own legs in first person, seen looking down: your body as others\n"
		"see it, drawn but its head and arms, moving as it moves, with its shadow.", _scope_player },
	{ "display.overshield_effect", _config_boolean, "true", "HALO_OVERSHIELD_EFFECT", _environment_value, _platform_all,
		"The overshield as this machine draws it: its flare lit as it charges\n"
		"and staying lit for as long as it lasts, its energy slower, in its own\n"
		"color (the powerup's), on the first-person arms too with\n"
		"viewmodel_shield; a hit on it plays what the projectile plays on an\n"
		"Elite's shield. Only what is drawn and heard changes. false: as the\n"
		"stock game draws it (no flare of its own). In a network game, the\n"
		"host's network.shield_effects decides, unless it is \"players\" (each\n"
		"player's own) or the game is co-op." },
	{ "display.overshield_layer_color", _config_boolean, "true", "HALO_OVERSHIELD_LAYER_COLOR", _environment_value,
		_platform_all,
		"The overshield's flare (display.overshield_effect) in the color of\n"
		"its layer the HUD's shield meter shows on top: green while the green\n"
		"layer lasts, then red, the powerup's, once only the red is left.\n"
		"false: red throughout. Only this machine's drawing changes." },
	{ "display.shield_glow", _config_boolean, "false", "HALO_SHIELD_GLOW", _environment_value, _platform_all,
		"Energy shields light what is around them as they flare, as plasma\n"
		"does, in the shield's own color. In a network game, the host's\n"
		"network.shield_effects decides, unless it is \"players\" (each\n"
		"player's own) or the game is co-op." },
	{ "display.shield_glow_intensity", _config_string, "\"default\"", "HALO_SHIELD_GLOW_INTENSITY", _environment_value, _platform_all,
		"How far the shield glow reaches: \"default\" or \"light_show\" (three\n"
		"times as far, and at full strength from a third of the flare).\n"
		"In a network game, the host's network.shield_effects decides, unless\n"
		"it is \"players\" (each player's own) or the game is co-op." },
	{ "display.dynamic_lights", _config_string, GRAPHICS_DYNAMIC_LIGHTS, "HALO_DYNAMIC_LIGHTS", _environment_value,
		_platform_all,
		"The light of plasma bolts, needles, rockets, muzzle flashes and\n"
		"explosions: \"classic\" (the game's own) or \"enhanced\": for each pixel\n"
		"of the walls and models, through the walls' bump maps, gliding with\n"
		"the bolt between ticks, brighter in its core and fading softly, with\n"
		"a glow about each plasma bolt, and lighting your own weapon and hands." GRAPHICS_CHOOSES },
	{ "display.dynamic_light_bounce", _config_boolean, "false", "HALO_DYNAMIC_LIGHT_BOUNCE", _environment_value,
		_platform_all,
		"With display.dynamic_lights \"enhanced\": the strongest plasma bolts,\n"
		"explosions, muzzle flashes and rockets light the walls near them, and\n"
		"those walls send a little of that light on in their own color (a\n"
		"blue bolt's spill on a red wall turns purple). Found with a few rays\n"
		"through the level on the CPU, so it works on any graphics card. The\n"
		"level's own light already has its bounce baked in. Only the drawing\n"
		"changes." },
	{ "display.rt_bounce", _config_boolean, "false", "HALO_RT_BOUNCE", _environment_value, _platform_all,
		"With display.dynamic_lights \"enhanced\" and display.ambient_occlusion\n"
		"\"world\" or \"ray_traced\", on a graphics card that ray traces\n"
		"(Vulkan): the bounced light of plasma bolts, explosions, muzzle\n"
		"flashes and the flashlight traced on the GPU off the real walls and\n"
		"objects, in their colors, in place of display.dynamic_light_bounce's\n"
		"few lights. Only the drawing changes." RAY_TRACING_CHOOSES },
	{ "display.ambient_occlusion", _config_string, GRAPHICS_AMBIENT_OCCLUSION, "HALO_AMBIENT_OCCLUSION",
		_environment_value, _platform_all,
		"Ambient occlusion, which the Xbox did not have: the ambient light of\n"
		"characters, vehicles and scenery dimmed where they meet the world and\n"
		"in their creases, and the level's dimmed under them (a marine on a\n"
		"bench, a Warthog on the sand), found in the world from the level's\n"
		"distance field and the objects' shapes (docs/world-ao.md). The levels'\n"
		"own corners keep their baked light, and self-illuminated surfaces,\n"
		"lights and your weapon keep theirs: \"off\", \"world\" or \"ray_traced\"\n"
		"(\"world\" with the objects' shade found by the GPU's ray tracing,\n"
		"through their own shapes, where the GPU and its Vulkan driver have ray\n"
		"queries; \"world\" elsewhere, the Mac's and iOS's Metal included). The\n"
		"older \"subtle\" and \"strong\" are read as \"world\"."
		"\nCommented out, display.graphics and display.ray_tracing choose it." },
	{ "display.soft_particles", _config_boolean, GRAPHICS_SOFT_PARTICLES, "HALO_SOFT_PARTICLES", _environment_value,
		_platform_desktop,
		"Smoke, dust, steam and weather fade softly where they meet walls and\n"
		"floors, as the VR mode draws them, instead of the hard line the Xbox\n"
		"drew where they cut into them; false draws them as the Xbox did. Not\n"
		"your own weapon's effects. Where the renderer draws it (Vulkan's)."
		GRAPHICS_CHOOSES },
	{ "display.alpha_coverage", _config_boolean, GRAPHICS_ALPHA_COVERAGE, "HALO_ALPHA_COVERAGE", _environment_value,
		_platform_all,
		"Distant fences, grates and leaves keep their density instead of thinning\n"
		"out and shimmering: the smaller versions of a cut-out texture keep as\n"
		"many of their texels drawn as the full-size one has, made once as it is\n"
		"read. false draws them as the Xbox did."
		GRAPHICS_CHOOSES },
	{ "display.smooth_lightmaps", _config_boolean, GRAPHICS_SMOOTH_LIGHTMAPS, "HALO_SMOOTH_LIGHTMAPS",
		_environment_value, _platform_all,
		"The level's baked lighting filtered smoothly, so that its coarse texels\n"
		"don't show as stair steps and diamonds on walls and floors at high\n"
		"resolutions; false filters it as the Xbox did."
		GRAPHICS_CHOOSES },
	{ "display.shield_color", _config_string, "\"default\"", "HALO_SHIELD_COLOR", _environment_value, _platform_all,
		"Your energy shield's color, as this machine draws it: \"default\" (the\n"
		"shield's own) or a multiplayer armor color: white, black, red, blue,\n"
		"gray, yellow, green, pink, purple, cyan, cobalt, orange, teal, sage,\n"
		"brown, tan, maroon or salmon.", _scope_player },

	{ "game.unlock_all_levels", _config_boolean, "false", "HALO_UNLOCK_ALL_LEVELS", _environment_value, _platform_all,
		"true: a profile made from now on starts with every campaign level\n"
		"finished on every difficulty, so any level can be played. false: a new\n"
		"profile starts at The Pillar of Autumn and opens each level as the one\n"
		"before it is finished, as on the Xbox. Profiles already made keep their\n"
		"progress; the console's profile_reset_campaign starts one over." },

	{ "game.downloaded_maps", _config_string, "\"\"", "HALO_DOWNLOADED_MAPS", _environment_value, _platform_all,
		"Maps played as downloaded ones, besides those map sharing downloaded:\n"
		"their names (bloodgulch, hugeass), separated by commas, or \"*\" for\n"
		"every map. A downloaded map's scripts may not change the player's\n"
		"settings or other players' games (debug.txt names what they were\n"
		"refused)." },

	{ "demo.record", _config_boolean, "true", "HALO_DEMO_RECORD", _environment_value, _platform_all,
		"true: record every game this computer plays or hosts (the campaign,\n"
		"split screen, games with bots, network games it hosts) as a demo in\n"
		"paths.data's demos/ folder for Theater playback: its ticks' input and\n"
		"what reached the game from elsewhere, which plays back exactly (docs/demos.md)." },
	{ "demo.keep_count", _config_integer, "20", "HALO_DEMO_KEEP_COUNT", _environment_value, _platform_all,
		"The most demos kept: the oldest are deleted as a new one begins. Pinned\n"
		"demos (demos/kept/) are never deleted, nor counted." },
	{ "demo.keep_megabytes", _config_integer, "2048", "HALO_DEMO_KEEP_MEGABYTES", _environment_value, _platform_all,
		"The most the demos kept may take of the disk, in MB (the pinned ones\n"
		"not counted): the oldest are deleted as a new one begins." },
	{ "demo.snapshot_seconds", _config_real, "10.0", "HALO_DEMO_SNAPSHOT_SECONDS", _environment_value, _platform_all,
		"How often a demo keeps the whole game state, in seconds, for its\n"
		"playback to seek to." },
	{ "demo.clip_seconds", _config_real, "30.0", "HALO_DEMO_CLIP_SECONDS", _environment_value, _platform_all,
		"How much of the demo before it the clip key marks, in seconds." },
	{ "demo.play", _config_string, "\"\"", "HALO_DEMO_PLAY", _environment_value, _platform_all,
		"A demo to play as the game starts (its file; also halo --demo <file>);\n"
		"empty for none." },
	{ "paths.data", _config_string, "\"\"", "HALO_DATA_ROOT", _environment_value, _platform_desktop,
		"The folder holding the game data's maps folder; empty looks in the\n"
		"working directory and its assets folder. Windows paths are easiest in\n"
		"single quotes: 'C:\\Games\\Halo'." },
	{ "paths.saves", _config_string, "\"\"", "HALO_SAVE_ROOT", _environment_value, _platform_desktop,
		"Where saved games and profiles go; empty for the usual place\n"
		"(~/.local/share/halo-linux, or %APPDATA%\\halo on Windows)." },
	{ "paths.custom_edition", _config_string, "\"\"", "HALO_CUSTOM_EDITION_ROOT", _environment_value, _platform_desktop,
		"A Halo Custom Edition install whose maps folder is looked in after the\n"
		"custom_maps folder for Custom Edition maps and their bitmaps.map,\n"
		"sounds.map and loc.map (game.custom_edition); empty for none." },
	{ "paths.logs", _config_string, "\"\"", "HALO_LOG_ROOT", _environment_value, _platform_desktop,
		"Where debug.txt, bans.txt and cheaters.txt go; empty for the data\n"
		"folder. Lets the data folder be read-only (a dedicated server's maps\n"
		"mounted so)." },
	{ "paths.custom_maps", _config_string, "\"\"", "HALO_CUSTOM_MAPS_ROOT", _environment_value, _platform_desktop,
		"The custom_maps folder (Custom Edition maps, and their bitmaps.map,\n"
		"sounds.map and loc.map); empty for the one in the data folder." },
	{ "paths.mcc_maps", _config_string, "\"\"", "HALO_MCC_MAPS_ROOT", _environment_value, _platform_desktop,
		"The mcc_maps folder (Halo 1 MCC maps and packages, campaign mods in\n"
		"their own folders); empty for the one in the data folder. Downloaded\n"
		"packages are staged in an mcc_staging folder beside it." },
	{ "paths.steam", _config_string, "\"\"", "HALO_STEAM_ROOT", _environment_value, _platform_desktop,
		"A Steam folder (or Steam library) to check first for subscribed Halo CE\n"
		"Workshop items. Empty uses automatic discovery: Windows registry, Linux\n"
		"Steam/XDG hints, usual folders and their libraries. Windows paths use single\n"
		"quotes: 'D:\\Steam'." },
	{ "paths.mcc", _config_string, "\"\"", "HALO_MCC_ROOT", _environment_value, _platform_desktop,
		"The Halo MCC install's folder (the one holding MCC and halo1) that\n"
		"Import from MCC reads. Empty finds it in Steam's libraries." },
	{ "game.mcc_campaigns", _config_boolean, "true", "HALO_MCC_CAMPAIGNS", _environment_value, _platform_all,
		"Use explicit MCC campaign manifests for mission discovery, ordering and\n"
		"progression. Reopen the map list after changing this." },
	{ "game.workshop_maps", _config_boolean, "true", "HALO_WORKSHOP_MAPS", _environment_value, _platform_desktop,
		"Discover installed Halo CE Steam Workshop maps. Read-only desktop\n"
		"discovery; manually installed mcc_maps packages always remain available." },
	{ "game.mcc_collections", _config_boolean, "true", "HALO_MCC_COLLECTIONS", _environment_value, _platform_all,
		"Group identified MCC packages into the bundled Workshop collections.\n"
		"Works with imported packages without Steam; reopen the map list after changing." },
	{ "game.mcc_breadcrumbs", _config_boolean, "false", "HALO_MCC_BREADCRUMBS", _environment_value, _platform_all,
		"MCC maps: MCC's improved (\"breadcrumbs\") nav points, the trail of\n"
		"markers to each objective that campaign mods built on MCC's own levels\n"
		"show only while they are on. false: off, as MCC played them for the\n"
		"players who reported them (issue 1658), unless a map turns on its own\n"
		"breadcrumbs_navpoints_enabled_override; true: on. In co-op the host's\n"
		"decides; a demo plays by its recording's." },

	{ "network.address", _config_string, "\"\"", "HALO_NET_ADDRESS", _environment_value, _platform_all,
		"This machine's IPv4 address for system link, for a machine on several\n"
		"networks; empty chooses one." },
	{ "network.broadcast", _config_string, "\"\"", "HALO_NET_BROADCAST", _environment_value, _platform_all,
		"Comma-separated IPv4 addresses system link sends its announcements to\n"
		"instead of the local network's broadcast address (for VPNs); empty for\n"
		"the local network." },
	{ "network.port", _config_integer, "5150", "HALO_NET_PORT", _environment_value, _platform_all,
		"The UDP port system link games are hosted on (5150, the Xbox's; the\n"
		"clients' is the next). Another lets copies of the game host side by\n"
		"side on one computer, for tests and dedicated setups: a LAN game on\n"
		"another port is found only by machines set to it." },
	{ "network.online", _config_boolean, "true", "HALO_NET_ONLINE", _environment_value, _platform_all,
		"Internet play: hosting makes an invite link (logged, and put on the\n"
		"clipboard) that lets whoever has it join over the internet; opening a\n"
		"link (or copying one before switching to the game) joins. Only people\n"
		"with the invite can join. Off keeps system link to the local network." },
	{ "network.join_from_clipboard", _config_boolean, "true", "HALO_NET_JOIN_FROM_CLIPBOARD", _environment_value,
		_platform_all,
		"Join the game of an invite link found on the clipboard when the game\n"
		"comes to the front." },
	{ "network.tunnel_port", _config_integer, "0", "HALO_NET_TUNNEL_PORT", _environment_value, _platform_all,
		"The UDP port internet play uses; 0 picks one. A fixed one can be\n"
		"forwarded on the router, for networks whose NAT stops connections." },
	{ "network.client_timeout_seconds", _config_integer, "15", "HALO_NET_CLIENT_TIMEOUT_SECONDS", _environment_value,
		_platform_all,
		"Seconds a host waits for a machine it hears nothing from before it\n"
		"drops it (5 to 300; the stock game's 15). Longer keeps players whose\n"
		"connection stalls (a browser tab in the background) at the cost of\n"
		"frozen players for longer when one really goes." },
	{ "network.allow_upnp", _config_boolean, "true", "HALO_NET_ALLOW_UPNP", _environment_value, _platform_all,
		"Let internet play ask the router (UPnP) to forward its port, for\n"
		"networks whose NAT stops connections: when a player joins this\n"
		"machine's game, and when joining a game takes too long. False never\n"
		"asks." },
	{ "network.public_lobby", _config_boolean, "true", "HALO_NET_PUBLIC_LOBBY", _environment_value, _platform_all,
		"The server browser: public games are listed through the signalling\n"
		"brokers, and Join Game > Server Browser shows them. False lists no\n"
		"game of this machine's and shows none." },
	/* (the server browsers' Filters: menu_functions.c's browser_filters_read;
	the first two named as OpenCE names them) */
	{ "network.browser_show_full", _config_boolean, "true", "HALO_NET_BROWSER_SHOW_FULL", _environment_value,
		_platform_all,
		"The server browsers list full games (their Filters page)." },
	{ "network.browser_show_empty", _config_boolean, "true", "HALO_NET_BROWSER_SHOW_EMPTY", _environment_value,
		_platform_all,
		"The server browsers list games with no player (their Filters page)." },
	{ "network.browser_show_password", _config_boolean, "true", "HALO_NET_BROWSER_SHOW_PASSWORD",
		_environment_value, _platform_all,
		"The server browsers list games that need a password (their Filters\n"
		"page)." },
	{ "network.browser_maps", _config_string, "\"yes\"", "HALO_NET_BROWSER_MAPS", _environment_value, _platform_all,
		"The server browser lists games on maps this machine lacks: \"yes\", \"no\",\n"
		"or \"downloadable\" (those of a Custom Edition map its host shares)." },
	{ "network.browser_ping", _config_integer, "0", "HALO_NET_BROWSER_PING", _environment_value, _platform_all,
		"The server browsers list only games whose ping is under this many\n"
		"milliseconds (300, 250, 150, 100 or 50); 0 lists every game. A game\n"
		"whose ping is not known (a local network game's, a dedicated\n"
		"server's, one still being timed) is listed." },
	{ "network.browser_tick", _config_string, "\"any\"", "HALO_NET_BROWSER_TICK", _environment_value, _platform_all,
		"The server browsers list only games of this tick rate (their Filters\n"
		"page): \"any\", \"30\", \"60\" or \"120\" (GOAT H1 games at that rate),\n"
		"or \"legacy\" (OpenCE's netcode)." },
	{ "network.browser_game_type", _config_string, "\"any\"", "HALO_NET_BROWSER_GAME_TYPE", _environment_value,
		_platform_all,
		"The server browsers list only games of this type (their Filters\n"
		"page): \"any\", \"slayer\" (free for all), \"team_slayer\", \"ctf\",\n"
		"\"oddball\", \"king\", \"race\", OpenCE's \"swat\", \"infection\" or\n"
		"\"gun_game\", \"coop\" (the campaign), or \"pro_2v2\" (PRO 2V2's)." },
	{ "network.browser_tab", _config_string, "\"all\"", "HALO_NET_BROWSER_TAB", _environment_value, _platform_all,
		"The server browsers' tab, the one shown last: \"all\", \"dedicated\",\n"
		"\"openh1\", \"legacy\", \"coop\" or \"favorites\". The browsers write it." },
	{ "network.browser_sort", _config_string, "\"players\"", "HALO_NET_BROWSER_SORT", _environment_value,
		_platform_all,
		"The column the server browsers sort by, the one chosen last:\n"
		"\"players\", \"ping\", \"server\", \"map\" or \"mode\". The browsers write it." },
	{ "network.browser_sort_descending", _config_boolean, "true", "HALO_NET_BROWSER_SORT_DESCENDING",
		_environment_value, _platform_all,
		"The server browsers sort from the most (players, ping) or the end of\n"
		"the alphabet down; false, the other way. The browsers write it." },
	{ "friends.share_status", _config_boolean, "true", "HALO_FRIENDS_SHARE_STATUS", _environment_value, _platform_all,
		"Show your friends that you are online, and where (the menus, a party,\n"
		"a game), and let them join you (Multiplayer > FRIENDS). Only your\n"
		"friends can read it. False appears offline: nothing is published, and\n"
		"you still see your friends." },
	{ "network.host_public", _config_boolean, "true", "HALO_NET_HOST_PUBLIC", _environment_value, _platform_all,
		"Whether a new game of Create Game > Internet starts as PUBLIC (listed\n"
		"in everyone's server browser: anyone can see and join it) or, false,\n"
		"PRIVATE (only players with its invite link can join). Server Setup's\n"
		"LISTING changes it for each game." },
	{ "network.game_mode", _config_string, "\"openh1\"", "HALO_NET_GAME_MODE", _environment_value, _platform_all,
		"Hosting: \"openh1\", a GOAT H1 game at the rate network.sim_rate picks,\n"
		"which OpenCE players may join too at 30 (network.allow_opence), or\n"
		"\"legacy\", OpenCE's netcode at 30 ticks a second for everyone. Read as\n"
		"the game is hosted (\"standard\" is \"openh1\" too)." },
	{ "network.sim_rate", _config_integer, "120", "HALO_NET_SIM_RATE", _environment_value, _platform_all,
		"Hosting a GOAT H1 game: its tick rate, 30, 60 or 120 (game.sim_rate's\n"
		"steps), which every machine of it takes as the game starts. A Legacy game\n"
		"plays at 30." },
	{ "network.client_budget", _config_integer, "256", "HALO_NET_CLIENT_BUDGET", _environment_value, _platform_all,
		"Hosting: the most KB a second the game's datagrams send each client\n"
		"before what that client cannot react to (players and moving objects\n"
		"far from its players and out of their sight) goes to it less often, at\n"
		"most four times less (under a second apart). What is near its players\n"
		"or in their sight is never held back. 0: no budget." },
	{ "network.allow_opence", _config_boolean, "false", "HALO_NET_ALLOW_OPENCE", _environment_value, _platform_all,
		"Hosting a GOAT H1 game: true lets OpenCE players join it too. They play\n"
		"at 30 ticks a second, as on their own machine, and GOAT H1 players at\n"
		"network.sim_rate. False: GOAT H1 players only (a Legacy game,\n"
		"network.game_mode, is the one to play with OpenCE players). Read with\n"
		"network.game_mode." },
	{ "network.opence_welcome", _config_boolean, "true", "HALO_NET_OPENCE_WELCOME", _environment_value,
		_platform_all,
		"Hosting: tell each OpenCE player, a few seconds after they load into a\n"
		"game, that this server runs GOAT H1 and where to get it (two lines of\n"
		"the text chat, once a player). GOAT H1 players do not see them." },
	{ "network.voice_lobby", _config_boolean, "true", "HALO_NET_VOICE_LOBBY", _environment_value, _platform_all,
		"Hosting: voice chat in the lobby, before and after a game, where every\n"
		"player hears every other." },
	{ "network.voice_mode", _config_string, "\"team_global_enemy_proximity\"", "HALO_NET_VOICE_MODE",
		_environment_value, _platform_all,
		"Hosting: voice chat in a game: \"off\"; \"team_proximity\" (teammates\n"
		"near); \"team_enemy_proximity\" (anyone near); \"team_global\" (all\n"
		"teammates); or \"team_global_enemy_proximity\" (all teammates, and\n"
		"enemies near). A game without teams has only enemies; co-op only\n"
		"teammates." },
	{ "network.voice_kbps", _config_integer, "24", "HALO_NET_VOICE_KBPS", _environment_value, _platform_all,
		"Hosting: the voices' quality, in the lobby and in a game, in kilobits a\n"
		"second (8 to 64)." },
	{ "network.voice_proximity", _config_real, "15.0", "HALO_NET_VOICE_PROXIMITY", _environment_value,
		_platform_all,
		"Hosting: how near (world units: 1 is about 3 meters) a player must be\n"
		"to be heard by proximity voice chat (5 to 100)." },
	{ "network.text_chat", _config_string, "\"on\"", "HALO_NET_TEXT_CHAT", _environment_value, _platform_all,
		"Hosting: the text chat: \"on\" (links in lines are refused), \"links\"\n"
		"(links allowed) or \"off\", in either case; listed in the server\n"
		"browser or not." },
	{ "network.lobby_text_chat", _config_boolean, "true", "HALO_NET_LOBBY_TEXT_CHAT", _environment_value,
		_platform_all,
		"Hosting: the text chat in the lobby, before and after a game, where every\n"
		"player reads every other (OpenH1's players: OpenCE's lobby has none); its\n"
		"links as network.text_chat says (Host Controls' LOBBY TEXT CHAT)." },
	{ "network.chat_channels", _config_string, "\"all\"", "HALO_NET_CHAT_CHANNELS", _environment_value,
		_platform_all,
		"The text chat's channel each local player chose last, which T\n"
		"(controls.chat) and a controller's D-pad Up open the chat on: a word\n"
		"for each player in turn, separated by commas, \"all\", \"team\" or\n"
		"\"vehicle\" (as \"team,all\"). A team's opens to all in a game without\n"
		"teams, a vehicle's to the team (or all) on foot. The chat writes it." },
	{ "network.pings", _config_boolean, "true", "HALO_NET_PINGS", _environment_value, _platform_all,
		"Hosting: let the players ping (controls.ping, a controller's D-pad\n"
		"Right): what they aim at marked for their allies with a nav point and\n"
		"its distance, in co-op, in games with teams and in Glassed (for its\n"
		"squads) (GOAT H1 games only)." },
	{ "network.host_playlist", _config_string, "\"\"", "HALO_NET_HOST_PLAYLIST", _environment_value, _platform_all,
		"Hosting: the games played one after another when you host, each after\n"
		"the last one's scores (Host Controls' PLAYLIST): map[:gametype\n"
		"[+rule=value...]], separated by commas, as server.rotation has them.\n"
		"Empty: you pick each game." },
	{ "network.votekick", _config_boolean, "true", "HALO_NET_VOTEKICK", _environment_value, _platform_all,
		"Hosting: let the players vote to kick a player (the scoreboard's\n"
		"right-click, or the console's votekick; F1 or the D-pad's left votes\n"
		"yes, F2 or its right no). The yes votes needed are\n"
		"network.votekick_threshold's, counted once per address, and more yes\n"
		"than no." },
	{ "network.votekick_threshold", _config_string, "\"dynamic\"", "HALO_NET_VOTEKICK_THRESHOLD", _environment_value,
		_platform_all,
		"Hosting: the yes votes a vote (to kick, to end the game) needs, of the\n"
		"players who may vote: \"dynamic\", scaled with the players (more than\n"
		"half up to 8, 40% up to 32, 30% beyond); \"static\",\n"
		"network.votekick_percent of them. At least 2 either way." },
	{ "network.votekick_percent", _config_integer, "50", "HALO_NET_VOTEKICK_PERCENT", _environment_value,
		_platform_all,
		"Hosting: with network.votekick_threshold \"static\", the percentage of\n"
		"the players who may vote whose yes passes a vote (1 to 100, rounded\n"
		"up; a kick's never more than those who can vote)." },
	{ "network.vote_end_game", _config_boolean, "true", "HALO_NET_VOTE_END_GAME", _environment_value, _platform_all,
		"Hosting: let the players vote to end the game (\"!endgame\" in the chat;\n"
		"F1 votes yes, F2 no), counted as a vote to kick. The game ends with its\n"
		"scores, as sv_end_game ends it." },
	{ "network.votekick_minutes", _config_integer, "5", "HALO_NET_VOTEKICK_MINUTES", _environment_value,
		_platform_all,
		"Hosting: the minutes a player must have played on this server to start\n"
		"a vote to kick (0 to 60); to vote, 2 minutes or this, the less." },
	{ "network.votekick_ban_minutes", _config_integer, "30", "HALO_NET_VOTEKICK_BAN_MINUTES", _environment_value,
		_platform_all,
		"Hosting: the minutes a player kicked by a vote cannot join again (1 to\n"
		"1440)." },
	{ "network.map_share", _config_boolean, "true", "HALO_NET_MAP_SHARE", _environment_value, _platform_all,
		"Hosting: send a player who joins without the game's Custom Edition map\n"
		"the map (from custom_maps), and the resource maps it needs that the\n"
		"player lacks (bitmaps.map, sounds.map, loc.map). The game's other\n"
		"players help (network.map_seed)." },
	{ "network.map_share_upload", _config_integer, "1024", "HALO_NET_MAP_SHARE_UPLOAD", _environment_value,
		_platform_all,
		"Hosting: the most kilobytes a second the host sends of maps (16 to\n"
		"256000: 250 MB/s), so that the game's own traffic keeps the rest of\n"
		"the upload." },
	{ "network.map_seed", _config_boolean, "true", "HALO_NET_MAP_SEED", _environment_value, _platform_all,
		"Playing in another's game: help send its map to players who join\n"
		"without it, as a torrent's peers do (the pieces this machine has, at\n"
		"most network.map_seed_upload)." },
	{ "network.map_seed_upload", _config_integer, "256", "HALO_NET_MAP_SEED_UPLOAD", _environment_value,
		_platform_all,
		"Playing in another's game: the most kilobytes a second this machine\n"
		"sends of maps to other players (16 to 10240: 10 MB/s)." },
	{ "network.map_download", _config_boolean, "true", "HALO_NET_MAP_DOWNLOAD", _environment_value, _platform_all,
		"Joining a game on a Custom Edition map this machine does not have:\n"
		"download it (and the resource maps it needs) from the game's players\n"
		"into custom_maps, if its host shares it (network.map_share); false\n"
		"leaves the game, saying which map is missing." },
	{ "network.coop_join", _config_string, "\"friends\"", "HALO_NET_COOP_JOIN", _environment_value, _platform_all,
		"Who can join an online co-op game this machine hosts (Co-op > HOST's\n"
		"WHO CAN JOIN writes its choice here): \"friends\" (friends see it in\n"
		"their co-op list and join it; strangers do not), \"anyone\" (listed\n"
		"in everyone's co-op list and server browser too) or \"invite\" (only\n"
		"those with its invite link). Server Setup's LISTING in co-op writes\n"
		"\"anyone\" (PUBLIC) or \"friends\" (PRIVATE)." },
	{ "network.coop_team_wipe", _config_string, "\"respawn\"", "HALO_NET_COOP_TEAM_WIPE", _environment_value,
		_platform_all,
		"When every co-op player dies: \"respawn\" puts them back at the\n"
		"checkpoint without a revert (OpenH1's way, the default); \"revert\"\n"
		"reverts the checkpoint; \"auto\" (OpenCE's default) reverts in a PRIVATE\n"
		"game and only respawns in a PUBLIC game. A password does not make a\n"
		"PUBLIC game private. Reverting requires a saved checkpoint with the current\n"
		"players and machines; otherwise they respawn without a world reset.\n"
		"TEAM WIPE in Server Setup > Co-op Options writes its choice here." },
	{ "network.coop_friendly_fire", _config_string, "\"on\"", "HALO_NET_COOP_FRIENDLY_FIRE", _environment_value,
		_platform_all,
		"Whether the players of an online co-op game hurt each other: \"off\",\n"
		"\"on\", \"shields_only\" or \"explosives_only\" (FRIENDLY FIRE in\n"
		"co-op's Server Setup > Co-op Options writes its choice here). Their AI\n"
		"allies they hurt as network.coop_ally_friendly_fire says." },
	{ "network.coop_ally_friendly_fire", _config_boolean, "true", "HALO_NET_COOP_ALLY_FRIENDLY_FIRE",
		_environment_value, _platform_all,
		"Whether the players of an online co-op game hurt their AI allies (the\n"
		"Marines, Captain Keyes, the Sentinels while they are allies), as in the\n"
		"campaign; false, the players' weapons, grenades and vehicles do them\n"
		"no harm. ALLY FRIENDLY FIRE in co-op's Server Setup > Co-op Options\n"
		"writes its choice here." },
	{ "network.coop_own_friendly_fire", _config_boolean, "true", "HALO_NET_COOP_OWN_FRIENDLY_FIRE",
		_environment_value, _platform_all,
		"Whether this machine's players hurt, and are hurt by, the other players\n"
		"of an online co-op game: two players hurt each other only if both have\n"
		"it true. FRIENDLY FIRE in that game's pause menu writes its choice\n"
		"here. A player away from the controls for over 70 seconds is hurt by\n"
		"every player, whatever either chose." },
	{ "network.coop_player_collisions", _config_boolean, "true", "HALO_NET_COOP_PLAYER_COLLISIONS", _environment_value,
		_platform_all,
		"Whether the players of an online co-op game bump into each other;\n"
		"false, they walk through each other (the AI's characters they still\n"
		"bump into). PLAYER COLLISIONS in co-op's Server Setup > Co-op Options\n"
		"writes its choice here." },
	{ "network.vehicle_riding", _config_boolean, "false", "HALO_NET_VEHICLE_RIDING", _environment_value, _platform_all,
		"Host: the base setting: players standing on a moving vehicle are\n"
		"carried by it (co-op's options in Server Setup set it). In\n"
		"multiplayer each gametype's VEHICLE RIDING rule overrides it (a\n"
		"gametype without the rule is off), and a dedicated server's co-op\n"
		"entry may with +riding. A map's own choice still wins. Changes count\n"
		"from the next map." },
	{ "network.coop_enemies_mode", _config_string, "\"per_player\"", "HALO_NET_COOP_ENEMIES_MODE", _environment_value,
		_platform_all,
		"Online co-op's extra enemies: \"none\", \"per_player\" (each squad of\n"
		"enemies grows by coop_enemies for each player past the first) or\n"
		"\"multiplier\" (each is coop_enemies_multiplier times as large, for any\n"
		"number of players). EXTRA ENEMIES in co-op's Server Setup > Co-op\n"
		"Options writes its choice here." },
	{ "network.coop_pickups", _config_string, "\"none\"", "HALO_NET_COOP_PICKUPS", _environment_value, _platform_all,
		"Extra campaign weapons, grenades, health kits, overshields and camouflage.\n"
		"Modes: \"none\", \"per_player\" (coop_enemies percent per extra player),\n"
		"or \"multiplier\" (coop_enemies_multiplier times as many), up to 8 times\n"
		"the original pickups. Only safe nearby places receive copies." },
	{ "network.coop_vehicles", _config_string, "\"none\"", "HALO_NET_COOP_VEHICLES", _environment_value, _platform_all,
		"Extra campaign vehicles: \"none\", \"per_player\" or \"multiplier\".\n"
		"After a player clears its unloaded starting place by both bounding\n"
		"radii plus 15 percent, make one more there, up to\n"
		"floor((players - 1) * coop_enemies * 2 / 300) extras, or floor((coop_enemies_multiplier - 1) * 2 / 3) in static mode.\n"
		"The host alone creates them, and waits while the starting place is blocked." },
	{ "network.coop_enemies", _config_integer, "50", "HALO_NET_COOP_ENEMIES", _environment_value, _platform_all,
		"Online co-op's extra enemies per player, a percentage: for each player\n"
		"past the first, each squad of enemies a level places gets this much of\n"
		"itself more (100: as many again; 25 to 200). PER PLAYER in co-op's\n"
		"Server Setup > Co-op Options writes its choice here." },
	{ "network.coop_enemies_multiplier", _config_integer, "2", "HALO_NET_COOP_ENEMIES_MULTIPLIER", _environment_value,
		_platform_all,
		"Online co-op's shared static multiplier (2 to 32). Pickups are capped\n"
		"at 8 times their original count; extra vehicle growth uses two thirds\n"
		"of (multiplier - 1), rounded down. MULTIPLIER in\n"
		"co-op's Server Setup > Co-op Options writes its choice here." },
	{ "network.brokers_file", _config_string, "\"brokers.txt\"",
		"HALO_NET_BROKERS_FILE", _environment_value, _platform_all,
		"The file of the public MQTT brokers through which the machines of an\n"
		"invite find each other (its messages are encrypted), beside this file\n"
		"(else the game's own, share/openh1/brokers.txt in the Linux release)\n"
		"unless a full path: one host:port on each line, up to 4. Updates\n"
		"replace brokers.txt: keep a list of your own under another name." },
	{ "network.public_address", _config_string, "\"\"", "HALO_NET_PUBLIC_ADDRESS", _environment_value,
		_platform_desktop,
		"Hosting: the internet address joiners reach this machine at, as\n"
		"host[:port] (the port: the one forwarded to network.tunnel_port), for a\n"
		"server behind a NAT with one forwarded port; offered first, its name\n"
		"looked up again every 5 minutes. Empty: what STUN and UPnP find." },
	{ "network.front", _config_string, "\"\"", "HALO_NET_FRONT", _environment_value, _platform_desktop,
		"Hosting behind a NAT no one can connect through: a front, host[:port]\n"
		"(2302 if none) of a relay (halo --relay with server.front_ports),\n"
		"that gives this machine a public port joiners reach it at, OpenCE's\n"
		"too. It registers with the publisher key (halo --keygen), whose public\n"
		"key the front's operator allows. Empty: none." },
	{ "network.listings", _config_string, "\"both\"", "HALO_NET_LISTINGS", _environment_value, _platform_all,
		"What the server browser lists: \"both\" (dedicated servers from the\n"
		"master servers first, then the games players host, from the brokers),\n"
		"\"masters\" (the master servers' alone) or \"brokers\" (the brokers'\n"
		"alone)." },
	{ "network.use_relays", _config_boolean, "true", "HALO_NET_USE_RELAYS", _environment_value, _platform_all,
		"When another machine is not reached directly in a few seconds (both\n"
		"networks' NATs too strict), reach it through a relay: one of\n"
		"network.relays_file's, or one the game's dedicated server offers. A\n"
		"relay sees both machines' addresses, never what they send. False:\n"
		"direct connections only." },
	{ "network.relays_file", _config_string, "\"relays.txt\"", "HALO_NET_RELAYS_FILE", _environment_value,
		_platform_all,
		"The relays this machine offers when a direct connection fails\n"
		"(dedicated servers, or halo --relay), host[:port] on each line, in a\n"
		"file beside config.toml (else beside the game). None by default." },
	{ "network.masters_file", _config_string, "\"masters.txt\"", "HALO_NET_MASTERS_FILE", _environment_value,
		_platform_all,
		"The file of the master servers the server browser asks for dedicated\n"
		"servers, beside this file unless a full path: an https:// URL and its\n"
		"key (ed25519:<hex>) on each line, up to 4. None named (no file, or\n"
		"comments alone): the official master, built in." },
	{ "network.link_share", _config_string, "\"when_needed\"", "HALO_NET_LINK_SHARE", _environment_value,
		_platform_all,
		"When the game shows a server the Discord account linked to it\n"
		"(Settings > Online > Discord Account): \"when_needed\" (a server\n"
		"that asks, to let you in from a VPN), \"always\" or \"never\"." },
	{ "network.stun_servers", _config_string, "\"stun.l.google.com:19302,stun.cloudflare.com:3478\"",
		"HALO_NET_STUN", _environment_value, _platform_all,
		"Public STUN servers that tell this machine its internet address;\n"
		"comma-separated host:port." },
	{ "discord.application_id", _config_string, "\"1561963518344036434\"", "HALO_DISCORD_APPLICATION",
		_environment_value, _platform_desktop,
		"The Discord application your status, invites and asks to join go\n"
		"through while the Discord desktop client runs (its name is what Discord\n"
		"shows you playing): GOAT H1's; empty for none." },
	{ "discord.rich_presence", _config_boolean, "true", "HALO_DISCORD_RICH_PRESENCE", _environment_value,
		_platform_desktop,
		"Show what you are doing in Discord: in the menus, in a party, the game\n"
		"you host or play. false: nothing is shown, and no one joins you through\n"
		"Discord." },
	{ "discord.allow_join_requests", _config_boolean, "true", "HALO_DISCORD_ALLOW_JOIN_REQUESTS",
		_environment_value, _platform_desktop,
		"Let Discord friends ask to join your party or game (the game asks you:\n"
		"J lets them in, Esc does not), and invite them with Discord's Invite to\n"
		"Join. false: no Join buttons; send your invite link instead." },

	{ "update.auto", _config_boolean, "true", "HALO_UPDATE_AUTO", _environment_value, _platform_all,
		"Look for a new version when the game starts, and offer to update to it;\n"
		"false never looks (the game's \"Do not ask again\" writes false here)." },
	/* (a dedicated server's: halo --server, port/linux/src/server_mode.c;
	written into the file only by one) */
	{ "server.enabled", _config_boolean, "false", "HALO_SERVER", _environment_set_is_true, _platform_server,
		"Run as a dedicated server (as halo --server does): host games with no\n"
		"window, sound or player of its own, one after another from\n"
		"server.rotation (docs/dedicated_server.md)." },
	{ "server.name", _config_string, "\"GOAT H1 Server\"", "HALO_SERVER_NAME", _environment_value, _platform_server,
		"The game's name in the lobby and the server browser: 15 characters of\n"
		"printable ASCII." },
	{ "server.max_players", _config_integer, "16", "HALO_SERVER_MAX_PLAYERS", _environment_value, _platform_server,
		"The most players (2 to 127)." },
	{ "server.min_players", _config_integer, "1", "HALO_SERVER_MIN_PLAYERS", _environment_value, _platform_server,
		"Players in the lobby before it counts down to a game (1 to 16)." },
	{ "server.password", _config_string, "\"\"", "HALO_SERVER_PASSWORD", _environment_value, _platform_server,
		"The password the server browser asks for (the invite link still joins);\n"
		"empty for none. Never logged." },
	{ "server.public", _config_boolean, "true", "HALO_SERVER_PUBLIC", _environment_value, _platform_server,
		"List the server in everyone's server browser (on the master servers,\n"
		"with network.online); false: joined by its invite link and on the LAN." },
	{ "server.rotation", _config_string, "\"bloodgulch:ctf, sidewinder:team_slayer, prisoner:slayer\"",
		"HALO_SERVER_ROTATION", _environment_value, _platform_server,
		"The games played one after another: map[:gametype[+rule=value...]],\n"
		"separated by commas, 64 at most. A map is a multiplayer map's name\n"
		"(bloodgulch), custom_maps\\<name> or a level's path; a gametype a\n"
		"built-in's name (slayer, team_slayer, ctf...), an OpenCE gametype's\n"
		"(swat...), a gametypes/<name>.toml or file=<saved gametype>." },
	{ "server.rotation_fallback", _config_boolean, "false", "HALO_SERVER_ROTATION_FALLBACK", _environment_value,
		_platform_server,
		"With no playable rotation entry, play bloodgulch:slayer rather than\n"
		"stop (exit code 3)." },
	{ "server.lobby_seconds", _config_integer, "15", "HALO_SERVER_LOBBY_SECONDS", _environment_value,
		_platform_server,
		"Seconds the lobby counts down once min_players are in (0 to 300; 0\n"
		"starts at once)." },
	{ "server.postgame_seconds", _config_integer, "12", "HALO_SERVER_POSTGAME_SECONDS", _environment_value,
		_platform_server,
		"Seconds the scores show after a game (0 to 300)." },
	{ "server.empty_seconds", _config_integer, "30", "HALO_SERVER_EMPTY_SECONDS", _environment_value,
		_platform_server,
		"Seconds a game nobody is in goes on before it ends (0: never). A game\n"
		"whose last player leaves ends at once, as the game ends it." },
	{ "server.idle_minutes", _config_integer, "0", "HALO_SERVER_IDLE_MINUTES", _environment_value, _platform_server,
		"Minutes a game goes on with no score before it ends (0: never)." },
	{ "server.team_start", _config_string, "\"one\"", "HALO_SERVER_TEAM_START", _environment_value, _platform_server,
		"A team game: \"one\" starts with one team's players (the next joiners\n"
		"balance), \"both\" waits for a player on each team, \"skip\" skips team\n"
		"games while one player waits." },
	{ "server.team_switch", _config_boolean, "true", "HALO_SERVER_TEAM_SWITCH", _environment_value,
		_platform_server,
		"A player in a team game may say \"!switch\" (or \"!team\") in the chat to\n"
		"change teams: not in Infection, and with the gametype's auto team\n"
		"balance only to the smaller team." },
	{ "server.team_switch_cooldown_seconds", _config_integer, "30", "HALO_SERVER_TEAM_SWITCH_COOLDOWN_SECONDS",
		_environment_value, _platform_server,
		"Seconds a player waits after a !switch before another (0 to 3600)." },
	{ "server.motd", _config_string, "\"\"", "HALO_SERVER_MOTD", _environment_value, _platform_server,
		"A notice each machine is shown as it joins (127 characters); empty for\n"
		"none." },
	{ "server.admins", _config_string, "\"\"", "HALO_SERVER_ADMINS", _environment_value, _platform_server,
		"The players who get Host Controls in the game (beside admins.txt's):\n"
		"their admin keys (64 hex digits) or key ids (16), separated by commas.\n"
		"sv_admin lists the players' key ids. Empty for none." },
	{ "server.game_mode", _config_string, "\"openh1_120\"", "HALO_SERVER_GAME_MODE", _environment_value,
		_platform_server,
		"The games hosted: \"openh1_120\" or \"openh1_60\" (or \"openh1_30\"), a\n"
		"GOAT H1 game at that tick rate, which OpenCE players join too at 30 when\n"
		"network.allow_opence is true; or \"legacy\", OpenCE's netcode at 30 ticks\n"
		"a second for everyone. A change waits for the server to be empty in its\n"
		"lobby (players in it keep the kind they joined)." },
	{ "server.frame_rate", _config_integer, "60", "HALO_SERVER_FRAME_RATE", _environment_value, _platform_server,
		"Frames a second (30 to 120): how often the server reads what its\n"
		"clients send, sends its own and runs what is due of the game's ticks\n"
		"(and a GOAT H1 game's sub-steps). An GOAT H1 game's frames are at least\n"
		"its tick rate. A server with no other machine runs 10." },
	{ "server.console", _config_boolean, "true", "HALO_SERVER_CONSOLE", _environment_value, _platform_server,
		"Take commands from the standard input." },
	{ "server.console_exit_on_eof", _config_boolean, "false", "HALO_SERVER_CONSOLE_EXIT_ON_EOF", _environment_value,
		_platform_server,
		"Stop when the standard input ends; false goes on (a panel may close\n"
		"it)." },
	{ "server.init_file", _config_string, "\"init.txt\"", "HALO_SERVER_INIT_FILE", _environment_value,
		_platform_server,
		"Commands run once at the start, one a line: in the data folder unless a\n"
		"full path; empty for none." },
	{ "server.web_port", _config_integer, "8080", "HALO_SERVER_WEB_PORT", _environment_value, _platform_server,
		"The TCP port of the web page, its API and the remote console (RCON);\n"
		"0 for none." },
	{ "server.web_bind", _config_string, "\"127.0.0.1\"", "HALO_SERVER_WEB_BIND", _environment_value,
		_platform_server,
		"The address the web port listens on. Any but 127.0.0.1 needs\n"
		"web_password (behind a reverse proxy with TLS)." },
	{ "server.web_password", _config_string, "\"\"", "HALO_SERVER_WEB_PASSWORD", _environment_value,
		_platform_server,
		"The web page's admin password (8 characters or more). Empty: one is\n"
		"made at the first start, printed once and written here." },
	{ "server.web_owner_password", _config_string, "\"\"", "HALO_SERVER_WEB_OWNER_PASSWORD", _environment_value,
		_platform_server,
		"A password with the owner role (quit, sv_restart, sv_stop, the owner's\n"
		"settings, the game's console), for a supervisor on this machine: it\n"
		"signs in from 127.0.0.0/8 alone. 8 characters or more; empty for none." },
	{ "server.web_moderator_password", _config_string, "\"\"", "HALO_SERVER_WEB_MODERATOR_PASSWORD",
		_environment_value, _platform_server,
		"A second password, with the moderator role (kick, mute, say, the next\n"
		"map, bans of a day at most); empty for none." },
	{ "server.web_viewer_password", _config_string, "\"\"", "HALO_SERVER_WEB_VIEWER_PASSWORD", _environment_value,
		_platform_server,
		"A password with the viewer role (the status, the players, the log: no\n"
		"changes); empty for none." },
	{ "server.web_ui", _config_boolean, "true", "HALO_SERVER_WEB_UI", _environment_value, _platform_server,
		"Serve the admin page on the web port; false: its API and RCON only." },
	{ "server.web_trusted_proxy", _config_string, "\"\"", "HALO_SERVER_WEB_TRUSTED_PROXY", _environment_value,
		_platform_server,
		"The address of a reverse proxy in front of the web port, whose\n"
		"X-Forwarded-For (its last entry, the proxy's), -Host and -Proto are\n"
		"believed; empty for none." },
	{ "server.metrics", _config_boolean, "true", "HALO_SERVER_METRICS", _environment_value, _platform_server,
		"Serve /metrics (Prometheus) on the web port without a password." },
	{ "server.log_format", _config_string, "\"text\"", "HALO_SERVER_LOG_FORMAT", _environment_value,
		_platform_server,
		"The standard output's lines: \"text\" or \"json\"." },
	{ "server.log_addresses", _config_boolean, "false", "HALO_SERVER_LOG_ADDRESSES", _environment_value,
		_platform_server,
		"Players' internet addresses and hardware ids in the log, the events and\n"
		"the API for every role (the owner's console has them always)." },
	{ "server.log_debug_echo", _config_boolean, "false", "HALO_SERVER_LOG_DEBUG_ECHO", _environment_value,
		_platform_server,
		"Also write debug.txt's lines to the standard error." },
	{ "server.status_file", _config_string, "\"\"", "HALO_SERVER_STATUS_FILE", _environment_value,
		_platform_server,
		"A file the status (as /api/status) is written to every 2 seconds, for a\n"
		"panel without HTTP; empty for none." },
	{ "server.auto_update", _config_string, "\"install\"", "HALO_SERVER_AUTO_UPDATE", _environment_value,
		_platform_server,
		"\"install\" installs a newer release at once, on a thread of its own,\n"
		"and stops (exit code 5) to be started again: once the server has been\n"
		"empty for 10 minutes, or, for a new network version, once the game\n"
		"being played is over (server.update_game_minutes at most). \"check\"\n"
		"logs a newer release; \"off\" looks for none. A server whose files it\n"
		"may not write (a container's image) is \"check\"." },
	{ "server.update_check_minutes", _config_integer, "30", "HALO_SERVER_UPDATE_CHECK_MINUTES", _environment_value,
		_platform_server,
		"Minutes between looks for a newer release, with server.auto_update\n"
		"(5 to 1440; a tenth either way at random)." },
	{ "server.update_game_minutes", _config_integer, "30", "HALO_SERVER_UPDATE_GAME_MINUTES", _environment_value,
		_platform_server,
		"A new network version installed: the minutes a game may go on before\n"
		"it is ended (its scores and postgame shown) and the server restarts\n"
		"(0: it waits for the game's end)." },
	{ "server.upnp", _config_boolean, "false", "HALO_SERVER_UPNP", _environment_value, _platform_server,
		"Ask the router (UPnP) to forward the tunnel's port (network.allow_upnp,\n"
		"for a server at home)." },
	{ "server.coop_difficulty", _config_string, "\"normal\"", "HALO_SERVER_COOP_DIFFICULTY", _environment_value,
		_platform_server,
		"Co-op rotation entries' (<level>:coop) difficulty: \"easy\", \"normal\",\n"
		"\"hard\" or \"impossible\"." },
	{ "server.list_on_brokers", _config_boolean, "false", "HALO_SERVER_LIST_ON_BROKERS", _environment_value,
		_platform_server,
		"Also list the server among the games players host (through the\n"
		"signalling brokers), for server browsers with no master server." },
	{ "server.master_publish", _config_boolean, "true", "HALO_SERVER_MASTER_PUBLISH", _environment_value,
		_platform_server,
		"Publish a public server to the official master servers, signed with\n"
		"the publisher key (publisher_key_file)." },
	{ "server.relay", _config_string, "\"game\"", "HALO_SERVER_RELAY", _environment_value, _platform_server,
		"Relay for players who cannot reach each other directly: \"game\", the\n"
		"players of this server's own game (map sharing; it tells them so);\n"
		"\"any\", any two machines (a relay players name in relays.txt);\n"
		"\"off\". The server sees their addresses, never what they send." },
	{ "server.relay_pairs", _config_integer, "64", "HALO_SERVER_RELAY_PAIRS", _environment_value, _platform_server,
		"Relaying: the most pairs of machines at once (1 to 256), 8 for each\n"
		"address (halo --relay's too)." },
	{ "server.relay_upload", _config_integer, "8192", "HALO_SERVER_RELAY_UPLOAD", _environment_value,
		_platform_server,
		"Relaying: the most kilobytes a second sent on in all (16 to\n"
		"1000000); 256 for each pair, 1024 for each address (halo --relay's\n"
		"too)." },
	{ "server.relays_file", _config_string, "\"relays.txt\"", "HALO_SERVER_RELAYS_FILE", _environment_value,
		_platform_server,
		"The relays this server offers players who cannot reach it directly\n"
		"(a server at home), and tells its game's players of: host[:port]\n"
		"on each line. None by default." },
	{ "server.front_ports", _config_string, "\"\"", "HALO_SERVER_FRONT_PORTS", _environment_value,
		_platform_server,
		"halo --relay as a front: the UDP ports (first-last, 64 at most) it\n"
		"gives servers that register with it (network.front), one each. Empty:\n"
		"no front." },
	{ "server.front_operators_file", _config_string, "\"front_operators.txt\"",
		"HALO_SERVER_FRONT_OPERATORS_FILE", _environment_value, _platform_server,
		"halo --relay as a front: the publisher keys it gives ports to\n"
		"(ed25519:<hex>, as halo --keygen prints, one a line), beside this file\n"
		"unless a full path; read again every minute." },
	{ "server.masters_file", _config_string, "\"masters.txt\"", "HALO_SERVER_MASTERS_FILE", _environment_value,
		_platform_server,
		"The master servers published to, beside this file unless a full path:\n"
		"an https:// URL and its key (ed25519:<hex>) on each line. None named:\n"
		"the official master, built in." },
	{ "server.publisher_key_file", _config_string, "\"publisher.key\"", "HALO_SERVER_PUBLISHER_KEY_FILE",
		_environment_value, _platform_server,
		"The operator's Ed25519 key for the master servers (halo --server\n"
		"--keygen makes it), beside this file unless a full path.\n"
		"HALO_SERVER_PUBLISHER_KEY holds the key itself for containers." },
	{ "server.instance", _config_string, "\"\"", "HALO_SERVER_INSTANCE", _environment_value, _platform_server,
		"A short name telling this server from the operator's others on the\n"
		"master servers (letters, digits, - and _); empty: from server.name." },
	{ "server.region", _config_string, "\"\"", "HALO_SERVER_REGION", _environment_value, _platform_server,
		"A region shown in the server browser (eu, na-east...): 16 characters;\n"
		"empty for none." },
	{ "server.chat_filter", _config_string, "\"off\"", "HALO_SERVER_CHAT_FILTER", _environment_value, _platform_server,
		"The words the server keeps out of its chat and its players' names\n"
		"(streamer mode's list, by chat_filter_slurs, _swearing and _insults):\n"
		"\"off\"; \"censor\", a line's words shown as stars; \"block\", a line\n"
		"with them refused (its sender is told why) and a player whose name has\n"
		"them refused at the door. Links are network.text_chat's." },
	{ "server.chat_filter_slurs", _config_string, "\"mild\"", "HALO_SERVER_CHAT_FILTER_SLURS", _environment_value,
		_platform_server,
		"With server.chat_filter, the slurs (race, sexuality, gender, disability)\n"
		"kept out: \"off\", \"severe\" (the worst), \"strong\" or \"mild\" (all)." },
	{ "server.chat_filter_swearing", _config_string, "\"off\"", "HALO_SERVER_CHAT_FILTER_SWEARING",
		_environment_value, _platform_server,
		"With server.chat_filter, the swearing and sexual words kept out: \"off\",\n"
		"\"severe\", \"strong\" or \"mild\" (all)." },
	{ "server.chat_filter_insults", _config_string, "\"off\"", "HALO_SERVER_CHAT_FILTER_INSULTS",
		_environment_value, _platform_server,
		"With server.chat_filter, the insults that are not slurs kept out: \"off\",\n"
		"\"severe\", \"strong\" or \"mild\" (all)." },
	{ "server.master_publish_address", _config_boolean, "false", "HALO_SERVER_MASTER_PUBLISH_ADDRESS",
		_environment_value, _platform_server,
		"Let the master servers give this server's address to players; false:\n"
		"only their reachability probe uses it." },
	{ "server.vpn_policy", _config_string, "\"link\"", "HALO_SERVER_VPN_POLICY", _environment_value, _platform_server,
		"Machines joining from the address of a VPN, a Tor exit or a datacenter\n"
		"(the master servers' netlist): \"link\", refused unless the player shows\n"
		"a Discord account linked at a master server this server publishes to;\n"
		"\"block\", refused; \"off\", let in." },
	{ "server.vpn_fail", _config_string, "\"open\"", "HALO_SERVER_VPN_FAIL", _environment_value, _platform_server,
		"Until a netlist is held: \"open\" lets every machine in, \"closed\"\n"
		"refuses those from the internet as server.vpn_policy \"block\" would." },
	{ "server.vpn_list", _config_string, "\"\"", "HALO_SERVER_VPN_LIST", _environment_value, _platform_server,
		"A netlist file checked besides the master servers' (beside this file\n"
		"unless a full path): for a server that publishes nowhere, or a test.\n"
		"Read at the start and by sv_reload." },
	{ "server.vpn_check_lan", _config_boolean, "false", "HALO_SERVER_VPN_CHECK_LAN", _environment_value,
		_platform_server,
		"Check the LAN's machines' addresses against the netlist too (tests)." },
	{ "server.link_min_age_days", _config_integer, "365", "HALO_SERVER_LINK_MIN_AGE_DAYS", _environment_value,
		_platform_server,
		"A machine joining over a VPN with a linked Discord account is refused\n"
		"when the account is younger than this many days (0: any age)." },
	{ "server.link_one_seat", _config_boolean, "true", "HALO_SERVER_LINK_ONE_SEAT", _environment_value,
		_platform_server,
		"Refuse a second machine of a linked Discord account already in the game." },
	{ "server.max_machines_per_address", _config_integer, "0", "HALO_SERVER_MAX_MACHINES_PER_ADDRESS",
		_environment_value, _platform_server,
		"The most machines that play from one address (an internet play peer's\n"
		"real one); one more is refused (0: no limit). Households, LAN cafes\n"
		"and mobile carriers share one address among many players." },
	{ "server.afk_kick_minutes", _config_integer, "5", "HALO_SERVER_AFK_KICK_MINUTES", _environment_value,
		_platform_server,
		"Minutes a player may stand idle in a game (no move, look or button)\n"
		"before the server kicks them, told a minute before (0: never). The\n"
		"lobby, the postgame, cutscenes and waiting to respawn do not count." },
	{ "server.afk_kick_when_full", _config_boolean, "false", "HALO_SERVER_AFK_KICK_WHEN_FULL", _environment_value,
		_platform_server,
		"Kick idle players only when the server is full, after\n"
		"server.afk_kick_full_minutes (server.afk_kick_minutes is not used)." },
	{ "server.afk_kick_full_minutes", _config_integer, "3", "HALO_SERVER_AFK_KICK_FULL_MINUTES", _environment_value,
		_platform_server,
		"With server.afk_kick_when_full, the minutes a player may stand idle while\n"
		"the server is full (told a minute before)." },
	{ "server.coop_bsp_switch", _config_string, "\"majority\"", "HALO_SERVER_COOP_BSP_SWITCH", _environment_value,
		_platform_server,
		"A co-op game's loading zones: \"majority\", a zone switches the level's\n"
		"part only once more than half of the living players who are not idle\n"
		"stand in zones to the same part (the others are told how many more it\n"
		"needs); \"anyone\", any player's crossing brings everyone. The\n"
		"mission's own switches are never held." },
	{ "server.coop_bsp_switch_cooldown_seconds", _config_integer, "15", "HALO_SERVER_COOP_BSP_SWITCH_COOLDOWN_SECONDS",
		_environment_value, _platform_server,
		"Seconds after a co-op loading zone switched the level's part before\n"
		"another may (0 to 300)." },
	{ "server.vehicle_riding_override_gametype", _config_boolean, "false", "HALO_SERVER_VEHICLE_RIDING_OVERRIDE_GAMETYPE",
		_environment_value, _platform_server,
		"True: on a dedicated server, turns the gametype's riding override\n"
		"off, so multiplayer uses network.vehicle_riding. A map's own choice\n"
		"still wins. Changes count from the next map." },
	{ "server.map_vote", _config_boolean, "false", "HALO_SERVER_MAP_VOTE", _environment_value, _platform_server,
		"As the lobby opens after a game, the players vote for the next among\n"
		"server.map_vote_choices entries of the rotation picked at random (not\n"
		"the one just played); the rotation goes on after the winner." },
	{ "server.map_vote_choices", _config_integer, "4", "HALO_SERVER_MAP_VOTE_CHOICES", _environment_value,
		_platform_server,
		"The entries a map vote offers (2 to 8)." },
	{ "server.map_vote_seconds", _config_integer, "20", "HALO_SERVER_MAP_VOTE_SECONDS", _environment_value,
		_platform_server,
		"How long a map vote runs (5 to 120 seconds); it ends sooner once every\n"
		"player has voted." },
	{ "streamer.enabled", _config_boolean, "false", "HALO_STREAMER_MODE", _environment_value, _platform_all,
		"Hide offensive words in names and text from other players, maps and mods\n"
		"as stars, at the levels below (Settings > Network Setup > Streamer Mode)." },
	{ "streamer.slurs", _config_string, "\"mild\"", "HALO_STREAMER_SLURS", _environment_value, _platform_all,
		"With streamer.enabled, the slurs (race, sexuality, gender, disability)\n"
		"hidden: \"off\", \"severe\", \"strong\" (and severe) or \"mild\" (all)." },
	{ "streamer.swearing", _config_string, "\"strong\"", "HALO_STREAMER_SWEARING", _environment_value, _platform_all,
		"With streamer.enabled, the swearing and sexual words hidden: \"off\",\n"
		"\"severe\", \"strong\" (and severe) or \"mild\" (all)." },
	{ "streamer.insults", _config_string, "\"off\"", "HALO_STREAMER_INSULTS", _environment_value, _platform_all,
		"With streamer.enabled, the insults that are not slurs hidden: \"off\",\n"
		"\"severe\", \"strong\" (and severe) or \"mild\" (all)." },
	{ "ui.search_typo_tolerance", _config_boolean, "false", "HALO_SEARCH_TYPO_TOLERANCE", _environment_value,
		_platform_all,
		"Settings' search also finds a row by a word typed with a slip\n"
		"(SENSITIVTY, VSNYC: a letter wrong, missing, added or two swapped; one\n"
		"in a word of 4 to 7 letters, two in a longer one), after the rows found\n"
		"without one (port/linux/game/menu_search.c)." },
	{ "crash_reports.upload", _config_string, "\"ask\"", "HALO_CRASH_REPORTS", _environment_value, _platform_windows,
		"Send a report of each crash (a minidump and halo.log) to the developers'\n"
		"Sentry project (port/windows/host/host_crash_win.c): \"yes\" sends them, \"no\"\n"
		"never does, \"ask\" asks at the next crash and writes the answer here." },

	{ "debug.join_legacy", _config_boolean, "false", "HALO_DEBUG_JOIN_LEGACY", _environment_value, _platform_all,
		"Join every game as an OpenCE build joins it: a GOAT H1 game that OpenCE\n"
		"players join too (network.allow_opence) at 30 ticks a second, with the\n"
		"Legacy game's join token. The tests' stand-in for an OpenCE machine." },
	{ "debug.training", _config_string, "\"\"", "HALO_TRAINING", _environment_value, _platform_all,
		"\"<chapter>[:<step>]\" starts the VR Tutorial at that chapter (0 to 7)\n"
		"and step of it (0 the first) from the main menu, for tests and\n"
		"captures (port/linux/game/basic_training.c)." },
	{ "debug.network_test", _config_string, "\"\"", "HALO_NETWORK_TEST", _environment_value, _platform_all,
		"Automated system link sessions for testing (port/linux/game/network_test.c):\n"
		"\"host:<map>\" hosts a game on that map, \"local:<map>\" plays a local (split\n"
		"screen) game on it, \"campaign:<level>\" the campaign's level in local\n"
		"split screen co-op (SPLIT-SCREEN CO-OP's), \"join\" joins the first game found,\n"
		"\"browse\" the one with the most players the server browser lists (not\n"
		"co-op, if it can), \"follow\" its party leader's (debug.party), \"log\"\n"
		"logs the game that runs (and runs its cues);\n"
		"empty for none." },
	{ "debug.network_test_start", _config_real, "15.0", "HALO_NETWORK_TEST_START", _environment_value, _platform_all,
		"Seconds after hosting that an automated test game starts." },
	{ "debug.spartan_link_open", _config_boolean, "false", "HALO_SPARTAN_LINK_OPEN", _environment_value, _platform_all,
		"Open every local player's Spartan link as each game starts, without the\n"
		"key (its tests: port/linux/game/spartan_link.c)." },
	{ "debug.spartan_link_feed_rate", _config_integer, "0", "HALO_SPARTAN_LINK_FEED_RATE", _environment_value,
		_platform_all,
		"How often each Spartan link feed is drawn: 0 every frame, as the\n"
		"screen is; else that many times a second, the feeds in turn, one a frame\n"
		"at most, each image turned to its teammate's look between\n"
		"(port/linux/game/spartan_link.c)." },
	{ "debug.score_pictures", _config_boolean, "false", "HALO_SCORE_PICTURES", _environment_value, _platform_all,
		"Campaign scoring's pictures (campaign_score_hud.c): the first pop-ups\n"
		"saved as they show (score_popup_<n>, each logged with its wait) and the\n"
		"level's summary a second\n"
		"after it shows (score_summary, or score_summary_compact), to the\n"
		"screenshot folder, for proofs of them." },
	{ "debug.score_fill", _config_boolean, "false", "HALO_SCORE_FILL", _environment_value, _platform_all,
		"Campaign scoring's screens drawn from made-up numbers, not the game's\n"
		"score (campaign_score_hud.c): the scoreboard, the pop-ups, the Spartan\n"
		"link's scores and events and, 40 seconds in, the level's summary, for\n"
		"pictures of them before a score is kept." },
	{ "debug.spartan_link_log", _config_boolean, "false", "HALO_SPARTAN_LINK_LOG", _environment_value, _platform_all,
		"Log each Spartan link feed's camera as it is drawn (the tick, the local\n"
		"player, the teammate, through their eyes, where it looks from and along,\n"
		"its field of view and the frame's place between the ticks), every\n"
		"player's eye and aim each tick (another machine's feeds compared with\n"
		"them), and the key's refusals, with a screenshot of the next frame." },
	{ "debug.spectate_log", _config_boolean, "false", "HALO_SPECTATE_LOG", _environment_value, _platform_all,
		"Log each local player's camera each tick, with whether it is dead and\n"
		"whom it watches (game.spectate_on_death's tests:\n"
		"port/linux/game/dead_spectate.c)." },
	{ "debug.rt_export", _config_string, "\"\"", "HALO_RT_EXPORT", _environment_value, _platform_all,
		"\"<second> <folder>\": at that second of the cues' clock, the moment written\n"
		"to the folder as a ray-traced truth scene (port/linux/game/rt_export.c); empty none." },
	{ "debug.spectate_shots", _config_string, "\"\"", "HALO_SPECTATE_SHOTS", _environment_value, _platform_all,
		"Ticks (\"<tick>,<tick>...\") whose first frame is saved as\n"
		"debug.screenshot_directory's tick<tick>.bmp; empty none." },
	{ "debug.network_test_kill", _config_real, "0.0", "HALO_NETWORK_TEST_KILL", _environment_value, _platform_all,
		"Every this many seconds an automated test host kills its last player; 0 never." },
	{ "debug.network_test_score", _config_integer, "0", "HALO_NETWORK_TEST_SCORE", _environment_value, _platform_all,
		"The score an automated test host's game type plays to (a short game, to\n"
		"test the next); 0 the game type's own." },
	{ "debug.network_test_shoot", _config_real, "0.0", "HALO_NETWORK_TEST_SHOOT", _environment_value, _platform_all,
		"Every this many seconds each automated test player hits the next with\n"
		"their weapon, within its reach (the host brings far players near the\n"
		"first a second before); 0 never." },
	{ "debug.network_test_vehicle", _config_real, "0.0", "HALO_NETWORK_TEST_VEHICLE", _environment_value, _platform_all,
		"This many seconds into an automated test game the host seats its last\n"
		"player as a vehicle's driver (and out 15 seconds on); 0 never." },
	{ "debug.network_test_deck", _config_boolean, "false", "HALO_NETWORK_TEST_DECK", _environment_set_is_true,
		_platform_all,
		"With debug.network_test_vehicle: a second after the last player takes the\n"
		"wheel, the first player is dropped onto the vehicle's top to ride it, and\n"
		"each frame logs where their view and the vehicle are drawn." },
	{ "debug.network_test_view", _config_boolean, "false", "HALO_NETWORK_TEST_VIEW", _environment_set_is_true,
		_platform_all,
		"With debug.network_test: each frame logs where the first local player's\n"
		"view was drawn and which way it looked, with the clock's tick, the tick's\n"
		"fraction and the newest step's age, to measure how evenly a machine's own\n"
		"view moves and turns from frame to frame." },
	{ "debug.network_test_hijack", _config_string, "\"\"", "HALO_NETWORK_TEST_HIJACK", _environment_value, _platform_all,
		"\"<seconds>[:watch|:client][:empty][:moving][:vehicle=<name>]\", rounds\n"
		"separated by \";\" (eight seconds apart at least): that many seconds into an automated test\n"
		"game the host seats an enemy (a bot, else a split screen's second\n"
		"player, else the campaign's nearest enemy that can drive it) in the\n"
		"Ghost nearest the first player (or the vehicle\n"
		"debug.network_test_vehicle_seat names, or the round's :vehicle=; a campaign\n"
		"level's made first) and holds it still a while (:moving: drives it past the\n"
		"jacker, stood two units ahead, at 4.5 units a second); a second on it stands its own player (a\n"
		"split screen's first) at the driver's entrance, to hijack it, and the\n"
		"other players off to its side, facing it (:client: another machine's\n"
		"player jacks; :watch, a client's own: it watches). The jacker holds the\n"
		"action button as debug.test_input's script says. Each machine saves a\n"
		"frame a tick (hijack<tick>.bmp, a later round's hijack<round>_<tick>.bmp)\n"
		"from 1 second on to 7, and six\n"
		"seconds on logs who drives it and where its riders went\n"
		"(vehicle_hijack.c). Empty never." },
	{ "debug.network_test_vehicle_seat", _config_string, "\"\"", "HALO_NETWORK_TEST_VEHICLE_SEAT", _environment_value,
		_platform_all,
		"\"<vehicle>:<seat>\": debug.network_test_vehicle seats the player in the nearest\n"
		"vehicle whose tag name has <vehicle> in it, in its first free seat whose\n"
		"label has <seat> in it (\"warthog:passenger\", \"warthog:gunner\"); empty the\n"
		"nearest vehicle's driver's seat." },
	{ "debug.network_test_hitch", _config_real, "0.0", "HALO_NETWORK_TEST_HITCH", _environment_value, _platform_all,
		"As debug.network_test_vehicle seats the player, the frame stops for this\n"
		"many seconds, as a stall of the renderer or the VR runtime would; 0 never." },
	{ "debug.network_test_step_cost", _config_real, "0.0", "HALO_NETWORK_TEST_STEP_COST", _environment_value, _platform_all,
		"A network game's client spends this many milliseconds more on each step\n"
		"(sub-step at 60 and 120) it runs, as a slower computer would; 0 none." },
	{ "debug.bsp_switch_test", _config_real, "0.0", "HALO_BSP_SWITCH_TEST", _environment_value, _platform_all,
		"Every this many seconds of a campaign level the game switches to its next\n"
		"structure bsp, as a load zone does, puts the player in it and logs the\n"
		"frames' times about the switch (game/bsp_switch_test.c); 0 never." },
	{ "debug.setting_test", _config_string, "\"\"", "HALO_SETTING_TEST", _environment_value, _platform_all,
		"\"<setting>=<value>@<seconds>\": that many seconds into a level (of its\n"
		"game time), the setting is written as Settings' OK writes it, so that\n"
		"a change in play can be timed (game/bsp_switch_test.c); \"\" never." },
	{ "debug.audio_device_name", _config_string, "\"\"", "HALO_AUDIO_DEVICE_NAME", _environment_value,
		_platform_desktop,
		"A device of this name listed first in Settings > Audio's OUTPUT DEVICE\n"
		"and INPUT DEVICE, as if the system had it (choosing it plays on the\n"
		"system's default), so that a long name's row and panel can be tested;\n"
		"\"\" none." },
	{ "debug.network_test_pickup", _config_real, "0.0", "HALO_NETWORK_TEST_PICKUP", _environment_value, _platform_all,
		"This many seconds into an automated test game the host stands its last\n"
		"player on a weapon, which a joining player then picks up; 0 never." },
	{ "debug.network_test_camouflage", _config_real, "0.0", "HALO_NETWORK_TEST_CAMOUFLAGE", _environment_value,
		_platform_all,
		"This many seconds into an automated test game the host gives every\n"
		"player active camouflage, as the powerup does, for 20 seconds; 0 never." },
	{ "debug.network_test_place", _config_string, "\"\"", "HALO_NETWORK_TEST_PLACE", _environment_value,
		_platform_all,
		"\"<x> <y> <z> <yaw> <pitch>[@<seconds>]\": that many seconds (1 if not\n"
		"given) into an automated test game the first local player is put at\n"
		"that point, facing that way (degrees), once; \"\" never. After a \";\",\n"
		"\"<x> <y> <z> <yaw> <pitch>\" for the second local player too." },
	{ "debug.network_test_elevator", _config_real, "0.0", "HALO_NETWORK_TEST_ELEVATOR", _environment_value, _platform_all,
		"This many seconds into an automated test game each machine lists the\n"
		"level's elevators, stands every player on the one of\n"
		"debug.network_test_elevator_index and logs each frame where it and they\n"
		"are drawn; the host runs it to its other end and back; 0 never." },
	{ "debug.network_test_elevator_index", _config_integer, "0", "HALO_NETWORK_TEST_ELEVATOR_INDEX", _environment_value,
		_platform_all,
		"The elevator debug.network_test_elevator rides: its place in the list it logs." },
	{ "debug.network_test_chat", _config_real, "0.0", "HALO_NETWORK_TEST_CHAT", _environment_value, _platform_all,
		"This many seconds into an automated test game each machine's player\n"
		"says a chat line to everyone, then to the team and to the vehicle (the\n"
		"host seats the last two players in one first), then the host mutes and\n"
		"unmutes a player, refuses a link and turns the chat off, and the\n"
		"clients type on the on-screen keyboard (port/linux/NETCODE.md); 0 never." },
	{ "debug.network_test_ping", _config_real, "0.0", "HALO_NETWORK_TEST_PING", _environment_value, _platform_all,
		"This many seconds into an automated test game each machine's player\n"
		"pings what it aims at, again (taking it away) and again; then a client\n"
		"sends one as another's player (refused) and a burst (counted)\n"
		"(port/linux/NETCODE.md); 0 never." },
	{ "debug.network_test_teammate_ping", _config_real, "0.0", "HALO_NETWORK_TEST_TEAMMATE_PING", _environment_value,
		_platform_all,
		"This many seconds into an automated test game (the host's, or a game of\n"
		"one machine) the first player's first ally of another machine, or a bot,\n"
		"pings what they aim at, once (the Spartan link's pop-up:\n"
		"port/linux/game/spartan_link.c); 0 never." },
	{ "debug.network_test_party", _config_real, "0.0", "HALO_NETWORK_TEST_PARTY", _environment_value, _platform_all,
		"This many seconds into an automated test game the host invites each\n"
		"player it may to its party (unless debug.party leads one), a client asks\n"
		"to join the party of each player in one, each machine sends each player\n"
		"it may a friend request (Add friend), and each then accepts the invite\n"
		"it has, as the scoreboard and the accept key do; 0 never." },
	{ "debug.network_test_most_players", _config_integer, "0", "HALO_NETWORK_TEST_MOST_PLAYERS", _environment_value,
		_platform_all,
		"The most players an automated test host's games take (as Server\n"
		"Setup's MAX PLAYERS); 0 the game's own." },
	{ "debug.network_test_name", _config_string, "\"\"", "HALO_NETWORK_TEST_NAME", _environment_value, _platform_all,
		"The name this machine's player takes in an automated test game (ASCII);\n"
		"empty keeps its profile's." },
	{ "debug.network_test_profiles", _config_string, "\"\"", "HALO_NETWORK_TEST_PROFILES", _environment_value,
		_platform_all,
		"Each local player's own settings in an automated test game,\n"
		"\"<player>:<setting>=<value>,...;...\" (\"2:display.fov=120\"; a weapon's own\n"
		"offsets: display.viewmodel_weapon.<tag path>=<x>|<y>|<z>|<pitch>|<yaw>|<roll>): a player\n"
		"named plays with a profile of their own (\"Player <n>\", made if they\n"
		"have none) with those values in it, as Settings sets them; empty\n"
		"none." },
	{ "debug.network_test_pickup_weapon", _config_string, "\"\"", "HALO_NETWORK_TEST_PICKUP_WEAPON", _environment_value,
		_platform_all,
		"The weapon network_test_pickup stands the player on: the first whose tag\n"
		"name has this in it (\"sniper\", say); empty any." },
	{ "debug.network_test_cues", _config_string, "\"\"", "HALO_NETWORK_TEST_CUES", _environment_value, _platform_all,
		"Console lines an automated test runs at a game second, from the first tick\n"
		"every player of debug.network_test_cue_players has a unit:\n"
		"\"<second> <line>|<second> <line>...\" (the host's, or a game of one\n"
		"machine)." },
	{ "debug.network_test_lobby_cues", _config_string, "\"\"", "HALO_NETWORK_TEST_LOBBY_CUES", _environment_value,
		_platform_all,
		"Console lines an automated test's host runs in its first lobby, at their\n"
		"second of its setup, before debug.network_test_start starts the game:\n"
		"\"<second> <line>|<second> <line>...\"." },
	{ "debug.network_test_coop_continue", _config_boolean, "false", "HALO_NETWORK_TEST_COOP_CONTINUE",
		_environment_set_is_true, _platform_all,
		"An automated test host's co-op game goes on from the host's own co-op\n"
		"saved game, as co-op HOST's CONTINUE does (debug.network_test_profiles\n"
		"gives player 1 the profile it is kept in)." },
	{ "debug.network_test_coop_continue_from", _config_string, "\"\"", "HALO_NETWORK_TEST_COOP_CONTINUE_FROM",
		_environment_value, _platform_all,
		"An automated test host's co-op game goes on from a kept checkpoint of its\n"
		"level, as Choose Mission's CONTINUE FROM... does: \"newest\", or a kept\n"
		"checkpoint's name (a30_20261129_133012_4512); empty none." },
	{ "debug.network_test_cue_players", _config_integer, "1", "HALO_NETWORK_TEST_CUE_PLAYERS", _environment_value,
		_platform_all,
		"The players debug.network_test_cues waits for." },
	{ "debug.network_test_stop", _config_real, "0.0", "HALO_NETWORK_TEST_STOP", _environment_value, _platform_all,
		"The game quits this many seconds after debug.network_test_cues' clock\n"
		"starts, at that tick, once it is logged: every run of a test plays the\n"
		"same ticks. 0 never." },
	{ "debug.network_test_players", _config_integer, "1", "HALO_NETWORK_TEST_PLAYERS", _environment_value,
		_platform_all,
		"The players of a \"local:\" network test's game (1 to 4): its split\n"
		"screen, the first controller's player the first." },
	{ "debug.network_test_public", _config_boolean, "false", "HALO_NETWORK_TEST_PUBLIC", _environment_value,
		_platform_all,
		"The network test's host lists its game in the server browser, as Create\n"
		"Game > Internet's PUBLIC does (debug.network_test \"browse\" joins it)." },
	{ "debug.telnet_console", _config_boolean, "false", "HALO_TELNET_CONSOLE", _environment_set_is_true, _platform_all,
		"Listen on 127.0.0.1 (port telnet_console_port) for a script console that\n"
		"runs what it is sent as the game's console does, with no password; false\n"
		"none." },
	{ "debug.telnet_console_port", _config_integer, "2323", "HALO_TELNET_CONSOLE_PORT", _environment_value,
		_platform_all,
		"The port of the script console (telnet_console); the Xbox's was 23, which\n"
		"only the administrator can listen on." },
	{ "debug.touch_menus", _config_boolean, "false", "HALO_TOUCH_MENUS", _environment_set_is_true, _platform_all,
		"Lay the menus out as the touchscreen's builds do (Android, iOS): their\n"
		"\"touch\" screens, anchored to the screen's edges, for looking at them on\n"
		"a computer. Read as the menus load." },
	{ "debug.touch_targets", _config_boolean, "false", "HALO_TOUCH_TARGETS", _environment_set_is_true, _platform_all,
		"Outline the menus' tap targets (item green, value blue, list slot yellow,\n"
		"legend button red, the band beside a list's slots orange; the virtual\n"
		"keyboard's keys white), mark where the last finger went down and the\n"
		"last tap landed for 3 seconds, and log each tap with the target it hit\n"
		"(and a value's split); to judge touch accuracy." },
	{ "debug.log_addresses", _config_boolean, "false", "HALO_LOG_ADDRESSES", _environment_set_is_true, _platform_all,
		"Write other machines' internet addresses whole in debug.txt and the\n"
		"console, for debugging your own network. False writes each public\n"
		"address as a tag (addr#3f2a9c) that only matches up within one run;\n"
		"local network addresses are always whole. Do not post a debug.txt\n"
		"written with this on: it has the address of everyone you played with." },
	{ "debug.network_latency", _config_real, "0.0", "HALO_NETWORK_LATENCY", _environment_value, _platform_all,
		"Milliseconds everything received is held back (a round trip between two\n"
		"machines of twice it), to test the netcode as over the internet; 0 none." },
	{ "debug.network_loss", _config_real, "0.0", "HALO_NETWORK_LOSS", _environment_value, _platform_all,
		"Percent of datagrams received that are dropped, for the same; 0 none." },
	{ "debug.network_forms_before", _config_boolean, "false", "HALO_NETWORK_FORMS_BEFORE",
		_environment_set_is_true, _platform_all,
		"Send an OpenH1 game's messages in the forms and at the rates before\n"
		"they were cut down (the players' states at every sub-step, the tick\n"
		"states, objects, controls, relayed input and predictions unpacked, the\n"
		"statistics and inventories every second); to compare the two, and as\n"
		"a fallback." },
	{ "debug.network_relay_only", _config_boolean, "false", "HALO_NETWORK_RELAY_ONLY", _environment_set_is_true,
		_platform_all,
		"Send internet play's tunnel packets to other players only through a\n"
		"relay and drop those that come straight from them, as two NATs that\n"
		"hole punching cannot meet do, to test the relays (network.relays_file)." },
	{ "debug.network_corrupt", _config_real, "0.0", "HALO_NETWORK_CORRUPT", _environment_value, _platform_all,
		"Percent of the datagrams received that are damaged at random, to test\n"
		"that nothing a machine sends can crash the game; 0 none." },
	{ "debug.network_corrupt_stream", _config_real, "0.0", "HALO_NETWORK_CORRUPT_STREAM", _environment_value,
		_platform_all,
		"Percent of the reads of streams that are damaged at random, for the\n"
		"same (a damaged stream is closed, so a little goes a long way); 0 none." },
	{ "debug.network_corrupt_after", _config_real, "0.0", "HALO_NETWORK_CORRUPT_AFTER", _environment_value,
		_platform_all,
		"Seconds after the start before anything is damaged, so that a game can\n"
		"be set up and started first (a host's messages to its own client are\n"
		"damaged too)." },
	{ "debug.riding_damage_speed", _config_real, "0.0", "HALO_RIDING_DAMAGE_SPEED", _environment_value, _platform_all,
		"Riding: the closing speed (world units a tick) above which a vehicle\n"
		"still hurts a player who just left it; 0 takes twice the player's own\n"
		"run and jump speed." },
	{ "debug.riding_teleport_step", _config_real, "4.0", "HALO_RIDING_TELEPORT_STEP", _environment_value, _platform_all,
		"Riding: a vehicle that moves further in one update is teleported; its\n"
		"riders are not carried along but put in the air from it, keeping\n"
		"their motion, as if they had jumped." },
	{ "debug.riding_moved_alone", _config_real, "0.25", "HALO_RIDING_MOVED_ALONE", _environment_value, _platform_all,
		"Riding: a rider this far from where it ended its last tick was moved\n"
		"by something else, and is put in the air from the vehicle, keeping\n"
		"its motion, as if it had jumped." },
	{ "debug.riding_transition_leash", _config_real, "0.25", "HALO_RIDING_TRANSITION_LEASH", _environment_value, _platform_all,
		"Riding: the host's position allowance in world units during takeoff\n"
		"and landing disagreement; never a velocity or accumulated movement\n"
		"allowance. Non-finite or negative values mean none." },
	{ "debug.riding_look_carry", _config_boolean, "true", "HALO_RIDING_LOOK_CARRY", _environment_value, _platform_all,
		"Riding: the vehicle's turn turns the rider's view; false keeps the\n"
		"view where the player put it (a test aid)." },
	{ "debug.riding_air_grip", _config_real, "0.045", "HALO_RIDING_AIR_GRIP", _environment_value, _platform_all,
		"Riding: how much, each tick, the motion of a player in the air over\n"
		"the vehicle they left may change to follow its turns and its speed\n"
		"back up to the speed they jumped with, or inside a vehicle that\n"
		"encloses them any speeding up (world units a tick); a slowing\n"
		"vehicle is followed at once, never ahead of it." },
	{ "debug.riding_enclosure_grace_ticks", _config_real, "4", "HALO_RIDING_ENCLOSURE_GRACE_TICKS", _environment_value,
		_platform_all,
		"Riding: how many player ticks in a row a rider standing in an enclosed\n"
		"vehicle may miss its cabin test (sliding about) before the cabin counts\n"
		"as open (0 to 30)." },
	{ "debug.test_input", _config_string, "\"\"", "HALO_TEST_INPUT", _environment_value, _platform_all,
		"\"bot:<seed>\" plays controller 1 with a scripted pattern (automated\n"
		"network tests); \"look:<seed>\" stands still, only turning and looking\n"
		"up and down; \"walk:<seed>\" plays as \"bot\" without turning (the same\n"
		"input each tick at any frame rate); \"pad\" turns, looks, fires, throws, holds Back and walks in\n"
		"turn, logging each (the VR mode's vr.aim = \"gamepad\"); \"latency:<seed>\" pulls the fire\n"
		"control, pushes the stick, clicks the mouse and moves it in turn on the real\n"
		"clock (debug.latency_log; \"latency:<seed>:fire,click,turn\" plays those only,\n"
		"\"latency:<seed>:menu\" the D-pad down and up in a menu);\n"
		"\"menu:<buttons>\" presses menu\n"
		"buttons one a second (a, b, x, y, up, down, left, right, start, back or\n"
		"wait, or click:<x>:<y>, a click of the pointer there, 0 to 1 of the\n"
		"window, point:<x>:<y>, the pointer moved there without a click,\n"
		"type:<letters and digits> typed, or enter, the Return key,\n"
		"separated by spaces or commas; \"back+x\" holds Back through its\n"
		"second and presses X half way, hold:<button> holds it the whole\n"
		"second), for testing the menus; \"menu:ready ...\" counts its seconds\n"
		"from when the screen opened is up, on the frames' clock with\n"
		"debug.frame_time, logs where the focus is after each and quits after\n"
		"the last (tools/menu_parity.py);\n"
		"\"script:<second>[-<second>] <action>;...\" presses, holds and aims (\"hunt\": at the\n"
		"nearest enemy in sight; \"key=walk\": a keyboard action held) on the\n"
		"simulation's clock in seconds from the scenario's start (tools/scorecard),\n"
		"the same at any simulation rate; empty for none." },
	{ "debug.trace", _config_string, "\"\"", "HALO_TRACE", _environment_value, _platform_all,
		"A file to write a line for each simulation step to: the players' place,\n"
		"velocity and aim, each projectile's, and what happened in the step\n"
		"(shots, projectiles made, hits and detonations), timed in seconds from\n"
		"the scenario's start (port/linux/game/sim_trace.c, tools/scorecard);\n"
		"empty for none." },
	{ "debug.trace_seconds", _config_real, "0.0", "HALO_TRACE_SECONDS", _environment_value, _platform_all,
		"With debug.trace, quit once the scenario has run this many seconds of\n"
		"simulation; 0 never." },
	{ "debug.trace_mutation", _config_string, "\"\"", "HALO_TRACE_MUTATION", _environment_value, _platform_all,
		"With debug.trace, a known bug put in on purpose, which the scorecard\n"
		"must catch (tools/scorecard): \"head_start\", \"jump\" or \"speed\";\n"
		"empty for none." },
	{ "debug.bot_trace", _config_integer, "0", "HALO_BOT_TRACE", _environment_value, _platform_all,
		"Log each bot's state (bots.count) every this many seconds: where it is\n"
		"and goes, its path, target and weapon; 0 never." },
	{ "debug.play_log", _config_string, "\"\"", "HALO_PLAY_LOG", _environment_value, _platform_all,
		"A file to write every player's state to, about 60 times a second\n"
		"(port/linux/game/play_log.c): where each is, how it moves and aims,\n"
		"its controls, weapon and health; for studying how people play." },
	{ "debug.match_log", _config_string, "\"\"", "HALO_MATCH_LOG", _environment_value, _platform_all,
		"A file a Glassed game's \"glassed event:\" and \"glassed pool:\" lines\n"
		"are also added to the end of; it is never cleared. A relative name is\n"
		"in the data folder. Empty for none." },
	{ "debug.bot_player", _config_boolean, "false", "HALO_BOT_PLAYER", _environment_set_is_true, _platform_all,
		"In a local game with bots (bots.count), a bot of its own plays the first\n"
		"player too, its view drawn as the player's (for recorded footage)." },
	{ "debug.bot_player_skill", _config_boolean, "false", "HALO_BOT_PLAYER_SKILL", _environment_set_is_true, _platform_all,
		"With debug.bot_player, the player's bot aims and fights as the other bots\n"
		"do at bots.skill, not with the steady hand of the trailer's footage (for\n"
		"footage of the bots' aim)." },
	{ "debug.bot_player_weapon", _config_string, "\"\"", "HALO_BOT_PLAYER_WEAPON", _environment_value, _platform_all,
		"With debug.bot_player, a weapon (part of its tag's name: \"sniper\",\n"
		"\"rocket\") the player's bot goes for wherever it lies, and keeps." },
	{ "debug.bots_weapon", _config_string, "\"\"", "HALO_BOTS_WEAPON", _environment_value, _platform_all,
		"A weapon (part of its tag's name: \"assault rifle\", \"pistol\",\n"
		"\"sniper\") every bot spawns with and keeps while it has rounds, to\n"
		"measure the bots' aim with one weapon (halo.log's aim line); \"\" none." },
	{ "debug.bot_player_grenades", _config_string, "\"\"", "HALO_BOT_PLAYER_GRENADES", _environment_value, _platform_all,
		"With debug.bot_player, \"plasma\": the player's bot spawns with four plasma\n"
		"grenades and no frags, and throws them closer and more often (for\n"
		"sticks); empty as the other bots." },
	{ "debug.bot_player_vehicle", _config_string, "\"\"", "HALO_BOT_PLAYER_VEHICLE", _environment_value, _platform_all,
		"With debug.bot_player, a vehicle (part of its tag's name: \"warthog\",\n"
		"\"ghost\") the player's bot boards when it is on foot, and drives at the\n"
		"enemies it fights." },
	{ "debug.campaign_bot", _config_boolean, "false", "HALO_CAMPAIGN_BOT", _environment_set_is_true, _platform_all,
		"Benchmarks: a campaign level's first player played by code, the same\n"
		"every run (port/linux/game/bots.c, docs/campaign_bot.md): it fights\n"
		"the enemies in sight and walks debug.campaign_bot_route's places,\n"
		"logging them and the checkpoints with their ticks." },
	{ "debug.campaign_bot_route", _config_string, "\"\"", "HALO_CAMPAIGN_BOT_ROUTE", _environment_value, _platform_all,
		"With debug.campaign_bot, the route file it walks, in the data folder\n"
		"(beside maps: campaign_bot/b30.txt, from tools/campaign_bot); empty:\n"
		"none, it fights and walks on ahead." },
	{ "debug.campaign_bot_seconds", _config_real, "0.0", "HALO_CAMPAIGN_BOT_SECONDS", _environment_value, _platform_all,
		"With debug.campaign_bot, quit once it has played this many seconds of\n"
		"the level (game time); 0 never." },
	{ "debug.update_answer", _config_string, "\"\"", "HALO_UPDATE_ANSWER", _environment_value, _platform_desktop,
		"The answer to the new version question, for automated tests: \"yes\",\n"
		"\"no\" or \"never\" (do not ask again, confirmed); empty asks." },
	{ "debug.safe_graphics_answer", _config_string, "\"\"", "HALO_SAFE_GRAPHICS_ANSWER", _environment_value,
		_platform_desktop,
		"The answer to the safe graphics question (after a lost graphics device),\n"
		"for automated tests: \"keep\" keeps the safe graphics, \"restore\" gives\n"
		"the player's own back, \"ask\" asks even in a run nobody watches; empty\n"
		"asks (a run nobody watches leaves it asked again at the next start)." },
	{ "debug.crash_answer", _config_string, "\"\"", "HALO_CRASH_ANSWER", _environment_value, _platform_all,
		"The answer to the crash question (the last run closed unexpectedly),\n"
		"for automated tests: \"yes\" saves its report, \"no\" lets it go, \"ask\"\n"
		"asks even in a run nobody watches; empty asks (a run nobody watches only\n"
		"logs what the report would say)." },
	{ "debug.first_start_input", _config_string, "\"\"", "HALO_FIRST_START_INPUT", _environment_value, _platform_desktop,
		"Linux: the buttons an automated test presses on the first start's screen\n"
		"(no game data), one each half second: \"up\", \"down\", \"a\" and \"b\",\n"
		"separated by commas; empty waits for the player." },
	{ "debug.update_from", _config_string, "\"\"", "HALO_UPDATE_FROM", _environment_value, _platform_desktop,
		"A release's zip file to update to, for testing updates: the game offers\n"
		"it as a new version without asking GitHub, even when it has no build\n"
		"number (not in the version it starts); empty asks GitHub." },
	{ "debug.update_url", _config_string, "\"\"", "HALO_UPDATE_URL", _environment_value, _platform_server,
		"A test's release server (http://127.0.0.1:<port>), asked in GitHub's\n"
		"place for the latest release and its files (at the paths GitHub has\n"
		"them under), by a dedicated server's server.auto_update, even when the\n"
		"build has no build number; empty asks GitHub." },
	{ "debug.update_key", _config_string, "\"\"", "HALO_UPDATE_KEY", _environment_value, _platform_server,
		"A test's release key (its public key, 64 hex digits), trusted beside\n"
		"GOAT H1's to sign the releases of debug.update_url's server, and only\n"
		"while debug.update_url is set; empty trusts GOAT H1's alone." },
	{ "debug.update_time_scale", _config_real, "1.0", "HALO_UPDATE_TIME_SCALE", _environment_value, _platform_server,
		"How much faster than real time a dedicated server's server.auto_update\n"
		"counts its minutes (between checks, empty, of a game), for tests." },
	{ "debug.fixed_step", _config_boolean, "false", "HALO_FIXED_STEP", _environment_set_is_true, _platform_all,
		"A game of this machine alone runs one tick a frame, whatever time has\n"
		"passed, so that it plays the same every time (tests); game_speed has no\n"
		"effect. The sound is timed by the frames too, mixed with no device." },
	{ "debug.fatal_asserts", _config_boolean, "false", "HALO_FATAL_ASSERTS", _environment_set_is_true, _platform_all,
		"Tests: a failed assertion ends the run, with its reason, place and\n"
		"return addresses on stderr and in debug.txt, exit status 70 (a\n"
		"release build otherwise carries on past it, as the retail game did,\n"
		"and a debug build halts); a warning is counted only. Either way, a\n"
		"run in which any failed sums them up on stderr when it exits." },
	{ "debug.crash_after", _config_real, "0.0", "HALO_CRASH_AFTER", _environment_value, _platform_all,
		"Crash this many seconds after the window opens (without a window,\n"
		"after the first frame), to test the crash reports; 0 never." },
	{ "debug.exit_after", _config_real, "0.0", "HALO_EXIT_AFTER", _environment_value, _platform_all,
		"Quit this many seconds after the window opens (without a window, after\n"
		"the first frame); 0 never." },
	{ "debug.hidden_window", _config_boolean, "false", "HALO_HIDDEN_WINDOW", _environment_set_is_true, _platform_desktop,
		"Keep the window hidden (and never fullscreen)." },
	{ "debug.input_trace", _config_boolean, "false", "HALO_INPUT_TRACE", _environment_set_is_true, _platform_all,
		"Write the input trace (the keys, buttons and gamepads' events, and\n"
		"what the game read of them, over the last 30 seconds; a problem\n"
		"report has it always, input.txt) to the log each time the window\n"
		"loses the focus." },
	{ "debug.drop_key_releases", _config_boolean, "false", "HALO_DROP_KEY_RELEASES", _environment_set_is_true,
		_platform_all,
		"Drop every key's release event before the game sees it, and take\n"
		"SDL's state to hold the key, as a release that never reached SDL\n"
		"leaves it: a test that the keys held follow the system's own state\n"
		"(a key let go of is not held) and of the input trace's cause ring." },
	{ "debug.voice_test", _config_boolean, "false", "HALO_VOICE_TEST", _environment_set_is_true, _platform_all,
		"Voice chat's automated tests: a tone instead of the microphone, and\n"
		"each voice heard logged once a second." },
	{ "debug.network_timing_before", _config_boolean, "false", "HALO_NETWORK_TIMING_BEFORE", _environment_set_is_true,
		_platform_all,
		"A network game's machine whose frames nobody sees (a headless host or\n"
		"client) reads its datagrams before it waits for its next step, not\n"
		"after (a datagram that came in the wait then ran a step later); a host\n"
		"sends on what it read just before its step in a datagram of its own;\n"
		"a host that draws reads its datagrams only at its frames, not while\n"
		"each waits for the display; and a client's clock takes no account of\n"
		"its frames: as before, to compare the two, and as a fallback." },
	{ "debug.network_latency_trace", _config_string, "\"\"", "HALO_NETWORK_LATENCY_TRACE", _environment_value,
		_platform_all,
		"A file to write, in a network game, when each of the players' control\n"
		"changes was sampled, sent, received, read, applied and shown on this\n"
		"machine (the network tests' latency by hop: tools/net_latency.py joins\n"
		"the machines' files); empty, none." },
	{ "debug.latency_log", _config_string, "\"\"", "HALO_LATENCY_LOG", _environment_value, _platform_all,
		"A file to write a line to for each press of the fire control and each\n"
		"move from standing of the first player, on the controller and the mouse,\n"
		"and each turn of the mouse: the milliseconds from the reading of the\n"
		"controller or the mouse to the step that acts on it, to the first frame\n"
		"drawn after it, to the first frame that shows it (the frames draw a\n"
		"tick behind), and that frame's drawing and handing on; a press in a\n"
		"menu to the frame that shows it; a rumble's step to the motors' write\n"
		"(port/linux/game/latency_log.c, tools/latency_summary.py); empty for\n"
		"none." },
	{ "debug.determinism_log", _config_string, "\"\"", "HALO_DETERMINISM_LOG", _environment_value, _platform_all,
		"A file to write a line a tick to: a hash of the game state, the random\n"
		"seeds and every taker of a seed by its call site, to compare two runs\n"
		"of the same input (tools/determinism_compare.py); empty for none." },
	{ "debug.ragdolls", _config_integer, "0", "HALO_RAGDOLLS_DEBUG", _environment_value, _platform_desktop,
		"1: a line in debug.txt each time a ragdoll starts, sleeps, wakes or is\n"
		"let go, and their cost every ten seconds; 2: each one's rig too, and\n"
		"how far each is from its body. Also lets the console's ragdolls\n"
		"tests run in a local game\n"
		"(port/linux/game/ragdolls.c). 0 for none." },
	{ "debug.demo_seek", _config_string, "\"\"", "HALO_DEMO_SEEK", _environment_value, _platform_all,
		"\"<at>,<by>\": the demo played seeks by seconds (negative: back) once it\n"
		"reaches at seconds, for tests; empty none." },
	{ "debug.demo_stop", _config_real, "0.0", "HALO_DEMO_STOP", _environment_value, _platform_all,
		"Quit once the demo played reaches this many seconds (a seek's too),\n"
		"as debug.demo_quit does at its end, for tests and recordings; 0 never." },
	{ "debug.demo_verify", _config_boolean, "false", "HALO_DEMO_VERIFY", _environment_set_is_true, _platform_all,
		"The demo played compared with each of its snapshots as it reaches them,\n"
		"the bytes apart logged, to find where a playback parts." },
	{ "debug.demo_log", _config_boolean, "false", "HALO_DEMO_LOG", _environment_set_is_true, _platform_all,
		"Log each whole game state the demo being recorded takes, and why." },
	{ "debug.demo_quit", _config_boolean, "false", "HALO_DEMO_QUIT", _environment_set_is_true, _platform_all,
		"Quit when the demo played (demo.play, --demo) ends, or cannot be\n"
		"played, for tests." },
	{ "debug.determinism_dump", _config_integer, "0", "HALO_DETERMINISM_DUMP", _environment_value, _platform_all,
		"With debug.determinism_log, the tick after which to write the game\n"
		"state too, counted as logged from 1, to <log>.<count>.bin (and its first\n"
		"frame to <log>.<count>.bmp), to find where two runs' game states differ;\n"
		"0 none." },
	{ "debug.fresh_memory_fill", _config_string, "\"\"", "HALO_FRESH_MEMORY_FILL", _environment_value, _platform_all,
		"\"zero\" or \"pattern\" (0xAA): fill what the allocators give out\n"
		"without clearing it (the game state's and the caches' memory, the\n"
		"game's malloc and realloc, GlobalAlloc) with that, to find reads of\n"
		"memory never written: two runs, one of each, compared with\n"
		"tools/determinism_compare.py, part where one reaches the game; empty\n"
		"as the game always has (the game's malloc fills with 0xCA)." },
	{ "debug.benchmark", _config_string, "\"\"", "HALO_BENCHMARK", _environment_value, _platform_all,
		"Runs the built-in benchmark once the main menu is up, as halo\n"
		"--benchmark does (port/linux/game/benchmark.c): \"uncapped\" or\n"
		"\"settings\" its pacing (display.benchmark_pacing's), \"on\" that\n"
		"setting's; empty for none." },
	{ "debug.stress_test", _config_string, "\"\"", "HALO_STRESS_TEST", _environment_value, _platform_all,
		"Runs the stress test once the main menu is up, as halo --stress-test\n"
		"does (port/linux/game/benchmark.c): the second half of Halo (a30, BSP\n"
		"1) hosted for network co-op with debug.stress_test_multiplier times\n"
		"its enemies, the campaign bot deathless, measured as the benchmark is.\n"
		"\"uncapped\" or \"settings\" its pacing, \"1\" or \"on\"\n"
		"display.benchmark_pacing's; empty (or \"0\") for none." },
	{ "debug.stress_test_multiplier", _config_integer, "4", "HALO_STRESS_TEST_MULTIPLIER", _environment_value,
		_platform_all,
		"The stress test's enemies: co-op's static multiplier\n"
		"(network.coop_enemies_multiplier) for its run, 2 to 8 (co-op's most\n"
		"growth, coop_enemies.c's COOP_ENEMIES_MAXIMUM_GROWTH)." },
	{ "debug.stress_test_partner", _config_boolean, "false", "HALO_STRESS_TEST_PARTNER", _environment_set_is_true,
		_platform_all,
		"The stress test with a co-op partner: another machine joins its game\n"
		"(debug.network_test \"join\", tools/rig/README.md's recipe), the\n"
		"game starts 20 seconds into the lobby, its timeline once both players\n"
		"have units, and the partner is brought beside the host 2 seconds in\n"
		"(Host Controls' BRING TO ME), so the host pays for keeping them\n"
		"updated and draws their Spartan link feed. The run fails if they never\n"
		"join or leave before its end." },
	{ "debug.frame_log", _config_string, "\"\"", "HALO_FRAME_LOG", _environment_value, _platform_all,
		"A file to write a line to for each frame presented once the scenario's\n"
		"simulation has started: its seconds, then microseconds of the frame,\n"
		"the GPU's (-1 not measured), the render thread's, the game's waits for\n"
		"the renderer and the display, the game thread's CPU, the pacing's part\n"
		"of the waits and the frames frame generation presented since the frame\n"
		"before (a benchmark's: tools/bench.py; port/linux/src/report.c). Empty:\n"
		"none." },
	{ "debug.frame_log_seconds", _config_real, "0.0", "HALO_FRAME_LOG_SECONDS", _environment_value, _platform_all,
		"With debug.frame_log, quit once the scenario has run this many seconds\n"
		"of simulation; 0 never." },
	{ "debug.frame_time", _config_real, "0.0", "HALO_FRAME_TIME", _environment_value, _platform_all,
		"Seconds of game time each frame runs, whatever time it took, so that two\n"
		"runs of the same input run the same frames (the determinism check),\n"
		"and the sound is timed by them too, mixed with no device; 0 the time\n"
		"each frame took." },
	{ "debug.bots_tactics_team", _config_integer, "-1", "HALO_BOTS_TACTICS_TEAM", _environment_value, _platform_all,
		"With bots.tactics, only this team's bots (0 red, 1 blue) play together,\n"
		"the other's each on its own, to measure what the team play is worth;\n"
		"-1 both teams'." },
	{ "debug.random_seed", _config_integer, "0", "HALO_RANDOM_SEED", _environment_value, _platform_all,
		"The random seed of the network games this machine hosts, so that a test\n"
		"plays the same game again (the spawns, the weapons' spread); 0 a new\n"
		"one each game, from the clock." },
	{ "debug.audio_log", _config_boolean, "false", "HALO_AUDIO_LOG", _environment_value, _platform_desktop,
		"Log the sounds placed in the world playing, five times a second: where\n"
		"each is from the listener (meters ahead, right and up), its gain in\n"
		"each ear (and in the VR mode the HRTF's delays and filters), and the\n"
		"time the mixing takes." },
	{ "debug.audio_record", _config_string, "\"\"", "HALO_AUDIO_RECORD", _environment_value, _platform_desktop,
		"Record the game's sound, as it plays (with or without a device), to\n"
		"this WAV file (48 kHz), for automated tests; empty none. Written by a\n"
		"thread of its own, never the mixer's (debug.audio_record_format)." },
	{ "debug.audio_record_format", _config_string, "\"float\"", "HALO_AUDIO_RECORD_FORMAT", _environment_value,
		_platform_desktop,
		"What debug.audio_record writes: \"float\" 32-bit float with every\n"
		"output channel (5.1's six), the mix before the limiter and the master\n"
		"stage, nothing over full scale cut; \"stereo16\" 16-bit stereo (the\n"
		"front pair, on 5.1) as heard, after them, as it was." },
	{ "debug.dsound_log", _config_string, "\"\"", "HALO_DSOUND_LOG", _environment_value, _platform_desktop,
		"Log every DirectSound call the game makes, with its time, to this\n"
		"file, and the sound data of the packets it submits to the same name\n"
		"with .data added, for replaying the calls on an Xbox (the audio test\n"
		"bed); empty none. The data is the maps' own sounds: keep it private." },

#ifdef HALO_VR
	{ "debug.vr_force_render", _config_boolean, "false", "HALO_VR_FORCE_RENDER", _environment_value, _platform_desktop,
		"Draw the VR frames while the runtime says not to (the headset not\n"
		"worn), to measure them." },
	{ "debug.vr_gpu_time", _config_boolean, "false", "HALO_VR_GPU_TIME", _environment_value, _platform_desktop,
		"With gpu_stats, also log elapsed render GPU timelines for VR frames,\n"
		"read without waiting when the graphics device supports them." },
	{ "debug.vr_test_turn", _config_real, "0.0", "HALO_VR_TEST_TURN", _environment_value, _platform_desktop,
		"Turn the VR player this many degrees a second, as the right stick would\n"
		"(automated tests without hands); 0 none." },
	{ "debug.vr_test_jitter", _config_real, "0.0", "HALO_VR_TEST_JITTER", _environment_value, _platform_desktop,
		"Move the VR head by up to this many millimetres (and turn it as many\n"
		"hundredths of a degree) at random each frame, as a worn headset moves:\n"
		"for automated tests of what flickers when the view barely moves; 0 none." },
	{ "debug.vr_test_head", _config_string, "\"\"", "HALO_VR_TEST_HEAD", _environment_value, _platform_desktop,
		"Hold the VR head still and level where it is first, for automated tests\n"
		"(a simulated headset's wobbles): \"0\", or \"<degrees> <seconds>\" turns it\n"
		"left and right by as many degrees over as many seconds, and a third\n"
		"number pitches it up by as many degrees (less than 0: down); empty none." },
	{ "debug.vr_test_gaze", _config_string, "\"\"", "HALO_VR_TEST_GAZE", _environment_value, _platform_desktop,
		"The eyes' gaze, instead of the runtime's, for automated tests of the\n"
		"foveation (vr.foveation = \"eye\"): \"<right> <up>[ <seconds>]\", degrees from\n"
		"the head's forward, jumping to the opposite and back every <seconds>." },
	{ "debug.vr_foveation_show", _config_boolean, "false", "HALO_VR_FOVEATION_SHOW", _environment_value,
		_platform_desktop,
		"With vr.foveation: tint red what is drawn at the periphery's detail alone\n"
		"(its blend with the inset partly), to see the inset." },
	{ "debug.vr_test_fov", _config_string, "\"\"", "HALO_VR_TEST_FOV", _environment_value, _platform_desktop,
		"Each VR eye's field of view, instead of the runtime's, for automated tests\n"
		"of the edges of a wide view: \"<outward> <inward> <up> <down>[ <cant>]\",\n"
		"in degrees from the eye's axis, each eye turned outward by <cant>; empty\n"
		"the runtime's." },
	{ "debug.vr_test_hands", _config_string, "\"\"", "HALO_VR_TEST_HANDS", _environment_value, _platform_desktop,
		"Hold the VR controllers still, for automated tests without hands:\n"
		"\"lx ly lz lyaw lpitch lroll, rx ry rz ryaw rpitch rroll[, grip[, buttons\n"
		"[, trigger[, head[, frames[, move[, down[, nod[, forward[, right[, stick x[,\n"
		"stick y[, right grip]]]]]]]]]]]]]\",\n"
		"the left and right hands in\n"
		"meters right, up and forward from the recentred head and degrees of yaw\n"
		"(left), pitch (up) and roll (right), the left grip's pull (0 to 1), the\n"
		"buttons pressed for the pose's first 20 frames (A 1, B 2, X 4, Y 8, the\n"
		"right trigger 65536, the left 131072, the right grip 262144, the right\n"
		"stick pushed down 524288), the right trigger's pull (0 to 1; less than\n"
		"0: the finger off it, as the trigger's touch senses), the head\n"
		"turned (degrees left), the frames the pose lasts (0: 288)\n"
		"and the frames the hands take to move to it from the pose before (0:\n"
		"none; a swing), the head lowered (meters, as a crouch), nodded\n"
		"about the neck (degrees up) and moved in the room (meters forward\n"
		"and right), each moved with the hands, the left stick (right, forward:\n"
		"-1 to 1) and the right grip's pull (0 to 1) through the pose; poses\n"
		"separated by ';' (512 at\n"
		"most) in turn.\n"
		"Empty: the controllers' own." },
	{ "debug.vr_throw_log", _config_boolean, "false", "HALO_VR_THROW_LOG", _environment_value, _platform_desktop,
		"Log each step of a grenade thrown with the left hand (vr.grenade_throw):\n"
		"the grip taken, the swing (or why not), the release's speed and\n"
		"direction, and the game's throw timed to it." },
	{ "debug.vr_melee_log", _config_boolean, "false", "HALO_VR_MELEE_LOG", _environment_value, _platform_desktop,
		"Log the right hand's swings that did not melee (vr.melee_gesture) too:\n"
		"how fast and far each went, and why it was none." },

	{ "debug.vr_test_weapon", _config_string, "\"\"", "HALO_VR_TEST_WEAPON", _environment_value, _platform_desktop,
		"Put a weapon in the first VR player's hand, for automated tests of the\n"
		"reload by hand: \"<text> <seconds>\", that many seconds into the level the\n"
		"player's weapons are taken and a new one is in hand, the first of the\n"
		"map's whose tag name has the text in it (\"shotgun 20\"); empty none." },
	{ "debug.vr_test_seat", _config_string, "\"\"", "HALO_VR_TEST_SEAT", _environment_value, _platform_desktop,
		"Seat the first VR player in the nearest vehicle's seat whose label has\n"
		"this text in it, as the action button does, and take them out later,\n"
		"logging the view's motion each frame, for automated tests:\n"
		"\"<label> <seconds in> [<seconds seated>]\" (\"gunner\" 5 10); empty none." },
	{ "debug.vr_test_death", _config_string, "\"\"", "HALO_VR_TEST_DEATH", _environment_value, _platform_desktop,
		"Kill the first VR player this many seconds after they first aim,\n"
		"once, and log the view's motion each frame until some seconds after\n"
		"they are back, for automated tests: \"<seconds> [kill|grenade|watch]\"\n"
		"(as the script's unit_kill does, by a frag grenade's blast before\n"
		"them, or killed and then watching the nearest living biped); empty\n"
		"none." },
	{ "debug.vr_test_grenades", _config_string, "\"\"", "HALO_VR_TEST_GRENADES", _environment_value,
		_platform_desktop,
		"Give the first VR player these grenades as they first aim, for tests of\n"
		"the grenade held in the hand: \"<frags> <plasma grenades>\"; empty none." },
	{ "debug.vr_test_finger", _config_string, "\"\"", "HALO_VR_TEST_FINGER", _environment_value, _platform_desktop,
		"The right index finger on the weapon's trigger instead of the weapon's own\n"
		"(vr_hands.c's trigger_fingers), for tests: \"<rest> <rest> <rest> <pull>\n"
		"<pull> <pull> [<travel> [<off> <off> <off>]]\", its curl at each joint\n"
		"from the knuckle at rest and how much more at a full pull (radians), how\n"
		"far back the trigger goes (meters), and its curl off the trigger; empty\n"
		"none." },
	{ "debug.vr_test_weapons", _config_string, "\"\"", "HALO_VR_TEST_WEAPONS", _environment_value, _platform_desktop,
		"Give the first player these weapons as the map starts, in place of their\n"
		"own, the first in hand, for automated tests of the scopes: \"<name>[,\n"
		"<name>]\", parts of the weapons' tag names (\"sniper rifle, pistol\");\n"
		"empty none." },
	{ "debug.vr_test_flip", _config_string, "\"\"", "HALO_VR_TEST_FLIP", _environment_value, _platform_desktop,
		"Overturn a vehicle before the first VR player 3 s after they first aim,\n"
		"once a map, the level's AI erased, for automated tests of the lift:\n"
		"\"<name> [roof|side|upright] [<meters ahead>]\", name a part of the\n"
		"vehicle's tag name (\"warthog\"), on its roof (by default) or side, or\n"
		"upright (to enter), its middle as far ahead as puts it within reach (by\n"
		"default); empty none." },
	{ "debug.vr_test_head_wall", _config_string, "\"\"", "HALO_VR_TEST_HEAD_WALL", _environment_value, _platform_desktop,
		"Put the first VR player's eye at \"<x> <y> <z>\" (world units) once they\n"
		"have been on foot 2 s, once, for automated tests of the head in a wall\n"
		"(vr.head_in_wall) with debug.vr_test_hands, which logs the test; with\n"
		"\" <x> <y>\" after it, turned to face that point (views from a known place)." },
	{ "debug.vr_test_grab", _config_string, "\"\"", "HALO_VR_TEST_GRAB", _environment_value, _platform_desktop,
		"Lay weapons on the ground before the first VR player 3 s after they\n"
		"first aim, once a map, the level's AI erased, for automated tests of\n"
		"the grab: \"weapon <name>[ @ <meters ahead> <meters right>][; weapon\n"
		"...]\", name a part of the weapon's tag name (\"plasma rifle\"), 0.5 m\n"
		"ahead and 0.15 m right by default; or \"control [<n> [<meters>]]\",\n"
		"stand them before the nth nearest control they could use, facing it,\n"
		"0.6 m from it by default (as a network game's host, flat, the last\n"
		"player, whose machine turns them to it); empty none." },
	{ "debug.vr_test_target", _config_string, "\"\"", "HALO_VR_TEST_TARGET", _environment_value, _platform_desktop,
		"Place a still biped before the first VR player 3 s after they first aim\n"
		"on foot (again 2 s after it dies), the level's AI erased, point the right\n"
		"controller held by debug.vr_test_hands at its middle, and log each hit\n"
		"on it, for automated tests of the aim: \"<meters ahead> [<meters right>\n"
		"[<name> [free|head]]][; <vehicle>]\", name a part of the biped's tag name\n"
		"(\"grunt\" if none; \"-\": none), head pointing at its head, free not\n"
		"pointing; after a ';', seated in a vehicle whose tag's name has that in\n"
		"it (\"c gun turret\"); empty none." },
	{ "debug.vr_test_shake", _config_string, "\"\"", "HALO_VR_TEST_SHAKE", _environment_value, _platform_desktop,
		"Shake the controllers as a hand does, for automated tests of the aim\n"
		"steadied while zoomed: \"<degrees> [<millimetres>]\", the right\n"
		"controller turned at random by this much (RMS, half a slow wander, half a\n"
		"9 Hz tremor), both moved by this much; empty none." },
	{ "debug.vr_aim_log", _config_boolean, "false", "HALO_VR_AIM_LOG", _environment_value, _platform_desktop,
		"Log the controller's aim once a tick: where its line meets the world,\n"
		"how far the game's aim is turned to meet it there from the game's eye,\n"
		"how far from that point the unit's aim passes, whether the reticle is\n"
		"red, and the aim assist's target; with debug.vr_test_hands, the controller's direction and the\n"
		"aim's, steadied, each frame." },
	{ "debug.vr_audio_log", _config_boolean, "false", "HALO_VR_AUDIO_LOG", _environment_value, _platform_desktop,
		"Log, each VR frame, where the sounds were heard from (the listener: its\n"
		"yaw, pitch, roll and place) against the head the frame was drawn from,\n"
		"and the game's camera; and each tick debug.vr_test_sound's obstruction\n"
		"and occlusion, and whether they were judged from the head." },
	{ "debug.vr_test_sound", _config_string, "\"\"", "HALO_VR_TEST_SOUND", _environment_value, _platform_desktop,
		"Play a sound of the map's at a point held in the world, for automated\n"
		"tests of the listener: \"<text> <seconds>[ <distance> <degrees>]\", the\n"
		"first sound whose tag name has the text in it, again every so many\n"
		"seconds, so many world units (2) from the player's eye (placed again\n"
		"if it is carried a tenth of a unit away), turned so many degrees left\n"
		"of the view's heading (0: ahead); empty none." },
#endif
	{ "debug.world_proxies_view", _config_boolean, "false", "HALO_WORLD_PROXIES_VIEW", _environment_value,
		_platform_all,
		"With display.ambient_occlusion \"world\", the objects' occluding shapes\n"
		"(spheres, capsules, boxes) drawn as wireframes over them." },
	{ "debug.world_ao_view", _config_boolean, "false", "HALO_WORLD_AO_VIEW", _environment_value, _platform_all,
		"With display.ambient_occlusion \"world\", the surfaces it shades drawn as\n"
		"its occlusion alone, in grey." },
	{ "debug.motion_vectors", _config_boolean, "false", "HALO_MOTION_VECTORS", _environment_value, _platform_all,
		"With display.temporal_aa on, each pixel's motion since the frame before\n"
		"drawn over the 3D view as colour: grey still, red to the right, green\n"
		"downward, full at 8 pixels a frame." },
	{ "debug.world_ao_inline", _config_boolean, "false", "HALO_WORLD_AO_INLINE", _environment_value, _platform_all,
		"With display.ambient_occlusion \"world\", each surface finds its own\n"
		"occlusion as it draws (as before it was found once a pixel), to compare." },
	{ "debug.world_ao_full_resolution", _config_boolean, "false", "HALO_WORLD_AO_FULL_RESOLUTION", _environment_value,
		_platform_all,
		"With display.ambient_occlusion \"world\", its occlusion found at every\n"
		"pixel, not at a quarter of them (one a 2x2 block, upsampled), to compare." },
	{ "debug.world_ao_test", _config_string, "\"\"", "HALO_WORLD_AO_TEST", _environment_value, _platform_all,
		"With display.ambient_occlusion \"world\", a made-up field and shapes in\n"
		"place of the level's and the objects' (docs/world-ao.md, \"D. Shading\"):\n"
		"\"plane nx ny nz d; sphere x y z r; capsule ax ay az bx by bz r; box x y z\n"
		"ex ey ez\" (\"\": none)." },
	{ "debug.null_renderer", _config_boolean, "false", "HALO_NULL_RENDERER", _environment_set_is_true, _platform_all,
		"Run without a window, drawing nothing: a frame a step of the game's\n"
		"clock (game.sim_rate), not as many as it can." },
	{ "debug.no_clipboard", _config_boolean, "false", "HALO_NO_CLIPBOARD", _environment_set_is_true, _platform_all,
		"Leave the clipboard alone (tests and tools): no invite link is put on\n"
		"it, and none found there is joined, as with debug.null_renderer,\n"
		"debug.test_input, debug.fixed_step, debug.network_test or\n"
		"debug.exit_after." },
	{ "display.prepare_shaders", _config_boolean, "true", "HALO_PREPARE_SHADERS", _environment_value, _platform_all,
		"Make a map's shaders and pipelines while it loads, so that none is made\n"
		"in play: its first frame (and each structure's) drawn first, unseen,\n"
		"through every shader its tags hold, in each way the game draws them;\n"
		"false makes each the first time a draw needs it, which the draw waits for." },
	{ "debug.load_trace", _config_boolean, "false", "HALO_LOAD_TRACE", _environment_value, _platform_all,
		"Log map loading checkpoints with monotonic wall, thread and process CPU seconds." },
	{ "debug.render_manifest", _config_string, "\"\"", "HALO_RENDER_MANIFEST", _environment_value, _platform_all,
		"Record the shaders and pipelines the game draws with into this file (each\n"
		"new one added to it), for the renderer's manifest\n"
		"(port/assets/render/README.md); empty for none." },
	{ "debug.render_marks", _config_boolean, "false", "HALO_RENDER_MARKS", _environment_set_is_true, _platform_all,
		"Tell the renderer's command stream what each draw belongs to (the\n"
		"camera of each window, and each run of draws' owner: an object, the\n"
		"structure's shader, an effect, the HUD, a menu widget, text), for the\n"
		"inspector's replay of a recording (HALO_RENDER_RECORD; port/macos/README.md).\n"
		"The backends draw nothing for them; off, nothing is sent." },
	{ "debug.retained_draws", _config_boolean, "true", "HALO_RETAINED_DRAWS", _environment_value, _platform_all,
		"Keep each draw's preparation (its textures' description and its\n"
		"pipeline) and use it again for a later draw made from the same states,\n"
		"program, textures and targets: a model's parts drawn for each player,\n"
		"a run of decals. The pictures the same. HALO_RETAINED_DRAWS=0 prepares\n"
		"every draw as before." },
	{ "debug.retained_draws_verify", _config_boolean, "false", "HALO_RETAINED_DRAWS_VERIFY", _environment_set_is_true,
		_platform_all,
		"Prepare each draw debug.retained_draws would find kept anyway, and log\n"
		"where the kept preparation differs (and a state written past its\n"
		"setters). For checking debug.retained_draws." },
	{ "debug.gpu_validation", _config_boolean, "false", "HALO_GPU_VALIDATION", _environment_set_is_true, _platform_all,
		"Report the graphics API's errors in the log: Vulkan's validation layers\n"
		"(which must be installed)." },
	{ "debug.gl_debug", _config_boolean, "false", "HALO_GL_DEBUG", _environment_set_is_true, _platform_desktop,
		"Deprecated: gpu_validation's old name, which turns it on too." },
	{ "debug.vulkan_present_mode", _config_string, "\"\"", "HALO_VULKAN_PRESENT_MODE", _environment_value,
		_platform_all,
		"The Vulkan swapchain's present mode, to measure each (PresentMon): \"immediate\",\n"
		"\"mailbox\", \"fifo\" or \"fifo_relaxed\"; empty, the game's own choice (FIFO\n"
		"with vsync, else mailbox, else immediate). One the surface does not have\n"
		"is the game's choice, as the log says." },
	{ "debug.vulkan_push_textures", _config_boolean, "false", "HALO_VULKAN_PUSH_TEXTURES", _environment_set_is_true,
		_platform_all,
		"Vulkan: each draw's textures pushed into the command buffer\n"
		"(VK_KHR_push_descriptor, where the device has it) rather than kept as\n"
		"descriptor sets. The pictures are the same; to measure the CPU's time\n"
		"per frame against the kept sets." },
	{ "debug.vulkan_bar_uploads", _config_boolean, "true", "HALO_VULKAN_BAR_UPLOADS", _environment_value,
		_platform_all,
		"Vulkan: the stream's upload ring and the mirror's segments, which the CPU\n"
		"writes and the GPU reads every frame, in the GPU's own memory the CPU can\n"
		"write (a heap over 2 GB: resizable BAR) rather than the host's. On by\n"
		"default; not on an integrated GPU, whose memory is the host's, nor where\n"
		"there is no such heap. The log says which." },
	{ "debug.skip_cinematics", _config_boolean, "false", "HALO_SKIP_CINEMATICS", _environment_set_is_true, _platform_all,
		"Skip each cinematic in a local game: as the skip button does where it can\n"
		"be skipped, else run at sixteen times its speed (a test reaches play in\n"
		"seconds)." },
	{ "debug.menu_pictures", _config_boolean, "false", "HALO_DEBUG_MENU_PICTURES", _environment_set_is_true,
		_platform_desktop,
		"Prepare the menus' pictures (display.menu_pictures) even in a run that\n"
		"nobody watches (debug.hidden_window, exit_after, fixed_step, test_input,\n"
		"network_test, menu_open, telnet_console, screenshot_every, load_trace),\n"
		"for tests." },
	{ "debug.menu_open", _config_string, "\"\"", "HALO_MENU_OPEN", _environment_value, _platform_all,
		"Start on this screen of the menus (port/assets/menus) instead of the main\n"
		"menu, a player profile being edited; empty for the main menu." },
	{ "debug.controller_layout_guid", _config_string, "\"\"", "HALO_CONTROLLER_LAYOUT_GUID", _environment_value,
		_platform_all,
		"Controller Layout describes the controller of this SDL GUID (32 hex\n"
		"digits) while the player has none connected: for tests and pictures.\n"
		"Empty for none." },
	{ "debug.menu_layout", _config_string, "\"\"", "HALO_MENU_LAYOUT", _environment_value, _platform_all,
		"Write the open menu screen's geometry to this file (in the data root) as\n"
		"JSON, every 30th frame of the menus: each widget's box, each text's box,\n"
		"clip and drawn extent, the button glyphs drawn and the pointer's targets\n"
		"(port/linux/game/menu_layout.c), for tools/menu_gallery.py's layout\n"
		"checks; empty for none." },
	{ "debug.menu_tour", _config_string, "\"\"", "HALO_MENU_TOUR", _environment_value, _platform_all,
		"Walk the menu screens this file (in the data root) lists, one a line\n"
		"(main_menu/settings_select/...), once the menus are up: each opened\n"
		"alone, shown for debug.menu_tour_frames frames, its layout written to\n"
		"tour/<n>.json in the data root and its picture to\n"
		"debug.screenshot_directory's tour-<n>.bmp; then quit\n"
		"(port/linux/game/menu_tour.c, tools/menu_gallery.py). Empty for none." },
	{ "debug.menu_tour_frames", _config_integer, "12", "HALO_MENU_TOUR_FRAMES", _environment_value, _platform_all,
		"The frames debug.menu_tour shows each screen for before it is taken." },
	{ "debug.menu_studio", _config_string, "\"\"", "HALO_MENU_STUDIO", _environment_value, _platform_desktop,
		"The menu studio, for working on the menus: start on this screen of them\n"
		"(main_menu/settings_select/..., as debug.menu_open; \"main_menu/main_menu\"\n"
		"for the main menu), reload it within a second of its files changing\n"
		"(debug.menu_files' folder, or the menus folder), where it was, and take\n"
		"F3 (the input: keyboard, controller, touch), F4 (the window's shape:\n"
		"16:9, 16:10, a phone's 20:9, 4:3, 21:9), F5 (every label longer), F6\n"
		"(each widget's box, and the layout checks' problems) and F7 (reload)\n"
		"(port/linux/game/menu_studio.c). Empty for none." },
	{ "debug.menu_notes", _config_string, "\"\"", "HALO_MENU_NOTES", _environment_value, _platform_desktop,
		"The menu studio's notes file (F9: a note on a widget or a screen), a\n"
		"JSON line a note, its pictures in a menu_notes folder beside it. Empty:\n"
		"<tree>/build/menu_notes.jsonl where debug.menu_files is a tree's\n"
		"port/assets/menus, else menu_notes.jsonl beside config.toml\n"
		"(tools/menu_notes.py lists them)." },
	{ "debug.menu_files", _config_string, "\"\"", "HALO_MENU_FILES", _environment_value, _platform_desktop,
		"A folder of menu files read in place of the menus folder beside\n"
		"config.toml (a source tree's port/assets/menus, for the menu studio);\n"
		"empty for that folder." },
	{ "debug.menu_screens", _config_string, "\"\"", "HALO_MENU_SCREENS", _environment_value, _platform_desktop,
		"A folder of the menus' hand-written screens (a source tree's\n"
		"port/assets/menus/screens) watched while the game runs: a screen file\n"
		"changed there is read again and its screen, if open, made again, a\n"
		"file with a problem logged and the screen kept as it was\n"
		"(docs/menu_screens.md). Empty: debug.menu_files' screens folder, if\n"
		"that is set, else none." },
	{ "debug.discord_socket", _config_string, "\"\"", "HALO_DISCORD_SOCKET", _environment_value, _platform_desktop,
		"The Discord client's socket (on Windows its pipe) to connect to, and no\n"
		"other: a test's stand-in for Discord. Empty: Discord's own." },
	{ "debug.matchmaking", _config_string, "\"\"", "HALO_MATCHMAKING", _environment_value, _platform_all,
		"Search the matchmaking playlist of this name (\"Team Slayer\") or number\n"
		"(1 up) once the main menu is up, as its row on the Matchmaking screen\n"
		"does, for a test (port/linux/game/matchmaking.c): a player of no profile\n"
		"joins its game." },
	{ "debug.matchmaking_host", _config_string, "\"\"", "HALO_MATCHMAKING_HOST", _environment_value, _platform_all,
		"How well this machine tells its party it can host a matchmaking game,\n"
		"for a test: \"strict\" (its network's NAT strict) or \"open\"; empty: as\n"
		"its network is. Set, a player of no profile hosts the game." },
	{ "debug.friends_folder", _config_string, "\"\"", "HALO_FRIENDS_FOLDER", _environment_value, _platform_all,
		"Keep friends.txt (the friends, the friend key) in this folder, not the\n"
		"player profile's: a test's copies of the game, which have no profile;\n"
		"empty for the profile's." },
	{ "debug.friends", _config_string, "\"\"", "HALO_FRIENDS", _environment_value, _platform_all,
		"Friends' actions a test takes at a second after the start:\n"
		"\"<second> <action> [<friend code>]|...\", the actions add, accept\n"
		"(every request), ignore (every request), remove, block, invite, join\n"
		"(the code's friend), accept_invite, share and hide (friends.share_status),\n"
		"list (the list logged) and show (the Friends screen's row of this number\n"
		"chosen); a code is its text, or \"@\" and another's friends.txt; empty for\n"
		"none." },
	{ "debug.party", _config_string, "\"\"", "HALO_PARTY", _environment_value, _platform_all,
		"Join this party's link at the start, or lead its party (\"lead:\" before\n"
		"the link): several copies of the game in one party, in a test; empty\n"
		"for none." },
	{ "debug.gpu_stats", _config_boolean, "false", "HALO_GPU_STATS", _environment_set_is_true, _platform_all,
		"Log the renderer's draw counts once a second (with Vulkan, also its\n"
		"submissions, passes, clears and pipelines every 600 frames)." },
	{ "debug.gpu_trace_frame", _config_integer, "-1", "HALO_GPU_TRACE", _environment_value, _platform_all,
		"Log every draw of this frame; -1 none." },
	{ "debug.gpu_trace_constants", _config_boolean, "false", "HALO_GPU_TRACE_CONSTANTS", _environment_set_is_true, _platform_all,
		"With gpu_trace_frame, also the vertex shader constants." },
	{ "debug.gpu_skip_vertex_shaders", _config_string, "\"\"", "HALO_GPU_SKIP_VS", _environment_value, _platform_all,
		"Comma-separated ids of vertex shaders not to draw with." },
	{ "debug.gpu_dump_shaders", _config_string, "\"\"", "HALO_GPU_DUMP_SHADERS", _environment_value, _platform_all,
		"A folder to write the generated shaders to (Vulkan's SPIR-V); empty\n"
		"none." },
	{ "debug.dynamic_lights_look", _config_string, "\"\"", "HALO_DYNAMIC_LIGHTS_LOOK", _environment_value, _platform_all,
		"The enhanced dynamic lights' look, for tuning it: up to eight numbers,\n"
		"the lights' brightness, core, spill past white and wrap on models, the\n"
		"glow's size (of the light's radius), brightness, softness (world\n"
		"units) and least size; empty: the defaults." },
	{ "debug.dynamic_lights_log", _config_boolean, "false", "HALO_DYNAMIC_LIGHTS_LOG", _environment_value, _platform_all,
		"Log where the first projectile's light is drawn each frame (the\n"
		"enhanced dynamic lights)." },
	{ "debug.audio_propagation_key", _config_boolean, "false", "HALO_AUDIO_PROPAGATION_KEY", _environment_value,
		_platform_all,
		"Scroll Lock switches audio.propagation between \"xbox\", \"enhanced\" and\n"
		"\"inhouse\" for the run (not saved), to compare them while playing; the\n"
		"switch is logged." },
	{ "debug.doors_pass_light", _config_boolean, "false", "HALO_DOORS_PASS_LIGHT", _environment_value, _platform_all,
		"Leave the closed doors' portals open to the dynamic lights, as the game\n"
		"did: a light behind a closed door lights the near side (for comparing)." },
	{ "debug.world_scene_log", _config_boolean, "false", "HALO_WORLD_SCENE_LOG", _environment_value, _platform_all,
		"With display.ambient_occlusion \"world\", log the world scene's counts\n"
		"(the level's triangles, the objects drawn, the lights) now and then." },
	{ "debug.rt_render_geometry", _config_string, "\"auto\"", "HALO_RT_RENDER_GEOMETRY", _environment_value,
		_platform_all,
		"With display.ambient_occlusion or display.shadows \"ray_traced\", what\n"
		"the rays hit: \"auto\", with display.ray_traced_lighting, the level and\n"
		"objects as they are drawn (their render triangles, cutouts tested by\n"
		"their alpha), their collision geometry only until the render mesh is\n"
		"made or past this GPU's memory budget, and without it the collision\n"
		"geometry; \"on\" as drawn whatever the budget; \"off\" the collision\n"
		"geometry alone (docs/rt-plan/1-geometry.md)." },
	{ "debug.world_scene_dump", _config_boolean, "false", "HALO_WORLD_SCENE_DUMP", _environment_value, _platform_all,
		"With display.ambient_occlusion \"world\", write each level BSP's\n"
		"collision triangles to the data folder as it loads, to look at in a\n"
		"mesh viewer: world_scene_<map>_bsp<n>.obj." },
	{ "debug.gpu_debug_expression", _config_string, "\"\"", "HALO_GPU_DEBUG_EXPR", _environment_value, _platform_all,
		"Metal only, not Vulkan's SPIR-V: an expression (MSL) every pixel shader\n"
		"shows instead of its result." },
	{ "debug.gpu_debug_texture0", _config_boolean, "false", "HALO_GPU_DEBUG_T0", _environment_set_is_true, _platform_all,
		"Pixel shaders show their first texture." },
	{ "debug.gpu_debug_flat", _config_boolean, "false", "HALO_GPU_DEBUG_FLAT", _environment_set_is_true, _platform_all,
		"Pixel shaders show their vertex color." },
	{ "debug.screenshot_directory", _config_string, "\"\"", "HALO_SCREENSHOT_DIR", _environment_value, _platform_all,
		"A folder to save frames to (with screenshot_every); empty none." },
	{ "debug.screenshot_every", _config_integer, "0", "HALO_SCREENSHOT_EVERY", _environment_value, _platform_all,
		"Save every this many frames to screenshot_directory; 0 none." },
	{ "debug.screenshot_stream", _config_string, "\"\"", "HALO_SCREENSHOT_STREAM", _environment_value, _platform_all,
		"With screenshot_every, a file (a pipe an encoder reads) each frame's\n"
		"pixels go to instead of screenshot_directory's BMPs: BGRA, the top row\n"
		"first, no header; empty none." },
	{ "debug.screenshot_from", _config_real, "0.0", "HALO_SCREENSHOT_FROM", _environment_value, _platform_all,
		"With screenshot_every, save from this many seconds of the scenario's\n"
		"simulation (debug.trace's clock); 0 from the first frame." },
	{ "debug.screenshot_until", _config_real, "0.0", "HALO_SCREENSHOT_UNTIL", _environment_value, _platform_all,
		"With screenshot_every, save until this many seconds of the scenario's\n"
		"simulation; 0 to the last frame." },
	{ "debug.screenshot_at", _config_string, "\"\"", "HALO_SCREENSHOT_AT", _environment_value, _platform_all,
		"Seconds of the scenario's simulation, separated by commas: the first\n"
		"frame at or after each saved to screenshot_directory as at<n>.bmp (n\n"
		"from 0, in the list's order); a last \"quit\" ends the game once\n"
		"they are saved; empty none." },
	{ "debug.screenshot_halves", _config_boolean, "false", "HALO_SCREENSHOT_HALVES", _environment_set_is_true,
		_platform_all, "With display.hdr drawing: each frame saved to screenshot_directory\n"
		"also as its half floats (<name>.rgba16f), and the 3D view left as\n"
		"drawn, not tone mapped, so its light past white is kept." },
	{ "debug.texture_dump_directory", _config_string, "\"\"", "HALO_TEXTURE_DUMP", _environment_value, _platform_all,
		"A folder to write every texture to as it is uploaded; empty none." },
	{ "debug.sample_seconds", _config_real, "0.0", "HALO_SAMPLE", _environment_value, _platform_android | _platform_guest,
		"Log where every game thread is this often, in seconds (read by the\n"
		"host, port/android/host/host_debug.c); 0 never." },
	{ "debug.stall_ms", _config_real, "100.0", "HALO_STALL_MS", _environment_value, _platform_android | _platform_guest,
		"When the game goes this many milliseconds without a frame, log where\n"
		"its thread and the render thread were (sampled from that moment on,\n"
		"every eighth of it, 1 to 10 ms, while it lasts) and the work in\n"
		"progress, once the frame comes; and count such frames. Never less than\n"
		"twice the recent frames' time (1: each frame twice as long as the\n"
		"others). Read by the host (port/android/host/host_stall.c); 0 never." },
	{ "debug.demo_perf_log", _config_boolean, "false", "HALO_DEMO_PERF_LOG", _environment_value, _platform_all,
		"Beside each demo recorded, write a performance log, demos/<name>.perf:\n"
		"a line for each frame with the demo's tick, the frame's, the game\n"
		"thread's CPU, the GPU's, the render thread's and the wait's\n"
		"microseconds; stalls, loads and pipelines built as events; and a\n"
		"summary every 10 seconds (the average, 1% and 0.1% lows). The demo\n"
		"itself is unchanged (port/linux/src/report.c; tools/demo_info.py\n"
		"--perf joins them)." },
	{ "debug.agent_link", _config_boolean, "false", "HALO_AGENT_LINK", _environment_set_is_true, _platform_desktop,
		"Developers: a script on this machine (tools/rig/agent-link) messages\n"
		"the player through agent/inbox.jsonl in the data root, shown as chat\n"
		"lines of \"Claude\"; F5, F6 and F7 pick a message's choices, T types a\n"
		"reply (in a network game's chat, a line starting \"@claude\"), and the\n"
		"answers and F8's reports go to agent/outbox.jsonl. The script can also\n"
		"tune the ray-traced lighting live: set or unset its HALO_LT_* and\n"
		"HALO_LT2_* settings (read again from the next frame), offer an A/B\n"
		"whose F5, F6 and F7 each apply a set of them, and reload the light\n"
		"passes' kernels from a folder of SPIR-V (tools/rig/README.md). Files\n"
		"only: no network (port/linux/src/agent_link.c)." },
	{ "debug.timings", _config_boolean, "false", "HALO_TIMINGS", _environment_value, _platform_all,
		"Time the game's CPU sections (the original's profile_enter sections\n"
		"and the port's: input, AI, objects, effects, scripts, present...) from\n"
		"the next frame on, and show the busiest, the counts of objects,\n"
		"effects, particles and pipelines and, with Vulkan, each setting's\n"
		"passes on the GPU in the performance overlay's detailed view. Off,\n"
		"nothing is timed. With Vulkan it times the passes every 10 frames\n"
		"from the next frame on, where debug.pass_times is 0." },
	{ "debug.pass_times", _config_integer, "0", "HALO_PASS_TIMES", _environment_value, _platform_all,
		"Every this many frames, time each of the frame's passes on the GPU and\n"
		"log, every 30 timed frames, each kind of pass's milliseconds a frame and\n"
		"share of the GPU's time (the shares hold whatever clock the GPU runs\n"
		"at); 0 never. The Vulkan builds; read by the host from the file\n"
		"(port/android/host/host_common.c)." },
	{ "debug.kernel_times", _config_integer, "0", "HALO_KERNEL_TIMES", _environment_value, _platform_all,
		"Every this many frames, time each unit of the frame's GPU work on its\n"
		"own (each kernel launched, a pass's draws of each kind or category,\n"
		"the ray-traced scene's builds, each setting's work) and log, every 30\n"
		"timed frames, each one's milliseconds and count a frame and their total\n"
		"against the frame's GPU time (tools/kernel_times.py reads them); 0\n"
		"never. The Vulkan builds; read by the host from the file\n"
		"(port/android/host/host_common.c)." },
	{ "debug.memory_watch", _config_boolean, "true", "HALO_MEMORY_WATCH", _environment_value, _platform_android | _platform_guest,
		"Notice the game's writes to cached textures and vertices by page\n"
		"protection; false compares page contents once a frame instead, which is\n"
		"slower. Under ARM translation (the x86 emulator) the app always compares\n"
		"contents. Read by the host from the file (port/android/host/host_common.c)." },
#ifdef HALO_PROFILE
	{ "debug.profile_record", _config_boolean, "false", "HALO_PROFILE_RECORD", _environment_value, _platform_all,
		"Record a profile with no command (configure.py --profile builds): from\n"
		"when profile_record_when says until profile_stop, a map change or the\n"
		"end, into numbered part files in the data folder's profiles folder\n"
		"(tools/net_report.py reads it)." },
	{ "debug.profile_record_when", _config_string, "\"start\"", "HALO_PROFILE_RECORD_WHEN", _environment_value,
		_platform_all,
		"\"start\": from the first frame until the first map change; \"game\":\n"
		"each game that is not the main menu, a recording each, until its map\n"
		"goes." },
	{ "debug.profile_memory", _config_integer, "256", "HALO_PROFILE_MEMORY", _environment_value, _platform_all,
		"Megabytes a recording keeps in memory, 4 to 1024: two halves, each\n"
		"written out as a part when it fills." },
#endif
};

#define NUMBER_OF_CONFIG_SETTINGS (sizeof(config_settings) / sizeof(config_settings[0]))

#ifdef HALO_ANDROID
#define CONFIG_BUILD_PLATFORM _platform_android
#elif defined(HALO_WINDOWS)
/* (the Windows build: a guest, tools/windows_build.py) */
#define CONFIG_BUILD_PLATFORM (_platform_desktop | _platform_windows | _platform_guest)
#elif defined(HALO_IOS)
#define CONFIG_BUILD_PLATFORM (_platform_desktop | _platform_guest | _platform_ios)
#elif defined(HALO_GUEST)
#define CONFIG_BUILD_PLATFORM (_platform_desktop | _platform_guest)
#else
#define CONFIG_BUILD_PLATFORM _platform_desktop
#endif

/* a dedicated server (server.enabled, --server, HALO_SERVER: decided as the
file is read): its settings are written into the file too */
static int config_server_mode;
/* a run that only answers its command line (--version...): nothing written */
static int config_answer_only;
/* halo --probe [<invite>]: a list site's look at a game (network_test.c's
"probe"), headless */
static int config_probe_mode;
#define CONFIG_PLATFORM (CONFIG_BUILD_PLATFORM | (config_server_mode ? _platform_server : 0))

struct config_value
{
	int boolean;
	long integer;
	double real;
	char *string;
};

static struct config_value config_values[NUMBER_OF_CONFIG_SETTINGS];
/* whether the player has set each: in the file (not commented out), by its
variable or by config_write; display.graphics chooses the others it covers
(config_graphics_apply) */
static unsigned char config_set[NUMBER_OF_CONFIG_SETTINGS];
/* whether its environment variable sets it for this run: it wins over a
player profile's own value too (config_player_read) */
static unsigned char config_pinned[NUMBER_OF_CONFIG_SETTINGS];
static int config_loaded = 0;
static pthread_mutex_t config_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---------- the command line */

#ifndef HALO_ANDROID
/* whether the command line has the argument name ("--server"), and with
value, the one after it (or after "=": --config=<path>) */
static int config_argument(const char *name, char *value, size_t size)
{
	char text[1024];
	size_t length = strlen(name);
	int index;

	for (index = 1; posix_command_line_argument(index, text, (posix_ulong)sizeof(text)); index++)
	{
		if (!strcmp(text, name))
			return !value || posix_command_line_argument(index + 1, value, (posix_ulong)size);
		if (value && !strncmp(text, name, length) && text[length] == '=')
		{
			snprintf(value, size, "%s", text + length + 1);
			return 1;
		}
	}
	return 0;
}
#endif

/* the value after a command line argument (halo --demo <file>), for the
game's port code: whether it was there */
int config_command_line_value(const char *name, char *value, unsigned long size)
{
#ifndef HALO_ANDROID
	if (size)
		value[0] = 0;
	return config_argument(name, value, (size_t)size) && value[0];
#else
	(void)name;
	if (size)
		value[0] = 0;
	return 0;
#endif
}

/* whether the command line has the argument (halo --bot-control), for the
game's port code */
int config_command_line_flag(const char *name)
{
#ifndef HALO_ANDROID
	return config_argument(name, NULL, 0);
#else
	(void)name;
	return 0;
#endif
}

/* ---------- the file */

static void config_path(char *path, size_t size)
{
#ifdef HALO_ANDROID
	/* the data folder, which the app names (port/android/host/host_main.c) */
	const char *root = getenv("HALO_DATA_ROOT");

	snprintf(path, size, "%s/config.toml", root && *root ? root : ".");
#else
	/* HALO_CONFIG_FILE or --config <path> (a dedicated server's instance's
	own), else the build's own place */
	const char *file = getenv("HALO_CONFIG_FILE");

	if (file && *file)
	{
		snprintf(path, size, "%s", file);
		return;
	}
	if (config_argument("--config", path, size) && *path)
		return;
#endif
#ifdef HALO_ANDROID
#elif defined(HALO_WINDOWS)
	{
		/* the executable's folder, with its separator */
		const char *base = SDL_GetBasePath();

		snprintf(path, size, "%sconfig.toml", base ? base : "");
	}
#elif defined(HALO_MACOS)
	/* the macOS app's settings folder in Application Support, as the host
	gives it for SDL's base path (port/linux/host/host_desktop.c: its bundle
	is read-only), or the executable's folder */
	const char *base = SDL_GetBasePath();

	snprintf(path, size, "%sconfig.toml", base ? base : "");
#else
	/* the game's folder (the release's root, or the executable's folder),
	or ~/.config/halo-linux when the game is installed (install_layout.c) */
	snprintf(path, size, "%sconfig.toml", install_config_folder());
#endif
}

/* the whole file, NUL terminated, or NULL; free() it */
static char *config_read_file(const char *path, size_t *size)
{
#ifdef HALO_GUEST
	FILE *file = fopen(path, "rb");
	char *text = NULL;
	long length;

	if (!file)
		return NULL;
	if (fseek(file, 0, SEEK_END) == 0 && (length = ftell(file)) >= 0 && fseek(file, 0, SEEK_SET) == 0)
	{
		text = malloc((size_t)length + 1);
		if (text && fread(text, 1, (size_t)length, file) == (size_t)length)
		{
			text[length] = 0;
			*size = (size_t)length;
		}
		else
		{
			free(text);
			text = NULL;
		}
	}
	fclose(file);
	return text;
#else
	/* SDL's, for UTF-8 paths on Windows */
	void *data = SDL_LoadFile(path, size);
	char *text;

	if (!data)
		return NULL;
	text = malloc(*size + 1);
	if (text)
	{
		memcpy(text, data, *size);
		text[*size] = 0;
	}
	SDL_free(data);
	return text;
#endif
}

/* why the last write failed, as errno had it (0: not known): GOAT Settings
names the cause (goat_notice.inc's goat_notice_not_saved_help) */
static int config_write_errno;

int config_write_error(void)
{
	return config_write_errno;
}

/* the settings this start carried over from an older version's file, as
config_migrate and its kind log them: GOAT Settings names them and why, once
(goat_settings.inc's goat_notice_migrated): one entry a setting, the first
change named; past the most kept, a count */
#define CONFIG_MAXIMUM_MIGRATIONS 8
static struct
{
	char name[64];
	char why[80];
} config_migrations[CONFIG_MAXIMUM_MIGRATIONS];
static int config_migration_count, config_migrations_more;

static void config_note_migration(const char *name, const char *why)
{
	int index;

	for (index = 0; index < config_migration_count; index++)
	{
		if (!strcmp(config_migrations[index].name, name))
			return;
	}
	if (config_migration_count >= CONFIG_MAXIMUM_MIGRATIONS)
	{
		config_migrations_more++;
		return;
	}
	snprintf(config_migrations[config_migration_count].name, sizeof(config_migrations[0].name), "%s", name);
	snprintf(config_migrations[config_migration_count].why, sizeof(config_migrations[0].why), "%s", why);
	config_migration_count++;
}

int config_migrations_total(void)
{
	return config_migration_count + config_migrations_more;
}

int config_migration(int index, const char **name, const char **why)
{
	if (index < 0 || index >= config_migration_count)
		return 0;
	*name = config_migrations[index].name;
	*why = config_migrations[index].why;
	return 1;
}

/* the whole file goes to "<path>.new", which is renamed over the old one
once it is complete: a write cut short (a full disk, a crash, a lost power)
leaves the last good file, not part of one (browser_favorites.c's file_write
does the same) */
static int config_write_file(const char *path, const char *text)
{
	char temporary[1104];
	int written;
#ifdef HALO_GUEST
	FILE *file;
#endif

	config_write_errno = 0;
	errno = 0;
	if (snprintf(temporary, sizeof(temporary), "%s.new", path) >= (int)sizeof(temporary))
	{
		config_write_errno = ENAMETOOLONG;
		return 0;
	}
#ifdef HALO_GUEST
	file = fopen(temporary, "wb");
	if (!file)
	{
		config_write_errno = errno;
		return 0;
	}
	written = fwrite(text, 1, strlen(text), file) == strlen(text);
	if (!written)
		config_write_errno = errno;
	if (fclose(file) != 0 && written)
	{
		config_write_errno = errno;
		written = 0;
	}
#if !defined(HALO_ANDROID) && !defined(HALO_IOS)
	/* (a dedicated server's holds its passwords: its user's to read alone,
	before it takes the file's name; the apps have none: server_mode.h's
	HALO_SERVER_BUILD) */
	if (written && config_server_mode)
		posix_server_private_file(temporary);
#endif
	if (written && rename(temporary, path) != 0)
	{
		config_write_errno = errno;
		written = 0;
	}
	if (!written)
		remove(temporary);
#else
	written = SDL_SaveFile(temporary, text, strlen(text));
	if (!written)
		config_write_errno = errno;
#if !defined(HALO_ANDROID)
	/* (a dedicated server's holds its passwords: its user's to read alone) */
	if (written && config_server_mode)
		posix_server_private_file(temporary);
#endif
	if (written && !SDL_RenamePath(temporary, path))
	{
		config_write_errno = errno;
		written = 0;
	}
	if (!written)
		SDL_RemovePath(temporary);
#endif
	return written;
}

/* in the file's head: a setting the player has not set is written
commented out at its default, so that a newer version's default reaches it
(config_append_setting); a file without this note was written by an older
version, which wrote them as values (config_migrate) */
#define CONFIG_DEFAULTS_MARK "is at its default"
#define CONFIG_DEFAULTS_NOTE \
	"# A setting commented out (\"# key = value\") " CONFIG_DEFAULTS_MARK ", which a\n" \
	"# newer version may change: take the \"# \" out to keep a value of your own.\n"

/* the defaults the older versions wrote into the file as values, which a
file without CONFIG_DEFAULTS_NOTE has though the player never chose them:
there, they become the setting's commented default (config_migrate) */
static const struct
{
	const char *name;
	const char *old_default;
} config_old_defaults[] =
{
#ifdef HALO_VR
	/* (before "arms" was the default) */
	{ "vr.hands", "\"floating\"" },
#endif
	{ NULL, NULL },
};

/* the words a setting took in an older version that this one has no more:
read as the word in their place (config_renamed_word: the file's and the
environment's), and written so in the file as it is read
(config_migrate_words) */
static const struct
{
	const char *name;
	const char *old_word, *word;
} config_renamed_words[] =
{
	/* (the ambient occlusion found on the screen, gone: the world's in its
	place) */
	{ "display.ambient_occlusion", "subtle", "world" },
	{ "display.ambient_occlusion", "strong", "world" },
	/* (the gyroscope's smoothing on or off: a strength now, on's the
	medium one; a file's true or false read as these words too) */
	{ "input.gyro_smoothing", "true", "medium" },
	{ "input.gyro_smoothing", "false", "off" },
	/* (MSAA's 8 samples, gone: twice 4x's work for edges no smoother to
	see, where SMAA or a temporal technique does better for less) */
	{ "display.anti_aliasing", "msaa8x", "msaa4x" },
	/* (the ray-traced scene's render geometry a switch, off by default:
	"auto" now, a file's or the environment's true or false read as on or
	off) */
	{ "debug.rt_render_geometry", "true", "on" },
	{ "debug.rt_render_geometry", "false", "off" },
	{ "debug.rt_render_geometry", "1", "on" },
	{ "debug.rt_render_geometry", "0", "off" },
	{ NULL, NULL, NULL },
};

/* the settings an older version had that this one has not: read without a
word in the log (config_report_unknown_keys), and taken out of the file as
it is read, their line and the comment above it (config_migrate_retired) */
static const char *const config_retired_settings[] =
{
	/* (the high-res text's letters rasterized or drawn from distance
	fields: the fields draw them all) */
	"display.text_renderer",
	/* (the server browsers' game types shown or hidden one by one: one
	GAME TYPE in their place, network.browser_game_type) */
	"network.browser_show_ctf",
	"network.browser_show_slayer",
	"network.browser_show_oddball",
	"network.browser_show_king",
	"network.browser_show_race",
	/* (online co-op's PUBLIC or PRIVATE, which most never saw change from
	PRIVATE: who can join it, network.coop_join) */
	"network.coop_public",
	/* (the frame rate counter's two settings: display.perf_overlay's
	"simple", config_migrate_frame_rate) */
	"display.show_fps",
	"display.show_frame_rate",
	/* (the ray-traced lighting's auto exposure: its exposure 1 now, as
	Classic's light is shown; HALO_RT_AUTO_EXPOSURE=1 a test's, xgpu_vulkan.c) */
	"display.rt_auto_exposure",
	NULL,
};

struct config_text
{
	char *buffer;
	size_t length, capacity;
};

static void config_append(struct config_text *text, const char *string)
{
	size_t length = strlen(string);

	if (text->length + length + 1 > text->capacity)
	{
		size_t capacity = (text->capacity ? text->capacity : 4096) * 2 + length;
		char *buffer = realloc(text->buffer, capacity);

		if (!buffer)
			return;
		text->buffer = buffer;
		text->capacity = capacity;
	}
	memcpy(text->buffer + text->length, string, length + 1);
	text->length += length;
}

/* the first length characters of text, as a string of their own */
static char *config_copy(const char *text, size_t length)
{
	char *copy = malloc(length + 1);

	if (copy)
	{
		memcpy(copy, text, length);
		copy[length] = 0;
	}
	return copy;
}

/* whether the game runs under gamescope (the Steam Deck's Game Mode, the
Steam Frame's flat window), as first_start.c's first_start_gamescope */
#if defined(HALO_VULKAN) && !defined(HALO_ANDROID) && !defined(HALO_WINDOWS)
static int config_gamescope(void)
{
	static int known, gamescope;

	if (!known)
	{
		const char *wayland_display = getenv("GAMESCOPE_WAYLAND_DISPLAY");
		const char *desktop = getenv("XDG_CURRENT_DESKTOP");
		const char *steam_deck = getenv("SteamDeck");
		const char *gamepad_ui = getenv("SteamGamepadUI");

		gamescope = (wayland_display && wayland_display[0]) || (desktop && strstr(desktop, "gamescope")) ||
			(steam_deck && !strcmp(steam_deck, "1") && gamepad_ui && !strcmp(gamepad_ui, "1"));
		known = 1;
	}
	return gamescope;
}
#endif

/* a setting's default in this run: its table's, but display.vsync's under
gamescope (VSYNC_DEFAULT), where it is on: gamescope shows one frame each
refresh, and with display.low_latency each starts just in time for it.
Measured in gamescope's headless backend at 60 and 90 Hz ("Low latency
with vsync" in port/linux/README.md), vsync on showed a new frame at each
refresh with the least latency (a press on screen 15 ms later at 60 Hz,
against 24 off); off, mailbox drew twice the frames and showed half, and a
limit near the refresh rate by the clock showed some twice and skipped
others. Set in the file, the player's value wins. */
#if defined(HALO_MACOS) && !defined(HALO_IOS)
/* (port/macos/host_metal.m) whether the main display's refresh is
variable: ProMotion, an adaptive sync display */
int host_metal_display_adaptive(void);
#endif
#ifdef HALO_MACOS
/* (port/macos/host_metal.m) whether the GPU has MetalFX's temporal scaler */
int host_metal_metalfx_temporal(void);
#endif

static const char *config_default_of(const struct config_setting *setting)
{
#if defined(HALO_VULKAN) && !defined(HALO_ANDROID) && !defined(HALO_WINDOWS)
	if (!strcmp(setting->name, "display.vsync") && config_gamescope())
		return "true";
#endif
	/* (a Mac's variable refresh display, as gamescope: the display link
	presents each frame as it is ready, the display's rate following the
	frames, without tearing; host_metal.m) */
#if defined(HALO_MACOS) && !defined(HALO_IOS)
	if (!strcmp(setting->name, "display.vsync") && host_metal_display_adaptive())
		return "true";
#endif
	/* (Apple MetalFX's temporal scaler where the GPU has it: the 3D view
	drawn at a lower render scale and rebuilt at the display's pixels, the
	HUD and menus drawn there; an Intel Mac's GPU without it, an older
	iPhone's, or the spatial scaler alone: off, the picture as before) */
#ifdef HALO_MACOS
	if (!strcmp(setting->name, "display.temporal_aa") && host_metal_metalfx_temporal())
		return "\"metalfx\"";
#endif
	return setting->default_value;
}

/* one setting as the file holds it: its comment, and its key at the
default, commented out (CONFIG_DEFAULTS_NOTE) */
static void config_append_setting(struct config_text *text, const struct config_setting *setting)
{
	const char *dot = strchr(setting->name, '.');
	const char *line;
	char buffer[256];

	config_append(text, "\n");
	for (line = setting->comment; *line;)
	{
		size_t length = strcspn(line, "\n");

		snprintf(buffer, sizeof(buffer), "# %.*s\n", (int)length, line);
		config_append(text, buffer);
		line += length;
		if (*line)
			line++;
	}
	if (setting->scope == _scope_player)
		config_append(text, "# A player profile may keep its own (Settings), in its settings.toml.\n");
	else if (setting->scope == _scope_keyboard)
		config_append(text, "# A player profile may keep its own (Settings), in its settings.toml: player 1's.\n");
#ifndef HALO_ANDROID
	/* (Android apps have no environment to set; a setting without a variable
	names none) */
	if (setting->environment)
	switch (setting->environment_style)
	{
	case _environment_value:
		snprintf(buffer, sizeof(buffer), "# (for one run: %s=<value>)\n", setting->environment);
		break;
	case _environment_set_is_true:
		snprintf(buffer, sizeof(buffer), "# (for one run: %s=1 makes it true)\n", setting->environment);
		break;
	case _environment_set_is_false:
		snprintf(buffer, sizeof(buffer), "# (for one run: %s=1 makes it false)\n", setting->environment);
		break;
	}
	config_append(text, buffer);
#endif
	snprintf(buffer, sizeof(buffer), "# %s = %s\n", dot + 1, config_default_of(setting));
	config_append(text, buffer);
}

/* the file with every setting of this build at its default */
static char *config_default_text(void)
{
	struct config_text text = { NULL, 0, 0 };
	char section[32] = "";
	size_t index;

#ifdef HALO_ANDROID
	config_append(&text,
		"# Halo settings\n"
		"#\n"
		"# The game writes this file with the defaults when it is missing: delete\n"
		"# it to go back to them.\n");
#else
	config_append(&text,
		"# Halo settings\n"
		"#\n"
		"# The game writes this file with the defaults when it is missing: delete\n"
		"# it to go back to them. Each setting can also be set for one run with\n"
		"# the environment variable named with it, which wins over this file.\n");
#endif
	config_append(&text, "#\n" CONFIG_DEFAULTS_NOTE);
	/* each section once, where its first setting is, with all of its
	settings: TOML refuses a section twice, and the whole file would go
	unread (config_join_sections) */
	for (index = 0; index < NUMBER_OF_CONFIG_SETTINGS; index++)
	{
		const struct config_setting *setting = &config_settings[index];
		const char *dot = strchr(setting->name, '.');
		size_t length, other;
		char buffer[64];

		if (!(setting->platforms & CONFIG_PLATFORM) || !dot || setting->scope == _scope_profile)
			continue;
		length = (size_t)(dot - setting->name);
		for (other = 0; other < index; other++)
		{
			if ((config_settings[other].platforms & CONFIG_PLATFORM) &&
				!strncmp(config_settings[other].name, setting->name, length + 1))
				break;
		}
		if (other < index)
			continue;
		snprintf(section, sizeof(section), "%.*s", (int)length, setting->name);
		snprintf(buffer, sizeof(buffer), "\n[%s]\n", section);
		config_append(&text, buffer);
		for (other = index; other < NUMBER_OF_CONFIG_SETTINGS; other++)
		{
			if ((config_settings[other].platforms & CONFIG_PLATFORM) && config_settings[other].scope != _scope_profile &&
				!strncmp(config_settings[other].name, setting->name, length + 1))
				config_append_setting(&text, &config_settings[other]);
		}
	}
	return text.buffer;
}

static int config_line_key(const char *line, const char *end, const char *key, int commented);
static int config_line_section(const char *line, const char *end, char *section, size_t size);
static const char *config_find_line(const char *text, const char *section, const char *key, int commented);
static char *config_set_line(const char *text, const char *section, const char *key, const char *line_text);
static long config_setting_index(const char *name);

/* a file an older version wrote (without CONFIG_DEFAULTS_NOTE): the note
added to its head, and the defaults it wrote as values that have changed
since (config_old_defaults: strings) commented out at today's default.
Returns the new text, or NULL if the file has the note */
static char *config_migrate(const char *text, toml_datum_t table)
{
	struct config_text out = { NULL, 0, 0 };
	const char *head_end = strstr(text, "\n\n");
	char *result;
	size_t index;

	if (strstr(text, CONFIG_DEFAULTS_MARK))
		return NULL;
	/* (at the end of the head's comment: before its first blank line) */
	if (text[0] == '#' && head_end)
	{
		char *head = config_copy(text, (size_t)(head_end + 1 - text));

		if (head)
			config_append(&out, head);
		free(head);
		config_append(&out, "#\n" CONFIG_DEFAULTS_NOTE);
		config_append(&out, head_end + 1);
	}
	else
	{
		config_append(&out, CONFIG_DEFAULTS_NOTE "\n");
		config_append(&out, text);
	}
	result = out.buffer;
	for (index = 0; result && config_old_defaults[index].name; index++)
	{
		const char *name = config_old_defaults[index].name;
		const char *old = config_old_defaults[index].old_default;
		const char *dot = strchr(name, '.');
		long setting = config_setting_index(name);
		toml_datum_t datum = toml_seek(table, name);
		size_t length = strlen(old);
		char section[64], line_text[300];
		char *updated;

		/* (a string's: without its quotes) */
		if (setting < 0 || !dot || datum.type != TOML_STRING || length < 2 || strlen(datum.u.s) != length - 2 ||
			strncmp(datum.u.s, old + 1, length - 2))
			continue;
		snprintf(section, sizeof(section), "%.*s", (int)(dot - name), name);
		snprintf(line_text, sizeof(line_text), "# %s = %s\n", dot + 1, config_default_of(&config_settings[setting]));
		updated = config_set_line(result, section, dot + 1, line_text);
		if (!updated)
			continue;
		free(result);
		result = updated;
		platform_log("settings: %s = %s was an older version's default: now this version's, %s", name, old,
			config_default_of(&config_settings[setting]));
		config_note_migration(name, "an older version's default, now this version's");
	}
	return result;
}

/* whether the line (after spaces) is a commented default, "# key = ..." */
static int config_line_commented_default(const char *line, const char *end)
{
	const char *key;

	while (line < end && (*line == ' ' || *line == '\t'))
		line++;
	if (line >= end || *line != '#')
		return 0;
	for (line++; line < end && (*line == ' ' || *line == '\t'); line++)
	{
	}
	for (key = line; line < end && (isalnum((unsigned char)*line) || *line == '_'); line++)
	{
	}
	if (line == key)
		return 0;
	while (line < end && (*line == ' ' || *line == '\t'))
		line++;
	return line < end && *line == '=';
}

/* the start of the comment just above a setting's line (the line itself if
it has none): back over it to a blank line, a section, a value or another
setting's commented default */
static const char *config_comment_start(const char *text, const char *line)
{
	const char *start;

	for (start = line; start > text;)
	{
		const char *previous_end = start - 1;
		const char *previous = previous_end;
		const char *first;

		while (previous > text && previous[-1] != '\n')
			previous--;
		for (first = previous; first < previous_end && (*first == ' ' || *first == '\t'); first++)
		{
		}
		if (first >= previous_end || *first != '#' || config_line_commented_default(previous, previous_end))
			break;
		start = previous;
	}
	return start;
}

/* text with the setting's block (the comment lines just above its line,
and its line or its commented default) in place of the one it has: its
comment as this version writes it, and value (NULL: its commented
default). NULL if the file has not the setting, or out of memory */
static char *config_replace_setting(const char *text, const struct config_setting *setting, const char *value)
{
	const char *dot = strchr(setting->name, '.');
	struct config_text block = { NULL, 0, 0 };
	struct config_text out = { NULL, 0, 0 };
	const char *line, *start, *end;
	char section[64];
	char *before;

	if (!dot)
		return NULL;
	snprintf(section, sizeof(section), "%.*s", (int)(dot - setting->name), setting->name);
	line = config_find_line(text, section, dot + 1, 0);
	if (!line)
		line = config_find_line(text, section, dot + 1, 1);
	if (!line)
		return NULL;
	end = line + strcspn(line, "\n");
	if (*end)
		end++;
	start = config_comment_start(text, line);
	config_append_setting(&block, setting);
	if (!block.buffer)
		return NULL;
	if (value)
	{
		/* (its commented default's line, the last, made its value) */
		char *last;

		block.buffer[--block.length] = 0;
		last = strrchr(block.buffer, '\n');
		if (last)
		{
			char line_text[300];

			block.length = (size_t)(last + 1 - block.buffer);
			block.buffer[block.length] = 0;
			snprintf(line_text, sizeof(line_text), "%s = %s\n", dot + 1, value);
			config_append(&block, line_text);
		}
	}
	before = config_copy(text, (size_t)(start - text));
	if (before)
		config_append(&out, before);
	free(before);
	/* (without the blank line config_append_setting starts with) */
	config_append(&out, block.buffer + 1);
	config_append(&out, end);
	free(block.buffer);
	return out.buffer;
}

/* a number as config.toml has a real: at most four decimals, and a point */
static void config_real_text(double number, char *text, size_t size)
{
	size_t length;

	snprintf(text, size, "%.4f", number);
	length = strlen(text);
	while (length > 2 && text[length - 1] == '0' && text[length - 2] != '.')
		text[--length] = 0;
}

/* a file whose mouse settings are the older versions' (without
CONFIG_MOUSE_MARK): input.mouse_sensitivity, a multiplier of 0.0022
radians a count, in CS2's units (times CONFIG_MOUSE_FROM_OLD), and
input.mouse_vertical_sensitivity, the same scale as it (0: the same), made
a multiplier of it; each with this version's comment, which has the mark,
so that it is done once. A setting the player had not set stays at its
default (5.73, the old default's turn). Returns the new text, or NULL */
static char *config_migrate_mouse(const char *text, toml_datum_t table)
{
	long horizontal_index = config_setting_index("input.mouse_sensitivity");
	long vertical_index = config_setting_index("input.mouse_vertical_sensitivity");
	toml_datum_t horizontal = toml_seek(table, "input.mouse_sensitivity");
	toml_datum_t vertical = toml_seek(table, "input.mouse_vertical_sensitivity");
	double old_horizontal = 1.0, old_vertical = 0.0;
	int horizontal_set = 0, vertical_set = 0;
	char value[64];
	char *result, *updated;

	if (strstr(text, CONFIG_MOUSE_MARK) || horizontal_index < 0 || vertical_index < 0 ||
		!(config_settings[horizontal_index].platforms & CONFIG_PLATFORM))
		return NULL;
	if (horizontal.type == TOML_FP64 || horizontal.type == TOML_INT64)
	{
		old_horizontal = horizontal.type == TOML_FP64 ? horizontal.u.fp64 : (double)horizontal.u.int64;
		horizontal_set = old_horizontal > 0.0;
		if (!horizontal_set)
			old_horizontal = 1.0;
	}
	if (vertical.type == TOML_FP64 || vertical.type == TOML_INT64)
	{
		old_vertical = vertical.type == TOML_FP64 ? vertical.u.fp64 : (double)vertical.u.int64;
		vertical_set = old_vertical > 0.0;
	}
	config_real_text(old_horizontal * CONFIG_MOUSE_FROM_OLD, value, sizeof(value));
	result = config_replace_setting(text, &config_settings[horizontal_index], horizontal_set ? value : NULL);
	if (result && horizontal_set)
	{
		platform_log("settings: input.mouse_sensitivity %g is now %s, on CS2's scale (the same turn)", old_horizontal,
			value);
		config_note_migration("input.mouse_sensitivity", "now on CS2's scale (the same turn)");
	}
	config_real_text(old_vertical / old_horizontal, value, sizeof(value));
	updated = config_replace_setting(result ? result : text, &config_settings[vertical_index],
		vertical_set ? value : NULL);
	if (updated)
	{
		free(result);
		result = updated;
		if (vertical_set)
		{
			platform_log("settings: input.mouse_vertical_sensitivity %g is now %s, times input.mouse_sensitivity",
				old_vertical, value);
			config_note_migration("input.mouse_vertical_sensitivity", "now a share of MOUSE SENSITIVITY (the same turn)");
		}
	}
	return result;
}

static int config_word_is(const char *text, size_t length, const char *word);

/* the word in place of the setting's value, where it is an older version's
(config_renamed_words: in any case), or NULL */
static const char *config_renamed_word(const char *name, const char *value)
{
	size_t index;

	for (index = 0; value && config_renamed_words[index].name; index++)
	{
		if (!strcmp(config_renamed_words[index].name, name) &&
			config_word_is(value, strlen(value), config_renamed_words[index].old_word))
		{
			return config_renamed_words[index].word;
		}
	}
	return NULL;
}

/* a file with a setting at an older version's word (config_renamed_words):
the word in its place, with this version's comment. Returns the new text,
or NULL if it has none */
static char *config_migrate_words(const char *text, toml_datum_t table)
{
	char *result = NULL;
	size_t index;

	for (index = 0; config_renamed_words[index].name; index++)
	{
		const char *name = config_renamed_words[index].name;
		long setting = config_setting_index(name);
		toml_datum_t datum = toml_seek(table, name);
		const char *word;
		/* (a word, or an older version's true or false) */
		const char *old = datum.type == TOML_STRING ? datum.u.s :
			datum.type == TOML_BOOLEAN ? (datum.u.boolean ? "true" : "false") : NULL;
		char value[80];
		char *updated;

		if (setting < 0 || !old || !config_word_is(old, strlen(old), config_renamed_words[index].old_word))
			continue;
		word = config_renamed_words[index].word;
		snprintf(value, sizeof(value), "\"%s\"", word);
		updated = config_replace_setting(result ? result : text, &config_settings[setting], value);
		if (!updated)
			continue;
		free(result);
		result = updated;
		platform_log("settings: %s = \"%s\" is an older version's: now \"%s\"", name, old, word);
		{
			char why[80];

			snprintf(why, sizeof(why), "was \"%s\", now \"%s\"", old, word);
			config_note_migration(name, why);
		}
	}
	return result;
}

/* whether a setting is one an older version had (config_retired_settings) */
static int config_setting_retired(const char *name)
{
	size_t index;

	for (index = 0; config_retired_settings[index]; index++)
	{
		if (!strcmp(config_retired_settings[index], name))
			return 1;
	}
	return 0;
}

/* a file with settings this version has not (config_retired_settings): each
one's line, set or commented at its default, taken out with the comment
above it and the blank line before that. Returns the new text, or NULL if
it has none */
static char *config_migrate_retired(const char *text)
{
	char *result = NULL;
	size_t index;

	for (index = 0; config_retired_settings[index]; index++)
	{
		const char *name = config_retired_settings[index];
		const char *dot = strchr(name, '.');
		char section[64];
		int commented;

		if (!dot)
			continue;
		snprintf(section, sizeof(section), "%.*s", (int)(dot - name), name);
		for (commented = 0; commented < 2; commented++)
		{
			const char *current = result ? result : text;
			const char *line = config_find_line(current, section, dot + 1, commented);
			const char *start, *end;
			struct config_text out = { NULL, 0, 0 };
			char *before;

			if (!line)
				continue;
			end = line + strcspn(line, "\n");
			if (*end)
				end++;
			start = config_comment_start(current, line);
			if (start - current >= 2 && start[-1] == '\n' && start[-2] == '\n')
				start--;
			before = config_copy(current, (size_t)(start - current));
			if (!before)
				continue;
			config_append(&out, before);
			free(before);
			config_append(&out, end);
			if (!out.buffer)
				continue;
			if (!commented)
			{
				platform_log("settings: %s is an older version's setting, gone from this one: taken out of the file",
					name);
				config_note_migration(name, "gone from this version, taken out");
			}
			free(result);
			result = out.buffer;
		}
	}
	return result;
}

static char *config_add_missing(const char *text, toml_datum_t table);

/* a file with display.anti_aliasing = "ssaa2x", an older version's
supersampling (twice the pixels each way, with no pass over the 3D view):
"off" in its place, and display.supersampling 2.0 where the build drew it
(not on Android, nor on the Mac and iOS, whose "ssaa2x" drew none), unless
the file has more; each with this version's comment, so that it looks as it
did. Returns the new text, or NULL if the file has no "ssaa2x" */
static char *config_migrate_supersampling(const char *text, toml_datum_t table)
{
	long anti_aliasing = config_setting_index("display.anti_aliasing");
	toml_datum_t datum = toml_seek(table, "display.anti_aliasing");
	char *result;
#if !defined(HALO_ANDROID) && !defined(HALO_MACOS)
	long supersampling = config_setting_index("display.supersampling");
	toml_datum_t factor = toml_seek(table, "display.supersampling");
	double asked = factor.type == TOML_FP64 ? factor.u.fp64 : factor.type == TOML_INT64 ? (double)factor.u.int64 : 0.0;
	char *completed = NULL;
#endif

	if (anti_aliasing < 0 || datum.type != TOML_STRING || !config_word_is(datum.u.s, strlen(datum.u.s), "ssaa2x"))
		return NULL;
#if !defined(HALO_ANDROID) && !defined(HALO_MACOS)
	/* (display.supersampling's block, commented out, in a file older than
	it, as config_add_missing would add it after) */
	if (supersampling >= 0 && factor.type == TOML_UNKNOWN)
		completed = config_add_missing(text, table);
	result = config_replace_setting(completed ? completed : text, &config_settings[anti_aliasing], "\"off\"");
	free(completed);
	if (result && supersampling >= 0 && !(asked >= 2.0))
	{
		char *updated = config_replace_setting(result, &config_settings[supersampling], "2.0");

		if (updated)
		{
			free(result);
			result = updated;
		}
	}
	if (result)
	{
		platform_log("settings: display.anti_aliasing = \"%s\" is an older version's: now \"off\", with "
			"display.supersampling = %s", datum.u.s, asked >= 2.0 ? "as it was" : "2.0");
		config_note_migration("display.anti_aliasing", "its supersampling moved to SUPERSAMPLING");
	}
#else
	result = config_replace_setting(text, &config_settings[anti_aliasing], "\"off\"");
	if (result)
	{
		platform_log("settings: display.anti_aliasing = \"%s\" is an older version's, which drew none here: now "
			"\"off\"", datum.u.s);
		config_note_migration("display.anti_aliasing", "an older value that drew nothing here, now OFF");
	}
#endif
	return result;
}

/* a file of an older version with display.show_fps or
display.show_frame_rate true (the frame rate counter's two settings, which
config_retired_settings then takes out): display.perf_overlay "simple", if
the file has not a word for it of its own. Returns the new text, or NULL */
static char *config_migrate_frame_rate(const char *text, toml_datum_t table)
{
	static const char *const old_names[] = { "display.show_fps", "display.show_frame_rate" };
	long overlay = config_setting_index("display.perf_overlay");
	toml_datum_t set = toml_seek(table, "display.perf_overlay");
	char *completed = NULL, *result;
	size_t index;
	int on = 0;

	for (index = 0; index < sizeof(old_names) / sizeof(old_names[0]); index++)
	{
		toml_datum_t datum = toml_seek(table, old_names[index]);

		on |= datum.type == TOML_BOOLEAN && datum.u.boolean;
	}
	if (overlay < 0 || !on || set.type != TOML_UNKNOWN)
		return NULL;
	/* (its block, in a file older than it, as config_add_missing would add
	it after) */
	completed = config_add_missing(text, table);
	result = config_replace_setting(completed ? completed : text, &config_settings[overlay], "\"simple\"");
	free(completed);
	if (result)
	{
		platform_log("settings: the frame rate counter's setting is an older version's: now display.perf_overlay = "
			"\"simple\"");
		for (index = 0; index < sizeof(old_names) / sizeof(old_names[0]); index++)
		{
			toml_datum_t datum = toml_seek(table, old_names[index]);

			if (datum.type == TOML_BOOLEAN && datum.u.boolean)
				config_note_migration(old_names[index], "now PERFORMANCE OVERLAY, SIMPLE");
		}
	}
	return result;
}

/* the settings of this build that text (the file, parsed as table) lacks,
added to it in their sections, keeping the rest as it is: a newer version's
settings appear in an older file. Returns the new text, or NULL if nothing
was missing */
static char *config_add_missing(const char *text, toml_datum_t table)
{
	char *result = NULL;
	size_t index;

	for (index = 0; index < NUMBER_OF_CONFIG_SETTINGS; index++)
	{
		const struct config_setting *setting = &config_settings[index];
		const char *dot = strchr(setting->name, '.');
		const char *current = result ? result : text;
		struct config_text block = { NULL, 0, 0 };
		struct config_text updated = { NULL, 0, 0 };
		char header[40];
		const char *line;
		const char *insert = NULL;

		if (!(setting->platforms & CONFIG_PLATFORM) || !dot || setting->scope == _scope_profile ||
			toml_seek(table, setting->name).type != TOML_UNKNOWN)
			continue;
		/* (a commented default is the setting, at its default) */
		snprintf(header, sizeof(header), "%.*s", (int)(dot - setting->name), setting->name);
		if (config_find_line(current, header, dot + 1, 1))
			continue;
		snprintf(header, sizeof(header), "[%.*s]", (int)(dot - setting->name), setting->name);
		/* the end of the section's last line that is not blank */
		for (line = current; *line; )
		{
			const char *start = line;
			size_t length = strcspn(line, "\n");

			while (*start == ' ' || *start == '\t')
				start++;
			if (insert && *start == '[')
				break;
			if (!insert && !strncmp(start, header, strlen(header)))
				insert = line + length;
			else if (insert && start < line + length && *start != '\r')
				insert = line + length;
			line += length;
			if (*line)
				line++;
		}
		if (insert)
		{
			if (*insert)
				insert++;
			config_append_setting(&block, setting);
		}
		else
		{
			/* no such section: a new one at the end */
			insert = current + strlen(current);
			config_append(&block, current[0] && insert[-1] != '\n' ? "\n\n" : "\n");
			config_append(&block, header);
			config_append(&block, "\n");
			config_append_setting(&block, setting);
		}
		if (!block.buffer)
			continue;
		{
			char *before = config_copy(current, (size_t)(insert - current));

			if (before)
				config_append(&updated, before);
			free(before);
		}
		if (insert > current && insert[-1] != '\n')
			config_append(&updated, "\n");
		config_append(&updated, block.buffer);
		config_append(&updated, insert);
		free(block.buffer);
		if (updated.buffer)
		{
			free(result);
			result = updated.buffer;
			platform_log("settings: added %s (new in this version), commented out at its default", setting->name);
		}
	}
	return result;
}

static int config_line_section(const char *line, const char *end, char *section, size_t size);

/* text from start to end, appended */
static void config_append_range(struct config_text *text, const char *start, const char *end)
{
	char *copy = config_copy(start, (size_t)(end - start));

	if (copy)
		config_append(text, copy);
	free(copy);
}

/* a file with a section twice, which TOML refuses (the defaults of the
versions from 2026-10-10 had a second [display] after [game]): each
section's later parts moved to the end of its first, the rest kept as it
is. Returns the new text, or NULL if no section is there twice */
static char *config_join_sections(const char *text)
{
	enum { PARTS_MAXIMUM = 256, NAME_MAXIMUM = 600 };
	struct
	{
		/* (the name, as long as a weapon's table's: config_weapons_read) */
		char name[NAME_MAXIMUM];
		const char *start, *end;
	} *parts;
	struct config_text joined = { NULL, 0, 0 };
	const char *line;
	const char *first_part = NULL;
	int count = 0, repeated = 0, index, other;

	parts = malloc(sizeof(*parts) * PARTS_MAXIMUM);
	if (!parts)
		return NULL;
	/* the parts, each from its section's line to the next one's */
	for (line = text; *line; )
	{
		size_t length = strcspn(line, "\n");
		char name[NAME_MAXIMUM];

		if (config_line_section(line, line + length, name, sizeof(name)))
		{
			if (count == PARTS_MAXIMUM)
			{
				free(parts);
				return NULL;
			}
			if (count)
				parts[count - 1].end = line;
			else
				first_part = line;
			for (other = 0; other < count; other++)
				repeated |= !strcmp(parts[other].name, name);
			strcpy(parts[count].name, name);
			parts[count].start = line;
			count++;
		}
		line += length;
		if (*line)
			line++;
	}
	if (!repeated)
	{
		free(parts);
		return NULL;
	}
	parts[count - 1].end = line;

	config_append_range(&joined, text, first_part);
	for (index = 0; index < count; index++)
	{
		for (other = 0; other < index && strcmp(parts[other].name, parts[index].name); other++)
			;
		if (other < index)
			continue;
		config_append_range(&joined, parts[index].start, parts[index].end);
		for (other = index + 1; other < count; other++)
		{
			const char *body;

			if (strcmp(parts[other].name, parts[index].name))
				continue;
			/* (its settings, without its section's line) */
			body = memchr(parts[other].start, '\n', (size_t)(parts[other].end - parts[other].start));
			if (!body)
				continue;
			if (joined.length && joined.buffer[joined.length - 1] != '\n')
				config_append(&joined, "\n");
			config_append_range(&joined, body + 1, parts[other].end);
		}
	}
	free(parts);
	return joined.buffer;
}

/* ---------- values */

static int config_text_is_false(const char *text)
{
	char lower[8];
	size_t index;

	for (index = 0; index + 1 < sizeof(lower) && text[index]; index++)
		lower[index] = (char)tolower((unsigned char)text[index]);
	lower[index] = 0;
	return !strcmp(lower, "0") || !strcmp(lower, "false") || !strcmp(lower, "no") || !strcmp(lower, "off");
}

/* whether a variable that only has to be set (_environment_set_is_true or
_environment_set_is_false) is: empty, "0", "false", "no" or "off" is not */
static int config_environment_set(const char *text)
{
	return text[0] && !config_text_is_false(text);
}

/* the string settings that take a word or a number (display.vehicle_fov:
"default", "match" or degrees), which config.toml may have unquoted */
static int config_string_takes_number(const struct config_setting *setting)
{
	return setting->type == _config_string && !strcmp(setting->name, "display.vehicle_fov");
}

/* whether the text is a number in digits, all of it */
static int config_text_is_number(const char *text)
{
	char *end;

	if (!isdigit((unsigned char)text[text[0] == '-' || text[0] == '+']))
		return 0;
	strtod(text, &end);
	return !*end && isdigit((unsigned char)end[-1]);
}

static void config_set_from_text(struct config_value *value, enum config_type type, const char *text)
{
	switch (type)
	{
	case _config_boolean:
		value->boolean = !config_text_is_false(text);
		break;
	case _config_integer:
		value->integer = strtol(text, NULL, 10);
		break;
	case _config_real:
		value->real = strtod(text, NULL);
		break;
	case _config_string:
		/* (the old string is kept, not freed: config_string's callers hold
		its pointer, and Settings writes few, seldom) */
		value->string = strdup(text);
		break;
	}
}

/* a value from its text as the table above writes it (a string's quoted,
without escapes) */
static void config_set_from_table_text(struct config_value *value, enum config_type type, const char *text)
{
	size_t length = strlen(text);

	if (type == _config_string && length >= 2 && text[0] == '"')
		value->string = config_copy(text + 1, length - 2);
	else
		config_set_from_text(value, type, text);
}

/* the file being read, for the log: config.toml, or a player profile's
settings.toml (config_profile_read) */
static const char *config_file_read_now = "config.toml";

/* the value in the file, if it is there and of the setting's type: 1 if it
was */
static int config_set_from_file(struct config_value *value, const struct config_setting *setting,
	toml_datum_t table)
{
	toml_datum_t datum = toml_seek(table, setting->name);
	int wrong_type = 0;

	if (datum.type == TOML_UNKNOWN)
		return 0;
	switch (setting->type)
	{
	case _config_boolean:
		if (datum.type == TOML_BOOLEAN)
			value->boolean = datum.u.boolean;
		else
			wrong_type = 1;
		break;
	case _config_integer:
		if (datum.type == TOML_INT64)
			value->integer = (long)datum.u.int64;
		else
			wrong_type = 1;
		break;
	case _config_real:
		if (datum.type == TOML_FP64)
			value->real = datum.u.fp64;
		else if (datum.type == TOML_INT64)
			value->real = (double)datum.u.int64;
		else
			wrong_type = 1;
		break;
	case _config_string:
		if (datum.type == TOML_STRING)
		{
			free(value->string);
			value->string = strdup(datum.u.s);
		}
		else if (datum.type == TOML_BOOLEAN && config_renamed_word(setting->name, datum.u.boolean ? "true" : "false"))
		{
			/* (an older version's true or false, which config_check_words
			reads as the word in its place) */
			free(value->string);
			value->string = strdup(datum.u.boolean ? "true" : "false");
		}
		else if ((datum.type == TOML_FP64 || datum.type == TOML_INT64) && config_string_takes_number(setting))
		{
			char number[64];

			config_real_text(datum.type == TOML_FP64 ? datum.u.fp64 : (double)datum.u.int64, number,
				sizeof(number));
			free(value->string);
			value->string = strdup(number);
		}
		else
		{
			wrong_type = 1;
		}
		break;
	}
	if (wrong_type)
	{
		static const char *const expected[] = { "true or false", "a whole number", "a number", "a quoted string" };

		platform_log("%s line %d: %s should be %s; using %s", config_file_read_now, datum.lineno, setting->name,
			expected[setting->type], setting->default_value);
	}
	return !wrong_type;
}

/* how many times a setting has been written (config_write): readers that
keep a setting watch this, to read it again */
static volatile unsigned long config_change_count;

/* The settings by name, hashed: each config_boolean, config_integer and the
rest finds its setting by its name, many a frame (the rasterizer's, the
HUD's, the input's), and a walk of the 600 names was 2.7% of the game
thread in a bot match. Open addressing, each slot the setting's index plus
one; made once from the table, by the first thread to ask (0 not made, 1
being made, 2 made: not pthread_once, which the Android guest's C library
cannot link), the others walking the names meanwhile. */
#define CONFIG_INDEX_SLOTS 2048

typedef char config_index_slots_check[NUMBER_OF_CONFIG_SETTINGS * 2 <= CONFIG_INDEX_SLOTS ? 1 : -1];

static unsigned short config_index_slots[CONFIG_INDEX_SLOTS];
static int config_index_state;

static unsigned long config_name_hash(const char *name)
{
	unsigned long hash = 2166136261UL;

	for (; *name; name++)
		hash = ((hash ^ (unsigned char)*name) * 16777619UL) & 0xffffffffUL;
	return hash;
}

static long config_setting_walk(const char *name)
{
	size_t index;

	for (index = 0; index < NUMBER_OF_CONFIG_SETTINGS; index++)
	{
		if (!strcmp(config_settings[index].name, name))
			return (long)index;
	}
	return -1;
}

/* (the first of a name, as the walk finds it) */
static void config_index_make(void)
{
	size_t index;

	for (index = 0; index < NUMBER_OF_CONFIG_SETTINGS; index++)
	{
		unsigned long slot = config_name_hash(config_settings[index].name) & (CONFIG_INDEX_SLOTS - 1);

		while (config_index_slots[slot] && strcmp(config_settings[config_index_slots[slot] - 1].name,
			config_settings[index].name))
		{
			slot = (slot + 1) & (CONFIG_INDEX_SLOTS - 1);
		}
		if (!config_index_slots[slot])
			config_index_slots[slot] = (unsigned short)(index + 1);
	}
}

static long config_setting_index(const char *name)
{
	unsigned long slot;

	if (__atomic_load_n(&config_index_state, __ATOMIC_ACQUIRE) != 2)
	{
		int unmade = 0;

		if (!__atomic_compare_exchange_n(&config_index_state, &unmade, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
			return config_setting_walk(name);
		config_index_make();
		__atomic_store_n(&config_index_state, 2, __ATOMIC_RELEASE);
	}
	for (slot = config_name_hash(name) & (CONFIG_INDEX_SLOTS - 1); config_index_slots[slot];
		slot = (slot + 1) & (CONFIG_INDEX_SLOTS - 1))
	{
		if (!strcmp(config_settings[config_index_slots[slot] - 1].name, name))
			return config_index_slots[slot] - 1;
	}
	return -1;
}

/* ---------- display.graphics

The settings display.graphics chooses, each at its value in "classic" (as
the Xbox drew) or "enhanced" (its default, GRAPHICS_*: this build's) where
the player has not set it; one set (config_set) wins over it. Settings
writing one at the value the preset gives it, or the preset at the value of
one set, leaves it to the preset again (config_write), so that choosing
Classic or Enhanced there chooses them all. The drawing changes, and how
the player bipeds move (game.enhanced_animations: Classic plays as the Xbox
did, its AI too), which battery saver leaves as it is (simulation). */
static const struct
{
	const char *name;
	/* as the table above writes it */
	const char *classic;
	/* (battery saver's: only the drawing's, so that it never changes how a
	game plays in the middle of it) */
	int simulation;
} config_graphics[] =
{
	{ "display.anti_aliasing", "\"off\"" },
	{ "display.anisotropic_filtering", "0" },
	{ "display.shadow_resolution", "128" },
	{ "display.per_pixel_lighting", "false" },
	/* ("native": the models measured in the display's lines, not the Xbox's 480) */
	{ "display.model_detail", "\"auto\"" },
	{ "display.dynamic_lights", "\"classic\"" },
	{ "display.ambient_occlusion", "\"off\"" },
	{ "display.soft_particles", "false" },
	{ "display.alpha_coverage", "false" },
	{ "display.smooth_lightmaps", "false" },
	{ "display.menu_galaxy", "\"off\"" },
	{ "game.enhanced_animations", "false", 1 },
	{ "display.menu_fade", "true", 1 },
};

#define NUMBER_OF_CONFIG_GRAPHICS (sizeof(config_graphics) / sizeof(config_graphics[0]))

/* the setting's entry in config_graphics, or -1 */
static long config_graphics_entry(long setting)
{
	size_t entry;

	for (entry = 0; setting >= 0 && entry < NUMBER_OF_CONFIG_GRAPHICS; entry++)
	{
		if (!strcmp(config_graphics[entry].name, config_settings[setting].name))
			return (long)entry;
	}
	return -1;
}

/* ---------- display.ray_tracing

The settings ray tracing chooses, each at its value in "on" where the player
has not set it, else at the one it has without (its default, or the one
display.graphics gives it); one set wins over it, as over display.graphics,
and Settings writing one at the value it gives leaves it to it again
(config_write). "auto" is on where the backend has said it has ray queries
(config_ray_queries_set, d3d8_device.c's device_backend_ready: until then,
and where it has none, off, the settings as before) and display.graphics is
"enhanced"; not in the VR mode, whose headset's frames have no room for it.
Battery saver reads them at their values without it (config_read). */
static const struct
{
	const char *name;
	/* (as the table above writes it) */
	const char *on;
} config_ray_tracing[] =
{
	{ "display.shadows", "\"ray_traced\"" },
	{ "display.ambient_occlusion", "\"ray_traced\"" },
	{ "display.rt_reflections", "true" },
	{ "display.rt_bounce", "true" },
	{ "display.model_detail", "\"highest\"" },
	{ "display.soft_particles", "true" },
};

#define NUMBER_OF_CONFIG_RAY_TRACING (sizeof(config_ray_tracing) / sizeof(config_ray_tracing[0]))

/* whether the backend has ray queries, once it has said */
static int config_ray_queries;
/* (battery saver's: each at its value without ray tracing) */
static struct config_value config_ray_tracing_off[NUMBER_OF_CONFIG_RAY_TRACING];

/* the setting's entry in config_ray_tracing, or -1 */
static long config_ray_tracing_entry(long setting)
{
	size_t entry;

	for (entry = 0; setting >= 0 && entry < NUMBER_OF_CONFIG_RAY_TRACING; entry++)
	{
		if (!strcmp(config_ray_tracing[entry].name, config_settings[setting].name))
			return (long)entry;
	}
	return -1;
}

/* whether display.ray_tracing is on, under display.graphics's value */
static int config_ray_tracing_on(const char *graphics)
{
	const char *setting = config_values[config_setting_index("display.ray_tracing")].string;

	if (setting && !strcmp(setting, "on"))
		return 1;
	if (setting && !strcmp(setting, "off"))
		return 0;
#ifdef HALO_VR
	return 0;
#else
	return config_ray_queries && !(graphics && !strcmp(graphics, "classic"));
#endif
}

/* the value the presets (display.graphics's value: "classic", else
"enhanced"; and display.ray_tracing, resolved under it) give the setting, as
the tables write it */
static const char *config_graphics_text(const char *graphics, long setting)
{
	long entry = config_graphics_entry(setting);
	long ray_tracing = config_ray_tracing_entry(setting);

	if (ray_tracing >= 0 && config_ray_tracing_on(graphics))
		return config_ray_tracing[ray_tracing].on;
	return entry >= 0 && graphics && !strcmp(graphics, "classic") ? config_graphics[entry].classic :
		config_settings[setting].default_value;
}

/* whether a preset (display.graphics, display.ray_tracing) chooses the
setting */
static int config_preset_chooses(long setting)
{
	return config_graphics_entry(setting) >= 0 || config_ray_tracing_entry(setting) >= 0;
}

/* the name of the entry'th setting a preset chooses, else NULL past the last
(each of both tables; display.ambient_occlusion, in both, twice) */
static const char *config_preset_setting(size_t entry)
{
	if (entry < NUMBER_OF_CONFIG_GRAPHICS)
		return config_graphics[entry].name;
	entry -= NUMBER_OF_CONFIG_GRAPHICS;
	return entry < NUMBER_OF_CONFIG_RAY_TRACING ? config_ray_tracing[entry].name : NULL;
}

static int config_values_equal(const struct config_value *a, const struct config_value *b, enum config_type type)
{
	switch (type)
	{
	case _config_boolean:
		return !a->boolean == !b->boolean;
	case _config_integer:
		return a->integer == b->integer;
	case _config_real:
		return a->real == b->real;
	case _config_string:
		return a->string && b->string && !strcmp(a->string, b->string);
	}
	return 0;
}

/* whether the setting's value is the one display.graphics gives it */
static int config_graphics_gives(long setting)
{
	struct config_value preset = { 0, 0, 0.0, NULL };
	int equal;

	config_set_from_table_text(&preset, config_settings[setting].type,
		config_graphics_text(config_values[config_setting_index("display.graphics")].string, setting));
	equal = config_values_equal(&config_values[setting], &preset, config_settings[setting].type);
	free(preset.string);
	return equal;
}

/* the setting's line in the file, left to display.graphics: commented out
at the value it gives it ("# anisotropic_filtering = 16") */
static void config_graphics_line(long setting, char *line, size_t size)
{
	snprintf(line, size, "# %s = %s\n", strchr(config_settings[setting].name, '.') + 1,
		config_graphics_text(config_values[config_setting_index("display.graphics")].string, setting));
}

/* the settings display.graphics chooses that the player has not set, at its
values (the strings before are kept, as config_set_from_text keeps them) */
static void config_graphics_apply(void)
{
	const char *graphics = config_values[config_setting_index("display.graphics")].string;
	const char *name;
	size_t entry;

	for (entry = 0; (name = config_preset_setting(entry)) != NULL; entry++)
	{
		long setting = config_setting_index(name);

		if (setting >= 0 && !config_set[setting])
			config_set_from_table_text(&config_values[setting], config_settings[setting].type,
				config_graphics_text(graphics, setting));
	}
}

/* ---------- battery saver (display.battery_saver: battery_saver.c)

While battery saver is on, the settings display.graphics chooses that the
player has not set are read (config_boolean, config_integer, config_string)
at their "classic" values, whatever display.graphics says; config_text,
which Settings shows and writes from, keeps the player's own, so that the
file and the menus are as they were when it goes off again. */
static int config_battery_saving;
static struct config_value config_battery_values[NUMBER_OF_CONFIG_GRAPHICS];

/* (config_load: the values read while battery saver is on) */
static void config_battery_values_set(void)
{
	size_t entry;

	for (entry = 0; entry < NUMBER_OF_CONFIG_GRAPHICS; entry++)
	{
		long setting = config_setting_index(config_graphics[entry].name);

		if (setting >= 0)
			config_set_from_table_text(&config_battery_values[entry], config_settings[setting].type,
				config_graphics[entry].classic);
	}
	for (entry = 0; entry < NUMBER_OF_CONFIG_RAY_TRACING; entry++)
	{
		long setting = config_setting_index(config_ray_tracing[entry].name);

		if (setting >= 0)
			config_set_from_table_text(&config_ray_tracing_off[entry], config_settings[setting].type,
				config_settings[setting].default_value);
	}
}

static const struct config_value *config_value(const char *name, enum config_type type);

void config_ray_queries_set(int ray_queries)
{
	/* (the file read first) */
	config_value("display.ray_tracing", _config_string);
	pthread_mutex_lock(&config_lock);
	if (!config_ray_queries != !ray_queries)
	{
		config_ray_queries = ray_queries != 0;
		config_graphics_apply();
		platform_log("settings: display.ray_tracing \"%s\": ray tracing %s", config_values[config_setting_index(
			"display.ray_tracing")].string, config_ray_tracing_on(config_values[config_setting_index(
			"display.graphics")].string) ? "on" : "off");
		/* (what keeps one of them reads it again) */
		config_change_count++;
	}
	pthread_mutex_unlock(&config_lock);
}

void config_battery_saver_set(int saving)
{
	pthread_mutex_lock(&config_lock);
	if (!config_battery_saving != !saving)
	{
		config_battery_saving = saving != 0;
		/* (what keeps one of them reads it again) */
		config_change_count++;
	}
	pthread_mutex_unlock(&config_lock);
}

/* a key in the file that is no setting, likely misspelt or in the wrong
section: said in the log, with the section of a setting of that name */
static void config_report_unknown_key(int line, const char *name)
{
	const char *key = strrchr(name, '.');
	const char *found = NULL;
	size_t index, count = 0;

	key = key ? key + 1 : name;
	for (index = 0; index < NUMBER_OF_CONFIG_SETTINGS; index++)
	{
		const char *dot = strchr(config_settings[index].name, '.');

		if (dot && !strcmp(dot + 1, key))
		{
			found = config_settings[index].name;
			count++;
		}
	}
	/* (only a name one setting has: the section is then sure) */
	if (count == 1)
	{
		platform_log("config.toml line %d: unknown setting %s, ignored (%s goes under [%.*s])", line, name, key,
			(int)(strchr(found, '.') - found), found);
	}
	else
	{
		platform_log("config.toml line %d: unknown setting %s, ignored", line, name);
	}
}

/* each weapon's own offsets' table (config_weapons_read) */
#define CONFIG_WEAPON_TABLE "display.viewmodel_weapon"

/* keys in the file that are no setting, likely misspelt */
static void config_report_unknown_keys(toml_datum_t table)
{
	int section_index;

	for (section_index = 0; section_index < table.u.tab.size; section_index++)
	{
		toml_datum_t section = table.u.tab.value[section_index];
		int key_index;

		if (section.type != TOML_TABLE)
		{
			config_report_unknown_key(section.lineno, table.u.tab.key[section_index]);
			continue;
		}
		for (key_index = 0; key_index < section.u.tab.size; key_index++)
		{
			char name[128];

			snprintf(name, sizeof(name), "%s.%s", table.u.tab.key[section_index], section.u.tab.key[key_index]);
			/* (each weapon's offsets: config_weapons_read says what is wrong
			in them) */
			if (!strcmp(name, CONFIG_WEAPON_TABLE))
				continue;
			if (config_setting_index(name) < 0 && !config_setting_retired(name))
				config_report_unknown_key(section.u.tab.value[key_index].lineno, name);
		}
	}
}

/* the most lines of a file that cannot be read that are skipped to read
the rest */
#define CONFIG_MAXIMUM_SKIPPED_LINES 16

/* the line a parse error is on ("(line 12) ..."), or 0 */
static int config_error_line(const char *message)
{
	const char *at = strstr(message, "(line ");
	int line = 0;

	if (!at || sscanf(at, "(line %d)", &line) != 1)
		return 0;
	return line;
}

/* whether length bytes of text are word, in any case (ASCII) */
static int config_word_is(const char *text, size_t length, const char *word)
{
	size_t index;

	if (strlen(word) != length)
		return 0;
	for (index = 0; index < length; index++)
	{
		if (tolower((unsigned char)text[index]) != word[index])
			return 0;
	}
	return 1;
}

/* the line of text that cannot be read, said in the log with what likely
makes it so, and emptied (its number kept for the lines after it): returns
whether it was there */
static int config_skip_line(char *text, int line_number, const char *message)
{
	char *line = text, *end, *value, *value_end;
	const char *reason = strchr(message, ')');
	char key[64] = "";
	char hint[160] = "";
	int number;

	for (number = 1; number < line_number && *line; number++)
		line += strcspn(line, "\n") + (line[strcspn(line, "\n")] ? 1 : 0);
	if (line_number < 1 || number != line_number || !*line)
		return 0;
	end = line + strcspn(line, "\n");
	reason = reason ? reason + 1 : message;
	while (*reason == ' ')
		reason++;
	/* "key = value": the value as written, to the end of the line or a
	comment */
	value = memchr(line, '=', (size_t)(end - line));
	if (value)
	{
		char *key_start = line, *key_end = value;

		while (key_start < key_end && (*key_start == ' ' || *key_start == '\t'))
			key_start++;
		while (key_end > key_start && (key_end[-1] == ' ' || key_end[-1] == '\t'))
			key_end--;
		snprintf(key, sizeof(key), "%.*s", (int)(key_end - key_start), key_start);
		value++;
		while (value < end && (*value == ' ' || *value == '\t'))
			value++;
		value_end = value + strcspn(value, "#\n");
		if (value_end > end)
			value_end = end;
		while (value_end > value && (value_end[-1] == ' ' || value_end[-1] == '\t' || value_end[-1] == '\r'))
			value_end--;
		if (config_word_is(value, (size_t)(value_end - value), "true") ||
			config_word_is(value, (size_t)(value_end - value), "false"))
		{
			snprintf(hint, sizeof(hint), ": true and false are lowercase, %s = %.*s", key, (int)(value_end - value),
				value_end - value == 4 ? "true" : "false");
		}
		else if (value < value_end && isalpha((unsigned char)*value))
		{
			snprintf(hint, sizeof(hint), ": text needs quotes, %s = \"%.*s\"", key, (int)(value_end - value), value);
		}
		/* (a Windows path in double quotes: its backslashes are escapes
		there, "C:\Steam" a bad one; in single quotes they are the text) */
		else if (value_end - value > 2 && *value == '"' && value_end[-1] == '"' &&
			memchr(value, '\\', (size_t)(value_end - value)))
		{
			snprintf(hint, sizeof(hint), ": a Windows path goes in single quotes, %s = '%.*s'", key,
				(int)(value_end - value - 2), value + 1);
		}
	}
	platform_log("config.toml line %d cannot be read (%s), so it is skipped%s", line_number, reason, hint);
	memset(line, ' ', (size_t)(end - line));
	return 1;
}

#ifndef HALO_ANDROID
/* a config.toml the game never reads, likely edited in its place: said in
the log, with the one it reads (path) */
static void config_report_unread(const char *path)
{
	char other[1100];
#ifndef HALO_WINDOWS
	/* in the folder the game was started from, when that is not the
	executable's (the game's is beside the executable) */
	char folder[1024];

	if (getcwd(folder, sizeof(folder)))
	{
		snprintf(other, sizeof(other), "%s/config.toml", folder);
		if (strcmp(other, path) && SDL_GetPathInfo(other, NULL))
		{
			SDL_PathInfo mine, theirs;

			/* (the same file by another name is the one read) */
			if (!SDL_GetPathInfo(path, &mine) || !SDL_GetPathInfo(other, &theirs) ||
				mine.size != theirs.size || mine.modify_time != theirs.modify_time)
			{
				platform_log("settings: %s is not read; the game's settings are %s", other, path);
			}
		}
	}
#endif
	/* the file saved with .txt after it, by an editor that adds it (and
	Windows Explorer hides it) */
	snprintf(other, sizeof(other), "%s.txt", path);
	if (SDL_GetPathInfo(other, NULL))
	{
#ifdef HALO_WINDOWS
		platform_log("settings: %s is not read: Windows saved it as config.toml.txt; rename it to config.toml", other);
#else
		platform_log("settings: %s is not read; rename it to config.toml", other);
#endif
	}
}
#endif

/* ---------- words */

/* the settings that take one of a few words: one in any case is taken (as
written here: "Windowed" is "windowed"), and another is said once in the
log */
static const struct
{
	const char *name;
	/* NULL ended; "" where empty is one */
	const char *words[24];
	/* what the game does with another, for the log (NULL: not said) */
	const char *otherwise;
} config_words[] =
{
	{ "display.mode", { "", "fullscreen", "borderless", "windowed", NULL }, "display.fullscreen's" },
	{ "display.benchmark_pacing", { "uncapped", "settings", NULL }, NULL },
	{ "display.benchmark_player", { "bot", "scripted", NULL }, NULL },
	{ "display.resolution_scaling", { "native", "original", NULL }, NULL },
	{ "display.anti_aliasing", { "off", "fxaa", "smaa", "ssaa2x", "msaa2x", "msaa4x", NULL }, NULL },
	{ "display.ambient_occlusion", { "off", "world", "ray_traced", NULL }, "off" },
	{ "display.temporal_aa", { "off", "fsr", "dlss", "metalfx", NULL }, "off" },
	{ "display.frame_generation", { "off", "dlss", NULL }, "off" },
	{ "display.safe_graphics_offer", { "ask", "off", NULL }, "off" },
	{ "display.shadows", { "classic", "ray_traced", NULL }, "classic" },
	{ "debug.rt_render_geometry", { "auto", "on", "off", NULL }, "auto" },
	{ "display.ray_tracing", { "auto", "on", "off", NULL }, "off" },
	{ "display.astc_textures", { "auto", "always", "off", NULL }, NULL },
	{ "display.picture_position", { "center", "top", "bottom", NULL }, NULL },
	{ "display.orientation", { "landscape", "portrait", "auto", NULL }, NULL },
	{ "display.picture_shape", { "4:3", "16:9", NULL }, NULL },
	{ "display.frame_style", { "plain", "halo", "xbox", NULL }, NULL },
	{ "display.hud_button_style", { "classic", "gems", "menu_gems", NULL }, NULL },
	{ "display.hud_button_style_xbox", { "classic", "gems", "menu_gems", "dark_gems", "xbox_modern", NULL }, NULL },
	{ "display.hud_bumper_style", { "original", "modern", NULL }, NULL },
	{ "display.hud_button_style_ps", { "ps_classic", "ps_gems", "ps_dark_gems", "ps_modern", NULL }, NULL },
	{ "display.hud_button_style_switch", { "switch_classic", "switch_gems", "switch_modern", NULL }, NULL },
	{ "display.spartan_link", { "small", "medium", "large", "off", NULL }, NULL },
	{ "display.spartan_link_position", { "bottom", "top", NULL }, NULL },
	{ "display.menus", { "pc", "xbox", NULL }, NULL },
	{ "display.menu_engine", { "classic", "new", NULL }, NULL },
	{ "display.menu_cursor", { "on", "off", "small", "medium", "large", "extra_large", NULL }, "on" },
	{ "display.player_names", { "all", "allies", "enemies", "none", NULL }, NULL },
	{ "display.scoreboard_team_layout", { "teams", "score", NULL }, NULL },
	{ "display.chat_style", { "colors", "white", NULL }, NULL },
	{ "display.subtitles_language", { "game", "english", "french", "german", "italian", "spanish", "latam_spanish",
		"portuguese", "japanese", "korean", "chinese", "chinese_simplified", NULL }, "game" },
	{ "display.color_filter", { "off", "protan", "deutan", "tritan", NULL }, "off" },
	{ "display.subtitles_plate", { "standard", "solid", "none", NULL }, "standard" },
	{ "display.shield_glow_intensity", { "default", "light_show", NULL }, NULL },
	{ "display.shield_color", { "default", "white", "black", "red", "blue", "gray", "yellow", "green", "pink",
		"purple", "cyan", "cobalt", "orange", "teal", "sage", "brown", "tan", "maroon", "salmon", NULL }, NULL },
	{ "audio.resampler", { "xbox", "sinc", "linear", NULL }, NULL },
	{ "audio.propagation", { "xbox", "enhanced", "inhouse", NULL }, NULL },
	{ "audio.spatial", { "auto", "headphones", "speakers", "transaural", NULL }, "auto" },
	{ "audio.speaker_render", { "xbox", "panned", NULL }, "xbox" },
	{ "audio.listening_mode", { "default", "night", NULL }, "default" },
	{ "debug.audio_record_format", { "float", "stereo16", NULL }, "float" },
	{ "audio.voice_chat", { "push_to_talk", "open_mic", "off", NULL }, NULL },
	{ "input.touch_controls", { "auto", "on", "off", NULL }, NULL },
	{ "input.touch_crouch", { "toggle", "hold", NULL }, NULL },
	{ "input.crouch", { "hold", "toggle", NULL }, NULL },
	{ "input.walk", { "hold", "toggle", NULL }, NULL },
	{ "input.gyro_aim", { "off", "on", "hold", "pause", "touch", NULL }, NULL },
	{ "input.gyro_button", { "touchpad", "left_paddle", "right_paddle", "misc", "left_bumper", "right_bumper",
		"left_trigger", "right_trigger", "left_stick", "right_stick", NULL }, NULL },
	{ "input.gyro_space", { "player", "local", NULL }, NULL },
	{ "input.gyro_smoothing", { "off", "low", "medium", "high", NULL }, "medium" },
	{ "input.touch_gyro_smoothing", { "off", "low", "medium", "high", NULL }, "off" },
	{ "input.button_prompts", { "auto", "controller", "keyboard", NULL }, NULL },
	{ "input.keyboard_layout", { "auto", "qwerty", "azerty", "qwertz", "swedish", "norwegian", "danish", "spanish",
		"portuguese", NULL }, "qwerty" },
	{ "input.zoom_sensitivity", { "cs2", "halo", NULL }, "cs2" },
	{ "game.console_log", { "important", "all", "none", NULL }, NULL },
	{ "game.spectate_on_death", { "teammates", "off", NULL }, NULL },
	{ "game.priority", { "normal", "inherit", NULL }, NULL },
	{ "game.language", { "", "ja", "de", "fr", "es", "it", NULL }, NULL },
	{ "network.game_mode", { "openh1", "legacy", "standard", NULL }, NULL },
	{ "network.browser_tick", { "any", "30", "60", "120", "legacy", NULL }, "any" },
	{ "network.browser_game_type", { "any", "slayer", "team_slayer", "ctf", "oddball", "king", "race", "swat",
		"infection", "gun_game", "coop", "pro_2v2", NULL }, "any" },
	{ "network.coop_join", { "friends", "anyone", "invite", NULL }, "friends" },
	{ "network.coop_team_wipe", { "respawn", "auto", "revert", NULL }, "respawn" },
	{ "network.browser_tab", { "all", "dedicated", "openh1", "legacy", "coop", "favorites", NULL }, "all" },
	{ "network.browser_sort", { "players", "ping", "server", "map", "mode", NULL }, "players" },
	{ "server.game_mode", { "openh1_120", "openh1_60", "openh1_30", "legacy", NULL }, NULL },
	{ "network.text_chat", { "on", "links", "off", NULL }, NULL },
	{ "server.chat_filter", { "off", "censor", "block", NULL }, NULL },
	{ "server.chat_filter_slurs", { "off", "severe", "strong", "mild", NULL }, NULL },
	{ "server.chat_filter_swearing", { "off", "severe", "strong", "mild", NULL }, NULL },
	{ "server.chat_filter_insults", { "off", "severe", "strong", "mild", NULL }, NULL },
	{ "server.vpn_policy", { "link", "block", "off", NULL }, NULL },
	{ "server.vpn_fail", { "open", "closed", NULL }, NULL },
	{ "network.votekick_threshold", { "dynamic", "static", NULL }, NULL },
	{ "server.coop_bsp_switch", { "majority", "anyone", NULL }, NULL },
	{ "network.link_share", { "when_needed", "always", "never", NULL }, NULL },
	{ "network.voice_mode", { "off", "team_proximity", "team_enemy_proximity", "team_global",
		"team_global_enemy_proximity", NULL }, NULL },
	{ "network.coop_friendly_fire", { "off", "on", "shields_only", "explosives_only", NULL }, NULL },
	{ "network.shield_effects", { "stock", "glow", "light_show", "overshield", "glow_overshield",
		"light_show_overshield", "players", NULL }, NULL },
	{ "network.time_of_day", { "default", "dawn", "morning", "noon", "golden_hour", "sunset",
		"twilight", "cycle", "players", NULL }, NULL },
	{ "display.time_of_day", { "default", "dawn", "morning", "noon", "golden_hour", "sunset",
		"twilight", "cycle", NULL }, NULL },
	{ "network.coop_enemies_mode", { "none", "per_player", "multiplier", NULL }, NULL },
	{ "campaign.bigger_battles", { "off", "2x", "3x", NULL }, NULL },
	{ "streamer.slurs", { "off", "severe", "strong", "mild", NULL }, NULL },
	{ "streamer.swearing", { "off", "severe", "strong", "mild", NULL }, NULL },
	{ "streamer.insults", { "off", "severe", "strong", "mild", NULL }, NULL },
	{ "crash_reports.upload", { "ask", "yes", "no", NULL }, NULL },
};

#define NUMBER_OF_CONFIG_WORDS (sizeof(config_words) / sizeof(config_words[0]))

/* the word settings' values as their readers compare them (lowercase), and
the log told of one that is none of its words */
static void config_check_words(void)
{
	size_t word_index;

	for (word_index = 0; word_index < NUMBER_OF_CONFIG_WORDS; word_index++)
	{
		long index = config_setting_index(config_words[word_index].name);
		const char *const *words = config_words[word_index].words;
		struct config_value *value;
		char list[400] = "";
		size_t word;

		if (index < 0 || !(config_settings[index].platforms & CONFIG_PLATFORM))
			continue;
		value = &config_values[index];
		/* (an older version's word, as this version names it: from the
		environment, or a file that could not be written) */
		{
			const char *renamed = config_renamed_word(config_words[word_index].name, value->string);

			if (renamed)
			{
				free(value->string);
				value->string = strdup(renamed);
			}
		}
		for (word = 0; words[word] && !config_word_is(value->string, strlen(value->string), words[word]); word++)
		{
		}
		if (words[word])
		{
			if (strcmp(value->string, words[word]))
			{
				free(value->string);
				value->string = strdup(words[word]);
			}
			continue;
		}
		/* ("a", "b" or "c", and "or empty" for "") */
		for (word = 0; words[word]; word++)
		{
			size_t length = strlen(list);

			if (!words[word][0])
				continue;
			snprintf(list + length, sizeof(list) - length, "%s\"%s\"",
				!length ? "" : !words[word + 1] && words[0][0] ? " or " : ", ", words[word]);
		}
		if (!words[0][0])
			snprintf(list + strlen(list), sizeof(list) - strlen(list), " or empty");
		platform_log("settings: %s = \"%s\" is not %s%s%s", config_words[word_index].name, value->string, list,
			config_words[word_index].otherwise ? "; using " : "",
			config_words[word_index].otherwise ? config_words[word_index].otherwise : "");
	}
}

/* the passwords a file may hold instead of their variable (a container's
secrets): <variable>_FILE names it, and its first line is the value */
static const char *const config_secret_files[] =
{
	"server.password", "server.web_password", "server.web_owner_password", "server.web_moderator_password",
	"server.web_viewer_password",
};
#define NUMBER_OF_CONFIG_SECRET_FILES (sizeof(config_secret_files) / sizeof(config_secret_files[0]))

/* the value of the setting's <variable>_FILE (read once, at the first
question: a file changed after the start is not read again), NULL if
there is none, it cannot be read or its first line is empty */
static const char *config_environment_file(const struct config_setting *setting)
{
	static char values[NUMBER_OF_CONFIG_SECRET_FILES][512];
	static signed char read[NUMBER_OF_CONFIG_SECRET_FILES];
	size_t index;

	for (index = 0; index < NUMBER_OF_CONFIG_SECRET_FILES && strcmp(config_secret_files[index], setting->name); index++)
	{
	}
	if (index == NUMBER_OF_CONFIG_SECRET_FILES || !setting->environment)
		return NULL;
	if (!read[index])
	{
		char variable[96];
		const char *path;
		char *text;
		size_t size = 0, length;

		read[index] = -1;
		snprintf(variable, sizeof(variable), "%s_FILE", setting->environment);
		path = getenv(variable);
		if (!path || !path[0])
			return NULL;
		text = config_read_file(path, &size);
		if (!text)
		{
			platform_log("settings: %s names %s, which cannot be read: %s is not set by it", variable, path,
				setting->name);
			return NULL;
		}
		/* (the first line, its CR and LF off) */
		length = strcspn(text, "\n");
		if (length && text[length - 1] == '\r')
			length--;
		if (length >= sizeof(values[index]))
		{
			platform_log("settings: the first line of %s (%s) is longer than %d characters: %s is not set by it",
				path, variable, (int)sizeof(values[index]) - 1, setting->name);
			length = 0;
		}
		memcpy(values[index], text, length);
		values[index][length] = 0;
		memset(text, 0, size);
		free(text);
		read[index] = length ? 1 : -1;
	}
	return read[index] > 0 ? values[index] : NULL;
}

/* a setting's environment variable, NULL if it is not set; a dedicated
server's settings' empty ones are not set either (a panel passes every
variable it has, empty ones too: an empty password must not stand for one).
A password's variable that is not set may be read from its file
(<variable>_FILE: config_environment_file) */
static const char *config_environment(const struct config_setting *setting)
{
	const char *environment = setting->environment ? getenv(setting->environment) : NULL;

	if (environment && !environment[0] &&
		(setting->platforms == _platform_server || !strcmp(setting->name, "network.public_address")))
	{
		environment = NULL;
	}
	if (!environment)
		environment = config_environment_file(setting);
	return environment;
}

#ifndef HALO_ANDROID
/* a dedicated server (port/linux/src/server_mode.c) has no window, sound,
microphone or player, never asks anything, and is reached only as its
settings say, whatever the file and the environment say of these (for this
run: nothing of it is written) */
/* halo --probe: no window, sound, update, Discord or menus' test; the
network test's probe, and a deadline (internet play as set: on by default,
which an invite needs) */
static void config_apply_probe_mode(void)
{
	static const char *const forced[][2] =
	{
		{ "debug.null_renderer", "true" },
		{ "debug.hidden_window", "true" },
		{ "display.fullscreen", "false" },
		{ "audio.enabled", "false" },
		{ "audio.voice_chat", "off" },
		{ "network.join_from_clipboard", "false" },
		{ "update.auto", "false" },
		{ "crash_reports.upload", "no" },
		{ "discord.application_id", "" },
		{ "debug.network_test", "probe" },
		{ "server.enabled", "false" },
		{ "debug.test_input", "" },
		{ "debug.menu_open", "" },
		{ "debug.menu_layout", "" },
		{ "debug.menu_tour", "" },
		{ "debug.menu_studio", "" },
		{ "debug.exit_after", "45" },
	};
	size_t index;

	for (index = 0; index < sizeof(forced) / sizeof(forced[0]); index++)
	{
		long found = config_setting_index(forced[index][0]);

		if (found >= 0)
			config_set_from_text(&config_values[found], config_settings[found].type, forced[index][1]);
	}
}

static void config_apply_server_mode(void)
{
	static const char *const forced[][2] =
	{
		{ "server.enabled", "true" },
		{ "debug.null_renderer", "true" },
		{ "debug.hidden_window", "true" },
		{ "display.fullscreen", "false" },
		{ "display.vsync", "false" },
		{ "display.interpolation", "false" },
		{ "display.high_res_hud", "false" },
		{ "display.high_res_text", "false" },
		{ "display.anti_aliasing", "off" },
		{ "audio.enabled", "false" },
		{ "audio.voice_chat", "off" },
		{ "network.join_from_clipboard", "false" },
		{ "update.auto", "false" },
		{ "crash_reports.upload", "no" },
		{ "discord.application_id", "" },
		{ "debug.network_test", "" },
		{ "debug.test_input", "" },
		{ "debug.menu_open", "" },
		{ "debug.menu_layout", "" },
		{ "debug.menu_tour", "" },
		{ "debug.menu_studio", "" },
	};
	const char *tunnel_port = getenv("HALO_NET_TUNNEL_PORT");
	size_t index;

	for (index = 0; index < sizeof(forced) / sizeof(forced[0]); index++)
	{
		long found = config_setting_index(forced[index][0]);

		/* (but the network test's "log", which hosts and joins nothing: each
		second's state of the game the server plays, the tests' figures) */
		if (found >= 0 && !(!strcmp(forced[index][0], "debug.network_test") && config_values[found].string &&
			!strcmp(config_values[found].string, "log")))
		{
			config_set_from_text(&config_values[found], config_settings[found].type, forced[index][1]);
		}
	}
	/* (the tunnel's port fixed, Halo PC's 2302, unless one is given: a
	server's players and firewall need to know it; a router asked to
	forward it only as server.upnp says) */
	if ((!tunnel_port || !*tunnel_port) && !config_values[config_setting_index("network.tunnel_port")].integer)
		config_values[config_setting_index("network.tunnel_port")].integer = 2302;
	config_values[config_setting_index("network.allow_upnp")].boolean =
		config_values[config_setting_index("server.upnp")].boolean;
}
#endif

/* config.toml's weapons' tables read (config_weapons_read) */
static void config_weapons_read_global(toml_datum_t table);

static void config_load(void)
{
	char path[1024];
	size_t size = 0;
	char *text;
	size_t index;

	for (index = 0; index < NUMBER_OF_CONFIG_SETTINGS; index++)
	{
		const char *default_value = config_default_of(&config_settings[index]);

		if (config_settings[index].type == _config_string)
		{
			/* written as a TOML basic string without escapes */
			size_t length = strlen(default_value);

			config_values[index].string = length >= 2 ? config_copy(default_value + 1, length - 2) : strdup("");
		}
		else
		{
			config_set_from_text(&config_values[index], config_settings[index].type, default_value);
		}
	}

	config_path(path, sizeof(path));
#ifndef HALO_ANDROID
	config_report_unread(path);
	/* (a dedicated server's file has its settings too: asked for by the
	command line or the environment, or by the file's server.enabled; a
	probe is never one, whatever they say) */
	config_probe_mode = config_argument("--probe", NULL, 0);
	{
		const char *environment = getenv("HALO_SERVER");

		config_server_mode = !config_probe_mode && (config_argument("--server", NULL, 0) ||
			(environment && config_environment_set(environment)));
	}
	/* (a run that only answers its command line, halo --version, writes no
	settings: the file read is left as it is) */
	config_answer_only = config_argument("--help", NULL, 0) || config_argument("--version", NULL, 0) ||
		config_argument("--keygen", NULL, 0) || config_argument("--sign", NULL, 0) || config_probe_mode ||
		config_argument("--relay", NULL, 0) || config_argument("--import-maps", NULL, 0);
#endif
	text = config_read_file(path, &size);
	if (text)
	{
		char *joined = config_join_sections(text);
		char *migrated;
		toml_result_t result;
		int skipped = 0;

		if (joined)
		{
			free(text);
			text = joined;
			size = strlen(text);
		}
		result = toml_parse(text, (int)size);
		/* (a line that cannot be read is skipped, in memory, so that the
		rest is) */
		while (!result.ok && skipped < CONFIG_MAXIMUM_SKIPPED_LINES &&
			config_skip_line(text, config_error_line(result.errmsg), result.errmsg))
		{
			toml_free(result);
			result = toml_parse(text, (int)strlen(text));
			skipped++;
		}
		migrated = result.ok && !skipped ? config_migrate(text, result.toptab) : NULL;
		if (migrated)
		{
			toml_free(result);
			free(text);
			text = migrated;
			result = toml_parse(text, (int)strlen(text));
		}
		/* (the mouse's settings in CS2's units, once) */
		if (result.ok && !skipped)
		{
			char *mouse = config_migrate_mouse(text, result.toptab);

			if (mouse)
			{
				toml_free(result);
				free(text);
				text = mouse;
				result = toml_parse(text, (int)strlen(text));
				migrated = text;
			}
		}
		/* (an older version's words, as this version names them) */
		if (result.ok && !skipped)
		{
			char *words = config_migrate_words(text, result.toptab);

			if (words)
			{
				toml_free(result);
				free(text);
				text = words;
				result = toml_parse(text, (int)strlen(text));
				migrated = text;
			}
		}
		/* (an older version's "ssaa2x", display.supersampling's now) */
		if (result.ok && !skipped)
		{
			char *supersampling = config_migrate_supersampling(text, result.toptab);

			if (supersampling)
			{
				toml_free(result);
				free(text);
				text = supersampling;
				result = toml_parse(text, (int)strlen(text));
				migrated = text;
			}
		}
		/* (the frame rate counter's older settings, display.perf_overlay's
		now) */
		if (result.ok && !skipped)
		{
			char *frame_rate = config_migrate_frame_rate(text, result.toptab);

			if (frame_rate)
			{
				toml_free(result);
				free(text);
				text = frame_rate;
				result = toml_parse(text, (int)strlen(text));
				migrated = text;
			}
		}
		/* (the settings an older version had) */
		if (result.ok && !skipped)
		{
			char *retired = config_migrate_retired(text);

			if (retired)
			{
				toml_free(result);
				free(text);
				text = retired;
				result = toml_parse(text, (int)strlen(text));
				migrated = text;
			}
		}
		if (result.ok)
		{
			char *completed;

			if (joined && !skipped && !config_answer_only)
			{
				if (config_write_file(path, text))
					platform_log("settings: joined the sections %s had twice", path);
				else
					platform_log("settings: cannot write %s", path);
			}
			for (index = 0; index < NUMBER_OF_CONFIG_SETTINGS; index++)
				config_set[index] = (unsigned char)config_set_from_file(&config_values[index], &config_settings[index],
					result.toptab);
			config_weapons_read_global(result.toptab);
#ifndef HALO_ANDROID
			if (config_values[config_setting_index("server.enabled")].boolean && !config_probe_mode)
				config_server_mode = 1;
#endif
			config_report_unknown_keys(result.toptab);
			platform_log("settings: %s", path);
			/* (a file with lines skipped is left as the player wrote it, to
			be fixed) */
			if (skipped)
			{
				platform_log("settings: %d line%s of config.toml skipped; every other setting in it is used", skipped,
					skipped == 1 ? "" : "s");
			}
			else if (!config_answer_only)
			{
				completed = config_add_missing(text, result.toptab);
				if ((completed || migrated) && !config_write_file(path, completed ? completed : text))
					platform_log("settings: cannot write %s", path);
				free(completed);
			}
		}
		else
		{
			platform_log("config.toml cannot be read (%s): every setting is at its default until that is fixed "
				"(a word value needs quotes: menus = \"pc\")", result.errmsg);
		}
		toml_free(result);
		free(text);
	}
	else if (!config_answer_only)
	{
		char *defaults = config_default_text();

		if (defaults && config_write_file(path, defaults))
			platform_log("settings: wrote the defaults to %s", path);
		else
			platform_log("settings: cannot write %s; using the defaults", path);
		free(defaults);
	}

	for (index = 0; index < NUMBER_OF_CONFIG_SETTINGS; index++)
	{
		const struct config_setting *setting = &config_settings[index];
		const char *environment = config_environment(setting);

		if (!environment || (setting->environment_style != _environment_value && !config_environment_set(environment)))
			continue;
		switch (setting->environment_style)
		{
		case _environment_value:
			config_set_from_text(&config_values[index], setting->type, environment);
			break;
		case _environment_set_is_true:
			config_values[index].boolean = 1;
			break;
		case _environment_set_is_false:
			config_values[index].boolean = 0;
			break;
		}
		config_set[index] = 1;
		config_pinned[index] = 1;
	}

	{
		const char *graphics = config_values[config_setting_index("display.graphics")].string;

		if (strcmp(graphics, "classic") && strcmp(graphics, "enhanced"))
			platform_log("settings: display.graphics \"%s\" is unknown, so enhanced", graphics);
		config_graphics_apply();
	}
	config_battery_values_set();
#ifndef HALO_ANDROID
	if (config_server_mode)
		config_apply_server_mode();
	else if (config_probe_mode)
		config_apply_probe_mode();
#endif
	config_check_words();
}

/* the file read, the first time a setting is asked for (once read, a
setting is read without the lock: what is read every frame) */
static void config_ensure_loaded(void)
{
	if (__atomic_load_n(&config_loaded, __ATOMIC_ACQUIRE))
		return;
	pthread_mutex_lock(&config_lock);
	if (!config_loaded)
	{
		config_load();
		__atomic_store_n(&config_loaded, 1, __ATOMIC_RELEASE);
	}
	pthread_mutex_unlock(&config_lock);
}

static const struct config_value *config_value(const char *name, enum config_type type)
{
	static const struct config_value none = { 0, 0, 0.0, "" };
	long index;

	config_ensure_loaded();
	index = config_setting_index(name);
	if (index < 0 || config_settings[index].type != type)
	{
		platform_log("settings: no %s setting %s", type == _config_string ? "string" : "such", name);
		return &none;
	}
	return &config_values[index];
}

/* ---------- the menus' pictures' view (port/linux/game/menu_pictures_render.c)

While the menus' pictures are rendered, the settings of the player's view
that would change a pose's picture are read at the stock view's values: the
pose's own field of view, no Panini projection, the reticle in the middle,
every line drawn. Nothing of the player's is changed or written. */
static const char *const config_picture_view_settings[][2] =
{
	{ "display.fov", "0" },
	{ "display.vehicle_fov", "default" },
	{ "display.viewmodel_fov", "0" },
	{ "display.panini", "0" },
	{ "display.panini_vertical", "0" },
	{ "display.lowered_reticle", "false" },
	{ "display.resolution_scaling", "native" },
};
static int config_picture_viewing;
static struct config_value config_picture_view_values[sizeof(config_picture_view_settings) /
	sizeof(config_picture_view_settings[0])];

void config_picture_view(int on)
{
	static int made;
	size_t entry;

	config_ensure_loaded();
	pthread_mutex_lock(&config_lock);
	for (entry = 0; !made && entry < sizeof(config_picture_view_settings) / sizeof(config_picture_view_settings[0]);
		entry++)
	{
		long setting = config_setting_index(config_picture_view_settings[entry][0]);

		if (setting >= 0)
			config_set_from_text(&config_picture_view_values[entry], config_settings[setting].type,
				config_picture_view_settings[entry][1]);
	}
	made = 1;
	if (!config_picture_viewing != !on)
	{
		config_picture_viewing = on != 0;
		/* (what keeps one of them reads it again) */
		config_change_count++;
	}
	pthread_mutex_unlock(&config_lock);
}

/* a setting's value as the game reads it: the menus' pictures' view's
while they are rendered (config_picture_viewing), else battery saver's
where it chooses it (config_battery_saving) */
static const struct config_value *config_read(const char *name, enum config_type type)
{
	const struct config_value *value = config_value(name, type);
	long setting, entry;

	if (config_picture_viewing)
	{
		for (entry = 0; entry < (long)(sizeof(config_picture_view_settings) / sizeof(config_picture_view_settings[0]));
			entry++)
		{
			if (!strcmp(name, config_picture_view_settings[entry][0]))
				return value == &config_values[config_setting_index(name)] ? &config_picture_view_values[entry] : value;
		}
	}
	if (!config_battery_saving)
		return value;
	setting = config_setting_index(name);
	entry = config_graphics_entry(setting);
	if (entry >= 0)
		return !config_graphics[entry].simulation && config_settings[setting].type == type && !config_set[setting] ?
			&config_battery_values[entry] : value;
	entry = config_ray_tracing_entry(setting);
	return entry >= 0 && config_settings[setting].type == type && !config_set[setting] ?
		&config_ray_tracing_off[entry] : value;
}

/* ---------- writing a setting */

/* the line's key, if it is "key = ..." (after spaces), or (commented) a
commented default "# key = ..." (CONFIG_DEFAULTS_NOTE) */
static int config_line_key(const char *line, const char *end, const char *key, int commented)
{
	size_t length = strlen(key);

	while (line < end && (*line == ' ' || *line == '\t'))
		line++;
	if (commented)
	{
		if (line >= end || *line != '#')
			return 0;
		line++;
		while (line < end && (*line == ' ' || *line == '\t'))
			line++;
	}
	if ((size_t)(end - line) <= length || strncmp(line, key, length) != 0)
		return 0;
	line += length;
	while (line < end && (*line == ' ' || *line == '\t'))
		line++;
	return line < end && *line == '=';
}

/* the section the line opens, if it is "[section]" (after spaces). A name
longer than size is cut short, still a section's line: a weapon's table
(display.viewmodel_weapon."<tag path>") ends the section before it */
static int config_line_section(const char *line, const char *end, char *section, size_t size)
{
	const char *close;
	size_t length;

	while (line < end && (*line == ' ' || *line == '\t'))
		line++;
	if (line >= end || *line != '[' || !size)
		return 0;
	close = memchr(line, ']', (size_t)(end - line));
	if (!close)
		return 0;
	length = (size_t)(close - line - 1);
	if (length >= size)
		length = size - 1;
	memcpy(section, line + 1, length);
	section[length] = 0;
	return 1;
}

/* the key's line in the section of text (commented: its commented
default's), or NULL */
static const char *config_find_line(const char *text, const char *section, const char *key, int commented)
{
	char current[64] = "";
	int in_section = 0;
	const char *line;

	for (line = text; *line;)
	{
		const char *end = line + strcspn(line, "\n");

		if (config_line_section(line, end, current, sizeof(current)))
			in_section = !strcmp(current, section);
		else if (in_section && config_line_key(line, end, key, commented))
			return line;
		line = *end ? end + 1 : end;
	}
	return NULL;
}

/* text with line_text (a line, its new line included) for the key in the
section: in place of the key's line, else of its commented default, else
at the end of the section (or of the file, in a new section); the rest kept
as it is. NULL if out of memory */
static char *config_set_line(const char *text, const char *section, const char *key, const char *line_text)
{
	const char *found = config_find_line(text, section, key, 0);
	struct config_text out = { NULL, 0, 0 };
	char current[64] = "";
	const char *line;
	int written = 0, in_section = 0;

	if (!found)
		found = config_find_line(text, section, key, 1);
	for (line = text; *line;)
	{
		const char *end = line + strcspn(line, "\n");
		const char *next = *end ? end + 1 : end;

		if (config_line_section(line, end, current, sizeof(current)))
		{
			/* (leaving the section without the key: it goes at its end) */
			if (in_section && !written)
			{
				config_append(&out, line_text);
				written = 1;
			}
			in_section = !strcmp(current, section);
		}
		else if (line == found)
		{
			config_append(&out, line_text);
			written = 1;
			line = next;
			continue;
		}
		{
			char *copy = config_copy(line, (size_t)(next - line));

			if (copy)
			{
				config_append(&out, copy);
				free(copy);
			}
		}
		line = next;
	}
	if (!written)
	{
		if (out.length && out.buffer[out.length - 1] != '\n')
			config_append(&out, "\n");
		if (!in_section)
		{
			char header[80];

			snprintf(header, sizeof(header), "\n[%s]\n", section);
			config_append(&out, header);
		}
		config_append(&out, line_text);
	}
	return out.buffer;
}

/* a setting's line in a file, "key = value" and its new line (its value as
TOML has it: a string's quoted and escaped); line_size: at least
strlen(key) + 6 times the value's length + 64 */
static void config_value_line(long index, const struct config_value *value, const char *key, char *line_text,
	size_t line_size)
{
	switch (config_settings[index].type)
	{
	case _config_boolean:
		snprintf(line_text, line_size, "%s = %s\n", key, value->boolean ? "true" : "false");
		break;
	case _config_integer:
		snprintf(line_text, line_size, "%s = %ld\n", key, value->integer);
		break;
	case _config_real:
		/* (with its point: TOML reads 1 as an integer) */
		snprintf(line_text, line_size, "%s = %.15g", key, value->real);
		if (!strpbrk(line_text + strlen(key) + 3, ".en"))
			strcat(line_text, ".0");
		strcat(line_text, "\n");
		break;
	case _config_string:
	{
		char *end;
		const char *character;

		/* (a number unquoted, for one that takes a word or a number) */
		if (config_string_takes_number(&config_settings[index]) &&
			config_text_is_number(value->string))
		{
			snprintf(line_text, line_size, "%s = %s\n", key, value->string);
			break;
		}
		end = line_text + snprintf(line_text, line_size, "%s = \"", key);

		/* (a TOML basic string: quotes and backslashes escaped, and control
		characters, so that a value cannot end its line) */
		for (character = value->string; *character; character++)
		{
			if ((unsigned char)*character < 0x20 || *character == 0x7F)
			{
				end += sprintf(end, "\\u%04x", (unsigned)(unsigned char)*character);
				continue;
			}
			if (*character == '"' || *character == '\\')
				*end++ = '\\';
			*end++ = *character;
		}
		strcpy(end, "\"\n");
		break;
	}
	}
}

/* the longest string config_write takes */
#define CONFIG_MAXIMUM_WRITTEN_STRING 4096

/* sets a setting, for now and in config.toml, from its value as text
("true", "60", "1.5", "all"): its line there is changed (or its commented
default, or added), the rest of the file kept as it is */
int config_write(const char *name, const char *value)
{
	const char *dot = strchr(name, '.');
	long index = config_setting_index(name);
	char section[64], key[64], path[1024];
	size_t size = 0, line_size;
	char *text, *updated, *line_text;
	int succeeded;

	/* (a string as long as a server's rotation, server_rotation.h's
	SERVER_ROTATION_MAXIMUM_TEXT; any other value is a word or a number) */
	if (index < 0 || !dot || (size_t)(dot - name) >= sizeof(section) ||
		strlen(value) > (config_settings[index].type == _config_string ? CONFIG_MAXIMUM_WRITTEN_STRING : 256))
	{
		return 0;
	}
	/* (the line: its key, and its value with each character escaped as
	\uXXXX at most; display.graphics's lines of the others it chooses fit
	too) */
	line_size = strlen(dot + 1) + 6 * strlen(value) + 64;
	if (line_size < 600)
		line_size = 600;
	line_text = malloc(line_size);
	if (!line_text)
		return 0;
	/* (the file read first, as the other settings are) */
	config_value(name, config_settings[index].type);
	pthread_mutex_lock(&config_lock);
	config_set_from_text(&config_values[index], config_settings[index].type, value);
	/* (a run that only answers its command line, a probe's too, writes
	nothing: the value is this run's alone) */
	if (config_answer_only)
	{
		config_change_count++;
		pthread_mutex_unlock(&config_lock);
		free(line_text);
		return 1;
	}
	snprintf(section, sizeof(section), "%.*s", (int)(dot - name), name);
	snprintf(key, sizeof(key), "%s", dot + 1);
	config_value_line(index, &config_values[index], key, line_text, line_size);
	/* (one display.graphics chooses, at the value it gives it: left to it,
	commented out) */
	config_set[index] = 1;
	if (config_preset_chooses(index) && config_graphics_gives(index))
	{
		config_set[index] = 0;
		config_graphics_line(index, line_text, line_size);
	}
	config_path(path, sizeof(path));
	text = config_read_file(path, &size);
	updated = config_set_line(text ? text : "", section, key, line_text);
	/* (display.graphics: those it chooses that are set at the value it now
	gives them left to it too, and the others it chooses at its values) */
	if (!strcmp(name, "display.graphics") || !strcmp(name, "display.ray_tracing"))
	{
		const char *chosen;
		size_t entry;

		for (entry = 0; (chosen = config_preset_setting(entry)) != NULL && updated; entry++)
		{
			long setting = config_setting_index(chosen);
			const char *setting_dot = strchr(chosen, '.');
			char *next;

			if (setting < 0 || !setting_dot || !config_set[setting] || !config_graphics_gives(setting))
				continue;
			config_graphics_line(setting, line_text, line_size);
			snprintf(section, sizeof(section), "%.*s", (int)(setting_dot - chosen), chosen);
			next = config_set_line(updated, section, setting_dot + 1, line_text);
			if (!next)
				continue;
			free(updated);
			updated = next;
			config_set[setting] = 0;
		}
		config_graphics_apply();
	}
	succeeded = updated && config_write_file(path, updated);
	config_change_count++;
	pthread_mutex_unlock(&config_lock);
	free(updated);
	free(text);
	free(line_text);
	return succeeded;
}

int config_set_for_run(const char *name, const char *value)
{
	long index = config_setting_index(name);

	if (index < 0 || strlen(value) > CONFIG_MAXIMUM_WRITTEN_STRING)
		return 0;
	/* (the file read first, as the other settings are, so that it does
	not take the value back) */
	config_value(name, config_settings[index].type);
	pthread_mutex_lock(&config_lock);
	config_set_from_text(&config_values[index], config_settings[index].type, value);
	config_change_count++;
	pthread_mutex_unlock(&config_lock);
	return 1;
}

int config_write_boolean(const char *name, int value)
{
	long index = config_setting_index(name);

	return index >= 0 && config_settings[index].type == _config_boolean && config_write(name, value ? "true" : "false");
}

/* a value as text ("true", "60", "1.5", "all") */
static void config_value_text(long index, const struct config_value *value, char *text, size_t size)
{
	switch (config_settings[index].type)
	{
	case _config_boolean:
		snprintf(text, size, "%s", value->boolean ? "true" : "false");
		break;
	case _config_integer:
		snprintf(text, size, "%ld", value->integer);
		break;
	case _config_real:
		snprintf(text, size, "%.15g", value->real);
		break;
	case _config_string:
		snprintf(text, size, "%s", value->string ? value->string : "");
		break;
	}
}

/* a setting's value as text ("true", "60", "1.5", "all"): 0 if there is no
such setting */
int config_text(const char *name, char *text, size_t size)
{
	long index = config_setting_index(name);
	const struct config_value *value;

	if (index < 0)
		return 0;
	value = config_value(name, config_settings[index].type);
	config_value_text(index, value, text, size);
	return 1;
}

void config_folder(char *path, size_t size)
{
	char file[1024];
	char *separator;

	config_path(file, sizeof(file));
	separator = strrchr(file, '/');
#ifndef HALO_ANDROID
	if (!separator || (strrchr(file, '\\') && strrchr(file, '\\') > separator))
		separator = strrchr(file, '\\');
#endif
	if (separator)
		separator[1] = 0;
	else
		file[0] = 0;
	snprintf(path, size, "%s", file);
}

/* ---------- public code */

char *config_file_read(const char *path, size_t *size)
{
	return config_read_file(path, size);
}

unsigned long config_changes(void)
{
	return config_change_count;
}

int config_server_mode_enabled(void)
{
	config_value("server.enabled", _config_boolean);
	return config_server_mode;
}

int config_setting_info(int index, struct config_setting_info *info)
{
	static const char *const types[] = { "boolean", "integer", "real", "string" };
	const struct config_setting *setting;
	const char *environment;

	if (index < 0 || (size_t)index >= NUMBER_OF_CONFIG_SETTINGS)
		return 0;
	setting = &config_settings[index];
	memset(info, 0, sizeof(*info));
	info->name = setting->name;
	info->type = types[setting->type];
	info->environment = setting->environment;
	info->comment = setting->comment;
	config_default(setting->name, info->default_text, sizeof(info->default_text));
	environment = config_environment(setting);
	info->pinned = environment && (setting->environment_style == _environment_value || config_environment_set(environment));
	info->written = (setting->platforms & CONFIG_PLATFORM) != 0;
	return 1;
}

int config_reload(const char *prefix)
{
	char path[1024];
	size_t size = 0;
	size_t length = strlen(prefix);
	char *text;
	toml_result_t result;
	size_t index;

	config_ensure_loaded();
	config_path(path, sizeof(path));
	text = config_read_file(path, &size);
	if (!text)
		return 0;
	result = toml_parse(text, (int)size);
	if (!result.ok)
	{
		platform_log("settings: %s cannot be read again (%s); the settings stay as they were", path, result.errmsg);
		toml_free(result);
		free(text);
		return 0;
	}
	pthread_mutex_lock(&config_lock);
	for (index = 0; index < NUMBER_OF_CONFIG_SETTINGS; index++)
	{
		const struct config_setting *setting = &config_settings[index];
		const char *environment = config_environment(setting);
		struct config_value value;

		/* (the setting's own: those of the environment stay its) */
		if (strncmp(setting->name, prefix, length) ||
			(environment && (setting->environment_style == _environment_value || config_environment_set(environment))))
		{
			continue;
		}
		memset(&value, 0, sizeof(value));
		if (setting->type == _config_string)
		{
			const char *default_value = config_default_of(setting);
			size_t default_length = strlen(default_value);

			value.string = default_length >= 2 ? config_copy(default_value + 1, default_length - 2) : strdup("");
		}
		else
		{
			config_set_from_text(&value, setting->type, config_default_of(setting));
		}
		config_set_from_file(&value, setting, result.toptab);
		/* (the old string kept, as config_set_from_text keeps it) */
		config_values[index] = value;
	}
	/* (each weapon's offsets: display.viewmodel_weapon) */
	if (!strncmp(CONFIG_WEAPON_TABLE, prefix, length))
		config_weapons_read_global(result.toptab);
#ifndef HALO_ANDROID
	/* (what the run forces, forced again: a server started by --server
	stays one whatever the file's server.enabled says, and its router asked
	as its server.upnp now says) */
	if (config_server_mode)
		config_apply_server_mode();
	else if (config_probe_mode)
		config_apply_probe_mode();
#endif
	config_change_count++;
	pthread_mutex_unlock(&config_lock);
	toml_free(result);
	free(text);
	config_check_words();
	return 1;
}

/* ---------- each weapon's own view model offsets (display.viewmodel_weapon)

A table of its own for each weapon, by its tag's path, as the map names it,
so that a modded map's weapons have theirs too:

	[display.viewmodel_weapon."weapons\\pistol\\pistol"]
	x = 2.0
	y = -1.5
	z = 0.0
	pitch = 0.0
	yaw = 4.0
	roll = 0.0

Each value is added to the global one (display.viewmodel_offset_x, _y,
_z, display.viewmodel_pitch, _yaw, _roll: view_fov.c). Kept apart from the
table of settings: config_viewmodel_weapon reads them, and
config_viewmodel_weapon_write writes one weapon's table (none when every
value is 0), the rest of the file kept as it is. */

/* the longest tag path (tag_files.h's) */
#define CONFIG_WEAPON_PATH_MAXIMUM 255

static const char *const config_weapon_keys[CONFIG_WEAPON_VALUES] = { "x", "y", "z", "pitch", "yaw", "roll" };

struct config_weapon
{
	char *path;
	double values[CONFIG_WEAPON_VALUES];
};

/* (config.toml's; a player profile's are its own: config_profile) */
struct config_weapons
{
	struct config_weapon *list;
	int count;
};
static struct config_weapons config_weapons;

/* whether two tag paths are the same tag's: tags' paths are the same in
any case, and a / is taken for the \ the maps write */
static int config_weapon_paths_same(const char *a, const char *b)
{
	for (;; a++, b++)
	{
		int ca = *a == '/' ? '\\' : tolower((unsigned char)*a);
		int cb = *b == '/' ? '\\' : tolower((unsigned char)*b);

		if (ca != cb)
			return 0;
		if (!ca)
			return 1;
	}
}

static int config_weapon_find(const struct config_weapons *weapons, const char *path)
{
	int index;

	for (index = 0; index < weapons->count; index++)
	{
		if (config_weapon_paths_same(weapons->list[index].path, path))
			return index;
	}
	return -1;
}

static void config_weapons_clear(struct config_weapons *weapons)
{
	int index;

	for (index = 0; index < weapons->count; index++)
		free(weapons->list[index].path);
	free(weapons->list);
	weapons->list = NULL;
	weapons->count = 0;
}

/* one weapon's values set (all 0: none kept, unless keep_zero: a profile's,
whose 0 stands in place of config.toml's); 0 if out of memory */
static int config_weapon_store(struct config_weapons *weapons, const char *path,
	const double values[CONFIG_WEAPON_VALUES], int keep_zero)
{
	int index = config_weapon_find(weapons, path);
	int value, any = keep_zero;

	for (value = 0; value < CONFIG_WEAPON_VALUES; value++)
		any |= values[value] != 0.0;
	if (!any)
	{
		if (index >= 0)
		{
			free(weapons->list[index].path);
			weapons->list[index] = weapons->list[--weapons->count];
		}
		return 1;
	}
	if (index < 0)
	{
		struct config_weapon *grown = realloc(weapons->list, sizeof(*grown) * (size_t)(weapons->count + 1));
		char *copy = strdup(path);

		if (!grown || !copy)
		{
			free(copy);
			if (grown)
				weapons->list = grown;
			return 0;
		}
		weapons->list = grown;
		index = weapons->count++;
		weapons->list[index].path = copy;
	}
	memcpy(weapons->list[index].values, values, sizeof(weapons->list[index].values));
	return 1;
}

/* the weapons' tables in a file (table, parsed: config.toml's, or with
keep_zero a profile's): each number kept, any other value or key said in
the log */
static void config_weapons_read(struct config_weapons *weapons_read, toml_datum_t table, int keep_zero)
{
	toml_datum_t weapons = toml_seek(table, CONFIG_WEAPON_TABLE);
	int weapon;

	config_weapons_clear(weapons_read);
	if (weapons.type == TOML_UNKNOWN)
		return;
	if (weapons.type != TOML_TABLE)
	{
		platform_log("%s line %d: %s should be a table of weapons", config_file_read_now, weapons.lineno,
			CONFIG_WEAPON_TABLE);
		return;
	}
	for (weapon = 0; weapon < weapons.u.tab.size; weapon++)
	{
		const char *path = weapons.u.tab.key[weapon];
		toml_datum_t entry = weapons.u.tab.value[weapon];
		double values[CONFIG_WEAPON_VALUES] = { 0 };
		int key;

		if (entry.type != TOML_TABLE || !path[0] || strlen(path) > CONFIG_WEAPON_PATH_MAXIMUM)
		{
			platform_log("%s line %d: %s.\"%s\" should be a table (x, y, z, pitch, yaw, roll)",
				config_file_read_now, entry.lineno, CONFIG_WEAPON_TABLE, path);
			continue;
		}
		for (key = 0; key < entry.u.tab.size; key++)
		{
			toml_datum_t datum = entry.u.tab.value[key];
			int value;

			for (value = 0; value < CONFIG_WEAPON_VALUES && strcmp(entry.u.tab.key[key], config_weapon_keys[value]);
				value++)
				;
			if (value == CONFIG_WEAPON_VALUES)
				platform_log("%s line %d: %s is no weapon offset (x, y, z, pitch, yaw, roll)", config_file_read_now,
					datum.lineno, entry.u.tab.key[key]);
			else if (datum.type == TOML_FP64)
				values[value] = datum.u.fp64;
			else if (datum.type == TOML_INT64)
				values[value] = (double)datum.u.int64;
			else
				platform_log("%s line %d: %s should be a number; using 0", config_file_read_now, datum.lineno,
					entry.u.tab.key[key]);
		}
		/* (a path twice, as / and \: the later one's) */
		config_weapon_store(weapons_read, path, values, keep_zero);
	}
}

static void config_weapons_read_global(toml_datum_t table)
{
	config_weapons_read(&config_weapons, table, 0);
}

int config_viewmodel_weapon(const char *path, double values[CONFIG_WEAPON_VALUES])
{
	int index;

	config_ensure_loaded();
	pthread_mutex_lock(&config_lock);
	index = path ? config_weapon_find(&config_weapons, path) : -1;
	if (index >= 0)
		memcpy(values, config_weapons.list[index].values, sizeof(config_weapons.list[index].values));
	else
		memset(values, 0, sizeof(double) * CONFIG_WEAPON_VALUES);
	pthread_mutex_unlock(&config_lock);
	return index >= 0;
}

/* the weapon's path the line's table is for, if it is
[display.viewmodel_weapon."<path>"] in any of TOML's spellings, read as
TOML reads it; 0 if it is another line */
static int config_weapon_line_path(const char *line, const char *end, char *path, size_t size)
{
	static const char prefix[] = CONFIG_WEAPON_TABLE;
	struct config_text header = { NULL, 0, 0 };
	char *copy;
	toml_result_t result;
	toml_datum_t weapons;
	int found = 0;

	while (line < end && (*line == ' ' || *line == '\t'))
		line++;
	/* (only a table's line that likely names one: parsed alone) */
	if (end - line < 3 || line[0] != '[' || line[1] == '[' || !memchr(line, 'v', (size_t)(end - line)))
		return 0;
	copy = config_copy(line, (size_t)(end - line));
	if (!copy)
		return 0;
	config_append(&header, copy);
	config_append(&header, "\n");
	free(copy);
	if (!header.buffer)
		return 0;
	result = toml_parse(header.buffer, (int)header.length);
	weapons = result.ok ? toml_seek(result.toptab, prefix) : (toml_datum_t){ 0 };
	if (weapons.type == TOML_TABLE && weapons.u.tab.size == 1 && result.toptab.u.tab.size == 1 &&
		toml_seek(result.toptab, "display").u.tab.size == 1 && strlen(weapons.u.tab.key[0]) < size)
	{
		strcpy(path, weapons.u.tab.key[0]);
		found = 1;
	}
	toml_free(result);
	free(header.buffer);
	return found;
}

/* text with the weapon's table in place of its own (or at the end), or
without it (values NULL); the rest as it is. NULL if out of memory */
static char *config_weapon_set_table(const char *text, const char *path, const double *values)
{
	struct config_text out = { NULL, 0, 0 };
	const char *line;
	char block[CONFIG_WEAPON_PATH_MAXIMUM * 2 + 600];
	int written = 0, in_table = 0;

	if (values)
	{
		char *end = block + sprintf(block, "[%s.\"", CONFIG_WEAPON_TABLE);
		const char *character;
		int value;

		/* (a TOML basic string, its backslashes and quotes escaped) */
		for (character = path; *character; character++)
		{
			if (*character == '"' || *character == '\\')
				*end++ = '\\';
			*end++ = *character;
		}
		end += sprintf(end, "\"]\n");
		for (value = 0; value < CONFIG_WEAPON_VALUES; value++)
		{
			char number[64];

			config_real_text(values[value], number, sizeof(number));
			end += sprintf(end, "%s = %s\n", config_weapon_keys[value], number);
		}
	}
	config_append(&out, "");
	for (line = text; *line;)
	{
		const char *end = line + strcspn(line, "\n");
		const char *next = *end ? end + 1 : end;
		const char *start = line;
		char found[CONFIG_WEAPON_PATH_MAXIMUM + 1];

		while (start < end && (*start == ' ' || *start == '\t'))
			start++;
		if (start < end && *start == '[')
		{
			in_table = config_weapon_line_path(line, end, found, sizeof(found)) &&
				config_weapon_paths_same(found, path);
			/* (its table's lines, the first time, the new table's) */
			if (in_table)
			{
				if (values && !written)
					config_append(&out, block);
				written = 1;
				line = next;
				continue;
			}
		}
		if (!in_table)
		{
			char *copy = config_copy(line, (size_t)(next - line));

			if (copy)
				config_append(&out, copy);
			free(copy);
		}
		/* (a blank line after the table kept, before the next) */
		else if (start == end || (start < end && *start == '\r'))
		{
			config_append(&out, "\n");
		}
		line = next;
	}
	if (values && !written)
	{
		if (out.length && out.buffer[out.length - 1] != '\n')
			config_append(&out, "\n");
		config_append(&out, "\n");
		config_append(&out, block);
	}
	return out.buffer;
}

int config_viewmodel_weapon_write(const char *path, const double values[CONFIG_WEAPON_VALUES])
{
	char file[1024];
	size_t size = 0, length = path ? strlen(path) : 0;
	char *text, *updated;
	int succeeded = 0, value, any = 0;
	toml_result_t check;

	if (!length || length > CONFIG_WEAPON_PATH_MAXIMUM)
		return 0;
	for (value = 0; value < (int)length; value++)
	{
		if ((unsigned char)path[value] < 0x20 || path[value] == 0x7F)
			return 0;
	}
	for (value = 0; value < CONFIG_WEAPON_VALUES; value++)
	{
		if (!(values[value] == values[value]))
			return 0;
		any |= values[value] != 0.0;
	}
	config_ensure_loaded();
	pthread_mutex_lock(&config_lock);
	if (!config_weapon_store(&config_weapons, path, values, 0))
	{
		pthread_mutex_unlock(&config_lock);
		return 0;
	}
	config_change_count++;
	if (config_answer_only)
	{
		pthread_mutex_unlock(&config_lock);
		return 1;
	}
	config_path(file, sizeof(file));
	text = config_read_file(file, &size);
	updated = config_weapon_set_table(text ? text : "", path, any ? values : NULL);
	/* (a file the new table would leave unreadable, as one with the
	weapon's in an inline table, is left as it is) */
	if (updated)
	{
		check = toml_parse(updated, (int)strlen(updated));
		if (check.ok)
			succeeded = config_write_file(file, updated);
		else
			platform_log("settings: %s's offsets not written: config.toml would not read (%s)", path, check.errmsg);
		toml_free(check);
	}
	pthread_mutex_unlock(&config_lock);
	free(updated);
	free(text);
	return succeeded;
}

/* ---------- each player's own settings (_scope_player)

A player profile's own values of the settings that are a player's are kept
in its folder (beside its blam.sav: port/linux/game/player_settings.c
names it), in settings.toml, with config.toml's sections and keys and only
the values the profile was given:

	[display]
	fov = 100.0

A local player's value is their profile's, else config.toml's
(config_player_read); a setting's environment variable, and the menus'
pictures' stock view (config_picture_view), still win over it. A profile is
read once, as a local player takes it or Settings edits it, and kept
(CONFIG_PROFILES of them: the local players' and a few more); a value
written (config_profile_write) is written there too, and config_changes
moves, so that what keeps a setting reads it again. */

#define CONFIG_PROFILES 8
#define CONFIG_PROFILE_FILE "settings.toml"
#define CONFIG_LOCAL_PLAYERS 4
/* (more than the settings that are a player's) */
#define CONFIG_PROFILE_VALUES 160
#define CONFIG_PROFILE_FOLDER_SIZE 1024
#define CONFIG_PROFILE_HEAD \
	"# This player profile's own settings: those of config.toml's that are each\n" \
	"# player's, as Settings set them for this profile. One that is not here is\n" \
	"# config.toml's.\n"

struct config_profile_value
{
	long setting;
	struct config_value value;
};

/* a profile's values: kept in place, and only added to while it is kept
(config_profile_slot), so that a reader without the lock sees each whole */
static struct config_profile
{
	/* "" unused */
	char folder[CONFIG_PROFILE_FOLDER_SIZE];
	struct config_profile_value values[CONFIG_PROFILE_VALUES];
	int count;
	/* each weapon's own offsets, the profile's (its 0s too, in place of
	config.toml's: config_player_viewmodel_weapon) */
	struct config_weapons weapons;
	unsigned long used_at;
} config_profiles[CONFIG_PROFILES];

/* each local player's profile (config_profiles' index), -1 none */
static int config_player_profiles[CONFIG_LOCAL_PLAYERS] = { -1, -1, -1, -1 };
static unsigned long config_profile_clock;

static long config_player_setting(const char *name)
{
	long index = config_setting_index(name);

	return index >= 0 && config_settings[index].scope != _scope_machine ? index : -1;
}

int config_per_player(const char *name)
{
	return config_player_setting(name) >= 0;
}

int config_keyboard_setting(const char *name)
{
	long index = config_setting_index(name);

	return index >= 0 && config_settings[index].scope == _scope_keyboard;
}

static void config_profile_path(const char *folder, char *path, size_t size)
{
	size_t length = strlen(folder);

	snprintf(path, size, "%s%s" CONFIG_PROFILE_FILE, folder,
		length && (folder[length - 1] == '/' || folder[length - 1] == '\\') ? "" : "/");
}

static struct config_value *config_profile_find(struct config_profile *profile, long setting)
{
	int index;

	for (index = 0; index < profile->count; index++)
	{
		if (profile->values[index].setting == setting)
			return &profile->values[index].value;
	}
	return NULL;
}

/* the keys of a profile's file that are no player's setting, said in the
log (config.toml's are then) */
static void config_profile_report(const char *path, toml_datum_t table)
{
	int section, key;

	for (section = 0; section < table.u.tab.size; section++)
	{
		toml_datum_t keys = table.u.tab.value[section];

		if (keys.type != TOML_TABLE)
		{
			platform_log("settings: %s line %d: %s is no setting of a player's", path, keys.lineno,
				table.u.tab.key[section]);
			continue;
		}
		for (key = 0; key < keys.u.tab.size; key++)
		{
			char name[128];

			snprintf(name, sizeof(name), "%s.%s", table.u.tab.key[section], keys.u.tab.key[key]);
			if (config_player_setting(name) < 0 && strcmp(name, CONFIG_WEAPON_TABLE))
				platform_log("settings: %s line %d: %s is no setting of a player's; config.toml's is used", path,
					keys.u.tab.value[key].lineno, name);
		}
	}
}

/* a profile's file read into a slot (with config_lock) */
static void config_profile_read(struct config_profile *profile)
{
	char path[CONFIG_PROFILE_FOLDER_SIZE + 32];
	size_t size = 0, index;
	char *text;
	toml_result_t result;

	profile->count = 0;
	config_weapons_clear(&profile->weapons);
	config_profile_path(profile->folder, path, sizeof(path));
	text = config_read_file(path, &size);
	if (!text)
		return;
	result = toml_parse(text, (int)size);
	if (!result.ok)
	{
		platform_log("settings: %s cannot be read (%s): config.toml's settings are used", path, result.errmsg);
		toml_free(result);
		free(text);
		return;
	}
	config_file_read_now = path;
	for (index = 0; index < NUMBER_OF_CONFIG_SETTINGS && profile->count < CONFIG_PROFILE_VALUES; index++)
	{
		struct config_profile_value *entry = &profile->values[profile->count];

		if (config_settings[index].scope == _scope_machine || !(config_settings[index].platforms & CONFIG_PLATFORM) ||
			config_profile_find(profile, (long)index))
		{
			continue;
		}
		memset(&entry->value, 0, sizeof(entry->value));
		entry->setting = (long)index;
		if (config_set_from_file(&entry->value, &config_settings[index], result.toptab))
			profile->count++;
	}
	config_weapons_read(&profile->weapons, result.toptab, 1);
	config_file_read_now = "config.toml";
	config_profile_report(path, result.toptab);
	toml_free(result);
	free(text);
}

/* the profile of a folder, read if it is not kept (with config_lock): in a
slot unused, else in the one used longest ago that no local player has;
NULL if every one is a local player's */
static struct config_profile *config_profile_slot(const char *folder)
{
	struct config_profile *found = NULL;
	int slot, player;

	if (!folder || !folder[0] || strlen(folder) >= CONFIG_PROFILE_FOLDER_SIZE)
		return NULL;
	for (slot = 0; slot < CONFIG_PROFILES && !found; slot++)
	{
		if (!strcmp(config_profiles[slot].folder, folder))
			found = &config_profiles[slot];
	}
	for (slot = 0; slot < CONFIG_PROFILES && !found; slot++)
	{
		struct config_profile *profile = &config_profiles[slot];

		for (player = 0; player < CONFIG_LOCAL_PLAYERS && config_player_profiles[player] != slot; player++)
		{
		}
		if (player < CONFIG_LOCAL_PLAYERS)
			continue;
		if (!profile->folder[0])
		{
			found = profile;
			break;
		}
		if (!found || profile->used_at < found->used_at)
			found = profile;
	}
	if (!found)
		return NULL;
	if (strcmp(found->folder, folder))
	{
		snprintf(found->folder, sizeof(found->folder), "%s", folder);
		config_profile_read(found);
	}
	found->used_at = ++config_profile_clock;
	return found;
}

void config_player_profile(int local_player, const char *folder)
{
	struct config_profile *profile;
	int slot;

	if (local_player < 0 || local_player >= CONFIG_LOCAL_PLAYERS)
		return;
	config_ensure_loaded();
	pthread_mutex_lock(&config_lock);
	/* (the slot freed first: a player's new profile may take it) */
	config_player_profiles[local_player] = -1;
	profile = config_profile_slot(folder);
	slot = profile ? (int)(profile - config_profiles) : -1;
	config_player_profiles[local_player] = slot;
	config_change_count++;
	pthread_mutex_unlock(&config_lock);
	if (profile)
		platform_log("settings: player %d's own settings: %d, in %s", local_player + 1, profile->count, folder);
	else
		platform_log("settings: player %d has no profile's settings: config.toml's", local_player + 1);
}

/* a local player's value: their profile's, else config.toml's as the game
reads it; the setting's environment variable, the menus' pictures' view and
a player without a profile have config.toml's */
static const struct config_value *config_player_read(int local_player, const char *name, enum config_type type)
{
	const struct config_value *value = config_read(name, type);
	struct config_value const *own;
	long index;
	int slot;

	if (local_player < 0 || local_player >= CONFIG_LOCAL_PLAYERS || config_picture_viewing)
		return value;
	slot = config_player_profiles[local_player];
	index = config_player_setting(name);
	if (slot < 0 || index < 0 || config_pinned[index] || config_settings[index].type != type)
		return value;
	own = config_profile_find(&config_profiles[slot], index);
	return own ? own : value;
}

int config_player_boolean(int local_player, const char *name)
{
	return config_player_read(local_player, name, _config_boolean)->boolean;
}

long config_player_integer(int local_player, const char *name)
{
	return config_player_read(local_player, name, _config_integer)->integer;
}

double config_player_real(int local_player, const char *name)
{
	return config_player_read(local_player, name, _config_real)->real;
}

const char *config_player_string(int local_player, const char *name)
{
	const char *string = config_player_read(local_player, name, _config_string)->string;

	return string ? string : "";
}

int config_player_has(int local_player, const char *name)
{
	long index = config_player_setting(name);
	int slot;

	if (local_player < 0 || local_player >= CONFIG_LOCAL_PLAYERS || index < 0 || config_pinned[index])
		return 0;
	config_ensure_loaded();
	slot = config_player_profiles[local_player];
	return slot >= 0 && config_profile_find(&config_profiles[slot], index) != NULL;
}

int config_is_set(const char *name)
{
	long index = config_setting_index(name);

	config_ensure_loaded();
	return index >= 0 && config_set[index];
}

int config_pinned_by_environment(const char *name)
{
	long index = config_setting_index(name);

	config_ensure_loaded();
	return index >= 0 && config_pinned[index];
}

int config_player_viewmodel_weapon(int local_player, const char *path, double values[CONFIG_WEAPON_VALUES])
{
	int slot, index = -1;

	if (local_player < 0 || local_player >= CONFIG_LOCAL_PLAYERS)
		return config_viewmodel_weapon(path, values);
	config_ensure_loaded();
	pthread_mutex_lock(&config_lock);
	slot = config_player_profiles[local_player];
	if (slot >= 0 && path && !config_picture_viewing)
		index = config_weapon_find(&config_profiles[slot].weapons, path);
	if (index >= 0)
		memcpy(values, config_profiles[slot].weapons.list[index].values, sizeof(double) * CONFIG_WEAPON_VALUES);
	pthread_mutex_unlock(&config_lock);
	if (index < 0)
		return config_viewmodel_weapon(path, values);
	return 1;
}

int config_profile_viewmodel_weapon(const char *folder, const char *path, double values[CONFIG_WEAPON_VALUES])
{
	struct config_profile *profile;
	int index = -1;

	config_ensure_loaded();
	pthread_mutex_lock(&config_lock);
	profile = config_profile_slot(folder);
	if (profile && path)
		index = config_weapon_find(&profile->weapons, path);
	if (index >= 0)
		memcpy(values, profile->weapons.list[index].values, sizeof(double) * CONFIG_WEAPON_VALUES);
	pthread_mutex_unlock(&config_lock);
	return index >= 0;
}

int config_profile_viewmodel_weapon_write(const char *folder, const char *path,
	const double values[CONFIG_WEAPON_VALUES])
{
	struct config_profile *profile;
	char file[CONFIG_PROFILE_FOLDER_SIZE + 32];
	size_t size = 0, length = path ? strlen(path) : 0;
	char *text, *updated;
	int succeeded = 0, value;

	if (!length || length > CONFIG_WEAPON_PATH_MAXIMUM)
		return 0;
	for (value = 0; value < (int)length; value++)
	{
		if ((unsigned char)path[value] < 0x20 || path[value] == 0x7F)
			return 0;
	}
	for (value = 0; value < CONFIG_WEAPON_VALUES; value++)
	{
		if (!(values[value] == values[value]))
			return 0;
	}
	config_ensure_loaded();
	pthread_mutex_lock(&config_lock);
	profile = config_profile_slot(folder);
	if (!profile || !config_weapon_store(&profile->weapons, path, values, 1))
	{
		pthread_mutex_unlock(&config_lock);
		return 0;
	}
	config_change_count++;
	if (config_answer_only)
	{
		pthread_mutex_unlock(&config_lock);
		return 1;
	}
	config_profile_path(folder, file, sizeof(file));
	text = config_read_file(file, &size);
	/* (a profile's table kept at 0 too: its 0 in place of config.toml's) */
	updated = config_weapon_set_table(text ? text : CONFIG_PROFILE_HEAD, path, values);
	if (updated)
	{
		toml_result_t check = toml_parse(updated, (int)strlen(updated));

		if (check.ok)
			succeeded = config_write_file(file, updated);
		else
			platform_log("settings: %s's offsets not written: %s would not read (%s)", path, file, check.errmsg);
		toml_free(check);
	}
	pthread_mutex_unlock(&config_lock);
	free(updated);
	free(text);
	return succeeded;
}

int config_profile_text(const char *folder, const char *name, char *text, size_t size)
{
	long index = config_player_setting(name);
	struct config_profile *profile;
	struct config_value const *own = NULL;

	if (index < 0)
		return 0;
	config_ensure_loaded();
	pthread_mutex_lock(&config_lock);
	profile = config_profile_slot(folder);
	if (profile)
		own = config_profile_find(profile, index);
	if (own)
		config_value_text(index, own, text, size);
	pthread_mutex_unlock(&config_lock);
	return own != NULL;
}

int config_profile_write(const char *folder, const char *name, const char *value)
{
	long index = config_player_setting(name);
	const char *dot = strchr(name, '.');
	struct config_profile *profile;
	struct config_value *own;
	char section[64], key[64], path[CONFIG_PROFILE_FOLDER_SIZE + 32], *line_text, *text, *updated = NULL;
	size_t size = 0, line_size;
	int succeeded = 0;

	if (index < 0 || !dot || (size_t)(dot - name) >= sizeof(section) || strlen(dot + 1) >= sizeof(key) ||
		strlen(value) > 256)
	{
		return 0;
	}
	line_size = strlen(dot + 1) + 6 * strlen(value) + 64;
	line_text = malloc(line_size);
	if (!line_text)
		return 0;
	config_ensure_loaded();
	pthread_mutex_lock(&config_lock);
	profile = config_profile_slot(folder);
	own = profile ? config_profile_find(profile, index) : NULL;
	if (profile && !own && profile->count < CONFIG_PROFILE_VALUES)
	{
		/* (whole before it is counted, for a reader without the lock) */
		own = &profile->values[profile->count].value;
		memset(own, 0, sizeof(*own));
		profile->values[profile->count].setting = index;
		config_set_from_text(own, config_settings[index].type, value);
		__atomic_store_n(&profile->count, profile->count + 1, __ATOMIC_RELEASE);
	}
	else if (own)
	{
		config_set_from_text(own, config_settings[index].type, value);
	}
	if (own)
	{
		config_change_count++;
		succeeded = 1;
		if (!config_answer_only)
		{
			snprintf(section, sizeof(section), "%.*s", (int)(dot - name), name);
			snprintf(key, sizeof(key), "%s", dot + 1);
			config_value_line(index, own, key, line_text, line_size);
			config_profile_path(folder, path, sizeof(path));
			text = config_read_file(path, &size);
			updated = config_set_line(text ? text : CONFIG_PROFILE_HEAD, section, key, line_text);
			succeeded = updated && config_write_file(path, updated);
			if (!succeeded)
				platform_log("settings: cannot write %s", path);
			free(text);
		}
	}
	pthread_mutex_unlock(&config_lock);
	free(updated);
	free(line_text);
	return succeeded;
}

int config_default(const char *name, char *text, size_t size)
{
	long index = config_setting_index(name);
	const char *value;
	size_t length;

	if (index < 0)
		return 0;
	value = config_default_of(&config_settings[index]);
	length = strlen(value);
	/* (a string's without its quotes: the defaults have no escapes) */
	if (config_settings[index].type == _config_string && length >= 2 && value[0] == '"')
	{
		value++;
		length -= 2;
	}
	snprintf(text, size, "%.*s", (int)length, value);
	return 1;
}

/* the name of the entry'th setting display.graphics chooses, else NULL past
the last (Settings' Quality row: menu_functions.c's graphics_preset_show) */
const char *config_graphics_setting(int entry)
{
	return entry >= 0 && (size_t)entry < NUMBER_OF_CONFIG_GRAPHICS ? config_graphics[entry].name : NULL;
}

int config_graphics_value(const char *graphics, const char *name, char *text, size_t size)
{
	long index = config_setting_index(name);
	const char *value;
	size_t length;

	if (index < 0 || config_graphics_entry(index) < 0)
		return 0;
	value = config_graphics_text(graphics, index);
	length = strlen(value);
	/* (a string's without its quotes) */
	if (config_settings[index].type == _config_string && length >= 2 && value[0] == '"')
	{
		value++;
		length -= 2;
	}
	snprintf(text, size, "%.*s", (int)length, value);
	return 1;
}

int config_boolean(const char *name)
{
	return config_read(name, _config_boolean)->boolean;
}

/* debug.network_forms_before, read once: the network's senders ask it of
every message and entry */
int halo_network_forms_before(void)
{
	static int before = -1;

	if (before < 0)
		before = config_boolean("debug.network_forms_before") != 0;
	return before;
}

int halo_fixed_step(void)
{
	static int fixed_step = -1;

	if (fixed_step < 0)
		fixed_step = config_boolean("debug.fixed_step") != 0;
	return fixed_step;
}

int halo_fresh_memory_fill(void)
{
	static int fill = -2;

	if (fill == -2)
	{
		const char *value = config_string("debug.fresh_memory_fill");

		fill = !strcmp(value, "zero") ? 0x00 : !strcmp(value, "pattern") ? 0xAA : -1;
	}
	return fill;
}

long config_integer(const char *name)
{
	return config_read(name, _config_integer)->integer;
}

int menu_repeat_milliseconds(unsigned long *first, unsigned long *every)
{
	long delay = config_integer("input.menu_repeat_delay");
	long speed = config_integer("input.menu_repeat_speed");

	/* (GOAT H1's menus off: the stock repeats, the caller's own) */
	if (!config_boolean("display.goat_menus"))
	{
		*first = *every = 0;
		return 0;
	}
	if (delay < 150)
		delay = 150;
	if (delay > 2000)
		delay = 2000;
	if (speed < 2)
		speed = 2;
	if (speed > 30)
		speed = 30;
	*first = (unsigned long)delay;
	*every = (unsigned long)(1000 / speed);
	return 1;
}

unsigned long network_client_timeout_milliseconds(void)
{
	long seconds = config_integer("network.client_timeout_seconds");

	if (seconds < 5)
		seconds = 5;
	if (seconds > 300)
		seconds = 300;
	return (unsigned long)seconds * 1000UL;
}

double config_real(const char *name)
{
	return config_read(name, _config_real)->real;
}

const char *config_string(const char *name)
{
	const char *string = config_read(name, _config_string)->string;

	return string ? string : "";
}
