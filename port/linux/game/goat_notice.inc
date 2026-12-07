/*
GOAT_NOTICE.INC

Short, bounded notices for GOAT Settings.  This unit has no menu or engine
dependencies, so the Settings screen supplies the words and row limits.
*/

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the most raw config characters shown before an ellipsis */
#define GOAT_NOTICE_RAW_MOST 24

/* begin an output string, including a harmless zero-sized-buffer case */
static void goat_notice_begin(char *out, unsigned long size)
{
	if (out != NULL && size != 0)
		out[0] = '\0';
}

/* append text without writing outside the caller's output buffer */
static void goat_notice_put(char *out, unsigned long size, unsigned long *used, char const *text)
{
	if (out == NULL || size == 0 || text == NULL)
		return;
	while (*text != '\0' && *used + 1 < size)
		out[(*used)++] = *text++;
	out[*used] = '\0';
}

/* whether a non-empty message fitted at least one character in the output */
static int goat_notice_written(char *out, unsigned long size)
{
	return out != NULL && size > 1 && out[0] != '\0';
}

/* append raw config text, replacing a long tail with an ellipsis */
static void goat_notice_raw(char *out, unsigned long size, unsigned long *used, char const *raw)
{
	unsigned long length;
	unsigned long shown;

	length = (unsigned long)strlen(raw);
	shown = length;
	if (length > GOAT_NOTICE_RAW_MOST)
		shown = GOAT_NOTICE_RAW_MOST;
	while (shown != 0)
	{
		char one[2];

		one[0] = *raw++;
		one[1] = '\0';
		goat_notice_put(out, size, used, one);
		shown--;
	}
	if (length > GOAT_NOTICE_RAW_MOST)
		goat_notice_put(out, size, used, "...");
}

/* whether c is ASCII whitespace accepted around a config number */
static int goat_notice_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}

/* whether text spells an infinity accepted by strtod */
static int goat_notice_infinite_text(char const *text)
{
	char const *p;

	p = text;
	while (goat_notice_space(*p))
		p++;
	if (*p == '+' || *p == '-')
		p++;
	if (!((p[0] == 'i' || p[0] == 'I') && (p[1] == 'n' || p[1] == 'N') && (p[2] == 'f' || p[2] == 'F')))
		return 0;
	p += 3;
	if ((p[0] == 'i' || p[0] == 'I') && (p[1] == 'n' || p[1] == 'N') && (p[2] == 'i' || p[2] == 'I') && (p[3] == 't' || p[3] == 'T') && (p[4] == 'y' || p[4] == 'Y'))
		p += 5;
	while (goat_notice_space(*p))
		p++;
	return *p == '\0';
}

/* parse a finite config number (the whole text one number), allowing spaces at either end */
static int goat_notice_whole(char const *raw, double *number)
{
	char *end;
	double value;

	value = strtod(raw, &end);
	if (end == raw)
		return 0;
	while (goat_notice_space(*end))
		end++;
	if (*end != '\0')
		return 0;
	if (value != value || goat_notice_infinite_text(raw))
		return 0;
	*number = value;
	return 1;
}

/* a row's help with its note after it, one paragraph as the stock panel
has it (menu_engine_row_help): "help note", either alone where the other is
none or empty */
static int goat_notice_help_note(char const *help, char const *note, char *out, unsigned long size)
{
	unsigned long used;

	goat_notice_begin(out, size);
	if (out == NULL)
		return 0;
	used = 0;
	if (help != NULL)
		goat_notice_put(out, size, &used, help);
	if (help != NULL && help[0] != '\0' && note != NULL && note[0] != '\0')
		goat_notice_put(out, size, &used, " ");
	if (note != NULL)
		goat_notice_put(out, size, &used, note);
	return goat_notice_written(out, size);
}

/* make the notice after Settings could not save one or more changes */
static int goat_notice_not_saved(int count, char const *label, char *out, unsigned long size)
{
	char number[32];
	unsigned long used;

	goat_notice_begin(out, size);
	if (count <= 0 || out == NULL)
		return 0;
	used = 0;
	goat_notice_put(out, size, &used, "NOT SAVED: ");
	if (label == NULL || label[0] == '\0')
	{
		sprintf(number, "%d", count);
		goat_notice_put(out, size, &used, number);
		goat_notice_put(out, size, &used, count == 1 ? " SETTING" : " SETTINGS");
	}
	else
	{
		goat_notice_put(out, size, &used, label);
		if (count > 1)
		{
			sprintf(number, "%d", count - 1);
			goat_notice_put(out, size, &used, " AND ");
			goat_notice_put(out, size, &used, number);
			goat_notice_put(out, size, &used, " MORE");
		}
	}
	return goat_notice_written(out, size);
}

/* make the help panel's lines after a save failed: what went wrong, why
(error: errno from the write, 0 when not known) and what to do, ending in
what tries again ("press APPLY to try again") */
static int goat_notice_not_saved_again_help(int error, char const *what, char const *again, char *out,
	unsigned long size)
{
	unsigned long used;
	char const *cause = "config.toml could not be written.";
	char const *fix = "Close any program that has it open, then ";

	goat_notice_begin(out, size);
	if (out == NULL || size == 0)
		return 0;
	if (error == EACCES || error == EPERM || error == EROFS)
	{
		cause = "config.toml or its folder is read-only.";
		fix = "Make it writable, then ";
	}
	else if (error == ENOSPC
#ifdef EDQUOT
		|| error == EDQUOT
#endif
		)
	{
		cause = "the disk is full.";
		fix = "Free some space, then ";
	}
	used = 0;
	goat_notice_put(out, size, &used, what);
	goat_notice_put(out, size, &used, " not saved: ");
	goat_notice_put(out, size, &used, cause);
	goat_notice_put(out, size, &used, " ");
	goat_notice_put(out, size, &used, fix);
	goat_notice_put(out, size, &used, again);
	goat_notice_put(out, size, &used, ".");
	return goat_notice_written(out, size);
}

/* make the help panel's lines after APPLY could not save: APPLY tries again */
static int goat_notice_not_saved_help(int error, char *out, unsigned long size)
{
	return goat_notice_not_saved_again_help(error, "Your changes are", "press APPLY to try again", out, size);
}

/* make the Settings help line that explains a setting's default */
static int goat_notice_default(char const *default_word, char const *value_word, int set_by_you, char *out, unsigned long size)
{
	unsigned long used;

	goat_notice_begin(out, size);
	if (default_word == NULL || default_word[0] == '\0' || out == NULL)
		return 0;
	used = 0;
	goat_notice_put(out, size, &used, "Default: ");
	goat_notice_put(out, size, &used, default_word);
	if (!set_by_you)
		goat_notice_put(out, size, &used, ".");
	else if (value_word == NULL || value_word[0] == '\0' || strcmp(default_word, value_word) == 0)
		goat_notice_put(out, size, &used, " (set by you).");
	else
	{
		goat_notice_put(out, size, &used, ". Set by you: ");
		goat_notice_put(out, size, &used, value_word);
		goat_notice_put(out, size, &used, ".");
	}
	return goat_notice_written(out, size);
}

/* make the Settings help line saying the player set a setting whose default
goat.default gives on its own line: "Set by you." while its value is the
default (or not given), else "Set by you: <value>."; none while the player
has not set it or it has no default to set it from */
static int goat_notice_set_by_you(char const *default_word, char const *value_word, int set_by_you, char *out, unsigned long size)
{
	unsigned long used;

	goat_notice_begin(out, size);
	if (!set_by_you || default_word == NULL || default_word[0] == '\0' || out == NULL)
		return 0;
	used = 0;
	if (value_word == NULL || value_word[0] == '\0' || strcmp(default_word, value_word) == 0)
		goat_notice_put(out, size, &used, "Set by you.");
	else
	{
		goat_notice_put(out, size, &used, "Set by you: ");
		goat_notice_put(out, size, &used, value_word);
		goat_notice_put(out, size, &used, ".");
	}
	return goat_notice_written(out, size);
}

/* make the Settings help line for a config value the row cannot represent */
static int goat_notice_unshown(char const *raw, int number_row, double least, double most, int matched, char *out, unsigned long size)
{
	char limits[96];
	double value;
	unsigned long used;

	goat_notice_begin(out, size);
	if (raw == NULL || raw[0] == '\0' || out == NULL)
		return 0;
	if (!number_row)
	{
		if (matched)
			return 0;
		used = 0;
		goat_notice_put(out, size, &used, "config.toml has ");
		goat_notice_raw(out, size, &used, raw);
		goat_notice_put(out, size, &used, ", which is none of this row's values.");
		return goat_notice_written(out, size);
	}
	if (!goat_notice_whole(raw, &value))
	{
		used = 0;
		goat_notice_put(out, size, &used, "config.toml has ");
		goat_notice_raw(out, size, &used, raw);
		goat_notice_put(out, size, &used, ", which is not a number.");
		return goat_notice_written(out, size);
	}
	if (value < least || value > most)
	{
		used = 0;
		sprintf(limits, "%g to %g", least, most);
		goat_notice_put(out, size, &used, "config.toml has ");
		goat_notice_raw(out, size, &used, raw);
		goat_notice_put(out, size, &used, "; this row goes from ");
		goat_notice_put(out, size, &used, limits);
		goat_notice_put(out, size, &used, ", so it shows the default.");
		return goat_notice_written(out, size);
	}
	return 0;
}
