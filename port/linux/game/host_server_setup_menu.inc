/* ---------- Host server setup (screens/host_server_setup.xml,
docs/menu_screens.md): in place of server_settings_screen (and Lobby's GAME
SETTINGS) under the new menu engine. Included by menu_functions.c after
host_gametype_select_menu.inc.

Consolidates Server, Voice & Chat, Map Share, Co-op, and all multiplayer
gametype options (Rules, Player, Items, Vehicles, Team & HUD) into one tall
smooth-scrolling tabbed screen using goat_settings.xml's plate control-table
pattern. */

#define HOST_SETUP_LOBBY_SCREEN "main_menu/multiplayer_type_select/lobby/lobby_screen"
#define HOST_SETUP_MAP_SCREEN "main_menu/multiplayer_type_select/connected/connected_map_select_wrapper"
#define HOST_SETUP_MAX_ROWS 48

enum
{
	HOST_SETUP_TAB_SERVER = 0,
	HOST_SETUP_TAB_VOICE,
	HOST_SETUP_TAB_MAP_SHARE,
	HOST_SETUP_TAB_COOP,
	HOST_SETUP_TAB_RULES,
	HOST_SETUP_TAB_PLAYER,
	HOST_SETUP_TAB_ITEMS,
	HOST_SETUP_TAB_VEHICLES,
	HOST_SETUP_TAB_TEAM,
	NUMBER_OF_HOST_SETUP_TABS
};

enum
{
	HOST_SETUP_ROW_HEADING = 0,
	HOST_SETUP_ROW_MAP,
	HOST_SETUP_ROW_GAMETYPE,
	HOST_SETUP_ROW_NETWORK,
	HOST_SETUP_ROW_GAME_NAME,
	HOST_SETUP_ROW_MAX_PLAYERS,
	HOST_SETUP_ROW_GAME_MODE,
	HOST_SETUP_ROW_LISTING,
	HOST_SETUP_ROW_PASSWORD,
	HOST_SETUP_ROW_INVITE,
	HOST_SETUP_ROW_ENGINE,
	HOST_SETUP_ROW_OPTION,
	HOST_SETUP_ROW_SETTING,
	HOST_SETUP_ROW_VEHICLE_PRESET,
	HOST_SETUP_ROW_VEHICLE_COUNT
};

struct host_setup_row
{
	short kind;
	char const *label;
	char const *spinner;
	char const *help;
	short arg0;
	short arg1;
};

static struct
{
	short tab;
	short first;
	short chosen;
	short shown;
	boolean refocus;
	short refocus_target;
	short editing_kind;
	boolean from_lobby;
	boolean pending_from_lobby;
	boolean returning_from_picker;
	short return_row_kind;
	/* snapshot taken when opening Server Setup so BACK restores cleanly */
	boolean has_snapshot;
	short snap_mode;
	short snap_max_players_index;
	boolean snap_private;
	wchar_t snap_game_name[16];
	char snap_game_password[PASSWORD_LENGTH + 1];
	short row_count;
	struct host_setup_row rows[HOST_SETUP_MAX_ROWS];
} host_setup;

static void host_setup_mark_from_lobby(void)
{
	host_setup.pending_from_lobby = TRUE;
}

static void host_setup_picker_returned_map(void)
{
	host_setup.returning_from_picker = TRUE;
	host_setup.return_row_kind = HOST_SETUP_ROW_MAP;
}

static void host_setup_picker_returned_gametype(void)
{
	host_setup.returning_from_picker = TRUE;
	host_setup.return_row_kind = HOST_SETUP_ROW_GAMETYPE;
}

/* whether the gametype being set up brings its own map (Glassed's island,
glassed_island.c) */
static boolean host_setup_map_brought(void)
{
	struct game_variant *variant = hosting_cooperative() ? NULL : edit_variant();
	struct game_variant_options *options = variant ? edit_options() : NULL;

	return variant && options && game_modes_variant_mode(variant, options) == _game_mode_glassed;
}

/* whether the MAP row neither steps nor browses: the gametype being set up
brings its map, or the lobby's own still does (these rules are the lobby's
once applied, and its map is the host's again then) */
static boolean host_setup_map_kept(void)
{
	return host_setup_map_brought() || glassed_island_hosting();
}

/* the level the MAP row shows ("": none yet): the island if the gametype
being set up brings it, else the lobby's */
static char const *host_setup_map_level(void)
{
	void *server = global_network_game_server_get();
	struct network_game const *game = server ? network_game_server_get_game(server) : NULL;

	return host_setup_map_brought() ? GLASSED_ISLAND_LEVEL : game ? game->map.name : "";
}

static struct menu_scroll host_setup_scroll;
static short host_setup_scroll_told = NONE;
static float host_setup_scroll_pointer_was = -1.0f;

static char const *const host_setup_tab_ids[NUMBER_OF_HOST_SETUP_TABS] =
{
	"server", "voice", "map_share", "coop", "rules", "player", "items", "vehicles", "team"
};

static char const *const host_setup_tab_titles[NUMBER_OF_HOST_SETUP_TABS] =
{
	"SERVER", "VOICE & CHAT", "MAP SHARE", "CO-OP", "RULES", "PLAYER", "ITEMS", "VEHICLES", "TEAM & HUD"
};

static boolean host_setup_tab_available(short tab)
{
	boolean coop = hosting_cooperative();
	boolean local = server_settings_local_game();

	switch (tab)
	{
	case HOST_SETUP_TAB_SERVER: return TRUE;
	case HOST_SETUP_TAB_VOICE:
	case HOST_SETUP_TAB_MAP_SHARE: return !local;
	case HOST_SETUP_TAB_COOP: return coop;
	case HOST_SETUP_TAB_RULES:
	case HOST_SETUP_TAB_PLAYER:
	case HOST_SETUP_TAB_ITEMS:
	case HOST_SETUP_TAB_VEHICLES:
	case HOST_SETUP_TAB_TEAM: return !coop;
	default: return FALSE;
	}
}

static void host_setup_row_add(short kind, char const *label, char const *spinner, char const *help, short arg0,
	short arg1)
{
	struct host_setup_row *row;

	if (host_setup.row_count >= HOST_SETUP_MAX_ROWS)
		return;
	row = &host_setup.rows[host_setup.row_count++];
	row->kind = kind;
	row->label = label;
	row->spinner = spinner;
	row->help = help;
	row->arg0 = arg0;
	row->arg1 = arg1;
}

static boolean host_setup_coop_mode_any(char const *want)
{
	return !strcmp(config_string("network.coop_enemies_mode"), want) ||
		!strcmp(config_string("network.coop_pickups"), want) ||
		!strcmp(config_string("network.coop_vehicles"), want);
}

static void host_setup_rows_build(void)
{
	struct game_variant *variant = edit_variant();
	struct game_variant_options *options = edit_options();
	short mode = variant && options ? game_modes_variant_mode(variant, options) : _game_mode_none;
	boolean local = server_settings_local_game();
	boolean internet = server_settings_internet_host();
	boolean is_private = server_settings_private();

	host_setup.row_count = 0;
	if (!host_setup_tab_available(host_setup.tab))
		host_setup.tab = HOST_SETUP_TAB_SERVER;

	switch (host_setup.tab)
	{
	case HOST_SETUP_TAB_SERVER:
		/* (Glassed's map is the one its gametype brings, glassed_island.c: shown,
		and no other to step to or browse) */
		host_setup_row_add(HOST_SETUP_ROW_MAP, "MAP", NULL,
			host_setup_map_brought() ?
			"Glassed is always played on The Silent Cartographer. Another gametype gets your own map back." :
			host_setup_map_kept() ?
			"The Silent Cartographer is Glassed's map. You get your own map back once these rules are applied." :
			"The map to play. Press Enter or A to browse all maps (Stock, Custom, MCC, Co-op), or Left/Right to cycle.",
			0, 0);
		if (!hosting_cooperative())
		{
			host_setup_row_add(HOST_SETUP_ROW_GAMETYPE, "GAMETYPE", NULL,
				"The game mode and rule preset. Press Enter or A to browse all gametypes, or Left/Right to cycle.",
				0, 0);
		}
		host_setup_row_add(HOST_SETUP_ROW_NETWORK, "NETWORK", NULL,
			"Internet hosts online with an invite link, Local Network hosts on LAN, and Offline plays locally with split screen or bots.",
			0, 0);
		host_setup_row_add(HOST_SETUP_ROW_GAME_NAME, "GAME NAME", NULL,
			"The name shown for this game in the server browser and LAN list. Press Enter or A to edit.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_MAX_PLAYERS, "MAXIMUM PLAYERS", NULL,
			"Maximum number of players allowed in the game at one time.", 0, 0);
		if (!local)
		{
			host_setup_row_add(HOST_SETUP_ROW_GAME_MODE, "GAME MODE", NULL,
				"GOAT H1 runs the modern netcode at 30, 60, or 120 Hz. Legacy matches classic 30 Hz OpenCE netcode.",
				0, 0);
		}
		if (internet)
		{
			host_setup_row_add(HOST_SETUP_ROW_LISTING, "LISTING", NULL,
				"Public games appear in the server browser. Private games can only be joined via friends or invite link.",
				0, 0);
			if (!is_private)
			{
				host_setup_row_add(HOST_SETUP_ROW_PASSWORD, "PASSWORD", NULL,
					"Optional password required to join a public internet game. Leave empty for no password.", 0, 0);
			}
		}
		if (!local)
		{
			host_setup_row_add(HOST_SETUP_ROW_INVITE, "INVITE LINK", NULL,
				"Select to copy the invite link to the clipboard once the game has been started.", 0, 0);
		}
		break;

	case HOST_SETUP_TAB_VOICE:
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "VOICE CHAT", "voice_mode_spinner",
			"Controls who players can hear over in-game voice chat during a match.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "LOBBY VOICE", "voice_lobby_spinner",
			"Allow players to talk over voice chat while waiting in the pre-game lobby.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "VOICE QUALITY", "voice_kbps_spinner",
			"Opus voice bitrate per speaker. Higher bitrates sound clearer at higher bandwidth.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "PROXIMITY RANGE", "voice_proximity_spinner",
			"Maximum distance at which proximity voice chat can be heard.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "VOTEKICK", "votekick_spinner",
			"Allow players in the match to call votes to kick disruptive players.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "TEXT CHAT", "text_chat_spinner",
			"Controls in-game text chat and whether clickable links are permitted.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "PINGS", "pings_spinner",
			"Allow players to place tactical location pings for teammates.", 0, 0);
		break;

	case HOST_SETUP_TAB_MAP_SHARE:
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "MAP SHARING", "map_share_spinner",
			"Automatically send custom maps to joining players who do not already have them.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "UPLOAD LIMIT", "map_share_upload_spinner",
			"Maximum upload speed used when sharing custom maps with joining players.", 0, 0);
		break;

	case HOST_SETUP_TAB_COOP:
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "FRIENDLY FIRE", "coop_friendly_fire_spinner",
			"Controls whether co-op teammates can damage each other.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "TEAM WIPE", "coop_team_wipe_spinner",
			"What happens when all co-op players are dead at the same time.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "EXTRA ENEMIES", "coop_extra_enemies_spinner",
			"Scale enemy encounters up for larger co-op squads.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "EXTRA PICKUPS", "coop_extra_pickups_spinner",
			"Scale weapons, ammo, and health pickups for larger co-op squads.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "EXTRA VEHICLES", "coop_extra_vehicles_spinner",
			"Scale vehicle spawns for larger co-op squads.", 0, 0);
		if (host_setup_coop_mode_any("multiplier"))
		{
			host_setup_row_add(HOST_SETUP_ROW_SETTING, "MULTIPLIER", "coop_enemies_multiplier_spinner",
				"Static spawn multiplier applied to options set to Static Multiplier.", 0, 0);
		}
		if (host_setup_coop_mode_any("per_player"))
		{
			host_setup_row_add(HOST_SETUP_ROW_SETTING, "PER PLAYER", "coop_enemies_per_player_spinner",
				"Percentage added per extra player for options set to Per Player.", 0, 0);
		}
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "PLAYER COLLISIONS", "coop_player_collisions_spinner",
			"When off, co-op players pass through each other instead of blocking doorways.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "ALLY FRIENDLY FIRE", "coop_ally_friendly_fire_spinner",
			"Controls whether players can injure friendly AI Marines.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "VEHICLE RIDING", "coop_vehicle_riding_spinner",
			"Allow extra players to ride on Scorpion tank treads and vehicle hulls.", 0, 0);
		break;

	case HOST_SETUP_TAB_RULES:
		if (!variant || !options)
			break;
		host_setup_row_add(HOST_SETUP_ROW_HEADING, "GAME RULES", NULL, NULL, 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_ENGINE, "GAME ENGINE", NULL,
			"Base multiplayer game mode: Capture the Flag, Slayer, Oddball, King of the Hill, or Race.", 0, 0);
		switch (variant->game_engine_index)
		{
		case game_engine_ctf:
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "ASSAULT", "assault_spinner",
				"In Assault, carry your team's flag into the enemy base to score.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "SINGLE FLAG", "single_flag_spinner",
				"One team defends while the other attacks for each round's time limit.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "FLAG MUST RESET", "flag_must_reset_spinner",
				"Dropped flags must be returned to base before scoring, or reset automatically.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "FLAG AT HOME TO SCORE", "flag_at_home_spinner",
				"Require your team's flag to be safely at base in order to capture.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "CAPTURES TO WIN", "captures_to_win_spinner",
				"Number of flag captures required to win the match.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "KILLS SCORE", "kills_score_spinner",
				"Award points for kills in addition to flag captures.", 0, 0);
			if (variant->game_engine_variant.ctf.kills_score)
			{
				host_setup_row_add(HOST_SETUP_ROW_OPTION, "POINTS PER CAPTURE", "kills_per_capture_spinner",
					"Number of points awarded for each flag capture when Kills Score is enabled.", 0, 0);
			}
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "TIME LIMIT", "time_limit_spinner",
				"Match duration in minutes, or Unlimited.", 0, 0);
			break;

		case game_engine_slayer:
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "DEATH BONUS", "death_bonus_spinner",
				"Grant a temporary speed boost to players after dying.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "KILL IN ORDER", "kill_penalty_spinner",
				"Only score when killing your designated target.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "KILL PENALTY", "kill_in_order_spinner",
				"Slow down players slightly each time they score a kill.", 0, 0);
			/* (Duel's score to win counts rounds; Glassed ends with its last
			squad, whatever the score and the time) */
			if (mode == _game_mode_duel)
			{
				host_setup_row_add(HOST_SETUP_ROW_OPTION, "ROUNDS TO WIN", "duel_rounds_spinner",
					"Number of rounds a player must win to win the match.", 0, 0);
			}
			else if (mode != _game_mode_glassed)
			{
				host_setup_row_add(HOST_SETUP_ROW_OPTION, "KILLS TO WIN", "kills_to_win_spinner",
					"Number of kills required to win the match.", 0, 0);
			}
			/* (not Glassed's or Duel's, which on teams are plain Slayer; one on
			teams already, by a file or another engine's row, has it to turn
			them off) */
			if (variant->universal_variant.teams || !gametype_free_for_all_only(options))
			{
				host_setup_row_add(HOST_SETUP_ROW_OPTION, "TEAM PLAY", "team_play_spinner",
					gametype_free_for_all_only(options) ?
					"This gametype is played free for all. On teams it is plain Slayer: set this to NO." :
					"Play on Red vs. Blue teams or Free for All.", 0, 0);
			}
			if (mode != _game_mode_glassed)
			{
				host_setup_row_add(HOST_SETUP_ROW_OPTION, "TIME LIMIT", "time_limit_spinner",
					"Match duration in minutes, or Unlimited.", 0, 0);
			}
			break;

		case game_engine_oddball:
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "TRAIT WITH BALL", "trait_with_ball_spinner",
				"Special trait granted to the player carrying the skull.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "TRAIT WITHOUT BALL", "trait_without_ball_spinner",
				"Special trait granted to players not carrying a skull.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "SPEED WITH BALL", "speed_with_ball_spinner",
				"Movement speed while carrying the skull.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "BALL TYPE", "ball_type_spinner",
				"Normal Oddball, Reverse Tag, or Juggernaut scoring rules.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "RANDOM START", "random_start_spinner",
				"Spawn the skull at a random location at the start of the match.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "BALL SPAWN COUNT", "ball_spawn_count_spinner",
				"Number of skulls active on the map at once.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "SCORE TO WIN", "score_to_win_spinner",
				"Minutes (or points) required to win the match.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "TEAM PLAY", "team_play_spinner",
				"Play on Red vs. Blue teams or Free for All.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "TIME LIMIT", "time_limit_spinner",
				"Match duration in minutes, or Unlimited.", 0, 0);
			break;

		case game_engine_king:
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "MOVING HILL", "koth_moving_hill_spinner",
				"Relocate the hill periodically during the match.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "MULTI-HILL", "koth_multi_hill_spinner",
				"Number of simultaneous hills active on the map.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "SCORE TO WIN", "koth_score_to_win_spinner",
				"Minutes held inside the hill required to win.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "TEAM PLAY", "koth_team_play_spinner",
				"Play on Red vs. Blue teams or Free for All.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "TIME LIMIT", "time_limit_spinner",
				"Match duration in minutes, or Unlimited.", 0, 0);
			break;

		case game_engine_race:
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "TEAM SCORING", "team_scoring_spinner",
				"How team lap totals are calculated (Minimum, Maximum, or Sum).", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "RACE TYPE", "race_type_spinner",
				"Hit checkpoints in order (Normal), any order, or Rally.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "LAPS TO WIN", "laps_to_win_spinner",
				"Number of laps required to win the race.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "TEAM PLAY", "team_play_spinner",
				"Play on Red vs. Blue teams or Free for All.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "TIME LIMIT", "time_limit_spinner",
				"Match duration in minutes, or Unlimited.", 0, 0);
			break;
		}
		host_setup_row_add(HOST_SETUP_ROW_HEADING, "GOAT H1 MODE", NULL, NULL, 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "SPECIAL MODE", "oce_mode_spinner",
			/* (Glassed's and Duel's row does not step: gametype_option_kept_name) */
			options->mode == _game_mode_glassed ?
			"This gametype is Glassed. For another mode, pick another gametype." :
			options->mode == _game_mode_duel ?
			"This gametype is Duel. For another mode, pick another gametype." :
			"Enable GOAT H1 special modes (SWAT, Infection, Gun Game) on Slayer gametypes.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "HARDCORE", "oce_hardcore_spinner",
			"Disables HUD elements and increases lethality for hardcore play.", 0, 0);
		if (options->mode == _game_mode_infection)
		{
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "INITIAL ZOMBIES", "inf_zombies_spinner",
				"Number of players selected as infected at the start of the round.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "ZOMBIE SPEED", "inf_speed_spinner",
				"Movement speed percentage for infected players.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "SKULL DAMAGE", "inf_damage_spinner",
				"Melee damage percentage for infected players.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "ZOMBIE RESPAWN", "inf_respawn_spinner",
				"Respawn delay in seconds for infected players.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "COUNTDOWN", "inf_countdown_spinner",
				"Delay in seconds before the first zombies are chosen.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "ZOMBIE SHIELDS", "inf_shields_spinner",
				"Whether infected players spawn with energy shields.", 0, 0);
		}
		else if (options->mode == _game_mode_gun_game)
		{
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "WEAPON ORDER", "gg_order_spinner",
				"Order in which players progress through the Gun Game weapon ladder.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "MELEE DEMOTES", "gg_melee_spinner",
				"Demote victims down one weapon tier when killed by a melee attack.", 0, 0);
		}
		else if (options->mode == _game_mode_royale)
		{
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "BLEED OUT", "br_bleed_spinner",
				"Seconds a downed player can wait before bleeding out.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "REVIVE TIME", "br_revive_spinner",
				"Seconds required to revive a downed squadmate.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "GULAG", "br_gulag_spinner",
				"Give eliminated players a 1v1 second chance in the Gulag.", 0, 0);
		}
		else if (options->mode == _game_mode_glassed)
		{
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "SQUADS", "gl_squad_spinner",
				"Play in squads of two, or solos. Solos with more than 64 players play in twos. Squad-mates can hurt"
				" each other.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "GULAG", "br_gulag_spinner",
				"Your first death sends you to a 1v1 in the gulag. Win and you go back. It closes at the third surge.",
				0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "VEHICLES", "gl_vehicles_spinner",
				"Put three Warthogs and three Ghosts on the island, at spots drawn for each match.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "COVENANT", "gl_covenant_spinner",
				"Put three to five squads of the campaign's Covenant on the island, by the number of players, guarding"
				" loot. Two Hunters hold the middle: kill both for a prize. OFF takes them out too.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "MARINES", "gl_marines_spinner",
				"Put the campaign's Marines at the crashed Pelican, fighting the Covenant there once a player comes"
				" near. Hurt one and they turn on you. Needs COVENANT on.", 0, 0);
		}
		break;

	case HOST_SETUP_TAB_PLAYER:
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "NUMBER OF LIVES", "number_of_lives_spinner",
			"Lives per player before elimination, or Infinite.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "MAXIMUM HEALTH", "maximum_health_spinner",
			"Percentage of normal player health.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "SHIELDS", "shields_spinner",
			"Enable or disable recharging energy shields.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "RESPAWN TIME", "respawn_time_spinner",
			"Base delay before respawning after death.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "RESPAWN TIME GROWTH", "respawn_time_growth_spinner",
			"Extra respawn delay added each time a player dies.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "ODD MAN OUT", "odd_man_out_spinner",
			"In team games, delay respawns when one team has fewer players.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "INVISIBLE PLAYERS", "invisible_players_spinner",
			"Grant permanent active camouflage to all players.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "SUICIDE PENALTY", "suicide_penalty_spinner",
			"Extra respawn delay added after committing suicide.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "AIM ASSIST", "aim_assist_spinner",
			"Allow or block mouse-and-keyboard aim assist on this server.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_SETTING, "SHIELD EFFECTS", "shield_effects_spinner",
			"Visual shield feedback shown on damaged players across all machines.", 0, 0);
		break;

	case HOST_SETUP_TAB_ITEMS:
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "INFINITE GRENADES", "item_options_infinite_grenades_spinner",
			"Give every player an unlimited supply of grenades.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "LOADOUT", "loadout_spinner",
			"Use a classic Weapon Set or pick exact Primary and Secondary starting weapons.", 0, 0);
		if (options && options->loadout == _loadout_custom)
		{
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "PRIMARY WEAPON", "primary_weapon_spinner",
				"Starting primary weapon for all players.", 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "SECONDARY WEAPON", "secondary_weapon_spinner",
				"Starting secondary weapon for all players.", 0, 0);
		}
		else
		{
			host_setup_row_add(HOST_SETUP_ROW_OPTION, "WEAPON SET", "item_options_weapon_set_spinner",
				"Which weapons spawn on the map and in players' hands.", 0, 0);
		}
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "STARTING EQUIPMENT", "item_options_starting_equipment_spinner",
			"Custom uses the weapon set's starting gear; Generic starts with Assault Rifle and Pistol.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "MAP WEAPONS", "map_weapons_spinner",
			"Whether weapons placed on the map spawn normally or are removed.", 0, 0);
		break;

	case HOST_SETUP_TAB_VEHICLES:
	{
		static char const *const vehicle_labels[NUMBER_OF_VARIANT_VEHICLES] =
		{
			"WARTHOG", "GHOST", "SCORPION", "ROCKET WARTHOG", "BANSHEE", "GUN TURRET"
		};
		short side, v;

		host_setup_row_add(HOST_SETUP_ROW_HEADING, "GENERAL", NULL, NULL, 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "VEHICLE RESPAWN TIME", "vehicles_respawn_spinner",
			"How long before abandoned vehicles return to their starting positions.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "VEHICLE RIDING", "vehicle_riding_spinner",
			"Allow players to ride on Scorpion tank treads and vehicle hulls.", 0, 0);
		for (side = 0; side < 2; side++)
		{
			host_setup_row_add(HOST_SETUP_ROW_HEADING, side == 0 ? "RED TEAM" : "BLUE TEAM", NULL, NULL, 0, 0);
			host_setup_row_add(HOST_SETUP_ROW_VEHICLE_PRESET, "VEHICLE SET", NULL,
				side == 0 ? "Vehicle spawn preset for Red Team (or all players in Free for All)." :
				"Vehicle spawn preset for Blue Team.", side, 0);
			for (v = 0; v < NUMBER_OF_VARIANT_VEHICLES; v++)
			{
				host_setup_row_add(HOST_SETUP_ROW_VEHICLE_COUNT, vehicle_labels[v], NULL,
					"Maximum number of this vehicle to spawn for this team. Changing sets preset to Custom.", side, v);
			}
		}
		break;
	}

	case HOST_SETUP_TAB_TEAM:
		host_setup_row_add(HOST_SETUP_ROW_HEADING, "INDICATORS", NULL, NULL, 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "OBJECTIVES INDICATOR", "indicator_options_radar display_spinner",
			"Show objectives on the motion tracker, as nav points, or hide them.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "PLAYERS ON RADAR", "indicator_options_players_on_radar_spinner",
			"Show all moving players, teammates only, or no players on the motion tracker.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "FRIENDS ON SCREEN", "indicator_options_friends_on_screen_spinner",
			"Display teammate arrows over friendly players on screen.", 0, 0);
		/* (Glassed's squads are no teams of the game's: none of these does
		anything there, and squad-mates hurt each other whatever they say,
		which SQUADS says) */
		if (mode == _game_mode_glassed)
			break;
		host_setup_row_add(HOST_SETUP_ROW_HEADING, "TEAMPLAY", NULL, NULL, 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "FRIENDLY FIRE", "friendly_fire_spinner",
			"Controls whether teammates can damage each other.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "FRIENDLY FIRE PENALTY", "friendly_fire_penalty_spinner",
			"Extra respawn delay added after betraying a teammate.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "AUTO TEAM BALANCE", "autobalance_spinner",
			"Automatically keep Red and Blue teams balanced in player count.", 0, 0);
		host_setup_row_add(HOST_SETUP_ROW_OPTION, "FORCE TEAM SPAWNS", "force_team_spawns_spinner",
			"Spawn each team on its own side of the map as in Capture the Flag.", 0, 0);
		break;
	}
}

/* Format display text for a gametype_options[] entry by spinner name and choice index */
static void host_setup_option_text(struct gametype_option const *option, short index, char *out, unsigned long size)
{
	static char const *const mode_names[] = { "NONE", "SWAT", "INFECTION", "GUN GAME", "ROYALE" };
	static char const *const gg_order_names[] = { "STRONGEST FIRST", "WEAKEST FIRST", "RANDOM" };
	static char const *const weapon_set_names[] =
	{
		"NORMAL", "PISTOLS", "RIFLES", "PLASMA WEAPONS", "SNIPER", "NO SNIPING",
		"ROCKET LAUNCHERS", "SHOTGUNS", "SHORT RANGE", "HUMAN", "COVENANT",
		"CLASSIC", "HEAVY WEAPONS", "NO GRENADES"
	};
	static char const *const loadout_names[] = { "WEAPON SET", "CUSTOM" };
	static char const *const loadout_weapons[] =
	{
		"NONE", "RANDOM", "ASSAULT RIFLE", "PISTOL", "SHOTGUN",
		"SNIPER RIFLE", "ROCKET LAUNCHER", "PLASMA PISTOL", "PLASMA RIFLE", "NEEDLER"
	};
	static char const *const radar_display_names[] = { "MOTION TRACKER", "NAV POINTS", "NONE" };
	static char const *const radar_players_names[] = { "ALL", "FRIENDS", "NONE" };
	static char const *const single_flag_names[] = { "OFF", "1 MINUTE", "2 MINUTES", "3 MINUTES", "5 MINUTES", "10 MINUTES" };
	static char const *const trait_names[] = { "NONE", "INVISIBLE", "EXTRA DAMAGE", "DAMAGE RESISTANT" };
	static char const *const speed_names[] = { "NORMAL", "SLOW", "FAST" };
	static char const *const ball_type_names[] = { "NORMAL", "REVERSE TAG", "JUGGERNAUT" };
	static char const *const team_scoring_names[] = { "MINIMUM", "MAXIMUM", "SUM" };
	static char const *const race_type_names[] = { "NORMAL", "ANY ORDER", "RALLY" };
	static char const *const ff_names[] = { "OFF", "ON", "SHIELD ONLY", "EXPLOSIVES ONLY" };
	static char const *const vehicle_respawn_names[] =
	{
		"NEVER", "30 SECONDS", "60 SECONDS", "90 SECONDS", "2 MINUTES", "3 MINUTES", "5 MINUTES"
	};
	long val;
	char const *s = option->spinner;

	index = (short)PIN(index, 0, option->count - 1);
	val = option->values[index];

	if (!strcmp(s, "oce_mode_spinner"))
		snprintf(out, size, "%s", mode_names[PIN(index, 0, (short)NUMBEROF(mode_names) - 1)]);
	else if (!strcmp(s, "oce_hardcore_spinner") || !strcmp(s, "inf_shields_spinner") ||
		!strcmp(s, "gg_melee_spinner") || !strcmp(s, "br_gulag_spinner") ||
		!strcmp(s, "autobalance_spinner") || !strcmp(s, "force_team_spawns_spinner") ||
		!strcmp(s, "kills_score_spinner") || !strcmp(s, "vehicle_riding_spinner"))
		snprintf(out, size, "%s", val ? "ON" : "OFF");
	else if (!strcmp(s, "shields_spinner") || !strcmp(s, "gl_vehicles_spinner") || !strcmp(s, "gl_covenant_spinner") ||
		!strcmp(s, "gl_marines_spinner"))
		snprintf(out, size, "%s", val ? "OFF" : "ON");
	else if (!strcmp(s, "map_weapons_spinner"))
		snprintf(out, size, "%s", val ? "NONE" : "NORMAL");
	else if (!strcmp(s, "item_options_starting_equipment_spinner"))
		snprintf(out, size, "%s", val ? "GENERIC" : "CUSTOM");
	else if (!strcmp(s, "odd_man_out_spinner") || !strcmp(s, "invisible_players_spinner") ||
		!strcmp(s, "item_options_infinite_grenades_spinner") || !strcmp(s, "indicator_options_friends_on_screen_spinner") ||
		!strcmp(s, "assault_spinner") || !strcmp(s, "flag_must_reset_spinner") ||
		!strcmp(s, "flag_at_home_spinner") || !strcmp(s, "koth_moving_hill_spinner") ||
		!strcmp(s, "koth_team_play_spinner") || !strcmp(s, "random_start_spinner") ||
		!strcmp(s, "team_play_spinner") || !strcmp(s, "kill_penalty_spinner"))
		snprintf(out, size, "%s", val ? "YES" : "NO");
	else if (!strcmp(s, "death_bonus_spinner") || !strcmp(s, "kill_in_order_spinner"))
		snprintf(out, size, "%s", val ? "NO" : "YES");
	else if (!strcmp(s, "inf_speed_spinner") || !strcmp(s, "inf_damage_spinner"))
		snprintf(out, size, "%ld%%", val);
	else if (!strcmp(s, "inf_respawn_spinner") || !strcmp(s, "inf_countdown_spinner") ||
		!strcmp(s, "br_bleed_spinner") || !strcmp(s, "br_revive_spinner"))
		snprintf(out, size, val == 0 ? "NONE" : "%ld SEC", val);
	else if (!strcmp(s, "gg_order_spinner"))
		snprintf(out, size, "%s", gg_order_names[PIN(index, 0, (short)NUMBEROF(gg_order_names) - 1)]);
	else if (!strcmp(s, "number_of_lives_spinner"))
		snprintf(out, size, val == 0 ? "INFINITE" : "%ld", val);
	else if (!strcmp(s, "maximum_health_spinner"))
		snprintf(out, size, "%ld%%", val * 10);
	else if (!strcmp(s, "respawn_time_spinner") || !strcmp(s, "respawn_time_growth_spinner") ||
		!strcmp(s, "suicide_penalty_spinner"))
		snprintf(out, size, val == 0 ? "NONE" : "%ld SEC", val / 30);
	else if (!strcmp(s, "friendly_fire_penalty_spinner"))
		snprintf(out, size, val == 0 ? "NONE" : "%ld SEC", val);
	else if (!strcmp(s, "item_options_weapon_set_spinner"))
		snprintf(out, size, "%s", weapon_set_names[PIN(index, 0, (short)NUMBEROF(weapon_set_names) - 1)]);
	else if (!strcmp(s, "loadout_spinner"))
		snprintf(out, size, "%s", loadout_names[PIN(index, 0, (short)NUMBEROF(loadout_names) - 1)]);
	else if (!strcmp(s, "primary_weapon_spinner") || !strcmp(s, "secondary_weapon_spinner"))
		snprintf(out, size, "%s", loadout_weapons[PIN(index, 0, (short)NUMBEROF(loadout_weapons) - 1)]);
	else if (!strcmp(s, "indicator_options_radar display_spinner"))
		snprintf(out, size, "%s", radar_display_names[PIN(index, 0, (short)NUMBEROF(radar_display_names) - 1)]);
	else if (!strcmp(s, "indicator_options_players_on_radar_spinner"))
		snprintf(out, size, "%s", radar_players_names[PIN(index, 0, (short)NUMBEROF(radar_players_names) - 1)]);
	else if (!strcmp(s, "single_flag_spinner"))
		snprintf(out, size, "%s", single_flag_names[PIN(index, 0, (short)NUMBEROF(single_flag_names) - 1)]);
	else if (!strcmp(s, "time_limit_spinner"))
		snprintf(out, size, val == 0 ? "UNLIMITED" : "%ld MIN", val);
	else if (!strcmp(s, "koth_multi_hill_spinner"))
		snprintf(out, size, val == 0 ? "OFF" : "%ld HILLS", val);
	else if (!strcmp(s, "trait_with_ball_spinner") || !strcmp(s, "trait_without_ball_spinner"))
		snprintf(out, size, "%s", trait_names[PIN(index, 0, (short)NUMBEROF(trait_names) - 1)]);
	else if (!strcmp(s, "speed_with_ball_spinner"))
		snprintf(out, size, "%s", speed_names[PIN(index, 0, (short)NUMBEROF(speed_names) - 1)]);
	else if (!strcmp(s, "ball_type_spinner"))
		snprintf(out, size, "%s", ball_type_names[PIN(index, 0, (short)NUMBEROF(ball_type_names) - 1)]);
	else if (!strcmp(s, "team_scoring_spinner"))
		snprintf(out, size, "%s", team_scoring_names[PIN(index, 0, (short)NUMBEROF(team_scoring_names) - 1)]);
	else if (!strcmp(s, "race_type_spinner"))
		snprintf(out, size, "%s", race_type_names[PIN(index, 0, (short)NUMBEROF(race_type_names) - 1)]);
	else if (!strcmp(s, "friendly_fire_spinner"))
		snprintf(out, size, "%s", ff_names[PIN(index, 0, (short)NUMBEROF(ff_names) - 1)]);
	else if (!strcmp(s, "vehicles_respawn_spinner"))
		snprintf(out, size, "%s", vehicle_respawn_names[PIN(index, 0, (short)NUMBEROF(vehicle_respawn_names) - 1)]);
	else
		snprintf(out, size, "%ld", val);
}

/* Read the model's choice shown-text for a _option_setting spinner */
static boolean host_setup_setting_info(char const *spinner, struct pc_menu_setting *out_setting,
	char const **out_shown, short *out_index)
{
	struct halo_menu_model const *model = menu_engine_model();
	struct gametype_option const *option = gametype_option_named(spinner);
	long i;

	if (!option || !gametype_option_setting(option, out_setting))
		return FALSE;
	*out_index = gametype_option_setting_index(option);
	*out_shown = out_setting->values[*out_index];
	for (i = 0; model && i < model->row_count; i++)
	{
		struct halo_menu_model_row const *row = &model->rows[i];
		char const *leaf;

		if (strcmp(row->kind, "node") || !row->setting)
			continue;
		leaf = strrchr(row->key, '/');
		if (strcmp(leaf ? leaf + 1 : row->key, option->spinner))
			continue;
		if (*out_index >= 0 && *out_index < row->choice_count &&
			model->choices[row->first_choice + *out_index].shown)
		{
			*out_shown = model->choices[row->first_choice + *out_index].shown;
		}
		break;
	}
	return TRUE;
}

static boolean host_setup_is_heading(short index)
{
	return index >= 0 && index < host_setup.row_count && host_setup.rows[index].kind == HOST_SETUP_ROW_HEADING;
}

static int host_setup_scroll_takes(void *data, short index)
{
	(void)data;
	return index >= 0 && index < host_setup.row_count && !host_setup_is_heading(index);
}

static short host_setup_first_selectable(void)
{
	short i;

	for (i = 0; i < host_setup.row_count; i++)
	{
		if (!host_setup_is_heading(i))
			return i;
	}
	return 0;
}

static void host_setup_scroll_frame(struct menu_table_view *view)
{
	short count = host_setup.row_count;
	short shown = view->shown;
	short focus;
	boolean take = view->focused != NONE || host_setup.refocus;

	if (host_setup_scroll.step != view->step)
		menu_scroll_init(&host_setup_scroll, count, view->step, view->window);
	else
		menu_scroll_resize(&host_setup_scroll, count, view->window);
	host_setup_scroll.takes = host_setup_scroll_takes;
	host_setup_scroll.takes_data = NULL;
	if (host_setup.refocus)
	{
		short target = host_setup.refocus_target;

		host_setup.refocus = FALSE;
		if (count > 0)
		{
			target = (short)PIN(target, 0, count - 1);
			if (!host_setup_scroll_takes(NULL, target))
				target = host_setup_first_selectable();
			host_setup_scroll.chosen = target;
			menu_scroll_to(&host_setup_scroll, 0.0f);
			menu_scroll_reveal(&host_setup_scroll, target);
			host_setup_scroll.offset = host_setup_scroll.target;
		}
		else
		{
			host_setup_scroll.chosen = MENU_SCROLL_NONE;
			host_setup_scroll.offset = host_setup_scroll.target = 0.0f;
		}
		host_setup_scroll_told = NONE;
	}
	else if (view->want != NONE && view->want >= 0 && view->want < count && host_setup_scroll_takes(NULL, view->want))
	{
		take = TRUE;
		menu_scroll_device(&host_setup_scroll);
		host_setup_scroll.chosen = view->want;
		menu_scroll_reveal(&host_setup_scroll, view->want);
	}
	else if (view->focused != NONE && (short)(host_setup.first + view->focused) != host_setup_scroll_told &&
		host_setup_scroll_takes(NULL, (short)(host_setup.first + view->focused)))
	{
		host_setup_scroll.chosen = (short)(host_setup.first + view->focused);
	}
	menu_scroll_tick(&host_setup_scroll, view->elapsed, !config_boolean("display.menu_smooth_scroll"));
	host_setup_scroll.pointer_active = view->pointer >= 0.0f;
	if (host_setup_scroll.pointer_active)
	{
		short was = host_setup_scroll.chosen;

		host_setup_scroll.pointer_y = view->pointer;
		menu_scroll_after_scroll(&host_setup_scroll, host_setup_scroll_takes, NULL);
		if (host_setup_scroll.entered != MENU_SCROLL_NONE && view->pointer != host_setup_scroll_pointer_was)
			ui_play_audio_feedback_sound(SOUND_CURSOR);
		host_setup_scroll.entered = MENU_SCROLL_NONE;
		if (host_setup_scroll.chosen != was && host_setup_scroll.chosen == host_setup_scroll.hover &&
			view->pointer != host_setup_scroll_pointer_was)
		{
			menu_scroll_reveal(&host_setup_scroll, host_setup_scroll.chosen);
		}
	}
	host_setup_scroll_pointer_was = view->pointer;
	if (count && (host_setup_scroll.chosen == MENU_SCROLL_NONE || !host_setup_scroll_takes(NULL, host_setup_scroll.chosen)))
		menu_scroll_step(&host_setup_scroll, 1, host_setup_scroll_takes, NULL);
	host_setup.first = menu_scroll_first(&host_setup_scroll);
	host_setup.chosen = count ?
		(short)PIN(host_setup_scroll.chosen != MENU_SCROLL_NONE ? host_setup_scroll.chosen : 0, 0, count - 1) : 0;
	host_setup.shown = shown;
	focus = (short)PIN(host_setup.chosen - host_setup.first, 0, MAX(0, shown - 1));
	host_setup_scroll_told = (short)(host_setup.first + focus);
	if (take && count > 0)
		view->focus = focus;
	view->count = count;
	view->first = host_setup.first;
	view->chosen = count ? host_setup.chosen : NONE;
	view->shift = menu_scroll_shift(&host_setup_scroll);
	view->offset = host_setup_scroll.offset;
	view->content = host_setup_scroll.content;
}

static int host_setup_scroll_step(short vertical)
{
	if (host_setup_scroll.step <= 0.0f)
		return FALSE;
	menu_scroll_device(&host_setup_scroll);
	menu_scroll_step(&host_setup_scroll, vertical, host_setup_scroll_takes, NULL);
	return TRUE;
}

static void host_setup_scroll_wheel(float notches)
{
	if (host_setup_scroll.step > 0.0f)
		menu_scroll_wheel(&host_setup_scroll, notches, 1.0f);
}

static void host_setup_scroll_to(float offset)
{
	if (host_setup_scroll.step <= 0.0f)
		return;
	menu_scroll_to(&host_setup_scroll, offset);
	host_setup_scroll.offset = host_setup_scroll.target;
}

static short host_setup_row_of_kind(short kind)
{
	short i;

	for (i = 0; i < host_setup.row_count; i++)
	{
		if (host_setup.rows[i].kind == kind)
			return i;
	}
	return host_setup_first_selectable();
}

static boolean host_setup_has_remote_players(void)
{
	void *server = global_network_game_server_get();
	struct network_game const *game = server ? network_game_server_get_game(server) : NULL;
	short local_machine = network_game_client_get_local_machine_index();
	long index;

	if (!game)
		return FALSE;
	for (index = 0; index < (long)NUMBEROF(game->players); index++)
	{
		if (network_player_is_valid(&game->players[index]) &&
			(short)game->players[index].machine_index != local_machine)
		{
			return TRUE;
		}
	}
	return FALSE;
}

static void host_setup_opened(void)
{
	boolean from_picker = host_setup.returning_from_picker;
	short return_kind = host_setup.return_row_kind;

	host_setup.returning_from_picker = FALSE;
	host_setup.return_row_kind = NONE;
	if (!from_picker)
	{
		host_setup.from_lobby = host_setup.pending_from_lobby;
		host_setup.pending_from_lobby = FALSE;
		host_setup.has_snapshot = TRUE;
		host_setup.snap_mode = multiplayer.mode;
		host_setup.snap_max_players_index = *server_settings_maximum_players_index();
		host_setup.snap_private = server_settings_private();
		csmemcpy(host_setup.snap_game_name, multiplayer.game_name, sizeof(host_setup.snap_game_name));
		csmemcpy(host_setup.snap_game_password, multiplayer.game_password, sizeof(host_setup.snap_game_password));
	}
	if (hosting_cooperative())
		gametype_setup_end();
	else
		gametype_setup_begin();
	if (!multiplayer.game_name[0] && player_ui_get_active_player_profile_index(0) != NONE)
	{
		struct player_profile profile;

		player_ui_get_active_player_profile(0, &profile);
		ustrncpy(multiplayer.game_name, profile.player_name, NUMBEROF(multiplayer.game_name) - 1);
	}
	p2p_set_hosting_public(multiplayer.mode == _multiplayer_mode_host_internet && !server_settings_private());
	p2p_friends_set_game_closed(hosting_cooperative() && !strcmp(config_string("network.coop_join"), "invite"));
	host_setup.tab = HOST_SETUP_TAB_SERVER;
	host_setup.editing_kind = NONE;
	host_setup_rows_build();
	host_setup.refocus = TRUE;
	host_setup.refocus_target = from_picker && return_kind != NONE ?
		host_setup_row_of_kind(return_kind) : host_setup_first_selectable();
}

static void host_setup_update(struct menu_table_view *view)
{
	short shown = view->shown;
	short focused = view->focused;
	short count;

	server_name_keyboard_closed();
	if (!text_field_editing(NULL))
		host_setup.editing_kind = NONE;
	host_setup_rows_build();
	if (view->step > 0.0f)
	{
		host_setup_scroll_frame(view);
		return;
	}
	count = host_setup.row_count;
	host_setup.shown = shown;
	if (host_setup.refocus && shown > 0)
	{
		short target = count ? (short)PIN(host_setup.refocus_target, 0, count - 1) : 0;

		host_setup.refocus = FALSE;
		if (count && !host_setup_scroll_takes(NULL, target))
			target = host_setup_first_selectable();
		host_setup.chosen = target;
		host_setup.first = (short)PIN(target, 0, MAX(0, count - shown));
		if (count > 0)
		{
			focused = (short)(host_setup.chosen - host_setup.first);
			view->focus = focused;
		}
	}
	else if (view->want != NONE && view->want >= 0 && view->want < count && shown > 0)
	{
		host_setup.first = (short)PIN(host_setup.first, view->want - shown + 1, view->want);
		focused = (short)(view->want - host_setup.first);
		view->focus = focused;
	}
	if (focused != NONE && focused == shown - 1 && host_setup.first + shown < count && list_scrolls_at_end())
	{
		host_setup.first++;
		view->focus = --focused;
	}
	else if (focused == 0 && host_setup.first > 0 && list_scrolls_at_end())
	{
		host_setup.first--;
		view->focus = ++focused;
	}
	host_setup.first = (short)PIN(host_setup.first, 0, MAX(0, count - shown));
	if (focused != NONE && host_setup.first + focused < count && !host_setup_is_heading((short)(host_setup.first + focused)))
		host_setup.chosen = (short)(host_setup.first + focused);
	host_setup.chosen = count ? (short)PIN(host_setup.chosen, 0, count - 1) : 0;
	if (count && host_setup_is_heading(host_setup.chosen))
		host_setup.chosen = host_setup_first_selectable();
	view->count = count;
	view->first = host_setup.first;
	view->chosen = count ? host_setup.chosen : NONE;
}

static int host_setup_heading(short index, unsigned short *words, short size)
{
	if (!host_setup_is_heading(index))
		return FALSE;
	halo_menus_utf16(host_setup.rows[index].label, words, size);
	return TRUE;
}

static void host_setup_cell(short index, char const *column, int focused, struct menu_table_cell *cell)
{
	static char const *const game_mode_labels[] = { "GOAT H1 30 HZ", "GOAT H1 60 HZ", "GOAT H1 120 HZ", "LEGACY (30 HZ)" };
	static char const *const engine_labels[] = { "NONE", "CAPTURE THE FLAG", "SLAYER", "ODDBALL", "KING OF THE HILL", "RACE" };
	static char const *const preset_labels[] =
	{
		"DEFAULT", "NONE", "WARTHOGS", "GHOSTS", "SCORPIONS",
		"ROCKET WARTHOGS", "BANSHEES", "GUN TURRETS", "PC", "CUSTOM"
	};
	struct host_setup_row const *row;
	char text[128];

	(void)focused;
	if (index < 0 || index >= host_setup.row_count || host_setup_is_heading(index))
		return;
	row = &host_setup.rows[index];
	if (!strcmp(column, "label"))
	{
		halo_menus_utf16(row->label, cell->text, MENU_TABLE_TEXT_LENGTH);
		return;
	}
	if (strcmp(column, "value"))
		return;

	text[0] = 0;
	switch (row->kind)
	{
	case HOST_SETUP_ROW_MAP:
	{
		char const *level = host_setup_map_level();
		wchar_t map_wide[ROW_TEXT_LENGTH];

		/* (one that does not step has no arrows) */
		cell->opens = host_setup_map_kept() ? MENU_TABLE_OPENS_PLAIN : MENU_TABLE_OPENS_LIST;
		if (level[0])
		{
			lobby_board_map_text(level, map_wide, NUMBEROF(map_wide));
			host_map_wide_to_utf8(map_wide, text, sizeof(text), FALSE);
		}
		if (!text[0])
			snprintf(text, sizeof(text), "SELECT MAP");
		break;
	}

	case HOST_SETUP_ROW_GAMETYPE:
	{
		struct game_variant *variant = edit_variant();

		cell->opens = MENU_TABLE_OPENS_LIST;
		if (variant && variant->human_readable_game_description[0])
			host_map_wide_to_utf8(variant->human_readable_game_description, text, sizeof(text), FALSE);
		if (!text[0])
			snprintf(text, sizeof(text), "SELECT GAMETYPE");
		break;
	}

	case HOST_SETUP_ROW_NETWORK:
		snprintf(text, sizeof(text), "%s",
			server_settings_local_game() ? "OFFLINE" :
			server_settings_internet_host() ? "INTERNET" : "LOCAL NETWORK");
		break;

	case HOST_SETUP_ROW_GAME_NAME:
		cell->opens = MENU_TABLE_OPENS_PLAIN;
		if (host_setup.editing_kind == HOST_SETUP_ROW_GAME_NAME && text_field_editing(NULL))
		{
			cell->editing = TRUE;
			return;
		}
		wide_to_text(multiplayer.game_name, text, sizeof(text));
		if (!text[0])
			snprintf(text, sizeof(text), "(UNNAMED)");
		break;

	case HOST_SETUP_ROW_MAX_PLAYERS:
		snprintf(text, sizeof(text), "%d",
			(int)maximum_players[PIN(*server_settings_maximum_players_index(), 0, NUMBEROF(maximum_players) - 1)]);
		break;

	case HOST_SETUP_ROW_GAME_MODE:
		snprintf(text, sizeof(text), "%s",
			game_mode_labels[PIN(server_settings_game_mode(), 0, (short)NUMBEROF(game_mode_labels) - 1)]);
		break;

	case HOST_SETUP_ROW_LISTING:
		snprintf(text, sizeof(text), "%s", server_settings_private() ? "PRIVATE" : "PUBLIC");
		break;

	case HOST_SETUP_ROW_PASSWORD:
	{
		short i;

		cell->opens = MENU_TABLE_OPENS_PLAIN;
		if (host_setup.editing_kind == HOST_SETUP_ROW_PASSWORD && text_field_editing(NULL))
		{
			cell->editing = TRUE;
			return;
		}
		for (i = 0; multiplayer.game_password[i] && i < (short)sizeof(text) - 1; i++)
			text[i] = '*';
		text[i] = 0;
		if (!i)
			snprintf(text, sizeof(text), "NONE");
		break;
	}

	case HOST_SETUP_ROW_INVITE:
		cell->opens = MENU_TABLE_OPENS_PLAIN;
		if (multiplayer.mode != _multiplayer_mode_host_internet)
			snprintf(text, sizeof(text), "LOCAL NETWORK ONLY");
		else if (!config_boolean("network.online"))
			snprintf(text, sizeof(text), "INTERNET PLAY OFF");
		else if (p2p_invite_link(text, sizeof(text)))
			snprintf(text, sizeof(text), "COPY LINK");
		else
			snprintf(text, sizeof(text), "AFTER START");
		break;

	case HOST_SETUP_ROW_ENGINE:
	{
		struct game_variant *variant = edit_variant();
		long engine = variant ? PIN(variant->game_engine_index, 1, 5) : game_engine_slayer;

		snprintf(text, sizeof(text), "%s", engine_labels[engine]);
		break;
	}

	case HOST_SETUP_ROW_OPTION:
	{
		struct gametype_option const *option = gametype_option_named(row->spinner);
		struct game_variant *variant = edit_variant();
		struct game_variant_options *options = edit_options();

		if (option && variant && options)
		{
			short idx = gametype_option_index(option, gametype_option_value(option, variant, options));

			if (!strcmp(option->spinner, "oce_mode_spinner") && !royale_enabled() && idx >= option->count - 1)
				idx = 0;
			/* (Glassed's and Duel's MODE does not step: no arrows) */
			if (gametype_option_kept_name(option, gametype_option_value(option, variant, options)))
				cell->opens = MENU_TABLE_OPENS_PLAIN;
			if (!gametype_option_text_ours(option, gametype_option_value(option, variant, options), text, sizeof(text)))
				host_setup_option_text(option, idx, text, sizeof(text));
		}
		break;
	}

	case HOST_SETUP_ROW_SETTING:
	{
		struct pc_menu_setting setting;
		char const *shown = NULL;
		short idx = 0;

		if (host_setup_setting_info(row->spinner, &setting, &shown, &idx) && shown)
			snprintf(text, sizeof(text), "%s", shown);
		break;
	}

	case HOST_SETUP_ROW_VEHICLE_PRESET:
	{
		struct game_variant_options *options = edit_options();

		if (options)
		{
			byte set = options->vehicle_set[row->arg0];
			short idx = set == VARIANT_VEHICLE_SET_CUSTOM ? VEHICLE_PRESET_CUSTOM :
				set == VARIANT_VEHICLE_SET_PC ? VEHICLE_PRESET_PC : (short)MIN(set, VEHICLE_PRESET_PC - 1);

			snprintf(text, sizeof(text), "%s", preset_labels[PIN(idx, 0, (short)NUMBEROF(preset_labels) - 1)]);
		}
		break;
	}

	case HOST_SETUP_ROW_VEHICLE_COUNT:
	{
		struct game_variant_options *options = edit_options();

		if (options)
		{
			short cnt = (short)MIN(options->vehicle_counts[row->arg0][row->arg1], MAXIMUM_VARIANT_VEHICLE_COUNT);

			if (cnt == 0)
				snprintf(text, sizeof(text), "NONE");
			else
				snprintf(text, sizeof(text), "%d", (int)cnt);
		}
		break;
	}
	}
	if (text[0])
		halo_menus_utf16(text, cell->text, MENU_TABLE_TEXT_LENGTH);
}

struct menu_table_source const pc_menu_host_setup_source =
{
	host_setup_update, host_setup_heading, host_setup_cell, host_setup_opened, NULL,
	host_setup_scroll_step, host_setup_scroll_wheel, host_setup_scroll_to, NULL, NULL
};

int pc_menu_host_setup_value(char const *name, char *value, unsigned long size)
{
	if (!value || !size)
		return 0;
	value[0] = 0;
	if (!strcmp(name, "host_setup.detail"))
	{
		wchar_t type[ROW_TEXT_LENGTH];
		char type_utf8[96];

		if (hosting_cooperative())
			snprintf(value, size, "CO-OP");
		else
		{
			gametype_setup_type(type);
			host_map_wide_to_utf8(type, type_utf8, sizeof(type_utf8), FALSE);
			snprintf(value, size, "%s", type_utf8[0] ? type_utf8 : "MULTIPLAYER");
		}
		return 1;
	}
	if (!strcmp(name, "host_setup.tab"))
	{
		snprintf(value, size, "%s", host_setup_tab_ids[PIN(host_setup.tab, 0, NUMBER_OF_HOST_SETUP_TABS - 1)]);
		return 1;
	}
	if (!strcmp(name, "host_setup.network"))
		return !server_settings_local_game() ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_setup.coop"))
		return hosting_cooperative() ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_setup.mp"))
		return !hosting_cooperative() ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_setup.empty"))
	{
		snprintf(value, size, "No options available.");
		return 1;
	}
	if (!strcmp(name, "host_setup.accept"))
	{
		snprintf(value, size, "%s", host_setup.from_lobby ? "APPLY" : "START GAME");
		return 1;
	}
	if (host_setup.chosen >= 0 && host_setup.chosen < host_setup.row_count && !host_setup_is_heading(host_setup.chosen))
	{
		struct host_setup_row const *row = &host_setup.rows[host_setup.chosen];

		if (!strcmp(name, "host_setup.panel.picture"))
		{
			if (row->kind == HOST_SETUP_ROW_MAP)
			{
				char const *level = host_setup_map_level();

				if (level[0] && campaign_level_of(level) == NONE)
				{
					snprintf(value, size, "%d", (int)lobby_map_frame(level));
					return 1;
				}
			}
			return 0;
		}
		if (!strcmp(name, "host_setup.panel.mission"))
		{
			if (row->kind == HOST_SETUP_ROW_MAP)
			{
				char const *map = host_setup_map_level();
				short level = map[0] ? campaign_level_of(map) : NONE;

				if (level != NONE)
				{
					snprintf(value, size, "%d", (int)level);
					return 1;
				}
			}
			return 0;
		}
		if (!strcmp(name, "host_setup.panel.gametype"))
		{
			if (row->kind == HOST_SETUP_ROW_GAMETYPE && !hosting_cooperative())
			{
				struct game_variant *variant = edit_variant();

				if (variant)
				{
					snprintf(value, size, "%d", (int)gametype_picture_frame(variant->game_engine_index));
					return 1;
				}
			}
			return 0;
		}
		if (!strcmp(name, "host_setup.panel.title"))
		{
			snprintf(value, size, "%s", row->label ? row->label : "");
			return value[0] != 0;
		}
		if (!strcmp(name, "host_setup.panel.meta"))
		{
			snprintf(value, size, "%s", host_setup_tab_titles[PIN(host_setup.tab, 0, NUMBER_OF_HOST_SETUP_TABS - 1)]);
			return 1;
		}
		if (!strcmp(name, "host_setup.panel.help"))
		{
			if (row->kind == HOST_SETUP_ROW_INVITE)
			{
				char link[TEXT_FIELD_LENGTH];

				if (multiplayer.mode != _multiplayer_mode_host_internet)
					snprintf(value, size, "Local network game only. Start an Internet game to create an invite link.");
				else if (!config_boolean("network.online"))
					snprintf(value, size, "Internet play is turned off in Settings.");
				else if (p2p_invite_link(link, sizeof(link)))
					snprintf(value, size, "Press A or click to copy:\n%s", link);
				else
					snprintf(value, size, "The invite link is created once you start the game and enter the lobby.");
				return 1;
			}
			snprintf(value, size, "%s", row->help ? row->help : "");
			return value[0] != 0;
		}
	}
	return 0;
}

static short host_setup_action_index(short row)
{
	if (row == NONE)
		return host_setup.chosen;
	if (!ui_widget_port_hover_focused() && !ui_widget_port_touch_menus() &&
		(host_setup.chosen < host_setup.first || host_setup.chosen >= host_setup.first + host_setup.shown))
	{
		return host_setup.chosen;
	}
	return (short)(host_setup.first + row);
}

static boolean host_setup_step_row(struct widget_instance *widget, struct event_record *event, short index, short delta,
	boolean activate, boolean *widget_deleted)
{
	struct host_setup_row const *row;

	if (index < 0 || index >= host_setup.row_count || host_setup_is_heading(index))
		return FALSE;
	row = &host_setup.rows[index];

	switch (row->kind)
	{
	case HOST_SETUP_ROW_MAP:
		if (host_setup_map_kept())
			return FALSE;
		if (activate)
		{
			if (text_field_editing(NULL))
			{
				text_field_end(TRUE);
				host_setup.editing_kind = NONE;
			}
			host_map.picker = TRUE;
			host_map.picker_from_lobby = FALSE;
			host_setup.returning_from_picker = TRUE;
			host_setup.return_row_kind = HOST_SETUP_ROW_MAP;
			ui_play_audio_feedback_sound(SOUND_FORWARD);
			return menu_tags_open(widget, event, HOST_SETUP_MAP_SCREEN, widget_deleted);
		}
		if (hosting_cooperative())
			return FALSE;
		{
			void *server = global_network_game_server_get();
			struct network_game const *game = server ? network_game_server_get_game(server) : NULL;
			char const *const *names;
			short last_used = 0;
			short count = ui_widget_port_multiplayer_maps(&names, &last_used);
			short cur = last_used, next, i;

			if (count <= 1)
				return FALSE;
			if (game && game->map.name[0])
			{
				for (i = 0; i < count; i++)
				{
					if (!_stricmp(names[i], game->map.name))
					{
						cur = i;
						break;
					}
				}
			}
			next = (short)((cur + delta + count) % count);
			if (!ui_widget_port_multiplayer_map_choose(next))
				return campaign_fail();
			ui_play_audio_feedback_sound(SOUND_CURSOR);
			return TRUE;
		}

	case HOST_SETUP_ROW_GAMETYPE:
		if (activate)
		{
			if (text_field_editing(NULL))
			{
				text_field_end(TRUE);
				host_setup.editing_kind = NONE;
			}
			host_gt.picker = TRUE;
			host_gt.picker_from_lobby = FALSE;
			host_setup.returning_from_picker = TRUE;
			host_setup.return_row_kind = HOST_SETUP_ROW_GAMETYPE;
			ui_play_audio_feedback_sound(SOUND_FORWARD);
			return menu_tags_open(widget, event, HOST_MAP_GAMETYPE_SCREEN, widget_deleted);
		}
		{
			long indices[MAXIMUM_GAMETYPES];
			short last_used = 0;
			short count = ui_widget_port_gametypes(indices, MAXIMUM_GAMETYPES, &last_used);
			struct game_variant *cur_variant = edit_variant();
			short cur = last_used, next, i;

			if (count <= 1)
				return FALSE;
			if (cur_variant && cur_variant->human_readable_game_description[0])
			{
				for (i = 0; i < count; i++)
				{
					struct game_variant candidate;

					if (playlist_profile_get(indices[i], &candidate) &&
						!ustrcmp(candidate.human_readable_game_description, cur_variant->human_readable_game_description))
					{
						cur = i;
						break;
					}
				}
			}
			next = (short)((cur + delta + count) % count);
			gametype_setup_end();
			if (!ui_widget_port_gametype_choose(indices[next]))
			{
				gametype_setup_begin();
				return campaign_fail();
			}
			gametype_setup_begin();
			ui_play_audio_feedback_sound(SOUND_CURSOR);
			return TRUE;
		}

	case HOST_SETUP_ROW_NETWORK:
	{
		static short const modes[] =
		{
			_multiplayer_mode_host_internet,
			_multiplayer_mode_host_lan,
			_multiplayer_mode_host_local
		};
		short cur = server_settings_local_game() ? 2 : server_settings_internet_host() ? 0 : 1;
		short count = (short)NUMBEROF(modes);
		short next = (short)((cur + delta + count) % count);
		short next_mode;

		if (next == 2 && host_setup_has_remote_players())
			next = (short)((next + delta + count) % count);
		next_mode = modes[next];
		if (next_mode != _multiplayer_mode_host_internet &&
			host_setup.editing_kind == HOST_SETUP_ROW_PASSWORD && text_field_editing(NULL))
		{
			text_field_end(FALSE);
			host_setup.editing_kind = NONE;
		}
		multiplayer.mode = next_mode;
		multiplayer.last_host_mode = next_mode;
		network_game_accept_remote_connections(next_mode != _multiplayer_mode_host_local);
		p2p_set_hosting_allowed(next_mode == _multiplayer_mode_host_internet);
		p2p_set_hosting_public(next_mode == _multiplayer_mode_host_internet && !server_settings_private());
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}

	case HOST_SETUP_ROW_GAME_NAME:
		if (!activate)
			return FALSE;
		if (text_field_editing(NULL))
		{
			text_field_end(TRUE);
			host_setup.editing_kind = NONE;
			return TRUE;
		}
		if (!halo_keyboard_prompts() && !ui_widget_port_touch_menus() && !keyboard_active())
		{
			csmemcpy(server_name_keyboard.text, multiplayer.game_name, sizeof(server_name_keyboard.text));
			server_name_keyboard.text[NUMBEROF(server_name_keyboard.text) - 1] = 0;
			server_name_keyboard.up = keyboard_field_launch(server_name_keyboard.text,
				(word)sizeof(server_name_keyboard.text), L"GAME NAME", L"The name the game shows in the lists of games");
			if (server_name_keyboard.up)
				return TRUE;
		}
		{
			char text[TEXT_FIELD_LENGTH];

			wide_to_text(multiplayer.game_name, text, sizeof(text));
			text_field_begin(widget, text, NUMBEROF(multiplayer.game_name) - 1, game_name_done);
			text_field.enter_ends = TRUE;
			host_setup.editing_kind = HOST_SETUP_ROW_GAME_NAME;
		}
		return TRUE;

	case HOST_SETUP_ROW_PASSWORD:
		if (!activate)
			return FALSE;
		if (text_field_editing(NULL))
		{
			text_field_end(TRUE);
			host_setup.editing_kind = NONE;
			return TRUE;
		}
		if (keyboard_new() && !halo_keyboard_prompts() && !ui_widget_port_touch_menus() && !keyboard_active())
		{
			struct keyboard_request request;
			short i;

			for (i = 0; multiplayer.game_password[i] && i < PASSWORD_LENGTH; i++)
				server_password_keyboard_text[i] = (wchar_t)(unsigned char)multiplayer.game_password[i];
			server_password_keyboard_text[i] = 0;
			memset(&request, 0, sizeof(request));
			request.kind = KEYBOARD_FIELD;
			request.local_player = NONE;
			request.controller = NONE;
			request.text = server_password_keyboard_text;
			request.maximum = PASSWORD_LENGTH;
			request.title = L"PASSWORD";
			request.caption = L"The password players type to join";
			request.masked = TRUE;
			request.closed = server_password_keyboard_closed;
			if (keyboard_open(&request))
				return TRUE;
		}
		text_field_begin_masked(widget, multiplayer.game_password, PASSWORD_LENGTH, server_password_done);
		text_field.enter_ends = TRUE;
		host_setup.editing_kind = HOST_SETUP_ROW_PASSWORD;
		return TRUE;

	case HOST_SETUP_ROW_INVITE:
		if (!activate)
			return FALSE;
		return invite_copy();

	case HOST_SETUP_ROW_MAX_PLAYERS:
	{
		short *idx = server_settings_maximum_players_index();
		short count = (short)NUMBEROF(maximum_players);

		*idx = (short)((*idx + delta + count) % count);
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}

	case HOST_SETUP_ROW_GAME_MODE:
	{
		short count = (short)NUMBEROF(server_settings_game_modes);
		short next = (short)((server_settings_game_mode() + delta + count) % count);

		server_settings_game_mode_set(next);
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}

	case HOST_SETUP_ROW_LISTING:
	{
		boolean next_private = !server_settings_private();

		if (next_private && host_setup.editing_kind == HOST_SETUP_ROW_PASSWORD && text_field_editing(NULL))
		{
			text_field_end(FALSE);
			host_setup.editing_kind = NONE;
		}
		server_settings_private_set(next_private);
		p2p_set_hosting_public(!next_private);
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}

	case HOST_SETUP_ROW_ENGINE:
	{
		struct game_variant *variant = edit_variant();
		long cur, next;

		if (!variant)
			return FALSE;
		cur = PIN(variant->game_engine_index, 1, 5) - 1;
		next = ((cur + delta + 5) % 5) + 1;
		if (variant->game_engine_index != next)
		{
			csmemset(&variant->game_engine_variant, 0, sizeof(variant->game_engine_variant));
			variant->game_engine_index = next;
		}
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}

	case HOST_SETUP_ROW_OPTION:
	{
		struct gametype_option const *option = gametype_option_named(row->spinner);
		struct game_variant *variant = edit_variant();
		struct game_variant_options *options = edit_options();
		short count, idx, next;

		if (!option || !variant || !options || option->count <= 0)
			return FALSE;
		if (gametype_option_kept_name(option, gametype_option_value(option, variant, options)))
			return FALSE;
		count = option->count;
		if (!strcmp(option->spinner, "oce_mode_spinner") && !royale_enabled())
			count = (short)MAX(1, count - 1);
		idx = gametype_option_index(option, gametype_option_value(option, variant, options));
		if (idx >= count)
			idx = 0;
		next = (short)((idx + delta + count) % count);
		gametype_option_value_set(option, option->values[next], variant, options);
		if (!strcmp(option->spinner, "oce_mode_spinner") && variant->game_engine_index == game_engine_slayer)
		{
			if (options->mode == _game_mode_infection)
				variant->universal_variant.teams = TRUE;
			else if (options->mode == _game_mode_gun_game || options->mode == _game_mode_royale)
				variant->universal_variant.teams = FALSE;
		}
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}

	case HOST_SETUP_ROW_SETTING:
	{
		struct pc_menu_setting setting;
		char const *shown = NULL;
		short idx = 0, next;

		if (!host_setup_setting_info(row->spinner, &setting, &shown, &idx) || setting.value_count <= 0)
			return FALSE;
		next = (short)((idx + delta + setting.value_count) % setting.value_count);
		if (next != idx && !setting_write(setting.setting, setting.values[next]))
			platform_log("menus: could not set %s", setting.setting);
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}

	case HOST_SETUP_ROW_VEHICLE_PRESET:
	{
		struct game_variant *variant = edit_variant();
		struct game_variant_options *options = edit_options();
		short side = row->arg0, cur, next;

		if (!variant || !options)
			return FALSE;
		cur = options->vehicle_set[side] == VARIANT_VEHICLE_SET_CUSTOM ? VEHICLE_PRESET_CUSTOM :
			options->vehicle_set[side] == VARIANT_VEHICLE_SET_PC ? VEHICLE_PRESET_PC :
			(short)MIN(options->vehicle_set[side], VEHICLE_PRESET_PC - 1);
		next = (short)((cur + delta + (VEHICLE_PRESET_CUSTOM + 1)) % (VEHICLE_PRESET_CUSTOM + 1));
		options->vehicle_set[side] = next >= VEHICLE_PRESET_CUSTOM ? VARIANT_VEHICLE_SET_CUSTOM :
			next == VEHICLE_PRESET_PC ? VARIANT_VEHICLE_SET_PC : (byte)next;
		variant->universal_variant.vehicle_set = options->vehicle_set[0] <= 4 ? options->vehicle_set[0] : 0;
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}

	case HOST_SETUP_ROW_VEHICLE_COUNT:
	{
		struct game_variant *variant = edit_variant();
		struct game_variant_options *options = edit_options();
		short side = row->arg0, v = row->arg1, count = MAXIMUM_VARIANT_VEHICLE_COUNT + 1, next;

		if (!variant || !options)
			return FALSE;
		next = (short)((options->vehicle_counts[side][v] + delta + count) % count);
		options->vehicle_counts[side][v] = (byte)next;
		options->vehicle_set[side] = VARIANT_VEHICLE_SET_CUSTOM;
		variant->universal_variant.vehicle_set = options->vehicle_set[0] <= 4 ? options->vehicle_set[0] : 0;
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}
	}
	return FALSE;
}

static boolean host_setup_switch_tab(short tab)
{
	if (!host_setup_tab_available(tab))
		return FALSE;
	if (text_field_editing(NULL))
	{
		text_field_end(TRUE);
		host_setup.editing_kind = NONE;
	}
	if (host_setup.tab != tab)
	{
		host_setup.tab = tab;
		host_setup_rows_build();
		host_setup.refocus = TRUE;
		host_setup.refocus_target = host_setup_first_selectable();
	}
	return TRUE;
}

int pc_menu_host_setup_action(struct widget_instance *widget, struct event_record *event, char const *name, short row,
	int *deleted)
{
	boolean widget_deleted = FALSE;

	*deleted = FALSE;
	if (!strncmp(name, "host_setup tab ", 15))
	{
		char const *id = name + 15;
		short i;

		for (i = 0; i < NUMBER_OF_HOST_SETUP_TABS; i++)
		{
			if (!strcmp(id, host_setup_tab_ids[i]))
				return host_setup_switch_tab(i);
		}
		return FALSE;
	}
	if (!strcmp(name, "host_setup back"))
	{
		if (text_field_editing(NULL))
		{
			text_field_end(FALSE);
			host_setup.editing_kind = NONE;
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		gametype_setup_end();
		if (host_setup.has_snapshot)
		{
			host_setup.has_snapshot = FALSE;
			multiplayer.mode = host_setup.snap_mode;
			multiplayer.last_host_mode = host_setup.snap_mode;
			*server_settings_maximum_players_index() = host_setup.snap_max_players_index;
			server_settings_private_set(host_setup.snap_private);
			csmemcpy(multiplayer.game_name, host_setup.snap_game_name, sizeof(multiplayer.game_name));
			csmemcpy(multiplayer.game_password, host_setup.snap_game_password, sizeof(multiplayer.game_password));
			network_game_accept_remote_connections(multiplayer.mode != _multiplayer_mode_host_local);
			p2p_set_hosting_allowed(multiplayer.mode == _multiplayer_mode_host_internet);
			p2p_set_hosting_public(multiplayer.mode == _multiplayer_mode_host_internet && !server_settings_private());
		}
		if (host_setup.from_lobby)
		{
			host_setup.from_lobby = FALSE;
			ui_play_audio_feedback_sound(SOUND_BACK);
			ui_widget_port_switch(widget, LOBBY_NAME, &widget_deleted);
		}
		else
			menu_tags_back(widget, event, &widget_deleted);
		*deleted = widget_deleted;
		return TRUE;
	}
	if (!strcmp(name, "host_setup start"))
	{
		if (text_field_editing(NULL))
		{
			text_field_end(TRUE);
			host_setup.editing_kind = NONE;
		}
		if (!server_start())
			return FALSE;
		host_setup.has_snapshot = FALSE;
		if (host_setup.from_lobby)
		{
			host_setup.from_lobby = FALSE;
			ui_play_audio_feedback_sound(SOUND_FORWARD);
			ui_widget_port_switch(widget, LOBBY_NAME, &widget_deleted);
		}
		else
			menu_tags_open(widget, event, HOST_SETUP_LOBBY_SCREEN, &widget_deleted);
		*deleted = widget_deleted;
		return TRUE;
	}
	if (!strcmp(name, "host_setup row"))
	{
		boolean result = host_setup_step_row(widget, event, host_setup_action_index(row), 1, TRUE, &widget_deleted);

		*deleted = widget_deleted;
		return result;
	}
	if (!strcmp(name, "host_setup left"))
	{
		boolean result = host_setup_step_row(widget, event, host_setup_action_index(row), -1, FALSE, &widget_deleted);

		*deleted = widget_deleted;
		return result;
	}
	if (!strcmp(name, "host_setup right"))
	{
		boolean result = host_setup_step_row(widget, event, host_setup_action_index(row), 1, FALSE, &widget_deleted);

		*deleted = widget_deleted;
		return result;
	}
	return FALSE;
}
