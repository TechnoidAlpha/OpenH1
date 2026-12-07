/*
XGPU_VULKAN_LT2_REFLECT_SCALE.C

lt2, lane H: each material's reflection scale (lt/lt2_reflect_scale.glsl:
the rule and its source in classic's reflection pass), so that a traced
reflection is on average as bright on this level as classic's cube-map
reflection was. Made once the bake is whole and again at each bake
(xgpu_vulkan_lt2_bake_serial) and at each reload of the kernels
(xgpu_vulkan_lt_kernels_generation: a changed scales kernel seen without a
map's load), over a few frames, never per frame:

  measure  lt/lt2_reflect_measure.comp: fixed samples on the structure's
           reflecting triangles, each traced and lit as a reflection's hit;
  cubes    for each cube map the materials reflect (their records' slot 6,
           XGPU_WORLD_RT_EVAL_MAP_CUBE), its faces copied into 2D images
           (a level of at most LT2_SCALE_FACE_MOST texels a side) and
           lt/lt2_reflect_cube_records.comp (classic's term at the samples
           that reflect it) and lt/lt2_reflect_cube_mean.comp (its mean
           over the sphere, a model's), and lt/lt2_reflect_cube_atlas.comp
           (its octahedral tile of the cube atlas, which every pixel's
           reflection reads classic's cube term from: the anchor,
           lt/lt2_reflect_pixel.glsl), LT2_SCALE_CUBES_A_FRAME a frame;
  scales   lt/lt2_reflect_scales.comp: a scale a material, into the
           buffer the trace reads (one word a traced pixel), and a log
           image read back once to log the largest and smallest.

The scales stay as they were until the next are whole: a new bake changes
them at once, on one frame.
*/

#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt2.h"
#include "host.h"

#include <stdlib.h>
#include <string.h>

/* (lt/lt2_reflect_scale.glsl's) */
#define LT2_SCALE_MATERIALS 4096u
#define LT2_SCALE_RECORDS 8192u
#define LT2_SCALE_RECORD_WORDS 6u
#define LT2_SCALE_SAMPLES 262144u
#define LT2_SCALE_BUFFER (LT2_BUFFER_OWN_REFLECT + 1)
#define LT2_SCALE_FACES (LT2_IMAGE_OWN_REFLECT + 1)
#define LT2_SCALE_LOG (LT2_IMAGE_OWN_REFLECT + 7)
#define LT2_SCALE_CUBE_SLOTS 2048u
#define LT2_SCALE_CUBE_TILES (LT2_SCALE_RECORDS + LT2_SCALE_SAMPLES * LT2_SCALE_RECORD_WORDS)
#define LT2_SCALE_ATLAS LT2_IMAGE_OWN_REFLECT
#define LT2_SCALE_ATLAS_TILE 64u
#define LT2_SCALE_ATLAS_ACROSS 16u
#define LT2_SCALE_ATLAS_TILES 256u
#define LT2_SCALE_EVAL_CUBE 6u
#define LT2_SCALE_CLASS_ENVIRONMENT 1u
#define LT2_SCALE_CLASS_MODEL 2u
#define LT2_SCALE_REFLECTION (1u << 19)
/* the faces' copies' size (a mean and a sample's lookup need no more) */
#define LT2_SCALE_FACE_MOST 64u
/* the cubes done a frame (each two dispatches and six copies) */
#define LT2_SCALE_CUBES_A_FRAME 6

enum { SCALE_IDLE, SCALE_CUBES, SCALE_LOG };

static struct
{
	struct xgpu_vulkan_buffer *buffer;
	struct xgpu_vulkan_image *faces[6], *log, *atlas;
	int state, said;
	/* (the bake the cube atlas's tiles were named for: at another, their
	names cleared until the atlas is made again) */
	uint32_t tiles_serial;
	int tiles_known;
	uint32_t serial, done;
	/* (the kernels' generation the scales under way, and the last made, were made with) */
	unsigned kernels, kernels_done;
	/* (and its kernels' stamp: a live reload of one of them, which leaves the
	generation as it was: xgpu_vulkan_lt2_kernels_stamp) */
	unsigned stamp, stamp_done;
	/* the cube maps to measure: each one's image and a material that
	reflects it */
	struct xgpu_vulkan_image *cubes[LT2_SCALE_MATERIALS];
	uint32_t cube_material[LT2_SCALE_MATERIALS];
	uint32_t cube_count, cube_next, missing;
	/* lt2's whole frame the lane last ran in (xgpu_vulkan_lt2_drawn_frames;
	0 none) */
	uint64_t frame;
} scale;

/* the trace's (xgpu_vulkan_lt2_reflect.c): the buffer in its slot, the
scales' work this frame */
/* the scales' kernels' stamp (xgpu_vulkan_lt2_kernels_stamp) */
static unsigned scale_stamp(void)
{
	static const char *const kernels[] = { "lt2_reflect_measure.comp", "lt2_reflect_scales.comp",
		"lt2_reflect_cube_mean.comp", "lt2_reflect_cube_records.comp", "lt2_reflect_cube_atlas.comp" };

	return xgpu_vulkan_lt2_kernels_stamp(kernels, (int)(sizeof(kernels) / sizeof(kernels[0])));
}

void xgpu_vulkan_lt2_reflect_scale_frame(struct xgpu_vulkan_lt2_frame *frame);

static int scale_buffer(struct xgpu_vulkan_lt2_frame *frame)
{
	if (!scale.buffer)
	{
		scale.buffer = xgpu_vulkan_lt2_buffer((LT2_SCALE_CUBE_TILES + LT2_SCALE_CUBE_SLOTS) * 4u);
		if (!scale.buffer)
			return 0;
		xgpu_vulkan_lt2_set_buffer(frame, LT2_SCALE_BUFFER, scale.buffer);
		/* (every scale 1 until the first are made) */
		xgpu_vulkan_lt2_fill(frame, LT2_SCALE_BUFFER, 0, (LT2_SCALE_MATERIALS + 1u) * 4u, 0x3f800000u);
		scale.tiles_known = 0;
	}
	xgpu_vulkan_lt2_set_buffer(frame, LT2_SCALE_BUFFER, scale.buffer);
	/* (the cube atlas's tiles named for another bake, another map's: none
	until the atlas is made again, so that no pixel reads another map's
	cube) */
	if (!scale.tiles_known || scale.tiles_serial != xgpu_vulkan_lt2_bake_serial())
	{
		xgpu_vulkan_lt2_fill(frame, LT2_SCALE_BUFFER, LT2_SCALE_CUBE_TILES * 4u, LT2_SCALE_CUBE_SLOTS * 4u, 0);
		scale.tiles_serial = xgpu_vulkan_lt2_bake_serial();
		scale.tiles_known = 1;
	}
	if (!scale.atlas)
		scale.atlas = xgpu_vulkan_lt2_image(NULL, XGPU_VULKAN_FORMAT_RGBA16F, LT2_SCALE_ATLAS_ACROSS * LT2_SCALE_ATLAS_TILE,
			(LT2_SCALE_ATLAS_TILES / LT2_SCALE_ATLAS_ACROSS) * LT2_SCALE_ATLAS_TILE);
	xgpu_vulkan_lt2_set_image(frame, LT2_SCALE_ATLAS, scale.atlas);
	return 1;
}

/* the cube maps the materials reflect, each once */
static void scale_cubes_list(void)
{
	uint32_t material, k;

	scale.cube_count = scale.cube_next = scale.missing = 0;
	for (material = 0; material < LT2_SCALE_MATERIALS; material++)
	{
		uint32_t bits = xgpu_vulkan_rt_material_class(material), kind = bits & 15u;
		struct xgpu_vulkan_image *cube;

		if (!(kind == LT2_SCALE_CLASS_MODEL || (kind == LT2_SCALE_CLASS_ENVIRONMENT && (bits & LT2_SCALE_REFLECTION))))
			continue;
		cube = xgpu_vulkan_rt_material_map(material, LT2_SCALE_EVAL_CUBE);
		if (!cube || xgpu_vulkan_image_description(cube)->type != XGPU_VULKAN_IMAGE_CUBE)
		{
			/* (a reflecting environment material whose cube map is not there:
			its scale 1) */
			if (kind == LT2_SCALE_CLASS_ENVIRONMENT)
				scale.missing++;
			continue;
		}
		for (k = 0; k < scale.cube_count && scale.cubes[k] != cube; k++)
			;
		if (k < scale.cube_count)
			continue;
		scale.cubes[scale.cube_count] = cube;
		scale.cube_material[scale.cube_count] = material;
		scale.cube_count++;
	}
}

/* a cube map's faces into the faces' images, at its level of at most
LT2_SCALE_FACE_MOST texels a side */
static int scale_faces(struct xgpu_vulkan_image *cube)
{
	const struct xgpu_vulkan_image_description *had = xgpu_vulkan_image_description(cube);
	struct xgpu_vulkan_image_description description;
	uint32_t level = 0, side, face;

	while (level + 1 < had->levels && (had->width >> level) > LT2_SCALE_FACE_MOST)
		level++;
	side = had->width >> level;
	if (!side)
		side = 1;
	for (face = 0; face < 6; face++)
	{
		const struct xgpu_vulkan_image_description *now = scale.faces[face] ?
			xgpu_vulkan_image_description(scale.faces[face]) : NULL;

		if (!now || now->width != side || now->format != had->format)
		{
			if (scale.faces[face])
				xgpu_vulkan_image_destroy(scale.faces[face]);
			memset(&description, 0, sizeof(description));
			description.type = XGPU_VULKAN_IMAGE_2D;
			description.format = had->format;
			description.usage = XGPU_VULKAN_USAGE_SAMPLED;
			description.width = description.height = side;
			description.depth_or_layers = description.levels = 1;
			scale.faces[face] = xgpu_vulkan_image_create(&description);
			if (!scale.faces[face])
				return 0;
		}
		xgpu_vulkan_image_copy(cube, level, face, scale.faces[face], 0, 0);
	}
	return 1;
}

static float scale_half(uint16_t h)
{
	uint32_t sign = (uint32_t)(h >> 15) << 31, exponent = (h >> 10) & 31u, mantissa = h & 1023u, bits;
	float value;

	if (!exponent)
		bits = sign; /* (no subnormals: a log's) */
	else if (exponent == 31)
		bits = sign | 0x7f800000u | (mantissa << 13);
	else
		bits = sign | ((exponent + 112u) << 23) | (mantissa << 13);
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* the log: the scales of the materials that have one, largest first (every
structure material's; of the models', the largest and smallest ten) */
static void scale_log(void)
{
	uint16_t *halves = NULL;
	struct entry { uint32_t material; float scale, numerator, denominator, weight, terms[4]; } *entries;
	uint32_t count = 0, material, k;

	if (!scale.log || xgpu_vulkan_read_halves(scale.log, 0, &halves) != 1 || !halves)
		return;
	entries = malloc(sizeof(*entries) * LT2_SCALE_MATERIALS);
	if (!entries)
	{
		free(halves);
		return;
	}
	for (material = 0; material < LT2_SCALE_MATERIALS; material++)
	{
		float v[8];

		for (k = 0; k < 8; k++)
			v[k] = scale_half(halves[(k < 4 ? material : LT2_SCALE_MATERIALS + material) * 4u + (k & 3u)]);
		if (!(v[1] > 0.0f))
			continue;
		memcpy(entries[count].terms, &v[4], sizeof(entries[count].terms));
		entries[count].material = material;
		entries[count].scale = v[0];
		entries[count].numerator = v[1];
		entries[count].denominator = v[2];
		entries[count].weight = v[3];
		count++;
	}
	/* (by scale, largest first: a few hundred at most) */
	for (k = 1; k < count; k++)
	{
		struct entry e = entries[k];
		uint32_t j = k;

		while (j > 0 && entries[j - 1].scale < e.scale)
		{
			entries[j] = entries[j - 1];
			j--;
		}
		entries[j] = e;
	}
	host_logf(HOST_LOG_INFO, "vulkan: lt2: reflection scales made (bake %u): %u materials, %u cube maps, %u reflecting "
		"materials without their cube map (scale 1); the level's traced mean %.4f, geometric mean %.4f (the floor), "
		"classic mean %.4f", scale.serial, count, scale.cube_count, scale.missing,
		scale_half(halves[(2u * LT2_SCALE_MATERIALS - 1u) * 4u]), scale_half(halves[(2u * LT2_SCALE_MATERIALS - 1u) * 4u + 1u]),
		scale_half(halves[(2u * LT2_SCALE_MATERIALS - 1u) * 4u + 2u]));
	for (k = 0; k < count; k++)
	{
		const struct entry *e = &entries[k];
		uint32_t kind = xgpu_vulkan_rt_material_class(e->material) & 15u;

		if (kind != LT2_SCALE_CLASS_ENVIRONMENT && k >= 10 && k + 10 < count)
			continue;
		host_logf(HOST_LOG_INFO, "vulkan: lt2: reflection scale: material %u (class %u) %.3f = classic %.4f / traced "
			"%.4f (unfloored %.4f; cube's sphere mean %.4f, tint %.3f, tint^2.2 %.4f; samples' area %.1f)",
			e->material, kind, e->scale, e->numerator, e->denominator, e->terms[3], e->terms[0], e->terms[1],
			e->terms[2], e->weight);
	}
	free(entries);
	free(halves);
}

void xgpu_vulkan_lt2_reflect_scale_frame(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t groups[3];
	int written[2], k;

	scale.frame = xgpu_vulkan_lt2_drawn_frames();
	if (!scale_buffer(frame))
		return;
	written[0] = LT2_WRITES_BUFFER(LT2_SCALE_BUFFER);
	switch (scale.state)
	{
	case SCALE_IDLE:
		if (!xgpu_vulkan_lt2_bake_ready() || (xgpu_vulkan_lt2_bake_serial() == scale.done &&
			xgpu_vulkan_lt_kernels_generation() == scale.kernels_done && scale_stamp() == scale.stamp_done))
			return;
		scale.serial = xgpu_vulkan_lt2_bake_serial();
		scale.kernels = xgpu_vulkan_lt_kernels_generation();
		scale.stamp = scale_stamp();
		groups[0] = LT2_SCALE_SAMPLES / 64u;
		groups[1] = groups[2] = 1;
		if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_reflect_measure.comp", groups, NULL, 0, written, 1))
			return;
		scale_cubes_list();
		scale.state = SCALE_CUBES;
		return;
	case SCALE_CUBES:
		for (k = 0; k < LT2_SCALE_CUBES_A_FRAME && scale.cube_next < scale.cube_count; k++, scale.cube_next++)
		{
			uint32_t own[4], face;

			if (!scale_faces(scale.cubes[scale.cube_next]))
				continue;
			for (face = 0; face < 6; face++)
				xgpu_vulkan_lt2_set_image(frame, LT2_SCALE_FACES + (int)face, scale.faces[face]);
			own[0] = scale.cube_material[scale.cube_next];
			own[1] = own[2] = own[3] = 0;
			groups[0] = LT2_SCALE_SAMPLES / 64u;
			groups[1] = groups[2] = 1;
			(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_reflect_cube_records.comp", groups, own, sizeof(own), written, 1);
			groups[0] = 1;
			(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_reflect_cube_mean.comp", groups, own, sizeof(own), written, 1);
			/* (its tile of the atlas, the cubes' order's: the first
			LT2_SCALE_ATLAS_TILES; past them, the materials' scales alone) */
			if (scale.atlas && scale.cube_next < LT2_SCALE_ATLAS_TILES)
			{
				int atlas_written[2] = { LT2_SCALE_ATLAS, LT2_WRITES_BUFFER(LT2_SCALE_BUFFER) };

				own[1] = scale.cube_next;
				groups[0] = groups[1] = LT2_SCALE_ATLAS_TILE / 8u;
				(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_reflect_cube_atlas.comp", groups, own, sizeof(own),
					atlas_written, 2);
				groups[1] = 1;
			}
			for (face = 0; face < 6; face++)
				xgpu_vulkan_lt2_set_image(frame, LT2_SCALE_FACES + (int)face, NULL);
		}
		if (scale.cube_next < scale.cube_count)
			return;
		scale.log = xgpu_vulkan_lt2_image(scale.log, XGPU_VULKAN_FORMAT_RGBA16F, 64, 2u * LT2_SCALE_MATERIALS / 64u);
		if (!scale.log)
			return;
		xgpu_vulkan_lt2_set_image(frame, LT2_SCALE_LOG, scale.log);
		written[1] = LT2_SCALE_LOG;
		groups[0] = LT2_SCALE_MATERIALS;
		groups[1] = groups[2] = 1;
		if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_reflect_scales.comp", groups, NULL, 0, written, 2))
			return;
		xgpu_vulkan_lt2_set_image(frame, LT2_SCALE_LOG, NULL);
		scale.state = SCALE_LOG;
		return;
	case SCALE_LOG:
		/* (a frame later: the scales' work submitted with the frame before) */
		scale_log();
		scale.done = scale.serial;
		scale.kernels_done = scale.kernels;
		scale.stamp_done = scale.stamp;
		scale.state = SCALE_IDLE;
		return;
	}
}

/* (the bake's hold lets go once they are made, xgpu_vulkan_lt2_bake.c's
lt2_bake_hold_light: the level comes up with its reflections' scales, not
1 and then theirs a few frames in) */
int xgpu_vulkan_lt2_reflect_scale_pending(void)
{
	if (!scale.frame || scale.frame != xgpu_vulkan_lt2_drawn_frames() || !xgpu_vulkan_lt2_bake_ready())
		return 0;
	return scale.state != SCALE_IDLE || xgpu_vulkan_lt2_bake_serial() != scale.done ||
		xgpu_vulkan_lt_kernels_generation() != scale.kernels_done || scale_stamp() != scale.stamp_done;
}

void xgpu_vulkan_lt2_reflect_scale_prepare(void);

void xgpu_vulkan_lt2_reflect_scale_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_measure.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_cube_records.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_cube_mean.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_cube_atlas.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_reflect_scales.comp");
}
