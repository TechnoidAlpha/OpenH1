/*
STICK_TEST_MENU.INC

Stick Test (#1140), a hand-written screen under the new menu engine
(screens/stick_test.xml, docs/menu_screens.md, "Stick Test"), opened from
Advanced Stick Settings' STICK TEST ›. Included in menu_functions.c after
settings_value, whose values it reads.

Each stick of the player whose profile Settings edits, as their controller
read it last, the controller's alone, never the keyboard's
(halo_controller_stick: left to right, then down to up, in percent of its
travel), then after the dead zones and the look stick's shape Settings
shows, its changes kept before OK among them (settings_value), as
input_xbox.c's input_port_fix_stick_dead_zones would take it with them. The
screen's <stick>s show them: each its words ({stick.left}, raw | after),
DRIFT AT REST ({stick.left.drift}: the largest push the stick held still
near its middle since the screen opened) and its circle, which the engine
draws (menu_screen.c's <stick>: pc_menu_stick_test_draw): its travel, its
dead zones (round, or a square for each direction's own) and both readings
as dots. Read only while the screen is drawn (pc_menu_stick_test_frame, its
place's frame): nothing drawn or kept elsewhere.
*/

void menu_shape_rounded_box(real x0, real y0, real x1, real y1, real radius, real edge, pixel32 fill,
	pixel32 color);

/* the circle's geometry (harness-tested: stick_zone_geometry.c):
its axis bars, the drift's ring, and the rotate-the-stick test's center */
#include "../src/stick_zone_geometry.inc"

/* still: moved less than this since it last moved (1% of the travel) */
#define STICK_TEST_STILL 328
/* at rest: still this long, within this much of its middle (30%) */
#define STICK_TEST_REST_MILLISECONDS 500
#define STICK_TEST_REST_MOST 9830
/* the screen gone this long: its drift seen begun again */
#define STICK_TEST_REOPEN_MILLISECONDS 1000

struct stick_test_reading
{
	point2d raw, adjusted;
	short dead_range, live_range;
	boolean round;
};

/* the circle's rings, as halves of their width, and its dots, from its
middle (down positive), each in units for a circle of a radius */
struct stick_test_view
{
	real inner, outer;
	boolean round;
	real raw_x, raw_y, adjusted_x, adjusted_y;
};

static struct
{
	boolean connected;
	struct stick_test_reading readings[2];
	/* each stick's rest: where it was when it last moved, since when, the
	largest push seen at rest, when the screen last read it */
	point2d anchors[2];
	unsigned long still_since[2];
	short drift[2];
	/* whether each stick has been at rest since the screen opened, and the
	dead zone kept from its drift since (stick_test_keep; -1 none yet) */
	boolean rested[2];
	short kept[2];
	unsigned long seen[2];
	/* (when the screen last read the dead zones, with or without a
	controller) */
	unsigned long read_at;
	/* each stick's rotate-the-stick test since the screen opened: the
	farthest it reached each way round its edge */
	struct stick_zone_rim rims[2];
} stick_test;

static int stick_test_percent(short value)
{
	return (int)PIN((long)value * 100 / 32767, -100, 100);
}

static void stick_test_read(short gamepad, short stick, struct stick_test_reading *reading)
{
	static char const *const inner[2] = { "input.left_stick_dead_zone", "input.right_stick_dead_zone" };
	static char const *const outer[2] = { "input.left_stick_outer_dead_zone", "input.right_stick_outer_dead_zone" };
	char value[32];
	long inner_percent = -1;
	long outer_percent = 0;

	reading->round = FALSE;
	if (settings_value(inner[stick], value, sizeof(value)))
		inner_percent = atol(value);
	/* (STICK TEST, -2: the stick's tested dead zone; stick_dead_zone.inc) */
	inner_percent = halo_stick_dead_zone_percent(settings_local_player, stick, inner_percent);
	if (settings_value(outer[stick], value, sizeof(value)))
		outer_percent = atol(value);
	halo_stick_ranges(inner_percent, outer_percent, &reading->dead_range, &reading->live_range);
	/* (the look stick's shape: Auto, or none set, Modern aim's round) */
	if (stick == input_abstraction_port_look_stick(gamepad))
	{
		if (!settings_value("input.look_dead_zone_shape", value, sizeof(value)))
			value[0] = 0;
		if (!strcmp(value, "round"))
			reading->round = TRUE;
		else if (strcmp(value, "axial") && settings_value("input.aim_style", value, sizeof(value)))
			reading->round = !strcmp(value, "modern");
	}
	halo_controller_stick(gamepad, stick, &reading->raw.x, &reading->raw.y);
	input_port_fix_stick(reading->raw.x, reading->raw.y, reading->dead_range, reading->live_range, reading->round,
		&reading->adjusted);
}

static void stick_test_text(struct stick_test_reading const *reading, char *text, unsigned int size)
{
	snprintf(text, size, "%d,%d | %d,%d", stick_test_percent(reading->raw.x), stick_test_percent(reading->raw.y),
		stick_test_percent(reading->adjusted.x), stick_test_percent(reading->adjusted.y));
}

/* a stick's rest, at a reading now: still (moved less than STICK_TEST_STILL
since it last moved) for STICK_TEST_REST_MILLISECONDS, within
STICK_TEST_REST_MOST of its middle, its push the drift if the largest yet;
the screen opened again (not read for a second): all begun again */
static void stick_test_rest(short stick, point2d raw, unsigned long now)
{
	if (now - stick_test.seen[stick] > STICK_TEST_REOPEN_MILLISECONDS || !stick_test.seen[stick])
	{
		stick_test.drift[stick] = 0;
		stick_test.rested[stick] = FALSE;
		stick_test.kept[stick] = -1;
		stick_test.anchors[stick] = raw;
		stick_test.still_since[stick] = now;
		stick_zone_rim_clear(&stick_test.rims[stick]);
	}
	stick_test.seen[stick] = now;
	stick_zone_rim_add(&stick_test.rims[stick], raw.x, raw.y);
	if (abs(raw.x - stick_test.anchors[stick].x) > STICK_TEST_STILL ||
		abs(raw.y - stick_test.anchors[stick].y) > STICK_TEST_STILL)
	{
		stick_test.anchors[stick] = raw;
		stick_test.still_since[stick] = now;
	}
	else if (now - stick_test.still_since[stick] >= STICK_TEST_REST_MILLISECONDS)
	{
		real length = (real)sqrt((real)raw.x * (real)raw.x + (real)raw.y * (real)raw.y);

		if (length <= (real)STICK_TEST_REST_MOST)
			stick_test.rested[stick] = TRUE;
		if (length <= (real)STICK_TEST_REST_MOST && length > (real)stick_test.drift[stick])
			stick_test.drift[stick] = (short)length;
	}
}

/* whether the Stick Test's GOAT extras show (display.goat_menus): the
rotate-the-stick test, the drift's ring, the axis bars, and the tested dead
zone kept for STICK TEST; without, the screen is the stock one */
static boolean stick_test_goat(void)
{
	return config_boolean("display.goat_menus") != 0;
}

/* a stick at rest: the dead zone its drift suggests kept as its tested dead
zone (input.left_stick_tested_dead_zone or the right's, which STICK TEST, -2,
takes), in the player's profile as their other settings, when it changes */
static void stick_test_keep(short stick)
{
	static char const *const tested[2] =
		{ "input.left_stick_tested_dead_zone", "input.right_stick_tested_dead_zone" };
	long suggestion;
	char value[16];

	if (!stick_test.rested[stick] || !stick_test_goat())
		return;
	suggestion = halo_stick_dead_zone_suggestion(stick_test.drift[stick]);
	if (suggestion == stick_test.kept[stick])
		return;
	/* (kept or not, tried once a change: not each frame) */
	stick_test.kept[stick] = (short)suggestion;
	snprintf(value, sizeof(value), "%ld", suggestion);
	setting_write(tested[stick], value);
}

static void stick_test_view_of(struct stick_test_reading const *reading, real radius, struct stick_test_view *view)
{
	real scale = radius / 32767.0f;

	view->inner = reading->dead_range * scale;
	view->outer = reading->live_range * scale;
	view->round = reading->round;
	view->raw_x = PIN(reading->raw.x * scale, -radius, radius);
	view->raw_y = PIN(-reading->raw.y * scale, -radius, radius);
	view->adjusted_x = PIN(reading->adjusted.x * scale, -radius, radius);
	view->adjusted_y = PIN(-reading->adjusted.y * scale, -radius, radius);
}

/* (menu_screen.c's place's frame for screens/stick_test.xml) both sticks'
dead zones and readings read, and their rests, each frame the screen is
drawn (without a controller, its dead zones alone: the readings none) */
void pc_menu_stick_test_frame(struct widget_instance *screen)
{
	struct controller_device device;
	short gamepad = settings_local_player;
	unsigned long now = system_milliseconds();
	short stick;

	(void)screen;
	controller_device_get(gamepad, &device);
	stick_test.connected = device.name[0] != 0;
	stick_test.read_at = now;
	for (stick = 0; stick < 2; stick++)
	{
		stick_test_read(gamepad, stick, &stick_test.readings[stick]);
		if (stick_test.connected)
		{
			stick_test_rest(stick, stick_test.readings[stick].raw, now);
			stick_test_keep(stick);
		}
	}
}

/* (menu_screen.c's bindings) stick.left and stick.right: the reading, raw
| after the dead zones, or NO CONTROLLER; stick.left.drift and
stick.right.drift: the drift at rest, none without a controller */
int pc_menu_stick_value(char const *name, char *value, unsigned long size)
{
	static char const *const readings[2] = { "stick.left", "stick.right" };
	static char const *const drifts[2] = { "stick.left.drift", "stick.right.drift" };
	short stick;

	for (stick = 0; stick < 2; stick++)
	{
		if (!strcmp(name, readings[stick]))
		{
			if (stick_test.connected)
				stick_test_text(&stick_test.readings[stick], value, (unsigned int)size);
			else
				snprintf(value, size, "%s", "NO CONTROLLER");
			return 1;
		}
		if (!strcmp(name, drifts[stick]) && stick_test.connected)
		{
			snprintf(value, size, "%d%%", stick_test_percent(stick_test.drift[stick]));
			/* (with the GOAT menus, the rotate-the-stick test's after it: how
			far its middle is off, and a dead zone it suggests past 3%, never
			set) */
			if (stick_test_goat())
			{
				double error = stick_zone_rim_center_error(&stick_test.rims[stick]);
				size_t length = strlen(value);

				if (stick_zone_rim_band(error) < 0)
					snprintf(value + length, size - length, " | %s", "ROTATE IT ROUND ITS EDGE");
				else if (!stick_zone_rim_band(error))
					snprintf(value + length, size - length, " | CENTER OFF %d%%: FINE", (int)(error + 0.5));
				else
					snprintf(value + length, size - length, " | CENTER OFF %d%%: TRY %d%%", (int)(error + 0.5),
						(int)error + 2);
			}
			return 1;
		}
	}
	return 0;
}

/* (menu_screen.c's <stick>, as the engine draws it) a stick's circle, its
middle at x, y: its travel, its outer dead zone (where a push reads as
full) and inner one (where none), the raw reading white, the reading after
them blue (without a controller, the circle and its dead zones alone);
FALSE (nothing drawn) without a reading of the screen's this second */
boolean pc_menu_stick_test_draw(short stick, real x, real y, real radius)
{
	struct stick_test_view view;

	if (stick < 0 || stick > 1 || !stick_test.read_at ||
		system_milliseconds() - stick_test.read_at > STICK_TEST_REOPEN_MILLISECONDS)
	{
		return FALSE;
	}
	stick_test_view_of(&stick_test.readings[stick], radius, &view);
	/* (its edge: with the GOAT menus, the rotate test's band once it has gone all round, blue
	under 3% off center, amber under 5%, red past) */
	{
		static pixel32 const bands[3] = { 0xFF2896FFUL, 0xFFFFB000UL, 0xFFE04040UL };
		int band = stick_test.connected && stick_test_goat() ?
			stick_zone_rim_band(stick_zone_rim_center_error(&stick_test.rims[stick])) : -1;

		menu_shape_rounded_box(x - radius, y - radius, x + radius, y + radius, radius, band < 0 ? 1.0f : 2.0f,
			0x80000000UL, bands[band < 0 ? 0 : band]);
	}
	if (view.outer < radius)
	{
		menu_shape_rounded_box(x - view.outer, y - view.outer, x + view.outer, y + view.outer,
			view.round ? view.outer : 0.0f, 1.0f, 0, 0xFF6F9CD0UL);
	}
	if (view.inner > 0.0f)
	{
		menu_shape_rounded_box(x - view.inner, y - view.inner, x + view.inner, y + view.inner,
			view.round ? view.inner : 0.0f, 1.0f, 0x40FFB000UL, 0xFFFFB000UL);
	}
	if (!stick_test.connected)
		return TRUE;
	/* (with the GOAT menus, the drift at rest, a faint ring; the raw
	reading's bars grown from the middle along each axis) */
	if (stick_test_goat())
	{
		struct stick_zone_axis_bars bars;
		real drift = (real)stick_zone_drift_mark(stick_test.drift[stick], radius);

		if (drift >= 1.0f)
			menu_shape_rounded_box(x - drift, y - drift, x + drift, y + drift, drift, 1.0f, 0, 0x80FFFFFFUL);
		stick_zone_axis_bars(stick_test.readings[stick].raw.x, stick_test.readings[stick].raw.y, radius, &bars);
		if (bars.x_end - bars.x_start >= 1.0)
		{
			menu_shape_rounded_box(x + (real)bars.x_start, y - 1.0f, x + (real)bars.x_end, y + 1.0f, 0.0f, 0.0f,
				0xA0FFFFFFUL, 0);
		}
		if (bars.y_end - bars.y_start >= 1.0)
		{
			menu_shape_rounded_box(x - 1.0f, y + (real)bars.y_start, x + 1.0f, y + (real)bars.y_end, 0.0f, 0.0f,
				0xA0FFFFFFUL, 0);
		}
	}
	menu_shape_rounded_box(x + view.raw_x - 3.0f, y + view.raw_y - 3.0f, x + view.raw_x + 3.0f,
		y + view.raw_y + 3.0f, 3.0f, 0.0f, 0xFFFFFFFFUL, 0);
	menu_shape_rounded_box(x + view.adjusted_x - 4.0f, y + view.adjusted_y - 4.0f, x + view.adjusted_x + 4.0f,
		y + view.adjusted_y + 4.0f, 4.0f, 1.0f, 0xFF2896FFUL, 0xFFFFFFFFUL);
	return TRUE;
}
