/*
EVENT_MANAGER.C

symbols in this file:
000CB700 0030:
	_event_manager_initialize (0000)
000CB730 0020:
	_event_manager_dispose (0000)
000CB750 0020:
	_event_manager_flush (0000)
000CB770 0010:
	_event_manager_suppress (0000)
000CB780 00c0:
	_get_next_event (0000)
000CB840 0010:
	_event_manager_time_of_last_event (0000)
000CB850 0300:
	_code_000cb850 (0000)
000CBB50 0110:
	_event_manager_update (0000)
002706D8 0066:
	??_C@_0GG@GKBBBOFI@event?5?$CG?$CG?5?$CI?$CIlocal_player_index?$DO?$DN0@ (0000)
00270740 0029:
	??_C@_0CJ@HBEODFJG@c?3?2halo?2SOURCE?2interface?2event_m@ (0000)
00453B60 0168:
	_event_manager_globals (0000)
*/

/* ---------- headers */

#include "cseries.h"
#include "cseries_windows.h"
#include "event_manager.h"
#include "input.h"

/* ---------- constants */

enum
{
	_event_type_null,
	_event_type_left_stick,
	_event_type_right_stick,
	_event_type_button,

	STICK_EVENT_THRESHOLD = 29490,
	STICK_EVENT_REPEAT_MILLISECONDS = 250
};

/* ---------- macros */

/* ---------- structures */

struct event_manager_state
{
	boolean initialized;
	boolean suppressed;
	short __unknown2;
	unsigned long time_of_last_event;
	struct event_record events[MAXIMUM_GAMEPADS][8];
};

struct event_manager_globals
{
	struct event_manager_state state;
	unsigned long stick_event_times[NUMBER_OF_GAMEPAD_STICKS][MAXIMUM_GAMEPADS];
	long previous_stick_axes[NUMBER_OF_GAMEPAD_STICKS][2][MAXIMUM_GAMEPADS];
};

typedef char verify_event_manager_state_size[
	sizeof(struct event_manager_state) == 0x108 ? 1 : -1];
typedef char verify_event_manager_globals_size[
	sizeof(struct event_manager_globals) == 0x168 ? 1 : -1];

/* ---------- prototypes */

static void queue_event(
	struct event_record *event,
	short controller_index);

/* port: with GOAT H1's menus (menu_repeat_milliseconds), a stick pushed
past the threshold posts at once from the centre, then held the same way
after input.menu_repeat_delay and at input.menu_repeat_speed's step, as a
held D-pad does; turned another way while held, at that step. One axis
wavering at the threshold no longer posts each time it crosses (the stock
floods). Without GOAT H1's menus: the stock rule, untouched */
static unsigned long event_manager_port_stick_times[NUMBER_OF_GAMEPAD_STICKS][MAXIMUM_GAMEPADS];
static long event_manager_port_stick_repeats[NUMBER_OF_GAMEPAD_STICKS][MAXIMUM_GAMEPADS];
static int event_manager_port_stick_directions[NUMBER_OF_GAMEPAD_STICKS][MAXIMUM_GAMEPADS];

/* the way pushed: each axis past the threshold, -1, 0 or 1; 0 the centre */
static int stick_event_direction(long x, long y, long threshold)
{
	return (x >= threshold ? 1 : x <= -threshold ? -1 : 0) * 3 + (y >= threshold ? 1 : y <= -threshold ? -1 : 0);
}

/* 0: wait; 1: post, a push from the centre; 2: post, a held repeat */
static int stick_event_pace(int direction, int last, unsigned long since, long repeats,
	unsigned long first, unsigned long every)
{
	if (!last)
		return 1;
	if (since < (direction == last ? (repeats ? every : first) : every))
		return 0;
	return 2;
}

/* -1: GOAT H1's menus off, the stock rule; 0: wait; 1: post */
static int event_manager_port_stick_pace(short stick, short controller_index, long x, long y, unsigned long time)
{
	unsigned long first, every;
	int direction, paced;

	if (!menu_repeat_milliseconds(&first, &every))
		return -1;
	direction = stick_event_direction(x, y, STICK_EVENT_THRESHOLD);
	paced = stick_event_pace(direction, event_manager_port_stick_directions[stick][controller_index],
		time - event_manager_port_stick_times[stick][controller_index],
		event_manager_port_stick_repeats[stick][controller_index], first, every);
	if (!paced)
		return 0;
	event_manager_port_stick_repeats[stick][controller_index] =
		paced == 1 ? 0 : event_manager_port_stick_repeats[stick][controller_index] + 1;
	event_manager_port_stick_directions[stick][controller_index] = direction;
	event_manager_port_stick_times[stick][controller_index] = time;
	return 1;
}

/* port: the stick back inside the threshold (or let go): its next push posts at once */
static void event_manager_port_stick_centred(short stick, short controller_index)
{
	event_manager_port_stick_directions[stick][controller_index] = 0;
}

/* ---------- globals */

struct event_manager_globals event_manager_globals = { 0 };

/* ---------- public code */

void event_manager_initialize(
	void)
{
	csmemset(&event_manager_globals.state, 0, sizeof(event_manager_globals.state));
	event_manager_globals.state.time_of_last_event = system_milliseconds();
	event_manager_globals.state.initialized = TRUE;
	return;
}

void event_manager_dispose(
	void)
{
	csmemset(&event_manager_globals.state, 0, sizeof(event_manager_globals.state));
	return;
}

void event_manager_flush(
	void)
{
	csmemset(event_manager_globals.state.events, 0, sizeof(event_manager_globals.state.events));
	return;
}

void event_manager_suppress(
	boolean suppress)
{
	event_manager_globals.state.suppressed = suppress;
	return;
}

boolean get_next_event(
	struct event_record *event,
	short local_player_index)
{
	boolean result = FALSE;

	match_assert(
		"c:\\halo\\SOURCE\\interface\\event_manager.c",
		211,
		event && ((local_player_index>=0 && local_player_index<MAXIMUM_GAMEPADS) || local_player_index==NONE));

	if (event_manager_globals.state.initialized)
	{
		if (local_player_index == NONE)
		{
			local_player_index = 0;
			while (!result)
			{
				if (local_player_index >= MAXIMUM_GAMEPADS)
					break;
				result = get_next_event(event, local_player_index);
				local_player_index++;
			}
		}
		else
		{
			long event_index;

			for (event_index = 7; event_index >= 0; event_index--)
			{
				if (event_manager_globals.state.events[local_player_index][event_index].type != 0)
				{
					*event = event_manager_globals.state.events[local_player_index][event_index];
					event_manager_globals.state.events[local_player_index][event_index].type = 0;
					return TRUE;
				}
			}
		}
	}

	return result;
}

unsigned long event_manager_time_of_last_event(
	void)
{
	return event_manager_globals.state.time_of_last_event;
}

void event_manager_post_button(
	short controller_index,
	short button_index)
{
	struct event_record event = {0};

	if (!event_manager_globals.state.initialized ||
		controller_index < 0 ||
		controller_index >= MAXIMUM_GAMEPADS)
	{
		return;
	}
	event.type = _event_type_button;
	event.data.button.index = (byte)button_index;
	event.data.button.value = 1;
	queue_event(&event, controller_index);

	return;
}

/* ---------- private code */

static void queue_event(
	struct event_record *event,
	short controller_index)
{
	unsigned long time;
	boolean post = TRUE;
	int paced;

	if (event_manager_globals.state.suppressed)
		return;

	time = system_milliseconds();

	if (event->type == _event_type_left_stick)
	{
		long x = event->data.stick.x;
		long y = event->data.stick.y;

		if (ABS(x) < STICK_EVENT_THRESHOLD && ABS(y) < STICK_EVENT_THRESHOLD)
		{
			post = FALSE;
			event_manager_port_stick_centred(_gamepad_stick_left, controller_index);
		}
		/* port: with GOAT H1's menus, paced as a held D-pad (event_manager_port_stick_pace) */
		else if ((paced = event_manager_port_stick_pace(_gamepad_stick_left, controller_index, x, y, time)) == 0)
		{
			post = FALSE;
		}
		else if (paced < 0 && !((ABS(x) >= STICK_EVENT_THRESHOLD &&
				ABS(event_manager_globals.previous_stick_axes[_gamepad_stick_left][0][controller_index]) < STICK_EVENT_THRESHOLD) ||
			(ABS(y) >= STICK_EVENT_THRESHOLD &&
				ABS(event_manager_globals.previous_stick_axes[_gamepad_stick_left][1][controller_index]) < STICK_EVENT_THRESHOLD) ||
			time - event_manager_globals.stick_event_times[_gamepad_stick_left][controller_index] >= STICK_EVENT_REPEAT_MILLISECONDS))
		{
			post = FALSE;
		}
		else
		{
			event_manager_globals.stick_event_times[_gamepad_stick_left][controller_index] = time;
			post = TRUE;

			if (ABS(x) >= STICK_EVENT_THRESHOLD)
			{
				switch (x >= 0 ? 1 : -1)
				{
				case 1:
					x = event->data.stick.x = 32767;
					break;
				case -1:
					x = event->data.stick.x = -32768;
					break;
				}
			}
			if (ABS(y) >= STICK_EVENT_THRESHOLD)
			{
				switch (y >= 0 ? 1 : -1)
				{
				case 1:
					y = event->data.stick.y = 32767;
					break;
				case -1:
					y = event->data.stick.y = -32768;
					break;
				}
			}
		}

		event_manager_globals.previous_stick_axes[_gamepad_stick_left][0][controller_index] = x;
		event_manager_globals.previous_stick_axes[_gamepad_stick_left][1][controller_index] = y;
	}
	else if (event->type == _event_type_right_stick)
	{
		long x = event->data.stick.x;
		long y = event->data.stick.y;

		if (ABS(x) < STICK_EVENT_THRESHOLD && ABS(y) < STICK_EVENT_THRESHOLD)
		{
			post = FALSE;
			event_manager_port_stick_centred(_gamepad_stick_right, controller_index);
		}
		/* port: with GOAT H1's menus, paced as a held D-pad (event_manager_port_stick_pace) */
		else if ((paced = event_manager_port_stick_pace(_gamepad_stick_right, controller_index, x, y, time)) == 0)
		{
			post = FALSE;
		}
		else if (paced < 0 && !((ABS(x) >= STICK_EVENT_THRESHOLD &&
				ABS(event_manager_globals.previous_stick_axes[_gamepad_stick_right][0][controller_index]) < STICK_EVENT_THRESHOLD) ||
			(ABS(y) >= STICK_EVENT_THRESHOLD &&
				ABS(event_manager_globals.previous_stick_axes[_gamepad_stick_right][1][controller_index]) < STICK_EVENT_THRESHOLD) ||
			time - event_manager_globals.stick_event_times[_gamepad_stick_right][controller_index] >= STICK_EVENT_REPEAT_MILLISECONDS))
		{
			post = FALSE;
		}
		else
		{
			event_manager_globals.stick_event_times[_gamepad_stick_right][controller_index] = time;
			post = TRUE;

			if (ABS(x) >= STICK_EVENT_THRESHOLD)
			{
				switch (x >= 0 ? 1 : -1)
				{
				case 1:
					x = event->data.stick.x = 32767;
					break;
				case -1:
					x = event->data.stick.x = -32768;
					break;
				}
			}
			if (ABS(y) >= STICK_EVENT_THRESHOLD)
			{
				switch (y >= 0 ? 1 : -1)
				{
				case 1:
					y = event->data.stick.y = 32767;
					break;
				case -1:
					y = event->data.stick.y = -32768;
					break;
				}
			}
		}

		event_manager_globals.previous_stick_axes[_gamepad_stick_right][0][controller_index] = x;
		event_manager_globals.previous_stick_axes[_gamepad_stick_right][1][controller_index] = y;
	}

	if (post)
	{
		event->controller_index = controller_index;
		csmemmove(
			event_manager_globals.state.events[controller_index],
			&event_manager_globals.state.events[controller_index][1],
			sizeof(event_manager_globals.state.events[controller_index]) - sizeof(struct event_record));
		event_manager_globals.state.events[controller_index][0] = *event;
		if (event->type != _event_type_null)
		{
			event_manager_globals.state.time_of_last_event = time;
		}
	}

	return;
}

void event_manager_update(
	void)
{
	short gamepad_index;

	if (!event_manager_globals.state.initialized)
		return;

	for (gamepad_index = 0; gamepad_index < MAXIMUM_GAMEPADS; gamepad_index++)
	{
		boolean posted = FALSE;

		if (input_has_gamepad(gamepad_index))
		{
			struct gamepad_state const *state = input_get_gamepad_state(gamepad_index);

			if (state)
			{
				struct event_record event;
				short button_index;

				if (state->sticks[_gamepad_stick_left].x != 0 ||
					state->sticks[_gamepad_stick_left].y != 0)
				{
					event.type = _event_type_left_stick;
					event.data.stick = state->sticks[_gamepad_stick_left];
					queue_event(&event, gamepad_index);
					posted = TRUE;
				}
				else
				{
					/* port: (let go) */
					event_manager_port_stick_centred(_gamepad_stick_left, gamepad_index);
				}

				if (state->sticks[_gamepad_stick_right].x != 0 ||
					state->sticks[_gamepad_stick_right].y != 0)
				{
					event.type = _event_type_right_stick;
					event.data.stick = state->sticks[_gamepad_stick_right];
					queue_event(&event, gamepad_index);
					posted = TRUE;
				}
				else
				{
					/* port: (let go) */
					event_manager_port_stick_centred(_gamepad_stick_right, gamepad_index);
				}

				for (button_index = 0; button_index < NUMBER_OF_GAMEPAD_BUTTONS; button_index++)
				{
					byte value = state->buttons[button_index];

					if (value)
					{
						event.type = _event_type_button;
						event.data.button.index = (byte)button_index;
						event.data.button.value = value;
						queue_event(&event, gamepad_index);
						posted = TRUE;
					}
				}
			}
		}

		if (!posted)
		{
			struct event_record event = {0};

			queue_event(&event, gamepad_index);
		}
	}

	return;
}
