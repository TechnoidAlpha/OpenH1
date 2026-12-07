/*
SHADERS.C

display.hdr's draws as both backends' emitters write them
(tools/test_hdr_backends.py): one pixel program, its colour the diffuse
colour (v0) as the game's shaders hand it to the blend, tagged with each
blend the game's draws have and each tag (xgpu_hdr.h), a screen effect's
pass unclamped (XGPU_HDR_UNCLAMPED), a self-illuminated surface's pass
(XGPU_HDR_SELF_ILLUMINATION) and the same untagged and boosted, and an
emitter's colour boosted (XGPU_HDR_EMITTER, #1123), a lens flare over
the tone mapped view (XGPU_HDR_FLARE), written as the
Vulkan backend's SPIR-V (xgpu_spirv.c, reading the pixel drawn over as an
input attachment) and the Metal backend's MSL (xgpu_msl.c, reading it as
[[color(0)]]). The test makes the SPIR-V Metal's with SPIRV-Cross and runs
both on the Mac's GPU over the same pixels (harness.m): the two backends'
blends must agree. Each tagged draw is also written interlocked
(xgpu_spirv_options interlock: the target read and written as a storage
image in the triangles' order; <name>-interlock, and, with the colour mask
of red, green and blue alone, <name>-interlock-rgb for the alpha blend),
which the harness draws over each pixel twice in one draw.

  shaders <out dir>

writes <name>.spv and <name>.metal for each, and index.txt: a line of the
uniforms' blend colour's and combiner constants' offsets (the SPIR-V's
block, the MSL's), then a line for each draw: its name and its tag.

Built against a source tree's emitters with msl_corpus's stand-in platform
header (tools/msl_corpus/stub), as tools/spirv_corpus is.
*/

#include "xgpu.h"
#include "xgpu_backend.h"
#include "xgpu_hdr.h"
#include "xgpu_shader.h"
#include "xgpu_spirv.h"
#include "xgpu_msl.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/stat.h>

void platform_log(const char *format, ...) { (void)format; }

/* the game's blends that a tag blends in the shader (xgpu_hdr_classify's
overflowing and underflowing ones, and the others a glow may have) */
static const unsigned char blends[][3] =
{
	{ XGPU_BLEND_ONE, XGPU_BLEND_ONE, XGPU_BLEND_ADD },
	{ XGPU_BLEND_SOURCE_ALPHA, XGPU_BLEND_ONE, XGPU_BLEND_ADD },
	{ XGPU_BLEND_DESTINATION_COLOR, XGPU_BLEND_SOURCE_COLOR, XGPU_BLEND_ADD },
	{ XGPU_BLEND_SOURCE_ALPHA, XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA, XGPU_BLEND_ADD },
	{ XGPU_BLEND_ONE_MINUS_DESTINATION_COLOR, XGPU_BLEND_ONE, XGPU_BLEND_ADD },
	{ XGPU_BLEND_CONSTANT_COLOR, XGPU_BLEND_ONE_MINUS_CONSTANT_ALPHA, XGPU_BLEND_ADD },
	{ XGPU_BLEND_SOURCE_ALPHA_SATURATE, XGPU_BLEND_DESTINATION_ALPHA, XGPU_BLEND_ADD },
	{ XGPU_BLEND_ONE, XGPU_BLEND_ONE, XGPU_BLEND_REVERSE_SUBTRACT },
	{ XGPU_BLEND_ONE, XGPU_BLEND_ONE, XGPU_BLEND_SUBTRACT },
	{ XGPU_BLEND_ONE, XGPU_BLEND_ONE, XGPU_BLEND_MIN },
	{ XGPU_BLEND_ONE, XGPU_BLEND_ONE, XGPU_BLEND_MAX },
};

static const unsigned short tags[] =
{
	XGPU_HDR_CEILING(XGPU_HDR_CEILING_PAPER_WHITE),
	XGPU_HDR_CEILING(XGPU_HDR_CEILING_PAPER_WHITE) | XGPU_HDR_ALPHA_LIMIT,
	XGPU_HDR_ALPHA_LIMIT,
	XGPU_HDR_CEILING(XGPU_HDR_CEILING_WEAPON),
	XGPU_HDR_CEILING(XGPU_HDR_CEILING_HUD) | XGPU_HDR_ALPHA_LIMIT,
	XGPU_HDR_CEILING(XGPU_HDR_CEILING_LIGHT),
};

static int write_file(const char *dir, const char *name, const void *data, size_t size)
{
	char path[1024];
	FILE *file;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	if (!(file = fopen(path, "wb")))
	{
		perror(path);
		return 0;
	}
	fwrite(data, 1, size, file);
	fclose(file);
	return 1;
}

int main(int argc, char **argv)
{
	struct xgpu_pixel_program program;
	struct xgpu_spirv_options spirv;
	struct xgpu_msl_options msl;
	struct xgpu_spirv_module module;
	char name[64], file[80], path[1024];
	unsigned int blend, tag, mask;
	FILE *index;
	char *source;

	if (argc != 2)
	{
		fprintf(stderr, "usage: shaders <out dir>\n");
		return 2;
	}
	if (mkdir(argv[1], 0777) && errno != EEXIST)
	{
		perror(argv[1]);
		return 1;
	}
	snprintf(path, sizeof(path), "%s/index.txt", argv[1]);
	if (!(index = fopen(path, "w")))
	{
		perror(path);
		return 1;
	}
	fprintf(index, "blend_constant %u %u ps_c0 %u %u\n", (unsigned)offsetof(struct xgpu_spirv_uniforms, blend_constant),
		(unsigned)offsetof(struct xgpu_msl_uniforms, blend_constant), (unsigned)offsetof(struct xgpu_spirv_uniforms, ps_c0),
		(unsigned)offsetof(struct xgpu_msl_uniforms, ps_c0));
	memset(&spirv, 0, sizeof(spirv));
	spirv.input_samples = 1;
	memset(&msl, 0, sizeof(msl));
	for (blend = 0; blend < sizeof(blends) / sizeof(blends[0]); blend++)
	{
		for (tag = 0; tag < sizeof(tags) / sizeof(tags[0]); tag++)
		{
			/* (the final combiner's A B + (1 - A) C + D, with D the diffuse
			colour and the rest zero; its alpha the diffuse alpha) */
			memset(&program, 0, sizeof(program));
			program.final.present = 1;
			program.final.inputs[3].reg = XGPU_REGISTER_V0;
			program.final.inputs[6].reg = XGPU_REGISTER_V0;
			program.final.inputs[6].alpha = 1;
			program.hdr = (unsigned short)(tags[tag] | XGPU_HDR_BLEND(blends[blend][0], blends[blend][1],
				blends[blend][2]));
			snprintf(name, sizeof(name), "draw-blend%u-tag%u", blend, tag);
			if (!xgpu_spirv_pixel_shader(&program, &spirv, &module))
				return 1;
			snprintf(file, sizeof(file), "%s.spv", name);
			if (!write_file(argv[1], file, module.words, module.count * 4))
				return 1;
			free(module.words);
			source = xgpu_msl_pixel_shader(&program, &msl);
			if (!source)
				return 1;
			snprintf(file, sizeof(file), "%s.metal", name);
			if (!write_file(argv[1], file, source, strlen(source)))
				return 1;
			free(source);
			fprintf(index, "%s %u\n", name, (unsigned)program.hdr);
			/* (interlocked, and its colour mask too: the MSL's the same) */
			for (mask = 0; mask < (blend == 3 ? 2 : 1); mask++)
			{
				char interlocked[80];

				snprintf(interlocked, sizeof(interlocked), "%s-interlock%s", name, mask ? "-rgb" : "");
				spirv.interlock = XGPU_SPIRV_INTERLOCK_PIXEL;
				spirv.interlock_mask = mask ? 7 : 15;
				if (!xgpu_spirv_pixel_shader(&program, &spirv, &module))
					return 1;
				spirv.interlock = XGPU_SPIRV_INTERLOCK_NONE;
				snprintf(file, sizeof(file), "%s.spv", interlocked);
				if (!write_file(argv[1], file, module.words, module.count * 4))
					return 1;
				free(module.words);
				source = xgpu_msl_pixel_shader(&program, &msl);
				if (!source)
					return 1;
				snprintf(file, sizeof(file), "%s.metal", interlocked);
				if (!write_file(argv[1], file, source, strlen(source)))
					return 1;
				free(source);
				fprintf(index, "%s %u\n", interlocked, (unsigned)program.hdr);
			}
		}
	}
	/* a screen effect's pass (XGPU_HDR_UNCLAMPED): a combiner doubling the
	diffuse colour into r0 (A v0 times B one, shifted left), the final
	combiner's D r0, past 1 where the colour is past a half */
	memset(&program, 0, sizeof(program));
	program.combiner_count = 1;
	program.combiners[0].portions[0].inputs[0].reg = XGPU_REGISTER_V0;
	program.combiners[0].portions[0].inputs[1].mapping = XGPU_MAP_UNSIGNED_INVERT;
	program.combiners[0].portions[0].output_mapping = XGPU_OUTPUT_SHIFT_LEFT_1;
	program.combiners[0].portions[0].sum = XGPU_REGISTER_R0;
	program.final.present = 1;
	program.final.inputs[3].reg = XGPU_REGISTER_R0;
	program.final.inputs[6].reg = XGPU_REGISTER_V0;
	program.final.inputs[6].alpha = 1;
	program.hdr = XGPU_HDR_UNCLAMPED;
	snprintf(name, sizeof(name), "draw-unclamped");
	if (!xgpu_spirv_pixel_shader(&program, &spirv, &module))
		return 1;
	snprintf(file, sizeof(file), "%s.spv", name);
	if (!write_file(argv[1], file, module.words, module.count * 4))
		return 1;
	free(module.words);
	source = xgpu_msl_pixel_shader(&program, &msl);
	if (!source)
		return 1;
	snprintf(file, sizeof(file), "%s.metal", name);
	if (!write_file(argv[1], file, source, strlen(source)))
		return 1;
	free(source);
	fprintf(index, "%s %u\n", name, (unsigned)program.hdr);
	/* display.hdr_highlight_boost (#1123): an emitter's colour gained (the
	diffuse colour, the final combiner's D, by the lights' bound at the
	most level, by the weapon's at level 2), drawn as the fixed function
	would hand it to its blend */
	for (tag = 0; tag < 2; tag++)
	{
		memset(&program, 0, sizeof(program));
		program.final.present = 1;
		program.final.inputs[3].reg = XGPU_REGISTER_V0;
		program.final.inputs[6].reg = XGPU_REGISTER_V0;
		program.final.inputs[6].alpha = 1;
		program.hdr = tag ? XGPU_HDR_EMITTER(2, XGPU_HDR_CEILING_WEAPON) :
			XGPU_HDR_EMITTER(XGPU_HDR_BOOST_MOST, XGPU_HDR_CEILING_LIGHT);
		snprintf(name, sizeof(name), "draw-emitter%s", tag ? "-weapon" : "");
		if (!xgpu_spirv_pixel_shader(&program, &spirv, &module))
			return 1;
		snprintf(file, sizeof(file), "%s.spv", name);
		if (!write_file(argv[1], file, module.words, module.count * 4))
			return 1;
		free(module.words);
		source = xgpu_msl_pixel_shader(&program, &msl);
		if (!source)
			return 1;
		snprintf(file, sizeof(file), "%s.metal", name);
		if (!write_file(argv[1], file, source, strlen(source)))
			return 1;
		free(source);
		fprintf(index, "%s %u\n", name, (unsigned)program.hdr);
	}
	/* a lens flare over the tone mapped view on an HDR display
	(XGPU_HDR_FLARE): the diffuse colour times its alpha added, gained by no
	boost and by the most, each channel clipped at the lights' ceiling; and
	interlocked */
	for (tag = 0; tag < 4; tag++)
	{
		memset(&program, 0, sizeof(program));
		program.final.present = 1;
		program.final.inputs[3].reg = XGPU_REGISTER_V0;
		program.final.inputs[6].reg = XGPU_REGISTER_V0;
		program.final.inputs[6].alpha = 1;
		program.hdr = XGPU_HDR_FLARE(tag & 1 ? XGPU_HDR_BOOST_MOST : 0);
		snprintf(name, sizeof(name), "draw-flare%s%s", tag & 1 ? "-boost" : "", tag & 2 ? "-interlock" : "");
		spirv.interlock = tag & 2 ? XGPU_SPIRV_INTERLOCK_PIXEL : XGPU_SPIRV_INTERLOCK_NONE;
		spirv.interlock_mask = 15;
		if (!xgpu_spirv_pixel_shader(&program, &spirv, &module))
			return 1;
		spirv.interlock = XGPU_SPIRV_INTERLOCK_NONE;
		snprintf(file, sizeof(file), "%s.spv", name);
		if (!write_file(argv[1], file, module.words, module.count * 4))
			return 1;
		free(module.words);
		source = xgpu_msl_pixel_shader(&program, &msl);
		if (!source)
			return 1;
		snprintf(file, sizeof(file), "%s.metal", name);
		if (!write_file(argv[1], file, source, strlen(source)))
			return 1;
		free(source);
		fprintf(index, "%s %u\n", name, (unsigned)program.hdr);
	}
	/* a self-illuminated surface's pass, tagged and not: a combiner adding
	its self-illumination, stage 0's constant (the harness's colour) times
	the diffuse alpha (its mask), to the diffuse colour (its light) into r0,
	the final combiner's D r0 */
	for (tag = 0; tag < 3; tag++)
	{
		memset(&program, 0, sizeof(program));
		program.combiner_count = 1;
		program.combiners[0].portions[0].inputs[0].reg = XGPU_REGISTER_V0;
		program.combiners[0].portions[0].inputs[1].mapping = XGPU_MAP_UNSIGNED_INVERT;
		program.combiners[0].portions[0].inputs[2].reg = XGPU_REGISTER_C0;
		program.combiners[0].portions[0].inputs[3].reg = XGPU_REGISTER_V0;
		program.combiners[0].portions[0].inputs[3].alpha = 1;
		program.combiners[0].portions[0].sum = XGPU_REGISTER_R0;
		program.final.present = 1;
		program.final.inputs[3].reg = XGPU_REGISTER_R0;
		program.final.inputs[6].reg = XGPU_REGISTER_V0;
		program.final.inputs[6].alpha = 1;
		program.hdr = tag ? XGPU_HDR_SELF_ILLUMINATION(1) : 0;
		/* (and boosted at the most level: display.hdr_highlight_boost) */
		if (tag == 2)
			program.hdr |= XGPU_HDR_BOOST(XGPU_HDR_BOOST_MOST);
		snprintf(name, sizeof(name), "draw-self-illumination%s", tag == 2 ? "-boost" : tag ? "" : "-sdr");
		if (!xgpu_spirv_pixel_shader(&program, &spirv, &module))
			return 1;
		snprintf(file, sizeof(file), "%s.spv", name);
		if (!write_file(argv[1], file, module.words, module.count * 4))
			return 1;
		free(module.words);
		source = xgpu_msl_pixel_shader(&program, &msl);
		if (!source)
			return 1;
		snprintf(file, sizeof(file), "%s.metal", name);
		if (!write_file(argv[1], file, source, strlen(source)))
			return 1;
		free(source);
		fprintf(index, "%s %u\n", name, (unsigned)program.hdr);
	}
	fclose(index);
	return 0;
}
