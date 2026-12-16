/*
DSOUND_ACOUSTIC.H

audio.propagation "enhanced" (port/linux/src/acoustic.h): what the game
gives a 3D voice of its path (source/sound/sound_dsound_xbox.c,
dsound_port_set_channel_acoustic) and the mixer takes
(port/linux/src/dsound_sdl.c). Needs DirectSound's types first.
*/

#ifndef DSOUND_ACOUSTIC_H
#define DSOUND_ACOUSTIC_H

/* audio.propagation "enhanced": a 3D voice's direct path as the acoustic
scene hears it (port/linux/src/acoustic.c), in place of the game's straight
line and its one obstruction ray: where it arrives from (a doorway, around a
corner) and its direct, high frequency and room levels, millibels as
SetI3DL2Source's. "xbox" (the default) never sets it: on stays FALSE and the
voice is mixed as it was, to the bit (test_mixer.py,
test_propagation_default_is_the_mix_as_it_was) */
#ifndef VOICE_ACOUSTIC_DEFINED
#define VOICE_ACOUSTIC_DEFINED
/* (S4: the early reflections a voice carries, at most) */
#define VOICE_ACOUSTIC_REFLECTIONS 6
struct voice_acoustic
{
	BOOL on;
	float position[3];
	LONG direct, direct_hf, room;
	/* S4: its first order reflections off the walls round the listener, each
	the unit direction it arrives from (the same space as position), seconds
	after the direct sound, its gain of the direct sound's amplitude (mid
	band) and its high band's share of that */
	LONG reflection_count;
	float reflection_arrival[VOICE_ACOUSTIC_REFLECTIONS][3];
	float reflection_delay[VOICE_ACOUSTIC_REFLECTIONS];
	float reflection_gain[VOICE_ACOUSTIC_REFLECTIONS];
	float reflection_high[VOICE_ACOUSTIC_REFLECTIONS];
	/* S5: its share of its own room's reverberation, heard through the
	doorway it arrives by (0: none, the source in the listener's room), and
	that room's decay (seconds, mid band) and its high band's share of that */
	float coupled_gain, coupled_decay, coupled_decay_hf;
	/* inhouse: its share of the listener's own room's diffuse tail, the
	room's absorption area (square metres; 0: none), decay (seconds, mid
	band) and its high band's share of that; the mixer sets its level from
	the voice's distance (acoustic_room_diffuse_ratio's) */
	float late_area, late_decay, late_decay_hf;
	/* (its headroom share, millibels: direct, reflections and tail alike) */
	float late_trim;
	/* (clarity F2) the power it radiates all round over what it sends
	ahead, dB, low and high band (acoustic_directivity_power; 0: all
	round alike): its share of the tail */
	float late_power, late_power_hf;
	/* inhouse: a mono voice heard as a body, not a point (a vehicle's
	engine): how wide it is, world units (0: a point); its sound spread
	either side of its place as a placed stereo voice's channels are, the
	second side decorrelated (dsound_sdl.c, the stereo spread) */
	float width;
	/* inhouse: the latest its reflections may come, seconds (a distant
	wall's echo; 0: 80 ms) */
	float echo_longest;
	/* inhouse (survey #2): the listener's room's mean free path, metres (its
	tail's delays sized to it; 0: the largest room's) */
	float late_path;
	/* inhouse (survey #8): where the listener's room's tail is heard more
	from (the same space as position), its length the share of the tail
	that comes that way (0: all round; acoustic_room_tail_direction) */
	float late_direction[3];
	/* inhouse (survey #12): the dip in its direct sound where its
	reflection off soft ground meets it out of step: the dip's middle (Hz)
	and depth (dB; 0: none), the ground's low and high bands in direct and
	direct_hf already (acoustic_ground) */
	float ground_frequency, ground_depth;
	/* inhouse (upgrade #5): bypass the redundant 2001 Xbox I3DL2 reverb send
	for this voice (its room tail is rendered by the 16-line FDN or open sky) */
	BOOL late_only;
};
#endif


/* the voice's path (NULL: the Xbox's again) */
HRESULT WINAPI dsound_sdl_stream_set_acoustic(LPDIRECTSOUNDSTREAM stream, const struct voice_acoustic *acoustic);

/* inhouse (upgrade #5): bypass the 2001 Xbox I3DL2 reverb send for this voice */
HRESULT WINAPI dsound_sdl_stream_set_late_only(LPDIRECTSOUNDSTREAM stream, BOOL late_only);

/* S5: the listener's room as the level's shape gives it (NULL: the game's
I3DL2 room as it is): its decay, seconds, mid and high band, and how much of
it is taken over the game's (0 to 1) */
void dsound_sdl_set_room_shape(const float *shape);

/* S6: a sound within a meter of the head on headphones through the HRTF
heard near (each ear's own direction, a near sphere's bands): on with
"enhanced" */
void dsound_sdl_set_near_field(int on);

/* inhouse (survey #15): height heard sharper through the mixer's HRTF, a
pinna notch moved with elevation above 4.5 kHz */
void dsound_sdl_set_elevation_cues(int on);

/* enhanced and inhouse (clarity F1): the HRTF equalised to its
diffuse field (dsound_sdl.c, hrtf_diffuse_make) */
void dsound_sdl_set_diffuse_eq(int on);

/* inhouse (survey #11): a far voice heard as late as its sound takes to
arrive past 30 m, at most 0.2 s, held silent when it starts */
void dsound_sdl_set_arrival_delay(int on);

/* inhouse (survey #21): rain on the listener, 0 none to 1 (its level times
audio.inhouse_rain_level); faded to over half a second */
void dsound_sdl_set_rain(float amount);

#endif
