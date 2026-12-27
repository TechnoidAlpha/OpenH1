/* royale_audio.h: Royale's sound: the Pelican pilot's radio, campaign music at the big moments and the announcer (port/linux/game/royale_audio.c)

Core (royale.c) calls these once each; this module owns everything inside
them. Presentation only: read synced Royale state, never change it, so every
screen shows the same thing. */
#ifndef HALO_ROYALE_AUDIO_H
#define HALO_ROYALE_AUDIO_H

#include "cseries.h"
#include "math/real_math.h"

struct royale_map_config;

void royale_audio_start(struct royale_map_config const *config);
void royale_audio_reset(void);
void royale_audio_tick(void);
/* (glassed_screen.c's, Glassed's beacon calls) a pulse of a call held at a
beacon: its tone, one long sound, is started there if none is going, and
kept while the pulses come; nothing when the map has no such sound */
void royale_audio_beacon_tone(short beacon, real_point3d const *position);

#endif
