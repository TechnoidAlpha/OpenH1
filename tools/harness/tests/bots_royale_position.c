/*
BOTS_ROYALE_POSITION.C (test)

Where a Royale bot takes a player to be (port/linux/game/bots_royale.c's
bots_royale_player_position, with source/objects/objects.c's
object_get_origin): a unit on foot at its own position, a seated one at its
seat's place in the world, not at its place in the vehicle.
test_bots_royale_position.py takes the code (generated.inc).
*/

#include "harness.h"
#include <math.h>

typedef struct { real scale; real_vector3d forward, left, up; real_point3d position; } real_matrix4x3;

struct player_datum
{
	long unit_index;
};

/* (only what the functions read) */
struct object_datum
{
	struct
	{
		real_point3d position;
		long parent_object_index;
		short parent_node_index;
	} object;
};

enum { ON_FOOT, SEATED, VEHICLE, NUMBER_OF_OBJECTS };
enum { SEAT_NODE = 3 };

static struct player_datum player;
static struct object_datum objects[NUMBER_OF_OBJECTS];
/* the vehicle's seat node, turned a quarter, far from the island's middle */
static real_matrix4x3 seat = { 1.0f, { 0.0f, 1.0f, 0.0f }, { -1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
	{ 60.0f, -40.0f, 5.0f } };

static struct player_datum *player_get(long player_index)
{
	(void)player_index;
	return &player;
}

static struct object_datum *object_get(long object_index)
{
	CHECK(object_index >= 0 && object_index < NUMBER_OF_OBJECTS, "object %ld", object_index);
	return &objects[object_index];
}

static real_matrix4x3 *object_get_node_matrix(long object_index, short node_index)
{
	CHECK(object_index == VEHICLE && node_index == SEAT_NODE, "the matrix of object %ld, node %d", object_index,
		node_index);
	return &seat;
}

static real_point3d *matrix4x3_transform_point(real_matrix4x3 const *matrix, real_point3d const *in, real_point3d *out)
{
	out->x = matrix->position.x + matrix->forward.i * in->x + matrix->left.i * in->y + matrix->up.i * in->z;
	out->y = matrix->position.y + matrix->forward.j * in->x + matrix->left.j * in->y + matrix->up.j * in->z;
	out->z = matrix->position.z + matrix->forward.k * in->x + matrix->left.k * in->y + matrix->up.k * in->z;
	return out;
}

#include "generated.inc"

static boolean at(real_point3d const *point, real x, real y, real z)
{
	return fabsf(point->x - x) < 1e-3f && fabsf(point->y - y) < 1e-3f && fabsf(point->z - z) < 1e-3f;
}

static void setup(void)
{
	objects[ON_FOOT].object.position = (real_point3d){ 12.0f, 34.0f, 6.0f };
	objects[ON_FOOT].object.parent_object_index = NONE;
	/* (a driver's place in the seat) */
	objects[SEATED].object.position = (real_point3d){ 0.4f, -0.3f, 0.2f };
	objects[SEATED].object.parent_object_index = VEHICLE;
	objects[SEATED].object.parent_node_index = SEAT_NODE;
}

static void case_on_foot(void)
{
	real_point3d position;

	player.unit_index = ON_FOOT;
	CHECK(bots_royale_player_position(0, &position), "%s", "no position on foot");
	CHECK(at(&position, 12.0f, 34.0f, 6.0f), "on foot at %f %f %f", position.x, position.y, position.z);
}

static void case_seated(void)
{
	real_point3d position;

	player.unit_index = SEATED;
	CHECK(bots_royale_player_position(0, &position), "%s", "no position in a seat");
	CHECK(sqrtf(position.x * position.x + position.y * position.y) > 30.0f,
		"in a seat far out, taken to be at %f %f: the island's middle", position.x, position.y);
	CHECK(at(&position, 60.3f, -39.6f, 5.2f), "in a seat at %f %f %f", position.x, position.y, position.z);
}

static void case_no_unit(void)
{
	real_point3d position;

	CHECK(!bots_royale_player_position(NONE, &position), "%s", "a position for no player");
	player.unit_index = NONE;
	CHECK(!bots_royale_player_position(0, &position), "%s", "a position for a player with no unit");
}

int main(int argc, char **argv)
{
	const char *name = argc > 1 ? argv[1] : "";

	setup();
	if (!strcmp(name, "on-foot")) case_on_foot();
	else if (!strcmp(name, "seated")) case_seated();
	else if (!strcmp(name, "no-unit")) case_no_unit();
	else
	{
		fprintf(stderr, "no case %s\n", name);
		return 2;
	}
	return 0;
}
