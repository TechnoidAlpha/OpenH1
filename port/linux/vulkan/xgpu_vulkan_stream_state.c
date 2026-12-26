/*
XGPU_VULKAN_STREAM_STATE.C

Vulkan stream pipeline state, SPIR-V shader emission, draw uniforms/constants,
vertex streams & attributes, core draw_pipeline(), and background world
pipeline preparation.
*/

#include "xgpu_vulkan_stream_internal.h"


static double preparation_start(void)
{
	return vkstream_s->trace_preparing ? host_load_trace_clock(CLOCK_MONOTONIC) : -1.0;
}

static void preparation_end(int stage, double started)
{
	double finished;

	if (started < 0.0)
		return;
	finished = host_load_trace_clock(CLOCK_MONOTONIC);
	if (finished >= started)
	{
		vkstream_s->trace_seconds[stage] += finished - started;
		vkstream_s->trace_counts[stage]++;
	}
}

/* ---------- vertex programs and lightings, by their hash */

static struct program_entry *program_find(struct program_entry **buckets, uint64_t hash)
{
	struct program_entry *entry;

	for (entry = buckets[hash % PROGRAM_BUCKETS]; entry; entry = entry->next)
	{
		if (entry->hash == hash)
			return entry;
	}
	return NULL;
}

static void program_keep(struct program_entry **buckets, uint64_t hash, const void *record, size_t size)
{
	struct program_entry *entry = program_find(buckets, hash);
	void *copy = malloc(size);

	if (!copy)
		return;
	memcpy(copy, record, size);
	if (!entry)
	{
		entry = calloc(1, sizeof(*entry));
		if (!entry)
		{
			free(copy);
			return;
		}
		entry->hash = hash;
		entry->next = buckets[hash % PROGRAM_BUCKETS];
		buckets[hash % PROGRAM_BUCKETS] = entry;
	}
	free(entry->record);
	entry->record = copy;
}


/* ---------- pipelines */

/* the per-pixel lighting's lights' registers (xgpu_backend.h's
XGPU_MODEL_LIGHT_REGISTER: c[-82], c[-79] to c[-69], c[-57]) */
#define MODEL_LIGHT_FIRST (96 - 82)
#define MODEL_LIGHT_LAST (96 - 69)
#define MODEL_LIGHT_OWN_LIGHTS (96 - 57)
/* the screen conversion's registers (c[-38], c[-37]) */

/* bits first to end - 1 of a mask of the 192 registers */
static void registers_mask(uint32_t first, uint32_t end, uint64_t mask[3])
{
	int word;

	for (word = 0; word < 3; word++)
	{
		uint32_t low = first > (uint32_t)word * 64 ? first - (uint32_t)word * 64 : 0;
		uint32_t high = end < (uint32_t)word * 64 + 64 ? (end > (uint32_t)word * 64 ? end - (uint32_t)word * 64 : 0) : 64;

		mask[word] = low >= high ? 0 : (high - low == 64 ? ~(uint64_t)0 : (((uint64_t)1 << (high - low)) - 1) << low);
	}
}

/* (count registers from first about to be written with values: mark the
corresponding bits in constants_both_changed where any differs; returns 1 if
any bytes changed, 0 if already identical) */
static int constants_both_changed(uint32_t first, const void *values, uint32_t count)
{
	uint32_t local = first >= XGPU_STREAM_PREVIOUS_CONSTANTS ? first - XGPU_STREAM_PREVIOUS_CONSTANTS : first;
	uint64_t changed[3];

	if (!memcmp(vkstream_s->constants[first], values, (size_t)count * sizeof(vkstream_s->constants[0])))
		return 0;
	registers_mask(local, local + count, changed);
	vkstream_s->constants_both_changed[0] |= changed[0];
	vkstream_s->constants_both_changed[1] |= changed[1];
	vkstream_s->constants_both_changed[2] |= changed[2];
	return 1;
}

void vkstream_set_constants(void *context, const struct xgpu_stream_constants *record)
{
	uint32_t count = record->count;
	uint64_t changed[3];

	(void)context;
	/* (display.temporal_aa: the previous frame's alone) */
	if (record->first >= XGPU_STREAM_PREVIOUS_CONSTANTS)
	{
		if (record->first < 2 * XGPU_STREAM_PREVIOUS_CONSTANTS)
		{
			if (count > 2 * XGPU_STREAM_PREVIOUS_CONSTANTS - record->first)
				count = 2 * XGPU_STREAM_PREVIOUS_CONSTANTS - record->first;
			if (constants_both_changed(record->first, record->values, count))
				memcpy(vkstream_s->constants[record->first], record->values, (size_t)count * sizeof(vkstream_s->constants[0]));
		}
		return;
	}
	if (count > 192 - record->first)
		count = 192 - record->first;
	/* (and the previous frame's the same, until a record sets them apart) */
	if (vkstream_motion.on && constants_both_changed(XGPU_STREAM_PREVIOUS_CONSTANTS + record->first, record->values, count))
		memcpy(vkstream_s->constants[XGPU_STREAM_PREVIOUS_CONSTANTS + record->first], record->values,
			(size_t)count * sizeof(vkstream_s->constants[0]));
	if (!memcmp(vkstream_s->constants[record->first], record->values, (size_t)count * sizeof(vkstream_s->constants[0])))
		return;
	memcpy(vkstream_s->constants[record->first], record->values, (size_t)count * sizeof(vkstream_s->constants[0]));
	/* (uploaded again for the draws that read them) */
	registers_mask(record->first, record->first + count, changed);
	vkstream_s->constants_changed[0] |= changed[0];
	vkstream_s->constants_changed[1] |= changed[1];
	vkstream_s->constants_changed[2] |= changed[2];
	vkstream_s->constants_both_changed[0] |= changed[0];
	vkstream_s->constants_both_changed[1] |= changed[1];
	vkstream_s->constants_both_changed[2] |= changed[2];
	/* (the world's projection or the screen conversion: the effects' views) */
	if (record->first < 4 || (record->first <= SCREEN_CONVERSION + 1 && record->first + count > SCREEN_CONVERSION))
		vkstream_s->uniforms_effect = vkstream_s->effect_valid = 0;
	if ((record->first <= MODEL_LIGHT_LAST && record->first + count > MODEL_LIGHT_FIRST) ||
		(record->first <= MODEL_LIGHT_OWN_LIGHTS && record->first + count > MODEL_LIGHT_OWN_LIGHTS))
	{
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_LIGHTS;
		vkstream_s->uniforms_dirty = 1;
	}
}

void vkstream_vertex_program(void *context, const struct xgpu_stream_vertex_program *record)
{
	uint64_t hash = record->hash[0] | ((uint64_t)record->hash[1] << 32);

	(void)context;
	program_keep(vkstream_s->programs, hash, record, XGPU_STREAM_HEADER_SIZE(record->header));
}

void vkstream_vertex_lighting(void *context, const struct xgpu_stream_vertex_lighting *record)
{
	uint64_t hash = record->hash[0] | ((uint64_t)record->hash[1] << 32);

	(void)context;
	program_keep(vkstream_s->lightings, hash, record, sizeof(*record));
}

void vkstream_pipeline_define(void *context, const struct xgpu_stream_pipeline_define *record)
{
	(void)context;
	vkstream_glass_batch_flush();
	/* (a number defined again is another pipeline) */
	if (record->id && record->id < XGPU_STREAM_PIPELINES)
	{
		vkstream_s->pipelines[record->id].state = XGPU_STREAM_PIPELINE_UNKNOWN;
		vkstream_s->stand_ins[record->id] = 0;
		vkstream_s->pipeline_gen[record->id]++;
		if (!vkstream_s->pipeline_gen[record->id])
			vkstream_s->pipeline_gen[record->id] = 1;
		if (vkstream_sky.planet_entries)
			vkstream_sky.planet_entries[record->id].state = XGPU_STREAM_PIPELINE_UNKNOWN;
	}
	if (record->id == vkstream_s->pipeline_id)
		vkstream_s->pipeline_id = 0;
}

/* ---------- the shaders (SPIR-V, xgpu_spirv.c)

The stream sends the vertex programs and pixel programs as the guest's
structures' bytes (xgpu_stream.h): they become the host's structures
(xgpu_shader.h, whose unsigned longs are 8 bytes here) field by field. */

static void vertex_program_convert(const struct xgpu_stream_vertex_program *record, struct xgpu_vertex_program *program)
{
	uint32_t count = record->instruction_count;

	memset(program, 0, sizeof(*program));
	if (count > XGPU_VERTEX_PROGRAM_MAXIMUM)
		count = XGPU_VERTEX_PROGRAM_MAXIMUM;
	program->instruction_count = count;
	memcpy(program->instructions, record->instructions, (size_t)count * sizeof(program->instructions[0]));
	program->hash = record->hash[0] | ((unsigned long long)record->hash[1] << 32);
	program->projects = (unsigned char)(record->projects != 0);
}

static void vertex_lighting_convert(const struct xgpu_stream_vertex_lighting *record,
	struct nv2a_vertex_lighting *lighting)
{
	memset(lighting, 0, sizeof(*lighting));
	if (!record)
		return;
	lighting->lights = record->lights;
	lighting->normal_instruction = record->normal_instruction;
	lighting->normal_register = record->normal_register;
	lighting->position_instruction = record->position_instruction;
	lighting->position_register = record->position_register;
	lighting->world_found = record->world_found != 0;
	lighting->world_instruction = record->world_instruction;
	lighting->world_register = record->world_register;
}

void vkstream_pixel_program_convert(const struct xgpu_stream_pixel_program *wire, struct xgpu_pixel_program *program)
{
	memset(program, 0, sizeof(*program));
	memcpy(program->stages, wire->stages, sizeof(program->stages));
	program->combiner_count = wire->combiner_count <= 8 ? wire->combiner_count : 8;
	memcpy(program->combiners, wire->combiners, sizeof(program->combiners));
	program->mux_msb = wire->mux_msb;
	memcpy(&program->final, wire->final, sizeof(program->final));
	program->fog = wire->fog;
	program->fog_mode = wire->fog_mode;
	program->alpha_test = wire->alpha_test;
	program->alpha_test_samples = wire->alpha_test_samples;
	program->count_samples = wire->count_samples;
	program->coverage_alpha = wire->coverage_alpha;
	program->point_threshold = wire->point_threshold;
	program->per_pixel_lighting = wire->per_pixel_lighting;
	program->dynamic_lights = wire->dynamic_lights;
	program->multiview = wire->multiview;
	program->source_blend = wire->source_blend;
	program->ambient_occlusion = wire->ambient_occlusion;
	program->lightmap_filter = wire->lightmap_filter;
	program->hdr = wire->hdr;
}

/* debug.gpu_dump_shaders (HALO_VULKAN_SHADERS) writes each module into its
folder as it is made */
void vkstream_shader_dump(const char *name, const struct xgpu_spirv_module *module)
{
	char path[1024];
	FILE *file;

	if (!vkstream_s->shader_folder)
		return;
	snprintf(path, sizeof(path), "%s/%s.spv", vkstream_s->shader_folder, name);
	if ((file = fopen(path, "wb")) != NULL)
	{
		fwrite(module->words, 4, module->count, file);
		fclose(file);
	}
}

static uint32_t bytes_hash(const void *data, size_t size)
{
	const unsigned char *bytes = data;
	uint32_t hash = 2166136261u;
	size_t index;

	for (index = 0; index < size; index++)
		hash = (hash ^ bytes[index]) * 16777619u;
	return hash;
}

/* how a VR effect fades under its pipeline's blend (XGPU_SPIRV_FADE_*): to
its blend's nothing, which leaves the target as it is. The effects' blends
(rasterizer_xbox.c's framebuffer blend functions): alpha blend, multiply,
double multiply, add, subtract, min, max, alpha-multiply add. */
static int effect_fade(const struct xgpu_stream_pipeline_key *key)
{
	if (!key->blend)
		return XGPU_SPIRV_FADE_NONE;
	switch (key->blend_operation)
	{
	case XGPU_BLEND_MIN:
		return XGPU_SPIRV_FADE_TO_WHITE;
	case XGPU_BLEND_MAX:
	case XGPU_BLEND_REVERSE_SUBTRACT:
		return XGPU_SPIRV_FADE_COLOR;
	case XGPU_BLEND_ADD:
		break;
	default:
		return XGPU_SPIRV_FADE_NONE;
	}
	if (key->blend_source == XGPU_BLEND_SOURCE_ALPHA &&
		(key->blend_destination == XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA || key->blend_destination == XGPU_BLEND_ONE))
		return XGPU_SPIRV_FADE_ALPHA;
	if (key->blend_source == XGPU_BLEND_ONE && key->blend_destination == XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA)
		return XGPU_SPIRV_FADE_COLOR_ALPHA;
	if (key->blend_destination == XGPU_BLEND_ONE)
		return XGPU_SPIRV_FADE_COLOR;
	if ((key->blend_source == XGPU_BLEND_DESTINATION_COLOR && key->blend_destination == XGPU_BLEND_ZERO) ||
		(key->blend_source == XGPU_BLEND_ZERO && key->blend_destination == XGPU_BLEND_SOURCE_COLOR))
		return XGPU_SPIRV_FADE_TO_WHITE;
	if (key->blend_source == XGPU_BLEND_DESTINATION_COLOR && key->blend_destination == XGPU_BLEND_SOURCE_COLOR)
		return XGPU_SPIRV_FADE_TO_GREY;
	return XGPU_SPIRV_FADE_NONE;
}

/* the shaders' debugging switches (HALO_GPU_DEBUG_T0, _FLAT), each read once
(the render thread's; Windows's getenv locks and scans the environment);
-1 until read */
static int debug_texture0 = -1, debug_flat = -1, debug_grid_log = -1, debug_log_pipeline_miss = -1;

/* xgpu_vulkan_pipeline.c: VK_EXT_graphics_pipeline_library runtime telemetry */
int xgpu_vulkan_gpl_active(void);
void xgpu_vulkan_gpl_stats(uint64_t *fast_links, uint64_t *parts_built, double *fast_link_ms);
int xgpu_vulkan_gpl_last_fast_linked(double *elapsed_ms);

int vkstream_debug_switch(const char *variable, int *cached)
{
	if (*cached < 0)
		*cached = getenv(variable) != NULL;
	return *cached;
}

/* the vertex constants a pipeline's vertex shader reads, and their run */
static void constants_read_set(struct stream_pipeline *entry, const unsigned long long read[3])
{
	int number;

	entry->constants_first = entry->constants_end = 0;
	for (number = 0; number < 3; number++)
		entry->constants_read[number] = (uint64_t)read[number];
	for (number = 0; number < 192; number++)
	{
		if (!(read[number >> 6] & (1ull << (number & 63))))
			continue;
		if (entry->constants_first == entry->constants_end)
			entry->constants_first = (uint8_t)number;
		entry->constants_end = (uint8_t)(number + 1);
	}
	registers_mask(entry->constants_first, entry->constants_end, entry->constants_run);
}


/* display.hdr: a pipeline whose draws blend in the shader orders its own
triangles over the same pixel by the device's fragment shader interlock,
reading and writing its target as a storage image (xgpu_spirv_options
interlock), where the device's reads are not in rasterization order and
the draw can take its depth and stencil tests before its shader: it writes
neither, nor replaces its depth. Not a VR effect's nor a view of several
eyes' (the VR mode draws SDR); a flat screen's soft effect's
(display.soft_particles) can be, its fade before the blend. Else its
triangles over the same pixel are unordered (docs/hdr.md, "ceiling"). */
static int interlocked(const struct xgpu_stream_pipeline_define *definition)
{
	const struct xgpu_stream_pipeline_key *key = &definition->key;
	struct xgpu_pixel_program pixel;

	if (key->color_format != XGPU_FORMAT_RGBA16F || !vkstream_s->capabilities.color_read ||
		!XGPU_HDR_SHADER_BLENDS(key->pixel.hdr) || vkstream_s->capabilities.raster_order ||
		!vkstream_s->capabilities.pixel_interlock || key->views > 1 ||
		(key->pixel.vr_effect && key->views != XGPU_MULTIVIEW_NONE))
		return 0;
	if (key->depth_test && key->depth_write)
		return 0;
	if (key->stencil_test && (key->stencil_write_mask & 0xff) &&
		(key->stencil_fail != XGPU_STENCIL_KEEP || key->stencil_depth_fail != XGPU_STENCIL_KEEP ||
		key->stencil_pass != XGPU_STENCIL_KEEP))
		return 0;
	vkstream_pixel_program_convert(&definition->pixel_program, &pixel);
	pixel.material_maps = xgpu_pixel_program_material_maps(&pixel, definition->key.pixel.texture_modes);
	return !xgpu_pixel_program_depth_stage(&pixel);
}

/* display.rt_reflections (docs/rt-plan/2-reflections.md, xgpu.h's
XGPU_TEXTURE_MODES_RT_REFLECTION): the class a pipeline's pixel shader
traces its reflection's texel as, where the device has ray queries, its
texture 3 is the game's reflection lookup (CUBEMAP, DOT_REFLECT_SPECULAR or
its constant's), one view, and its vertex shader can hand the pixel its
world position: its lighting's, or (the level's surfaces, their vertices in
the world) its position as it is (world_position_input); else 0, the cube
map */
static uint8_t rt_reflection_of(const struct xgpu_stream_pipeline_key *key,
	const struct nv2a_vertex_lighting *lighting, BOOL *world_position_input, BOOL *world_position_projected)
{
	unsigned long reflection = XGPU_RT_REFLECTION_OF(key->pixel.texture_modes);
	unsigned long stage3 = (key->pixel.texture_modes >> 15) & 0x1f;

	*world_position_input = *world_position_projected = FALSE;
	if (!reflection || !vkstream_s->capabilities.ray_queries || key->immediate || key->views != XGPU_MULTIVIEW_NONE ||
		(stage3 != 0x03 && stage3 != 0x0c && stage3 != 0x12))
		return 0;
	if (xgpu_spirv_vertex_world_position(lighting))
		return (uint8_t)reflection;
	if (XGPU_RT_REFLECTION_WORLD_VERTICES(reflection))
	{
		*world_position_input = TRUE;
		return (uint8_t)reflection;
	}
	/* (glass, the level's or an object's: the point its program projects,
	the world's) */
	if (reflection == XGPU_RT_REFLECTION_GLASS)
	{
		*world_position_projected = TRUE;
		return (uint8_t)reflection;
	}
	return 0;
}

/* M6: a pipeline lit by the light grid in its light input's place said
where its program is not affine in that light (xgpu_spirv_pixel_light:
drawn with the grid's light substituted for it), and, checking
(HALO_LT_GRID_LOG=1), every one; with its combiners' words: each stage's
rgb (c) and alpha (a) inputs as register.mapping (a: its alpha), > the
registers written (AB, CD, sum), then the final combiner's A to G */
static void lt_light_report(const struct xgpu_pixel_program *pixel, uint64_t hash)
{
	char words[640] = { 0 };
	const char *why = NULL;
	int stage_light, affine = xgpu_spirv_pixel_light(pixel, &stage_light, &why), length = 0;
	unsigned long stage;
	int portion, input;

	/* A GRID_LIT effect that never reads v0 gets the grid multiplied
	into the final colour. Only a negative result signals a failed
	affinity check and supplies a reason. */
	if (affine >= 0 && !getenv("HALO_LT_GRID_LOG"))
		return;
	for (stage = 0; stage < pixel->combiner_count && stage < 8 && length < (int)sizeof(words) - 64; stage++)
	{
		for (portion = 0; portion < 2; portion++)
		{
			const struct xgpu_combiner_portion *part = &pixel->combiners[stage].portions[portion];

			length += snprintf(words + length, sizeof(words) - (size_t)length, "%s%lu%c[", stage || portion ? " " : "",
				stage, portion ? 'a' : 'c');
			for (input = 0; input < 4; input++)
				length += snprintf(words + length, sizeof(words) - (size_t)length, "%s%u.%u%s", input ? "," : "",
					(unsigned)part->inputs[input].reg, (unsigned)part->inputs[input].mapping,
					part->inputs[input].alpha ? "a" : "");
			length += snprintf(words + length, sizeof(words) - (size_t)length, "%s%s%s>%u,%u,%u]",
				part->ab_dot ? " ab.dot" : "", part->cd_dot ? " cd.dot" : "", part->mux ? " mux" : "",
				(unsigned)part->ab, (unsigned)part->cd, (unsigned)part->sum);
		}
	}
	for (input = 0; pixel->final.present && input < 7 && length < (int)sizeof(words) - 16; input++)
		length += snprintf(words + length, sizeof(words) - (size_t)length, "%s%u.%u%s", input ? "," : " final[",
			(unsigned)pixel->final.inputs[input].reg, (unsigned)pixel->final.inputs[input].mapping,
			pixel->final.inputs[input].alpha ? "a" : "");
	if (pixel->final.present && length < (int)sizeof(words) - 2)
		snprintf(words + length, sizeof(words) - (size_t)length, "]");
	host_logf(HOST_LOG_WARN, "vulkan: light grid: vertex program %08x%08x's light input %s%s (lightmap stage %d, "
		"hdr %x): %s", (unsigned)(hash >> 32), (unsigned)hash, affine > 0 ? "lit, affine" :
		affine == 0 ? "unused, grid applied to output" : "NOT AFFINE, drawn with the grid's light substituted: ",
		why ? why : "", stage_light,
		(unsigned)pixel->hdr, words);
}

/* a pipeline's shaders for a variant: made if the pipeline has none for it;
0 if they cannot be */
int vkstream_pipeline_shaders(struct stream_pipeline *entry, const struct xgpu_stream_pipeline_define *definition,
	const struct variant *variant)
{
	static const struct nv2a_vertex_lighting environment = { .lights = XGPU_ENVIRONMENT_LIGHTING };
	const struct xgpu_stream_pipeline_key *key = &definition->key;
	uint64_t hash = key->vertex_program[0] | ((uint64_t)key->vertex_program[1] << 32);
	struct program_entry *program_record, *lighting_record;
	struct xgpu_vertex_program *program;
	struct xgpu_pixel_program pixel;
	struct nv2a_vertex_lighting model, light_normal;
	const struct nv2a_vertex_lighting *lighting;
	const char *light_why;
	int light_stage;
	struct xgpu_spirv_options options;
	struct xgpu_spirv_module module;
	unsigned long packed = key->immediate ? 0 : key->packed_attributes;
	unsigned long integers = key->immediate ? 0 : variant->integer_attributes;
	char name[96];

	/* (made in this variant: the draw's usual answer, a compare; the
	programs looked for only where its shaders are made) */
	if (entry->state == XGPU_STREAM_PIPELINE_MADE && !memcmp(&entry->variant, variant, sizeof(*variant)))
		return 1;
	program_record = program_find(vkstream_s->programs, hash);
	lighting_record = program_find(vkstream_s->lightings, hash);
	if (entry->state == XGPU_STREAM_PIPELINE_FAILED || !program_record)
	{
		entry->state = XGPU_STREAM_PIPELINE_FAILED;
		return 0;
	}
	entry->variant = *variant;
	entry->vertex_shader = entry->pixel_shader = VK_NULL_HANDLE;
	/* (a model lighting program's normal and position, or a structure's
	lightmap pass's own) */
	vertex_lighting_convert(lighting_record ? lighting_record->record : NULL, &model);
	/* (display.ambient_occlusion "world": lit for each vertex, the ambient
	light handed on apart) */
	model.split = key->lighting == _lighting_model_split;
	lighting = key->lighting == _lighting_none ? NULL : key->lighting == _lighting_environment ? &environment : &model;
	memset(&options, 0, sizeof(options));
	memcpy(options.border, variant->border, sizeof(options.border));
	options.multiview = key->views;
	options.foveated = variant->foveated;
	options.count_samples = key->pixel.count_samples != 0;
	/* (display.hdr: a draw blending in its shader reads its target's
	pixel, each sample's own) */
	options.input_samples = key->samples > 1 ? key->samples : 1;
	/* (and, where the device's reads are not in rasterization order, its
	own triangles over the same pixel ordered by the interlock: interlocked) */
	entry->interlocked = 0;
	if (interlocked(definition) && !vkstream_glass.making && !vkstream_decal->making)
	{
		options.interlock = options.input_samples > 1 && vkstream_s->capabilities.sample_interlock ?
			XGPU_SPIRV_INTERLOCK_SAMPLE : XGPU_SPIRV_INTERLOCK_PIXEL;
		options.interlock_mask = key->color_mask & 15;
		entry->interlocked = 1;
	}
	options.debug_texture0 = vkstream_debug_switch("HALO_GPU_DEBUG_T0", &debug_texture0);
	options.debug_flat = vkstream_debug_switch("HALO_GPU_DEBUG_FLAT", &debug_flat);
	options.reversed_depth = XGPU_VULKAN_REVERSED_DEPTH;
	options.subgroups = vkstream_s->capabilities.subgroups;
	/* (display.temporal_aa: a window's objects' variant, its motion too) */
	options.motion = (vkstream_motion.making != 0 || vkstream_prepass.motion_making || vkstream_material->making) && !vkstream_decal->making;
	/* (the light-transport pass: its surfaces and twins, its light model) */
	options.light_transport = variant->light_transport;
	options.linear_target = variant->linear_target;
	/* (display.rt_reflections: rt_reflection_of) */
	entry->rt_reflection = rt_reflection_of(key, lighting, &options.world_position_input,
		&options.world_position_projected);
	/* (forward glass's layer's variant: glass_trace) */
	options.glass_layer = vkstream_glass.making != 0;
	/* (a deferred decal's variant: its colour into the material pass's
	targets, unlit (the compose lights it), decal_draw) */
	options.decal_gbuffer = vkstream_decal->making;
	if (vkstream_decal->making)
		entry->rt_reflection = 0;
	program = malloc(sizeof(*program));
	if (!program)
		return 0;
	vertex_program_convert(program_record->record, program);
	/* (M6, the light-transport pass on: a draw whose vertex program lights
	its diffuse colour by the game's model lighting, with no lighting of
	its own (a transparent: generic lit, glass's diffuse pass), whose pixel
	program's colour that light reaches: lit by the light grid in its light
	input's place, by the normal that lighting lit by, handed on; whatever
	the game's grid choice (xgpu_draw_lt_grid leaves glass out, its group
	being a specular kind, and the blends other than alpha), as the light
	input is light whatever the draw's blend) */
	entry->lt_light = 0;
	vkstream_pixel_program_convert(&definition->pixel_program, &pixel);
	/* (the light-transport pass on: a draw that fogs reads the volumetric
	fog in its fog register's place, lt/fog.glsl) */
	entry->lt_fog = variant->light_transport && pixel.fog && !vkstream_decal->making;
	options.lt_fog = entry->lt_fog;
	if (variant->light_transport && !vkstream_decal->making && !lighting && (!pixel.dynamic_lights ||
		pixel.dynamic_lights == XGPU_DYNAMIC_LIGHTS_GRID) && xgpu_spirv_vertex_light(program, &light_normal) &&
		xgpu_spirv_pixel_light(&pixel, &light_stage, &light_why) != 0)
	{
		entry->lt_light = 1;
		options.lt_vertex_light = TRUE;
		if (light_normal.lights)
		{
			lighting = &light_normal;
			options.lt_vertex_normal = TRUE;
		}
	}
	/* (... and a draw the game left unlit for the grid, HALO_HDR_KIND_LIT:
	a particle (shader_effect, tinted in v1), a detail object (tinted in v0);
	the grid's light multiplies its colour linearly) */
	else if (variant->light_transport && !lighting && pixel.dynamic_lights == XGPU_DYNAMIC_LIGHTS_GRID_LIT)
	{
		entry->lt_light = 1;
		options.lt_lit_colour = TRUE;
	}
	/* (checking, HALO_LT_GRID_LOG=1: a draw with the pass on whose program
	adds a lightmap to its vertex light, as glass's diffuse pass does, left
	to read that lightmap: none should be) */
	else if (variant->light_transport && getenv("HALO_LT_GRID_LOG") &&
		xgpu_spirv_pixel_light(&pixel, &light_stage, &light_why) != 0 && light_stage >= 0)
		host_logf(HOST_LOG_WARN, "vulkan: light grid: pipeline %08x%08x reads its lightmap (stage %d) with the pass "
			"on (blend %u, lights %u)", (unsigned)(hash >> 32), (unsigned)hash, light_stage,
			(unsigned)definition->key.blend, (unsigned)pixel.dynamic_lights);
	entry->inputs = (uint16_t)xgpu_spirv_vertex_inputs(program, lighting);
	if (xgpu_spirv_vertex_shader(program, packed, integers, lighting, &options, &module))
	{
		snprintf(name, sizeof(name), "vs%08x%08x_%lx_%lx_%u_view%u_fovea%u%s", (unsigned)(hash >> 32), (unsigned)hash,
			packed, integers, key->lighting, key->views, variant->foveated, options.motion ? "_motion" : "");
		vkstream_shader_dump(name, &module);
		entry->vertex_shader = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
		constants_read_set(entry, module.constants_read);
	}
	free(program);
	vkstream_pixel_program_convert(&definition->pixel_program, &pixel);
	pixel.material_maps = xgpu_pixel_program_material_maps(&pixel, definition->key.pixel.texture_modes);
	pixel.rt_reflection = entry->rt_reflection;
	/* (a deferred decal's colour as Halo's: no light of the grid's, no
	display.hdr shaping, the compose's light and the tone map after) */
	if (vkstream_decal->making)
	{
		pixel.dynamic_lights = 0;
		pixel.hdr = 0;
	}
	if (entry->lt_light)
	{
		if (!options.lt_lit_colour)
			pixel.dynamic_lights = XGPU_DYNAMIC_LIGHTS_GRID;
		lt_light_report(&pixel, hash);
	}
	/* (a VR effect's, where its program leaves the effects' textures free) */
	entry->effect = entry->effect_tests_depth = 0;
	if (key->pixel.vr_effect && key->pixel.vr_effect <= XGPU_SPIRV_EFFECT_THICK && xgpu_spirv_effect_possible(&pixel))
	{
		entry->effect = key->pixel.vr_effect;
		entry->effect_tests_depth = xgpu_pixel_program_depth_stage(&pixel) != 0;
		options.effect = key->pixel.vr_effect;
		options.effect_fade = effect_fade(key);
	}

	if (xgpu_spirv_pixel_shader(&pixel, &options, &module))
	{
		snprintf(name, sizeof(name), "ps_%08x_%02x%02x%02x%02x_fovea%u_effect%u%u%s", bytes_hash(&definition->pixel_program,
			sizeof(definition->pixel_program)), options.border[0], options.border[1], options.border[2], options.border[3],
			variant->foveated, (unsigned)options.effect, (unsigned)options.effect_fade, options.motion ? "_motion" :
			options.glass_layer ? "_glass" : options.decal_gbuffer ? "_decal" : "");
		vkstream_shader_dump(name, &module);
		entry->pixel_shader = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
	}
	if (entry->vertex_shader && entry->pixel_shader)
	{
		entry->state = XGPU_STREAM_PIPELINE_MADE;
		return 1;
	}
	/* (one that fails is not tried again for every draw) */
	entry->state = XGPU_STREAM_PIPELINE_FAILED;
	host_logf(HOST_LOG_WARN, "vulkan: the shaders of a pipeline (vertex program %08x%08x) cannot be made",
		(unsigned)(hash >> 32), (unsigned)hash);
	return 0;
}

/* a definition whose pixel shader has display.ambient_occlusion "world"'s
light */
int vkstream_world_definition(const struct xgpu_stream_pipeline_define *definition)
{
	return (definition->pixel_program.ambient_occlusion & XGPU_AMBIENT_OCCLUSION_WORLD) != 0;
}

/* the variant the draws have now */
void vkstream_variant_current(const struct xgpu_stream_pipeline_key *key, struct variant *variant)
{
	memset(variant, 0, sizeof(*variant));
#ifdef HALO_VR
	variant->foveated = host_vulkan_vr_foveated() != 0;
#endif
	variant->integer_attributes = key->immediate ? 0 : vkstream_s->integer_attributes;
	variant->light_transport = xgpu_vulkan_lt_mode() != 0;
	memcpy(variant->border, vkstream_s->border, sizeof(variant->border));
}

int vkstream_cmd_pipeline(void *context, uint32_t id, const struct xgpu_stream_pipeline_define *definition)
{
	struct stream_pipeline *entry;
	const struct xgpu_stream_pipeline_key *key = &definition->key;
	struct xgpu_vulkan_pipeline_description *pipeline = &vkstream_s->pipeline;

	(void)context;
	vkstream_s->pipeline_id = 0;
	if (!id || id >= XGPU_STREAM_PIPELINES)
		return 0;
	entry = &vkstream_s->pipelines[id];
	vkstream_s->definitions[id] = definition;
	/* (made at first in the variant the draws have now, to tell the guest
	whether it can be; display.ambient_occlusion "world"'s not: made at
	their first draw, or after the load where they have a stand-in) */
	if (entry->state == XGPU_STREAM_PIPELINE_UNKNOWN && !vkstream_world_definition(definition))
	{
		struct variant variant;

		vkstream_variant_current(key, &variant);
		vkstream_pipeline_shaders(entry, definition, &variant);
	}
	if (entry->state != XGPU_STREAM_PIPELINE_MADE &&
		!(entry->state == XGPU_STREAM_PIPELINE_UNKNOWN && vkstream_world_definition(definition)))
	{
		return 0;
	}
	vkstream_s->pipeline_id = id;
	vkstream_s->definition = definition;
	memset(pipeline, 0, sizeof(*pipeline));
	pipeline->blend = key->blend;
	pipeline->blend_source = key->blend_source;
	pipeline->blend_destination = key->blend_destination;
	pipeline->blend_operation = key->blend_operation;
	pipeline->color_mask = key->color_mask;
	pipeline->depth_test = key->depth_test;
	pipeline->depth_function = key->depth_function;
	pipeline->depth_write = key->depth_write;
	/* (a VR z-sprite's puff is nearer than its card, which the scene's
	depth would cut where it stands on a floor: its shader tests the depth
	it computes against the scene's, sampled, and writes none) */
	if (entry->effect_tests_depth)
		pipeline->depth_test = pipeline->depth_write = 0;
	pipeline->stencil_test = key->stencil_test;
	pipeline->stencil_function = key->stencil_function;
	pipeline->stencil_fail = key->stencil_fail;
	pipeline->stencil_depth_fail = key->stencil_depth_fail;
	pipeline->stencil_pass = key->stencil_pass;
	pipeline->stencil_read_mask = (uint8_t)key->stencil_read_mask;
	pipeline->stencil_write_mask = (uint8_t)key->stencil_write_mask;
	pipeline->cull = key->cull;
	pipeline->front_counter_clockwise = key->front_counter_clockwise;
	pipeline->cull_front = key->cull_front;
	pipeline->fill = key->fill;
	pipeline->depth_bias = key->depth_bias;
	/* (the targets' formats: XGPU_FORMAT_NONE, _BGRA8, _D24S8, _RGBA16F,
	_RGBA16) */
	pipeline->color_format = key->color_format == XGPU_FORMAT_BGRA8 ? XGPU_VULKAN_FORMAT_BGRA8 :
		key->color_format == XGPU_FORMAT_RGBA16F && vkstream_s->capabilities.color_read ? XGPU_VULKAN_FORMAT_RGBA16F :
		key->color_format == XGPU_FORMAT_RGBA16 && vkstream_s->capabilities.deep_sdr ? XGPU_VULKAN_FORMAT_RGBA16 :
		XGPU_VULKAN_FORMAT_NONE;
	/* (display.hdr: a tag that blends in the shader, which reads the pixel
	it draws over: the pipeline's blending off) */
	pipeline->color_read = pipeline->color_format == XGPU_VULKAN_FORMAT_RGBA16F &&
		XGPU_HDR_SHADER_BLENDS(key->pixel.hdr);
	pipeline->color_store = pipeline->color_read && entry->interlocked;
	pipeline->depth_format = key->depth_format == 2 ? XGPU_VULKAN_FORMAT_D24S8 : XGPU_VULKAN_FORMAT_NONE;
	pipeline->samples = key->samples > 1 ? key->samples : 1;
	return 1;
}

void vkstream_pipeline_stand_in(void *context, uint32_t id, uint32_t stand_in,
	const struct xgpu_stream_pipeline_define *definition)
{
	(void)context;
	vkstream_s->stand_ins[id] = (uint16_t)stand_in;
	if (stand_in)
		vkstream_s->definitions[stand_in] = definition;
}

void vkstream_draw_state(void *context, const struct xgpu_stream_dynamic_state *dynamic,
	const struct xgpu_stream_draw_uniforms *uniforms, uint32_t uniforms_serial)
{
	(void)context;
	if (dynamic)
	{
		if (memcmp(vkstream_s->dynamic.blend_color, dynamic->blend_color, sizeof(vkstream_s->dynamic.blend_color)))
		{
			vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_BLEND;
			vkstream_s->uniforms_dirty = 1;
		}
		if (memcmp(vkstream_s->dynamic.viewport, dynamic->viewport, sizeof(vkstream_s->dynamic.viewport)))
		{
			vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_VR;
			vkstream_s->uniforms_dirty = 1;
			vkstream_s->effect_valid = 0;
		}
		/* (the VR effects' views are of the depth range too) */
		if (memcmp(vkstream_s->dynamic.depth_range, dynamic->depth_range, sizeof(vkstream_s->dynamic.depth_range)))
			vkstream_s->uniforms_effect = vkstream_s->effect_valid = 0;
		memcpy(&vkstream_s->dynamic, dynamic, sizeof(vkstream_s->dynamic));
	}
	if (uniforms && (!vkstream_s->uniforms_set || uniforms_serial != vkstream_s->uniforms_serial))
	{
		if (vkstream_s->uniforms_set &&
			!memcmp(&vkstream_s->uniforms, uniforms, offsetof(struct xgpu_stream_draw_uniforms, material)))
		{
			if (memcmp(vkstream_s->uniforms.material, uniforms->material, sizeof(vkstream_s->uniforms.material)))
			{
				memcpy(vkstream_s->uniforms.material, uniforms->material, sizeof(vkstream_s->uniforms.material));
				vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_MATERIAL;
				vkstream_s->uniforms_dirty = 1;
			}
		}
		else
		{
			vkstream_s->uniforms = *uniforms;
			vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_BASE | UNIFORMS_DIRTY_MATERIAL;
			vkstream_s->uniforms_dirty = 1;
		}
		vkstream_s->uniforms_serial = uniforms_serial;
		vkstream_s->uniforms_set = 1;
	}
}

static void color_from_argb(uint32_t argb, float color[4])
{
	color[0] = (float)((argb >> 16) & 0xff) / 255.0f;
	color[1] = (float)((argb >> 8) & 0xff) / 255.0f;
	color[2] = (float)(argb & 0xff) / 255.0f;
	color[3] = (float)(argb >> 24) / 255.0f;
}

/* the VR effects' views (xgpu_vulkan_effects.h) into the uniforms: the
eyes', or foveated the eyes' peripheries and insets, as the uniforms' eye
corrections and insets have them (host_vulkan_vr_uniforms, made first), for
a projection (c[-96] to c[-93], c[-38], c[-37]) and the screen conversion,
in the viewport and depth range drawn with; their clip transforms into
clip (NULL: not wanted). flat: a flat screen's one view instead
(display.soft_particles), the game's own. The count made. */
int vkstream_effect_views(const struct xgpu_spirv_uniforms *to, const float projection[6][4], const float scale[4],
	const float offset[4], float screen_offset, int flat, float (*unproject)[4][4], float (*eye)[4], float (*clip)[4][4])
{
	struct xgpu_vulkan_effects_view made;
	float depth_range[2];
#ifdef HALO_VR
	int foveated = host_vulkan_vr_foveated(), view, count = 0;
#endif

	depth_range[0] = vkstream_s->dynamic.depth_range[0] >= 0.0f && vkstream_s->dynamic.depth_range[0] <= 1.0f ?
		vkstream_s->dynamic.depth_range[0] : 0.0f;
	depth_range[1] = vkstream_s->dynamic.depth_range[1] >= 0.0f && vkstream_s->dynamic.depth_range[1] <= 1.0f ?
		vkstream_s->dynamic.depth_range[1] : 1.0f;
	/* (a flat screen's, display.soft_particles: one view, the game's own,
	no eye's correction nor inset) */
	if (flat)
	{
		(void)to;
		if (!xgpu_vulkan_effects_view(projection, scale, offset, screen_offset, NULL, NULL, vkstream_s->dynamic.viewport,
			depth_range, &made))
			return 0;
		memcpy(unproject[0], made.unproject, sizeof(made.unproject));
		memcpy(eye[0], made.eye, sizeof(made.eye));
		if (clip)
			memcpy(clip[0], made.clip, sizeof(made.clip));
		return 1;
	}
#ifdef HALO_VR
	for (view = 0; view < (foveated ? 4 : 2); view++)
	{
		if (!xgpu_vulkan_effects_view(projection, scale, offset, screen_offset, to->eye_correction[foveated ? view >> 1 :
			view], foveated ? to->fovea_view[view] : NULL, vkstream_s->dynamic.viewport, depth_range, &made))
			continue;
		memcpy(unproject[view], made.unproject, sizeof(made.unproject));
		memcpy(eye[view], made.eye, sizeof(made.eye));
		if (clip)
			memcpy(clip[view], made.clip, sizeof(made.clip));
		count++;
	}
	return count;
#else
	(void)to;
	return 0;
#endif
}

/* the vertex constants a pipeline reads, in the ring for this submission:
uploaded again only where one of them was set since the last upload, or
that upload lacks one, and then only the run from the first of them to the
last (the range bound is the 192 registers', but the shader reads no
other) */
static int constants_update(const struct stream_pipeline *entry, uint64_t serial)
{
	const uint64_t *read = entry->constants_read;
	uint8_t *to;
	int word;

	if (vkstream_s->constants_uploaded == serial &&
		!(read[0] & (vkstream_s->constants_changed[0] | ~vkstream_s->constants_valid[0])) &&
		!(read[1] & (vkstream_s->constants_changed[1] | ~vkstream_s->constants_valid[1])) &&
		!(read[2] & (vkstream_s->constants_changed[2] | ~vkstream_s->constants_valid[2])))
		return 1;
	to = vkstream_stream_upload(CONSTANTS_RANGE, 256, &vkstream_s->constants_range);
	if (!to)
		return 0;
	if (entry->constants_end > entry->constants_first)
		memcpy(to + (size_t)entry->constants_first * sizeof(vkstream_s->constants[0]), vkstream_s->constants[entry->constants_first],
			(size_t)(entry->constants_end - entry->constants_first) * sizeof(vkstream_s->constants[0]));
	for (word = 0; word < 3; word++)
	{
		vkstream_s->constants_valid[word] = entry->constants_run[word];
		vkstream_s->constants_changed[word] = 0;
	}
	vkstream_s->constants_uploaded = serial;
	return 1;
}

/* both frames' vertex constants (bank 0 and bank 1) a motion-writing or
material-pass pipeline reads, in the ring for this submission: uploaded again
only where a read register changed in either bank or was outside the last
upload's run, copying only [constants_first .. constants_end) of each bank */
static int constants_both_update(const struct stream_pipeline *entry, uint64_t serial)
{
	const uint64_t *read = entry->constants_read;
	uint8_t *to;
	int word;

	if (vkstream_s->constants_both_uploaded == serial &&
		!(read[0] & (vkstream_s->constants_both_changed[0] | ~vkstream_s->constants_both_valid[0])) &&
		!(read[1] & (vkstream_s->constants_both_changed[1] | ~vkstream_s->constants_both_valid[1])) &&
		!(read[2] & (vkstream_s->constants_both_changed[2] | ~vkstream_s->constants_both_valid[2])))
		return 1;
	to = vkstream_stream_upload((uint32_t)sizeof(vkstream_s->constants), 256, &vkstream_s->constants_both_range);
	if (!to)
		return 0;
	if (entry->constants_end > entry->constants_first)
	{
		size_t offset = (size_t)entry->constants_first * sizeof(vkstream_s->constants[0]);
		size_t bytes = (size_t)(entry->constants_end - entry->constants_first) * sizeof(vkstream_s->constants[0]);
		size_t bank1 = (size_t)XGPU_STREAM_PREVIOUS_CONSTANTS * sizeof(vkstream_s->constants[0]);

		memcpy(to + offset, vkstream_s->constants[entry->constants_first], bytes);
		memcpy(to + bank1 + offset, vkstream_s->constants[XGPU_STREAM_PREVIOUS_CONSTANTS + entry->constants_first], bytes);
	}
	for (word = 0; word < 3; word++)
	{
		vkstream_s->constants_both_valid[word] = entry->constants_run[word];
		vkstream_s->constants_both_changed[word] = 0;
	}
	vkstream_s->constants_both_uploaded = serial;
	return 1;
}

/* the uniforms both stages read and the vertex constants, in the ring for
this submission (with the VR effects' views, for a VR effect's draw) */
/* the draw's fog register's factor as its pixel program finds it
(xgpu_spirv.c's fog_register), for lt/material_draw.frag's MODEL: 0 none
(a factor of 1), D3DFOG_EXP, _EXP2 or _LINEAR's 1-3 of the program's fog
parameters, 4 the vertex's fog itself */
static float material_fog(void)
{
	const struct xgpu_stream_pixel_program *program = vkstream_s->definition ? &vkstream_s->definition->pixel_program : NULL;

	if (!program || !program->fog)
		return 0.0f;
	return program->fog_mode == D3DFOG_EXP || program->fog_mode == D3DFOG_EXP2 ||
		program->fog_mode == D3DFOG_LINEAR ? (float)program->fog_mode : 4.0f;
}

/* the water's refraction (the struct refraction above): whether a pipeline
draws it, its class's with the light pass (xgpu_spirv.c's lt_refraction:
its shaders made with the pass on) */
static int refraction_drawn(const struct stream_pipeline *entry)
{
	return entry->rt_reflection == XGPU_RT_REFLECTION_REFRACTION && entry->variant.light_transport;
}

/* its view in the uniforms, the window's own (a flat screen's, as
display.soft_particles' effects have it: effect_views): the world point at
a pixel and depth (effect_unproject[0]: columns), a world point's pixel
(effect_unproject[1]: rows, xgpu_vulkan_effects_view's project) and the eye
(effect_eye[0]); all 0 where the view cannot be inverted (nothing bent:
xgpu_spirv.c's water_refraction finds no point) */
static void refraction_uniforms(struct xgpu_spirv_uniforms *to, const struct xgpu_stream_draw_uniforms *from)
{
	struct xgpu_vulkan_effects_view made;
	float projection[6][4], depth_range[2];

	memcpy(projection, vkstream_s->constants[0], 4 * sizeof(projection[0]));
	memcpy(projection[4], vkstream_s->constants[SCREEN_CONVERSION], 2 * sizeof(projection[0]));
	depth_range[0] = vkstream_s->dynamic.depth_range[0] >= 0.0f && vkstream_s->dynamic.depth_range[0] <= 1.0f ?
		vkstream_s->dynamic.depth_range[0] : 0.0f;
	depth_range[1] = vkstream_s->dynamic.depth_range[1] >= 0.0f && vkstream_s->dynamic.depth_range[1] <= 1.0f ?
		vkstream_s->dynamic.depth_range[1] : 1.0f;
	if (!xgpu_vulkan_effects_view((const float (*)[4])projection, from->viewport_scale, from->viewport_offset,
		from->screen_offset, NULL, NULL, vkstream_s->dynamic.viewport, depth_range, &made))
		return;
	memcpy(to->effect_unproject[0], made.unproject, sizeof(made.unproject));
	memcpy(to->effect_unproject[1], made.project, sizeof(made.project));
	memcpy(to->effect_eye[0], made.eye, sizeof(made.eye));
}

static int uniforms_update(const struct stream_pipeline *entry, int upload_constants)
{
	uint64_t serial = xgpu_vulkan_serial();
	int effect = entry->effect;
	/* (display.soft_particles: a flat screen's effect, of no views) */
	int effect_flat = effect && vkstream_s->definition && vkstream_s->definition->key.views == XGPU_MULTIVIEW_NONE;
	/* (the water's refraction: the window's view, refraction_uniforms) */
	int refracted = !effect && refraction_drawn(entry);
	int is_sky_draw = (vkstream_sky.category == SKY_CATEGORY || vkstream_sky.category == SKY_LIGHT_CATEGORY);
	uint32_t sky_planet_code = 0;
	uint32_t blood_decal_code = 0;
	/* (the constant depth bias, reversed depth's: the pipeline's and the
	dynamic state's; for non-biased blended LESSEQUAL non-depth-writing draws,
	add a tie-breaker so coplanar decals & transparent strips do not Z-fight or
	trigger 8x8 coarse-Z tile rejection against Mode 2 VisBuf depth where
	lt2_visbuf.vert's CPU vk_rows rounds by a few ULPs from D3D8 projection) */
	float depth_bias = 0.0f;
	if (XGPU_VULKAN_REVERSED_DEPTH && vkstream_s->definition)
	{
		int visbuf_primary = xgpu_vulkan_lt2_primary_mode() != 0;
		float raw_bias = vkstream_s->definition->key.depth_bias ? vkstream_s->dynamic.depth_bias[1] : 0.0f;

		if (vkstream_decal->drawing && visbuf_primary)
		{
			if (raw_bias > -64.0f)
				raw_bias = -64.0f;
			depth_bias = xgpu_reversed_depth_bias(1, raw_bias);
		}
		else if (vkstream_s->definition->key.depth_bias)
		{
			if (visbuf_primary && !vkstream_s->definition->key.depth_write && vkstream_s->definition->key.depth_test &&
				raw_bias > -32.0f)
				raw_bias = -32.0f;
			depth_bias = xgpu_reversed_depth_bias(1, raw_bias);
		}
		else if ((!vkstream_s->definition->key.depth_write || vkstream_glass.drawing) &&
			vkstream_s->definition->key.depth_test &&
			vkstream_s->definition->key.depth_function == XGPU_COMPARE_LESS_EQUAL &&
			(vkstream_s->definition->key.blend || XGPU_HDR_SHADER_BLENDS(vkstream_s->definition->key.pixel.hdr) ||
			vkstream_glass.drawing))
		{
			depth_bias = xgpu_reversed_depth_bias(1, visbuf_primary ? -32.0f : -2.0f);
		}
	}

	if (is_sky_draw && vkstream_s->uniforms.material[0] >= 16384.0f &&
		(((uint32_t)(vkstream_s->uniforms.material[0] + 0.5f)) & 0x4000u) != 0u)
	{
		struct xgpu_vulkan_image *color_img = vkstream_target_image(vkstream_s->color);
		int linear_out = !vkstream_sky.layer_target && color_img &&
			xgpu_vulkan_image_description(color_img)->format == XGPU_VULKAN_FORMAT_RGBA16F;
		unsigned alpha_fn = vkstream_s->definition &&
			vkstream_s->definition->pixel_program.alpha_test >= D3DCMP_NEVER &&
			vkstream_s->definition->pixel_program.alpha_test <= D3DCMP_ALWAYS ?
			(unsigned)(vkstream_s->definition->pixel_program.alpha_test - D3DCMP_NEVER + 1) : 0u;

		sky_planet_code = (uint32_t)(vkstream_s->uniforms.material[0] + 0.5f);
		if (linear_out)
			sky_planet_code |= 64u;
		sky_planet_code |= (alpha_fn & 15u) << 7;
	}
	if (vkstream_decal->blood_drawing && vkstream_decal->making > 0 && vkstream_s->uniforms.material[0] >= 32768.0f &&
		(((uint32_t)(vkstream_s->uniforms.material[0] + 0.5f)) & 0x8000u) != 0u)
	{
		blood_decal_code = (((uint32_t)(vkstream_s->uniforms.material[0] + 0.5f)) & 0x80FFu) |
			(((uint32_t)vkstream_decal->making & 15u) << 8);
	}
	uint32_t rt_eval_frame_at = xgpu_vulkan_rt_eval_frame_at();
	uint32_t vis_counter = xgpu_vulkan_visibility_counter();
	int lt_mode_on = xgpu_vulkan_lt_mode() != 0;

	if ((sky_planet_code | blood_decal_code) != vkstream_s->sky_planet_code)
	{
		vkstream_s->sky_planet_code = sky_planet_code | blood_decal_code;
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_MATERIAL;
		vkstream_s->uniforms_dirty = 1;
	}
	if (effect && vkstream_s->uniforms_effect != 1 + effect_flat)
	{
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_EFFECT;
		vkstream_s->uniforms_dirty = 1;
	}
	if (refracted && vkstream_s->uniforms_effect != UNIFORMS_REFRACTION)
	{
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_EFFECT;
		vkstream_s->uniforms_dirty = 1;
	}
	if (depth_bias != vkstream_s->depth_bias)
	{
		vkstream_s->depth_bias = depth_bias;
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_DEPTH_BIAS;
		vkstream_s->uniforms_dirty = 1;
	}
	if (material_fog() != vkstream_s->material_fog)
	{
		vkstream_s->material_fog = material_fog();
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_MATERIAL;
		vkstream_s->uniforms_dirty = 1;
	}
	if (vkstream_material->flags != vkstream_s->material_flags)
	{
		vkstream_s->material_flags = vkstream_material->flags;
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_MATERIAL;
		vkstream_s->uniforms_dirty = 1;
	}
	if (vkstream_material->is_model != vkstream_s->material_is_model ||
		(vkstream_material->is_model && memcmp(vkstream_material->relief, vkstream_s->material_relief, sizeof(vkstream_material->relief)) != 0))
	{
		vkstream_s->material_is_model = vkstream_material->is_model;
		memcpy(vkstream_s->material_relief, vkstream_material->relief, sizeof(vkstream_s->material_relief));
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_MATERIAL;
		vkstream_s->uniforms_dirty = 1;
	}
	if (!vkstream_s->made_valid || vkstream_s->made_is_sky_draw != is_sky_draw ||
		(!is_sky_draw && vkstream_s->made_rt_eval_frame_at != rt_eval_frame_at))
	{
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_MATERIAL;
		vkstream_s->uniforms_dirty = 1;
	}
	if (vkstream_s->made_visibility_counter != vis_counter)
	{
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_VISIBILITY;
		vkstream_s->uniforms_dirty = 1;
	}
	if (!vkstream_s->tint_valid || vkstream_s->tint_valid != 1 + lt_mode_on)
	{
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_BASE;
		vkstream_s->uniforms_dirty = 1;
	}
#ifdef HALO_VR
	if (memcmp(vkstream_s->made_vr_viewport, vkstream_s->dynamic.viewport, sizeof(vkstream_s->made_vr_viewport)))
	{
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_VR;
		vkstream_s->uniforms_dirty = 1;
	}
#endif
	if (vkstream_s->uniforms_dirty || vkstream_s->uniforms_uploaded != serial)
	{
		const struct xgpu_stream_draw_uniforms *from = &vkstream_s->uniforms;
		struct xgpu_spirv_uniforms *ring = vkstream_stream_upload(UNIFORMS_RANGE, 256, &vkstream_s->uniforms_range);
		/* Incremental shadow copy in stream.made: only re-copy/re-convert
		sections whose dirty bits are set, avoiding full memset + ps_c0/c1 +
		texture_border + model_lights work when only material[] or depth_bias
		changed between consecutive draws. */
		struct xgpu_spirv_uniforms *to = &vkstream_s->made;
		uint32_t dirty = vkstream_s->uniforms_dirty_mask;
		int stage, light;

		if (!ring)
			return 0;
		if (!vkstream_s->made_valid)
		{
			memset(to, 0, sizeof(*to));
			dirty = UNIFORMS_DIRTY_ALL;
			vkstream_s->made_valid = 1;
		}
		if (dirty & UNIFORMS_DIRTY_BASE)
		{
			memcpy(to->viewport_scale, from->viewport_scale, sizeof(to->viewport_scale));
			memcpy(to->viewport_offset, from->viewport_offset, sizeof(to->viewport_offset));
			to->point_size = from->point_size;
			to->screen_offset = from->screen_offset;
			to->alpha_reference = from->alpha_reference;
			memcpy(to->ps_c0, from->ps_c0, sizeof(to->ps_c0));
			memcpy(to->ps_c1, from->ps_c1, sizeof(to->ps_c1));
			memcpy(to->ps_final_c0, from->ps_final_c0, sizeof(to->ps_final_c0));
			memcpy(to->ps_final_c1, from->ps_final_c1, sizeof(to->ps_final_c1));
			memcpy(to->fog_color, from->fog_color, sizeof(to->fog_color));
			memcpy(to->fog_parameters, from->fog_parameters, sizeof(to->fog_parameters));
			memcpy(to->bump_matrix, from->bump_matrix, sizeof(to->bump_matrix));
			memcpy(to->bump_luminance, from->bump_luminance, sizeof(to->bump_luminance));
			memcpy(to->texture_scale, from->texture_scale, sizeof(to->texture_scale));
			/* (display.ambient_occlusion "world": the draw's object) */
			to->world_ao[0] = from->world_ao[0];
			to->world_ao[1] = from->world_ao[1];
			to->world_ao[2] = from->world_ao[2];
			to->world_ao[3] = from->world_ao[3];
			/* (the enhanced dynamic lights' tint: in linear light, or, with the
			ray-traced lighting's light model (xgpu_vulkan_lt_mode), gamma, as
			the gel pass multiplies it; worked out again where the colour or the
			model changed) */
			if (!vkstream_s->tint_valid || vkstream_s->tint_valid != 1 + lt_mode_on ||
				memcmp(vkstream_s->tint_from, from->ps_final_c0, sizeof(vkstream_s->tint_from)))
			{
				for (stage = 0; stage < 3; stage++)
					vkstream_s->tint[stage] = lt_mode_on ? from->ps_final_c0[stage] : powf(from->ps_final_c0[stage], 2.2f);
				memcpy(vkstream_s->tint_from, from->ps_final_c0, sizeof(vkstream_s->tint_from));
				vkstream_s->tint_valid = 1 + lt_mode_on;
			}
			memcpy(to->dynamic_light_tint, vkstream_s->tint, 3 * sizeof(to->dynamic_light_tint[0]));
			to->dynamic_light_tint[3] = 1.0f;
		}
#ifdef HALO_VR
		if (dirty & UNIFORMS_DIRTY_VR)
		{
			host_vulkan_vr_uniforms(to, vkstream_s->dynamic.viewport);
			memcpy(vkstream_s->made_vr_viewport, vkstream_s->dynamic.viewport, sizeof(vkstream_s->made_vr_viewport));
		}
#endif
		if (dirty & UNIFORMS_DIRTY_VISIBILITY)
		{
			to->visibility_counter = (float)vis_counter;
			vkstream_s->made_visibility_counter = vis_counter;
		}
		if (dirty & UNIFORMS_DIRTY_DEPTH_BIAS)
			to->depth_bias = vkstream_s->depth_bias;
		if (dirty & UNIFORMS_DIRTY_MATERIAL)
		{
			/* (the material pass's: the draw's material, and where the frame's
			animated values start: lt/material_draw.frag; on sky draws preserve
			from->material[0..7] intact for lt/sky_planet.frag) */
			memcpy(to->material, from->material, sizeof(to->material));
			if (is_sky_draw)
			{
				if (sky_planet_code)
					to->material[0] = (float)sky_planet_code;
			}
			else if (blood_decal_code)
			{
				to->material[0] = (float)blood_decal_code;
			}
			else
			{
				to->material[1] = (float)rt_eval_frame_at;
				to->material[3] = vkstream_s->material_fog;
				if (vkstream_s->material_is_model)
				{
					to->material[4] = vkstream_s->material_relief[0];
					to->material[5] = vkstream_s->material_relief[1];
					to->material[6] = vkstream_s->material_relief[2];
				}
				to->material[7] = vkstream_s->material_flags;
			}
			vkstream_s->made_is_sky_draw = is_sky_draw;
			vkstream_s->made_rt_eval_frame_at = rt_eval_frame_at;
		}
		if (dirty & UNIFORMS_DIRTY_BLEND)
			memcpy(to->blend_constant, vkstream_s->dynamic.blend_color, sizeof(to->blend_constant));
		if (dirty & UNIFORMS_DIRTY_SAMPLERS)
		{
			for (stage = 0; stage < 4; stage++)
			{
				const struct xgpu_stream_sampler *sampler = &vkstream_s->stages[stage].stage.sampler;

				color_from_argb(sampler->border_color, to->texture_border[stage]);
				to->texture_border_linear[stage] = sampler->magnify >= _filter_linear || sampler->minify >= _filter_linear ?
					1.0f : 0.0f;
			}
		}
		if (dirty & UNIFORMS_DIRTY_LIGHTS)
		{
			/* the per-pixel lighting's lights: vertex constants (xgpu_backend.h) */
			for (light = 0; light < XGPU_MODEL_LIGHT_COUNT; light++)
				memcpy(to->model_lights[light], vkstream_s->constants[XGPU_MODEL_LIGHT_REGISTER(light)], sizeof(to->model_lights[0]));
		}
		vkstream_s->uniforms_effect = 0;
		if (effect)
		{
			/* (made again only where what they are made of changed) */
			if (!vkstream_s->effect_valid || memcmp(vkstream_s->effect_scale, from->viewport_scale, sizeof(vkstream_s->effect_scale)) ||
				memcmp(vkstream_s->effect_offset, from->viewport_offset, sizeof(vkstream_s->effect_offset)) ||
				memcmp(vkstream_s->effect_viewport, vkstream_s->dynamic.viewport, sizeof(vkstream_s->effect_viewport)) ||
				vkstream_s->effect_screen_offset != from->screen_offset || vkstream_s->effect_flat != effect_flat)
			{
				float projection[6][4];

				memcpy(projection, vkstream_s->constants[0], 4 * sizeof(projection[0]));
				memcpy(projection[4], vkstream_s->constants[SCREEN_CONVERSION], 2 * sizeof(projection[0]));
				memset(vkstream_s->effect_unproject, 0, sizeof(vkstream_s->effect_unproject));
				memset(vkstream_s->effect_eye, 0, sizeof(vkstream_s->effect_eye));
				vkstream_effect_views(to, (const float (*)[4])projection, from->viewport_scale, from->viewport_offset,
					from->screen_offset, effect_flat, vkstream_s->effect_unproject, vkstream_s->effect_eye, NULL);
				memcpy(vkstream_s->effect_scale, from->viewport_scale, sizeof(vkstream_s->effect_scale));
				memcpy(vkstream_s->effect_offset, from->viewport_offset, sizeof(vkstream_s->effect_offset));
				memcpy(vkstream_s->effect_viewport, vkstream_s->dynamic.viewport, sizeof(vkstream_s->effect_viewport));
				vkstream_s->effect_screen_offset = from->screen_offset;
				vkstream_s->effect_flat = effect_flat;
				vkstream_s->effect_valid = 1;
			}
			memcpy(to->effect_unproject, vkstream_s->effect_unproject, sizeof(to->effect_unproject));
			memcpy(to->effect_eye, vkstream_s->effect_eye, sizeof(to->effect_eye));
			vkstream_s->uniforms_effect = 1 + effect_flat;
			vkstream_s->made_has_effect = 1;
		}
		else if (refracted)
		{
			memset(to->effect_unproject, 0, sizeof(to->effect_unproject));
			memset(to->effect_eye, 0, sizeof(to->effect_eye));
			refraction_uniforms(to, from);
			vkstream_s->uniforms_effect = UNIFORMS_REFRACTION;
			vkstream_s->made_has_effect = 1;
		}
		else if (vkstream_s->made_has_effect)
		{
			memset(to->effect_unproject, 0, sizeof(to->effect_unproject));
			memset(to->effect_eye, 0, sizeof(to->effect_eye));
			vkstream_s->made_has_effect = 0;
		}
		memcpy(ring, to, sizeof(*to));
		vkstream_s->made_count++;
		vkstream_s->uniforms_dirty = 0;
		vkstream_s->uniforms_dirty_mask = 0;
		vkstream_s->uniforms_uploaded = serial;
	}
	if (upload_constants && !constants_update(entry, serial))
		return 0;
	/* (the constants' upload may have begun another submission) */
	return vkstream_s->uniforms_uploaded == xgpu_vulkan_serial();
}

/* ---------- vertices */

struct xgpu_vulkan_buffer *vkstream_segment_buffer(int32_t segment)
{
	if (segment < 0 || segment >= MIRROR_SEGMENT_MAXIMUM)
		return NULL;
	if (!vkstream_s->segments[segment])
		vkstream_s->segments[segment] = xgpu_vulkan_buffer_create_mirror(MIRROR_SEGMENT_SIZE);
	return vkstream_s->segments[segment];
}

void vkstream_mirror_write(void *context, const struct xgpu_stream_mirror_write *record)
{
	(void)context;
	if ((uint64_t)record->offset + record->size > MIRROR_SEGMENT_SIZE)
		return;
	vkstream_glass_batch_flush();
	vkstream_coalesced_draw_flush();
	xgpu_vulkan_buffer_write(vkstream_segment_buffer((int32_t)record->segment), record->offset, host_pointer(record->data),
		record->size, record->unused != 0);
}

/* an element's vertex format; the unnormalized shorts read as integers where
there are no SSCALED formats */
static VkFormat element_format(uint8_t format, int *integers)
{
	int scaled = vkstream_s->capabilities.scaled_shorts;

	*integers = 0;
	switch (format)
	{
	case _vertex_float1: return VK_FORMAT_R32_SFLOAT;
	case _vertex_float2: return VK_FORMAT_R32G32_SFLOAT;
	case _vertex_float3: case _vertex_float2h: return VK_FORMAT_R32G32B32_SFLOAT;
	case _vertex_float4: return VK_FORMAT_R32G32B32A32_SFLOAT;
	case _vertex_color: return VK_FORMAT_B8G8R8A8_UNORM;
	case _vertex_short1: *integers = !scaled; return scaled ? VK_FORMAT_R16_SSCALED : VK_FORMAT_R16_SINT;
	case _vertex_short2: *integers = !scaled; return scaled ? VK_FORMAT_R16G16_SSCALED : VK_FORMAT_R16G16_SINT;
	case _vertex_short3: *integers = !scaled; return scaled ? VK_FORMAT_R16G16B16_SSCALED : VK_FORMAT_R16G16B16_SINT;
	case _vertex_short4: *integers = !scaled; return scaled ? VK_FORMAT_R16G16B16A16_SSCALED : VK_FORMAT_R16G16B16A16_SINT;
	case _vertex_normshort1: return VK_FORMAT_R16_SNORM;
	case _vertex_normshort2: return VK_FORMAT_R16G16_SNORM;
	case _vertex_normshort3: return VK_FORMAT_R16G16B16_SNORM;
	case _vertex_normshort4: return VK_FORMAT_R16G16B16A16_SNORM;
	case _vertex_byte1: return VK_FORMAT_R8_UNORM;
	case _vertex_byte2: return VK_FORMAT_R8G8_UNORM;
	case _vertex_byte3: return VK_FORMAT_R8G8B8_UNORM;
	case _vertex_byte4: return VK_FORMAT_R8G8B8A8_UNORM;
	case _vertex_packed3: return VK_FORMAT_R32_UINT;
	default: return VK_FORMAT_UNDEFINED;
	}
}

/* The wire declaration can be redefined in place. Compare its elements, not
the decoder's pointer, before reusing the translated formats and bindings. */
static void vertex_attributes(const struct xgpu_stream_layout_define *layout, uint32_t present)
{
	uint32_t count = layout ? layout->element_count : 0, integers = 0, index;
	size_t bytes = count * sizeof(vkstream_s->elements[0]);

	if (vkstream_s->present == present && vkstream_s->element_count == count &&
		vkstream_s->element_scaled_shorts == vkstream_s->capabilities.scaled_shorts &&
		(!count || !memcmp(vkstream_s->elements, layout->elements, bytes)))
		return;
	vkstream_s->element_count = count;
	vkstream_s->element_scaled_shorts = vkstream_s->capabilities.scaled_shorts;
	if (count)
		memcpy(vkstream_s->elements, layout->elements, bytes);
	memset(vkstream_s->attributes, 0, sizeof(vkstream_s->attributes));
	for (index = 0; index < count; index++)
	{
		const struct xgpu_stream_vertex_element *element = &layout->elements[index];
		int integer;

		if (element->reg >= 16 || element->stream >= 16 || !(present & (1u << element->stream)))
			continue;
		vkstream_s->attributes[element->reg].format = (uint32_t)element_format(element->format, &integer);
		vkstream_s->attributes[element->reg].binding = element->stream;
		vkstream_s->attributes[element->reg].offset = element->offset;
		if (integer)
			integers |= 1u << element->reg;
	}
	vkstream_s->integer_attributes = (uint16_t)integers;
}

void vkstream_set_vertices(void *context, const struct host_render_vertex_input *input)
{
	uint32_t bits;

	(void)context;
	vertex_attributes(input->layout, input->present);
	/* Rebind every present source, even if the guest address is unchanged:
	the submitted inline bytes or mirror segment may have changed. */
	bits = vkstream_s->present | input->present;
	vkstream_s->present = input->present;
	for (; bits; bits &= bits - 1u)
	{
		unsigned index = (unsigned)__builtin_ctz(bits);
		const struct xgpu_stream_vertex_stream *source = &input->streams[index];
		struct vertex_source *to = &vkstream_s->streams[index];

		memset(to, 0, sizeof(*to));
		to->segment_id = -1;
		if (!(input->present & (1u << index)))
			continue;
		vkstream_s->strides[index] = (uint16_t)source->stride;
		if (source->segment >= 0)
		{
			to->segment = vkstream_segment_buffer(source->segment);
			to->segment_id = source->segment;
			to->offset = source->offset;
		}
		else
		{
			to->data = host_pointer(source->data);
			to->bytes = source->bytes;
		}
	}
	memcpy(vkstream_s->constant_attributes, input->attributes, sizeof(vkstream_s->constant_attributes));
}

/* a stream's vertices for the draw: the mirror's segment, the zero-copy
command stream ring (VK_EXT_external_memory_host), or the data copied into
the upload ring (once a submission) */
static int source_range(struct vertex_source *source, struct xgpu_vulkan_range *range)
{
	if (source->segment)
	{
		range->buffer = xgpu_vulkan_buffer_handle(source->segment);
		range->offset = source->offset;
		return range->buffer != VK_NULL_HANDLE;
	}
	if (xgpu_vulkan_stream_ring_range(source->data, source->bytes, 16, range))
		return 1;
	if (source->uploaded != xgpu_vulkan_serial())
	{
		void *to;

		if (!source->data || !source->bytes)
			return 0;
		to = vkstream_stream_upload(source->bytes, 16, &source->range);
		if (!to)
			return 0;
		memcpy(to, source->data, source->bytes);
		source->uploaded = xgpu_vulkan_serial();
	}
	*range = source->range;
	return 1;
}

static uint8_t primitive_class(uint32_t primitive)
{
	return primitive == _primitive_points ? XGPU_VULKAN_CLASS_POINTS : primitive <= _primitive_line_strip ?
		XGPU_VULKAN_CLASS_LINES : XGPU_VULKAN_CLASS_TRIANGLES;
}

static uint8_t primitive_topology(uint32_t primitive)
{
	switch (primitive)
	{
	case _primitive_points: return XGPU_VULKAN_TOPOLOGY_POINTS;
	case _primitive_lines: case _primitive_line_loop: return XGPU_VULKAN_TOPOLOGY_LINES;
	case _primitive_line_strip: return XGPU_VULKAN_TOPOLOGY_LINE_STRIP;
	case _primitive_triangle_strip: return XGPU_VULKAN_TOPOLOGY_TRIANGLE_STRIP;
	case _primitive_triangle_fan: return XGPU_VULKAN_TOPOLOGY_TRIANGLE_FAN;
	default: return XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	}
}


/* the draw's indices in the ring: as they are, or a line loop made a list
of lines, which Vulkan has not */
static int indices_upload(const struct draw_input *input, struct xgpu_vulkan_draw *draw)
{
	uint16_t *to;
	uint32_t index, count = input->count;

	if (input->primitive == _primitive_line_loop)
	{
		if (count < 2 || count > 65536)
			return 0;
		to = vkstream_stream_upload(count * 2 * sizeof(*to), 16, &draw->indices);
		if (!to)
			return 0;
		for (index = 0; index < count; index++)
		{
			to[index * 2] = input->indices ? input->indices[index] : (uint16_t)index;
			to[index * 2 + 1] = input->indices ? input->indices[(index + 1) % count] : (uint16_t)((index + 1) % count);
		}
		draw->count = count * 2;
		return 1;
	}
	if (input->index_range.buffer)
	{
		draw->indices = input->index_range;
		return 1;
	}
	if (!input->indices)
		return 1;
	if (xgpu_vulkan_stream_ring_range(input->indices, count * 2, 2, &draw->indices))
		return 1;
	to = vkstream_stream_upload(count * 2, 16, &draw->indices);
	if (!to)
		return 0;
	memcpy(to, input->indices, count * 2);
	return 1;
}

/* A map's enumeration should exercise every native pipeline before play
(and again as a setting changes them: render_enumerate.c). Keep first-use
misses visible, including the key and layout that need it. A pipeline
missed is made on the compilers and its draws skipped until it is (a frame
or two), as Metal's are, never compiled on the render thread: a pipeline is
a compile of tens of milliseconds, and a burst of them waited for stopped
the frame for 230 ms. */
static void pipeline_missed(const struct xgpu_vulkan_pipeline_description *pipeline, uint64_t vertex_program)
{
	const struct xgpu_stream_pipeline_key *key = &vkstream_s->definition->key;
	double gpl_ms = 0.0;
	int fast_linked = xgpu_vulkan_gpl_last_fast_linked(&gpl_ms);

	vkstream_s->pipeline_misses++;
	if (fast_linked)
	{
		static uint64_t runtime_missed_fast_links;

		runtime_missed_fast_links++;
		if (debug_log_pipeline_miss < 0)
		{
			const char *v = getenv("HALO_VULKAN_LOG_PIPELINE_MISS");

			debug_log_pipeline_miss = v && *v && strcmp(v, "0") != 0;
		}
		if (debug_log_pipeline_miss)
		{
			host_logf(HOST_LOG_INFO, "vulkan: GPL fast-linked runtime pipeline (%.3f ms): vertex %08x%08x, "
				"views %u/%u, layout %08x/%08x, key %08x (textures %u, coverage %u, threshold %u; lighting %u, "
				"occlusion %u, hdr %x, per-pixel %u, lights %u, samples %u/%u, colour %u, depth %u), total %u",
				gpl_ms, (unsigned)(vertex_program >> 32), (unsigned)vertex_program, (unsigned)key->views,
				(unsigned)pipeline->view_mask, bytes_hash(pipeline->attributes, sizeof(pipeline->attributes)),
				bytes_hash(pipeline->strides, sizeof(pipeline->strides)), bytes_hash(key, sizeof(*key)),
				(unsigned)key->pixel.texture_modes, (unsigned)key->pixel.coverage_alpha,
				(unsigned)key->pixel.point_threshold, (unsigned)key->lighting, (unsigned)key->pixel.ambient_occlusion,
				(unsigned)key->pixel.hdr, (unsigned)key->pixel.per_pixel_lighting, (unsigned)key->pixel.dynamic_lights,
				(unsigned)key->samples, (unsigned)key->pixel.alpha_test_samples, (unsigned)key->color_format,
				(unsigned)key->depth_format, vkstream_s->pipeline_misses);
		}
		else
		{
			uint64_t links = 0, parts = 0;
			double total_ms = 0.0;

			xgpu_vulkan_gpl_stats(&links, &parts, &total_ms);
			if (runtime_missed_fast_links <= 5u || (runtime_missed_fast_links % 25u) == 0u)
			{
				host_logf(HOST_LOG_INFO, "vulkan: GPL fast-linked %llu runtime pipeline%s "
					"(%llu total fast links, %.3f ms total, %.3f ms last, %llu parts cached)",
					(unsigned long long)runtime_missed_fast_links,
					runtime_missed_fast_links == 1u ? "" : "s",
					(unsigned long long)links, total_ms, gpl_ms,
					(unsigned long long)parts);
			}
		}
		return;
	}
	host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: vertex %08x%08x, "
		"views %u/%u, layout %08x/%08x, key %08x (textures %u, coverage %u, threshold %u; lighting %u, "
		"occlusion %u, hdr %x, per-pixel %u, lights %u, samples %u/%u, colour %u, depth %u), total %u",
		(unsigned)(vertex_program >> 32), (unsigned)vertex_program, (unsigned)key->views,
		(unsigned)pipeline->view_mask, bytes_hash(pipeline->attributes, sizeof(pipeline->attributes)),
		bytes_hash(pipeline->strides, sizeof(pipeline->strides)), bytes_hash(key, sizeof(*key)),
		(unsigned)key->pixel.texture_modes, (unsigned)key->pixel.coverage_alpha,
		(unsigned)key->pixel.point_threshold, (unsigned)key->lighting, (unsigned)key->pixel.ambient_occlusion,
		(unsigned)key->pixel.hdr, (unsigned)key->pixel.per_pixel_lighting, (unsigned)key->pixel.dynamic_lights,
		(unsigned)key->samples, (unsigned)key->pixel.alpha_test_samples, (unsigned)key->color_format,
		(unsigned)key->depth_format, vkstream_s->pipeline_misses);
}

/* ... and shaders not made as the map was prepared, which a world
pipeline's draws (its stand-in's drawn until they are: world_wait) or a
twin's (nothing drawn) wait for */
void vkstream_shaders_missed(const char *whose, const struct xgpu_stream_pipeline_define *definition)
{
	const struct xgpu_stream_pipeline_key *key = &definition->key;

	vkstream_s->pipeline_misses++;
	host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: %s shaders, vertex %08x%08x, key %08x "
		"(lighting %u, occlusion %u), total %u", whose, (unsigned)key->vertex_program[1],
		(unsigned)key->vertex_program[0], bytes_hash(key, sizeof(*key)), (unsigned)key->lighting,
		(unsigned)key->pixel.ambient_occlusion, vkstream_s->pipeline_misses);
}

/* A native key can depend on backend state absent from the manifest.
Detailed traces retain every newly compiled description for comparison
with a later miss in this process; shader handles are process-local. */
static void pipeline_description_trace(const struct xgpu_vulkan_pipeline_description *pipeline,
	uint64_t vertex_program, const struct variant *variant)
{
	static const char hex[] = "0123456789abcdef";
	const unsigned char *bytes = (const unsigned char *)pipeline;
	char description[sizeof(*pipeline) * 2 + 1];
	size_t index;

	if (!vkstream_s->trace_pipeline_descriptions)
		return;
	for (index = 0; index < sizeof(*pipeline); index++)
	{
		description[index * 2] = hex[bytes[index] >> 4];
		description[index * 2 + 1] = hex[bytes[index] & 15];
	}
	description[sizeof(*pipeline) * 2] = 0;
	host_logf(HOST_LOG_INFO, "vulkan: pipeline description: preparing=%d vertex=%08x%08x key=%08x "
		"integers=%x foveated=%u border=%u,%u,%u,%u native=%s", vkstream_s->preparing,
		(unsigned)(vertex_program >> 32), (unsigned)vertex_program,
		bytes_hash(&vkstream_s->definition->key, sizeof(vkstream_s->definition->key)),
		(unsigned)variant->integer_attributes, (unsigned)variant->foveated,
		(unsigned)variant->border[0], (unsigned)variant->border[1], (unsigned)variant->border[2],
		(unsigned)variant->border[3], description);
}


/* ---------- the first-person weapon's depth (xgpu_stream.h, "the depth
buffer's two projections")

The weapon's draws mark its pixels with the stencil's first bit, and
write their depth with its own projection: a draw that marks them gives
the projection (first_person_latch), until the target's stencil is cleared
(stream_clear). A flat screen's soft effect (display.soft_particles) is
drawn where the game tests no stencil in two draws, by that bit: over the
world's pixels as ever, and over the weapon's with the scene's depth it
reads remapped to the world's projection (its uniforms' effect_eye[1]:
xgpu_spirv.c's effect_prelude), so that it fades against the weapon's own
distance, not about 5 times it (its near plane's 0.0117 against the
world's 0.0625). Its hardware test passes more of it than that fade
leaves (the weapon's depth stands for a point farther away): a sprite cut
by it is already faded out, so the cut is not seen. Without the setting,
nothing is drawn apart: as the Xbox drew. */

/* the draw's projection's depth line (xgpu_depth_line): the registers as
they are, in the draw's viewport and depth range */
int vkstream_draw_depth_line(float line[2])
{
	float projection[6][4];

	memcpy(projection, vkstream_s->constants[0], 4 * sizeof(projection[0]));
	memcpy(projection[4], vkstream_s->constants[SCREEN_CONVERSION], 2 * sizeof(projection[0]));
	return xgpu_depth_line((const float (*)[4])projection, vkstream_s->uniforms.viewport_scale,
		vkstream_s->uniforms.viewport_offset, vkstream_s->dynamic.depth_range, line);
}

/* a draw that marks the first-person weapon's pixels (the stencil's first
bit replaced with 1, rasterizer_xbox_models.c's STENCIL_MODE_WRITE): their
depth is of its projection */
static void first_person_latch(const struct xgpu_stream_pipeline_key *key)
{
	if (!key->stencil_test || !(key->stencil_write_mask & 1) || key->stencil_pass != XGPU_STENCIL_REPLACE ||
		!(vkstream_s->dynamic.stencil_reference & 1) || !vkstream_s->depth || !key->depth_write)
		return;
	if (vkstream_draw_depth_line(vkstream_s->first_person_line))
		vkstream_s->first_person_depth = vkstream_s->depth;
}

/* the weapon's pixels in the depth target drawn into have a projection of
their own (first_person_latch) */
static int first_person_drawn(void)
{
	return vkstream_s->first_person_depth && vkstream_s->first_person_depth == vkstream_s->depth && !vkstream_s->preparing;
}

/* a flat screen's soft effect's uniforms over the weapon's pixels: the
draw's (stream.made) with the remap of its scene's depth to the world's
projection in effect_eye[1] (its scale, its offset, 1), in the ring for
this submission (stream.first_person_range); 0 if not */
static int effect_first_person_uniforms(void)
{
	uint64_t serial = xgpu_vulkan_serial();
	struct xgpu_spirv_uniforms *to;
	float world[2], remap[2];

	if (!vkstream_draw_depth_line(world) || !xgpu_depth_remap(world, vkstream_s->first_person_line, remap))
		return 0;
	if (vkstream_s->first_person_uploaded == serial && vkstream_s->first_person_made == vkstream_s->made_count &&
		!memcmp(remap, vkstream_s->first_person_remap, sizeof(remap)))
		return 1;
	to = vkstream_stream_upload(UNIFORMS_RANGE, 256, &vkstream_s->first_person_range);
	if (!to)
		return 0;
	memcpy(to, &vkstream_s->made, sizeof(*to));
	to->effect_eye[1][0] = remap[0];
	to->effect_eye[1][1] = remap[1];
	to->effect_eye[1][2] = 1.0f;
	to->effect_eye[1][3] = 0.0f;
	memcpy(vkstream_s->first_person_remap, remap, sizeof(remap));
	vkstream_s->first_person_made = vkstream_s->made_count;
	vkstream_s->first_person_uploaded = serial;
	return 1;
}

/* (display.temporal_aa's: below) */

static int motion_target_matches(void)
{
	struct stream_target *color;

	if (xgpu_vulkan_motion_bound())
		return 1;
	if (!vkstream_motion.drawn_dirty || !vkstream_motion.drawn_target_image || vkstream_s->views > 1 || vkstream_s->base != 0)
		return 0;
	color = vkstream_target_get(vkstream_s->color);
	if (!color || !color->image || (vkstream_s->samples && color->multisampled) ||
		color->image != vkstream_motion.drawn_target_image)
		return 0;
	return color->width == vkstream_motion.drawn_width && color->height == vkstream_motion.drawn_height;
}

/* whether a draw now is drawn into the window's motion (display.temporal_aa),
and, the bound pipeline's, with its variant that writes it (motion.entries') */
int vkstream_draw_motion_drawn(void)
{
	return (vkstream_motion.objects && !vkstream_prepass.drawing && !vkstream_s->preparing && !vkstream_sky.capturing && !vkstream_sky.deferred &&
		motion_target_matches()) || vkstream_motion.prepare_variant;
}

int vkstream_draw_writes_motion(void)
{
	return vkstream_draw_motion_drawn() && vkstream_motion_writer(vkstream_s->definition) && vkstream_motion_tables();
}

/* debug.frame_time (HALO_FRAME_TIME: each frame a fixed game time, for runs
that must draw the same pictures every time: the determinism check,
tools/rt2_clips.py): every pipeline the map's preparation did not make is
made and waited for as it is first drawn, whatever the mode, as the replay's
world pipelines are (wait_world), not drawn apart on the compilers, its draw
skipped (or its stand-in drawn) for as many frames as that takes */
static int frames_fixed(void)
{
	static int fixed = -1;

	if (fixed < 0)
	{
		const char *seconds = getenv("HALO_FRAME_TIME");

		fixed = seconds && atof(seconds) > 0.0;
	}
	return fixed;
}

/* the world's pipelines and twins made now and waited for (the replay in
the light-transport mode, or debug.frame_time) */
int vkstream_world_waited(void)
{
	return (vkstream_s->wait_world && xgpu_vulkan_lt_mode()) || frames_fixed();
}


static void surface_synth_before_bake(void)
{
	vkstream_coalesced_draw_flush();
}

static uint8_t pt_linear_mode_for_draw(int sky_planet)
{
	struct stream_target *color_target;
	const struct xgpu_stream_pipeline_key *key;
	int reads_linear_target = 0, s, hdr_blends, held_pt_linear = 0;
	uint8_t b_on, b_op, b_src, b_dst;

	if (vkstream_s->preparing)
	{
		if (!vkstream_pt_linear.prepare_variant)
			return XGPU_SPIRV_LINEAR_NONE;
	}
	else if (!vkstream_s->pt_linear_3d)
	{
		/* On held/wait-lattice loading frames (before the BSP bake lattice is ready
		 * on Frame 1), compose was held so pt_linear_3d stayed 0; route 3D RGBA16F+depth
		 * depth-tested/writing draws through their prepared linear pipelines instead of
		 * triggering dead Classic gamma misses on discarded loading-hold frames. */
		if ((vkstream_lt2_held_frame || vkstream_material->pt_wait_lattice) &&
			vkstream_pt_primary_wanted() && vkstream_s->views <= 1 && vkstream_s->samples <= 1 &&
			vkstream_sky.category != 23u && vkstream_sky.category != 24u &&
			vkstream_sky.category != 25u && vkstream_sky.category != 26u &&
			vkstream_sky.category != 27u && vkstream_sky.category != 28u &&
			vkstream_s->pipeline.depth_format != XGPU_VULKAN_FORMAT_NONE &&
			vkstream_s->definition &&
			(vkstream_s->definition->key.depth_test || vkstream_s->definition->key.depth_write) &&
			(vkstream_s->pipeline.color_mask != 0 || vkstream_s->definition->key.depth_write))
			held_pt_linear = 1;
		else
			return XGPU_SPIRV_LINEAR_NONE;
	}
	if (vkstream_prepass.drawing || vkstream_material->drawing || vkstream_material->check_drawing || vkstream_decal->drawing ||
		vkstream_glass.drawing || vkstream_sky.capturing || vkstream_material->masking || sky_planet ||
		vkstream_sky.category == SKY_CATEGORY || vkstream_sky.category == SKY_LIGHT_CATEGORY || !vkstream_s->definition)
		return XGPU_SPIRV_LINEAR_NONE;
	color_target = vkstream_target_get(vkstream_s->color);
	if (!color_target || color_target->depth || !color_target->image)
		return XGPU_SPIRV_LINEAR_NONE;
	for (s = 0; s < 4; s++)
	{
		if (vkstream_s->stages[s].stage.source == _source_target)
		{
			struct stream_target *src = vkstream_target_get(vkstream_s->stages[s].stage.target);

			if (src && ((vkstream_s->preparing || held_pt_linear) ? (!src->depth && src->format == XGPU_VULKAN_FORMAT_RGBA16F) : src->pt_linear))
			{
				reads_linear_target = 1;
				break;
			}
		}
	}
	if (color_target->format != XGPU_VULKAN_FORMAT_RGBA16F)
	{
		if (!vkstream_s->preparing && !held_pt_linear)
			color_target->pt_linear = 0;
		/* Active camo step 1: copying linear HDR primary target into 8-bit scratch target. */
		return reads_linear_target ? XGPU_SPIRV_LINEAR_ENCODE : XGPU_SPIRV_LINEAR_NONE;
	}
	if (reads_linear_target)
	{
		if (!vkstream_s->preparing && !held_pt_linear)
			color_target->pt_linear = 1;
		return XGPU_SPIRV_LINEAR_SCREEN;
	}
	if (!vkstream_s->preparing && !held_pt_linear && !color_target->pt_linear)
		return XGPU_SPIRV_LINEAR_NONE;
	key = &vkstream_s->definition->key;
	hdr_blends = vkstream_s->capabilities.color_read && XGPU_HDR_SHADER_BLENDS(key->pixel.hdr) &&
		!XGPU_HDR_IS_FLARE(key->pixel.hdr);
	b_on = hdr_blends ? 1 : vkstream_s->pipeline.blend;
	b_op = hdr_blends ? (uint8_t)XGPU_HDR_BLEND_OPERATION(key->pixel.hdr) : vkstream_s->pipeline.blend_operation;
	b_src = hdr_blends ? (uint8_t)XGPU_HDR_BLEND_SOURCE(key->pixel.hdr) : vkstream_s->pipeline.blend_source;
	b_dst = hdr_blends ? (uint8_t)XGPU_HDR_BLEND_DESTINATION(key->pixel.hdr) : vkstream_s->pipeline.blend_destination;
	if (b_on && b_op == XGPU_BLEND_ADD &&
		b_src == XGPU_BLEND_DESTINATION_COLOR && b_dst == XGPU_BLEND_SOURCE_COLOR)
		return XGPU_SPIRV_LINEAR_DOUBLE_MUL;
	/* Halo's alpha_multiply_add (ONE, ONE_MINUS_SOURCE_ALPHA) adds an sRGB RGB
	 * reflection/glow while attenuating the destination by an independent alpha
	 * mask (e.g. a10 cryo glass: smooth cubemap RGB + 4-bit DXT3 smudge alpha).
	 * Linearize RGB directly with pow(rgb, 2.2) instead of un-premultiplying by a. */
	return XGPU_SPIRV_LINEAR_RGB;
}

int vkstream_draw_pipeline(const struct draw_input *input, int apart)
{
	struct xgpu_vulkan_pipeline_description pipeline = vkstream_s->pipeline;
	struct xgpu_vulkan_draw draw;
	struct xgpu_vulkan_dynamic_state sky_dynamic;
	struct xgpu_vulkan_texture effect_draw_textures[XGPU_VULKAN_TEXTURES];
	struct xgpu_vulkan_range previous_range;
	struct stream_pipeline *entry;
	struct variant variant;
	struct xgpu_vulkan_dynamic_state split_dynamic;
	uint32_t index, attempt;
	int motion_drawn, motion_writes, sky_planet, previous_constants, made, split, first_person, draw_writes_depth;
	int use_pt_linear_table = 0;
	uint8_t pt_linear_mode = XGPU_SPIRV_LINEAR_NONE;
	struct xgpu_vulkan_image *sky_planet_baked = NULL;
	double traced;

	if (!vkstream_s->pipeline_id || !vkstream_s->definition || !input->count)
		return 1;
	/* (a map prepared with display.temporal_aa on: an object's draw's
	variant into the motion too, as the window's objects draw in play) */
	if (vkstream_s->preparing && vkstream_motion.preparing && !vkstream_prepass.drawing && !vkstream_motion.prepare_variant &&
		!vkstream_pt_linear.prepare_variant && !vkstream_material->drawing && !vkstream_decal->drawing && !vkstream_sky.capturing && !vkstream_sky.early_z)
	{
		/* In VisBuf PT (Mode 2) with model+FP motion replay skipped and masking
		 * off, VisBuf + lt2_pt_motion computes all opaque model/FP motion vectors
		 * directly and motion.drawn_dirty never flushes; moreover, non-pt_linear
		 * motion variants are dead whenever 3D linear HDR is active. */
		if (vkstream_pt_primary_preparing() && xgpu_vulkan_lt2_primary_mode() == 2 &&
			vkstream_skip_model_motion_replay() && vkstream_skip_fp_motion_replay() &&
			!vkstream_debug_switch("HALO_LT_MASKING_DRAWN", &vkstream_material->masking_drawn))
		{
			vkstream_s->pt_lean_prepared = 1;
			vkstream_s->prepare_skipped++;
		}
		else
		{
			vkstream_motion.prepare_variant = 1;
			(void)vkstream_draw_pipeline(input, apart);
			vkstream_motion.prepare_variant = 0;
		}
	}
	/* Wave 15A: prepare Early-Z sky pipeline variant during map enumeration so
	deferred sky draws against the populated opaque depth buffer never hitch. */
	if (vkstream_s->preparing && vkstream_sky.category == SKY_CATEGORY && !vkstream_sky.capturing && !vkstream_sky.early_z &&
		!vkstream_material->drawing && !vkstream_prepass.drawing && xgpu_vulkan_lt_mode())
	{
		vkstream_sky.early_z = 1;
		(void)vkstream_draw_pipeline(input, apart);
		vkstream_sky.layer_preparing = 1;
		(void)vkstream_draw_pipeline(input, apart);
		vkstream_sky.layer_preparing = 0;
		vkstream_sky.early_z = 0;
	}
	/* (F8 #8: 4K procedural atmospheric sky planets, moons & Halo ring on both screen & sky_capture
	in LT/PT mode; Classic keeps Halo's authentic 2001 skybox bitmaps untouched. Require
	SKY_PLANET_FLAG_MAGIC bit 14 so world_rt material indices never hijack ordinary sky meshes) */
	sky_planet = xgpu_vulkan_lt_mode() &&
		(vkstream_sky.category == SKY_CATEGORY || vkstream_sky.category == SKY_LIGHT_CATEGORY) &&
		!vkstream_material->drawing && !vkstream_material->check_drawing && !vkstream_prepass.drawing && !vkstream_decal->drawing && !vkstream_glass.drawing &&
		vkstream_s->uniforms.material[0] >= 16384.0f &&
		(((uint32_t)(vkstream_s->uniforms.material[0] + 0.5f)) & 0x4000u) != 0u &&
		vkstream_sky_planet_ready();
	/* Wave 4E / 21A: prepare Pure Linear HDR 3D transparent pipeline variants during map
	enumeration so forward transparents, particles, grenades, shields and screen effects never
	miss in play. Do not gate on xgpu_vulkan_rt_has_structure(): on fresh map loads
	render_prepared_replay() runs before frame 1 uploads the new map's BSP structure. */
	if (vkstream_s->preparing && !vkstream_pt_linear.prepare_variant && !vkstream_motion.prepare_variant &&
		!vkstream_prepass.drawing && !vkstream_material->drawing && !vkstream_material->check_drawing &&
		!vkstream_decal->drawing && !vkstream_glass.drawing && !vkstream_sky.capturing && !vkstream_sky.early_z &&
		!vkstream_sky.layer_preparing && !vkstream_material->masking && !sky_planet &&
		vkstream_sky.category != SKY_CATEGORY && vkstream_sky.category != SKY_LIGHT_CATEGORY &&
		vkstream_sky.category != 26u && vkstream_sky.category != 27u &&
		!(vkstream_sky.category == 28u && vkstream_s->views <= 1) &&
		xgpu_vulkan_lt_mode() && xgpu_vulkan_pt_on() && !(vkstream_material->check > 0))
	{
		struct stream_target *ct = vkstream_target_get(vkstream_s->color);
		int can_linear = 0;

		if (ct && !ct->depth && ct->image)
		{
			if (ct->format == XGPU_VULKAN_FORMAT_RGBA16F)
				can_linear = 1;
			else
			{
				int s;

				for (s = 0; s < 4; s++)
				{
					if (vkstream_s->stages[s].stage.source == _source_target)
					{
						struct stream_target *src = vkstream_target_get(vkstream_s->stages[s].stage.target);

						if (src && !src->depth && src->format == XGPU_VULKAN_FORMAT_RGBA16F)
						{
							can_linear = 1;
							break;
						}
					}
				}
			}
		}
		if (can_linear)
		{
			/* Every 3D scene pass (opaque models, blended transparents, particles,
			 * contrails, effects, decals, detail objects, glass, water, shields,
			 * active camo pass 2) drawing into primary RGBA16F + depth with
			 * depth_test or depth_write enabled (and color_mask != 0 or depth_write)
			 * runs strictly between world_ao_prepass_end / pt_deferred_flush
			 * (pt_linear_3d == 1) and stream_tone_map (pt_linear_3d == 0).
			 * Note: xgpu_backend_category() does not emit XGPU_STREAM_CATEGORY during
			 * preparation, so gate on key.depth_test / key.depth_write (NOT category):
			 *   - Post-tonemap 2D HUD/UI/fonts/screen-flashes/loading bars/OVER_VIEW
			 *     flares have depth_test == 0 && depth_write == 0 -> keep Classic gamma
			 *   - Lens-flare occlusion tests have color_mask == 0 && depth_write == 0 -> keep Classic gamma
			 *   - world_definition (stand-in/world_wait on no-lattice maps) -> keep Classic gamma
			 *   - multiview / multisampled targets (VR / MSAA) -> keep Classic gamma */
			int target_is_hdr_3d = ct && !ct->depth && ct->image &&
				ct->format == XGPU_VULKAN_FORMAT_RGBA16F &&
				vkstream_s->pipeline.depth_format != XGPU_VULKAN_FORMAT_NONE &&
				vkstream_s->views <= 1 && vkstream_s->samples <= 1 &&
				(vkstream_s->definition->key.depth_test || vkstream_s->definition->key.depth_write) &&
				(vkstream_s->pipeline.color_mask != 0 || vkstream_s->definition->key.depth_write) &&
				!vkstream_world_definition(vkstream_s->definition);

			vkstream_pt_linear.prepare_variant = 1;
			(void)vkstream_draw_pipeline(input, apart);
			vkstream_pt_linear.prepare_variant = 0;
			/* In VisBuf PT, 3D scene draws into RGBA16F+depth always run with
			 * pt_linear=1 (never Classic gamma), so skip the dead gamma twin
			 * while still uploading resident textures and effect thicknesses. */
			if (vkstream_pt_primary_preparing() && target_is_hdr_3d)
			{
				struct stream_pipeline *le = vkstream_pt_linear.entries ? &vkstream_pt_linear.entries[vkstream_s->pipeline_id] : NULL;

				vkstream_s->pt_lean_prepared = 1;
				vkstream_s->prepare_skipped++;
				traced = preparation_start();
				vkstream_textures_bind();
				if (le && le->effect)
					(void)xgpu_vulkan_textures_thickness(&vkstream_s->stages[0].stage);
				preparation_end(0, traced);
				return 1;
			}
		}
	}
	if (sky_planet && vkstream_s->preparing && vkstream_sky.planet_bake_fragment && vkstream_sky.planet_sample_fragment &&
		vkstream_sky.planet_bake_vertex)
	{
		struct xgpu_vulkan_pipeline_description bpipe;

		memset(&bpipe, 0, sizeof(bpipe));
		bpipe.vertex_shader = vkstream_sky.planet_bake_vertex;
		bpipe.pixel_shader = vkstream_sky.planet_bake_fragment;
		bpipe.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
		bpipe.color_mask = 15;
		bpipe.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
		bpipe.samples = 1;
		(void)xgpu_vulkan_pipeline_prepare(&bpipe);
	}
	if (sky_planet && !vkstream_s->preparing && vkstream_sky.planet_bake_fragment && vkstream_sky.planet_sample_fragment &&
		vkstream_sky.planet_bake_vertex)
	{
		uint32_t raw_code = (uint32_t)(vkstream_s->uniforms.material[0] + 0.5f);
		uint32_t base_kind = raw_code & 15u;
		uint32_t code_key = raw_code & (15u | 16u | (127u << 15u));
		uint64_t map_gen = xgpu_vulkan_lt2_bake_lamps_generation();
		float params[7];
		int i, slot = -1;
		unsigned long oldest = ~(unsigned long)0;

		if (map_gen != vkstream_sky.planet_map_gen)
		{
			vkstream_sky_planet_cache_clear();
			vkstream_sky.planet_map_gen = map_gen;
		}
		vkstream_textures_bind();
		if (vkstream_s->textures[0].image && base_kind >= 1u && base_kind <= 5u)
		{
			params[0] = vkstream_s->uniforms.material[1];
			params[1] = vkstream_s->uniforms.material[2];
			params[2] = vkstream_s->uniforms.material[3];
			params[3] = vkstream_s->uniforms.material[4];
			params[4] = vkstream_s->uniforms.material[5];
			params[5] = vkstream_s->uniforms.material[6];
			params[6] = vkstream_s->uniforms.material[7];
			for (i = 0; i < SKY_PLANET_CACHE_SIZE; i++)
			{
				if (vkstream_sky.planet_cache[i].baked && vkstream_sky.planet_cache[i].code_key == code_key &&
					vkstream_sky.planet_cache[i].src_image == vkstream_s->textures[0].image &&
					memcmp(vkstream_sky.planet_cache[i].params, params, sizeof(params)) == 0)
				{
					vkstream_sky.planet_cache[i].used_frame = vkstream_sky.frame;
					sky_planet_baked = vkstream_sky.planet_cache[i].baked;
					break;
				}
				if (!vkstream_sky.planet_cache[i].baked)
				{
					if (slot < 0 || vkstream_sky.planet_cache[slot].baked)
						slot = i;
				}
				else if ((slot < 0 || vkstream_sky.planet_cache[slot].baked) && vkstream_sky.planet_cache[i].used_frame < oldest)
				{
					oldest = vkstream_sky.planet_cache[i].used_frame;
					slot = i;
				}
			}
			if (!sky_planet_baked && slot >= 0)
			{
				uint32_t bw = base_kind == 5u ? (params[0] > 0.5f ? 1024u : 4096u) : 1024u;
				uint32_t bh = base_kind == 5u ? (params[0] > 0.5f ? 4096u : 1024u) : 1024u;
				uint32_t mips = base_kind == 5u ? 13u : 11u;
				struct xgpu_vulkan_image_description idesc;
				struct xgpu_vulkan_image *baked_img;

				memset(&idesc, 0, sizeof(idesc));
				idesc.type = XGPU_VULKAN_IMAGE_2D;
				idesc.format = XGPU_VULKAN_FORMAT_RGBA16F;
				idesc.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
				idesc.width = bw;
				idesc.height = bh;
				idesc.depth_or_layers = 1;
				idesc.levels = mips;
				baked_img = xgpu_vulkan_image_create(&idesc);
				if (baked_img)
				{
					struct xgpu_vulkan_pipeline_description bpipe;
					struct xgpu_vulkan_draw bdraw;
					struct xgpu_vulkan_dynamic_state bdyn;
					struct xgpu_spirv_uniforms *bu;

					memset(&bpipe, 0, sizeof(bpipe));
					bpipe.vertex_shader = vkstream_sky.planet_bake_vertex;
					bpipe.pixel_shader = vkstream_sky.planet_bake_fragment;
					bpipe.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
					bpipe.color_mask = 15;
					bpipe.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
					bpipe.samples = 1;
					memset(&bdraw, 0, sizeof(bdraw));
					bdraw.pipeline = xgpu_vulkan_pipeline(&bpipe);
					bu = bdraw.pipeline ? (struct xgpu_spirv_uniforms *)xgpu_vulkan_upload(
						UNIFORMS_RANGE, 256, &bdraw.uniforms) : NULL;
					if (bu)
					{
						memset(bu, 0, UNIFORMS_RANGE);
						bu->texture_scale[0][0] = 1.0f / (float)bw;
						bu->texture_scale[0][1] = 1.0f / (float)bh;
						bu->material[0] = (float)raw_code;
						bu->material[1] = params[0];
						bu->material[2] = params[1];
						bu->material[3] = params[2];
						bu->material[4] = params[3];
						bu->material[5] = params[4];
						bu->material[6] = params[5];
						bu->material[7] = params[6];
						bdraw.constants = bdraw.uniforms;
						bdraw.textures[0] = vkstream_s->textures[0];
						bdraw.textures[1] = vkstream_s->textures[0];
						memset(&bdyn, 0, sizeof(bdyn));
						bdyn.viewport[2] = bdyn.scissor[2] = (int32_t)bw;
						bdyn.viewport[3] = bdyn.scissor[3] = (int32_t)bh;
						bdyn.depth_range[1] = 1.0f;
						bdraw.dynamic = &bdyn;
						bdraw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
						bdraw.count = 3;
						bdraw.kind[0] = 0xfa;
						bdraw.kind[1] = 'P';
						xgpu_vulkan_set_target_views(baked_img, NULL, 0, 1);
						xgpu_vulkan_draw(&bdraw);
						xgpu_vulkan_image_make_levels(baked_img, 1);
						vkstream_s->bound_mode = 0;
						vkstream_targets_bind();
						if (vkstream_sky.planet_cache[slot].baked)
							xgpu_vulkan_image_destroy(vkstream_sky.planet_cache[slot].baked);
						vkstream_sky.planet_cache[slot].code_key = code_key;
						vkstream_sky.planet_cache[slot].src_image = vkstream_s->textures[0].image;
						memcpy(vkstream_sky.planet_cache[slot].params, params, sizeof(params));
						vkstream_sky.planet_cache[slot].baked = baked_img;
						vkstream_sky.planet_cache[slot].used_frame = vkstream_sky.frame;
						sky_planet_baked = baked_img;
						if (!vkstream_sky.planet_sampler)
						{
							struct xgpu_vulkan_sampler_description sdesc;
							memset(&sdesc, 0, sizeof(sdesc));
							sdesc.minify = sdesc.magnify = XGPU_VULKAN_FILTER_LINEAR;
							sdesc.mip = XGPU_VULKAN_MIP_LINEAR;
							sdesc.address[0] = sdesc.address[1] = sdesc.address[2] = XGPU_VULKAN_ADDRESS_WRAP;
							sdesc.anisotropy = 8;
							vkstream_sky.planet_sampler = xgpu_vulkan_sampler(&sdesc);
						}
					}
					else
					{
						xgpu_vulkan_image_destroy(baked_img);
					}
				}
			}
		}
	}
	/* (display.temporal_aa: a window's objects, into the motion too; those
	that write it with their variant's shaders, the rest through it.
	Sky planets draw in render_sky before motion.objects with depth_write = 0,
	sharing sky_planet.frag's single color output with sky_capture(), so
	lt2_motion_resolve.frag reprojects them at far-plane depth identically to
	the surrounding sky dome.) */
	motion_drawn = !vkstream_decal->drawing && vkstream_draw_motion_drawn();
	motion_writes = !sky_planet && motion_drawn && vkstream_motion_writer(vkstream_s->definition) && vkstream_motion_tables();
	if (vkstream_motion.drawn_dirty && !motion_writes && !vkstream_motion.prepare_variant)
		motion_drawn = 0;
	pt_linear_mode = pt_linear_mode_for_draw(sky_planet);
	use_pt_linear_table = !vkstream_decal->drawing && !vkstream_glass.drawing && !vkstream_material->check_drawing &&
		!vkstream_material->drawing && !vkstream_prepass.drawing && !sky_planet && !motion_writes &&
		pt_linear_mode != XGPU_SPIRV_LINEAR_NONE && vkstream_pt_linear_tables();
	entry = vkstream_decal->drawing ? vkstream_decal->drawing : vkstream_glass.drawing ? vkstream_glass.drawing : vkstream_material->check_drawing ? vkstream_material->check_drawing :
		vkstream_material->drawing ? vkstream_material->drawing :
		vkstream_prepass.drawing ? vkstream_prepass.drawing :
		sky_planet ? &vkstream_sky.planet_entries[vkstream_s->pipeline_id] :
		motion_writes ? &vkstream_motion.entries[vkstream_s->pipeline_id] :
		use_pt_linear_table ? &vkstream_pt_linear.entries[vkstream_s->pipeline_id] :
		&vkstream_s->pipelines[vkstream_s->pipeline_id];
	vkstream_variant_current(&vkstream_s->definition->key, &variant);
	variant.integer_attributes = vkstream_s->definition->key.immediate ? 0 : input->integers;
	variant.linear_target = pt_linear_mode;
	/* (the material check's classic: the classic renderer's shaders) */
	if (vkstream_material->check_drawing)
		variant.light_transport = 0;
	if (apart && pt_linear_mode == XGPU_SPIRV_LINEAR_NONE &&
		(entry->state != XGPU_STREAM_PIPELINE_MADE || memcmp(&entry->variant, &variant, sizeof(variant)) ||
		(motion_writes && memcmp(&vkstream_motion.definitions[vkstream_s->pipeline_id], vkstream_s->definition, sizeof(*vkstream_s->definition)))))
		return 0;
	if (motion_writes && memcmp(&vkstream_motion.definitions[vkstream_s->pipeline_id], vkstream_s->definition, sizeof(*vkstream_s->definition)))
	{
		vkstream_motion.definitions[vkstream_s->pipeline_id] = *vkstream_s->definition;
		memset(entry, 0, sizeof(*entry));
	}
	if (use_pt_linear_table && memcmp(&vkstream_pt_linear.definitions[vkstream_s->pipeline_id], vkstream_s->definition, sizeof(*vkstream_s->definition)))
	{
		vkstream_pt_linear.definitions[vkstream_s->pipeline_id] = *vkstream_s->definition;
		memset(entry, 0, sizeof(*entry));
	}
	vkstream_motion.making = motion_writes;
	made = vkstream_pipeline_shaders(entry, vkstream_s->definition, &variant);
	vkstream_motion.making = 0;
	if (!made)
		return 1;
	/* (a writer's, or a twin's writing its motion into the guides: the
	frame before's registers too) */
	previous_constants = motion_writes || (vkstream_prepass.drawing && vkstream_prepass.motion_drawing) || vkstream_material->drawing;
	/* (the material pass's: lt/material_draw.frag for its pixels; F8 #8 sky planets: lt/sky_planet.frag;
	procedural path-traced wet blood puddles: lt/decal_blood.frag) */
	if (vkstream_material->drawing)
		entry->pixel_shader = vkstream_material->fragment_drawn;
	else if (vkstream_decal->blood_drawing)
		entry->pixel_shader = vkstream_decal->blood_fragment;
	else if (sky_planet)
		entry->pixel_shader = sky_planet_baked ? vkstream_sky.planet_sample_fragment : vkstream_sky.planet_fragment;
	pipeline.vertex_shader = entry->vertex_shader;
	pipeline.pixel_shader = entry->pixel_shader;
	pipeline.primitive_class = primitive_class(input->primitive);
	memset(&draw, 0, sizeof(draw));
	{
		uint16_t inputs_mask = entry->inputs;

		for (index = 0; index < 16; index++)
		{
			const struct xgpu_vulkan_attribute *attribute = &input->attributes[index];

			if (!(inputs_mask & (1u << index)))
				continue;
			if (attribute->format != VK_FORMAT_UNDEFINED)
			{
				pipeline.attributes[index] = *attribute;
				pipeline.strides[attribute->binding] = input->strides[attribute->binding];
				draw.bindings |= 1u << attribute->binding;
			}
			else
			{
				/* (the input's value, every vertex the same: a NORMPACKED3
				input's, its value's bits) */
				pipeline.attributes[index].format = (vkstream_s->definition->key.packed_attributes & (1u << index)) &&
					!vkstream_s->definition->key.immediate ? VK_FORMAT_R32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT;
				pipeline.attributes[index].binding = XGPU_VULKAN_BINDING_CONSTANT;
				pipeline.attributes[index].offset = (uint16_t)(index * 16);
				pipeline.strides[XGPU_VULKAN_BINDING_CONSTANT] = 0;
				draw.bindings |= 1u << XGPU_VULKAN_BINDING_CONSTANT;
			}
		}
	}
	/* (a binding the pipeline reads that has no stream: not drawn) */
	for (index = 0; index < 16; index++)
	{
		if ((draw.bindings & (1u << index)) && !(input->present & (1u << index)))
			return 1;
	}
	pipeline.view_mask = vkstream_s->views > 1 ? (uint8_t)((1u << vkstream_s->views) - 1) : 0;
	if (vkstream_target_image(vkstream_s->color))
		pipeline.color_format = xgpu_vulkan_image_description(vkstream_target_image(vkstream_s->color))->format;
	/* (the sky's faces: one view, one sample, the window's format) */
	if (vkstream_sky.capturing)
	{
		pipeline.view_mask = 0;
		pipeline.samples = 1;
		if (xgpu_vulkan_lt_sky_atmo_active())
			pipeline.sky_layer_alpha = 1;
	}
	if ((vkstream_sky.deferred && vkstream_sky.layer_target && !vkstream_sky.capturing) || vkstream_sky.layer_preparing)
	{
		pipeline.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
		pipeline.view_mask = 0;
		pipeline.samples = 1;
		pipeline.sky_layer_alpha = 1;
	}
	/* (display.hdr: the target's half floats read where it is drawn) */
	pipeline.color_read = pipeline.color_format == XGPU_VULKAN_FORMAT_RGBA16F && vkstream_s->capabilities.color_read &&
		XGPU_HDR_SHADER_BLENDS(vkstream_s->definition->key.pixel.hdr);
	pipeline.color_store = pipeline.color_read && entry->interlocked;
	/* pipeline_build_cached() ignores sky_layer_alpha whenever color_read is set;
	 * keep the pipeline key canonical so HDR shader-blended sky draws (e.g. hdr 0x811)
	 * never miss map preparation when physical sky atmosphere activates on frame 1. */
	if (pipeline.color_read)
		pipeline.sky_layer_alpha = 0;
	/* Layer 3 Phase 1: linearize 2x double-multiply (DST_COLOR / SRC_COLOR) via
	 * src = pow(2*c, 2.2) with hardware blend ZERO / SRC_COLOR -> dst * pow(2*c, 2.2). */
	if (pt_linear_mode == XGPU_SPIRV_LINEAR_DOUBLE_MUL && !pipeline.color_read && pipeline.blend &&
		pipeline.blend_operation == XGPU_BLEND_ADD &&
		pipeline.blend_source == XGPU_BLEND_DESTINATION_COLOR &&
		pipeline.blend_destination == XGPU_BLEND_SOURCE_COLOR)
	{
		pipeline.blend_source = XGPU_BLEND_ZERO;
		pipeline.blend_destination = XGPU_BLEND_SOURCE_COLOR;
	}
	if (sky_planet)
	{
		pipeline.color_read = pipeline.color_store = 0;
		/* (Never write finite sky-quad depth into the world depth buffer so
		lt2_motion_resolve.frag always reprojects planets at far-plane sky depth) */
		if (!vkstream_sky.capturing)
			pipeline.depth_write = 0;
	}
	/* Wave 15A: Hardware Early-Z sky drawn after opaque prepass depth with
	depth_range = {1, 1} and EQUAL depth test against cleared far plane. */
	if (vkstream_sky.early_z && !vkstream_sky.capturing)
	{
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
		pipeline.depth_test = 1;
		pipeline.depth_write = 0;
		pipeline.depth_function = XGPU_COMPARE_EQUAL;
	}
	/* (a twin in the pre-pass: into its inputs, one sample, nothing blended) */
	if (vkstream_prepass.drawing)
	{
		pipeline.color_format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
		pipeline.color_read = pipeline.color_store = 0;
		pipeline.blend = 0;
		pipeline.color_mask = 15;
		pipeline.samples = 1;
		pipeline.view_mask = 0;
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
	}
	/* (the material pass's: into the material's three targets, one sample,
	nothing blended, over the pre-pass's depth, equal, unwritten) */
	if (vkstream_material->drawing)
	{
		pipeline.color_format = vkstream_material_diffuse_format();
		pipeline.color_read = pipeline.color_store = 0;
		pipeline.blend = 0;
		pipeline.color_mask = 15;
		pipeline.samples = 1;
		pipeline.view_mask = 0;
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
		pipeline.depth_test = 1;
		/* (in the twins' place: the depth written as the twin writes it, its
		stencil the draw's own (the first-person weapon's mark); checking,
		over the twins' depth, equal) */
		if (vkstream_material->replaces)
		{
			pipeline.depth_function = vkstream_material->depth_function;
			pipeline.depth_write = vkstream_material->depth_write;
		}
		else
		{
			/* (checking, after its twin drew: where its twin wrote, as near or
			nearer: an occluder's strictly nearer test as near too) */
			pipeline.depth_function = vkstream_material->depth_function == XGPU_COMPARE_LESS ? XGPU_COMPARE_LESS_EQUAL :
				vkstream_material->depth_function;
			pipeline.depth_write = 0;
			pipeline.stencil_test = 0;
		}
		{
			int fog_needed = vkstream_material_fog_needed();

			/* (an occluder's guides unwritten, as its twin's; when fog MRT is bound
			under PT, BSP draws leave the unused 6th RGBA16F attachment unwritten via
			colorWriteMask = 0 while model draws keep writing it for ui.map's
			no-lattice model_still_light) */
			pipeline.extra_unwritten = ((unsigned)vkstream_material->flags & MATERIAL_FLAG_OCCLUDER) ? 1u << 2 : 0;
			if (fog_needed && !vkstream_material->is_model && xgpu_vulkan_pt_on() && !(vkstream_material->check > 0) && vkstream_pt_fast_path_on())
				pipeline.extra_unwritten |= 1u << 3;
			pipeline.motion_format = vkstream_material_specular_format();
			pipeline.motion_mask = 15;
			memset(pipeline.extra_formats, 0, sizeof(pipeline.extra_formats));
			pipeline.extra_formats[0] = vkstream_material_emission_format();
			/* (the light pass's inputs and guides) */
			pipeline.extra_formats[1] = XGPU_VULKAN_FORMAT_RGBA32_UINT;
			pipeline.extra_formats[2] = XGPU_VULKAN_FORMAT_RGBA32_UINT;
			/* (a model's fog: the compose's; omitted in PT gameplay so colorAttachmentCount shrinks from 6 to 5) */
			if (fog_needed)
				pipeline.extra_formats[3] = XGPU_VULKAN_FORMAT_RGBA16F;
			/* (HALO_LT_MATERIAL_CHECK: the evaluation's T and M too, and the
			pixel's class) */
			if (vkstream_material->check > 0)
			{
				pipeline.extra_formats[4] = XGPU_VULKAN_FORMAT_RGBA16F;
				pipeline.extra_formats[5] = XGPU_VULKAN_FORMAT_RGBA16F;
			}
		}
	}
	/* (a deferred decal: into the material pass's targets by its blend
	mode's, one sample, over the window's depth as the decal tests it:
	decal_draw) */
	else if (vkstream_decal->drawing)
		vkstream_decal_pipeline(&pipeline);
	/* (HALO_LT_MATERIAL_CHECK: the game's own texture pass, its pixel
	shader's colour and alpha, unblended, over the same depth, equal) */
	else if (vkstream_material->check_drawing)
	{
		pipeline.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
		pipeline.color_read = pipeline.color_store = 0;
		pipeline.blend = 0;
		pipeline.color_mask = 15;
		pipeline.samples = 1;
		pipeline.view_mask = 0;
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
		pipeline.depth_test = 1;
		pipeline.depth_function = XGPU_COMPARE_EQUAL;
		pipeline.depth_write = 0;
		pipeline.stencil_test = 0;
		pipeline.motion_format = 0;
		pipeline.motion_mask = 0;
	}
	/* (forward glass's layer: its words, unblended, over the window's depth
	as the draw tests it, nothing written but the layer: glass_trace) */
	else if (vkstream_glass.drawing)
	{
		pipeline.color_format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
		pipeline.color_read = pipeline.color_store = 0;
		pipeline.blend = 0;
		pipeline.color_mask = 15;
		pipeline.depth_write = 0;
		pipeline.stencil_write_mask = 0;
		pipeline.motion_format = 0;
		pipeline.motion_mask = 0;
	}
	/* (the water's refraction: its colour the bent screen's, unblended, in
	the game's own blend's place, which keeps the screen: refraction_textures) */
	else if (!vkstream_prepass.drawing && refraction_drawn(entry))
	{
		pipeline.blend = 0;
		pipeline.color_read = pipeline.color_store = 0;
	}
	/* (the ray-traced lighting: a twin's guides, its second attachment, xgpu_spirv.h's
	C1; an occluder's attachment unwritten) */
	else if (vkstream_prepass.drawing && xgpu_vulkan_lt_mode() && vkstream_prepass.guides)
	{
		pipeline.motion_format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
		pipeline.motion_mask = (vkstream_s->definition->pixel_program.ambient_occlusion & 0x10u) ? 15 : 0;
	}
	/* (display.temporal_aa: the motion's attachment, written or not) */
	else if (motion_drawn)
	{
		pipeline.motion_format = XGPU_VULKAN_FORMAT_RGBA32F;
		pipeline.motion_mask = motion_writes ? 15 : 0;
	}
#ifdef HALO_VR
	pipeline.depth_clamp = host_vulkan_vr_sky() != 0;
#endif
	/* (a flat screen's soft effect where the game tests no stencil: drawn
	apart over the world's pixels and the first-person weapon's, by the
	stencil's first bit, its reference the draws' own; "the first-person
	weapon's depth" above) */
	/* (M3: a model's draw the compose lit, without its colour: compose_model) */
	if (vkstream_material->masking)
	{
		pipeline.color_mask = 0;
		pipeline.blend = 0;
		pipeline.color_read = pipeline.color_store = 0;
	}
	split = !vkstream_prepass.drawing && entry->effect && vkstream_s->definition->key.views == XGPU_MULTIVIEW_NONE &&
		!pipeline.stencil_test && pipeline.depth_format == XGPU_VULKAN_FORMAT_D24S8;
	if (split)
	{
		pipeline.stencil_test = 1;
		pipeline.stencil_function = XGPU_COMPARE_EQUAL;
		pipeline.stencil_fail = pipeline.stencil_depth_fail = pipeline.stencil_pass = XGPU_STENCIL_KEEP;
		pipeline.stencil_read_mask = 1;
		pipeline.stencil_write_mask = 0;
	}
	first_person = split && first_person_drawn();
	draw_writes_depth = (pipeline.depth_test && pipeline.depth_write) ||
		(pipeline.stencil_test && pipeline.stencil_write_mask &&
		(pipeline.stencil_fail != XGPU_STENCIL_KEEP || pipeline.stencil_depth_fail != XGPU_STENCIL_KEEP ||
		pipeline.stencil_pass != XGPU_STENCIL_KEEP));
	{
		uint64_t before = xgpu_vulkan_pipeline_count();
		uint64_t vertex_program = vkstream_s->definition->key.vertex_program[0] |
			((uint64_t)vkstream_s->definition->key.vertex_program[1] << 32);

		if (vkstream_s->preparing)
		{
			(void)xgpu_vulkan_pipeline_prepare(&pipeline);
			/* Physical sky atmosphere activates on frame 1 (after map preparation),
			 * toggling sky_layer_alpha on sky_capture and sky layer passes; prepare
			 * the alternate sky_layer_alpha state upfront for zero frame-1 misses. */
			if (!pipeline.color_read && xgpu_vulkan_lt_mode() &&
				(vkstream_sky.capturing || vkstream_sky.category == SKY_CATEGORY ||
				vkstream_sky.category == SKY_LIGHT_CATEGORY))
			{
				struct xgpu_vulkan_pipeline_description atmo_pipe = pipeline;

				atmo_pipe.sky_layer_alpha = (uint8_t)(!pipeline.sky_layer_alpha);
				(void)xgpu_vulkan_pipeline_prepare(&atmo_pipe);
			}
			if (sky_planet && vkstream_sky.planet_sample_fragment && pipeline.pixel_shader != vkstream_sky.planet_sample_fragment)
			{
				struct xgpu_vulkan_pipeline_description sample_pipe = pipeline;

				sample_pipe.pixel_shader = vkstream_sky.planet_sample_fragment;
				(void)xgpu_vulkan_pipeline_prepare(&sample_pipe);
			}
		}
		else if (vkstream_s->world_now || frames_fixed() || sky_planet || vkstream_sky.early_z || vkstream_decal->blood_drawing)
			draw.pipeline = xgpu_vulkan_pipeline(&pipeline);
		else if (apart)
			draw.pipeline = xgpu_vulkan_pipeline_ready(&pipeline);
		else if (vkstream_s->prepared)
			draw.pipeline = xgpu_vulkan_pipeline_ready(&pipeline);
		else
			draw.pipeline = xgpu_vulkan_pipeline(&pipeline);
		if (xgpu_vulkan_pipeline_count() != before)
			pipeline_description_trace(&pipeline, vertex_program, &variant);
		/* (a world pipeline or a twin made apart too: its stand-in drawn,
		or nothing, until it is made, but missed all the same) */
		if (!vkstream_s->preparing && vkstream_s->prepared && xgpu_vulkan_pipeline_count() != before &&
			!(vkstream_s->pt_lean_prepared && !vkstream_pt_primary_wanted()))
			pipeline_missed(&pipeline, vertex_program);
		if (apart && !vkstream_s->preparing && !draw.pipeline)
			return 0;
	}
	if (vkstream_s->preparing)
	{
		if (vkstream_pt_linear.prepare_variant)
			return 1;
		/* Preparation needs the pipeline and resident textures. Transient
		vertex and uniform uploads cannot survive until play, and drawing
		the enumeration does not make either resource more ready. */
		traced = preparation_start();
		vkstream_textures_bind();
		/* (an effect's bitmap's thickness asked for now, as the map is
		prepared, not as it is first drawn in play: stream_prepared waits
		for it) */
		if (entry->effect)
			(void)xgpu_vulkan_textures_thickness(&vkstream_s->stages[0].stage);
		preparation_end(0, traced);
		return 1;
	}
	if (!vkstream_s->preparing && !vkstream_prepass.drawing && refraction_drawn(entry) &&
		xgpu_vulkan_pt_on() && xgpu_vulkan_lt2_water_under_on())
		return 1;
	if (!draw.pipeline)
		return 1;
	if (!vkstream_prepass.active && !vkstream_prepass.drawing && !vkstream_sky.capturing && !vkstream_decal->drawing && !vkstream_glass.drawing &&
		pipeline.depth_test && pipeline.depth_write && !entry->effect_tests_depth)
		vkstream_prepass_motion_depth_snapshot();
	if (motion_writes && vkstream_motion.drawn_dirty && !vkstream_motion_drawn_flush())
		return 1;
	draw.topology = primitive_topology(input->primitive);
	draw.count = input->count;
	draw.vertex_offset = input->vertex_offset;
	/* everything the draw reads of the ring in the same submission: an
	upload that submits the recording to make room begins them again */
	for (attempt = 0; attempt < 3; attempt++)
	{
		uint64_t serial;

		traced = preparation_start();
		vkstream_textures_bind();
		if (!vkstream_s->preparing && vkstream_material->drawing && vkstream_material->is_model && xgpu_vulkan_pt_on() &&
			!((unsigned)vkstream_material->flags & (MATERIAL_FLAG_NORMAL_MAP | MATERIAL_FLAG_ORM_MAP)) &&
			vkstream_s->uniforms.material[0] >= 0.5f && vkstream_s->textures[0].image)
		{
			uint32_t synth_mat_idx = (uint32_t)(vkstream_s->uniforms.material[0] + 0.5f) - 1u;
			struct xgpu_surface_synth_mesh synth_mesh;
			struct xgpu_surface_synth_result synth_res;

			memset(&synth_mesh, 0, sizeof(synth_mesh));
			if ((input->present & 1u) && input->strides[0] > 0 &&
				(input->primitive == _primitive_triangles || input->primitive == _primitive_triangle_strip) &&
				input->attributes[0].format != VK_FORMAT_UNDEFINED && input->attributes[0].binding == 0 &&
				input->attributes[4].format != VK_FORMAT_UNDEFINED && input->attributes[4].binding == 0 &&
				(input->sources[0].segment != NULL || input->sources[0].data != NULL))
			{
				synth_mesh.vertex_buffer = input->sources[0].segment;
				synth_mesh.vertex_data = input->sources[0].data;
				synth_mesh.vertex_offset_bytes = input->sources[0].segment ? input->sources[0].offset : 0u;
				synth_mesh.vertex_limit_bytes = input->sources[0].segment ? MIRROR_SEGMENT_SIZE : input->sources[0].bytes;
				synth_mesh.vertex_stride = input->strides[0];
				synth_mesh.pos_format = input->attributes[0].format;
				synth_mesh.pos_offset = input->attributes[0].offset;
				synth_mesh.uv_format = input->attributes[4].format;
				synth_mesh.uv_offset = input->attributes[4].offset;
				synth_mesh.index_buffer = input->index_buffer;
				synth_mesh.indices = input->indices;
				synth_mesh.index_offset_bytes = input->index_offset;
				synth_mesh.index_count = input->count;
				synth_mesh.primitive = (input->primitive == _primitive_triangle_strip) ?
					XGPU_SURFACE_SYNTH_PRIM_TRI_STRIP : XGPU_SURFACE_SYNTH_PRIM_TRI_LIST;
				synth_mesh.vertex_offset = input->vertex_offset;
				memcpy(synth_mesh.uv_u, vkstream_s->constants[XGPU_VERTEX_CONSTANT_BIAS - 83], sizeof(synth_mesh.uv_u));
				memcpy(synth_mesh.uv_v, vkstream_s->constants[XGPU_VERTEX_CONSTANT_BIAS - 82], sizeof(synth_mesh.uv_v));
				synth_mesh.valid = 1;
			}
			{
				uint32_t w4_draw_code = 0u;
				int w4_status = xgpu_vulkan_surface_synth_resolve_wave4_weapon(synth_mat_idx, &synth_res, &w4_draw_code);

				if (w4_status > 0)
				{
					vkstream_material->bump = synth_res.normal_map;
					vkstream_material->illumination = synth_res.orm_map;
					vkstream_material->synth_sampler = synth_res.sampler;
					vkstream_material->flags = (float)((((unsigned)vkstream_material->flags) & ~(127u << 13u)) |
						MATERIAL_FLAG_NORMAL_MAP | MATERIAL_FLAG_ORM_MAP |
						MATERIAL_FLAG_PER_PIXEL | MATERIAL_FLAG_SYNTH_PBR |
						((w4_draw_code & 127u) << 13u));
					vkstream_material->relief[0] = 0.0f;
					vkstream_material->relief[1] = 0.0f;
					vkstream_material->relief[2] = xgpu_vulkan_lt2_material_emission_scale(synth_mat_idx);
				}
				else if (w4_status == 0 &&
					xgpu_vulkan_lt2_material_scenery(synth_mat_idx, NULL) != XGPU_SCENERY_FAMILY_ROCK &&
					xgpu_vulkan_surface_synth_resolve(xgpu_vulkan_lt2_material_name(synth_mat_idx),
					&vkstream_s->textures[0], &vkstream_s->textures[1], &vkstream_s->textures[2],
					&synth_mesh, surface_synth_before_bake, &synth_res))
				{
					if (synth_res.baked_now)
					{
						vkstream_material->bound = 0;
						vkstream_material_bind(1);
					}
					if (synth_res.norm_slot && synth_res.orm_slot)
						xgpu_vulkan_lt2_materials_attach_synth(synth_mat_idx,
							synth_res.norm_slot, synth_res.orm_slot);
					vkstream_material->bump = synth_res.normal_map;
					vkstream_material->illumination = synth_res.orm_map;
					vkstream_material->synth_sampler = synth_res.sampler;
					vkstream_material->flags = (float)((((unsigned)vkstream_material->flags) & ~(31u << 13u)) |
						MATERIAL_FLAG_NORMAL_MAP | MATERIAL_FLAG_ORM_MAP |
						MATERIAL_FLAG_PER_PIXEL | MATERIAL_FLAG_SYNTH_PBR);
					vkstream_material->relief[0] = vkstream_material->relief[1] = vkstream_material->relief[2] = 0.0f;
				}
			}
		}
		if (entry->effect)
			draw.reads_depth = (uint8_t)vkstream_effect_textures(effect_draw_textures, draw_writes_depth);
		else if (refraction_drawn(entry))
		{
			int refraction_reads = 0;

			if (!vkstream_refraction_textures(effect_draw_textures, draw_writes_depth, &refraction_reads))
			{
				preparation_end(0, traced);
				return 1;
			}
			draw.reads_depth = (uint8_t)refraction_reads;
		}
		preparation_end(0, traced);
		serial = xgpu_vulkan_serial();
		traced = preparation_start();
		if (!uniforms_update(entry, !previous_constants) || (first_person && !effect_first_person_uniforms()))
		{
			preparation_end(1, traced);
			continue;
		}
		preparation_end(1, traced);
		traced = preparation_start();
		for (index = 0; index < 16; index++)
		{
			if ((draw.bindings & (1u << index)) && !source_range(&input->sources[index], &draw.vertices[index]))
			{
				preparation_end(2, traced);
				return 1;
			}
		}
		if (draw.bindings & (1u << XGPU_VULKAN_BINDING_CONSTANT))
		{
			void *to = vkstream_stream_upload(16 * 16, 16, &draw.vertices[XGPU_VULKAN_BINDING_CONSTANT]);

			if (!to)
			{
				preparation_end(2, traced);
				return 1;
			}
			memcpy(to, input->values, 16 * 16);
		}
		if (!indices_upload(input, &draw))
		{
			preparation_end(2, traced);
			return 1;
		}
		/* (display.temporal_aa: a writer's registers, this frame's and the
		frame before's, 384: its own upload, never the others') */
		if (previous_constants)
		{
			if (!constants_both_update(entry, serial))
			{
				preparation_end(2, traced);
				return 1;
			}
			previous_range = vkstream_s->constants_both_range;
		}
		preparation_end(2, traced);
		if (serial == xgpu_vulkan_serial())
			break;
	}
	if (attempt == 3)
		return 1;
	memcpy(draw.textures, vkstream_s->textures, sizeof(draw.textures));
	if (sky_planet && sky_planet_baked)
	{
		draw.textures[0].image = sky_planet_baked;
		draw.textures[0].kind = XGPU_VULKAN_IMAGE_2D;
		if (vkstream_sky.planet_sampler)
			draw.textures[0].sampler = vkstream_sky.planet_sampler;
	}
	/* (a structure's material draw: its bump map at the normal map's
	binding, by its base map's sampler) */
	/* (HALO_LT_MATERIAL_CHECK's classic S: the lightmap pass's lightmap, its
	stage 2, black: material_illumination_check) */
	if (vkstream_material->check_drawing && vkstream_material->check_black && vkstream_material->black)
		draw.textures[2].image = vkstream_material->black;
	if (vkstream_material->drawing && vkstream_material->bump)
	{
		struct xgpu_stream_sampler bump_s = vkstream_s->stages[0].stage.sampler;

		/* Decouple BSP bump-map sampling from diffuse albedo's DLSS/FSR negative MIP
		 * LOD bias (-1.58..-2.0): sampling 2001 bump maps 3-4x past Nyquist causes
		 * severe grazing moire/glitter in GGX & DLSS-RR and defeats mipmap Toksvig. */
		if (bump_s.lod_bias < 0.0f)
			bump_s.lod_bias = 0.0f;
		draw.textures[XGPU_SPIRV_BINDING_NORMAL_MAP].image = vkstream_material->bump;
		draw.textures[XGPU_SPIRV_BINDING_NORMAL_MAP].kind = XGPU_VULKAN_IMAGE_2D;
		draw.textures[XGPU_SPIRV_BINDING_NORMAL_MAP].sampler = vkstream_material->synth_sampler ?
			vkstream_material->synth_sampler : vkstream_sampler_get(&bump_s, vkstream_border_axes(&bump_s));
	}
	if (vkstream_material->drawing && vkstream_material->illumination)
	{
		struct xgpu_stream_sampler orm_s = vkstream_s->stages[0].stage.sampler;

		draw.textures[XGPU_SPIRV_BINDING_ORM_MAP].image = vkstream_material->illumination;
		draw.textures[XGPU_SPIRV_BINDING_ORM_MAP].kind = XGPU_VULKAN_IMAGE_2D;
		if (vkstream_material->synth_sampler)
		{
			/* Synthesized PBR ORM maps carry micro-roughness/AO/albedo-mod detail:
			 * follow the upscaler's negative MIP LOD bias (gently clamped to [-0.65, 0.0]
			 * with 8x aniso) while NORMAL_MAP stays pinned at lod_bias = 0.0 to prevent
			 * grazing GGX moire and preserve Toksvig mipmap filtering. */
			orm_s.minify = _filter_anisotropic;
			orm_s.magnify = _filter_linear;
			orm_s.mip = _filter_linear;
			orm_s.anisotropy = 8;
			orm_s.address[0] = XGPU_VULKAN_ADDRESS_WRAP;
			orm_s.address[1] = XGPU_VULKAN_ADDRESS_WRAP;
			orm_s.address[2] = XGPU_VULKAN_ADDRESS_WRAP;
			orm_s.first_level = 0;
			if (orm_s.lod_bias < -0.65f)
				orm_s.lod_bias = -0.65f;
			else if (orm_s.lod_bias > 0.0f)
				orm_s.lod_bias = 0.0f;
			draw.textures[XGPU_SPIRV_BINDING_ORM_MAP].sampler = vkstream_sampler_get(&orm_s, 0u);
		}
		else if (vkstream_material->illumination_point)
		{
			orm_s.minify = orm_s.magnify = orm_s.mip = _filter_point;
			draw.textures[XGPU_SPIRV_BINDING_ORM_MAP].sampler = vkstream_sampler_get(&orm_s, vkstream_border_axes(&orm_s));
		}
		else
		{
			draw.textures[XGPU_SPIRV_BINDING_ORM_MAP].sampler = draw.textures[0].sampler;
		}
	}
	draw.constants = previous_constants ? previous_range : vkstream_s->constants_range;
	draw.uniforms = vkstream_s->uniforms_range;
	draw.dynamic = &vkstream_s->dynamic;
	if (vkstream_sky.early_z && !vkstream_sky.capturing)
	{
		sky_dynamic = vkstream_s->dynamic;
		sky_dynamic.depth_range[0] = 1.0f;
		sky_dynamic.depth_range[1] = 1.0f;
		draw.dynamic = &sky_dynamic;
	}
	draw.dynamic_lights = vkstream_s->definition->pixel_program.dynamic_lights != 0 || entry->lt_light;
	/* (the light grid's transparents: only draws whose compiled fragment shader
	actually samples lt_grid_light() -- never deferred decals, prepass/material/
	glass-layer/sky draws, or unlit alpha blends with entry->lt_light == 0;
	checking: HALO_LT_GRID_LOG=1) */
	if (entry->lt_light && !vkstream_prepass.drawing && !vkstream_material->drawing &&
		!vkstream_material->masking && !vkstream_material->check_drawing &&
		!vkstream_decal->drawing && !vkstream_glass.drawing &&
		!sky_planet && !vkstream_sky.capturing &&
		!(vkstream_s->definition->pixel_program.ambient_occlusion & XGPU_AMBIENT_OCCLUSION_WORLD_INPUTS) &&
		!(XGPU_HDR_IS_SELF_ILLUMINATED(vkstream_s->definition->pixel_program.hdr) &&
			!vkstream_s->definition->pixel_program.source_blend))
	{
		xgpu_vulkan_lt2_lights_air_mark_used();
		if (vkstream_debug_switch("HALO_LT_GRID_LOG", &debug_grid_log))
		{
			static uint8_t *said;
			static int count;

			if ((said || (said = calloc(XGPU_STREAM_PIPELINES, 1))) && vkstream_s->pipeline_id < XGPU_STREAM_PIPELINES &&
				!said[vkstream_s->pipeline_id])
			{
				said[vkstream_s->pipeline_id] = 1;
				host_logf(HOST_LOG_WARN, "vulkan: light grid: pipeline %u lit by it (%d so far; blend %u, hdr %x)",
					(unsigned)vkstream_s->pipeline_id, ++count, (unsigned)vkstream_s->definition->key.blend,
					(unsigned)vkstream_s->definition->pixel_program.hdr);
			}
		}
	}
	draw.ambient_occlusion = vkstream_s->definition->pixel_program.ambient_occlusion != 0;
	/* (display.rt_reflections: the ray-traced scene, built for the frame
	before its first draw that traces it, and its hit set: the occlusion's
	sets) */
	if (entry->rt_reflection)
	{
		/* (with the light-transport pass on, the scene its pass built this
		frame, not built again: below) */
		if (!xgpu_vulkan_lt_mode())
		{
			vkstream_coalesced_draw_flush();
			(void)xgpu_vulkan_rt_build();
		}
		draw.ambient_occlusion = 1;
	}
	/* (the light-transport pass on: a draw lit by the dynamic lights reads
	the pass's light table and traces its visibility (the one light model's
	forward receivers, xgpu_spirv.h's XGPU_SPIRV_BINDING_LT_TABLE): the
	occlusion's sets and the hit set, the scene as the pass built it this
	frame (not built again here: a build between the pass and the surfaces
	finds the hits' textures again, which moved the reflections' hits
	between a held frame's plays)) */
	if (draw.dynamic_lights && xgpu_vulkan_lt_mode())
		draw.ambient_occlusion = 1;
	/* (the volumetric fog in its fog register's place: the light grid, the
	occlusion's sets) */
	if (entry->lt_fog)
		draw.ambient_occlusion = 1;
	/* (the material pass's: the hit set, its materials' records and maps) */
	if (vkstream_material->drawing)
		draw.ambient_occlusion = 1;
	draw.reads_color = pipeline.color_read;
	draw.stores_color = pipeline.color_store;
	{
		const struct xgpu_stream_pipeline_key *key = &vkstream_s->definition->key;

		draw.kind[0] = vkstream_s->definition->pixel_program.ambient_occlusion;
		draw.kind[1] = key->lighting;
		draw.kind[2] = vkstream_s->definition->pixel_program.per_pixel_lighting;
		draw.kind[3] = (uint8_t)(XGPU_VULKAN_DRAW_GAME | (key->depth_write ? 1 : 0) | (key->blend ? 2 : 0) |
			(vkstream_s->definition->pixel_program.dynamic_lights ? 4 : 0));

		draw.writes_depth = (uint8_t)draw_writes_depth;
	}
	if (entry->effect || refraction_drawn(entry))
		memcpy(draw.textures, effect_draw_textures, sizeof(draw.textures));
	/* (a multisampled depth target written: resolved again for the
	effects that sample it; none of the game's targets by the pre-pass) */
	if (!vkstream_prepass.drawing && draw.writes_depth && vkstream_s->samples && vkstream_target_get(vkstream_s->depth) &&
		vkstream_target_get(vkstream_s->depth)->multisampled)
		vkstream_target_get(vkstream_s->depth)->unresolved = 1;
	/* (its depth written: copied again for the draws that sample it) */
	if (!vkstream_prepass.drawing && vkstream_target_get(vkstream_s->depth) && vkstream_s->definition->key.depth_test &&
		vkstream_s->definition->key.depth_write && !entry->effect_tests_depth)
		vkstream_target_get(vkstream_s->depth)->depth_writes++;
	if (!vkstream_prepass.drawing && vkstream_target_get(vkstream_s->color))
	{
		struct stream_target *color_target = vkstream_target_get(vkstream_s->color);

		color_target->written++;
		if (refraction_drawn(entry) && color_target->image == vkstream_refraction.copied_from &&
			vkstream_refraction.copied_serial == xgpu_vulkan_serial() &&
			vkstream_refraction.copied_written + 1u == color_target->written)
			vkstream_refraction.copied_written = color_target->written;
	}
	/* (the weapon's pixels' projection, where they are marked) */
	first_person_latch(&vkstream_s->definition->key);
	traced = preparation_start();
	{
		struct stream_target *depth_target = !vkstream_prepass.drawing ? vkstream_target_get(vkstream_s->depth) : NULL;
		int slope_scale = depth_target && depth_target->depth_upsample_scale > 1.0f &&
			vkstream_s->definition->key.depth_bias;

		if (split || slope_scale)
		{
			split_dynamic = vkstream_s->dynamic;
			if (slope_scale)
				split_dynamic.depth_bias[0] *= depth_target->depth_upsample_scale;
			if (split)
				split_dynamic.stencil_reference = 0;
			draw.dynamic = &split_dynamic;
		}
	}
	if (vkstream_material->drawing)
		vkstream_material->recorded = ((unsigned)vkstream_material->flags & MATERIAL_FLAG_INPUTS) ? 3 : 1;
	if (vkstream_pending_clear.active && !vkstream_s->preparing)
	{
		int hit_c, hit_d;

		if (vkstream_s->bound_mode < 0)
			vkstream_targets_bind();
		hit_c = vkstream_pending_clear.has_color && vkstream_s->bound_color == vkstream_pending_clear.color_image;
		hit_d = vkstream_pending_clear.has_depth && vkstream_s->bound_depth == vkstream_pending_clear.depth_image;
		if (hit_c || hit_d)
		{
			vkstream_coalesced_draw_flush();
			vkstream_pending_clear_flush(hit_c, hit_d, 1);
		}
	}
	if (!vkstream_prepass.drawing && !vkstream_s->preparing && !vkstream_sky.capturing &&
		!vkstream_decal->drawing && !vkstream_glass.drawing &&
		vkstream_sky.category == TRACED_GLASS_CATEGORY && !draw_writes_depth &&
		vkstream_s->depth && vkstream_s->samples <= 1 && xgpu_vulkan_readonly_depth_active())
		xgpu_vulkan_pass_next_hint(XGPU_VK_HINT_DEPTH_SAMPLE_RO);
	{
		int coalescable = vkstream_draw_coalesce_enabled() && !vkstream_ids_target &&
			!vkstream_s->definition->key.immediate &&
			!refraction_drawn(entry) && !sky_planet &&
			!draw.reads_color && !draw.stores_color &&
			!split && !first_person &&
			draw.topology == XGPU_VULKAN_TOPOLOGY_TRIANGLES &&
			draw.indices.buffer != VK_NULL_HANDLE &&
			draw.first_index == 0 &&
			!(draw.bindings & (1u << XGPU_VULKAN_BINDING_CONSTANT));
		int merged = 0;

		if (coalescable && vkstream_coalesced.active && vkstream_coalesced.serial == xgpu_vulkan_serial() &&
			draw.pipeline == vkstream_coalesced.draw.pipeline &&
			draw.topology == vkstream_coalesced.draw.topology &&
			draw.bindings == vkstream_coalesced.draw.bindings &&
			draw.vertex_offset == vkstream_coalesced.draw.vertex_offset &&
			draw.constants.buffer == vkstream_coalesced.draw.constants.buffer &&
			draw.constants.offset == vkstream_coalesced.draw.constants.offset &&
			draw.uniforms.buffer == vkstream_coalesced.draw.uniforms.buffer &&
			draw.uniforms.offset == vkstream_coalesced.draw.uniforms.offset &&
			draw.indices.buffer == vkstream_coalesced.draw.indices.buffer &&
			draw.indices.offset == vkstream_coalesced.draw.indices.offset + (VkDeviceSize)vkstream_coalesced.draw.count * sizeof(uint16_t) &&
			draw.ambient_occlusion == vkstream_coalesced.draw.ambient_occlusion &&
			draw.dynamic_lights == vkstream_coalesced.draw.dynamic_lights &&
			draw.writes_depth == vkstream_coalesced.draw.writes_depth &&
			draw.reads_depth == vkstream_coalesced.draw.reads_depth &&
			vkstream_coalesced.draw.count <= UINT32_MAX - draw.count &&
			!memcmp(draw.kind, vkstream_coalesced.draw.kind, sizeof(draw.kind)) &&
			!memcmp(draw.dynamic, &vkstream_coalesced.dynamic, sizeof(vkstream_coalesced.dynamic)) &&
			!memcmp(draw.textures, vkstream_coalesced.draw.textures, sizeof(draw.textures)))
		{
			uint32_t mask = draw.bindings & ((1u << XGPU_VULKAN_BINDINGS) - 1u);

			merged = 1;
			for (; mask; mask &= mask - 1u)
			{
				uint32_t b = (uint32_t)__builtin_ctz(mask);

				if (draw.vertices[b].buffer != vkstream_coalesced.draw.vertices[b].buffer ||
					draw.vertices[b].offset != vkstream_coalesced.draw.vertices[b].offset)
				{
					merged = 0;
					break;
				}
			}
		}
		if (merged)
		{
			vkstream_coalesced.draw.count += draw.count;
		}
		else
		{
			vkstream_coalesced_draw_flush();
			if (coalescable)
			{
				vkstream_coalesced.active = 1;
				vkstream_coalesced.serial = xgpu_vulkan_serial();
				vkstream_coalesced.draw = draw;
				vkstream_coalesced.dynamic = *draw.dynamic;
				vkstream_coalesced.draw.dynamic = &vkstream_coalesced.dynamic;
			}
			else
			{
				xgpu_vulkan_draw(&draw);
				if (first_person)
				{
					split_dynamic.stencil_reference = 1;
					draw.uniforms = vkstream_s->first_person_range;
					xgpu_vulkan_draw(&draw);
				}
			}
		}
	}
	preparation_end(3, traced);
	return 1;
}

/* a world pipeline's entry: its own, or (motion_variant) its variant that
writes the window's motion (display.temporal_aa), NULL where there is none */
static struct stream_pipeline *world_entry(uint32_t id, int motion_variant)
{
	if (!motion_variant)
		return &vkstream_s->pipelines[id];
	return vkstream_motion_tables() ? &vkstream_motion.entries[id] : NULL;
}

/* display.ambient_occlusion "world": a world pipeline's shaders to be made
after the load, in this variant, its own or the motion's (once: a draw
waiting finds it waiting, and one whose shaders cannot be made draws its
stand-in) */
void vkstream_world_wait(uint32_t id, const struct variant *variant, int motion_variant)
{
	struct stream_pipeline *entry = world_entry(id, motion_variant);
	uint32_t index;

	if (!entry || entry->state == XGPU_STREAM_PIPELINE_FAILED)
		return;
	/* (its shaders made in this variant, for its definition: its pipeline
	is what is not made yet, on the compilers, missed once as it was asked
	for (pipeline_missed); its stand-in draws until it is. Waited for here,
	each of its draws in each frame of the compile was a miss of its
	shaders again, which world_make_some, finding them made, never made: a
	cold compile of 1.5 s logged 950 of them) */
	if (entry->state == XGPU_STREAM_PIPELINE_MADE && !memcmp(&entry->variant, variant, sizeof(*variant)) &&
		(!motion_variant || (vkstream_s->definitions[id] &&
		!memcmp(&vkstream_motion.definitions[id], vkstream_s->definitions[id], sizeof(vkstream_motion.definitions[id])))))
		return;
	for (index = 0; index < vkstream_s->world_waiting_count; index++)
	{
		if (vkstream_s->world_waiting[index].id == id && vkstream_s->world_waiting[index].motion == motion_variant &&
			!memcmp(&vkstream_s->world_waiting[index].variant, variant, sizeof(*variant)))
		{
			return;
		}
	}
	if (vkstream_s->world_waiting_count == WORLD_WAITING_MOST)
		return;
	/* (its shaders not made as the map was prepared: a miss, as a
	pipeline's) */
	if (vkstream_s->prepared && !vkstream_s->preparing)
		vkstream_shaders_missed(motion_variant ? "a world pipeline's motion" : "a world pipeline's", vkstream_s->definition);
	vkstream_s->world_waiting[vkstream_s->world_waiting_count].id = (uint16_t)id;
	vkstream_s->world_waiting[vkstream_s->world_waiting_count].variant = *variant;
	vkstream_s->world_waiting[vkstream_s->world_waiting_count].motion = (uint8_t)(motion_variant != 0);
	vkstream_s->world_waiting_count++;
}

/* (each frame, never while a map is prepared) a few of the world
pipelines' shaders made; their pipelines are made apart from the draws as
they are next drawn (draw_pipeline) */
void vkstream_world_make_some(void)
{
	uint32_t made = 0;

	while (vkstream_s->world_waiting_count && made < WORLD_MADE_A_FRAME && !vkstream_s->preparing)
	{
		uint32_t id = vkstream_s->world_waiting[0].id;
		struct variant variant = vkstream_s->world_waiting[0].variant;
		int motion_variant = vkstream_s->world_waiting[0].motion;
		struct stream_pipeline *entry = world_entry(id, motion_variant);
		const struct xgpu_stream_pipeline_define *definition = vkstream_s->definitions[id];

		memmove(&vkstream_s->world_waiting[0], &vkstream_s->world_waiting[1],
			(vkstream_s->world_waiting_count - 1) * sizeof(vkstream_s->world_waiting[0]));
		vkstream_s->world_waiting_count--;
		if (!entry || !vkstream_s->stand_ins[id] || !definition)
			continue;
		/* (the motion's variant: as draw_pipeline makes it, again where its
		pipeline's definition is another) */
		if (motion_variant && memcmp(&vkstream_motion.definitions[id], definition, sizeof(*definition)))
		{
			vkstream_motion.definitions[id] = *definition;
			memset(entry, 0, sizeof(*entry));
		}
		if (entry->state == XGPU_STREAM_PIPELINE_FAILED ||
			(entry->state == XGPU_STREAM_PIPELINE_MADE && !memcmp(&entry->variant, &variant, sizeof(variant))))
		{
			continue;
		}
		vkstream_motion.making = motion_variant;
		vkstream_pipeline_shaders(entry, definition, &variant);
		vkstream_motion.making = 0;
		made++;
	}
}

/* a draw: with a world pipeline that has a stand-in, the world's where it
is made, else the stand-in's (and the world's made after the load); every
other with its own */

/* (a map prepared, where its draws are the pre-pass's in play: the draw's
twin made too) */
void vkstream_prepass_twin_prepare(const struct draw_input *input)
{
	/* (M7: none where the material draw is drawn in its place: a model's,
	its material draw compose_prepare's; draw_input) */
	if (vkstream_material_preparing() && MATERIAL_TAGGED() && (MATERIAL_KIND() == MATERIAL_KIND_MODEL ||
		MATERIAL_KIND() == MATERIAL_KIND_FIRST_PERSON || MATERIAL_KIND() == MATERIAL_KIND_LIGHTMAP))
		return;
	if (vkstream_pt_primary_preparing() && vkstream_prepass.twins)
	{
		if (vkstream_s->definition)
		{
			struct xgpu_stream_pipeline_define twin = *vkstream_s->definition;

			if (xgpu_stream_world_ao_twin(&twin))
			{
				vkstream_s->pt_lean_prepared = 1;
				vkstream_s->prepare_skipped++;
			}
		}
		return;
	}
	if (vkstream_s->preparing && vkstream_prepass.twins)
		vkstream_prepass_draw(input);
}

