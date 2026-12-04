"""The real mixer of dsound_sdl.c on known signals (mixer.c): its resampler against the same low pass worked out in
double precision, sines through it as the ear hears them, voices out of earshot, mono voices, the linear
resampler, the Xbox ADPCM decoder against reference vectors, the Doppler shift, the limiter, audio.channels' choice
and 5.1, the LFE's low pass, and 3D audio: audio.spatial's choice, the HRTF's cues against the pan's, its
distance, occlusion, reverb and Doppler, the crossfade when the choice changes, stereo voices placed in the world heard
as mono 3D voices or spread (audio.stereo_spread), and 2D voices left as they are; the master
volume on every kind of voice; and the
hand-off of the game's side of the voices to the mixer, which never waits for a game thread.

    python tools/harness/tests/test_mixer.py metrics   the figures
    python tools/harness/tests/test_mixer.py bench [voices] [out of earshot] [indoor|outdoor] [hrtf] [spread|mixed]
        a game's worth of voices, timed (through the HRTF: hrtf; the 3D voices placed stereo ones, spread or mixed)
    python tools/harness/tests/test_mixer.py circle out.wav hrtf|pan   a sound going round the listener, to listen to
    python tools/harness/tests/test_mixer.py render > out.raw   noise through the mixer, to compare with another's
(MIXER_SOURCE=path: of another dsound_sdl.c; MIXER_SCALAR=1: its resampler adding tap by tap)
"""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402
from harness import skip_without_32_bit_abi  # noqa: E402

SOURCE = "port/linux/src/dsound_sdl.c"
CASES = ["reference", "impulse", "sines", "aliases", "silent-voice", "mono", "linear", "cut", "cuts", "adpcm", "doppler", "doppler-step",
         "parameter-ramp", "block-size", "hrtf-simd",
         "limiter", "record", "night", "obstruction", "room-send", "room-send-images", "quiet-levels", "quiet-levels-3d", "resampler-xbox", "resampler-xbox-images", "channels", "surround", "speaker-pan", "surround-71", "crossover", "subwoofer", "lfe-limit", "lfe", "spatial-choice", "hrtf-cues", "hrtf-paths", "hrtf-switch", "transaural", "stereo-in-world",
         "stereo-spread",
         "dry-2d",
         "master-volume", "buffers", "sound-off", "background",
         "hand-off-never-waits", "hand-off-settings"]

# a fault in the mixer, and the case that must catch it
NEGATIVE_CONTROLS = {
    "taps-off-by-one": (("(stream->center + 1 - RESAMPLER_ZERO_CROSSINGS) % RESAMPLER_HISTORY",
                         "(stream->center + 2 - RESAMPLER_ZERO_CROSSINGS) % RESAMPLER_HISTORY"), "reference"),
    "phase-not-blended": (("for (phase = 0; phase <= RESAMPLER_TABLE_STEPS; phase++)",
                           "for (phase = 0; phase <= RESAMPLER_TABLE_STEPS; phase += 2)"), "impulse"),
    "no-stretch": (("#define RESAMPLER_MAXIMUM_STRETCH 4", "#define RESAMPLER_MAXIMUM_STRETCH 1"), "aliases"),
    # narrowed only up to 2 times, as it was: a voice at 3 or 4 times the output rate aliases
    "stretch-2": (("#define RESAMPLER_MAXIMUM_STRETCH 4", "#define RESAMPLER_MAXIMUM_STRETCH 2"), "aliases"),
    "linear-nearest": (("left_frames[0] + (left_frames[1] - left_frames[0]) * fraction", "left_frames[0]"), "linear"),
    # a voice cut off: stopped dead (as it was), not faded, not cut at the hand-off, or a cut playing over the
    # earlier one read past what is left of it
    "cut-dead": (("mix_voice(stream, output, send, CUT_FADE_FRAMES);", "return;"), "cut"),
    "cut-not-faded": (("float fade = 0.5f + 0.5f * (float)cos(3.14159265358979 * (double)(frame + 1) / CUT_FADE_FRAMES);",
                       "float fade = 1.0f;"), "cut"),
    "cut-not-at-hand-off": (("\t\tvoice_cut(stream);\n\t\tstream->mixing_count = 0;",
                             "\t\tstream->mixing_count = 0;"), "cut"),
    "cut-past-the-earlier": (("(frame < left ? stream->cut_send[stream->cut_played + frame] : 0.0f)",
                              "(frame < left ? 1.0f : 0.0f) * stream->cut_send[(stream->cut_played + frame) % CUT_FADE_FRAMES]"),
                             "cuts"),
    # Xbox ADPCM: the high nibble first, the header's sample left out (all 64 nibbles decoded), the step index held a
    # step short, the channels' words not interleaved
    "adpcm-high-nibble-first": (("ima_expand(nibbles[byte] & 0xf, &predictor, &index)",
                                 "ima_expand(nibbles[byte] >> 4, &predictor, &index)"), "adpcm"),
    "adpcm-no-header-sample": (("unsigned long sample = group * 8 + byte * 2 + 1;",
                                "unsigned long sample = group * 8 + byte * 2;"), "adpcm"),
    "adpcm-index-87": (("if (*index > 88) *index = 88;", "if (*index > 87) *index = 87;"), "adpcm"),
    "adpcm-not-interleaved": (("(group * channels + channel) * 4", "(channel * 8 + group) * 4"), "adpcm"),
    # the Doppler shift: left out, or the source's part with the wrong sign
    "doppler-off": (("doppler_heard(stream);\n\t/* (the step", "1.0;\n\t/* (the step"), "doppler"),
    # the Doppler shift glided towards the velocities' over 80 ms (a 512-frame mix's share), as it was
    "doppler-glide": (("stream->current_doppler = doppler_ratio(stream);",
                       "stream->current_doppler += (doppler_ratio(stream) - stream->current_doppler) *\n"
                       "\t\t(stream->gains_valid ? 0.125f : 1.0f);"), "doppler-step"),
    "doppler-source-sign": (("(listener_speed - source_speed) / DOPPLER_SPEED_OF_SOUND",
                             "(listener_speed + source_speed) / DOPPLER_SPEED_OF_SOUND"), "doppler"),
    # the Doppler shift as (c + v_listener) / (c + v_source), as it was: 1.216 and 0.849 where an Xbox gave 1.178
    # and 0.822
    "doppler-physical": (("ratio = 1.0f + (listener_speed - source_speed) / DOPPLER_SPEED_OF_SOUND;",
                          "ratio = (DOPPLER_SPEED_OF_SOUND + listener_speed) / (DOPPLER_SPEED_OF_SOUND + "
                          "source_speed);"), "doppler"),
    # night: the loud not compressed (its cut's ratio 1), the effects not ducked under the dialogue
    "night-not-compressing": (("* (1.0f - 1.0f / NIGHT_CUT_RATIO)", "* 0.0f"), "night"),
    "night-not-ducking": (("wanted = rest - (heard - NIGHT_DUCK_DER);", "wanted = 0.0f;"), "night"),
    "night-chat-not-ducking": (("wanted = game - (talk - NIGHT_CHAT_DER);", "wanted = 0.0f;"), "night"),
    # the presentations but the Xbox's: no dialogue presence or duck outside night
    "propagation-dialogue-off": (("BOOL clear = night_enabled || master_trimmed;", "BOOL clear = night_enabled;"), "night"),
    # the limiter's ceiling under full scale, as it was
    "limiter-ceiling": (("#define LIMITER_CEILING 1.0f", "#define LIMITER_CEILING 0.891f"), "limiter"),
    # the mix at full level (twice the Xbox's), as it was; or held to full scale before it is halved
    "output-not-halved": (("#define OUTPUT_GAIN 0.5f", "#define OUTPUT_GAIN 1.0f"), "limiter"),
    "limited-before-halved": (("#define LIMITER_CEILING 1.0f", "#define LIMITER_CEILING 0.5f"), "limiter"),
    # debug.audio_record's float file after the limiter (as the 16-bit one was): nothing over full scale
    "recorded-after-limiter": (("\trecord(output, frames, FALSE);\n\tlimit(output, frames);",
                                "\tlimit(output, frames);\n\trecord(output, frames, FALSE);"), "record"),
    # obstruction: the reverb's send left bright (as it was), lowered by its LF ratio, or no muffling at all
    "obstruction-send-bright": (("source->Occlusion.lHFLevel +\n\t\t(source->Obstruction.lHFLevel -", "source->Occlusion.lHFLevel +\n\t\t0 * (source->Obstruction.lHFLevel -"),
                                "obstruction"),
    "obstruction-lowers-send": (("room = source->lRoom + (LONG)", "room = source->lRoom + (LONG)(source->Obstruction.lHFLevel * source->Obstruction.flLFRatio) + (LONG)"),
                                "obstruction"),
    "obstruction-not-muffling": (("direct_hf = source->lDirect + source->lDirectHF + source->Obstruction.lHFLevel",
                                  "direct_hf = source->lDirect + source->lDirectHF + 0 * source->Obstruction.lHFLevel"),
                                 "obstruction"),
    # the source's Room HF added to its Room, as I3DL2 reads it and as it was (the reverb of most 3D sounds 12 dB
    # darker at 5 kHz than the Xbox's)
    "room-hf-added": (("room_hf = source->lRoom + source->Occlusion.lHFLevel +",
                       "room_hf = source->lRoom + source->lRoomHF + source->Occlusion.lHFLevel +"), "room-send"),
    # the room send of a voice at the output's rate through the resampler's low pass, as it was: the reverb's
    # frames fold its missing 23 to 24 kHz onto the reverb's low end (the cave's 4 dB under the Xbox's below 500 Hz)
    "room-send-low-passed": (("float mono = send_frame(stream);",
                              "float mono = stream->channels == 1 ? sample_left : 0.5f * (sample_left + sample_right);"),
                             "room-send"),
    # the room send of a voice at another rate through the mixer's resampler, as it was (a 44.1 kHz click's reverb
    # 3.6 dB under the Xbox's below 1 kHz, 6 dB pitched up 1.5 times); through the Xbox's four frames each side, not
    # three; its phases not blended
    "room-send-images-mixer": (("float mono = send_frame(stream);",
                                "float mono = stream->channels == 1 ? sample_left : 0.5f * (sample_left + sample_right);"),
                               "room-send-images"),
    "room-send-images-wider": (("#define SEND_ZERO_CROSSINGS 3", "#define SEND_ZERO_CROSSINGS 4"), "room-send-images"),
    "room-send-images-not-blended": (("send_deltas[phase][tap] = send_phases[phase + 1][tap] - send_phases[phase][tap];",
                                      "send_deltas[phase][tap] = 0.0f;"), "room-send-images"),
    # the Xbox's quietest levels: none (every level as it is, as it was); audio.volume in them; the HRTF's or the
    # room send's left out
    "quiet-levels-exact": (("if (size >= VOICE_LEVEL_KNEE)", "if (size >= 0.0f)"), "quiet-levels"),
    "quiet-levels-volume-in": (("*left = voice_level(*left * stream->volume) * master_volume;",
                                "*left = voice_level(*left * stream->volume * master_volume);"), "quiet-levels"),
    "quiet-levels-hrtf": (("hrtf_out->gain *= scale;", "hrtf_out->gain *= stream->volume * master_volume;"),
                          "quiet-levels"),
    "quiet-levels-room": (("*room *= room_scale;", "*room *= stream->volume * master_volume;"), "quiet-levels"),
    # a 3D voice's: each gain's whole level's (as #785 had it: 10 m away silent from -34 dB, not -44), its volume and
    # rolloff's once over, not twice; its direct path's without its direct level, its room send's with it; its room
    # send capped at its rolloff (#790's), or its room level and rolloff once over
    # audio.resampler "xbox": the direct path through the send's six taps (#785's model), through three frames each
    # side, not four; the mixer's low pass by default, as it was
    "direct-six-taps": (("direct_phases[row], direct_deltas[row], blend);\n\t\t\tsample_right",
                         "send_phases[row], send_deltas[row], blend);\n\t\t\tsample_right"), "resampler-xbox"),
    "direct-three-each-side": (("else if (frame >= DIRECT_ZERO_CROSSINGS)", "else if (frame >= 3)"),
                               "resampler-xbox"),
    # the direct path's low pass smooth (a Hann windowed sinc over its four frames each side: none of the Xbox's
    # corners at the frames, its stop band's images and lobe), or its polynomials cut to cubics
    "direct-smooth": (("\t\t\t\tdirect_phases[phase][tap] = (float)weight;",
                       "\t\t\t\tdirect_phases[phase][tap] = (float)(sin(3.14159265358979 * distance) / "
                       "(3.14159265358979 * distance) * (0.5 + 0.5 * cos(3.14159265358979 * distance / 4.0)));"),
                      "resampler-xbox-images"),
    "direct-cubic": (("for (power = DIRECT_KERNEL_ORDER; power >= 0; power--)", "for (power = 3; power >= 0; power--)"),
                     "resampler-xbox-images"),
    "default-sinc": (("return setting && !strcmp(setting, \"linear\") ? RESAMPLER_LINEAR : RESAMPLER_XBOX;",
                      "return setting && !strcmp(setting, \"linear\") ? RESAMPLER_LINEAR : RESAMPLER_SINC;"),
                     "resampler-xbox"),
    "quiet-levels-3d-whole": (("\tif (level_3d < 0.0f)\n", "\tif (1)\n"), "quiet-levels-3d"),
    "quiet-levels-3d-once": (("#define VOICE_LEVEL_3D 2.0f", "#define VOICE_LEVEL_3D 1.0f"), "quiet-levels-3d"),
    "direct-floor-without-direct": (("level_direct = level_3d * gain_from_millibels(stream->direct);",
                                     "level_direct = level_3d;"), "quiet-levels-3d"),
    "room-floor-with-direct": (("*room *= room_scale;", "*room *= scale;"), "quiet-levels-3d"),
    "room-send-capped": (("*room = VOICE_LEVEL_3D * gain_from_millibels(level) * distance_gain;",
                          "*room = gain_from_millibels(level) < distance_gain ? gain_from_millibels(level) : "
                          "distance_gain;"), "quiet-levels-3d"),
    "room-send-once": (("*room = VOICE_LEVEL_3D * gain_from_millibels(level) * distance_gain;",
                        "*room = gain_from_millibels(level) * distance_gain;"), "quiet-levels-3d"),
    # audio.channels "auto" stereo whatever the device (as every build was before the host said its channels)
    "auto-always-stereo": (('!strcmp(setting, "auto") && device_channels >= 6', '!strcmp(setting, "auto") && 0'),
                           "channels"),
    "auto-on-four": (("device_channels >= 6", "device_channels >= 4"), "channels"),
    # 3D voices on 5.1: the split between the pairs another (linear in the angle), the HRTF's or the pan's back pair
    # silent, a sound behind not mirrored ahead (the HRTF's duller behind), a 2D voice to the center alone skipped
    "surround-split-linear": (("share = 0.5f + (1.0f - fabsf(elevation) / 90.0f) * (fabsf(azimuth) / 90.0f - 1.0f);",
                               "share = fabsf(azimuth) / 180.0f;"), "surround"),
    # (the SSE2 frames' back pair: the held parameters' four frames at a time, hrtf_run_held_sse's, which the
    # case's steady voice takes; the scalar loop's only with hrtf_simd 0)
    "surround-hrtf-front-only": (("pair1 = _mm_set1_ps(now->pair[1]);", "pair1 = _mm_set1_ps(0.0f);"),
                                 "surround"),
    "surround-pan-front-only": (("gains[0][4] = left * pair[1];", "gains[0][4] = 0.0f * pair[1];"), "surround"),
    "surround-not-mirrored": (("output_channels == 6 ? fabsf(ahead) : ahead, distance", "ahead, distance"), "surround"),
    "surround-center-skipped": (("!ramp_room && !surround_heard)", "!ramp_room && (!surround_heard || TRUE))"), "surround"),
    # audio.speaker_render "panned": the panner's power not made 1, "7.1" only 5.1, a 2D voice's 5.1 bins on 7.1's
    # first six channels, a voice nearer than its minimum distance as narrow as a far one
    "speaker-pan-unnormalised": (("gains[speaker] *= power;", "gains[speaker] *= 1.0f;"), "speaker-pan"),
    "speaker-seven-one-as-five-one": (("return panned ? 8 : 6;", "return 6;"), "speaker-pan"),
    "speaker-bed-as-five-one": (("speaker_bed_add(gains[0], bins[0]);",
                                 "memcpy(gains[0], bins[0], SPEAKER_BED_BINS * sizeof(float));"), "surround-71"),
    # audio.crossover_hz: the LFE's share at the mains' level (not 10 dB down), a Butterworth's one half alone
    "crossover-lfe-level": (("#define LFE_IN_BAND 0.31622776601683794", "#define LFE_IN_BAND 1.0"), "crossover"),
    "crossover-half": (("for (section = 0; section < 2; section++)\n\t\t\t\tx = crossover_biquad(",
                        "for (section = 0; section < 1; section++)\n\t\t\t\tx = crossover_biquad("), "crossover"),
    # the LFE's own limiter left out (coherent bass at +7 dBFS on 7.1's LFE); 2.1's bass never sent to the subwoofer
    "lfe-limit-off": (("\tlfe_limit(output, frames, output_channels, SPEAKER_LFE);\n", ""), "lfe-limit"),
    "subwoofer-no-split": (("\tif (crossover.hz)\n\t\tbass_redirect(wide, frames, 3, 2);\n", ""), "subwoofer"),
    "speaker-near-narrow": (("if (spread || stream->minimum_distance <= 0.0f", "if (1 || stream->minimum_distance <= 0.0f"),
                            "surround-71"),
    # the LFE on 5.1 full range, as it was (an Xbox's AC-3 carried only its bass)
    "lfe-full-range": (("\tlfe_lowpass(output, frames);\n", ""), "lfe"),
    # a change ramped over the whole mix, as it was (8 ms at 512 frames, where an Xbox took 1 to 2 ms)
    "parameter-ramp-whole-mix": (("#define PARAMETER_RAMP_FRAMES 64", "#define PARAMETER_RAMP_FRAMES 100000"),
                                 "parameter-ramp"),
    # a change ramped over a mix of fewer than PARAMETER_RAMP_FRAMES, as it was (shorter the fewer the frames); the
    # HRTF's over the whole mix (8 ms at 480 frames); the crossfade with the HRTF a mix's share a mix
    "ramp-in-one-mix": (("stream->ramp_frames = PARAMETER_RAMP_FRAMES;",
                         "stream->ramp_frames = frames < PARAMETER_RAMP_FRAMES ? frames : PARAMETER_RAMP_FRAMES;"),
                        "block-size"),
    "hrtf-ramp-whole-mix": (("hrtf_process(stream, hrtf_direct, heard, frame, ramp_frames,",
                             "hrtf_process(stream, hrtf_direct, heard, frame, frames,"), "block-size"),
    "hrtf-fade-per-mix": (("ramp_hrtf_mix = hrtf_mix_end > hrtf_mix ? 1.0f / HRTF_FADE_FRAMES :",
                           "ramp_hrtf_mix = hrtf_mix_end > hrtf_mix ? 512.0f / HRTF_FADE_FRAMES / (float)frames :"),
                          "block-size"),
    # the LFE's low pass at the Dolby Digital LFE's 120 Hz, 8th order, as it was
    "lfe-120-hz": (("#define LFE_CUTOFF 86.0\n#define LFE_SECTIONS 2\n", "#define LFE_CUTOFF 120.0\n#define LFE_SECTIONS 4\n"),
                   "lfe"),
    # audio.spatial "transaural": the canceller never run on the bus; no regularisation (DC, where the two speakers'
    # paths are alike, boosted without bound); no modelling delay (its causal half lost)
    "transaural-not-cancelled": (("\t\ttransaural_cancel(0, transaural_bus[0], output, frames);\n", ""),
                                 "transaural"),
    "transaural-unregularised": (("#define TRANSAURAL_BETA 1.0e-5", "#define TRANSAURAL_BETA 0.0"), "transaural"),
    "transaural-no-delay": (("#define TRANSAURAL_DELAY 32", "#define TRANSAURAL_DELAY 0"), "transaural"),
    # audio.spatial: "auto" panned on stereo; "speakers" through the HRTF; the VR mode by audio.spatial
    "spatial-auto-panned": (('return strcmp(setting, "speakers") != 0;',
                             'return !strcmp(setting, "headphones");'), "spatial-choice"),
    "spatial-speakers-hrtf": (('return strcmp(setting, "speakers") != 0;', 'return TRUE;'), "spatial-choice"),
    "spatial-vr-ignored": (("if (vr_running)\n\t\treturn vr_hrtf;", "if (vr_running && 0)\n\t\treturn vr_hrtf;"),
                           "spatial-choice"),
    # the HRTF: no time between the ears, no level between them, no elevation, nothing behind
    "hrtf-no-delay": (("parameters->delay[mirrored] = floorf(", "parameters->delay[mirrored] = 0.0f * floorf("),
                      "hrtf-cues"),
    "hrtf-no-shadow": (("const float *decibels = ear ^ mirrored ? direction.right : direction.left;",
                        "const float *decibels = direction.right;"), "hrtf-cues"),
    "hrtf-no-elevation": (("elevation = atan2f(up,", "elevation = 0.0f * atan2f(up,"), "hrtf-cues"),
    "hrtf-no-rear": (("azimuth = atan2f(fabsf(right), ahead)", "azimuth = atan2f(fabsf(right), fabsf(ahead))"),
                     "hrtf-cues"),
    # through the HRTF: the distance left out
    "hrtf-no-distance": (("hrtf_out->gain = 0.70710678f * attenuation *", "hrtf_out->gain = 0.70710678f *"),
                         "hrtf-paths"),
    # the choice switched at once, without the crossfade
    "hrtf-switch-at-once": (("hrtf_mix = hrtf_on ? stream->hrtf_mix : 0.0f;",
                             "hrtf_mix = hrtf_on && hrtf_enabled ? 1.0f : 0.0f;"), "hrtf-switch"),
    # a 2D mono voice through the HRTF
    "hrtf-2d": (("\t*hrtf_on = FALSE;\n\tif (voice_in_world(stream))",
                 "\t*hrtf_on = FALSE;\n\tif (stream->channels == 1 || voice_in_world(stream))"),
                "dry-2d"),
    # a stereo voice placed in the world panned alone, never through the HRTF (as it was: no front, back or
    # height); or its channels' mean not taken (the left alone)
    "stereo-pan-only": (("\t*hrtf_on = hrtf_enabled || stream->hrtf_mix > 0.0f;",
                         "\t*hrtf_on = stream->channels == 1 && (hrtf_enabled || stream->hrtf_mix > 0.0f);"),
                        "stereo-in-world"),
    # the stereo spread: no narrowing with distance (as wide 16 units off as at one); its channels on the wrong
    # sides; spread on a stereo voice not placed (the game's own stereo sounds)
    "spread-not-narrowing": (("angle = atanf(stereo_spread * stream->minimum_distance / (2.0f * distance));",
                              "angle = atanf(stereo_spread * stream->minimum_distance / 2.0f);"), "stereo-spread"),
    "spread-sides-swapped": (("stereo_spread_place(-1.0f, angle", "stereo_spread_place(1.0f, angle"),
                             "stereo-spread"),
    "spread-not-placed": (("\tspread = second.on;", "\tspread = second.on || stream->channels == 2;"),
                          "stereo-spread"),
    # the HRTF's gain without the master volume and the voice's own (every 3D sound at full volume on headphones)
    "hrtf-no-volume": (("\t\tif (*hrtf_on)\n\t\t\thrtf_out->gain *= scale;\n", ""), "master-volume"),
    # the hand-off: the device's mix waiting for the game's thread to take its side over, or to say what it
    # finished; a setting left on the game's side
    "hand-off-waits": (("else if (pthread_mutex_trylock(&voices_lock))\n\t{\n\t\thand_offs_skipped++;",
                        "else if (pthread_mutex_lock(&voices_lock))\n\t{\n\t\thand_offs_skipped++;"),
                       "hand-off-never-waits"),
    "publish-waits": (("else if (pthread_mutex_trylock(&voices_lock))\n\t\treturn;",
                       "else if (pthread_mutex_lock(&voices_lock))\n\t\treturn;"), "hand-off-never-waits"),
    # Settings > Audio's SOUND: off cut at once (a click), off not held, on never back; a device opened again at
    # every frame, or not for a game started with the sound off (#510)
    "sound-cut": (("\tif (gain == target && (target == 0.0f || target == 1.0f))\n\t{",
                   "\tgain = target;\n\tif (gain == target && (target == 0.0f || target == 1.0f))\n\t{"), "sound-off"),
    "sound-off-not-held": (("\t\tif (target == 0.0f)\n\t\t\tmemset(output, 0, frames * channels * sizeof(float));\n", ""),
                           "sound-off"),
    "sound-never-back": (("\t\tif (gain < target)", "\t\tif (FALSE)"), "sound-off"),
    "device-every-frame": (("&& !open && read_at != changes;", "&& !open;"), "sound-off"),
    "device-never": (("return started && !paced_mix && on && !open && read_at != changes;", "return FALSE;"),
                     "sound-off"),
    # audio.background_volume: the focus not heard (the gain 1 in the background, as before #1212), or the gain
    # jumped to it, not faded
    "background-ignored": (("\tif (!background)\n\t\treturn 1.0f;", "\treturn 1.0f;"), "background"),
    "background-not-faded": (("\t\tif (gain < target)\n\t\t\tgain = gain + 1.0f / SOUND_FADE_FRAMES",
                              "\t\tgain = target;\n\t\tif (gain < target)\n\t\t\tgain = gain + 1.0f / SOUND_FADE_FRAMES"),
                             "background"),
    "setting-not-taken": (("\tstream->room_hf = settings->room_hf;\n", ""), "hand-off-settings"),
}


def generated(source=None, fault=None, scalar=False):
    """the mixer: dsound_sdl.c from its constants to the end of the mixing (before the output), its resampler adding
    tap by tap if scalar"""
    text = source if source is not None else read(SOURCE)
    code = text[text.index("#define OUTPUT_RATE"):text.index("/* ---------- output")]
    code += "\n" + function(text, "sound_device_wanted") + "\n"
    # (a voice's I3DL2 source, as the game sets it, for mixer.c's obstruction)
    setter = text[text.index("#define STREAM_SETTER(body)"):]
    code += "\n#ifdef UNDER_TEST_I3DL2_SOURCE\n" + function(text, "stream_from_interface") + "\n" + \
        setter[:setter.index("\n\n")] + "\n\n" + function(text, "IDirectSoundStream_SetI3DL2Source") + "\n#endif\n"
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", ("#define RESAMPLER_SCALAR\n" if scalar else "") + code),)


def rendered(scalar):
    """mixer.c's render: voices at each rate, then a scene's whole mix, as floats"""
    import array
    import subprocess

    result = subprocess.run([str(build("mixer", generated(scalar=scalar))), "render"], capture_output=True,
                            timeout=120, check=True)
    return array.array("f", result.stdout)


# what only the game's 32-bit ABI shows (harness.NATIVE_64_BIT)
ABI_DEPENDENT = {
    "hand-off-settings": "the voice settings handed off are the game's structure, sized with its 32-bit longs",
}


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    skip_without_32_bit_abi(ABI_DEPENDENT, case)
    status, output = run(build("mixer", generated()), case)
    assert status == 0, output


def test_vectors_add_as_taps_do():
    """the resampler four taps at a time is the resampler tap by tap but for the order of its additions: the same
    sound to float's rounding, through the whole mix (reverb and limiter)"""
    vector, scalar = rendered(False), rendered(True)
    assert len(vector) == len(scalar) > 0
    worst = max(abs(a - b) for a, b in zip(vector, scalar))
    assert 0 < worst < 1e-5, f"the vector resampler differs by {worst} (none: no vectors)"


def _render(fault):
    import array
    import subprocess

    result = subprocess.run([str(build("mixer", generated(fault=fault))), "render"], capture_output=True, timeout=120,
                            check=True)
    return array.array("f", result.stdout)


# the night stage of audio.listening_mode left out, and night forced on (the control: the comparison sees it)
NIGHT_LEFT_OUT = ("\tnight_mix(output, night_dialogue_out, night_chat_out, frames);\n", "")
NIGHT_FORCED_ON = ("static BOOL night_enabled = FALSE;", "static BOOL night_enabled = TRUE;")


def test_listening_mode_default_is_the_mix_as_it_was():
    """audio.listening_mode "default": the voices and a scene's whole mix (reverb and limiter) the same to the bit as
    the mixer without the night compressor; forced to night, they are not"""
    without = _render(NIGHT_LEFT_OUT)
    assert len(without) > 0
    assert _render(None).tobytes() == without.tobytes(), "the default mix is not the mix without the compressor"
    assert _render(NIGHT_FORCED_ON).tobytes() != without.tobytes(), "night forced on changes nothing: the test is blind"


# the improved master stage (audio.propagation other than "xbox", or night) forced on: the control
MASTER_FORCED_ON = ("static BOOL master_improved = FALSE;", "static BOOL master_improved = TRUE;")


# mixer.c's "render" (the voices at each rate, then a scene's whole mix) as the mixer before the improved master
# stage made it (master 3eef65ef8's dsound_sdl.c through its own mixer.c, given the same "render [channels] [hrtf]"),
# a SHA-256 of its floats in the game's 32-bit x86 ABI: stereo and 5.1, the 3D voices panned and through the HRTF
XBOX_MIX_BEFORE = {
    "stereo": "24d5fe4a7ce500b133128f2aedf6f796e12796f3b5fc0d1fbbd554c605deee38",
    "stereo-hrtf": "b449a89b983b27b5e5d8f064b8a0a6c9388e00518eb78723b5e2a6406f191d2e",
    "5.1": "9e98a009b89e3b04e527c8b5c62f369d3cc036455c5b15edc905c40d63337b36",
    "5.1-hrtf": "c3a6d059216e38b1cc4f4fc156e2b73675c321ca10556cd99dcec5e9cde07986",
}
XBOX_MIX_ARGUMENTS = {"stereo": [], "stereo-hrtf": ["2", "hrtf"], "5.1": ["6"], "5.1-hrtf": ["6", "hrtf"]}


def _render_digest(layout, fault=None):
    import hashlib
    import subprocess

    result = subprocess.run([str(build("mixer", generated(fault=fault))), "render", *XBOX_MIX_ARGUMENTS[layout]],
                            capture_output=True, timeout=120, check=True)
    assert result.stdout, "render wrote nothing"
    return hashlib.sha256(result.stdout).hexdigest()


@pytest.mark.parametrize("layout", sorted(XBOX_MIX_BEFORE))
def test_xbox_presentation_is_the_mix_as_it_was(layout):
    """audio.propagation "xbox" without night: the voices and a scene's whole mix the same to the bit as the mixer
    before the improved master stage (XBOX_MIX_BEFORE); forced on, the mix differs (the control: the digest sees
    it). The digests are the 32-bit x86 ABI's (another ABI's floats round otherwise)"""
    import harness

    if harness.NATIVE_64_BIT:
        pytest.skip(harness.NEEDS_32_BIT_ABI + ": the earlier mix's digests are its")
    assert _render_digest(layout) == XBOX_MIX_BEFORE[layout], "the Xbox presentation's mix changed"
    assert _render_digest(layout, MASTER_FORCED_ON) != XBOX_MIX_BEFORE[layout], \
        "the improved master stage forced on changes nothing: the test is blind"


# the stereo spread left out (every placed stereo voice mixed to one, as before audio.stereo_spread)
SPREAD_LEFT_OUT = ("return stream->channels == 2 && stream->stereo_positioned && stereo_spread > 0.0f;",
                   "return FALSE;")


def _render_stereo(spread, left_out=False):
    """mixer.c's render-stereo at spread; left_out: of the mixer without the spread (compiled as the tests' own
    builds are, not as a negative control's: the same optimisation, so the same rounding)"""
    import array
    import subprocess

    text = read(SOURCE)
    if left_out:
        assert text.count(SPREAD_LEFT_OUT[0]) == 1, "the spread's choice is not found in dsound_sdl.c"
        text = text.replace(*SPREAD_LEFT_OUT)
    result = subprocess.run([str(build("mixer", generated(text))), "render-stereo", spread], capture_output=True,
                            timeout=120, check=True)
    return array.array("f", result.stdout)


def test_stereo_spread_zero_is_the_mono_mix():
    """audio.stereo_spread 0: placed stereo voices (panned, through the HRTF, on 5.1, moving, muffled, at the
    listener) the same to the bit as the mixer without the spread, which mixes them to one; at the default they are
    not (the control: the comparison sees it)"""
    without = _render_stereo("0.5", left_out=True)
    assert len(without) > 0
    assert _render_stereo("0").tobytes() == without.tobytes(), "a spread of 0 is not the mono mix"
    assert _render_stereo("0.5").tobytes() != without.tobytes(), "the default spread changes nothing: the test is blind"


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    skip_without_32_bit_abi(ABI_DEPENDENT, control, case)
    status, output = run(build("mixer", generated(fault=fault)), case)
    assert status == CHECK_FAILED, f"the mixer with a fault ({control}) passed '{case}': the test cannot see it"


if __name__ == "__main__":
    import os
    import subprocess

    # (MIXER_SOURCE: another dsound_sdl.c, to compare; MIXER_SCALAR=1: its resampler tap by tap)
    other = os.environ.get("MIXER_SOURCE")
    executable = build("mixer", generated(Path(other).read_text(encoding="latin-1") if other else None,
                                          scalar=bool(os.environ.get("MIXER_SCALAR"))))
    sys.exit(subprocess.run([str(executable), *(sys.argv[1:] or ["metrics"])]).returncode)
