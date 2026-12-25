/*
NETWORK_TIME_OF_DAY.C

Host-controlled & local Path-Traced Time of Day (network.time_of_day and
display.time_of_day): moves the sun direction, atmospheric golden-hour warmth,
twilight attenuation, and physical sky atmosphere together in lockstep.

In multiplayer and online co-op, the host's network.time_of_day is replicated
reliably to every client (_distributed_message_time_of_day; older and OpenCE
clients safely ignore unknown message types). In Pro 2v2 matches it locks to
"default" for competitive parity. When the host selects "players", each player
uses their own display.time_of_day setting.

In "cycle" mode, the sun sweeps smoothly across the sky using game_time_get()
so every peer stays frame-locked without per-tick network traffic.
*/

#include "cseries.h"
#include "game/game.h"
#include "interface/ui_widget.h"
#include "main/main.h"
#include "networking/network_game_globals.h"
#include "network_distributed.h"
#include "network_standard.h"
#include "network_time_of_day.h"
#include "lt_lights.h"
#include "photo_mode.h"

#include <math.h>
#include <string.h>

char const *config_string(char const *name);
int config_write(char const *name, char const *value);
unsigned long config_changes(void);
void platform_log(char const *format, ...);

#define TOD_PI 3.14159265358979323846f
#define TOD_DEG_TO_RAD (TOD_PI / 180.0f)
#define TOD_CYCLE_SECONDS 360.0f

static char const *const tod_names[NUMBER_OF_TIME_OF_DAY_MODES] =
{
	"default",
	"dawn",
	"morning",
	"noon",
	"golden_hour",
	"sunset",
	"twilight",
	"cycle",
	"players"
};

static char const *const tod_labels[NUMBER_OF_TIME_OF_DAY_MODES] =
{
	"MAP DEFAULT",
	"DAWN",
	"MORNING",
	"HIGH NOON",
	"GOLDEN HOUR",
	"SUNSET",
	"TWILIGHT",
	"DAY CYCLE",
	"PLAYERS' OWN"
};

static short client_mode = _time_of_day_default;
static short sent_mode = NONE;
static unsigned int client_mode_gen = 0u;

struct time_of_day_message
{
	struct distributed_message_header header;
	word mode;
	word reserved;
};

static float tod_wrap_angle(float angle)
{
	while (angle > TOD_PI)
		angle -= 2.0f * TOD_PI;
	while (angle < -TOD_PI)
		angle += 2.0f * TOD_PI;
	return angle;
}

static short tod_parse_name(char const *name, short max_count)
{
	short index;

	if (!name)
		return _time_of_day_default;
	for (index = 0; index < max_count && index < NUMBER_OF_TIME_OF_DAY_MODES; index++)
	{
		if (!strcmp(name, tod_names[index]))
			return index;
	}
	return _time_of_day_default;
}

static short host_mode_config(void)
{
	static unsigned long read_at = (unsigned long)-1;
	static short cached = _time_of_day_default;

	if (read_at != config_changes())
	{
		read_at = config_changes();
		cached = tod_parse_name(config_string("network.time_of_day"), NUMBER_OF_TIME_OF_DAY_MODES);
	}
	return cached;
}

static short local_mode_config(void)
{
	static unsigned long read_at = (unsigned long)-1;
	static short cached = _time_of_day_default;

	if (read_at != config_changes())
	{
		read_at = config_changes();
		/* Local display.time_of_day never uses the host-only "players" slot. */
		cached = tod_parse_name(config_string("display.time_of_day"), _time_of_day_players);
	}
	return cached;
}

static short network_time_of_day_hosted(void)
{
	return network_standard_pro_hosting() ? _time_of_day_default : host_mode_config();
}

void network_time_of_day_reset(void)
{
	client_mode = _time_of_day_default;
	sent_mode = NONE;
	client_mode_gen++;
}

short network_time_of_day_hosted_choice(void)
{
	return network_time_of_day_hosted();
}

short network_time_of_day_active_mode(void)
{
	short mode = _time_of_day_players;

	if (game_connection() == _game_connection_network_server)
		mode = network_time_of_day_hosted();
	else if (game_connection() == _game_connection_network_client)
		mode = client_mode;
	if (mode == _time_of_day_players)
		mode = local_mode_config();
	if (mode < _time_of_day_default || mode >= _time_of_day_players)
		mode = _time_of_day_default;
	return mode;
}

char const *network_time_of_day_name(short mode)
{
	if (mode < 0 || mode >= NUMBER_OF_TIME_OF_DAY_MODES)
		mode = _time_of_day_default;
	return tod_names[mode];
}

char const *network_time_of_day_label(short mode)
{
	if (mode < 0 || mode >= NUMBER_OF_TIME_OF_DAY_MODES)
		mode = _time_of_day_default;
	return tod_labels[mode];
}

int network_time_of_day_step_host(short step)
{
	short current = host_mode_config();
	short delta = step < 0 ? -1 : 1;
	short next = (short)((current + delta + NUMBER_OF_TIME_OF_DAY_MODES) % NUMBER_OF_TIME_OF_DAY_MODES);

	if (network_standard_pro_hosting())
		return 0;
	if (!config_write("network.time_of_day", tod_names[next]))
	{
		platform_log("menus: could not write network.time_of_day to config.toml");
		return 0;
	}
	return 1;
}

static void tod_message_make(struct time_of_day_message *message, short mode)
{
	memset(message, 0, sizeof(*message));
	message->mode = (word)mode;
}

void network_time_of_day_send(long machine_index)
{
	struct time_of_day_message message;

	if (game_connection() != _game_connection_network_server)
		return;
	tod_message_make(&message, network_time_of_day_hosted());
	distributed_send_to_machine_reliably(machine_index, &message, _distributed_message_time_of_day, 1,
		sizeof(message));
}

void network_time_of_day_update(void)
{
	struct time_of_day_message message;
	short mode;

	if (!game_in_progress() || main_menu_is_active() || game_connection() != _game_connection_network_server)
		return;
	mode = network_time_of_day_hosted();
	if (sent_mode == mode)
		return;
	sent_mode = mode;
	tod_message_make(&message, mode);
	distributed_send(&message, _distributed_message_time_of_day, 1, sizeof(message),
		_distributed_to_clients_reliably);
}

boolean network_time_of_day_handles_message(word const *message, word size)
{
	struct distributed_message_header header;

	if (!message || size < sizeof(header))
		return FALSE;
	memcpy(&header, message, sizeof(header));
	return header.type == _distributed_message_time_of_day;
}

void network_time_of_day_handle_message(long machine_index, word const *data, word size)
{
	struct time_of_day_message message;

	if (machine_index != NONE || game_connection() != _game_connection_network_client ||
		network_connection_last_read_was_unreliable() || !data || size != sizeof(message))
		return;
	memcpy(&message, data, sizeof(message));
	if (GET_MESSAGE_TYPE(message.header.header) != 2 || message.header.type != _distributed_message_time_of_day ||
		message.header.count != 1 || message.mode >= NUMBER_OF_TIME_OF_DAY_MODES || message.reserved != 0)
	{
		return;
	}
	if (client_mode != (short)message.mode)
	{
		client_mode = (short)message.mode;
		client_mode_gen++;
	}
}

static void tod_apply_preset(short mode, float *io_yaw, float *io_pitch)
{
	switch (mode)
	{
	case _time_of_day_dawn:
		*io_yaw = tod_wrap_angle(*io_yaw - 55.0f * TOD_DEG_TO_RAD);
		*io_pitch = 8.5f * TOD_DEG_TO_RAD;
		break;
	case _time_of_day_morning:
		*io_yaw = tod_wrap_angle(*io_yaw - 35.0f * TOD_DEG_TO_RAD);
		*io_pitch = 28.0f * TOD_DEG_TO_RAD;
		break;
	case _time_of_day_noon:
		*io_pitch = 74.0f * TOD_DEG_TO_RAD;
		break;
	case _time_of_day_golden_hour:
		*io_yaw = tod_wrap_angle(*io_yaw + 55.0f * TOD_DEG_TO_RAD);
		*io_pitch = 11.0f * TOD_DEG_TO_RAD;
		break;
	case _time_of_day_sunset:
		*io_yaw = tod_wrap_angle(*io_yaw + 85.0f * TOD_DEG_TO_RAD);
		*io_pitch = 2.5f * TOD_DEG_TO_RAD;
		break;
	case _time_of_day_twilight:
		*io_yaw = tod_wrap_angle(*io_yaw + 105.0f * TOD_DEG_TO_RAD);
		*io_pitch = -1.8f * TOD_DEG_TO_RAD;
		break;
	case _time_of_day_cycle:
	{
		long ticks = game_time_initialized() ? game_time_get() : 0L;
		float seconds = (float)ticks / 30.0f;
		float cycles = seconds / TOD_CYCLE_SECONDS;
		float u = cycles - floorf(cycles);
		float theta = u * 2.0f * TOD_PI;
		float s = sinf(theta);

		if (s >= 0.0f)
		{
			/* Daylight sweep (dawn -> high noon -> sunset): full 170-deg sky arc. */
			float day_t = u * 2.0f;

			*io_yaw = tod_wrap_angle(*io_yaw + (-85.0f + 170.0f * day_t) * TOD_DEG_TO_RAD);
			*io_pitch = (2.0f + 72.0f * powf(s, 0.85f)) * TOD_DEG_TO_RAD;
		}
		else
		{
			/* Brief atmospheric twilight glide returning smoothly to the eastern horizon. */
			float night_t = (u - 0.5f) * 2.0f;

			*io_yaw = tod_wrap_angle(*io_yaw + (85.0f - 170.0f * night_t) * TOD_DEG_TO_RAD);
			*io_pitch = (2.0f + 4.0f * s) * TOD_DEG_TO_RAD;
		}
		break;
	}
	default:
		break;
	}
}

int time_of_day_sun_angles(float *io_yaw, float *io_pitch)
{
	short mode;
	int overridden = 0;

	if (!io_yaw || !io_pitch || !lt_lights_pass_on())
		return 0;
	mode = network_time_of_day_active_mode();
	if (mode != _time_of_day_default)
	{
		tod_apply_preset(mode, io_yaw, io_pitch);
		overridden = 1;
	}
	if (photo_mode_sun_override_angles(io_yaw, io_pitch))
		overridden = 1;
	return overridden;
}

void time_of_day_sun_tint(float pitch_rad, float out_rgb_scale[3], float *out_power_scale)
{
	photo_mode_sun_override_tint(pitch_rad, out_rgb_scale, out_power_scale);
}

unsigned int time_of_day_sky_gen(void)
{
	short mode = network_time_of_day_active_mode();
	unsigned int photo_gen = photo_mode_sun_override_gen();
	unsigned int cycle_step = 0u;

	if (mode == _time_of_day_cycle && game_time_initialized())
		cycle_step = (unsigned int)(game_time_get() / 15L);
	return ((unsigned int)(mode & 0xFu) << 28) ^
		((client_mode_gen & 0xFFu) << 20) ^
		((cycle_step & 0x3FFu) << 10) ^
		(photo_gen & 0x3FFu);
}
