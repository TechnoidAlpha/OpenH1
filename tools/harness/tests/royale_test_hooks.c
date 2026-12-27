/*
ROYALE_TEST_HOOKS.C (test)

Royale's test settings (port/linux/game/royale.c's royale_test_setting and
royale_debug_seconds, network_test.c's network_test_hooks): a network test's
run takes HALO_ROYALE_* from the environment; a player's game (no
debug.network_test) never does, whatever is set; and HALO_ROYALE_GULAG_KILL's
kills (royale_gulag.c) are read strictly. test_royale_test_hooks.py
takes the code (under_test.inc).
*/

#include "harness.h"

#define MAX(a, b) ((a) > (b) ? (a) : (b))

static char const *network_test_setting = "";

static char const *config_string(char const *name)
{
	return !strcmp(name, "debug.network_test") ? network_test_setting : "";
}

static void platform_log(char const *format, ...)
{
	(void)format;
}

#include "under_test.inc"

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	setenv("HALO_ROYALE_LOBBY_SECONDS", "3", 1);
	setenv("HALO_ROYALE_MAP_CONFIG", "b30-test.toml", 1);
	unsetenv("HALO_ROYALE_RESULTS_SECONDS");
	CASE("test_run")
	{
		network_test_setting = "log";
		CHECK(royale_debug_seconds("HALO_ROYALE_LOBBY_SECONDS", 20) == 3, "a test's lobby seconds not taken");
		CHECK(royale_debug_seconds("HALO_ROYALE_RESULTS_SECONDS", 15) == 15, "an unset setting not the default");
		CHECK(royale_test_setting("HALO_ROYALE_MAP_CONFIG") &&
			!strcmp(royale_test_setting("HALO_ROYALE_MAP_CONFIG"), "b30-test.toml"), "a test's map config not taken");
		return 0;
	}
	CASE("player_game")
	{
		network_test_setting = "";
		CHECK(royale_debug_seconds("HALO_ROYALE_LOBBY_SECONDS", 20) == 20, "a player's game took the lobby seconds");
		CHECK(royale_test_setting("HALO_ROYALE_MAP_CONFIG") == NULL, "a player's game took a map config file");
		return 0;
	}
	/* HALO_ROYALE_BRING_BACK=<second>[:<slot>[:<beacon>]]: whole numbers in
	range, the parts not named NONE; anything else refused with nothing
	written (the switch stays off) */
	CASE("bring_back_parse")
	{
		static char const *const refused[] = { "70:", "70x", "70:abc", "70:-1", "-70", " 70", "70 ", "70:5:", "::",
			":5", "70::2", "70:128", "70:5:8", "70:5:2:1", "86401", "1234567890" };
		long second = -7, slot = -7, beacon = -7;
		short index;

		CHECK(royale_test_bring_back_parse("70", &second, &slot, &beacon) && second == 70 && slot == NONE &&
			beacon == NONE, "\"70\" read as %ld, %ld, %ld", second, slot, beacon);
		CHECK(royale_test_bring_back_parse("75:6", &second, &slot, &beacon) && second == 75 && slot == 6 &&
			beacon == NONE, "\"75:6\" read as %ld, %ld, %ld", second, slot, beacon);
		CHECK(royale_test_bring_back_parse("70:5:2", &second, &slot, &beacon) && second == 70 && slot == 5 &&
			beacon == 2, "\"70:5:2\" read as %ld, %ld, %ld", second, slot, beacon);
		CHECK(royale_test_bring_back_parse("0:127:7", &second, &slot, &beacon) && second == 0 && slot == 127 &&
			beacon == 7, "the limits themselves refused");
		CHECK(royale_test_bring_back_parse("86400:0:0", &second, &slot, &beacon) && second == 86400 && slot == 0 &&
			beacon == 0, "the last second and slot 0 refused");
		for (index = 0; index < (short)(sizeof(refused) / sizeof(refused[0])); index++)
		{
			second = slot = beacon = -7;
			CHECK(!royale_test_bring_back_parse(refused[index], &second, &slot, &beacon), "\"%s\" read", refused[index]);
			CHECK(second == -7 && slot == -7 && beacon == -7, "\"%s\" refused but written", refused[index]);
		}
		return 0;
	}
	/* HALO_ROYALE_GULAG_KILL=<second>:<slot>[,<second>:<slot>...]: whole
	numbers in range, at most 16 kills; anything else refused, no one killed */
	CASE("gulag_kill")
	{
		static char const *const refused[] = { "70", "70:", ":5", "70:x", "-1:2", " 70:5", "70:5 ", "70:128",
			"86401:1", "70:5,", "70:5;80:1", "70:5,80", "70:5:1", "1234567890:1",
			"1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1" };
		struct royale_gulag_test_kill const *kills = royale_gulag.debug_kills;
		short index;

		setenv("HALO_ROYALE_GULAG_KILL", "70:5,80:127,86400:0", 1);
		network_test_setting = "";
		royale_gulag_test_kills_read();
		CHECK(royale_gulag.debug_kill_count == 0, "a player's game took the kills");
		network_test_setting = "log";
		royale_gulag_test_kills_read();
		CHECK(royale_gulag.debug_kill_count == 3 && kills[0].second == 70 && kills[0].slot == 5 &&
			kills[1].second == 80 && kills[1].slot == 127 && kills[2].second == 86400 && kills[2].slot == 0,
			"the kills read otherwise (%d)", royale_gulag.debug_kill_count);
		setenv("HALO_ROYALE_GULAG_KILL", "1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1,1:1", 1);
		royale_gulag_test_kills_read();
		CHECK(royale_gulag.debug_kill_count == 16, "sixteen kills read as %d", royale_gulag.debug_kill_count);
		for (index = 0; index < (short)(sizeof(refused) / sizeof(refused[0])); index++)
		{
			setenv("HALO_ROYALE_GULAG_KILL", refused[index], 1);
			royale_gulag_test_kills_read();
			CHECK(royale_gulag.debug_kill_count == 0, "\"%s\" read", refused[index]);
		}
		unsetenv("HALO_ROYALE_GULAG_KILL");
		royale_gulag_test_kills_read();
		CHECK(royale_gulag.debug_kill_count == 0, "kills with no switch");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
