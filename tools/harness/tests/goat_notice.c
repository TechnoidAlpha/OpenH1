/* goat_notice.inc: bounded notices for GOAT Settings. */
#include "harness.h"
#include "under_test.inc"

static void goat_notice_clear(char *buffer, unsigned long size, char fill)
{
	unsigned long i;

	for (i = 0; i < size; i++)
		buffer[i] = fill;
}

int main(int argc, char **argv)
{
	char const *case_name;
	char out[160];
	char raw[40];

	case_name = argc > 1 ? argv[1] : "";
	CASE("not_saved_empty") { CHECK(!goat_notice_not_saved(0, "Video", out, sizeof(out)) && out[0] == '\0', "no changes is empty"); return 0; }
	CASE("not_saved_one") { CHECK(goat_notice_not_saved(1, "Video", out, sizeof(out)) && strcmp(out, "NOT SAVED: Video") == 0, "one label"); CHECK(goat_notice_not_saved(1, NULL, out, sizeof(out)) && strcmp(out, "NOT SAVED: 1 SETTING") == 0, "one unnamed"); return 0; }
	CASE("not_saved_more") { CHECK(goat_notice_not_saved(2, "Video", out, sizeof(out)) && strcmp(out, "NOT SAVED: Video AND 1 MORE") == 0, "two label"); CHECK(goat_notice_not_saved(3, "", out, sizeof(out)) && strcmp(out, "NOT SAVED: 3 SETTINGS") == 0, "many unnamed"); return 0; }
	CASE("not_saved_help") { CHECK(goat_notice_not_saved_help(EROFS, out, sizeof(out)) && strcmp(out, "Your changes are not saved: config.toml or its folder is read-only. Make it writable, then press APPLY to try again.") == 0, "read-only"); CHECK(goat_notice_not_saved_help(EACCES, out, sizeof(out)) && strstr(out, "read-only") != NULL, "denied"); CHECK(goat_notice_not_saved_help(ENOSPC, out, sizeof(out)) && strcmp(out, "Your changes are not saved: the disk is full. Free some space, then press APPLY to try again.") == 0, "full"); CHECK(goat_notice_not_saved_help(0, out, sizeof(out)) && strcmp(out, "Your changes are not saved: config.toml could not be written. Close any program that has it open, then press APPLY to try again.") == 0, "unknown"); CHECK(goat_notice_not_saved_help(EIO, out, sizeof(out)) && strstr(out, "could not be written") != NULL, "other"); CHECK(goat_notice_not_saved_help(ENOSPC, out, 12) && strlen(out) == 11, "bounded"); return 0; }
	CASE("default_empty") { CHECK(!goat_notice_default(NULL, "on", 0, out, sizeof(out)) && out[0] == '\0', "no default"); return 0; }
	CASE("default_plain") { CHECK(goat_notice_default("on", "off", 0, out, sizeof(out)) && strcmp(out, "Default: on.") == 0, "unset"); return 0; }
	CASE("default_same") { CHECK(goat_notice_default("on", "on", 1, out, sizeof(out)) && strcmp(out, "Default: on (set by you).") == 0, "same"); CHECK(goat_notice_default("on", "", 1, out, sizeof(out)) && strcmp(out, "Default: on (set by you).") == 0, "empty value"); return 0; }
	CASE("default_changed") { CHECK(goat_notice_default("on", "off", 1, out, sizeof(out)) && strcmp(out, "Default: on. Set by you: off.") == 0, "changed"); return 0; }
	CASE("set_by_you_unset") { CHECK(!goat_notice_set_by_you("on", "off", 0, out, sizeof(out)) && out[0] == '\0', "not set"); CHECK(!goat_notice_set_by_you(NULL, "off", 1, out, sizeof(out)) && out[0] == '\0', "no default"); CHECK(!goat_notice_set_by_you("", "off", 1, out, sizeof(out)) && out[0] == '\0', "empty default"); return 0; }
	CASE("set_by_you_same") { CHECK(goat_notice_set_by_you("on", "on", 1, out, sizeof(out)) && strcmp(out, "Set by you.") == 0, "same"); CHECK(goat_notice_set_by_you("on", "", 1, out, sizeof(out)) && strcmp(out, "Set by you.") == 0, "empty value"); CHECK(goat_notice_set_by_you("on", NULL, 1, out, sizeof(out)) && strcmp(out, "Set by you.") == 0, "no value"); return 0; }
	CASE("set_by_you_changed") { CHECK(goat_notice_set_by_you("on", "off", 1, out, sizeof(out)) && strcmp(out, "Set by you: off.") == 0, "changed"); return 0; }
	CASE("set_by_you_bounded") { goat_notice_clear(out, sizeof(out), 'X'); CHECK(goat_notice_set_by_you("on", "off", 1, out, 12) && strcmp(out, "Set by you:") == 0 && out[12] == 'X', "small buffer stays terminated"); goat_notice_clear(out, sizeof(out), 'X'); CHECK(!goat_notice_set_by_you("on", "off", 1, out, 1) && out[0] == '\0' && out[1] == 'X', "one byte buffer"); goat_notice_clear(out, sizeof(out), 'X'); CHECK(!goat_notice_set_by_you("on", "off", 1, out, 0) && out[0] == 'X', "zero writes nothing"); return 0; }
	CASE("choice") { CHECK(!goat_notice_unshown("on", 0, 0, 0, 1, out, sizeof(out)) && out[0] == '\0', "matched choice"); CHECK(goat_notice_unshown("sideways", 0, 0, 0, 0, out, sizeof(out)) && strcmp(out, "config.toml has sideways, which is none of this row's values.") == 0, "unmatched choice"); return 0; }
	CASE("number_invalid") { CHECK(goat_notice_unshown("12abc", 1, 0, 20, 0, out, sizeof(out)) && strcmp(out, "config.toml has 12abc, which is not a number.") == 0, "junk"); CHECK(goat_notice_unshown("nan", 1, 0, 20, 0, out, sizeof(out)), "nan"); CHECK(goat_notice_unshown("inf", 1, 0, 20, 0, out, sizeof(out)), "inf"); return 0; }
	CASE("number_range") { CHECK(goat_notice_unshown("-1", 1, 0, 10, 0, out, sizeof(out)) && strcmp(out, "config.toml has -1; this row goes from 0 to 10, so it shows the default.") == 0, "below"); CHECK(goat_notice_unshown("11", 1, 0, 10, 0, out, sizeof(out)), "above"); return 0; }
	CASE("number_inside") { CHECK(!goat_notice_unshown(" 12 ", 1, 0, 20, 0, out, sizeof(out)) && out[0] == '\0', "spaced integer"); CHECK(!goat_notice_unshown("0", 1, 0, 10, 0, out, sizeof(out)), "least inclusive"); CHECK(!goat_notice_unshown("10", 1, 0, 10, 0, out, sizeof(out)), "most inclusive"); CHECK(!goat_notice_unshown("0.5", 1, 0, 10, 0, out, sizeof(out)), "fraction inside"); CHECK(goat_notice_unshown("10.5", 1, 0, 10, 0, out, sizeof(out)), "fraction above"); return 0; }
	CASE("raw_long") { memset(raw, 'a', 30); raw[30] = '\0'; CHECK(goat_notice_unshown(raw, 0, 0, 0, 0, out, sizeof(out)) && strcmp(out, "config.toml has aaaaaaaaaaaaaaaaaaaaaaaa..., which is none of this row's values.") == 0, "raw limit"); return 0; }
	CASE("truncation") { goat_notice_clear(out, sizeof(out), 'X'); CHECK(goat_notice_default("on", "off", 1, out, 8) && strcmp(out, "Default") == 0 && out[8] == 'X', "small buffer stays terminated"); goat_notice_clear(out, sizeof(out), 'X'); CHECK(!goat_notice_default("on", "off", 1, out, 1) && out[0] == '\0' && out[1] == 'X', "one byte buffer"); return 0; }
	CASE("help_note") { CHECK(goat_notice_help_note("Classic looks as the Xbox did.", "Changing one shows CUSTOM.", out, sizeof(out)) && strcmp(out, "Classic looks as the Xbox did. Changing one shows CUSTOM.") == 0, "note in the help's paragraph"); CHECK(goat_notice_help_note("Help.", NULL, out, sizeof(out)) && strcmp(out, "Help.") == 0, "no note"); CHECK(goat_notice_help_note("", "Note.", out, sizeof(out)) && strcmp(out, "Note.") == 0, "note alone"); CHECK(!goat_notice_help_note(NULL, NULL, out, sizeof(out)) && out[0] == '\0', "neither"); return 0; }
	CASE("size_zero") { goat_notice_clear(out, sizeof(out), 'X'); CHECK(!goat_notice_default("on", "off", 1, out, 0) && out[0] == 'X', "zero writes nothing"); return 0; }
	return 2;
}
