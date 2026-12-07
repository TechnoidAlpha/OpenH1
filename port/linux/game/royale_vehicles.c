/*
ROYALE_VEHICLES.C

Glassed's vehicles, a lane of their own (royale.h): in a test's run alone
(royale_test_setting), a Glassed game's island file's [[vehicle]] tables
(royale_config.c). Nothing here acts without the test's switch, and nothing
in a Royale game.

Tests: HALO_ROYALE_VEHICLES=make, or make:<second>:<slot> (read strictly,
royale_vehicles_switch_parse; anything else is refused with one line and the
switch stays off).
*/

#include "cseries.h"

#include "royale.h"

#include <string.h>

void platform_log(char const *format, ...);

/* (a test's) the latest match second the switch may name: an hour */
#define ROYALE_VEHICLES_MAXIMUM_SECOND 3600

static struct
{
	/* the test's switch, read at the lane's start: on (a good value in a
	Glassed game), the match second a slot is seated at and the slot (NONE:
	none asked) */
	boolean switch_on;
	long seat_second;
	long seat_slot;
} royale_vehicles;

/* (a test's: HALO_ROYALE_VEHICLES) "make", or "make:<second>:<slot>", read
strictly: the second whole digits from 1 to ROYALE_VEHICLES_MAXIMUM_SECOND,
the slot whole digits below ROYALE_MAXIMUM_PLAYERS (both NONE for "make"
alone). FALSE, nothing written, for anything else ("make:", "make:40",
"make:40:", "make:abc:0", "make:40:-1", "make:0:0", "drive", trailing text) */
static boolean royale_vehicles_switch_parse(
	char const *value,
	long *second,
	long *slot)
{
	long const limits[2] = { ROYALE_VEHICLES_MAXIMUM_SECOND, ROYALE_MAXIMUM_PLAYERS - 1 };
	long numbers[2] = { 0, 0 };
	char const *cursor;
	short index;

	if (strncmp(value, "make", 4) != 0)
		return FALSE;
	cursor = value + 4;
	if (*cursor == 0)
	{
		*second = NONE;
		*slot = NONE;
		return TRUE;
	}
	for (index = 0; index < 2; index++)
	{
		short digits = 0;

		if (*cursor != ':')
			return FALSE;
		cursor++;
		while (*cursor >= '0' && *cursor <= '9' && digits < 9)
		{
			numbers[index] = numbers[index] * 10 + (*cursor - '0');
			cursor++;
			digits++;
		}
		if (digits == 0 || numbers[index] > limits[index])
			return FALSE;
	}
	if (*cursor != 0)
		return FALSE;
	if (numbers[0] < 1)
		return FALSE;
	*second = numbers[0];
	*slot = numbers[1];
	return TRUE;
}

void royale_vehicles_start(
	struct royale_map_config const *config)
{
	char const *value = royale_test_setting("HALO_ROYALE_VEHICLES");

	(void)config;
	if (!value)
		return;
	if (!royale_glassed())
	{
		platform_log("royale vehicles: HALO_ROYALE_VEHICLES=%s ignored: a Glassed game's alone", value);
		return;
	}
	if (!royale_vehicles_switch_parse(value, &royale_vehicles.seat_second, &royale_vehicles.seat_slot))
	{
		platform_log("royale vehicles: HALO_ROYALE_VEHICLES=%s refused: not make or make:<second>:<slot> in whole "
			"numbers (a second from 1 to %d, a slot below %d); nothing is made", value, ROYALE_VEHICLES_MAXIMUM_SECOND,
			ROYALE_MAXIMUM_PLAYERS);
		return;
	}
	royale_vehicles.switch_on = TRUE;
}

void royale_vehicles_tick(
	void)
{
}

void royale_vehicles_reset(
	void)
{
	royale_vehicles.switch_on = FALSE;
	royale_vehicles.seat_second = NONE;
	royale_vehicles.seat_slot = NONE;
}
