/*
SUBTITLES_SPEAKER.C (test)

The speaker a subtitle names from its sound's tag (port/linux/game/
subtitles.c's subtitles_speaker, #1771): the ending as it is before its
digits are dropped (b30's sarge2 is another sergeant, not Johnson's sarge), a level's
own entry (b40's sergeant, named by no one), the first word of a name with a
space (#1773: monitor humming, pilot 2), a cutscene's name by its first word
where its last is a number (cor_01). The tags are the stock campaign's (but
the folder-like b40x and a30_350, made up).
test_subtitles_speaker.py takes the code and its table from the sources.
*/

#include "harness.h"

#include <wchar.h>

#define NUMBEROF(array) ((short)(sizeof(array) / sizeof((array)[0])))

#include "under_test.inc"

static void check(char const *tag_path, wchar_t const *wanted)
{
	wchar_t const *speaker = subtitles_speaker(tag_path);

	CHECK(wanted ? speaker && !wcscmp(speaker, wanted) : !speaker, "%s: %ls, not %ls", tag_path,
		speaker ? speaker : L"(none)", wanted ? wanted : L"(none)");
}

int main(int argc, char **argv)
{
	char const *test = argc > 1 ? argv[1] : "";

	if (!strcmp(test, "sarge2"))
	{
		check("sound\\dialog\\b30\\b30_250_sarge2", L"MARINE SERGEANT");
		check("SOUND\\DIALOG\\B30\\B30_250_SARGE2", L"MARINE SERGEANT");
		check("sound\\dialog\\a30\\a30_521_sarge2", L"MARINE SERGEANT");
	}
	else if (!strcmp(test, "johnson"))
	{
		check("sound\\dialog\\a30\\a30_160_sarge", L"SERGEANT JOHNSON");
		check("sound\\dialog\\a50\\a50_insert_030_sarge", L"SERGEANT JOHNSON");
		check("sound\\dialog\\x10\\sgt05b", L"SERGEANT JOHNSON");
		check("sound\\dialog\\x50\\sgt01", L"SERGEANT JOHNSON");
	}
	else if (!strcmp(test, "level"))
	{
		check("sound\\dialog\\b40\\b40_120_sarge", L"SERGEANT");
		check("Sound\\Dialog\\B40\\b40_120_sarge", L"SERGEANT");
		/* (another folder whose name starts as b40's) */
		check("sound\\dialog\\b40x\\b40_120_sarge", L"SERGEANT JOHNSON");
	}
	else if (!strcmp(test, "spaces"))
	{
		check("sound\\dialog\\b30\\b30_350_pilot 2", L"PILOT");
		check("sound\\dialog\\monitor\\monitor humming", L"343 GUILTY SPARK");
		check("sound\\dialog\\monitor\\player dead1", L"343 GUILTY SPARK");
		check("sound\\dialog\\monitor\\getting shot", NULL);
	}
	else if (!strcmp(test, "cutscenes"))
	{
		check("sound\\dialog\\x30\\cor_01", L"CORTANA");
		check("sound\\dialog\\x30\\lif_04", L"PILOT");
		check("sound\\dialog\\x30\\mar1_02", L"MARINE");
		check("sound\\dialog\\x70\\che_03b", L"MASTER CHIEF");
		check("sound\\dialog\\x70\\mon_05", L"343 GUILTY SPARK");
		check("sound\\dialog\\x70\\sgt_easter_01", L"SERGEANT JOHNSON");
	}
	else if (!strcmp(test, "others"))
	{
		check("sound\\dialog\\x10\\cor04b", L"CORTANA");
		check("sound\\dialog\\a10\\a10_490_crewman2", L"CREWMAN");
		check("sound\\dialog\\x50\\mar101", L"MARINE");
		check("sound\\dialog\\x50\\key01", L"CAPTAIN KEYES");
		check("sound\\dialog\\a50\\a50_prison_130_marine3", L"MARINE");
		check("sound\\dialog\\a30\\a30_350", NULL);
		check("sound\\dialog\\x20\\x20_unique1", NULL);
		check("sound\\dialog\\sarge2\\conditional\\combat2\\actions\\flee", NULL);
	}
	else
	{
		fprintf(stderr, "no such case: %s\n", test);
		return 2;
	}
	return 0;
}
