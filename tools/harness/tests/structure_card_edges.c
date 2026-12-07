/*
STRUCTURE_CARD_EDGES.C (test)

The real card_fix and side_moved (port/linux/game/structure_card_edges.c),
which pull a structure light card's texture coordinates off the next picture
of its atlas, on a made-up 64x32 atlas of brightest channels.
test_structure_card_edges.py takes the constants (config.inc), the structures
and the code (under_test.inc).
*/

#include "harness.h"
#include <math.h>
#include "config.inc"

typedef struct { real x, y; } real_point2d;
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define PIN(x, low, high) ((x) < (low) ? (low) : ((x) > (high) ? (high) : (x)))

#include "under_test.inc"

enum { WIDTH = 64, HEIGHT = 32 };

static byte texels[WIDTH * HEIGHT];
static struct structure_card_atlas atlas = { 1, WIDTH, HEIGHT, texels };
static struct structure_card_map map = { 1, 1.0f, 1.0f, 0.0f, 0.0f };

static void fill(long x0, long y0, long x1, long y1, byte value)
{
	long x, y;

	for (y = y0; y < y1; y++)
		for (x = x0; x < x1; x++)
			texels[y * WIDTH + x] = value;
}

/* a card of two triangles over the texel box (x0, y0)-(x1, y1); its
vertices' texels back in box (as card_fix left them) */
static boolean card(real x0, real y0, real x1, real y1, real box[4])
{
	struct structure_card_vertex vertices[4];
	long members[4] = { 0, 1, 2, 3 };
	boolean changed;
	int index;

	memset(vertices, 0, sizeof(vertices));
	vertices[0].texcoord.x = x0 / WIDTH, vertices[0].texcoord.y = y0 / HEIGHT;
	vertices[1].texcoord.x = x1 / WIDTH, vertices[1].texcoord.y = y0 / HEIGHT;
	vertices[2].texcoord.x = x1 / WIDTH, vertices[2].texcoord.y = y1 / HEIGHT;
	vertices[3].texcoord.x = x0 / WIDTH, vertices[3].texcoord.y = y1 / HEIGHT;
	changed = card_fix(&atlas, &map, (byte *)vertices, members, 4);
	box[0] = box[2] = 1e9f;
	box[1] = box[3] = -1e9f;
	for (index = 0; index < 4; index++)
	{
		box[0] = MIN(box[0], vertices[index].texcoord.x * WIDTH);
		box[1] = MAX(box[1], vertices[index].texcoord.x * WIDTH);
		box[2] = MIN(box[2], vertices[index].texcoord.y * HEIGHT);
		box[3] = MAX(box[3], vertices[index].texcoord.y * HEIGHT);
	}
	return changed;
}

static boolean near(real a, real b)
{
	return fabsf(a - b) < 0.01f;
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	real box[4];

	memset(texels, 0, sizeof(texels));
	/* the card's picture, columns 10 to 39, rows 4 to 23 */
	fill(10, 4, 40, 24, 200);

	/* its right side on the next picture (columns 44 on), a black gap of
	four columns (40 to 43) between: the side goes to the gap's middle */
	CASE("neighbour-beside")
	{
		fill(44, 0, 64, 32, 180);
		CHECK(card(8.0f, 2.0f, 45.2f, 26.0f, box), "the card was left on its neighbour");
		CHECK(near(box[1], 42.0f), "its right side at %.2f, not the gap's middle 42", box[1]);
		CHECK(near(box[0], 8.0f) && near(box[2], 2.0f) && near(box[3], 26.0f),
			"its other sides moved: %.2f %.2f %.2f", box[0], box[2], box[3]);
		return 0;
	}
	/* a wide gap: the side goes no more than two texels inside its outer
	line */
	CASE("wide-gap")
	{
		fill(46, 0, 64, 32, 180);
		CHECK(card(8.0f, 2.0f, 47.0f, 26.0f, box), "the card was left on its neighbour");
		CHECK(near(box[1], 43.5f), "its right side at %.2f, not 43.5 (two inside the gap's outer line 45)", box[1]);
		return 0;
	}
	/* a50's lobby disc: only a dark line (16) between the picture and the
	picture below it: the side goes to that line */
	CASE("dark-line-below")
	{
		fill(10, 25, 40, 32, 190);
		fill(10, 24, 40, 25, 16);
		CHECK(card(8.0f, 2.0f, 42.0f, 26.6f, box), "the card was left on the picture below");
		CHECK(near(box[3], 24.5f), "its bottom at %.2f, not the dark line's centre 24.5", box[3]);
		return 0;
	}
	/* the side whose gap a neighbour's column crosses is cleared once the
	other side has left that column */
	CASE("after-the-other-side")
	{
		fill(10, 26, 40, 32, 190);
		fill(42, 0, 64, 32, 180);
		CHECK(card(8.0f, 2.0f, 43.0f, 27.0f, box), "the card was left on its neighbours");
		CHECK(box[1] < 42.0f, "its right side at %.2f, still on the neighbour beside it", box[1]);
		CHECK(box[3] < 26.0f, "its bottom at %.2f, still on the picture below", box[3]);
		return 0;
	}
	/* the picture running off its own box (no gap inside the side): kept */
	CASE("own-picture-kept")
	{
		fill(40, 4, 64, 24, 200);
		CHECK(!card(8.0f, 2.0f, 45.0f, 26.0f, box), "a card cut across its own picture was changed");
		return 0;
	}
	/* a bright frame on the box's edge, a dark line inside it, nothing past
	the edge: the card's own frame, kept */
	CASE("own-frame-kept")
	{
		fill(44, 2, 46, 26, 220);
		CHECK(!card(8.0f, 2.0f, 46.0f, 26.0f, box), "a card's own frame was cut off (right side at %.2f)", box[1]);
		return 0;
	}
	/* a card fixed is fixed again to the same (a bsp's kept copy) */
	CASE("fixed-again-the-same")
	{
		real again[4];

		fill(44, 0, 64, 32, 180);
		card(8.0f, 2.0f, 45.2f, 26.0f, box);
		CHECK(!card(box[0], box[2], box[1], box[3], again), "a fixed card moved again");
		return 0;
	}
	/* a card tiling past the map is no atlas picture: kept */
	CASE("tiling-kept")
	{
		fill(44, 0, 64, 32, 180);
		CHECK(!card(-20.0f, 2.0f, 45.2f, 26.0f, box), "a tiling card was changed");
		return 0;
	}

	fprintf(stderr, "unknown case %s\n", case_name);
	return 2;
}
