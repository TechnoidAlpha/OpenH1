/* glassed_ai_rules.h: the AI's settings and rules as plain data
(port/linux/game/glassed_ai_rules.c)

What glassed_ai.c's two test settings may hold, and what they mean:
HALO_GLASSED_AI_TEST (off, none, <encounter> or <encounter>:<delay>) and
HALO_GLASSED_AI_KILL (<seconds>). Strict: a value is taken whole or not at
all. The players' teams while the AI is on; the match's draw of the
Covenant's squads; and which units a bot may fight. The Marines' rules:
who is whose enemy, the share of damage between the two sides' AI, when
their fight starts, and the test's switch (HALO_GLASSED_MARINES_TEST). How
hard the fire hits a followed unit. Only basic types
(boolean, char, short, long, NONE), so the asset-free harness compiles it
(tools/harness/tests/test_glassed_ai_rules.py). */
#ifndef HALO_GLASSED_AI_RULES_H
#define HALO_GLASSED_AI_RULES_H

/* an encounter's name, as the level's encounters are named (TAG_STRING_LENGTH) */
#define GLASSED_AI_TEST_NAME_MAXIMUM 31
/* seconds from PLAY's start to the placement */
#define GLASSED_AI_TEST_DEFAULT_DELAY 5
#define GLASSED_AI_TEST_MAXIMUM_DELAY 120
/* seconds from the placement to the test kill */
#define GLASSED_AI_KILL_MINIMUM 1
#define GLASSED_AI_KILL_MAXIMUM 300
/* the players' teams while the test is on: 10 + slot, past the ten teams of
the allegiance table (game_allegiance.c's NUMBER_OF_GAME_TEAMS), so no
player is on the Covenant's team (3) or any other AI's, and every player
stays every other's enemy; for slots 0 to 117 only, so a team stays at 127
at most (a player's team is a signed char, Slayer's team_score has 128, and
a client takes an object's owner team in 0 to 127 alone) */
#define GLASSED_AI_PLAYER_TEAM_FIRST 10
#define GLASSED_AI_TEAM_SLOTS 118
/* game.h's Covenant team, and its human one, the Marines' */
#define GLASSED_AI_TEAM_COVENANT 3
#define GLASSED_AI_TEAM_MARINES 2
/* the Marines' turned bits, one a slot of the players' teams (10 + slot) */
#define GLASSED_AI_PROVOKED_BYTES ((GLASSED_AI_TEAM_SLOTS + 7) / 8)
/* the Marines' fight with the squad they fight: it starts this many seconds
after the drop begins; it is real for this long after the last person leaves
(held until then: no AI hurts the two groups); and after this long with no hit
either way each side is told of the other again */
#define GLASSED_AI_FIGHT_START_SECONDS 2
#define GLASSED_AI_FIGHT_LINGER_SECONDS 10
#define GLASSED_AI_FIGHT_QUIET_SECONDS 5
/* the Marines' test's seconds (match seconds) */
#define GLASSED_AI_MARINES_TEST_MAXIMUM_SECOND 900
/* the Covenant's squads: the most the island file lists (royale.h's
ROYALE_GLASSED_MAXIMUM_COVENANT), how many a match draws of them, and the
players past which it draws one more, and another */
#define GLASSED_AI_SQUADS_LISTED_MAXIMUM 16
#define GLASSED_AI_SQUADS_DRAWN 3
#define GLASSED_AI_SQUADS_PLAYERS_MORE 8
#define GLASSED_AI_SQUADS_PLAYERS_MOST 12

struct glassed_ai_test
{
	/* FALSE for none: the AI's gate opens and nothing is placed */
	boolean place;
	/* the encounter placed (letters, digits and _), when placing */
	char encounter[GLASSED_AI_TEST_NAME_MAXIMUM + 1];
	/* seconds after PLAY begins, when placing */
	long delay_seconds;
	/* off: no AI at all, whatever the gametype says (then place is FALSE) */
	boolean off;
};

/* HALO_GLASSED_MARINES_TEST: off (no Marines, whatever the gametype says),
or a player's slot and three match seconds: from watch the host stands that
player outside the fight's start radius, looking on; at step inside it; at
provoke (NONE for none) that player's own machine hits the nearest Marine */
struct glassed_ai_marines_test
{
	boolean off;
	long slot;
	long watch_second;
	long step_second;
	long provoke_second;
};

/* the Covenant's sight: how near a player on the ground a guard with a clear
line to them must be to be told of them (world units) */
#define GLASSED_AI_SIGHT_RADIUS 20.0f
/* the Covenant's sight: a player's active camouflage above this is not seen
(the game's own perception's line) */
#define GLASSED_AI_SIGHT_CAMOUFLAGE 0.5f

/* HALO_GLASSED_SIGHT_TEST: a player's slot, a match second, and open or
cover: from that second the host stands that player near a guard of the
drawn squads, in its plain view (open) or behind cover from every guard
near (cover), and logs each second what the guards do */
#define GLASSED_AI_SIGHT_TEST_MAXIMUM_SECOND 900
struct glassed_ai_sight_test
{
	long slot;
	long second;
	boolean cover;
};

/* HALO_GLASSED_AI_TEST's value: TRUE, out filled, only for off, none,
<encounter> or <encounter>:<delay> (the name 1 to 31 letters, digits and _,
the delay whole seconds 0 to 120, 5 if left out); FALSE, out untouched, for
anything else */
boolean glassed_ai_test_parse(char const *value, struct glassed_ai_test *out);
/* HALO_GLASSED_AI_KILL's value: TRUE, seconds filled, only for whole
seconds 1 to 300; FALSE, seconds untouched, for anything else */
boolean glassed_ai_kill_parse(char const *value, long *seconds);
/* a player's team while the test is on: 10 + slot for slots 0 to 117, NONE
for any other slot */
long glassed_ai_player_team(long slot);
/* (the host's, at the drop) how many squads of the Covenant a match of so
many players wants */
short glassed_ai_squads_wanted(short players);
/* (the host's, at the drop) the match's squads of the Covenant: wanted of
the listed ones (fewer when fewer are listed), each from those not yet
drawn, all as likely, written to drawn in the order drawn; returns how
many. From the match's seed on a seed of the Covenant's own, which takes
nothing of the game's shared random numbers */
short glassed_ai_squads_draw(unsigned long seed, short listed, short wanted, short forced, short *drawn);
/* (with forced, a listed squad's index, NONE for none: it is drawn first,
whatever the seed, and the rest from the others as above) */
/* whether a bot may fight a unit: only with a Glassed game's Covenant on,
and only a living unit no player has, on the Covenant's team, or on the
Marines' when they have turned on that bot (turned) */
boolean glassed_ai_bot_may_fight(boolean covenant, boolean dead, long player_index, long team, boolean turned);
/* whether the Marines have turned on the player of a slot */
boolean glassed_ai_provoked(unsigned char const *provoked, long slot);
/* who is an enemy, the Marines' say (the Marines on): the Marines and the
Covenant only once their fight has started; the Marines and a player's team
(either way round) only once that player has hurt one. NONE for a pair
they have no say in */
short glassed_ai_marines_enemy(short our_team, short other_team, boolean fight, unsigned char const *provoked);
/* the share of a hit's damage the Marines' rule leaves, given the Marines'
say on the pair (glassed_ai_marines_enemy's) and whether the hit is held
(glassed_ai_marines_hit_held's): none for a Marine's stray hit on what is
not its enemy (a player it has not turned on, the Covenant before the fight)
or for a held hit, ai_damage for a hit by either side's AI on the other's, the
whole for any other */
real glassed_ai_marines_damage(short attacker_team, short victim_team, short enemy, real ai_damage, boolean held);
/* whether a player is near the fight: on the ground, within the radius, and a
person (in a match with no people at all, a bot counts too) */
boolean glassed_ai_marines_near(boolean on_ground, boolean person, boolean any_people, real distance, real radius);
/* whether the fight starts now: linger of start_ticks into the drop, at once
once the drop is over */
boolean glassed_ai_marines_drop_start(boolean inserting, long phase_ticks, long start_ticks);
/* whether the fight is held: nobody yet near (near_time NONE), or nobody for
more than linger_ticks */
boolean glassed_ai_marines_held(long now, long near_time, long linger_ticks);
/* whether a held fight holds this hit: any AI's on a unit of the two groups
(victim_grouped), and a Marine's on any AI; never a player's, never one on a
player, and no team's (the fire, a fall) */
boolean glassed_ai_marines_hit_held(boolean held, short attacker_team, short victim_team, boolean victim_grouped);
/* whether each side is told of the other again: quiet for limit_ticks, with
someone alive on both sides */
boolean glassed_ai_marines_retell(long quiet_ticks, long limit_ticks, boolean both_alive);
/* HALO_GLASSED_MARINES_TEST's value: TRUE, out filled, only for off or
<slot>:<watch>:<step>[:<provoke>] (whole numbers, the slot 0 to 117, the
seconds up to 900, watch before step, provoke not before step); FALSE, out
untouched, for anything else */
boolean glassed_ai_marines_test_parse(char const *value, struct glassed_ai_marines_test *out);
/* HALO_GLASSED_SIGHT_TEST's value: TRUE, out filled, only for
<slot>:<second>:open or <slot>:<second>:cover (whole numbers, the slot 0 to
117, the second up to 900); FALSE, out untouched, for anything else */
boolean glassed_ai_sight_test_parse(char const *value, struct glassed_ai_sight_test *out);
/* the Covenant's sight: whether a guard's squad is told of a player (as
b30's scripts tell an encounter: an actor takes a player who stays still in
its sight as unseen): only an enemy, on the ground, within the radius, with
a clear line from the guard's eyes to theirs, in front of the guard, not
camouflaged past GLASSED_AI_SIGHT_CAMOUFLAGE, whom the guard has not yet
acknowledged */
boolean glassed_ai_sight_tell(boolean enemy, boolean on_ground, real distance, real radius, boolean clear,
	boolean acknowledged, boolean in_front, real camouflage);
/* whether a point lies in front of a guard on the ground: the way to it
(look_i, look_j the guard's looking way, to_i, to_j the way to the point)
within a right angle either side; FALSE for no way */
boolean glassed_ai_sight_in_front(real look_i, real look_j, real to_i, real to_j);

/* the boss (the island file's [[boss]]): a player's hit counts as the one
that killed its last unit when it came this many ticks or fewer before that
death */
#define GLASSED_AI_BOSS_KILLER_TICKS 15
/* HALO_GLASSED_BOSS_TEST: a player's slot and a match second: the host
stands that player beside the boss a second before, deals each of its
living units a killing hit as that player's at the second, and stands the
player on the prize three seconds after */
#define GLASSED_AI_BOSS_TEST_MAXIMUM_SECOND 900
struct glassed_ai_boss_test
{
	long slot;
	long second;
};

/* HALO_GLASSED_BOSS_TEST's value: TRUE, out filled, only for <slot>:<second>
(whole numbers, the slot 0 to 117, the second 1 to 900); FALSE, out
untouched, for anything else */
boolean glassed_ai_boss_test_parse(char const *value, struct glassed_ai_boss_test *out);
/* whether the host places the boss's prize now: only once every unit of a
boss with units is dead, only if it has not placed it yet, and never when the
fire took the last of them (fire) */
boolean glassed_ai_boss_prize_due(short count, short dead, boolean placed, boolean fire);
/* (a client's) whether the host's state says the fire took the boss: it fell
(down), to no player (killer NONE) and left no prize (NONE), which only the
fire's fall does. Any other fall's prize is placed on its own tick, before a
state is sent, so nothing more need be sent */
boolean glassed_ai_boss_fire_took(boolean down, long killer, long prize);
/* whether a death puts the feed's line up: only the death of a boss's unit
(boss) that leaves every unit of it dead, and only once */
boolean glassed_ai_boss_feed_due(boolean boss, short count, short dead, boolean told);
/* (a client's) whether the host's state puts the feed's line up: only the
boss's fall in it (down) not yet taken here (told), and not in the first
state this machine takes (taken: an earlier one was): a late joiner is not
told of a fall that came before it as news */
boolean glassed_ai_boss_feed_taken(boolean down, boolean told, boolean taken);
/* the hit that killed a unit, of its count hits (each a player's index,
NONE for none, the time it came and its damage): the latest hit with damage
by a player that came within GLASSED_AI_BOSS_KILLER_TICKS before the death
(death_time); NONE for none (the fire, a fall, the beam, the AI) */
short glassed_ai_boss_killer(long const *player, long const *time, real const *damage, short count, long death_time);

/* the share of the fire's rate the boss's units burn at (the other followed
units burn at the whole rate), so that Hunters nobody touches usually live
until two thirds of the round and the prize is there to be fought for; at the
whole rate the fire ended them before half the round. Worked out from the
island file's ring and stages and the Hunters' two places: untouched, the
last dies 4:59 to 6:12 into the 7:30 (half by 5:10), wherever the ring's
point is. Work it out again if the stages or those places move */
#define GLASSED_AI_BOSS_FIRE_SHARE (1.0f / 9.0f)
/* how many seconds of the stage's damage one of the fire's hits on a followed
unit is worth, a hit a second: the boss's share for a unit of the boss, 1 for
any other */
real glassed_ai_fire_share(boolean boss);

/* the boss's prize is marked on the map while it is placed, not taken, on
this machine (here) and held by nobody; its line comes this many ticks after
this machine first has its number, once, if it is marked then (the object may
come later: the line waits for it) */
#define GLASSED_AI_PRIZE_LINE_TICKS 30
boolean glassed_ai_prize_marked(boolean placed, boolean taken, boolean here, boolean held);
boolean glassed_ai_prize_line_due(long now, long first_seen, boolean marked, boolean told);

/* the drops of the Covenant's units, the Marines' and the boss's (each a
followed unit's), rationed as the loot is: a weapon's rounds (loaded, or in
reserve) never more than it held nor than the loot places that weapon with;
a battery weapon's used charge (its age) at least the loot's half; a type
of grenade at most one, as a loot grenade is one */
#define GLASSED_AI_DROP_AGE 0.5f
#define GLASSED_AI_DROP_GRENADES 1
short glassed_ai_drop_rounds(short held, short loot);
real glassed_ai_drop_age(real age);
short glassed_ai_drop_grenades(short held);

/* the boss's prize at a point inside one of the boxes (each its minimum x,
y, z then its maximum x, y, z) put out past that box's nearest side by a
unit, and again while that puts it in another, count times at most: how
many times it moved (0: in none), NONE if it is still in a box after */
short glassed_ai_boxes_out(real const (*boxes)[6], short count, real *x, real *y, real z);

#endif
