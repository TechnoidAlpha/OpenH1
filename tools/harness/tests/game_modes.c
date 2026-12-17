#include "harness.h"
#include <wchar.h>
#include "enums.inc"
/* OpenCE's gametypes (port/linux/game/game_modes.c, infection.c, gun_game.c):
a gametype's options kept in range, the modes each game engine and teams
allow, Infection's round result and the state a client takes, and Gun Game's
list of weapons. */
typedef unsigned short word;
#define VALID_INDEX(index, count) ((index) >= 0 && (index) < (count))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define NUMBEROF(array) ((long)(sizeof(array) / sizeof((array)[0])))
#define csmemset memset
#define HALO_PORT_MAXIMUM_NETWORK_PLAYERS 4
#define INFECTION_MAXIMUM_SCORE 1000000
#define TICKS_PER_SECOND 30
#include "structures.inc"
/* (the variant's name, in its 16-bit characters) */
static void ustrncpy(unsigned short *to, wchar_t const *from, long count)
{
 long index;
 for (index = 0; index < count && from[index]; index++) to[index] = (unsigned short)from[index];
 if (index < count) to[index] = 0;
}

/* Gun Game's world: the map's weapons, the host or a client, the draw */
static struct game_variant_options options;
static boolean map_has[NUMBER_OF_LOADOUT_WEAPONS];
static boolean client;
static short draws;
static struct { byte levels[8]; short level_count; } gun_game;
static struct game_variant_options const *game_variant_options_get(void){return &options;}
static long game_engine_loadout_weapon_definition(byte weapon){return map_has[weapon]?100+weapon:NONE;}
static boolean network_game_distributed_client(void){return client;}
/* (the draw: the first of the range each time, so each weapon from the last
swaps with the first) */
static short local_random_range(short lower,short upper){draws++;(void)upper;return lower;}
/* Hardcore's world: a killer's unit, the host or a client */
enum { _object_dead_bit = 0, _object_shield_depleted_bit, _object_shield_charging_bit };
#define SET_FLAG(flags, bit, value) ((value) ? ((flags) |= FLAG(bit)) : ((flags) &= ~FLAG(bit)))
struct player_datum { long unit_index; };
struct unit_datum { struct { real body_vitality, shield_vitality, maximum_shield_vitality; long damage_flags; } object; };
static struct player_datum killer_player = { 7 };
static struct unit_datum killer_unit;
static boolean hardcore=TRUE;
static boolean game_modes_hardcore(void){return hardcore;}
static struct player_datum *player_try_and_get(long index){return index==1?&killer_player:NULL;}
static struct unit_datum *unit_try_and_get(long index){return index==7?&killer_unit:NULL;}
/* Royale's world (royale.h): its defaults, and whether it may be played here
(game.royale on, or the host's game); Glassed's the same by game.glassed */
#define ROYALE_DEFAULT_BLEED_OUT 30
#define ROYALE_DEFAULT_REVIVE 3
static boolean royale_allowed;
static boolean royale_game_allowed(void){return royale_allowed;}
static boolean glassed_allowed;
static boolean royale_glassed_allowed(void){return glassed_allowed;}
static boolean royale_on,glassed_on;
static boolean royale_enabled(void){return royale_on;}
static boolean royale_glassed_enabled(void){return glassed_on;}
/* Duel's (duel.h): offered with game.duel, allowed where the host has it */
static boolean duel_on,duel_may;
static boolean duel_enabled(void){return duel_on;}
static boolean duel_allowed(void){return duel_may;}
#include "under_test.inc"

static void wounded_killer(real body,real shield)
{
 memset(&killer_unit,0,sizeof(killer_unit));
 killer_unit.object.body_vitality=body;killer_unit.object.shield_vitality=shield;
 killer_unit.object.maximum_shield_vitality=1.0f;
 SET_FLAG(killer_unit.object.damage_flags,_object_shield_depleted_bit,TRUE);
 hardcore=TRUE;client=FALSE;
}

static void map_with_every_weapon(void)
{
 for(int weapon=0;weapon<NUMBER_OF_LOADOUT_WEAPONS;weapon++) map_has[weapon]=weapon>=_loadout_weapon_assault_rifle;
}

static struct distributed_infection_state valid_state(void)
{
 struct distributed_infection_state state;
 memset(&state,0,sizeof(state));
 state.game_number=3;state.revision=5;state.phase=_distributed_infection_active;state.winner=NONE;
 state.players[0].identity=11;state.players[0].role=_distributed_infection_role_human;state.players[0].score=2;
 state.players[1].identity=12;state.players[1].role=_distributed_infection_role_zombie;
 return state;
}

int main(int argc,char **argv)
{
 const char *case_name=argc>1?argv[1]:"";
 CASE("sanitize_defaults") {
  /* (a gametype saved before OpenCE's: every byte 0) */
  memset(&options,0,sizeof(options));
  game_modes_options_sanitize(&options);
  CHECK(options.mode==_game_mode_none&&!options.hardcore,"no mode");
  CHECK(options.infection_initial_zombies==1&&options.infection_zombie_speed==150&&
   options.infection_skull_damage==200&&options.infection_respawn_time==5,"Infection's defaults");
  CHECK(options.infection_countdown==0,"a countdown of 0 is one");
  CHECK(options.glassed_squad==0,"Glassed's squads of two kept as 0 (%d)",options.glassed_squad);
  CHECK(options.glassed_left_out==0,"Glassed leaving out nothing kept as 0 (%d)",options.glassed_left_out);
 } else CASE("options_default") {
  memset(&options,0xAA,sizeof(options));
  game_modes_options_default(&options);
  CHECK(options.mode==_game_mode_none&&!options.hardcore,"no mode, not Hardcore");
  CHECK(options.infection_countdown==10&&options.infection_zombie_shields&&options.gun_game_melee_demotes,
   "a countdown, zombies' shields, melee demotes");
  CHECK(options.time_limit==(short)0xAAAA,"the game type's own options left alone");
  CHECK(options.glassed_left_out==0,"Glassed's vehicles, Covenant and Marines not on by default (%d)",options.glassed_left_out);
  game_modes_options_sanitize(&options);
  CHECK(options.infection_countdown==10&&options.infection_zombie_speed==150,"the defaults are in range");
  CHECK(options.glassed_squad==0,"Glassed's default squad not 0 (%d)",options.glassed_squad);
 } else CASE("hardcore_restore") {
  wounded_killer(0.25f,0.0f);
  game_modes_player_killed(1,2,FALSE);
  CHECK(killer_unit.object.body_vitality==1.0f&&killer_unit.object.shield_vitality==1.0f,"health and shields restored");
  CHECK(!TEST_FLAG(killer_unit.object.damage_flags,_object_shield_depleted_bit),"the shields no longer depleted");
  wounded_killer(0.5f,2.0f);
  game_modes_player_killed(1,2,FALSE);
  CHECK(killer_unit.object.shield_vitality==2.0f,"an overshield kept");
 } else CASE("hardcore_no_restore") {
  wounded_killer(0.25f,0.0f);hardcore=FALSE;
  game_modes_player_killed(1,2,FALSE);
  CHECK(killer_unit.object.body_vitality==0.25f,"not Hardcore");
  wounded_killer(0.25f,0.0f);
  game_modes_player_killed(1,2,TRUE);
  CHECK(killer_unit.object.body_vitality==0.25f,"a betrayal");
  game_modes_player_killed(1,1,FALSE);
  CHECK(killer_unit.object.body_vitality==0.25f,"a suicide");
  game_modes_player_killed(NONE,2,FALSE);
  CHECK(killer_unit.object.body_vitality==0.25f,"no killer");
  client=TRUE;
  game_modes_player_killed(1,2,FALSE);
  CHECK(killer_unit.object.body_vitality==0.25f,"a client's copy of the kill");
  client=FALSE;
  SET_FLAG(killer_unit.object.damage_flags,_object_dead_bit,TRUE);
  game_modes_player_killed(1,2,FALSE);
  CHECK(killer_unit.object.body_vitality==0.25f,"a killer already dead");
 } else CASE("sanitize_range") {
  /* (another machine's, or a file's, out of range) */
  memset(&options,0xFF,sizeof(options));
  game_modes_options_sanitize(&options);
  CHECK(options.mode==_game_mode_none,"an unknown mode is none");
  CHECK(options.hardcore==TRUE&&options.infection_zombie_shields==TRUE&&options.gun_game_melee_demotes==TRUE,
   "booleans are 0 or 1");
  CHECK(options.infection_initial_zombies==1&&options.infection_zombie_speed==150&&options.infection_skull_damage==200&&
   options.infection_respawn_time==5&&options.infection_countdown==10,"out of range: the defaults");
  CHECK(options.glassed_squad==0,"a squad of 255: Glassed's default, 0 (%d)",options.glassed_squad);
  CHECK(options.gun_game_order==_gun_game_order_strongest_first,"an unknown order");
  CHECK(options.glassed_left_out==(FLAG(_glassed_left_out_vehicles_bit)|FLAG(_glassed_left_out_covenant_bit)|
   FLAG(_glassed_left_out_marines_bit)),"a left-out byte of 255: its three flags alone (%d)",options.glassed_left_out);
 } else CASE("sanitize_keeps") {
  memset(&options,0,sizeof(options));
  options.mode=_game_mode_infection;options.infection_initial_zombies=16;options.infection_zombie_speed=200;
  options.infection_skull_damage=100;options.infection_respawn_time=30;options.infection_countdown=30;
  options.gun_game_order=_gun_game_order_random;options.glassed_squad=1;
  game_modes_options_sanitize(&options);
  CHECK(options.mode==_game_mode_infection&&options.infection_initial_zombies==16&&options.infection_zombie_speed==200&&
   options.infection_skull_damage==100&&options.infection_respawn_time==30&&options.infection_countdown==30&&
   options.gun_game_order==_gun_game_order_random,"values in range are kept");
  CHECK(options.glassed_squad==1,"Glassed's solos kept (%d)",options.glassed_squad);
  options.glassed_squad=2;game_modes_options_sanitize(&options);
  CHECK(options.glassed_squad==0,"Glassed's squads of two kept as 0 (%d)",options.glassed_squad);
  options.glassed_left_out=FLAG(_glassed_left_out_vehicles_bit);game_modes_options_sanitize(&options);
  CHECK(options.glassed_left_out==FLAG(_glassed_left_out_vehicles_bit),"Glassed's no vehicles kept (%d)",
   options.glassed_left_out);
  options.glassed_left_out=FLAG(_glassed_left_out_covenant_bit);game_modes_options_sanitize(&options);
  CHECK(options.glassed_left_out==FLAG(_glassed_left_out_covenant_bit),"Glassed's no Covenant kept (%d)",
   options.glassed_left_out);
  options.glassed_left_out=FLAG(_glassed_left_out_marines_bit);game_modes_options_sanitize(&options);
  CHECK(options.glassed_left_out==FLAG(_glassed_left_out_marines_bit),"Glassed's no Marines kept (%d)",
   options.glassed_left_out);
  options.glassed_left_out=0x08;game_modes_options_sanitize(&options);
  CHECK(options.glassed_left_out==0,"the flag after the Marines' cleared (%d)",options.glassed_left_out);
 } else CASE("variant_mode") {
  struct game_variant variant;
  memset(&variant,0,sizeof(variant));memset(&options,0,sizeof(options));
  variant.game_engine_index=game_engine_slayer;
  options.mode=_game_mode_swat;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_swat,"SWAT, free for all");
  variant.universal_variant.teams=TRUE;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_swat,"SWAT, teams");
  options.mode=_game_mode_infection;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_infection,"Infection on teams");
  variant.universal_variant.teams=FALSE;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_none,"no Infection without teams");
  options.mode=_game_mode_gun_game;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_gun_game,"Gun Game, free for all");
  variant.universal_variant.teams=TRUE;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_none,"no Gun Game on teams");
  options.mode=_game_mode_royale;variant.universal_variant.teams=FALSE;royale_allowed=FALSE;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_none,"no Royale where it is not allowed");
  royale_allowed=TRUE;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_royale,"Royale, free for all, allowed");
  variant.universal_variant.teams=TRUE;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_none,"no Royale on teams");
  /* (Glassed by its own setting, not Royale's) */
  options.mode=_game_mode_glassed;variant.universal_variant.teams=FALSE;glassed_allowed=FALSE;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_none,"no Glassed where it is not allowed");
  glassed_allowed=TRUE;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_glassed,"Glassed, free for all, allowed");
  royale_allowed=FALSE;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_glassed,"Glassed without Royale allowed");
  variant.universal_variant.teams=TRUE;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_none,"no Glassed on teams");
  /* (Duel by its own setting, free for all only) */
  options.mode=_game_mode_duel;variant.universal_variant.teams=FALSE;duel_may=FALSE;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_none,"no Duel where it is not allowed");
  duel_may=TRUE;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_duel,"Duel, free for all, allowed");
  variant.universal_variant.teams=TRUE;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_none,"no Duel on teams");
  variant.universal_variant.teams=FALSE;variant.game_engine_index=game_engine_ctf;
  CHECK(game_modes_variant_mode(&variant,&options)==_game_mode_none,"Slayer's modes only");
  CHECK(game_modes_variant_mode(NULL,&options)==_game_mode_none&&game_modes_variant_mode(&variant,NULL)==_game_mode_none,
   "none without a gametype");
 } else CASE("round_result") {
  long limit=300*30;
  CHECK(infection_round_result(3,1,0,limit)==NONE,"humans and zombies left");
  CHECK(infection_round_result(0,4,10,limit)==1,"no human left: the zombies");
  CHECK(infection_round_result(2,1,limit,limit)==0,"the time out: the humans");
  CHECK(infection_round_result(0,4,limit,limit)==1,"the last human turned as the time runs out: the zombies");
  CHECK(infection_round_result(2,1,limit*10,0)==NONE,"no time limit");
  CHECK(infection_round_result(3,0,10,limit)==0,"every zombie gone: the humans");
  CHECK(infection_round_result(0,0,10,limit)==2,"everyone gone: no one");
 } else CASE("state_valid") {
  struct distributed_infection_state state=valid_state();
  CHECK(infection_state_valid(&state,3,5),"a state of the game, as new");
  CHECK(!infection_state_valid(&state,4,0),"another game's");
  CHECK(!infection_state_valid(&state,3,6),"older than the client's");
  state=valid_state();state.phase=_distributed_infection_finished+1;
  CHECK(!infection_state_valid(&state,3,0),"an unknown phase");
  state=valid_state();state.winner=1;
  CHECK(!infection_state_valid(&state,3,0),"a winner before the round is over");
  state.phase=_distributed_infection_finished;
  CHECK(infection_state_valid(&state,3,0),"a winner after");
  state.winner=2;
  CHECK(!infection_state_valid(&state,3,0),"no third side");
  state=valid_state();state.players[2].role=_distributed_infection_role_zombie+1;
  CHECK(!infection_state_valid(&state,3,0),"an unknown role");
  state=valid_state();state.players[2].role=_distributed_infection_role_human;
  CHECK(!infection_state_valid(&state,3,0),"a role with no player");
  state=valid_state();state.players[0].score=-1;
  CHECK(!infection_state_valid(&state,3,0),"a negative score");
  state=valid_state();state.players[0].score=INFECTION_MAXIMUM_SCORE+1;
  CHECK(!infection_state_valid(&state,3,0),"a score too large");
  state=valid_state();state.players[1].reserved[1]=1;
  CHECK(!infection_state_valid(&state,3,0),"reserved bytes set");
 } else CASE("gun_game_order") {
  map_with_every_weapon();memset(&options,0,sizeof(options));
  options.gun_game_order=_gun_game_order_strongest_first;
  gun_game_levels_build();
  CHECK(gun_game.level_count==8,"every weapon: %d",gun_game.level_count);
  CHECK(gun_game.levels[0]==_loadout_weapon_rocket_launcher&&gun_game.levels[7]==_loadout_weapon_pistol,
   "the rocket launcher first, the pistol last");
  options.gun_game_order=_gun_game_order_weakest_first;
  gun_game_levels_build();
  CHECK(gun_game.levels[0]==_loadout_weapon_pistol&&gun_game.levels[7]==_loadout_weapon_rocket_launcher,
   "the pistol first");
 } else CASE("gun_game_missing") {
  map_with_every_weapon();memset(&options,0,sizeof(options));
  map_has[_loadout_weapon_shotgun]=FALSE;map_has[_loadout_weapon_needler]=FALSE;
  gun_game_levels_build();
  CHECK(gun_game.level_count==6,"the map's weapons only: %d",gun_game.level_count);
  for(int level=0;level<gun_game.level_count;level++)
   CHECK(gun_game.levels[level]!=_loadout_weapon_shotgun&&gun_game.levels[level]!=_loadout_weapon_needler,"none missing");
 } else CASE("gun_game_random") {
  map_with_every_weapon();memset(&options,0,sizeof(options));
  options.gun_game_order=_gun_game_order_random;draws=0;
  gun_game_levels_build();
  CHECK(draws==7&&gun_game.level_count==8,"the host draws the order");
  CHECK(gun_game.levels[0]!=_loadout_weapon_rocket_launcher,"in another order");
  client=TRUE;draws=0;
  gun_game_levels_build();
  CHECK(draws==0&&gun_game.level_count==8,"a client draws nothing, its list as long");
  client=FALSE;
 } else CASE("kind") {
  struct game_variant variant;
  memset(&variant,0,sizeof(variant));memset(&options,0,sizeof(options));
  variant.game_engine_index=game_engine_slayer;variant.universal_variant.teams=TRUE;
  CHECK(game_modes_kind(&variant,&options)==0,"a stock gametype has no kind");
  CHECK(game_modes_kind_name(game_engine_slayer,0,TRUE)==NULL,"named by its engine");
  options.mode=_game_mode_infection;options.hardcore=TRUE;
  CHECK(game_modes_kind(&variant,&options)==(_game_mode_infection|0x80),"Infection, Hardcore");
  CHECK(!wcscmp(game_modes_kind_name(game_engine_slayer,game_modes_kind(&variant,&options),FALSE),
   L"HARDCORE INFECTION"),"in full");
  CHECK(!wcscmp(game_modes_kind_name(game_engine_slayer,game_modes_kind(&variant,&options),TRUE),L"HC INFECTION"),
   "abbreviated");
  options.mode=_game_mode_gun_game;
  CHECK(game_modes_kind(&variant,&options)==0x80,"a mode the teams do not allow is none");
  variant.game_engine_index=game_engine_ctf;options.mode=_game_mode_none;
  CHECK(!wcscmp(game_modes_kind_name(game_engine_ctf,game_modes_kind(&variant,&options),TRUE),L"HC CTF"),"HC CTF");
  CHECK(!wcscmp(game_modes_kind_name(game_engine_slayer,_game_mode_swat,TRUE),L"SWAT"),"SWAT");
 } else CASE("kind_untrusted") {
  CHECK(game_modes_kind_name(game_engine_ctf,_game_mode_swat,TRUE)==NULL,"a mode of CTF is none");
  CHECK(!wcscmp(game_modes_kind_name(game_engine_oddball,_game_mode_infection|0x80,TRUE),L"HC ODDBALL"),
   "Hardcore kept, the mode not");
  CHECK(game_modes_kind_name(game_engine_slayer,0x7F,TRUE)==NULL,"a mode this build does not know");
  CHECK(game_modes_kind_name(game_engine_none,0x80,TRUE)==NULL,"no engine (co-op)");
  CHECK(game_modes_kind_name(99,0x80,TRUE)==NULL,"an engine this build does not know");
 } else CASE("pro_doubles") {
  /* competitive Halo 1 2v2's Team Slayer ("2v2 Rules Halo 1 Original") */
  struct game_variant variant;
  static unsigned short const name[] = { 'P','r','o',' ','D','o','u','b','l','e','s',0 };
  memset(&variant,0xAA,sizeof(variant));
  memset(&options,0xAA,sizeof(options));
  game_modes_pro_doubles(&variant,&options);
  CHECK(variant.game_engine_index==game_engine_slayer&&variant.universal_variant.teams,"Team Slayer");
  CHECK(variant.universal_variant.score_to_win==50,"to 50 kills");
  CHECK(variant.universal_variant.respawn_time==5*30&&variant.universal_variant.suicide_penalty==5*30,
   "a respawn and a suicide penalty of 5 seconds");
  CHECK(variant.universal_variant.lives==0&&variant.universal_variant.health==1.0f&&
   !variant.universal_variant.odd_man_out&&variant.universal_variant.respawn_time_growth==0,
   "infinite lives, 100%% health, no odd man out, no respawn growth");
  CHECK(variant.universal_variant.weapon_set==_game_engine_weapons_normal,"the normal weapons");
  CHECK(!TEST_FLAG(variant.universal_variant.flags,_game_variant_no_shields_bit),"shields on");
  CHECK(TEST_FLAG(variant.universal_variant.flags,_game_variant_generic_starting_equipment_bit),
   "generic starting equipment");
  CHECK(!TEST_FLAG(variant.universal_variant.flags,_game_variant_draw_object_in_motion_sensor_bit)&&
   options.radar_players==_radar_players_none,"other players not on the radar");
  CHECK(variant.universal_variant.goal_radar==_radar_none,"no objective indicator");
  CHECK(TEST_FLAG(variant.universal_variant.flags,_game_variant_allow_friendly_navpoints_bit),
   "friends' indicators on");
  CHECK(variant.game_engine_variant.slayer.no_death_bonus&&variant.game_engine_variant.slayer.no_kill_penalty&&
   !variant.game_engine_variant.slayer.kill_in_order,"no death bonus, kill penalty or kill in order");
  CHECK(options.friendly_fire==_friendly_fire_on&&options.time_limit==0,"Team Slayer's friendly fire, no time limit");
  CHECK(options.mode==_game_mode_none&&!options.hardcore&&options.loadout==_loadout_category&&
   !options.no_map_weapons,"no OpenCE mode, the weapon set's own loadout, the map's weapons");
  CHECK(!memcmp(variant.human_readable_game_description,name,sizeof(name)),"named Pro Doubles");
 } else CASE("gametype_list") {
  /* the hidden gametypes, each offered only with its own setting on, in all
  eight ways: the list the profiles are written from (playlist_profile.c) */
  for(int way=0;way<8;way++) {
   short count,index,expected;
   boolean royale_seen=FALSE,glassed_seen=FALSE,duel_seen=FALSE;
   wchar_t const *last;
   royale_on=(way&1)!=0;glassed_on=(way&2)!=0;duel_on=(way&4)!=0;
   expected=(short)(7+royale_on+glassed_on+duel_on);
   last=duel_on?L"Duel":glassed_on?L"Glassed":royale_on?L"Royale":L"Hardcore King";
   count=game_modes_gametype_count();
   CHECK(count==expected,"Royale %d Glassed %d Duel %d: %d gametypes",royale_on,glassed_on,duel_on,count);
   CHECK(!wcscmp(game_modes_gametype_name((short)(count-1)),last),"Royale %d Glassed %d Duel %d: the last is %ls",
    royale_on,glassed_on,duel_on,game_modes_gametype_name((short)(count-1)));
   CHECK(!wcscmp(game_modes_gametype_name(count),L""),"a name past the list");
   CHECK(!wcscmp(game_modes_gametype_name(0),L"SWAT"),"the first");
   for(index=0;index<count;index++) {
    royale_seen|=!wcscmp(game_modes_gametype_name(index),L"Royale");
    glassed_seen|=!wcscmp(game_modes_gametype_name(index),L"Glassed");
    duel_seen|=!wcscmp(game_modes_gametype_name(index),L"Duel");
   }
   CHECK(royale_seen==royale_on&&glassed_seen==glassed_on&&duel_seen==duel_on,
    "Royale %d Glassed %d Duel %d: Royale listed %d, Glassed %d, Duel %d",
    royale_on,glassed_on,duel_on,royale_seen,glassed_seen,duel_seen);
  }
  duel_on=FALSE;
 } else CASE("gametype_build") {
  /* the gametype built at the place that shows its name (playlist_profile.c's
  default profiles): Glassed's where "Glassed" shows, whichever is offered */
  static struct { boolean royale,glassed; short place; byte mode; } const ways[]={
   {FALSE,TRUE,7,_game_mode_glassed},{TRUE,FALSE,7,_game_mode_royale},{TRUE,TRUE,7,_game_mode_royale},
   {TRUE,TRUE,8,_game_mode_glassed},{FALSE,FALSE,0,_game_mode_swat}};
  duel_on=FALSE;
  for(int way=0;way<5;way++) {
   struct game_variant variant;
   royale_on=ways[way].royale;glassed_on=ways[way].glassed;
   memset(&variant,0xAA,sizeof(variant));memset(&options,0xAA,sizeof(options));
   game_modes_gametype(ways[way].place,&variant,&options);
   CHECK(options.mode==ways[way].mode,"Royale %d Glassed %d: place %d (%ls) built mode %d",royale_on,glassed_on,
    ways[way].place,game_modes_gametype_name(ways[way].place),options.mode);
   if(options.mode==_game_mode_glassed||options.mode==_game_mode_royale)
    CHECK(!variant.universal_variant.teams&&options.glassed_squad==0&&options.glassed_left_out==0,
     "free for all, squads of two, Glassed's vehicles and Covenant");
  }
 } else CASE("duel_build") {
  /* Duel's built-in gametype at its place in the list, whichever others are
  offered, and by its name: free for all, a round's rules its own, a pistol
  each and nothing else */
  static struct { boolean royale,glassed; short place; } const ways[]={
   {FALSE,FALSE,7},{TRUE,FALSE,8},{FALSE,TRUE,8},{TRUE,TRUE,9}};
  for(int way=0;way<5;way++) {
   struct game_variant variant;
   memset(&variant,0xAA,sizeof(variant));memset(&options,0xAA,sizeof(options));
   duel_on=TRUE;
   if(way<4) {
    royale_on=ways[way].royale;glassed_on=ways[way].glassed;
    CHECK(!wcscmp(game_modes_gametype_name(ways[way].place),L"Duel"),"way %d: Duel at place %d",way,ways[way].place);
    game_modes_gametype(ways[way].place,&variant,&options);
   } else {
    /* (by its name, offered or not: debug.network_test's) */
    duel_on=FALSE;
    CHECK(game_modes_gametype_by_name("duel",&variant,&options),"found by its name");
   }
   CHECK(options.mode==_game_mode_duel,"way %d: mode %d",way,options.mode);
   CHECK(variant.game_engine_index==game_engine_slayer&&!variant.universal_variant.teams,"free for all Slayer");
   CHECK(variant.universal_variant.lives==0&&variant.universal_variant.respawn_time==0&&
    variant.universal_variant.suicide_penalty==0&&options.time_limit==0,"no lives, respawn timer or time limit");
   CHECK(variant.universal_variant.score_to_win==3,"to 3 rounds (%ld)",(long)variant.universal_variant.score_to_win);
   CHECK(variant.universal_variant.vehicle_set==_game_engine_vehicles_none&&options.vehicle_set[0]==_game_engine_vehicles_none,
    "no vehicles");
   CHECK(options.loadout==_loadout_custom&&options.primary_weapon==_loadout_weapon_pistol&&
    options.secondary_weapon==_loadout_weapon_none&&options.no_map_weapons,"a pistol, nothing else, no map weapons");
   CHECK(variant.universal_variant.weapon_set==_game_engine_weapons_no_grenades,"no grenades");
   CHECK(options.radar_players==_radar_players_none&&
    !TEST_FLAG(variant.universal_variant.flags,_game_variant_draw_object_in_motion_sensor_bit),"no motion sensor");
   CHECK(!options.hardcore,"not Hardcore");
  }
  duel_on=FALSE;royale_on=FALSE;glassed_on=FALSE;
 } else return 2;
 return 0;
}
