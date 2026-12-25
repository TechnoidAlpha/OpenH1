#ifndef NETWORK_TIME_OF_DAY_H
#define NETWORK_TIME_OF_DAY_H

/* Path-Traced Time of Day (display.time_of_day / network.time_of_day):
host-synced sun elevation/azimuth presets and live day-cycle in multiplayer &
co-op, local setting offline/solo, and seamless base layer under Photo Mode's
live Arrow-key sun override. */
enum time_of_day_mode
{
	_time_of_day_default = 0,
	_time_of_day_dawn,
	_time_of_day_morning,
	_time_of_day_noon,
	_time_of_day_golden_hour,
	_time_of_day_sunset,
	_time_of_day_twilight,
	_time_of_day_cycle,
	_time_of_day_players, /* host-only: let each player use display.time_of_day */
	NUMBER_OF_TIME_OF_DAY_MODES
};

void network_time_of_day_reset(void);
void network_time_of_day_update(void);
void network_time_of_day_send(long machine_index);
boolean network_time_of_day_handles_message(word const *message, word size);
void network_time_of_day_handle_message(long machine_index, word const *message, word size);

/* Effective gameplay Time of Day mode (never _time_of_day_players). */
short network_time_of_day_active_mode(void);
/* Host's configured network.time_of_day choice (for Host Controls UI). */
short network_time_of_day_hosted_choice(void);
/* Steps network.time_of_day by step (+1/-1) and writes config.toml (1 on success). */
int network_time_of_day_step_host(short step);
/* Config word and uppercase display label for a mode. */
char const *network_time_of_day_name(short mode);
char const *network_time_of_day_label(short mode);

/* Unified Path-Traced sun override (gameplay/host Time of Day + Photo Mode).
Returns 1 when either gameplay Time of Day or Photo Mode overrides the map's
default sun angles, else 0. */
int time_of_day_sun_angles(float *io_yaw, float *io_pitch);
/* Atmospheric golden-hour tint (tool-space RGB multiplier) and twilight power
scale for an overridden sun pitch in radians. */
void time_of_day_sun_tint(float pitch_rad, float out_rgb_scale[3], float *out_power_scale);
/* Monotonic generation counter combining gameplay Time of Day, live cycle
steps, and Photo Mode sun changes so world_rt pushes updated sky atmosphere. */
unsigned int time_of_day_sky_gen(void);

#endif
