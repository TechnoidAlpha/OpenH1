/*
XGPU_VULKAN_STREAM_DRAW.C

Vulkan stream draw dispatch (draw_input, draw_walk, stream_draw*), fog capture,
sky capture & deferred atmospheric layers, frosted-glass & Covenant shield
reflection batching, water refraction, and deferred decals.
*/

#include "xgpu_vulkan_stream_internal.h"

#define XGPU_VK_HINT_COLOR_DONT_CARE   (1u << 0)
#define XGPU_VK_HINT_DEPTH_DONT_CARE   (1u << 1)
#define XGPU_VK_HINT_STENCIL_DONT_CARE (1u << 2)
#define XGPU_VK_HINT_DEPTH_READ_ONLY   (1u << 3)
#define XGPU_VK_HINT_DEPTH_DISCARD     (1u << 4)
#define XGPU_VK_HINT_CLEAR_EXTRA_2     (1u << 5)
#define XGPU_VK_HINT_EXTRA_1_NONE      (1u << 6)
#define XGPU_VK_HINT_STENCIL_NONE      (1u << 7)

#define WATER_CATEGORY 19u
#define HUD_CATEGORY   27u

extern void xgpu_vulkan_pass_next_hint(uint32_t hints);
extern int vkstream_pt_collapse_d3d8(void);
extern void vkstream_pt_prepass_depth_clear_flush(int needed);
extern int vkstream_post_3d_view;
extern int xgpu_vulkan_terrain_has_ground_grid(void);
extern uint32_t xgpu_vulkan_terrain_ground_grid_gen(void);
extern int xgpu_vulkan_terrain_drape_point_hint(float px, float py, float z_ref, float max_dz,
	float *out_z, float *out_nz, uint32_t *hint_tri_io, uint32_t *out_single_tri);

static void draw_walk(const struct draw_input *input);
static int sky_capture_would_skip(void);
static struct xgpu_vulkan_image *refraction_screen_copy_rect(struct xgpu_vulkan_image *src,
	const struct xgpu_vulkan_image_description *size, const int32_t rectangle[4]);
static void pt_camo_batch_flush(void);
static int pt_plasma_shield_try_draw(const struct draw_input *input);
static int hud_batch_enqueue(const struct draw_input *input);
static void hud_batch_aux_check_feedback(void);
void vkstream_hud_batch_flush(void);
static int decal_drape_terrain(const struct draw_input *in, struct draw_input *out,
	struct vertex_source *out_source);


/* (M3) a draw of the structure's passes whose light the compose applies
(the game's XGPU_WORLD_RT_PASS_*, its uniforms' material[1]: the lightmaps,
 the diffuse textures, the dynamic lights, the specular lightmaps, the
reflections' masks and the reflections) */
static int compose_pass(void)
{
	int pass;

	if (vkstream_sky.category == SKY_CATEGORY || vkstream_sky.category == SKY_LIGHT_CATEGORY)
		return 0;
	pass = (int)(vkstream_s->uniforms.material[1] + 0.5f);
	return pass >= (int)XGPU_WORLD_RT_PASS_LIGHTMAP && pass <= (int)XGPU_WORLD_RT_PASS_REFLECTION;
}

/* ... in a view the material pass owns (composed, or its compose failed:
never the classic passes in its place, M7) */
static int compose_skips(void)
{
	return vkstream_material->owned && compose_pass();
}

/* a window's fog as the game made it (xgpu_stream.h's FOG): the light
pass's medium, exact and this frame's (a recording without it: the window's
fog constants and the fog pass's colours, fog_pass_take) */
void vkstream_fog(void *context, const struct xgpu_stream_fog *record)
{
	(void)context;
	vkstream_glass_batch_flush();
	vkstream_coalesced_draw_flush();
	xgpu_vulkan_lt_fog_record(record->plane, record->atmospheric, record->planar, record->colours,
		record->classic);
}

/* the game's structure fog pass (rasterizer_xbox_environment_fog.c's
_rasterizer_environment_fog_begin: its combiners, which no other draw's
pixel shader has; the combiner states by xdk_pdb.h's D3DRS_PS* order:
PSALPHAINPUTS0 0, PSFINALCOMBINERINPUTSABCD 8, EFG 9, PSRGBINPUTS0 34).
With the ray-traced lighting the fog is the light pass's medium
(lt/fog.glsl, applied by the compose and integrated over the light grid),
so in a view the material pass owns this pass is left out (fog_pass_take),
and never prepared then */
static int fog_pass(const struct xgpu_stream_pipeline_define *definition)
{
	const uint32_t *state = definition ? definition->key.pixel.combiner_state : NULL;

	return state && state[34] == 0x11180118u && state[0] == 0x02191209u && state[8] == 0x0C3D000Fu &&
		state[9] == 0x0D243C00u;
}

/* ... its fogs' colours (its stage 1's constants: c0 the atmospheric fog's,
c1 the planar fog's, 8 bits each as the game made them) handed to the
light pass's medium for the next frame's light (the pass comes after this
frame's compose), and c0's alpha, the atmospheric fog's eye share (1 where
the fog's atmosphere is dominant: xgpu_vulkan_lt_fog_eye_share); TRUE where
the draw is the fog pass, then left out */
static int fog_pass_take(void)
{
	uint32_t colours[2];
	int which, axis;

	if (!fog_pass(vkstream_s->definition))
		return 0;
	for (which = 0; which < 2; which++)
	{
		const float *c = which ? vkstream_s->uniforms.ps_c1[1] : vkstream_s->uniforms.ps_c0[1];

		colours[which] = 0;
		for (axis = 0; axis < 3; axis++)
		{
			float v = c[axis] < 0.0f ? 0.0f : c[axis] > 1.0f ? 1.0f : c[axis];

			colours[which] = colours[which] << 8 | (uint32_t)(v * 255.0f + 0.5f);
		}
	}
	xgpu_vulkan_lt_fog_colours(colours[0], colours[1]);
	xgpu_vulkan_lt_fog_eye_share(vkstream_s->uniforms.ps_c0[1][3]);
	return 1;
}

/* Halo's fog screen (rasterizer_xbox_environment_fog.c's
_rasterizer_environment_fog_screen_begin, _draw and _end), with the
ray-traced lighting a medium of the light pass's (lt/fog.glsl's
fog_screen_ramp, lt/compose.frag's fog_screen_noise), read from its own
draws in a view the material pass owns: what the window's draws gave this
frame (taking: xgpu_vulkan_lt.h's struct xgpu_vulkan_lt_fog_screen; its
layers' stages; whether its depth ramp was drawn), handed to the light pass
at the next frame's (fog_screen_give: the screen's draws come after the
compose) */
static struct
{
	struct xgpu_vulkan_lt_fog_screen taking;
	struct xgpu_stream_texture_stage stages[XGPU_VULKAN_RT_FOG_SCREEN_LAYERS];
	int ramp_seen;
} fog_screen;
/* (said once, the first fog screen taken) */
static int fog_screen_said;

/* its depth ramp's draw (its begin's alpha pre-pass, of the level's
surfaces and of the models in front of it: the planar fog density bitmap
at (z - near) / (far - near), its combiner's alpha (1 - t) c0.a + t, the
near density over the far, written as 1 less it, the final combiner's G
1 - r0.a; the combiner states by xdk_pdb.h's D3DRS_PS* order:
PSALPHAINPUTS0 0, PSALPHAOUTPUTS0 26, PSFINALCOMBINERINPUTSEFG 9) */
static int fog_screen_ramp_draw(const struct xgpu_stream_pipeline_define *definition)
{
	const uint32_t *state = definition ? definition->key.pixel.combiner_state : NULL;

	return state && state[0] == 0x28110820u && state[26] == 0xC00u && state[9] == 0x3C00u;
}

/* ... its layers' draw (its end's: one triangle fan over the window, four
combiners whose first two take each layer's map by its stage's constant in
dot products, PSRGBINPUTS0 34 (t0, c0, t1, c1), PSRGBOUTPUTS0 45 and 1 46,
PSFINALCOMBINERINPUTSABCD 8 (t0, c0, the EF product, zero): xdk_d3d8.h's
check of 0x3089 and 0x30ab) */
static int fog_screen_layers_draw(const struct xgpu_stream_pipeline_define *definition)
{
	const uint32_t *state = definition ? definition->key.pixel.combiner_state : NULL;

	return state && state[34] == 0x08010902u && state[45] == 0x3089u && state[46] == 0x30abu &&
		state[8] == 0x08010f00u;
}

/* an 8-bit colour (0 to 1 each) as r << 16 | g << 8 | b */
static uint32_t fog_screen_colour(const float *c)
{
	uint32_t packed = 0;
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		float v = c[axis] < 0.0f ? 0.0f : c[axis] > 1.0f ? 1.0f : c[axis];

		packed = packed << 8 | (uint32_t)(v * 255.0f + 0.5f);
	}
	return packed;
}


/* the draw's part of the fog screen taken (in a view the material pass
owns); TRUE where it is its layers' draw, then left out: the compose applies
them. Its depth ramp's draws are drawn as before (alpha and depth alone,
which the layers' draw no longer reads) except in PT fast-path mode where
redundant alpha-only ramp rasterization is dropped once the ramp is read */
static int fog_screen_take(void)
{
	const struct xgpu_stream_pipeline_define *definition = vkstream_s->definition;
	struct xgpu_vulkan_lt_fog_screen *taking = &fog_screen.taking;

	if (fog_screen_ramp_draw(definition))
	{
		/* (its texture coordinate, the vertex constant -84: the eye's
		forward by 1 / (far - near), and w -(eye . forward + near) / (far -
		near); the eye the pass's, this frame's) */
		const float *row = vkstream_s->constants[XGPU_VERTEX_CONSTANT_BIAS - 84];
		const float *eye = vkstream_decal->pass.camera[0];
		float k = sqrtf(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);

		if (k > 0.0f)
		{
			taking->ramp[0] = -row[3] / k - (eye[0] * row[0] + eye[1] * row[1] + eye[2] * row[2]) / k;
			taking->ramp[1] = taking->ramp[0] + 1.0f / k;
			taking->ramp[2] = vkstream_s->uniforms.ps_c0[0][3];
			fog_screen.ramp_seen = 1;
		}
		if (xgpu_vulkan_pt_on() && vkstream_pt_fast_path_on() &&
			(!definition->key.depth_write || !vkstream_fog_screen_depth_cleared))
			return 1;
		return 0;
	}
	if (!fog_screen_layers_draw(definition))
		return 0;
	{
		const uint32_t *state = definition->key.pixel.combiner_state;
		int layer, layers;

		/* (its layers: the second, third and fourth read where its
		combiners take them, 1 - t1 in the second's alpha B, 1 - t2 and
		1 - t3 in the third's A and B; ONE where there is none) */
		layers = 1 + ((state[1] >> 16 & 0xffu) == 0x29u) + ((state[2] >> 24 & 0xffu) == 0x2au) +
			((state[2] >> 16 & 0xffu) == 0x2bu);
		/* (each layer's map's weights: stage 0's c0 and c1, stage 1's;
		its texture coordinates' rows, the vertex constants -81 to -74) */
		for (layer = 0; layer < layers; layer++)
		{
			const float *c = layer & 1 ? vkstream_s->uniforms.ps_c1[layer >> 1] : vkstream_s->uniforms.ps_c0[layer >> 1];

			memcpy(taking->colours[layer], c, sizeof(taking->colours[layer]));
			memcpy(taking->transforms[layer], vkstream_s->constants[XGPU_VERTEX_CONSTANT_BIAS - 81 + 2 * layer],
				sizeof(taking->transforms[layer]));
			fog_screen.stages[layer] = vkstream_s->stages[layer].stage;
		}
		taking->layers = (float)layers;
		/* (its colour: the final combiner's c0, the screen's or the planar
		fog's) */
		taking->ramp[3] = (float)fog_screen_colour(vkstream_s->uniforms.ps_final_c0);
		/* (drawn over the window's colour: its begin's pass with a depth
		ramp draws its layers into alpha alone first) */
		if (definition->key.color_mask & 7u)
			taking->fans += 1.0f;
	}
	return 1;
}

/* the fog screen the window's last frame drew handed to the light pass
(before its light), and taken again from this frame's draws: no ramp drawn,
its layers over the window from the eye on (R 1) */
void vkstream_fog_screen_give(void)
{
	struct xgpu_vulkan_lt_fog_screen *taking = &fog_screen.taking;

	if (!fog_screen.ramp_seen)
	{
		taking->ramp[0] = taking->ramp[1] = 0.0f;
		taking->ramp[2] = 1.0f;
	}
	if (taking->layers > 0.0f && taking->fans > 0.0f && !fog_screen_said)
	{
		fog_screen_said = 1;
		host_logf(HOST_LOG_INFO, "vulkan: light transport: the fog screen is the light pass's medium (%d layers, "
			"drawn %d times; ramp %g to %g, near density %g of the far)", (int)taking->layers, (int)taking->fans,
			taking->ramp[0], taking->ramp[1], taking->ramp[2]);
	}
	xgpu_vulkan_rt_fog_screen_maps(fog_screen.stages, (uint32_t)taking->layers);
	xgpu_vulkan_lt_fog_screen(taking);
	memset(&fog_screen, 0, sizeof(fog_screen));
	vkstream_fog_screen_depth_cleared = 0;
}


/* Inline zero-copy twin predicate matching xgpu_stream_world_ao_twin() without
 * copying the ~500-byte struct xgpu_stream_pipeline_define on every draw call. */
static inline int draw_has_world_ao_twin(const struct xgpu_stream_pipeline_define *definition)
{
	uint8_t occlusion = definition->pixel_program.ambient_occlusion;

	if (occlusion & 0x80u)
		return 0;
	if ((occlusion & XGPU_STREAM_WORLD_AO_SAMPLED) == XGPU_STREAM_WORLD_AO_SAMPLED)
		return 1;
	if (occlusion || !definition->key.depth_test || !definition->key.depth_write || definition->key.blend ||
		!definition->key.color_mask || definition->key.pixel.source_blend ||
		(definition->key.depth_function != XGPU_STREAM_COMPARE_LESS &&
		definition->key.depth_function != XGPU_STREAM_COMPARE_LESS_EQUAL))
		return 0;
	return 1;
}

static inline int draw_material_model_drawn(const struct xgpu_stream_pipeline_define *definition)
{
	uint32_t index;
	int kind;

	if (!definition || !MATERIAL_TAGGED())
		return 0;
	kind = MATERIAL_KIND();
	if (kind != MATERIAL_KIND_MODEL && kind != MATERIAL_KIND_FIRST_PERSON)
		return 0;
	if (vkstream_material_blended(definition))
		return 0;
	index = (uint32_t)(vkstream_s->uniforms.material[0] + 0.5f);
	if ((xgpu_vulkan_rt_material_class(index - 1u) & XGPU_WORLD_RT_EVAL_CLASS_MASK) != XGPU_WORLD_RT_EVAL_CLASS_MODEL)
		return 0;
	return draw_has_world_ao_twin(definition);
}

/* (M3) a model's draw the compose lit, in a view composed: drawn without
its colour (masking) */
static int compose_model(void)
{
	return vkstream_material->owned && vkstream_material->replaces && draw_material_model_drawn(vkstream_s->definition);
}

/* (the pre-pass: its next model draw's material draw drawn or not, as
material.models_drawn keeps it; 2 bits per draw: bit 0 drawn, bit 1 wrote
MATERIAL_FLAG_INPUTS / prepass.guides.w motion) */
static void model_drawn_note(int drawn)
{
	uint32_t index = vkstream_material->models_seen;
	uint32_t byte_index = index / 4;
	unsigned shift = (index % 4) * 2;

	if (byte_index >= vkstream_material->models_room)
	{
		uint32_t room = vkstream_material->models_room ? vkstream_material->models_room * 2 : 256;
		uint8_t *grown = realloc(vkstream_material->models_drawn, room);

		/* (no room: this and the later ones as not drawn, their masking
		draws drawn: past models_room) */
		if (!grown)
		{
			vkstream_material->models_seen = index + 1;
			return;
		}
		memset(grown + vkstream_material->models_room, 0, room - vkstream_material->models_room);
		vkstream_material->models_drawn = grown;
		vkstream_material->models_room = room;
	}
	vkstream_material->models_drawn[byte_index] = (uint8_t)((vkstream_material->models_drawn[byte_index] & ~(3u << shift)) |
		(((unsigned)drawn & 3u) << shift));
	vkstream_material->models_seen = index + 1;
}

/* (M3) a model's masking draw (compose_model) that changes nothing read
after it, left out: the walk played over the window's depth as the
pre-pass's end copied it (material.walk_depth: depth and stencil, its
image unchanged since, not cleared), into which the draw's material draw
(drawn: its place in the walk, walked, as model_drawn_note kept it; in
its twin's place, the same vertex program, constants, depth function and
stencil state) already wrote the depth and stencil the masking draw would
write; its colour is masked; and its motion (display.temporal_aa's,
draw_motion_drawn) is either not drawn or unpacked from prepass.guides.w in
lt2_motion_resolve.frag (HALO_LT2_SKIP_MODEL_MOTION_REPLAY).
A world model's alone: the first-person weapon's are drawn as before
(left out, the effects drawn after them, the muzzle flash, came out over
the weapon: what they test of the window's depth and stencil there is not
the copy's). HALO_LT_MASKING_DRAWN=1 draws them all, as before. */
static int masking_left_out(uint32_t walked)
{
	struct stream_target *depth;
	int kind = MATERIAL_KIND();
	int pt_visbuf_model = vkstream_skip_d3d8_models() && vkstream_pt_primary_active() &&
		xgpu_vulkan_lt2_primary_mode() == 2 && vkstream_prepass.primary_drawn &&
		kind == MATERIAL_KIND_MODEL;
	unsigned bits = 0u;

	if (vkstream_debug_switch("HALO_LT_MASKING_DRAWN", &vkstream_material->masking_drawn) || vkstream_s->preparing || !vkstream_material->walk_depth ||
		vkstream_s->depth != vkstream_material->walk_depth || vkstream_s->views > 1 ||
		!(kind == MATERIAL_KIND_MODEL ||
		(kind == MATERIAL_KIND_FIRST_PERSON && vkstream_prepass.direct_depth && vkstream_skip_fp_motion_replay())))
		return 0;
	if (!pt_visbuf_model)
	{
		if (walked >= vkstream_material->models_seen || walked / 4 >= vkstream_material->models_room)
			return 0;
		bits = (vkstream_material->models_drawn[walked / 4] >> ((walked % 4) * 2)) & 3u;
		if (!(bits & 1u))
			return 0;
	}
	depth = vkstream_target_get(vkstream_s->depth);
	if (!depth || depth->image != vkstream_material->walk_depth_image)
		return 0;
	if (!vkstream_draw_motion_drawn())
		return 1;
	if ((pt_visbuf_model || (bits & 2u)) && vkstream_skip_model_motion_replay() && xgpu_vulkan_lt_mode() && vkstream_material->replaces &&
		!(vkstream_material->check > 0) && vkstream_material->prepass_motion_ready &&
		vkstream_prepass.inputs && vkstream_prepass.guides && (vkstream_prepass.direct_depth || vkstream_prepass.depth) &&
		vkstream_motion_resolve_lt2_shader() != VK_NULL_HANDLE)
	{
		vkstream_material->models_motion_skipped++;
		return 1;
	}
	return 0;
}

/* (M3) a surface the compose did not light, in a composed view: one that
reads the world's light (its twin XGPU_STREAM_WORLD_AO_SAMPLED's), opaque,
neither a structure pass the compose lit nor a model it composed: a
shader the game sent no material for (its log names it, #1537), or one
whose material's class is not its draw's. It has no light then, as there
is no other: an error, said once per material (or per pipeline untagged),
never a fallback to the classic light */
static void compose_unlit(void)
{
	const struct xgpu_stream_pipeline_define *definition = vkstream_s->definition;
	uint32_t index = (uint32_t)(vkstream_s->uniforms.material[0] + 0.5f), id = vkstream_s->pipeline_id;
	uint32_t said = MATERIAL_TAGGED() ? index - 1u : id;

	if (!vkstream_material->composed || !definition || vkstream_material_blended(definition) ||
		(definition->pixel_program.ambient_occlusion & 0x80u) ||
		(definition->pixel_program.ambient_occlusion & XGPU_STREAM_WORLD_AO_SAMPLED) != XGPU_STREAM_WORLD_AO_SAMPLED)
		return;
	if (!vkstream_material->unlit_said)
		vkstream_material->unlit_said = calloc(XGPU_STREAM_PIPELINES + XGPU_WORLD_RT_MATERIALS, 1);
	if (MATERIAL_TAGGED())
		said += XGPU_STREAM_PIPELINES;
	if (!vkstream_material->unlit_said || said >= XGPU_STREAM_PIPELINES + XGPU_WORLD_RT_MATERIALS || vkstream_material->unlit_said[said])
		return;
	vkstream_material->unlit_said[said] = 1;
	if (MATERIAL_TAGGED())
		host_logf(HOST_LOG_ERROR, "vulkan: material pass: a surface with no light (material %u, kind %d, class %u, "
			"pass %d, pipeline %u): its material is not its draw's, so the compose cannot light it", index - 1u,
			MATERIAL_KIND(), (unsigned)(xgpu_vulkan_rt_material_class(index - 1u) & XGPU_WORLD_RT_EVAL_CLASS_MASK),
			(int)(vkstream_s->uniforms.material[1] + 0.5f), (unsigned)id);
	else
		host_logf(HOST_LOG_ERROR, "vulkan: material pass: a surface with no light (pipeline %u, no material): the "
			"game sent no material for its shader (its log names it), so the compose cannot light it", (unsigned)id);
}


void vkstream_sky_deferred_begin(void)
{
	struct xgpu_vulkan_image *depth_img;

	if (vkstream_sky.deferred)
		return;
	vkstream_glass_batch_flush();
	vkstream_decal_run_end();
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("pre_sky_deferred", vkstream_s->bound_color, vkstream_s->bound_depth, vkstream_sky.category);
	if (vkstream_material->bound)
	{
		vkstream_coalesced_draw_flush();
		xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
		vkstream_material->bound = 0;
		vkstream_s->bound_mode = -1;
	}
	else
	{
		vkstream_coalesced_draw_flush();
		vkstream_s->bound_mode = -1;
	}
	/* Wave 3A: in Mode 2 (VisBuf), execute World+FP VisBuf, Primary Shade, and GPU-indirect
	 * 3D terrain clutter BEFORE deferred sky begins so sky gets 80-95% Hardware Early-Z rejection! */
	if (vkstream_prepass.active && xgpu_vulkan_lt2_primary_mode() == 2 && vkstream_pt_primary_active() &&
		!vkstream_prepass.primary_drawn && vkstream_prepass.world_camera_captured && vkstream_prepass.begin_camera_valid)
		vkstream_pt_primary_flush(NULL);
	vkstream_pt_prepass_depth_clear_flush(1);
	depth_img = vkstream_target_image(vkstream_s->depth);
	vkstream_sky.deferred = 1;
	vkstream_sky.early_z = vkstream_prepass.direct_depth && !vkstream_s->preparing && depth_img &&
		xgpu_vulkan_image_description(depth_img)->format == XGPU_VULKAN_FORMAT_D24S8;
	xgpu_vulkan_pass_owner(NULL);
	vkstream_targets_bind();
}

static uint32_t sky_part_role_now(void)
{
	uint32_t code;

	if (vkstream_s->uniforms.material[0] < 16384.0f)
		return SKY_PART_ROLE_SCENERY;
	code = (uint32_t)(vkstream_s->uniforms.material[0] + 0.5f);
	if ((code & SKY_PART_ROLE_MAGIC) != 0u)
		return (code >> SKY_PART_ROLE_SHIFT) & 7u;
	if ((code & 0x4000u) != 0u)
		return SKY_PART_ROLE_CELESTIAL;
	return SKY_PART_ROLE_SCENERY;
}

static int sky_atmo_layering_on(void)
{
	struct stream_target *color = vkstream_target_get(vkstream_s->color);

	return vkstream_prepass.active && !vkstream_s->preparing && xgpu_vulkan_lt2_on() &&
		xgpu_vulkan_lt_sky_atmo_active() && !xgpu_vulkan_lt2_bake_holding() &&
		xgpu_vulkan_lt2_bake_lattice() && color && color->image &&
		xgpu_vulkan_image_storage(color->image) && vkstream_s->samples <= 1 && vkstream_s->views <= 1;
}

static int sky_ensure_layers(void)
{
	struct stream_target *color = vkstream_target_get(vkstream_s->color);
	const struct xgpu_vulkan_image_description *cdesc;
	uint32_t w, h, want_usage;

	if (!color || !color->image)
		return 0;
	cdesc = xgpu_vulkan_image_description(color->image);
	w = cdesc->width;
	h = cdesc->height;
	/* Wave 75A: Only request USAGE_INPUT when the main backbuffer is RGBA16F
	   (display.hdr ON). In SDR mode d3d8_device.c emits pixel.hdr == 0 so
	   XGPU_HDR_SHADER_BLENDS is always 0 and sky layers never bind as input
	   attachments or interlocked storage images; omitting USAGE_INPUT drops
	   STORAGE_BIT + VK_IMAGE_COMPRESSION_DISABLED_EXT and restores full
	   hardware lossless DCC on >80%-empty full-res sky layers. Format stays
	   RGBA16F to match xgpu_vulkan_stream_state.c:2226 and preserve additive
	   rgb > cov + transmittance alpha T_bg in sky_atmo_decode_layer(). */
	want_usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
	if (cdesc->format == XGPU_VULKAN_FORMAT_RGBA16F)
		want_usage |= XGPU_VULKAN_USAGE_INPUT;
	if (!vkstream_sky.celestial || xgpu_vulkan_image_description(vkstream_sky.celestial)->width != w ||
		xgpu_vulkan_image_description(vkstream_sky.celestial)->height != h ||
		xgpu_vulkan_image_description(vkstream_sky.celestial)->usage != want_usage ||
		!vkstream_sky.scenery || xgpu_vulkan_image_description(vkstream_sky.scenery)->width != w ||
		xgpu_vulkan_image_description(vkstream_sky.scenery)->height != h ||
		xgpu_vulkan_image_description(vkstream_sky.scenery)->usage != want_usage)
	{
		struct xgpu_vulkan_image_description idesc;

		xgpu_vulkan_lt_sky_atmo_set_layers(NULL, NULL, 0, 0);
		xgpu_vulkan_image_destroy(vkstream_sky.celestial);
		xgpu_vulkan_image_destroy(vkstream_sky.scenery);
		memset(&idesc, 0, sizeof(idesc));
		idesc.type = XGPU_VULKAN_IMAGE_2D;
		idesc.format = XGPU_VULKAN_FORMAT_RGBA16F;
		idesc.usage = want_usage;
		idesc.width = w;
		idesc.height = h;
		idesc.depth_or_layers = 1;
		idesc.levels = 1;
		vkstream_sky.celestial = xgpu_vulkan_image_create(&idesc);
		vkstream_sky.scenery = xgpu_vulkan_image_create(&idesc);
		vkstream_sky.celestial_cleared_frame = 0;
		vkstream_sky.scenery_cleared_frame = 0;
		vkstream_sky.layer_has_celestial = 0;
		vkstream_sky.layer_has_scenery = 0;
	}
	if (!vkstream_sky.celestial || !vkstream_sky.scenery)
		return 0;
	return 1;
}

void vkstream_sky_deferred_end(void)
{
	if (!vkstream_sky.deferred)
		return;
	vkstream_coalesced_draw_flush();
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark(vkstream_sky.layer_target == vkstream_sky.celestial ? "sky_layer_celestial" :
			vkstream_sky.layer_target == vkstream_sky.scenery ? "sky_layer_scenery" : "sky_deferred",
			vkstream_s->bound_color, vkstream_s->bound_depth, vkstream_sky.category);
	if (vkstream_sky.layer_target)
	{
		xgpu_vulkan_lt_sky_atmo_set_layers(vkstream_sky.celestial, vkstream_sky.scenery,
			vkstream_sky.layer_has_celestial, vkstream_sky.layer_has_scenery);
		vkstream_sky.layer_target = NULL;
		vkstream_s->bound_mode = -1;
	}
	vkstream_sky.early_z = 0;
	vkstream_sky.deferred = 0;
	if (vkstream_prepass.active)
		xgpu_vulkan_pass_owner(PASS_OWNER_AO);
}

static void draw_input(const struct draw_input *input)
{
	uint32_t walked;

	/* (lt2's effects: an effect group's bitmap, the stage 0 of its draw,
	which follows its LT_EFFECTS record; the draw left out for the lane's
	debug view alone) */
	if (xgpu_vulkan_lt2_effects_drawn(&vkstream_s->stages[0].stage))
		return;
	/* (the sky drawn for the light alone: into the sky's faces, nothing
	else; with the pass off, nothing) */
	if (vkstream_sky.category == SKY_LIGHT_CATEGORY)
	{
		if (xgpu_vulkan_lt_sky_atmo_active() && !vkstream_s->preparing)
		{
			uint32_t role = sky_part_role_now();

			if (role == SKY_PART_ROLE_DOME || role == SKY_PART_ROLE_CLOUD ||
				(role == SKY_PART_ROLE_STARS && xgpu_vulkan_lt_sky_atmo_night_factor() < 0.22f))
				return;
		}
		if (!vkstream_s->preparing && sky_capture_would_skip())
			return;
		vkstream_glass_batch_flush();
		vkstream_decal_run_end();
		vkstream_sky_capture(input);
		return;
	}
	/* Wave 15A: deferred visible sky drawn right after opaque prepass depth
	before WORLD_AO_PREPASS_END. All sky draws stay in ONE single render pass
	with Hardware Early-Z (depth == 1.0) via sky_deferred_begin/end. */
	if (vkstream_sky.category == SKY_CATEGORY && vkstream_prepass.active)
	{
		if (sky_atmo_layering_on())
		{
			uint32_t role = sky_part_role_now();

			vkstream_sky.window_drawn = 1;
			vkstream_sky.deferred_drawn = 1;
			vkstream_sky.window_color = vkstream_s->color;
			if (role == SKY_PART_ROLE_DOME || role == SKY_PART_ROLE_CLOUD ||
				(role == SKY_PART_ROLE_STARS && xgpu_vulkan_lt_sky_atmo_night_factor() < 0.22f))
				return;
			if (sky_ensure_layers())
			{
				int is_celestial = (role == SKY_PART_ROLE_CELESTIAL || role == SKY_PART_ROLE_STARS);
				struct xgpu_vulkan_image *want_layer = is_celestial ? vkstream_sky.celestial : vkstream_sky.scenery;
				unsigned long *cleared_frame = is_celestial ?
					&vkstream_sky.celestial_cleared_frame : &vkstream_sky.scenery_cleared_frame;

				if (!vkstream_sky.deferred)
					vkstream_sky_deferred_begin();
				if (vkstream_pass_trace.active && vkstream_sky.layer_target && vkstream_sky.layer_target != want_layer)
					vkstream_pt_pass_trace_mark(vkstream_sky.layer_target == vkstream_sky.celestial ?
						"sky_layer_celestial" : "sky_layer_scenery",
						vkstream_s->bound_color, vkstream_s->bound_depth, vkstream_sky.category);
				vkstream_sky.layer_target = want_layer;
				vkstream_targets_bind();
				if (vkstream_pt_collapse_d3d8() && vkstream_sky.early_z)
					xgpu_vulkan_pass_next_hint(XGPU_VK_HINT_DEPTH_READ_ONLY);
				/* Lazy per-layer clear on the already-bound (layer, depth) targets so
				   LOAD_OP_CLEAR fuses directly into the sky draw pass (saves 2 empty
				   clear passes + 2 4K RGBA16F loads/frame, and skips unused layers). */
				if (*cleared_frame != vkstream_sky.frame + 1)
				{
					static const float clear_trans[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
					const struct xgpu_vulkan_image_description *ldesc =
						xgpu_vulkan_image_description(want_layer);
					int32_t whole[1][4] = { { 0, 0, (int32_t)ldesc->width, (int32_t)ldesc->height } };

					xgpu_vulkan_clear((const int32_t (*)[4])whole, 1,
						XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS,
						clear_trans, 1.0f, 0);
					*cleared_frame = vkstream_sky.frame + 1;
					vkstream_pass_trace.sky_clears_saved++;
				}
				(void)vkstream_draw_pipeline(input, 0);
				if (is_celestial)
					vkstream_sky.layer_has_celestial = 1;
				else
					vkstream_sky.layer_has_scenery = 1;
				vkstream_sky_capture(input);
				return;
			}
		}
		if (!vkstream_sky.deferred)
			vkstream_sky_deferred_begin();
		vkstream_sky.window_drawn = 1;
		vkstream_sky.deferred_drawn = 1;
		vkstream_sky.window_color = vkstream_s->color;
		(void)vkstream_draw_pipeline(input, 0);
		vkstream_sky_capture(input);
		return;
	}
	/* (a sky drawn into a window this frame: its pixels no surface covers
	are the sky's, not the clear's; xgpu_vulkan_lt_compose_clear) */
	if (vkstream_sky.category == SKY_CATEGORY && !vkstream_prepass.active)
	{
		vkstream_sky.window_drawn = 1;
		vkstream_sky.window_color = vkstream_s->color;
	}
	/* (the pre-pass: the twins of the draws with the world's light, read
	from their pixels, alone) */
	if (vkstream_prepass.active)
	{
		int model = MATERIAL_TAGGED() && (MATERIAL_KIND() == MATERIAL_KIND_MODEL ||
			MATERIAL_KIND() == MATERIAL_KIND_FIRST_PERSON);

		vkstream_glass_batch_flush();
		vkstream_decal_run_end();

		/* (where the draw puts the picture: the light pass's camera's, at
		the END) */
		memcpy(vkstream_prepass.drawn_conversion, vkstream_s->constants[SCREEN_CONVERSION], sizeof(vkstream_prepass.drawn_conversion));
		memcpy(vkstream_prepass.drawn_scale, vkstream_s->uniforms.viewport_scale, sizeof(vkstream_prepass.drawn_scale));
		memcpy(vkstream_prepass.drawn_offset, vkstream_s->uniforms.viewport_offset, sizeof(vkstream_prepass.drawn_offset));
		vkstream_prepass.drawn_screen_offset = vkstream_s->uniforms.screen_offset;
		memcpy(vkstream_prepass.drawn_viewport, vkstream_s->dynamic.viewport, sizeof(vkstream_prepass.drawn_viewport));
		vkstream_prepass.drawn_set = 1;

		/* Stage 3 primary-ray / visbuf mode: skip world BSP and opaque model
		rasterization (captured world camera drives primary rays / visbuf before
		deferred sky or at PREPASS_END); in Mode 2 (VisBuf), also capture FP
		camera/depth range and bypass opaque D3D8 FP weapon rasterization. */
		if (vkstream_pt_primary_active() && MATERIAL_TAGGED())
		{
			int kind = MATERIAL_KIND();

			if (kind == MATERIAL_KIND_STRUCTURE || kind == MATERIAL_KIND_MODEL || kind == MATERIAL_KIND_LIGHTMAP)
			{
				if (!vkstream_prepass.world_camera_captured && vkstream_draw_depth_line(vkstream_prepass.world_depth_line))
				{
					memcpy(vkstream_prepass.world_to_clip, vkstream_s->constants[XGPU_VERTEX_CONSTANT_BIAS - 96],
						sizeof(vkstream_prepass.world_to_clip));
					vkstream_prepass.world_depth_range[0] = vkstream_s->dynamic.depth_range[0];
					vkstream_prepass.world_depth_range[1] = vkstream_s->dynamic.depth_range[1];
					vkstream_prepass.world_camera_captured = 1;
				}
				if (kind == MATERIAL_KIND_LIGHTMAP)
				{
					if (vkstream_prepass.direct_depth && !compose_pass())
						vkstream_prepass.replay_needed++;
					return;
				}
				if (kind == MATERIAL_KIND_STRUCTURE)
					return;
				if (draw_material_model_drawn(vkstream_s->definition))
				{
					model_drawn_note(3);
					if (vkstream_prepass.direct_depth)
					{
						int can_skip = !vkstream_debug_switch("HALO_LT_MASKING_DRAWN", &vkstream_material->masking_drawn) &&
							(!vkstream_motion.on || (vkstream_skip_model_motion_replay() &&
								vkstream_material->prepass_motion_ready == vkstream_motion.on &&
								vkstream_motion_resolve_lt2_shader() != VK_NULL_HANDLE));

						if (!can_skip)
							vkstream_prepass.replay_needed++;
					}
					return;
				}
			}
			else if (kind == MATERIAL_KIND_FIRST_PERSON && xgpu_vulkan_lt2_primary_mode() == 2 &&
				draw_material_model_drawn(vkstream_s->definition))
			{
				if (!vkstream_prepass.fp_camera_captured && vkstream_draw_depth_line(vkstream_s->first_person_line))
				{
					memcpy(vkstream_prepass.fp_world_to_clip, vkstream_s->constants[XGPU_VERTEX_CONSTANT_BIAS - 96],
						sizeof(vkstream_prepass.fp_world_to_clip));
					vkstream_prepass.fp_depth_range[0] = vkstream_s->dynamic.depth_range[0];
					vkstream_prepass.fp_depth_range[1] = vkstream_s->dynamic.depth_range[1];
					vkstream_prepass.fp_camera_captured = 1;
					if (vkstream_s->depth)
						vkstream_s->first_person_depth = vkstream_s->depth;
				}
				if (vkstream_prepass.fp_camera_captured && !vkstream_prepass.fp_d3d8_drawn)
				{
					model_drawn_note(3);
					if (vkstream_prepass.direct_depth)
					{
						int can_skip = !vkstream_debug_switch("HALO_LT_MASKING_DRAWN", &vkstream_material->masking_drawn) &&
							vkstream_skip_fp_motion_replay() &&
							(!vkstream_motion.on || (vkstream_skip_model_motion_replay() &&
								vkstream_material->prepass_motion_ready == vkstream_motion.on &&
								vkstream_motion_resolve_lt2_shader() != VK_NULL_HANDLE));

						if (!can_skip)
							vkstream_prepass.replay_needed++;
					}
					return;
				}
			}
		}

		/* Frame 1 after lean PT map preparation, before PREPASS_END calls
		 * lt2_bake_begin() to latch bake.present: skip dead raster material_draw
		 * (whose pipelines were intentionally omitted) so Frame 1 never triggers
		 * false pipeline-miss stalls; Frame 1 PREPASS_END still runs lt_draw ->
		 * lt2_bake_begin(), and Frame 2 enters full VisBuf PT immediately. */
		if (vkstream_prepass.pt_wait_lattice && MATERIAL_TAGGED())
		{
			int kind = MATERIAL_KIND();

			if (kind == MATERIAL_KIND_STRUCTURE || kind == MATERIAL_KIND_LIGHTMAP ||
				(kind == MATERIAL_KIND_MODEL && draw_material_model_drawn(vkstream_s->definition)) ||
				(kind == MATERIAL_KIND_FIRST_PERSON && xgpu_vulkan_lt2_primary_mode() == 2 &&
					draw_material_model_drawn(vkstream_s->definition)))
			{
				if (kind == MATERIAL_KIND_MODEL || kind == MATERIAL_KIND_FIRST_PERSON)
					model_drawn_note(3);
				return;
			}
		}

		/* (the material draws in the twins' place: a surface's lightmap pass
		none, its material draw its inputs; a model's material draw alone) */
		if (vkstream_material->replaces && MATERIAL_TAGGED() && MATERIAL_KIND() == MATERIAL_KIND_LIGHTMAP)
		{
			if (vkstream_prepass.direct_depth && !compose_pass())
				vkstream_prepass.replay_needed++;
			return;
		}
		if (vkstream_material->replaces && model)
		{
			vkstream_material->recorded = 0;
			(void)vkstream_material_draw(input);
			if (MATERIAL_KIND() == MATERIAL_KIND_FIRST_PERSON && vkstream_material->recorded)
				vkstream_prepass.fp_d3d8_drawn = 1;
			model_drawn_note(vkstream_material->recorded);
			if (vkstream_prepass.direct_depth)
			{
				int can_skip = draw_material_model_drawn(vkstream_s->definition) &&
					(vkstream_material->recorded & 1) &&
					!vkstream_debug_switch("HALO_LT_MASKING_DRAWN", &vkstream_material->masking_drawn) &&
					(MATERIAL_KIND() == MATERIAL_KIND_MODEL || vkstream_skip_fp_motion_replay()) &&
					(!vkstream_motion.on || ((vkstream_material->recorded & 2) && vkstream_skip_model_motion_replay() &&
						vkstream_material->prepass_motion_ready == vkstream_motion.on &&
						vkstream_motion_resolve_lt2_shader() != VK_NULL_HANDLE));

				if (!can_skip)
					vkstream_prepass.replay_needed++;
			}
			return;
		}
		if (vkstream_prepass.direct_depth && !(MATERIAL_TAGGED() && MATERIAL_KIND() == MATERIAL_KIND_STRUCTURE) &&
			!compose_pass())
			vkstream_prepass.replay_needed++;
		vkstream_prepass_draw(input);
		/* (checking: a model's draw its material's evaluation too, after its
		twin; a structure's lightmap pass its classic self-illumination) */
		if (model)
			(void)vkstream_material_draw(input);
		else if (vkstream_material->check > 0 && MATERIAL_TAGGED() && MATERIAL_KIND() == MATERIAL_KIND_LIGHTMAP)
			vkstream_material_illumination_check(input);
		return;
	}
	/* (the walk played again: its model draws' places, as the pre-pass
	counted them) */
	walked = vkstream_material->walk_depth && vkstream_material->replaces && MATERIAL_TAGGED() &&
		(MATERIAL_KIND() == MATERIAL_KIND_MODEL || MATERIAL_KIND() == MATERIAL_KIND_FIRST_PERSON) ?
		vkstream_material->models_walked++ : UINT32_MAX;
	/* (the decals' categories ended without a category of their own after
	them: the compose again at their pixels, before this draw) */
	if (vkstream_decal->pending && !vkstream_decal_categories(vkstream_sky.category))
	{
		vkstream_glass_batch_flush();
		if (vkstream_material->pt_deferred)
			vkstream_pt_deferred_flush();
		else
			vkstream_decal_compose_again();
	}
	/* (M3: a structure pass the compose lit, left out; M7: and not
	prepared, its pipeline nor its twin — except diffuse texture passes
	during preparation, which prepare MATERIAL_KIND_STRUCTURE's material_draw
	pipeline for every single/double-sided BSP shader before play) */
	if (vkstream_sky.category != SKY_CATEGORY && vkstream_sky.category != SKY_LIGHT_CATEGORY &&
		(vkstream_material_preparing() || vkstream_pt_primary_preparing()) &&
		(int)(vkstream_s->uniforms.material[1] + 0.5f) == (int)XGPU_WORLD_RT_PASS_DIFFUSE_TEXTURE)
	{
		if (vkstream_pt_primary_preparing())
		{
			vkstream_s->pt_lean_prepared = 1;
			vkstream_s->prepare_skipped += vkstream_material_preparing() ? (vkstream_s->pipeline.cull ? 2u : 1u) : 1u;
			vkstream_textures_bind();
			return;
		}
		float saved_m0 = vkstream_s->uniforms.material[0], saved_m2 = vkstream_s->uniforms.material[2];
		uint8_t saved_cull = vkstream_s->pipeline.cull;

		vkstream_s->uniforms.material[0] = 1.0f;
		vkstream_s->uniforms.material[2] = (float)MATERIAL_KIND_STRUCTURE;
		(void)vkstream_material_draw(input);
		if (saved_cull)
		{
			vkstream_s->pipeline.cull = 0;
			(void)vkstream_material_draw(input);
			vkstream_s->pipeline.cull = saved_cull;
		}
		vkstream_s->uniforms.material[0] = saved_m0;
		vkstream_s->uniforms.material[2] = saved_m2;
		return;
	}
	if (compose_skips() || ((vkstream_material_preparing() || vkstream_pt_primary_preparing()) && compose_pass()))
	{
		if (vkstream_pt_primary_preparing() && !vkstream_material_preparing())
		{
			vkstream_s->pt_lean_prepared = 1;
			vkstream_s->prepare_skipped++;
		}
		return;
	}
	/* (the fog pass, in a view the material pass owns: the light pass's
	medium in its place, fog_pass_take; nor prepared) */
	if ((vkstream_material->owned && fog_pass_take()) ||
		((vkstream_material_preparing() || vkstream_pt_primary_preparing()) && fog_pass(vkstream_s->definition)))
	{
		if (vkstream_pt_primary_preparing() && !vkstream_material_preparing())
		{
			vkstream_s->pt_lean_prepared = 1;
			vkstream_s->prepare_skipped++;
		}
		return;
	}
	/* (the fog screen's layers, in a view the material pass owns: the light
	pass's medium in their place, fog_screen_take; nor prepared; in PT fast-path,
	non-depth-writing fog screen depth ramps are also skipped at runtime) */
	if ((vkstream_material->owned && fog_screen_take()) ||
		((vkstream_material_preparing() || vkstream_pt_primary_preparing()) && fog_screen_layers_draw(vkstream_s->definition)) ||
		(vkstream_pt_primary_preparing() && fog_screen_ramp_draw(vkstream_s->definition) && !vkstream_s->definition->key.depth_write))
	{
		if (vkstream_pt_primary_preparing() && (!vkstream_material_preparing() || fog_screen_ramp_draw(vkstream_s->definition)))
		{
			vkstream_s->pt_lean_prepared = 1;
			vkstream_s->prepare_skipped++;
		}
		return;
	}
	/* (M3: a model's draw the compose lit, drawn without its colour: never
	its forward colour in the compose's place; the map's preparation makes
	it, draw_walk. One it did not (a model first lit by a variant of the
	dynamic lights in play) is made on the compilers and the draw left out
	until it is, a frame or two, as every missed pipeline: made now and
	waited for, a burst of them stopped b30's play for a second (13 at 80
	ms). Waited for only where frames are fixed: a replay's, exact) */
	if (compose_model())
	{
		vkstream_glass_batch_flush();
		vkstream_decal_run_end();
		if (vkstream_material->pt_wait_lattice || masking_left_out(walked))
			return;
		vkstream_material->masking = 1;
		(void)vkstream_draw_pipeline(input, 0);
		vkstream_material->masking = 0;
		return;
	}
	/* (a level's decal in a composed view: into the material pass's
	targets; a map prepared, its variants made too) */
	if (vkstream_decal_draw(input))
		return;
	/* (not a decal's: into the targets the stream set, a run of decals'
	ended) */
	vkstream_decal_run_end();
	/* Flush deferred PT before the first non-decal color/depth draw (ignoring
	depth-only lens-flare occlusion tests), and before non-affine MIN/MAX
	decals inside DECAL_CATEGORY_* that fell through decal_draw(). */
	if (vkstream_material->pt_deferred &&
		vkstream_sky.category != LENS_FLARE_OCCLUSION_SUBMIT_CATEGORY &&
		(vkstream_s->pipeline.color_mask != 0 || vkstream_s->pipeline.depth_write != 0))
		vkstream_pt_deferred_flush();
	compose_unlit();
	if (!vkstream_s->preparing && vkstream_decal_categories(vkstream_sky.category) &&
		vkstream_sky.category != DECAL_CATEGORY_TEXTURES)
	{
		struct draw_input draped_input;
		struct vertex_source draped_source;
		const struct draw_input *draw_in = decal_drape_terrain(input, &draped_input, &draped_source) ?
			&draped_input : input;
		draw_walk(draw_in);
	}
	else
		draw_walk(input);
	if (vkstream_sky.category == SKY_CATEGORY || vkstream_sky.category == SKY_LIGHT_CATEGORY)
		vkstream_glass_batch_flush();
	vkstream_sky_capture(input);
}

/* (M3) a map's preparation, with the light pass: a model's draw the
compose may light gets its two pipelines made with the rest, never first at
a frame (a hitch; a replay without the preparation compiled them then, for
minutes on b30's firefight): its material draw's (material_draw, its
evaluation in the pre-pass) and its colourless one (compose_model). Every
opaque model draw with a twin, whatever its material's class is yet: one
pipeline too many costs less than one made at a frame. Whether the compose
lights it in play (M7: its own colour's pipeline not made then, the view's
the pre-pass finds and its material's class a model's, compose_model) */
static int compose_prepare(const struct draw_input *input)
{
	const struct xgpu_stream_pipeline_define *definition = vkstream_s->definition;
	struct xgpu_stream_pipeline_define twin;

	if (!vkstream_s->preparing || !xgpu_vulkan_lt_mode() || !definition || !MATERIAL_TAGGED() ||
		(MATERIAL_KIND() != MATERIAL_KIND_MODEL && MATERIAL_KIND() != MATERIAL_KIND_FIRST_PERSON) ||
		vkstream_material_blended(definition))
		return 0;
	twin = *definition;
	if (!xgpu_stream_world_ao_twin(&twin))
		return 0;
	if (vkstream_pt_primary_preparing() &&
		(MATERIAL_KIND() == MATERIAL_KIND_MODEL || xgpu_vulkan_lt2_primary_mode() == 2))
	{
		vkstream_s->pt_lean_prepared = 1;
		vkstream_s->prepare_skipped++;
		vkstream_textures_bind();
		if (vkstream_debug_switch("HALO_LT_MASKING_DRAWN", &vkstream_material->masking_drawn) ||
			!vkstream_skip_model_motion_replay() ||
			(MATERIAL_KIND() == MATERIAL_KIND_FIRST_PERSON && !vkstream_skip_fp_motion_replay()))
		{
			vkstream_material->masking = 1;
			(void)vkstream_draw_pipeline(input, 0);
			vkstream_material->masking = 0;
		}
		else
		{
			vkstream_s->prepare_skipped++;
		}
		/* Mirrors are disabled in LT/PT (render.c: !lt_lights_pass_on()), so skip
		 * classic forward model pipelines even when prepass.twins == 0 (_part_mirror). */
		return vkstream_material_model_drawn(definition);
	}
	(void)vkstream_material_draw(input);
	vkstream_material->masking = 1;
	(void)vkstream_draw_pipeline(input, 0);
	vkstream_material->masking = 0;
	return vkstream_material_preparing() && vkstream_material_model_drawn(definition);
}


/* forward glass (the struct glass above): whether the draw being drawn
reflects its own mirror ray, with the light pass on (xgpu_spirv.c's
lt_glass): glass (its key's class: GLASS, or MIRROR, the level's glass of a
recording made before that class), the level's water (WATER), or a model's draw the pre-pass did not
draw (a blended pass of a model: xgpu_spirv_lt_reflection_pass_model) */
static int glass_draw(void)
{
	struct xgpu_pixel_program pixel;
	unsigned long reflection;

	if (!xgpu_vulkan_lt_mode() || !vkstream_s->definition || !vkstream_s->capabilities.ray_queries ||
		vkstream_s->definition->key.views != XGPU_MULTIVIEW_NONE)
		return 0;
	reflection = XGPU_RT_REFLECTION_OF(vkstream_s->definition->key.pixel.texture_modes);
	if (reflection == XGPU_RT_REFLECTION_GLASS || reflection == XGPU_RT_REFLECTION_MIRROR ||
		reflection == XGPU_RT_REFLECTION_WATER)
		return 1;
	if (reflection != XGPU_RT_REFLECTION_MODEL)
		return 0;
	vkstream_pixel_program_convert(&vkstream_s->definition->pixel_program, &pixel);
	return !xgpu_spirv_lt_reflection_pass_model(&pixel);
}

/* a glass draw's layer's variant drawn (or, a map prepared, made) with
the draw's own state, its entry the layer's (made again where its pipeline
id's definition changed) */
static int glass_layer_draw(const struct draw_input *input)
{
	uint32_t id = vkstream_s->pipeline_id;

	if (!vkstream_glass.entries)
	{
		vkstream_glass.entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*vkstream_glass.entries));
		vkstream_glass.definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*vkstream_glass.definitions));
		if (!vkstream_glass.entries || !vkstream_glass.definitions)
		{
			free(vkstream_glass.entries);
			free(vkstream_glass.definitions);
			vkstream_glass.entries = NULL;
			vkstream_glass.definitions = NULL;
			return 0;
		}
	}
	if (!id || id >= XGPU_STREAM_PIPELINES)
		return 0;
	if (memcmp(&vkstream_glass.definitions[id], vkstream_s->definition, sizeof(*vkstream_s->definition)))
	{
		vkstream_glass.definitions[id] = *vkstream_s->definition;
		memset(&vkstream_glass.entries[id], 0, sizeof(vkstream_glass.entries[id]));
	}
	vkstream_glass.drawing = &vkstream_glass.entries[id];
	vkstream_glass.making = 1;
	/* (made asynchronously on worker threads if a runtime miss occurs, unless
	exact/replay mode requires waiting: avoids 42-61 ms render-thread stalls) */
	vkstream_s->world_now = !vkstream_s->preparing && vkstream_world_waited();
	(void)vkstream_draw_pipeline(input, 0);
	vkstream_s->world_now = 0;
	vkstream_glass.making = 0;
	vkstream_glass.drawing = NULL;
	return vkstream_glass.entries[id].state == XGPU_STREAM_PIPELINE_MADE;
}

/* (lt2's glass layer: a target, sampled, and a storage image lt2's kernels
write, each texel they take cleared, so that it is cleared whole once a
submission, not at each glass or water draw: glass_trace's lt2 branch) */
static struct xgpu_vulkan_image *glass_layer_image(struct xgpu_vulkan_image *image, uint32_t width, uint32_t height)
{
	struct xgpu_vulkan_image_description description;

	if (image && xgpu_vulkan_image_description(image)->width == width &&
		xgpu_vulkan_image_description(image)->height == height)
		return image;
	xgpu_vulkan_image_destroy(image);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET | XGPU_VULKAN_USAGE_COMPUTE;
	description.width = width;
	description.height = height;
	description.depth_or_layers = 1;
	description.levels = 1;
	image = xgpu_vulkan_image_create(&description);
	/* (a device without storage on it: as before, a target alone) */
	return image ? image : vkstream_prepass_image(NULL, XGPU_VULKAN_FORMAT_RGBA32_UINT, width, height, 0);
}

/* the window's colour's storage copy (traced.screen: its format and size),
made again where it is another; NULL where this device has none */
struct xgpu_vulkan_image *vkstream_traced_screen(const struct xgpu_vulkan_image_description *size)
{
	if (!vkstream_traced.screen || xgpu_vulkan_image_description(vkstream_traced.screen)->width != size->width ||
		xgpu_vulkan_image_description(vkstream_traced.screen)->height != size->height ||
		xgpu_vulkan_image_description(vkstream_traced.screen)->format != size->format)
	{
		struct xgpu_vulkan_image_description description;

		xgpu_vulkan_image_destroy(vkstream_traced.screen);
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = size->format;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED | XGPU_VULKAN_USAGE_COMPUTE;
		description.width = size->width;
		description.height = size->height;
		description.depth_or_layers = 1;
		description.levels = 1;
		vkstream_traced.screen = xgpu_vulkan_image_create(&description);
	}
	return vkstream_traced.screen && xgpu_vulkan_image_storage(vkstream_traced.screen) ? vkstream_traced.screen : NULL;
}

/* Compute-writable screen acquisition for glass/water/camo/traced-glass passes:
   - DRAW_SCREEN_IN_PLACE: target->image already has STORAGE_BIT (zero copy-in/copy-back).
   - DRAW_SCREEN_PING_PONG: full-rect, unborrowed, non-pt_linear target with
     HALO_VULKAN_ZERO_COPY_SWAP=1 -> acquires storage-capable target->ping_pong so
     caller copies in once (and may read original color as refract/bg_src), then
     commits via vkstream_target_ping_pong_commit() with zero copy-back.
   - DRAW_SCREEN_SCRATCH: partial-rect / borrowed / pt_linear / swap disabled ->
     falls back to vkstream_traced_screen() with bounded copy-in + copy-back. */
enum
{
	DRAW_SCREEN_IN_PLACE = 0,
	DRAW_SCREEN_PING_PONG = 1,
	DRAW_SCREEN_SCRATCH = 2
};

static struct xgpu_vulkan_image *draw_compute_screen_acquire(struct stream_target *color_target,
	struct xgpu_vulkan_image *color, const struct xgpu_vulkan_image_description *size,
	const int32_t full_candidate_rect[4], int *out_mode)
{
	struct xgpu_vulkan_image *scratch;

	if (out_mode)
		*out_mode = DRAW_SCREEN_IN_PLACE;
	if (!color || !size || size->samples > 1 || size->depth_or_layers > 1)
		return NULL;
	if (xgpu_vulkan_image_storage(color))
		return color;
	if (color_target && color_target->image == color && full_candidate_rect &&
		vkstream_target_can_ping_pong(color_target, full_candidate_rect, 0))
	{
		struct xgpu_vulkan_image *pp = vkstream_target_ping_pong_acquire(color_target);

		if (pp && xgpu_vulkan_image_storage(pp))
		{
			if (out_mode)
				*out_mode = DRAW_SCREEN_PING_PONG;
			return pp;
		}
	}
	scratch = vkstream_traced_screen(size);
	if (scratch && out_mode)
		*out_mode = DRAW_SCREEN_SCRATCH;
	return scratch;
}

/* lt_reflection_texel reads alpha 2 as a multiplier on the authored cube.
Its fetch clamps to the image extent, so one texel serves the whole pane. */
static struct xgpu_vulkan_image *glass_fallback(uint32_t kind)
{
	static const float identity[4] = { 1.0f, 1.0f, 1.0f, 2.0f };

	if (kind != XGPU_RT_REFLECTION_GLASS)
		return NULL;
	if (!vkstream_glass.cube_ratio)
	{
		struct xgpu_vulkan_image_description description = { 0 };

		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA32F;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = description.depth_or_layers = description.levels = 1;
		vkstream_glass.cube_ratio = xgpu_vulkan_image_create(&description);
		if (vkstream_glass.cube_ratio)
			xgpu_vulkan_image_upload(vkstream_glass.cube_ratio, 0, 0, 0, 0, 0, 1, 1, 1, identity,
				sizeof(identity), sizeof(identity));
	}
	return vkstream_glass.cube_ratio;
}

/* When xgpu_vulkan_lt2_reflect_glass_own_rects() composites shader_transparent_glass's
   Fresnel reflection directly onto color in place and returns a 1x1 zero image, a pure
   additive RGB-only no-depth/stencil-write reflection draw adds (0,0,0) — a mathematical
   no-op. Skipping it avoids reopening a (color, depth) render pass and 3x 4K loads. */
static int glass_own_forward_is_noop(const struct xgpu_stream_pipeline_define *definition)
{
	static int refl_view = -1;
	const struct xgpu_stream_pipeline_key *key;

	if (!definition || vkstream_debug_switch("HALO_RT_REFLECTIONS_VIEW", &refl_view))
		return 0;
	key = &definition->key;
	if (!key->blend || key->blend_operation != XGPU_BLEND_ADD ||
		key->blend_destination != XGPU_BLEND_ONE)
		return 0;
	if ((key->color_mask & 8u) != 0u)
		return 0;
	if (key->depth_test && key->depth_write)
		return 0;
	if (key->stencil_test && key->stencil_write_mask &&
		(key->stencil_fail != XGPU_STENCIL_KEEP || key->stencil_depth_fail != XGPU_STENCIL_KEEP ||
		key->stencil_pass != XGPU_STENCIL_KEEP))
		return 0;
	if (vkstream_motion_writer(definition))
		return 0;
	return 1;
}

/* A glass draw reads the reflection traced from its layer. When the current
view has no such result, its original cube supplies the reflection. Returns 1
when glass's own reflection was already composited in place and the caller's
forward additive draw is a mathematical no-op. */
static int glass_trace(const struct draw_input *input, int is_glass)
{
	struct stream_target *color_target, *depth;
	struct xgpu_vulkan_image *color;
	const struct xgpu_vulkan_image_description *size;
	static const float zero[4];
	int32_t whole[1][4], rectangle[4], viewport[4];
	uint32_t kind;
	int axis, own_glass_done = 0;

	if (!is_glass)
		return 0;
	if (vkstream_s->preparing)
	{
		(void)glass_layer_draw(input);
		return 0;
	}
	if (vkstream_pending_clear.active)
		vkstream_pending_clear_flush(1, 1, 0);
	kind = XGPU_RT_REFLECTION_OF(vkstream_s->definition->key.pixel.texture_modes);
	color_target = vkstream_target_get(vkstream_s->color);
	color = color_target ? color_target->image : NULL;
	depth = vkstream_target_get(vkstream_s->depth);
	if (!color || !depth || !depth->image || depth->multisampled || vkstream_s->samples > 1 || vkstream_s->views > 1 ||
		!xgpu_vulkan_lt2_reflect_glass_ready())
	{
		xgpu_vulkan_lt_glass_set(glass_fallback(kind));
		return 0;
	}
	size = xgpu_vulkan_image_description(color);
	whole[0][0] = whole[0][1] = 0;
	whole[0][2] = (int32_t)size->width;
	whole[0][3] = (int32_t)size->height;
	if (!vkstream_glass.layer || xgpu_vulkan_image_description(vkstream_glass.layer)->width != size->width ||
		xgpu_vulkan_image_description(vkstream_glass.layer)->height != size->height)
	{
		vkstream_glass.layer = glass_layer_image(vkstream_glass.layer, size->width, size->height);
		vkstream_glass.clean = 0;
	}
	if (!vkstream_glass.layer)
	{
		xgpu_vulkan_lt_glass_set(glass_fallback(kind));
		return 0;
	}
	xgpu_vulkan_lt_glass_set(NULL);
	/* (the pass's window corners, within the window) */
	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = whole[0][axis + 2];

		rectangle[axis] = vkstream_glass.corners[axis] < 0 ? 0 : vkstream_glass.corners[axis] > extent ? extent : vkstream_glass.corners[axis];
		rectangle[axis + 2] = vkstream_glass.corners[axis + 2] < rectangle[axis] ? rectangle[axis] :
			vkstream_glass.corners[axis + 2] > extent ? extent : vkstream_glass.corners[axis + 2];
	}
	memcpy(viewport, rectangle, sizeof(viewport));
	/* (the glass's own mirror ray, lit from lt2's current frame) */
	{
		struct xgpu_vulkan_image *light = NULL;
		int keeps_clean = xgpu_vulkan_image_storage(vkstream_glass.layer);

		/* (the draw's own scissor, where the game bounds it (halo_draw_bounds):
		the layer cleared, drawn and traced there alone) */
		if (vkstream_s->dynamic.scissor[2] > 0 && vkstream_s->dynamic.scissor[3] > 0)
		{
			int32_t bound[4];

			bound[0] = vkstream_s->dynamic.scissor[0];
			bound[1] = vkstream_s->dynamic.scissor[1];
			bound[2] = vkstream_s->dynamic.scissor[0] + vkstream_s->dynamic.scissor[2];
			bound[3] = vkstream_s->dynamic.scissor[1] + vkstream_s->dynamic.scissor[3];
			for (axis = 0; axis < 2; axis++)
			{
				if (bound[axis] > rectangle[axis])
					rectangle[axis] = bound[axis];
				if (bound[axis + 2] < rectangle[axis + 2])
					rectangle[axis + 2] = bound[axis + 2];
			}
		}
		if (rectangle[2] > rectangle[0] && rectangle[3] > rectangle[1])
		{
			uint32_t occ_token;
			int layer_drawn;

			vkstream_coalesced_draw_flush();
			if (vkstream_pass_trace.active)
				vkstream_pt_pass_trace_mark("pre_glass_trace", vkstream_s->bound_color, vkstream_s->bound_depth, vkstream_sky.category);
			vkstream_s->bound_mode = -1;
			xgpu_vulkan_set_target_views(vkstream_glass.layer, depth->image, 0, 1);
			if (vkstream_pt_collapse_d3d8())
				xgpu_vulkan_pass_next_hint(XGPU_VK_HINT_DEPTH_READ_ONLY);
			/* (cleared whole once a submission: after, lt2's kernel clears each
			texel it takes, and a draw writes the layer nowhere else) */
			if (!keeps_clean || !vkstream_glass.clean || vkstream_glass.clean_serial != xgpu_vulkan_serial())
				xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS,
					zero, 1.0f, 0);
			vkstream_glass.clean = 0;
			/* (the level's water its own kernel: a ray a block of the
			lighting's resolution, no reflection scale) */
			/* (a glass's and a model's blended pass's anchored to classic's
			cube texel, as the opaque reflections are; not a mirror's, whose
			traced view is classic's own second view) */
			occ_token = xgpu_vulkan_occlusion_predicate_begin();
			layer_drawn = glass_layer_draw(input);
			vkstream_coalesced_draw_flush();
			xgpu_vulkan_occlusion_predicate_end(occ_token);
			if (!layer_drawn)
				xgpu_vulkan_occlusion_predicate_discard(occ_token);
			if (layer_drawn)
			{
				int water_under = kind == XGPU_RT_REFLECTION_WATER && xgpu_vulkan_pt_on() &&
					xgpu_vulkan_lt2_water_under_on();
				int screen_mode = DRAW_SCREEN_IN_PLACE;
				struct xgpu_vulkan_image *screen = (kind == XGPU_RT_REFLECTION_GLASS || water_under) ?
					draw_compute_screen_acquire(color_target, color, size, rectangle, &screen_mode) : NULL;
				int cond;

				if (vkstream_pass_trace.active)
					vkstream_pt_pass_trace_mark("glass_trace_layer", vkstream_glass.layer, depth->image, vkstream_sky.category);

				/* (glass's own (shader_transparent_glass): its reflection by
				glass's Fresnel added to the window here, the draw's own then
				none: xgpu_vulkan_lt2_reflect_glass_own; water in pure PT:
				physical underwater Beer-Lambert absorption + sunlit caustics
				applied right before water reflections are traced; runs in-place
				on color when color has STORAGE_BIT, or commits via zero-copy
				target ping-pong swap on full-rect targets without STORAGE_BIT) */
				if (screen && kind == XGPU_RT_REFLECTION_GLASS)
				{
					int32_t one[1][4];

					memcpy(one[0], rectangle, sizeof(one[0]));
					if (xgpu_vulkan_dlss_rr_linear_pending())
						xgpu_vulkan_dlss_rr_flush_linear(color);
					if (screen_mode != DRAW_SCREEN_IN_PLACE)
						xgpu_vulkan_image_copy_rectangle(color, 0, screen, rectangle);
					if (occ_token && xgpu_vulkan_pt_on() &&
						xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
						xgpu_vulkan_lt2_air_async_wait();
					cond = xgpu_vulkan_conditional_begin(occ_token);
					light = xgpu_vulkan_lt2_reflect_glass_own_rects(vkstream_glass.layer, (const int32_t (*)[4])one, 1u,
						viewport, screen);
					if (cond)
						xgpu_vulkan_conditional_end();
					if (light)
					{
						own_glass_done = 1;
						if (screen_mode == DRAW_SCREEN_PING_PONG)
						{
							if (vkstream_target_ping_pong_commit(color_target))
								color = color_target->image;
							else
								xgpu_vulkan_image_copy_rectangle(screen, 0, color, rectangle);
						}
						else if (screen_mode == DRAW_SCREEN_SCRATCH)
							xgpu_vulkan_image_copy_rectangle(screen, 0, color, rectangle);
					}
					vkstream_refraction.copied_from = NULL;
				}
				else if (screen && water_under)
				{
					struct xgpu_vulkan_image *refract_src = NULL;

					if (screen_mode == DRAW_SCREEN_PING_PONG)
					{
						xgpu_vulkan_image_copy_rectangle(color, 0, screen, rectangle);
						refract_src = color;
					}
					else
					{
						if (screen_mode == DRAW_SCREEN_SCRATCH)
							xgpu_vulkan_image_copy_rectangle(color, 0, screen, rectangle);
						refract_src = refraction_screen_copy_rect(color, size, rectangle);
					}
					if (occ_token && xgpu_vulkan_pt_on() &&
						xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
						xgpu_vulkan_lt2_air_async_wait();
					cond = xgpu_vulkan_conditional_begin(occ_token);
					light = xgpu_vulkan_lt2_reflect_water_pt(vkstream_glass.layer, rectangle, screen, refract_src);
					if (cond)
						xgpu_vulkan_conditional_end();
					if (light)
					{
						if (screen_mode == DRAW_SCREEN_PING_PONG)
						{
							if (vkstream_target_ping_pong_commit(color_target))
								color = color_target->image;
							else
								xgpu_vulkan_image_copy_rectangle(screen, 0, color, rectangle);
						}
						else if (screen_mode == DRAW_SCREEN_SCRATCH)
							xgpu_vulkan_image_copy_rectangle(screen, 0, color, rectangle);
					}
					vkstream_refraction.copied_from = NULL;
				}
				else if (kind == XGPU_RT_REFLECTION_WATER)
				{
					if (occ_token && xgpu_vulkan_pt_on() &&
						xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
						xgpu_vulkan_lt2_air_async_wait();
					cond = xgpu_vulkan_conditional_begin(occ_token);
					light = xgpu_vulkan_lt2_reflect_water(vkstream_glass.layer, rectangle);
					if (cond)
						xgpu_vulkan_conditional_end();
				}
				else
				{
					int32_t one[1][4];

					memcpy(one[0], rectangle, sizeof(one[0]));
					if (occ_token && xgpu_vulkan_pt_on() &&
						xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
						xgpu_vulkan_lt2_air_async_wait();
					cond = xgpu_vulkan_conditional_begin(occ_token);
					light = xgpu_vulkan_lt2_reflect_glass_rects(vkstream_glass.layer, (const int32_t (*)[4])one, 1u,
						viewport, kind != XGPU_RT_REFLECTION_MIRROR);
					if (cond)
						xgpu_vulkan_conditional_end();
				}
			}
			/* (the kernel took and cleared what the draw wrote: the layer
			clean for the next, in this submission) */
			vkstream_glass.clean = light && keeps_clean;
			vkstream_glass.clean_serial = xgpu_vulkan_serial();
		}
		xgpu_vulkan_lt_glass_set(light ? light : glass_fallback(kind));
	}
	if (own_glass_done && glass_own_forward_is_noop(vkstream_s->definition))
	{
		if (vkstream_target_get(vkstream_s->color))
			vkstream_target_get(vkstream_s->color)->written++;
		vkstream_s->bound_mode = -1;
		vkstream_pass_trace.glass_passes_skipped++;
		return 1;
	}
	vkstream_targets_bind();
	return 0;
}

/* ---------- batched single-pass frosted-glass & Covenant shield reflections

Consecutive alpha-sort-safe XGPU_RT_REFLECTION_GLASS or blended
XGPU_RT_REFLECTION_MODEL (Covenant shield / visor) draws that share the same
kind, target, depth test, and either have non-overlapping screen bounds or
belong to the same multi-part glass/shield object are queued here (up to
GLASS_BATCH_MAX, gated by HALO_GLASS_BATCH, default 1). On flush:
  Phase 1: bind (glass.layer, depth) ONCE, clear once if needed, record all N
           glass_layer_draw() calls in ONE render pass;
  Phase 2: run ONE LT2 reflection dispatch over the union batch_rect[4];
  Phase 3: rebind (color, depth) ONCE, bind glass_set, record all N forward
           draw_pipeline() calls in ONE render pass, then restore stream state. */
#define GLASS_BATCH_MAX 64u
#define GLASS_BATCH_ARENA_LIMIT (16u << 20)

struct glass_batch_entry
{
	uint32_t pipeline_id;
	const struct xgpu_stream_pipeline_define *definition;
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_stream_draw_uniforms uniforms;
	uint32_t uniforms_serial;
	float constants[2 * XGPU_STREAM_PREVIOUS_CONSTANTS][4];
	uint8_t has_previous_constants;
	struct host_render_texture_stage stages[XGPU_STREAM_TEXTURE_STAGES];
	uint8_t border[XGPU_STREAM_TEXTURE_STAGES];
	struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES];
	uint32_t textures_serial;
	struct xgpu_vulkan_attribute attributes[16];
	uint16_t strides[16];
	uint32_t present;
	struct vertex_source sources[16];
	uint32_t stream_data_offset[16];
	uint8_t stream_has_data[16];
	float values[16][4];
	uint16_t integers;
	uint32_t primitive, count;
	uint8_t has_indices;
	uint32_t indices_offset;
	struct xgpu_vulkan_range index_range;
	int32_t vertex_offset;
	int32_t rectangle[4];
	uint8_t is_glass;
};

struct glass_batch_saved
{
	uint32_t pipeline_id;
	const struct xgpu_stream_pipeline_define *definition;
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_stream_draw_uniforms uniforms;
	uint32_t uniforms_serial;
	int uniforms_set, uniforms_dirty;
	uint32_t uniforms_dirty_mask;
	float constants[2 * XGPU_STREAM_PREVIOUS_CONSTANTS][4];
	struct host_render_texture_stage stages[XGPU_STREAM_TEXTURE_STAGES];
	uint8_t border[XGPU_STREAM_TEXTURE_STAGES];
	struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES];
	unsigned int textures_dirty;
	int feedback_bound;
	uint32_t textures_serial;
	uint32_t color, depth, samples, views, base;
	int hud_group;
	uint32_t sky_category;
	int motion_objects;
};

static struct
{
	struct glass_batch_entry *entries;
	struct glass_batch_saved *saved;
	unsigned char *arena;
	uint32_t arena_used, arena_capacity;
	uint32_t count;
	uint32_t kind;
	uint32_t color_id, depth_id, samples, views, base;
	int hud_group;
	struct xgpu_vulkan_image *color_image, *depth_image;
	uint8_t depth_test, depth_function;
	uint32_t category;
	int motion_objects;
	int32_t rect[4], viewport[4];
} glass_batch;

/* Merge overlapping (or within pad pixels) entry rectangles into strictly disjoint
clusters so batched distant panes do not trace/scan the empty gap between them. */
static uint32_t glass_batch_cluster_rects(const struct glass_batch_entry *entries, uint32_t count,
	int32_t pad, int32_t out[][4])
{
	uint32_t n = 0, i, j;
	int merged;

	for (i = 0; i < count && n < GLASS_BATCH_MAX; i++)
	{
		if (!entries[i].is_glass ||
			entries[i].rectangle[2] <= entries[i].rectangle[0] ||
			entries[i].rectangle[3] <= entries[i].rectangle[1])
			continue;
		memcpy(out[n++], entries[i].rectangle, sizeof(out[0]));
	}
	do
	{
		merged = 0;
		for (i = 0; i < n; i++)
		{
			for (j = i + 1; j < n; j++)
			{
				if (out[i][0] - pad < out[j][2] && out[j][0] - pad < out[i][2] &&
					out[i][1] - pad < out[j][3] && out[j][1] - pad < out[i][3])
				{
					if (out[j][0] < out[i][0])
						out[i][0] = out[j][0];
					if (out[j][1] < out[i][1])
						out[i][1] = out[j][1];
					if (out[j][2] > out[i][2])
						out[i][2] = out[j][2];
					if (out[j][3] > out[i][3])
						out[i][3] = out[j][3];
					memcpy(out[j], out[n - 1], sizeof(out[0]));
					n--;
					merged = 1;
					break;
				}
			}
			if (merged)
				break;
		}
	} while (merged);
	return n;
}

static int glass_batch_enabled(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *env = getenv("HALO_GLASS_BATCH");

		enabled = !env || !*env || strcmp(env, "0") != 0;
	}
	return enabled;
}

static int glass_batch_arena_push(const void *data, uint32_t bytes, uint32_t *offset_out)
{
	uint32_t aligned = (glass_batch.arena_used + 15u) & ~15u;
	uint32_t needed;

	if (!bytes)
	{
		*offset_out = aligned;
		return 1;
	}
	if (bytes > GLASS_BATCH_ARENA_LIMIT || aligned > GLASS_BATCH_ARENA_LIMIT - bytes)
		return 0;
	needed = aligned + bytes;
	if (needed > glass_batch.arena_capacity)
	{
		uint32_t cap = glass_batch.arena_capacity ? glass_batch.arena_capacity : 65536u;
		unsigned char *grown;

		while (cap < needed)
		{
			if (cap >= GLASS_BATCH_ARENA_LIMIT)
			{
				cap = GLASS_BATCH_ARENA_LIMIT;
				break;
			}
			cap *= 2u;
		}
		if (cap < needed)
			return 0;
		grown = realloc(glass_batch.arena, cap);
		if (!grown)
			return 0;
		glass_batch.arena = grown;
		glass_batch.arena_capacity = cap;
	}
	memcpy(glass_batch.arena + aligned, data, bytes);
	glass_batch.arena_used = needed;
	*offset_out = aligned;
	return 1;
}

static void glass_batch_apply(const struct glass_batch_entry *entry, const struct glass_batch_entry *prev)
{
	size_t const_bytes = entry->has_previous_constants ? sizeof(vkstream_s->constants) :
		(size_t)XGPU_STREAM_PREVIOUS_CONSTANTS * sizeof(vkstream_s->constants[0]);

	vkstream_s->pipeline_id = entry->pipeline_id;
	vkstream_s->definition = entry->definition;
	vkstream_s->pipeline = entry->pipeline;
	if (!prev || memcmp(&vkstream_s->dynamic, &entry->dynamic, sizeof(vkstream_s->dynamic)) != 0)
	{
		vkstream_s->dynamic = entry->dynamic;
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_BLEND | UNIFORMS_DIRTY_VR | UNIFORMS_DIRTY_DEPTH_BIAS;
		vkstream_s->uniforms_dirty = 1;
		vkstream_s->effect_valid = 0;
		vkstream_s->uniforms_effect = 0;
	}
	if (!prev || vkstream_s->uniforms_serial != entry->uniforms_serial ||
		memcmp(&vkstream_s->uniforms, &entry->uniforms, sizeof(vkstream_s->uniforms)) != 0)
	{
		vkstream_s->uniforms = entry->uniforms;
		vkstream_s->uniforms_serial = entry->uniforms_serial;
		vkstream_s->uniforms_set = 1;
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_BASE | UNIFORMS_DIRTY_MATERIAL | UNIFORMS_DIRTY_DEPTH_BIAS;
		vkstream_s->uniforms_dirty = 1;
	}
	if (!prev || prev->has_previous_constants != entry->has_previous_constants ||
		memcmp(vkstream_s->constants, entry->constants, const_bytes) != 0)
	{
		memcpy(vkstream_s->constants, entry->constants, const_bytes);
		vkstream_s->constants_changed[0] = vkstream_s->constants_changed[1] = vkstream_s->constants_changed[2] = ~(uint64_t)0;
		vkstream_s->constants_both_uploaded = 0;
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_LIGHTS;
		vkstream_s->uniforms_dirty = 1;
		vkstream_s->effect_valid = 0;
	}
	if (!prev || vkstream_s->textures_serial != entry->textures_serial ||
		memcmp(vkstream_s->stages, entry->stages, sizeof(vkstream_s->stages)) != 0 ||
		memcmp(vkstream_s->border, entry->border, sizeof(vkstream_s->border)) != 0)
	{
		memcpy(vkstream_s->stages, entry->stages, sizeof(vkstream_s->stages));
		memcpy(vkstream_s->border, entry->border, sizeof(vkstream_s->border));
		memcpy(vkstream_s->textures, entry->textures, sizeof(vkstream_s->textures));
		vkstream_s->textures_dirty = 0;
		vkstream_s->feedback_bound = 0;
		vkstream_s->textures_serial = entry->textures_serial;
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_SAMPLERS;
		vkstream_s->uniforms_dirty = 1;
	}
}

static void glass_batch_make_input(struct glass_batch_entry *entry, struct draw_input *input)
{
	uint32_t s;

	memset(input, 0, sizeof(*input));
	for (s = 0; s < 16; s++)
	{
		if (entry->stream_has_data[s])
			entry->sources[s].data = glass_batch.arena + entry->stream_data_offset[s];
	}
	input->attributes = entry->attributes;
	input->strides = entry->strides;
	input->present = entry->present;
	input->sources = entry->sources;
	input->values = (const float (*)[4])entry->values;
	input->integers = entry->integers;
	input->primitive = entry->primitive;
	input->count = entry->count;
	input->indices = entry->has_indices ? (const uint16_t *)(glass_batch.arena + entry->indices_offset) : NULL;
	input->index_range = entry->index_range;
	input->vertex_offset = entry->vertex_offset;
}

void vkstream_glass_batch_flush(void)
{
	uint32_t count;
	uint32_t kind = glass_batch.kind;
	struct stream_target *color_target;
	struct xgpu_vulkan_image *color, *old_color = NULL;
	struct xgpu_vulkan_image *depth_image = glass_batch.depth_image;
	struct xgpu_vulkan_image *light = NULL;
	const struct xgpu_vulkan_image_description *size;
	struct glass_batch_saved *saved = glass_batch.saved;
	static const float zero[4];
	int32_t whole[1][4], batch_rect[4], batch_viewport[4];
	int keeps_clean, any_layer = 0, own_glass_done = 0, target_swapped = 0;
	uint32_t i;

	pt_camo_batch_flush();
	count = glass_batch.count;
	if (!count)
		return;
	color_target = vkstream_target_get(glass_batch.color_id);
	color = color_target && color_target->image ? color_target->image : glass_batch.color_image;
	if (!color)
	{
		glass_batch.count = 0;
		glass_batch.arena_used = 0;
		return;
	}
	if (vkstream_pending_clear.active)
		vkstream_pending_clear_flush(1, 1, 0);
	glass_batch.count = 0;
	memcpy(batch_rect, glass_batch.rect, sizeof(batch_rect));
	memcpy(batch_viewport, glass_batch.viewport, sizeof(batch_viewport));

	/* Snapshot live stream state (may already hold the next non-glass draw's state)
	so replaying the batch never clobbers subsequent draws. */
	saved->pipeline_id = vkstream_s->pipeline_id;
	saved->definition = vkstream_s->definition;
	saved->pipeline = vkstream_s->pipeline;
	saved->dynamic = vkstream_s->dynamic;
	saved->uniforms = vkstream_s->uniforms;
	saved->uniforms_serial = vkstream_s->uniforms_serial;
	saved->uniforms_set = vkstream_s->uniforms_set;
	saved->uniforms_dirty = vkstream_s->uniforms_dirty;
	saved->uniforms_dirty_mask = vkstream_s->uniforms_dirty_mask;
	memcpy(saved->constants, vkstream_s->constants, sizeof(saved->constants));
	memcpy(saved->stages, vkstream_s->stages, sizeof(saved->stages));
	memcpy(saved->border, vkstream_s->border, sizeof(saved->border));
	memcpy(saved->textures, vkstream_s->textures, sizeof(saved->textures));
	saved->textures_dirty = vkstream_s->textures_dirty;
	saved->feedback_bound = vkstream_s->feedback_bound;
	saved->textures_serial = vkstream_s->textures_serial;
	saved->color = vkstream_s->color;
	saved->depth = vkstream_s->depth;
	saved->samples = vkstream_s->samples;
	saved->views = vkstream_s->views;
	saved->base = vkstream_s->base;
	saved->hud_group = vkstream_s->hud_group;
	saved->sky_category = vkstream_sky.category;
	saved->motion_objects = vkstream_motion.objects;

	vkstream_s->color = glass_batch.color_id;
	vkstream_s->depth = glass_batch.depth_id;
	vkstream_s->samples = glass_batch.samples;
	vkstream_s->views = glass_batch.views;
	vkstream_s->base = glass_batch.base;
	vkstream_s->hud_group = glass_batch.hud_group;
	vkstream_sky.category = glass_batch.category;
	vkstream_motion.objects = glass_batch.motion_objects;

	size = xgpu_vulkan_image_description(color);
	whole[0][0] = whole[0][1] = 0;
	whole[0][2] = (int32_t)size->width;
	whole[0][3] = (int32_t)size->height;
	keeps_clean = vkstream_glass.layer && xgpu_vulkan_image_storage(vkstream_glass.layer);

	xgpu_vulkan_lt_glass_set(NULL);

	/* Phase 1: bind (glass.layer, depth) ONCE, clear once if needed, record all N
	glass_layer_draw() calls in ONE single render pass. */
	if (vkstream_glass.layer && batch_rect[2] > batch_rect[0] && batch_rect[3] > batch_rect[1])
	{
		uint32_t occ_token;

		vkstream_coalesced_draw_flush();
		if (vkstream_pass_trace.active)
			vkstream_pt_pass_trace_mark("pre_glass_batch", vkstream_s->bound_color, vkstream_s->bound_depth, vkstream_sky.category);
		vkstream_s->bound_mode = 3;
		vkstream_s->bound_color = vkstream_glass.layer;
		vkstream_s->bound_depth = depth_image;
		vkstream_s->bound_base = 0;
		vkstream_s->bound_views = 1;
		xgpu_vulkan_set_target_views(vkstream_glass.layer, depth_image, 0, 1);
		if (vkstream_pt_collapse_d3d8())
			xgpu_vulkan_pass_next_hint(XGPU_VK_HINT_DEPTH_READ_ONLY);
		if (!keeps_clean || !vkstream_glass.clean || vkstream_glass.clean_serial != xgpu_vulkan_serial())
			xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS,
				zero, 1.0f, 0);
		vkstream_glass.clean = 0;
		occ_token = xgpu_vulkan_occlusion_predicate_begin();
		{
			const struct glass_batch_entry *prev_applied = NULL;

			for (i = 0; i < count; i++)
			{
				struct draw_input input;

				if (!glass_batch.entries[i].is_glass)
					continue;
				glass_batch_apply(&glass_batch.entries[i], prev_applied);
				prev_applied = &glass_batch.entries[i];
				glass_batch_make_input(&glass_batch.entries[i], &input);
				if (glass_layer_draw(&input))
					any_layer = 1;
			}
		}
		vkstream_coalesced_draw_flush();
		xgpu_vulkan_occlusion_predicate_end(occ_token);
		if (!any_layer)
			xgpu_vulkan_occlusion_predicate_discard(occ_token);
		if (vkstream_pass_trace.active)
			vkstream_pt_pass_trace_mark("glass_batch_p1", vkstream_glass.layer, depth_image, glass_batch.category);

		/* Phase 2: ONE single LT2 reflection section over disjoint cluster rects (or union batch_rect). */
		if (any_layer)
		{
			int water_under = kind == XGPU_RT_REFLECTION_WATER && xgpu_vulkan_pt_on() &&
				xgpu_vulkan_lt2_water_under_on();
			int screen_mode = DRAW_SCREEN_IN_PLACE;
			struct xgpu_vulkan_image *screen = NULL;
			int32_t clusters[GLASS_BATCH_MAX][4];
			int32_t pad = (kind == XGPU_RT_REFLECTION_GLASS && size->samples <= 1 && size->depth_or_layers <= 1) ? 4 : 16;
			uint32_t rect_count = 1u, c;
			int cond;

			if (count > 1u && kind != XGPU_RT_REFLECTION_WATER)
			{
				uint32_t cn = glass_batch_cluster_rects(glass_batch.entries, count, pad, clusters);
				uint64_t union_area = (uint64_t)(batch_rect[2] - batch_rect[0]) *
					(uint64_t)(batch_rect[3] - batch_rect[1]);
				uint64_t sum_area = 0;

				for (c = 0; c < cn; c++)
					sum_area += (uint64_t)(clusters[c][2] - clusters[c][0]) *
						(uint64_t)(clusters[c][3] - clusters[c][1]);
				if (cn > 1u && sum_area * 4u < union_area * 3u)
					rect_count = cn;
			}
			if (rect_count == 1u)
				memcpy(clusters[0], batch_rect, sizeof(clusters[0]));

			if (kind == XGPU_RT_REFLECTION_GLASS || water_under)
			{
				const int32_t *full_candidate = water_under ? batch_rect :
					(rect_count == 1u ? clusters[0] : NULL);

				screen = draw_compute_screen_acquire(color_target, color, size, full_candidate, &screen_mode);
			}

			if (screen && kind == XGPU_RT_REFLECTION_GLASS)
			{
				if (xgpu_vulkan_dlss_rr_linear_pending())
					xgpu_vulkan_dlss_rr_flush_linear(color);
				if (screen_mode == DRAW_SCREEN_PING_PONG)
					xgpu_vulkan_image_copy_rectangle(color, 0, screen, clusters[0]);
				else if (screen_mode == DRAW_SCREEN_SCRATCH)
				{
					for (c = 0; c < rect_count; c++)
						xgpu_vulkan_image_copy_rectangle(color, 0, screen, clusters[c]);
				}
				if (occ_token && xgpu_vulkan_pt_on() &&
					xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
					xgpu_vulkan_lt2_air_async_wait();
				cond = xgpu_vulkan_conditional_begin(occ_token);
				light = xgpu_vulkan_lt2_reflect_glass_own_rects(vkstream_glass.layer, (const int32_t (*)[4])clusters,
					rect_count, batch_viewport, screen);
				if (cond)
					xgpu_vulkan_conditional_end();
				if (light)
				{
					own_glass_done = 1;
					if (screen_mode == DRAW_SCREEN_PING_PONG)
					{
						if (vkstream_target_ping_pong_commit(color_target))
						{
							old_color = color;
							color = color_target->image;
							target_swapped = 1;
						}
						else
							xgpu_vulkan_image_copy_rectangle(screen, 0, color, clusters[0]);
					}
					else if (screen_mode == DRAW_SCREEN_SCRATCH)
					{
						for (c = 0; c < rect_count; c++)
							xgpu_vulkan_image_copy_rectangle(screen, 0, color, clusters[c]);
					}
				}
				vkstream_refraction.copied_from = NULL;
			}
			else if (screen && water_under)
			{
				struct xgpu_vulkan_image *refract_src = NULL;

				if (screen_mode == DRAW_SCREEN_PING_PONG)
				{
					xgpu_vulkan_image_copy_rectangle(color, 0, screen, batch_rect);
					refract_src = color;
				}
				else
				{
					if (screen_mode == DRAW_SCREEN_SCRATCH)
						xgpu_vulkan_image_copy_rectangle(color, 0, screen, batch_rect);
					refract_src = refraction_screen_copy_rect(color, size, batch_rect);
				}
				if (occ_token && xgpu_vulkan_pt_on() &&
					xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
					xgpu_vulkan_lt2_air_async_wait();
				cond = xgpu_vulkan_conditional_begin(occ_token);
				light = xgpu_vulkan_lt2_reflect_water_pt(vkstream_glass.layer, batch_rect, screen, refract_src);
				if (cond)
					xgpu_vulkan_conditional_end();
				if (light)
				{
					if (screen_mode == DRAW_SCREEN_PING_PONG)
					{
						if (vkstream_target_ping_pong_commit(color_target))
						{
							old_color = color;
							color = color_target->image;
							target_swapped = 1;
						}
						else
							xgpu_vulkan_image_copy_rectangle(screen, 0, color, batch_rect);
					}
					else if (screen_mode == DRAW_SCREEN_SCRATCH)
						xgpu_vulkan_image_copy_rectangle(screen, 0, color, batch_rect);
				}
				vkstream_refraction.copied_from = NULL;
			}
			else if (kind == XGPU_RT_REFLECTION_WATER)
			{
				if (occ_token && xgpu_vulkan_pt_on() &&
					xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
					xgpu_vulkan_lt2_air_async_wait();
				cond = xgpu_vulkan_conditional_begin(occ_token);
				light = xgpu_vulkan_lt2_reflect_water(vkstream_glass.layer, batch_rect);
				if (cond)
					xgpu_vulkan_conditional_end();
			}
			else
			{
				if (occ_token && xgpu_vulkan_pt_on() &&
					xgpu_vulkan_async_stage_in_flight(XGPU_VULKAN_ASYNC_STAGE_POST))
					xgpu_vulkan_lt2_air_async_wait();
				cond = xgpu_vulkan_conditional_begin(occ_token);
				light = xgpu_vulkan_lt2_reflect_glass_rects(vkstream_glass.layer, (const int32_t (*)[4])clusters,
					rect_count, batch_viewport, 1);
				if (cond)
					xgpu_vulkan_conditional_end();
			}
		}
		vkstream_glass.clean = light && keeps_clean;
		vkstream_glass.clean_serial = xgpu_vulkan_serial();
	}

	/* Phase 3: rebind (color, depth) ONCE, bind glass_set, record non-noop forward
	draw_pipeline() calls in ONE single render pass. When Phase 2 already composited
	all XGPU_RT_REFLECTION_GLASS panes in place and no interleaved diffuse draws remain,
	skip Phase 3 entirely (saves 1 full render pass + 3x 4K attachment loads). */
	xgpu_vulkan_lt_glass_set(light ? light : glass_fallback(kind));
	{
		uint32_t phase3_draws = 0;

		for (i = 0; i < count; i++)
		{
			if (own_glass_done && glass_batch.entries[i].is_glass &&
				glass_own_forward_is_noop(glass_batch.entries[i].definition))
				continue;
			phase3_draws++;
		}
		if (phase3_draws == 0)
		{
			if (vkstream_target_get(glass_batch.color_id))
				vkstream_target_get(glass_batch.color_id)->written++;
			vkstream_s->bound_mode = -1;
			vkstream_pass_trace.glass_passes_skipped++;
		}
		else
		{
			const struct glass_batch_entry *prev_applied = NULL;

			vkstream_s->bound_mode = -1;
			vkstream_targets_bind();
			for (i = 0; i < count; i++)
			{
				struct draw_input input;

				if (own_glass_done && glass_batch.entries[i].is_glass &&
					glass_own_forward_is_noop(glass_batch.entries[i].definition))
					continue;
				glass_batch_apply(&glass_batch.entries[i], prev_applied);
				prev_applied = &glass_batch.entries[i];
				glass_batch_make_input(&glass_batch.entries[i], &input);
				if (!glass_batch.entries[i].is_glass && pt_plasma_shield_try_draw(&input))
					continue;
				(void)vkstream_draw_pipeline(&input, 0);
			}
			vkstream_coalesced_draw_flush();
			if (vkstream_pass_trace.active)
				vkstream_pt_pass_trace_mark("glass_batch_p3", color, depth_image, glass_batch.category);
		}
	}

	/* Restore stream's exact pre-flush state so subsequent draws never see stale state. */
	vkstream_s->pipeline_id = saved->pipeline_id;
	vkstream_s->definition = saved->definition;
	vkstream_s->pipeline = saved->pipeline;
	vkstream_s->dynamic = saved->dynamic;
	vkstream_s->uniforms = saved->uniforms;
	vkstream_s->uniforms_serial = saved->uniforms_serial;
	vkstream_s->uniforms_set = saved->uniforms_set;
	vkstream_s->uniforms_dirty = 1;
	vkstream_s->uniforms_dirty_mask = UNIFORMS_DIRTY_ALL;
	memcpy(vkstream_s->constants, saved->constants, sizeof(vkstream_s->constants));
	vkstream_s->constants_changed[0] = vkstream_s->constants_changed[1] = vkstream_s->constants_changed[2] = ~(uint64_t)0;
	vkstream_s->constants_both_uploaded = 0;
	vkstream_s->effect_valid = 0;
	vkstream_s->uniforms_effect = 0;
	memcpy(vkstream_s->stages, saved->stages, sizeof(vkstream_s->stages));
	memcpy(vkstream_s->border, saved->border, sizeof(vkstream_s->border));
	memcpy(vkstream_s->textures, saved->textures, sizeof(vkstream_s->textures));
	vkstream_s->feedback_bound = saved->feedback_bound;
	vkstream_s->textures_dirty = vkstream_s->textures_serial != saved->textures_serial ? TEXTURES_ALL : saved->textures_dirty;
	if (target_swapped)
	{
		uint32_t s;

		for (s = 0; s < XGPU_VULKAN_TEXTURES; s++)
		{
			if (vkstream_s->textures[s].image == old_color)
				vkstream_s->textures[s].image = color;
		}
		vkstream_s->textures_dirty = TEXTURES_ALL;
	}
	vkstream_s->textures_serial = saved->textures_serial;
	vkstream_s->color = saved->color;
	vkstream_s->depth = saved->depth;
	vkstream_s->samples = saved->samples;
	vkstream_s->views = saved->views;
	vkstream_s->base = saved->base;
	vkstream_s->hud_group = saved->hud_group;
	vkstream_sky.category = saved->sky_category;
	vkstream_motion.objects = saved->motion_objects;
	if (saved->color != glass_batch.color_id || saved->depth != glass_batch.depth_id ||
		saved->samples != glass_batch.samples || saved->views != glass_batch.views ||
		saved->base != glass_batch.base || saved->hud_group != glass_batch.hud_group)
		vkstream_s->bound_mode = -1;
	glass_batch.arena_used = 0;
}

static int glass_batch_can_append(uint32_t kind, struct xgpu_vulkan_image *color,
	struct xgpu_vulkan_image *depth_image, const int32_t rectangle[4])
{
	uint32_t i;

	if (glass_batch.count >= GLASS_BATCH_MAX || glass_batch.kind != kind)
		return 0;
	if (glass_batch.color_id != vkstream_s->color || glass_batch.depth_id != vkstream_s->depth ||
		glass_batch.color_image != color || glass_batch.depth_image != depth_image ||
		glass_batch.samples != vkstream_s->samples || glass_batch.views != vkstream_s->views ||
		glass_batch.base != vkstream_s->base || glass_batch.hud_group != vkstream_s->hud_group ||
		glass_batch.category != vkstream_sky.category || glass_batch.motion_objects != vkstream_motion.objects)
		return 0;
	if (glass_batch.depth_test != vkstream_s->definition->key.depth_test ||
		glass_batch.depth_function != vkstream_s->definition->key.depth_function)
		return 0;
	/* Consecutive forward glass panes (XGPU_RT_REFLECTION_GLASS) draw into glass.layer with
	their own per-entry state and composite reflections in one batched LT2 dispatch, avoiding
	4-6 redundant full-screen lt2_reflect_glass.comp dispatches when Halo omits per-pane scissors. */
	if (kind == XGPU_RT_REFLECTION_GLASS)
		return 1;
	/* Wave 21C: batch coplanar disjoint BSP water clusters sharing the same water
	   shader, bumpmap target, reflection cubemap, ripple constants, and plane tint
	   into a single glass.layer pass + single water_under/reflect_water_pt dispatch. */
	if (kind == XGPU_RT_REFLECTION_WATER)
	{
		const struct glass_batch_entry *first = &glass_batch.entries[0];

		return vkstream_s->pipeline_id == first->pipeline_id &&
			vkstream_s->stages[0].stage.source == first->stages[0].stage.source &&
			vkstream_s->stages[0].stage.target == first->stages[0].stage.target &&
			!memcmp(&vkstream_s->stages[3].stage, &first->stages[3].stage, sizeof(first->stages[3].stage)) &&
			!memcmp(vkstream_s->constants[XGPU_VERTEX_CONSTANT_BIAS - 84],
				first->constants[XGPU_VERTEX_CONSTANT_BIAS - 84],
				3 * sizeof(first->constants[0])) &&
			!memcmp(vkstream_s->uniforms.ps_c0[0], first->uniforms.ps_c0[0], sizeof(first->uniforms.ps_c0[0]));
	}
	for (i = 0; i < glass_batch.count; i++)
	{
		const struct glass_batch_entry *prev = &glass_batch.entries[i];
		int overlaps = rectangle[0] < prev->rectangle[2] && prev->rectangle[0] < rectangle[2] &&
			rectangle[1] < prev->rectangle[3] && prev->rectangle[1] < rectangle[3];

		if (!overlaps)
			continue;
		/* Overlapping bounds: only batch if both draws belong to the same multi-part
		glass/shield object (never merge two distinct overlapping translucent panes). */
		if (vkstream_s->uniforms.world_ao[2] > 0.5f && vkstream_s->uniforms.world_ao[2] == prev->uniforms.world_ao[2])
			continue;
		if (vkstream_s->pipeline_id == prev->pipeline_id &&
			!memcmp(vkstream_s->dynamic.scissor, prev->dynamic.scissor, sizeof(vkstream_s->dynamic.scissor)) &&
			!memcmp(&vkstream_s->uniforms, &prev->uniforms, sizeof(vkstream_s->uniforms)))
			continue;
		if (kind == XGPU_RT_REFLECTION_MODEL && vkstream_s->pipeline_id == prev->pipeline_id &&
			!memcmp(vkstream_s->dynamic.scissor, prev->dynamic.scissor, sizeof(vkstream_s->dynamic.scissor)) &&
			!memcmp(vkstream_s->uniforms.material, prev->uniforms.material, sizeof(vkstream_s->uniforms.material)) &&
			!memcmp(vkstream_s->constants[0], prev->constants[0], 4 * sizeof(vkstream_s->constants[0])))
			continue;
		return 0;
	}
	return 1;
}

static int glass_batch_enqueue(const struct draw_input *input, int is_glass)
{
	struct stream_target *depth;
	struct xgpu_vulkan_image *color;
	const struct xgpu_vulkan_image_description *size;
	const struct xgpu_stream_pipeline_key *key;
	struct glass_batch_entry *entry;
	int32_t rectangle[4], viewport[4];
	uint32_t kind, saved_arena, s;
	int axis;

	if (!glass_batch_enabled() || vkstream_s->preparing || !is_glass ||
		!vkstream_s->pipeline_id || vkstream_s->pipeline_id >= XGPU_STREAM_PIPELINES || !vkstream_s->definition || !input->count)
		return 0;
	key = &vkstream_s->definition->key;
	kind = XGPU_RT_REFLECTION_OF(key->pixel.texture_modes);
	if (kind != XGPU_RT_REFLECTION_GLASS && kind != XGPU_RT_REFLECTION_MODEL &&
		!(kind == XGPU_RT_REFLECTION_WATER && vkstream_pt_collapse_d3d8() &&
			vkstream_pt_primary_active() && vkstream_sky.category == WATER_CATEGORY))
		return 0;
	/* Never batch draws that modify depth or stencil (Phase 1 disables depth/stencil writes),
	   except coplanar disjoint water clusters whose base_map already wrote depth or whose
	   Phase 3 forward draw writes depth in exact order. */
	if (kind != XGPU_RT_REFLECTION_WATER && key->depth_test && key->depth_write)
		return 0;
	if (key->stencil_test && key->stencil_write_mask &&
		(key->stencil_fail != XGPU_STENCIL_KEEP || key->stencil_depth_fail != XGPU_STENCIL_KEEP ||
		key->stencil_pass != XGPU_STENCIL_KEEP))
		return 0;
	/* Never batch draws that sample a render target (e.g. feedback copy of color),
	   except water's bumpmap render target (stage != current color). */
	for (s = 0; s < XGPU_STREAM_TEXTURE_STAGES; s++)
	{
		if (vkstream_s->stages[s].stage.source == _source_target &&
			!(kind == XGPU_RT_REFLECTION_WATER && vkstream_s->stages[s].stage.target != vkstream_s->color))
			return 0;
	}
	color = vkstream_target_image(vkstream_s->color);
	depth = vkstream_target_get(vkstream_s->depth);
	if (!color || !depth || !depth->image || depth->multisampled || vkstream_s->samples > 1 || vkstream_s->views > 1 ||
		!xgpu_vulkan_lt2_reflect_glass_ready())
		return 0;
	size = xgpu_vulkan_image_description(color);
	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? size->height : size->width);

		rectangle[axis] = vkstream_glass.corners[axis] < 0 ? 0 : vkstream_glass.corners[axis] > extent ? extent : vkstream_glass.corners[axis];
		rectangle[axis + 2] = vkstream_glass.corners[axis + 2] < rectangle[axis] ? rectangle[axis] :
			vkstream_glass.corners[axis + 2] > extent ? extent : vkstream_glass.corners[axis + 2];
	}
	memcpy(viewport, rectangle, sizeof(viewport));
	if (vkstream_s->dynamic.scissor[2] > 0 && vkstream_s->dynamic.scissor[3] > 0)
	{
		int32_t bound[4];

		bound[0] = vkstream_s->dynamic.scissor[0];
		bound[1] = vkstream_s->dynamic.scissor[1];
		bound[2] = vkstream_s->dynamic.scissor[0] + vkstream_s->dynamic.scissor[2];
		bound[3] = vkstream_s->dynamic.scissor[1] + vkstream_s->dynamic.scissor[3];
		for (axis = 0; axis < 2; axis++)
		{
			if (bound[axis] > rectangle[axis])
				rectangle[axis] = bound[axis];
			if (bound[axis + 2] < rectangle[axis + 2])
				rectangle[axis + 2] = bound[axis + 2];
		}
	}
	if (rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
		return 0;
	if (!glass_batch.entries)
	{
		glass_batch.entries = calloc(GLASS_BATCH_MAX, sizeof(*glass_batch.entries));
		glass_batch.saved = calloc(1, sizeof(*glass_batch.saved));
		if (!glass_batch.entries || !glass_batch.saved)
		{
			free(glass_batch.entries);
			free(glass_batch.saved);
			glass_batch.entries = NULL;
			glass_batch.saved = NULL;
			return 0;
		}
	}
	if (glass_batch.count && !glass_batch_can_append(kind, color, depth->image, rectangle))
		vkstream_glass_batch_flush();
	if (!vkstream_glass.layer || xgpu_vulkan_image_description(vkstream_glass.layer)->width != size->width ||
		xgpu_vulkan_image_description(vkstream_glass.layer)->height != size->height)
	{
		vkstream_glass.layer = glass_layer_image(vkstream_glass.layer, size->width, size->height);
		vkstream_glass.clean = 0;
	}
	if (!vkstream_glass.layer)
		return 0;

	/* Resolve textures now (before Phase 1's render pass) so mid-pass uploads never split Phase 1. */
	vkstream_textures_bind();
	if (vkstream_s->feedback_bound)
		return 0;

	saved_arena = glass_batch.arena_used;
	entry = &glass_batch.entries[glass_batch.count];
	entry->pipeline_id = vkstream_s->pipeline_id;
	entry->definition = vkstream_s->definition;
	entry->pipeline = vkstream_s->pipeline;
	entry->dynamic = vkstream_s->dynamic;
	entry->uniforms = vkstream_s->uniforms;
	entry->uniforms_serial = vkstream_s->uniforms_serial;
	entry->has_previous_constants = (uint8_t)(vkstream_motion.on != 0);
	memcpy(entry->constants, vkstream_s->constants, entry->has_previous_constants ? sizeof(vkstream_s->constants) :
		(size_t)XGPU_STREAM_PREVIOUS_CONSTANTS * sizeof(vkstream_s->constants[0]));
	memcpy(entry->stages, vkstream_s->stages, sizeof(entry->stages));
	memcpy(entry->border, vkstream_s->border, sizeof(entry->border));
	memcpy(entry->textures, vkstream_s->textures, sizeof(entry->textures));
	entry->textures_serial = vkstream_s->textures_serial;
	memcpy(entry->attributes, input->attributes, sizeof(entry->attributes));
	memcpy(entry->strides, input->strides, sizeof(entry->strides));
	entry->present = input->present;
	memcpy(entry->values, input->values, sizeof(entry->values));
	entry->integers = input->integers;
	entry->primitive = input->primitive;
	entry->count = input->count;
	entry->index_range = input->index_range;
	entry->vertex_offset = input->vertex_offset;
	entry->has_indices = 0;
	entry->indices_offset = 0;
	if (input->indices)
	{
		uint64_t index_bytes = (uint64_t)input->count * sizeof(uint16_t);

		if (index_bytes > GLASS_BATCH_ARENA_LIMIT ||
			!glass_batch_arena_push(input->indices, (uint32_t)index_bytes, &entry->indices_offset))
		{
			glass_batch.arena_used = saved_arena;
			if (glass_batch.count)
			{
				vkstream_glass_batch_flush();
				return glass_batch_enqueue(input, is_glass);
			}
			return 0;
		}
		entry->has_indices = 1;
	}
	for (s = 0; s < 16; s++)
	{
		entry->sources[s] = input->sources[s];
		entry->stream_has_data[s] = 0;
		entry->stream_data_offset[s] = 0;
		if ((input->present & (1u << s)) && !input->sources[s].segment &&
			input->sources[s].data && input->sources[s].bytes)
		{
			if (!glass_batch_arena_push(input->sources[s].data, input->sources[s].bytes, &entry->stream_data_offset[s]))
			{
				glass_batch.arena_used = saved_arena;
				if (glass_batch.count)
				{
					vkstream_glass_batch_flush();
					return glass_batch_enqueue(input, is_glass);
				}
				return 0;
			}
			entry->stream_has_data[s] = 1;
			entry->sources[s].data = NULL;
			entry->sources[s].uploaded = 0;
		}
	}
	memcpy(entry->rectangle, rectangle, sizeof(entry->rectangle));
	entry->is_glass = 1;

	if (!glass_batch.count)
	{
		glass_batch.kind = kind;
		glass_batch.color_id = vkstream_s->color;
		glass_batch.depth_id = vkstream_s->depth;
		glass_batch.samples = vkstream_s->samples;
		glass_batch.views = vkstream_s->views;
		glass_batch.base = vkstream_s->base;
		glass_batch.hud_group = vkstream_s->hud_group;
		glass_batch.color_image = color;
		glass_batch.depth_image = depth->image;
		glass_batch.depth_test = key->depth_test;
		glass_batch.depth_function = key->depth_function;
		glass_batch.category = vkstream_sky.category;
		glass_batch.motion_objects = vkstream_motion.objects;
		memcpy(glass_batch.rect, rectangle, sizeof(glass_batch.rect));
		memcpy(glass_batch.viewport, viewport, sizeof(glass_batch.viewport));
	}
	else
	{
		if (rectangle[0] < glass_batch.rect[0])
			glass_batch.rect[0] = rectangle[0];
		if (rectangle[1] < glass_batch.rect[1])
			glass_batch.rect[1] = rectangle[1];
		if (rectangle[2] > glass_batch.rect[2])
			glass_batch.rect[2] = rectangle[2];
		if (rectangle[3] > glass_batch.rect[3])
			glass_batch.rect[3] = rectangle[3];
	}
	glass_batch.count++;
	return 1;
}

/* Handle non-glass transparent draws interleaved between XGPU_RT_REFLECTION_GLASS panes
(Halo's shader_transparent_glass emits Tint -> Reflection -> Diffuse per pane, which
otherwise flushes glass_batch after every single pane):
  returns 2: background tint multiply pass (DST_COLOR/ZERO), safe to draw straight to color
             BEFORE Phase 2 composites reflections (no flush needed);
  returns 1: post-reflection blended draw (Diffuse/detail/alpha/additive), queued into
             glass_batch with is_glass=0 so Phase 3 replays it in exact order after Phase 2;
  returns 0: not interleave-safe (caller flushes glass_batch first). */
static int glass_batch_interleave(const struct draw_input *input, int is_glass)
{
	const struct xgpu_stream_pipeline_key *key;
	struct glass_batch_entry *entry;
	struct xgpu_vulkan_image *color;
	struct stream_target *depth;
	uint32_t saved_arena, s;

	int pt_native = vkstream_pt_native_transparents_on();

	if (!glass_batch.count ||
		(glass_batch.kind != XGPU_RT_REFLECTION_GLASS &&
			!(pt_native && glass_batch.kind == XGPU_RT_REFLECTION_MODEL) &&
			!(vkstream_pt_collapse_d3d8() && glass_batch.kind == XGPU_RT_REFLECTION_WATER)) ||
		vkstream_s->preparing || is_glass || !vkstream_s->pipeline_id ||
		vkstream_s->pipeline_id >= XGPU_STREAM_PIPELINES || !vkstream_s->definition || !input->count)
		return 0;
	if (glass_batch.color_id != vkstream_s->color || glass_batch.depth_id != vkstream_s->depth ||
		glass_batch.samples != vkstream_s->samples || glass_batch.views != vkstream_s->views ||
		glass_batch.base != vkstream_s->base || glass_batch.hud_group != vkstream_s->hud_group ||
		glass_batch.category != vkstream_sky.category || glass_batch.motion_objects != vkstream_motion.objects)
		return 0;
	key = &vkstream_s->definition->key;
	if (key->stencil_test && key->stencil_write_mask &&
		(key->stencil_fail != XGPU_STENCIL_KEEP || key->stencil_depth_fail != XGPU_STENCIL_KEEP ||
		key->stencil_pass != XGPU_STENCIL_KEEP))
		return 0;
	if (XGPU_RT_REFLECTION_OF(key->pixel.texture_modes) != 0u)
		return 0;
	color = vkstream_target_image(vkstream_s->color);
	depth = vkstream_target_get(vkstream_s->depth);
	if (!color || !depth || color != glass_batch.color_image || depth->image != glass_batch.depth_image)
		return 0;
	for (s = 0; s < XGPU_STREAM_TEXTURE_STAGES; s++)
	{
		if (vkstream_s->stages[s].stage.source == _source_target)
			return 0;
	}
	if (glass_batch.kind == XGPU_RT_REFLECTION_WATER)
	{
		/* Coplanar water cluster pre-passes (base_map_alpha writing screen.a and
		   base_map_color tinting seabed via ZERO/SRC_COLOR): draw immediately into
		   the already-open (color, depth) pass before Phase 2 copies screen & traces water! */
		if (vkstream_sky.category == WATER_CATEGORY && key->depth_test && !key->stencil_test &&
			((!key->blend && key->color_mask == 8u) ||
			 (key->blend && key->blend_operation == XGPU_BLEND_ADD &&
			  key->blend_source == XGPU_BLEND_ZERO &&
			  key->blend_destination == XGPU_BLEND_SOURCE_COLOR &&
			  key->color_mask == 7u)))
			return 2;
		return 0;
	}
	if (!key->blend || (key->depth_test && key->depth_write))
		return 0;
	if (vkstream_s->pipelines[vkstream_s->pipeline_id].effect)
	{
		if (!pt_native)
			return 0;
		if (!xgpu_vulkan_readonly_depth_active() &&
			(!depth->depth_copy || depth->depth_copied_from != depth->image ||
			depth->depth_copied != depth->depth_writes))
			return 0;
	}
	/* Tint pass (DST_COLOR / ZERO or Halo's shader_transparent_glass ZERO / SRC_COLOR)
	darkens the background before reflection: draw immediately onto the already-bound
	color target without flushing glass_batch so Phase 3 never multiplies away Phase 2 reflections. */
	if (glass_batch.kind == XGPU_RT_REFLECTION_GLASS &&
		key->blend_operation == XGPU_BLEND_ADD &&
		((key->blend_source == XGPU_BLEND_DESTINATION_COLOR && key->blend_destination == XGPU_BLEND_ZERO) ||
		(key->blend_source == XGPU_BLEND_ZERO && key->blend_destination == XGPU_BLEND_SOURCE_COLOR)))
		return 2;
	/* Only queue safe post-reflection alpha/additive passes (e.g. glass diffuse SRC_ALPHA /
	INV_SRC_ALPHA, premultiplied, or additive) into Phase 3; flush on any other darkening,
	multiplicative, or subtractive blend so it cannot wipe out Phase 2 reflections. */
	if (key->blend_operation != XGPU_BLEND_ADD ||
		(key->blend_destination != XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA &&
		key->blend_destination != XGPU_BLEND_ONE))
		return 0;
	if (glass_batch.count >= GLASS_BATCH_MAX)
		return 0;
	vkstream_textures_bind();
	if (vkstream_s->feedback_bound)
		return 0;
	saved_arena = glass_batch.arena_used;
	entry = &glass_batch.entries[glass_batch.count];
	entry->pipeline_id = vkstream_s->pipeline_id;
	entry->definition = vkstream_s->definition;
	entry->pipeline = vkstream_s->pipeline;
	entry->dynamic = vkstream_s->dynamic;
	entry->uniforms = vkstream_s->uniforms;
	entry->uniforms_serial = vkstream_s->uniforms_serial;
	entry->has_previous_constants = (uint8_t)(vkstream_motion.on != 0);
	memcpy(entry->constants, vkstream_s->constants, entry->has_previous_constants ? sizeof(vkstream_s->constants) :
		(size_t)XGPU_STREAM_PREVIOUS_CONSTANTS * sizeof(vkstream_s->constants[0]));
	memcpy(entry->stages, vkstream_s->stages, sizeof(entry->stages));
	memcpy(entry->border, vkstream_s->border, sizeof(entry->border));
	memcpy(entry->textures, vkstream_s->textures, sizeof(entry->textures));
	entry->textures_serial = vkstream_s->textures_serial;
	memcpy(entry->attributes, input->attributes, sizeof(entry->attributes));
	memcpy(entry->strides, input->strides, sizeof(entry->strides));
	entry->present = input->present;
	memcpy(entry->values, input->values, sizeof(entry->values));
	entry->integers = input->integers;
	entry->primitive = input->primitive;
	entry->count = input->count;
	entry->index_range = input->index_range;
	entry->vertex_offset = input->vertex_offset;
	entry->has_indices = 0;
	entry->indices_offset = 0;
	if (input->indices)
	{
		uint64_t index_bytes = (uint64_t)input->count * sizeof(uint16_t);

		if (index_bytes > GLASS_BATCH_ARENA_LIMIT ||
			!glass_batch_arena_push(input->indices, (uint32_t)index_bytes, &entry->indices_offset))
		{
			glass_batch.arena_used = saved_arena;
			return 0;
		}
		entry->has_indices = 1;
	}
	for (s = 0; s < 16; s++)
	{
		entry->sources[s] = input->sources[s];
		entry->stream_has_data[s] = 0;
		entry->stream_data_offset[s] = 0;
		if ((input->present & (1u << s)) && !input->sources[s].segment &&
			input->sources[s].data && input->sources[s].bytes)
		{
			if (!glass_batch_arena_push(input->sources[s].data, input->sources[s].bytes, &entry->stream_data_offset[s]))
			{
				glass_batch.arena_used = saved_arena;
				return 0;
			}
			entry->stream_has_data[s] = 1;
			entry->sources[s].data = NULL;
			entry->sources[s].uploaded = 0;
		}
	}
	memset(entry->rectangle, 0, sizeof(entry->rectangle));
	entry->is_glass = 0;
	glass_batch.count++;
	return 1;
}

/* ---------- Wave 20B: PT-Native Transparents, Energy Shields & Active Camo Refraction

Gated by HALO_PT_NATIVE_TRANSPARENTS (default ON = 1; 0 restores exact legacy D3D8 path):
  1. Active Camouflage:
     - Intercepts Halo's legacy 320x240 BGRA8 secondary-target copy pass
       (rasterizer_active_camouflage_cache_primary_render_target), replacing 2 render-pass
       breaks + 8-bit sRGB clipping with a full-res linear HDR RGBA16F snapshot into
       vkstream_refraction.screen (reusing existing VRAM, skipped when target unchanged).
     - Batches all cloaked unit parts into ONE (vkstream_glass.layer, depth) capture pass
       using lt2_pt_camo_layer.frag (depth-tested EQUAL against window depth, never touching
       opaque VisBuf IDs, zero 1px striping) + ONE compute dispatch of lt2_pt_transparents.comp
       for chromatic linear-HDR refraction, Schlick Fresnel + PT sky specular rim, depth-aware
       foreground protection, and pre-upscale DLSS-RR/ReBLUR reactive mask updates.
  2. Energy Shields (shader_transparent_plasma):
     - Renders Spartan/Elite personal shields, overshields, Jackal plasma shields, and 1P
       shield flares directly inside the single linear HDR (color, depth) pass via
       lt2_pt_shield.frag with full floating-point dual-3D-noise contour interference,
       linear HDR Fresnel rim boost, and HDR bloom coupling (zero extra render-pass breaks).
  3. Single-pass coalescing:
     - Pre-warms depth_copy ONCE at TRACED_GLASS_CATEGORY entry when already allocated and
       stale so soft particles / z-sprites never split the linear HDR (color, depth) pass. */

#define PT_CAMO_TEXTURE_MODES ((uint32_t)(XGPU_TEXTURE_CUBEMAP | (XGPU_TEXTURE_DOT_PRODUCT << 5) | (XGPU_TEXTURE_DOT_ST << 10)))
#define PT_PLASMA_TEXTURE_MODES ((uint32_t)(XGPU_TEXTURE_PROJECT3D | (XGPU_TEXTURE_PROJECT3D << 5)))

static struct
{
	VkShaderModule camo_frag, shield_frag;
	unsigned generation, reloads;
	int camo_failed, shield_failed;
	struct stream_pipeline *entries;
	struct xgpu_stream_pipeline_define *definitions;
	int said_shield;
} pt_transp;

static struct
{
	struct glass_batch_entry *entries;
	struct glass_batch_saved *saved;
	unsigned char *arena;
	uint32_t arena_used, arena_capacity;
	uint32_t count;
	uint32_t color_id, depth_id, samples, views, base;
	int hud_group;
	struct xgpu_vulkan_image *color_image, *depth_image;
	uint32_t category;
	int motion_objects;
	int32_t rect[4], viewport[4];
	/* Linear HDR background snapshot captured when intercepting active_camouflage cache blit */
	uint32_t bg_target;
	struct xgpu_vulkan_image *bg_image;
	struct xgpu_vulkan_image *bg_src_image;
	int bg_pending;
	unsigned long bg_frame;
} pt_camo_batch;

/* Wave 75A: Tracks the exact rectangle copied into vkstream_refraction.screen so
   bounded water refraction copies reuse covered regions across consecutive ocean
   clusters without redundant full-screen copies or uncopied-pixel reads. */
static struct
{
	int valid;
	int full;
	int32_t rect[4];
} refraction_copy_bounds;

static void pt_transp_refresh_shaders(void)
{
	unsigned gen = xgpu_vulkan_lt_kernels_generation();
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();

	if (pt_transp.generation != gen || pt_transp.reloads != reloads)
	{
		pt_transp.camo_frag = VK_NULL_HANDLE;
		pt_transp.shield_frag = VK_NULL_HANDLE;
		pt_transp.camo_failed = 0;
		pt_transp.shield_failed = 0;
		pt_transp.generation = gen;
		pt_transp.reloads = reloads;
	}
}

static VkShaderModule pt_transp_camo_frag(void)
{
	pt_transp_refresh_shaders();
	if (pt_transp.camo_failed)
		return VK_NULL_HANDLE;
	if (pt_transp.camo_frag == VK_NULL_HANDLE)
	{
		pt_transp.camo_frag = xgpu_vulkan_lt2_kernel("lt2_pt_camo_layer.frag");
		if (pt_transp.camo_frag == VK_NULL_HANDLE)
			pt_transp.camo_failed = 1;
	}
	return pt_transp.camo_frag;
}

static VkShaderModule pt_transp_shield_frag(void)
{
	pt_transp_refresh_shaders();
	if (pt_transp.shield_failed)
		return VK_NULL_HANDLE;
	if (pt_transp.shield_frag == VK_NULL_HANDLE)
	{
		pt_transp.shield_frag = xgpu_vulkan_lt2_kernel("lt2_pt_shield.frag");
		if (pt_transp.shield_frag == VK_NULL_HANDLE)
			pt_transp.shield_failed = 1;
	}
	return pt_transp.shield_frag;
}

static int pt_transp_ensure_tables(void)
{
	if (pt_transp.entries)
		return 1;
	pt_transp.entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*pt_transp.entries));
	pt_transp.definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*pt_transp.definitions));
	if (pt_transp.entries && pt_transp.definitions)
		return 1;
	free(pt_transp.entries);
	free(pt_transp.definitions);
	pt_transp.entries = NULL;
	pt_transp.definitions = NULL;
	return 0;
}

static uint8_t pt_prim_class(uint32_t primitive)
{
	return primitive == _primitive_points ? XGPU_VULKAN_CLASS_POINTS :
		primitive <= _primitive_line_strip ? XGPU_VULKAN_CLASS_LINES : XGPU_VULKAN_CLASS_TRIANGLES;
}

static uint8_t pt_prim_topology(uint32_t primitive)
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

static int pt_source_range(struct vertex_source *source, struct xgpu_vulkan_range *range)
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

static int pt_indices_upload(const struct draw_input *input, struct xgpu_vulkan_draw *draw)
{
	uint16_t *to;
	uint32_t index, count = input->count;

	if (input->primitive == _primitive_line_loop)
	{
		if (count < 2 || count > 65536)
			return 0;
		to = vkstream_stream_upload(count * 2u * sizeof(*to), 16, &draw->indices);
		if (!to)
			return 0;
		for (index = 0; index < count; index++)
		{
			to[index * 2u] = input->indices ? input->indices[index] : (uint16_t)index;
			to[index * 2u + 1u] = input->indices ? input->indices[(index + 1u) % count] :
				(uint16_t)((index + 1u) % count);
		}
		draw->count = count * 2u;
		return 1;
	}
	if (input->index_range.buffer)
	{
		draw->indices = input->index_range;
		return 1;
	}
	if (!input->indices)
		return 1;
	if (xgpu_vulkan_stream_ring_range(input->indices, count * 2u, 2, &draw->indices))
		return 1;
	to = vkstream_stream_upload(count * 2u, 16, &draw->indices);
	if (!to)
		return 0;
	memcpy(to, input->indices, count * 2u);
	return 1;
}

/* Record a draw using Halo's exact compiled vertex shader paired with a custom PT-native
fragment shader (lt2_pt_camo_layer.frag or lt2_pt_shield.frag). */
static int pt_custom_frag_draw(const struct draw_input *input, VkShaderModule frag_module, int is_camo_layer)
{
	uint32_t id = vkstream_s->pipeline_id;
	struct stream_pipeline *entry;
	struct variant variant;
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_draw draw;
	uint32_t index, attempt;

	if (!id || id >= XGPU_STREAM_PIPELINES || !vkstream_s->definition || !input->count ||
		frag_module == VK_NULL_HANDLE || !pt_transp_ensure_tables())
		return 0;
	if (memcmp(&pt_transp.definitions[id], vkstream_s->definition, sizeof(*vkstream_s->definition)))
	{
		pt_transp.definitions[id] = *vkstream_s->definition;
		memset(&pt_transp.entries[id], 0, sizeof(pt_transp.entries[id]));
	}
	entry = &pt_transp.entries[id];
	memset(&variant, 0, sizeof(variant));
	variant.integer_attributes = vkstream_s->definition->key.immediate ? 0 : input->integers;
	if (!vkstream_pipeline_shaders(entry, vkstream_s->definition, &variant) ||
		entry->vertex_shader == VK_NULL_HANDLE)
		return 0;

	pipeline = vkstream_s->pipeline;
	pipeline.vertex_shader = entry->vertex_shader;
	pipeline.pixel_shader = frag_module;
	pipeline.primitive_class = pt_prim_class(input->primitive);
	pipeline.samples = 1;
	pipeline.view_mask = 0;
	pipeline.color_read = 0;
	pipeline.color_store = 0;
	pipeline.motion_format = 0;
	pipeline.motion_mask = 0;
	memset(pipeline.extra_formats, 0, sizeof(pipeline.extra_formats));
	pipeline.extra_blended = 0;
	pipeline.extra_added = 0;
	pipeline.extra_unwritten = 0;
	if (is_camo_layer)
	{
		pipeline.color_format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
		pipeline.blend = 0;
		pipeline.color_mask = 15;
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
		pipeline.depth_write = 0;
		pipeline.stencil_write_mask = 0;
	}
	else
	{
		pipeline.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
		pipeline.depth_format = vkstream_target_image(vkstream_s->depth) ? XGPU_VULKAN_FORMAT_D24S8 :
			XGPU_VULKAN_FORMAT_NONE;
	}

	memset(&draw, 0, sizeof(draw));
	for (index = 0; index < 16u; index++)
	{
		const struct xgpu_vulkan_attribute *attribute = &input->attributes[index];

		if (!(entry->inputs & (1u << index)))
			continue;
		if (attribute->format != VK_FORMAT_UNDEFINED)
		{
			pipeline.attributes[index] = *attribute;
			pipeline.strides[attribute->binding] = input->strides[attribute->binding];
			draw.bindings |= 1u << attribute->binding;
		}
		else
		{
			pipeline.attributes[index].format = (vkstream_s->definition->key.packed_attributes & (1u << index)) &&
				!vkstream_s->definition->key.immediate ? VK_FORMAT_R32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT;
			pipeline.attributes[index].binding = XGPU_VULKAN_BINDING_CONSTANT;
			pipeline.attributes[index].offset = (uint16_t)(index * 16u);
			pipeline.strides[XGPU_VULKAN_BINDING_CONSTANT] = 0;
			draw.bindings |= 1u << XGPU_VULKAN_BINDING_CONSTANT;
		}
	}
	for (index = 0; index < 16u; index++)
	{
		if ((draw.bindings & (1u << index)) && !(input->present & (1u << index)))
			return 0;
	}
	draw.pipeline = xgpu_vulkan_pipeline(&pipeline);
	if (!draw.pipeline)
		return 0;

	draw.topology = pt_prim_topology(input->primitive);
	draw.count = input->count;
	draw.vertex_offset = input->vertex_offset;
	for (attempt = 0; attempt < 3u; attempt++)
	{
		uint64_t serial;
		struct xgpu_spirv_uniforms *u_dst;
		void *c_dst;

		vkstream_textures_bind();
		serial = xgpu_vulkan_serial();
		u_dst = vkstream_stream_upload(UNIFORMS_RANGE, 256, &draw.uniforms);
		if (!u_dst)
			continue;
		memset(u_dst, 0, sizeof(*u_dst));
		memcpy(u_dst->viewport_scale, vkstream_s->uniforms.viewport_scale, sizeof(u_dst->viewport_scale));
		memcpy(u_dst->viewport_offset, vkstream_s->uniforms.viewport_offset, sizeof(u_dst->viewport_offset));
		u_dst->point_size = vkstream_s->uniforms.point_size;
		u_dst->screen_offset = vkstream_s->uniforms.screen_offset;
		u_dst->alpha_reference = vkstream_s->uniforms.alpha_reference;
		memcpy(u_dst->ps_c0, vkstream_s->uniforms.ps_c0, sizeof(u_dst->ps_c0));
		memcpy(u_dst->ps_c1, vkstream_s->uniforms.ps_c1, sizeof(u_dst->ps_c1));
		memcpy(u_dst->ps_final_c0, vkstream_s->uniforms.ps_final_c0, sizeof(u_dst->ps_final_c0));
		memcpy(u_dst->ps_final_c1, vkstream_s->uniforms.ps_final_c1, sizeof(u_dst->ps_final_c1));
		memcpy(u_dst->fog_color, vkstream_s->uniforms.fog_color, sizeof(u_dst->fog_color));
		memcpy(u_dst->fog_parameters, vkstream_s->uniforms.fog_parameters, sizeof(u_dst->fog_parameters));
		memcpy(u_dst->texture_scale, vkstream_s->uniforms.texture_scale, sizeof(u_dst->texture_scale));
		u_dst->depth_bias = vkstream_s->depth_bias;
		memcpy(u_dst->material, vkstream_s->uniforms.material, sizeof(u_dst->material));
		if (is_camo_layer)
		{
			/* combiner_state[34] (D3DRS_PSRGBINPUTS0): when _active_camouflage_tint_edge_density_bit
			is set, input A is (T0.a | UNSIGNED_INVERT) = 0x38, else V0 = 0x04. */
			uint32_t rgb0 = vkstream_s->definition->key.pixel.combiner_state[34];

			u_dst->material[0] = ((rgb0 >> 24) != 0x04u) ? 1.0f : 0.0f;
			u_dst->material[7] = vkstream_s->uniforms.ps_final_c0[3];
		}

		c_dst = vkstream_stream_upload(CONSTANTS_RANGE, 256, &draw.constants);
		if (!c_dst)
			continue;
		memcpy(c_dst, vkstream_s->constants, CONSTANTS_RANGE);

		for (index = 0; index < 16u; index++)
		{
			if ((draw.bindings & (1u << index)) && !pt_source_range(&input->sources[index], &draw.vertices[index]))
				return 0;
		}
		if (draw.bindings & (1u << XGPU_VULKAN_BINDING_CONSTANT))
		{
			void *to = vkstream_stream_upload(16u * 16u, 16, &draw.vertices[XGPU_VULKAN_BINDING_CONSTANT]);

			if (!to)
				return 0;
			memcpy(to, input->values, 16u * 16u);
		}
		if (!pt_indices_upload(input, &draw))
			return 0;
		if (serial == xgpu_vulkan_serial())
			break;
	}
	if (attempt == 3u)
		return 0;

	memcpy(draw.textures, vkstream_s->textures, sizeof(draw.textures));
	draw.dynamic = &vkstream_s->dynamic;
	draw.kind[3] = (uint8_t)(XGPU_VULKAN_DRAW_GAME | (pipeline.blend ? 2 : 0));
	draw.writes_depth = (uint8_t)((pipeline.depth_test && pipeline.depth_write) ||
		(pipeline.stencil_test && pipeline.stencil_write_mask &&
		(pipeline.stencil_fail != XGPU_STENCIL_KEEP || pipeline.stencil_depth_fail != XGPU_STENCIL_KEEP ||
		pipeline.stencil_pass != XGPU_STENCIL_KEEP)));

	vkstream_coalesced_draw_flush();
	if (!is_camo_layer && !draw.writes_depth && vkstream_sky.category == TRACED_GLASS_CATEGORY &&
		vkstream_s->depth && vkstream_s->samples <= 1 && xgpu_vulkan_readonly_depth_active())
		xgpu_vulkan_pass_next_hint(XGPU_VK_HINT_DEPTH_SAMPLE_RO);
	xgpu_vulkan_draw(&draw);
	return 1;
}

/* Detect and render shader_transparent_plasma (Spartan/Elite shields, overshield,
Jackal plasma shields, 1P viewmodel shield flares) via lt2_pt_shield.frag in true linear HDR. */
static int pt_plasma_shield_try_draw(const struct draw_input *input)
{
	const struct xgpu_stream_pipeline_key *key;
	struct stream_target *color_target;
	VkShaderModule frag;

	if (!vkstream_pt_native_transparents_on() || !vkstream_s->definition || !input->count ||
		vkstream_prepass.active || vkstream_material->drawing || vkstream_decal->drawing || vkstream_glass.drawing)
		return 0;
	key = &vkstream_s->definition->key;
	if ((key->pixel.texture_modes & XGPU_TEXTURE_MODES_STAGES) != PT_PLASMA_TEXTURE_MODES)
		return 0;
	if (key->pixel.combiner_state[53] != 0x104u ||
		key->pixel.combiner_state[34] != 0x1920B820u ||
		key->pixel.combiner_state[8] != 0x0C0F0000u)
		return 0;
	if (!key->blend || key->blend_operation != XGPU_BLEND_ADD ||
		key->blend_source != XGPU_BLEND_SOURCE_ALPHA || key->blend_destination != XGPU_BLEND_ONE)
		return 0;
	color_target = vkstream_target_get(vkstream_s->color);
	if (!color_target || color_target->depth || !color_target->image ||
		color_target->format != XGPU_VULKAN_FORMAT_RGBA16F || !color_target->pt_linear)
		return 0;
	vkstream_textures_bind();
	if (vkstream_s->textures[0].kind != XGPU_VULKAN_IMAGE_3D ||
		vkstream_s->textures[1].kind != XGPU_VULKAN_IMAGE_3D)
		return 0;
	frag = pt_transp_shield_frag();
	if (frag == VK_NULL_HANDLE)
		return 0;
	if (vkstream_pending_clear.active)
		vkstream_pending_clear_flush(1, 1, 0);
	vkstream_targets_bind();
	if (!pt_custom_frag_draw(input, frag, 0))
		return 0;
	color_target->written++;
	vkstream_pass_trace.shield_pt_draws++;
	if (!pt_transp.said_shield)
	{
		pt_transp.said_shield = 1;
		host_logf(HOST_LOG_INFO, "vulkan: lt2: PT-native linear-HDR energy shields & plasma barriers active");
	}
	return 1;
}

static int pt_camo_batch_arena_push(const void *data, uint32_t bytes, uint32_t *offset_out)
{
	uint32_t aligned = (pt_camo_batch.arena_used + 15u) & ~15u;
	uint32_t needed;

	if (!bytes)
	{
		*offset_out = aligned;
		return 1;
	}
	if (bytes > GLASS_BATCH_ARENA_LIMIT || aligned > GLASS_BATCH_ARENA_LIMIT - bytes)
		return 0;
	needed = aligned + bytes;
	if (needed > pt_camo_batch.arena_capacity)
	{
		uint32_t cap = pt_camo_batch.arena_capacity ? pt_camo_batch.arena_capacity : 65536u;
		unsigned char *grown;

		while (cap < needed)
		{
			if (cap >= GLASS_BATCH_ARENA_LIMIT)
			{
				cap = GLASS_BATCH_ARENA_LIMIT;
				break;
			}
			cap *= 2u;
		}
		if (cap < needed)
			return 0;
		grown = realloc(pt_camo_batch.arena, cap);
		if (!grown)
			return 0;
		pt_camo_batch.arena = grown;
		pt_camo_batch.arena_capacity = cap;
	}
	memcpy(pt_camo_batch.arena + aligned, data, bytes);
	pt_camo_batch.arena_used = needed;
	*offset_out = aligned;
	return 1;
}

static void pt_camo_batch_make_input(struct glass_batch_entry *entry, struct draw_input *input)
{
	uint32_t s;

	memset(input, 0, sizeof(*input));
	for (s = 0; s < 16u; s++)
	{
		if (entry->stream_has_data[s])
			entry->sources[s].data = pt_camo_batch.arena + entry->stream_data_offset[s];
	}
	input->attributes = entry->attributes;
	input->strides = entry->strides;
	input->present = entry->present;
	input->sources = entry->sources;
	input->values = (const float (*)[4])entry->values;
	input->integers = entry->integers;
	input->primitive = entry->primitive;
	input->count = entry->count;
	input->indices = entry->has_indices ? (const uint16_t *)(pt_camo_batch.arena + entry->indices_offset) : NULL;
	input->index_range = entry->index_range;
	input->vertex_offset = entry->vertex_offset;
}

/* Pad a camo screen rectangle by the exact maximum UV distortion + chromatic
   dispersion + bilinear tap margin sampled by lt2_pt_transparents.comp
   (delta_uv <= max_uv_10k / 10000 of viewport + 2 px bilinear guard),
   clamped to the active viewport and target bounds. */
static void pt_camo_pad_rect(const int32_t rect[4], const int32_t viewport[4],
	const struct xgpu_vulkan_image_description *size, int32_t max_uv_10k, int32_t out[4])
{
	int32_t vp[4], vp_w, vp_h, pad_x, pad_y;

	vp[0] = viewport[0] < 0 ? 0 : viewport[0];
	vp[1] = viewport[1] < 0 ? 0 : viewport[1];
	vp[2] = viewport[2] > (int32_t)size->width ? (int32_t)size->width : viewport[2];
	vp[3] = viewport[3] > (int32_t)size->height ? (int32_t)size->height : viewport[3];
	if (vp[2] <= vp[0] || vp[3] <= vp[1])
	{
		vp[0] = vp[1] = 0;
		vp[2] = (int32_t)size->width;
		vp[3] = (int32_t)size->height;
	}
	vp_w = vp[2] - vp[0];
	vp_h = vp[3] - vp[1];
	pad_x = (int32_t)(((int64_t)vp_w * (int64_t)max_uv_10k + 9999) / 10000) + 2;
	pad_y = (int32_t)(((int64_t)vp_h * (int64_t)max_uv_10k + 9999) / 10000) + 2;
	out[0] = rect[0] - pad_x;
	out[1] = rect[1] - pad_y;
	out[2] = rect[2] + pad_x;
	out[3] = rect[3] + pad_y;
	if (out[0] < vp[0])
		out[0] = vp[0];
	if (out[1] < vp[1])
		out[1] = vp[1];
	if (out[2] > vp[2])
		out[2] = vp[2];
	if (out[3] > vp[3])
		out[3] = vp[3];
}

/* Materialize a deferred active-camo background snapshot immediately before a
   color-writing draw (such as partial-cloak Pass 1) modifies the source target.
   Copies only the active 3D viewport corners rather than the entire image. */
static void pt_camo_bg_materialize_before_write(uint32_t target_id, int writes_color)
{
	struct stream_target *src;
	const struct xgpu_vulkan_image_description *size;
	int32_t rect[4];
	int axis;

	if (!pt_camo_batch.bg_pending || !writes_color)
		return;
	if (pt_camo_batch.bg_frame != vkstream_sky.frame)
	{
		pt_camo_batch.bg_pending = 0;
		pt_camo_batch.bg_src_image = NULL;
		return;
	}
	if (target_id != pt_camo_batch.bg_target)
		return;
	src = vkstream_target_get(pt_camo_batch.bg_target);
	if (!src || !src->image || src->image != pt_camo_batch.bg_src_image)
	{
		pt_camo_batch.bg_pending = 0;
		pt_camo_batch.bg_src_image = NULL;
		return;
	}
	size = xgpu_vulkan_image_description(src->image);
	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? size->height : size->width);

		rect[axis] = vkstream_glass.corners[axis] < 0 ? 0 :
			vkstream_glass.corners[axis] > extent ? extent : vkstream_glass.corners[axis];
		rect[axis + 2] = vkstream_glass.corners[axis + 2] < rect[axis] ? rect[axis] :
			vkstream_glass.corners[axis + 2] > extent ? extent : vkstream_glass.corners[axis + 2];
	}
	if (rect[2] <= rect[0] || rect[3] <= rect[1])
	{
		rect[0] = rect[1] = 0;
		rect[2] = (int32_t)size->width;
		rect[3] = (int32_t)size->height;
	}
	vkstream_coalesced_draw_flush();
	if (xgpu_vulkan_dlss_rr_linear_pending())
		xgpu_vulkan_dlss_rr_flush_linear(src->image);
	pt_camo_batch.bg_image = refraction_screen_copy_rect(src->image, size, rect);
	pt_camo_batch.bg_pending = 0;
}

/* Intercept Halo's legacy 320x240 BGRA8 active-camo secondary-target copy pass and
defer capturing a bounded linear HDR RGBA16F snapshot into vkstream_refraction.screen
until pt_camo_batch_flush() (where exact cloaked unit bounds are known) or until a
color-writing Pass 1 draw requires a pre-Pass-1 snapshot. */
static int pt_camo_cache_blit_take(const struct draw_input *input)
{
	const struct xgpu_stream_pipeline_key *key;
	struct stream_target *dst, *src;

	if (!vkstream_pt_native_transparents_on() || vkstream_sky.category != TRACED_GLASS_CATEGORY ||
		!vkstream_s->definition || !xgpu_vulkan_lt2_reflect_glass_ready())
		return 0;
	if (input->primitive != _primitive_triangle_fan || input->count != 4u)
		return 0;
	key = &vkstream_s->definition->key;
	if (key->blend || key->depth_test ||
		(key->pixel.texture_modes & XGPU_TEXTURE_MODES_STAGES) != XGPU_TEXTURE_PROJECT2D)
		return 0;
	dst = vkstream_target_get(vkstream_s->color);
	if (!dst || dst->depth || !dst->image || dst->format == XGPU_VULKAN_FORMAT_RGBA16F ||
		dst->width > 320u || dst->height > 240u)
		return 0;
	if (vkstream_s->stages[0].stage.source != _source_target)
		return 0;
	src = vkstream_target_get(vkstream_s->stages[0].stage.target);
	if (!src || src->depth || !src->image || src->format != XGPU_VULKAN_FORMAT_RGBA16F || !src->pt_linear)
		return 0;
	if (pt_transp_camo_frag() == VK_NULL_HANDLE)
		return 0;

	/* Flush any queued camo or glass from prior units onto primary before snapshotting. */
	vkstream_glass_batch_flush();
	vkstream_coalesced_draw_flush();
	if (vkstream_pending_clear.active && vkstream_pending_clear.color_image == src->image)
		vkstream_pending_clear_flush(1, 0, 0);
	if (xgpu_vulkan_dlss_rr_linear_pending())
		xgpu_vulkan_dlss_rr_flush_linear(src->image);

	/* Keep an already-materialized pre-Pass-1 snapshot for the current batch;
	   otherwise reuse a valid full-screen snapshot or defer the bounded copy to
	   pt_camo_batch_flush() (0 bytes copied here for full-cloak / refined camo). */
	if (pt_camo_batch.count && pt_camo_batch.bg_image &&
		pt_camo_batch.bg_image == vkstream_refraction.screen &&
		pt_camo_batch.bg_target == vkstream_s->stages[0].stage.target &&
		pt_camo_batch.bg_frame == vkstream_sky.frame)
	{
		vkstream_pass_trace.camo_blits_skipped++;
		return 1;
	}
	if (vkstream_refraction.screen && refraction_copy_bounds.valid && refraction_copy_bounds.full &&
		vkstream_refraction.copied_from == src->image &&
		vkstream_refraction.copied_serial == xgpu_vulkan_serial() &&
		vkstream_refraction.copied_written == src->written)
	{
		pt_camo_batch.bg_target = vkstream_s->stages[0].stage.target;
		pt_camo_batch.bg_image = vkstream_refraction.screen;
		pt_camo_batch.bg_src_image = src->image;
		pt_camo_batch.bg_pending = 0;
		pt_camo_batch.bg_frame = vkstream_sky.frame;
		vkstream_pass_trace.camo_blits_skipped++;
		return 1;
	}
	pt_camo_batch.bg_target = vkstream_s->stages[0].stage.target;
	pt_camo_batch.bg_image = NULL;
	pt_camo_batch.bg_src_image = src->image;
	pt_camo_batch.bg_pending = 1;
	pt_camo_batch.bg_frame = vkstream_sky.frame;
	vkstream_pass_trace.camo_blits_skipped++;
	return 1;
}

static uint32_t pt_camo_object_key_from_material(const float material[8])
{
	uint32_t lo, hi;

	if (!material || material[3] < 0.0f || material[7] < 0.0f)
		return 0u;
	lo = (uint32_t)(material[3] + 0.5f) & 0xFFFFu;
	hi = (uint32_t)(material[7] + 0.5f) & 0xFFFFu;
	return lo | (hi << 16);
}

static void pt_camo_batch_flush(void)
{
	uint32_t count = pt_camo_batch.count;
	struct stream_target *color_target = vkstream_target_get(pt_camo_batch.color_id);
	struct xgpu_vulkan_image *color = color_target && color_target->image ? color_target->image : pt_camo_batch.color_image;
	struct xgpu_vulkan_image *old_color = NULL;
	struct xgpu_vulkan_image *depth_image = pt_camo_batch.depth_image;
	const struct xgpu_vulkan_image_description *size;
	struct glass_batch_saved *saved = pt_camo_batch.saved;
	VkShaderModule frag;
	static const float zero[4];
	int32_t whole[1][4], batch_rect[4], batch_viewport[4];
	int keeps_clean, any_layer = 0, target_swapped = 0;
	uint32_t i;

	if (!count)
		return;
	pt_camo_batch.count = 0;
	if (!color)
	{
		pt_camo_batch.arena_used = 0;
		return;
	}
	if (vkstream_pending_clear.active)
		vkstream_pending_clear_flush(1, 1, 0);
	memcpy(batch_rect, pt_camo_batch.rect, sizeof(batch_rect));
	memcpy(batch_viewport, pt_camo_batch.viewport, sizeof(batch_viewport));
	frag = pt_transp_camo_frag();

	saved->pipeline_id = vkstream_s->pipeline_id;
	saved->definition = vkstream_s->definition;
	saved->pipeline = vkstream_s->pipeline;
	saved->dynamic = vkstream_s->dynamic;
	saved->uniforms = vkstream_s->uniforms;
	saved->uniforms_serial = vkstream_s->uniforms_serial;
	saved->uniforms_set = vkstream_s->uniforms_set;
	saved->uniforms_dirty = vkstream_s->uniforms_dirty;
	saved->uniforms_dirty_mask = vkstream_s->uniforms_dirty_mask;
	memcpy(saved->constants, vkstream_s->constants, sizeof(saved->constants));
	memcpy(saved->stages, vkstream_s->stages, sizeof(saved->stages));
	memcpy(saved->border, vkstream_s->border, sizeof(saved->border));
	memcpy(saved->textures, vkstream_s->textures, sizeof(saved->textures));
	saved->textures_dirty = vkstream_s->textures_dirty;
	saved->feedback_bound = vkstream_s->feedback_bound;
	saved->textures_serial = vkstream_s->textures_serial;
	saved->color = vkstream_s->color;
	saved->depth = vkstream_s->depth;
	saved->samples = vkstream_s->samples;
	saved->views = vkstream_s->views;
	saved->base = vkstream_s->base;
	saved->hud_group = vkstream_s->hud_group;
	saved->sky_category = vkstream_sky.category;
	saved->motion_objects = vkstream_motion.objects;

	vkstream_s->color = pt_camo_batch.color_id;
	vkstream_s->depth = pt_camo_batch.depth_id;
	vkstream_s->samples = pt_camo_batch.samples;
	vkstream_s->views = pt_camo_batch.views;
	vkstream_s->base = pt_camo_batch.base;
	vkstream_s->hud_group = pt_camo_batch.hud_group;
	vkstream_sky.category = pt_camo_batch.category;
	vkstream_motion.objects = pt_camo_batch.motion_objects;

	size = xgpu_vulkan_image_description(color);
	whole[0][0] = whole[0][1] = 0;
	whole[0][2] = (int32_t)size->width;
	whole[0][3] = (int32_t)size->height;
	keeps_clean = vkstream_glass.layer && xgpu_vulkan_image_storage(vkstream_glass.layer);

	if (frag != VK_NULL_HANDLE && vkstream_glass.layer &&
		batch_rect[2] > batch_rect[0] && batch_rect[3] > batch_rect[1])
	{
		enum { PT_CAMO_REFINED_MAX = 128u };
		struct xgpu_vulkan_lt2_camo_refined_draw refined_draws[PT_CAMO_REFINED_MAX];
		uint32_t refined_keys[PT_CAMO_REFINED_MAX];
		uint8_t entry_is_refined[GLASS_BATCH_MAX];
		uint32_t refined_count = 0u, stock_count = 0u;
		int need_clear = (!keeps_clean || !vkstream_glass.clean ||
			vkstream_glass.clean_serial != xgpu_vulkan_serial());

		memset(entry_is_refined, 0, count);
		for (i = 0; i < count; i++)
		{
			const struct glass_batch_entry *e = &pt_camo_batch.entries[i];
			uint32_t obj_key = pt_camo_object_key_from_material(e->uniforms.material);
			struct xgpu_vulkan_rt_camo_mesh mesh_info;

			if (obj_key && xgpu_vulkan_rt_camo_mesh(obj_key, &mesh_info))
			{
				uint32_t k;
				int seen = 0;

				for (k = 0; k < refined_count; k++)
				{
					if (refined_keys[k] == obj_key)
					{
						seen = 1;
						break;
					}
				}
				if (seen)
				{
					entry_is_refined[i] = 1u;
				}
				else if (refined_count < PT_CAMO_REFINED_MAX)
				{
					struct xgpu_vulkan_lt2_camo_refined_draw *rd = &refined_draws[refined_count];
					uint32_t rgb0 = e->definition ? e->definition->key.pixel.combiner_state[34] : 0x04000000u;
					float ref_px = e->constants[12][0];
					float ref_w = e->constants[12][2] > 1.0f ? e->constants[12][2] : 320.0f;

					entry_is_refined[i] = 1u;
					refined_keys[refined_count] = obj_key;
					rd->corners_at = mesh_info.corners_at;
					rd->skinned_at = mesh_info.skinned_at;
					rd->triangle_count = mesh_info.triangle_count;
					memcpy(rd->root_transform, mesh_info.root_transform, sizeof(rd->root_transform));
					rd->tint[0] = e->constants[14][0];
					rd->tint[1] = e->constants[14][1];
					rd->tint[2] = e->constants[14][2];
					rd->intensity = e->uniforms.ps_final_c0[3] > 0.0f ? e->uniforms.ps_final_c0[3] : 1.0f;
					rd->refract_scale = ref_px > 0.0f ? (ref_px / ref_w) : (0.045f * rd->intensity);
					rd->distance_falloff = e->constants[12][1];
					rd->edge_density_tint = ((rgb0 >> 24) != 0x04u) ? 1 : 0;
					refined_count++;
				}
				else
				{
					stock_count++;
				}
			}
			else
			{
				stock_count++;
			}
		}

		vkstream_coalesced_draw_flush();
		if (vkstream_pass_trace.active)
			vkstream_pt_pass_trace_mark("pre_pt_camo_batch", vkstream_s->bound_color, vkstream_s->bound_depth,
				vkstream_sky.category);

		if (refined_count > 0u)
		{
			if (xgpu_vulkan_lt2_pt_camo_draw_refined(vkstream_glass.layer, depth_image,
				batch_viewport, batch_rect, need_clear, refined_draws, refined_count))
			{
				any_layer = 1;
				need_clear = 0;
				vkstream_glass.clean = 0;
			}
			else
			{
				/* Graceful fallback if primary camera wasn't populated (e.g. non-VisBuf mode 0) */
				memset(entry_is_refined, 0, count);
				stock_count = count;
			}
		}

		if (stock_count > 0u)
		{
			const struct glass_batch_entry *prev_applied = NULL;

			vkstream_s->bound_mode = 3;
			vkstream_s->bound_color = vkstream_glass.layer;
			vkstream_s->bound_depth = depth_image;
			vkstream_s->bound_base = 0;
			vkstream_s->bound_views = 1;
			xgpu_vulkan_set_target_views(vkstream_glass.layer, depth_image, 0, 1);
			if (vkstream_pt_collapse_d3d8())
				xgpu_vulkan_pass_next_hint(XGPU_VK_HINT_DEPTH_READ_ONLY);
			if (need_clear)
				xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS,
					zero, 1.0f, 0);
			vkstream_glass.clean = 0;
			for (i = 0; i < count; i++)
			{
				struct draw_input input;

				if (entry_is_refined[i])
					continue;
				glass_batch_apply(&pt_camo_batch.entries[i], prev_applied);
				prev_applied = &pt_camo_batch.entries[i];
				pt_camo_batch_make_input(&pt_camo_batch.entries[i], &input);
				if (pt_custom_frag_draw(&input, frag, 1))
					any_layer = 1;
			}
			vkstream_coalesced_draw_flush();
		}
		if (vkstream_pass_trace.active)
			vkstream_pt_pass_trace_mark("pt_camo_layer", vkstream_glass.layer, depth_image, pt_camo_batch.category);

		if (any_layer)
		{
			int screen_mode = DRAW_SCREEN_IN_PLACE;
			struct xgpu_vulkan_image *screen;
			struct xgpu_vulkan_image *bg_src = (!pt_camo_batch.bg_pending &&
				pt_camo_batch.bg_image &&
				pt_camo_batch.bg_image == vkstream_refraction.screen &&
				pt_camo_batch.bg_target == pt_camo_batch.color_id &&
				pt_camo_batch.bg_frame == vkstream_sky.frame) ? pt_camo_batch.bg_image : NULL;
			int32_t clusters[GLASS_BATCH_MAX][4];
			int32_t max_uv_10k = 1672; /* clamp(|delta_uv|, 0.16) * (1 + 0.045 disp) = 0.1672 */
			uint32_t rect_count = 1u, c;

			pt_camo_batch.bg_pending = 0;
			pt_camo_batch.bg_src_image = NULL;
			if (stock_count == 0u && refined_count > 0u)
			{
				float max_ref = 0.0f;
				uint32_t r;

				for (r = 0u; r < refined_count; r++)
				{
					float rs = refined_draws[r].refract_scale;

					if (rs > 0.16f)
						rs = 0.16f;
					if (rs > max_ref)
						max_ref = rs;
				}
				max_uv_10k = (int32_t)(max_ref * 10450.0f + 0.9999f);
				if (max_uv_10k < 0)
					max_uv_10k = 0;
				if (max_uv_10k > 1672)
					max_uv_10k = 1672;
			}
			if (count > 1u)
			{
				uint32_t cn = glass_batch_cluster_rects(pt_camo_batch.entries, count, 8, clusters);
				uint64_t union_area = (uint64_t)(batch_rect[2] - batch_rect[0]) *
					(uint64_t)(batch_rect[3] - batch_rect[1]);
				uint64_t sum_area = 0;

				for (c = 0; c < cn; c++)
					sum_area += (uint64_t)(clusters[c][2] - clusters[c][0]) *
						(uint64_t)(clusters[c][3] - clusters[c][1]);
				if (cn > 1u && sum_area * 4u < union_area * 3u)
					rect_count = cn;
			}
			if (rect_count == 1u)
				memcpy(clusters[0], batch_rect, sizeof(clusters[0]));

			screen = draw_compute_screen_acquire(color_target, color, size,
				rect_count == 1u ? clusters[0] : NULL, &screen_mode);
			if (screen)
			{
				if (xgpu_vulkan_dlss_rr_linear_pending())
					xgpu_vulkan_dlss_rr_flush_linear(color);
				if (screen_mode == DRAW_SCREEN_PING_PONG)
				{
					xgpu_vulkan_image_copy_rectangle(color, 0, screen, clusters[0]);
					if (!bg_src)
						bg_src = color;
				}
				else
				{
					if (screen_mode == DRAW_SCREEN_SCRATCH)
					{
						for (c = 0; c < rect_count; c++)
							xgpu_vulkan_image_copy_rectangle(color, 0, screen, clusters[c]);
					}
					if (!bg_src)
					{
						int32_t padded_union[4];
						uint64_t union_padded_area, clusters_padded_area = 0;
						int32_t padded_clusters[GLASS_BATCH_MAX][4];

						pt_camo_pad_rect(batch_rect, batch_viewport, size, max_uv_10k, padded_union);
						union_padded_area = (uint64_t)(padded_union[2] - padded_union[0]) *
							(uint64_t)(padded_union[3] - padded_union[1]);
						if (rect_count > 1u)
						{
							for (c = 0; c < rect_count; c++)
							{
								pt_camo_pad_rect(clusters[c], batch_viewport, size, max_uv_10k,
									padded_clusters[c]);
								clusters_padded_area += (uint64_t)(padded_clusters[c][2] - padded_clusters[c][0]) *
									(uint64_t)(padded_clusters[c][3] - padded_clusters[c][1]);
							}
						}
						if (rect_count > 1u && clusters_padded_area < union_padded_area)
						{
							for (c = 0; c < rect_count; c++)
							{
								bg_src = refraction_screen_copy_rect(color, size, padded_clusters[c]);
								if (!bg_src)
									break;
							}
						}
						else
							bg_src = refraction_screen_copy_rect(color, size, padded_union);
					}
				}
				if (xgpu_vulkan_lt2_pt_camo_rects(vkstream_glass.layer, (const int32_t (*)[4])clusters,
					rect_count, batch_viewport, screen, bg_src))
				{
					if (screen_mode == DRAW_SCREEN_PING_PONG)
					{
						if (vkstream_target_ping_pong_commit(color_target))
						{
							old_color = color;
							color = color_target->image;
							target_swapped = 1;
						}
						else
							xgpu_vulkan_image_copy_rectangle(screen, 0, color, clusters[0]);
					}
					else if (screen_mode == DRAW_SCREEN_SCRATCH)
					{
						for (c = 0; c < rect_count; c++)
							xgpu_vulkan_image_copy_rectangle(screen, 0, color, clusters[c]);
					}
					if (color_target)
						color_target->written++;
					vkstream_glass.clean = keeps_clean;
					vkstream_glass.clean_serial = xgpu_vulkan_serial();
					vkstream_refraction.copied_from = NULL;
					refraction_copy_bounds.valid = 0;
					vkstream_pass_trace.camo_pt_draws += count;
				}
			}
		}
		pt_camo_batch.bg_pending = 0;
		pt_camo_batch.bg_src_image = NULL;
		pt_camo_batch.bg_image = NULL;
	}

	vkstream_s->pipeline_id = saved->pipeline_id;
	vkstream_s->definition = saved->definition;
	vkstream_s->pipeline = saved->pipeline;
	vkstream_s->dynamic = saved->dynamic;
	vkstream_s->uniforms = saved->uniforms;
	vkstream_s->uniforms_serial = saved->uniforms_serial;
	vkstream_s->uniforms_set = saved->uniforms_set;
	vkstream_s->uniforms_dirty = 1;
	vkstream_s->uniforms_dirty_mask = UNIFORMS_DIRTY_ALL;
	memcpy(vkstream_s->constants, saved->constants, sizeof(vkstream_s->constants));
	vkstream_s->constants_changed[0] = vkstream_s->constants_changed[1] = vkstream_s->constants_changed[2] = ~(uint64_t)0;
	vkstream_s->constants_both_uploaded = 0;
	vkstream_s->effect_valid = 0;
	vkstream_s->uniforms_effect = 0;
	memcpy(vkstream_s->stages, saved->stages, sizeof(vkstream_s->stages));
	memcpy(vkstream_s->border, saved->border, sizeof(vkstream_s->border));
	memcpy(vkstream_s->textures, saved->textures, sizeof(vkstream_s->textures));
	vkstream_s->feedback_bound = saved->feedback_bound;
	vkstream_s->textures_dirty = vkstream_s->textures_serial != saved->textures_serial ? TEXTURES_ALL : saved->textures_dirty;
	if (target_swapped)
	{
		uint32_t s;

		for (s = 0; s < XGPU_VULKAN_TEXTURES; s++)
		{
			if (vkstream_s->textures[s].image == old_color)
				vkstream_s->textures[s].image = color;
		}
		vkstream_s->textures_dirty = TEXTURES_ALL;
	}
	vkstream_s->textures_serial = saved->textures_serial;
	vkstream_s->color = saved->color;
	vkstream_s->depth = saved->depth;
	vkstream_s->samples = saved->samples;
	vkstream_s->views = saved->views;
	vkstream_s->base = saved->base;
	vkstream_s->hud_group = saved->hud_group;
	vkstream_sky.category = saved->sky_category;
	vkstream_motion.objects = saved->motion_objects;
	vkstream_s->bound_mode = -1;
	vkstream_targets_bind();
	pt_camo_batch.arena_used = 0;
}

static int pt_camo_batch_enqueue(const struct draw_input *input)
{
	const struct xgpu_stream_pipeline_key *key;
	struct stream_target *color_target, *depth;
	const struct xgpu_vulkan_image_description *size;
	struct glass_batch_entry *entry;
	int32_t rectangle[4], viewport[4];
	uint32_t saved_arena, s;
	int axis;

	if (!vkstream_pt_native_transparents_on() || !vkstream_s->pipeline_id ||
		vkstream_s->pipeline_id >= XGPU_STREAM_PIPELINES || !vkstream_s->definition ||
		!input->count || !xgpu_vulkan_lt2_reflect_glass_ready())
		return 0;
	key = &vkstream_s->definition->key;
	if ((key->pixel.texture_modes & XGPU_TEXTURE_MODES_STAGES) != PT_CAMO_TEXTURE_MODES)
		return 0;
	if (vkstream_s->stages[2].stage.source != _source_target)
		return 0;
	color_target = vkstream_target_get(vkstream_s->color);
	depth = vkstream_target_get(vkstream_s->depth);
	if (!color_target || color_target->depth || !color_target->image ||
		color_target->format != XGPU_VULKAN_FORMAT_RGBA16F || !color_target->pt_linear ||
		!depth || !depth->depth || !depth->image || depth->multisampled)
		return 0;
	if (pt_transp_camo_frag() == VK_NULL_HANDLE)
		return 0;
	vkstream_textures_bind();
	if (vkstream_s->textures[0].kind != XGPU_VULKAN_IMAGE_CUBE)
		return 0;

	size = xgpu_vulkan_image_description(color_target->image);
	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? size->height : size->width);

		rectangle[axis] = vkstream_glass.corners[axis] < 0 ? 0 :
			vkstream_glass.corners[axis] > extent ? extent : vkstream_glass.corners[axis];
		rectangle[axis + 2] = vkstream_glass.corners[axis + 2] < rectangle[axis] ? rectangle[axis] :
			vkstream_glass.corners[axis + 2] > extent ? extent : vkstream_glass.corners[axis + 2];
	}
	memcpy(viewport, rectangle, sizeof(viewport));
	if (vkstream_s->dynamic.scissor[2] > 0 && vkstream_s->dynamic.scissor[3] > 0)
	{
		int32_t bound[4];

		bound[0] = vkstream_s->dynamic.scissor[0];
		bound[1] = vkstream_s->dynamic.scissor[1];
		bound[2] = vkstream_s->dynamic.scissor[0] + vkstream_s->dynamic.scissor[2];
		bound[3] = vkstream_s->dynamic.scissor[1] + vkstream_s->dynamic.scissor[3];
		for (axis = 0; axis < 2; axis++)
		{
			if (bound[axis] > rectangle[axis])
				rectangle[axis] = bound[axis];
			if (bound[axis + 2] < rectangle[axis + 2])
				rectangle[axis + 2] = bound[axis + 2];
		}
	}
	if (rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
		return 0;

	/* glass_batch shares vkstream_glass.layer: flush any pending glass before queuing camo. */
	if (glass_batch.count)
		vkstream_glass_batch_flush();
	if (!pt_camo_batch.entries)
	{
		pt_camo_batch.entries = calloc(GLASS_BATCH_MAX, sizeof(*pt_camo_batch.entries));
		pt_camo_batch.saved = calloc(1, sizeof(*pt_camo_batch.saved));
		if (!pt_camo_batch.entries || !pt_camo_batch.saved)
		{
			free(pt_camo_batch.entries);
			free(pt_camo_batch.saved);
			pt_camo_batch.entries = NULL;
			pt_camo_batch.saved = NULL;
			return 0;
		}
	}
	if (pt_camo_batch.count && (pt_camo_batch.count >= GLASS_BATCH_MAX ||
		pt_camo_batch.color_id != vkstream_s->color || pt_camo_batch.depth_id != vkstream_s->depth ||
		pt_camo_batch.color_image != color_target->image || pt_camo_batch.depth_image != depth->image ||
		pt_camo_batch.category != vkstream_sky.category || pt_camo_batch.motion_objects != vkstream_motion.objects))
		pt_camo_batch_flush();
	if (!vkstream_glass.layer || xgpu_vulkan_image_description(vkstream_glass.layer)->width != size->width ||
		xgpu_vulkan_image_description(vkstream_glass.layer)->height != size->height)
	{
		vkstream_glass.layer = glass_layer_image(vkstream_glass.layer, size->width, size->height);
		vkstream_glass.clean = 0;
	}
	if (!vkstream_glass.layer)
		return 0;

	saved_arena = pt_camo_batch.arena_used;
	entry = &pt_camo_batch.entries[pt_camo_batch.count];
	entry->pipeline_id = vkstream_s->pipeline_id;
	entry->definition = vkstream_s->definition;
	entry->pipeline = vkstream_s->pipeline;
	entry->dynamic = vkstream_s->dynamic;
	entry->uniforms = vkstream_s->uniforms;
	entry->uniforms_serial = vkstream_s->uniforms_serial;
	entry->has_previous_constants = (uint8_t)(vkstream_motion.on != 0);
	memcpy(entry->constants, vkstream_s->constants, entry->has_previous_constants ? sizeof(vkstream_s->constants) :
		(size_t)XGPU_STREAM_PREVIOUS_CONSTANTS * sizeof(vkstream_s->constants[0]));
	memcpy(entry->stages, vkstream_s->stages, sizeof(entry->stages));
	memcpy(entry->border, vkstream_s->border, sizeof(entry->border));
	memcpy(entry->textures, vkstream_s->textures, sizeof(entry->textures));
	entry->textures_serial = vkstream_s->textures_serial;
	memcpy(entry->attributes, input->attributes, sizeof(entry->attributes));
	memcpy(entry->strides, input->strides, sizeof(entry->strides));
	entry->present = input->present;
	memcpy(entry->values, input->values, sizeof(entry->values));
	entry->integers = input->integers;
	entry->primitive = input->primitive;
	entry->count = input->count;
	entry->index_range = input->index_range;
	entry->vertex_offset = input->vertex_offset;
	entry->has_indices = 0;
	entry->indices_offset = 0;
	if (input->indices)
	{
		uint64_t index_bytes = (uint64_t)input->count * sizeof(uint16_t);

		if (index_bytes > GLASS_BATCH_ARENA_LIMIT ||
			!pt_camo_batch_arena_push(input->indices, (uint32_t)index_bytes, &entry->indices_offset))
		{
			pt_camo_batch.arena_used = saved_arena;
			if (pt_camo_batch.count)
			{
				pt_camo_batch_flush();
				return pt_camo_batch_enqueue(input);
			}
			return 0;
		}
		entry->has_indices = 1;
	}
	for (s = 0; s < 16u; s++)
	{
		entry->sources[s] = input->sources[s];
		entry->stream_has_data[s] = 0;
		entry->stream_data_offset[s] = 0;
		if ((input->present & (1u << s)) && !input->sources[s].segment &&
			input->sources[s].data && input->sources[s].bytes)
		{
			if (!pt_camo_batch_arena_push(input->sources[s].data, input->sources[s].bytes, &entry->stream_data_offset[s]))
			{
				pt_camo_batch.arena_used = saved_arena;
				if (pt_camo_batch.count)
				{
					pt_camo_batch_flush();
					return pt_camo_batch_enqueue(input);
				}
				return 0;
			}
			entry->stream_has_data[s] = 1;
			entry->sources[s].data = NULL;
			entry->sources[s].uploaded = 0;
		}
	}
	memcpy(entry->rectangle, rectangle, sizeof(entry->rectangle));
	entry->is_glass = 1;

	if (!pt_camo_batch.count)
	{
		pt_camo_batch.color_id = vkstream_s->color;
		pt_camo_batch.depth_id = vkstream_s->depth;
		pt_camo_batch.samples = vkstream_s->samples;
		pt_camo_batch.views = vkstream_s->views;
		pt_camo_batch.base = vkstream_s->base;
		pt_camo_batch.hud_group = vkstream_s->hud_group;
		pt_camo_batch.color_image = color_target->image;
		pt_camo_batch.depth_image = depth->image;
		pt_camo_batch.category = vkstream_sky.category;
		pt_camo_batch.motion_objects = vkstream_motion.objects;
		memcpy(pt_camo_batch.rect, rectangle, sizeof(pt_camo_batch.rect));
		memcpy(pt_camo_batch.viewport, viewport, sizeof(pt_camo_batch.viewport));
	}
	else
	{
		if (rectangle[0] < pt_camo_batch.rect[0])
			pt_camo_batch.rect[0] = rectangle[0];
		if (rectangle[1] < pt_camo_batch.rect[1])
			pt_camo_batch.rect[1] = rectangle[1];
		if (rectangle[2] > pt_camo_batch.rect[2])
			pt_camo_batch.rect[2] = rectangle[2];
		if (rectangle[3] > pt_camo_batch.rect[3])
			pt_camo_batch.rect[3] = rectangle[3];
	}
	pt_camo_batch.count++;
	return 1;
}

/* Shared invariant between active-camo Pass 1 suppression and Pass 2 refined draw:
Pass 1 may be suppressed IF AND ONLY IF the current draw is a genuine active-camo Pass 1
(opaque/depth-only: !blend && depth_test && depth_write), the bound render targets match
pt_camo_batch_enqueue() + xgpu_vulkan_lt2_pt_camo_draw_refined(), and obj_key has a live
valid refined RT skinned mesh posed on this exact frame. */
static int pt_camo_pass1_skip_refined(void)
{
	const struct xgpu_stream_pipeline_key *key;
	struct stream_target *color_target, *depth;
	uint32_t obj_key;

	if (!vkstream_pt_native_transparents_on() || vkstream_sky.category != TRACED_GLASS_CATEGORY ||
		!vkstream_s->definition || !xgpu_vulkan_lt2_primary_mode() ||
		!xgpu_vulkan_lt2_reflect_glass_ready() || pt_transp_camo_frag() == VK_NULL_HANDLE)
		return 0;
	key = &vkstream_s->definition->key;
	if (key->blend || !key->depth_test || !key->depth_write)
		return 0;
	color_target = vkstream_target_get(vkstream_s->color);
	depth = vkstream_target_get(vkstream_s->depth);
	if (!color_target || color_target->depth || !color_target->image ||
		color_target->format != XGPU_VULKAN_FORMAT_RGBA16F || !color_target->pt_linear ||
		!depth || !depth->depth || !depth->image || depth->multisampled)
		return 0;
	obj_key = pt_camo_object_key_from_material(vkstream_s->uniforms.material);
	if (!obj_key)
		return 0;
	return xgpu_vulkan_rt_camo_mesh(obj_key, NULL);
}

/* Allow multi-part active-camo Pass 1 draws (depth-only when intensity==1.0, or opaque base
model when 0<intensity<1.0) to stay in the already-open (color, depth) pass without splitting
pt_camo_batch across every single sub-mesh of a cloaked unit. */
static int pt_camo_batch_allows_pass1(void)
{
	const struct xgpu_stream_pipeline_key *key;

	if (!pt_camo_batch.count || !vkstream_s->definition)
		return 0;
	if (pt_camo_batch.color_id != vkstream_s->color || pt_camo_batch.depth_id != vkstream_s->depth ||
		pt_camo_batch.category != vkstream_sky.category)
		return 0;
	key = &vkstream_s->definition->key;
	if (key->depth_test && key->depth_write && !key->blend)
		return 1;
	return 0;
}

/* ---------- Wave 21C: Post-3D HUD Pass Coalescing

Halo draws the 2D HUD in 3 render passes:
  Pass 1: weapon/unit HUD onto (back_buffer, depth_buffer)
  Pass 2: 64x64 motion sensor blips onto aux target 4 (no depth, independent of Pass 1)
  Pass 3: motion sensor composite + remaining HUD onto (back_buffer, depth_buffer)

Queueing Pass 1 draws in hud_batch allows Pass 2 (64x64 motion sensor) to run first,
then Pass 1 replays onto (back_buffer, depth_buffer) with XGPU_VK_HINT_DEPTH_DISCARD
(LOAD_OP_DONT_CARE + STORE_OP_DONT_CARE on unused post-3D depth/stencil) and leaves the
pass open so Pass 3 appends directly into the same single 4K render pass. */

#define HUD_BATCH_MAX         256u
#define HUD_BATCH_ARENA_LIMIT (4u << 20)

static struct
{
	struct glass_batch_entry *entries;
	struct glass_batch_saved *saved;
	uint32_t count;
	uint32_t color_id, depth_id, samples, views, base;
	int hud_group;
	struct xgpu_vulkan_image *color_image, *depth_image;
	uint32_t category;
	int motion_objects;
	int in_aux;
	int aux_drawn;
	int flushing;
	uint32_t aux_target_id;
	unsigned char *arena;
	uint32_t arena_used, arena_capacity;
} hud_batch;

static int hud_batch_arena_push(const void *data, uint32_t bytes, uint32_t *offset_out)
{
	uint32_t aligned = (hud_batch.arena_used + 15u) & ~15u;
	uint32_t needed;

	if (!bytes)
	{
		*offset_out = aligned;
		return 1;
	}
	if (bytes > HUD_BATCH_ARENA_LIMIT || aligned > HUD_BATCH_ARENA_LIMIT - bytes)
		return 0;
	needed = aligned + bytes;
	if (needed > hud_batch.arena_capacity)
	{
		uint32_t cap = hud_batch.arena_capacity ? hud_batch.arena_capacity : 65536u;
		unsigned char *grown;

		while (cap < needed)
		{
			if (cap >= HUD_BATCH_ARENA_LIMIT)
			{
				cap = HUD_BATCH_ARENA_LIMIT;
				break;
			}
			cap *= 2u;
		}
		if (cap < needed)
			return 0;
		grown = realloc(hud_batch.arena, cap);
		if (!grown)
			return 0;
		hud_batch.arena = grown;
		hud_batch.arena_capacity = cap;
	}
	memcpy(hud_batch.arena + aligned, data, bytes);
	hud_batch.arena_used = needed;
	*offset_out = aligned;
	return 1;
}

static void hud_batch_make_input(struct glass_batch_entry *entry, struct draw_input *input)
{
	uint32_t s;

	memset(input, 0, sizeof(*input));
	for (s = 0; s < 16u; s++)
	{
		if (entry->stream_has_data[s])
			entry->sources[s].data = hud_batch.arena + entry->stream_data_offset[s];
	}
	input->attributes = entry->attributes;
	input->strides = entry->strides;
	input->present = entry->present;
	input->sources = entry->sources;
	input->values = (const float (*)[4])entry->values;
	input->integers = entry->integers;
	input->primitive = entry->primitive;
	input->count = entry->count;
	input->indices = entry->has_indices ? (const uint16_t *)(hud_batch.arena + entry->indices_offset) : NULL;
	input->index_range = entry->index_range;
	input->vertex_offset = entry->vertex_offset;
}

void vkstream_hud_batch_frame_reset(void)
{
	hud_batch.in_aux = 0;
	hud_batch.aux_drawn = 0;
	hud_batch.aux_target_id = 0;
}

void vkstream_hud_batch_flush(void)
{
	uint32_t count = hud_batch.count;
	struct glass_batch_saved *saved = hud_batch.saved;
	const struct glass_batch_entry *prev_applied = NULL;
	uint32_t i;
	int keep_bound;

	if (!count || hud_batch.flushing)
		return;
	hud_batch.flushing = 1;
	hud_batch.count = 0;
	hud_batch.in_aux = 0;
	hud_batch.aux_target_id = 0;

	saved->pipeline_id = vkstream_s->pipeline_id;
	saved->definition = vkstream_s->definition;
	saved->pipeline = vkstream_s->pipeline;
	saved->dynamic = vkstream_s->dynamic;
	saved->uniforms = vkstream_s->uniforms;
	saved->uniforms_serial = vkstream_s->uniforms_serial;
	saved->uniforms_set = vkstream_s->uniforms_set;
	saved->uniforms_dirty = vkstream_s->uniforms_dirty;
	saved->uniforms_dirty_mask = vkstream_s->uniforms_dirty_mask;
	memcpy(saved->constants, vkstream_s->constants, sizeof(saved->constants));
	memcpy(saved->stages, vkstream_s->stages, sizeof(saved->stages));
	memcpy(saved->border, vkstream_s->border, sizeof(saved->border));
	memcpy(saved->textures, vkstream_s->textures, sizeof(saved->textures));
	saved->textures_dirty = vkstream_s->textures_dirty;
	saved->feedback_bound = vkstream_s->feedback_bound;
	saved->textures_serial = vkstream_s->textures_serial;
	saved->color = vkstream_s->color;
	saved->depth = vkstream_s->depth;
	saved->samples = vkstream_s->samples;
	saved->views = vkstream_s->views;
	saved->base = vkstream_s->base;
	saved->hud_group = vkstream_s->hud_group;
	saved->sky_category = vkstream_sky.category;
	saved->motion_objects = vkstream_motion.objects;

	vkstream_s->color = hud_batch.color_id;
	vkstream_s->depth = hud_batch.depth_id;
	vkstream_s->samples = hud_batch.samples;
	vkstream_s->views = hud_batch.views;
	vkstream_s->base = hud_batch.base;
	vkstream_s->hud_group = hud_batch.hud_group;
	vkstream_sky.category = hud_batch.category;
	vkstream_motion.objects = hud_batch.motion_objects;

	vkstream_coalesced_draw_flush();
	vkstream_s->bound_mode = -1;
	vkstream_targets_bind();
	if (vkstream_pt_collapse_d3d8() && vkstream_post_3d_view && hud_batch.depth_image)
		xgpu_vulkan_pass_next_hint(XGPU_VK_HINT_DEPTH_DISCARD);

	for (i = 0; i < count; i++)
	{
		struct draw_input input;

		glass_batch_apply(&hud_batch.entries[i], prev_applied);
		prev_applied = &hud_batch.entries[i];
		hud_batch_make_input(&hud_batch.entries[i], &input);
		(void)vkstream_draw_pipeline(&input, 0);
	}
	vkstream_coalesced_draw_flush();

	keep_bound = saved->color == hud_batch.color_id && saved->depth == hud_batch.depth_id &&
		saved->samples == hud_batch.samples && saved->views == hud_batch.views &&
		saved->base == hud_batch.base && saved->hud_group == hud_batch.hud_group;

	vkstream_s->pipeline_id = saved->pipeline_id;
	vkstream_s->definition = saved->definition;
	vkstream_s->pipeline = saved->pipeline;
	vkstream_s->dynamic = saved->dynamic;
	vkstream_s->uniforms = saved->uniforms;
	vkstream_s->uniforms_serial = saved->uniforms_serial;
	vkstream_s->uniforms_set = saved->uniforms_set;
	vkstream_s->uniforms_dirty = 1;
	vkstream_s->uniforms_dirty_mask = UNIFORMS_DIRTY_ALL;
	memcpy(vkstream_s->constants, saved->constants, sizeof(vkstream_s->constants));
	vkstream_s->constants_changed[0] = vkstream_s->constants_changed[1] = vkstream_s->constants_changed[2] = ~(uint64_t)0;
	vkstream_s->constants_both_uploaded = 0;
	vkstream_s->effect_valid = 0;
	vkstream_s->uniforms_effect = 0;
	memcpy(vkstream_s->stages, saved->stages, sizeof(vkstream_s->stages));
	memcpy(vkstream_s->border, saved->border, sizeof(vkstream_s->border));
	memcpy(vkstream_s->textures, saved->textures, sizeof(vkstream_s->textures));
	vkstream_s->feedback_bound = saved->feedback_bound;
	vkstream_s->textures_dirty = vkstream_s->textures_serial != saved->textures_serial ? TEXTURES_ALL : saved->textures_dirty;
	vkstream_s->textures_serial = saved->textures_serial;
	vkstream_s->color = saved->color;
	vkstream_s->depth = saved->depth;
	vkstream_s->samples = saved->samples;
	vkstream_s->views = saved->views;
	vkstream_s->base = saved->base;
	vkstream_s->hud_group = saved->hud_group;
	vkstream_sky.category = saved->sky_category;
	vkstream_motion.objects = saved->motion_objects;
	if (!keep_bound)
		vkstream_s->bound_mode = -1;
	hud_batch.arena_used = 0;
	hud_batch.flushing = 0;
}

/* Called at the top of targets_bind() (outside stream_set_targets so standalone
   unit tests stay untouched). Returns 1 if returning from the aux motion-sensor
   target back to the main HUD target and vkstream_hud_batch_flush() already
   bound and opened the coalesced HUD pass. */
int vkstream_hud_batch_on_targets_bind(void)
{
	if (!hud_batch.count || hud_batch.flushing)
		return 0;
	if (vkstream_s->preparing || vkstream_prepass.active)
	{
		vkstream_hud_batch_flush();
		return 0;
	}
	if (!hud_batch.in_aux)
	{
		if (vkstream_s->color == hud_batch.color_id && vkstream_s->depth == hud_batch.depth_id &&
			vkstream_s->samples == hud_batch.samples && vkstream_s->views == hud_batch.views &&
			vkstream_s->base == hud_batch.base && vkstream_s->hud_group == hud_batch.hud_group)
			return 0;
		if (!hud_batch.aux_drawn && vkstream_s->color != 0 && vkstream_s->color != hud_batch.color_id &&
			vkstream_s->depth == 0 && vkstream_s->samples <= 1u && vkstream_s->views <= 1u)
		{
			struct stream_target *t = vkstream_target_get(vkstream_s->color);

			if (t && !t->depth && t->image && t->width <= 256u && t->height <= 256u)
			{
				hud_batch.in_aux = 1;
				hud_batch.aux_target_id = vkstream_s->color;
				return 0;
			}
		}
		vkstream_hud_batch_flush();
		return 0;
	}
	if (vkstream_s->color == hud_batch.aux_target_id && vkstream_s->depth == 0)
		return 0;
	hud_batch.in_aux = 0;
	hud_batch.aux_target_id = 0;
	hud_batch.aux_drawn = 1;
	if (vkstream_s->color == hud_batch.color_id && vkstream_s->depth == hud_batch.depth_id &&
		vkstream_s->samples == hud_batch.samples && vkstream_s->views == hud_batch.views &&
		vkstream_s->base == hud_batch.base && vkstream_s->hud_group == hud_batch.hud_group)
	{
		vkstream_hud_batch_flush();
		return 1;
	}
	vkstream_hud_batch_flush();
	return 0;
}

void vkstream_hud_batch_on_clear(uint32_t color_id, uint32_t depth_id)
{
	if (!hud_batch.count)
		return;
	if (hud_batch.in_aux && color_id == hud_batch.aux_target_id && depth_id == 0)
		return;
	vkstream_hud_batch_flush();
}

static void hud_batch_aux_check_feedback(void)
{
	uint32_t s;

	if (!hud_batch.count || !hud_batch.in_aux)
		return;
	for (s = 0; s < XGPU_STREAM_TEXTURE_STAGES; s++)
	{
		if (vkstream_s->stages[s].stage.source == _source_target &&
			vkstream_s->stages[s].stage.target == hud_batch.color_id)
		{
			vkstream_hud_batch_flush();
			return;
		}
	}
}

static int hud_batch_enqueue(const struct draw_input *input)
{
	const struct xgpu_stream_pipeline_key *key;
	struct stream_target *color_t, *depth_t;
	struct glass_batch_entry *entry;
	uint32_t saved_arena, s;

	if (!vkstream_pt_collapse_d3d8() || !vkstream_post_3d_view || !xgpu_vulkan_pt_on() ||
		vkstream_s->preparing || vkstream_prepass.active || vkstream_s->pt_linear_3d ||
		vkstream_sky.category != HUD_CATEGORY || hud_batch.aux_drawn || hud_batch.in_aux ||
		vkstream_s->samples > 1u || vkstream_s->views > 1u ||
		!vkstream_s->pipeline_id || vkstream_s->pipeline_id >= XGPU_STREAM_PIPELINES ||
		!vkstream_s->definition || !input->count)
		return 0;
	key = &vkstream_s->definition->key;
	if (key->depth_test || key->depth_write || key->stencil_test)
		return 0;
	for (s = 0; s < XGPU_STREAM_TEXTURE_STAGES; s++)
	{
		if (vkstream_s->stages[s].stage.source == _source_target)
			return 0;
	}
	color_t = vkstream_target_get(vkstream_s->color);
	depth_t = vkstream_target_get(vkstream_s->depth);
	if (!color_t || color_t->depth || !color_t->image || color_t->multisampled ||
		(vkstream_s->depth && (!depth_t || !depth_t->image)))
		return 0;
	if (!hud_batch.entries)
	{
		hud_batch.entries = calloc(HUD_BATCH_MAX, sizeof(*hud_batch.entries));
		hud_batch.saved = calloc(1, sizeof(*hud_batch.saved));
		if (!hud_batch.entries || !hud_batch.saved)
		{
			free(hud_batch.entries);
			free(hud_batch.saved);
			hud_batch.entries = NULL;
			hud_batch.saved = NULL;
			return 0;
		}
	}
	if (hud_batch.count && (hud_batch.count >= HUD_BATCH_MAX ||
		hud_batch.color_id != vkstream_s->color || hud_batch.depth_id != vkstream_s->depth ||
		hud_batch.color_image != color_t->image ||
		hud_batch.depth_image != (depth_t ? depth_t->image : NULL) ||
		hud_batch.samples != vkstream_s->samples || hud_batch.views != vkstream_s->views ||
		hud_batch.base != vkstream_s->base || hud_batch.hud_group != vkstream_s->hud_group ||
		hud_batch.category != vkstream_sky.category || hud_batch.motion_objects != vkstream_motion.objects))
	{
		vkstream_hud_batch_flush();
		return 0;
	}
	vkstream_textures_bind();
	if (vkstream_s->feedback_bound)
		return 0;

	saved_arena = hud_batch.arena_used;
	entry = &hud_batch.entries[hud_batch.count];
	entry->pipeline_id = vkstream_s->pipeline_id;
	entry->definition = vkstream_s->definition;
	entry->pipeline = vkstream_s->pipeline;
	entry->dynamic = vkstream_s->dynamic;
	entry->uniforms = vkstream_s->uniforms;
	entry->uniforms_serial = vkstream_s->uniforms_serial;
	entry->has_previous_constants = 0;
	memcpy(entry->constants, vkstream_s->constants,
		(size_t)XGPU_STREAM_PREVIOUS_CONSTANTS * sizeof(vkstream_s->constants[0]));
	memcpy(entry->stages, vkstream_s->stages, sizeof(entry->stages));
	memcpy(entry->border, vkstream_s->border, sizeof(entry->border));
	memcpy(entry->textures, vkstream_s->textures, sizeof(entry->textures));
	entry->textures_serial = vkstream_s->textures_serial;
	memcpy(entry->attributes, input->attributes, sizeof(entry->attributes));
	memcpy(entry->strides, input->strides, sizeof(entry->strides));
	entry->present = input->present;
	memcpy(entry->values, input->values, sizeof(entry->values));
	entry->integers = input->integers;
	entry->primitive = input->primitive;
	entry->count = input->count;
	entry->index_range = input->index_range;
	entry->vertex_offset = input->vertex_offset;
	entry->has_indices = 0;
	entry->indices_offset = 0;
	if (input->indices)
	{
		uint64_t index_bytes = (uint64_t)input->count * sizeof(uint16_t);

		if (index_bytes > HUD_BATCH_ARENA_LIMIT ||
			!hud_batch_arena_push(input->indices, (uint32_t)index_bytes, &entry->indices_offset))
		{
			hud_batch.arena_used = saved_arena;
			vkstream_hud_batch_flush();
			return 0;
		}
		entry->has_indices = 1;
	}
	for (s = 0; s < 16u; s++)
	{
		entry->sources[s] = input->sources[s];
		entry->stream_has_data[s] = 0;
		entry->stream_data_offset[s] = 0;
		if ((input->present & (1u << s)) && !input->sources[s].segment &&
			input->sources[s].data && input->sources[s].bytes)
		{
			if (!hud_batch_arena_push(input->sources[s].data, input->sources[s].bytes, &entry->stream_data_offset[s]))
			{
				hud_batch.arena_used = saved_arena;
				vkstream_hud_batch_flush();
				return 0;
			}
			entry->stream_has_data[s] = 1;
			entry->sources[s].data = NULL;
			entry->sources[s].uploaded = 0;
		}
	}
	memset(entry->rectangle, 0, sizeof(entry->rectangle));
	entry->is_glass = 0;
	if (!hud_batch.count)
	{
		hud_batch.color_id = vkstream_s->color;
		hud_batch.depth_id = vkstream_s->depth;
		hud_batch.samples = vkstream_s->samples;
		hud_batch.views = vkstream_s->views;
		hud_batch.base = vkstream_s->base;
		hud_batch.hud_group = vkstream_s->hud_group;
		hud_batch.color_image = color_t->image;
		hud_batch.depth_image = depth_t ? depth_t->image : NULL;
		hud_batch.category = vkstream_sky.category;
		hud_batch.motion_objects = vkstream_motion.objects;
	}
	hud_batch.count++;
	return 1;
}

/* Pre-warm depth_copy ONCE at TRACED_GLASS_CATEGORY entry when already allocated & stale
so soft particles / z-sprites never split the single linear-HDR (color, depth) pass mid-way.
Skipped when native read-only depth layout (HALO_VULKAN_READONLY_DEPTH=1) is active. */
static void pt_transparents_prewarm_depth_copy(void)
{
	struct stream_target *depth;

	if (!vkstream_pt_native_transparents_on() || xgpu_vulkan_readonly_depth_active())
		return;
	depth = vkstream_target_get(vkstream_s->depth);
	if (depth && depth->depth && depth->image && !depth->multisampled &&
		depth->depth_copy &&
		(depth->depth_copied_from != depth->image || depth->depth_copied != depth->depth_writes))
		(void)vkstream_target_depth_sampled(depth);
}

/* the traced glass (the struct traced above), as the view's queued
transparents begin: the glass over what the view has drawn, in the
window's colour, before the transparents in front of it are drawn over it */
void vkstream_traced_glass(void)
{
	struct stream_target *color_target;
	struct xgpu_vulkan_image *color;
	const struct xgpu_vulkan_image_description *size;
	int32_t rectangle[4];
	int axis;

	vkstream_glass_batch_flush();
	pt_transparents_prewarm_depth_copy();

	if (vkstream_s->preparing || !xgpu_vulkan_lt_mode() || !vkstream_s->capabilities.ray_queries || vkstream_s->samples > 1 ||
		vkstream_s->views > 1 || !xgpu_vulkan_lt2_reflect_glass_ready() || !xgpu_vulkan_rt_glass_count())
		return;
	color_target = vkstream_target_get(vkstream_s->color);
	color = color_target ? color_target->image : NULL;
	if (!color)
		return;
	size = xgpu_vulkan_image_description(color);
	if (size->samples > 1 || size->depth_or_layers > 1)
		return;
	/* (the pre-pass's window corners, within the window) */
	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? size->height : size->width);

		rectangle[axis] = vkstream_glass.corners[axis] < 0 ? 0 : vkstream_glass.corners[axis] > extent ? extent : vkstream_glass.corners[axis];
		rectangle[axis + 2] = vkstream_glass.corners[axis + 2] < rectangle[axis] ? rectangle[axis] :
			vkstream_glass.corners[axis + 2] > extent ? extent : vkstream_glass.corners[axis + 2];
	}
	if (rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
		return;
	{
		int screen_mode = DRAW_SCREEN_IN_PLACE;
		struct xgpu_vulkan_image *screen = draw_compute_screen_acquire(color_target, color, size, rectangle, &screen_mode);

		if (!screen)
		{
			if (!vkstream_traced.said)
				host_logf(HOST_LOG_WARN, "vulkan: lt2: traced glass not drawn: the window's colour (format %u) has no "
					"storage copy on this device", (unsigned)size->format);
			vkstream_traced.said = 1;
			return;
		}
		vkstream_coalesced_draw_flush();
		if (vkstream_pending_clear.active && vkstream_pending_clear.color_image == color)
			vkstream_pending_clear_flush(1, 0, 0);
		if (xgpu_vulkan_dlss_rr_linear_pending())
			xgpu_vulkan_dlss_rr_flush_linear(color);
		if (screen_mode != DRAW_SCREEN_IN_PLACE)
			xgpu_vulkan_image_copy_rectangle(color, 0, screen, rectangle);
		if (xgpu_vulkan_lt2_reflect_traced_glass(screen, rectangle, vkstream_glass.corners))
		{
			if (screen_mode == DRAW_SCREEN_PING_PONG)
			{
				if (!vkstream_target_ping_pong_commit(color_target))
					xgpu_vulkan_image_copy_rectangle(screen, 0, color, rectangle);
			}
			else if (screen_mode == DRAW_SCREEN_SCRATCH)
				xgpu_vulkan_image_copy_rectangle(screen, 0, color, rectangle);
			vkstream_refraction.copied_from = NULL;
			if (vkstream_traced.said != 2)
				host_logf(HOST_LOG_INFO, "vulkan: lt2: traced glass drawn over the view (%dx%d)",
					(int)(rectangle[2] - rectangle[0]), (int)(rectangle[3] - rectangle[1]));
			vkstream_traced.said = 2;
		}
		vkstream_targets_bind();
	}
}

/* the water's refraction's textures (the struct refraction above): the
stages' and in textures 1 and 2 the window's colour and depth as they are
now, copied (in the stream's order, before the draw: the screen the pass
reads is the one it is drawn over). 0 where they cannot be: an error that
fails the run (xgpu_vulkan_fail), the pass not drawn (the screen as it
was, unbent), never another draw's screen */
static struct xgpu_vulkan_image *refraction_screen_copy_rect(struct xgpu_vulkan_image *src,
	const struct xgpu_vulkan_image_description *size, const int32_t rectangle[4])
{
	if (!src || !size || !rectangle || rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
		return NULL;
	if (!vkstream_refraction.screen || xgpu_vulkan_image_description(vkstream_refraction.screen)->width != size->width ||
		xgpu_vulkan_image_description(vkstream_refraction.screen)->height != size->height ||
		xgpu_vulkan_image_description(vkstream_refraction.screen)->format != size->format)
	{
		struct xgpu_vulkan_image_description description;

		xgpu_vulkan_image_destroy(vkstream_refraction.screen);
		vkstream_refraction.copied_from = NULL;
		refraction_copy_bounds.valid = 0;
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = size->format;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
		description.width = size->width;
		description.height = size->height;
		description.depth_or_layers = 1;
		description.levels = 1;
		vkstream_refraction.screen = xgpu_vulkan_image_create(&description);
		if (!vkstream_refraction.screen)
			return NULL;
	}
	vkstream_refraction.copied_from = NULL;
	refraction_copy_bounds.valid = 0;
	xgpu_vulkan_image_copy_rectangle(src, 0, vkstream_refraction.screen, rectangle);
	return vkstream_refraction.screen;
}

static void refraction_water_padded_rect(const struct xgpu_vulkan_image_description *size, int32_t out[4])
{
	int32_t vp[4], rect[4], vp_w, vp_h, pad_x, pad_y;

	if (vkstream_s->dynamic.viewport[2] > 0 && vkstream_s->dynamic.viewport[3] > 0)
	{
		vp[0] = vkstream_s->dynamic.viewport[0] < 0 ? 0 : vkstream_s->dynamic.viewport[0];
		vp[1] = vkstream_s->dynamic.viewport[1] < 0 ? 0 : vkstream_s->dynamic.viewport[1];
		vp[2] = vkstream_s->dynamic.viewport[0] + vkstream_s->dynamic.viewport[2];
		vp[3] = vkstream_s->dynamic.viewport[1] + vkstream_s->dynamic.viewport[3];
		if (vp[2] > (int32_t)size->width)
			vp[2] = (int32_t)size->width;
		if (vp[3] > (int32_t)size->height)
			vp[3] = (int32_t)size->height;
	}
	else
	{
		vp[0] = vp[1] = 0;
		vp[2] = (int32_t)size->width;
		vp[3] = (int32_t)size->height;
	}
	if (vp[2] <= vp[0] || vp[3] <= vp[1])
	{
		vp[0] = vp[1] = 0;
		vp[2] = (int32_t)size->width;
		vp[3] = (int32_t)size->height;
	}
	memcpy(rect, vp, sizeof(rect));
	if (vkstream_s->dynamic.scissor[2] > 0 && vkstream_s->dynamic.scissor[3] > 0)
	{
		int32_t sc0 = vkstream_s->dynamic.scissor[0];
		int32_t sc1 = vkstream_s->dynamic.scissor[1];
		int32_t sc2 = sc0 + vkstream_s->dynamic.scissor[2];
		int32_t sc3 = sc1 + vkstream_s->dynamic.scissor[3];

		if (sc0 > rect[0])
			rect[0] = sc0;
		if (sc1 > rect[1])
			rect[1] = sc1;
		if (sc2 < rect[2])
			rect[2] = sc2;
		if (sc3 < rect[3])
			rect[3] = sc3;
	}
	if (rect[2] <= rect[0] || rect[3] <= rect[1])
		memcpy(rect, vp, sizeof(rect));
	vp_w = vp[2] - vp[0];
	vp_h = vp[3] - vp[1];
	/* Safe Snell refraction margin (~8.3% of viewport, min 64 px) so bent
	   rays in xgpu_spirv.c:water_refraction() never sample uncopied pixels. */
	pad_x = (vp_w + 11) / 12;
	pad_y = (vp_h + 11) / 12;
	if (pad_x < 64)
		pad_x = 64;
	if (pad_y < 64)
		pad_y = 64;
	out[0] = rect[0] - pad_x;
	out[1] = rect[1] - pad_y;
	out[2] = rect[2] + pad_x;
	out[3] = rect[3] + pad_y;
	if (out[0] < vp[0])
		out[0] = vp[0];
	if (out[1] < vp[1])
		out[1] = vp[1];
	if (out[2] > vp[2])
		out[2] = vp[2];
	if (out[3] > vp[3])
		out[3] = vp[3];
}

int vkstream_refraction_textures(struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES], int writes_depth,
	int *reads_depth_out)
{
	struct stream_target *color_target = vkstream_target_get(vkstream_s->color), *depth = vkstream_target_get(vkstream_s->depth);
	struct xgpu_vulkan_image *color = color_target ? color_target->image : NULL, *depth_copy = NULL;
	const struct xgpu_vulkan_image_description *size = color ? xgpu_vulkan_image_description(color) : NULL;
	struct xgpu_vulkan_sampler_description sampler;
	const char *why = NULL;
	int reads_depth = 0;

	if (reads_depth_out)
		*reads_depth_out = 0;
	memcpy(textures, vkstream_s->textures, sizeof(vkstream_s->textures));
	if (!size)
		why = "no window colour";
	else if (vkstream_s->samples > 1 || !depth || !depth->depth || !depth->image || depth->multisampled)
		why = "no single-sampled window depth";
	else if (!writes_depth && xgpu_vulkan_readonly_depth_active())
	{
		depth_copy = depth->image;
		reads_depth = 1;
	}
	else if (!(depth_copy = vkstream_target_depth_sampled(depth)))
		why = "its depth cannot be copied";
	if (!why && (!vkstream_refraction.screen || xgpu_vulkan_image_description(vkstream_refraction.screen)->width != size->width ||
		xgpu_vulkan_image_description(vkstream_refraction.screen)->height != size->height ||
		xgpu_vulkan_image_description(vkstream_refraction.screen)->format != size->format))
	{
		struct xgpu_vulkan_image_description description;

		xgpu_vulkan_image_destroy(vkstream_refraction.screen);
		vkstream_refraction.copied_from = NULL;
		refraction_copy_bounds.valid = 0;
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = size->format;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
		description.width = size->width;
		description.height = size->height;
		description.depth_or_layers = 1;
		description.levels = 1;
		vkstream_refraction.screen = xgpu_vulkan_image_create(&description);
		if (!vkstream_refraction.screen)
			why = "its screen's copy cannot be made";
	}
	if (why)
	{
		xgpu_vulkan_fail("water refraction: not drawn (pipeline %u): %s", (unsigned)vkstream_s->pipeline_id, why);
		return 0;
	}
	/* Wave 75A: Copy only the padded bounding rectangle of the water draw and
	   reuse the pre-refraction snapshot across consecutive water clusters.
	   If a later cluster extends past the already-copied region, copy only
	   the uncovered disjoint strips of (union \ covered) so already-refracted
	   pixels inside covered are never overwritten and no gaps remain. */
	{
		int32_t want[4];
		uint64_t serial = xgpu_vulkan_serial();
		int snap_valid = vkstream_refraction.copied_from == color &&
			vkstream_refraction.copied_serial == serial &&
			vkstream_refraction.copied_written == color_target->written &&
			refraction_copy_bounds.valid;

		refraction_water_padded_rect(size, want);
		if (!snap_valid)
		{
			vkstream_coalesced_draw_flush();
			xgpu_vulkan_image_copy_rectangle(color, 0, vkstream_refraction.screen, want);
			vkstream_refraction.copied_from = color;
			vkstream_refraction.copied_serial = serial;
			vkstream_refraction.copied_written = color_target->written;
			memcpy(refraction_copy_bounds.rect, want, sizeof(want));
			refraction_copy_bounds.valid = 1;
			refraction_copy_bounds.full = want[0] <= 0 && want[1] <= 0 &&
				want[2] >= (int32_t)size->width && want[3] >= (int32_t)size->height;
		}
		else if (want[0] < refraction_copy_bounds.rect[0] || want[1] < refraction_copy_bounds.rect[1] ||
			want[2] > refraction_copy_bounds.rect[2] || want[3] > refraction_copy_bounds.rect[3])
		{
			int32_t cov[4], uni[4], strip[4];

			memcpy(cov, refraction_copy_bounds.rect, sizeof(cov));
			uni[0] = want[0] < cov[0] ? want[0] : cov[0];
			uni[1] = want[1] < cov[1] ? want[1] : cov[1];
			uni[2] = want[2] > cov[2] ? want[2] : cov[2];
			uni[3] = want[3] > cov[3] ? want[3] : cov[3];
			vkstream_coalesced_draw_flush();
			if (uni[1] < cov[1])
			{
				strip[0] = uni[0]; strip[1] = uni[1]; strip[2] = uni[2]; strip[3] = cov[1];
				xgpu_vulkan_image_copy_rectangle(color, 0, vkstream_refraction.screen, strip);
			}
			if (cov[3] < uni[3])
			{
				strip[0] = uni[0]; strip[1] = cov[3]; strip[2] = uni[2]; strip[3] = uni[3];
				xgpu_vulkan_image_copy_rectangle(color, 0, vkstream_refraction.screen, strip);
			}
			if (uni[0] < cov[0])
			{
				strip[0] = uni[0]; strip[1] = cov[1]; strip[2] = cov[0]; strip[3] = cov[3];
				xgpu_vulkan_image_copy_rectangle(color, 0, vkstream_refraction.screen, strip);
			}
			if (cov[2] < uni[2])
			{
				strip[0] = cov[2]; strip[1] = cov[1]; strip[2] = uni[2]; strip[3] = cov[3];
				xgpu_vulkan_image_copy_rectangle(color, 0, vkstream_refraction.screen, strip);
			}
			memcpy(refraction_copy_bounds.rect, uni, sizeof(uni));
			refraction_copy_bounds.full = uni[0] <= 0 && uni[1] <= 0 &&
				uni[2] >= (int32_t)size->width && uni[3] >= (int32_t)size->height;
		}
	}
	memset(&sampler, 0, sizeof(sampler));
	sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
	sampler.anisotropy = 1;
	sampler.mip = XGPU_VULKAN_MIP_NONE;
	/* (the screen between its pixels, as the bent point falls; the depth
	by texel) */
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_LINEAR;
	textures[REFRACTION_SCREEN_BINDING].kind = XGPU_VULKAN_IMAGE_2D;
	textures[REFRACTION_SCREEN_BINDING].sampler = xgpu_vulkan_sampler(&sampler);
	textures[REFRACTION_SCREEN_BINDING].image = vkstream_refraction.screen;
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
	textures[REFRACTION_DEPTH_BINDING].kind = XGPU_VULKAN_IMAGE_2D;
	textures[REFRACTION_DEPTH_BINDING].sampler = xgpu_vulkan_sampler(&sampler);
	textures[REFRACTION_DEPTH_BINDING].image = depth_copy;
	if (reads_depth_out)
		*reads_depth_out = reads_depth;
	if (!vkstream_refraction.said)
	{
		vkstream_refraction.said = 1;
		host_logf(HOST_LOG_INFO, "vulkan: water refraction: the screen under the water bent by its ripples "
			"(pipeline %u first)", (unsigned)vkstream_s->pipeline_id);
	}
	return 1;
}

/* ---------- the ray-traced lighting's deferred decals (the struct decal above) */

/* the game's categories of the level's decals (and the diffuse texture
pass between them, which the compose lit) */
int vkstream_decal_categories(uint32_t category)
{
	return category >= DECAL_CATEGORY_LIGHT && category <= DECAL_CATEGORY_SECONDARY;
}

/* a decal's blend mode on the material pass's targets (xgpu_spirv.h's
XGPU_SPIRV_DECAL_*) from its own blend (rasterizer_xbox.c's
rasterizer_set_framebuffer_blend_function's), drawn before the diffuse
texture pass (under) or after it; 0 none (unblended, min, max: not affine) */
static int decal_mode(const struct xgpu_stream_pipeline_key *key, int under)
{
	int source = key->blend_source, destination = key->blend_destination, operation = key->blend_operation;

	if (!key->blend)
		return XGPU_SPIRV_DECAL_NONE;
	if (operation == XGPU_BLEND_ADD && source == XGPU_BLEND_DESTINATION_COLOR && destination == XGPU_BLEND_ZERO)
		return XGPU_SPIRV_DECAL_MULTIPLY;
	if (operation == XGPU_BLEND_ADD && source == XGPU_BLEND_DESTINATION_COLOR &&
		destination == XGPU_BLEND_SOURCE_COLOR)
		return XGPU_SPIRV_DECAL_DOUBLE_MULTIPLY;
	if (operation == XGPU_BLEND_ADD && source == XGPU_BLEND_SOURCE_ALPHA &&
		destination == XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA)
		return under ? XGPU_SPIRV_DECAL_UNDER : XGPU_SPIRV_DECAL_OVER;
	if (operation == XGPU_BLEND_ADD && source == XGPU_BLEND_ONE && destination == XGPU_BLEND_ONE)
		return under ? XGPU_SPIRV_DECAL_LIGHT : XGPU_SPIRV_DECAL_EMISSION;
	if (operation == XGPU_BLEND_REVERSE_SUBTRACT && source == XGPU_BLEND_ONE && destination == XGPU_BLEND_ONE)
		return under ? XGPU_SPIRV_DECAL_LIGHT_SUBTRACT : XGPU_SPIRV_DECAL_EMISSION;
	if (operation == XGPU_BLEND_ADD && source == XGPU_BLEND_ONE && destination == XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA)
		return under ? XGPU_SPIRV_DECAL_PREMULTIPLIED_LIGHT : XGPU_SPIRV_DECAL_PREMULTIPLIED;
	return XGPU_SPIRV_DECAL_NONE;
}

/* (a map prepared, where the game's categories are not sent) a draw whose
pixel shader is the game's decal shader (rasterizer_xbox_decals.c's
_rasterizer_decals_begin and blend function's: one texture times the
vertex colour into r0, the final combiner r0; the combiner states by
xdk_pdb.h's D3DRS_PS* order: ALPHAOUTPUTS0 26, FINALCOMBINERINPUTSABCD 8,
EFG 9, RGBINPUTS0 34, RGBOUTPUTS0 45) */
static int decal_shader(const struct xgpu_stream_pipeline_define *definition)
{
	const uint32_t *state = definition->key.pixel.combiner_state;

	return definition->key.blend && state[8] == 0x0000000Cu && state[9] == 0x00001C00u && state[45] == 0xC00u &&
		state[46] == 0xC00u && state[27] == 0xC00u && (state[34] == 0x08040000u || state[34] == 0x28240820u ||
		state[34] == 0xA8240820u);
}

/* the pipeline of the decal's variant being drawn or made (draw_pipeline):
its attachments the diffuse albedo, the emission, the specular albedo
(blended as the first, its rgb alone; the specular written by a multiply
after the diffuse texture pass alone, the reflection's mask Halo's multiply
writes) and the decals' light (added to) */
void vkstream_decal_pipeline(struct xgpu_vulkan_pipeline_description *pipeline)
{
	int mode = vkstream_decal->making;
	int pt_native_decal = vkstream_s->preparing ?
		(xgpu_vulkan_lt_mode() && xgpu_vulkan_lt2_pt_native_gbuffer_wanted() && !(vkstream_material->check > 0) &&
			xgpu_vulkan_lt2_primary_mode() > 0 && vkstream_pt_fast_path_on() && xgpu_vulkan_rt_has_structure()) :
		(vkstream_prepass.pt_native || !vkstream_material->targets[1]);
	uint8_t window_format = pipeline->color_format;

	pipeline->color_format = vkstream_material_diffuse_format();
	pipeline->color_read = pipeline->color_store = 0;
	pipeline->color_mask = 7;
	pipeline->samples = 1;
	pipeline->view_mask = 0;
	pipeline->depth_write = 0;
	pipeline->blend = 1;
	pipeline->blend_operation = XGPU_BLEND_ADD;
	switch (mode)
	{
	case XGPU_SPIRV_DECAL_MULTIPLY:
	case XGPU_SPIRV_DECAL_UNDER:
		pipeline->blend_source = XGPU_BLEND_DESTINATION_COLOR;
		pipeline->blend_destination = XGPU_BLEND_ZERO;
		break;
	case XGPU_SPIRV_DECAL_DOUBLE_MULTIPLY:
		/* Hardware 2*src*dst (DST_COLOR, SRC_COLOR) allows RGBA8_UNORM albedo targets to
		 * brighten painted floor decals (e.g. A10 yellow "CRYO B") up to 2x linear without
		 * clamping at 1.0; neutral 1.0 is emitted as 0.5 by decal_outputs / decal_blood.frag. */
		pipeline->blend_source = XGPU_BLEND_DESTINATION_COLOR;
		pipeline->blend_destination = XGPU_BLEND_SOURCE_COLOR;
		break;
	case XGPU_SPIRV_DECAL_OVER:
		pipeline->blend_source = XGPU_BLEND_SOURCE_ALPHA;
		pipeline->blend_destination = XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA;
		break;
	case XGPU_SPIRV_DECAL_PREMULTIPLIED:
	case XGPU_SPIRV_DECAL_PREMULTIPLIED_LIGHT:
		pipeline->blend_source = XGPU_BLEND_ONE;
		pipeline->blend_destination = XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA;
		break;
	default:
		/* (EMISSION: its own operation, add or reverse subtract; the light's
		added to (its subtraction's negative). Additive emission decals also mark
		diffuse_albedo.a = 1.0 on non-zero texels so Mode 2 PT's emission fast-path
		(albedo.a > 0.875) picks up glowing scorches/plasma burns on matte surfaces.) */
		pipeline->blend_source = XGPU_BLEND_ONE;
		pipeline->blend_destination = XGPU_BLEND_ONE;
		if (mode == XGPU_SPIRV_DECAL_EMISSION)
		{
			pipeline->blend_operation = vkstream_s->definition->key.blend_operation;
			if (pipeline->blend_operation == XGPU_BLEND_ADD)
				pipeline->color_mask = 15;
		}
		break;
	}
	pipeline->motion_format = vkstream_material_emission_format();
	pipeline->motion_mask = 7;
	pipeline->motion_blended = 1;
	memset(pipeline->extra_formats, 0, sizeof(pipeline->extra_formats));
	if (pt_native_decal)
	{
		/* PT-native mode omits material.targets[1]: bind the window colour target
		unwritten at attachment 2 so location 3 (decal.light) stays at attachment 3
		with zero extra VRAM allocation. */
		pipeline->extra_formats[0] = window_format ? window_format :
			(vkstream_decal->format ? vkstream_decal->format : vkstream_material_specular_format());
		pipeline->extra_formats[1] = XGPU_VULKAN_FORMAT_RGBA16F;
		pipeline->extra_blended = 0;
		pipeline->extra_added = 2;
		pipeline->extra_unwritten = 1;
	}
	else
	{
		pipeline->extra_formats[0] = vkstream_material_specular_format();
		pipeline->extra_formats[1] = XGPU_VULKAN_FORMAT_RGBA16F;
		pipeline->extra_blended = 1;
		pipeline->extra_added = 2;
		pipeline->extra_unwritten = (mode == XGPU_SPIRV_DECAL_MULTIPLY || mode == XGPU_SPIRV_DECAL_DOUBLE_MULTIPLY) &&
			!vkstream_decal->under ? 0 : 1;
	}
}

/* a decal's variant drawn (or, a map prepared, made) with the draw's own
state, its entry the variant's (made again where its pipeline id's
definition changed); made now and waited for where the preparation left
it out: never a decal over the lit picture in its place */
static int decal_blood_ready(void)
{
	unsigned gen = xgpu_vulkan_lt_kernels_generation();
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();

	if ((vkstream_decal->blood_entries[0] || vkstream_decal->blood_entries[1]) &&
		(vkstream_decal->blood_generation != gen || vkstream_decal->blood_reloads != reloads))
	{
		if (vkstream_decal->blood_entries[0])
			memset(vkstream_decal->blood_entries[0], 0, XGPU_STREAM_PIPELINES * sizeof(*vkstream_decal->blood_entries[0]));
		if (vkstream_decal->blood_entries[1])
			memset(vkstream_decal->blood_entries[1], 0, XGPU_STREAM_PIPELINES * sizeof(*vkstream_decal->blood_entries[1]));
		vkstream_decal->blood_fragment = VK_NULL_HANDLE;
		vkstream_decal->blood_failed = 0;
	}
	if (vkstream_decal->blood_failed)
		return 0;
	if (vkstream_decal->blood_fragment == VK_NULL_HANDLE)
	{
		vkstream_decal->blood_fragment = xgpu_vulkan_lt_kernel("decal_blood.frag");
		vkstream_decal->blood_generation = gen;
		vkstream_decal->blood_reloads = reloads;
		if (vkstream_decal->blood_fragment == VK_NULL_HANDLE)
		{
			vkstream_decal->blood_failed = 1;
			return 0;
		}
	}
	return 1;
}

static int decal_blood_mode(int mode)
{
	return mode == XGPU_SPIRV_DECAL_OVER || mode == XGPU_SPIRV_DECAL_MULTIPLY ||
		mode == XGPU_SPIRV_DECAL_DOUBLE_MULTIPLY || mode == XGPU_SPIRV_DECAL_UNDER ||
		mode == XGPU_SPIRV_DECAL_EMISSION || mode == XGPU_SPIRV_DECAL_PREMULTIPLIED;
}

static int decal_variant_draw_kind(const struct draw_input *input, int under, int mode, int use_blood)
{
	uint32_t id = vkstream_s->pipeline_id;
	int made;
	struct stream_pipeline **entries_slot = use_blood ? &vkstream_decal->blood_entries[under] : &vkstream_decal->entries[under];
	struct xgpu_stream_pipeline_define **defs_slot = use_blood ? &vkstream_decal->blood_definitions[under] : &vkstream_decal->definitions[under];

	if (!*entries_slot)
	{
		*entries_slot = calloc(XGPU_STREAM_PIPELINES, sizeof(**entries_slot));
		*defs_slot = calloc(XGPU_STREAM_PIPELINES, sizeof(**defs_slot));
		if (!*entries_slot || !*defs_slot)
		{
			free(*entries_slot);
			free(*defs_slot);
			*entries_slot = NULL;
			*defs_slot = NULL;
			return 0;
		}
	}
	if (!id || id >= XGPU_STREAM_PIPELINES)
		return 0;
	if (memcmp(&(*defs_slot)[id], vkstream_s->definition, sizeof(*vkstream_s->definition)))
	{
		(*defs_slot)[id] = *vkstream_s->definition;
		memset(&(*entries_slot)[id], 0, sizeof((*entries_slot)[id]));
	}
	vkstream_decal->drawing = &(*entries_slot)[id];
	vkstream_decal->making = mode;
	vkstream_decal->under = under;
	vkstream_decal->blood_drawing = use_blood;
	vkstream_s->world_now = !vkstream_s->preparing && vkstream_world_waited();
	(void)vkstream_draw_pipeline(input, 0);
	vkstream_s->world_now = 0;
	made = (*entries_slot)[id].state == XGPU_STREAM_PIPELINE_MADE;
	vkstream_decal->blood_drawing = 0;
	vkstream_decal->making = 0;
	vkstream_decal->drawing = NULL;
	return made;
}

static int decal_variant_draw(const struct draw_input *input, int under, int mode)
{
	int use_blood = !vkstream_s->preparing && vkstream_s->uniforms.material[0] >= 32768.0f &&
		(((uint32_t)(vkstream_s->uniforms.material[0] + 0.5f)) & 0x8000u) != 0u &&
		decal_blood_mode(mode) && decal_blood_ready();

	return decal_variant_draw_kind(input, under, mode, use_blood);
}

/* Conformally subdivide and drape walkable-ground retail BSP decal triangles onto the
 * host-subdivided, vertically displaced terrain mesh (xgpu_vulkan_terrain.c).
 * Halo's decal builder (source/effects/decals.c) projects decals onto the undisplaced
 * retail collision BSP; on displaced terrain such as b30 beach (dunes up to +0.16 wu /
 * +0.055 wu rock sand-collars), flat retail decal quads intersect the displaced terrain
 * triangles in the VisBuf depth buffer along razor-sharp straight triangle edges.
 * Wall/cliff decals (|fn.z| <= 0.50) and decals off the displaced ground grid are left
 * untouched so nothing floats through walls, ceilings, or bridges.
 *
 * Wave 53.5C: static world-space decal positions never move after creation, so draped Z
 * solutions are cached per world triangle in a 4-way set-associative cache keyed by
 * (v0.xyz, v1.xyz, v2.xyz) and invalidated automatically on terrain grid rebuild; single-
 * triangle and flat-ground decals collapse to N=1; subdivided output is emitted indexed
 * (uint16_t) to cut staging-ring bandwidth and VS invocations ~4-5x. */
#define DECAL_DRAPE_CACHE_SETS  8192u
#define DECAL_DRAPE_CACHE_WAYS  4u
#define DECAL_DRAPE_Z_POOL_CAP  524288u
#define DECAL_DRAPE_MAX_N       10u
#define DECAL_DRAPE_BASE_STEP   0.22f

enum
{
	DECAL_DRAPE_EMPTY = 0,
	DECAL_DRAPE_UNTOUCHED = 1,
	DECAL_DRAPE_N1 = 2,
	DECAL_DRAPE_SUBDIV = 3
};

struct decal_drape_entry
{
	float key[9];
	uint32_t hash;
	uint32_t epoch;
	uint32_t z_off;
	float z[3];
	uint8_t state;
	uint8_t N;
	uint16_t pad;
};

static struct
{
	struct decal_drape_entry *entries;
	uint8_t *way_clock;
	float *z_pool;
	uint32_t z_pool_used;
	uint32_t grid_gen;
	uint32_t epoch;
} decal_drape_cache;

static float *decal_drape_scratch = NULL;
static size_t decal_drape_scratch_cap = 0;
static uint16_t *decal_drape_indices = NULL;
static size_t decal_drape_indices_cap = 0;

static int decal_drape_reserve(size_t floats_needed)
{
	size_t cap;
	float *grown;

	if (floats_needed <= decal_drape_scratch_cap)
		return 1;
	cap = decal_drape_scratch_cap ? decal_drape_scratch_cap : 16384u;
	while (cap < floats_needed)
		cap *= 2u;
	grown = realloc(decal_drape_scratch, cap * sizeof(float));
	if (!grown)
		return 0;
	decal_drape_scratch = grown;
	decal_drape_scratch_cap = cap;
	return 1;
}

static int decal_drape_reserve_indices(size_t count_needed)
{
	size_t cap;
	uint16_t *grown;

	if (count_needed <= decal_drape_indices_cap)
		return 1;
	cap = decal_drape_indices_cap ? decal_drape_indices_cap : 16384u;
	while (cap < count_needed)
		cap *= 2u;
	grown = realloc(decal_drape_indices, cap * sizeof(uint16_t));
	if (!grown)
		return 0;
	decal_drape_indices = grown;
	decal_drape_indices_cap = cap;
	return 1;
}

static int decal_drape_cache_ensure(uint32_t grid_gen)
{
	if (!decal_drape_cache.entries)
	{
		decal_drape_cache.entries = calloc((size_t)DECAL_DRAPE_CACHE_SETS * DECAL_DRAPE_CACHE_WAYS,
			sizeof(*decal_drape_cache.entries));
		decal_drape_cache.way_clock = calloc(DECAL_DRAPE_CACHE_SETS, sizeof(*decal_drape_cache.way_clock));
		decal_drape_cache.z_pool = malloc((size_t)DECAL_DRAPE_Z_POOL_CAP * sizeof(float));
		if (!decal_drape_cache.entries || !decal_drape_cache.way_clock || !decal_drape_cache.z_pool)
		{
			free(decal_drape_cache.entries);
			free(decal_drape_cache.way_clock);
			free(decal_drape_cache.z_pool);
			decal_drape_cache.entries = NULL;
			decal_drape_cache.way_clock = NULL;
			decal_drape_cache.z_pool = NULL;
			return 0;
		}
		decal_drape_cache.epoch = 1u;
		decal_drape_cache.grid_gen = grid_gen;
		decal_drape_cache.z_pool_used = 0u;
		return 1;
	}
	if (decal_drape_cache.grid_gen != grid_gen)
	{
		decal_drape_cache.grid_gen = grid_gen;
		decal_drape_cache.z_pool_used = 0u;
		decal_drape_cache.epoch++;
		if (!decal_drape_cache.epoch)
		{
			memset(decal_drape_cache.entries, 0,
				(size_t)DECAL_DRAPE_CACHE_SETS * DECAL_DRAPE_CACHE_WAYS * sizeof(*decal_drape_cache.entries));
			decal_drape_cache.epoch = 1u;
		}
	}
	return 1;
}

static inline float decal_drape_canon(float x)
{
	return x == 0.0f ? 0.0f : x;
}

static inline uint32_t decal_drape_hash_key(const float k[9])
{
	uint32_t h = 2166136261u;
	uint32_t i, w;

	for (i = 0u; i < 9u; i++)
	{
		memcpy(&w, &k[i], sizeof(w));
		h ^= w;
		h *= 16777619u;
	}
	h ^= h >> 16;
	h *= 0x85ebca6bu;
	h ^= h >> 13;
	h *= 0xc2b2ae35u;
	h ^= h >> 16;
	return h;
}

static inline float decal_drape_lift(float gz, float gnz)
{
	return gz + 0.0045f / fmaxf(gnz, 0.55f);
}

static const struct decal_drape_entry *decal_drape_lookup_or_build(
	const float *v0, const float *v1, const float *v2, uint32_t *hint_tri)
{
	float key[9];
	uint32_t h, set, w, epoch = decal_drape_cache.epoch;
	struct decal_drape_entry *base, *slot = NULL;
	float e1x, e1y, e1z, e2x, e2y, e2z, fx, fy, fz, flen;
	float gz0 = 0.0f, gnz0 = 1.0f, gz1 = 0.0f, gnz1 = 1.0f, gz2 = 0.0f, gnz2 = 1.0f, gzc = 0.0f, gnzc = 1.0f;
	uint32_t tri0 = UINT32_MAX, tri1 = UINT32_MAX, tri2 = UINT32_MAX, tric = UINT32_MAX;
	int h0 = 0, h1 = 0, h2 = 0, hc = 0;

	key[0] = decal_drape_canon(v0[0]); key[1] = decal_drape_canon(v0[1]); key[2] = decal_drape_canon(v0[2]);
	key[3] = decal_drape_canon(v1[0]); key[4] = decal_drape_canon(v1[1]); key[5] = decal_drape_canon(v1[2]);
	key[6] = decal_drape_canon(v2[0]); key[7] = decal_drape_canon(v2[1]); key[8] = decal_drape_canon(v2[2]);
	h = decal_drape_hash_key(key);
	set = h & (DECAL_DRAPE_CACHE_SETS - 1u);
	base = &decal_drape_cache.entries[(size_t)set * DECAL_DRAPE_CACHE_WAYS];

	for (w = 0u; w < DECAL_DRAPE_CACHE_WAYS; w++)
	{
		struct decal_drape_entry *e = &base[w];

		if (e->epoch == epoch && e->hash == h && memcmp(e->key, key, sizeof(key)) == 0)
			return e;
		if (!slot && e->epoch != epoch)
			slot = e;
	}
	if (!slot)
	{
		uint8_t vic = decal_drape_cache.way_clock[set];
		decal_drape_cache.way_clock[set] = (uint8_t)((vic + 1u) & (DECAL_DRAPE_CACHE_WAYS - 1u));
		slot = &base[vic];
	}

	e1x = v1[0] - v0[0]; e1y = v1[1] - v0[1]; e1z = v1[2] - v0[2];
	e2x = v2[0] - v0[0]; e2y = v2[1] - v0[1]; e2z = v2[2] - v0[2];
	fx = e1y * e2z - e1z * e2y;
	fy = e1z * e2x - e1x * e2z;
	fz = e1x * e2y - e1y * e2x;
	flen = sqrtf(fx * fx + fy * fy + fz * fz);

	/* Only drape walkable-ground triangles (|fn.z| > 0.50); keep vertical walls untouched. */
	if (flen > 1.0e-8f && fabsf(fz) > 0.50f * flen)
	{
		float cx = (v0[0] + v1[0] + v2[0]) * (1.0f / 3.0f);
		float cy = (v0[1] + v1[1] + v2[1]) * (1.0f / 3.0f);
		float cz = (v0[2] + v1[2] + v2[2]) * (1.0f / 3.0f);

		h0 = xgpu_vulkan_terrain_drape_point_hint(v0[0], v0[1], v0[2], 0.32f, &gz0, &gnz0, hint_tri, &tri0);
		h1 = xgpu_vulkan_terrain_drape_point_hint(v1[0], v1[1], v1[2], 0.32f, &gz1, &gnz1, hint_tri, &tri1);
		h2 = xgpu_vulkan_terrain_drape_point_hint(v2[0], v2[1], v2[2], 0.32f, &gz2, &gnz2, hint_tri, &tri2);
		hc = xgpu_vulkan_terrain_drape_point_hint(cx, cy, cz, 0.32f, &gzc, &gnzc, hint_tri, &tric);
	}

	memcpy(slot->key, key, sizeof(key));
	slot->hash = h;
	slot->z_off = 0u;
	slot->pad = 0u;

	if (!(h0 || h1 || h2 || hc))
	{
		slot->epoch = epoch;
		slot->state = DECAL_DRAPE_UNTOUCHED;
		slot->N = 1u;
		return slot;
	}

	{
		float dz0 = h0 ? decal_drape_lift(gz0, gnz0) : v0[2];
		float dz1 = h1 ? decal_drape_lift(gz1, gnz1) : v1[2];
		float dz2 = h2 ? decal_drape_lift(gz2, gnz2) : v2[2];
		float d01 = sqrtf(e1x * e1x + e1y * e1y);
		float d02 = sqrtf(e2x * e2x + e2y * e2y);
		float e3x = v2[0] - v1[0], e3y = v2[1] - v1[1];
		float d12 = sqrtf(e3x * e3x + e3y * e3y);
		float max_e = fmaxf(d01, fmaxf(d02, d12));
		uint32_t N = (uint32_t)ceilf(max_e / DECAL_DRAPE_BASE_STEP);

		if (N < 1u) N = 1u;
		if (N > DECAL_DRAPE_MAX_N) N = DECAL_DRAPE_MAX_N;

		/* Exact planar fast path: all 3 corners lie on the same non-overhang terrain triangle,
		 * so linear interpolation across (dz0, dz1, dz2) is mathematically identical to N>1. */
		if (N > 1u && h0 && h1 && h2 && tri0 != UINT32_MAX && tri0 == tri1 && tri1 == tri2)
		{
			N = 1u;
		}
		else if (N > 1u && h0 && h1 && h2 && hc && max_e <= 1.5f)
		{
			/* Near-planar check: if centroid and all 3 edge midpoints lie within 3mm (< 4.5mm
			 * lift bias) of the (dz0, dz1, dz2) plane, N=1 is visually indistinguishable. */
			float pred_c = (dz0 + dz1 + dz2) * (1.0f / 3.0f);
			float act_c = decal_drape_lift(gzc, gnzc);

			if (fabsf(act_c - pred_c) <= 0.003f)
			{
				float gzm, gnzm;
				int m01 = xgpu_vulkan_terrain_drape_point_hint(
					0.5f * (v0[0] + v1[0]), 0.5f * (v0[1] + v1[1]), 0.5f * (v0[2] + v1[2]),
					0.32f, &gzm, &gnzm, hint_tri, NULL);
				if (m01 && fabsf(decal_drape_lift(gzm, gnzm) - 0.5f * (dz0 + dz1)) <= 0.003f)
				{
					int m12 = xgpu_vulkan_terrain_drape_point_hint(
						0.5f * (v1[0] + v2[0]), 0.5f * (v1[1] + v2[1]), 0.5f * (v1[2] + v2[2]),
						0.32f, &gzm, &gnzm, hint_tri, NULL);
					if (m12 && fabsf(decal_drape_lift(gzm, gnzm) - 0.5f * (dz1 + dz2)) <= 0.003f)
					{
						int m20 = xgpu_vulkan_terrain_drape_point_hint(
							0.5f * (v2[0] + v0[0]), 0.5f * (v2[1] + v0[1]), 0.5f * (v2[2] + v0[2]),
							0.32f, &gzm, &gnzm, hint_tri, NULL);
						if (m20 && fabsf(decal_drape_lift(gzm, gnzm) - 0.5f * (dz2 + dz0)) <= 0.003f)
							N = 1u;
					}
				}
			}
		}

		slot->z[0] = dz0;
		slot->z[1] = dz1;
		slot->z[2] = dz2;

		if (N == 1u)
		{
			slot->epoch = epoch;
			slot->state = DECAL_DRAPE_N1;
			slot->N = 1u;
			return slot;
		}

		{
			uint32_t nv = (N + 1u) * (N + 2u) / 2u;
			float *z_dst;
			uint32_t r, c, idx = 0u;
			float inv_n = 1.0f / (float)N;

			if (decal_drape_cache.z_pool_used + nv > DECAL_DRAPE_Z_POOL_CAP)
			{
				decal_drape_cache.z_pool_used = 0u;
				decal_drape_cache.epoch++;
				if (!decal_drape_cache.epoch)
				{
					memset(decal_drape_cache.entries, 0,
						(size_t)DECAL_DRAPE_CACHE_SETS * DECAL_DRAPE_CACHE_WAYS * sizeof(*decal_drape_cache.entries));
					decal_drape_cache.epoch = 1u;
				}
				epoch = decal_drape_cache.epoch;
				slot = &base[0];
				memcpy(slot->key, key, sizeof(key));
				slot->hash = h;
				slot->z[0] = dz0;
				slot->z[1] = dz1;
				slot->z[2] = dz2;
				slot->pad = 0u;
			}
			slot->z_off = decal_drape_cache.z_pool_used;
			decal_drape_cache.z_pool_used += nv;
			z_dst = decal_drape_cache.z_pool + slot->z_off;

			for (r = 0u; r <= N; r++)
			{
				for (c = 0u; c <= N - r; c++)
				{
					if (r == 0u && c == 0u)
					{
						z_dst[idx++] = dz0;
					}
					else if (r == 0u && c == N)
					{
						z_dst[idx++] = dz1;
					}
					else if (r == N && c == 0u)
					{
						z_dst[idx++] = dz2;
					}
					else
					{
						float w1 = (float)c * inv_n;
						float w2 = (float)r * inv_n;
						float w0 = 1.0f - w1 - w2;
						float px = w0 * v0[0] + w1 * v1[0] + w2 * v2[0];
						float py = w0 * v0[1] + w1 * v1[1] + w2 * v2[1];
						float pz = w0 * v0[2] + w1 * v1[2] + w2 * v2[2];
						float gz, gnz;

						if (xgpu_vulkan_terrain_drape_point_hint(px, py, pz, 0.32f, &gz, &gnz, hint_tri, NULL))
							z_dst[idx++] = decal_drape_lift(gz, gnz);
						else
							z_dst[idx++] = pz;
					}
				}
			}
			slot->epoch = epoch;
			slot->state = DECAL_DRAPE_SUBDIV;
			slot->N = (uint8_t)N;
			return slot;
		}
	}
}

static int decal_drape_emit_tri(const float *v0, const float *v1, const float *v2,
	uint32_t stride, uint32_t nfloats, const float *z_override,
	uint32_t *out_verts, uint32_t *out_indices)
{
	uint32_t base = *out_verts;
	uint32_t idx_base = *out_indices;
	float *d0, *d1, *d2;

	if (base + 3u > 65535u || idx_base + 3u > 262144u ||
		!decal_drape_reserve((size_t)(base + 3u) * nfloats) ||
		!decal_drape_reserve_indices((size_t)(idx_base + 3u)))
		return 0;
	d0 = decal_drape_scratch + (size_t)base * nfloats;
	d1 = d0 + nfloats;
	d2 = d1 + nfloats;
	memcpy(d0, v0, stride);
	memcpy(d1, v1, stride);
	memcpy(d2, v2, stride);
	if (z_override)
	{
		d0[2] = z_override[0];
		d1[2] = z_override[1];
		d2[2] = z_override[2];
	}
	decal_drape_indices[idx_base + 0u] = (uint16_t)(base + 0u);
	decal_drape_indices[idx_base + 1u] = (uint16_t)(base + 1u);
	decal_drape_indices[idx_base + 2u] = (uint16_t)(base + 2u);
	*out_verts = base + 3u;
	*out_indices = idx_base + 3u;
	return 1;
}

static int decal_drape_terrain(const struct draw_input *in, struct draw_input *out,
	struct vertex_source *out_source)
{
	const float *src_floats;
	uint32_t stride, nfloats, src_verts, tri_count, t, grid_gen;
	uint32_t out_verts = 0u, out_indices = 0u;
	uint32_t hint_tri = UINT32_MAX;
	int any_draped = 0;

	if (!in || vkstream_s->preparing)
		return 0;
	grid_gen = xgpu_vulkan_terrain_ground_grid_gen();
	if (!grid_gen)
		return 0;
	if (in->primitive != _primitive_triangles || in->count < 3u || (in->count % 3u) != 0u)
		return 0;
	if (in->present != 1u || in->index_buffer != NULL || in->vertex_offset != 0 ||
		!in->sources || in->sources[0].segment != NULL || !in->sources[0].data)
		return 0;
	if (!in->attributes || !in->strides ||
		in->attributes[0].format != VK_FORMAT_R32G32B32A32_SFLOAT ||
		in->attributes[0].binding != 0u || in->attributes[0].offset != 0u)
		return 0;
	stride = in->strides[0];
	if (stride < 16u || (stride % 16u) != 0u || stride > 128u)
		return 0;
	nfloats = stride / (uint32_t)sizeof(float);
	src_verts = (uint32_t)(in->sources[0].bytes / stride);
	if (src_verts < 3u)
		return 0;
	if (!decal_drape_cache_ensure(grid_gen))
		return 0;
	src_floats = (const float *)in->sources[0].data;
	tri_count = in->count / 3u;

	for (t = 0u; t < tri_count; t++)
	{
		uint32_t i0 = in->indices ? (uint32_t)in->indices[t * 3u + 0u] : (t * 3u + 0u);
		uint32_t i1 = in->indices ? (uint32_t)in->indices[t * 3u + 1u] : (t * 3u + 1u);
		uint32_t i2 = in->indices ? (uint32_t)in->indices[t * 3u + 2u] : (t * 3u + 2u);
		const float *v0, *v1, *v2;
		const struct decal_drape_entry *e;

		if (i0 >= src_verts || i1 >= src_verts || i2 >= src_verts)
			continue;
		v0 = src_floats + (size_t)i0 * nfloats;
		v1 = src_floats + (size_t)i1 * nfloats;
		v2 = src_floats + (size_t)i2 * nfloats;

		e = decal_drape_lookup_or_build(v0, v1, v2, &hint_tri);
		if (e->state == DECAL_DRAPE_UNTOUCHED)
		{
			if (!any_draped)
				continue;
			if (!decal_drape_emit_tri(v0, v1, v2, stride, nfloats, NULL, &out_verts, &out_indices))
				return 0;
			continue;
		}

		if (!any_draped)
		{
			uint32_t p;

			any_draped = 1;
			/* Backfill earlier untouched triangles in this batch so mixed wall/ground batches stay intact. */
			for (p = 0u; p < t; p++)
			{
				uint32_t p0 = in->indices ? (uint32_t)in->indices[p * 3u + 0u] : (p * 3u + 0u);
				uint32_t p1 = in->indices ? (uint32_t)in->indices[p * 3u + 1u] : (p * 3u + 1u);
				uint32_t p2 = in->indices ? (uint32_t)in->indices[p * 3u + 2u] : (p * 3u + 2u);

				if (p0 >= src_verts || p1 >= src_verts || p2 >= src_verts)
					continue;
				if (!decal_drape_emit_tri(
					src_floats + (size_t)p0 * nfloats,
					src_floats + (size_t)p1 * nfloats,
					src_floats + (size_t)p2 * nfloats,
					stride, nfloats, NULL, &out_verts, &out_indices))
					return 0;
			}
		}

		if (e->state == DECAL_DRAPE_N1 || e->N <= 1u)
		{
			if (!decal_drape_emit_tri(v0, v1, v2, stride, nfloats, e->z, &out_verts, &out_indices))
				return 0;
		}
		else
		{
			uint32_t N = (uint32_t)e->N;
			uint32_t nv = (N + 1u) * (N + 2u) / 2u;
			uint32_t ni = N * N * 3u;

			if (out_verts + nv > 65535u || out_indices + ni > 262144u)
			{
				/* Extreme batch overflow guard: fall back cleanly to corner-draped N=1. */
				if (!decal_drape_emit_tri(v0, v1, v2, stride, nfloats, e->z, &out_verts, &out_indices))
					return 0;
				continue;
			}
			if (!decal_drape_reserve((size_t)(out_verts + nv) * nfloats) ||
				!decal_drape_reserve_indices((size_t)(out_indices + ni)))
				return 0;
			{
				const float *z_vals = decal_drape_cache.z_pool + e->z_off;
				float *v_dst = decal_drape_scratch + (size_t)out_verts * nfloats;
				uint16_t *i_dst = decal_drape_indices + out_indices;
				uint32_t base_v = out_verts;
				uint32_t row_off[DECAL_DRAPE_MAX_N + 2u];
				uint32_t r, c, f, idx = 0u, iw = 0u;
				float inv_n = 1.0f / (float)N;

				for (r = 0u; r <= N; r++)
				{
					row_off[r] = base_v + idx;
					for (c = 0u; c <= N - r; c++)
					{
						float w1 = (float)c * inv_n;
						float w2 = (float)r * inv_n;
						float w0 = 1.0f - w1 - w2;
						float *p = v_dst + (size_t)idx * nfloats;

						for (f = 0u; f < nfloats; f++)
							p[f] = w0 * v0[f] + w1 * v1[f] + w2 * v2[f];
						p[2] = z_vals[idx];
						idx++;
					}
				}
				for (r = 0u; r < N; r++)
				{
					for (c = 0u; c < N - r; c++)
					{
						uint16_t a = (uint16_t)(row_off[r] + c);
						uint16_t b = (uint16_t)(row_off[r] + c + 1u);
						uint16_t cv = (uint16_t)(row_off[r + 1u] + c);

						i_dst[iw++] = a;
						i_dst[iw++] = b;
						i_dst[iw++] = cv;
						if (c + 1u < N - r)
						{
							uint16_t d = (uint16_t)(row_off[r + 1u] + c + 1u);
							i_dst[iw++] = b;
							i_dst[iw++] = d;
							i_dst[iw++] = cv;
						}
					}
				}
				out_verts += nv;
				out_indices += iw;
			}
		}
	}

	if (!any_draped || !out_verts || !out_indices)
		return 0;
	*out = *in;
	memset(out_source, 0, sizeof(*out_source));
	out_source->data = decal_drape_scratch;
	out_source->bytes = (size_t)out_verts * stride;
	out->sources = out_source;
	memset(&out->index_range, 0, sizeof(out->index_range));
	out->indices = decal_drape_indices;
	out->count = out_indices;
	return 1;
}

/* a draw of the level's decals in a view the compose lit: drawn into the
material pass's targets (the struct decal above); TRUE where it was, the
draw then done. A map prepared with the light pass: a decal shader's
variants made, both (after and before the diffuse texture pass), FALSE
(its own pipeline made too, for a view the compose does not light) */
int vkstream_decal_draw(const struct draw_input *input)
{
	struct stream_target *color, *depth;
	struct xgpu_vulkan_image *extras[3];
	uint32_t category = vkstream_sky.category;
	int under, mode;

	if (!vkstream_s->definition)
		return 0;
	if (vkstream_s->preparing)
	{
		if (xgpu_vulkan_lt_mode() && vkstream_material_replacing() && decal_shader(vkstream_s->definition))
			for (under = 0; under < 2; under++)
			{
				mode = decal_mode(&vkstream_s->definition->key, under);
				if (mode)
				{
					(void)decal_variant_draw_kind(input, under, mode, 0);
					if (decal_blood_mode(mode) && decal_blood_ready())
						(void)decal_variant_draw_kind(input, under, mode, 1);
				}
			}
		return 0;
	}
	if (!vkstream_material->owned || !(vkstream_material->composed || vkstream_material->pt_deferred) || !vkstream_material->drawn ||
		!vkstream_decal_categories(category) || category == DECAL_CATEGORY_TEXTURES)
		return 0;
	under = category == DECAL_CATEGORY_LIGHT || category == DECAL_CATEGORY_ALPHA_TESTED;
	mode = decal_mode(&vkstream_s->definition->key, under);
	if (!mode)
		return 0;
	/* When Wavefront PT already fused inline compose into the linear HDR framebuffer
	 * without populating LT2_IMAGE_FINAL's right-half specular buffer (spec_half_unwritten),
	 * running the deferred DECALS COMPOSE pass re-runs compose_pt.frag with no_spec_half=1,
	 * which zeroes reflected_light and out_rr_specular across every pixel of the decal quad
	 * (turning bullet holes and scorch marks on metallic walls into solid black squares).
	 * Fall through to draw_walk() so non-UNDER decals blend directly onto the linear HDR
	 * target (preserving full specular + DLSS-RR guides, terrain draping, and saving a 4K pass). */
	if (vkstream_material->composed && !vkstream_material->pt_deferred &&
		xgpu_vulkan_lt2_pt_spec_half_unwritten() && mode != XGPU_SPIRV_DECAL_UNDER)
		return 0;
	color = vkstream_target_get(vkstream_s->color);
	depth = vkstream_target_get(vkstream_s->depth);
	if (!color || color->image != vkstream_decal->color || !depth || !depth->image || vkstream_s->samples > 1 || vkstream_s->views > 1)
		return 0;
	if (!vkstream_prepass.width || !vkstream_prepass.height)
		return 0;
	/* Lazy-allocate vkstream_decal->light only when the first deferred decal is actually drawn,
	 * saving 7.8-63.3 MiB RGBA16F VRAM and skipping the initial clear on 0-decal frames/maps. */
	if (!vkstream_decal->light ||
		xgpu_vulkan_image_description(vkstream_decal->light)->width != vkstream_prepass.width ||
		xgpu_vulkan_image_description(vkstream_decal->light)->height != vkstream_prepass.height)
	{
		vkstream_decal->light = vkstream_prepass_image(vkstream_decal->light, XGPU_VULKAN_FORMAT_RGBA16F,
			vkstream_prepass.width, vkstream_prepass.height, 0);
		if (!vkstream_decal->light)
			return 0;
		vkstream_decal->cleared = 0;
	}
	vkstream_glass_batch_flush();
	if (!vkstream_decal->cleared && !vkstream_pt_collapse_d3d8())
	{
		static const float zero[4];
		int32_t whole[1][4] = { { 0, 0, (int32_t)vkstream_prepass.width, (int32_t)vkstream_prepass.height } };

		vkstream_coalesced_draw_flush();
		if (vkstream_pass_trace.active)
			vkstream_pt_pass_trace_mark("pre_decal_clear", vkstream_s->bound_color, vkstream_s->bound_depth, vkstream_sky.category);
		vkstream_s->bound_mode = -1;
		xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
		xgpu_vulkan_set_target_views(vkstream_decal->light, NULL, 0, 1);
		xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR |
			XGPU_VULKAN_CLEAR_CHANNELS, zero, 1.0f, 0);
		if (vkstream_pass_trace.active)
			vkstream_pt_pass_trace_mark("decal_light_clear", vkstream_decal->light, NULL, vkstream_sky.category);
		vkstream_decal->cleared = 1;
	}
	if (vkstream_s->bound_mode != 2 || vkstream_s->bound_color != vkstream_material->targets[0] || vkstream_s->bound_depth != depth->image)
	{
		vkstream_coalesced_draw_flush();
		vkstream_s->bound_mode = 2;
		vkstream_s->bound_color = vkstream_material->targets[0];
		vkstream_s->bound_depth = depth->image;
		vkstream_s->bound_base = 0;
		vkstream_s->bound_views = 1;
	}
	if (!vkstream_prepass.pt_native && !vkstream_material->targets[1])
	{
		vkstream_material->targets[1] = vkstream_prepass_image(vkstream_material->targets[1], vkstream_material_specular_format(), vkstream_prepass.width, vkstream_prepass.height, 0);
		if (!vkstream_material->targets[1])
			return 0;
	}
	extras[0] = vkstream_material->targets[2];
	extras[1] = (!vkstream_prepass.pt_native && vkstream_material->targets[1]) ? vkstream_material->targets[1] : vkstream_decal->color;
	extras[2] = vkstream_decal->light;
	xgpu_vulkan_set_extra_targets(extras, 3, vkstream_material->targets[0]);
	xgpu_vulkan_set_target_views(vkstream_material->targets[0], depth->image, 0, 1);
	if (vkstream_pt_collapse_d3d8())
	{
		/* Wave 21C: fuse decal->light LOAD_OP_CLEAR directly into the 4-MRT decal pass
		   (eliminates the empty decal_light_clear pass + 1x 4K load), mark depth+stencil
		   storeOp=NONE (decals never write depth/stencil), and mark unwritten dummy extras[1]
		   storeOp=NONE in PT-native mode. */
		xgpu_vulkan_pass_next_hint(
			(!vkstream_decal->cleared ? XGPU_VK_HINT_CLEAR_EXTRA_2 : 0u) |
			XGPU_VK_HINT_DEPTH_READ_ONLY |
			(vkstream_prepass.pt_native ? XGPU_VK_HINT_EXTRA_1_NONE : 0u));
	}
	vkstream_decal->depth = depth->image;
	{
		struct draw_input draped_input;
		struct vertex_source draped_source;
		const struct draw_input *draw_in = decal_drape_terrain(input, &draped_input, &draped_source) ?
			&draped_input : input;

		if (!decal_variant_draw(draw_in, under, mode))
		{
			xgpu_vulkan_fail("deferred decals: a decal's variant could not be made (pipeline %u)",
				(unsigned)vkstream_s->pipeline_id);
			vkstream_decal->depth = NULL;
			vkstream_decal->run = 0;
			xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
			vkstream_targets_bind();
		}
		else
		{
			/* (the targets left bound for the next decal, a run of them one pass:
			decal_run_end, or targets_bind binding any others, ends it) */
			vkstream_decal->cleared = 1;
			vkstream_decal->pending = 1;
			vkstream_decal->run = 1;
		}
	}
	if (!vkstream_decal->said)
	{
		vkstream_decal->said = 1;
		host_logf(HOST_LOG_INFO, "vulkan: deferred decals: the level's decals drawn into the material pass's targets, "
			"lit by the compose (pipeline %u first)", (unsigned)vkstream_s->pipeline_id);
	}
	return 1;
}

/* a run of decals ended (decal.run): the targets the stream set bound again
(targets_bind ends it), before a draw that is not a decal's draws */
void vkstream_decal_run_end(void)
{
	if (vkstream_decal->run)
	{
		if (vkstream_pass_trace.active)
			vkstream_pt_pass_trace_mark("decal_run_draw", vkstream_material->targets[0], vkstream_decal->depth, vkstream_sky.category);
		vkstream_targets_bind();
	}
}

/* the compose drawn again at the decals' pixels, into the window it drew,
after the decals' categories (pending) */
void vkstream_decal_compose_again(void)
{
	vkstream_coalesced_draw_flush();
	vkstream_decal_run_end();
	if (!vkstream_decal->pending || !vkstream_decal->light)
	{
		vkstream_decal->pending = 0;
		return;
	}
	vkstream_decal->pending = 0;
	xgpu_vulkan_pass_owner("DECALS COMPOSE");
	if (!xgpu_vulkan_lt_compose(vkstream_decal->color, vkstream_decal->format, vkstream_decal->rectangle, &vkstream_decal->pass, vkstream_prepass.inputs, vkstream_decal->light,
		1))
		xgpu_vulkan_fail("deferred decals: the compose not drawn again at their pixels");
	xgpu_vulkan_pass_owner(NULL);
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("decal_compose_again", vkstream_decal->color, NULL, vkstream_sky.category);
	vkstream_targets_bind();
}

/* a face's view (sky_capture): the game's (c[-96] to c[-93], rows x, y, z
and w of its world to clip) taken apart into its camera, its axes and its
clip depth's row, and put together again about the face's axes. The face's
x and y rows are its right and up at the game's w scale, so that x / w and
y / w are the face's tangents; its z row the game's as a function of w, so
the depth test and range are the game's. Each face's axes have the game's
handedness (its triangles' winding, so its culling, the game's). 0 where
the view has no camera (no perspective) */
static int sky_face_views(const float game[4][4], float faces[6][4][4], float basis[6][3][3])
{
	static const float forwards[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 },
		{ 0, 0, -1 } };
	double w[3], x[3], y[3], camera[3], scale, determinant, alpha, beta, handed, length, along;
	int axis, face;

	for (axis = 0; axis < 3; axis++)
	{
		w[axis] = game[3][axis];
		x[axis] = game[0][axis];
		y[axis] = game[1][axis];
	}
	scale = sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
	if (!(scale > 0.0))
		return 0;
	/* (the camera: where clip x, y and w are 0) */
	determinant = x[0] * (y[1] * w[2] - y[2] * w[1]) - x[1] * (y[0] * w[2] - y[2] * w[0]) +
		x[2] * (y[0] * w[1] - y[1] * w[0]);
	if (fabs(determinant) < 1.0e-12)
		return 0;
	{
		double b[3] = { -game[0][3], -game[1][3], -game[3][3] };

		camera[0] = (b[0] * (y[1] * w[2] - y[2] * w[1]) - x[1] * (b[1] * w[2] - y[2] * b[2]) +
			x[2] * (b[1] * w[1] - y[1] * b[2])) / determinant;
		camera[1] = (x[0] * (b[1] * w[2] - y[2] * b[2]) - b[0] * (y[0] * w[2] - y[2] * w[0]) +
			x[2] * (y[0] * b[2] - b[1] * w[0])) / determinant;
		camera[2] = (x[0] * (y[1] * b[2] - b[1] * w[1]) - x[1] * (y[0] * b[2] - b[1] * w[0]) +
			b[0] * (y[0] * w[1] - y[1] * w[0])) / determinant;
	}
	/* (the axes: forward w's, right x's less its forward share, up y's less
	both: a jittered or off-centre projection's forward shares dropped) */
	for (axis = 0; axis < 3; axis++)
		w[axis] /= scale;
	along = x[0] * w[0] + x[1] * w[1] + x[2] * w[2];
	for (axis = 0; axis < 3; axis++)
		x[axis] -= along * w[axis];
	length = sqrt(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
	if (!(length > 0.0))
		return 0;
	for (axis = 0; axis < 3; axis++)
		x[axis] /= length;
	along = y[0] * w[0] + y[1] * w[1] + y[2] * w[2];
	for (axis = 0; axis < 3; axis++)
		y[axis] -= along * w[axis];
	along = y[0] * x[0] + y[1] * x[1] + y[2] * x[2];
	for (axis = 0; axis < 3; axis++)
		y[axis] -= along * x[axis];
	length = sqrt(y[0] * y[0] + y[1] * y[1] + y[2] * y[2]);
	if (!(length > 0.0))
		return 0;
	for (axis = 0; axis < 3; axis++)
		y[axis] /= length;
	/* (right . (up x forward): the game's handedness) */
	handed = x[0] * (y[1] * w[2] - y[2] * w[1]) + x[1] * (y[2] * w[0] - y[0] * w[2]) + x[2] * (y[0] * w[1] - y[1] * w[0]);
	handed = handed < 0.0 ? -1.0 : 1.0;
	/* (clip z = alpha w + beta) */
	alpha = (game[2][0] * game[3][0] + game[2][1] * game[3][1] + game[2][2] * game[3][2]) / (scale * scale);
	beta = game[2][3] - alpha * game[3][3];
	for (face = 0; face < 6; face++)
	{
		const float *f = forwards[face];
		float u[3], r[3];
		float const *rows[3];
		int row;

		/* (up: +z, or +x for the faces along z) */
		u[0] = face >= 4 ? 1.0f : 0.0f;
		u[1] = 0.0f;
		u[2] = face >= 4 ? 0.0f : 1.0f;
		r[0] = (float)(handed * (u[1] * f[2] - u[2] * f[1]));
		r[1] = (float)(handed * (u[2] * f[0] - u[0] * f[2]));
		r[2] = (float)(handed * (u[0] * f[1] - u[1] * f[0]));
		rows[0] = r;
		rows[1] = u;
		rows[2] = f;
		for (row = 0; row < 3; row++)
		{
			const float *v = rows[row];
			int to = row == 2 ? 3 : row;

			faces[face][to][0] = (float)(scale * v[0]);
			faces[face][to][1] = (float)(scale * v[1]);
			faces[face][to][2] = (float)(scale * v[2]);
			faces[face][to][3] = (float)(-scale * (v[0] * camera[0] + v[1] * camera[1] + v[2] * camera[2]));
			memcpy(basis[face][row], v, sizeof(basis[face][row]));
		}
		for (axis = 0; axis < 4; axis++)
			faces[face][2][axis] = (float)(alpha * faces[face][3][axis]);
		faces[face][2][3] += (float)beta;
	}
	return 1;
}

static uint64_t sky_pt_cap_gen, sky_pt_cap_frame = UINT64_MAX;

static int sky_capture_would_skip(void)
{
	if (!xgpu_vulkan_lt_mode())
		return 1;
	if (xgpu_vulkan_pt_sources_only() && xgpu_vulkan_lt_sky_image() &&
		(!xgpu_vulkan_lt_sky_atmo_active() || xgpu_vulkan_lt_sky_env_raw_image()))
	{
		uint64_t gen = xgpu_vulkan_lt2_bake_lamps_generation();

		if (gen == sky_pt_cap_gen && vkstream_sky.frame != sky_pt_cap_frame &&
			(xgpu_vulkan_lt_sky_atmo_active() || (vkstream_sky.frame & 127u) != 0u))
			return 1;
	}
	return 0;
}

/* a draw of the sky, with the light pass: drawn again into the six faces
of the sky's atlas (the struct sky above). The game's view restored after,
as its registers were */
void vkstream_sky_capture(const struct draw_input *input)
{
	struct xgpu_vulkan_dynamic_state dynamic = vkstream_s->dynamic;
	struct stream_target *color = vkstream_target_get(vkstream_s->color), *depth = vkstream_target_get(vkstream_s->depth);
	float game[4][4], faces[6][4][4], basis[6][3][3];
	uint8_t format, depth_format;
	int face;

	if ((vkstream_sky.category != SKY_CATEGORY && vkstream_sky.category != SKY_LIGHT_CATEGORY) || !xgpu_vulkan_lt_mode() ||
		(vkstream_prepass.active && !vkstream_sky.deferred) ||
		!vkstream_s->pipeline_id || !vkstream_s->definition || !color || !color->image || !depth || !depth->image)
		return;
	/* In pure PT, only water/glass reflections read LT2_IMAGE_SKY (PT uses lt2_sky_tag).
	When physical sky atmosphere is active, sky_capture() captures only static preserved
	celestials/scenery (clouds drift live in lt2_sky_atmo_env.comp), so capture once per
	map/BSP load (gen != sky_pt_cap_gen) and avoid redundant 6-face cubemap re-captures
	and table rebuilds mid-playback. */
	if (xgpu_vulkan_pt_sources_only())
	{
		uint64_t gen = xgpu_vulkan_lt2_bake_lamps_generation();
		int have_sky = xgpu_vulkan_lt_sky_image() &&
			(!xgpu_vulkan_lt_sky_atmo_active() || xgpu_vulkan_lt_sky_env_raw_image());

		if (!have_sky || gen != sky_pt_cap_gen)
		{
			sky_pt_cap_gen = gen;
			sky_pt_cap_frame = vkstream_sky.frame;
		}
		else if (vkstream_sky.frame != sky_pt_cap_frame &&
			(xgpu_vulkan_lt_sky_atmo_active() || (vkstream_sky.frame & 127u) != 0u))
			return;
	}
	if (vkstream_s->samples > 1 || vkstream_s->views > 1 || color->multisampled || depth->multisampled)
	{
		if (!vkstream_sky.said)
			host_logf(HOST_LOG_ERROR, "vulkan: the sky map: a multisampled or multiview window, not drawn");
		vkstream_sky.said = 1;
		return;
	}
	memcpy(game, vkstream_s->constants[0], sizeof(game));
	if (!sky_face_views((const float (*)[4])game, faces, basis))
		return;
	format = xgpu_vulkan_image_description(color->image)->format;
	depth_format = xgpu_vulkan_image_description(depth->image)->format;
	if (!vkstream_sky.atlas || !vkstream_sky.depth ||
		xgpu_vulkan_image_description(vkstream_sky.atlas)->format != format ||
		xgpu_vulkan_image_description(vkstream_sky.depth)->format != depth_format)
	{
		struct xgpu_vulkan_image_description description;

		xgpu_vulkan_lt_sky_atlas(NULL, NULL);
		xgpu_vulkan_image_destroy(vkstream_sky.atlas);
		xgpu_vulkan_image_destroy(vkstream_sky.depth);
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = format;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
		if (description.format == XGPU_VULKAN_FORMAT_RGBA16F)
			description.usage |= XGPU_VULKAN_USAGE_INPUT;
		description.width = 3 * SKY_FACE;
		description.height = 2 * SKY_FACE;
		description.depth_or_layers = 1;
		description.levels = 1;
		vkstream_sky.atlas = xgpu_vulkan_image_create(&description);
		description.format = depth_format;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
		vkstream_sky.depth = xgpu_vulkan_image_create(&description);
		vkstream_sky.cleared_frame = 0;
		if (!vkstream_sky.atlas || !vkstream_sky.depth)
		{
			xgpu_vulkan_image_destroy(vkstream_sky.atlas);
			xgpu_vulkan_image_destroy(vkstream_sky.depth);
			vkstream_sky.atlas = NULL;
			vkstream_sky.depth = NULL;
			xgpu_vulkan_fail("the sky map: its faces' images cannot be made");
			return;
		}
	}
	vkstream_sky.capturing = 1;
	if (!vkstream_s->preparing)
	{
		vkstream_targets_bind();
		if (vkstream_sky.cleared_frame != vkstream_sky.frame + 1)
		{
			static const float black[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			static const float trans[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
			int32_t whole[1][4] = { { 0, 0, 3 * SKY_FACE, 2 * SKY_FACE } };

			xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS |
				XGPU_VULKAN_CLEAR_DEPTH | XGPU_VULKAN_CLEAR_STENCIL,
				xgpu_vulkan_lt_sky_atmo_active() ? trans : black, 1.0f, 0);
			vkstream_sky.cleared_frame = vkstream_sky.frame + 1;
		}
	}
	vkstream_s->world_now = !vkstream_s->preparing;
	for (face = 0; face < (vkstream_s->preparing ? 1 : 6); face++)
	{
		memcpy(vkstream_s->constants[0], faces[face], sizeof(faces[face]));
		vkstream_s->constants_changed[0] |= 15u;
		vkstream_s->constants_both_uploaded = 0;
		vkstream_s->dynamic.viewport[0] = vkstream_s->dynamic.scissor[0] = (face % 3) * SKY_FACE;
		vkstream_s->dynamic.viewport[1] = vkstream_s->dynamic.scissor[1] = (face / 3) * SKY_FACE;
		vkstream_s->dynamic.viewport[2] = vkstream_s->dynamic.scissor[2] = SKY_FACE;
		vkstream_s->dynamic.viewport[3] = vkstream_s->dynamic.scissor[3] = SKY_FACE;
		(void)vkstream_draw_pipeline(input, 0);
	}
	vkstream_s->world_now = 0;
	memcpy(vkstream_s->constants[0], game, sizeof(game));
	vkstream_s->constants_changed[0] |= 15u;
	vkstream_s->constants_both_uploaded = 0;
	vkstream_s->dynamic = dynamic;
	vkstream_sky.capturing = 0;
	if (vkstream_s->preparing)
		return;
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("sky_capture", vkstream_sky.atlas, vkstream_sky.depth, vkstream_sky.category);
	vkstream_targets_bind();
	memcpy(vkstream_sky.basis, basis, sizeof(vkstream_sky.basis));
	xgpu_vulkan_lt_sky_atlas(vkstream_sky.atlas, (const float (*)[3][3])vkstream_sky.basis);
}

/* ---------- Water ripple bumpmap pass optimization (cat=19 WATER)

Halo's rasterizer_water_build_bumpmap() renders 4 animated ripple normal-map mip
levels (576->288->144->72 BGRA8 at 4K, no depth) consumed by glass_layer_draw() ->
LT2_WATER_LAYER.w -> lt2_pt_water_under.comp & lt2_pt_ser_water.rgen.
Because these 4 full-target opaque quads overwrite all RGB channels (alpha is
never read by DOT_PRODUCT water shaders), we:
  1. Pass XGPU_VK_HINT_COLOR_DONT_CARE to eliminate 4 redundant VRAM color loads.
  2. Deduplicate identical frames (HALO_VULKAN_WATER_BUMP_DEDUP=1, default ON):
     whenever ripple constants (game_time_sec), textures, uniforms, vertices, and
     target state are unchanged since the previous render, skip both the pass and
     the downstream composite_get() mip copy with 100% bit-exact output. */

#define WATER_BUMP_CACHE_SLOTS 4u

struct water_bump_cache_entry
{
	int valid;
	uint32_t target_id;
	const struct xgpu_vulkan_image *target_image;
	uint32_t target_written;
	uint32_t width, height;
	uint32_t pipeline_id;
	uint32_t watch_serial;
	struct xgpu_stream_texture_stage stages[4];
	float constants[8][4];
	float ps_c0[4][4];
	float ps_final_c0[4];
	int32_t viewport[4];
	uint64_t vertex_hash;
};

static struct water_bump_cache_entry water_bump_cache[WATER_BUMP_CACHE_SLOTS];
static uint32_t water_bump_cache_next;

static int water_bump_dedup_enabled(void)
{
	static int cached = -1;

	if (cached < 0)
	{
		const char *env = getenv("HALO_VULKAN_WATER_BUMP_DEDUP");

		cached = (!env || !*env || strcmp(env, "0") != 0) ? 1 : 0;
	}
	return cached;
}

void vkstream_water_bump_forget(uint32_t target_id)
{
	uint32_t i;

	for (i = 0; i < WATER_BUMP_CACHE_SLOTS; i++)
	{
		if (water_bump_cache[i].valid && water_bump_cache[i].target_id == target_id)
			water_bump_cache[i].valid = 0;
	}
}

static uint64_t water_bump_fnv1a(uint64_t h, const void *data, size_t bytes)
{
	const unsigned char *p = (const unsigned char *)data;
	size_t i;

	for (i = 0; i < bytes; i++)
	{
		h ^= (uint64_t)p[i];
		h *= 1099511628211ULL;
	}
	return h;
}

static int water_bump_try_draw(const struct draw_input *input)
{
	const struct xgpu_stream_pipeline_define *definition = vkstream_s->definition;
	struct stream_target *color_target;
	struct water_bump_cache_entry key, *slot = NULL;
	uint32_t i;
	int can_dedup = 1;

	if (vkstream_s->preparing || vkstream_prepass.drawing || vkstream_sky.capturing ||
		vkstream_decal->drawing || vkstream_glass.drawing || vkstream_material->drawing)
		return 0;
	if (vkstream_sky.category != WATER_CATEGORY || vkstream_s->depth != 0 || vkstream_s->samples > 1 ||
		vkstream_s->views > 1 || !definition || !vkstream_s->pipeline_id)
		return 0;
	if (input->primitive != _primitive_triangle_fan || input->count != 4u || input->indices != NULL)
		return 0;
	if (definition->key.blend || definition->key.depth_test || definition->key.stencil_test)
		return 0;
	color_target = vkstream_target_get(vkstream_s->color);
	if (!color_target || color_target->depth || !color_target->image ||
		color_target->format != XGPU_VULKAN_FORMAT_BGRA8 ||
		color_target->width != color_target->height || color_target->width > 1024u)
		return 0;
	if (vkstream_s->dynamic.viewport[0] != 0 || vkstream_s->dynamic.viewport[1] != 0 ||
		vkstream_s->dynamic.viewport[2] != (int32_t)color_target->width ||
		vkstream_s->dynamic.viewport[3] != (int32_t)color_target->height)
		return 0;
	if (vkstream_s->dynamic.scissor[2] > 0 && vkstream_s->dynamic.scissor[3] > 0 &&
		(vkstream_s->dynamic.scissor[0] > 0 || vkstream_s->dynamic.scissor[1] > 0 ||
		vkstream_s->dynamic.scissor[0] + vkstream_s->dynamic.scissor[2] < (int32_t)color_target->width ||
		vkstream_s->dynamic.scissor[1] + vkstream_s->dynamic.scissor[3] < (int32_t)color_target->height))
		return 0;
	if (vkstream_pending_clear.active &&
		(vkstream_pending_clear.color_id == vkstream_s->color || vkstream_pending_clear.color_image == color_target->image))
		can_dedup = 0;
	if (can_dedup && water_bump_dedup_enabled())
	{
		memset(&key, 0, sizeof(key));
		key.valid = 1;
		key.target_id = vkstream_s->color;
		key.target_image = color_target->image;
		key.target_written = color_target->written;
		key.width = color_target->width;
		key.height = color_target->height;
		key.pipeline_id = vkstream_s->pipeline_id;
		key.watch_serial = host_memory_watch_serial();
		for (i = 0; i < 4u; i++)
		{
			if (vkstream_s->stages[i].stage.source == _source_target)
			{
				can_dedup = 0;
				break;
			}
			key.stages[i] = vkstream_s->stages[i].stage;
		}
		if (can_dedup)
		{
			uint64_t vh = 14695981039346656037ULL;

			memcpy(key.constants, vkstream_s->constants[XGPU_VERTEX_CONSTANT_BIAS - 81], sizeof(key.constants));
			memcpy(key.ps_c0, vkstream_s->uniforms.ps_c0, sizeof(key.ps_c0));
			memcpy(key.ps_final_c0, vkstream_s->uniforms.ps_final_c0, sizeof(key.ps_final_c0));
			memcpy(key.viewport, vkstream_s->dynamic.viewport, sizeof(key.viewport));
			vh = water_bump_fnv1a(vh, &input->present, sizeof(input->present));
			vh = water_bump_fnv1a(vh, input->strides, 16u * sizeof(input->strides[0]));
			vh = water_bump_fnv1a(vh, input->attributes, 16u * sizeof(input->attributes[0]));
			vh = water_bump_fnv1a(vh, input->values, 16u * sizeof(input->values[0]));
			for (i = 0; i < 16u; i++)
			{
				if (!(input->present & (1u << i)))
					continue;
				if (input->sources[i].segment != NULL || !input->sources[i].data || input->sources[i].bytes > 4096u)
				{
					can_dedup = 0;
					break;
				}
				vh = water_bump_fnv1a(vh, input->sources[i].data, input->sources[i].bytes);
			}
			key.vertex_hash = vh;
		}
		if (can_dedup)
		{
			for (i = 0; i < WATER_BUMP_CACHE_SLOTS; i++)
			{
				if (water_bump_cache[i].valid && water_bump_cache[i].target_id == key.target_id)
				{
					slot = &water_bump_cache[i];
					break;
				}
			}
			if (slot && !memcmp(slot, &key, sizeof(key)))
				return 1;
		}
	}
	else
	{
		can_dedup = 0;
	}
	vkstream_targets_bind();
	xgpu_vulkan_pass_next_hint(XGPU_VK_HINT_COLOR_DONT_CARE);
	vkstream_draw_pipeline(input, 0);
	if (can_dedup)
	{
		if (!slot)
		{
			slot = &water_bump_cache[water_bump_cache_next % WATER_BUMP_CACHE_SLOTS];
			water_bump_cache_next++;
		}
		key.target_written = color_target->written;
		*slot = key;
	}
	return 1;
}

/* a draw of the surfaces' walk, or another outside the pre-pass */
static void draw_walk(const struct draw_input *input)
{
	uint32_t id = vkstream_s->pipeline_id, stand_in = id ? vkstream_s->stand_ins[id] : 0;
	const struct xgpu_stream_pipeline_define *definition = vkstream_s->definition;
	struct xgpu_vulkan_pipeline_description pipeline;

	/* Wave 15A: if walk_replay() runs after a deferred Early-Z sky draw,
	do not re-draw the sky a second time over the composed window. */
	if (vkstream_sky.category == SKY_CATEGORY && !vkstream_s->preparing && vkstream_sky.deferred_drawn && vkstream_sky.window_color == vkstream_s->color)
		return;
	/* (the structure's material draws are the pre-pass's alone: a walk
	played as the surfaces' too leaves them out; prepared as the pre-pass's.
	A model's draw is its own surface too, drawn as ever) */
	if (MATERIAL_TAGGED() && MATERIAL_KIND() == MATERIAL_KIND_STRUCTURE)
	{
		if (vkstream_s->preparing)
		{
			if (vkstream_pt_primary_preparing())
			{
				vkstream_s->pt_lean_prepared = 1;
				vkstream_s->prepare_skipped++;
				vkstream_textures_bind();
			}
			else
				(void)vkstream_material_draw(input);
		}
		return;
	}
	if (!stand_in || !definition || !vkstream_world_definition(definition) || !vkstream_s->definitions[stand_in])
	{
		if (!compose_prepare(input))
		{
			int interleave, is_glass;

			if (pt_camo_cache_blit_take(input))
				return;
			if (pt_camo_batch_enqueue(input))
				return;
			if (pt_camo_pass1_skip_refined())
				return;
			if (pt_camo_batch_allows_pass1())
			{
				pt_camo_bg_materialize_before_write(vkstream_s->color, (definition->key.color_mask & 15) != 0);
				vkstream_draw_pipeline(input, 0);
				return;
			}
			if (pt_camo_batch.count)
				pt_camo_batch_flush();
			if (pt_camo_batch.bg_pending)
				pt_camo_bg_materialize_before_write(vkstream_s->color,
					definition ? (definition->key.color_mask & 15) != 0 : 1);

			is_glass = glass_draw();
			if (glass_batch_enqueue(input, is_glass))
				return;
			interleave = glass_batch_interleave(input, is_glass);
			if (interleave == 1)
				return;
			if (interleave == 2)
			{
				vkstream_draw_pipeline(input, 0);
				return;
			}
			vkstream_glass_batch_flush();
			if (pt_plasma_shield_try_draw(input))
				return;
			if (hud_batch.in_aux)
				hud_batch_aux_check_feedback();
			else if (hud_batch_enqueue(input))
				return;
			else if (hud_batch.count)
				vkstream_hud_batch_flush();
			if (!glass_trace(input, is_glass) && !water_bump_try_draw(input))
			{
				if (vkstream_pt_collapse_d3d8() && vkstream_post_3d_view && xgpu_vulkan_pt_on() &&
					vkstream_sky.category == HUD_CATEGORY && !vkstream_s->pt_linear_3d &&
					vkstream_s->depth && definition && !definition->key.depth_test &&
					!definition->key.depth_write && !definition->key.stencil_test)
				{
					vkstream_targets_bind();
					xgpu_vulkan_pass_next_hint(XGPU_VK_HINT_DEPTH_DISCARD);
				}
				vkstream_draw_pipeline(input, 0);
			}
		}
		vkstream_prepass_twin_prepare(input);
		return;
	}
	vkstream_glass_batch_flush();
	vkstream_hud_batch_flush();
	/* (a map prepared: the world's pipeline made as the others, and its
	twin; its stand-in only where its shaders cannot be made; with the light
	pass, a model's material and colourless ones too: compose_prepare) */
	if (vkstream_s->preparing)
	{
		if (compose_prepare(input))
		{
			vkstream_prepass_twin_prepare(input);
			return;
		}
		vkstream_draw_pipeline(input, 0);
		if (vkstream_s->pipelines[id].state != XGPU_STREAM_PIPELINE_FAILED)
		{
			vkstream_prepass_twin_prepare(input);
			return;
		}
	}
	else if (vkstream_draw_pipeline(input, 1))
	{
		return;
	}
	/* (the replay, the ray-traced lighting: the world's made now and waited for, not its
	stand-in drawn: a stand-in has the game's own lights, not the
	light-transport pass's, and a replay played from the start has no map
	preparation's pipelines, so its first frames would show the classic
	lights; deterministic for its checks. The game draws the stand-in, a
	frame or two, never waiting: its map's preparation makes this mode's
	pipelines (render_prepared.c's derivation counts the mode)) */
	else if (vkstream_world_waited() && vkstream_s->pipelines[id].state != XGPU_STREAM_PIPELINE_FAILED)
	{
		vkstream_s->world_now = 1;
		vkstream_draw_pipeline(input, 0);
		vkstream_s->world_now = 0;
		if (vkstream_s->pipelines[id].state != XGPU_STREAM_PIPELINE_FAILED)
			return;
	}
	{
		struct variant variant;

		vkstream_variant_current(&definition->key, &variant);
		variant.integer_attributes = definition->key.immediate ? 0 : input->integers;
		vkstream_world_wait(id, &variant, vkstream_draw_writes_motion());
	}
	pipeline = vkstream_s->pipeline;
	if (vkstream_cmd_pipeline(NULL, stand_in, vkstream_s->definitions[stand_in]))
		vkstream_draw_pipeline(input, 0);
	vkstream_s->pipeline_id = id;
	vkstream_s->definition = definition;
	vkstream_s->pipeline = pipeline;
}

/* Fast-reject Mode 2 PT skipped opaque draws BEFORE building draw_input,
 * looking up segment/index buffers, or touching batch flushes. Preserves
 * exact prepass/walk side effects (effects_drawn, model_drawn_note,
 * models_walked, replay_needed). */
static int draw_pt_fast_skip(void)
{
	if (vkstream_s->preparing || vkstream_sky.category == SKY_LIGHT_CATEGORY ||
		vkstream_sky.category == SKY_CATEGORY)
		return 0;
	if (vkstream_prepass.active)
	{
		int kind;

		if (!vkstream_prepass.world_camera_captured || !vkstream_prepass.drawn_set ||
			glass_batch.count || pt_camo_batch.count || vkstream_decal->run ||
			!MATERIAL_TAGGED() || !vkstream_pt_primary_active())
			return 0;
		kind = MATERIAL_KIND();
		if (kind == MATERIAL_KIND_STRUCTURE)
		{
			(void)xgpu_vulkan_lt2_effects_drawn(&vkstream_s->stages[0].stage);
			return 1;
		}
		if (kind == MATERIAL_KIND_LIGHTMAP)
		{
			if (xgpu_vulkan_lt2_effects_drawn(&vkstream_s->stages[0].stage))
				return 1;
			if (vkstream_prepass.direct_depth && !compose_pass())
				vkstream_prepass.replay_needed++;
			return 1;
		}
		if (kind == MATERIAL_KIND_MODEL && draw_material_model_drawn(vkstream_s->definition))
		{
			if (xgpu_vulkan_lt2_effects_drawn(&vkstream_s->stages[0].stage))
				return 1;
			model_drawn_note(3);
			if (vkstream_prepass.direct_depth)
			{
				int can_skip = !vkstream_debug_switch("HALO_LT_MASKING_DRAWN", &vkstream_material->masking_drawn) &&
					(!vkstream_motion.on || (vkstream_skip_model_motion_replay() &&
						vkstream_material->prepass_motion_ready == vkstream_motion.on &&
						vkstream_motion_resolve_lt2_shader() != VK_NULL_HANDLE));

				if (!can_skip)
					vkstream_prepass.replay_needed++;
			}
			return 1;
		}
		if (kind == MATERIAL_KIND_FIRST_PERSON && vkstream_prepass.fp_camera_captured &&
			!vkstream_prepass.fp_d3d8_drawn && xgpu_vulkan_lt2_primary_mode() == 2 &&
			draw_material_model_drawn(vkstream_s->definition))
		{
			if (xgpu_vulkan_lt2_effects_drawn(&vkstream_s->stages[0].stage))
				return 1;
			model_drawn_note(3);
			if (vkstream_prepass.direct_depth)
			{
				int can_skip = !vkstream_debug_switch("HALO_LT_MASKING_DRAWN", &vkstream_material->masking_drawn) &&
					vkstream_skip_fp_motion_replay() &&
					(!vkstream_motion.on || (vkstream_skip_model_motion_replay() &&
						vkstream_material->prepass_motion_ready == vkstream_motion.on &&
						vkstream_motion_resolve_lt2_shader() != VK_NULL_HANDLE));

				if (!can_skip)
					vkstream_prepass.replay_needed++;
			}
			return 1;
		}
		return 0;
	}
	if (!vkstream_material->owned || vkstream_decal->pending ||
		glass_batch.count || pt_camo_batch.count || vkstream_decal->run)
		return 0;
	/* Compose-skipped BSP structure passes (lightmap, diffuse, dynamic lights, specular, reflections) */
	if (compose_pass())
	{
		int is_model = MATERIAL_TAGGED() &&
			(MATERIAL_KIND() == MATERIAL_KIND_MODEL || MATERIAL_KIND() == MATERIAL_KIND_FIRST_PERSON);

		if (!is_model)
		{
			(void)xgpu_vulkan_lt2_effects_drawn(&vkstream_s->stages[0].stage);
			return 1;
		}
		return 0;
	}
	/* Walk-pass opaque model masking draws skipped by Mode 2 PT VisBuf */
	if (vkstream_material->replaces && vkstream_material->walk_depth &&
		MATERIAL_TAGGED() &&
		(MATERIAL_KIND() == MATERIAL_KIND_MODEL || MATERIAL_KIND() == MATERIAL_KIND_FIRST_PERSON) &&
		draw_material_model_drawn(vkstream_s->definition))
	{
		const struct xgpu_stream_pipeline_define *def = vkstream_s->definition;

		if (!fog_pass(def) && !fog_screen_ramp_draw(def) && !fog_screen_layers_draw(def) &&
			(vkstream_material->pt_wait_lattice || masking_left_out(vkstream_material->models_walked)))
		{
			if (!xgpu_vulkan_lt2_effects_drawn(&vkstream_s->stages[0].stage))
				vkstream_material->models_walked++;
			return 1;
		}
	}
	return 0;
}

/* the draws of set_vertices's input */
static void input_streams(struct draw_input *input, uint32_t primitive, uint32_t count)
{
	memset(input, 0, sizeof(*input));
	input->attributes = vkstream_s->attributes;
	input->strides = vkstream_s->strides;
	input->present = vkstream_s->present;
	input->sources = vkstream_s->streams;
	input->values = (const float (*)[4])vkstream_s->constant_attributes;
	input->integers = vkstream_s->integer_attributes;
	input->primitive = primitive;
	input->count = count;
}

void vkstream_draw(void *context, const struct xgpu_stream_draw *record)
{
	struct draw_input input;

	(void)context;
	if (draw_pt_fast_skip())
		return;
	input_streams(&input, record->primitive, record->count);
	draw_input(&input);
}

void vkstream_draw_indices(void *context, const struct xgpu_stream_draw_indices *record)
{
	struct draw_input input;

	(void)context;
	if (!record->indices)
		return;
	if (draw_pt_fast_skip())
		return;
	input_streams(&input, record->primitive, record->count);
	input.indices = host_pointer(record->indices);
	if (!input.indices)
		return;
	draw_input(&input);
}

void vkstream_draw_indexed(void *context, const struct xgpu_stream_draw_indexed *record)
{
	struct draw_input input;

	(void)context;
	if (record->segment < 0 && !record->indices)
		return;
	if (draw_pt_fast_skip())
		return;
	input_streams(&input, record->primitive, record->count);
	if (record->segment >= 0)
	{
		struct xgpu_vulkan_buffer *buffer = vkstream_segment_buffer(record->segment);

		if ((uint64_t)record->offset + record->count * 2 > MIRROR_SEGMENT_SIZE || !buffer || (record->offset & 1))
			return;
		input.index_buffer = buffer;
		input.index_offset = record->offset;
		input.index_range.buffer = xgpu_vulkan_buffer_handle(buffer);
		input.index_range.offset = record->offset;
		/* (a loop's indices, made into a list, are read from the mirror's
		bytes; others are not read) */
		if (record->primitive == _primitive_line_loop)
			input.indices = (const uint16_t *)((const unsigned char *)xgpu_vulkan_buffer_contents(buffer) +
				record->offset);
	}
	else
	{
		input.indices = host_pointer(record->indices);
		if (!input.indices)
			return;
	}
	/* (the streams start at vertex minimum) */
	input.vertex_offset = -(int32_t)record->minimum;
	draw_input(&input);
}

void vkstream_draw_immediate(void *context, const struct xgpu_stream_draw_immediate *record,
	const float (*attributes)[4])
{
	struct xgpu_vulkan_attribute layout[16];
	uint16_t strides[16];
	struct vertex_source sources[16];
	struct draw_input input;
	uint32_t index, written = 0;

	(void)context;
	memset(layout, 0, sizeof(layout));
	memset(strides, 0, sizeof(strides));
	memset(sources, 0, sizeof(sources));
	/* the registers written, a vec4 each, in order; the rest from their
	values */
	for (index = 0; index < 16; index++)
	{
		if (record->written & (1u << index))
		{
			layout[index].format = VK_FORMAT_R32G32B32A32_SFLOAT;
			layout[index].binding = 0;
			layout[index].offset = (uint16_t)(written++ * 16);
		}
	}
	if (!written || !record->count)
		return;
	strides[0] = (uint16_t)(written * 16);
	sources[0].data = host_pointer(record->vertices);
	sources[0].bytes = record->count * written * 16;
	memset(&input, 0, sizeof(input));
	input.attributes = layout;
	input.strides = strides;
	input.present = 1;
	input.sources = sources;
	input.values = attributes;
	input.primitive = record->primitive;
	if (record->indices && record->index_count)
	{
		input.indices = host_pointer(record->indices);
		input.count = record->index_count;
	}
	else
	{
		input.count = record->count;
	}
	draw_input(&input);
}

