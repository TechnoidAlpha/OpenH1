/*
DSOUND_SDL.C

Xbox DirectSound for the Linux build: a software mixer on an SDL3 audio
stream.

The game plays everything through DirectSound streams: 16-bit stereo PCM
(music and other uncompressed sounds) and Xbox ADPCM, mono or stereo, at 22
or 44 kHz. A packet is decoded to 16-bit PCM when the game submits it, since
the sound cache may reuse its memory once the packet completes. The mixer
runs on SDL's audio thread; for every voice it resamples to the output rate
with a windowed sinc low pass (which is how SetFrequency changes pitch;
resampling) and applies:
	- the stream volume (millibels),
	- the front left and right mix bin volumes of 2D voices,
	- for 3D voices, DirectSound's inverse distance rolloff between the
	  minimum and maximum distance, an equal power pan from the source's
	  direction in listener space, and the I3DL2 direct path, obstruction
	  and occlusion levels, their high frequency levels a low pass at the
	  environment's HF reference: a sound behind a wall is muffled;
	- for 3D voices, DirectSound's Doppler shift from the velocities the
	  game gives the voice and the listener (doppler).
3D voices also send to an I3DL2 reverb of the environment the listener is in
(reverb), through the Xbox's own resampler (send_phases), at twice their
room level and distance rolloff. Each gain to a mix bin is played as the
Xbox played it, silent under -57 dB (voice_level; a 3D voice's by its volume
and rolloff together, and its direct path's with its direct level).
Cones are not modelled (no sound of the maps has one). The mix plays at the
Xbox's output level, half the voices' sum, and a look-ahead
limiter keeps it under full scale (limit). A voice the game cuts off while
it plays fades out over 5 ms rather than stopping dead, which clicked
(voice_cut). On stereo and 5.1 (audio.spatial:
"auto", as the Xbox; spatial_hrtf), and in the VR mode with
vr.hrtf, a 3D voice goes to each ear through a model of a head instead
of the pan (hrtf), as the Xbox's DirectSound put its 3D voices through its
HRTF; 2D voices (the menus, the music, the HUD) are as they were. A stereo
voice the game places in the world (a mod's stereo gunfire or engine in
place of a mono one, sound_manager.c's sound_stereo_placed) is a 3D voice
whatever its channels, heard from where it is (voice_in_world): its two
channels spread either side of its place, each its own way through the HRTF
or the pan, narrowing to its place with distance (audio.stereo_spread,
stereo_spread_angle), or, at a spread of 0, mixed to one channel at the voice
and heard as a mono 3D voice is.

The output is stereo or 5.1 (audio.channels; "auto": 5.1 on a device of
six channels or more, as the host's SDL reports it, output_channels_choose).
For 5.1 the speaker config reports AC-3, as an Xbox set to Dolby Digital
does: the game then sends its 2D voices to the center and back mix bins too
(dsound_initialize_channel: a mono one at half to the front three, a stereo
one whole to the front pair and at half to the back pair), 3D voices play
from the front and back pairs as the Xbox's did (surround_split), and the
reverb plays from the front and back pairs. The mix bins 0-5 are in SDL's 5.1 order (FL, FR, FC, LFE, BL,
BR), so bin n is output channel n. The game sends nothing to the LFE bin;
what is sent to it plays below 120 Hz, as the Xbox's AC-3 carried it (lfe).
Stereo output mixes exactly as before.

Packets the mixer has finished are completed from DirectSoundDoWork, which
the game calls every frame, and from Flush, never from the audio thread:
the game's completion callback is not meant to run concurrently with it.

The mixer never waits for the game's threads (the hand-off): what the game
sets and submits goes to its own side of each voice, under voices_lock, and
the mixer takes it over to its side at the start of each mix, if the lock is
free; if a game thread holds it, the mixer mixes what it took last time and
takes the changes at the next mix.

Without an audio device, a clock thread runs the same mixer into a scratch
buffer, so streams still drain at their real rate.

audio.volume sets the master volume (default 1.0); audio.reverb = false
turns the reverb off, and audio.doppler = false the Doppler shift;
audio.listening_mode "night" keeps the dialogue clear at a low volume (night_mix);
audio.spatial chooses the HRTF or the pan ("auto", "headphones", "speakers"),
or the HRTF over two speakers through a crosstalk canceller ("transaural");
audio.hrtf_file fits the HRTF to a SOFA file's measured responses in place of the
Xbox's (hrtf_load, hrtf_fit);
audio.resampler chooses the Xbox's low pass ("xbox"), the mixer's sinc one
("sinc") or between neighbouring frames ("linear"); audio.enabled = false skips opening a device;
audio.channels chooses stereo or 5.1; audio.stereo_spread how far apart a
placed stereo voice's channels are heard (0 to 1)
(port_config.c). For automated tests, debug.audio_record records the mix to a
WAV file (every channel in float, before the limiter; or with
debug.audio_record_format "stereo16" 16-bit stereo as heard) and debug.audio_log logs the 3D voices' places
and gains (record, voices_log).
*/

#include "platform.h"
#include "sdl_platform.h"
#include "port_config.h"
#include "voice_audio.h"
#include "hrtf_sofa.h"
#include "dsound_acoustic.h"

#include <SDL3/SDL.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define OUTPUT_RATE 48000
#define OUTPUT_CHANNELS 2 /* the stereo mix's, and the reverb's outputs */
#define MAXIMUM_OUTPUT_CHANNELS 8
#define MAXIMUM_STREAM_PACKETS 64
#define MIX_CHUNK_FRAMES 1024
/* audio.propagation "enhanced" (S4): a voice's signal kept for its early
reflections (a power of two over ECHO_FARTHEST and a mix's frames), and the
latest a reflection comes after the direct sound (80 ms; inhouse, a distant
wall's echo, as the voice's echo_longest asks, at most ECHO_FARTHEST) */
#define ECHO_FRAMES 32768
#define ECHO_LONGEST 3840
#define ECHO_FARTHEST 28672
/* the frames a voice cut off fades out over (voice_cut): 5 ms */
#define CUT_FADE_FRAMES 240

/* the frames a voice's volume, pan, pitch, low passes and way through the
HRTF take to move to new ones: 64 (1.3 ms), however many frames the mixes
have, a ramp going on from one mix to the next (mix_voice). An Xbox's take 1
to 2 ms (recorded: a step of each settles from 10% to 90% within them, a
step of the position through its HRTF too) */
#define PARAMETER_RAMP_FRAMES 64

#define XBOX_ADPCM_BLOCK_BYTES 36
#define XBOX_ADPCM_BLOCK_SAMPLES 64

/* the resampler (resampling) */
#define RESAMPLER_ZERO_CROSSINGS 24
#define RESAMPLER_TABLE_STEPS 256
#define RESAMPLER_CUTOFF 0.96
#define RESAMPLER_KAISER_BETA 6.5
/* (4: the game's own highest frequency, 4 times the output rate) */
#define RESAMPLER_MAXIMUM_STRETCH 4
/* (the frames a low pass narrowed the most reaches, 2 x RESAMPLER_ZERO_CROSSINGS
x RESAMPLER_MAXIMUM_STRETCH, and the one it is at, rounded up) */
#define RESAMPLER_HISTORY 256
/* the Xbox's resampler, which a voice's reverb send goes through
(send_phases): a low pass of SEND_ZERO_CROSSINGS source frames each side, in
SEND_TAPS taps (whole vectors: those past it are 0) */
#define SEND_ZERO_CROSSINGS 3
#define SEND_TAPS 8
/* the Xbox's resampler on a voice's direct path (audio.resampler "xbox":
direct_phases): its low pass as recorded (direct_kernel), DIRECT_ZERO_CROSSINGS
source frames each side, in DIRECT_TAPS taps, a polynomial of DIRECT_KERNEL_ORDER
in each frame */
#define DIRECT_ZERO_CROSSINGS 4
#define DIRECT_KERNEL_ORDER 5
#define DIRECT_TAPS 8

/* the Xbox's quietest levels (voice_level): below VOICE_LEVEL_KNEE (a gain,
-43.84 dB) a level is VOICE_LEVEL_STEP of full scale a decibel above
VOICE_LEVEL_SILENT (-57 dB), where it is silent */
#define VOICE_LEVEL_KNEE 0.0064242f
#define VOICE_LEVEL_STEP (1.0f / 2048.0f)
#define VOICE_LEVEL_SILENT 57.0f
/* a 3D voice's level under voice_level: its volume and distance rolloff at
VOICE_LEVEL_3D times (its direct path's with its direct level), the rest of
its gains after it (voice_gains); its reverb send is VOICE_LEVEL_3D times its
room level and distance rolloff */
#define VOICE_LEVEL_3D 2.0f

/* the Doppler shift (doppler): the speed of sound (metres a second), the
Doppler factor (DirectSound's default, which the game keeps), and the most a
voice is shifted either way (an octave) */
#define DOPPLER_SPEED_OF_SOUND 343.0f
#define DOPPLER_FACTOR 1.0f
#define DOPPLER_MAXIMUM_RATIO 2.0f

/* inhouse (survey #11, dsound_sdl_set_arrival_delay): a far sound heard as
late as its distance past ARRIVAL_NEAR (metres) takes sound to travel, at
most ARRIVAL_LONGEST (s): gunfire across a beach landing after its flash,
as thunder does, without the late cue harming play */
#define ARRIVAL_NEAR 30.0f
#define ARRIVAL_LONGEST 0.2f

/* the HRTF (hrtf): the frames each ear keeps for its delay, the distance
within which a sound's direction fades out (world units), the bands each
ear's level is set in (HRTF_BANDS, split at hrtf_crossovers), and the
directions the table (hrtf_table) holds: every 15 degrees round from ahead
to behind, at 40, 20 and 0 degrees below and above. Measured on an Xbox
(see the HRTF's comment below) */
#define HRTF_FRAMES 64
/* (a run's line: its kept frames, its mix's, and room for the four-frame
reads past the last, hrtf_run_held_sse) */
#define HRTF_LINE (HRTF_FRAMES + MIX_CHUNK_FRAMES + 4)
#define HRTF_NEAR 0.25f
#define HRTF_BANDS 9
#define HRTF_AZIMUTHS 13
#define HRTF_ELEVATIONS 7
/* the crossfade between the pan and the HRTF when the choice changes
(audio.spatial): 100 ms */
#define HRTF_FADE_FRAMES 4800
/* audio.stereo_spread's default, and the most a placed stereo voice's
channels are heard either side of it, 45 degrees (stereo_spread_angle) */
#define STEREO_SPREAD_DEFAULT 0.5f
#define STEREO_SPREAD_MAXIMUM_ANGLE 0.78539816f
/* a wide mono voice's second side (inhouse: a vehicle's engine,
voice_acoustic's width): the voice through two allpasses in series (their
delays, frames, about 1.4 and 3.1 ms at 48 kHz, and gain), so that the two
sides are heard as two parts of a body, not one sound twice, each at
1/sqrt 2 so that the voice's power is the point's at any width */
#define WIDTH_LINE_FIRST 67
#define WIDTH_LINE_SECOND 151
#define WIDTH_ALLPASS_GAIN 0.5f
#if defined(__GNUC__) || defined(__clang__)
#define RESAMPLER_ALIGNED __attribute__((aligned(16)))
#else
#define RESAMPLER_ALIGNED
#endif

/* Upgrade #4A: 64-tap minimum-phase FIR HRTF grid (11 elevations -75..+75
every 15 degrees + 2 poles, 25 azimuths 0..180 every 7.5 degrees = 277
directions) and Upgrade #4B: 1st-Order Ambisonics (FOA) 96-tap binaural FIR */
#define HRTF_FIR_TAPS 64
#define HRTF_FIR_ELEVATIONS 11
#define HRTF_FIR_AZIMUTHS 25
#define HRTF_FIR_FFT 512
#define FOA_HRTF_TAPS 96
typedef char hrtf_fir_taps_eq_frames[HRTF_FIR_TAPS == HRTF_FRAMES ? 1 : -1];

/* Upgrade #4C: portable 4-wide SIMD plus explicit 3-tier SIMD backends
(x86-64 runtime-dispatched AVX2 + baseline SSE2, ARM64 NEON, scalar fallback).
All headers live after #define OUTPUT_RATE so tools/harness/tests/test_mixer.py
picks them up when slicing the mixer. */
#if defined(__clang__) || (defined(__GNUC__) && __GNUC__ >= 12)
#define DSP_HAVE_SIMD 1
typedef float dsp_v4f __attribute__((vector_size(16)));
typedef float dsp_v4fu __attribute__((vector_size(16), aligned(4)));
typedef int32_t dsp_v4i __attribute__((vector_size(16)));
typedef uint32_t dsp_v4u __attribute__((vector_size(16)));

static dsp_v4f dsp_splat4(float value)
{
	dsp_v4f result = { value, value, value, value };

	return result;
}

static dsp_v4f dsp_set4(float a, float b, float c, float d)
{
	dsp_v4f result = { a, b, c, d };

	return result;
}

static dsp_v4f dsp_loadu4(const float *pointer)
{
	dsp_v4f value;

	memcpy(&value, pointer, sizeof(value));
	return value;
}

static void dsp_storeu4(float *pointer, dsp_v4f value)
{
	memcpy(pointer, &value, sizeof(value));
}

/* flush_denormal's four at once: any lane with |x| < 1e-20f becomes +0.0f
(bit-identical to _mm_andnot_ps(_mm_cmplt_ps(abs, 1e-20f), value)) */
static dsp_v4f dsp_flush4(dsp_v4f value)
{
	dsp_v4u bits, abs_mask = { 0x7fffffffu, 0x7fffffffu, 0x7fffffffu, 0x7fffffffu };
	dsp_v4f size, tiny = { 1.0e-20f, 1.0e-20f, 1.0e-20f, 1.0e-20f };
	dsp_v4i is_small;

	memcpy(&bits, &value, sizeof(bits));
	bits &= abs_mask;
	memcpy(&size, &bits, sizeof(size));
	is_small = (size < tiny);
	memcpy(&bits, &value, sizeof(bits));
	bits &= ~(dsp_v4u)is_small;
	memcpy(&value, &bits, sizeof(value));
	return value;
}
#else
#define DSP_HAVE_SIMD 0
#endif

#if defined(__SSE2__)
#include <emmintrin.h>
#define DSP_HAVE_SSE2 1
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define DSP_HAVE_AVX2 1
#else
#define DSP_HAVE_AVX2 0
#endif
#define DSP_HAVE_NEON 0
#elif defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#define DSP_HAVE_SSE2 0
#define DSP_HAVE_AVX2 0
#define DSP_HAVE_NEON 1
#else
#define DSP_HAVE_SSE2 0
#define DSP_HAVE_AVX2 0
#define DSP_HAVE_NEON 0
#endif

#if DSP_HAVE_AVX2
/* X32-safe runtime AVX2 detection via inline cpuid + xgetbv(0) (never calls
__builtin_cpu_supports, needs no libgcc, touches no %fs/%gs; matches acoustic.c) */
static int dsp_cpu_has_avx2(void)
{
	static int cached = -1;
	int state = __atomic_load_n(&cached, __ATOMIC_RELAXED);
	uint32_t eax, ebx, ecx, edx;
	int result = 0;

	if (state >= 0)
		return state;
	__asm__ __volatile__("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0u), "c"(0u));
	if (eax >= 7u)
	{
		__asm__ __volatile__("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1u), "c"(0u));
		if ((ecx & ((1u << 27) | (1u << 28))) == ((1u << 27) | (1u << 28)))
		{
			/* xgetbv(0): check OS enabled XMM (bit 1) + YMM (bit 2) state */
			__asm__ __volatile__(".byte 0x0f, 0x01, 0xd0" : "=a"(eax), "=d"(edx) : "c"(0u));
			if ((eax & 0x6u) == 0x6u)
			{
				__asm__ __volatile__("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(7u), "c"(0u));
				result = (ebx & (1u << 5)) != 0u ? 1 : 0;
			}
		}
	}
	__atomic_store_n(&cached, result, __ATOMIC_RELAXED);
	return result;
}

static float __attribute__((target("avx2"))) dsp_hsum8_avx2(__m256 v)
{
	__m128 lo = _mm256_castps256_ps128(v);
	__m128 hi = _mm256_extractf128_ps(v, 1);
	__m128 s = _mm_add_ps(lo, hi);
	__m128 s2 = _mm_add_ps(s, _mm_movehl_ps(s, s));
	__m128 sh = _mm_shuffle_ps(s2, s2, 1);

	return _mm_cvtss_f32(_mm_add_ss(s2, sh));
}

static __m128 __attribute__((target("avx2"))) dsp_hsum4x8_avx2(__m256 a, __m256 b, __m256 c, __m256 d)
{
	__m128 s0 = _mm_add_ps(_mm256_castps256_ps128(a), _mm256_extractf128_ps(a, 1));
	__m128 s1 = _mm_add_ps(_mm256_castps256_ps128(b), _mm256_extractf128_ps(b, 1));
	__m128 s2 = _mm_add_ps(_mm256_castps256_ps128(c), _mm256_extractf128_ps(c, 1));
	__m128 s3 = _mm_add_ps(_mm256_castps256_ps128(d), _mm256_extractf128_ps(d, 1));

	_MM_TRANSPOSE4_PS(s0, s1, s2, s3);
	return _mm_add_ps(_mm_add_ps(s0, s1), _mm_add_ps(s2, s3));
}

static __m256 __attribute__((target("avx2"))) dsp_flush8_avx2(__m256 value, __m256 abs_mask, __m256 tiny)
{
	__m256 size = _mm256_and_ps(value, abs_mask);
	__m256 small = _mm256_cmp_ps(size, tiny, _CMP_LT_OQ);

	return _mm256_andnot_ps(small, value);
}

/* 4-frame blocked dual-ear FIR convolution (AVX2, non-fused): loads each 8-tap
filter chunk once for 4 consecutive frames and shares input x across both ears */
static void __attribute__((target("avx2"))) dsp_fir2_block_avx2(const float *in, const float *h0, const float *h1,
	float *out0, float *out1, unsigned long frames, int taps)
{
	unsigned long f = 0;
	int k;

	for (; f + 4 <= frames; f += 4)
	{
		__m256 l0 = _mm256_setzero_ps(), l1 = l0, l2 = l0, l3 = l0;
		__m256 r0 = l0, r1 = l0, r2 = l0, r3 = l0;
		const float *x0 = in + f;

		for (k = 0; k + 8 <= taps; k += 8)
		{
			__m256 vh0 = _mm256_loadu_ps(h0 + k);
			__m256 vh1 = _mm256_loadu_ps(h1 + k);
			__m256 vx;

			vx = _mm256_loadu_ps(x0 + k);
			l0 = _mm256_add_ps(l0, _mm256_mul_ps(vx, vh0));
			r0 = _mm256_add_ps(r0, _mm256_mul_ps(vx, vh1));
			vx = _mm256_loadu_ps(x0 + 1 + k);
			l1 = _mm256_add_ps(l1, _mm256_mul_ps(vx, vh0));
			r1 = _mm256_add_ps(r1, _mm256_mul_ps(vx, vh1));
			vx = _mm256_loadu_ps(x0 + 2 + k);
			l2 = _mm256_add_ps(l2, _mm256_mul_ps(vx, vh0));
			r2 = _mm256_add_ps(r2, _mm256_mul_ps(vx, vh1));
			vx = _mm256_loadu_ps(x0 + 3 + k);
			l3 = _mm256_add_ps(l3, _mm256_mul_ps(vx, vh0));
			r3 = _mm256_add_ps(r3, _mm256_mul_ps(vx, vh1));
		}
		_mm_storeu_ps(out0 + f, dsp_hsum4x8_avx2(l0, l1, l2, l3));
		_mm_storeu_ps(out1 + f, dsp_hsum4x8_avx2(r0, r1, r2, r3));
		if (k < taps)
		{
			int j;

			for (; k < taps; k++)
			{
				float c0 = h0[k], c1 = h1[k];

				for (j = 0; j < 4; j++)
				{
					float xv = x0[j + k];

					out0[f + (unsigned long)j] += xv * c0;
					out1[f + (unsigned long)j] += xv * c1;
				}
			}
		}
	}
	for (; f < frames; f++)
	{
		__m256 s0a = _mm256_setzero_ps(), s0b = s0a, s1a = s0a, s1b = s0a;
		const float *x = in + f;
		float o0, o1;

		for (k = 0; k + 16 <= taps; k += 16)
		{
			__m256 xa = _mm256_loadu_ps(x + k);
			__m256 xb = _mm256_loadu_ps(x + k + 8);

			s0a = _mm256_add_ps(s0a, _mm256_mul_ps(xa, _mm256_loadu_ps(h0 + k)));
			s1a = _mm256_add_ps(s1a, _mm256_mul_ps(xa, _mm256_loadu_ps(h1 + k)));
			s0b = _mm256_add_ps(s0b, _mm256_mul_ps(xb, _mm256_loadu_ps(h0 + k + 8)));
			s1b = _mm256_add_ps(s1b, _mm256_mul_ps(xb, _mm256_loadu_ps(h1 + k + 8)));
		}
		for (; k + 8 <= taps; k += 8)
		{
			__m256 xa = _mm256_loadu_ps(x + k);

			s0a = _mm256_add_ps(s0a, _mm256_mul_ps(xa, _mm256_loadu_ps(h0 + k)));
			s1a = _mm256_add_ps(s1a, _mm256_mul_ps(xa, _mm256_loadu_ps(h1 + k)));
		}
		o0 = dsp_hsum8_avx2(_mm256_add_ps(s0a, s0b));
		o1 = dsp_hsum8_avx2(_mm256_add_ps(s1a, s1b));
		for (; k < taps; k++)
		{
			float xv = x[k];

			o0 += xv * h0[k];
			o1 += xv * h1[k];
		}
		out0[f] = o0;
		out1[f] = o1;
	}
}

/* 4-frame blocked dual-ear FIR accumulating into interleaved stereo output */
static void __attribute__((target("avx2"))) dsp_fir2_accum_interleaved_avx2(const float *in, const float *h0,
	const float *h1, float *output, unsigned long frames, int taps)
{
	unsigned long f = 0;
	int k;

	for (; f + 4 <= frames; f += 4)
	{
		__m256 l0 = _mm256_setzero_ps(), l1 = l0, l2 = l0, l3 = l0;
		__m256 r0 = l0, r1 = l0, r2 = l0, r3 = l0;
		const float *x0 = in + f;
		__m128 res_l, res_r, p0, p1;
		float *dst = output + f * 2;

		for (k = 0; k + 8 <= taps; k += 8)
		{
			__m256 vh0 = _mm256_loadu_ps(h0 + k);
			__m256 vh1 = _mm256_loadu_ps(h1 + k);
			__m256 vx;

			vx = _mm256_loadu_ps(x0 + k);
			l0 = _mm256_add_ps(l0, _mm256_mul_ps(vx, vh0));
			r0 = _mm256_add_ps(r0, _mm256_mul_ps(vx, vh1));
			vx = _mm256_loadu_ps(x0 + 1 + k);
			l1 = _mm256_add_ps(l1, _mm256_mul_ps(vx, vh0));
			r1 = _mm256_add_ps(r1, _mm256_mul_ps(vx, vh1));
			vx = _mm256_loadu_ps(x0 + 2 + k);
			l2 = _mm256_add_ps(l2, _mm256_mul_ps(vx, vh0));
			r2 = _mm256_add_ps(r2, _mm256_mul_ps(vx, vh1));
			vx = _mm256_loadu_ps(x0 + 3 + k);
			l3 = _mm256_add_ps(l3, _mm256_mul_ps(vx, vh0));
			r3 = _mm256_add_ps(r3, _mm256_mul_ps(vx, vh1));
		}
		res_l = dsp_hsum4x8_avx2(l0, l1, l2, l3);
		res_r = dsp_hsum4x8_avx2(r0, r1, r2, r3);
		p0 = _mm_unpacklo_ps(res_l, res_r);
		p1 = _mm_unpackhi_ps(res_l, res_r);
		_mm_storeu_ps(dst, _mm_add_ps(_mm_loadu_ps(dst), p0));
		_mm_storeu_ps(dst + 4, _mm_add_ps(_mm_loadu_ps(dst + 4), p1));
		if (k < taps)
		{
			int j;

			for (; k < taps; k++)
			{
				float c0 = h0[k], c1 = h1[k];

				for (j = 0; j < 4; j++)
				{
					float xv = x0[j + k];

					dst[j * 2] += xv * c0;
					dst[j * 2 + 1] += xv * c1;
				}
			}
		}
	}
	for (; f < frames; f++)
	{
		__m256 s0a = _mm256_setzero_ps(), s0b = s0a, s1a = s0a, s1b = s0a;
		const float *x = in + f;
		float o0, o1;

		for (k = 0; k + 16 <= taps; k += 16)
		{
			__m256 xa = _mm256_loadu_ps(x + k);
			__m256 xb = _mm256_loadu_ps(x + k + 8);

			s0a = _mm256_add_ps(s0a, _mm256_mul_ps(xa, _mm256_loadu_ps(h0 + k)));
			s1a = _mm256_add_ps(s1a, _mm256_mul_ps(xa, _mm256_loadu_ps(h1 + k)));
			s0b = _mm256_add_ps(s0b, _mm256_mul_ps(xb, _mm256_loadu_ps(h0 + k + 8)));
			s1b = _mm256_add_ps(s1b, _mm256_mul_ps(xb, _mm256_loadu_ps(h1 + k + 8)));
		}
		for (; k + 8 <= taps; k += 8)
		{
			__m256 xa = _mm256_loadu_ps(x + k);

			s0a = _mm256_add_ps(s0a, _mm256_mul_ps(xa, _mm256_loadu_ps(h0 + k)));
			s1a = _mm256_add_ps(s1a, _mm256_mul_ps(xa, _mm256_loadu_ps(h1 + k)));
		}
		o0 = dsp_hsum8_avx2(_mm256_add_ps(s0a, s0b));
		o1 = dsp_hsum8_avx2(_mm256_add_ps(s1a, s1b));
		for (; k < taps; k++)
		{
			float xv = x[k];

			o0 += xv * h0[k];
			o1 += xv * h1[k];
		}
		output[f * 2] += o0;
		output[f * 2 + 1] += o1;
	}
}

/* single-pass 4-filter crossfaded FIR sharing input loads across old & new ears */
static void __attribute__((target("avx2"))) dsp_fir4_crossfade_block_avx2(const float *in, const float *old0,
	const float *old1, const float *new0, const float *new1, float *out0, float *out1, unsigned long frames,
	float share, int taps)
{
	unsigned long f;
	int k;

	for (f = 0; f < frames; f++)
	{
		__m256 so0a = _mm256_setzero_ps(), so0b = so0a, so1a = so0a, so1b = so0a;
		__m256 sn0a = so0a, sn0b = so0a, sn1a = so0a, sn1b = so0a;
		const float *x = in + f;
		float o0, o1, n0, n1, alpha = (float)(f + 1) * share, inv = 1.0f - alpha;

		for (k = 0; k + 16 <= taps; k += 16)
		{
			__m256 xa = _mm256_loadu_ps(x + k);
			__m256 xb = _mm256_loadu_ps(x + k + 8);

			so0a = _mm256_add_ps(so0a, _mm256_mul_ps(xa, _mm256_loadu_ps(old0 + k)));
			so1a = _mm256_add_ps(so1a, _mm256_mul_ps(xa, _mm256_loadu_ps(old1 + k)));
			sn0a = _mm256_add_ps(sn0a, _mm256_mul_ps(xa, _mm256_loadu_ps(new0 + k)));
			sn1a = _mm256_add_ps(sn1a, _mm256_mul_ps(xa, _mm256_loadu_ps(new1 + k)));
			so0b = _mm256_add_ps(so0b, _mm256_mul_ps(xb, _mm256_loadu_ps(old0 + k + 8)));
			so1b = _mm256_add_ps(so1b, _mm256_mul_ps(xb, _mm256_loadu_ps(old1 + k + 8)));
			sn0b = _mm256_add_ps(sn0b, _mm256_mul_ps(xb, _mm256_loadu_ps(new0 + k + 8)));
			sn1b = _mm256_add_ps(sn1b, _mm256_mul_ps(xb, _mm256_loadu_ps(new1 + k + 8)));
		}
		for (; k + 8 <= taps; k += 8)
		{
			__m256 xa = _mm256_loadu_ps(x + k);

			so0a = _mm256_add_ps(so0a, _mm256_mul_ps(xa, _mm256_loadu_ps(old0 + k)));
			so1a = _mm256_add_ps(so1a, _mm256_mul_ps(xa, _mm256_loadu_ps(old1 + k)));
			sn0a = _mm256_add_ps(sn0a, _mm256_mul_ps(xa, _mm256_loadu_ps(new0 + k)));
			sn1a = _mm256_add_ps(sn1a, _mm256_mul_ps(xa, _mm256_loadu_ps(new1 + k)));
		}
		o0 = dsp_hsum8_avx2(_mm256_add_ps(so0a, so0b));
		o1 = dsp_hsum8_avx2(_mm256_add_ps(so1a, so1b));
		n0 = dsp_hsum8_avx2(_mm256_add_ps(sn0a, sn0b));
		n1 = dsp_hsum8_avx2(_mm256_add_ps(sn1a, sn1b));
		for (; k < taps; k++)
		{
			float xv = x[k];

			o0 += xv * old0[k];
			o1 += xv * old1[k];
			n0 += xv * new0[k];
			n1 += xv * new1[k];
		}
		out0[f] = o0 * inv + n0 * alpha;
		out1[f] = o1 * inv + n1 * alpha;
	}
}

/* 4-frame blocked 2x2 MIMO crosstalk canceller FIR (AVX2) */
static void __attribute__((target("avx2"))) dsp_transaural_block_avx2(const float *x0, const float *x1,
	const float *h00, const float *h01, const float *h10, const float *h11, float *output, unsigned long frames,
	int taps)
{
	unsigned long f = 0;
	int k;

	for (; f + 4 <= frames; f += 4)
	{
		__m256 l0 = _mm256_setzero_ps(), l1 = l0, l2 = l0, l3 = l0;
		__m256 r0 = l0, r1 = l0, r2 = l0, r3 = l0;
		const float *p0 = x0 + f, *p1 = x1 + f;
		__m128 res_l, res_r, out_lo, out_hi;
		float *dst = output + f * 2;

		for (k = 0; k + 8 <= taps; k += 8)
		{
			__m256 vh00 = _mm256_loadu_ps(h00 + k), vh10 = _mm256_loadu_ps(h10 + k);
			__m256 vh01 = _mm256_loadu_ps(h01 + k), vh11 = _mm256_loadu_ps(h11 + k);
			__m256 vx;

			vx = _mm256_loadu_ps(p0 + k);
			l0 = _mm256_add_ps(l0, _mm256_mul_ps(vx, vh00));
			r0 = _mm256_add_ps(r0, _mm256_mul_ps(vx, vh10));
			vx = _mm256_loadu_ps(p0 + 1 + k);
			l1 = _mm256_add_ps(l1, _mm256_mul_ps(vx, vh00));
			r1 = _mm256_add_ps(r1, _mm256_mul_ps(vx, vh10));
			vx = _mm256_loadu_ps(p0 + 2 + k);
			l2 = _mm256_add_ps(l2, _mm256_mul_ps(vx, vh00));
			r2 = _mm256_add_ps(r2, _mm256_mul_ps(vx, vh10));
			vx = _mm256_loadu_ps(p0 + 3 + k);
			l3 = _mm256_add_ps(l3, _mm256_mul_ps(vx, vh00));
			r3 = _mm256_add_ps(r3, _mm256_mul_ps(vx, vh10));

			vx = _mm256_loadu_ps(p1 + k);
			l0 = _mm256_add_ps(l0, _mm256_mul_ps(vx, vh01));
			r0 = _mm256_add_ps(r0, _mm256_mul_ps(vx, vh11));
			vx = _mm256_loadu_ps(p1 + 1 + k);
			l1 = _mm256_add_ps(l1, _mm256_mul_ps(vx, vh01));
			r1 = _mm256_add_ps(r1, _mm256_mul_ps(vx, vh11));
			vx = _mm256_loadu_ps(p1 + 2 + k);
			l2 = _mm256_add_ps(l2, _mm256_mul_ps(vx, vh01));
			r2 = _mm256_add_ps(r2, _mm256_mul_ps(vx, vh11));
			vx = _mm256_loadu_ps(p1 + 3 + k);
			l3 = _mm256_add_ps(l3, _mm256_mul_ps(vx, vh01));
			r3 = _mm256_add_ps(r3, _mm256_mul_ps(vx, vh11));
		}
		res_l = dsp_hsum4x8_avx2(l0, l1, l2, l3);
		res_r = dsp_hsum4x8_avx2(r0, r1, r2, r3);
		out_lo = _mm_unpacklo_ps(res_l, res_r);
		out_hi = _mm_unpackhi_ps(res_l, res_r);
		_mm_storeu_ps(dst, _mm_add_ps(_mm_loadu_ps(dst), out_lo));
		_mm_storeu_ps(dst + 4, _mm_add_ps(_mm_loadu_ps(dst + 4), out_hi));
		if (k < taps)
		{
			int j;

			for (; k < taps; k++)
			{
				float c00 = h00[k], c01 = h01[k], c10 = h10[k], c11 = h11[k];

				for (j = 0; j < 4; j++)
				{
					float a = p0[j + k], b = p1[j + k];

					dst[j * 2] += a * c00 + b * c01;
					dst[j * 2 + 1] += a * c10 + b * c11;
				}
			}
		}
	}
	for (; f < frames; f++)
	{
		__m256 s0 = _mm256_setzero_ps(), s1 = s0;
		const float *p0 = x0 + f, *p1 = x1 + f;
		float o0, o1;

		for (k = 0; k + 8 <= taps; k += 8)
		{
			__m256 v0 = _mm256_loadu_ps(p0 + k), v1 = _mm256_loadu_ps(p1 + k);

			s0 = _mm256_add_ps(s0, _mm256_add_ps(_mm256_mul_ps(v0, _mm256_loadu_ps(h00 + k)),
				_mm256_mul_ps(v1, _mm256_loadu_ps(h01 + k))));
			s1 = _mm256_add_ps(s1, _mm256_add_ps(_mm256_mul_ps(v0, _mm256_loadu_ps(h10 + k)),
				_mm256_mul_ps(v1, _mm256_loadu_ps(h11 + k))));
		}
		o0 = dsp_hsum8_avx2(s0);
		o1 = dsp_hsum8_avx2(s1);
		for (; k < taps; k++)
		{
			float a = p0[k], b = p1[k];

			o0 += a * h00[k] + b * h01[k];
			o1 += a * h10[k] + b * h11[k];
		}
		output[f * 2] += o0;
		output[f * 2 + 1] += o1;
	}
}

static float __attribute__((target("avx2"))) dsp_resampler_dot_avx2(const float *frames, const float *weights,
	const float *deltas, float blend, int taps)
{
	__m256 sum = _mm256_setzero_ps();
	__m256 vb = _mm256_set1_ps(blend);
	int tap;

	for (tap = 0; tap + 8 <= taps; tap += 8)
	{
		__m256 w = _mm256_add_ps(_mm256_loadu_ps(weights + tap),
			_mm256_mul_ps(_mm256_loadu_ps(deltas + tap), vb));

		sum = _mm256_add_ps(sum, _mm256_mul_ps(_mm256_loadu_ps(frames + tap), w));
	}
	return dsp_hsum8_avx2(sum);
}

static void __attribute__((target("avx2"))) dsp_resampler_dot2_avx2(const float *left_frames, const float *right_frames,
	const float *weights, const float *deltas, float blend, int taps, float *left, float *right)
{
	__m256 ls = _mm256_setzero_ps(), rs = ls;
	__m256 vb = _mm256_set1_ps(blend);
	int tap;

	for (tap = 0; tap + 8 <= taps; tap += 8)
	{
		__m256 w = _mm256_add_ps(_mm256_loadu_ps(weights + tap),
			_mm256_mul_ps(_mm256_loadu_ps(deltas + tap), vb));

		ls = _mm256_add_ps(ls, _mm256_mul_ps(_mm256_loadu_ps(left_frames + tap), w));
		rs = _mm256_add_ps(rs, _mm256_mul_ps(_mm256_loadu_ps(right_frames + tap), w));
	}
	*left = dsp_hsum8_avx2(ls);
	*right = dsp_hsum8_avx2(rs);
}

static void __attribute__((target("avx2"))) dsp_blend2_avx2(const float *a0, const float *b0, const float *a1,
	const float *b1, float *out0, float *out1, float t, int count)
{
	__m256 vt = _mm256_set1_ps(t);
	int i;

	for (i = 0; i + 8 <= count; i += 8)
	{
		__m256 la = _mm256_loadu_ps(a0 + i), lb = _mm256_loadu_ps(b0 + i);
		__m256 ra = _mm256_loadu_ps(a1 + i), rb = _mm256_loadu_ps(b1 + i);

		_mm256_storeu_ps(out0 + i, _mm256_add_ps(la, _mm256_mul_ps(_mm256_sub_ps(lb, la), vt)));
		_mm256_storeu_ps(out1 + i, _mm256_add_ps(ra, _mm256_mul_ps(_mm256_sub_ps(rb, ra), vt)));
	}
	for (; i < count; i++)
	{
		out0[i] = a0[i] + (b0[i] - a0[i]) * t;
		out1[i] = a1[i] + (b1[i] - a1[i]) * t;
	}
}

static void __attribute__((target("avx2"))) dsp_add_block_avx2(float *dst, const float *src, unsigned long count)
{
	unsigned long i = 0;

	for (; i + 16 <= count; i += 16)
	{
		_mm256_storeu_ps(dst + i, _mm256_add_ps(_mm256_loadu_ps(dst + i), _mm256_loadu_ps(src + i)));
		_mm256_storeu_ps(dst + i + 8, _mm256_add_ps(_mm256_loadu_ps(dst + i + 8), _mm256_loadu_ps(src + i + 8)));
	}
	for (; i + 8 <= count; i += 8)
		_mm256_storeu_ps(dst + i, _mm256_add_ps(_mm256_loadu_ps(dst + i), _mm256_loadu_ps(src + i)));
	for (; i < count; i++)
		dst[i] += src[i];
}

static void __attribute__((target("avx2"))) dsp_mac_const_block_avx2(float *dst, const float *src, float gain,
	unsigned long count)
{
	__m256 vg = _mm256_set1_ps(gain);
	unsigned long i = 0;

	for (; i + 16 <= count; i += 16)
	{
		_mm256_storeu_ps(dst + i,
			_mm256_add_ps(_mm256_loadu_ps(dst + i), _mm256_mul_ps(_mm256_loadu_ps(src + i), vg)));
		_mm256_storeu_ps(dst + i + 8,
			_mm256_add_ps(_mm256_loadu_ps(dst + i + 8), _mm256_mul_ps(_mm256_loadu_ps(src + i + 8), vg)));
	}
	for (; i + 8 <= count; i += 8)
		_mm256_storeu_ps(dst + i,
			_mm256_add_ps(_mm256_loadu_ps(dst + i), _mm256_mul_ps(_mm256_loadu_ps(src + i), vg)));
	for (; i < count; i++)
		dst[i] += src[i] * gain;
}
#endif

#if DSP_HAVE_SSE2
static float dsp_hsum4_sse2(__m128 v)
{
	__m128 hi = _mm_movehl_ps(v, v);
	__m128 s = _mm_add_ps(v, hi);
	__m128 sh = _mm_shuffle_ps(s, s, 1);

	return _mm_cvtss_f32(_mm_add_ss(s, sh));
}

static __m128 dsp_hsum4x4_sse2(__m128 a, __m128 b, __m128 c, __m128 d)
{
	_MM_TRANSPOSE4_PS(a, b, c, d);
	return _mm_add_ps(_mm_add_ps(a, b), _mm_add_ps(c, d));
}

static __m128 dsp_flush4_sse2(__m128 value, __m128 abs_mask, __m128 tiny)
{
	__m128 size = _mm_and_ps(value, abs_mask);
	__m128 small = _mm_cmplt_ps(size, tiny);

	return _mm_andnot_ps(small, value);
}

static void dsp_fir2_block_sse2(const float *in, const float *h0, const float *h1, float *out0, float *out1,
	unsigned long frames, int taps)
{
	unsigned long f = 0;
	int k;

	for (; f + 4 <= frames; f += 4)
	{
		__m128 l0 = _mm_setzero_ps(), l1 = l0, l2 = l0, l3 = l0;
		__m128 r0 = l0, r1 = l0, r2 = l0, r3 = l0;
		const float *x0 = in + f;

		for (k = 0; k + 4 <= taps; k += 4)
		{
			__m128 vh0 = _mm_loadu_ps(h0 + k);
			__m128 vh1 = _mm_loadu_ps(h1 + k);
			__m128 vx;

			vx = _mm_loadu_ps(x0 + k);
			l0 = _mm_add_ps(l0, _mm_mul_ps(vx, vh0));
			r0 = _mm_add_ps(r0, _mm_mul_ps(vx, vh1));
			vx = _mm_loadu_ps(x0 + 1 + k);
			l1 = _mm_add_ps(l1, _mm_mul_ps(vx, vh0));
			r1 = _mm_add_ps(r1, _mm_mul_ps(vx, vh1));
			vx = _mm_loadu_ps(x0 + 2 + k);
			l2 = _mm_add_ps(l2, _mm_mul_ps(vx, vh0));
			r2 = _mm_add_ps(r2, _mm_mul_ps(vx, vh1));
			vx = _mm_loadu_ps(x0 + 3 + k);
			l3 = _mm_add_ps(l3, _mm_mul_ps(vx, vh0));
			r3 = _mm_add_ps(r3, _mm_mul_ps(vx, vh1));
		}
		_mm_storeu_ps(out0 + f, dsp_hsum4x4_sse2(l0, l1, l2, l3));
		_mm_storeu_ps(out1 + f, dsp_hsum4x4_sse2(r0, r1, r2, r3));
		if (k < taps)
		{
			int j;

			for (; k < taps; k++)
			{
				float c0 = h0[k], c1 = h1[k];

				for (j = 0; j < 4; j++)
				{
					float xv = x0[j + k];

					out0[f + (unsigned long)j] += xv * c0;
					out1[f + (unsigned long)j] += xv * c1;
				}
			}
		}
	}
	for (; f < frames; f++)
	{
		__m128 s0a = _mm_setzero_ps(), s0b = s0a, s1a = s0a, s1b = s0a;
		const float *x = in + f;
		float o0, o1;

		for (k = 0; k + 8 <= taps; k += 8)
		{
			__m128 xa = _mm_loadu_ps(x + k);
			__m128 xb = _mm_loadu_ps(x + k + 4);

			s0a = _mm_add_ps(s0a, _mm_mul_ps(xa, _mm_loadu_ps(h0 + k)));
			s1a = _mm_add_ps(s1a, _mm_mul_ps(xa, _mm_loadu_ps(h1 + k)));
			s0b = _mm_add_ps(s0b, _mm_mul_ps(xb, _mm_loadu_ps(h0 + k + 4)));
			s1b = _mm_add_ps(s1b, _mm_mul_ps(xb, _mm_loadu_ps(h1 + k + 4)));
		}
		for (; k + 4 <= taps; k += 4)
		{
			__m128 xa = _mm_loadu_ps(x + k);

			s0a = _mm_add_ps(s0a, _mm_mul_ps(xa, _mm_loadu_ps(h0 + k)));
			s1a = _mm_add_ps(s1a, _mm_mul_ps(xa, _mm_loadu_ps(h1 + k)));
		}
		o0 = dsp_hsum4_sse2(_mm_add_ps(s0a, s0b));
		o1 = dsp_hsum4_sse2(_mm_add_ps(s1a, s1b));
		for (; k < taps; k++)
		{
			float xv = x[k];

			o0 += xv * h0[k];
			o1 += xv * h1[k];
		}
		out0[f] = o0;
		out1[f] = o1;
	}
}

static void dsp_fir2_accum_interleaved_sse2(const float *in, const float *h0, const float *h1, float *output,
	unsigned long frames, int taps)
{
	unsigned long f = 0;
	int k;

	for (; f + 4 <= frames; f += 4)
	{
		__m128 l0 = _mm_setzero_ps(), l1 = l0, l2 = l0, l3 = l0;
		__m128 r0 = l0, r1 = l0, r2 = l0, r3 = l0;
		const float *x0 = in + f;
		__m128 res_l, res_r, p0, p1;
		float *dst = output + f * 2;

		for (k = 0; k + 4 <= taps; k += 4)
		{
			__m128 vh0 = _mm_loadu_ps(h0 + k);
			__m128 vh1 = _mm_loadu_ps(h1 + k);
			__m128 vx;

			vx = _mm_loadu_ps(x0 + k);
			l0 = _mm_add_ps(l0, _mm_mul_ps(vx, vh0));
			r0 = _mm_add_ps(r0, _mm_mul_ps(vx, vh1));
			vx = _mm_loadu_ps(x0 + 1 + k);
			l1 = _mm_add_ps(l1, _mm_mul_ps(vx, vh0));
			r1 = _mm_add_ps(r1, _mm_mul_ps(vx, vh1));
			vx = _mm_loadu_ps(x0 + 2 + k);
			l2 = _mm_add_ps(l2, _mm_mul_ps(vx, vh0));
			r2 = _mm_add_ps(r2, _mm_mul_ps(vx, vh1));
			vx = _mm_loadu_ps(x0 + 3 + k);
			l3 = _mm_add_ps(l3, _mm_mul_ps(vx, vh0));
			r3 = _mm_add_ps(r3, _mm_mul_ps(vx, vh1));
		}
		res_l = dsp_hsum4x4_sse2(l0, l1, l2, l3);
		res_r = dsp_hsum4x4_sse2(r0, r1, r2, r3);
		p0 = _mm_unpacklo_ps(res_l, res_r);
		p1 = _mm_unpackhi_ps(res_l, res_r);
		_mm_storeu_ps(dst, _mm_add_ps(_mm_loadu_ps(dst), p0));
		_mm_storeu_ps(dst + 4, _mm_add_ps(_mm_loadu_ps(dst + 4), p1));
		if (k < taps)
		{
			int j;

			for (; k < taps; k++)
			{
				float c0 = h0[k], c1 = h1[k];

				for (j = 0; j < 4; j++)
				{
					float xv = x0[j + k];

					dst[j * 2] += xv * c0;
					dst[j * 2 + 1] += xv * c1;
				}
			}
		}
	}
	for (; f < frames; f++)
	{
		__m128 s0a = _mm_setzero_ps(), s0b = s0a, s1a = s0a, s1b = s0a;
		const float *x = in + f;
		float o0, o1;

		for (k = 0; k + 8 <= taps; k += 8)
		{
			__m128 xa = _mm_loadu_ps(x + k);
			__m128 xb = _mm_loadu_ps(x + k + 4);

			s0a = _mm_add_ps(s0a, _mm_mul_ps(xa, _mm_loadu_ps(h0 + k)));
			s1a = _mm_add_ps(s1a, _mm_mul_ps(xa, _mm_loadu_ps(h1 + k)));
			s0b = _mm_add_ps(s0b, _mm_mul_ps(xb, _mm_loadu_ps(h0 + k + 4)));
			s1b = _mm_add_ps(s1b, _mm_mul_ps(xb, _mm_loadu_ps(h1 + k + 4)));
		}
		for (; k + 4 <= taps; k += 4)
		{
			__m128 xa = _mm_loadu_ps(x + k);

			s0a = _mm_add_ps(s0a, _mm_mul_ps(xa, _mm_loadu_ps(h0 + k)));
			s1a = _mm_add_ps(s1a, _mm_mul_ps(xa, _mm_loadu_ps(h1 + k)));
		}
		o0 = dsp_hsum4_sse2(_mm_add_ps(s0a, s0b));
		o1 = dsp_hsum4_sse2(_mm_add_ps(s1a, s1b));
		for (; k < taps; k++)
		{
			float xv = x[k];

			o0 += xv * h0[k];
			o1 += xv * h1[k];
		}
		output[f * 2] += o0;
		output[f * 2 + 1] += o1;
	}
}

static void dsp_fir4_crossfade_block_sse2(const float *in, const float *old0, const float *old1, const float *new0,
	const float *new1, float *out0, float *out1, unsigned long frames, float share, int taps)
{
	unsigned long f;
	int k;

	for (f = 0; f < frames; f++)
	{
		__m128 so0a = _mm_setzero_ps(), so0b = so0a, so1a = so0a, so1b = so0a;
		__m128 sn0a = so0a, sn0b = so0a, sn1a = so0a, sn1b = so0a;
		const float *x = in + f;
		float o0, o1, n0, n1, alpha = (float)(f + 1) * share, inv = 1.0f - alpha;

		for (k = 0; k + 8 <= taps; k += 8)
		{
			__m128 xa = _mm_loadu_ps(x + k);
			__m128 xb = _mm_loadu_ps(x + k + 4);

			so0a = _mm_add_ps(so0a, _mm_mul_ps(xa, _mm_loadu_ps(old0 + k)));
			so1a = _mm_add_ps(so1a, _mm_mul_ps(xa, _mm_loadu_ps(old1 + k)));
			sn0a = _mm_add_ps(sn0a, _mm_mul_ps(xa, _mm_loadu_ps(new0 + k)));
			sn1a = _mm_add_ps(sn1a, _mm_mul_ps(xa, _mm_loadu_ps(new1 + k)));
			so0b = _mm_add_ps(so0b, _mm_mul_ps(xb, _mm_loadu_ps(old0 + k + 4)));
			so1b = _mm_add_ps(so1b, _mm_mul_ps(xb, _mm_loadu_ps(old1 + k + 4)));
			sn0b = _mm_add_ps(sn0b, _mm_mul_ps(xb, _mm_loadu_ps(new0 + k + 4)));
			sn1b = _mm_add_ps(sn1b, _mm_mul_ps(xb, _mm_loadu_ps(new1 + k + 4)));
		}
		for (; k + 4 <= taps; k += 4)
		{
			__m128 xa = _mm_loadu_ps(x + k);

			so0a = _mm_add_ps(so0a, _mm_mul_ps(xa, _mm_loadu_ps(old0 + k)));
			so1a = _mm_add_ps(so1a, _mm_mul_ps(xa, _mm_loadu_ps(old1 + k)));
			sn0a = _mm_add_ps(sn0a, _mm_mul_ps(xa, _mm_loadu_ps(new0 + k)));
			sn1a = _mm_add_ps(sn1a, _mm_mul_ps(xa, _mm_loadu_ps(new1 + k)));
		}
		o0 = dsp_hsum4_sse2(_mm_add_ps(so0a, so0b));
		o1 = dsp_hsum4_sse2(_mm_add_ps(so1a, so1b));
		n0 = dsp_hsum4_sse2(_mm_add_ps(sn0a, sn0b));
		n1 = dsp_hsum4_sse2(_mm_add_ps(sn1a, sn1b));
		for (; k < taps; k++)
		{
			float xv = x[k];

			o0 += xv * old0[k];
			o1 += xv * old1[k];
			n0 += xv * new0[k];
			n1 += xv * new1[k];
		}
		out0[f] = o0 * inv + n0 * alpha;
		out1[f] = o1 * inv + n1 * alpha;
	}
}

static void dsp_transaural_block_sse2(const float *x0, const float *x1, const float *h00, const float *h01,
	const float *h10, const float *h11, float *output, unsigned long frames, int taps)
{
	unsigned long f = 0;
	int k;

	for (; f + 4 <= frames; f += 4)
	{
		__m128 l0 = _mm_setzero_ps(), l1 = l0, l2 = l0, l3 = l0;
		__m128 r0 = l0, r1 = l0, r2 = l0, r3 = l0;
		const float *p0 = x0 + f, *p1 = x1 + f;
		__m128 res_l, res_r, out_lo, out_hi;
		float *dst = output + f * 2;

		for (k = 0; k + 4 <= taps; k += 4)
		{
			__m128 vh00 = _mm_loadu_ps(h00 + k), vh10 = _mm_loadu_ps(h10 + k);
			__m128 vh01 = _mm_loadu_ps(h01 + k), vh11 = _mm_loadu_ps(h11 + k);
			__m128 vx;

			vx = _mm_loadu_ps(p0 + k);
			l0 = _mm_add_ps(l0, _mm_mul_ps(vx, vh00));
			r0 = _mm_add_ps(r0, _mm_mul_ps(vx, vh10));
			vx = _mm_loadu_ps(p0 + 1 + k);
			l1 = _mm_add_ps(l1, _mm_mul_ps(vx, vh00));
			r1 = _mm_add_ps(r1, _mm_mul_ps(vx, vh10));
			vx = _mm_loadu_ps(p0 + 2 + k);
			l2 = _mm_add_ps(l2, _mm_mul_ps(vx, vh00));
			r2 = _mm_add_ps(r2, _mm_mul_ps(vx, vh10));
			vx = _mm_loadu_ps(p0 + 3 + k);
			l3 = _mm_add_ps(l3, _mm_mul_ps(vx, vh00));
			r3 = _mm_add_ps(r3, _mm_mul_ps(vx, vh10));

			vx = _mm_loadu_ps(p1 + k);
			l0 = _mm_add_ps(l0, _mm_mul_ps(vx, vh01));
			r0 = _mm_add_ps(r0, _mm_mul_ps(vx, vh11));
			vx = _mm_loadu_ps(p1 + 1 + k);
			l1 = _mm_add_ps(l1, _mm_mul_ps(vx, vh01));
			r1 = _mm_add_ps(r1, _mm_mul_ps(vx, vh11));
			vx = _mm_loadu_ps(p1 + 2 + k);
			l2 = _mm_add_ps(l2, _mm_mul_ps(vx, vh01));
			r2 = _mm_add_ps(r2, _mm_mul_ps(vx, vh11));
			vx = _mm_loadu_ps(p1 + 3 + k);
			l3 = _mm_add_ps(l3, _mm_mul_ps(vx, vh01));
			r3 = _mm_add_ps(r3, _mm_mul_ps(vx, vh11));
		}
		res_l = dsp_hsum4x4_sse2(l0, l1, l2, l3);
		res_r = dsp_hsum4x4_sse2(r0, r1, r2, r3);
		out_lo = _mm_unpacklo_ps(res_l, res_r);
		out_hi = _mm_unpackhi_ps(res_l, res_r);
		_mm_storeu_ps(dst, _mm_add_ps(_mm_loadu_ps(dst), out_lo));
		_mm_storeu_ps(dst + 4, _mm_add_ps(_mm_loadu_ps(dst + 4), out_hi));
		if (k < taps)
		{
			int j;

			for (; k < taps; k++)
			{
				float c00 = h00[k], c01 = h01[k], c10 = h10[k], c11 = h11[k];

				for (j = 0; j < 4; j++)
				{
					float a = p0[j + k], b = p1[j + k];

					dst[j * 2] += a * c00 + b * c01;
					dst[j * 2 + 1] += a * c10 + b * c11;
				}
			}
		}
	}
	for (; f < frames; f++)
	{
		__m128 s0 = _mm_setzero_ps(), s1 = s0;
		const float *p0 = x0 + f, *p1 = x1 + f;
		float o0, o1;

		for (k = 0; k + 4 <= taps; k += 4)
		{
			__m128 v0 = _mm_loadu_ps(p0 + k), v1 = _mm_loadu_ps(p1 + k);

			s0 = _mm_add_ps(s0, _mm_add_ps(_mm_mul_ps(v0, _mm_loadu_ps(h00 + k)),
				_mm_mul_ps(v1, _mm_loadu_ps(h01 + k))));
			s1 = _mm_add_ps(s1, _mm_add_ps(_mm_mul_ps(v0, _mm_loadu_ps(h10 + k)),
				_mm_mul_ps(v1, _mm_loadu_ps(h11 + k))));
		}
		o0 = dsp_hsum4_sse2(s0);
		o1 = dsp_hsum4_sse2(s1);
		for (; k < taps; k++)
		{
			float a = p0[k], b = p1[k];

			o0 += a * h00[k] + b * h01[k];
			o1 += a * h10[k] + b * h11[k];
		}
		output[f * 2] += o0;
		output[f * 2 + 1] += o1;
	}
}

static void dsp_blend2_sse2(const float *a0, const float *b0, const float *a1, const float *b1, float *out0,
	float *out1, float t, int count)
{
	__m128 vt = _mm_set1_ps(t);
	int i;

	for (i = 0; i + 4 <= count; i += 4)
	{
		__m128 la = _mm_loadu_ps(a0 + i), lb = _mm_loadu_ps(b0 + i);
		__m128 ra = _mm_loadu_ps(a1 + i), rb = _mm_loadu_ps(b1 + i);

		_mm_storeu_ps(out0 + i, _mm_add_ps(la, _mm_mul_ps(_mm_sub_ps(lb, la), vt)));
		_mm_storeu_ps(out1 + i, _mm_add_ps(ra, _mm_mul_ps(_mm_sub_ps(rb, ra), vt)));
	}
	for (; i < count; i++)
	{
		out0[i] = a0[i] + (b0[i] - a0[i]) * t;
		out1[i] = a1[i] + (b1[i] - a1[i]) * t;
	}
}

static void dsp_add_block_sse2(float *dst, const float *src, unsigned long count)
{
	unsigned long i = 0;

	for (; i + 8 <= count; i += 8)
	{
		_mm_storeu_ps(dst + i, _mm_add_ps(_mm_loadu_ps(dst + i), _mm_loadu_ps(src + i)));
		_mm_storeu_ps(dst + i + 4, _mm_add_ps(_mm_loadu_ps(dst + i + 4), _mm_loadu_ps(src + i + 4)));
	}
	for (; i + 4 <= count; i += 4)
		_mm_storeu_ps(dst + i, _mm_add_ps(_mm_loadu_ps(dst + i), _mm_loadu_ps(src + i)));
	for (; i < count; i++)
		dst[i] += src[i];
}

static void dsp_mac_const_block_sse2(float *dst, const float *src, float gain, unsigned long count)
{
	__m128 vg = _mm_set1_ps(gain);
	unsigned long i = 0;

	for (; i + 8 <= count; i += 8)
	{
		_mm_storeu_ps(dst + i, _mm_add_ps(_mm_loadu_ps(dst + i), _mm_mul_ps(_mm_loadu_ps(src + i), vg)));
		_mm_storeu_ps(dst + i + 4, _mm_add_ps(_mm_loadu_ps(dst + i + 4), _mm_mul_ps(_mm_loadu_ps(src + i + 4), vg)));
	}
	for (; i + 4 <= count; i += 4)
		_mm_storeu_ps(dst + i, _mm_add_ps(_mm_loadu_ps(dst + i), _mm_mul_ps(_mm_loadu_ps(src + i), vg)));
	for (; i < count; i++)
		dst[i] += src[i] * gain;
}
#endif

#if DSP_HAVE_NEON
static float32x4_t dsp_hsum4x4_neon(float32x4_t a, float32x4_t b, float32x4_t c, float32x4_t d)
{
	return vpaddq_f32(vpaddq_f32(a, b), vpaddq_f32(c, d));
}

static float32x4_t dsp_flush4_neon(float32x4_t value, float32x4_t tiny, float32x4_t zero)
{
	return vbslq_f32(vcltq_f32(vabsq_f32(value), tiny), zero, value);
}

static void dsp_fir2_block_neon(const float *in, const float *h0, const float *h1, float *out0, float *out1,
	unsigned long frames, int taps)
{
	unsigned long f = 0;
	int k;

	for (; f + 4 <= frames; f += 4)
	{
		float32x4_t l0 = vdupq_n_f32(0.0f), l1 = l0, l2 = l0, l3 = l0;
		float32x4_t r0 = l0, r1 = l0, r2 = l0, r3 = l0;
		const float *x0 = in + f;

		for (k = 0; k + 4 <= taps; k += 4)
		{
			float32x4_t vh0 = vld1q_f32(h0 + k);
			float32x4_t vh1 = vld1q_f32(h1 + k);
			float32x4_t vx;

			vx = vld1q_f32(x0 + k);
			l0 = vaddq_f32(l0, vmulq_f32(vx, vh0));
			r0 = vaddq_f32(r0, vmulq_f32(vx, vh1));
			vx = vld1q_f32(x0 + 1 + k);
			l1 = vaddq_f32(l1, vmulq_f32(vx, vh0));
			r1 = vaddq_f32(r1, vmulq_f32(vx, vh1));
			vx = vld1q_f32(x0 + 2 + k);
			l2 = vaddq_f32(l2, vmulq_f32(vx, vh0));
			r2 = vaddq_f32(r2, vmulq_f32(vx, vh1));
			vx = vld1q_f32(x0 + 3 + k);
			l3 = vaddq_f32(l3, vmulq_f32(vx, vh0));
			r3 = vaddq_f32(r3, vmulq_f32(vx, vh1));
		}
		vst1q_f32(out0 + f, dsp_hsum4x4_neon(l0, l1, l2, l3));
		vst1q_f32(out1 + f, dsp_hsum4x4_neon(r0, r1, r2, r3));
		if (k < taps)
		{
			int j;

			for (; k < taps; k++)
			{
				float c0 = h0[k], c1 = h1[k];

				for (j = 0; j < 4; j++)
				{
					float xv = x0[j + k];

					out0[f + (unsigned long)j] += xv * c0;
					out1[f + (unsigned long)j] += xv * c1;
				}
			}
		}
	}
	for (; f < frames; f++)
	{
		float32x4_t s0a = vdupq_n_f32(0.0f), s0b = s0a, s1a = s0a, s1b = s0a;
		const float *x = in + f;
		float o0, o1;

		for (k = 0; k + 8 <= taps; k += 8)
		{
			float32x4_t xa = vld1q_f32(x + k);
			float32x4_t xb = vld1q_f32(x + k + 4);

			s0a = vaddq_f32(s0a, vmulq_f32(xa, vld1q_f32(h0 + k)));
			s1a = vaddq_f32(s1a, vmulq_f32(xa, vld1q_f32(h1 + k)));
			s0b = vaddq_f32(s0b, vmulq_f32(xb, vld1q_f32(h0 + k + 4)));
			s1b = vaddq_f32(s1b, vmulq_f32(xb, vld1q_f32(h1 + k + 4)));
		}
		for (; k + 4 <= taps; k += 4)
		{
			float32x4_t xa = vld1q_f32(x + k);

			s0a = vaddq_f32(s0a, vmulq_f32(xa, vld1q_f32(h0 + k)));
			s1a = vaddq_f32(s1a, vmulq_f32(xa, vld1q_f32(h1 + k)));
		}
		o0 = vaddvq_f32(vaddq_f32(s0a, s0b));
		o1 = vaddvq_f32(vaddq_f32(s1a, s1b));
		for (; k < taps; k++)
		{
			float xv = x[k];

			o0 += xv * h0[k];
			o1 += xv * h1[k];
		}
		out0[f] = o0;
		out1[f] = o1;
	}
}

static void dsp_fir2_accum_interleaved_neon(const float *in, const float *h0, const float *h1, float *output,
	unsigned long frames, int taps)
{
	unsigned long f = 0;
	int k;

	for (; f + 4 <= frames; f += 4)
	{
		float32x4_t l0 = vdupq_n_f32(0.0f), l1 = l0, l2 = l0, l3 = l0;
		float32x4_t r0 = l0, r1 = l0, r2 = l0, r3 = l0;
		const float *x0 = in + f;
		float32x4_t res_l, res_r, p0, p1;
		float *dst = output + f * 2;

		for (k = 0; k + 4 <= taps; k += 4)
		{
			float32x4_t vh0 = vld1q_f32(h0 + k);
			float32x4_t vh1 = vld1q_f32(h1 + k);
			float32x4_t vx;

			vx = vld1q_f32(x0 + k);
			l0 = vaddq_f32(l0, vmulq_f32(vx, vh0));
			r0 = vaddq_f32(r0, vmulq_f32(vx, vh1));
			vx = vld1q_f32(x0 + 1 + k);
			l1 = vaddq_f32(l1, vmulq_f32(vx, vh0));
			r1 = vaddq_f32(r1, vmulq_f32(vx, vh1));
			vx = vld1q_f32(x0 + 2 + k);
			l2 = vaddq_f32(l2, vmulq_f32(vx, vh0));
			r2 = vaddq_f32(r2, vmulq_f32(vx, vh1));
			vx = vld1q_f32(x0 + 3 + k);
			l3 = vaddq_f32(l3, vmulq_f32(vx, vh0));
			r3 = vaddq_f32(r3, vmulq_f32(vx, vh1));
		}
		res_l = dsp_hsum4x4_neon(l0, l1, l2, l3);
		res_r = dsp_hsum4x4_neon(r0, r1, r2, r3);
		p0 = vzip1q_f32(res_l, res_r);
		p1 = vzip2q_f32(res_l, res_r);
		vst1q_f32(dst, vaddq_f32(vld1q_f32(dst), p0));
		vst1q_f32(dst + 4, vaddq_f32(vld1q_f32(dst + 4), p1));
		if (k < taps)
		{
			int j;

			for (; k < taps; k++)
			{
				float c0 = h0[k], c1 = h1[k];

				for (j = 0; j < 4; j++)
				{
					float xv = x0[j + k];

					dst[j * 2] += xv * c0;
					dst[j * 2 + 1] += xv * c1;
				}
			}
		}
	}
	for (; f < frames; f++)
	{
		float32x4_t s0a = vdupq_n_f32(0.0f), s0b = s0a, s1a = s0a, s1b = s0a;
		const float *x = in + f;
		float o0, o1;

		for (k = 0; k + 8 <= taps; k += 8)
		{
			float32x4_t xa = vld1q_f32(x + k);
			float32x4_t xb = vld1q_f32(x + k + 4);

			s0a = vaddq_f32(s0a, vmulq_f32(xa, vld1q_f32(h0 + k)));
			s1a = vaddq_f32(s1a, vmulq_f32(xa, vld1q_f32(h1 + k)));
			s0b = vaddq_f32(s0b, vmulq_f32(xb, vld1q_f32(h0 + k + 4)));
			s1b = vaddq_f32(s1b, vmulq_f32(xb, vld1q_f32(h1 + k + 4)));
		}
		for (; k + 4 <= taps; k += 4)
		{
			float32x4_t xa = vld1q_f32(x + k);

			s0a = vaddq_f32(s0a, vmulq_f32(xa, vld1q_f32(h0 + k)));
			s1a = vaddq_f32(s1a, vmulq_f32(xa, vld1q_f32(h1 + k)));
		}
		o0 = vaddvq_f32(vaddq_f32(s0a, s0b));
		o1 = vaddvq_f32(vaddq_f32(s1a, s1b));
		for (; k < taps; k++)
		{
			float xv = x[k];

			o0 += xv * h0[k];
			o1 += xv * h1[k];
		}
		output[f * 2] += o0;
		output[f * 2 + 1] += o1;
	}
}

static void dsp_fir4_crossfade_block_neon(const float *in, const float *old0, const float *old1, const float *new0,
	const float *new1, float *out0, float *out1, unsigned long frames, float share, int taps)
{
	unsigned long f;
	int k;

	for (f = 0; f < frames; f++)
	{
		float32x4_t so0a = vdupq_n_f32(0.0f), so0b = so0a, so1a = so0a, so1b = so0a;
		float32x4_t sn0a = so0a, sn0b = so0a, sn1a = so0a, sn1b = so0a;
		const float *x = in + f;
		float o0, o1, n0, n1, alpha = (float)(f + 1) * share, inv = 1.0f - alpha;

		for (k = 0; k + 8 <= taps; k += 8)
		{
			float32x4_t xa = vld1q_f32(x + k);
			float32x4_t xb = vld1q_f32(x + k + 4);

			so0a = vaddq_f32(so0a, vmulq_f32(xa, vld1q_f32(old0 + k)));
			so1a = vaddq_f32(so1a, vmulq_f32(xa, vld1q_f32(old1 + k)));
			sn0a = vaddq_f32(sn0a, vmulq_f32(xa, vld1q_f32(new0 + k)));
			sn1a = vaddq_f32(sn1a, vmulq_f32(xa, vld1q_f32(new1 + k)));
			so0b = vaddq_f32(so0b, vmulq_f32(xb, vld1q_f32(old0 + k + 4)));
			so1b = vaddq_f32(so1b, vmulq_f32(xb, vld1q_f32(old1 + k + 4)));
			sn0b = vaddq_f32(sn0b, vmulq_f32(xb, vld1q_f32(new0 + k + 4)));
			sn1b = vaddq_f32(sn1b, vmulq_f32(xb, vld1q_f32(new1 + k + 4)));
		}
		for (; k + 4 <= taps; k += 4)
		{
			float32x4_t xa = vld1q_f32(x + k);

			so0a = vaddq_f32(so0a, vmulq_f32(xa, vld1q_f32(old0 + k)));
			so1a = vaddq_f32(so1a, vmulq_f32(xa, vld1q_f32(old1 + k)));
			sn0a = vaddq_f32(sn0a, vmulq_f32(xa, vld1q_f32(new0 + k)));
			sn1a = vaddq_f32(sn1a, vmulq_f32(xa, vld1q_f32(new1 + k)));
		}
		o0 = vaddvq_f32(vaddq_f32(so0a, so0b));
		o1 = vaddvq_f32(vaddq_f32(so1a, so1b));
		n0 = vaddvq_f32(vaddq_f32(sn0a, sn0b));
		n1 = vaddvq_f32(vaddq_f32(sn1a, sn1b));
		for (; k < taps; k++)
		{
			float xv = x[k];

			o0 += xv * old0[k];
			o1 += xv * old1[k];
			n0 += xv * new0[k];
			n1 += xv * new1[k];
		}
		out0[f] = o0 * inv + n0 * alpha;
		out1[f] = o1 * inv + n1 * alpha;
	}
}

static void dsp_transaural_block_neon(const float *x0, const float *x1, const float *h00, const float *h01,
	const float *h10, const float *h11, float *output, unsigned long frames, int taps)
{
	unsigned long f = 0;
	int k;

	for (; f + 4 <= frames; f += 4)
	{
		float32x4_t l0 = vdupq_n_f32(0.0f), l1 = l0, l2 = l0, l3 = l0;
		float32x4_t r0 = l0, r1 = l0, r2 = l0, r3 = l0;
		const float *p0 = x0 + f, *p1 = x1 + f;
		float32x4_t res_l, res_r, out_lo, out_hi;
		float *dst = output + f * 2;

		for (k = 0; k + 4 <= taps; k += 4)
		{
			float32x4_t vh00 = vld1q_f32(h00 + k), vh10 = vld1q_f32(h10 + k);
			float32x4_t vh01 = vld1q_f32(h01 + k), vh11 = vld1q_f32(h11 + k);
			float32x4_t vx;

			vx = vld1q_f32(p0 + k);
			l0 = vaddq_f32(l0, vmulq_f32(vx, vh00));
			r0 = vaddq_f32(r0, vmulq_f32(vx, vh10));
			vx = vld1q_f32(p0 + 1 + k);
			l1 = vaddq_f32(l1, vmulq_f32(vx, vh00));
			r1 = vaddq_f32(r1, vmulq_f32(vx, vh10));
			vx = vld1q_f32(p0 + 2 + k);
			l2 = vaddq_f32(l2, vmulq_f32(vx, vh00));
			r2 = vaddq_f32(r2, vmulq_f32(vx, vh10));
			vx = vld1q_f32(p0 + 3 + k);
			l3 = vaddq_f32(l3, vmulq_f32(vx, vh00));
			r3 = vaddq_f32(r3, vmulq_f32(vx, vh10));

			vx = vld1q_f32(p1 + k);
			l0 = vaddq_f32(l0, vmulq_f32(vx, vh01));
			r0 = vaddq_f32(r0, vmulq_f32(vx, vh11));
			vx = vld1q_f32(p1 + 1 + k);
			l1 = vaddq_f32(l1, vmulq_f32(vx, vh01));
			r1 = vaddq_f32(r1, vmulq_f32(vx, vh11));
			vx = vld1q_f32(p1 + 2 + k);
			l2 = vaddq_f32(l2, vmulq_f32(vx, vh01));
			r2 = vaddq_f32(r2, vmulq_f32(vx, vh11));
			vx = vld1q_f32(p1 + 3 + k);
			l3 = vaddq_f32(l3, vmulq_f32(vx, vh01));
			r3 = vaddq_f32(r3, vmulq_f32(vx, vh11));
		}
		res_l = dsp_hsum4x4_neon(l0, l1, l2, l3);
		res_r = dsp_hsum4x4_neon(r0, r1, r2, r3);
		out_lo = vzip1q_f32(res_l, res_r);
		out_hi = vzip2q_f32(res_l, res_r);
		vst1q_f32(dst, vaddq_f32(vld1q_f32(dst), out_lo));
		vst1q_f32(dst + 4, vaddq_f32(vld1q_f32(dst + 4), out_hi));
		if (k < taps)
		{
			int j;

			for (; k < taps; k++)
			{
				float c00 = h00[k], c01 = h01[k], c10 = h10[k], c11 = h11[k];

				for (j = 0; j < 4; j++)
				{
					float a = p0[j + k], b = p1[j + k];

					dst[j * 2] += a * c00 + b * c01;
					dst[j * 2 + 1] += a * c10 + b * c11;
				}
			}
		}
	}
	for (; f < frames; f++)
	{
		float32x4_t s0 = vdupq_n_f32(0.0f), s1 = s0;
		const float *p0 = x0 + f, *p1 = x1 + f;
		float o0, o1;

		for (k = 0; k + 4 <= taps; k += 4)
		{
			float32x4_t v0 = vld1q_f32(p0 + k), v1 = vld1q_f32(p1 + k);

			s0 = vaddq_f32(s0, vaddq_f32(vmulq_f32(v0, vld1q_f32(h00 + k)),
				vmulq_f32(v1, vld1q_f32(h01 + k))));
			s1 = vaddq_f32(s1, vaddq_f32(vmulq_f32(v0, vld1q_f32(h10 + k)),
				vmulq_f32(v1, vld1q_f32(h11 + k))));
		}
		o0 = vaddvq_f32(s0);
		o1 = vaddvq_f32(s1);
		for (; k < taps; k++)
		{
			float a = p0[k], b = p1[k];

			o0 += a * h00[k] + b * h01[k];
			o1 += a * h10[k] + b * h11[k];
		}
		output[f * 2] += o0;
		output[f * 2 + 1] += o1;
	}
}

static void dsp_blend2_neon(const float *a0, const float *b0, const float *a1, const float *b1, float *out0,
	float *out1, float t, int count)
{
	float32x4_t vt = vdupq_n_f32(t);
	int i;

	for (i = 0; i + 4 <= count; i += 4)
	{
		float32x4_t la = vld1q_f32(a0 + i), lb = vld1q_f32(b0 + i);
		float32x4_t ra = vld1q_f32(a1 + i), rb = vld1q_f32(b1 + i);

		vst1q_f32(out0 + i, vaddq_f32(la, vmulq_f32(vsubq_f32(lb, la), vt)));
		vst1q_f32(out1 + i, vaddq_f32(ra, vmulq_f32(vsubq_f32(rb, ra), vt)));
	}
	for (; i < count; i++)
	{
		out0[i] = a0[i] + (b0[i] - a0[i]) * t;
		out1[i] = a1[i] + (b1[i] - a1[i]) * t;
	}
}

static void dsp_add_block_neon(float *dst, const float *src, unsigned long count)
{
	unsigned long i = 0;

	for (; i + 8 <= count; i += 8)
	{
		vst1q_f32(dst + i, vaddq_f32(vld1q_f32(dst + i), vld1q_f32(src + i)));
		vst1q_f32(dst + i + 4, vaddq_f32(vld1q_f32(dst + i + 4), vld1q_f32(src + i + 4)));
	}
	for (; i + 4 <= count; i += 4)
		vst1q_f32(dst + i, vaddq_f32(vld1q_f32(dst + i), vld1q_f32(src + i)));
	for (; i < count; i++)
		dst[i] += src[i];
}

static void dsp_mac_const_block_neon(float *dst, const float *src, float gain, unsigned long count)
{
	float32x4_t vg = vdupq_n_f32(gain);
	unsigned long i = 0;

	for (; i + 8 <= count; i += 8)
	{
		vst1q_f32(dst + i, vaddq_f32(vld1q_f32(dst + i), vmulq_f32(vld1q_f32(src + i), vg)));
		vst1q_f32(dst + i + 4, vaddq_f32(vld1q_f32(dst + i + 4), vmulq_f32(vld1q_f32(src + i + 4), vg)));
	}
	for (; i + 4 <= count; i += 4)
		vst1q_f32(dst + i, vaddq_f32(vld1q_f32(dst + i), vmulq_f32(vld1q_f32(src + i), vg)));
	for (; i < count; i++)
		dst[i] += src[i] * gain;
}
#endif

static void dsp_fir2_block(const float *in, const float *h0, const float *h1, float *out0, float *out1,
	unsigned long frames, int taps)
{
#if DSP_HAVE_AVX2
	if (dsp_cpu_has_avx2())
	{
		dsp_fir2_block_avx2(in, h0, h1, out0, out1, frames, taps);
		return;
	}
#endif
#if DSP_HAVE_SSE2
	dsp_fir2_block_sse2(in, h0, h1, out0, out1, frames, taps);
#elif DSP_HAVE_NEON
	dsp_fir2_block_neon(in, h0, h1, out0, out1, frames, taps);
#else
	{
		unsigned long f;
		int k;

		for (f = 0; f < frames; f++)
		{
			const float *x = in + f;
			float s0 = 0.0f, s1 = 0.0f;

			for (k = 0; k < taps; k++)
			{
				float xv = x[k];

				s0 += xv * h0[k];
				s1 += xv * h1[k];
			}
			out0[f] = s0;
			out1[f] = s1;
		}
	}
#endif
}

static void dsp_fir2_accum_interleaved(const float *in, const float *h0, const float *h1, float *output,
	unsigned long frames, int taps)
{
#if DSP_HAVE_AVX2
	if (dsp_cpu_has_avx2())
	{
		dsp_fir2_accum_interleaved_avx2(in, h0, h1, output, frames, taps);
		return;
	}
#endif
#if DSP_HAVE_SSE2
	dsp_fir2_accum_interleaved_sse2(in, h0, h1, output, frames, taps);
#elif DSP_HAVE_NEON
	dsp_fir2_accum_interleaved_neon(in, h0, h1, output, frames, taps);
#else
	{
		unsigned long f;
		int k;

		for (f = 0; f < frames; f++)
		{
			const float *x = in + f;
			float s0 = 0.0f, s1 = 0.0f;

			for (k = 0; k < taps; k++)
			{
				float xv = x[k];

				s0 += xv * h0[k];
				s1 += xv * h1[k];
			}
			output[f * 2] += s0;
			output[f * 2 + 1] += s1;
		}
	}
#endif
}

static void dsp_fir4_crossfade_block(const float *in, const float *old0, const float *old1, const float *new0,
	const float *new1, float *out0, float *out1, unsigned long frames, float share, int taps)
{
#if DSP_HAVE_AVX2
	if (dsp_cpu_has_avx2())
	{
		dsp_fir4_crossfade_block_avx2(in, old0, old1, new0, new1, out0, out1, frames, share, taps);
		return;
	}
#endif
#if DSP_HAVE_SSE2
	dsp_fir4_crossfade_block_sse2(in, old0, old1, new0, new1, out0, out1, frames, share, taps);
#elif DSP_HAVE_NEON
	dsp_fir4_crossfade_block_neon(in, old0, old1, new0, new1, out0, out1, frames, share, taps);
#else
	{
		unsigned long f;
		int k;

		for (f = 0; f < frames; f++)
		{
			const float *x = in + f;
			float o0 = 0.0f, o1 = 0.0f, n0 = 0.0f, n1 = 0.0f;
			float alpha = (float)(f + 1) * share, inv = 1.0f - alpha;

			for (k = 0; k < taps; k++)
			{
				float xv = x[k];

				o0 += xv * old0[k];
				o1 += xv * old1[k];
				n0 += xv * new0[k];
				n1 += xv * new1[k];
			}
			out0[f] = o0 * inv + n0 * alpha;
			out1[f] = o1 * inv + n1 * alpha;
		}
	}
#endif
}

static void dsp_transaural_block(const float *x0, const float *x1, const float *h00, const float *h01,
	const float *h10, const float *h11, float *output, unsigned long frames, int taps)
{
#if DSP_HAVE_AVX2
	if (dsp_cpu_has_avx2())
	{
		dsp_transaural_block_avx2(x0, x1, h00, h01, h10, h11, output, frames, taps);
		return;
	}
#endif
#if DSP_HAVE_SSE2
	dsp_transaural_block_sse2(x0, x1, h00, h01, h10, h11, output, frames, taps);
#elif DSP_HAVE_NEON
	dsp_transaural_block_neon(x0, x1, h00, h01, h10, h11, output, frames, taps);
#else
	{
		unsigned long f;
		int k;

		for (f = 0; f < frames; f++)
		{
			const float *p0 = x0 + f, *p1 = x1 + f;
			float s0 = 0.0f, s1 = 0.0f;

			for (k = 0; k < taps; k++)
			{
				float a = p0[k], b = p1[k];

				s0 += a * h00[k] + b * h01[k];
				s1 += a * h10[k] + b * h11[k];
			}
			output[f * 2] += s0;
			output[f * 2 + 1] += s1;
		}
	}
#endif
}

static void dsp_blend2(const float *a0, const float *b0, const float *a1, const float *b1, float *out0, float *out1,
	float t, int count)
{
#if DSP_HAVE_AVX2
	if (dsp_cpu_has_avx2())
	{
		dsp_blend2_avx2(a0, b0, a1, b1, out0, out1, t, count);
		return;
	}
#endif
#if DSP_HAVE_SSE2
	dsp_blend2_sse2(a0, b0, a1, b1, out0, out1, t, count);
#elif DSP_HAVE_NEON
	dsp_blend2_neon(a0, b0, a1, b1, out0, out1, t, count);
#else
	{
		int i;

		for (i = 0; i < count; i++)
		{
			out0[i] = a0[i] + (b0[i] - a0[i]) * t;
			out1[i] = a1[i] + (b1[i] - a1[i]) * t;
		}
	}
#endif
}

static void dsp_add_block(float *dst, const float *src, unsigned long count)
{
#if DSP_HAVE_AVX2
	if (dsp_cpu_has_avx2())
	{
		dsp_add_block_avx2(dst, src, count);
		return;
	}
#endif
#if DSP_HAVE_SSE2
	dsp_add_block_sse2(dst, src, count);
#elif DSP_HAVE_NEON
	dsp_add_block_neon(dst, src, count);
#else
	{
		unsigned long i;

		for (i = 0; i < count; i++)
			dst[i] += src[i];
	}
#endif
}

static void dsp_mac_const_block(float *dst, const float *src, float gain, unsigned long count)
{
#if DSP_HAVE_AVX2
	if (dsp_cpu_has_avx2())
	{
		dsp_mac_const_block_avx2(dst, src, gain, count);
		return;
	}
#endif
#if DSP_HAVE_SSE2
	dsp_mac_const_block_sse2(dst, src, gain, count);
#elif DSP_HAVE_NEON
	dsp_mac_const_block_neon(dst, src, gain, count);
#else
	{
		unsigned long i;

		for (i = 0; i < count; i++)
			dst[i] += src[i] * gain;
	}
#endif
}

/* ---------- voices */

struct voice_packet
{
	XMEDIAPACKET packet;
	short *samples;           /* interleaved, source channel count */
	unsigned long frames;
	BOOL finished;            /* played out by the mixer, not yet completed */
	BOOL restart;             /* submitted to a stream with none: it starts over (stream_process) */
};

/* a mono 3D voice's way to each ear through the HRTF (hrtf_place), which
the mixer ramps from one mix to the next as it does the gains */
struct hrtf_parameters
{
	/* each ear's delay (frames; left, right), and its weights of the
	bands' low passes and of the sound itself (hrtf_process: each band at
	its level, HRTF_BANDS of them told apart by HRTF_BANDS - 1 low passes) */
	float delay[2];
	float weights[2][HRTF_BANDS];
	/* (each ear's level in each band, dB: for the log, not ramped) */
	float decibels[2][HRTF_BANDS];
	/* each ear's gain: the pan's in the middle (-3 dB), with the voice's
	distance and direct path, the head's filters doing the rest */
	float gain;
	/* the gains of the front pair of speakers and the back pair (on
	stereo 1 and 0; on 5.1 DirectSound's split, surround_split) */
	float pair[2];
	/* Upgrade #4A: 64-tap minimum-phase FIR HRTF (reversed taps per ear:
	fir[ear][HRTF_FRAMES - 1 - k] is tap k; fir_on FALSE uses the 9-band Xbox
	HRTF bit-for-bit) */
	BOOL fir_on;
	float fir[2][HRTF_FRAMES];
};

/* struct voice_acoustic: dsound_acoustic.h's, here again for a build of
this file's mixer alone (tools/harness: test_mixer.py, test_acoustic.py) */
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
	band) and its high band's share of that */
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
	/* inhouse (survey #12): soft ground's dip in its direct sound, its
	middle (Hz) and depth (dB; 0: none) */
	float ground_frequency, ground_depth;
	/* inhouse (upgrade #5): bypass the redundant 2001 Xbox I3DL2 reverb send
	for this voice (its room tail is rendered by the 16-line FDN or open sky) */
	BOOL late_only;
};
#endif

/* what the game sets on a voice, on its side (the stream's pending), which
the mixer takes over to its own, the stream's fields of the same names
(voice_settings_take) */
struct voice_settings
{
	struct voice_acoustic acoustic;
	BOOL paused;
	DWORD frequency;
	float volume;
	float mix_left, mix_right;
	BOOL stereo_positioned;
	/* audio.listening_mode "night"'s bus for its sound (dsound_sdl_stream_set_bus) */
	int bus;
	float surround_bins[2][MAXIMUM_OUTPUT_CHANNELS];
	DWORD mode;
	float position[3], velocity[3];
	float minimum_distance, maximum_distance;
	LONG direct, direct_hf, room, room_hf;
	float room_rolloff_factor;
};

/* a voice's flush (sdl_stream) */
#define VOICE_FLUSHING 1
#define VOICE_FLUSHED 2

/* A voice has two sides (the hand-off). The game's, under voices_lock: next,
the reference count, the settings it gives (pending), and its packets
(packets, packet_head and packet_count: submitted and not yet completed,
submitted counting them all, flush set by Flush). The mixer's: the rest, the
settings and the packets as it took them (mixing) at its last hand-off. The
format does not change once the voice is made. */
struct sdl_stream
{
	/* must be first: in C an IDirectSoundStream is just { lpVtbl } */
	IDirectSoundStream object;
	struct sdl_stream *next;
	ULONG reference_count;
	/* its number in debug.dsound_log (dsound_log) */
	unsigned long log_number;
	LPFNXMEDIAOBJECTCALLBACK callback;
	LPVOID context;

	/* (voices_lock) the game's side */
	struct voice_settings pending;
	BOOL pending_changed;
	struct voice_packet packets[MAXIMUM_STREAM_PACKETS];
	unsigned long packet_head;
	unsigned long packet_count;
	unsigned long submitted;
	/* VOICE_FLUSHING while Flush completes the packets (the mixer takes none
	meanwhile), VOICE_FLUSHED once it has: the mixer lets go of those it holds
	and starts over */
	int flush;

	/* format */
	BOOL adpcm;
	unsigned long channels;
	DWORD sample_rate;
	DWORD frequency;

	BOOL paused;

	/* 2D gains */
	float volume;             /* SetVolume */
	float mix_left, mix_right;
	/* a stereo voice of a sound in the world, a 3D voice at the position,
	velocity and minimum distance below, its volume holding the game's fade
	with distance (dsound_sdl_stream_set_stereo_position, voice_in_world) */
	BOOL stereo_positioned;
	/* the sound's bus: NIGHT_BUS_EFFECTS, _DIALOGUE, _MUSIC or _CHATTER (night_mix) */
	int bus;
	float headroom;
	/* on 5.1 (output_channels 6): the gains from each source channel to
	each speaker mix bin (SetMixBins, SetMixBinVolumes) */
	float surround_bins[2][MAXIMUM_OUTPUT_CHANNELS];

	/* 3D */
	BOOL has_3d;
	DWORD mode;
	float position[3];
	/* (units a second; SetVelocity) */
	float velocity[3];
	float minimum_distance, maximum_distance;
	/* the I3DL2 direct path's level and high frequency level, in millibels
	with obstruction and occlusion (SetI3DL2Source) */
	LONG direct, direct_hf;
	/* the I3DL2 room (reverb) send's level and high frequency level, in
	millibels with occlusion, and its rolloff factor (SetI3DL2Source) */
	LONG room, room_hf;
	float room_rolloff_factor;
	/* audio.propagation "enhanced"'s direct path (voice_acoustic; off: the
	position and levels above) */
	struct voice_acoustic acoustic;
	/* its early reflections (S4, echo_mix): the voice's mono signal a while
	back (echo, ECHO_FRAMES of it, allocated once the voice has any; frame
	echo_at next), and each reflection as the last mix left it: its delay in
	frames, gain, high band's low pass, direction ahead of the head (right,
	up, ahead) and the low pass's state; echo_on: running last mix */
	float *echo;
	unsigned long echo_at;
	BOOL echo_on;
	long echo_delay[VOICE_ACOUSTIC_REFLECTIONS];
	float echo_gain[VOICE_ACOUSTIC_REFLECTIONS], echo_high[VOICE_ACOUSTIC_REFLECTIONS];
	float echo_direction[VOICE_ACOUSTIC_REFLECTIONS][3], echo_dull;
	/* (S5: its send to the other room's tail, as last mixed; inhouse: to
	the listener's room's own) */
	float coupled_now, late_now;

	/* the voices the mixer mixes, as it took them (mixing_streams) */
	struct sdl_stream *mixing_link;
	/* the packets it holds: those submitted that the game had not completed
	at its last hand-off, the finished ones too, and the count of the
	packets submitted up to the last it holds */
	struct voice_packet mixing[MAXIMUM_STREAM_PACKETS];
	unsigned long mixing_head;
	unsigned long mixing_count;
	unsigned long mixing_next;
	/* the next frame to take from the first packet not finished */
	unsigned long cursor;
	/* the resampler's (resampler_reset): the last RESAMPLER_HISTORY frames
	taken, each channel's apart and each frame twice, RESAMPLER_HISTORY apart,
	so that the frames a low pass reaches are side by side however the ring
	wraps (resampler_dot); how many were taken, the frame the output is at and
	how far past it, and the frames of silence taken since the packets ran
	out */
	float history[2][2 * RESAMPLER_HISTORY];
	unsigned long history_count;
	unsigned long center;
	double phase;
	unsigned long silence;
	/* the gains and low pass coefficients where the last mix left them, and
	the step through the frames (the frequency, Doppler shifted, over the
	output rate): the mixer ramps from them, to avoid clicks, to the ones
	it ramps to (target_), over the frames of the ramp left (ramp_frames,
	mix_voice) */
	float current_left, current_right, current_room;
	double current_step;
	/* the Doppler shift of the last mix (doppler) */
	float current_doppler;
	/* (inhouse, survey #11: a voice starting (over) held silent for the
	frames its sound takes to arrive, worked out at its first mix:
	arrival_frames) */
	BOOL arrival_pending;
	unsigned long arrival_wait;
	/* (inhouse, survey #12: the ground's dip on the direct path, a bell:
	its gain less 1 in the last mix (0: none), middle (Hz) and its two
	channels' states) */
	float current_ground, ground_frequency;
	float ground_state[2][2];
	float current_direct_lowpass, current_room_lowpass;
	float current_surround[2][MAXIMUM_OUTPUT_CHANNELS];
	float target_left, target_right, target_room;
	double target_step;
	float target_direct_lowpass, target_room_lowpass;
	float target_surround[2][MAXIMUM_OUTPUT_CHANNELS];
	unsigned long ramp_frames;
	BOOL gains_valid;
	/* the direct path's low pass, for each channel, and the room send's */
	float direct_lowpass[2];
	float room_lowpass;
	/* through the HRTF (hrtf): whether its filters ran in the last mix (their
	states are the voice's), how much of the voice they play (0 the pan's to
	1 theirs, crossfaded over HRTF_FADE_FRAMES as the choice changes), the
	parameters where the last mix left them and those they ramp to (with
	the gains), each ear's last HRTF_FRAMES frames before its delay (the
	oldest first), and the bands' low passes' states */
	BOOL hrtf_on;
	float hrtf_mix;
	struct hrtf_parameters hrtf_current, hrtf_target;
	float hrtf_frames[2][HRTF_FRAMES];
	float hrtf_bands[HRTF_BANDS - 1][2];
	float hrtf_fir_in[HRTF_FRAMES];
	/* a placed stereo voice spread (stereo_spread_on): whether it was in the
	last mix, and its right channel's own gains through the pan and its way
	through the HRTF, as those above are its left channel's (mix_voice) */
	BOOL spread_on;
	/* a wide mono voice's (mono_width_on) second side's decorrelation: its
	two allpasses' lines and where each is (width_decorrelate) */
	float width_lines[WIDTH_LINE_FIRST + WIDTH_LINE_SECOND];
	unsigned long width_at[2];
	float current_second_left, current_second_right, target_second_left, target_second_right;
	struct hrtf_parameters hrtf_second_current, hrtf_second_target;
	float hrtf_second_frames[2][HRTF_FRAMES];
	float hrtf_second_bands[HRTF_BANDS - 1][2];
	float hrtf_second_fir_in[HRTF_FRAMES];
	/* what the voice was playing when the game cut it off, faded out
	(voice_cut): frames of output_channels floats and their room send, and
	how many of them have played */
	float cut[CUT_FADE_FRAMES * MAXIMUM_OUTPUT_CHANNELS];
	float cut_send[CUT_FADE_FRAMES];
	unsigned long cut_played;
};

/* the game's side of the voices (the hand-off), which the mixer only tries,
and the game's voices, the newest first; the mixer's, as it took them */
static pthread_mutex_t voices_lock = PTHREAD_MUTEX_INITIALIZER;
static struct sdl_stream *streams;
static struct sdl_stream *mixing_streams;

/* the listener, in DirectSound's left-handed +y up space: the mixer's, and
the game's (voices_lock), which the mixer takes when it has changed */
static struct listener_state
{
	float position[3];
	float front[3];
	float top[3];
	float rolloff_factor;
	/* meters a unit (SetDistanceFactor): the game sets 3.048, a world unit
	being 10 feet. Only the Doppler shift uses it (doppler) */
	float distance_factor;
	/* (units a second; the game gives each voice's velocity relative to the
	listener, and the listener none) */
	float velocity[3];
} listener = { { 0, 0, 0 }, { 0, 0, 1 }, { 0, 1, 0 }, 1.0f, 1.0f, { 0, 0, 0 } },
	listener_set = { { 0, 0, 0 }, { 0, 0, 1 }, { 0, 1, 0 }, 1.0f, 1.0f, { 0, 0, 0 } };
static BOOL listener_changed;

static float master_volume = 1.0f;
/* audio.enabled, read again as the settings change (DirectSoundDoWork):
false silences what is played, the mix going on as before so that the
voices play out in time, as the game expects; the mixer's gain fades to it
(sound_fade) */
static volatile BOOL sound_on = TRUE;
static float sound_gain = 1.0f;
/* audio.background_volume (0 to 1), and whether the window is in the
background now (platform_window_background), both read on the game's thread
(DirectSoundDoWork); the mixer's gain fades to it there (sound_target) */
static volatile float background_volume = 1.0f;
static volatile BOOL in_background;
/* audio.doppler */
static BOOL doppler_enabled = TRUE;
/* whether mono 3D voices go through the HRTF: on stereo, audio.spatial;
in the VR mode, vr.hrtf (spatial_hrtf, DirectSoundDoWork) */
static BOOL hrtf_enabled = FALSE;
/* audio.stereo_spread, 0 to 1: how far apart a placed stereo voice's two
channels are heard (stereo_spread_angle); 0 mixes them to one, as a mono 3D
voice (stereo_spread_read, DirectSoundDoWork) */
static float stereo_spread = STEREO_SPREAD_DEFAULT;
/* 2, 6 or 8 (audio.channels), chosen when the device first opens; the
game sets its mix bins by it, so it holds while the game runs */
static unsigned long output_channels = 2;
/* audio.channels "2.1": the stereo mix played on two speakers and a
subwoofer, the device carrying three channels (subwoofer_split) */
static BOOL subwoofer = FALSE;
/* audio.speaker_render "panned" on 5.1 or 7.1: the world's sounds from
their directions over every speaker round the listener (speaker_pan),
not from the Xbox's pairs; chosen with output_channels */
static BOOL speaker_panned = FALSE;

/* the I3DL2 listener properties (SetI3DL2Listener), which the reverb models:
DirectSound's defaults until the game sets an environment, their room level
leaving it silent; serial counts the changes. The mixer's, and the game's
(voices_lock), which the mixer takes when it has changed */
static DSI3DL2LISTENER environment =
{
	DSBVOLUME_MIN, 0, 0.0f, 1.49f, 0.83f, -2602, 0.007f, 200, 0.011f, 100.0f, 100.0f, 5000.0f
};
static unsigned long environment_serial;
static DSI3DL2LISTENER environment_set =
{
	DSBVOLUME_MIN, 0, 0.0f, 1.49f, 0.83f, -2602, 0.007f, 200, 0.011f, 100.0f, 100.0f, 5000.0f
};
static BOOL environment_changed;
/* audio.reverb */
static BOOL reverb_enabled = TRUE;

static float gain_from_millibels(LONG millibels)
{
	if (millibels <= DSBVOLUME_MIN)
		return 0.0f;
	return powf(10.0f, (float)millibels / 2000.0f);
}

/* a voice's gain to a mix bin (a speaker, an ear, the reverb) as the Xbox
played it. Recorded on an Xbox (OpenH1 issue 714, its sixth run: a 2D voice
stepped down in 2 dB steps from -40 dB), its levels are exact down to about
-44 dB, then lie on a straight line: a 2048th of full scale for each decibel
above -57 dB (-46 dB plays at -45.4, -54 at -56.7, -56 at -66.2), and from
-57 dB they are silent: the mixer skips a voice that is silent everywhere
(mix_voice). Above the knee, where the line crosses the true level, a gain
is as it is; the sign is kept (a stereo voice's difference on 5.1) */
static float voice_level(float gain)
{
	float size = fabsf(gain), level;

	if (size >= VOICE_LEVEL_KNEE)
		return gain;
	if (size <= 0.0f)
		return 0.0f;
	level = (VOICE_LEVEL_SILENT + 20.0f * log10f(size)) * VOICE_LEVEL_STEP;
	if (level <= 0.0f)
		return 0.0f;
	return gain < 0.0f ? -level : level;
}

/* value, or 0 once it is far too small to hear: the state of a filter or of
the reverb fed silence decays into the denormals, which many CPUs work out
slowly, and neither x86 nor ARM flushes them to zero by default */
static float flush_denormal(float value)
{
	return fabsf(value) < 1.0e-20f ? 0.0f : value;
}

/* cos(2 pi f / OUTPUT_RATE) of a filter's frequency f, within what the
output rate holds */
static float frequency_cosine(float frequency)
{
	if (frequency < 20.0f)
		frequency = 20.0f;
	if (frequency > 0.45f * OUTPUT_RATE)
		frequency = 0.45f * OUTPUT_RATE;
	return cosf(2.0f * 3.14159265f * frequency / OUTPUT_RATE);
}

/* the coefficient a of the one-pole low pass y = x + a (y' - x) whose gain is
gain (at most 1) at the frequency of cosine (frequency_cosine) */
static float lowpass_coefficient(float gain, float cosine)
{
	float a, b;

	if (gain >= 1.0f)
		return 0.0f;
	if (gain < 0.001f)
		gain = 0.001f;
	a = 1.0f - gain * gain;
	b = 1.0f - gain * gain * cosine;
	return (b - sqrtf(b * b - a * a)) / a;
}

/* ---------- decoding */

static const int ima_index_table[16] =
{
	-1, -1, -1, -1, 2, 4, 6, 8,
	-1, -1, -1, -1, 2, 4, 6, 8,
};

static const int ima_step_table[89] =
{
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
	50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
	253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
	1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
	3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
	11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
	32767,
};

static int ima_expand(int nibble, int *predictor, int *index)
{
	int step = ima_step_table[*index];
	int difference = step >> 3;

	if (nibble & 1) difference += step >> 2;
	if (nibble & 2) difference += step >> 1;
	if (nibble & 4) difference += step;
	if (nibble & 8) difference = -difference;
	*predictor += difference;
	if (*predictor > 32767) *predictor = 32767;
	if (*predictor < -32768) *predictor = -32768;
	*index += ima_index_table[nibble];
	if (*index < 0) *index = 0;
	if (*index > 88) *index = 88;
	return *predictor;
}

/* Xbox ADPCM: per block, a 4-byte header per channel (first sample, step
index), then 4-byte groups of eight nibbles, low nibble first, alternating
between channels; 64 samples per channel. The header's sample is the block's
first, and the nibbles code the 63 after it: the 64th nibble only pads the
block (the maps' sounds always have 0 there), and decoding it in place of the
header's sample put a wrong sample in every 64, a buzz at 344 Hz in 22 kHz
sounds. */
static short *decode_adpcm(const unsigned char *source, unsigned long size, unsigned long channels,
	unsigned long *frame_count)
{
	unsigned long block_bytes = XBOX_ADPCM_BLOCK_BYTES * channels;
	unsigned long blocks = size / block_bytes;
	short *samples = malloc((blocks ? blocks : 1) * XBOX_ADPCM_BLOCK_SAMPLES * channels * sizeof(short));
	unsigned long block, channel;

	if (!samples)
	{
		*frame_count = 0;
		return NULL;
	}
	for (block = 0; block < blocks; block++)
	{
		const unsigned char *data = source + block * block_bytes;
		short *output = samples + block * XBOX_ADPCM_BLOCK_SAMPLES * channels;

		for (channel = 0; channel < channels; channel++)
		{
			const unsigned char *header = data + channel * 4;
			int predictor = (short)(header[0] | (header[1] << 8));
			int index = header[2] > 88 ? 88 : header[2];
			unsigned long group, byte;

			output[channel] = (short)predictor;
			for (group = 0; group < 8; group++)
			{
				const unsigned char *nibbles = data + 4 * channels + (group * channels + channel) * 4;

				for (byte = 0; byte < 4; byte++)
				{
					/* nibble n codes sample n + 1 */
					unsigned long sample = group * 8 + byte * 2 + 1;

					output[sample * channels + channel] = (short)ima_expand(nibbles[byte] & 0xf, &predictor, &index);
					if (sample + 1 < XBOX_ADPCM_BLOCK_SAMPLES)
						output[(sample + 1) * channels + channel] = (short)ima_expand(nibbles[byte] >> 4, &predictor, &index);
				}
			}
		}
	}
	*frame_count = blocks * XBOX_ADPCM_BLOCK_SAMPLES;
	return samples;
}

static short *decode_pcm(const unsigned char *source, unsigned long size, unsigned long channels,
	unsigned long *frame_count)
{
	unsigned long frames = size / (2 * channels);
	short *samples = malloc((frames ? frames : 1) * channels * sizeof(short));

	if (samples)
		memcpy(samples, source, frames * channels * sizeof(short));
	*frame_count = samples ? frames : 0;
	return samples;
}

/* ---------- 3D */

static float dot3(const float *a, const float *b)
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* DirectSound's inverse distance law, held beyond the maximum distance. The
game sets a voice's maximum distance before its minimum, so the maximum can
be under the minimum for a moment: it is held at the minimum */
static float distance_attenuation(const struct sdl_stream *stream, float distance, float rolloff_factor)
{
	float minimum = stream->minimum_distance;
	float maximum = stream->maximum_distance > minimum ? stream->maximum_distance : minimum;

	if (minimum <= 0.0f || distance <= minimum)
		return 1.0f;
	if (distance > maximum)
		distance = maximum;
	return minimum / (minimum + rolloff_factor * (distance - minimum));
}

/* whether a voice is of a sound placed in the world: a 3D voice with 3D on,
or a stereo voice the game positions (dsound_sdl_stream_set_stereo_position:
a mod's stereo sound in place of a mono one, which the game plays on a
stereo channel; sound_manager.c's sound_stereo_placed). A sound in the world
is heard from where it is whatever its channels: a stereo voice's are spread
either side of it (the stereo spread), or at audio.stereo_spread 0 mixed to
one at the voice (their mean, so that a stereo file of the same sound on
both is the mono one exactly, mix_voice), and it takes the same way as a
mono 3D voice, through the HRTF or the pan, with its distance, Doppler
shift, obstruction and reverb. The Xbox's own stereo sounds (the music, the
menus, the cinematics, and its stereo sounds of the world: flybys, wind) are
never placed and play as they were */
static BOOL voice_in_world(const struct sdl_stream *stream)
{
	return (stream->has_3d && stream->mode != DS3DMODE_DISABLE) ||
		(stream->channels == 2 && stream->stereo_positioned);
}

/* ---------- Doppler

The game gives each 3D voice its velocity (units a second, relative to the
listener: sound_manager.c update_channels) and the Xbox's DirectSound shifted
its pitch by them, as a sound passing by is heard: a Banshee, a Ghost or a
plasma bolt rising as it comes and falling as it goes. An Xbox's shift is
the first order one: the frequency times 1 + (D v_listener - D v_source) / c,
c the speed of sound, D the Doppler factor, the velocities' parts along the
line from the listener to the source in metres a second (the distance
factor's metres a unit), the source's away from the listener, the
listener's towards the source. Recorded on an Xbox, a source passing at 20
units a second was shifted 1.178 coming and 0.822 going, and at 40, 1.356
and 0.644: the same either way, and twice as far at twice the speed, where
(c + D v_listener) / (c + D v_source) gives 1.216 and 0.849, then 1.551 and
0.738. Each part is held within the speed of sound, and the shift to an
octave either way, so that a projectile passing close by, or a velocity
that jumps (a teleport), takes no voice up out of hearing. A voice's shift
is the one its position and velocities give at each mix, moved to over
PARAMETER_RAMP_FRAMES as a change of its pitch is (doppler_heard): an
Xbox's moved with each of the game's updates and settled within 2 ms.
Recorded on an Xbox, a source passing at 40 units a second, its position set
every 34 ms, stepped its pitch at each set; a glide over 80 ms (as the mixer
had) was 166 cents off it, and 37 cents at 20 units a second. */

static float doppler_ratio(const struct sdl_stream *stream)
{
	float offset[3], distance, source_speed, listener_speed = 0.0f, ratio, limit = DOPPLER_SPEED_OF_SOUND;
	int axis;

	if (!doppler_enabled || !voice_in_world(stream))
		return 1.0f;
	for (axis = 0; axis < 3; axis++)
	{
		offset[axis] = stream->position[axis] -
			(stream->mode == DS3DMODE_HEADRELATIVE ? 0.0f : listener.position[axis]);
	}
	distance = sqrtf(dot3(offset, offset));
	if (distance < 1.0e-4f)
		return 1.0f;
	source_speed = DOPPLER_FACTOR * listener.distance_factor * dot3(stream->velocity, offset) / distance;
	/* (head-relative: the voice's velocity is the listener's already) */
	if (stream->mode != DS3DMODE_HEADRELATIVE)
		listener_speed = DOPPLER_FACTOR * listener.distance_factor * dot3(listener.velocity, offset) / distance;
	source_speed = source_speed < -limit ? -limit : source_speed > limit ? limit : source_speed;
	listener_speed = listener_speed < -limit ? -limit : listener_speed > limit ? limit : listener_speed;
	ratio = 1.0f + (listener_speed - source_speed) / DOPPLER_SPEED_OF_SOUND;
	if (ratio > DOPPLER_MAXIMUM_RATIO)
		ratio = DOPPLER_MAXIMUM_RATIO;
	if (ratio < 1.0f / DOPPLER_MAXIMUM_RATIO)
		ratio = 1.0f / DOPPLER_MAXIMUM_RATIO;
	return ratio;
}

/* the shift a voice plays in a mix: its doppler_ratio, kept for the
voices' report (the step ramps to it, mix_voice) */
static float doppler_heard(struct sdl_stream *stream)
{
	stream->current_doppler = doppler_ratio(stream);
	return stream->current_doppler;
}

/* inhouse (survey #11): far sounds arrive late (dsound_sdl_set_arrival_delay) */
static BOOL arrival_delay_on;

/* the frames a voice starting where it is now is held for: its distance
past ARRIVAL_NEAR over the speed of sound, at most ARRIVAL_LONGEST; none for
a voice not in the world or head-relative */
static unsigned long arrival_frames(const struct sdl_stream *stream)
{
	float offset[3], metres, seconds;
	int axis;

	if (!arrival_delay_on || !voice_in_world(stream) || stream->mode == DS3DMODE_HEADRELATIVE)
		return 0;
	for (axis = 0; axis < 3; axis++)
		offset[axis] = stream->position[axis] - listener.position[axis];
	metres = sqrtf(dot3(offset, offset)) * listener.distance_factor;
	seconds = (metres - ARRIVAL_NEAR) / DOPPLER_SPEED_OF_SOUND;
	if (seconds <= 0.0f)
		return 0;
	if (seconds > ARRIVAL_LONGEST)
		seconds = ARRIVAL_LONGEST;
	return (unsigned long)(seconds * OUTPUT_RATE + 0.5f);
}

/* ---------- the HRTF

On stereo (audio.spatial, spatial_hrtf), and in the VR mode (vr.hrtf), a
mono 3D voice reaches each ear as it would a head's, from its direction (the
listener's: the camera's, or in VR the head as it is tracked,
sound_manager.c refresh_listener), rather than panned between them: a
sound behind or above is told from one ahead or below. The Xbox's
DirectSound put its 3D voices through its own HRTF (DirectSoundUseFullHRTF)
and left the 2D ones (the menus, the music, the HUD) dry; so here.

Each ear hears the voice at its own level in each of HRTF_BANDS bands (to
500 Hz, 1, 2, 3, 4.5, 6.7, 10 and 14 kHz, and above) and after its own
delay, from a table of the directions an Xbox was recorded from (its final
output, a sweep 2 m away through Halo's own DirectSound calls, every 15
degrees round at 40, 20 and 0 degrees below and above, the sweep through
OpenH1's mixer with no HRTF beside it): for each, each ear's level in each
band (dB, least squares over its third octaves and octaves, the bands'
filters as they are here) and the left ear's delay after the right for a
sound to the right (frames: the Xbox's time between the ears, the lag of
their greatest cross-correlation below 1.5 kHz, less what the bands add to
it). A sound to the left is the mirror of one to the right. Between the
directions recorded, the table is interpolated (the levels in dB), round
and up and down; above and below 60 degrees, towards the poles, each
recorded straight up or down, the ears alike.
What the Xbox's recordings showed, and the model this replaces (Brown and
Duda's) did not:
	- the time between the ears hardly falls with the elevation: to the side
	  0.72 ms level, 0.70 at 20 degrees up or down, 0.61 at 40 (a sphere's
	  falls with its cosine, 0.53 at 40);
	- ahead, the ears' high frequencies a few dB up and down by the band
	  (5 kHz down 3 dB, 6.3 kHz down 5, 12.5 kHz level, 16 kHz down 4);
	- behind, a loss that grows with the frequency, 2 dB at 2.5 kHz, 11 at
	  8 kHz, 30 at 16 kHz, not a low pass's from 2 kHz;
	- to the side, the near ear 4 to 5 dB up to 1.5 kHz, level about 3 kHz
	  and 3 to 5 dB up again from 5 to 12 kHz; the far ear 9 to 23 dB down
	  above 3 kHz;
	- below and above, each its own peaks and dips (40 degrees below, 3 dB up
	  at 1.2 to 1.6 kHz; above, 3 to 4 dB down from 5 kHz and 8 dB at 16
	  kHz).
The bands: HRTF_BANDS - 1 low passes (2nd order, Butterworth) of the
voice, each band one's output less the one below's, the top band the voice
less the highest low pass's; so the bands add up to the voice itself, and a
direction whose bands are all at one level is that level and nothing else.
Each ear sums the low passes' outputs and the voice, weighted (the band's
gain less the next's), into its own line, and reads it its delay later
(Catmull-Rom), whole frames for a still sound, as the Xbox's.

A sound close to the head (within HRTF_NEAR) fades to the middle, the ears
alike and at once, as the pan centres one within its minimum distance. The
parameters ramp over PARAMETER_RAMP_FRAMES, as the gains do: a turn of the
head moves the sound smoothly from ear to ear, with no step. Recorded on an
Xbox, a step of the position went from 10% to 90% within 1 ms; ramped over
the whole mix, as they were, 8 ms at 480 frames a mix. Distance, the direct
path's obstruction and occlusion (its low pass), the room send and the
Doppler shift are the pan's, before the head's. When the choice changes
(audio.spatial set mid-game), each voice crossfades between the pan and the
HRTF over HRTF_FADE_FRAMES, both running meanwhile: no click. "speakers"
keeps the pan. On 5.1 the same, on the front and back pairs, a sound behind
heard as the direction mirrored ahead (surround_split), above and below a
little brighter on the far ear, as the Xbox's back pair (hrtf_behind). */

/* a direction of the table: each ear's level in each band (dB) and the left
ear's delay (frames) after the right, for a sound to the right */
struct hrtf_direction
{
	float left[HRTF_BANDS], right[HRTF_BANDS];
	float delay;
};

static const float hrtf_crossovers[HRTF_BANDS - 1] = { 500, 1000, 2000, 3000, 4500, 6700, 10000, 14000 };

/* round from ahead (0 degrees) to behind (180) to the right, every 15
degrees; 60, 40, 20 and 0 degrees below, and 20, 40 and 60 above. The 60
degree rows and the poles were recorded on an Xbox in the test bed's tenth
run: before, the table stopped at 40 and the poles were the mean of the 40
degree rows, which left a sound straight below (a Warthog's engine and
wheels, 70 to 80 degrees under its driver) 20 to 30 dB too bright above
4.5 kHz, and one 60 below up to 14 dB in a band */
static const struct hrtf_direction hrtf_table[HRTF_ELEVATIONS][HRTF_AZIMUTHS] =
{
	/* 60 degrees below (the test bed's tenth run) */
	{
		{ { -0.8f, -2.1f, -3.9f, 4.8f, -9.9f, -23.3f, -0.4f, -11.1f, -12.5f },
		  { -0.8f, -2.1f, -3.9f, 4.8f, -9.9f, -23.3f, -0.4f, -11.1f, -12.5f }, 0.00f }, /* 0 */
		{ { -1.3f, -3.1f, -5.5f, 5.1f, -15.8f, -25.9f, -0.2f, -22.8f, -14.6f },
		  { -0.1f, -1.3f, -2.5f, 3.7f, -5.4f, -20.0f, -1.2f, -7.4f, -11.5f }, 2.06f }, /* 15 */
		{ { -1.1f, -3.8f, -8.2f, 4.6f, -18.5f, -25.1f, -2.3f, -24.6f, -17.2f },
		  { 0.0f, -0.5f, -0.8f, 2.1f, -2.6f, -21.1f, -1.1f, -7.3f, -12.4f }, 3.62f }, /* 30 */
		{ { -0.9f, -3.6f, -19.3f, 0.0f, -26.6f, -10.9f, -11.3f, -38.1f, -24.0f },
		  { 0.3f, 0.7f, 2.5f, -1.8f, -0.7f, -21.8f, -0.3f, -11.3f, -17.0f }, 7.56f }, /* 45 */
		{ { -1.1f, -2.4f, -21.5f, -8.5f, -12.7f, -19.1f, -18.0f, -39.1f, -55.5f },
		  { 0.3f, 0.8f, 3.5f, -1.5f, -2.4f, -21.5f, -0.3f, -12.3f, -18.0f }, 8.88f }, /* 60 */
		{ { -1.4f, -1.4f, -13.1f, -21.4f, -19.6f, -16.5f, -32.0f, -46.3f, -66.7f },
		  { 0.4f, 0.9f, 4.0f, 0.6f, -5.2f, -22.4f, 0.0f, -14.4f, -17.4f }, 10.63f }, /* 75 */
		{ { -1.5f, -1.2f, -6.8f, -30.9f, -19.4f, -38.2f, -15.5f, -21.8f, -31.3f },
		  { 0.7f, 0.8f, 4.1f, 1.7f, -4.8f, -25.5f, -2.8f, -5.2f, -13.1f }, 12.81f }, /* 90 */
		{ { -1.5f, -1.3f, -13.4f, -35.2f, -15.7f, -18.2f, -23.4f, -24.2f, -30.9f },
		  { 0.7f, 0.8f, 3.8f, 0.7f, -6.7f, -28.2f, -4.4f, -6.4f, -14.1f }, 10.31f }, /* 105 */
		{ { -1.3f, -2.4f, -19.8f, -7.7f, -18.0f, -32.6f, -15.3f, -22.8f, -39.8f },
		  { 0.5f, 0.6f, 3.6f, -2.0f, -5.3f, -28.6f, -7.3f, -5.4f, -13.3f }, 8.81f }, /* 120 */
		{ { -1.3f, -4.7f, -8.0f, -5.1f, -28.0f, -27.7f, -10.7f, -22.5f, -23.7f },
		  { 0.4f, 0.1f, 3.3f, -5.0f, -3.8f, -26.5f, -7.0f, -5.8f, -12.2f }, 8.12f }, /* 135 */
		{ { -1.9f, -3.8f, -1.9f, -3.7f, -10.6f, -24.6f, -8.9f, -13.0f, -21.5f },
		  { -0.3f, -1.0f, 2.1f, -8.2f, -2.1f, -22.2f, -4.1f, -10.8f, -11.0f }, 4.00f }, /* 150 */
		{ { -1.9f, -2.6f, -0.8f, -3.9f, -7.8f, -25.7f, -5.8f, -14.4f, -21.2f },
		  { -0.7f, -1.4f, 1.4f, -6.9f, -2.8f, -22.9f, -4.2f, -9.5f, -13.0f }, 2.13f }, /* 165 */
		{ { -1.4f, -1.9f, 0.4f, -5.3f, -5.2f, -24.1f, -4.6f, -11.5f, -17.3f },
		  { -1.4f, -1.9f, 0.4f, -5.3f, -5.2f, -24.1f, -4.6f, -11.5f, -17.3f }, 0.00f }, /* 180 */
	},
	/* -40 degrees */
	{
		{ { -0.3f, -1.2f, 4.2f, 0.1f, 0.8f, -12.2f, -4.4f, 3.6f, -2.8f },
		  { -0.3f, -1.2f, 4.2f, 0.1f, 0.8f, -12.2f, -4.4f, 3.6f, -2.8f }, 0.00f }, /* 0 */
		{ { -0.8f, -1.2f, 2.6f, -2.0f, 0.4f, -18.3f, -3.3f, 0.7f, -7.7f },
		  { 0.8f, -0.6f, 5.0f, 1.5f, 1.6f, -7.6f, -3.9f, 4.9f, -0.5f }, 4.00f }, /* 15 */
		{ { -1.1f, -1.9f, 0.6f, -2.2f, -5.1f, -22.9f, -0.8f, -5.6f, -11.2f },
		  { 1.3f, 0.6f, 5.2f, 2.3f, 3.2f, -11.4f, -0.3f, 5.6f, -2.0f }, 7.50f }, /* 30 */
		{ { -1.6f, -2.3f, -5.7f, -1.5f, -9.6f, -26.9f, -7.0f, -12.3f, -16.9f },
		  { 2.0f, 2.2f, 4.9f, 3.9f, 2.7f, -16.1f, 7.5f, -13.1f, -1.8f }, 16.50f }, /* 45 */
		{ { -1.3f, -1.7f, -5.9f, -7.0f, -40.8f, -45.5f, -9.4f, -26.9f, -23.6f },
		  { 2.6f, 2.8f, 5.8f, 1.5f, 3.5f, -14.4f, 7.0f, -5.0f, -2.0f }, 21.50f }, /* 60 */
		{ { -1.2f, -0.4f, -6.4f, -40.6f, -33.9f, -14.1f, -30.1f, -17.1f, -33.5f },
		  { 2.7f, 2.9f, 6.4f, -1.9f, 3.9f, -6.3f, 0.2f, 6.2f, -14.0f }, 22.56f }, /* 75 */
		{ { -1.2f, -1.1f, -2.9f, -29.0f, -14.7f, -16.7f, -16.5f, -18.1f, -22.7f },
		  { 2.9f, 2.9f, 6.7f, -1.0f, 0.8f, 0.5f, -11.9f, 7.1f, -0.2f }, 25.00f }, /* 90 */
		{ { -1.4f, -1.0f, -5.5f, -36.2f, -19.6f, -13.6f, -28.4f, -16.1f, -23.1f },
		  { 2.6f, 2.3f, 6.3f, 0.5f, -3.3f, 0.1f, -12.5f, 6.5f, 0.0f }, 23.00f }, /* 105 */
		{ { -1.4f, -1.7f, -9.1f, -5.6f, -34.7f, -39.8f, -11.9f, -20.8f, -38.9f },
		  { 2.5f, 2.0f, 6.0f, 1.4f, -5.7f, -2.6f, -8.9f, 6.3f, -2.2f }, 21.19f }, /* 120 */
		{ { -1.6f, -3.4f, -4.9f, -3.0f, -12.7f, -20.7f, -6.8f, -19.2f, -22.6f },
		  { 1.3f, 1.1f, 5.7f, 0.5f, -6.7f, -8.3f, -6.7f, 2.1f, -10.6f }, 14.06f }, /* 135 */
		{ { -1.7f, -2.5f, -1.0f, -3.0f, -6.2f, -15.9f, -6.3f, -16.7f, -22.0f },
		  { 0.7f, -0.2f, 5.0f, 0.6f, -6.8f, -15.3f, -4.2f, -4.3f, -16.2f }, 8.12f }, /* 150 */
		{ { -1.0f, -2.0f, 0.8f, -0.1f, -5.4f, -17.6f, -6.1f, -14.5f, -23.6f },
		  { -0.1f, -1.0f, 4.5f, -0.9f, -5.9f, -16.7f, -4.4f, -9.8f, -22.1f }, 4.12f }, /* 165 */
		{ { -0.7f, -1.5f, 2.9f, 0.1f, -6.8f, -16.9f, -5.1f, -13.3f, -23.6f },
		  { -0.7f, -1.5f, 2.9f, 0.1f, -6.8f, -16.9f, -5.1f, -13.3f, -23.6f }, 0.00f }, /* 180 */
	},
	/* -20 degrees */
	{
		{ { 0.1f, 0.3f, 3.3f, -13.8f, 5.8f, -9.8f, -14.3f, 4.8f, -3.8f },
		  { 0.1f, 0.3f, 3.3f, -13.8f, 5.8f, -9.8f, -14.3f, 4.8f, -3.8f }, 0.00f }, /* 0 */
		{ { -0.4f, -0.9f, 1.2f, -14.8f, 4.5f, -15.7f, -17.4f, 2.2f, -8.4f },
		  { 0.4f, 1.0f, 4.7f, -16.6f, 6.5f, -3.5f, -13.5f, 5.8f, -0.5f }, 4.19f }, /* 15 */
		{ { -0.7f, -1.6f, -1.3f, -10.5f, -1.6f, -18.0f, -14.7f, -3.9f, -13.1f },
		  { 1.4f, 1.9f, 6.0f, -14.9f, 7.4f, -1.2f, -4.7f, 5.9f, -1.9f }, 9.94f }, /* 30 */
		{ { -0.8f, -2.0f, -4.7f, -4.4f, -6.3f, -12.3f, -16.5f, -9.1f, -18.5f },
		  { 2.0f, 2.6f, 6.2f, -11.8f, 7.6f, -3.9f, 4.3f, -1.6f, -1.1f }, 18.31f }, /* 45 */
		{ { -0.9f, -1.1f, -4.2f, -13.6f, -14.3f, -12.5f, -15.9f, -11.2f, -21.2f },
		  { 3.1f, 3.1f, 6.6f, -4.9f, 4.4f, 2.1f, 2.3f, 2.5f, -0.4f }, 24.38f }, /* 60 */
		{ { -1.1f, 1.0f, -6.5f, -8.1f, -13.6f, -36.4f, -13.9f, -18.4f, -21.0f },
		  { 3.2f, 3.3f, 6.6f, -0.2f, -3.7f, 5.8f, -3.4f, 5.0f, 1.9f }, 27.19f }, /* 75 */
		{ { -1.2f, 0.6f, -3.6f, -23.7f, -6.0f, -25.1f, -15.5f, -16.2f, -19.9f },
		  { 3.2f, 3.1f, 6.7f, 0.3f, -10.1f, 4.9f, -2.8f, 4.6f, 2.7f }, 28.81f }, /* 90 */
		{ { -1.3f, 1.2f, -8.3f, -31.9f, -9.2f, -37.9f, -17.7f, -15.5f, -21.4f },
		  { 2.8f, 2.7f, 6.7f, 0.1f, -13.2f, 1.8f, 0.1f, 3.5f, 2.5f }, 26.13f }, /* 105 */
		{ { -1.1f, -0.7f, -7.7f, -10.1f, -8.3f, -26.6f, -10.9f, -22.0f, -21.4f },
		  { 2.5f, 2.6f, 6.6f, -0.1f, -12.5f, -1.6f, 0.6f, 2.9f, 0.0f }, 24.56f }, /* 120 */
		{ { -1.2f, -2.3f, -8.2f, -1.7f, -10.8f, -33.4f, -14.4f, -13.5f, -25.0f },
		  { 1.6f, 1.7f, 6.7f, -8.5f, -3.1f, -9.5f, -1.0f, 0.6f, -8.9f }, 18.56f }, /* 135 */
		{ { -1.4f, -2.2f, -2.6f, -4.9f, -5.6f, -26.2f, -12.9f, -18.7f, -27.5f },
		  { 0.6f, 1.0f, 5.6f, -8.4f, -0.5f, -18.5f, -1.8f, -7.1f, -15.1f }, 10.50f }, /* 150 */
		{ { -1.2f, -1.3f, 0.4f, -3.1f, -2.5f, -25.8f, -9.6f, -15.5f, -24.0f },
		  { -0.1f, -0.2f, 4.4f, -9.0f, -1.0f, -16.6f, -6.3f, -17.3f, -20.4f }, 4.81f }, /* 165 */
		{ { -0.7f, -0.8f, 2.5f, -3.4f, -3.4f, -24.6f, -6.6f, -23.7f, -26.0f },
		  { -0.7f, -0.8f, 2.5f, -3.4f, -3.4f, -24.6f, -6.6f, -23.7f, -26.0f }, 0.00f }, /* 180 */
	},
	/* level */
	{
		{ { 1.1f, 0.6f, 0.4f, 0.6f, 2.1f, -1.4f, -13.0f, 2.2f, -4.4f },
		  { 1.1f, 0.6f, 0.4f, 0.6f, 2.1f, -1.4f, -13.0f, 2.2f, -4.4f }, 0.00f }, /* 0 */
		{ { 0.6f, -0.3f, -1.1f, -2.8f, 1.7f, -5.4f, -16.4f, 0.7f, -13.2f },
		  { 1.8f, 1.5f, 2.3f, -1.1f, 5.1f, -0.1f, -7.5f, 2.2f, 0.0f }, 4.69f }, /* 15 */
		{ { 0.4f, -1.7f, -4.4f, -1.8f, -7.8f, -10.9f, -14.3f, -5.8f, -18.1f },
		  { 2.1f, 2.7f, 3.6f, -1.2f, 6.7f, -0.2f, 0.1f, 1.3f, -0.7f }, 10.19f }, /* 30 */
		{ { 0.2f, -0.6f, -10.6f, 0.3f, -10.2f, -24.0f, -14.0f, -10.7f, -20.1f },
		  { 3.0f, 3.6f, 4.7f, -1.3f, 7.8f, -1.6f, 5.0f, -2.9f, -1.2f }, 19.56f }, /* 45 */
		{ { -0.5f, 1.4f, -7.8f, -24.8f, -3.8f, -29.2f, -18.5f, -14.4f, -27.6f },
		  { 3.4f, 4.3f, 5.4f, 0.5f, 5.2f, 1.1f, 5.6f, -0.6f, -0.4f }, 24.81f }, /* 60 */
		{ { -0.9f, 1.4f, -2.6f, -18.8f, -16.7f, -24.6f, -12.0f, -18.3f, -20.9f },
		  { 3.4f, 4.4f, 5.3f, 2.7f, -0.1f, 1.4f, 5.2f, 3.4f, 1.3f }, 29.06f }, /* 75 */
		{ { -0.9f, 0.6f, 0.0f, -11.1f, -9.1f, -23.4f, -11.4f, -15.0f, -20.9f },
		  { 3.6f, 4.5f, 5.5f, 3.6f, -3.7f, -0.3f, 5.0f, 5.3f, 1.3f }, 31.50f }, /* 90 */
		{ { -1.0f, 1.3f, -2.6f, -28.9f, -16.7f, -11.6f, -19.4f, -14.2f, -22.4f },
		  { 3.2f, 4.3f, 5.2f, 3.5f, -5.7f, -5.4f, 5.0f, 5.5f, 0.1f }, 28.44f }, /* 105 */
		{ { -0.7f, 1.3f, -10.4f, -12.8f, -6.2f, -37.7f, -16.6f, -15.7f, -28.3f },
		  { 2.9f, 4.3f, 4.3f, 5.0f, -12.5f, -17.6f, 6.5f, 2.3f, -3.9f }, 25.12f }, /* 120 */
		{ { -0.3f, -1.7f, -8.7f, -1.4f, -12.3f, -25.1f, -11.9f, -21.4f, -25.7f },
		  { 1.9f, 3.7f, 3.6f, 4.2f, -16.1f, -21.8f, 5.6f, -8.7f, -10.6f }, 19.94f }, /* 135 */
		{ { -0.6f, -2.1f, -3.3f, -4.8f, -5.7f, -30.2f, -10.2f, -31.3f, -28.3f },
		  { 1.1f, 2.6f, 2.7f, 1.9f, -6.3f, -20.6f, 0.1f, -20.9f, -18.2f }, 11.00f }, /* 150 */
		{ { -0.5f, -0.9f, -0.6f, -3.4f, -1.8f, -24.1f, -8.4f, -39.3f, -26.6f },
		  { 0.8f, 1.1f, 2.6f, -1.8f, -6.0f, -9.5f, -19.0f, -24.8f, -54.2f }, 5.44f }, /* 165 */
		{ { 0.2f, -0.1f, 1.5f, -2.2f, -3.1f, -13.3f, -9.8f, -31.9f, -26.2f },
		  { 0.2f, -0.1f, 1.5f, -2.2f, -3.1f, -13.3f, -9.8f, -31.9f, -26.2f }, 0.00f }, /* 180 */
	},
	/* +20 degrees */
	{
		{ { 1.5f, 0.2f, -0.6f, 2.8f, 0.3f, -0.4f, -6.3f, -1.3f, -6.8f },
		  { 1.5f, 0.2f, -0.6f, 2.8f, 0.3f, -0.4f, -6.3f, -1.3f, -6.8f }, 0.00f }, /* 0 */
		{ { 1.0f, -0.9f, -1.8f, -0.9f, 1.2f, -3.9f, -9.7f, -5.1f, -11.9f },
		  { 2.2f, 0.9f, 0.7f, 3.7f, 1.4f, 2.3f, -4.7f, 1.1f, -2.6f }, 4.25f }, /* 15 */
		{ { 0.2f, -2.0f, -4.2f, -2.2f, -8.6f, -6.2f, -18.0f, -9.2f, -16.4f },
		  { 3.1f, 1.9f, 1.6f, 4.8f, 1.6f, 4.2f, -0.1f, 1.5f, -2.6f }, 9.94f }, /* 30 */
		{ { 0.6f, -1.5f, -9.4f, 0.0f, -10.5f, -17.9f, -19.5f, -15.1f, -24.7f },
		  { 3.7f, 3.2f, 2.5f, 5.3f, 2.6f, 2.5f, 6.3f, -6.8f, -1.1f }, 18.38f }, /* 45 */
		{ { 0.2f, 0.4f, -5.5f, -17.3f, -6.8f, -18.8f, -19.8f, -16.7f, -26.2f },
		  { 4.1f, 3.9f, 2.9f, 6.3f, -0.3f, 3.4f, 6.2f, -0.4f, -2.3f }, 24.31f }, /* 60 */
		{ { -0.2f, 1.6f, -4.7f, -6.0f, -27.0f, -30.3f, -10.4f, -30.8f, -25.6f },
		  { 4.1f, 3.7f, 2.8f, 7.1f, -6.4f, 2.4f, 5.3f, 4.2f, -10.0f }, 27.94f }, /* 75 */
		{ { -0.2f, 0.4f, -0.2f, -15.0f, -3.0f, -12.7f, -8.3f, -22.4f, -24.8f },
		  { 4.3f, 3.6f, 3.2f, 7.3f, -9.9f, -0.7f, 5.5f, 5.5f, -8.0f }, 30.56f }, /* 90 */
		{ { -0.5f, 1.0f, -2.5f, -15.6f, -10.3f, -17.2f, -15.8f, -16.4f, -25.5f },
		  { 4.4f, 3.4f, 3.7f, 7.4f, -11.8f, -4.9f, 5.6f, 5.6f, -7.2f }, 28.50f }, /* 105 */
		{ { -0.2f, 0.2f, -5.6f, -13.0f, -8.2f, -32.9f, -13.6f, -21.8f, -27.9f },
		  { 4.0f, 2.9f, 3.8f, 6.7f, -14.6f, -15.4f, 7.0f, 1.3f, -10.2f }, 24.88f }, /* 120 */
		{ { 0.0f, -1.7f, -7.2f, -2.2f, -12.0f, -28.0f, -11.3f, -21.0f, -30.0f },
		  { 3.2f, 2.3f, 3.0f, 5.4f, -8.9f, -18.5f, 5.0f, -9.3f, -17.3f }, 19.06f }, /* 135 */
		{ { -0.4f, -2.1f, -3.6f, -4.5f, -10.4f, -8.7f, -16.6f, -22.8f, -29.5f },
		  { 2.6f, 1.2f, 2.3f, 3.7f, -8.3f, -8.3f, -1.8f, -21.7f, -19.2f }, 11.00f }, /* 150 */
		{ { 0.2f, -1.0f, -1.8f, -0.7f, -5.7f, -7.7f, -12.3f, -27.3f, -27.3f },
		  { 1.7f, -0.1f, 1.7f, 1.6f, -12.5f, -1.8f, -19.1f, -25.4f, -25.7f }, 5.19f }, /* 165 */
		{ { 1.0f, -0.6f, 0.2f, 1.5f, -14.0f, -2.2f, -16.3f, -24.9f, -27.5f },
		  { 1.0f, -0.6f, 0.2f, 1.5f, -14.0f, -2.2f, -16.3f, -24.9f, -27.5f }, 0.00f }, /* 180 */
	},
	/* +40 degrees */
	{
		{ { 1.1f, -0.2f, -0.1f, 2.3f, -1.5f, -0.9f, -7.0f, -0.1f, -17.9f },
		  { 1.1f, -0.2f, -0.1f, 2.3f, -1.5f, -0.9f, -7.0f, -0.1f, -17.9f }, 0.00f }, /* 0 */
		{ { 0.6f, -0.8f, -1.2f, -2.2f, 2.5f, -10.9f, -5.4f, -5.6f, -21.5f },
		  { 2.0f, 0.1f, 1.4f, 3.3f, -1.8f, 3.4f, -13.2f, 4.4f, -15.2f }, 3.88f }, /* 15 */
		{ { 0.4f, -1.6f, -2.9f, -4.0f, -0.7f, -12.4f, -4.2f, -12.6f, -20.9f },
		  { 2.4f, 0.7f, 2.2f, 3.6f, -1.8f, 5.6f, -11.7f, 5.4f, -2.3f }, 7.62f }, /* 30 */
		{ { 0.6f, -1.5f, -6.8f, -2.8f, -4.8f, -6.6f, -29.7f, -15.2f, -17.5f },
		  { 2.7f, 2.3f, 3.0f, 2.3f, 2.4f, 2.3f, 4.8f, 0.5f, 0.0f }, 16.81f }, /* 45 */
		{ { 0.4f, -0.7f, -4.4f, -4.7f, -14.4f, -5.3f, -18.9f, -12.0f, -25.6f },
		  { 2.9f, 3.0f, 3.2f, 3.2f, 2.4f, 0.0f, 6.3f, 0.4f, -0.4f }, 22.31f }, /* 60 */
		{ { 0.3f, -0.8f, -1.5f, -15.2f, -8.7f, -9.7f, -9.6f, -17.9f, -21.9f },
		  { 3.5f, 2.9f, 3.1f, 4.4f, 0.4f, 0.4f, 4.2f, 4.3f, -1.9f }, 24.44f }, /* 75 */
		{ { 0.2f, -0.7f, -1.1f, -17.8f, -5.2f, -20.1f, -10.4f, -16.5f, -28.5f },
		  { 3.6f, 2.9f, 3.2f, 4.6f, -0.2f, -1.4f, 3.3f, 5.9f, -5.1f }, 25.31f }, /* 90 */
		{ { 0.2f, -1.1f, -1.3f, -14.6f, -8.5f, -20.2f, -6.5f, -22.8f, -26.0f },
		  { 3.1f, 3.0f, 3.5f, 4.2f, 0.0f, -8.0f, 4.9f, 4.4f, -10.1f }, 24.69f }, /* 105 */
		{ { 0.1f, -1.2f, -2.9f, -8.5f, -12.1f, -14.5f, -6.4f, -36.7f, -26.2f },
		  { 3.0f, 2.4f, 3.2f, 4.1f, -1.5f, -11.6f, 5.0f, 1.7f, -12.3f }, 23.00f }, /* 120 */
		{ { 0.2f, -2.0f, -5.5f, -2.8f, -20.5f, -3.9f, -25.1f, -28.1f, -28.3f },
		  { 2.1f, 1.6f, 3.4f, 2.3f, -3.5f, -7.9f, 2.5f, -16.1f, -21.5f }, 15.44f }, /* 135 */
		{ { 0.1f, -2.0f, -3.5f, -1.7f, -17.3f, -3.5f, -12.8f, -35.4f, -27.1f },
		  { 1.7f, 0.3f, 2.9f, 1.3f, -15.4f, 2.1f, -9.8f, -17.9f, -24.1f }, 8.44f }, /* 150 */
		{ { 0.5f, -1.3f, -2.0f, 0.5f, -11.5f, -3.8f, -10.3f, -31.6f, -26.4f },
		  { 1.4f, -0.6f, 2.0f, 0.7f, -18.4f, 1.6f, -11.5f, -19.2f, -24.0f }, 4.25f }, /* 165 */
		{ { 1.0f, -1.0f, 0.4f, 1.2f, -19.2f, -0.1f, -9.6f, -25.8f, -24.9f },
		  { 1.0f, -1.0f, 0.4f, 1.2f, -19.2f, -0.1f, -9.6f, -25.8f, -24.9f }, 0.00f }, /* 180 */
	},
	/* 60 degrees above (the test bed's tenth run) */
	{
		{ { 0.0f, -1.1f, -1.1f, 1.5f, -6.9f, -1.8f, -5.1f, -0.7f, -9.8f },
		  { 0.0f, -1.1f, -1.1f, 1.5f, -6.9f, -1.8f, -5.1f, -0.7f, -9.8f }, 0.00f }, /* 0 */
		{ { 0.0f, -1.3f, -1.9f, -0.1f, -3.2f, -6.8f, -2.4f, -4.6f, -13.5f },
		  { 0.4f, -0.7f, -0.1f, 1.9f, -7.0f, 0.4f, -6.3f, 1.0f, -5.4f }, 2.12f }, /* 15 */
		{ { -0.1f, -1.5f, -2.5f, -1.7f, -3.1f, -6.2f, -5.4f, -4.8f, -15.4f },
		  { 0.5f, -0.6f, 0.7f, 1.5f, -5.0f, 0.6f, -5.1f, 2.5f, -3.9f }, 4.19f }, /* 30 */
		{ { -0.3f, -1.7f, -3.7f, -4.1f, -6.0f, -14.2f, -2.2f, -12.8f, -21.8f },
		  { 0.8f, -0.3f, 1.6f, 1.0f, -2.5f, 0.2f, -3.6f, 4.5f, -2.7f }, 7.94f }, /* 45 */
		{ { -0.3f, -2.0f, -4.0f, -5.2f, -8.0f, -11.9f, -7.3f, -7.8f, -20.4f },
		  { 0.7f, 0.3f, 1.9f, 0.8f, -1.8f, 0.0f, -2.8f, 5.2f, -3.0f }, 9.31f }, /* 60 */
		{ { -0.3f, -2.1f, -3.9f, -6.6f, -8.7f, -14.3f, -7.6f, -13.4f, -21.8f },
		  { 0.8f, 0.5f, 2.0f, 1.1f, -1.7f, -0.8f, -1.3f, 5.3f, -3.6f }, 10.19f }, /* 75 */
		{ { -0.6f, -2.2f, -3.8f, -8.9f, -9.0f, -20.5f, -6.1f, -20.6f, -28.9f },
		  { 1.0f, 0.5f, 2.1f, 1.1f, -1.4f, -3.8f, 1.5f, 4.0f, -6.1f }, 10.75f }, /* 90 */
		{ { -0.3f, -2.1f, -3.4f, -7.8f, -8.2f, -16.9f, -6.2f, -10.0f, -20.7f },
		  { 0.8f, 0.6f, 2.1f, 0.6f, -1.2f, -6.5f, 2.7f, 2.5f, -7.8f }, 10.12f }, /* 105 */
		{ { -0.3f, -1.9f, -3.3f, -6.6f, -7.7f, -18.6f, -3.7f, -8.1f, -21.4f },
		  { 0.7f, 0.4f, 2.0f, 0.3f, -1.4f, -8.5f, 3.2f, 1.1f, -9.2f }, 9.13f }, /* 120 */
		{ { -0.5f, -1.7f, -3.2f, -5.2f, -7.7f, -17.0f, -0.9f, -13.7f, -20.2f },
		  { 0.6f, -0.1f, 1.6f, 0.0f, -2.2f, -9.0f, 2.7f, 0.2f, -10.6f }, 7.75f }, /* 135 */
		{ { -0.2f, -1.3f, -2.0f, -2.7f, -4.2f, -16.1f, -0.3f, -9.1f, -18.9f },
		  { 0.2f, -0.6f, 0.9f, -0.2f, -4.7f, -9.3f, 1.8f, -1.8f, -12.2f }, 3.94f }, /* 150 */
		{ { -0.2f, -1.2f, -1.6f, -1.1f, -5.2f, -16.2f, 1.0f, -8.7f, -17.4f },
		  { -0.1f, -0.9f, 0.1f, -0.1f, -6.5f, -9.7f, 0.8f, -3.1f, -13.9f }, 2.00f }, /* 165 */
		{ { -0.1f, -0.9f, -0.6f, -0.2f, -6.0f, -13.4f, 1.4f, -5.5f, -15.8f },
		  { -0.1f, -0.9f, -0.6f, -0.2f, -6.0f, -13.4f, 1.4f, -5.5f, -15.8f }, 0.00f }, /* 180 */
	},
};
static const struct hrtf_direction hrtf_poles[2] =
{
	/* straight below and straight above (recorded, the test bed's tenth run) */
	{ { -0.3f, -0.3f, 2.0f, -32.3f, -40.1f, -22.4f, -19.1f, -43.1f, -31.9f },
	  { -0.3f, -0.3f, 2.0f, -32.3f, -40.1f, -22.4f, -19.1f, -43.1f, -31.9f }, 0.0f },
	{ { 0.1f, -0.9f, -0.5f, -0.9f, -4.4f, -8.4f, -1.4f, -0.5f, -13.4f },
	  { 0.1f, -0.9f, -0.5f, -0.9f, -4.4f, -8.4f, -1.4f, -0.5f, -13.4f }, 0.0f },
};

/* On 5.1 the Xbox's back pair played a sound behind as the direction
mirrored ahead (surround_split), but not quite: recorded there (its AC-3
decoded), at 135 degrees, 40 below and 40 above, the far ear 3 to 4 dB
brighter at 8 and 16 kHz than the 45 degrees it mirrors, and the near ear
within a dB of it, where at 120 and 150 degrees, level, the mirror is the
Xbox's to 0.6 dB. What the back pair adds to each ear's levels in each band
(dB, for a sound to the right; least squares as the table's, held near 0)
at 135 degrees, 40 below and 40 above; it fades out towards 90 and 180
degrees round (sin 2 azimuth), level and the poles (hrtf_place) */
static const struct
{
	float left[HRTF_BANDS], right[HRTF_BANDS];
} hrtf_behind[2] =
{
	{ { -0.1f, 0.1f, 1.6f, 0.2f, -1.6f, -1.6f, 1.4f, 4.2f, -1.5f },
	  { 0.2f, 0.1f, 0.3f, 0.1f, -0.1f, -1.2f, 0.0f, 4.2f, -2.2f } },
	{ { -0.1f, -0.4f, 0.5f, 0.5f, -4.2f, 4.3f, 3.3f, 4.9f, -5.4f },
	  { 0.1f, -0.2f, 0.1f, 0.3f, 0.1f, 0.3f, -0.8f, 0.6f, 1.1f } },
};

/* the table hrtf_lookup reads: the Xbox's (hrtf_table, hrtf_poles), or with
audio.hrtf_file one fitted to a SOFA file's measured responses (hrtf_fit,
hrtf_load) */
static struct hrtf_direction hrtf_fitted[HRTF_ELEVATIONS][HRTF_AZIMUTHS], hrtf_fitted_poles[2];
static const struct hrtf_direction (*hrtf_rows)[HRTF_AZIMUTHS] = hrtf_table;
static const struct hrtf_direction *hrtf_ends = hrtf_poles;

/* the elevations of the table's rows, with the poles below and above */
static const float hrtf_elevations[HRTF_ELEVATIONS + 2] = { -90.0f, -60.0f, -40.0f, -20.0f, 0.0f, 20.0f, 40.0f, 60.0f, 90.0f };

static struct
{
	/* each low pass's b0 (and b2), b1, a1 and a2 (a0 1) */
	float lowpass[HRTF_BANDS - 1][4];
} hrtf;

/* inhouse (survey #15, dsound_sdl_set_elevation_cues): height heard
sharper above 4.5 kHz. The table's elevation rows are the Xbox's, and
coarse: about 0.65 dB a 10 degree step ahead, 4 to 12 kHz, where Steam's
HRTF gives 1.9. The pinna's first notch moves up with elevation (Iida et
al. 2007; Brown and Duda 1998): ELEVATION_NOTCH_DEPTH dB deep, a gaussian
ELEVATION_NOTCH_WIDTH octaves wide in log frequency, at
ELEVATION_NOTCH_LEVEL Hz for a level sound and an octave higher every
ELEVATION_NOTCH_RISE degrees up. It fades out past 30 degrees up (gone at
75) and past 45 down (gone at 75). Each band from ELEVATION_NOTCH_FIRST up
is given the notch's mean power over it, less what the level notch gives
it, so a level sound is the table's as it was. Worked out every 5 degrees
(hrtf_initialize) */
#define ELEVATION_NOTCH_LEVEL 7300.0f
#define ELEVATION_NOTCH_RISE 75.0f
#define ELEVATION_NOTCH_DEPTH 12.0f
#define ELEVATION_NOTCH_WIDTH 0.25f
#define ELEVATION_NOTCH_FIRST 5
#define ELEVATION_NOTCH_STEPS 37
static BOOL elevation_cues_on;
static float elevation_notch[ELEVATION_NOTCH_STEPS][HRTF_BANDS];

/* the notch's level in each band (dB) at elevation (degrees) */
static void elevation_notch_bands(float elevation, float *bands)
{
	float centre = ELEVATION_NOTCH_LEVEL * powf(2.0f, elevation / ELEVATION_NOTCH_RISE), depth = ELEVATION_NOTCH_DEPTH;
	int band, n;

	if (elevation > 30.0f)
		depth *= elevation < 75.0f ? (75.0f - elevation) / 45.0f : 0.0f;
	else if (elevation < -45.0f)
		depth *= elevation > -75.0f ? (elevation + 75.0f) / 30.0f : 0.0f;
	for (band = 0; band < HRTF_BANDS; band++)
	{
		float low = band > 0 ? hrtf_crossovers[band - 1] : 125.0f;
		float high = band < HRTF_BANDS - 1 ? hrtf_crossovers[band] : 20000.0f;
		double power = 0.0;

		for (n = 0; n < 32; n++)
		{
			float frequency = low * powf(high / low, ((float)n + 0.5f) / 32.0f);
			float octaves = log2f(frequency / centre) / ELEVATION_NOTCH_WIDTH;

			power += pow(10.0, -depth * expf(-octaves * octaves) / 10.0);
		}
		bands[band] = band < ELEVATION_NOTCH_FIRST ? 0.0f : (float)(10.0 * log10(power / 32.0));
	}
}

static void hrtf_initialize(void)
{
	int band;

	/* (RBJ's low pass, Q 1 / sqrt(2)) */
	for (band = 0; band < HRTF_BANDS - 1; band++)
	{
		float w = 2.0f * 3.14159265f * hrtf_crossovers[band] / OUTPUT_RATE;
		float alpha = sinf(w) / (2.0f * 0.70710678f), cosine = cosf(w), a0 = 1.0f + alpha;

		hrtf.lowpass[band][0] = 0.5f * (1.0f - cosine) / a0;
		hrtf.lowpass[band][1] = (1.0f - cosine) / a0;
		hrtf.lowpass[band][2] = -2.0f * cosine / a0;
		hrtf.lowpass[band][3] = (1.0f - alpha) / a0;
	}
	{
		float level[HRTF_BANDS];
		int step;

		elevation_notch_bands(0.0f, level);
		for (step = 0; step < ELEVATION_NOTCH_STEPS; step++)
		{
			elevation_notch_bands(-90.0f + 5.0f * (float)step, elevation_notch[step]);
			for (band = 0; band < HRTF_BANDS; band++)
				elevation_notch[step][band] -= level[band];
		}
	}
}

/* DirectSound's azimuth (degrees, -180 to 180, the right positive) and
elevation (-90 to 90) of a direction right, up and ahead: in each octant
45 degrees times the lesser side over the greater, and 90 less the
greater's turn past 45 (surround_split's) */
static void hrtf_angles(float right, float up, float ahead, float *azimuth, float *elevation)
{
	float horizontal = sqrtf(right * right + ahead * ahead), height = fabsf(up);
	float front = fabsf(ahead), side = fabsf(right);

	if (height < horizontal)
		*elevation = height / horizontal * 45.0f;
	else
		*elevation = height > 0.0f ? 90.0f - horizontal / height * 45.0f : 0.0f;
	if (up < 0.0f)
		*elevation = -*elevation;
	if (front > side)
		*azimuth = side / front * 45.0f;
	else
		*azimuth = side > 0.0f ? 90.0f - front / side * 45.0f : 0.0f;
	if (ahead < 0.0f)
		*azimuth = 180.0f - *azimuth;
	if (right < 0.0f)
		*azimuth = -*azimuth;
}

/* out blended from a to b by t (0 to 1) */
static void hrtf_blend(const struct hrtf_direction *a, const struct hrtf_direction *b, float t,
	struct hrtf_direction *out)
{
	int band;

	for (band = 0; band < HRTF_BANDS; band++)
	{
		out->left[band] = a->left[band] + (b->left[band] - a->left[band]) * t;
		out->right[band] = a->right[band] + (b->right[band] - a->right[band]) * t;
	}
	out->delay = a->delay + (b->delay - a->delay) * t;
}

/* (clarity F1, dsound_sdl_set_diffuse_eq: "enhanced" and "inhouse",
not "xbox") the HRTF equalised to its diffuse field. Every
direction of the table shares the head's and ears' response to sound from
all round, which headphones voiced for a diffuse field (as most are) add
again: a 3D sound came out 4 to 6 dB down from 4 to 8 kHz ahead and 7 at
3 kHz to the side against the same sound played in the head. Each band
loses the table's power mean over the sphere and both ears (its rows
weighted by the cosine of their elevation, their end columns by half, the
poles by their 15 degree caps), less that mean's loudness: pink noise's
share of each band K-weighted (BS.1770's), so a sound from all round is as
loud as it was and the mix's headroom stays where it is. Worked out from
the table in use (the Xbox's, or audio.hrtf_file's fit) the first time it
is read. Not for the transaural canceller: its speakers' paths are the
head's own, and through it the ears get the table's signal itself */
static BOOL diffuse_eq_on;
static BOOL transaural_mixing;
static float hrtf_diffuse[HRTF_BANDS];
static const struct hrtf_direction (*hrtf_diffuse_of)[HRTF_AZIMUTHS];

static void hrtf_diffuse_make(void)
{
	/* (pink noise's K-weighted power in each band, 20 Hz to 20 kHz) */
	static const double loudness[HRTF_BANDS] =
	{
		0.2181, 0.0768, 0.1118, 0.0950, 0.1044, 0.1047, 0.1059, 0.0890, 0.0943
	};
	double power[HRTF_BANDS] = { 0 }, weight = 0.0, heard = 0.0, shares = 0.0, level;
	double radians = 3.14159265358979 / 180.0;
	/* (a pole's cap to 75 degrees, over a row's 20 degrees of band, a
	row's columns' weight) */
	double cap = (1.0 - cos(15.0 * radians)) / (20.0 * radians) * (HRTF_AZIMUTHS - 1);
	int row, column, band, end;

	for (row = 0; row < HRTF_ELEVATIONS; row++)
		for (column = 0; column < HRTF_AZIMUTHS; column++)
		{
			double w = cos(hrtf_elevations[row + 1] * radians) * (column == 0 || column == HRTF_AZIMUTHS - 1 ? 0.5 : 1.0);

			for (band = 0; band < HRTF_BANDS; band++)
				power[band] += w * 0.5 * (pow(10.0, hrtf_rows[row][column].left[band] / 10.0) +
					pow(10.0, hrtf_rows[row][column].right[band] / 10.0));
			weight += w;
		}
	for (end = 0; end < 2; end++)
	{
		for (band = 0; band < HRTF_BANDS; band++)
			power[band] += cap * 0.5 * (pow(10.0, hrtf_ends[end].left[band] / 10.0) +
				pow(10.0, hrtf_ends[end].right[band] / 10.0));
		weight += cap;
	}
	for (band = 0; band < HRTF_BANDS; band++)
	{
		power[band] /= weight;
		heard += loudness[band] * power[band];
		shares += loudness[band];
	}
	level = 10.0 * log10(heard / shares);
	for (band = 0; band < HRTF_BANDS; band++)
		hrtf_diffuse[band] = (float)(10.0 * log10(power[band]) - level);
	hrtf_diffuse_of = hrtf_rows;
	platform_log("audio: the HRTF's diffuse field, dB a band: %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f",
		hrtf_diffuse[0], hrtf_diffuse[1], hrtf_diffuse[2], hrtf_diffuse[3], hrtf_diffuse[4], hrtf_diffuse[5],
		hrtf_diffuse[6], hrtf_diffuse[7], hrtf_diffuse[8]);
}

/* the table at azimuth (degrees, 0 ahead to 180 behind, to the right) and
elevation (-90 to 90), interpolated round, and up and down between its rows
and the poles */
static void hrtf_lookup(float azimuth, float elevation, struct hrtf_direction *out)
{
	const float *rows = hrtf_elevations;
	float column = azimuth / 15.0f, round;
	struct hrtf_direction at[2];
	int first, row, side;

	column = column < 0.0f ? 0.0f : column > HRTF_AZIMUTHS - 1 ? (float)(HRTF_AZIMUTHS - 1) : column;
	first = (int)column < HRTF_AZIMUTHS - 1 ? (int)column : HRTF_AZIMUTHS - 2;
	round = column - (float)first;
	elevation = elevation < -90.0f ? -90.0f : elevation > 90.0f ? 90.0f : elevation;
	for (row = 0; row < HRTF_ELEVATIONS && elevation > rows[row + 1]; row++)
		;
	for (side = 0; side < 2; side++)
	{
		int at_row = row + side;

		if (at_row == 0)
			at[side] = hrtf_ends[0];
		else if (at_row == HRTF_ELEVATIONS + 1)
			at[side] = hrtf_ends[1];
		else
			hrtf_blend(&hrtf_rows[at_row - 1][first], &hrtf_rows[at_row - 1][first + 1], round, &at[side]);
	}
	hrtf_blend(&at[0], &at[1], (elevation - rows[row]) / (rows[row + 1] - rows[row]), out);
	if (diffuse_eq_on && !transaural_mixing)
	{
		int band;

		if (hrtf_diffuse_of != hrtf_rows)
			hrtf_diffuse_make();
		for (band = 0; band < HRTF_BANDS; band++)
		{
			out->left[band] -= hrtf_diffuse[band];
			out->right[band] -= hrtf_diffuse[band];
		}
	}
	if (elevation_cues_on)
	{
		/* (inhouse, survey #15: the pinna's notch where the elevation puts
		it, both ears) */
		float step = (elevation + 90.0f) / 5.0f, along;
		int at_step = (int)step < ELEVATION_NOTCH_STEPS - 1 ? (int)step : ELEVATION_NOTCH_STEPS - 2, band;

		along = step - (float)at_step;
		for (band = ELEVATION_NOTCH_FIRST; band < HRTF_BANDS; band++)
		{
			float added = elevation_notch[at_step][band] +
				(elevation_notch[at_step + 1][band] - elevation_notch[at_step][band]) * along;

			out->left[band] += added;
			out->right[band] += added;
		}
	}
}

/* ---------- the HRTF fitted to measured responses (audio.hrtf_file)

With audio.hrtf_file, the table is fitted when the sound starts to a SOFA
file's measured head-related impulse responses (hrtf_sofa.c reads them;
hrtf_load), in the same bands and one delay a direction, at the Xbox's
directions and poles, so the mixer and its cost are the Xbox's table's. For
each of the table's directions: the measured directions within
HRTF_FIT_SAME_DEGREES of it on the sphere (great-circle), all alike; if
none is that near, the HRTF_FIT_NEAREST nearest, weighted by the inverse of
their distance. A direction measured to the left counts as its mirror to the
right (its ears swapped). Each ear's level in each band: its response's
mean power over the band (from 0 Hz, split at hrtf_crossovers, to
HRTF_FIT_TOP_HERTZ or the file's half rate), the directions' blended as
power. The delay: the left ear's onset (where its response first reaches
HRTF_FIT_ONSET of its peak, -20 dB, interpolated), with its Data.Delay,
after the right's, in output frames (blended as frames), 0 to
HRTF_FRAMES - 3. Ahead, behind and at the poles the ears are made alike
(their mean power) and the delay 0, as the Xbox's are, so that a sound
crossing from right to left does not step. Then every level is moved alike,
so that a sound ahead is as loud overall (the mean power of both ears'
bands) as the Xbox's. On 5.1 hrtf_behind is added as to the Xbox's. */

#define HRTF_FIT_NEAREST 3
#define HRTF_FIT_SAME_DEGREES 0.5
#define HRTF_FIT_TOP_HERTZ 20000.0
#define HRTF_FIT_ONSET 0.1
#define HRTF_FIT_PI 3.14159265358979323846

/* a measured direction's figures: each ear's bands (dB) and the left ear's
delay after the right (output frames), worked out when first needed */
struct hrtf_fit_measured
{
	BOOL done;
	double decibels[2][HRTF_BANDS];
	double delay;
};

struct hrtf_fit_input
{
	unsigned long measurements, samples;
	double rate;
	const float *responses;
	const double *delays;
	double (*vectors)[3]; /* each measured direction's right, up and ahead */
	struct hrtf_fit_measured *measured;
};

static void hrtf_fit_fft(double *re, double *im, unsigned long size)
{
	unsigned long i, j = 0, bit, length, k;

	for (i = 1; i < size; i++)
	{
		for (bit = size >> 1; j & bit; bit >>= 1)
			j ^= bit;
		j ^= bit;
		if (i < j)
		{
			double r = re[i], m = im[i];

			re[i] = re[j];
			im[i] = im[j];
			re[j] = r;
			im[j] = m;
		}
	}
	for (length = 2; length <= size; length <<= 1)
		for (k = 0; k < length / 2; k++)
		{
			double angle = -2.0 * HRTF_FIT_PI * (double)k / (double)length, wr = cos(angle), wi = sin(angle);

			for (i = k; i < size; i += length)
			{
				unsigned long other = i + length / 2;
				double r = re[other] * wr - im[other] * wi, m = re[other] * wi + im[other] * wr;

				re[other] = re[i] - r;
				im[other] = im[i] - m;
				re[i] += r;
				im[i] += m;
			}
		}
}

/* where response first reaches HRTF_FIT_ONSET of its peak (samples) */
static double hrtf_fit_onset(const float *response, unsigned long samples)
{
	double peak = 0.0, threshold;
	unsigned long n;

	for (n = 0; n < samples; n++)
		peak = fabs(response[n]) > peak ? fabs(response[n]) : peak;
	threshold = HRTF_FIT_ONSET * peak;
	for (n = 0; peak > 0.0 && n < samples; n++)
		if (fabs(response[n]) >= threshold)
		{
			double before = n ? fabs(response[n - 1]) : 0.0, at = fabs(response[n]);

			return n ? (double)(n - 1) + (threshold - before) / (at - before) : 0.0;
		}
	return 0.0;
}

/* measured direction m's figures (input->measured[m]); FALSE if a band
holds no frequency of its responses (a rate too low) */
static BOOL hrtf_fit_measure(const struct hrtf_fit_input *input, unsigned long m)
{
	struct hrtf_fit_measured *measured = &input->measured[m];
	unsigned long size = 512, k;
	double top = input->rate / 2.0 < HRTF_FIT_TOP_HERTZ ? input->rate / 2.0 : HRTF_FIT_TOP_HERTZ, onset[2];
	double *re, *im;
	int ear, band;

	if (measured->done)
		return TRUE;
	while (size < input->samples)
		size <<= 1;
	re = malloc(size * sizeof(double));
	im = malloc(size * sizeof(double));
	if (!re || !im)
	{
		free(re);
		free(im);
		return FALSE;
	}
	for (ear = 0; ear < 2; ear++)
	{
		const float *response = input->responses + (m * 2 + (unsigned long)ear) * input->samples;
		double power[HRTF_BANDS] = { 0 };
		unsigned long bins[HRTF_BANDS] = { 0 };

		for (k = 0; k < size; k++)
		{
			re[k] = k < input->samples ? response[k] : 0.0;
			im[k] = 0.0;
		}
		hrtf_fit_fft(re, im, size);
		for (k = 0; k <= size / 2; k++)
		{
			double hertz = (double)k * input->rate / (double)size;

			if (hertz >= top)
				break;
			for (band = 0; band < HRTF_BANDS - 1 && hertz >= hrtf_crossovers[band]; band++)
				;
			power[band] += re[k] * re[k] + im[k] * im[k];
			bins[band]++;
		}
		for (band = 0; band < HRTF_BANDS; band++)
		{
			if (!bins[band])
			{
				free(re);
				free(im);
				return FALSE;
			}
			measured->decibels[ear][band] = 10.0 * log10(power[band] / (double)bins[band] + 1.0e-30);
		}
		onset[ear] = input->delays[m * 2 + (unsigned long)ear] + hrtf_fit_onset(response, input->samples);
	}
	free(re);
	free(im);
	measured->delay = (onset[0] - onset[1]) * OUTPUT_RATE / input->rate;
	measured->done = TRUE;
	return TRUE;
}

/* the dot product of the table's direction target (right, up, ahead) with
candidate c: measured direction c / 2, mirrored (to the other side, its
ears swapped) if c is odd */
static double hrtf_fit_dot(const struct hrtf_fit_input *input, const double *target, unsigned long c)
{
	const double *v = input->vectors[c / 2];

	return target[0] * (c & 1 ? -v[0] : v[0]) + target[1] * v[1] + target[2] * v[2];
}

/* the table's direction target (a unit vector right, up and ahead) fitted
from the measured ones (out); FALSE if a band is empty */
static BOOL hrtf_fit_direction(const struct hrtf_fit_input *input, const double *target, struct hrtf_direction *out)
{
	double same = cos(HRTF_FIT_SAME_DEGREES * HRTF_FIT_PI / 180.0);
	double power[2][HRTF_BANDS] = { { 0 } }, delay = 0.0, weights = 0.0, nearest_dot[HRTF_FIT_NEAREST];
	unsigned long nearest[HRTF_FIT_NEAREST], c, candidates = input->measurements * 2;
	int found = 0, i, ear, band;

	/* (the nearest few, nearest first) */
	for (c = 0; c < candidates; c++)
	{
		double dot = hrtf_fit_dot(input, target, c);

		if (found == HRTF_FIT_NEAREST && dot <= nearest_dot[HRTF_FIT_NEAREST - 1])
			continue;
		i = found < HRTF_FIT_NEAREST ? found++ : HRTF_FIT_NEAREST - 1;
		for (; i > 0 && nearest_dot[i - 1] < dot; i--)
		{
			nearest_dot[i] = nearest_dot[i - 1];
			nearest[i] = nearest[i - 1];
		}
		nearest_dot[i] = dot;
		nearest[i] = c;
	}
	for (c = 0; c < candidates; c++)
	{
		double dot = hrtf_fit_dot(input, target, c), weight = 0.0;
		unsigned long m = c / 2;
		int mirrored = (int)(c & 1);

		if (nearest_dot[0] >= same)
			weight = dot >= same ? 1.0 : 0.0;
		else
			for (i = 0; i < found; i++)
				if (nearest[i] == c)
					weight = 1.0 / acos(dot > -1.0 ? dot : -1.0);
		if (weight <= 0.0)
			continue;
		if (!hrtf_fit_measure(input, m))
			return FALSE;
		for (ear = 0; ear < 2; ear++)
			for (band = 0; band < HRTF_BANDS; band++)
				power[ear][band] += weight * pow(10.0, input->measured[m].decibels[ear ^ mirrored][band] / 10.0);
		delay += weight * (mirrored ? -input->measured[m].delay : input->measured[m].delay);
		weights += weight;
	}
	if (weights <= 0.0)
		return FALSE;
	for (ear = 0; ear < 2; ear++)
		for (band = 0; band < HRTF_BANDS; band++)
			(ear ? out->right : out->left)[band] = (float)(10.0 * log10(power[ear][band] / weights + 1.0e-30));
	delay /= weights;
	out->delay = (float)(delay < 0.0 ? 0.0 : delay > HRTF_FRAMES - 3 ? HRTF_FRAMES - 3 : delay);
	return TRUE;
}

/* direction's ears alike (their mean power) and no delay */
static void hrtf_fit_alike(struct hrtf_direction *direction)
{
	int band;

	for (band = 0; band < HRTF_BANDS; band++)
	{
		double power = 0.5 * (pow(10.0, direction->left[band] / 10.0) + pow(10.0, direction->right[band] / 10.0));

		direction->left[band] = direction->right[band] = (float)(10.0 * log10(power + 1.0e-30));
	}
	direction->delay = 0.0f;
}

/* a direction's overall level (dB): the mean power of both ears' bands */
static double hrtf_fit_level(const struct hrtf_direction *direction)
{
	double power = 0.0;
	int band;

	for (band = 0; band < HRTF_BANDS; band++)
		power += pow(10.0, direction->left[band] / 10.0) + pow(10.0, direction->right[band] / 10.0);
	return 10.0 * log10(power / (2.0 * HRTF_BANDS));
}

/* the table fitted to measured responses (hrtf_sofa.h's: measurements x 2
ears x samples at rate; each one's direction, its azimuth counterclockwise
and elevation in degrees, and each ear's delay in samples), and the mixer
switched to it (hrtf_rows, hrtf_ends); FALSE, and why, if it cannot be */
static BOOL hrtf_fit(unsigned long measurements, unsigned long samples, double rate, const float *responses,
	const double *directions, const double *delays, char *why, size_t why_size)
{
	static struct hrtf_direction table[HRTF_ELEVATIONS][HRTF_AZIMUTHS], poles[2];
	struct hrtf_fit_input input;
	double offset;
	unsigned long m;
	int row, column, band;
	BOOL fitted = TRUE;

	if (!measurements || samples < 8 || !(rate > 0.0))
	{
		snprintf(why, why_size, "it holds no responses");
		return FALSE;
	}
	input.measurements = measurements;
	input.samples = samples;
	input.rate = rate;
	input.responses = responses;
	input.delays = delays;
	input.vectors = malloc(measurements * sizeof(*input.vectors));
	input.measured = calloc(measurements, sizeof(*input.measured));
	if (!input.vectors || !input.measured)
	{
		free(input.vectors);
		free(input.measured);
		snprintf(why, why_size, "there is not the memory to fit it");
		return FALSE;
	}
	for (m = 0; m < measurements; m++)
	{
		double azimuth = directions[m * 2] * (HRTF_FIT_PI / 180.0), elevation = directions[m * 2 + 1] * (HRTF_FIT_PI / 180.0);

		/* (SOFA's azimuth is to the left) */
		input.vectors[m][0] = -sin(azimuth) * cos(elevation);
		input.vectors[m][1] = sin(elevation);
		input.vectors[m][2] = cos(azimuth) * cos(elevation);
	}
	for (row = 0; row < HRTF_ELEVATIONS + 2 && fitted; row++)
	{
		BOOL pole = row == 0 || row == HRTF_ELEVATIONS + 1;
		double elevation = hrtf_elevations[row] * (HRTF_FIT_PI / 180.0);

		for (column = 0; column < (pole ? 1 : HRTF_AZIMUTHS) && fitted; column++)
		{
			double azimuth = column * 15.0 * (HRTF_FIT_PI / 180.0);
			double target[3] = { sin(azimuth) * cos(elevation), sin(elevation), cos(azimuth) * cos(elevation) };
			struct hrtf_direction *direction = pole ? &poles[row != 0] : &table[row - 1][column];

			fitted = hrtf_fit_direction(&input, target, direction);
			if (pole || column == 0 || column == HRTF_AZIMUTHS - 1)
				hrtf_fit_alike(direction);
		}
	}
	free(input.vectors);
	free(input.measured);
	if (!fitted)
	{
		snprintf(why, why_size, "its responses do not reach every band (a rate of %.0f Hz; at least %.0f)", rate,
			2.0 * hrtf_crossovers[HRTF_BANDS - 2] + 1000.0);
		return FALSE;
	}
	/* (as loud ahead as the Xbox's) */
	offset = hrtf_fit_level(&hrtf_table[HRTF_ELEVATIONS / 2][0]) - hrtf_fit_level(&table[HRTF_ELEVATIONS / 2][0]);
	for (row = 0; row < HRTF_ELEVATIONS + 2; row++)
		for (column = 0; column < (row < HRTF_ELEVATIONS ? HRTF_AZIMUTHS : 1); column++)
		{
			struct hrtf_direction *direction = row < HRTF_ELEVATIONS ? &table[row][column] : &poles[row - HRTF_ELEVATIONS];

			for (band = 0; band < HRTF_BANDS; band++)
			{
				direction->left[band] = (float)(direction->left[band] + offset);
				direction->right[band] = (float)(direction->right[band] + offset);
			}
		}
	memcpy(hrtf_fitted, table, sizeof(hrtf_fitted));
	memcpy(hrtf_fitted_poles, poles, sizeof(hrtf_fitted_poles));
	hrtf_rows = (const struct hrtf_direction (*)[HRTF_AZIMUTHS])hrtf_fitted;
	hrtf_ends = hrtf_fitted_poles;
	return TRUE;
}

static BOOL hrtf_fir_active(void);
static void hrtf_fir_place_into(float right, float up, float ahead, float distance, float meters, BOOL near_field,
	struct hrtf_parameters *parameters);

/* the HRTF's parameters for a sound right, up and ahead of the head, as
far away (world units); behind: on 5.1, a sound behind mirrored ahead, as
the back pair plays it (hrtf_behind) */
static void hrtf_place(float right, float up, float ahead, float distance, BOOL behind,
	struct hrtf_parameters *parameters)
{
	float strength = distance < HRTF_NEAR ? distance / HRTF_NEAR : 1.0f, azimuth = 0.0f, elevation = 0.0f;
	struct hrtf_direction direction;
	int mirrored = 0, ear, band;

	if (distance > 1.0e-4f)
	{
		azimuth = atan2f(fabsf(right), ahead) * (180.0f / 3.14159265f);
		elevation = atan2f(up, sqrtf(right * right + ahead * ahead)) * (180.0f / 3.14159265f);
		mirrored = right < 0.0f;
	}
	hrtf_lookup(azimuth, elevation, &direction);
	if (behind && elevation != 0.0f)
	{
		/* (all of it at 45 degrees mirrored, 40 up or down; none ahead or to
		the side, level or at the poles) */
		float height = fabsf(elevation);
		float share = sinf(2.0f * azimuth * (3.14159265f / 180.0f)) *
			(height < 40.0f ? height / 40.0f : (90.0f - height) / 50.0f);

		for (band = 0; band < HRTF_BANDS; band++)
		{
			direction.left[band] += share * hrtf_behind[elevation > 0.0f].left[band];
			direction.right[band] += share * hrtf_behind[elevation > 0.0f].right[band];
		}
	}
	for (ear = 0; ear < 2; ear++)
	{
		/* (a sound to the left: the right's ears swapped) */
		const float *decibels = ear ^ mirrored ? direction.right : direction.left;
		float gain[HRTF_BANDS];

		for (band = 0; band < HRTF_BANDS; band++)
		{
			parameters->decibels[ear][band] = strength * decibels[band];
			gain[band] = powf(10.0f, parameters->decibels[ear][band] / 20.0f);
		}
		/* (each band a low pass less the one below: each low pass's weight
		its band's gain less the next's) */
		for (band = 0; band < HRTF_BANDS - 1; band++)
			parameters->weights[ear][band] = gain[band] - gain[band + 1];
		parameters->weights[ear][HRTF_BANDS - 1] = gain[HRTF_BANDS - 1];
	}
	/* (the nearer ear at no delay; whole frames, as the Xbox's) */
	parameters->delay[mirrored] = floorf(strength * direction.delay + 0.5f);
	parameters->delay[!mirrored] = 0.0f;
	parameters->fir_on = FALSE;
	memset(parameters->fir, 0, sizeof(parameters->fir));
	if (hrtf_fir_active())
		hrtf_fir_place_into(right, up, ahead, distance, 10.0f, FALSE, parameters);
}

/* S6 (audio.propagation "enhanced", dsound_sdl_set_near_field): a sound
within NEAR_FIELD_FAR meters of the head through the HRTF, each ear's
direction taken from that ear (NEAR_FIELD_HEAD from the middle), and each
ear's bands corrected by how a rigid sphere's response at that distance
differs from its response at NEAR_FIELD_FAR (Duda & Martens, JASA 104(5),
1998): near_field_table, every NEAR_FIELD_STEP meters from NEAR_FIELD_NEAREST
and every 5 degrees from the ear's axis, worked out when first turned on */
#define NEAR_FIELD_HEAD 0.0875f
#define NEAR_FIELD_FAR 1.0f
#define NEAR_FIELD_NEAREST 0.1f
#define NEAR_FIELD_STEP 0.025f
#define NEAR_FIELD_DISTANCES 37
#define NEAR_FIELD_ANGLES 37
#define NEAR_FIELD_LIMIT 18.0f

static BOOL near_field_on, near_field_ready;
static float near_field_table[NEAR_FIELD_DISTANCES][NEAR_FIELD_ANGLES][HRTF_BANDS];

/* the bands' middles (geometric, between hrtf_crossovers; the lowest at 250
Hz, the highest at 16.7 kHz) */
static const float near_field_centres[HRTF_BANDS] =
	{ 250.0f, 707.1f, 1414.2f, 2449.5f, 3674.2f, 5489.7f, 8185.4f, 11832.2f, 16733.2f };

struct near_complex
{
	double re, im;
};

static struct near_complex near_mul(struct near_complex a, struct near_complex b)
{
	struct near_complex out = { a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re };

	return out;
}

static struct near_complex near_div(struct near_complex a, struct near_complex b)
{
	double d = b.re * b.re + b.im * b.im;
	struct near_complex out = { (a.re * b.re + a.im * b.im) / d, (a.im * b.re - a.re * b.im) / d };

	return out;
}

static struct near_complex near_add(struct near_complex a, struct near_complex b, double scale)
{
	struct near_complex out = { a.re + scale * b.re, a.im + scale * b.im };

	return out;
}

static double near_abs(struct near_complex a)
{
	return sqrt(a.re * a.re + a.im * a.im);
}

/* a rigid sphere's (radius NEAR_FIELD_HEAD) response at a point on it, to a
source distance meters from its middle, angle radians from that point, at
frequency, over the free field's at the middle (magnitude): Duda & Martens'
series, its terms' Hankel functions normalised (their appendix) */
static double near_field_sphere(double distance, double angle, double frequency)
{
	double mu = 2.0 * 3.14159265358979 * frequency * NEAR_FIELD_HEAD / 343.0, rho = distance / NEAR_FIELD_HEAD;
	double x = cos(angle), p2 = 1.0, p1 = x, old_ratio = 1.0, new_ratio;
	struct near_complex one = { 1.0, 0.0 }, zr = { 0.0, -1.0 / (mu * rho) }, za = { 0.0, -1.0 / mu };
	struct near_complex qr2 = zr, qr1 = near_mul(zr, near_add(one, zr, -1.0));
	struct near_complex qa2 = za, qa1 = near_mul(za, near_add(one, za, -1.0));
	struct near_complex sum, term;
	int m;

	sum = near_div(zr, near_mul(za, near_add(za, one, -1.0)));
	{
		/* 3 x zr (zr - 1) / (za (2 za^2 - 2 za + 1)) */
		struct near_complex top = near_mul(zr, near_add(zr, one, -1.0)), za2 = near_mul(za, za), bottom;

		top.re *= 3.0 * x;
		top.im *= 3.0 * x;
		bottom = near_add(near_add(one, za2, 2.0), za, -2.0);
		term = near_div(top, near_mul(za, bottom));
	}
	sum = near_add(sum, term, 1.0);
	new_ratio = near_abs(term) / near_abs(sum);
	for (m = 2; m < 1000 && (old_ratio > 1.0e-9 || new_ratio > 1.0e-9); m++)
	{
		struct near_complex qr, qa, denominator;
		double p = ((2.0 * m - 1.0) * x * p1 - (m - 1.0) * p2) / m;

		qr = near_add(qr2, near_mul(zr, qr1), -(2.0 * m - 1.0));
		qa = near_add(qa2, near_mul(za, qa1), -(2.0 * m - 1.0));
		denominator = near_mul(za, qa);
		denominator.re = denominator.re * (m + 1.0) - qa1.re;
		denominator.im = denominator.im * (m + 1.0) - qa1.im;
		term = near_div(qr, denominator);
		term.re *= (2.0 * m + 1.0) * p;
		term.im *= (2.0 * m + 1.0) * p;
		sum = near_add(sum, term, 1.0);
		qr2 = qr1;
		qr1 = qr;
		qa2 = qa1;
		qa1 = qa;
		p2 = p1;
		p1 = p;
		old_ratio = new_ratio;
		new_ratio = near_abs(term) / near_abs(sum);
		/* (both recursions scaled down alike, their terms' ratios kept: at
		low frequencies near the head they grow past a double before the
		series has converged, which made the table's nearest cells NaN) */
		if (fabs(qa1.re) > 1.0e100 || fabs(qa1.im) > 1.0e100)
		{
			qr2.re *= 1.0e-100;
			qr2.im *= 1.0e-100;
			qr1.re *= 1.0e-100;
			qr1.im *= 1.0e-100;
			qa2.re *= 1.0e-100;
			qa2.im *= 1.0e-100;
			qa1.re *= 1.0e-100;
			qa1.im *= 1.0e-100;
		}
	}
	return rho * near_abs(sum) / mu;
}

static void near_field_initialize(void)
{
	int d, a, band;

	if (near_field_ready)
		return;
	for (a = 0; a < NEAR_FIELD_ANGLES; a++)
	{
		double angle = a * 5.0 * (3.14159265358979 / 180.0);

		for (band = 0; band < HRTF_BANDS; band++)
		{
			double far = near_field_sphere(NEAR_FIELD_FAR, angle, near_field_centres[band]);

			for (d = 0; d < NEAR_FIELD_DISTANCES; d++)
			{
				double here = near_field_sphere(NEAR_FIELD_NEAREST + d * NEAR_FIELD_STEP, angle, near_field_centres[band]);
				float decibels = (float)(20.0 * log10(here / far));

				/* (no correction where the series gives none) */
				if (!isfinite(decibels))
					decibels = 0.0f;
				near_field_table[d][a][band] = decibels > NEAR_FIELD_LIMIT ? NEAR_FIELD_LIMIT :
					decibels < -NEAR_FIELD_LIMIT ? -NEAR_FIELD_LIMIT : decibels;
			}
		}
	}
	near_field_ready = TRUE;
}

/* the correction (dB) of each band at meters from the middle, degrees from
the ear's axis (interpolated) */
static void near_field_correction(float meters, float degrees, float *decibels)
{
	float distance = (meters < NEAR_FIELD_NEAREST ? NEAR_FIELD_NEAREST : meters > NEAR_FIELD_FAR ? NEAR_FIELD_FAR : meters);
	float row = (distance - NEAR_FIELD_NEAREST) / NEAR_FIELD_STEP, column = degrees / 5.0f, r, c;
	int d, a, band;

	column = column < 0.0f ? 0.0f : column > NEAR_FIELD_ANGLES - 1 ? (float)(NEAR_FIELD_ANGLES - 1) : column;
	d = (int)row < NEAR_FIELD_DISTANCES - 1 ? (int)row : NEAR_FIELD_DISTANCES - 2;
	a = (int)column < NEAR_FIELD_ANGLES - 1 ? (int)column : NEAR_FIELD_ANGLES - 2;
	r = row - (float)d;
	c = column - (float)a;
	for (band = 0; band < HRTF_BANDS; band++)
	{
		float low = near_field_table[d][a][band] + (near_field_table[d][a + 1][band] - near_field_table[d][a][band]) * c;
		float high = near_field_table[d + 1][a][band] +
			(near_field_table[d + 1][a + 1][band] - near_field_table[d + 1][a][band]) * c;

		decibels[band] = low + (high - low) * r;
	}
}

/* hrtf_place for a sound meters (under NEAR_FIELD_FAR) from the middle of
the head on headphones: each ear's bands from the table in that ear's own
direction, corrected for the distance; its delay as hrtf_place's. Within
two head radii it fades to the middle (as hrtf_place's within HRTF_NEAR) */
static void hrtf_place_near(float right, float up, float ahead, float distance, float meters,
	struct hrtf_parameters *parameters)
{
	float strength = (meters - NEAR_FIELD_HEAD) / NEAR_FIELD_HEAD, ear_offset = NEAR_FIELD_HEAD / listener.distance_factor;
	struct hrtf_direction middle;
	int ear, band, mirrored = right < 0.0f;

	float fade = (NEAR_FIELD_FAR - meters) / (0.2f * NEAR_FIELD_FAR);

	/* (each ear's own way faded in from a meter to 80 cm, so the near path
	meets the far at a meter) */
	strength = strength < 0.0f ? 0.0f : strength > 1.0f ? 1.0f : strength;
	ear_offset *= fade < 0.0f ? 0.0f : fade > 1.0f ? 1.0f : fade;
	hrtf_lookup(distance > 1.0e-4f ? atan2f(fabsf(right), ahead) * (180.0f / 3.14159265f) : 0.0f,
		distance > 1.0e-4f ? atan2f(up, sqrtf(right * right + ahead * ahead)) * (180.0f / 3.14159265f) : 0.0f, &middle);
	for (ear = 0; ear < 2; ear++)
	{
		/* (the left ear (0) to the left of the middle, the right to the right) */
		float side = right - (ear ? ear_offset : -ear_offset), horizontal = sqrtf(side * side + ahead * ahead);
		float axis = ear ? right : -right, cosine = distance > 1.0e-4f ? axis / distance : 0.0f;
		float correction[HRTF_BANDS], gain[HRTF_BANDS];
		struct hrtf_direction direction;
		const float *decibels;

		hrtf_lookup(atan2f(fabsf(side), ahead) * (180.0f / 3.14159265f),
			atan2f(up, horizontal) * (180.0f / 3.14159265f), &direction);
		decibels = ear ^ (side < 0.0f) ? direction.right : direction.left;
		cosine = cosine < -1.0f ? -1.0f : cosine > 1.0f ? 1.0f : cosine;
		near_field_correction(meters, acosf(cosine) * (180.0f / 3.14159265f), correction);
		for (band = 0; band < HRTF_BANDS; band++)
		{
			parameters->decibels[ear][band] = strength * (decibels[band] + correction[band]);
			gain[band] = powf(10.0f, parameters->decibels[ear][band] / 20.0f);
		}
		for (band = 0; band < HRTF_BANDS - 1; band++)
			parameters->weights[ear][band] = gain[band] - gain[band + 1];
		parameters->weights[ear][HRTF_BANDS - 1] = gain[HRTF_BANDS - 1];
	}
	parameters->delay[mirrored ? 1 : 0] = floorf(strength * middle.delay + 0.5f);
	parameters->delay[!mirrored] = 0.0f;
	parameters->fir_on = FALSE;
	memset(parameters->fir, 0, sizeof(parameters->fir));
	if (hrtf_fir_active())
		hrtf_fir_place_into(right, up, ahead, distance, meters, TRUE, parameters);
}

/* ---------- Upgrade #4A: 64-tap minimum-phase FIR HRTF

Active automatically when a SOFA file is loaded (audio.hrtf_file) or when
elevation_cues_on ("inhouse" propagation) is enabled, leaving "xbox" and
"enhanced" bit-exact on the 9-band Xbox HRTF table.
The grid has 11 elevations (-75..+75 every 15 degrees) + 2 poles (-90, +90)
and 25 azimuths (0..180 every 7.5 degrees) = 277 directions (~143 KB).
Taps are minimum-phase (ITD factored into delay, so bilinear interpolation
between directions never comb-filters), truncated to 64 taps with a 12-tap
half-Hann tail fade, and stored in reversed order for forward SIMD loads. */

struct hrtf_fir_direction
{
	float left[HRTF_FIR_TAPS];
	float right[HRTF_FIR_TAPS];
	float delay;
};

static const float hrtf_fir_elevations[HRTF_FIR_ELEVATIONS + 2] =
{
	-90.0f, -75.0f, -60.0f, -45.0f, -30.0f, -15.0f, 0.0f, 15.0f, 30.0f, 45.0f, 60.0f, 75.0f, 90.0f
};

static struct hrtf_fir_direction hrtf_fir_table[HRTF_FIR_ELEVATIONS][HRTF_FIR_AZIMUTHS] RESAMPLER_ALIGNED;
static struct hrtf_fir_direction hrtf_fir_poles[2] RESAMPLER_ALIGNED;
static BOOL hrtf_fir_ready = FALSE;
static BOOL hrtf_fir_from_sofa = FALSE;
static unsigned long hrtf_fir_serial = 0;

static void hrtf_fir_synthesize_kemar(void);

static BOOL hrtf_fir_active(void)
{
	if (!hrtf_fir_from_sofa && !elevation_cues_on)
		return FALSE;
	if (!hrtf_fir_ready)
		hrtf_fir_synthesize_kemar();
	return hrtf_fir_ready;
}

/* 512-point real cepstrum fold -> causal 64-tap minimum-phase FIR with
12-tap half-Hann tail fade, stored reversed (out_rev[63 - t] = h_min[t]) */
static void hrtf_fir_minphase(const double *mag, float *out_rev)
{
	double re[HRTF_FIR_FFT], im[HRTF_FIR_FFT];
	unsigned long k, n;
	int t;

	for (k = 0; k <= HRTF_FIR_FFT / 2; k++)
	{
		double m = mag[k] > 1.0e-5 ? mag[k] : 1.0e-5;

		re[k] = log(m);
		im[k] = 0.0;
		if (k > 0 && k < HRTF_FIR_FFT / 2)
		{
			re[HRTF_FIR_FFT - k] = re[k];
			im[HRTF_FIR_FFT - k] = 0.0;
		}
	}
	hrtf_fit_fft(re, im, HRTF_FIR_FFT);
	for (n = 0; n < HRTF_FIR_FFT; n++)
	{
		re[n] /= (double)HRTF_FIR_FFT;
		im[n] = 0.0;
	}
	for (n = 1; n < HRTF_FIR_FFT / 2; n++)
		re[n] *= 2.0;
	for (n = HRTF_FIR_FFT / 2 + 1; n < HRTF_FIR_FFT; n++)
		re[n] = 0.0;
	hrtf_fit_fft(re, im, HRTF_FIR_FFT);
	for (k = 0; k < HRTF_FIR_FFT; k++)
	{
		double e = exp(re[k]), phase = im[k];

		re[k] = e * cos(phase);
		im[k] = -e * sin(phase);
	}
	hrtf_fit_fft(re, im, HRTF_FIR_FFT);
	for (t = 0; t < HRTF_FIR_TAPS; t++)
	{
		double tap = re[t] / (double)HRTF_FIR_FFT;

		if (t >= HRTF_FIR_TAPS - 12)
		{
			double u = (double)(t - (HRTF_FIR_TAPS - 12) + 1) / 13.0;

			tap *= 0.5 + 0.5 * cos(HRTF_FIT_PI * u);
		}
		out_rev[HRTF_FIR_TAPS - 1 - t] = (float)tap;
	}
}

/* BS.1770 K-weighted pink diffuse-field equalization baked across the 277
grid power spectra so headphones voiced for a diffuse field get flat timbre
and preserved mix headroom */
static void hrtf_fir_bake_diffuse_eq(double *spectra, int total_dirs)
{
	enum { BINS = HRTF_FIR_FFT / 2 + 1 };
	static const double k_b[2][3] = {
		{ 1.53512485958697, -2.69169618940638, 1.19839281085285 },
		{ 1.0, -2.0, 1.0 }
	};
	static const double k_a[2][3] = {
		{ 1.0, -1.69065929318241, 0.73248077421585 },
		{ 1.0, -1.99004745483398, 0.99007225036621 }
	};
	double df_power[BINS], eq_gain[BINS], weight_sum = 0.0;
	double radians = HRTF_FIT_PI / 180.0;
	double cap = (1.0 - cos(7.5 * radians)) / (15.0 * radians) * (HRTF_FIR_AZIMUTHS - 1);
	double loudness = 0.0, loudness_w = 0.0, norm_power;
	int row, col, ear, k, dir;

	(void)total_dirs;
	memset(df_power, 0, sizeof(df_power));
	for (row = 0; row < HRTF_FIR_ELEVATIONS; row++)
	{
		double el_w = cos(hrtf_fir_elevations[row + 1] * radians);

		for (col = 0; col < HRTF_FIR_AZIMUTHS; col++)
		{
			double w = el_w * (col == 0 || col == HRTF_FIR_AZIMUTHS - 1 ? 0.5 : 1.0);
			const double *sp = spectra + (size_t)(row * HRTF_FIR_AZIMUTHS + col) * 2 * BINS;

			for (k = 0; k < BINS; k++)
				df_power[k] += w * 0.5 * (sp[k] + sp[BINS + k]);
			weight_sum += w;
		}
	}
	for (dir = 0; dir < 2; dir++)
	{
		const double *sp = spectra + (size_t)(HRTF_FIR_ELEVATIONS * HRTF_FIR_AZIMUTHS + dir) * 2 * BINS;

		for (k = 0; k < BINS; k++)
			df_power[k] += cap * 0.5 * (sp[k] + sp[BINS + k]);
		weight_sum += cap;
	}
	for (k = 0; k < BINS; k++)
	{
		double hz = (double)k * OUTPUT_RATE / (double)HRTF_FIR_FFT;

		df_power[k] /= weight_sum;
		if (hz >= 40.0 && hz <= 18000.0)
		{
			double w = 2.0 * HRTF_FIT_PI * hz / (double)OUTPUT_RATE;
			double kw = 1.0 / hz;
			int q;

			for (q = 0; q < 2; q++)
			{
				double nr = k_b[q][0] + k_b[q][1] * cos(w) + k_b[q][2] * cos(2.0 * w);
				double ni = -k_b[q][1] * sin(w) - k_b[q][2] * sin(2.0 * w);
				double dr = k_a[q][0] + k_a[q][1] * cos(w) + k_a[q][2] * cos(2.0 * w);
				double di = -k_a[q][1] * sin(w) - k_a[q][2] * sin(2.0 * w);

				kw *= (nr * nr + ni * ni) / (dr * dr + di * di);
			}
			loudness += kw * df_power[k];
			loudness_w += kw;
		}
	}
	norm_power = loudness_w > 0.0 ? loudness / loudness_w : 1.0;
	for (k = 0; k < BINS; k++)
	{
		double ratio = df_power[k] > 1.0e-6 ? norm_power / df_power[k] : 1.0;

		/* clamp diffuse-field EQ correction to +/-12 dB */
		if (ratio > 16.0)
			ratio = 16.0;
		else if (ratio < 0.0625)
			ratio = 0.0625;
		eq_gain[k] = ratio;
	}
	for (dir = 0; dir < HRTF_FIR_ELEVATIONS * HRTF_FIR_AZIMUTHS + 2; dir++)
		for (ear = 0; ear < 2; ear++)
		{
			double *sp = spectra + ((size_t)dir * 2 + (size_t)ear) * BINS;

			for (k = 0; k < BINS; k++)
				sp[k] *= eq_gain[k];
		}
}

/* physically-modeled KEMAR 64-tap minimum-phase FIR HRTF table (~4 ms at init):
Woodworth-Schlosberg ITD + Duda-Martens rigid-sphere diffraction (near_field_sphere)
+ Shaw/Brown-Duda concha resonance, sweeping N1 elevation notch, N2 front-back
pinna notch & rear shadow, and Algazi torso shoulder reflection + diffuse-field EQ */
static void hrtf_fir_synthesize_kemar(void)
{
	enum { BINS = HRTF_FIR_FFT / 2 + 1, SPHERE_ANGLES = 37, SPHERE_FREQS = 65 };
	static double sphere_lut[SPHERE_ANGLES][SPHERE_FREQS];
	double *spectra;
	double mag[BINS];
	int total_dirs = HRTF_FIR_ELEVATIONS * HRTF_FIR_AZIMUTHS + 2;
	int a, f, row, col, ear, k, dir;
	double radians = HRTF_FIT_PI / 180.0;

	spectra = (double *)calloc((size_t)total_dirs * 2 * BINS, sizeof(double));
	if (!spectra)
		return;
	/* precompute Duda-Martens rigid-sphere diffraction at 37 angles x 65 freqs */
	for (a = 0; a < SPHERE_ANGLES; a++)
	{
		double angle = (double)a * 5.0 * radians;

		sphere_lut[a][0] = 1.0;
		for (f = 1; f < SPHERE_FREQS; f++)
		{
			double hz = (double)(f * 4) * OUTPUT_RATE / (double)HRTF_FIR_FFT;
			double val = near_field_sphere(2.0, angle, hz);

			sphere_lut[a][f] = isfinite(val) && val > 1.0e-4 ? val : 1.0;
		}
	}
	for (dir = 0; dir < total_dirs; dir++)
	{
		double el_deg, az_deg, el_rad, az_rad, dx, dy, dz, theta, itd_frames;
		struct hrtf_fir_direction *entry;

		if (dir < HRTF_FIR_ELEVATIONS * HRTF_FIR_AZIMUTHS)
		{
			row = dir / HRTF_FIR_AZIMUTHS;
			col = dir % HRTF_FIR_AZIMUTHS;
			el_deg = hrtf_fir_elevations[row + 1];
			az_deg = (double)col * 7.5;
			entry = &hrtf_fir_table[row][col];
		}
		else
		{
			int pole = dir - HRTF_FIR_ELEVATIONS * HRTF_FIR_AZIMUTHS;

			el_deg = pole ? 90.0 : -90.0;
			az_deg = 0.0;
			entry = &hrtf_fir_poles[pole];
		}
		el_rad = el_deg * radians;
		az_rad = az_deg * radians;
		dx = sin(az_rad) * cos(el_rad);
		dy = sin(el_rad);
		dz = cos(az_rad) * cos(el_rad);
		/* Woodworth-Schlosberg ITD: (a / c) * (theta + sin(theta)) */
		theta = asin(dx < -1.0 ? -1.0 : dx > 1.0 ? 1.0 : dx);
		itd_frames = ((double)NEAR_FIELD_HEAD / 343.0) * (theta + dx) * (double)OUTPUT_RATE;
		if (itd_frames < 0.0)
			itd_frames = 0.0;
		if (itd_frames > (double)(HRTF_FRAMES - 3))
			itd_frames = (double)(HRTF_FRAMES - 3);
		entry->delay = (float)itd_frames;

		for (ear = 0; ear < 2; ear++)
		{
			double ipsi = ear ? dx : -dx;
			double ear_angle_deg = acos(ipsi < -1.0 ? -1.0 : ipsi > 1.0 ? 1.0 : ipsi) / radians;
			double a_pos = ear_angle_deg / 5.0;
			int a0 = (int)a_pos < SPHERE_ANGLES - 1 ? (int)a_pos : SPHERE_ANGLES - 2;
			double af = a_pos - (double)a0;
			double ipsi_w = 0.5 * (1.0 + ipsi);
			double rear = 0.5 * (1.0 - dz);
			double front = dz > 0.0 ? dz : 0.0;
			double pole_fade = cos(el_rad);
			/* N1 primary elevation notch: ~4.6 kHz at -45 deg -> 6.8 kHz level -> ~10.0 kHz at +45 deg */
			double f_n1 = 6800.0 * pow(2.0, el_deg / 80.0);
			double d_n1 = 12.0 * pole_fade * (0.45 + 0.55 * ipsi_w) * (0.65 + 0.35 * front);
			/* N2 front-back pinna notch + rear pinna flap shadow */
			double f_n2 = 9500.0 + 1800.0 * dy;
			double d_n2 = 9.0 * rear * (0.5 + 0.5 * ipsi_w) * pole_fade;
			/* Algazi torso/shoulder reflection delay & strength */
			double tau_torso = 0.00055 + 0.00045 * (dy > -0.35 ? dy + 0.35 : 0.0);
			double r_torso_base = el_deg > -25.0 ? 0.22 * pole_fade * (0.5 + 0.5 * ipsi_w) : 0.0;
			double *sp = spectra + ((size_t)dir * 2 + (size_t)ear) * BINS;

			for (k = 0; k < BINS; k++)
			{
				double hz = (double)k * OUTPUT_RATE / (double)HRTF_FIR_FFT;
				double f_pos = (double)k * 0.25;
				int f0 = (int)f_pos < SPHERE_FREQS - 1 ? (int)f_pos : SPHERE_FREQS - 2;
				double ff = f_pos - (double)f0;
				double s0 = sphere_lut[a0][f0] + (sphere_lut[a0 + 1][f0] - sphere_lut[a0][f0]) * af;
				double s1 = sphere_lut[a0][f0 + 1] + (sphere_lut[a0 + 1][f0 + 1] - sphere_lut[a0][f0 + 1]) * af;
				double sphere_mag = s0 + (s1 - s0) * ff;
				double db = 0.0, gain;

				if (hz > 50.0)
				{
					/* Concha resonance P1 (~3.8 kHz) & cymba P2 (~12.5 kHz) */
					double o_p1 = log2(hz / 3800.0) / 0.55;
					double o_p2 = log2(hz / 12500.0) / 0.35;
					double o_n1 = log2(hz / f_n1) / 0.20;
					double o_n2 = log2(hz / f_n2) / 0.26;
					double o_fr = log2(hz / 4200.0) / 0.45;
					double rear_shelf = hz > 3000.0 ?
						-6.0 * rear * (0.5 + 0.5 * ipsi_w) * (1.0 - exp(-(hz - 3000.0) / 4500.0)) : 0.0;

					db += (3.5 + 2.0 * front * ipsi_w) * exp(-o_p1 * o_p1);
					db += 2.5 * ipsi_w * exp(-o_p2 * o_p2);
					db += 2.0 * front * ipsi_w * exp(-o_fr * o_fr);
					db -= d_n1 * exp(-o_n1 * o_n1);
					db -= d_n2 * exp(-o_n2 * o_n2);
					db += rear_shelf;
				}
				gain = sphere_mag * pow(10.0, db / 20.0);
				if (r_torso_base > 0.0 && hz > 100.0)
				{
					double lp = 1.0 / (1.0 + (hz / 2500.0) * (hz / 2500.0));
					double rt = r_torso_base * lp;
					double ph = 2.0 * HRTF_FIT_PI * hz * tau_torso;
					double tr = 1.0 + rt * cos(ph), ti = -rt * sin(ph);

					gain *= sqrt(tr * tr + ti * ti);
				}
				sp[k] = gain * gain;
			}
		}
	}
	hrtf_fir_bake_diffuse_eq(spectra, total_dirs);
	for (dir = 0; dir < total_dirs; dir++)
	{
		struct hrtf_fir_direction *entry = dir < HRTF_FIR_ELEVATIONS * HRTF_FIR_AZIMUTHS ?
			&hrtf_fir_table[dir / HRTF_FIR_AZIMUTHS][dir % HRTF_FIR_AZIMUTHS] :
			&hrtf_fir_poles[dir - HRTF_FIR_ELEVATIONS * HRTF_FIR_AZIMUTHS];

		for (ear = 0; ear < 2; ear++)
		{
			const double *sp = spectra + ((size_t)dir * 2 + (size_t)ear) * BINS;

			for (k = 0; k < BINS; k++)
				mag[k] = sqrt(sp[k]);
			hrtf_fir_minphase(mag, ear ? entry->right : entry->left);
		}
	}
	free(spectra);
	hrtf_fir_ready = TRUE;
	hrtf_fir_serial++;
}

/* Upgrade #4A: fit true 64-tap minimum-phase FIR HRTF table directly from a
loaded SOFA file (resamples spectrum to 48 kHz, extracts ITD via hrtf_fit_onset
+ sofa->delays, IDW-blends onto the 11 x 25 + 2 grid, bakes diffuse-field EQ,
and folds via 512-pt real cepstrum + 12-tap half-Hann fade) */
static BOOL hrtf_fir_fit_sofa_raw(unsigned long measurements, unsigned long samples, double rate,
	const float *responses, const double *directions, const double *delays)
{
	enum { BINS = HRTF_FIR_FFT / 2 + 1 };
	int total_dirs = HRTF_FIR_ELEVATIONS * HRTF_FIR_AZIMUTHS + 2;
	double (*vectors)[3] = NULL, *meas_power = NULL, *meas_delay = NULL, *grid_power = NULL;
	double *re = NULL, *im = NULL;
	unsigned long fft_size = HRTF_FIR_FFT, m, k;
	double same = cos(HRTF_FIT_SAME_DEGREES * HRTF_FIT_PI / 180.0);
	double radians = HRTF_FIT_PI / 180.0;
	int dir, ear;

	if (!measurements || samples < 8 || !(rate > 0.0))
		return FALSE;
	while (fft_size < samples)
		fft_size <<= 1;
	vectors = (double (*)[3])malloc(measurements * sizeof(*vectors));
	meas_power = (double *)malloc(measurements * 2 * BINS * sizeof(double));
	meas_delay = (double *)malloc(measurements * sizeof(double));
	grid_power = (double *)calloc((size_t)total_dirs * 2 * BINS, sizeof(double));
	re = (double *)malloc(fft_size * sizeof(double));
	im = (double *)malloc(fft_size * sizeof(double));
	if (!vectors || !meas_power || !meas_delay || !grid_power || !re || !im)
	{
		free(vectors);
		free(meas_power);
		free(meas_delay);
		free(grid_power);
		free(re);
		free(im);
		return FALSE;
	}
	for (m = 0; m < measurements; m++)
	{
		double az = directions[m * 2] * radians, el = directions[m * 2 + 1] * radians;
		double onset[2];

		/* SOFA azimuth is counterclockwise (left positive) */
		vectors[m][0] = -sin(az) * cos(el);
		vectors[m][1] = sin(el);
		vectors[m][2] = cos(az) * cos(el);
		for (ear = 0; ear < 2; ear++)
		{
			const float *resp = responses + (m * 2 + (unsigned long)ear) * samples;
			double *dst = meas_power + (m * 2 + (unsigned long)ear) * BINS;

			for (k = 0; k < fft_size; k++)
			{
				re[k] = k < samples ? (double)resp[k] : 0.0;
				im[k] = 0.0;
			}
			hrtf_fit_fft(re, im, fft_size);
			/* sample/resample power spectrum onto 48 kHz FFT bins */
			for (k = 0; k < BINS; k++)
			{
				double hz = (double)k * (double)OUTPUT_RATE / (double)HRTF_FIR_FFT;
				double bin = hz * (double)fft_size / rate;

				if (bin >= (double)(fft_size / 2))
				{
					unsigned long top = fft_size / 2;
					double p = re[top] * re[top] + im[top] * im[top];

					dst[k] = p;
				}
				else
				{
					unsigned long b0 = (unsigned long)bin, b1 = b0 + 1;
					double frac = bin - (double)b0;
					double p0 = re[b0] * re[b0] + im[b0] * im[b0];
					double p1 = re[b1] * re[b1] + im[b1] * im[b1];

					dst[k] = p0 + (p1 - p0) * frac;
				}
			}
			onset[ear] = delays[m * 2 + (unsigned long)ear] + hrtf_fit_onset(resp, samples);
		}
		meas_delay[m] = (onset[0] - onset[1]) * (double)OUTPUT_RATE / rate;
	}
	/* IDW-blend measured power spectra & ITDs onto the 11 x 25 + 2 grid */
	for (dir = 0; dir < total_dirs; dir++)
	{
		double el_deg, az_deg, target[3], delay_sum = 0.0, weight_sum = 0.0;
		double nearest_dot[HRTF_FIT_NEAREST];
		unsigned long nearest[HRTF_FIT_NEAREST], c, candidates = measurements * 2;
		int found = 0, i;
		BOOL symmetric;
		struct hrtf_fir_direction *entry;
		double *dst_left = grid_power + ((size_t)dir * 2) * BINS;
		double *dst_right = grid_power + ((size_t)dir * 2 + 1) * BINS;

		if (dir < HRTF_FIR_ELEVATIONS * HRTF_FIR_AZIMUTHS)
		{
			int row = dir / HRTF_FIR_AZIMUTHS, col = dir % HRTF_FIR_AZIMUTHS;

			el_deg = hrtf_fir_elevations[row + 1];
			az_deg = (double)col * 7.5;
			symmetric = col == 0 || col == HRTF_FIR_AZIMUTHS - 1;
			entry = &hrtf_fir_table[row][col];
		}
		else
		{
			int pole = dir - HRTF_FIR_ELEVATIONS * HRTF_FIR_AZIMUTHS;

			el_deg = pole ? 90.0 : -90.0;
			az_deg = 0.0;
			symmetric = TRUE;
			entry = &hrtf_fir_poles[pole];
		}
		target[0] = sin(az_deg * radians) * cos(el_deg * radians);
		target[1] = sin(el_deg * radians);
		target[2] = cos(az_deg * radians) * cos(el_deg * radians);

		for (c = 0; c < candidates; c++)
		{
			const double *v = vectors[c / 2];
			double dot = target[0] * (c & 1 ? -v[0] : v[0]) + target[1] * v[1] + target[2] * v[2];

			if (found == HRTF_FIT_NEAREST && dot <= nearest_dot[HRTF_FIT_NEAREST - 1])
				continue;
			i = found < HRTF_FIT_NEAREST ? found++ : HRTF_FIT_NEAREST - 1;
			for (; i > 0 && nearest_dot[i - 1] < dot; i--)
			{
				nearest_dot[i] = nearest_dot[i - 1];
				nearest[i] = nearest[i - 1];
			}
			nearest_dot[i] = dot;
			nearest[i] = c;
		}
		for (c = 0; c < candidates; c++)
		{
			const double *v = vectors[c / 2];
			double dot = target[0] * (c & 1 ? -v[0] : v[0]) + target[1] * v[1] + target[2] * v[2];
			double weight = 0.0;
			int mirrored = (int)(c & 1);

			if (nearest_dot[0] >= same)
				weight = dot >= same ? 1.0 : 0.0;
			else
				for (i = 0; i < found; i++)
					if (nearest[i] == c)
						weight = 1.0 / acos(dot > -1.0 ? (dot < 1.0 ? dot : 1.0) : -1.0);
			if (weight <= 0.0)
				continue;
			{
				const double *src_l = meas_power + ((c / 2) * 2 + (unsigned long)(0 ^ mirrored)) * BINS;
				const double *src_r = meas_power + ((c / 2) * 2 + (unsigned long)(1 ^ mirrored)) * BINS;

				for (k = 0; k < BINS; k++)
				{
					dst_left[k] += weight * src_l[k];
					dst_right[k] += weight * src_r[k];
				}
			}
			delay_sum += weight * (mirrored ? -meas_delay[c / 2] : meas_delay[c / 2]);
			weight_sum += weight;
		}
		if (weight_sum > 0.0)
		{
			for (k = 0; k < BINS; k++)
			{
				dst_left[k] /= weight_sum;
				dst_right[k] /= weight_sum;
			}
			delay_sum /= weight_sum;
		}
		if (symmetric)
		{
			for (k = 0; k < BINS; k++)
				dst_left[k] = dst_right[k] = 0.5 * (dst_left[k] + dst_right[k]);
			delay_sum = 0.0;
		}
		entry->delay = (float)(delay_sum < 0.0 ? 0.0 : delay_sum > HRTF_FRAMES - 3 ? HRTF_FRAMES - 3 : delay_sum);
	}
	hrtf_fir_bake_diffuse_eq(grid_power, total_dirs);
	for (dir = 0; dir < total_dirs; dir++)
	{
		struct hrtf_fir_direction *entry = dir < HRTF_FIR_ELEVATIONS * HRTF_FIR_AZIMUTHS ?
			&hrtf_fir_table[dir / HRTF_FIR_AZIMUTHS][dir % HRTF_FIR_AZIMUTHS] :
			&hrtf_fir_poles[dir - HRTF_FIR_ELEVATIONS * HRTF_FIR_AZIMUTHS];
		double mag[BINS];

		for (ear = 0; ear < 2; ear++)
		{
			const double *sp = grid_power + ((size_t)dir * 2 + (size_t)ear) * BINS;

			for (k = 0; k < BINS; k++)
				mag[k] = sqrt(sp[k]);
			hrtf_fir_minphase(mag, ear ? entry->right : entry->left);
		}
	}
	free(vectors);
	free(meas_power);
	free(meas_delay);
	free(grid_power);
	free(re);
	free(im);
	hrtf_fir_from_sofa = TRUE;
	hrtf_fir_ready = TRUE;
	hrtf_fir_serial++;
	return TRUE;
}

static void hrtf_fir_blend(const struct hrtf_fir_direction *a, const struct hrtf_fir_direction *b, float t,
	struct hrtf_fir_direction *out)
{
	dsp_blend2(a->left, b->left, a->right, b->right, out->left, out->right, t, HRTF_FIR_TAPS);
	out->delay = a->delay + (b->delay - a->delay) * t;
}

/* bilinear lookup on the 11 x 25 + 2 minimum-phase FIR grid (azimuth 0..180
to the right, elevation -90..+90) */
static void hrtf_fir_lookup(float azimuth, float elevation, struct hrtf_fir_direction *out)
{
	const float *rows = hrtf_fir_elevations;
	float column = azimuth / 7.5f, round;
	struct hrtf_fir_direction at[2];
	int first, row, side;

	column = column < 0.0f ? 0.0f : column > HRTF_FIR_AZIMUTHS - 1 ? (float)(HRTF_FIR_AZIMUTHS - 1) : column;
	first = (int)column < HRTF_FIR_AZIMUTHS - 1 ? (int)column : HRTF_FIR_AZIMUTHS - 2;
	round = column - (float)first;
	elevation = elevation < -90.0f ? -90.0f : elevation > 90.0f ? 90.0f : elevation;
	for (row = 0; row < HRTF_FIR_ELEVATIONS && elevation > rows[row + 1]; row++)
		;
	for (side = 0; side < 2; side++)
	{
		int at_row = row + side;

		if (at_row == 0)
			at[side] = hrtf_fir_poles[0];
		else if (at_row == HRTF_FIR_ELEVATIONS + 1)
			at[side] = hrtf_fir_poles[1];
		else
			hrtf_fir_blend(&hrtf_fir_table[at_row - 1][first], &hrtf_fir_table[at_row - 1][first + 1], round, &at[side]);
	}
	hrtf_fir_blend(&at[0], &at[1], (elevation - rows[row]) / (rows[row + 1] - rows[row]), out);
}

/* populate parameters->fir + parameters->delay for 64-tap FIR HRTF */
static void hrtf_fir_place_into(float right, float up, float ahead, float distance, float meters, BOOL near_field,
	struct hrtf_parameters *parameters)
{
	float strength, az_deg = 0.0f, el_deg = 0.0f;
	struct hrtf_fir_direction middle;
	int mirrored = 0, ear, tap;

	if (near_field)
	{
		strength = (meters - NEAR_FIELD_HEAD) / NEAR_FIELD_HEAD;
		strength = strength < 0.0f ? 0.0f : strength > 1.0f ? 1.0f : strength;
	}
	else
		strength = distance < HRTF_NEAR ? distance / HRTF_NEAR : 1.0f;
	if (distance > 1.0e-4f)
	{
		az_deg = atan2f(fabsf(right), ahead) * (180.0f / 3.14159265f);
		el_deg = atan2f(up, sqrtf(right * right + ahead * ahead)) * (180.0f / 3.14159265f);
		mirrored = right < 0.0f;
	}
	hrtf_fir_lookup(az_deg, el_deg, &middle);
	if (near_field)
	{
		float ear_offset = NEAR_FIELD_HEAD / listener.distance_factor;
		float fade = (NEAR_FIELD_FAR - meters) / (0.2f * NEAR_FIELD_FAR);

		ear_offset *= fade < 0.0f ? 0.0f : fade > 1.0f ? 1.0f : fade;
		for (ear = 0; ear < 2; ear++)
		{
			float side = right - (ear ? ear_offset : -ear_offset), horizontal = sqrtf(side * side + ahead * ahead);
			float axis = ear ? right : -right, cosine = distance > 1.0e-4f ? axis / distance : 0.0f;
			float correction[HRTF_BANDS], proximity_gain;
			struct hrtf_fir_direction dir;
			const float *taps;

			hrtf_fir_lookup(atan2f(fabsf(side), ahead) * (180.0f / 3.14159265f),
				atan2f(up, horizontal) * (180.0f / 3.14159265f), &dir);
			taps = ear ^ (side < 0.0f) ? dir.right : dir.left;
			cosine = cosine < -1.0f ? -1.0f : cosine > 1.0f ? 1.0f : cosine;
			near_field_correction(meters, acosf(cosine) * (180.0f / 3.14159265f), correction);
			/* broadband near-field proximity ILD gain (mean of bands 0..5) */
			proximity_gain = powf(10.0f, (correction[0] + correction[1] + correction[2] + correction[3] +
				correction[4] + correction[5]) / (6.0f * 20.0f));
			for (tap = 0; tap < HRTF_FIR_TAPS; tap++)
				parameters->fir[ear][tap] = strength * proximity_gain * taps[tap];
			parameters->fir[ear][HRTF_FIR_TAPS - 1] += 1.0f - strength;
		}
	}
	else
	{
		for (ear = 0; ear < 2; ear++)
		{
			const float *taps = ear ^ mirrored ? middle.right : middle.left;

			for (tap = 0; tap < HRTF_FIR_TAPS; tap++)
				parameters->fir[ear][tap] = strength * taps[tap];
			parameters->fir[ear][HRTF_FIR_TAPS - 1] += 1.0f - strength;
		}
	}
	/* fractional ITD delay (Catmull-Rom interpolation in hrtf_fir_run) */
	parameters->delay[mirrored ? 1 : 0] = strength * middle.delay;
	parameters->delay[!mirrored] = 0.0f;
	parameters->fir_on = TRUE;
}

/* whether count floats are each +0, bit for bit (hrtf_run) */
static BOOL hrtf_at_rest(const float *values, unsigned long count)
{
	unsigned long at;
	uint32_t bits = 0;

	for (at = 0; at < count; at++)
	{
		uint32_t value;

		memcpy(&value, &values[at], sizeof(value));
		bits |= value;
	}
	return bits == 0;
}

/* the frame delay frames before newest (at least 1: one frame each side of
it is read; at most HRTF_FRAMES - 2), interpolated (Catmull-Rom) */
static float hrtf_read(const float *newest, float delay)
{
	unsigned long whole = (unsigned long)delay;
	const float *at = newest - whole;
	float t = delay - (float)whole;
	float newer = at[1];
	float x0 = at[0];
	float x1 = at[-1];
	float older = at[-2];

	return x0 + 0.5f * t * (x1 - newer + t * (2.0f * newer - 5.0f * x0 + 4.0f * x1 - older +
		t * (3.0f * (x0 - x1) + older - newer)));
}

/* parameters moved on by step (a frame's share of a ramp) */
static void hrtf_step(struct hrtf_parameters *parameters, const struct hrtf_parameters *step)
{
	int ear, band;

	for (ear = 0; ear < 2; ear++)
	{
		parameters->delay[ear] += step->delay[ear];
		for (band = 0; band < HRTF_BANDS; band++)
			parameters->weights[ear][band] += step->weights[ear][band];
	}
	parameters->gain += step->gain;
	parameters->pair[0] += step->pair[0];
	parameters->pair[1] += step->pair[1];
}

/* the crossfade between the pan and the HRTF a frame on: mix moved by
ramp_mix (a frame's share of HRTF_FADE_FRAMES), no further than end */
static float hrtf_mix_step(float mix, float ramp_mix, float end)
{
	mix += ramp_mix;
	return (ramp_mix > 0.0f && mix > end) || (ramp_mix < 0.0f && mix < end) ? end : mix;
}

#if DSP_HAVE_SIMD && HRTF_BANDS == 9

/* hrtf_run's frames with 4-wide SIMD (1: SSE2 on x86-64, NEON on ARM64), or
its scalar loop (0: the harness's "hrtf-simd" case compares them). Each lane
does the scalar's operations in the scalar's order: with IEEE-754 float
arithmetic and no contraction (-ffp-contract=off) the same bits */
static int hrtf_simd = 1;

#ifndef _mm_set1_ps
#define _mm_set1_ps(value) dsp_splat4(value)
#define DSP_LOCAL_MM_SET1_PS 1
#endif

/* hrtf_run_sse's frames from from on, its parameters held (now, mix: no
ramp left, each already the fixed point of its frame's add of nothing, so
the same values every frame): first every frame's low passes and weighted
sums into the lines, then the delays, the gains and the output four frames
to a vector, an ear at a time, each lane the operations of the frame-at-a-
time loop in its order (the same bits), and none of the weights' adds */
static void hrtf_run_held_sse(const struct hrtf_parameters *now, float mix, float line[2][HRTF_LINE],
	const dsp_v4f c0[2], const dsp_v4f c1[2], const dsp_v4f c2[2], const dsp_v4f c3[2], dsp_v4f s0[2], dsp_v4f s1[2],
	const dsp_v4f w[HRTF_BANDS], const float *direct, float *output, unsigned long from, unsigned long frames)
{
	unsigned long frame, whole[2];
	dsp_v4f t[2], gain = dsp_splat4(now->gain), mixed = dsp_splat4(mix);
	dsp_v4f pair0 = dsp_splat4(now->pair[0]), pair1 = _mm_set1_ps(now->pair[1]);
	dsp_v4f c_half = dsp_splat4(0.5f), c_two = dsp_splat4(2.0f), c_three = dsp_splat4(3.0f);
	dsp_v4f c_four = dsp_splat4(4.0f), c_five = dsp_splat4(5.0f);
	int half, ear;

	for (frame = from; frame < frames; frame++)
	{
		dsp_v4f vx = dsp_splat4(direct[frame]), low[2], heard;

		for (half = 0; half < 2; half++)
		{
			dsp_v4f y = (c0[half] * vx) + s0[half];

			s0[half] = dsp_flush4(((c1[half] * vx) - (c2[half] * y)) + s1[half]);
			s1[half] = dsp_flush4((c0[half] * vx) - (c3[half] * y));
			low[half] = y;
		}
		heard = w[HRTF_BANDS - 1] * vx;
		heard = heard + (w[0] * __builtin_shufflevector(low[0], low[0], 0, 0, 0, 0));
		heard = heard + (w[1] * __builtin_shufflevector(low[0], low[0], 1, 1, 1, 1));
		heard = heard + (w[2] * __builtin_shufflevector(low[0], low[0], 2, 2, 2, 2));
		heard = heard + (w[3] * __builtin_shufflevector(low[0], low[0], 3, 3, 3, 3));
		heard = heard + (w[4] * __builtin_shufflevector(low[1], low[1], 0, 0, 0, 0));
		heard = heard + (w[5] * __builtin_shufflevector(low[1], low[1], 1, 1, 1, 1));
		heard = heard + (w[6] * __builtin_shufflevector(low[1], low[1], 2, 2, 2, 2));
		heard = heard + (w[7] * __builtin_shufflevector(low[1], low[1], 3, 3, 3, 3));
		line[0][HRTF_FRAMES + frame] = heard[0];
		line[1][HRTF_FRAMES + frame] = heard[1];
	}
	for (ear = 0; ear < 2; ear++)
	{
		float delay = 1.0f + now->delay[ear];

		whole[ear] = (unsigned long)delay;
		t[ear] = dsp_splat4(delay - (float)whole[ear]);
	}
	for (frame = from; frame < frames; frame += 4)
	{
		/* (the last few frames: their lanes read the line's next frames,
		written or not, and are not added) */
		unsigned long count = frames - frame < 4 ? frames - frame : 4, lane;
		dsp_v4f sound[2], pairs[2];

		for (ear = 0; ear < 2; ear++)
		{
			const float *at = line[ear] + HRTF_FRAMES + frame - whole[ear];
			dsp_v4f newer = dsp_loadu4(at + 1), x0 = dsp_loadu4(at), x1 = dsp_loadu4(at - 1), older = dsp_loadu4(at - 2);
			dsp_v4f inner = ((c_three * (x0 - x1)) + older) - newer;
			dsp_v4f middle = ((((c_two * newer) - (c_five * x0)) + (c_four * x1)) - older) + (t[ear] * inner);

			sound[ear] = x0 + ((c_half * t[ear]) * ((x1 - newer) + (t[ear] * middle)));
			sound[ear] = (sound[ear] * gain) * mixed;
		}
		/* (each frame's two ears side by side: frames 0 and 1, then 2 and 3) */
		pairs[0] = __builtin_shufflevector(sound[0], sound[1], 0, 4, 1, 5);
		pairs[1] = __builtin_shufflevector(sound[0], sound[1], 2, 6, 3, 7);
		if (output_channels == 6)
		{
			for (lane = 0; lane < count; lane++)
			{
				float *front = output + (frame + lane) * 6, *back = front + 4;
				dsp_v4f ears = lane & 1 ? __builtin_shufflevector(pairs[lane >> 1], pairs[lane >> 1], 2, 3, 2, 3) :
					pairs[lane >> 1];
				dsp_v4f f = ears * pair0, b = ears * pair1;

				front[0] += f[0];
				front[1] += f[1];
				back[0] += b[0];
				back[1] += b[1];
			}
		}
		else if (count == 4)
		{
			float *pair = output + frame * 2;

			dsp_storeu4(pair, dsp_loadu4(pair) + pairs[0]);
			dsp_storeu4(pair + 4, dsp_loadu4(pair + 4) + pairs[1]);
		}
		else
		{
			for (lane = 0; lane < count; lane++)
			{
				float *pair = output + (frame + lane) * 2;
				dsp_v4f ears = lane & 1 ? __builtin_shufflevector(pairs[lane >> 1], pairs[lane >> 1], 2, 3, 2, 3) :
					pairs[lane >> 1];

				pair[0] += ears[0];
				pair[1] += ears[1];
			}
		}
	}
}

#ifdef DSP_LOCAL_MM_SET1_PS
#undef _mm_set1_ps
#undef DSP_LOCAL_MM_SET1_PS
#endif

/* hrtf_run's loop over its frames: the low passes four bands to a vector,
the two ears' weighted sums two lanes of one; the delays, the gains and
the output as the scalar loop has them */
static void hrtf_run_sse(struct hrtf_parameters *now_at, struct hrtf_parameters *ramp_at, float line[2][HRTF_LINE],
	float state[HRTF_BANDS - 1][2], const float *direct, float *output, unsigned long frames, unsigned long ramp_frames,
	const struct hrtf_parameters *target, float mix, float ramp_mix, float mix_end)
{
	struct hrtf_parameters now = *now_at, ramp = *ramp_at;
	dsp_v4f c0[2], c1[2], c2[2], c3[2], s0[2], s1[2], w[HRTF_BANDS], r[HRTF_BANDS];
	dsp_v4f c_half = dsp_splat4(0.5f), c_two = dsp_splat4(2.0f), c_three = dsp_splat4(3.0f);
	dsp_v4f c_four = dsp_splat4(4.0f), c_five = dsp_splat4(5.0f), v_zero = dsp_splat4(0.0f);
	unsigned long frame;
	int half, band;

	for (half = 0; half < 2; half++)
	{
		const float (*c)[4] = (const float (*)[4])&hrtf.lowpass[half * 4];

		c0[half] = dsp_set4(c[0][0], c[1][0], c[2][0], c[3][0]);
		c1[half] = dsp_set4(c[0][1], c[1][1], c[2][1], c[3][1]);
		c2[half] = dsp_set4(c[0][2], c[1][2], c[2][2], c[3][2]);
		c3[half] = dsp_set4(c[0][3], c[1][3], c[2][3], c[3][3]);
		s0[half] = dsp_set4(state[half * 4][0], state[half * 4 + 1][0], state[half * 4 + 2][0], state[half * 4 + 3][0]);
		s1[half] = dsp_set4(state[half * 4][1], state[half * 4 + 1][1], state[half * 4 + 2][1], state[half * 4 + 3][1]);
	}
	for (band = 0; band < HRTF_BANDS; band++)
	{
		w[band] = dsp_set4(now.weights[0][band], now.weights[1][band], 0.0f, 0.0f);
		r[band] = dsp_set4(ramp.weights[0][band], ramp.weights[1][band], 0.0f, 0.0f);
	}
	for (frame = 0; frame < frames; frame++)
	{
		float x = direct[frame];
		dsp_v4f vx = dsp_splat4(x), low[2], heard;

		for (half = 0; half < 2; half++)
		{
			dsp_v4f y = (c0[half] * vx) + s0[half];

			s0[half] = dsp_flush4(((c1[half] * vx) - (c2[half] * y)) + s1[half]);
			s1[half] = dsp_flush4((c0[half] * vx) - (c3[half] * y));
			low[half] = y;
		}
		heard = w[HRTF_BANDS - 1] * vx;
		heard = heard + (w[0] * __builtin_shufflevector(low[0], low[0], 0, 0, 0, 0));
		heard = heard + (w[1] * __builtin_shufflevector(low[0], low[0], 1, 1, 1, 1));
		heard = heard + (w[2] * __builtin_shufflevector(low[0], low[0], 2, 2, 2, 2));
		heard = heard + (w[3] * __builtin_shufflevector(low[0], low[0], 3, 3, 3, 3));
		heard = heard + (w[4] * __builtin_shufflevector(low[1], low[1], 0, 0, 0, 0));
		heard = heard + (w[5] * __builtin_shufflevector(low[1], low[1], 1, 1, 1, 1));
		heard = heard + (w[6] * __builtin_shufflevector(low[1], low[1], 2, 2, 2, 2));
		heard = heard + (w[7] * __builtin_shufflevector(low[1], low[1], 3, 3, 3, 3));
		line[0][HRTF_FRAMES + frame] = heard[0];
		line[1][HRTF_FRAMES + frame] = heard[1];
		{
			/* (hrtf_read's, an ear to a lane) */
			float delay0 = 1.0f + now.delay[0], delay1 = 1.0f + now.delay[1];
			unsigned long whole0 = (unsigned long)delay0, whole1 = (unsigned long)delay1;
			const float *at0 = line[0] + HRTF_FRAMES + frame - whole0, *at1 = line[1] + HRTF_FRAMES + frame - whole1;
			dsp_v4f t = dsp_set4(delay0 - (float)whole0, delay1 - (float)whole1, 0.0f, 0.0f);
			dsp_v4f newer = dsp_set4(at0[1], at1[1], 0.0f, 0.0f), x0 = dsp_set4(at0[0], at1[0], 0.0f, 0.0f);
			dsp_v4f x1 = dsp_set4(at0[-1], at1[-1], 0.0f, 0.0f), older = dsp_set4(at0[-2], at1[-2], 0.0f, 0.0f);
			dsp_v4f inner = ((c_three * (x0 - x1)) + older) - newer;
			dsp_v4f middle = ((((c_two * newer) - (c_five * x0)) + (c_four * x1)) - older) + (t * inner);
			dsp_v4f sound = x0 + ((c_half * t) * ((x1 - newer) + (t * middle)));

			sound = (sound * dsp_splat4(now.gain)) * dsp_splat4(mix);
			if (output_channels == 6)
			{
				float *front = output + frame * 6, *back = front + 4;
				dsp_v4f f = sound * dsp_splat4(now.pair[0]), b = sound * dsp_splat4(now.pair[1]);

				front[0] += f[0];
				front[1] += f[1];
				back[0] += b[0];
				back[1] += b[1];
			}
			else
			{
				float *pair = output + frame * 2;

				pair[0] += sound[0];
				pair[1] += sound[1];
			}
		}
		/* (at the ramp's end, exactly the new ones, held) */
		if (frame + 1 == ramp_frames)
		{
			memcpy(now.delay, target->delay, sizeof(now.delay));
			now.gain = target->gain;
			now.pair[0] = target->pair[0];
			now.pair[1] = target->pair[1];
			memset(&ramp, 0, sizeof(ramp));
			for (band = 0; band < HRTF_BANDS; band++)
			{
				w[band] = dsp_set4(target->weights[0][band], target->weights[1][band], 0.0f, 0.0f);
				r[band] = v_zero;
			}
		}
		else
		{
			/* (hrtf_step's adds, the weights' in their lanes) */
			now.delay[0] += ramp.delay[0];
			now.delay[1] += ramp.delay[1];
			for (band = 0; band < HRTF_BANDS; band++)
				w[band] = w[band] + r[band];
			now.gain += ramp.gain;
			now.pair[0] += ramp.pair[0];
			now.pair[1] += ramp.pair[1];
		}
		mix = hrtf_mix_step(mix, ramp_mix, mix_end);
		/* (held from here on: hrtf_run_held_sse, the frames left) */
		if (frame >= ramp_frames && (ramp_mix == 0.0f || mix == mix_end))
		{
			frame++;
			break;
		}
	}
	if (frame < frames)
	{
		hrtf_run_held_sse(&now, mix, line, c0, c1, c2, c3, s0, s1, w, direct, output, frame, frames);
	}
	for (band = 0; band < HRTF_BANDS; band++)
	{
		now.weights[0][band] = w[band][0];
		now.weights[1][band] = w[band][1];
	}
	for (half = 0; half < 2; half++)
	{
		for (band = 0; band < 4; band++)
		{
			state[half * 4 + band][0] = s0[half][band];
			state[half * 4 + band][1] = s1[half][band];
		}
	}
	*now_at = now;
	*ramp_at = ramp;
}
#endif

/* Upgrade #4A: 64-tap minimum-phase FIR HRTF voice pass with block-level
AVX2/SSE2/NEON dual-ear FIR convolution (and single-pass 4-filter crossfade
during head rotation) plus 4-wide vectorized Catmull-Rom ITD delay & output */
static void hrtf_fir_run(struct hrtf_parameters *current, float kept[2][HRTF_FRAMES], float fir_in[HRTF_FRAMES],
	const float *direct, float *output, unsigned long frames, unsigned long ramp_frames,
	const struct hrtf_parameters *target, float mix, float ramp_mix, float mix_end)
{
	float line[2][HRTF_LINE];
	float in_buf[HRTF_FIR_TAPS - 1 + MIX_CHUNK_FRAMES];
	struct hrtf_parameters now = *current;
	float share = ramp_frames ? 1.0f / (float)ramp_frames : 0.0f;
	float ramp_delay[2], ramp_gain, ramp_pair[2];
	unsigned long frame, fir_ramp;
	int ear, k;

	if (!now.fir_on)
	{
		memcpy(now.fir, target->fir, sizeof(now.fir));
		now.fir_on = TRUE;
	}
	ramp_delay[0] = (target->delay[0] - now.delay[0]) * share;
	ramp_delay[1] = (target->delay[1] - now.delay[1]) * share;
	ramp_gain = (target->gain - now.gain) * share;
	ramp_pair[0] = (target->pair[0] - now.pair[0]) * share;
	ramp_pair[1] = (target->pair[1] - now.pair[1]) * share;
	if (hrtf_at_rest(direct, frames) && hrtf_at_rest(&kept[0][0], 2 * HRTF_FRAMES) &&
		hrtf_at_rest(fir_in, HRTF_FIR_TAPS - 1))
	{
		if (!ramp_frames || frames >= ramp_frames)
		{
			now = *target;
		}
		else
		{
			float frac = (float)frames * share;

			for (ear = 0; ear < 2; ear++)
			{
				now.delay[ear] += (target->delay[ear] - now.delay[ear]) * frac;
				for (k = 0; k < HRTF_FIR_TAPS; k++)
					now.fir[ear][k] += (target->fir[ear][k] - now.fir[ear][k]) * frac;
			}
			now.gain += (target->gain - now.gain) * frac;
			now.pair[0] += (target->pair[0] - now.pair[0]) * frac;
			now.pair[1] += (target->pair[1] - now.pair[1]) * frac;
		}
		memcpy(now.decibels, target->decibels, sizeof(now.decibels));
		*current = now;
		return;
	}
	memcpy(in_buf, fir_in, (HRTF_FIR_TAPS - 1) * sizeof(float));
	memcpy(in_buf + (HRTF_FIR_TAPS - 1), direct, frames * sizeof(float));
	for (ear = 0; ear < 2; ear++)
		memcpy(line[ear], kept[ear], sizeof(kept[ear]));

	/* whole-block SIMD FIR pass (single AVX2/SSE2/NEON dispatch per chunk):
	frames 0..fir_ramp-1 crossfade old -> target FIR in one pass; remaining
	frames use the settled FIR with 4-frame blocked dual-ear convolution */
	fir_ramp = ramp_frames < frames ? ramp_frames : frames;
	if (fir_ramp > 0)
		dsp_fir4_crossfade_block(in_buf, now.fir[0], now.fir[1], target->fir[0], target->fir[1],
			line[0] + HRTF_FRAMES, line[1] + HRTF_FRAMES, fir_ramp, share, HRTF_FIR_TAPS);
	if (fir_ramp < frames)
	{
		const float *h0 = ramp_frames > 0 ? target->fir[0] : now.fir[0];
		const float *h1 = ramp_frames > 0 ? target->fir[1] : now.fir[1];

		dsp_fir2_block(in_buf + fir_ramp, h0, h1, line[0] + HRTF_FRAMES + fir_ramp,
			line[1] + HRTF_FRAMES + fir_ramp, frames - fir_ramp, HRTF_FIR_TAPS);
	}

	/* ramping ITD/gain phase */
	for (frame = 0; frame < frames; frame++)
	{
		if (frame >= ramp_frames && (ramp_mix == 0.0f || mix == mix_end))
			break;
		for (ear = 0; ear < 2; ear++)
		{
			float heard = hrtf_read(line[ear] + HRTF_FRAMES + frame, 1.0f + now.delay[ear]) * now.gain * mix;

			if (output_channels == 6)
			{
				output[frame * 6 + ear] += heard * now.pair[0];
				output[frame * 6 + 4 + ear] += heard * now.pair[1];
			}
			else
				output[frame * 2 + ear] += heard;
		}
		if (frame + 1 == ramp_frames)
		{
			now = *target;
			ramp_delay[0] = ramp_delay[1] = ramp_gain = ramp_pair[0] = ramp_pair[1] = 0.0f;
		}
		else if (frame < ramp_frames)
		{
			now.delay[0] += ramp_delay[0];
			now.delay[1] += ramp_delay[1];
			now.gain += ramp_gain;
			now.pair[0] += ramp_pair[0];
			now.pair[1] += ramp_pair[1];
		}
		mix = hrtf_mix_step(mix, ramp_mix, mix_end);
	}
	/* held phase: 4-wide vectorized Catmull-Rom ITD output */
	if (frame < frames)
	{
		unsigned long from = frame, whole[2];
		float frac[2];

		for (ear = 0; ear < 2; ear++)
		{
			float delay = 1.0f + now.delay[ear];

			whole[ear] = (unsigned long)delay;
			frac[ear] = delay - (float)whole[ear];
		}
#if DSP_HAVE_SIMD
		{
			dsp_v4f vt[2], gain = dsp_splat4(now.gain), mixed = dsp_splat4(mix);
			dsp_v4f pair0 = dsp_splat4(now.pair[0]), pair1 = dsp_splat4(now.pair[1]);
			dsp_v4f c_half = dsp_splat4(0.5f), c_two = dsp_splat4(2.0f), c_three = dsp_splat4(3.0f);
			dsp_v4f c_four = dsp_splat4(4.0f), c_five = dsp_splat4(5.0f);

			vt[0] = dsp_splat4(frac[0]);
			vt[1] = dsp_splat4(frac[1]);
			for (frame = from; frame < frames; frame += 4)
			{
				unsigned long count = frames - frame < 4 ? frames - frame : 4, lane;
				dsp_v4f sound[2], pairs[2];

				for (ear = 0; ear < 2; ear++)
				{
					const float *at = line[ear] + HRTF_FRAMES + frame - whole[ear];
					dsp_v4f newer = dsp_loadu4(at + 1), x0 = dsp_loadu4(at), x1 = dsp_loadu4(at - 1), older = dsp_loadu4(at - 2);
					dsp_v4f inner = ((c_three * (x0 - x1)) + older) - newer;
					dsp_v4f middle = ((((c_two * newer) - (c_five * x0)) + (c_four * x1)) - older) + (vt[ear] * inner);

					sound[ear] = x0 + ((c_half * vt[ear]) * ((x1 - newer) + (vt[ear] * middle)));
					sound[ear] = (sound[ear] * gain) * mixed;
				}
				pairs[0] = __builtin_shufflevector(sound[0], sound[1], 0, 4, 1, 5);
				pairs[1] = __builtin_shufflevector(sound[0], sound[1], 2, 6, 3, 7);
				if (output_channels == 6)
				{
					for (lane = 0; lane < count; lane++)
					{
						float *front = output + (frame + lane) * 6, *back = front + 4;
						dsp_v4f ears = lane & 1 ?
							__builtin_shufflevector(pairs[lane >> 1], pairs[lane >> 1], 2, 3, 2, 3) : pairs[lane >> 1];
						dsp_v4f f = ears * pair0, b = ears * pair1;

						front[0] += f[0];
						front[1] += f[1];
						back[0] += b[0];
						back[1] += b[1];
					}
				}
				else if (count == 4)
				{
					float *pair = output + frame * 2;

					dsp_storeu4(pair, dsp_loadu4(pair) + pairs[0]);
					dsp_storeu4(pair + 4, dsp_loadu4(pair + 4) + pairs[1]);
				}
				else
				{
					for (lane = 0; lane < count; lane++)
					{
						float *pair = output + (frame + lane) * 2;
						dsp_v4f ears = lane & 1 ?
							__builtin_shufflevector(pairs[lane >> 1], pairs[lane >> 1], 2, 3, 2, 3) : pairs[lane >> 1];

						pair[0] += ears[0];
						pair[1] += ears[1];
					}
				}
			}
		}
#else
		for (frame = from; frame < frames; frame++)
			for (ear = 0; ear < 2; ear++)
			{
				float heard = hrtf_read(line[ear] + HRTF_FRAMES + frame, 1.0f + now.delay[ear]) * now.gain * mix;

				if (output_channels == 6)
				{
					output[frame * 6 + ear] += heard * now.pair[0];
					output[frame * 6 + 4 + ear] += heard * now.pair[1];
				}
				else
					output[frame * 2 + ear] += heard;
			}
#endif
	}
	else if (ramp_frames > frames)
	{
		/* ramp continues in the next chunk: advance stored FIR taps once */
		float alpha = (float)frames * share;

		for (ear = 0; ear < 2; ear++)
			for (k = 0; k < HRTF_FIR_TAPS; k++)
				now.fir[ear][k] += (target->fir[ear][k] - now.fir[ear][k]) * alpha;
	}
	memcpy(fir_in, in_buf + frames, (HRTF_FIR_TAPS - 1) * sizeof(float));
	for (ear = 0; ear < 2; ear++)
		memcpy(kept[ear], line[ear] + frames, sizeof(kept[ear]));
	memcpy(now.decibels, target->decibels, sizeof(now.decibels));
	*current = now;
}

/* frames of a mono voice's direct path (direct) through the HRTF to each
ear, added to output (frames of output_channels: on 5.1 to the front pair
and the back pair, at their gains) at mix of the voice (the crossfade with
the pan, which the voice's mix added: hrtf_mix_step to mix_end), from the
voice's parameters (stream->hrtf_current) to target, ramped over the
ramp_frames left (more than frames: on in the next mix); a pass of its own
over the mix, each ear's line one run of frames (the voice's last and
these), so that it keeps to registers */
static void hrtf_run_ex(struct hrtf_parameters *current, float kept[2][HRTF_FRAMES], float bands[HRTF_BANDS - 1][2],
	float *fir_in, const float *direct, float *output, unsigned long frames, unsigned long ramp_frames,
	const struct hrtf_parameters *target, float mix, float ramp_mix, float mix_end)
{
	float line[2][HRTF_LINE];
	struct hrtf_parameters now = *current, ramp;
	float state[HRTF_BANDS - 1][2];
	float share = ramp_frames ? 1.0f / (float)ramp_frames : 0.0f;
	unsigned long frame;
	int ear, band;

	if (target->fir_on)
	{
		float local_in[HRTF_FRAMES];

		if (!fir_in)
		{
			memset(local_in, 0, sizeof(local_in));
			fir_in = local_in;
		}
		hrtf_fir_run(current, kept, fir_in, direct, output, frames, ramp_frames, target, mix, ramp_mix, mix_end);
		return;
	}
	for (ear = 0; ear < 2; ear++)
	{
		ramp.delay[ear] = (target->delay[ear] - now.delay[ear]) * share;
		for (band = 0; band < HRTF_BANDS; band++)
			ramp.weights[ear][band] = (target->weights[ear][band] - now.weights[ear][band]) * share;
		memcpy(line[ear], kept[ear], sizeof(kept[ear]));
	}
	ramp.gain = (target->gain - now.gain) * share;
	ramp.pair[0] = (target->pair[0] - now.pair[0]) * share;
	ramp.pair[1] = (target->pair[1] - now.pair[1]) * share;
	/* silence into filters at rest (a voice out of earshot, a bus's quiet
	direction): every frame's low passes, sums and line stay +0 and add +0
	to the output, so only the parameters move on, as the loop moves them,
	until they hold (past the ramp, a frame's add of nothing their fixed
	point) */
	if (hrtf_at_rest(direct, frames) && hrtf_at_rest(&kept[0][0], 2 * HRTF_FRAMES) &&
		hrtf_at_rest(&bands[0][0], 2 * (HRTF_BANDS - 1)))
	{
		for (frame = 0; frame < frames; frame++)
		{
			if (frame + 1 == ramp_frames)
			{
				memcpy(now.delay, target->delay, sizeof(now.delay));
				memcpy(now.weights, target->weights, sizeof(now.weights));
				now.gain = target->gain;
				now.pair[0] = target->pair[0];
				now.pair[1] = target->pair[1];
				memset(&ramp, 0, sizeof(ramp));
			}
			else
				hrtf_step(&now, &ramp);
			if (frame >= ramp_frames)
				break;
		}
		memcpy(now.decibels, target->decibels, sizeof(now.decibels));
		*current = now;
		return;
	}
	memcpy(state, bands, sizeof(state));
#if DSP_HAVE_SIMD && HRTF_BANDS == 9
	if (hrtf_simd)
		hrtf_run_sse(&now, &ramp, line, state, direct, output, frames, ramp_frames, target, mix, ramp_mix, mix_end);
	else
#endif
	for (frame = 0; frame < frames; frame++)
	{
		/* the low passes (transposed direct form II), then each ear its
		bands' levels and its delay */
		float x = direct[frame], low[HRTF_BANDS - 1];

		for (band = 0; band < HRTF_BANDS - 1; band++)
		{
			const float *c = hrtf.lowpass[band];
			float y = c[0] * x + state[band][0];

			state[band][0] = flush_denormal(c[1] * x - c[2] * y + state[band][1]);
			state[band][1] = flush_denormal(c[0] * x - c[3] * y);
			low[band] = y;
		}
		for (ear = 0; ear < 2; ear++)
		{
			const float *weights = now.weights[ear];
			float heard = weights[HRTF_BANDS - 1] * x;

			for (band = 0; band < HRTF_BANDS - 1; band++)
				heard += weights[band] * low[band];
			line[ear][HRTF_FRAMES + frame] = heard;
			heard = hrtf_read(line[ear] + HRTF_FRAMES + frame, 1.0f + now.delay[ear]) * now.gain * mix;
			if (output_channels == 6)
			{
				output[frame * 6 + ear] += heard * now.pair[0];
				output[frame * 6 + 4 + ear] += heard * now.pair[1];
			}
			else
				output[frame * 2 + ear] += heard;
		}
		/* (at the ramp's end, exactly the new ones, held) */
		if (frame + 1 == ramp_frames)
		{
			memcpy(now.delay, target->delay, sizeof(now.delay));
			memcpy(now.weights, target->weights, sizeof(now.weights));
			now.gain = target->gain;
			now.pair[0] = target->pair[0];
			now.pair[1] = target->pair[1];
			memset(&ramp, 0, sizeof(ramp));
		}
		else
			hrtf_step(&now, &ramp);
		mix = hrtf_mix_step(mix, ramp_mix, mix_end);
	}
	for (ear = 0; ear < 2; ear++)
		memcpy(kept[ear], line[ear] + frames, sizeof(kept[ear]));
	memcpy(now.decibels, target->decibels, sizeof(now.decibels));
	*current = now;
	memcpy(bands, state, sizeof(state));
}

static void hrtf_run(struct hrtf_parameters *current, float kept[2][HRTF_FRAMES], float bands[HRTF_BANDS - 1][2],
	const float *direct, float *output, unsigned long frames, unsigned long ramp_frames,
	const struct hrtf_parameters *target, float mix, float ramp_mix, float mix_end)
{
	hrtf_run_ex(current, kept, bands, NULL, direct, output, frames, ramp_frames, target, mix, ramp_mix, mix_end);
}

/* (the voice's own way, its one channel's or a spread voice's left's:
hrtf_run_ex; a spread voice's right channel takes its second, mix_voice) */
static void hrtf_process(struct sdl_stream *stream, const float *direct, float *output, unsigned long frames,
	unsigned long ramp_frames, const struct hrtf_parameters *target, float mix, float ramp_mix, float mix_end)
{
	hrtf_run_ex(&stream->hrtf_current, stream->hrtf_frames, stream->hrtf_bands, stream->hrtf_fir_in, direct, output,
		frames, ramp_frames, target, mix, ramp_mix, mix_end);
}

/* ---------- audio.spatial "transaural": the HRTF over two speakers

The 3D voices through the HRTF as on headphones, then through a crosstalk
canceller so that each ear hears its own side's signal from a pair of
speakers at 30 degrees either side (each speaker otherwise reaches both
ears). The canceller is the regularised inverse of the HRTF's own paths
from the two speakers to the ears, C = (H^H H + beta(f) I)^-1 H^H, beta
rising below TRANSAURAL_BETA_LOW_HZ and above TRANSAURAL_BETA_HIGH_HZ (so
the deep bass, where the two paths are alike, is boosted about 4 dB on the
Xbox's HRTF, not without bound), with TRANSAURAL_DELAY frames of modelling
delay (0.7 ms), worked out when the sound starts from whatever HRTF is in
use (the Xbox's or audio.hrtf_file's) and kept as TRANSAURAL_TAPS taps per
path. Only the HRTF's output is cancelled (transaural_bus): the menus,
music, HUD, reverb and early reflections play as plain stereo. Heard offline
through four measured heads not the HRTF's own (speaker3d_sweep), the
lateral angle's p95 error at the sweet spot is 12 to 21 degrees, against 54
to 59 for plain speakers; 5 degrees of turn makes it about 20, 10 cm to one
side about 56 (plain stereo's). For a listener seated at the centre;
plain stereo stays the default. 128 taps hold the 2048-tap figures there
(through the HRTF's own paths, the other ear's signal is about 15 dB down
from 300 Hz to 6 kHz at 128 taps, 19 at 192: the heads differ more).

Its make-up (transaural.makeup_db): plain speakers add the two speakers'
sound at each ear, the canceller takes that sum away (the ears get the
headphones' signal), so the cancelled bus came out about 4 dB quieter at the
ears than everything played plain (the menus, music, 2D dialogue, reverb and
early reflections): the 3D world quieter under Cortana and drier against its
own reverb. The taps are raised by the ears' loudness through the plain
speakers over through the canceller, from the design's own paths: a diffuse
field's ear signals (equal, their coherence sin(x)/x with x = 2 pi f d / c
for ears TRANSAURAL_EARS_M apart), pink, K-weighted (BS.1770's), summed over
the bands. Worked out from whatever HRTF is in use, as the taps are. */
#define TRANSAURAL_TAPS 128
#define TRANSAURAL_DELAY 32
#define TRANSAURAL_FFT 512
#define TRANSAURAL_SPAN 30.0
#define TRANSAURAL_BETA 1.0e-5
#define TRANSAURAL_BETA_LOW_HZ 200.0
#define TRANSAURAL_BETA_HIGH_HZ 7000.0
#define TRANSAURAL_FADE 16
#define TRANSAURAL_EARS_M 0.18

/* the canceller: each speaker's taps from each ear's signal, reversed
(filter[speaker][ear][TRANSAURAL_TAPS - 1 - n] is tap n), each bus's ears'
last inputs (TRANSAURAL_BUSES), and its largest gain in any band (dB, for
the log) */
/* (three buses: the mix's, and the dialogue's and the units' chatter's
that audio.listening_mode and the presentations' dialogue stage mix apart,
night_dialogue_out and night_chatter_out, cancelled before that stage, so
that their HRTF is not heard uncancelled) */
#define TRANSAURAL_BUSES 3
static struct
{
	BOOL ready;
	float filter[2][2][TRANSAURAL_TAPS];
	float history[TRANSAURAL_BUSES][2][TRANSAURAL_TAPS - 1 + MIX_CHUNK_FRAMES];
	double peak_db, makeup_db;
} transaural;
/* (wanted: set each frame, audio.spatial "transaural" with the HRTF on, in
stereo, not in the VR mode; mixing: the mixer's own copy for this chunk;
the bus: the HRTF's output for it) */
static BOOL transaural_wanted, transaural_mixing, transaural_was_mixing;
static float transaural_bus[TRANSAURAL_BUSES][MIX_CHUNK_FRAMES * 2], *transaural_output[TRANSAURAL_BUSES];

/* where a voice's HRTF output goes: the bus, for the mix's output while
the canceller runs (a cut's fade, mixed to its own buffer, plays plain) */
static float *transaural_heard(float *output)
{
	int bus;

	for (bus = 0; transaural_mixing && bus < TRANSAURAL_BUSES; bus++)
	{
		uintptr_t at = (uintptr_t)output, base = (uintptr_t)transaural_output[bus];

		if (base && at >= base && at < base + sizeof(transaural_bus[bus]))
			return transaural_bus[bus] + (output - transaural_output[bus]);
	}
	return output;
}

static void transaural_design(void)
{
	static double re[2][2][TRANSAURAL_FFT], im[2][2][TRANSAURAL_FFT];
	static double out_re[2][2][TRANSAURAL_FFT], out_im[2][2][TRANSAURAL_FFT];
	static float impulse[TRANSAURAL_FFT / 2], heard[TRANSAURAL_FFT];
	unsigned long k, n;
	int speaker, ear, t;
	double plain = 0.0, cancelled = 0.0, makeup;

	memset(&transaural, 0, sizeof(transaural));
	memset(re, 0, sizeof(re));
	memset(im, 0, sizeof(im));
	/* each speaker's paths to the two ears (re[ear][speaker]), through the
	HRTF as the mixer runs it, 3 units away */
	for (speaker = 0; speaker < 2; speaker++)
	{
		double angle = (speaker ? TRANSAURAL_SPAN : -TRANSAURAL_SPAN) * (HRTF_FIT_PI / 180.0);
		struct hrtf_parameters placed, current;
		float kept[2][HRTF_FRAMES], bands[HRTF_BANDS - 1][2];

		memset(&placed, 0, sizeof(placed));
		memset(kept, 0, sizeof(kept));
		memset(bands, 0, sizeof(bands));
		hrtf_place((float)(3.0 * sin(angle)), 0.0f, (float)(3.0 * cos(angle)), 3.0f, FALSE, &placed);
		placed.gain = 1.0f;
		current = placed;
		memset(impulse, 0, sizeof(impulse));
		memset(heard, 0, sizeof(heard));
		impulse[0] = 1.0f;
		hrtf_run(&current, kept, bands, impulse, heard, TRANSAURAL_FFT / 2, 0, &placed, 1.0f, 0.0f, 1.0f);
		for (ear = 0; ear < 2; ear++)
		{
			for (n = 0; n < TRANSAURAL_FFT / 2; n++)
				re[ear][speaker][n] = heard[n * 2 + ear];
			hrtf_fit_fft(re[ear][speaker], im[ear][speaker], TRANSAURAL_FFT);
		}
	}
	/* each band's regularised inverse, out[speaker][ear] */
	for (k = 0; k <= TRANSAURAL_FFT / 2; k++)
	{
		double hz = (double)k * OUTPUT_RATE / TRANSAURAL_FFT, f = hz > 1.0 ? hz : 1.0;
		double beta = TRANSAURAL_BETA * (1.0 + (TRANSAURAL_BETA_LOW_HZ / f) * (TRANSAURAL_BETA_LOW_HZ / f) +
			(f / TRANSAURAL_BETA_HIGH_HZ) * (f / TRANSAURAL_BETA_HIGH_HZ));
		double hr[2][2], hi[2][2], ar[2][2], ai[2][2], det_r, det_i, det, vr[2][2], vi[2][2];
		double turn = -2.0 * HRTF_FIT_PI * (double)k * TRANSAURAL_DELAY / TRANSAURAL_FFT;
		double wr = cos(turn), wi = sin(turn);
		int s, u, e;

		for (e = 0; e < 2; e++)
			for (s = 0; s < 2; s++)
			{
				hr[e][s] = re[e][s][k];
				hi[e][s] = im[e][s][k];
			}
		/* (A = H^H H + beta I) */
		for (s = 0; s < 2; s++)
			for (u = 0; u < 2; u++)
			{
				ar[s][u] = s == u ? beta : 0.0;
				ai[s][u] = 0.0;
				for (e = 0; e < 2; e++)
				{
					ar[s][u] += hr[e][s] * hr[e][u] + hi[e][s] * hi[e][u];
					ai[s][u] += hr[e][s] * hi[e][u] - hi[e][s] * hr[e][u];
				}
			}
		/* (A^-1, then A^-1 H^H, then the delay) */
		det_r = ar[0][0] * ar[1][1] - ai[0][0] * ai[1][1] - (ar[0][1] * ar[1][0] - ai[0][1] * ai[1][0]);
		det_i = ar[0][0] * ai[1][1] + ai[0][0] * ar[1][1] - (ar[0][1] * ai[1][0] + ai[0][1] * ar[1][0]);
		det = det_r * det_r + det_i * det_i;
		{
			double nr[2][2] = { { ar[1][1], -ar[0][1] }, { -ar[1][0], ar[0][0] } };
			double ni[2][2] = { { ai[1][1], -ai[0][1] }, { -ai[1][0], ai[0][0] } };

			for (s = 0; s < 2; s++)
				for (u = 0; u < 2; u++)
				{
					vr[s][u] = (nr[s][u] * det_r + ni[s][u] * det_i) / det;
					vi[s][u] = (ni[s][u] * det_r - nr[s][u] * det_i) / det;
				}
		}
		for (s = 0; s < 2; s++)
			for (e = 0; e < 2; e++)
			{
				double cr = 0.0, ci = 0.0, magnitude;

				for (u = 0; u < 2; u++)
				{
					/* (conj(H[e][u])) */
					cr += vr[s][u] * hr[e][u] + vi[s][u] * hi[e][u];
					ci += vi[s][u] * hr[e][u] - vr[s][u] * hi[e][u];
				}
				magnitude = 20.0 * log10(sqrt(cr * cr + ci * ci) + 1.0e-30);
				if (magnitude > transaural.peak_db || (k == 0 && s == 0 && e == 0))
					transaural.peak_db = magnitude;
				out_re[s][e][k] = cr * wr - ci * wi;
				out_im[s][e][k] = cr * wi + ci * wr;
			}
		/* (the make-up's sums: each ear's power through the plain speakers, H, and through the canceller, H C,
		for a diffuse field's ears, pink and K-weighted, 40 Hz to 16 kHz) */
		if (hz >= 40.0 && hz <= 16000.0)
		{
			static double const k_b[2][3] = { { 1.53512485958697, -2.69169618940638, 1.19839281085285 },
				{ 1.0, -2.0, 1.0 } };
			static double const k_a[2][3] = { { 1.0, -1.69065929318241, 0.73248077421585 },
				{ 1.0, -1.99004745483398, 0.99007225036621 } };
			double w = 2.0 * HRTF_FIT_PI * hz / OUTPUT_RATE, x = 2.0 * HRTF_FIT_PI * hz * TRANSAURAL_EARS_M / 343.0;
			double coherence = sin(x) / x, weight = 1.0 / hz, gr[2][2], gi[2][2];
			int q;

			for (q = 0; q < 2; q++)
			{
				double nr = k_b[q][0] + k_b[q][1] * cos(w) + k_b[q][2] * cos(2.0 * w);
				double ni = -k_b[q][1] * sin(w) - k_b[q][2] * sin(2.0 * w);
				double dr = k_a[q][0] + k_a[q][1] * cos(w) + k_a[q][2] * cos(2.0 * w);
				double di = -k_a[q][1] * sin(w) - k_a[q][2] * sin(2.0 * w);

				weight *= (nr * nr + ni * ni) / (dr * dr + di * di);
			}
			/* (H C, before the delay, which changes no power: out_re/out_im with it taken back off) */
			for (e = 0; e < 2; e++)
				for (u = 0; u < 2; u++)
				{
					gr[e][u] = gi[e][u] = 0.0;
					for (s = 0; s < 2; s++)
					{
						double cr = out_re[s][u][k] * wr + out_im[s][u][k] * wi;
						double ci = out_im[s][u][k] * wr - out_re[s][u][k] * wi;

						gr[e][u] += hr[e][s] * cr - hi[e][s] * ci;
						gi[e][u] += hr[e][s] * ci + hi[e][s] * cr;
					}
				}
			for (e = 0; e < 2; e++)
			{
				plain += weight * (hr[e][0] * hr[e][0] + hi[e][0] * hi[e][0] + hr[e][1] * hr[e][1] +
					hi[e][1] * hi[e][1] + 2.0 * coherence * (hr[e][0] * hr[e][1] + hi[e][0] * hi[e][1]));
				cancelled += weight * (gr[e][0] * gr[e][0] + gi[e][0] * gi[e][0] + gr[e][1] * gr[e][1] +
					gi[e][1] * gi[e][1] + 2.0 * coherence * (gr[e][0] * gr[e][1] + gi[e][0] * gi[e][1]));
			}
		}
	}
	transaural.makeup_db = cancelled > 0.0 && plain > 0.0 ? 10.0 * log10(plain / cancelled) : 0.0;
	transaural.peak_db += transaural.makeup_db;
	makeup = pow(10.0, transaural.makeup_db / 20.0);
	/* back to taps (the inverse transform as the forward one of the
	conjugate), the last TRANSAURAL_FADE faded out */
	for (speaker = 0; speaker < 2; speaker++)
		for (ear = 0; ear < 2; ear++)
		{
			double *xr = out_re[speaker][ear], *xi = out_im[speaker][ear];

			for (k = 1; k < TRANSAURAL_FFT / 2; k++)
			{
				xr[TRANSAURAL_FFT - k] = xr[k];
				xi[TRANSAURAL_FFT - k] = -xi[k];
			}
			xi[0] = xi[TRANSAURAL_FFT / 2] = 0.0;
			for (k = 0; k < TRANSAURAL_FFT; k++)
				xi[k] = -xi[k];
			hrtf_fit_fft(xr, xi, TRANSAURAL_FFT);
			for (t = 0; t < TRANSAURAL_TAPS; t++)
			{
				double tap = xr[t] / TRANSAURAL_FFT * makeup;

				if (t >= TRANSAURAL_TAPS - TRANSAURAL_FADE)
					tap *= 0.5 + 0.5 * cos(HRTF_FIT_PI * (double)(t - (TRANSAURAL_TAPS - TRANSAURAL_FADE) + 1) /
						(double)(TRANSAURAL_FADE + 1));
				transaural.filter[speaker][ear][TRANSAURAL_TAPS - 1 - t] = (float)tap;
			}
		}
	transaural.ready = TRUE;
}

/* the HRTF's output this chunk on one of the buses (index, stereo) through
the canceller, added to output (stereo); 128-tap 2x2 MIMO FIR vectorized in
4-frame blocks (AVX2, SSE2, ARM64 NEON, scalar fallback) */
static void transaural_cancel(int index, const float *bus, float *output, unsigned long frames)
{
	float (*history)[TRANSAURAL_TAPS - 1 + MIX_CHUNK_FRAMES] = transaural.history[index];
	unsigned long frame;
	int ear;

	for (ear = 0; ear < 2; ear++)
		for (frame = 0; frame < frames; frame++)
			history[ear][TRANSAURAL_TAPS - 1 + frame] = bus[frame * 2 + ear];
	dsp_transaural_block(history[0], history[1], transaural.filter[0][0], transaural.filter[0][1],
		transaural.filter[1][0], transaural.filter[1][1], output, frames, TRANSAURAL_TAPS);
	for (ear = 0; ear < 2; ear++)
		memmove(history[ear], history[ear] + frames, (TRANSAURAL_TAPS - 1) * sizeof(float));
}

/* audio.spatial ("auto", "headphones", "speakers" or "transaural"; another is "auto"):
whether 3D voices go through the HRTF. "auto" is the Xbox's own way, the
HRTF on any stereo output: the game asks DirectSound for its full HRTF
(DirectSoundUseFullHRTF, sound_dsound_xbox.c) whatever the dashboard's
speaker setting, and an Xbox set to stereo played its 3D voices through it
to the television's speakers too, with no crosstalk cancellation after it
(the effects image's crosstalk effect, a canceller of 11-frame delay and a
one-pole low pass, would lift the sides' difference below 600 Hz by up to 12
dB; an Xbox capture's is 7 to 11 dB under the sum, as the HRTF's alone, so
it passes stereo through). A capture of an Xbox on stereo has the HRTF's
decorrelated high frequencies (side over middle -1 dB at 4 to 8 kHz, the
ears' coherence 0.15), where the pan has almost none (-15 dB, 0.94).
"speakers" pans instead. In the VR mode, vr.hrtf alone, as before (the
headset's speakers are at the ears) */
static BOOL spatial_hrtf(const char *setting, BOOL vr_running, BOOL vr_hrtf)
{
	if (vr_running)
		return vr_hrtf;
	return strcmp(setting, "speakers") != 0;
}

/* ---------- the speakers' panner (audio.speaker_render "panned")

On 5.1 and 7.1, "panned" plays each 3D voice from its direction over the
speakers round the listener, rather than from the Xbox's front and back
pairs (surround_split): two-dimensional vector base amplitude panning
(Pulkki's VBAP) between the two speakers either side of the direction,
spread (MDAP: the same over virtual sources at most SPEAKER_MDAP_STEP
degrees apart across the spread, their gains summed, the power then made
1) over at least half the layout's smallest gap between two speakers (15
degrees on both layouts), so that a voice going round never narrows to one
speaker and widens again. A direction above or below the speakers is heard
from its horizontal part, fading within SPEAKER_FOLD_CONE degrees of
straight up or down into the even field (the speakers' power spread with no
direction: the least spread whose energy vector is zero), which straight up
or down is alone. The LFE takes none. The power is 1 everywhere, and each
speaker's gain reaches 1 for a voice at it. Heard offline through two
measured heads at the speakers' places (speaker3d_sweep.py, which this
mirrors), the median error of the lateral angle at ear level is 3.1
degrees on 7.1 and 6.8 on 5.1, against 4.1 for the Xbox's pairs through
the HRTF, 20 for its pan, and 2.3 on headphones. The layouts are in SDL's
channel order, azimuths in degrees right of ahead: 5.1 front 30, center,
LFE, back 110 (ITU-R BS.775); 7.1 front 30, center, LFE, back 150, side
90. */
#define SPEAKER_MDAP_STEP 10.0f
#define SPEAKER_MDAP_POINTS 37
#define SPEAKER_FOLD_CONE 45.0f
#define SPEAKER_LFE 3
#define SPEAKER_BED_BINS 6

/* the speaker layouts audio.channels names, as data: each its name, the
channels the device carries (SDL's order), which is the LFE (-1: none) and
each channel's azimuth (the LFE's unused). The mix itself runs on stereo,
5.1 or 7.1 (output_channels); 2.1 is the stereo mix with its bass split off
to a subwoofer (subwoofer_split) */
static const struct speaker_layout_data
{
	const char *name, *described;
	unsigned long channels, mixed;
	int lfe;
	float azimuth[MAXIMUM_OUTPUT_CHANNELS];
} speaker_layouts[] =
{
	{ "stereo", "stereo", 2, 2, -1, { -30.0f, 30.0f } },
	{ "2.1", "stereo with a subwoofer (2.1)", 3, 2, 2, { -30.0f, 30.0f, 0.0f } },
	{ "5.1", "5.1 surround", 6, 6, SPEAKER_LFE, { -30.0f, 30.0f, 0.0f, 0.0f, -110.0f, 110.0f } },
	{ "7.1", "7.1 surround", 8, 8, SPEAKER_LFE, { -30.0f, 30.0f, 0.0f, 0.0f, -150.0f, 150.0f, -90.0f, 90.0f } },
};
#define SPEAKER_LAYOUTS (sizeof(speaker_layouts) / sizeof(speaker_layouts[0]))

/* the layout of name (NULL: none) */
static const struct speaker_layout_data *speaker_layout_named(const char *name)
{
	unsigned long index;

	for (index = 0; name && index < SPEAKER_LAYOUTS; index++)
	{
		if (!strcmp(speaker_layouts[index].name, name))
			return &speaker_layouts[index];
	}
	return NULL;
}

/* the layout the mix runs on at channels (stereo for anything else) */
static const struct speaker_layout_data *speaker_layout_mixed(unsigned long channels)
{
	unsigned long index;

	for (index = 0; index < SPEAKER_LAYOUTS; index++)
	{
		if (speaker_layouts[index].channels == channels && speaker_layouts[index].mixed == channels)
			return &speaker_layouts[index];
	}
	return &speaker_layouts[0];
}

/* the layout the panner is set for (speaker_layout_set): its channels (0:
none); its speakers round the listener, from behind on the left (channel,
unit vector right and ahead); the even field's gains; the least spread
(degrees); and each of the Xbox's 5.1 channels on it (bed: a 2D voice's mix
bins, the reverb's and the rain's outputs, heard from that channel's
direction by VBAP alone; on 5.1 each its own speaker) */
static struct
{
	unsigned long channels;
	int count, channel[MAXIMUM_OUTPUT_CHANNELS];
	float x[MAXIMUM_OUTPUT_CHANNELS], z[MAXIMUM_OUTPUT_CHANNELS];
	float even[MAXIMUM_OUTPUT_CHANNELS], minimum_spread;
	float bed[SPEAKER_BED_BINS][MAXIMUM_OUTPUT_CHANNELS];
} speaker_layout;

/* VBAP: the gains of the unit direction (x right, z ahead) on the pair of
speakers either side of it, added to gains */
static void speaker_vbap(float x, float z, float *gains)
{
	int k;

	for (k = 0; k < speaker_layout.count; k++)
	{
		int next = (k + 1) % speaker_layout.count;
		float x1 = speaker_layout.x[k], z1 = speaker_layout.z[k];
		float x2 = speaker_layout.x[next], z2 = speaker_layout.z[next];
		float det = x1 * z2 - x2 * z1, g1, g2;

		if (fabsf(det) < 1.0e-9f)
			continue;
		g1 = (x * z2 - z * x2) / det;
		g2 = (z * x1 - x * z1) / det;
		if (g1 >= -1.0e-6f && g2 >= -1.0e-6f)
		{
			gains[speaker_layout.channel[k]] += g1 > 0.0f ? g1 : 0.0f;
			gains[speaker_layout.channel[next]] += g2 > 0.0f ? g2 : 0.0f;
			return;
		}
	}
}

/* the gains (power 1) of a voice right, up and ahead, spread over spread
degrees, at least minimum */
static void speaker_pan_spread(float right, float up, float ahead, float spread, float minimum, float *gains)
{
	float length = sqrtf(right * right + up * up + ahead * ahead), horizontal, x, z, power = 0.0f;
	int points, k;
	unsigned long speaker;

	memset(gains, 0, MAXIMUM_OUTPUT_CHANNELS * sizeof(*gains));
	if (!speaker_layout.count)
		return;
	if (length < 1.0e-9f)
	{
		right = up = 0.0f;
		ahead = length = 1.0f;
	}
	right /= length;
	up /= length;
	ahead /= length;
	horizontal = sqrtf(right * right + ahead * ahead);
	if (horizontal < 1.0e-6f)
	{
		memcpy(gains, speaker_layout.even, sizeof(speaker_layout.even));
		return;
	}
	x = right / horizontal;
	z = ahead / horizontal;
	spread = spread > minimum ? spread : minimum;
	spread = spread < 360.0f ? spread : 360.0f;
	points = spread <= 0.0f ? 1 : (int)ceilf(spread / SPEAKER_MDAP_STEP) + 1;
	if (points > SPEAKER_MDAP_POINTS)
		points = SPEAKER_MDAP_POINTS;
	for (k = 0; k < points; k++)
	{
		float offset = points == 1 ? 0.0f : (((float)k + 0.5f) / (float)points - 0.5f) * spread * (3.14159265f / 180.0f);
		float c = cosf(offset), s = sinf(offset);

		speaker_vbap(x * c + z * s, z * c - x * s, gains);
	}
	for (speaker = 0; speaker < MAXIMUM_OUTPUT_CHANNELS; speaker++)
		power += gains[speaker] * gains[speaker];
	power = power > 0.0f ? 1.0f / sqrtf(power) : 0.0f;
	for (speaker = 0; speaker < MAXIMUM_OUTPUT_CHANNELS; speaker++)
		gains[speaker] *= power;
	/* (above or below: towards the even field within the cone) */
	if (horizontal < 1.0f - 1.0e-6f)
	{
		float direct = horizontal / sinf(SPEAKER_FOLD_CONE * (3.14159265f / 180.0f));

		direct = direct < 1.0f ? direct : 1.0f;
		for (speaker = 0; speaker < MAXIMUM_OUTPUT_CHANNELS; speaker++)
		{
			gains[speaker] = sqrtf(direct * gains[speaker] * gains[speaker] +
				(1.0f - direct) * speaker_layout.even[speaker] * speaker_layout.even[speaker]);
		}
	}
}

/* (a 3D voice's, at least the layout's least spread) */
static void speaker_pan(float right, float up, float ahead, float spread, float *gains)
{
	speaker_pan_spread(right, up, ahead, spread, speaker_layout.minimum_spread, gains);
}

/* the even field of the speakers at azimuths: the least-norm energy weights
w of the speakers round the listener with sum w u = 0 and sum w = 1 (u each
speaker's unit vector), a speaker whose weight is below 0 dropped and the
rest solved again; the gains their square roots */
static void speaker_even_field(const float *azimuths, unsigned long channels, float *gains)
{
	BOOL active[MAXIMUM_OUTPUT_CHANNELS];
	double weight[MAXIMUM_OUTPUT_CHANNELS];
	unsigned long speaker, round;

	memset(gains, 0, MAXIMUM_OUTPUT_CHANNELS * sizeof(*gains));
	memset(weight, 0, sizeof(weight));
	for (speaker = 0; speaker < MAXIMUM_OUTPUT_CHANNELS; speaker++)
		active[speaker] = speaker < channels && speaker != SPEAKER_LFE;
	for (round = 0; round < channels; round++)
	{
		/* (A A^T y = (0, 0, 1), A's rows the sines, the cosines and 1s;
		w = A^T y) */
		double m[3][3], y[3], determinant, column[3][3];
		BOOL negative = FALSE;
		int row, other, which;

		memset(m, 0, sizeof(m));
		for (speaker = 0; speaker < channels; speaker++)
		{
			double a[3];

			if (!active[speaker])
				continue;
			a[0] = sin(azimuths[speaker] * (3.14159265358979 / 180.0));
			a[1] = cos(azimuths[speaker] * (3.14159265358979 / 180.0));
			a[2] = 1.0;
			for (row = 0; row < 3; row++)
				for (other = 0; other < 3; other++)
					m[row][other] += a[row] * a[other];
		}
		determinant = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
			m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
		if (fabs(determinant) < 1.0e-12)
			return;
		/* (Cramer's rule, the right side (0, 0, 1)) */
		for (which = 0; which < 3; which++)
		{
			memcpy(column, m, sizeof(m));
			for (row = 0; row < 3; row++)
				column[row][which] = row == 2 ? 1.0 : 0.0;
			y[which] = (column[0][0] * (column[1][1] * column[2][2] - column[1][2] * column[2][1]) -
				column[0][1] * (column[1][0] * column[2][2] - column[1][2] * column[2][0]) +
				column[0][2] * (column[1][0] * column[2][1] - column[1][1] * column[2][0])) / determinant;
		}
		for (speaker = 0; speaker < channels; speaker++)
		{
			if (!active[speaker])
				continue;
			weight[speaker] = sin(azimuths[speaker] * (3.14159265358979 / 180.0)) * y[0] +
				cos(azimuths[speaker] * (3.14159265358979 / 180.0)) * y[1] + y[2];
			if (weight[speaker] < -1.0e-12)
			{
				active[speaker] = FALSE;
				negative = TRUE;
			}
		}
		if (!negative)
			break;
	}
	for (speaker = 0; speaker < channels; speaker++)
		gains[speaker] = active[speaker] && weight[speaker] > 0.0 ? (float)sqrt(weight[speaker]) : 0.0f;
}

/* the panner set for channels (6: 5.1, 8: 7.1; others none) */
static void speaker_layout_set(unsigned long channels)
{
	const float *azimuths = channels == 6 || channels == 8 ? speaker_layout_mixed(channels)->azimuth : NULL;
	float smallest = 360.0f;
	int k, bin;
	unsigned long speaker;

	memset(&speaker_layout, 0, sizeof(speaker_layout));
	if (!azimuths)
		return;
	speaker_layout.channels = channels;
	for (speaker = 0; speaker < channels; speaker++)
	{
		/* (round from behind on the left: sorted by azimuth) */
		if (speaker == SPEAKER_LFE)
			continue;
		for (k = speaker_layout.count; k > 0 && azimuths[speaker_layout.channel[k - 1]] > azimuths[speaker]; k--)
			speaker_layout.channel[k] = speaker_layout.channel[k - 1];
		speaker_layout.channel[k] = (int)speaker;
		speaker_layout.count++;
	}
	for (k = 0; k < speaker_layout.count; k++)
	{
		float azimuth = azimuths[speaker_layout.channel[k]];
		float next = azimuths[speaker_layout.channel[(k + 1) % speaker_layout.count]];
		float gap = k + 1 < speaker_layout.count ? next - azimuth : next + 360.0f - azimuth;

		speaker_layout.x[k] = sinf(azimuth * (3.14159265f / 180.0f));
		speaker_layout.z[k] = cosf(azimuth * (3.14159265f / 180.0f));
		smallest = gap < smallest ? gap : smallest;
	}
	speaker_layout.minimum_spread = 0.5f * smallest;
	speaker_even_field(azimuths, channels, speaker_layout.even);
	for (bin = 0; bin < SPEAKER_BED_BINS; bin++)
	{
		float azimuth = speaker_layout_mixed(6)->azimuth[bin] * (3.14159265f / 180.0f);

		if (bin == SPEAKER_LFE)
		{
			memset(speaker_layout.bed[bin], 0, sizeof(speaker_layout.bed[bin]));
			speaker_layout.bed[bin][SPEAKER_LFE] = 1.0f;
		}
		else
			speaker_pan_spread(sinf(azimuth), 0.0f, cosf(azimuth), 0.0f, 0.0f, speaker_layout.bed[bin]);
	}
}

/* frames of the Xbox's 5.1 channels (bins) added to a frame of the
layout's speakers (bed) */
static void speaker_bed_add(float *speakers, const float *bins)
{
	unsigned long speaker;
	int bin;

	for (speaker = 0; speaker < speaker_layout.channels; speaker++)
	{
		float sum = 0.0f;

		for (bin = 0; bin < SPEAKER_BED_BINS; bin++)
			sum += bins[bin] * speaker_layout.bed[bin][speaker];
		speakers[speaker] += sum;
	}
}

/* a voice within its minimum distance, nearing the head: spread so that it
narrows towards the middle as the pan does (spatialize_at: its side times
distance / minimum distance), the spread whose mean direction's length,
sin(s / 2) / (s / 2), is that share; all round at the head. A spread
voice's channel (spread) keeps its place */
static float speaker_near_spread(const struct sdl_stream *stream, float distance, BOOL spread)
{
	float share, low = 0.0f, high = 3.14159265f;
	int step;

	if (spread || stream->minimum_distance <= 0.0f || distance >= stream->minimum_distance)
		return 0.0f;
	share = distance / stream->minimum_distance;
	for (step = 0; step < 24; step++)
	{
		float middle = 0.5f * (low + high);

		if (sinf(middle) / middle > share)
			low = middle;
		else
			high = middle;
	}
	return 0.5f * (low + high) * 2.0f * (180.0f / 3.14159265f);
}

/* On 5.1 (AC-3) the Xbox played a 3D voice from the front pair of speakers
and the back pair, never the center or the LFE: the same pair of ears' sound
on both (the HRTF's, or the pan's), a sound behind heard as the direction
mirrored ahead (azimuth 180 - azimuth), and its power split between the
pairs by its direction, DirectSound's azimuth and elevation (hrtf_angles):
the back pair's share 0.5 + (1 - |elevation| / 90)(|azimuth| / 90 - 1),
held to 0 to 1. Ahead it is all in the front pair, behind all in the back,
to the side half in each, above and below towards half. Recorded on an Xbox
(its AC-3 decoded), a sweep at each 30 degrees around and at 45 and 135
degrees 40 above and below: each pair's two speakers alike in time and level
ahead and behind, both pairs the same time and level apart between their
speakers to the side (660 us, the HRTF's), the back pair's share 0, 0, 0.21,
0.50, 0.79, 1, 1 from ahead round to behind, 0.21 and 0.79 at 45 and 135
degrees, up or down; the center and the LFE silent. So here; on stereo the
front pair alone, all round (spatial_hrtf). pair: the front pair's gain and
the back pair's */
static void surround_split(float right, float up, float ahead, float *pair)
{
	float azimuth = 0.0f, elevation = 0.0f, share;

	if (output_channels != 6)
	{
		pair[0] = 1.0f;
		pair[1] = 0.0f;
		return;
	}
	if (right * right + up * up + ahead * ahead > 1.0e-8f)
		hrtf_angles(right, up, ahead, &azimuth, &elevation);
	share = 0.5f + (1.0f - fabsf(elevation) / 90.0f) * (fabsf(azimuth) / 90.0f - 1.0f);
	share = share < 0.0f ? 0.0f : share > 1.0f ? 1.0f : share;
	pair[0] = sqrtf(1.0f - share);
	pair[1] = sqrtf(share);
}

/* ---------- the stereo spread

A stereo voice the game places in the world (a mod's or a loose tag file's
in place of a map's sound, a Custom Edition map's own: sound_manager.c's
sound_stereo_placed; never the Xbox's own stereo sounds) keeps its width:
each channel is heard from its own place either side of the voice's, the left
to the listener's left of it, the right to the right, turned round the
listener's up through the voice (one straight above or below: towards the
right), each half the angle atan(audio.stereo_spread x its minimum distance /
(2 x its distance)) away, at most 45 degrees: the width of a source
audio.stereo_spread times its minimum distance across, seen from where the
listener is, so that it narrows to its place, to one channel, as it goes
away. (Behind the listener the channels change sides, as a source turned
round does, FMOD's 3D spread too.) Each channel has its own way through the
HRTF, the pan or the 5.1 split, at half its level (two channels at one place
are their mean, the mono voice they are mixed to at a spread of 0); the
distance, the Doppler shift, obstruction, occlusion and the reverb send are
the voice's, both channels'. Within HRTF_NEAR of the head (a sound at the
listener, as a first-person one) the channels are HRTF_NEAR away, their
direction leaning ahead as the voice's comes to the head, so that they stay
either side ahead, at the whole 45 degrees, as a pair of speakers, however
the voice's place turns there, and are not faded to the middle as a mono
voice there is: a stereo sound at the head keeps its width. audio.stereo_spread
0 is the mono mix as it was, to the bit. */

/* whether a voice is spread: a placed stereo voice (voice_in_world) while
audio.stereo_spread is over 0 */
static BOOL stereo_spread_on(const struct sdl_stream *stream)
{
	return stream->channels == 2 && stream->stereo_positioned && stereo_spread > 0.0f;
}

/* whether a mono 3D voice is heard as a body (inhouse: a vehicle's engine,
voice_acoustic's width): spread as a placed stereo voice's channels are, the
width its own (stereo_spread_angle), its second side decorrelated
(width_decorrelate). Never in "xbox": its acoustic record is never on */
static BOOL mono_width_on(const struct sdl_stream *stream)
{
	return stream->channels == 1 && stream->has_3d && stream->acoustic.on && stream->acoustic.width > 0.0f;
}

/* a wide mono voice's second side: the voice through two Schroeder
allpasses in series (flat in level, its phase scattered) */
static float width_decorrelate(struct sdl_stream *stream, float sample)
{
	static const unsigned long lengths[2] = { WIDTH_LINE_FIRST, WIDTH_LINE_SECOND };
	float *line = stream->width_lines;
	int stage;

	for (stage = 0; stage < 2; stage++)
	{
		unsigned long at = stream->width_at[stage];
		float delayed = line[at], w = flush_denormal(sample + WIDTH_ALLPASS_GAIN * delayed);

		line[at] = w;
		stream->width_at[stage] = (at + 1) % lengths[stage];
		sample = delayed - WIDTH_ALLPASS_GAIN * w;
		line += lengths[stage];
	}
	return sample;
}

/* a spread voice's channels' angle either side of its place (radians) at
distance: at most STEREO_SPREAD_MAXIMUM_ANGLE, the whole of it at the head
(no divide by its distance there) */
static float stereo_spread_angle(const struct sdl_stream *stream, float distance)
{
	float angle;

	if (distance < 1.0e-4f)
		return STEREO_SPREAD_MAXIMUM_ANGLE;
	if (mono_width_on(stream))
		angle = atanf(stream->acoustic.width / (2.0f * distance));
	else
		angle = atanf(stereo_spread * stream->minimum_distance / (2.0f * distance));
	return angle < STEREO_SPREAD_MAXIMUM_ANGLE ? angle : STEREO_SPREAD_MAXIMUM_ANGLE;
}

/* a spread voice's channel's place (side: -1 its left, 1 its right) from
the voice's, *right, *up and *ahead of the listener at distance, angle from
it; its distance, at least HRTF_NEAR */
static float stereo_spread_place(float side, float angle, float distance, float *right, float *up, float *ahead)
{
	float x = *right, y = *up, z = *ahead, length, horizontal, turn_x = 1.0f, turn_z = 0.0f;
	float c = cosf(angle), s = side * sinf(angle), radius = distance > HRTF_NEAR ? distance : HRTF_NEAR;

	if (distance < HRTF_NEAR)
		z += HRTF_NEAR - distance;
	length = sqrtf(x * x + y * y + z * z);
	if (length > 1.0e-6f)
	{
		x /= length;
		y /= length;
		z /= length;
	}
	else
	{
		x = y = 0.0f;
		z = 1.0f;
	}
	/* (the way round the listener's up, to the right) */
	horizontal = sqrtf(x * x + z * z);
	if (horizontal > 1.0e-6f)
	{
		turn_x = z / horizontal;
		turn_z = -x / horizontal;
	}
	*right = radius * (c * x + s * turn_x);
	*up = radius * c * y;
	*ahead = radius * (c * z + s * turn_z);
	return radius;
}

/* a spread voice's right channel's gains (voice_gains_spread; its left's
are the voice's own): to the left and right through the pan, of the front
and back pairs, and its way through the HRTF. on: the voice is spread */
struct spread_gains
{
	BOOL on;
	float left, right, pair[MAXIMUM_OUTPUT_CHANNELS];
	struct hrtf_parameters hrtf;
};

/* the gains of a 3D voice (or a spread voice's channel) right, up and ahead
of the listener at distance to the left and right (the pan's), the gains of
the front and back pairs (surround_split), and through the HRTF (hrtf_on:
chosen, or crossfading from it), its gain to each ear and its way there
(hrtf_out), at the distance rolloff's attenuation; a spread voice's channel
(spread) is not centred near the head (stereo_spread_place keeps it steady) */
static void spatialize_at(const struct sdl_stream *stream, float side, float up, float ahead, float distance,
	float attenuation, BOOL spread, float *left, float *right, float *pair, BOOL *hrtf_on,
	struct hrtf_parameters *hrtf_out)
{
	float pan;

	/* equal power pan; close sources and sources straight ahead or behind
	stay centred, and neither ear drops below a quarter */
	{
		float horizontal = sqrtf(side * side + ahead * ahead);
		float angle;

		pan = horizontal > 1.0e-4f ? side / horizontal : 0.0f;
		if (!spread && distance < stream->minimum_distance && stream->minimum_distance > 0.0f)
			pan *= distance / stream->minimum_distance;
		pan *= 0.75f;
		angle = (pan + 1.0f) * 0.25f * 3.14159265f;
		*left = cosf(angle) * 1.41421356f * 0.70710678f;
		*right = sinf(angle) * 1.41421356f * 0.70710678f;
	}
	/* and through the HRTF, each ear at the pan's gain in the middle (-3
	dB), the head's filters doing the rest (a stereo voice's channels mixed
	to one first, or spread, each its own way: mix_voice) */
	if (speaker_panned)
		speaker_pan(side, up, ahead, speaker_near_spread(stream, distance, spread), pair);
	else
		surround_split(side, up, ahead, pair);
	*hrtf_on = hrtf_enabled || stream->hrtf_mix > 0.0f;
	if (*hrtf_on)
	{
		/* (on 5.1 a sound behind as the direction mirrored ahead; S6: on
		headphones within a meter, each ear its own way) */
		if (near_field_on && output_channels == 2 && listener.distance_factor > 0.0f &&
			distance * listener.distance_factor < NEAR_FIELD_FAR)
			hrtf_place_near(side, up, ahead, distance, distance * listener.distance_factor, hrtf_out);
		else
			hrtf_place(side, up, output_channels == 6 ? fabsf(ahead) : ahead, distance,
				output_channels == 6 && ahead < 0.0f, hrtf_out);
		hrtf_out->gain = 0.70710678f * attenuation * gain_from_millibels(stream->direct);
		hrtf_out->pair[0] = pair[0];
		hrtf_out->pair[1] = pair[1];
	}
	*left *= attenuation * gain_from_millibels(stream->direct);
	*right *= attenuation * gain_from_millibels(stream->direct);
}

/* the gains of a 3D voice to the left and right (the pan's), the gains of
the front and back pairs of speakers (surround_split) and the distance
rolloff's attenuation (distance_gain); through the HRTF (hrtf_on: chosen,
or crossfading from it), its gain to each ear and its way there (hrtf_out);
a spread voice's (stereo_spread_on, given second) its left channel's, and
its right channel's in second */
static void spatialize(const struct sdl_stream *stream, float *left, float *right, float *pair,
	float *distance_gain, BOOL *hrtf_on, struct hrtf_parameters *hrtf_out, struct spread_gains *second)
{
	float offset[3], right_axis[3], distance, attenuation, side, ahead, up;
	int axis;

	if (stream->mode == DS3DMODE_HEADRELATIVE)
	{
		for (axis = 0; axis < 3; axis++)
			offset[axis] = stream->position[axis];
		side = offset[0];
		up = offset[1];
		ahead = offset[2];
	}
	else
	{
		/* (audio.propagation "enhanced": from where its path arrives) */
		const float *position = stream->acoustic.on ? stream->acoustic.position : stream->position;

		for (axis = 0; axis < 3; axis++)
			offset[axis] = position[axis] - listener.position[axis];
		/* left-handed: right = top x front */
		right_axis[0] = listener.top[1] * listener.front[2] - listener.top[2] * listener.front[1];
		right_axis[1] = listener.top[2] * listener.front[0] - listener.top[0] * listener.front[2];
		right_axis[2] = listener.top[0] * listener.front[1] - listener.top[1] * listener.front[0];
		side = dot3(offset, right_axis);
		up = dot3(offset, listener.top);
		ahead = dot3(offset, listener.front);
	}
	/* in the game's units, those of the minimum and maximum distances: the
	distance factor turns units into meters for Doppler, and scaling by it
	here put every 3D sound 3 times as far away, up to 10 dB quieter */
	distance = sqrtf(dot3(offset, offset));
	/* (a stereo voice in the world, a 2D stream, has the same rolloff in its
	volume already: the game fades it by its minimum distance over its
	distance, sound_manager.c update_channels) */
	attenuation = stream->has_3d ? distance_attenuation(stream, distance, listener.rolloff_factor) : 1.0f;
	*distance_gain = attenuation;
	if (second && second->on)
	{
		/* (the stereo spread: each channel from its own place) */
		float angle = stereo_spread_angle(stream, distance), second_side = side, second_up = up;
		float second_ahead = ahead, second_distance;

		second_distance = stereo_spread_place(1.0f, angle, distance, &second_side, &second_up, &second_ahead);
		spatialize_at(stream, second_side, second_up, second_ahead, second_distance, attenuation, TRUE,
			&second->left, &second->right, second->pair, hrtf_on, &second->hrtf);
		distance = stereo_spread_place(-1.0f, angle, distance, &side, &up, &ahead);
	}
	spatialize_at(stream, side, up, ahead, distance, attenuation, second && second->on, left, right, pair, hrtf_on,
		hrtf_out);
}

/* the voice's gains to the left and right, and to the reverb (only 3D voices
send to it, as their I3DL2 mix bin did on the Xbox), with the coefficients of
the low passes of its direct path (3D voices: obstruction and occlusion
muffle it) and of the send; a 3D voice's gains of the front and back pairs
of speakers (pair: surround_split; others 1 and 0); a 3D voice through the
HRTF (hrtf_on) has its way to each ear too (hrtf_out) */
static void voice_gains_spread(const struct sdl_stream *stream, float *left, float *right, float *pair, float *room,
	float *direct_lowpass, float *room_lowpass, BOOL *hrtf_on, struct hrtf_parameters *hrtf_out,
	struct spread_gains *second)
{
	float level_3d = -1.0f, level_direct = -1.0f;

	/* (a spread voice: its right channel's too, second; its left's are the
	voice's) */
	if (second)
	{
		memset(second, 0, sizeof(*second));
		second->on = voice_in_world(stream) && (stereo_spread_on(stream) || mono_width_on(stream));
	}
	pair[0] = 1.0f;
	pair[1] = 0.0f;
	*room = 0.0f;
	*direct_lowpass = 0.0f;
	*room_lowpass = 0.0f;
	*hrtf_on = FALSE;
	if (voice_in_world(stream))
	{
		float distance_gain, cosine = frequency_cosine(environment.flHFReference);

		spatialize(stream, left, right, pair, &distance_gain, hrtf_on, hrtf_out, second);
		level_3d = VOICE_LEVEL_3D * distance_gain * stream->volume;
		level_direct = level_3d * gain_from_millibels(stream->direct);
		if (stream->direct_hf < stream->direct)
			*direct_lowpass = lowpass_coefficient(gain_from_millibels(stream->direct_hf - stream->direct), cosine);
		/* Upgrade #5: bypass the redundant 2001 Xbox I3DL2 reverb send when
		the voice is marked late_only or handled by the 16-line FDN */
		if (reverb_enabled && !(stream->acoustic.on &&
			(stream->acoustic.late_only || (stream->acoustic.late_area > 0.0f && stream->acoustic.late_decay > 0.0f))))
		{
			LONG level = environment.lRoom + stream->room;
			LONG high_level = environment.lRoom + environment.lRoomHF + stream->room_hf;

			/* VOICE_LEVEL_3D times the room level and the direct path's
			distance rolloff, whatever the room rolloff: recorded on an
			Xbox (issue 792's eighth run), the cave's reverb of a noise
			burst 0.5 to 20 m away (minimum distance 1 m) is 6.0 dB over
			its room level and rolloff to within 0.1 dB, at room levels of
			-20, -10 and 0 dB and the source's own -10 alike, and a room
			rolloff factor of 1 leaves it as it was. (#790's cap at the
			rolloff, fitted at 2 and 10 m, was 4 dB loud from 3 m and 6
			dB quiet within 1 m) */
			*room = VOICE_LEVEL_3D * gain_from_millibels(level) * distance_gain;
			if (*room > 0.0f && high_level < level)
				*room_lowpass = lowpass_coefficient(gain_from_millibels(high_level - level), cosine);
		}
	}
	else
	{
		*left = stream->mix_left;
		*right = stream->mix_right;
	}
	/* (the Xbox's quietest levels before audio.volume, which it did not
	have: voice_level) */
	if (level_3d < 0.0f)
	{
		*left = voice_level(*left * stream->volume) * master_volume;
		*right = voice_level(*right * stream->volume) * master_volume;
		*room = voice_level(*room * stream->volume) * master_volume;
	}
	else
	{
		/* a 3D voice's are those of its volume and distance rolloff
		together, at VOICE_LEVEL_3D times, its other gains after them:
		recorded on an Xbox (issue 714's seventh run), a voice 10 m away
		(-20 dB of rolloff, -23 with the pan's) stepped down from -20 dB
		played as a 2D voice 14 dB quieter would, its direct path and its
		reverb alike: exact to -30 dB, -40 at -42.8, -42 at -52.1, silent
		from -44 (its whole level's would be silent from -34). Its direct
		path's are of its direct level too (obstruction and occlusion
		with it), its reverb's not: recorded again (issue 792's eighth
		run), voices 0.5 to 40 m away, ahead, to the right and at 45
		degrees, went silent where this says to within a dB, each ear at
		the same step (the pan after it), and a voice 10 m away with a
		direct level of -10 dB, or obstructed by -10 dB, 10 dB sooner,
		its reverb where the voice's without it went. The HRTF's gain
		too: without it every mono 3D voice on headphones played at full
		volume, whatever audio.volume, audio.effects_volume and the
		game's own gain said, and only the 2D voices followed them */
		float scale = level_direct > 0.0f ?
			voice_level(level_direct) / level_direct * stream->volume * master_volume : 0.0f;
		float room_scale = level_3d > 0.0f ? voice_level(level_3d) / level_3d * stream->volume * master_volume : 0.0f;

		*left *= scale;
		*right *= scale;
		*room *= room_scale;
		if (*hrtf_on)
			hrtf_out->gain *= scale;
		if (second && second->on)
		{
			second->left *= scale;
			second->right *= scale;
			if (*hrtf_on)
				second->hrtf.gain *= scale;
		}
	}
}

/* (a voice's gains, its one channel's or a spread voice's left's:
voice_gains_spread) */
static void voice_gains(const struct sdl_stream *stream, float *left, float *right, float *pair, float *room,
	float *direct_lowpass, float *room_lowpass, BOOL *hrtf_on, struct hrtf_parameters *hrtf_out)
{
	voice_gains_spread(stream, left, right, pair, room, direct_lowpass, room_lowpass, hrtf_on, hrtf_out, NULL);
}

/* on 5.1, a voice's gains from each source channel to each speaker (the
direct path's; its room send and low passes are voice_gains'):
	- a 3D voice's left and right gains (voice_gains: the pan's, with its
	  volume) on the front pair and the back pair, at their gains (pair,
	  surround_split), from its one channel (a stereo voice's mixed to one,
	  voice_in_world; a spread voice's right channel from its own place,
	  mix_voice); through the HRTF, its way to each ear (hrtf_process)
	  instead, crossfaded with these as the choice changes;
	- a 2D voice goes by its mix bins. */
static void voice_surround_gains(const struct sdl_stream *stream, float left, float right, const float *pair,
	float gains[2][MAXIMUM_OUTPUT_CHANNELS])
{
	unsigned long speaker;

	memset(gains, 0, 2 * sizeof(gains[0]));
	if (voice_in_world(stream))
	{
		/* (panned: the pan's level, its power, from each speaker by
		speaker_pan's gains in pair) */
		if (speaker_panned)
		{
			float level = sqrtf(left * left + right * right);

			for (speaker = 0; speaker < MAXIMUM_OUTPUT_CHANNELS; speaker++)
				gains[0][speaker] = level * pair[speaker];
			return;
		}
		gains[0][0] = left * pair[0];
		gains[0][4] = left * pair[1];
		gains[0][1] = right * pair[0];
		gains[0][5] = right * pair[1];
		return;
	}
	memcpy(gains, stream->surround_bins, 2 * sizeof(gains[0]));
	if (stream->channels == 1)
		memset(gains[1], 0, sizeof(gains[1]));
	/* (voice_level, as voice_gains) */
	for (speaker = 0; speaker < MAXIMUM_OUTPUT_CHANNELS; speaker++)
	{
		gains[0][speaker] = voice_level(gains[0][speaker] * stream->volume) * master_volume;
		gains[1][speaker] = voice_level(gains[1][speaker] * stream->volume) * master_volume;
	}
	/* (on 7.1 the Xbox's 5.1 bins each from its own direction) */
	if (output_channels == 8)
	{
		float bins[2][MAXIMUM_OUTPUT_CHANNELS];

		memcpy(bins, gains, sizeof(bins));
		memset(gains, 0, 2 * sizeof(gains[0]));
		speaker_bed_add(gains[0], bins[0]);
		speaker_bed_add(gains[1], bins[1]);
	}
}

/* ---------- resampling

Each voice is resampled to the output rate by band-limited interpolation (J.
O. Smith's): an output sample is the source frames around its moment, each
weighted by a windowed sinc low pass centred there. The low pass keeps
RESAMPLER_CUTOFF of the source's band (a 22 kHz voice is 0.5 dB down at 10
kHz) and takes the images of it out (80 dB down), but for those of its last
few hundred hertz, which lie beside them, about 20 dB down. Linear
interpolation, which the mixer did before, left the images only 8 to 20 dB
down, a gritty haze above 11 kHz over every 22 kHz voice. A voice
played faster than the output rate takes its frames (a step over 1) gets the
low pass narrowed to match, up to RESAMPLER_MAXIMUM_STRETCH times, so it
does not alias. The frames come from the voice's packets in turn, so the low
pass reads straight across a packet's end into the next. */

/* the low pass's one side, RESAMPLER_TABLE_STEPS values a source frame */
static float resampler_table[RESAMPLER_ZERO_CROSSINGS * RESAMPLER_TABLE_STEPS + 2];
/* the same low pass as the weights of a voice's taps 1 - RESAMPLER_ZERO_CROSSINGS
to RESAMPLER_ZERO_CROSSINGS, at each of RESAMPLER_TABLE_STEPS phases between two
source frames (and one row more, for the last's blend): a voice at the output
rate or slower blends two rows by its phase, which is what the table gave tap
by tap, a third of the work. resampler_deltas holds each row's step to the
next, so the blend is a multiply and an add a tap */
#define RESAMPLER_TAPS (2 * RESAMPLER_ZERO_CROSSINGS)
static float resampler_phases[RESAMPLER_TABLE_STEPS + 1][RESAMPLER_TAPS] RESAMPLER_ALIGNED;
static float resampler_deltas[RESAMPLER_TABLE_STEPS][RESAMPLER_TAPS] RESAMPLER_ALIGNED;
/* the Xbox's resampler, as a voice's reverb send hears it: a sinc low pass at
the source's own Nyquist rate, Hann windowed to SEND_ZERO_CROSSINGS frames
each side (six taps), and never narrowed for a voice played faster than the
output rate, so that it lets through about half of the source's top few
kilohertz's images (-6 dB at the source's Nyquist rate) and aliases what a
voice pitched up has above the output's. The reverb takes every other frame
of the send unfiltered (reverb_process), which folds the send's top octave
onto its bottom one: so a 44.1 kHz voice's images at 22 to 24 kHz are the
reverb's low end. Recorded on an Xbox (OpenH1 issue 714, its sixth run:
clicks and noise in the cave at 22.05, 44.1 and 48 kHz, at pitches 0.75 to
1.5), a 44.1 kHz click's reverberation is 3.6 dB louder below 1 kHz at pitch
1 than through the mixer's resampler, 6 dB pitched up 1.5 times, and a 48
kHz one's 1 dB at 0.75; this low pass gives each within 0.5 dB (a width of
three frames each side fits best, of two to eight, and a cutoff at the
source's Nyquist rate, of 0.9 to 1.1 of it). At a phase of 0 it is the
frames themselves, so a voice at the output's rate sends its frames as they
are, as the Xbox's did. The direct path has a longer one (direct_phases). A row
a phase, and its step to the next, as resampler_phases and resampler_deltas */
static float send_phases[RESAMPLER_TABLE_STEPS + 1][SEND_TAPS] RESAMPLER_ALIGNED;
static float send_deltas[RESAMPLER_TABLE_STEPS][SEND_TAPS] RESAMPLER_ALIGNED;

/* the Xbox's resampler on a voice's direct path, audio.resampler's "xbox"
(the default): a low pass at the source's Nyquist rate, never narrowed, over
four source frames each side, as recorded on an Xbox (OpenH1 issue 792, its
eighth run: two trains of sixteen one-sample clicks at 22.05 kHz, pitched 1
and 0.9, each click on another phase, the clicks' frames laid on one time
line by the rate the Xbox played them at). In each source frame from the
center it is a polynomial of the distance into the frame, as here: these
play the recordings back to within -70 dB, with corners at the whole frames,
where the best smooth low pass's is -35 dB. With it the Xbox's 22.05 kHz
voices are played as the Xbox played them: the passband (-2.2 dB at 0.4 of
the source's rate, -6.9 at 0.5; the Kaiser windowed sinc fitted before, -1.9
and -6.0), the images a 4 kHz tone leaves at 0.82, 1.18 and 1.82 of the
source's rate (-63, -71 and -79 dB: the sinc's -70, -99, -101) and the low
pass's lobe from 1.3 to 1.6 of it, at -33 dB, which comes down to the
output's 13 to 19 kHz (issue 714's seventh run: a 22.05 kHz click's images
above 16 kHz, 9 to 40 dB over any smooth low pass's). It is the
coefficients, not their phases: tables of 16 to 64 phases, unblended, fit
the clicks worse than one blended. The Xbox's step a frame is rounded too
(22050 Hz played at 22042.97, 17640 at 17636.72, 24000 and 12000 exactly),
by under 0.6 cents, which is not copied. A row a frame from the center, its
coefficients from the constant up */
static const double direct_kernel[DIRECT_ZERO_CROSSINGS][DIRECT_KERNEL_ORDER + 1] =
{
	{ 1.0007795, -0.2495059, -1.3652166, 0.3404684, 0.4084059, -0.1349805 },
	{ -0.0001219, -0.6004896, 0.7474932, 0.0843083, -0.3094547, 0.0781494 },
	{ -0.0001317, 0.1000168, -0.0728184, -0.1081077, 0.1009553, -0.0199766 },
	{ -0.0001926, -0.0076839, -0.0064829, 0.0419929, -0.0412200, 0.0134312 },
};
/* direct_kernel as a table of phases: a row a phase, and its step to the
next, as resampler_phases */
static float direct_phases[RESAMPLER_TABLE_STEPS + 1][DIRECT_TAPS] RESAMPLER_ALIGNED;
static float direct_deltas[RESAMPLER_TABLE_STEPS][DIRECT_TAPS] RESAMPLER_ALIGNED;

/* how a voice's frames are converted to the output's rate: the Xbox's low
pass (send_phases), the mixer's windowed sinc low pass, or between the two
frames either side (linear: it lets more of the images above the source's
rate through, which some hear as brighter) */
enum resampler_mode
{
	RESAMPLER_XBOX,
	RESAMPLER_SINC,
	RESAMPLER_LINEAR
};
/* audio.resampler */
static enum resampler_mode resampler_mode = RESAMPLER_XBOX;

/* audio.resampler's mode: the Xbox's for any value but "sinc" and "linear" */
static enum resampler_mode resampler_mode_read(void)
{
	const char *setting = config_string("audio.resampler");

	if (setting && !strcmp(setting, "sinc"))
		return RESAMPLER_SINC;
	return setting && !strcmp(setting, "linear") ? RESAMPLER_LINEAR : RESAMPLER_XBOX;
}

static double bessel_i0(double x)
{
	double sum = 1.0, term = 1.0;
	int k;

	for (k = 1; k < 64 && term > 1.0e-12 * sum; k++)
	{
		term *= (x / (2.0 * k)) * (x / (2.0 * k));
		sum += term;
	}
	return sum;
}

static void resampler_initialize(void)
{
	unsigned long index;

	for (index = 0; index <= RESAMPLER_ZERO_CROSSINGS * RESAMPLER_TABLE_STEPS; index++)
	{
		double distance = (double)index / RESAMPLER_TABLE_STEPS;
		double edge = distance / RESAMPLER_ZERO_CROSSINGS;
		double angle = 3.14159265358979 * RESAMPLER_CUTOFF * distance;
		double sinc = index ? sin(angle) / angle : 1.0;
		double window = bessel_i0(RESAMPLER_KAISER_BETA * sqrt(1.0 - edge * edge)) / bessel_i0(RESAMPLER_KAISER_BETA);

		resampler_table[index] = (float)(RESAMPLER_CUTOFF * sinc * window);
	}
	resampler_table[RESAMPLER_ZERO_CROSSINGS * RESAMPLER_TABLE_STEPS + 1] = 0.0f;
}

/* the low pass, distance source frames from its centre times
RESAMPLER_TABLE_STEPS */
static float resampler_weight(float distance)
{
	unsigned long index = (unsigned long)distance;
	float fraction;

	if (index >= RESAMPLER_ZERO_CROSSINGS * RESAMPLER_TABLE_STEPS)
		return 0.0f;
	fraction = distance - (float)index;
	return resampler_table[index] + (resampler_table[index + 1] - resampler_table[index]) * fraction;
}

static void resampler_phases_initialize(void)
{
	unsigned long phase, tap;

	for (phase = 0; phase <= RESAMPLER_TABLE_STEPS; phase++)
	{
		for (tap = 0; tap < 2 * RESAMPLER_ZERO_CROSSINGS; tap++)
		{
			float distance = fabsf((float)((long)tap + 1 - RESAMPLER_ZERO_CROSSINGS) -
				(float)phase / RESAMPLER_TABLE_STEPS);

			resampler_phases[phase][tap] = resampler_weight(distance * RESAMPLER_TABLE_STEPS);
		}
	}
	for (phase = 0; phase < RESAMPLER_TABLE_STEPS; phase++)
	{
		for (tap = 0; tap < RESAMPLER_TAPS; tap++)
			resampler_deltas[phase][tap] = resampler_phases[phase + 1][tap] - resampler_phases[phase][tap];
	}
	for (phase = 0; phase < RESAMPLER_TABLE_STEPS + 1; phase++)
	{
		for (tap = 0; tap < SEND_TAPS; tap++)
		{
			double distance = (double)((long)tap + 1 - SEND_ZERO_CROSSINGS) - (double)phase / RESAMPLER_TABLE_STEPS;
			double angle = 3.14159265358979 * distance;

			/* (on a frame, exactly it, and 0 at the others) */
			if (phase % RESAMPLER_TABLE_STEPS == 0)
				send_phases[phase][tap] = distance == 0.0 ? 1.0f : 0.0f;
			else if (fabs(distance) >= SEND_ZERO_CROSSINGS)
				send_phases[phase][tap] = 0.0f;
			else
			{
				send_phases[phase][tap] = (float)(sin(angle) / angle *
					(0.5 + 0.5 * cos(angle / SEND_ZERO_CROSSINGS)));
			}
		}
	}
	for (phase = 0; phase < RESAMPLER_TABLE_STEPS; phase++)
	{
		for (tap = 0; tap < SEND_TAPS; tap++)
			send_deltas[phase][tap] = send_phases[phase + 1][tap] - send_phases[phase][tap];
	}
	for (phase = 0; phase < RESAMPLER_TABLE_STEPS + 1; phase++)
	{
		for (tap = 0; tap < DIRECT_TAPS; tap++)
		{
			double distance = fabs((double)((long)tap + 1 - DIRECT_ZERO_CROSSINGS) -
				(double)phase / RESAMPLER_TABLE_STEPS);
			unsigned long frame = (unsigned long)distance;

			/* (on a frame, exactly it, and 0 at the others) */
			if (phase % RESAMPLER_TABLE_STEPS == 0)
				direct_phases[phase][tap] = distance == 0.0 ? 1.0f : 0.0f;
			else if (frame >= DIRECT_ZERO_CROSSINGS)
				direct_phases[phase][tap] = 0.0f;
			else
			{
				double into = distance - (double)frame, weight = 0.0;
				int power;

				for (power = DIRECT_KERNEL_ORDER; power >= 0; power--)
					weight = weight * into + direct_kernel[frame][power];
				direct_phases[phase][tap] = (float)weight;
			}
		}
	}
	for (phase = 0; phase < RESAMPLER_TABLE_STEPS; phase++)
	{
		for (tap = 0; tap < DIRECT_TAPS; tap++)
			direct_deltas[phase][tap] = direct_phases[phase + 1][tap] - direct_phases[phase][tap];
	}
}

/* The low pass over a voice's frames, the sum of each frame times its weight:
four taps at a time where the compiler has vectors (SSE, NEON), summed in four
lanes, then the lanes together. Only the order of the additions differs from
tap by tap, a difference of the order of float's rounding (-115 dB or less);
RESAMPLER_SCALAR adds them tap by tap (tools/harness/tests/test_mixer.py). */
#if (defined(__GNUC__) || defined(__clang__)) && !defined(RESAMPLER_SCALAR)
typedef float resampler_vector __attribute__((vector_size(16)));
typedef float resampler_unaligned_vector __attribute__((vector_size(16), aligned(4)));
/* (each row of the phase tables whole vectors, aligned) */
typedef char resampler_taps_in_fours[RESAMPLER_TAPS % 4 ? -1 : 1];
#define RESAMPLER_LANES 4
#else
#define RESAMPLER_LANES 1
#endif

/* frames[0, RESAMPLER_TAPS) weighted by the phase table's row blended blend of
the way to the next */
static float resampler_dot(const float *frames, const float *weights, const float *deltas, float blend)
{
#if RESAMPLER_LANES == 4
#if DSP_HAVE_AVX2
	if (dsp_cpu_has_avx2())
		return dsp_resampler_dot_avx2(frames, weights, deltas, blend, RESAMPLER_TAPS);
#endif
	{
		resampler_vector sum = { 0.0f, 0.0f, 0.0f, 0.0f }, blends = { blend, blend, blend, blend };
		int tap;

		for (tap = 0; tap < RESAMPLER_TAPS; tap += 4)
		{
			resampler_vector weight = *(const resampler_vector *)(weights + tap) +
				*(const resampler_vector *)(deltas + tap) * blends;

			sum += *(const resampler_unaligned_vector *)(frames + tap) * weight;
		}
		return (sum[0] + sum[1]) + (sum[2] + sum[3]);
	}
#else
	float sum = 0.0f;
	int tap;

	for (tap = 0; tap < RESAMPLER_TAPS; tap++)
		sum += frames[tap] * (weights[tap] + deltas[tap] * blend);
	return sum;
#endif
}

/* frames[0, DIRECT_TAPS) weighted by a row of direct_phases, as resampler_dot */
static float direct_dot(const float *frames, const float *weights, const float *deltas, float blend)
{
#if RESAMPLER_LANES == 4
	resampler_vector blends = { blend, blend, blend, blend };
	resampler_vector w0 = *(const resampler_vector *)(weights) + *(const resampler_vector *)(deltas) * blends;
	resampler_vector w1 = *(const resampler_vector *)(weights + 4) + *(const resampler_vector *)(deltas + 4) * blends;
	resampler_vector sum = *(const resampler_unaligned_vector *)(frames) * w0 +
		*(const resampler_unaligned_vector *)(frames + 4) * w1;

	return (sum[0] + sum[1]) + (sum[2] + sum[3]);
#else
	float sum = 0.0f;
	int tap;

	for (tap = 0; tap < DIRECT_TAPS; tap++)
		sum += frames[tap] * (weights[tap] + deltas[tap] * blend);
	return sum;
#endif
}

/* resampler_dot of two channels' frames, with the same weights */
static void resampler_dot2(const float *left_frames, const float *right_frames, const float *weights,
	const float *deltas, float blend, float *left, float *right)
{
#if RESAMPLER_LANES == 4
#if DSP_HAVE_AVX2
	if (dsp_cpu_has_avx2())
	{
		dsp_resampler_dot2_avx2(left_frames, right_frames, weights, deltas, blend, RESAMPLER_TAPS, left, right);
		return;
	}
#endif
	{
		resampler_vector left_sum = { 0.0f, 0.0f, 0.0f, 0.0f }, right_sum = left_sum;
		resampler_vector blends = { blend, blend, blend, blend };
		int tap;

		for (tap = 0; tap < RESAMPLER_TAPS; tap += 4)
		{
			resampler_vector weight = *(const resampler_vector *)(weights + tap) +
				*(const resampler_vector *)(deltas + tap) * blends;

			left_sum += *(const resampler_unaligned_vector *)(left_frames + tap) * weight;
			right_sum += *(const resampler_unaligned_vector *)(right_frames + tap) * weight;
		}
		*left = (left_sum[0] + left_sum[1]) + (left_sum[2] + left_sum[3]);
		*right = (right_sum[0] + right_sum[1]) + (right_sum[2] + right_sum[3]);
	}
#else
	*left = resampler_dot(left_frames, weights, deltas, blend);
	*right = resampler_dot(right_frames, weights, deltas, blend);
#endif
}

/* the voice's frame at its phase, its channels' middle, through the Xbox's
resampler (send_phases), for the reverb's send: as resampler_dot, over
SEND_TAPS */
static float send_frame(const struct sdl_stream *stream)
{
	double position = stream->phase * RESAMPLER_TABLE_STEPS;
	unsigned long row = (unsigned long)position;
	float blend = (float)(position - (double)row);
	unsigned long first = (stream->center + 1 - SEND_ZERO_CROSSINGS) % RESAMPLER_HISTORY;
	const float *left = stream->history[0] + first, *right = stream->history[1] + first;
	const float *weights = send_phases[row], *deltas = send_deltas[row];
	int tap;
#if RESAMPLER_LANES == 4
	resampler_vector sum = { 0.0f, 0.0f, 0.0f, 0.0f }, blends = { blend, blend, blend, blend };

	for (tap = 0; tap < SEND_TAPS; tap += 4)
	{
		resampler_vector weight = *(const resampler_vector *)(weights + tap) +
			*(const resampler_vector *)(deltas + tap) * blends;
		resampler_vector frames = *(const resampler_unaligned_vector *)(left + tap);

		if (stream->channels == 2)
			frames = (frames + *(const resampler_unaligned_vector *)(right + tap)) * 0.5f;
		sum += frames * weight;
	}
	return (sum[0] + sum[1]) + (sum[2] + sum[3]);
#else
	float sum = 0.0f;

	for (tap = 0; tap < SEND_TAPS; tap++)
	{
		float frame = stream->channels == 2 ? 0.5f * (left[tap] + right[tap]) : left[tap];

		sum += frame * (weights[tap] + deltas[tap] * blend);
	}
	return sum;
#endif
}

/* a voice starting (over): silence before its first frame, which the output
starts at */
static void resampler_reset(struct sdl_stream *stream)
{
	memset(stream->history, 0, sizeof(stream->history));
	stream->history_count = RESAMPLER_ZERO_CROSSINGS * RESAMPLER_MAXIMUM_STRETCH;
	stream->center = stream->history_count;
	stream->phase = 0.0;
	stream->silence = 0;
	stream->arrival_pending = TRUE;
	stream->arrival_wait = 0;
	stream->current_ground = 0.0f;
	memset(stream->ground_state, 0, sizeof(stream->ground_state));
}

/* how much the low pass is narrowed for a voice taking frames step at a time:
for one faster than the output rate, to keep what it takes above the output's
band out (up to RESAMPLER_MAXIMUM_STRETCH times). The Xbox's and the linear
resamplers are never narrowed, but the frames taken ahead (and so when a
packet is finished, and a voice run dry stops) follow it: theirs stays at
RESAMPLER_UNNARROWED_STRETCH, as it always was */
#define RESAMPLER_UNNARROWED_STRETCH 2
static float resampler_scale(double step)
{
	double most = resampler_mode == RESAMPLER_SINC ? RESAMPLER_MAXIMUM_STRETCH : RESAMPLER_UNNARROWED_STRETCH;

	return step > 1.0 ? (float)(1.0 / (step < most ? step : most)) : 1.0f;
}

static float packet_sample(const struct voice_packet *packet, unsigned long frame, unsigned long channel,
	unsigned long channels)
{
	return packet->samples[frame * channels + channel] * (1.0f / 32768.0f);
}

/* the voice's next frame, finishing the packets it passes; FALSE once they
run out */
static BOOL take_frame(struct sdl_stream *stream, float *frame)
{
	for (;;)
	{
		struct voice_packet *packet = NULL;
		unsigned long position;

		for (position = 0; position < stream->mixing_count; position++)
		{
			struct voice_packet *candidate = &stream->mixing[(stream->mixing_head + position) % MAXIMUM_STREAM_PACKETS];

			if (!candidate->finished)
			{
				packet = candidate;
				break;
			}
		}
		if (!packet)
			return FALSE;
		if (stream->cursor < packet->frames)
		{
			frame[0] = packet_sample(packet, stream->cursor, 0, stream->channels);
			frame[1] = packet_sample(packet, stream->cursor, stream->channels - 1, stream->channels);
			stream->cursor++;
			return TRUE;
		}
		stream->cursor = 0;
		packet->finished = TRUE;
	}
}

/* whether the voice has a frame to take; the packets with none left are
marked finished on the way, as take_frame marks them */
static BOOL voice_has_frames(struct sdl_stream *stream)
{
	unsigned long position;

	for (position = 0; position < stream->mixing_count; position++)
	{
		struct voice_packet *packet = &stream->mixing[(stream->mixing_head + position) % MAXIMUM_STREAM_PACKETS];

		if (packet->finished)
			continue;
		if (stream->cursor < packet->frames)
			return TRUE;
		stream->cursor = 0;
		packet->finished = TRUE;
	}
	return FALSE;
}

/* ---------- a slow mix's parts

HALO_AUDIO_MIX_TIMES=<seconds> (host_sdl.c's mix times) also times the
parts of each mix here, and keeps those of any mix over
HALO_AUDIO_MIX_SLOW_MS (2 by default) for the game's thread to log
(DirectSoundDoWork): the voices' count and what of them was mixed, each part's
time, and the number of the device's request it answered (as host_sdl.c
counts them, which logs the mix's processor time and page faults by the same
number). Off, it costs a test of mix_profile_on a mix and one a voice.
HALO_AUDIO_MUTED=1 mixes as ever and plays silence (for measuring with the
device's own timing and nobody hearing it). */

enum
{
	_mix_part_hand_off,
	_mix_part_voices,
	_mix_part_hrtf,
	_mix_part_publish,
	_mix_part_buffers,
	_mix_part_reverb,
	_mix_part_chat,
	_mix_part_rest,
	_mix_part_put,
	_mix_part_callback,
	NUMBER_OF_MIX_PARTS
};

static const char *const mix_part_names[NUMBER_OF_MIX_PARTS] =
	{ "hand-off", "voices", "HRTF", "publish", "buffers", "reverb", "chat", "rest", "put", "callback's own" };

struct mix_profile
{
	unsigned long request;
	unsigned long frames;
	/* the voices listed, those mixed (not paused, with packets), through the
	HRTF, started over (their resampler reset), and turned all the way down */
	unsigned long voices, mixed, hrtf, started, silent;
	Uint64 total_ns;
	Uint64 parts_ns[NUMBER_OF_MIX_PARTS];
};

#define MIX_PROFILES_KEPT 64
static BOOL mix_profile_on;
static BOOL mix_muted;
static Uint64 mix_slow_ns;
/* (the mixer's thread) the mix being timed; the device's requests */
static struct mix_profile mix_profile;
static unsigned long mix_requests;
/* the slow ones, written by the mixer's thread and read by the game's */
static struct mix_profile mix_profiles[MIX_PROFILES_KEPT];
static volatile unsigned long mix_profiles_written, mix_profiles_read;
static unsigned long mix_profiles_lost;

static void mix_profile_initialize(void)
{
	const char *times = getenv("HALO_AUDIO_MIX_TIMES");
	const char *slow = getenv("HALO_AUDIO_MIX_SLOW_MS");
	const char *muted = getenv("HALO_AUDIO_MUTED");

	mix_profile_on = times && atof(times) > 0.0;
	mix_slow_ns = (Uint64)((slow && atof(slow) > 0.0 ? atof(slow) : 2.0) * 1.0e6);
	mix_muted = muted && muted[0] == '1';
	if (mix_profile_on)
		platform_log("sound: the parts of each mix over %.2f ms are logged", (double)mix_slow_ns / 1.0e6);
	if (mix_muted)
		platform_log("sound: muted (HALO_AUDIO_MUTED): mixed as ever, played as silence");
}

/* (the mixer's thread) the time since *at added to the part, and *at now */
static void mix_part_end(int part, Uint64 *at)
{
	Uint64 now = SDL_GetTicksNS();

	mix_profile.parts_ns[part] += now - *at;
	*at = now;
}

/* (the mixer's thread) a request begun: its mixes' parts from 0 */
static void mix_profile_begin(void)
{
	memset(&mix_profile, 0, sizeof(mix_profile));
	mix_profile.request = mix_requests;
}

/* (the mixer's thread) the request answered, begun at began: kept if it
was slow, what its mixes and putting the mix in did not take counted the
callback's own */
static void mix_profile_end(Uint64 began)
{
	unsigned long written = mix_profiles_written;
	Uint64 parts = 0;
	int part;

	mix_profile.total_ns = SDL_GetTicksNS() - began;
	if (mix_profile.total_ns < mix_slow_ns)
		return;
	for (part = 0; part < _mix_part_callback; part++)
		parts += mix_profile.parts_ns[part];
	mix_profile.parts_ns[_mix_part_callback] = mix_profile.total_ns > parts ? mix_profile.total_ns - parts : 0;
	if (written - __atomic_load_n(&mix_profiles_read, __ATOMIC_ACQUIRE) >= MIX_PROFILES_KEPT)
	{
		mix_profiles_lost++;
		return;
	}
	mix_profiles[written % MIX_PROFILES_KEPT] = mix_profile;
	__atomic_store_n(&mix_profiles_written, written + 1, __ATOMIC_RELEASE);
}

/* (the game's thread) the slow mixes kept, logged */
static void mix_profiles_log(void)
{
	unsigned long read = mix_profiles_read;

	while (read != __atomic_load_n(&mix_profiles_written, __ATOMIC_ACQUIRE))
	{
		const struct mix_profile *profile = &mix_profiles[read % MIX_PROFILES_KEPT];
		char parts[256];
		int length = 0, part;

		for (part = 0; part < NUMBER_OF_MIX_PARTS; part++)
		{
			length += snprintf(parts + length, sizeof(parts) - (size_t)length, "%s%s %.3f", part ? ", " : "",
				mix_part_names[part], (double)profile->parts_ns[part] / 1.0e6);
			if (length >= (int)sizeof(parts))
				break;
		}
		platform_log("sound: slow mix (request %lu): %.3f ms for %lu frames; %lu voices, %lu mixed (%lu through the "
			"HRTF, %lu started, %lu silent); %s ms%s", profile->request, (double)profile->total_ns / 1.0e6,
			profile->frames, profile->voices, profile->mixed, profile->hrtf, profile->started, profile->silent, parts,
			mix_profiles_lost ? " (some lost)" : "");
		read++;
		__atomic_store_n(&mix_profiles_read, read, __ATOMIC_RELEASE);
	}
}

/* ---------- mixing */

/* ---------- early reflections (audio.propagation "enhanced", S4)

A voice whose path carries reflections (voice_acoustic) keeps its mono
signal (echo), and each reflection reads it back its delay later, at its
gain, through a one-pole low pass for the wall's high band, onto six
fixed directions about the head (echo_bus: right, left, up, down, ahead,
behind), each direction turned into the head's own frame as the mix starts
(spatialize's orientation), so they turn with the head every mix. A
reflection is panned onto the directions by its positive parts along them
(scaled so they sum to one, not their squares: the six are fed the same
signal, and at the ears, low in the band, where the HRTF barely tells
the directions apart, they add as amplitudes, so a reflection from a
diagonal kept by its squares would be heard up to 4.8 dB too loud; one
from straight ahead is heard from there alone). The six are heard once a mix, after the reverb
(echo_decode), each through the HRTF as a 3D voice is (or panned, without
it): the cost is the voices' taps and six HRTF runs a mix, not six a
voice. A reflection whose delay changes (another wall, or the same one
further) is crossfaded over the mix from the old to the new, so nothing
clicks. None of it runs while no voice has reflections ("xbox" never gives
any: a voice's echo is never allocated). */

/* ---------- early reflections & late tails: 1st-Order Ambisonics (Upgrade #4B)

Early reflections (echo_mix), coupled room tails (coupled_run), and the
listener's room diffuse tail (room_run) are encoded into a 4-channel
1st-Order Ambisonics (FOA) soundfield (W, R, U, A: SN3D omni + right, up,
ahead dipoles), cutting bus memory and mix work by 33% over 6 cardinal axes
while providing rotationally uniform 3D spherical imaging with zero axis
pulling. In echo_decode:
  - Stereo + 64-tap FIR HRTF: 4 pre-summed 96-tap FOA-to-Binaural FIR
    kernels (foa_hrtf[4][2][96]) built from a symmetric 12-vertex icosahedron
    with max-rE weights (g_W = 1, g_XYZ = 1/sqrt(3)) and diffuse-field EQ
    (only 4 SIMD dual-ear FIR runs per mix).
  - Fallback (legacy 9-band HRTF): 8-vertex cube ((+/-1, +/-1, +/-1)/sqrt(3))
    max-rE decode through the 9-band HRTF.
  - Fallback (non-HRTF speakers: stereo / 5.1 / 7.1): direct 4 x output_channels
    speaker matrix decode. */

#define ECHO_FOA_CHANNELS 4
#define ECHO_SPEAKERS ECHO_FOA_CHANNELS
#define ECHO_CUBE_SPEAKERS 8
#define ECHO_ICO_VERTICES 12
/* (the high band left by the most absorbing wall, at the reference: the
signal dulled to it, a reflection's own a blend of it and the signal) */
#define ECHO_DULL_GAIN 0.25f

static float echo_bus[ECHO_FOA_CHANNELS][MIX_CHUNK_FRAMES];
/* (written by a voice this mix; and last mix, so that the HRTF's lines play
out) */
static BOOL echo_bus_used, echo_bus_was_used;
/* (the mix's reverb send, whose frames the bus's are: a voice mixed into
anything else, mix_cut's fade, has no reflections) */
static float *echo_send;
/* symmetric 12-vertex regular icosahedron (spherical 5-design) for FOA binaural */
static const float foa_ico_vertices[ECHO_ICO_VERTICES][3] = {
	{  0.0f,  0.52573111f,  0.85065081f }, {  0.0f, -0.52573111f,  0.85065081f },
	{  0.0f,  0.52573111f, -0.85065081f }, {  0.0f, -0.52573111f, -0.85065081f },
	{  0.52573111f,  0.85065081f,  0.0f }, { -0.52573111f,  0.85065081f,  0.0f },
	{  0.52573111f, -0.85065081f,  0.0f }, { -0.52573111f, -0.85065081f,  0.0f },
	{  0.85065081f,  0.0f,  0.52573111f }, {  0.85065081f,  0.0f, -0.52573111f },
	{ -0.85065081f,  0.0f,  0.52573111f }, { -0.85065081f,  0.0f, -0.52573111f },
};
/* 8-vertex cube ((+/-1, +/-1, +/-1)/sqrt(3)) for legacy 9-band HRTF & 5.1/7.1 matrix */
static const float foa_cube_directions[ECHO_CUBE_SPEAKERS][3] = {
	{  0.57735027f,  0.57735027f,  0.57735027f }, { -0.57735027f,  0.57735027f,  0.57735027f },
	{  0.57735027f, -0.57735027f,  0.57735027f }, { -0.57735027f, -0.57735027f,  0.57735027f },
	{  0.57735027f,  0.57735027f, -0.57735027f }, { -0.57735027f,  0.57735027f, -0.57735027f },
	{  0.57735027f, -0.57735027f, -0.57735027f }, { -0.57735027f, -0.57735027f, -0.57735027f },
};
/* pre-summed 96-tap FOA-to-Binaural FIR kernels (reversed taps) and histories */
static float foa_hrtf[ECHO_FOA_CHANNELS][2][FOA_HRTF_TAPS] RESAMPLER_ALIGNED;
static float foa_echo_hist[ECHO_FOA_CHANNELS][FOA_HRTF_TAPS - 1 + MIX_CHUNK_FRAMES];
static float foa_tail_hist[ECHO_FOA_CHANNELS][FOA_HRTF_TAPS - 1 + MIX_CHUNK_FRAMES];
static float foa_speaker_matrix[ECHO_FOA_CHANNELS][MAXIMUM_OUTPUT_CHANNELS];
static struct echo_speaker
{
	struct hrtf_parameters hrtf;
	float kept[2][HRTF_FRAMES], bands[HRTF_BANDS - 1][2];
	float left, right, pair[MAXIMUM_OUTPUT_CHANNELS];
} echo_speakers[ECHO_CUBE_SPEAKERS];
static unsigned long echo_placed_channels, echo_placed_fir_serial;
static BOOL echo_placed, echo_placed_hrtf, echo_placed_fir, echo_placed_diffuse_eq, echo_placed_elevation_cues, echo_placed_transaural;

/* inhouse (survey #14): the listener's room's tail on its own 4-channel FOA
bus, decoded at two ears and then its interaural coherence shaped by band to
a diffuse field's (1, 0.2, 0). Leave-out letter i: tail on echo_bus */
#define TAIL_BANDS 3
static const float tail_coherence[TAIL_BANDS] = { 1.0f, 0.2f, 0.0f };
static const float tail_crossovers[TAIL_BANDS - 1] = { 500.0f, 1100.0f };
static float tail_bus[ECHO_FOA_CHANNELS][MIX_CHUNK_FRAMES];
static BOOL tail_bus_used, tail_bus_was_used;
static struct echo_speaker tail_speakers[ECHO_CUBE_SPEAKERS];
static struct tail_ears
{
	float split[2][9]; /* (mid, side: the crossovers' states) */
	float power[2][TAIL_BANDS];
	float gain[2][TAIL_BANDS];
	float heard[2], level; /* (the power in and made, followed; the level that keeps it) */
	BOOL started;
} tail_ears;
static float tail_out[MIX_CHUNK_FRAMES * 2];

static int tail_coherence_off(void)
{
	static int off = -1;

	if (off < 0)
	{
		const char *letters = getenv("HALO_ACOUSTIC_OFF");

		off = letters && strchr(letters, 'i') ? 1 : 0;
	}
	return off;
}

/* (the mixer's thread) where the room's tail goes this mix */
static float (*tail_bus_for_room(void))[MIX_CHUNK_FRAMES]
{
	if (output_channels != 2 || tail_coherence_off())
	{
		echo_bus_used = TRUE;
		return echo_bus;
	}
	tail_bus_used = TRUE;
	return tail_bus;
}

static float tail_pole(float *state, float coefficient, float x)
{
	*state += coefficient * (x - *state);
	return *state;
}

/* (a signal's three bands, states 9) */
static void tail_split(float *state, const float *coefficient, float x, float *bands)
{
	float a, high;

	a = tail_pole(&state[0], coefficient[0], x);
	bands[0] = tail_pole(&state[1], coefficient[0], a);
	a = x - tail_pole(&state[2], coefficient[0], x);
	high = -(a - tail_pole(&state[3], coefficient[0], a));
	/* (the low band through the second crossover's all-pass) */
	bands[0] = 2.0f * tail_pole(&state[8], coefficient[1], bands[0]) - bands[0];
	a = tail_pole(&state[4], coefficient[1], high);
	bands[1] = tail_pole(&state[5], coefficient[1], a);
	a = high - tail_pole(&state[6], coefficient[1], high);
	bands[2] = -(a - tail_pole(&state[7], coefficient[1], a));
}

/* (the mixer's thread) out's two ears (frames, interleaved) made as alike
by band as a diffuse field's */
static void tail_ears_run(float *out, unsigned long frames)
{
	float coefficient[TAIL_BANDS - 1], follow = 1.0f - expf(-1.0f / (0.2f * OUTPUT_RATE));
	float from[2][TAIL_BANDS], to[2][TAIL_BANDS], level_from;
	unsigned long frame;
	int band, k;

	for (band = 0; band < TAIL_BANDS - 1; band++)
		coefficient[band] = 1.0f - expf(-6.28318531f * tail_crossovers[band] / OUTPUT_RATE);
	if (!tail_ears.started)
	{
		memset(&tail_ears, 0, sizeof(tail_ears));
		for (band = 0; band < TAIL_BANDS; band++)
			tail_ears.gain[0][band] = tail_ears.gain[1][band] = 1.0f;
		tail_ears.level = 1.0f;
		tail_ears.started = TRUE;
	}
	/* (this mix's gains from the powers so far, eased to from the last) */
	for (band = 0; band < TAIL_BANDS; band++)
	{
		float mid = tail_ears.power[0][band], side = tail_ears.power[1][band], total = mid + side;

		from[0][band] = tail_ears.gain[0][band];
		from[1][band] = tail_ears.gain[1][band];
		to[0][band] = from[0][band];
		to[1][band] = from[1][band];
		if (total > 1e-14f && mid > 1e-16f && side > 1e-16f)
		{
			to[0][band] = sqrtf(0.5f * (1.0f + tail_coherence[band]) * total / mid);
			to[1][band] = sqrtf(0.5f * (1.0f - tail_coherence[band]) * total / side);
			for (k = 0; k < 2; k++)
				to[k][band] = to[k][band] < 0.25f ? 0.25f : to[k][band] > 4.0f ? 4.0f : to[k][band];
		}
		tail_ears.gain[0][band] = to[0][band];
		tail_ears.gain[1][band] = to[1][band];
	}
	/* (its level: the power made as the power in, the bands' overlaps
	taken out) */
	level_from = tail_ears.level;
	if (tail_ears.heard[0] > 1e-14f && tail_ears.heard[1] > 1e-14f)
	{
		tail_ears.level = sqrtf(tail_ears.heard[0] / tail_ears.heard[1]);
		tail_ears.level = tail_ears.level < 0.5f ? 0.5f : tail_ears.level > 2.0f ? 2.0f : tail_ears.level;
	}
	for (frame = 0; frame < frames; frame++)
	{
		float t = (float)(frame + 1) / (float)frames, ears[2], level = level_from + (tail_ears.level - level_from) * t;

		tail_ears.heard[0] += follow * (out[frame * 2] * out[frame * 2] + out[frame * 2 + 1] * out[frame * 2 + 1] - tail_ears.heard[0]);
		ears[0] = 0.5f * (out[frame * 2] + out[frame * 2 + 1]);
		ears[1] = 0.5f * (out[frame * 2] - out[frame * 2 + 1]);
		for (k = 0; k < 2; k++)
		{
			float bands[TAIL_BANDS], made = 0.0f;

			tail_split(tail_ears.split[k], coefficient, ears[k], bands);
			for (band = 0; band < TAIL_BANDS; band++)
			{
				tail_ears.power[k][band] += follow * (bands[band] * bands[band] - tail_ears.power[k][band]);
				made += bands[band] * (from[k][band] + (to[k][band] - from[k][band]) * t);
			}
			ears[k] = made;
		}
		tail_ears.heard[1] += follow * (2.0f * (ears[0] * ears[0] + ears[1] * ears[1]) - tail_ears.heard[1]);
		out[frame * 2] = (ears[0] + ears[1]) * level;
		out[frame * 2 + 1] = (ears[0] - ears[1]) * level;
	}
}

/* encode a 3D unit direction (right, up, ahead) into 4 SN3D FOA channels:
W = 1, R = r, U = u, A = a */
static void foa_encode_direction(const float dir[3], float weights[ECHO_FOA_CHANNELS])
{
	float len = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);

	weights[0] = 1.0f;
	if (len > 1.0e-6f)
	{
		weights[1] = dir[0] / len;
		weights[2] = dir[1] / len;
		weights[3] = dir[2] / len;
	}
	else
	{
		weights[1] = 0.0f;
		weights[2] = 0.0f;
		weights[3] = 1.0f;
	}
}

/* S5, audio.propagation "enhanced": a sound in another room is heard with
that room's own reverberation, through the doorway it arrives by. The
voices outside the listener's room send to one more reverberator (an eight
line feedback delay network, its lines' losses set from the room's decay,
Jot's, with a Hadamard matrix), and its tail is heard from the way they
arrive, on the reflections' six directions: the listener's room decays as
its own, the other's after it as its own (a double slope). Its room is the
voices' (weighted by their sends). It runs only while something is sent to
it or rings in it. */
#define COUPLED_LINES 8
#define COUPLED_SIZE 4096
/* (+16 floats = +64 bytes per row: shifts each delay line by one cache line to
prevent 8-way L1D cache set aliasing on simultaneous writes at the same index) */
#define COUPLED_STRIDE (COUPLED_SIZE + 16)
static const long coupled_lengths[COUPLED_LINES] = { 1931, 2203, 2539, 2851, 3209, 3527, 3803, 4079 };
struct tail_network
{
	float lines[COUPLED_LINES][COUPLED_STRIDE];
	float state[COUPLED_LINES], gain[COUPLED_LINES], damping[COUPLED_LINES];
	unsigned long at, quiet;
	float decay, decay_hf, weights[ECHO_FOA_CHANNELS];
	BOOL active;
	/* this mix's: the send, and the senders' directions and rooms weighted */
	float send[MIX_CHUNK_FRAMES];
	float direction[3], weight, log_decay, log_decay_hf;
	/* (the diffuse one's: its senders' rooms' mean free paths, weighted,
	the logarithm's; survey #2) */
	float log_path;
	BOOL sent;
	/* (the diffuse one's: its output's level for a unit of energy sent) */
	float level;
	/* (the diffuse one's: its send smeared by allpasses before the lines,
	TAIL_DIFFUSERS) */
	float diffusers[4][1024];
	unsigned long diffusers_at;
};
/* (r9: the room tail's send through four allpasses in series (Schroeder's),
21 ms of them: an impulse into all eight lines at once came back as clicks at
their lengths, 40 to 85 ms apart, a flutter heard in a small metal room; each
one's gain 0.5, its energy kept) */
#define TAIL_DIFFUSERS 4
static const long tail_diffuser_lengths[TAIL_DIFFUSERS] = { 241, 383, 523, 691 };
static struct tail_network coupled;

/* inhouse: the listener's own room's tail, the same network, heard from
all round (a diffuse field: six of its lines, one a direction, uncorrelated)
at the level its walls give (the voices' sends acoustic_room_diffuse_ratio's
share of their direct energy, the network's output an energy of one for one
sent: its lines' energies a pass, g^2, summed over the passes, g^2 / (1 -
g^2), six of eight heard) */
static struct tail_network room_tail;
/* (the scene's units, feet as the game's world units are, in metres) */
#define LATE_METRES_PER_UNIT 3.048f
/* (the diffuse field at most as loud as the direct sound, as the Xbox's
I3DL2 room is: lRoom 0 mB at most) */
#define LATE_RATIO_MOST 1.0f

/* inhouse (survey #2): the listener's room's tail as a network sized to
the room. Sixteen lines in place of eight (twice the echo density), their
lengths 21 to 79 ms in the largest room and scaled down to the room's mean
free path (a 3 m steel room's echoes come every few milliseconds, not every
40 to 85: sparse long loops at a high gain are heard as ringing), each
line's delay moved slowly (a third of a millisecond, 0.2 to 0.9 Hz, no two
alike: no mode stays put long enough to ring), the Hadamard matrix of
sixteen between them, and the send diffused first as the eight lines' was.
Its level for a unit sent is the eight's formula (an energy of one over the
six directions, each a row of the matrix). The game's leave-out letter v:
the eight lines (HALO_ACOUSTIC_OFF) */
#define ROOM_LINES 16
#define ROOM_SIZE 8192
/* (+16 floats = +64 bytes per row: breaks 16-way L1D cache set aliasing when
writing all 16 delay lines at the same frame offset wr) */
#define ROOM_STRIDE (ROOM_SIZE + 16)
static const float room_lengths[ROOM_LINES] = { 1031.0f, 1171.0f, 1303.0f, 1447.0f, 1609.0f, 1777.0f, 1951.0f,
	2129.0f, 2309.0f, 2503.0f, 2699.0f, 2903.0f, 3109.0f, 3331.0f, 3559.0f, 3797.0f };
/* (the lines' mean, seconds: a room whose mean free path takes as long keeps
them whole; the least scale, 5 to 20 ms) */
#define ROOM_LENGTHS_MEAN (2289.25f / OUTPUT_RATE)
#define ROOM_SCALE_LEAST 0.25f
/* (how fast the lengths follow a new room while the tail rings, a share of
their scale a frame: 0.4% in pitch at most) */
#define ROOM_SCALE_RATE 1.0e-6f
#define ROOM_WOBBLE 16.0f
struct room_network
{
	float lines[ROOM_LINES][ROOM_STRIDE];
	float state[ROOM_LINES], gain[ROOM_LINES], damping[ROOM_LINES], phase[ROOM_LINES], passed[ROOM_LINES];
	float diffusers[TAIL_DIFFUSERS][1024];
	unsigned long at, diffusers_at, quiet;
	float decay, decay_hf, scale, gains_scale, level;
	/* (survey #8: directional opening vector in head space; its length m in
	[0, 1] is the directional dipole share of the room tail) */
	float dir_way[3];
	BOOL active;
};
static struct room_network room_lines;

static int room_network_off(void)
{
	static int off = -1;

	if (off < 0)
	{
		const char *letters = getenv("HALO_ACOUSTIC_OFF");

		off = letters && strchr(letters, 'v') ? 1 : 0;
	}
	return off;
}

#if DSP_HAVE_AVX2
/* 16-line Hadamard FDN reverb inner loop (AVX2, 2 x __m256 registers for all 16
lines): vectorized allpass interpolation, damping low-pass, feedback decay,
4-stage H_16 butterfly via sign-bit XOR, and constant directional-vector hoist */
static float __attribute__((target("avx2"))) room_run_frames_avx2(struct room_network *room, const float *send,
	BOOL sent, const float start[ROOM_LINES], const float end[ROOM_LINES], const float way_from[3],
	const float way_to[3], float (*bus)[MIX_CHUNK_FRAMES], unsigned long frames)
{
	static const uint32_t k_sign1[8] = { 0u, 0x80000000u, 0u, 0x80000000u, 0u, 0x80000000u, 0u, 0x80000000u };
	static const uint32_t k_sign2[8] = { 0u, 0u, 0x80000000u, 0x80000000u, 0u, 0u, 0x80000000u, 0x80000000u };
	static const uint32_t k_sign4[8] = { 0u, 0u, 0u, 0u, 0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u };
	static const uint32_t k_par0[8] = { 0u, 0x80000000u, 0x80000000u, 0u, 0x80000000u, 0u, 0u, 0x80000000u };
	static const uint32_t k_par1[8] = { 0x80000000u, 0u, 0u, 0x80000000u, 0u, 0x80000000u, 0x80000000u, 0u };
	__m256 v_start0 = _mm256_loadu_ps(start), v_start1 = _mm256_loadu_ps(start + 8);
	__m256 v_delta0 = _mm256_sub_ps(_mm256_loadu_ps(end), v_start0);
	__m256 v_delta1 = _mm256_sub_ps(_mm256_loadu_ps(end + 8), v_start1);
	__m256 v_passed0 = _mm256_loadu_ps(room->passed), v_passed1 = _mm256_loadu_ps(room->passed + 8);
	__m256 v_state0 = _mm256_loadu_ps(room->state), v_state1 = _mm256_loadu_ps(room->state + 8);
	__m256 v_damp0 = _mm256_loadu_ps(room->damping), v_damp1 = _mm256_loadu_ps(room->damping + 8);
	__m256 v_gain0 = _mm256_loadu_ps(room->gain), v_gain1 = _mm256_loadu_ps(room->gain + 8);
	__m256 v_half = _mm256_set1_ps(0.5f), v_one = _mm256_set1_ps(1.0f), v_quarter = _mm256_set1_ps(0.25f);
	__m256 v_abs_mask = _mm256_castsi256_ps(_mm256_set1_epi32(0x7fffffff));
	__m256 v_tiny = _mm256_set1_ps(1.0e-20f);
	__m256 v_sign1 = _mm256_castsi256_ps(_mm256_loadu_si256((const __m256i *)k_sign1));
	__m256 v_sign2 = _mm256_castsi256_ps(_mm256_loadu_si256((const __m256i *)k_sign2));
	__m256 v_sign4 = _mm256_castsi256_ps(_mm256_loadu_si256((const __m256i *)k_sign4));
	__m256 v_par0 = _mm256_castsi256_ps(_mm256_loadu_si256((const __m256i *)k_par0));
	__m256 v_par1 = _mm256_castsi256_ps(_mm256_loadu_si256((const __m256i *)k_par1));
	float inv_frames = frames ? 1.0f / (float)frames : 0.0f, peak = 0.0f;
	float wx = way_from[0], wy = way_from[1], wz = way_from[2], m, dw = 0.0f, dd = 0.0f, sw = 0.0f, inv_m = 0.0f;
	int way_const = (way_from[0] == way_to[0] && way_from[1] == way_to[1] && way_from[2] == way_to[2]);
	unsigned long frame;
	int k, lane;

	if (way_const)
	{
		m = sqrtf(wx * wx + wy * wy + wz * wz);
		if (m > 1.0f)
			m = 1.0f;
		dw = sqrtf(1.0f - m) * room->level;
		dd = dw * 0.57735027f;
		sw = sqrtf(m) * room->level;
		inv_m = m > 1.0e-5f ? sw / m : 0.0f;
	}
	for (frame = 0; frame < frames; frame++)
	{
		float x = sent ? send[frame] : 0.0f, t = (float)(frame + 1) * inv_frames;
		float d0[8], d1[8], out_lo[8], fb[16];
		int32_t wi[8];
		__m256 vt = _mm256_set1_ps(t), v_delay, v_frac, vd0, vd1, v_a, v_y, v0, v1, a, b, t0, t1, vx;
		__m256i v_wi;
		unsigned long at = room->at, wr = at & (ROOM_SIZE - 1);
		float r1, r2, r3, r4, r5;

		for (k = 0; k < TAIL_DIFFUSERS; k++)
		{
			float *buffer = room->diffusers[k];
			float delayed = buffer[(room->diffusers_at - tail_diffuser_lengths[k]) & 1023];
			float y = delayed - 0.5f * x;

			buffer[room->diffusers_at & 1023] = flush_denormal(x + 0.5f * y);
			x = y;
		}
		room->diffusers_at++;

		/* lines 0..7 */
		v_delay = _mm256_add_ps(v_start0, _mm256_mul_ps(v_delta0, vt));
		v_wi = _mm256_cvttps_epi32(_mm256_sub_ps(v_delay, v_half));
		_mm256_storeu_si256((__m256i *)wi, v_wi);
		v_frac = _mm256_sub_ps(v_delay, _mm256_cvtepi32_ps(v_wi));
		for (lane = 0; lane < 8; lane++)
		{
			unsigned long w = (unsigned long)(uint32_t)wi[lane];

			d0[lane] = room->lines[lane][(at - w) & (ROOM_SIZE - 1)];
			d1[lane] = room->lines[lane][(at - w - 1) & (ROOM_SIZE - 1)];
		}
		vd0 = _mm256_loadu_ps(d0);
		vd1 = _mm256_loadu_ps(d1);
		v_a = _mm256_div_ps(_mm256_sub_ps(v_one, v_frac), _mm256_add_ps(v_one, v_frac));
		v_y = dsp_flush8_avx2(_mm256_sub_ps(_mm256_add_ps(_mm256_mul_ps(v_a, vd0), vd1),
			_mm256_mul_ps(v_a, v_passed0)), v_abs_mask, v_tiny);
		v_passed0 = v_y;
		v_state0 = dsp_flush8_avx2(_mm256_add_ps(v_y, _mm256_mul_ps(v_damp0, _mm256_sub_ps(v_state0, v_y))),
			v_abs_mask, v_tiny);
		v0 = _mm256_mul_ps(v_state0, v_gain0);

		/* lines 8..15 */
		v_delay = _mm256_add_ps(v_start1, _mm256_mul_ps(v_delta1, vt));
		v_wi = _mm256_cvttps_epi32(_mm256_sub_ps(v_delay, v_half));
		_mm256_storeu_si256((__m256i *)wi, v_wi);
		v_frac = _mm256_sub_ps(v_delay, _mm256_cvtepi32_ps(v_wi));
		for (lane = 0; lane < 8; lane++)
		{
			unsigned long w = (unsigned long)(uint32_t)wi[lane];

			d0[lane] = room->lines[8 + lane][(at - w) & (ROOM_SIZE - 1)];
			d1[lane] = room->lines[8 + lane][(at - w - 1) & (ROOM_SIZE - 1)];
		}
		vd0 = _mm256_loadu_ps(d0);
		vd1 = _mm256_loadu_ps(d1);
		v_a = _mm256_div_ps(_mm256_sub_ps(v_one, v_frac), _mm256_add_ps(v_one, v_frac));
		v_y = dsp_flush8_avx2(_mm256_sub_ps(_mm256_add_ps(_mm256_mul_ps(v_a, vd0), vd1),
			_mm256_mul_ps(v_a, v_passed1)), v_abs_mask, v_tiny);
		v_passed1 = v_y;
		v_state1 = dsp_flush8_avx2(_mm256_add_ps(v_y, _mm256_mul_ps(v_damp1, _mm256_sub_ps(v_state1, v_y))),
			v_abs_mask, v_tiny);
		v1 = _mm256_mul_ps(v_state1, v_gain1);

		/* 4-stage 16x16 Walsh-Hadamard Transform * 0.25 in 2 x __m256 */
		a = _mm256_moveldup_ps(v0);
		b = _mm256_movehdup_ps(v0);
		v0 = _mm256_add_ps(a, _mm256_xor_ps(b, v_sign1));
		a = _mm256_moveldup_ps(v1);
		b = _mm256_movehdup_ps(v1);
		v1 = _mm256_add_ps(a, _mm256_xor_ps(b, v_sign1));

		a = _mm256_shuffle_ps(v0, v0, _MM_SHUFFLE(1, 0, 1, 0));
		b = _mm256_shuffle_ps(v0, v0, _MM_SHUFFLE(3, 2, 3, 2));
		v0 = _mm256_add_ps(a, _mm256_xor_ps(b, v_sign2));
		a = _mm256_shuffle_ps(v1, v1, _MM_SHUFFLE(1, 0, 1, 0));
		b = _mm256_shuffle_ps(v1, v1, _MM_SHUFFLE(3, 2, 3, 2));
		v1 = _mm256_add_ps(a, _mm256_xor_ps(b, v_sign2));

		v0 = _mm256_add_ps(_mm256_xor_ps(v0, v_sign4), _mm256_permute2f128_ps(v0, v0, 0x01));
		v1 = _mm256_add_ps(_mm256_xor_ps(v1, v_sign4), _mm256_permute2f128_ps(v1, v1, 0x01));

		t0 = _mm256_mul_ps(_mm256_add_ps(v0, v1), v_quarter);
		t1 = _mm256_mul_ps(_mm256_sub_ps(v0, v1), v_quarter);
		v0 = t0;
		v1 = t1;

		/* FOA encoding: rows 1..4 diffuse + row 5 opening dipole */
		if (!way_const)
		{
			wx = way_from[0] + (way_to[0] - way_from[0]) * t;
			wy = way_from[1] + (way_to[1] - way_from[1]) * t;
			wz = way_from[2] + (way_to[2] - way_from[2]) * t;
			m = sqrtf(wx * wx + wy * wy + wz * wz);
			if (m > 1.0f)
				m = 1.0f;
			dw = sqrtf(1.0f - m) * room->level;
			dd = dw * 0.57735027f;
			sw = sqrtf(m) * room->level;
			inv_m = m > 1.0e-5f ? sw / m : 0.0f;
		}
		_mm256_storeu_ps(out_lo, v0);
		r1 = out_lo[1];
		r2 = out_lo[2];
		r3 = out_lo[3];
		r4 = out_lo[4];
		r5 = out_lo[5];
		bus[0][frame] += dw * r1 + sw * r5;
		bus[1][frame] += dd * r2 + inv_m * wx * r5;
		bus[2][frame] += dd * r3 + inv_m * wy * r5;
		bus[3][frame] += dd * r4 + inv_m * wz * r5;
		peak = fmaxf(peak, fmaxf(fmaxf(fabsf(r1), fabsf(r2)), fmaxf(fabsf(r3), fmaxf(fabsf(r4), fabsf(r5)))));

		vx = _mm256_set1_ps(x);
		_mm256_storeu_ps(fb, _mm256_add_ps(v0, _mm256_xor_ps(vx, v_par0)));
		_mm256_storeu_ps(fb + 8, _mm256_add_ps(v1, _mm256_xor_ps(vx, v_par1)));
		for (lane = 0; lane < 16; lane++)
			room->lines[lane][wr] = fb[lane];
		room->at++;
	}
	_mm256_storeu_ps(room->passed, v_passed0);
	_mm256_storeu_ps(room->passed + 8, v_passed1);
	_mm256_storeu_ps(room->state, v_state0);
	_mm256_storeu_ps(room->state + 8, v_state1);
	return peak;
}
#endif

#if DSP_HAVE_SSE2
static float room_run_frames_sse2(struct room_network *room, const float *send, BOOL sent,
	const float start[ROOM_LINES], const float end[ROOM_LINES], const float way_from[3], const float way_to[3],
	float (*bus)[MIX_CHUNK_FRAMES], unsigned long frames)
{
	static const uint32_t k_sign1[4] = { 0u, 0x80000000u, 0u, 0x80000000u };
	static const uint32_t k_sign2[4] = { 0u, 0u, 0x80000000u, 0x80000000u };
	static const uint32_t k_par0[4] = { 0u, 0x80000000u, 0x80000000u, 0u };
	static const uint32_t k_par1[4] = { 0x80000000u, 0u, 0u, 0x80000000u };
	__m128 v_start[4], v_delta[4], v_passed[4], v_state[4], v_damp[4], v_gain[4];
	__m128 v_half = _mm_set1_ps(0.5f), v_one = _mm_set1_ps(1.0f), v_quarter = _mm_set1_ps(0.25f);
	__m128 v_abs_mask = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
	__m128 v_tiny = _mm_set1_ps(1.0e-20f);
	__m128 v_sign1 = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)k_sign1));
	__m128 v_sign2 = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)k_sign2));
	__m128 v_par0 = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)k_par0));
	__m128 v_par1 = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)k_par1));
	float inv_frames = frames ? 1.0f / (float)frames : 0.0f, peak = 0.0f;
	float wx = way_from[0], wy = way_from[1], wz = way_from[2], m, dw = 0.0f, dd = 0.0f, sw = 0.0f, inv_m = 0.0f;
	int way_const = (way_from[0] == way_to[0] && way_from[1] == way_to[1] && way_from[2] == way_to[2]);
	unsigned long frame;
	int g, k, lane;

	for (g = 0; g < 4; g++)
	{
		v_start[g] = _mm_loadu_ps(start + g * 4);
		v_delta[g] = _mm_sub_ps(_mm_loadu_ps(end + g * 4), v_start[g]);
		v_passed[g] = _mm_loadu_ps(room->passed + g * 4);
		v_state[g] = _mm_loadu_ps(room->state + g * 4);
		v_damp[g] = _mm_loadu_ps(room->damping + g * 4);
		v_gain[g] = _mm_loadu_ps(room->gain + g * 4);
	}
	if (way_const)
	{
		m = sqrtf(wx * wx + wy * wy + wz * wz);
		if (m > 1.0f)
			m = 1.0f;
		dw = sqrtf(1.0f - m) * room->level;
		dd = dw * 0.57735027f;
		sw = sqrtf(m) * room->level;
		inv_m = m > 1.0e-5f ? sw / m : 0.0f;
	}
	for (frame = 0; frame < frames; frame++)
	{
		float x = sent ? send[frame] : 0.0f, t = (float)(frame + 1) * inv_frames;
		float out_lo[8], fb[4];
		__m128 vt = _mm_set1_ps(t), v_out[4], t0, t1, t2, t3, vx;
		unsigned long at = room->at, wr = at & (ROOM_SIZE - 1);
		float r1, r2, r3, r4, r5;

		for (k = 0; k < TAIL_DIFFUSERS; k++)
		{
			float *buffer = room->diffusers[k];
			float delayed = buffer[(room->diffusers_at - tail_diffuser_lengths[k]) & 1023];
			float y = delayed - 0.5f * x;

			buffer[room->diffusers_at & 1023] = flush_denormal(x + 0.5f * y);
			x = y;
		}
		room->diffusers_at++;
		for (g = 0; g < 4; g++)
		{
			__m128 v_delay = _mm_add_ps(v_start[g], _mm_mul_ps(v_delta[g], vt));
			__m128i v_wi = _mm_cvttps_epi32(_mm_sub_ps(v_delay, v_half));
			__m128 v_frac = _mm_sub_ps(v_delay, _mm_cvtepi32_ps(v_wi));
			__m128 vd0, vd1, v_a, v_y;
			float d0[4], d1[4];
			int32_t wi[4];

			_mm_storeu_si128((__m128i *)wi, v_wi);
			for (lane = 0; lane < 4; lane++)
			{
				unsigned long w = (unsigned long)(uint32_t)wi[lane];
				int idx = g * 4 + lane;

				d0[lane] = room->lines[idx][(at - w) & (ROOM_SIZE - 1)];
				d1[lane] = room->lines[idx][(at - w - 1) & (ROOM_SIZE - 1)];
			}
			vd0 = _mm_loadu_ps(d0);
			vd1 = _mm_loadu_ps(d1);
			v_a = _mm_div_ps(_mm_sub_ps(v_one, v_frac), _mm_add_ps(v_one, v_frac));
			v_y = dsp_flush4_sse2(_mm_sub_ps(_mm_add_ps(_mm_mul_ps(v_a, vd0), vd1),
				_mm_mul_ps(v_a, v_passed[g])), v_abs_mask, v_tiny);
			v_passed[g] = v_y;
			v_state[g] = dsp_flush4_sse2(_mm_add_ps(v_y, _mm_mul_ps(v_damp[g], _mm_sub_ps(v_state[g], v_y))),
				v_abs_mask, v_tiny);
			v_out[g] = _mm_mul_ps(v_state[g], v_gain[g]);
		}
		/* 4-stage 16x16 Walsh-Hadamard Transform * 0.25 in 4 x __m128 */
		for (g = 0; g < 4; g++)
		{
			__m128 v = v_out[g];
			__m128 a = _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 0, 0));
			__m128 b = _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 1, 1));

			v = _mm_add_ps(a, _mm_xor_ps(b, v_sign1));
			a = _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 0, 1, 0));
			b = _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 2, 3, 2));
			v_out[g] = _mm_add_ps(a, _mm_xor_ps(b, v_sign2));
		}
		t0 = _mm_add_ps(v_out[0], v_out[1]);
		t1 = _mm_sub_ps(v_out[0], v_out[1]);
		t2 = _mm_add_ps(v_out[2], v_out[3]);
		t3 = _mm_sub_ps(v_out[2], v_out[3]);
		v_out[0] = _mm_mul_ps(_mm_add_ps(t0, t2), v_quarter);
		v_out[1] = _mm_mul_ps(_mm_add_ps(t1, t3), v_quarter);
		v_out[2] = _mm_mul_ps(_mm_sub_ps(t0, t2), v_quarter);
		v_out[3] = _mm_mul_ps(_mm_sub_ps(t1, t3), v_quarter);

		if (!way_const)
		{
			wx = way_from[0] + (way_to[0] - way_from[0]) * t;
			wy = way_from[1] + (way_to[1] - way_from[1]) * t;
			wz = way_from[2] + (way_to[2] - way_from[2]) * t;
			m = sqrtf(wx * wx + wy * wy + wz * wz);
			if (m > 1.0f)
				m = 1.0f;
			dw = sqrtf(1.0f - m) * room->level;
			dd = dw * 0.57735027f;
			sw = sqrtf(m) * room->level;
			inv_m = m > 1.0e-5f ? sw / m : 0.0f;
		}
		_mm_storeu_ps(out_lo, v_out[0]);
		_mm_storeu_ps(out_lo + 4, v_out[1]);
		r1 = out_lo[1];
		r2 = out_lo[2];
		r3 = out_lo[3];
		r4 = out_lo[4];
		r5 = out_lo[5];
		bus[0][frame] += dw * r1 + sw * r5;
		bus[1][frame] += dd * r2 + inv_m * wx * r5;
		bus[2][frame] += dd * r3 + inv_m * wy * r5;
		bus[3][frame] += dd * r4 + inv_m * wz * r5;
		peak = fmaxf(peak, fmaxf(fmaxf(fabsf(r1), fabsf(r2)), fmaxf(fabsf(r3), fmaxf(fabsf(r4), fabsf(r5)))));

		vx = _mm_set1_ps(x);
		v_out[0] = _mm_add_ps(v_out[0], _mm_xor_ps(vx, v_par0));
		v_out[1] = _mm_add_ps(v_out[1], _mm_xor_ps(vx, v_par1));
		v_out[2] = _mm_add_ps(v_out[2], _mm_xor_ps(vx, v_par1));
		v_out[3] = _mm_add_ps(v_out[3], _mm_xor_ps(vx, v_par0));
		for (g = 0; g < 4; g++)
		{
			_mm_storeu_ps(fb, v_out[g]);
			room->lines[g * 4 + 0][wr] = fb[0];
			room->lines[g * 4 + 1][wr] = fb[1];
			room->lines[g * 4 + 2][wr] = fb[2];
			room->lines[g * 4 + 3][wr] = fb[3];
		}
		room->at++;
	}
	for (g = 0; g < 4; g++)
	{
		_mm_storeu_ps(room->passed + g * 4, v_passed[g]);
		_mm_storeu_ps(room->state + g * 4, v_state[g]);
	}
	return peak;
}
#elif DSP_HAVE_NEON
static float room_run_frames_neon(struct room_network *room, const float *send, BOOL sent,
	const float start[ROOM_LINES], const float end[ROOM_LINES], const float way_from[3], const float way_to[3],
	float (*bus)[MIX_CHUNK_FRAMES], unsigned long frames)
{
	static const uint32_t k_sign1[4] = { 0u, 0x80000000u, 0u, 0x80000000u };
	static const uint32_t k_sign2[4] = { 0u, 0u, 0x80000000u, 0x80000000u };
	static const uint32_t k_par0[4] = { 0u, 0x80000000u, 0x80000000u, 0u };
	static const uint32_t k_par1[4] = { 0x80000000u, 0u, 0u, 0x80000000u };
	float32x4_t v_start[4], v_delta[4], v_passed[4], v_state[4], v_damp[4], v_gain[4];
	float32x4_t v_half = vdupq_n_f32(0.5f), v_one = vdupq_n_f32(1.0f), v_quarter = vdupq_n_f32(0.25f);
	float32x4_t v_tiny = vdupq_n_f32(1.0e-20f), v_zero = vdupq_n_f32(0.0f);
	uint32x4_t v_sign1 = vld1q_u32(k_sign1), v_sign2 = vld1q_u32(k_sign2);
	uint32x4_t v_par0 = vld1q_u32(k_par0), v_par1 = vld1q_u32(k_par1);
	float inv_frames = frames ? 1.0f / (float)frames : 0.0f, peak = 0.0f;
	float wx = way_from[0], wy = way_from[1], wz = way_from[2], m, dw = 0.0f, dd = 0.0f, sw = 0.0f, inv_m = 0.0f;
	int way_const = (way_from[0] == way_to[0] && way_from[1] == way_to[1] && way_from[2] == way_to[2]);
	unsigned long frame;
	int g, k, lane;

	for (g = 0; g < 4; g++)
	{
		v_start[g] = vld1q_f32(start + g * 4);
		v_delta[g] = vsubq_f32(vld1q_f32(end + g * 4), v_start[g]);
		v_passed[g] = vld1q_f32(room->passed + g * 4);
		v_state[g] = vld1q_f32(room->state + g * 4);
		v_damp[g] = vld1q_f32(room->damping + g * 4);
		v_gain[g] = vld1q_f32(room->gain + g * 4);
	}
	if (way_const)
	{
		m = sqrtf(wx * wx + wy * wy + wz * wz);
		if (m > 1.0f)
			m = 1.0f;
		dw = sqrtf(1.0f - m) * room->level;
		dd = dw * 0.57735027f;
		sw = sqrtf(m) * room->level;
		inv_m = m > 1.0e-5f ? sw / m : 0.0f;
	}
	for (frame = 0; frame < frames; frame++)
	{
		float x = sent ? send[frame] : 0.0f, t = (float)(frame + 1) * inv_frames;
		float fb[4];
		float32x4_t vt = vdupq_n_f32(t), v_out[4], t0, t1, t2, t3;
		uint32x4_t vx_u;
		unsigned long at = room->at, wr = at & (ROOM_SIZE - 1);
		float r1, r2, r3, r4, r5;

		for (k = 0; k < TAIL_DIFFUSERS; k++)
		{
			float *buffer = room->diffusers[k];
			float delayed = buffer[(room->diffusers_at - tail_diffuser_lengths[k]) & 1023];
			float y = delayed - 0.5f * x;

			buffer[room->diffusers_at & 1023] = flush_denormal(x + 0.5f * y);
			x = y;
		}
		room->diffusers_at++;
		for (g = 0; g < 4; g++)
		{
			float32x4_t v_delay = vaddq_f32(v_start[g], vmulq_f32(v_delta[g], vt));
			int32x4_t v_wi = vcvtq_s32_f32(vsubq_f32(v_delay, v_half));
			float32x4_t v_frac = vsubq_f32(v_delay, vcvtq_f32_s32(v_wi));
			float32x4_t vd0, vd1, v_a, v_y;
			float d0[4], d1[4];
			int32_t wi[4];

			vst1q_s32(wi, v_wi);
			for (lane = 0; lane < 4; lane++)
			{
				unsigned long w = (unsigned long)(uint32_t)wi[lane];
				int idx = g * 4 + lane;

				d0[lane] = room->lines[idx][(at - w) & (ROOM_SIZE - 1)];
				d1[lane] = room->lines[idx][(at - w - 1) & (ROOM_SIZE - 1)];
			}
			vd0 = vld1q_f32(d0);
			vd1 = vld1q_f32(d1);
			v_a = vdivq_f32(vsubq_f32(v_one, v_frac), vaddq_f32(v_one, v_frac));
			v_y = dsp_flush4_neon(vsubq_f32(vaddq_f32(vmulq_f32(v_a, vd0), vd1),
				vmulq_f32(v_a, v_passed[g])), v_tiny, v_zero);
			v_passed[g] = v_y;
			v_state[g] = dsp_flush4_neon(vaddq_f32(v_y, vmulq_f32(v_damp[g], vsubq_f32(v_state[g], v_y))),
				v_tiny, v_zero);
			v_out[g] = vmulq_f32(v_state[g], v_gain[g]);
		}
		/* 4-stage 16x16 Walsh-Hadamard Transform * 0.25 using vtrn + vext + veor */
		for (g = 0; g < 4; g++)
		{
			float32x4_t v = v_out[g];
			float32x4_t a = vtrn1q_f32(v, v);
			float32x4_t b = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(vtrn2q_f32(v, v)), v_sign1));
			float32x4_t swapped;

			v = vaddq_f32(a, b);
			swapped = vextq_f32(v, v, 2);
			v = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(v), v_sign2));
			v_out[g] = vaddq_f32(v, swapped);
		}
		t0 = vaddq_f32(v_out[0], v_out[1]);
		t1 = vsubq_f32(v_out[0], v_out[1]);
		t2 = vaddq_f32(v_out[2], v_out[3]);
		t3 = vsubq_f32(v_out[2], v_out[3]);
		v_out[0] = vmulq_f32(vaddq_f32(t0, t2), v_quarter);
		v_out[1] = vmulq_f32(vaddq_f32(t1, t3), v_quarter);
		v_out[2] = vmulq_f32(vsubq_f32(t0, t2), v_quarter);
		v_out[3] = vmulq_f32(vsubq_f32(t1, t3), v_quarter);

		if (!way_const)
		{
			wx = way_from[0] + (way_to[0] - way_from[0]) * t;
			wy = way_from[1] + (way_to[1] - way_from[1]) * t;
			wz = way_from[2] + (way_to[2] - way_from[2]) * t;
			m = sqrtf(wx * wx + wy * wy + wz * wz);
			if (m > 1.0f)
				m = 1.0f;
			dw = sqrtf(1.0f - m) * room->level;
			dd = dw * 0.57735027f;
			sw = sqrtf(m) * room->level;
			inv_m = m > 1.0e-5f ? sw / m : 0.0f;
		}
		r1 = vgetq_lane_f32(v_out[0], 1);
		r2 = vgetq_lane_f32(v_out[0], 2);
		r3 = vgetq_lane_f32(v_out[0], 3);
		r4 = vgetq_lane_f32(v_out[1], 0);
		r5 = vgetq_lane_f32(v_out[1], 1);
		bus[0][frame] += dw * r1 + sw * r5;
		bus[1][frame] += dd * r2 + inv_m * wx * r5;
		bus[2][frame] += dd * r3 + inv_m * wy * r5;
		bus[3][frame] += dd * r4 + inv_m * wz * r5;
		peak = fmaxf(peak, fmaxf(fmaxf(fabsf(r1), fabsf(r2)), fmaxf(fabsf(r3), fmaxf(fabsf(r4), fabsf(r5)))));

		vx_u = vreinterpretq_u32_f32(vdupq_n_f32(x));
		v_out[0] = vaddq_f32(v_out[0], vreinterpretq_f32_u32(veorq_u32(vx_u, v_par0)));
		v_out[1] = vaddq_f32(v_out[1], vreinterpretq_f32_u32(veorq_u32(vx_u, v_par1)));
		v_out[2] = vaddq_f32(v_out[2], vreinterpretq_f32_u32(veorq_u32(vx_u, v_par1)));
		v_out[3] = vaddq_f32(v_out[3], vreinterpretq_f32_u32(veorq_u32(vx_u, v_par0)));
		for (g = 0; g < 4; g++)
		{
			vst1q_f32(fb, v_out[g]);
			room->lines[g * 4 + 0][wr] = fb[0];
			room->lines[g * 4 + 1][wr] = fb[1];
			room->lines[g * 4 + 2][wr] = fb[2];
			room->lines[g * 4 + 3][wr] = fb[3];
		}
		room->at++;
	}
	for (g = 0; g < 4; g++)
	{
		vst1q_f32(room->passed + g * 4, v_passed[g]);
		vst1q_f32(room->state + g * 4, v_state[g]);
	}
	return peak;
}
#endif

/* (the mixer's thread) the room's tail through the sized 16-line Hadamard FDN
(AVX2 2 x __m256, SSE2 4 x __m128, ARM64 NEON 4 x float32x4_t, or scalar),
encoded into 4-channel SN3D FOA (Upgrade #4B): orthogonal Hadamard rows 1..4
for isotropic diffuse field plus row 5 for the directional opening dipole */
static void room_run(struct tail_network *net, unsigned long frames)
{
	struct room_network *room = &room_lines;
	float peak = 0.0f, target = room->scale > 0.0f ? room->scale : 1.0f, start[ROOM_LINES], end[ROOM_LINES];
	float scale_from, cosine, way_from[3], way_to[3];
	float (*bus)[MIX_CHUNK_FRAMES] = tail_bus_for_room();
	int line, k;

	if (!reverb_enabled)
	{
		memset(room, 0, sizeof(*room));
		memset(net, 0, sizeof(*net));
		return;
	}
	if (net->sent && net->weight > 0.0f)
	{
		float decay = expf(net->log_decay / net->weight), decay_hf = expf(net->log_decay_hf / net->weight);
		float path = expf(net->log_path / net->weight);

		decay = decay < 0.1f ? 0.1f : decay > 20.0f ? 20.0f : decay;
		decay_hf = decay_hf < 0.1f ? 0.1f : decay_hf > 1.0f ? 1.0f : decay_hf;
		target = path / 343.0f / ROOM_LENGTHS_MEAN;
		target = target < ROOM_SCALE_LEAST ? ROOM_SCALE_LEAST : target > 1.0f ? 1.0f : target;
		if (!room->active || room->scale <= 0.0f)
			room->scale = target;
		if (fabsf(decay - room->decay) > 0.02f * room->decay || fabsf(decay_hf - room->decay_hf) > 0.02f)
		{
			room->decay = decay;
			room->decay_hf = decay_hf;
			room->gains_scale = 0.0f;
		}
		room->active = TRUE;
		room->quiet = 0;
	}
	memcpy(way_from, room->dir_way, sizeof(way_from));
	if (net->sent && net->weight > 0.0f)
	{
		float m;

		for (k = 0; k < 3; k++)
			way_to[k] = net->direction[k] / net->weight;
		m = sqrtf(dot3(way_to, way_to));
		if (m > 1.0f)
		{
			way_to[0] /= m;
			way_to[1] /= m;
			way_to[2] /= m;
		}
		memcpy(room->dir_way, way_to, sizeof(room->dir_way));
	}
	else
		memcpy(way_to, way_from, sizeof(way_to));
	scale_from = room->scale;
	if (target > room->scale)
		room->scale = fminf(target, room->scale + ROOM_SCALE_RATE * (float)frames);
	else
		room->scale = fmaxf(target, room->scale - ROOM_SCALE_RATE * (float)frames);
	if (room->decay > 0.0f && fabsf(room->scale - room->gains_scale) > 1e-4f)
	{
		float squares = 0.0f;

		cosine = frequency_cosine(environment.flHFReference);
		for (line = 0; line < ROOM_LINES; line++)
		{
			float seconds = room_lengths[line] * room->scale / OUTPUT_RATE;
			float gain = powf(10.0f, -3.0f * seconds / room->decay);
			float high = powf(10.0f, -3.0f * seconds / (room->decay * room->decay_hf));

			room->gain[line] = gain;
			room->damping[line] = lowpass_coefficient(high / gain, cosine);
			squares += gain * gain;
		}
		squares /= ROOM_LINES;
		/* unit energy per Hadamard row (SN3D FOA: E[W^2]=1, E[R^2]=E[U^2]=E[A^2]=1/3) */
		room->level = sqrtf((1.0f - squares) / squares);
		room->gains_scale = room->scale;
	}
	for (line = 0; line < ROOM_LINES; line++)
	{
		float rate = 6.28318531f * (0.2f + 0.7f * (float)((line * 7) % ROOM_LINES) / (ROOM_LINES - 1)) / OUTPUT_RATE;

		start[line] = room_lengths[line] * scale_from + ROOM_WOBBLE * sinf(room->phase[line]);
		room->phase[line] = fmodf(room->phase[line] + rate * (float)frames, 6.28318531f);
		end[line] = room_lengths[line] * room->scale + ROOM_WOBBLE * sinf(room->phase[line]);
	}
#if DSP_HAVE_AVX2
	if (dsp_cpu_has_avx2())
		peak = room_run_frames_avx2(room, net->send, net->sent, start, end, way_from, way_to, bus, frames);
	else
#endif
#if DSP_HAVE_SSE2
		peak = room_run_frames_sse2(room, net->send, net->sent, start, end, way_from, way_to, bus, frames);
#elif DSP_HAVE_NEON
		peak = room_run_frames_neon(room, net->send, net->sent, start, end, way_from, way_to, bus, frames);
#else
	{
		unsigned long frame;
		float inv_frames = frames ? 1.0f / (float)frames : 0.0f;

		for (frame = 0; frame < frames; frame++)
		{
			float out[ROOM_LINES], x = net->sent ? net->send[frame] : 0.0f, t = (float)(frame + 1) * inv_frames;
			float wx = way_from[0] + (way_to[0] - way_from[0]) * t;
			float wy = way_from[1] + (way_to[1] - way_from[1]) * t;
			float wz = way_from[2] + (way_to[2] - way_from[2]) * t;
			float m = sqrtf(wx * wx + wy * wy + wz * wz), dw, dd, sw, inv_m;
			int h;

			for (k = 0; k < TAIL_DIFFUSERS; k++)
			{
				float *buffer = room->diffusers[k];
				float delayed = buffer[(room->diffusers_at - tail_diffuser_lengths[k]) & 1023];
				float y = delayed - 0.5f * x;

				buffer[room->diffusers_at & 1023] = flush_denormal(x + 0.5f * y);
				x = y;
			}
			room->diffusers_at++;
			for (line = 0; line < ROOM_LINES; line++)
			{
				float delay = start[line] + (end[line] - start[line]) * t, fraction, a, y;
				unsigned long whole = (unsigned long)(delay - 0.5f);

				fraction = delay - (float)whole;
				a = (1.0f - fraction) / (1.0f + fraction);
				y = a * room->lines[line][(room->at - whole) & (ROOM_SIZE - 1)] +
					room->lines[line][(room->at - whole - 1) & (ROOM_SIZE - 1)] - a * room->passed[line];
				room->passed[line] = y = flush_denormal(y);
				room->state[line] = flush_denormal(y + room->damping[line] * (room->state[line] - y));
				out[line] = room->state[line] * room->gain[line];
			}
			for (h = 1; h < ROOM_LINES; h <<= 1)
				for (line = 0; line < ROOM_LINES; line += h << 1)
					for (k = line; k < line + h; k++)
					{
						float a = out[k], b = out[k + h];

						out[k] = a + b;
						out[k + h] = a - b;
					}
			for (line = 0; line < ROOM_LINES; line++)
				out[line] *= 0.25f;
			if (m > 1.0f)
				m = 1.0f;
			dw = sqrtf(1.0f - m) * room->level;
			dd = dw * 0.57735027f;
			sw = sqrtf(m) * room->level;
			inv_m = m > 1.0e-5f ? sw / m : 0.0f;
			bus[0][frame] += dw * out[1] + sw * out[5];
			bus[1][frame] += dd * out[2] + inv_m * wx * out[5];
			bus[2][frame] += dd * out[3] + inv_m * wy * out[5];
			bus[3][frame] += dd * out[4] + inv_m * wz * out[5];
			for (k = 1; k <= 5; k++)
				peak = fmaxf(peak, fabsf(out[k]));
			for (line = 0; line < ROOM_LINES; line++)
			{
				int parity = ((line >> 3) ^ (line >> 2) ^ (line >> 1) ^ line) & 1;

				room->lines[line][room->at & (ROOM_SIZE - 1)] = out[line] + (parity ? -x : x);
			}
			room->at++;
		}
	}
#endif
	if (!net->sent && peak < 1.0e-6f && (room->quiet += frames) > ROOM_SIZE)
	{
		memset(room->lines, 0, sizeof(room->lines));
		memset(room->state, 0, sizeof(room->state));
		memset(room->passed, 0, sizeof(room->passed));
		memset(room->diffusers, 0, sizeof(room->diffusers));
		room->active = FALSE;
	}
	net->active = room->active;
	net->sent = FALSE;
	net->weight = net->log_decay = net->log_decay_hf = net->log_path = 0.0f;
	memset(net->direction, 0, sizeof(net->direction));
	memset(net->send, 0, sizeof(net->send));
}

#if DSP_HAVE_AVX2
/* 8-line Hadamard FDN inner loop (AVX2: all 8 delay lines in 1 x __m256) */
static float __attribute__((target("avx2"))) tail_run_frames_avx2(struct tail_network *net,
	const float weights[ECHO_FOA_CHANNELS], float share, unsigned long frames, BOOL diffuse)
{
	static const uint32_t k_sign1[8] = { 0u, 0x80000000u, 0u, 0x80000000u, 0u, 0x80000000u, 0u, 0x80000000u };
	static const uint32_t k_sign2[8] = { 0u, 0u, 0x80000000u, 0x80000000u, 0u, 0u, 0x80000000u, 0x80000000u };
	static const uint32_t k_sign4[8] = { 0u, 0u, 0u, 0u, 0x80000000u, 0x80000000u, 0x80000000u, 0x80000000u };
	static const uint32_t k_fb_sign[8] = { 0u, 0u, 0u, 0u, 0u, 0x80000000u, 0u, 0x80000000u };
	__m256 v_state = _mm256_loadu_ps(net->state);
	__m256 v_damp = _mm256_loadu_ps(net->damping);
	__m256 v_gain = _mm256_loadu_ps(net->gain);
	__m256 v_inv_sqrt8 = _mm256_set1_ps(0.35355339f);
	__m256 v_abs_mask = _mm256_castsi256_ps(_mm256_set1_epi32(0x7fffffff));
	__m256 v_tiny = _mm256_set1_ps(1.0e-20f);
	__m256 v_sign1 = _mm256_castsi256_ps(_mm256_loadu_si256((const __m256i *)k_sign1));
	__m256 v_sign2 = _mm256_castsi256_ps(_mm256_loadu_si256((const __m256i *)k_sign2));
	__m256 v_sign4 = _mm256_castsi256_ps(_mm256_loadu_si256((const __m256i *)k_sign4));
	__m256 v_fb_sign = _mm256_castsi256_ps(_mm256_loadu_si256((const __m256i *)k_fb_sign));
	__m128 v_w_from = _mm_loadu_ps(net->weights);
	__m128 v_w_delta = _mm_sub_ps(_mm_loadu_ps(weights), v_w_from);
	float peak = 0.0f;
	unsigned long frame;
	int lane;

	for (frame = 0; frame < frames; frame++)
	{
		float x = net->sent ? net->send[frame] : 0.0f, t = (float)(frame + 1) * share;
		float tap[8], w_out[8], fb[8];
		__m256 vy, v, a, b;
		unsigned long at = net->at, wr = at & (COUPLED_SIZE - 1);

		if (diffuse)
		{
			int k;

			for (k = 0; k < TAIL_DIFFUSERS; k++)
			{
				float *buffer = net->diffusers[k];
				float delayed = buffer[(net->diffusers_at - tail_diffuser_lengths[k]) & 1023];
				float y = delayed - 0.5f * x;

				buffer[net->diffusers_at & 1023] = flush_denormal(x + 0.5f * y);
				x = y;
			}
			net->diffusers_at++;
		}
		for (lane = 0; lane < COUPLED_LINES; lane++)
			tap[lane] = net->lines[lane][(at - (unsigned long)coupled_lengths[lane]) & (COUPLED_SIZE - 1)];
		vy = _mm256_loadu_ps(tap);
		v_state = dsp_flush8_avx2(_mm256_add_ps(vy, _mm256_mul_ps(v_damp, _mm256_sub_ps(v_state, vy))),
			v_abs_mask, v_tiny);
		v = _mm256_mul_ps(v_state, v_gain);

		/* 3-stage 8x8 Walsh-Hadamard Transform * (1/sqrt(8)) in 1 x __m256 */
		a = _mm256_moveldup_ps(v);
		b = _mm256_movehdup_ps(v);
		v = _mm256_add_ps(a, _mm256_xor_ps(b, v_sign1));
		a = _mm256_shuffle_ps(v, v, _MM_SHUFFLE(1, 0, 1, 0));
		b = _mm256_shuffle_ps(v, v, _MM_SHUFFLE(3, 2, 3, 2));
		v = _mm256_add_ps(a, _mm256_xor_ps(b, v_sign2));
		v = _mm256_mul_ps(_mm256_add_ps(_mm256_xor_ps(v, v_sign4), _mm256_permute2f128_ps(v, v, 0x01)), v_inv_sqrt8);

		_mm256_storeu_ps(w_out, v);
		_mm256_storeu_ps(fb, _mm256_add_ps(v, _mm256_xor_ps(_mm256_set1_ps(x), v_fb_sign)));
		for (lane = 0; lane < COUPLED_LINES; lane++)
			net->lines[lane][wr] = fb[lane];
		net->at++;
		if (diffuse)
		{
			float dd = net->level * 0.57735027f;

			echo_bus[0][frame] += w_out[1] * net->level;
			echo_bus[1][frame] += w_out[2] * dd;
			echo_bus[2][frame] += w_out[3] * dd;
			echo_bus[3][frame] += w_out[4] * dd;
			peak = fmaxf(peak, fmaxf(fmaxf(fabsf(w_out[1]), fabsf(w_out[2])), fmaxf(fabsf(w_out[3]), fabsf(w_out[4]))));
		}
		else
		{
			float tail = w_out[0], wf[4];
			__m128 vw = _mm_mul_ps(_mm_add_ps(v_w_from, _mm_mul_ps(v_w_delta, _mm_set1_ps(t))), _mm_set1_ps(tail));

			_mm_storeu_ps(wf, vw);
			peak = fmaxf(peak, fabsf(tail));
			echo_bus[0][frame] += wf[0];
			echo_bus[1][frame] += wf[1];
			echo_bus[2][frame] += wf[2];
			echo_bus[3][frame] += wf[3];
		}
	}
	_mm256_storeu_ps(net->state, v_state);
	return peak;
}
#endif

#if DSP_HAVE_SSE2
static float tail_run_frames_sse2(struct tail_network *net, const float weights[ECHO_FOA_CHANNELS], float share,
	unsigned long frames, BOOL diffuse)
{
	static const uint32_t k_sign1[4] = { 0u, 0x80000000u, 0u, 0x80000000u };
	static const uint32_t k_sign2[4] = { 0u, 0u, 0x80000000u, 0x80000000u };
	__m128 v_state[2], v_damp[2], v_gain[2];
	__m128 v_sign1 = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)k_sign1));
	__m128 v_sign2 = _mm_castsi128_ps(_mm_loadu_si128((const __m128i *)k_sign2));
	__m128 v_abs_mask = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
	__m128 v_tiny = _mm_set1_ps(1.0e-20f);
	__m128 v_inv_sqrt8 = _mm_set1_ps(0.35355339f);
	__m128 v_w_from = _mm_loadu_ps(net->weights);
	__m128 v_w_delta = _mm_sub_ps(_mm_loadu_ps(weights), v_w_from);
	float peak = 0.0f;
	unsigned long frame;
	int g;

	for (g = 0; g < 2; g++)
	{
		v_state[g] = _mm_loadu_ps(net->state + g * 4);
		v_damp[g] = _mm_loadu_ps(net->damping + g * 4);
		v_gain[g] = _mm_loadu_ps(net->gain + g * 4);
	}
	for (frame = 0; frame < frames; frame++)
	{
		float x = net->sent ? net->send[frame] : 0.0f, t = (float)(frame + 1) * share;
		float w0f[4], w1f[4], fb0[4], fb1[4];
		__m128 v_out[2], w0, w1, vx;
		unsigned long at = net->at, wr = at & (COUPLED_SIZE - 1);

		if (diffuse)
		{
			int k;

			for (k = 0; k < TAIL_DIFFUSERS; k++)
			{
				float *buffer = net->diffusers[k];
				float delayed = buffer[(net->diffusers_at - tail_diffuser_lengths[k]) & 1023];
				float y = delayed - 0.5f * x;

				buffer[net->diffusers_at & 1023] = flush_denormal(x + 0.5f * y);
				x = y;
			}
			net->diffusers_at++;
		}
		for (g = 0; g < 2; g++)
		{
			__m128 vy = _mm_setr_ps(
				net->lines[g * 4 + 0][(at - (unsigned long)coupled_lengths[g * 4 + 0]) & (COUPLED_SIZE - 1)],
				net->lines[g * 4 + 1][(at - (unsigned long)coupled_lengths[g * 4 + 1]) & (COUPLED_SIZE - 1)],
				net->lines[g * 4 + 2][(at - (unsigned long)coupled_lengths[g * 4 + 2]) & (COUPLED_SIZE - 1)],
				net->lines[g * 4 + 3][(at - (unsigned long)coupled_lengths[g * 4 + 3]) & (COUPLED_SIZE - 1)]);

			v_state[g] = dsp_flush4_sse2(_mm_add_ps(vy, _mm_mul_ps(v_damp[g], _mm_sub_ps(v_state[g], vy))),
				v_abs_mask, v_tiny);
			v_out[g] = _mm_mul_ps(v_state[g], v_gain[g]);
		}
		for (g = 0; g < 2; g++)
		{
			__m128 v = v_out[g];
			__m128 a = _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 0, 0));
			__m128 b = _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 1, 1));

			v = _mm_add_ps(a, _mm_xor_ps(b, v_sign1));
			a = _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 0, 1, 0));
			b = _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 2, 3, 2));
			v_out[g] = _mm_add_ps(a, _mm_xor_ps(b, v_sign2));
		}
		w0 = _mm_mul_ps(_mm_add_ps(v_out[0], v_out[1]), v_inv_sqrt8);
		w1 = _mm_mul_ps(_mm_sub_ps(v_out[0], v_out[1]), v_inv_sqrt8);
		_mm_storeu_ps(w0f, w0);
		_mm_storeu_ps(w1f, w1);
		vx = _mm_set1_ps(x);
		_mm_storeu_ps(fb0, _mm_add_ps(w0, vx));
		_mm_storeu_ps(fb1, _mm_add_ps(w1, _mm_xor_ps(vx, v_sign1)));
		net->lines[0][wr] = fb0[0]; net->lines[1][wr] = fb0[1];
		net->lines[2][wr] = fb0[2]; net->lines[3][wr] = fb0[3];
		net->lines[4][wr] = fb1[0]; net->lines[5][wr] = fb1[1];
		net->lines[6][wr] = fb1[2]; net->lines[7][wr] = fb1[3];
		net->at++;
		if (diffuse)
		{
			float dd = net->level * 0.57735027f;

			echo_bus[0][frame] += w0f[1] * net->level;
			echo_bus[1][frame] += w0f[2] * dd;
			echo_bus[2][frame] += w0f[3] * dd;
			echo_bus[3][frame] += w1f[0] * dd;
			peak = fmaxf(peak, fmaxf(fmaxf(fabsf(w0f[1]), fabsf(w0f[2])), fmaxf(fabsf(w0f[3]), fabsf(w1f[0]))));
		}
		else
		{
			float tail = w0f[0], wf[4];
			__m128 vw = _mm_mul_ps(_mm_add_ps(v_w_from, _mm_mul_ps(v_w_delta, _mm_set1_ps(t))), _mm_set1_ps(tail));

			_mm_storeu_ps(wf, vw);
			peak = fmaxf(peak, fabsf(tail));
			echo_bus[0][frame] += wf[0];
			echo_bus[1][frame] += wf[1];
			echo_bus[2][frame] += wf[2];
			echo_bus[3][frame] += wf[3];
		}
	}
	for (g = 0; g < 2; g++)
		_mm_storeu_ps(net->state + g * 4, v_state[g]);
	return peak;
}
#elif DSP_HAVE_NEON
static float tail_run_frames_neon(struct tail_network *net, const float weights[ECHO_FOA_CHANNELS], float share,
	unsigned long frames, BOOL diffuse)
{
	static const uint32_t k_sign1[4] = { 0u, 0x80000000u, 0u, 0x80000000u };
	static const uint32_t k_sign2[4] = { 0u, 0u, 0x80000000u, 0x80000000u };
	float32x4_t v_state[2], v_damp[2], v_gain[2];
	uint32x4_t v_sign1 = vld1q_u32(k_sign1), v_sign2 = vld1q_u32(k_sign2);
	float32x4_t v_tiny = vdupq_n_f32(1.0e-20f), v_zero = vdupq_n_f32(0.0f);
	float32x4_t v_inv_sqrt8 = vdupq_n_f32(0.35355339f);
	float32x4_t v_w_from = vld1q_f32(net->weights);
	float32x4_t v_w_delta = vsubq_f32(vld1q_f32(weights), v_w_from);
	float peak = 0.0f;
	unsigned long frame;
	int g;

	for (g = 0; g < 2; g++)
	{
		v_state[g] = vld1q_f32(net->state + g * 4);
		v_damp[g] = vld1q_f32(net->damping + g * 4);
		v_gain[g] = vld1q_f32(net->gain + g * 4);
	}
	for (frame = 0; frame < frames; frame++)
	{
		float x = net->sent ? net->send[frame] : 0.0f, t = (float)(frame + 1) * share;
		float fb0[4], fb1[4];
		float32x4_t v_out[2], w0, w1, vx;
		unsigned long at = net->at, wr = at & (COUPLED_SIZE - 1);

		if (diffuse)
		{
			int k;

			for (k = 0; k < TAIL_DIFFUSERS; k++)
			{
				float *buffer = net->diffusers[k];
				float delayed = buffer[(net->diffusers_at - tail_diffuser_lengths[k]) & 1023];
				float y = delayed - 0.5f * x;

				buffer[net->diffusers_at & 1023] = flush_denormal(x + 0.5f * y);
				x = y;
			}
			net->diffusers_at++;
		}
		for (g = 0; g < 2; g++)
		{
			float taps[4];
			float32x4_t vy;

			taps[0] = net->lines[g * 4 + 0][(at - (unsigned long)coupled_lengths[g * 4 + 0]) & (COUPLED_SIZE - 1)];
			taps[1] = net->lines[g * 4 + 1][(at - (unsigned long)coupled_lengths[g * 4 + 1]) & (COUPLED_SIZE - 1)];
			taps[2] = net->lines[g * 4 + 2][(at - (unsigned long)coupled_lengths[g * 4 + 2]) & (COUPLED_SIZE - 1)];
			taps[3] = net->lines[g * 4 + 3][(at - (unsigned long)coupled_lengths[g * 4 + 3]) & (COUPLED_SIZE - 1)];
			vy = vld1q_f32(taps);
			v_state[g] = dsp_flush4_neon(vaddq_f32(vy, vmulq_f32(v_damp[g], vsubq_f32(v_state[g], vy))),
				v_tiny, v_zero);
			v_out[g] = vmulq_f32(v_state[g], v_gain[g]);
		}
		for (g = 0; g < 2; g++)
		{
			float32x4_t v = v_out[g];
			float32x4_t a = vtrn1q_f32(v, v);
			float32x4_t b = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(vtrn2q_f32(v, v)), v_sign1));
			float32x4_t swapped;

			v = vaddq_f32(a, b);
			swapped = vextq_f32(v, v, 2);
			v = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(v), v_sign2));
			v_out[g] = vaddq_f32(v, swapped);
		}
		w0 = vmulq_f32(vaddq_f32(v_out[0], v_out[1]), v_inv_sqrt8);
		w1 = vmulq_f32(vsubq_f32(v_out[0], v_out[1]), v_inv_sqrt8);
		vx = vdupq_n_f32(x);
		vst1q_f32(fb0, vaddq_f32(w0, vx));
		vst1q_f32(fb1, vaddq_f32(w1, vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(vx), v_sign1))));
		net->lines[0][wr] = fb0[0]; net->lines[1][wr] = fb0[1];
		net->lines[2][wr] = fb0[2]; net->lines[3][wr] = fb0[3];
		net->lines[4][wr] = fb1[0]; net->lines[5][wr] = fb1[1];
		net->lines[6][wr] = fb1[2]; net->lines[7][wr] = fb1[3];
		net->at++;
		if (diffuse)
		{
			float r1 = vgetq_lane_f32(w0, 1), r2 = vgetq_lane_f32(w0, 2);
			float r3 = vgetq_lane_f32(w0, 3), r4 = vgetq_lane_f32(w1, 0);
			float dd = net->level * 0.57735027f;

			echo_bus[0][frame] += r1 * net->level;
			echo_bus[1][frame] += r2 * dd;
			echo_bus[2][frame] += r3 * dd;
			echo_bus[3][frame] += r4 * dd;
			peak = fmaxf(peak, fmaxf(fmaxf(fabsf(r1), fabsf(r2)), fmaxf(fabsf(r3), fabsf(r4))));
		}
		else
		{
			float tail = vgetq_lane_f32(w0, 0), wf[4];
			float32x4_t vw = vmulq_f32(vaddq_f32(v_w_from, vmulq_f32(v_w_delta, vdupq_n_f32(t))), vdupq_n_f32(tail));

			vst1q_f32(wf, vw);
			peak = fmaxf(peak, fabsf(tail));
			echo_bus[0][frame] += wf[0];
			echo_bus[1][frame] += wf[1];
			echo_bus[2][frame] += wf[2];
			echo_bus[3][frame] += wf[3];
		}
	}
	for (g = 0; g < 2; g++)
		vst1q_f32(net->state + g * 4, v_state[g]);
	return peak;
}
#endif

/* (the mixer's thread) 8-line Hadamard FDN (AVX2 1 x __m256, SSE2 2 x __m128,
ARM64 NEON 2 x float32x4_t, or scalar), encoded into 4-channel SN3D FOA */
static void tail_run(struct tail_network *net, unsigned long frames, BOOL diffuse)
{
	float weights[ECHO_FOA_CHANNELS], share = frames ? 1.0f / (float)frames : 0.0f, peak = 0.0f;
	int line;

	if (!reverb_enabled)
	{
		if (diffuse)
			memset(&room_lines, 0, sizeof(room_lines));
		memset(net, 0, sizeof(*net));
		return;
	}
	if (diffuse && !room_network_off())
	{
		room_run(net, frames);
		return;
	}
	if (net->sent && net->weight > 0.0f)
	{
		float decay = expf(net->log_decay / net->weight), decay_hf = expf(net->log_decay_hf / net->weight);

		decay = decay < 0.1f ? 0.1f : decay > 20.0f ? 20.0f : decay;
		decay_hf = decay_hf < 0.1f ? 0.1f : decay_hf > 1.0f ? 1.0f : decay_hf;
		if (fabsf(decay - net->decay) > 0.02f * net->decay || fabsf(decay_hf - net->decay_hf) > 0.02f)
		{
			float cosine = frequency_cosine(environment.flHFReference), squares = 0.0f;

			for (line = 0; line < COUPLED_LINES; line++)
			{
				float seconds = (float)coupled_lengths[line] / OUTPUT_RATE;
				float gain = powf(10.0f, -3.0f * seconds / decay), high = powf(10.0f, -3.0f * seconds / (decay * decay_hf));

				net->gain[line] = gain;
				net->damping[line] = lowpass_coefficient(high / gain, cosine);
				squares += gain * gain;
			}
			squares /= COUPLED_LINES;
			net->level = sqrtf((1.0f - squares) / squares);
			net->decay = decay;
			net->decay_hf = decay_hf;
		}
		foa_encode_direction(net->direction, weights);
		if (!net->active)
			memcpy(net->weights, weights, sizeof(weights));
		net->active = TRUE;
		net->quiet = 0;
	}
	else
		memcpy(weights, net->weights, sizeof(weights));
#if DSP_HAVE_AVX2
	if (dsp_cpu_has_avx2())
		peak = tail_run_frames_avx2(net, weights, share, frames, diffuse);
	else
#endif
#if DSP_HAVE_SSE2
		peak = tail_run_frames_sse2(net, weights, share, frames, diffuse);
#elif DSP_HAVE_NEON
		peak = tail_run_frames_neon(net, weights, share, frames, diffuse);
#else
	{
		unsigned long frame;
		int ch;

		for (frame = 0; frame < frames; frame++)
		{
			float out[COUPLED_LINES], a, b, c, d, e, f, g, h, tail = 0.0f, x = net->sent ? net->send[frame] : 0.0f;
			float t = (float)(frame + 1) * share;

			if (diffuse)
			{
				int k;

				for (k = 0; k < TAIL_DIFFUSERS; k++)
				{
					float *buffer = net->diffusers[k];
					float delayed = buffer[(net->diffusers_at - tail_diffuser_lengths[k]) & 1023];
					float y = delayed - 0.5f * x;

					buffer[net->diffusers_at & 1023] = flush_denormal(x + 0.5f * y);
					x = y;
				}
				net->diffusers_at++;
			}
			for (line = 0; line < COUPLED_LINES; line++)
			{
				float y = net->lines[line][(net->at - (unsigned long)coupled_lengths[line]) & (COUPLED_SIZE - 1)];

				net->state[line] = flush_denormal(y + net->damping[line] * (net->state[line] - y));
				out[line] = net->state[line] * net->gain[line];
				tail += out[line];
			}
			a = out[0] + out[1]; b = out[0] - out[1]; c = out[2] + out[3]; d = out[2] - out[3];
			e = out[4] + out[5]; f = out[4] - out[5]; g = out[6] + out[7]; h = out[6] - out[7];
			out[0] = a + c; out[2] = a - c; out[1] = b + d; out[3] = b - d;
			out[4] = e + g; out[6] = e - g; out[5] = f + h; out[7] = f - h;
			if (diffuse)
			{
				float r1 = (out[1] + out[5]) * 0.35355339f, r2 = (out[2] + out[6]) * 0.35355339f;
				float r3 = (out[3] + out[7]) * 0.35355339f, r4 = (out[0] - out[4]) * 0.35355339f;
				float dd = net->level * 0.57735027f;

				echo_bus[0][frame] += r1 * net->level;
				echo_bus[1][frame] += r2 * dd;
				echo_bus[2][frame] += r3 * dd;
				echo_bus[3][frame] += r4 * dd;
				peak = fmaxf(peak, fmaxf(fmaxf(fabsf(r1), fabsf(r2)), fmaxf(fabsf(r3), fabsf(r4))));
			}
			for (line = 0; line < 4; line++)
			{
				float p = out[line], q = out[line + 4];

				net->lines[line][net->at & (COUPLED_SIZE - 1)] = (p + q) * 0.35355339f + x;
				net->lines[line + 4][net->at & (COUPLED_SIZE - 1)] = (p - q) * 0.35355339f + (line & 1 ? -x : x);
			}
			net->at++;
			if (diffuse)
				continue;
			tail *= 0.35355339f;
			peak = fmaxf(peak, fabsf(tail));
			for (ch = 0; ch < ECHO_FOA_CHANNELS; ch++)
			{
				float weight = net->weights[ch] + (weights[ch] - net->weights[ch]) * t;

				if (weight != 0.0f)
					echo_bus[ch][frame] += tail * weight;
			}
		}
	}
#endif
	memcpy(net->weights, weights, sizeof(weights));
	echo_bus_used = TRUE;
	if (!net->sent && peak < 1.0e-6f && (net->quiet += frames) > COUPLED_SIZE)
	{
		memset(net->lines, 0, sizeof(net->lines));
		memset(net->state, 0, sizeof(net->state));
		memset(net->diffusers, 0, sizeof(net->diffusers));
		net->active = FALSE;
	}
	net->sent = FALSE;
	net->weight = net->log_decay = net->log_decay_hf = net->log_path = 0.0f;
	memset(net->direction, 0, sizeof(net->direction));
	memset(net->send, 0, sizeof(net->send));
}

static void coupled_run(unsigned long frames)
{
	tail_run(&coupled, frames, FALSE);
}

/* S5: the listener's room shaped by the level (dsound_sdl_set_room_shape):
the game's I3DL2 room with its decay and its high band's ratio moved toward
the room's own (geometrically, by the blend); none set, the game's as it is */
static float room_shape_set[4], room_shape[4];
static BOOL room_shape_changed;
static DSI3DL2LISTENER room_shaped_environment;

static const DSI3DL2LISTENER *room_shaped(const DSI3DL2LISTENER *properties)
{
	float blend = room_shape[3], decay, ratio;

	if (room_shape[0] <= 0.0f || blend <= 0.0f)
		return properties;
	blend = blend > 1.0f ? 1.0f : blend;
	room_shaped_environment = *properties;
	decay = expf((1.0f - blend) * logf(fmaxf(properties->flDecayTime, 0.1f)) + blend * logf(room_shape[0]));
	ratio = expf((1.0f - blend) * logf(fmaxf(properties->flDecayHFRatio, 0.1f)) +
		blend * logf(fmaxf(room_shape[1], 0.05f) / room_shape[0]));
	room_shaped_environment.flDecayTime = decay < 0.1f ? 0.1f : decay > 20.0f ? 20.0f : decay;
	room_shaped_environment.flDecayHFRatio = ratio < 0.1f ? 0.1f : ratio > 2.0f ? 2.0f : ratio;
	return &room_shaped_environment;
}


/* (the mixer's thread) a voice's reflections for frames of its mono signal
(input), into the bus from frame bus_at; restart: the voice starts over, or
its reflections start (its signal before is silence) */
static void echo_mix(struct sdl_stream *stream, const float *input, unsigned long frames, unsigned long bus_at,
	BOOL restart)
{
	const struct voice_acoustic *acoustic = &stream->acoustic;
	long count = acoustic->on ? acoustic->reflection_count : 0, target_delay[VOICE_ACOUSTIC_REFLECTIONS];
	float target_gain[VOICE_ACOUSTIC_REFLECTIONS], target_high[VOICE_ACOUSTIC_REFLECTIONS];
	float target_direction[VOICE_ACOUSTIC_REFLECTIONS][3];
	float right_axis[3], offset[3], attenuation, level, base, cosine, share, tap[MIX_CHUNK_FRAMES];
	unsigned long frame, at;
	BOOL heard = FALSE;
	int reflection, axis;

	if (count > VOICE_ACOUSTIC_REFLECTIONS)
		count = VOICE_ACOUSTIC_REFLECTIONS;
	if (count < 0)
		count = 0;
	if (restart)
	{
		memset(stream->echo, 0, 2 * ECHO_FRAMES * sizeof(float));
		stream->echo_dull = 0.0f;
		stream->echo_at = 0;
	}
	at = stream->echo_at;
	cosine = frequency_cosine(environment.flHFReference);
	/* (the signal, and beside it the signal dulled as the most absorbing
	wall would: a wall's high band a blend of the two, one low pass a voice
	and not one a reflection) */
	{
		float dull_coefficient = lowpass_coefficient(ECHO_DULL_GAIN, cosine), dull = stream->echo_dull;
		float *dulled = stream->echo + ECHO_FRAMES;

		for (frame = 0; frame < frames; frame++)
		{
			unsigned long slot = (at + frame) & (ECHO_FRAMES - 1);
			float x = input[frame];

			dull = flush_denormal(x + dull_coefficient * (dull - x));
			stream->echo[slot] = x;
			dulled[slot] = dull;
		}
		stream->echo_dull = dull;
	}
	/* each reflection's gain of the voice's direct path as it would be in
	the open (its distance rolloff and volume, voice_gains_spread's, without
	what stands in the way: a reflection is of a wall both see) */
	for (axis = 0; axis < 3; axis++)
		offset[axis] = (acoustic->on ? acoustic->position[axis] : stream->position[axis]) - listener.position[axis];
	attenuation = distance_attenuation(stream, sqrtf(dot3(offset, offset)), listener.rolloff_factor);
	level = VOICE_LEVEL_3D * attenuation * stream->volume;
	base = level > 0.0f ? voice_level(level) / level * attenuation * stream->volume * master_volume : 0.0f;
	right_axis[0] = listener.top[1] * listener.front[2] - listener.top[2] * listener.front[1];
	right_axis[1] = listener.top[2] * listener.front[0] - listener.top[0] * listener.front[2];
	right_axis[2] = listener.top[0] * listener.front[1] - listener.top[1] * listener.front[0];
	for (reflection = 0; reflection < VOICE_ACOUSTIC_REFLECTIONS; reflection++)
	{
		if (reflection < count)
		{
			const float *arrival = acoustic->reflection_arrival[reflection];
			long delay = (long)(acoustic->reflection_delay[reflection] * OUTPUT_RATE + 0.5f);
			long longest = ECHO_LONGEST;

			if (acoustic->echo_longest > 0.0f)
			{
				longest = (long)(acoustic->echo_longest * OUTPUT_RATE);
				longest = longest < ECHO_LONGEST ? ECHO_LONGEST : longest > ECHO_FARTHEST ? ECHO_FARTHEST : longest;
			}
			target_delay[reflection] = delay < 1 ? 1 : delay > longest ? longest : delay;
			target_gain[reflection] = base * acoustic->reflection_gain[reflection];
			target_high[reflection] = acoustic->reflection_high[reflection] < 0.0f ? 0.0f :
				acoustic->reflection_high[reflection] > 1.0f ? 1.0f : acoustic->reflection_high[reflection];
			target_direction[reflection][0] = dot3(arrival, right_axis);
			target_direction[reflection][1] = dot3(arrival, listener.top);
			target_direction[reflection][2] = dot3(arrival, listener.front);
		}
		else
		{
			/* (gone: faded out where it was) */
			target_delay[reflection] = stream->echo_delay[reflection];
			target_gain[reflection] = 0.0f;
			target_high[reflection] = stream->echo_high[reflection];
			memcpy(target_direction[reflection], stream->echo_direction[reflection], sizeof(target_direction[0]));
		}
		if (restart || !stream->echo_on)
		{
			stream->echo_delay[reflection] = target_delay[reflection];
			stream->echo_gain[reflection] = target_gain[reflection];
			stream->echo_high[reflection] = target_high[reflection];
			memcpy(stream->echo_direction[reflection], target_direction[reflection], sizeof(target_direction[0]));
		}
	}
	share = frames ? 1.0f / (float)frames : 0.0f;
	for (reflection = 0; reflection < VOICE_ACOUSTIC_REFLECTIONS; reflection++)
	{
		float gain = stream->echo_gain[reflection], end_gain = target_gain[reflection];
		float high = stream->echo_high[reflection], end_high = target_high[reflection];
		float from_weights[ECHO_FOA_CHANNELS], to_weights[ECHO_FOA_CHANNELS];
		const float *from = stream->echo_direction[reflection], *to = target_direction[reflection];
		const float *signal = stream->echo, *dulled = stream->echo + ECHO_FRAMES;
		unsigned long delay = (unsigned long)stream->echo_delay[reflection];
		unsigned long end_delay = (unsigned long)target_delay[reflection];
		int ch;

		if (gain != 0.0f || end_gain != 0.0f)
		{
			float bright = gain * high, dim = gain * (1.0f - high);

			if (delay == end_delay && gain == end_gain && high == end_high)
			{
				/* (held: the common case, vectorized 4-wide dsp_v4f in runs the
				ring does not wrap within) */
				for (frame = 0; frame < frames;)
				{
					unsigned long slot = (at + frame - delay) & (ECHO_FRAMES - 1), run = ECHO_FRAMES - slot, n = 0;
					const float *a = signal + slot, *b = dulled + slot;
					float *out = tap + frame;

					if (run > frames - frame)
						run = frames - frame;
#if DSP_HAVE_SIMD
					{
						dsp_v4f vb = dsp_splat4(bright), vd = dsp_splat4(dim);

						for (; n + 4 <= run; n += 4)
							dsp_storeu4(out + n, vb * dsp_loadu4(a + n) + vd * dsp_loadu4(b + n));
					}
#endif
					for (; n < run; n++)
						out[n] = bright * a[n] + dim * b[n];
					frame += run;
				}
			}
			else
			{
				/* (changed: the old reflection crossfaded to the new over the
				mix) */
				float end_bright = end_gain * end_high, end_dim = end_gain * (1.0f - end_high);

				for (frame = 0; frame < frames; frame++)
				{
					float t = (float)(frame + 1) * share;
					unsigned long slot = (at + frame - delay) & (ECHO_FRAMES - 1);
					unsigned long end_slot = (at + frame - end_delay) & (ECHO_FRAMES - 1);

					tap[frame] = (bright * signal[slot] + dim * dulled[slot]) * (1.0f - t) +
						(end_bright * signal[end_slot] + end_dim * dulled[end_slot]) * t;
				}
			}
			/* (Upgrade #4B + #4C: encode into 4-channel SN3D FOA, vectorized) */
			foa_encode_direction(from, from_weights);
			foa_encode_direction(to, to_weights);
			for (ch = 0; ch < ECHO_FOA_CHANNELS; ch++)
			{
				float weight = from_weights[ch], end_weight = to_weights[ch];
				float *bus = echo_bus[ch] + bus_at;

				if (weight == 0.0f && end_weight == 0.0f)
					continue;
				if (weight == end_weight)
				{
					frame = 0;
#if DSP_HAVE_SIMD
					{
						dsp_v4f vw = dsp_splat4(weight);

						for (; frame + 4 <= frames; frame += 4)
							dsp_storeu4(bus + frame, dsp_loadu4(bus + frame) + dsp_loadu4(tap + frame) * vw);
					}
#endif
					for (; frame < frames; frame++)
						bus[frame] += tap[frame] * weight;
				}
				else
				{
					float step = (end_weight - weight) * share;

					frame = 0;
#if DSP_HAVE_SIMD
					{
						dsp_v4f vw = dsp_set4(weight + step, weight + 2.0f * step, weight + 3.0f * step, weight + 4.0f * step);
						dsp_v4f vstep4 = dsp_splat4(4.0f * step);

						for (; frame + 4 <= frames; frame += 4)
						{
							dsp_storeu4(bus + frame, dsp_loadu4(bus + frame) + dsp_loadu4(tap + frame) * vw);
							vw += vstep4;
						}
					}
#endif
					for (; frame < frames; frame++)
						bus[frame] += tap[frame] * (weight + step * (float)(frame + 1));
				}
			}
			heard = TRUE;
		}
		stream->echo_delay[reflection] = target_delay[reflection];
		stream->echo_gain[reflection] = end_gain;
		stream->echo_high[reflection] = end_high;
		memcpy(stream->echo_direction[reflection], to, sizeof(target_direction[0]));
	}
	/* S5: its share of the other room's tail, from the way it arrives */
	{
		float wanted = reverb_enabled && acoustic->on && acoustic->coupled_gain > 0.0f ?
			base * fminf(acoustic->coupled_gain, 1.0f) : 0.0f;
		float from = restart || !stream->echo_on ? wanted : stream->coupled_now;

		if (from != 0.0f || wanted != 0.0f)
		{
			float *send = coupled.send + bus_at, size = sqrtf(dot3(offset, offset));

			if (from == wanted)
				dsp_mac_const_block(send, input, wanted, frames);
			else
				for (frame = 0; frame < frames; frame++)
					send[frame] += input[frame] * (from + (wanted - from) * (float)(frame + 1) * share);
			if (wanted > 0.0f && size > 1e-6f)
			{
				coupled.direction[0] += wanted * dot3(offset, right_axis) / size;
				coupled.direction[1] += wanted * dot3(offset, listener.top) / size;
				coupled.direction[2] += wanted * dot3(offset, listener.front) / size;
				coupled.weight += wanted;
				coupled.log_decay += wanted * logf(fmaxf(acoustic->coupled_decay, 0.1f));
				coupled.log_decay_hf += wanted * logf(fmaxf(acoustic->coupled_decay_hf, 0.05f));
			}
			coupled.sent = TRUE;
			heard = TRUE;
		}
		stream->coupled_now = wanted;
	}
	/* inhouse: its share of the listener's own room's tail, the diffuse
	field's energy over its direct sound's in the open at its distance
	(16 pi r^2 / A; within its minimum distance, where its direct level
	stops rising, at that) */
	{
		float wanted = 0.0f, from, bright = 1.0f;

		if (reverb_enabled && acoustic->on && acoustic->late_area > 0.0f && acoustic->late_decay > 0.0f)
		{
			float distance = sqrtf(dot3(offset, offset)), ratio;

			if (distance < stream->minimum_distance)
				distance = stream->minimum_distance;
			distance *= LATE_METRES_PER_UNIT;
			/* (clarity F2: of the power it radiates all round, a gun's or a
			talker's less than it sends ahead; its high band less again, the
			signal blended with its dulled copy, as a reflection's is) */
			ratio = 50.2654825f * distance * distance / acoustic->late_area *
				powf(10.0f, acoustic->late_power / 10.0f);
			wanted = base * sqrtf(ratio < LATE_RATIO_MOST ? ratio : LATE_RATIO_MOST) *
				gain_from_millibels((long)acoustic->late_trim);
			if (acoustic->late_power_hf < acoustic->late_power)
			{
				float high = powf(10.0f, (acoustic->late_power_hf - acoustic->late_power) / 20.0f);

				bright = (high - ECHO_DULL_GAIN) / (1.0f - ECHO_DULL_GAIN);
				bright = bright < 0.0f ? 0.0f : bright;
			}
		}
		from = restart || !stream->echo_on ? wanted : stream->late_now;
		if (from != 0.0f || wanted != 0.0f)
		{
			float *send = room_tail.send + bus_at;

			if (bright < 1.0f)
			{
				const float *dulled = stream->echo + ECHO_FRAMES;

				for (frame = 0; frame < frames; frame++)
					send[frame] += (bright * input[frame] + (1.0f - bright) * dulled[(at + frame) & (ECHO_FRAMES - 1)]) *
						(from + (wanted - from) * (float)(frame + 1) * share);
			}
			else if (from == wanted)
				dsp_mac_const_block(send, input, wanted, frames);
			else
				for (frame = 0; frame < frames; frame++)
					send[frame] += input[frame] * (from + (wanted - from) * (float)(frame + 1) * share);
			if (wanted > 0.0f)
			{
				room_tail.weight += wanted;
				room_tail.log_decay += wanted * logf(fmaxf(acoustic->late_decay, 0.1f));
				room_tail.log_decay_hf += wanted * logf(fmaxf(acoustic->late_decay_hf, 0.05f));
				room_tail.log_path += wanted * logf(fmaxf(acoustic->late_path > 0.0f ? acoustic->late_path :
					343.0f * ROOM_LENGTHS_MEAN, 0.5f));
				room_tail.direction[0] += wanted * dot3(acoustic->late_direction, right_axis);
				room_tail.direction[1] += wanted * dot3(acoustic->late_direction, listener.top);
				room_tail.direction[2] += wanted * dot3(acoustic->late_direction, listener.front);
			}
			room_tail.sent = TRUE;
			heard = TRUE;
		}
		stream->late_now = wanted;
	}
	stream->echo_at = at + frames;
	/* (on while it has reflections or a share of a tail, or one is still
	fading out) */
	stream->echo_on = count > 0 || heard;
	echo_bus_used = echo_bus_used || heard;
}

/* Upgrade #4B: precompute 4 pre-summed 96-tap FOA-to-Binaural FIR kernels
from the symmetric 12-vertex icosahedron with max-rE weights (g_W = 1,
g_XYZ = 1/sqrt(3) -> 3 * g_XYZ / 12 = sqrt(3)/12) and shared diffuse-field
equalization (preserving ITD, ILD, and uniform 3D spherical imaging while
keeping high-frequency response flat across 20 Hz - 20 kHz) */
static void foa_binaural_build(void)
{
	enum { FOA_FFT = 256 };
	double k_re[ECHO_FOA_CHANNELS][2][FOA_FFT], k_im[ECHO_FOA_CHANNELS][2][FOA_FFT];
	double p_ref[FOA_FFT / 2 + 1];
	int v, ch, ear, n;
	unsigned long k;

	memset(k_re, 0, sizeof(k_re));
	memset(k_im, 0, sizeof(k_im));
	memset(p_ref, 0, sizeof(p_ref));
	for (v = 0; v < ECHO_ICO_VERTICES; v++)
	{
		const float *d = foa_ico_vertices[v];
		struct hrtf_parameters placed, current;
		float kept[2][HRTF_FRAMES], fir_in[HRTF_FRAMES];
		float impulse[FOA_HRTF_TAPS], heard[FOA_HRTF_TAPS * 2];
		double weights[ECHO_FOA_CHANNELS];

		memset(&placed, 0, sizeof(placed));
		memset(kept, 0, sizeof(kept));
		memset(fir_in, 0, sizeof(fir_in));
		memset(impulse, 0, sizeof(impulse));
		memset(heard, 0, sizeof(heard));
		hrtf_fir_place_into(d[0], d[1], d[2], 100.0f, 10.0f, FALSE, &placed);
		placed.gain = 1.0f;
		placed.pair[0] = 1.0f;
		placed.pair[1] = 0.0f;
		current = placed;
		impulse[0] = 1.0f;
		hrtf_fir_run(&current, kept, fir_in, impulse, heard, FOA_HRTF_TAPS, 0, &placed, 1.0f, 0.0f, 1.0f);
		/* max-rE FOA weights: (1/12) * [1, sqrt(3)*vx, sqrt(3)*vy, sqrt(3)*vz] */
		weights[0] = 1.0 / 12.0;
		weights[1] = 0.14433756729740644 * (double)d[0];
		weights[2] = 0.14433756729740644 * (double)d[1];
		weights[3] = 0.14433756729740644 * (double)d[2];
		for (ear = 0; ear < 2; ear++)
		{
			double hr[FOA_FFT], hi[FOA_FFT];

			memset(hr, 0, sizeof(hr));
			memset(hi, 0, sizeof(hi));
			for (n = 0; n < FOA_HRTF_TAPS; n++)
			{
				double s = (double)heard[n * 2 + ear];

				hr[n] = s;
				for (ch = 0; ch < ECHO_FOA_CHANNELS; ch++)
					k_re[ch][ear][n] += weights[ch] * s;
			}
			hrtf_fit_fft(hr, hi, FOA_FFT);
			for (k = 0; k <= FOA_FFT / 2; k++)
				p_ref[k] += (hr[k] * hr[k] + hi[k] * hi[k]) / (2.0 * ECHO_ICO_VERTICES);
		}
	}
	for (ch = 0; ch < ECHO_FOA_CHANNELS; ch++)
		for (ear = 0; ear < 2; ear++)
			hrtf_fit_fft(k_re[ch][ear], k_im[ch][ear], FOA_FFT);
	/* shared diffuse-field EQ across all 4 FOA channels (cancels virtual-speaker
	phase rolloff above 1.5 kHz without altering ITD/ILD/imaging) */
	for (k = 0; k <= FOA_FFT / 2; k++)
	{
		double p_dec = 0.0, eq;

		for (ear = 0; ear < 2; ear++)
		{
			double w0 = k_re[0][ear][k] * k_re[0][ear][k] + k_im[0][ear][k] * k_im[0][ear][k];
			double d1 = k_re[1][ear][k] * k_re[1][ear][k] + k_im[1][ear][k] * k_im[1][ear][k];
			double d2 = k_re[2][ear][k] * k_re[2][ear][k] + k_im[2][ear][k] * k_im[2][ear][k];
			double d3 = k_re[3][ear][k] * k_re[3][ear][k] + k_im[3][ear][k] * k_im[3][ear][k];

			p_dec += 0.5 * (w0 + (d1 + d2 + d3) / 3.0);
		}
		eq = sqrt(p_ref[k] / (p_dec + 1.0e-6));
		if (eq > 4.0)
			eq = 4.0;
		else if (eq < 0.5)
			eq = 0.5;
		for (ch = 0; ch < ECHO_FOA_CHANNELS; ch++)
			for (ear = 0; ear < 2; ear++)
			{
				k_re[ch][ear][k] *= eq;
				k_im[ch][ear][k] *= eq;
				if (k > 0 && k < FOA_FFT / 2)
				{
					k_re[ch][ear][FOA_FFT - k] = k_re[ch][ear][k];
					k_im[ch][ear][FOA_FFT - k] = -k_im[ch][ear][k];
				}
			}
	}
	for (ch = 0; ch < ECHO_FOA_CHANNELS; ch++)
		for (ear = 0; ear < 2; ear++)
		{
			for (k = 0; k < FOA_FFT; k++)
				k_im[ch][ear][k] = -k_im[ch][ear][k];
			hrtf_fit_fft(k_re[ch][ear], k_im[ch][ear], FOA_FFT);
			for (n = 0; n < FOA_HRTF_TAPS; n++)
			{
				double tap = k_re[ch][ear][n] / (double)FOA_FFT * 0.7071067811865475;

				if (n >= FOA_HRTF_TAPS - 8)
				{
					double u = (double)(n - (FOA_HRTF_TAPS - 8) + 1) / 9.0;

					tap *= 0.5 + 0.5 * cos(HRTF_FIT_PI * u);
				}
				foa_hrtf[ch][ear][FOA_HRTF_TAPS - 1 - n] = (float)tap;
			}
		}
}

/* Upgrade #4B + #4C: run 4 block-vectorized dual-ear 96-tap FOA-to-Binaural
FIR filters (AVX2 4-frame blocked, SSE2 4-frame blocked, ARM64 NEON, scalar) */
static void foa_binaural_run(const float bus[ECHO_FOA_CHANNELS][MIX_CHUNK_FRAMES],
	float hist[ECHO_FOA_CHANNELS][FOA_HRTF_TAPS - 1 + MIX_CHUNK_FRAMES], float *output, unsigned long frames)
{
	int ch;

	for (ch = 0; ch < ECHO_FOA_CHANNELS; ch++)
	{
		float *h = hist[ch];
		const float *k0 = foa_hrtf[ch][0], *k1 = foa_hrtf[ch][1];

		memcpy(h + (FOA_HRTF_TAPS - 1), bus[ch], frames * sizeof(float));
		if (hrtf_at_rest(h, (unsigned long)(FOA_HRTF_TAPS - 1) + frames))
			continue;
		dsp_fir2_accum_interleaved(h, k0, k1, output, frames, FOA_HRTF_TAPS);
		memmove(h, h + frames, (FOA_HRTF_TAPS - 1) * sizeof(float));
	}
}

/* decode 4-channel FOA bus to 8-vertex cube speakers (legacy 9-band HRTF fallback) */
static void foa_cube_hrtf_run(const float bus[ECHO_FOA_CHANNELS][MIX_CHUNK_FRAMES],
	struct echo_speaker speakers[ECHO_CUBE_SPEAKERS], float *output, unsigned long frames)
{
	float cube_signal[MIX_CHUNK_FRAMES];
	int speaker;
	unsigned long frame;

	for (speaker = 0; speaker < ECHO_CUBE_SPEAKERS; speaker++)
	{
		struct echo_speaker *at = &speakers[speaker];
		struct hrtf_parameters held = at->hrtf;
		float sx = (speaker & 1) ? -0.125f : 0.125f;
		float sy = (speaker & 2) ? -0.125f : 0.125f;
		float sz = (speaker & 4) ? -0.125f : 0.125f;

		frame = 0;
#if DSP_HAVE_SIMD
		{
			dsp_v4f vw = dsp_splat4(0.125f), vx = dsp_splat4(sx), vy = dsp_splat4(sy), vz = dsp_splat4(sz);

			for (; frame + 4 <= frames; frame += 4)
			{
				dsp_v4f s = vw * dsp_loadu4(bus[0] + frame) + vx * dsp_loadu4(bus[1] + frame) +
					vy * dsp_loadu4(bus[2] + frame) + vz * dsp_loadu4(bus[3] + frame);

				dsp_storeu4(cube_signal + frame, s);
			}
		}
#endif
		for (; frame < frames; frame++)
			cube_signal[frame] = 0.125f * bus[0][frame] + sx * bus[1][frame] + sy * bus[2][frame] + sz * bus[3][frame];
		hrtf_run(&at->hrtf, at->kept, at->bands, cube_signal, output, frames, 0, &held, 1.0f, 0.0f, 1.0f);
	}
}

/* decode 4-channel FOA bus directly via 4 x output_channels speaker matrix */
static void foa_speaker_run(const float bus[ECHO_FOA_CHANNELS][MIX_CHUNK_FRAMES], float *output, unsigned long frames)
{
	unsigned long frame, channel;

	for (frame = 0; frame < frames; frame++)
	{
		float w = bus[0][frame], r = bus[1][frame], u = bus[2][frame], a = bus[3][frame];
		float *dst = output + frame * output_channels;

		for (channel = 0; channel < output_channels; channel++)
		{
			dst[channel] += w * foa_speaker_matrix[0][channel] + r * foa_speaker_matrix[1][channel] +
				u * foa_speaker_matrix[2][channel] + a * foa_speaker_matrix[3][channel];
		}
	}
}

/* (the mixer's thread) the 4-channel FOA echo & tail buses decoded, added to
output, and cleared */
static void echo_decode(float *output, unsigned long frames)
{
	BOOL use_foa_fir;
	int speaker;

	if (frames > MIX_CHUNK_FRAMES)
		frames = MIX_CHUNK_FRAMES;
	if (reverb_enabled)
	{
		if (coupled.active || coupled.sent)
			coupled_run(frames);
		if (room_tail.active || room_tail.sent)
			tail_run(&room_tail, frames, TRUE);
	}
	else
	{
		if (coupled.active || coupled.sent)
			memset(&coupled, 0, sizeof(coupled));
		if (room_tail.active || room_tail.sent || room_lines.active)
		{
			memset(&room_tail, 0, sizeof(room_tail));
			memset(&room_lines, 0, sizeof(room_lines));
		}
	}
	use_foa_fir = hrtf_enabled && output_channels == 2 && hrtf_fir_active();
	if (!echo_placed || echo_placed_channels != output_channels || echo_placed_hrtf != hrtf_enabled ||
		echo_placed_fir != use_foa_fir || echo_placed_fir_serial != hrtf_fir_serial ||
		echo_placed_diffuse_eq != diffuse_eq_on || echo_placed_elevation_cues != elevation_cues_on ||
		echo_placed_transaural != transaural_mixing)
	{
		memset(foa_speaker_matrix, 0, sizeof(foa_speaker_matrix));
		if (use_foa_fir)
		{
			foa_binaural_build();
			memset(foa_echo_hist, 0, sizeof(foa_echo_hist));
			memset(foa_tail_hist, 0, sizeof(foa_tail_hist));
		}
		for (speaker = 0; speaker < ECHO_CUBE_SPEAKERS; speaker++)
		{
			struct echo_speaker *at = &echo_speakers[speaker];
			const float *d = foa_cube_directions[speaker];
			float horizontal = sqrtf(d[0] * d[0] + d[2] * d[2]);
			float pan = horizontal > 1.0e-4f ? d[0] / horizontal * 0.75f : 0.0f;
			float angle = (pan + 1.0f) * 0.25f * 3.14159265f;
			float signs[ECHO_FOA_CHANNELS];
			int ch;

			signs[0] = 0.125f;
			signs[1] = (speaker & 1) ? -0.125f : 0.125f;
			signs[2] = (speaker & 2) ? -0.125f : 0.125f;
			signs[3] = (speaker & 4) ? -0.125f : 0.125f;
			if (speaker_panned)
				speaker_pan(d[0], d[1], d[2], 0.0f, at->pair);
			else
				surround_split(d[0], d[1], d[2], at->pair);
			at->left = cosf(angle);
			at->right = sinf(angle);
			memset(&at->hrtf, 0, sizeof(at->hrtf));
			memset(at->kept, 0, sizeof(at->kept));
			memset(at->bands, 0, sizeof(at->bands));
			if (hrtf_enabled && !use_foa_fir)
			{
				hrtf_place(d[0], d[1], output_channels == 6 ? fabsf(d[2]) : d[2], 100.0f,
					output_channels == 6 && d[2] < 0.0f, &at->hrtf);
				at->hrtf.gain = 0.70710678f;
				at->hrtf.pair[0] = at->pair[0];
				at->hrtf.pair[1] = at->pair[1];
			}
			if (speaker_panned)
			{
				unsigned long out_ch;

				for (ch = 0; ch < ECHO_FOA_CHANNELS; ch++)
					for (out_ch = 0; out_ch < output_channels; out_ch++)
						foa_speaker_matrix[ch][out_ch] += signs[ch] * at->pair[out_ch];
			}
			else if (output_channels == 6)
			{
				for (ch = 0; ch < ECHO_FOA_CHANNELS; ch++)
				{
					foa_speaker_matrix[ch][0] += signs[ch] * at->left * at->pair[0];
					foa_speaker_matrix[ch][1] += signs[ch] * at->right * at->pair[0];
					foa_speaker_matrix[ch][4] += signs[ch] * at->left * at->pair[1];
					foa_speaker_matrix[ch][5] += signs[ch] * at->right * at->pair[1];
				}
			}
		}
		if (!speaker_panned && output_channels == 2)
		{
			/* stereo max-rE FOA speaker matrix: L = 0.7071*(W - 0.5774*R), R = 0.7071*(W + 0.5774*R) */
			foa_speaker_matrix[0][0] = 0.70710678f;
			foa_speaker_matrix[0][1] = 0.70710678f;
			foa_speaker_matrix[1][0] = -0.70710678f * 0.57735027f;
			foa_speaker_matrix[1][1] = 0.70710678f * 0.57735027f;
		}
		memcpy(tail_speakers, echo_speakers, sizeof(tail_speakers));
		echo_placed = TRUE;
		echo_placed_channels = output_channels;
		echo_placed_hrtf = hrtf_enabled;
		echo_placed_fir = use_foa_fir;
		echo_placed_fir_serial = hrtf_fir_serial;
		echo_placed_diffuse_eq = diffuse_eq_on;
		echo_placed_elevation_cues = elevation_cues_on;
		echo_placed_transaural = transaural_mixing;
	}
	if (use_foa_fir)
		foa_binaural_run(echo_bus, foa_echo_hist, output, frames);
	else if (hrtf_enabled)
		foa_cube_hrtf_run(echo_bus, echo_speakers, output, frames);
	else
		foa_speaker_run(echo_bus, output, frames);
	memset(echo_bus, 0, sizeof(echo_bus));
	echo_bus_was_used = echo_bus_used;
	echo_bus_used = FALSE;
	/* (survey #14: the room's tail at the two ears, made as alike by band
	as a diffuse field's, then added) */
	if ((tail_bus_used || tail_bus_was_used) && output_channels == 2)
	{
		memset(tail_out, 0, sizeof(float) * 2 * frames);
		if (use_foa_fir)
			foa_binaural_run(tail_bus, foa_tail_hist, tail_out, frames);
		else if (hrtf_enabled)
			foa_cube_hrtf_run(tail_bus, tail_speakers, tail_out, frames);
		else
			foa_speaker_run(tail_bus, tail_out, frames);
		tail_ears_run(tail_out, frames);
		dsp_add_block(output, tail_out, 2 * frames);
	}
	memset(tail_bus, 0, sizeof(tail_bus));
	tail_bus_was_used = tail_bus_used;
	tail_bus_used = FALSE;
}

/* mixes one voice into output (frames of output_channels floats), and into
the reverb's send (frames of mono) */
/* inhouse (survey #12): the ground's dip, a bell (Simper's trapezoidal
state variable filter, Q 1.4): x and its band, gained by boost (its gain
less 1, times 1 / Q) */
#define GROUND_Q 1.4f

static float ground_bell(float x, float *state, const float *coefficients, float boost)
{
	float v3 = x - state[1];
	float v1 = coefficients[0] * state[0] + coefficients[1] * v3;
	float v2 = state[1] + coefficients[1] * state[0] + coefficients[2] * v3;

	state[0] = flush_denormal(2.0f * v1 - state[0]);
	state[1] = flush_denormal(2.0f * v2 - state[1]);
	return x + boost * v1;
}

static void mix_voice(struct sdl_stream *stream, float *output, float *send, unsigned long frames)
{
	float ground, ramp_ground, ground_coefficients[3];
	BOOL grounded;
	double step, target_step, ramp_step;
	float target_left, target_right, target_room, left, right, room, ramp_left, ramp_right, ramp_room, scale;
	float target_direct_lowpass, target_room_lowpass, direct_lowpass, room_lowpass;
	float ramp_direct_lowpass, ramp_room_lowpass, share;
	float direct_state[2], room_state;
	long width;
	unsigned long frame, ramp_frames;
	/* (a stereo voice of a sound in the world: spread, each channel its own
	way (the stereo spread; its right channel's gains, second, and the
	direct path its way through the HRTF takes), or its channels mixed to
	one, which it plays as a mono 3D voice does, voice_in_world) */
	BOOL spread, downmixed, one_channel;
	struct spread_gains second;
	float second_left, second_right, ramp_second_left, ramp_second_right;
	float hrtf_second_direct[MIX_CHUNK_FRAMES];
	/* (through the HRTF: whether it may take the voice, and whether its
	filters run in this mix; how much of the voice they play, at the start,
	the end and a frame's step; its parameters, and the direct path the
	HRTF takes, hrtf_process) */
	BOOL hrtf_on, hrtf_running;
	float hrtf_mix, hrtf_mix_end, ramp_hrtf_mix, hrtf_mix_start;
	struct hrtf_parameters target_hrtf;
	float hrtf_direct[MIX_CHUNK_FRAMES];
	/* on 5.1, the speakers' gains (voice_surround_gains) */
	BOOL surround = output_channels >= 6, surround_heard = FALSE;
	float target_surround[2][MAXIMUM_OUTPUT_CHANNELS], surround_gains[2][MAXIMUM_OUTPUT_CHANNELS];
	float ramp_surround[2][MAXIMUM_OUTPUT_CHANNELS], pair[MAXIMUM_OUTPUT_CHANNELS];
	unsigned long speaker;
	/* (audio.propagation "enhanced": its early reflections (echo_mix) from
	its mono signal, into the bus at the mix's frame of send; restarting) */
	BOOL echoing, echo_restart;
	float echo_input[MIX_CHUNK_FRAMES];

	if (stream->paused || !stream->mixing_count || !stream->sample_rate)
		return;
	/* (at most MIX_CHUNK_FRAMES at a time: the HRTF's direct path) */
	if (frames > MIX_CHUNK_FRAMES)
	{
		mix_voice(stream, output, send, MIX_CHUNK_FRAMES);
		mix_voice(stream, output + MIX_CHUNK_FRAMES * output_channels, send + MIX_CHUNK_FRAMES,
			frames - MIX_CHUNK_FRAMES);
		return;
	}
	target_step = (double)(stream->frequency ? stream->frequency : stream->sample_rate) / OUTPUT_RATE *
		doppler_heard(stream);
	/* (the step ramps from the last mix's to it, as the gains do) */
	step = stream->gains_valid ? stream->current_step : target_step;
	scale = resampler_scale(step > target_step ? step : target_step);
	width = (long)ceilf(RESAMPLER_ZERO_CROSSINGS / scale);
	/* a voice that ran dry and stopped (below) starts over once it has
	frames again: stream_process starts over only a stream with no packets,
	and the next can come before the finished ones are completed */
	if (stream->silence > (unsigned long)(2 * width))
	{
		if (!voice_has_frames(stream))
			return;
		if (mix_profile_on)
			mix_profile.started++;
		resampler_reset(stream);
		stream->gains_valid = FALSE;
		step = target_step;
		scale = resampler_scale(step);
		width = (long)ceilf(RESAMPLER_ZERO_CROSSINGS / scale);
	}
	/* (inhouse, survey #11: a far voice starting is held until its sound
	arrives, the rest of the mix played from there) */
	if (stream->arrival_pending)
	{
		stream->arrival_pending = FALSE;
		stream->arrival_wait = arrival_frames(stream);
	}
	if (stream->arrival_wait)
	{
		unsigned long held = stream->arrival_wait < frames ? stream->arrival_wait : frames;

		stream->arrival_wait -= held;
		if (held < frames)
			mix_voice(stream, output + held * output_channels, send + held, frames - held);
		return;
	}
	voice_gains_spread(stream, &target_left, &target_right, pair, &target_room, &target_direct_lowpass,
		&target_room_lowpass, &hrtf_on, &target_hrtf, &second);
	spread = second.on;
	echoing = stream->echo && ((stream->acoustic.on && (stream->acoustic.reflection_count > 0 ||
		stream->acoustic.coupled_gain > 0.0f || stream->acoustic.late_area > 0.0f)) || stream->echo_on) &&
		echo_send && send >= echo_send && send + frames <= echo_send + MIX_CHUNK_FRAMES;
	echo_restart = echoing && (!stream->gains_valid || !stream->echo_on);
	downmixed = stream->channels == 2 && voice_in_world(stream) && !spread;
	/* (a wide mono voice, spread, has two sides: mono_width_on) */
	one_channel = (stream->channels == 1 && !spread) || downmixed;
	if (spread && stream->channels == 1 && (!stream->gains_valid || !stream->spread_on))
	{
		memset(stream->width_lines, 0, sizeof(stream->width_lines));
		stream->width_at[0] = stream->width_at[1] = 0;
	}
	if (mix_profile_on)
	{
		mix_profile.mixed++;
		mix_profile.started += !stream->gains_valid;
		mix_profile.silent += !target_left && !target_right && !target_room;
	}
	/* how much of the voice the HRTF plays: towards all of it while it is
	chosen (hrtf_enabled), none otherwise, a frame's share of the crossfade
	each frame (hrtf_mix_step), however many frames the mixes have; a voice
	starting is at once where it is going */
	hrtf_mix = hrtf_on ? stream->hrtf_mix : 0.0f;
	hrtf_mix_end = hrtf_on && hrtf_enabled ? 1.0f : 0.0f;
	if (!stream->gains_valid)
		hrtf_mix = hrtf_mix_end;
	ramp_hrtf_mix = hrtf_mix_end > hrtf_mix ? 1.0f / HRTF_FADE_FRAMES :
		hrtf_mix_end < hrtf_mix ? -1.0f / HRTF_FADE_FRAMES : 0.0f;
	hrtf_running = hrtf_on && (hrtf_mix > 0.0f || hrtf_mix_end > 0.0f);
	/* (its filters start from silence, as the crossfade starts from none
	of them) */
	if (hrtf_running && (!stream->gains_valid || !stream->hrtf_on))
	{
		stream->hrtf_current = target_hrtf;
		memset(stream->hrtf_frames, 0, sizeof(stream->hrtf_frames));
		memset(stream->hrtf_bands, 0, sizeof(stream->hrtf_bands));
		memset(stream->hrtf_fir_in, 0, sizeof(stream->hrtf_fir_in));
	}
	/* (a spread voice's right channel's the same, and once it is spread:
	its gains at once where they are going) */
	if (spread && hrtf_running && (!stream->gains_valid || !stream->hrtf_on || !stream->spread_on))
	{
		stream->hrtf_second_current = second.hrtf;
		memset(stream->hrtf_second_frames, 0, sizeof(stream->hrtf_second_frames));
		memset(stream->hrtf_second_bands, 0, sizeof(stream->hrtf_second_bands));
		memset(stream->hrtf_second_fir_in, 0, sizeof(stream->hrtf_second_fir_in));
	}
	if (spread && (!stream->gains_valid || !stream->spread_on))
	{
		stream->current_second_left = stream->target_second_left = second.left;
		stream->current_second_right = stream->target_second_right = second.right;
	}
	stream->hrtf_on = hrtf_running;
	if (surround)
	{
		voice_surround_gains(stream, target_left, target_right, pair, target_surround);
		/* (a spread voice's right channel from its own place) */
		if (spread && speaker_panned)
		{
			float level = sqrtf(second.left * second.left + second.right * second.right);

			for (speaker = 0; speaker < MAXIMUM_OUTPUT_CHANNELS; speaker++)
				target_surround[1][speaker] = level * second.pair[speaker];
		}
		else if (spread)
		{
			target_surround[1][0] = second.left * second.pair[0];
			target_surround[1][4] = second.left * second.pair[1];
			target_surround[1][1] = second.right * second.pair[0];
			target_surround[1][5] = second.right * second.pair[1];
		}
	}
	/* a voice starting is at once at its gains, step and way through the
	HRTF; a change to any of them, from the last mix's, ramps from where
	they are to the new ones over PARAMETER_RAMP_FRAMES, then holds them: a
	ramp the mix's frames end goes on in the next mix, and one changed
	before its end ramps on from where it was, so that a change takes the
	same frames however many the mixes have */
	if (!stream->gains_valid)
	{
		if (surround)
			memcpy(stream->current_surround, target_surround, sizeof(target_surround));
		stream->current_left = target_left;
		stream->current_right = target_right;
		stream->current_room = target_room;
		stream->current_step = target_step;
		stream->current_direct_lowpass = target_direct_lowpass;
		stream->current_room_lowpass = target_room_lowpass;
		stream->direct_lowpass[0] = stream->direct_lowpass[1] = 0.0f;
		stream->room_lowpass = 0.0f;
		stream->ramp_frames = 0;
		stream->gains_valid = TRUE;
	}
	else if (target_left != stream->target_left || target_right != stream->target_right ||
		target_room != stream->target_room || target_step != stream->target_step ||
		target_direct_lowpass != stream->target_direct_lowpass || target_room_lowpass != stream->target_room_lowpass ||
		(surround && memcmp(target_surround, stream->target_surround, sizeof(target_surround))) ||
		(hrtf_running && memcmp(&target_hrtf, &stream->hrtf_target, sizeof(target_hrtf))) ||
		(spread && (second.left != stream->target_second_left || second.right != stream->target_second_right ||
			(hrtf_running && memcmp(&second.hrtf, &stream->hrtf_second_target, sizeof(second.hrtf))))))
	{
		stream->ramp_frames = PARAMETER_RAMP_FRAMES;
	}
	stream->target_left = target_left;
	stream->target_right = target_right;
	stream->target_room = target_room;
	stream->target_step = target_step;
	stream->target_direct_lowpass = target_direct_lowpass;
	stream->target_room_lowpass = target_room_lowpass;
	if (surround)
		memcpy(stream->target_surround, target_surround, sizeof(target_surround));
	if (hrtf_running)
		stream->hrtf_target = target_hrtf;
	if (spread)
	{
		stream->target_second_left = second.left;
		stream->target_second_right = second.right;
		if (hrtf_running)
			stream->hrtf_second_target = second.hrtf;
	}
	stream->spread_on = spread;
	ramp_frames = stream->ramp_frames;
	share = ramp_frames ? 1.0f / (float)ramp_frames : 0.0f;
	second_left = spread ? stream->current_second_left : 0.0f;
	second_right = spread ? stream->current_second_right : 0.0f;
	ramp_second_left = spread ? (second.left - second_left) * share : 0.0f;
	ramp_second_right = spread ? (second.right - second_right) * share : 0.0f;
	step = stream->current_step;
	ramp_step = ramp_frames ? (target_step - step) / (double)ramp_frames : 0.0;
	left = stream->current_left;
	right = stream->current_right;
	room = stream->current_room;
	direct_lowpass = stream->current_direct_lowpass;
	room_lowpass = stream->current_room_lowpass;
	/* the low passes' states, here while the mix writes the output (which
	the compiler cannot tell from them) */
	direct_state[0] = stream->direct_lowpass[0];
	direct_state[1] = stream->direct_lowpass[1];
	room_state = stream->room_lowpass;
	ramp_left = (target_left - left) * share;
	ramp_right = (target_right - right) * share;
	ramp_room = (target_room - room) * share;
	ramp_direct_lowpass = (target_direct_lowpass - direct_lowpass) * share;
	ramp_room_lowpass = (target_room_lowpass - room_lowpass) * share;
	/* (inhouse, survey #12: the ground's dip, its depth ramped over the
	mix) */
	{
		float target_ground = 0.0f;

		if (stream->acoustic.on && voice_in_world(stream) && stream->acoustic.ground_depth > 0.0f &&
			stream->acoustic.ground_frequency > 0.0f)
		{
			target_ground = powf(10.0f, -stream->acoustic.ground_depth / 20.0f) - 1.0f;
			stream->ground_frequency = stream->acoustic.ground_frequency;
		}
		grounded = (target_ground != 0.0f || stream->current_ground != 0.0f) && stream->ground_frequency > 0.0f;
		ground = stream->current_ground;
		ramp_ground = grounded && frames ? (target_ground - ground) / (float)frames : 0.0f;
		if (grounded)
		{
			float g = tanf(3.14159265f * fminf(stream->ground_frequency, 0.45f * OUTPUT_RATE) / OUTPUT_RATE);
			float k = 1.0f / GROUND_Q;

			ground_coefficients[0] = 1.0f / (1.0f + g * (g + k));
			ground_coefficients[1] = g * ground_coefficients[0];
			ground_coefficients[2] = g * ground_coefficients[1];
		}
		else
			stream->current_ground = 0.0f;
	}
	hrtf_mix_start = hrtf_mix;
	if (surround)
	{
		for (speaker = 0; speaker < MAXIMUM_OUTPUT_CHANNELS; speaker++)
		{
			surround_gains[0][speaker] = stream->current_surround[0][speaker];
			surround_gains[1][speaker] = stream->current_surround[1][speaker];
			ramp_surround[0][speaker] = (target_surround[0][speaker] - surround_gains[0][speaker]) * share;
			ramp_surround[1][speaker] = (target_surround[1][speaker] - surround_gains[1][speaker]) * share;
			/* (a 2D voice may be heard from the center, the backs or the
			LFE alone, its left and right gains 0) */
			if (surround_gains[0][speaker] || surround_gains[1][speaker] || target_surround[0][speaker] ||
				target_surround[1][speaker])
			{
				surround_heard = TRUE;
			}
		}
	}

	for (frame = 0; frame < frames; frame++)
	{
		float sample_left = 0.0f, sample_right = 0.0f;
		long tap;

		/* the frames ahead the low pass reaches; after the last packet,
		silence, until what was taken has played out */
		while ((long)(stream->history_count - stream->center) <= width)
		{
			unsigned long slot = stream->history_count % RESAMPLER_HISTORY;
			float taken[2];

			if (take_frame(stream, taken))
			{
				stream->silence = 0;
			}
			else
			{
				taken[0] = taken[1] = 0.0f;
				stream->silence++;
			}
			stream->history[0][slot] = stream->history[0][slot + RESAMPLER_HISTORY] = taken[0];
			stream->history[1][slot] = stream->history[1][slot + RESAMPLER_HISTORY] = taken[1];
			stream->history_count++;
		}
		if (stream->silence > (unsigned long)(2 * width))
			break;

		if (!echoing && (!left && !right && !room && !ramp_left && !ramp_right && !ramp_room && !surround_heard))
		{
			/* a voice turned all the way down (out of earshot), and not
			sending to the reverb or heard off the walls, only moves on */
		}
		else if (resampler_mode == RESAMPLER_LINEAR)
		{
			/* (the frame the output is at and the next, side by side
			however the ring wraps) */
			const float *left_frames = stream->history[0] + stream->center % RESAMPLER_HISTORY;
			const float *right_frames = stream->history[1] + stream->center % RESAMPLER_HISTORY;
			float fraction = (float)stream->phase;

			sample_left = left_frames[0] + (left_frames[1] - left_frames[0]) * fraction;
			sample_right = right_frames[0] + (right_frames[1] - right_frames[0]) * fraction;
		}
		else if (resampler_mode == RESAMPLER_XBOX)
		{
			/* the Xbox's low pass (direct_phases), never narrowed */
			double position = stream->phase * RESAMPLER_TABLE_STEPS;
			unsigned long row = (unsigned long)position;
			float blend = (float)(position - (double)row);
			unsigned long first = (stream->center + 1 - DIRECT_ZERO_CROSSINGS) % RESAMPLER_HISTORY;

			sample_left = direct_dot(stream->history[0] + first, direct_phases[row], direct_deltas[row], blend);
			sample_right = stream->channels == 1 ? sample_left :
				direct_dot(stream->history[1] + first, direct_phases[row], direct_deltas[row], blend);
		}
		else if (scale == 1.0f)
		{
			double position = stream->phase * RESAMPLER_TABLE_STEPS;
			unsigned long row = (unsigned long)position;
			float blend = (float)(position - (double)row);
			unsigned long first = (stream->center + 1 - RESAMPLER_ZERO_CROSSINGS) % RESAMPLER_HISTORY;

			/* (a mono voice's two channels are the same: take_frame) */
			if (stream->channels == 1)
			{
				sample_left = sample_right = resampler_dot(stream->history[0] + first, resampler_phases[row],
					resampler_deltas[row], blend);
			}
			else
			{
				resampler_dot2(stream->history[0] + first, stream->history[1] + first, resampler_phases[row],
					resampler_deltas[row], blend, &sample_left, &sample_right);
			}
		}
		else
		{
			unsigned long first = (stream->center + 1 - (unsigned long)width) % RESAMPLER_HISTORY;
			const float *left_frames = stream->history[0] + first, *right_frames = stream->history[1] + first;

			for (tap = 1 - width; tap <= width; tap++)
			{
				float weight = scale * resampler_weight(fabsf((float)tap - (float)stream->phase) * scale * RESAMPLER_TABLE_STEPS);

				sample_left += left_frames[tap + width - 1] * weight;
				if (stream->channels == 2)
					sample_right += right_frames[tap + width - 1] * weight;
			}
			if (stream->channels == 1)
				sample_right = sample_left;
		}
		/* (a stereo voice in the world: its channels' mean, both alike as a
		mono voice's are) */
		if (downmixed)
			sample_left = sample_right = 0.5f * (sample_left + sample_right);
		/* (a wide mono voice: its two sides, the second decorrelated, each
		at 1/sqrt 2; its echoes are the voice's own) */
		else if (spread && stream->channels == 1)
		{
			if (echoing)
				echo_input[frame] = sample_left;
			sample_right = 0.70710678f * width_decorrelate(stream, sample_left);
			sample_left *= 0.70710678f;
		}
		/* (spread: each channel at half, so that at one place they are
		their mean) */
		else if (spread)
		{
			sample_left *= 0.5f;
			sample_right *= 0.5f;
		}
		if (echoing && !(spread && stream->channels == 1))
			echo_input[frame] = one_channel ? sample_left : sample_left + sample_right;
		/* the room send, with its own low pass, through the Xbox's resampler
		(send_phases), not the mixer's: the reverb folds the send's top
		octave onto its bottom one, and the Xbox's let through images and
		aliases there that the mixer's takes out (recorded, the cave's
		reverberation of a click was 4 dB louder below 500 Hz at 48 kHz, 3.6
		dB at 44.1 kHz) */
		if (room || ramp_room)
		{
			float mono = send_frame(stream);

			room_state = flush_denormal(mono + room_lowpass * (room_state - mono));
			send[frame] += room_state * room;
		}
		/* the direct path, muffled, or as it is; a mono voice's mix bins or pan
		split it across the speakers */
		if (direct_lowpass || ramp_direct_lowpass)
		{
			sample_left = flush_denormal(sample_left + direct_lowpass * (direct_state[0] - sample_left));
			sample_right = flush_denormal(sample_right + direct_lowpass * (direct_state[1] - sample_right));
		}
		direct_state[0] = sample_left;
		direct_state[1] = sample_right;
		/* (inhouse, survey #12: the ground's dip, after the low pass's
		state) */
		if (grounded)
		{
			float boost = ground / GROUND_Q;

			sample_left = ground_bell(sample_left, stream->ground_state[0], ground_coefficients, boost);
			if (!one_channel)
				sample_right = ground_bell(sample_right, stream->ground_state[1], ground_coefficients, boost);
			ground += ramp_ground;
		}
		if (surround)
		{
			/* the first row's gains take the left (a mono voice's only, or a
			stereo voice's in the world mixed to one) channel; the second the
			right; through the HRTF (hrtf_process, after), the pan's share
			while the choice changes */
				float *speakers = output + frame * output_channels;
			float panned = hrtf_running ? 1.0f - hrtf_mix : 1.0f;
			float first = sample_left * panned;
			float second = (one_channel ? 0.0f : sample_right) * panned;

			if (hrtf_running)
			{
				hrtf_direct[frame] = sample_left;
				hrtf_second_direct[frame] = sample_right;
				hrtf_mix = hrtf_mix_step(hrtf_mix, ramp_hrtf_mix, hrtf_mix_end);
			}
			for (speaker = 0; speaker < output_channels; speaker++)
			{
				speakers[speaker] += first * surround_gains[0][speaker] + second * surround_gains[1][speaker];
				surround_gains[0][speaker] += ramp_surround[0][speaker];
				surround_gains[1][speaker] += ramp_surround[1][speaker];
			}
		}
		else if (hrtf_running)
		{
			/* through the HRTF (hrtf_process, after), crossfaded with the
			pan while the choice changes */
			float panned = 1.0f - hrtf_mix;

			hrtf_direct[frame] = sample_left;
			hrtf_second_direct[frame] = sample_right;
			if (panned > 0.0f)
			{
				output[frame * 2] += sample_left * left * panned;
				output[frame * 2 + 1] += sample_left * right * panned;
				if (spread)
				{
					output[frame * 2] += sample_right * second_left * panned;
					output[frame * 2 + 1] += sample_right * second_right * panned;
				}
			}
			hrtf_mix = hrtf_mix_step(hrtf_mix, ramp_hrtf_mix, hrtf_mix_end);
		}
		else if (one_channel)
		{
			output[frame * 2] += sample_left * left;
			output[frame * 2 + 1] += sample_left * right;
		}
		else if (spread)
		{
			output[frame * 2] += sample_left * left + sample_right * second_left;
			output[frame * 2 + 1] += sample_left * right + sample_right * second_right;
		}
		else
		{
			output[frame * 2] += sample_left * left;
			output[frame * 2 + 1] += sample_right * right;
		}
		left += ramp_left;
		right += ramp_right;
		second_left += ramp_second_left;
		second_right += ramp_second_right;
		room += ramp_room;
		direct_lowpass += ramp_direct_lowpass;
		room_lowpass += ramp_room_lowpass;
		stream->phase += step;
		step += ramp_step;
		while (stream->phase >= 1.0)
		{
			stream->phase -= 1.0;
			stream->center++;
		}
		/* (at the ramp's end, exactly the new ones, held) */
		if (frame + 1 == ramp_frames)
		{
			left = target_left;
			right = target_right;
			room = target_room;
			direct_lowpass = target_direct_lowpass;
			room_lowpass = target_room_lowpass;
			step = target_step;
			second_left = spread ? second.left : 0.0f;
			second_right = spread ? second.right : 0.0f;
			ramp_left = ramp_right = ramp_room = ramp_direct_lowpass = ramp_room_lowpass = 0.0f;
			ramp_second_left = ramp_second_right = 0.0f;
			ramp_step = 0.0;
			if (surround)
			{
				memcpy(surround_gains, target_surround, sizeof(surround_gains));
				memset(ramp_surround, 0, sizeof(ramp_surround));
			}
		}
	}
	stream->direct_lowpass[0] = direct_state[0];
	stream->direct_lowpass[1] = direct_state[1];
	stream->room_lowpass = room_state;
	if (echoing)
		echo_mix(stream, echo_input, frame, (unsigned long)(send - echo_send), echo_restart);
	/* (the frames mixed: all of them, or those before the voice ran dry) */
	if (hrtf_running)
	{
		Uint64 hrtf_began = mix_profile_on ? SDL_GetTicksNS() : 0;

		/* (audio.spatial "transaural": to the canceller's bus) */
		float *heard = transaural_heard(output);

		hrtf_process(stream, hrtf_direct, heard, frame, ramp_frames, &target_hrtf, hrtf_mix_start, ramp_hrtf_mix,
			hrtf_mix_end);
		/* (a spread voice's right channel, its own way) */
		if (spread)
		{
			hrtf_run_ex(&stream->hrtf_second_current, stream->hrtf_second_frames, stream->hrtf_second_bands,
				stream->hrtf_second_fir_in, hrtf_second_direct, heard, frame, ramp_frames, &second.hrtf,
				hrtf_mix_start, ramp_hrtf_mix, hrtf_mix_end);
		}
		if (mix_profile_on)
		{
			mix_profile.parts_ns[_mix_part_hrtf] += SDL_GetTicksNS() - hrtf_began;
			mix_profile.hrtf += spread ? 2 : 1;
		}
	}
	stream->hrtf_mix = hrtf_running ? hrtf_mix : hrtf_mix_end;
	/* where the ramp got to, and the frames of it left */
	stream->current_left = left;
	stream->current_right = right;
	stream->current_room = room;
	if (spread)
	{
		stream->current_second_left = second_left;
		stream->current_second_right = second_right;
	}
	stream->current_step = step;
	stream->current_direct_lowpass = direct_lowpass;
	stream->current_room_lowpass = room_lowpass;
	if (grounded)
		stream->current_ground = ground;
	if (surround)
		memcpy(stream->current_surround, surround_gains, sizeof(surround_gains));
	stream->ramp_frames = ramp_frames > frame ? ramp_frames - frame : 0;
}

/* ---------- reverb

The Xbox ran an I3DL2 reverb on its audio DSP (the effects image the game
downloads), fed by every 3D voice's I3DL2 mix bin. The game sets the listener
properties from the sound environment the camera is in (sound_dsound_xbox.c
dsound_set_listener_properties), and each 3D voice's room send from its
reverb attenuation and occlusion (dsound_channel_set_I3DL2_properties). This
is that DSP program's reverb, as decoded from the image and from the XDK
DirectSound's conversion of the listener properties into its parameters (in
every retail default.xbe), redone in floating point:
	- the send (here the mono bus, the room level and the Room HF low pass
	  already on it) is halved (and turned over at a Room HF of 0, as the
	  DSP's filter word did), and the reverb runs at half the output rate,
	  24 kHz: it takes every other frame and plays each of its frames twice,
	  as the DSP did (no filter either way: the reverberation stops at 12
	  kHz, with the images of the repeat above, and the send's top octave
	  is folded onto its bottom one, which is why a voice at the output's
	  rate sends its frames unfiltered, mix_voice);
	- every delay is a whole number of the DSP's 4-sample words, and the
	  input's delay line is REVERB_INPUT_SIZE long, a longer delay wrapping
	  round it as the DSP's did;
	- the reflections: on each of four channels (front left and right, back
	  left and right), the input the reflections delay after the sound, and
	  again a channel's share of the reverb delay after that, through a
	  feedback comb of a few milliseconds (gains -0.4, 0.4, -0.4, -0.4), at
	  the reflections level times a channel's weight (0.57, 0.52, 0.54,
	  0.6);
	- the late reverberation: a feedback delay network of four lines of
	  fixed lengths (58 to 103 ms) mixed by a Householder reflection, each
	  line decaying by 60 dB in the decay time (Jot: a gain of
	  10^(-3 length / (rate decay)), whole millibels), its high frequencies
	  in the decay time times the HF ratio at the HF reference (a one-pole
	  low pass; a ratio over 1 is held to 1, as the DSP's conversion does).
	  Into it go taps of the input the reflections and reverb delays after
	  the sound (and 2.4, 5.6 and 9.7 ms later), and the taps of a chain of
	  four delays (up to a second long, as the decay time and the density
	  make it, each decayed as the lines are), at 0.2 times the diffusion;
	  the chain's taps also go, at 1 minus the diffusion, round two loops as
	  long as the chain. Each channel hears a line, at the reverb level, and
	  a loop at half of it;
	- the four channels play from the front and back pairs on 5.1, and on
	  stereo each side's back channel at -3 dB with its front, as the
	  Xbox's stereo downmix (its encode processor's: left = front left +
	  0.707 center + 0.707 back left) played the back speakers' mix bins.
A change of environment crossfades each delay's read from its old length to
its new one, and each gain and filter, over REVERB_FADE_FRAMES: what is
reverberating carries on, without the click of a jump or the pitch shift of
a sliding delay (the DSP faded each tap out and in again, one by one). The
fade is short, 2 ms: recorded on an Xbox, a click played as the
environment was set, 2 ms into its sound, echoed as the new room alone, in
every environment (over 85 ms, as it was, its echo here was the room before's
for the most part, and 1 to 4 dB under the Xbox's, and the cave's, its
reverberation turned over, faded through nothing). The game moves the
environment a step each tick on the way to another (scenario.c), and each
step waits for the fade to the last to end (mix). audio.reverb = false fades
the reverb out over REVERB_LEVEL_FADE_FRAMES and stops it. Once
nothing has been sent for REVERB_QUIET_FRAMES and the reverberation is 120 dB
down, the reverb stops until something is sent again (outdoors, in the
menus). */

#define REVERB_RATE (OUTPUT_RATE / 2)
#define REVERB_INPUT_SIZE 6000 /* the input's and the chain's delays, a quarter of a second */
#define REVERB_LOOP_SIZE 24000 /* the loops' */
#define REVERB_CHANNELS 4
#define REVERB_LINES 4
#define REVERB_CHAIN 4
#define REVERB_COMB_SIZE 720
#define REVERB_FADE_FRAMES 96 /* 2 ms */
/* a new environment's delays wait 100 ms (REVERB_DELAY_HOLD_FRAMES): recorded
on an Xbox (the test bed's ninth run), a click played 2 or 25 ms after the
hallway gave way to the cave echoed at the cave's levels but at the
hallway's delays (its reflections from 7 ms, its late reverberation from
18), and one played 100 ms after it as in the cave alone (fitted: a hold of
4800 frames, the click trains' echoes within 4 to 7 dB rms of the
recordings', 15 before; 4200 to 5400 fit alike) */
#ifndef REVERB_DELAY_HOLD_FRAMES
#define REVERB_DELAY_HOLD_FRAMES 4800
#endif
#define REVERB_LEVEL_FADE_FRAMES 4096 /* 85 ms */
/* the input's delay, the chain and a loop, played out */
#define REVERB_QUIET_FRAMES (2 * (REVERB_INPUT_SIZE * REVERB_CHAIN + REVERB_LOOP_SIZE))
#define REVERB_QUIET_PEAK 1.0e-6f

/* each channel's reflections: its weight, its tap's part of the reverb
delay, and its comb's delay (a part of the reverb delay and seconds), gain
and line's length (its longest delay) */
static const float reverb_reflection_weights[REVERB_CHANNELS] = { 0.57f, 0.52f, 0.54f, 0.6f };
static const float reverb_reflection_taps[REVERB_CHANNELS] = { 0.1052f, 0.0673f, 0.1737f, 0.2404f };
static const float reverb_comb_parts[REVERB_CHANNELS] = { 0.2469f, 0.2209f, 0.2311f, 0.2608f };
static const float reverb_comb_seconds[REVERB_CHANNELS] = { 0.003651f, 0.003515f, 0.003673f, 0.003946f };
static const float reverb_comb_gains[REVERB_CHANNELS] = { -0.4f, 0.4f, -0.4f, -0.4f };
static const long reverb_comb_sizes[REVERB_CHANNELS] = { 680, 612, 640, 720 };
/* the lines' lengths (58, 70.3, 85.2 and 103.3 ms) */
static const long reverb_line_lengths[REVERB_LINES] = { 1392, 1684, 2044, 2476 };
/* the taps of the input into the lines, after the reverb delay; which pair
of them goes into each line, with what signs (times the diffusion) */
static const long reverb_onset_taps[REVERB_LINES] = { 0, 58, 134, 232 };
static const float reverb_onset_signs[2 * REVERB_LINES] = { 1, -1, -1, 1, 1, 1, -1, -1 };
/* the chain's two taps on each of its delays, in parts of its length (the
second goes on into the next delay) */
static const float reverb_chain_taps[REVERB_CHAIN][2] =
{
	{ 0.040023f, 0.021224f }, { 0.288186f, 0.37542f }, { 0.603764f, 0.623583f }, { 0.851905f, 0.759229f }
};

/* what an environment sets: delays in the reverb's samples (multiples of
4), gains, and the one-pole filters' coefficients (y = a y' + b x) */
struct reverb_filter
{
	float a, b;
};

struct reverb_parameters
{
	long reflections_delay, reflection_taps[REVERB_CHANNELS], comb_delays[REVERB_CHANNELS];
	long late_delay, chain[REVERB_CHAIN][2], loop_length;
	float reflections_gains[REVERB_CHANNELS], late_gain;
	float input_gain, onset_gains[2 * REVERB_LINES], loop_input, network_input;
	struct reverb_filter lines[REVERB_LINES], chain_filter, loop_filter;
};

static struct
{
	/* the bus of the current mix */
	float send[MIX_CHUNK_FRAMES];
	/* the environment serial and properties of the parameters faded to */
	unsigned long serial;
	DSI3DL2LISTENER properties;
	/* the parameters fading from and to, and the frames of the fade left
	(none: from is to) */
	struct reverb_parameters from, to;
	unsigned long fade;
	/* the delays a change leaves in place (delays_from) for delay_hold
	frames before they cross to the new environment's over
	REVERB_FADE_FRAMES (delay_fade): the gains and filters are the new
	environment's at once (fade), its delays only after the hold */
	struct reverb_parameters delays_from;
	unsigned long delay_hold, delay_fade;
	/* the output's level, 1 while audio.reverb is on, moving to 0 when it
	is turned off; whether the buffers are silent; and the frames since the
	send or the output was last over REVERB_QUIET_PEAK */
	float level;
	BOOL silent;
	unsigned long quiet;

	/* whether the next output frame is the second of a reverb frame, and
	that frame's channels */
	BOOL odd;
	float held[REVERB_CHANNELS];

	/* the delays, each written at position (of its size) */
	float input[REVERB_INPUT_SIZE];
	float chain[REVERB_CHAIN - 1][REVERB_INPUT_SIZE];
	float combs[REVERB_CHANNELS][REVERB_COMB_SIZE];
	float lines[REVERB_LINES][2476];
	float loops[2][REVERB_LOOP_SIZE];
	unsigned long position;
	/* the filters' last outputs */
	float line_state[REVERB_LINES], chain_state[REVERB_CHAIN - 1], loop_state[2];
} reverb;

static float clamp_real(float value, float minimum, float maximum)
{
	return value < minimum ? minimum : value > maximum ? maximum : value;
}

/* the DSP's: a float to a whole number, towards 0; a delay up to a whole
word, and down */
static long reverb_whole(double value)
{
	return (long)value;
}

static long reverb_word_up(long samples)
{
	return (samples + 1) & ~3L;
}

static long reverb_word_down(long samples)
{
	return samples & ~3L;
}

/* 10^(millibels / 2000), as the conversion works it out (in single
precision) */
static float reverb_gain(long millibels)
{
	return (float)pow(10.0, (double)((float)millibels * 0.0005f));
}

/* the one-pole filter whose gain is 10^(level / 2000) at low frequencies
and 10^((level + high) / 2000) at hertz, at the reverb's rate; levels at or
under -10000 silence it */
static struct reverb_filter reverb_filter_set(long level, long high, float hertz)
{
	struct reverb_filter filter = { 0.0f, 0.0f };
	double cosine, power, root;

	if (level <= DSBVOLUME_MIN)
		return filter;
	if (!high)
	{
		filter.b = level ? reverb_gain(level) : 1.0f;
		return filter;
	}
	cosine = cos(2.0 * 3.14159274 * hertz / REVERB_RATE);
	power = reverb_gain(2 * high);
	root = sqrt(2.0 * power * (1.0 - cosine) - power * power * (1.0 - cosine * cosine));
	filter.a = (float)((1.0 - power * cosine - root) / (1.0 - power));
	filter.b = (1.0f - filter.a) * reverb_gain(level);
	/* under the DSP's least step, the filter passes nothing (whatever its a,
	which can come out at 1) */
	if (filter.b < 1.0f / 8388608.0f)
		filter.a = filter.b = 0.0f;
	return filter;
}

/* the filter of a delay of samples in the environment of properties: what
decays it 60 dB in the decay time, and its high frequencies in the decay
time times the HF ratio (held to 1) */
static struct reverb_filter reverb_decay_filter(long samples, const DSI3DL2LISTENER *properties)
{
	double loss = (double)samples * 4.16666662e-05f / properties->flDecayTime * -6000.0;
	long level = reverb_whole(loss);

	if (properties->flDecayHFRatio < 1.0f)
		loss /= properties->flDecayHFRatio;
	return reverb_filter_set(level, reverb_whole(loss) - level, properties->flHFReference);
}

/* the DSP's parameters of an environment, as DirectSound worked them out */
static void reverb_parameters_set(struct reverb_parameters *parameters, const DSI3DL2LISTENER *properties)
{
	float diffusion = properties->flDiffusion * 0.01f;
	/* how long the chain is: a second, shorter in a room of short decay
	(and more so as the density is less) */
	float length = (float)((2.0 - (double)0.01f * properties->flDensity) * 5.0 * (properties->flDecayTime - 1.0));
	double scale;
	long reverb_delay, previous = 0, chain_length;
	int index;

	length = length < 1.0f ? 1.0f : length > 60.0f ? 60.0f : length;
	scale = length < 2.5f ? ((double)length - (double)0.8f) * (double)0.588235259f : 1.0;

	parameters->reflections_delay = reverb_word_down(reverb_whole(properties->flReflectionsDelay * 24000.0));
	reverb_delay = reverb_word_down(reverb_whole(properties->flReverbDelay * 24000.0));
	parameters->late_delay = reverb_delay + parameters->reflections_delay;
	for (index = 0; index < REVERB_CHANNELS; index++)
	{
		long comb = reverb_word_up(reverb_whole(((double)properties->flReverbDelay * reverb_comb_parts[index] +
			reverb_comb_seconds[index]) * 24000.0));

		parameters->reflection_taps[index] = parameters->reflections_delay +
			reverb_word_up(reverb_whole((double)reverb_delay * reverb_reflection_taps[index]));
		parameters->comb_delays[index] = comb > reverb_comb_sizes[index] ? reverb_comb_sizes[index] : comb;
		parameters->reflections_gains[index] = properties->lReflections <= DSBVOLUME_MIN ? 0.0f :
			reverb_gain(properties->lReflections) * reverb_reflection_weights[index];
	}

	/* the chain: its taps at their parts of its length, each delay's
	measured from the last's second tap and squeezed into the delay */
	chain_length = reverb_word_down(reverb_whole(scale * 24000.0));
	for (index = 0; index < REVERB_CHAIN; index++)
	{
		long first = reverb_word_down(reverb_whole(scale * reverb_chain_taps[index][0] * 24000.0));
		long second = reverb_word_down(reverb_whole(scale * reverb_chain_taps[index][1] * 24000.0));
		long span = (first > second ? first : second) - previous;

		if (span > REVERB_INPUT_SIZE - 1)
		{
			double squeeze = (double)(REVERB_INPUT_SIZE - 1) / span;

			parameters->chain[index][0] = reverb_word_up(reverb_whole((first - previous) * squeeze));
			parameters->chain[index][1] = reverb_word_up(reverb_whole((second - previous) * squeeze));
		}
		else
		{
			parameters->chain[index][0] = first - previous;
			parameters->chain[index][1] = second - previous;
		}
		previous = second;
	}
	parameters->loop_length = chain_length > REVERB_LOOP_SIZE ? REVERB_LOOP_SIZE : chain_length;
	parameters->chain_filter = reverb_decay_filter(chain_length >> 2, properties);
	parameters->loop_filter = reverb_decay_filter(chain_length, properties);
	for (index = 0; index < REVERB_LINES; index++)
		parameters->lines[index] = reverb_decay_filter(reverb_line_lengths[index], properties);

	for (index = 0; index < 2 * REVERB_LINES; index++)
		parameters->onset_gains[index] = clamp_real(reverb_onset_signs[index] * diffusion, -1.0f, 1.0f);
	parameters->loop_input = 1.0f - diffusion;
	parameters->network_input = 0.2f * diffusion;
	parameters->late_gain = properties->lReverb <= DSBVOLUME_MIN ? 0.0f : reverb_gain(properties->lReverb);
	/* the send halved; the DSP's Room HF filter, which the send's low pass
	is, passes it whole at a Room HF of 0 with a gain of 1, which its 24-bit
	word holds as -1: the reverberation upside down (the cave's) */
	parameters->input_gain = properties->lRoomHF ? 0.5f : -0.5f;
}

/* a new environment, faded to unless the reverb is silent. The game sets the
same one again several times a second in some places (Derelict), which
changes nothing */
static void reverb_update(const DSI3DL2LISTENER *properties, unsigned long serial)
{
	BOOL reflections_off, held;

	reverb.serial = serial;
	if (!reverb.silent && !memcmp(properties, &reverb.properties, sizeof(*properties)))
		return;
	reflections_off = reverb.properties.lReflections <= DSBVOLUME_MIN;
	reverb.properties = *properties;
	/* the delays in use held, unless a hold is running already: then they
	cross to whichever environment is the last when it ends (the game moves
	from one to another a step each tick, scenario_get_sound_environment) */
	held = reverb.delay_hold || reverb.delay_fade;
	if (!held)
	{
		reverb.delays_from = reverb.to;
		reverb.delay_hold = REVERB_DELAY_HOLD_FRAMES;
		reverb.delay_fade = REVERB_FADE_FRAMES;
	}
	reverb_parameters_set(&reverb.to, properties);
	/* (from a room with no reflections, Halo's outdoors, the reflections'
	delays are the new room's at once: recorded, the cave's first
	reflections came at its 15 ms while its late reverberation waited) */
	if (!held && reflections_off)
	{
		int index;

		reverb.delays_from.reflections_delay = reverb.to.reflections_delay;
		for (index = 0; index < REVERB_CHANNELS; index++)
		{
			reverb.delays_from.reflection_taps[index] = reverb.to.reflection_taps[index];
			reverb.delays_from.comb_delays[index] = reverb.to.comb_delays[index];
		}
	}
	if (reverb.silent)
		reverb.from = reverb.to;
	reverb.fade = reverb.silent ? 0 : REVERB_FADE_FRAMES;
}

static void reverb_clear(void)
{
	memset(reverb.input, 0, sizeof(reverb.input));
	memset(reverb.chain, 0, sizeof(reverb.chain));
	memset(reverb.combs, 0, sizeof(reverb.combs));
	memset(reverb.lines, 0, sizeof(reverb.lines));
	memset(reverb.loops, 0, sizeof(reverb.loops));
	memset(reverb.line_state, 0, sizeof(reverb.line_state));
	memset(reverb.chain_state, 0, sizeof(reverb.chain_state));
	memset(reverb.loop_state, 0, sizeof(reverb.loop_state));
	memset(reverb.held, 0, sizeof(reverb.held));
	reverb.odd = FALSE;
	reverb.from = reverb.to;
	reverb.fade = 0;
	reverb.silent = TRUE;
	reverb.quiet = 0;
}

static void reverb_initialize(void)
{
	reverb.silent = TRUE;
	reverb.level = reverb_enabled ? 1.0f : 0.0f;
	reverb_update(&environment, environment_serial);
	reverb.delays_from = reverb.to;
	reverb.delay_hold = reverb.delay_fade = 0;
}

/* the delays' hold and crossfade moved on frames (output frames) */
static void reverb_delays_step(unsigned long frames)
{
	unsigned long step;

	step = frames < reverb.delay_hold ? frames : reverb.delay_hold;
	reverb.delay_hold -= step;
	frames -= step;
	if (!reverb.delay_hold && reverb.delay_fade)
	{
		reverb.delay_fade = frames < reverb.delay_fade ? reverb.delay_fade - frames : 0;
		if (frames && !reverb.delay_fade)
			reverb.delays_from = reverb.to;
	}
}

static float reverb_blend(float from, float to, float fade)
{
	return from + (to - from) * fade;
}

/* the sample of a delay line size long that went in delay samples ago: as
the DSP's, a delay of a block (16 samples) or more, and one longer than the
line wrapping round it */
static float reverb_tap(const float *line, long size, long delay)
{
	long position = (long)(reverb.position % (unsigned long)size);

	delay = delay < 16 ? 16 : (delay - 16) % size + 16;
	return line[(position - delay + size) % size];
}

/* the tap crossfaded from the from delay to the to delay by fade (0 to 1) */
static float reverb_read(const float *line, long size, long from, long to, float fade)
{
	float sample = reverb_tap(line, size, from);

	return from == to ? sample : sample + (reverb_tap(line, size, to) - sample) * fade;
}

static void reverb_write(float *line, long size, float value)
{
	line[reverb.position % (unsigned long)size] = flush_denormal(value);
}

static float reverb_filter(struct reverb_filter from, struct reverb_filter to, float fade, float *state, float x)
{
	*state = flush_denormal(reverb_blend(from.a, to.a, fade) * *state + reverb_blend(from.b, to.b, fade) * x);
	return *state;
}

/* a frame of the reverb (at REVERB_RATE) of input, its four channels into
channels */
static void reverb_frame(float input, float fade, float *channels)
{
	const struct reverb_parameters *from = &reverb.from, *to = &reverb.to, *dfrom = &reverb.delays_from;
	/* (the delays' own crossfade: none while they are held) */
	float dfade = reverb.delay_hold ? 0.0f : 1.0f - (float)reverb.delay_fade / REVERB_FADE_FRAMES;
	float onset[2 * REVERB_LINES], taps[REVERB_LINES], chain[REVERB_CHAIN][2], sums[2], loops[2];
	float reflections, network_input, loop_input, mean = 0.0f, late_gain;
	int index;

	/* the reflections: each channel's comb */
	reflections = reverb_read(reverb.input, REVERB_INPUT_SIZE, dfrom->reflections_delay, to->reflections_delay, dfade);
	for (index = 0; index < REVERB_CHANNELS; index++)
	{
		float value = reflections + reverb_read(reverb.input, REVERB_INPUT_SIZE,
			dfrom->reflection_taps[index], to->reflection_taps[index], dfade) +
			reverb_comb_gains[index] * reverb_read(reverb.combs[index], reverb_comb_sizes[index],
			dfrom->comb_delays[index], to->comb_delays[index], dfade);

		reverb_write(reverb.combs[index], reverb_comb_sizes[index], value);
		channels[index] = value * reverb_blend(from->reflections_gains[index], to->reflections_gains[index], fade);
	}

	/* the lines' ends, with the input's onset taps in pairs */
	for (index = 0; index < 2 * REVERB_LINES; index++)
	{
		long tap = reverb_onset_taps[index % REVERB_LINES];

		onset[index] = reverb_read(reverb.input, REVERB_INPUT_SIZE, dfrom->late_delay + tap, to->late_delay + tap, dfade);
	}
	for (index = 0; index < REVERB_LINES; index++)
	{
		taps[index] = reverb_tap(reverb.lines[index], reverb_line_lengths[index], reverb_line_lengths[index]) +
			reverb_blend(from->onset_gains[2 * index], to->onset_gains[2 * index], fade) * onset[2 * index] +
			reverb_blend(from->onset_gains[2 * index + 1], to->onset_gains[2 * index + 1], fade) * onset[2 * index + 1];
		mean += 0.5f * taps[index];
	}

	/* the chain's taps, summed in two, round the loops and into the lines */
	for (index = 0; index < REVERB_CHAIN; index++)
	{
		const float *line = index ? reverb.chain[index - 1] : reverb.input;

		chain[index][0] = reverb_read(line, REVERB_INPUT_SIZE, dfrom->chain[index][0], to->chain[index][0], dfade);
		chain[index][1] = reverb_read(line, REVERB_INPUT_SIZE, dfrom->chain[index][1], to->chain[index][1], dfade);
	}
	sums[0] = chain[0][1] + chain[1][0] + chain[2][0] + chain[3][1];
	sums[1] = chain[0][0] + chain[1][1] + chain[2][1] + chain[3][0];
	network_input = reverb_blend(from->network_input, to->network_input, fade) * (sums[0] + sums[1]);
	loop_input = reverb_blend(from->loop_input, to->loop_input, fade);
	for (index = 0; index < 2; index++)
	{
		loops[index] = loop_input * sums[index] +
			reverb_read(reverb.loops[index], REVERB_LOOP_SIZE, dfrom->loop_length, to->loop_length, dfade);
		reverb_write(reverb.loops[index], REVERB_LOOP_SIZE,
			reverb_filter(from->loop_filter, to->loop_filter, fade, &reverb.loop_state[index], loops[index]));
	}
	for (index = 0; index < REVERB_CHAIN - 1; index++)
	{
		reverb_write(reverb.chain[index], REVERB_INPUT_SIZE,
			reverb_filter(from->chain_filter, to->chain_filter, fade, &reverb.chain_state[index], chain[index][1]));
	}

	/* the network: a Householder reflection of the lines' ends, decayed */
	for (index = 0; index < REVERB_LINES; index++)
	{
		reverb_write(reverb.lines[index], reverb_line_lengths[index],
			reverb_filter(from->lines[index], to->lines[index], fade, &reverb.line_state[index],
			taps[index] - mean + network_input));
	}
	reverb_write(reverb.input, REVERB_INPUT_SIZE, input);
	reverb.position++;

	late_gain = reverb_blend(from->late_gain, to->late_gain, fade);
	for (index = 0; index < REVERB_CHANNELS; index++)
		channels[index] += late_gain * (taps[index] + 0.5f * loops[index / 2]);
}

/* adds the reverberation of send to output, its level moving to
target_level */
static void reverb_process(const float *send, float *output, unsigned long frames, float target_level)
{
	float peak = 0.0f;
	unsigned long frame;

	reverb.silent = FALSE;
	for (frame = 0; frame < frames; frame++)
	{
		const float *held = reverb.held;
		float level = reverb.level;

		if (!reverb.odd)
		{
			float fade = 1.0f - (float)reverb.fade / REVERB_FADE_FRAMES;

			reverb_frame(reverb_blend(reverb.from.input_gain, reverb.to.input_gain, fade) * send[frame], fade, reverb.held);
		}
		reverb.odd = !reverb.odd;
		if (output_channels == 6)
		{
			output[frame * 6] += held[0] * level;
			output[frame * 6 + 1] += held[1] * level;
			output[frame * 6 + 4] += held[2] * level;
			output[frame * 6 + 5] += held[3] * level;
		}
		else if (output_channels == 8)
		{
			float bins[SPEAKER_BED_BINS];

			bins[0] = held[0] * level;
			bins[1] = held[1] * level;
			bins[2] = bins[3] = 0.0f;
			bins[4] = held[2] * level;
			bins[5] = held[3] * level;
			speaker_bed_add(output + frame * 8, bins);
		}
		else
		{
			output[frame * 2] += (held[0] + 0.70710678f * held[2]) * level;
			output[frame * 2 + 1] += (held[1] + 0.70710678f * held[3]) * level;
		}
		peak = fabsf(held[0]) > peak ? fabsf(held[0]) : peak;
		peak = fabsf(held[1]) > peak ? fabsf(held[1]) : peak;
		peak = fabsf(held[2]) > peak ? fabsf(held[2]) : peak;
		peak = fabsf(held[3]) > peak ? fabsf(held[3]) : peak;
		peak = fabsf(send[frame]) > peak ? fabsf(send[frame]) : peak;
		if (reverb.fade && !--reverb.fade)
			reverb.from = reverb.to;
		reverb_delays_step(1);
		reverb.level = clamp_real(target_level, reverb.level - 1.0f / REVERB_LEVEL_FADE_FRAMES,
			reverb.level + 1.0f / REVERB_LEVEL_FADE_FRAMES);
	}
	reverb.quiet = peak > REVERB_QUIET_PEAK ? 0 : reverb.quiet + frames;
}

/* whether anything is sent to the reverb in send */
static BOOL reverb_sent(const float *send, unsigned long frames)
{
	unsigned long frame;

	for (frame = 0; frame < frames; frame++)
	{
		if (fabsf(send[frame]) > REVERB_QUIET_PEAK)
			return TRUE;
	}
	return FALSE;
}

/* ---------- the LFE

An Xbox set to Dolby Digital plays its LFE mix bin from the AC-3's LFE
channel, which carries only the lowest frequencies: recorded (its AC-3
decoded), a 1 kHz tone sent to the LFE alone came out at nothing over the
capture's last bit, more than 84 dB down, where it played here whole. So on
5.1 the LFE channel goes through a low pass, the Xbox's own: a sweep sent to
the LFE alone, recorded, fell 3 dB by 86 Hz and then as a 4th order filter
does (a fit of 4.7), not as the Dolby Digital LFE's 120 Hz 8th order would.
So a 4th order Butterworth at 86 Hz (24 dB an octave, 85 dB down at 1 kHz,
as the tone was), as two biquads (RBJ's, in double
precision: their poles are close to 1). The
game itself sends nothing to the LFE bin; a sound given it (a mod's) is
heard there as an Xbox played it. */

#define LFE_CUTOFF 86.0
#define LFE_SECTIONS 2

static struct
{
	/* each biquad's b0 (and b2), b1, a1 and a2 (a0 1), and its state
	(transposed direct form II) */
	double coefficients[LFE_SECTIONS][4];
	double state[LFE_SECTIONS][2];
	BOOL ready;
} lfe;

static void lfe_initialize(void)
{
	int section;

	for (section = 0; section < LFE_SECTIONS; section++)
	{
		/* (the Butterworth's Q of each pair of poles) */
		double q = 1.0 / (2.0 * cos((2 * section + 1) * 3.14159265358979 / (4 * LFE_SECTIONS)));
		double w = 2.0 * 3.14159265358979 * LFE_CUTOFF / OUTPUT_RATE;
		double alpha = sin(w) / (2.0 * q), cosine = cos(w), a0 = 1.0 + alpha;

		lfe.coefficients[section][0] = 0.5 * (1.0 - cosine) / a0;
		lfe.coefficients[section][1] = (1.0 - cosine) / a0;
		lfe.coefficients[section][2] = -2.0 * cosine / a0;
		lfe.coefficients[section][3] = (1.0 - alpha) / a0;
	}
	memset(lfe.state, 0, sizeof(lfe.state));
	lfe.ready = TRUE;
}

/* the LFE channel of frames of output (frames of 6) low passed; on stereo
nothing, the filters emptied */
static void lfe_lowpass(float *output, unsigned long frames)
{
	unsigned long frame;
	int section;

	if (!lfe.ready)
		lfe_initialize();
	if (output_channels < 6)
	{
		memset(lfe.state, 0, sizeof(lfe.state));
		return;
	}
	/* (nothing sent and nothing ringing, as nearly always: nothing to do) */
	for (section = 0; section < LFE_SECTIONS; section++)
	{
		if (lfe.state[section][0] || lfe.state[section][1])
			break;
	}
	if (section == LFE_SECTIONS)
	{
		for (frame = 0; frame < frames && !output[frame * output_channels + SPEAKER_LFE]; frame++)
			;
		if (frame == frames)
			return;
	}
	for (frame = 0; frame < frames; frame++)
	{
		double x = output[frame * output_channels + SPEAKER_LFE];

		for (section = 0; section < LFE_SECTIONS; section++)
		{
			const double *c = lfe.coefficients[section];
			double *state = lfe.state[section];
			double y = c[0] * x + state[0];

			state[0] = c[1] * x - c[2] * y + state[1];
			state[1] = c[0] * x - c[3] * y;
			x = y;
		}
		output[frame * output_channels + SPEAKER_LFE] = flush_denormal((float)x);
	}
	/* (fed silence, the state decays into the denormals within a second or
	two: flush_denormal's) */
	for (section = 0; section < LFE_SECTIONS; section++)
	{
		if (fabs(lfe.state[section][0]) < 1.0e-20 && fabs(lfe.state[section][1]) < 1.0e-20)
			lfe.state[section][0] = lfe.state[section][1] = 0.0;
	}
}

/* ---------- bass management

audio.crossover_hz (with audio.speaker_render "panned" on 5.1 and 7.1): the
bass of every main speaker below the crossover moved to the LFE, for mains
too small to play it (a PC's speakers, a soundbar's satellites) where the
receiver does not: each main through a 4th order Linkwitz-Riley high pass,
their sum through its low pass added to the LFE 10 dB down (the LFE channel
plays 10 dB above the mains in band, ITU-R BS.775), so a main's sound and
its bass from the subwoofer add up flat (the two halves sum to an
all-pass). 0, the default: off. CROSSOVER_LOWEST to CROSSOVER_HIGHEST Hz.
On audio.channels "2.1" the same split, of the stereo mix's two speakers,
always on (CROSSOVER_SUBWOOFER Hz when the setting is 0): subwoofer_split.

The mains' bass added up on the LFE can pass full scale where the mains do
not (offline, every main of 7.1 at full scale with the same bass: +7.7
dBFS, +11 with the game's own LFE), and the master limiter, one gain over
every channel, would turn the whole mix down on each such bass note. So the
LFE alone has its own slow limiter after it (LFE_CEILING, LFE_ATTACK_SECONDS,
LFE_RELEASE_SECONDS), which the master limiter then seldom meets. On 2.1 the
sub's share of two speakers at full scale is at most LFE_IN_BAND * 2 (-4
dBFS, a little more with the Linkwitz-Riley's overshoot): no limiter. */
#define CROSSOVER_LOWEST 40.0
#define CROSSOVER_HIGHEST 200.0
#define CROSSOVER_SUBWOOFER 80.0
#define LFE_IN_BAND 0.31622776601683794
#define LFE_CEILING 0.70794578438413791 /* (-3 dBFS) */
#define LFE_ATTACK_SECONDS 0.005
#define LFE_RELEASE_SECONDS 0.2

static struct
{
	/* the crossover (Hz; 0 off); each biquad's b0, b1, b2, a1 and a2 (a0
	1), low pass and high pass, the Linkwitz-Riley's two Butterworth halves
	alike; the mains' high passes' and the sum's low pass's states
	(transposed direct form II) */
	double hz, low[5], high[5];
	double main_state[MAXIMUM_OUTPUT_CHANNELS][2][2], sum_state[2][2];
	/* the LFE's limiter: its peak (falling at LFE_RELEASE_SECONDS) and gain */
	double lfe_peak, lfe_gain;
} crossover;

static void crossover_set(double hz)
{
	double w, alpha, cosine, a0;

	memset(&crossover, 0, sizeof(crossover));
	crossover.lfe_gain = 1.0;
	if (!(hz > 0.0))
		return;
	crossover.hz = hz < CROSSOVER_LOWEST ? CROSSOVER_LOWEST : hz > CROSSOVER_HIGHEST ? CROSSOVER_HIGHEST : hz;
	w = 2.0 * 3.14159265358979 * crossover.hz / OUTPUT_RATE;
	alpha = sin(w) * 0.70710678118654752;
	cosine = cos(w);
	a0 = 1.0 + alpha;
	crossover.low[0] = crossover.low[2] = 0.5 * (1.0 - cosine) / a0;
	crossover.low[1] = (1.0 - cosine) / a0;
	crossover.high[0] = crossover.high[2] = 0.5 * (1.0 + cosine) / a0;
	crossover.high[1] = -(1.0 + cosine) / a0;
	crossover.low[3] = crossover.high[3] = -2.0 * cosine / a0;
	crossover.low[4] = crossover.high[4] = (1.0 - alpha) / a0;
}

static double crossover_biquad(const double *k, double *state, double x)
{
	double y = k[0] * x + state[0];

	state[0] = k[1] * x - k[3] * y + state[1];
	state[1] = k[2] * x - k[4] * y;
	return y;
}

/* frames of channels (one of them lfe) bass managed: each other channel
high passed, their sum low passed into lfe, 10 dB down */
static void bass_redirect(float *output, unsigned long frames, unsigned long channels, unsigned long lfe)
{
	unsigned long frame, channel;
	int section;

	for (frame = 0; frame < frames; frame++)
	{
		float *speakers = output + frame * channels;
		double sum = 0.0;

		for (channel = 0; channel < channels; channel++)
		{
			double x;

			if (channel == lfe)
				continue;
			x = speakers[channel];
			sum += x;
			for (section = 0; section < 2; section++)
				x = crossover_biquad(crossover.high, crossover.main_state[channel][section], x);
			speakers[channel] = flush_denormal((float)x);
		}
		for (section = 0; section < 2; section++)
			sum = crossover_biquad(crossover.low, crossover.sum_state[section], sum);
		speakers[lfe] = flush_denormal((float)(speakers[lfe] + LFE_IN_BAND * sum));
	}
	/* (silence decays the states toward the denormals) */
	for (channel = 0; channel <= MAXIMUM_OUTPUT_CHANNELS; channel++)
	{
		for (section = 0; section < 2; section++)
		{
			double *state = channel < MAXIMUM_OUTPUT_CHANNELS ? crossover.main_state[channel][section] :
				crossover.sum_state[section];

			if (fabs(state[0]) < 1e-30)
				state[0] = 0.0;
			if (fabs(state[1]) < 1e-30)
				state[1] = 0.0;
		}
	}
}

/* frames of channels' lfe held under LFE_CEILING: a peak that falls over
LFE_RELEASE_SECONDS, the gain that keeps it at the ceiling reached over
LFE_ATTACK_SECONDS going down and at once going up (the peak's fall is the
release) */
static void lfe_limit(float *output, unsigned long frames, unsigned long channels, unsigned long lfe)
{
	double const attack = 1.0 - exp(-1.0 / (LFE_ATTACK_SECONDS * OUTPUT_RATE));
	double const release = exp(-1.0 / (LFE_RELEASE_SECONDS * OUTPUT_RATE));
	unsigned long frame;

	for (frame = 0; frame < frames; frame++)
	{
		float *sample = output + frame * channels + lfe;
		double level = fabs(*sample), target;

		crossover.lfe_peak = level > crossover.lfe_peak ? level : crossover.lfe_peak * release;
		target = crossover.lfe_peak > LFE_CEILING ? LFE_CEILING / crossover.lfe_peak : 1.0;
		crossover.lfe_gain += target < crossover.lfe_gain ? (target - crossover.lfe_gain) * attack :
			target - crossover.lfe_gain;
		if (crossover.lfe_gain < 1.0)
			*sample = flush_denormal((float)(*sample * crossover.lfe_gain));
	}
	if (crossover.lfe_peak < 1e-30)
		crossover.lfe_peak = 0.0;
}

/* frames of output (frames of output_channels) bass managed, panned on 5.1
and 7.1 */
static void bass_manage(float *output, unsigned long frames)
{
	if (!crossover.hz || !speaker_panned || output_channels < 6)
		return;
	bass_redirect(output, frames, output_channels, SPEAKER_LFE);
	lfe_limit(output, frames, output_channels, SPEAKER_LFE);
}

/* audio.channels "2.1": frames of the stereo mix (after the master stage)
into frames of 2.1 (wide: left, right, LFE), the two speakers' bass on the
subwoofer (debug.audio_record keeps the stereo mix, before it) */
static void subwoofer_split(const float *stereo, float *wide, unsigned long frames)
{
	unsigned long frame;

	for (frame = 0; frame < frames; frame++)
	{
		wide[frame * 3] = stereo[frame * 2];
		wide[frame * 3 + 1] = stereo[frame * 2 + 1];
		wide[frame * 3 + 2] = 0.0f;
	}
	if (crossover.hz)
		bass_redirect(wide, frames, 3, 2);
}

/* ---------- subsonic filter

The output loses what is below hearing before the limiter: a fourth-order
Butterworth high pass at 20 Hz, two second-order sections (-3 dB at 20 Hz,
-0.17 at 30, -0.02 at 40; -10 dB at 15 Hz, -24 at 10, -48 at 5). The maps'
sounds carry some: the title music's second section is mostly 0-20 Hz under
its notes, louder than all it has above 30 Hz (issue 879), and a30's
opening a steady offset; nobody hears it, but it pumps speakers, makes the
limiter turn the mix down for nothing and sets off headphones' loudness
warnings. Fourth order, not second: that music's energy is at 10-20 Hz, by
the corner, where a second order took 4.5 dB off and already 0.8 dB at
30 Hz. The state is double: with poles this near 1, a float's rounding is
itself a low rumble. Coefficients for OUTPUT_RATE (48 kHz), the bilinear
transform's, Q 0.5412 and 1.3066. */

static const double subsonic_sections[2][5] =
{
	/* b0, b1, b2, a1, a2 */
	{ 0.9975854184988755, -1.995170836997751, 0.9975854184988755, -1.9951674183225134, 0.9951742556729882 },
	{ 0.9989974292265931, -1.9979948584531861, 0.9989974292265931, -1.9979914349390586, 0.9979982819673134 },
};

typedef char subsonic_rate[OUTPUT_RATE == 48000 ? 1 : -1];

/* each channel's sections' two states (transposed direct form II) */
static double subsonic_state[MAXIMUM_OUTPUT_CHANNELS][2][2];

static void subsonic(float *output, unsigned long frames)
{
	unsigned long frame, channel, section;

	for (channel = 0; channel < output_channels; channel++)
	{
		for (section = 0; section < 2; section++)
		{
			const double *k = subsonic_sections[section];
			double s1 = subsonic_state[channel][section][0], s2 = subsonic_state[channel][section][1];

			for (frame = 0; frame < frames; frame++)
			{
				double in = output[frame * output_channels + channel];
				double out = k[0] * in + s1;

				s1 = k[1] * in - k[3] * out + s2;
				s2 = k[2] * in - k[4] * out;
				output[frame * output_channels + channel] = (float)out;
			}
			/* (denormals flushed: silence decays the state toward them) */
			subsonic_state[channel][section][0] = fabs(s1) < 1e-30 ? 0.0 : s1;
			subsonic_state[channel][section][1] = fabs(s2) < 1e-30 ? 0.0 : s2;
		}
	}
}

/* ---------- limiter

The game sets its mix bins' headroom to 0 (sound_dsound_xbox.c), so the voices
sum at their full level, as on the Xbox, and the Xbox plays that sum at half
(OUTPUT_GAIN, -6.02 dB), after its mix bins and before both of its outputs:
recorded on an Xbox, every sound comes out at exactly half of what the same
calls mix to here, 2D and 3D, its reverb, on stereo and in AC-3 alike, and a
loud sum passes full scale in the mix bins and still comes out whole (an
Xbox recording's peak at 0.70 of full scale is a sum of 1.40). So the mix is
halved there, and only a sum of more than twice full scale goes over. Clipping
each sample, or bending it near full scale, distorts the sound: dialogue over
gunfire crackled. Instead the whole mix is turned down for as long as it
would go over, both channels alike. The output is delayed LIMITER_LOOKAHEAD -
1 frames (1.3 ms), so that the gain comes down smoothly before each peak: the
smallest gain the frames ahead need, averaged over the last LIMITER_LOOKAHEAD
frames, is never more than a peak needs when it plays. The gain comes back up
over LIMITER_RELEASE_SECONDS. The ceiling is full scale: a ceiling under it
(it was -1 dBFS) turned loud passages down where the Xbox played them as they
are. Only a sum over full scale is turned down. */

#define OUTPUT_GAIN 0.5f
#define LIMITER_CEILING 1.0f /* 0 dBFS */
#define LIMITER_LOOKAHEAD 64
#define LIMITER_RELEASE_SECONDS 0.1f

/* The improved master stage (master_improved: audio.propagation "enhanced"
or "inhouse", or audio.listening_mode "night"; "xbox" without night
is the Xbox's, above, to the bit). The same limiter and its delay, with:
  - true-peak detection (ITU-R BS.1770 Annex 2): besides each frame's
    samples, the values between them, 4 times oversampled (TRUE_PEAK_PHASES,
    a 128-tap interpolator, 32 a phase), so a peak between two samples, which
    a device's resampler or a lossy encoder after the game rebuilds, is held
    too; the interpolator needs TRUE_PEAK_DELAY frames after the pair, so the
    gain is the average of the last LIMITER_LOOKAHEAD - TRUE_PEAK_DELAY held
    values, never more than a peak needs when it plays;
  - a ceiling under full scale, MASTER_CEILING (-1 dBTP, EBU R128 s1's and
    the streaming services' figure: what that resampling or encoding needs);
  - (any presentation but the Xbox's, not night alone) the mix 1 dB down
    before the limiter, MASTER_TRIM: with the ceiling 1 dB lower, the limiter
    then works as often and as deep as the Xbox's does at full scale, where
    without it the loudest passages lost 0.9 dB of peak-to-loudness ratio;
    night's output peaks at -4 to -9 dBTP and needs no room. It moves to a
    new value over MASTER_TRIM_SECONDS, so a change of setting is no step;
  - the same release (LIMITER_RELEASE_SECONDS): one that slows while the
    limiter keeps working (against pumping) left gunfire's every shot a
    deeper, longer hole after it (shots 0.5 s apart: the mix 4.4 dB down
    200 ms after each, against 0.9).
TRUE_PEAK_BOUND is the most a phase can give of the largest sample around
it (its taps' absolute sum): while that is under the ceiling the phases are
not worked out, which is nearly always. */
#define MASTER_CEILING 0.891250938f /* -1 dBTP */
#define MASTER_SOFT_KNEE_START 0.668344f /* -3.5 dBTP (2.5 dB C1 tanh soft knee to MASTER_CEILING) */
#define TRUE_PEAK_TAPS 32
#define TRUE_PEAK_DELAY 16
#define TRUE_PEAK_BOUND 2.3108f
#define MASTER_TRIM 0.891250938f /* -1 dB */
#define MASTER_TRIM_SECONDS 0.01f
#define MASTER_AVERAGE (LIMITER_LOOKAHEAD - TRUE_PEAK_DELAY)

/* (a Kaiser-windowed sinc, beta 7, 4 phases between two samples, each summing
to 1: a steady tone reads within 0.5 dB of its peak up to 20 kHz) */
static const float true_peak_phases[4][TRUE_PEAK_TAPS] = {
	{ -0.000045600f, 0.000156904f, -0.000365841f, 0.000716810f, -0.001263997f, 0.002072246f, -0.003219035f, 0.004799026f, -0.006934019f, 0.009794182f, -0.013644093f, 0.018948819f, -0.026647442f, 0.038999659f, -0.063141155f, 0.139009730f, 0.973068110f, -0.105235258f, 0.052764245f, -0.033042828f, 0.022394058f, -0.015640790f, 0.010993470f, -0.007663916f, 0.005242013f, -0.003483613f, 0.002225746f, -0.001349211f, 0.000761149f, -0.000386746f, 0.000165235f, -0.000047861f },
	{ -0.000111662f, 0.000384631f, -0.000897921f, 0.001761852f, -0.003111977f, 0.005112004f, -0.007959972f, 0.011901777f, -0.017260176f, 0.024496526f, -0.034346265f, 0.048138717f, -0.068654454f, 0.102948221f, -0.175594099f, 0.469053874f, 0.781756457f, -0.207520299f, 0.113784876f, -0.073739969f, 0.050889501f, -0.035943766f, 0.025457174f, -0.017845267f, 0.012257054f, -0.008172237f, 0.005235185f, -0.003180372f, 0.001797445f, -0.000914705f, 0.000391321f, -0.000113478f },
	{ -0.000113478f, 0.000391321f, -0.000914705f, 0.001797445f, -0.003180372f, 0.005235185f, -0.008172237f, 0.012257054f, -0.017845267f, 0.025457174f, -0.035943766f, 0.050889501f, -0.073739969f, 0.113784876f, -0.207520299f, 0.781756457f, 0.469053874f, -0.175594099f, 0.102948221f, -0.068654454f, 0.048138717f, -0.034346265f, 0.024496526f, -0.017260176f, 0.011901777f, -0.007959972f, 0.005112004f, -0.003111977f, 0.001761852f, -0.000897921f, 0.000384631f, -0.000111662f },
	{ -0.000047861f, 0.000165235f, -0.000386746f, 0.000761149f, -0.001349211f, 0.002225746f, -0.003483613f, 0.005242013f, -0.007663916f, 0.010993470f, -0.015640790f, 0.022394058f, -0.033042828f, 0.052764245f, -0.105235258f, 0.973068110f, 0.139009730f, -0.063141155f, 0.038999659f, -0.026647442f, 0.018948819f, -0.013644093f, 0.009794182f, -0.006934019f, 0.004799026f, -0.003219035f, 0.002072246f, -0.001263997f, 0.000716810f, -0.000365841f, 0.000156904f, -0.000045600f },
};

static BOOL master_improved = FALSE;
static BOOL master_trimmed = FALSE;

static struct
{
	/* the frames the output is delayed by, and the gain each needs */
	float delay[LIMITER_LOOKAHEAD][MAXIMUM_OUTPUT_CHANNELS];
	float needed[LIMITER_LOOKAHEAD];
	/* how many of them are under 1: none while nothing is too loud, when the
	smallest is 1 without looking */
	unsigned long limiting;
	/* the gain held down to what the frames ahead need, coming back up */
	float held;
	/* its last LIMITER_LOOKAHEAD values, and their sum */
	float history[LIMITER_LOOKAHEAD];
	double history_sum;
	/* (master_improved) the sum of the last MASTER_AVERAGE of them; the last
	TRUE_PEAK_TAPS frames of each channel, twice over, so that a window of
	them is always in one piece. Kept in either mode, so that a change of
	mode is heard as the gain moving, nothing more. */
	double average_sum;
	float taps[MAXIMUM_OUTPUT_CHANNELS][2 * TRUE_PEAK_TAPS];
	unsigned long tap;
	/* the trim (MASTER_TRIM, 1 in the Xbox's mix), on its way to its value */
	float trim;
	unsigned long position;
	BOOL initialized;
} limiter;

/* the output's gain, the master stage after the limiter: 0 with the sound
off (audio.enabled, Settings > Audio's SOUND), audio.background_volume's
while the window is in the background (shown without the focus: another
window in front of it, or minimized; never in the VR mode, whose headset is
what is looked at), 1 otherwise. A network game plays on as before: only
what is heard is scaled */
static float sound_target(BOOL on, BOOL background, float volume)
{
	if (!on)
		return 0.0f;
	if (!background)
		return 1.0f;
	return volume < 0.0f ? 0.0f : volume > 1.0f ? 1.0f : volume;
}

/* the output's gain faded to target (sound_target) at a full step's
SOUND_FADE_FRAMES (10 ms from 1 to 0), with no click, and held there; the
gain it reached */
#define SOUND_FADE_FRAMES 480
static float sound_fade(float *output, unsigned long frames, unsigned long channels, float gain, float target)
{
	unsigned long frame, channel;

	if (gain == target && (target == 0.0f || target == 1.0f))
	{
		if (target == 0.0f)
			memset(output, 0, frames * channels * sizeof(float));
		return gain;
	}
	for (frame = 0; frame < frames; frame++)
	{
		if (gain < target)
			gain = gain + 1.0f / SOUND_FADE_FRAMES < target ? gain + 1.0f / SOUND_FADE_FRAMES : target;
		else if (gain > target)
			gain = gain - 1.0f / SOUND_FADE_FRAMES > target ? gain - 1.0f / SOUND_FADE_FRAMES : target;
		for (channel = 0; channel < channels; channel++)
			output[frame * channels + channel] *= gain;
	}
	return gain;
}

/* ---------- night (audio.listening_mode)

"night" keeps the dialogue clear at a low volume. The game's sound classes
mark each sound dialogue (a class marked speech), music or effects
(dsound_sdl_stream_set_bus), and at night the dialogue's voices mix apart
from the rest (night_dialogue_out) until the night stage sums them, before
the limiter:

- the effects (and the music, the rain and the players' voices) through a
  compressor whose level is BS.1770's K-weighted power over all channels,
  smoothed over NIGHT_DETECT_SECONDS: left alone between NIGHT_NULL_BOTTOM_DB
  and NIGHT_NULL_TOP_DB, cut NIGHT_CUT_RATIO to 1 above it (at most
  NIGHT_CUT_MOST_DB) and brought up NIGHT_BOOST_RATIO to 1 below it (at most
  NIGHT_BOOST_MOST_DB, fading out to none under NIGHT_BOOST_FLOOR_DB, so that
  silence and hiss are not brought up);
- the dialogue levelled towards NIGHT_DIALOGUE_TARGET_DB, 2 to 1 (at most
  NIGHT_DIALOGUE_MOST_DB either way, held while it is under
  NIGHT_DIALOGUE_GATE_DB), and given NIGHT_PRESENCE_DB at NIGHT_PRESENCE_HZ;
- while the dialogue plays, the effects ducked to NIGHT_DUCK_DER dB under it
  (at most NIGHT_DUCK_MOST_DB): the scripts', the radio's and the cutscenes'
  dialogue only, not the units' chatter (NIGHT_BUS_CHATTER, which a fight is
  full of), its level read before the speakers' crosstalk canceller
  (audio.spatial "transaural", which takes some of it away at the ears and
  would duck the rest deeper), and only while it is within NIGHT_DUCK_WITHIN_DB
  of the effects (fading out over NIGHT_DUCK_WITHIN_FADE_DB under that: a line
  far under a fight is the fight's, not a line to clear the way for);
- under full volume (audio.volume), the dialogue lifted NIGHT_LIFT_PER_DB per
  dB (at most NIGHT_LIFT_MOST_DB), and the whole sum given low and high
  shelves as the ear loses the bass and the treble first;
- while another player talks (voice chat, voice_audio.c, mixed apart in
  night_chat_out), the game's dialogue and effects together ducked to
  NIGHT_CHAT_DER dB under the voices (at most NIGHT_CHAT_DUCK_MOST_DB). The
  voices are summed after the shelves, as they come (audio.voice_volume is
  theirs, not audio.volume's). A player's own microphone never comes back,
  so it ducks nothing.

The presentations but the Xbox's (audio.propagation "enhanced" or
"inhouse", master_trimmed) run it without night's dynamics: the dialogue's
presence, its duck of the rest and the voice chat's duck only, neither
compressor nor level nor the shelves (measured there: presence and duck
clearer, the dialogue's levelling not).

The levels are read as they were before audio.volume, so that the
compressor and the duck work alike at every volume. Measured against the
Xbox's mix on the campaign's scenes: STOI, ESTOI and the speech STI with a
listener of normal hearing and one of mild loss, at several volumes.
"default" never runs it: the mix is as it was, to the bit; turned off as it
plays, its gains go back to 0 dB over their releases first, then it stops. */

#define NIGHT_BUS_EFFECTS 0
#define NIGHT_BUS_DIALOGUE 1
#define NIGHT_BUS_MUSIC 2
/* (the units' own speech, their chatter in a fight (_sound_class_unit_dialog): dialogue as the rest is, levelled
and brightened with it, but it ducks nothing; only the scripts', the radio's and the cutscenes' do) */
#define NIGHT_BUS_CHATTER 3

#define NIGHT_NULL_TOP_DB (-20.0f)
#define NIGHT_NULL_BOTTOM_DB (-32.0f)
#define NIGHT_CUT_RATIO 3.0f
#define NIGHT_CUT_MOST_DB 18.0f
#define NIGHT_BOOST_RATIO 2.0f
#define NIGHT_BOOST_MOST_DB 8.0f
#define NIGHT_BOOST_FLOOR_DB (-55.0f)
#define NIGHT_BOOST_FLOOR_RANGE_DB 10.0f
#define NIGHT_DETECT_SECONDS 0.05f
#define NIGHT_ATTACK_SECONDS 0.01f
#define NIGHT_RELEASE_SECONDS 0.8f
#define NIGHT_DIALOGUE_TARGET_DB (-20.0f)
#define NIGHT_DIALOGUE_MOST_DB 8.0f
#define NIGHT_DIALOGUE_GATE_DB (-50.0f)
#define NIGHT_DIALOGUE_DETECT_SECONDS 0.3f
#define NIGHT_DIALOGUE_ATTACK_SECONDS 0.1f
#define NIGHT_DIALOGUE_RELEASE_SECONDS 0.5f
#define NIGHT_PRESENCE_HZ 2500.0
#define NIGHT_PRESENCE_Q 0.8
#define NIGHT_PRESENCE_DB 3.0
#define NIGHT_DUCK_DER 4.0f
#define NIGHT_DUCK_MOST_DB 6.0f
/* (turned off: every gain back to 0 dB with this time constant, stopped within 3 s) */
#define NIGHT_OFF_SECONDS 0.3f
#define NIGHT_DUCK_DETECT_SECONDS 0.1f
#define NIGHT_DUCK_ATTACK_SECONDS 0.04f
#define NIGHT_DUCK_RELEASE_SECONDS 0.5f
#define NIGHT_DUCK_ACTIVE_DB (-50.0f)
#define NIGHT_DUCK_WITHIN_DB 10.0f
#define NIGHT_DUCK_WITHIN_FADE_DB 4.0f
/* the game's dialogue and effects under the players' voices (voice chat) */
#define NIGHT_CHAT_DER 4.0f
#define NIGHT_CHAT_DUCK_MOST_DB 6.0f
#define NIGHT_LIFT_PER_DB 0.25f
#define NIGHT_LIFT_MOST_DB 6.0f
#define NIGHT_BELOW_MOST_DB 30.0f
#define NIGHT_LOW_SHELF_HZ 120.0
#define NIGHT_LOW_SHELF_PER_DB 0.25f
#define NIGHT_LOW_SHELF_MOST_DB 6.0f
#define NIGHT_HIGH_SHELF_HZ 8000.0
#define NIGHT_HIGH_SHELF_PER_DB 0.10f
#define NIGHT_HIGH_SHELF_MOST_DB 3.0f

/* audio.listening_mode "night" */
static BOOL night_enabled = FALSE;

struct night_biquad
{
	double b0, b1, b2, a1, a2;
	double z[MAXIMUM_OUTPUT_CHANNELS][2];
};

/* a K-weighted mean-square level over all channels, one-pole smoothed */
struct night_detector
{
	struct night_biquad k[2];
	double power, coefficient;
};

static struct
{
	BOOL running;
	/* the gains (dB): the effects' compressor, the dialogue's (its lift
	under full volume in it), the effects' duck */
	float effects_db, dialogue_db, duck_db;
	/* (the game's dialogue and effects under the players' voices) */
	float chat_duck_db;
	struct night_detector effects, dialogue, duck_dialogue, duck_effects, chat, chat_game;
	struct night_biquad presence, low, high;
	/* (the duck's dialogue, as heard before the canceller, brightened as the dialogue is) */
	struct night_biquad key_presence;
	/* the dB under full volume the shelves are set for, and the presence's
	gain (0 once turned off) */
	float shelved_below, presence_db;
} night;

/* this chunk's dialogue, mixed apart at night (night_routing) */
static BOOL night_routing = FALSE;
static float night_dialogue_out[MIX_CHUNK_FRAMES * MAXIMUM_OUTPUT_CHANNELS];
/* (the units' chatter, NIGHT_BUS_CHATTER, mixed apart and joined to the dialogue once both are cancelled; and the
dialogue that ducks, night_dialogue_out before the canceller (night_key_apart: else night_dialogue_out itself)) */
static float night_chatter_out[MIX_CHUNK_FRAMES * MAXIMUM_OUTPUT_CHANNELS];
static float night_key_out[MIX_CHUNK_FRAMES * MAXIMUM_OUTPUT_CHANNELS];
static BOOL night_key_apart = FALSE;
/* (and the players' voices, voice chat) */
static float night_chat_out[MIX_CHUNK_FRAMES * MAXIMUM_OUTPUT_CHANNELS];

static void night_biquad_set(struct night_biquad *q, double b0, double b1, double b2, double a0, double a1,
	double a2)
{
	q->b0 = b0 / a0;
	q->b1 = b1 / a0;
	q->b2 = b2 / a0;
	q->a1 = a1 / a0;
	q->a2 = a2 / a0;
}

static double night_biquad_run(struct night_biquad *q, unsigned long channel, double x)
{
	double y = q->b0 * x + q->z[channel][0];

	q->z[channel][0] = q->b1 * x - q->a1 * y + q->z[channel][1];
	q->z[channel][1] = q->b2 * x - q->a2 * y;
	return y;
}

/* (the RBJ cookbook's peaking and shelving filters; their state kept) */
static void night_peaking(struct night_biquad *q, double hz, double quality, double db)
{
	double a = pow(10.0, db / 40.0), w = 2.0 * 3.14159265358979323846 * hz / OUTPUT_RATE, alpha = sin(w) / (2.0 * quality);

	night_biquad_set(q, 1.0 + alpha * a, -2.0 * cos(w), 1.0 - alpha * a, 1.0 + alpha / a, -2.0 * cos(w),
		1.0 - alpha / a);
}

static void night_shelf(struct night_biquad *q, double hz, double db, BOOL high)
{
	double a = pow(10.0, db / 40.0), w = 2.0 * 3.14159265358979323846 * hz / OUTPUT_RATE, c = cos(w);
	double s = 2.0 * sqrt(a) * (sin(w) / 2.0 * sqrt(2.0));

	if (high)
		night_biquad_set(q, a * ((a + 1.0) + (a - 1.0) * c + s), -2.0 * a * ((a - 1.0) + (a + 1.0) * c),
			a * ((a + 1.0) + (a - 1.0) * c - s), (a + 1.0) - (a - 1.0) * c + s, 2.0 * ((a - 1.0) - (a + 1.0) * c),
			(a + 1.0) - (a - 1.0) * c - s);
	else
		night_biquad_set(q, a * ((a + 1.0) - (a - 1.0) * c + s), 2.0 * a * ((a - 1.0) - (a + 1.0) * c),
			a * ((a + 1.0) - (a - 1.0) * c - s), (a + 1.0) + (a - 1.0) * c + s, -2.0 * ((a - 1.0) + (a + 1.0) * c),
			(a + 1.0) + (a - 1.0) * c - s);
}

static void night_detector_start(struct night_detector *detector, double seconds)
{
	memset(detector, 0, sizeof(*detector));
	/* (BS.1770's K-weighting at 48 kHz: its shelf, then its high pass) */
	night_biquad_set(&detector->k[0], 1.53512485958697, -2.69169618940638, 1.19839281085285, 1.0,
		-1.69065929318241, 0.73248077421585);
	night_biquad_set(&detector->k[1], 1.0, -2.0, 1.0, 1.0, -1.99004745483398, 0.99007225036621);
	detector->coefficient = 1.0 - exp(-1.0 / (seconds * OUTPUT_RATE));
}

/* (dB, BS.1770's -0.691 in it) */
static float night_detector_run(struct night_detector *detector, const float *frame)
{
	double sum = 0.0;
	unsigned long channel;

	for (channel = 0; channel < output_channels; channel++)
	{
		double y = night_biquad_run(&detector->k[1], channel, night_biquad_run(&detector->k[0], channel, frame[channel]));

		sum += y * y;
	}
	detector->power += (sum - detector->power) * detector->coefficient;
	if (detector->power < 1e-30)
		detector->power = 0.0;
	return (float)(-0.691 + 10.0 * log10(detector->power + 1e-12));
}

/* the gain (dB) the effects' compressor wants for a level (dB) */
static float night_curve(float level_db)
{
	float gain_db = 0.0f;

	if (level_db > NIGHT_NULL_TOP_DB)
		gain_db = -(level_db - NIGHT_NULL_TOP_DB) * (1.0f - 1.0f / NIGHT_CUT_RATIO);
	else if (level_db < NIGHT_NULL_BOTTOM_DB)
	{
		float share = level_db < NIGHT_BOOST_FLOOR_DB ?
			1.0f - (NIGHT_BOOST_FLOOR_DB - level_db) / NIGHT_BOOST_FLOOR_RANGE_DB : 1.0f;

		gain_db = (NIGHT_NULL_BOTTOM_DB - level_db) * (1.0f - 1.0f / NIGHT_BOOST_RATIO);
		if (gain_db > NIGHT_BOOST_MOST_DB)
			gain_db = NIGHT_BOOST_MOST_DB;
		gain_db *= share > 0.0f ? share : 0.0f;
	}
	return gain_db < -NIGHT_CUT_MOST_DB ? -NIGHT_CUT_MOST_DB : gain_db;
}

static float night_smooth(float now, float wanted, float attack, float release)
{
	return now + (wanted - now) * (wanted < now ? attack : release);
}

/* (frames of output_channels) the dialogue mixed apart, levelled and
brightened, summed into output, the rest compressed and ducked under it;
then both ducked under the players' voices (chat) and those added */
static void night_mix(float *output, const float *dialogue, const float *chat, unsigned long frames)
{
	float attack = 1.0f - expf(-1.0f / (NIGHT_ATTACK_SECONDS * OUTPUT_RATE));
	float release = 1.0f - expf(-1.0f / (NIGHT_RELEASE_SECONDS * OUTPUT_RATE));
	float dialogue_attack = 1.0f - expf(-1.0f / (NIGHT_DIALOGUE_ATTACK_SECONDS * OUTPUT_RATE));
	float dialogue_release = 1.0f - expf(-1.0f / (NIGHT_DIALOGUE_RELEASE_SECONDS * OUTPUT_RATE));
	float duck_attack = 1.0f - expf(-1.0f / (NIGHT_DUCK_ATTACK_SECONDS * OUTPUT_RATE));
	float duck_release = 1.0f - expf(-1.0f / (NIGHT_DUCK_RELEASE_SECONDS * OUTPUT_RATE));
	float off = 1.0f - expf(-1.0f / (NIGHT_OFF_SECONDS * OUTPUT_RATE));
	float below = 0.0f, lift_db, presence_db;
	/* (the dialogue's presence, duck and the voice chat's duck: night, or the presentations but the Xbox's) */
	BOOL clear = night_enabled || master_trimmed;
	unsigned long frame, channel;

	if (!night_routing)
		return;
	if (!night.running)
	{
		memset(&night, 0, sizeof(night));
		night_detector_start(&night.effects, NIGHT_DETECT_SECONDS);
		night_detector_start(&night.dialogue, NIGHT_DIALOGUE_DETECT_SECONDS);
		night_detector_start(&night.duck_dialogue, NIGHT_DUCK_DETECT_SECONDS);
		night_detector_start(&night.duck_effects, NIGHT_DUCK_DETECT_SECONDS);
		night_detector_start(&night.chat, NIGHT_DUCK_DETECT_SECONDS);
		night_detector_start(&night.chat_game, NIGHT_DUCK_DETECT_SECONDS);
		night_peaking(&night.presence, NIGHT_PRESENCE_HZ, NIGHT_PRESENCE_Q, 0.0);
		night_peaking(&night.key_presence, NIGHT_PRESENCE_HZ, NIGHT_PRESENCE_Q, 0.0);
		night_shelf(&night.low, NIGHT_LOW_SHELF_HZ, 0.0, FALSE);
		night_shelf(&night.high, NIGHT_HIGH_SHELF_HZ, 0.0, TRUE);
		night.running = TRUE;
	}
	/* (dB under full volume: the levels read as before it, the lift and shelves for it) */
	if (night_enabled && master_volume < 1.0f)
	{
		below = master_volume > 0.001f ? -20.0f * log10f(master_volume) : 60.0f;
		if (below > NIGHT_BELOW_MOST_DB)
			below = NIGHT_BELOW_MOST_DB;
	}
	lift_db = fminf(NIGHT_LIFT_PER_DB * below, NIGHT_LIFT_MOST_DB);
	presence_db = clear ? (float)NIGHT_PRESENCE_DB : 0.0f;
	if (presence_db != night.presence_db)
	{
		night_peaking(&night.presence, NIGHT_PRESENCE_HZ, NIGHT_PRESENCE_Q, presence_db);
		night_peaking(&night.key_presence, NIGHT_PRESENCE_HZ, NIGHT_PRESENCE_Q, presence_db);
		night.presence_db = presence_db;
	}
	if (below != night.shelved_below)
	{
		night_shelf(&night.low, NIGHT_LOW_SHELF_HZ, fminf(NIGHT_LOW_SHELF_PER_DB * below, NIGHT_LOW_SHELF_MOST_DB), FALSE);
		night_shelf(&night.high, NIGHT_HIGH_SHELF_HZ, fminf(NIGHT_HIGH_SHELF_PER_DB * below, NIGHT_HIGH_SHELF_MOST_DB),
			TRUE);
		night.shelved_below = below;
	}
	/* (the levels before audio.volume: master_volume is in every voice's gain) */
	{
		float offset = master_volume > 0.001f && master_volume < 1.0f ? -20.0f * log10f(master_volume) : 0.0f;

		for (frame = 0; frame < frames; frame++)
		{
			float *effects = output + frame * output_channels;
			float voice[MAXIMUM_OUTPUT_CHANNELS], key[MAXIMUM_OUTPUT_CHANNELS];
			const float *keyed = night_key_apart ? night_key_out + frame * output_channels : dialogue + frame *
				output_channels;
			float level, wanted, effects_gain, dialogue_gain, duck_gain;

			for (channel = 0; channel < output_channels; channel++)
				voice[channel] = dialogue[frame * output_channels + channel] + night_chatter_out[frame *
					output_channels + channel];
			/* the dialogue levelled (held through its pauses), lifted, brightened */
			level = night_detector_run(&night.dialogue, voice) + offset;
			if (!night_enabled)
				night.dialogue_db = night_smooth(night.dialogue_db, 0.0f, off, off);
			else if (level > NIGHT_DIALOGUE_GATE_DB)
			{
				wanted = (NIGHT_DIALOGUE_TARGET_DB - level) * 0.5f;
				wanted = wanted > NIGHT_DIALOGUE_MOST_DB ? NIGHT_DIALOGUE_MOST_DB :
					wanted < -NIGHT_DIALOGUE_MOST_DB ? -NIGHT_DIALOGUE_MOST_DB : wanted;
				night.dialogue_db = night_smooth(night.dialogue_db, wanted + lift_db, dialogue_attack, dialogue_release);
			}
			dialogue_gain = powf(10.0f, night.dialogue_db / 20.0f);
			for (channel = 0; channel < output_channels; channel++)
			{
				voice[channel] = (float)night_biquad_run(&night.presence, channel, voice[channel] * dialogue_gain);
				key[channel] = (float)night_biquad_run(&night.key_presence, channel, keyed[channel] * dialogue_gain);
			}
			/* the rest compressed */
			wanted = night_enabled ? night_curve(night_detector_run(&night.effects, effects) + offset) : 0.0f;
			night.effects_db = night_enabled ? night_smooth(night.effects_db, wanted, attack, release) :
				night_smooth(night.effects_db, 0.0f, off, off);
			effects_gain = powf(10.0f, night.effects_db / 20.0f);
			for (channel = 0; channel < output_channels; channel++)
				effects[channel] *= effects_gain;
			/* and ducked under the dialogue */
			{
				float heard = night_detector_run(&night.duck_dialogue, key) + offset;
				float rest = night_detector_run(&night.duck_effects, effects) + offset;
				float under = rest - heard - NIGHT_DUCK_WITHIN_DB;

				wanted = 0.0f;
				if (clear && heard > NIGHT_DUCK_ACTIVE_DB && under < NIGHT_DUCK_WITHIN_FADE_DB)
				{
					wanted = rest - (heard - NIGHT_DUCK_DER);
					wanted = wanted < 0.0f ? 0.0f : wanted > NIGHT_DUCK_MOST_DB ? NIGHT_DUCK_MOST_DB : wanted;
					if (under > 0.0f)
						wanted *= 1.0f - under / NIGHT_DUCK_WITHIN_FADE_DB;
				}
				night.duck_db = clear ? night_smooth(night.duck_db, -wanted, duck_attack, duck_release) :
					night_smooth(night.duck_db, 0.0f, off, off);
			}
			duck_gain = powf(10.0f, night.duck_db / 20.0f);
			/* the two summed, through the shelves for the volume (on 5.1 and 7.1 not the LFE's, 3: its band is
			its own, the speakers' bass management after it) */
			for (channel = 0; channel < output_channels; channel++)
			{
				float summed = effects[channel] * duck_gain + voice[channel];

				effects[channel] = output_channels >= 6 && channel == 3 ? summed : (float)night_biquad_run(&night.high,
					channel, night_biquad_run(&night.low, channel, summed));
			}
			/* the game ducked under the players' voices (as heard: their level is not audio.volume's), and they
			added */
			{
				const float *voices = chat + frame * output_channels;
				float talk = night_detector_run(&night.chat, voices);
				float game = night_detector_run(&night.chat_game, effects), chat_gain;

				wanted = 0.0f;
				if (clear && talk > NIGHT_DUCK_ACTIVE_DB)
				{
					wanted = game - (talk - NIGHT_CHAT_DER);
					wanted = wanted < 0.0f ? 0.0f : wanted > NIGHT_CHAT_DUCK_MOST_DB ? NIGHT_CHAT_DUCK_MOST_DB : wanted;
				}
				night.chat_duck_db = clear ? night_smooth(night.chat_duck_db, -wanted, duck_attack,
					duck_release) : night_smooth(night.chat_duck_db, 0.0f, off, off);
				chat_gain = powf(10.0f, night.chat_duck_db / 20.0f);
				for (channel = 0; channel < output_channels; channel++)
					effects[channel] = effects[channel] * chat_gain + voices[channel];
			}
		}
	}
	/* (off, its gains back at 0 dB and its filters flat: stopped, the mix as it was) */
	if (!clear && fabsf(night.effects_db) < 0.001f && fabsf(night.dialogue_db) < 0.001f &&
		fabsf(night.duck_db) < 0.001f && fabsf(night.chat_duck_db) < 0.001f)
		night.running = FALSE;
}

/* (master_improved) the largest of channel's values between the frames
TRUE_PEAK_DELAY and TRUE_PEAK_DELAY - 1 old, 4 times oversampled; 0 when
they cannot reach ceiling */
static float true_peak_between(const float *window, float ceiling)
{
	float most = 0.0f;
	unsigned long phase, tap;

	for (tap = 0; tap < TRUE_PEAK_TAPS; tap++)
	{
		if (fabsf(window[tap]) > most)
			most = fabsf(window[tap]);
	}
	if (most * TRUE_PEAK_BOUND <= ceiling)
		return 0.0f;
	most = 0.0f;
	for (phase = 0; phase < 4; phase++)
	{
		float value = 0.0f;

		for (tap = 0; tap < TRUE_PEAK_TAPS; tap++)
			value += window[tap] * true_peak_phases[phase][tap];
		if (fabsf(value) > most)
			most = fabsf(value);
	}
	return most;
}

static void limit(float *output, unsigned long frames)
{
	float release = 1.0f - expf(-1.0f / (LIMITER_RELEASE_SECONDS * OUTPUT_RATE));
	float ceiling = master_improved ? MASTER_CEILING : LIMITER_CEILING;
	float trim = master_trimmed ? MASTER_TRIM : 1.0f;
	float trim_step = (1.0f - MASTER_TRIM) / (MASTER_TRIM_SECONDS * OUTPUT_RATE);
	unsigned long frame, index, channel;

	if (!limiter.initialized)
	{
		for (index = 0; index < LIMITER_LOOKAHEAD; index++)
		{
			limiter.needed[index] = 1.0f;
			limiter.history[index] = 1.0f;
		}
		limiter.held = 1.0f;
		limiter.history_sum = LIMITER_LOOKAHEAD;
		limiter.average_sum = MASTER_AVERAGE;
		limiter.trim = 1.0f;
		limiter.initialized = TRUE;
	}
	for (frame = 0; frame < frames; frame++)
	{
		float *sample = output + frame * output_channels;
		unsigned long position = limiter.position;
		unsigned long oldest = (position + 1) % LIMITER_LOOKAHEAD;
		float peak = 0.0f, between = 0.0f, lowest, gain;

		if (limiter.trim != trim)
		{
			if (limiter.trim < trim)
				limiter.trim = limiter.trim + trim_step < trim ? limiter.trim + trim_step : trim;
			else
				limiter.trim = limiter.trim - trim_step > trim ? limiter.trim - trim_step : trim;
		}
		/* the new frame takes the slot of the oldest, which has played */
		for (channel = 0; channel < output_channels; channel++)
		{
			if (limiter.trim != 1.0f)
				sample[channel] *= limiter.trim;
			if (fabsf(sample[channel]) > peak)
				peak = fabsf(sample[channel]);
			limiter.delay[position][channel] = sample[channel];
			limiter.taps[channel][limiter.tap] = limiter.taps[channel][limiter.tap + TRUE_PEAK_TAPS] = sample[channel];
			if (master_improved)
			{
				float value = true_peak_between(&limiter.taps[channel][limiter.tap + 1], ceiling);

				between = value > between ? value : between;
			}
		}
		limiter.tap = (limiter.tap + 1) % TRUE_PEAK_TAPS;
		limiter.limiting -= limiter.needed[position] < 1.0f;
		if (master_improved)
		{
			if (peak > MASTER_SOFT_KNEE_START)
			{
				float knee_span = ceiling - MASTER_SOFT_KNEE_START;
				float x = (peak - MASTER_SOFT_KNEE_START) / knee_span;
				float e = expf(-2.0f * x);
				float target_level = MASTER_SOFT_KNEE_START + knee_span * ((1.0f - e) / (1.0f + e));
				float needed = target_level / peak;

				limiter.needed[position] = needed < 1.0f ? needed : 1.0f;
			}
			else
				limiter.needed[position] = 1.0f;
		}
		else
			limiter.needed[position] = peak > ceiling ? ceiling / peak : 1.0f;
		limiter.limiting += limiter.needed[position] < 1.0f;
		/* (master_improved) a peak between the frames TRUE_PEAK_DELAY and
		TRUE_PEAK_DELAY - 1 old: both of them held under it */
		if (between > ceiling)
		{
			unsigned long pair;

			for (pair = TRUE_PEAK_DELAY - 1; pair <= TRUE_PEAK_DELAY; pair++)
			{
				unsigned long slot = (position + LIMITER_LOOKAHEAD - pair) % LIMITER_LOOKAHEAD;

				if (ceiling / between < limiter.needed[slot])
				{
					limiter.limiting += limiter.needed[slot] >= 1.0f;
					limiter.needed[slot] = ceiling / between;
				}
			}
		}
		lowest = 1.0f;
		if (limiter.limiting)
		{
			lowest = limiter.needed[0];
			for (index = 1; index < LIMITER_LOOKAHEAD; index++)
			{
				if (limiter.needed[index] < lowest)
					lowest = limiter.needed[index];
			}
		}
		if (lowest < limiter.held)
			limiter.held = lowest;
		else
			limiter.held += (lowest - limiter.held) * release;
		limiter.history_sum += limiter.held - limiter.history[position];
		limiter.average_sum += limiter.held - limiter.history[(position + TRUE_PEAK_DELAY) % LIMITER_LOOKAHEAD];
		limiter.history[position] = limiter.held;
		gain = master_improved ? (float)(limiter.average_sum / MASTER_AVERAGE) :
			(float)(limiter.history_sum / LIMITER_LOOKAHEAD);
		/* the frame LIMITER_LOOKAHEAD - 1 frames old plays */
		for (channel = 0; channel < output_channels; channel++)
			sample[channel] = limiter.delay[oldest][channel] * gain;
		limiter.position = oldest;
	}
}

/* ---------- debug.dsound_log

Every DirectSound call the game makes, a line each in a text file with the
time it was made (microseconds of the mix's own clock, the frames mixed by
then: without a device the mix keeps to the game's frames, which a hidden
game may run slower than the wall clock, and a packet sent by the wall
clock's time would come late), and the sound data of the
packets it submits appended to the same name with .data added (each packet
a line "P <time> <stream> <offset> <bytes>" of that file): what the audio
test bed replays on an Xbox and through this mixer (its twin), to compare
the two playing the same calls. The lines (stream numbers from 1, as they
are created; mB, Hz, DirectSound's coordinates):
  C t n <format tag> <channels> <rate> <3D>   a stream made
  P t n <offset> <bytes>    a packet          F t n   flushed (stopped)
  V t n <mB>  Q t n <Hz>  M t n <3D mode>  Z t n <pause>
  X t n x y z (position)  W t n x y z (velocity)  N t n <min>  K t n <max>
  S t n <direct> <direct HF> <room> <room HF> <room rolloff> <obstruction>
        <its LF ratio> <occlusion> <its LF ratio>   its I3DL2 source
  B t n <mix bins>  U t n <mix bins> <mB each>
  LP t x y z  LV t x y z  LO t <front x y z> <top x y z>  LD t <distance factor>
  LR t <rolloff factor>  LE t <the 12 I3DL2 listener values>
(CommitDeferredSettings is not logged: the game makes it after each
channel's changes, thousands of times a second, and this mixer takes
every setting at once.)
Buffered (a megabyte at a time); nothing at all is done while it is off. */

static FILE *dsound_log_text, *dsound_log_data;
/* the frames mixed so far: the log's clock (mix) */
static unsigned long dsound_log_frames;
static BOOL dsound_log_checked;
static unsigned long dsound_log_streams;
static unsigned long long dsound_log_data_size;
static pthread_mutex_t dsound_log_lock = PTHREAD_MUTEX_INITIALIZER;

static BOOL dsound_log_on(void)
{
	if (!dsound_log_checked)
	{
		const char *path = config_string("debug.dsound_log");

		dsound_log_checked = TRUE;
		if (path && path[0])
		{
			char data_path[1024];

			snprintf(data_path, sizeof(data_path), "%s.data", path);
			dsound_log_text = fopen(path, "w");
			dsound_log_data = dsound_log_text ? fopen(data_path, "wb") : NULL;
			if (!dsound_log_data)
			{
				if (dsound_log_text)
					fclose(dsound_log_text);
				dsound_log_text = NULL;
				platform_log("sound: cannot write the DirectSound log %s", path);
			}
			else
			{
				setvbuf(dsound_log_text, NULL, _IOFBF, 1 << 20);
				setvbuf(dsound_log_data, NULL, _IOFBF, 1 << 20);
				platform_log("sound: logging the DirectSound calls to %s", path);
			}
		}
	}
	return dsound_log_text != NULL;
}

/* the log's time: microseconds of mixed frames */
static unsigned long long dsound_log_time(void)
{
	return (unsigned long long)__atomic_load_n(&dsound_log_frames, __ATOMIC_RELAXED) * 1000000ull / OUTPUT_RATE;
}

/* a line of the log: its code, the time, then the rest as format says */
static void dsound_log(const char *code, const char *format, ...)
{
	va_list arguments;

	if (!dsound_log_on())
		return;
	pthread_mutex_lock(&dsound_log_lock);
	fprintf(dsound_log_text, "%s %llu ", code, dsound_log_time());
	va_start(arguments, format);
	vfprintf(dsound_log_text, format, arguments);
	va_end(arguments);
	fputc('\n', dsound_log_text);
	pthread_mutex_unlock(&dsound_log_lock);
}

static void dsound_log_packet(unsigned long number, const void *data, unsigned long size)
{
	if (!dsound_log_on())
		return;
	pthread_mutex_lock(&dsound_log_lock);
	fprintf(dsound_log_text, "P %llu %lu %llu %lu\n", dsound_log_time(), number, dsound_log_data_size, size);
	fwrite(data, 1, size, dsound_log_data);
	dsound_log_data_size += size;
	pthread_mutex_unlock(&dsound_log_lock);
}

/* (the log written out, from DirectSoundDoWork once a second: a run stopped leaves it whole but its last second) */
static void dsound_log_flush(void)
{
	pthread_mutex_lock(&dsound_log_lock);
	if (dsound_log_text)
	{
		fflush(dsound_log_text);
		fflush(dsound_log_data);
	}
	pthread_mutex_unlock(&dsound_log_lock);
}

#define DSLOG_ON (dsound_log_checked ? dsound_log_text != NULL : dsound_log_on())
#define DSLOG_STREAM(code, format, ...) \
	do { if (DSLOG_ON) dsound_log(code, "%lu " format, stream_from_interface(stream)->log_number, __VA_ARGS__); } while (0)

/* ---------- recording

debug.audio_record: the mix as it plays, at the output rate, to a WAV file
whose sizes are written again each second, so that a test that stops the
game mid-run still leaves a whole file (and at exit). In 32-bit float
(WAVE_FORMAT_EXTENSIBLE, IEEE float) with every output channel (on 5.1 front
left, front right, center, LFE, back left, back right) as the mix stands
before the limiter and the master stage (audio.enabled's fade,
audio.background_volume): nothing over full scale is cut. With
debug.audio_record_format "stereo16", as it was: 16-bit stereo (the front
pair, on 5.1) as heard, after them.

The mixer's thread (the device's or the clock's) never writes the file: each
mix's frames go to a ring of slots that only it fills and only the
recording's thread empties (record_thread), with no lock. A mix the ring has
no room for is counted, and the thread writes as many frames of silence in
its place, so that the file keeps its time. Opened before the mixer starts
(audio_start). */

#define RECORD_SLOTS 128 /* 2.7 s of 1024-frame mixes */
#define RECORD_FLOAT_HEADER 80 /* RIFF, fmt (extensible, 40), fact, data */
#define RECORD_PCM_HEADER 44

struct record_slot
{
	unsigned long frames, channels, dropped_before;
	float samples[MIX_CHUNK_FRAMES * MAXIMUM_OUTPUT_CHANNELS];
};

static FILE *record_file;
/* (the mixer's thread) the frames recorded (dsound_sdl_recorded_frames),
and those of mixes the ring had no room for, to go with the next slot */
static unsigned long record_frames, record_dropped;
/* whether recording, and after the limiter (stereo16) */
static BOOL record_on, record_limited;
static struct record_slot *record_slots;
static unsigned long record_slots_written, record_slots_read;
static pthread_t record_worker;
static int record_stopping;
/* (the recording's thread) the header's channels (0: none written yet) and
the frames written */
static unsigned long record_file_channels, record_file_frames;

static void record_word(unsigned char *at, unsigned long value, int bytes)
{
	int index;

	for (index = 0; index < bytes; index++)
		at[index] = (unsigned char)(value >> (8 * index));
}

/* (the recording's thread) the header, with the sizes of what is written */
static void record_header(unsigned char *header)
{
	unsigned long channels = record_file_channels, width = record_limited ? 2 : 4;
	unsigned long bytes = record_file_frames * channels * width;
	unsigned long size = record_limited ? RECORD_PCM_HEADER : RECORD_FLOAT_HEADER;
	/* (KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) */
	static const unsigned char ieee_float[16] =
	{
		0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71,
	};

	memset(header, 0, size);
	memcpy(header, "RIFF", 4);
	record_word(header + 4, size - 8 + bytes, 4);
	memcpy(header + 8, "WAVEfmt ", 8);
	record_word(header + 16, record_limited ? 16 : 40, 4);
	record_word(header + 20, record_limited ? 1 : 0xfffe, 2);
	record_word(header + 22, channels, 2);
	record_word(header + 24, OUTPUT_RATE, 4);
	record_word(header + 28, OUTPUT_RATE * channels * width, 4);
	record_word(header + 32, channels * width, 2);
	record_word(header + 34, width * 8, 2);
	if (record_limited)
	{
		memcpy(header + 36, "data", 4);
		record_word(header + 40, bytes, 4);
		return;
	}
	record_word(header + 36, 22, 2);
	record_word(header + 38, 32, 2);
	/* (front left and right; on 5.1 center, LFE, back left and right too) */
	record_word(header + 40, channels == 6 ? 0x3f : 0x3, 4);
	memcpy(header + 44, ieee_float, 16);
	memcpy(header + 60, "fact", 4);
	record_word(header + 64, 4, 4);
	record_word(header + 68, record_file_frames, 4);
	memcpy(header + 72, "data", 4);
	record_word(header + 76, bytes, 4);
}

/* (the recording's thread) the header written again, with the sizes */
static void record_sizes(void)
{
	unsigned char header[RECORD_FLOAT_HEADER];
	long end = ftell(record_file);

	record_header(header);
	fseek(record_file, 0, SEEK_SET);
	fwrite(header, 1, record_limited ? RECORD_PCM_HEADER : RECORD_FLOAT_HEADER, record_file);
	fseek(record_file, end, SEEK_SET);
	fflush(record_file);
}

/* (the recording's thread) a slot's frames to the file, after the silence of
the mixes dropped before it; frames of another count of channels than the
header's (none so far: the channels are chosen before the first mix) as many
as both have, the rest silent */
static void record_write(const struct record_slot *slot)
{
	static float samples[MIX_CHUNK_FRAMES * MAXIMUM_OUTPUT_CHANNELS];
	static short pcm[MIX_CHUNK_FRAMES * 2];
	unsigned long frame, channel, silent;

	if (!record_file_channels)
	{
		unsigned char header[RECORD_FLOAT_HEADER];

		record_file_channels = record_limited ? 2 : slot->channels;
		record_header(header);
		fwrite(header, 1, record_limited ? RECORD_PCM_HEADER : RECORD_FLOAT_HEADER, record_file);
	}
	if (slot->dropped_before)
		platform_log("audio: the recording fell behind: %lu frames recorded as silence", slot->dropped_before);
	memset(samples, 0, sizeof(samples));
	memset(pcm, 0, sizeof(pcm));
	for (silent = slot->dropped_before; silent; )
	{
		unsigned long frames = silent < MIX_CHUNK_FRAMES ? silent : MIX_CHUNK_FRAMES;

		if (record_limited)
			fwrite(pcm, sizeof(short), frames * 2, record_file);
		else
			fwrite(samples, sizeof(float), frames * record_file_channels, record_file);
		silent -= frames;
	}
	for (frame = 0; frame < slot->frames; frame++)
	{
		for (channel = 0; channel < record_file_channels; channel++)
		{
			float sample = channel < slot->channels ? slot->samples[frame * slot->channels + channel] : 0.0f;

			if (!record_limited)
			{
				samples[frame * record_file_channels + channel] = sample;
				continue;
			}
			/* (on 5.1, the front pair) rounded to the nearest step, at the
			scale the mixer reads samples at, so that a voice played as it is
			is recorded as it is; cutting toward zero took half a step off
			each sample on average */
			sample *= 32768.0f;
			pcm[frame * 2 + channel] =
				(short)lrintf(sample > 32767.0f ? 32767.0f : (sample < -32768.0f ? -32768.0f : sample));
		}
	}
	if (record_limited)
		fwrite(pcm, sizeof(short), slot->frames * 2, record_file);
	else
		fwrite(samples, sizeof(float), slot->frames * record_file_channels, record_file);
	record_file_frames += slot->dropped_before + slot->frames;
}

/* the recording's thread: the slots filled, written, every 10 ms; the sizes
each second of sound, and once stopped (record_close) */
static void *record_thread(void *unused)
{
	unsigned long read = 0, sized = 0;
	struct timespec wait = { 0, 10000000 };

	(void)unused;
	for (;;)
	{
		int stopping = __atomic_load_n(&record_stopping, __ATOMIC_ACQUIRE);

		while (read != __atomic_load_n(&record_slots_written, __ATOMIC_ACQUIRE))
		{
			record_write(&record_slots[read % RECORD_SLOTS]);
			read++;
			__atomic_store_n(&record_slots_read, read, __ATOMIC_RELEASE);
		}
		if (record_file_frames / OUTPUT_RATE != sized)
		{
			sized = record_file_frames / OUTPUT_RATE;
			record_sizes();
		}
		if (stopping)
			break;
		nanosleep(&wait, NULL);
	}
	if (record_file_channels)
		record_sizes();
	return NULL;
}

/* the recording stopped: what is in the ring written, the sizes, the file
closed (at exit too, so that a game quit leaves the whole file). The ring is
kept: at exit the mixer's thread may still be in the middle of a mix */
static void record_close(void)
{
	if (!record_on)
		return;
	record_on = FALSE;
	__atomic_store_n(&record_stopping, 1, __ATOMIC_RELEASE);
	pthread_join(record_worker, NULL);
	fclose(record_file);
	record_file = NULL;
}

static void record_open(void)
{
	const char *path = config_string("debug.audio_record");
	const char *format = config_string("debug.audio_record_format");
	static BOOL closed_at_exit;

	if (!path || !path[0] || record_on)
		return;
	record_limited = format && !strcmp(format, "stereo16");
	if (!record_slots)
		record_slots = malloc(RECORD_SLOTS * sizeof(*record_slots));
	record_file = record_slots ? fopen(path, "wb") : NULL;
	if (!record_file)
	{
		platform_log("audio: cannot record to %s", path);
		return;
	}
	record_frames = record_dropped = 0;
	record_slots_written = record_slots_read = 0;
	record_file_channels = record_file_frames = 0;
	record_stopping = 0;
	if (pthread_create(&record_worker, NULL, record_thread, NULL))
	{
		platform_log("audio: cannot record to %s (no thread)", path);
		fclose(record_file);
		record_file = NULL;
		return;
	}
	record_on = TRUE;
	if (!closed_at_exit)
	{
		closed_at_exit = TRUE;
		atexit(record_close);
	}
	platform_log("audio: recording to %s (%s)", path,
		record_limited ? "16-bit stereo, as heard" : "32-bit float, every channel, before the limiter");
}

/* (the mixer's thread) frames of output_channels to the ring: limited, the
mix after the limiter and the master stage, else before them (record_limited
says which is recorded) */
static void record(const float *output, unsigned long frames, BOOL limited)
{
	unsigned long written;

	if (!record_on || limited != record_limited)
		return;
	if (frames > MIX_CHUNK_FRAMES)
		frames = MIX_CHUNK_FRAMES;
	written = record_slots_written;
	if (written - __atomic_load_n(&record_slots_read, __ATOMIC_ACQUIRE) >= RECORD_SLOTS)
	{
		record_dropped += frames;
	}
	else
	{
		struct record_slot *slot = &record_slots[written % RECORD_SLOTS];

		slot->frames = frames;
		slot->channels = output_channels;
		slot->dropped_before = record_dropped;
		record_dropped = 0;
		memcpy(slot->samples, output, frames * output_channels * sizeof(float));
		__atomic_store_n(&record_slots_written, written + 1, __ATOMIC_RELEASE);
	}
	__atomic_store_n(&record_frames, record_frames + frames, __ATOMIC_RELAXED);
}

/* ---------- the hand-off

The mixer runs on the device's thread, which must answer each request
within the buffer (5.3 ms at 256 frames), and the game's threads run at an
ordinary priority: a game thread holding a lock the mixer waits on can be
set aside by the scheduler for tens of milliseconds, and the device runs
dry. So the mixer never waits on the game's threads. What the game sets
(each voice's settings, the listener, the environment) and submits (packets,
flushes, voices made and released) goes to its own side, under voices_lock,
held only to set it. At the start of each mix the mixer tries the lock and,
if it is free, takes the game's side over to its own (voices_hand_off), as
the lock held for the whole mix used to give it; if a game thread holds it,
the mixer mixes what it took last time and takes the changes at the next
mix, a buffer later. After the mix it tries the lock again to say which
packets it finished (voices_publish), for the game to complete. The packets
the game lets go of while the mixer may still hold them (flushed, or a
voice released) are freed once the mixer has taken a hand-off since
(retire). Without a device (silent_clock_thread, and a mix paced by the
frames drawn) the mixer waits for the lock, as it did. */

/* (voices_lock) the hand-offs the mixer has taken; (the mixer's thread)
those it left for the next mix, a game thread holding the lock */
static unsigned long hand_offs;
static unsigned long hand_offs_skipped;

/* (voices_lock) memory the mixer may still read, freed once it has taken a
hand-off since (retired_free) */
static struct retired_memory
{
	void *memory;
	unsigned long hand_off;
} *retired;
static unsigned long retired_count, retired_size;

/* debug.latency_log (the sound's latency, below): (voices_lock) the next
voice started is measured, from the step at armed_ns; the voice measured,
from act_ns, started at start_ns; the device's request whose buffer first
had it (the mixer's thread sets mixed), and when that buffer was handed
back (handed_ns) */
static struct
{
	Uint64 armed_ns;
	struct sdl_stream *stream;
	Uint64 act_ns, start_ns, request_ns, handed_ns;
	BOOL mixed;
} sound_latency;
/* (the mixer's thread) the device's request whose buffer is being mixed,
until its first mix; the voice measured is in that buffer; the buffer it was
in handed back, for the next hand-off to say if the lock was not free */
static Uint64 sound_latency_request_ns;
static BOOL sound_latency_handing;
static Uint64 sound_latency_handed_ns;

/* debug.audio_log: (voices_lock) each 3D voice playing, where it is from the
listener and its gains as the mixer has them, which the mixer makes at a
hand-off once the game's thread wants them (voices_log) */
#define VOICES_REPORTED 128
struct voice_report
{
	const struct sdl_stream *stream;
	float ahead, right, up, minimum_distance;
	float left_gain, right_gain;
	BOOL hrtf_on;
	struct hrtf_parameters parameters;
	float doppler;
};
static struct
{
	BOOL wanted, ready;
	unsigned long count;
	struct voice_report voices[VOICES_REPORTED];
} voices_report;

/* (the mixer's thread, voices_lock) the settings the game gave the voice */
static void voice_settings_take(struct sdl_stream *stream)
{
	const struct voice_settings *settings = &stream->pending;

	stream->paused = settings->paused;
	stream->frequency = settings->frequency;
	stream->volume = settings->volume;
	stream->mix_left = settings->mix_left;
	stream->mix_right = settings->mix_right;
	stream->stereo_positioned = settings->stereo_positioned;
	stream->bus = settings->bus;
	memcpy(stream->surround_bins, settings->surround_bins, sizeof(stream->surround_bins));
	stream->mode = settings->mode;
	memcpy(stream->position, settings->position, sizeof(stream->position));
	memcpy(stream->velocity, settings->velocity, sizeof(stream->velocity));
	stream->minimum_distance = settings->minimum_distance;
	stream->maximum_distance = settings->maximum_distance;
	stream->direct = settings->direct;
	stream->direct_hf = settings->direct_hf;
	stream->room = settings->room;
	stream->room_hf = settings->room_hf;
	stream->room_rolloff_factor = settings->room_rolloff_factor;
	stream->acoustic = settings->acoustic;
	/* (audio.propagation "enhanced": the path's levels in place of the
	game's obstruction and occlusion; its place only for the direction,
	spatialize) */
	if (stream->acoustic.on)
	{
		stream->direct = stream->acoustic.direct;
		stream->direct_hf = stream->acoustic.direct_hf;
		stream->room = stream->acoustic.room;
	}
}

/* (the mixer's thread, voices_lock) the packets the mixer has finished,
marked on the game's side for it to complete: they lead the voice's */
static void voice_finished_publish(struct sdl_stream *stream)
{
	unsigned long first = stream->submitted - stream->packet_count;
	unsigned long position;

	for (position = 0; position < stream->mixing_count; position++)
	{
		const struct voice_packet *packet = &stream->mixing[(stream->mixing_head + position) % MAXIMUM_STREAM_PACKETS];
		unsigned long offset = stream->mixing_next - stream->mixing_count + position - first;

		if (!packet->finished)
			break;
		if (offset < stream->packet_count)
			stream->packets[(stream->packet_head + offset) % MAXIMUM_STREAM_PACKETS].finished = TRUE;
	}
}

/* (the mixer's thread, voices_lock) the game cuts a voice off (Flush) to
play the next sound on its channel: each shot of a weapon fired faster than
its sound lasts takes the last's channel (sound classes allow one
weapon_fire sound an object). Stopped dead, a waveform drops from wherever
it was to nothing, a click, and a rifle's shots crackled. So at the hand-off
that takes the flush, what the voice would play next is mixed first,
CUT_FADE_FRAMES of it at its gains, faded out along half a cosine, and
played over the next mixes beside the new sound (mix_cut); what is left of a
cut still playing is kept under it. Its packets' samples are still there:
the game's side retires a flushed packet's, freed only once a hand-off has
been taken since (retire). The HRTF's frames and bands, which hold what the
voice played, are cleared after it, so that the new sound does not take
them up unfaded: the cut has them. */
static void voice_cut(struct sdl_stream *stream)
{
	static float output[CUT_FADE_FRAMES * MAXIMUM_OUTPUT_CHANNELS], send[CUT_FADE_FRAMES];
	unsigned long frame, channel, left = CUT_FADE_FRAMES - stream->cut_played;

	if (stream->paused || !stream->mixing_count || !stream->gains_valid || !stream->sample_rate)
		return;
	memset(output, 0, sizeof(output));
	memset(send, 0, sizeof(send));
	mix_voice(stream, output, send, CUT_FADE_FRAMES);
	for (frame = 0; frame < CUT_FADE_FRAMES; frame++)
	{
		float fade = 0.5f + 0.5f * (float)cos(3.14159265358979 * (double)(frame + 1) / CUT_FADE_FRAMES);

		/* (what is left of the earlier cut is read only where it is: past
		it is whatever it was, a NaN perhaps, which no factor of 0 hides) */
		for (channel = 0; channel < output_channels; channel++)
		{
			stream->cut[frame * output_channels + channel] = output[frame * output_channels + channel] * fade +
				(frame < left ? stream->cut[(stream->cut_played + frame) * output_channels + channel] : 0.0f);
		}
		stream->cut_send[frame] = send[frame] * fade +
			(frame < left ? stream->cut_send[stream->cut_played + frame] : 0.0f);
	}
	stream->cut_played = 0;
	memset(stream->hrtf_frames, 0, sizeof(stream->hrtf_frames));
	memset(stream->hrtf_bands, 0, sizeof(stream->hrtf_bands));
	memset(stream->hrtf_fir_in, 0, sizeof(stream->hrtf_fir_in));
	memset(stream->hrtf_second_frames, 0, sizeof(stream->hrtf_second_frames));
	memset(stream->hrtf_second_bands, 0, sizeof(stream->hrtf_second_bands));
	memset(stream->hrtf_second_fir_in, 0, sizeof(stream->hrtf_second_fir_in));
}

/* (the mixer's thread) a cut voice's fade out (voice_cut), into the mix */
static void mix_cut(struct sdl_stream *stream, float *output, float *send, unsigned long frames)
{
	unsigned long frame, channel;

	for (frame = 0; frame < frames && stream->cut_played < CUT_FADE_FRAMES; frame++, stream->cut_played++)
	{
		for (channel = 0; channel < output_channels; channel++)
			output[frame * output_channels + channel] += stream->cut[stream->cut_played * output_channels + channel];
		send[frame] += stream->cut_send[stream->cut_played];
	}
}

/* (the mixer's thread, voices_lock) the game's side of a voice taken over:
a flush, the packets it has completed let go of, those it has submitted
since, and its settings */
static void voice_hand_off(struct sdl_stream *stream)
{
	unsigned long first = stream->submitted - stream->packet_count;
	unsigned long sequence;

	/* flushed: what it was playing faded out (voice_cut), the packets it
	held let go of, and the voice starts over */
	if (stream->flush)
	{
		voice_cut(stream);
		stream->mixing_count = 0;
		stream->cursor = 0;
		resampler_reset(stream);
		if (stream->flush == VOICE_FLUSHED)
			stream->flush = 0;
	}
	/* (the packets numbered from the first submitted: those before the
	game's first it has completed, which were finished) */
	while (stream->mixing_count && (long)(first - (stream->mixing_next - stream->mixing_count)) > 0)
	{
		stream->mixing_head = (stream->mixing_head + 1) % MAXIMUM_STREAM_PACKETS;
		stream->mixing_count--;
	}
	voice_finished_publish(stream);
	if (stream->flush != VOICE_FLUSHING)
	{
		sequence = (long)(first - stream->mixing_next) > 0 ? first : stream->mixing_next;
		for (; sequence != stream->submitted && stream->mixing_count < MAXIMUM_STREAM_PACKETS; sequence++)
		{
			const struct voice_packet *packet =
				&stream->packets[(stream->packet_head + (sequence - first)) % MAXIMUM_STREAM_PACKETS];

			/* (a stream that ran dry starts over) */
			if (packet->restart)
			{
				stream->cursor = 0;
				resampler_reset(stream);
				stream->gains_valid = FALSE;
			}
			stream->mixing[(stream->mixing_head + stream->mixing_count) % MAXIMUM_STREAM_PACKETS] = *packet;
			stream->mixing[(stream->mixing_head + stream->mixing_count) % MAXIMUM_STREAM_PACKETS].finished = FALSE;
			stream->mixing_count++;
		}
		stream->mixing_next = sequence;
	}
	if (stream->pending_changed)
	{
		voice_settings_take(stream);
		stream->pending_changed = FALSE;
	}
}

/* (the mixer's thread, voices_lock) debug.audio_log's voices, as the mixer
has them now */
static void voices_report_make(void)
{
	struct sdl_stream *stream;

	voices_report.count = 0;
	for (stream = mixing_streams; stream && voices_report.count < VOICES_REPORTED; stream = stream->mixing_link)
	{
		struct voice_report *report = &voices_report.voices[voices_report.count];
		float offset[3], right_axis[3], room, direct_lowpass, room_lowpass, pair[MAXIMUM_OUTPUT_CHANNELS];
		int axis;

		if (!voice_in_world(stream) || stream->paused || !stream->mixing_count)
			continue;
		for (axis = 0; axis < 3; axis++)
		{
			offset[axis] = stream->position[axis] -
				(stream->mode == DS3DMODE_HEADRELATIVE ? 0.0f : listener.position[axis]);
		}
		right_axis[0] = listener.top[1] * listener.front[2] - listener.top[2] * listener.front[1];
		right_axis[1] = listener.top[2] * listener.front[0] - listener.top[0] * listener.front[2];
		right_axis[2] = listener.top[0] * listener.front[1] - listener.top[1] * listener.front[0];
		report->stream = stream;
		report->ahead = dot3(offset, listener.front) * listener.distance_factor;
		report->right = dot3(offset, right_axis) * listener.distance_factor;
		report->up = dot3(offset, listener.top) * listener.distance_factor;
		report->minimum_distance = stream->minimum_distance * listener.distance_factor;
		voice_gains(stream, &report->left_gain, &report->right_gain, pair, &room, &direct_lowpass, &room_lowpass,
			&report->hrtf_on, &report->parameters);
		/* (through the HRTF, each ear's gain is its own, the pan's not
		heard) */
		if (report->hrtf_on && hrtf_enabled)
			report->left_gain = report->right_gain = report->parameters.gain;
		report->doppler = stream->current_doppler;
		voices_report.count++;
	}
	voices_report.ready = TRUE;
	voices_report.wanted = FALSE;
}

/* (the mixer's thread) the game's side taken over, at the start of a mix:
waiting for the lock (wait: without a device), or only if it is free */
static void voices_hand_off(BOOL wait)
{
	struct sdl_stream *stream;

	if (wait)
		pthread_mutex_lock(&voices_lock);
	else if (pthread_mutex_trylock(&voices_lock))
	{
		hand_offs_skipped++;
		return;
	}
	for (stream = streams; stream; stream = stream->next)
	{
		voice_hand_off(stream);
		stream->mixing_link = stream->next;
	}
	mixing_streams = streams;
	if (listener_changed)
	{
		listener = listener_set;
		listener_changed = FALSE;
	}
	if (environment_changed)
	{
		environment = environment_set;
		environment_serial++;
		environment_changed = FALSE;
	}
	if (room_shape_changed)
	{
		memcpy(room_shape, room_shape_set, sizeof(room_shape));
		environment_serial++;
		room_shape_changed = FALSE;
	}
	/* (debug.latency_log: the voice measured, in this buffer from its start) */
	if (sound_latency_request_ns && sound_latency.stream && !sound_latency.mixed && !sound_latency.stream->paused &&
		sound_latency.stream->sample_rate && voice_has_frames(sound_latency.stream))
	{
		sound_latency.mixed = TRUE;
		sound_latency.request_ns = sound_latency_request_ns;
		sound_latency_handing = TRUE;
	}
	if (sound_latency_handed_ns)
	{
		if (sound_latency.mixed && !sound_latency.handed_ns)
			sound_latency.handed_ns = sound_latency_handed_ns;
		sound_latency_handed_ns = 0;
	}
	if (voices_report.wanted)
		voices_report_make();
	hand_offs++;
	pthread_mutex_unlock(&voices_lock);
}

/* (the mixer's thread) after a mix, the packets it finished said to the
game, if the lock is free (else at the next hand-off) */
static void voices_publish(BOOL wait)
{
	struct sdl_stream *stream;

	if (wait)
		pthread_mutex_lock(&voices_lock);
	else if (pthread_mutex_trylock(&voices_lock))
		return;
	for (stream = mixing_streams; stream; stream = stream->mixing_link)
		voice_finished_publish(stream);
	pthread_mutex_unlock(&voices_lock);
}

/* (the game's thread, voices_lock) memory the mixer may still read freed
once it has taken a hand-off since, which lets go of it (a flushed packet's
samples, a voice released); kept, never freed, if there is no room to keep
it */
static void retire(void *memory)
{
	if (!memory)
		return;
	if (retired_count == retired_size)
	{
		unsigned long size = retired_size ? retired_size * 2 : 64;
		struct retired_memory *grown = realloc(retired, size * sizeof(*retired));

		if (!grown)
			return;
		retired = grown;
		retired_size = size;
	}
	retired[retired_count].memory = memory;
	retired[retired_count].hand_off = hand_offs;
	retired_count++;
}

/* (the game's thread) what the mixer has let go of, freed */
static void retired_free(void)
{
	unsigned long index, kept = 0;

	pthread_mutex_lock(&voices_lock);
	for (index = 0; index < retired_count; index++)
	{
		if (retired[index].hand_off != hand_offs)
			free(retired[index].memory);
		else
			retired[kept++] = retired[index];
	}
	retired_count = kept;
	pthread_mutex_unlock(&voices_lock);
}

/* debug.audio_log: the time the mixes took (nanoseconds) and the frames
they mixed, since the log last said */
static Uint64 mix_nanoseconds;
static unsigned long mix_frames;

/* ---------- buffers (the mixer's side)

The game's buffers: the loading screen's chant (progress_bar.c: one sound,
looped, as four voices at their pitches, each swelling with the load's
progress), and a silent looping one that keeps the voice processor busy.
A buffer's sound is decoded once as its data is set (Xbox ADPCM or 16-bit
PCM, mono or stereo), and played from the start, looped or once, at its
pitch (the playback rate: 48 kHz times two to the pitch over 4096) and
volume (millibels, under audio.effects_volume and audio.volume), mixed in
the front pair, dry. The game's side and the mixer's share buffers_lock. */

struct sdl_buffer
{
	ULONG reference_count;
	/* its format, and its sound decoded (frames of channels) */
	DWORD format, channels;
	short *samples;
	unsigned long frames;
	/* the game's: playing, looped, its rate (frames a second) and gain */
	BOOL playing, looping;
	double rate;
	float gain;
	/* the mixer's: where it plays, in frames, and its gain as it goes to
	the game's (no click as a voice comes in, changes or stops: Stop lets
	it fade out first) */
	double position;
	float current;
	BOOL stopping;
	struct sdl_buffer *link;
};

static pthread_mutex_t buffers_lock = PTHREAD_MUTEX_INITIALIZER;
static struct sdl_buffer *buffers;

/* (the mixer's thread) the buffers that play, added to output */
static void mix_buffers(float *output, unsigned long frames)
{
	struct sdl_buffer *buffer;

	pthread_mutex_lock(&buffers_lock);
	for (buffer = buffers; buffer; buffer = buffer->link)
	{
		double step = buffer->rate / OUTPUT_RATE;
		float gain = buffer->stopping ? 0.0f : buffer->gain * master_volume;
		unsigned long frame;

		if (!buffer->playing || !buffer->samples || !buffer->frames || step <= 0.0)
			continue;
		if (buffer->stopping && buffer->current < 1e-4f)
		{
			buffer->playing = buffer->stopping = FALSE;
			buffer->current = 0.0f;
			continue;
		}
		for (frame = 0; frame < frames; frame++)
		{
			/* (a twentieth of a second to a new gain) */
			buffer->current += (gain - buffer->current) * (1.0f / (0.05f * OUTPUT_RATE / 4.0f));
			unsigned long index = (unsigned long)buffer->position, next = index + 1;
			float fraction = (float)(buffer->position - (double)index), left, right;

			if (next >= buffer->frames)
				next = buffer->looping ? 0 : index;
			if (buffer->channels == 2)
			{
				left = buffer->samples[index * 2] + (buffer->samples[next * 2] - buffer->samples[index * 2]) * fraction;
				right = buffer->samples[index * 2 + 1] +
					(buffer->samples[next * 2 + 1] - buffer->samples[index * 2 + 1]) * fraction;
			}
			else
				left = right = buffer->samples[index] + (buffer->samples[next] - buffer->samples[index]) * fraction;
			output[frame * output_channels] += left * buffer->current * (1.0f / 32768.0f);
			output[frame * output_channels + 1] += right * buffer->current * (1.0f / 32768.0f);
			buffer->position += step;
			if (buffer->position >= (double)buffer->frames)
			{
				if (!buffer->looping)
				{
					buffer->playing = FALSE;
					buffer->position = 0.0;
					break;
				}
				buffer->position -= (double)buffer->frames * (unsigned long)(buffer->position / (double)buffer->frames);
			}
		}
	}
	pthread_mutex_unlock(&buffers_lock);
}

/* the mix's last stages (frames of output_channels): what is below hearing
out, audio.listening_mode "night", the limiter and the master stage, and
the recording (debug.audio_record) before or after the last two */
static void mix_end(float *output, unsigned long frames)
{
	/* (audio.listening_mode "night": the dialogue mixed apart joins the rest) */
	night_mix(output, night_dialogue_out, night_chat_out, frames);
	subsonic(output, frames);
	record(output, frames, FALSE);
	limit(output, frames);
	sound_gain = sound_fade(output, frames, output_channels, sound_gain,
		sound_target(sound_on, in_background, background_volume));
	record(output, frames, TRUE);
}

/* a mix of frames into output: the game's side taken over first, waiting
for it only without a device (wait) */
/* inhouse (survey #21, dsound_sdl_set_rain): rain heard where the game's
rain falls on the listener, a hiss of drops above RAIN_LOW_HZ softened above
RAIN_HIGH_HZ, the two ears' own (no image in the head), its patter slowly
coming and going in both alike (RAIN_PATTER_HZ, RAIN_PATTER_DEPTH). At 1, RAIN_RMS of
full scale after OUTPUT_GAIN (-34 dBFS); audio.inhouse_rain_level's 0.25
about -46 dBFS. It fades in and out over about RAIN_FADE_SECONDS, and costs
nothing while it is 0 (every mode but inhouse, and indoors) */
#define RAIN_LOW_HZ 3000.0f
#define RAIN_HIGH_HZ 12000.0f
#define RAIN_PATTER_HZ 3.0f
#define RAIN_PATTER_DEPTH 0.3f
#define RAIN_RMS 0.02f
#define RAIN_FADE_SECONDS 0.5f
/* (the filtered noise's and the patter's own RMS made 1, the patter's
swing counted in: 3.6 / sqrt(1 + 0.3 * 0.3)) */
#define RAIN_NOISE_NORMAL 3.45f
#define RAIN_PATTER_NORMAL 128.0f
static float rain_target;
static struct
{
	float amount;
	unsigned int seed[3];
	float last[2], high_a[2], high_b[2], low[2], patter[2];
} rain = { 0.0f, { 0x9E3779B9u, 0x7F4A7C15u, 0x2545F491u } };

static float rain_noise(unsigned int *seed)
{
	unsigned int x = *seed;

	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*seed = x;
	return (float)(int)x * (1.0f / 2147483648.0f);
}

/* (after OUTPUT_GAIN: L and R on the front pair, and crossed on 5.1's back
pair) */
static void rain_mix(float *output, unsigned long frames)
{
	float const high = 1.0f / (1.0f + 2.0f * 3.14159265f * RAIN_LOW_HZ / OUTPUT_RATE);
	float const low = 1.0f - expf(-2.0f * 3.14159265f * RAIN_HIGH_HZ / OUTPUT_RATE);
	float const patter = 1.0f - expf(-2.0f * 3.14159265f * RAIN_PATTER_HZ / OUTPUT_RATE);
	float const fade = 1.0f / (RAIN_FADE_SECONDS * OUTPUT_RATE);
	float target = rain_target;
	unsigned long frame;
	int ear;

	if (target <= 0.0f && rain.amount <= 0.0f)
		return;
	for (frame = 0; frame < frames; frame++)
	{
		float heard[2], shared, swing;

		rain.amount += (target - rain.amount) * fade;
		if (target <= 0.0f && rain.amount < 1e-5f)
		{
			rain.amount = 0.0f;
			memset(rain.last, 0, sizeof(rain.last));
			memset(rain.high_a, 0, sizeof(rain.high_a));
			memset(rain.high_b, 0, sizeof(rain.high_b));
			memset(rain.low, 0, sizeof(rain.low));
			break;
		}
		shared = rain_noise(&rain.seed[2]);
		for (ear = 0; ear < 2; ear++)
		{
			float x = rain_noise(&rain.seed[ear]), a;

			/* (two first-order high-passes, then a first-order low-pass) */
			a = high * (rain.high_a[ear] + x - rain.last[ear]);
			rain.last[ear] = x;
			rain.high_b[ear] = high * (rain.high_b[ear] + a - rain.high_a[ear]);
			rain.high_a[ear] = a;
			rain.low[ear] += (rain.high_b[ear] - rain.low[ear]) * low;
			rain.patter[ear] += (shared - rain.patter[ear]) * patter;
			swing = 1.0f + RAIN_PATTER_DEPTH * RAIN_PATTER_NORMAL * rain.patter[ear];
			heard[ear] = rain.low[ear] * RAIN_NOISE_NORMAL * RAIN_RMS * rain.amount * (swing > 0.0f ? swing : 0.0f);
		}
		output[frame * output_channels] += heard[0];
		output[frame * output_channels + 1] += heard[1];
		if (output_channels == 6)
		{
			output[frame * 6 + 4] += heard[1];
			output[frame * 6 + 5] += heard[0];
		}
		else if (output_channels == 8)
		{
			float bins[SPEAKER_BED_BINS] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };

			bins[4] = heard[1];
			bins[5] = heard[0];
			speaker_bed_add(output + frame * 8, bins);
		}
	}
}

static void mix(float *output, unsigned long frames, BOOL wait)
{
	struct sdl_stream *stream;
	BOOL enabled = reverb_enabled;
	Uint64 started = SDL_GetTicksNS(), part_at = 0, hrtf_ns = 0;

	if (dsound_log_text)
		__atomic_fetch_add(&dsound_log_frames, frames, __ATOMIC_RELAXED);

	if (mix_profile_on)
	{
		mix_profile.frames += frames;
		part_at = started;
	}
	memset(output, 0, frames * output_channels * sizeof(float));
	memset(reverb.send, 0, frames * sizeof(float));
	/* (audio.listening_mode "night": the dialogue's voices mixed apart, night_mix) */
	night_routing = night_enabled || master_trimmed || night.running;
	if (night_routing)
	{
		memset(night_dialogue_out, 0, frames * output_channels * sizeof(float));
		memset(night_chatter_out, 0, frames * output_channels * sizeof(float));
		memset(night_chat_out, 0, frames * output_channels * sizeof(float));
	}
	echo_send = reverb.send;
	/* (audio.spatial "transaural": the HRTF's output to the bus, then
	through the canceller; its history cleared as it starts) */
	transaural_mixing = __atomic_load_n(&transaural_wanted, __ATOMIC_RELAXED) && output_channels == 2 &&
		transaural.ready && frames <= MIX_CHUNK_FRAMES;
	if (transaural_mixing)
	{
		if (!transaural_was_mixing)
			memset(transaural.history, 0, sizeof(transaural.history));
		/* (the dialogue's bus, while the dialogue stage mixes it apart; its
		history cleared as it starts) */
		if (night_routing && !transaural_output[1])
		{
			memset(transaural.history[1], 0, sizeof(transaural.history[1]));
			memset(transaural.history[2], 0, sizeof(transaural.history[2]));
		}
		memset(transaural_bus, 0, sizeof(transaural_bus));
		transaural_output[0] = output;
		transaural_output[1] = night_routing ? night_dialogue_out : NULL;
		transaural_output[2] = night_routing ? night_chatter_out : NULL;
	}
	else
		transaural_output[1] = transaural_output[2] = NULL;
	transaural_was_mixing = transaural_mixing;
	voices_hand_off(wait);
	if (mix_profile_on)
	{
		mix_part_end(_mix_part_hand_off, &part_at);
		hrtf_ns = mix_profile.parts_ns[_mix_part_hrtf];
	}
	for (stream = mixing_streams; stream; stream = stream->mixing_link)
	{
		float *into = !night_routing ? output : stream->bus == NIGHT_BUS_DIALOGUE ? night_dialogue_out :
			stream->bus == NIGHT_BUS_CHATTER ? night_chatter_out : output;

		mix_voice(stream, into, reverb.send, frames);
		mix_cut(stream, into, reverb.send, frames);
		mix_profile.voices += mix_profile_on;
	}
	if (mix_profile_on)
	{
		/* (the HRTF's time is counted in the voices' too) */
		mix_part_end(_mix_part_voices, &part_at);
		mix_profile.parts_ns[_mix_part_voices] -= mix_profile.parts_ns[_mix_part_hrtf] - hrtf_ns;
	}
	if (transaural_mixing)
	{
		/* Upgrade #4B: decode FOA early reflections & reverb tails into the
		binaural bus before transaural_cancel so they receive speaker crosstalk
		cancellation too */
		if (echo_bus_used || echo_bus_was_used || coupled.active || coupled.sent || room_tail.active ||
			room_tail.sent || tail_bus_was_used)
			echo_decode(transaural_bus[0], frames);
		transaural_cancel(0, transaural_bus[0], output, frames);
		/* (the duck's dialogue as it was before the canceller: its plain voices and its HRTF's ears) */
		night_key_apart = transaural_output[1] != NULL;
		if (night_key_apart)
		{
			unsigned long sample;

			for (sample = 0; sample < frames * 2; sample++)
				night_key_out[sample] = night_dialogue_out[sample] + transaural_bus[1][sample];
		}
		if (transaural_output[1])
			transaural_cancel(1, transaural_bus[1], night_dialogue_out, frames);
		if (transaural_output[2])
			transaural_cancel(2, transaural_bus[2], night_chatter_out, frames);
	}
	else
		night_key_apart = FALSE;
	voices_publish(wait);
	if (mix_profile_on)
		mix_part_end(_mix_part_publish, &part_at);
	/* (the game's buffers: the loading screen's chant) */
	mix_buffers(output, frames);
	if (mix_profile_on)
		mix_part_end(_mix_part_buffers, &part_at);
	/* a new environment, once the fade to the last is over */
	if (reverb.serial != environment_serial && !reverb.fade)
		reverb_update(room_shaped(&environment), environment_serial);
	/* the reverb runs while something reverberates, and stops once it is
	turned off and faded out, or quiet */
	/* (a hold goes on while the reverb is silent) */
	if (reverb.silent && !reverb_sent(reverb.send, frames))
		reverb_delays_step(frames);
	if (!reverb.silent || (enabled && reverb_sent(reverb.send, frames)))
	{
		reverb_process(reverb.send, output, frames, enabled ? 1.0f : 0.0f);
		if ((!enabled && reverb.level <= 0.0f) || reverb.quiet > REVERB_QUIET_FRAMES)
			reverb_clear();
	}
	/* audio.propagation "enhanced"/"inhouse": the voices' early reflections
	(already decoded before transaural_cancel when transaural_mixing is active) */
	if (!transaural_mixing && (echo_bus_used || echo_bus_was_used || coupled.active || coupled.sent ||
		room_tail.active || room_tail.sent || tail_bus_was_used))
		echo_decode(output, frames);
	if (mix_profile_on)
		mix_part_end(_mix_part_reverb, &part_at);
	/* (on 5.1, the LFE's band) */
	lfe_lowpass(output, frames);
	/* the game's mix at the Xbox's output level (OUTPUT_GAIN) */
	{
		unsigned long sample, samples = frames * output_channels;

		for (sample = 0; sample < samples; sample++)
			output[sample] *= OUTPUT_GAIN;
		if (night_routing)
			for (sample = 0; sample < samples; sample++)
			{
				night_dialogue_out[sample] *= OUTPUT_GAIN;
				night_chatter_out[sample] *= OUTPUT_GAIN;
				night_key_out[sample] *= OUTPUT_GAIN;
			}
	}
	/* inhouse (survey #21): rain on the listener */
	rain_mix(output, frames);
	/* (audio.crossover_hz: the bass to the LFE) */
	bass_manage(output, frames);
	/* the players' voices (voice_audio.c), dry, under the limiter; on 5.1
	from the front pair (7.1 too; at night apart, night_chat_out, for night_mix) */
	if (output_channels >= 6)
	{
		float voices[MIX_CHUNK_FRAMES * OUTPUT_CHANNELS];
		float *chat_into = night_routing ? night_chat_out : output;
		unsigned long frame;

		memset(voices, 0, frames * OUTPUT_CHANNELS * sizeof(float));
		voice_audio_mix(voices, frames);
		for (frame = 0; frame < frames; frame++)
		{
			chat_into[frame * output_channels] += voices[frame * 2];
			chat_into[frame * output_channels + 1] += voices[frame * 2 + 1];
		}
	}
	else
	{
		voice_audio_mix(night_routing ? night_chat_out : output, frames);
	}
	if (mix_profile_on)
		mix_part_end(_mix_part_chat, &part_at);
	mix_end(output, frames);
	if (mix_profile_on)
		mix_part_end(_mix_part_rest, &part_at);
	mix_nanoseconds += SDL_GetTicksNS() - started;
	mix_frames += frames;
}

/* ---------- the output's channels

audio.channels (setting: "stereo", "5.1" or "auto"; anything else is
stereo) and the channels of the device the sound plays on (device_channels;
0 when it cannot say): 6 for 5.1, 2 for stereo. "auto" is 5.1 on a device
of six channels or more (a 5.1 or 7.1 receiver, a surround headset: SDL
lays the 5.1 out on a 7.1's speakers), stereo on fewer (speakers, a pair
of headphones) and when it cannot say. On 5.1 the world's sounds play from
the front and back pairs, as the Xbox's (surround_split). */
static unsigned long output_channels_choose(const char *setting, int device_channels)
{
	if (setting && !strcmp(setting, "5.1"))
		return 6;
	if (setting && !strcmp(setting, "auto") && device_channels >= 6)
		return 6;
	return 2;
}

/* the same with audio.speaker_render (panned): "7.1", and "auto" on a
device of eight channels or more, is 7.1 (8) when panned; the Xbox's
render (not panned) has only 5.1, which "7.1" plays */
static unsigned long output_channels_choose_render(const char *setting, int device_channels, BOOL panned)
{
	if (setting && !strcmp(setting, "7.1"))
		return panned ? 8 : 6;
	if (panned && setting && !strcmp(setting, "auto") && device_channels >= 8)
		return 8;
	return output_channels_choose(setting, device_channels);
}

/* audio.channels "2.1" (never "auto": a PC's 2.1 speakers take stereo and
split it themselves) */
static BOOL subwoofer_chosen(const char *setting)
{
	return setting && !strcmp(setting, "2.1");
}

/* the channels the device carries */
static unsigned long stream_channels(void)
{
	return subwoofer ? 3 : output_channels;
}

/* how the log names the output */
static const char *output_described(void)
{
	unsigned long index;

	for (index = 0; index < SPEAKER_LAYOUTS; index++)
	{
		if (speaker_layouts[index].channels == stream_channels() && speaker_layouts[index].mixed == output_channels)
			return speaker_layouts[index].described;
	}
	return "stereo";
}

/* audio.speaker_render: "panned" or (anything else) "xbox" */
static BOOL speaker_render_panned(void)
{
	const char *setting = config_string("audio.speaker_render");

	if (setting && strcmp(setting, "xbox") && strcmp(setting, "panned"))
		platform_log("audio.speaker_render \"%s\" is not \"xbox\" or \"panned\"; using \"xbox\"", setting);
	return setting && !strcmp(setting, "panned");
}

/* ---------- output */

static SDL_AudioStream *audio_stream;
static BOOL audio_started = FALSE;
/* the device it plays on (audio.output_device), and when it was looked at */
static char audio_device_name[PLATFORM_AUDIO_DEVICE_NAME_SIZE];
static unsigned long audio_device_read_at = (unsigned long)-1;

/* ---------- the device's timing

The device asks for frames as it plays them out (audio_callback): a request
for a buffer comes as it has room for one, the frames queued ahead of it
(device_timing: SDL's driver keeps a buffer or more) still to play. A
request answered after those have played out leaves the device nothing to
play: it plays silence (a dropout, heard as a click or a crackle), and then
plays the frames late (PipeWire, WASAPI) or skips them (CoreAudio's
AudioQueue).

So each request is timed against the device's clock, which the requests
themselves keep: the lag of a request, its time since the first request
less the time of the frames asked for before it, is least when it comes
as soon as it can (TIMING_BLOCK_NS: the least of each block of requests, a
fall followed at once; a rise followed once the next block keeps it too,
which a device that plays the frames late after a dropout does, and the
device's clock running a little slower than the computer's). An answer's
lateness, its request's lag over that least plus the time to answer it, is
what the device has waited of what it had queued: more than that is a
dropout, counted once until an answer is in time again with half to spare.
More than TIMING_PAUSE_NS is the device stopping (the computer asleep, the
sound moved to another device) rather than a dropout. The game's thread
logs the dropouts and, with audio.buffer_frames 0, grows the buffer
(timing_check). */
#define TIMING_BLOCK_NS 250000000LL
#define TIMING_BLOCK_REQUESTS 8
#define TIMING_RISE_NS 1000000LL
#define TIMING_PAUSE_NS 250000000LL

/* the device the sound plays on (device_timing_read): its driver, its
buffer (frames) and rate, the time SDL's driver keeps queued ahead of the
buffer it asks for and the system's latency after (microseconds; -1 not
known), and the times the Mac's output unit was set up for it (0 for SDL's
drivers: device_timing_changed) */
static char device_driver[32];
static int device_timing[5];
static BOOL device_timing_valid;

static struct
{
	/* (the mixer's thread) the time the device has queued ahead of a
	request (nanoseconds); the first request since the device opened, the
	frames asked for since, the request being answered and its lag; the
	least lag followed, this block's and the last's; whether an answer was
	late and none in time since */
	Sint64 slack_ns;
	Sint64 first_ns;
	Uint64 frames;
	Sint64 request_ns, lag_ns;
	Sint64 baseline_ns, least_ns, last_least_ns;
	BOOL baseline_valid;
	Sint64 block_ns;
	unsigned long block_requests;
	BOOL late;
	/* (the mixer's thread) what it has counted since it last added them to
	those below: the mixer never waits for timing_lock (the hand-off) */
	unsigned long counted_dropouts;
	double counted_silence_ms;
	unsigned long counted_pauses;
	Sint64 counted_latest_ns;
	/* (timing_lock) since the device opened: its dropouts and their silence
	(the lateness beyond the slack), its pauses; the latest answer since the
	game's thread last took it */
	unsigned long dropouts;
	double silence_ms;
	unsigned long pauses;
	Sint64 latest_ns;
} timing;
static pthread_mutex_t timing_lock = PTHREAD_MUTEX_INITIALIZER;

/* (no request can be answered meanwhile: the device opening) */
static void timing_reset(void)
{
	pthread_mutex_lock(&timing_lock);
	memset(&timing, 0, sizeof(timing));
	pthread_mutex_unlock(&timing_lock);
}

/* (the device opened, not yet playing) its slack: what it keeps queued, or
with nothing queued (the Mac's CoreAudio output unit, which asks for each
buffer as its I/O cycle comes) the buffer itself, at the device's rate;
none for SDL's dummy and disk drivers (the tests'), which have no device to
run dry */
static void timing_slack(void)
{
	if (device_timing_valid && (!strcmp(device_driver, "dummy") || !strcmp(device_driver, "disk")))
		timing.slack_ns = INT64_MAX;
	else if (device_timing_valid && device_timing[2] > 0)
		timing.slack_ns = (Sint64)device_timing[2] * 1000;
	else
		timing.slack_ns = (Sint64)((double)(device_timing_valid ? device_timing[0] : 1024) *
			(1.0e9 / (device_timing_valid && device_timing[1] > 0 ? device_timing[1] : OUTPUT_RATE)));
}

/* (the mixer's thread) a request, at now */
static void timing_request(Sint64 now)
{
	Sint64 lag;

	timing.request_ns = now;
	if (!timing.first_ns)
	{
		timing.first_ns = now;
		timing.block_ns = now;
		timing.least_ns = INT64_MAX;
	}
	lag = now - timing.first_ns - (Sint64)((double)timing.frames * (1.0e9 / OUTPUT_RATE));
	timing.lag_ns = lag;
	if (!timing.baseline_valid || lag < timing.baseline_ns)
	{
		timing.baseline_valid = TRUE;
		timing.baseline_ns = lag;
	}
	if (lag < timing.least_ns)
		timing.least_ns = lag;
	if (++timing.block_requests < TIMING_BLOCK_REQUESTS || now - timing.block_ns < TIMING_BLOCK_NS)
		return;
	/* (a small rise followed at once, a larger one once two blocks keep it) */
	if (timing.least_ns - timing.baseline_ns < TIMING_RISE_NS)
		timing.baseline_ns = timing.least_ns;
	else if (timing.last_least_ns - timing.baseline_ns >= TIMING_RISE_NS)
		timing.baseline_ns = timing.least_ns < timing.last_least_ns ? timing.least_ns : timing.last_least_ns;
	timing.last_least_ns = timing.least_ns;
	timing.block_ns = now;
	timing.block_requests = 0;
	timing.least_ns = INT64_MAX;
}

/* (the mixer's thread) the request answered: frames handed back at now */
static void timing_answered(unsigned long frames, Sint64 now)
{
	Sint64 lateness = timing.lag_ns - timing.baseline_ns + (now - timing.request_ns);

	timing.frames += frames;
	if (lateness > timing.counted_latest_ns)
		timing.counted_latest_ns = lateness;
	if (lateness > timing.slack_ns && !timing.late)
	{
		timing.late = TRUE;
		if (lateness - timing.slack_ns > TIMING_PAUSE_NS)
		{
			timing.counted_pauses++;
		}
		else
		{
			timing.counted_dropouts++;
			timing.counted_silence_ms += (double)(lateness - timing.slack_ns) / 1.0e6;
		}
	}
	else if (lateness < timing.slack_ns / 2)
	{
		timing.late = FALSE;
	}
	/* (added for the game's thread if the lock is free, else after the
	next answer) */
	if (pthread_mutex_trylock(&timing_lock))
		return;
	if (timing.counted_latest_ns > timing.latest_ns)
		timing.latest_ns = timing.counted_latest_ns;
	timing.dropouts += timing.counted_dropouts;
	timing.silence_ms += timing.counted_silence_ms;
	timing.pauses += timing.counted_pauses;
	pthread_mutex_unlock(&timing_lock);
	timing.counted_latest_ns = 0;
	timing.counted_dropouts = 0;
	timing.counted_silence_ms = 0.0;
	timing.counted_pauses = 0;
}

/* ---------- the sound's latency (debug.latency_log)

From the simulation step in which the first player's weapon fires
(latency_log.c) to the sound of it heard: the next voice the game starts
(stream_process: the game's sound update, in the frame after the step), the
device's next request (a mix takes a newly started voice from the start of
its buffer), and the frames queued on the device ahead of that buffer and
the system's latency after (device_timing: what SDL's driver keeps queued,
and what the system reports). The time to answer the request is not added:
the buffer plays after those queued ahead, however soon it is handed back,
unless so late that the device runs dry (timing). The mixer marks the voice
as it takes it over (voices_hand_off: sound_latency). */

/* (the host: port/android/host/host_sdl.c) */
int host_sdl_audio_stream_timing(unsigned int stream, char *driver, int driver_size, int *timing);

/* (the game's thread) the voice measured, once its first frames are
handed back to the device: [0] the step, [1] its start, [2] the device's
request, [3] the buffer handed back (SDL's clock, nanoseconds); the frames
queued on the device ahead of the buffer and the system's latency after
(milliseconds; system -1 not known), the device's buffer (frames) and its
dropouts since it opened. FALSE until then */
BOOL dsound_sdl_latency_take(unsigned long long *times, double *queued_ms, double *system_ms, long *buffer_frames,
	unsigned long *dropouts)
{
	BOOL taken = FALSE;

	pthread_mutex_lock(&voices_lock);
	if (sound_latency.handed_ns)
	{
		times[0] = sound_latency.act_ns;
		times[1] = sound_latency.start_ns;
		times[2] = sound_latency.request_ns;
		times[3] = sound_latency.handed_ns;
		memset(&sound_latency, 0, sizeof(sound_latency));
		taken = TRUE;
	}
	pthread_mutex_unlock(&voices_lock);
	if (!taken)
		return FALSE;
	*queued_ms = device_timing_valid ? device_timing[2] / 1000.0 : 0.0;
	*system_ms = device_timing_valid && device_timing[3] >= 0 ? device_timing[3] / 1000.0 : -1.0;
	*buffer_frames = device_timing_valid ? device_timing[0] : 0;
	pthread_mutex_lock(&timing_lock);
	*dropouts = timing.dropouts;
	pthread_mutex_unlock(&timing_lock);
	return TRUE;
}

/* (the game's thread) the next voice started is measured, from act_ns (a
step in which the weapon fired), unless one is being measured */
void dsound_sdl_latency_arm(unsigned long long act_ns)
{
	pthread_mutex_lock(&voices_lock);
	if (!sound_latency.stream && !sound_latency.handed_ns)
		sound_latency.armed_ns = act_ns;
	pthread_mutex_unlock(&voices_lock);
}

/* audio.output_device ("default": the system's; none on Android) */
static const char *audio_device_setting(void)
{
	const char *name = config_string("audio.output_device");

	return name && name[0] ? name : "default";
}

static void SDLCALL audio_callback(void *userdata, SDL_AudioStream *stream, int additional_amount, int total_amount)
{
	float buffer[MIX_CHUNK_FRAMES * MAXIMUM_OUTPUT_CHANNELS], wide[MIX_CHUNK_FRAMES * 3];
	unsigned long handed = 0, channels = stream_channels();
	Sint64 now;
	Uint64 began = mix_profile_on ? SDL_GetTicksNS() : 0;

	(void)userdata;
	(void)total_amount;
	/* (numbered as host_sdl.c numbers the calls: HALO_AUDIO_MIX_TIMES) */
	mix_requests++;
	if (additional_amount <= 0)
		return;
	if (mix_profile_on)
		mix_profile_begin();
	timing_request((Sint64)SDL_GetTicksNS());
	/* (debug.latency_log: the voice measured, in this buffer from its start,
	as the first mix's hand-off takes it) */
	sound_latency_request_ns = (Uint64)timing.request_ns;
	while (additional_amount > 0)
	{
		unsigned long frames = (unsigned long)additional_amount / (channels * sizeof(float));
		float *played = subwoofer ? wide : buffer;

		if (frames > MIX_CHUNK_FRAMES)
			frames = MIX_CHUNK_FRAMES;
		if (!frames)
			frames = 1;
		mix(buffer, frames, FALSE);
		sound_latency_request_ns = 0;
		if (mix_muted)
			memset(buffer, 0, frames * output_channels * sizeof(float));
		/* (audio.channels "2.1") */
		if (subwoofer)
			subwoofer_split(buffer, wide, frames);
		if (mix_profile_on)
		{
			Uint64 put = SDL_GetTicksNS();

			SDL_PutAudioStreamData(stream, played, (int)(frames * channels * sizeof(float)));
			mix_profile.parts_ns[_mix_part_put] += SDL_GetTicksNS() - put;
		}
		else
			SDL_PutAudioStreamData(stream, played, (int)(frames * channels * sizeof(float)));
		additional_amount -= (int)(frames * channels * sizeof(float));
		handed += frames;
	}
	now = (Sint64)SDL_GetTicksNS();
	timing_answered(handed, now);
	/* (the time it was handed back; at the next hand-off if a game thread
	holds the lock) */
	if (sound_latency_handing)
	{
		sound_latency_handing = FALSE;
		if (!pthread_mutex_trylock(&voices_lock))
		{
			if (sound_latency.mixed)
				sound_latency.handed_ns = (Uint64)now;
			pthread_mutex_unlock(&voices_lock);
		}
		else
		{
			sound_latency_handed_ns = (Uint64)now;
		}
	}
	if (mix_profile_on)
		mix_profile_end(began);
}

/* without a device, drain voices in real time */
/* the frames' time fixed (debug.frame_time, debug.fixed_step: footage, the
frames drawn at a fixed time each, slower or faster than the clock, and the
tests): the mix paced by the frames instead, with no device, each frame
owing its time's sound, which the frame waits to be mixed (dsound_sdl_frame),
so that a recording keeps step with the pictures and two runs of the same
input hear the same (port/linux/game/frames_clock.c) */
int frames_clock(unsigned long *milliseconds);
static BOOL paced;
static pthread_mutex_t paced_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t paced_condition = PTHREAD_COND_INITIALIZER;
static double paced_owed;

/* the silent clocks running, and whether they are asked to stop (a device
opened in their place: silent_clock_stop) */
static pthread_mutex_t silent_clock_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t silent_clock_condition = PTHREAD_COND_INITIALIZER;
static int silent_clocks;
static BOOL silent_clock_stopping;

static void *silent_clock_thread(void *parameter)
{
	float buffer[480 * MAXIMUM_OUTPUT_CHANNELS];
	struct timespec next;

	(void)parameter;
	while (paced)
	{
		pthread_mutex_lock(&paced_lock);
		while (paced_owed < 480.0)
			pthread_cond_wait(&paced_condition, &paced_lock);
		pthread_mutex_unlock(&paced_lock);
		mix(buffer, 480, TRUE);
		pthread_mutex_lock(&paced_lock);
		paced_owed -= 480.0;
		pthread_cond_broadcast(&paced_condition);
		pthread_mutex_unlock(&paced_lock);
	}
	clock_gettime(CLOCK_MONOTONIC, &next);
	for (;;)
	{
		pthread_mutex_lock(&silent_clock_lock);
		if (silent_clock_stopping)
		{
			silent_clocks--;
			pthread_cond_broadcast(&silent_clock_condition);
			pthread_mutex_unlock(&silent_clock_lock);
			return NULL;
		}
		pthread_mutex_unlock(&silent_clock_lock);
		mix(buffer, 480, TRUE);
		next.tv_nsec += 10000000L;
		if (next.tv_nsec >= 1000000000L)
		{
			next.tv_nsec -= 1000000000L;
			next.tv_sec++;
		}
		clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
	}
	return NULL;
}

/* a silent clock started: the voices drained in real time, without a device */
static void silent_clock_start(void)
{
	pthread_t thread;

	pthread_mutex_lock(&silent_clock_lock);
	silent_clocks++;
	pthread_mutex_unlock(&silent_clock_lock);
	if (pthread_create(&thread, NULL, silent_clock_thread, NULL))
	{
		pthread_mutex_lock(&silent_clock_lock);
		silent_clocks--;
		pthread_mutex_unlock(&silent_clock_lock);
		return;
	}
	pthread_detach(thread);
}

/* the silent clocks stopped, waited for, so that a device's mix is the only
one (a paced mix's never stops: it has no device to open) */
static void silent_clock_stop(void)
{
	pthread_mutex_lock(&silent_clock_lock);
	silent_clock_stopping = TRUE;
	while (silent_clocks > 0)
		pthread_cond_wait(&silent_clock_condition, &silent_clock_lock);
	silent_clock_stopping = FALSE;
	pthread_mutex_unlock(&silent_clock_lock);
}

/* (the main thread, each frame: frames_clock.c) its time's sound owed to a
paced mix, waited for */
void dsound_sdl_frame(double seconds)
{
	if (!paced)
		return;
	pthread_mutex_lock(&paced_lock);
	paced_owed += seconds * OUTPUT_RATE;
	pthread_cond_broadcast(&paced_condition);
	while (paced_owed >= 480.0)
		pthread_cond_wait(&paced_condition, &paced_lock);
	pthread_mutex_unlock(&paced_lock);
}

/* the frames of sound recorded so far (debug.audio_record) */
unsigned long dsound_sdl_recorded_frames(void)
{
	return __atomic_load_n(&record_frames, __ATOMIC_RELAXED);
}

/* audio.channels on Android: stereo; elsewhere what output_channels_choose
makes of the setting and of the channels the device has, which the host's
SDL says (host_desktop.c: SDL_GetAudioDeviceFormat, the format the device
plays in, not one SDL would convert to) */
static unsigned long choose_output_channels(SDL_AudioDeviceID device)
{
#ifdef HALO_ANDROID
	(void)device;
	return 2;
#else
	const char *setting = config_string("audio.channels");
	SDL_AudioSpec spec;
	int device_channels = 0;

	if (setting && !strcmp(setting, "auto") && SDL_GetAudioDeviceFormat(device, &spec, NULL))
		device_channels = spec.channels;
	if (setting && strcmp(setting, "auto") && !speaker_layout_named(setting))
		platform_log("audio.channels \"%s\" is not \"auto\", \"stereo\", \"2.1\", \"5.1\" or \"7.1\"; using stereo",
			setting);
	if (setting && !strcmp(setting, "auto"))
	{
		platform_log("sound: the device has %d channels%s", device_channels,
			device_channels ? "" : " (it cannot say: stereo)");
	}
	return output_channels_choose_render(setting, device_channels, speaker_render_panned());
#endif
}

/* ---------- the device's buffer

The frames the device asks for at a time (audio.buffer_frames: SDL's
SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, which the host's SDL takes). A request
is handed to a thread of the host's that runs the guest's mix
(host_sdl.c), and the sound plays after the frames SDL's driver keeps
queued ahead of it, a buffer or more (device_timing): a smaller buffer is
heard sooner, but each request must be answered sooner too, or the device
runs dry (timing). 0, the default: BUFFER_FRAMES_AUTO to start, doubled up
to BUFFER_FRAMES_AUTO_MOST each time the device runs dry, which the log
says (timing_check; the sound stops for a moment as the device opens
again). On Windows too: SDL's WASAPI driver rounds a request to the steps
of the system's audio engine (IAudioClient3's shared mode periods) within
the driver's smallest and its default, so 256 starts at the device's
smallest period, or the step nearest 256 (336 frames, 7 ms, on a driver
that allows less than the engine's 10 ms; 480 on most), where 512, as it
was, took the default alone; and a dropout grows it to the default. On Android and iOS 1024:
there 512 broke the menus' music up (the thread that runs the guest
getting too little time). */
#define BUFFER_FRAMES_AUTO 256
#define BUFFER_FRAMES_AUTO_MOST 2048
static long buffer_frames = 1024;
static BOOL buffer_frames_auto;
/* when the device last opened (SDL_GetTicks) */
static Uint64 audio_opened_at;

static void buffer_frames_choose(void)
{
#if defined(HALO_ANDROID) || defined(HALO_IOS)
	buffer_frames = 1024;
#else
	buffer_frames = config_integer("audio.buffer_frames");
	buffer_frames_auto = buffer_frames <= 0;
	if (buffer_frames_auto)
		buffer_frames = BUFFER_FRAMES_AUTO;
	if (buffer_frames < 64)
		buffer_frames = 64;
	if (buffer_frames > 8192)
		buffer_frames = 8192;
#endif
}

/* (the device opened: device_timing) */
static void device_timing_read(SDL_AudioStream *stream)
{
	char system[32] = "not known";

	device_timing_valid = host_sdl_audio_stream_timing((unsigned int)(uintptr_t)stream, device_driver,
		(int)sizeof(device_driver), device_timing) != 0;
	/* (the mixer's thread may be answering: device_timing_changed) */
	pthread_mutex_lock(&timing_lock);
	timing_slack();
	pthread_mutex_unlock(&timing_lock);
	if (!device_timing_valid)
		return;
	if (device_timing[3] >= 0)
		snprintf(system, sizeof(system), "%.1f ms", device_timing[3] / 1000.0);
	platform_log("sound: the device (%s) asks for %d frames at a time at %d Hz (audio.buffer_frames %ld%s); "
		"%.1f ms queued ahead of them, the system's latency after %s", device_driver, device_timing[0],
		device_timing[1], buffer_frames_auto ? 0L : buffer_frames, buffer_frames_auto ? ", automatic" : "",
		device_timing[2] / 1000.0, system);
}

/* the device (audio.output_device, else the system's default) opened at
buffer_frames, playing; NULL when none opens */
static SDL_AudioStream *audio_open(void)
{
	SDL_AudioSpec spec;
	SDL_AudioStream *stream;
	char frames[16];

	spec.format = SDL_AUDIO_F32;
	/* (on a device opened again, the game's mix bins are set for the
	channels the sound started with; SDL turns them into the device's) */
	spec.channels = (int)stream_channels();
	spec.freq = OUTPUT_RATE;
	snprintf(frames, sizeof(frames), "%ld", buffer_frames);
	SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, frames);
	timing_reset();
	audio_opened_at = SDL_GetTicks();
	stream = SDL_OpenAudioDeviceStream(platform_audio_device(FALSE, audio_device_name), &spec, audio_callback, NULL);
	if (!stream && strcmp(audio_device_name, "default"))
		stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_callback, NULL);
	if (!stream)
		return NULL;
	device_timing_read(stream);
	SDL_ResumeAudioStreamDevice(stream);
	return stream;
}

/* (the event thread, each frame) the Mac's output unit set up again
(port/macos/host_audio_output.c: another default device, the device's rate
or channels changed): its timing read again, and the dropout of the change
(the unit stops meanwhile) kept from growing the buffer, as at the device's
opening. And the system's latency, where it is known,
read again as it changes (Bluetooth headphones', or iOS's route: AirPods
connected, the speaker after): logged, and used by the sound's latency log
from then on; SDL's drivers asked once a second */
#define DEVICE_LATENCY_CHECK_MS 1000
static void device_timing_changed(void)
{
	static Uint64 checked_at;
	int timing_now[5] = { 0 };
	char driver[sizeof(device_driver)];
	BOOL unit;
	Uint64 now = SDL_GetTicks();

	if (!device_timing_valid || device_timing[3] < 0)
		return;
	unit = !strcmp(device_driver, "coreaudio unit");
	if (!unit && now - checked_at < DEVICE_LATENCY_CHECK_MS)
		return;
	checked_at = now;
	if (!host_sdl_audio_stream_timing((unsigned int)(uintptr_t)audio_stream, driver, (int)sizeof(driver), timing_now))
		return;
	if (unit && timing_now[4] != device_timing[4])
	{
		platform_log("sound: the output device changed");
		device_timing_read(audio_stream);
		audio_opened_at = now;
		return;
	}
	/* (a change of a millisecond or more) */
	if (timing_now[3] < 0 || abs(timing_now[3] - device_timing[3]) < 1000)
		return;
	platform_log("sound: the system's latency is now %.1f ms (was %.1f ms)", timing_now[3] / 1000.0,
		device_timing[3] / 1000.0);
	device_timing[3] = timing_now[3];
}

/* (the event thread, each frame) the device's dropouts since the log last
said, at most every TIMING_LOG_MS; with audio.buffer_frames 0, the buffer
doubled at a dropout, the device opened again, but not for those in the
first TIMING_SETTLE_MS after it opened (the game starting up) */
#define TIMING_LOG_MS 10000
#define TIMING_SETTLE_MS 5000
static void timing_check(void)
{
	static Uint64 logged_at;
	static unsigned long logged_dropouts, settled_dropouts;
	unsigned long dropouts;
	double silence_ms;
	Uint64 now = SDL_GetTicks();

	pthread_mutex_lock(&timing_lock);
	dropouts = timing.dropouts;
	silence_ms = timing.silence_ms;
	pthread_mutex_unlock(&timing_lock);
	if (dropouts < logged_dropouts)
		logged_dropouts = 0;
	if (now - audio_opened_at < TIMING_SETTLE_MS)
		settled_dropouts = dropouts;
	if (dropouts == logged_dropouts)
		return;
	if (buffer_frames_auto && dropouts > settled_dropouts && buffer_frames < BUFFER_FRAMES_AUTO_MOST)
	{
		long from = buffer_frames;

		buffer_frames *= 2;
		if (buffer_frames > BUFFER_FRAMES_AUTO_MOST)
			buffer_frames = BUFFER_FRAMES_AUTO_MOST;
		platform_log("sound: the device ran dry (%.1f ms of silence since it opened): its buffer grows from %ld to "
			"%ld frames (audio.buffer_frames 0, automatic)", silence_ms, from, buffer_frames);
		SDL_DestroyAudioStream(audio_stream);
		audio_stream = audio_open();
		logged_dropouts = 0;
		logged_at = now;
		if (!audio_stream)
		{
			platform_log("audio: cannot open an audio device (%s); sound is silent", SDL_GetError());
			silent_clock_start();
		}
		return;
	}
	if (logged_at && now - logged_at < TIMING_LOG_MS)
		return;
	platform_log("sound: the device ran dry %lu time%s since it opened, %.1f ms of silence in all (a buffer of %ld "
		"frames: audio.buffer_frames)", dropouts, dropouts == 1 ? "" : "s", silence_ms, buffer_frames);
	logged_dropouts = dropouts;
	logged_at = now;
}

/* audio.stereo_spread, held to 0 to 1 (not a number: 0) */
static float stereo_spread_read(void)
{
	double value = config_real("audio.stereo_spread");

	return value > 0.0 ? (value < 1.0 ? (float)value : 1.0f) : 0.0f;
}

/* audio.hrtf_file: the HRTF fitted to the measured responses of a SOFA
file (hrtf_sofa.c, hrtf_fit); none, or one that cannot be read or fitted
(logged once), the Xbox's */
static void hrtf_load(const char *path)
{
	struct hrtf_sofa sofa;
	char why[192];

	if (!path || !*path)
		return;
	if (!hrtf_sofa_read(path, &sofa, why, sizeof(why)))
	{
		platform_log("audio: audio.hrtf_file \"%s\" is not read (%s): the Xbox's HRTF instead", path, why);
		return;
	}
	if (!hrtf_fit(sofa.measurements, sofa.samples, sofa.rate, sofa.responses, sofa.directions, sofa.delays, why,
		sizeof(why)))
		platform_log("audio: audio.hrtf_file \"%s\" is not fitted (%s): the Xbox's HRTF instead", path, why);
	else
	{
		BOOL fir_ok = hrtf_fir_fit_sofa_raw(sofa.measurements, sofa.samples, sofa.rate, sofa.responses,
			sofa.directions, sofa.delays);

		platform_log("audio: the HRTF is fitted to %s (%lu directions measured, %lu samples at %.0f Hz%s)", path,
			sofa.measurements, sofa.samples, sofa.rate, fir_ok ? ", 64-tap min-phase FIR" : "");
	}
	hrtf_sofa_free(&sofa);
}

/* the improved master stage: any presentation but the Xbox's, or night; the
trim for those presentations only */
static BOOL master_improved_read(void)
{
	const char *propagation = config_string("audio.propagation");

	master_trimmed = !strcmp(propagation, "enhanced") || !strcmp(propagation, "inhouse");
	return night_enabled || master_trimmed;
}

static void audio_start(void)
{
	if (audio_started)
		return;
	audio_started = TRUE;
	master_volume = (float)config_real("audio.volume");
	reverb_enabled = config_boolean("audio.reverb");
	doppler_enabled = config_boolean("audio.doppler");
	night_enabled = !strcmp(config_string("audio.listening_mode"), "night");
	master_improved = master_improved_read();
	stereo_spread = stereo_spread_read();
	sound_on = config_boolean("audio.enabled");
	background_volume = (float)config_real("audio.background_volume");
	sound_gain = sound_on ? 1.0f : 0.0f;
	mix_profile_initialize();
	resampler_mode = resampler_mode_read();
	resampler_initialize();
	resampler_phases_initialize();
	reverb_initialize();
	hrtf_initialize();
	hrtf_load(config_string("audio.hrtf_file"));
	/* (the canceller from the HRTF in use, for audio.spatial "transaural") */
	/* (the HRTF run on stereo, before the device's channels are chosen) */
	{
		unsigned long channels = output_channels;

		output_channels = 2;
		transaural_design();
		output_channels = channels;
	}
	if (!strcmp(config_string("audio.spatial"), "transaural"))
		platform_log("audio: the crosstalk canceller for two speakers %g degrees either side, %d taps, at most %+.1f dB "
			"(its make-up %+.2f dB: the speakers' sum at the ears it takes away)", TRANSAURAL_SPAN, TRANSAURAL_TAPS,
			transaural.peak_db, transaural.makeup_db);
	record_open();
	paced = frames_clock(NULL);
	if (paced)
		platform_log("sound: mixed in step with the frames (debug.frame_time, debug.fixed_step), no device");

	if (!paced && sound_on && platform_sdl_initialize())
	{
		snprintf(audio_device_name, sizeof(audio_device_name), "%s", audio_device_setting());
		output_channels = choose_output_channels(platform_audio_device(FALSE, audio_device_name));
		speaker_panned = output_channels > 2 && speaker_render_panned();
		subwoofer = output_channels == 2 && subwoofer_chosen(config_string("audio.channels"));
		speaker_layout_set(speaker_panned ? output_channels : 0);
		if (subwoofer)
		{
			double hz = config_real("audio.crossover_hz");

			crossover_set(hz > 0.0 ? hz : CROSSOVER_SUBWOOFER);
		}
		else
			crossover_set(speaker_panned ? config_real("audio.crossover_hz") : 0.0);
		platform_log("sound: %s%s", output_described(),
			speaker_panned ? ", the world's sounds panned over the speakers (audio.speaker_render)" : "");
		if (subwoofer)
			platform_log("sound: the bass below %g Hz on the subwoofer (audio.crossover_hz)", crossover.hz);
		buffer_frames_choose();
		audio_device_read_at = config_changes();
		audio_stream = audio_open();
		if (audio_stream)
			return;
		platform_log("cannot open an audio device (%s); sound is silent", SDL_GetError());
		output_channels = 2;
		speaker_panned = FALSE;
		subwoofer = FALSE;
		speaker_layout_set(0);
		crossover_set(0.0);
	}
	silent_clock_start();
}

/* whether to open a device now: the sound turned on (audio.enabled) with
none open (the game started with it off, or none could open), once for each
change of the settings, never for a mix paced by the frames */
static BOOL sound_device_wanted(BOOL started, BOOL paced_mix, BOOL on, BOOL open, unsigned long read_at,
	unsigned long changes)
{
	return started && !paced_mix && on && !open && read_at != changes;
}

/* the sound turned on with no device: one opened, its mix in the silent
clock's place (which stops first, so that only one mixes) */
static void sound_device_open(void)
{
	audio_device_read_at = config_changes();
	if (!platform_sdl_initialize())
		return;
	silent_clock_stop();
	snprintf(audio_device_name, sizeof(audio_device_name), "%s", audio_device_setting());
	buffer_frames_choose();
	audio_stream = audio_open();
	if (audio_stream)
	{
		platform_log("audio: the sound is on: playing on %s (%s)", audio_device_name, output_described());
		return;
	}
	platform_log("audio: cannot open an audio device (%s); sound is silent", SDL_GetError());
	silent_clock_start();
}

/* (the event thread, each frame: sdl_platform.c) audio.output_device
changed (Settings > Audio): the sound goes on on the new device, else the
system's default; audio.enabled turned on with no device open: one opened
(sound_device_open) */
void dsound_sdl_output_device_check(void)
{
	if (sound_device_wanted(audio_started, paced, sound_on, audio_stream != NULL, audio_device_read_at,
		config_changes()))
	{
		sound_device_open();
	}
	if (!audio_stream)
		return;
	device_timing_changed();
	timing_check();
	if (!audio_stream || audio_device_read_at == config_changes())
		return;
	audio_device_read_at = config_changes();
	if (!strcmp(audio_device_name, audio_device_setting()))
		return;
	snprintf(audio_device_name, sizeof(audio_device_name), "%s", audio_device_setting());
	SDL_DestroyAudioStream(audio_stream);
	audio_stream = audio_open();
	if (audio_stream)
	{
		platform_log("audio: playing on %s", audio_device_name);
	}
	else
	{
		/* (none at all: the voices drained in real time, as at the start) */
		platform_log("audio: cannot open an audio device (%s); sound is silent", SDL_GetError());
		silent_clock_start();
	}
}

/* ---------- completion */

/* (voices_lock) a packet's samples let go of: freed if the mixer finished it
(it reads them no more), else once it has taken a hand-off since (it may
hold the packet until then) */
static void packet_release(struct voice_packet *entry)
{
	if (entry->finished)
		free(entry->samples);
	else
		retire(entry->samples);
	entry->samples = NULL;
}

/* completes the head packet; called with the lock held, which the game's
callback runs without */
static void stream_complete_head(struct sdl_stream *stream, DWORD status, DWORD completed_size)
{
	struct voice_packet *entry = &stream->packets[stream->packet_head];
	XMEDIAPACKET packet = entry->packet;

	packet_release(entry);
	entry->finished = FALSE;
	stream->packet_head = (stream->packet_head + 1) % MAXIMUM_STREAM_PACKETS;
	stream->packet_count--;
	if (packet.pdwCompletedSize)
		*packet.pdwCompletedSize = completed_size;
	if (packet.pdwStatus)
		*packet.pdwStatus = status;
	if (stream->callback)
	{
		pthread_mutex_unlock(&voices_lock);
		stream->callback(stream->context, packet.pContext, status);
		pthread_mutex_lock(&voices_lock);
	}
	else if (packet.hCompletionEvent)
	{
		SetEvent(packet.hCompletionEvent);
	}
}

static void streams_complete_finished(void)
{
	struct sdl_stream *stream;

	pthread_mutex_lock(&voices_lock);
	for (stream = streams; stream; stream = stream->next)
	{
		while (stream->packet_count && stream->packets[stream->packet_head].finished)
			stream_complete_head(stream, XMEDIAPACKET_STATUS_SUCCESS, stream->packets[stream->packet_head].packet.dwMaxSize);
	}
	pthread_mutex_unlock(&voices_lock);
}

/* ---------- stream interface */

static struct sdl_stream *stream_from_interface(void *stream)
{
	return (struct sdl_stream *)stream;
}

static ULONG STDMETHODCALLTYPE stream_add_reference(IDirectSoundStream *object)
{
	struct sdl_stream *stream = stream_from_interface(object);
	ULONG count;

	pthread_mutex_lock(&voices_lock);
	count = ++stream->reference_count;
	pthread_mutex_unlock(&voices_lock);
	return count;
}

static HRESULT STDMETHODCALLTYPE stream_flush(IDirectSoundStream *object);

static ULONG STDMETHODCALLTYPE stream_release(IDirectSoundStream *object)
{
	struct sdl_stream *stream = stream_from_interface(object);
	struct sdl_stream **link;
	ULONG count;

	pthread_mutex_lock(&voices_lock);
	count = --stream->reference_count;
	pthread_mutex_unlock(&voices_lock);
	if (count)
		return count;

	stream_flush(object);
	pthread_mutex_lock(&voices_lock);
	if (sound_latency.stream == stream)
		memset(&sound_latency, 0, sizeof(sound_latency));
	for (link = &streams; *link; link = &(*link)->next)
	{
		if (*link == stream)
		{
			*link = stream->next;
			break;
		}
	}
	/* (the mixer may hold it until its next hand-off) */
	retire(stream->echo);
	retire(stream);
	pthread_mutex_unlock(&voices_lock);
	return 0;
}

static HRESULT STDMETHODCALLTYPE stream_get_info(IDirectSoundStream *object, LPXMEDIAINFO information)
{
	struct sdl_stream *stream = stream_from_interface(object);

	memset(information, 0, sizeof(*information));
	information->dwFlags = XMO_STREAMF_FIXED_SAMPLE_SIZE | XMO_STREAMF_INPUT_ASYNC;
	information->dwInputSize = stream->adpcm ? XBOX_ADPCM_BLOCK_BYTES * stream->channels : 2 * stream->channels;
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_get_status(IDirectSoundStream *object, LPDWORD status)
{
	struct sdl_stream *stream = stream_from_interface(object);

	pthread_mutex_lock(&voices_lock);
	*status = stream->packet_count < MAXIMUM_STREAM_PACKETS ? XMO_STATUSF_ACCEPT_INPUT_DATA : 0;
	pthread_mutex_unlock(&voices_lock);
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_process(IDirectSoundStream *object, LPCXMEDIAPACKET input, LPCXMEDIAPACKET output)
{
	struct sdl_stream *stream = stream_from_interface(object);
	struct voice_packet *entry;
	unsigned long frames = 0;
	short *samples;

	(void)output;
	if (!input)
		return E_INVALIDARG;
	if (DSLOG_ON && input->pvBuffer)
		dsound_log_packet(stream->log_number, input->pvBuffer, input->dwMaxSize);
	/* decode outside the lock */
	samples = stream->adpcm ?
		decode_adpcm(input->pvBuffer, input->dwMaxSize, stream->channels, &frames) :
		decode_pcm(input->pvBuffer, input->dwMaxSize, stream->channels, &frames);
	pthread_mutex_lock(&voices_lock);
	if (stream->packet_count == MAXIMUM_STREAM_PACKETS)
	{
		pthread_mutex_unlock(&voices_lock);
		free(samples);
		return E_OUTOFMEMORY;
	}
	entry = &stream->packets[(stream->packet_head + stream->packet_count) % MAXIMUM_STREAM_PACKETS];
	entry->packet = *input;
	entry->samples = samples;
	entry->frames = samples ? frames : 0;
	entry->finished = FALSE;
	/* a stream that ran dry starts over, as the mixer takes the packet
	(voice_hand_off) */
	entry->restart = !stream->packet_count;
	if (input->pdwStatus)
		*input->pdwStatus = XMEDIAPACKET_STATUS_PENDING;
	if (input->pdwCompletedSize)
		*input->pdwCompletedSize = 0;
	if (!stream->packet_count)
	{
		/* (debug.latency_log: the voice started after the weapon fired) */
		if (sound_latency.armed_ns && !sound_latency.stream)
		{
			sound_latency.stream = stream;
			sound_latency.act_ns = sound_latency.armed_ns;
			sound_latency.start_ns = SDL_GetTicksNS();
			sound_latency.armed_ns = 0;
		}
	}
	stream->packet_count++;
	stream->submitted++;
	pthread_mutex_unlock(&voices_lock);
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_discontinuity(IDirectSoundStream *object)
{
	(void)object;
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE stream_flush(IDirectSoundStream *object)
{
	struct sdl_stream *stream = stream_from_interface(object);

	if (DSLOG_ON)
		dsound_log("F", "%lu", stream->log_number);

	pthread_mutex_lock(&voices_lock);
	/* (the mixer takes none of the packets while they are completed, the
	lock let go for the game's callback; once they are, it lets go of those
	it holds and starts the voice over: voice_hand_off) */
	stream->flush = VOICE_FLUSHING;
	while (stream->packet_count)
	{
		struct voice_packet *head = &stream->packets[stream->packet_head];

		/* Cancellation is synchronous. SUCCESS would let the game's
		completion callback refill the stream we are stopping. */
		stream_complete_head(stream, XMEDIAPACKET_STATUS_FLUSHED,
			head->finished ? head->packet.dwMaxSize : 0);
	}
	stream->flush = VOICE_FLUSHED;
	/* (the next sound on the channel says where it is) */
	stream->pending.stereo_positioned = FALSE;
	stream->pending_changed = TRUE;
	pthread_mutex_unlock(&voices_lock);
	return S_OK;
}

/* A stereo voice of a sound in the world (`positioned`) is a 3D voice at
`position`, moving at `velocity` (DirectSound's axes, as the game gives a 3D
channel's: relative to the listener, units a second), heard as a mono 3D
voice is, its channels mixed to one (voice_in_world): through the HRTF or
the pan, Doppler shifted, and muffled and reverberated by its I3DL2 source,
which the game sets as a 3D channel's. The game fades its volume with
distance itself, from `minimum_distance`. Not positioned, it plays as the
Xbox played every stereo sound, unpanned and dry. (sound_manager.c,
update_channels: sound_dsound_xbox.c calls this.) */
void dsound_sdl_stream_set_stereo_position(IDirectSoundStream *object, BOOL positioned, const float *position,
	const float *velocity, float minimum_distance)
{
	struct sdl_stream *stream = stream_from_interface(object);

	pthread_mutex_lock(&voices_lock);
	stream->pending.stereo_positioned = positioned && stream->channels == 2;
	memcpy(stream->pending.position, position, sizeof(stream->pending.position));
	memcpy(stream->pending.velocity, velocity, sizeof(stream->pending.velocity));
	/* (as the game gives a 3D channel: no maximum) */
	stream->pending.minimum_distance = minimum_distance > 0.0f ? minimum_distance : 0.0f;
	stream->pending.maximum_distance = 3.4e38f;
	stream->pending_changed = TRUE;
	pthread_mutex_unlock(&voices_lock);
}

/* the bus of the stream's sound for audio.listening_mode "night" (night_mix):
0 effects, 1 dialogue (a sound class marked speech: the scripts'), 2 music, 3 the
units' chatter (_sound_class_unit_dialog, speech that ducks nothing) (sound_manager.c:
sound_dsound_xbox.c calls this). Every other mode mixes them alike. */
void dsound_sdl_stream_set_bus(IDirectSoundStream *object, int bus)
{
	struct sdl_stream *stream = stream_from_interface(object);

	pthread_mutex_lock(&voices_lock);
	stream->pending.bus = bus;
	stream->pending_changed = TRUE;
	pthread_mutex_unlock(&voices_lock);
}

static IDirectSoundStreamVtbl stream_vtable =
{
	stream_add_reference,
	stream_release,
	stream_get_info,
	stream_get_status,
	stream_process,
	stream_discontinuity,
	stream_flush,
};

/* ---------- the DirectSound object */

struct sdl_direct_sound
{
	ULONG reference_count;
};

static struct sdl_direct_sound direct_sound = { 0 };

HRESULT WINAPI DirectSoundCreate(LPGUID device_id, LPDIRECTSOUND *result, LPUNKNOWN outer)
{
	(void)device_id;
	(void)outer;
	audio_start();
	direct_sound.reference_count++;
	*result = (LPDIRECTSOUND)&direct_sound;
	return DS_OK;
}

ULONG WINAPI IDirectSound_Release(LPDIRECTSOUND sound)
{
	(void)sound;
	return direct_sound.reference_count ? --direct_sound.reference_count : 0;
}

/* debug.audio_log: each 3D voice playing (a sound placed in the world),
where it is from the listener and its gains, as the mixer had them at its
last hand-off (voices_report_make), logged without the lock */
static void voices_log(void)
{
	static Uint64 logged_at;
	static struct voice_report reported[VOICES_REPORTED];
	unsigned long count = 0, index;
	Uint64 now = SDL_GetTicks();

	if (now - logged_at < 200)
		return;
	logged_at = now;
	/* (what the mixing costs: its time over the time it mixed; and where
	the recording is) */
	if (mix_frames)
	{
		char recorded[48] = "";
		Sint64 latest_ns;
		unsigned long dropouts;
		double silence_ms;

		if (record_on)
			snprintf(recorded, sizeof(recorded), "; %.2f s recorded",
				(double)dsound_sdl_recorded_frames() / OUTPUT_RATE);
		pthread_mutex_lock(&timing_lock);
		latest_ns = timing.latest_ns;
		timing.latest_ns = 0;
		dropouts = timing.dropouts;
		silence_ms = timing.silence_ms;
		pthread_mutex_unlock(&timing_lock);
		platform_log("audio: mixing took %.2f%% of the time it mixed (the HRTF %s)%s; the device waited %.2f ms "
			"at most of the %.2f ms it had queued, %lu dropouts (%.1f ms) since it opened; %lu hand-offs left for "
			"the next mix (a game thread held the lock)", 100.0 *
			(double)mix_nanoseconds / ((double)mix_frames * 1.0e9 / OUTPUT_RATE), hrtf_enabled ? "on" : "off",
			recorded, (double)latest_ns / 1.0e6, (double)timing.slack_ns / 1.0e6, dropouts, silence_ms,
			hand_offs_skipped);
		mix_nanoseconds = 0;
		mix_frames = 0;
	}
	pthread_mutex_lock(&voices_lock);
	if (voices_report.ready)
	{
		count = voices_report.count;
		memcpy(reported, voices_report.voices, count * sizeof(reported[0]));
		voices_report.ready = FALSE;
	}
	voices_report.wanted = TRUE;
	pthread_mutex_unlock(&voices_lock);
	for (index = 0; index < count; index++)
	{
		const struct voice_report *report = &reported[index];
		const struct hrtf_parameters *parameters = &report->parameters;
		char heard[160] = "";

		if (report->hrtf_on)
		{
			snprintf(heard, sizeof(heard), "; HRTF: the right ear %+.0f us after the left; left ear 250 Hz %+.1f "
				"dB, 2 kHz %+.1f, 8 kHz %+.1f; right ear %+.1f, %+.1f, %+.1f",
				(parameters->delay[1] - parameters->delay[0]) * 1.0e6f / OUTPUT_RATE, parameters->decibels[0][0],
				parameters->decibels[0][2], parameters->decibels[0][6], parameters->decibels[1][0],
				parameters->decibels[1][2], parameters->decibels[1][6]);
		}
		platform_log("audio: voice %p: %.2f m ahead, %.2f right, %.2f up (minimum distance %.2f m); gains left %.1f "
			"dB, right %.1f dB; Doppler x%.3f%s", (const void *)report->stream, report->ahead, report->right,
			report->up, report->minimum_distance,
			report->left_gain > 0.0f ? 20.0f * log10f(report->left_gain) : -999.0f,
			report->right_gain > 0.0f ? 20.0f * log10f(report->right_gain) : -999.0f, report->doppler, heard);
	}
}

#ifdef HALO_VR
int halo_vr_running(void);
#endif

/* (the host: port/android/host/host_audio_route.c) what the system's sound
plays on: 1 headphones, 0 speakers, -1 unknown; kept current by the host as
the output device changes, and cheap to ask */
int host_audio_headphones(void);

VOID WINAPI DirectSoundDoWork(void)
{
	static unsigned long volume_read_at = (unsigned long)-1;
	static BOOL log_voices;
	static char spatial_setting[16] = "auto";
	static int logged_headphones = -2;
	static BOOL logged_hrtf, logged_transaural;
	BOOL vr_running = FALSE, vr_hrtf = FALSE;
	int headphones;
#ifdef HALO_VR
	static BOOL hrtf_setting;
#endif
	static unsigned long long log_flushed_ns;

	/* (debug.dsound_log written out about once a second) */
	if (dsound_log_text && SDL_GetTicksNS() - log_flushed_ns > 1000000000ull)
	{
		log_flushed_ns = SDL_GetTicksNS();
		dsound_log_flush();
	}
	/* (audio.volume, audio.reverb, audio.doppler, audio.listening_mode, audio.stereo_spread, audio.enabled,
	audio.background_volume and audio.resampler read again when the settings change: on the game's thread, not the mixer's,
	whose lock the config's file I/O would hold) */
	if (volume_read_at != config_changes())
	{
		volume_read_at = config_changes();
		master_volume = (float)config_real("audio.volume");
		reverb_enabled = config_boolean("audio.reverb");
		doppler_enabled = config_boolean("audio.doppler");
		night_enabled = !strcmp(config_string("audio.listening_mode"), "night");
		master_improved = master_improved_read();
		stereo_spread = stereo_spread_read();
		sound_on = config_boolean("audio.enabled");
		background_volume = (float)config_real("audio.background_volume");
		log_voices = config_boolean("debug.audio_log");
		snprintf(spatial_setting, sizeof(spatial_setting), "%s", config_string("audio.spatial"));
#ifdef HALO_VR
		hrtf_setting = config_boolean("vr.hrtf");
#endif
		resampler_mode = resampler_mode_read();
	}
#ifdef HALO_VR
	/* (in the VR mode, vr.hrtf, as before) */
	vr_running = halo_vr_running() != 0;
	vr_hrtf = hrtf_setting;
#endif
	/* (the window in the background: audio.background_volume's gain, which
	the mixer fades to; in the VR mode the headset is looked at, not the
	window) */
	in_background = !vr_running && platform_window_background();
	/* the HRTF, or the pan (audio.spatial), each frame: the mixer
	crossfades each voice from one to the other as it changes; what the
	host says the sound plays on is logged */
	headphones = host_audio_headphones();
	/* (on 5.1 too, to the front and back pairs, as the Xbox's AC-3:
	surround_split) */
	hrtf_enabled = !speaker_panned && spatial_hrtf(spatial_setting, vr_running, vr_hrtf);
	/* (audio.spatial "transaural": on stereo, not in the VR mode) */
	__atomic_store_n(&transaural_wanted, hrtf_enabled && !vr_running && output_channels == 2 &&
		!strcmp(spatial_setting, "transaural"), __ATOMIC_RELAXED);
	if (headphones != logged_headphones || hrtf_enabled != logged_hrtf || transaural_wanted != logged_transaural)
	{
		logged_headphones = headphones;
		logged_hrtf = hrtf_enabled;
		logged_transaural = transaural_wanted;
		platform_log("audio: the sound plays on %s; the world's sounds %s (audio.spatial \"%s\"%s)",
			headphones > 0 ? "headphones" : headphones == 0 ? "speakers" : "a device not known (speakers)",
			speaker_panned ? "panned over the speakers round you (audio.speaker_render \"panned\")" :
			hrtf_enabled ? (output_channels == 6 ? "through the HRTF, on the 5.1's front and back pairs" :
			transaural_wanted ? "through the HRTF and the crosstalk canceller, for two speakers in front" :
			"through the HRTF") : "panned",
			spatial_setting, vr_running ? ", the VR mode: vr.hrtf" : "");
	}
	if (log_voices)
		voices_log();
	if (mix_profile_on)
		mix_profiles_log();
	streams_complete_finished();
	retired_free();
}

VOID WINAPI DirectSoundUseFullHRTF(void)
{
}

HRESULT WINAPI IDirectSound_GetCaps(LPDIRECTSOUND sound, LPDSCAPS caps)
{
	(void)sound;
	memset(caps, 0, sizeof(*caps));
	caps->dwFree2DBuffers = 64;
	caps->dwFree3DBuffers = 64;
	caps->dwFreeBufferSGEs = 2047;
	caps->dwMemoryAllocated = 0;
	return DS_OK;
}

HRESULT WINAPI IDirectSound_GetSpeakerConfig(LPDIRECTSOUND sound, LPDWORD speaker_config)
{
	(void)sound;
	*speaker_config = output_channels >= 6 ? DSSPEAKER_ENABLE_AC3 : DSSPEAKER_STEREO;
	return DS_OK;
}

HRESULT WINAPI IDirectSound_DownloadEffectsImage(LPDIRECTSOUND sound, LPCVOID image, DWORD image_size,
	LPCDSEFFECTIMAGELOC image_location, LPDSEFFECTIMAGEDESC *image_description)
{
	(void)sound;
	(void)image;
	(void)image_size;
	(void)image_location;
	if (image_description)
		*image_description = NULL;
	return DS_OK;
}

HRESULT WINAPI IDirectSound_CommitDeferredSettings(LPDIRECTSOUND sound) { (void)sound; return DS_OK; }
HRESULT WINAPI IDirectSound_SetMixBinHeadroom(LPDIRECTSOUND sound, DWORD mix_bin_mask, DWORD headroom) { (void)sound; (void)mix_bin_mask; (void)headroom; return DS_OK; }
void dsound_sdl_set_room_shape(const float *shape)
{
	pthread_mutex_lock(&voices_lock);
	if (shape)
		memcpy(room_shape_set, shape, sizeof(room_shape_set));
	else
		memset(room_shape_set, 0, sizeof(room_shape_set));
	room_shape_changed = TRUE;
	pthread_mutex_unlock(&voices_lock);
}

void dsound_sdl_set_elevation_cues(int on)
{
	/* (synthesize the 64-tap KEMAR FIR table outside voices_lock before enabling) */
	if (on && !hrtf_fir_ready)
		hrtf_fir_synthesize_kemar();
	pthread_mutex_lock(&voices_lock);
	elevation_cues_on = on ? TRUE : FALSE;
	pthread_mutex_unlock(&voices_lock);
}

void dsound_sdl_set_diffuse_eq(int on)
{
	pthread_mutex_lock(&voices_lock);
	diffuse_eq_on = on ? TRUE : FALSE;
	pthread_mutex_unlock(&voices_lock);
}

void dsound_sdl_set_arrival_delay(int on)
{
	pthread_mutex_lock(&voices_lock);
	arrival_delay_on = on ? TRUE : FALSE;
	pthread_mutex_unlock(&voices_lock);
}

void dsound_sdl_set_rain(float amount)
{
	pthread_mutex_lock(&voices_lock);
	rain_target = amount > 1.0f ? 1.0f : amount > 0.0f ? amount : 0.0f;
	pthread_mutex_unlock(&voices_lock);
}

void dsound_sdl_set_near_field(int on)
{
	/* (the table worked out before it is used, outside the lock) */
	if (on)
		near_field_initialize();
	pthread_mutex_lock(&voices_lock);
	near_field_on = on ? TRUE : FALSE;
	pthread_mutex_unlock(&voices_lock);
}

HRESULT WINAPI IDirectSound_SetI3DL2Listener(LPDIRECTSOUND sound, LPCDSI3DL2LISTENER listener_properties, DWORD apply)
{
	(void)sound;
	(void)apply;
	if (DSLOG_ON)
		dsound_log("LE", "%ld %ld %.4f %.4f %.4f %ld %.4f %ld %.4f %.4f %.4f %.4f", (long)listener_properties->lRoom,
			(long)listener_properties->lRoomHF, listener_properties->flRoomRolloffFactor, listener_properties->flDecayTime,
			listener_properties->flDecayHFRatio, (long)listener_properties->lReflections,
			listener_properties->flReflectionsDelay, (long)listener_properties->lReverb, listener_properties->flReverbDelay,
			listener_properties->flDiffusion, listener_properties->flDensity, listener_properties->flHFReference);
	pthread_mutex_lock(&voices_lock);
	environment_set = *listener_properties;
	environment_changed = TRUE;
	pthread_mutex_unlock(&voices_lock);
	return DS_OK;
}

HRESULT WINAPI IDirectSound_SetDistanceFactor(LPDIRECTSOUND sound, FLOAT factor, DWORD apply)
{
	(void)sound;
	(void)apply;
	if (DSLOG_ON)
		dsound_log("LD", "%.4f", factor);
	pthread_mutex_lock(&voices_lock);
	listener_set.distance_factor = factor > 0.0f ? factor : 1.0f;
	listener_changed = TRUE;
	pthread_mutex_unlock(&voices_lock);
	return DS_OK;
}

HRESULT WINAPI IDirectSound_SetRolloffFactor(LPDIRECTSOUND sound, FLOAT factor, DWORD apply)
{
	(void)sound;
	(void)apply;
	if (DSLOG_ON)
		dsound_log("LR", "%.4f", factor);
	pthread_mutex_lock(&voices_lock);
	listener_set.rolloff_factor = factor >= 0.0f ? factor : 1.0f;
	listener_changed = TRUE;
	pthread_mutex_unlock(&voices_lock);
	return DS_OK;
}

HRESULT WINAPI IDirectSound_SetPosition(LPDIRECTSOUND sound, FLOAT x, FLOAT y, FLOAT z, DWORD apply)
{
	(void)sound;
	(void)apply;
	if (DSLOG_ON)
		dsound_log("LP", "%.4f %.4f %.4f", x, y, z);
	pthread_mutex_lock(&voices_lock);
	listener_set.position[0] = x;
	listener_set.position[1] = y;
	listener_set.position[2] = z;
	listener_changed = TRUE;
	pthread_mutex_unlock(&voices_lock);
	return DS_OK;
}

HRESULT WINAPI IDirectSound_SetVelocity(LPDIRECTSOUND sound, FLOAT x, FLOAT y, FLOAT z, DWORD apply)
{
	(void)sound;
	(void)apply;
	if (DSLOG_ON)
		dsound_log("LV", "%.4f %.4f %.4f", x, y, z);
	pthread_mutex_lock(&voices_lock);
	listener_set.velocity[0] = x;
	listener_set.velocity[1] = y;
	listener_set.velocity[2] = z;
	listener_changed = TRUE;
	pthread_mutex_unlock(&voices_lock);
	return DS_OK;
}

static void normalize3(float *vector)
{
	float length = sqrtf(dot3(vector, vector));

	if (length > 1.0e-6f)
	{
		vector[0] /= length;
		vector[1] /= length;
		vector[2] /= length;
	}
}

HRESULT WINAPI IDirectSound_SetOrientation(LPDIRECTSOUND sound, FLOAT x_front, FLOAT y_front, FLOAT z_front,
	FLOAT x_top, FLOAT y_top, FLOAT z_top, DWORD apply)
{
	(void)sound;
	(void)apply;
	if (DSLOG_ON)
		dsound_log("LO", "%.4f %.4f %.4f %.4f %.4f %.4f", x_front, y_front, z_front, x_top, y_top, z_top);
	pthread_mutex_lock(&voices_lock);
	listener_set.front[0] = x_front;
	listener_set.front[1] = y_front;
	listener_set.front[2] = z_front;
	listener_set.top[0] = x_top;
	listener_set.top[1] = y_top;
	listener_set.top[2] = z_top;
	normalize3(listener_set.front);
	normalize3(listener_set.top);
	listener_changed = TRUE;
	pthread_mutex_unlock(&voices_lock);
	return DS_OK;
}

HRESULT WINAPI IDirectSound_CreateSoundStream(LPDIRECTSOUND sound, LPCDSSTREAMDESC description,
	LPDIRECTSOUNDSTREAM *result, LPUNKNOWN outer)
{
	struct sdl_stream *stream = calloc(1, sizeof(*stream));
	const WAVEFORMATEX *format = description->lpwfxFormat;

	(void)sound;
	(void)outer;
	if (!stream)
		return E_OUTOFMEMORY;
	stream->object.lpVtbl = &stream_vtable;
	stream->reference_count = 1;
	stream->callback = description->lpfnCallback;
	stream->context = description->lpvContext;
	stream->adpcm = format && format->wFormatTag == WAVE_FORMAT_XBOX_ADPCM;
	stream->channels = format && format->nChannels == 2 ? 2 : 1;
	stream->sample_rate = format ? format->nSamplesPerSec : 0;
	stream->pending.frequency = stream->sample_rate;
	stream->pending.volume = 1.0f;
	/* DirectSound's default mix bins: a mono voice to both fronts, a
	stereo voice's channels to the front left and right */
	stream->pending.mix_left = 1.0f;
	stream->pending.mix_right = 1.0f;
	stream->pending.surround_bins[0][0] = 1.0f;
	stream->pending.surround_bins[stream->channels - 1][1] = 1.0f;
	stream->has_3d = (description->dwFlags & DSSTREAMCAPS_CTRL3D) != 0;
	if (DSLOG_ON)
	{
		pthread_mutex_lock(&dsound_log_lock);
		stream->log_number = ++dsound_log_streams;
		pthread_mutex_unlock(&dsound_log_lock);
		dsound_log("C", "%lu %u %u %lu %d", stream->log_number, format ? (unsigned)format->wFormatTag : 0u,
			(unsigned)stream->channels, (unsigned long)stream->sample_rate, stream->has_3d ? 1 : 0);
	}
	stream->pending.mode = DS3DMODE_NORMAL;
	stream->pending.minimum_distance = DS3D_DEFAULTMINDISTANCE;
	stream->pending.maximum_distance = DS3D_DEFAULTMAXDISTANCE;
	/* (the mixer's side the same, before the mixer can see it) */
	voice_settings_take(stream);
	resampler_reset(stream);
	/* (no cut playing: voice_cut) */
	stream->cut_played = CUT_FADE_FRAMES;
	pthread_mutex_lock(&voices_lock);
	stream->next = streams;
	streams = stream;
	pthread_mutex_unlock(&voices_lock);
	*result = &stream->object;
	return DS_OK;
}

/* January-era DirectSound exports the game declares itself
(sound_dsound_xbox.c); the XDK 3911 headers no longer carry them */

void __stdcall DirectSoundStopStream(LPDIRECTSOUNDSTREAM stream)
{
	stream_flush(stream);
}

unsigned long __stdcall DirectSoundGetStreamVoiceStatus(LPDIRECTSOUNDSTREAM stream)
{
	struct sdl_stream *record = stream_from_interface(stream);
	unsigned long active;

	pthread_mutex_lock(&voices_lock);
	active = record->packet_count != 0;
	pthread_mutex_unlock(&voices_lock);
	return active;
}

/* (the voice's settings on the game's side, record) */
#define STREAM_SETTER(body) \
	struct voice_settings *record = &stream_from_interface(stream)->pending; \
	pthread_mutex_lock(&voices_lock); \
	body; \
	stream_from_interface(stream)->pending_changed = TRUE; \
	pthread_mutex_unlock(&voices_lock); \
	return DS_OK;

HRESULT WINAPI IDirectSoundStream_SetFrequency(LPDIRECTSOUNDSTREAM stream, DWORD frequency)
{
	DSLOG_STREAM("Q", "%lu", (unsigned long)frequency);
	STREAM_SETTER(record->frequency = frequency ? frequency : stream_from_interface(stream)->sample_rate)
}

HRESULT WINAPI IDirectSoundStream_SetVolume(LPDIRECTSOUNDSTREAM stream, LONG volume)
{
	DSLOG_STREAM("V", "%ld", (long)volume);
	STREAM_SETTER(record->volume = gain_from_millibels(volume))
}

/* the speaker bins of a mask, for 5.1, in the order of its set bits: a stereo
voice sends its left channel to the first, third, ... and its right to the
second, fourth, ... (the game's stereo voices on AC-3 take front left, front
right, back left, back right). The crosstalk, reverb and effect sends are not
speakers. volumes is NULL for 0 dB. */
static void stream_set_surround_bins(struct voice_settings *record, unsigned long channels, DWORD mix_bin_mask,
	const LONG *volumes, BOOL clear)
{
	unsigned long bit, index = 0;

	if (clear)
		memset(record->surround_bins, 0, sizeof(record->surround_bins));
	for (bit = 0; bit < 32; bit++)
	{
		if (!(mix_bin_mask & (1UL << bit)))
			continue;
		if ((1UL << bit) & DSMIXBIN_SPEAKER_MASK)
		{
			record->surround_bins[channels == 2 ? index & 1 : 0][bit] =
				volumes ? gain_from_millibels(volumes[index]) : 1.0f;
		}
		index++;
	}
}

HRESULT WINAPI IDirectSoundStream_SetMixBins(LPDIRECTSOUNDSTREAM stream, DWORD mix_bin_mask)
{
	DSLOG_STREAM("B", "%lu", (unsigned long)mix_bin_mask);
	STREAM_SETTER(
		record->mix_left = (mix_bin_mask & DSMIXBIN_FRONT_LEFT) ? 1.0f : 0.0f;
		record->mix_right = (mix_bin_mask & DSMIXBIN_FRONT_RIGHT) ? 1.0f : 0.0f;
		stream_set_surround_bins(record, stream_from_interface(stream)->channels, mix_bin_mask, NULL, TRUE))
}

/* volumes come in the order of the set bits of the mask */
HRESULT WINAPI IDirectSoundStream_SetMixBinVolumes(LPDIRECTSOUNDSTREAM stream, DWORD mix_bin_mask, const LONG *volumes)
{
	struct voice_settings *record = &stream_from_interface(stream)->pending;
	unsigned long bit, index = 0;

	if (DSLOG_ON)
	{
		char text[400];
		size_t used = 0;
		unsigned long count = 0;

		for (bit = 0; bit < 32; bit++)
		{
			if ((mix_bin_mask & (1ul << bit)) && used < sizeof(text) - 16)
				used += (size_t)snprintf(text + used, sizeof(text) - used, " %ld", (long)volumes[count++]);
		}
		text[used] = 0;
		DSLOG_STREAM("U", "%lu%s", (unsigned long)mix_bin_mask, text);
	}
	pthread_mutex_lock(&voices_lock);
	for (bit = 0; bit < 32; bit++)
	{
		if (!(mix_bin_mask & (1UL << bit)))
			continue;
		if ((1UL << bit) == DSMIXBIN_FRONT_LEFT)
			record->mix_left = gain_from_millibels(volumes[index]);
		else if ((1UL << bit) == DSMIXBIN_FRONT_RIGHT)
			record->mix_right = gain_from_millibels(volumes[index]);
		index++;
	}
	stream_set_surround_bins(record, stream_from_interface(stream)->channels, mix_bin_mask, volumes, FALSE);
	stream_from_interface(stream)->pending_changed = TRUE;
	pthread_mutex_unlock(&voices_lock);
	return DS_OK;
}

HRESULT WINAPI IDirectSoundStream_SetMode(LPDIRECTSOUNDSTREAM stream, DWORD mode, DWORD apply)
{
	(void)apply;
	DSLOG_STREAM("M", "%lu", (unsigned long)mode);
	STREAM_SETTER(record->mode = mode)
}

HRESULT WINAPI IDirectSoundStream_SetPosition(LPDIRECTSOUNDSTREAM stream, FLOAT x, FLOAT y, FLOAT z, DWORD apply)
{
	(void)apply;
	DSLOG_STREAM("X", "%.4f %.4f %.4f", x, y, z);
	STREAM_SETTER(record->position[0] = x; record->position[1] = y; record->position[2] = z)
}

/* audio.propagation "enhanced": the voice's direct path from the acoustic
scene (voice_acoustic; NULL: the game's own, as "xbox" leaves it) */
HRESULT WINAPI dsound_sdl_stream_set_acoustic(LPDIRECTSOUNDSTREAM stream, const struct voice_acoustic *acoustic)
{
	/* (its reflections' signal, once it has any: allocated here and handed
	over under the lock with them; none to be had, none heard) */
	struct sdl_stream *voice = stream_from_interface(stream);
	float *echo = acoustic && (acoustic->reflection_count > 0 || acoustic->coupled_gain > 0.0f ||
		acoustic->late_area > 0.0f) && !voice->echo ?
		calloc(2 * ECHO_FRAMES, sizeof(float)) : NULL;

	STREAM_SETTER(
		if (echo) voice->echo = echo;
		if (acoustic)
		{
			record->acoustic = *acoustic;
			if (!voice->echo)
			{
				record->acoustic.reflection_count = 0;
				record->acoustic.coupled_gain = 0.0f;
				record->acoustic.late_area = 0.0f;
			}
		}
		else
			record->acoustic.on = FALSE)
}

/* inhouse (upgrade #5): bypass the redundant 2001 Xbox I3DL2 reverb send */
HRESULT WINAPI dsound_sdl_stream_set_late_only(LPDIRECTSOUNDSTREAM stream, BOOL late_only)
{
	STREAM_SETTER(record->acoustic.late_only = late_only ? TRUE : FALSE)
}

HRESULT WINAPI IDirectSoundStream_SetMinDistance(LPDIRECTSOUNDSTREAM stream, FLOAT distance, DWORD apply)
{
	(void)apply;
	DSLOG_STREAM("N", "%.4f", distance);
	STREAM_SETTER(record->minimum_distance = distance)
}

HRESULT WINAPI IDirectSoundStream_SetMaxDistance(LPDIRECTSOUNDSTREAM stream, FLOAT distance, DWORD apply)
{
	(void)apply;
	DSLOG_STREAM("K", "%.9g", distance);
	STREAM_SETTER(record->maximum_distance = distance)
}

HRESULT WINAPI IDirectSoundStream_SetI3DL2Source(LPDIRECTSOUNDSTREAM stream, LPCDSI3DL2BUFFER source, DWORD apply)
{
	LONG direct, direct_hf, room, room_hf;

	(void)apply;
	DSLOG_STREAM("S", "%ld %ld %ld %ld %.4f %ld %.4f %ld %.4f", (long)source->lDirect, (long)source->lDirectHF,
		(long)source->lRoom, (long)source->lRoomHF, source->flRoomRolloffFactor, (long)source->Obstruction.lHFLevel,
		source->Obstruction.flLFRatio, (long)source->Occlusion.lHFLevel, source->Occlusion.flLFRatio);
	/* the direct path: at low frequencies obstruction and occlusion take
	their LF ratio of their high frequency levels, which (with the source's
	own) muffle it above the HF reference */
	direct = source->lDirect +
		(LONG)(source->Obstruction.lHFLevel * source->Obstruction.flLFRatio) +
		(LONG)(source->Occlusion.lHFLevel * source->Occlusion.flLFRatio);
	if (direct > 0)
		direct = 0;
	direct_hf = source->lDirect + source->lDirectHF + source->Obstruction.lHFLevel + source->Occlusion.lHFLevel;
	/* the room send: occlusion lowers and muffles it as it does the direct
	path; obstruction does not lower it, but its muffling (its high
	frequency level over its LF ratio's part) reaches it too. The Xbox
	muffles a voice once, before its mix bins, the reverb's among them: an
	Xbox recording of a voice obstructed by -1200 (LF ratio 0) in a hall is
	the recording of it occluded by -1200, sample for sample (the
	difference 38 dB down, the noise's), the reverb's tail as muffled as
	the direct sound */
	room = source->lRoom + (LONG)(source->Occlusion.lHFLevel * source->Occlusion.flLFRatio);
	/* the source's own Room HF does nothing: recorded on an Xbox (the test
	bed's ninth run), the cave's reverb of a voice at a Room HF of -1204
	was as loud at 10 kHz as at 250 Hz, and one at a Room and Room HF of
	-1204 (the game's for most of its 3D sounds) or -2000 was 12 or 20 dB
	down at every frequency, to 0.1 dB; the listener's Room HF (each
	environment's) and occlusion's muffling reach the send as before. Taken
	as the I3DL2 level it is, it muffled the reverberation of nearly every
	3D sound by 12 dB more at the HF reference */
	room_hf = source->lRoom + source->Occlusion.lHFLevel +
		(source->Obstruction.lHFLevel - (LONG)(source->Obstruction.lHFLevel * source->Obstruction.flLFRatio));
	{
		STREAM_SETTER(
			record->direct = direct;
			record->direct_hf = direct_hf;
			record->room = room;
			record->room_hf = room_hf;
			record->room_rolloff_factor = source->flRoomRolloffFactor)
	}
}

HRESULT WINAPI IDirectSoundStream_Pause(LPDIRECTSOUNDSTREAM stream, DWORD pause)
{
	DSLOG_STREAM("Z", "%lu", (unsigned long)pause);
	STREAM_SETTER(record->paused = pause == DSSTREAMPAUSE_PAUSE)
}

HRESULT WINAPI IDirectSoundStream_SetVelocity(LPDIRECTSOUNDSTREAM stream, FLOAT x, FLOAT y, FLOAT z, DWORD apply)
{
	(void)apply;
	DSLOG_STREAM("W", "%.4f %.4f %.4f", x, y, z);
	STREAM_SETTER(record->velocity[0] = x; record->velocity[1] = y; record->velocity[2] = z)
}

HRESULT WINAPI IDirectSoundStream_SetConeAngles(LPDIRECTSOUNDSTREAM stream, DWORD inside, DWORD outside, DWORD apply) { (void)stream; (void)inside; (void)outside; (void)apply; return DS_OK; }
HRESULT WINAPI IDirectSoundStream_SetConeOrientation(LPDIRECTSOUNDSTREAM stream, FLOAT x, FLOAT y, FLOAT z, DWORD apply) { (void)stream; (void)x; (void)y; (void)z; (void)apply; return DS_OK; }
HRESULT WINAPI IDirectSoundStream_SetConeOutsideVolume(LPDIRECTSOUNDSTREAM stream, LONG volume, DWORD apply) { (void)stream; (void)volume; (void)apply; return DS_OK; }

/* ---------- buffers (the game's side; the mixer's is mix_buffers) */

HRESULT WINAPI DirectSoundCreateBuffer(LPCDSBUFFERDESC description, LPDIRECTSOUNDBUFFER *result)
{
	struct sdl_buffer *buffer = calloc(1, sizeof(*buffer));

	if (!buffer)
		return E_OUTOFMEMORY;
	buffer->reference_count = 1;
	buffer->rate = 48000.0;
	buffer->gain = (float)config_real("audio.effects_volume");
	if (description && description->lpwfxFormat)
	{
		buffer->format = description->lpwfxFormat->wFormatTag;
		buffer->channels = description->lpwfxFormat->nChannels;
		if (description->lpwfxFormat->nSamplesPerSec)
			buffer->rate = (double)description->lpwfxFormat->nSamplesPerSec;
	}
	pthread_mutex_lock(&buffers_lock);
	buffer->link = buffers;
	buffers = buffer;
	pthread_mutex_unlock(&buffers_lock);
	*result = (LPDIRECTSOUNDBUFFER)buffer;
	return DS_OK;
}

HRESULT WINAPI IDirectSound_CreateSoundBuffer(LPDIRECTSOUND sound, LPCDSBUFFERDESC description,
	LPDIRECTSOUNDBUFFER *result, LPUNKNOWN outer)
{
	(void)sound;
	(void)outer;
	return DirectSoundCreateBuffer(description, result);
}

ULONG WINAPI IDirectSoundBuffer_Release(LPDIRECTSOUNDBUFFER buffer)
{
	struct sdl_buffer *record = (struct sdl_buffer *)buffer, **link;
	ULONG count = --record->reference_count;

	if (!count)
	{
		/* (out of the mixer's list before it is freed) */
		pthread_mutex_lock(&buffers_lock);
		for (link = &buffers; *link; link = &(*link)->link)
		{
			if (*link == record)
			{
				*link = record->link;
				break;
			}
		}
		pthread_mutex_unlock(&buffers_lock);
		free(record->samples);
		free(record);
	}
	return count;
}

HRESULT WINAPI IDirectSoundBuffer_SetBufferData(LPDIRECTSOUNDBUFFER buffer, LPVOID data, DWORD size)
{
	struct sdl_buffer *record = (struct sdl_buffer *)buffer;
	unsigned long channels = record->channels == 2 ? 2 : 1, frames = 0;
	short *samples = NULL, *old;

	if (data && size && record->format == WAVE_FORMAT_XBOX_ADPCM)
		samples = decode_adpcm(data, size, channels, &frames);
	else if (data && size && record->format == WAVE_FORMAT_PCM)
		samples = decode_pcm(data, size, channels, &frames);
	/* (a silent sound, the voice processor's keep-alive, is not mixed) */
	if (samples)
	{
		unsigned long index;

		for (index = 0; index < frames * channels && !samples[index]; index++)
			;
		if (index == frames * channels)
		{
			free(samples);
			samples = NULL;
		}
	}
	pthread_mutex_lock(&buffers_lock);
	old = record->samples;
	record->samples = samples;
	record->frames = samples ? frames : 0;
	record->channels = channels;
	record->position = 0.0;
	pthread_mutex_unlock(&buffers_lock);
	free(old);
	return DS_OK;
}

HRESULT WINAPI IDirectSoundBuffer_Play(LPDIRECTSOUNDBUFFER buffer, DWORD reserved1, DWORD reserved2, DWORD flags)
{
	struct sdl_buffer *record = (struct sdl_buffer *)buffer;

	(void)reserved1;
	(void)reserved2;
	pthread_mutex_lock(&buffers_lock);
	record->looping = (flags & DSBPLAY_LOOPING) != 0;
	/* (from silence, rising to its gain over a twentieth of a second; but a
	sound played from its start that begins in silence itself, at its gain:
	there is no click to soften, and a short one, the hit sound, keeps its
	attack) */
	if (!record->playing)
	{
		record->current = record->samples && record->position == 0.0 && !record->samples[0] &&
			(record->channels != 2 || !record->samples[1]) ? record->gain * master_volume : 0.0f;
	}
	record->playing = TRUE;
	record->stopping = FALSE;
	pthread_mutex_unlock(&buffers_lock);
	return DS_OK;
}

/* (it fades out over a twentieth of a second, then stops) */
HRESULT WINAPI IDirectSoundBuffer_Stop(LPDIRECTSOUNDBUFFER buffer)
{
	pthread_mutex_lock(&buffers_lock);
	((struct sdl_buffer *)buffer)->stopping = ((struct sdl_buffer *)buffer)->playing;
	pthread_mutex_unlock(&buffers_lock);
	return DS_OK;
}

/* ---------- the loading screen's chant

The Xbox's loading screen played a monk's chant under it
(progress_bar.c's compressed_monk_tone, a second and a half of Xbox ADPCM
at 22 kHz, looped): four voices of it at four pitches, each coming in as
the load reaches its share of it (from the start, 40, 50 and 55 per cent)
and swelling and fading over the rest, as the sine of how far through it
is, to the 0.3. progress_bar.c's own voices are not made in the port
(its draws are the presenter's, its frames do not keep time with them):
the loading screen's begin, progress and end play these. */

#define LOADING_CHANT_VOICES 4

/* (progress_bar.c) */
extern unsigned char compressed_monk_tone[18396];

static LPDIRECTSOUNDBUFFER loading_chant_voices[LOADING_CHANT_VOICES];

void platform_loading_chant(int playing, float progress)
{
	static const float ranges[LOADING_CHANT_VOICES][2] = { { 0.0f, 1.0f }, { 0.4f, 1.0f }, { 0.5f, 1.0f }, { 0.55f, 1.0f } };
	static const float volumes[LOADING_CHANT_VOICES] = { 3500.0f, 4500.0f, 3500.0f, 4500.0f };
	static const LONG pitches[LOADING_CHANT_VOICES] = { -4681, -6386, -3999, -8773 };
	static BOOL started;
	long voice;

	if (!playing)
	{
		if (started)
			for (voice = 0; voice < LOADING_CHANT_VOICES; voice++)
				if (loading_chant_voices[voice])
					IDirectSoundBuffer_Stop(loading_chant_voices[voice]);
		started = FALSE;
		return;
	}
	if (!started)
	{
		WAVEFORMATEX format;
		DSBUFFERDESC description;

		memset(&format, 0, sizeof(format));
		format.wFormatTag = WAVE_FORMAT_XBOX_ADPCM;
		format.nChannels = 1;
		format.nSamplesPerSec = 22050;
		format.wBitsPerSample = 4;
		format.nBlockAlign = 36;
		memset(&description, 0, sizeof(description));
		description.dwSize = sizeof(description);
		description.lpwfxFormat = &format;
		for (voice = 0; voice < LOADING_CHANT_VOICES; voice++)
		{
			if (!loading_chant_voices[voice])
			{
				if (DirectSoundCreateBuffer(&description, &loading_chant_voices[voice]) != DS_OK)
					return;
				IDirectSoundBuffer_SetBufferData(loading_chant_voices[voice], compressed_monk_tone,
					sizeof(compressed_monk_tone));
				IDirectSoundBuffer_SetPitch(loading_chant_voices[voice], pitches[voice]);
			}
			IDirectSoundBuffer_SetCurrentPosition(loading_chant_voices[voice], 0);
			IDirectSoundBuffer_SetVolume(loading_chant_voices[voice], -5000);
			IDirectSoundBuffer_Play(loading_chant_voices[voice], 0, 0, DSBPLAY_LOOPING);
		}
		started = TRUE;
	}
	if (!(progress == progress))
		progress = 0.0f;
	progress = progress < 0.0f ? 0.0f : progress > 1.0f ? 1.0f : progress;
	for (voice = 0; voice < LOADING_CHANT_VOICES; voice++)
	{
		float t = progress < ranges[voice][0] || progress > ranges[voice][1] ? 0.0f :
			(progress - ranges[voice][0]) / (ranges[voice][1] - ranges[voice][0]);
		float swell = sinf(t * 3.1415f);

		IDirectSoundBuffer_SetVolume(loading_chant_voices[voice],
			(LONG)((swell > 0.0f ? powf(swell, 0.3f) : 0.0f) * volumes[voice] - 5000.0f));
	}
}

HRESULT WINAPI IDirectSoundBuffer_SetCurrentPosition(LPDIRECTSOUNDBUFFER buffer, DWORD play_cursor)
{
	struct sdl_buffer *record = (struct sdl_buffer *)buffer;

	/* (bytes, of 16-bit PCM; an ADPCM buffer's only from its start) */
	pthread_mutex_lock(&buffers_lock);
	record->position = record->format == WAVE_FORMAT_PCM && record->frames ?
		(double)((play_cursor / (2u * record->channels)) % record->frames) : 0.0;
	pthread_mutex_unlock(&buffers_lock);
	return DS_OK;
}

/* (the whole buffer loops: the game's loops are its whole sound) */
HRESULT WINAPI IDirectSoundBuffer_SetLoopRegion(LPDIRECTSOUNDBUFFER buffer, DWORD loop_start, DWORD loop_length) { (void)buffer; (void)loop_start; (void)loop_length; return DS_OK; }

HRESULT WINAPI IDirectSoundBuffer_SetPitch(LPDIRECTSOUNDBUFFER buffer, LONG pitch)
{
	struct sdl_buffer *record = (struct sdl_buffer *)buffer;
	double rate = 48000.0 * pow(2.0, (double)pitch / 4096.0);

	pthread_mutex_lock(&buffers_lock);
	record->rate = rate;
	pthread_mutex_unlock(&buffers_lock);
	return DS_OK;
}

HRESULT WINAPI IDirectSoundBuffer_SetVolume(LPDIRECTSOUNDBUFFER buffer, LONG volume)
{
	struct sdl_buffer *record = (struct sdl_buffer *)buffer;
	/* (audio.effects_volume read here, on the game's thread) */
	float gain = gain_from_millibels(volume) * (float)config_real("audio.effects_volume");

	pthread_mutex_lock(&buffers_lock);
	record->gain = gain;
	pthread_mutex_unlock(&buffers_lock);
	return DS_OK;
}
