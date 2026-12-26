/*
RAGDOLLS.C

Ragdolls (display.ragdolls, on by default; Advanced Graphics' RAGDOLLS): a
character killed goes limp and falls as a body falls - knocked by the blow
that killed it, its arms and legs thrown apart by a grenade's blast - and
comes to rest on the ground, the steps or the rocks it lands on, instead of
its death animation's last pose laid onto the ground.

Only the picture. A ragdoll is a pose drawn for a dead body: the body itself
- its place, its node matrices, its hit boxes and markers, what projectiles
meet - is the game's as ever, and nothing here is game state: nothing goes
over the network, into a checkpoint or a saved game, nothing draws from the
game's random numbers or its memory. Each machine of a network game
simulates its own. debug.determinism proves it: a game replayed with
ragdolls and without keeps the same state, tick for tick.

The idea is jojoxdk's "Halo 1 MCC Box3D Physics Mod" (MIT): ragdolls whose
joint types and limits come from the animation graph's limp body nodes,
knees and elbows bending as far as its hinges let them (150 and 145
degrees), a body thrown by the blow that killed it. None of its code or rig
files is used: each rig here is made at run time from the dying body's own
model, collision model and animation graph, and the physics is Jolt Physics
(port/third_party/jolt, MIT; physics_jolt.cpp).

Which bodies: those the game itself lays limp, by their biped's own flag
(uses limp body physics): the marines, crewmen, the Master Chief and the
players, the Covenant, the Flood's combat forms; not the cinematics'
characters, Cortana, the Monitor, sentinels, infection forms or the
scripts' wounded marines. A Custom Edition map's bipeds as their maker set
them.

The rig, made when a body dies:
- a rigid body a joint of the body - the pelvis, the spine and the chest,
  the head, the upper arms, forearms and hands, the thighs, calves (an
  Elite's and a Jackal's horselinks) and feet; the clavicles and the neck
  ride on the chest, fingers, guns, eyes and the like on their nearest
  ancestor's body, every node fixed in its body's frame as it stood at the
  death, so no bone ever stretches;
- its shape the convex hull of the collision model's geometry of the nodes
  it carries (the game's own hit geometry), a limb's trimmed of what lies
  far off its bone (a Jackal's shield); with none, a box about its nodes;
- its mass a human's segment share (Winter's: the head 8.1 per cent, the
  trunk 49.7, a thigh 10, a calf 4.65, a foot 1.45, an upper arm 2.8, a
  forearm 1.6, a hand 0.6) of 80 kg at 1.8 m, as tall as the body is; its
  inertia its shape's, made steady for its joints (Jolt's Stabilize);
- its joint to its parent at its node: a knee, an elbow or a horselink a
  hinge about its node's up axis, bending only the way it bends, from
  straight to the limit (the knee 150 degrees, the elbow 145); the rest a
  swing and twist with a joint of the body's limits each way (the hip 100
  degrees forward, 20 back, 45 out, 15 across; the shoulder raised to 70
  above level; the spine 25 forward, 15 back and aside; the head 45 down,
  35 back; the wrist; the ankle), three fifths of that for a joint the
  animation graph holds still, a limit the dying pose is already past
  allowed that far; friction in every joint, so a limb comes to rest;
- its parts meet the level (the structure's collision surfaces and the
  fixed scenery's, each breakable pane its own body until it breaks), the
  vehicles and machines where the game has them, other ragdolls, and each
  other but those two joints or fewer apart.

The death, as Halo 2 and Halo 3 die: the body plays its own death animation
first (the one the game picks for the blow's direction and the part hit, as
ever) and goes limp partway through it. unit_died (not a feigned one) names
the body, and each tick after that its animation is watched for the moment
the ragdoll takes over:
- a body a vehicle hits goes limp the tick of the hit, moving as the game
  threw it, and the vehicle's hull in the world, moved each tick from
  where the vehicle was to where it is (at its own velocity, so it pushes
  what it meets), strikes it: it rolls up the hood and over, or off the
  side, and the vehicle drives on through;
- a body that a blow (an explosion, a melee blow, or a shot that pushes
  harder than 4 m/s) throws into the air, or that dies in the air, flies on the game's own path playing the game's airborne death
  ("airborne-dead"), and the ragdoll takes over as it meets the ground or a
  wall (any joint of it about to pass into the level the next tick), or
  when the game lands it (in place of "landing-dead");
- at once, the tick after the death, for a big blow that leaves the body on
  its feet, and for one with no death animation (a hard kill's animation
  that throws the body back plays: its throw is the animation's own); a
  body thrown that has no airborne death (its biped's "has no dying
  airborne", or the game never plays one) goes limp at once too;
- else at the animation's key frame where the animation has one; when its
  trunk (pelvis to head) leans 30 degrees further from upright than at the
  death (the body falling: not one that sinks to its knees and kneels a
  while, which would stay kneeling, held by its joints' friction); when its
  head, spine or arms would pass into the level the next tick (a fall into
  a wall or onto the ground); four fifths through the animation at the
  latest; at once for a blow that lands while it plays.
A ragdoll that takes over from the animation starts from the pose the body
had the tick before, each part moving and turning as the animation moved it
(so the first tick's step lands it on the pose the game has now: no pop),
and for the first quarter second is pulled toward the animation's pose as
it goes on - half the way a tick at first, less each tick - then left to
fall limp (ragdoll_drive). A big blow's starts as before: from the pose at
the death, moving as the game threw it, and the blow that killed it
(object_damage_aftermath) bends it: an explosion spreads the limbs from its
centre, the nearest the most; a shot pushes the part nearest its line (3.5
m/s at least), a melee blow the same a little upward (6 m/s at least), and
their neighbours half as much. A blow that strikes a ragdoll wakes it and
bends it again. A blow's pushes are relative (their mean by mass taken out):
the whole body moves only as the game moves it.

The ragdoll follows its body (ragdoll_follow), so that what is drawn stays
where the game's melee blows, grenades and shots find the body: it flops
freely, but goes where the game has the body. A blow that throws the game's
body (a grenade's blast) throws every part of the ragdoll as it changed the
body's velocity, and one that does not move it (a melee blow on a dead body)
only bends the ragdoll; the game's body moving (sliding, pushed, still
thrown from the death) moves the ragdoll with it, and its root (the pelvis),
more than 9 cm across from the body's root node, is drawn back toward it
smoothly, the whole ragdoll at once (at least 0.75 m/s, 3 m/s at most, over
the body's own motion), never slowed when it already goes that way faster,
so its fall is its own. Not while it is pulled toward its death animation,
nor in a vehicle's hit's first quarter second, while the hull strikes it
(then it goes where the game throws the body, ahead of the vehicle). One asleep wakes when the game moves its body.
Before, the ragdolls were thrown by blows of their own (a melee blow at 12
m/s and more, a body's launch no faster than 6 m/s) and drifted from their
bodies: metres from where the game hit them (#1768). Another way would make
the ragdolls game state, the game's body and hits following the ragdoll,
which needs Jolt to be deterministic across machines and in saved games and
checkpoints: not done. The render finds a ragdoll in the cluster it lies in,
not only where the game has its body.

The budget: four awake at most, twelve kept (asleep, drawn as they came to
rest). One falls asleep when Jolt puts it to sleep, when no part has moved
1.5 mm a tick for half a second, or after ten seconds awake, and wakes to
follow its body when the game moves it 6 cm (with no room among the awake,
let go once it has moved 6 m, its body drawn as the game has it); a death past
four awake puts to sleep one nearly at rest, else waits up to three seconds
(its death animation playing) and starts from where that has it; two start
in a tick at most; past twelve kept, the one asleep and not drawn longest is
let go (its body drawn as the game lays it again). A new map, a checkpoint
revert or a saved game lets every one go.

debug.ragdolls (config.toml): 1 a log line each time a ragdoll starts,
sleeps, wakes or is let go, and the cost every ten seconds while any is
kept; 2 each rig too, and how far each one's root is from its body's, each
tick it is awake and each second it sleeps. With it the console's
"ragdolls" commands (ragdolls_command) test them: "ragdolls stats",
"ragdolls boom|shoot|headshot|backshot|punch|kill [count] [range] [name]"
(a grenade's blast beside, a rifle bullet - at the chest, the head, or from
behind -, a melee blow or a plain kill of the nearest living characters,
those whose tag's name holds name, or other players' with "players", or of
the last body to die, dead, with "body"), "ragdolls ram [count]
[range] [name]" (a Warthog, empty, sent into them), "ragdolls drive" (a
Warthog where the player stands, the player driving it: debug.test_input's
move drives it into those "ragdolls spawn" stood), "ragdolls spawn [count]
[distance] [kind]" (characters of the player's own kind, or of the biped
whose tag's name holds kind, stood in front of it),
"ragdolls cam <distance> <yaw> <pitch>" (the debug camera looking at the
last body to die), "ragdolls shot" (a screenshot).

Taken from Chupathingy (github.com/ChupathingyCE/chupathingyce, by
BirchWoodGod: port/linux/game/ragdolls.c as of 5df89f01d, PR #1679, with
3fd8c93bb, 0534436b5, 0124f2979 (PR #1616), 26833faff, 9a42f9c3f and
71ae60d64), under its licence, GPL-3.0-or-later. In GOAT H1 Jolt runs in
the 64-bit host (physics_jolt_guest.c, port/linux/src/jolt_host.h), and
the ragdolls are on where the host has it (HALO_PORT_RAGDOLLS,
halo_linux_prefix.h: Linux, Windows, macOS; not Android).

SPDX-FileCopyrightText: 2026 BirchWoodGod
SPDX-FileCopyrightText: 2026 The Chupathingy contributors
SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "cseries.h"

#ifdef HALO_PORT_RAGDOLLS

#include "real_math.h"
#include "objects/objects.h"
#include "objects/object_definitions.h"
#include "game/game.h"
#include "game/game_globals.h"
#include "objects/damage.h"
#include "objects/damage_effect_definitions.h"
#include "models/model_definitions.h"
#include "models/model_animation_definitions.h"
#include "units/units.h"
#include "units/bipeds.h"
#include "units/biped_definitions.h"
#include "units/vehicle_definitions.h"
#include "physics/collisions.h"
#include "physics/collision_model_definitions.h"
#include "physics/collision_bsp_definitions.h"
#include "physics/breakable_surfaces.h"
#include "physics/physics.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "structures/structures.h"
#include "structures/structure_bsp_definitions.h"
#include "game/players.h"
#include "tag_files/tag_files.h"
#include "tag_files/tag_groups.h"
#include "cache/cache_files.h"
#include "render/render.h"
#include "render/render_cameras_internal.h"
#include "effects/material_effect_definitions.h"
#include "sound/game_sound.h"
#include "sound/sound_classes.h"
#include "sound/sound_definitions.h"
#include "sound/sound_manager.h"

#include "ragdolls.h"
#include "physics_jolt.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* port/linux/src/port_config.c */
int config_boolean(const char *name);
long config_integer(char const *name);
unsigned long config_changes(void);
int config_server_mode_enabled(void);
void platform_log(const char *format, ...);
/* models.c */
void model_get_node_matrices(struct model const *model, real_matrix4x3 *node_matrices, real_point3d const *origin,
	real_vector3d const *forward, real_vector3d const *up);
/* damage.c */
void damage_kill_object_for_player(long object_index, long player_index);
/* camera_pose.c's: the camera put at a pose, as debug_camera_set puts it
(the tests' "ragdolls cam") */
void camera_pose_set(char const *pose);
/* (the double versions throughout: sin, cos, asin and atan2 are
halo_math.h's, the same on every port) */

/* ---------- constants */

enum
{
	/* bodies whose pose is a ragdoll's, awake or asleep */
	RAGDOLL_SLOTS = 28,
	/* awake at once */
	RAGDOLL_ACTIVE = 18,
	RAGDOLL_MAXIMUM_NODES = MAXIMUM_NODES_PER_MODEL,
	/* a rig's joints of the body, and its bodies */
	RAGDOLL_MAXIMUM_PARTICLES = 24,
	RAGDOLL_MAXIMUM_BODIES = 24,
	RAGDOLL_PENDING = 32,
	RAGDOLL_DAMAGE_NOTES = 32,
	/* (a motion of a tick is kept as two steps' displacement: the blows'
	pushes are worked out on it, and it is the bodies' velocity at the
	start) */
	RAGDOLL_SUBSTEPS = 2,
	/* the fewest joints of the body a rig may have (a sentinel's, an
	infection form's skeleton is no body) */
	RAGDOLL_MINIMUM_PARTICLES = 8,

	/* a body dead in a vehicle's seat waits this many ticks to fall out, or
	for room among the awake (from when its ragdoll is due) */
	RAGDOLL_PENDING_TICKS = 90,
	/* the death animation awaited this many ticks after the death (the
	biped's update picks it the tick after the blow, or the same tick) */
	RAGDOLL_ANIMATION_WAIT_TICKS = 3,
	/* the joints watched for a fall into the level (the upper body's; a body
	thrown, all of them) */
	RAGDOLL_IMPACT_NODES = 24,
	/* a body thrown: this long for the game to play its airborne death (it
	does after three ticks in the air), and at most this long in the air */
	RAGDOLL_LIFT_TICKS = 8,
	RAGDOLL_CARTWHEEL_TICKS = 2,
	RAGDOLL_FLIGHT_TICKS_MOST = 300,
	/* a ragdoll that takes over from a death animation is pulled toward its
	pose this many ticks */
	RAGDOLL_DRIVE_TICKS = 8,
	/* a blow is the death's if it came this many ticks before it */
	RAGDOLL_NOTE_TICKS = 3,
	/* still this long, asleep (after at least the second) */
	RAGDOLL_SLEEP_TICKS = 15,
	RAGDOLL_SLEEP_AGE = 20,
	/* in-place slope chatter with negligible net displacement: asleep cleanly */
	RAGDOLL_SETTLE_TICKS = 18,
	/* awake this long at most */
	RAGDOLL_AWAKE_TICKS = 300,
	/* the game's body still thrown about this long after the death: its
	moves are not the end of a ragdoll asleep */
	RAGDOLL_FLIGHT_TICKS = 150,
	/* ragdolls started a tick at most */
	RAGDOLL_STARTS_PER_TICK = 4,
	/* awake this long at least before put to sleep for another, and still
	this long */
	RAGDOLL_ROOM_TICKS = 30,
	RAGDOLL_ROOM_STILL_TICKS = 3,
	/* kept, not drawn for this many frames: let go first */
	RAGDOLL_UNSEEN_FRAMES = 30,
	/* the level's breakable panes, vehicles and machines' parts in the world */
	RAGDOLL_WORLD_PANES = 256,
	RAGDOLL_WORLD_VEHICLES = 32,
	RAGDOLL_WORLD_MACHINE_PARTS = 256,
	RAGDOLL_WORLD_HULL_POINTS = 256,
	/* unit_damage_part_head (units.c) */
	RAGDOLL_DAMAGE_PART_HEAD = 2,
	/* body impact thud audio throttling & material effect index (bipeds.c) */
	RAGDOLL_IMPACT_SOUND_COOLDOWN = 8,
	RAGDOLL_MATERIAL_EFFECT_JUMP_LAND = 5,
	RAGDOLL_MATERIAL_UNDERWATER = 0x1C,
	/* vehicle types that use the hood ramp (vehicles.c) */
	RAGDOLL_VEHICLE_TYPE_HUMAN_JEEP = 1,
	RAGDOLL_VEHICLE_TYPE_ALIEN_SCOUT = 4,
	/* ticks to taper follow leash toward zero once Halo's dead body rests */
	RAGDOLL_FOLLOW_REST_TICKS = 20,
};

enum
{
	_ragdoll_free = 0,
	_ragdoll_awake,
	_ragdoll_asleep,
};

/* why a ragdoll was let go (the log's words) */
enum
{
	_ragdoll_released_gone,
	_ragdoll_released_alive,
	_ragdoll_released_attached,
	_ragdoll_released_changed,
	_ragdoll_released_setting,
	_ragdoll_released_map,
	_ragdoll_released_not_a_number,
	_ragdoll_released_far,
	_ragdoll_released_replaced,
	_ragdoll_released_body_moved,
	NUMBER_OF_RAGDOLL_RELEASE_REASONS
};

static char const *const ragdoll_release_names[NUMBER_OF_RAGDOLL_RELEASE_REASONS] =
{
	"gone", "alive again", "attached", "its model changed", "the setting off", "the game state replaced",
	"not a number", "too far from its body", "replaced", "its body moved",
};

/* animation graph nodes' joint flags (the limp body's) */
enum
{
	_ragdoll_joint_ball_and_socket_bit = 0,
	_ragdoll_joint_hinge_bit,
	_ragdoll_joint_no_movement_bit,
};

/* the shortest bone a joint of the body stands for (world units: 2.5 cm) */
#define RAGDOLL_MINIMUM_BONE 0.025f
/* the limp body node radius when the graph gives none, and its bounds */
#define RAGDOLL_DEFAULT_RADIUS 0.03f
#define RAGDOLL_MAXIMUM_RADIUS 0.07f
/* moved less than this in a tick (1.5 mm): still */
#define RAGDOLL_STILL 0.0005f
/* max drawn-node step across all model bones (2.4 mm) for stillness */
#define RAGDOLL_STILL_DRAWN 0.0008f
/* in-place slope settling thresholds: a corpse vibrating against sloped BSP
triangles with <1.8 cm net drift over RAGDOLL_SETTLE_TICKS and bounded per-tick
step/spin sleeps cleanly instead of shivering for 10 seconds */
#define RAGDOLL_SETTLE_DRIFT 0.006f
#define RAGDOLL_SETTLE_STEP 0.004f
#define RAGDOLL_SETTLE_ANGLE 0.003f
/* sub-1.7 mm visual deadband applied while settling in place on slopes so
contact-solver chatter does not visibly flicker limbs before sleep engages */
#define RAGDOLL_POSE_DEADBAND 0.00055f
/* a shot's least push on the part it meets (3.5 m/s), world units a tick */
#define RAGDOLL_SHOT_SPEED (3.5f / 3.048f / TICKS_PER_SECOND)
/* a melee blow's least push on the part it meets (6 m/s), world units a
tick (the damage category melee) */
#define RAGDOLL_MELEE_SPEED (6.0f / 3.048f / TICKS_PER_SECOND)
#define RAGDOLL_DAMAGE_CATEGORY_MELEE 6
/* the most a blow pushes a part (8 m/s), and any push (14) */
#define RAGDOLL_MAXIMUM_IMPULSE (8.0f / 3.048f / TICKS_PER_SECOND)
#define RAGDOLL_MELEE_MAXIMUM (14.0f / 3.048f / TICKS_PER_SECOND)
/* a ragdoll follows its body (ragdoll_follow): its root this far across
from the body's root node (world units: ~67 cm) is left be; further, drawn
toward it at three times the distance beyond that a second, at least 0.75 m/s
and at most 3 m/s over the body's own motion, 12 m/s in all, its speed
changed by 0.75 m/s a tick at most */
#define RAGDOLL_FOLLOW_SLACK 0.22f
#define RAGDOLL_FOLLOW_RATE (3.0f / TICKS_PER_SECOND)
#define RAGDOLL_FOLLOW_SLOWEST (0.75f / 3.048f / TICKS_PER_SECOND)
#define RAGDOLL_FOLLOW_CLOSING (3.0f / 3.048f / TICKS_PER_SECOND)
#define RAGDOLL_FOLLOW_FASTEST (12.0f / 3.048f / TICKS_PER_SECOND)
#define RAGDOLL_FOLLOW_STEP (0.75f / 3.048f / TICKS_PER_SECOND)
/* asleep, its body moved this far by the game (world units: 6 cm): woken to
follow it */
#define RAGDOLL_FOLLOW_WAKE 0.02f
/* a body the game moves faster than this (world units a tick: 30 m/s) was
put there, not moved: not followed that tick */
#define RAGDOLL_FOLLOW_JUMP (30.0f / 3.048f / TICKS_PER_SECOND)
/* a vehicle's hit: the ragdoll left to the hull's blow this long (~0.93 s)
before it follows the body the game threw ahead */
#define RAGDOLL_FOLLOW_STRUCK_TICKS 28
/* high-impulse explosion threshold (world units a tick) for early mid-air
ragdoll cartwheeling instead of stiff airborne-dead playback */
#define RAGDOLL_CARTWHEEL_EXPLOSION 0.20f
#define RAGDOLL_CARTWHEEL_LAUNCH 0.22f
/* minimum impact speed change (m/s) for ragdoll impact thud audio */
#define RAGDOLL_IMPACT_SOUND_SPEED 2.5f
/* the death animation: the ragdoll takes over this far through it at the
latest, or when the trunk leans this much further from upright than at the
death (radians: 30 degrees) */
#define RAGDOLL_HANDOFF_FRACTION 0.8f
#define RAGDOLL_HANDOFF_LEAN 0.5236f
/* a blow this hard (4 m/s), world units a tick: no death animation, a
ragdoll at once */
#define RAGDOLL_BIG_BLOW (4.0f / 3.048f / TICKS_PER_SECOND)
/* a blow throws the body into the air when it leaves it rising this fast
(1.5 m/s), world units a tick, or off the ground */
#define RAGDOLL_LIFT (1.5f / 3.048f / TICKS_PER_SECOND)
/* the most a part moves (10 m/s: a hard kill's animation throws a marine
back that fast) or turns (a turn and a half a second, in radians a second)
as the animation had it when the ragdoll takes over */
#define RAGDOLL_ANIMATED_SPEED (10.0f / 3.048f / TICKS_PER_SECOND)
#define RAGDOLL_ANIMATED_SPIN 9.4f
/* the pull toward the animation's pose: the first tick's share of the way
(less each tick after), and how far from the pose a part may be pulled from
(world units: 0.6 m; one further off, stopped by a wall, is left alone) */
#define RAGDOLL_DRIVE_WEIGHT 0.5f
#define RAGDOLL_DRIVE_REACH 0.2f
/* a vehicle's hit: the share of the body's height, from its lowest part,
that the bumper meets (the legs) */
#define RAGDOLL_STRUCK_SHARE 0.4f
/* a vehicle's hull, as the ragdolls meet it, cut back above its bumper (that
share of its height from its lowest point) to a ramp, that many metres back
for each metre up (1.7: 30 degrees; ragdoll_vehicle_ramp) */
#define RAGDOLL_STRUCK_BUMPER 0.35f
#define RAGDOLL_STRUCK_RAMP 1.7f
/* a ragdoll this far from its body's root node is let go (world units:
~200 m; only a body put elsewhere, relaxed so corpses rolling down long ramps
or stairs stay interactive) */
#define RAGDOLL_TETHER 65.0f
/* asleep, its body moved this far by the game with no room among the awake
to follow it: let go (world units: ~12 m) */
#define RAGDOLL_BODY_MOVED 4.0f
/* the drawn sphere: around the parts, this much more */
#define RAGDOLL_SPHERE_MARGIN 0.12f
#define RAGDOLL_SOLID_FLAGS FLAG(_collision_test_structure_bit)
#define RAGDOLL_DEGREES(d) ((d) * 0.017453292f)

/* Jolt works in metres (a world unit is 10 feet) */
#define RAGDOLL_JOLT_METRES 3.048f
/* world units a substep -> metres a second */
#define RAGDOLL_JOLT_SPEED (RAGDOLL_JOLT_METRES * TICKS_PER_SECOND * RAGDOLL_SUBSTEPS)
/* a rig's hulls' points: one body's, and all of them */
#define RAGDOLL_RIG_POINTS 384
#define RAGDOLL_RIG_POOL 1536
#define RAGDOLL_RIG_LEAST_MASS 0.4f

/* ---------- structures */

/* an animation graph's node, its joint's type and range (the limp body's) */
struct ragdoll_graph_node
{
	char name[TAG_STRING_LENGTH + 1];
	short next_sibling_node_index;
	short first_child_node_index;
	short parent_node_index;
	word pad;
	unsigned long flags;
	real_vector3d base_vector;
	real range;
	long pad1;
};

/* a rotation: the images of the three axes */
struct ragdoll_rotation
{
	real_vector3d axes[3];
};

/* a joint of the body while the rig is made, then each body of the rig:
where it is (the tick's, the last tick's: their difference its motion) */
struct ragdoll_particle
{
	real_point3d position;
	real_point3d previous;
	/* (a body's: where it stood at the death) */
	real_point3d start;
	real radius;
	short node_index;
	/* its parent (NONE: the root) */
	short parent;
	/* the turn since the death */
	struct ragdoll_rotation delta;
};

/* a body of a rig, in its node's frame at the death, world units */
struct ragdoll_rig_body
{
	char node_name[32];
	/* a body of the rig, parents first; NONE: the root */
	short parent;
	/* PHYSICS_JOLT_RIG_JOINT_... to the parent */
	short joint;
	/* its shape: the convex hull of these of its rig's points when 4 or
	more, else a box */
	short hull_first, hull_count;
	real half[3], box_centre[3];
	real mass;
	real friction, restitution, linear_damping, angular_damping;
	/* the joint's axes and limits (physics_jolt_rig_body's) */
	real parent_axes[6], axes[6];
	real limits[6];
	/* kg wu^2 / s^2 */
	real joint_friction;
};

struct ragdoll_rig
{
	char source[32];
	short body_count;
	/* species buoyancy factor in water (share of gravity counteracted) */
	real buoyancy;
	struct ragdoll_rig_body bodies[RAGDOLL_MAXIMUM_BODIES];
	/* its bodies' hulls' points, x y z in each body's frame */
	real points[RAGDOLL_RIG_POOL][3];
};

/* authenticated prefix of vehicle_definition (vehicles.c, input_abstraction.c) */
struct ragdoll_vehicle_header
{
	struct unit_definition unit;
	unsigned long flags;
	short vehicle_type;
};

typedef char ragdoll_vehicle_type_offset_check[
	offsetof(struct ragdoll_vehicle_header, vehicle_type) == 0x2F4 ? 1 : -1];

/* matches sound_source in source/sound/game_sound.c (local-only impulse audio) */
struct ragdoll_sound_source
{
	short spatialization_mode;
	short pad_2;
	real scale;
	real gain;
	struct sound_location location;
	real obstruction;
	real occlusion;
};

typedef char ragdoll_sound_source_size_check[
	sizeof(struct ragdoll_sound_source) == 0x40 ? 1 : -1];

struct ragdoll
{
	long object_index;
	/* (ragdolls_reset's count when it started: one of an older game state
	is no ragdoll) */
	unsigned long generation;
	short state;
	short node_count, particle_count;
	short still_ticks;
	/* ticks all bodies stayed within RAGDOLL_SETTLE_DRIFT of settle_anchor */
	short settle_ticks;
	boolean settle_anchored;
	real_point3d settle_anchor[RAGDOLL_MAXIMUM_PARTICLES];
	/* previous tick's normalized body quaternions (x y z w) for angular-jitter checks */
	float prev_turn[RAGDOLL_MAXIMUM_BODIES][4];
	long age;
	long awake_ticks;
	/* the order it started in, and was last woken in */
	unsigned long started;
	unsigned long woken;
	/* (the joints of the body while the rig is made; then the rig's
	bodies, in its order) */
	struct ragdoll_particle particles[RAGDOLL_MAXIMUM_PARTICLES];
	/* each joint's limit (ragdoll_joint_cone), radians */
	real cones[RAGDOLL_MAXIMUM_PARTICLES];
	/* nodes, parents before children */
	short node_order[RAGDOLL_MAXIMUM_NODES];
	short node_parent[RAGDOLL_MAXIMUM_NODES];
	signed char node_particle[RAGDOLL_MAXIMUM_NODES];
	/* a body's node: its matrix at the death; any other: its matrix in its
	parent's */
	real_matrix4x3 local[RAGDOLL_MAXIMUM_NODES];
	/* the pose drawn */
	real_matrix4x3 pose[RAGDOLL_MAXIMUM_NODES];
	real_point3d center;
	real radius;
	/* where its body was the last tick it was awake (or, the first five
	seconds, the last tick: the game's body thrown further than its own) */
	real_point3d body;
	/* the tick it started on (ragdoll_ticks) */
	unsigned long started_tick;
	/* started by a vehicle's hit (debug.ragdolls 2: its first three seconds traced) */
	boolean struck;
	/* the cluster its middle is in (NONE: none): the render finds it there */
	short drawn_cluster;
	/* the frame it was last drawn in (ragdoll_frames) */
	unsigned long drawn_frame;
	/* its Jolt ragdoll, of the world of this generation (NONE: none) */
	int jolt;
	unsigned int jolt_generation;
	/* each body's turn at the death (x y z w) */
	float rig_turn[RAGDOLL_MAXIMUM_BODIES][4];
	/* how many of its joints' limits the dying pose was past */
	short widened;
	/* each body's spin at the start (radians a second, x y z) */
	float spin[RAGDOLL_MAXIMUM_BODIES][3];
	/* the ticks left of the pull toward the death animation's pose */
	short drive_ticks;
	/* its body's root node and its velocity (world units a tick) where the
	game had them the last tick (ragdoll_follow), and whether a blow struck
	the body since */
	real_point3d game_root;
	real_vector3d game_velocity;
	boolean blow;
	/* ticks Halo's own dead body has been at rest (tapers follow leash) */
	short rest_ticks;
	/* impact thud audio throttle and previous pelvis velocity (wu/tick) */
	short impact_sound_cooldown;
	real_vector3d root_velocity;
	/* last tick kicked by Halo's damage system (deduplicates AoE/melee),
	same-tick multi-pellet attenuation for render-only ray hits, and a sliding
	blast impulse budget (m/s) so rapid stacked detonations (e.g. Needler
	supercombine + stuck needles) never compound into unphysical launches */
	unsigned long last_damage_hit_tick;
	unsigned long last_ray_tick;
	short ray_hits_this_tick;
	unsigned long last_blast_tick;
	real recent_blast_ms;
};

/* why a ragdoll takes over from the body (the log's words) */
enum
{
	_ragdoll_handoff_explosion,
	_ragdoll_handoff_melee,
	_ragdoll_handoff_vehicle,
	_ragdoll_handoff_blow,
	_ragdoll_handoff_headshot,
	_ragdoll_handoff_airborne,
	_ragdoll_handoff_seat,
	_ragdoll_handoff_no_animation,
	_ragdoll_handoff_no_airborne_animation,
	_ragdoll_handoff_animation_over,
	_ragdoll_handoff_key_frame,
	_ragdoll_handoff_fallen,
	_ragdoll_handoff_impact,
	_ragdoll_handoff_landed,
	_ragdoll_handoff_time,
	NUMBER_OF_RAGDOLL_HANDOFFS
};

static char const *const ragdoll_handoff_names[NUMBER_OF_RAGDOLL_HANDOFFS] =
{
	"an explosion", "a melee blow", "a vehicle's hit", "a big blow", "a headshot", "dying in the air", "in a seat",
	"no death animation", "thrown, with no airborne death", "the death animation over",
	"the animation's key frame", "falling", "about to meet the level", "landed",
	"partway through the animation",
};

/* the hand-offs that follow the death animation: pulled toward its pose
after (ragdoll_drive) */
#define RAGDOLL_HANDOFF_ANIMATED(handoff) ((handoff) >= _ragdoll_handoff_key_frame)

/* a body that died: its death animation playing until its ragdoll is due */
struct ragdoll_pending
{
	long object_index;
	/* the tick it died on, and the tick its ragdoll became due (its wait for
	room counts from then) */
	unsigned long tick;
	unsigned long due_tick;
	/* why its ragdoll is due (_ragdoll_handoff_...); NONE: not yet */
	short handoff;
	/* the joints of its upper body (NONE: not found yet) */
	short impact_count;
	short impact_nodes[RAGDOLL_IMPACT_NODES];
	/* its pose the tick before, while it played its death animation (the
	ragdoll starts from it), and that animation */
	boolean have_previous;
	short previous_animation;
	short node_count;
	/* thrown into the air (or dead in it): flying on the game's path, its
	airborne death playing, since flight_tick; flew: the game played its
	airborne death; cartwheel: big blast handed off after a couple of ticks
	to tumble dynamically; blow: why it was thrown (_ragdoll_handoff_...) */
	boolean flying, flew, cartwheel;
	short blow;
	unsigned long flight_tick;
	/* how its root node moved the last tick kept (world units a tick) */
	real_vector3d motion;
	/* its head's node (NONE: none), and how far its trunk leaned from
	upright at the death (radians) */
	short head_node;
	real lean;
	real_matrix4x3 previous[RAGDOLL_MAXIMUM_NODES];
};

struct ragdoll_damage_note
{
	long object_index;
	unsigned long tick;
	boolean explosion;
	/* a melee blow (a punch, a rifle butt, a sword): the whole body thrown */
	boolean melee;
	/* a vehicle's hit (the game globals' vehicle collision damage) */
	boolean vehicle;
	/* exact hit location from damage.c (NONE when unavailable) */
	short body_part;
	short node_index;
	boolean headshot;
	short hit_count;
	real_point3d origin;
	real_vector3d direction;
	/* world units a tick */
	real speed;
};

/* (the level's mesh being made: a growing list) */
struct ragdoll_mesh
{
	float *vertices;
	int *triangles;
	long vertex_count, vertex_most, triangle_count, triangle_most;
	/* (only counted: the arrays are sized by a count first) */
	boolean counting;
};

/* the game globals' falling damage block (a copy, as objects/damage.c,
units/bipeds.c and physics/physics.c each keep one): what a vehicle's hit
on a biped does (physics_compute_biped_vehicle_collision) */
struct ragdoll_falling_damage
{
	long unused0[2];
	real falling_distance_lower_bound;
	real falling_distance_upper_bound;
	struct tag_reference falling_damage;
	long terminal_velocity_unused[2];
	real maximum_distance;
	struct tag_reference maximum_distance_damage;
	struct tag_reference vehicle_hit_environment_damage_effect;
	struct tag_reference vehicle_killed_unit_damage_effect;
	struct tag_reference vehicle_collision_damage;
	struct tag_reference flaming_death_damage;
	long unused7c[4];
	real runtime_maximum_falling_velocity;
	real runtime_minimum_damage_velocity;
	real runtime_maximum_damage_velocity;
};

/* ---------- globals */

static struct ragdoll ragdolls[RAGDOLL_SLOTS];
static struct ragdoll_rig ragdoll_rigs[RAGDOLL_SLOTS];
static short ragdoll_kept_count;
static short ragdoll_bsp_defer_structure = NONE;
static short ragdoll_bsp_defer_ticks;
static void ragdoll_sleep(struct ragdoll *ragdoll, char const *why);
/* by an object's absolute index, its ragdoll's slot plus one (0: none) */
static unsigned char ragdoll_slot_by_object[MAXIMUM_OBJECTS_PER_MAP];
static struct ragdoll_pending ragdoll_pending[RAGDOLL_PENDING];
static short ragdoll_pending_count;
static struct ragdoll_damage_note ragdoll_notes[RAGDOLL_DAMAGE_NOTES];
static short ragdoll_next_note;
/* the ragdolls' own count of game ticks, of frames drawn, of ragdolls
started, and of the game states the bodies were of (ragdolls_reset) */
static unsigned long ragdoll_ticks;
static unsigned long ragdoll_frames;
static unsigned long ragdoll_sequence;
static unsigned long ragdoll_generation = 1;
/* (the rig building's) the model's default pose */
static real_matrix4x3 ragdoll_bind[RAGDOLL_MAXIMUM_NODES];
/* (the rig building's) the pose a rig is made from when not the body's own
now: the tick before's, of a ragdoll that takes over from a death animation */
static real_matrix4x3 const *ragdoll_start_pose;
/* (the tests' camera) the last body to die, or the tests' last target */
static long ragdoll_last_death = NONE;

/* the Jolt world: the level of this map and structure, its panes, vehicles
and machines' parts */
static struct
{
	boolean built;
	unsigned long generation;
	short structure;
	int level_body;
	long level_triangles, level_scenery;
	int panes[RAGDOLL_WORLD_PANES];
	short pane_count;
	struct
	{
		long object_index;
		int body;
		boolean seen;
		/* the tick its hull was last put or moved where the game had the
		vehicle (a move from there the next tick is its real motion) */
		unsigned long at_tick;
	} vehicles[RAGDOLL_WORLD_VEHICLES];
	struct
	{
		long object_index;
		short node;
		int body;
		boolean seen;
		unsigned long at_tick;
	} machine_parts[RAGDOLL_WORLD_MACHINE_PARTS];
	short machine_part_count;
} ragdoll_world;

/* (the world that could not be made: its game state and structure) */
static struct
{
	unsigned long generation;
	short structure;
} ragdoll_world_failed;

/* (a frame drawn: the bodies whose spheres are the ragdolls', and theirs) */
static struct
{
	short count;
	long objects[RAGDOLL_SLOTS];
	real_point3d centers[RAGDOLL_SLOTS];
	real radii[RAGDOLL_SLOTS];
} ragdoll_swapped;

static struct
{
	unsigned long started, rejected, slept, woken, released[NUMBER_OF_RAGDOLL_RELEASE_REASONS];
	unsigned long handoffs[NUMBER_OF_RAGDOLL_HANDOFFS];
	unsigned long steps;
	short most_awake, most_kept;
	/* the ticks with one awake, the time on them (the step and the rest),
	the most a tick; the starts' time */
	unsigned long busy_ticks;
	double busy_ms, most_ms, start_ms;
	/* the death animations watched (a body a tick) and the time on them */
	unsigned long watched;
	double watch_ms;
	/* (the log's window) */
	unsigned long window_ticks;
	double window_ms, window_most_ms;
} ragdoll_stats;

/* ---------- the settings */

/* (Jolt out of memory: ragdolls_out_of_memory) no ragdolls until the setting
is turned off and on again */
static boolean ragdolls_stopped;

static boolean ragdolls_enabled(
	void)
{
	static unsigned long read_at = (unsigned long)-1;
	static boolean enabled;

	if (read_at != config_changes())
	{
		read_at = config_changes();
		/* (never on a dedicated server, which draws nothing: halo --server,
		the same build) */
		enabled = config_boolean("display.ragdolls") != 0 && !config_server_mode_enabled();
		if (!enabled)
			ragdolls_stopped = FALSE;
	}
	return enabled && !ragdolls_stopped;
}

/* (debug.ragdolls: the log, the tests) */
static int ragdolls_debug(
	void)
{
	static unsigned long read_at = (unsigned long)-1;
	static int level;

	if (read_at != config_changes())
	{
		read_at = config_changes();
		level = (int)config_integer("debug.ragdolls");
	}
	return level;
}

static char const *ragdoll_object_name(
	long object_index)
{
	struct object_datum *object = object_try_and_get(object_index);

	return object ? tag_name_strip_path(tag_get_name(object->definition_index)) : "none";
}

/* the host's clock, microseconds (physics_jolt.cpp; it wraps, so only
differences are taken), and milliseconds since then */
static unsigned int ragdoll_now(
	void)
{
	return physics_jolt_clock_us();
}

static double ragdoll_ms_since(
	unsigned int then)
{
	return (double)(unsigned int)(physics_jolt_clock_us() - then) / 1000.0;
}

/* a dedicated server's game (HALO_DEDICATED): nothing is drawn */
static boolean ragdolls_dedicated(
	void)
{
	static int dedicated = -1;

	if (dedicated < 0)
	{
		char const *playlist = getenv("HALO_DEDICATED");

		dedicated = playlist && playlist[0] ? 1 : 0;
	}
	return dedicated != 0;
}

/* ---------- vectors */

static real ragdoll_dot(real_vector3d const *a, real_vector3d const *b)
{
	return a->i * b->i + a->j * b->j + a->k * b->k;
}

static void ragdoll_cross(real_vector3d const *a, real_vector3d const *b, real_vector3d *result)
{
	real_vector3d c;

	c.i = a->j * b->k - a->k * b->j;
	c.j = a->k * b->i - a->i * b->k;
	c.k = a->i * b->j - a->j * b->i;
	*result = c;
}

static void ragdoll_between(real_point3d const *from, real_point3d const *to, real_vector3d *result)
{
	result->i = to->x - from->x;
	result->j = to->y - from->y;
	result->k = to->z - from->z;
}

static real ragdoll_length(real_vector3d const *v)
{
	return (real)sqrt(ragdoll_dot(v, v));
}

static real ragdoll_distance(real_point3d const *a, real_point3d const *b)
{
	real_vector3d v;

	ragdoll_between(a, b, &v);
	return ragdoll_length(&v);
}

static real ragdoll_normalize(real_vector3d *v)
{
	real length = ragdoll_length(v);

	if (length > 1e-12f)
	{
		v->i /= length;
		v->j /= length;
		v->k /= length;
	}
	return length;
}

static void ragdoll_move(real_point3d *point, real_vector3d const *v, real scale)
{
	point->x += v->i * scale;
	point->y += v->j * scale;
	point->z += v->k * scale;
}

/* (neither infinite nor not a number: x - x is 0 only then) */
static boolean ragdoll_finite(real_point3d const *p)
{
	volatile real x = p->x, y = p->y, z = p->z;

	return x - x == 0.f && y - y == 0.f && z - z == 0.f;
}

/* ---------- rotations */

static void ragdoll_rotation_identity(
	struct ragdoll_rotation *r)
{
	memset(r, 0, sizeof(*r));
	r->axes[0].i = r->axes[1].j = r->axes[2].k = 1.f;
}

static void ragdoll_rotate(struct ragdoll_rotation const *r, real_vector3d const *v, real_vector3d *result)
{
	real_vector3d c;

	c.i = r->axes[0].i * v->i + r->axes[1].i * v->j + r->axes[2].i * v->k;
	c.j = r->axes[0].j * v->i + r->axes[1].j * v->j + r->axes[2].j * v->k;
	c.k = r->axes[0].k * v->i + r->axes[1].k * v->j + r->axes[2].k * v->k;
	*result = c;
}

/* (w, x, y, z) */
static void ragdoll_rotation_from_quaternion(
	real const q[4],
	struct ragdoll_rotation *r)
{
	real w = q[0], x = q[1], y = q[2], z = q[3];

	r->axes[0].i = 1.f - 2.f * (y * y + z * z);
	r->axes[0].j = 2.f * (x * y + w * z);
	r->axes[0].k = 2.f * (x * z - w * y);
	r->axes[1].i = 2.f * (x * y - w * z);
	r->axes[1].j = 1.f - 2.f * (x * x + z * z);
	r->axes[1].k = 2.f * (y * z + w * x);
	r->axes[2].i = 2.f * (x * z + w * y);
	r->axes[2].j = 2.f * (y * z - w * x);
	r->axes[2].k = 1.f - 2.f * (x * x + y * y);
}

/* a frame's (forward, left = up x forward, up) quaternion, x y z w */
static void ragdoll_jolt_quaternion(real_vector3d const *forward, real_vector3d const *up, float q[4])
{
	real_vector3d axes[3];
	real m00, m11, m22, trace;

	axes[0] = *forward;
	ragdoll_cross(up, forward, &axes[1]);
	axes[2] = *up;
	m00 = axes[0].i;
	m11 = axes[1].j;
	m22 = axes[2].k;
	trace = m00 + m11 + m22;
	/* (m[r][c]: column c the image of axis c) */
#define M(r, c) (axes[c].n[r])
	if (trace > 0.f)
	{
		real s = (real)sqrt(MAX(0.f, trace + 1.f)) * 2.f;

		if (s > 1e-6f)
		{
			q[3] = 0.25f * s;
			q[0] = (M(2, 1) - M(1, 2)) / s;
			q[1] = (M(0, 2) - M(2, 0)) / s;
			q[2] = (M(1, 0) - M(0, 1)) / s;
		}
		else
			q[0] = q[1] = q[2] = 0.f, q[3] = 1.f;
	}
	else if (m00 > m11 && m00 > m22)
	{
		real s = (real)sqrt(MAX(0.f, 1.f + m00 - m11 - m22)) * 2.f;

		if (s > 1e-6f)
		{
			q[3] = (M(2, 1) - M(1, 2)) / s;
			q[0] = 0.25f * s;
			q[1] = (M(0, 1) + M(1, 0)) / s;
			q[2] = (M(0, 2) + M(2, 0)) / s;
		}
		else
			q[0] = q[1] = q[2] = 0.f, q[3] = 1.f;
	}
	else if (m11 > m22)
	{
		real s = (real)sqrt(MAX(0.f, 1.f + m11 - m00 - m22)) * 2.f;

		if (s > 1e-6f)
		{
			q[3] = (M(0, 2) - M(2, 0)) / s;
			q[0] = (M(0, 1) + M(1, 0)) / s;
			q[1] = 0.25f * s;
			q[2] = (M(1, 2) + M(2, 1)) / s;
		}
		else
			q[0] = q[1] = q[2] = 0.f, q[3] = 1.f;
	}
	else
	{
		real s = (real)sqrt(MAX(0.f, 1.f + m22 - m00 - m11)) * 2.f;

		if (s > 1e-6f)
		{
			q[3] = (M(1, 0) - M(0, 1)) / s;
			q[0] = (M(0, 2) + M(2, 0)) / s;
			q[1] = (M(1, 2) + M(2, 1)) / s;
			q[2] = 0.25f * s;
		}
		else
			q[0] = q[1] = q[2] = 0.f, q[3] = 1.f;
	}
#undef M
	{
		real qlen = (real)sqrt((double)q[0] * q[0] + (double)q[1] * q[1] + (double)q[2] * q[2] + (double)q[3] * q[3]);

		if (qlen > 1e-6f)
		{
			q[0] /= (float)qlen;
			q[1] /= (float)qlen;
			q[2] /= (float)qlen;
			q[3] /= (float)qlen;
		}
		else
			q[0] = q[1] = q[2] = 0.f, q[3] = 1.f;
	}
}

static void ragdoll_jolt_metres(real_point3d const *p, float out[3])
{
	out[0] = p->x * RAGDOLL_JOLT_METRES;
	out[1] = p->y * RAGDOLL_JOLT_METRES;
	out[2] = p->z * RAGDOLL_JOLT_METRES;
}

/* ---------- the joints of the body */

/* whether a node's name has part in it, whatever its case (the game's
characters name theirs "bip01 l thigh", "Bip01 Pelvis") */
static boolean ragdoll_name_has(
	char const *name,
	char const *part)
{
	char lower[TAG_STRING_LENGTH + 1];
	short index;

	for (index = 0; index < TAG_STRING_LENGTH && name[index]; index++)
		lower[index] = (char)(name[index] >= 'A' && name[index] <= 'Z' ? name[index] - 'A' + 'a' : name[index]);
	lower[index] = 0;
	return strstr(lower, part) != NULL;
}

/* a node no joint of the body stands for: carried by its parent */
static boolean ragdoll_node_excluded(
	char const *name)
{
	static char const *const parts[] =
	{
		"finger", "thumb", "gun", "frame", "eye", "jaw", "mouth", "lid", "brow", "tongue", "toe", "nub",
		"dummy", "ponytail", "antenna", "mandible",
	};
	short index;

	for (index = 0; index < (short)NUMBEROF(parts); index++)
	{
		if (ragdoll_name_has(name, parts[index]))
			return TRUE;
	}
	return FALSE;
}

/* two names the same, whatever their case, to the first size characters */
static boolean ragdoll_same_name(
	char const *a,
	char const *b,
	short size)
{
	short index;

	for (index = 0; index < size; index++)
	{
		char x = (char)(a[index] >= 'A' && a[index] <= 'Z' ? a[index] - 'A' + 'a' : a[index]);
		char y = (char)(b[index] >= 'A' && b[index] <= 'Z' ? b[index] - 'A' + 'a' : b[index]);

		if (x != y)
			return FALSE;
		if (!x)
			break;
	}
	return TRUE;
}

/* a joint of the body by its name, wherever it is */
static boolean ragdoll_node_major(
	char const *name)
{
	static char const *const parts[] =
	{
		"pelvis", "spine", "neck", "head", "clavicle", "upperarm", "forearm", "hand", "thigh", "calf", "horselink",
		"foot",
	};
	short index;

	for (index = 0; index < (short)NUMBEROF(parts); index++)
	{
		if (ragdoll_name_has(name, parts[index]))
			return TRUE;
	}
	return FALSE;
}

/* how far the bone below a joint may turn (a hinge's bend; a joint the
graph holds still, a little; the rest the graph's range or the body's) */
static real ragdoll_joint_cone(
	char const *name,
	struct ragdoll_graph_node const *graph_node)
{
	real cone;

	/* (the hinges: the knee, an Elite's lower leg and the elbow, jojoxdk's) */
	if (ragdoll_name_has(name, "calf") || ragdoll_name_has(name, "horselink"))
		return RAGDOLL_DEGREES(150.f);
	if (ragdoll_name_has(name, "forearm"))
		return RAGDOLL_DEGREES(145.f);
	if (graph_node && TEST_FLAG(graph_node->flags, _ragdoll_joint_no_movement_bit))
		return RAGDOLL_DEGREES(6.f);
	if (ragdoll_name_has(name, "thigh"))
		cone = RAGDOLL_DEGREES(45.f);
	else if (ragdoll_name_has(name, "upperarm"))
		cone = RAGDOLL_DEGREES(90.f);
	else if (ragdoll_name_has(name, "clavicle"))
		cone = RAGDOLL_DEGREES(15.f);
	else if (ragdoll_name_has(name, "spine") || ragdoll_name_has(name, "pelvis"))
		cone = RAGDOLL_DEGREES(12.f);
	else if (ragdoll_name_has(name, "neck") || ragdoll_name_has(name, "head"))
		cone = RAGDOLL_DEGREES(35.f);
	else if (ragdoll_name_has(name, "hand"))
		cone = RAGDOLL_DEGREES(50.f);
	else if (ragdoll_name_has(name, "foot"))
		cone = RAGDOLL_DEGREES(35.f);
	else if (graph_node && graph_node->range > 0.f && graph_node->range < 6.3f)
		cone = 0.5f * graph_node->range;
	else
		cone = RAGDOLL_DEGREES(30.f);
	return PIN(cone, RAGDOLL_DEGREES(6.f), RAGDOLL_DEGREES(90.f));
}

static struct ragdoll_graph_node const *ragdoll_graph_node_get(
	struct animation_graph const *graph,
	short node_index)
{
	if (!graph || !VALID_INDEX(node_index, graph->nodes.count))
		return NULL;
	return TAG_BLOCK_GET_ELEMENT(&graph->nodes, node_index, struct ragdoll_graph_node);
}

/* a dead body's joints of the body, from its model's nodes and its pose now
(FALSE: no body a ragdoll can be made of): the nodes in order, a joint at
each node that is not a finger, a gun, an eye or the like and lies at least
2.5 cm from the joint above it (or is a joint by its name) */
static boolean ragdoll_build(
	struct ragdoll *ragdoll,
	long object_index,
	struct object_datum *object)
{
	struct object_definition *definition = object_definition_get(object->definition_index);
	struct model const *model;
	struct animation_graph const *graph = NULL;
	real_matrix4x3 const *live;
	short node_count;
	short depth[RAGDOLL_MAXIMUM_NODES];
	short particle_of_ancestor[RAGDOLL_MAXIMUM_NODES];
	real limp_radius = RAGDOLL_DEFAULT_RADIUS;
	short index, count, level;

	if (!definition || definition->object.model.index == NONE)
		return FALSE;
	if (object->object.type != _object_type_biped ||
		!TEST_FLAG(biped_definition_get(object->definition_index)->biped.flags, _biped_uses_limp_body_physics_bit))
	{
		return FALSE;
	}
	model = model_definition_get(definition->object.model.index);
	node_count = (short)(object->object.node_matrices.size / (short)sizeof(real_matrix4x3));
	if (!model || node_count < RAGDOLL_MINIMUM_PARTICLES || node_count > RAGDOLL_MAXIMUM_NODES ||
		model->nodes.count < node_count)
	{
		return FALSE;
	}
	if (definition->object.animation_graph.index != NONE)
	{
		graph = animation_graph_definition_get(definition->object.animation_graph.index);
		if (graph && graph->nodes.count < node_count)
			graph = NULL;
		if (graph && graph->limp_body_node_collision_radius > 0.f &&
			graph->limp_body_node_collision_radius <= RAGDOLL_MAXIMUM_RADIUS)
		{
			limp_radius = graph->limp_body_node_collision_radius;
		}
	}
	live = ragdoll_start_pose ? ragdoll_start_pose :
		(real_matrix4x3 const *)object_header_block_get(object_index, &object->object.node_matrices);
	model_get_node_matrices(model, ragdoll_bind, NULL, NULL, NULL);

	memset(ragdoll, 0, sizeof(*ragdoll));
	ragdoll->object_index = object_index;
	ragdoll->node_count = node_count;
	ragdoll->jolt = NONE;

	/* (the nodes by depth: parents before children) */
	for (index = 0; index < node_count; index++)
	{
		struct model_node const *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, index, struct model_node);
		short parent = node->parent_node_index;
		short guard = 0;
		short at = index;

		ragdoll->node_parent[index] = VALID_INDEX(parent, node_count) && parent != index ? parent : NONE;
		if (index == 0)
			ragdoll->node_parent[index] = NONE;
		depth[index] = 0;
		while (at != 0 && guard++ < RAGDOLL_MAXIMUM_NODES)
		{
			short up = TAG_BLOCK_GET_ELEMENT(&model->nodes, at, struct model_node)->parent_node_index;

			if (!VALID_INDEX(up, node_count) || up == at)
				break;
			at = up;
			depth[index]++;
		}
		if (index != 0 && ragdoll->node_parent[index] == NONE)
			return FALSE;
	}
	count = 0;
	for (level = 0; level < RAGDOLL_MAXIMUM_NODES && count < node_count; level++)
	{
		for (index = 0; index < node_count; index++)
		{
			if (depth[index] == level)
				ragdoll->node_order[count++] = index;
		}
	}
	if (count != node_count)
		return FALSE;
	/* (a map's nodes whose parents run in a ring: no body) */
	for (count = 0; count < node_count; count++)
	{
		short parent = ragdoll->node_parent[ragdoll->node_order[count]];

		if (parent != NONE && depth[parent] != depth[ragdoll->node_order[count]] - 1)
			return FALSE;
	}

	for (count = 0; count < node_count; count++)
	{
		short node_index = ragdoll->node_order[count];
		struct model_node const *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct model_node);
		short parent = ragdoll->node_parent[node_index];
		short ancestor = parent == NONE ? NONE : (ragdoll->node_particle[parent] >= 0 ?
			ragdoll->node_particle[parent] : particle_of_ancestor[parent]);
		boolean wanted;

		particle_of_ancestor[node_index] = ancestor;
		ragdoll->node_particle[node_index] = -1;
		if (!ragdoll_finite(&live[node_index].position))
			return FALSE;
		if (parent == NONE)
			wanted = TRUE;
		else
		{
			/* (a joint of the body by its name - a grunt's hip is where its
			pelvis is -, any other node far enough from the one above) */
			wanted = ancestor != NONE && !ragdoll_node_excluded(node->name) &&
				(ragdoll_node_major(node->name) || ragdoll_distance(&live[node_index].position,
					&ragdoll->particles[ancestor].position) >= RAGDOLL_MINIMUM_BONE);
		}
		if (wanted && ragdoll->particle_count < RAGDOLL_MAXIMUM_PARTICLES)
		{
			short p = ragdoll->particle_count++;
			struct ragdoll_particle *particle = &ragdoll->particles[p];

			particle->node_index = node_index;
			particle->parent = ancestor;
			particle->position = live[node_index].position;
			particle->radius = ragdoll_name_has(node->name, "head") ? limp_radius * 1.5f : limp_radius;
			ragdoll->node_particle[node_index] = (signed char)p;
			ragdoll->cones[p] = ragdoll_joint_cone(node->name, ragdoll_graph_node_get(graph, node_index));
		}
	}
	return ragdoll->particle_count >= RAGDOLL_MINIMUM_PARTICLES;
}

/* ---------- the rig: a body a joint of the body */

enum
{
	_ragdoll_class_other = 0,
	_ragdoll_class_spine,
	_ragdoll_class_head,
	_ragdoll_class_shoulder,
	_ragdoll_class_hip,
	_ragdoll_class_wrist,
	_ragdoll_class_ankle,
	_ragdoll_class_elbow,
	_ragdoll_class_knee,
	NUMBER_OF_RAGDOLL_CLASSES
};

/* each class's limits, degrees: toward its front (forward; a foot's toes up),
back, out (a leg away from the other, an arm up, the spine and head aside),
in, its twist either way; its share of the body's mass (0: the trunk's,
ragdoll_trunk_share) */
static struct
{
	real front, back, out, in, twist;
	real mass;
} const ragdoll_limits[NUMBER_OF_RAGDOLL_CLASSES] =
{
	{ 30.f, 30.f, 30.f, 30.f, 20.f, 0.f },		/* other: its graph's cone */
	{ 25.f, 15.f, 15.f, 15.f, 15.f, 0.f },		/* spine (the pelvis 14.2, the abdomen 13.9, the chest 21.6) */
	{ 45.f, 35.f, 30.f, 30.f, 50.f, 0.081f },	/* head (with the neck) */
	{ 100.f, 40.f, 70.f, 85.f, 60.f, 0.028f },	/* shoulder (out, in: above and below level, set at the death) */
	{ 100.f, 20.f, 45.f, 15.f, 30.f, 0.100f },	/* hip */
	{ 60.f, 60.f, 25.f, 25.f, 20.f, 0.006f },	/* wrist */
	{ 25.f, 45.f, 30.f, 30.f, 30.f, 0.0145f },	/* ankle */
	{ 0.f, 0.f, 0.f, 0.f, 0.f, 0.016f },		/* elbow: a hinge */
	{ 0.f, 0.f, 0.f, 0.f, 0.f, 0.0465f },		/* knee: a hinge */
};

static short ragdoll_class(
	char const *name)
{
	if (ragdoll_name_has(name, "forearm"))
		return _ragdoll_class_elbow;
	if (ragdoll_name_has(name, "calf") || ragdoll_name_has(name, "horselink"))
		return _ragdoll_class_knee;
	if (ragdoll_name_has(name, "upperarm"))
		return _ragdoll_class_shoulder;
	if (ragdoll_name_has(name, "thigh"))
		return _ragdoll_class_hip;
	if (ragdoll_name_has(name, "hand"))
		return _ragdoll_class_wrist;
	if (ragdoll_name_has(name, "foot"))
		return _ragdoll_class_ankle;
	if (ragdoll_name_has(name, "head"))
		return _ragdoll_class_head;
	if (ragdoll_name_has(name, "spine") || ragdoll_name_has(name, "pelvis"))
		return _ragdoll_class_spine;
	return _ragdoll_class_other;
}

/* the trunk's share of a body (Winter): the pelvis, the abdomen, the chest */
static real ragdoll_trunk_share(
	char const *name,
	boolean chest)
{
	if (ragdoll_name_has(name, "pelvis"))
		return 0.142f;
	return chest ? 0.216f : 0.139f;
}

/* v in a node's frame (its rotation only), and back */
static void ragdoll_to_local(real_matrix4x3 const *frame, real_vector3d const *v, real_vector3d *result)
{
	real_vector3d out;

	out.i = ragdoll_dot(v, &frame->forward);
	out.j = ragdoll_dot(v, &frame->left);
	out.k = ragdoll_dot(v, &frame->up);
	*result = out;
}

static void ragdoll_to_world(real_matrix4x3 const *frame, real_vector3d const *v, real_vector3d *result)
{
	real_vector3d out;

	out.i = frame->forward.i * v->i + frame->left.i * v->j + frame->up.i * v->k;
	out.j = frame->forward.j * v->i + frame->left.j * v->j + frame->up.j * v->k;
	out.k = frame->forward.k * v->i + frame->left.k * v->j + frame->up.k * v->k;
	*result = out;
}

/* a rotation's quaternion (w x y z) from its columns */
static void ragdoll_columns_quaternion(real_vector3d const *x, real_vector3d const *y, real_vector3d const *z, real q[4])
{
	real trace = x->i + y->j + z->k, s;

	if (trace > 0.f)
	{
		s = 0.5f / (real)sqrt(trace + 1.f);
		q[0] = 0.25f / s;
		q[1] = (y->k - z->j) * s;
		q[2] = (z->i - x->k) * s;
		q[3] = (x->j - y->i) * s;
	}
	else if (x->i > y->j && x->i > z->k)
	{
		s = 2.f * (real)sqrt(1.f + x->i - y->j - z->k);
		q[0] = (y->k - z->j) / s;
		q[1] = 0.25f * s;
		q[2] = (y->i + x->j) / s;
		q[3] = (z->i + x->k) / s;
	}
	else if (y->j > z->k)
	{
		s = 2.f * (real)sqrt(1.f + y->j - x->i - z->k);
		q[0] = (z->i - x->k) / s;
		q[1] = (y->i + x->j) / s;
		q[2] = 0.25f * s;
		q[3] = (z->j + y->k) / s;
	}
	else
	{
		s = 2.f * (real)sqrt(1.f + z->k - x->i - y->j);
		q[0] = (x->j - y->i) / s;
		q[1] = (z->i + x->k) / s;
		q[2] = (z->j + y->k) / s;
		q[3] = 0.25f * s;
	}
}

/* a joint's angles as Jolt's swing and twist constraint takes them (its
pyramid's: Quat::GetSwingTwist, SwingTwistConstraintPart::ClampSwingTwist):
the twist about x, the swings about y and z, of frame b seen from frame a
(each its three axes in the world) */
static void ragdoll_joint_angles(real_vector3d const a[3], real_vector3d const b[3], real angles[3])
{
	real_vector3d x, y, z;
	real q[4], s, twist[2], swing[4];

	/* (b's axes in a's frame: the rotation a^-1 b) */
	x.i = ragdoll_dot(&b[0], &a[0]), x.j = ragdoll_dot(&b[0], &a[1]), x.k = ragdoll_dot(&b[0], &a[2]);
	y.i = ragdoll_dot(&b[1], &a[0]), y.j = ragdoll_dot(&b[1], &a[1]), y.k = ragdoll_dot(&b[1], &a[2]);
	z.i = ragdoll_dot(&b[2], &a[0]), z.j = ragdoll_dot(&b[2], &a[1]), z.k = ragdoll_dot(&b[2], &a[2]);
	ragdoll_columns_quaternion(&x, &y, &z, q);
	s = (real)sqrt(q[0] * q[0] + q[1] * q[1]);
	if (s > 1e-6f)
	{
		twist[0] = q[0] / s, twist[1] = q[1] / s;
		swing[0] = s;
		swing[1] = 0.f;
		swing[2] = (q[0] * q[2] - q[1] * q[3]) / s;
		swing[3] = (q[0] * q[3] + q[1] * q[2]) / s;
	}
	else
	{
		twist[0] = 1.f, twist[1] = 0.f;
		swing[0] = q[0], swing[1] = q[1], swing[2] = q[2], swing[3] = q[3];
	}
	if (twist[0] < 0.f)
		twist[0] = -twist[0], twist[1] = -twist[1];
	if (swing[0] < 0.f)
		swing[0] = -swing[0], swing[2] = -swing[2], swing[3] = -swing[3];
	angles[0] = 2.f * (real)atan2(twist[1], twist[0]);
	angles[1] = 2.f * (real)atan2(swing[2], swing[0]);
	angles[2] = 2.f * (real)atan2(swing[3], swing[0]);
}

/* the collision geometry of node (the collision model's node of its name) in
frame's axes about its origin, world units, appended to points */
static short ragdoll_node_points(
	struct collision_model const *collision,
	char const *name,
	real_matrix4x3 const *node,
	real_matrix4x3 const *frame,
	real_point3d *points,
	short count,
	short most)
{
	short index;

	if (!collision)
		return count;
	for (index = 0; index < collision->nodes.count; index++)
	{
		struct collision_node const *collision_node = TAG_BLOCK_GET_ELEMENT(&collision->nodes, index, struct collision_node);
		struct collision_bsp const *bsp;
		long vertex, step;

		if (!ragdoll_same_name(collision_node->name, name, sizeof(collision_node->name)) || collision_node->bsps.count <= 0)
			continue;
		/* (the first permutation's: the body as it stands) */
		bsp = TAG_BLOCK_GET_ELEMENT(&collision_node->bsps, 0, struct collision_bsp);
		step = MAX(1, bsp->vertices.count / MAX(1, (most - count) / 2));
		for (vertex = 0; vertex < bsp->vertices.count && count < most; vertex += step)
		{
			real_point3d const *p = (real_point3d const *)TAG_BLOCK_GET_ELEMENT(&bsp->vertices, vertex, struct collision_vertex);
			real_point3d world;
			real_vector3d offset;

			matrix4x3_transform_point(node, p, &world);
			ragdoll_between(&frame->position, &world, &offset);
			ragdoll_to_local(frame, &offset, (real_vector3d *)&points[count]);
			if (ragdoll_finite(&points[count]))
				count++;
		}
		break;
	}
	return count;
}

static int ragdoll_compare_reals(void const *a, void const *b)
{
	real x = *(real const *)a, y = *(real const *)b;

	return x < y ? -1 : x > y;
}

/* the rig of a dead body from its joints of the body (ragdoll_build): its
bodies, shapes, masses and joints; FALSE: none */
static boolean ragdoll_rig_build(
	struct ragdoll *ragdoll,
	struct object_datum *object,
	struct ragdoll_rig *rig)
{
	struct object_definition *definition = object_definition_get(object->definition_index);
	struct model const *model = model_definition_get(definition->object.model.index);
	struct animation_graph const *graph = definition->object.animation_graph.index != NONE ?
		animation_graph_definition_get(definition->object.animation_graph.index) : NULL;
	struct collision_model const *collision = definition->object.collision_model.index != NONE ?
		collision_model_definition_get(definition->object.collision_model.index) : NULL;
	real_matrix4x3 const *live = ragdoll_start_pose ? ragdoll_start_pose :
		(real_matrix4x3 const *)object_header_block_get(ragdoll->object_index, &object->object.node_matrices);
	static real_point3d points[RAGDOLL_RIG_POINTS];
	static real off[RAGDOLL_RIG_POINTS], sorted[RAGDOLL_RIG_POINTS];
	short body_of_particle[RAGDOLL_MAXIMUM_PARTICLES];
	short body_particle[RAGDOLL_MAXIMUM_BODIES];
	short owner[RAGDOLL_MAXIMUM_NODES];
	short classes[RAGDOLL_MAXIMUM_BODIES];
	real_vector3d bone[RAGDOLL_MAXIMUM_BODIES];
	real low_z = REAL_MAX, high_z = -REAL_MAX, height, total_mass, shares = 0.f;
	short count = 0, index, node, widened = 0, pool = 0;

	if (graph && graph->nodes.count < ragdoll->node_count)
		graph = NULL;
	if (collision && collision->nodes.count <= 0)
		collision = NULL;
	memset(rig, 0, sizeof(*rig) - sizeof(rig->points));
	snprintf(rig->source, sizeof(rig->source), "%s", ragdoll_object_name(ragdoll->object_index));

	/* (the bodies: the joints of the body but the clavicles and the neck,
	which ride on the chest) */
	for (index = 0; index < ragdoll->particle_count; index++)
	{
		struct ragdoll_particle const *particle = &ragdoll->particles[index];
		char const *name = TAG_BLOCK_GET_ELEMENT(&model->nodes, particle->node_index, struct model_node)->name;

		if (particle->parent != NONE &&
			(ragdoll_name_has(name, "clavicle") || ragdoll_name_has(name, "neck") || count >= RAGDOLL_MAXIMUM_BODIES))
		{
			body_of_particle[index] = body_of_particle[particle->parent];
			continue;
		}
		body_of_particle[index] = count;
		body_particle[count] = index;
		snprintf(rig->bodies[count].node_name, sizeof(rig->bodies[count].node_name), "%s", name);
		rig->bodies[count].parent = particle->parent == NONE ? NONE : body_of_particle[particle->parent];
		classes[count] = ragdoll_class(name);
		count++;
	}
	if (count < RAGDOLL_MINIMUM_PARTICLES - 2)
		return FALSE;
	rig->body_count = count;
	/* (each node's body: its joint's, else its parent's; the body's height
	in its default pose) */
	for (index = 0; index < ragdoll->node_count; index++)
	{
		short n = ragdoll->node_order[index], p = ragdoll->node_particle[n];

		owner[n] = p >= 0 ? body_of_particle[p] : ragdoll->node_parent[n] != NONE ? owner[ragdoll->node_parent[n]] : 0;
		low_z = MIN(low_z, ragdoll_bind[n].position.z);
		high_z = MAX(high_z, ragdoll_bind[n].position.z);
	}
	height = (high_z - low_z) * RAGDOLL_JOLT_METRES * 1.1f;

	for (index = 0; index < count; index++)
	{
		struct ragdoll_rig_body *body = &rig->bodies[index];
		struct ragdoll_particle const *particle = &ragdoll->particles[body_particle[index]];
		short body_node = particle->node_index;
		real_matrix4x3 const *frame = &live[body_node];
		short point_count = 0, children = 0, child_body = NONE, child, k;
		real_vector3d to_child = { 0.f, 0.f, 0.f };
		real_point3d low, high;
		real radius = particle->radius;

		/* (its geometry: the collision model's of every node it carries) */
		for (node = 0; node < ragdoll->node_count; node++)
		{
			if (owner[node] == index)
				point_count = ragdoll_node_points(collision, TAG_BLOCK_GET_ELEMENT(&model->nodes, node, struct model_node)->name,
					&live[node], frame, points, point_count, RAGDOLL_RIG_POINTS);
		}
		/* (its bone: to its one child body; the chest to its head; a leaf
		toward its geometry's middle, else along its node) */
		for (child = index + 1; child < count; child++)
		{
			if (rig->bodies[child].parent != index)
				continue;
			children++;
			if (child_body == NONE || classes[child] == _ragdoll_class_head || classes[child] == _ragdoll_class_spine)
				child_body = child;
		}
		if (child_body != NONE && (children == 1 || classes[child_body] == _ragdoll_class_head ||
			classes[child_body] == _ragdoll_class_spine))
		{
			ragdoll_between(&frame->position, &live[ragdoll->particles[body_particle[child_body]].node_index].position, &to_child);
			ragdoll_to_local(frame, &to_child, &to_child);
		}
		else if (point_count >= 4)
		{
			for (k = 0; k < point_count; k++)
			{
				to_child.i += points[k].x / point_count;
				to_child.j += points[k].y / point_count;
				to_child.k += points[k].z / point_count;
			}
		}
		bone[index] = to_child;
		if (ragdoll_normalize(&bone[index]) < 0.005f)
		{
			bone[index].i = 1.f;
			bone[index].j = bone[index].k = 0.f;
		}

		/* (a limb's geometry about its bone: what lies far off it - a
		Jackal's shield on its forearm - is not the limb's body) */
		if (point_count >= 8 && classes[index] != _ragdoll_class_spine && classes[index] != _ragdoll_class_head &&
			classes[index] != _ragdoll_class_other)
		{
			real keep;
			short kept = 0;

			for (k = 0; k < point_count; k++)
			{
				real along = ragdoll_dot((real_vector3d const *)&points[k], &bone[index]);
				real_vector3d o = *(real_vector3d const *)&points[k];

				ragdoll_move((real_point3d *)&o, &bone[index], -along);
				off[k] = ragdoll_length(&o);
				sorted[k] = off[k];
			}
			qsort(sorted, point_count, sizeof(sorted[0]), ragdoll_compare_reals);
			keep = MAX(0.06f, 2.f * sorted[point_count / 2]);
			for (k = 0; k < point_count; k++)
			{
				if (off[k] <= keep)
					points[kept++] = points[k];
			}
			if (kept >= 4)
				point_count = kept;
		}
		/* (its shape: its collision geometry's hull - the game's own hit
		geometry -; with none, a box about its node, the nodes it carries
		and half way to its children's, the limp body radius about them) */
		if (point_count >= 4 && pool + point_count <= RAGDOLL_RIG_POOL)
		{
			body->hull_first = pool;
			body->hull_count = point_count;
			for (k = 0; k < point_count; k++, pool++)
			{
				rig->points[pool][0] = points[k].x;
				rig->points[pool][1] = points[k].y;
				rig->points[pool][2] = points[k].z;
			}
			low = high = points[0];
		}
		else
		{
			point_count = 0;
			low = high = *global_origin3d;
			for (node = 0; node < ragdoll->node_count; node++)
			{
				short up = ragdoll->node_parent[node];

				/* (its own nodes, and its children's first) */
				if (owner[node] == index || (up != NONE && owner[up] == index && ragdoll->node_particle[node] >= 0))
				{
					real_vector3d at;

					ragdoll_between(&frame->position, &live[node].position, &at);
					ragdoll_to_local(frame, &at, &at);
					if (owner[node] != index)
						at.i *= 0.5f, at.j *= 0.5f, at.k *= 0.5f;
					if (point_count < RAGDOLL_RIG_POINTS)
						points[point_count++] = *(real_point3d *)&at;
				}
			}
			for (k = 0; k < point_count; k++)
			{
				low.x = MIN(low.x, points[k].x - radius), low.y = MIN(low.y, points[k].y - radius), low.z = MIN(low.z, points[k].z - radius);
				high.x = MAX(high.x, points[k].x + radius), high.y = MAX(high.y, points[k].y + radius), high.z = MAX(high.z, points[k].z + radius);
			}
			point_count = 0;
		}
		for (k = 1; k < point_count; k++)
		{
			low.x = MIN(low.x, points[k].x), low.y = MIN(low.y, points[k].y), low.z = MIN(low.z, points[k].z);
			high.x = MAX(high.x, points[k].x), high.y = MAX(high.y, points[k].y), high.z = MAX(high.z, points[k].z);
		}
		body->half[0] = MAX(0.012f, 0.5f * (high.x - low.x));
		body->half[1] = MAX(0.012f, 0.5f * (high.y - low.y));
		body->half[2] = MAX(0.012f, 0.5f * (high.z - low.z));
		body->box_centre[0] = 0.5f * (high.x + low.x);
		body->box_centre[1] = 0.5f * (high.y + low.y);
		body->box_centre[2] = 0.5f * (high.z + low.z);
		body->friction = 0.8f;
		body->restitution = 0.05f;
		body->linear_damping = 0.14f;
		body->angular_damping = 0.34f;
		if (ragdolls_debug() >= 2)
		{
			platform_log("ragdolls: %s body %d %s (parent %d, class %d): %s of %d points, %.3f %.3f %.3f about %.3f %.3f %.3f, "
				"bone %.2f %.2f %.2f", rig->source, (int)index, body->node_name, (int)body->parent, (int)classes[index],
				body->hull_count ? "hull" : "box", (int)body->hull_count, (double)body->half[0], (double)body->half[1],
				(double)body->half[2], (double)body->box_centre[0], (double)body->box_centre[1], (double)body->box_centre[2],
				(double)bone[index].i, (double)bone[index].j, (double)bone[index].k);
		}
	}

	/* (species-specific mass, joint feel, bounce and water buoyancy) */
	{
		real friction = 0.8f, restitution = 0.05f, angular_damping = 0.34f;
		real joint_friction_scale = 1.f, chest_boost = 1.f;

		total_mass = PIN(80.f * (height / 1.8f) * (height / 1.8f) * (height / 1.8f), 20.f, 950.f);
		rig->buoyancy = 0.88f;
		if (ragdoll_name_has(rig->source, "hunter"))
		{
			total_mass = PIN(total_mass * 2.4f, 650.f, 950.f);
			friction = 0.9f;
			restitution = 0.01f;
			angular_damping = 0.45f;
			joint_friction_scale = 2.0f;
			rig->buoyancy = 0.55f;
		}
		else if (ragdoll_name_has(rig->source, "cyborg") || ragdoll_name_has(rig->source, "spartan") ||
			ragdoll_name_has(rig->source, "chief"))
		{
			total_mass = 380.f;
			friction = 0.85f;
			restitution = 0.02f;
			angular_damping = 0.35f;
			joint_friction_scale = 1.25f;
			rig->buoyancy = 0.65f;
		}
		else if (ragdoll_name_has(rig->source, "grunt"))
		{
			total_mass = 55.f;
			friction = 0.65f;
			restitution = 0.08f;
			angular_damping = 0.22f;
			joint_friction_scale = 0.75f;
			chest_boost = 1.45f;
			rig->buoyancy = 0.96f;
		}
		else if (ragdoll_name_has(rig->source, "flood"))
		{
			total_mass = PIN(total_mass * 0.9f, 35.f, 220.f);
			friction = 0.72f;
			restitution = 0.04f;
			angular_damping = 0.18f;
			joint_friction_scale = 0.45f;
			rig->buoyancy = 0.94f;
		}
		else if (ragdoll_name_has(rig->source, "elite"))
		{
			total_mass = 165.f;
			friction = 0.88f;
			restitution = 0.02f;
			angular_damping = 0.42f;
			joint_friction_scale = 1.25f;
			rig->buoyancy = 0.82f;
		}
		else if (ragdoll_name_has(rig->source, "jackal"))
		{
			total_mass = 65.f;
			friction = 0.75f;
			restitution = 0.05f;
			angular_damping = 0.24f;
			joint_friction_scale = 0.75f;
			rig->buoyancy = 0.92f;
		}
		for (index = 0; index < count; index++)
		{
			struct ragdoll_rig_body *body = &rig->bodies[index];
			boolean chest = FALSE;
			short child;

			body->friction = friction;
			body->restitution = restitution;
			body->angular_damping = angular_damping;
			for (child = index + 1; child < count; child++)
				chest |= rig->bodies[child].parent == index && classes[child] == _ragdoll_class_shoulder;
			body->mass = classes[index] == _ragdoll_class_spine ? ragdoll_trunk_share(body->node_name, chest) :
				ragdoll_limits[classes[index]].mass;
			/* (a Grunt's methane tank makes its upper back/chest heavier) */
			if (chest && chest_boost != 1.f)
				body->mass *= chest_boost;
			/* (an Elite's or a Jackal's lower leg in two: a calf's share each) */
			if (classes[index] == _ragdoll_class_knee && ragdoll_name_has(body->node_name, "horselink"))
				body->mass *= 0.6f;
			shares += body->mass;
		}
		for (index = 0; index < count; index++)
		{
			struct ragdoll_rig_body *body = &rig->bodies[index];
			real part_scale = joint_friction_scale;

			body->mass = MAX(body->mass / MAX(shares, 0.01f) * total_mass, RAGDOLL_RIG_LEAST_MASS);
			/* (Hunter spine and arms are extra rigid juggernaut armor) */
			if (joint_friction_scale > 1.5f &&
				(classes[index] == _ragdoll_class_spine || classes[index] == _ragdoll_class_shoulder ||
				classes[index] == _ragdoll_class_elbow))
			{
				part_scale *= 1.25f;
			}
			/* (its joint's friction, N m in world units: a heavier limb's more) */
			body->joint_friction = (0.5f + 0.15f * body->mass) * part_scale /
				(RAGDOLL_JOLT_METRES * RAGDOLL_JOLT_METRES);
		}
	}

	/* (the joints) */
	for (index = 1; index < count; index++)
	{
		struct ragdoll_rig_body *body = &rig->bodies[index];
		struct ragdoll_particle const *particle = &ragdoll->particles[body_particle[index]];
		short parent_node, body_node = particle->node_index;
		real_matrix4x3 const *parent_live, *child_live = &live[body_node];
		struct ragdoll_graph_node const *graph_node = ragdoll_graph_node_get(graph, body_node);
		real cone = ragdoll->cones[body_particle[index]];
		short class_index = classes[index];

		if (body->parent == NONE)
			continue;
		parent_node = ragdoll->particles[body_particle[body->parent]].node_index;
		parent_live = &live[parent_node];
		if (class_index == _ragdoll_class_elbow || class_index == _ragdoll_class_knee)
		{
			/* (about its node's up, signed the way it bends - a knee or an
			elbow toward -up, a horselink toward +up, as every character's
			dying pose has it -: straight to bent; its references the bone
			above and this one) */
			real_vector3d axis, above, below, cross, a, b;
			real sign = ragdoll_name_has(body->node_name, "horselink") ? 1.f : -1.f, bend;

			axis.i = child_live->up.i * sign, axis.j = child_live->up.j * sign, axis.k = child_live->up.k * sign;
			ragdoll_between(&parent_live->position, &child_live->position, &above);
			ragdoll_to_world(child_live, &bone[index], &below);
			ragdoll_normalize(&above);
			body->joint = PHYSICS_JOLT_RIG_JOINT_HINGE;
			ragdoll_to_local(parent_live, &axis, &a);
			ragdoll_to_local(parent_live, &above, &b);
			body->parent_axes[0] = a.i, body->parent_axes[1] = a.j, body->parent_axes[2] = a.k;
			body->parent_axes[3] = b.i, body->parent_axes[4] = b.j, body->parent_axes[5] = b.k;
			ragdoll_to_local(child_live, &axis, &a);
			body->axes[0] = a.i, body->axes[1] = a.j, body->axes[2] = a.k;
			body->axes[3] = bone[index].i, body->axes[4] = bone[index].j, body->axes[5] = bone[index].k;
			body->limits[0] = -RAGDOLL_DEGREES(3.f);
			body->limits[1] = cone;
			/* (bent at the death: its angle, the limits widened to it) */
			ragdoll_cross(&above, &below, &cross);
			bend = (real)atan2(ragdoll_dot(&cross, &axis), ragdoll_dot(&above, &below) - ragdoll_dot(&above, &axis) *
				ragdoll_dot(&below, &axis));
			if (bend < body->limits[0] || bend > body->limits[1])
			{
				widened++;
				body->limits[0] = MIN(body->limits[0], bend - RAGDOLL_DEGREES(2.f));
				body->limits[1] = MAX(body->limits[1], bend + RAGDOLL_DEGREES(2.f));
			}
		}
		else
		{
			/* (a swing and twist about the bone, its zero the default pose:
			its frame the bone (x), the axis it swings to its front about (y),
			the axis it swings aside about (z), in the model's default pose,
			then in each body's frame) */
			real_matrix4x3 const *parent_bind = &ragdoll_bind[parent_node], *child_bind = &ragdoll_bind[body_node];
			real_vector3d x, y, front, outward, a, j1[3], j2[3];
			real scale = 1.f, front_limit, back_limit, out_limit, in_limit, twist, along, side, angles[3];
			short k;

			ragdoll_to_world(child_bind, &bone[index], &x);
			ragdoll_normalize(&x);
			/* (the front: the model's forward, a foot's toes up) */
			front.i = class_index == _ragdoll_class_ankle ? 0.f : 1.f;
			front.j = 0.f;
			front.k = class_index == _ragdoll_class_ankle ? 1.f : 0.f;
			along = ragdoll_dot(&front, &x);
			ragdoll_move((real_point3d *)&front, &x, -along);
			if (ragdoll_normalize(&front) < 0.3f)
			{
				front.i = 0.f, front.j = 0.f, front.k = 1.f;
				along = ragdoll_dot(&front, &x);
				ragdoll_move((real_point3d *)&front, &x, -along);
				ragdoll_normalize(&front);
			}
			ragdoll_cross(&x, &front, &y);
			ragdoll_normalize(&y);
			/* (out: an arm up, a leg or a hand or foot away from the body's
			middle, the spine and the head to the left) */
			outward.i = 0.f;
			outward.j = class_index == _ragdoll_class_shoulder ? 0.f : child_bind->position.y < -0.005f ? -1.f : 1.f;
			outward.k = class_index == _ragdoll_class_shoulder ? 1.f : 0.f;
			side = ragdoll_dot(&y, &outward) >= 0.f ? 1.f : -1.f;
			if (graph_node && TEST_FLAG(graph_node->flags, _ragdoll_joint_no_movement_bit))
				scale = 0.6f;
			front_limit = ragdoll_limits[class_index].front * scale;
			back_limit = ragdoll_limits[class_index].back * scale;
			out_limit = ragdoll_limits[class_index].out * scale;
			in_limit = ragdoll_limits[class_index].in * scale;
			twist = ragdoll_limits[class_index].twist * scale;
			if (class_index == _ragdoll_class_other)
				front_limit = back_limit = out_limit = in_limit = PIN(cone * 57.29578f, 6.f, 60.f);
			else if (class_index == _ragdoll_class_shoulder)
			{
				/* (raised 70 degrees above level at most, lowered to the side:
				from the default pose's arm) */
				real level = (real)asin(PIN(x.k, -1.f, 1.f)) * 57.29578f;

				out_limit = PIN(70.f - level, 10.f, 170.f);
				in_limit = PIN(85.f + level, 10.f, 170.f);
			}
			/* (z's turn takes the bone toward y: out is y's side of it) */
			body->joint = PHYSICS_JOLT_RIG_JOINT_RAGDOLL;
			body->limits[0] = -RAGDOLL_DEGREES(twist);
			body->limits[1] = RAGDOLL_DEGREES(twist);
			body->limits[2] = -RAGDOLL_DEGREES(back_limit);
			body->limits[3] = RAGDOLL_DEGREES(front_limit);
			body->limits[4] = -RAGDOLL_DEGREES(side > 0.f ? in_limit : out_limit);
			body->limits[5] = RAGDOLL_DEGREES(side > 0.f ? out_limit : in_limit);
			ragdoll_to_local(parent_bind, &x, &a);
			body->parent_axes[0] = a.i, body->parent_axes[1] = a.j, body->parent_axes[2] = a.k;
			ragdoll_to_local(parent_bind, &y, &a);
			body->parent_axes[3] = a.i, body->parent_axes[4] = a.j, body->parent_axes[5] = a.k;
			ragdoll_to_local(child_bind, &x, &a);
			body->axes[0] = a.i, body->axes[1] = a.j, body->axes[2] = a.k;
			ragdoll_to_local(child_bind, &y, &a);
			body->axes[3] = a.i, body->axes[4] = a.j, body->axes[5] = a.k;
			/* (its angles at the death, the limits widened to them) */
			for (k = 0; k < 2; k++)
			{
				real_vector3d in_parent, in_child;

				in_parent.i = body->parent_axes[3 * k], in_parent.j = body->parent_axes[3 * k + 1], in_parent.k = body->parent_axes[3 * k + 2];
				in_child.i = body->axes[3 * k], in_child.j = body->axes[3 * k + 1], in_child.k = body->axes[3 * k + 2];
				ragdoll_to_world(parent_live, &in_parent, &j1[k]);
				ragdoll_to_world(child_live, &in_child, &j2[k]);
			}
			ragdoll_cross(&j1[0], &j1[1], &j1[2]);
			ragdoll_cross(&j2[0], &j2[1], &j2[2]);
			ragdoll_joint_angles(j1, j2, angles);
			/* (the joint's zero the dying pose itself - the frames as one at
			the death, on the parent its default pose's -, the limits moved by
			the dying pose's angles: far from the swing's singular turn of 180
			degrees whatever the death's pose, a limit the dying pose is past
			allowed that far; each swing within 95 degrees of the dying pose,
			the pyramid's sound range, the twist within 150) */
			for (k = 0; k < 2; k++)
			{
				real_vector3d in_child;

				ragdoll_to_local(child_live, &j1[k], &in_child);
				body->axes[3 * k] = in_child.i, body->axes[3 * k + 1] = in_child.j, body->axes[3 * k + 2] = in_child.k;
			}
			for (k = 0; k < 3; k++)
			{
				real most = k == 0 ? RAGDOLL_DEGREES(150.f) : RAGDOLL_DEGREES(95.f);

				if (angles[k] < body->limits[2 * k] || angles[k] > body->limits[2 * k + 1])
					widened++;
				body->limits[2 * k] = PIN(body->limits[2 * k] - angles[k], -most, -RAGDOLL_DEGREES(2.f));
				body->limits[2 * k + 1] = PIN(body->limits[2 * k + 1] - angles[k], RAGDOLL_DEGREES(2.f), most);
			}
		}
	}
	ragdoll->widened = widened;
	if (ragdolls_debug())
	{
		platform_log("ragdolls: %08lx (%s) rig: %d bodies, %.0f kg (%.2f m tall), %d limits widened to the dying pose",
			(unsigned long)ragdoll->object_index, rig->source, (int)count, (double)total_mass, (double)height, (int)widened);
	}
	return TRUE;
}

/* the joints of the body become the rig's bodies: a body at each body's
node, each node's matrix at the death in its body's frame (or its own, for
a body's node) */
static boolean ragdoll_rig_particles(
	struct ragdoll *ragdoll,
	struct ragdoll_rig const *rig,
	struct object_datum *object)
{
	struct object_definition *definition = object_definition_get(object->definition_index);
	struct model const *model = model_definition_get(definition->object.model.index);
	real_matrix4x3 const *live = ragdoll_start_pose ? ragdoll_start_pose :
		(real_matrix4x3 const *)object_header_block_get(ragdoll->object_index, &object->object.node_matrices);
	short nodes[RAGDOLL_MAXIMUM_BODIES];
	short index, node;

	for (index = 0; index < rig->body_count; index++)
	{
		for (node = 0; node < ragdoll->node_count; node++)
		{
			if (!strcmp(TAG_BLOCK_GET_ELEMENT(&model->nodes, node, struct model_node)->name, rig->bodies[index].node_name))
				break;
		}
		if (node == ragdoll->node_count)
			return FALSE;
		nodes[index] = node;
	}
	memset(ragdoll->node_particle, -1, sizeof(ragdoll->node_particle));
	ragdoll->particle_count = rig->body_count;
	for (index = 0; index < rig->body_count; index++)
	{
		struct ragdoll_particle *particle = &ragdoll->particles[index];

		node = nodes[index];
		memset(particle, 0, sizeof(*particle));
		particle->node_index = node;
		particle->parent = rig->bodies[index].parent;
		particle->radius = MIN(rig->bodies[index].half[0], MIN(rig->bodies[index].half[1], rig->bodies[index].half[2]));
		particle->position = particle->previous = particle->start = live[node].position;
		ragdoll_rotation_identity(&particle->delta);
		ragdoll->node_particle[node] = (signed char)index;
	}
	for (index = 0; index < ragdoll->node_count; index++)
	{
		short parent = ragdoll->node_parent[index];

		if (ragdoll->node_particle[index] >= 0 || parent == NONE)
			ragdoll->local[index] = live[index];
		else
		{
			real_matrix4x3 inverse;

			matrix4x3_inverse(&live[parent], &inverse);
			matrix4x3_multiply(&inverse, &live[index], &ragdoll->local[index]);
		}
		ragdoll->pose[index] = live[index];
	}
	return TRUE;
}

/* ---------- the world (the level, its panes, vehicles and machines) */

static boolean ragdoll_mesh_room(struct ragdoll_mesh *mesh, long vertices, long triangles)
{
	if (mesh->vertex_count + vertices > mesh->vertex_most)
	{
		long most = MAX(mesh->vertex_most * 2, mesh->vertex_count + vertices + 1024);
		float *grown = realloc(mesh->vertices, sizeof(float) * 3 * most);

		if (!grown)
			return FALSE;
		mesh->vertices = grown;
		mesh->vertex_most = most;
	}
	if (mesh->triangle_count + triangles > mesh->triangle_most)
	{
		long most = MAX(mesh->triangle_most * 2, mesh->triangle_count + triangles + 1024);
		int *grown = realloc(mesh->triangles, sizeof(int) * 3 * most);

		if (!grown)
			return FALSE;
		mesh->triangles = grown;
		mesh->triangle_most = most;
	}
	return TRUE;
}

/* a collision bsp's surfaces but the invisible ones, each fanned into
triangles wound to face along its plane (two-sided ones both ways), through
matrix (NULL: none, metres); pane: the structure's breakable panes each a
body of its own - NONE the rest, else only that pane's; -2 all */
static void ragdoll_mesh_add_bsp(struct ragdoll_mesh *mesh, struct collision_bsp const *bsp,
	real_matrix4x3 const *matrix, short pane)
{
	long surface_index;

	for (surface_index = 0; surface_index < bsp->surfaces.count; surface_index++)
	{
		struct collision_surface const *surface = TAG_BLOCK_GET_ELEMENT(&bsp->surfaces, surface_index,
			struct collision_surface);
		real_point3d corners[MAXIMUM_VERTICES_PER_COLLISION_SURFACE + 8];
		long edge_index = surface->first_edge_index, count = 0, k, first;
		long plane_index = surface->plane_designator < 0 ? ~surface->plane_designator : surface->plane_designator;
		real_vector3d normal, a, b, c;
		boolean flip, two_sided = TEST_FLAG(surface->flags, 0);

		if (TEST_FLAG(surface->flags, 1) || plane_index < 0 || plane_index >= bsp->bsp3d.planes.count)
			continue;
		if (pane != -2 && (TEST_FLAG(surface->flags, 3) ? surface->breakable_surface_index != pane : pane != NONE))
			continue;
		do
		{
			struct collision_edge const *edge;
			boolean right;

			if (edge_index < 0 || edge_index >= bsp->edges.count)
			{
				count = 0;
				break;
			}
			edge = TAG_BLOCK_GET_ELEMENT(&bsp->edges, edge_index, struct collision_edge);
			right = edge->surface_indices[1] == surface_index;
			if (!VALID_INDEX(edge->vertex_indices[right], bsp->vertices.count))
			{
				count = 0;
				break;
			}
			corners[count++] = TAG_BLOCK_GET_ELEMENT(&bsp->vertices, edge->vertex_indices[right],
				struct collision_vertex)->point;
			edge_index = edge->edge_indices[right];
		} while (edge_index != surface->first_edge_index && count < (long)NUMBEROF(corners));
		if (count < 3)
			continue;
		normal = TAG_BLOCK_GET_ELEMENT(&bsp->bsp3d.planes, plane_index, real_plane3d)->n;
		if (surface->plane_designator < 0)
		{
			normal.i = -normal.i;
			normal.j = -normal.j;
			normal.k = -normal.k;
		}
		ragdoll_between(&corners[0], &corners[1], &a);
		ragdoll_between(&corners[0], &corners[2], &b);
		ragdoll_cross(&a, &b, &c);
		flip = ragdoll_dot(&c, &normal) < 0.f;
		if (mesh->counting)
		{
			mesh->vertex_count += count;
			mesh->triangle_count += (two_sided ? 2 : 1) * (count - 2);
			continue;
		}
		if (!ragdoll_mesh_room(mesh, count, 2 * (count - 2)))
		{
			platform_log("ragdolls: no memory for the level's mesh past %ld triangles: the rest of it left out",
				mesh->triangle_count);
			return;
		}
		first = mesh->vertex_count;
		for (k = 0; k < count; k++)
		{
			real_point3d p = corners[k];

			if (matrix)
				matrix4x3_transform_point(matrix, &corners[k], &p);
			ragdoll_jolt_metres(&p, &mesh->vertices[3 * mesh->vertex_count++]);
		}
		for (k = 1; k + 1 < count; k++)
		{
			int *t = &mesh->triangles[3 * mesh->triangle_count++];

			t[0] = (int)first;
			t[1] = (int)(first + (flip ? k + 1 : k));
			t[2] = (int)(first + (flip ? k : k + 1));
			if (two_sided)
			{
				int *back = &mesh->triangles[3 * mesh->triangle_count++];

				back[0] = t[0];
				back[1] = t[2];
				back[2] = t[1];
			}
		}
	}
}

/* the structure's collision and the fixed scenery's into mesh (counting:
only counted); the scenery objects in it */
static long ragdoll_level_gather(struct ragdoll_mesh *mesh)
{
	struct structure_bsp *structure = global_structure_bsp_get();
	struct object_iterator iterator;
	struct object_datum *object;
	long scenery = 0;

	if (structure && structure->collision_bsp.count > 0)
		ragdoll_mesh_add_bsp(mesh, TAG_BLOCK_GET_ELEMENT(&structure->collision_bsp, 0, struct collision_bsp), NULL, NONE);
	object_iterator_new(&iterator, _object_mask_scenery, 0);
	while ((object = (struct object_datum *)object_iterator_next(&iterator)) != NULL)
	{
		struct object_definition const *definition = object_definition_get(object->definition_index);
		struct collision_model const *model;
		short node_index, bsp_index;

		if (object->object.parent_object_index != NONE || definition->object.collision_model.index == NONE)
			continue;
		model = collision_model_definition_get(definition->object.collision_model.index);
		for (node_index = 0; node_index < model->nodes.count; node_index++)
		{
			struct collision_node const *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct collision_node);

			if (!object_has_node(iterator.index, node_index))
				continue;
			for (bsp_index = 0; bsp_index < node->bsps.count; bsp_index++)
			{
				ragdoll_mesh_add_bsp(mesh, TAG_BLOCK_GET_ELEMENT(&node->bsps, bsp_index, struct collision_bsp),
					object_get_node_matrix(iterator.index, node_index), NONE);
			}
		}
		scenery++;
	}
	return scenery;
}

/* the level's mesh: the structure's collision, the fixed scenery's (its
arrays sized by a count first, never grown) */
static void ragdoll_level_mesh(
	void)
{
	struct structure_bsp *structure = global_structure_bsp_get();
	struct ragdoll_mesh mesh, count;
	short pane;

	memset(&mesh, 0, sizeof(mesh));
	memset(&count, 0, sizeof(count));
	count.counting = TRUE;
	ragdoll_level_gather(&count);
	/* (room() asks for a surface's whole fan both ways: a surface's worth
	more) */
	mesh.vertex_most = count.vertex_count + MAXIMUM_VERTICES_PER_COLLISION_SURFACE + 8;
	mesh.triangle_most = count.triangle_count + 2 * (MAXIMUM_VERTICES_PER_COLLISION_SURFACE + 8);
	mesh.vertices = malloc(sizeof(float) * 3 * (unsigned long)mesh.vertex_most);
	mesh.triangles = malloc(sizeof(int) * 3 * (unsigned long)mesh.triangle_most);
	if (!mesh.vertices || !mesh.triangles)
	{
		platform_log("ragdolls: no memory for the level's mesh (%ld vertices, %ld triangles)", count.vertex_count,
			count.triangle_count);
		free(mesh.vertices);
		free(mesh.triangles);
		return;
	}
	ragdoll_world.level_scenery = ragdoll_level_gather(&mesh);
	ragdoll_world.level_triangles = mesh.triangle_count;
	ragdoll_world.level_body = physics_jolt_add_mesh(mesh.vertices, (int)mesh.vertex_count, mesh.triangles,
		(int)mesh.triangle_count);
	ragdoll_world.structure = global_structure_bsp_index;
	free(mesh.vertices);
	free(mesh.triangles);
	/* (the panes that stand: a body each, gone when it breaks) */
	ragdoll_world.pane_count = 0;
	for (pane = 0; structure && structure->collision_bsp.count > 0 && pane < RAGDOLL_WORLD_PANES &&
		pane < structure->breakable_surfaces.count; pane++)
	{
		ragdoll_world.panes[pane] = NONE;
		ragdoll_world.pane_count = pane + 1;
		if (!breakable_surface_extant(pane))
			continue;
		memset(&mesh, 0, sizeof(mesh));
		ragdoll_mesh_add_bsp(&mesh, TAG_BLOCK_GET_ELEMENT(&structure->collision_bsp, 0, struct collision_bsp), NULL, pane);
		if (mesh.triangle_count > 0)
		{
			ragdoll_world.panes[pane] = physics_jolt_add_mesh(mesh.vertices, (int)mesh.vertex_count, mesh.triangles,
				(int)mesh.triangle_count);
		}
		free(mesh.vertices);
		free(mesh.triangles);
	}
}

static void ragdoll_world_release(
	void)
{
	short index;

	physics_jolt_destroy();
	memset(&ragdoll_world, 0, sizeof(ragdoll_world));
	ragdoll_world.level_body = NONE;
	for (index = 0; index < RAGDOLL_WORLD_VEHICLES; index++)
	{
		ragdoll_world.vehicles[index].object_index = NONE;
		ragdoll_world.vehicles[index].body = NONE;
	}
	for (index = 0; index < RAGDOLL_WORLD_MACHINE_PARTS; index++)
	{
		ragdoll_world.machine_parts[index].object_index = NONE;
		ragdoll_world.machine_parts[index].body = NONE;
	}
}

/* an object's collision model's vertices in its own frame (its nodes'
matrices taken back into the object's), metres; how many */
static int ragdoll_object_points(long object_index, float *points, int most)
{
	struct object_datum *object = object_try_and_get(object_index);
	struct object_definition const *definition;
	struct collision_model const *model;
	real_vector3d left;
	short node_index, bsp_index;
	int count = 0;
	long total = 0, step;

	if (!object)
		return 0;
	definition = object_definition_get(object->definition_index);
	if (definition->object.collision_model.index == NONE)
		return 0;
	model = collision_model_definition_get(definition->object.collision_model.index);
	ragdoll_cross(&object->object.up, &object->object.forward, &left);
	/* (every node's vertices sampled alike, one in step: the first nodes do
	not take all most and leave the last ones none - a Warthog's right front
	tyre) */
	for (node_index = 0; node_index < model->nodes.count; node_index++)
	{
		struct collision_node const *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct collision_node);

		if (!object_has_node(object_index, node_index))
			continue;
		for (bsp_index = 0; bsp_index < node->bsps.count; bsp_index++)
			total += TAG_BLOCK_GET_ELEMENT(&node->bsps, bsp_index, struct collision_bsp)->vertices.count;
	}
	step = MAX(1, (total + most - 1) / MAX(1, most));
	for (node_index = 0; node_index < model->nodes.count; node_index++)
	{
		struct collision_node const *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct collision_node);
		real_matrix4x3 const *matrix;

		if (!object_has_node(object_index, node_index))
			continue;
		matrix = object_get_node_matrix(object_index, node_index);
		for (bsp_index = 0; bsp_index < node->bsps.count; bsp_index++)
		{
			struct collision_bsp const *bsp = TAG_BLOCK_GET_ELEMENT(&node->bsps, bsp_index, struct collision_bsp);
			long vertex_index;

			for (vertex_index = 0; vertex_index < bsp->vertices.count && count < most; vertex_index += step)
			{
				real_point3d const *p = (real_point3d const *)TAG_BLOCK_GET_ELEMENT(&bsp->vertices, vertex_index,
					struct collision_vertex);
				real_point3d world;
				real_vector3d d;

				matrix4x3_transform_point(matrix, p, &world);
				ragdoll_between(&object->object.position, &world, &d);
				points[3 * count + 0] = ragdoll_dot(&d, &object->object.forward) * RAGDOLL_JOLT_METRES;
				points[3 * count + 1] = ragdoll_dot(&d, &left) * RAGDOLL_JOLT_METRES;
				points[3 * count + 2] = ragdoll_dot(&d, &object->object.up) * RAGDOLL_JOLT_METRES;
				count++;
			}
		}
	}
	return count;
}

/* a vehicle's hull as the ragdolls meet it (points in its frame, metres):
its front above the bumper cut back to a ramp. The vehicle's own shape
meets a body where its nose reaches furthest, a Warthog's at a body's
middle, with the face below it sloping back to the wheels, and knocks it
down and under; a ramp from the bumper's front edge (RAGDOLL_STRUCK_BUMPER
of the vehicle's height from its lowest point), RAGDOLL_STRUCK_RAMP metres
back for each metre up, sweeps a body's legs and carries it up the hood,
over or off the side, as a car's front does. Each point above the bumper
further forward than the ramp is put back onto it */
static void ragdoll_vehicle_ramp(
	float *points,
	int count)
{
	float low = 1e9f, high = -1e9f, bumper, front = -1e9f;
	int point;

	for (point = 0; point < count; point++)
	{
		low = MIN(low, points[3 * point + 2]);
		high = MAX(high, points[3 * point + 2]);
	}
	bumper = low + RAGDOLL_STRUCK_BUMPER * (high - low);
	for (point = 0; point < count; point++)
	{
		if (points[3 * point + 2] <= bumper)
			front = MAX(front, points[3 * point + 0]);
	}
	for (point = 0; point < count; point++)
	{
		float up = points[3 * point + 2] - bumper;
		float most = front - up * RAGDOLL_STRUCK_RAMP;

		if (up > 0.f && points[3 * point + 0] > most)
			points[3 * point + 0] = most;
	}
}

/* whether a vehicle uses the sloped hood ramp (Warthog/Ghost-class front
bumper vehicles; not Scorpions, Wraiths, Banshees, Pelicans or turrets) */
static boolean ragdoll_vehicle_uses_ramp(
	struct object_datum const *object)
{
	struct ragdoll_vehicle_header const *vehicle;
	char const *name;

	if (!object || object->definition_index == NONE)
		return FALSE;
	vehicle = (struct ragdoll_vehicle_header const *)tag_get(VEHICLE_DEFINITION_TAG, object->definition_index);
	if (!vehicle)
		return FALSE;
	if (vehicle->vehicle_type != RAGDOLL_VEHICLE_TYPE_HUMAN_JEEP &&
		vehicle->vehicle_type != RAGDOLL_VEHICLE_TYPE_ALIEN_SCOUT)
	{
		return FALSE;
	}
	name = tag_name_strip_path(tag_get_name(object->definition_index));
	if (ragdoll_name_has(name, "scorpion") || ragdoll_name_has(name, "wraith") ||
		ragdoll_name_has(name, "tank") || ragdoll_name_has(name, "banshee") ||
		ragdoll_name_has(name, "pelican") || ragdoll_name_has(name, "turret"))
	{
		return FALSE;
	}
	return TRUE;
}

/* the vehicles where the game has them (a hull each, not moved by a body),
kept up every tick the world is: a step's tick (stepping) moves each from
where it was the tick before to where it is now at the velocity that takes
it there, so a hull that strikes a body pushes it as the vehicle moved (a
body run over rolls up the hood); a tick with no step puts it there, still */
static void ragdoll_world_vehicles(
	boolean stepping)
{
	static float points[3 * RAGDOLL_WORLD_HULL_POINTS];
	struct object_iterator iterator;
	struct object_datum *object;
	short index;

	for (index = 0; index < RAGDOLL_WORLD_VEHICLES; index++)
		ragdoll_world.vehicles[index].seen = FALSE;
	object_iterator_new(&iterator, _object_mask_vehicle, 0);
	while ((object = (struct object_datum *)object_iterator_next(&iterator)) != NULL)
	{
		short slot = NONE, free_slot = NONE;
		float position[3], rotation[4];

		if (object->object.parent_object_index != NONE)
			continue;
		for (index = 0; index < RAGDOLL_WORLD_VEHICLES; index++)
		{
			if (ragdoll_world.vehicles[index].object_index == iterator.index)
				slot = index;
			else if (free_slot == NONE && ragdoll_world.vehicles[index].object_index == NONE)
				free_slot = index;
		}
		ragdoll_jolt_metres(&object->object.position, position);
		ragdoll_jolt_quaternion(&object->object.forward, &object->object.up, rotation);
		if (slot == NONE)
		{
			int count;

			if (free_slot == NONE)
				continue;
			count = ragdoll_object_points(iterator.index, points, RAGDOLL_WORLD_HULL_POINTS);
			if (count < 4)
				continue;
			if (ragdoll_vehicle_uses_ramp(object))
				ragdoll_vehicle_ramp(points, count);
			slot = free_slot;
			ragdoll_world.vehicles[slot].object_index = iterator.index;
			ragdoll_world.vehicles[slot].body = physics_jolt_add_moving_hull(points, count, 0.05f, position, rotation);
		}
		else
		{
			physics_jolt_set_enabled(ragdoll_world.vehicles[slot].body, TRUE);
			/* (moved from the tick before; one out of the world, or not kept
			up, put there) */
			if (stepping && ragdoll_world.vehicles[slot].at_tick == ragdoll_ticks - 1)
				physics_jolt_move(ragdoll_world.vehicles[slot].body, position, rotation, 1.f / TICKS_PER_SECOND);
			else
				physics_jolt_place(ragdoll_world.vehicles[slot].body, position, rotation);
		}
		ragdoll_world.vehicles[slot].at_tick = ragdoll_ticks;
		ragdoll_world.vehicles[slot].seen = TRUE;
	}
	/* (gone, or ridden by another: out of the world) */
	for (index = 0; index < RAGDOLL_WORLD_VEHICLES; index++)
	{
		if (ragdoll_world.vehicles[index].object_index == NONE || ragdoll_world.vehicles[index].seen)
			continue;
		if (!object_try_and_get(ragdoll_world.vehicles[index].object_index))
		{
			physics_jolt_remove_body(ragdoll_world.vehicles[index].body);
			ragdoll_world.vehicles[index].object_index = NONE;
			ragdoll_world.vehicles[index].body = NONE;
		}
		else
			physics_jolt_set_enabled(ragdoll_world.vehicles[index].body, FALSE);
	}
}

/* each machine's parts (a door, a lift) where the machine has them: tracks
at_tick like vehicles so doors/elevators moving while ragdolls were asleep
are placed cleanly instead of computing huge teleport velocities */
static void ragdoll_world_machines(
	boolean stepping)
{
	struct object_iterator iterator;
	struct object_datum *object;
	short index;

	for (index = 0; index < ragdoll_world.machine_part_count; index++)
		ragdoll_world.machine_parts[index].seen = FALSE;
	object_iterator_new(&iterator, _object_mask_machine, 0);
	while ((object = (struct object_datum *)object_iterator_next(&iterator)) != NULL)
	{
		struct object_definition const *definition = object_definition_get(object->definition_index);
		struct collision_model const *model;
		short node_index;

		if (definition->object.collision_model.index == NONE)
			continue;
		model = collision_model_definition_get(definition->object.collision_model.index);
		for (node_index = 0; node_index < model->nodes.count; node_index++)
		{
			struct collision_node const *node = TAG_BLOCK_GET_ELEMENT(&model->nodes, node_index, struct collision_node);
			real_matrix4x3 const *matrix;
			short slot = NONE, free_slot = NONE;
			float position[3], rotation[4];

			if (!node->bsps.count || !object_has_node(iterator.index, node_index))
				continue;
			for (index = 0; index < ragdoll_world.machine_part_count; index++)
			{
				if (ragdoll_world.machine_parts[index].object_index == iterator.index &&
					ragdoll_world.machine_parts[index].node == node_index)
				{
					slot = index;
					break;
				}
				if (free_slot == NONE && ragdoll_world.machine_parts[index].object_index == NONE)
					free_slot = index;
			}
			matrix = object_get_node_matrix(iterator.index, node_index);
			ragdoll_jolt_metres(&matrix->position, position);
			ragdoll_jolt_quaternion(&matrix->forward, &matrix->up, rotation);
			if (slot == NONE)
			{
				struct ragdoll_mesh mesh;
				short bsp_index;

				if (free_slot != NONE)
					slot = free_slot;
				else if (ragdoll_world.machine_part_count < RAGDOLL_WORLD_MACHINE_PARTS)
					slot = ragdoll_world.machine_part_count++;
				else
					continue;
				memset(&mesh, 0, sizeof(mesh));
				for (bsp_index = 0; bsp_index < node->bsps.count; bsp_index++)
					ragdoll_mesh_add_bsp(&mesh, TAG_BLOCK_GET_ELEMENT(&node->bsps, bsp_index, struct collision_bsp), NULL, -2);
				ragdoll_world.machine_parts[slot].object_index = iterator.index;
				ragdoll_world.machine_parts[slot].node = node_index;
				ragdoll_world.machine_parts[slot].body = physics_jolt_add_moving_mesh(mesh.vertices, (int)mesh.vertex_count,
					mesh.triangles, (int)mesh.triangle_count, position, rotation);
				free(mesh.vertices);
				free(mesh.triangles);
			}
			else
			{
				physics_jolt_set_enabled(ragdoll_world.machine_parts[slot].body, TRUE);
				if (stepping && ragdoll_world.machine_parts[slot].at_tick == ragdoll_ticks - 1)
					physics_jolt_move(ragdoll_world.machine_parts[slot].body, position, rotation, 1.f / TICKS_PER_SECOND);
				else
					physics_jolt_place(ragdoll_world.machine_parts[slot].body, position, rotation);
			}
			ragdoll_world.machine_parts[slot].at_tick = ragdoll_ticks;
			ragdoll_world.machine_parts[slot].seen = TRUE;
		}
	}
	/* (clean up destroyed machines or disable ones not currently present) */
	for (index = 0; index < ragdoll_world.machine_part_count; index++)
	{
		if (ragdoll_world.machine_parts[index].object_index == NONE || ragdoll_world.machine_parts[index].seen)
			continue;
		if (!object_try_and_get(ragdoll_world.machine_parts[index].object_index))
		{
			physics_jolt_remove_body(ragdoll_world.machine_parts[index].body);
			ragdoll_world.machine_parts[index].object_index = NONE;
			ragdoll_world.machine_parts[index].body = NONE;
		}
		else
			physics_jolt_set_enabled(ragdoll_world.machine_parts[index].body, FALSE);
	}
}

/* the world for this game state's level, made if need be: as the level
starts, not at the first death (a campaign level's mesh takes tens of
milliseconds); its other structure in its place after a switch */
static boolean ragdoll_world_ready(
	void)
{
	unsigned int started;
	float gravity[3];

	if (ragdoll_world.built && ragdoll_world.generation == ragdoll_generation &&
		ragdoll_world.structure == global_structure_bsp_index && physics_jolt_exists())
	{
		return TRUE;
	}
	/* (one that could not be made - no memory to spare - is not tried again
	before the next map, revert or structure) */
	if (ragdoll_world_failed.generation == ragdoll_generation &&
		ragdoll_world_failed.structure == global_structure_bsp_index)
	{
		return FALSE;
	}
	/* (same map and game state, only the structure BSP changed on a loading
	zone: swap the static level mesh and breakable panes in place without
	tearing down the Jolt PhysicsSystem or worker pool; the new BSP's BVH
	builds off-thread in physics_jolt_add_mesh or hits the per-BSP cache) */
	if (ragdoll_world.built && ragdoll_world.generation == ragdoll_generation && physics_jolt_exists())
	{
		short slot, pane;

		started = ragdoll_now();
		for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
		{
			if (ragdolls[slot].state == _ragdoll_awake)
				ragdoll_sleep(&ragdolls[slot], "structure switch");
		}
		if (ragdoll_world.level_body != NONE)
		{
			physics_jolt_remove_body(ragdoll_world.level_body);
			ragdoll_world.level_body = NONE;
		}
		for (pane = 0; pane < ragdoll_world.pane_count; pane++)
		{
			if (ragdoll_world.panes[pane] != NONE)
			{
				physics_jolt_remove_body(ragdoll_world.panes[pane]);
				ragdoll_world.panes[pane] = NONE;
			}
		}
		ragdoll_world.pane_count = 0;
		ragdoll_level_mesh();
		ragdoll_world_vehicles(FALSE);
		ragdoll_world_machines(FALSE);
		physics_jolt_optimize();
		{
			struct physics_jolt_stats stats;

			physics_jolt_get_stats(&stats);
			platform_log("ragdolls: structure switch world: %ld triangles (structure %d and %ld scenery), %d panes, "
				"%d bodies, swapped in %.1f ms, %.2f MB", ragdoll_world.level_triangles, (int)ragdoll_world.structure,
				ragdoll_world.level_scenery, (int)ragdoll_world.pane_count, stats.bodies, ragdoll_ms_since(started),
				(double)stats.bytes_now / 1048576.0);
		}
		return TRUE;
	}
	started = ragdoll_now();
	ragdoll_world_release();
	gravity[0] = gravity[1] = 0.f;
	gravity[2] = -global_gravity * RAGDOLL_JOLT_METRES * TICKS_PER_SECOND * TICKS_PER_SECOND;
	/* (the level and its panes, the vehicles and machines' parts, and a dozen
	ragdolls' bodies) */
	if (!physics_jolt_create(RAGDOLL_WORLD_PANES + RAGDOLL_WORLD_VEHICLES + RAGDOLL_WORLD_MACHINE_PARTS +
		RAGDOLL_SLOTS * RAGDOLL_MAXIMUM_BODIES + 8, gravity))
	{
		ragdoll_world_failed.generation = ragdoll_generation;
		ragdoll_world_failed.structure = global_structure_bsp_index;
		platform_log("ragdolls: no world for this level (no memory to spare): its dead bodies lie as the game lays them");
		return FALSE;
	}
	ragdoll_world.built = TRUE;
	ragdoll_world.generation = ragdoll_generation;
	ragdoll_level_mesh();
	ragdoll_world_vehicles(FALSE);
	ragdoll_world_machines(FALSE);
	physics_jolt_optimize();
	{
		struct physics_jolt_stats stats;

		physics_jolt_get_stats(&stats);
		platform_log("ragdolls: the level's world: %ld triangles (structure %d and %ld scenery), %d panes, %d bodies, "
			"made in %.1f ms, %.2f MB", ragdoll_world.level_triangles, (int)ragdoll_world.structure,
			ragdoll_world.level_scenery, (int)ragdoll_world.pane_count, stats.bodies, ragdoll_ms_since(started),
			(double)stats.bytes_now / 1048576.0);
	}
	return TRUE;
}

/* whether this game state's world is there, its vehicles kept up each tick
(ragdoll_world_vehicles) */
static boolean ragdoll_world_kept_up(
	void)
{
	return ragdoll_world.built && ragdoll_world.generation == ragdoll_generation && physics_jolt_exists();
}

/* a tick with a ragdoll awake, before the step: what moves in the world
where the game has it, the broken panes gone */
static void ragdoll_world_update(
	void)
{
	short index;

	for (index = 0; index < ragdoll_world.pane_count; index++)
	{
		if (ragdoll_world.panes[index] != NONE && !breakable_surface_extant(index))
		{
			physics_jolt_remove_body(ragdoll_world.panes[index]);
			ragdoll_world.panes[index] = NONE;
		}
	}
	ragdoll_world_vehicles(TRUE);
	ragdoll_world_machines(TRUE);
}

/* ---------- impulses */

static struct ragdoll_damage_note const *ragdoll_note_find(
	long object_index)
{
	struct ragdoll_damage_note const *found = NULL;
	short index;

	for (index = 0; index < RAGDOLL_DAMAGE_NOTES; index++)
	{
		struct ragdoll_damage_note const *note = &ragdoll_notes[index];

		if (note->object_index == object_index && ragdoll_ticks - note->tick <= RAGDOLL_NOTE_TICKS &&
			(!found || note->tick >= found->tick))
		{
			found = note;
		}
	}
	return found;
}

/* a body's motion changed by speed (world units a tick) along direction */
static void ragdoll_push(
	struct ragdoll_particle *particle,
	real_vector3d const *direction,
	real speed)
{
	real per_step = MIN(speed, RAGDOLL_MELEE_MAXIMUM) / RAGDOLL_SUBSTEPS;

	particle->previous.x -= direction->i * per_step;
	particle->previous.y -= direction->j * per_step;
	particle->previous.z -= direction->k * per_step;
}

/* a blow's pushes on a ragdoll's parts, less remove_fraction of their mean by
mass (previous: each part's before them): at 1.0 a blow bends the body without
shifting its centre of mass (for fresh deaths and explosions moved by
ragdoll_follow); at < 1.0 on an already-dead corpse it keeps a share of the
translational kick so bullets visibly twitch and roll a resting body */
static void ragdoll_pushes_relative(
	struct ragdoll *ragdoll,
	real_point3d const *previous,
	real remove_fraction)
{
	struct ragdoll_rig const *rig = &ragdoll_rigs[ragdoll - ragdolls];
	real_vector3d mean = { 0.f, 0.f, 0.f };
	real mass = 0.f;
	short index;

	if (!(remove_fraction > 0.f))
		return;
	for (index = 0; index < ragdoll->particle_count; index++)
	{
		struct ragdoll_particle const *particle = &ragdoll->particles[index];
		real part = index < rig->body_count && rig->bodies[index].mass > 0.f ? rig->bodies[index].mass : 1.f;

		mean.i += part * (previous[index].x - particle->previous.x);
		mean.j += part * (previous[index].y - particle->previous.y);
		mean.k += part * (previous[index].z - particle->previous.z);
		mass += part;
	}
	if (!(mass > 0.f))
		return;
	for (index = 0; index < ragdoll->particle_count; index++)
	{
		struct ragdoll_particle *particle = &ragdoll->particles[index];

		particle->previous.x += (mean.i / mass) * remove_fraction;
		particle->previous.y += (mean.j / mass) * remove_fraction;
		particle->previous.z += (mean.k / mass) * remove_fraction;
	}
}

/* resolve the rig body struck by a damage note: exact hit node_index /
headshot first, falling back to the body nearest the blow's ray */
static short ragdoll_find_hit_body(
	struct ragdoll const *ragdoll,
	struct object_datum const *object,
	struct ragdoll_damage_note const *note)
{
	struct ragdoll_rig const *rig = &ragdoll_rigs[ragdoll - ragdolls];
	short nearest = NONE;
	real nearest_distance = REAL_MAX;
	short index;

	if (note->headshot)
	{
		for (index = 0; index < ragdoll->particle_count && index < rig->body_count; index++)
		{
			if (ragdoll_name_has(rig->bodies[index].node_name, "head"))
				return index;
		}
	}
	if (note->node_index != NONE && object)
	{
		struct object_definition const *definition = object_definition_get(object->definition_index);
		struct collision_model const *collision = definition && definition->object.collision_model.index != NONE ?
			collision_model_definition_get(definition->object.collision_model.index) : NULL;
		struct model const *model = definition && definition->object.model.index != NONE ?
			model_definition_get(definition->object.model.index) : NULL;

		if (collision && VALID_INDEX(note->node_index, collision->nodes.count))
		{
			char const *hit_name = TAG_BLOCK_GET_ELEMENT(&collision->nodes, note->node_index,
				struct collision_node)->name;

			for (index = 0; index < ragdoll->particle_count && index < rig->body_count; index++)
			{
				if (ragdoll_same_name(rig->bodies[index].node_name, hit_name, sizeof(rig->bodies[index].node_name)))
					return index;
			}
			for (index = 0; model && index < ragdoll->node_count && index < model->nodes.count; index++)
			{
				if (ragdoll_same_name(TAG_BLOCK_GET_ELEMENT(&model->nodes, index, struct model_node)->name,
					hit_name, TAG_STRING_LENGTH))
				{
					short cur = index;

					while (cur != NONE)
					{
						if (ragdoll->node_particle[cur] >= 0)
							return ragdoll->node_particle[cur];
						cur = ragdoll->node_parent[cur];
					}
					break;
				}
			}
		}
	}
	for (index = 0; index < ragdoll->particle_count; index++)
	{
		real_vector3d to;
		real along, distance_squared;

		ragdoll_between(&note->origin, &ragdoll->particles[index].position, &to);
		along = ragdoll_dot(&to, &note->direction);
		distance_squared = ragdoll_dot(&to, &to) - along * along;
		if (distance_squared < nearest_distance)
		{
			nearest_distance = distance_squared;
			nearest = index;
		}
	}
	return nearest;
}

/* add an angular velocity kick (rad/s) into spin, clamped to maximum */
static void ragdoll_add_spin(
	float spin[3],
	real_vector3d const *add,
	real maximum)
{
	real_vector3d total;
	real length;

	total.i = spin[0] + add->i;
	total.j = spin[1] + add->j;
	total.k = spin[2] + add->k;
	length = ragdoll_length(&total);
	if (length > maximum && length > 1e-6f)
	{
		real scale = maximum / length;

		total.i *= scale;
		total.j *= scale;
		total.k *= scale;
	}
	spin[0] = total.i;
	spin[1] = total.j;
	spin[2] = total.k;
}

/* a blow: an explosion throws each part from its centre, the nearest the
most, a little upward, and injects off-center cartwheeling spin; a headshot
snaps the head back while buckling the knees; a melee blow or a shot pushes
the struck body and its neighbours half as much. Only the body bent: the
pushes are relative (ragdoll_pushes_relative), the whole body moving only as
the game throws it */
static void ragdoll_apply_note(
	struct ragdoll *ragdoll,
	struct object_datum const *object,
	struct ragdoll_damage_note const *note)
{
	real_point3d previous[RAGDOLL_MAXIMUM_PARTICLES];
	short index;

	for (index = 0; index < ragdoll->particle_count; index++)
		previous[index] = ragdoll->particles[index].previous;
	if (note->explosion)
	{
		real nearest = REAL_MAX, farthest = 0.f;
		real_point3d com = { 0.f, 0.f, 0.f };
		real_vector3d blast_dir, tumble_axis, up_vec;
		real tumble_strength;

		for (index = 0; index < ragdoll->particle_count; index++)
		{
			real distance = ragdoll_distance(&note->origin, &ragdoll->particles[index].position);

			nearest = MIN(nearest, distance);
			farthest = MAX(farthest, distance);
			com.x += ragdoll->particles[index].position.x / ragdoll->particle_count;
			com.y += ragdoll->particles[index].position.y / ragdoll->particle_count;
			com.z += ragdoll->particles[index].position.z / ragdoll->particle_count;
		}
		ragdoll_between(&note->origin, &com, &blast_dir);
		if (ragdoll_normalize(&blast_dir) < 1e-5f)
			blast_dir = note->direction;
		up_vec = *global_up3d;
		ragdoll_cross(&up_vec, &blast_dir, &tumble_axis);
		if (ragdoll_normalize(&tumble_axis) < 1e-5f)
		{
			tumble_axis.i = 1.f;
			tumble_axis.j = tumble_axis.k = 0.f;
		}
		/* (blast below pelvis flips feet over head; blast above pitches forward) */
		tumble_strength = PIN(note->speed * 22.f, 2.f, 9.5f) * (note->origin.z <= com.z ? -1.f : 1.f);
		for (index = 0; index < ragdoll->particle_count; index++)
		{
			struct ragdoll_particle *particle = &ragdoll->particles[index];
			real_vector3d push, limb_offset, blast_push, spin_kick;
			real distance = ragdoll_distance(&note->origin, &particle->position);
			real near = farthest > nearest ? 1.f - (distance - nearest) / (farthest - nearest) : 1.f;
			real speed = MIN(note->speed, RAGDOLL_MELEE_MAXIMUM) * (0.3f + 0.7f * near);

			ragdoll_between(&note->origin, &particle->position, &push);
			if (ragdoll_normalize(&push) < 1e-5f)
				push = note->direction;
			push.k += 0.25f;
			ragdoll_normalize(&push);
			ragdoll_push(particle, &push, speed);
			/* (off-center cartwheel angular spin: cross(limb_offset, blast_push)) */
			ragdoll_between(&com, &particle->position, &limb_offset);
			limb_offset.i *= RAGDOLL_JOLT_METRES;
			limb_offset.j *= RAGDOLL_JOLT_METRES;
			limb_offset.k *= RAGDOLL_JOLT_METRES;
			blast_push.i = push.i * speed * RAGDOLL_JOLT_METRES * TICKS_PER_SECOND;
			blast_push.j = push.j * speed * RAGDOLL_JOLT_METRES * TICKS_PER_SECOND;
			blast_push.k = push.k * speed * RAGDOLL_JOLT_METRES * TICKS_PER_SECOND;
			ragdoll_cross(&limb_offset, &blast_push, &spin_kick);
			spin_kick.i = spin_kick.i * 0.45f + tumble_axis.i * tumble_strength;
			spin_kick.j = spin_kick.j * 0.45f + tumble_axis.j * tumble_strength;
			spin_kick.k = spin_kick.k * 0.45f + tumble_axis.k * tumble_strength;
			ragdoll_add_spin(ragdoll->spin[index], &spin_kick, 14.f);
		}
	}
	else
	{
		short nearest = ragdoll_find_hit_body(ragdoll, object, note);
		real max_push = note->melee || note->hit_count > 1 || note->headshot ?
			RAGDOLL_MELEE_MAXIMUM : RAGDOLL_MAXIMUM_IMPULSE;
		real min_push = note->melee ? RAGDOLL_MELEE_SPEED :
			note->headshot ? RAGDOLL_SHOT_SPEED * 1.8f : RAGDOLL_SHOT_SPEED;
		real speed = MIN(MAX(note->speed, min_push), max_push);
		real_vector3d direction = note->direction;
		real_vector3d snap_axis;

		if (nearest == NONE)
			return;
		if (ragdoll->jolt != NONE && !note->melee && note->hit_count > 1)
			speed /= (real)note->hit_count;
		if (note->melee)
		{
			direction.k += 0.3f;
			ragdoll_normalize(&direction);
		}
		else if (note->headshot)
		{
			direction.k += 0.12f;
			ragdoll_normalize(&direction);
		}
		/* (shooting downward into a resting corpse: lift slightly so floor
		friction does not swallow the bullet impulse) */
		if (ragdoll->jolt != NONE && direction.k < 0.25f)
		{
			direction.k = 0.25f;
			ragdoll_normalize(&direction);
		}
		ragdoll_push(&ragdoll->particles[nearest], &direction, speed);
		for (index = 0; index < ragdoll->particle_count; index++)
		{
			if (ragdoll->particles[index].parent == nearest || ragdoll->particles[nearest].parent == index)
				ragdoll_push(&ragdoll->particles[index], &direction, speed * (note->headshot ? 0.35f : 0.5f));
		}
		/* (headshot: snap head backward with angular kick while letting the
		pelvis/knees drop straight underneath) */
		ragdoll_cross(global_up3d, &direction, &snap_axis);
		if (ragdoll_normalize(&snap_axis) > 1e-5f)
		{
			real spin_mag = note->headshot ? 11.f : note->melee ? 6.f : 3.5f;
			real_vector3d kick;

			kick.i = snap_axis.i * spin_mag;
			kick.j = snap_axis.j * spin_mag;
			kick.k = snap_axis.k * spin_mag;
			ragdoll_add_spin(ragdoll->spin[nearest], &kick, 14.f);
		}
		if (note->headshot && ragdoll->particle_count > 0)
		{
			real_vector3d down = { 0.f, 0.f, -1.f };

			ragdoll_push(&ragdoll->particles[0], &down, 0.015f);
		}
	}
	ragdoll_pushes_relative(ragdoll, previous, ragdoll->jolt != NONE && !note->explosion ? 0.45f : 1.f);
}

/* ---------- Jolt's ragdoll */

static void ragdoll_jolt_release(
	struct ragdoll *ragdoll)
{
	if (ragdoll->jolt != NONE && ragdoll->jolt_generation == physics_jolt_generation())
		physics_jolt_rig_destroy(ragdoll->jolt);
	ragdoll->jolt = NONE;
}

static void ragdoll_copy(real const *in, float *out, int count, float scale)
{
	int c;

	for (c = 0; c < count; c++)
		out[c] = in[c] * scale;
}

/* the rig's bodies made in Jolt's world, each moving as its body moves
(its motion since previous) */
static boolean ragdoll_jolt_start(
	struct ragdoll *ragdoll,
	struct ragdoll_rig const *rig)
{
	static struct physics_jolt_rig_body bodies[RAGDOLL_MAXIMUM_BODIES];
	static float points[3 * RAGDOLL_RIG_POOL];
	struct physics_jolt_rig_options options;
	short index;

	memset(bodies, 0, sizeof(bodies));
	for (index = 0; index < rig->body_count; index++)
	{
		struct ragdoll_rig_body const *body = &rig->bodies[index];
		struct physics_jolt_rig_body *out = &bodies[index];
		struct ragdoll_particle const *particle = &ragdoll->particles[index];
		real_matrix4x3 const *node = &ragdoll->local[particle->node_index];

		out->parent = body->parent;
		out->joint = body->joint;
		ragdoll_jolt_metres(&node->position, out->position);
		ragdoll_jolt_quaternion(&node->forward, &node->up, out->rotation);
		memcpy(ragdoll->rig_turn[index], out->rotation, sizeof(ragdoll->rig_turn[index]));
		memcpy(ragdoll->prev_turn[index], out->rotation, sizeof(ragdoll->prev_turn[index]));
		out->velocity[0] = (particle->position.x - particle->previous.x) * RAGDOLL_JOLT_SPEED;
		out->velocity[1] = (particle->position.y - particle->previous.y) * RAGDOLL_JOLT_SPEED;
		out->velocity[2] = (particle->position.z - particle->previous.z) * RAGDOLL_JOLT_SPEED;
		memcpy(out->angular_velocity, ragdoll->spin[index], sizeof(out->angular_velocity));
		ragdoll_copy(body->half, out->half, 3, RAGDOLL_JOLT_METRES);
		ragdoll_copy(body->box_centre, out->box_centre, 3, RAGDOLL_JOLT_METRES);
		out->box_rotation[3] = 1.f;
		out->mass = body->mass;
		out->friction = body->friction;
		out->restitution = body->restitution;
		out->linear_damping = body->linear_damping;
		out->angular_damping = body->angular_damping;
		ragdoll_copy(body->parent_axes, out->parent_axes, 6, 1.f);
		ragdoll_copy(body->axes, out->axes, 6, 1.f);
		ragdoll_copy(body->limits, out->limits, 6, 1.f);
		out->joint_friction = body->joint_friction * RAGDOLL_JOLT_METRES * RAGDOLL_JOLT_METRES;
		/* (continuous collision for every part: a foot that passed into a
		rock's lip stayed there) */
		out->linear_cast = TRUE;
		if (body->hull_count >= 4 && body->hull_first + body->hull_count <= RAGDOLL_RIG_POOL)
		{
			ragdoll_copy(&rig->points[body->hull_first][0], points + 3 * body->hull_first, 3 * body->hull_count,
				RAGDOLL_JOLT_METRES);
			out->points = points + 3 * body->hull_first;
			out->point_count = body->hull_count;
		}
	}
	/* (its joints and parts solved with ten velocity and three position
	iterations) */
	options.velocity_steps = 10;
	options.position_steps = 3;
	ragdoll->jolt = physics_jolt_rig_create(bodies, rig->body_count, &options);
	ragdoll->jolt_generation = physics_jolt_generation();
	return ragdoll->jolt != NONE;
}

/* a blow to a ragdoll: what it gave its bodies (their motion since before)
their velocities, the ragdoll awake */
static void ragdoll_jolt_kick(
	struct ragdoll *ragdoll,
	real_point3d const *before)
{
	float velocities[RAGDOLL_MAXIMUM_PARTICLES * 3];
	boolean any = FALSE;
	short index;

	if (ragdoll->jolt == NONE || ragdoll->jolt_generation != physics_jolt_generation())
		return;
	physics_jolt_rig_set_active(ragdoll->jolt, TRUE);
	for (index = 0; index < ragdoll->particle_count; index++)
	{
		struct ragdoll_particle *particle = &ragdoll->particles[index];
		float *velocity = &velocities[3 * index];

		velocity[0] = (before[index].x - particle->previous.x) * RAGDOLL_JOLT_SPEED;
		velocity[1] = (before[index].y - particle->previous.y) * RAGDOLL_JOLT_SPEED;
		velocity[2] = (before[index].z - particle->previous.z) * RAGDOLL_JOLT_SPEED;
		particle->previous = particle->position;
		if (velocity[0] != 0.f || velocity[1] != 0.f || velocity[2] != 0.f)
			any = TRUE;
	}
	if (any)
		physics_jolt_rig_add_velocities(ragdoll->jolt, velocities, ragdoll->particle_count, FALSE);
}

/* localized rotational snap/twist on a struck body of an already-dead ragdoll
(pelvis/torso hits use a lighter drive weight so root linear kick is kept) */
static void ragdoll_jolt_kick_torque(
	struct ragdoll *ragdoll,
	short hit_body,
	struct ragdoll_damage_note const *note)
{
	struct ragdoll_rig const *rig = &ragdoll_rigs[ragdoll - ragdolls];
	float pos[3], q[4], goal[4];
	real_vector3d offset, axis;
	real angle, s, c, dq[4], len;

	if (ragdoll->jolt == NONE || ragdoll->jolt_generation != physics_jolt_generation() ||
		hit_body < 0 || hit_body >= ragdoll->particle_count)
	{
		return;
	}
	physics_jolt_rig_get_body(ragdoll->jolt, hit_body, pos, q);
	if (note->headshot || (hit_body < rig->body_count && ragdoll_name_has(rig->bodies[hit_body].node_name, "head")))
	{
		ragdoll_cross(global_up3d, &note->direction, &axis);
	}
	else
	{
		ragdoll_between(&ragdoll->particles[hit_body].position, &note->origin, &offset);
		ragdoll_cross(&offset, &note->direction, &axis);
		if (ragdoll_length(&axis) < 1e-4f)
			ragdoll_cross(global_up3d, &note->direction, &axis);
	}
	if (ragdoll_normalize(&axis) < 1e-5f)
		return;
	angle = PIN((note->headshot ? 0.35f : 0.22f) + note->speed * 1.8f, 0.25f, 0.55f);
	s = (real)sin(0.5 * angle);
	c = (real)cos(0.5 * angle);
	dq[0] = axis.i * s;
	dq[1] = axis.j * s;
	dq[2] = axis.k * s;
	dq[3] = c;
	/* (goal = dq * q, xyzw) */
	goal[0] = (float)(dq[3] * q[0] + dq[0] * q[3] + dq[1] * q[2] - dq[2] * q[1]);
	goal[1] = (float)(dq[3] * q[1] - dq[0] * q[2] + dq[1] * q[3] + dq[2] * q[0]);
	goal[2] = (float)(dq[3] * q[2] + dq[0] * q[1] - dq[1] * q[0] + dq[2] * q[3]);
	goal[3] = (float)(dq[3] * q[3] - dq[0] * q[0] - dq[1] * q[1] - dq[2] * q[2]);
	len = (real)sqrt(goal[0] * goal[0] + goal[1] * goal[1] + goal[2] * goal[2] + goal[3] * goal[3]);
	if (len > 1e-6f)
	{
		goal[0] /= len;
		goal[1] /= len;
		goal[2] /= len;
		goal[3] /= len;
		physics_jolt_rig_drive(ragdoll->jolt, hit_body, pos, goal, 1.f / TICKS_PER_SECOND,
			hit_body == 0 ? 0.55f : 0.85f);
	}
}

/* the pose drawn: each body's node where Jolt has the body and turned as it
has turned since the death, each child body drawn where its joint holds it
on its parent (no drawn bone ever changes length, whatever the solver
leaves between two bodies a step), the other nodes carried by their
parents; and the sphere about it */
static void ragdoll_pose_make(
	struct ragdoll *ragdoll)
{
	real_point3d drawn[RAGDOLL_MAXIMUM_PARTICLES];
	real_point3d low, high;
	short index;

	for (index = 0; index < ragdoll->particle_count; index++)
	{
		struct ragdoll_particle const *particle = &ragdoll->particles[index];

		drawn[index] = particle->position;
		if (particle->parent != NONE && particle->parent < index)
		{
			struct ragdoll_particle const *parent = &ragdoll->particles[particle->parent];
			real_vector3d offset, turned;

			ragdoll_between(&parent->start, &particle->start, &offset);
			ragdoll_rotate(&parent->delta, &offset, &turned);
			drawn[index] = drawn[particle->parent];
			ragdoll_move(&drawn[index], &turned, 1.f);
		}
	}
	for (index = 0; index < ragdoll->node_count; index++)
	{
		short node_index = ragdoll->node_order[index];
		short p = ragdoll->node_particle[node_index];
		real_matrix4x3 *pose = &ragdoll->pose[node_index];

		if (p >= 0)
		{
			struct ragdoll_particle const *particle = &ragdoll->particles[p];
			real_matrix4x3 const *death = &ragdoll->local[node_index];

			pose->scale = death->scale;
			ragdoll_rotate(&particle->delta, &death->forward, &pose->forward);
			ragdoll_rotate(&particle->delta, &death->left, &pose->left);
			ragdoll_rotate(&particle->delta, &death->up, &pose->up);
			pose->position = drawn[p];
		}
		else if (ragdoll->node_parent[node_index] != NONE)
			matrix4x3_multiply(&ragdoll->pose[ragdoll->node_parent[node_index]], &ragdoll->local[node_index], pose);
	}
	low = high = ragdoll->pose[0].position;
	for (index = 1; index < ragdoll->node_count; index++)
	{
		real_point3d const *p = &ragdoll->pose[index].position;

		low.x = MIN(low.x, p->x);
		low.y = MIN(low.y, p->y);
		low.z = MIN(low.z, p->z);
		high.x = MAX(high.x, p->x);
		high.y = MAX(high.y, p->y);
		high.z = MAX(high.z, p->z);
	}
	ragdoll->center.x = 0.5f * (low.x + high.x);
	ragdoll->center.y = 0.5f * (low.y + high.y);
	ragdoll->center.z = 0.5f * (low.z + high.z);
	ragdoll->radius = 0.5f * ragdoll_distance(&low, &high) + RAGDOLL_SPHERE_MARGIN;
	{
		struct location location;
		short prev_cluster = ragdoll->drawn_cluster;

		scenario_location_from_point(&location, &ragdoll->center);
		/* (on convex sloped terrain like beach dunes/hills, the splayed AABB
		midpoint can dip slightly beneath the BSP triangle; probe upward along +Z
		and lift center+radius together so visibility cluster and lighting never
		flicker to NONE/underground while keeping every node inside the sphere) */
		if (location.cluster_index == NONE)
		{
			static real const lifts[2] = { 0.08f, 0.20f };
			short l;

			for (l = 0; l < 2 && location.cluster_index == NONE; l++)
			{
				real_point3d probe = ragdoll->center;

				probe.z += lifts[l];
				scenario_location_from_point(&location, &probe);
				if (location.cluster_index != NONE)
				{
					ragdoll->center = probe;
					ragdoll->radius += lifts[l];
				}
			}
		}
		if (location.cluster_index == NONE)
		{
			real_point3d probes[3];
			short p_idx;

			probes[0] = ragdoll->pose[0].position;
			probes[1] = ragdoll->pose[0].position;
			probes[1].z += 0.08f;
			probes[2].x = ragdoll->center.x;
			probes[2].y = ragdoll->center.y;
			probes[2].z = high.z + 0.04f;
			for (p_idx = 0; p_idx < 3 && location.cluster_index == NONE; p_idx++)
				scenario_location_from_point(&location, &probes[p_idx]);
		}
		if (location.cluster_index != NONE)
			ragdoll->drawn_cluster = location.cluster_index;
		else if (prev_cluster == NONE)
		{
			struct object_datum const *obj = object_try_and_get(ragdoll->object_index);

			if (obj && obj->object.location.cluster_index != NONE)
				ragdoll->drawn_cluster = obj->object.location.cluster_index;
		}
	}
}

/* ---------- slots */

static void ragdoll_release(
	short slot,
	short reason)
{
	struct ragdoll *ragdoll = &ragdolls[slot];
	long absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(ragdoll->object_index);

	if (ragdoll->state == _ragdoll_free)
		return;
	if (ragdolls_debug())
	{
		platform_log("ragdolls: %08lx (%s) let go: %s (%ld ticks, %s)", (unsigned long)ragdoll->object_index,
			reason == _ragdoll_released_map ? "-" : ragdoll_object_name(ragdoll->object_index),
			ragdoll_release_names[reason], ragdoll->age, ragdoll->state == _ragdoll_awake ? "awake" : "asleep");
	}
	if (VALID_INDEX(absolute_index, MAXIMUM_OBJECTS_PER_MAP) && ragdoll_slot_by_object[absolute_index] == slot + 1)
		ragdoll_slot_by_object[absolute_index] = 0;
	ragdoll_jolt_release(ragdoll);
	ragdoll->state = _ragdoll_free;
	ragdoll->object_index = NONE;
	if (ragdoll_kept_count > 0)
		ragdoll_kept_count--;
	ragdoll_stats.released[reason]++;
}

static void ragdoll_sleep(
	struct ragdoll *ragdoll,
	char const *why)
{
	ragdoll->state = _ragdoll_asleep;
	ragdoll_stats.slept++;
	if (ragdoll->jolt != NONE && ragdoll->jolt_generation == physics_jolt_generation())
		physics_jolt_rig_set_active(ragdoll->jolt, FALSE);
	if (ragdolls_debug())
	{
		platform_log("ragdolls: %08lx (%s) asleep: %s (%ld ticks) at %.3f %.3f %.3f", (unsigned long)ragdoll->object_index,
			ragdoll_object_name(ragdoll->object_index), why, ragdoll->age, (double)ragdoll->center.x,
			(double)ragdoll->center.y, (double)ragdoll->center.z);
	}
}

static struct ragdoll *ragdoll_of_object(
	long object_index)
{
	long absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(object_index);
	short slot;

	if (object_index == NONE || !VALID_INDEX(absolute_index, MAXIMUM_OBJECTS_PER_MAP))
		return NULL;
	slot = ragdoll_slot_by_object[absolute_index];
	if (!slot)
		return NULL;
	if (ragdolls[slot - 1].object_index != object_index || ragdolls[slot - 1].state == _ragdoll_free ||
		ragdolls[slot - 1].generation != ragdoll_generation)
	{
		return NULL;
	}
	return &ragdolls[slot - 1];
}

/* a slot for a new ragdoll: a free one, else the one asleep and not drawn
for longest (the oldest of them), else the oldest asleep, else the oldest */
static short ragdoll_slot_new(
	void)
{
	short slot, chosen = NONE;
	short pass;

	for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
	{
		if (ragdolls[slot].state == _ragdoll_free)
			return slot;
	}
	for (pass = 0; pass < 3 && chosen == NONE; pass++)
	{
		for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
		{
			struct ragdoll *ragdoll = &ragdolls[slot];

			if (pass < 2 && ragdoll->state != _ragdoll_asleep)
				continue;
			if (pass == 0 && ragdoll_frames - ragdoll->drawn_frame < RAGDOLL_UNSEEN_FRAMES)
				continue;
			if (chosen == NONE || ragdoll->started < ragdolls[chosen].started)
				chosen = slot;
		}
	}
	if (chosen != NONE)
		ragdoll_release(chosen, _ragdoll_released_replaced);
	return chosen;
}

/* a part's spin as a pose's node turned from before to now in a tick
(radians a second, the world's axes), no faster than a ragdoll's start */
static void ragdoll_spin(
	real_matrix4x3 const *before,
	real_matrix4x3 const *now,
	float spin[3])
{
	float a[4], b[4], turn[4];
	real length, angle;

	spin[0] = spin[1] = spin[2] = 0.f;
	ragdoll_jolt_quaternion(&before->forward, &before->up, a);
	ragdoll_jolt_quaternion(&now->forward, &now->up, b);
	/* (now times before's inverse) */
	turn[0] = b[3] * -a[0] + b[0] * a[3] + b[1] * -a[2] - b[2] * -a[1];
	turn[1] = b[3] * -a[1] - b[0] * -a[2] + b[1] * a[3] + b[2] * -a[0];
	turn[2] = b[3] * -a[2] + b[0] * -a[1] - b[1] * -a[0] + b[2] * a[3];
	turn[3] = b[3] * a[3] - b[0] * -a[0] - b[1] * -a[1] - b[2] * -a[2];
	if (turn[3] < 0.f)
	{
		turn[0] = -turn[0];
		turn[1] = -turn[1];
		turn[2] = -turn[2];
		turn[3] = -turn[3];
	}
	length = (real)sqrt(turn[0] * turn[0] + turn[1] * turn[1] + turn[2] * turn[2]);
	if (!(length > 1e-6f) || !(length < 2.f))
		return;
	angle = 2.f * (real)atan2(length, turn[3]) * TICKS_PER_SECOND;
	angle = MIN(angle, RAGDOLL_ANIMATED_SPIN);
	spin[0] = turn[0] / length * angle;
	spin[1] = turn[1] / length * angle;
	spin[2] = turn[2] / length * angle;
}

/* a body whose pose is to be a ragdoll's from now (FALSE: none made): from
its pose now, moving as the game threw it, the blow that killed it adding
to that; or, from a death animation that played a tick at least (from),
from its pose the tick before, each part moving and turning as the
animation moved it, so that this tick's step lands it on the pose the game
has now */
/* the vehicle a body that a vehicle's hit killed was struck by: the
nearest whose bounding sphere reaches it (NULL: none) */
static struct object_datum const *ragdoll_hit_vehicle(
	struct object_datum const *object)
{
	struct object_iterator iterator;
	struct object_datum *vehicle;
	struct object_datum const *nearest = NULL;
	real nearest_distance = REAL_MAX;

	object_iterator_new(&iterator, _object_mask_vehicle, 0);
	while ((vehicle = (struct object_datum *)object_iterator_next(&iterator)) != NULL)
	{
		real distance = ragdoll_distance(&vehicle->object.bounding_sphere_center, &object->object.bounding_sphere_center);

		if (distance < vehicle->object.bounding_sphere_radius + object->object.bounding_sphere_radius + 0.5f &&
			distance < nearest_distance)
		{
			nearest_distance = distance;
			nearest = vehicle;
		}
	}
	return nearest;
}

static boolean ragdoll_start(
	long object_index,
	struct object_datum *object,
	struct ragdoll_pending const *from)
{
	struct ragdoll_damage_note const *note = ragdoll_note_find(object_index);
	long absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(object_index);
	real_matrix4x3 const *live = (real_matrix4x3 const *)object_header_block_get(object_index,
		&object->object.node_matrices);
	short node_count = (short)(object->object.node_matrices.size / (short)sizeof(real_matrix4x3));
	boolean animated = from && from->have_previous && from->node_count == node_count;
	boolean same_animation = animated && from->previous_animation == object->object.animation.state.index;
	struct ragdoll *ragdoll;
	struct ragdoll_rig *rig;
	short slot;
	short index;
	real_vector3d velocity = object->object.translational_velocity;
	unsigned int started = ragdoll_now();
	boolean made;
	/* (a vehicle's hit: the vehicle that struck it) */
	struct object_datum const *struck_by = from && from->handoff == _ragdoll_handoff_vehicle ?
		ragdoll_hit_vehicle(object) : NULL;
	real struck_low = REAL_MAX, struck_high = -REAL_MAX;

	if (!VALID_INDEX(absolute_index, MAXIMUM_OBJECTS_PER_MAP) || ragdoll_of_object(object_index) || !ragdoll_world_ready())
		return FALSE;
	slot = ragdoll_slot_new();
	if (slot == NONE)
		return FALSE;
	ragdoll = &ragdolls[slot];
	rig = &ragdoll_rigs[slot];
	/* (one that took over from the death animation: the blow that killed
	it was long before, and its throw is in the animation; a vehicle's hit:
	the body moving as the game threw it, the vehicle's hull, moving as the
	vehicle moves, the rest of the blow) */
	if (from && (RAGDOLL_HANDOFF_ANIMATED(from->handoff) || from->handoff == _ragdoll_handoff_vehicle))
		note = NULL;
	/* (a body whose root its pose leaves in solid structure - a grunt dead
	against a wall -: try a small 3-6 cm nudge upward or along velocity / away
	from facing before giving up) */
	{
		real_vector3d nudge = { 0.f, 0.f, 0.f };
		boolean have_nudge = FALSE;

		ragdoll_start_pose = animated ? from->previous : NULL;
		made = ragdoll_build(ragdoll, object_index, object);
		if (made && collision_test_point(RAGDOLL_SOLID_FLAGS, &ragdoll->particles[0].position, NONE))
		{
			real_vector3d back, vdir;
			real_vector3d candidates[9];
			short c;

			back.i = -object->object.forward.i;
			back.j = -object->object.forward.j;
			back.k = 0.f;
			if (ragdoll_normalize(&back) < 1e-5f)
				back = *global_forward3d;
			vdir = velocity;
			if (!ragdoll_finite((real_point3d const *)&vdir) || ragdoll_normalize(&vdir) < 1e-5f)
				vdir = back;
			candidates[0].i = 0.f, candidates[0].j = 0.f, candidates[0].k = 0.01f;
			candidates[1].i = 0.f, candidates[1].j = 0.f, candidates[1].k = 0.02f;
			candidates[2].i = back.i * 0.015f, candidates[2].j = back.j * 0.015f, candidates[2].k = 0.f;
			candidates[3].i = back.i * 0.02f, candidates[3].j = back.j * 0.02f, candidates[3].k = 0.f;
			candidates[4].i = vdir.i * 0.015f, candidates[4].j = vdir.j * 0.015f, candidates[4].k = vdir.k * 0.015f;
			candidates[5].i = -vdir.i * 0.015f, candidates[5].j = -vdir.j * 0.015f, candidates[5].k = -vdir.k * 0.015f;
			candidates[6].i = -back.i * 0.015f, candidates[6].j = -back.j * 0.015f, candidates[6].k = 0.f;
			candidates[7].i = back.i * 0.015f, candidates[7].j = back.j * 0.015f, candidates[7].k = 0.01f;
			candidates[8].i = vdir.i * 0.015f, candidates[8].j = vdir.j * 0.015f, candidates[8].k = 0.01f;
			made = FALSE;
			for (c = 0; c < (short)NUMBEROF(candidates); c++)
			{
				real_point3d probe = ragdoll->particles[0].position;

				ragdoll_move(&probe, &candidates[c], 1.f);
				if (ragdoll_finite(&probe) && !collision_test_point(RAGDOLL_SOLID_FLAGS, &probe, NONE))
				{
					nudge = candidates[c];
					have_nudge = TRUE;
					made = TRUE;
					break;
				}
			}
		}
		if (made)
			made = ragdoll_rig_build(ragdoll, object, rig) && ragdoll_rig_particles(ragdoll, rig, object);
		ragdoll_start_pose = NULL;
		if (made && have_nudge)
		{
			for (index = 0; index < ragdoll->particle_count; index++)
			{
				ragdoll_move(&ragdoll->particles[index].position, &nudge, 1.f);
				ragdoll_move(&ragdoll->particles[index].previous, &nudge, 1.f);
				ragdoll_move(&ragdoll->particles[index].start, &nudge, 1.f);
			}
			for (index = 0; index < ragdoll->node_count; index++)
			{
				if (ragdoll->node_particle[index] >= 0 || ragdoll->node_parent[index] == NONE)
					ragdoll_move(&ragdoll->local[index].position, &nudge, 1.f);
				ragdoll_move(&ragdoll->pose[index].position, &nudge, 1.f);
			}
		}
	}
	if (made)
	{
		/* (the body's own motion, as the game threw it: the ragdoll goes
		where the game's body goes, ragdoll_follow) */
		if (!ragdoll_finite((real_point3d const *)&velocity))
			velocity = *global_zero_vector3d;
		/* (from the tick before but another animation now - landed, its
		airborne death over -: the whole body moving as it last moved) */
		if (animated && !same_animation)
		{
			real speed = ragdoll_length(&from->motion);

			velocity = speed > RAGDOLL_ANIMATED_SPEED ? *global_zero_vector3d : from->motion;
			if (speed > RAGDOLL_ANIMATED_SPEED)
			{
				velocity.i = from->motion.i * RAGDOLL_ANIMATED_SPEED / speed;
				velocity.j = from->motion.j * RAGDOLL_ANIMATED_SPEED / speed;
				velocity.k = from->motion.k * RAGDOLL_ANIMATED_SPEED / speed;
			}
		}
		/* (the body's height as it is struck) */
		for (index = 0; index < ragdoll->particle_count; index++)
		{
			struck_low = MIN(struck_low, ragdoll->particles[index].position.z);
			struck_high = MAX(struck_high, ragdoll->particles[index].position.z);
		}
		for (index = 0; index < ragdoll->particle_count; index++)
		{
			struct ragdoll_particle *particle = &ragdoll->particles[index];
			short node_index = particle->node_index;
			real_vector3d moved = velocity;

			/* (from the death animation: each part as it moved from the tick
			before to now, and turned) */
			if (same_animation)
			{
				real speed;

				ragdoll_between(&from->previous[node_index].position, &live[node_index].position, &moved);
				speed = ragdoll_length(&moved);
				if (!(speed <= RAGDOLL_ANIMATED_SPEED))
				{
					real scale = speed > RAGDOLL_ANIMATED_SPEED ? RAGDOLL_ANIMATED_SPEED / speed : 0.f;

					moved.i *= scale;
					moved.j *= scale;
					moved.k *= scale;
				}
				ragdoll_spin(&from->previous[node_index], &live[node_index], ragdoll->spin[index]);
			}
			/* (a vehicle's hit: not the game's throw, which flings the body
			ahead faster than the vehicle, clear of its hull. The parts the
			bumper meets - the body's lowest RAGDOLL_STRUCK_SHARE, its legs -
			move as the vehicle moves where they are, the rest stays where it
			was: the legs swept from under the body, which turns over onto
			the vehicle's ramp (ragdoll_vehicle_ramp), up it and over) */
			if (struck_by)
			{
				real_vector3d arm, turn;

				moved = *global_zero_vector3d;
				if (particle->position.z < struck_low + RAGDOLL_STRUCK_SHARE * (struck_high - struck_low))
				{
					ragdoll_between(&struck_by->object.position, &particle->position, &arm);
					ragdoll_cross(&struck_by->object.angular_velocity, &arm, &turn);
					moved.i = struck_by->object.translational_velocity.i + turn.i;
					moved.j = struck_by->object.translational_velocity.j + turn.j;
					moved.k = struck_by->object.translational_velocity.k + turn.k;
				}
			}
			particle->previous.x = particle->position.x - moved.i / RAGDOLL_SUBSTEPS;
			particle->previous.y = particle->position.y - moved.j / RAGDOLL_SUBSTEPS;
			particle->previous.z = particle->position.z - moved.k / RAGDOLL_SUBSTEPS;
		}
		if (note)
			ragdoll_apply_note(ragdoll, object, note);
		made = ragdoll_jolt_start(ragdoll, rig);
	}
	if (!made)
	{
		memset(ragdoll, 0, sizeof(*ragdoll));
		ragdoll->state = _ragdoll_free;
		ragdoll->object_index = NONE;
		ragdoll->jolt = NONE;
		ragdoll_stats.rejected++;
		if (ragdolls_debug())
			platform_log("ragdolls: %08lx (%s) no ragdoll: no body to make one of", (unsigned long)object_index,
				ragdoll_object_name(object_index));
		return FALSE;
	}
	ragdoll->generation = ragdoll_generation;
	ragdoll->state = _ragdoll_awake;
	ragdoll->drive_ticks = animated && RAGDOLL_HANDOFF_ANIMATED(from->handoff) ? RAGDOLL_DRIVE_TICKS : 0;
	ragdoll->started = ragdoll->woken = ++ragdoll_sequence;
	ragdoll->body = object->object.position;
	ragdoll->started_tick = ragdoll_ticks;
	ragdoll->struck = from && from->handoff == _ragdoll_handoff_vehicle;
	ragdoll->game_root = live[ragdoll->particles[0].node_index].position;
	ragdoll->game_velocity = object->object.translational_velocity;
	ragdoll->blow = FALSE;
	ragdoll->rest_ticks = 0;
	ragdoll->settle_ticks = 0;
	ragdoll->settle_anchored = FALSE;
	ragdoll->drawn_cluster = NONE;
	ragdoll->impact_sound_cooldown = 0;
	ragdoll->root_velocity = object->object.translational_velocity;
	ragdoll->last_damage_hit_tick = 0;
	ragdoll->last_ray_tick = 0;
	ragdoll->ray_hits_this_tick = 0;
	ragdoll->last_blast_tick = 0;
	ragdoll->recent_blast_ms = 0.f;
	ragdoll->drawn_frame = ragdoll_frames;
	ragdoll_pose_make(ragdoll);
	ragdoll_slot_by_object[absolute_index] = (unsigned char)(slot + 1);
	ragdoll_kept_count++;
	ragdoll_stats.started++;
	ragdoll_stats.start_ms += ragdoll_ms_since(started);
	if (ragdolls_debug())
	{
		platform_log("ragdolls: %08lx (%s) started in slot %d: %d bodies; %s %.3f wu/tick; %s%s",
			(unsigned long)object_index, ragdoll_object_name(object_index), (int)slot, (int)ragdoll->particle_count,
			note ? (note->vehicle ? "a vehicle's hit" : note->explosion ? "an explosion" : note->melee ? "a melee blow" :
			"a blow") : from && from->handoff == _ragdoll_handoff_vehicle ? "a vehicle's hull" : "no blow",
			note ? (double)note->speed : 0.0, !animated ? "from its pose now" :
			same_animation ? "from its death animation's last tick, moving as it moved" :
			"from its pose the tick before, moving as it last moved",
			ragdoll->drive_ticks ? ", pulled toward the animation" : "");
	}
	return TRUE;
}

/* local-only body impact thud audio via sound_new_impulse (verified in
source/sound/sound_manager.c: uses its own sound_random_seed and non-game-state
sound_data, never touches game_state or global_random_seed) */
static void ragdoll_impact_sound(
	struct ragdoll *ragdoll,
	struct object_datum *object,
	real_vector3d const *v_now)
{
	real_vector3d dv;
	real dv_ms;
	struct biped_definition const *biped_def;
	struct material_effects_definition const *mat_effects;
	struct material_effect const *effect;
	struct material_effect_material const *mat;
	struct collision_result collision;
	real_point3d start;
	real_vector3d ray;
	short material_type;
	long sound_tag = NONE;

	dv.i = v_now->i - ragdoll->root_velocity.i;
	dv.j = v_now->j - ragdoll->root_velocity.j;
	dv.k = v_now->k - ragdoll->root_velocity.k;
	ragdoll->root_velocity = *v_now;
	if (ragdoll->impact_sound_cooldown > 0)
		ragdoll->impact_sound_cooldown--;
	if (ragdolls_dedicated() || ragdoll->age < 3 || ragdoll->blow || ragdoll->impact_sound_cooldown > 0)
		return;
	dv_ms = ragdoll_length(&dv) * RAGDOLL_JOLT_METRES * TICKS_PER_SECOND;
	if (!(dv_ms >= RAGDOLL_IMPACT_SOUND_SPEED))
		return;
	biped_def = biped_definition_get(object->definition_index);
	if (!biped_def || biped_def->biped.material_effects.index == NONE)
		return;
	start = ragdoll->particles[0].position;
	start.z += 0.08f;
	ray.i = 0.f;
	ray.j = 0.f;
	ray.k = -0.35f;
	if (!collision_test_vector(RAGDOLL_SOLID_FLAGS, &start, &ray, NONE, &collision))
		return;
	mat_effects = material_effects_definition_get(biped_def->biped.material_effects.index);
	if (!mat_effects || RAGDOLL_MATERIAL_EFFECT_JUMP_LAND >= mat_effects->effects.count)
		return;
	effect = TAG_BLOCK_GET_ELEMENT(&mat_effects->effects, RAGDOLL_MATERIAL_EFFECT_JUMP_LAND, struct material_effect);
	if (effect->materials.count <= 0)
		return;
	material_type = scenario_location_water_depth(&collision.location, &collision.point) > 0.f ?
		RAGDOLL_MATERIAL_UNDERWATER : collision.material_type;
	if (material_type >= 0 && material_type < effect->materials.count)
	{
		mat = TAG_BLOCK_GET_ELEMENT(&effect->materials, material_type, struct material_effect_material);
		sound_tag = mat->sound.index;
	}
	if (sound_tag == NONE)
	{
		mat = TAG_BLOCK_GET_ELEMENT(&effect->materials, 0, struct material_effect_material);
		sound_tag = mat->sound.index;
	}
	if (sound_tag != NONE)
	{
		struct sound_definition const *sound_def = sound_definition_get(sound_tag);

		if (sound_def &&
			sound_def->sound_class != _sound_class_scripted_dialog_to_player &&
			sound_def->sound_class != _sound_class_scripted_dialog_to_other &&
			sound_def->sound_class != _sound_class_scripted_dialog_force_unspatialized)
		{
			struct ragdoll_sound_source source;
			real_vector3d forward = collision.plane.n;

			memset(&source, 0, sizeof(source));
			if (ragdoll_normalize(&forward) < 1e-5f)
				forward = *global_up3d;
			source.spatialization_mode = 1; /* _sound_spatialization_mode_absolute */
			source.scale = PIN((dv_ms - 2.0f) / 8.0f, 0.2f, 1.0f);
			source.gain = PIN(0.35f + (dv_ms - 2.5f) * 0.08f, 0.35f, 0.9f);
			source.location.position = collision.point;
			source.location.forward = forward;
			source.location.translational_velocity = *global_zero_vector3d;
			source.location.game_location = collision.location;
			sound_new_impulse(sound_tag, (struct sound_source *)&source, NONE, NULL, NULL, 0);
			ragdoll->impact_sound_cooldown = RAGDOLL_IMPACT_SOUND_COOLDOWN;
		}
	}
}

/* a tick of an awake ragdoll: its bodies where Jolt has them, the pose;
FALSE: let go (why in reason) */
static boolean ragdoll_step(
	struct ragdoll *ragdoll,
	struct object_datum *object,
	short *reason)
{
	real_matrix4x3 const *live = (real_matrix4x3 const *)object_header_block_get(ragdoll->object_index,
		&object->object.node_matrices);
	real_matrix4x3 saved_pose[RAGDOLL_MAXIMUM_NODES];
	real_point3d saved_center;
	real saved_radius;
	short saved_cluster;
	float positions[RAGDOLL_MAXIMUM_PARTICLES * 3];
	float rotations[RAGDOLL_MAXIMUM_PARTICLES * 4];
	real_vector3d root_v;
	real most = 0.f, most_rot = 0.f, most_drift = 0.f, most_drawn = 0.f;
	short index;

	if (ragdoll->jolt == NONE || ragdoll->jolt_generation != physics_jolt_generation())
	{
		*reason = _ragdoll_released_map;
		return FALSE;
	}
	memcpy(saved_pose, ragdoll->pose, (size_t)ragdoll->node_count * sizeof(real_matrix4x3));
	saved_center = ragdoll->center;
	saved_radius = ragdoll->radius;
	saved_cluster = ragdoll->drawn_cluster;
	physics_jolt_rig_get_poses(ragdoll->jolt, positions, rotations, ragdoll->particle_count);
	for (index = 0; index < ragdoll->particle_count; index++)
	{
		struct ragdoll_particle *particle = &ragdoll->particles[index];
		float const *position = &positions[3 * index];
		float const *q = &rotations[4 * index];
		float const *o = ragdoll->rig_turn[index];
		float const *prev_q = ragdoll->prev_turn[index];
		float x = -o[0], y = -o[1], z = -o[2], w = o[3];
		real qn[4], qlen, dot, rot_delta, wijk[4], wlen;

		particle->previous = particle->position;
		particle->position.x = position[0] / RAGDOLL_JOLT_METRES;
		particle->position.y = position[1] / RAGDOLL_JOLT_METRES;
		particle->position.z = position[2] / RAGDOLL_JOLT_METRES;
		if (!ragdoll_finite(&particle->position))
		{
			*reason = _ragdoll_released_not_a_number;
			return FALSE;
		}
		qlen = (real)sqrt((double)q[0] * q[0] + (double)q[1] * q[1] + (double)q[2] * q[2] + (double)q[3] * q[3]);
		if (!(qlen > 1e-6f))
		{
			*reason = _ragdoll_released_not_a_number;
			return FALSE;
		}
		qn[0] = (real)q[0] / qlen;
		qn[1] = (real)q[1] / qlen;
		qn[2] = (real)q[2] / qlen;
		qn[3] = (real)q[3] / qlen;
		dot = qn[0] * prev_q[0] + qn[1] * prev_q[1] + qn[2] * prev_q[2] + qn[3] * prev_q[3];
		if (dot < 0.f)
			dot = -dot;
		rot_delta = 1.f - MIN(dot, 1.f);
		most_rot = MAX(most_rot, rot_delta);
		ragdoll->prev_turn[index][0] = (float)qn[0];
		ragdoll->prev_turn[index][1] = (float)qn[1];
		ragdoll->prev_turn[index][2] = (float)qn[2];
		ragdoll->prev_turn[index][3] = (float)qn[3];
		most = MAX(most, ragdoll_distance(&particle->previous, &particle->position));
		if (ragdoll->settle_anchored)
			most_drift = MAX(most_drift, ragdoll_distance(&ragdoll->settle_anchor[index], &particle->position));
		/* (its turn since the death: now times the death's inverse, normalized
		so basis_is_rotation in render_interpolation.c never fails on drift) */
		wijk[0] = qn[3] * w - qn[0] * x - qn[1] * y - qn[2] * z;
		wijk[1] = qn[3] * x + qn[0] * w + qn[1] * z - qn[2] * y;
		wijk[2] = qn[3] * y - qn[0] * z + qn[1] * w + qn[2] * x;
		wijk[3] = qn[3] * z + qn[0] * y - qn[1] * x + qn[2] * w;
		wlen = (real)sqrt((double)wijk[0] * wijk[0] + (double)wijk[1] * wijk[1] + (double)wijk[2] * wijk[2] +
			(double)wijk[3] * wijk[3]);
		if (wlen > 1e-6f)
		{
			wijk[0] /= wlen;
			wijk[1] /= wlen;
			wijk[2] /= wlen;
			wijk[3] /= wlen;
		}
		else
			wijk[0] = 1.f, wijk[1] = wijk[2] = wijk[3] = 0.f;
		ragdoll_rotation_from_quaternion(wijk, &particle->delta);
	}
	if (ragdoll_distance(&ragdoll->particles[0].position, &live[ragdoll->particles[0].node_index].position) >
		RAGDOLL_TETHER)
	{
		*reason = _ragdoll_released_far;
		return FALSE;
	}
	/* (net-displacement settling window: detects in-place slope chatter where
	individual joints bounce >1.5 mm/tick against angled terrain triangles while
	making <1.8 cm net progress over 0.6 s, without interrupting true downhill slides) */
	if (!ragdoll->settle_anchored || ragdoll->drive_ticks > 0 || ragdoll->blow ||
		most >= RAGDOLL_SETTLE_STEP || most_rot >= RAGDOLL_SETTLE_ANGLE || most_drift >= RAGDOLL_SETTLE_DRIFT)
	{
		for (index = 0; index < ragdoll->particle_count; index++)
			ragdoll->settle_anchor[index] = ragdoll->particles[index].position;
		ragdoll->settle_anchored = TRUE;
		ragdoll->settle_ticks = 0;
	}
	else
		ragdoll->settle_ticks++;
	ragdoll_pose_make(ragdoll);
	for (index = 0; index < ragdoll->node_count; index++)
		most_drawn = MAX(most_drawn, ragdoll_distance(&saved_pose[index].position, &ragdoll->pose[index].position));
	/* (visual micro-chatter deadband while settling on slopes: hold the pose
	bit-identical when every bone moved less than 1.7 mm and <1.4 deg so limbs
	and RT skinning do not visibly flicker during final contact settling) */
	if (ragdoll->age >= RAGDOLL_SLEEP_AGE / 2 && ragdoll->settle_ticks >= 4 && ragdoll->drive_ticks <= 0 &&
		!ragdoll->blow && most_drawn < RAGDOLL_POSE_DEADBAND && most_rot < 0.00008f && saved_cluster != NONE)
	{
		memcpy(ragdoll->pose, saved_pose, (size_t)ragdoll->node_count * sizeof(real_matrix4x3));
		ragdoll->center = saved_center;
		ragdoll->radius = saved_radius;
		ragdoll->drawn_cluster = saved_cluster;
	}
	ragdoll_between(&ragdoll->particles[0].previous, &ragdoll->particles[0].position, &root_v);
	ragdoll_impact_sound(ragdoll, object, &root_v);
	/* (debug.ragdolls 2: a vehicle's hit's first three seconds, the body
	against the nearest vehicle) */
	if (ragdoll->struck && ragdoll->age < 3 * TICKS_PER_SECOND && ragdolls_debug() >= 2)
	{
		struct object_iterator vehicles;
		struct object_datum *vehicle, *nearest = NULL;
		real low = REAL_MAX, high = -REAL_MAX, nearest_distance = REAL_MAX;

		for (index = 0; index < ragdoll->particle_count; index++)
		{
			low = MIN(low, ragdoll->particles[index].position.z);
			high = MAX(high, ragdoll->particles[index].position.z);
		}
		object_iterator_new(&vehicles, _object_mask_vehicle, 0);
		while ((vehicle = (struct object_datum *)object_iterator_next(&vehicles)) != NULL)
		{
			real distance = ragdoll_distance(&vehicle->object.position, &ragdoll->particles[0].position);

			if (distance < nearest_distance)
			{
				nearest_distance = distance;
				nearest = vehicle;
			}
		}
		platform_log("ragdolls: %08lx struck, tick %d: root %.2f %.2f %.2f, parts %.2f to %.2f high, moved %.3f; "
			"vehicle %.2f %.2f %.2f moving %.3f", (unsigned long)ragdoll->object_index, (int)ragdoll->age,
			(double)ragdoll->particles[0].position.x, (double)ragdoll->particles[0].position.y,
			(double)ragdoll->particles[0].position.z, (double)low, (double)high, (double)most,
			nearest ? (double)nearest->object.position.x : 0.0, nearest ? (double)nearest->object.position.y : 0.0,
			nearest ? (double)nearest->object.position.z : 0.0,
			nearest ? (double)ragdoll_length(&nearest->object.translational_velocity) : 0.0);
	}
	ragdoll->body = object->object.position;
	ragdoll->age++;
	ragdoll->awake_ticks++;
	/* (Jolt's sleep, or ours: no part moved 1.5 mm a tick for half a second, or
	trapped in in-place slope chatter with <1.8 cm net drift over 0.6 s) */
	ragdoll->still_ticks = (most < RAGDOLL_STILL && most_drawn < RAGDOLL_STILL_DRAWN && most_rot < 0.00015f) ?
		ragdoll->still_ticks + 1 : 0;
	if (!physics_jolt_rig_active(ragdoll->jolt))
		ragdoll_sleep(ragdoll, "at rest (jolt)");
	else if (ragdoll->still_ticks >= RAGDOLL_SLEEP_TICKS && ragdoll->age >= RAGDOLL_SLEEP_AGE)
		ragdoll_sleep(ragdoll, "at rest (still)");
	else if (ragdoll->settle_ticks >= RAGDOLL_SETTLE_TICKS && ragdoll->age >= RAGDOLL_SLEEP_AGE)
		ragdoll_sleep(ragdoll, "at rest (settled)");
	else if (ragdoll->awake_ticks >= RAGDOLL_AWAKE_TICKS)
		ragdoll_sleep(ragdoll, "awake too long");
	return TRUE;
}

/* (debug.ragdolls 2) how far a ragdoll's root is from its body's root node,
where the game has the body: a line a tick while it is awake, a second while
it sleeps */
static void ragdoll_log_apart(
	struct ragdoll const *ragdoll,
	struct object_datum *object)
{
	real_matrix4x3 const *live = (real_matrix4x3 const *)object_header_block_get(ragdoll->object_index,
		&object->object.node_matrices);
	real_point3d const *root = &ragdoll->particles[0].position;
	real_point3d const *body = &live[ragdoll->particles[0].node_index].position;
	real dx = body->x - root->x, dy = body->y - root->y;

	if (ragdolls_debug() < 2 || (ragdoll->state != _ragdoll_awake && ragdoll_ticks % TICKS_PER_SECOND != 0))
		return;
	platform_log("ragdolls: %08lx apart, tick %lu, %s: root %.3f %.3f %.3f, the body's %.3f %.3f %.3f: %.3f m, "
		"%.3f m across", (unsigned long)ragdoll->object_index, ragdoll_ticks, ragdoll->state == _ragdoll_awake ?
		"awake" : "asleep", (double)root->x, (double)root->y, (double)root->z, (double)body->x, (double)body->y,
		(double)body->z, (double)(ragdoll_distance(root, body) * RAGDOLL_JOLT_METRES),
		sqrt((double)(dx * dx + dy * dy)) * RAGDOLL_JOLT_METRES);
}

/* the body a ragdoll is of, while it is still a dead body (NULL: let go, why
in reason) */
static struct object_datum *ragdoll_body(
	struct ragdoll const *ragdoll,
	short *reason)
{
	struct object_datum *object = object_try_and_get(ragdoll->object_index);
	struct unit_datum const *unit = (struct unit_datum const *)object;

	if (!object || object->object.type != _object_type_biped)
	{
		*reason = _ragdoll_released_gone;
		return NULL;
	}
	if (!TEST_FLAG(object->object.damage_flags, _object_dead_bit) || unit->unit.feign_death_timer > 0)
	{
		*reason = _ragdoll_released_alive;
		return NULL;
	}
	if (object->object.parent_object_index != NONE)
	{
		*reason = _ragdoll_released_attached;
		return NULL;
	}
	if (object->object.node_matrices.size / (short)sizeof(real_matrix4x3) != ragdoll->node_count)
	{
		*reason = _ragdoll_released_changed;
		return NULL;
	}
	return object;
}

/* an awake ragdoll that may be put to sleep for a new one: one awake a
second at least and nearly at rest (not one still falling, frozen in the
air), the stillest of them; NONE: none */
static short ragdoll_room(
	void)
{
	short slot, chosen = NONE;

	for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
	{
		struct ragdoll const *ragdoll = &ragdolls[slot];

		if (ragdoll->state != _ragdoll_awake || ragdoll->awake_ticks < RAGDOLL_ROOM_TICKS ||
			ragdoll->still_ticks < RAGDOLL_ROOM_STILL_TICKS)
		{
			continue;
		}
		if (chosen == NONE || ragdoll->still_ticks > ragdolls[chosen].still_ticks ||
			(ragdoll->still_ticks == ragdolls[chosen].still_ticks && ragdoll->woken < ragdolls[chosen].woken))
		{
			chosen = slot;
		}
	}
	return chosen;
}

static short ragdoll_count_awake(
	void)
{
	short slot, count = 0;

	for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
		count += ragdolls[slot].state == _ragdoll_awake;
	return count;
}

/* oldest / quietest awake ragdoll other than exclude_slot, put to sleep when a
player shoots or blasts a settled corpse at the active budget */
static short ragdoll_evict_awake(
	short exclude_slot)
{
	short slot, chosen = NONE;

	for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
	{
		struct ragdoll const *ragdoll = &ragdolls[slot];

		if (slot == exclude_slot || ragdoll->state != _ragdoll_awake)
			continue;
		if (chosen == NONE || ragdoll->still_ticks > ragdolls[chosen].still_ticks ||
			(ragdoll->still_ticks == ragdolls[chosen].still_ticks && ragdoll->woken < ragdolls[chosen].woken))
		{
			chosen = slot;
		}
	}
	return chosen;
}

/* guarantee room under RAGDOLL_ACTIVE before waking keep_slot by sleeping the
oldest / quietest other active ragdoll instead of dropping the new wake */
static void ragdoll_make_room_for_wake(
	short keep_slot)
{
	short slot, awake_others = 0;

	for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
	{
		if (slot != keep_slot && ragdolls[slot].state == _ragdoll_awake)
			awake_others++;
	}
	while (awake_others >= RAGDOLL_ACTIVE)
	{
		short victim = ragdoll_evict_awake(keep_slot);

		if (victim == NONE)
			break;
		ragdoll_sleep(&ragdolls[victim], "made room (woken)");
		awake_others--;
	}
}

/* ---------- the death animation */

/* the death animation the body plays (NULL: none, or not that now); in_the_air:
its airborne death too */
static struct animation const *ragdoll_death_animation(
	struct object_datum *object,
	boolean in_the_air)
{
	struct unit_datum const *unit = (struct unit_datum const *)object;
	struct animation_graph const *graph;
	short index = object->object.animation.state.index;

	if ((unit->unit.animation.state != _unit_state_dying &&
		(!in_the_air || unit->unit.animation.state != _unit_state_dying_airborne)) ||
		object->object.animation.animation_graph_index == NONE)
	{
		return NULL;
	}
	graph = animation_graph_definition_get(object->object.animation.animation_graph_index);
	if (!graph || !VALID_INDEX(index, graph->animations.count))
		return NULL;
	return TAG_BLOCK_GET_ELEMENT(&graph->animations, index, struct animation);
}

/* the joints of a body's upper body (its head, neck, spine and arms; with
whole_body its pelvis and legs too), at most RAGDOLL_IMPACT_NODES */
static short ragdoll_impact_nodes(
	struct object_datum *object,
	short node_count,
	short *nodes,
	boolean whole_body)
{
	static char const *const parts[] = { "head", "neck", "spine", "clavicle", "upperarm", "forearm", "hand",
		"pelvis", "thigh", "calf", "horselink", "foot" };
	short part_count = whole_body ? (short)NUMBEROF(parts) : 7;
	struct object_definition *definition = object_definition_get(object->definition_index);
	struct model const *model = definition && definition->object.model.index != NONE ?
		model_definition_get(definition->object.model.index) : NULL;
	short count = 0, node, part;

	if (!model)
		return 0;
	for (node = 0; node < node_count && node < model->nodes.count && count < RAGDOLL_IMPACT_NODES; node++)
	{
		char const *name = TAG_BLOCK_GET_ELEMENT(&model->nodes, node, struct model_node)->name;

		if (ragdoll_node_excluded(name))
			continue;
		for (part = 0; part < part_count; part++)
		{
			if (ragdoll_name_has(name, parts[part]))
			{
				nodes[count++] = node;
				break;
			}
		}
	}
	return count;
}

/* how far a pose's trunk (its root node to its head) leans from upright,
radians (0: no head) */
static real ragdoll_lean(
	real_matrix4x3 const *pose,
	short head_node)
{
	real_vector3d trunk;
	real length;

	if (head_node == NONE)
		return 0.f;
	ragdoll_between(&pose[0].position, &pose[head_node].position, &trunk);
	length = ragdoll_length(&trunk);
	if (!(length > 1e-4f))
		return 0.f;
	return (real)acos(PIN(trunk.k / length, -1.f, 1.f));
}

/* the body's pose now kept as the tick before's (its death animation
playing) */
static void ragdoll_keep_previous(
	struct ragdoll_pending *pending,
	struct object_datum *object,
	real_matrix4x3 const *live,
	short node_count)
{
	short index;

	if (!pending->have_previous)
	{
		struct object_definition *definition = object_definition_get(object->definition_index);
		struct model const *model = definition && definition->object.model.index != NONE ?
			model_definition_get(definition->object.model.index) : NULL;

		pending->head_node = NONE;
		for (index = 1; model && index < node_count && index < model->nodes.count; index++)
		{
			if (ragdoll_name_has(TAG_BLOCK_GET_ELEMENT(&model->nodes, index, struct model_node)->name, "head"))
			{
				pending->head_node = index;
				break;
			}
		}
		pending->lean = ragdoll_lean(live, pending->head_node);
	}
	if (pending->have_previous && pending->node_count == node_count)
		ragdoll_between(&pending->previous[0].position, &live[0].position, &pending->motion);
	else
		pending->motion = *global_zero_vector3d;
	memcpy(pending->previous, live, node_count * sizeof(real_matrix4x3));
	pending->node_count = node_count;
	pending->previous_animation = object->object.animation.state.index;
	pending->have_previous = TRUE;
}

/* whether any of the watched joints (pending->impact_nodes, found the first
time) would pass into the level the next tick, moving on as it moved since
the tick before */
static boolean ragdoll_meets_level(
	struct ragdoll_pending *pending,
	struct object_datum *object,
	real_matrix4x3 const *live,
	short node_count)
{
	short index;

	if (!pending->have_previous || pending->node_count != node_count)
		return FALSE;
	if (pending->impact_count == NONE)
		pending->impact_count = ragdoll_impact_nodes(object, node_count, pending->impact_nodes, pending->flying);
	for (index = 0; index < pending->impact_count; index++)
	{
		short node = pending->impact_nodes[index];
		real_point3d ahead = live[node].position;
		real_vector3d moved;

		ragdoll_between(&pending->previous[node].position, &live[node].position, &moved);
		ragdoll_move(&ahead, &moved, 1.f);
		if (ragdoll_finite(&ahead) &&
			!collision_test_point(RAGDOLL_SOLID_FLAGS, &live[node].position, NONE) &&
			collision_test_point(RAGDOLL_SOLID_FLAGS, &ahead, NONE))
		{
			return TRUE;
		}
	}
	return FALSE;
}

/* whether a body thrown (or dead in the air) may fly on the game's path with
its airborne death playing: its biped has one, and it is in the air or
leaving the ground */
static boolean ragdoll_may_fly(
	struct object_datum *object)
{
	struct unit_datum const *unit = (struct unit_datum const *)object;
	struct biped_datum const *biped = (struct biped_datum const *)object;

	if (object->object.parent_object_index != NONE ||
		TEST_FLAG(biped_definition_get(object->definition_index)->biped.flags, _biped_has_no_dying_airborne_bit))
	{
		return FALSE;
	}
	return unit->unit.animation.state == _unit_state_dying_airborne ||
		TEST_FLAG(biped->biped.flags, _biped_airborne_bit) ||
		object->object.translational_velocity.k > RAGDOLL_LIFT;
}

/* a tick of a body flying (ragdoll_may_fly): its ragdoll due as it meets the
level in the air, when the game lands it, or, the game playing no airborne
death a few ticks on, as the blow's (NONE: not yet) */
static short ragdoll_flight(
	struct ragdoll_pending *pending,
	struct object_datum *object,
	real_matrix4x3 const *live,
	short node_count)
{
	struct unit_datum const *unit = (struct unit_datum const *)object;
	struct biped_datum const *biped = (struct biped_datum const *)object;
	char state = unit->unit.animation.state;

	if (TEST_FLAG(biped->biped.flags, _biped_limp_body_physics_active_bit))
		return _ragdoll_handoff_animation_over;
	/* (high-impulse explosions: hand off after 2 ticks of airborne lift so
	the ragdoll cartwheels dynamically through the air instead of staying
	locked in the stiff airborne-dead animation) */
	if (pending->cartwheel && ragdoll_ticks - pending->flight_tick >= RAGDOLL_CARTWHEEL_TICKS)
		return _ragdoll_handoff_explosion;
	if (state == _unit_state_dying_airborne)
	{
		pending->flew = TRUE;
		if (ragdoll_ticks - pending->flight_tick >= RAGDOLL_FLIGHT_TICKS_MOST)
			return _ragdoll_handoff_time;
		/* (any joint about to meet the ground or a wall) */
		if (pending->previous_animation == object->object.animation.state.index &&
			ragdoll_meets_level(pending, object, live, node_count))
		{
			return _ragdoll_handoff_impact;
		}
		return NONE;
	}
	/* (the game landed it: its "landing-dead" would play now) */
	if (pending->flew)
		return _ragdoll_handoff_landed;
	if (state != _unit_state_dying)
		return _ragdoll_handoff_animation_over;
	/* (the game plays the airborne death after three ticks in the air: none
	by now, none at all, or the body never left the ground) */
	if (ragdoll_ticks - pending->flight_tick >= RAGDOLL_LIFT_TICKS)
	{
		return TEST_FLAG(biped->biped.flags, _biped_airborne_bit) ? _ragdoll_handoff_no_airborne_animation :
			pending->blow;
	}
	return NONE;
}

/* a tick of a body that died and has no ragdoll yet: whether its ragdoll is
due now and why (pending->handoff), else its pose kept for the start */
static void ragdoll_watch(
	struct ragdoll_pending *pending,
	struct object_datum *object)
{
	struct unit_datum const *unit = (struct unit_datum const *)object;
	struct biped_datum const *biped = (struct biped_datum const *)object;
	struct ragdoll_damage_note const *note = ragdoll_note_find(pending->object_index);
	real_matrix4x3 const *live = (real_matrix4x3 const *)object_header_block_get(pending->object_index,
		&object->object.node_matrices);
	short node_count = (short)(object->object.node_matrices.size / (short)sizeof(real_matrix4x3));
	struct animation const *animation = ragdoll_death_animation(object, pending->flying);
	short frame = object->object.animation.state.frame_index;
	short handoff = NONE;
	short blow = !note ? NONE : note->vehicle ? _ragdoll_handoff_vehicle : note->explosion ? _ragdoll_handoff_explosion :
		note->melee ? _ragdoll_handoff_melee : note->headshot ? _ragdoll_handoff_headshot :
		note->speed > RAGDOLL_BIG_BLOW ? _ragdoll_handoff_blow : NONE;

	if (node_count < 1 || node_count > RAGDOLL_MAXIMUM_NODES)
		handoff = _ragdoll_handoff_no_animation;
	/* (a vehicle's hit: limp the tick of the hit, the vehicle's hull in the
	world moving as the vehicle moves, so the body is struck by it - over
	the hood, or off the side - rather than flown clear of it on the game's
	path first) */
	else if (blow == _ragdoll_handoff_vehicle && !pending->flying && object->object.parent_object_index == NONE)
		handoff = _ragdoll_handoff_vehicle;
	/* (headshot kill: immediate ragdoll collapse so the head snaps back and
	the knees buckle under gravity) */
	else if (blow == _ragdoll_handoff_headshot && !pending->flying && object->object.parent_object_index == NONE)
		handoff = _ragdoll_handoff_headshot;
	else if (pending->flying)
		handoff = ragdoll_flight(pending, object, live, node_count);
	/* (a big blow, or a death in the air: flying, its airborne death
	playing, where the body is thrown into the air and has one; else limp
	at once) */
	else if (blow != NONE || unit->unit.animation.state == _unit_state_dying_airborne)
	{
		if (ragdoll_may_fly(object))
		{
			pending->flying = TRUE;
			pending->flew = FALSE;
			pending->cartwheel = note && note->explosion &&
				(note->speed >= RAGDOLL_CARTWHEEL_EXPLOSION ||
				ragdoll_length(&object->object.translational_velocity) >= RAGDOLL_CARTWHEEL_LAUNCH);
			pending->blow = blow != NONE ? blow : _ragdoll_handoff_airborne;
			pending->flight_tick = ragdoll_ticks;
			/* (all its joints watched for the ground or a wall) */
			pending->impact_count = NONE;
			if (ragdolls_debug())
			{
				platform_log("ragdolls: %08lx (%s) thrown (%s, rising %.1f m/s): flying%s",
					(unsigned long)pending->object_index, ragdoll_object_name(pending->object_index),
					ragdoll_handoff_names[pending->blow], (double)(object->object.translational_velocity.k *
					RAGDOLL_JOLT_METRES * TICKS_PER_SECOND),
					pending->cartwheel ? " (mid-air cartwheel)" : ", its airborne death playing");
			}
			animation = ragdoll_death_animation(object, TRUE);
		}
		else
			handoff = blow != NONE ? blow : _ragdoll_handoff_airborne;
	}
	else if (object->object.parent_object_index != NONE)
		handoff = _ragdoll_handoff_seat;
	else if (TEST_FLAG(biped->biped.flags, _biped_limp_body_physics_active_bit))
		handoff = _ragdoll_handoff_animation_over;
	else if (!animation || animation->frame_count < 2)
	{
		/* (its death animation over, or none picked a few ticks on) */
		if (pending->have_previous)
			handoff = _ragdoll_handoff_animation_over;
		else if (ragdoll_ticks - pending->tick >= RAGDOLL_ANIMATION_WAIT_TICKS)
			handoff = _ragdoll_handoff_no_animation;
	}
	else if (pending->have_previous)
	{
		short key = animation->private_key_frame_index;

		if (frame >= animation->frame_count - 1)
			handoff = _ragdoll_handoff_animation_over;
		else if (key > 0 && key < animation->frame_count && frame >= key)
			handoff = _ragdoll_handoff_key_frame;
		else if (ragdoll_lean(live, pending->head_node) - pending->lean > RAGDOLL_HANDOFF_LEAN)
			handoff = _ragdoll_handoff_fallen;
		else if (frame >= (short)(animation->frame_count * RAGDOLL_HANDOFF_FRACTION))
			handoff = _ragdoll_handoff_time;
		/* (its head, spine or arms about to pass into the level: a fall into
		a wall, or onto the ground) */
		else if (ragdoll_meets_level(pending, object, live, node_count))
			handoff = _ragdoll_handoff_impact;
	}
	if (handoff == NONE)
	{
		if (animation && animation->frame_count >= 2)
			ragdoll_keep_previous(pending, object, live, node_count);
		return;
	}
	pending->handoff = handoff;
	pending->due_tick = ragdoll_ticks;
	ragdoll_stats.handoffs[handoff]++;
	if (ragdolls_debug())
	{
		platform_log("ragdolls: %08lx (%s) due %lu ticks after its death: %s (%s, frame %d of %d, key frame %d; "
			"moving %.1f m/s)", (unsigned long)pending->object_index, ragdoll_object_name(pending->object_index),
			ragdoll_ticks - pending->tick, ragdoll_handoff_names[handoff],
			animation ? animation->name : "no death animation", (int)frame, animation ? (int)animation->frame_count : 0,
			animation ? (int)animation->private_key_frame_index : 0,
			(double)(ragdoll_length(&object->object.translational_velocity) * RAGDOLL_JOLT_METRES * TICKS_PER_SECOND));
	}
}

/* a tick of a ragdoll that took over from a death animation, before the
step: each part pulled toward where the animation has its node now, less
each tick (a part stopped well short of it, by a wall or the ground, left
alone), until it falls limp */
static void ragdoll_drive(
	struct ragdoll *ragdoll,
	struct object_datum *object)
{
	real_matrix4x3 const *live = (real_matrix4x3 const *)object_header_block_get(ragdoll->object_index,
		&object->object.node_matrices);
	real weight = RAGDOLL_DRIVE_WEIGHT * ragdoll->drive_ticks / RAGDOLL_DRIVE_TICKS;
	float positions[RAGDOLL_MAXIMUM_PARTICLES * 3];
	float rotations[RAGDOLL_MAXIMUM_PARTICLES * 4];
	float weights[RAGDOLL_MAXIMUM_PARTICLES];
	boolean any = FALSE;
	short index;

	ragdoll->drive_ticks--;
	/* (the animation over, the game's limp body on: limp now) */
	if (!ragdoll_death_animation(object, TRUE) || ragdoll->jolt == NONE ||
		ragdoll->jolt_generation != physics_jolt_generation())
	{
		ragdoll->drive_ticks = 0;
		return;
	}
	for (index = 0; index < ragdoll->particle_count; index++)
	{
		struct ragdoll_particle const *particle = &ragdoll->particles[index];
		real_matrix4x3 const *node = &live[particle->node_index];

		if (!ragdoll_finite(&node->position) ||
			ragdoll_distance(&particle->position, &node->position) > RAGDOLL_DRIVE_REACH)
		{
			weights[index] = 0.f;
			continue;
		}
		ragdoll_jolt_metres(&node->position, &positions[3 * index]);
		ragdoll_jolt_quaternion(&node->forward, &node->up, &rotations[4 * index]);
		weights[index] = (float)weight;
		any = TRUE;
	}
	if (any)
	{
		physics_jolt_rig_drive_batch(ragdoll->jolt, positions, rotations, weights, ragdoll->particle_count,
			1.f / TICKS_PER_SECOND);
	}
}

/* a tick of an awake ragdoll, before the step: it follows its body where
the game has it. A blow that threw the body since the last tick throws every
part of the ragdoll alike, as the game changed the body's velocity (a blow
the game's body does not move moves only the ragdoll's limbs:
ragdoll_apply_note); and its root, further across than RAGDOLL_FOLLOW_SLACK
from the body's root node, is drawn toward it, moving as the body moves and
closing the distance, by a velocity along the way to it, every part alike
(the body moved, not bent; never slowed when it already goes that way faster:
its own fall kept). So what is drawn stays where the game's hits find the
body. Not while it is pulled toward its death animation (ragdoll_drive), nor
in a vehicle's hit's first quarter second, while the hull strikes it */
static void ragdoll_follow(
	struct ragdoll *ragdoll,
	struct object_datum *object)
{
	real_matrix4x3 const *live = (real_matrix4x3 const *)object_header_block_get(ragdoll->object_index,
		&object->object.node_matrices);
	struct ragdoll_rig const *rig = &ragdoll_rigs[ragdoll - ragdolls];
	real_point3d const *body = &live[ragdoll->particles[0].node_index].position;
	real_vector3d change = { 0.f, 0.f, 0.f }, velocity = { 0.f, 0.f, 0.f }, moved, gap;
	real mass = 0.f, distance;
	short index;

	if (ragdoll->jolt == NONE || ragdoll->jolt_generation != physics_jolt_generation() || !ragdoll_finite(body))
		return;
	/* (a blow: the body's velocity as the game changed it — capped to a physical
	single-tick impulse ceiling so rapid multi-detonations never launch corpses) */
	if (ragdoll->blow)
	{
		real change_len;

		change.i = object->object.translational_velocity.i - ragdoll->game_velocity.i;
		change.j = object->object.translational_velocity.j - ragdoll->game_velocity.j;
		change.k = object->object.translational_velocity.k - ragdoll->game_velocity.k;
		change_len = ragdoll_length(&change);
		if (!ragdoll_finite((real_point3d const *)&change) || change_len > RAGDOLL_FOLLOW_JUMP)
			change = *global_zero_vector3d;
		else if (change_len > RAGDOLL_MELEE_MAXIMUM)
		{
			real scale = RAGDOLL_MELEE_MAXIMUM / change_len;

			change.i *= scale;
			change.j *= scale;
			change.k *= scale;
		}
	}
	/* (the body's motion this tick, and the ragdoll's: its parts' by mass) */
	ragdoll_between(&ragdoll->game_root, body, &moved);
	if (!ragdoll_finite((real_point3d const *)&moved) || ragdoll_length(&moved) > RAGDOLL_FOLLOW_JUMP)
		moved = *global_zero_vector3d;
	for (index = 0; index < ragdoll->particle_count; index++)
	{
		struct ragdoll_particle const *particle = &ragdoll->particles[index];
		real part = index < rig->body_count && rig->bodies[index].mass > 0.f ? rig->bodies[index].mass : 1.f;

		velocity.i += part * (particle->position.x - particle->previous.x);
		velocity.j += part * (particle->position.y - particle->previous.y);
		velocity.k += part * (particle->position.z - particle->previous.z);
		mass += part;
	}
	if (mass > 0.f)
	{
		velocity.i /= mass;
		velocity.j /= mass;
		velocity.k /= mass;
	}
	/* (taper positional follow toward zero once Halo's dead game pill is at
	rest, so draped corpses on stairs, slopes and ledges stay naturally settled
	instead of sliding sideways on an invisible string) */
	{
		boolean game_at_rest = TEST_FLAG(object->object.flags, _object_at_rest_bit) ||
			(ragdoll_length(&moved) < 0.002f && ragdoll_length(&object->object.translational_velocity) < 0.005f);
		real follow_scale;

		if (game_at_rest && !ragdoll->blow)
		{
			if (TEST_FLAG(object->object.flags, _object_at_rest_bit) && ragdoll->age >= RAGDOLL_SLEEP_AGE)
				ragdoll->rest_ticks = RAGDOLL_FOLLOW_REST_TICKS;
			else if (ragdoll->rest_ticks < RAGDOLL_FOLLOW_REST_TICKS)
				ragdoll->rest_ticks++;
		}
		else
			ragdoll->rest_ticks = 0;
		follow_scale = 1.f - (real)ragdoll->rest_ticks / (real)RAGDOLL_FOLLOW_REST_TICKS;
		/* (drawn toward the body across: its height is the ground's and the
		pose's, the fall's) */
		ragdoll_between(&ragdoll->particles[0].position, body, &gap);
		gap.k = 0.f;
		distance = ragdoll_normalize(&gap);
		/* (not the tick it started, or a blow struck: its parts' motion then is
		what they start with, not what they moved) */
		if (follow_scale > 0.f && distance > RAGDOLL_FOLLOW_SLACK && !ragdoll->blow &&
			ragdoll->started_tick != ragdoll_ticks && ragdoll->drive_ticks <= 0 &&
			!(ragdoll->struck && ragdoll->age < RAGDOLL_FOLLOW_STRUCK_TICKS))
		{
			real closing = PIN((distance - RAGDOLL_FOLLOW_SLACK) * RAGDOLL_FOLLOW_RATE,
				RAGDOLL_FOLLOW_SLOWEST, RAGDOLL_FOLLOW_CLOSING) * follow_scale;
			real want = MIN(ragdoll_dot(&moved, &gap) + closing, RAGDOLL_FOLLOW_FASTEST);
			real speed = ragdoll_dot(&velocity, &gap);

			if (speed < want)
			{
				real step = MIN(want - speed, RAGDOLL_FOLLOW_STEP * follow_scale);

				change.i += gap.i * step;
				change.j += gap.j * step;
				change.k += gap.k * step;
			}
		}
	}
	if (change.i == 0.f && change.j == 0.f && change.k == 0.f)
		return;
	{
		float add[3];

		add[0] = change.i * RAGDOLL_JOLT_METRES * TICKS_PER_SECOND;
		add[1] = change.j * RAGDOLL_JOLT_METRES * TICKS_PER_SECOND;
		add[2] = change.k * RAGDOLL_JOLT_METRES * TICKS_PER_SECOND;
		physics_jolt_rig_add_velocities(ragdoll->jolt, add, ragdoll->particle_count, TRUE);
	}
}

/* water buoyancy and hydrodynamic drag for awake ragdolls in oceans/swamps */
static void ragdoll_water(
	struct ragdoll *ragdoll)
{
	struct ragdoll_rig const *rig = &ragdoll_rigs[ragdoll - ragdolls];
	struct location loc;
	float velocities[RAGDOLL_MAXIMUM_PARTICLES * 3];
	float damp_weights[RAGDOLL_MAXIMUM_PARTICLES];
	boolean any_vel = FALSE, any_damp = FALSE;
	real center_depth, root_depth, dt, gravity_ms2;
	short index, lowest = 0;

	if (ragdoll->jolt == NONE || ragdoll->jolt_generation != physics_jolt_generation() ||
		ragdoll->still_ticks >= 4 || ragdoll->particle_count <= 0)
	{
		return;
	}
	/* (fast dry-land rejection: check center, pelvis and lowest particle) */
	scenario_location_from_point(&loc, &ragdoll->center);
	center_depth = scenario_location_water_depth(&loc, &ragdoll->center);
	scenario_location_from_point(&loc, &ragdoll->particles[0].position);
	root_depth = scenario_location_water_depth(&loc, &ragdoll->particles[0].position);
	if (!(center_depth > 0.f) && !(root_depth > 0.f))
	{
		real low_depth;

		for (index = 1; index < ragdoll->particle_count; index++)
		{
			if (ragdoll->particles[index].position.z < ragdoll->particles[lowest].position.z)
				lowest = index;
		}
		scenario_location_from_point(&loc, &ragdoll->particles[lowest].position);
		low_depth = scenario_location_water_depth(&loc, &ragdoll->particles[lowest].position);
		if (!(low_depth > 0.f))
			return;
	}
	dt = 1.f / TICKS_PER_SECOND;
	gravity_ms2 = global_gravity * RAGDOLL_JOLT_METRES * TICKS_PER_SECOND * TICKS_PER_SECOND;
	for (index = 0; index < ragdoll->particle_count; index++)
	{
		struct ragdoll_particle const *particle = &ragdoll->particles[index];
		real depth, sub, speed, drag;
		real_vector3d v;
		float *add = &velocities[3 * index];

		add[0] = 0.f;
		add[1] = 0.f;
		add[2] = 0.f;
		damp_weights[index] = 0.f;
		scenario_location_from_point(&loc, &particle->position);
		depth = scenario_location_water_depth(&loc, &particle->position);
		if (!(depth > 0.f))
			continue;
		sub = PIN(depth / 0.12f, 0.f, 1.f);
		v.i = (particle->position.x - particle->previous.x) * (RAGDOLL_JOLT_METRES * TICKS_PER_SECOND);
		v.j = (particle->position.y - particle->previous.y) * (RAGDOLL_JOLT_METRES * TICKS_PER_SECOND);
		v.k = (particle->position.z - particle->previous.z) * (RAGDOLL_JOLT_METRES * TICKS_PER_SECOND);
		speed = ragdoll_length(&v);
		/* (let settled bodies on the seabed sleep rather than waking forever) */
		if (speed < 0.08f && ragdoll->age > 60 && depth > 0.12f && rig->buoyancy < 0.99f)
			continue;
		drag = PIN((2.6f + 0.55f * speed) * sub * dt, 0.f, 0.55f);
		add[0] = -v.i * drag;
		add[1] = -v.j * drag;
		add[2] = -v.k * drag + gravity_ms2 * rig->buoyancy * sub * dt;
		any_vel = TRUE;
		if (index > 0 && speed > 0.15f)
		{
			damp_weights[index] = 0.18f * (float)sub;
			any_damp = TRUE;
		}
	}
	if (any_vel)
		physics_jolt_rig_add_velocities(ragdoll->jolt, velocities, ragdoll->particle_count, FALSE);
	if (any_damp)
		physics_jolt_rig_drive_batch(ragdoll->jolt, NULL, NULL, damp_weights, ragdoll->particle_count, dt);
}

/* ---------- public code: the game's side */

void ragdolls_reset(
	void)
{
	short slot;

	for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
	{
		if (ragdolls[slot].state != _ragdoll_free)
			ragdoll_stats.released[_ragdoll_released_map]++;
		ragdolls[slot].state = _ragdoll_free;
		ragdolls[slot].object_index = NONE;
		ragdolls[slot].jolt = NONE;
	}
	ragdoll_pending_count = 0;
	ragdoll_kept_count = 0;
	ragdoll_bsp_defer_structure = NONE;
	ragdoll_bsp_defer_ticks = 0;
	ragdoll_last_death = NONE;
	memset(ragdoll_notes, 0, sizeof(ragdoll_notes));
	memset(ragdoll_slot_by_object, 0, sizeof(ragdoll_slot_by_object));
	ragdoll_swapped.count = 0;
	ragdoll_generation++;
	/* (the world goes with the game state: its vehicles and machines are
	that state's objects; the level's mesh is kept for the next world of
	the same level) */
	ragdoll_world_release();
}

void ragdolls_new_map(
	void)
{
	ragdolls_reset();
	physics_jolt_forget_meshes();
}

void ragdolls_unit_died(
	long unit_index)
{
	struct object_datum *object;

	if (!ragdolls_enabled())
		return;
	object = object_try_and_get(unit_index);
	/* (a body the game lays limp: ragdoll_build) */
	if (!object || object->object.type != _object_type_biped ||
		!TEST_FLAG(biped_definition_get(object->definition_index)->biped.flags, _biped_uses_limp_body_physics_bit))
	{
		return;
	}
	if (ragdoll_pending_count >= RAGDOLL_PENDING)
	{
		/* (the oldest forgotten) */
		memmove(ragdoll_pending, ragdoll_pending + 1, sizeof(ragdoll_pending[0]) * (RAGDOLL_PENDING - 1));
		ragdoll_pending_count--;
	}
	{
		struct ragdoll_pending *pending = &ragdoll_pending[ragdoll_pending_count];

		pending->object_index = unit_index;
		pending->tick = pending->due_tick = ragdoll_ticks;
		pending->handoff = NONE;
		pending->impact_count = NONE;
		pending->have_previous = FALSE;
		pending->node_count = 0;
		pending->head_node = NONE;
		pending->lean = 0.f;
		pending->flying = pending->flew = pending->cartwheel = FALSE;
		pending->blow = NONE;
		pending->flight_tick = ragdoll_ticks;
		pending->motion = *global_zero_vector3d;
	}
	ragdoll_pending_count++;
	ragdoll_last_death = unit_index;
}

void ragdolls_note_damage_hit(
	long object_index,
	struct damage_data const *damage,
	short body_part,
	short node_index)
{
	struct object_datum *object;
	struct object_definition *definition;
	struct damage_effect_definition *effect;
	struct ragdoll_damage_note hit_note;
	struct ragdoll_damage_note *note = NULL;
	struct ragdoll *ragdoll;
	short index;

	if (!damage || damage->definition_index == NONE || !ragdolls_enabled())
		return;
	object = object_try_and_get(object_index);
	if (!object || object->object.type != _object_type_biped)
		return;
	definition = object_definition_get(object->definition_index);
	effect = damage_effect_definition_get(damage->definition_index);
	if (!definition || !effect)
		return;
	memset(&hit_note, 0, sizeof(hit_note));
	hit_note.object_index = object_index;
	hit_note.tick = ragdoll_ticks;
	/* (a melee blow first: the weapons' melee effects have a small radius
	of their own, but are not explosions) */
	hit_note.melee = effect->damage.category == RAGDOLL_DAMAGE_CATEGORY_MELEE;
	hit_note.explosion = !hit_note.melee && effect->cutoff_radius > 0.f;
	hit_note.vehicle = FALSE;
	{
		struct game_globals *globals = scenario_get_game_globals();

		if (globals && globals->falling_damage.count > 0)
		{
			struct ragdoll_falling_damage const *falling = TAG_BLOCK_GET_ELEMENT(&globals->falling_damage, 0,
				struct ragdoll_falling_damage);

			hit_note.vehicle = falling->vehicle_collision_damage.index != NONE &&
				falling->vehicle_collision_damage.index == damage->definition_index;
		}
	}
	hit_note.body_part = body_part;
	hit_note.node_index = node_index;
	hit_note.hit_count = 1;
	hit_note.headshot = !hit_note.explosion && !hit_note.vehicle && body_part == RAGDOLL_DAMAGE_PART_HEAD;
	if (!hit_note.headshot && !hit_note.explosion && !hit_note.vehicle &&
		node_index != NONE && definition->object.collision_model.index != NONE)
	{
		struct collision_model const *collision = collision_model_definition_get(definition->object.collision_model.index);

		if (collision && VALID_INDEX(node_index, collision->nodes.count))
		{
			char const *hit_name = TAG_BLOCK_GET_ELEMENT(&collision->nodes, node_index,
				struct collision_node)->name;

			hit_note.headshot = ragdoll_name_has(hit_name, "head");
		}
	}
	hit_note.origin = damage->origin;
	hit_note.direction = damage->direction;
	if (ragdoll_normalize(&hit_note.direction) < 1e-5f)
	{
		hit_note.direction = *global_zero_vector3d;
		hit_note.direction.k = 1.f;
	}
	/* (object_damage_aftermath's acceleration, world units a tick; an
	explosion's by how near) */
	hit_note.speed = MAX(0.f, effect->damage.instantaneous_acceleration) * definition->object.acceleration_scale /
		TICKS_PER_SECOND;
	if (hit_note.explosion)
		hit_note.speed *= PIN(damage->scale, 0.f, 1.f);
	if (!(hit_note.speed >= 0.f) || !ragdoll_finite(&hit_note.origin))
		return;
	/* (same-tick multi-pellet accumulation: shotgun blasts sum all pellets'
	impulse vectors instead of overwriting with a single 1/15th pellet) */
	if (!hit_note.explosion && !hit_note.vehicle)
	{
		for (index = 0; index < RAGDOLL_DAMAGE_NOTES; index++)
		{
			struct ragdoll_damage_note *existing = &ragdoll_notes[index];

			if (existing->object_index == object_index && existing->tick == ragdoll_ticks &&
				!existing->explosion && !existing->vehicle)
			{
				real_vector3d combined;
				real prev_speed = MAX(existing->speed, existing->melee ? RAGDOLL_MELEE_SPEED : RAGDOLL_SHOT_SPEED);
				real add_speed = MAX(hit_note.speed, hit_note.melee ? RAGDOLL_MELEE_SPEED : RAGDOLL_SHOT_SPEED);
				real combined_speed;

				combined.i = existing->direction.i * prev_speed + hit_note.direction.i * add_speed;
				combined.j = existing->direction.j * prev_speed + hit_note.direction.j * add_speed;
				combined.k = existing->direction.k * prev_speed + hit_note.direction.k * add_speed;
				combined_speed = ragdoll_normalize(&combined);
				if (combined_speed > 1e-5f)
				{
					existing->direction = combined;
					existing->speed = MIN(combined_speed, RAGDOLL_MELEE_MAXIMUM * 1.5f);
				}
				if (hit_note.melee)
					existing->melee = TRUE;
				if (hit_note.headshot || (existing->node_index == NONE && hit_note.node_index != NONE))
				{
					existing->headshot |= hit_note.headshot;
					existing->body_part = hit_note.body_part;
					existing->node_index = hit_note.node_index;
					existing->origin = hit_note.origin;
				}
				existing->hit_count++;
				note = existing;
				break;
			}
		}
	}
	if (!note)
	{
		note = &ragdoll_notes[ragdoll_next_note];
		ragdoll_next_note = (short)((ragdoll_next_note + 1) % RAGDOLL_DAMAGE_NOTES);
		*note = hit_note;
	}
	/* (a ragdoll struck: its body bent by the blow, awake; localized torque
	snaps/twists the exact struck bone on already-dead corpses) */
	ragdoll = ragdoll_of_object(object_index);
	if (ragdoll && ragdoll->jolt != NONE &&
		(hit_note.explosion || hit_note.melee || hit_note.speed > 0.f ||
		effect->damage.damage_upper_bound > 0.f || effect->damage.damage_lower_bound > 0.f))
	{
		real_point3d before[RAGDOLL_MAXIMUM_PARTICLES];
		short hit_body;

		ragdoll->blow = TRUE;
		ragdoll->last_damage_hit_tick = ragdoll_ticks;
		/* (its bodies still, what the blow gives them their velocities:
		ragdoll_jolt_kick) */
		for (index = 0; index < ragdoll->particle_count; index++)
			before[index] = ragdoll->particles[index].previous = ragdoll->particles[index].position;
		if (ragdoll->state == _ragdoll_asleep)
		{
			ragdoll_make_room_for_wake((short)(ragdoll - ragdolls));
			ragdoll->state = _ragdoll_awake;
			ragdoll->still_ticks = 0;
			ragdoll->settle_ticks = 0;
			ragdoll->settle_anchored = FALSE;
			ragdoll->awake_ticks = 0;
			ragdoll->rest_ticks = TEST_FLAG(object->object.flags, _object_at_rest_bit) ?
				RAGDOLL_FOLLOW_REST_TICKS : 0;
			ragdoll->woken = ++ragdoll_sequence;
			ragdoll_stats.woken++;
			if (ragdolls_debug())
				platform_log("ragdolls: %08lx (%s) woken by a blow", (unsigned long)object_index,
					ragdoll_object_name(object_index));
		}
		else
		{
			ragdoll->still_ticks = 0;
			ragdoll->settle_ticks = 0;
			ragdoll->settle_anchored = FALSE;
			ragdoll->awake_ticks = MIN(ragdoll->awake_ticks, RAGDOLL_AWAKE_TICKS / 2);
			if (!TEST_FLAG(object->object.flags, _object_at_rest_bit))
				ragdoll->rest_ticks = 0;
			ragdoll->woken = ++ragdoll_sequence;
		}
		hit_note.hit_count = note->hit_count;
		ragdoll_apply_note(ragdoll, object, &hit_note);
		ragdoll_jolt_kick(ragdoll, before);
		if (!hit_note.explosion)
		{
			hit_body = ragdoll_find_hit_body(ragdoll, object, &hit_note);
			ragdoll_jolt_kick_torque(ragdoll, hit_body, &hit_note);
		}
	}
}

void ragdolls_note_damage(
	long object_index,
	struct damage_data const *damage)
{
	ragdolls_note_damage_hit(object_index, damage, NONE, NONE);
}

/* render-only segment vs sphere test: returns TRUE if segment [origin, origin + delta]
passes within radius of center, writing the closest parameter t in [0, 1] */
static boolean ragdoll_segment_sphere(
	real_point3d const *origin,
	real_vector3d const *delta,
	real delta_len_sq,
	real_point3d const *center,
	real radius,
	real *out_t)
{
	real_vector3d to_center;
	real t, dx, dy, dz, dist_sq;

	ragdoll_between(origin, center, &to_center);
	t = ragdoll_dot(&to_center, delta) / delta_len_sq;
	t = PIN(t, 0.f, 1.f);
	dx = origin->x + delta->i * t - center->x;
	dy = origin->y + delta->j * t - center->y;
	dz = origin->z + delta->k * t - center->z;
	dist_sq = dx * dx + dy * dy + dz * dz;
	if (dist_sq <= radius * radius)
	{
		*out_t = t;
		return TRUE;
	}
	return FALSE;
}

/* render-only segment vs capsule test (closest distance between segment
[origin, origin + delta] and bone segment [a, b]): returns TRUE on hit with
ray parameter out_t and bone parameter out_u in [0, 1] */
static boolean ragdoll_segment_capsule(
	real_point3d const *origin,
	real_vector3d const *delta,
	real delta_len_sq,
	real_point3d const *a,
	real_point3d const *b,
	real radius,
	real *out_t,
	real *out_u)
{
	real_vector3d d2, r;
	real aa = delta_len_sq, ee, ff, cc, bb, denom, s, u;
	real dx, dy, dz, dist_sq;

	ragdoll_between(a, b, &d2);
	ee = ragdoll_dot(&d2, &d2);
	if (ee <= 1e-8f)
	{
		*out_u = 0.f;
		return ragdoll_segment_sphere(origin, delta, delta_len_sq, a, radius, out_t);
	}
	ragdoll_between(a, origin, &r);
	ff = ragdoll_dot(&d2, &r);
	cc = ragdoll_dot(delta, &r);
	bb = ragdoll_dot(delta, &d2);
	denom = aa * ee - bb * bb;
	if (denom > 1e-8f)
		s = PIN((bb * ff - cc * ee) / denom, 0.f, 1.f);
	else
		s = 0.f;
	u = (bb * s + ff) / ee;
	if (u < 0.f)
	{
		u = 0.f;
		s = PIN(-cc / aa, 0.f, 1.f);
	}
	else if (u > 1.f)
	{
		u = 1.f;
		s = PIN((bb - cc) / aa, 0.f, 1.f);
	}
	dx = (origin->x + delta->i * s) - (a->x + d2.i * u);
	dy = (origin->y + delta->j * s) - (a->y + d2.j * u);
	dz = (origin->z + delta->k * s) - (a->z + d2.k * u);
	dist_sq = dx * dx + dy * dy + dz * dz;
	if (dist_sq <= radius * radius)
	{
		*out_t = s;
		*out_u = u;
		return TRUE;
	}
	return FALSE;
}

/* deterministic render-only ray/segment hit against live/settled ragdoll limbs:
never modifies game state; wakes and applies localized directional impulse +
rotational snap directly to the struck limb in Jolt */
static void ragdoll_ray_hit_internal(
	real_point3d const *origin,
	real_vector3d const *delta,
	real impulse,
	long source_object_index,
	boolean skip_damaged_this_tick)
{
	real_point3d seg_min, seg_max, end;
	real delta_len_sq;
	short slot, best_slot = NONE, best_body = NONE;
	real best_t = 2.f;

	if (!ragdolls_enabled() || ragdoll_kept_count <= 0 || !origin || !delta || !(impulse > 0.f))
		return;
	if (!ragdoll_finite(origin) || !ragdoll_finite((real_point3d const *)delta))
		return;
	delta_len_sq = ragdoll_dot(delta, delta);
	if (!(delta_len_sq > 1e-8f))
		return;
	end.x = origin->x + delta->i;
	end.y = origin->y + delta->j;
	end.z = origin->z + delta->k;
	seg_min.x = MIN(origin->x, end.x);
	seg_min.y = MIN(origin->y, end.y);
	seg_min.z = MIN(origin->z, end.z);
	seg_max.x = MAX(origin->x, end.x);
	seg_max.y = MAX(origin->y, end.y);
	seg_max.z = MAX(origin->z, end.z);

	for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
	{
		struct ragdoll const *ragdoll = &ragdolls[slot];
		struct ragdoll_rig const *rig = &ragdoll_rigs[slot];
		real bound_radius, t_bound;
		short body;

		if (ragdoll->state == _ragdoll_free || ragdoll->generation != ragdoll_generation ||
			ragdoll->jolt == NONE || ragdoll->jolt_generation != physics_jolt_generation())
		{
			continue;
		}
		if (source_object_index != NONE && ragdoll->object_index == source_object_index)
			continue;
		if (skip_damaged_this_tick &&
			(ragdoll->last_damage_hit_tick == ragdoll_ticks || ragdoll->last_ray_tick == ragdoll_ticks))
			continue;
		/* (fast AABB + world-space bounding sphere rejection) */
		bound_radius = ragdoll->radius + 0.15f;
		if (ragdoll->center.x + bound_radius < seg_min.x || ragdoll->center.x - bound_radius > seg_max.x ||
			ragdoll->center.y + bound_radius < seg_min.y || ragdoll->center.y - bound_radius > seg_max.y ||
			ragdoll->center.z + bound_radius < seg_min.z || ragdoll->center.z - bound_radius > seg_max.z)
		{
			continue;
		}
		if (!ragdoll_segment_sphere(origin, delta, delta_len_sq, &ragdoll->center, bound_radius, &t_bound))
			continue;

		/* (test ray against each limb's actual world-space hull sphere and bone
		capsule from the live/settled ragdoll pose, not Halo's frozen node_matrices) */
		for (body = 0; body < ragdoll->particle_count && body < rig->body_count; body++)
		{
			struct ragdoll_particle const *particle = &ragdoll->particles[body];
			struct ragdoll_rig_body const *rig_body = &rig->bodies[body];
			real_matrix4x3 const *pose = &ragdoll->pose[particle->node_index];
			real_point3d local_center, hull_center;
			real max_half, avg_half, r_hull, t_hit;

			local_center.x = rig_body->box_centre[0];
			local_center.y = rig_body->box_centre[1];
			local_center.z = rig_body->box_centre[2];
			matrix4x3_transform_point(pose, &local_center, &hull_center);
			max_half = MAX(rig_body->half[0], MAX(rig_body->half[1], rig_body->half[2]));
			avg_half = (rig_body->half[0] + rig_body->half[1] + rig_body->half[2]) * 0.3333333f;
			r_hull = PIN(MAX(particle->radius, 0.75f * max_half) + 0.015f, 0.045f, 0.18f);
			if (ragdoll_segment_sphere(origin, delta, delta_len_sq, &hull_center, r_hull, &t_hit) &&
				t_hit < best_t)
			{
				best_t = t_hit;
				best_slot = slot;
				best_body = body;
			}
			if (particle->parent != NONE && particle->parent < ragdoll->particle_count)
			{
				real_point3d const *p_parent = &ragdoll->pose[ragdoll->particles[particle->parent].node_index].position;
				real_point3d const *p_child = &pose->position;
				real r_cap = PIN(MAX(particle->radius, avg_half) + 0.015f, 0.04f, 0.14f);
				real u_hit;

				if (ragdoll_segment_capsule(origin, delta, delta_len_sq, p_parent, p_child, r_cap, &t_hit, &u_hit) &&
					t_hit < best_t)
				{
					best_t = t_hit;
					best_slot = slot;
					best_body = u_hit < 0.35f ? particle->parent : body;
				}
			}
		}
	}

	if (best_slot == NONE || best_body == NONE)
		return;

	{
		struct ragdoll *ragdoll = &ragdolls[best_slot];
		struct ragdoll_rig const *rig = &ragdoll_rigs[best_slot];
		struct ragdoll_damage_note ray_note;
		float velocities[RAGDOLL_MAXIMUM_PARTICLES * 3];
		real_vector3d dir;
		real kick_ms;
		boolean headshot;
		short index;

		if (ragdoll->last_ray_tick != ragdoll_ticks)
		{
			ragdoll->last_ray_tick = ragdoll_ticks;
			ragdoll->ray_hits_this_tick = 0;
		}
		else if (ragdoll->ray_hits_this_tick >= 8)
		{
			return;
		}
		/* (attenuate multi-pellet same-tick hits so shotgun blasts feel punchy
		without launching corpses into orbit) */
		kick_ms = impulse / (1.f + 0.55f * (real)ragdoll->ray_hits_this_tick);
		ragdoll->ray_hits_this_tick++;

		headshot = best_body < rig->body_count && ragdoll_name_has(rig->bodies[best_body].node_name, "head");
		if (headshot)
			kick_ms *= 1.25f;
		/* (respect authored projectile impulse down to small needles/pellets;
		don't inflate tiny projectiles up to a heavy shotgun kick) */
		kick_ms = PIN(kick_ms, 0.75f, 11.5f);

		dir = *delta;
		if (ragdoll_normalize(&dir) < 1e-5f)
			return;
		/* (shooting downward into a resting corpse: lift slightly so floor
		friction does not swallow the bullet kick) */
		if (dir.k < 0.25f)
		{
			dir.k = 0.25f;
			ragdoll_normalize(&dir);
		}

		ragdoll_make_room_for_wake(best_slot);
		ragdoll->blow = TRUE;
		if (ragdoll->state == _ragdoll_asleep)
		{
			struct object_datum const *hit_obj = object_try_and_get(ragdoll->object_index);

			ragdoll->state = _ragdoll_awake;
			ragdoll->still_ticks = 0;
			ragdoll->settle_ticks = 0;
			ragdoll->settle_anchored = FALSE;
			ragdoll->awake_ticks = 0;
			ragdoll->rest_ticks = (hit_obj && TEST_FLAG(hit_obj->object.flags, _object_at_rest_bit)) ?
				RAGDOLL_FOLLOW_REST_TICKS : 0;
			ragdoll->woken = ++ragdoll_sequence;
			ragdoll_stats.woken++;
			if (ragdolls_debug())
			{
				platform_log("ragdolls: %08lx (%s) woken by ray hit on %s (%.1f m/s)",
					(unsigned long)ragdoll->object_index, ragdoll_object_name(ragdoll->object_index),
					best_body < rig->body_count ? rig->bodies[best_body].node_name : "limb", (double)kick_ms);
			}
		}
		else
		{
			ragdoll->still_ticks = 0;
			ragdoll->settle_ticks = 0;
			ragdoll->settle_anchored = FALSE;
			ragdoll->awake_ticks = MIN(ragdoll->awake_ticks, RAGDOLL_AWAKE_TICKS / 2);
			ragdoll->woken = ++ragdoll_sequence;
		}

		for (index = 0; index < ragdoll->particle_count; index++)
		{
			real weight;

			if (index == best_body)
				weight = 1.0f;
			else if (ragdoll->particles[index].parent == best_body ||
				ragdoll->particles[best_body].parent == index)
				weight = 0.50f;
			else
				weight = 0.14f;
			velocities[3 * index + 0] = (float)(dir.i * kick_ms * weight);
			velocities[3 * index + 1] = (float)(dir.j * kick_ms * weight);
			velocities[3 * index + 2] = (float)(dir.k * kick_ms * weight);
		}
		physics_jolt_rig_set_active(ragdoll->jolt, TRUE);
		physics_jolt_rig_add_velocities(ragdoll->jolt, velocities, ragdoll->particle_count, FALSE);

		memset(&ray_note, 0, sizeof(ray_note));
		ray_note.headshot = headshot;
		ray_note.origin.x = origin->x + delta->i * best_t;
		ray_note.origin.y = origin->y + delta->j * best_t;
		ray_note.origin.z = origin->z + delta->k * best_t;
		ray_note.direction = dir;
		ray_note.speed = kick_ms / (RAGDOLL_JOLT_METRES * TICKS_PER_SECOND);
		ragdoll_jolt_kick_torque(ragdoll, best_body, &ray_note);
	}
}

void ragdolls_note_ray_hit(
	real_point3d const *origin,
	real_vector3d const *delta,
	real impulse,
	long source_object_index)
{
	ragdoll_ray_hit_internal(origin, delta, impulse, source_object_index, FALSE);
}

/* render-only area-of-effect blast against visible ragdolls whose simulated
pose moved inside an explosion's radius even if Halo's frozen death origin was
outside the blast sphere or occluded */
void ragdolls_note_area_blast(
	real_point3d const *origin,
	real radius,
	real falloff_radius,
	real acceleration,
	long source_object_index)
{
	short slot;

	(void)source_object_index;
	if (!ragdolls_enabled() || ragdoll_kept_count <= 0 || !origin || !(radius > 0.f) || !ragdoll_finite(origin))
		return;
	for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
	{
		struct ragdoll *ragdoll = &ragdolls[slot];
		struct collision_result los;
		real_vector3d to_center;
		real dist, reach, radius_delta, scale, blast_ms;
		float velocities[RAGDOLL_MAXIMUM_PARTICLES * 3];
		short index;

		if (ragdoll->state == _ragdoll_free || ragdoll->generation != ragdoll_generation ||
			ragdoll->jolt == NONE || ragdoll->jolt_generation != physics_jolt_generation())
		{
			continue;
		}
		/* (skip if Halo's own AoE damage already kicked this corpse on this tick,
		or if the detonation authored zero physical blast acceleration — e.g.
		individual stuck Needler pops) */
		if (ragdoll->last_damage_hit_tick == ragdoll_ticks || !(acceleration > 0.f))
			continue;
		ragdoll_between(origin, &ragdoll->center, &to_center);
		dist = ragdoll_length(&to_center);
		reach = radius + ragdoll->radius;
		if (!(dist <= reach))
			continue;
		if (dist > 0.05f && collision_test_vector(RAGDOLL_SOLID_FLAGS, origin, &to_center, NONE, &los))
			continue;
		radius_delta = reach - falloff_radius;
		if (radius_delta > 0.f)
			scale = PIN(1.f - (dist - falloff_radius) / radius_delta, 0.f, 1.f);
		else
			scale = 1.f;
		if (!(scale > 0.05f))
			continue;
		blast_ms = MIN(acceleration * RAGDOLL_JOLT_METRES * scale, 12.0f);
		if (blast_ms < 0.35f)
			continue;
		/* (sliding multi-detonation budget: decays over ~0.5 s so rapid stacked
		detonations like Needler supercombines stay punchy without stacking past
		a single physical blast ceiling) */
		{
			unsigned long elapsed = ragdoll_ticks >= ragdoll->last_blast_tick ?
				(ragdoll_ticks - ragdoll->last_blast_tick) : 0UL;
			real decayed = elapsed > 0UL ?
				MAX(0.f, ragdoll->recent_blast_ms - (real)elapsed * (24.0f / TICKS_PER_SECOND)) :
				ragdoll->recent_blast_ms;
			real room = MAX(0.f, 12.5f - decayed);

			if (room < 0.35f)
				continue;
			if (blast_ms > room)
				blast_ms = room;
			ragdoll->recent_blast_ms = decayed + blast_ms;
			ragdoll->last_blast_tick = ragdoll_ticks;
		}
		ragdoll->last_damage_hit_tick = ragdoll_ticks;

		ragdoll_make_room_for_wake(slot);
		/* (render-only blast already applies full translational velocity to Jolt;
		do not set ragdoll->blow which would double-apply Halo's game velocity delta) */
		if (ragdoll->state == _ragdoll_asleep)
		{
			struct object_datum const *blast_obj = object_try_and_get(ragdoll->object_index);

			ragdoll->state = _ragdoll_awake;
			ragdoll->still_ticks = 0;
			ragdoll->settle_ticks = 0;
			ragdoll->settle_anchored = FALSE;
			ragdoll->awake_ticks = 0;
			ragdoll->rest_ticks = (blast_obj && TEST_FLAG(blast_obj->object.flags, _object_at_rest_bit)) ?
				RAGDOLL_FOLLOW_REST_TICKS : 0;
			ragdoll->woken = ++ragdoll_sequence;
			ragdoll_stats.woken++;
			if (ragdolls_debug())
			{
				platform_log("ragdolls: %08lx (%s) woken by area blast (%.1f m/s)",
					(unsigned long)ragdoll->object_index, ragdoll_object_name(ragdoll->object_index),
					(double)blast_ms);
			}
		}
		else
		{
			ragdoll->still_ticks = 0;
			ragdoll->settle_ticks = 0;
			ragdoll->settle_anchored = FALSE;
			ragdoll->awake_ticks = MIN(ragdoll->awake_ticks, RAGDOLL_AWAKE_TICKS / 2);
			ragdoll->woken = ++ragdoll_sequence;
		}

		for (index = 0; index < ragdoll->particle_count; index++)
		{
			real_point3d const *pos = &ragdoll->pose[ragdoll->particles[index].node_index].position;
			real_vector3d push;
			real part_dist, part_scale;

			ragdoll_between(origin, pos, &push);
			part_dist = ragdoll_normalize(&push);
			if (part_dist < 1e-5f)
			{
				push.i = 0.f;
				push.j = 0.f;
				push.k = 1.f;
			}
			push.k += 0.35f;
			ragdoll_normalize(&push);
			part_scale = reach > 0.f ? PIN(1.f - 0.35f * (part_dist / reach), 0.55f, 1.0f) : 1.0f;
			velocities[3 * index + 0] = (float)(push.i * blast_ms * part_scale);
			velocities[3 * index + 1] = (float)(push.j * blast_ms * part_scale);
			velocities[3 * index + 2] = (float)(push.k * blast_ms * part_scale);
		}
		physics_jolt_rig_set_active(ragdoll->jolt, TRUE);
		physics_jolt_rig_add_velocities(ragdoll->jolt, velocities, ragdoll->particle_count, FALSE);
	}
}

/* render-only local player melee ray check: when a player melees a ragdoll
whose simulated pose drifted away from Halo's frozen hitbox (so units.c found
best_object_index == NONE), wake and kick the visible ragdoll limb cleanly */
static void ragdoll_check_player_melee(
	void)
{
	short local_player_index;

	if (ragdoll_kept_count <= 0)
		return;
	for (local_player_index = 0; local_player_index < MAXIMUM_LOCAL_PLAYERS; local_player_index++)
	{
		long player_index = local_player_get_player_index(local_player_index);
		struct player_datum const *player;
		struct object_datum *object;
		struct biped_datum const *biped;
		struct unit_datum const *unit;

		if (player_index == NONE)
			continue;
		player = player_get(player_index);
		if (!player || player->unit_index == NONE)
			continue;
		object = object_try_and_get(player->unit_index);
		if (!object || object->object.type != _object_type_biped ||
			TEST_FLAG(object->object.damage_flags, _object_dead_bit))
		{
			continue;
		}
		biped = (struct biped_datum const *)object;
		unit = (struct unit_datum const *)object;
		/* (bipeds.c fires unit_cause_player_melee_damage when player_melee_ticks
		== player_melee_attack_tick, then decrements player_melee_ticks by 1) */
		if (biped->biped.player_melee_attack_tick > 0 &&
			biped->biped.player_melee_ticks == biped->biped.player_melee_attack_tick - 1)
		{
			struct object_marker marker;
			real_point3d ray_origin;
			real_vector3d delta;

			if (object_get_marker_by_name(player->unit_index, "head", &marker, 1) == 1)
				ray_origin = marker.matrix.position;
			else
				ray_origin = object->object.bounding_sphere_center;
			delta.i = unit->unit.aiming_vector.i * 0.95f;
			delta.j = unit->unit.aiming_vector.j * 0.95f;
			delta.k = unit->unit.aiming_vector.k * 0.95f;
			ragdoll_ray_hit_internal(&ray_origin, &delta, 7.8f, player->unit_index, TRUE);
		}
	}
}

/* (Jolt's memory ran out: an allocation was refused and its world's reserve
took it, physics_jolt.cpp) every body as the game lays it again, the world
and the level's mesh gone, and no ragdolls until the setting is turned off
and on: they are only the picture, and the game goes on. TRUE: stopped */
static boolean ragdolls_out_of_memory(
	void)
{
	short slot;

	if (!physics_jolt_out_of_memory())
		return FALSE;
	for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
		ragdoll_release(slot, _ragdoll_released_setting);
	ragdoll_pending_count = 0;
	ragdoll_world_release();
	physics_jolt_forget_meshes();
	ragdolls_stopped = TRUE;
	platform_log("ragdolls: out of memory: off until display.ragdolls is turned off and on again");
	return TRUE;
}

void ragdolls_tick(
	void)
{
	unsigned int started, stepped = 0;
	double elapsed, starts_ms = 0.0, step_ms = 0.0;
	short awake = 0, kept = 0, woken_awake;
	short slot, index, starts;

	ragdoll_ticks++;
	if (!ragdolls_enabled())
	{
		/* (set off: every body as the game lays it again, and no world) */
		for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
			ragdoll_release(slot, _ragdoll_released_setting);
		ragdoll_pending_count = 0;
		if (ragdoll_world.built)
			ragdoll_world_release();
		/* (nor the level's mesh kept for the next world) */
		physics_jolt_forget_meshes();
		return;
	}
	/* (the world with the level in it made as the level starts, not at the
	first death; a dedicated server's game none: it draws nothing. On a mid-level
	BSP loading-zone switch with no awake or pending ragdolls, defer the static
	mesh swap by 2 ticks off the heavy BSP-load frame itself) */
	if (!ragdolls_dedicated() && global_scenario_get() && global_scenario_get()->type != _scenario_type_main_menu)
	{
		if (ragdoll_world.built && ragdoll_world.generation == ragdoll_generation &&
			ragdoll_world.structure != global_structure_bsp_index && !ragdoll_pending_count &&
			ragdoll_count_awake() == 0)
		{
			if (ragdoll_bsp_defer_structure != global_structure_bsp_index)
			{
				ragdoll_bsp_defer_structure = global_structure_bsp_index;
				ragdoll_bsp_defer_ticks = 2;
			}
			else if (ragdoll_bsp_defer_ticks > 0)
			{
				ragdoll_bsp_defer_ticks--;
			}
			if (ragdoll_bsp_defer_ticks <= 0)
			{
				ragdoll_bsp_defer_structure = NONE;
				ragdoll_world_ready();
			}
		}
		else
		{
			ragdoll_bsp_defer_structure = NONE;
			ragdoll_bsp_defer_ticks = 0;
			ragdoll_world_ready();
		}
	}
	if (ragdolls_out_of_memory())
		return;
	if (ragdoll_kept_count > 0)
		ragdoll_check_player_melee();
	/* (nothing to do but keep the vehicles where the game has them) */
	for (slot = 0; slot < RAGDOLL_SLOTS && ragdolls[slot].state == _ragdoll_free; slot++)
		;
	if (slot == RAGDOLL_SLOTS && !ragdoll_pending_count)
	{
		if (ragdoll_world_kept_up())
			ragdoll_world_vehicles(FALSE);
		return;
	}
	started = ragdoll_now();

	/* (the bodies that died, in the order they died: each started once on
	its own, out of a seat, with room among the awake - made by putting to
	sleep one that has fallen a while, the stillest -, else it waits a
	while, its death animation playing, and is started from where that has
	it then) */
	for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
		awake += ragdolls[slot].state == _ragdoll_awake;
	for (index = 0, starts = 0; index < ragdoll_pending_count;)
	{
		struct ragdoll_pending *pending = &ragdoll_pending[index];
		struct object_datum *object = object_try_and_get(pending->object_index);
		struct unit_datum const *unit = (struct unit_datum const *)object;
		boolean done = TRUE;

		if (object && object->object.type == _object_type_biped &&
			TEST_FLAG(object->object.damage_flags, _object_dead_bit) && unit->unit.feign_death_timer <= 0)
		{
			short room = awake < RAGDOLL_ACTIVE ? NONE : ragdoll_room();

			/* (its death animation playing until its ragdoll is due) */
			if (pending->handoff == NONE)
			{
				unsigned int watching = ragdoll_now();

				ragdoll_watch(pending, object);
				ragdoll_stats.watched++;
				ragdoll_stats.watch_ms += ragdoll_ms_since(watching);
			}
			if (pending->handoff == NONE)
				done = FALSE;
			/* (two a tick at most: a grenade's four deaths at once start
			over two ticks) */
			else if (starts >= RAGDOLL_STARTS_PER_TICK)
				done = FALSE;
			else if (object->object.parent_object_index == NONE && (awake < RAGDOLL_ACTIVE || room != NONE))
			{
				starts++;
				if (room != NONE)
				{
					ragdoll_sleep(&ragdolls[room], "made room");
					awake--;
				}
				awake += ragdoll_start(pending->object_index, object, pending);
			}
			else if (ragdoll_ticks - pending->due_tick < RAGDOLL_PENDING_TICKS)
				done = FALSE;
			/* (due but waiting: started from where its animation has it then;
			its pose now kept, or, its animation over, none) */
			if (!done && pending->handoff != NONE)
			{
				short node_count = (short)(object->object.node_matrices.size / (short)sizeof(real_matrix4x3));

				if (ragdoll_death_animation(object, pending->flying) && node_count >= 1 &&
					node_count <= RAGDOLL_MAXIMUM_NODES)
				{
					ragdoll_keep_previous(pending, object, (real_matrix4x3 const *)object_header_block_get(
						pending->object_index, &object->object.node_matrices), node_count);
				}
				else
					pending->have_previous = FALSE;
			}
		}
		if (done)
		{
			memmove(pending, pending + 1, sizeof(*pending) * (ragdoll_pending_count - index - 1));
			ragdoll_pending_count--;
		}
		else
			index++;
	}

	/* (what moves in the world where the game has it, then Jolt's step:
	two collision steps a tick, the joints and contacts solved at 60 a
	second) */
	starts_ms = ragdoll_ms_since(started);
	if (awake && physics_jolt_exists())
	{
		/* (those that took over from a death animation pulled toward it a
		moment; each following its body) */
		for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
		{
			struct ragdoll *ragdoll = &ragdolls[slot];
			struct object_datum *object;
			short reason;

			if (ragdoll->state == _ragdoll_awake && (object = ragdoll_body(ragdoll, &reason)) != NULL)
			{
				if (ragdoll->drive_ticks > 0)
					ragdoll_drive(ragdoll, object);
				ragdoll_follow(ragdoll, object);
				ragdoll_water(ragdoll);
			}
		}
		ragdoll_world_update();
		stepped = ragdoll_now();
		physics_jolt_step(1.f / TICKS_PER_SECOND, 2);
		step_ms = ragdoll_ms_since(stepped);
	}
	else if (ragdoll_world_kept_up())
		ragdoll_world_vehicles(FALSE);

	/* (a ragdoll asleep that something moving struck is woken by Jolt: kept
	awake only with room among the awake) */
	woken_awake = awake;
	awake = 0;
	for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
	{
		struct ragdoll *ragdoll = &ragdolls[slot];
		struct object_datum *object;
		short reason = _ragdoll_released_gone;

		if (ragdoll->state == _ragdoll_free)
			continue;
		object = ragdoll_body(ragdoll, &reason);
		if (!object)
		{
			ragdoll_release(slot, reason);
			continue;
		}
		/* (asleep, its body moved by the game - thrown, still sliding from
		the death, pushed by a vehicle -: woken to follow it, with room among
		the awake; with none, once it has moved far, drawn as the game has it
		again, but not while the game's body is still flying from the death) */
		if (ragdoll->state == _ragdoll_asleep && woken_awake < RAGDOLL_ACTIVE && ragdoll->jolt != NONE &&
			ragdoll->jolt_generation == physics_jolt_generation() &&
			ragdoll_distance(&ragdoll->body, &object->object.position) > RAGDOLL_FOLLOW_WAKE)
		{
			if (TEST_FLAG(object->object.flags, _object_at_rest_bit) &&
				ragdoll_length(&object->object.translational_velocity) < 0.005f &&
				ragdoll_distance(&ragdoll->body, &object->object.position) < 0.08f)
			{
				/* (do not repeatedly re-wake a settled slope corpse for tiny
				stationary game-pill drift) */
				ragdoll->body = object->object.position;
			}
			else
			{
				physics_jolt_rig_set_active(ragdoll->jolt, TRUE);
				ragdoll->state = _ragdoll_awake;
				ragdoll->still_ticks = 0;
				ragdoll->settle_ticks = 0;
				ragdoll->settle_anchored = FALSE;
				ragdoll->awake_ticks = 0;
				ragdoll->body = object->object.position;
				ragdoll->woken = ++ragdoll_sequence;
				ragdoll_stats.woken++;
				woken_awake++;
				if (ragdolls_debug())
					platform_log("ragdolls: %08lx (%s) woken: its body moved", (unsigned long)ragdoll->object_index,
						ragdoll_object_name(ragdoll->object_index));
			}
		}
		else if (ragdoll->state == _ragdoll_asleep && ragdoll_ticks - ragdoll->started_tick < RAGDOLL_FLIGHT_TICKS)
			ragdoll->body = object->object.position;
		else if (ragdoll->state == _ragdoll_asleep &&
			ragdoll_distance(&ragdoll->body, &object->object.position) > RAGDOLL_BODY_MOVED)
		{
			ragdoll_release(slot, _ragdoll_released_body_moved);
			continue;
		}
		/* (where the game has its body this tick: the next tick's
		ragdoll_follow moves it as the body moved since) */
		{
			real_matrix4x3 const *live = (real_matrix4x3 const *)object_header_block_get(ragdoll->object_index,
				&object->object.node_matrices);

			ragdoll->game_root = live[ragdoll->particles[0].node_index].position;
			ragdoll->game_velocity = object->object.translational_velocity;
			ragdoll->blow = FALSE;
		}
		kept++;
		if (ragdoll->state == _ragdoll_asleep && ragdoll->jolt != NONE &&
			ragdoll->jolt_generation == physics_jolt_generation() && physics_jolt_rig_active(ragdoll->jolt))
		{
			if (woken_awake >= RAGDOLL_ACTIVE)
			{
				short victim = ragdoll_evict_awake(slot);

				if (victim != NONE)
				{
					ragdoll_sleep(&ragdolls[victim], "made room (woken)");
					woken_awake--;
				}
			}
			if (woken_awake >= RAGDOLL_ACTIVE)
				physics_jolt_rig_set_active(ragdoll->jolt, FALSE);
			else
			{
				ragdoll->state = _ragdoll_awake;
				ragdoll->still_ticks = 0;
				ragdoll->settle_ticks = 0;
				ragdoll->settle_anchored = FALSE;
				ragdoll->awake_ticks = 0;
				/* (if Halo's dead game pill is already at rest, keep the leash
				tapered to zero so contact wakes never yank sloped corpses uphill) */
				ragdoll->rest_ticks = (TEST_FLAG(object->object.flags, _object_at_rest_bit) &&
					ragdoll_length(&object->object.translational_velocity) < 0.005f) ?
					RAGDOLL_FOLLOW_REST_TICKS : 0;
				ragdoll->woken = ++ragdoll_sequence;
				ragdoll_stats.woken++;
				woken_awake++;
				if (ragdolls_debug())
					platform_log("ragdolls: %08lx woken by something moving", (unsigned long)ragdoll->object_index);
			}
		}
		if (ragdoll->state != _ragdoll_awake)
		{
			ragdoll_log_apart(ragdoll, object);
			continue;
		}
		awake++;
		ragdoll_stats.steps++;
		if (!ragdoll_step(ragdoll, object, &reason))
		{
			ragdoll_release(slot, reason);
			kept--;
		}
		else
			ragdoll_log_apart(ragdoll, object);
	}
	if (ragdolls_out_of_memory())
		return;
	ragdoll_stats.most_awake = MAX(ragdoll_stats.most_awake, awake);
	ragdoll_stats.most_kept = MAX(ragdoll_stats.most_kept, kept);
	elapsed = ragdoll_ms_since(started);
	if (ragdolls_debug() && elapsed > 5.0)
	{
		platform_log("ragdolls: a slow tick, %.2f ms: %.2f ms the starts, %.2f ms Jolt's step, %d awake", elapsed,
			starts_ms, step_ms, (int)awake);
	}
	if (awake)
	{
		ragdoll_stats.busy_ticks++;
		ragdoll_stats.busy_ms += elapsed;
		ragdoll_stats.most_ms = MAX(ragdoll_stats.most_ms, elapsed);
		ragdoll_stats.window_ticks++;
		ragdoll_stats.window_ms += elapsed;
		ragdoll_stats.window_most_ms = MAX(ragdoll_stats.window_most_ms, elapsed);
	}
	/* (debug.ragdolls: the cost, every ten seconds while any is kept) */
	if (ragdolls_debug() && ragdoll_ticks % (10 * TICKS_PER_SECOND) == 0 && (kept || ragdoll_stats.window_ticks))
	{
		platform_log("ragdolls: %d kept, %d awake; %lu ticks busy in 10 s, %.3f ms a tick on them, at most %.3f", (int)kept,
			(int)awake, ragdoll_stats.window_ticks, ragdoll_stats.window_ticks ?
			ragdoll_stats.window_ms / ragdoll_stats.window_ticks : 0.0, ragdoll_stats.window_most_ms);
		ragdoll_stats.window_ticks = 0;
		ragdoll_stats.window_ms = ragdoll_stats.window_most_ms = 0.0;
	}
}

/* ---------- public code: the render's side */

boolean ragdolls_pose(
	long object_index,
	real_matrix4x3 *matrices,
	short node_count)
{
	struct ragdoll const *ragdoll = ragdoll_of_object(object_index);

	if (!ragdoll || ragdoll->node_count != node_count)
		return FALSE;
	memcpy(matrices, ragdoll->pose, node_count * sizeof(real_matrix4x3));
	return TRUE;
}

real_matrix4x3 *ragdolls_drawn_pose(
	long object_index)
{
	struct ragdoll *ragdoll = ragdoll_of_object(object_index);

	if (!ragdoll)
		return NULL;
	ragdoll->drawn_frame = ragdoll_frames;
	return ragdoll->pose;
}

boolean ragdolls_body_center(
	long object_index,
	real_point3d *center)
{
	struct ragdoll const *ragdoll = ragdoll_of_object(object_index);
	struct object_datum const *object;

	if (!ragdoll || ragdoll->node_count < 1 || !(object = object_try_and_get(object_index)))
		return FALSE;
	matrix4x3_transform_point(&ragdoll->pose[0],
		&object_definition_get(object->definition_index)->object.bounding_offset, center);
	return TRUE;
}

boolean ragdolls_frame_begin(
	void)
{
	short slot;

	ragdoll_frames++;
	ragdoll_swapped.count = 0;
	for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
	{
		struct ragdoll const *ragdoll = &ragdolls[slot];
		struct object_datum *object;
		short count = ragdoll_swapped.count;

		if (ragdoll->state == _ragdoll_free || ragdoll->generation != ragdoll_generation ||
			!(object = object_try_and_get(ragdoll->object_index)))
		{
			continue;
		}
		ragdoll_swapped.objects[count] = ragdoll->object_index;
		ragdoll_swapped.centers[count] = object->object.bounding_sphere_center;
		ragdoll_swapped.radii[count] = object->object.bounding_sphere_radius;
		object->object.bounding_sphere_center = ragdoll->center;
		object->object.bounding_sphere_radius = ragdoll->radius;
		ragdoll_swapped.count++;
	}
	return ragdoll_swapped.count > 0;
}

void ragdolls_frame_end(
	void)
{
	short index;

	for (index = 0; index < ragdoll_swapped.count; index++)
	{
		struct object_datum *object = object_try_and_get(ragdoll_swapped.objects[index]);

		if (object)
		{
			object->object.bounding_sphere_center = ragdoll_swapped.centers[index];
			object->object.bounding_sphere_radius = ragdoll_swapped.radii[index];
		}
	}
	ragdoll_swapped.count = 0;
}

short ragdolls_find_rendered(
	long *result,
	short maximum,
	boolean (*unmarked)(long object_index),
	boolean (*mark)(long object_index))
{
	short slot, found = 0;

	for (slot = 0; slot < RAGDOLL_SLOTS && found < maximum; slot++)
	{
		struct ragdoll const *ragdoll = &ragdolls[slot];
		short rendered_index;

		if (ragdoll->state == _ragdoll_free || ragdoll->generation != ragdoll_generation ||
			ragdoll->drawn_cluster == NONE || !object_try_and_get(ragdoll->object_index) || !unmarked(ragdoll->object_index))
		{
			continue;
		}
		for (rendered_index = 0; rendered_index < render.rendered_cluster_count; rendered_index++)
		{
			struct rendered_cluster *rendered = rendered_cluster_get(rendered_index);

			if (render.cluster_index != NONE && rendered->cluster_index != ragdoll->drawn_cluster)
				continue;
			if (render.cluster_index == NONE ||
				render_frustum_sphere_visible(&rendered->frustum, &ragdoll->center, ragdoll->radius))
			{
				result[found++] = ragdoll->object_index;
				mark(ragdoll->object_index);
			}
			break;
		}
	}
	return found;
}

/* ---------- the console */

/* the living characters nearest the first local player's unit within range,
whose tag's name holds filter ("" any; "players": other players' units, else
none of them): at most count, nearest first; "body": the last body to die,
dead */
static short ragdoll_test_targets(
	long *targets,
	short count,
	real range,
	char const *filter,
	long *player_index_reference)
{
	long player_index = local_player_get_player_index(0);
	struct player_datum *player = player_index != NONE ? player_get(player_index) : NULL;
	struct object_datum *unit = player && player->unit_index != NONE ? object_try_and_get(player->unit_index) : NULL;
	long candidates[64];
	real distances[64];
	struct object_iterator iterator;
	struct object_datum *object;
	short candidate_count = 0;
	short found;

	*player_index_reference = player_index;
	if (!unit || count <= 0)
		return 0;
	/* ("body": the last body to die, dead) */
	if (!strcmp(filter, "body"))
	{
		object = ragdoll_last_death != NONE ? object_try_and_get(ragdoll_last_death) : NULL;
		if (!object || !TEST_FLAG(object->object.damage_flags, _object_dead_bit) ||
			ragdoll_distance(&object->object.position, &unit->object.position) > range)
		{
			return 0;
		}
		targets[0] = ragdoll_last_death;
		return 1;
	}
	object_iterator_new(&iterator, _object_mask_biped, 0);
	while ((object = (struct object_datum *)object_iterator_next(&iterator)) != NULL &&
		candidate_count < (short)NUMBEROF(candidates))
	{
		struct unit_datum const *other = (struct unit_datum const *)object;
		real distance = ragdoll_distance(&object->object.position, &unit->object.position);

		boolean players = !strcmp(filter, "players");

		if (iterator.index == player->unit_index || (other->unit.player_index != NONE) != players ||
			(!players && filter[0] && !strstr(tag_get_name(object->definition_index), filter)) ||
			TEST_FLAG(object->object.damage_flags, _object_dead_bit) || object->object.parent_object_index != NONE ||
			distance > range)
		{
			continue;
		}
		candidates[candidate_count] = iterator.index;
		distances[candidate_count] = distance;
		candidate_count++;
	}
	for (found = 0; found < count && found < candidate_count; found++)
	{
		short nearest = found, index;

		for (index = (short)(found + 1); index < candidate_count; index++)
		{
			if (distances[index] < distances[nearest])
				nearest = index;
		}
		targets[found] = candidates[nearest];
		candidates[nearest] = candidates[found];
		distances[nearest] = distances[found];
	}
	return found;
}

/* a damage effect: one whose name holds the words, else the first that is
what is wanted (a melee blow, a bullet, an explosion) */
static long ragdoll_test_effect(
	char const *kind,
	char const *words)
{
	struct tag_iterator tags;
	long tag_index, effect = NONE;

	tag_iterator_new(&tags, DAMAGE_EFFECT_DEFINITION_TAG);
	while ((tag_index = tag_iterator_next(&tags)) != NONE)
	{
		struct damage_effect_definition const *definition = damage_effect_definition_get(tag_index);
		char const *name = tag_get_name(tag_index);
		boolean melee = definition->damage.category == RAGDOLL_DAMAGE_CATEGORY_MELEE;
		boolean explosion = !melee && definition->cutoff_radius > 0.f;
		boolean wanted = !strcmp(kind, "punch") ? melee : !strcmp(kind, "boom") ? explosion :
			!melee && !explosion && strstr(name, "bullet") != NULL;

		if (!wanted)
			continue;
		if (strstr(name, words))
			return tag_index;
		if (effect == NONE)
			effect = tag_index;
	}
	return effect;
}

static void ragdoll_test_stats(
	void)
{
	struct physics_jolt_stats jolt;
	short slot, kept = 0, awake = 0;
	unsigned long released = 0;

	for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
	{
		if (!ragdoll_of_object(ragdolls[slot].object_index))
			continue;
		kept++;
		awake += ragdolls[slot].state == _ragdoll_awake;
	}
	for (slot = 0; slot < NUMBER_OF_RAGDOLL_RELEASE_REASONS; slot++)
		released += ragdoll_stats.released[slot];
	physics_jolt_get_stats(&jolt);
	platform_log("ragdolls stats: %d kept, %d awake (most %d kept, %d awake); %lu started, %lu not made, %lu asleep, "
		"%lu woken, %lu let go (%lu replaced, %lu game state replaced, %lu gone, %lu alive, %lu setting); %lu busy "
		"ticks, %.3f ms a tick on them, at most %.3f; %lu steps, %.3f ms a start; Jolt: %d bodies, %d awake, %u steps "
		"in all, %.3f ms a step, %.2f MB (at most %.2f)", (int)kept, (int)awake, (int)ragdoll_stats.most_kept,
		(int)ragdoll_stats.most_awake, ragdoll_stats.started, ragdoll_stats.rejected, ragdoll_stats.slept,
		ragdoll_stats.woken, released, ragdoll_stats.released[_ragdoll_released_replaced],
		ragdoll_stats.released[_ragdoll_released_map], ragdoll_stats.released[_ragdoll_released_gone],
		ragdoll_stats.released[_ragdoll_released_alive], ragdoll_stats.released[_ragdoll_released_setting],
		ragdoll_stats.busy_ticks, ragdoll_stats.busy_ticks ? ragdoll_stats.busy_ms / ragdoll_stats.busy_ticks : 0.0,
		ragdoll_stats.most_ms, ragdoll_stats.steps, ragdoll_stats.started ? ragdoll_stats.start_ms / ragdoll_stats.started : 0.0,
		jolt.bodies, jolt.active_bodies, jolt.steps, jolt.steps ? (double)jolt.step_ms_total / jolt.steps : 0.0,
		(double)jolt.bytes_now / 1048576.0, (double)jolt.bytes_peak / 1048576.0);
	platform_log("ragdolls stats: death animations watched %lu ticks, %.4f ms a tick; due: %lu explosion, %lu melee, "
		"%lu vehicle, %lu big blow, %lu headshot, %lu in the air, %lu seat, %lu no animation, %lu no airborne death, "
		"%lu animation over, %lu key frame, %lu falling, %lu meeting the level, %lu landed, %lu partway",
		ragdoll_stats.watched,
		ragdoll_stats.watched ? ragdoll_stats.watch_ms / ragdoll_stats.watched : 0.0,
		ragdoll_stats.handoffs[_ragdoll_handoff_explosion], ragdoll_stats.handoffs[_ragdoll_handoff_melee],
		ragdoll_stats.handoffs[_ragdoll_handoff_vehicle], ragdoll_stats.handoffs[_ragdoll_handoff_blow],
		ragdoll_stats.handoffs[_ragdoll_handoff_headshot], ragdoll_stats.handoffs[_ragdoll_handoff_airborne],
		ragdoll_stats.handoffs[_ragdoll_handoff_seat], ragdoll_stats.handoffs[_ragdoll_handoff_no_animation],
		ragdoll_stats.handoffs[_ragdoll_handoff_no_airborne_animation],
		ragdoll_stats.handoffs[_ragdoll_handoff_animation_over], ragdoll_stats.handoffs[_ragdoll_handoff_key_frame],
		ragdoll_stats.handoffs[_ragdoll_handoff_fallen], ragdoll_stats.handoffs[_ragdoll_handoff_impact],
		ragdoll_stats.handoffs[_ragdoll_handoff_landed], ragdoll_stats.handoffs[_ragdoll_handoff_time]);
}

/* (the tests) the target's head: the hit geometry's node (NONE: none) and
its model node's place in origin */
static short ragdoll_test_head(
	long object_index,
	struct object_datum *object,
	real_point3d *origin)
{
	struct object_definition *definition = object_definition_get(object->definition_index);
	struct collision_model const *collision = definition->object.collision_model.index != NONE ?
		collision_model_definition_get(definition->object.collision_model.index) : NULL;
	struct model const *model = definition->object.model.index != NONE ?
		model_definition_get(definition->object.model.index) : NULL;
	real_matrix4x3 const *live = (real_matrix4x3 const *)object_header_block_get(object_index,
		&object->object.node_matrices);
	short node_count = (short)(object->object.node_matrices.size / (short)sizeof(real_matrix4x3));
	short index;

	for (index = 0; model && index < node_count && index < model->nodes.count; index++)
	{
		if (ragdoll_name_has(TAG_BLOCK_GET_ELEMENT(&model->nodes, index, struct model_node)->name, "head"))
		{
			*origin = live[index].position;
			break;
		}
	}
	for (index = 0; collision && index < collision->nodes.count; index++)
	{
		if (ragdoll_name_has(TAG_BLOCK_GET_ELEMENT(&collision->nodes, index, struct collision_node)->name, "head"))
			return index;
	}
	return NONE;
}

/* (the tests) a vehicle (the first whose tag's name holds words) driven
into the target from the way it faces, 1.6 world units off, at 23 m/s: the
game's own hit (physics_compute_biped_vehicle_collision) */
static void ragdoll_test_ram(
	long target_index,
	char const *words)
{
	struct object_datum *target = object_try_and_get(target_index);
	struct object_placement_data data;
	struct tag_iterator tags;
	long tag_index, vehicle = NONE, made;
	real_vector3d toward;

	tag_iterator_new(&tags, VEHICLE_DEFINITION_TAG);
	while ((tag_index = tag_iterator_next(&tags)) != NONE)
	{
		if (strstr(tag_get_name(tag_index), words))
		{
			vehicle = tag_index;
			break;
		}
	}
	if (!target || vehicle == NONE)
	{
		platform_log("ragdolls test: no \"%s\" vehicle", words);
		return;
	}
	toward = target->object.forward;
	toward.k = 0.f;
	if (ragdoll_normalize(&toward) < 1e-5f)
		toward = *global_forward3d;
	object_placement_data_new(&data, vehicle, NONE);
	data.position = target->object.position;
	ragdoll_move(&data.position, &toward, 1.6f);
	data.position.z += 0.15f;
	data.forward.i = -toward.i;
	data.forward.j = -toward.j;
	data.forward.k = 0.f;
	data.up = *global_up3d;
	data.translational_velocity.i = -toward.i * (23.f / 3.048f / TICKS_PER_SECOND);
	data.translational_velocity.j = -toward.j * (23.f / 3.048f / TICKS_PER_SECOND);
	data.translational_velocity.k = 0.f;
	made = object_new(&data);
	platform_log("ragdolls test: %s driven at %08lx (%s): %08lx", tag_get_name(vehicle), (unsigned long)target_index,
		ragdoll_object_name(target_index), (unsigned long)made);
}

/* (the tests) a Warthog where the player stands, facing its way, and the
player in its driver's seat: debug.test_input's move then drives it into
what "ragdolls spawn" stood in front (a vehicle's hit as one comes in play,
driven, not coasting: an empty vehicle on its wheels brakes) */
static void ragdoll_test_drive(
	void)
{
	long player_index = local_player_get_player_index(0);
	struct player_datum *player = player_index != NONE ? player_get(player_index) : NULL;
	struct object_datum *unit = player && player->unit_index != NONE ? object_try_and_get(player->unit_index) : NULL;
	struct object_placement_data data;
	struct tag_iterator tags;
	long tag_index, vehicle = NONE, made;
	struct object_datum *driven;

	tag_iterator_new(&tags, VEHICLE_DEFINITION_TAG);
	while ((tag_index = tag_iterator_next(&tags)) != NONE)
	{
		if (strstr(tag_get_name(tag_index), "warthog") && !strstr(tag_get_name(tag_index), "rocket"))
		{
			vehicle = tag_index;
			break;
		}
	}
	if (!unit || vehicle == NONE)
	{
		platform_log("ragdolls test: no player or no Warthog to drive");
		return;
	}
	object_placement_data_new(&data, vehicle, NONE);
	data.position = unit->object.position;
	data.position.z += 0.3f;
	data.forward = unit->object.forward;
	data.forward.k = 0.f;
	if (ragdoll_normalize(&data.forward) < 1e-5f)
		data.forward = *global_forward3d;
	data.up = *global_up3d;
	made = object_new(&data);
	if (made == NONE)
		return;
	unit_scripting_enter_vehicle(player->unit_index, made, "W-driver");
	driven = object_try_and_get(player->unit_index);
	platform_log("ragdolls test: %s %08lx, the player %s", tag_get_name(vehicle), (unsigned long)made,
		driven && driven->object.parent_object_index == made ? "driving it" : "not in it");
}

/* (the tests) count characters of the player's own kind (or, with kind,
the first biped whose tag's name holds it: "grunt") stood in a row, 3 m
apart, distance world units in front of the player, facing it */
static void ragdoll_test_spawn(
	short count,
	real distance,
	char const *kind)
{
	long player_index = local_player_get_player_index(0);
	struct player_datum *player = player_index != NONE ? player_get(player_index) : NULL;
	struct object_datum *unit = player && player->unit_index != NONE ? object_try_and_get(player->unit_index) : NULL;
	real_vector3d forward, side;
	short index;
	long definition_index;

	if (!unit)
		return;
	definition_index = unit->definition_index;
	if (kind && *kind)
	{
		struct tag_iterator tags;
		long tag_index;

		definition_index = NONE;
		tag_iterator_new(&tags, BIPED_DEFINITION_TAG);
		while ((tag_index = tag_iterator_next(&tags)) != NONE)
		{
			if (strstr(tag_get_name(tag_index), kind))
			{
				definition_index = tag_index;
				break;
			}
		}
		if (definition_index == NONE)
		{
			platform_log("ragdolls test: no \"%s\" biped in this map", kind);
			return;
		}
	}
	forward = unit->object.forward;
	forward.k = 0.f;
	if (ragdoll_normalize(&forward) < 1e-5f)
		forward = *global_forward3d;
	side.i = -forward.j;
	side.j = forward.i;
	side.k = 0.f;
	for (index = 0; index < PIN(count, 1, 8); index++)
	{
		struct object_placement_data data;
		long made;

		object_placement_data_new(&data, definition_index, NONE);
		data.position = unit->object.position;
		ragdoll_move(&data.position, &forward, distance);
		ragdoll_move(&data.position, &side, (index - (count - 1) * 0.5f) * 1.0f);
		data.position.z += 0.1f;
		data.forward.i = -forward.i;
		data.forward.j = -forward.j;
		data.forward.k = 0.f;
		data.up = *global_up3d;
		made = object_new(&data);
		platform_log("ragdolls test: %s stood up: %08lx", tag_get_name(definition_index), (unsigned long)made);
	}
}

/* (the tests) a grenade's blast beside, a shot or a melee blow from the
player at, or a plain kill of each target */
static void ragdoll_test_hit(
	char const *word,
	short count,
	real range,
	char const *filter)
{
	long targets[RAGDOLL_SLOTS * 2];
	long player_index;
	short found = ragdoll_test_targets(targets, (short)PIN(count, 0, (int)NUMBEROF(targets)), range, filter,
		&player_index);
	struct player_datum *player = player_index != NONE ? player_get(player_index) : NULL;
	struct object_datum *attacker = player && player->unit_index != NONE ? object_try_and_get(player->unit_index) : NULL;
	long effect = NONE;
	short index, head;

	if (!strcmp(word, "punch"))
		effect = ragdoll_test_effect(word, "melee");
	else if (!strcmp(word, "shoot") || !strcmp(word, "headshot") || !strcmp(word, "backshot"))
		effect = ragdoll_test_effect("shoot", "assault rifle");
	else if (!strcmp(word, "boom"))
		effect = ragdoll_test_effect(word, "frag grenade\\explosion");
	for (index = 0; index < found; index++)
	{
		struct object_datum *target = object_try_and_get(targets[index]);
		struct damage_data damage;

		if (!target)
			continue;
		ragdoll_last_death = targets[index];
		if (!strcmp(word, "ram"))
		{
			ragdoll_test_ram(targets[index], "warthog");
			continue;
		}
		if (effect == NONE)
		{
			platform_log("ragdolls test: %08lx (%s) killed", (unsigned long)targets[index], ragdoll_object_name(targets[index]));
			damage_kill_object_for_player(targets[index], player_index);
			continue;
		}
		damage_data_new(&damage, effect);
		damage.scale = 1.f;
		if (player)
		{
			damage.owner_player_index = player_index;
			damage.owner_object_index = player->unit_index;
			damage.owner_team_index = (short)player->team_index;
		}
		if (!strcmp(word, "boom"))
		{
			/* (at its feet, a little beside it) */
			damage.origin = target->object.position;
			damage.origin.x += 0.15f;
			damage.origin.y += 0.1f;
			damage.origin.z += 0.05f;
			damage.epicenter = damage.origin;
			scenario_location_from_point(&damage.location, &damage.origin);
			platform_log("ragdolls test: %s beside %08lx (%s)", tag_get_name(effect), (unsigned long)targets[index],
				ragdoll_object_name(targets[index]));
			area_of_effect_cause_damage(&damage, NONE);
			continue;
		}
		/* (at its chest, from the player: lethal; a headshot at its head's
		hit geometry; a shot from behind along the way it faces) */
		damage.origin = target->object.position;
		damage.origin.z += 0.2f;
		if (attacker)
		{
			damage.direction.i = target->object.position.x - attacker->object.position.x;
			damage.direction.j = target->object.position.y - attacker->object.position.y;
			damage.direction.k = 0.f;
		}
		else
			damage.direction = *global_forward3d;
		if (!strcmp(word, "backshot"))
		{
			damage.direction = target->object.forward;
			damage.direction.k = 0.f;
		}
		head = !strcmp(word, "headshot") ? ragdoll_test_head(targets[index], target, &damage.origin) : NONE;
		damage.epicenter = damage.origin;
		ragdoll_normalize(&damage.direction);
		scenario_location_from_point(&damage.location, &damage.origin);
		damage.multiplier = 100.f;
		platform_log("ragdolls test: %s %s %08lx (%s)%s", tag_get_name(effect), !strcmp(word, "punch") ? "punches" : "shoots",
			(unsigned long)targets[index], ragdoll_object_name(targets[index]), head != NONE ? " in the head" :
			!strcmp(word, "backshot") ? " from behind" : "");
		object_cause_damage(&damage, targets[index], head, NONE, NONE, NULL);
	}
	platform_log("ragdolls test: %s, %d of %d within %.1f", word, (int)found, (int)count, (double)range);
}

/* (the tests) the debug camera distance from the last ragdoll's middle, yaw
degrees about it from the way its body faced at the death (0 in front),
pitch up */
static void ragdoll_test_camera(
	real distance,
	real yaw,
	real pitch)
{
	struct ragdoll const *last = NULL;
	struct object_datum *object = NULL;
	real facing, up;
	real_point3d position, center;
	long shown = NONE;
	real_vector3d forward;
	short slot;

	for (slot = 0; slot < RAGDOLL_SLOTS; slot++)
	{
		if (ragdoll_of_object(ragdolls[slot].object_index) && (!last || ragdolls[slot].started > last->started))
			last = &ragdolls[slot];
	}
	/* (the last body to die, its ragdoll's middle or, its death animation
	still playing, its own) */
	object = ragdoll_last_death != NONE ? object_try_and_get(ragdoll_last_death) : NULL;
	if (object)
	{
		shown = ragdoll_last_death;
		last = ragdoll_of_object(ragdoll_last_death);
		center = last ? last->center : object->object.bounding_sphere_center;
	}
	else if (last && (object = object_try_and_get(last->object_index)) != NULL)
	{
		shown = last->object_index;
		center = last->center;
	}
	if (!object || local_player_get_next(NONE) == NONE)
	{
		platform_log("ragdolls cam: no ragdoll");
		return;
	}
	facing = (real)atan2(object->object.forward.j, object->object.forward.i) + RAGDOLL_DEGREES(yaw);
	up = RAGDOLL_DEGREES(pitch);
	position.x = center.x + distance * (real)cos(facing) * (real)cos(up);
	position.y = center.y + distance * (real)sin(facing) * (real)cos(up);
	position.z = center.z + distance * (real)sin(up);
	ragdoll_between(&position, &center, &forward);
	ragdoll_normalize(&forward);
	/* (debug_camera_set's pose: x y z, yaw, pitch and roll in degrees, the
	field of view) */
	{
		char pose[128];

		sprintf(pose, "%.3f %.3f %.3f %.3f %.3f 0 70", (double)position.x, (double)position.y, (double)position.z,
			atan2(forward.j, forward.i) * 180.0 / 3.14159265358979,
			asin(forward.k < -1.f ? -1.0 : forward.k > 1.f ? 1.0 : (double)forward.k) * 180.0 / 3.14159265358979);
		camera_pose_set(pose);
	}
	platform_log("ragdolls cam: %08lx (%s) from %.2f %.2f %.2f", (unsigned long)shown,
		ragdoll_object_name(shown), (double)position.x, (double)position.y, (double)position.z);
}

boolean ragdolls_command(
	char const *arguments)
{
	char word[16] = "", filter[32] = "";
	float a = 3.f, b = 10.f, c = 0.f;

	if (!arguments)
		return FALSE;
	sscanf(arguments, " %15s %f %f %f", word, &a, &b, &c);
	sscanf(arguments, " %*s %*f %*f %31s", filter);
	if (!strcmp(word, "stats"))
	{
		ragdoll_test_stats();
		return TRUE;
	}
	/* (the tests: debug.ragdolls, in a local game only: not one it joined,
	nor one it hosts, where they would kill or hurt other people's players) */
	if (!ragdolls_debug() || game_connection() != _game_connection_local)
	{
		platform_log("ragdolls: \"%s\": the tests need debug.ragdolls and a local game", arguments);
		return FALSE;
	}
	if (!strcmp(word, "boom") || !strcmp(word, "shoot") || !strcmp(word, "punch") || !strcmp(word, "kill") ||
		!strcmp(word, "headshot") || !strcmp(word, "backshot") || !strcmp(word, "ram"))
	{
		ragdoll_test_hit(word, (short)a, b, filter);
		return TRUE;
	}
	if (!strcmp(word, "spawn"))
	{
		ragdoll_test_spawn((short)a, b, filter);
		return TRUE;
	}
	if (!strcmp(word, "drive"))
	{
		ragdoll_test_drive();
		return TRUE;
	}
	if (!strcmp(word, "cam"))
	{
		ragdoll_test_camera(a, b, c);
		return TRUE;
	}
	/* (Jolt's allocations refused from the count-th on, as the C heap
	refuses one: the ragdolls stop, the game goes on) */
	if (!strcmp(word, "nomemory"))
	{
		physics_jolt_refuse_allocations_after(a >= 1.f ? (unsigned int)a : 1);
		platform_log("ragdolls test: Jolt's allocations refused from the %u-th on", a >= 1.f ? (unsigned int)a : 1);
		return TRUE;
	}
#ifdef HALO_CAPTURE
	/* (a screenshot, as the screenshot key takes one: capture.c) */
	if (!strcmp(word, "shot"))
	{
		void capture_request_screenshot(void);

		capture_request_screenshot();
		return TRUE;
	}
#endif
	platform_log("ragdolls: unknown \"%s\" (stats, boom, shoot, headshot, backshot, punch, ram, kill, spawn, cam, nomemory, shot)",
		arguments);
	return FALSE;
}

#endif // HALO_PORT_RAGDOLLS
