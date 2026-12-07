"""display.hdr's glows (docs/hdr.md, "Expansion"; port/linux/src/xgpu_hdr.h's xgpu_hdr_expand, xgpu_hdr.c's
xgpu_hdr_classify).

A glow (the light of the world: a transparent shader the map gives radiosity power, a50's lobby floor discs; the
first-person weapon's displays; the HUD's) is brightened past paper white toward its ceiling on an HDR display. Two
rules keep the picture the Xbox's 8-bit frame drew:

- the expansion starts from the 8-bit frame's sum, clipped at white (or at what the pixel had past it), so that what
  was darker there stays darker: a light card over a lit floor, whose bright parts summed past white, keeps its
  pattern, not all of it pushed to the ceiling;
- on an SDR display nothing is expanded (it could show nothing past white, and the tone map would draw it all
  white): a glow is a ceiling at paper white, and a self-illuminated pass is drawn as the SDR frame has it.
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

static unsigned short tag(int kind, int sdr_output, int category, int interface)
{
	struct xgpu_hdr_draw draw = { 0 };

	draw.blend = 1;
	draw.blend_source = XGPU_BLEND_ONE;
	draw.blend_destination = XGPU_BLEND_ONE;
	draw.blend_operation = XGPU_BLEND_ADD;
	draw.color_mask = XGPU_WRITE_RED | XGPU_WRITE_GREEN | XGPU_WRITE_BLUE;
	draw.category = category;
	draw.interface = interface;
	draw.kind = kind;
	draw.sdr_output = sdr_output;
	return xgpu_hdr_classify(&draw);
}

static float light(float v)
{
	return xgpu_hdr_linear(v);
}

int main(void)
{
	static const int kinds[] = { HALO_HDR_KIND_LIGHT, HALO_HDR_KIND_FIRST_PERSON | HALO_HDR_KIND_NUMERIC,
		HALO_HDR_KIND_FIRST_PERSON | HALO_HDR_KIND_METER, HALO_HDR_KIND_HUD_GLOW };
	unsigned short t;
	int k;

	/* the classification: a glow on an HDR display, paper white's ceiling
	on an SDR one; a self-illuminated pass only on an HDR one */
	for (k = 0; k < 4; k++)
	{
		int interface = kinds[k] == HALO_HDR_KIND_HUD_GLOW;

		t = tag(kinds[k], 0, 22, interface);
		if (!XGPU_HDR_GLOW(t))
			FAIL("kind %x on an HDR display: tag %04x, not a glow", kinds[k], t);
		t = tag(kinds[k], 1, 22, interface);
		if (XGPU_HDR_GLOW(t) || XGPU_HDR_CEILING_OF(t) != XGPU_HDR_CEILING_PAPER_WHITE || !XGPU_HDR_SHADER_BLENDS(t))
			FAIL("kind %x on an SDR display: tag %04x, not paper white's ceiling", kinds[k], t);
	}
	t = tag(HALO_HDR_KIND_SELF_ILLUMINATION | HALO_HDR_KIND_SELF_ILLUMINATION_STAGES(2), 0, 2, 0);
	if (!XGPU_HDR_IS_SELF_ILLUMINATED(t))
		FAIL("self-illumination on an HDR display: tag %04x", t);
	{
		struct xgpu_hdr_draw draw = { 0 };

		draw.color_mask = XGPU_WRITE_RED | XGPU_WRITE_GREEN | XGPU_WRITE_BLUE;
		draw.category = 2;
		draw.kind = HALO_HDR_KIND_SELF_ILLUMINATION | HALO_HDR_KIND_SELF_ILLUMINATION_STAGES(2);
		draw.sdr_output = 1;
		t = xgpu_hdr_classify(&draw);
		if (t)
			FAIL("self-illumination on an SDR display: tag %04x, not the SDR frame's", t);
	}

	/* the expansion keeps the 8-bit frame's order: a50's disc, a light
	card (its field 0.95, its pattern's lines 0.6 and dots 0.45, in each
	channel) added over its floor (0.15): the field's sum, past white, is
	the 8-bit frame's white */
	{
		static const float card[3] = { 0.95f, 0.6f, 0.45f };
		float out[3][3], sdr[3], had[3] = { 0.15f, 0.15f, 0.15f };
		int part, channel;

		for (part = 0; part < 3; part++)
		{
			for (channel = 0; channel < 3; channel++)
				out[part][channel] = had[channel] + card[part];
			xgpu_hdr_expand(out[part], had, XGPU_HDR_CEILING_LIGHT);
			sdr[part] = fminf(had[0] + card[part], 1.0f);
		}
		printf("disc: field %.3f, lines %.3f, dots %.3f (the 8-bit frame's %.3f, %.3f, %.3f)\n", (double)out[0][0],
			(double)out[1][0], (double)out[2][0], (double)sdr[0], (double)sdr[1], (double)sdr[2]);
		if (!(out[0][0] > out[1][0] && out[1][0] > out[2][0]))
			FAIL("the pattern's order lost");
		if (!(out[0][0] > 1.0f))
			FAIL("the field not past paper white: %.3f", (double)out[0][0]);
		if (out[0][0] > XGPU_HDR_CEILING_LIGHT_VALUE + 1.0e-4f)
			FAIL("the field past its ceiling");
		/* (the lines at least as far under the field, in light, as the
		8-bit frame has them: the pattern not flattened) */
		if (!(light(out[1][0]) / light(out[0][0]) <= light(sdr[1]) / light(sdr[0]) + 1.0e-3f))
			FAIL("the lines flattened toward the field: %.3f of it, the 8-bit frame's %.3f",
				(double)(light(out[1][0]) / light(out[0][0])), (double)(light(sdr[1]) / light(sdr[0])));
		/* (a sum past white expands no further than the 8-bit frame's
		white does: the clip first) */
		{
			float past[3] = { 1.4f, 1.4f, 1.4f }, white[3] = { 1.0f, 1.0f, 1.0f };

			xgpu_hdr_expand(past, had, XGPU_HDR_CEILING_LIGHT);
			xgpu_hdr_expand(white, had, XGPU_HDR_CEILING_LIGHT);
			if (fabsf(past[0] - white[0]) > 1.0e-6f)
				FAIL("a sum past white expanded from itself: %.4f, white's %.4f", (double)past[0], (double)white[0]);
		}
		/* (a pixel past white before the draw keeps its light) */
		{
			float over[3] = { 1.3f, 1.3f, 1.3f }, was[3] = { 1.2f, 1.2f, 1.2f };

			xgpu_hdr_expand(over, was, XGPU_HDR_CEILING_LIGHT);
			if (over[0] < 1.2f)
				FAIL("a pixel past white dimmed: %.4f", (double)over[0]);
		}
	}
	return failures ? 1 : 0;
}
"""


@pytest.mark.skipif(not CC, reason="needs a C compiler")
def test_glows_keep_the_8bit_order(tmp_path):
    # (the emitters' sources beside msl_corpus's stand-in platform header, as tools/test_hdr_backends.py builds them)
    (tmp_path / "src").mkdir()
    for name in ("xgpu.h", "xgpu_backend.h", "xgpu_hdr.h", "xgpu_hdr.c"):
        shutil.copy(ROOT / "port/linux/src" / name, tmp_path / "src" / name)
    xdk = (ROOT / "port/include/xdk/xdk_pdb.h").read_text(encoding="latin-1")
    enums = xdk[xdk.index("/* ---------- enumerations"):xdk.index("/* ---------- structures and unions")]
    (tmp_path / "xdk_enums.h").write_text(enums, encoding="latin-1")
    source = tmp_path / "glows.c"
    source.write_text(CHECK)
    binary = tmp_path / "glows"
    subprocess.run([CC, "-std=gnu99", "-O1", "-Wall", f"-I{tmp_path}", f"-I{ROOT / 'tools/msl_corpus/stub'}",
                    f"-I{tmp_path / 'src'}", "-o", str(binary), str(source), str(tmp_path / "src/xgpu_hdr.c"), "-lm"],
                   check=True)
    result = subprocess.run([str(binary)], capture_output=True, text=True)
    print(result.stdout)
    assert result.returncode == 0, result.stdout + result.stderr
    assert "disc:" in result.stdout
