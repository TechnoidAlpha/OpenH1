/*
BOTS.C

Computer players (bots) for the multiplayer games this computer hosts
(bots.count): the lobby of a Slayer game, local (split screen) or system link
or internet, takes as many as the setting asks for (network_server_manager.c
adds them, and in a network game makes room for the players who join:
bots.make_room), and each plays as a player does -
spawns, respawns, scores, is in the scores and the game's rules - with its
controls from here instead of a controller: the game tick takes every bot's
action from bots_update_actions (players_update_before_game), where a
player's comes from its pad. A bot has no view: nothing is drawn for it.

What a bot does each tick, in a player's terms:

- It looks for enemies (every third tick, the bots in turn): the nearest
  player of the other team (anyone in a game without teams) within its
  sight's reach and field of view whom a line of sight reaches (the AI's own
  sight test: the level, vehicles, scenery and machines block it); one in
  active camouflage only by a chance at each look, as people are fooled now
  and then (the shimmer of one near, moving, in the centre of its view; a
  shot's flicker, a shield's flare), and lost by one too ("active
  camouflage" below); and it notices who shot it.
- It reacts after a moment (its skill's reaction time, each target's its
  own, spread as people's are: until then it goes on as it was), then turns
  towards the target as a player's hand does (a spring: the less skilled flick past
  the target and come back), with an aim error that settles while it keeps
  the target in sight but never to nothing ("the aim's hand": a wander, its
  form's streaks, a flinch when hit, a target's change of motion taken in
  late), aims where its weapon is best (the sniper rifle and the pistol at
  the head once the shield is down, rockets and the fuel rod gun
  at the feet, the rest at the body; the less skilled go for the head less
  often), leads a moving target by its weapon's projectile speed, and fires
  in bursts while its aim is near the target (released between bursts, so
  semi-automatic weapons fire too). It plays as players do close up
  (bots_bot_fight_close): opens on a whole shield at middle range with a
  grenade now and then, goes in with a grenade and a blow, shoots the
  shield down with the pistol and strikes, and strikes at a blow's reach
  (the engine's), and throws a grenade at middle range now and then. It
  strafes one way and the other about every second while its target's aim
  is off it and turns about once it reacts to the aim on it, now and then
  stands its ground to fire at range (crouched now and then) while no one
  aims at it, keeps its distance and backs away with its shield low. It
  jumps as people do, from a run, some three seconds apart in a fight, now
  and then out of one. Its presses are held a moment, as a finger holds a
  button. Walking, it looks about as well as where it goes, turning in slow
  sweeps.
- Its shield down in a fight it cannot win soon, it backs off to cover
  (out of the enemy's sight, a health pack when hurt) to let the shield
  come back; badly hurt, it goes for a health pack.
- Otherwise it goes where an enemy was last seen, else about the map (the
  player starting locations, the weapon and item spawns), most often to the
  place nearest where an enemy it knows of was (bots_knowledge.h: what it
  and, a callout's delay later, its team saw; no motion tracker of others'
  places, but in Duel its opponent's, told it once a second, and it goes to
  the ground the opponent stands on), now and then near a teammate; it goes
  for the power weapons and powerups, timing their spawns by the game's
  clock as a player does and believing an item is there as it last saw
  the spawn; now and then it
  picks up a better weapon lying near (the action button, as a player holds
  it), swaps to the weapon better for the range in a fight, and to its
  other weapon when this one is empty. With bots.tactics a team's bots
  also play together (bots_tactics.h).
- It walks the paths the campaign's AI finds: the engine's own pathfinding
  over the level's walkable surfaces (source/ai/path.c), which every stock
  multiplayer map carries (tool builds it with the structure BSP: Blood
  Gulch has 2807 walkable surfaces of 4916; only the AI's placements,
  encounters and firing positions are missing). A bot that stops moving
  jumps and sidesteps, then finds another path. The multiplayer maps were
  never made for the AI, and the bots' searches read their own copy of the
  walkable surfaces: those with no room above them (a floor going on under
  a wall: Longest's bases) closed a few a tick from the game's start, and
  those under scenery or a machine the path's obstacle avoidance once found
  no way past (Sidewinder's blast door between the bases) closed from then
  on. A goal on ground the walkable surfaces do not reach is gone to as near
  as they go and on with jumps; an item it finds no way to is left be a
  while. It goes by a teleporter when that is the shorter way (the searches
  know nothing of them: the way to the entrance, then on from the exit).
  Bots in each other's way give way by their order.
- On a map with open ground it uses the vehicles (bots.vehicles,
  bots_vehicles.h) as people do: it gets into a teammate's Warthog near it
  (the gun first), and drives a Warthog, a Ghost or a Scorpion or flies a
  Banshee it finds near (three lives of four), its look steering as a
  player's does, along its paths' steps it has room to drive straight to
  (its searches kept off surfaces with no vehicle's height of room above,
  and off places drivers twice got stuck on the way to);
  it runs players down, circles a fight for its Warthog's gunner, fires and
  strafes in a Ghost, keeps a Scorpion's range, makes strafing runs in a
  Banshee and keeps it clear of the ground, the level and the map's edges,
  puts an overturned vehicle back on its wheels, and gets out of one
  overturned, stuck, left without a driver or standing still, or badly hurt
  beside an enemy.

Skill (bots.skill): easy, normal, heroic, legendary - how soon it reacts,
how far and how wide it sees, how large its aim error is, how fast that
settles and what it never settles below, how fast and how steadily its hand
turns and follows, how hard a hit knocks its aim, how tight its shots must
be before it fires. halo.log's minute line has the aim's tally: each weapon
family's rounds that struck of those fired.

The simulation: a bot decides from the game state at the tick and its own
random numbers (seeded per bot and game), and its path searches run in the
tick, so the bots do the same in two runs of the same input. Nothing of a
bot is in the game state: multiplayer games are never saved. Only the
machine that hosts the game runs the bots. In a system link or internet
game each bot is a player of a machine with no connection (bots.h), and
the host's tick takes its controls as it takes a remote player's input and
gives them to the clients with the others' (the relayed input:
update_server_take_bot_action), so a client replays a bot as any other
machine's player, and an OpenCE client sees an ordinary player: no message
of the network protocol changes. bots_update_actions does nothing on a
client. debug.bot_player has a bot of its own drive the first local player
too (the trailer's captures: the camera rides with a fighter). halo.log has
the map's preparation and each minute of play's bots line: the searches and how many failed, the times a bot stood stuck, shots
and each bot's kills and deaths; debug.bot_trace logs each bot's state.
*/

#include "cseries.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "game/game_allegiance.h"
#include "game/players.h"
#include "objects/objects.h"
#include "units/units.h"
#include "units/unit_definitions.h"
#include "units/bipeds.h"
#include "items/items.h"
#include "items/weapons.h"
#include "items/weapon_definitions.h"
#include "items/projectile_definitions.h"
#include "physics/collisions.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "structures/structure_bsp_definitions.h"
#include "physics/collision_bsp_definitions.h"
#include "networking/network_game_globals.h"
#include "ai/path.h"
#include "devices/devices.h"
#include "devices/device_definitions.h"
#include "tag_files/tag_groups.h"
#include "tag_files/tag_files.h"
#include "cache/cache_files.h"

#include "bots.h"
#include "math/real_math.h"
#include "bots_knowledge.h"
#include "bots_tactics.h"
#include "bots_profile.h"
#include "bots_vehicles.h"
#include "bots_objectives.h"
#include "royale.h"
#include "duel.h"
#include "bots_royale.h"
#include "bots_command.h"
#include "glassed_ai.h"
#include "glassed_ai_rules.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* source/game/player_queues_new.c */
void update_server_take_bot_action(long absolute_player_index, struct player_action const *action);

/* port/linux/game/network_test.c */
boolean network_test_hooks(void);

/* port/linux/src/port_config.c */
const char *config_string(char const *name);
long config_integer(char const *name);
int config_boolean(char const *name);
unsigned long config_changes(void);
void platform_log(char const *format, ...);

/* ---------- constants */

#define BOTS_PI 3.14159265f
#define BOTS_DEGREES (BOTS_PI / 180.0f)
/* the most places a bot roams to (player starting locations, item spawns,
the map profile's places) */
#define BOTS_MAXIMUM_ROAM_POINTS 160
/* the path searches the bots make in one tick (each up to the engine's
1024 surfaces); a bot whose search waits asks again next tick */
#define BOTS_SEARCHES_A_TICK 3
/* the bots' size as the path searches know it (a biped's radius) */
#define BOTS_PATH_RADIUS 0.25f
/* how near a path's step a bot is when it has reached it (across) */
#define BOTS_STEP_REACHED 0.35f
/* a pathfinding surface's flag: walkable (path.c's) */
#define BOTS_PATHFINDING_WALKABLE_BIT 6
/* the ticks a press is held, as a player's finger holds a button (a tenth
of a second) */
#define BOTS_PRESS_TICKS 3
/* the teleporters the bots know of on a map (each entrance, with its exit) */
#define BOTS_MAXIMUM_TELEPORTERS 16
/* the items a bot remembers it found no way to, at once */
#define BOTS_UNREACHABLE_ITEMS 8
/* how near a driven path's step a vehicle is when it has reached it */
#define BOTS_DRIVE_STEP_REACHED 2.5f
/* the furthest a bot goes to a vehicle to drive it, and to ride a
teammate's */
#define BOTS_VEHICLE_DRIVE_REACH 28.0f
#define BOTS_VEHICLE_RIDE_REACH 26.0f
/* crowd-repulsion (14 wu, >= 2 mates) and cross-map power item contest limits */
#define BOTS_CROWD_RADIUS 14.0f
#define BOTS_CROWD_LIMIT 2
#define BOTS_POWER_REACH 140.0f
#define BOTS_POWER_MAX_TEAM_CLAIMANTS 2

enum
{
	_bots_skill_easy = 0,
	_bots_skill_normal,
	_bots_skill_heroic,
	_bots_skill_legendary,
	NUMBER_OF_BOTS_SKILLS,
};

/* where a bot is going */
enum
{
	_bots_goal_none = 0,
	_bots_goal_enemy,
	_bots_goal_roam,
	/* a better weapon to pick up */
	_bots_goal_item,
	/* a vehicle to board (bots.vehicles, debug.bot_player_vehicle), or to
	put back on its wheels */
	_bots_goal_vehicle,
	/* cover, to let its shield come back */
	_bots_goal_cover,
	/* a power item's spawn, to be there as it comes back */
	_bots_goal_power,
	/* where its team asks it to be (bots_tactics.h): after a teammate's
	killer, closing in, falling back, with a human, back to a teammate */
	_bots_goal_tactic,
	/* its game's objective (bots_objectives.h): a flag or ball to take, its
	flag home, a hill, its flag to defend, a carrier to hunt or escort */
	_bots_goal_objective,
};

/* a weapon's family, as the bots aim it (bots_weapon_kind) */
enum
{
	_bots_family_other = 0,
	_bots_family_assault_rifle,
	/* the pistol (not the plasma pistol) */
	_bots_family_pistol,
	_bots_family_sniper,
	/* the rocket launcher, the fuel rod gun: a blast */
	_bots_family_explosive,
	/* the plasma rifle and pistol, the needler */
	_bots_family_plasma,
	NUMBER_OF_BOTS_FAMILIES,
};

/* active camouflage as a bot sees it (bots_camo_*): a running player's
speed (world units a tick: a cyborg's 2.25 a second); the distance at which
a camouflaged player's shimmer is half as plain as close by, and its
giveaways half as plain (the flash of a shot, a shield's flare); the
giveaways' rates a second (before the skill's camo_notice): the camouflage
gone (units.c's active_camouflage under 1: a shot's flicker, a hit, its
fading in and out, a rate this many times the part gone), a shot (fading
over half a second), a hit (the object's current damage: its shield's
flare, two seconds), a blow; the ticks a camouflaged target counts as
tracked since it was seen (a look every third tick: missed once, lost) */
#define BOTS_CAMO_RUN_SPEED (2.25f / TICKS_PER_SECOND)
#define BOTS_CAMO_NEAR 8.0f
#define BOTS_CAMO_GIVEAWAY_NEAR 25.0f
#define BOTS_CAMO_FLICKER_RATE 20.0f
#define BOTS_CAMO_FIRED_RATE 2.0f
#define BOTS_CAMO_HURT_RATE 2.0f
#define BOTS_CAMO_MELEE_RATE 6.0f
#define BOTS_CAMO_TRACK_TICKS 6

/* how a camouflaged enemy moves and gives itself away, as the camo tally
of halo.log's minute line sorts it (bots_camo_state): quiet and still,
walking or running; or giving itself away (firing, hit, a blow, its
camouflage flickering) */
enum
{
	_bots_camo_still = 0,
	_bots_camo_walking,
	_bots_camo_running,
	_bots_camo_giveaway,
	NUMBER_OF_BOTS_CAMO_STATES,
};
/* the tally's distances (under 5, 10, 20 world units, and further) */
#define BOTS_CAMO_BANDS 4

/* how far a player's blow reaches (world units from the head: the rays of
unit_cause_player_melee_damage), to the target's surface */
#define BOTS_MELEE_REACH 0.8f

/* within this many degrees of its mark a bot's hand follows it; further
off it flicks (bots_aim_plan) */
#define BOTS_FLICK_DEGREES 3.0f

/* the play a bot is in the middle of, close up (bots_bot_fight) */
enum
{
	_bots_combo_none = 0,
	/* a grenade, then shooting */
	_bots_combo_grenade_shoot,
	/* a grenade, then in for a blow */
	_bots_combo_grenade_blow,
	/* shooting the shield down (the pistol), then in for a blow; or in
	for a blow with a weapon that only strikes */
	_bots_combo_shoot_blow,
};

/* where on its target a bot aims (bots_aim_point_kind) */
enum
{
	_bots_aim_body = 0,
	_bots_aim_head,
	/* the ground at its feet (a blast's reach) */
	_bots_aim_feet,
};

/* ---------- structures */

struct bots_skill_definition
{
	char const *name;
	/* seconds from first seeing an enemy to its hand moving to it, about
	(the median: each target's is its own, bots_reaction_ticks) */
	real reaction_seconds;
	/* how far it sees an enemy (world units), and how wide (degrees) */
	real sight_distance;
	real field_of_view_degrees;
	/* the aim error on taking a target (degrees), and the seconds it takes
	to settle to a third */
	real aim_error_degrees;
	real aim_settle_seconds;
	/* the most it turns a tick (degrees) */
	real turn_degrees_per_tick;
	/* its hand on the aim (bots_turn): a spring of this frequency (radians
	a second) and damping (1 settles on the mark; less flicks past it and
	comes back, as a less practised hand does) */
	real aim_frequency;
	real aim_damping;
	/* the error it never settles below: a slow wander of its aim of this
	size (degrees, about; scaled by its form and by its own moves), and the
	flinch of its aim when it is hit (degrees, for a hit that takes half
	of its health or its shield) */
	real aim_floor_degrees;
	real flinch_degrees;
	/* how much of a target's crossing of its view its hand follows, and the
	fastest it follows (radians a second): a faster target is trailed */
	real track_gain;
	real track_most;
	/* the chance a second the sniper rifle fires early, as the flick
	crosses the target */
	real early_shot_chance;
	/* fires while the aim is within this many times the target's size */
	real fire_cone;
	/* how much of a moving target's lead it takes (0 none, 1 all) */
	real lead;
	/* the chance it opens a fight with a grenade (at middle range, the
	target's shield up), and goes in with a grenade and a blow close up (and
	a quarter of it a second, a grenade in a fight at middle range); the
	chance it takes a chance to jump (bots_bot_jump) */
	real grenade_chance;
	real jump_chance;
	/* the ticks of a burst, and of a pause between bursts */
	short burst_ticks;
	short pause_ticks;
	/* the chance it goes for the head with a weapon that wants it (the
	sniper rifle, the pistol, on a target whose shield is down), taken for
	each target and every two seconds (bots_aim_head_wanted) */
	real head_chance;
	/* aimed at, the seconds until it strafes the other way, and the chance
	it does (bots_strafe) */
	real dodge_reaction_seconds;
	real dodge_chance;
	/* active camouflage (bots_camo_*): how quickly it notices a camouflaged
	enemy (a rate a second, for one running in the centre of its view at
	BOTS_CAMO_NEAR) and loses one it fights (a rate a second, for one
	crossing its view at a run), each also as the enemy gives itself away */
	real camo_notice;
	real camo_lose;
	/* the hand's lag on a target crossing its view (seconds: it trails one
	by its crossing's speed times this, as people's aim does: measured in an
	internet game, 2.8 degrees behind one crossing at 15 to 40 degrees a
	second, 5.1 at 40 to 80), and the wander the crossing adds (radians for
	a radian a second) */
	real track_lag_seconds;
	real track_noise;
	/* a flick (bots_aim_plan): its end off the mark by this part of its
	size, about (the spread), and past it by this part on the whole (the
	bias); the seconds before it corrects (a sub-movement after it sees
	where the last one ended) */
	real flick_spread;
	real flick_bias;
	real correction_seconds;
	/* the chance it takes a second look at a new target before its hand
	moves (a hesitation: bots_reaction_ticks) */
	real hesitate_chance;
	/* how far off its judgement of a blow's reach is (a part of the reach,
	about: bots_blow_judge) */
	real blow_misjudge;
};

static struct bots_skill_definition const bots_skills[NUMBER_OF_BOTS_SKILLS] =
{
	{ "easy", 0.70f, 30.0f, 100.0f, 12.0f, 1.4f, 8.0f, 7.0f, 0.65f, 1.1f, 4.0f, 0.70f, 1.5f, 0.6f, 1.6f, 0.3f, 0.20f,
		0.10f, 6, 14, 0.35f, 0.60f, 0.40f, 0.5f, 1.2f, 0.22f, 0.06f, 0.16f, 0.05f, 0.20f, 0.30f, 0.35f },
	{ "normal", 0.48f, 42.0f, 120.0f, 7.0f, 0.9f, 13.0f, 9.0f, 0.85f, 0.6f, 3.0f, 0.80f, 2.2f, 0.4f, 1.3f, 0.7f, 0.40f,
		0.25f, 9, 9, 0.6f, 0.40f, 0.65f, 0.8f, 0.8f, 0.18f, 0.05f, 0.12f, 0.03f, 0.16f, 0.20f, 0.25f },
	{ "heroic", 0.38f, 50.0f, 140.0f, 4.0f, 0.6f, 20.0f, 15.0f, 0.9f, 0.45f, 1.8f, 0.88f, 3.0f, 0.15f, 1.2f, 0.8f,
		0.60f, 0.40f, 12, 6, 0.85f, 0.30f, 0.85f, 1.1f, 0.55f, 0.14f, 0.045f, 0.09f, 0.025f, 0.13f, 0.12f, 0.18f },
	{ "legendary", 0.30f, 60.0f, 160.0f, 2.2f, 0.35f, 30.0f, 20.0f, 1.0f, 0.3f, 1.2f, 0.95f, 4.0f, 0.05f, 1.25f, 1.0f,
		0.75f, 0.50f, 16, 4, 1.0f, 0.20f, 1.00f, 1.5f, 0.35f, 0.11f, 0.04f, 0.07f, 0.02f, 0.10f, 0.06f, 0.12f },
};

struct bots_bot
{
	long player_index;
	long unit_index;
	unsigned long random;

	/* where it looks (radians) */
	real yaw;
	real pitch;
	/* debug.bot_player's (the trailer's camera: its own weapon, vehicle and
	grenades), and its steady hand (not with debug.bot_player_skill: its
	aim and blows a bot's of the skill's) */
	boolean smooth;
	boolean steady;
	/* how fast its aim turns now (radians a second), carried from tick to
	tick: it turns as a player's hand does (bots_turn) */
	real yaw_rate;
	real pitch_rate;
	/* the direction to the target at its last aimed tick (radians), and that
	tick: how fast the target crosses the view, which the aim tracks */
	real target_yaw;
	real target_pitch;
	long target_aim_tick;

	/* its target */
	long target_player_index;
	long target_seen_tick;
	long target_first_seen_tick;
	/* the ticks from first seeing this target to its hand moving to it
	(bots_reaction_ticks) */
	long reaction_ticks;
	real_point3d target_last_position;
	long target_last_surface_index;
	real aim_error_yaw;
	real aim_error_pitch;
	/* its aim's wander, which never settles: a point going round the mark
	(radians off it, across and up), at an angle (radians) that turns at a
	spin (radians a tick) that wanders, and at a distance (a part of the
	skill's floor) that wanders between 0.4 and 1.6; its form (its error's
	scale, about 1: good and bad stretches), changed once a second */
	real wander_yaw;
	real wander_pitch;
	real wander_angle;
	real wander_spin;
	real wander_radius;
	real form;
	/* the flick its hand makes (bots_aim_plan): where it ends, off the mark
	(radians, across and up), and the tick before which it makes no other */
	real plan_yaw;
	real plan_pitch;
	long plan_tick;
	/* the target's motion as the bot has taken it in (world units a tick);
	a change of it seen and not reacted to yet (its tick, NONE: none); how
	far the target has gone from where that motion had it, which the aim is
	off by until it reacts */
	real_vector3d seen_velocity;
	long motion_change_tick;
	real_vector3d motion_drift;
	/* its shield last tick (a shield popped: a flinch) */
	real last_shield;
	/* it goes for the head (bots_aim_head_wanted), until it next thinks of
	it */
	boolean head_wanted;
	long head_tick;
	long next_look_tick;
	/* the last time it was hurt, and its vitality then */
	real last_vitality;
	long hurt_tick;

	/* where it is going */
	short goal_kind;
	real_point3d goal_point;
	long goal_surface_index;
	long goal_tick;
	short roam_index;
	/* the roaming place is towards an enemy (looked at again sooner) */
	boolean hunting;
	/* the item it fetches (_bots_goal_item), and when it last pressed the
	action button for it; when it first pressed it for this item */
	long item_index;
	/* the vehicle it boards (_bots_goal_vehicle), the seat and its part
	(_bots_seat_*: _bots_seat_none to put it back on its wheels), and until
	when it tries */
	long vehicle_index;
	short vehicle_seat;
	short vehicle_part;
	long vehicle_board_until_tick;
	long item_press_tick;
	long item_first_press_tick;
	/* the path there (steps of the engine's path), and when it was found */
	struct path_result path;
	long path_tick;
	long path_failures;
	/* off a surface closed to the searches (beside a door): away from what
	closed it, until then */
	long escape_until_tick;
	real escape_direction;
	/* its path ends short of the goal (the search found no way there: a
	platform the walkable surfaces do not reach); at its end, straight on
	with jumps until then */
	boolean path_short;
	long climb_until_tick;
	long climb_start_tick;
	real climb_best_distance;
	/* where it was last tick (a teleporter's jump) */
	real_point3d last_position;
	/* the teleporter it goes by, its way there shorter by it (NONE: none),
	given up at that tick; not again before the next */
	long via_teleporter;
	long via_until_tick;
	long via_next_tick;
	/* an item it found no way to (on a ledge), not fetched again until then */
	long unreachable_item_indices[BOTS_UNREACHABLE_ITEMS];
	long unreachable_item_until_ticks[BOTS_UNREACHABLE_ITEMS];
	long unreachable_item_next;
	/* whether it moves, checked once a second */
	real_point3d stuck_position;
	long stuck_tick;
	short stuck_count;
	long unstick_until_tick;
	real unstick_direction;

	/* fighting: the side it strafes to and until when (no one aiming at
	it); since when its target aims at it (NONE: not), whether it dodges
	that and when next; bursts */
	real strafe_sign;
	long strafe_until_tick;
	long aimed_since_tick;
	boolean dodging;
	long dodge_tick;
	/* the play it is in close up (_bots_combo_*), until when, and not again
	before when; the target it opened on with a grenade */
	short combo;
	long combo_until_tick;
	long combo_next_tick;
	long opened_player_index;
	long burst_until_tick;
	long pause_until_tick;
	/* a weapon fired a press a shot: its trigger held until then (a
	player's click, not a tick's) */
	long tap_release_tick;
	/* standing its ground to fire (not aimed at, at range), until when, and
	its next thought of it; crouched while it does, now and then; when it
	last crouched */
	long plant_until_tick;
	long plant_next_tick;
	boolean plant_crouch;
	long crouch_tick;
	/* quick crouch-ducks during pistol/sniper duels */
	long duck_until_tick;
	long duck_next_tick;
	/* its next chance to jump (bots_bot_jump), that one a hop of a run, and
	cooldown for reactive corner jump-peeks / explosive dodge jumps */
	long jump_tick;
	boolean jump_chain;
	long dodge_jump_tick;
	/* walking: where it looks (radians), and its way then, until when */
	real glance_yaw;
	real glance_way;
	long glance_tick;
	/* its presses held until then (BOTS_PRESS_TICKS): the jump, the
	grenade, the blow, the reload */
	long press_until_ticks[4];
	long grenade_tick;
	long melee_tick;
	/* a blow (bots_blow_judge): the target it judges the reach of, its
	judgement (the reach's part it strikes from), and when its target came
	within that (NONE: not) and it may strike */
	long blow_player_index;
	real blow_judge;
	long blow_ready_tick;
	long item_check_tick;

	/* the buttons held last tick (a press is a tick held, then released) */
	unsigned long previous_control_flags;

	/* (debug.bot_trace) its path searches */
	long searches;

	/* its number (bots_globals.bots', BOTS_MAXIMUM for debug.bot_player's);
	it fought last tick; its next look at every enemy and item spawn in its
	view (bots_bot_survey) */
	long index;
	boolean fighting;
	long survey_tick;
	long item_survey_tick;
	/* looking about where it stays: the way it turns to, until when */
	real watch_yaw;
	long watch_tick;
	/* falling back to let its shield come back, until then (and not again
	before the next); where to */
	long recharge_until_tick;
	long recharge_next_tick;
	real_point3d cover_point;
	long cover_surface_index;
	/* the power item it goes for (its spawn, bots_knowledge_item), until
	when its claim holds, and when it looked for one last */
	long power_item_index;
	long power_claim_until_tick;
	long power_check_tick;
	/* when it last swapped to the weapon better for the range */
	long range_swap_tick;
	/* (_bots_goal_tactic) the team's point it goes to */
	real_point3d tactic_point;
	/* (_bots_goal_objective) what it does for its game's objective
	(_bots_objective_*), the point it was given, the object it takes, and
	whether it keeps to it through a fight; the place it chose about that
	point (a guard's, a hill's, a ball holder's) and until when */
	short objective_kind;
	real_point3d objective_point;
	long objective_object_index;
	boolean objective_press_on;
	real_point3d objective_spot;
	long objective_spot_until_tick;

	/* vehicles (bots.vehicles): it would drive one this life; its next look
	for one; not into one before then (it just left one), nor into that one
	before then (left stuck); the action button held to get out until then;
	the tick it got in, and since when its vehicle has had no driver (NONE:
	it has one) or stood still; in a vehicle last tick, and its kills then */
	boolean vehicle_wanted;
	long vehicle_check_tick;
	long vehicle_rest_until_tick;
	long vehicle_shunned_index;
	long vehicle_shunned_until_tick;
	long vehicle_exit_until_tick;
	long vehicle_entered_tick;
	long vehicle_driverless_tick;
	long vehicle_still_tick;
	long vehicle_upright_tick;
	boolean in_vehicle;
	short in_vehicle_kind;
	long vehicle_tally_tick;
	long vehicle_kills;
	long suicides;
	/* driving: where its vehicle was at its last check (once a second), the
	times since it found it stuck, backing out until then and the way it
	turns as it does; the side it circles a fight to (1 left, -1 right) and
	until when */
	real_point3d drive_check_position;
	long drive_check_tick;
	short drive_stuck_count;
	long drive_stuck_tick;
	long drive_reverse_until_tick;
	real drive_reverse_turn;
	/* the distance to where it steered at its last check (REAL_MAX: none);
	turning where it is until then, to that way; the tick of its last
	tally of a way out */
	real drive_check_distance;
	long drive_turn_until_tick;
	real drive_turn_yaw;
	/* not to where its enemy was before then (stuck on the way there) */
	long drive_enemy_blocked_until_tick;
	long vehicle_unstick_tally_tick;
	real drive_circle_sign;
	long drive_circle_until_tick;
	boolean drive_moving;
	/* where it steers on its path (bots_drive_steer), when it looked, and
	the path it looked on */
	real_point3d drive_aim;
	boolean drive_aim_valid;
	long drive_aim_tick;
	long drive_aim_path_tick;
	/* flying: breaking off a run at its target until then, the way it
	turns to; its next shot of a heavy weapon (the Banshee's fuel rod) */
	long fly_break_until_tick;
	real fly_break_yaw;
	long heavy_shot_tick;

	/* the aim's tally (bots_tally_shots): the weapon in its hands last tick,
	its family and when it last fired; its aim on the target's head as it
	pressed the trigger (the sniper's); when it last threw a grenade and
	struck a blow (the hits of those are not its gun's) */
	long tally_weapon_index;
	short tally_family;
	long tally_fired_tick;
	boolean tally_head;
	long throw_tick;
	long blow_tick;
	/* (the camo tally) its target's camo state as it fired (NONE: not
	camouflaged), and the target's distance (bots_camo_band; NONE: none) */
	short tally_camo_state;
	short tally_band;

	/* a camouflaged enemy it lost, firing at it (bots_bot_fire_back): the
	shot it last took the way of, and where it put the shooter then */
	long shots_heard_tick;
	real_point3d shots_point;

	/* (a Glassed game with its Covenant) the Covenant's unit it fights
	(bots_bot_fight_covenant), NONE for none: when it last saw it and when
	it first did, its reaction to it, and its next look for one */
	long covenant_unit_index;
	long covenant_seen_tick;
	long covenant_first_seen_tick;
	long covenant_reaction_ticks;
	long covenant_look_tick;
};

/* ---------- globals */

static struct
{
	boolean map_ready;
	long roam_point_count;
	real_point3d roam_points[BOTS_MAXIMUM_ROAM_POINTS];
	long roam_surfaces[BOTS_MAXIMUM_ROAM_POINTS];
	/* the teleporters (bots_prepare_teleporters): each entrance, the ground
	under it, and the exit the game sends a player to from it, and the turn
	it gives the player's view (radians) */
	long teleporter_count;
	real_point3d teleporter_entrances[BOTS_MAXIMUM_TELEPORTERS];
	long teleporter_entrance_surfaces[BOTS_MAXIMUM_TELEPORTERS];
	real_point3d teleporter_exits[BOTS_MAXIMUM_TELEPORTERS];
	real teleporter_turns[BOTS_MAXIMUM_TELEPORTERS];
	long teleports;
	/* each place's weight in the map's profile (0: not of it), and theirs
	together */
	real roam_weights[BOTS_MAXIMUM_ROAM_POINTS];
	real roam_weight_total;
	struct bots_bot bots[BOTS_MAXIMUM];
	/* the first local player's, with debug.bot_player (its index
	BOTS_MAXIMUM: after the bots') */
	struct bots_bot player_bot;
	/* the skill setting, read once a tick for every bot */
	short skill;
	/* the path search's state (80 KB: the engine's 1024 nodes, heap and
	table), allocated once a game has bots; the searches made this tick */
	struct path_state *search;
	long tick_searches;

	/* the statistics of halo.log's line */
	long ticks;
	long searches;
	long search_failures;
	/* searches that stopped short of the goal (a path to as near as they
	came), and those that ran out of nodes */
	long search_partials;
	long search_overflows;
	/* paths taken without the obstacle avoidance, which found no way */
	long search_unavoided;
	/* the paths whose smoothing went nowhere, taken unsmoothed */
	long search_unsmoothed;
	/* the times a bot stood stuck while it walked, and the goals given up
	after three */
	long stuck_events;
	long stuck_giveups;
	long last_report_tick;
	/* the aim's tally, by weapon family: rounds fired, and the ticks a bot's
	rounds struck someone (the game's record of who hurt a unit); the
	sniper's rounds fired with the aim on the head; the tick the hits were
	last looked for */
	long aim_shots[NUMBER_OF_BOTS_FAMILIES];
	long aim_hits[NUMBER_OF_BOTS_FAMILIES];
	long aim_head_shots;
	long aim_scan_tick;
	/* the camo tally (bots_camo_*), by the camouflaged enemy's state and
	distance: the looks at one in a line of sight not yet noticed, and those
	it was noticed at; the looks at one fought, and those it was lost at; by
	its state, the bots' rounds fired at one and the ticks they struck one;
	the bursts fired back at the shots of one lost */
	long camo_looks[NUMBER_OF_BOTS_CAMO_STATES][BOTS_CAMO_BANDS];
	long camo_notices[NUMBER_OF_BOTS_CAMO_STATES][BOTS_CAMO_BANDS];
	long camo_tracks[NUMBER_OF_BOTS_CAMO_STATES];
	long camo_losses[NUMBER_OF_BOTS_CAMO_STATES];
	long camo_shots[NUMBER_OF_BOTS_CAMO_STATES];
	long camo_hits[NUMBER_OF_BOTS_CAMO_STATES];
	long camo_fire_backs;
	/* the aim's tally by the target's distance (bots_camo_band), of targets
	not camouflaged and camouflaged: rounds fired, ticks they struck */
	long range_shots[2][BOTS_CAMO_BANDS];
	long range_hits[2][BOTS_CAMO_BANDS];
	/* the fights' habits: combos (_bots_combo_*), blows, dodges of an aim,
	jumps, crouches */
	long combos[4];
	long blows;
	long dodges;
	long jumps;
	long crouches;
	/* the bots' own choices: falling back to recharge, going for health,
	for a power item (and waiting for one to come back), roaming to a
	teammate */
	long recharges;
	long health_fetches;
	long power_fetches;
	long power_waits;
	long regroups;

	/* the roaming places under the open sky (bots_vehicle_outdoors: where a
	vehicle is driven to), and how many; the bots use the vehicles
	(bots.vehicles, on a map with four such places at least whose places
	span 80 units: not Damnation's, Boarding Action's), read once a tick */
	boolean roam_outdoors[BOTS_MAXIMUM_ROAM_POINTS];
	long roam_outdoors_count;
	/* the times a driver going to each of them got stuck on its way, since
	one last got there (bots_drive_place_open: twice, and drivers go there
	no more; a ledge, a base's inside, under the sky but no vehicle's) */
	short roam_drive_failures[BOTS_MAXIMUM_ROAM_POINTS];
	/* the roaming places' bounds: where a flyer keeps over */
	real_point3d roam_low;
	real_point3d roam_high;
	boolean vehicles;
	/* the vehicles' tally: seats taken by part (_bots_seat_*: none for
	vehicles put back on their wheels), the ticks spent driving and riding,
	the kills and deaths in a vehicle, and the times out of one: overturned,
	stuck, its driver gone, standing still, bailing out hurt */
	long boards[4];
	long drives[NUMBER_OF_BOTS_VEHICLE_KINDS];
	long drive_ticks;
	long ride_ticks;
	long fly_ticks;
	/* the ticks drivers spent backing out or turning where they were */
	long unstick_ticks;
	long fly_deaths;
	long fly_crashes;
	long vehicle_kills;
	long vehicle_deaths;
	long exits_overturned;
	long exits_stuck;
	long exits_driverless;
	long exits_still;
	long exits_bail;
	/* (out at a flag or ball to take) */
	long exits_objective;
} bots_globals;

/* the walkable surfaces the bots' searches read: a copy of the structure's
pathfinding surfaces, less those learnt to be in the way (scenery and
machines) and those with no room above them */
static struct
{
	struct structure_bsp const *source;
	struct structure_bsp structure;
	byte *walkable;
	/* the objects whose surfaces are closed */
	long learned[32];
	long learned_count;
	long closed_count;
	/* (a Glassed island's) its blocked boxes' surfaces closed */
	boolean boxes_closed;
	/* the surfaces looked at for room above them, and those closed */
	long scan_index;
	boolean scan_done;
	long roofed_count;
	long scan_ticks;
	/* the walkable surfaces closed to vehicles' searches (a vehicle's
	height of room above them: a base's inside, a passage), how many, and
	which of them a search closed (bots_search) */
	long *undrivable;
	byte *undrivable_closed;
	long undrivable_count;
} bots_paths;

/* ---------- settings */

/* a matchmaking game's bots (bots_set_matchmaking): how many, and the most
players and bots they fill it to; NONE: the settings' */
static struct
{
	long count;
	long fill_to;
} bots_matchmaking = { NONE, 0 };

/* basic training's bots (bots_set_training): on or not, and each bot's
order, the tick it was given and whether the bot has been put at its post
since (its unit, NONE: not yet) */
#define BOTS_TRAINING_COUNT 4
#define BOTS_TRAINING_TEAMMATE 3
static struct
{
	boolean on;
	struct bots_order orders[BOTS_MAXIMUM];
	long given_tick[BOTS_MAXIMUM];
	long placed_unit[BOTS_MAXIMUM];
} bots_training;

/* the bots' settings, read again only as the settings change
(config_changes): the server asks for them every tick, and each bot's
update for its weapon */
static struct
{
	boolean read;
	unsigned long read_at;
	long count;
	long fill_to;
	short skill;
	short teams;
	boolean make_room;
	boolean vehicles;
	boolean bot_player;
	char weapon[256];
	char player_weapon[256];
} bots_settings;

static void bots_settings_read(void)
{
	unsigned long changes = config_changes();
	char const *name;
	short skill;

	if (bots_settings.read && bots_settings.read_at == changes)
		return;
	bots_settings.count = config_integer("bots.count");
	bots_settings.fill_to = config_integer("bots.fill_to");
	name = config_string("bots.skill");
	bots_settings.skill = _bots_skill_normal;
	for (skill = 0; skill < NUMBER_OF_BOTS_SKILLS; skill++)
	{
		if (!strcmp(name, bots_skills[skill].name))
		{
			bots_settings.skill = skill;
			break;
		}
	}
	bots_settings.teams = strcmp(config_string("bots.teams"), "against") ? _bots_teams_even : _bots_teams_against;
	bots_settings.make_room = config_boolean("bots.make_room") != 0;
	bots_settings.vehicles = config_boolean("bots.vehicles") != 0;
	/* (tests' settings, which change the game: a network test's run alone,
	network_test.c's network_test_hooks; the player's bot's own
	debug.bot_player_* need it on) */
	bots_settings.bot_player = config_boolean("debug.bot_player") != 0 && network_test_hooks();
	snprintf(bots_settings.weapon, sizeof(bots_settings.weapon), "%s",
		network_test_hooks() ? config_string("debug.bots_weapon") : "");
	snprintf(bots_settings.player_weapon, sizeof(bots_settings.player_weapon), "%s",
		config_string("debug.bot_player_weapon"));
	bots_settings.read_at = changes;
	bots_settings.read = TRUE;
}

void bots_set_matchmaking(long count, long fill_to)
{
	bots_matchmaking.count = count < 0 ? NONE : count;
	bots_matchmaking.fill_to = fill_to;
}

int bots_matchmaking_on(void)
{
	return bots_matchmaking.count != NONE;
}

long bots_wanted_count(void)
{
	long count;

	bots_settings_read();
	count = bots_training.on ? BOTS_TRAINING_COUNT :
		bots_matchmaking.count != NONE ? bots_matchmaking.count : bots_settings.count;
	return count < 0 ? 0 : count > BOTS_MAXIMUM ? BOTS_MAXIMUM : count;
}

short bots_skill(void)
{
	bots_settings_read();
	return bots_settings.skill;
}

short bots_teams(void)
{
	/* (a matchmaking game's even, whatever its host's settings: its teams
	are its playlist's) */
	if (bots_matchmaking.count != NONE)
		return _bots_teams_even;
	bots_settings_read();
	return bots_settings.teams;
}

int bots_make_room(void)
{
	/* (basic training's four whatever bots.fill_to says) */
	if (bots_training.on)
		return FALSE;
	bots_settings_read();
	return bots_matchmaking.count != NONE || bots_settings.make_room;
}

long bots_fill_to(void)
{
	long count;

	bots_settings_read();
	count = bots_matchmaking.count != NONE ? bots_matchmaking.fill_to : bots_settings.fill_to;
	return count < 2 ? 2 : count > HALO_PORT_MAXIMUM_NETWORK_PLAYERS ? HALO_PORT_MAXIMUM_NETWORK_PLAYERS : count;
}

int bots_play_game_engine(long game_engine_index)
{
	/* (Slayer's, and the objectives', bots_objectives_play's: all but Race) */
	return game_engine_index == game_engine_slayer || game_engine_index == game_engine_ctf ||
		game_engine_index == game_engine_oddball || game_engine_index == game_engine_king;
}

int bots_machine_is_bot(long machine_index)
{
	return machine_index >= BOTS_FIRST_MACHINE && machine_index < BOTS_FIRST_MACHINE + BOTS_MAXIMUM;
}

int bots_player_is_bot(long player_index)
{
	struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;

	return player && player->local_player_index == NONE &&
		bots_machine_is_bot(player->network_player_data.machine_index);
}

void bots_network_player(long bot_index, struct network_player *player)
{
	/* (the Marines of Halo's campaign, then other Marines' names: one for
	each bot, eleven characters at most) */
	static char const *const names[BOTS_MAXIMUM] =
	{
		"Johnson", "Jenkins", "Mendoza", "Bisenti", "Stacker", "Polaski", "Chips", "Kojo",
		"Rawley", "Riley", "Wellsley", "Hall", "Fitzgerald", "Locklear", "Mitchell",
		"Baker", "Carter", "Diaz", "Evans", "Foster", "Garcia", "Hayes", "Ito", "Jensen", "Kowalski",
		"Lopez", "Morales", "Nakamura", "Novak", "Okafor", "Park", "Quinn", "Reyes", "Santos", "Tanaka",
		"Ueda", "Vasquez", "Walsh", "Young", "Zhang", "Abara", "Brooks", "Chen", "Dalton", "Ellis",
		"Fischer", "Grant", "Holt", "Ivanov", "Kane", "Lindqvist", "Mbeki", "Nash", "Ortiz", "Petrov",
		"Rhodes", "Sato", "Torres", "Vance", "Ward", "Yilmaz", "Adeyemi", "Byrne", "Castillo",
	};
	char const *name = names[bot_index % BOTS_MAXIMUM];
	long index;

	csmemset(player, 0, sizeof(*player));
	for (index = 0; index < (long)NUMBEROF(player->name) - 1 && name[index]; index++)
		player->name[index] = (wchar_t)name[index];
	player->name[index] = 0;
	player->primary_color_index = NONE;
	player->icon_index = 0;
	player->machine_index = (char)(BOTS_FIRST_MACHINE + bot_index);
	player->controller_index = 0;
	player->team_index = 0;
	player->player_list_index = NONE;
}

/* ---------- basic training's orders (bots.h) */

void bots_set_training(int on)
{
	long index;

	bots_training.on = on != 0;
	for (index = 0; index < BOTS_MAXIMUM; index++)
		bots_set_order(index, NULL);
}

int bots_training_on(void)
{
	return bots_training.on;
}

long bots_team(long bot_index, long players_team, long chosen_team)
{
	if (!bots_training.on)
	{
		/* (its host's "bots add <n> <team>": bots_command.h) */
		short wanted = bots_command_join_team(bot_index);

		return wanted == 0 || wanted == 1 ? wanted : chosen_team;
	}
	if (players_team != 0 && players_team != 1)
		players_team = 0;
	return bot_index == BOTS_TRAINING_TEAMMATE ? players_team : 1 - players_team;
}

void bots_set_order(long bot_index, struct bots_order const *order)
{
	if (bot_index < 0 || bot_index >= BOTS_MAXIMUM)
		return;
	csmemset(&bots_training.orders[bot_index], 0, sizeof(bots_training.orders[bot_index]));
	bots_training.orders[bot_index].kind = _bots_order_free;
	bots_training.orders[bot_index].skill = NONE;
	if (order)
		bots_training.orders[bot_index] = *order;
	bots_training.given_tick[bot_index] = game_in_progress() ? game_time_get() : 0;
	bots_training.placed_unit[bot_index] = NONE;
}

short bots_order_kind(long bot_index)
{
	return bot_index >= 0 && bot_index < BOTS_MAXIMUM ? bots_training.orders[bot_index].kind : _bots_order_free;
}

int bots_player_parked(long player_index)
{
	struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;

	if (!bots_training.on || !player || player->local_player_index != NONE ||
		!bots_machine_is_bot(player->network_player_data.machine_index))
	{
		return FALSE;
	}
	return bots_order_kind(player->network_player_data.machine_index - BOTS_FIRST_MACHINE) == _bots_order_park;
}

long bots_player_of_bot(long bot_index)
{
	struct data_iterator iterator;
	struct player_datum *player;

	if (bot_index < 0 || bot_index >= BOTS_MAXIMUM)
		return NONE;
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		if (player->local_player_index == NONE && !player->quit_out_of_game &&
			player->network_player_data.machine_index == BOTS_FIRST_MACHINE + bot_index)
		{
			return iterator.datum_index;
		}
	}
	return NONE;
}

void bots_order_goal(struct bots_order const *order, long ticks, real_point3d *goal, boolean *exposed)
{
	long period = order->period_ticks > 0 ? order->period_ticks : TICKS_PER_SECOND * 2;
	long phase = ticks < 0 ? 0 : ticks % (2 * period);

	*goal = order->post;
	*exposed = TRUE;
	switch (order->kind)
	{
	case _bots_order_strafe:
		/* (out to the second place, then back to the post) */
		*goal = phase < period ? order->other : order->post;
		break;
	case _bots_order_peek:
		/* (behind cover first, then out for a while) */
		*exposed = phase >= period;
		*goal = *exposed ? order->other : order->post;
		break;
	default:
		break;
	}
}

/* ---------- small helpers */

static unsigned long bots_random(struct bots_bot *bot)
{
	/* (xorshift32) */
	unsigned long x = bot->random ? bot->random : 0x9E3779B9UL;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	x &= 0xFFFFFFFFUL;
	bot->random = x;
	return x;
}

/* 0 to 1 */
static real bots_random_real(struct bots_bot *bot)
{
	return (real)(bots_random(bot) & 0xFFFFFF) / (real)0x1000000;
}

/* -1 to 1 */
static real bots_random_signed(struct bots_bot *bot)
{
	return bots_random_real(bot) * 2.0f - 1.0f;
}

/* about 0, spread as a normal number of spread 1 is (the sum of three of
its random numbers: -3 to 3) */
static real bots_random_normal(struct bots_bot *bot)
{
	return (bots_random_real(bot) + bots_random_real(bot) + bots_random_real(bot) - 1.5f) * 2.0f;
}

/* seconds about a median, spread as people's times are (a log-normal
spread: the sum of three of its random numbers for the normal one, -3 to 3),
between the least and the most */
static real bots_random_seconds(struct bots_bot *bot, real median, real spread, real least, real most)
{
	real normal = (bots_random_real(bot) + bots_random_real(bot) + bots_random_real(bot) - 1.5f) * 2.0f;
	real seconds = median * (real)exp(spread * normal);

	return PIN(seconds, least, most);
}

struct player_control *player_control_get(short local_player_index);

/* debug.bot_player: the first player's view turned to the bot's aim, held
within its seat's pitch limits as a player's own turn is
(player_control_modify_desired_angles). Set past them, the frames drawn
between the ticks showed the bot's raw pitch and the ticks the seat's limit,
and the view from a seat flickered between the two every frame */
static void bots_player_set_facing(real_vector3d const *facing)
{
	struct player_control *control;

	player_control_set_facing(0, facing);
	control = player_control_get(0);
	control->desired_angles.pitch = PIN(control->desired_angles.pitch, control->pitch_minimum,
		control->pitch_maximum);
}

static real bots_angle_difference(real a, real b)
{
	real difference = (real)fmod(a - b, 2.0f * BOTS_PI);

	if (difference > BOTS_PI)
		difference -= 2.0f * BOTS_PI;
	else if (difference < -BOTS_PI)
		difference += 2.0f * BOTS_PI;
	return difference;
}

static real bots_distance2d(real_point3d const *a, real_point3d const *b)
{
	real dx = a->x - b->x, dy = a->y - b->y;

	return (real)sqrt(dx * dx + dy * dy);
}

static real bots_distance3d(real_point3d const *a, real_point3d const *b)
{
	real dx = a->x - b->x, dy = a->y - b->y, dz = a->z - b->z;

	return (real)sqrt(dx * dx + dy * dy + dz * dz);
}

/* the surface of the level under a point (a step up included), and the
ground point there; NONE over nothing */
static long bots_surface_below(real_point3d const *point, real_point3d *ground)
{
	struct collision_result collision;
	real_point3d start = *point;
	real_vector3d down = { 0.0f, 0.0f, -6.0f };

	start.z += 0.4f;
	if (collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit),
		&start, &down, NONE, &collision) && collision.type == _collision_result_structure)
	{
		if (ground)
			*ground = collision.point;
		return collision.surface_index;
	}
	return NONE;
}

/* a Royale goal's ground (bots_royale.h: a loot spot, a place in from the
beam, a squadmate): searched down from it, else from above and below it (its
height a guess where the land rises and falls), NONE for none */
static long bots_royale_ground(real_point3d const *point, real_point3d *ground)
{
	static real const heights[] = { 0.0f, 5.0f, 11.0f, 17.0f, 23.0f, -5.0f, -11.0f };
	short index;

	for (index = 0; index < (short)NUMBEROF(heights); index++)
	{
		real_point3d above = *point;
		long surface_index;

		above.z += heights[index];
		surface_index = bots_surface_below(&above, ground);
		if (surface_index != NONE)
			return surface_index;
	}
	return NONE;
}

/* the surface a unit stands on (a biped's support surface), and its point */
static long bots_unit_surface(long unit_index, real_point3d *point)
{
	struct object_datum *object = object_get(unit_index);
	struct biped_datum *biped = biped_try_and_get(unit_index);

	*point = object->object.position;
	if (object->object.parent_object_index != NONE)
		return NONE;
	if (biped && biped->biped.support_surface_index != NONE)
		return biped->biped.support_surface_index;
	return bots_surface_below(&object->object.position, point);
}

/* the unit's current weapon, NONE without one */
static long bots_current_weapon(struct unit_datum *unit)
{
	if (unit->unit.current_weapon_index < 0 || unit->unit.current_weapon_index >= MAXIMUM_WEAPONS_PER_UNIT)
		return NONE;
	return unit->unit.weapon_object_indices[unit->unit.current_weapon_index];
}

/* whether a weapon has no rounds left (one with magazines) */
static boolean bots_weapon_empty(long weapon_index)
{
	struct weapon_datum *weapon = weapon_get(weapon_index);
	struct weapon_definition *definition = weapon_definition_get(weapon->definition_index);

	if (definition->weapon.magazines.count <= 0)
		return FALSE;
	return weapon->weapon.magazines[0].rounds_loaded + weapon->weapon.magazines[0].rounds_total <= 0;
}

/* whether a weapon's magazine has 0 rounds loaded right now (weapons without
magazines, like plasma weapons, return FALSE) */
static boolean bots_weapon_magazine_empty(long weapon_index)
{
	struct weapon_datum *weapon = weapon_get(weapon_index);
	struct weapon_definition *definition = weapon_definition_get(weapon->definition_index);

	if (definition->weapon.magazines.count <= 0)
		return FALSE;
	return weapon->weapon.magazines[0].rounds_loaded <= 0;
}

/* the unit has no rounds in any weapon it holds (one with none counts as
empty; a flag or ball as none) */
static boolean bots_unit_out_of_ammo(struct unit_datum *unit)
{
	short slot;

	for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
	{
		long weapon_index = unit->unit.weapon_object_indices[slot];

		if (weapon_index != NONE && !weapon_is_flag(weapon_index) && !bots_weapon_empty(weapon_index))
			return FALSE;
	}
	return TRUE;
}

/* how full the weapon's magazine is, 0 to 1 (1 for one without) */
static real bots_weapon_loaded(long weapon_index)
{
	struct weapon_datum *weapon = weapon_get(weapon_index);
	struct weapon_definition *definition = weapon_definition_get(weapon->definition_index);
	struct weapon_magazine_definition *magazine;

	if (definition->weapon.magazines.count <= 0)
		return 1.0f;
	magazine = TAG_BLOCK_GET_ELEMENT(&definition->weapon.magazines, 0, struct weapon_magazine_definition);
	if (magazine->rounds_loaded_maximum <= 0)
		return 1.0f;
	return (real)weapon->weapon.magazines[0].rounds_loaded / (real)magazine->rounds_loaded_maximum;
}

/* the speed of the weapon's projectile (world units a tick; 0 for one
that hits at once or none) */
static real bots_projectile_speed_compute(long definition_index)
{
	struct weapon_definition *definition = weapon_definition_get(definition_index);

	if (definition->weapon.triggers.count > 0)
	{
		struct weapon_trigger_definition *trigger =
			TAG_BLOCK_GET_ELEMENT(&definition->weapon.triggers, 0, struct weapon_trigger_definition);

		if (trigger->projectile.index != NONE)
		{
			struct projectile_definition *projectile = projectile_definition_get(trigger->projectile.index);

			return 0.5f * (projectile->projectile.initial_velocity + projectile->projectile.final_velocity);
		}
	}
	return 0.0f;
}

/* how much a bot wants a weapon (the stock weapons, by their tags' names),
-1 for the game's own (a flag, a ball) */
static short bots_weapon_value_compute(long definition_index)
{
	static struct
	{
		char const *name;
		short value;
	} const values[] =
	{
		{ "rocket", 10 }, { "sniper", 9 }, { "shotgun", 8 }, { "fuel rod", 8 }, { "plasma_cannon", 8 },
		{ "plasma pistol", 3 }, { "pistol", 8 }, { "plasma rifle", 6 }, { "assault rifle", 5 }, { "needler", 4 },
		{ "flamethrower", 4 }, { "flag", -1 }, { "ball", -1 }, { "skull", -1 },
	};
	char const *name = tag_get_name(definition_index);
	long index;

	if (!name)
		return 4;
	for (index = 0; index < (long)NUMBEROF(values); index++)
	{
		if (strstr(name, values[index].name))
			return values[index].value;
	}
	return 4;
}

/* how a bot fires the weapon: the ticks between presses of a weapon fired a
press at a time (a latched trigger: the pistols, the sniper rifle, the
rocket launcher; or one that charges while held: the plasma pistol), 0 for
one held down in bursts */
static short bots_weapon_tap_ticks_compute(long definition_index)
{
	struct weapon_definition *definition = weapon_definition_get(definition_index);
	struct weapon_trigger_definition *trigger;
	real rate;

	if (definition->weapon.triggers.count <= 0)
		return 0;
	trigger = TAG_BLOCK_GET_ELEMENT(&definition->weapon.triggers, 0, struct weapon_trigger_definition);
	if (!TEST_FLAG(trigger->flags, _weapon_trigger_latched_bit) && trigger->charging_time <= 0.0f)
		return 0;
	rate = trigger->initial_rate_of_fire > 0.0f ? trigger->initial_rate_of_fire : 3.0f;
	return (short)PIN((long)((real)TICKS_PER_SECOND / rate + 0.5f), 2, TICKS_PER_SECOND * 2);
}

/* the distance a bot keeps from its enemy with the weapon (people fight
further off than close range: in an internet game of pistols, half their
shots from beyond 27 world units) */
static real bots_weapon_range_compute(long definition_index)
{
	char const *name = tag_get_name(definition_index);

	if (!name)
		return 6.0f;
	if (strstr(name, "shotgun") || strstr(name, "flamethrower"))
		return 2.0f;
	if (strstr(name, "sniper"))
		return 25.0f;
	if (strstr(name, "rocket") || strstr(name, "fuel rod") || strstr(name, "plasma_cannon"))
		return 14.0f;
	if (strstr(name, "plasma pistol") || strstr(name, "needler"))
		return 7.0f;
	if (strstr(name, "pistol"))
		return 16.0f;
	if (strstr(name, "assault rifle"))
		return 6.0f;
	return 9.0f;
}

/* the weapon's family (by its tag's name) */
static short bots_weapon_family_compute(long definition_index)
{
	char const *name = tag_get_name(definition_index);

	if (!name)
		return _bots_family_other;
	if (strstr(name, "assault rifle"))
		return _bots_family_assault_rifle;
	if ((strstr(name, "plasma") && !strstr(name, "plasma_cannon")) || strstr(name, "needler"))
		return _bots_family_plasma;
	if (strstr(name, "pistol"))
		return _bots_family_pistol;
	if (strstr(name, "sniper"))
		return _bots_family_sniper;
	if (strstr(name, "rocket") || strstr(name, "fuel rod") || strstr(name, "plasma_cannon"))
		return _bots_family_explosive;
	return _bots_family_other;
}

/* what the bots know of a weapon definition (its value, its family, the distance kept
with it, how it fires, its projectile's speed), made once a map: the
functions above read only its tag, its name and its trigger, which a map
never changes (a bot asked them of its weapon every tick: a dozen name
searches and a few tag lookups) */
#define BOTS_WEAPON_KINDS 32
struct bots_weapon_kind
{
	long definition_index;
	short value;
	short tap_ticks;
	short family;
	/* a blow may be struck with it (not one whose tag prevents it), and it
	only strikes (it fires nothing: a flag, a ball) */
	boolean can_strike;
	boolean strikes_only;
	real range;
	real projectile_speed;
};

static struct
{
	long count;
	struct bots_weapon_kind kinds[BOTS_WEAPON_KINDS];
	/* (the one made when the table is full) */
	struct bots_weapon_kind spare;
} bots_weapon_kinds;

static struct bots_weapon_kind const *bots_weapon_kind(long definition_index)
{
	struct bots_weapon_kind *kind;
	long index;

	for (index = 0; index < bots_weapon_kinds.count; index++)
	{
		if (bots_weapon_kinds.kinds[index].definition_index == definition_index)
			return &bots_weapon_kinds.kinds[index];
	}
	kind = bots_weapon_kinds.count < BOTS_WEAPON_KINDS ? &bots_weapon_kinds.kinds[bots_weapon_kinds.count++] :
		&bots_weapon_kinds.spare;
	kind->definition_index = definition_index;
	kind->value = bots_weapon_value_compute(definition_index);
	kind->tap_ticks = bots_weapon_tap_ticks_compute(definition_index);
	kind->family = bots_weapon_family_compute(definition_index);
	{
		struct weapon_definition *definition = weapon_definition_get(definition_index);
		struct weapon_trigger_definition *trigger = definition->weapon.triggers.count > 0 ?
			TAG_BLOCK_GET_ELEMENT(&definition->weapon.triggers, 0, struct weapon_trigger_definition) : NULL;

		kind->can_strike = !TEST_FLAG(definition->weapon.flags, _weapon_prevents_melee_attack_bit);
		kind->strikes_only = kind->can_strike && (!trigger || trigger->projectile.index == NONE);
	}
	kind->range = bots_weapon_range_compute(definition_index);
	kind->projectile_speed = bots_projectile_speed_compute(definition_index);
	/* (the map's profile, else the general one: wanted more for each fifth
	of people's pickups it was, up to two more — skipped for spawn weapons
	so the assault rifle never inflates above power weapons or the pistol;
	kept at three quarters of the distance people fired it from, a weapon
	not for close range, no nearer than three quarters of its own and no
	further than 30 units, with the assault rifle clamped to close range) */
	{
		char const *name = tag_get_name(definition_index);
		real range;

		if (name && kind->value >= 0 &&
			kind->family != _bots_family_assault_rifle && kind->family != _bots_family_pistol)
		{
			kind->value += (short)(bots_profile_want(name) * 2.0f + 0.5f);
		}
		if (name && kind->range > 3.0f && bots_profile_range(name, &range))
			kind->range = PIN(range * 0.75f, kind->range * 0.75f, 30.0f);
		if (kind->family == _bots_family_assault_rifle && kind->range > 7.0f)
			kind->range = 7.0f;
	}
	return kind;
}

static short bots_weapon_value(long definition_index)
{
	return bots_weapon_kind(definition_index)->value;
}

static real bots_projectile_speed(long weapon_index)
{
	return bots_weapon_kind(weapon_get(weapon_index)->definition_index)->projectile_speed;
}

static short bots_weapon_tap_ticks(long weapon_index)
{
	return bots_weapon_kind(weapon_get(weapon_index)->definition_index)->tap_ticks;
}

static real bots_weapon_range(long weapon_index)
{
	return weapon_index != NONE ? bots_weapon_kind(weapon_get(weapon_index)->definition_index)->range : 6.0f;
}

/* how well a held weapon fits the fight at that distance (world units):
each weapon family's Halo CE sandbox strength shaped by its effective range */
static real bots_weapon_fight_score(struct bots_weapon_kind const *kind, real distance)
{
	real score = (real)kind->value;

	switch (kind->family)
	{
	case _bots_family_pistol:
		/* Halo CE Magnum: strong everywhere, dominates mid-to-long range */
		if (distance < 3.5f)
			score -= 0.5f;
		else if (distance <= 28.0f)
			score += 1.0f;
		else
			score += 0.2f;
		break;
	case _bots_family_sniper:
		/* Sniper Rifle: best at long range, awkward up close */
		if (distance < 6.0f)
			score -= 3.5f;
		else if (distance < 12.0f)
			score -= 1.0f;
		else if (distance > 18.0f)
			score += 2.0f;
		else
			score += 0.5f;
		break;
	case _bots_family_explosive:
		/* Rocket Launcher / Fuel Rod: strong at mid range, unsafe < 4.5 wu */
		if (distance < 4.5f)
			score -= 12.0f;
		else if (distance < 7.0f)
			score -= 2.0f;
		else if (distance <= 22.0f)
			score += 1.5f;
		else
			score -= 2.5f;
		break;
	case _bots_family_assault_rifle:
		/* Assault Rifle: close-quarters sprayer, weak past ~8 wu */
		if (distance < 5.0f)
			score += 2.5f;
		else if (distance < 8.0f)
			score += 0.5f;
		else if (distance > 12.0f)
			score -= 3.0f;
		else
			score -= 1.5f;
		break;
	case _bots_family_plasma:
		/* Plasma Rifle / Needler / Plasma Pistol: good close-to-mid */
		if (distance < 6.0f)
			score += 1.5f;
		else if (distance <= 14.0f)
			score += 0.5f;
		else
			score -= 2.5f;
		break;
	default:
		/* Shotgun / Flamethrower (kind->range <= 3.0f) */
		if (kind->range <= 3.0f)
		{
			if (distance < 4.5f)
				score += 3.5f;
			else if (distance < 7.5f)
				score += 1.0f;
			else if (distance < 11.0f)
				score -= 2.5f;
			else
				score -= 6.0f;
		}
		break;
	}
	return score;
}

/* the unit's weakest carried weapon slot (to drop when swapping for a better
ground weapon) and its effective value; when carrying fewer than two weapons
there is a free slot so lowest_value is 0 and the returned slot is NONE */
static short bots_lowest_weapon_slot(struct unit_datum *unit, char const *preferred, short *out_value, short *out_count)
{
	short slot;
	short held_count = 0;
	short lowest_slot = NONE;
	short lowest_value = 32000;

	for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
	{
		long held = unit->unit.weapon_object_indices[slot];
		short value;
		char const *name;

		if (held == NONE)
			continue;
		held_count++;
		value = bots_weapon_value(weapon_get(held)->definition_index);
		if (value < 0)
			continue;
		if (bots_weapon_empty(held))
			value = 0;
		else
		{
			value += bots_royale_item_value(held);
			name = tag_get_name(weapon_get(held)->definition_index);
			if (preferred && *preferred && name && strstr(name, preferred))
				value += 20;
		}
		if (lowest_slot == NONE || value < lowest_value ||
			(value == lowest_value && slot == unit->unit.current_weapon_index))
		{
			lowest_slot = slot;
			lowest_value = value;
		}
	}
	if (out_count)
		*out_count = held_count;
	if (held_count < 2 || lowest_slot == NONE)
	{
		if (out_value)
			*out_value = 0;
		return NONE;
	}
	if (out_value)
		*out_value = lowest_value;
	return lowest_slot;
}

/* the weapon the bot keeps (part of its tag's name), "" for none:
debug.bot_player_weapon's for the first player's bot, debug.bots_weapon's
for the others */
static char const *bots_weapon_wanted(struct bots_bot const *bot)
{
	bots_settings_read();
	return bot->smooth ? bots_settings.player_weapon : bots_settings.weapon;
}

/* whether the bot found no way to the item a while ago (left be thirty
seconds), and the item so remembered (the oldest of those kept forgotten) */
static boolean bots_item_unreachable(struct bots_bot const *bot, long item_index)
{
	long index;

	for (index = 0; index < BOTS_UNREACHABLE_ITEMS; index++)
	{
		if (bot->unreachable_item_indices[index] == item_index && game_time_get() < bot->unreachable_item_until_ticks[index])
			return TRUE;
	}
	return FALSE;
}

static void bots_item_set_unreachable(struct bots_bot *bot, long item_index)
{
	long slot;

	/* (one remembered already: kept longer) */
	for (slot = 0; slot < BOTS_UNREACHABLE_ITEMS; slot++)
	{
		if (bot->unreachable_item_indices[slot] == item_index && game_time_get() < bot->unreachable_item_until_ticks[slot])
		{
			bot->unreachable_item_until_ticks[slot] = game_time_get() + TICKS_PER_SECOND * 30;
			return;
		}
	}
	slot = bot->unreachable_item_next;
	bot->unreachable_item_indices[slot] = item_index;
	bot->unreachable_item_until_ticks[slot] = game_time_get() + TICKS_PER_SECOND * 30;
	bot->unreachable_item_next = (slot + 1) % BOTS_UNREACHABLE_ITEMS;
}

/* a weapon lying near the bot worth fetching: one better than the weakest
weapon it carries (or any weapon if it has a free slot); NONE for none */
static long bots_find_item(struct bots_bot *bot, struct unit_datum *unit, real_point3d const *position,
	real maximum_distance)
{
	struct object_iterator iterator;
	long best_index = NONE;
	real best_score = REAL_MAX;
	/* (debug.bot_player_weapon: the first player's bot goes for that weapon
	wherever it lies, and keeps it; debug.bots_weapon every bot) */
	char const *preferred = *bots_weapon_wanted(bot) || bot->smooth ? bots_weapon_wanted(bot) :
		bots_command_weapon(bot->index);
	short current_value = 0;
	short slot;

	bots_lowest_weapon_slot(unit, preferred, &current_value, NULL);
	/* (holding it, in either hand: no other; walking over ammunition
	takes it) */
	for (slot = 0; *preferred && slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
	{
		long held = unit->unit.weapon_object_indices[slot];
		char const *held_name = held != NONE ? tag_get_name(weapon_get(held)->definition_index) : NULL;

		if (held_name && strstr(held_name, preferred) && !bots_weapon_empty(held))
			return NONE;
	}

	object_iterator_new(&iterator, _object_mask_weapon, 0);
	while (object_iterator_next(&iterator))
	{
		struct item_datum *item = item_get(iterator.index);
		real distance, score;
		short value;
		short slot;
		boolean held = FALSE;

		if (item->object.parent_object_index != NONE ||
			bots_item_unreachable(bot, iterator.index) ||
			!TEST_FLAG(item->object.flags, _object_connected_to_map_bit) ||
			TEST_FLAG(item->item.flags, _item_attached_to_unit_bit))
		{
			continue;
		}
		/* (Royale: none in the beam; a loot tier worth more) */
		if (!bots_royale_item_allowed(bot->player_index, &item->object.position))
			continue;
		distance = bots_distance3d(&item->object.position, position);
		value = bots_weapon_value(item->definition_index) + bots_royale_item_value(iterator.index);
		if (*preferred && tag_get_name(item->definition_index) && strstr(tag_get_name(item->definition_index), preferred))
			value += 20;
		else if (distance > maximum_distance)
			continue;
		/* (one it holds already: only its ammunition, which walking over
		takes, wanted for one emptied) */
		for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
		{
			long other = unit->unit.weapon_object_indices[slot];

			if (other != NONE && weapon_get(other)->definition_index == item->definition_index &&
				!bots_weapon_empty(other))
			{
				held = TRUE;
			}
		}
		if (held || value <= current_value)
			continue;
		score = distance - (real)(value - current_value) * 3.0f;
		if (score < best_score)
		{
			best_score = score;
			best_index = iterator.index;
		}
	}
	return best_index;
}

/* ---------- the map */

/* a place to roam to, of that weight in the map's profile (0: not of it) */
static void bots_add_roam_point(real_point3d const *point, real weight)
{
	real_point3d ground;
	long surface_index;

	if (bots_globals.roam_point_count >= BOTS_MAXIMUM_ROAM_POINTS)
		return;
	surface_index = bots_surface_below(point, &ground);
	if (surface_index == NONE)
		return;
	bots_globals.roam_points[bots_globals.roam_point_count] = ground;
	bots_globals.roam_surfaces[bots_globals.roam_point_count] = surface_index;
	bots_globals.roam_weights[bots_globals.roam_point_count] = weight;
	bots_globals.roam_weight_total += weight;
	bots_globals.roam_point_count++;
}

/* the bots' walkable surfaces let go */
static void bots_paths_release(void)
{
	if (bots_paths.walkable)
		free(bots_paths.walkable);
	if (bots_paths.undrivable)
		free(bots_paths.undrivable);
	if (bots_paths.undrivable_closed)
		free(bots_paths.undrivable_closed);
	csmemset(&bots_paths, 0, sizeof(bots_paths));
}

/* the surface's corners (at most BOTS_SURFACE_CORNERS), from its ring of
edges; 0 for one not the bsp's */
#define BOTS_SURFACE_CORNERS 16
static long bots_surface_corners(struct collision_bsp const *bsp, long surface_index, real_point3d *corners)
{
	struct collision_surface const *surface;
	long edge_index, count = 0;

	if (surface_index < 0 || surface_index >= bsp->surfaces.count)
		return 0;
	surface = TAG_BLOCK_GET_ELEMENT(&bsp->surfaces, surface_index, struct collision_surface);
	edge_index = surface->first_edge_index;
	do
	{
		struct collision_edge const *edge;
		boolean right;

		if (edge_index < 0 || edge_index >= bsp->edges.count)
			return 0;
		edge = TAG_BLOCK_GET_ELEMENT(&bsp->edges, edge_index, struct collision_edge);
		right = edge->surface_indices[1] == surface_index;
		if (!VALID_INDEX(edge->vertex_indices[right], bsp->vertices.count))
			return 0;
		corners[count++] = TAG_BLOCK_GET_ELEMENT(&bsp->vertices, edge->vertex_indices[right], struct collision_vertex)->point;
		edge_index = edge->edge_indices[right];
	} while (edge_index != surface->first_edge_index && count < BOTS_SURFACE_CORNERS);
	return count;
}

/* whether the object stands across the surface: a line over it at a biped's
knees or chest, from its middle to a little past an edge's, meets it, or
its middle is under it */
static boolean bots_surface_blocked(long object_index, real_point3d const *corners, long corner_count,
	real_point3d const *middle)
{
	static real const heights[] = { 0.35f, 1.0f };
	unsigned long flags = FLAG(_collision_test_front_facing_surfaces_bit) | FLAG(_collision_test_back_facing_surfaces_bit) |
		FLAG(_collision_test_objects_bit) | FLAG(_collision_test_objects_scenery_bit) |
		FLAG(_collision_test_objects_machines_bit);
	struct collision_result collision;
	real_point3d start = *middle;
	real_vector3d up = { 0.0f, 0.0f, 1.6f };
	long height, corner;

	start.z += 0.05f;
	if (collision_test_vector(flags, &start, &up, NONE, &collision) && collision.type == _collision_result_object &&
		collision.object_index == object_index)
	{
		return TRUE;
	}
	for (height = 0; height < (long)NUMBEROF(heights); height++)
	{
		start.z = middle->z + heights[height];
		for (corner = 0; corner < corner_count; corner++)
		{
			real_point3d const *a = &corners[corner], *b = &corners[(corner + 1) % corner_count];
			real_vector3d vector;
			real length, past;

			vector.i = 0.5f * (a->x + b->x) - start.x;
			vector.j = 0.5f * (a->y + b->y) - start.y;
			vector.k = 0.5f * (a->z + b->z) + heights[height] - start.z;
			/* (on a little past the edge: a door may stand on it) */
			length = (real)sqrt(vector.i * vector.i + vector.j * vector.j + vector.k * vector.k);
			if (length < 0.01f)
				continue;
			past = (length + 0.4f) / length;
			vector.i *= past;
			vector.j *= past;
			vector.k *= past;
			if (collision_test_vector(flags, &start, &vector, NONE, &collision) &&
				collision.type == _collision_result_object && collision.object_index == object_index)
			{
				return TRUE;
			}
		}
	}
	return FALSE;
}

/* the bots' copy of the structure's walkable surfaces, made (the searches
take it from then on); FALSE without one */
static boolean bots_paths_copy(void)
{
	struct structure_bsp *structure = global_structure_bsp_get();
	long count;

	if (!structure || structure->pathfinding_surfaces.count <= 0 || structure->collision_bsp.count <= 0 ||
		(bots_paths.source && bots_paths.source != structure))
	{
		return FALSE;
	}
	if (bots_paths.walkable)
		return TRUE;
	count = structure->pathfinding_surfaces.count;
	bots_paths.walkable = (byte *)malloc((size_t)count);
	bots_paths.undrivable = (long *)malloc((size_t)count * sizeof(long));
	bots_paths.undrivable_closed = (byte *)malloc((size_t)count);
	bots_paths.undrivable_count = 0;
	if (!bots_paths.walkable || !bots_paths.undrivable || !bots_paths.undrivable_closed)
	{
		bots_paths_release();
		return FALSE;
	}
	csmemcpy(bots_paths.walkable, structure->pathfinding_surfaces.address, (size_t)count);
	bots_paths.structure = *structure;
	bots_paths.structure.pathfinding_surfaces.address = bots_paths.walkable;
	bots_paths.source = structure;
	return TRUE;
}

/* a walkable surface of the bots' copy: its corners, its middle and how far
its corners are from it; FALSE for one not walkable (or not the bsp's) */
static boolean bots_paths_walkable_surface(struct collision_bsp const *bsp, long surface_index,
	real_point3d *corners, long *corner_count, real_point3d *middle, real *reach)
{
	long corner;

	if (surface_index >= bots_paths.structure.pathfinding_surfaces.count ||
		!TEST_FLAG(bots_paths.walkable[surface_index], BOTS_PATHFINDING_WALKABLE_BIT))
	{
		return FALSE;
	}
	*corner_count = bots_surface_corners(bsp, surface_index, corners);
	if (*corner_count < 3)
		return FALSE;
	middle->x = middle->y = middle->z = 0.0f;
	for (corner = 0; corner < *corner_count; corner++)
	{
		middle->x += corners[corner].x / (real)*corner_count;
		middle->y += corners[corner].y / (real)*corner_count;
		middle->z += corners[corner].z / (real)*corner_count;
	}
	*reach = 0.0f;
	for (corner = 0; corner < *corner_count; corner++)
		*reach = MAX(*reach, bots_distance3d(middle, &corners[corner]));
	return TRUE;
}

/* the walkable surfaces an object stands across closed to the bots' searches */
static void bots_paths_close_object(long object_index, char const *why)
{
	struct object_datum *object = object_get(object_index);
	struct collision_bsp const *bsp;
	long surface_index, closed = 0;

	if (bots_paths.learned_count >= (long)NUMBEROF(bots_paths.learned) || !bots_paths_copy())
		return;
	bots_paths.learned[bots_paths.learned_count++] = object_index;
	bsp = TAG_BLOCK_GET_ELEMENT(&bots_paths.structure.collision_bsp, 0, struct collision_bsp);
	for (surface_index = 0; surface_index < bsp->surfaces.count; surface_index++)
	{
		real_point3d corners[BOTS_SURFACE_CORNERS], middle;
		real reach;
		long corner_count;

		if (bots_paths_walkable_surface(bsp, surface_index, corners, &corner_count, &middle, &reach) &&
			bots_distance3d(&middle, &object->object.bounding_sphere_center) <
				object->object.bounding_sphere_radius + reach + 0.5f &&
			bots_surface_blocked(object_index, corners, corner_count, &middle))
		{
			bots_paths.walkable[surface_index] &= (byte)~FLAG(BOTS_PATHFINDING_WALKABLE_BIT);
			closed++;
		}
	}
	bots_paths.closed_count += closed;
	platform_log("bots: %s %s at (%.1f %.1f %.1f): %ld walkable surfaces closed", why,
		tag_get_name(object->definition_index), object->object.bounding_sphere_center.x,
		object->object.bounding_sphere_center.y, object->object.bounding_sphere_center.z, closed);
}

boolean bots_paths_close_boxes(real_point3d const *minimums, real_point3d const *maximums, long count)
{
	struct collision_bsp const *bsp;
	long box;

	if (bots_paths.boxes_closed)
		return TRUE;
	if (!bots_paths_copy())
		return FALSE;
	bots_paths.boxes_closed = TRUE;
	bsp = TAG_BLOCK_GET_ELEMENT(&bots_paths.structure.collision_bsp, 0, struct collision_bsp);
	for (box = 0; box < count; box++)
	{
		real_point3d const *minimum = &minimums[box], *maximum = &maximums[box];
		long surface_index, closed = 0;

		for (surface_index = 0; surface_index < bsp->surfaces.count; surface_index++)
		{
			real_point3d corners[BOTS_SURFACE_CORNERS], middle;
			real reach;
			long corner_count;

			if (bots_paths_walkable_surface(bsp, surface_index, corners, &corner_count, &middle, &reach) &&
				middle.x > minimum->x && middle.x < maximum->x && middle.y > minimum->y && middle.y < maximum->y &&
				middle.z > minimum->z && middle.z < maximum->z)
			{
				bots_paths.walkable[surface_index] &= (byte)~FLAG(BOTS_PATHFINDING_WALKABLE_BIT);
				closed++;
			}
		}
		bots_paths.closed_count += closed;
		platform_log("bots: blocked box %ld (%.1f %.1f %.1f .. %.1f %.1f %.1f): %ld walkable surfaces closed", box,
			minimum->x, minimum->y, minimum->z, maximum->x, maximum->y, maximum->z, closed);
	}
	return TRUE;
}

/* the walkable surfaces with no room above them closed, a few a tick from
the game's start: a floor that goes on under a wall (Longest's bases: the
floor's strips under the walls joined the rooms either side, and a team's
bots walked into the wall a whole game). A surface is closed whose middle,
or most of the points halfway from it to its corners, have the level less
than half a biped's height above them */
#define BOTS_PATHS_SCAN_A_TICK 32
static void bots_paths_scan(void)
{
	struct collision_bsp const *bsp;
	long scanned;

	if (bots_paths.scan_done || !bots_paths_copy())
		return;
	bots_paths.scan_ticks++;
	bsp = TAG_BLOCK_GET_ELEMENT(&bots_paths.structure.collision_bsp, 0, struct collision_bsp);
	for (scanned = 0; scanned < BOTS_PATHS_SCAN_A_TICK; scanned++)
	{
		long surface_index = bots_paths.scan_index++;
		real_point3d corners[BOTS_SURFACE_CORNERS], middle;
		real reach;
		long corner_count, sample, covered = 0;

		if (surface_index >= bsp->surfaces.count || surface_index >= bots_paths.structure.pathfinding_surfaces.count)
		{
			bots_paths.scan_done = TRUE;
			platform_log("bots: %ld walkable surfaces with no room above closed, %ld to vehicles (%ld ticks, %d "
				"surfaces a tick)", bots_paths.roofed_count, bots_paths.undrivable_count, bots_paths.scan_ticks,
				BOTS_PATHS_SCAN_A_TICK);
			return;
		}
		if (!bots_paths_walkable_surface(bsp, surface_index, corners, &corner_count, &middle, &reach))
			continue;
		/* (the middle first: covered, the surface is; else most of the
		points between it and the corners) */
		for (sample = -1; sample < corner_count; sample++)
		{
			unsigned long flags = FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit) |
				FLAG(_collision_test_back_facing_surfaces_bit);
			real_vector3d up = { 0.0f, 0.0f, 0.35f };
			struct collision_result collision;
			real_point3d point = middle;

			if (sample >= 0)
			{
				point.x = 0.5f * (middle.x + corners[sample].x);
				point.y = 0.5f * (middle.y + corners[sample].y);
				point.z = 0.5f * (middle.z + corners[sample].z);
			}
			point.z += 0.05f;
			if (collision_test_vector(flags, &point, &up, NONE, &collision))
			{
				if (sample < 0)
				{
					covered = corner_count;
					break;
				}
				covered++;
			}
		}
		if (covered * 2 > corner_count)
		{
			bots_paths.walkable[surface_index] &= (byte)~FLAG(BOTS_PATHFINDING_WALKABLE_BIT);
			bots_paths.roofed_count++;
		}
		/* (a vehicle's height, a unit and a half, of room above its middle:
		else a way for those on foot alone) */
		else
		{
			real_vector3d up = { 0.0f, 0.0f, 1.5f };
			struct collision_result collision;
			real_point3d point = middle;

			point.z += 0.05f;
			if (collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit) |
				FLAG(_collision_test_back_facing_surfaces_bit), &point, &up, NONE, &collision))
			{
				bots_paths.undrivable[bots_paths.undrivable_count++] = surface_index;
			}
		}
	}
}

static boolean bots_paths_learned(long object_index)
{
	long index;

	for (index = 0; index < bots_paths.learned_count; index++)
	{
		if (bots_paths.learned[index] == object_index)
			return TRUE;
	}
	return FALSE;
}

/* whether the point is on or in the object (by its bounding sphere) */
static boolean bots_object_holds(struct object_datum *object, real_point3d const *point)
{
	return bots_distance2d(&object->object.bounding_sphere_center, point) < object->object.bounding_sphere_radius + 0.4f &&
		fabs(object->object.bounding_sphere_center.z - point->z) < object->object.bounding_sphere_radius + 1.0f;
}

/* the scenery or machine (with a collision model) the point is on or in,
the nearest; NONE for none */
static long bots_object_at(real_point3d const *point)
{
	struct object_iterator iterator;
	long best_index = NONE;
	real best_distance = REAL_MAX;

	object_iterator_new(&iterator, _object_mask_scenery | _object_mask_machine, 0);
	while (object_iterator_next(&iterator))
	{
		struct object_datum *object = object_get(iterator.index);
		real distance;

		if (object_definition_get(object->definition_index)->object.collision_model.index == NONE ||
			!bots_object_holds(object, point))
		{
			continue;
		}
		distance = bots_distance3d(&object->object.bounding_sphere_center, point);
		if (distance < best_distance)
		{
			best_distance = distance;
			best_index = iterator.index;
		}
	}
	return best_index;
}

/* whether one of the map's game places (a flag's stand, a teleporter, a
hill's corner, a ball's spawn) is on or in the object: never in the way */
static boolean bots_object_marks_place(struct object_datum *object)
{
	struct scenario *scenario = global_scenario_get();
	long index;

	for (index = 0; scenario && index < scenario->netgame_flags.count; index++)
	{
		struct scenario_netgame_flag *flag =
			TAG_BLOCK_GET_ELEMENT(&scenario->netgame_flags, index, struct scenario_netgame_flag);

		if (bots_object_holds(object, &flag->position))
			return TRUE;
	}
	return FALSE;
}

/* whether the point stands on the object (the level or another object
under it first) */
static boolean bots_object_supports(long object_index, real_point3d const *point)
{
	struct collision_result collision;
	real_point3d start = *point;
	real_vector3d down = { 0.0f, 0.0f, -1.2f };

	start.z += 0.4f;
	return collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit) |
		FLAG(_collision_test_objects_bit) | FLAG(_collision_test_objects_scenery_bit) |
		FLAG(_collision_test_objects_machines_bit), &start, &down, NONE, &collision) &&
		collision.type == _collision_result_object && collision.object_index == object_index;
}

/* a path's obstacle avoidance found no way past where the bot is: the
scenery and machines about it (not the bipeds and vehicles, which move) are
in the way, their surfaces closed to the searches from now on (Sidewinder's
blast door between the bases is scenery: the search, over the structure
alone, goes through it, the shortest way, and the avoidance then finds no
way past; more than half of the searches across that map failed so). A
rock or a tree the avoidance goes around is never in the way. How many
were learnt */
static long bots_paths_learn(real_point3d const *position, real_point3d const *goal)
{
	struct object_iterator iterator;
	long learned = 0;

	object_iterator_new(&iterator, _object_mask_scenery | _object_mask_machine, 0);
	while (object_iterator_next(&iterator))
	{
		struct object_datum *object = object_get(iterator.index);
		struct object_definition *definition = object_definition_get(object->definition_index);

		/* (not what the bot or its goal stands on or in: a flag's stand, a
		teleporter's base; what the bot stands beside, within its bounding
		sphere but on the level, is learnt: a bot pressed against
		Sidewinder's blast door before it was learnt never learnt it) */
		if (definition->object.collision_model.index == NONE ||
			bots_distance2d(&object->object.bounding_sphere_center, position) > object->object.bounding_sphere_radius + 4.5f ||
			fabs(object->object.bounding_sphere_center.z - position->z) > object->object.bounding_sphere_radius + 2.0f ||
			(bots_object_holds(object, position) && bots_object_supports(iterator.index, position)) ||
			bots_object_holds(object, goal) ||
			bots_paths_learned(iterator.index) || bots_object_marks_place(object))
		{
			continue;
		}
		bots_paths_close_object(iterator.index, "in the way:");
		learned++;
	}
	return learned;
}

/* the way off a closed surface: away from the nearest of what closed it */
static boolean bots_paths_escape_direction(real_point3d const *position, real *direction)
{
	long index, nearest = NONE;
	real nearest_distance = REAL_MAX;

	for (index = 0; index < bots_paths.learned_count; index++)
	{
		struct object_datum *object = object_try_and_get(bots_paths.learned[index]);
		real distance;

		if (!object)
			continue;
		distance = bots_distance2d(&object->object.bounding_sphere_center, position);
		if (distance < nearest_distance && distance < object->object.bounding_sphere_radius + 4.0f)
		{
			nearest_distance = distance;
			nearest = index;
		}
	}
	if (nearest == NONE)
		return FALSE;
	{
		struct object_datum *object = object_get(bots_paths.learned[nearest]);

		*direction = (real)atan2(position->y - object->object.bounding_sphere_center.y,
			position->x - object->object.bounding_sphere_center.x);
	}
	return TRUE;
}

/* the bots' searches' walkable surfaces, the structure's to begin with,
less those of a machine its definition calls a pathfinding obstacle (not an
elevator, nor a door open now that is none open) */
static void bots_prepare_paths(void)
{
	struct object_iterator iterator;

	bots_paths_release();
	object_iterator_new(&iterator, _object_mask_machine, 0);
	while (object_iterator_next(&iterator))
	{
		struct object_datum *object = object_get(iterator.index);
		struct machine_definition *definition = machine_definition_get(object->definition_index);

		if (!TEST_FLAG(definition->machine.flags, _machine_is_pathfinding_obstacle_bit) ||
			TEST_FLAG(definition->machine.flags, _machine_is_elevator_bit) ||
			(device_get_position(iterator.index) > 0.5f &&
				TEST_FLAG(definition->machine.flags, _machine_is_not_pathfinding_obstacle_when_open_bit)))
		{
			continue;
		}
		bots_paths_close_object(iterator.index, "a machine in the way:");
	}
}

/* the places a bot roams to: the item spawns and the player starting
locations (once the level's BSP is in) */
/* the map's teleporters: each entrance (a teleporter source flag) on ground
the walkable surfaces reach, and the exit the game sends a player to from it
(game_engine_update_teleporter: the first target flag of the entrance's
team number) */
static void bots_prepare_teleporters(struct scenario *scenario)
{
	long index;

	bots_globals.teleporter_count = 0;
	for (index = 0; index < scenario->netgame_flags.count; index++)
	{
		struct scenario_netgame_flag *source =
			TAG_BLOCK_GET_ELEMENT(&scenario->netgame_flags, index, struct scenario_netgame_flag);
		long target_index, surface_index;
		real_point3d ground;

		if (source->type != _netgame_flag_teleporter_source ||
			bots_globals.teleporter_count >= BOTS_MAXIMUM_TELEPORTERS)
		{
			continue;
		}
		for (target_index = 0; target_index < scenario->netgame_flags.count; target_index++)
		{
			struct scenario_netgame_flag *target =
				TAG_BLOCK_GET_ELEMENT(&scenario->netgame_flags, target_index, struct scenario_netgame_flag);

			if (target->type == _netgame_flag_teleporter_target && target->team_index == source->team_index)
			{
				surface_index = bots_surface_below(&source->position, &ground);
				if (surface_index != NONE)
				{
					long teleporter = bots_globals.teleporter_count++;

					bots_globals.teleporter_entrances[teleporter] = source->position;
					bots_globals.teleporter_entrance_surfaces[teleporter] = surface_index;
					bots_globals.teleporter_exits[teleporter] = target->position;
					bots_globals.teleporter_turns[teleporter] = target->facing - source->facing;
				}
				break;
			}
		}
	}
	platform_log("bots: %ld teleporters on this map", bots_globals.teleporter_count);
}

static void bots_prepare_map(void)
{
	struct scenario *scenario = global_scenario_get();
	long index;

	bots_globals.map_ready = TRUE;
	bots_globals.roam_point_count = 0;
	bots_globals.roam_weight_total = 0.0f;
	/* (how people played the map: before the weapons are known) */
	bots_profile_load(global_scenario_index != NONE ? tag_get_name(global_scenario_index) : NULL);
	bots_weapon_kinds.count = 0;
	bots_prepare_paths();
	if (!scenario)
		return;
	bots_prepare_teleporters(scenario);
	for (index = 0; index < scenario->netgame_equipment.count; index++)
	{
		struct scenario_netgame_equipment *equipment =
			TAG_BLOCK_GET_ELEMENT(&scenario->netgame_equipment, index, struct scenario_netgame_equipment);

		bots_add_roam_point(&equipment->position, 0.0f);
	}
	for (index = 0; index < scenario->players.count; index += 2)
	{
		struct player_starting_location *location =
			TAG_BLOCK_GET_ELEMENT(&scenario->players, index, struct player_starting_location);

		bots_add_roam_point(&location->position, 0.0f);
	}
	/* (the map profile's: where people were, more where they fought, and
	where they picked up weapons) */
	{
		real_point3d point;
		real weight, fights;

		for (index = 0; bots_profile_spot(index, &point, &weight, &fights); index++)
			bots_add_roam_point(&point, weight * (1.0f + 2.0f * fights));
		for (index = 0; bots_profile_pickup(index, &point, &weight); index++)
			bots_add_roam_point(&point, weight * 5.0f);
	}
	/* (those a vehicle may be driven to: under the open sky) */
	bots_globals.roam_outdoors_count = 0;
	csmemset(bots_globals.roam_drive_failures, 0, sizeof(bots_globals.roam_drive_failures));
	for (index = 0; index < bots_globals.roam_point_count; index++)
	{
		bots_globals.roam_outdoors[index] = bots_vehicle_outdoors(&bots_globals.roam_points[index]);
		if (bots_globals.roam_outdoors[index])
			bots_globals.roam_outdoors_count++;
	}
	{
		real_point3d low = { REAL_MAX, REAL_MAX, REAL_MAX }, high = { -REAL_MAX, -REAL_MAX, -REAL_MAX };

		for (index = 0; index < bots_globals.roam_point_count; index++)
		{
			low.x = MIN(low.x, bots_globals.roam_points[index].x);
			low.y = MIN(low.y, bots_globals.roam_points[index].y);
			low.z = MIN(low.z, bots_globals.roam_points[index].z);
			high.x = MAX(high.x, bots_globals.roam_points[index].x);
			high.y = MAX(high.y, bots_globals.roam_points[index].y);
			high.z = MAX(high.z, bots_globals.roam_points[index].z);
		}
		bots_globals.roam_low = low;
		bots_globals.roam_high = high;
		platform_log("bots: %ld places to roam on this map (%ld under the open sky), over %.0f units",
			bots_globals.roam_point_count, bots_globals.roam_outdoors_count,
			bots_globals.roam_point_count > 0 ? (double)bots_distance2d(&low, &high) : 0.0);
	}
}

static void bots_campaign_reset(void);

void bots_initialize_for_new_map(void)
{
	long index;

	csmemset(bots_globals.bots, 0, sizeof(bots_globals.bots));
	for (index = 0; index < BOTS_MAXIMUM; index++)
		bots_globals.bots[index].player_index = NONE;
	csmemset(&bots_globals.player_bot, 0, sizeof(bots_globals.player_bot));
	bots_globals.player_bot.player_index = NONE;
	/* (basic training's orders are the last map's) */
	for (index = 0; index < BOTS_MAXIMUM; index++)
		bots_set_order(index, NULL);
	bots_globals.map_ready = FALSE;
	/* (debug.campaign_bot begins again on the new level) */
	bots_campaign_reset();
	bots_globals.roam_point_count = 0;
	bots_globals.teleporter_count = 0;
	bots_globals.teleports = 0;
	bots_globals.ticks = 0;
	bots_globals.searches = 0;
	bots_globals.search_failures = 0;
	bots_globals.search_partials = 0;
	bots_globals.search_overflows = 0;
	bots_globals.search_unavoided = 0;
	bots_globals.search_unsmoothed = 0;
	bots_globals.stuck_events = 0;
	bots_globals.stuck_giveups = 0;
	csmemset(bots_globals.aim_shots, 0, sizeof(bots_globals.aim_shots));
	csmemset(bots_globals.aim_hits, 0, sizeof(bots_globals.aim_hits));
	bots_globals.aim_head_shots = 0;
	bots_globals.aim_scan_tick = 0;
	csmemset(bots_globals.camo_looks, 0, sizeof(bots_globals.camo_looks));
	csmemset(bots_globals.camo_notices, 0, sizeof(bots_globals.camo_notices));
	csmemset(bots_globals.camo_tracks, 0, sizeof(bots_globals.camo_tracks));
	csmemset(bots_globals.camo_losses, 0, sizeof(bots_globals.camo_losses));
	csmemset(bots_globals.camo_shots, 0, sizeof(bots_globals.camo_shots));
	csmemset(bots_globals.camo_hits, 0, sizeof(bots_globals.camo_hits));
	bots_globals.camo_fire_backs = 0;
	csmemset(bots_globals.range_shots, 0, sizeof(bots_globals.range_shots));
	csmemset(bots_globals.range_hits, 0, sizeof(bots_globals.range_hits));
	csmemset(bots_globals.combos, 0, sizeof(bots_globals.combos));
	bots_globals.blows = 0;
	bots_globals.dodges = 0;
	bots_globals.jumps = 0;
	bots_globals.crouches = 0;
	bots_globals.recharges = 0;
	bots_globals.health_fetches = 0;
	bots_globals.power_fetches = 0;
	bots_globals.power_waits = 0;
	bots_globals.regroups = 0;
	csmemset(bots_globals.boards, 0, sizeof(bots_globals.boards));
	csmemset(bots_globals.drives, 0, sizeof(bots_globals.drives));
	bots_globals.drive_ticks = 0;
	bots_globals.ride_ticks = 0;
	bots_globals.fly_ticks = 0;
	bots_globals.unstick_ticks = 0;
	bots_globals.fly_deaths = 0;
	bots_globals.fly_crashes = 0;
	bots_globals.vehicle_kills = 0;
	bots_globals.vehicle_deaths = 0;
	bots_globals.exits_overturned = 0;
	bots_globals.exits_stuck = 0;
	bots_globals.exits_driverless = 0;
	bots_globals.exits_still = 0;
	bots_globals.exits_bail = 0;
	bots_globals.exits_objective = 0;
	bots_globals.vehicles = FALSE;
	/* (what the bots saw and their teams knew is the last map's) */
	bots_knowledge_reset();
	bots_tactics_reset();
	bots_objectives_reset();
	bots_command_reset();
	/* (the first line a minute into the game) */
	bots_globals.last_report_tick = 0;
	/* (the weapon definitions are the new map's) */
	bots_weapon_kinds.count = 0;
}

void bots_dispose_from_old_map(void)
{
	bots_knowledge_reset();
	bots_tactics_reset();
	bots_objectives_reset();
	bots_command_reset();
	bots_paths_release();
	bots_globals.map_ready = FALSE;
}

/* ---------- path searches */

/* the search's way to its destination (or as near as it came): each
surface's entry point (path_state_build_path's raw steps, at most 64), the
endpoint last. TRUE with steps */
static boolean bots_path_raw_steps(struct path_state *state, struct path_step *raw_steps, short *raw_step_count,
	boolean *steps_finish_path, real_point3d *endpoint)
{
	short node_index, child_index = NONE;

	*steps_finish_path = TRUE;
	*raw_step_count = 0;
	if (!state->destination_valid || state->node_count <= 0)
		return FALSE;
	node_index = path_node_from_hash_table(state, state->destination.surface_index);
	*endpoint = state->destination.point;
	if (node_index == NONE)
	{
		node_index = state->closest_node_index;
		*endpoint = state->closest_point;
	}
	if (node_index < 0 || node_index >= state->node_count)
		return FALSE;
	*raw_step_count = (short)MIN(state->node_list[node_index].depth + 1, 64);
	while (node_index != NONE)
	{
		struct path_node *node;

		if (node_index < 0 || node_index >= state->node_count)
			return FALSE;
		node = &state->node_list[node_index];
		if (node->depth >= 64)
			*steps_finish_path = FALSE;
		else if (node->depth >= 0 && node->depth < *raw_step_count)
		{
			raw_steps[node->depth].surface_index = node->surface_index;
			raw_steps[node->depth].point = child_index == NONE ? *endpoint : state->node_list[child_index].entry_point;
		}
		else
			return FALSE;
		child_index = node_index;
		node_index = node->parent_node_index;
	}
	return *raw_step_count > 0;
}

/* the path as path_state_build_path makes it, the steps smoothed, but not
taken round the objects about (the obstacle avoidance found no way round:
the other bots crowding a narrow way out of a base, Longest's, all waiting
on each other); the bots push past each other, and one that stops moving
sidesteps and jumps. TRUE with a path */
static boolean bots_build_path_unavoided(struct path_state *state, struct path_result *path)
{
	struct path_step raw_steps[64];
	struct path_step smoothed_steps[MAXIMUM_SMOOTHED_PATH_STEPS];
	short raw_step_count, smoothed_step_count = 0;
	boolean steps_finish_path;
	real_point3d endpoint;

	csmemset(path, 0, sizeof(*path));
	if (!bots_path_raw_steps(state, raw_steps, &raw_step_count, &steps_finish_path, &endpoint))
		return FALSE;
	path_smooth(state, raw_step_count, raw_steps, &smoothed_step_count, smoothed_steps, &steps_finish_path);
	if (smoothed_step_count <= 0)
		return FALSE;
	smoothed_step_count = MIN(smoothed_step_count, MAXIMUM_SMOOTHED_PATH_STEPS);
	path->valid = TRUE;
	path->endpoint.point = endpoint;
	path->endpoint.surface_index = smoothed_steps[smoothed_step_count - 1].surface_index;
	path->steps_finish_path = steps_finish_path;
	path->step_count = (char)smoothed_step_count;
	path->step_index = 0;
	csmemcpy(path->steps, smoothed_steps, smoothed_step_count * sizeof(struct path_step));
	return TRUE;
}

/* a path that goes nowhere: short of its end, every step where the bot
stands. The smoothing (path_smooth) gave one at the foot of a steep bank:
all four of its steps the same point a few centimetres from the bot, which
it took as reached at once and searched again, the same, while it slid
about (Sidewinder's banks up to the side ledges) */
static boolean bots_path_stalls(struct path_result const *path, real_point3d const *start)
{
	return path->valid && !path->steps_finish_path && path->step_count > 0 &&
		bots_distance2d(&path->steps[path->step_count - 1].point, start) <= BOTS_STEP_REACHED;
}

/* a stalling path's steps instead the search's own, unsmoothed: the next
surfaces' entry points beyond where the bot stands (up the bank), four at
most. TRUE when made */
static boolean bots_path_unsmoothed(struct path_state *state, real_point3d const *start, struct path_result *path)
{
	struct path_step raw_steps[64];
	short raw_step_count, step, count = 0;
	boolean steps_finish_path;
	real_point3d endpoint;
	struct path_result result;

	if (!bots_path_raw_steps(state, raw_steps, &raw_step_count, &steps_finish_path, &endpoint))
		return FALSE;
	csmemset(&result, 0, sizeof(result));
	for (step = 0; step < raw_step_count && count < (short)NUMBEROF(result.steps); step++)
	{
		if (!count && bots_distance2d(&raw_steps[step].point, start) <= BOTS_STEP_REACHED)
			continue;
		result.steps[count++] = raw_steps[step];
	}
	if (!count)
		return FALSE;
	result.valid = TRUE;
	result.steps_finish_path = steps_finish_path && step >= raw_step_count;
	result.step_count = (char)count;
	result.endpoint.point = endpoint;
	result.endpoint.surface_index = result.steps[count - 1].surface_index;
	*path = result;
	return TRUE;
}

/* a search's answer made a path: the way to the goal (or as near as the
search came); when the path's obstacle avoidance finds no way, again with
what the goal or the bot stands on (a flag's stand, a teleporter's base) no
obstacle, and failing that, the scenery and machines about the bot are
learnt to be in the way (the next searches go round them) and this once the
path is taken without the avoidance. TRUE with a path */
static boolean bots_search_build(struct path_state *state, real_point3d const *start, real_point3d const *goal,
	struct path_result *path)
{
	long object_index;

	if (state->node_count <= 0)
		return FALSE;
	if (path_state_build_path(state, path) && path->step_count > 0)
		return TRUE;
	object_index = bots_object_at(goal);
	if (object_index == NONE)
		object_index = bots_object_at(start);
	if (object_index != NONE)
	{
		state->input.ignore_target_object_index = object_index;
		csmemset(path, 0, sizeof(*path));
		if (path_state_build_path(state, path) && path->step_count > 0)
			return TRUE;
	}
	/* (something new learnt: a new search, round it) */
	if (bots_paths_learn(start, goal) > 0)
		return FALSE;
	if (!bots_build_path_unavoided(state, path))
		return FALSE;
	bots_globals.search_unavoided++;
	return TRUE;
}

/* the teleporter a bot goes by to its goal, as people take one when it is
the shorter way (measured in an internet game: 0.7 a minute a player): of
those whose entrance is not where the bot stands, the one whose way, the
straight line to the entrance and on from its exit to the goal, is shortest,
if that and a seventh more and two units is shorter than the straight line
to the goal (a teleporter's way is about as straight as the walk, and a
detour to one costs); kept until it is used or for half a minute, then not
again for twenty seconds */
static void bots_choose_teleporter(struct bots_bot *bot, long unit_index)
{
	long now = game_time_get();
	real_point3d const *position = &object_get(unit_index)->object.position;
	real direct, best = REAL_MAX;
	long index, best_index = NONE;

	if (bot->via_teleporter != NONE)
	{
		if (now < bot->via_until_tick)
			return;
		bot->via_teleporter = NONE;
		bot->via_next_tick = now + TICKS_PER_SECOND * 20;
	}
	/* (a vehicle goes by none) */
	if (bot->smooth || now < bot->via_next_tick || bot->goal_kind == _bots_goal_none ||
		bots_globals.teleporter_count <= 0 || TEST_FLAG(_object_mask_vehicle, object_get(unit_index)->object.type))
	{
		return;
	}
	direct = bots_distance3d(position, &bot->goal_point);
	for (index = 0; index < bots_globals.teleporter_count; index++)
	{
		real to_entrance = bots_distance3d(position, &bots_globals.teleporter_entrances[index]);
		real way = to_entrance + bots_distance3d(&bots_globals.teleporter_exits[index], &bot->goal_point);

		/* (one people take, by the map's profile: more readily) */
		if (bots_profile_teleporter_uses(&bots_globals.teleporter_entrances[index]) > 0.0f)
			way *= 0.85f;
		if (to_entrance > 1.0f && way < best)
		{
			best = way;
			best_index = index;
		}
	}
	if (best_index != NONE && best * 1.15f + 2.0f < direct)
	{
		bot->via_teleporter = best_index;
		bot->via_until_tick = now + TICKS_PER_SECOND * 30;
	}
}

/* a path from where the bot's unit is to its goal, searched now (a few a
tick: a bot past them asks again next tick), into the bot's path */
static void bots_search(struct bots_bot *bot, long unit_index)
{
	struct path_state *state;
	struct path_input input;
	struct path_result path;
	real_point3d start;
	long start_surface_index;
	boolean reached;
	boolean drive;

	real_point3d const *goal;
	long goal_surface_index;

	if (bots_globals.tick_searches >= BOTS_SEARCHES_A_TICK || bot->goal_surface_index == NONE)
		return;
	/* (by a teleporter: to its entrance) */
	bots_choose_teleporter(bot, unit_index);
	goal = bot->via_teleporter != NONE ? &bots_globals.teleporter_entrances[bot->via_teleporter] : &bot->goal_point;
	goal_surface_index = bot->via_teleporter != NONE ?
		bots_globals.teleporter_entrance_surfaces[bot->via_teleporter] : bot->goal_surface_index;
	if (!bots_globals.search)
	{
		bots_globals.search = (struct path_state *)malloc(sizeof(struct path_state));
		if (!bots_globals.search)
			return;
	}
	state = bots_globals.search;
	start_surface_index = bots_unit_surface(unit_index, &start);
	if (start_surface_index == NONE)
		return;
	/* (on a surface closed to the searches, whose way out may be closed
	too: away from what closed it first, a second) */
	if (bots_paths.walkable && start_surface_index < bots_paths.structure.pathfinding_surfaces.count &&
		!TEST_FLAG(bots_paths.walkable[start_surface_index], BOTS_PATHFINDING_WALKABLE_BIT) &&
		bots_paths_escape_direction(&start, &bot->escape_direction))
	{
		bot->escape_until_tick = game_time_get() + TICKS_PER_SECOND;
		bot->path.valid = FALSE;
		bot->path_tick = game_time_get();
		return;
	}
	bots_globals.tick_searches++;
	bots_globals.searches++;
	bot->searches++;
	path_input_new(&input, BOTS_PATH_RADIUS, FALSE, unit_index);
	path_input_set_start(&input, &start, start_surface_index);
	path_state_new(&input, state, NULL);
	/* (the walkable surfaces less those closed by what is in the way) */
	if (bots_paths_copy() && state->structure == bots_paths.source)
		state->structure = &bots_paths.structure;
	/* (a path to as near the goal as the search reaches: a long way across a
	large level is more surfaces than a search holds, and the bot searches
	again from there) */
	path_state_destination(state, goal, goal_surface_index, 1000.0f);
	/* (a vehicle's: the surfaces with no room for it closed, but where it
	is and where it goes) */
	drive = TEST_FLAG(_object_mask_vehicle, object_get(unit_index)->object.type) && state->structure == &bots_paths.structure;
	if (drive)
	{
		long index;

		for (index = 0; index < bots_paths.undrivable_count; index++)
		{
			long surface = bots_paths.undrivable[index];

			bots_paths.undrivable_closed[index] = surface != start_surface_index && surface != goal_surface_index &&
				TEST_FLAG(bots_paths.walkable[surface], BOTS_PATHFINDING_WALKABLE_BIT);
			if (bots_paths.undrivable_closed[index])
				bots_paths.walkable[surface] &= (byte)~FLAG(BOTS_PATHFINDING_WALKABLE_BIT);
		}
	}
	path_state_find(state);
	reached = state->node_count > 0 && path_node_from_hash_table(state, goal_surface_index) != NONE;
	if (state->node_count >= PATH_NODE_LIST_SIZE)
		bots_globals.search_overflows++;
	if (!reached)
		bots_globals.search_partials++;
	csmemset(&path, 0, sizeof(path));
	if (bots_search_build(state, &start, goal, &path))
	{
		if (bots_path_stalls(&path, &start) && bots_path_unsmoothed(state, &start, &path))
			bots_globals.search_unsmoothed++;
		bot->path = path;
		bot->path.step_index = 0;
		bot->path_failures = 0;
		bot->path_short = !reached;
		if (!bot->path_short)
			bot->climb_until_tick = 0;
	}
	else
	{
		bot->path.valid = FALSE;
		bot->path_failures++;
		bots_globals.search_failures++;
	}
	/* (the surfaces closed to the vehicle open again) */
	if (drive)
	{
		long index;

		for (index = 0; index < bots_paths.undrivable_count; index++)
		{
			if (bots_paths.undrivable_closed[index])
				bots_paths.walkable[bots_paths.undrivable[index]] |= (byte)FLAG(BOTS_PATHFINDING_WALKABLE_BIT);
		}
	}
	/* (a teleporter it finds no way to: the way without it) */
	if (bot->via_teleporter != NONE && !reached)
	{
		bot->via_teleporter = NONE;
		bot->via_next_tick = game_time_get() + TICKS_PER_SECOND * 20;
		bot->path.valid = FALSE;
	}
	/* (an item it finds no way to: another, and not this one a while) */
	else if (bot->goal_kind == _bots_goal_item && !reached)
	{
		bots_item_set_unreachable(bot, bot->item_index);
		bot->goal_kind = _bots_goal_none;
		bot->path.valid = FALSE;
	}
	bot->path_tick = game_time_get();
}

/* ---------- active camouflage

A bot sees a camouflaged enemy as a player does: now and then, never
surely nor never. The game's own camouflage says how hidden the enemy is
(units.c's active_camouflage: 1 whole, rising from 0 over four seconds once
picked up; each shot takes the weapon's "ding" off it, 0.1 for most, and it
grows back at the weapon's rate, a flicker; a hit takes the damage's part
off it; game_engine.c). At each look the bot notices one in a line of sight
by a chance from a rate a second (bots_camo_notice_rate): its shimmer, the
plainer the nearer (half as plain at BOTS_CAMO_NEAR), the faster it moves
(across the bot's sight more than along it; a still one hardly at all) and
the nearer the centre of the bot's view; and its giveaways, much plainer
for a moment: the camouflage gone (a shot's flicker, a hit, fading), a shot,
its shield's flare as it is hit, a blow. Out of view, only one close by
(its steps) or, for a bot hurt, one firing (the shots' way). The skill's
camo_notice scales it all. Once fought, a camouflaged target is lost by a
chance too (bots_camo_lose_rate), the more as it crosses the bot's sight and
the further it is, much less while it gives itself away, and the less the
more skilled the bot; lost, the bot searches where it last saw it (its
goal, its look) and fires back at the shots of one still firing at it
(bots_bot_fire_back). Its aim at one is blurred (bots_camo_blur): an error
and a wander up to three times as large, settling as much slower, as
plain again as the enemy gives itself away. The same for every enemy, a
player or a bot. All of it is the game state at the tick and the bot's own
random numbers, and none of it runs for a game without camouflage. */

/* a camouflaged enemy as a bot sees it */
struct bots_camo_sight
{
	/* its camouflage: the unit's active_camouflage (0 to 1) */
	real camouflage;
	real distance;
	/* how far off the centre of the bot's view, a part of half its view
	(more than 1: out of it) */
	real off_view;
	/* its speed across the bot's sight and along it (world units a tick) */
	real across;
	real along;
	/* its giveaways, 0 to 1: a shot (1 as it fires, gone in half a
	second), a hit (its shield's flare, a wound), a blow */
	real fired;
	real hurt;
	boolean melee;
	/* the bot was hurt in the last two seconds: it turns to the shots */
	boolean bot_hurt;
};

/* how plain a shape is at that distance (1 close by, a half at near) */
static real bots_camo_size(real distance, real near)
{
	real part = distance / near;

	return 1.0f / (1.0f + part * part);
}

/* the giveaways' rate a second, before the skill's scale */
static real bots_camo_giveaway(struct bots_camo_sight const *sight)
{
	real rate = BOTS_CAMO_FLICKER_RATE * (1.0f - sight->camouflage) + BOTS_CAMO_FIRED_RATE * sight->fired +
		BOTS_CAMO_HURT_RATE * sight->hurt + (sight->melee ? BOTS_CAMO_MELEE_RATE : 0.0f);

	return rate * bots_camo_size(sight->distance, BOTS_CAMO_GIVEAWAY_NEAR);
}

/* how much its place in the bot's view lets it be seen: 1 at the centre, a
third at the view's edge; out of view, a little close by (its steps), and
for a bot hurt, some while it fires */
static real bots_camo_view(struct bots_camo_sight const *sight)
{
	if (sight->off_view <= 1.0f)
		return 1.0f - 0.7f * sight->off_view;
	if (sight->distance <= 3.0f)
		return 0.15f;
	return sight->bot_hurt && sight->fired > 0.0f ? 0.3f : 0.0f;
}

/* the rate a second at which the bot notices a camouflaged enemy */
static real bots_camo_notice_rate(struct bots_skill_definition const *skill, struct bots_camo_sight const *sight)
{
	real motion = MIN((sight->across + 0.4f * sight->along) / BOTS_CAMO_RUN_SPEED, 1.5f);
	real shimmer = bots_camo_size(sight->distance, BOTS_CAMO_NEAR) * (0.1f + 1.4f * motion);

	return skill->camo_notice * bots_camo_view(sight) * (shimmer + bots_camo_giveaway(sight));
}

/* the rate a second at which the bot loses a camouflaged enemy it fights:
more as it crosses the bot's sight and the further it is, much less while
it gives itself away (by the square of the giveaways: one firing on is
hardly lost) */
static real bots_camo_lose_rate(struct bots_skill_definition const *skill, struct bots_camo_sight const *sight)
{
	real across = MIN(sight->across / BOTS_CAMO_RUN_SPEED, 1.5f);
	real giveaway = 1.0f + bots_camo_giveaway(sight);

	return skill->camo_lose * (0.15f + across) * (1.0f - 0.5f * bots_camo_size(sight->distance, BOTS_CAMO_NEAR)) /
		(giveaway * giveaway);
}

/* whether the bot sees a camouflaged enemy at a look that many seconds
after its last: noticed by the chance its noticing rate gives over them, or,
tracked (seen at its last look), kept but for the chance its losing rate
gives. One of its random numbers */
static boolean bots_camo_seen(struct bots_bot *bot, struct bots_skill_definition const *skill,
	struct bots_camo_sight const *sight, boolean tracked, real seconds)
{
	real rate = tracked ? bots_camo_lose_rate(skill, sight) : bots_camo_notice_rate(skill, sight);
	boolean happens = bots_random_real(bot) < 1.0f - (real)exp(-rate * seconds);

	return tracked ? !happens : happens;
}

/* how much a camouflaged target blurs the bot's aim (1: not): its error
and wander up to three times as large and settling as much slower, the less
the more it gives itself away (half a shot's worth: not at all) */
static real bots_camo_blur(struct bots_camo_sight const *sight)
{
	real away = MIN(bots_camo_giveaway(sight) / (0.5f * BOTS_CAMO_FIRED_RATE), 1.0f);

	return 1.0f + 2.0f * sight->camouflage * (1.0f - away);
}

/* the camouflaged enemy (its unit) as the bot sees it from its eye, FALSE
for one not camouflaged (or in a vehicle, which is seen as it is) */
static boolean bots_camo_sight_get(struct bots_bot const *bot, struct bots_skill_definition const *skill,
	real_point3d const *eye, long unit_index, long now, boolean bot_hurt, struct bots_camo_sight *sight)
{
	struct unit_datum *unit = unit_get(unit_index);
	struct object_datum *object = object_get(unit_index);
	real_vector3d const *velocity = &object->object.translational_velocity;
	real_point3d const *point = &object->object.bounding_sphere_center;
	real dx = point->x - eye->x, dy = point->y - eye->y, dz = point->z - eye->z;
	real distance = (real)sqrt(dx * dx + dy * dy + dz * dz);
	real along = 0.0f, speed_squared, bearing;
	long weapon_index;

	if (unit->unit.active_camouflage <= 0.0f || object->object.parent_object_index != NONE)
		return FALSE;
	sight->camouflage = unit->unit.active_camouflage;
	sight->distance = distance;
	bearing = (real)fabs(bots_angle_difference((real)atan2(dy, dx), bot->yaw));
	sight->off_view = bearing / (0.5f * skill->field_of_view_degrees * BOTS_DEGREES);
	if (distance > 0.01f)
		along = (velocity->i * dx + velocity->j * dy + velocity->k * dz) / distance;
	speed_squared = velocity->i * velocity->i + velocity->j * velocity->j + velocity->k * velocity->k;
	sight->along = (real)fabs(along);
	sight->across = (real)sqrt(MAX(speed_squared - along * along, 0.0f));
	sight->fired = 0.0f;
	weapon_index = bots_current_weapon(unit);
	if (weapon_index != NONE)
	{
		long since = now - weapon_get(weapon_index)->weapon.game_time_last_fired;

		if (since >= 0 && since < TICKS_PER_SECOND / 2)
			sight->fired = 1.0f - (real)since / (TICKS_PER_SECOND / 2);
	}
	sight->hurt = MAX(object->object.current_shield_damage, MIN(object->object.current_body_damage * 4.0f, 1.0f));
	sight->melee = unit->unit.melee_attack_state != 0;
	sight->bot_hurt = bot_hurt;
	return TRUE;
}

/* (the camo tally) the enemy's state: giving itself away, else by its
speed */
static short bots_camo_state(struct bots_camo_sight const *sight)
{
	real speed = (real)sqrt(sight->across * sight->across + sight->along * sight->along);

	if (sight->fired > 0.0f || sight->melee || sight->hurt > 0.1f || sight->camouflage < 0.9f)
		return _bots_camo_giveaway;
	if (speed > BOTS_CAMO_RUN_SPEED * 0.7f)
		return _bots_camo_running;
	return speed > BOTS_CAMO_RUN_SPEED * 0.1f ? _bots_camo_walking : _bots_camo_still;
}

static short bots_camo_band(real distance)
{
	return distance < 5.0f ? 0 : distance < 10.0f ? 1 : distance < 20.0f ? 2 : 3;
}

/* ---------- perception */

/* whether the bot sees the point from its eyes (the AI's sight test) */
static boolean bots_line_of_sight(long unit_index, real_point3d const *eye, real_point3d const *point, long target_unit_index)
{
	struct collision_result collision;
	real_vector3d vector;
	long vehicle_index = unit_index != NONE ? object_get(unit_index)->object.parent_object_index : NONE;

	vector.i = point->x - eye->x;
	vector.j = point->y - eye->y;
	vector.k = point->z - eye->z;
	if (!collision_test_vector(_collision_test_for_line_of_sight_flags, eye, &vector, unit_index, &collision))
		return TRUE;
	/* (its own vehicle, which its sight passes over: on from there, past
	it) */
	if (collision.type == _collision_result_object && vehicle_index != NONE && collision.object_index == vehicle_index)
	{
		real_point3d start = collision.point;

		vector.i = point->x - start.x;
		vector.j = point->y - start.y;
		vector.k = point->z - start.z;
		if (!collision_test_vector(_collision_test_for_line_of_sight_flags, &start, &vector, vehicle_index, &collision))
			return TRUE;
	}
	/* (the target's vehicle: seen) */
	if (collision.type == _collision_result_object && target_unit_index != NONE &&
		(collision.object_index == target_unit_index ||
			collision.object_index == object_get(target_unit_index)->object.parent_object_index))
	{
		return TRUE;
	}
	return FALSE;
}

static boolean bots_is_enemy(struct player_datum *player, struct player_datum *other)
{
	if (player == other || other->unit_index == NONE)
		return FALSE;
	/* (Royale: another squad's player on the island, or its gulag
	opponent: bots_royale.h) */
	if (royale_active())
	{
		return player->unit_index != NONE && bots_royale_is_enemy(unit_get(player->unit_index)->unit.player_index,
			unit_get(other->unit_index)->unit.player_index);
	}
	if (game_engine_has_teams() && player->team_index == other->team_index)
		return FALSE;
	return TRUE;
}

/* the family of the weapon in the player's unit's hands (bots_weapon_kind),
NONE for none */
static short bots_holding(struct player_datum *player)
{
	long weapon_index;

	if (player->unit_index == NONE)
		return NONE;
	weapon_index = bots_current_weapon(unit_get(player->unit_index));
	return weapon_index != NONE ? bots_weapon_kind(weapon_get(weapon_index)->definition_index)->family : (short)NONE;
}

/* the enemy the bot sees best now, NONE for none: of the enemies in its
sight's reach and view, the one of the least score (nearest, most ahead, the
one it fights favoured) a line of sight reaches, the first in the players'
order of those of that score. The enemies are scored first and their lines
of sight cast from the least score up, until one reaches its enemy, which is
the answer (one in active camouflage only if the bot notices it, or keeps
it, at this look: bots_target_seen). A score that is not a number (none is: the players' positions
are), or more enemies than kept, take the players' order */
struct bots_target_candidate
{
	long player_index;
	long unit_index;
	real score;
	real_point3d point;
	/* in active camouflage, as the bot sees it, and tracked (the target it
	fights, seen at its last look) */
	boolean camo;
	boolean tracked;
	struct bots_camo_sight sight;
};

/* an enemy's score as a target (its point the bounding sphere's centre);
FALSE for one out of reach or view, or not an enemy */
static boolean bots_target_score(struct bots_bot *bot, struct player_datum *player, struct player_datum *other,
	long player_index, real_point3d const *eye, struct bots_skill_definition const *skill, boolean hurt,
	struct bots_target_candidate *candidate)
{
	struct object_datum *object;
	real distance, reach, bearing;
	real half_view = 0.5f * skill->field_of_view_degrees * BOTS_DEGREES;

	if (!bots_is_enemy(player, other))
		return FALSE;
	object = object_get(other->unit_index);
	if (TEST_FLAG(object->object.damage_flags, _object_dead_bit))
		return FALSE;
	candidate->point = object->object.bounding_sphere_center;
	distance = bots_distance3d(eye, &candidate->point);
	reach = skill->sight_distance;
	/* (the one it fights: a little further) */
	if (player_index == bot->target_player_index)
		reach *= 1.25f;
	if (distance > reach)
		return FALSE;
	bearing = (real)fabs(bots_angle_difference((real)atan2(candidate->point.y - eye->y, candidate->point.x - eye->x),
		bot->yaw));
	/* (out of view: unless close by, it shot the bot, or it is the one
	the bot fights) */
	if (bearing > half_view && distance > 3.0f && !hurt && player_index != bot->target_player_index)
		return FALSE;
	candidate->player_index = player_index;
	candidate->unit_index = other->unit_index;
	/* (active camouflage: seen by a chance, bots_target_seen) */
	candidate->camo = bots_camo_sight_get(bot, skill, eye, other->unit_index, game_time_get(), hurt, &candidate->sight);
	candidate->tracked = candidate->camo && player_index == bot->target_player_index &&
		game_time_get() - bot->target_seen_tick <= BOTS_CAMO_TRACK_TICKS;
	candidate->score = distance + bearing * 4.0f - (player_index == bot->target_player_index ? 6.0f : 0.0f);
	/* (its team's: the enemy a teammate hurts, a teammate's killer) */
	if (bot != &bots_globals.player_bot)
	{
		candidate->score -= bots_tactics_target_bonus(bot->index, player_index);
		/* (its game's: the carrier of its flag, of a ball; one in a hill) */
		candidate->score -= bots_objectives_target_bonus(bot->player_index, player_index);
		/* (its host's: the player it was told to attack) */
		candidate->score -= bots_command_target_bonus(bot->index, player_index);
	}
	/* (debug.bot_player's rocket launcher: the enemy with the most others
	about them, a group for one rocket) */
	if (bot->smooth && bots_holding(player) == _bots_family_explosive)
	{
		struct data_iterator others;
		struct player_datum *near;

		data_iterator_new(&others, player_data);
		while ((near = (struct player_datum *)data_iterator_next(&others)) != NULL)
		{
			if (near != other && bots_is_enemy(player, near) &&
				!TEST_FLAG(object_get(near->unit_index)->object.damage_flags, _object_dead_bit) &&
				bots_distance3d(&object_get(near->unit_index)->object.position, &candidate->point) < 4.0f)
			{
				candidate->score -= 8.0f;
			}
		}
	}
	return TRUE;
}

/* whether the bot sees a candidate at this look, that many seconds after
its last: a line of sight reaches it, and one in active camouflage it
notices, or keeps (bots_camo_seen); the camo tally kept when tally */
static boolean bots_target_seen(struct bots_bot *bot, struct player_datum *player, real_point3d const *eye,
	struct bots_skill_definition const *skill, struct bots_target_candidate const *candidate, real seconds,
	boolean tally)
{
	short state, band;
	boolean seen;

	if (!bots_line_of_sight(player->unit_index, eye, &candidate->point, candidate->unit_index))
		return FALSE;
	if (!candidate->camo)
		return TRUE;
	seen = bots_camo_seen(bot, skill, &candidate->sight, candidate->tracked, seconds);
	if (tally)
	{
		state = bots_camo_state(&candidate->sight);
		band = bots_camo_band(candidate->sight.distance);
		if (candidate->tracked)
		{
			bots_globals.camo_tracks[state]++;
			bots_globals.camo_losses[state] += !seen;
		}
		else
		{
			bots_globals.camo_looks[state][band]++;
			bots_globals.camo_notices[state][band] += seen;
		}
	}
	return seen;
}

static long bots_find_target(struct bots_bot *bot, struct player_datum *player, real_point3d const *eye, real seconds)
{
	struct bots_skill_definition const *skill = &bots_skills[bots_globals.skill];
	struct data_iterator iterator;
	struct player_datum *other;
	boolean hurt = game_time_get() - bot->hurt_tick < TICKS_PER_SECOND * 2;
	struct bots_target_candidate candidates[BOTS_MAXIMUM + MAXIMUM_LOCAL_PLAYERS];
	long candidate_count = 0, index;
	boolean ordered = TRUE;

	data_iterator_new(&iterator, player_data);
	while ((other = (struct player_datum *)data_iterator_next(&iterator)) != NULL && ordered)
	{
		if (candidate_count >= (long)NUMBEROF(candidates))
			ordered = FALSE;
		else if (bots_target_score(bot, player, other, iterator.datum_index, eye, skill, hurt, &candidates[candidate_count]))
		{
			real score = candidates[candidate_count].score;

			if (score != score)
				ordered = FALSE;
			else if (score < REAL_MAX)
				candidate_count++;
		}
	}
	if (!ordered)
	{
		/* (the players' order, each scoring less than the best so far) */
		struct bots_target_candidate candidate;
		long best_index = NONE;
		real best_score = REAL_MAX;

		data_iterator_new(&iterator, player_data);
		while ((other = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		{
			if (!bots_target_score(bot, player, other, iterator.datum_index, eye, skill, hurt, &candidate) ||
				candidate.score >= best_score ||
				!bots_target_seen(bot, player, eye, skill, &candidate, seconds, TRUE))
			{
				continue;
			}
			best_score = candidate.score;
			best_index = candidate.player_index;
		}
		return best_index;
	}
	while (candidate_count > 0)
	{
		long least = 0;

		/* (the least score, the first of it in the players' order) */
		for (index = 1; index < candidate_count; index++)
		{
			if (candidates[index].score < candidates[least].score)
				least = index;
		}
		/* (a look every look_interval ticks) */
		if (bots_target_seen(bot, player, eye, skill, &candidates[least], seconds, TRUE))
			return candidates[least].player_index;
		/* (out, the others kept in their order) */
		candidate_count--;
		for (index = least; index < candidate_count; index++)
			candidates[index] = candidates[index + 1];
	}
	return NONE;
}

/* ---------- the scripted player's aim (debug.test_input's "hunt")

For footage of the campaign: the first local player's view turns toward the
nearest enemy unit (a biped or vehicle of a team the player's is at war
with, alive) within 40 world units and 50 degrees of where it looks, whom a
line of sight reaches, at most 300 degrees a second; TRUE (fire) once it is
within 3 degrees. It moves the player too (forward and strafe, -1 to 1):
closing on a target far off with a weave, strafing one at middle range,
backing from one close, and on ahead with none; a move in the script
overrides it. Nothing is random, so a script plays the same again. */
/* (from a facing given, the campaign bot's own too, debug.campaign_bot: the
facing turned toward the target in angles, and the target's middle;
*found FALSE, angles as facing, for none. Crewed, the campaign bot's: a
vehicle is an enemy only with an enemy in it) */
static boolean bots_hunt_from(long player_index, real_euler_angles2d const *facing, real_euler_angles2d *angles,
	float *forward, float *strafe, boolean *found, real_point3d *target, boolean crewed)
{
	struct player_datum *player;
	struct object_iterator iterator;
	struct unit_datum *other;
	real_point3d eye, best_point;
	real best_score = REAL_MAX;
	short team;

	*forward = 0.6f;
	*strafe = 0.0f;
	*found = FALSE;
	*angles = *facing;
	if (player_index == NONE)
		return FALSE;
	player = player_get(player_index);
	if (player->unit_index == NONE)
		return FALSE;
	team = object_get(player->unit_index)->object.owner_team_index;
	unit_get_head_position(player->unit_index, &eye);
	object_iterator_new(&iterator, _object_mask_biped|_object_mask_vehicle, 0);
	while ((other = (struct unit_datum *)object_iterator_next(&iterator)) != NULL)
	{
		real_point3d point = other->object.bounding_sphere_center;
		real distance = bots_distance3d(&eye, &point);
		real bearing;

		if (iterator.index == player->unit_index || TEST_FLAG(other->object.damage_flags, _object_dead_bit) ||
			!game_team_is_enemy(team, other->object.owner_team_index) || distance > 40.0f)
		{
			continue;
		}
		/* (crewed: a vehicle only with an enemy in it, not a landed
		Pelican, whose team is no one's) */
		if (crewed && TEST_FLAG(_object_mask_vehicle, other->object.type))
		{
			long child;
			boolean manned = FALSE;

			for (child = other->object.first_child_object_index; child != NONE;
				child = object_get(child)->object.next_object_index)
			{
				struct object_datum *rider = object_get(child);

				if (TEST_FLAG(_object_mask_unit, rider->object.type) &&
					!TEST_FLAG(rider->object.damage_flags, _object_dead_bit) &&
					game_team_is_enemy(team, rider->object.owner_team_index))
				{
					manned = TRUE;
				}
			}
			if (!manned)
				continue;
		}
		bearing = (real)fabs(bots_angle_difference((real)atan2(point.y - eye.y, point.x - eye.x), facing->yaw));
		if (bearing > 50.0f * BOTS_DEGREES || distance + bearing * 8.0f >= best_score ||
			!bots_line_of_sight(player->unit_index, &eye, &point, iterator.index))
		{
			continue;
		}
		best_score = distance + bearing * 8.0f;
		best_point = point;
	}
	if (best_score < REAL_MAX)
	{
		real yaw = (real)atan2(best_point.y - eye.y, best_point.x - eye.x);
		real pitch = (real)atan2(best_point.z - eye.z, bots_distance2d(&eye, &best_point));
		real turn = 300.0f * BOTS_DEGREES / TICKS_PER_SECOND;
		real dyaw = bots_angle_difference(yaw, facing->yaw), dpitch = pitch - facing->pitch;

		real distance = bots_distance3d(&eye, &best_point);
		/* (a strafe's side, changing every second and a half) */
		real side = (game_time_get() / (TICKS_PER_SECOND * 3 / 2)) % 2 ? 1.0f : -1.0f;

		*forward = distance > 14.0f ? 1.0f : distance < 6.0f ? -0.4f : 0.2f;
		*strafe = distance > 14.0f ? side * 0.35f : side;
		angles->yaw = facing->yaw + PIN(dyaw, -turn, turn);
		angles->pitch = facing->pitch + PIN(dpitch, -turn, turn);
		*found = TRUE;
		*target = best_point;
		return (real)fabs(dyaw) < 3.0f * BOTS_DEGREES && (real)fabs(dpitch) < 3.0f * BOTS_DEGREES;
	}
	return FALSE;
}

boolean bots_hunt(float *forward, float *strafe)
{
	real_euler_angles2d angles;
	real_point3d target;
	boolean found;
	boolean fire = bots_hunt_from(local_player_get_player_index(0), player_control_get_facing_angles(0), &angles,
		forward, strafe, &found, &target, FALSE);

	if (found)
	{
		real_vector3d direction;

		vector3d_from_euler_angles2d(&direction, &angles);
		bots_player_set_facing(&direction);
	}
	return fire;
}

/* ---------- moving */

/* the power item the bot went for (bots_choose_power's claim) left to its
teammates */
static void bots_release_power_claim(struct bots_bot *bot)
{
	bot->power_item_index = NONE;
	bot->power_claim_until_tick = 0;
}

static void bots_set_goal(struct bots_bot *bot, short kind, real_point3d const *point, long surface_index)
{
	/* (the same goal, near enough: the path stands) */
	if (bot->goal_kind == kind && bot->goal_surface_index == surface_index &&
		bots_distance3d(&bot->goal_point, point) < 1.5f)
	{
		return;
	}
	/* (a goal other than the power item it went for: the item left to its
	teammates) */
	if (kind != _bots_goal_item && kind != _bots_goal_power)
		bots_release_power_claim(bot);
	bot->goal_kind = kind;
	bot->goal_point = *point;
	bot->goal_surface_index = surface_index;
	bot->goal_tick = game_time_get();
	bot->path.valid = FALSE;
	bot->path_failures = 0;
	bot->climb_until_tick = 0;
	bot->via_teleporter = NONE;
}

/* alive teammates (excluding ignore_a and ignore_b) within radius of point */
static long bots_teammates_near(long ignore_a, long ignore_b, short team, real_point3d const *point, real radius)
{
	struct data_iterator iterator;
	struct player_datum *other;
	long count = 0;

	if (!game_engine_has_teams())
		return 0;
	data_iterator_new(&iterator, player_data);
	while ((other = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		struct object_datum *object;

		if (iterator.datum_index == ignore_a || iterator.datum_index == ignore_b ||
			other->unit_index == NONE || other->team_index != team)
		{
			continue;
		}
		object = object_get(other->unit_index);
		if (!TEST_FLAG(object->object.damage_flags, _object_dead_bit) &&
			bots_distance2d(&object->object.position, point) < radius)
		{
			count++;
		}
	}
	return count;
}

/* deterministic per-bot tactical role preference for a roaming point (higher
is better): role 0 prefers left flank, role 1 right flank, role 2 high-ground
and power control, role 3 mid-map anchor */
static real bots_role_roam_bias(long bot_index, real_point3d const *point)
{
	real sx = bots_globals.roam_high.x - bots_globals.roam_low.x;
	real sy = bots_globals.roam_high.y - bots_globals.roam_low.y;
	real sz = bots_globals.roam_high.z - bots_globals.roam_low.z;
	real cx, cy, cz, nx, ny, nz;
	long role;

	if (sx * sx + sy * sy < 25.0f * 25.0f)
		return 0.0f;
	cx = 0.5f * (bots_globals.roam_low.x + bots_globals.roam_high.x);
	cy = 0.5f * (bots_globals.roam_low.y + bots_globals.roam_high.y);
	cz = 0.5f * (bots_globals.roam_low.z + bots_globals.roam_high.z);
	nx = (point->x - cx) / MAX(sx * 0.5f, 1.0f);
	ny = (point->y - cy) / MAX(sy * 0.5f, 1.0f);
	nz = (point->z - cz) / MAX(sz * 0.5f, 1.0f);
	role = bot_index >= 0 ? (bot_index % 4) : 3;
	switch (role)
	{
	case 0:
		/* Slayer / Flanker Left */
		return -(nx + ny) * 12.0f;
	case 1:
		/* Slayer / Flanker Right */
		return (nx + ny) * 12.0f;
	case 2:
		/* Power-Weapon / High-Ground Controller */
		return nz * 14.0f - (real)(fabs(nx) + fabs(ny)) * 4.0f;
	default:
		/* Mid / Area Anchor */
		return -(real)(fabs(nx) + fabs(ny)) * 8.0f;
	}
}

/* the next place to roam to: rarely near an uncrowded teammate (~10%);
sometimes directly towards a known enemy (~25%) or onto a lateral
flank/intercept angle (~25%) to avoid 15-bot deathballs; otherwise across
weighted map-control spots biased by each bot's deterministic role and
crowd-repulsion. In Duel, the ground under its opponent, whom it is told
of; else always straight towards it */
static void bots_pick_roam_goal(struct bots_bot *bot, real_point3d const *position)
{
	struct player_datum *player = player_get(bot->player_index);
	short team = player->team_index;
	long tries;
	real hunt_roll;

	/* (Royale: the loot ahead of the beam, bots_royale.h) */
	if (royale_active())
	{
		real_point3d point, ground;
		long surface_index;

		if (bots_royale_roam(bot->index, position, &point) &&
			(surface_index = bots_royale_ground(&point, &ground)) != NONE)
		{
			bot->hunting = FALSE;
			bot->roam_index = NONE;
			bots_set_goal(bot, _bots_goal_roam, &ground, surface_index);
			return;
		}
	}
	/* (Duel: the ground under its opponent, whom bots_duel_tell makes known;
	not when it is there already, nor the spot it has just given up. A goal
	given up is known by its point, so once the opponent has moved on, ground
	on the same ledge may be given again) */
	if (duel_active() && bot != &bots_globals.player_bot)
	{
		struct bots_known_enemy known[BOTS_KNOWLEDGE_MAXIMUM_KNOWN];
		short count = bots_knowledge_known(bot->index, known, BOTS_KNOWLEDGE_MAXIMUM_KNOWN), index, latest = NONE;
		real_point3d ground;
		long surface_index;

		for (index = 0; index < count; index++)
		{
			if (latest == NONE || known[index].tick > known[latest].tick)
				latest = index;
		}
		if (latest != NONE && (surface_index = bots_surface_below(&known[latest].position, &ground)) != NONE &&
			bots_distance2d(&ground, position) >= 1.5f &&
			!(bot->goal_kind == _bots_goal_none && bot->goal_surface_index == surface_index &&
				bots_distance3d(&bot->goal_point, &ground) < 1.5f))
		{
			bot->hunting = TRUE;
			bot->roam_index = NONE;
			bots_set_goal(bot, _bots_goal_roam, &ground, surface_index);
			return;
		}
	}
	if (bots_globals.roam_point_count <= 0)
		return;
	bot->hunting = FALSE;
	/* (occasionally regroup onto a teammate, ~10%, ONLY if fewer than 2
	other teammates are already near them) */
	if (game_engine_has_teams() && bots_random_real(bot) < 0.10f)
	{
		struct data_iterator iterator;
		struct player_datum *other;
		struct object_datum *mate = NULL;
		long mate_player_index = NONE;
		real mate_score = REAL_MAX;

		data_iterator_new(&iterator, player_data);
		while ((other = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
		{
			struct object_datum *object;
			real score;

			if (other == player || other->unit_index == NONE || other->team_index != team)
				continue;
			object = object_get(other->unit_index);
			if (bots_teammates_near(bot->player_index, iterator.datum_index, team,
					&object->object.position, BOTS_CROWD_RADIUS) >= BOTS_CROWD_LIMIT)
			{
				continue;
			}
			score = bots_distance2d(&object->object.position, position) *
				(bots_player_is_bot(iterator.datum_index) ? 1.0f : 0.5f);
			if (score < mate_score)
			{
				mate_score = score;
				mate = object;
				mate_player_index = iterator.datum_index;
			}
		}
		if (mate)
		{
			long index, nearest = NONE;
			real nearest_distance = REAL_MAX;

			for (index = 0; index < bots_globals.roam_point_count; index++)
			{
				real distance = bots_distance2d(&bots_globals.roam_points[index], &mate->object.position) +
					bots_random_real(bot) * 4.0f;

				if (distance < nearest_distance && bots_distance2d(&bots_globals.roam_points[index], position) > 4.0f &&
					bots_teammates_near(bot->player_index, mate_player_index, team,
						&bots_globals.roam_points[index], BOTS_CROWD_RADIUS) < BOTS_CROWD_LIMIT)
				{
					nearest_distance = distance;
					nearest = index;
				}
			}
			if (nearest != NONE)
			{
				bots_globals.regroups++;
				bot->roam_index = (short)nearest;
				bots_set_goal(bot, _bots_goal_roam, &bots_globals.roam_points[nearest], bots_globals.roam_surfaces[nearest]);
				return;
			}
		}
	}
	/* (about 25% direct push to latest sighting, 25% lateral flank/intercept
	angle onto a distributed known enemy, rest map control / lane patrol;
	in Duel always the direct push, with no draw) */
	hunt_roll = duel_active() ? 0.0f : bots_random_real(bot);
	if (hunt_roll < 0.50f && bot != &bots_globals.player_bot)
	{
		struct bots_known_enemy known[BOTS_KNOWLEDGE_MAXIMUM_KNOWN];
		short count = bots_knowledge_known(bot->index, known, BOTS_KNOWLEDGE_MAXIMUM_KNOWN), index, chosen = NONE;
		boolean flank = hunt_roll >= 0.25f;

		for (index = 0; index < count; index++)
		{
			if (chosen == NONE || known[index].tick > known[chosen].tick)
				chosen = index;
		}
		if (chosen != NONE)
		{
			real_point3d aim_spot;
			long nearest = NONE;
			real nearest_distance = REAL_MAX;
			long point;

			if (flank && count > 1)
				chosen = (short)((chosen + bot->index) % count);
			aim_spot = known[chosen].position;
			if (flank)
			{
				real dx = aim_spot.x - position->x;
				real dy = aim_spot.y - position->y;
				real base_angle = dx * dx + dy * dy > 1.0f ? (real)atan2(dy, dx) : (real)bot->index * 2.39996323f;
				real sign = (bot->index % 4) == 0 ? -1.0f : (bot->index % 4) == 1 ? 1.0f :
					((bot->index & 1) ? 1.0f : -1.0f);
				real offset = 20.0f + (real)((bot->index * 7) % 16);
				real flank_angle = base_angle + sign * (BOTS_PI * 0.45f);

				aim_spot.x += (real)cos(flank_angle) * offset;
				aim_spot.y += (real)sin(flank_angle) * offset;
			}
			for (point = 0; point < bots_globals.roam_point_count; point++)
			{
				real distance = bots_distance2d(&bots_globals.roam_points[point], &aim_spot) +
					bots_random_real(bot) * 6.0f;

				if (distance < nearest_distance && bots_distance2d(&bots_globals.roam_points[point], position) > 4.0f &&
					bots_teammates_near(bot->player_index, NONE, team,
						&bots_globals.roam_points[point], BOTS_CROWD_RADIUS) < BOTS_CROWD_LIMIT)
				{
					nearest_distance = distance;
					nearest = point;
				}
			}
			if (nearest != NONE)
			{
				bot->roam_index = (short)nearest;
				bot->hunting = TRUE;
				bots_set_goal(bot, _bots_goal_roam, &bots_globals.roam_points[nearest], bots_globals.roam_surfaces[nearest]);
				return;
			}
		}
	}
	/* (map-control weighted profile spots, sampling several candidates to
	respect both crowd-repulsion and per-bot lane/high-ground role) */
	if (bots_globals.roam_weight_total > 0.0f && bots_random_real(bot) < 0.70f)
	{
		long best_index = NONE;
		real best_score = -REAL_MAX;

		for (tries = 0; tries < 8; tries++)
		{
			real choice = bots_random_real(bot) * bots_globals.roam_weight_total;
			long index;
			long crowd;
			real score;

			for (index = 0; index < bots_globals.roam_point_count - 1; index++)
			{
				choice -= bots_globals.roam_weights[index];
				if (choice < 0.0f)
					break;
			}
			if (bots_globals.roam_weights[index] <= 0.0f ||
				bots_distance2d(&bots_globals.roam_points[index], position) < 6.0f)
			{
				continue;
			}
			crowd = bots_teammates_near(bot->player_index, NONE, team,
				&bots_globals.roam_points[index], BOTS_CROWD_RADIUS);
			score = bots_role_roam_bias(bot->index, &bots_globals.roam_points[index]) -
				(crowd >= BOTS_CROWD_LIMIT ? 40.0f * (real)crowd : 0.0f);
			if (score > best_score)
			{
				best_score = score;
				best_index = index;
			}
		}
		if (best_index != NONE)
		{
			bot->roam_index = (short)best_index;
			bots_set_goal(bot, _bots_goal_roam, &bots_globals.roam_points[best_index], bots_globals.roam_surfaces[best_index]);
			return;
		}
	}
	{
		long best_index = NONE;
		real best_score = -REAL_MAX;

		for (tries = 0; tries < 8; tries++)
		{
			short index = (short)(bots_random(bot) % (unsigned long)bots_globals.roam_point_count);
			long crowd;
			real score;

			/* (not where it is) */
			if (bots_distance2d(&bots_globals.roam_points[index], position) < 6.0f && tries < 7)
				continue;
			crowd = bots_teammates_near(bot->player_index, NONE, team,
				&bots_globals.roam_points[index], BOTS_CROWD_RADIUS);
			score = bots_role_roam_bias(bot->index, &bots_globals.roam_points[index]) -
				(crowd >= BOTS_CROWD_LIMIT ? 40.0f * (real)crowd : 0.0f);
			if (score > best_score)
			{
				best_score = score;
				best_index = index;
			}
		}
		if (best_index != NONE)
		{
			bot->roam_index = (short)best_index;
			bots_set_goal(bot, _bots_goal_roam, &bots_globals.roam_points[best_index], bots_globals.roam_surfaces[best_index]);
			return;
		}
	}
}

/* where the bot goes: the enemy last seen, a better weapon near, or about
the map */
/* debug.bot_player_vehicle: the nearest vehicle of that kind (part of its
tag's name) not destroyed and no one's (no unit in it), NONE for none */
static long bots_find_vehicle(real_point3d const *position)
{
	char const *wanted = config_string("debug.bot_player_vehicle");
	struct object_iterator iterator;
	struct object_datum *vehicle;
	long best_index = NONE;
	real best_distance = REAL_MAX;

	if (!*wanted)
		return NONE;
	object_iterator_new(&iterator, _object_mask_vehicle, 0);
	while ((vehicle = (struct object_datum *)object_iterator_next(&iterator)) != NULL)
	{
		char const *name = tag_get_name(vehicle->definition_index);
		real distance = bots_distance3d(&vehicle->object.position, position);
		long child;
		boolean taken = FALSE;

		if (!name || !strstr(name, wanted) || TEST_FLAG(vehicle->object.damage_flags, _object_dead_bit) ||
			distance >= best_distance)
		{
			continue;
		}
		for (child = vehicle->object.first_child_object_index; child != NONE; child = object_get(child)->object.next_object_index)
		{
			if (TEST_FLAG(_object_mask_unit, object_get(child)->object.type))
				taken = TRUE;
		}
		if (taken)
			continue;
		best_distance = distance;
		best_index = iterator.index;
	}
	return best_index;
}

/* the vehicles' kinds the bots use: the Warthog, the Ghost, the Scorpion,
the Banshee */
static boolean bots_vehicle_kind_used(short kind)
{
	return kind == _bots_vehicle_jeep || kind == _bots_vehicle_scout || kind == _bots_vehicle_tank ||
		kind == _bots_vehicle_flyer;
}

/* another bot is on its way to that seat of the vehicle (any of its seats
for NONE), or to put it back on its wheels */
static boolean bots_vehicle_claimed(struct bots_bot const *bot, long vehicle_index, short seat_index)
{
	long index;

	for (index = 0; index < BOTS_MAXIMUM; index++)
	{
		struct bots_bot const *other = &bots_globals.bots[index];

		if (other != bot && other->player_index != NONE && other->unit_index != NONE &&
			other->goal_kind == _bots_goal_vehicle && other->vehicle_index == vehicle_index &&
			(seat_index == NONE || other->vehicle_seat == seat_index || other->vehicle_part == _bots_seat_none))
		{
			return TRUE;
		}
	}
	return FALSE;
}

/* whether an enemy player occupies any seat of the vehicle */
static boolean bots_vehicle_has_enemy(struct player_datum *player, long vehicle_index)
{
	struct object_datum *vehicle = object_get(vehicle_index);
	long child;

	for (child = vehicle->object.first_child_object_index; child != NONE;
		child = object_get(child)->object.next_object_index)
	{
		struct object_datum *rider = object_get(child);

		if (TEST_FLAG(_object_mask_unit, rider->object.type))
		{
			long rider_player_index = unit_get(child)->unit.player_index;
			struct player_datum *other = rider_player_index != NONE ? player_try_and_get(rider_player_index) : NULL;

			if (other && bots_is_enemy(player, other))
				return TRUE;
		}
	}
	return FALSE;
}

/* whether a teammate occupies any seat of the vehicle (e.g. a Warthog gunner
waiting for a driver) */
static boolean bots_vehicle_has_teammate_rider(struct player_datum *player, long vehicle_index)
{
	struct object_datum *vehicle = object_get(vehicle_index);
	long child;

	if (!game_engine_has_teams())
		return FALSE;
	for (child = vehicle->object.first_child_object_index; child != NONE;
		child = object_get(child)->object.next_object_index)
	{
		struct object_datum *rider = object_get(child);

		if (TEST_FLAG(_object_mask_unit, rider->object.type))
		{
			long rider_player_index = unit_get(child)->unit.player_index;
			struct player_datum *other = rider_player_index != NONE ? player_try_and_get(rider_player_index) : NULL;

			if (other && other != player && other->team_index == player->team_index)
				return TRUE;
		}
	}
	return FALSE;
}

/* a teammate bot is on its way to that seat of the vehicle (or any seat for
NONE) */
static boolean bots_vehicle_claimed_by_team(struct bots_bot const *bot, short team, long vehicle_index, short seat_index)
{
	long index;

	if (!game_engine_has_teams())
		return FALSE;
	for (index = 0; index < BOTS_MAXIMUM; index++)
	{
		struct bots_bot const *other = &bots_globals.bots[index];
		struct player_datum *other_player;

		if (other == bot || other->player_index == NONE || other->unit_index == NONE ||
			other->goal_kind != _bots_goal_vehicle || other->vehicle_index != vehicle_index ||
			(seat_index != NONE && other->vehicle_seat != seat_index && other->vehicle_part != _bots_seat_none))
		{
			continue;
		}
		other_player = player_try_and_get(other->player_index);
		if (other_player && other_player->team_index == team)
			return TRUE;
	}
	return FALSE;
}

/* a vehicle to get into (bots.vehicles): a teammate's Warthog with a seat free
near (the gun first, as people take it), else one no one drives within reach
(even during active skirmishes within 25 wu), else one overturned close by to
put back on its wheels; the nearest of each, a teammate's ride before a drive
of its own twice as far. Not one another bot is on its way to that seat of, nor
one an enemy is in. TRUE for one: its seat's entrance the bot's goal */
static boolean bots_choose_vehicle(struct bots_bot *bot, long player_index, real_point3d const *position,
	boolean skirmish)
{
	struct player_datum *player = player_get(player_index);
	long unit_index = player->unit_index;
	long now = game_time_get();
	real drive_reach = skirmish ? 25.0f : BOTS_VEHICLE_DRIVE_REACH;
	struct object_iterator iterator;
	struct object_datum *vehicle;
	long best_index = NONE;
	short best_seat = NONE, best_part = _bots_seat_none;
	real best_score = REAL_MAX;
	real_point3d best_entrance;

	if (now < bot->vehicle_rest_until_tick)
		return FALSE;
	object_iterator_new(&iterator, _object_mask_vehicle, 0);
	while ((vehicle = (struct object_datum *)object_iterator_next(&iterator)) != NULL)
	{
		long vehicle_index = iterator.index;
		short kind = bots_vehicle_kind(vehicle_index);
		real distance;
		long driver;
		real_point3d entrance;
		short seat = NONE, part = _bots_seat_none;
		real score;

		/* (the kinds its host lets it take: bots_command.h) */
		if (!bot->smooth && !bots_command_vehicle_allowed(bot->index, kind))
			continue;
		distance = bots_distance3d(&vehicle->object.position, position);
		driver = unit_get(vehicle_index)->unit.driver_object_index;
		if (!bots_vehicle_kind_used(kind) || TEST_FLAG(vehicle->object.damage_flags, _object_dead_bit) ||
			distance > drive_reach || bots_vehicle_has_enemy(player, vehicle_index) ||
			(vehicle_index == bot->vehicle_shunned_index && now < bot->vehicle_shunned_until_tick))
		{
			continue;
		}
		if (!bots_vehicle_upright(vehicle_index))
		{
			/* (overturned: back on its wheels, if it would drive it) */
			if (driver != NONE || !bot->vehicle_wanted || distance > 12.0f ||
				bots_vehicle_claimed(bot, vehicle_index, NONE))
			{
				continue;
			}
			entrance = vehicle->object.position;
			score = distance * 1.5f;
		}
		else if (driver != NONE)
		{
			struct unit_datum *driver_unit = unit_get(driver);
			struct player_datum *mate = driver_unit->unit.player_index != NONE ?
				player_try_and_get(driver_unit->unit.player_index) : NULL;
			short parts[2] = { _bots_seat_gunner, _bots_seat_passenger };
			short which;

			/* (a teammate's Warthog: the gun, else beside the driver) */
			if (kind != _bots_vehicle_jeep || !mate || !game_engine_has_teams() ||
				mate->team_index != player->team_index || distance > BOTS_VEHICLE_RIDE_REACH)
			{
				continue;
			}
			for (which = 0; which < 2 && seat == NONE; which++)
			{
				seat = bots_vehicle_free_seat(unit_index, vehicle_index, parts[which], &entrance);
				part = parts[which];
				if (seat != NONE && bots_vehicle_claimed(bot, vehicle_index, seat))
					seat = NONE;
			}
			if (seat == NONE)
				continue;
			score = distance * 0.5f;
		}
		else
		{
			boolean want_drive = bot->vehicle_wanted || bots_vehicle_has_teammate_rider(player, vehicle_index);

			/* (no one drives it: the driver's seat, if it would drive one or a
			teammate gunner is waiting; else the gun of a Warthog a teammate is
			on the way to drive) */
			seat = bots_vehicle_free_seat(unit_index, vehicle_index, _bots_seat_driver, &entrance);
			part = _bots_seat_driver;
			if (seat == NONE || bots_vehicle_claimed(bot, vehicle_index, seat) || !want_drive)
			{
				seat = NONE;
				if (kind == _bots_vehicle_jeep && game_engine_has_teams() && distance < BOTS_VEHICLE_RIDE_REACH &&
					bots_vehicle_claimed_by_team(bot, player->team_index, vehicle_index, NONE))
				{
					seat = bots_vehicle_free_seat(unit_index, vehicle_index, _bots_seat_gunner, &entrance);
					part = _bots_seat_gunner;
					if (seat != NONE && bots_vehicle_claimed(bot, vehicle_index, seat))
						seat = NONE;
				}
			}
			if (seat == NONE)
				continue;
			score = part == _bots_seat_driver ? distance : distance * 0.5f;
		}
		if (score < best_score)
		{
			best_score = score;
			best_index = vehicle_index;
			best_seat = seat;
			best_part = part;
			best_entrance = entrance;
		}
	}
	if (best_index != NONE)
	{
		real_point3d ground;
		long surface_index = bots_surface_below(&best_entrance, &ground);

		if (surface_index != NONE)
		{
			bots_set_goal(bot, _bots_goal_vehicle, &ground, surface_index);
			bot->vehicle_index = best_index;
			bot->vehicle_seat = best_seat;
			bot->vehicle_part = best_part;
			bot->vehicle_board_until_tick = now + TICKS_PER_SECOND * 15;
			return TRUE;
		}
	}
	return FALSE;
}

/* whether the unit holds a weapon whose tag's name has that in it */
static boolean bots_unit_holds_named(struct unit_datum *unit, char const *part)
{
	short slot;

	for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
	{
		long held = unit->unit.weapon_object_indices[slot];
		char const *name = held != NONE ? tag_get_name(weapon_get(held)->definition_index) : NULL;

		if (name && *part && strstr(name, part))
			return TRUE;
	}
	return FALSE;
}

/* the item at a spawn of the map as the bot's goal (the last bit straight
onto it, the action button for a weapon); FALSE for none under it */
static boolean bots_set_item_goal(struct bots_bot *bot, long object_index)
{
	real_point3d ground;
	long surface_index = bots_surface_below(&object_get(object_index)->object.position, &ground);

	if (surface_index == NONE)
		return FALSE;
	bots_set_goal(bot, _bots_goal_item, &ground, surface_index);
	bot->item_index = object_index;
	return TRUE;
}

/* an item's spawn as the bot's goal: the item, if it lies there (the bot
going there believes it does, and will see it), else the spawn */
static boolean bots_set_spawn_goal(struct bots_bot *bot, long item_index, short kind)
{
	struct bots_item item;
	long object_index;
	real_point3d ground;
	long surface_index;

	if (!bots_knowledge_item(item_index, &item, &object_index))
		return FALSE;
	if (object_index != NONE && kind == _bots_goal_item)
		return bots_set_item_goal(bot, object_index);
	surface_index = bots_surface_below(&item.position, &ground);
	if (surface_index == NONE)
		return FALSE;
	bots_set_goal(bot, kind, &ground, surface_index);
	return TRUE;
}

/* hurt: the nearest health pack within reach the bot believes lies at its
spawn (bots_knowledge_item_believed), as its goal; FALSE for none */
static boolean bots_choose_health(struct bots_bot *bot, real_point3d const *position, real maximum_distance)
{
	short count = bots_knowledge_item_count(), index, best = NONE;
	real best_distance = maximum_distance;

	for (index = 0; index < count; index++)
	{
		struct bots_item item;
		long object_index;
		real distance;

		if (!bots_knowledge_item(index, &item, &object_index) || item.kind != _bots_item_health ||
			!bots_knowledge_item_believed(bot->index, index, NULL) ||
			(object_index != NONE && bots_item_unreachable(bot, object_index)))
		{
			continue;
		}
		distance = bots_distance3d(&item.position, position);
		if (distance < best_distance)
		{
			best_distance = distance;
			best = index;
		}
	}
	if (best == NONE || !bots_set_spawn_goal(bot, best, _bots_goal_item))
		return FALSE;
	/* (gone from it as it comes: _bots_goal_power waits on there no
	longer than a health pack is worth) */
	bot->power_item_index = NONE;
	bots_globals.health_fetches++;
	return TRUE;
}

/* whether enough teammates of the bot (up to BOTS_POWER_MAX_TEAM_CLAIMANTS,
2 per team) already go for the power item now */
static boolean bots_power_claimed(struct bots_bot *bot, long item_index, long now)
{
	struct player_datum *player = player_try_and_get(bot->player_index);
	long index, count = 0;

	if (!player)
		return FALSE;
	for (index = 0; index < BOTS_MAXIMUM; index++)
	{
		struct bots_bot const *other = &bots_globals.bots[index];
		struct player_datum *other_player;

		if (other == bot || other->player_index == NONE || other->unit_index == NONE ||
			other->power_item_index != item_index || now >= other->power_claim_until_tick ||
			(other->goal_kind != _bots_goal_item && other->goal_kind != _bots_goal_power))
		{
			continue;
		}
		other_player = player_try_and_get(other->player_index);
		if (other_player && other_player->unit_index != NONE &&
			(!game_engine_has_teams() || other_player->team_index == player->team_index))
		{
			count++;
			if (count >= BOTS_POWER_MAX_TEAM_CLAIMANTS)
				return TRUE;
		}
	}
	return FALSE;
}

/* a power weapon or powerup (bots_knowledge_item's power) the bot goes for:
within 140 units (cross-map on Blood Gulch), one it believes lies there (it saw
it there, or the spawn has turned since it saw it gone:
bots_knowledge_item_believed), or coming back by the time the bot is there (at
the spawn's next turn, which a player times too), one it does not hold already,
with up to two bots per team contesting high-value powerups/weapons. Its goal
the item's spawn (the item once it sees it there), to take it or wait there;
FALSE for none */
static boolean bots_choose_power(struct bots_bot *bot, struct unit_datum *unit, real_point3d const *position,
	boolean fighting, long now)
{
	short count = bots_knowledge_item_count(), index;
	long best_index = NONE, best_ticks = 0;
	boolean best_there = FALSE;
	real best_score = REAL_MAX;

	for (index = 0; index < count && index < BOTS_KNOWLEDGE_MAXIMUM_ITEMS; index++)
	{
		struct bots_item item;
		long object_index, ticks_until;
		real distance, score;
		boolean there;

		if (!bots_knowledge_item(index, &item, &object_index) || !item.power || bots_power_claimed(bot, index, now))
			continue;
		distance = bots_distance3d(&item.position, position);
		if (distance > (fighting ? 10.0f : BOTS_POWER_REACH) ||
			(item.kind == _bots_item_weapon && bots_unit_holds_named(unit, item.name)))
		{
			continue;
		}
		there = bots_knowledge_item_believed(bot->index, index, &ticks_until);
		if (there)
		{
			if (object_index != NONE && bots_item_unreachable(bot, object_index))
				continue;
			score = distance - 20.0f;
			ticks_until = 0;
		}
		else
		{
			/* (about 2 units a second there, and 5 seconds to spare) */
			long travel_ticks = (long)(distance / 2.0f * TICKS_PER_SECOND);

			if (fighting || ticks_until == NONE || ticks_until > travel_ticks + TICKS_PER_SECOND * 5)
				continue;
			score = distance + (real)MAX(ticks_until - travel_ticks, 0) / TICKS_PER_SECOND;
		}
		if (item.kind == _bots_item_powerup)
			score -= 10.0f;
		if ((bot->index % 4) == 2)
			score -= 15.0f;
		/* (teammates better placed for it take the first two slots) */
		if (score >= best_score || !bots_tactics_may_claim(bot->index, index))
			continue;
		best_score = score;
		best_index = index;
		best_ticks = ticks_until;
		best_there = there;
	}
	if (best_index == NONE || !bots_set_spawn_goal(bot, best_index, best_there ? _bots_goal_item : _bots_goal_power))
		return FALSE;
	if (bot->goal_kind == _bots_goal_item)
		bots_globals.power_fetches++;
	else
		bots_globals.power_waits++;
	bot->power_item_index = best_index;
	bot->power_claim_until_tick = now + MAX(best_ticks, 0) + TICKS_PER_SECOND * 30;
	return TRUE;
}

/* the team's point (bots_tactics_goal's) as the bot's goal: the ground
under it, else the roaming place nearest it within 10 units; FALSE for
none */
/* the ground under a point to walk to, else the roaming place nearest it
(within 10 units); NONE for neither */
static long bots_point_ground(real_point3d const *point, real_point3d *ground)
{
	long surface_index = bots_surface_below(point, ground);

	if (surface_index == NONE)
	{
		long index, nearest = NONE;
		real nearest_distance = 10.0f;

		for (index = 0; index < bots_globals.roam_point_count; index++)
		{
			real distance = bots_distance3d(&bots_globals.roam_points[index], point);

			if (distance < nearest_distance)
			{
				nearest_distance = distance;
				nearest = index;
			}
		}
		if (nearest == NONE)
			return NONE;
		*ground = bots_globals.roam_points[nearest];
		surface_index = bots_globals.roam_surfaces[nearest];
	}
	return surface_index;
}

boolean bots_point_on_ground(real_point3d const *point)
{
	real_point3d ground;

	return bots_point_ground(point, &ground) != NONE;
}

boolean bots_bot_view(long bot_index, struct bots_bot_view *view)
{
	struct bots_bot const *bot;

	csmemset(view, 0, sizeof(*view));
	view->target_player_index = NONE;
	if (bot_index < 0 || bot_index >= BOTS_MAXIMUM || bots_player_of_bot(bot_index) == NONE)
		return FALSE;
	bot = &bots_globals.bots[bot_index];
	if (bot->player_index != bots_player_of_bot(bot_index))
		return TRUE;
	view->goal = bot->goal_kind;
	view->fighting = bot->fighting;
	view->target_player_index = bot->fighting ? bot->target_player_index : NONE;
	view->in_vehicle = bot->in_vehicle;
	return TRUE;
}

static boolean bots_set_tactic_goal(struct bots_bot *bot, real_point3d const *point)
{
	real_point3d ground;
	long surface_index;

	/* (the same point, near enough: the goal stands) */
	if (bot->goal_kind == _bots_goal_tactic && bots_distance3d(&bot->tactic_point, point) < 1.5f)
		return TRUE;
	surface_index = bots_point_ground(point, &ground);
	if (surface_index == NONE)
		return FALSE;
	bots_set_goal(bot, _bots_goal_tactic, &ground, surface_index);
	bot->tactic_point = *point;
	return TRUE;
}

/* Royale's goal (bots_royale.h) at a point, a tactic's goal kept while the
point stays near; FALSE where no ground is found */
static boolean bots_royale_set_goal(struct bots_bot *bot, real_point3d const *point)
{
	real_point3d ground;
	long surface_index;

	if (bot->goal_kind == _bots_goal_tactic && bots_distance3d(&bot->tactic_point, point) < 1.5f)
		return TRUE;
	surface_index = bots_royale_ground(point, &ground);
	if (surface_index == NONE)
		return FALSE;
	bots_set_goal(bot, _bots_goal_tactic, &ground, surface_index);
	bot->tactic_point = *point;
	return TRUE;
}

/* the goal of its game's objective at a point, kept while the point given
stays within reach of the last (a carrier moving: the path found again
once it has gone that far) */
static boolean bots_set_objective_goal(struct bots_bot *bot, real_point3d const *point, real reach)
{
	real_point3d ground;
	long surface_index;

	if (bot->goal_kind == _bots_goal_objective && bots_distance3d(&bot->objective_point, point) < reach)
		return TRUE;
	surface_index = bots_point_ground(point, &ground);
	if (surface_index == NONE)
		return FALSE;
	bots_set_goal(bot, _bots_goal_objective, &ground, surface_index);
	bot->objective_point = *point;
	return TRUE;
}

/* a ball holder's place to run to: a roaming place 8 to 35 units off, the
furthest from the enemies (each alive, as the HUD shows them the holder)
for the way there; NONE for none */
static long bots_evade_place(struct bots_bot *bot, real_point3d const *position)
{
	struct player_datum *player = player_get(bot->player_index);
	real_point3d enemies[BOTS_MAXIMUM + MAXIMUM_LOCAL_PLAYERS];
	long enemy_count = 0, index, best = NONE;
	real best_score = -REAL_MAX;
	struct data_iterator iterator;
	struct player_datum *other;

	data_iterator_new(&iterator, player_data);
	while ((other = (struct player_datum *)data_iterator_next(&iterator)) != NULL &&
		enemy_count < (long)NUMBEROF(enemies))
	{
		if (bots_is_enemy(player, other))
			enemies[enemy_count++] = object_get(other->unit_index)->object.position;
	}
	for (index = 0; index < bots_globals.roam_point_count; index++)
	{
		real_point3d const *place = &bots_globals.roam_points[index];
		real distance = bots_distance3d(place, position), nearest = 60.0f, score;
		long enemy;

		if (distance < 8.0f || distance > 35.0f)
			continue;
		for (enemy = 0; enemy < enemy_count; enemy++)
		{
			real_point3d middle;

			/* (the place, and halfway there: not past them) */
			middle.x = 0.5f * (place->x + position->x);
			middle.y = 0.5f * (place->y + position->y);
			middle.z = 0.5f * (place->z + position->z);
			nearest = MIN(nearest, bots_distance3d(&enemies[enemy], place));
			nearest = MIN(nearest, bots_distance3d(&enemies[enemy], &middle) * 1.5f);
		}
		score = nearest - distance * 0.2f;
		if (score > best_score)
		{
			best_score = score;
			best = index;
		}
	}
	return best;
}

/* the goal of what it does for its game's objective (bots_objectives.h):
TRUE once it has one */
static boolean bots_choose_objective(struct bots_bot *bot, real_point3d const *position,
	struct bots_objective const *objective)
{
	long now = game_time_get();
	boolean driving = bot->in_vehicle;

	/* (something else to do for it: a new goal) */
	if (bot->goal_kind == _bots_goal_objective && bot->objective_kind != objective->kind)
		bot->goal_kind = _bots_goal_none;
	bot->objective_kind = objective->kind;
	bot->objective_object_index = objective->object_index;
	bot->objective_press_on = objective->press_on;
	switch (objective->kind)
	{
	case _bots_objective_take:
	case _bots_objective_carry:
		return bots_set_objective_goal(bot, &objective->point, 1.0f);
	case _bots_objective_hunt:
		return bots_set_objective_goal(bot, &objective->point, 4.0f);
	case _bots_objective_escort:
	{
		real_point3d point = objective->point;
		real distance = bots_distance2d(position, &objective->point);

		/* (near enough: where it is; else to the carrier's side, its
		reach short of them) */
		if (distance < objective->radius * 1.5f)
			return bots_set_objective_goal(bot, position, objective->radius);
		point.x += (position->x - point.x) * objective->radius / distance;
		point.y += (position->y - point.y) * objective->radius / distance;
		return bots_set_objective_goal(bot, &point, objective->radius);
	}
	case _bots_objective_guard:
	case _bots_objective_hill:
	case _bots_objective_evade:
		break;
	default:
		return FALSE;
	}
	/* (a driver: the hill's centre) */
	if (driving)
		return objective->kind == _bots_objective_hill && bots_set_objective_goal(bot, &objective->point, 3.0f);
	/* a place about the point, chosen again now and then (a ball holder's
	sooner, or at it, or with an enemy nearer it than the holder) */
	if (bot->goal_kind != _bots_goal_objective || now >= bot->objective_spot_until_tick ||
		(objective->kind != _bots_objective_evade &&
			bots_distance3d(&bot->objective_point, &objective->point) > MAX(objective->radius, 2.0f)) ||
		(objective->kind == _bots_objective_evade && bots_distance2d(&bot->objective_spot, position) < 2.0f))
	{
		real_point3d spot = objective->point, ground;
		long seconds, surface_index;

		if (objective->kind == _bots_objective_guard)
		{
			/* (one of the roaming places within its ground, in turn) */
			long index, count = 0, chosen;

			for (index = 0; index < bots_globals.roam_point_count; index++)
			{
				if (bots_distance3d(&bots_globals.roam_points[index], &objective->point) < objective->radius)
					count++;
			}
			chosen = count ? (bot->index * 7 + now / (TICKS_PER_SECOND * 10)) % count : NONE;
			for (index = 0; chosen != NONE && index < bots_globals.roam_point_count; index++)
			{
				if (bots_distance3d(&bots_globals.roam_points[index], &objective->point) < objective->radius &&
					chosen-- == 0)
				{
					spot = bots_globals.roam_points[index];
					break;
				}
			}
			seconds = 10 + bot->index % 4 * 2;
		}
		else if (objective->kind == _bots_objective_hill)
		{
			/* (about inside it, a way round from its centre) */
			real angle = (real)(bot->index * 2.4f) + (real)(now / (TICKS_PER_SECOND * 4)) * 1.3f;
			real out = objective->radius * ((now / (TICKS_PER_SECOND * 4) + bot->index) % 2 ? 0.8f : 0.35f);

			spot.x += (real)cos(angle) * out;
			spot.y += (real)sin(angle) * out;
			seconds = 4;
		}
		else
		{
			long place = bots_evade_place(bot, position);

			if (place != NONE)
				spot = bots_globals.roam_points[place];
			seconds = 3;
		}
		bot->objective_spot = spot;
		bot->objective_spot_until_tick = now + TICKS_PER_SECOND * seconds;
		surface_index = bots_point_ground(&spot, &ground);
		if (surface_index == NONE)
			return FALSE;
		bots_set_goal(bot, _bots_goal_objective, &ground, surface_index);
		/* (the point given, not the spot: the next look compares it) */
		bot->objective_point = objective->point;
		return TRUE;
	}
	return TRUE;
}

/* what the bot does for its host's order (bots_command.h), else for its
game's objective: FALSE for neither */
static boolean bots_bot_objective(struct bots_bot const *bot, long player_index, real_point3d const *position,
	struct bots_objective *objective)
{
	if (bot->smooth)
		return FALSE;
	return bots_command_objective(bot->index, player_index, position, objective) ||
		bots_objectives_goal(bot->index, player_index, position, objective);
}

/* the bot takes its team's ask (bots_tactics.h) now, by its teamwork
(bots_command.h: 1, always, as the bots always did; 0, never; between, for
that share of three-second turns, by its number and the game's clock) */
static boolean bots_bot_team_minded(struct bots_bot const *bot, long now)
{
	real teamwork = bots_command_teamwork(bot->index);

	if (teamwork >= 1.0f)
		return TRUE;
	return (real)((bot->index * 37 + now / (TICKS_PER_SECOND * 3)) % 100) < teamwork * 100.0f;
}

static void bots_choose_goal(struct bots_bot *bot, long player_index, real_point3d const *position, boolean fighting)
{
	struct unit_datum *own_unit = unit_get(player_get(player_index)->unit_index);
	long now = game_time_get();
	short tactic;
	real_point3d tactic_point;
	struct bots_objective objective;
	struct bots_known_enemy known[1];
	boolean has_objective = bots_bot_objective(bot, player_index, position, &objective);

	if (!has_objective)
	{
		bot->objective_kind = _bots_objective_none;
		if (bot->goal_kind == _bots_goal_objective)
			bot->goal_kind = _bots_goal_none;
	}
	/* (debug.bot_player_vehicle: the player's bot boards one first, and
	drives it after) */
	if (bot->smooth && *config_string("debug.bot_player_vehicle") && own_unit->object.parent_object_index == NONE &&
		now >= bot->item_check_tick)
	{
		long vehicle_index = bots_find_vehicle(position);

		bot->item_check_tick = now + TICKS_PER_SECOND;
		if (vehicle_index != NONE)
		{
			real_point3d ground;
			long surface_index = bots_surface_below(&object_get(vehicle_index)->object.position, &ground);

			if (surface_index != NONE)
			{
				bots_set_goal(bot, _bots_goal_vehicle, &ground, surface_index);
				bot->vehicle_index = vehicle_index;
				return;
			}
		}
	}
	if (bot->goal_kind == _bots_goal_vehicle && own_unit->object.parent_object_index == NONE)
		return;
	/* (a vehicle to get into, bots.vehicles: non-defending bots without a
	flag may board nearby vehicles even during active skirmishes, as long as
	not locked in a point-blank < 10 wu duel) */
	if (!bot->smooth && bots_globals.vehicles && own_unit->object.parent_object_index == NONE &&
		!bots_objectives_carrying(player_index) &&
		!(has_objective && (objective.urgent || objective.kind == _bots_objective_guard)) &&
		now >= bot->vehicle_check_tick)
	{
		boolean point_blank = bot->target_player_index != NONE &&
			now - bot->target_seen_tick <= TICKS_PER_SECOND * 2 &&
			bots_distance3d(&bot->target_last_position, position) < 10.0f;

		if (!point_blank)
		{
			bot->vehicle_check_tick = now + TICKS_PER_SECOND;
			if (bots_choose_vehicle(bot, player_index, position, fighting))
				return;
		}
	}
	/* (its team's ask, bots_tactics.h: none, a goal of it left) */
	tactic = bot->smooth || !bots_bot_team_minded(bot, now) ? (short)_bots_tactic_none :
		bots_tactics_goal(bot->index, position, &tactic_point);
	if (tactic == _bots_tactic_none && bot->goal_kind == _bots_goal_tactic)
		bot->goal_kind = _bots_goal_none;
	/* (carrying a flag home, running with a ball: before all else) */
	if (has_objective && (objective.kind == _bots_objective_carry || objective.kind == _bots_objective_evade) &&
		bots_choose_objective(bot, position, &objective))
	{
		return;
	}
	/* (badly hurt: a health pack first, before a chase) */
	if (!bot->smooth && own_unit->object.body_vitality < 0.35f && bot->goal_kind != _bots_goal_item &&
		now >= bot->item_check_tick)
	{
		bot->item_check_tick = now + TICKS_PER_SECOND;
		if (bots_choose_health(bot, position, fighting ? 8.0f : 30.0f))
			return;
	}
	/* (its game's objective, urgently: a flag or ball near to take, its
	flag to return or win back, a hill) */
	if (has_objective && objective.urgent && bots_choose_objective(bot, position, &objective))
		return;
	/* (no rounds in any weapon: a weapon or its rounds, further off, before
	anything but its game's flag or ball) */
	if (!bot->smooth && bot->goal_kind != _bots_goal_item && now >= bot->item_check_tick &&
		bots_unit_out_of_ammo(own_unit))
	{
		long item_index = bots_find_item(bot, own_unit, position, 40.0f);

		bot->item_check_tick = now + TICKS_PER_SECOND;
		if (item_index != NONE && bots_set_item_goal(bot, item_index))
			return;
	}
	/* (after a teammate's killer, falling back with the team: before its
	own chase) */
	if ((tactic == _bots_tactic_trade || tactic == _bots_tactic_fall_back) && bots_set_tactic_goal(bot, &tactic_point))
		return;
	/* (after an enemy lost from sight: 8 seconds, longer the more aggressive
	the bot (bots_command.h: 3 at 0, 13 at 1)) */
	if (!fighting && bot->target_player_index != NONE && bot->target_last_surface_index != NONE &&
		now - bot->target_seen_tick < (long)(TICKS_PER_SECOND * (3.0f + 10.0f * bots_command_aggression(bot->index))))
	{
		bots_set_goal(bot, _bots_goal_enemy, &bot->target_last_position, bot->target_last_surface_index);
		return;
	}
	/* a better weapon near (looked for once a second; given up after a
	while) */
	if (bot->goal_kind == _bots_goal_item)
	{
		struct item_datum *item = (struct item_datum *)object_try_and_get_and_verify_type(bot->item_index,
			_object_mask_item);
		long item_timeout = bot->power_item_index != NONE ? TICKS_PER_SECOND * 45 : TICKS_PER_SECOND * 15;

		if (item && item->object.parent_object_index == NONE && now - bot->goal_tick < item_timeout &&
			(bot->item_first_press_tick < bot->goal_tick || now - bot->item_first_press_tick < TICKS_PER_SECOND * 3))
		{
			return;
		}
		/* (one it did not get, standing on it or not: left be a while) */
		if (item && item->object.parent_object_index == NONE)
			bots_item_set_unreachable(bot, bot->item_index);
		bot->goal_kind = _bots_goal_none;
		bot->item_check_tick = now + TICKS_PER_SECOND * 2;
	}
	/* (at a power item's spawn: on to it once it sees it there; waiting
	there a while for it to come back) */
	if (bot->goal_kind == _bots_goal_power)
	{
		long object_index;

		if (bots_knowledge_item_believed(bot->index, bot->power_item_index, NULL) &&
			bots_knowledge_item(bot->power_item_index, NULL, &object_index) && object_index != NONE &&
			bots_set_item_goal(bot, object_index))
		{
			return;
		}
		if (!fighting && now - bot->goal_tick < TICKS_PER_SECOND * 45)
			return;
		bot->goal_kind = _bots_goal_none;
	}
	if (now >= bot->item_check_tick)
	{
		long item_index;

		bot->item_check_tick = now + TICKS_PER_SECOND;
		/* (Royale: a power-up near, or health when hurt: the loot's,
		bots_royale.h) */
		if (royale_active() && !bot->smooth)
		{
			long pickup = bots_royale_find_pickup(player_index, position, own_unit->object.body_vitality,
				fighting);

			if (pickup != NONE && bots_set_item_goal(bot, pickup))
				return;
		}
		/* (hurt: a health pack near; a power item, looked for every two
		seconds) */
		if (!bot->smooth && own_unit->object.body_vitality < 0.5f &&
			bots_choose_health(bot, position, fighting ? 8.0f : 25.0f))
		{
			return;
		}
		if (!bot->smooth && now >= bot->power_check_tick)
		{
			bot->power_check_tick = now + TICKS_PER_SECOND * 2;
			if (bots_choose_power(bot, own_unit, position, fighting, now))
				return;
		}
		item_index = bots_find_item(bot, unit_get(player_get(player_index)->unit_index), position, fighting ? 8.0f : 20.0f);
		if (item_index != NONE)
		{
			real_point3d ground;
			long surface_index = bots_surface_below(&object_get(item_index)->object.position, &ground);

			if (surface_index != NONE)
			{
				bots_set_goal(bot, _bots_goal_item, &ground, surface_index);
				bot->item_index = item_index;
				return;
			}
		}
	}
	/* (its game's objective: to the enemy's flag, escorting its carrier,
	defending its own: after a power item, health or a better weapon) */
	if (has_objective && bots_choose_objective(bot, position, &objective))
		return;
	/* (closing in on the team's kill, with a human; too far from every
	teammate, back to one: after a power item, health or a better weapon,
	which an escort or a bot closing in still takes) */
	if ((tactic == _bots_tactic_collapse || tactic == _bots_tactic_escort || tactic == _bots_tactic_support) &&
		bots_set_tactic_goal(bot, &tactic_point))
	{
		return;
	}
	/* (Duel: a goal picked before its opponent was known, given up once it is) */
	if (bot->goal_kind != _bots_goal_roam || bots_distance2d(&bot->goal_point, position) < 1.5f ||
		now - bot->goal_tick > TICKS_PER_SECOND * (bot->hunting ? 12 : 40) ||
		(duel_active() && !bot->hunting && bots_knowledge_known(bot->index, known, 1) > 0))
	{
		bots_pick_roam_goal(bot, position);
	}
}

/* the direction the bot walks (radians), following its path; FALSE when
it has nowhere to go. The unit is the vehicle it drives, when it drives:
the search from where the vehicle is, its steps reached further off */
static boolean bots_follow_path(struct bots_bot *bot, long unit_index, real_point3d const *position, real *direction)
{
	long now = game_time_get();
	struct object_datum *object = object_get(unit_index);
	boolean vehicle = TEST_FLAG(_object_mask_vehicle, object->object.type);
	real reach = vehicle ? BOTS_DRIVE_STEP_REACHED : BOTS_STEP_REACHED;
	real heading = (real)atan2(object->object.forward.j, object->object.forward.i);

	if (bot->goal_kind == _bots_goal_none)
		return FALSE;
	if (now < bot->escape_until_tick)
	{
		*direction = bot->escape_direction;
		return TRUE;
	}
	/* (at the end of a path short of its goal: straight on, jumping, while
	it comes nearer (the walkable surfaces miss ramps a biped walks up:
	Prisoner's, Wizard's); then somewhere else) */
	if (bot->climb_until_tick)
	{
		real distance = bots_distance3d(&bot->goal_point, position);

		if (distance < bot->climb_best_distance - 0.5f && now - bot->climb_start_tick < TICKS_PER_SECOND * 20)
		{
			bot->climb_best_distance = distance;
			bot->climb_until_tick = now + TICKS_PER_SECOND * 3;
		}
		if (now < bot->climb_until_tick && distance > 1.0f)
		{
			*direction = (real)atan2(bot->goal_point.y - position->y, bot->goal_point.x - position->x);
			return TRUE;
		}
		bot->climb_until_tick = 0;
		if (distance > 1.0f)
		{
			bot->goal_kind = _bots_goal_none;
			return FALSE;
		}
	}
	/* (by a teleporter, near its entrance: straight onto it) */
	if (bot->via_teleporter != NONE &&
		bots_distance2d(&bots_globals.teleporter_entrances[bot->via_teleporter], position) < 1.5f)
	{
		real_point3d const *entrance = &bots_globals.teleporter_entrances[bot->via_teleporter];

		*direction = (real)atan2(entrance->y - position->y, entrance->x - position->x);
		return TRUE;
	}
	/* (a new path now and then: the objects about move, and the goal) */
	if ((!bot->path.valid || now - bot->path_tick > TICKS_PER_SECOND * 4) &&
		now - bot->path_tick > TICKS_PER_SECOND / 3)
	{
		bots_search(bot, unit_index);
	}
	if (bot->path.valid)
	{
		while (bot->path.step_index < bot->path.step_count)
		{
			struct path_step *step = &bot->path.steps[(long)bot->path.step_index];

			/* (a vehicle's step close by and behind it: passed, not
			circled round, which it would be at its turning's width) */
			if (bots_distance2d(&step->point, position) > reach &&
				(!vehicle || bots_distance2d(&step->point, position) > 6.0f ||
					(real)fabs(bots_angle_difference((real)atan2(step->point.y - position->y,
						step->point.x - position->x), heading)) < 1.75f))
			{
				break;
			}
			bot->path.step_index++;
		}
		if (bot->path.step_index >= bot->path.step_count)
		{
			bot->path.valid = FALSE;
			/* (as near as the search came, the goal on above or beyond:
			on towards it) */
			if (bot->path.steps_finish_path && bot->path_short && bots_distance3d(&bot->goal_point, position) > 1.5f &&
				!bot->climb_until_tick)
			{
				bot->climb_start_tick = now;
				bot->climb_until_tick = now + TICKS_PER_SECOND * 3;
				bot->climb_best_distance = bots_distance3d(&bot->goal_point, position);
				*direction = (real)atan2(bot->goal_point.y - position->y, bot->goal_point.x - position->x);
				return TRUE;
			}
			/* (the whole way walked: there) */
			if (bot->path.steps_finish_path)
				return FALSE;
			bots_search(bot, unit_index);
		}
		else
		{
			struct path_step *step = &bot->path.steps[(long)bot->path.step_index];

			*direction = (real)atan2(step->point.y - position->y, step->point.x - position->x);
			return TRUE;
		}
	}
	/* (no path yet, or none found: straight there) */
	if (bots_distance2d(&bot->goal_point, position) < 1.0f)
		return FALSE;
	*direction = (real)atan2(bot->goal_point.y - position->y, bot->goal_point.x - position->x);
	return TRUE;
}

/* ---------- a bot's tick */

static void bots_bot_reset(struct bots_bot *bot, long player_index, long bot_index)
{
	csmemset(bot, 0, sizeof(*bot));
	bot->player_index = player_index;
	bot->unit_index = NONE;
	bot->via_teleporter = NONE;
	bot->target_player_index = NONE;
	bot->target_last_surface_index = NONE;
	bot->goal_surface_index = NONE;
	bot->random = 0x2545F491UL * (unsigned long)(bot_index + 1) ^ (unsigned long)network_game_get_random_seed();
	bot->strafe_sign = 1.0f;
	bot->index = bot_index;
	bot->power_item_index = NONE;
	bot->cover_surface_index = NONE;
	bot->survey_tick = bot_index % 15;
	bot->item_survey_tick = (bot_index * 7) % 30;
	bot->item_check_tick = bot_index % TICKS_PER_SECOND;
	bot->vehicle_check_tick = (bot_index * 11) % TICKS_PER_SECOND;
	/* (never hurt yet: not 0, which is "hurt at the game's start" for its
	first two seconds) */
	bot->hurt_tick = -TICKS_PER_SECOND * 10;
	bot->range_swap_tick = -TICKS_PER_SECOND * 10;
	bot->motion_change_tick = NONE;
	bot->aimed_since_tick = NONE;
	bot->opened_player_index = NONE;
	bot->blow_player_index = NONE;
	bot->blow_ready_tick = NONE;
	bot->tally_weapon_index = NONE;
	bot->tally_camo_state = NONE;
	bot->tally_band = NONE;
	bot->shots_heard_tick = NONE;
	bot->covenant_unit_index = NONE;
	bot->throw_tick = bot->blow_tick = -TICKS_PER_SECOND * 10;
	bot->form = 1.0f + bots_random_signed(bot) * 0.2f;
	bot->vehicle_shunned_index = NONE;
	bot->vehicle_driverless_tick = NONE;
	bot->drive_circle_sign = 1.0f;
	bot->smooth = bot_index == BOTS_MAXIMUM;
	/* (debug.bot_player_skill: its aim and blows a bot's of the skill's) */
	bot->steady = bot->smooth && !config_boolean("debug.bot_player_skill");
	if (bot_index == BOTS_MAXIMUM)
	{
		platform_log("bots: the first player played by a bot (debug.bot_player): weapon \"%s\", vehicle \"%s\"",
			config_string("debug.bot_player_weapon"), config_string("debug.bot_player_vehicle"));
	}
}

/* the bot's aim turned toward an offset (radians) as a player's hand turns
it: a spring at that frequency (radians a second) and damping (1, critical:
it speeds into the turn and settles on the mark; less: it flicks past the
mark and comes back, the less the further), no faster than turn a tick. The
track rates (radians a second: a target crossing the view) are matched as a
player's hand follows a target, so that the aim does not trail a moving
one */
static void bots_turn(struct bots_bot *bot, real yaw_off, real pitch_off, real turn, real frequency, real damping,
	real yaw_track, real pitch_track)
{
	real dt = 1.0f / TICKS_PER_SECOND, most = turn * TICKS_PER_SECOND;
	real stiffness = frequency * frequency, friction = 2.0f * damping * frequency;

	/* (no faster a change than a hand's, 90 radians a second squared:
	a half turn in about 0.4 seconds) */
	bot->yaw_rate += PIN((stiffness * yaw_off - friction * (bot->yaw_rate - yaw_track)) * dt,
		-90.0f * dt, 90.0f * dt);
	bot->pitch_rate += PIN((stiffness * pitch_off - friction * (bot->pitch_rate - pitch_track)) * dt,
		-90.0f * dt, 90.0f * dt);
	bot->yaw_rate = PIN(bot->yaw_rate, -most, most);
	bot->pitch_rate = PIN(bot->pitch_rate, -most, most);
	bot->yaw += bot->yaw_rate * dt;
	bot->pitch += bot->pitch_rate * dt;
}

/* ---------- the aim's hand

A bot misses as a player does, measured against people's play logs
(tools/play_log/fights.py): its aim error on taking a target settles while
it keeps the target in sight, but never below a slow wander of its skill's
size (scaled by its form, a slow streak of good and bad stretches, by its
own moves: walking, a jump, by the target's crossing of its view and by
its distance far off); a hit knocks its aim off (the flinch, more for its
shield popped); a change of the target's motion (a strafe the other way, a
jump, a stop) is reacted to only after two fifths of its reaction time, its
aim going on where the old motion led until then, and the error grows as
it takes the target in again. Its hand turns to a target in a flick that
ends off the mark, past it more often than short, and corrects in smaller
turns after it (bots_aim_plan), trails a target crossing its view by its
lag (people's aim is 3 to 5 degrees behind one crossing at 20 to 60
degrees a second), and it fires while its aim is on the target as it sees
it (the fire cone), which is behind the target for that lag. A target out
of its sight since its last look it aims at where it saw it, gone on as it
was going, not through the wall. All of it is the bot's own random numbers
and the game state at the tick. */

/* a tick of the aim's error while the bot fights: the error it took the
target with (and its flinches) settles in its skill's time; its wander
never does: a point going round the mark, never nearer than 0.4 of the
floor's size (its disturbance's times: 1 standing still), and more as the
target crosses its view (crossing, radians a second: the skill's track
noise of it), its form's times, whose
way turns smoothly, about a turn a few seconds, so that the aim wobbles
slowly as a hand's does. A camouflaged target's blur (bots_camo_blur; 1
for one not) makes the wander that many times as large and the settling
that many times as slow */
static void bots_aim_settle(struct bots_bot *bot, struct bots_skill_definition const *skill, real disturbance,
	real blur, real crossing)
{
	real settle = (real)exp(-1.1f / (skill->aim_settle_seconds * blur * TICKS_PER_SECOND));
	real size = (skill->aim_floor_degrees * BOTS_DEGREES * disturbance + skill->track_noise * crossing) * bot->form *
		blur;
	real radius;

	bot->aim_error_yaw *= settle;
	bot->aim_error_pitch *= settle;
	bot->wander_spin = bot->wander_spin * 0.9f + bots_random_signed(bot) * 0.05f;
	bot->wander_angle = bots_angle_difference(bot->wander_angle + bot->wander_spin, 0.0f);
	/* (PIN reads its value more than once: the random number taken first) */
	radius = 1.0f + (bot->wander_radius - 1.0f) * 0.95f + bots_random_signed(bot) * 0.1f;
	bot->wander_radius = PIN(radius, 0.4f, 1.6f);
	bot->wander_yaw = (real)cos(bot->wander_angle) * bot->wander_radius * size;
	bot->wander_pitch = (real)sin(bot->wander_angle) * bot->wander_radius * size * 0.6f;
}

/* the bot's form, changed once a second: about 1 (0.6 to 1.6), wandering
over some twenty seconds */
static void bots_aim_form(struct bots_bot *bot, long now)
{
	if (now % TICKS_PER_SECOND)
		return;
	bot->form = 1.0f + (bot->form - 1.0f) * 0.95f + bots_random_signed(bot) * 0.1f;
	bot->form = PIN(bot->form, 0.6f, 1.6f);
}

/* the bot hit, losing that much of its health and shield (each 1 whole):
its aim knocked off, sideways either way and up, the more the harder the
hit, and more for its shield popped */
static void bots_aim_flinch(struct bots_bot *bot, struct bots_skill_definition const *skill, real loss, boolean popped)
{
	real kick = skill->flinch_degrees * BOTS_DEGREES * (MIN(loss * 2.0f, 1.5f) + (popped ? 0.5f : 0.0f));
	real side = bots_random_real(bot) < 0.5f ? -1.0f : 1.0f;

	bot->aim_error_yaw += side * kick * (0.6f + 0.4f * bots_random_real(bot));
	bot->aim_error_pitch += kick * (0.3f + 0.4f * bots_random_real(bot));
}

/* a flick of the bot's hand, as a person's is: a quick turn toward the
mark (the offset from its aim, radians) that ends off it, past it more
often than short, by a part of the turn's size (the skill's flick spread
and bias, along the turn and half of it across), and once that turn has
run its course and the bot has seen where it ended (the skill's correction
time), another, smaller, from there: a flick and its corrective
sub-movements. Within BOTS_FLICK_DEGREES of the mark once a turn has run
its course, the hand follows the mark instead, the last turn's miss let go
over the correction time. The plan is
an offset from the mark (it goes with a moving target), which the bot's
hand turns to (bots_bot_fight) */
static void bots_aim_plan(struct bots_bot *bot, struct bots_skill_definition const *skill, real yaw_off, real pitch_off,
	long now)
{
	real size = (real)sqrt(yaw_off * yaw_off + pitch_off * pitch_off);
	real along, across;

	if (now < bot->plan_tick)
		return;
	if (size < BOTS_FLICK_DEGREES * BOTS_DEGREES)
	{
		real keep = (real)exp(-1.0f / (skill->correction_seconds * TICKS_PER_SECOND));

		bot->plan_yaw *= keep;
		bot->plan_pitch *= keep;
		return;
	}
	along = size * (skill->flick_bias + skill->flick_spread * bots_random_normal(bot));
	across = size * skill->flick_spread * 0.5f * bots_random_normal(bot);
	bot->plan_yaw = (yaw_off * along - pitch_off * across) / size;
	bot->plan_pitch = (pitch_off * along + yaw_off * across) / size;
	/* (the turn's time, until its spring has all but come to rest, and
	the correction's after it) */
	bot->plan_tick = now + (long)((MIN(6.0f / skill->aim_frequency, 0.5f) +
		bots_random_seconds(bot, skill->correction_seconds, 0.3f, 0.06f, 0.5f)) * TICKS_PER_SECOND + 0.5f);
}

/* the target's motion (its velocity, world units a tick) as the bot takes
it in: a change of it is seen at once and reacted to after two fifths of the
bot's reaction time (a target in sight is followed, not found); until then the bot aims where the old motion would have the
target (motion_drift: the target's way from there, which the aim point is
off by), and then, its place taken in again, the error grows by a part of
the error the bot takes a target with. new_target: the motion taken as it
is */
static void bots_aim_target_motion(struct bots_bot *bot, struct bots_skill_definition const *skill,
	real_vector3d const *velocity, long now, boolean new_target)
{
	real di = velocity->i - bot->seen_velocity.i;
	real dj = velocity->j - bot->seen_velocity.j;
	real dk = velocity->k - bot->seen_velocity.k;
	real length;

	if (new_target)
	{
		bot->seen_velocity = *velocity;
		bot->motion_change_tick = NONE;
		bot->motion_drift.i = bot->motion_drift.j = bot->motion_drift.k = 0.0f;
		return;
	}
	/* (a change of more than 0.02 units a tick: a walking player's turn
	about is 0.15) */
	if (bot->motion_change_tick == NONE && di * di + dj * dj + dk * dk > 0.02f * 0.02f)
		bot->motion_change_tick = now;
	if (bot->motion_change_tick != NONE &&
		now - bot->motion_change_tick >= (long)(skill->reaction_seconds * 0.4f * TICKS_PER_SECOND))
	{
		real error = skill->aim_error_degrees * BOTS_DEGREES * 0.2f * (0.5f + 0.5f * bots_random_real(bot));

		bot->seen_velocity = *velocity;
		bot->motion_change_tick = NONE;
		bot->motion_drift.i = bot->motion_drift.j = bot->motion_drift.k = 0.0f;
		bot->aim_error_yaw += (bots_random_real(bot) < 0.5f ? -1.0f : 1.0f) * error;
		bot->aim_error_pitch += bots_random_signed(bot) * error * 0.4f;
		return;
	}
	if (bot->motion_change_tick == NONE)
		return;
	bot->motion_drift.i -= di;
	bot->motion_drift.j -= dj;
	bot->motion_drift.k -= dk;
	/* (no further than 0.6 units off) */
	length = (real)sqrt(bot->motion_drift.i * bot->motion_drift.i + bot->motion_drift.j * bot->motion_drift.j +
		bot->motion_drift.k * bot->motion_drift.k);
	if (length > 0.6f)
	{
		bot->motion_drift.i *= 0.6f / length;
		bot->motion_drift.j *= 0.6f / length;
		bot->motion_drift.k *= 0.6f / length;
	}
}

/* where on the target the bot's weapon (its family) is best aimed: the
sniper rifle and the pistol at the head once the target's shield is down
(shield: its vitality, 0 to 1, more with an overshield), when a headshot
kills, and at the body, the larger target, to bring the shield down (a
sniper going for the head through a whole shield missed four times as many
kills: measured); the rocket launcher and the fuel rod gun at the feet, for
the blast's reach on the ground; anything else at the body. The head only
while the bot goes for it (head_wanted), and not on a target in a
vehicle */
static short bots_aim_point_kind(short family, real target_shield, boolean in_vehicle, boolean head_wanted)
{
	if (in_vehicle)
		return _bots_aim_body;
	switch (family)
	{
	case _bots_family_sniper:
	case _bots_family_pistol:
		return head_wanted && target_shield <= 0.05f ? _bots_aim_head : _bots_aim_body;
	case _bots_family_explosive:
		return _bots_aim_feet;
	}
	return _bots_aim_body;
}

/* whether the bot goes for the head now: its skill's chance, taken for
each new target and every two seconds, so that a less skilled bot aims at
the body more often */
static boolean bots_aim_head_wanted(struct bots_bot *bot, struct bots_skill_definition const *skill, long now,
	boolean new_target)
{
	if (new_target || now >= bot->head_tick)
	{
		bot->head_wanted = bots_random_real(bot) < skill->head_chance;
		bot->head_tick = now + TICKS_PER_SECOND * 2;
	}
	return bot->head_wanted;
}

/* ---------- the fight's habits */

/* whether an aim from an eye (along the vector, any length) passes within
radius of a point ahead of it */
static boolean bots_aimed_at(real_point3d const *eye, real_vector3d const *aim, real_point3d const *point, real radius)
{
	real dx = point->x - eye->x, dy = point->y - eye->y, dz = point->z - eye->z;
	real along = dx * aim->i + dy * aim->j + dz * aim->k;
	real length = aim->i * aim->i + aim->j * aim->j + aim->k * aim->k;

	if (along <= 0.0f || length <= 0.0f)
		return FALSE;
	return dx * dx + dy * dy + dz * dz - along * along / length < radius * radius;
}

/* the side a fighting bot strafes to (1 its left, -1 its right): human-like
Halo 1 dueling with variable irregular intervals (0.22-0.75 s) and occasional
quick micro-cut fakes instead of a predictable metronome; aimed at, reverses
once it reacts (its skill's dodge reaction and chance) with brisk irregular
dodge intervals (0.22-0.60 s). TRUE on a dodge */
static boolean bots_strafe(struct bots_bot *bot, struct bots_skill_definition const *skill, boolean aimed, long now)
{
	if (!aimed)
	{
		bot->aimed_since_tick = NONE;
		if (now >= bot->strafe_until_tick)
		{
			boolean micro_cut = bots_random_real(bot) < 0.25f;
			real seconds = micro_cut ? (0.22f + 0.14f * bots_random_real(bot)) :
				bots_random_seconds(bot, 0.45f, 0.35f, 0.22f, 0.75f);

			bot->strafe_sign = bot->strafe_sign > 0.0f ? -1.0f : bot->strafe_sign < 0.0f ? 1.0f :
				bots_random_real(bot) < 0.5f ? -1.0f : 1.0f;
			bot->strafe_until_tick = now + (long)(seconds * TICKS_PER_SECOND + 0.5f);
		}
		return FALSE;
	}
	if (bot->aimed_since_tick == NONE)
	{
		bot->aimed_since_tick = now;
		bot->dodge_tick = now + (long)(skill->dodge_reaction_seconds * TICKS_PER_SECOND);
		bot->dodging = bots_random_real(bot) < skill->dodge_chance;
	}
	if (!bot->dodging || now < bot->dodge_tick)
		return FALSE;
	bot->strafe_sign = -bot->strafe_sign;
	bot->dodge_tick = now + (long)((0.22f + 0.38f * bots_random_real(bot)) * TICKS_PER_SECOND + 0.5f);
	bot->strafe_until_tick = now + (long)((0.25f + 0.50f * bots_random_real(bot)) * TICKS_PER_SECOND + 0.5f);
	return TRUE;
}

/* how near (eye to the target's middle) a blow reaches: the blow's reach
to the target's surface, its bounding sphere's radius in (a biped's
surface within it), and further while the bot charges in (the blow lands
a few ticks after the press) */
static real bots_strike_reach(real target_radius, boolean charging)
{
	return BOTS_MELEE_REACH + MIN(target_radius, 0.4f) + (charging ? 0.3f : 0.0f);
}

/* whether the bot strikes its target now, a blow's reach (bots_strike_reach)
and that close (eye to the target's middle): as a person judges a blow,
from where it believes the target within reach, off by its skill's
misjudgement (more often too far than too near: a whiff), and only once it
has taken in that the target is there (half its reaction time, about); a
new judgement for each target and after each blow */
static boolean bots_blow_ready(struct bots_bot *bot, struct bots_skill_definition const *skill, real reach, real close,
	long now)
{
	if (bot->blow_player_index != bot->target_player_index)
	{
		real judge = 1.0f + skill->blow_misjudge * (bots_random_normal(bot) + 0.5f);

		bot->blow_player_index = bot->target_player_index;
		bot->blow_judge = PIN(judge, 0.6f, 1.8f);
		bot->blow_ready_tick = NONE;
	}
	if (close >= reach * bot->blow_judge)
	{
		bot->blow_ready_tick = NONE;
		return FALSE;
	}
	if (bot->blow_ready_tick == NONE)
	{
		bot->blow_ready_tick = now +
			(long)(bots_random_seconds(bot, skill->reaction_seconds * 0.5f, 0.4f, 0.05f, 0.6f) * TICKS_PER_SECOND + 0.5f);
	}
	return now >= bot->blow_ready_tick;
}

/* (the aim's tally) the rounds the bot's weapon fired since the last tick,
by its family, and its sniper's with the aim on the head */
static void bots_tally_shots(struct bots_bot *bot, long weapon_index)
{
	struct weapon_datum *weapon;
	short family;

	if (weapon_index == NONE)
	{
		bot->tally_weapon_index = NONE;
		return;
	}
	weapon = weapon_get(weapon_index);
	family = bots_weapon_kind(weapon->definition_index)->family;
	/* (a shot a tick at most: the weapons fire no faster) */
	if (weapon_index == bot->tally_weapon_index && weapon->weapon.game_time_last_fired != bot->tally_fired_tick)
	{
		bots_globals.aim_shots[family]++;
		if (family == _bots_family_sniper && bot->tally_head)
			bots_globals.aim_head_shots++;
		if (bot->tally_camo_state != NONE)
			bots_globals.camo_shots[bot->tally_camo_state]++;
		if (bot->tally_band != NONE)
			bots_globals.range_shots[bot->tally_camo_state != NONE][bot->tally_band]++;
	}
	bot->tally_fired_tick = weapon->weapon.game_time_last_fired;
	bot->tally_weapon_index = weapon_index;
	bot->tally_family = family;
}

/* (the aim's tally, at the tick's start) the bots whose rounds struck a
biped since the last look, by the game's record of who hurt each unit (a
tick once for each bot and unit; not its own unit, nor what a grenade or a
blow of it did) */
static void bots_tally_hits(long now)
{
	struct object_iterator iterator;
	struct unit_datum *unit;

	object_iterator_new(&iterator, _object_mask_biped, 0);
	while ((unit = (struct unit_datum *)object_iterator_next(&iterator)) != NULL)
	{
		short index;

		for (index = 0; index < MAXIMUM_ATTACKERS_PER_UNIT; index++)
		{
			struct unit_attacker const *attacker = &unit->unit.attackers[index];
			long bot_index;

			if (attacker->game_time_stamp == (unsigned long)NONE || attacker->player_index == NONE ||
				(long)attacker->game_time_stamp <= bots_globals.aim_scan_tick)
			{
				continue;
			}
			for (bot_index = 0; bot_index < BOTS_MAXIMUM; bot_index++)
			{
				struct bots_bot *bot = &bots_globals.bots[bot_index];

				if (bot->player_index != attacker->player_index || bot->unit_index == iterator.index ||
					now - bot->throw_tick < TICKS_PER_SECOND * 3 || now - bot->blow_tick < TICKS_PER_SECOND)
				{
					continue;
				}
				bots_globals.aim_hits[bot->tally_family]++;
				if (bot->tally_band != NONE)
					bots_globals.range_hits[bot->tally_camo_state != NONE][bot->tally_band]++;
				/* (the camo tally: a camouflaged unit struck, by its state as
				the bot fired) */
				if (bot->tally_camo_state != NONE && (unit->unit.active_camouflage > 0.0f ||
					TEST_FLAG(unit->unit.flags, _unit_active_camouflaged_bit)))
				{
					bots_globals.camo_hits[bot->tally_camo_state]++;
				}
			}
		}
	}
	bots_globals.aim_scan_tick = now - 1;
}

/* the weapon whose tag's name has that in it put in the unit's hands, as
the game engine gives a loadout (game_engine_give_loadout) */
static void bots_give_weapon(long unit_index, char const *part)
{
	struct tag_iterator iterator;
	long tag_index;

	tag_iterator_new(&iterator, WEAPON_DEFINITION_TAG);
	while ((tag_index = tag_iterator_next(&iterator)) != NONE)
	{
		char const *name = tag_get_name(tag_index);
		struct object_placement_data data;
		long weapon_index;

		if (!name || !strstr(name, part))
			continue;
		object_placement_data_new(&data, tag_index, NONE);
		weapon_index = object_new(&data);
		if (weapon_index != NONE && !unit_add_weapon_to_inventory(unit_index, weapon_index, _unit_add_weapon_replace))
			object_delete(weapon_index);
		return;
	}
}

/* a bot's tick: what it knows of itself, and the controls it builds */
struct bots_tick
{
	struct bots_skill_definition const *skill;
	struct player_datum *player;
	struct unit_datum *unit;
	struct object_datum *object;
	long now;
	/* the unit's eyes (its head marker), found when first needed: the look
	(every third tick) and the fight (bots_tick_eye) */
	boolean eye_found;
	real_point3d eye;
	real_point3d position;
	long weapon_index;
	/* the controls: buttons, where it walks, how hard */
	unsigned long flags;
	boolean moving;
	real move_direction;
	real throttle_scale;
	/* it has a target in sight, this far away */
	boolean fighting;
	real target_distance;
	struct player_action *action;
	/* it stands its ground to fire this tick, and crouches there
	(bots_bot_plant) */
	boolean planted;
	boolean crouching;
	/* it stays where it is, looking about (its fall back's cover reached);
	it keeps to its goal's path while it fights (cover, its team's falling
	back) */
	boolean stay;
	boolean goal_in_fight;
	/* the vehicle it is in (NONE: on foot), its kind and the bot's part in
	it (bots_vehicles.h) */
	long vehicle_index;
	short vehicle_kind;
	short vehicle_part;
};

static void bots_bot_watch(struct bots_bot *bot, struct bots_tick *tick);

/* the unit's eyes: its head marker, as unit_get_head_position finds it
(the marker's matrix from the object's node matrices, which nothing in the
bot's tick changes, so it is the same found now or at the tick's start) */
static real_point3d const *bots_tick_eye(struct bots_tick *tick)
{
	if (!tick->eye_found)
	{
		unit_get_head_position(tick->player->unit_index, &tick->eye);
		tick->eye_found = TRUE;
	}
	return &tick->eye;
}

/* what the bot sees, an enemy survey every half second (bots_knowledge.h):
every enemy in its sight's reach and view whom its sight test reaches (its
view's cone always, even hurt: a hurt player sees no more behind them than
the one who shot them, which its look finds) */
static void bots_bot_survey(struct bots_bot *bot, struct bots_tick *tick)
{
	real_point3d const *eye = bots_tick_eye(tick);
	struct data_iterator iterator;
	struct player_datum *other;

	data_iterator_new(&iterator, player_data);
	while ((other = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		struct bots_target_candidate candidate;

		/* (a survey every half second) */
		if (iterator.datum_index != bot->target_player_index &&
			bots_target_score(bot, tick->player, other, iterator.datum_index, eye, tick->skill, FALSE, &candidate) &&
			bots_target_seen(bot, tick->player, eye, tick->skill, &candidate, 15.0f / TICKS_PER_SECOND, FALSE))
		{
			bots_knowledge_saw(bot->index, iterator.datum_index, &object_get(other->unit_index)->object.position);
		}
	}
}

/* the static item spawns in its view whose place its sight test reaches,
checked once a second (item spawns never move) */
static void bots_bot_survey_items(struct bots_bot *bot, struct bots_tick *tick)
{
	real_point3d const *eye = bots_tick_eye(tick);
	real half_view = 0.5f * tick->skill->field_of_view_degrees * BOTS_DEGREES;
	short count = bots_knowledge_item_count(), index;

	for (index = 0; index < count; index++)
	{
		struct bots_item item;
		long object_index;
		real_point3d point;
		real distance, bearing;

		if (!bots_knowledge_item(index, &item, &object_index))
			continue;
		point = item.position;
		point.z += 0.25f;
		distance = bots_distance3d(eye, &point);
		if (distance > tick->skill->sight_distance)
			continue;
		bearing = (real)fabs(bots_angle_difference((real)atan2(point.y - eye->y, point.x - eye->x), bot->yaw));
		if (bearing > half_view && distance > 3.0f)
			continue;
		if (bots_line_of_sight(tick->player->unit_index, eye, &point, object_index))
			bots_knowledge_saw_item(bot->index, index, object_index != NONE);
	}
}

/* the ticks from first seeing a target to the bot's hand moving to it: its
skill's reaction about, spread as people's are (measured in an internet
game: from an enemy coming within 25 degrees of a person's aim to the aim
within 4 of it, 0.5 seconds the median, a quarter under 0.13, a quarter over
1; the turn's own time is the hand's, bots_turn), never under 0.12 seconds
nor over 1.5; and now and then (its skill's hesitation) a fifth of a second
to three fifths more, as a person takes a second look */
static long bots_reaction_ticks(struct bots_bot *bot, struct bots_skill_definition const *skill)
{
	real seconds = bots_random_seconds(bot, skill->reaction_seconds, 0.5f, 0.12f, 1.5f);

	/* (now and then a second look first: a hesitation) */
	if (bots_random_real(bot) < skill->hesitate_chance)
		seconds += 0.2f + 0.4f * bots_random_real(bot);
	return (long)(seconds * TICKS_PER_SECOND + 0.5f);
}

/* looking for enemies (every third tick, the bots in turn), and forgetting
the one gone a while */
static void bots_bot_look(struct bots_bot *bot, struct bots_tick *tick)
{
	if (tick->now >= bot->next_look_tick)
	{
		boolean alert = bot->fighting || bot->target_player_index != NONE ||
			tick->now - bot->hurt_tick < TICKS_PER_SECOND * 2;
		long look_interval = alert ? 3 : 6;
		long target = bots_find_target(bot, tick->player, bots_tick_eye(tick),
			(real)look_interval / TICKS_PER_SECOND);

		bot->next_look_tick = tick->now + (target != NONE ? 3 : look_interval);
		if (target != NONE)
		{
			struct player_datum *target_player = player_get(target);
			struct object_datum *target_object = object_get(target_player->unit_index);
			real_point3d ground;
			long surface_index;

			/* (a new target: the aim's error as it first turns to it) */
			if (target != bot->target_player_index || tick->now - bot->target_seen_tick > TICKS_PER_SECOND * 2)
			{
				real error = tick->skill->aim_error_degrees * BOTS_DEGREES;
				struct bots_camo_sight sight;

				/* (one camouflaged: as much larger as the aim's blur) */
				if (bots_camo_sight_get(bot, tick->skill, bots_tick_eye(tick), target_player->unit_index, tick->now,
					FALSE, &sight))
				{
					error *= bots_camo_blur(&sight);
				}

				bot->target_first_seen_tick = tick->now;
				bot->reaction_ticks = bots_reaction_ticks(bot, tick->skill);
				bot->aim_error_yaw = bots_random_signed(bot) * error;
				bot->aim_error_pitch = bots_random_signed(bot) * error * 0.6f;
			}
			/* (seen again after half a second out of sight: found again,
			sooner than a new one) */
			else if (tick->now - bot->target_seen_tick > TICKS_PER_SECOND / 2)
			{
				bot->target_first_seen_tick = tick->now;
				bot->reaction_ticks = bots_reaction_ticks(bot, tick->skill) * 2 / 5;
			}
			bot->target_player_index = target;
			bot->target_seen_tick = tick->now;
			bot->target_last_position = target_object->object.position;
			surface_index = bots_unit_surface(target_player->unit_index, &ground);
			if (surface_index != NONE)
				bot->target_last_surface_index = surface_index;
			if (bot != &bots_globals.player_bot)
				bots_knowledge_saw(bot->index, target, &target_object->object.position);
		}
	}
	if (bot != &bots_globals.player_bot)
	{
		if (tick->now >= bot->survey_tick)
		{
			bot->survey_tick = tick->now + 15;
			bots_bot_survey(bot, tick);
		}
		if (tick->now >= bot->item_survey_tick)
		{
			bot->item_survey_tick = tick->now + 30;
			bots_bot_survey_items(bot, tick);
		}
	}
	if (bot->target_player_index != NONE)
	{
		struct player_datum *target_player = player_try_and_get(bot->target_player_index);

		if (!target_player || target_player->unit_index == NONE ||
			tick->now - bot->target_seen_tick > TICKS_PER_SECOND * 10)
		{
			bot->target_player_index = NONE;
		}
	}
}

/* the way to where the enemy it knows of that was seen last
(bots_knowledge_known: by itself, or by its team, a callout's while late,
or in Duel its opponent as bots_duel_tell told it, through a wall too)
was, seen within four seconds and within its sight's reach, while it has
none in sight: it looks that way, as a player turns to a callout. Its aim
is its own sight's: nothing here fires. FALSE for none */
static boolean bots_known_threat(struct bots_bot *bot, struct bots_tick *tick, real *yaw)
{
	struct bots_known_enemy known[BOTS_KNOWLEDGE_MAXIMUM_KNOWN];
	short count, index, latest = NONE;

	if (bot == &bots_globals.player_bot ||
		(bot->target_player_index != NONE && tick->now - bot->target_seen_tick <= TICKS_PER_SECOND))
	{
		return FALSE;
	}
	count = bots_knowledge_known(bot->index, known, BOTS_KNOWLEDGE_MAXIMUM_KNOWN);
	for (index = 0; index < count; index++)
	{
		if (tick->now - known[index].tick > TICKS_PER_SECOND * 4 ||
			bots_distance3d(&known[index].position, &tick->position) > tick->skill->sight_distance ||
			bots_distance2d(&known[index].position, &tick->position) < 1.0f)
		{
			continue;
		}
		if (latest == NONE || known[index].tick > known[latest].tick)
			latest = index;
	}
	if (latest == NONE)
		return FALSE;
	*yaw = (real)atan2(known[latest].position.y - tick->position.y, known[latest].position.x - tick->position.x);
	return TRUE;
}

/* whether firing an explosive along (yaw, pitch) from eye has at least
min_distance world units of clearance before striking walls, scenery, vehicles
or other bipeds (prevents rocket / fuel-rod / tank-cannon self-blasts) */
static boolean bots_explosive_clear(long ignore_object_index, real_point3d const *eye, real yaw, real pitch,
	real min_distance)
{
	struct collision_result collision;
	real_vector3d ray;
	real cos_pitch = (real)cos(pitch);

	ray.i = (real)cos(yaw) * cos_pitch * min_distance;
	ray.j = (real)sin(yaw) * cos_pitch * min_distance;
	ray.k = (real)sin(pitch) * min_distance;
	return !collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit) |
		FLAG(_collision_test_objects_bit) | FLAG(_collision_test_objects_bipeds_bit) |
		FLAG(_collision_test_objects_vehicles_bit) | FLAG(_collision_test_objects_scenery_bit) |
		FLAG(_collision_test_objects_machines_bit), eye, &ray, ignore_object_index, &collision);
}

/* ballistic grenade throw aim (yaw, pitch) with target velocity lead and
gravity loft beyond close range (> 5 wu): plasma grenades aim directly at the
target, while frags aim slightly lower/shorter to bounce into their feet */
static void bots_grenade_aim(struct bots_bot const *bot, struct bots_tick const *tick,
	real_point3d const *target_point, boolean plasma, real *out_yaw, real *out_pitch)
{
	struct unit_definition *definition = unit_definition_get(tick->unit->definition_index);
	real speed = definition && definition->unit.grenade_velocity > 0.1f ?
		definition->unit.grenade_velocity / (real)TICKS_PER_SECOND : 7.0f / (real)TICKS_PER_SECOND;
	real_point3d aim = *target_point;
	real dx, dy, dz, horizontal, distance;

	if (!plasma)
		aim.z -= 0.35f;
	distance = bots_distance3d(&tick->eye, &aim);
	if (distance > 5.0f)
	{
		real lead_ticks = MIN(distance / speed, 55.0f);
		real flight, loft_scale;

		aim.x += bot->seen_velocity.i * lead_ticks * tick->skill->lead;
		aim.y += bot->seen_velocity.j * lead_ticks * tick->skill->lead;
		aim.z += bot->seen_velocity.k * lead_ticks * tick->skill->lead * 0.5f;
		dx = aim.x - tick->eye.x;
		dy = aim.y - tick->eye.y;
		dz = aim.z - tick->eye.z;
		horizontal = (real)sqrt(dx * dx + dy * dy);
		flight = MIN(horizontal / speed, 55.0f);
		loft_scale = plasma ? 1.0f : 0.75f;
		/* Halo CE gravity = 0.0035651792 wu/tick^2 */
		dz += 0.5f * 0.0035651792f * flight * flight * loft_scale;
	}
	else
	{
		dx = aim.x - tick->eye.x;
		dy = aim.y - tick->eye.y;
		dz = aim.z - tick->eye.z;
		horizontal = (real)sqrt(dx * dx + dy * dy);
	}
	*out_yaw = (real)atan2(dy, dx);
	*out_pitch = PIN((real)atan2(dz, MAX(horizontal, 0.1f)), -1.1f, 1.1f);
}

/* whether a grenade throw along (yaw, pitch) has > 2.5 wu of clearance ahead
(prevents bouncing grenades off doorframes, walls, ceilings or teammates into
the bot's own face) */
static boolean bots_grenade_clear(long unit_index, long target_unit_index, real_point3d const *eye, real yaw, real pitch)
{
	struct collision_result collision;
	real_vector3d ray;
	real cos_pitch = (real)cos(pitch);

	ray.i = (real)cos(yaw) * cos_pitch * 2.5f;
	ray.j = (real)sin(yaw) * cos_pitch * 2.5f;
	ray.k = (real)sin(pitch) * 2.5f;
	if (!collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit) |
		FLAG(_collision_test_objects_bit) | FLAG(_collision_test_objects_bipeds_bit) |
		FLAG(_collision_test_objects_vehicles_bit) | FLAG(_collision_test_objects_scenery_bit) |
		FLAG(_collision_test_objects_machines_bit), eye, &ray, unit_index, &collision))
	{
		return TRUE;
	}
	if (collision.type == _collision_result_object && target_unit_index != NONE &&
		collision.object_index == target_unit_index)
	{
		return TRUE;
	}
	return FALSE;
}

/* whether stepping 1.2 wu along direction is clear of walls/obstacles and
keeps floor under foot (prevents strafing into walls or off ledges) */
static boolean bots_strafe_step_safe(long unit_index, real_point3d const *position, real direction)
{
	struct collision_result collision;
	real_point3d waist = *position;
	real_point3d probe = *position;
	real_vector3d step;
	real_vector3d down = { 0.0f, 0.0f, -2.0f };

	step.i = (real)cos(direction) * 1.2f;
	step.j = (real)sin(direction) * 1.2f;
	step.k = 0.0f;
	waist.z += 0.5f;
	if (collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit) |
		FLAG(_collision_test_objects_bit) | FLAG(_collision_test_objects_scenery_bit) |
		FLAG(_collision_test_objects_machines_bit) | FLAG(_collision_test_objects_vehicles_bit),
		&waist, &step, unit_index, &collision))
	{
		return FALSE;
	}
	probe.x += step.i;
	probe.y += step.j;
	probe.z += 0.4f;
	if (!collision_test_vector(FLAG(_collision_test_structure_bit) | FLAG(_collision_test_front_facing_surfaces_bit),
		&probe, &down, NONE, &collision))
	{
		return FALSE;
	}
	return TRUE;
}

/* close up, and the grenades: the plays a player makes, each started by
the fight's situation and the bot's random numbers, and the blow at the
reach the bot judges a blow's (bots_blow_ready: a person's judgement, now
and then too far, a whiff) with a weapon that strikes:
- a grenade, then shooting: a target newly fought at middle range (6 to 20
  units) whose shield is whole, now and then (the skill's grenade chance);
- a grenade, then in for a blow: a target 2 to 5.5 units off whose shield
  is up (the same chance, every six seconds at most);
- shooting, then in for a blow: the pistol on a target within 3 units,
  in once the shield is down; a weapon that only strikes (a flag, a ball),
  in at once.
debug.bot_player_grenades' plasma: a stick now and then, closer and often */
static void bots_bot_fight_close(struct bots_bot *bot, struct bots_tick *tick, struct bots_weapon_kind const *kind,
	real close, long reaction_ticks)
{
	struct bots_skill_definition const *skill = tick->skill;
	long target_unit_index = player_get(bot->target_player_index)->unit_index;
	struct object_datum *target_object = object_get(target_unit_index);
	real shield = target_object->object.shield_vitality;
	long now = tick->now;
	boolean reacted = now - bot->target_first_seen_tick >= reaction_ticks;
	boolean grenades = tick->unit->unit.grenade_counts[0] > 0 || tick->unit->unit.grenade_counts[1] > 0;
	boolean on_foot = tick->object->object.parent_object_index == NONE;
	boolean charging;
	boolean opener = FALSE;
	short combo = _bots_combo_none;

	if (now >= bot->combo_until_tick)
		bot->combo = _bots_combo_none;
	if (bot->smooth)
	{
		boolean sticking = !strcmp(config_string("debug.bot_player_grenades"), "plasma");
		real nearest = sticking ? 4.0f : 6.0f, furthest = sticking ? 18.0f : 22.0f;
		real chance = (sticking ? 0.6f : 0.15f) / TICKS_PER_SECOND;

		if (close > nearest && close < furthest && now >= bot->grenade_tick && grenades && reacted &&
			bots_random_real(bot) < chance)
		{
			short chosen = sticking && tick->unit->unit.grenade_counts[1] > 0 ? 1 :
				tick->unit->unit.grenade_counts[(long)tick->unit->unit.current_grenade_index] > 0 ?
					tick->unit->unit.current_grenade_index : (tick->unit->unit.grenade_counts[0] > 0 ? 0 : 1);
			real throw_yaw, throw_pitch;

			bots_grenade_aim(bot, tick, &target_object->object.bounding_sphere_center, chosen == 1,
				&throw_yaw, &throw_pitch);
			if (bots_grenade_clear(tick->player->unit_index, target_unit_index, &tick->eye, throw_yaw, throw_pitch))
			{
				tick->flags |= FLAG(_unit_control_throw_grenade_bit);
				tick->action->desired_grenade_index = chosen;
				bot->grenade_tick = now + (sticking ? TICKS_PER_SECOND * 5 / 2 : TICKS_PER_SECOND * 4);
			}
		}
	}
	else if (bot->combo == _bots_combo_none && reacted && on_foot)
	{
		/* (an opener: once a target, at middle range, its shield whole) */
		if (bot->opened_player_index != bot->target_player_index && close > 6.0f && close < 20.0f && shield > 0.9f &&
			grenades && now >= bot->grenade_tick)
		{
			bot->opened_player_index = bot->target_player_index;
			if (bots_random_real(bot) < skill->grenade_chance)
			{
				combo = _bots_combo_grenade_shoot;
				opener = TRUE;
			}
		}
		/* (in close, its shield up: a grenade and the blow) */
		else if (close > 2.0f && close < 5.5f && shield > 0.5f && grenades && now >= bot->combo_next_tick &&
			kind && kind->can_strike)
		{
			bot->combo_next_tick = now + TICKS_PER_SECOND * 6;
			if (bots_random_real(bot) < skill->grenade_chance)
				combo = _bots_combo_grenade_blow;
		}
		/* (the pistol's shot then the blow; a weapon that only strikes) */
		else if (kind && kind->can_strike && close < 3.0f &&
			(kind->strikes_only || (kind->family == _bots_family_pistol && shield <= 0.05f)))
		{
			combo = _bots_combo_shoot_blow;
		}
		/* (a grenade at middle range, now and then, as people throw them in
		a fight: a quarter of its skill's chance a second) */
		else if (close > 5.0f && close < 22.0f && grenades && now >= bot->grenade_tick &&
			bots_random_real(bot) < skill->grenade_chance * 0.25f / TICKS_PER_SECOND)
		{
			combo = _bots_combo_grenade_shoot;
		}
		if (combo != _bots_combo_none && combo != _bots_combo_shoot_blow)
		{
			/* (prefer plasma grenades for direct mid/close throws 3-10 wu and
			close grenade-blow combos; prefer frags for openers and bounces) */
			boolean want_plasma = combo == _bots_combo_grenade_blow || (!opener && close >= 3.0f && close <= 10.0f);
			short chosen = want_plasma ?
				(tick->unit->unit.grenade_counts[1] > 0 ? 1 : 0) :
				(tick->unit->unit.grenade_counts[0] > 0 ? 0 : 1);
			real throw_yaw, throw_pitch;

			bots_grenade_aim(bot, tick, &target_object->object.bounding_sphere_center, chosen == 1,
				&throw_yaw, &throw_pitch);
			if (!bots_grenade_clear(tick->player->unit_index, target_unit_index, &tick->eye, throw_yaw, throw_pitch))
				combo = _bots_combo_none;
			else
			{
				bot->combo = combo;
				bot->combo_until_tick = now + TICKS_PER_SECOND * 3 / 2;
				bots_globals.combos[combo]++;
				tick->flags |= FLAG(_unit_control_throw_grenade_bit);
				tick->flags &= ~FLAG(_unit_control_weapon_primary_trigger_bit);
				tick->action->desired_grenade_index = chosen;
				bot->grenade_tick = now + TICKS_PER_SECOND * 4;
				bots_turn(bot, bots_angle_difference(throw_yaw, bot->yaw), throw_pitch - bot->pitch,
					skill->turn_degrees_per_tick * BOTS_DEGREES, 14.0f, 1.0f, 0.0f, 0.0f);
			}
		}
		else if (combo == _bots_combo_shoot_blow)
		{
			bot->combo = combo;
			bot->combo_until_tick = now + TICKS_PER_SECOND * 3 / 2;
			bots_globals.combos[combo]++;
		}
	}
	/* the blow, at its reach as the bot judges it (further charging in) */
	charging = now < bot->combo_until_tick &&
		(bot->combo == _bots_combo_grenade_blow || bot->combo == _bots_combo_shoot_blow);
	if (kind && kind->can_strike && on_foot && now >= bot->melee_tick &&
		(bot->steady ? close < bots_strike_reach(target_object->object.bounding_sphere_radius, charging) :
			bots_blow_ready(bot, skill, bots_strike_reach(target_object->object.bounding_sphere_radius, charging), close,
				now)))
	{
		tick->flags |= FLAG(_unit_control_use_equipment_bit);
		tick->flags &= ~FLAG(_unit_control_weapon_primary_trigger_bit);
		bot->melee_tick = now + TICKS_PER_SECOND;
		/* (the next blow judged again) */
		bot->blow_player_index = NONE;
		bots_globals.blows++;
		if (bot->combo == _bots_combo_grenade_blow || bot->combo == _bots_combo_shoot_blow)
			bot->combo_until_tick = now;
	}
}

/* standing its ground to fire, as people do at range (measured: a fifth of
their shots fired standing still, hardly any crouched): now and then, at
range with a weapon that reaches (the sniper rifle, the pistol, the assault
rifle) while its target's aim is not on it (or is, from 15 units and more:
people trade shots there), it stops for half a second to a second and a
half, crouched for the while now and then (held, not let go and taken again:
no crouch flickering with its target's aim); its target's aim on it nearer,
or in close, it moves again */
static void bots_bot_plant(struct bots_bot *bot, struct bots_tick *tick, struct bots_weapon_kind const *kind,
	real close, boolean aimed)
{
	long now = tick->now;
	boolean reaches = kind && tick->object->object.parent_object_index == NONE &&
		(kind->family == _bots_family_sniper || kind->family == _bots_family_pistol ||
			kind->family == _bots_family_assault_rifle) &&
		close > kind->range * 0.6f && now >= bot->combo_until_tick && now >= bot->recharge_until_tick;
	/* (aimed at, it moves, unless far off: there people trade shots) */
	boolean dodge = aimed && close < 15.0f;

	if (bot->smooth)
		return;
	if (now < bot->plant_until_tick && (!reaches || dodge))
		bot->plant_until_tick = now;
	if (now >= bot->plant_until_tick && now >= bot->plant_next_tick && reaches && !dodge)
	{
		bot->plant_next_tick = now + (long)(bots_random_seconds(bot, 1.6f, 0.4f, 0.8f, 4.0f) * TICKS_PER_SECOND);
		if (bots_random_real(bot) < 0.6f)
		{
			bot->plant_until_tick = now + (long)(bots_random_seconds(bot, 0.9f, 0.35f, 0.5f, 1.6f) * TICKS_PER_SECOND);
			bot->plant_crouch = bots_random_real(bot) < 0.2f;
			if (bot->plant_crouch)
				bots_globals.crouches++;
		}
	}
	tick->planted = now < bot->plant_until_tick;
	tick->crouching = tick->planted && bot->plant_crouch;
	if (tick->crouching)
		tick->flags |= FLAG(_unit_control_crouch_modifier_bit);
}

/* fighting the target seen in the last half second: aim (turning at its
speed, leading, an error that settles), fire, a grenade, a blow, strafing,
a crouch */
static void bots_bot_fight(struct bots_bot *bot, struct bots_tick *tick)
{
	struct bots_skill_definition const *skill = tick->skill;
	struct player_datum *target_player = player_get(bot->target_player_index);
	struct object_datum *target_object = object_get(target_player->unit_index);
	real_point3d aim_point = target_object->object.bounding_sphere_center;
	long reaction_ticks = bot->reaction_ticks;
	long now = tick->now;
	real desired_yaw, desired_pitch, dx, dy, dz, horizontal, turn, yaw_off, pitch_off, cone;
	real target_yaw, target_pitch, cross_yaw = 0.0f, cross_pitch = 0.0f, crossing, seen_yaw, seen_pitch;
	/* (out of sight since its last look: the target where the bot last saw
	it, gone on as it was going) */
	boolean unseen = !bot->steady && now - bot->target_seen_tick > 3;
	real_vector3d middle;
	boolean new_target = bot->target_aim_tick != now - 1 || bot->target_first_seen_tick == now;
	short part;
	struct bots_weapon_kind const *kind = tick->weapon_index != NONE ?
		bots_weapon_kind(weapon_get(tick->weapon_index)->definition_index) : NULL;
	struct unit_datum *target_unit = unit_get(target_player->unit_index);
	real close;
	boolean aimed;
	short family = tick->weapon_index != NONE ?
		bots_weapon_kind(weapon_get(tick->weapon_index)->definition_index)->family : (short)_bots_family_other;
	struct bots_camo_sight camo;
	real blur = 1.0f;
	boolean throwing_grenade = tick->unit->unit.grenade_throw_state == _unit_grenade_throw_wind_up ||
		tick->unit->unit.grenade_throw_state == _unit_grenade_throw_in_hand;

	tick->fighting = TRUE;
	bots_tick_eye(tick);
	/* (the target's middle from its place, kept to aim at where it was
	seen) */
	middle.i = target_object->object.bounding_sphere_center.x - target_object->object.position.x;
	middle.j = target_object->object.bounding_sphere_center.y - target_object->object.position.y;
	middle.k = target_object->object.bounding_sphere_center.z - target_object->object.position.z;
	if (unseen)
	{
		real gone = (real)MIN(now - bot->target_seen_tick, TICKS_PER_SECOND);

		aim_point.x = bot->target_last_position.x + middle.i + bot->seen_velocity.i * gone;
		aim_point.y = bot->target_last_position.y + middle.j + bot->seen_velocity.j * gone;
		aim_point.z = bot->target_last_position.z + middle.k + bot->seen_velocity.k * gone;
	}
	/* (a camouflaged target: the aim blurred, bots_camo_blur) */
	if (bots_camo_sight_get(bot, skill, &tick->eye, target_player->unit_index, now,
		now - bot->hurt_tick < TICKS_PER_SECOND * 2, &camo))
	{
		blur = bots_camo_blur(&camo);
		bot->tally_camo_state = bots_camo_state(&camo);
	}
	if (new_target)
		bot->aimed_since_tick = NONE;
	tick->target_distance = bots_distance3d(&tick->eye, &aim_point);
	bot->tally_band = bots_camo_band(tick->target_distance);
	/* (how near its middle is, for a blow; whether it aims at the bot: its
	aim passing within half a unit of the bot's middle, more far off) */
	close = bots_distance3d(&tick->eye, &target_object->object.bounding_sphere_center);
	{
		real_point3d eye;

		unit_get_head_position(target_player->unit_index, &eye);
		aimed = bots_aimed_at(&eye, &target_unit->unit.aiming_vector, &tick->object->object.bounding_sphere_center,
			0.5f + close * 0.03f);
	}
	/* (standing its ground to fire at range, now and then crouched) */
	bots_bot_plant(bot, tick, kind, close, aimed);
	/* (occasional quick crouch-ducks during Pistol/Sniper duels when aimed at
	to throw off headshots, held briefly with a cooldown so there is no flicker) */
	if (!bot->smooth && tick->vehicle_index == NONE && !tick->planted && now >= bot->recharge_until_tick)
	{
		if (now < bot->duck_until_tick)
		{
			tick->crouching = TRUE;
			tick->flags |= FLAG(_unit_control_crouch_modifier_bit);
		}
		else if (aimed && close > 4.0f && close < 32.0f && now >= bot->duck_next_tick &&
			(family == _bots_family_pistol || family == _bots_family_sniper))
		{
			short skill_level = (short)PIN((long)(skill - bots_skills), 0, NUMBER_OF_BOTS_SKILLS - 1);
			real duck_chance = 0.16f + 0.09f * (real)skill_level;

			bot->duck_next_tick = now + (long)((1.2f + 1.6f * bots_random_real(bot)) * TICKS_PER_SECOND);
			if (bots_random_real(bot) < duck_chance)
			{
				bot->duck_until_tick = now + (long)((0.18f + 0.16f * bots_random_real(bot)) * TICKS_PER_SECOND);
				tick->crouching = TRUE;
				tick->flags |= FLAG(_unit_control_crouch_modifier_bit);
				bots_globals.crouches++;
			}
		}
	}
	/* (the target's motion as the bot has taken it in: use the parent vehicle's
	velocity when the target is riding/driving so shots lead moving vehicles) */
	{
		struct object_datum *target_parent = target_object->object.parent_object_index != NONE ?
			object_try_and_get(target_object->object.parent_object_index) : NULL;
		real_vector3d const *target_velocity = target_parent ?
			&target_parent->object.translational_velocity : &target_object->object.translational_velocity;

		bots_aim_target_motion(bot, skill, target_velocity, now, new_target);
	}
	/* (where its weapon is best aimed: the head, the feet, the body;
	debug.bot_player's goes for the head always) */
	part = bots_aim_point_kind(family, target_object->object.shield_vitality,
		target_object->object.parent_object_index != NONE, bot->steady || bots_aim_head_wanted(bot, skill, now, new_target));
	if (part == _bots_aim_head && !unseen)
		unit_get_head_position(target_player->unit_index, &aim_point);
	/* (the body: a tenth of a unit over its middle, the chest, where people
	aim: measured, their aim at 10 to 20 units a tenth of a unit over the
	bots' on its middle) */
	else if (part == _bots_aim_body && target_object->object.parent_object_index == NONE)
		aim_point.z += 0.1f;
	else if (part == _bots_aim_feet)
	{
		aim_point.x -= middle.i;
		aim_point.y -= middle.j;
		aim_point.z -= middle.k - 0.05f;
	}
	/* (leading a moving target by the projectile's flight) */
	if (tick->weapon_index != NONE && skill->lead > 0.0f)
	{
		real speed = bots_projectile_speed(tick->weapon_index);

		if (speed > 0.01f)
		{
			struct biped_datum *target_biped = biped_try_and_get(target_player->unit_index);
			real ticks = MIN(tick->target_distance / speed, 30.0f);
			real vertical_scale = target_biped && TEST_FLAG(target_biped->biped.flags, _biped_airborne_bit) ? 0.65f : 1.0f;

			aim_point.x += bot->seen_velocity.i * ticks * skill->lead;
			aim_point.y += bot->seen_velocity.j * ticks * skill->lead;
			aim_point.z += bot->seen_velocity.k * ticks * skill->lead * vertical_scale;
		}
	}
	aim_point.x += bot->motion_drift.i;
	aim_point.y += bot->motion_drift.j;
	aim_point.z += bot->motion_drift.k;
	dx = aim_point.x - tick->eye.x;
	dy = aim_point.y - tick->eye.y;
	dz = aim_point.z - tick->eye.z;
	horizontal = (real)sqrt(dx * dx + dy * dy);
	/* how fast the target crosses its view (radians a second), as much
	and as fast as its hand follows (a faster target is trailed) */
	target_yaw = (real)atan2(dy, dx);
	target_pitch = (real)atan2(dz, horizontal);
	if (bot->target_aim_tick == now - 1)
	{
		real gain = bot->steady ? 1.0f : skill->track_gain, most = bot->steady ? 6.0f : skill->track_most;

		cross_yaw = PIN(bots_angle_difference(target_yaw, bot->target_yaw) * TICKS_PER_SECOND * gain, -most, most);
		cross_pitch = PIN((target_pitch - bot->target_pitch) * TICKS_PER_SECOND * gain, -most, most);
	}
	bot->target_yaw = target_yaw;
	bot->target_pitch = target_pitch;
	bot->target_aim_tick = now;
	crossing = (real)sqrt(cross_yaw * cross_yaw + cross_pitch * cross_pitch);
	/* the aim error settles while the target stays in sight, but not its
	wander, which its own moves make larger (walking, a jump), and the
	target's crossing of its view, and its distance past 30 units (a small
	mark: people's aim is a third worse at 35 units than at 20) */
	{
		real_vector3d const *own = tick->vehicle_index != NONE ?
			&object_get(tick->vehicle_index)->object.translational_velocity : &tick->object->object.translational_velocity;
		struct biped_datum *biped = biped_try_and_get(tick->player->unit_index);
		real disturbance = (1.0f + (real)sqrt(own->i * own->i + own->j * own->j) * 3.0f +
			(biped && TEST_FLAG(biped->biped.flags, _biped_airborne_bit) ? 1.5f : 0.0f)) * (tick->crouching ? 0.75f : 1.0f) *
			(1.0f + MAX(tick->target_distance - 30.0f, 0.0f) / 40.0f);

		bots_aim_settle(bot, skill, disturbance, blur, bot->steady ? 0.0f : crossing);
	}
	/* where the bot sees the target: behind it by the hand's lag, as a
	person's aim trails a target crossing the view (debug.bot_player's
	steady hand none) */
	seen_yaw = target_yaw - (bot->steady ? 0.0f : cross_yaw * skill->track_lag_seconds);
	seen_pitch = target_pitch - (bot->steady ? 0.0f : cross_pitch * skill->track_lag_seconds);
	desired_yaw = seen_yaw + bot->aim_error_yaw + bot->wander_yaw;
	desired_pitch = seen_pitch + bot->aim_error_pitch + bot->wander_pitch;
	turn = skill->turn_degrees_per_tick * BOTS_DEGREES;
	yaw_off = bots_angle_difference(desired_yaw, bot->yaw);
	pitch_off = desired_pitch - bot->pitch;
	/* (while winding up a grenade throw, steer aim to the ballistic loft
	arc so the grenade leaves along the leaded trajectory on release) */
	if (throwing_grenade)
	{
		real throw_yaw, throw_pitch;

		bots_grenade_aim(bot, tick, &target_object->object.bounding_sphere_center,
			tick->unit->unit.current_grenade_index == 1, &throw_yaw, &throw_pitch);
		bots_turn(bot, bots_angle_difference(throw_yaw + bot->aim_error_yaw * 0.5f, bot->yaw),
			throw_pitch + bot->aim_error_pitch * 0.4f - bot->pitch, turn, 14.0f, 1.0f, 0.0f, 0.0f);
	}
	/* (a player's hand on a target, its skill's: a flick that ends off the
	mark and corrections after it (bots_aim_plan), then quick, following
	it as it moves; debug.bot_player's a steady one, about a quarter second
	to settle) */
	else if (bot->steady)
		bots_turn(bot, yaw_off, pitch_off, turn, 14.0f, 1.0f, cross_yaw, cross_pitch);
	else
	{
		if (new_target)
			bot->plan_tick = now;
		bots_aim_plan(bot, skill, yaw_off, pitch_off, now);
		bots_turn(bot, yaw_off + bot->plan_yaw, pitch_off + bot->plan_pitch, turn, skill->aim_frequency,
			skill->aim_damping, cross_yaw, cross_pitch);
	}

	/* scoping (desired_zoom_level): sniper rifle (> 10 wu) and Magnum pistol
	(> 14 wu) scaled with bot skill, only when reacted, roughly facing the
	target, and not recently descoped or mid-combo */
	if (tick->weapon_index != NONE && !throwing_grenade)
	{
		short zoom_levels = weapon_definition_get(weapon_get(tick->weapon_index)->definition_index)->weapon.zoom_level_count;

		if (zoom_levels > 0)
		{
			if (bot->smooth && family == _bots_family_sniper && tick->target_distance > 6.0f)
			{
				short zoom = tick->target_distance > 30.0f ? 1 : 0;

				tick->action->desired_zoom_level = MIN(zoom, (short)(zoom_levels - 1));
			}
			else if (!bot->smooth && tick->vehicle_index == NONE && !unseen &&
				now - bot->target_first_seen_tick >= reaction_ticks && now >= bot->combo_until_tick &&
				now - bot->hurt_tick >= TICKS_PER_SECOND * 2 / 3 &&
				(real)fabs(bots_angle_difference(seen_yaw, bot->yaw)) < 25.0f * BOTS_DEGREES)
			{
				short skill_level = (short)PIN((long)(skill - bots_skills), 0, NUMBER_OF_BOTS_SKILLS - 1);

				if (family == _bots_family_sniper)
				{
					real min_dist = skill_level == _bots_skill_easy ? 16.0f :
						skill_level == _bots_skill_normal ? 12.0f : 10.0f;
					real far_dist = skill_level == _bots_skill_easy ? 36.0f :
						skill_level == _bots_skill_normal ? 32.0f : 28.0f;

					if (tick->target_distance > min_dist)
					{
						short zoom = tick->target_distance > far_dist && zoom_levels > 1 ? 1 : 0;

						tick->action->desired_zoom_level = MIN(zoom, (short)(zoom_levels - 1));
					}
				}
				else if (family == _bots_family_pistol)
				{
					real min_dist = skill_level == _bots_skill_easy ? 24.0f :
						skill_level == _bots_skill_normal ? 18.0f :
						skill_level == _bots_skill_heroic ? 15.0f : 14.0f;

					if (tick->target_distance > min_dist)
						tick->action->desired_zoom_level = 0;
				}
			}
		}
	}

	/* fire: once it has reacted, while its aim is on the target as it sees
	it (behind a target crossing its view by its hand's lag), within its
	size at that distance (going for the head, about the head and
	shoulders, as a player fires when the reticle is near the head) */
	yaw_off = (real)fabs(bots_angle_difference(seen_yaw, bot->yaw));
	pitch_off = (real)fabs(seen_pitch - bot->pitch);
	cone = (real)atan((part == _bots_aim_head ? 0.3f : 0.35f) / MAX(tick->target_distance, 0.5f)) * skill->fire_cone +
		0.004f;
	/* (a weapon fired a shot a press, as a player fires a precise one: a
	tighter cone, the aim let settle on the mark) */
	if (tick->weapon_index != NONE && bots_weapon_tap_ticks(tick->weapon_index) > 0)
		cone *= 0.7f;
	bot->tally_head = FALSE;
	if (!throwing_grenade && now - bot->target_first_seen_tick >= reaction_ticks && now - bot->target_seen_tick <= 3 &&
		tick->weapon_index != NONE &&
		((yaw_off < cone && pitch_off < cone * 1.5f) ||
			/* (the sniper rifle, now and then, as the flick crosses near
			the target: early) */
			(family == _bots_family_sniper && !bot->steady && yaw_off < cone * 3.0f && pitch_off < cone * 4.5f &&
				bots_random_real(bot) < skill->early_shot_chance / TICKS_PER_SECOND)))
	{
		boolean safe_to_fire = TRUE;

		/* (never blast explosive weapons within blast radius < 4.5 wu of the
		target or a blocking obstacle along the shot ray; Scorpion tank cannon
		safety is handled in bots_bot_drive so its coaxial MG still fires) */
		if (family == _bots_family_explosive && tick->vehicle_kind != _bots_vehicle_tank)
		{
			long ignore_index = tick->vehicle_index != NONE ? tick->vehicle_index : tick->player->unit_index;

			if (tick->target_distance < 4.5f ||
				!bots_explosive_clear(ignore_index, &tick->eye, bot->yaw, bot->pitch, 4.5f))
			{
				safe_to_fire = FALSE;
			}
		}
		/* (a Warthog passenger can only fire within its seat's yaw arc: verify
		the unit's actual clamped aiming_vector is near the target) */
		if (safe_to_fire && tick->vehicle_part == _bots_seat_passenger)
		{
			real actual_yaw = (real)atan2(tick->unit->unit.aiming_vector.j, tick->unit->unit.aiming_vector.i);

			if ((real)fabs(bots_angle_difference(seen_yaw, actual_yaw)) > cone * 2.5f + 0.15f)
				safe_to_fire = FALSE;
		}
		if (safe_to_fire)
		{
			short tap_ticks = bots_weapon_tap_ticks(tick->weapon_index);
			boolean pistol_tap = FALSE;

			/* Halo CE Magnum does not set _weapon_trigger_latched_bit and
			blooms heavily if held full-auto: tap-fire (~7-8 ticks) beyond
			close range so spread resets between shots, rapid fire up close */
			if (family == _bots_family_pistol && tap_ticks == 0 && tick->target_distance > 7.0f)
			{
				tap_ticks = 8;
				pistol_tap = TRUE;
			}
			if (tap_ticks > 0)
			{
				/* (a press a shot, released between: as fast as the weapon fires,
				a little slower for the less skilled) */
				if (now >= bot->burst_until_tick)
				{
					tick->flags |= FLAG(_unit_control_weapon_primary_trigger_bit);
					bot->burst_until_tick = now + tap_ticks + (long)(bots_random(bot) % (1 + skill->pause_ticks / 3));
					bot->tap_release_tick = now + (pistol_tap ? 2 : MIN(BOTS_PRESS_TICKS, tap_ticks - 1));
					/* (the aim's tally: the sniper's round with its aim on the
					head, a tenth of a unit across) */
					if (family == _bots_family_sniper)
					{
						real_point3d head;
						real head_yaw, head_pitch, reach;

						unit_get_head_position(target_player->unit_index, &head);
						head_yaw = (real)atan2(head.y - tick->eye.y, head.x - tick->eye.x);
						head_pitch = (real)atan2(head.z - tick->eye.z, bots_distance2d(&head, &tick->eye));
						reach = (real)atan(0.1f / MAX(bots_distance3d(&head, &tick->eye), 0.5f));
						bot->tally_head = (real)fabs(bots_angle_difference(head_yaw, bot->yaw)) < reach &&
							(real)fabs(head_pitch - bot->pitch) < reach;
					}
				}
				/* (the click held a moment, released before the next) */
				else if (now < bot->tap_release_tick)
					tick->flags |= FLAG(_unit_control_weapon_primary_trigger_bit);
			}
			else if (now < bot->burst_until_tick)
				tick->flags |= FLAG(_unit_control_weapon_primary_trigger_bit);
			else if (now >= bot->pause_until_tick)
			{
				/* (bursts, with pauses between) */
				bot->burst_until_tick = now + skill->burst_ticks + (long)(bots_random(bot) % 4);
				bot->pause_until_tick = bot->burst_until_tick + skill->pause_ticks + (long)(bots_random(bot) % 4);
				tick->flags |= FLAG(_unit_control_weapon_primary_trigger_bit);
			}
		}
	}
	/* the plays close up, and the blow */
	bots_bot_fight_close(bot, tick, kind, close, reaction_ticks);
	/* strafing: one way and the other, about every second while the target
	does not aim at the bot, the other way once it reacts to its aim; nearer
	or further to keep its weapon's distance (backing away from one too
	close, and with its shield low), straight in for a blow; standing its
	ground to fire, or crouched there */
	if (bots_strafe(bot, skill, aimed, now) && !bot->smooth)
		bots_globals.dodges++;
	/* (no one aiming at it: its team's side, away from a teammate close by
	or round the enemy from a teammate on it too, kept longer, the other
	side cut short) */
	if (!aimed && !bot->smooth)
	{
		real side = bots_tactics_strafe_side(bot->index, bot->target_player_index, &tick->position,
			&target_object->object.position);

		if (side != 0.0f && bot->strafe_sign != side && bot->strafe_until_tick > now + TICKS_PER_SECOND / 3)
			bot->strafe_until_tick = now + TICKS_PER_SECOND / 3;
	}
	{
		real to_target = (real)atan2(dy, dx);
		real range = bots_weapon_range(tick->weapon_index);
		real forward = 0.0f;
		real side = bot->strafe_sign;

		/* (optimal engagement range per weapon family: hold medium range with
		Pistol/Sniper, push close with Shotgun/AR/Melee, keep blast standoff
		with Rocket/Fuel Rod) */
		if (kind && kind->range <= 3.0f)
		{
			if (tick->target_distance > 3.5f)
				forward = 1.0f;
			else if (tick->target_distance > 2.2f)
				forward = 0.5f;
			side *= 0.65f;
		}
		else if (family == _bots_family_assault_rifle)
		{
			if (tick->target_distance > 6.5f)
				forward = 0.9f;
			else if (tick->target_distance > 4.0f && target_object->object.shield_vitality < 0.3f)
				forward = 0.45f;
			else if (tick->target_distance < 2.0f)
				forward = -0.4f;
		}
		else if (family == _bots_family_pistol)
		{
			if (tick->target_distance > 22.0f)
				forward = 0.7f;
			else if (tick->target_distance < 8.0f && target_object->object.shield_vitality > 0.05f)
				forward = -0.65f;
		}
		else if (family == _bots_family_sniper)
		{
			if (tick->target_distance > 36.0f)
				forward = 0.5f;
			else if (tick->target_distance < 14.0f)
				forward = -0.8f;
		}
		else if (family == _bots_family_explosive)
		{
			if (tick->target_distance < 6.5f)
				forward = -0.9f;
			else if (tick->target_distance > 22.0f)
				forward = 0.7f;
		}
		else
		{
			if (tick->target_distance > range * 1.3f)
				forward = 0.8f;
			else if (tick->target_distance < range * 0.6f)
				forward = -0.6f;
		}
		/* (enemy shield popped up close: press in for the melee finish) */
		if (!bot->smooth && kind && kind->can_strike && family != _bots_family_explosive &&
			family != _bots_family_sniper && close < 5.0f && target_object->object.shield_vitality <= 0.05f)
		{
			forward = 0.95f;
			side *= 0.4f;
		}
		/* (its shield low and no kill near: backing away as it fights) */
		if (!bot->smooth && tick->object->object.shield_vitality < 0.3f && game_engine_has_shield(bot->player_index) &&
			target_object->object.shield_vitality > 0.25f)
		{
			forward = -0.85f;
			side *= 0.7f;
		}
		if (now < bot->combo_until_tick &&
			(bot->combo == _bots_combo_grenade_blow || bot->combo == _bots_combo_shoot_blow))
		{
			forward = 1.0f;
			side *= 0.3f;
		}
		tick->move_direction = (real)atan2((real)sin(to_target) * forward + (real)sin(to_target + BOTS_PI * 0.5f) * side,
			(real)cos(to_target) * forward + (real)cos(to_target + BOTS_PI * 0.5f) * side);
		/* (wall and ledge-aware strafing: check a short step along
		move_direction and flip strafe_sign rather than grinding into walls
		or stepping off base ledges) */
		if (!bot->smooth && tick->vehicle_index == NONE && !tick->planted && (forward != 0.0f || side != 0.0f) &&
			!bots_strafe_step_safe(tick->player->unit_index, &tick->position, tick->move_direction))
		{
			real alt_dir = (real)atan2((real)sin(to_target) * forward - (real)sin(to_target + BOTS_PI * 0.5f) * side,
				(real)cos(to_target) * forward - (real)cos(to_target + BOTS_PI * 0.5f) * side);

			if (side != 0.0f && bots_strafe_step_safe(tick->player->unit_index, &tick->position, alt_dir))
			{
				bot->strafe_sign = -bot->strafe_sign;
				if (bot->strafe_until_tick < now + TICKS_PER_SECOND / 2)
					bot->strafe_until_tick = now + TICKS_PER_SECOND / 2;
				tick->move_direction = alt_dir;
			}
			else if (side != 0.0f && forward != 0.0f)
			{
				real pure_flip = to_target - BOTS_PI * 0.5f * (side > 0.0f ? 1.0f : -1.0f);
				real pure_same = to_target + BOTS_PI * 0.5f * (side > 0.0f ? 1.0f : -1.0f);

				if (bots_strafe_step_safe(tick->player->unit_index, &tick->position, pure_flip))
				{
					bot->strafe_sign = -bot->strafe_sign;
					if (bot->strafe_until_tick < now + TICKS_PER_SECOND / 2)
						bot->strafe_until_tick = now + TICKS_PER_SECOND / 2;
					tick->move_direction = pure_flip;
				}
				else if (bots_strafe_step_safe(tick->player->unit_index, &tick->position, pure_same))
					tick->move_direction = pure_same;
			}
		}
		tick->moving = !tick->planted;
		tick->throttle_scale = 1.0f;
	}
}

/* a camouflaged enemy the bot fought and lost (unseen for half a second to
four seconds) firing at it still (its weapon fired in the last second, the
bot hurt in it): it fires back where the shots come from, as a player
sprays at a shimmer. It takes the shots' way at each shot (the shooter's
place then, off by up to a tenth of the distance either way: a tracer's
way, a muzzle's flash), turns its hand to it with its aim blurred three
times (bots_aim_settle), and fires in bursts while near it, strafing. TRUE
while it does */
static boolean bots_bot_fire_back(struct bots_bot *bot, struct bots_tick *tick)
{
	struct bots_skill_definition const *skill = tick->skill;
	struct player_datum *target_player;
	struct object_datum *target_object;
	long now = tick->now, weapon_index, fired_tick;
	real dx, dy, dz, horizontal, distance, yaw_off, pitch_off, cone;
	real_point3d const *eye;

	if (bot->smooth || bot->target_player_index == NONE || tick->weapon_index == NONE ||
		tick->vehicle_index != NONE || now - bot->target_seen_tick <= TICKS_PER_SECOND / 2 ||
		now - bot->target_seen_tick > TICKS_PER_SECOND * 4 || now - bot->hurt_tick > TICKS_PER_SECOND ||
		bots_weapon_empty(tick->weapon_index) || bots_objectives_carrying(bot->player_index))
	{
		return FALSE;
	}
	target_player = player_try_and_get(bot->target_player_index);
	if (!target_player || target_player->unit_index == NONE)
		return FALSE;
	target_object = object_get(target_player->unit_index);
	if (unit_get(target_player->unit_index)->unit.active_camouflage <= 0.0f ||
		target_object->object.parent_object_index != NONE ||
		TEST_FLAG(target_object->object.damage_flags, _object_dead_bit))
	{
		return FALSE;
	}
	weapon_index = bots_current_weapon(unit_get(target_player->unit_index));
	if (weapon_index == NONE)
		return FALSE;
	fired_tick = weapon_get(weapon_index)->weapon.game_time_last_fired;
	if (now - fired_tick < 0 || now - fired_tick > TICKS_PER_SECOND)
		return FALSE;
	eye = bots_tick_eye(tick);
	if (fired_tick != bot->shots_heard_tick)
	{
		real off = bots_distance3d(eye, &target_object->object.bounding_sphere_center) * 0.1f;

		bot->shots_heard_tick = fired_tick;
		bot->shots_point = target_object->object.bounding_sphere_center;
		bot->shots_point.x += bots_random_signed(bot) * off;
		bot->shots_point.y += bots_random_signed(bot) * off;
		bot->shots_point.z += bots_random_signed(bot) * off * 0.3f;
		bots_globals.camo_fire_backs++;
	}
	dx = bot->shots_point.x - eye->x;
	dy = bot->shots_point.y - eye->y;
	dz = bot->shots_point.z - eye->z;
	horizontal = (real)sqrt(dx * dx + dy * dy);
	distance = (real)sqrt(dx * dx + dy * dy + dz * dz);
	bots_aim_settle(bot, skill, 1.0f, 3.0f, 0.0f);
	yaw_off = bots_angle_difference((real)atan2(dy, dx) + bot->aim_error_yaw + bot->wander_yaw, bot->yaw);
	pitch_off = (real)atan2(dz, horizontal) + bot->aim_error_pitch + bot->wander_pitch - bot->pitch;
	bots_turn(bot, yaw_off, pitch_off, skill->turn_degrees_per_tick * BOTS_DEGREES, skill->aim_frequency,
		skill->aim_damping, 0.0f, 0.0f);
	/* (fired while the aim is about the shots' way: a man's width either
	side, as one sprays at a place) */
	yaw_off = (real)fabs(bots_angle_difference((real)atan2(dy, dx), bot->yaw));
	pitch_off = (real)fabs((real)atan2(dz, horizontal) - bot->pitch);
	cone = (real)atan(0.7f / MAX(distance, 0.5f)) * skill->fire_cone + 0.01f;
	if (yaw_off < cone && pitch_off < cone * 1.5f &&
		(bots_weapon_kind(weapon_get(tick->weapon_index)->definition_index)->family != _bots_family_explosive ||
			(distance >= 4.5f && bots_explosive_clear(tick->player->unit_index, eye, bot->yaw, bot->pitch, 4.5f))))
	{
		short tap_ticks = bots_weapon_tap_ticks(tick->weapon_index);

		if (tap_ticks > 0)
		{
			if (now >= bot->burst_until_tick)
			{
				tick->flags |= FLAG(_unit_control_weapon_primary_trigger_bit);
				bot->burst_until_tick = now + tap_ticks + skill->pause_ticks;
				bot->tap_release_tick = now + MIN(BOTS_PRESS_TICKS, tap_ticks - 1);
			}
			else if (now < bot->tap_release_tick)
				tick->flags |= FLAG(_unit_control_weapon_primary_trigger_bit);
		}
		else if (now < bot->burst_until_tick)
			tick->flags |= FLAG(_unit_control_weapon_primary_trigger_bit);
		else if (now >= bot->pause_until_tick)
		{
			bot->burst_until_tick = now + skill->burst_ticks;
			bot->pause_until_tick = bot->burst_until_tick + skill->pause_ticks * 2;
			tick->flags |= FLAG(_unit_control_weapon_primary_trigger_bit);
		}
	}
	bots_strafe(bot, skill, FALSE, now);
	tick->fighting = TRUE;
	tick->target_distance = distance;
	tick->moving = TRUE;
	tick->move_direction = (real)atan2(dy, dx) + BOTS_PI * 0.5f * bot->strafe_sign;
	tick->throttle_scale = 1.0f;
	return TRUE;
}

/* (a Glassed game with its Covenant on, glassed_ai.c) with no player in
sight: the Covenant's unit it sees as it sees a player (within its skill's
sight, in its view unless close by or it was hurt, a line of sight to it;
the one it fights a little further and kept before others), on foot with a
weapon to fire, fought as a player fights one it sees: taken in after its
reaction, its aim's error from the first look settling (bots_aim_settle),
fired at in bursts while the aim is on it, strafing. Looked for every
sixth tick. Nothing here takes a random number while no unit is in sight,
so a game without the Covenant plays as before. TRUE while it fights */
static boolean bots_bot_fight_covenant(struct bots_bot *bot, struct bots_tick *tick)
{
	struct bots_skill_definition const *skill = tick->skill;
	long const *units;
	short count = glassed_ai_covenant_units(&units);
	long now = tick->now;
	struct object_datum *target;
	real dx, dy, dz, horizontal, distance, yaw_off, pitch_off, cone;
	real_point3d const *eye;

	if (count == 0 || bot->smooth || tick->weapon_index == NONE || tick->vehicle_index != NONE ||
		bots_weapon_empty(tick->weapon_index) || bots_objectives_carrying(bot->player_index) ||
		(bot->target_player_index != NONE && now - bot->target_seen_tick <= TICKS_PER_SECOND / 2))
	{
		bot->covenant_unit_index = NONE;
		return FALSE;
	}
	eye = bots_tick_eye(tick);
	if (now >= bot->covenant_look_tick)
	{
		boolean hurt = now - bot->hurt_tick < TICKS_PER_SECOND * 2;
		real half_view = 0.5f * skill->field_of_view_degrees * BOTS_DEGREES;
		long best = NONE;
		real best_score = 0.0f;
		short index;

		bot->covenant_look_tick = now + 6;
		for (index = 0; index < count; index++)
		{
			struct unit_datum *unit = (struct unit_datum *)object_try_and_get_and_verify_type(units[index],
				_object_mask_biped);
			boolean fought = units[index] == bot->covenant_unit_index;
			real_point3d point;
			real bearing, score;

			if (!unit || !glassed_ai_bot_may_fight(TRUE, TEST_FLAG(unit->object.damage_flags, _object_dead_bit),
				unit->unit.player_index, unit->object.owner_team_index,
				glassed_ai_marines_turned_on(bot->player_index)))
			{
				continue;
			}
			point = unit->object.bounding_sphere_center;
			distance = bots_distance3d(eye, &point);
			if (distance > skill->sight_distance * (fought ? 1.25f : 1.0f))
				continue;
			bearing = (real)fabs(bots_angle_difference((real)atan2(point.y - eye->y, point.x - eye->x), bot->yaw));
			if (bearing > half_view && distance > 3.0f && !hurt && !fought)
				continue;
			score = distance + bearing * 4.0f - (fought ? 6.0f : 0.0f);
			if ((best != NONE && score >= best_score) ||
				!bots_line_of_sight(tick->player->unit_index, eye, &point, units[index]))
			{
				continue;
			}
			best = units[index];
			best_score = score;
		}
		if (best != NONE)
		{
			/* (a new one: the aim's error as it first turns to it) */
			if (best != bot->covenant_unit_index || now - bot->covenant_seen_tick > TICKS_PER_SECOND * 2)
			{
				real error = skill->aim_error_degrees * BOTS_DEGREES;

				bot->covenant_first_seen_tick = now;
				bot->covenant_reaction_ticks = bots_reaction_ticks(bot, skill);
				bot->aim_error_yaw = bots_random_signed(bot) * error;
				bot->aim_error_pitch = bots_random_signed(bot) * error * 0.6f;
			}
			bot->covenant_unit_index = best;
			bot->covenant_seen_tick = now;
		}
	}
	if (bot->covenant_unit_index == NONE || now - bot->covenant_seen_tick > TICKS_PER_SECOND / 2 ||
		now - bot->covenant_first_seen_tick < bot->covenant_reaction_ticks)
	{
		return FALSE;
	}
	target = object_try_and_get_and_verify_type(bot->covenant_unit_index, _object_mask_biped);
	if (!target || TEST_FLAG(target->object.damage_flags, _object_dead_bit))
	{
		bot->covenant_unit_index = NONE;
		return FALSE;
	}
	dx = target->object.bounding_sphere_center.x - eye->x;
	dy = target->object.bounding_sphere_center.y - eye->y;
	dz = target->object.bounding_sphere_center.z - eye->z;
	horizontal = (real)sqrt(dx * dx + dy * dy);
	distance = (real)sqrt(dx * dx + dy * dy + dz * dz);
	bots_aim_settle(bot, skill, 1.0f, 1.0f, 0.0f);
	yaw_off = bots_angle_difference((real)atan2(dy, dx) + bot->aim_error_yaw + bot->wander_yaw, bot->yaw);
	pitch_off = (real)atan2(dz, horizontal) + bot->aim_error_pitch + bot->wander_pitch - bot->pitch;
	bots_turn(bot, yaw_off, pitch_off, skill->turn_degrees_per_tick * BOTS_DEGREES, skill->aim_frequency,
		skill->aim_damping, 0.0f, 0.0f);
	/* (fired while the aim is on it: its body's width either side) */
	yaw_off = (real)fabs(bots_angle_difference((real)atan2(dy, dx), bot->yaw));
	pitch_off = (real)fabs((real)atan2(dz, horizontal) - bot->pitch);
	cone = (real)atan(MAX(target->object.bounding_sphere_radius, 0.3f) / MAX(distance, 0.5f)) * skill->fire_cone + 0.01f;
	if (yaw_off < cone && pitch_off < cone * 1.5f &&
		(bots_weapon_kind(weapon_get(tick->weapon_index)->definition_index)->family != _bots_family_explosive ||
			(distance >= 4.5f && bots_explosive_clear(tick->player->unit_index, eye, bot->yaw, bot->pitch, 4.5f))))
	{
		short tap_ticks = bots_weapon_tap_ticks(tick->weapon_index);

		if (tap_ticks > 0)
		{
			if (now >= bot->burst_until_tick)
			{
				tick->flags |= FLAG(_unit_control_weapon_primary_trigger_bit);
				bot->burst_until_tick = now + tap_ticks + skill->pause_ticks;
				bot->tap_release_tick = now + MIN(BOTS_PRESS_TICKS, tap_ticks - 1);
			}
			else if (now < bot->tap_release_tick)
				tick->flags |= FLAG(_unit_control_weapon_primary_trigger_bit);
		}
		else if (now < bot->burst_until_tick)
			tick->flags |= FLAG(_unit_control_weapon_primary_trigger_bit);
		else if (now >= bot->pause_until_tick)
		{
			bot->burst_until_tick = now + skill->burst_ticks;
			bot->pause_until_tick = bot->burst_until_tick + skill->pause_ticks;
			tick->flags |= FLAG(_unit_control_weapon_primary_trigger_bit);
		}
	}
	bots_strafe(bot, skill, FALSE, now);
	tick->fighting = TRUE;
	tick->target_distance = distance;
	tick->moving = TRUE;
	tick->move_direction = (real)atan2(dy, dx) + BOTS_PI * 0.5f * bot->strafe_sign;
	tick->throttle_scale = 1.0f;
	return TRUE;
}

/* where a walking bot looks (radians), as people look as they walk
(measured in an internet game: their aim held still most of the time, half
a second's turn under 3 degrees a second for half of it out of fights, and
turned in sweeps now and then; a quarter of their walking more sideways to
their aim than along it): a look held, taken again every one and a half to
three and a half seconds, ahead or, a third of the time, off to a side by
40 to 100 degrees; its way turned 80 degrees from where it was, ahead */
static real bots_walk_look(struct bots_bot *bot, real direction, long now)
{
	if ((real)fabs(bots_angle_difference(direction, bot->glance_way)) > 80.0f * BOTS_DEGREES)
	{
		bot->glance_way = direction;
		bot->glance_yaw = direction;
	}
	if (now >= bot->glance_tick)
	{
		/* (ahead: as it was, unless its way has turned 20 degrees) */
		bot->glance_way = direction;
		if ((real)fabs(bots_angle_difference(direction, bot->glance_yaw)) > 20.0f * BOTS_DEGREES)
			bot->glance_yaw = direction;
		if (bots_random_real(bot) < 0.35f)
		{
			bot->glance_yaw = direction + (bots_random_real(bot) < 0.5f ? -1.0f : 1.0f) *
				(40.0f + 60.0f * bots_random_real(bot)) * BOTS_DEGREES;
		}
		bot->glance_tick = now + (long)(bots_random_seconds(bot, 2.2f, 0.35f, 1.5f, 3.5f) * TICKS_PER_SECOND);
	}
	return bot->glance_yaw;
}

/* walking to the goal, looking where it goes and about (slow sweeps, as
people turn when no one is about: measured, nine turns of ten slower than
53 degrees a second); there, a look about (and the last bit straight onto
an item); a reload when no one is about */
static void bots_bot_walk(struct bots_bot *bot, struct bots_tick *tick)
{
	real direction;

	if (bots_follow_path(bot, tick->player->unit_index, &tick->position, &direction))
	{
		real turn = (bot->smooth ? 12.0f : 6.0f) * BOTS_DEGREES;
		/* (driving: its look steers) */
		boolean ahead = bot->smooth || tick->object->object.parent_object_index != NONE;
		real off = bots_angle_difference(ahead ? direction : bots_walk_look(bot, direction, tick->now), bot->yaw);
		real threat_yaw;

		/* (an enemy it knows of, not behind it: looking that way as it
		walks) */
		if (!bot->smooth && bots_known_threat(bot, tick, &threat_yaw) &&
			(real)fabs(bots_angle_difference(threat_yaw, direction)) < 100.0f * BOTS_DEGREES)
		{
			off = bots_angle_difference(threat_yaw, bot->yaw);
		}
		tick->move_direction = direction;
		tick->moving = TRUE;
		/* (not on a teammate's heels) */
		if (!bot->smooth)
			bots_tactics_steer(bot->index, &tick->position, &tick->move_direction, &tick->throttle_scale);
		/* (looking where it walks: an easier hand than fighting's) */
		bots_turn(bot, off, -bot->pitch, turn, 6.0f, 1.0f, 0.0f, 0.0f);
		if (bot->climb_until_tick && tick->now < bot->climb_until_tick && (bot->climb_until_tick - tick->now) % 20 == 0)
			tick->flags |= FLAG(_unit_control_jump_bit);
	}
	else if (bot->goal_kind == _bots_goal_power || bot->goal_kind == _bots_goal_cover ||
		bot->goal_kind == _bots_goal_tactic ||
		(bot->goal_kind == _bots_goal_objective && bot->objective_kind != _bots_objective_take))
	{
		/* (at a power item's spawn, its cover, its team's place: looking
		about there) */
		bots_bot_watch(bot, tick);
		return;
	}
	else
	{
		/* (nowhere to go: looking about, debug.bot_player's turning
		steadily as the trailer's camera did) */
		if (bot->smooth)
		{
			bot->yaw += 2.0f * BOTS_DEGREES;
			bot->yaw_rate = 2.0f * BOTS_DEGREES * TICKS_PER_SECOND;
			bot->pitch_rate = 0.0f;
		}
		else
			bots_bot_watch(bot, tick);
		if (bot->goal_kind == _bots_goal_roam || bot->goal_kind == _bots_goal_enemy)
			bot->goal_kind = _bots_goal_none;
		/* (at an item, or a flag or ball to take: on to it) */
		if (bot->goal_kind == _bots_goal_item || bot->goal_kind == _bots_goal_objective)
		{
			struct object_datum *item = object_try_and_get_and_verify_type(
				bot->goal_kind == _bots_goal_item ? bot->item_index : bot->objective_object_index, _object_mask_item);

			if (item && bots_distance2d(&item->object.position, &tick->position) > 0.3f)
			{
				tick->move_direction = (real)atan2(item->object.position.y - tick->position.y,
					item->object.position.x - tick->position.x);
				tick->moving = TRUE;
				tick->throttle_scale = 0.6f;
			}
		}
	}
	if (tick->weapon_index != NONE && bots_weapon_loaded(tick->weapon_index) < 0.4f &&
		tick->now - bot->target_seen_tick > TICKS_PER_SECOND * 2)
	{
		tick->flags |= FLAG(_unit_control_weapon_reload_bit);
	}
}

/* whether an active grenade, rocket, fuel rod or tank shell is dangerously
close to position (within 5.5 wu, either resting/slow or heading towards us);
writes its position to danger_pos for dodge direction */
static boolean bots_explosive_danger(real_point3d const *position, real_point3d *danger_pos)
{
	struct object_iterator iterator;
	struct object_datum *projectile;
	real best_distance = 5.5f;
	boolean found = FALSE;

	object_iterator_new(&iterator, _object_mask_projectile, 0);
	while ((projectile = (struct object_datum *)object_iterator_next(&iterator)) != NULL)
	{
		char const *name = tag_get_name(projectile->definition_index);
		real distance;

		if (!name || (!strstr(name, "grenade") && !strstr(name, "rocket") && !strstr(name, "fuel") &&
			!strstr(name, "plasma_cannon") && !strstr(name, "tank shell")))
		{
			continue;
		}
		distance = bots_distance3d(&projectile->object.position, position);
		if (distance >= best_distance)
			continue;
		{
			real vx = projectile->object.translational_velocity.i;
			real vy = projectile->object.translational_velocity.j;
			real speed_sq = vx * vx + vy * vy;
			real dx = position->x - projectile->object.position.x;
			real dy = position->y - projectile->object.position.y;

			/* (resting/slow grenade or projectile heading toward us) */
			if (speed_sq < 0.04f || dx * vx + dy * vy > 0.0f)
			{
				best_distance = distance;
				*danger_pos = projectile->object.position;
				found = TRUE;
			}
		}
	}
	return found;
}

/* jumping as people jump (measured in an internet game: six a minute, half
of them in fights, nearly all from a run, hardly any with a crouch, some
three seconds apart), plus reactive Halo 1 explosive dodge jumps and corner
jump-peeks */
static void bots_bot_jump(struct bots_bot *bot, struct bots_tick *tick)
{
	real_vector3d const *velocity = &tick->object->object.translational_velocity;
	real speed = (real)sqrt(velocity->i * velocity->i + velocity->j * velocity->j) * TICKS_PER_SECOND;
	struct biped_datum *biped;
	real_point3d danger_pos;

	if (bot->smooth || tick->object->object.parent_object_index != NONE || tick->crouching ||
		tick->now - bot->crouch_tick < TICKS_PER_SECOND)
	{
		return;
	}
	biped = biped_try_and_get(tick->player->unit_index);
	if (!biped || TEST_FLAG(biped->biped.flags, _biped_airborne_bit))
		return;
	/* (reactive dodge jump away from incoming rockets or nearby grenades) */
	if (tick->now >= bot->dodge_jump_tick && bots_explosive_danger(&tick->position, &danger_pos))
	{
		tick->flags |= FLAG(_unit_control_jump_bit);
		tick->move_direction = (real)atan2(tick->position.y - danger_pos.y, tick->position.x - danger_pos.x);
		tick->moving = TRUE;
		tick->throttle_scale = 1.0f;
		bot->dodge_jump_tick = tick->now + TICKS_PER_SECOND;
		bots_globals.jumps++;
		return;
	}
	/* (jump-peek when rounding a sharp corner toward a known threat, or on
	initial sightline contact at medium range) */
	if (tick->moving && speed >= 1.0f && tick->now >= bot->dodge_jump_tick)
	{
		real threat_yaw;

		if (!tick->fighting && bot->path.valid && bot->path.step_index + 1 < bot->path.step_count &&
			bots_known_threat(bot, tick, &threat_yaw))
		{
			struct path_step const *cur = &bot->path.steps[(long)bot->path.step_index];
			struct path_step const *nxt = &bot->path.steps[(long)bot->path.step_index + 1];

			if (bots_distance2d(&cur->point, &tick->position) < 2.5f)
			{
				real leg_a = (real)atan2(cur->point.y - tick->position.y, cur->point.x - tick->position.x);
				real leg_b = (real)atan2(nxt->point.y - cur->point.y, nxt->point.x - cur->point.x);

				if ((real)fabs(bots_angle_difference(leg_a, leg_b)) > 45.0f * BOTS_DEGREES)
				{
					bot->dodge_jump_tick = tick->now + TICKS_PER_SECOND * 2;
					if (bots_random_real(bot) < tick->skill->jump_chance)
					{
						tick->flags |= FLAG(_unit_control_jump_bit);
						bots_globals.jumps++;
						return;
					}
				}
			}
		}
		else if (tick->fighting && tick->now - bot->target_first_seen_tick <= 6 &&
			tick->target_distance > 5.0f && tick->target_distance < 20.0f)
		{
			bot->dodge_jump_tick = tick->now + TICKS_PER_SECOND * 2;
			if (bots_random_real(bot) < tick->skill->jump_chance * 0.5f)
			{
				tick->flags |= FLAG(_unit_control_jump_bit);
				bots_globals.jumps++;
				return;
			}
		}
	}
	if (tick->now < bot->jump_tick || !tick->moving || tick->throttle_scale < 0.9f || speed < 1.0f)
		return;
	if (bot->jump_chain || bots_random_real(bot) < tick->skill->jump_chance * (tick->fighting ? 1.0f : 0.5f))
	{
		tick->flags |= FLAG(_unit_control_jump_bit);
		bots_globals.jumps++;
		/* (now and then another soon after: a run of hops) */
		bot->jump_chain = !bot->jump_chain && bots_random_real(bot) < 0.4f;
	}
	else
		bot->jump_chain = FALSE;
	bot->jump_tick = tick->now + (long)((bot->jump_chain ? bots_random_seconds(bot, 1.4f, 0.3f, 0.9f, 2.5f) :
		bots_random_seconds(bot, 3.2f, 0.4f, 1.2f, 9.0f)) * TICKS_PER_SECOND);
}

/* the bots in each other's way (a team's bots leaving their base by the same
door, Longest's, jammed in it a whole game, each going round the others):
the one with the higher index steps back from the other, while the other
moves, so that the first goes through */
static void bots_bot_yield(long bot_index, struct bots_tick *tick)
{
	long index;

	if (!tick->moving || tick->fighting || tick->object->object.parent_object_index != NONE)
		return;
	for (index = 0; index < bot_index; index++)
	{
		struct bots_bot *other = &bots_globals.bots[index];
		struct object_datum *object;
		real dx, dy, distance, velocity;

		if (other->player_index == NONE || other->unit_index == NONE)
			continue;
		object = (struct object_datum *)object_try_and_get_and_verify_type(other->unit_index, _object_mask_unit);
		if (!object || object->object.parent_object_index != NONE)
			continue;
		dx = object->object.position.x - tick->position.x;
		dy = object->object.position.y - tick->position.y;
		distance = (real)sqrt(dx * dx + dy * dy);
		velocity = (real)sqrt(object->object.translational_velocity.i * object->object.translational_velocity.i +
			object->object.translational_velocity.j * object->object.translational_velocity.j);
		if (distance > 1.1f || distance < 0.01f || fabs(object->object.position.z - tick->position.z) > 1.5f ||
			velocity < 0.02f ||
			(dx * (real)cos(tick->move_direction) + dy * (real)sin(tick->move_direction)) < 0.3f * distance)
		{
			continue;
		}
		tick->move_direction = (real)atan2(-dy, -dx);
		tick->throttle_scale = 0.6f;
		return;
	}
}

/* weapons: the other one when this one is empty; at the weapon it fetches,
once the game offers it (the player's action, as the HUD shows it), the
action button held, as a player holds it to swap a weapon (the swap:
players_update_before_game's player_handle_weapon_swap), let go now and
then, so that a second swap can follow a first */
static void bots_bot_weapons(struct bots_bot *bot, struct bots_tick *tick)
{
	boolean on_foot = tick->vehicle_index == NONE;
	boolean approaching_pickup = FALSE;

	/* (in a vehicle's seat: its weapon as it is, except a passenger who
	fires their own weapon and can switch between their carried slots) */
	if (!bot->smooth && !on_foot && tick->vehicle_part != _bots_seat_passenger)
		return;
	/* (a flag or ball in hand: kept there, put away for no other) */
	if (!bot->smooth && bots_objectives_carrying(bot->player_index))
		return;
	/* (at a flag or ball it goes to take or touch: the action button, half
	of each second, the trigger let go, while the game offers it) */
	if (on_foot && bot->goal_kind == _bots_goal_objective && bot->objective_kind == _bots_objective_take)
	{
		struct object_datum *item = object_try_and_get_and_verify_type(bot->objective_object_index,
			_object_mask_weapon);

		if (item && item->object.parent_object_index == NONE &&
			bots_distance2d(&item->object.position, &tick->position) < 1.0f &&
			fabs(item->object.position.z - tick->position.z) < 1.2f &&
			tick->player->action_object_index == bot->objective_object_index &&
			tick->now % TICKS_PER_SECOND < TICKS_PER_SECOND / 2)
		{
			tick->flags |= FLAG(_unit_control_swap_weapons_bit);
			tick->flags &= ~FLAG(_unit_control_weapon_primary_trigger_bit);
		}
	}
	/* (debug.bot_player_weapon, debug.bots_weapon: in hand while it has
	rounds) */
	if (*bots_weapon_wanted(bot))
	{
		char const *preferred = bots_weapon_wanted(bot);
		short slot;

		for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
		{
			long held = tick->unit->unit.weapon_object_indices[slot];
			char const *name = held != NONE ? tag_get_name(weapon_get(held)->definition_index) : NULL;
			struct weapon_datum *weapon = held != NONE ? weapon_get(held) : NULL;

			/* (out of rounds only when its reserve is out too: an empty
			magazine is reloaded) */
			if (name && strstr(name, preferred) &&
				weapon->weapon.magazines[0].rounds_loaded + weapon->weapon.magazines[0].rounds_total > 0)
			{
				if (slot != tick->unit->unit.current_weapon_index)
					tick->action->desired_weapon_index = slot;
				else if (weapon->weapon.magazines[0].rounds_loaded == 0)
					tick->flags |= FLAG(_unit_control_weapon_reload_bit);
				return;
			}
		}
	}
	/* (if approaching a ground weapon pickup on foot, let the pickup swap
	select our lower-value slot rather than switching back to the better one) */
	if (on_foot && bot->goal_kind == _bots_goal_item)
	{
		struct object_datum *item = object_try_and_get_and_verify_type(bot->item_index, _object_mask_weapon);

		if (item && item->object.parent_object_index == NONE &&
			bots_distance2d(&item->object.position, &tick->position) < 3.0f &&
			fabs(item->object.position.z - tick->position.z) < 1.5f)
		{
			approaching_pickup = TRUE;
		}
	}
	/* fighting: per-family distance scoring with 0.6 hysteresis, plus urgent
	switches when the active magazine hits 0 (swap to loaded secondary instead
	of reloading in front of an enemy) or when holding an explosive at close
	range (< 4.5 wu) */
	if (!bot->smooth && tick->fighting && tick->weapon_index != NONE && !bots_weapon_empty(tick->weapon_index))
	{
		struct bots_weapon_kind const *held = bots_weapon_kind(weapon_get(tick->weapon_index)->definition_index);
		boolean mag_empty = bots_weapon_magazine_empty(tick->weapon_index);
		boolean explosive_close = held->family == _bots_family_explosive && tick->target_distance < 4.5f;

		if (mag_empty || explosive_close ||
			(tick->now - bot->range_swap_tick > TICKS_PER_SECOND * 3 / 2 && tick->now >= bot->combo_until_tick))
		{
			real best = (mag_empty || explosive_close) ? -100.0f :
				bots_weapon_fight_score(held, tick->target_distance) + 0.6f;
			short slot, best_slot = NONE;

			for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
			{
				long other = tick->unit->unit.weapon_object_indices[slot];
				struct bots_weapon_kind const *kind;
				real fit;

				if (slot == tick->unit->unit.current_weapon_index || other == NONE || bots_weapon_empty(other))
					continue;
				kind = bots_weapon_kind(weapon_get(other)->definition_index);
				if (kind->value < 0)
					continue;
				if (kind->family == _bots_family_explosive && tick->target_distance < 4.5f)
					continue;
				if (bots_weapon_magazine_empty(other) && !explosive_close)
					continue;
				fit = bots_weapon_fight_score(kind, tick->target_distance);
				if (fit > best)
				{
					best = fit;
					best_slot = slot;
				}
			}
			if (best_slot != NONE)
			{
				tick->action->desired_weapon_index = best_slot;
				bot->range_swap_tick = tick->now;
				if (mag_empty || explosive_close)
				{
					tick->flags &= ~(FLAG(_unit_control_weapon_primary_trigger_bit) |
						FLAG(_unit_control_weapon_secondary_trigger_bit) |
						FLAG(_unit_control_weapon_reload_bit));
				}
			}
		}
	}
	/* out of combat: switch to the highest-value loaded weapon (e.g. Magnum
	Pistol on spawn instead of holding the Assault Rifle while roaming) */
	else if (!bot->smooth && !tick->fighting && !approaching_pickup && tick->weapon_index != NONE &&
		tick->now - bot->range_swap_tick > TICKS_PER_SECOND)
	{
		struct bots_weapon_kind const *held = bots_weapon_kind(weapon_get(tick->weapon_index)->definition_index);
		short best_value = bots_weapon_empty(tick->weapon_index) ? -1 : held->value;
		short slot, best_slot = NONE;

		for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
		{
			long other = tick->unit->unit.weapon_object_indices[slot];
			struct bots_weapon_kind const *kind;

			if (slot == tick->unit->unit.current_weapon_index || other == NONE || bots_weapon_empty(other))
				continue;
			kind = bots_weapon_kind(weapon_get(other)->definition_index);
			if (kind->value < 0)
				continue;
			if (kind->value > best_value)
			{
				best_value = kind->value;
				best_slot = slot;
			}
		}
		if (best_slot != NONE)
		{
			tick->action->desired_weapon_index = best_slot;
			bot->range_swap_tick = tick->now;
		}
	}
	if (tick->weapon_index != NONE && bots_weapon_empty(tick->weapon_index))
	{
		short slot;

		for (slot = 0; slot < MAXIMUM_WEAPONS_PER_UNIT; slot++)
		{
			long other = tick->unit->unit.weapon_object_indices[slot];

			if (slot != tick->unit->unit.current_weapon_index && other != NONE && !bots_weapon_empty(other))
			{
				tick->action->desired_weapon_index = slot;
				break;
			}
		}
	}
	if (!on_foot)
		return;
	/* (debug.bot_player_vehicle's boarding: the action button while it
	would enter the vehicle; the other bots', bots_bot_board) */
	if (bot->smooth && bot->goal_kind == _bots_goal_vehicle && tick->object->object.parent_object_index == NONE &&
		tick->player->action_result == _player_action_result_enter_vehicle &&
		tick->player->action_object_index == bot->vehicle_index && (tick->now / (TICKS_PER_SECOND / 2)) % 2 == 0)
	{
		tick->flags |= FLAG(_unit_control_action_bit);
	}
	if (bot->goal_kind == _bots_goal_item)
	{
		struct object_datum *item = object_try_and_get_and_verify_type(bot->item_index, _object_mask_weapon);

		if (item && item->object.parent_object_index == NONE &&
			fabs(item->object.position.z - tick->position.z) < 1.2f)
		{
			real dist2d = bots_distance2d(&item->object.position, &tick->position);
			char const *preferred = *bots_weapon_wanted(bot) || bot->smooth ? bots_weapon_wanted(bot) :
				bots_command_weapon(bot->index);
			short held_count = 0;
			short drop_slot = bots_lowest_weapon_slot(tick->unit, preferred, NULL, &held_count);
			boolean need_slot_switch = !bot->smooth && held_count >= 2 && drop_slot != NONE &&
				drop_slot != tick->unit->unit.current_weapon_index;

			/* (when carrying two weapons and picking up a better ground weapon,
			switch to the weaker weapon slot first so we drop e.g. AR rather
			than Pistol or Sniper) */
			if (need_slot_switch && (dist2d < 2.5f && (!tick->fighting || dist2d < 0.8f)))
			{
				tick->action->desired_weapon_index = drop_slot;
				if (dist2d < 0.8f)
				{
					tick->flags &= ~(FLAG(_unit_control_weapon_primary_trigger_bit) |
						FLAG(_unit_control_weapon_reload_bit));
				}
			}
			if (dist2d < 0.8f)
			{
				if (tick->now - bot->item_press_tick > TICKS_PER_SECOND)
					bot->item_press_tick = tick->now;
				if (bot->item_first_press_tick < bot->goal_tick)
					bot->item_first_press_tick = tick->now;
				if ((!need_slot_switch || tick->player->action_result != _player_action_result_swap_for_weapon) &&
					tick->now - bot->item_press_tick < TICKS_PER_SECOND / 2 &&
					tick->player->action_object_index == bot->item_index &&
					(tick->player->action_result == _player_action_result_pickup_weapon ||
						tick->player->action_result == _player_action_result_swap_for_weapon ||
						tick->player->action_result == _player_action_result_add_weapon_to_inventory))
				{
					tick->flags |= FLAG(_unit_control_swap_weapons_bit);
				}
			}
		}
	}
}

/* stuck: not moving for a second while it walks - a jump and a sidestep,
then another path; somewhere else after three */
static void bots_bot_unstick(struct bots_bot *bot, struct bots_tick *tick)
{
	long now = tick->now;

	if (now - bot->stuck_tick >= TICKS_PER_SECOND)
	{
		if (tick->moving && bots_distance2d(&tick->position, &bot->stuck_position) < 0.4f &&
			tick->object->object.parent_object_index == NONE)
		{
			bots_globals.stuck_events++;
			bot->stuck_count++;
			bot->unstick_until_tick = now + TICKS_PER_SECOND / 2;
			bot->unstick_direction = tick->move_direction + (bots_random_real(bot) < 0.5f ? -1.0f : 1.0f) * BOTS_PI * 0.5f;
			bot->path.valid = FALSE;
			if (bot->stuck_count >= 3)
			{
				bots_globals.stuck_giveups++;
				bot->goal_kind = _bots_goal_none;
				bot->stuck_count = 0;
				bots_pick_roam_goal(bot, &tick->position);
			}
		}
		else
			bot->stuck_count = 0;
		bot->stuck_position = tick->position;
		bot->stuck_tick = now;
	}
	if (now < bot->unstick_until_tick)
	{
		tick->move_direction = bot->unstick_direction;
		tick->moving = TRUE;
		if (now == bot->unstick_until_tick - TICKS_PER_SECOND / 2)
			tick->flags |= FLAG(_unit_control_jump_bit);
	}
}

/* ---------- falling back */

/* staying where it is: looking about (every one and a half to three and a
half seconds, half the time another way 20 to 90 degrees off, held between:
a sweep, as people look about), or where an enemy it knows of was; a reload
when no one is about */
static void bots_bot_watch(struct bots_bot *bot, struct bots_tick *tick)
{
	real threat_yaw;

	if (bots_known_threat(bot, tick, &threat_yaw))
		bot->watch_yaw = threat_yaw;
	else if (tick->now >= bot->watch_tick)
	{
		if (bots_random_real(bot) < 0.5f)
		{
			bot->watch_yaw = bot->yaw + (bots_random_real(bot) < 0.5f ? -1.0f : 1.0f) *
				(20.0f + 70.0f * bots_random_real(bot)) * BOTS_DEGREES;
		}
		bot->watch_tick = tick->now + (long)(bots_random_seconds(bot, 2.2f, 0.35f, 1.5f, 3.5f) * TICKS_PER_SECOND);
	}
	bots_turn(bot, bots_angle_difference(bot->watch_yaw, bot->yaw), -bot->pitch, 6.0f * BOTS_DEGREES, 6.0f, 1.0f,
		0.0f, 0.0f);
	if (tick->weapon_index != NONE && bots_weapon_loaded(tick->weapon_index) < 0.4f &&
		tick->now - bot->target_seen_tick > TICKS_PER_SECOND * 2)
	{
		tick->flags |= FLAG(_unit_control_weapon_reload_bit);
	}
}

/* a place to fall back to from a threat (an enemy's last place), of the
roaming places and the health packs it believes are there, 4 to 45 units
off and not towards the threat: the one of the least of its way there less
how far it is from the threat, less more for being out of the threat's
sight (the best three looked at) and for a health pack when hurt. FALSE for
none */
#define BOTS_COVER_CANDIDATES 3
static boolean bots_find_cover(struct bots_bot *bot, struct bots_tick *tick, real_point3d const *threat,
	real_point3d *point, long *surface_index)
{
	struct
	{
		real score;
		real_point3d point;
		long surface_index;
	} best[BOTS_COVER_CANDIDATES];
	long best_count = 0, index, count, chosen;
	short item_count = bots_knowledge_item_count();
	boolean hurt = tick->object->object.body_vitality < 0.7f;
	real threat_distance = bots_distance2d(threat, &tick->position);

	count = bots_globals.roam_point_count + item_count;
	for (index = 0; index < count; index++)
	{
		real_point3d candidate;
		long candidate_surface, at;
		real distance, score, away;
		boolean health = FALSE;

		if (index < bots_globals.roam_point_count)
		{
			candidate = bots_globals.roam_points[index];
			candidate_surface = bots_globals.roam_surfaces[index];
		}
		else
		{
			struct bots_item item;

			if (!bots_knowledge_item(index - bots_globals.roam_point_count, &item, NULL) ||
				item.kind != _bots_item_health ||
				!bots_knowledge_item_believed(bot->index, index - bots_globals.roam_point_count, NULL))
			{
				continue;
			}
			candidate_surface = bots_surface_below(&item.position, &candidate);
			if (candidate_surface == NONE)
				continue;
			health = TRUE;
		}
		distance = bots_distance2d(&candidate, &tick->position);
		if (distance < 4.0f || distance > 45.0f)
			continue;
		away = bots_distance2d(&candidate, threat);
		if (away < threat_distance + 2.0f)
			continue;
		score = distance * 0.4f - MIN(away, 40.0f) * 0.6f;
		if (health && hurt)
			score -= 10.0f;
		/* (in its place among the best, by score) */
		for (at = best_count; at > 0 && best[at - 1].score > score; at--)
		{
			if (at < BOTS_COVER_CANDIDATES)
				best[at] = best[at - 1];
		}
		if (at < BOTS_COVER_CANDIDATES)
		{
			best[at].score = score;
			best[at].point = candidate;
			best[at].surface_index = candidate_surface;
			if (best_count < BOTS_COVER_CANDIDATES)
				best_count++;
		}
	}
	if (!best_count)
		return FALSE;
	{
		real_point3d eye = *threat;

		eye.z += 0.6f;
		for (index = 0; index < best_count; index++)
		{
			real_point3d target = best[index].point;

			target.z += 0.6f;
			if (!bots_line_of_sight(NONE, &eye, &target, NONE))
				best[index].score -= 12.0f;
		}
	}
	chosen = 0;
	for (index = 1; index < best_count; index++)
	{
		if (best[index].score < best[chosen].score)
			chosen = index;
	}
	*point = best[chosen].point;
	*surface_index = best[chosen].surface_index;
	return TRUE;
}

/* fighting, its team falling back (bots_tactics.h): towards the rally
point, still facing the enemy, as the bots near the fight fall back
together */
/* fighting, its game's objective kept to (a flag carried home or near to
take, a ball held or near, a hill near): its way there, still facing the
enemy; TRUE while it does. Carrying a flag or ball with the enemy close:
the fight's, for a blow */
static boolean bots_bot_press_on(struct bots_bot *bot, struct bots_tick *tick)
{
	struct bots_objective objective;

	if (bot->smooth || !bots_bot_objective(bot, bot->player_index, &tick->position, &objective) ||
		!objective.press_on)
	{
		return FALSE;
	}
	if (tick->target_distance < 3.0f && bots_objectives_carrying(bot->player_index))
		return FALSE;
	if (!bots_choose_objective(bot, &tick->position, &objective))
		return FALSE;
	tick->goal_in_fight = TRUE;
	return TRUE;
}

static void bots_bot_fall_back(struct bots_bot *bot, struct bots_tick *tick)
{
	real_point3d point;
	short tactic = bot->smooth || !bots_bot_team_minded(bot, tick->now) ? (short)_bots_tactic_none :
		bots_tactics_goal(bot->index, &tick->position, &point);

	if (tactic == _bots_tactic_fall_back && bots_set_tactic_goal(bot, &point))
		tick->goal_in_fight = TRUE;
	else if (bot->goal_kind == _bots_goal_tactic)
		bot->goal_kind = _bots_goal_none;
}

/* its shield down in a fight with no kill near (the enemy not low itself):
back to cover to let it come back, four seconds at most and not again for
ten; TRUE while it does (its goal the cover) */
/* the shield below which a fighting bot falls back to cover: 0.22, or by
its aggression (bots_command.h: 0.4 at 0, never at 0.8 and more) */
static real bots_bot_recharge_shield(struct bots_bot const *bot)
{
	real aggression = bots_command_aggression(bot->index);

	if (aggression >= 0.8f)
		return -1.0f;
	return aggression == 0.5f ? 0.22f : PIN(0.42f - aggression * 0.45f, 0.0f, 0.42f);
}

static boolean bots_bot_recharge(struct bots_bot *bot, struct bots_tick *tick)
{
	struct player_datum *target_player;
	struct object_datum *target_object;
	long now = tick->now;

	if (now < bot->recharge_until_tick)
	{
		if (tick->object->object.shield_vitality < 0.85f &&
			bots_distance2d(&bot->cover_point, &tick->position) > 1.0f)
		{
			bots_set_goal(bot, _bots_goal_cover, &bot->cover_point, bot->cover_surface_index);
			tick->goal_in_fight = TRUE;
			return TRUE;
		}
		/* (there, or back up: on) */
		if (tick->object->object.shield_vitality >= 0.85f)
			bot->recharge_until_tick = 0;
		else
		{
			tick->stay = TRUE;
			if (tick->object->object.parent_object_index == NONE)
			{
				tick->crouching = TRUE;
				tick->flags |= FLAG(_unit_control_crouch_modifier_bit);
			}
			return TRUE;
		}
	}
	if (bot->smooth || now < bot->recharge_next_tick || bot->target_player_index == NONE ||
		now - bot->target_seen_tick > TICKS_PER_SECOND / 2 ||
		tick->object->object.shield_vitality > bots_bot_recharge_shield(bot) ||
		tick->object->object.parent_object_index != NONE || !game_engine_has_shield(bot->player_index) ||
		bots_objectives_carrying(bot->player_index))
	{
		return FALSE;
	}
	target_player = player_try_and_get(bot->target_player_index);
	if (!target_player || target_player->unit_index == NONE)
		return FALSE;
	target_object = object_get(target_player->unit_index);
	/* (a kill near: on with the fight) */
	if (target_object->object.shield_vitality < 0.25f && target_object->object.body_vitality < 0.6f)
		return FALSE;
	bot->recharge_next_tick = now + TICKS_PER_SECOND * 2;
	if (!bots_find_cover(bot, tick, &bot->target_last_position, &bot->cover_point, &bot->cover_surface_index))
		return FALSE;
	bot->recharge_until_tick = now + TICKS_PER_SECOND * 5;
	bot->recharge_next_tick = now + TICKS_PER_SECOND * 7;
	bots_globals.recharges++;
	bots_set_goal(bot, _bots_goal_cover, &bot->cover_point, bot->cover_surface_index);
	tick->goal_in_fight = TRUE;
	return TRUE;
}

/* (debug.bot_trace = <seconds>) each bot's state that often */
/* ---------- vehicles */

/* on its way into a vehicle (bots_choose_vehicle): its seat's entrance
followed as the vehicle moves (another seat of the part once that one is
taken), the last few units straight to it, slowing, and the action button
pressed while the game offers that seat, or to put the vehicle back on its
wheels. Given up after fifteen seconds, with no seat for it, once a
teammate's ride has no driver, or driven off */
static void bots_bot_board(struct bots_bot *bot, struct bots_tick *tick)
{
	struct unit_datum *vehicle = (struct unit_datum *)object_try_and_get_and_verify_type(bot->vehicle_index,
		_object_mask_vehicle);
	long unit_index = tick->player->unit_index;
	long now = tick->now;
	real_point3d entrance;
	real distance, direction;
	short seat = NONE;
	boolean flipped = FALSE;

	if (vehicle && !TEST_FLAG(vehicle->object.damage_flags, _object_dead_bit) && now < bot->vehicle_board_until_tick)
	{
		entrance = vehicle->object.position;
		if (bot->vehicle_part == _bots_seat_none)
		{
			/* (back on its wheels: done, and free to drive) */
			if (bots_vehicle_upright(bot->vehicle_index))
			{
				bots_globals.boards[_bots_seat_none]++;
				bot->goal_kind = _bots_goal_none;
				bot->vehicle_check_tick = now;
				return;
			}
			flipped = vehicle->unit.driver_object_index == NONE;
		}
		else
		{
			long occupant;
			real_point3d seat_point;

			seat = bot->vehicle_seat;
			if (!bots_vehicle_upright(bot->vehicle_index) ||
				!unit_can_enter_seat(unit_index, bot->vehicle_index, seat, &occupant) ||
				!unit_get_seat_entrance_point(unit_index, bot->vehicle_index, seat, &entrance, &seat_point, NULL))
			{
				seat = bots_vehicle_free_seat(unit_index, bot->vehicle_index, bot->vehicle_part, &entrance);
			}
			/* (a ride with no one to drive it, nor a teammate on the way to) */
			if (seat != NONE && bot->vehicle_part != _bots_seat_driver && vehicle->unit.driver_object_index == NONE &&
				!bots_vehicle_claimed(bot, bot->vehicle_index, NONE))
			{
				seat = NONE;
			}
		}
	}
	if ((seat == NONE && !flipped) || bots_distance2d(&entrance, &tick->position) > BOTS_VEHICLE_DRIVE_REACH + 5.0f)
	{
		bot->goal_kind = _bots_goal_none;
		bot->vehicle_shunned_index = bot->vehicle_index;
		bot->vehicle_shunned_until_tick = now + TICKS_PER_SECOND * 10;
		return;
	}
	bot->vehicle_seat = seat;
	/* (the goal where the entrance is now) */
	if (bots_distance3d(&entrance, &bot->goal_point) > 1.5f)
	{
		real_point3d ground;
		long surface_index = bots_surface_below(&entrance, &ground);

		if (surface_index != NONE)
		{
			long until = bot->vehicle_board_until_tick;

			bots_set_goal(bot, _bots_goal_vehicle, &ground, surface_index);
			bot->vehicle_board_until_tick = until;
		}
	}
	/* (close: straight to it, slowing, looking at it out of a fight) */
	distance = bots_distance2d(&entrance, &tick->position);
	direction = (real)atan2(entrance.y - tick->position.y, entrance.x - tick->position.x);
	if (distance < 3.0f)
	{
		tick->moving = distance > 0.25f;
		tick->move_direction = direction;
		tick->throttle_scale = distance < 1.0f ? 0.4f : 0.7f;
		if (!tick->fighting)
			bots_turn(bot, bots_angle_difference(direction, bot->yaw), -bot->pitch, 6.0f * BOTS_DEGREES, 6.0f, 1.0f, 0.0f, 0.0f);
	}
	/* (the action button, every other half second, while the game offers
	the seat of its part, or the vehicle's flip) */
	if (tick->player->action_object_index == bot->vehicle_index && (now / (TICKS_PER_SECOND / 2)) % 2 == 0 &&
		((bot->vehicle_part == _bots_seat_none && tick->player->action_result == _player_action_result_flip_vehicle) ||
			(bot->vehicle_part != _bots_seat_none &&
				tick->player->action_result == _player_action_result_enter_vehicle &&
				bots_vehicle_seat_part(bot->vehicle_index, tick->player->action_seat_index) == bot->vehicle_part)))
	{
		tick->flags |= FLAG(_unit_control_action_bit);
	}
}

/* a roaming place a driver may go to: under the open sky, and not one two
drivers got stuck on their way to (since one last got there) */
static boolean bots_drive_place_open(long index)
{
	return bots_globals.roam_outdoors[index] && bots_globals.roam_drive_failures[index] < 2;
}

/* where a driver drives to: where its enemy was seen last (within eight
seconds), else the roaming place under the open sky nearest where the enemy
it knows of was last (seen in the last half minute; seen before, two times
of three), else any of those places 20 units off or more. A driver looks
again every 12 seconds (25 on its way to an enemy), so that a sighting
its team reports turns it to the fight */
static void bots_pick_drive_goal(struct bots_bot *bot, real_point3d const *position)
{
	long now = game_time_get();
	long tries;
	struct bots_objective objective;

	/* (its host's order, bots_command.h: to its point, and about it, the
	vehicle and all; else its game's objective: a flag to take or carry
	home, its carrier to run down, a hill) */
	if (bots_command_objective(bot->index, bot->player_index, position, &objective))
	{
		if (objective.kind == _bots_objective_guard || objective.kind == _bots_objective_escort)
			objective.kind = _bots_objective_hill;
		if (bots_choose_objective(bot, position, &objective))
			return;
	}
	else if (bots_bot_objective(bot, bot->player_index, position, &objective) &&
		(objective.kind == _bots_objective_take || objective.kind == _bots_objective_carry ||
			objective.kind == _bots_objective_hunt || objective.kind == _bots_objective_hill) &&
		bots_choose_objective(bot, position, &objective))
	{
		return;
	}
	if (bot->goal_kind == _bots_goal_objective)
		bot->goal_kind = _bots_goal_none;
	if (bots_globals.roam_outdoors_count <= 0)
	{
		bots_pick_roam_goal(bot, position);
		return;
	}
	if (bot->target_player_index != NONE && bot->target_last_surface_index != NONE &&
		now - bot->target_seen_tick < TICKS_PER_SECOND * 8 && now >= bot->drive_enemy_blocked_until_tick &&
		bots_distance2d(&bot->target_last_position, position) > 6.0f)
	{
		bots_set_goal(bot, _bots_goal_enemy, &bot->target_last_position, bot->target_last_surface_index);
		return;
	}
	{
		struct bots_known_enemy known[BOTS_KNOWLEDGE_MAXIMUM_KNOWN];
		short count = bots_knowledge_known(bot->index, known, BOTS_KNOWLEDGE_MAXIMUM_KNOWN), index, latest = NONE;

		for (index = 0; index < count; index++)
		{
			if (latest == NONE || known[index].tick > known[latest].tick)
				latest = index;
		}
		/* (one seen in the last half minute always; an older one two
		times of three) */
		if (latest != NONE &&
			(now - known[latest].tick < TICKS_PER_SECOND * 30 || bots_random_real(bot) < 0.67f))
		{
			long point, nearest = NONE;
			real nearest_distance = REAL_MAX;

			for (point = 0; point < bots_globals.roam_point_count; point++)
			{
				real distance = bots_distance2d(&bots_globals.roam_points[point], &known[latest].position) +
					bots_random_real(bot) * 8.0f;

				if (bots_drive_place_open(point) && distance < nearest_distance &&
					bots_distance2d(&bots_globals.roam_points[point], position) > 10.0f)
				{
					nearest_distance = distance;
					nearest = point;
				}
			}
			if (nearest != NONE)
			{
				bot->roam_index = (short)nearest;
				bot->hunting = TRUE;
				bots_set_goal(bot, _bots_goal_roam, &bots_globals.roam_points[nearest], bots_globals.roam_surfaces[nearest]);
				return;
			}
		}
	}
	for (tries = 0; tries < 12; tries++)
	{
		short index = (short)(bots_random(bot) % (unsigned long)bots_globals.roam_point_count);

		if (!bots_drive_place_open(index) ||
			(bots_distance2d(&bots_globals.roam_points[index], position) < 20.0f && tries < 11))
		{
			continue;
		}
		bot->roam_index = index;
		bot->hunting = FALSE;
		bots_set_goal(bot, _bots_goal_roam, &bots_globals.roam_points[index], bots_globals.roam_surfaces[index]);
		return;
	}
}

/* the vehicle has room to drive straight from where it is to the point: a
way a unit above the ground clear of the level, scenery and other vehicles,
and its sides
(a Warthog's width) */
static boolean bots_drive_room(long vehicle_index, real_point3d const *position, real_point3d const *point)
{
	real dx = point->x - position->x, dy = point->y - position->y;
	real length = (real)sqrt(dx * dx + dy * dy);
	real_vector3d way;
	short side;

	if (length < 0.5f)
		return TRUE;
	way.i = dx;
	way.j = dy;
	way.k = point->z + 1.0f - (position->z + 0.6f);
	for (side = -1; side <= 1; side++)
	{
		real_point3d start = *position;

		start.x += -dy / length * 0.9f * side;
		start.y += dx / length * 0.9f * side;
		start.z += 0.6f;
		if (bots_vehicle_room(&start, &way, vehicle_index) < length - 0.3f)
			return FALSE;
	}
	return TRUE;
}

/* where a driver steers (radians): to the furthest of its path's steps
ahead (and its goal, at the path's end) it has room to drive straight to
(bots_drive_room), looked for every fifth of a second; the next step's way
when there is room to none. A biped's path keeps to walls and goes through
gaps a vehicle does not, and cuts no corner a vehicle would */
static real bots_drive_steer(struct bots_bot *bot, long vehicle_index, real_point3d const *position, real direction)
{
	long now = game_time_get();

	if (!bot->path.valid)
		return direction;
	if (now - bot->drive_aim_tick >= TICKS_PER_SECOND / 5 || bot->drive_aim_path_tick != bot->path_tick)
	{
		short step;

		bot->drive_aim_tick = now;
		bot->drive_aim_path_tick = bot->path_tick;
		bot->drive_aim_valid = FALSE;
		if (bot->path.steps_finish_path && bots_drive_room(vehicle_index, position, &bot->goal_point))
		{
			bot->drive_aim = bot->goal_point;
			bot->drive_aim_valid = TRUE;
		}
		for (step = bot->path.step_count - 1; step >= bot->path.step_index && !bot->drive_aim_valid; step--)
		{
			if (bots_drive_room(vehicle_index, position, &bot->path.steps[step].point))
			{
				bot->drive_aim = bot->path.steps[step].point;
				bot->drive_aim_valid = TRUE;
			}
		}
	}
	if (!bot->drive_aim_valid || bots_distance2d(&bot->drive_aim, position) < 1.0f)
		return direction;
	return (real)atan2(bot->drive_aim.y - position->y, bot->drive_aim.x - position->x);
}

/* the way (radians) turned as little as it must for room ahead: eight
units clear (bots_drive_room), else the nearest of half a radian, one and
one and a half to either side that is; as it was when none is */
static real bots_drive_clear(long vehicle_index, real_point3d const *position, real direction)
{
	static real const turns[] = { 0.0f, 0.5f, -0.5f, 1.0f, -1.0f, 1.5f, -1.5f };
	short index;

	for (index = 0; index < (short)NUMBEROF(turns); index++)
	{
		real_point3d ahead = *position;

		ahead.x += (real)cos(direction + turns[index]) * 8.0f;
		ahead.y += (real)sin(direction + turns[index]) * 8.0f;
		if (bots_drive_room(vehicle_index, position, &ahead))
			return direction + turns[index];
	}
	return direction;
}

/* driving (the Warthog, the Ghost, the Scorpion): its look steers, as a
player's does,
the throttle eased into a sharp turn. Out of a fight, to its goal (where an
enemy was, the open places: bots_pick_drive_goal) along the path the
searches find, the steps taken further off; a Warthog's driver waits a few
seconds as it gets in for a teammate on the way to its gun. In a fight, a
Warthog's driver with a gunner circles the enemy at its gun's range (closing
from far off, wide close by, the side changed now and then), and without one
runs a player on foot down (where they will be); a Ghost's driver, whose
aim the fight turned, runs a player on foot down and closes from far off,
else strafes; a Scorpion's closes from far off and backs away from one
close, its machine gun on one in reach. Stuck (a second and a half as it
drove with its vehicle no unit and a half on, nor a unit nearer where it
steered), it tries one thing after another, each once: it backs out,
turning; it goes another way, somewhere else; it turns where it is; and at
the fourth it gets out (bots_bot_vehicle). Four seconds of going on and it
starts again at the first */
static void bots_bot_drive(struct bots_bot *bot, struct bots_tick *tick)
{
	long vehicle_index = tick->vehicle_index;
	struct object_datum *vehicle = object_get(vehicle_index);
	real_point3d const *position = &vehicle->object.position;
	real heading = (real)atan2(vehicle->object.forward.j, vehicle->object.forward.i);
	real_vector3d const *velocity = &vehicle->object.translational_velocity;
	real speed = (real)sqrt(velocity->i * velocity->i + velocity->j * velocity->j) * TICKS_PER_SECOND;
	long now = tick->now;
	real direction = heading;
	boolean go = FALSE;

	/* (no way on: a step further each time, never the same twice) */
	{
		real aim_distance = bot->drive_aim_valid && !tick->fighting ? bots_distance2d(&bot->drive_aim, position) :
			REAL_MAX;

		if (!bot->drive_moving || bots_distance2d(position, &bot->drive_check_position) > 1.5f ||
			aim_distance < bot->drive_check_distance - 1.0f)
		{
			bot->drive_check_tick = now;
			bot->drive_check_position = *position;
			bot->drive_check_distance = aim_distance;
			if (bot->drive_moving && now - bot->drive_stuck_tick > TICKS_PER_SECOND * 4)
				bot->drive_stuck_count = 0;
		}
		else if (now - bot->drive_check_tick > TICKS_PER_SECOND * 3 / 2)
		{
			bot->drive_stuck_count++;
			bot->drive_stuck_tick = now;
			bot->drive_check_tick = now;
			bots_globals.stuck_events++;
			switch (bot->drive_stuck_count)
			{
			case 1:
				/* (backing out, turning) */
				bot->drive_reverse_until_tick = now + TICKS_PER_SECOND * 6 / 5;
				bot->drive_reverse_turn = (bots_random_real(bot) < 0.5f ? -1.0f : 1.0f) * 0.9f;
				bot->path.valid = FALSE;
				break;
			case 2:
				/* (another way: somewhere else, the steps it steered by
				not again; and where it went, one stuck on the way to less
				readily: bots_drive_place_open) */
				if (bot->goal_kind == _bots_goal_roam && bot->roam_index >= 0 &&
					bot->roam_index < bots_globals.roam_point_count)
				{
					bots_globals.roam_drive_failures[bot->roam_index]++;
				}
				else if (bot->goal_kind == _bots_goal_enemy)
					bot->drive_enemy_blocked_until_tick = now + TICKS_PER_SECOND * 10;
				bot->goal_kind = _bots_goal_none;
				bot->path.valid = FALSE;
				bot->drive_aim_valid = FALSE;
				break;
			case 3:
				/* (turning where it is, away from what it is against) */
				bot->drive_turn_until_tick = now + TICKS_PER_SECOND * 3 / 2;
				bot->drive_turn_yaw = heading + (bots_random_real(bot) < 0.5f ? -1.0f : 1.0f) * 1.6f;
				bot->path.valid = FALSE;
				break;
			}
			/* (a fourth: out, on foot: bots_bot_vehicle) */
		}
	}
	if (now < bot->drive_reverse_until_tick || now < bot->drive_turn_until_tick)
	{
		boolean reversing = now < bot->drive_reverse_until_tick;

		bots_turn(bot, bots_angle_difference(reversing ? heading + bot->drive_reverse_turn : bot->drive_turn_yaw,
			bot->yaw), -bot->pitch, 10.0f * BOTS_DEGREES, 8.0f, 1.0f, 0.0f, 0.0f);
		tick->moving = TRUE;
		tick->move_direction = reversing ? bot->yaw + BOTS_PI : bot->yaw;
		tick->throttle_scale = reversing ? 1.0f : 0.35f;
		bot->drive_moving = FALSE;
		if (now != bot->vehicle_unstick_tally_tick)
		{
			bot->vehicle_unstick_tally_tick = now;
			bots_globals.unstick_ticks++;
		}
		return;
	}
	if (tick->fighting && bot->target_player_index != NONE)
	{
		struct object_datum *target = object_get(player_get(bot->target_player_index)->unit_index);
		/* (on foot, and on the vehicle's level: one on a roof or a ledge is
		not run down) */
		boolean on_foot = target->object.parent_object_index == NONE &&
			(real)fabs(target->object.position.z - position->z) < 1.5f;
		real distance = bots_distance2d(&target->object.position, position);
		real to_target = (real)atan2(target->object.position.y - position->y, target->object.position.x - position->x);

		/* (the Ghost, the Scorpion: its aim the fight's, its moves about it) */
		if (tick->weapon_index != NONE)
		{
			real forward = 0.3f, side = bot->strafe_sign;

			if (tick->vehicle_kind == _bots_vehicle_tank)
			{
				boolean wants_fire = TEST_FLAG(tick->flags, _unit_control_weapon_primary_trigger_bit);

				/* (never blast the Scorpion's main cannon point-blank < 5 wu or
				into a nearby obstacle; keep its coaxial machine gun firing at
				close/mid range) */
				if (wants_fire && (distance < 5.0f ||
					!bots_explosive_clear(vehicle_index, bots_tick_eye(tick), bot->yaw, bot->pitch, 5.0f)))
				{
					tick->flags &= ~FLAG(_unit_control_weapon_primary_trigger_bit);
				}
				if (distance < 25.0f && wants_fire)
					tick->flags |= FLAG(_unit_control_weapon_secondary_trigger_bit);
				/* (keep maneuvering/angling between 12-35 wu instead of sitting
				dead still; flip maneuver side if blocked) */
				if (now >= bot->drive_circle_until_tick)
				{
					bot->drive_circle_sign = bots_random_real(bot) < 0.5f ? -1.0f : 1.0f;
					bot->drive_circle_until_tick = now + (long)(bots_random_seconds(bot, 4.0f, 0.35f, 2.5f, 7.0f) *
						TICKS_PER_SECOND);
				}
				if (distance > 35.0f)
				{
					forward = 1.0f;
					side = 0.0f;
				}
				else if (distance < 12.0f)
				{
					forward = -0.8f;
					side = bot->drive_circle_sign * 0.4f;
				}
				else
				{
					real_point3d probe = *position;
					real move_yaw;

					forward = distance > 24.0f ? 0.45f : -0.35f;
					side = bot->drive_circle_sign * 0.75f;
					move_yaw = bot->yaw + (real)atan2(side, forward);
					probe.x += (real)cos(move_yaw) * 4.5f;
					probe.y += (real)sin(move_yaw) * 4.5f;
					if (!bots_drive_room(vehicle_index, position, &probe))
					{
						bot->drive_circle_sign = -bot->drive_circle_sign;
						side = bot->drive_circle_sign * 0.75f;
					}
				}
			}
			else if ((on_foot && distance < 18.0f) || distance > 25.0f)
			{
				forward = 1.0f;
				side = 0.0f;
			}
			tick->moving = forward != 0.0f || side != 0.0f;
			tick->move_direction = bot->yaw + (real)atan2(side, forward);
			tick->throttle_scale = 1.0f;
			bot->drive_moving = forward > 0.5f;
			return;
		}
		/* (the Warthog: round the enemy for its gunner, else at them) */
		if (bots_vehicle_occupant(vehicle_index, _bots_seat_gunner) != NONE)
		{
			real off = distance > 35.0f ? 0.2f : distance > 22.0f ? 0.9f : distance > 12.0f ? 1.5f : 2.1f;

			if (now >= bot->drive_circle_until_tick)
			{
				bot->drive_circle_sign = bots_random_real(bot) < 0.5f ? -1.0f : 1.0f;
				bot->drive_circle_until_tick = now + (long)(bots_random_seconds(bot, 8.0f, 0.3f, 5.0f, 14.0f) *
					TICKS_PER_SECOND);
			}
			direction = to_target + bot->drive_circle_sign * off;
			go = TRUE;
		}
		else if (on_foot && distance < 35.0f)
		{
			real ticks = MIN(distance / MAX(speed, 4.0f), 1.5f) * TICKS_PER_SECOND * 0.7f;

			direction = (real)atan2(target->object.position.y + target->object.translational_velocity.j * ticks -
				position->y, target->object.position.x + target->object.translational_velocity.i * ticks - position->x);
			go = TRUE;
		}
	}
	if (!go)
	{
		if ((bot->goal_kind != _bots_goal_roam && bot->goal_kind != _bots_goal_enemy) ||
			now - bot->goal_tick > TICKS_PER_SECOND * (bot->hunting ? 25 : 12) ||
			bots_distance2d(&bot->goal_point, position) < 4.0f)
		{
			/* (there: a place drivers reach) */
			if (bot->goal_kind == _bots_goal_roam && bots_distance2d(&bot->goal_point, position) < 4.0f &&
				bot->roam_index >= 0 && bot->roam_index < bots_globals.roam_point_count)
			{
				bots_globals.roam_drive_failures[bot->roam_index] = 0;
			}
			bots_pick_drive_goal(bot, position);
		}
		/* (a Warthog's driver, just in: a teammate on the way to its gun) */
		if (tick->vehicle_kind == _bots_vehicle_jeep && !tick->fighting &&
			now - bot->vehicle_entered_tick < TICKS_PER_SECOND * 8 && bots_vehicle_claimed(bot, vehicle_index, NONE))
		{
			bot->drive_moving = FALSE;
			return;
		}
		if (bots_follow_path(bot, vehicle_index, position, &direction))
		{
			direction = bots_drive_steer(bot, vehicle_index, position, direction);
			go = TRUE;
		}
		else
			bot->goal_kind = _bots_goal_none;
	}
	/* (in a fight: round what is in the way) */
	else
		direction = bots_drive_clear(vehicle_index, position, direction);
	if (go)
	{
		real off = (real)fabs(bots_angle_difference(direction, heading));

		bots_turn(bot, bots_angle_difference(direction, bot->yaw), -0.05f - bot->pitch, 10.0f * BOTS_DEGREES, 8.0f, 1.0f,
			0.0f, 0.0f);
		tick->moving = TRUE;
		tick->move_direction = bot->yaw;
		tick->throttle_scale = off < 0.6f ? 1.0f : off < 1.6f ? 0.75f : 0.5f;
	}
	bot->drive_moving = go;
}

/* how high the point is over the ground (or scenery) under it, as far as
40 units */
static real bots_height(real_point3d const *point)
{
	real_vector3d down = { 0.0f, 0.0f, -40.0f };

	return bots_vehicle_room(point, &down, NONE);
}

/* the way (yaw and pitch, radians) has room ahead: that far clear of the
level and scenery */
static boolean bots_fly_room(long vehicle_index, real_point3d const *position, real yaw, real pitch, real distance)
{
	real_vector3d way;

	way.i = (real)(cos(yaw) * cos(pitch)) * distance;
	way.j = (real)(sin(yaw) * cos(pitch)) * distance;
	way.k = (real)sin(pitch) * distance;
	return bots_vehicle_room(position, &way, vehicle_index) >= distance - 0.1f;
}

/* flying (the Banshee): its look flies it, as a player's does, full ahead.
Out of a fight, to its goal (bots_pick_drive_goal) straight, seven units
over it. In a fight, at its target as the fight aims (a strafing run: its
plasma, and the fuel rod from 15 units off every three seconds), and from
14 units off away and up for three seconds before it comes round again (a
run, not a circle about its target). Over all that, what keeps it flying: up when it is within
three and a half units of the ground, down above the map's highest place
by 15, back over the map's places from ten units past them, and round
what is ahead of it (the level, scenery: a second and a half of its speed,
ten units at least), up first, else to a side, slowing when there is no
room at all */
static void bots_bot_fly(struct bots_bot *bot, struct bots_tick *tick)
{
	struct object_datum *vehicle = object_get(tick->vehicle_index);
	real_point3d const *position = &vehicle->object.position;
	real_vector3d const *velocity = &vehicle->object.translational_velocity;
	real speed = (real)sqrt(velocity->i * velocity->i + velocity->j * velocity->j + velocity->k * velocity->k) *
		TICKS_PER_SECOND;
	real height = bots_height(position);
	real lookahead = MAX(10.0f, speed * 1.5f);
	long now = tick->now;
	real yaw = bot->yaw, pitch = bot->pitch, throttle = 1.0f;
	/* (the fight's aim stands: it turned the look at the target) */
	boolean aimed = FALSE;

	if (tick->fighting && bot->target_player_index != NONE)
	{
		struct object_datum *target = object_get(player_get(bot->target_player_index)->unit_index);
		real distance = bots_distance3d(&target->object.position, position);

		if (now >= bot->fly_break_until_tick && distance < 14.0f)
		{
			bot->fly_break_until_tick = now + TICKS_PER_SECOND * 3;
			bot->fly_break_yaw = (real)atan2(position->y - target->object.position.y,
				position->x - target->object.position.x) + bots_random_signed(bot) * 0.4f;
		}
		if (now < bot->fly_break_until_tick)
		{
			yaw = bot->fly_break_yaw;
			pitch = 0.35f;
		}
		else
		{
			aimed = TRUE;
			if (distance > 15.0f && now >= bot->heavy_shot_tick &&
				TEST_FLAG(tick->flags, _unit_control_weapon_primary_trigger_bit))
			{
				tick->flags |= FLAG(_unit_control_weapon_secondary_trigger_bit);
				bot->heavy_shot_tick = now + TICKS_PER_SECOND * 3;
			}
		}
	}
	else
	{
		real dx, dy, dz;

		if ((bot->goal_kind != _bots_goal_roam && bot->goal_kind != _bots_goal_enemy) ||
			now - bot->goal_tick > TICKS_PER_SECOND * (bot->hunting ? 25 : 12) ||
			bots_distance2d(&bot->goal_point, position) < 8.0f)
		{
			bots_pick_drive_goal(bot, position);
		}
		dx = bot->goal_point.x - position->x;
		dy = bot->goal_point.y - position->y;
		dz = bot->goal_point.z + 7.0f - position->z;
		yaw = (real)atan2(dy, dx);
		pitch = PIN((real)atan2(dz, (real)sqrt(dx * dx + dy * dy)), -0.45f, 0.45f);
	}
	/* (over the map) */
	if (position->x < bots_globals.roam_low.x - 10.0f || position->x > bots_globals.roam_high.x + 10.0f ||
		position->y < bots_globals.roam_low.y - 10.0f || position->y > bots_globals.roam_high.y + 10.0f)
	{
		yaw = (real)atan2((bots_globals.roam_low.y + bots_globals.roam_high.y) * 0.5f - position->y,
			(bots_globals.roam_low.x + bots_globals.roam_high.x) * 0.5f - position->x);
		aimed = FALSE;
	}
	/* (off the ground, under the ceiling) */
	if (height < 3.5f && pitch < 0.3f)
	{
		pitch = 0.3f;
		aimed = FALSE;
	}
	else if (position->z > bots_globals.roam_high.z + 15.0f && pitch > -0.2f)
	{
		pitch = -0.2f;
		aimed = FALSE;
	}
	/* (round what is ahead) */
	if (!bots_fly_room(tick->vehicle_index, position, yaw, pitch, lookahead))
	{
		static real const turns[][2] = { { 0.0f, 0.5f }, { 0.7f, 0.3f }, { -0.7f, 0.3f }, { 1.4f, 0.2f },
			{ -1.4f, 0.2f }, { 2.4f, 0.3f }, { -2.4f, 0.3f } };
		short index;

		aimed = FALSE;
		throttle = 0.5f;
		for (index = 0; index < (short)NUMBEROF(turns); index++)
		{
			if (bots_fly_room(tick->vehicle_index, position, yaw + turns[index][0], PIN(pitch + turns[index][1], -1.0f, 1.0f), lookahead))
			{
				yaw += turns[index][0];
				pitch = PIN(pitch + turns[index][1], -1.0f, 1.0f);
				throttle = 1.0f;
				break;
			}
		}
		if (index >= (short)NUMBEROF(turns))
			pitch = 0.8f;
	}
	if (!aimed)
	{
		bots_turn(bot, bots_angle_difference(yaw, bot->yaw), pitch - bot->pitch, 8.0f * BOTS_DEGREES, 6.0f, 1.0f, 0.0f,
			0.0f);
	}
	tick->moving = TRUE;
	tick->move_direction = bot->yaw;
	tick->throttle_scale = throttle;
}

/* in a vehicle (bots.vehicles): out of it once it is overturned (a second
on its side or roof, not a tilt on a slope); a rider
once its driver is gone two and a half seconds (the gunner keeps on its gun
in a fight) or it has stood still fifteen seconds out of one; a driver stuck
four times running (and not into that one again for a while),
badly hurt with its shield down beside an enemy in a slow vehicle (out to
fight), or the vehicle nearly destroyed (one that takes damage: the
multiplayer vehicles' vitality is none); a flyer's driver none of those
but on the ground, and once it has stood five seconds there. Else a driver drives (bots_bot_drive), a rider looks about. The
action button held a second and a half to get out, and not into a vehicle
again for six */
static void bots_bot_vehicle(struct bots_bot *bot, struct bots_tick *tick)
{
	struct unit_datum *vehicle = unit_get(tick->vehicle_index);
	real_vector3d const *velocity = &vehicle->object.translational_velocity;
	real speed = (real)sqrt(velocity->i * velocity->i + velocity->j * velocity->j) * TICKS_PER_SECOND;
	long now = tick->now;
	long *exits = NULL;
	boolean driver = tick->vehicle_part == _bots_seat_driver;
	/* (a flyer's are left on the ground alone) */
	boolean grounded = tick->vehicle_kind != _bots_vehicle_flyer || bots_height(&vehicle->object.position) < 2.5f;

	if (!bot->in_vehicle)
	{
		bot->in_vehicle = TRUE;
		bots_globals.boards[tick->vehicle_part]++;
		if (tick->vehicle_part == _bots_seat_driver)
			bots_globals.drives[tick->vehicle_kind]++;
		bot->vehicle_entered_tick = now;
		bot->vehicle_driverless_tick = NONE;
		bot->vehicle_still_tick = now;
		bot->vehicle_upright_tick = now;
		bot->goal_kind = _bots_goal_none;
		bot->path.valid = FALSE;
		bot->drive_stuck_count = 0;
		bot->drive_check_tick = 0;
		bot->drive_reverse_until_tick = 0;
		bot->drive_turn_until_tick = 0;
		bot->unstick_until_tick = 0;
		bot->vehicle_exit_until_tick = 0;
	}
	tick->moving = FALSE;
	if (now < bot->vehicle_exit_until_tick)
	{
		tick->flags |= FLAG(_unit_control_action_bit);
		return;
	}
	/* (the tally once a tick: the bots' update may run a tick's sub-steps) */
	if (now != bot->vehicle_tally_tick)
	{
		bot->vehicle_tally_tick = now;
		if (!driver)
			bots_globals.ride_ticks++;
		else if (tick->vehicle_kind == _bots_vehicle_flyer)
			bots_globals.fly_ticks++;
		else
			bots_globals.drive_ticks++;
	}
	if (driver || vehicle->unit.driver_object_index != NONE)
		bot->vehicle_driverless_tick = NONE;
	else if (bot->vehicle_driverless_tick == NONE)
		bot->vehicle_driverless_tick = now;
	if (speed > 1.0f || tick->fighting)
		bot->vehicle_still_tick = now;
	if (bots_vehicle_upright(tick->vehicle_index) || !grounded)
		bot->vehicle_upright_tick = now;
	if (now - bot->vehicle_upright_tick > TICKS_PER_SECOND)
		exits = &bots_globals.exits_overturned;
	else if (!driver && bot->vehicle_driverless_tick != NONE &&
		now - bot->vehicle_driverless_tick > TICKS_PER_SECOND * 5 / 2 &&
		(!tick->fighting || tick->vehicle_part == _bots_seat_passenger))
	{
		exits = &bots_globals.exits_driverless;
	}
	else if (!driver && now - bot->vehicle_still_tick > TICKS_PER_SECOND * 15)
		exits = &bots_globals.exits_still;
	/* (driven up to a flag or ball to take: out, for it) */
	else if (driver && grounded && speed < 6.0f && bot->goal_kind == _bots_goal_objective &&
		bot->objective_kind == _bots_objective_take && bots_distance2d(&vehicle->object.position, &bot->objective_point) < 5.0f)
	{
		exits = &bots_globals.exits_objective;
	}
	else if (driver && (bot->drive_stuck_count >= 4 ||
		(tick->vehicle_kind == _bots_vehicle_flyer && grounded && now - bot->vehicle_still_tick > TICKS_PER_SECOND * 5)))
	{
		exits = &bots_globals.exits_stuck;
		bot->vehicle_shunned_index = tick->vehicle_index;
		bot->vehicle_shunned_until_tick = now + TICKS_PER_SECOND * 30;
	}
	else if (grounded && ((driver && tick->fighting && tick->object->object.body_vitality < 0.3f &&
		tick->object->object.shield_vitality < 0.05f && tick->target_distance < 10.0f && speed < 2.0f) ||
		(vehicle->object.body_vitality > 0.0f && vehicle->object.body_vitality < 0.2f)))
	{
		exits = &bots_globals.exits_bail;
	}
	if (exits)
	{
		(*exits)++;
		bot->vehicle_exit_until_tick = now + TICKS_PER_SECOND * 3 / 2;
		bot->vehicle_rest_until_tick = now + TICKS_PER_SECOND * 6;
		tick->flags |= FLAG(_unit_control_action_bit);
		return;
	}
	/* (a Warthog passenger not carrying a flag/ball: if the turret gun is
	unmanned and the Warthog is slow, hop out and immediately re-board into
	the empty gunner seat) */
	if (tick->vehicle_part == _bots_seat_passenger && tick->vehicle_kind == _bots_vehicle_jeep &&
		!bots_objectives_carrying(bot->player_index) && vehicle->unit.driver_object_index != NONE &&
		bots_vehicle_occupant(tick->vehicle_index, _bots_seat_gunner) == NONE && speed < 4.0f &&
		now - bot->vehicle_entered_tick > TICKS_PER_SECOND * 3 / 2 &&
		(!tick->fighting || tick->target_distance > 8.0f))
	{
		real_point3d entrance;
		short gunner_seat = bots_vehicle_free_seat(tick->player->unit_index, tick->vehicle_index,
			_bots_seat_gunner, &entrance);

		if (gunner_seat != NONE && !bots_vehicle_claimed(bot, tick->vehicle_index, gunner_seat))
		{
			bot->vehicle_exit_until_tick = now + TICKS_PER_SECOND;
			bot->vehicle_rest_until_tick = 0;
			bot->vehicle_check_tick = now + TICKS_PER_SECOND / 2;
			tick->flags |= FLAG(_unit_control_action_bit);
			return;
		}
	}
	if (driver && tick->vehicle_kind == _bots_vehicle_flyer)
		bots_bot_fly(bot, tick);
	else if (driver)
		bots_bot_drive(bot, tick);
	else if (!tick->fighting)
	{
		/* (keep a passenger's watch biased forward within the seat's firing
		arc so they spot and engage enemies in view) */
		if (tick->vehicle_part == _bots_seat_passenger)
		{
			real heading = (real)atan2(vehicle->object.forward.j, vehicle->object.forward.i);

			if ((real)fabs(bots_angle_difference(bot->watch_yaw, heading)) > 75.0f * BOTS_DEGREES)
				bot->watch_yaw = heading + bots_random_signed(bot) * 45.0f * BOTS_DEGREES;
		}
		bots_bot_watch(bot, tick);
	}
}

static void bots_bot_trace(struct bots_bot *bot, long bot_index, struct bots_tick *tick)
{
	static long trace = -1;
	long now = tick->now;

	if (trace < 0)
		trace = MAX(config_integer("debug.bot_trace"), 0) * TICKS_PER_SECOND;
	if (trace <= 0 || now % trace != bot_index)
		return;
	platform_log("bots: trace %ld bot %ld at (%.1f %.1f %.1f) goal %d/%d (%.1f %.1f %.1f) s%ld path %s %d/%d%s "
		"target %ld seen %ld ago%s stuck %d yaw %.0f throttle %.2f/%.2f flags %lx searches %ld failures %ld",
		now, bot_index + 1, tick->position.x, tick->position.y, tick->position.z, (int)bot->goal_kind,
		(int)bot->objective_kind, bot->goal_point.x, bot->goal_point.y, bot->goal_point.z, bot->goal_surface_index,
		bot->path.valid ? "yes" : "no", (int)bot->path.step_index, (int)bot->path.step_count,
		bot->path.steps_finish_path ? " (all)" : "",
		bot->target_player_index == NONE ? -1L : (long)DATUM_INDEX_TO_ABSOLUTE_INDEX(bot->target_player_index),
		now - bot->target_seen_tick, tick->fighting ? " fighting" : "", (int)bot->stuck_count,
		bot->yaw / BOTS_DEGREES, tick->action->throttle.i, tick->action->throttle.j, tick->action->control_flags,
		bot->searches, bot->path_failures);
	if (tick->vehicle_index != NONE)
	{
		struct object_datum *vehicle = object_get(tick->vehicle_index);
		real_vector3d const *velocity = &vehicle->object.translational_velocity;

		platform_log("bots: trace vehicle %s part %d kind %d at (%.1f %.1f %.1f) heading %.0f speed %.1f up %.2f stuck %d "
			"moving %d", tag_get_name(vehicle->definition_index), (int)tick->vehicle_part, (int)tick->vehicle_kind,
			vehicle->object.position.x, vehicle->object.position.y, vehicle->object.position.z,
			(real)atan2(vehicle->object.forward.j, vehicle->object.forward.i) / BOTS_DEGREES,
			(real)sqrt(velocity->i * velocity->i + velocity->j * velocity->j) * TICKS_PER_SECOND, vehicle->object.up.k,
			(int)bot->drive_stuck_count, (int)bot->drive_moving);
	}
	if (tick->weapon_index != NONE)
	{
		struct weapon_datum *weapon = weapon_get(tick->weapon_index);

		platform_log("bots: trace weapon %s loaded %d total %d, aim off %.1f/%.1f degrees, distance %.1f",
			tag_get_name(weapon->definition_index), (int)weapon->weapon.magazines[0].rounds_loaded,
			(int)weapon->weapon.magazines[0].rounds_total, bot->aim_error_yaw / BOTS_DEGREES,
			bot->aim_error_pitch / BOTS_DEGREES, tick->target_distance);
	}
}

/* a bot under basic training's order (bots.h): put at its post once it has
spawned (and once the order is given), and then, but free, standing there,
going side to side or peeking out, turned to the first local player and
holding its fire; parked, its unit killed. TRUE if the order made its
controls this tick (the rest of bots_bot_update not run) */
static boolean bots_bot_ordered(struct bots_bot *bot, long bot_index, struct bots_tick *tick)
{
	struct bots_order const *order = &bots_training.orders[bot_index];
	long player_index;
	struct player_datum *player;
	real_point3d goal;
	boolean exposed;

	if (!bots_training.on)
		return FALSE;
	if (order->kind == _bots_order_park)
	{
		/* (silently and out of the scores: unit_kill_silent's and
		unit_kill_no_statistics' bits; the game spawns it no more,
		bots_player_parked) */
		if (!TEST_FLAG(tick->object->object.damage_flags, _object_dead_bit))
		{
			SET_FLAG(tick->unit->object.damage_flags, _object_die_act_of_god_silent_bit, TRUE);
			SET_FLAG(tick->unit->object.damage_flags, _object_die_act_of_god_no_statistics_bit, TRUE);
		}
		return TRUE;
	}
	if (order->has_post && bots_training.placed_unit[bot_index] != tick->player->unit_index &&
		tick->object->object.parent_object_index == NONE)
	{
		real_vector3d forward;

		forward.i = order->other.x - order->post.x;
		forward.j = order->other.y - order->post.y;
		forward.k = 0.0f;
		if (normalize3d(&forward) == 0.0f)
		{
			forward.i = (real)cos(bot->yaw);
			forward.j = (real)sin(bot->yaw);
			forward.k = 0.0f;
		}
		object_set_position(tick->player->unit_index, &order->post, &forward, NULL);
		bots_training.placed_unit[bot_index] = tick->player->unit_index;
		bot->last_position = tick->position = order->post;
		bot->stuck_position = order->post;
		bot->path.valid = FALSE;
	}
	if (order->kind == _bots_order_free)
		return FALSE;

	/* where it goes: a step from it is near enough */
	bots_order_goal(order, game_time_get() - bots_training.given_tick[bot_index], &goal, &exposed);
	if (bots_distance2d(&tick->position, &goal) > 0.3f)
	{
		tick->moving = TRUE;
		tick->move_direction = (real)atan2(goal.y - tick->position.y, goal.x - tick->position.x);
		tick->throttle_scale = order->kind == _bots_order_strafe ? 0.6f : 1.0f;
	}
	/* turned to the first local player (their head, from its eyes) */
	player_index = local_player_get_player_index(0);
	player = player_index != NONE ? player_try_and_get(player_index) : NULL;
	if (player && player->unit_index != NONE)
	{
		real_point3d head;
		real_point3d eye = tick->position;

		eye.z += 0.6f;
		unit_get_head_position(player->unit_index, &head);
		bot->yaw = (real)atan2(head.y - eye.y, head.x - eye.x);
		bot->pitch = (real)atan2(head.z - eye.z, bots_distance2d(&eye, &head));
	}
	bot->target_player_index = NONE;
	bot->fighting = FALSE;
	if (tick->moving)
	{
		real relative = bots_angle_difference(tick->move_direction, bot->yaw);

		tick->action->throttle.i = (real)cos(relative) * tick->throttle_scale;
		tick->action->throttle.j = (real)sin(relative) * tick->throttle_scale;
	}
	bot->pitch = PIN(bot->pitch, -1.4f, 1.4f);
	bot->yaw = bots_angle_difference(bot->yaw, 0.0f);
	tick->action->desired_facing.yaw = bot->yaw;
	tick->action->desired_facing.pitch = bot->pitch;
	bot->previous_control_flags = 0;
	tick->action->control_flags = 0;
	tick->action->primary_trigger = 0.0f;
	return TRUE;
}

static void bots_bot_update(struct bots_bot *bot, long bot_index, struct player_action *action)
{
	struct bots_tick tick;
	struct bots_royale_goal royale_goal;
	real vitality;

	csmemset(&tick, 0, sizeof(tick));
	csmemset(&royale_goal, 0, sizeof(royale_goal));
	tick.skill = &bots_skills[bots_globals.skill];
	/* (basic training's order may give it a skill of its own) */
	if (bot_index < BOTS_MAXIMUM && bots_training.orders[bot_index].skill >= 0 &&
		bots_training.orders[bot_index].skill < NUMBER_OF_BOTS_SKILLS)
	{
		tick.skill = &bots_skills[bots_training.orders[bot_index].skill];
	}
	/* (and its host's trait: bots_command.h) */
	else if (bot_index < BOTS_MAXIMUM && bots_command_skill(bot_index) >= 0 &&
		bots_command_skill(bot_index) < NUMBER_OF_BOTS_SKILLS)
	{
		tick.skill = &bots_skills[bots_command_skill(bot_index)];
	}
	tick.player = player_get(bot->player_index);
	tick.now = game_time_get();
	tick.throttle_scale = 1.0f;
	tick.action = action;
	csmemset(action, 0, sizeof(*action));
	action->desired_weapon_index = NONE;
	action->desired_grenade_index = NONE;
	action->desired_zoom_level = NONE;
	action->desired_facing.yaw = bot->yaw;
	action->desired_facing.pitch = bot->pitch;

	/* (Royale: aboard a Pelican, falling, downed or out, its controls are
	Royale's, bots_royale.h; on its feet again, as if spawned) */
	if (royale_active())
	{
		struct bots_royale_control control;

		csmemset(&control, 0, sizeof(control));
		control.yaw = bot->yaw;
		control.pitch = bot->pitch;
		if (bots_royale_control(bot_index, bot->player_index, &control))
		{
			bot->yaw = bots_angle_difference(control.yaw, 0.0f);
			bot->pitch = PIN(control.pitch, -1.4f, 1.4f);
			action->desired_facing.yaw = bot->yaw;
			action->desired_facing.pitch = bot->pitch;
			if (control.moving)
			{
				real relative = bots_angle_difference(control.move_yaw, bot->yaw);

				action->throttle.i = (real)cos(relative) * control.throttle;
				action->throttle.j = (real)sin(relative) * control.throttle;
			}
			action->control_flags = control.flags;
			bot->unit_index = NONE;
			bot->target_player_index = NONE;
			bot->path.valid = FALSE;
			bot->goal_kind = _bots_goal_none;
			bot->fighting = FALSE;
			bot->previous_control_flags = control.flags;
			return;
		}
	}

	if (tick.player->unit_index == NONE)
	{
		/* (dead: it forgets its fight and its path; the game respawns it) */
		bot->unit_index = NONE;
		bot->target_player_index = NONE;
		bot->path.valid = FALSE;
		bot->goal_kind = _bots_goal_none;
		bot->previous_control_flags = 0;
		bot->fighting = FALSE;
		bot->recharge_until_tick = 0;
		bot->combo_until_tick = 0;
		bots_release_power_claim(bot);
		if (bot->in_vehicle)
		{
			bots_globals.vehicle_deaths++;
			/* (dead in a Banshee: shot down, or flown into the map) */
			if (bot->in_vehicle_kind == _bots_vehicle_flyer)
			{
				bots_globals.fly_deaths++;
				if (tick.player->statistics.suicides > bot->suicides)
					bots_globals.fly_crashes++;
			}
		}
		bot->suicides = tick.player->statistics.suicides;
		bot->in_vehicle = FALSE;
		bot->vehicle_exit_until_tick = 0;
		return;
	}
	tick.unit = unit_get(tick.player->unit_index);
	tick.object = object_get(tick.player->unit_index);
	tick.position = tick.object->object.position;
	if (bot->unit_index != tick.player->unit_index)
	{
		/* (spawned: it looks the way its unit faces) */
		bot->unit_index = tick.player->unit_index;
		/* (debug.bot_player_weapon: the player's bot spawns with it in its
		hands, the trailer's snipes and rockets not a race to the map's
		few; debug.bots_weapon: every bot, to measure the bots' aim with
		one weapon) */
		if (*bots_weapon_wanted(bot))
			bots_give_weapon(tick.player->unit_index, bots_weapon_wanted(bot));
		/* (debug.bot_player_grenades: plasma grenades, four, for sticks) */
		if (bot->smooth && !strcmp(config_string("debug.bot_player_grenades"), "plasma"))
		{
			tick.unit = unit_get(tick.player->unit_index);
			tick.unit->unit.grenade_counts[0] = 0;
			tick.unit->unit.grenade_counts[1] = 4;
			tick.unit->unit.current_grenade_index = 1;
		}
		bot->yaw = (real)atan2(tick.object->object.forward.j, tick.object->object.forward.i);
		bot->pitch = 0.0f;
		bot->yaw_rate = 0.0f;
		bot->pitch_rate = 0.0f;
		bot->last_vitality = tick.object->object.body_vitality + tick.object->object.shield_vitality;
		bot->last_shield = tick.object->object.shield_vitality;
		bot->wander_yaw = bot->wander_pitch = bot->wander_spin = 0.0f;
		bot->wander_radius = 1.0f;
		bot->plan_yaw = bot->plan_pitch = 0.0f;
		bot->blow_player_index = NONE;
		bot->stuck_position = tick.position;
		bot->stuck_tick = tick.now;
		bot->stuck_count = 0;
		bot->goal_kind = _bots_goal_none;
		bot->next_look_tick = tick.now + (bot_index % 3);
		bot->survey_tick = tick.now + (bot_index % 15);
		bot->item_survey_tick = tick.now + ((bot_index * 7) % 30);
		bot->item_check_tick = tick.now + (bot_index % TICKS_PER_SECOND);
		bot->vehicle_check_tick = tick.now + ((bot_index * 11) % TICKS_PER_SECOND);
		bot->climb_until_tick = 0;
		bot->path_short = FALSE;
		bot->via_teleporter = NONE;
		bot->escape_until_tick = 0;
		bot->range_swap_tick = tick.now - TICKS_PER_SECOND * 10;
		bot->duck_until_tick = 0;
		bot->duck_next_tick = 0;
		bot->dodge_jump_tick = 0;
		bot->last_position = tick.position;
		/* (three lives of four it would drive a vehicle it finds) */
		bot->vehicle_wanted = bots_random_real(bot) < 0.75f;
	}
	/* (sent on by a teleporter it walked onto: its view turned as the
	game turns a player's, and a new path from where it came out) */
	if (bots_distance3d(&tick.position, &bot->last_position) > 3.0f &&
		tick.object->object.parent_object_index == NONE)
	{
		long index;

		for (index = 0; index < bots_globals.teleporter_count; index++)
		{
			if (bots_distance3d(&bots_globals.teleporter_exits[index], &tick.position) < 1.0f &&
				bots_distance3d(&bots_globals.teleporter_entrances[index], &bot->last_position) < 1.5f)
			{
				bot->yaw += bots_globals.teleporter_turns[index];
				bots_globals.teleports++;
				break;
			}
		}
		bot->via_teleporter = NONE;
		bot->path.valid = FALSE;
		bot->path_tick = tick.now - TICKS_PER_SECOND;
		bot->stuck_position = tick.position;
	}
	bot->last_position = tick.position;

	/* (basic training's order: only what it says) */
	if (bot_index < BOTS_MAXIMUM && bots_bot_ordered(bot, bot_index, &tick))
	{
		tick.vehicle_index = NONE;
		tick.weapon_index = NONE;
		bots_bot_trace(bot, bot_index, &tick);
		return;
	}

	/* hurt: it turns to look for who did it, its aim knocked off */
	vitality = tick.object->object.body_vitality + tick.object->object.shield_vitality;
	if (vitality < bot->last_vitality - 0.01f)
	{
		bot->hurt_tick = tick.now;
		if (!bot->steady)
		{
			bots_aim_flinch(bot, tick.skill, bot->last_vitality - vitality,
				bot->last_shield > 0.05f && tick.object->object.shield_vitality <= 0.0f);
		}
	}
	bot->last_vitality = vitality;
	bot->last_shield = tick.object->object.shield_vitality;
	if (!bot->steady)
		bots_aim_form(bot, tick.now);

	/* (in a vehicle: which, and its part) */
	tick.vehicle_index = NONE;
	if (tick.object->object.parent_object_index != NONE &&
		object_try_and_get_and_verify_type(tick.object->object.parent_object_index, _object_mask_vehicle))
	{
		tick.vehicle_index = tick.object->object.parent_object_index;
		tick.vehicle_kind = bots_vehicle_kind(tick.vehicle_index);
		tick.vehicle_part = bots_vehicle_unit_part(tick.player->unit_index);
	}
	else
	{
		bot->in_vehicle = FALSE;
		bot->vehicle_exit_until_tick = 0;
	}
	bot->suicides = tick.player->statistics.suicides;
	if (tick.vehicle_index != NONE)
		bot->in_vehicle_kind = tick.vehicle_kind;
	/* (its kills in a vehicle, for the minute line) */
	if (tick.vehicle_index != NONE && tick.player->statistics.kills[0] > bot->vehicle_kills)
		bots_globals.vehicle_kills += tick.player->statistics.kills[0] - bot->vehicle_kills;
	bot->vehicle_kills = tick.player->statistics.kills[0];

	bots_bot_look(bot, &tick);
	/* (the weapon it fires: in a vehicle, its seat's) */
	tick.weapon_index = bots_vehicle_unit_weapon(tick.player->unit_index);
	bots_tally_shots(bot, tick.weapon_index);
	bot->tally_camo_state = NONE;
	bot->tally_band = NONE;
	/* (its target in sight, once it has reacted to it: until then it goes
	on as it was, as a player who has not yet taken in who is there; a
	Warthog's driver, with nothing to fire, drives the fight
	(bots_bot_drive)) */
	if (bot->target_player_index != NONE && tick.now - bot->target_seen_tick <= TICKS_PER_SECOND / 2 &&
		(bot->steady || tick.now - bot->target_first_seen_tick >= bot->reaction_ticks))
	{
		if (!bot->smooth && tick.vehicle_part == _bots_seat_driver && tick.weapon_index == NONE)
		{
			tick.fighting = TRUE;
			tick.target_distance = bots_distance3d(&tick.position,
				&object_get(player_get(bot->target_player_index)->unit_index)->object.position);
		}
		else
			bots_bot_fight(bot, &tick);
		/* (an empty weapon: not fired, so that it can be put away for the
		other (the unit does not change weapons while it tries to fire);
		with none, a blow) */
		if (!bot->smooth && tick.fighting && tick.weapon_index != NONE &&
			(tick.vehicle_index == NONE || tick.vehicle_part == _bots_seat_passenger) &&
			bots_weapon_empty(tick.weapon_index))
		{
			tick.flags &= ~(FLAG(_unit_control_weapon_primary_trigger_bit) |
				FLAG(_unit_control_weapon_secondary_trigger_bit));
		}
		/* (a flag or ball in hand: never fired, which drops it
		(players.c's weapon_must_be_readied); struck with, as a blow) */
		if (!bot->smooth && tick.fighting && bots_objectives_carrying(bot->player_index))
		{
			tick.flags &= ~(FLAG(_unit_control_weapon_primary_trigger_bit) |
				FLAG(_unit_control_weapon_secondary_trigger_bit));
		}
	}
	/* (a camouflaged enemy it lost firing at it: fired back at; else, in a
	Glassed game with its Covenant, a Covenant unit in sight fought) */
	else if (!bots_bot_fire_back(bot, &tick))
		bots_bot_fight_covenant(bot, &tick);
	/* (in a vehicle, bots.vehicles: driving or riding) */
	if (!bot->smooth && tick.vehicle_index != NONE)
		bots_bot_vehicle(bot, &tick);
	else
	{
		/* the goal, and the path to it: Royale's first (the beam, its
		squadmate, the gulag: bots_royale.h; the beam's even in a fight),
		its fall back to recharge, else its own (while fighting, only a
		weapon close by or its team's falling back: towards it, still
		facing the enemy) */
		if (royale_active())
		{
			long last_enemy_tick = MAX(bot->target_seen_tick, bot->hurt_tick);

			bots_royale_goal(bot_index, bot->player_index, &tick.position, tick.fighting,
				tick.now - last_enemy_tick, &royale_goal);
		}
		if (royale_goal.decision && (!tick.fighting || royale_goal.in_fight) &&
			bots_royale_set_goal(bot, &royale_goal.point))
		{
			tick.goal_in_fight = royale_goal.in_fight;
		}
		else if (!bots_bot_recharge(bot, &tick))
		{
			if (!tick.fighting || bot->goal_kind == _bots_goal_item || bot->smooth || bots_unit_out_of_ammo(tick.unit))
				bots_choose_goal(bot, bot->player_index, &tick.position, tick.fighting);
			else
			{
				/* (allow boarding nearby unoccupied vehicles or teammate
				Warthog gunner seats during mid/long-range skirmishes, unless
				in a point-blank < 10 wu duel or carrying a flag) */
				if (bot->goal_kind == _bots_goal_vehicle && tick.target_distance < 8.0f &&
					bots_distance2d(&bot->goal_point, &tick.position) > 4.0f)
				{
					bot->goal_kind = _bots_goal_none;
				}
				if (!bot->smooth && bots_globals.vehicles && bot->goal_kind != _bots_goal_vehicle &&
					tick.target_distance >= 10.0f && !bots_objectives_carrying(bot->player_index) &&
					tick.now >= bot->vehicle_check_tick)
				{
					struct bots_objective skirmish_obj;
					boolean has_obj = bots_bot_objective(bot, bot->player_index, &tick.position, &skirmish_obj);

					if (!(has_obj && (skirmish_obj.urgent || skirmish_obj.kind == _bots_objective_guard)))
					{
						bot->vehicle_check_tick = tick.now + TICKS_PER_SECOND;
						bots_choose_vehicle(bot, bot->player_index, &tick.position, TRUE);
					}
				}
				if (bot->goal_kind != _bots_goal_vehicle && !bots_bot_press_on(bot, &tick))
					bots_bot_fall_back(bot, &tick);
			}
		}
		if (tick.stay && !tick.fighting)
			bots_bot_watch(bot, &tick);
		else if (!tick.fighting)
		{
			bots_bot_walk(bot, &tick);
			bots_bot_yield(bot_index, &tick);
		}
		/* (a weapon close by, a vehicle to get into, its cover or its
		team's falling back: towards it, still facing the enemy) */
		else if (!tick.stay && (bot->goal_kind == _bots_goal_item || bot->goal_kind == _bots_goal_vehicle ||
			(tick.goal_in_fight && bot->goal_kind != _bots_goal_none)))
		{
			real direction;

			if (bots_follow_path(bot, tick.player->unit_index, &tick.position, &direction))
				tick.move_direction = direction;
		}
		/* (a vehicle to get into: the last of the way, the action button) */
		if (!bot->smooth && bot->goal_kind == _bots_goal_vehicle)
			bots_bot_board(bot, &tick);
		/* (Royale: the last steps to a downed squadmate straight at them,
		the action held over them to revive them) */
		if (royale_goal.direct && !tick.fighting)
		{
			real distance = bots_distance2d(&royale_goal.point, &tick.position);

			tick.moving = distance > 0.3f;
			tick.move_direction = (real)atan2(royale_goal.point.y - tick.position.y,
				royale_goal.point.x - tick.position.x);
			tick.throttle_scale = distance > 1.0f ? 1.0f : 0.5f;
		}
		if (royale_goal.hold_action && !tick.fighting)
		{
			tick.moving = FALSE;
			tick.flags |= FLAG(_unit_control_action_bit);
		}
	}
	bot->fighting = tick.fighting;
	bots_bot_weapons(bot, &tick);
	bots_bot_jump(bot, &tick);
	bots_bot_unstick(bot, &tick);

	/* (driving, fighting: at the enemy, full ahead, as a Ghost's or a
	Warthog's driver charges) */
	if (bot->smooth && tick.fighting && tick.object->object.parent_object_index != NONE)
	{
		tick.moving = TRUE;
		tick.move_direction = bot->yaw;
		tick.throttle_scale = 1.0f;
	}
	if (tick.moving)
	{
		real relative = bots_angle_difference(tick.move_direction, bot->yaw);

		action->throttle.i = (real)cos(relative) * tick.throttle_scale;
		action->throttle.j = (real)sin(relative) * tick.throttle_scale;
	}
	bot->pitch = PIN(bot->pitch, -1.4f, 1.4f);
	bot->yaw = bots_angle_difference(bot->yaw, 0.0f);
	action->desired_facing.yaw = bot->yaw;
	action->desired_facing.pitch = bot->pitch;

	/* a press is held a moment (BOTS_PRESS_TICKS) and then released a tick
	(the jump, the grenade, the blow, the reload), as a player's buttons are;
	the trigger let go while a grenade is thrown; the trigger and the swap
	button may be held */
	{
		static short const presses[NUMBEROF(bot->press_until_ticks)] = { _unit_control_jump_bit,
			_unit_control_throw_grenade_bit, _unit_control_use_equipment_bit, _unit_control_weapon_reload_bit };
		short press;

		for (press = 0; press < (short)NUMBEROF(presses); press++)
		{
			unsigned long bit = FLAG(presses[press]);

			if (tick.now < bot->press_until_ticks[press])
				tick.flags |= bit;
			else if (bot->previous_control_flags & bit)
				tick.flags &= ~bit;
			else if (tick.flags & bit)
				bot->press_until_ticks[press] = tick.now + BOTS_PRESS_TICKS;
		}
		if (TEST_FLAG(tick.flags, _unit_control_throw_grenade_bit))
			tick.flags &= ~FLAG(_unit_control_weapon_primary_trigger_bit);
		if (TEST_FLAG(tick.flags, _unit_control_crouch_modifier_bit))
			bot->crouch_tick = tick.now;
		bot->previous_control_flags = tick.flags;
		if (TEST_FLAG(tick.flags, _unit_control_throw_grenade_bit))
			bot->throw_tick = tick.now;
		if (TEST_FLAG(tick.flags, _unit_control_use_equipment_bit))
			bot->blow_tick = tick.now;
	}
	action->control_flags = tick.flags;
	action->primary_trigger = TEST_FLAG(tick.flags, _unit_control_weapon_primary_trigger_bit) ? 1.0f : 0.0f;
	bots_bot_trace(bot, bot_index, &tick);
}

/* halo.log's line, a minute into the game and each minute on */
static void bots_report(void)
{
	long now = game_time_get();
	long count = 0, index, closed = 0;
	char line[400];
	char knowledge[80];
	char tactics[400];
	char objectives[120];
	int length = 0;

	if (bots_globals.last_report_tick != NONE && now - bots_globals.last_report_tick < TICKS_PER_SECOND * 60)
		return;
	bots_globals.last_report_tick = now;
	line[0] = 0;
	for (index = 0; index < BOTS_MAXIMUM; index++)
	{
		struct bots_bot *bot = &bots_globals.bots[index];
		struct player_datum *player = bot->player_index != NONE ? player_try_and_get(bot->player_index) : NULL;

		if (!player)
			continue;
		count++;
		if (length < (int)sizeof(line) - 40)
			length += snprintf(line + length, sizeof(line) - (size_t)length, " %ld:%d/%d", index + 1,
				(int)player->statistics.kills[0], (int)player->statistics.deaths);
	}
	if (!count)
		return;
	bots_knowledge_report(knowledge, sizeof(knowledge));
	bots_tactics_report(tactics, sizeof(tactics));
	bots_objectives_report(objectives, sizeof(objectives));
	platform_log("bots: tick %ld, %ld bots (%s): recharges %ld, health %ld, power %ld (waited %ld), regroups %ld%s%s%s",
		now, count, bots_skills[bots_globals.skill].name, bots_globals.recharges, bots_globals.health_fetches,
		bots_globals.power_fetches, bots_globals.power_waits, bots_globals.regroups, knowledge, tactics, objectives);
	platform_log("bots: tick %ld, %ld bots (%s): searches %ld (%ld failed, %ld short, %ld full, %ld unavoided, "
		"%ld unsmoothed), stuck %ld (goals given up %ld), kills/deaths%s", now, count,
		bots_skills[bots_globals.skill].name, bots_globals.searches, bots_globals.search_failures,
		bots_globals.search_partials, bots_globals.search_overflows, bots_globals.search_unavoided,
		bots_globals.search_unsmoothed, bots_globals.stuck_events, bots_globals.stuck_giveups, line);
	/* the aim's tally: each family's rounds that struck of those fired (a
	round of a shotgun's pellets counts once) */
	{
		static char const *const names[NUMBER_OF_BOTS_FAMILIES] =
		{
			"other", "assault rifle", "pistol", "sniper", "explosive", "plasma",
		};
		char aim[400];
		int aim_length = 0;
		short family;

		aim[0] = 0;
		for (family = 0; family < NUMBER_OF_BOTS_FAMILIES; family++)
		{
			long shots = bots_globals.aim_shots[family], hits = bots_globals.aim_hits[family];

			if ((!shots && !hits) || aim_length >= (int)sizeof(aim) - 60)
				continue;
			aim_length += snprintf(aim + aim_length, sizeof(aim) - (size_t)aim_length, ", %s %ld/%ld (%ld%%)",
				names[family], hits, shots, shots ? hits * 100 / shots : 0L);
		}
		if (bots_globals.aim_shots[_bots_family_sniper] && aim_length < (int)sizeof(aim) - 60)
		{
			snprintf(aim + aim_length, sizeof(aim) - (size_t)aim_length, ", sniper on the head %ld/%ld",
				bots_globals.aim_head_shots, bots_globals.aim_shots[_bots_family_sniper]);
		}
		platform_log("bots: tick %ld, aim (%s): hits/rounds%s", now, bots_skills[bots_globals.skill].name,
			aim[0] ? aim : ", none");
		/* (by the target's distance, under 5, 10, 20 units and further:
		those not camouflaged, and those camouflaged) */
		{
			char range[400];
			int range_length = 0;
			short camouflaged, band;

			for (camouflaged = 0; camouflaged < 2; camouflaged++)
			{
				range_length += snprintf(range + range_length, sizeof(range) - (size_t)range_length, "%s",
					camouflaged ? "; camouflaged" : "");
				for (band = 0; band < BOTS_CAMO_BANDS; band++)
				{
					range_length += snprintf(range + range_length, sizeof(range) - (size_t)range_length, " %ld/%ld",
						bots_globals.range_hits[camouflaged][band], bots_globals.range_shots[camouflaged][band]);
				}
			}
			platform_log("bots: tick %ld, aim (%s) by distance <5 <10 <20 more: hits/rounds%s", now,
				bots_skills[bots_globals.skill].name, range);
		}
		platform_log("bots: tick %ld, habits: combos %ld (grenade-shoot %ld, grenade-blow %ld, shoot-blow %ld), "
			"blows %ld, dodges %ld, jumps %ld, crouches %ld, teleports %ld", now,
			bots_globals.combos[_bots_combo_grenade_shoot] + bots_globals.combos[_bots_combo_grenade_blow] +
				bots_globals.combos[_bots_combo_shoot_blow],
			bots_globals.combos[_bots_combo_grenade_shoot], bots_globals.combos[_bots_combo_grenade_blow],
			bots_globals.combos[_bots_combo_shoot_blow], bots_globals.blows, bots_globals.dodges,
			bots_globals.jumps, bots_globals.crouches, bots_globals.teleports);
	}
	/* active camouflage (bots_camo_*), once a bot has seen a camouflaged
	enemy: by the enemy's state, the looks at one not yet noticed and those
	it was noticed at, by distance (under 5, 10, 20 units, further); the
	looks at one fought and those it was lost at; the rounds fired at one
	and the ticks they struck; the shots of one lost fired back at */
	{
		static char const *const states[NUMBER_OF_BOTS_CAMO_STATES] = { "still", "walking", "running", "giveaway" };
		char camo[600];
		int camo_length = 0;
		short state, band;
		long seen = 0;

		camo[0] = 0;
		for (state = 0; state < NUMBER_OF_BOTS_CAMO_STATES; state++)
		{
			seen += bots_globals.camo_tracks[state];
			for (band = 0; band < BOTS_CAMO_BANDS; band++)
				seen += bots_globals.camo_looks[state][band];
		}
		for (state = 0; seen && state < NUMBER_OF_BOTS_CAMO_STATES && camo_length < (int)sizeof(camo) - 120; state++)
		{
			camo_length += snprintf(camo + camo_length, sizeof(camo) - (size_t)camo_length, "; %s noticed",
				states[state]);
			for (band = 0; band < BOTS_CAMO_BANDS; band++)
			{
				camo_length += snprintf(camo + camo_length, sizeof(camo) - (size_t)camo_length, " %ld/%ld",
					bots_globals.camo_notices[state][band], bots_globals.camo_looks[state][band]);
			}
			camo_length += snprintf(camo + camo_length, sizeof(camo) - (size_t)camo_length,
				", lost %ld/%ld, hits/rounds %ld/%ld", bots_globals.camo_losses[state], bots_globals.camo_tracks[state],
				bots_globals.camo_hits[state], bots_globals.camo_shots[state]);
		}
		if (seen)
		{
			platform_log("bots: tick %ld, camo (%s): looks by distance <5 <10 <20 more%s; shots fired back at %ld", now,
				bots_skills[bots_globals.skill].name, camo, bots_globals.camo_fire_backs);
		}
	}
	/* the vehicles: the seats taken, the seconds driven and ridden, the
	kills and deaths in them, the ways out, and the places drivers no longer
	go to */
	for (index = 0; index < bots_globals.roam_point_count; index++)
	{
		if (bots_globals.roam_outdoors[index] && !bots_drive_place_open(index))
			closed++;
	}
	if (bots_globals.vehicles || bots_globals.boards[_bots_seat_driver] || bots_globals.boards[_bots_seat_gunner] ||
		bots_globals.boards[_bots_seat_passenger])
	{
		platform_log("bots: tick %ld, vehicles: driven %ld (Warthog %ld, Ghost %ld, Scorpion %ld, Banshee %ld), "
			"gunned %ld, ridden %ld, flipped %ld; seconds driving %ld, riding %ld; kills %ld, deaths %ld; out overturned "
			"%ld, stuck %ld, no driver %ld, standing %ld, bailing %ld; flying %ld seconds, deaths %ld (their own %ld); "
			"seconds getting unstuck %ld; places closed to drivers %ld", now,
			bots_globals.boards[_bots_seat_driver],
			bots_globals.drives[_bots_vehicle_jeep], bots_globals.drives[_bots_vehicle_scout],
			bots_globals.drives[_bots_vehicle_tank], bots_globals.drives[_bots_vehicle_flyer],
			bots_globals.boards[_bots_seat_gunner],
			bots_globals.boards[_bots_seat_passenger], bots_globals.boards[_bots_seat_none],
			bots_globals.drive_ticks / TICKS_PER_SECOND, bots_globals.ride_ticks / TICKS_PER_SECOND,
			bots_globals.vehicle_kills, bots_globals.vehicle_deaths, bots_globals.exits_overturned,
			bots_globals.exits_stuck, bots_globals.exits_driverless, bots_globals.exits_still, bots_globals.exits_bail,
			bots_globals.fly_ticks / TICKS_PER_SECOND, bots_globals.fly_deaths, bots_globals.fly_crashes,
			bots_globals.unstick_ticks / TICKS_PER_SECOND, closed);
	}
}

/* ---------- the campaign bot (debug.campaign_bot)

A benchmark's driver for the campaign (docs/campaign_bot.md): the first
local player of a level of this computer alone played by code, on the
game's clock and nothing else, so that two runs of a level play the same
(its input is in the demo recorded, as any player's: players.c). It fights
with bots_hunt's choice and aim, and walks a route (debug.campaign_bot_route:
a file of places) by the bots' path search; at a place of a "hold" line it
stops, faces the way the line says for its seconds, then walks on. Seated
in a seat that has not moved for 5 seconds (a10's cryo tube, a landed
Pelican) it presses the action button every 2 seconds; stuck (under a unit
moved in 2 seconds) it jumps and steps aside a second. halo.log has a line
for each place reached or given up, its position every 5 seconds, each
checkpoint saved or reverted to (bots_campaign_note_event), and the end
(debug.campaign_bot_seconds), each with its tick. Off, nothing here runs */

#define CAMPAIGN_BOT_MAXIMUM_PLACES 64
/* (a place reached: within this across, and from below to above it) */
#define CAMPAIGN_BOT_REACH 1.5f
#define CAMPAIGN_BOT_REACH_BELOW 4.5f
#define CAMPAIGN_BOT_REACH_ABOVE 3.0f
/* (a place given up: this long walking toward it, the fights not counted) */
#define CAMPAIGN_BOT_GIVE_UP_TICKS (TICKS_PER_SECOND * 60)
/* (a fight this long without coming nearer the place: on while firing) */
#define CAMPAIGN_BOT_FIGHT_TICKS (TICKS_PER_SECOND * 10)

boolean cinematic_in_progress(void);
void platform_request_quit(void);
double config_real(char const *name);

struct campaign_bot_place
{
	char name[32];
	real_point3d point;
	boolean hold;
	real yaw, pitch;
	long hold_ticks;
};

static struct
{
	/* (begun again each level: bots_initialize_for_new_map) */
	boolean started;
	boolean ended;
	long place_count;
	struct campaign_bot_place places[CAMPAIGN_BOT_MAXIMUM_PLACES];
	long place_index;
	/* the ticks the bot has played (the time limit's: a revert takes the
	game's clock back, not these) */
	long ticks;
	long last_tick;
	long unit_index;
	real yaw, pitch;
	struct bots_bot bot;
	/* the place's walk (the fights not counted), holding until (NONE: not),
	fighting since (NONE: not) and the nearest it came in the fight */
	long walk_ticks;
	long hold_until;
	long fight_since;
	real fight_best_distance;
	boolean fighting;
	real_point3d target;
	/* stuck: where it was 2 seconds ago, a side step's end and side */
	real_point3d stuck_position;
	long stuck_tick;
	long side_until;
	real side;
	/* seated: the seat's position, still since (NONE: not seated) */
	real_point3d seat_position;
	long seat_tick;
} bots_campaign;

static void bots_campaign_load_route(char const *path)
{
	FILE *file;
	char line[256];
	long number = 0;

	bots_campaign.place_count = 0;
	if (!*path)
	{
		platform_log("campaign bot: no route (debug.campaign_bot_route): it fights, and walks on ahead");
		return;
	}
	file = fopen(path, "r");
	if (!file)
	{
		platform_log("campaign bot: the route %s cannot be read: it fights, and walks on ahead", path);
		return;
	}
	while (fgets(line, sizeof(line), file))
	{
		struct campaign_bot_place place;
		char kind[16];
		double x, y, z, yaw = 0.0, pitch = 0.0, seconds = 0.0;
		int count;

		number++;
		csmemset(&place, 0, sizeof(place));
		count = sscanf(line, "%15s %31s %lf %lf %lf %lf %lf %lf", kind, place.name, &x, &y, &z, &yaw, &pitch,
			&seconds);
		if (count <= 0 || kind[0] == '#')
			continue;
		if (!((!strcmp(kind, "place") && count == 5) || (!strcmp(kind, "hold") && count == 8)) ||
			bots_campaign.place_count >= CAMPAIGN_BOT_MAXIMUM_PLACES)
		{
			platform_log("campaign bot: %s line %ld not taken: \"place <name> <x> <y> <z>\" or "
				"\"hold <name> <x> <y> <z> <yaw> <pitch> <seconds>\", at most %d", path, number,
				CAMPAIGN_BOT_MAXIMUM_PLACES);
			continue;
		}
		place.point.x = (real)x;
		place.point.y = (real)y;
		place.point.z = (real)z;
		place.hold = !strcmp(kind, "hold");
		place.yaw = (real)yaw * BOTS_DEGREES;
		place.pitch = (real)pitch * BOTS_DEGREES;
		place.hold_ticks = (long)(seconds * TICKS_PER_SECOND + 0.5);
		bots_campaign.places[bots_campaign.place_count++] = place;
	}
	fclose(file);
	platform_log("campaign bot: route %s, %ld places", path, bots_campaign.place_count);
}

/* a turn toward an angle, at most 360 degrees a second */
static real bots_campaign_turn(real from, real to)
{
	real turn = 360.0f * BOTS_DEGREES / TICKS_PER_SECOND;

	return from + PIN(bots_angle_difference(to, from), -turn, turn);
}

static void bots_campaign_next_place(char const *how)
{
	struct campaign_bot_place const *place = &bots_campaign.places[bots_campaign.place_index];

	platform_log("campaign bot: tick %ld, place %ld of %ld, %s, %s", game_time_get(), bots_campaign.place_index + 1,
		bots_campaign.place_count, place->name, how);
	bots_campaign.place_index++;
	bots_campaign.walk_ticks = 0;
	bots_campaign.hold_until = NONE;
	bots_campaign.fight_since = NONE;
	bots_campaign.bot.goal_kind = _bots_goal_none;
	bots_campaign.bot.path.valid = FALSE;
	if (bots_campaign.place_index == bots_campaign.place_count)
		platform_log("campaign bot: tick %ld, route done: it fights where it stands", game_time_get());
}

static void bots_campaign_reset(void)
{
	bots_campaign.started = FALSE;
}

/* a checkpoint saved, reverted to or loaded (game_state.c's events), logged
with its tick while the campaign bot plays */
void bots_campaign_note_event(char const *event)
{
	if (bots_campaign.started && !bots_campaign.ended && game_time_initialized())
		platform_log("campaign bot: tick %ld, %s", game_time_get(), event);
}

static void bots_campaign_update(struct player_action *actions)
{
	long player_index = local_player_get_player_index(0);
	long absolute_index, now, unit_index;
	struct player_datum *player;
	struct player_action *action;
	struct object_datum *object;
	struct unit_datum *unit;
	real_point3d position;
	real_euler_angles2d facing, aimed;
	float forward, strafe;
	boolean found, fire, moving = FALSE, seated;
	real move_direction = 0.0f;
	unsigned long flags = 0;

	/* (a game of this computer alone, or a network co-op game it hosts: the
	stress test's, benchmark.c, its host's first player) */
	if (!config_boolean("debug.campaign_bot") || !global_scenario || global_scenario->type != _scenario_type_solo ||
		(game_connection() != _game_connection_local && game_connection() != _game_connection_network_server) ||
		player_index == NONE)
	{
		return;
	}
	absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);
	if (absolute_index < 0 || absolute_index >= HALO_PORT_MAXIMUM_NETWORK_PLAYERS)
		return;
	now = game_time_get();
	if (!bots_campaign.started)
	{
		csmemset(&bots_campaign, 0, sizeof(bots_campaign));
		bots_campaign.started = TRUE;
		bots_campaign.unit_index = NONE;
		bots_campaign.hold_until = NONE;
		bots_campaign.fight_since = NONE;
		bots_campaign.seat_tick = NONE;
		bots_campaign.last_tick = now;
		platform_log("campaign bot: tick %ld, playing %s, %.0f seconds (debug.campaign_bot)", now,
			global_scenario_index != NONE ? tag_get_name(global_scenario_index) : "?",
			config_real("debug.campaign_bot_seconds"));
		bots_campaign_load_route(config_string("debug.campaign_bot_route"));
	}
	if (bots_campaign.ended)
		return;
	/* (a revert: the game's clock taken back; the walk to the place and its
	timers begin again from there) */
	if (now < bots_campaign.last_tick)
	{
		bots_campaign.unit_index = NONE;
		bots_campaign.hold_until = NONE;
		bots_campaign.fight_since = NONE;
		bots_campaign.walk_ticks = 0;
	}
	bots_campaign.last_tick = now;
	bots_campaign.ticks++;
	if (config_real("debug.campaign_bot_seconds") > 0.0 &&
		bots_campaign.ticks > (long)(config_real("debug.campaign_bot_seconds") * TICKS_PER_SECOND))
	{
		bots_campaign.ended = TRUE;
		platform_log("campaign bot: tick %ld, %ld ticks played, %ld of %ld places passed: quitting", now,
			bots_campaign.ticks - 1, bots_campaign.place_index, bots_campaign.place_count);
		platform_request_quit();
		return;
	}

	action = &actions[absolute_index];
	csmemset(action, 0, sizeof(*action));
	action->desired_weapon_index = NONE;
	action->desired_grenade_index = NONE;
	action->desired_zoom_level = NONE;
	action->desired_facing.yaw = bots_campaign.yaw;
	action->desired_facing.pitch = bots_campaign.pitch;
	player = player_get(player_index);
	unit_index = player->unit_index;
	if (unit_index == NONE)
	{
		bots_campaign.unit_index = NONE;
		return;
	}
	object = object_get(unit_index);
	unit = unit_get(unit_index);
	position = object->object.position;
	seated = object->object.parent_object_index != NONE;
	if (bots_campaign.unit_index != unit_index)
	{
		/* (a new unit, or the same after a revert: it looks the way the unit
		aims, and finds its way again) */
		bots_campaign.unit_index = unit_index;
		bots_campaign.yaw = (real)atan2(unit->unit.aiming_vector.j, unit->unit.aiming_vector.i);
		bots_campaign.pitch = 0.0f;
		/* (the bots' walk's state alone: no random numbers, which are the
		network game's) */
		csmemset(&bots_campaign.bot, 0, sizeof(bots_campaign.bot));
		bots_campaign.bot.player_index = player_index;
		bots_campaign.bot.unit_index = unit_index;
		bots_campaign.bot.index = BOTS_MAXIMUM + 1;
		bots_campaign.bot.smooth = TRUE;
		bots_campaign.bot.via_teleporter = NONE;
		bots_campaign.bot.target_player_index = NONE;
		bots_campaign.bot.target_last_surface_index = NONE;
		bots_campaign.bot.goal_surface_index = NONE;
		bots_campaign.bot.power_item_index = NONE;
		bots_campaign.bot.cover_surface_index = NONE;
		bots_campaign.stuck_position = position;
		bots_campaign.stuck_tick = now;
		bots_campaign.seat_tick = NONE;
		bots_campaign.side_until = 0;
		bots_campaign.side = 1.0f;
		action->desired_facing.yaw = bots_campaign.yaw;
		action->desired_facing.pitch = bots_campaign.pitch;
	}
	/* (the walkable surfaces once a level is in, those with no room above
	closed a few a tick, as for the bots) */
	if (!bots_globals.map_ready)
		bots_prepare_map();
	bots_globals.tick_searches = 0;
	bots_paths_scan();

	/* (where it is, every 5 seconds; fighting as of the last tick) */
	if (bots_campaign.ticks % (TICKS_PER_SECOND * 5) == 0)
	{
		char fight[64] = "not fighting";

		if (bots_campaign.fighting)
		{
			snprintf(fight, sizeof(fight), "fighting one at %.1f %.1f %.1f", (double)bots_campaign.target.x,
				(double)bots_campaign.target.y, (double)bots_campaign.target.z);
		}
		platform_log("campaign bot: tick %ld, at %.2f %.2f %.2f, place %ld of %ld, %s, body %.2f shield %.2f%s%s", now,
			(double)position.x, (double)position.y, (double)position.z,
			MIN(bots_campaign.place_index + 1, bots_campaign.place_count), bots_campaign.place_count, fight,
			(double)object->object.body_vitality, (double)object->object.shield_vitality, seated ? ", seated" : "",
			cinematic_in_progress() ? ", in a cutscene" : "");
	}
	/* (a cutscene: the input taken by none) */
	bots_campaign.fighting = FALSE;
	if (cinematic_in_progress())
		return;

	/* (seated in a seat that stays still: out with the action button) */
	if (seated)
	{
		struct object_datum *seat = object_get(object->object.parent_object_index);

		if (bots_campaign.seat_tick == NONE ||
			bots_distance3d(&seat->object.position, &bots_campaign.seat_position) > 0.1f)
		{
			bots_campaign.seat_position = seat->object.position;
			bots_campaign.seat_tick = now;
		}
		else if (now - bots_campaign.seat_tick >= TICKS_PER_SECOND * 5 &&
			(now - bots_campaign.seat_tick) % (TICKS_PER_SECOND * 2) < BOTS_PRESS_TICKS)
		{
			flags |= FLAG(_unit_control_action_bit);
		}
	}
	else
		bots_campaign.seat_tick = NONE;

	/* the fight: bots_hunt's target and aim */
	facing.yaw = bots_campaign.yaw;
	facing.pitch = bots_campaign.pitch;
	fire = bots_hunt_from(player_index, &facing, &aimed, &forward, &strafe, &found, &bots_campaign.target, TRUE);
	if (found)
	{
		bots_campaign.yaw = aimed.yaw;
		bots_campaign.pitch = aimed.pitch;
		if (fire)
			flags |= FLAG(_unit_control_weapon_primary_trigger_bit);
	}

	/* the route */
	if (bots_campaign.place_index < bots_campaign.place_count && !seated)
	{
		struct campaign_bot_place const *place = &bots_campaign.places[bots_campaign.place_index];
		real distance = bots_distance2d(&place->point, &position);
		real height = position.z - place->point.z;

		if (bots_campaign.hold_until != NONE)
		{
			/* (holding the pose: no fight turns it) */
			bots_campaign.yaw = bots_campaign_turn(bots_campaign.yaw, place->yaw);
			bots_campaign.pitch = bots_campaign_turn(bots_campaign.pitch, place->pitch);
			flags &= ~FLAG(_unit_control_weapon_primary_trigger_bit);
			found = FALSE;
			if (now >= bots_campaign.hold_until)
				bots_campaign_next_place("held");
		}
		else if (distance < CAMPAIGN_BOT_REACH && height > -CAMPAIGN_BOT_REACH_BELOW &&
			height < CAMPAIGN_BOT_REACH_ABOVE)
		{
			if (place->hold)
			{
				platform_log("campaign bot: tick %ld, place %ld of %ld, %s, reached: holding %.1f seconds", now,
					bots_campaign.place_index + 1, bots_campaign.place_count, place->name,
					(double)place->hold_ticks / TICKS_PER_SECOND);
				bots_campaign.hold_until = now + place->hold_ticks;
			}
			else
				bots_campaign_next_place("reached");
		}
		else
		{
			/* (fighting: as bots_hunt moves, unless the fight has gone on
			this long without coming nearer: on, while firing) */
			boolean walk = !found;

			if (found)
			{
				if (bots_campaign.fight_since == NONE || distance < bots_campaign.fight_best_distance - 1.0f)
				{
					bots_campaign.fight_since = now;
					bots_campaign.fight_best_distance = distance;
				}
				walk = now - bots_campaign.fight_since >= CAMPAIGN_BOT_FIGHT_TICKS;
			}
			else
				bots_campaign.fight_since = NONE;
			if (walk && ++bots_campaign.walk_ticks >= CAMPAIGN_BOT_GIVE_UP_TICKS)
			{
				bots_campaign_next_place("given up (not reached in 60 seconds of walking)");
			}
			else if (walk)
			{
				real_point3d ground;
				long surface_index = bots_point_ground(&place->point, &ground);

				if (surface_index != NONE)
					bots_set_goal(&bots_campaign.bot, _bots_goal_objective, &ground, surface_index);
				if (surface_index == NONE ||
					!bots_follow_path(&bots_campaign.bot, unit_index, &position, &move_direction))
				{
					move_direction = (real)atan2(place->point.y - position.y, place->point.x - position.x);
				}
				moving = TRUE;
				if (!found)
				{
					bots_campaign.yaw = bots_campaign_turn(bots_campaign.yaw, move_direction);
					bots_campaign.pitch = bots_campaign_turn(bots_campaign.pitch, 0.0f);
				}
			}
		}
	}

	/* the throttle: the walk's, else bots_hunt's (with no route, on ahead
	when there is no target) */
	if (moving)
	{
		real relative = bots_angle_difference(move_direction, bots_campaign.yaw);

		action->throttle.i = (real)cos(relative);
		action->throttle.j = (real)sin(relative);
	}
	else if (!seated && bots_campaign.hold_until == NONE && (found || bots_campaign.place_count == 0))
	{
		action->throttle.i = forward;
		action->throttle.j = -strafe;
	}

	/* stuck: a jump and a side step of a second, the other way each time */
	if (!seated && bots_campaign.hold_until == NONE && (action->throttle.i != 0.0f || action->throttle.j != 0.0f))
	{
		if (now < bots_campaign.side_until)
			action->throttle.j = bots_campaign.side;
		else if (now - bots_campaign.stuck_tick >= TICKS_PER_SECOND * 2)
		{
			if (bots_distance3d(&position, &bots_campaign.stuck_position) < 1.0f)
			{
				flags |= FLAG(_unit_control_jump_bit);
				bots_campaign.side = -bots_campaign.side;
				bots_campaign.side_until = now + TICKS_PER_SECOND;
				bots_campaign.bot.path.valid = FALSE;
			}
			bots_campaign.stuck_position = position;
			bots_campaign.stuck_tick = now;
		}
	}
	else
	{
		bots_campaign.stuck_position = position;
		bots_campaign.stuck_tick = now;
	}

	bots_campaign.pitch = PIN(bots_campaign.pitch, -1.4f, 1.4f);
	bots_campaign.yaw = bots_angle_difference(bots_campaign.yaw, 0.0f);
	action->desired_facing.yaw = bots_campaign.yaw;
	action->desired_facing.pitch = bots_campaign.pitch;
	action->control_flags = flags;
	action->primary_trigger = TEST_FLAG(flags, _unit_control_weapon_primary_trigger_bit) ? 1.0f : 0.0f;
	bots_campaign.fighting = found;
	/* (the view drawn turned with it, as debug.bot_player's) */
	{
		real_vector3d view;

		vector3d_from_euler_angles2d(&view, &action->desired_facing);
		bots_player_set_facing(&view);
	}
}

void bots_update_actions(struct player_action *actions)
{
	struct data_iterator iterator;
	struct player_datum *player;
	long count = 0;

	/* (the campaign's: debug.campaign_bot) */
	if (!game_engine_running())
	{
		bots_campaign_update(actions);
		return;
	}
	/* (the host's alone: a client replays the bots from the host's input) */
	if (!global_network_game_server_get() ||
		game_connection() != _game_connection_network_server)
	{
		return;
	}
	bots_settings_read();
	/* (the host's lines since the last tick: its orders and traits, at the
	tick's start, before any bot: bots_command.h) */
	bots_command_tick_begin();
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		long bot_index;
		long absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);
		struct bots_bot *bot;

		if (player->local_player_index == 0 && bots_settings.bot_player)
		{
			bot_index = BOTS_MAXIMUM;
			bot = &bots_globals.player_bot;
		}
		/* (and not a bot that left the game in progress, whose datum stays
		for the scores: bots_network_player's machine may be another's now) */
		else if (player->local_player_index != NONE || player->quit_out_of_game ||
			!bots_machine_is_bot(player->network_player_data.machine_index))
		{
			continue;
		}
		else
		{
			bot_index = player->network_player_data.machine_index - BOTS_FIRST_MACHINE;
			bot = &bots_globals.bots[bot_index];
		}
		/* (the roaming places and the walkable surfaces once a game has
		bots; the skill once a tick) */
		if (!count)
		{
			if (!bots_globals.map_ready)
				bots_prepare_map();
			bots_globals.skill = bots_skill();
			/* (none in basic training: its bots stay where it puts them) */
			bots_globals.vehicles = !bots_training.on && bots_settings.vehicles &&
				bots_globals.roam_outdoors_count >= 4 &&
				bots_distance2d(&bots_globals.roam_low, &bots_globals.roam_high) >= 80.0f;
			bots_globals.tick_searches = 0;
			bots_paths_scan();
			bots_tally_hits(game_time_get());
			/* (what the bots know: their players, the reports on their
			way, the items at their spawns; what the teams know: the
			deaths since the last tick) */
			bots_knowledge_tick_begin();
			bots_tactics_tick_begin();
			bots_objectives_tick_begin();
		}
		if (bot->player_index != iterator.datum_index)
			bots_bot_reset(bot, iterator.datum_index, bot_index);
		if (absolute_index >= 0 && absolute_index < HALO_PORT_MAXIMUM_NETWORK_PLAYERS)
		{
			bots_bot_update(bot, bot_index, &actions[absolute_index]);
			if (bot != &bots_globals.player_bot)
			{
				bots_tactics_bot_done(bot_index, iterator.datum_index, bot->fighting ? bot->target_player_index : NONE,
					TEST_FLAG(actions[absolute_index].control_flags, _unit_control_weapon_primary_trigger_bit));
			}
			/* (a network game's: the clients are given it as the input the
			host's tick ran, which they replay the bot by) */
			if (bot != &bots_globals.player_bot)
				update_server_take_bot_action(absolute_index, &actions[absolute_index]);
			/* (debug.bot_player: the view turned with the bot's aim, which
			the unit follows, as a player's view leads its unit's; the
			camera is the player's control's facing, not the action's) */
			if (bot == &bots_globals.player_bot)
			{
				real_vector3d facing;

				vector3d_from_euler_angles2d(&facing, &actions[absolute_index].desired_facing);
				bots_player_set_facing(&facing);
			}
		}
		count++;
	}
	if (count)
	{
		bots_globals.ticks++;
		bots_report();
	}
}
