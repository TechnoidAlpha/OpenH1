"""display.hdr's lens flares over the tone mapped view (docs/hdr.md, "The tone map and the encoding";
port/linux/src/xgpu_hdr.h's XGPU_HDR_FLARE, xgpu_hdr_flare; xgpu_hdr.c's xgpu_hdr_classify).

The Xbox added a lens flare to its 8-bit frame, where the sum clipped at white in each channel: a flare over a bright
surface has a white core. The port adds the flares over the tone mapped view with the same rule, against the
display's white:

- an SDR display: a ceiling at paper white with the flare's own blend, the 8-bit frame's clip exactly;
- an HDR display: the flare's colour gained by display.hdr_highlight_boost's level as an emitter's is, added, each
  channel clipped at the lights' ceiling (3 times paper white): past paper white, and where the sum passes the
  ceiling its channels meet there, white;
- every other draw over the tone mapped view (the HUD) keeps its ceiling at paper white, and the lens flares' draws
  in the view (the sun's glow) are classified as before.

The backends' shaders are held to the same reference by tools/test_hdr_backends.py.
"""
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
CC = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")

CHECK = r"""
#define XGPU_HDR_REFERENCE
#include "xgpu_backend.h"
#include "xgpu_hdr.h"
#include <math.h>
#include <stdio.h>

void platform_log(const char *format, ...) { (void)format; }

static int failures;
#define FAIL(...) (printf(__VA_ARGS__), printf("\n"), failures++)

static unsigned short flare_tag(int sdr_output, int boost, int interface)
{
	struct xgpu_hdr_draw draw = { 0 };

	draw.blend = 1;
	draw.blend_source = XGPU_BLEND_SOURCE_ALPHA;
	draw.blend_destination = XGPU_BLEND_ONE;
	draw.blend_operation = XGPU_BLEND_ADD;
	draw.color_mask = XGPU_WRITE_RED | XGPU_WRITE_GREEN | XGPU_WRITE_BLUE;
	draw.category = 25; /* _rasterizer_profile_lens_flares */
	draw.interface = interface;
	draw.kind = HALO_HDR_KIND_EMITTER;
	draw.boost = boost;
	draw.sdr_output = sdr_output;
	return xgpu_hdr_classify(&draw);
}

/* the 8-bit frame's add: each channel's sum clipped at white (its rounding
to 1/255 aside) */
static float byte_sum(float had, float colour, float alpha)
{
	float v = had + colour * alpha;

	return v > 1.0f ? 1.0f : v;
}

int main(void)
{
	unsigned short tag;
	int level, i, past = 0, white = 0;

	/* the classification */
	tag = flare_tag(1, 3, 1);
	if (tag != (unsigned short)(XGPU_HDR_CEILING(XGPU_HDR_CEILING_PAPER_WHITE) |
		XGPU_HDR_BLEND(XGPU_BLEND_SOURCE_ALPHA, XGPU_BLEND_ONE, XGPU_BLEND_ADD)))
		FAIL("SDR display: tag %04x, not paper white's ceiling with the flare's blend", tag);
	if (!XGPU_HDR_SHADER_BLENDS(tag) || XGPU_HDR_IS_FLARE(tag) || XGPU_HDR_GLOW(tag))
		FAIL("SDR display: tag %04x not a plain ceiling the shader blends", tag);
	for (level = 0; level <= XGPU_HDR_BOOST_MOST + 1; level++)
	{
		int want = level < XGPU_HDR_BOOST_MOST ? level : XGPU_HDR_BOOST_MOST;

		tag = flare_tag(0, level, 1);
		if (tag != XGPU_HDR_FLARE(want) || !XGPU_HDR_IS_FLARE(tag) || XGPU_HDR_FLARE_BOOST(tag) != want ||
			!XGPU_HDR_SHADER_BLENDS(tag) || XGPU_HDR_GLOW(tag) || XGPU_HDR_IS_EMITTER(tag) || XGPU_HDR_BOOST_OF(tag) ||
			XGPU_HDR_IS_SELF_ILLUMINATED(tag) || XGPU_HDR_IS_UNCLAMPED(tag) ||
			XGPU_HDR_CEILING_OF(tag) != XGPU_HDR_CEILING_LIGHT)
			FAIL("HDR display, boost %d: tag %04x, not XGPU_HDR_FLARE(%d)", level, tag, want);
	}
	/* (in the view: the sun's glow's draws, as before, an emitter the fixed
	function adds) */
	tag = flare_tag(0, 2, 0);
	if (tag != XGPU_HDR_EMITTER(2, XGPU_HDR_CEILING_LIGHT))
		FAIL("in the view: tag %04x, not the emitter's", tag);
	/* (the HUD over the view: paper white, whatever the display) */
	{
		struct xgpu_hdr_draw hud = { 0 };

		hud.blend = 1;
		hud.blend_source = XGPU_BLEND_SOURCE_ALPHA;
		hud.blend_destination = XGPU_BLEND_ONE;
		hud.blend_operation = XGPU_BLEND_ADD;
		hud.color_mask = XGPU_WRITE_RED | XGPU_WRITE_GREEN | XGPU_WRITE_BLUE;
		hud.category = 27;
		hud.interface = 1;
		hud.boost = 3;
		tag = xgpu_hdr_classify(&hud);
		if (XGPU_HDR_IS_FLARE(tag) || XGPU_HDR_CEILING_OF(tag) != XGPU_HDR_CEILING_PAPER_WHITE)
			FAIL("the HUD: tag %04x, not paper white's ceiling", tag);
	}

	/* the rule, over a grid of what the pixel had (under white: the tone
	mapped view of an SDR display; past it: an HDR display's highlights)
	and the flare's colour and alpha */
	for (i = 0; i < 6 * 6 * 6 * 4; i++)
	{
		float had[3], source[4], sdr[3], hdr[3], boosted[3];
		int channel, all_white = 1;

		for (channel = 0; channel < 3; channel++)
			had[channel] = (float)((i >> (channel == 0 ? 0 : channel == 1 ? 3 : 6)) % 6) * 0.3f;
		source[0] = 0.4f;
		source[1] = 0.85f;
		source[2] = 1.0f;
		source[3] = (float)(i % 4 + 1) * 0.25f;
		/* SDR: the 8-bit frame's sum, where the pixel was under white */
		xgpu_hdr_flare(sdr, had, source, 0, XGPU_HDR_CEILING_PAPER_WHITE_VALUE, 0.0f);
		for (channel = 0; channel < 3; channel++)
		{
			if (had[channel] <= 1.0f && fabsf(sdr[channel] - byte_sum(had[channel], source[channel], source[3])) >
				1.0e-6f)
				FAIL("SDR: %.3f + %.3f * %.2f gave %.4f, not the 8-bit frame's %.4f", (double)had[channel],
					(double)source[channel], (double)source[3], (double)sdr[channel],
					(double)byte_sum(had[channel], source[channel], source[3]));
			if (sdr[channel] > fmaxf(had[channel], 1.0f) + 1.0e-6f)
				FAIL("SDR: past white: %.4f over %.4f", (double)sdr[channel], (double)had[channel]);
		}
		/* HDR: never under what it had, never past max(had, the ceiling);
		past paper white where the sum is; the sum itself where no channel
		passes the ceiling (no spill); white (every channel at the ceiling)
		where every channel's sum passes it */
		xgpu_hdr_flare(hdr, had, source, 0, XGPU_HDR_CEILING_LIGHT_VALUE, XGPU_HDR_FLARE_SPILL);
		{
			int under = 1;

			for (channel = 0; channel < 3; channel++)
				under &= had[channel] + source[channel] * source[3] <= fmaxf(had[channel], XGPU_HDR_CEILING_LIGHT_VALUE);
			for (channel = 0; channel < 3; channel++)
				if (under && fabsf(hdr[channel] - (had[channel] + source[channel] * source[3])) > 1.0e-6f)
					FAIL("HDR: %.4f, not the sum under the ceiling", (double)hdr[channel]);
		}
		for (channel = 0; channel < 3; channel++)
		{
			float sum = had[channel] + source[channel] * source[3];

			if (hdr[channel] < had[channel] - 1.0e-6f)
				FAIL("HDR: a channel dimmed: %.4f under %.4f", (double)hdr[channel], (double)had[channel]);
			if (hdr[channel] > fmaxf(had[channel], XGPU_HDR_CEILING_LIGHT_VALUE) + 1.0e-6f)
				FAIL("HDR: past the ceiling: %.4f over %.4f", (double)hdr[channel], (double)had[channel]);
			if (sum > 1.0f && had[channel] < 1.0f && !(hdr[channel] > 1.0f))
				FAIL("HDR: a sum of %.4f held at paper white: %.4f", (double)sum, (double)hdr[channel]);
			past += sum > 1.0f && hdr[channel] > 1.0f;
			all_white &= sum >= XGPU_HDR_CEILING_LIGHT_VALUE && had[channel] <= XGPU_HDR_CEILING_LIGHT_VALUE;
		}
		if (all_white)
		{
			white++;
			if (hdr[0] != hdr[1] || hdr[1] != hdr[2] || hdr[0] != XGPU_HDR_CEILING_LIGHT_VALUE)
				FAIL("HDR: a core past the ceiling not white: %.4f %.4f %.4f", (double)hdr[0], (double)hdr[1],
					(double)hdr[2]);
		}
		/* the boost: brighter, never past the ceiling, its level 0 the same */
		xgpu_hdr_flare(boosted, had, source, XGPU_HDR_BOOST_MOST, XGPU_HDR_CEILING_LIGHT_VALUE, XGPU_HDR_FLARE_SPILL);
		for (channel = 0; channel < 3; channel++)
			if (boosted[channel] < hdr[channel] - 1.0e-6f ||
				boosted[channel] > fmaxf(had[channel], XGPU_HDR_CEILING_LIGHT_VALUE) + 1.0e-6f)
				FAIL("HDR boosted: %.4f against %.4f unboosted", (double)boosted[channel], (double)hdr[channel]);
	}
	/* the spill: b40's floor spotlight, a cyan flare (0.4, 0.85, 1) over its
	lit floor (0.6, 0.9, 0.95), at the player's boost (3): clipped alone, its
	red stays short of the ceiling, a bright cyan core; spilled, white at the
	ceiling, as the 8-bit frame's core is white at paper white */
	{
		static const float floor_rgb[3] = { 0.6f, 0.9f, 0.95f }, flare[4] = { 0.4f, 0.85f, 1.0f, 1.0f };
		float alone[3], spilled[3], sdr[3];

		xgpu_hdr_flare(alone, floor_rgb, flare, 3, XGPU_HDR_CEILING_LIGHT_VALUE, 0.0f);
		xgpu_hdr_flare(spilled, floor_rgb, flare, 3, XGPU_HDR_CEILING_LIGHT_VALUE, XGPU_HDR_FLARE_SPILL);
		xgpu_hdr_flare(sdr, floor_rgb, flare, 0, XGPU_HDR_CEILING_PAPER_WHITE_VALUE, 0.0f);
		printf("b40's core: SDR %.3f %.3f %.3f; HDR clipped alone %.3f %.3f %.3f, spilled %.3f %.3f %.3f\n",
			(double)sdr[0], (double)sdr[1], (double)sdr[2], (double)alone[0], (double)alone[1], (double)alone[2],
			(double)spilled[0], (double)spilled[1], (double)spilled[2]);
		if (sdr[0] != 1.0f || sdr[1] != 1.0f || sdr[2] != 1.0f)
			FAIL("b40's core in SDR not white");
		if (!(alone[0] < XGPU_HDR_CEILING_LIGHT_VALUE - 0.1f))
			FAIL("b40's core clipped alone already white: the spill's case is not tested");
		if (spilled[0] != XGPU_HDR_CEILING_LIGHT_VALUE || spilled[1] != XGPU_HDR_CEILING_LIGHT_VALUE ||
			spilled[2] != XGPU_HDR_CEILING_LIGHT_VALUE)
			FAIL("b40's core in HDR not white at the ceiling");
	}
	if (past < 100 || white < 10)
		FAIL("the grid: %d channels past paper white, %d white cores", past, white);
	printf("flares: %d channels past paper white, %d white cores\n", past, white);
	return failures ? 1 : 0;
}
"""


@pytest.mark.skipif(not CC, reason="needs a C compiler")
def test_flares_clip_at_the_display_white(tmp_path):
    # (the emitters' sources beside msl_corpus's stand-in platform header, as tools/test_hdr_backends.py builds them)
    (tmp_path / "src").mkdir()
    for name in ("xgpu.h", "xgpu_backend.h", "xgpu_hdr.h", "xgpu_hdr.c"):
        shutil.copy(ROOT / "port/linux/src" / name, tmp_path / "src" / name)
    xdk = (ROOT / "port/include/xdk/xdk_pdb.h").read_text(encoding="latin-1")
    enums = xdk[xdk.index("/* ---------- enumerations"):xdk.index("/* ---------- structures and unions")]
    (tmp_path / "xdk_enums.h").write_text(enums, encoding="latin-1")
    source = tmp_path / "flares.c"
    source.write_text(CHECK)
    binary = tmp_path / "flares"
    subprocess.run([CC, "-std=gnu99", "-O1", "-Wall", f"-I{tmp_path}", f"-I{ROOT / 'tools/msl_corpus/stub'}",
                    f"-I{tmp_path / 'src'}", "-o", str(binary), str(source), str(tmp_path / "src/xgpu_hdr.c"), "-lm"],
                   check=True)
    result = subprocess.run([str(binary)], capture_output=True, text=True)
    print(result.stdout)
    assert result.returncode == 0, result.stdout + result.stderr
    assert "white cores" in result.stdout
