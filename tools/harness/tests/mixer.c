/*
MIXER.C (test)

The real mixer of port/linux/src/dsound_sdl.c (its resampler, voices,
reverb and limiter; test_mixer.py takes them as under_test.inc) on known
signals:
	- the resampler against the same Kaiser-windowed sinc worked out in
	  double precision, tap by tap: noise, sines and an impulse at the
	  game's rates (22 and 44 kHz voices, others pitched up and down, a 48
	  kHz one), so a faster resampler is still the same low pass;
	- sines through it measured as the ear would hear them: the gain across
	  the band, and what else comes out (images and aliases) under the tone;
	- a voice out of earshot, which is not resampled, moves on as one heard
	  does, and is heard the same once it comes into earshot;
	- the Xbox's quietest levels, as recorded: each step down to -56 dB,
	  silence from -58 dB, a 2D voice, one through the HRTF and its room
	  send, under audio.volume;
	- the room send through the Xbox's resampler, as recorded, against it
	  worked out in double precision (44.1 kHz voices' images and aliases);
	- mono voices heard as stereo ones with both channels the same are;
	- audio.resampler = "linear": each frame between the two around it;
	- Xbox ADPCM decoded as a decoder written apart decodes it (two blocks'
	  frames from it), and as the format reads, a frame at a time, for
	  blocks of every header;
	- the Doppler shift of a 3D voice coming, going, or with the listener
	  moving, and its limits;
	- the limiter: a mix up to full scale as it is, a sum over it held to it;
	- debug.audio_record: a 5.1 mix in 32-bit float, every channel, before
	  the limiter (over full scale whole), by its own thread; and the old
	  16-bit stereo file of what is heard, to the step;
	- audio.channels' choice from the device's channels, and the 5.1 pan
	  (VBAP): each speaker's angle on its speaker alone, every angle where
	  the tangent law hears it, never the LFE, through the mixer too, and
	  2D voices by the game's AC-3 mix bins;
	- the LFE on 5.1 as the Xbox's AC-3 carried it: a low pass at 120 Hz,
	  a 1 kHz tone more than 84 dB down (recorded, nothing over the
	  capture's last bit), the bass whole;
	- 3D audio: audio.spatial's choice of the HRTF or the pan; the HRTF's
	  cues (the time and the level between the ears, the tone of a sound
	  below against one above, a sound behind duller) and the pan's (none of
	  above, below or behind); distance, occlusion, the room send and the
	  Doppler shift through the HRTF as panned; the crossfade as the choice
	  changes (no click); 2D voices as they were;
	- the stereo spread (audio.stereo_spread): a placed stereo voice's
	  channels from either side of it, the left's cues to the left and the
	  right's to the right, through the HRTF, the pan and 5.1, narrowing to
	  one place with distance, the whole 45 degrees at the head (no divide
	  by its distance), channels in opposite phase heard where their mean
	  is silent; at 0 the mono mix to the bit, and a stereo voice not placed
	  (the game's own) the same at every spread;
	- a voice the game cuts off (Flush) faded out over 5 ms at the hand-off,
	  with no step, and voices of every kind cut at random, once and while a
	  cut plays: nothing but finite samples;
	- a voice's changes (its volume, pitch, low passes, room send, place
	  through the pan, the HRTF and 5.1, Doppler shift and the HRTF's
	  crossfade) the same whatever frames each mix has.
"render [channels] [hrtf]" writes voices at each rate and a scene's whole mix (on 2
or 6 channels, its 3D voices panned or through the HRTF) as raw floats,
"render-stereo <spread>" placed and unplaced stereo voices at that spread
(test_mixer.py compares the resampler adding four taps at a time with it
adding tap by tap), "metrics" prints the figures, "bench" times a game's
worth of voices (through the HRTF too; the 3D voices placed stereo ones,
spread or mixed to one) and "circle" writes a sound going
round the listener to a WAV file, to listen to.
*/

#include "harness.h"

#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

typedef int BOOL;
typedef unsigned long DWORD;
typedef long LONG;
typedef unsigned long ULONG;
typedef void *LPVOID;
typedef void (*LPFNXMEDIAOBJECTCALLBACK)(void *, void *, DWORD);
typedef struct { void *lpVtbl; } IDirectSoundStream;
typedef struct { void *pvBuffer; DWORD dwMaxSize; } XMEDIAPACKET;
typedef struct
{
	LONG lRoom, lRoomHF;
	float flRoomRolloffFactor, flDecayTime, flDecayHFRatio;
	LONG lReflections;
	float flReflectionsDelay;
	LONG lReverb;
	float flReverbDelay, flDiffusion, flDensity, flHFReference;
} DSI3DL2LISTENER;
/* (a voice's I3DL2 source: IDirectSoundStream_SetI3DL2Source, which
test_mixer.py adds for this test) */
#define UNDER_TEST_I3DL2_SOURCE
typedef long HRESULT;
#define WINAPI
#define DS_OK 0
typedef struct { LONG lHFLevel; float flLFRatio; } DSI3DL2OBSTRUCTION, DSI3DL2OCCLUSION;
typedef struct
{
	LONG lDirect, lDirectHF, lRoom, lRoomHF;
	float flRoomRolloffFactor;
	DSI3DL2OBSTRUCTION Obstruction;
	DSI3DL2OCCLUSION Occlusion;
} DSI3DL2BUFFER;
typedef const DSI3DL2BUFFER *LPCDSI3DL2BUFFER;
typedef IDirectSoundStream *LPDIRECTSOUNDSTREAM;
#define DSBVOLUME_MIN (-10000)
#define DS3DMODE_NORMAL 0x00000000
#define DS3DMODE_HEADRELATIVE 0x00000001
#define DS3DMODE_DISABLE 0x00000002

/* the settings and the log (debug.audio_record: none), and SDL's clock
(the mix's time, debug.audio_log) */
typedef unsigned long long Uint64;
#define platform_log(...) ((void)0)
#define SDL_GetTicksNS() 0ull

/* the settings (port_config.c): audio.resampler, debug.audio_record and
debug.audio_record_format, which cases set */
static const char *resampler_setting, *record_setting = "", *record_format_setting = "";

static const char *config_string(const char *name)
{
	if (!strcmp(name, "debug.audio_record"))
		return record_setting;
	if (!strcmp(name, "debug.audio_record_format"))
		return record_format_setting;
	return !strcmp(name, "audio.resampler") ? resampler_setting : "";
}

/* the players' voices (voice_audio.c): none */
/* (voice chat: silent, or a 1 kHz tone at test_chat dBFS-ish amplitude test_chat_amplitude, stereo) */
static float test_chat_amplitude;
static unsigned long test_chat_phase;

static void voice_audio_mix(float *output, unsigned long frames)
{
	unsigned long frame;

	if (test_chat_amplitude <= 0.0f)
		return;
	for (frame = 0; frame < frames; frame++, test_chat_phase++)
	{
		float sample = test_chat_amplitude * (float)sin(2.0 * 3.14159265358979 * 1000.0 * test_chat_phase / 48000.0);

		output[frame * 2] += sample;
		output[frame * 2 + 1] += sample;
	}
}

#include "under_test.inc"

#define PI 3.14159265358979323846
#define CHUNK 512 /* frames a mix, as SDL asks on Linux */

/* ---------- voices */

/* a voice's one packet, as the game submitted it and the mixer took it over
(dsound_sdl.c's hand-off: mix takes the game's side over first) */
static void voice_packet_taken(struct sdl_stream *stream)
{
	stream->packets[0] = stream->mixing[0];
	stream->packet_count = 1;
	stream->submitted = 1;
	stream->mixing_count = 1;
	stream->mixing_next = 1;
}

/* a voice of frames frames of channels channels at rate, played at frequency
(0: its rate), a 2D voice heard at full volume in both speakers */
static struct sdl_stream *voice_new(const short *samples, unsigned long frames, unsigned long channels,
	unsigned long rate, unsigned long frequency)
{
	struct sdl_stream *stream = calloc(1, sizeof(*stream));

	stream->channels = channels;
	stream->sample_rate = rate;
	stream->frequency = frequency;
	stream->volume = 1.0f;
	stream->mix_left = stream->mix_right = 1.0f;
	stream->room = stream->room_hf = DSBVOLUME_MIN;
	stream->mixing[0].samples = malloc(frames * channels * sizeof(short));
	memcpy(stream->mixing[0].samples, samples, frames * channels * sizeof(short));
	stream->mixing[0].frames = frames;
	voice_packet_taken(stream);
	resampler_reset(stream);
	return stream;
}

/* a game thread holding the voices' lock for 300 ms, set aside by the
scheduler (hand-off-never-waits) */
static struct
{
	pthread_mutex_t lock;
	pthread_cond_t condition;
	BOOL holding;
} hand_off_test = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, FALSE };

static void *hand_off_holder(void *parameter)
{
	struct timespec pause = { 0, 300000000L };

	(void)parameter;
	pthread_mutex_lock(&voices_lock);
	pthread_mutex_lock(&hand_off_test.lock);
	hand_off_test.holding = TRUE;
	pthread_cond_signal(&hand_off_test.condition);
	pthread_mutex_unlock(&hand_off_test.lock);
	nanosleep(&pause, NULL);
	pthread_mutex_unlock(&voices_lock);
	return NULL;
}

static void voice_delete(struct sdl_stream *stream)
{
	free(stream->mixing[0].samples);
	free(stream);
}

/* frames of the voice mixed alone, CHUNK at a time: the left channel, or
both (stereo: interleaved) */
static void render(struct sdl_stream *stream, float *output, unsigned long frames, BOOL stereo)
{
	static float buffer[CHUNK * 2], send[CHUNK];
	unsigned long done, frame;

	for (done = 0; done < frames; done += CHUNK)
	{
		unsigned long count = frames - done < CHUNK ? frames - done : CHUNK;

		memset(buffer, 0, sizeof(buffer));
		memset(send, 0, sizeof(send));
		mix_voice(stream, buffer, send, count);
		for (frame = 0; frame < count; frame++)
		{
			if (stereo)
			{
				output[(done + frame) * 2] = buffer[frame * 2];
				output[(done + frame) * 2 + 1] = buffer[frame * 2 + 1];
			}
			else
			{
				output[done + frame] = buffer[frame * 2];
			}
		}
	}
}

/* ---------- the reference: the same low pass in double precision */

static double reference_kernel(double distance)
{
	double edge, angle, sinc;

	distance = fabs(distance);
	if (distance >= RESAMPLER_ZERO_CROSSINGS)
		return 0.0;
	edge = distance / RESAMPLER_ZERO_CROSSINGS;
	angle = PI * RESAMPLER_CUTOFF * distance;
	sinc = distance > 0.0 ? sin(angle) / angle : 1.0;
	return RESAMPLER_CUTOFF * sinc * bessel_i0(RESAMPLER_KAISER_BETA * sqrt(1.0 - edge * edge)) /
		bessel_i0(RESAMPLER_KAISER_BETA);
}

/* output frame n of source (frames, mono, full scale 1) resampled at step:
the frames around source time n step, weighted by the low pass (narrowed for a
step over 1, as the mixer's) */
static double reference_frame(const double *source, long frames, double step, unsigned long n)
{
	double scale = step > 1.0 ? 1.0 / (step < RESAMPLER_MAXIMUM_STRETCH ? step : RESAMPLER_MAXIMUM_STRETCH) : 1.0;
	double time = (double)n * step, sum = 0.0;
	long center = (long)floor(time), width = (long)ceil(RESAMPLER_ZERO_CROSSINGS / scale), k;

	for (k = center + 1 - width; k <= center + width; k++)
	{
		if (k >= 0 && k < frames)
			sum += source[k] * scale * reference_kernel((time - (double)k) * scale);
	}
	return sum;
}

/* ---------- signals */

static unsigned long random_state = 1;

static double random_uniform(void)
{
	random_state = random_state * 1103515245UL + 12345UL;
	return (double)((random_state >> 8) & 0xffffff) / 16777216.0 * 2.0 - 1.0;
}

/* frames of a signal as 16-bit samples (and as the doubles they are) */
static void quantize(const double *signal, short *samples, double *exact, unsigned long frames)
{
	unsigned long frame;

	for (frame = 0; frame < frames; frame++)
	{
		long value = lround(signal[frame] * 32767.0);

		samples[frame] = (short)(value > 32767 ? 32767 : value < -32768 ? -32768 : value);
		exact[frame] = samples[frame] / 32768.0;
	}
}

/* ---------- figures */

/* the amplitude of a sine of frequency cycles a frame in signal[first, last),
and the power of the rest relative to the sine's, in dB */
static void tone_fit(const float *signal, unsigned long first, unsigned long last, double frequency,
	double *amplitude, double *rest_db)
{
	double ss = 0, sc = 0, cc = 0, ys = 0, yc = 0, a, b, determinant, rest = 0, tone = 0;
	unsigned long n;

	for (n = first; n < last; n++)
	{
		double s = sin(2.0 * PI * frequency * n), c = cos(2.0 * PI * frequency * n);

		ss += s * s;
		sc += s * c;
		cc += c * c;
		ys += signal[n] * s;
		yc += signal[n] * c;
	}
	determinant = ss * cc - sc * sc;
	a = (ys * cc - yc * sc) / determinant;
	b = (yc * ss - ys * sc) / determinant;
	for (n = first; n < last; n++)
	{
		double fit = a * sin(2.0 * PI * frequency * n) + b * cos(2.0 * PI * frequency * n);

		rest += (signal[n] - fit) * (signal[n] - fit);
		tone += fit * fit;
	}
	*amplitude = sqrt(a * a + b * b);
	*rest_db = 10.0 * log10(rest / tone + 1e-30);
}

static double decibels(double ratio)
{
	return 20.0 * log10(ratio + 1e-30);
}

/* the mixer's output against the reference's for a signal at rate played at
frequency: the error's power relative to the reference's, in dB, and its
largest relative to the largest sample */
static void against_reference(const double *signal, unsigned long frames, unsigned long rate, unsigned long frequency,
	double *error_db, double *peak_error_db)
{
	short *samples = malloc(frames * sizeof(short));
	double *exact = malloc(frames * sizeof(double));
	double step = (double)(frequency ? frequency : rate) / OUTPUT_RATE, error = 0, power = 0, peak = 0, worst = 0;
	unsigned long outputs = (unsigned long)(frames / step), n;
	float *output = calloc(outputs, sizeof(float));
	struct sdl_stream *stream;

	quantize(signal, samples, exact, frames);
	stream = voice_new(samples, frames, 1, rate, frequency);
	render(stream, output, outputs, FALSE);
	for (n = 0; n < outputs; n++)
	{
		double expected = reference_frame(exact, (long)frames, step, n);
		double difference = output[n] - expected;

		error += difference * difference;
		power += expected * expected;
		peak = fabs(expected) > peak ? fabs(expected) : peak;
		worst = fabs(difference) > worst ? fabs(difference) : worst;
	}
	*error_db = 10.0 * log10(error / power + 1e-30);
	*peak_error_db = decibels(worst / peak);
	voice_delete(stream);
	free(output);
	free(exact);
	free(samples);
}

/* a sine of hertz at rate, played at frequency: its gain through the mixer
(dB) and the power of everything else that comes out, relative to it (dB); a
sine the voice plays above the output's band is all "else", relative to the
sine put in */
static void sine_figures(double hertz, unsigned long rate, unsigned long frequency, double *gain_db, double *rest_db)
{
	unsigned long frames = rate, outputs, n;
	double step = (double)(frequency ? frequency : rate) / OUTPUT_RATE, played = hertz * step * OUTPUT_RATE / rate;
	double *signal = malloc(frames * sizeof(double)), *exact = malloc(frames * sizeof(double)), amplitude;
	short *samples = malloc(frames * sizeof(short));
	float *output;
	struct sdl_stream *stream;

	for (n = 0; n < frames; n++)
		signal[n] = 0.5 * sin(2.0 * PI * hertz * n / rate);
	quantize(signal, samples, exact, frames);
	outputs = (unsigned long)(frames / step);
	output = calloc(outputs, sizeof(float));
	stream = voice_new(samples, frames, 1, rate, frequency);
	render(stream, output, outputs, FALSE);
	if (played < 0.5 * OUTPUT_RATE)
	{
		tone_fit(output, outputs / 4, outputs * 3 / 4, played / OUTPUT_RATE, &amplitude, rest_db);
		*gain_db = decibels(amplitude / 0.5);
	}
	else
	{
		double power = 0;

		for (n = outputs / 4; n < outputs * 3 / 4; n++)
			power += (double)output[n] * output[n];
		*gain_db = -999.0;
		*rest_db = 10.0 * log10(power / (outputs / 2) / (0.5 * 0.5 / 2) + 1e-30);
	}
	voice_delete(stream);
	free(output);
	free(samples);
	free(exact);
	free(signal);
}

/* a logarithmic sweep from 20 Hz to top at rate over the voice: what comes out
against the sweep itself at the output's times (an ideal resampler), in dB */
static double sweep_figure(unsigned long rate, double top)
{
	unsigned long frames = 2 * rate, outputs = (unsigned long)((double)frames * OUTPUT_RATE / rate), n;
	double *signal = malloc(frames * sizeof(double)), *exact = malloc(frames * sizeof(double));
	double duration = (double)frames / rate, k = log(top / 20.0), error = 0, power = 0;
	short *samples = malloc(frames * sizeof(short));
	float *output = calloc(outputs, sizeof(float));
	struct sdl_stream *stream;

	for (n = 0; n < frames; n++)
	{
		double t = (double)n / rate;

		signal[n] = 0.5 * sin(2.0 * PI * 20.0 * duration / k * (exp(t / duration * k) - 1.0));
	}
	quantize(signal, samples, exact, frames);
	stream = voice_new(samples, frames, 1, rate, 0);
	render(stream, output, outputs, FALSE);
	for (n = OUTPUT_RATE / 10; n + OUTPUT_RATE / 10 < outputs; n++)
	{
		double t = (double)n / OUTPUT_RATE;
		double ideal = 0.5 * sin(2.0 * PI * 20.0 * duration / k * (exp(t / duration * k) - 1.0));

		error += (output[n] - ideal) * (output[n] - ideal);
		power += ideal * ideal;
	}
	voice_delete(stream);
	free(output);
	free(samples);
	free(exact);
	free(signal);
	return 10.0 * log10(error / power + 1e-30);
}

static double *noise(unsigned long frames)
{
	double *signal = malloc(frames * sizeof(double));
	unsigned long n;

	random_state = 1;
	for (n = 0; n < frames; n++)
		signal[n] = 0.5 * random_uniform();
	return signal;
}

/* ---------- a scene: a game's worth of voices, for "render" and "bench" */

/* voices: mono 22 kHz sounds in the world (indoors sending to the reverb,
half muffled, silent ones out of earshot), stereo 44 kHz music, a few
pitched; each plays for seconds */
static BOOL scene_stereo;

static void scene(unsigned long voices, unsigned long silent, BOOL indoor, double seconds)
{
	unsigned long frames = 22050 * 4, v, n;
	short *mono = malloc(frames * sizeof(short)), *stereo = malloc(frames * 2 * sizeof(short));

	random_state = 7;
	for (n = 0; n < frames; n++)
	{
		mono[n] = (short)(8000 * random_uniform());
		stereo[n * 2] = (short)(8000 * random_uniform());
		stereo[n * 2 + 1] = (short)(8000 * random_uniform());
	}
	if (indoor)
	{
		DSI3DL2LISTENER room = { -1000, -100, 0.0f, 1.49f, 0.83f, -2602, 0.007f, 200, 0.011f, 100.0f, 100.0f, 5000.0f };

		environment = room;
		environment_serial++;
	}
	resampler_initialize();
	resampler_phases_initialize();
	reverb_initialize();
	for (v = 0; v < voices + silent; v++)
	{
		struct sdl_stream *stream;

		if (v == 0)
			stream = voice_new(stereo, frames, 2, 44100, 0);
		else if (scene_stereo)
			stream = voice_new(stereo, frames, 2, 22050, v % 5 == 0 ? 22050 + 2000 * (v % 3) : 0);
		else
			stream = voice_new(mono, frames, 1, 22050, v % 5 == 0 ? 22050 + 2000 * (v % 3) : 0);
		if (v)
		{
			/* (scene_stereo: placed stereo voices, dsound_sdl_stream_set_stereo_position) */
			stream->has_3d = !scene_stereo;
			stream->stereo_positioned = scene_stereo;
			stream->mode = DS3DMODE_NORMAL;
			stream->position[0] = (float)(v % 7) - 3.0f;
			stream->position[2] = v < voices ? 2.0f : 1000.0f;
			stream->minimum_distance = 1.0f;
			stream->maximum_distance = v < voices ? 50.0f : 100.0f;
			stream->direct = v < voices ? 0 : DSBVOLUME_MIN;
			stream->direct_hf = v % 2 ? -500 : 0;
			stream->room = v < voices ? 0 : DSBVOLUME_MIN;
			stream->room_hf = 0;
		}
		/* a packet as long as the scene */
		free(stream->mixing[0].samples);
		stream->mixing[0].frames = (unsigned long)(seconds * 50000);
		stream->mixing[0].samples = malloc(stream->mixing[0].frames * stream->channels * sizeof(short));
		for (n = 0; n < stream->mixing[0].frames * stream->channels; n++)
			stream->mixing[0].samples[n] = (v == 0 || scene_stereo ? stereo : mono)[n % frames];
		voice_packet_taken(stream);
		stream->next = streams;
		streams = stream;
	}
	free(mono);
	free(stereo);
}

/* the scene's voices out of earshot come into it */
static void scene_approach(void)
{
	struct sdl_stream *stream;

	for (stream = streams; stream; stream = stream->next)
	{
		if (stream->direct == DSBVOLUME_MIN)
		{
			stream->position[2] = 3.0f;
			stream->direct = stream->room = 0;
		}
	}
}

/* (hrtf-simd: a voice's worth a call, as the paced game mixes) */
#define HRTF_SIMD_FRAMES 480

static void bench(unsigned long voices, unsigned long silent, BOOL indoor, double seconds)
{
	unsigned long chunks = (unsigned long)(seconds * OUTPUT_RATE / CHUNK), chunk;
	static float output[CHUNK * 2];
	struct timespec start, end;
	double elapsed;

	scene(voices, silent, indoor, seconds);
	clock_gettime(CLOCK_MONOTONIC, &start);
	for (chunk = 0; chunk < chunks; chunk++)
		mix(output, CHUNK, TRUE);
	clock_gettime(CLOCK_MONOTONIC, &end);
	elapsed = (double)(end.tv_sec - start.tv_sec) + (double)(end.tv_nsec - start.tv_nsec) * 1e-9;
	printf("%lu voices (%lu out of earshot)%s: %.2f%% of a core, %.1f ns a frame\n", voices, silent,
		indoor ? " indoors" : "", 100.0 * elapsed / seconds, elapsed * 1e9 / ((double)chunks * CHUNK));
}

/* ---------- Xbox ADPCM */

/* two blocks (bytes (73 i + 41) mod 256 under their headers) and their frames
as a decoder written apart from the port's (tools: an IMA ADPCM decoder in
Python from the format, which ffmpeg's adpcm_ima_wav matches in the framing,
nibble order and interleave) decodes them: a stereo block (headers 1000 at
step 30, -20000 at step 60), and a mono one (32000 at step 80) that clips */
static const unsigned char adpcm_stereo_block[72] = {
	0xe8, 0x03, 0x1e, 0x00, 0xe0, 0xb1, 0x3c, 0x00, 0x71, 0xba, 0x03, 0x4c, 0x95, 0xde, 0x27, 0x70, 0xb9, 0x02, 0x4b,
	0x94, 0xdd, 0x26, 0x6f, 0xb8, 0x01, 0x4a, 0x93, 0xdc, 0x25, 0x6e, 0xb7, 0x00, 0x49, 0x92, 0xdb, 0x24, 0x6d, 0xb6,
	0xff, 0x48, 0x91, 0xda, 0x23, 0x6c, 0xb5, 0xfe, 0x47, 0x90, 0xd9, 0x22, 0x6b, 0xb4, 0xfd, 0x46, 0x8f, 0xd8, 0x21,
	0x6a, 0xb3, 0xfc, 0x45, 0x8e, 0xd7, 0x20, 0x69, 0xb2, 0xfb, 0x44, 0x8d, 0xd6, 0x1f, 0x68,
};
static const short adpcm_stereo_frames[2][64] = {
	{ 1000, 1048, 1268, 1111, 911, 1093, 1116, 922, 1157, 1063, 863, 993, 1016, 866, 1042, 1255, 1170, 1248, 1271,
	  1164, 1340, 1505, 1441, 1265, 1005, 902, 1186, 1377, 1274, 1054, 739, 1118, 1373, 1511, 1385, 1194, 812, 1169,
	  1400, 1021, 1684, 1413, 509, 1110, 1657, 961, 2137, 3579, 2221, 2749, 3550, 2822, 4544, 6186, 4694, 2948, -572,
	  -2081, 3866, 7918, 2762, -1925, -11056, 691 },
	{ -20000, -16876, -18122, -23036, -30402, -15694, -5183, -3272, 22787, -18179, -32768, 20477, 32767, -23096,
	  30149, 26054, -15, 32767, 32767, -15648, 32767, 32767, 4098, 7822, 11207, -22648, 30597, 32767, 4098, -32768,
	  -32768, -32768, 750, 32767, 4098, -32768, -32768, 28668, 32767, 32767, 21595, -15647, -32768, 20477, 32767,
	  -28669, -32764, -32768, -32768, 12285, 32767, -20478, -24573, 31290, -13763, -9668, 8953, -28289, -32384, 16031,
	  -29022, -32768, -20482, -24206 },
};
static const short adpcm_mono_frames[64] = {
	32000, 10978, 32767, 32767, 20481, -32768, -32768, -32768, -14147, -3991, 32767, 12289, -13780, 9919, 12996,
	-12187, 18284, 32767, 20481, -27934, -32768, 28668, 32767, 32767, 32767, 20481, -5588, 11340, 14417, -5169, 17724,
	32767, 21595, -15647, -32768, 20477, 32767, -23096, 30149, 26054, -15, 10141, 13218, -772, 22121, 32767, 24373,
	1480, -32375, 12678, 32767, -15648, 32767, 32767, 4098, 7822, 11207, 1975, 27158, 32767, 23535, 3949, -24031, 9487,
};

/* a block decoded a frame at a time from the format, apart from the port's
loops: frame 0 of a channel is its header's sample (the header's third byte
its step index, held to 88); frame n its nibble n - 1, the nibbles in 4-byte
words that take turns between the channels, eight a word, low nibble first
(the 64th pads the block); IMA ADPCM's step and its index's moves */
static void adpcm_expected(const unsigned char *block, unsigned long channels, short *frames)
{
	static const int steps[89] = {
		7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
		107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
		876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428,
		4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385,
		24623, 27086, 29794, 32767,
	};
	unsigned long channel, n;

	for (channel = 0; channel < channels; channel++)
	{
		long predictor = (short)(block[channel * 4] | (block[channel * 4 + 1] << 8));
		int index = block[channel * 4 + 2] > 88 ? 88 : block[channel * 4 + 2];

		frames[channel] = (short)predictor;
		for (n = 1; n < 64; n++)
		{
			unsigned long nibble_index = n - 1, word = nibble_index / 8, within = nibble_index % 8;
			unsigned char byte = block[4 * channels + (word * channels + channel) * 4 + within / 2];
			int nibble = within & 1 ? byte >> 4 : byte & 15, magnitude = nibble & 7, bit;
			long difference = steps[index] >> 3;

			for (bit = 2; bit >= 0; bit--)
			{
				if (magnitude & (1 << bit))
					difference += steps[index] >> (2 - bit);
			}
			predictor += nibble & 8 ? -difference : difference;
			predictor = predictor > 32767 ? 32767 : predictor < -32768 ? -32768 : predictor;
			index += magnitude < 4 ? -1 : 2 * (magnitude - 3);
			index = index < 0 ? 0 : index > 88 ? 88 : index;
			frames[n * channels + channel] = (short)predictor;
		}
	}
}

/* ---------- Doppler */

/* a 1 kHz sine at 22 kHz from a 3D voice ten units ahead of the listener (at
the origin, facing +z, a unit 3.048 metres as the game sets it), moving along z
at velocity units a second (towards the listener: negative), the listener at
listener_velocity, in mode; the shift the mixer works out, and the power of
what it plays besides a sine at expected times 1 kHz, against the sine (dB) */
static void doppler_figures(float velocity, float listener_velocity, DWORD mode, double expected, float *ratio,
	double *rest_db)
{
	unsigned long frames = 22050, outputs = 30000, played = (unsigned long)(OUTPUT_RATE / expected), n;
	short *samples = malloc(frames * sizeof(short));
	double *signal = malloc(frames * sizeof(double)), *exact = malloc(frames * sizeof(double)), amplitude;
	float *output = calloc(outputs, sizeof(float));
	struct sdl_stream *stream;

	for (n = 0; n < frames; n++)
		signal[n] = 0.5 * sin(2.0 * PI * 1000.0 * n / 22050.0);
	quantize(signal, samples, exact, frames);
	stream = voice_new(samples, frames, 1, 22050, 0);
	stream->has_3d = TRUE;
	stream->mode = mode;
	stream->position[2] = 10.0f;
	stream->velocity[2] = velocity;
	stream->minimum_distance = 1.0f;
	stream->maximum_distance = 1000.0f;
	listener.distance_factor = 3.048f;
	listener.velocity[2] = listener_velocity;
	*ratio = doppler_ratio(stream);
	render(stream, output, outputs, FALSE);
	/* (the frames it plays for, short of where it starts and ends) */
	tone_fit(output, 2000, (played < outputs ? played : outputs) - 2000, 1000.0 * expected / OUTPUT_RATE, &amplitude,
		rest_db);
	listener.velocity[2] = 0.0f;
	voice_delete(stream);
	free(output);
	free(exact);
	free(signal);
	free(samples);
}

/* the amplitude of frequency hz in frames of x, Blackman windowed */
static double window_bin(const float *x, unsigned long frames, double hz)
{
	double re = 0.0, im = 0.0, sum = 0.0;
	unsigned long n;

	for (n = 0; n < frames; n++)
	{
		double w = 0.42 - 0.5 * cos(2.0 * 3.14159265358979 * n / (frames - 1)) +
			0.08 * cos(4.0 * 3.14159265358979 * n / (frames - 1));
		double angle = 2.0 * 3.14159265358979 * hz * n / OUTPUT_RATE;

		re += w * x[n] * cos(angle);
		im -= w * x[n] * sin(angle);
		sum += w;
	}
	return 2.0 * sqrt(re * re + im * im) / sum;
}

/* the amplitude of frequency hz in frames of x, its last 96 faded out (a
click's: analyses.py's kernel_spectrum) */
static double segment_bin(const float *x, unsigned long frames, double hz)
{
	double re = 0.0, im = 0.0;
	unsigned long n;

	for (n = 0; n < frames; n++)
	{
		double w = n + 96 < frames ? 1.0 : 0.5 + 0.5 * cos(3.14159265358979 * (n + 96 - frames) / 96.0);
		double angle = 2.0 * 3.14159265358979 * hz * n / OUTPUT_RATE;

		re += w * x[n] * cos(angle);
		im -= w * x[n] * sin(angle);
	}
	return sqrt(re * re + im * im);
}

/* ---------- 3D audio: the HRTF and the pan */

/* a mono 3D voice of frames frames at rate, right, up and ahead of the
listener (at the origin, facing +z, +y up: +x is its right), its minimum
distance a unit, not sending to the reverb */
static struct sdl_stream *voice_placed(const short *samples, unsigned long frames, unsigned long rate, float right,
	float up, float ahead)
{
	struct sdl_stream *stream = voice_new(samples, frames, 1, rate, 0);

	stream->has_3d = TRUE;
	stream->mode = DS3DMODE_NORMAL;
	stream->position[0] = right;
	stream->position[1] = up;
	stream->position[2] = ahead;
	stream->minimum_distance = 1.0f;
	stream->maximum_distance = 100.0f;
	return stream;
}

/* a stereo voice (frames frames of interleaved samples) as the game places
one in the world: a 2D stream positioned at right, up and ahead
(dsound_sdl_stream_set_stereo_position), its minimum distance a unit, its
volume the game's fade with distance (sound_manager.c: the minimum distance
over the distance) */
static struct sdl_stream *voice_stereo_placed(const short *samples, unsigned long frames, unsigned long rate,
	float right, float up, float ahead)
{
	struct sdl_stream *stream = voice_new(samples, frames, 2, rate, 0);
	float distance = sqrtf(right * right + up * up + ahead * ahead);

	stream->stereo_positioned = TRUE;
	stream->mode = DS3DMODE_NORMAL;
	stream->position[0] = right;
	stream->position[1] = up;
	stream->position[2] = ahead;
	stream->minimum_distance = 1.0f;
	stream->maximum_distance = 3.4e38f;
	stream->volume = distance > 1.0f ? 1.0f / distance : 1.0f;
	return stream;
}

/* the listener as voice_placed has it */
static void listener_reset(void)
{
	memset(&listener, 0, sizeof(listener));
	listener.front[2] = 1.0f;
	listener.top[1] = 1.0f;
	listener.rolloff_factor = 1.0f;
	listener.distance_factor = 1.0f;
}

/* frames of a placed stereo voice (voice_stereo_placed) at right, up and
ahead, through the HRTF or panned, at audio.stereo_spread spread: both ears,
interleaved, after the first mix (its ramps) */
static float *stereo_placed_heard(const short *samples, unsigned long all, unsigned long frames, BOOL through,
	float spread, float right, float up, float ahead)
{
	struct sdl_stream *stream = voice_stereo_placed(samples, all, 48000, right, up, ahead);
	float *output = malloc((frames + CHUNK) * 2 * sizeof(float));

	stereo_spread = spread;
	hrtf_enabled = through;
	render(stream, output, frames + CHUNK, TRUE);
	hrtf_enabled = FALSE;
	stereo_spread = STEREO_SPREAD_DEFAULT;
	memmove(output, output + CHUNK * 2, frames * 2 * sizeof(float));
	voice_delete(stream);
	return output;
}

/* a second of noise at 48 kHz, as 16-bit samples */
static short *noise_samples(unsigned long frames)
{
	double *signal = noise(frames), *exact = malloc(frames * sizeof(double));
	short *samples = malloc(frames * sizeof(short));

	quantize(signal, samples, exact, frames);
	free(signal);
	free(exact);
	return samples;
}

/* frames of a mono 3D voice of noise at (right, up, ahead), through the
HRTF or panned: both ears, interleaved, after the first mix (its ramps) */
static float *placed_noise(BOOL through_hrtf, float right, float up, float ahead, unsigned long frames)
{
	short *samples = noise_samples(frames + 4096);
	struct sdl_stream *stream = voice_placed(samples, frames + 4096, 48000, right, up, ahead);
	float *output = malloc((frames + CHUNK) * 2 * sizeof(float));

	hrtf_enabled = through_hrtf;
	render(stream, output, frames + CHUNK, TRUE);
	memmove(output, output + CHUNK * 2, frames * 2 * sizeof(float));
	hrtf_enabled = FALSE;
	voice_delete(stream);
	free(samples);
	return output;
}

/* the level between the ears above a few kHz (the first difference's
power, left over right, dB) */
static double ears_level(const float *output, unsigned long frames)
{
	double left = 0.0, right = 0.0;
	unsigned long n;

	for (n = 1; n < frames; n++)
	{
		double l = output[n * 2] - output[(n - 1) * 2], r = output[n * 2 + 1] - output[(n - 1) * 2 + 1];

		left += l * l;
		right += r * r;
	}
	return 10.0 * log10((left + 1e-30) / (right + 1e-30));
}

/* how much later the right ear hears what the left does (frames, -48 to
48: the lag of the ears' greatest cross-correlation) */
static long ears_delay(const float *output, unsigned long frames)
{
	long lag, best = 0;
	double best_sum = -1e30;

	for (lag = -48; lag <= 48; lag++)
	{
		double sum = 0.0;
		unsigned long n;

		for (n = 64; n + 64 < frames; n++)
			sum += (double)output[n * 2] * output[(n + lag) * 2 + 1];
		if (sum > best_sum)
		{
			best_sum = sum;
			best = lag;
		}
	}
	return best;
}

/* an ear's (0 left, 1 right) power around hertz: a 1024-frame Hann
window's spectrum at the five bins nearest it, over every window, in dB */
static double ear_band(const float *output, unsigned long frames, int ear, double hertz)
{
	unsigned long first, n;
	long bin, center = lround(hertz * 1024.0 / OUTPUT_RATE);
	double power = 0.0;

	for (first = 0; first + 1024 <= frames; first += 512)
	{
		for (bin = center - 2; bin <= center + 2; bin++)
		{
			double re = 0.0, im = 0.0;

			for (n = 0; n < 1024; n++)
			{
				double window = 0.5 - 0.5 * cos(2.0 * PI * n / 1024.0);
				double x = output[(first + n) * 2 + ear] * window;

				re += x * cos(2.0 * PI * bin * n / 1024.0);
				im -= x * sin(2.0 * PI * bin * n / 1024.0);
			}
			power += re * re + im * im;
		}
	}
	return 10.0 * log10(power + 1e-30);
}

/* both ears' power, dB */
static double ears_power(const float *output, unsigned long frames)
{
	double power = 0.0;
	unsigned long n;

	for (n = 0; n < frames * 2; n++)
		power += (double)output[n] * output[n];
	return 10.0 * log10(power + 1e-30);
}

/* the octave bands of the figures the Xbox's were measured in (63 Hz to 16
kHz) */
#define OCTAVES 9
static const double octave_hertz[OCTAVES] = { 63, 125, 250, 500, 1000, 2000, 4000, 8000, 16000 };

/* the power (dB) in each octave band (octave_hertz: from f / sqrt 2 to f
sqrt 2) of frames of a channel of signal (frames of stride floats), from
its spectrum over 4096-frame Hann windows */
static void octave_levels(const float *signal, unsigned long frames, unsigned long stride, unsigned long channel,
	double *levels)
{
	enum { SIZE = 4096 };
	static double re[SIZE], im[SIZE];
	double power[OCTAVES] = { 0 };
	unsigned long first, n, k, size, band;

	for (first = 0; first + SIZE <= frames; first += SIZE / 2)
	{
		for (n = 0; n < SIZE; n++)
		{
			unsigned long reversed = 0, bits = n;

			for (k = 1; k < SIZE; k <<= 1, bits >>= 1)
				reversed = (reversed << 1) | (bits & 1);
			re[reversed] = signal[(first + n) * stride + channel] * (0.5 - 0.5 * cos(2.0 * PI * n / SIZE));
			im[reversed] = 0.0;
		}
		for (size = 2; size <= SIZE; size <<= 1)
		{
			for (n = 0; n < SIZE; n += size)
			{
				for (k = 0; k < size / 2; k++)
				{
					double angle = -2.0 * PI * k / size, wr = cos(angle), wi = sin(angle);
					unsigned long a = n + k, b = n + k + size / 2;
					double tr = re[b] * wr - im[b] * wi, ti = re[b] * wi + im[b] * wr;

					re[b] = re[a] - tr;
					im[b] = im[a] - ti;
					re[a] += tr;
					im[a] += ti;
				}
			}
		}
		for (k = 1; k < SIZE / 2; k++)
		{
			double hertz = (double)k * OUTPUT_RATE / SIZE;

			for (band = 0; band < OCTAVES; band++)
			{
				if (hertz >= octave_hertz[band] / sqrt(2.0) && hertz < octave_hertz[band] * sqrt(2.0))
					power[band] += re[k] * re[k] + im[k] * im[k];
			}
		}
	}
	for (band = 0; band < OCTAVES; band++)
		levels[band] = 10.0 * log10(power[band] + 1e-30);
}

/* frames of a voice mixed alone on 5.1, CHUNK at a time, after its first mix
(its ramps): each speaker's energy (dB; -400 silent), and the frames
themselves in output (frames of 6; NULL: not wanted) */
/* the speakers render_surround mixes to: 5.1 unless a case asks for 7.1 */
static unsigned long surround_channels = 6;

static void render_surround(struct sdl_stream *stream, unsigned long frames, double *energy_db, float *output)
{
	static float buffer[CHUNK * MAXIMUM_OUTPUT_CHANNELS], send[CHUNK];
	double energy[MAXIMUM_OUTPUT_CHANNELS] = { 0 };
	unsigned long done, frame, speaker, saved = output_channels;

	output_channels = surround_channels;
	for (done = 0; done < frames + CHUNK; done += CHUNK)
	{
		memset(buffer, 0, sizeof(buffer));
		memset(send, 0, sizeof(send));
		mix_voice(stream, buffer, send, CHUNK);
		if (!done)
			continue;
		for (frame = 0; frame < CHUNK && done - CHUNK + frame < frames; frame++)
		{
			for (speaker = 0; speaker < surround_channels; speaker++)
			{
				float x = buffer[frame * surround_channels + speaker];

				energy[speaker] += (double)x * x;
				if (output)
					output[(done - CHUNK + frame) * surround_channels + speaker] = x;
			}
		}
	}
	output_channels = saved;
	for (speaker = 0; speaker < surround_channels; speaker++)
		energy_db[speaker] = energy[speaker] > 0.0 ? 10.0 * log10(energy[speaker]) : -400.0;
}

/* frames of a voice mixed alone on stereo, after its first mix: its left
channel, and its room send, as frames of mono */
static void render_with_send(struct sdl_stream *stream, unsigned long frames, float *left, float *room)
{
	static float buffer[CHUNK * 2], send[CHUNK];
	unsigned long done, frame;

	for (done = 0; done < frames + CHUNK; done += CHUNK)
	{
		memset(buffer, 0, sizeof(buffer));
		memset(send, 0, sizeof(send));
		mix_voice(stream, buffer, send, CHUNK);
		for (frame = 0; done && frame < CHUNK && done - CHUNK + frame < frames; frame++)
		{
			left[done - CHUNK + frame] = buffer[frame * 2];
			room[done - CHUNK + frame] = send[frame];
		}
	}
}

/* "circle": a sound going round the listener, ear high, 8 seconds from
ahead to the right, behind, the left and ahead again, then 4 over the
head, ahead to above, behind and below, through the HRTF or panned, to a
16-bit WAV file: bursts of noise, four a second, which ears place best */
static int circle(const char *path, BOOL through_hrtf)
{
	unsigned long frames = OUTPUT_RATE * 12, n, done;
	short *samples = malloc((frames + OUTPUT_RATE) * sizeof(short));
	float *output = calloc(frames * 2, sizeof(float));
	struct sdl_stream *stream;
	FILE *file;
	unsigned char header[44];
	unsigned long bytes = frames * 4;

	random_state = 3;
	for (n = 0; n < frames + OUTPUT_RATE; n++)
	{
		double t = (double)(n % (OUTPUT_RATE / 4)) / OUTPUT_RATE;
		double envelope = t < 0.002 ? t / 0.002 : t < 0.12 ? exp(-(t - 0.002) * 18.0) : 0.0;

		samples[n] = (short)(26000.0 * envelope * random_uniform());
	}
	hrtf_initialize();
	listener_reset();
	stream = voice_placed(samples, frames + OUTPUT_RATE, OUTPUT_RATE, 0.0f, 0.0f, 1.5f);
	hrtf_enabled = through_hrtf;
	for (done = 0; done < frames; done += CHUNK)
	{
		static float buffer[CHUNK * 2], send[CHUNK];
		double t = (double)done / OUTPUT_RATE, angle;
		unsigned long count = frames - done < CHUNK ? frames - done : CHUNK, frame;

		if (t < 8.0)
		{
			angle = 2.0 * PI * t / 8.0;
			stream->position[0] = (float)(1.5 * sin(angle));
			stream->position[1] = 0.0f;
			stream->position[2] = (float)(1.5 * cos(angle));
		}
		else
		{
			angle = 2.0 * PI * (t - 8.0) / 4.0;
			stream->position[0] = 0.0f;
			stream->position[1] = (float)(1.5 * sin(angle));
			stream->position[2] = (float)(1.5 * cos(angle));
		}
		memset(buffer, 0, sizeof(buffer));
		memset(send, 0, sizeof(send));
		mix_voice(stream, buffer, send, count);
		for (frame = 0; frame < count * 2; frame++)
			output[done * 2 + frame] = buffer[frame];
	}
	hrtf_enabled = FALSE;
	file = fopen(path, "wb");
	if (!file)
		return 2;
	memcpy(header, "RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x02\0\x80\xbb\0\0\0\xee\x02\0\x04\0\x10\0data\0\0\0\0", 44);
	for (n = 0; n < 4; n++)
	{
		header[4 + n] = (unsigned char)((bytes + 36) >> (8 * n));
		header[40 + n] = (unsigned char)(bytes >> (8 * n));
	}
	fwrite(header, 1, 44, file);
	for (n = 0; n < frames * 2; n++)
	{
		long value = lround(output[n] * 32767.0);
		unsigned char pair[2];

		value = value > 32767 ? 32767 : value < -32768 ? -32768 : value;
		pair[0] = (unsigned char)(value & 0xff);
		pair[1] = (unsigned char)((value >> 8) & 0xff);
		fwrite(pair, 1, 2, file);
	}
	fclose(file);
	voice_delete(stream);
	free(samples);
	free(output);
	return 0;
}

/* ---------- the mix's frames a call (block-size)

The same voice changed at the same frames, mixed in calls of different
sizes (an audio device asks for its own, SDL's resampling for any), each call
split where a change falls, so that it reaches the mix at the same frame
whatever the calls: the ramps' times alone can differ */

#define BLOCK_FRAMES 19200
#define BLOCK_CHANGES 5
#define BLOCK_SCENES 10
#define BLOCK_PARTITIONS 9

static const char *const block_scene_names[BLOCK_SCENES] = {
	"volume", "pitch", "direct low pass", "room send", "position, panned", "position, HRTF",
	"position, 5.1", "position, 5.1 HRTF", "Doppler", "HRTF choice",
};
/* (the second change 20 frames after the first, while it is ramping: a new
one taken from where the ramp was) */
static const unsigned long block_change_frames[BLOCK_CHANGES] = { 4800, 4820, 9600, 14400, 16000 };
/* the calls' frames, round and round: 64, 256, 480 (the twin's), 1024 and
4096, irregular ones, 16 and 1 */
static const unsigned long block_partitions[BLOCK_PARTITIONS][10] = {
	{ 64 }, { 256 }, { 480 }, { 1024 }, { 4096 }, { 17, 333, 5, 1024, 61, 2000, 1, 700, 128, 3000 },
	{ 37, 3, 90, 41, 7 }, { 16 }, { 1 },
};
static const char *const block_partition_names[BLOCK_PARTITIONS] = {
	"64", "256", "480", "1024", "4096", "irregular", "irregular small", "16", "1",
};

/* scene's change'th change, to stream (or the HRTF's choice) */
static void block_change(int scene, struct sdl_stream *stream, int change)
{
	static const float volumes[BLOCK_CHANGES] = { 0.25f, 0.6f, 1.0f, 0.0f, 1.0f };
	static const DWORD frequencies[BLOCK_CHANGES] = { 33075, 16000, 22050, 44100, 22050 };
	static const LONG direct_hf[BLOCK_CHANGES] = { -2000, -500, 0, -4000, 0 };
	static const LONG room[BLOCK_CHANGES][2] = { { -1000, -2000 }, { 0, -500 }, { -3000, -3000 }, { 0, 0 },
		{ -600, -2500 } };
	static const float positions[BLOCK_CHANGES][3] = { { 3, 0, 0.2f }, { -3, 0, 1 }, { 0.5f, 0, -3 }, { 0, 0, 3 },
		{ 2, 1, 2 } };
	static const float doppler[BLOCK_CHANGES][2] = { { -10, 40 }, { 10, 40 }, { 10, -40 }, { 3, 0 }, { -6, 20 } };

	switch (scene)
	{
	case 0: stream->volume = volumes[change]; break;
	case 1: stream->frequency = frequencies[change]; break;
	case 2: stream->direct_hf = direct_hf[change]; break;
	case 3: stream->room = room[change][0]; stream->room_hf = room[change][1]; break;
	case 8:
		stream->position[0] = doppler[change][0];
		stream->velocity[0] = doppler[change][1];
		break;
	case 9: hrtf_enabled = change == 0 || change == 3; break;
	default: memcpy(stream->position, positions[change], sizeof(stream->position)); break;
	}
}

/* scene mixed in partition's calls: each output channel's frames (frames
of 6 on 5.1, of 2 otherwise) and the room send; the output's channels */
static unsigned long block_render(int scene, int partition, float *output, float *room)
{
	static float buffer[4096 * MAXIMUM_OUTPUT_CHANNELS], send[4096];
	short *samples = noise_samples(BLOCK_FRAMES + 8192);
	BOOL is_3d = scene >= 2, through_hrtf = scene == 5 || scene == 7;
	struct sdl_stream *stream;
	unsigned long done = 0, call = 0, channels, saved = output_channels;
	int change = 0;

	output_channels = scene == 6 || scene == 7 ? 6 : 2;
	channels = output_channels;
	hrtf_initialize();
	listener_reset();
	listener.distance_factor = 3.048f;
	environment.lRoom = scene == 3 ? 0 : DSBVOLUME_MIN;
	environment.lRoomHF = 0;
	hrtf_enabled = through_hrtf;
	if (is_3d)
		stream = voice_placed(samples, BLOCK_FRAMES + 8192, scene == 8 ? 22050 : 48000, 1.0f, 0.0f, 2.0f);
	else
		stream = voice_new(samples, BLOCK_FRAMES + 8192, 1, scene == 1 ? 22050 : 48000, 0);
	if (scene == 2 || scene == 3)
	{
		stream->direct = stream->direct_hf = 0;
		stream->room = stream->room_hf = scene == 3 ? 0 : DSBVOLUME_MIN;
	}
	if (scene == 8)
	{
		stream->position[0] = -10.0f;
		stream->position[2] = 1.0f;
		stream->velocity[0] = 40.0f;
		stream->minimum_distance = 4.0f;
		stream->maximum_distance = 1000.0f;
	}
	while (done < BLOCK_FRAMES)
	{
		const unsigned long *sizes = block_partitions[partition];
		unsigned long count, sizes_count = 0, frame, channel;

		while (sizes_count < 10 && sizes[sizes_count])
			sizes_count++;
		while (change < BLOCK_CHANGES && block_change_frames[change] == done)
			block_change(scene, stream, change++);
		count = sizes[call++ % sizes_count];
		if (count > BLOCK_FRAMES - done)
			count = BLOCK_FRAMES - done;
		if (change < BLOCK_CHANGES && done + count > block_change_frames[change])
			count = block_change_frames[change] - done;
		memset(buffer, 0, count * channels * sizeof(float));
		memset(send, 0, count * sizeof(float));
		mix_voice(stream, buffer, send, count);
		for (frame = 0; frame < count; frame++)
		{
			for (channel = 0; channel < channels; channel++)
				output[(done + frame) * channels + channel] = buffer[frame * channels + channel];
			room[done + frame] = send[frame];
		}
		done += count;
	}
	output_channels = saved;
	hrtf_enabled = FALSE;
	environment.lRoom = DSBVOLUME_MIN;
	voice_delete(stream);
	free(samples);
	return channels;
}

/* how far apart two renders of a scene are: the largest difference of a
frame, against the largest frame, in dB (-400: the same) */
static double block_difference(const float *a, const float *b, unsigned long count)
{
	double largest = 0.0, peak = 0.0;
	unsigned long n;

	for (n = 0; n < count; n++)
	{
		double difference = fabs((double)a[n] - b[n]);

		largest = difference > largest ? difference : largest;
		peak = fabs(a[n]) > peak ? fabs(a[n]) : peak;
	}
	return largest > 0.0 && peak > 0.0 ? 20.0 * log10(largest / peak) : -400.0;
}

/* each scene in each partition against the twin's (480 frames a call):
differences[scene][partition] for the output and the room send */
static void block_figures(double differences[BLOCK_SCENES][BLOCK_PARTITIONS][2])
{
	float *output[2], *room[2];
	int scene, partition;

	output[0] = malloc(BLOCK_FRAMES * MAXIMUM_OUTPUT_CHANNELS * sizeof(float));
	output[1] = malloc(BLOCK_FRAMES * MAXIMUM_OUTPUT_CHANNELS * sizeof(float));
	room[0] = malloc(BLOCK_FRAMES * sizeof(float));
	room[1] = malloc(BLOCK_FRAMES * sizeof(float));
	resampler_mode = RESAMPLER_SINC;
	for (scene = 0; scene < BLOCK_SCENES; scene++)
	{
		unsigned long channels = block_render(scene, 2, output[0], room[0]);

		for (partition = 0; partition < BLOCK_PARTITIONS; partition++)
		{
			block_render(scene, partition, output[1], room[1]);
			differences[scene][partition][0] = block_difference(output[0], output[1], BLOCK_FRAMES * channels);
			differences[scene][partition][1] = scene == 3 ? block_difference(room[0], room[1], BLOCK_FRAMES) : -400.0;
		}
	}
	free(output[0]);
	free(output[1]);
	free(room[0]);
	free(room[1]);
}

/* ---------- the recording (debug.audio_record) */

/* a file's bytes (its size in *size), NULL if it cannot be read */
static unsigned char *file_read(const char *path, unsigned long *size)
{
	FILE *file = fopen(path, "rb");
	unsigned char *bytes;
	long length;

	if (!file)
		return NULL;
	fseek(file, 0, SEEK_END);
	length = ftell(file);
	fseek(file, 0, SEEK_SET);
	bytes = malloc(length > 0 ? (size_t)length : 1);
	*size = (unsigned long)fread(bytes, 1, length > 0 ? (size_t)length : 0, file);
	fclose(file);
	return bytes;
}

static unsigned long little(const unsigned char *at, int bytes)
{
	unsigned long value = 0;

	while (bytes--)
		value = value << 8 | at[bytes];
	return value;
}

/* frames of a 5.1 mix through the mix's last stages (mix_end) to a recording
in format at path, a tone on each speaker (its own frequency) at the
amplitudes; the front pair as heard (after the limiter and the master stage)
in heard, frames of 2 */
static void record_tones(const char *path, const char *format, const float *amplitudes, unsigned long frames,
	float *heard)
{
	static float output[CHUNK * MAXIMUM_OUTPUT_CHANNELS];
	unsigned long done, frame, speaker, saved = output_channels;

	output_channels = 6;
	record_setting = path;
	record_format_setting = format;
	record_open();
	CHECK(record_on, "debug.audio_record %s: not recording", format);
	for (done = 0; done < frames; done += CHUNK)
	{
		for (frame = 0; frame < CHUNK; frame++)
		{
			for (speaker = 0; speaker < 6; speaker++)
				output[frame * 6 + speaker] = amplitudes[speaker] *
					(float)sin(2.0 * PI * (250.0 + 100.0 * speaker) * (double)(done + frame) / OUTPUT_RATE);
		}
		mix_end(output, CHUNK);
		for (frame = 0; frame < CHUNK; frame++)
		{
			heard[(done + frame) * 2] = output[frame * 6];
			heard[(done + frame) * 2 + 1] = output[frame * 6 + 1];
		}
	}
	record_close();
	record_setting = "";
	output_channels = saved;
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";
	static const unsigned long rates[][2] = {
		{ 22050, 0 }, { 44100, 0 }, { 48000, 0 }, { 22050, 17000 }, { 22050, 30000 }, { 44100, 60000 },
		{ 44100, 96000 }, { 32000, 0 },
	};
	unsigned long index;

	resampler_initialize();
	resampler_phases_initialize();
	/* (the cases are of the mixer's own low pass but where they say) */
	resampler_mode = RESAMPLER_SINC;

	/* the resampler is the low pass worked out exactly: noise at every rate,
	the error well under 16-bit's */
	CASE("reference")
	{
		double *signal = noise(30000);

		for (index = 0; index < sizeof(rates) / sizeof(rates[0]); index++)
		{
			double error_db, peak_db;

			against_reference(signal, 30000, rates[index][0], rates[index][1], &error_db, &peak_db);
			CHECK(error_db < -100.0 && peak_db < -90.0, "%lu Hz played at %lu: the error %.1f dB, its peak %.1f dB",
				rates[index][0], rates[index][1], error_db, peak_db);
		}
		free(signal);
		return 0;
	}
	/* an impulse: the low pass itself */
	CASE("impulse")
	{
		double *signal = calloc(4000, sizeof(double));

		signal[2000] = 1.0;
		for (index = 0; index < sizeof(rates) / sizeof(rates[0]); index++)
		{
			double error_db, peak_db;

			against_reference(signal, 4000, rates[index][0], rates[index][1], &error_db, &peak_db);
			CHECK(peak_db < -90.0, "%lu Hz played at %lu: the impulse's error peaks at %.1f dB", rates[index][0],
				rates[index][1], peak_db);
		}
		free(signal);
		return 0;
	}
	/* sines as heard: a 22 kHz voice flat within half a dB to 10 kHz, a 44
	kHz one to 20 kHz, the rest 70 dB down in the band, more past it */
	CASE("sines")
	{
		static const struct { unsigned long rate, frequency; double hertz, gain_db, rest_db; } sines[] = {
			{ 22050, 0, 100.0, 0.05, -85.0 }, { 22050, 0, 1000.0, 0.05, -85.0 }, { 22050, 0, 5000.0, 0.05, -80.0 },
			{ 22050, 0, 8000.0, 0.1, -75.0 }, { 22050, 0, 10000.0, 0.5, -70.0 },
			{ 44100, 0, 1000.0, 0.05, -85.0 }, { 44100, 0, 10000.0, 0.05, -80.0 },
			{ 44100, 0, 16000.0, 0.1, -75.0 }, { 44100, 0, 20000.0, 0.5, -70.0 },
			{ 48000, 0, 1000.0, 0.05, -85.0 }, { 48000, 0, 20000.0, 0.5, -70.0 },
			{ 22050, 30000, 5000.0, 0.1, -75.0 },
		};

		for (index = 0; index < sizeof(sines) / sizeof(sines[0]); index++)
		{
			double gain_db, rest_db;

			sine_figures(sines[index].hertz, sines[index].rate, sines[index].frequency, &gain_db, &rest_db);
			CHECK(fabs(gain_db) < sines[index].gain_db && rest_db < sines[index].rest_db,
				"%.0f Hz at %lu Hz, played at %lu: gain %.2f dB, the rest %.1f dB", sines[index].hertz,
				sines[index].rate, sines[index].frequency, gain_db, rest_db);
		}
		return 0;
	}
	/* a tone a voice played faster than the output rate takes over the
	output's band does not come out as an alias */
	CASE("aliases")
	{
		double gain_db, rest_db;

		/* 18 kHz at 44.1 kHz, played at 96 kHz: 39 kHz */
		sine_figures(18000.0, 44100, 96000, &gain_db, &rest_db);
		CHECK(rest_db < -60.0, "an alias of 39 kHz %.1f dB", rest_db);
		/* 15 kHz at 44.1 kHz, played at 88.2 kHz: 30 kHz */
		sine_figures(15000.0, 44100, 88200, &gain_db, &rest_db);
		CHECK(rest_db < -60.0, "an alias of 30 kHz %.1f dB", rest_db);
		/* 10 kHz at 44.1 kHz, played at 144 kHz (3 times): 33 kHz */
		sine_figures(10000.0, 44100, 144000, &gain_db, &rest_db);
		CHECK(rest_db < -60.0, "an alias of 33 kHz %.1f dB", rest_db);
		/* 8 kHz at 44.1 kHz, played at 192 kHz (4 times): 35 kHz */
		sine_figures(8000.0, 44100, 192000, &gain_db, &rest_db);
		CHECK(rest_db < -60.0, "an alias of 35 kHz %.1f dB", rest_db);
		return 0;
	}
	/* a voice out of earshot moves on as one heard does: once it is audible
	again, both play the same */
	CASE("silent-voice")
	{
		double *signal = noise(60000);
		short *samples = malloc(60000 * sizeof(short));
		double *exact = malloc(60000 * sizeof(double));
		float *heard = calloc(40000 * 2, sizeof(float)), *skipped = calloc(40000 * 2, sizeof(float));
		struct sdl_stream *loud, *quiet;
		unsigned long n, sizes[] = { 1, 7, 512, 333, 2000, 1024 };

		quantize(signal, samples, exact, 60000);
		for (index = 0; index < 3; index++)
		{
			unsigned long frequency = index == 0 ? 0 : index == 1 ? 23456 : 70000, done = 0, size = 0;

			loud = voice_new(samples, 60000, 1, 22050, frequency);
			quiet = voice_new(samples, 60000, 1, 22050, frequency);
			/* the quiet one turned down for a while, at various mix sizes,
			then up */
			quiet->volume = 0.0f;
			while (done < 20000)
			{
				unsigned long count = sizes[size++ % 6];
				static float scratch[2000 * 2], send[2000];

				memset(scratch, 0, sizeof(scratch));
				memset(send, 0, sizeof(send));
				mix_voice(quiet, scratch, send, count);
				for (n = 0; n < count * 2; n++)
					CHECK(scratch[n] == 0.0f, "a voice turned down was heard");
				memset(scratch, 0, sizeof(scratch));
				mix_voice(loud, scratch, send, count);
				done += count;
			}
			CHECK(quiet->center == loud->center && quiet->phase == loud->phase &&
				quiet->history_count == loud->history_count && quiet->cursor == loud->cursor,
				"played at %lu: turned down, the voice is at %lu + %f, heard at %lu + %f", frequency,
				quiet->center, quiet->phase, loud->center, loud->phase);
			/* (it fades in from 0 over a ramp; the loud one does the same) */
			quiet->volume = 1.0f;
			loud->current_left = loud->current_right = 0.0f;
			loud->ramp_frames = PARAMETER_RAMP_FRAMES;
			render(quiet, skipped, 40000, TRUE);
			render(loud, heard, 40000, TRUE);
			for (n = 0; n < 40000 * 2; n++)
				CHECK(fabsf(heard[n] - skipped[n]) < 1.0e-6f, "played at %lu: frame %lu differs (%f, %f)",
					frequency, n / 2, heard[n], skipped[n]);
			voice_delete(loud);
			voice_delete(quiet);
		}
		/* a voice that runs out of packets while it is turned down ends as
		one heard does */
		loud = voice_new(samples, 3000, 1, 22050, 0);
		quiet = voice_new(samples, 3000, 1, 22050, 0);
		quiet->volume = 0.0f;
		render(loud, heard, 20000, TRUE);
		render(quiet, skipped, 20000, TRUE);
		CHECK(quiet->center == loud->center && quiet->silence == loud->silence &&
			quiet->mixing[0].finished == loud->mixing[0].finished, "turned down, the voice ends at %lu (%lu), "
			"heard at %lu (%lu)", quiet->center, quiet->silence, loud->center, loud->silence);
		voice_delete(loud);
		voice_delete(quiet);
		free(heard);
		free(skipped);
		free(exact);
		free(samples);
		free(signal);
		return 0;
	}
	/* a mono voice is heard as a stereo one with the same two channels */
	CASE("mono")
	{
		double *signal = noise(30000);
		short *samples = malloc(30000 * sizeof(short)), *pairs = malloc(30000 * 2 * sizeof(short));
		double *exact = malloc(30000 * sizeof(double));
		float *mono = calloc(50000 * 2, sizeof(float)), *stereo = calloc(50000 * 2, sizeof(float));
		unsigned long n;

		quantize(signal, samples, exact, 30000);
		for (n = 0; n < 30000; n++)
			pairs[n * 2] = pairs[n * 2 + 1] = samples[n];
		for (index = 0; index < sizeof(rates) / sizeof(rates[0]); index++)
		{
			struct sdl_stream *one = voice_new(samples, 30000, 1, rates[index][0], rates[index][1]);
			struct sdl_stream *two = voice_new(pairs, 30000, 2, rates[index][0], rates[index][1]);

			render(one, mono, 50000, TRUE);
			render(two, stereo, 50000, TRUE);
			for (n = 0; n < 50000 * 2; n++)
				CHECK(fabsf(mono[n] - stereo[n]) < 1.0e-6f, "%lu Hz played at %lu: frame %lu differs (%f, %f)",
					rates[index][0], rates[index][1], n / 2, mono[n], stereo[n]);
			voice_delete(one);
			voice_delete(two);
		}
		free(mono);
		free(stereo);
		free(exact);
		free(pairs);
		free(samples);
		free(signal);
		return 0;
	}
	/* audio.resampler = "xbox", the default: the direct path through the
	Xbox's low pass, as recorded (issue 714's seventh run): a click at 32 kHz
	played at 24 kHz, half the output's rate, is the click itself on the
	frames and between them the Xbox's weights halfway, 0.598, -0.120, 0.024
	and -0.003, both channels of a stereo voice alike; nothing further than
	four frames */
	CASE("resampler-xbox")
	{
		static const double halfway[4] = { 0.598, -0.120, 0.024, -0.003 };
		short samples[64 * 2];
		float output[160 * 2];
		unsigned long channels, n;

		resampler_setting = "xbox";
		CHECK(resampler_mode_read() == RESAMPLER_XBOX, "audio.resampler = \"xbox\" is not read as xbox");
		resampler_setting = "";
		CHECK(resampler_mode_read() == RESAMPLER_XBOX, "audio.resampler = \"\" is not read as xbox");
		resampler_setting = NULL;
		resampler_mode = resampler_mode_read();
		CHECK(resampler_mode == RESAMPLER_XBOX, "audio.resampler unset is not read as xbox");
		for (channels = 1; channels <= 2; channels++)
		{
			struct sdl_stream *stream;

			memset(samples, 0, sizeof(samples));
			samples[20 * channels] = 16384;
			if (channels == 2)
				samples[20 * channels + 1] = -16384;
			stream = voice_new(samples, 64, channels, 32000, 24000);
			render(stream, output, 100, TRUE);
			for (n = 0; n < 100; n++)
			{
				long offset = (long)n - 40;
				double expected = offset == 0 ? 0.5 : (offset & 1) && labs(offset) < 8 ?
					0.5 * halfway[(labs(offset) - 1) / 2] : 0.0;

				CHECK(fabs(output[2 * n] - expected) < 0.5 * 0.003, "%lu channels: frame %ld from the click is "
					"%.4f of it, not %.4f", channels, offset, output[2 * n] / 0.5, expected / 0.5);
				CHECK(output[2 * n + 1] == (channels == 2 ? -output[2 * n] : output[2 * n]),
					"%lu channels: the right channel's frame %ld is %f, the left's %f", channels, offset,
					output[2 * n + 1], output[2 * n]);
			}
			voice_delete(stream);
		}
		resampler_mode = RESAMPLER_SINC;
		return 0;
	}
	/* audio.resampler = "xbox" at 22.05 kHz, as recorded (issue 792's
	eighth run): a 4003 Hz sine's images at 0.82, 1.18 and 1.82 of the
	source's rate (18047, 21947 and 7903 Hz) -63, -71 and -79 dB under it;
	and sixteen one-sample clicks 1103 frames apart, each on another phase,
	whose 2 kHz bands of 16 to 22 kHz average -34, -41 and -50 dB under
	their passband (0.5 kHz to 0.7 of the source's Nyquist rate), where the
	low pass's lobe from 1.3 to 1.6 of the source's rate comes down */
	CASE("resampler-xbox-images")
	{
		static const double images[3][3] = { { 18047.0, -63.0, 2.0 }, { 21947.0, -71.0, 2.0 },
			{ 7903.0, -79.0, 6.0 } };
		static const double bands[3][2] = { { 16000.0, -34.0 }, { 18000.0, -41.0 }, { 20000.0, -50.0 } };
		unsigned long frames = 30000, n, k, click;
		short *samples = calloc(frames, sizeof(short));
		float *output = calloc(48000, sizeof(float));
		double band_sum[3] = { 0 };
		struct sdl_stream *stream;

		resampler_mode = RESAMPLER_XBOX;
		for (n = 0; n < frames; n++)
			samples[n] = (short)floor(16384.0 * sin(2.0 * 3.14159265358979 * 4003.0 * n / 22050.0) + 0.5);
		stream = voice_new(samples, frames, 1, 22050, 0);
		render(stream, output, 48000, FALSE);
		voice_delete(stream);
		{
			/* (32768 frames from 0.1 s, Blackman windowed: each image's
			level under the tone's) */
			double tone = window_bin(output + 4800, 32768, 4003.0);

			for (k = 0; k < 3; k++)
			{
				double level = 20.0 * log10(window_bin(output + 4800, 32768, images[k][0]) / tone);

				CHECK(fabs(level - images[k][1]) <= images[k][2], "a 4003 Hz sine at 22.05 kHz: its image at %.0f Hz "
					"is %+.1f dB under it (the Xbox's: %g)", images[k][0], level, images[k][1]);
			}
		}
		memset(samples, 0, frames * sizeof(short));
		for (click = 0; click < 16; click++)
			samples[551 + 1103 * click] = 16384;
		stream = voice_new(samples, frames, 1, 22050, 0);
		memset(output, 0, 48000 * sizeof(float));
		render(stream, output, 40000, FALSE);
		voice_delete(stream);
		for (click = 0; click < 16; click++)
		{
			/* (from 2 ms before the click's largest frame to 8 ms after) */
			unsigned long start = (unsigned long)((551.0 + 1103.0 * click) * OUTPUT_RATE / 22050.0) - 40, peak = start;
			double passband = 0.0, f;
			unsigned long count = 0;

			for (n = start; n < start + 80; n++)
				peak = fabsf(output[n]) > fabsf(output[peak]) ? n : peak;
			for (f = 500.0; f <= 0.7 * 11025.0; f += 50.0, count++)
				passband += pow(segment_bin(output + peak - 96, 480, f), 2);
			passband /= count;
			for (k = 0; k < 3; k++)
			{
				double power = 0.0;

				for (f = bands[k][0]; f < bands[k][0] + 2000.0; f += 50.0)
					power += pow(segment_bin(output + peak - 96, 480, f), 2) / 40.0;
				band_sum[k] += power / passband / 16.0;
			}
		}
		for (k = 0; k < 3; k++)
			CHECK(fabs(10.0 * log10(band_sum[k]) - bands[k][1]) <= 2.0, "sixteen clicks at 22.05 kHz: %.0f to %.0f kHz "
				"averages %+.1f dB under their passband (the Xbox's: %g)", bands[k][0] / 1000.0,
				bands[k][0] / 1000.0 + 2.0, 10.0 * log10(band_sum[k]), bands[k][1]);
		resampler_mode = RESAMPLER_SINC;
		free(output);
		free(samples);
		return 0;
	}
	/* a voice cut off at the top of its wave (the game's Flush, taken at the
	hand-off: voice_cut) carries on and fades out over CUT_FADE_FRAMES: no step
	to silence larger than the sine's own, from it at full level to nothing,
	and nothing past it */
	CASE("cut")
	{
		unsigned long frames = 4812, n;
		double *signal = malloc(frames * 2 * sizeof(double)), *exact = malloc(frames * 2 * sizeof(double));
		short *samples = malloc(frames * 2 * sizeof(short));
		float *before = malloc(frames * sizeof(float));
		static float buffer[CHUNK * 2], send[CHUNK];
		struct sdl_stream *stream;
		double largest_step = 0.0, sine_step = 2.0 * PI * 1000.0 / 48000.0 * 0.5;
		float last;

		for (n = 0; n < frames * 2; n++)
			signal[n] = 0.5 * sin(2.0 * PI * 1000.0 * n / 48000.0);
		quantize(signal, samples, exact, frames * 2);
		stream = voice_new(samples, frames * 2, 1, 48000, 0);
		stream->cut_played = CUT_FADE_FRAMES;
		/* 100 cycles and a quarter: at the top */
		render(stream, before, frames, FALSE);
		last = before[frames - 1];
		/* (the game's Flush: its packets completed, then the mixer's hand-off) */
		stream->packet_count = 0;
		stream->flush = VOICE_FLUSHED;
		voice_hand_off(stream);
		CHECK(stream->mixing_count == 0 && !stream->flush, "the flush not taken (%lu packets held)",
			stream->mixing_count);
		memset(buffer, 0, sizeof(buffer));
		memset(send, 0, sizeof(send));
		mix_voice(stream, buffer, send, CHUNK);
		mix_cut(stream, buffer, send, CHUNK);
		for (n = 0; n < CHUNK; n++)
		{
			double step = fabs(buffer[n * 2] - (n ? buffer[(n - 1) * 2] : last));

			if (step > largest_step)
				largest_step = step;
		}
		CHECK(fabs(last) > 0.45, "not cut at the top of the wave: %.3f", last);
		CHECK(largest_step < 1.2 * sine_step, "a step of %.4f cutting off (the sine's %.4f)", largest_step, sine_step);
		CHECK(fabs(buffer[(CUT_FADE_FRAMES / 2) * 2]) > 0.0f, "nothing of the voice after it was cut");
		for (n = CUT_FADE_FRAMES; n < CHUNK; n++)
			CHECK(buffer[n * 2] == 0.0f, "the cut still playing at frame %lu", n);
		voice_delete(stream);
		free(before);
		free(samples);
		free(exact);
		free(signal);
		return 0;
	}
	/* voices of every kind cut off at random (the hand-off's voice_cut) and
	started over: nothing but finite samples, the room send's included, in
	the mix of each and of its cut */
	CASE("cuts")
	{
		unsigned long frames = 30000, n, trial, chunk;
		double *signal = noise(frames * 2);
		short *samples = malloc(frames * 2 * sizeof(short));
		double *exact = malloc(frames * 2 * sizeof(double));
		static float buffer[CHUNK * 2], send[CHUNK];
		static const unsigned long rates[] = { 22050, 44100 };

		quantize(signal, samples, exact, frames * 2);
		srand(7);
		for (trial = 0; trial < 1000; trial++)
		{
			struct sdl_stream *stream = voice_new(samples, frames, 1 + rand() % 2, rates[rand() % 2], 0);

			/* (garbage where no cut is playing, which must never be read) */
			for (n = 0; n < CUT_FADE_FRAMES * MAXIMUM_OUTPUT_CHANNELS; n++)
				stream->cut[n] = NAN;
			for (n = 0; n < CUT_FADE_FRAMES; n++)
				stream->cut_send[n] = NAN;
			stream->cut_played = CUT_FADE_FRAMES;
			stream->has_3d = rand() % 4 != 0;
			stream->mode = rand() % 5 == 0 ? DS3DMODE_HEADRELATIVE : DS3DMODE_NORMAL;
			for (n = 0; n < 3; n++)
				stream->position[n] = (float)((rand() % 2000) - 1000) / (rand() % 2 ? 10.0f : 1000.0f);
			stream->minimum_distance = 1.0f;
			stream->maximum_distance = 1000.0f;
			stream->room = rand() % 2 ? 0 : DSBVOLUME_MIN;
			stream->frequency = rand() % 3 ? 0 : (DWORD)(stream->sample_rate * (0.5 + (rand() % 100) / 50.0));
			for (chunk = 0; chunk < 8; chunk++)
			{
				memset(buffer, 0, sizeof(buffer));
				memset(send, 0, sizeof(send));
				/* cut once, and again while that cut plays; the next sound
				the same samples again */
				if (chunk == 3 || (chunk == 5 && rand() % 2))
				{
					stream->packet_count = 0;
					stream->flush = VOICE_FLUSHED;
					voice_hand_off(stream);
					voice_packet_taken(stream);
				}
				mix_voice(stream, buffer, send, chunk == 3 ? 100 : CHUNK);
				mix_cut(stream, buffer, send, chunk == 3 ? 100 : CHUNK);
				for (n = 0; n < CHUNK * 2; n++)
				{
					CHECK(fabsf(buffer[n]) < 8.0f && (n >= CHUNK || fabsf(send[n]) < 8.0f),
						"trial %lu, mix %lu, frame %lu: %g, sending %g", trial, chunk, n, buffer[n],
						n < CHUNK ? send[n] : 0.0f);
				}
			}
			voice_delete(stream);
		}
		free(signal);
		free(samples);
		free(exact);
		return 0;
	}
	/* audio.resampler = "linear": each frame the two source frames around
	it, weighted by how near it is to each */
	CASE("linear")
	{
		double *signal = noise(30000);
		short *samples = malloc(30000 * sizeof(short));
		double *exact = malloc(30000 * sizeof(double));
		float *output = calloc(50000, sizeof(float));
		unsigned long n;

		resampler_setting = "linear";
		resampler_mode = resampler_mode_read();
		CHECK(resampler_mode == RESAMPLER_LINEAR, "audio.resampler = \"linear\" is not read as linear");
		quantize(signal, samples, exact, 30000);
		for (index = 0; index < sizeof(rates) / sizeof(rates[0]); index++)
		{
			double step = (double)(rates[index][1] ? rates[index][1] : rates[index][0]) / OUTPUT_RATE;
			unsigned long outputs = (unsigned long)((30000 - 1) / step);
			struct sdl_stream *stream = voice_new(samples, 30000, 1, rates[index][0], rates[index][1]);

			if (outputs > 50000)
				outputs = 50000;
			render(stream, output, outputs, FALSE);
			for (n = 0; n < outputs; n++)
			{
				double time = (double)n * step, fraction = time - floor(time);
				long first = (long)floor(time);
				double expected = exact[first] + (first + 1 < 30000 ? exact[first + 1] - exact[first] : -exact[first]) *
					fraction;

				CHECK(fabs(output[n] - expected) < 1.0e-5, "%lu Hz played at %lu: frame %lu is %f, not %f",
					rates[index][0], rates[index][1], n, output[n], expected);
			}
			voice_delete(stream);
		}
		resampler_setting = "sinc";
		CHECK(resampler_mode_read() == RESAMPLER_SINC, "audio.resampler = \"sinc\" is not read as sinc");
		resampler_setting = NULL;
		CHECK(resampler_mode_read() == RESAMPLER_XBOX, "audio.resampler unset is not read as xbox");
		resampler_mode = RESAMPLER_SINC;
		free(output);
		free(exact);
		free(samples);
		free(signal);
		return 0;
	}
	/* Xbox ADPCM decoded as the reference decoder decodes the two blocks, and
	as the format reads a frame at a time for blocks of every header (step
	indices past 88, predictors at full scale, nibbles that clip) */
	CASE("adpcm")
	{
		static unsigned char blocks[400 * 72];
		short expected[64 * 2];
		unsigned long frames, channels, block, n;
		short *decoded = decode_adpcm(adpcm_stereo_block, 72, 2, &frames);
		unsigned char mono[36];

		CHECK(decoded && frames == 64, "a stereo block is %lu frames, not 64", frames);
		for (n = 0; n < 64 * 2; n++)
			CHECK(decoded[n] == adpcm_stereo_frames[n % 2][n / 2], "stereo frame %lu, channel %lu: %d, not %d", n / 2,
				n % 2, decoded[n], adpcm_stereo_frames[n % 2][n / 2]);
		free(decoded);
		mono[0] = 0x00;
		mono[1] = 0x7d;
		mono[2] = 80;
		mono[3] = 0;
		for (n = 4; n < 36; n++)
			mono[n] = (unsigned char)((n * 73 + 41) & 0xff);
		decoded = decode_adpcm(mono, 36, 1, &frames);
		CHECK(decoded && frames == 64, "a mono block is %lu frames, not 64", frames);
		for (n = 0; n < 64; n++)
			CHECK(decoded[n] == adpcm_mono_frames[n], "mono frame %lu: %d, not %d", n, decoded[n], adpcm_mono_frames[n]);
		free(decoded);
		random_state = 3;
		for (n = 0; n < sizeof(blocks); n++)
			blocks[n] = (unsigned char)((random_uniform() + 1.0) * 128.0);
		for (channels = 1; channels <= 2; channels++)
		{
			unsigned long count = sizeof(blocks) / (36 * channels);

			/* (and a part block at the end, which is not played) */
			decoded = decode_adpcm(blocks, sizeof(blocks) - 7, channels, &frames);
			CHECK(frames == (count - 1) * 64, "%lu channels: %lu frames of %lu blocks and a part", channels, frames,
				count);
			for (block = 0; block + 1 < count; block++)
			{
				adpcm_expected(blocks + block * 36 * channels, channels, expected);
				for (n = 0; n < 64 * channels; n++)
					CHECK(decoded[block * 64 * channels + n] == expected[n], "%lu channels, block %lu (step index %d), "
						"frame %lu: %d, not %d", channels, block, blocks[block * 36 * channels + 4 * (n % channels) + 2],
						n / channels, decoded[block * 64 * channels + n], expected[n]);
			}
			free(decoded);
		}
		return 0;
	}
	/* the Doppler shift, the Xbox's first order one: a sound coming at 10
	units a second (30.5 m/s) is heard 1 + 30.5 / 343 times as high, going
	away 1 - 30.5 / 343; the listener coming at it 1 + 30.5 / 343; and both
	coming, the two added; head-relative, the voice's own velocity alone; to
	an octave at most; none with audio.doppler false, nor for a 2D voice.
	Recorded on an Xbox, a source passing at 20 and 40 units a second was
	shifted 1.178 and 1.356 coming, 0.822 and 0.644 going */
	CASE("doppler")
	{
		static const struct { float velocity, listener_velocity; DWORD mode; double expected; } cases[] = {
			{ 0.0f, 0.0f, DS3DMODE_NORMAL, 1.0 },
			{ -10.0f, 0.0f, DS3DMODE_NORMAL, 1.0 + 30.48 / 343.0 },
			{ 10.0f, 0.0f, DS3DMODE_NORMAL, 1.0 - 30.48 / 343.0 },
			{ 0.0f, 10.0f, DS3DMODE_NORMAL, 1.0 + 30.48 / 343.0 },
			{ -20.0f, 0.0f, DS3DMODE_NORMAL, 1.0 + 60.96 / 343.0 },
			{ -40.0f, 0.0f, DS3DMODE_NORMAL, 1.0 + 121.92 / 343.0 },
			{ -10.0f, 10.0f, DS3DMODE_NORMAL, 1.0 + 60.96 / 343.0 },
			{ -10.0f, 10.0f, DS3DMODE_HEADRELATIVE, 1.0 + 30.48 / 343.0 },
			{ 1000.0f, 0.0f, DS3DMODE_NORMAL, 0.5 },
			{ -1000.0f, 0.0f, DS3DMODE_NORMAL, 2.0 },
			{ -10.0f, 0.0f, DS3DMODE_DISABLE, 1.0 },
		};
		float ratio;
		double rest_db;

		resampler_mode = RESAMPLER_SINC;
		for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++)
		{
			doppler_figures(cases[index].velocity, cases[index].listener_velocity, cases[index].mode,
				cases[index].expected, &ratio, &rest_db);
			CHECK(fabs(ratio - cases[index].expected) < 1.0e-5 && rest_db < -60.0, "at %.0f units a second, the "
				"listener at %.0f (mode %lu): shifted %.5f, not %.5f; the rest %.1f dB", cases[index].velocity,
				cases[index].listener_velocity, cases[index].mode, ratio, cases[index].expected, rest_db);
		}
		doppler_enabled = FALSE;
		doppler_figures(-10.0f, 0.0f, DS3DMODE_NORMAL, 1.0, &ratio, &rest_db);
		CHECK(ratio == 1.0f && rest_db < -60.0, "audio.doppler false: shifted %.5f, the rest %.1f dB", ratio, rest_db);
		doppler_enabled = TRUE;
		return 0;
	}
	/* a voice's volume changed between mixes moves to the new one over
	PARAMETER_RAMP_FRAMES (1.3 ms) and holds it, however many frames the mix
	has, as an Xbox's settled from 10% to 90% within 1 to 2 ms (recorded: a
	step of SetVolume, SetFrequency or the position); the mix of 512 frames
	it took before (8 ms) */
	CASE("parameter-ramp")
	{
		static short samples[48000];
		static float output[CHUNK * 2], send[CHUNK];
		struct sdl_stream *stream;
		float before, ratio;
		unsigned long n;

		for (n = 0; n < 48000; n++)
			samples[n] = 8000;
		resampler_mode = RESAMPLER_SINC;
		stream = voice_new(samples, 48000, 1, 48000, 0);
		for (n = 0; n < 2; n++)
		{
			memset(output, 0, sizeof(output));
			mix_voice(stream, output, send, CHUNK);
		}
		before = output[(CHUNK - 1) * 2];
		stream->volume = 0.25f;
		memset(output, 0, sizeof(output));
		mix_voice(stream, output, send, CHUNK);
		ratio = output[16 * 2] / before;
		CHECK(before > 0.0f && ratio < 0.95f && ratio > 0.3f, "16 frames after the change at %.3f of the volume before",
			ratio);
		for (n = 64; n < CHUNK; n++)
		{
			ratio = output[n * 2] / before;
			CHECK(fabsf(ratio - 0.25f) < 1.0e-4f, "%lu frames after the change at %.4f of the volume before, not "
				"0.25", n, ratio);
		}
		voice_delete(stream);
		return 0;
	}
	/* the Doppler shift steps with the voice's position and velocity, as a
	change of its pitch does (over PARAMETER_RAMP_FRAMES): recorded on an
	Xbox, a source passing at 40 units a second, its position set every
	34 ms, stepped its pitch at each set, from 1.356 coming to 0.644 going,
	and settled within 2 ms. A voice coming at 40 units a second ten units to
	the left of ahead, then going ten to the right, plays the second shift
	from PARAMETER_RAMP_FRAMES into the mix after the change */
	CASE("doppler-step")
	{
		unsigned long frames = 22050, n;
		short *samples = malloc(frames * sizeof(short));
		double *signal = malloc(frames * sizeof(double)), *exact = malloc(frames * sizeof(double)), amplitude,
			rest_db;
		float *output = calloc(4 * CHUNK, sizeof(float)), coming, going;
		struct sdl_stream *stream;

		for (n = 0; n < frames; n++)
			signal[n] = 0.5 * sin(2.0 * PI * 1000.0 * n / 22050.0);
		quantize(signal, samples, exact, frames);
		resampler_mode = RESAMPLER_SINC;
		listener.distance_factor = 3.048f;
		stream = voice_new(samples, frames, 1, 22050, 0);
		stream->has_3d = TRUE;
		stream->mode = DS3DMODE_NORMAL;
		stream->position[0] = -10.0f;
		stream->position[2] = 1.0f;
		stream->velocity[0] = 40.0f;
		stream->minimum_distance = 4.0f;
		stream->maximum_distance = 1000.0f;
		render(stream, output, 2 * CHUNK, FALSE);
		coming = stream->current_doppler;
		stream->position[0] = 10.0f;
		render(stream, output + 2 * CHUNK, 2 * CHUNK, FALSE);
		going = stream->current_doppler;
		tone_fit(output, 2 * CHUNK + PARAMETER_RAMP_FRAMES, 4 * CHUNK, 1000.0 * going / OUTPUT_RATE, &amplitude,
			&rest_db);
		CHECK(fabsf(coming - 1.356f) < 0.01f && fabsf(going - 0.644f) < 0.01f && rest_db < -40.0,
			"shifted x%.4f coming, x%.4f going (an Xbox: 1.356, 0.644); the mix after the change, from %d frames "
			"in, %.1f dB besides the second", coming, going, PARAMETER_RAMP_FRAMES, rest_db);
		voice_delete(stream);
		free(output);
		free(exact);
		free(signal);
		free(samples);
		return 0;
	}
	/* the mix at the Xbox's output level, half (-6.02 dB): recorded on an
	Xbox, a voice through its front left mix bin alone at 0.5 of full scale
	came out at 0.2505, every other sound at half too, and a sum of 1.40 came
	out whole at 0.70. So a voice at full scale comes out at half, two such
	voices' sum whole (not limited), and the limiter holds three's to full
	scale */
	CASE("limiter")
	{
		unsigned long frames = 48000 * 2, n, chunk;
		short *samples = malloc(frames * 2 * sizeof(short));
		double *signal = malloc(frames * sizeof(double)), *exact = malloc(frames * sizeof(double));
		static float mixed[CHUNK * 2];
		struct sdl_stream *voices[3];
		float peaks[3] = { 0.0f, 0.0f, 0.0f };
		unsigned long count, voice;

		for (n = 0; n < frames; n++)
			signal[n] = 0.999 * sin(2.0 * PI * 997.0 * n / 48000.0);
		for (n = 0; n < frames; n++)
			samples[n * 2] = samples[n * 2 + 1] = (short)lround(signal[n] * 32768.0);
		reverb_initialize();
		/* (one voice, then two, then three, each lot started together) */
		for (count = 1; count <= 3; count++)
		{
			streams = NULL;
			for (voice = 0; voice < count; voice++)
			{
				voices[voice] = voice_new(samples, frames, 2, 48000, 0);
				voices[voice]->next = streams;
				streams = voices[voice];
			}
			/* (the peaks once the output's 20 Hz high pass has settled from
			the tone's abrupt start, after a quarter of a second: its ringing,
			decaying in some 20 ms, adds 0.06 dB just after it) */
			for (chunk = 0; chunk < OUTPUT_RATE / 2 / CHUNK; chunk++)
			{
				mix(mixed, CHUNK, TRUE);
				for (n = 0; chunk >= OUTPUT_RATE / 4 / CHUNK && n < CHUNK * 2; n++)
					peaks[count - 1] = fabsf(mixed[n]) > peaks[count - 1] ? fabsf(mixed[n]) : peaks[count - 1];
			}
			streams = NULL;
			/* (the last of the mix played out) */
			for (chunk = 0; chunk < 4; chunk++)
				mix(mixed, CHUNK, TRUE);
			for (voice = 0; voice < count; voice++)
				voice_delete(voices[voice]);
		}
		CHECK(peaks[0] > 0.4985f && peaks[0] < 0.5f, "a voice at -0.01 dBFS comes out at %.2f dBFS (the Xbox's -6.03)",
			decibels(peaks[0]));
		CHECK(peaks[1] > 0.998f && peaks[1] < 1.0f, "two voices at -0.01 dBFS come out at %.2f dBFS (the Xbox's "
			"-0.01: not limited)", decibels(peaks[1]));
		CHECK(peaks[2] <= 1.0f + 1.0e-6f && peaks[2] > 0.99f, "three voices at -0.01 dBFS come out at %.2f dBFS",
			decibels(peaks[2]));
		free(exact);
		free(signal);
		free(samples);
		return 0;
	}
	/* debug.audio_record (#1215): a 5.1 mix of a tone on each speaker, the
center's over full scale (1.5), recorded for 1.3 s (past the sizes
written each second). The float file is WAVE_FORMAT_EXTENSIBLE IEEE float,
six channels, 5.1's mask, its sizes the frames mixed, each speaker's tone
on its own channel at its level (from a quarter second on, the 20 Hz high
pass settled) and the center's whole at 1.5, before the limiter, which
holds what is heard under full scale. The stereo16 file is the old one:
16-bit PCM stereo, the front pair as heard, to the step */
	CASE("record")
	{
		enum { FRAMES = 120 * CHUNK };
		static const float amplitudes[6] = { 0.1f, 0.2f, 1.5f, 0.4f, 0.5f, 0.6f };
		static float heard[FRAMES * 2];
		const char *folder = getenv("TMPDIR") && getenv("TMPDIR")[0] ? getenv("TMPDIR") : "/tmp";
		char path[1024];
		unsigned char *bytes;
		unsigned long size, frame, speaker;
		float peaks[6] = { 0 }, heard_peak = 0.0f;
		int descriptor;
		static const unsigned char ieee_float[16] =
		{
			0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71,
		};

		snprintf(path, sizeof(path), "%s/mixer-record-XXXXXX", folder);
		descriptor = mkstemp(path);
		CHECK(descriptor >= 0, "no file in %s", folder);
		close(descriptor);
		reverb_initialize();
		record_tones(path, "float", amplitudes, FRAMES, heard);
		CHECK(record_frames == FRAMES, "%lu frames counted, %d mixed", record_frames, FRAMES);
		bytes = file_read(path, &size);
		CHECK(bytes && size == 80 + FRAMES * 24ul, "the float file: %lu bytes, not %lu", size, 80 + FRAMES * 24ul);
		CHECK(!memcmp(bytes, "RIFF", 4) && little(bytes + 4, 4) == size - 8 && !memcmp(bytes + 8, "WAVEfmt ", 8),
			"the RIFF header");
		CHECK(little(bytes + 16, 4) == 40 && little(bytes + 20, 2) == 0xfffe, "fmt: %lu bytes, tag 0x%lx",
			little(bytes + 16, 4), little(bytes + 20, 2));
		CHECK(little(bytes + 22, 2) == 6 && little(bytes + 24, 4) == 48000 && little(bytes + 28, 4) == 48000 * 24 &&
			little(bytes + 32, 2) == 24 && little(bytes + 34, 2) == 32, "fmt: %lu channels, %lu bits",
			little(bytes + 22, 2), little(bytes + 34, 2));
		CHECK(little(bytes + 36, 2) == 22 && little(bytes + 38, 2) == 32 && little(bytes + 40, 4) == 0x3f,
			"the extension: mask 0x%lx", little(bytes + 40, 4));
		CHECK(!memcmp(bytes + 44, ieee_float, 16), "the subformat is not IEEE float");
		CHECK(!memcmp(bytes + 60, "fact", 4) && little(bytes + 68, 4) == FRAMES, "fact: %lu frames",
			little(bytes + 68, 4));
		CHECK(!memcmp(bytes + 72, "data", 4) && little(bytes + 76, 4) == FRAMES * 24ul, "data: %lu bytes",
			little(bytes + 76, 4));
		for (frame = OUTPUT_RATE / 4; frame < FRAMES; frame++)
		{
			for (speaker = 0; speaker < 6; speaker++)
			{
				float sample;

				memcpy(&sample, bytes + 80 + (frame * 6 + speaker) * 4, 4);
				peaks[speaker] = fabsf(sample) > peaks[speaker] ? fabsf(sample) : peaks[speaker];
			}
			heard_peak = fabsf(heard[frame * 2]) > heard_peak ? fabsf(heard[frame * 2]) : heard_peak;
		}
		for (speaker = 0; speaker < 6; speaker++)
			CHECK(fabsf(peaks[speaker] - amplitudes[speaker]) < 0.01f * amplitudes[speaker],
				"speaker %lu recorded at %f, not %f", speaker, peaks[speaker], amplitudes[speaker]);
		CHECK(heard_peak < amplitudes[0] * 0.75f, "the front left heard at %f: the limiter did not act", heard_peak);
		free(bytes);
		/* (the old file) */
		record_tones(path, "stereo16", amplitudes, FRAMES, heard);
		bytes = file_read(path, &size);
		CHECK(bytes && size == 44 + FRAMES * 4ul, "the stereo16 file: %lu bytes, not %lu", size, 44 + FRAMES * 4ul);
		CHECK(!memcmp(bytes, "RIFF", 4) && little(bytes + 4, 4) == size - 8 && little(bytes + 16, 4) == 16 &&
			little(bytes + 20, 2) == 1 && little(bytes + 22, 2) == 2 && little(bytes + 34, 2) == 16 &&
			!memcmp(bytes + 36, "data", 4) && little(bytes + 40, 4) == FRAMES * 4ul, "the stereo16 header");
		for (frame = 0; frame < FRAMES * 2; frame++)
		{
			short sample;
			float scaled = heard[frame] * 32768.0f;

			memcpy(&sample, bytes + 44 + frame * 2, 2);
			CHECK(sample == (short)lrintf(scaled > 32767.0f ? 32767.0f : (scaled < -32768.0f ? -32768.0f : scaled)),
				"stereo16 sample %lu: %d, heard %f", frame, sample, heard[frame]);
		}
		free(bytes);
		remove(path);
		return 0;
	}
	/* audio.listening_mode "night": effects-bus noise two seconds quiet
	(-48 dBFS out), two loud (-12) and two quiet again, through the whole mix,
	each measured over its last half second (the release of 800 ms has
	settled). As it is (default) 36 dB apart; at night the quiet brought up
	(3 to 8 dB: 2 to 1 under NIGHT_NULL_BOTTOM_DB), the loud brought down
	(5 to 12 dB: 3 to 1 over NIGHT_NULL_TOP_DB); the loud part's gain steady
	(its 20 ms windows' gains within a dB of each other); nothing over full
	scale. Then a dialogue-bus voice with the noise: as it is, mixed the same
	to the bit as an effects-bus voice; at night the effects ducked under it.
	Once night is turned off, its gains back at 0 dB and the stage stopped */
#ifdef NIGHT_BUS_DIALOGUE /* (the night stage with its buses: not in the mixer before it) */
	CASE("night")
	{
		enum { SECOND = 48000, SEGMENT = 3 * SECOND, WINDOW = 960 };
		unsigned long frames = 3 * SEGMENT, n, chunk;
		short *samples = malloc((frames + SECOND) * 2 * sizeof(short));
		short *speech = malloc((frames + SECOND) * 2 * sizeof(short));
		float *heard[2], peak = 0.0f;
		double level[2][3], window_low = 1e9, window_high = -1e9;
		int night_on;

		random_state = 1;
		for (n = 0; n < frames + SECOND; n++)
		{
			/* (uniform noise: its RMS a root 3rd of its peak; OUTPUT_GAIN's -6 dB after) */
			double size = (n >= SEGMENT && n < 2 * SEGMENT ? pow(10.0, -6.0 / 20.0) : pow(10.0, -42.0 / 20.0)) *
				sqrt(3.0);

			samples[n * 2] = samples[n * 2 + 1] = (short)lround(random_uniform() * size * 32767.0);
			/* (a 500 Hz tone at -20 dBFS out) */
			speech[n * 2] = speech[n * 2 + 1] = (short)lround(sin(2.0 * 3.14159265358979 * 500.0 * n / SECOND) *
				pow(10.0, -14.0 / 20.0) * sqrt(2.0) * 32767.0);
		}
		reverb_initialize();
		for (night_on = 0; night_on < 2; night_on++)
		{
			struct sdl_stream *stream = voice_new(samples, frames + SECOND, 2, 48000, 0);
			int part;

			heard[night_on] = malloc(frames * 2 * sizeof(float));
			night_enabled = night_on;
			memset(&night, 0, sizeof(night));
			memset(&limiter, 0, sizeof(limiter));
			streams = stream;
			for (n = 0; n < frames; n += CHUNK)
				mix(heard[night_on] + n * 2, frames - n < CHUNK ? frames - n : CHUNK, TRUE);
			streams = NULL;
			voice_delete(stream);
			/* (each part's last half second) */
			for (part = 0; part < 3; part++)
			{
				double power = 0.0;

				for (n = (part + 1) * SEGMENT - SECOND / 2; n < (unsigned long)(part + 1) * SEGMENT; n++)
					power += (double)heard[night_on][n * 2] * heard[night_on][n * 2];
				level[night_on][part] = 10.0 * log10(power / (SECOND / 2) + 1e-30);
			}
		}
		for (n = 0; n < frames * 2; n++)
			peak = fabsf(heard[1][n]) > peak ? fabsf(heard[1][n]) : peak;
		/* (the loud part's last half second, 20 ms at a time: night's gain) */
		for (n = 2 * SEGMENT - SECOND / 2; n + WINDOW <= 2 * SEGMENT; n += WINDOW)
		{
			double night_power = 0.0, default_power = 0.0, gain_db;
			unsigned long frame;

			for (frame = n; frame < n + WINDOW; frame++)
			{
				night_power += (double)heard[1][frame * 2] * heard[1][frame * 2];
				default_power += (double)heard[0][frame * 2] * heard[0][frame * 2];
			}
			gain_db = 10.0 * log10(night_power / default_power);
			window_low = gain_db < window_low ? gain_db : window_low;
			window_high = gain_db > window_high ? gain_db : window_high;
		}
		CHECK(fabs(level[0][0] + 48.0) < 0.5 && fabs(level[0][1] + 12.0) < 0.5,
			"as it is, the quiet second at %.2f dBFS and the loud at %.2f (-48 and -12)", level[0][0], level[0][1]);
		CHECK(level[1][0] - level[0][0] > 3.0 && level[1][0] - level[0][0] < 8.0 &&
			level[1][2] - level[0][2] > 3.0 && level[1][2] - level[0][2] < 8.0,
			"at night the quiet seconds %+.2f and %+.2f dB (3 to 8 up)", level[1][0] - level[0][0],
			level[1][2] - level[0][2]);
		CHECK(level[1][1] - level[0][1] < -5.0 && level[1][1] - level[0][1] > -12.0,
			"at night the loud part %+.2f dB (5 to 12 down)", level[1][1] - level[0][1]);
		CHECK(window_high - window_low < 1.0, "at night the loud part's gain moves %.2f dB (%.2f to %.2f): pumping",
			window_high - window_low, window_low, window_high);
		CHECK(peak <= 1.0f, "at night a peak at %f, over full scale", peak);
		/* the dialogue's bus: the same to the bit as it is; ducking the rest at night */
		{
			unsigned long length = SEGMENT;
			float *as_effects = malloc(length * 2 * sizeof(float)), *as_dialogue = malloc(length * 2 * sizeof(float));
			int bus;
			float duck_db = 0.0f;

			for (night_on = 0; night_on < 2; night_on++)
				for (bus = 0; bus < 2; bus++)
				{
					/* (the loud noise, -12 dBFS: over the dialogue, so ducked) */
					struct sdl_stream *noise = voice_new(samples + SEGMENT * 2, frames + SECOND - SEGMENT, 2, 48000, 0);
					struct sdl_stream *voice = voice_new(speech, frames + SECOND, 2, 48000, 0);
					float *into = bus ? as_dialogue : as_effects;

					voice->bus = voice->pending.bus = bus ? NIGHT_BUS_DIALOGUE : NIGHT_BUS_EFFECTS;
					night_enabled = night_on;
					memset(&night, 0, sizeof(night));
					memset(&limiter, 0, sizeof(limiter));
					memset(subsonic_state, 0, sizeof(subsonic_state));
					reverb_initialize();
					noise->next = voice;
					streams = noise;
					for (n = 0; n < length; n += CHUNK)
						mix(into + n * 2, length - n < CHUNK ? length - n : CHUNK, TRUE);
					if (night_on && bus)
						duck_db = night.duck_db;
					if (!night_on && bus)
						CHECK(!memcmp(as_effects, as_dialogue, length * 2 * sizeof(float)),
							"as it is, a dialogue-bus voice mixed otherwise than an effects-bus one");
					streams = NULL;
					voice_delete(voice);
					voice_delete(noise);
				}
			CHECK(duck_db < -2.0f && duck_db >= -NIGHT_DUCK_MOST_DB - 0.01f,
				"at night the effects ducked %.2f dB under the dialogue (2 to %.0f)", duck_db, NIGHT_DUCK_MOST_DB);
			free(as_effects);
			free(as_dialogue);
		}
		/* the players' voices (voice chat): at night the game ducked under them, as it is not */
		{
			unsigned long length = SEGMENT;
			float *mixed = malloc(length * 2 * sizeof(float));
			float chat_duck_db = 0.0f;
			struct sdl_stream *noise = voice_new(samples + SEGMENT * 2, frames + SECOND - SEGMENT, 2, 48000, 0);

			night_enabled = TRUE;
			memset(&night, 0, sizeof(night));
			memset(&limiter, 0, sizeof(limiter));
			reverb_initialize();
			test_chat_amplitude = 0.1f * sqrtf(2.0f);
			streams = noise;
			for (n = 0; n < length; n += CHUNK)
				mix(mixed + n * 2, length - n < CHUNK ? length - n : CHUNK, TRUE);
			chat_duck_db = night.chat_duck_db;
			test_chat_amplitude = 0.0f;
			streams = NULL;
			voice_delete(noise);
			free(mixed);
			CHECK(chat_duck_db < -2.0f && chat_duck_db >= -NIGHT_CHAT_DUCK_MOST_DB - 0.01f,
				"at night the game ducked %.2f dB under the players' voices (2 to %.0f)", chat_duck_db,
				NIGHT_CHAT_DUCK_MOST_DB);
		}
		/* the presentations but the Xbox's (master_trimmed), not night: the effects ducked under the dialogue,
		neither compressed nor the dialogue levelled */
		{
			unsigned long length = SEGMENT;
			float *mixed = malloc(length * 2 * sizeof(float));
			struct sdl_stream *noise = voice_new(samples + SEGMENT * 2, frames + SECOND - SEGMENT, 2, 48000, 0);
			struct sdl_stream *voice = voice_new(speech, frames + SECOND, 2, 48000, 0);
			float duck_db, effects_db, dialogue_db;

			voice->bus = voice->pending.bus = NIGHT_BUS_DIALOGUE;
			night_enabled = FALSE;
			master_trimmed = TRUE;
			memset(&night, 0, sizeof(night));
			memset(&limiter, 0, sizeof(limiter));
			reverb_initialize();
			noise->next = voice;
			streams = noise;
			for (n = 0; n < length; n += CHUNK)
				mix(mixed + n * 2, length - n < CHUNK ? length - n : CHUNK, TRUE);
			duck_db = night.duck_db;
			effects_db = night.effects_db;
			dialogue_db = night.dialogue_db;
			streams = NULL;
			voice_delete(voice);
			voice_delete(noise);
			free(mixed);
			CHECK(duck_db < -2.0f && duck_db >= -NIGHT_DUCK_MOST_DB - 0.01f && fabsf(effects_db) < 0.001f &&
				fabsf(dialogue_db) < 0.001f,
				"propagation's dialogue: the effects ducked %.2f dB (2 to %.0f), compressed %.3f and the dialogue "
				"levelled %.3f (none)", duck_db, NIGHT_DUCK_MOST_DB, effects_db, dialogue_db);
			master_trimmed = FALSE;
			for (n = 0; n < 4 * SECOND / CHUNK; n++)
			{
				static float rest[CHUNK * 2];

				mix(rest, CHUNK, TRUE);
			}
			CHECK(!night.running, "propagation's dialogue turned off: still running at %+.4f dB", night.duck_db);
		}
		/* (turned off: back at 0 dB within four seconds, its releases, and stopped) */
		{
			static float mixed[CHUNK * 2];

			night_enabled = FALSE;
			for (chunk = 0; chunk < 4 * SECOND / CHUNK; chunk++)
				mix(mixed, CHUNK, TRUE);
			CHECK(!night.running, "night turned off: still running at %+.4f, %+.4f, %+.4f, %+.4f dB",
				night.effects_db, night.dialogue_db, night.duck_db, night.chat_duck_db);
		}
		memset(&night, 0, sizeof(night));
		free(heard[0]);
		free(heard[1]);
		free(samples);
		free(speech);
		return 0;
	}
#endif
	/* obstruction and occlusion, as the Xbox recorded them: a voice of noise
	2 units ahead in a hall (the reverb on), its direct path's octave levels
	(the recording's impulse response, the direct sound's 9 ms) against the
	voice unobstructed, within 2 dB of the Xbox's at each, for obstruction
	alone (its LF ratio 0 and 0.5) and with occlusion. The Xbox muffles the
	reverb's send as the direct path for both: a voice obstructed by -1200
	(LF ratio 0) was recorded the same as one occluded by -1200, sample for
	sample; so the send of an obstructed voice is muffled as its direct path,
	and obstruction's LF ratio lowers the direct path alone (its recording
	4.5 dB louder than occlusion's, the reverb's part) */
	CASE("obstruction")
	{
		static const struct { const char *name; LONG obstruction; float ratio; LONG occlusion; double xbox[OCTAVES]; }
			cases[] = {
			{ "obstructed by -1200", -1200, 0.0f, 0, { -0.6, -0.3, -0.6, -0.9, -2.3, -5.6, -10.0, -15.7, -19.4 } },
			{ "obstructed by -1200, LF ratio 0.5", -1200, 0.5f, 0,
				{ -6.5, -6.1, -6.4, -6.4, -6.7, -8.0, -10.6, -15.2, -18.3 } },
			{ "obstructed by -4000", -4000, 0.0f, 0, { -4.2, -9.4, -14.8, -20.5, -26.2, -32.1, -37.7, -43.7, -47.5 } },
			{ "obstructed and occluded by -1500", -1500, 0.0f, -1500,
				{ -1.3, -2.7, -6.2, -10.8, -16.4, -22.2, -27.8, -33.8, -37.6 } },
		};
		unsigned long frames = 24000, band;
		short *samples = noise_samples(frames + 8192);
		float *left = malloc(frames * sizeof(float)), *room = malloc(frames * sizeof(float));
		double open_direct[OCTAVES], open_room[OCTAVES], direct[OCTAVES], send[OCTAVES];
		int which;

		hrtf_initialize();
		listener_reset();
		environment.lRoom = 0;
		environment.lRoomHF = 0;
		for (which = -1; which < (int)(sizeof(cases) / sizeof(cases[0])); which++)
		{
			DSI3DL2BUFFER source;
			struct sdl_stream *stream = voice_placed(samples, frames + 8192, 48000, 0.0f, 0.0f, 2.0f);

			memset(&source, 0, sizeof(source));
			if (which >= 0)
			{
				source.Obstruction.lHFLevel = cases[which].obstruction;
				source.Obstruction.flLFRatio = cases[which].ratio;
				source.Occlusion.lHFLevel = cases[which].occlusion;
			}
			IDirectSoundStream_SetI3DL2Source(&stream->object, &source, 0);
			stream->direct = stream->pending.direct;
			stream->direct_hf = stream->pending.direct_hf;
			stream->room = stream->pending.room;
			stream->room_hf = stream->pending.room_hf;
			render_with_send(stream, frames, left, room);
			voice_delete(stream);
			octave_levels(left, frames, 1, 0, which < 0 ? open_direct : direct);
			octave_levels(room, frames, 1, 0, which < 0 ? open_room : send);
			if (which < 0)
				continue;
			for (band = 0; band < OCTAVES; band++)
			{
				CHECK(fabs(direct[band] - open_direct[band] - cases[which].xbox[band]) < 2.0,
					"%s: the direct path at %.0f Hz %+.1f dB (the Xbox's %+.1f)", cases[which].name, octave_hertz[band],
					direct[band] - open_direct[band], cases[which].xbox[band]);
				/* (the send muffled as the direct path; not lowered by
				obstruction's LF ratio) */
				CHECK(fabs((send[band] - open_room[band]) - (direct[band] - open_direct[band]) +
					(cases[which].obstruction * cases[which].ratio / 100.0)) < 0.5,
					"%s: the room send at %.0f Hz %+.1f dB, the direct path %+.1f dB", cases[which].name, octave_hertz[band],
					send[band] - open_room[band], direct[band] - open_direct[band]);
			}
		}
		/* (obstructed and occluded alike, LF ratio 0) */
		{
			DSI3DL2BUFFER obstructed, occluded;
			struct sdl_stream *first = voice_placed(samples, 64, 48000, 0.0f, 0.0f, 2.0f);
			struct sdl_stream *second = voice_placed(samples, 64, 48000, 0.0f, 0.0f, 2.0f);

			memset(&obstructed, 0, sizeof(obstructed));
			memset(&occluded, 0, sizeof(occluded));
			obstructed.Obstruction.lHFLevel = -1200;
			occluded.Occlusion.lHFLevel = -1200;
			IDirectSoundStream_SetI3DL2Source(&first->object, &obstructed, 0);
			IDirectSoundStream_SetI3DL2Source(&second->object, &occluded, 0);
			CHECK(first->pending.direct == second->pending.direct && first->pending.direct_hf == second->pending.direct_hf &&
				first->pending.room == second->pending.room && first->pending.room_hf == second->pending.room_hf,
				"obstructed by -1200: %ld %ld, room %ld %ld; occluded: %ld %ld, room %ld %ld", first->pending.direct,
				first->pending.direct_hf, first->pending.room, first->pending.room_hf, second->pending.direct,
				second->pending.direct_hf, second->pending.room, second->pending.room_hf);
			voice_delete(first);
			voice_delete(second);
		}
		environment.lRoom = DSBVOLUME_MIN;
		free(left);
		free(room);
		free(samples);
		return 0;
	}
	/* the room send of a voice at the output's rate, as the reverb takes it
	(every other frame): a click sends a single pulse, as the Xbox's did.
	Recorded on an Xbox, the first reflection of a 48 kHz click in the cave
	(Room HF 0) was one pulse with nothing either side, and the cave's
	reverberation below 500 Hz was 4.1 dB louder than the mixer's (equal
	above 2 kHz), as was each room's by as much of the send's top octave
	as its Room HF low pass left: the resampler's low pass took the send's
	last 23 to 24 kHz out, which the reverb's frames fold onto its low end.
	Here the frames the reverb takes about the click add up to the click
	within 0.2 dB (they added up to 3.9 dB under it), and none but the
	click's is over 1% of it */
	CASE("room-send")
	{
		unsigned long frames = 4096, at = CHUNK + 1000, peak = 0, n;
		short *samples = calloc(frames + 8192, sizeof(short));
		float *left = malloc(frames * sizeof(float)), *room = malloc(frames * sizeof(float));
		double sum = 0.0, largest = 0.0;
		DSI3DL2BUFFER source;
		struct sdl_stream *stream;

		hrtf_initialize();
		listener_reset();
		environment.lRoom = 0;
		environment.lRoomHF = 0;
		samples[at] = 16384;
		stream = voice_placed(samples, frames + 8192, 48000, 0.0f, 0.0f, 2.0f);
		memset(&source, 0, sizeof(source));
		IDirectSoundStream_SetI3DL2Source(&stream->object, &source, 0);
		stream->direct = stream->pending.direct;
		stream->direct_hf = stream->pending.direct_hf;
		stream->room = stream->pending.room;
		stream->room_hf = stream->pending.room_hf;
		render_with_send(stream, frames, left, room);
		voice_delete(stream);
		for (n = 0; n < frames; n++)
			peak = fabsf(room[n]) > fabsf(room[peak]) ? n : peak;
		CHECK(room[peak] > 0.0f && peak > 64 && peak + 64 < frames, "the click's send at frame %lu, %g", peak,
			room[peak]);
		for (n = peak - 64; n <= peak + 64; n += 2)
		{
			sum += room[n];
			if (n != peak && fabs(room[n]) > largest)
				largest = fabs(room[n]);
		}
		CHECK(fabs(20.0 * log10(sum / room[peak])) < 0.2,
			"the reverb's frames about the click add up to %+.2f dB of it (the Xbox's: the click alone)",
			20.0 * log10(fabs(sum) / room[peak] + 1e-30));
		CHECK(largest < 0.01 * room[peak], "a frame the reverb takes beside the click at %.1f%% of it", 100.0 * largest /
			room[peak]);
		/* the source's Room HF does nothing (the test bed's ninth run: the
		cave's reverb of a voice at a Room and Room HF of -1204, as the game
		sets most of its 3D voices, 12 dB down at every frequency); the
		listener's and occlusion's still muffle the send */
		stream = voice_placed(samples, frames + 8192, 48000, 0.0f, 0.0f, 2.0f);
		source.lRoom = -1204;
		source.lRoomHF = -1204;
		IDirectSoundStream_SetI3DL2Source(&stream->object, &source, 0);
		CHECK(stream->pending.room == -1204 && stream->pending.room_hf == -1204,
			"a Room and Room HF of -1204 send at %ld and %ld mB at high frequencies (the Xbox's: -1204 at both)",
			(long)stream->pending.room, (long)stream->pending.room_hf);
		source.Occlusion.lHFLevel = -2000;
		source.Occlusion.flLFRatio = 0.2f;
		IDirectSoundStream_SetI3DL2Source(&stream->object, &source, 0);
		CHECK(stream->pending.room == -1604 && stream->pending.room_hf == -3204,
			"occluded by -2000 (LF ratio 0.2), the send at %ld and %ld mB (the Xbox's: -1604 and -3204)",
			(long)stream->pending.room, (long)stream->pending.room_hf);
		voice_delete(stream);
		environment.lRoom = DSBVOLUME_MIN;
		free(left);
		free(room);
		free(samples);
		return 0;
	}
	/* a voice's room send through the Xbox's resampler, as recorded (issue
	714's sixth run): the frames around its moment weighted by a sinc at the
	source's Nyquist rate, Hann windowed three frames each side, worked out
	here in double precision; never narrowed for a voice pitched up (44.1
	kHz at 1.5), so its images and aliases near 24 kHz, which the reverb
	folds onto its low end, are the Xbox's. Noise at 44.1 kHz at pitch 1,
	1.5 and 0.75, at 22.05 kHz, and at 48 kHz at 0.75, each at the same
	level */
	CASE("room-send-images")
	{
		static const struct { unsigned long rate, frequency; } voices[] = {
			{ 44100, 0 }, { 44100, 66150 }, { 44100, 33075 }, { 22050, 0 }, { 48000, 36000 },
		};
		unsigned long frames = 8192, source_frames = 32768, n;
		double *signal = noise(source_frames), *exact = malloc(source_frames * sizeof(double)), first_gain = 0.0;
		short *samples = malloc(source_frames * sizeof(short));
		float *left = malloc(frames * sizeof(float)), *room = malloc(frames * sizeof(float));

		quantize(signal, samples, exact, source_frames);
		hrtf_initialize();
		listener_reset();
		environment.lRoom = 0;
		environment.lRoomHF = 0;
		for (index = 0; index < sizeof(voices) / sizeof(voices[0]); index++)
		{
			double step = (double)(voices[index].frequency ? voices[index].frequency : voices[index].rate) / 48000.0;
			double along = 0.0, power = 0.0, rest = 0.0, gain;
			DSI3DL2BUFFER source;
			struct sdl_stream *stream = voice_placed(samples, source_frames, voices[index].rate, 0.0f, 0.0f, 2.0f);
			double *expected = malloc(frames * sizeof(double));

			stream->frequency = voices[index].frequency;
			memset(&source, 0, sizeof(source));
			IDirectSoundStream_SetI3DL2Source(&stream->object, &source, 0);
			stream->direct = stream->pending.direct;
			stream->direct_hf = stream->pending.direct_hf;
			stream->room = stream->pending.room;
			stream->room_hf = stream->pending.room_hf;
			render_with_send(stream, frames, left, room);
			voice_delete(stream);
			/* (render_with_send leaves out the first mix) */
			for (n = 0; n < frames; n++)
			{
				double time = (double)(CHUNK + n) * step, sum = 0.0;
				long center = (long)floor(time), k;

				for (k = center - 3; k <= center + 3; k++)
				{
					double distance = fabs(time - (double)k);

					if (k < 0 || distance >= 3.0)
						continue;
					sum += exact[k] * (distance == 0.0 ? 1.0 : sin(PI * distance) / (PI * distance) *
						(0.5 + 0.5 * cos(PI * distance / 3.0)));
				}
				expected[n] = sum;
				along += room[n] * sum;
				power += sum * sum;
			}
			gain = along / power;
			for (n = 0; n < frames; n++)
				rest += (room[n] - gain * expected[n]) * (room[n] - gain * expected[n]);
			CHECK(gain > 0.0 && 10.0 * log10(rest / (gain * gain * power) + 1e-30) < -80.0,
				"%lu Hz at %g: the room send differs from the Xbox's resampler by %.1f dB", voices[index].rate, step *
				48000.0 / voices[index].rate, 10.0 * log10(rest / (gain * gain * power) + 1e-30));
			if (!index)
				first_gain = gain;
			CHECK(fabs(20.0 * log10(gain / first_gain)) < 0.01, "%lu Hz at %g: the room send %+.3f dB from the first's",
				voices[index].rate, step * 48000.0 / voices[index].rate, 20.0 * log10(gain / first_gain));
			free(expected);
		}
		environment.lRoom = DSBVOLUME_MIN;
		free(left);
		free(room);
		free(samples);
		free(exact);
		free(signal);
		return 0;
	}
	/* the Xbox's quietest levels (voice_level), as recorded (issue 714's
	sixth run: a 2D voice stepped down from -40 dB): each step's level, and
	silence from -58 dB; louder never quieter; through the mixer a 2D voice,
	a 3D one through the HRTF and its room send silent under the floor, and
	audio.volume, which the Xbox did not have, under it, not in it */
	CASE("quiet-levels")
	{
		static const double recorded[][2] = {
			{ -40.0, -39.8 }, { -42.0, -42.1 }, { -44.0, -44.0 }, { -46.0, -45.4 }, { -48.0, -47.2 }, { -50.0, -49.4 },
			{ -52.0, -52.3 }, { -54.0, -56.7 }, { -56.0, -66.2 },
		};
		static const double silent[] = { -58.0, -60.0, -70.0, -80.0, -100.0 };
		unsigned long frames = 24000, n, hundredths;
		short *samples = malloc((frames + 4096) * 2 * sizeof(short));
		float *output = malloc(frames * 2 * sizeof(float)), *room = malloc(frames * sizeof(float));
		double amplitude[3], rest_db, previous = 0.0;
		int pass;

		for (index = 0; index < sizeof(recorded) / sizeof(recorded[0]); index++)
		{
			double level = voice_level((float)pow(10.0, recorded[index][0] / 20.0));

			CHECK(level > 0.0 && fabs(20.0 * log10(level) - recorded[index][1]) < 0.25,
				"%g dB plays at %+.2f dB (the Xbox's: %g)", recorded[index][0], level > 0.0 ? 20.0 * log10(level) :
				-999.0, recorded[index][1]);
		}
		for (index = 0; index < sizeof(silent) / sizeof(silent[0]); index++)
		{
			CHECK(voice_level((float)pow(10.0, silent[index] / 20.0)) == 0.0f, "%g dB is heard (the Xbox's: silent)",
				silent[index]);
		}
		for (hundredths = 6000; hundredths >= 2000; hundredths--)
		{
			double level = voice_level((float)pow(10.0, -(double)hundredths / 2000.0));

			CHECK(level >= previous, "-%.2f dB is quieter than -%.2f dB", hundredths / 100.0, (hundredths + 1) / 100.0);
			CHECK(previous <= 0.0 || hundredths > 5500 || 20.0 * log10(level / previous) < 0.1,
				"the level jumps %+.2f dB at -%.2f dB", 20.0 * log10(level / previous), hundredths / 100.0);
			CHECK(voice_level((float)-level) == -voice_level((float)level), "-%.2f dB's sign not kept",
				hundredths / 100.0);
			previous = level;
		}
		/* through the mixer: a 1 kHz tone as a 2D stereo voice at 0 dB, -54
		dB, and -40 dB under an audio.volume of -40 dB */
		for (n = 0; n < frames + 4096; n++)
			samples[2 * n] = samples[2 * n + 1] = (short)lround(16384.0 * sin(2.0 * PI * n / 48.0));
		for (pass = 0; pass < 3; pass++)
		{
			struct sdl_stream *stream = voice_new(samples, frames + 4096, 2, 48000, 0);

			stream->volume = pass == 1 ? (float)pow(10.0, -54.0 / 20.0) : pass == 2 ? 0.01f : 1.0f;
			master_volume = pass == 2 ? 0.01f : 1.0f;
			render(stream, output, frames, FALSE);
			tone_fit(output, CHUNK, frames, 1.0 / 48.0, &amplitude[pass], &rest_db);
			voice_delete(stream);
		}
		master_volume = 1.0f;
		CHECK(fabs(20.0 * log10(amplitude[1] / amplitude[0]) + 56.7) < 0.25 &&
			fabs(20.0 * log10(amplitude[2] / amplitude[0]) + 80.0) < 0.1,
			"a 2D voice at -54 dB plays at %+.2f dB (the Xbox's: -56.7), at -40 dB under an audio.volume of -40 dB "
			"at %+.2f dB", 20.0 * log10(amplitude[1] / amplitude[0] + 1e-30),
			20.0 * log10(amplitude[2] / amplitude[0] + 1e-30));
		/* a 3D voice through the HRTF 1 m ahead (each ear at -3 dB) at -52
		dB, at the level of a 2D voice of -46 dB (VOICE_LEVEL_3D: its volume
		and rolloff twice over); at -64 dB, sending to the room, silent */
		hrtf_initialize();
		listener_reset();
		environment.lRoom = 0;
		environment.lRoomHF = 0;
		hrtf_enabled = TRUE;
		{
			short *mono = noise_samples(frames + 4096);
			double power_db[2], expected;

			for (pass = 0; pass < 3; pass++)
			{
				DSI3DL2BUFFER source;
				struct sdl_stream *stream = voice_placed(mono, frames + 4096, 48000, 0.0f, 0.0f, 1.0f);

				memset(&source, 0, sizeof(source));
				IDirectSoundStream_SetI3DL2Source(&stream->object, &source, 0);
				stream->room = stream->pending.room;
				stream->room_hf = stream->pending.room_hf;
				stream->volume = (float)pow(10.0, (pass == 0 ? 0.0 : pass == 1 ? -52.0 : -64.0) / 20.0);
				render_with_send(stream, frames, output, room);
				if (pass < 2)
				{
					/* (render_with_send's left channel only) */
					power_db[pass] = ears_power(output, frames / 2);
				}
				for (n = 0; pass == 2 && n < frames; n++)
				{
					CHECK(output[n] == 0.0f && room[n] == 0.0f, "a 3D voice at -64 dB is heard at frame %lu (%g, "
						"room %g)", n, output[n], room[n]);
				}
				voice_delete(stream);
			}
			expected = 20.0 * log10(voice_level((float)(2.0 * pow(10.0, -52.0 / 20.0))) / 2.0);
			CHECK(fabs(power_db[1] - power_db[0] - expected) < 0.1 && expected > -52.0,
				"through the HRTF a voice at -52 dB plays at %+.2f dB (a 2D voice's of -46 dB, %+.2f)",
				power_db[1] - power_db[0], expected);
			free(mono);
		}
		hrtf_enabled = FALSE;
		environment.lRoom = DSBVOLUME_MIN;
		free(samples);
		free(output);
		free(room);
		return 0;
	}
	/* a 3D voice's quietest levels, as recorded (issue 714's seventh run: a
	voice 10 m away, -20 dB of rolloff, stepped down from -20 dB): those of
	its volume and rolloff together at twice their level, the pan's, the
	HRTF's and the room's gains after them; each step's level under its
	level at 0 dB, the same through the pan, the HRTF and to the room, and
	silent from -44 dB. Its room send twice its room level and rolloff
	(issue 792's eighth run: noise bursts in the cave, a room of -10 dB):
	-4 dB within its minimum distance, -10 dB 2 m away, 14 dB under that 10
	m away. With a direct level of -10 dB its direct path's steps are those
	of a voice 10 dB quieter (recorded 10 m away: -25 dB at -24.2, -27 at
	-26.6, -29 at -30.1, -31 at -36.0, silent from -33), its room send's
	those of the voice without it */
	CASE("quiet-levels-3d")
	{
		static const double recorded[][2] = {
			{ -20.0, -20.0 }, { -30.0, -30.0 }, { -32.0, -31.5 }, { -34.0, -33.2 }, { -36.0, -35.4 },
			{ -38.0, -38.3 }, { -40.0, -42.8 }, { -42.0, -52.1 },
		};
		static const double silent[] = { -44.0, -46.0, -50.0, -60.0 };
		static const float aheads[] = { 2.0f, 10.0f, 0.5f };
		static const double direct_recorded[][2] = { { -25.0, -24.2 }, { -27.0, -26.6 }, { -29.0, -30.1 },
			{ -31.0, -36.0 }, { -33.0, -999.0 }, { -35.0, -999.0 } };
		short samples[64] = { 0 };
		float reference[3][4] = { { 0 } };
		int pass, hrtf;

		hrtf_initialize();
		listener_reset();
		environment.lRoom = -1000;
		environment.lRoomHF = 0;
		environment.flRoomRolloffFactor = 0.0f;
		for (hrtf = 0; hrtf < 2; hrtf++)
		{
			hrtf_enabled = hrtf;
			for (pass = -1; pass < (int)(sizeof(recorded) / sizeof(recorded[0]) + sizeof(silent) / sizeof(silent[0]));
				pass++)
			{
				int heard = pass < (int)(sizeof(recorded) / sizeof(recorded[0]));
				double asked = pass < 0 ? 0.0 : heard ? recorded[pass][0] :
					silent[pass - sizeof(recorded) / sizeof(recorded[0])];
				unsigned long place;

				for (place = 0; place < 3; place++)
				{
					DSI3DL2BUFFER source;
					struct sdl_stream *stream = voice_placed(samples, 64, 48000, 0.0f, 0.0f, aheads[place]);
					float left, right, pair[2], room, direct_lowpass, room_lowpass, gains[4];
					BOOL hrtf_on;
					struct hrtf_parameters way;
					unsigned long kind;

					memset(&source, 0, sizeof(source));
					IDirectSoundStream_SetI3DL2Source(&stream->object, &source, 0);
					stream->room = stream->pending.room;
					stream->room_hf = stream->pending.room_hf;
					stream->volume = (float)pow(10.0, asked / 20.0);
					memset(&way, 0, sizeof(way));
					voice_gains(stream, &left, &right, pair, &room, &direct_lowpass, &room_lowpass, &hrtf_on, &way);
					gains[0] = left;
					gains[1] = right;
					gains[2] = room;
					gains[3] = hrtf_on ? way.gain : 0.0f;
					CHECK(!hrtf_on == !hrtf, "a 3D voice %s the HRTF", hrtf ? "not through" : "through");
					if (pass < 0)
					{
						memcpy(reference[place], gains, sizeof(gains));
						if (place == 0)
							CHECK(fabs(20.0 * log10(room) + 10.0) < 0.1, "2 m away its room send is at %+.2f dB "
								"(the Xbox's: -10, the room's -10, the rolloff's -6 and 6 over)", 20.0 * log10(room));
						else if (place == 1)
							CHECK(fabs(20.0 * log10(room / reference[0][2]) + 14.0) < 0.1,
								"10 m away its room send is %+.2f dB of 2 m away's (the Xbox's: -14.0)",
								20.0 * log10(room / reference[0][2]));
						else
							CHECK(fabs(20.0 * log10(room / reference[0][2]) - 6.0) < 0.1,
								"0.5 m away its room send is %+.2f dB of 2 m away's (the Xbox's: +6.0)",
								20.0 * log10(room / reference[0][2]));
					}
					for (kind = 0; pass >= 0 && place == 1 && kind < 4; kind++)
					{
						double level;

						if (reference[place][kind] == 0.0f)
							continue;
						level = gains[kind] / reference[place][kind];
						if (heard)
							CHECK(level > 0.0 && fabs(20.0 * log10(level) - recorded[pass][1]) < 0.4,
								"10 m away at %g dB its %s plays at %+.2f dB (the Xbox's: %g)", asked,
								kind == 0 ? "left" : kind == 1 ? "right" : kind == 2 ? "room send" : "HRTF's gain",
								level > 0.0 ? 20.0 * log10(level) : -999.0, recorded[pass][1]);
						else
							CHECK(level == 0.0, "10 m away at %g dB its %s is heard (the Xbox's: silent)", asked,
								kind == 0 ? "left" : kind == 1 ? "right" : kind == 2 ? "room send" : "HRTF's gain");
					}
					voice_delete(stream);
				}
			}
		}
		hrtf_enabled = FALSE;
		for (pass = -1; pass < (int)(sizeof(direct_recorded) / sizeof(direct_recorded[0])); pass++)
		{
			double asked = pass < 0 ? 0.0 : direct_recorded[pass][0];
			float gains[2][2];
			int direct;

			for (direct = 0; direct < 2; direct++)
			{
				DSI3DL2BUFFER source;
				struct sdl_stream *stream = voice_placed(samples, 64, 48000, 0.0f, 0.0f, 10.0f);
				float left, right, pair[2], room, direct_lowpass, room_lowpass;
				BOOL hrtf_on;
				struct hrtf_parameters way;

				memset(&source, 0, sizeof(source));
				source.lDirect = direct ? -1000 : 0;
				IDirectSoundStream_SetI3DL2Source(&stream->object, &source, 0);
				stream->direct = stream->pending.direct;
				stream->direct_hf = stream->pending.direct_hf;
				stream->room = stream->pending.room;
				stream->room_hf = stream->pending.room_hf;
				stream->volume = (float)pow(10.0, asked / 20.0);
				voice_gains(stream, &left, &right, pair, &room, &direct_lowpass, &room_lowpass, &hrtf_on, &way);
				gains[direct][0] = left;
				gains[direct][1] = room;
				voice_delete(stream);
			}
			if (pass < 0)
			{
				memcpy(reference[0], gains[1], sizeof(gains[1]));
				continue;
			}
			{
				double level = gains[1][0] / reference[0][0];

				if (direct_recorded[pass][1] > -900.0)
					CHECK(level > 0.0 && fabs(20.0 * log10(level) - direct_recorded[pass][1]) < 0.5,
						"10 m away, its direct level -10 dB, at %g dB its direct path plays at %+.2f dB (the Xbox's: "
						"%g)", asked, level > 0.0 ? 20.0 * log10(level) : -999.0, direct_recorded[pass][1]);
				else
					CHECK(level < 0.001, "10 m away, its direct level -10 dB, at %g dB its direct path plays at %+.1f "
						"dB (the Xbox's: silent, under the recording's noise 60 dB down)", asked,
						20.0 * log10(level + 1e-30));
				CHECK(gains[1][1] > 0.0f && fabs(gains[1][1] / gains[0][1] - 1.0) < 1.0e-4, "10 m away, its direct "
					"level -10 dB, at %g dB its room send is %+.2f dB of the voice's without it (the Xbox's: the same)",
					asked, 20.0 * log10(gains[1][1] / gains[0][1] + 1e-30));
			}
		}
		environment.lRoom = DSBVOLUME_MIN;
		return 0;
	}
	/* audio.channels and the device's channels: "auto" is 5.1 on six or
	more, stereo on fewer and when the device cannot say; "5.1" and "stereo"
	whatever the device; anything else stereo */
	CASE("channels")
	{
		static const struct { const char *setting; int device_channels; unsigned long expected; } cases[] = {
			{ "auto", 6, 6 }, { "auto", 8, 6 }, { "auto", 2, 2 }, { "auto", 1, 2 }, { "auto", 4, 2 },
			{ "auto", 5, 2 }, { "auto", 0, 2 }, { "stereo", 6, 2 }, { "stereo", 8, 2 }, { "5.1", 2, 6 },
			{ "5.1", 0, 6 }, { "7.1", 8, 2 }, { "", 6, 2 },
		};

		for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++)
		{
			unsigned long chosen = output_channels_choose(cases[index].setting, cases[index].device_channels);

			CHECK(chosen == cases[index].expected, "audio.channels \"%s\" on a device of %d channels: %lu, not %lu",
				cases[index].setting, cases[index].device_channels, chosen, cases[index].expected);
		}
		return 0;
	}
	/* audio.speaker_render "panned" on 5.1 and 7.1: audio.channels' choice
	with it; the panner's power 1 all round, above and below, the LFE and any
	channel past the layout silent, every speaker reaching its whole gain (to
	1%: the least spread's) for a voice at it, straight up or down the even
	field (its energy vector nothing), the least spread 15 degrees */
	CASE("speaker-pan")
	{
		static const struct { const char *setting; int device_channels; BOOL panned; unsigned long expected; } choices[] = {
			{ "7.1", 8, TRUE, 8 }, { "7.1", 2, TRUE, 8 }, { "7.1", 8, FALSE, 6 }, { "auto", 8, TRUE, 8 },
			{ "auto", 8, FALSE, 6 }, { "auto", 6, TRUE, 6 }, { "5.1", 8, TRUE, 6 }, { "stereo", 8, TRUE, 2 },
			{ "auto", 2, TRUE, 2 }, { "", 8, TRUE, 2 },
		};
		unsigned long layout;

		for (index = 0; index < sizeof(choices) / sizeof(choices[0]); index++)
		{
			unsigned long chosen = output_channels_choose_render(choices[index].setting, choices[index].device_channels,
				choices[index].panned);

			CHECK(chosen == choices[index].expected, "audio.channels \"%s\" on %d channels (%s): %lu, not %lu",
				choices[index].setting, choices[index].device_channels, choices[index].panned ? "panned" : "xbox", chosen,
				choices[index].expected);
		}
		for (layout = 6; layout <= 8; layout += 2)
		{
			const float *azimuths = speaker_layout_mixed(layout)->azimuth;
			float most[MAXIMUM_OUTPUT_CHANNELS] = { 0 }, gains[MAXIMUM_OUTPUT_CHANNELS];
			unsigned long speaker;
			int azimuth, elevation;

			speaker_layout_set(layout);
			CHECK(fabsf(speaker_layout.minimum_spread - 15.0f) < 1.0e-4f, "the least spread on %lu: %g", layout,
				speaker_layout.minimum_spread);
			for (elevation = -90; elevation <= 90; elevation += 15)
			{
				for (azimuth = -180; azimuth < 180; azimuth++)
				{
					double a = azimuth * PI / 180.0, e = elevation * PI / 180.0, power = 0.0, x = 0.0, z = 0.0;

					speaker_pan((float)(sin(a) * cos(e)), (float)sin(e), (float)(cos(a) * cos(e)), 0.0f, gains);
					for (speaker = 0; speaker < MAXIMUM_OUTPUT_CHANNELS; speaker++)
					{
						BOOL heard = speaker < layout && speaker != SPEAKER_LFE;

						CHECK(gains[speaker] >= 0.0f && (heard || gains[speaker] == 0.0f),
							"on %lu at %d degrees, %d up: speaker %lu at %g", layout, azimuth, elevation, speaker,
							gains[speaker]);
						power += (double)gains[speaker] * gains[speaker];
						if (heard)
						{
							x += (double)gains[speaker] * gains[speaker] * sin(azimuths[speaker] * PI / 180.0);
							z += (double)gains[speaker] * gains[speaker] * cos(azimuths[speaker] * PI / 180.0);
						}
						if (!elevation && gains[speaker] > most[speaker])
							most[speaker] = gains[speaker];
					}
					CHECK(fabs(power - 1.0) < 1.0e-5, "on %lu at %d degrees, %d up: the power %.7f", layout, azimuth,
						elevation, power);
					CHECK(abs(elevation) != 90 || sqrt(x * x + z * z) < 1.0e-4,
						"on %lu straight %s: the energy vector %g", layout, elevation > 0 ? "up" : "down", sqrt(x * x + z * z));
				}
			}
			for (speaker = 0; speaker < layout; speaker++)
			{
				CHECK(speaker == SPEAKER_LFE || most[speaker] > 0.99f, "on %lu speaker %lu at most %g", layout, speaker,
					most[speaker]);
			}
		}
		speaker_layout_set(0);
		return 0;
	}
	/* "speaker-pan-dump": the panner's gains on 5.1 and 7.1 round and above
	and below at three spreads, as text (layout azimuth elevation spread then
	the gains), for the offline reference (speaker3d_sweep.py) to check */
	CASE("speaker-pan-dump")
	{
		static const int elevations[] = { -60, -20, 0, 30, 75 };
		static const float spreads[] = { 0.0f, 40.0f, 120.0f };
		unsigned long layout, speaker;
		float gains[MAXIMUM_OUTPUT_CHANNELS];
		int azimuth, e, s;

		for (layout = 6; layout <= 8; layout += 2)
		{
			speaker_layout_set(layout);
			for (e = 0; e < 5; e++)
			{
				for (s = 0; s < 3; s++)
				{
					for (azimuth = -180; azimuth < 180; azimuth += 7)
					{
						double a = azimuth * PI / 180.0, el = elevations[e] * PI / 180.0;

						speaker_pan((float)(sin(a) * cos(el)), (float)sin(el), (float)(cos(a) * cos(el)), spreads[s], gains);
						printf("%lu %d %d %g", layout, azimuth, elevations[e], spreads[s]);
						for (speaker = 0; speaker < layout; speaker++)
							printf(" %.7f", gains[speaker]);
						printf("\n");
					}
				}
			}
		}
		speaker_layout_set(0);
		return 0;
	}
	/* panned 7.1 through the mixer: a mono 3D voice of noise 2 units away
	at each speaker loudest from it (by 15 dB: the least spread), never the
	LFE; nearer than its minimum distance wider (the front pair louder
	against the center); behind from the back pair alike; and a 2D voice's
	5.1 mix bins heard from their 5.1 directions, the back left's 110
	degrees from the back left and the side left alone */
	CASE("surround-71")
	{
		static const struct { float right, ahead; unsigned long loudest; } places[] = {
			{ 0.0f, 2.0f, 2 }, { -1.0f, 1.732f, 0 }, { 1.0f, 1.732f, 1 }, { -2.0f, 0.0f, 6 }, { 2.0f, 0.0f, 7 },
			{ -1.0f, -1.732f, 4 }, { 1.0f, -1.732f, 5 },
		};
		unsigned long frames = 4800, speaker;
		short *samples = noise_samples(frames + 8192);
		double energy_db[MAXIMUM_OUTPUT_CHANNELS], far_front;
		struct sdl_stream *stream;

		hrtf_initialize();
		listener_reset();
		hrtf_enabled = FALSE;
		speaker_panned = TRUE;
		speaker_layout_set(8);
		surround_channels = 8;
		for (index = 0; index < sizeof(places) / sizeof(places[0]); index++)
		{
			stream = voice_placed(samples, frames + 8192, 48000, places[index].right, 0.0f, places[index].ahead);
			render_surround(stream, frames, energy_db, NULL);
			voice_delete(stream);
			CHECK(energy_db[SPEAKER_LFE] == -400.0, "a 3D voice on 7.1: the LFE at %.2f dB", energy_db[SPEAKER_LFE]);
			for (speaker = 0; speaker < 8; speaker++)
			{
				CHECK(speaker == places[index].loudest || energy_db[speaker] < energy_db[places[index].loudest] - 15.0,
					"a 3D voice at %g right, %g ahead on 7.1: speaker %lu at %.2f dB, speaker %lu at %.2f dB",
					places[index].right, places[index].ahead, speaker, energy_db[speaker], places[index].loudest,
					energy_db[places[index].loudest]);
			}
		}
		/* (near: ahead at a fifth of the minimum distance) */
		stream = voice_placed(samples, frames + 8192, 48000, 0.0f, 0.0f, 2.0f);
		render_surround(stream, frames, energy_db, NULL);
		voice_delete(stream);
		far_front = energy_db[0] - energy_db[2];
		stream = voice_placed(samples, frames + 8192, 48000, 0.0f, 0.0f, 0.2f);
		render_surround(stream, frames, energy_db, NULL);
		voice_delete(stream);
		CHECK(energy_db[0] - energy_db[2] > far_front + 6.0 && fabs(energy_db[0] - energy_db[1]) < 0.5 &&
			energy_db[4] > -400.0, "a near 3D voice on 7.1: the front left against the center %.2f dB (far: %.2f dB), "
			"the back left %.2f dB", energy_db[0] - energy_db[2], far_front, energy_db[4]);
		/* (a 2D voice: its mix bins) */
		{
			static const struct { unsigned long bin; unsigned long heard[2]; } beds[] = {
				{ 0, { 0, 0 } }, { 1, { 1, 1 } }, { 2, { 2, 2 } }, { 3, { 3, 3 } }, { 4, { 6, 4 } }, { 5, { 7, 5 } },
			};

			for (index = 0; index < sizeof(beds) / sizeof(beds[0]); index++)
			{
				stream = voice_new(samples, frames + 8192, 1, 48000, 0);
				stream->mix_left = stream->mix_right = 0.0f;
				memset(stream->surround_bins, 0, sizeof(stream->surround_bins));
				stream->surround_bins[0][beds[index].bin] = 1.0f;
				render_surround(stream, frames, energy_db, NULL);
				voice_delete(stream);
				for (speaker = 0; speaker < 8; speaker++)
				{
					BOOL heard = speaker == beds[index].heard[0] || speaker == beds[index].heard[1];

					CHECK(heard ? energy_db[speaker] > -400.0 : energy_db[speaker] == -400.0,
						"a 2D voice to bin %lu on 7.1: speaker %lu at %.2f dB", beds[index].bin, speaker, energy_db[speaker]);
				}
				CHECK(energy_db[beds[index].heard[0]] >= energy_db[beds[index].heard[1]],
					"a 2D voice to bin %lu on 7.1: speaker %lu at %.2f dB, speaker %lu at %.2f dB", beds[index].bin,
					beds[index].heard[0], energy_db[beds[index].heard[0]], beds[index].heard[1],
					energy_db[beds[index].heard[1]]);
			}
		}
		surround_channels = 6;
		speaker_panned = FALSE;
		speaker_layout_set(0);
		output_channels = 2;
		free(samples);
		return 0;
	}
	/* audio.crossover_hz (bass management, panned 7.1 at 80 Hz): a sine
	to a main speaker, after a second, heard flat with the LFE's share 10
	dB up (to 0.05 dB from 30 Hz to 1 kHz), each half 6 dB down at the
	crossover, the LFE 40 dB down at 1 kHz, the other mains silent; off, or
	not panned, nothing changed; the setting held to 40 to 200 Hz */
	CASE("crossover")
	{
		static const double hertz[] = { 30.0, 40.0, 60.0, 80.0, 100.0, 150.0, 200.0, 400.0, 1000.0 };
		static const unsigned long mains[] = { 0, 2, 6, 5 };
		unsigned long frames = 48000, settle = 24000, frame, channel, m;
		float *output = malloc(frames * 8 * sizeof(float)), *copy = malloc(frames * 8 * sizeof(float));

		output_channels = 8;
		speaker_panned = TRUE;
		speaker_layout_set(8);
		crossover_set(10.0);
		CHECK(crossover.hz == CROSSOVER_LOWEST, "a crossover of 10 Hz: %g", crossover.hz);
		crossover_set(500.0);
		CHECK(crossover.hz == CROSSOVER_HIGHEST, "a crossover of 500 Hz: %g", crossover.hz);
		for (m = 0; m < sizeof(mains) / sizeof(mains[0]); m++)
		{
			for (index = 0; index < sizeof(hertz) / sizeof(hertz[0]); index++)
			{
				double in = 0.0, heard = 0.0, main = 0.0, low = 0.0, others = 0.0;

				memset(output, 0, frames * 8 * sizeof(float));
				for (frame = 0; frame < frames; frame++)
					output[frame * 8 + mains[m]] = (float)(0.5 * sin(2.0 * PI * hertz[index] * frame / OUTPUT_RATE));
				memcpy(copy, output, frames * 8 * sizeof(float));
				crossover_set(80.0);
				for (frame = 0; frame < frames; frame += 480)
					bass_manage(output + frame * 8, 480);
				for (frame = settle; frame < frames; frame++)
				{
					double x = copy[frame * 8 + mains[m]], y = output[frame * 8 + mains[m]];
					double lfe = output[frame * 8 + SPEAKER_LFE] / 0.31622776601683794; /* (-10 dB, ITU-R BS.775) */

					in += x * x;
					heard += (y + lfe) * (y + lfe);
					main += y * y;
					low += lfe * lfe;
					for (channel = 0; channel < 8; channel++)
					{
						if (channel != mains[m] && channel != SPEAKER_LFE)
							others += (double)output[frame * 8 + channel] * output[frame * 8 + channel];
					}
				}
				CHECK(fabs(10.0 * log10(heard / in)) < 0.05 && others == 0.0,
					"bass managed at 80 Hz, %g Hz to speaker %lu: heard %.3f dB, the others %g", hertz[index], mains[m],
					10.0 * log10(heard / in), others);
				CHECK(hertz[index] != 80.0 || (fabs(10.0 * log10(main / in) + 6.02) < 0.1 &&
					fabs(10.0 * log10(low / in) + 6.02) < 0.1), "at the crossover: the main %.2f dB, the LFE %.2f dB",
					10.0 * log10(main / in), 10.0 * log10(low / in));
				CHECK(hertz[index] != 1000.0 || 10.0 * log10(low / in) < -40.0, "at 1 kHz the LFE %.2f dB",
					10.0 * log10(low / in));
			}
		}
		/* (off, and not panned: nothing changed) */
		for (m = 0; m < 2; m++)
		{
			for (frame = 0; frame < frames * 8; frame++)
				output[frame] = (float)sin(0.001 * frame);
			memcpy(copy, output, frames * 8 * sizeof(float));
			crossover_set(m ? 80.0 : 0.0);
			speaker_panned = !m ? TRUE : FALSE;
			bass_manage(output, frames);
			CHECK(!memcmp(output, copy, frames * 8 * sizeof(float)), "bass managed %s", m ? "not panned" : "off");
		}
		crossover_set(0.0);
		speaker_panned = FALSE;
		speaker_layout_set(0);
		output_channels = 2;
		free(output);
		free(copy);
		return 0;
	}
	/* audio.channels "2.1": the layouts as data (2.1 three channels, the
LFE the third, stereo mixed; "auto" never 2.1); the stereo mix split at 80
Hz, a sine on one speaker heard flat with the subwoofer's share 10 dB up
(to 0.05 dB), the other speaker silent, the subwoofer 6 dB down at 80 Hz,
all but whole at 30 and 40 dB down at 1 kHz;
both speakers at full scale with the same 40 Hz bass, the subwoofer under
-3 dBFS (LFE_IN_BAND * 2 and the crossover's overshoot) */
	CASE("subwoofer")
	{
		static const double hertz[] = { 30.0, 80.0, 200.0, 1000.0 };
		unsigned long frames = 48000, settle = 24000, frame, side;
		float *stereo = malloc(frames * 2 * sizeof(float)), *wide = malloc(frames * 3 * sizeof(float));
		const struct speaker_layout_data *layout = speaker_layout_named("2.1");
		double most = 0.0;

		CHECK(layout && layout->channels == 3 && layout->mixed == 2 && layout->lfe == 2, "the 2.1 layout");
		CHECK(speaker_layout_named("5.1")->channels == 6 && speaker_layout_named("7.1")->lfe == SPEAKER_LFE &&
			!speaker_layout_named("auto") && !speaker_layout_named("9.1.6"), "the layouts' table");
		CHECK(subwoofer_chosen("2.1") && !subwoofer_chosen("auto") && !subwoofer_chosen("stereo") && !subwoofer_chosen(NULL),
			"2.1 only when asked for");
		CHECK(output_channels_choose("2.1", 3) == 2, "2.1 mixes stereo: %lu", output_channels_choose("2.1", 3));
		subwoofer = TRUE;
		CHECK(stream_channels() == 3 && !strcmp(output_described(), "stereo with a subwoofer (2.1)"),
			"the device's channels on 2.1: %lu (%s)", stream_channels(), output_described());
		subwoofer = FALSE;
		CHECK(stream_channels() == 2 && !strcmp(output_described(), "stereo"), "stereo: %lu", stream_channels());
		for (side = 0; side < 2; side++)
		{
			for (index = 0; index < sizeof(hertz) / sizeof(hertz[0]); index++)
			{
				double in = 0.0, heard = 0.0, low = 0.0, other = 0.0;

				memset(stereo, 0, frames * 2 * sizeof(float));
				for (frame = 0; frame < frames; frame++)
					stereo[frame * 2 + side] = (float)(0.5 * sin(2.0 * PI * hertz[index] * frame / OUTPUT_RATE));
				crossover_set(80.0);
				for (frame = 0; frame < frames; frame += 480)
					subwoofer_split(stereo + frame * 2, wide + frame * 3, 480);
				for (frame = settle; frame < frames; frame++)
				{
					double x = stereo[frame * 2 + side], y = wide[frame * 3 + side];
					double lfe = wide[frame * 3 + 2] / 0.31622776601683794; /* (-10 dB, ITU-R BS.775) */

					in += x * x;
					heard += (y + lfe) * (y + lfe);
					low += lfe * lfe;
					other += (double)wide[frame * 3 + 1 - side] * wide[frame * 3 + 1 - side];
				}
				CHECK(fabs(10.0 * log10(heard / in)) < 0.05 && other == 0.0, "2.1 at 80 Hz, %g Hz on speaker %lu: heard "
					"%.3f dB, the other %g", hertz[index], side, 10.0 * log10(heard / in), other);
				CHECK(hertz[index] != 1000.0 || 10.0 * log10(low / in) < -40.0, "2.1 at 1 kHz: the subwoofer %.2f dB",
					10.0 * log10(low / in));
				CHECK(hertz[index] != 80.0 || fabs(10.0 * log10(low / in) + 6.02) < 0.1, "2.1 at the crossover: the "
					"subwoofer %.2f dB", 10.0 * log10(low / in));
				CHECK(hertz[index] != 30.0 || 10.0 * log10(low / in) > -0.5, "2.1 at 30 Hz: the subwoofer %.2f dB",
					10.0 * log10(low / in));
			}
		}
		for (frame = 0; frame < frames; frame++)
			stereo[frame * 2] = stereo[frame * 2 + 1] = (float)sin(2.0 * PI * 40.0 * frame / OUTPUT_RATE);
		crossover_set(80.0);
		for (frame = 0; frame < frames; frame += 480)
			subwoofer_split(stereo + frame * 2, wide + frame * 3, 480);
		for (frame = 0; frame < frames; frame++)
			most = fabs(wide[frame * 3 + 2]) > most ? fabs(wide[frame * 3 + 2]) : most;
		CHECK(most < LFE_CEILING, "2.1, both speakers' full-scale bass: the subwoofer at %.2f dBFS", 20.0 * log10(most));
		/* (with no crossover the subwoofer is silent: stereo as it was) */
		crossover_set(0.0);
		subwoofer_split(stereo, wide, frames);
		for (frame = 0, most = 0.0; frame < frames; frame++)
			most += fabs(wide[frame * 3 + 2]) + fabs(wide[frame * 3] - stereo[frame * 2]);
		CHECK(most == 0.0, "2.1 with no crossover: %g", most);
		free(stereo);
		free(wide);
		return 0;
	}
	/* audio.crossover_hz on panned 7.1: every main at -1 dBFS with the same
40 Hz bass, the LFE (+5 dBFS unlimited) held to LFE_CEILING within 5% once
the attack is over, the mains as without the limiter, and the master
limiter left nothing to do on the LFE */
	CASE("lfe-limit")
	{
		unsigned long frames = 48000, frame, channel;
		float *output = malloc(frames * 8 * sizeof(float)), *copy = malloc(frames * 8 * sizeof(float));
		double most = 0.0, unlimited = 0.0, mains = 0.0;

		output_channels = 8;
		speaker_panned = TRUE;
		speaker_layout_set(8);
		for (frame = 0; frame < frames; frame++)
		{
			for (channel = 0; channel < 8; channel++)
				output[frame * 8 + channel] = channel == SPEAKER_LFE ? 0.0f :
					(float)(0.891 * sin(2.0 * PI * 40.0 * frame / OUTPUT_RATE));
		}
		memcpy(copy, output, frames * 8 * sizeof(float));
		crossover_set(80.0);
		bass_redirect(copy, frames, 8, SPEAKER_LFE);
		crossover_set(80.0);
		for (frame = 0; frame < frames; frame += 480)
			bass_manage(output + frame * 8, 480);
		for (frame = 0; frame < frames; frame++)
		{
			if (frame >= 4800)
				most = fabs(output[frame * 8 + SPEAKER_LFE]) > most ? fabs(output[frame * 8 + SPEAKER_LFE]) : most;
			unlimited = fabs(copy[frame * 8 + SPEAKER_LFE]) > unlimited ? fabs(copy[frame * 8 + SPEAKER_LFE]) : unlimited;
			for (channel = 0; channel < 8; channel++)
			{
				if (channel != SPEAKER_LFE)
					mains += fabs(output[frame * 8 + channel] - copy[frame * 8 + channel]);
			}
		}
		CHECK(unlimited > 1.7 && most <= LFE_CEILING * 1.05 && most > LFE_CEILING * 0.9 && mains == 0.0,
			"the LFE limited: %.2f dBFS (unlimited %.2f), the mains changed by %g", 20.0 * log10(most),
			20.0 * log10(unlimited), mains);
		crossover_set(0.0);
		speaker_panned = FALSE;
		speaker_layout_set(0);
		output_channels = 2;
		free(output);
		free(copy);
		return 0;
	}
	/* a 3D voice on 5.1 as the Xbox's AC-3, recorded: from the
	front pair and the back pair, never the center or the LFE, its power
	split between them by its direction as measured, through the HRTF and
	panned alike; the same sound on both pairs, the near side the louder to
	the side, a sound behind the sound ahead mirrored. 2D voices by the mix
	bins the game gives them on AC-3, and a voice the center, a back or the
	LFE alone plays from it */
	CASE("surround")
	{
		/* through the mixer: a mono 3D voice of noise 2 units away, as the
		Xbox recordings' sweeps were, around and above and below; the back
		pair's share of the power the recordings' (their AC-3 decoded), to
		the third place */
		{
			static const struct { double azimuth, elevation, back; } xbox[] = {
				{ 0, 0, 0.000 }, { 30, 0, 0.000 }, { 60, 0, 0.212 }, { 90, 0, 0.500 }, { 120, 0, 0.789 },
				{ 150, 0, 1.000 }, { 180, 0, 1.000 }, { 210, 0, 1.000 }, { 240, 0, 0.788 }, { 270, 0, 0.500 },
				{ 300, 0, 0.211 }, { 330, 0, 0.000 }, { 45, -40, 0.211 }, { 135, -40, 0.791 }, { 45, 40, 0.209 },
				{ 135, 40, 0.791 },
			};
			unsigned long frames = 24000;
			short *samples = noise_samples(frames + 8192);
			double ahead_db[2][MAXIMUM_OUTPUT_CHANNELS], behind_db[2][MAXIMUM_OUTPUT_CHANNELS];
			int through;

			hrtf_initialize();
			listener_reset();
			for (through = 0; through < 2; through++)
			{
				hrtf_enabled = through;
				for (index = 0; index < sizeof(xbox) / sizeof(xbox[0]); index++)
				{
					double azimuth = xbox[index].azimuth * PI / 180.0, elevation = xbox[index].elevation * PI / 180.0;
					double energy_db[MAXIMUM_OUTPUT_CHANNELS], front, back, share;
					struct sdl_stream *stream = voice_placed(samples, frames + 8192, 48000,
						(float)(2.0 * sin(azimuth) * cos(elevation)), (float)(2.0 * sin(elevation)),
						(float)(2.0 * cos(azimuth) * cos(elevation)));

					render_surround(stream, frames, energy_db, NULL);
					voice_delete(stream);
					front = pow(10.0, energy_db[0] / 10.0) + pow(10.0, energy_db[1] / 10.0);
					back = pow(10.0, energy_db[4] / 10.0) + pow(10.0, energy_db[5] / 10.0);
					share = back / (front + back);
					CHECK(energy_db[2] == -400.0 && energy_db[3] == -400.0 && fabs(share - xbox[index].back) < 0.005,
						"%s, a 3D voice at %.0f degrees, %+.0f up on 5.1: the back pair's share %.3f (the Xbox's %.3f), "
						"the center %.1f dB, the LFE %.1f dB", through ? "through the HRTF" : "panned",
						xbox[index].azimuth, xbox[index].elevation, share, xbox[index].back, energy_db[2], energy_db[3]);
					/* (the pairs the same sound: the speakers as far apart in
					each, the near one the louder to the side; through the HRTF
					by more than the pan's) */
					if (xbox[index].back > 0.0 && xbox[index].back < 1.0)
					{
						double front_apart = energy_db[1] - energy_db[0], back_apart = energy_db[5] - energy_db[4];

						CHECK(fabs(front_apart - back_apart) < 0.05 &&
							(xbox[index].azimuth < 180.0 ? front_apart : -front_apart) > (through ? 3.0 : 1.0),
							"%s, a 3D voice at %.0f degrees, %+.0f up on 5.1: the front pair %+.2f dB apart, the back "
							"pair %+.2f dB", through ? "through the HRTF" : "panned", xbox[index].azimuth,
							xbox[index].elevation, front_apart, back_apart);
					}
					if (xbox[index].azimuth == 0.0 && xbox[index].elevation == 0.0)
						memcpy(ahead_db[through], energy_db, sizeof(energy_db));
					if (xbox[index].azimuth == 180.0)
						memcpy(behind_db[through], energy_db, sizeof(energy_db));
				}
				/* a sound behind from the back pair as a sound ahead from the
				front pair: the same direction mirrored, not duller (the
				HRTF's behind) */
				CHECK(fabs(ahead_db[through][0] - ahead_db[through][1]) < 0.05 &&
					fabs(behind_db[through][4] - behind_db[through][5]) < 0.05 &&
					fabs(behind_db[through][4] - ahead_db[through][0]) < 0.05,
					"%s on 5.1: ahead the front pair at %.2f and %.2f dB, behind the back pair at %.2f and %.2f dB",
					through ? "through the HRTF" : "panned", ahead_db[through][0], ahead_db[through][1],
					behind_db[through][4], behind_db[through][5]);
			}
			hrtf_enabled = FALSE;
			free(samples);
		}
		/* 2D voices: one at full volume to the center alone, a back alone or
		the LFE alone plays from that speaker alone, at its level (a voice
		whose left and right gains are 0 was skipped) */
		{
			static const unsigned long alone[] = { 2, 4, 5, 3 };
			unsigned long frames = 24000, speaker;
			short *samples = noise_samples(frames + 8192);
			double energy_db[MAXIMUM_OUTPUT_CHANNELS], reference_db[MAXIMUM_OUTPUT_CHANNELS];
			struct sdl_stream *stream;

			stream = voice_new(samples, frames + 8192, 1, 48000, 0);
			memset(stream->surround_bins, 0, sizeof(stream->surround_bins));
			stream->surround_bins[0][0] = 1.0f;
			render_surround(stream, frames, reference_db, NULL);
			voice_delete(stream);
			for (index = 0; index < sizeof(alone) / sizeof(alone[0]); index++)
			{
				stream = voice_new(samples, frames + 8192, 1, 48000, 0);
				stream->mix_left = stream->mix_right = 0.0f;
				memset(stream->surround_bins, 0, sizeof(stream->surround_bins));
				stream->surround_bins[0][alone[index]] = 1.0f;
				render_surround(stream, frames, energy_db, NULL);
				voice_delete(stream);
				for (speaker = 0; speaker < 6; speaker++)
				{
					CHECK(speaker == alone[index] ? fabs(energy_db[speaker] - reference_db[0]) < 0.01 :
						energy_db[speaker] == -400.0, "a 2D voice to channel %lu alone on 5.1: channel %lu at %.2f dB "
						"(the front left's alone %.2f dB)", alone[index], speaker, energy_db[speaker], reference_db[0]);
				}
			}
			free(samples);
		}
		output_channels = 6;
		/* a mono 2D voice at half to the front three; a stereo one's left
		whole to the front left and at half to the back left, its right
		likewise; none to the center or the LFE */
		{
			unsigned long frames = 4800, count = 4096, n;
			short *samples = malloc(frames * 2 * sizeof(short));
			float *output = calloc(count * MAXIMUM_OUTPUT_CHANNELS, sizeof(float));
			static float send[4096];
			float surround[2][MAXIMUM_OUTPUT_CHANNELS];
			struct sdl_stream *stream;

			for (n = 0; n < frames * 2; n++)
				samples[n] = (short)(n & 1 ? -8000 : 8000);
			stream = voice_new(samples, frames, 1, 48000, 0);
			memset(stream->surround_bins, 0, sizeof(stream->surround_bins));
			stream->surround_bins[0][0] = stream->surround_bins[0][1] = stream->surround_bins[0][2] = 0.5f;
			voice_surround_gains(stream, 1.0f, 1.0f, NULL, surround);
			CHECK(surround[0][0] == 0.5f && surround[0][1] == 0.5f && surround[0][2] == 0.5f && surround[0][3] == 0.0f &&
				surround[0][4] == 0.0f && surround[0][5] == 0.0f, "a mono 2D voice: %g %g %g %g %g %g", surround[0][0],
				surround[0][1], surround[0][2], surround[0][3], surround[0][4], surround[0][5]);
			voice_delete(stream);
			stream = voice_new(samples, frames, 2, 48000, 0);
			memset(stream->surround_bins, 0, sizeof(stream->surround_bins));
			stream->surround_bins[0][0] = 1.0f;
			stream->surround_bins[1][1] = 1.0f;
			stream->surround_bins[0][4] = 0.5f;
			stream->surround_bins[1][5] = 0.5f;
			mix_voice(stream, output, send, count);
			/* (the left +8000, the right -8000: each speaker its side's sign) */
			n = 2048 * 6;
			CHECK(output[n] > 0.2f && output[n + 1] < -0.2f && fabsf(output[n + 4] - 0.5f * output[n]) < 1.0e-3f &&
				fabsf(output[n + 5] - 0.5f * output[n + 1]) < 1.0e-3f && output[n + 2] == 0.0f && output[n + 3] == 0.0f,
				"a stereo 2D voice on 5.1: %f %f %f %f %f %f", output[n], output[n + 1], output[n + 2], output[n + 3],
				output[n + 4], output[n + 5]);
			voice_delete(stream);
			free(output);
			free(samples);
		}
		output_channels = 2;
		return 0;
	}
	/* the LFE on 5.1, through the whole mix: a 2D voice to the LFE alone,
	a sine at each frequency, its level from the LFE against its level
	from the front left (the same voice to it alone, which the low pass
	leaves as it is): the bass whole, 86 Hz at -3 dB, and above it falling
	24 dB an octave, as an Xbox's did (recorded: a sweep to the LFE alone,
	-3 dB at 86 Hz, a 4th order's slope); its AC-3 carried a 1 kHz tone to
	the LFE more than 84 dB down */
	CASE("lfe")
	{
		static const struct { double hertz, lowest, highest; } expected[] = {
			{ 30.0, -0.1, 0.1 }, { 60.0, -0.4, -0.1 }, { 86.0, -3.5, -2.5 }, { 172.0, -26.0, -22.0 },
			{ 1000.0, -400.0, -84.0 },
		};
		unsigned long frames = 48000, n, chunk;
		short *samples = malloc(frames * sizeof(short));
		static float mixed[CHUNK * MAXIMUM_OUTPUT_CHANNELS];

		output_channels = 6;
		for (index = 0; index < sizeof(expected) / sizeof(expected[0]); index++)
		{
			double energy[2] = { 0.0, 0.0 }, level;
			int speaker;

			for (n = 0; n < frames; n++)
				samples[n] = (short)(16000.0 * sin(2.0 * PI * expected[index].hertz * n / 48000.0));
			for (speaker = 0; speaker < 2; speaker++)
			{
				struct sdl_stream *stream = voice_new(samples, frames, 1, 48000, 0);
				unsigned long channel = speaker ? 3 : 0;

				stream->mix_left = stream->mix_right = 0.0f;
				memset(stream->surround_bins, 0, sizeof(stream->surround_bins));
				stream->surround_bins[0][channel] = 1.0f;
				streams = stream;
				/* (its second quarter second to its fourth: the filter
				settled, before the voice ends) */
				for (chunk = 0; chunk < frames / CHUNK - 4; chunk++)
				{
					mix(mixed, CHUNK, TRUE);
					for (n = 0; chunk * CHUNK >= 12000 && n < CHUNK; n++)
						energy[speaker] += (double)mixed[n * 6 + channel] * mixed[n * 6 + channel];
				}
				streams = NULL;
				for (chunk = 0; chunk < 16; chunk++)
					mix(mixed, CHUNK, TRUE);
				voice_delete(stream);
			}
			level = energy[1] > 0.0 ? 10.0 * log10(energy[1] / energy[0]) : -400.0;
			CHECK(energy[0] > 0.0 && level >= expected[index].lowest && level <= expected[index].highest,
				"a %.0f Hz tone to the LFE on 5.1: %.1f dB of the front left's (%.1f to %.1f)", expected[index].hertz,
				level, expected[index].lowest, expected[index].highest);
		}
		output_channels = 2;
		free(samples);
		return 0;
	}
	/* audio.spatial: "auto" through the HRTF on any stereo output, as the
	Xbox, "speakers" panned, another word as "auto"; the VR mode by vr.hrtf
	alone */
	CASE("spatial-choice")
	{
		static const struct { const char *setting; BOOL vr, vr_hrtf, expected; } cases[] = {
			{ "auto", FALSE, FALSE, TRUE }, { "headphones", FALSE, FALSE, TRUE },
			{ "speakers", FALSE, FALSE, FALSE }, { "", FALSE, FALSE, TRUE },
			{ "auto", TRUE, FALSE, FALSE }, { "speakers", TRUE, TRUE, TRUE },
			{ "headphones", TRUE, FALSE, FALSE },
		};

		for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++)
		{
			CHECK(spatial_hrtf(cases[index].setting, cases[index].vr, cases[index].vr_hrtf) ==
				cases[index].expected, "audio.spatial \"%s\"%s: %s, not %s", cases[index].setting,
				cases[index].vr ? (cases[index].vr_hrtf ? ", VR with vr.hrtf" : ", VR") : "",
				cases[index].expected ? "panned" : "through the HRTF", cases[index].expected ? "through the HRTF" : "panned");
		}
		return 0;
	}
	/* a 3D voice of noise through the HRTF: to the left (90 degrees), the
	right ear 0.69 ms later (33 frames, an Xbox's recorded 0.72 ms less
	what the bands add) and its high frequencies well down; ahead, behind,
	straight above and straight below, the ears alike, and behind duller
	above a few kHz (an Xbox's recorded 30 dB at 16 kHz); 40 degrees below
	ahead brighter at 8 kHz than 40 above, and louder at 1.4 kHz (the
	recordings' 5.4 dB and 2.7 dB). Panned: to the left, louder in the left
	ear but at the same time; above, below and behind exactly as ahead (no
	cue of them) */
	CASE("hrtf-cues")
	{
		unsigned long frames = 48000;
		float *left_hrtf, *ahead_hrtf, *behind_hrtf, *above_hrtf, *below_hrtf, *up_hrtf, *down_hrtf, *left_pan,
			*ahead_pan, *above_pan, *below_pan, *behind_pan;
		double rear_db, low_db, bright_db, middle_db;
		long delay;
		int ear;

		hrtf_initialize();
		listener_reset();
		left_hrtf = placed_noise(TRUE, -3.0f, 0.0f, 0.0f, frames);
		ahead_hrtf = placed_noise(TRUE, 0.0f, 0.0f, 3.0f, frames);
		behind_hrtf = placed_noise(TRUE, 0.0f, 0.0f, -3.0f, frames);
		above_hrtf = placed_noise(TRUE, 0.0f, 3.0f, 0.0f, frames);
		below_hrtf = placed_noise(TRUE, 0.0f, -3.0f, 0.0f, frames);
		/* (40 degrees up and down, ahead) */
		up_hrtf = placed_noise(TRUE, 0.0f, 1.92836f, 2.29813f, frames);
		down_hrtf = placed_noise(TRUE, 0.0f, -1.92836f, 2.29813f, frames);
		left_pan = placed_noise(FALSE, -3.0f, 0.0f, 0.0f, frames);
		ahead_pan = placed_noise(FALSE, 0.0f, 0.0f, 3.0f, frames);
		behind_pan = placed_noise(FALSE, 0.0f, 0.0f, -3.0f, frames);
		above_pan = placed_noise(FALSE, 0.0f, 3.0f, 0.0f, frames);
		below_pan = placed_noise(FALSE, 0.0f, -3.0f, 0.0f, frames);

		delay = ears_delay(left_hrtf, frames);
		CHECK(delay >= 31 && delay <= 35, "to the left through the HRTF, the right ear %ld frames later, not 33", delay);
		CHECK(ears_level(left_hrtf, frames) > 10.0, "to the left through the HRTF, the left ear's high frequencies "
			"%+.1f dB over the right's", ears_level(left_hrtf, frames));
		delay = ears_delay(left_pan, frames);
		CHECK(delay == 0, "to the left panned, the right ear %ld frames later, not at once", delay);
		CHECK(ears_level(left_pan, frames) > 6.0, "to the left panned, the left ear %+.1f dB over the right",
			ears_level(left_pan, frames));
		CHECK(labs(ears_delay(ahead_hrtf, frames)) <= 1 && fabs(ears_level(ahead_hrtf, frames)) < 0.5 &&
			labs(ears_delay(behind_hrtf, frames)) <= 1 && fabs(ears_level(behind_hrtf, frames)) < 0.5,
			"ahead and behind through the HRTF, the ears differ: %ld and %ld frames, %+.2f and %+.2f dB",
			ears_delay(ahead_hrtf, frames), ears_delay(behind_hrtf, frames), ears_level(ahead_hrtf, frames),
			ears_level(behind_hrtf, frames));
		CHECK(labs(ears_delay(above_hrtf, frames)) <= 1 && fabs(ears_level(above_hrtf, frames)) < 0.5 &&
			labs(ears_delay(below_hrtf, frames)) <= 1 && fabs(ears_level(below_hrtf, frames)) < 0.5,
			"straight above and below through the HRTF, the ears differ: %ld and %ld frames, %+.2f and %+.2f dB",
			ears_delay(above_hrtf, frames), ears_delay(below_hrtf, frames), ears_level(above_hrtf, frames),
			ears_level(below_hrtf, frames));
		for (ear = 0; ear < 2; ear++)
		{
			rear_db = ear_band(behind_hrtf, frames, ear, 15000.0) - ear_band(ahead_hrtf, frames, ear, 15000.0);
			low_db = ear_band(behind_hrtf, frames, ear, 300.0) - ear_band(ahead_hrtf, frames, ear, 300.0);
			CHECK(rear_db < -15.0 && fabs(low_db) < 1.0, "behind through the HRTF, 15 kHz %+.1f dB and 300 Hz %+.1f dB "
				"of ahead's (ear %d)", rear_db, low_db, ear);
			bright_db = ear_band(down_hrtf, frames, ear, 8000.0) - ear_band(up_hrtf, frames, ear, 8000.0);
			middle_db = ear_band(down_hrtf, frames, ear, 1400.0) - ear_band(up_hrtf, frames, ear, 1400.0);
			CHECK(bright_db > 3.0 && middle_db > 1.5, "40 degrees below against 40 above, through the HRTF: 8 kHz %+.1f "
				"dB, 1.4 kHz %+.1f dB (ear %d)", bright_db, middle_db, ear);
		}
		for (index = 0; index < frames * 2; index++)
		{
			CHECK(above_pan[index] == ahead_pan[index] && below_pan[index] == ahead_pan[index] &&
				behind_pan[index] == ahead_pan[index], "panned, above, below or behind differs from ahead at %lu",
				index);
		}
		free(left_hrtf);
		free(ahead_hrtf);
		free(behind_hrtf);
		free(above_hrtf);
		free(below_hrtf);
		free(up_hrtf);
		free(down_hrtf);
		free(left_pan);
		free(ahead_pan);
		free(behind_pan);
		free(above_pan);
		free(below_pan);
		return 0;
	}
	/* through the HRTF, a 3D voice keeps the pan's distance, the direct
	path's occlusion (its low pass), the room send and the Doppler shift:
	8 units away 12 dB under 2 (its minimum distance 1), as panned; the
	high frequencies of an occluded voice as far down as panned; the same
	send to the reverb; a 1 kHz sine coming at 10 units a second heard
	343 / (343 - 30.5) times as high */
	CASE("hrtf-paths")
	{
		unsigned long frames = 24000;
		short *samples = noise_samples(frames + 4096);
		float *output = malloc((frames + CHUNK) * 2 * sizeof(float));
		double near_db[2], far_db[2], open_db[2], muffled_db[2], send_power[2];
		int through;

		hrtf_initialize();
		listener_reset();
		for (through = 0; through < 2; through++)
		{
			struct sdl_stream *stream;
			static float buffer[CHUNK * 2], send[CHUNK];
			unsigned long chunk, n;

			hrtf_enabled = through;
			stream = voice_placed(samples, frames + 4096, 48000, -2.0f, 0.0f, 0.0f);
			render(stream, output, frames, TRUE);
			near_db[through] = ears_power(output + CHUNK * 2, frames - CHUNK);
			voice_delete(stream);
			stream = voice_placed(samples, frames + 4096, 48000, -8.0f, 0.0f, 0.0f);
			render(stream, output, frames, TRUE);
			far_db[through] = ears_power(output + CHUNK * 2, frames - CHUNK);
			open_db[through] = ear_band(output + CHUNK * 2, frames - CHUNK, 0, 12000.0) -
				ear_band(output + CHUNK * 2, frames - CHUNK, 0, 500.0);
			voice_delete(stream);
			stream = voice_placed(samples, frames + 4096, 48000, -8.0f, 0.0f, 0.0f);
			stream->direct_hf = -2000;
			render(stream, output, frames, TRUE);
			muffled_db[through] = ear_band(output + CHUNK * 2, frames - CHUNK, 0, 12000.0) -
				ear_band(output + CHUNK * 2, frames - CHUNK, 0, 500.0);
			voice_delete(stream);
			/* (the send, indoors) */
			environment.lRoom = -1000;
			stream = voice_placed(samples, frames + 4096, 48000, -3.0f, 0.0f, 1.0f);
			stream->room = 0;
			stream->room_hf = -300;
			send_power[through] = 0.0;
			for (chunk = 0; chunk < 20; chunk++)
			{
				memset(buffer, 0, sizeof(buffer));
				memset(send, 0, sizeof(send));
				mix_voice(stream, buffer, send, CHUNK);
				for (n = 0; n < CHUNK; n++)
					send_power[through] += (double)send[n] * send[n];
			}
			environment.lRoom = DSBVOLUME_MIN;
			voice_delete(stream);
		}
		hrtf_enabled = FALSE;
		for (through = 0; through < 2; through++)
		{
			CHECK(fabs(far_db[through] - near_db[through] + 12.04) < 0.3, "%s, 8 units away %+.2f dB of 2", through ?
				"through the HRTF" : "panned", far_db[through] - near_db[through]);
		}
		CHECK(fabs((muffled_db[1] - open_db[1]) - (muffled_db[0] - open_db[0])) < 1.0 && muffled_db[1] - open_db[1] < -6.0,
			"occluded, the high frequencies %+.1f dB through the HRTF, %+.1f dB panned", muffled_db[1] - open_db[1],
			muffled_db[0] - open_db[0]);
		CHECK(send_power[0] > 0.0 && send_power[1] == send_power[0], "the room send through the HRTF %g, panned %g",
			send_power[1], send_power[0]);
		free(output);
		free(samples);
		{
			float ratio;
			double rest_db;

			resampler_mode = RESAMPLER_SINC;
			hrtf_enabled = TRUE;
			doppler_figures(-10.0f, 0.0f, DS3DMODE_NORMAL, 1.0 + 30.48 / 343.0, &ratio, &rest_db);
			hrtf_enabled = FALSE;
			listener_reset();
			CHECK(fabs(ratio - (1.0 + 30.48 / 343.0)) < 1.0e-5 && rest_db < -40.0, "through the HRTF, coming at 10 "
				"units a second: shifted %.5f, the rest %.1f dB", ratio, rest_db);
		}
		return 0;
	}
	/* the choice changing as a 3D voice plays (headphones plugged in, then
	out): a 100 Hz sine to the left crossfades from the pan to the HRTF and
	back, with no step: no frame moves further from the last than the
	sine does at the louder of the two (no click) */
	CASE("hrtf-switch")
	{
		unsigned long frames = 48000 * 3, n, chunk;
		short *samples = malloc((frames + 4096) * sizeof(short));
		/* (whole mixes of CHUNK: the last runs past frames) */
		float *output = malloc((frames + CHUNK) * 2 * sizeof(float));
		struct sdl_stream *stream;
		double steady[2] = { 0.0, 0.0 }, switching[2] = { 0.0, 0.0 };
		int ear;

		for (n = 0; n < frames + 4096; n++)
			samples[n] = (short)lround(16000.0 * sin(2.0 * PI * 100.0 * n / 48000.0));
		hrtf_initialize();
		listener_reset();
		stream = voice_placed(samples, frames + 4096, 48000, -3.0f, 0.0f, 0.5f);
		/* (each switch a quarter of a cycle past a zero crossing) */
		for (chunk = 0; chunk * CHUNK < frames; chunk++)
		{
			static float buffer[CHUNK * 2], send[CHUNK];

			hrtf_enabled = chunk >= 94 && chunk < 188;
			memset(buffer, 0, sizeof(buffer));
			memset(send, 0, sizeof(send));
			mix_voice(stream, buffer, send, CHUNK);
			memcpy(output + chunk * CHUNK * 2, buffer, sizeof(buffer));
		}
		hrtf_enabled = FALSE;
		for (n = CHUNK + 1; n < frames; n++)
		{
			/* (the switches and their crossfades, and where each is still) */
			BOOL near_switch = (n >= 94 * CHUNK - 16 && n < 94 * CHUNK + HRTF_FADE_FRAMES + 2 * CHUNK) ||
				(n >= 188 * CHUNK - 16 && n < 188 * CHUNK + HRTF_FADE_FRAMES + 2 * CHUNK);

			for (ear = 0; ear < 2; ear++)
			{
				double step = fabs(output[n * 2 + ear] - output[(n - 1) * 2 + ear]);

				if (near_switch)
					switching[ear] = step > switching[ear] ? step : switching[ear];
				else
					steady[ear] = step > steady[ear] ? step : steady[ear];
			}
		}
		for (ear = 0; ear < 2; ear++)
		{
			CHECK(steady[ear] > 0.0 && switching[ear] < 1.05 * steady[ear], "the %s ear: a step of %.5f while the choice "
				"changes, %.5f at most otherwise (a click)", ear ? "right" : "left", switching[ear], steady[ear]);
		}
		voice_delete(stream);
		free(output);
		free(samples);
		return 0;
	}
	/* audio.spatial "transaural": the canceller worked out from the HRTF
	boosts no band more than 6 dB (the deep bass, where the speakers' paths
	are alike, about 4); the HRTF's own paths from speakers at 30 degrees to
	the ears, then the canceller, are each ear's own signal TRANSAURAL_DELAY
	frames late and the other's well down (300 Hz to 6 kHz); in mix(), the
	HRTF's output is the plain mix through the canceller, and without the
	setting the mix is the plain one */
	CASE("transaural")
	{
		enum { BANDS = 24 };
		unsigned long frames = 48000, n, chunk, chunks = frames / CHUNK;
		short *samples = noise_samples(frames + 4096);
		float *plain = malloc(frames * 2 * sizeof(float)), *cancelled = malloc(frames * 2 * sizeof(float));
		float *offline = malloc(frames * 2 * sizeof(float)), heard[2][2][TRANSAURAL_FFT];
		double worst_own = 0.0, worst_cross = 0.0, difference = 0.0, peak = 0.0, changed = 0.0;
		int run, speaker, ear, source, band;

		hrtf_initialize();
		transaural_design();
		/* (the inverse's own boost at most +6; its make-up, the speakers' sum
		at the ears it takes away, 2 to 6 dB) */
		CHECK(transaural.ready && transaural.peak_db - transaural.makeup_db <= 6.0,
			"the canceller's largest gain %+.2f dB before its make-up (at most +6)",
			transaural.peak_db - transaural.makeup_db);
		CHECK(transaural.makeup_db >= 2.0 && transaural.makeup_db <= 6.0, "the canceller's make-up %+.2f dB (2 to 6)",
			transaural.makeup_db);
		/* (each speaker's paths to the ears again, as the design has them) */
		for (speaker = 0; speaker < 2; speaker++)
		{
			double angle = (speaker ? TRANSAURAL_SPAN : -TRANSAURAL_SPAN) * PI / 180.0;
			struct hrtf_parameters placed, current;
			float kept[2][HRTF_FRAMES], bands[HRTF_BANDS - 1][2], impulse[TRANSAURAL_FFT / 2], out[TRANSAURAL_FFT];

			memset(&placed, 0, sizeof(placed));
			memset(kept, 0, sizeof(kept));
			memset(bands, 0, sizeof(bands));
			memset(impulse, 0, sizeof(impulse));
			memset(out, 0, sizeof(out));
			hrtf_place((float)(3.0 * sin(angle)), 0.0f, (float)(3.0 * cos(angle)), 3.0f, FALSE, &placed);
			placed.gain = 1.0f;
			current = placed;
			impulse[0] = 1.0f;
			hrtf_run(&current, kept, bands, impulse, out, TRANSAURAL_FFT / 2, 0, &placed, 1.0f, 0.0f, 1.0f);
			for (ear = 0; ear < 2; ear++)
				for (n = 0; n < TRANSAURAL_FFT / 2; n++)
					heard[ear][speaker][n] = out[n * 2 + ear];
		}
		/* (the paths times the canceller, band by band: G[ear][source]) */
		for (band = 0; band < BANDS; band++)
		{
			double hz = 300.0 * pow(20.0, (double)band / (BANDS - 1)), w = 2.0 * PI * hz / OUTPUT_RATE;
			double hr[2][2], hi[2][2], cr[2][2], ci[2][2];

			for (ear = 0; ear < 2; ear++)
				for (speaker = 0; speaker < 2; speaker++)
				{
					hr[ear][speaker] = hi[ear][speaker] = 0.0;
					for (n = 0; n < TRANSAURAL_FFT / 2; n++)
					{
						hr[ear][speaker] += heard[ear][speaker][n] * cos(w * n);
						hi[ear][speaker] -= heard[ear][speaker][n] * sin(w * n);
					}
				}
			for (speaker = 0; speaker < 2; speaker++)
				for (source = 0; source < 2; source++)
				{
					cr[speaker][source] = ci[speaker][source] = 0.0;
					for (n = 0; n < TRANSAURAL_TAPS; n++)
					{
						/* (the make-up taken out: the ears' own against the plain path) */
						double tap = transaural.filter[speaker][source][TRANSAURAL_TAPS - 1 - n] *
							pow(10.0, -transaural.makeup_db / 20.0);

						cr[speaker][source] += tap * cos(w * n);
						ci[speaker][source] -= tap * sin(w * n);
					}
				}
			for (ear = 0; ear < 2; ear++)
				for (source = 0; source < 2; source++)
				{
					double gr = 0.0, gi = 0.0, db;

					for (speaker = 0; speaker < 2; speaker++)
					{
						gr += hr[ear][speaker] * cr[speaker][source] - hi[ear][speaker] * ci[speaker][source];
						gi += hr[ear][speaker] * ci[speaker][source] + hi[ear][speaker] * cr[speaker][source];
					}
					if (ear == source)
					{
						/* (its own, TRANSAURAL_DELAY frames late) */
						double dr = gr - cos(w * TRANSAURAL_DELAY), di = gi + sin(w * TRANSAURAL_DELAY);

						db = 10.0 * log10(dr * dr + di * di + 1e-30);
						worst_own = band == 0 && ear == 0 ? db : (db > worst_own ? db : worst_own);
					}
					else
					{
						db = 10.0 * log10(gr * gr + gi * gi + 1e-30);
						worst_cross = band == 0 && ear == 0 ? db : (db > worst_cross ? db : worst_cross);
					}
				}
		}
		CHECK(worst_own < -12.0 && worst_cross < -12.0, "through the HRTF's paths from the speakers, 300 Hz to 6 kHz: "
			"each ear's own signal off by %.1f dB at most (under -12), the other's at %.1f dB (under -12)", worst_own,
			worst_cross);
		/* (a voice to the left through the HRTF, mixed plain, then with the
		canceller; the plain mix through the canceller offline) */
		listener_reset();
		hrtf_enabled = TRUE;
		for (run = 0; run < 2; run++)
		{
			struct sdl_stream *stream = voice_placed(samples, frames + 4096, 48000, -3.0f, 0.0f, 1.0f);
			float *into = run ? cancelled : plain;

			transaural_wanted = run == 1;
			transaural_was_mixing = FALSE;
			streams = stream;
			for (chunk = 0; chunk < chunks; chunk++)
				mix(into + chunk * CHUNK * 2, CHUNK, TRUE);
			streams = NULL;
			for (chunk = 0; chunk < 16; chunk++)
			{
				static float rest[CHUNK * 2];

				mix(rest, CHUNK, TRUE);
			}
			voice_delete(stream);
		}
		transaural_wanted = FALSE;
		hrtf_enabled = FALSE;
		memset(offline, 0, frames * 2 * sizeof(float));
		memset(transaural.history, 0, sizeof(transaural.history));
		for (chunk = 0; chunk < chunks; chunk++)
			transaural_cancel(0, plain + chunk * CHUNK * 2, offline + chunk * CHUNK * 2, CHUNK);
		for (n = 0; n < chunks * CHUNK * 2; n++)
		{
			double d = fabs(cancelled[n] - offline[n]);

			difference = d > difference ? d : difference;
			peak = fabs(offline[n]) > peak ? fabs(offline[n]) : peak;
			changed += fabs(cancelled[n] - plain[n]);
		}
		CHECK(peak > 0.01 && difference < 1e-5 * peak && changed > 1.0, "in mix(): the canceller's output off the plain "
			"mix's through it by %.2g (its peak %.3f), off the plain mix by %.1f in all", difference, peak, changed);
		fprintf(stderr, "transaural: peak %+.2f dB, own error %.1f dB, crosstalk %.1f dB\n", transaural.peak_db,
			worst_own, worst_cross);
		free(plain);
		free(cancelled);
		free(offline);
		free(samples);
		return 0;
	}
	/* a stereo voice the game places in the world (a mod's stereo sound in
	place of a mono one) is heard as a mono 3D voice is: of the same sound on
	both channels, it is the mono voice at the same place, panned and through
	the HRTF, Doppler shifted alike; of two different channels, mixed to one,
	it has the HRTF's cues (the far ear 33 frames late, behind 15 kHz duller
	than ahead, 40 degrees below 8 kHz brighter than above), which the pan
	alone never gave it. A stereo voice not placed (the music) keeps its two
	channels apart, through the HRTF or not */
	CASE("stereo-in-world")
	{
		static const float places[][3] = {
			{ -3.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 3.0f }, { 0.0f, 0.0f, -3.0f }, { 0.0f, 1.92836f, 2.29813f },
			{ 0.0f, -1.92836f, 2.29813f }, { 2.0f, -1.0f, -2.0f },
		};
		enum { LEFT, AHEAD, BEHIND, UP, DOWN };
		unsigned long frames = 24000, all = frames + 4096, place, n;
		short *mono = noise_samples(all + 2000);
		short *both = malloc(all * 2 * sizeof(short)), *apart = malloc(all * 2 * sizeof(short));
		float *heard_mono = malloc((frames + CHUNK) * 2 * sizeof(float));
		float *heard[6];
		double worst = 0.0, peak = 0.0, correlation[2] = { 0.0, 0.0 }, power[2][2] = { { 0.0, 0.0 }, { 0.0, 0.0 } };
		long delay;
		int through, ear;

		/* (two channels apart: the noise, and the noise 2000 frames on) */
		for (n = 0; n < all; n++)
		{
			both[n * 2] = both[n * 2 + 1] = mono[n];
			apart[n * 2] = mono[n];
			apart[n * 2 + 1] = mono[n + 2000];
		}
		hrtf_initialize();
		listener_reset();
		/* (mixed to one: the stereo spread's case has it spread) */
		stereo_spread = 0.0f;
		for (through = 0; through < 2; through++)
		{
			for (place = 0; place < sizeof(places) / sizeof(places[0]); place++)
			{
				struct sdl_stream *one = voice_placed(mono, all, 48000, places[place][0], places[place][1],
					places[place][2]);
				struct sdl_stream *two = voice_stereo_placed(both, all, 48000, places[place][0], places[place][1],
					places[place][2]);
				float *heard_both = malloc((frames + CHUNK) * 2 * sizeof(float));

				one->velocity[2] = two->velocity[2] = -12.0f;
				hrtf_enabled = through;
				render(one, heard_mono, frames + CHUNK, TRUE);
				render(two, heard_both, frames + CHUNK, TRUE);
				hrtf_enabled = FALSE;
				CHECK(two->current_doppler == one->current_doppler && (place == LEFT || one->current_doppler != 1.0f),
					"%s at place %lu: the stereo voice's Doppler shift %f, the mono one's %f", through ? "through the HRTF" :
					"panned", place, two->current_doppler, one->current_doppler);
				for (n = 0; n < (frames + CHUNK) * 2; n++)
				{
					double difference = fabs((double)heard_both[n] - heard_mono[n]);

					worst = difference > worst ? difference : worst;
					peak = fabs(heard_mono[n]) > peak ? fabs(heard_mono[n]) : peak;
				}
				voice_delete(one);
				voice_delete(two);
				free(heard_both);
			}
		}
		CHECK(peak > 0.01 && worst < 1.0e-5 * peak, "a stereo voice of one sound placed in the world is %g off the "
			"mono voice's (its peak %g)", worst, peak);

		/* two channels apart, through the HRTF (after the first mix: its
		ramps) */
		for (place = 0; place <= DOWN; place++)
		{
			struct sdl_stream *stream = voice_stereo_placed(apart, all, 48000, places[place][0], places[place][1],
				places[place][2]);

			heard[place] = malloc((frames + CHUNK) * 2 * sizeof(float));
			hrtf_enabled = TRUE;
			render(stream, heard[place], frames + CHUNK, TRUE);
			hrtf_enabled = FALSE;
			memmove(heard[place], heard[place] + CHUNK * 2, frames * 2 * sizeof(float));
			voice_delete(stream);
		}
		delay = ears_delay(heard[LEFT], frames);
		CHECK(delay >= 31 && delay <= 35, "a stereo voice to the left: the right ear %ld frames later, not 33", delay);
		for (ear = 0; ear < 2; ear++)
		{
			double rear_db = ear_band(heard[BEHIND], frames, ear, 15000.0) - ear_band(heard[AHEAD], frames, ear, 15000.0);
			double low_db = ear_band(heard[BEHIND], frames, ear, 300.0) - ear_band(heard[AHEAD], frames, ear, 300.0);
			double bright_db = ear_band(heard[DOWN], frames, ear, 8000.0) - ear_band(heard[UP], frames, ear, 8000.0);

			CHECK(rear_db < -15.0 && fabs(low_db) < 1.0, "a stereo voice behind: 15 kHz %+.1f dB and 300 Hz %+.1f dB "
				"of ahead's (ear %d)", rear_db, low_db, ear);
			CHECK(bright_db > 3.0, "a stereo voice 40 degrees below against 40 above: 8 kHz %+.1f dB (ear %d)",
				bright_db, ear);
		}
		for (place = 0; place <= DOWN; place++)
			free(heard[place]);

		/* the music: its channels apart, as they were, with the HRTF on and
		off */
		for (through = 0; through < 2; through++)
		{
			struct sdl_stream *stream = voice_new(apart, all, 2, 48000, 0);
			double cross = 0.0, left = 0.0, right = 0.0;

			hrtf_enabled = through;
			render(stream, heard_mono, frames + CHUNK, TRUE);
			hrtf_enabled = FALSE;
			voice_delete(stream);
			for (n = CHUNK; n < frames + CHUNK; n++)
			{
				cross += (double)heard_mono[n * 2] * heard_mono[n * 2 + 1];
				left += (double)heard_mono[n * 2] * heard_mono[n * 2];
				right += (double)heard_mono[n * 2 + 1] * heard_mono[n * 2 + 1];
			}
			correlation[through] = cross / sqrt(left * right + 1e-30);
			power[through][0] = left;
			power[through][1] = right;
		}
		CHECK(fabs(correlation[0]) < 0.1 && correlation[0] == correlation[1] && power[0][0] == power[1][0] &&
			power[0][1] == power[1][1], "the music's channels %.3f alike (none: apart), %.3f through the HRTF",
			correlation[0], correlation[1]);
		free(mono);
		free(both);
		free(apart);
		free(heard_mono);
		return 0;
	}
	/* the stereo spread (audio.stereo_spread, at its default): a placed
	stereo voice of noise on its left channel alone is heard to the left,
	the left ear louder and first, of noise on its right alone to the right,
	through the HRTF, the pan and on 5.1; narrowing with distance (the cues
	at 1 unit, its minimum distance, at least 3 times those at 16, nearly
	none) and, far off, its two channels apart heard as their mean is; at the
	listener (distance 0, its minimum distance 1 or 0) the whole 45 degrees,
	finite; its channels in opposite phase, silent mixed to one, heard; a
	stereo voice not placed (the game's own) the same to the bit at every
	spread, through the HRTF or not, on stereo and 5.1 */
	CASE("stereo-spread")
	{
		unsigned long frames = 24000, all = frames + 4096, n;
		short *noise_frames = noise_samples(all + 2000);
		short *left_only = calloc(all * 2, sizeof(short)), *right_only = calloc(all * 2, sizeof(short));
		short *apart = malloc(all * 2 * sizeof(short)), *opposite = malloc(all * 2 * sizeof(short));
		float *heard[2], *near_heard[2], *far_heard, *far_mean, *mixed, *spread_heard;
		double near_level, far_level, error = 0.0, power = 0.0, energy[2][MAXIMUM_OUTPUT_CHANNELS];
		long near_delay, far_delay;
		int side, through;

		for (n = 0; n < all; n++)
		{
			left_only[n * 2] = right_only[n * 2 + 1] = noise_frames[n];
			apart[n * 2] = noise_frames[n];
			apart[n * 2 + 1] = noise_frames[n + 2000];
			opposite[n * 2] = noise_frames[n];
			opposite[n * 2 + 1] = (short)(noise_frames[n] == -32768 ? 32767 : -noise_frames[n]);
		}
		hrtf_initialize();
		listener_reset();
		CHECK(stereo_spread == 0.5f, "audio.stereo_spread's default is %f, not 0.5", stereo_spread);

		/* each channel's side, a unit ahead (its minimum distance: 14
		degrees either side), through the HRTF and panned */
		for (through = 0; through < 2; through++)
		{
			for (side = 0; side < 2; side++)
			{
				float *output = stereo_placed_heard(side ? right_only : left_only, all, frames, through,
					STEREO_SPREAD_DEFAULT, 0.0f, 0.0f, 1.0f);
				double level = ears_level(output, frames);
				long delay = ears_delay(output, frames);

				CHECK(side ? level < -1.0 : level > 1.0, "%s, the %s channel a unit ahead: the left ear %+.2f dB of the "
					"right", through ? "through the HRTF" : "panned", side ? "right" : "left", level);
				if (through)
				{
					CHECK(side ? delay <= -3 : delay >= 3, "through the HRTF, the %s channel a unit ahead: the right "
						"ear %ld frames after the left", side ? "right" : "left", delay);
					heard[side] = output;
				}
				else
					free(output);
			}
		}
		near_level = ears_level(heard[0], frames);
		near_delay = ears_delay(heard[0], frames);
		/* (each is the other mirrored) */
		CHECK(fabs(near_level + ears_level(heard[1], frames)) < 0.5 && near_delay == -ears_delay(heard[1], frames),
			"the channels are not mirrored: %+.2f dB and %ld frames, %+.2f dB and %ld", near_level, near_delay,
			ears_level(heard[1], frames), ears_delay(heard[1], frames));
		free(heard[0]);
		free(heard[1]);

		/* narrowing: 16 units ahead (under a degree either side) */
		far_heard = stereo_placed_heard(left_only, all, frames, TRUE, STEREO_SPREAD_DEFAULT, 0.0f, 0.0f, 16.0f);
		far_level = ears_level(far_heard, frames);
		far_delay = ears_delay(far_heard, frames);
		CHECK(fabs(far_level) * 3.0 < fabs(near_level) && labs(far_delay) <= 1, "the left channel 16 units ahead: "
			"%+.2f dB and %ld frames between the ears, at a unit %+.2f dB and %ld: not narrowed", far_level, far_delay,
			near_level, near_delay);
		free(far_heard);
		/* far off, the channels apart heard as their mean (a spread of 0) */
		far_heard = stereo_placed_heard(apart, all, frames, TRUE, STEREO_SPREAD_DEFAULT, 0.0f, 0.0f, 64.0f);
		far_mean = stereo_placed_heard(apart, all, frames, TRUE, 0.0f, 0.0f, 0.0f, 64.0f);
		for (n = 0; n < frames * 2; n++)
		{
			error += ((double)far_heard[n] - far_mean[n]) * ((double)far_heard[n] - far_mean[n]);
			power += (double)far_mean[n] * far_mean[n];
		}
		CHECK(power > 0.0 && 10.0 * log10(error / power + 1e-30) < -30.0, "64 units off, the spread channels are "
			"%.1f dB from their mean", 10.0 * log10(error / power + 1e-30));
		free(far_heard);
		free(far_mean);

		/* at the listener: the whole 45 degrees, finite, its minimum
		distance 1 or none */
		CHECK(fabsf(stereo_spread_angle(&(struct sdl_stream){ .minimum_distance = 0.0f }, 0.0f) - 0.78539816f) < 1e-6f &&
			fabsf(stereo_spread_angle(&(struct sdl_stream){ .minimum_distance = 1.0f }, 1.0f) - atanf(0.25f)) < 1e-6f,
			"the spread's angle at the listener %f, a unit off %f", stereo_spread_angle(&(struct sdl_stream){
			.minimum_distance = 0.0f }, 0.0f), stereo_spread_angle(&(struct sdl_stream){ .minimum_distance = 1.0f },
			1.0f));
		for (side = 0; side < 2; side++)
		{
			near_heard[side] = stereo_placed_heard(side ? right_only : left_only, all, frames, TRUE,
				STEREO_SPREAD_DEFAULT, 0.0f, 0.0f, 0.0f);
			for (n = 0; n < frames * 2; n++)
				CHECK(isfinite(near_heard[side][n]), "at the listener, frame %lu is %f", n / 2, near_heard[side][n]);
		}
		CHECK(ears_level(near_heard[0], frames) > near_level + 3.0 && ears_delay(near_heard[0], frames) > near_delay &&
			ears_level(near_heard[1], frames) < -near_level - 3.0, "at the listener the left channel %+.2f dB and %ld "
			"frames between the ears, the right %+.2f dB: not wider than a unit off", ears_level(near_heard[0], frames),
			ears_delay(near_heard[0], frames), ears_level(near_heard[1], frames));
		free(near_heard[0]);
		free(near_heard[1]);
		{
			struct sdl_stream *stream = voice_stereo_placed(apart, all, 48000, 0.0f, 0.0f, 0.0f);
			float *output = malloc((frames + CHUNK) * 2 * sizeof(float));

			stream->minimum_distance = 0.0f;
			hrtf_enabled = TRUE;
			render(stream, output, frames + CHUNK, TRUE);
			hrtf_enabled = FALSE;
			for (n = 0; n < (frames + CHUNK) * 2; n++)
				CHECK(isfinite(output[n]), "at the listener, of no minimum distance, frame %lu is %f", n / 2, output[n]);
			voice_delete(stream);
			free(output);
		}

		/* on 5.1, panned: the left channel from the front left, the right
		from the front right */
		for (side = 0; side < 2; side++)
		{
			struct sdl_stream *stream = voice_stereo_placed(side ? right_only : left_only, all, 48000, 0.0f, 0.0f, 1.0f);

			render_surround(stream, frames, energy[side], NULL);
			voice_delete(stream);
		}
		CHECK(energy[0][0] > energy[0][1] + 1.0 && energy[1][1] > energy[1][0] + 1.0, "on 5.1 the left channel %.1f dB "
			"front left, %.1f front right; the right %.1f and %.1f", energy[0][0], energy[0][1], energy[1][0],
			energy[1][1]);

		/* channels in opposite phase: their mean silent, spread heard (half
		a unit ahead, 27 degrees either side), within 10 dB of channels
		apart */
		mixed = stereo_placed_heard(opposite, all, frames, TRUE, 0.0f, 0.0f, 0.0f, 0.5f);
		spread_heard = stereo_placed_heard(opposite, all, frames, TRUE, STEREO_SPREAD_DEFAULT, 0.0f, 0.0f, 0.5f);
		far_heard = stereo_placed_heard(apart, all, frames, TRUE, STEREO_SPREAD_DEFAULT, 0.0f, 0.0f, 0.5f);
		CHECK(ears_power(mixed, frames) < -200.0, "channels in opposite phase mixed to one: %.1f dB, not silent",
			ears_power(mixed, frames));
		CHECK(ears_power(spread_heard, frames) > ears_power(far_heard, frames) - 10.0, "channels in opposite phase "
			"spread: %.1f dB, channels apart %.1f", ears_power(spread_heard, frames), ears_power(far_heard, frames));
		free(mixed);
		free(spread_heard);
		free(far_heard);

		/* a stereo voice not placed: the same at every spread */
		for (through = 0; through < 3; through++)
		{
			static const float spreads[3] = { 0.0f, 0.5f, 1.0f };
			float *outputs[3];
			int which;

			for (which = 0; which < 3; which++)
			{
				struct sdl_stream *stream = voice_new(apart, all, 2, 48000, 0);

				outputs[which] = calloc((frames + CHUNK) * MAXIMUM_OUTPUT_CHANNELS, sizeof(float));
				stereo_spread = spreads[which];
				hrtf_enabled = through == 1;
				if (through == 2)
					render_surround(stream, frames, energy[0], outputs[which]);
				else
					render(stream, outputs[which], frames + CHUNK, TRUE);
				hrtf_enabled = FALSE;
				stereo_spread = STEREO_SPREAD_DEFAULT;
				voice_delete(stream);
			}
			CHECK(!memcmp(outputs[0], outputs[1], (frames + CHUNK) * MAXIMUM_OUTPUT_CHANNELS * sizeof(float)) &&
				!memcmp(outputs[0], outputs[2], (frames + CHUNK) * MAXIMUM_OUTPUT_CHANNELS * sizeof(float)),
				"a stereo voice not placed (%s) differs with the spread", through == 2 ? "5.1" : through ? "the HRTF" :
				"panned");
			for (which = 0; which < 3; which++)
				free(outputs[which]);
		}
		free(noise_frames);
		free(left_only);
		free(right_only);
		free(apart);
		free(opposite);
		return 0;
	}
	/* "render-stereo <spread>": placed stereo voices of two channels apart
	(ahead, to the left, behind, above, at the listener, far off, moving),
	panned, through the HRTF and on 5.1, at audio.stereo_spread spread, as
	raw floats (test_mixer.py: at 0, the mono mix's to the bit) */
	CASE("render-stereo")
	{
		static const float places[][3] = {
			{ 0.0f, 0.0f, 1.0f }, { -2.0f, 0.0f, 0.5f }, { 0.5f, 0.0f, -3.0f }, { 0.0f, 2.0f, 0.0f }, { 0.0f, 0.0f, 0.0f },
			{ 3.0f, -1.0f, 40.0f },
		};
		unsigned long frames = 8192, all = frames + 4096, place, n;
		short *noise_frames = noise_samples(all + 2000), *apart = malloc(all * 2 * sizeof(short));
		float *output = malloc((frames + CHUNK) * MAXIMUM_OUTPUT_CHANNELS * sizeof(float));
		double energy[MAXIMUM_OUTPUT_CHANNELS];
		int kind;

		for (n = 0; n < all; n++)
		{
			apart[n * 2] = noise_frames[n];
			apart[n * 2 + 1] = noise_frames[n + 2000];
		}
		hrtf_initialize();
		listener_reset();
		for (place = 0; place < sizeof(places) / sizeof(places[0]); place++)
		{
			for (kind = 0; kind < 3; kind++)
			{
				struct sdl_stream *stream = voice_stereo_placed(apart, all, 44100, places[place][0], places[place][1],
					places[place][2]);

				stream->velocity[2] = -10.0f;
				stream->direct_hf = place % 2 ? -600 : 0;
				stream->room = 0;
#ifdef STEREO_SPREAD_DEFAULT
				stereo_spread = (float)atof(argc > 2 ? argv[2] : "0");
#endif
				hrtf_enabled = kind == 1;
				if (kind == 2)
				{
					render_surround(stream, frames, energy, output);
					fwrite(output, sizeof(float), frames * surround_channels, stdout);
				}
				else
				{
					/* (moving half way through: its ramps) */
					render(stream, output, frames / 2, TRUE);
					stream->position[0] += 0.5f;
					render(stream, output + frames, frames / 2, TRUE);
					fwrite(output, sizeof(float), frames * 2, stdout);
				}
				hrtf_enabled = FALSE;
				voice_delete(stream);
			}
		}
		return 0;
	}
	/* 2D voices (the menus, the music, the HUD) and 3D voices with 3D off
	are as they were through the HRTF: the same to the bit; a mono 3D voice
	and a stereo voice placed in the world are not (the HRTF is on) */
	CASE("dry-2d")
	{
		unsigned long frames = 24000, kind;
		short *samples = noise_samples(frames * 2 + 4096);
		float *panned = malloc(frames * 2 * sizeof(float)), *through = malloc(frames * 2 * sizeof(float));

		hrtf_initialize();
		listener_reset();
		for (kind = 0; kind < 5; kind++)
		{
			int pass;
			BOOL same = TRUE;

			for (pass = 0; pass < 2; pass++)
			{
				struct sdl_stream *stream;

				if (kind == 0)
				{
					/* a 2D stereo voice (music) */
					stream = voice_new(samples, frames + 2048, 2, 44100, 0);
				}
				else if (kind == 1)
				{
					/* a 2D mono voice (the HUD's, a menu's) */
					stream = voice_new(samples, frames + 2048, 1, 22050, 0);
					stream->mix_left = 0.8f;
					stream->mix_right = 0.5f;
				}
				else if (kind == 2)
				{
					/* a stereo voice placed in the world */
					stream = voice_stereo_placed(samples, frames + 2048, 22050, -3.0f, 1.0f, 0.0f);
				}
				else if (kind == 3)
				{
					/* a 3D voice with 3D off */
					stream = voice_placed(samples, frames + 2048, 22050, -3.0f, 1.0f, 0.0f);
					stream->mode = DS3DMODE_DISABLE;
				}
				else
				{
					/* a mono 3D voice: the HRTF's */
					stream = voice_placed(samples, frames + 2048, 22050, -3.0f, 1.0f, 0.0f);
				}
				hrtf_enabled = pass;
				render(stream, pass ? through : panned, frames, TRUE);
				hrtf_enabled = FALSE;
				voice_delete(stream);
			}
			for (index = 0; index < frames * 2; index++)
				same = same && through[index] == panned[index];
			CHECK(same == (kind != 2 && kind != 4), "voice %lu (0 2D stereo, 1 2D mono, 2 stereo placed, 3 3D off, 4 mono 3D) "
				"%s through the HRTF", kind, same ? "the same" : "changed");
		}
		free(samples);
		free(panned);
		free(through);
		return 0;
	}
	/* audio.volume and a voice's own volume (SetVolume) scale every voice
	alike, the 3D voices through the HRTF as well as the 2D ones: each
	voice at a fifth of both is 2 x 13.98 dB down */
	/* Settings > Audio's SOUND (audio.enabled) as the game plays: off fades
	the output to silence over SOUND_FADE_FRAMES and keeps it silent, on
	fades it back and then leaves it as mixed; a device is opened for it
	once a change of the settings turns it on with none open */
	CASE("sound-off")
	{
		static float output[CHUNK * 2];
		unsigned long frame;
		float gain = 1.0f;

		for (frame = 0; frame < CHUNK * 2; frame++)
			output[frame] = 0.5f;
		gain = sound_fade(output, CHUNK, 2, gain, 0.0f);
		CHECK(output[0] < 0.5f && output[0] > 0.49f, "the fade's first frame: %f", output[0]);
		CHECK(output[2 * (SOUND_FADE_FRAMES / 2)] > 0.2f && output[2 * (SOUND_FADE_FRAMES / 2)] < 0.3f,
			"half way: %f", output[2 * (SOUND_FADE_FRAMES / 2)]);
		for (frame = SOUND_FADE_FRAMES; frame < CHUNK; frame++)
			CHECK(output[frame * 2] == 0.0f && output[frame * 2 + 1] == 0.0f, "frame %lu after the fade", frame);
		CHECK(gain == 0.0f, "the gain off: %f", gain);
		for (frame = 0; frame < CHUNK * 2; frame++)
			output[frame] = 0.5f;
		gain = sound_fade(output, CHUNK, 2, gain, 0.0f);
		for (frame = 0; frame < CHUNK * 2; frame++)
			CHECK(output[frame] == 0.0f, "off, sample %lu: %f", frame, output[frame]);
		for (frame = 0; frame < CHUNK * 2; frame++)
			output[frame] = 0.5f;
		gain = sound_fade(output, CHUNK, 2, gain, 1.0f);
		CHECK(output[0] > 0.0f && output[0] < 0.01f, "fading in: %f", output[0]);
		CHECK(output[2 * (CHUNK - 1)] == 0.5f && gain == 1.0f, "faded in: %f, gain %f", output[2 * (CHUNK - 1)], gain);
		for (frame = 0; frame < CHUNK * 2; frame++)
			output[frame] = 0.5f;
		gain = sound_fade(output, CHUNK, 2, gain, 1.0f);
		for (frame = 0; frame < CHUNK * 2; frame++)
			CHECK(output[frame] == 0.5f, "on, sample %lu: %f", frame, output[frame]);
		/* (the device: turned on with none open, once a change; not when
		paced by the frames, before the start, already open, off) */
		CHECK(sound_device_wanted(TRUE, FALSE, TRUE, FALSE, 4, 5), "turned on: no device opened");
		CHECK(!sound_device_wanted(TRUE, FALSE, TRUE, FALSE, 5, 5), "opened again with no change");
		CHECK(!sound_device_wanted(TRUE, TRUE, TRUE, FALSE, 4, 5), "a paced mix's device");
		CHECK(!sound_device_wanted(FALSE, FALSE, TRUE, FALSE, 4, 5), "before the start");
		CHECK(!sound_device_wanted(TRUE, FALSE, TRUE, TRUE, 4, 5), "one open already");
		CHECK(!sound_device_wanted(TRUE, FALSE, FALSE, FALSE, 4, 5), "a device for no sound");
		return 0;
	}
	/* audio.background_volume (#1212): the window in the background (its
	focus lost) fades the output to the setting's gain, without a step, and
	holds it there; back in front (the focus regained) it fades back to 1 and
	is then left as mixed. Not in the background, the setting changes
	nothing; with the sound off it is silent wherever the window is */
	CASE("background")
	{
		static float output[CHUNK * 2];
		unsigned long frame;
		float gain = 1.0f, target, previous;

		CHECK(sound_target(TRUE, FALSE, 0.25f) == 1.0f, "in front: %f", sound_target(TRUE, FALSE, 0.25f));
		CHECK(sound_target(FALSE, TRUE, 0.25f) == 0.0f, "off in the background: %f", sound_target(FALSE, TRUE, 0.25f));
		CHECK(sound_target(TRUE, TRUE, 1.5f) == 1.0f && sound_target(TRUE, TRUE, -1.0f) == 0.0f, "out of 0 to 1");
		/* (the focus lost) */
		target = sound_target(TRUE, TRUE, 0.25f);
		CHECK(target == 0.25f, "in the background: %f", target);
		for (frame = 0; frame < CHUNK * 2; frame++)
			output[frame] = 0.5f;
		gain = sound_fade(output, CHUNK, 2, gain, target);
		CHECK(output[0] < 0.5f && output[0] > 0.49f, "the fade's first frame: %f", output[0]);
		previous = 0.5f;
		for (frame = 0; frame < CHUNK; frame++)
		{
			CHECK(output[frame * 2] <= previous && previous - output[frame * 2] < 0.002f,
				"frame %lu: %f after %f, a step", frame, output[frame * 2], previous);
			previous = output[frame * 2];
		}
		CHECK(gain == 0.25f && output[2 * (CHUNK - 1)] == 0.125f, "faded down: %f, gain %f",
			output[2 * (CHUNK - 1)], gain);
		for (frame = 0; frame < CHUNK * 2; frame++)
			output[frame] = 0.5f;
		gain = sound_fade(output, CHUNK, 2, gain, target);
		for (frame = 0; frame < CHUNK * 2; frame++)
			CHECK(output[frame] == 0.125f, "held, sample %lu: %f", frame, output[frame]);
		/* (the focus regained) */
		target = sound_target(TRUE, FALSE, 0.25f);
		for (frame = 0; frame < CHUNK * 2; frame++)
			output[frame] = 0.5f;
		gain = sound_fade(output, CHUNK, 2, gain, target);
		CHECK(output[0] > 0.125f && output[0] < 0.13f, "fading back: %f", output[0]);
		CHECK(output[2 * (CHUNK - 1)] == 0.5f && gain == 1.0f, "faded back: %f, gain %f",
			output[2 * (CHUNK - 1)], gain);
		for (frame = 0; frame < CHUNK * 2; frame++)
			output[frame] = 0.5f;
		gain = sound_fade(output, CHUNK, 2, gain, target);
		for (frame = 0; frame < CHUNK * 2; frame++)
			CHECK(output[frame] == 0.5f, "in front, sample %lu: %f", frame, output[frame]);
		return 0;
	}
	CASE("master-volume")
	{
		unsigned long frames = 24000, kind;
		short *samples = noise_samples(frames * 2 + 4096);
		float *output = malloc(frames * 2 * sizeof(float));

		hrtf_initialize();
		listener_reset();
		for (kind = 0; kind < 5; kind++)
		{
			double power_db[2];
			int pass;

			for (pass = 0; pass < 2; pass++)
			{
				struct sdl_stream *stream;

				if (kind == 0)
					stream = voice_new(samples, frames + 2048, 2, 44100, 0);
				else if (kind == 1)
					stream = voice_new(samples, frames + 2048, 1, 22050, 0);
				else if (kind == 2)
					stream = voice_stereo_placed(samples, frames + 2048, 22050, -3.0f, 1.0f, 0.0f);
				else
					stream = voice_placed(samples, frames + 2048, 22050, -3.0f, 1.0f, 0.0f);
				hrtf_enabled = kind == 4;
				master_volume = pass ? 0.2f : 1.0f;
				stream->volume = pass ? 0.2f : 1.0f;
				render(stream, output, frames, TRUE);
				power_db[pass] = ears_power(output + CHUNK * 2, frames - CHUNK);
				voice_delete(stream);
			}
			hrtf_enabled = FALSE;
			master_volume = 1.0f;
			CHECK(fabs(power_db[1] - power_db[0] + 27.96) < 0.05, "voice %lu (0 2D stereo, 1 2D mono, 2 stereo placed, "
				"3 3D panned, 4 3D through the HRTF) at a fifth of the master volume and its own: %+.2f dB", kind,
				power_db[1] - power_db[0]);
		}
		free(samples);
		free(output);
		return 0;
	}
	/* the game's buffers (the loading screen's chant): a looped buffer plays
	at its rate and gain, under the master volume, coming in without a
	click; stopped, it fades out and stops; one played once stops at its
	end */
	CASE("buffers")
	{
		unsigned long frames = 4800, frame;
		struct sdl_buffer buffer;
		float *output = calloc(frames * 2, sizeof(float));
		short *samples = malloc(1000 * sizeof(short));
		double first_step;

		for (frame = 0; frame < 1000; frame++)
			samples[frame] = 16384;
		memset(&buffer, 0, sizeof(buffer));
		buffer.channels = 1;
		buffer.samples = samples;
		buffer.frames = 1000;
		buffer.rate = OUTPUT_RATE / 2.0;
		buffer.gain = 0.5f;
		buffer.playing = buffer.looping = TRUE;
		buffers = &buffer;
		master_volume = 0.5f;
		mix_buffers(output, frames);
		/* (no click: its gain rises from nothing) */
		first_step = output[0];
		CHECK(fabs(first_step) < 0.01, "a buffer comes in at %.4f", first_step);
		/* (a half, at half its own gain under half the master volume) */
		CHECK(fabs(output[(frames - 2) * 2] - 0.125f) < 0.001 &&
			fabs(output[(frames - 2) * 2] - output[(frames - 2) * 2 + 1]) < 1e-6,
			"a looped buffer at a quarter's gain plays %.4f", output[(frames - 2) * 2]);
		CHECK(buffer.playing && buffer.position < 1000.0, "a looped buffer loops (at %.1f)", buffer.position);
		buffer.stopping = TRUE;
		mix_buffers(output, frames);
		memset(output, 0, frames * 2 * sizeof(float));
		mix_buffers(output, frames);
		CHECK(!buffer.playing && fabs(output[0]) < 1e-6, "a stopped buffer fades out and stops (%d, %.5f)",
			buffer.playing, output[0]);
		buffer.playing = TRUE;
		buffer.looping = FALSE;
		buffer.stopping = FALSE;
		buffer.position = 0.0;
		mix_buffers(output, frames);
		CHECK(!buffer.playing, "a buffer played once stops at its end");
		buffers = NULL;
		master_volume = 1.0f;
		free(samples);
		free(output);
		return 0;
	}
	/* "circle <file.wav> hrtf|pan": a sound going round the listener, to
	listen to (circle) */
	CASE("circle")
	{
		if (argc < 4)
		{
			fprintf(stderr, "circle <file.wav> hrtf|pan\n");
			return 2;
		}
		return circle(argv[2], !strcmp(argv[3], "hrtf"));
	}
	CASE("metrics")
	{
		static const double tones[] = { 100, 1000, 5000, 8000, 10000, 10500, 15000, 18000, 20000, 21000 };
		double *signal = noise(30000), *impulse = calloc(4000, sizeof(double));

		impulse[2000] = 1.0;
		for (index = 0; index < sizeof(rates) / sizeof(rates[0]); index++)
		{
			unsigned long rate = rates[index][0], frequency = rates[index][1], tone;
			double error_db, peak_db, impulse_db, impulse_peak_db;

			against_reference(signal, 30000, rate, frequency, &error_db, &peak_db);
			against_reference(impulse, 4000, rate, frequency, &impulse_db, &impulse_peak_db);
			printf("%lu Hz played at %lu: against the exact low pass, noise %.1f dB (peak %.1f), impulse peak %.1f dB\n",
				rate, frequency ? frequency : rate, error_db, peak_db, impulse_peak_db);
			for (tone = 0; tone < sizeof(tones) / sizeof(tones[0]); tone++)
			{
				double gain_db, rest_db;

				if (tones[tone] >= 0.5 * rate)
					continue;
				sine_figures(tones[tone], rate, frequency, &gain_db, &rest_db);
				printf("  %6.0f Hz: gain %+.3f dB, the rest %.1f dB\n", tones[tone], gain_db, rest_db);
			}
			if (!frequency)
				printf("  sweep to 0.9 of its band: %.1f dB from ideal\n", sweep_figure(rate, 0.45 * rate));
		}
		free(signal);
		free(impulse);
		return 0;
	}
	/* noise, mono and stereo, at each rate through the mixer: the output as
	raw floats on stdout, to compare one mixer with another */
	CASE("render")
	{
		static float mixed[CHUNK * 2];
		double *signal = noise(60000);
		short *samples = malloc(30000 * 2 * sizeof(short));
		double *exact = malloc(60000 * sizeof(double));
		float *output = calloc(40000 * 2, sizeof(float));

		quantize(signal, samples, exact, 60000);
		for (index = 0; index < sizeof(rates) / sizeof(rates[0]); index++)
		{
			unsigned long channels;

			for (channels = 1; channels <= 2; channels++)
			{
				struct sdl_stream *stream = voice_new(samples, 30000, channels, rates[index][0], rates[index][1]);

				render(stream, output, 40000, TRUE);
				fwrite(output, sizeof(float), 40000 * 2, stdout);
				voice_delete(stream);
			}
		}
		/* and a scene's whole mix, reverb and limiter, its voices out of
		earshot coming into it halfway ("render [channels] [hrtf]": on 2 or
		6 output channels, its 3D voices through the HRTF or panned) */
		if (argc > 2)
			output_channels = strtoul(argv[2], NULL, 0) == 6 ? 6 : 2;
		if (argc > 3 && !strcmp(argv[3], "hrtf"))
		{
			hrtf_initialize();
			hrtf_enabled = TRUE;
		}
		scene(24, 8, TRUE, 3.0);
		for (index = 0; index < 2 * OUTPUT_RATE / CHUNK; index++)
		{
			static float wide[CHUNK * 6];

			if (index == OUTPUT_RATE / CHUNK)
				scene_approach();
			mix(wide, CHUNK, TRUE);
			fwrite(wide, sizeof(float), CHUNK * output_channels, stdout);
		}
		(void)mixed;
		return 0;
	}
	/* the hand-off: while a game thread holds the voices' lock (set aside by
	the scheduler), the device's mix does not wait for it, mixes what it took
	last, and takes the game's change at the next mix */
	CASE("hand-off-never-waits")
	{
		static float mixed[CHUNK * 2];
		static short samples[48000];
		struct sdl_stream *stream = voice_new(samples, 48000, 1, 48000, 0);
		pthread_t holder;
		struct timespec start, end;
		double waited;

		streams = stream;
		mix(mixed, CHUNK, FALSE);
		pthread_mutex_lock(&hand_off_test.lock);
		pthread_create(&holder, NULL, hand_off_holder, NULL);
		while (!hand_off_test.holding)
			pthread_cond_wait(&hand_off_test.condition, &hand_off_test.lock);
		pthread_mutex_unlock(&hand_off_test.lock);
		/* (the game sets the voice's volume as it holds the lock) */
		stream->pending = (struct voice_settings){ 0 };
		stream->pending.frequency = 48000;
		stream->pending.volume = 0.25f;
		stream->pending_changed = TRUE;
		clock_gettime(CLOCK_MONOTONIC, &start);
		mix(mixed, CHUNK, FALSE);
		clock_gettime(CLOCK_MONOTONIC, &end);
		waited = (double)(end.tv_sec - start.tv_sec) + (double)(end.tv_nsec - start.tv_nsec) * 1e-9;
		CHECK(waited < 0.1, "the mix waited %.0f ms for the game's thread", waited * 1000.0);
		CHECK(hand_offs_skipped == 1 && stream->volume == 1.0f, "the mix took the game's side while it was held");
		pthread_join(holder, NULL);
		mix(mixed, CHUNK, FALSE);
		CHECK(stream->volume == 0.25f && !stream->pending_changed, "the next mix did not take the game's change");
		streams = NULL;
		voice_delete(stream);
		return 0;
	}
	/* the hand-off takes every setting the game gives a voice to the mixer's
	side, and nothing else: the game's side all one byte, the mixer's that
	byte in as many bytes */
	CASE("hand-off-settings")
	{
		struct sdl_stream *stream = calloc(1, sizeof(*stream));
		const unsigned char *bytes = (const unsigned char *)stream;
		size_t offset, taken = 0;

		memset(&stream->pending, 0x5a, sizeof(stream->pending));
		stream->pending_changed = TRUE;
		streams = stream;
		voices_hand_off(TRUE);
		for (offset = 0; offset < sizeof(*stream); offset++)
		{
			if (offset >= offsetof(struct sdl_stream, pending) &&
				offset < offsetof(struct sdl_stream, pending) + sizeof(stream->pending))
			{
				continue;
			}
			taken += bytes[offset] == 0x5a;
		}
		CHECK(taken == sizeof(struct voice_settings), "%zu bytes of the settings taken, of %zu", taken,
			sizeof(struct voice_settings));
		streams = NULL;
		free(stream);
		return 0;
	}
	/* a voice's changes take the same frames however many a mix has (an
	audio device asks for its own, SDL's resampling for any): each scene of
	changes (block_render) mixed in calls of 64 to 4096 frames, irregular
	ones and single frames, is the one mixed 480 at a time to float's
	rounding, in every output channel and the room send. Before, a change
	ramped over a call of fewer than 64 frames, and the HRTF's over the whole
	call (8 ms at 480 frames, where an Xbox's settled within 1 ms) */
	CASE("block-size")
	{
		static double differences[BLOCK_SCENES][BLOCK_PARTITIONS][2];
		int scene, partition;

		block_figures(differences);
		for (scene = 0; scene < BLOCK_SCENES; scene++)
		{
			for (partition = 0; partition < BLOCK_PARTITIONS; partition++)
			{
				CHECK(differences[scene][partition][0] < -100.0 && differences[scene][partition][1] < -100.0,
					"%s mixed %s frames a call: %.1f dB from 480 a call (the room send %.1f dB)",
					block_scene_names[scene], block_partition_names[partition], differences[scene][partition][0],
					differences[scene][partition][1]);
			}
		}
		return 0;
	}
	/* "block-figures": block-size's differences, each scene's against 480
	frames a call, in dB of its largest frame */
	CASE("block-figures")
	{
		static double differences[BLOCK_SCENES][BLOCK_PARTITIONS][2];
		int scene, partition;

		block_figures(differences);
		printf("%-20s", "dB from 480");
		for (partition = 0; partition < BLOCK_PARTITIONS; partition++)
			printf(" %9s", block_partition_names[partition][0] == 'i' ? (partition == 5 ? "irreg" : "irr-small") :
				block_partition_names[partition]);
		printf("\n");
		for (scene = 0; scene < BLOCK_SCENES; scene++)
		{
			printf("%-20s", block_scene_names[scene]);
			for (partition = 0; partition < BLOCK_PARTITIONS; partition++)
				printf(" %9.1f", differences[scene][partition][0]);
			printf("\n");
			if (scene == 3)
			{
				printf("%-20s", "  (its send)");
				for (partition = 0; partition < BLOCK_PARTITIONS; partition++)
					printf(" %9.1f", differences[scene][partition][1]);
				printf("\n");
			}
		}
		return 0;
	}
	/* "hrtf-simd": hrtf_run's SSE2 frames against its scalar loop, bit for
	bit: the output, the parameters, the lines and the low passes' state,
	over 200 calls carrying their state, held, ramped within a call and
	across calls, the crossfade ramping, stereo and 5.1, noise and silence
	(the low passes decaying to rest) */
	CASE("hrtf-simd")
	{
#if defined(__SSE2__) && HRTF_BANDS == 9
		static float signal[HRTF_SIMD_FRAMES], out[2][HRTF_SIMD_FRAMES * 6];
		struct hrtf_parameters current[2], place[4];
		static float kept[2][2][HRTF_FRAMES], bands[2][HRTF_BANDS - 1][2];
		int call, pass, ears;

		hrtf_initialize();
		hrtf_place(0.6f, 0.1f, 0.8f, 100.0f, FALSE, &place[0]);
		hrtf_place(-0.4f, 0.0f, 0.9f, 3.0f, FALSE, &place[1]);
		hrtf_place(0.0f, 0.9f, -0.2f, 1.0f, TRUE, &place[2]);
		hrtf_place(-0.9f, -0.3f, 0.1f, 20.0f, TRUE, &place[3]);
		place[0].pair[0] = 0.7f; place[0].pair[1] = 0.3f;
		place[1].pair[0] = 0.2f; place[1].pair[1] = 0.9f;
		place[2].pair[0] = 1.0f; place[2].pair[1] = 0.0f;
		place[3].pair[0] = 0.5f; place[3].pair[1] = 0.5f;
		current[0] = current[1] = place[0];
		memset(kept, 0, sizeof(kept));
		memset(bands, 0, sizeof(bands));
		for (call = 0; call < 200; call++)
		{
			unsigned long frames = call % 7 == 3 ? 37 : HRTF_SIMD_FRAMES;
			unsigned long ramp = call % 5 == 0 ? 0 : call % 5 == 1 ? frames / 3 : call % 5 == 2 ? frames * 2 : frames;
			float mix = call % 9 == 4 ? 0.2f : 1.0f, ramp_mix = call % 9 == 4 ? 0.01f : 0.0f;

			output_channels = call % 11 < 6 ? 2 : 6;
			random_state = 500 + call;
			if (call % 50 < 40)
				for (ears = 0; ears < (int)frames; ears++)
					signal[ears] = 0.25f * (float)random_uniform();
			else
				memset(signal, 0, sizeof(signal));
			for (pass = 0; pass < 2; pass++)
			{
				hrtf_simd = pass;
				memset(out[pass], 0, sizeof(out[pass]));
				hrtf_run(&current[pass], kept[pass], bands[pass], signal, out[pass], frames, ramp,
					&place[call % 4], mix, ramp_mix, 1.0f);
			}
			ears = (int)(frames * (unsigned long)output_channels);
			CHECK(!memcmp(out[0], out[1], sizeof(float) * (size_t)ears), "call %d: the output differs", call);
			CHECK(!memcmp(&current[0], &current[1], sizeof(current[0])), "call %d: the parameters differ", call);
			CHECK(!memcmp(kept[0], kept[1], sizeof(kept[0])) && !memcmp(bands[0], bands[1], sizeof(bands[0])),
				"call %d: the lines or the low passes differ", call);
		}
		hrtf_simd = 1;
		output_channels = 2;
		printf("hrtf-simd: the same bit for bit over 200 calls\n");
#else
		printf("hrtf-simd: no SSE2 here, nothing to compare\n");
#endif
		return 0;
	}
	/* "render-hrtf": hrtf_run's calls as hrtf-simd makes them (held, ramped,
	crossfading, stereo and 5.1, noise and silence long enough for the low
	passes to come to rest), each call's output, parameters, lines and low
	passes, as floats: to compare with another dsound_sdl.c's (MIXER_SOURCE) */
	CASE("render-hrtf")
	{
		static float signal[HRTF_SIMD_FRAMES], out[HRTF_SIMD_FRAMES * 6];
		static float kept[2][HRTF_FRAMES], bands[HRTF_BANDS - 1][2];
		struct hrtf_parameters current, place[4];
		int call, frame;

		hrtf_initialize();
		hrtf_place(0.6f, 0.1f, 0.8f, 100.0f, FALSE, &place[0]);
		hrtf_place(-0.4f, 0.0f, 0.9f, 3.0f, FALSE, &place[1]);
		hrtf_place(0.0f, 0.9f, -0.2f, 1.0f, TRUE, &place[2]);
		hrtf_place(-0.9f, -0.3f, 0.1f, 20.0f, TRUE, &place[3]);
		place[0].pair[0] = 0.7f; place[0].pair[1] = 0.3f;
		place[1].pair[0] = 0.2f; place[1].pair[1] = 0.9f;
		place[2].pair[0] = 1.0f; place[2].pair[1] = 0.0f;
		place[3].pair[0] = 0.5f; place[3].pair[1] = 0.5f;
		current = place[0];
		for (call = 0; call < 400; call++)
		{
			unsigned long frames = call % 7 == 3 ? 37 : call % 13 == 6 ? 2 : HRTF_SIMD_FRAMES;
			unsigned long ramp = call % 5 == 0 ? 0 : call % 5 == 1 ? frames / 3 : call % 5 == 2 ? frames * 2 : frames;
			float mix = call % 9 == 4 ? 0.2f : 1.0f, ramp_mix = call % 9 == 4 ? 0.01f : 0.0f;

			output_channels = call % 11 < 6 ? 2 : 6;
			random_state = 900 + call;
			if (call % 50 < 30)
				for (frame = 0; frame < (int)frames; frame++)
					signal[frame] = 0.25f * (float)random_uniform();
			else
				memset(signal, 0, sizeof(signal));
			memset(out, 0, sizeof(out));
			hrtf_run(&current, kept, bands, signal, out, frames, ramp, &place[call % 4], mix, ramp_mix, 1.0f);
			fwrite(out, sizeof(float), frames * output_channels, stdout);
			fwrite(&current, sizeof(current), 1, stdout);
			fwrite(kept, sizeof(kept), 1, stdout);
			fwrite(bands, sizeof(bands), 1, stdout);
		}
		output_channels = 2;
		return 0;
	}
	/* "bench [voices] [out of earshot] [indoor|outdoor] [hrtf] [spread|mixed]":
	through the HRTF, the 3D voices'; spread or mixed, placed stereo voices */
	CASE("bench")
	{
		hrtf_initialize();
		hrtf_enabled = argc > 5 && !strcmp(argv[5], "hrtf");
		/* (a sixth: "spread", the 3D voices placed stereo ones spread;
		"mixed", mixed to one) */
		scene_stereo = argc > 6 && (!strcmp(argv[6], "spread") || !strcmp(argv[6], "mixed"));
		stereo_spread = argc > 6 && !strcmp(argv[6], "mixed") ? 0.0f : STEREO_SPREAD_DEFAULT;
		bench(argc > 2 ? strtoul(argv[2], NULL, 0) : 24, argc > 3 ? strtoul(argv[3], NULL, 0) : 16,
			argc > 4 && !strcmp(argv[4], "indoor"), 10.0);
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
