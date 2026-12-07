/*
MENU_TABS_FOLDER.C (test)

Tabs drawn as folders (<tabs style="folder">), their helpers taken from
menu_screen_tall.inc: whether a tab's id is one of the marked binding's
words, a folder's width, the folders' places along the room between the
keys (spread where they fit, side by side where they do not, a hidden one
taking no room) and where folders wider than the room are shown from (the
tab kept and one either side of it in sight); with keys of a picture
(keys="..."), how the folders glide to where they are shown from and which
are shown while they are cut between the keys. The generated under_test.inc
supplies the TALL_FOLDER_* and TALL_TABS_GLIDE_MS constants and
tall_word_in, tall_folder_width, tall_folders_along, tall_folders_start,
tall_tabs_glide and tall_folder_in.
*/

#include "harness.h"

#include <stdlib.h>
#include <string.h>

#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif

#include "under_test.inc"

#define COUNT 8

static short words[COUNT];
static boolean marked[COUNT], hidden[COUNT];
static short span[COUNT];
static long along[COUNT];

static void folders(short count, short each)
{
	short index;

	for (index = 0; index < COUNT; index++)
	{
		words[index] = each;
		marked[index] = FALSE;
		hidden[index] = FALSE;
	}
	(void)count;
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";

	CASE("word")
	{
		CHECK(tall_word_in("all saved", "saved"), "the second word not found");
		CHECK(tall_word_in("saved all", "saved"), "the first word not found");
		CHECK(tall_word_in("saved", "saved"), "the only word not found");
		CHECK(tall_word_in("unsaved saved", "saved"), "a word found only inside another");
		CHECK(!tall_word_in("unsaved", "saved"), "a word inside another taken as it");
		CHECK(!tall_word_in("savedgame", "saved"), "a word's start taken as it");
		CHECK(!tall_word_in("", "saved"), "a word in no words");
		CHECK(!tall_word_in("all saved", ""), "no word found");
		CHECK(!tall_word_in("all saved", NULL), "no id found");
	}
	CASE("width")
	{
		CHECK(tall_folder_width(40, FALSE) == 40 + 2 * TALL_FOLDER_PAD, "a folder %d wide",
			tall_folder_width(40, FALSE));
		CHECK(tall_folder_width(40, TRUE) == 40 + 2 * TALL_FOLDER_PAD + TALL_FOLDER_DOT_ROOM,
			"a marked folder %d wide, no room for its dot", tall_folder_width(40, TRUE));
		CHECK(TALL_FOLDER_DOT_ROOM >= (short)(TALL_FOLDER_DOT_GAP + 2.0f * TALL_FOLDER_DOT), "the dot's room");
		CHECK(tall_folder_width(-5, FALSE) == 2 * TALL_FOLDER_PAD, "no words, a folder of its pads");
	}
	CASE("along")
	{
		long right;
		short index, width = tall_folder_width(40, FALSE);

		/* (where they fit: spread, the first at the room's left, the last's
		right at its right, the gaps alike) */
		folders(3, 40);
		right = tall_folders_along(3, words, marked, hidden, 400, span, along);
		CHECK(along[0] == 0 && right == 400, "fitting folders from %ld to %ld, not the room", along[0], right);
		CHECK(span[0] == width && span[2] == width, "a folder's span %d", span[0]);
		CHECK(labs((along[1] - along[0]) - (along[2] - along[1])) <= 1, "the gaps not alike");
		/* (a hidden one taking no room, the others spread as two) */
		hidden[1] = TRUE;
		right = tall_folders_along(3, words, marked, hidden, 400, span, along);
		CHECK(span[1] == 0, "a hidden folder %d wide", span[1]);
		CHECK(along[0] == 0 && right == 400 && along[2] == 400 - width, "two folders from %ld to %ld", along[0], right);
		/* (wider than the room: side by side, a gap apart) */
		folders(COUNT, 40);
		marked[3] = TRUE;
		right = tall_folders_along(COUNT, words, marked, hidden, 300, span, along);
		for (index = 1; index < COUNT; index++)
		{
			CHECK(along[index] - (along[index - 1] + span[index - 1]) == TALL_FOLDER_GAP,
				"folders %d and %d %ld apart", index - 1, index, along[index] - (along[index - 1] + span[index - 1]));
		}
		CHECK(span[3] == width + TALL_FOLDER_DOT_ROOM, "the marked folder %d wide", span[3]);
		CHECK(right == along[COUNT - 1] + span[COUNT - 1], "the last's right %ld", right);
	}
	CASE("start")
	{
		long right, start, room = 300;
		short keep, first = 0;

		/* (where they fit, from the first whatever is kept) */
		folders(3, 40);
		right = tall_folders_along(3, words, marked, hidden, 400, span, along);
		CHECK(tall_folders_start(3, span, along, right, 400, 2, &first) == 0 && first == 0,
			"fitting folders shown from %d", first);
		/* (wider: the tab kept and one either side in sight, nothing past the
		last; there and back) */
		folders(COUNT, 40);
		right = tall_folders_along(COUNT, words, marked, hidden, room, span, along);
		for (keep = 0; keep < 2 * COUNT; keep++)
		{
			short at = (short)(keep < COUNT ? keep : 2 * COUNT - 1 - keep);
			short before = (short)MAX(at - 1, 0), after = (short)MIN(at + 1, COUNT - 1);

			start = tall_folders_start(COUNT, span, along, right, room, at, &first);
			CHECK(along[before] >= start && along[after] + span[after] - start <= room,
				"tab %d kept: shown from %ld, folders %d to %d not in sight", at, start, before, after);
			CHECK(start >= 0 && start <= right - room, "tab %d kept: shown from %ld, past the last", at, start);
		}
		start = tall_folders_start(COUNT, span, along, right, room, COUNT - 1, &first);
		CHECK(right - start == room, "the last kept: its right %ld from the room's right", room - (right - start));
		/* (none kept: where it was, never past the last) */
		first = COUNT - 1;
		start = tall_folders_start(COUNT, span, along, right, room, NONE, &first);
		CHECK(start <= right - room, "none kept: shown from %ld, past the last", start);
	}
	CASE("glide")
	{
		real at = 0.0f, was;
		long frames = 0;

		/* (the first frame: there at once) */
		CHECK(tall_tabs_glide(37.0f, 200.0f, -1) == 200.0f, "the first frame not where they are shown from");
		/* (no time: where they were) */
		CHECK(tall_tabs_glide(37.0f, 200.0f, 0) == 37.0f, "moved in no time");
		/* (most of the way in TALL_TABS_GLIDE_MS, more of it the longer) */
		at = tall_tabs_glide(0.0f, 100.0f, (long)TALL_TABS_GLIDE_MS);
		CHECK(at >= 40.0f && at < 100.0f, "%.1f of the way in the glide's time", at);
		CHECK(tall_tabs_glide(0.0f, 100.0f, 1000) > at, "no further in longer");
		/* (back the other way, as far) */
		CHECK(tall_tabs_glide(100.0f, 0.0f, (long)TALL_TABS_GLIDE_MS) == 100.0f - at, "not alike both ways");
		/* (frame by frame: never past it, there in a few hundred milliseconds) */
		at = 0.0f;
		do
		{
			was = at;
			at = tall_tabs_glide(at, 300.0f, 16);
			CHECK(at > was && at <= 300.0f, "frame %ld: from %.2f to %.2f", frames, was, at);
			frames++;
		} while (at != 300.0f && frames < 1000);
		CHECK(at == 300.0f && frames * 16 <= 600, "there after %ld frames (%.2f)", frames, at);
	}
	CASE("in")
	{
		/* (whole: only those whole in the room) */
		CHECK(tall_folder_in(0.0f, 50, 200, FALSE), "the first whole one not shown");
		CHECK(tall_folder_in(150.0f, 50, 200, FALSE), "the last whole one not shown");
		CHECK(!tall_folder_in(-10.0f, 50, 200, FALSE), "a part one before the room shown");
		CHECK(!tall_folder_in(160.0f, 50, 200, FALSE), "a part one past the room shown");
		CHECK(tall_folder_in(-0.4f, 50, 200, FALSE) && tall_folder_in(150.4f, 50, 200, FALSE),
			"a whole one half a unit out not shown");
		/* (cut: any part of it in the room) */
		CHECK(tall_folder_in(-10.0f, 50, 200, TRUE), "a cut one partly before the room not shown");
		CHECK(tall_folder_in(160.0f, 50, 200, TRUE), "a cut one partly past the room not shown");
		CHECK(!tall_folder_in(-50.0f, 50, 200, TRUE), "a cut one wholly before the room shown");
		CHECK(!tall_folder_in(200.0f, 50, 200, TRUE), "a cut one wholly past the room shown");
	}
	return 0;
}
